// SIM-021: Objective candidate generation tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan of
// docs/proposals/sim-021-objective-candidate-generation.md: candidate
// generation and scoring are separate responsibilities (AC1 — case 10's
// structural pin; no score exists anywhere in the set); candidates are
// based on agent knowledge and state (AC2 — cases 6, 7: the
// belief-beats-truth pin and the foreign-knowledge irrelevance pin);
// invalid candidates are excluded or explicitly marked (AC3 — cases 3, 4,
// 5: validity exclusion, the sweep's endings, the premise filter); and
// candidate generation can be tested independently (AC4 — every case runs
// on the manual harness, no turn-system wiring; case 11 is the stage
// end-to-end). Also pins the set's snapshot semantics (case 9), the
// determinism story (case 8, two-world bit-identity), the held/generated
// asymmetry (case 6) and the fail-safe posture (case 10). See
// docs/systems/objectives.md.

#include "barricade/world/objective_candidates.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <entt/entity/registry.hpp>

#include <catch.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the candidates suite (committed tests use explicit named
/// seeds, per the harness convention).
constexpr std::uint64_t kCandidatesSeed = 0xCA1DA7E5ULL;

// ---------------------------------------------------------------------------
// Structural asserts (the SIM-017/018/019/020 pattern continued)
// ---------------------------------------------------------------------------

static_assert(std::is_aggregate_v<ObjectiveCandidateSet>,
              "ObjectiveCandidateSet must be an aggregate — the set is data "
              "(SIM-021 §3.2); no score field exists (AC1, §3.7)");
static_assert(std::is_trivially_copyable_v<ObjectiveEntry>,
              "the set copies held entries by value — the payload must be a "
              "plain value");
static_assert(std::is_trivially_copyable_v<ObjectiveCandidate>,
              "the set copies generated entries by value — the payload must "
              "be a plain value");

// ---------------------------------------------------------------------------
// Shape fixtures (the generation suite's shapes, programmatic)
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

/// A definition of the given type with the SIM-017 member defaults.
ObjectiveDefinition defOf(ObjectiveType type) {
  ObjectiveDefinition def;
  def.type = type;
  return def;
}

// ---------------------------------------------------------------------------
// Snapshot helpers (the generation suite's, for the "unchanged" comparisons)
// ---------------------------------------------------------------------------

/// One held entry's observable facts — enough to pin "byte-identical" for
/// the set-comparison checks (ids are unique, so a swapped slot cannot
/// hide).
struct SlotSnap {
  bool held = false;
  ObjectiveId id{};
  float priority = 0.0f;
  ObjectiveStatus status = ObjectiveStatus::kActive;
  float progress = 0.0f;
  ObjectiveSlot slot = ObjectiveSlot::kPrimary;
  ObjectiveSource source = ObjectiveSource::kPlayer;
  ObjectiveType type = ObjectiveType::kMoveToLocation;
  EntityId targetEntity = invalidId<EntityId>();
};

SlotSnap snapOfEntry(const ObjectiveEntry &entry) {
  SlotSnap snap{true,  entry.instance.id,        entry.priority,
                entry.instance.status,           entry.instance.progress,
                entry.slot,                      entry.instance.source,
                entry.instance.definition.type,  invalidId<EntityId>()};
  if (std::holds_alternative<EntityTarget>(entry.instance.target)) {
    snap.targetEntity = std::get<EntityTarget>(entry.instance.target).entity;
  }
  return snap;
}

/// The agent's whole holding as three slot snapshots (storage order:
/// primary, secondary[0], secondary[1]).
std::array<SlotSnap, 3> snapshotSet(const ObjectiveManager &mgr,
                                    const WorldState &world,
                                    CharacterId owner) {
  std::array<SlotSnap, 3> out{};
  const ObjectiveSet *set = mgr.findSet(world, owner);
  if (set == nullptr) {
    return out;
  }
  const std::optional<ObjectiveEntry> *slots[3] = {
      &set->primary, &set->secondaries[0], &set->secondaries[1]};
  for (std::size_t i = 0; i < 3; ++i) {
    if (slots[i]->has_value()) {
      out[i] = snapOfEntry(**slots[i]);
    }
  }
  return out;
}

/// One generated candidate's observable facts (the set-side mirror of
/// SlotSnap).
struct GenSnap {
  ObjectiveType type = ObjectiveType::kMoveToLocation;
  float priority = 0.0f;
  GenerationRuleId rule = GenerationRuleId::kCount;
  EntityId targetEntity = invalidId<EntityId>();
};

GenSnap snapOfCandidate(const ObjectiveCandidate &candidate) {
  GenSnap snap;
  snap.type = candidate.definition.type;
  snap.priority = candidate.priority;
  snap.rule = candidate.rule;
  if (std::holds_alternative<EntityTarget>(candidate.target)) {
    snap.targetEntity = std::get<EntityTarget>(candidate.target).entity;
  }
  return snap;
}

/// Bit-identity for floats (the -0.0/0.0 pair and denormals included —
/// == would call them equal).
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

bool snapEqual(const SlotSnap &a, const SlotSnap &b) {
  return a.held == b.held && a.id == b.id && bitsEqual(a.priority, b.priority) &&
         a.status == b.status && bitsEqual(a.progress, b.progress) &&
         a.slot == b.slot && a.source == b.source && a.type == b.type &&
         a.targetEntity == b.targetEntity;
}

bool setsEqual(const std::array<SlotSnap, 3> &a,
               const std::array<SlotSnap, 3> &b) {
  for (std::size_t i = 0; i < 3; ++i) {
    if (!snapEqual(a[i], b[i])) {
      return false;
    }
  }
  return true;
}

bool genSnapEqual(const GenSnap &a, const GenSnap &b) {
  return a.type == b.type && bitsEqual(a.priority, b.priority) &&
         a.rule == b.rule && a.targetEntity == b.targetEntity;
}

/// The objective events' footprint: the ordered (objective, owner[, reason])
/// tuples of every ObjectiveStarted / ObjectiveAbandoned delivered so far —
/// a run's or a sweep's whole event footprint.
struct EventFootprint {
  std::vector<std::tuple<std::uint64_t, std::uint64_t>> started;
  std::vector<std::tuple<std::uint64_t, std::uint64_t, int>> abandoned;
};

EventFootprint eventFootprintOf(const EventRecorder &recorder) {
  EventFootprint fp;
  for (const ObjectiveStarted &event : recorder.ofType<ObjectiveStarted>()) {
    fp.started.emplace_back(event.objective.raw(), event.owner.raw());
  }
  for (const ObjectiveAbandoned &event :
       recorder.ofType<ObjectiveAbandoned>()) {
    fp.abandoned.emplace_back(event.objective.raw(), event.owner.raw(),
                              static_cast<int>(event.reason));
  }
  return fp;
}

bool eventFootprintEqual(const EventFootprint &a, const EventFootprint &b) {
  return a.started == b.started && a.abandoned == b.abandoned;
}

/// The whole observable footprint of one agent's world: holdings, evaluation
/// set, event stream — the determinism comparison's unit (the harness is
/// non-copyable, so the footprint is extracted while the world is alive,
/// the generation suite's pattern). The extractor (`footprintOf`) is
/// defined after the fixture.
struct RunFootprint {
  std::array<SlotSnap, 3> holdings;
  std::vector<SlotSnap> setHeld;
  std::vector<GenSnap> setGenerated;
  EventFootprint events;
};

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

/// Two 10×10 rooms sharing an edge with one door, the blueprint compiled,
/// the knowledge subscriber installed, and three characters spawned:
/// alpha {2,5} and beta {8,5} in room A (mutually visible: 6 m apart,
/// within kPerceptionRange = 10), gamma {15,5} in room B (never visible
/// from A — same-room vision is the only kind). No systems are registered
/// on the scheduler: every system is called manually (updatePerception,
/// generatePersonalObjectives are free functions), and harness.step()
/// advances time alone — which is what makes the staleness and movement
/// cases precise. (The generation suite's fixture shape, programmatic —
/// the candidates layer adds no systems of its own under the D1-A wiring
/// ruling, so nothing new needs registering.)
struct CandidatesWorld {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;
  CharacterId alpha; // roomA {2,5}
  CharacterId beta;  // roomA {8,5}
  CharacterId gamma; // roomB {15,5}

  CandidatesWorld() : harness(kCandidatesSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    CharacterId id;
    REQUIRE(spawnCharacter(world, guard, roomA, {2.0f, 5.0f}, id) ==
            Status::kOk);
    alpha = id;
    REQUIRE(spawnCharacter(world, guard, roomA, {8.0f, 5.0f}, id) ==
            Status::kOk);
    beta = id;
    REQUIRE(spawnCharacter(world, guard, roomB, {15.0f, 5.0f}, id) ==
            Status::kOk);
    gamma = id;
    // The belief installer, once per world, before the first resolve (the
    // installKnowledge contract).
    installKnowledge(world);
    // Flush the spawns' EntityCreated so pending() == 0 is a clean
    // baseline for "nothing was published".
    resolveAll();
  }

  WorldState &world() { return harness.world(); }
  const WorldState &world() const { return harness.world(); }
  const EventRecorder &recorder() const { return harness.recorder(); }
  ObjectiveManager &manager() { return harness.world().objectives(); }

  /// Flush every queued event so `pending() == 0` is a clean baseline.
  void resolveAll() { world().events().resolve(world()); }

  /// Resolve and drop the log — the "zero events" baseline.
  void settle() {
    resolveAll();
    harness.recorder().clear();
  }

  /// One perception pass + resolution: publishes this turn's observations
  /// and installs the beliefs (phase-4 + phase-5, hand-driven).
  void perceiveAndResolve() {
    updatePerception(world());
    resolveAll();
  }

  /// One generation run + resolution: the events a run commits are
  /// delivered (the recorder reads delivered events only — the same rule
  /// the scheduler's phase 5 enforces in a real turn).
  void generateAndResolve() {
    generatePersonalObjectives(world());
    resolveAll();
  }

  /// Advance simulation time by \c steps one-second steps with no systems
  /// registered — time moves, beliefs age, nothing else happens. The pool
  /// is NOT cleared (only a generation run clears it), which is what makes
  /// the premise-staleness cases precise.
  void advanceSteps(int steps) {
    for (int i = 0; i < steps; ++i) {
      REQUIRE(harness.step() == Status::kOk);
    }
  }

  /// Walk \c who to \c room through the door graph, calling the movement
  /// system manually; REQUIREs arrival within a generous bound (1 m per
  /// turn at kDefaultMovementSpeed; the bound absorbs the bound geometry).
  void walkTo(CharacterId who, RoomId room) {
    // SIM-028: interpretOrder now commits an intention (objective), not a
    // route — this setup helper commits the movement directly (the same
    // findPath + startMovement the order path used to do inline; initial
    // route selection is now the move action's job, SIM-024/SIM-028).
    const AgentState *start = findAgent(world(), who);
    REQUIRE(start != nullptr);
    if (start->room == room) {
      return; // Already there — the kAlreadyTrue no-op, preserved.
    }
    std::vector<RoomId> path;
    std::vector<NavigationEdge> route;
    REQUIRE(world().environment().findPath(start->room, room, path, route) ==
            PathResult::kOk);
    REQUIRE(startMovement(world(), who, std::move(route)) == Status::kOk);
    for (int i = 0; i < 200; ++i) {
      // Time must advance for the movement budget to exist (the movement
      // system's elapsed-time accounting): the harness has no systems
      // registered, so step() moves the clock alone.
      REQUIRE(harness.step() == Status::kOk);
      updateMovement(world());
      resolveAll();
      const AgentState *state = findAgent(world(), who);
      REQUIRE(state != nullptr);
      if (state->room == room) {
        return;
      }
    }
    FAIL("walkTo: never arrived");
  }

  /// Insert a kStay objective; REQUIREs kInserted; returns the id.
  ObjectiveId insertStay(CharacterId who, float priority,
                         ObjectiveSource source = ObjectiveSource::kPlayer) {
    ObjectiveId id;
    REQUIRE(manager().insertObjective(world(), who, defOf(ObjectiveType::kStay),
                                      StayTarget{}, source, priority, id) ==
            ObjectiveInsertResult::kInserted);
    return id;
  }

  /// Fill \c who's set to capacity with kPlayer kStay objectives.
  void fillWithPlayerStays(CharacterId who) {
    insertStay(who, 1.0f);
    insertStay(who, 2.0f);
    insertStay(who, 3.0f);
  }

  /// Suspend \c id; REQUIREs kApplied. (Suspension never cascades and the
  /// slot keeps its occupant — SIM-019 D7.)
  void suspend(ObjectiveId id) {
    REQUIRE(manager().suspendObjective(world(), id) ==
            ObjectiveHoldResult::kApplied);
  }

  /// Destroy \c who's entity; REQUIREs kOk. The established invalidity
  /// construction (the manager suite's pattern): a destroyed character's
  /// token is unresolvable (generational), so every kFollow target dies and
  /// the dead owner's holdings go invisible.
  void destroy(CharacterId who) {
    REQUIRE(world().entities().destroy(EntityId(who)) == Status::kOk);
  }
};

RunFootprint footprintOf(CandidatesWorld &fx, CharacterId agent) {
  RunFootprint fp;
  fp.holdings = snapshotSet(fx.manager(), fx.world(), agent);
  const ObjectiveCandidateSet set =
      collectObjectiveCandidates(fx.world(), agent);
  for (const ObjectiveEntry &entry : set.held) {
    fp.setHeld.push_back(snapOfEntry(entry));
  }
  for (const ObjectiveCandidate &candidate : set.generated) {
    fp.setGenerated.push_back(snapOfCandidate(candidate));
  }
  fp.events = eventFootprintOf(fx.recorder());
  return fp;
}

bool footprintEqual(const RunFootprint &a, const RunFootprint &b) {
  if (!setsEqual(a.holdings, b.holdings)) {
    return false;
  }
  if (a.setHeld.size() != b.setHeld.size() ||
      a.setGenerated.size() != b.setGenerated.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.setHeld.size(); ++i) {
    if (!snapEqual(a.setHeld[i], b.setHeld[i])) {
      return false;
    }
  }
  for (std::size_t i = 0; i < a.setGenerated.size(); ++i) {
    if (!genSnapEqual(a.setGenerated[i], b.setGenerated[i])) {
      return false;
    }
  }
  return eventFootprintEqual(a.events, b.events);
}

/// Collect one agent's set — a thin wrapper for the common cases (the
/// fail-safe cases call the raw function with invalid tokens directly).
ObjectiveCandidateSet collect(const CandidatesWorld &fx, CharacterId agent) {
  return collectObjectiveCandidates(fx.world(), agent);
}

// ---------------------------------------------------------------------------
// Case 1 — mechanism: the pair meets — holdings + pool into one set
// ---------------------------------------------------------------------------

TEST_CASE("candidates: collection presents holdings and pool candidates as "
          "one set",
          "[candidates]") {
  CandidatesWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);

  // alpha: full set of player stays (ids issued first) -> the generated
  // kFollow is rejected to the pool; beta: empty set -> the generated
  // kFollow commits.
  fx.fillWithPlayerStays(fx.alpha);
  fx.perceiveAndResolve(); // alpha believes beta; beta believes alpha.
  fx.settle();
  fx.generateAndResolve();

  // The pool holds alpha's rejected candidate; alpha's holdings are the
  // three stays, byte-identical to the fill.
  REQUIRE(fx.world().candidatePool().find(fx.alpha) != nullptr);

  fx.settle(); // The "collection publishes nothing" baseline.

  // collect(alpha): the three stays in slot order + the pooled candidate.
  const ObjectiveCandidateSet alphaSet = collect(fx, fx.alpha);
  REQUIRE(alphaSet.held.size() == 3u);
  REQUIRE(alphaSet.held[0].instance.definition.type == ObjectiveType::kStay);
  REQUIRE(alphaSet.held[0].instance.source == ObjectiveSource::kPlayer);
  REQUIRE(alphaSet.held[0].slot == ObjectiveSlot::kPrimary);
  REQUIRE(alphaSet.held[1].slot == ObjectiveSlot::kSecondary);
  REQUIRE(alphaSet.held[2].slot == ObjectiveSlot::kSecondary);
  // Slot order == insertion order == ascending ids (the manager's
  // documented determinism facts).
  REQUIRE(alphaSet.held[0].instance.id < alphaSet.held[1].instance.id);
  REQUIRE(alphaSet.held[1].instance.id < alphaSet.held[2].instance.id);
  // The generated half: the pooled candidate with its provenance.
  REQUIRE(alphaSet.generated.size() == 1u);
  REQUIRE(alphaSet.generated[0].definition.type == ObjectiveType::kFollow);
  REQUIRE(std::get<EntityTarget>(alphaSet.generated[0].target).entity ==
          EntityId(fx.beta));
  REQUIRE(alphaSet.generated[0].rule == GenerationRuleId::kRemainWithGroup);
  REQUIRE(bitsEqual(alphaSet.generated[0].priority,
                    generationRuleFor(GenerationRuleId::kRemainWithGroup)
                        .priority));

  // collect(beta): the committed follow, nothing generated.
  const ObjectiveCandidateSet betaSet = collect(fx, fx.beta);
  REQUIRE(betaSet.held.size() == 1u);
  REQUIRE(betaSet.held[0].instance.definition.type == ObjectiveType::kFollow);
  REQUIRE(betaSet.held[0].instance.source == ObjectiveSource::kInternal);
  REQUIRE(std::get<EntityTarget>(betaSet.held[0].instance.target).entity ==
          EntityId(fx.alpha));
  REQUIRE(betaSet.generated.empty());

  // collect(gamma): the live agent with nothing to offer — the empty set,
  // a normal state (the set is a value, not an absence-of-entry fact).
  const ObjectiveCandidateSet gammaSet = collect(fx, fx.gamma);
  REQUIRE(gammaSet.held.empty());
  REQUIRE(gammaSet.generated.empty());

  // Collection never mutates and never publishes: the pool still holds
  // alpha's candidate, and no objective event was delivered by the three
  // collects.
  REQUIRE(fx.world().candidatePool().find(fx.alpha) != nullptr);
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ObjectiveStarted>().empty());
  REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().empty());
}

// ---------------------------------------------------------------------------
// Case 2 — eligibility precision: only kActive holdings are candidates
// ---------------------------------------------------------------------------

TEST_CASE("candidates: eligibility is the one status comparison — suspended "
          "holdings are not candidates",
          "[candidates]") {
  SECTION("a suspended secondary is excluded; the active primary is in") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const ObjectiveId primary = fx.insertStay(fx.alpha, 1.0f);
    const ObjectiveId secondary = fx.insertStay(fx.alpha, 2.0f);
    fx.suspend(secondary); // No cascade; the slot keeps its occupant.
    fx.settle();

    const ObjectiveCandidateSet set = collect(fx, fx.alpha);
    REQUIRE(set.held.size() == 1u);
    REQUIRE(set.held[0].instance.id == primary);
    REQUIRE(set.held[0].instance.status == ObjectiveStatus::kActive);
    // The holding itself is untouched — eligibility filters the set, not
    // the manager.
    const ObjectiveSet *heldSet = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(heldSet != nullptr);
    REQUIRE(heldSet->heldCount() == 2u);
    REQUIRE(heldSet->eligibleCount() == 1u);
  }

  SECTION("an all-suspended set collects to an empty held vector — the "
          "status filter touches holdings only") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const ObjectiveId s1 = fx.insertStay(fx.alpha, 1.0f);
    const ObjectiveId s2 = fx.insertStay(fx.alpha, 2.0f);
    const ObjectiveId s3 = fx.insertStay(fx.alpha, 3.0f);
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // kFollow(beta) -> pool (set full).
    fx.suspend(s1);
    fx.suspend(s2);
    fx.suspend(s3); // Every holding set aside; the pool is untouched.
    fx.settle();

    const ObjectiveCandidateSet set = collect(fx, fx.alpha);
    REQUIRE(set.held.empty()); // The sanctioned all-suspended state: no
                               // eligible holding, nothing to evaluate.
    // The biting half of the pin: the status filter touched the held side
    // ONLY — the pooled candidate is still there, premise intact.
    REQUIRE(set.generated.size() == 1u);
    REQUIRE(std::get<EntityTarget>(set.generated[0].target).entity ==
            EntityId(fx.beta));
    const ObjectiveSet *heldSet = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(heldSet != nullptr);
    REQUIRE(heldSet->heldCount() == 3u); // All still held (suspended).
    REQUIRE(heldSet->eligibleCount() == 0u);
  }
}

// ---------------------------------------------------------------------------
// Case 3 — validity exclusion: an invalid holding is out, untouched
// ---------------------------------------------------------------------------

TEST_CASE("candidates: a held objective with an invalid target is excluded "
          "— collection never mutates",
          "[candidates]") {
  CandidatesWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);

  fx.perceiveAndResolve();
  fx.settle();
  fx.generateAndResolve(); // alpha commits kFollow(beta), primary.
  fx.settle();

  const std::array<SlotSnap, 3> before =
      snapshotSet(fx.manager(), fx.world(), fx.alpha);
  REQUIRE(before[0].held);

  // Kill the target: the holding's validity fails (SIM-018's kFollow rule).
  // The manager never rewrites holdings when a target dies (SIM-018 D4) —
  // the holding stays exactly as it was until the sweep ends it.
  fx.destroy(fx.beta);
  fx.settle();

  const ObjectiveCandidateSet set = collect(fx, fx.alpha);
  REQUIRE(set.held.empty()); // Excluded — invalid candidates never reach
                             // evaluation (AC3, D3).
  REQUIRE(set.generated.empty());

  // Collection never mutated: the holding is byte-identical, and nothing
  // was published.
  const std::array<SlotSnap, 3> after =
      snapshotSet(fx.manager(), fx.world(), fx.alpha);
  REQUIRE(setsEqual(before, after));
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().empty());
  REQUIRE(fx.recorder().ofType<ObjectiveStarted>().empty());
}

// ---------------------------------------------------------------------------
// Case 4 — the sweep: endings through the wrappers, cascade, scope,
// idempotence
// ---------------------------------------------------------------------------

TEST_CASE("candidates: the sweep ends invalid holdings through the manager's "
          "wrappers",
          "[candidates]") {
  SECTION("an invalid holding is ended: one kTargetInvalid event, the slot "
          "erased, the cascade promotes") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // alpha: kFollow(beta) primary.
    const ObjectiveId stay = fx.insertStay(fx.alpha, 9.0f); // secondary.
    fx.settle();
    const ObjectiveId follow = fx.manager()
                                   .findSet(fx.world(), fx.alpha)
                                   ->primary->instance.id;

    fx.destroy(fx.beta); // The follow's target dies; the holding stays.
    fx.settle();

    sweepInvalidObjectives(fx.world(), fx.alpha);
    fx.resolveAll();

    // Exactly one ending, through the wrapper: the instance transition's
    // event, carrying the reserved reason.
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].objective == follow);
    REQUIRE(abandoned[0].owner == fx.alpha);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kTargetInvalid);
    // No other objective event: the sweep ends, nothing else.
    REQUIRE(fx.recorder().ofType<ObjectiveStarted>().empty());

    // The holding is erased (the wrapper's erase-on-empty keeps the set
    // alive for the survivor), and the cascade promoted the eligible
    // secondary into the emptied primary slot.
    const ObjectiveSet *heldSet = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(heldSet != nullptr);
    REQUIRE(heldSet->heldCount() == 1u);
    REQUIRE(heldSet->primary.has_value());
    REQUIRE(heldSet->primary->instance.id == stay);
    REQUIRE(heldSet->primary->slot == ObjectiveSlot::kPrimary);

    // The emptied invalid holding is no longer collected either.
    REQUIRE(collect(fx, fx.alpha).held.size() == 1u);
  }

  SECTION("the cascade tie-break is the manager's total order — equal "
          "priorities promote the lowest id") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // alpha: kFollow(beta) primary (lowest id).
    const ObjectiveId first = fx.insertStay(fx.alpha, 2.0f);
    const ObjectiveId second = fx.insertStay(fx.alpha, 2.0f); // equal priority.
    REQUIRE(first < second); // Issuance order — the tie-break input.
    fx.settle();

    fx.destroy(fx.beta);
    fx.settle();
    sweepInvalidObjectives(fx.world(), fx.alpha);
    fx.resolveAll();

    // The cascade promoted the lowest-id of the two equal-priority
    // secondaries (SIM-019's total order: highest priority; ties -> lowest
    // ObjectiveId) — the sweep never decides this; the wrappers do. The
    // follow was ended; BOTH stays remain (only the follow was invalid).
    const ObjectiveSet *heldSet = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(heldSet != nullptr);
    REQUIRE(heldSet->heldCount() == 2u);
    REQUIRE(heldSet->primary->instance.id == first);
  }

  SECTION("scope (D2): a SUSPENDED invalid holding is ended too") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // alpha: kFollow(beta) primary.
    const ObjectiveId follow = fx.manager()
                                   .findSet(fx.world(), fx.alpha)
                                   ->primary->instance.id;
    const ObjectiveId stay = fx.insertStay(fx.alpha, 5.0f); // secondary.
    fx.suspend(follow); // Set aside — but still held, still invalid once
                        // the target dies.
    fx.settle();

    fx.destroy(fx.beta);
    fx.settle();
    sweepInvalidObjectives(fx.world(), fx.alpha);
    fx.resolveAll();

    // abandonObjective is defined from both non-terminals (SIM-018) — the
    // suspended invalid holding ends through the same path.
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].objective == follow);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kTargetInvalid);
    // The erase emptied the primary slot -> the cascade promoted the
    // eligible secondary.
    const ObjectiveSet *heldSet = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(heldSet != nullptr);
    REQUIRE(heldSet->heldCount() == 1u);
    REQUIRE(heldSet->primary->instance.id == stay);
  }

  SECTION("a non-primary invalid holding is ended; the valid primary stands "
          "— no cascade") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    const ObjectiveId stay = fx.insertStay(fx.alpha, 4.0f); // primary.
    ObjectiveId follow;
    REQUIRE(fx.manager().insertObjective(
                fx.world(), fx.alpha, defOf(ObjectiveType::kFollow),
                EntityTarget{EntityId(fx.gamma)}, ObjectiveSource::kPlayer,
                3.0f, follow) == ObjectiveInsertResult::kInserted);
    fx.settle();

    fx.destroy(fx.gamma); // The follow's target dies; the stay is valid.
    fx.settle();
    sweepInvalidObjectives(fx.world(), fx.alpha);
    fx.resolveAll();

    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].objective == follow);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kTargetInvalid);
    // The primary was never touched, so no cascade fired (the primary
    // slot is non-empty); the secondary slot is empty again.
    const ObjectiveSet *heldSet = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(heldSet != nullptr);
    REQUIRE(heldSet->heldCount() == 1u);
    REQUIRE(heldSet->primary->instance.id == stay);
    REQUIRE(!heldSet->secondaries[0].has_value());
  }

  SECTION("the two-pass shape is cascade-immune: an invalid holding the "
          "cascade promotes is still ended") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    // Insertion order: kFollow (primary), kFollow (secondary[0], higher
    // priority), kStay (secondary[1], valid). insertObjective does not
    // dedup by type (SIM-019), so two follows coexist.
    ObjectiveId followLow, followHigh;
    REQUIRE(fx.manager().insertObjective(
                fx.world(), fx.alpha, defOf(ObjectiveType::kFollow),
                EntityTarget{EntityId(fx.beta)}, ObjectiveSource::kPlayer,
                0.0f, followLow) == ObjectiveInsertResult::kInserted);
    REQUIRE(fx.manager().insertObjective(
                fx.world(), fx.alpha, defOf(ObjectiveType::kFollow),
                EntityTarget{EntityId(fx.beta)}, ObjectiveSource::kPlayer,
                10.0f, followHigh) == ObjectiveInsertResult::kInserted);
    const ObjectiveId stay = fx.insertStay(fx.alpha, 1.0f);
    fx.settle();

    fx.destroy(fx.beta); // Both follows go invalid; the stay is valid.
    fx.settle();
    sweepInvalidObjectives(fx.world(), fx.alpha);
    fx.resolveAll();

    // Both follows ended, in slot order. The cascade's intermediate
    // promotion (the invalid high-priority follow into the emptied
    // primary slot — the cascade checks status, not validity) does not
    // dodge the second ending: pass 2 works from the collected id list,
    // not a live walk (the design the two-pass shape exists for).
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 2u);
    REQUIRE(abandoned[0].objective == followLow);
    REQUIRE(abandoned[1].objective == followHigh);
    // The final primary is the valid stay — promoted by the second
    // cascade when the high-priority follow emptied the slot.
    const ObjectiveSet *heldSet = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(heldSet != nullptr);
    REQUIRE(heldSet->heldCount() == 1u);
    REQUIRE(heldSet->primary->instance.id == stay);
    // Idempotence after the cascade dance: the second sweep adds nothing.
    sweepInvalidObjectives(fx.world(), fx.alpha);
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().size() == 2u);
  }

  SECTION("idempotence: a second sweep over a clean set does nothing") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve();
    fx.insertStay(fx.alpha, 9.0f);
    fx.settle();

    fx.destroy(fx.beta);
    fx.settle();
    sweepInvalidObjectives(fx.world(), fx.alpha);
    fx.settle(); // The first sweep's events are the baseline.

    const std::array<SlotSnap, 3> before =
        snapshotSet(fx.manager(), fx.world(), fx.alpha);
    sweepInvalidObjectives(fx.world(), fx.alpha);
    fx.resolveAll();

    const std::array<SlotSnap, 3> after =
        snapshotSet(fx.manager(), fx.world(), fx.alpha);
    REQUIRE(setsEqual(before, after));
    REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().empty());
    REQUIRE(fx.recorder().ofType<ObjectiveStarted>().empty());
  }

  SECTION("a valid world sweeps to nothing — the no-op pin (D1-A: the sweep "
          "is a pinned property, not dormant machinery)") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.insertStay(fx.alpha, 1.0f); // kStay is always valid.
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // kFollow(beta) — beta alive: valid.
    fx.settle();

    const std::array<SlotSnap, 3> before =
        snapshotSet(fx.manager(), fx.world(), fx.alpha);
    sweepInvalidObjectives(fx.world(), fx.alpha);
    fx.resolveAll();

    const std::array<SlotSnap, 3> after =
        snapshotSet(fx.manager(), fx.world(), fx.alpha);
    REQUIRE(setsEqual(before, after));
    REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().empty());
    REQUIRE(fx.recorder().ofType<ObjectiveStarted>().empty());
  }
}

// ---------------------------------------------------------------------------
// Case 5 — the premise filter: stale/dead/absent premises exclude
// ---------------------------------------------------------------------------

TEST_CASE("candidates: the premise filter — generated candidates need a "
          "live target and a fresh belief",
          "[candidates]") {
  SECTION("a fresh premise keeps the candidate; collection never touches "
          "the pool") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.fillWithPlayerStays(fx.alpha);
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // kFollow(beta) -> pool (full set).

    const ObjectiveCandidateSet set = collect(fx, fx.alpha);
    REQUIRE(set.generated.size() == 1u); // Fresh premise: in.
    // Collection is const: the pool still holds the candidate afterwards.
    REQUIRE(fx.world().candidatePool().find(fx.alpha) != nullptr);
  }

  SECTION("a stale belief excludes the candidate — the knowledge half") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.fillWithPlayerStays(fx.alpha);
    fx.perceiveAndResolve(); // t = 0: alpha believes beta in A.
    fx.settle();
    fx.generateAndResolve(); // kFollow(beta) -> pool.

    // Age the world past the 30-unit window with no systems: the belief is
    // stale but NOT pruned (updateKnowledge never runs), and the pool is
    // NOT cleared (only a generation run clears it).
    fx.advanceSteps(31);
    const KnowledgeBase *kb = findKnowledge(fx.world(), fx.alpha);
    REQUIRE(kb != nullptr);
    REQUIRE(kb->known.count(EntityId(fx.beta)) == 1u);

    const ObjectiveCandidateSet set = collect(fx, fx.alpha);
    REQUIRE(set.generated.empty()); // The premise is gone: excluded.
    REQUIRE(set.held.size() == 3u); // The stays are unaffected.
  }

  SECTION("a dead target excludes the candidate even with a fresh belief — "
          "the world half") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.fillWithPlayerStays(fx.alpha);
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // kFollow(beta) -> pool.
    // Destroy WITHOUT resolving: registry destroy is synchronous, so
    // findAgent(beta) fails at once, while the belief record stays until
    // the EntityDestroyed event resolves (its handler would erase it).
    // The record is therefore present and fresh at collect time — the
    // exclusion is the world half, uniquely: the knowledge half would
    // still pass, so deleting the liveness check would fail this test.
    fx.destroy(fx.beta);

    const ObjectiveCandidateSet set = collect(fx, fx.alpha);
    REQUIRE(set.generated.empty());
    REQUIRE(set.held.size() == 3u);
  }

  SECTION("the premise query's fail-closed corners (hand-built candidates)") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.perceiveAndResolve(); // alpha believes beta in A.
    fx.settle();

    // A well-formed candidate for the fresh belief: the premise holds.
    const ObjectiveCandidate fresh{defOf(ObjectiveType::kFollow),
                                   EntityTarget{EntityId(fx.beta)}, 0.5f,
                                   GenerationRuleId::kRemainWithGroup};
    REQUIRE(rulePremiseHolds(fx.world(), fx.alpha, fresh));

    // No belief record at all: alpha never observed gamma (room B, same-room
    // vision only) — gamma is alive, but there is no handle on it.
    const ObjectiveCandidate unobserved{defOf(ObjectiveType::kFollow),
                                        EntityTarget{EntityId(fx.gamma)}, 0.5f,
                                        GenerationRuleId::kRemainWithGroup};
    REQUIRE(findAgent(fx.world(), EntityId(fx.gamma)) != nullptr); // alive...
    REQUIRE(!rulePremiseHolds(fx.world(), fx.alpha, unobserved)); // ...no handle.

    // A degenerate self-target fails closed even with a fresh self-record
    // present (perception never produces one — the rule body's self-skip
    // is what keeps self-targets out of the pool): "follow self" is
    // excluded by the rule's own semantics, so such a candidate is
    // malformed, not merely stale. The record is injected through the
    // entt registry (the knowledge tests' own access pattern — there is
    // no public mutable findKnowledge), so the pin is unique: without the
    // self-check the missing-record path would answer identically.
    auto &registry = fx.world().entities().enttRegistry();
    auto view = registry.view<KnowledgeBase>();
    KnowledgeBase *alphaKb = nullptr;
    for (const entt::entity e : view) {
      if (EntityRegistry::tokenFromEntt(e) == EntityId(fx.alpha)) {
        alphaKb = &registry.get<KnowledgeBase>(e);
        break;
      }
    }
    REQUIRE(alphaKb != nullptr);
    alphaKb->known[EntityId(fx.alpha)] =
        KnownEntity{{2.0f, 5.0f}, fx.roomA, fx.world().now(),
                    kDefaultObservationConfidence};
    const ObjectiveCandidate selfTarget{defOf(ObjectiveType::kFollow),
                                        EntityTarget{EntityId(fx.alpha)}, 0.5f,
                                        GenerationRuleId::kRemainWithGroup};
    REQUIRE(!rulePremiseHolds(fx.world(), fx.alpha, selfTarget));

    // A hand-mismatched target kind fails closed.
    const ObjectiveCandidate wrongKind{defOf(ObjectiveType::kFollow),
                                       RoomTarget{fx.roomA}, 0.5f,
                                       GenerationRuleId::kRemainWithGroup};
    REQUIRE(!rulePremiseHolds(fx.world(), fx.alpha, wrongKind));

    // The sentinel rule fails closed (unreachable for produced candidates).
    const ObjectiveCandidate sentinel{defOf(ObjectiveType::kFollow),
                                      EntityTarget{EntityId(fx.beta)}, 0.5f,
                                      GenerationRuleId::kCount};
    REQUIRE(!rulePremiseHolds(fx.world(), fx.alpha, sentinel));

    // An invalid agent has no knowledge: false, never throws.
    REQUIRE(!rulePremiseHolds(fx.world(), invalidId<CharacterId>(), fresh));

    // Staleness, at the query level: age past the window.
    fx.advanceSteps(31);
    REQUIRE(!rulePremiseHolds(fx.world(), fx.alpha, fresh));
  }
}

// ---------------------------------------------------------------------------
// Case 6 — the held/generated asymmetry: committed wants outlive beliefs
// ---------------------------------------------------------------------------

TEST_CASE("candidates: a committed want outlives its triggering belief; a "
          "proposal dies with it",
          "[candidates]") {
  SECTION("a committed kFollow with a stale belief STAYS in the set") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // alpha commits kFollow(beta).
    fx.advanceSteps(31); // The belief ages out; beta stays alive.

    // SIM-018's doctrine: an objective cannot be invalidated by what the
    // agent merely stopped believing — the holding is world-valid and
    // stays a candidate. (Whether it can be PLANNED without fresh knowledge
    // is SIM-025's no-plan territory, not the candidate layer's.)
    const ObjectiveCandidateSet set = collect(fx, fx.alpha);
    REQUIRE(set.held.size() == 1u);
    REQUIRE(set.held[0].instance.definition.type == ObjectiveType::kFollow);
    REQUIRE(set.generated.empty());
  }

  SECTION("the equivalent POOLED candidate is excluded — the doctrine pair") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.fillWithPlayerStays(fx.alpha);
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // kFollow(beta) -> pool.
    fx.advanceSteps(31); // The same aging as the section above.

    // The unaccepted want is a proposal: its premise gone, it drops out.
    const ObjectiveCandidateSet set = collect(fx, fx.alpha);
    REQUIRE(set.generated.empty());
    REQUIRE(set.held.size() == 3u);
  }
}

// ---------------------------------------------------------------------------
// Case 7 — non-omniscience: the set reads one agent's mind, never another's
// ---------------------------------------------------------------------------

TEST_CASE("candidates: another agent's knowledge never affects the set; "
          "belief beats truth about location",
          "[candidates]") {
  SECTION("gamma's knowledge changing never changes alpha's set") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.fillWithPlayerStays(fx.alpha);
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // kFollow(beta) -> pool.
    fx.settle();

    const RunFootprint before = footprintOf(fx, fx.alpha);

    // Gamma moves into room A and perceives: gamma now believes alpha and
    // beta — foreign knowledge, installed through the real systems.
    // (Time coupling, noted: the walk must complete inside alpha's belief
    // window or the pooled candidate ages out and the comparison fails
    // for the wrong reason — ~10 m at the default speed is ~10 steps,
    // far inside the 30-unit window.)
    fx.walkTo(fx.gamma, fx.roomA);
    fx.perceiveAndResolve();
    fx.settle();
    const KnowledgeBase *gammaKb = findKnowledge(fx.world(), fx.gamma);
    REQUIRE(gammaKb != nullptr);
    REQUIRE(gammaKb->known.count(EntityId(fx.alpha)) == 1u); // gamma believes.

    // alpha's set is byte-identical: the candidate layer never read
    // gamma's knowledge (and alpha never observed gamma, so no entry of
    // the set references gamma either).
    const RunFootprint after = footprintOf(fx, fx.alpha);
    REQUIRE(footprintEqual(before, after));
    for (const GenSnap &snap : after.setGenerated) {
      REQUIRE(snap.targetEntity != EntityId(fx.gamma));
    }
  }

  SECTION("belief beats truth: a moved target's holding stays (location is "
          "knowledge, not identity)") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // alpha commits kFollow(beta), beta in room A.

    // beta walks to room B: the TRUTH moved; alpha's belief is a snapshot
    // that still says room A (within its window).
    fx.walkTo(fx.beta, fx.roomB);

    // SIM-018: target movement never invalidates — the followed entity that
    // moved is still the entity the goal is about. The set reports the
    // holding; where the target is now is knowledge, not identity.
    const ObjectiveCandidateSet set = collect(fx, fx.alpha);
    REQUIRE(set.held.size() == 1u);
    REQUIRE(set.held[0].instance.definition.type == ObjectiveType::kFollow);
    REQUIRE(std::get<EntityTarget>(set.held[0].instance.target).entity ==
            EntityId(fx.beta));
  }
}

// ---------------------------------------------------------------------------
// Case 8 — determinism: two worlds, bit-identical sets and sweep effects
// ---------------------------------------------------------------------------

TEST_CASE("candidates: two identical worlds produce bit-identical sets and "
          "sweep effects",
          "[candidates]") {
  // The script exercises every stage-2 surface: generation commits,
  // holdings fill, a target dies, the sweep ends it (with a priority-driven
  // cascade), and the final set is collected. Ids are issued per world in
  // the same order, so the event footprints (ids included) must match. The
  // world lives and dies inside the lambda — the footprint leaves, the
  // harness stays (the generation suite's determinism pattern).
  auto runOnce = []() -> RunFootprint {
    CandidatesWorld fx;
    // No settle() anywhere in the script: the digest must carry every
    // event the script causes (the generation suite's determinism rule —
    // settle() would clear the log before the footprint is extracted).
    fx.perceiveAndResolve();
    fx.generateAndResolve(); // alpha: kFollow(beta); beta: kFollow(alpha).
    fx.insertStay(fx.alpha, 7.0f);
    fx.insertStay(fx.alpha, 8.0f); // alpha full (3 holdings).
    fx.destroy(fx.beta); // alpha's follow dies; beta's owner dies too.
    sweepInvalidObjectives(fx.world(), fx.alpha);
    // Deliver everything the script queued (the recorder reads delivered
    // events only) — WITHOUT settle()'s clear: the digest must carry them.
    fx.resolveAll();
    // The dead owner's set is invisible (the SIM-019 D12 pattern).
    REQUIRE(fx.manager().findSet(fx.world(), fx.beta) == nullptr);
    REQUIRE(collect(fx, fx.beta).held.empty());
    return footprintOf(fx, fx.alpha);
  };

  const RunFootprint fp1 = runOnce();
  const RunFootprint fp2 = runOnce();

  REQUIRE(footprintEqual(fp1, fp2));

  // The script's expected shape (guards against two equally-wrong worlds):
  // alpha's final holdings are the two stays — the higher-priority one
  // promoted by the cascade after the follow was swept.
  REQUIRE(fp1.setHeld.size() == 2u);
  REQUIRE(fp1.setHeld[0].slot == ObjectiveSlot::kPrimary);
  REQUIRE(bitsEqual(fp1.setHeld[0].priority, 8.0f));
  REQUIRE(fp1.setHeld[1].slot == ObjectiveSlot::kSecondary);
  REQUIRE(bitsEqual(fp1.setHeld[1].priority, 7.0f));
  REQUIRE(fp1.setGenerated.empty());
  // Four starts: the two generated follows (token order: alpha, beta) then
  // the two player stays; one abandonment: alpha's swept follow.
  REQUIRE(fp1.events.started.size() == 4u);
  REQUIRE(fp1.events.abandoned.size() == 1u);
  REQUIRE(std::get<2>(fp1.events.abandoned[0]) ==
          static_cast<int>(ObjectiveAbandonReason::kTargetInvalid));
}

// ---------------------------------------------------------------------------
// Case 9 — snapshot semantics: the set outlives the pool it was copied from
// ---------------------------------------------------------------------------

TEST_CASE("candidates: the set is a snapshot — a later generation run "
          "clearing the pool leaves it unchanged",
          "[candidates]") {
  CandidatesWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);

  fx.fillWithPlayerStays(fx.alpha);
  fx.perceiveAndResolve();
  fx.settle();
  fx.generateAndResolve(); // kFollow(beta) -> pool.

  // The snapshot, taken inside the pool's read window.
  const ObjectiveCandidateSet first = collect(fx, fx.alpha);
  REQUIRE(first.generated.size() == 1u);

  // Age the trigger out and run generation again: the pool is cleared and
  // not refilled (the trigger is gone) — the hand-off is rebuilt, not
  // cached (SIM-020 D3).
  fx.advanceSteps(31);
  fx.generateAndResolve();
  REQUIRE(fx.world().candidatePool().empty());

  // The first set is untouched: it copied the candidate within the window;
  // it never aliased pool storage.
  REQUIRE(first.generated.size() == 1u);
  REQUIRE(first.generated[0].definition.type == ObjectiveType::kFollow);
  REQUIRE(std::get<EntityTarget>(first.generated[0].target).entity ==
          EntityId(fx.beta));
  REQUIRE(first.generated[0].rule == GenerationRuleId::kRemainWithGroup);
  REQUIRE(first.held.size() == 3u);

  // A fresh collection sees the cleared pool.
  const ObjectiveCandidateSet second = collect(fx, fx.alpha);
  REQUIRE(second.generated.empty());
  REQUIRE(second.held.size() == 3u);
}

// ---------------------------------------------------------------------------
// Case 10 — separation + fail-safes
// ---------------------------------------------------------------------------

TEST_CASE("candidates: fail-safe tokens collect to the empty set and sweep "
          "to a no-op; the set carries no score",
          "[candidates]") {
  // The invalid sentinel and a never-issued token: both unresolvable.
  const CharacterId invalid = invalidId<CharacterId>();
  const CharacterId neverIssued = CharacterId(0xDEADBEEFULL);

  SECTION("invalid and never-issued tokens") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.perceiveAndResolve();
    fx.settle();

    const ObjectiveCandidateSet setA = collect(fx, invalid);
    REQUIRE(setA.held.empty());
    REQUIRE(setA.generated.empty());
    const ObjectiveCandidateSet setB = collect(fx, neverIssued);
    REQUIRE(setB.held.empty());
    REQUIRE(setB.generated.empty());

    // The sweep is a no-op — no events, nothing thrown.
    sweepInvalidObjectives(fx.world(), invalid);
    sweepInvalidObjectives(fx.world(), neverIssued);
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().empty());
    REQUIRE(fx.recorder().ofType<ObjectiveStarted>().empty());
  }

  SECTION("a dead agent's holdings and pool are invisible") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.fillWithPlayerStays(fx.alpha);
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // kFollow(beta) -> pool.
    fx.settle();

    fx.destroy(fx.alpha); // The owner dies: holdings and pool go invisible
                          // (the SIM-019 D12 / SIM-020 D8 pattern).
    fx.settle();

    const ObjectiveCandidateSet set = collect(fx, fx.alpha);
    REQUIRE(set.held.empty());
    REQUIRE(set.generated.empty());
    sweepInvalidObjectives(fx.world(), fx.alpha);
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().empty());
  }

  SECTION("an empty world collects to the empty set") {
    SimHarness harness(kCandidatesSeed); // No rooms, no characters.
    SIM_HARNESS_CONTEXT(harness);
    const ObjectiveCandidateSet set =
        collectObjectiveCandidates(harness.world(), invalid);
    REQUIRE(set.held.empty());
    REQUIRE(set.generated.empty());
    sweepInvalidObjectives(harness.world(), invalid); // no-op
    harness.world().events().resolve(harness.world());
  }

  SECTION("collection publishes nothing — the zero-event pin") {
    CandidatesWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    fx.fillWithPlayerStays(fx.alpha);
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve();
    fx.settle(); // Baseline: the log is empty.

    (void)collect(fx, fx.alpha);
    (void)collect(fx, fx.beta);
    (void)collect(fx, fx.gamma);
    fx.resolveAll();

    // Every objective event type stays empty across three collections of
    // rich, medium and empty agents alike.
    REQUIRE(fx.recorder().ofType<ObjectiveStarted>().empty());
    REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().empty());
    REQUIRE(fx.recorder().ofType<ObjectiveSuspended>().empty());
    REQUIRE(fx.recorder().ofType<ObjectiveResumed>().empty());
    REQUIRE(fx.recorder().ofType<ObjectiveCompleted>().empty());
  }
}

// ---------------------------------------------------------------------------
// Case 11 — the stage end-to-end: generate -> collect -> sweep -> collect
// ---------------------------------------------------------------------------

TEST_CASE("candidates: the stage-2 loop end to end on the manual harness",
          "[candidates]") {
  CandidatesWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);

  // Generation: fresh mutual beliefs commit follows (no player input).
  fx.perceiveAndResolve();
  fx.settle();
  fx.generateAndResolve();

  // Collection: both agents present their committed follow.
  const ObjectiveCandidateSet alphaSet = collect(fx, fx.alpha);
  REQUIRE(alphaSet.held.size() == 1u);
  REQUIRE(alphaSet.held[0].instance.definition.type == ObjectiveType::kFollow);
  REQUIRE(alphaSet.generated.empty());
  const ObjectiveCandidateSet betaSet = collect(fx, fx.beta);
  REQUIRE(betaSet.held.size() == 1u);
  REQUIRE(betaSet.generated.empty());

  // The target dies: collection excludes (the holding is untouched — the
  // manager never rewrites), the sweep ends it through the wrapper, and
  // collection sees the cleaned set.
  fx.destroy(fx.beta);
  fx.settle();
  REQUIRE(collect(fx, fx.alpha).held.empty()); // Excluded, not yet ended.

  sweepInvalidObjectives(fx.world(), fx.alpha);
  fx.resolveAll();
  const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
  REQUIRE(abandoned.size() == 1u);
  REQUIRE(abandoned[0].owner == fx.alpha);
  REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kTargetInvalid);
  REQUIRE(fx.manager().findSet(fx.world(), fx.alpha) == nullptr); // erase-on-empty.

  const ObjectiveCandidateSet cleaned = collect(fx, fx.alpha);
  REQUIRE(cleaned.held.empty());
  REQUIRE(cleaned.generated.empty());

  // The dead agent is invisible throughout (liveness filtering).
  REQUIRE(collect(fx, fx.beta).held.empty());
}

} // namespace