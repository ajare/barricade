// SIM-020: Personal objective generation tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan of
// docs/proposals/sim-020-personal-objective-generation.md: characters
// generate objectives without player intervention (AC1 — the end-to-end
// case 10, zero orders to the generating agent); generated objectives use
// only available knowledge and state (AC2 — cases 2, 3: the freshness
// gate, the truth-exists-belief-absent pin, and the belief-beats-truth
// pin); duplicates and contradictions are handled predictably (AC3 — case
// 4: same-type suppression against holdings, within-run and across runs);
// and personal objectives compete with player-directed ones (AC4 — cases
// 5, 6: coexistence via free-slot commit, full-set rejection to the pool,
// holdings byte-identical through rejection). Also pins the pool lifecycle
// (rebuild-not-cache, dead-owner invisibility), the determinism story
// (two-world bit-identity), the rule table's integrity, and the fail-safe
// posture. See docs/systems/objectives.md.

#include "barricade/world/objective_generation.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <array>
#include <cmath>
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

/// Named seed for the generation suite (committed tests use explicit
/// named seeds, per the harness convention).
constexpr std::uint64_t kGenerationSeed = 0x6E4E17A2ULL;

// ---------------------------------------------------------------------------
// Structural asserts (the SIM-017/018/019 pattern continued; §6 case 12)
// ---------------------------------------------------------------------------

static_assert(std::is_aggregate_v<ObjectiveCandidate>,
              "ObjectiveCandidate must be an aggregate (§6 case 12)");
static_assert(std::is_trivially_copyable_v<ObjectiveCandidate>,
              "ObjectiveCandidate must be trivially copyable (§6 case 12)");
static_assert(kGenerationRuleCount == 9u,
              "one character rule (SIM-020) + the four threat rules "
              "(SIM-042) + the attack and retreat rules (SIM-044) + the "
              "search and hide rules (SIM-045) — a rule is a deliberate "
              "scope change and updates this pin");
static_assert(std::size(kGenerationRules) == kGenerationRuleCount,
              "the rule table covers every rule id (§6 case 12)");

// ---------------------------------------------------------------------------
// Shape fixtures (the manager suite's shapes, programmatic)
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
// Snapshot helpers (the manager suite's, for the "unchanged" comparisons)
// ---------------------------------------------------------------------------

/// One slot's observable facts — enough to pin "byte-identical" for the
/// set-comparison checks (ids are unique, so a swapped slot cannot hide).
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
      const ObjectiveEntry &entry = **slots[i];
      SlotSnap snap{true,  entry.instance.id,        entry.priority,
                    entry.instance.status,           entry.instance.progress,
                    entry.slot,                      entry.instance.source,
                    entry.instance.definition.type,  invalidId<EntityId>()};
      if (entry.instance.target.index() ==
          static_cast<std::size_t>(ObjectiveType::kFollow)) {
        snap.targetEntity =
            std::get<EntityTarget>(entry.instance.target).entity;
      }
      out[i] = snap;
    }
  }
  return out;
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

/// The event digest: the ordered (objective, owner) pairs of every
/// ObjectiveStarted delivered so far — the generation run's whole event
/// footprint (D6: the generator publishes nothing of its own).
std::vector<std::pair<std::uint64_t, std::uint64_t>> startedDigest(
    const EventRecorder &recorder) {
  std::vector<std::pair<std::uint64_t, std::uint64_t>> out;
  for (const ObjectiveStarted &event : recorder.ofType<ObjectiveStarted>()) {
    out.emplace_back(event.objective.raw(), event.owner.raw());
  }
  return out;
}

/// True when \c who currently holds, as its PRIMARY objective, a generated
/// (kInternal-source) kFollow targeting \c target — the AC1 holding shape.
/// Sampled per turn in the end-to-end case: under the composed pipeline
/// (SIM-028) a same-room follow's already-satisfied empty plan completes
/// and the generator regenerates it, so a fixed turn count would sample
/// the holding at an arbitrary phase of that cycle.
bool holdsGeneratedFollow(const WorldState &world, CharacterId who,
                          CharacterId target) {
  const ObjectiveSet *set = world.objectives().findSet(world, who);
  if (set == nullptr || !set->primary.has_value()) {
    return false;
  }
  const ObjectiveInstance &inst = set->primary->instance;
  return inst.definition.type == ObjectiveType::kFollow &&
         inst.source == ObjectiveSource::kInternal &&
         std::get<EntityTarget>(inst.target).entity == EntityId(target);
}

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

/// Two 10×10 rooms sharing an edge with one door, the blueprint compiled,
/// the knowledge subscriber installed, and three characters spawned:
/// alpha {2,5} and beta {8,5} in room A (mutually visible: 6 m apart,
/// within kPerceptionRange = 10), gamma {15,5} in room B (never visible
/// from A — same-room vision is the only kind). No systems are registered
/// on the scheduler: every system is called manually (updatePerception,
/// updateKnowledge, generatePersonalObjectives are free functions), and
/// harness.step() advances time alone — which is what makes the staleness
/// cases precise. The end-to-end case builds its own fully wired harness.
struct GenerationWorld {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;
  CharacterId alpha; // roomA {2,5}
  CharacterId beta;  // roomA {8,5}
  CharacterId gamma; // roomB {15,5}

  GenerationWorld() : harness(kGenerationSeed) {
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
  /// registered — time moves, beliefs age, nothing else happens.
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
};

// ---------------------------------------------------------------------------
// Case 1 — mechanism: fresh same-room belief commits kFollow
// ---------------------------------------------------------------------------

TEST_CASE("generation: a fresh same-room belief commits a kInternal follow",
          "[generation]") {
  GenerationWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);

  fx.perceiveAndResolve(); // alpha believes beta; beta believes alpha.
  fx.settle();
  fx.generateAndResolve();

  // alpha: empty set -> the follow lands in primary, kInternal, table
  // priority, and exactly one ObjectiveStarted carries it.
  const ObjectiveSet *alphaSet = fx.manager().findSet(fx.world(), fx.alpha);
  REQUIRE(alphaSet != nullptr);
  REQUIRE(alphaSet->primary.has_value());
  const ObjectiveEntry &alphaEntry = *alphaSet->primary;
  REQUIRE(alphaEntry.instance.definition.type == ObjectiveType::kFollow);
  REQUIRE(alphaEntry.instance.source == ObjectiveSource::kInternal);
  REQUIRE(bitsEqual(alphaEntry.priority,
                    generationRuleFor(GenerationRuleId::kRemainWithGroup)
                        .priority));
  REQUIRE(alphaEntry.instance.status == ObjectiveStatus::kActive);
  REQUIRE(std::holds_alternative<EntityTarget>(alphaEntry.instance.target));
  REQUIRE(std::get<EntityTarget>(alphaEntry.instance.target).entity ==
          EntityId(fx.beta));

  // beta, symmetric: follows alpha.
  const ObjectiveSet *betaSet = fx.manager().findSet(fx.world(), fx.beta);
  REQUIRE(betaSet != nullptr);
  REQUIRE(betaSet->primary.has_value());
  REQUIRE(std::get<EntityTarget>(betaSet->primary->instance.target).entity ==
          EntityId(fx.alpha));

  // gamma (room B): never observed, never wants anything.
  REQUIRE(fx.manager().findSet(fx.world(), fx.gamma) == nullptr);

  // The event footprint: exactly the two ObjectiveStarted (D6 — nothing
  // else), each carrying the right owner.
  const auto started = fx.recorder().ofType<ObjectiveStarted>();
  REQUIRE(started.size() == 2u);
  bool sawAlpha = false;
  bool sawBeta = false;
  for (const ObjectiveStarted &event : started) {
    if (event.owner == fx.alpha) {
      REQUIRE(event.objective == alphaEntry.instance.id);
      sawAlpha = true;
    } else if (event.owner == fx.beta) {
      sawBeta = true;
    } else {
      FAIL("unexpected ObjectiveStarted owner");
    }
  }
  REQUIRE(sawAlpha);
  REQUIRE(sawBeta);

  // The pool stays empty: nothing was rejected.
  REQUIRE(fx.world().candidatePool().empty());
}

// ---------------------------------------------------------------------------
// Case 2 — trigger precision: the room match, the freshness gate
// ---------------------------------------------------------------------------

TEST_CASE("generation: the trigger is 'freshly believed here' — nothing "
          "else fires it",
          "[generation]") {
  SECTION("an agent that moved away stops being triggered (belief room "
          "mismatch)") {
    GenerationWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.perceiveAndResolve(); // alpha believes beta ∈ A.
    fx.settle();
    // alpha walks to room B: alpha's belief about beta still says room A
    // (a snapshot — belief, not truth), but alpha is now in B.
    fx.walkTo(fx.alpha, fx.roomB);
    fx.generateAndResolve();
    // alpha: believed-elsewhere -> no candidate, no holding.
    REQUIRE(fx.manager().findSet(fx.world(), fx.alpha) == nullptr);
    // beta: still in A, still freshly believing alpha ∈ A (the t=0
    // snapshot, within the window) -> beta follows. The asymmetry is the
    // point: the rule reads belief-vs-own-room, nothing else.
    const ObjectiveSet *betaSet = fx.manager().findSet(fx.world(), fx.beta);
    REQUIRE(betaSet != nullptr);
    REQUIRE(betaSet->primary.has_value());
    REQUIRE(std::get<EntityTarget>(betaSet->primary->instance.target).entity ==
            EntityId(fx.alpha));
  }

  SECTION("a stale belief fires nothing — the rule's own freshness gate "
          "(belief not yet pruned)") {
    GenerationWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.perceiveAndResolve(); // t = 0: alpha believes beta ∈ A.
    fx.settle();
    // Age the world 31 seconds — past the 30-unit staleness window — with
    // no systems: updateKnowledge never runs, so the belief is stale but
    // NOT pruned. Whatever suppresses generation here is the rule's own
    // factIsStale gate, not the prune.
    fx.advanceSteps(31);
    const KnowledgeBase *kb = findKnowledge(fx.world(), fx.alpha);
    REQUIRE(kb != nullptr);
    REQUIRE(kb->known.count(EntityId(fx.beta)) == 1u); // still held: stale,
                                                       // not pruned.
    fx.generateAndResolve();
    REQUIRE(fx.manager().findSet(fx.world(), fx.alpha) == nullptr);
    REQUIRE(fx.world().candidatePool().empty());
  }

  SECTION("a pruned belief fires nothing — the active prune half") {
    GenerationWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.perceiveAndResolve();
    fx.settle();
    fx.advanceSteps(31);
    updateKnowledge(fx.world()); // the prune runs now.
    const KnowledgeBase *kb = findKnowledge(fx.world(), fx.alpha);
    REQUIRE(kb != nullptr);
    REQUIRE(kb->known.empty()); // fully-stale entry pruned.
    fx.generateAndResolve();
    REQUIRE(fx.manager().findSet(fx.world(), fx.alpha) == nullptr);
  }

  SECTION("no perception run, no beliefs, nothing generated") {
    GenerationWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    // No perceiveAndResolve: the agents exist, the beliefs do not.
    fx.generateAndResolve();
    REQUIRE(fx.manager().findSet(fx.world(), fx.alpha) == nullptr);
    REQUIRE(fx.manager().findSet(fx.world(), fx.beta) == nullptr);
    REQUIRE(fx.world().candidatePool().empty());
  }
}

// ---------------------------------------------------------------------------
// Case 3 — non-omniscience: belief, never truth
// ---------------------------------------------------------------------------

TEST_CASE("generation: only available knowledge and state are used (AC2)",
          "[generation]") {
  SECTION("an entity that exists but was never observed generates nothing") {
    GenerationWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    // gamma and beta exist in the world (findCharacter resolves them —
    // the truth is there); alpha has never perceived anyone.
    REQUIRE(findCharacter(fx.world(), fx.beta) != nullptr);
    REQUIRE(findCharacter(fx.world(), fx.gamma) != nullptr);
    fx.generateAndResolve();
    REQUIRE(fx.manager().findSet(fx.world(), fx.alpha) == nullptr);
    REQUIRE(fx.manager().findSet(fx.world(), fx.beta) == nullptr);
  }

  SECTION("belief beats truth: a target that moved away is still followed "
          "while the belief is fresh") {
    GenerationWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.perceiveAndResolve(); // alpha believes beta ∈ A @ {8,5}.
    fx.settle();
    // beta walks to room B — the truth changes; alpha's fresh snapshot
    // does not.
    fx.walkTo(fx.beta, fx.roomB);
    REQUIRE(findAgent(fx.world(), fx.beta)->room == fx.roomB); // truth.
    fx.generateAndResolve();
    // alpha follows the BELIEF: target beta, even though beta is in B.
    const ObjectiveSet *alphaSet = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(alphaSet != nullptr);
    REQUIRE(alphaSet->primary.has_value());
    REQUIRE(alphaSet->primary->instance.definition.type ==
            ObjectiveType::kFollow);
    REQUIRE(std::get<EntityTarget>(alphaSet->primary->instance.target).entity ==
            EntityId(fx.beta));
    // beta (now in B) believes alpha ∈ A (the t=0 snapshot) — believed
    // elsewhere from B's perspective -> beta holds nothing. The rule reads
    // belief-vs-own-room in both directions and nothing else.
    REQUIRE(fx.manager().findSet(fx.world(), fx.beta) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// Case 4 — dedup: same-type suppression (AC3)
// ---------------------------------------------------------------------------

TEST_CASE("generation: duplicates are suppressed predictably (AC3)",
          "[generation]") {
  GenerationWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.perceiveAndResolve();
  fx.settle();
  fx.generateAndResolve();

  const std::array<SlotSnap, 3> afterFirst =
      snapshotSet(fx.manager(), fx.world(), fx.alpha);
  REQUIRE(afterFirst[0].held); // the follow landed.

  // A second run: the type is held -> suppressed; holdings byte-identical,
  // pool empty, no new events.
  fx.generateAndResolve();
  REQUIRE(setsEqual(snapshotSet(fx.manager(), fx.world(), fx.alpha),
                    afterFirst));
  REQUIRE(fx.world().candidatePool().empty());
  REQUIRE(startedDigest(fx.recorder()).size() == 2u); // still just the
                                                      // first run's pair.

  // A SUSPENDED follow still occupies its slot and its type: held means
  // held. (Suspend is slot-retaining — SIM-019 D7.)
  const ObjectiveId followId = afterFirst[0].id;
  REQUIRE(fx.manager().suspendObjective(fx.world(), followId) ==
          ObjectiveHoldResult::kApplied);
  fx.generateAndResolve();
  const std::array<SlotSnap, 3> afterSuspendRun =
      snapshotSet(fx.manager(), fx.world(), fx.alpha);
  REQUIRE(afterSuspendRun[0].held);
  REQUIRE(afterSuspendRun[0].status == ObjectiveStatus::kSuspended);
  REQUIRE(afterSuspendRun[0].id == followId); // same entry, not replaced.
  REQUIRE(fx.world().candidatePool().empty());

  // Cross-round repetition is a no-op even after resume.
  REQUIRE(fx.manager().resumeObjective(fx.world(), followId) ==
          ObjectiveHoldResult::kApplied);
  fx.generateAndResolve();
  REQUIRE(setsEqual(snapshotSet(fx.manager(), fx.world(), fx.alpha),
                    afterFirst));

  // Within-run collapse: with one live rule the gate cannot fire through
  // the public API (a run produces at most one candidate per agent); the
  // gate is written generically (a per-type produced array) for the second
  // rule that lands — code review covers it (proposal §3.6).
}

// ---------------------------------------------------------------------------
// Case 5 — competition: a full set rejects generation into the pool (AC4)
// ---------------------------------------------------------------------------

TEST_CASE("generation: a full set rejects generation — the candidate pools, "
          "holdings untouched (AC4)",
          "[generation]") {
  GenerationWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.fillWithPlayerStays(fx.alpha); // three kPlayer holdings — capacity.
  fx.perceiveAndResolve();
  fx.settle();
  const std::array<SlotSnap, 3> before =
      snapshotSet(fx.manager(), fx.world(), fx.alpha);

  fx.generateAndResolve();

  // alpha's holdings: byte-identical. Generation never replaces, suspends
  // or evicts (D1).
  REQUIRE(setsEqual(snapshotSet(fx.manager(), fx.world(), fx.alpha), before));
  // The rejected candidate is in the pool — SIM-021's second source.
  const std::vector<ObjectiveCandidate> *pooled =
      findGeneratedCandidates(fx.world(), fx.alpha);
  REQUIRE(pooled != nullptr);
  REQUIRE(pooled->size() == 1u);
  REQUIRE(pooled->at(0).rule == GenerationRuleId::kRemainWithGroup);
  REQUIRE(pooled->at(0).definition.type == ObjectiveType::kFollow);
  REQUIRE(bitsEqual(pooled->at(0).priority,
                    generationRuleFor(GenerationRuleId::kRemainWithGroup)
                        .priority));
  REQUIRE(std::holds_alternative<EntityTarget>(pooled->at(0).target));
  REQUIRE(std::get<EntityTarget>(pooled->at(0).target).entity ==
          EntityId(fx.beta));
  // The event footprint: exactly ONE ObjectiveStarted — beta's (beta
  // believes alpha ∈ A, holds nothing, commits). alpha's rejection is
  // eventless (D6).
  const auto started = fx.recorder().ofType<ObjectiveStarted>();
  REQUIRE(started.size() == 1u);
  REQUIRE(started.at(0).owner == fx.beta);
}

// ---------------------------------------------------------------------------
// Case 6 — competition: coexistence with player objectives (AC4)
// ---------------------------------------------------------------------------

TEST_CASE("generation: generated objectives coexist with player-directed "
          "ones (AC4)",
          "[generation]") {
  GenerationWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.insertStay(fx.alpha, 1.0f); // one kPlayer holding; two slots free.
  fx.perceiveAndResolve();
  fx.settle();

  fx.generateAndResolve();

  const ObjectiveSet *alphaSet = fx.manager().findSet(fx.world(), fx.alpha);
  REQUIRE(alphaSet != nullptr);
  // The player's stay: still primary, still kPlayer.
  REQUIRE(alphaSet->primary.has_value());
  REQUIRE(alphaSet->primary->instance.definition.type ==
          ObjectiveType::kStay);
  REQUIRE(alphaSet->primary->instance.source == ObjectiveSource::kPlayer);
  // The generated follow: first free secondary, kInternal.
  REQUIRE(alphaSet->secondaries[0].has_value());
  REQUIRE(alphaSet->secondaries[0]->instance.definition.type ==
          ObjectiveType::kFollow);
  REQUIRE(alphaSet->secondaries[0]->instance.source ==
          ObjectiveSource::kInternal);
  REQUIRE(alphaSet->secondaries[1].has_value() == false);
  // Nothing pooled: the commit succeeded.
  REQUIRE(fx.world().candidatePool().empty());
  // Two ObjectiveStarted: the player's stay (from the insert) and the
  // generated follow — settled baseline was zero, so both are here.
  REQUIRE(startedDigest(fx.recorder()).size() == 2u);
}

// ---------------------------------------------------------------------------
// Case 7 — target selection: the lowest-token qualifying agent
// ---------------------------------------------------------------------------

TEST_CASE("generation: the follow target is the lowest-token same-room "
          "agent, total order, no randomness",
          "[generation]") {
  GenerationWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  // delta joins room A: alpha now believes beta and delta are here.
  CharacterId delta;
  REQUIRE(spawnCharacter(fx.world(), fx.guard, fx.roomA, {5.0f, 8.0f},
                         delta) == Status::kOk);
  fx.resolveAll();
  fx.perceiveAndResolve();
  fx.settle();

  fx.generateAndResolve();

  // beta (token 2) precedes delta (token 4): alpha follows beta — the
  // total order, not the scan's last word, not chance.
  const ObjectiveSet *alphaSet = fx.manager().findSet(fx.world(), fx.alpha);
  REQUIRE(alphaSet != nullptr);
  REQUIRE(alphaSet->primary.has_value());
  REQUIRE(std::get<EntityTarget>(alphaSet->primary->instance.target).entity ==
          EntityId(fx.beta));
  REQUIRE(std::get<EntityTarget>(alphaSet->primary->instance.target).entity !=
          EntityId(fx.alpha)); // never itself.

  // Stability: a second run changes nothing.
  const std::array<SlotSnap, 3> before =
      snapshotSet(fx.manager(), fx.world(), fx.alpha);
  fx.generateAndResolve();
  REQUIRE(setsEqual(snapshotSet(fx.manager(), fx.world(), fx.alpha), before));

  // When beta leaves, the selection re-runs over the survivors — but the
  // manager never rewrites a holding: alpha keeps following the (now
  // destroyed) beta until a validity sweep ends it (SIM-021's job; SIM-018
  // D4: nothing auto-terminates). A fresh agent demonstrates the
  // re-selection instead.
  CharacterId epsilon;
  REQUIRE(spawnCharacter(fx.world(), fx.guard, fx.roomA, {3.0f, 3.0f},
                         epsilon) == Status::kOk);
  fx.resolveAll();
  fx.perceiveAndResolve(); // epsilon believes alpha, beta and delta are here.
  fx.settle();
  REQUIRE(fx.harness.destroy(EntityId(fx.beta)) == Status::kOk);
  fx.resolveAll(); // EntityDestroyed drops beta's belief entries everywhere.
  fx.generateAndResolve();
  // epsilon (holding nothing): the lowest surviving token is alpha ->
  // epsilon follows alpha.
  const ObjectiveSet *epsSet = fx.manager().findSet(fx.world(), epsilon);
  REQUIRE(epsSet != nullptr);
  REQUIRE(epsSet->primary.has_value());
  REQUIRE(std::get<EntityTarget>(epsSet->primary->instance.target).entity ==
          EntityId(fx.alpha));
  // alpha's holding is untouched: still follow-beta, same id — generation
  // never rewrites holdings.
  const ObjectiveSet *after = fx.manager().findSet(fx.world(), fx.alpha);
  REQUIRE(after != nullptr);
  REQUIRE(after->primary.has_value());
  REQUIRE(after->primary->instance.id == alphaSet->primary->instance.id);
  REQUIRE(std::get<EntityTarget>(after->primary->instance.target).entity ==
          EntityId(fx.beta));
}

// ---------------------------------------------------------------------------
// Case 8 — determinism: two worlds, bit-identical outcomes
// ---------------------------------------------------------------------------

TEST_CASE("generation: same seed and inputs give bit-identical holdings, "
          "pool and events",
          "[generation]") {
  // The observable footprint of one deterministic script, extracted while
  // the world is still alive (the harness is non-copyable — the comparison
  // data leaves, the world stays).
  struct RunFootprint {
    std::array<SlotSnap, 3> alpha;
    std::array<SlotSnap, 3> beta;
    bool pooled = false;
    std::vector<std::tuple<GenerationRuleId, ObjectiveType, std::uint32_t,
                           std::uint64_t>>
        poolDigest; // rule, type, priority bits, target entity raw
    std::vector<std::pair<std::uint64_t, std::uint64_t>> started;
  };

  auto runOnce = []() -> RunFootprint {
    GenerationWorld fx;
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve(); // run 1: alpha and beta commit.
    // A second agent joins and a second run happens — exercising the walk,
    // the dedup gate and the pool rebuild inside one deterministic script.
    // No settle between the runs: the digest must carry BOTH runs' events.
    CharacterId delta;
    REQUIRE(spawnCharacter(fx.world(), fx.guard, fx.roomA, {5.0f, 8.0f},
                           delta) == Status::kOk);
    fx.resolveAll(); // EntityCreated delivered.
    fx.perceiveAndResolve();
    fx.generateAndResolve(); // run 2: delta commits; alpha/beta suppressed.

    RunFootprint out;
    out.alpha = snapshotSet(fx.manager(), fx.world(), fx.alpha);
    out.beta = snapshotSet(fx.manager(), fx.world(), fx.beta);
    const std::vector<ObjectiveCandidate> *pooled =
        findGeneratedCandidates(fx.world(), fx.alpha);
    out.pooled = pooled != nullptr;
    if (pooled != nullptr) {
      for (const ObjectiveCandidate &candidate : *pooled) {
        std::uint64_t targetRaw = invalidId<EntityId>().raw();
        if (std::holds_alternative<EntityTarget>(candidate.target)) {
          targetRaw = std::get<EntityTarget>(candidate.target).entity.raw();
        }
        std::uint32_t priorityBits;
        std::memcpy(&priorityBits, &candidate.priority, sizeof(priorityBits));
        out.poolDigest.emplace_back(candidate.rule, candidate.definition.type,
                                    priorityBits, targetRaw);
      }
    }
    out.started = startedDigest(fx.recorder());
    return out;
  };

  const RunFootprint a = runOnce();
  const RunFootprint b = runOnce();

  REQUIRE(setsEqual(a.alpha, b.alpha));
  REQUIRE(setsEqual(a.beta, b.beta));
  REQUIRE(a.pooled == b.pooled);
  REQUIRE(a.poolDigest == b.poolDigest);
  REQUIRE(a.started == b.started);
  REQUIRE(a.started.size() > 0u); // the pin is not vacuous.
}

// ---------------------------------------------------------------------------
// Case 9 — pool lifecycle: rebuild-not-cache, dead-owner invisibility
// ---------------------------------------------------------------------------

TEST_CASE("generation: the pool is a per-turn hand-off with dead-owner "
          "invisibility",
          "[generation]") {
  SECTION("a run rebuilds the pool: yesterday's rejection is gone, and a "
          "freed slot commits now") {
    GenerationWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.fillWithPlayerStays(fx.alpha);
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve();
    REQUIRE(findGeneratedCandidates(fx.world(), fx.alpha) != nullptr);

    // Free a slot: abandon one player stay (kExplicit).
    const ObjectiveSet *set = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(set != nullptr);
    REQUIRE(set->primary.has_value());
    REQUIRE(fx.manager().abandonObjective(fx.world(), set->primary->instance.id,
                                          ObjectiveAbandonReason::kExplicit) ==
            ObjectiveHoldResult::kApplied);

    // The next run: the pool was cleared at run start (the old pooled
    // candidate is gone), and with a free slot the candidate commits.
    fx.generateAndResolve();
    REQUIRE(findGeneratedCandidates(fx.world(), fx.alpha) == nullptr);
    const ObjectiveSet *after = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(after != nullptr);
    bool hasFollow = false;
    const std::optional<ObjectiveEntry> *slots[3] = {
        &after->primary, &after->secondaries[0], &after->secondaries[1]};
    for (const std::optional<ObjectiveEntry> *slot : slots) {
      if (slot->has_value() &&
          slot->value().instance.definition.type == ObjectiveType::kFollow) {
        hasFollow = true;
      }
    }
    REQUIRE(hasFollow);
  }

  SECTION("a dead owner's candidates are invisible, then erased") {
    GenerationWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.fillWithPlayerStays(fx.alpha);
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve();
    REQUIRE(findGeneratedCandidates(fx.world(), fx.alpha) != nullptr);

    // Destroy alpha: the query goes null at once (the liveness boundary,
    // the SIM-019 D12 pattern), before any run.
    REQUIRE(fx.harness.destroy(EntityId(fx.alpha)) == Status::kOk);
    REQUIRE(findGeneratedCandidates(fx.world(), fx.alpha) == nullptr);

    // The next run's clear erases the stale entry for good: the pool holds
    // nothing at all (beta believes nothing about the destroyed alpha —
    // the EntityDestroyed handler dropped it — so beta generates nothing).
    fx.generateAndResolve();
    REQUIRE(fx.world().candidatePool().empty());
  }

  SECTION("the query is fail-safe: invalid, dead and never-existed tokens") {
    GenerationWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    REQUIRE(findGeneratedCandidates(fx.world(), invalidId<CharacterId>()) ==
            nullptr);
    REQUIRE(findGeneratedCandidates(fx.world(), CharacterId(9999u)) == nullptr);
    REQUIRE(fx.harness.destroy(EntityId(fx.gamma)) == Status::kOk);
    REQUIRE(findGeneratedCandidates(fx.world(), fx.gamma) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// The per-agent entry point: the world-wide system scoped to one agent
// ---------------------------------------------------------------------------

TEST_CASE("generation: the per-agent entry point runs one agent's rules",
          "[generation]") {
  GenerationWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);

  // Beta's set is full from the start: the follow candidate beta's rules
  // produce hits kSlotsFull and pools - the overflow path - so the pool
  // holds an entry to scope against.
  fx.fillWithPlayerStays(fx.beta);
  fx.perceiveAndResolve(); // alpha believes beta; beta believes alpha.
  fx.settle();

  // Beta's own run: the candidate pools, the holdings are untouched.
  generatePersonalObjectives(fx.world(), fx.beta);
  const std::vector<ObjectiveCandidate> *betaPooled =
      findGeneratedCandidates(fx.world(), fx.beta);
  REQUIRE(betaPooled != nullptr);
  REQUIRE(betaPooled->size() == 1u);
  REQUIRE((*betaPooled)[0].definition.type == ObjectiveType::kFollow);
  REQUIRE(std::get<EntityTarget>((*betaPooled)[0].target).entity ==
          EntityId(fx.alpha));
  REQUIRE(fx.manager().findSet(fx.world(), fx.beta)->heldCount() == 3);

  // Alpha's run: alpha commits the follow (its set is free) - and beta's
  // pool entry survives untouched (the scoped D3, not the world-wide
  // clear).
  generatePersonalObjectives(fx.world(), fx.alpha);
  const ObjectiveSet *alphaSet = fx.manager().findSet(fx.world(), fx.alpha);
  REQUIRE(alphaSet != nullptr);
  REQUIRE(alphaSet->primary.has_value());
  REQUIRE(alphaSet->primary->instance.definition.type ==
          ObjectiveType::kFollow);
  REQUIRE(std::get<EntityTarget>(alphaSet->primary->instance.target).entity ==
          EntityId(fx.beta));
  const std::vector<ObjectiveCandidate> *betaAfter =
      findGeneratedCandidates(fx.world(), fx.beta);
  REQUIRE(betaAfter != nullptr);
  REQUIRE(betaAfter->size() == 1u);

  // Gamma (room B, no beliefs): untouched throughout.
  REQUIRE(fx.manager().findSet(fx.world(), fx.gamma) == nullptr);
  REQUIRE(findGeneratedCandidates(fx.world(), fx.gamma) == nullptr);

  // The fail-safe: an invalid, never-existed or dead owner contributes
  // nothing and changes nothing - the pool entry included.
  const ObjectiveId alphaId = alphaSet->primary->instance.id;
  generatePersonalObjectives(fx.world(), invalidId<CharacterId>());
  generatePersonalObjectives(fx.world(), CharacterId(9999u));
  REQUIRE(fx.harness.destroy(EntityId(fx.gamma)) == Status::kOk);
  generatePersonalObjectives(fx.world(), fx.gamma); // dead: no-op.
  REQUIRE(fx.manager().findSet(fx.world(), fx.alpha)->primary->instance.id ==
          alphaId);
  REQUIRE(findGeneratedCandidates(fx.world(), fx.beta)->size() == 1u);
}

// ---------------------------------------------------------------------------
// Case 10 — end-to-end: generation without player intervention (AC1)
// ---------------------------------------------------------------------------

TEST_CASE("generation: end to end — a character who sees a companion "
          "arriving starts holding a follow objective, zero player input "
          "to the generating agent (AC1)",
          "[generation]") {
  // A dedicated, fully wired harness: the FULL canonical recipe (SIM-028)
  // — the world-level installs (belief installer, action-executor event
  // stamps, decision-loop plan discard) plus the six scheduled systems
  // (movement -> actions -> perception -> knowledge -> generation ->
  // decision loop). Without the executor's stamps an arrival record never
  // drains and the decision loop defers the completing objective forever.
  SimHarness harness(kGenerationSeed);
  SIM_HARNESS_CONTEXT(harness);
  WorldState &world = harness.world();
  const RoomId roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
  const RoomId roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
  REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
  world.environment().compile(world.blueprint());
  const AgentDefinitionId guard = addDefinition(world);
  installKnowledge(world);
  installActionExecutor(world);
  installDecisionLoop(world);
  installSimulationSystems(harness.scheduler());

  CharacterId alpha;
  REQUIRE(spawnCharacter(world, guard, roomA, {2.0f, 5.0f}, alpha) ==
          Status::kOk);
  // alpha alone: a few turns, and alpha holds nothing — there is no one
  // to remain with.
  for (int i = 0; i < 3; ++i) {
    REQUIRE(harness.step() == Status::kOk);
  }
  REQUIRE(world.objectives().findSet(world, alpha) == nullptr);

  // beta enters: spawned in room B, ordered to room A (the player moves
  // BETA; alpha is never ordered — alpha's objective must be
  // self-generated).
  CharacterId beta;
  REQUIRE(spawnCharacter(world, guard, roomB, {15.0f, 5.0f}, beta) ==
          Status::kOk);
  REQUIRE(interpretOrder(world, beta, MoveToRoom{roomA}) == OrderResult::kOk);
  int steps = 0;
  for (; steps < 100; ++steps) {
    REQUIRE(harness.step() == Status::kOk);
    const AgentState *state = findAgent(world, beta);
    REQUIRE(state != nullptr);
    if (state->room == roomA) {
      break;
    }
  }
  REQUIRE(steps < 100); // beta arrived.
  // Within a bounded number of turns, BOTH characters hold the generated
  // follow as their primary objective, each targeting the other — alpha
  // self-generates it with zero player input (AC1), and beta (whose set
  // still holds the ordered move at commit time) gets the follow via the
  // promotion cascade once the move completes. Sampled per turn: the
  // composed pipeline completes a same-room follow's already-satisfied
  // empty plan and the generator regenerates it, so the holding cycles.
  bool alphaFollows = false;
  bool betaFollows = false;
  for (int i = 0; i < 8 && !(alphaFollows && betaFollows); ++i) {
    REQUIRE(harness.step() == Status::kOk);
    alphaFollows = holdsGeneratedFollow(world, alpha, beta);
    betaFollows = holdsGeneratedFollow(world, beta, alpha);
  }
  REQUIRE(alphaFollows);
  REQUIRE(betaFollows);
}

// ---------------------------------------------------------------------------
// Case 11 — fail-safes and table integrity
// ---------------------------------------------------------------------------

TEST_CASE("generation: fail-safes and rule-table integrity",
          "[generation]") {
  SECTION("an empty world: no crash, no state") {
    SimHarness harness(kGenerationSeed);
    SIM_HARNESS_CONTEXT(harness);
    generatePersonalObjectives(harness.world());
    REQUIRE(harness.world().candidatePool().empty());
    REQUIRE(findGeneratedCandidates(harness.world(), CharacterId(1u)) ==
            nullptr);
  }

  SECTION("a live entity without CharacterState is invisible to the walk") {
    GenerationWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    // A bare entity (the harness's spawn shape — no components at all):
    // the sorted walk is a view<CharacterState> walk, so it is excluded
    // by construction; generation must neither crash on it nor give it
    // holdings.
    const EntityId bare = fx.harness.spawn();
    fx.perceiveAndResolve();
    fx.generateAndResolve();
    REQUIRE(fx.manager().findSet(fx.world(),
                                 CharacterId(bare.raw())) == nullptr);
    // The real characters behave normally alongside it.
    REQUIRE(fx.manager().findSet(fx.world(), fx.alpha) != nullptr);
  }

  SECTION("the table covers every rule id, priorities finite, sentinel "
          "fail-closed") {
    REQUIRE(std::size(kGenerationRules) == kGenerationRuleCount);
    REQUIRE(generationRuleFor(GenerationRuleId::kRemainWithGroup).id ==
            GenerationRuleId::kRemainWithGroup);
    REQUIRE(std::isfinite(
        generationRuleFor(GenerationRuleId::kRemainWithGroup).priority));
    // The sentinel answers a default-constructed row rather than reading
    // out of bounds (the staleDurationFor posture).
    REQUIRE(generationRuleFor(GenerationRuleId::kCount).id ==
            GenerationRuleId::kCount);
    REQUIRE(bitsEqual(generationRuleFor(GenerationRuleId::kCount).priority,
                      0.0f));
    // Every table row's definition carries its enum's type.
    for (std::size_t i = 0; i < kGenerationRuleCount; ++i) {
      REQUIRE(kGenerationRules[i].id ==
              static_cast<GenerationRuleId>(i));
    }
  }
}

} // namespace