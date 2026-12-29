// SIM-013: Basic perception tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan of
// docs/proposals/sim-013-basic-perception.md: characters detect entities
// only when the basic perception rules allow it (same room, range, line of
// sight — rule-level and system-level); detection produces observations
// (ObservationMade, fully stamped); perception does not automatically share
// information with other characters (one observer per record, isolation
// pinned); tests verify both successful and unsuccessful detection. Also
// pins the design decisions R1-R6 (capability-gated detection, spawn-
// attached Senses, first-kind-wins structure) and the determinism
// guarantee. See docs/systems/perception.md.

#include "barricade/world/perception.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/geometry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <entt/entity/registry.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the perception suites (committed tests use explicit named
/// seeds, per the harness convention).
constexpr std::uint64_t kPerceptionSeed = 0x3B5ECA5EULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_movement.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy). Edges (ring
/// order): 0 bottom, 1 right, 2 top, 3 left.
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

/// CCW 20×10 rectangle (wide room: room-scale range boundaries fit inside
/// it — a 10 m horizontal span needs x headroom a 10×10 room lacks).
std::vector<Vec2> roomWide() {
  return {{0.0f, 0.0f}, {20.0f, 0.0f}, {20.0f, 10.0f}, {0.0f, 10.0f}};
}

/// CCW U-shaped room (the concave-visibility fixture, D1): a 12×12 square
/// with a 6×8 notch cut from the top centre. The arms are 3 m wide; a
/// sightline between the arms at y = 8 crosses the notch walls (x = 3 and
/// x = 9) and is blocked, while the bottom band (y < 4) sees across.
/// Every vertex triple is non-collinear and no walls intersect, so the
/// ring is a valid simple polygon (isSimplePolygon accepts it — pinned by
/// the fixture's REQUIRE in makeRoom).
std::vector<Vec2> roomU() {
  return {{0.0f, 0.0f},
          {12.0f, 0.0f},
          {12.0f, 12.0f},
          {9.0f, 12.0f},
          {9.0f, 4.0f},
          {3.0f, 4.0f},
          {3.0f, 12.0f},
          {0.0f, 12.0f}};
}

/// Build a valid room definition or fail the test.
RoomDefinition makeRoom(const std::vector<Vec2> &vertices,
                        const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  return std::move(*def);
}

/// Register a room in a world's blueprint.
RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name = "room") {
  const RoomDefinition def = makeRoom(vertices, name);
  RoomId id;
  REQUIRE(world.blueprint().addRoom(def, id) == Status::kOk);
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

/// One line per recorded event, for order assertions and run comparison.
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
        } else if constexpr (std::is_same_v<T, ObservationMade>) {
          const Observation &o = e.observation;
          return "Observed(" + std::to_string(o.observer.raw()) + "," +
                 std::to_string(o.observed.raw()) + "," +
                 std::to_string(o.room.raw()) + "," +
                 std::to_string(o.position.x) + "," +
                 std::to_string(o.position.y) + "," +
                 std::to_string(static_cast<int>(o.reason)) + ")";
        } else {
          return "Other"; // Actions, ThreatDetected, Movement trio.
        }
      },
      event);
}

/// The ObservationMade entries among the recorder's, in delivery order.
std::vector<EventRecorder::Entry> observations(const SimHarness &harness) {
  std::vector<EventRecorder::Entry> out;
  for (const auto &entry : harness.recorder().entries()) {
    if (std::holds_alternative<ObservationMade>(entry.event)) {
      out.push_back(entry);
    }
  }
  return out;
}

/// The Observation payload of a recorded ObservationMade entry.
const Observation &obsAt(const EventRecorder::Entry &entry) {
  return std::get<ObservationMade>(entry.event).observation;
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// Two 10×10 rooms sharing an edge, one door at t = 0.5 (the
/// two_rooms_door.json geometry, programmatic). updatePerception (and, for
/// the integration case, updateMovement) registered; step is 1 second.
struct TwoRoomPerception {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;

  TwoRoomPerception() : harness(kPerceptionSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
  }

  /// Register the perception system (the movement system is registered by
  /// the integration test only).
  void withPerception() { harness.addSystem(updatePerception); }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

/// The concave U-room fixture (D1): one room, perception registered.
struct URoomPerception {
  SimHarness harness;
  RoomId room;
  AgentDefinitionId guard;

  URoomPerception() : harness(kPerceptionSeed) {
    WorldState &world = harness.world();
    room = addRoom(world, roomU(), "U");
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    harness.addSystem(updatePerception);
  }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

/// The wide-room fixture (range boundaries): one 20×10 room, perception
/// registered.
struct WideRoomPerception {
  SimHarness harness;
  RoomId room;
  AgentDefinitionId guard;

  WideRoomPerception() : harness(kPerceptionSeed) {
    WorldState &world = harness.world();
    room = addRoom(world, roomWide(), "Wide");
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    harness.addSystem(updatePerception);
  }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

/// Empty 10×10 room fixture for rule-level tests that need no system.
struct PlainWorld {
  SimHarness harness;
  RoomId room;
  AgentDefinitionId guard;

  PlainWorld() : harness(kPerceptionSeed) {
    WorldState &world = harness.world();
    room = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
  }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

} // namespace

// ---------------------------------------------------------------------------
// R3: spawn attaches the same-room senses; queries are fail-safe
// ---------------------------------------------------------------------------

TEST_CASE("Perception: spawn attaches same-room Senses; queries are "
          "fail-safe",
          "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});

  // R3: non-null from spawn, holding exactly the M1 capability set.
  const Senses *senses = findSenses(world, id);
  REQUIRE(senses != nullptr);
  REQUIRE(senses->kinds.size() == 1u);
  REQUIRE(senses->has(ObservationKind::kSameRoom));
  REQUIRE_FALSE(senses->has(static_cast<ObservationKind>(999)));

  // Fail-safe queries: invalid and garbage tokens and live non-agents all
  // answer nullptr — never throw.
  REQUIRE(findSenses(world, EntityId(999)) == nullptr);
  REQUIRE(findSenses(world, invalidId<EntityId>()) == nullptr);
  const EntityId plain = fx.harness.spawn(); // a bare entity, no components
  REQUIRE(findSenses(world, plain) == nullptr);
  REQUIRE(fx.harness.destroy(plain) == Status::kOk);
  REQUIRE(findSenses(world, id) != nullptr); // still there

  const CharacterId doomed = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  REQUIRE(world.entities().destroy(doomed) == Status::kOk);
  REQUIRE(findSenses(world, doomed) == nullptr); // stale: gone, no dangling
}

// ---------------------------------------------------------------------------
// AC: detection produces observations — successful detection, stamped
// ---------------------------------------------------------------------------

TEST_CASE("Perception: same-room detection produces stamped observations "
          "both ways",
          "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();
  WorldState &world = fx.world();

  const CharacterId a = fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomA, {7.0f, 5.0f});

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  const std::vector<EventRecorder::Entry> obs = observations(fx.harness);
  REQUIRE(obs.size() == 2u); // a sees b, b sees a — one record per direction

  // Observers run in token order (a was spawned first; no slot churn in
  // this fixture — token order is version-major, a total deterministic
  // order either way).
  const Observation &ab = obsAt(obs[0]);
  REQUIRE(ab.observer == a);
  REQUIRE(ab.observed == b);
  REQUIRE(ab.room == fx.roomA);
  REQUIRE(ab.position.x == 7.0f); // the observed entity's position
  REQUIRE(ab.position.y == 5.0f);
  REQUIRE(ab.reason == ObservationKind::kSameRoom); // R2
  REQUIRE(ab.confidence == kDefaultObservationConfidence); // D3
  REQUIRE(ab.time == world.now()); // R5: stamped at generation

  const Observation &ba = obsAt(obs[1]);
  REQUIRE(ba.observer == b);
  REQUIRE(ba.observed == a);
  REQUIRE(ba.position.x == 3.0f);
  REQUIRE(ba.reason == ObservationKind::kSameRoom);
}

// ---------------------------------------------------------------------------
// AC: characters detect entities only when the rules allow it
// ---------------------------------------------------------------------------

TEST_CASE("Perception: characters in different rooms do not observe each "
          "other",
          "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();

  // Close in coordinate terms, but the room gate is what matters: a and b
  // sit 1 m apart across the shared wall line, in different rooms. (Note
  // the shared wall also blocks the sightline here — the gate is isolated
  // from LOS by the overlapping-room test below, which is the case where
  // only the room gate can decide.)
  const CharacterId a = fx.spawnGuard(fx.roomA, {9.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomB, {11.0f, 5.0f});
  (void)a;
  (void)b;

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).empty());
}

TEST_CASE("Perception: the room gate holds where line of sight would not "
          "(overlapping rooms)",
          "[perception]") {
  // The isolating case for the room gate: rooms whose interiors overlap
  // geometrically (nothing in RoomDefinition validation forbids it), with
  // observer and target close together, in range, and with a sightline
  // that crosses NO wall of the observer's room. Here only the room
  // comparison can block the detection — delete it and this test fails.
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // Room B overlaps room A's interior (A: [0,10]², B: [5,15]²).
  const RoomId roomB =
      addRoom(world,
              {{5.0f, 5.0f}, {15.0f, 5.0f}, {15.0f, 15.0f}, {5.0f, 15.0f}},
              "B");

  const CharacterId inA = fx.spawnGuard({6.0f, 6.0f}); // strictly inside A
  CharacterId inB;
  REQUIRE(spawnCharacter(world, fx.guard, roomB, {8.0f, 6.0f}, inB) ==
          Status::kOk); // strictly inside B

  // The configuration is sound for every gate except the room one:
  // in range (2 m < 10 m) and the sightline crosses no wall of room A.
  REQUIRE(distance(findAgent(world, inA)->position,
                   findAgent(world, inB)->position) < kPerceptionRange);
  REQUIRE(hasLineOfSight(world, fx.room, {6.0f, 6.0f}, {8.0f, 6.0f}));

  // ... yet the room gate blocks both directions: different RoomIds.
  REQUIRE(detectSameRoom(world, inA).empty());
  REQUIRE(detectSameRoom(world, inB).empty());

  // Moving the target into room A (same position, new room association)
  // flips the answer — the gate is the room, not the geometry.
  REQUIRE(setLocation(world, inB, fx.room, {8.0f, 6.0f}) == Status::kOk);
  REQUIRE(detectSameRoom(world, inA).size() == 1u);
  REQUIRE(detectSameRoom(world, inB).size() == 1u);
}

TEST_CASE("Perception: range boundary is inclusive; beyond range nothing "
          "is observed",
          "[perception]") {
  WideRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // Exactly kPerceptionRange apart (10 m, horizontal, in a 20×10 room):
  // the inclusive boundary detects.
  const CharacterId a = fx.spawnGuard({5.0f, 5.0f});
  const CharacterId b = fx.spawnGuard({15.0f, 5.0f});
  REQUIRE(distance(findAgent(world, a)->position,
                   findAgent(world, b)->position) == kPerceptionRange);

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).size() == 2u);

  // Nudge b beyond the range: the next step produces nothing new.
  REQUIRE(setLocation(world, b, fx.room, {15.5f, 5.0f}) == Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).size() == 2u);

  // Rule-level agreement on the same configuration.
  REQUIRE(detectSameRoom(world, a).empty());
}

TEST_CASE("Perception: self is never observed", "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();

  fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).empty());

  // And the rule agrees, on a world holding exactly one character.
  PlainWorld fresh;
  SIM_HARNESS_CONTEXT(fresh.harness);
  const CharacterId alone = fresh.spawnGuard({5.0f, 5.0f});
  REQUIRE(detectSameRoom(fresh.world(), alone).empty());
}

TEST_CASE("Perception: concave rooms block line of sight; clear sight "
          "detects (D1)",
          "[perception]") {
  URoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // Same room, in range (9 m < 10 m), but the notch walls (x = 3, x = 9)
  // stand between the arms' occupants at y = 8.
  const CharacterId left = fx.spawnGuard({1.5f, 8.0f});
  const CharacterId right = fx.spawnGuard({10.5f, 8.0f});

  REQUIRE_FALSE(hasLineOfSight(world, fx.room, {1.5f, 8.0f}, {10.5f, 8.0f}));
  REQUIRE(detectSameRoom(world, left).empty());
  REQUIRE(detectSameRoom(world, right).empty());

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).empty());

  // The bottom band sees across: move BOTH occupants to y = 2 (moving
  // only one would leave the other's sightline crossing the notch wall).
  REQUIRE(setLocation(world, left, fx.room, {1.5f, 2.0f}) == Status::kOk);
  REQUIRE(setLocation(world, right, fx.room, {10.5f, 2.0f}) == Status::kOk);
  REQUIRE(hasLineOfSight(world, fx.room, {1.5f, 2.0f}, {10.5f, 2.0f}));

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  const std::vector<EventRecorder::Entry> obs = observations(fx.harness);
  REQUIRE(obs.size() == 2u); // now both directions
  REQUIRE(obsAt(obs[0]).observer == left);
  REQUIRE(obsAt(obs[0]).observed == right);
  REQUIRE(obsAt(obs[1]).observer == right);
  REQUIRE(obsAt(obs[1]).observed == left);
}

// ---------------------------------------------------------------------------
// AC: perception does not automatically share information
// ---------------------------------------------------------------------------

TEST_CASE("Perception: detection stays with its observer — no automatic "
          "sharing",
          "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();
  WorldState &world = fx.world();

  // a and b perceive each other in room A; c in room B must gain nothing
  // about either of them — no record names c as observer, and none of a/b's
  // records are visible to c (there is no channel: records address one
  // observer, and perception stores nothing).
  const CharacterId a = fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomA, {7.0f, 5.0f});
  const CharacterId c = fx.spawnGuard(fx.roomB, {15.0f, 5.0f});
  (void)a;
  (void)b;

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  const std::vector<EventRecorder::Entry> obs = observations(fx.harness);
  REQUIRE(obs.size() == 2u); // only a<->b
  for (const auto &entry : obs) {
    REQUIRE(obsAt(entry).observer != c); // c observes nothing
    REQUIRE(obsAt(entry).observed != c); // and is never observed by others
  }

  // c's own rule view is empty too — the seam shows c the world, but c's
  // room gate admits nothing.
  REQUIRE(detectSameRoom(world, c).empty());
}

// ---------------------------------------------------------------------------
// Capability gating (R2/R3): no senses, no observation
// ---------------------------------------------------------------------------

TEST_CASE("Perception: detection is capability-gated — emptied Senses "
          "observe nothing",
          "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();
  WorldState &world = fx.world();

  const CharacterId a = fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomA, {7.0f, 5.0f});

  // Empty a's capability set through the documented entt seam: a remains
  // an observable agent (b still sees it), but a observes nothing.
  entt::entity handle{};
  REQUIRE(EntityRegistry::tokenToEntt(a, handle));
  world.entities().enttRegistry().get<Senses>(handle).kinds.clear();

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  const std::vector<EventRecorder::Entry> obs = observations(fx.harness);
  REQUIRE(obs.size() == 1u); // only b -> a survives
  REQUIRE(obsAt(obs[0]).observer == b);
  REQUIRE(obsAt(obs[0]).observed == a);
}

// ---------------------------------------------------------------------------
// Fail-safe posture: invalid tokens, non-agents, destruction
// ---------------------------------------------------------------------------

TEST_CASE("Perception: rules are fail-safe on invalid tokens and non-"
          "agents",
          "[perception]") {
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // Invalid and garbage observer tokens: empty results, never throw.
  REQUIRE(detectSameRoom(world, invalidId<EntityId>()).empty());
  REQUIRE(detectSameRoom(world, EntityId(999)).empty());

  // A bare entity in the same "room" is not observable (no agent state) and
  // has no senses: neither a target nor an observer.
  const EntityId plain = fx.harness.spawn();
  REQUIRE(findObservables(world).empty());

  const CharacterId guard = fx.spawnGuard({5.0f, 5.0f});
  const std::vector<EntityId> observables = findObservables(world);
  REQUIRE(observables.size() == 1u);
  REQUIRE(observables[0] == guard); // the seam answers agents only (R1)

  REQUIRE(detectSameRoom(world, plain).empty());
  REQUIRE(fx.harness.destroy(plain) == Status::kOk);

  // The system itself is silent on a world with no observation targets:
  // whatever is already queued (unresolved lifecycle events) stays queued,
  // and perception adds nothing.
  const std::size_t pendingBefore = world.events().pending();
  updatePerception(world);
  REQUIRE(world.events().pending() == pendingBefore);
}

TEST_CASE("Perception: destroying entities mid-run is silent and safe",
          "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();
  WorldState &world = fx.world();

  const CharacterId a = fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomA, {7.0f, 5.0f});

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).size() == 2u);

  // Destroy the observed: no further observations, no crash, no dangling.
  REQUIRE(world.entities().destroy(b) == Status::kOk);
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);
  REQUIRE(observations(fx.harness).size() == 2u);

  // Destroy the observer: the survivor observes nothing.
  REQUIRE(world.entities().destroy(a) == Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).size() == 2u);
}

// ---------------------------------------------------------------------------
// Fail-closed: non-finite positions injected through the entt seam
// ---------------------------------------------------------------------------

TEST_CASE("Perception: non-finite positions injected via the seam fail "
          "closed",
          "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();
  WorldState &world = fx.world();

  const CharacterId a = fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomA, {7.0f, 5.0f});

  // Inject a NaN position directly into b's component: every public write
  // path rejects non-finite positions (spawnCharacter/setLocation via
  // pointInPolygon), so this is reachable only through the documented entt
  // seam — but the gates must still fail shut, not open (NaN compares
  // false against every bound).
  entt::entity handle{};
  REQUIRE(EntityRegistry::tokenToEntt(b, handle));
  world.entities().enttRegistry()
      .get<CharacterState>(handle)
      .agent.position.x = std::numeric_limits<float>::quiet_NaN();

  REQUIRE(detectSameRoom(world, a).empty());
  REQUIRE(detectSameRoom(world, b).empty());
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).empty());

  // Recovery: a finite position restores detection.
  world.entities().enttRegistry()
      .get<CharacterState>(handle)
      .agent.position.x = 7.0f;
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).size() == 2u);
}

// ---------------------------------------------------------------------------
// The observables seam: standalone AgentState agents, dual-component dedup
// ---------------------------------------------------------------------------

TEST_CASE("Perception: the observables seam covers standalone AgentState "
          "agents; dual-component entities appear once",
          "[perception]") {
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  auto &registry = world.entities().enttRegistry();

  // A standalone agent: a bare entity carrying a standalone AgentState and
  // Senses — the shape future agent kinds (SIM-039 threats) extend the
  // seam with (R1). Seam path 2 of findObservables, exercised directly.
  const EntityId standalone = world.entities().create();
  entt::entity handle{};
  REQUIRE(EntityRegistry::tokenToEntt(standalone, handle));
  registry.emplace<AgentState>(handle, AgentState{fx.room, {5.0f, 5.0f}});
  registry.emplace<Senses>(
      handle, Senses{{ObservationKind::kSameRoom}, {}});

  const std::vector<EntityId> observables = findObservables(world);
  REQUIRE(observables.size() == 1u);
  REQUIRE(observables[0] == standalone);

  // The character sees it, and it sees the character back.
  const CharacterId guard = fx.spawnGuard({7.0f, 5.0f});
  const std::vector<Observation> seen = detectSameRoom(world, guard);
  REQUIRE(seen.size() == 1u);
  REQUIRE(seen[0].observed == standalone);
  REQUIRE(detectSameRoom(world, standalone).size() == 1u);
  REQUIRE(detectSameRoom(world, standalone)[0].observed == guard);

  // An entity carrying BOTH components (a character with a standalone
  // AgentState bolted on through the seam) appears once in the seam — and
  // findAgent's precedence (composed state wins) decides the snapshot.
  entt::entity guardHandle{};
  REQUIRE(EntityRegistry::tokenToEntt(guard, guardHandle));
  registry.emplace<AgentState>(guardHandle,
                               AgentState{fx.room, {9.0f, 9.0f}});
  REQUIRE(findObservables(world).size() == 2u); // standalone + guard, once each
  const std::vector<Observation> seenAgain =
      detectSameRoom(world, standalone);
  REQUIRE(seenAgain.size() == 1u);
  REQUIRE(seenAgain[0].observed == guard);
  REQUIRE(seenAgain[0].position.x == 7.0f); // composed state wins, not 9.0
}

// ---------------------------------------------------------------------------
// D4: repeated calls without time advancement re-emit (accepted consequence)
// ---------------------------------------------------------------------------

TEST_CASE("Perception: repeated calls without time advancement re-emit "
          "(D4)",
          "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
  fx.spawnGuard(fx.roomA, {7.0f, 5.0f});

  // The dedup set is per-invocation, not cross-call: perception samples on
  // every run, so a second call without advancing time re-emits the same
  // observations (D4's documented consequence — pinned so a regression
  // that hoisted the dedup set cannot pass silently).
  const std::size_t before = world.events().pending();
  updatePerception(world);
  REQUIRE(world.events().pending() == before + 2u); // a<->b
  updatePerception(world);
  REQUIRE(world.events().pending() == before + 4u); // again, duplicated
}

// ---------------------------------------------------------------------------
// Fail-safe: rooms without a compiled runtime have no sight
// ---------------------------------------------------------------------------

TEST_CASE("Perception: a room added after compile has no sight until "
          "recompile (fail-safe)",
          "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();
  WorldState &world = fx.world();

  // Add a room to the blueprint WITHOUT recompiling: spawn validation
  // passes (it checks the blueprint), but the room has no runtime form —
  // "no runtime, no sight".
  const RoomId extra = addRoom(world, roomSquare(30.0f, 0.0f), "Extra");
  const CharacterId a = fx.spawnGuard(extra, {33.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(extra, {37.0f, 5.0f});
  (void)a;
  (void)b;

  REQUIRE_FALSE(hasLineOfSight(world, extra, {33.0f, 5.0f}, {37.0f, 5.0f}));
  REQUIRE(detectSameRoom(world, a).empty());
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).empty());

  // Recompiling brings the room's runtime into existence: sight resumes.
  world.environment().compile(world.blueprint());
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).size() == 2u);
}

// ---------------------------------------------------------------------------
// Geometry corner: co-located characters (zero-length sightline)
// ---------------------------------------------------------------------------

TEST_CASE("Perception: co-located characters detect each other (zero-length "
          "sightline)",
          "[perception]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();

  // Reachable through the public API: e.g. two characters crossing the
  // same door both land on the identical entry waypoint. The degenerate
  // segment has no length, never touches a wall, and the pair detects.
  fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  fx.spawnGuard(fx.roomA, {5.0f, 5.0f});

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).size() == 2u);
}

// ---------------------------------------------------------------------------
// Determinism (the SIM-012 rule applied to observation streams)
// ---------------------------------------------------------------------------

TEST_CASE("Perception: two identical runs produce bit-identical recorder "
          "output",
          "[perception]") {
  // One scenario builder, two fresh harnesses, same named seed: the whole
  // event stream (spawns, observations) must match. No harness-context
  // macro inside the builder: the harness is constructed in a helper
  // scope, so this test relies on its named seed and the direct run
  // comparison (the harness convention for such tests).
  auto run = []() {
    SimHarness harness(kPerceptionSeed);
    WorldState &world = harness.world();
    const RoomId roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    const RoomId roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    const AgentDefinitionId guard = addDefinition(world);
    harness.addSystem(updatePerception);

    CharacterId a;
    REQUIRE(spawnCharacter(world, guard, roomA, {3.0f, 5.0f}, a) ==
            Status::kOk);
    CharacterId b;
    REQUIRE(spawnCharacter(world, guard, roomA, {7.0f, 5.0f}, b) ==
            Status::kOk);
    CharacterId c;
    REQUIRE(spawnCharacter(world, guard, roomB, {15.0f, 5.0f}, c) ==
            Status::kOk);
    (void)b;
    (void)c;

    REQUIRE(harness.runSteps(3) == Status::kOk);

    std::vector<std::string> lines;
    for (const auto &entry : harness.recorder().entries()) {
      lines.push_back(describe(entry.event));
    }
    return lines;
  };

  const std::vector<std::string> first = run();
  const std::vector<std::string> second = run();
  REQUIRE(first == second);
  REQUIRE_FALSE(first.empty()); // the scenario actually produced events
}

// ---------------------------------------------------------------------------
// No-op guarantees
// ---------------------------------------------------------------------------

TEST_CASE("Perception: an empty world produces nothing and fails "
          "nothing",
          "[perception]") {
  SimHarness harness(kPerceptionSeed);
  SIM_HARNESS_CONTEXT(harness);
  WorldState &world = harness.world();
  addRoom(world, roomSquare(0.0f, 0.0f), "A");
  world.environment().compile(world.blueprint());

  harness.addSystem(updatePerception);
  REQUIRE(harness.runSteps(2) == Status::kOk);
  REQUIRE(harness.recorder().entries().empty()); // not even EntityCreated
  updatePerception(world); // direct call on the empty world
  REQUIRE(world.events().pending() == 0u);
}

// ---------------------------------------------------------------------------
// Integration: perception beside movement (SIM-016 owns the ordering; this
// pins only that the two systems coexist and perception tracks position)
// ---------------------------------------------------------------------------

TEST_CASE("Perception: observations track a moving character across rooms",
          "[perception][movement]") {
  TwoRoomPerception fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  // Movement first, perception second: the registered order is the run
  // order (SIM-004) — b's step position is what perception sees.
  fx.harness.addSystem(updateMovement);
  fx.harness.addSystem(updatePerception);

  const CharacterId a = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomA, {8.0f, 5.0f});
  (void)a;

  // b requests the A->B route; the standard caller flow (R5 precedent).
  std::vector<RoomId> path;
  std::vector<NavigationEdge> edges;
  REQUIRE(world.environment().findPath(fx.roomA, fx.roomB, path, edges) ==
          PathResult::kOk);
  REQUIRE(startMovement(world, b, edges) == Status::kOk);

  // Steps 1-2: b is still in room A (1 m/s; the crossing completes at
  // 2.25 s) — both directions observed each step = 4 records.
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);
  REQUIRE(observations(fx.harness).size() == 4u);

  // Step 3: b has crossed into room B — the room gate closes the sight.
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(observations(fx.harness).size() == 4u);
}