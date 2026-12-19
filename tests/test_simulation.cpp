// SIM-016: Turn and time resolution tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan of
// docs/proposals/sim-016-turn-and-time-resolution.md: multiple characters
// move, perceive and learn in one canonical simulation (AC1); every
// observation samples the turn's post-movement state (AC2); observer
// token order grants no information advantage and beliefs never feed
// perception within a turn (AC3); identical setups and inputs produce
// bit-identical outcomes (AC4). Also pins the installer semantics (D2) and
// the phase-3 visibility of scheduled order issuance. Every test drives the
// FULL canonical installation (installKnowledge + installActionExecutor +
// installDecisionLoop + installSimulationSystems — SIM-028's recipe): the
// suite tests the installed order and the composed pipeline, not
// hand-registration. Under the composed pipeline, orders commit intentions
// and generated wants execute, so the arrival-pinning tests snapshot at
// the arrival turn instead of a fixed run length (SIM-028 §7.2). See
// docs/systems/turn-resolution.md.

#include "barricade/world/simulation.hpp"

#include "barricade/world/action_executor.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <chrono>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the simulation suites (committed tests use explicit
/// named seeds, per the harness convention).
constexpr std::uint64_t kSimulationSeed = 0x51DE7E515ULL;

// ---------------------------------------------------------------------------
// Shape helpers (the orders/movement suites' shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy).
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

/// Register a room in a world's blueprint.
RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  RoomId id;
  REQUIRE(world.blueprint().addRoom(std::move(*def), id) == Status::kOk);
  return id;
}

/// Add a character definition to a world's catalog; returns its id.
AgentDefinitionId addDefinition(WorldState &world,
                                const std::string &name = "Guard") {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(CharacterDefinition{name, CharacterProperties{}},
                               id) == Status::kOk);
  return id;
}

/// Seconds since the epoch of a simulation time point (for fingerprints).
std::int64_t secondsOf(SimTimePoint when) {
  return std::chrono::duration_cast<std::chrono::seconds>(
             when.time_since_epoch())
      .count();
}

/// One line per recorded event, for run comparison (the orders suite's
/// describe).
std::string describe(const AnyEvent &event) {
  return std::visit(
      [](const auto &e) -> std::string {
        using T = std::decay_t<decltype(e)>;
        if constexpr (std::is_same_v<T, EntityCreated>) {
          return "Created(" + std::to_string(e.entity.raw()) + ")";
        } else if constexpr (std::is_same_v<T, EntityDestroyed>) {
          return "Destroyed(" + std::to_string(e.entity.raw()) + ")";
        } else if constexpr (std::is_same_v<T, CharacterMoved>) {
          return "Moved(" + std::to_string(e.character.raw()) + " " +
                 std::to_string(e.from.x) + "," + std::to_string(e.from.y) +
                 " -> " + std::to_string(e.to.x) + "," +
                 std::to_string(e.to.y) + ")";
        } else if constexpr (std::is_same_v<T, CharacterEnteredRoom>) {
          return "Entered(" + std::to_string(e.character.raw()) + "," +
                 std::to_string(e.room.raw()) + ")";
        } else if constexpr (std::is_same_v<T, MovementCompleted>) {
          return "Completed(" + std::to_string(e.character.raw()) + "," +
                 std::to_string(e.destination.raw()) + ")";
        } else if constexpr (std::is_same_v<T, MovementInterrupted>) {
          return "Interrupted(" + std::to_string(e.character.raw()) + "," +
                 std::to_string(static_cast<int>(e.reason)) + ")";
        } else if constexpr (std::is_same_v<T, MovementReplanned>) {
          return "Replanned(" + std::to_string(e.character.raw()) + "," +
                 std::to_string(e.destination.raw()) + ")";
        } else if constexpr (std::is_same_v<T, ObservationMade>) {
          return "Observed(" + std::to_string(e.observation.observer.raw()) +
                 "->" + std::to_string(e.observation.observed.raw()) + ")";
        } else if constexpr (std::is_same_v<T, OrderRejected>) {
          return "OrderRejected(" + std::to_string(e.character.raw()) + "," +
                 std::to_string(static_cast<int>(e.reason)) + ")";
        } else {
          return "Other"; // Any other catalog event.
        }
      },
      event);
}

std::vector<std::string> describeAll(const EventRecorder &recorder) {
  std::vector<std::string> out;
  for (const auto &entry : recorder.entries()) {
    out.push_back(describe(entry.event));
  }
  return out;
}

/// A run's knowledge state as one comparable string: every character's
/// belief slots (entity, last-known position, room, observation time).
std::string knowledgeDump(const WorldState &world,
                          const std::vector<CharacterId> &ids) {
  std::string out;
  for (const CharacterId id : ids) {
    out += "char" + std::to_string(id.raw()) + ":";
    const KnowledgeBase *kb = findKnowledge(world, id);
    if (kb == nullptr) {
      out += "none;";
      continue;
    }
    for (const auto &entry : kb->known) {
      out += " ent" + std::to_string(entry.first.raw()) + " @" +
             std::to_string(entry.second.lastKnownPosition.x) + "," +
             std::to_string(entry.second.lastKnownPosition.y) + " room" +
             std::to_string(entry.second.lastKnownRoom.raw()) + " t" +
             std::to_string(secondsOf(entry.second.lastObserved)) + ";";
    }
  }
  return out;
}

/// True iff a MovementCompleted for \c id arriving in \c room was recorded.
bool hasCompleted(const EventRecorder &recorder, CharacterId id, RoomId room) {
  for (const MovementCompleted &payload : recorder.ofType<MovementCompleted>()) {
    if (payload.character == id && payload.destination == room) {
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// Two 10×10 rooms sharing an edge, one door at t = 0.5 (the
/// two_rooms_door.json geometry, programmatic), with the FULL canonical
/// installation: installKnowledge, installActionExecutor and
/// installDecisionLoop (the world-level bus subscriptions, once per world,
/// before first resolve) and installSimulationSystems (the canonical order
/// — D1/D2, now eight systems). No system is hand-registered by tests using
/// this fixture.
struct CanonicalTwoRooms {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;

  CanonicalTwoRooms() : harness(kSimulationSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    installKnowledge(world);
    installActionExecutor(world);
    installDecisionLoop(world);
    installSimulationSystems(harness.scheduler());
  }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

/// Two rooms WITHOUT any system registration (the test-8b fixture: it
/// hand-registers its own interleaved sequence to pin registration order).
struct BareTwoRooms {
  SimHarness harness;
  RoomId roomA;
  RoomId roomB;
  AgentDefinitionId guard;

  BareTwoRooms() : harness(kSimulationSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    installKnowledge(world);
    // Deliberately no installSimulationSystems here.
  }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

/// Chain A-B-C (doors at t = 0.5 on both shared walls) with the FULL
/// canonical installation — the multi-character integration fixture.
struct CanonicalChain {
  SimHarness harness;
  RoomId roomA;
  RoomId roomB;
  RoomId roomC;
  AgentDefinitionId guard;

  CanonicalChain() : harness(kSimulationSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    roomC = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(roomB, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    installKnowledge(world);
    installActionExecutor(world);
    installDecisionLoop(world);
    installSimulationSystems(harness.scheduler());
  }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

} // namespace

// ---------------------------------------------------------------------------
// 1. Canonical multi-character integration (AC1): movement, perception and
//    belief update in one installed simulation
// ---------------------------------------------------------------------------

TEST_CASE("Simulation: three characters move, perceive and learn in one "
          "canonical simulation",
          "[simulation]") {
  CanonicalChain fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId a = fx.spawnGuard(fx.roomA, {2.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  const CharacterId c = fx.spawnGuard(fx.roomB, {15.0f, 5.0f});
  world.events().resolve(world); // flush EntityCreated etc.
  fx.harness.recorder().clear();

  // Distinct intents: a crosses the whole chain, b takes one hop, c holds.
  REQUIRE(interpretOrder(world, a, MoveToRoom{fx.roomC}) ==
          OrderResult::kOk);
  REQUIRE(interpretOrder(world, b, MoveToRoom{fx.roomB}) == OrderResult::kOk);
  REQUIRE(interpretOrder(world, c, StayPut{}) == OrderResult::kOk);

  // Drive the simulation turn by turn and snapshot each ordered character
  // on the turn its movement completes. Under the composed pipeline
  // (SIM-028) the characters keep acting after an ordered move completes —
  // generated wants execute — so the arrival facts are pinned at the
  // arrival turn, not at the end of a fixed-length run. The chain journey
  // takes ~27 turns at the decision pipeline's cadence (plan, door action,
  // move leg); 40 steps leaves ample margin.
  struct Arrival {
    bool seen = false;
    RoomId room{};
    MovementStatus status = MovementStatus::kIdle;
  };
  Arrival arrivedA;
  Arrival arrivedB;
  for (int step = 1; step <= 40; ++step) {
    REQUIRE(fx.harness.step() == Status::kOk);
    if (!arrivedA.seen && hasCompleted(fx.harness.recorder(), a, fx.roomC)) {
      arrivedA.seen = true;
      arrivedA.room = findCharacter(world, a)->agent.room;
      arrivedA.status = findMovement(world, a)->status;
    }
    if (!arrivedB.seen && hasCompleted(fx.harness.recorder(), b, fx.roomB)) {
      arrivedB.seen = true;
      arrivedB.room = findCharacter(world, b)->agent.room;
      arrivedB.status = findMovement(world, b)->status;
    }
    if (arrivedA.seen && arrivedB.seen) {
      break;
    }
  }
  REQUIRE(arrivedA.seen);
  REQUIRE(arrivedB.seen);

  // a arrived in C, b in B; both movements idle at their arrival turns.
  REQUIRE(arrivedA.room == fx.roomC);
  REQUIRE(arrivedA.status == MovementStatus::kIdle);
  REQUIRE(arrivedB.room == fx.roomB);
  REQUIRE(arrivedB.status == MovementStatus::kIdle);
  REQUIRE(hasCompleted(fx.harness.recorder(), a, fx.roomC));
  REQUIRE(hasCompleted(fx.harness.recorder(), b, fx.roomB));

  // c never moved: idle at its spawn point, no movement events.
  REQUIRE(findMovement(world, c)->status == MovementStatus::kIdle);
  REQUIRE(findCharacter(world, c)->agent.room == fx.roomB);
  REQUIRE(findCharacter(world, c)->agent.position.x == Approx(15.0f));
  REQUIRE(findCharacter(world, c)->agent.position.y == Approx(5.0f));
  for (const MovementCompleted &payload :
       fx.harness.recorder().ofType<MovementCompleted>()) {
    REQUIRE(payload.character != c);
  }
  for (const MovementInterrupted &payload :
       fx.harness.recorder().ofType<MovementInterrupted>()) {
    REQUIRE(payload.character != c);
  }

  // Perception ran along the way: a and b shared room A for the first
  // steps, so they observed each other; a later observed c in room B.
  REQUIRE_FALSE(fx.harness.recorder().ofType<ObservationMade>().empty());
  REQUIRE(findKnownEntity(world, b, a) != nullptr);
  REQUIRE(findKnownEntity(world, a, b) != nullptr);

  // The beliefs carry the observations that produced them: stamped with
  // a real time (never the epoch default, never future-dated), and a's
  // belief about c holds c's actual position (c never moved).
  const KnownEntity *bKnowsA = findKnownEntity(world, b, a);
  REQUIRE(bKnowsA != nullptr);
  REQUIRE(bKnowsA->lastObserved > SimTimePoint{});
  REQUIRE(bKnowsA->lastObserved <= world.now());
  const KnownEntity *aKnowsC = findKnownEntity(world, a, c);
  REQUIRE(aKnowsC != nullptr);
  REQUIRE(aKnowsC->lastKnownPosition.x == Approx(15.0f));
  REQUIRE(aKnowsC->lastKnownPosition.y == Approx(5.0f));
  REQUIRE(aKnowsC->lastObserved > SimTimePoint{});
  REQUIRE(aKnowsC->lastObserved <= world.now());
}

// ---------------------------------------------------------------------------
// 2. Same-step freshness (AC2): every observation carries the step's
//    post-movement position
// ---------------------------------------------------------------------------

TEST_CASE("Simulation: observations carry the step's post-movement "
          "positions, not the previous step's",
          "[simulation]") {
  CanonicalTwoRooms fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId observer = fx.spawnGuard(fx.roomA, {2.0f, 5.0f});
  const CharacterId mover = fx.spawnGuard(fx.roomA, {7.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();

  REQUIRE(interpretOrder(world, mover, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);

  // The mover's in-room leg is 2.75 m: visible in room A for steps 1-3
  // (positions (8,5), (9,5), (9.75,5)); it crosses during step 4.
  for (int step = 1; step <= 3; ++step) {
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    REQUIRE(findCharacter(world, mover)->agent.room == fx.roomA);

    // The mover's end-of-step position: the post-movement truth.
    const Vec2 endPos = findCharacter(world, mover)->agent.position;

    // The observer's record of the mover for THIS step (delivered at this
    // step's time). If perception had run before movement, the record
    // would carry the PREVIOUS step's position instead.
    int matchCount = 0;
    for (const ObservationMade &payload :
         fx.harness.recorder().ofType<ObservationMade>()) {
      const Observation &obs = payload.observation;
      // Only this step's record (the log accumulates across steps).
      if (obs.time != world.now() || obs.observer != observer ||
          obs.observed != mover) {
        continue;
      }
      REQUIRE(obs.position.x == Approx(endPos.x));
      REQUIRE(obs.position.y == Approx(endPos.y));
      ++matchCount;
    }
    // Exactly one record per step for this pair (perception's R6: one
    // observation per observer/target pair per step).
    REQUIRE(matchCount == 1);
  }
}

// ---------------------------------------------------------------------------
// 3. Observer order independence (AC3): token order grants no information
//    advantage — role-normalized observation streams are identical
// ---------------------------------------------------------------------------

namespace {

/// One role's observation stream: (step seconds, observed x, observed y)
/// per delivered record, in delivery order.
using RoleStream = std::vector<std::string>;

/// Runs the symmetry scenario once: the mover starts at (7,5) and is
/// ordered to room B; the watcher stays at (3,5). \c spawnMoverFirst picks
/// which role gets the first (lower) token. Returns the two
/// role-normalized streams.
struct SymStreams {
  RoleStream moverSeesWatcher;
  RoleStream watcherSeesMover;
};

SymStreams runSymmetryScenario(bool spawnMoverFirst) {
  // No SIM_HARNESS_CONTEXT here: a harness constructed inside a helper
  // cannot carry the context (INFO's scope ends before the failure —
  // harness_catch.hpp); the named seed is the reproduction handle.
  CanonicalTwoRooms fx;
  WorldState &world = fx.world();

  const Vec2 pMove{7.0f, 5.0f};
  const Vec2 pWatch{3.0f, 5.0f};
  CharacterId mover;
  CharacterId watcher;
  if (spawnMoverFirst) {
    mover = fx.spawnGuard(fx.roomA, pMove);
    watcher = fx.spawnGuard(fx.roomA, pWatch);
  } else {
    watcher = fx.spawnGuard(fx.roomA, pWatch);
    mover = fx.spawnGuard(fx.roomA, pMove);
  }
  world.events().resolve(world);
  fx.harness.recorder().clear();

  REQUIRE(interpretOrder(world, mover, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);
  REQUIRE(fx.harness.runSteps(3) == Status::kOk); // mover visible steps 1-3

  SymStreams out;
  for (const ObservationMade &payload :
       fx.harness.recorder().ofType<ObservationMade>()) {
    const Observation &obs = payload.observation;
    const std::string line =
        std::to_string(secondsOf(obs.time)) + " (" +
        std::to_string(obs.position.x) + "," + std::to_string(obs.position.y) +
        ")";
    if (obs.observer == mover && obs.observed == watcher) {
      out.moverSeesWatcher.push_back(line);
    } else if (obs.observed == mover && obs.observer == watcher) {
      out.watcherSeesMover.push_back(line);
    }
  }
  return out;
}

} // namespace

TEST_CASE("Simulation: observer token order grants no information advantage",
          "[simulation]") {
  // Same scenario, swapped spawn order: the roles keep their positions and
  // intents, but exchange the tokens they happen to hold.
  const SymStreams moverFirst = runSymmetryScenario(true);
  const SymStreams watcherFirst = runSymmetryScenario(false);

  // Role-normalized, the two runs are identical: what each role sees does
  // not depend on the token order the roles were processed in.
  REQUIRE(moverFirst.moverSeesWatcher == watcherFirst.moverSeesWatcher);
  REQUIRE(moverFirst.watcherSeesMover == watcherFirst.watcherSeesMover);

  // The scenario really produced observations to compare.
  REQUIRE_FALSE(moverFirst.watcherSeesMover.empty());
  REQUIRE_FALSE(moverFirst.moverSeesWatcher.empty());
}

// ---------------------------------------------------------------------------
// 4. Belief installation timing: resolveObservations (system 4) resolves
//    this turn's observations into belief right after perception — the
//    one-turn lag is gone. Pinned with a phase-4 probe registered after
//    the canonical systems.
// ---------------------------------------------------------------------------

TEST_CASE("Simulation: beliefs install within the turn, right after "
          "perception (resolveObservations)",
          "[simulation]") {
  CanonicalTwoRooms fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId believer = fx.spawnGuard(fx.roomA, {2.0f, 5.0f});
  const CharacterId observed = fx.spawnGuard(fx.roomA, {7.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();
  REQUIRE(interpretOrder(world, observed, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);

  // Probe registered AFTER the canonical systems: it runs in phase 4,
  // after resolveObservations (system 4) — this turn's observations are
  // already belief by the time it runs.
  struct Probe {
    bool ran = false;
    SimTimePoint now{};
    SimTimePoint beliefTime{};
    bool hadBelief = false;
  };
  Probe probe;
  fx.harness.addSystem([&probe, believer, observed](WorldState &w) {
    probe.ran = true;
    probe.now = w.now();
    if (const KnownEntity *entry = findKnownEntity(w, believer, observed)) {
      probe.hadBelief = true;
      probe.beliefTime = entry->lastObserved;
    }
  });

  REQUIRE(fx.harness.runSteps(2) == Status::kOk);

  // During step 2 (now = 2 s), the probe ran after resolveObservations and
  // saw the belief step 2's own resolution installed (t = 2 s): the
  // same-turn installation, pinned directly — the one-turn belief lag is
  // gone.
  REQUIRE(probe.ran);
  REQUIRE(probe.hadBelief);
  REQUIRE(probe.now == world.now());
  REQUIRE(probe.beliefTime == world.now());

  // After the turn completed, step 2's observation has installed.
  const KnownEntity *after = findKnownEntity(world, believer, observed);
  REQUIRE(after != nullptr);
  REQUIRE(after->lastObserved == world.now());
}

// ---------------------------------------------------------------------------
// 5. Phase-3 visibility: an order issued by a scheduled task is committed as
//    an intention the SAME turn, and the composed pipeline then executes it
//    on its own (SIM-028: orders commit intentions, never routes)
// ---------------------------------------------------------------------------

TEST_CASE("Simulation: an order issued by a scheduled task is committed as "
          "an intention the same turn",
          "[simulation]") {
  CanonicalTwoRooms fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId walker = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();

  bool issued = false;
  const RoomId roomB = fx.roomB;
  fx.harness.schedule(SimTimePoint{} + SimDuration{1},
                      [&issued, walker, roomB](WorldState &w) {
                        issued = interpretOrder(w, walker,
                                                MoveToRoom{roomB}) ==
                                 OrderResult::kOk;
                      });

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // Phase 3 issued the order and the SAME turn's pipeline saw it: the
  // intention is committed — a kMoveToLocation objective targeting room B,
  // active — and the decision loop's first reconciliation already laid its
  // plan. Movement has NOT started: the move action issues from a later
  // turn's updateActions (the decision pipeline's cadence), so the walker
  // stands at its spawn point.
  REQUIRE(issued);
  const ObjectiveSet *set = world.objectives().findSet(world, walker);
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  REQUIRE(set->primary->instance.definition.type ==
          ObjectiveType::kMoveToLocation);
  REQUIRE(set->primary->instance.status == ObjectiveStatus::kActive);
  const RoomTarget *target =
      std::get_if<RoomTarget>(&set->primary->instance.target);
  REQUIRE(target != nullptr);
  REQUIRE(target->room == roomB);
  REQUIRE(world.plans().find(world, set->primary->instance.id) != nullptr);
  REQUIRE(findMovement(world, walker)->status == MovementStatus::kIdle);
  REQUIRE(findCharacter(world, walker)->agent.position.x == Approx(5.0f));
  REQUIRE(findCharacter(world, walker)->agent.position.y == Approx(5.0f));

  // The pipeline then executes the intention on its own — the door action
  // first, then the move leg — and the walker arrives in room B by itself.
  bool arrived = false;
  for (int step = 2; step <= 25 && !arrived; ++step) {
    REQUIRE(fx.harness.step() == Status::kOk);
    arrived = hasCompleted(fx.harness.recorder(), walker, roomB);
  }
  REQUIRE(arrived);
  REQUIRE(findCharacter(world, walker)->agent.room == roomB);
}

// ---------------------------------------------------------------------------
// 6. Knowledge ageing under the canonical order: an out-of-sight belief
//    ages out; a continuously observed one stays fresh
// ---------------------------------------------------------------------------

TEST_CASE("Simulation: stale beliefs age out under the canonical order while "
          "freshly observed ones survive",
          "[simulation]") {
  CanonicalChain fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // Spawn order pins the token order (the generation rule's tie-break):
  // the two travellers hold each other as their follow target — the
  // lowest-token character they freshly believe is in their room — so
  // once ordered to the far room they stay there, and the watcher's
  // belief about the leaver is never refreshed again. (Under the composed
  // pipeline a lone departing character would chase its own group back
  // home and re-enter the watcher's sight just before the belief pruned;
  // the mutual-follow pair keeps both out of room A for good. SIM-028
  // §7.2.)
  const CharacterId w2 = fx.spawnGuard(fx.roomA, {3.0f, 7.0f});     // token 0
  const CharacterId leaver = fx.spawnGuard(fx.roomA, {7.0f, 5.0f}); // token 1
  const CharacterId watcher = fx.spawnGuard(fx.roomA, {2.0f, 5.0f}); // token 2
  const CharacterId stay = fx.spawnGuard(fx.roomA, {5.0f, 3.0f});   // token 3
  world.events().resolve(world);
  fx.harness.recorder().clear();

  REQUIRE(interpretOrder(world, w2, MoveToRoom{fx.roomC}) ==
          OrderResult::kOk);
  REQUIRE(interpretOrder(world, leaver, MoveToRoom{fx.roomC}) ==
          OrderResult::kOk);

  // The leaver is observed until it crosses into room B (~step 8-11);
  // from then on it is out of sight for good. Its belief goes stale when
  // age > kKnowledgeStaleDuration (30 s) and is pruned — well inside the
  // 44-step run. The stay never leaves the watcher's sight: observed
  // every step.
  REQUIRE(fx.harness.runSteps(44) == Status::kOk);

  // Sanity: the leaver really made the journey (the pruning below is not
  // vacuous — it was observed, then aged out).
  REQUIRE(hasCompleted(fx.harness.recorder(), leaver, fx.roomB));

  REQUIRE(findKnownEntity(world, watcher, leaver) == nullptr);

  const KnownEntity *fresh = findKnownEntity(world, watcher, stay);
  REQUIRE(fresh != nullptr);
  REQUIRE(fresh->lastObserved == world.now());
}

// ---------------------------------------------------------------------------
// 7. Reproducibility (AC4): identical setups and inputs produce
//    bit-identical outcomes
// ---------------------------------------------------------------------------

namespace {

/// One run's fingerprint: the recorded event stream (describe lines) plus
/// every character's knowledge state.
struct RunFingerprint {
  std::vector<std::string> events;
  std::string knowledge;
};

/// Runs the reproducibility scenario once: two movers (different starts,
/// same destination), one holder, 20 steps.
RunFingerprint runReproScenario() {
  // No SIM_HARNESS_CONTEXT here (helper scope — see runSymmetryScenario);
  // the named seed is the reproduction handle.
  CanonicalTwoRooms fx;
  WorldState &world = fx.world();

  const CharacterId a = fx.spawnGuard(fx.roomA, {2.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomA, {7.0f, 5.0f});
  const CharacterId c = fx.spawnGuard(fx.roomB, {15.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();

  REQUIRE(interpretOrder(world, a, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);
  REQUIRE(interpretOrder(world, b, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);
  REQUIRE(interpretOrder(world, c, StayPut{}) == OrderResult::kOk);

  REQUIRE(fx.harness.runSteps(20) == Status::kOk);

  RunFingerprint fingerprint;
  fingerprint.events = describeAll(fx.harness.recorder());
  fingerprint.knowledge = knowledgeDump(world, {a, b, c});
  return fingerprint;
}

} // namespace

TEST_CASE("Simulation: identical setups and inputs produce bit-identical "
          "outcomes",
          "[simulation]") {
  const RunFingerprint first = runReproScenario();
  const RunFingerprint second = runReproScenario();

  REQUIRE(first.events == second.events);
  REQUIRE(first.knowledge == second.knowledge);

  // The fingerprint is not vacuously empty.
  REQUIRE_FALSE(first.events.empty());
  REQUIRE(first.events.size() > 10u);
}

// ---------------------------------------------------------------------------
// 8. Installer semantics (D2): the installer alone drives the canonical
//    simulation; registration order is execution order
// ---------------------------------------------------------------------------

TEST_CASE("Simulation: the installer's registrations alone drive the "
          "canonical simulation",
          "[simulation]") {
  // 8a: no hand-registered systems — the six the installer registered are
  // the whole simulation: a character moves to arrival by itself.
  {
    CanonicalTwoRooms fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    const CharacterId walker = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
    world.events().resolve(world);
    fx.harness.recorder().clear();

    REQUIRE(interpretOrder(world, walker, MoveToRoom{fx.roomB}) ==
            OrderResult::kOk);
    REQUIRE(fx.harness.runSteps(20) == Status::kOk);

    REQUIRE(findCharacter(world, walker)->agent.room == fx.roomB);
    REQUIRE(findMovement(world, walker)->status == MovementStatus::kIdle);
    REQUIRE(hasCompleted(fx.harness.recorder(), walker, fx.roomB));
  }

  // 8b: registration order is execution order — the mechanism the
  // installer relies on (SIM-004). Probes interleaved around
  // updateMovement see the mover's pre- and post-movement positions within
  // the SAME turn. The walk is seeded directly (findPath + startMovement,
  // the pre-SIM-028 order semantics): this bare fixture carries no
  // decision pipeline, and under SIM-028 an order commits an intention,
  // never a route — movement begins only when the pipeline issues the
  // move action.
  {
    BareTwoRooms fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    const CharacterId walker = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
    world.events().resolve(world);

    struct PositionProbe {
      bool ran = false;
      float x = -1.0f;
    };
    PositionProbe beforeMovement;
    PositionProbe afterMovement;
    fx.harness.addSystem([&beforeMovement, walker](WorldState &w) {
      beforeMovement.ran = true;
      beforeMovement.x = findCharacter(w, walker)->agent.position.x;
    });
    fx.harness.addSystem(updateMovement);
    fx.harness.addSystem([&afterMovement, walker](WorldState &w) {
      afterMovement.ran = true;
      afterMovement.x = findCharacter(w, walker)->agent.position.x;
    });

    const AgentState *start = findAgent(world, walker);
    REQUIRE(start != nullptr);
    std::vector<RoomId> path;
    std::vector<NavigationEdge> route;
    REQUIRE(world.environment().findPath(start->room, fx.roomB, path,
                                         route) == PathResult::kOk);
    REQUIRE(startMovement(world, walker, std::move(route)) == Status::kOk);

    REQUIRE(fx.harness.runSteps(1) == Status::kOk);

    REQUIRE(beforeMovement.ran);
    REQUIRE(beforeMovement.x == Approx(5.0f)); // movement had not run yet
    REQUIRE(afterMovement.ran);
    REQUIRE(afterMovement.x == Approx(6.0f)); // movement ran: 1 m consumed
  }
}

