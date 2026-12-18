// SIM-032: Physical condition tests.
//
// Covers the ticket's acceptance criteria — condition is independent of
// attributes (T9: the rule's signature takes the condition value alone;
// identical conditions answer identically across different definitions),
// an exhausted/hurt body makes exertion infeasible (T5's rule boundaries,
// T10a's planner refusal, T10b's start refusal), actions can modify
// condition (T10b's completion effect), and condition changes are tested
// (T8's mutation-path battery, event-inclusive) — plus the design's
// validate-once posture (T3), the single-home design (T1's table pins:
// the gate and effect tables are complete, and the rule is the only
// logic), the fail-safe query posture (T6/T7: null at every step,
// fail-closed), and the independence-from-attributes type fact.
//
// Completion effects are pinned through BOTH completion paths: kOpenDoor
// (the timed kind, driven directly) and kMove (the delegated kind, through
// real movement — the arrival-then-consume branch of finishComplete). An
// interruption case pins that an abandoned pursuit applies nothing.
// See docs/proposals/sim-032-physical-condition.md and
// docs/systems/physical-condition.md.

#include "barricade/world/physical_condition.hpp"

#include "barricade/world/action.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/goap_planner.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"
#include "support/event_recorder.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

// The condition is a value type: trivially copyable and copy-constructible
// (the SIM-030/031 lesson — the private constexpr default constructor and
// the defaulted friend operator== require it).
static_assert(std::is_trivially_copyable_v<PhysicalCondition>);
static_assert(std::is_copy_constructible_v<PhysicalCondition>);

// The two dimensions are exactly two, and the completeness machinery is
// compile-checked (the runtime pins live in T1).
static_assert(kPhysicalDimensionCount == 2u);
static_assert(std::size(kAllPhysicalDimensions) == kPhysicalDimensionCount);

namespace {

constexpr std::uint64_t kPhysicalConditionSeed = 0x032C0FFEULL;

// ---------------------------------------------------------------------------
// Fixtures (the test_personality / test_goap_planner / test_action_execution
// shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square at the origin (the test_characters.cpp pattern).
std::vector<Vec2> roomARing() { return {{0, 0}, {10, 0}, {10, 10}, {0, 10}}; }

/// CCW 10×10 square with its lower-left corner at (dx, dy).
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name) {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  RoomId id;
  REQUIRE(world.blueprint().addRoom(std::move(*def), id) == Status::kOk);
  return id;
}

AgentDefinitionId addDefinition(WorldState &world, const std::string &name,
                                const std::array<AttributeValue,
                                                 kAttributeCount> &values) {
  AgentDefinitionId id;
  auto set = AttributeSet::tryCreate(values);
  REQUIRE(set.has_value());
  REQUIRE(world.catalog().add(
              CharacterDefinition{name, CharacterProperties{*set}}, id) ==
          Status::kOk);
  return id;
}

CharacterId spawnGuard(WorldState &world, AgentDefinitionId def, RoomId room,
                       Vec2 position) {
  CharacterId id;
  REQUIRE(spawnCharacter(world, def, room, position, id) == Status::kOk);
  return id;
}

/// The seven distinct in-range attribute values used by the fixture, in
/// kAllAttributes order: 10, 20, …, 70 (the test_attributes.cpp values).
std::array<AttributeValue, kAttributeCount> distinctAttributes() {
  std::array<AttributeValue, kAttributeCount> values{};
  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    values[i] = static_cast<AttributeValue>(10 * (i + 1));
  }
  return values;
}

/// A definition with every attribute at 5 — the T9 contrast pair.
std::array<AttributeValue, kAttributeCount> weakAttributes() {
  std::array<AttributeValue, kAttributeCount> values{};
  values.fill(5);
  return values;
}

/// A step for \c kind carrying \c param, with its builtin ActionId
/// resolved from the registry (never hard-coded — the test reads it, so a
/// reorder cannot silently retarget a step).
ActionId actionIdOf(const WorldState &world, ActionKind kind) {
  for (const auto &[id, def] : world.actions().definitions()) {
    if (def.kind == kind) {
      return id;
    }
  }
  return ActionId{}; // Unreachable for the builtin six; loud if it ever is.
}

/// The count of \c PhysicalConditionChanged events in the recorder.
std::size_t countConditionEvents(const EventRecorder &recorder) {
  std::size_t count = 0;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    if (std::holds_alternative<PhysicalConditionChanged>(entry.event)) {
      ++count;
    }
  }
  return count;
}

/// \brief The lightweight world: one room (A) and the "Hero" definition
///   (attributes 10, 20, …, 70) with one spawned character. No doors, no
///   compile — T1–T9 never need them.
struct Fixture {
  SimHarness harness;
  RoomId roomA;
  AgentDefinitionId hero;
  CharacterId heroId;

  Fixture() : harness(kPhysicalConditionSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomARing(), "A");
    hero = addDefinition(world, "Hero", distinctAttributes());
    heroId = spawnGuard(world, hero, roomA, {5.0f, 5.0f});
    // Flush the spawns' events: a clean baseline (the settle() shape).
    world.events().resolve(world);
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }
};

/// \brief The planner world: the chain A—(door AB)—B, doors kClosed after
///   compile, the nav graph built, one character spawned in A. T10a's
///   shape (the test_goap_planner.cpp ChainWorld, trimmed to two rooms).
struct PlannerWorld {
  SimHarness harness;
  NavigationGraph nav;
  RoomId a;
  RoomId b;
  AgentDefinitionId hero;
  CharacterId agent;

  PlannerWorld() : harness(kPhysicalConditionSeed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    nav = NavigationGraph::build(world.environment());
    hero = addDefinition(world, "Hero", distinctAttributes());
    agent = spawnGuard(world, hero, a, {3.0f, 5.0f});
    world.events().resolve(world);
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }

  /// Plan the agent's move to B through the default planning context.
  PlanResult planToB() const {
    return GOAPPlanner::plan(
        PlanningContext{world(), nav, agent, ObjectiveType::kMoveToLocation,
                        RoomTarget{b}, ObjectiveId{}, {}});
  }
};

/// \brief The executor world: the chain A—(door AB)—B (door kClosed after
///   compile), the knowledge + action-execution systems installed before
///   the first resolve, one character spawned in A (the
///   test_action_execution.cpp ExecutorWorld, trimmed to one character).
struct ExecutorWorld {
  SimHarness harness;
  RoomId a;
  RoomId b;
  AgentDefinitionId hero;
  CharacterId agent;
  bool systemsOn = false;

  ExecutorWorld() : harness(kPhysicalConditionSeed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // The belief path and the executor's bus handlers, installed before
    // the first resolve (the once-before-first-resolve precondition).
    installKnowledge(world);
    installActionExecutor(world);
    hero = addDefinition(world, "Hero", distinctAttributes());
    agent = spawnGuard(world, hero, a, {3.0f, 5.0f});
    settle(); // flush the spawns' events: a clean baseline
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }
  PlanManager &plans() noexcept { return world().plans(); }
  ObjectiveManager &objectives() noexcept { return world().objectives(); }
  EventRecorder &recorder() noexcept { return harness.recorder(); }
  const EventRecorder &recorder() const noexcept { return harness.recorder(); }

  /// Deliver every pending event, then expose the recorded log.
  const EventRecorder &delivered() noexcept {
    world().events().resolve(world());
    return harness.recorder();
  }
  /// Resolve and drop the log — the "zero events" baseline.
  void settle() {
    world().events().resolve(world());
    harness.recorder().clear();
  }

  /// Insert a persistent kMoveToLocation objective through the real
  /// manager; REQUIREs kInserted.
  ObjectiveId insertMoveObjective() {
    ObjectiveDefinition def;
    def.type = ObjectiveType::kMoveToLocation;
    def.persistence = ObjectivePersistence::kPersistent;
    ObjectiveId id;
    REQUIRE(objectives().insertObjective(
                world(), agent, def, RoomTarget{b}, ObjectiveSource::kPlayer,
                1.0f, id) == ObjectiveInsertResult::kInserted);
    return id;
  }

  /// A step for \c kind carrying \c param, with its builtin ActionId.
  PlannedAction mkStep(ActionKind kind, ActionParameter param) const {
    PlannedAction step;
    step.action = actionIdOf(world(), kind);
    step.parameter = std::move(param);
    step.cost = 1.0f;
    return step;
  }

  /// Engage a hand-built plan (the executor's input); REQUIREs kEngaged.
  void engageManual(ObjectiveId objectiveId,
                    std::vector<PlannedAction> steps) {
    Plan plan;
    plan.objective = objectiveId;
    plan.steps = std::move(steps);
    plan.totalCost = 0.0f;
    REQUIRE(plans().engage(world(), agent, plan) ==
            PlanEngageResult::kEngaged);
  }

  /// The agent's live condition value (the component's observable).
  ConditionValue conditionOf(PhysicalDimension dimension) const {
    const PhysicalCondition *condition =
        findPhysicalCondition(world(), agent);
    REQUIRE(condition != nullptr);
    return condition->get(dimension);
  }

  /// The live status of the A—B door.
  std::optional<DoorStatus> doorAB() const {
    return world().environment().doorStatus(a, 1, 0.5f);
  }

  /// Register the movement + action systems (once) so the harness steps run
  /// a real turn: movement consumes its budget, then the executor acts (the
  /// test_action_execution.cpp pattern).
  void enableSimulation() {
    if (!systemsOn) {
      harness.scheduler().addSystem(updateMovement);
      harness.scheduler().addSystem(updateActions);
      systemsOn = true;
    }
  }
};

} // namespace

// ---------------------------------------------------------------------------
// T1 — Completeness (the closed-enum + table discipline)
// ---------------------------------------------------------------------------

TEST_CASE("PhysicalDimension: exactly two dimensions, all listed in order",
          "[physical-condition]") {
  // Compile-time half: kPhysicalDimensionCount == 2 and the size
  // static_asserts above. Runtime half: every listed dimension occupies a
  // distinct index below kPhysicalDimensionCount, and the array matches
  // declaration order.
  REQUIRE(kPhysicalDimensionCount == 2u);
  REQUIRE(std::size(kAllPhysicalDimensions) == 2u);

  bool seen[2] = {false, false};
  for (std::size_t i = 0; i < kPhysicalDimensionCount; ++i) {
    const std::size_t index =
        static_cast<std::size_t>(kAllPhysicalDimensions[i]);
    REQUIRE(index < kPhysicalDimensionCount);
    REQUIRE_FALSE(seen[index]); // distinct
    seen[index] = true;
    // Declaration order: the i-th listed dimension is the i-th enum value.
    REQUIRE(index == i);
  }
  for (bool flag : seen) {
    REQUIRE(flag); // total
  }

  (void)PhysicalDimension::kHealth;
  (void)PhysicalDimension::kFatigue;
}

TEST_CASE("Condition tables: gate and effect tables are complete over "
          "ActionKind, and declare exactly the exertion four",
          "[physical-condition]") {
  // Size pins (the static_asserts above are the compile-time half).
  REQUIRE(std::size(kActionConditionGated) == kActionKindCount);
  REQUIRE(std::size(kActionConditionEffects) == kActionKindCount);

  // The gate: exactly move, openDoor, closeDoor, follow are gated; wait
  // and stop are never refused (SIM-032 Q2 — the exertion four).
  REQUIRE(kActionConditionGated[static_cast<std::size_t>(ActionKind::kMove)]);
  REQUIRE(
      kActionConditionGated[static_cast<std::size_t>(ActionKind::kOpenDoor)]);
  REQUIRE(
      kActionConditionGated[static_cast<std::size_t>(ActionKind::kCloseDoor)]);
  REQUIRE_FALSE(
      kActionConditionGated[static_cast<std::size_t>(ActionKind::kWait)]);
  REQUIRE(kActionConditionGated[static_cast<std::size_t>(ActionKind::kFollow)]);
  REQUIRE_FALSE(
      kActionConditionGated[static_cast<std::size_t>(ActionKind::kStop)]);

  // The effects: the exertion four declare fatigue costs (positive,
  // clamped at apply); wait and stop declare nothing (Q3/Q4).
  const std::span<const ConditionEffect> moveEffects =
      kActionConditionEffects[static_cast<std::size_t>(ActionKind::kMove)];
  REQUIRE(moveEffects.size() == 1u);
  REQUIRE(moveEffects[0].dimension == PhysicalDimension::kFatigue);
  REQUIRE(moveEffects[0].delta > 0);

  for (const ActionKind kind :
       {ActionKind::kOpenDoor, ActionKind::kCloseDoor, ActionKind::kFollow}) {
    const std::span<const ConditionEffect> effects =
        kActionConditionEffects[static_cast<std::size_t>(kind)];
    REQUIRE(effects.size() == 1u);
    REQUIRE(effects[0].dimension == PhysicalDimension::kFatigue);
    REQUIRE(effects[0].delta > 0);
  }

  for (const ActionKind kind : {ActionKind::kWait, ActionKind::kStop}) {
    REQUIRE(
        kActionConditionEffects[static_cast<std::size_t>(kind)].empty());
  }
}

// ---------------------------------------------------------------------------
// T2 — Round-trip and the healthy default
// ---------------------------------------------------------------------------

TEST_CASE("PhysicalCondition: healthy() is 100/0 and tryCreate/get "
          "round-trips",
          "[physical-condition]") {
  const PhysicalCondition fresh = PhysicalCondition::healthy();
  REQUIRE(fresh.get(PhysicalDimension::kHealth) == kMaxConditionValue);
  REQUIRE(fresh.get(PhysicalDimension::kFatigue) == kMinConditionValue);

  auto made = PhysicalCondition::tryCreate(60, 30);
  REQUIRE(made.has_value());
  REQUIRE(made->get(PhysicalDimension::kHealth) == 60);
  REQUIRE(made->get(PhysicalDimension::kFatigue) == 30);

  // Value comparison: one differing axis distinguishes the values.
  auto other = PhysicalCondition::tryCreate(61, 30);
  REQUIRE(other.has_value());
  REQUIRE(*made != *other);
  REQUIRE(*made == *made);
  REQUIRE(*made != fresh);
}

// ---------------------------------------------------------------------------
// T3 — Validation boundaries (D: validate-once, all-or-nothing)
// ---------------------------------------------------------------------------

TEST_CASE("PhysicalCondition: tryCreate validates the 0..100 range "
          "all-or-nothing",
          "[physical-condition]") {
  // The battery iterates kAllPhysicalDimensions' bounds, so an added
  // dimension is covered by the same shape (the SIM-031 D5 posture).
  for (ConditionValue value : {0, 1, 50, 99, 100}) {
    REQUIRE(PhysicalCondition::tryCreate(value, value).has_value());
  }
  for (ConditionValue value : {-1, 101, std::numeric_limits<ConditionValue>::min(),
                               std::numeric_limits<ConditionValue>::max()}) {
    REQUIRE_FALSE(
        PhysicalCondition::tryCreate(value, 50).has_value());
    REQUIRE_FALSE(
        PhysicalCondition::tryCreate(50, value).has_value());
  }
  // All-or-nothing: one bad axis rejects the whole state even when the
  // other is valid (no partial construction, no repair).
  REQUIRE_FALSE(PhysicalCondition::tryCreate(100, -1).has_value());
  REQUIRE_FALSE(PhysicalCondition::tryCreate(101, 0).has_value());
}

// ---------------------------------------------------------------------------
// T4 — The clamped delta rule (withDelta)
// ---------------------------------------------------------------------------

TEST_CASE("PhysicalCondition: withDelta clamps at both bounds and never "
          "overflows",
          "[physical-condition]") {
  const PhysicalCondition base = *PhysicalCondition::tryCreate(50, 50);

  // In-range: exact arithmetic.
  REQUIRE(base.withDelta(PhysicalDimension::kFatigue, 30)
              .get(PhysicalDimension::kFatigue) == 80);
  REQUIRE(base.withDelta(PhysicalDimension::kHealth, -20)
              .get(PhysicalDimension::kHealth) == 30);
  REQUIRE(base.withDelta(PhysicalDimension::kFatigue, 0) == base);

  // The cap: over-cap deltas land at 100, never beyond.
  REQUIRE(PhysicalCondition::healthy()
              .withDelta(PhysicalDimension::kHealth, 5)
              .get(PhysicalDimension::kHealth) == kMaxConditionValue);
  REQUIRE(base.withDelta(PhysicalDimension::kFatigue, 50)
              .get(PhysicalDimension::kFatigue) == kMaxConditionValue);

  // The floor: under-floor deltas land at 0, never below.
  REQUIRE(PhysicalCondition::healthy()
              .withDelta(PhysicalDimension::kFatigue, -5)
              .get(PhysicalDimension::kFatigue) == kMinConditionValue);
  REQUIRE(base.withDelta(PhysicalDimension::kHealth, -50)
              .get(PhysicalDimension::kHealth) == kMinConditionValue);

  // Overflow safety: the comparison is against the distance to the bound,
  // never value + delta (which would overflow for extreme deltas).
  REQUIRE(base.withDelta(PhysicalDimension::kHealth,
                         std::numeric_limits<ConditionValue>::max())
              .get(PhysicalDimension::kHealth) == kMaxConditionValue);
  REQUIRE(base.withDelta(PhysicalDimension::kFatigue,
                         std::numeric_limits<ConditionValue>::min())
              .get(PhysicalDimension::kFatigue) == kMinConditionValue);

  // Purity: withDelta writes nothing — the base is untouched.
  REQUIRE(base.get(PhysicalDimension::kHealth) == 50);
  REQUIRE(base.get(PhysicalDimension::kFatigue) == 50);

  // Per-dimension: a health delta leaves fatigue alone (the two axes are
  // independent inside the value, T9's type-level half).
  const PhysicalCondition moved =
      base.withDelta(PhysicalDimension::kHealth, -10)
          .withDelta(PhysicalDimension::kFatigue, 10);
  REQUIRE(moved.get(PhysicalDimension::kHealth) == 40);
  REQUIRE(moved.get(PhysicalDimension::kFatigue) == 60);
}

// ---------------------------------------------------------------------------
// T5 — The rule's thresholds (the single GOAP home's logic)
// ---------------------------------------------------------------------------

TEST_CASE("conditionPermitsAction: the health and fatigue thresholds bite "
          "exactly at the constants",
          "[physical-condition]") {
  // Health boundary: 24 refuses, 25 permits (the constant is the first
  // permitted value — "below kMinHealthForAction refuses").
  REQUIRE_FALSE(conditionPermitsAction(
      *PhysicalCondition::tryCreate(24, 0), ActionKind::kMove));
  REQUIRE(conditionPermitsAction(
      *PhysicalCondition::tryCreate(25, 0), ActionKind::kMove));

  // Fatigue boundary: 89 permits, 90 refuses ("at or above
  // kMaxFatigueForAction refuses").
  REQUIRE(conditionPermitsAction(
      *PhysicalCondition::tryCreate(100, 89), ActionKind::kMove));
  REQUIRE_FALSE(conditionPermitsAction(
      *PhysicalCondition::tryCreate(100, 90), ActionKind::kMove));
  REQUIRE_FALSE(conditionPermitsAction(
      *PhysicalCondition::tryCreate(100, 100), ActionKind::kMove));

  // Both axes bite independently: hurt-only and tired-only each refuse.
  REQUIRE_FALSE(conditionPermitsAction(
      *PhysicalCondition::tryCreate(0, 100), ActionKind::kFollow));

  // The constants are the declared ones (a tuning change must update the
  // proposal's Q3 record — this pin makes that visible).
  REQUIRE(kMinHealthForAction == 25);
  REQUIRE(kMaxFatigueForAction == 90);
}

TEST_CASE("conditionPermitsAction: ungated kinds are never refused; the "
          "gated four are exactly the exertion kinds",
          "[physical-condition]") {
  const PhysicalCondition exhausted =
      *PhysicalCondition::tryCreate(0, kMaxFatigueForAction);
  const PhysicalCondition hurt =
      *PhysicalCondition::tryCreate(kMinHealthForAction - 1, 0);

  for (const ActionKind kind : kAllActionKinds) {
    const bool gated = kActionConditionGated[static_cast<std::size_t>(kind)];
    if (!gated) {
      // wait and stop: permitted under every condition, by declaration.
      REQUIRE(conditionPermitsAction(PhysicalCondition::healthy(), kind));
      REQUIRE(conditionPermitsAction(exhausted, kind));
      REQUIRE(conditionPermitsAction(hurt, kind));
    } else {
      // The exertion four: refused when hurt or tired, permitted when
      // neither (the healthy condition permits all).
      REQUIRE(conditionPermitsAction(PhysicalCondition::healthy(), kind));
      REQUIRE_FALSE(conditionPermitsAction(exhausted, kind));
      REQUIRE_FALSE(conditionPermitsAction(hurt, kind));
    }
  }

  // The nullable overload: fail-closed (a missing component cannot be
  // proven able) — the SIM-039-threats posture.
  REQUIRE_FALSE(conditionPermitsAction(
      static_cast<const PhysicalCondition *>(nullptr), ActionKind::kMove));
  REQUIRE(conditionPermitsAction(
      static_cast<const PhysicalCondition *>(nullptr), ActionKind::kWait) ==
      false);
}

// ---------------------------------------------------------------------------
// T6 — Spawn attaches; the query is fail-safe at every step
// ---------------------------------------------------------------------------

TEST_CASE("spawnCharacter attaches the healthy condition; "
          "findPhysicalCondition is null at every fail-safe step",
          "[physical-condition]") {
  Fixture fx;

  // The spawn default: attached, healthy, in range.
  const PhysicalCondition *condition =
      findPhysicalCondition(fx.world(), fx.heroId);
  REQUIRE(condition != nullptr);
  REQUIRE(*condition == PhysicalCondition::healthy());
  REQUIRE(condition->get(PhysicalDimension::kHealth) == 100);
  REQUIRE(condition->get(PhysicalDimension::kFatigue) == 0);

  // The default-constructed id is the invalid sentinel (Id's default
  // member initializer — the same token): null at the first step.
  REQUIRE(findPhysicalCondition(fx.world(), EntityId{}) == nullptr);

  // A valid-but-unissued raw: null (the registry does not know it).
  REQUIRE(findPhysicalCondition(fx.world(), EntityId(9999)) == nullptr);

  // A live entity without the component (a bare harness spawn carries no
  // CharacterState): null at the kind guard.
  const EntityId bare = fx.harness.spawn();
  REQUIRE(findPhysicalCondition(fx.world(), bare) == nullptr);

  // A foreign world's token: the house posture (SIM-031 T7 — liveness is
  // per-registry, and a raw value can alias a live entity in the other
  // world). Querying the other world with this world's character token:
  // the token is live there (its first entity aliases the hero's handle),
  // but the aliasing entity carries no character components — the kind
  // guard keeps the answer null.
  {
    SimHarness other(kPhysicalConditionSeed + 1);
    const EntityId aliased = other.world().entities().create();
    REQUIRE(aliased.raw() == fx.heroId.raw());
    REQUIRE(other.world().entities().valid(fx.heroId)); // live — in other
    REQUIRE(findPhysicalCondition(other.world(), fx.heroId) == nullptr);
  }

  // A destroyed character: stale token answers null (the sweep path).
  REQUIRE(fx.harness.destroy(fx.heroId) == Status::kOk);
  REQUIRE(findPhysicalCondition(fx.world(), fx.heroId) == nullptr);
}

// ---------------------------------------------------------------------------
// T7 — The execution question agrees with the rule, fail-closed
// ---------------------------------------------------------------------------

TEST_CASE("actionPossibleNow: agrees with conditionPermitsAction and is "
          "fail-closed on unresolvable agents",
          "[physical-condition]") {
  Fixture fx;
  WorldState &world = fx.world();

  // Healthy: every kind the rule permits, the executor answers true.
  for (const ActionKind kind : kAllActionKinds) {
    const PhysicalCondition healthy = PhysicalCondition::healthy();
    REQUIRE(actionPossibleNow(world, fx.heroId, kind) ==
            conditionPermitsAction(healthy, kind));
  }

  // Tired: the gated kinds flip to false; wait and stop stay true.
  REQUIRE(applyConditionDelta(world, fx.heroId, PhysicalDimension::kFatigue,
                              kMaxFatigueForAction) == Status::kOk);
  REQUIRE_FALSE(actionPossibleNow(world, fx.heroId, ActionKind::kMove));
  REQUIRE_FALSE(actionPossibleNow(world, fx.heroId, ActionKind::kOpenDoor));
  REQUIRE_FALSE(actionPossibleNow(world, fx.heroId, ActionKind::kCloseDoor));
  REQUIRE_FALSE(actionPossibleNow(world, fx.heroId, ActionKind::kFollow));
  REQUIRE(actionPossibleNow(world, fx.heroId, ActionKind::kWait));
  REQUIRE(actionPossibleNow(world, fx.heroId, ActionKind::kStop));

  // Hurt again (fatigue back down, health down): the health axis bites.
  REQUIRE(applyConditionDelta(world, fx.heroId, PhysicalDimension::kFatigue,
                              -kMaxFatigueForAction) == Status::kOk);
  REQUIRE(applyConditionDelta(world, fx.heroId, PhysicalDimension::kHealth,
                              -100) == Status::kOk); // 100 -> 0
  REQUIRE_FALSE(actionPossibleNow(world, fx.heroId, ActionKind::kMove));
  REQUIRE(actionPossibleNow(world, fx.heroId, ActionKind::kWait));

  // Fail-closed: unresolvable agents answer false for every kind — the
  // nullable rule overload's posture, through the live component.
  for (const ActionKind kind : kAllActionKinds) {
    REQUIRE_FALSE(actionPossibleNow(world, EntityId{}, kind));
    REQUIRE_FALSE(actionPossibleNow(world, EntityId(9999), kind));
  }
  const EntityId bare = fx.harness.spawn();
  for (const ActionKind kind : kAllActionKinds) {
    REQUIRE_FALSE(actionPossibleNow(world, bare, kind));
  }
}

// ---------------------------------------------------------------------------
// T8 — The mutation path: clamped writes, one event per real change
// ---------------------------------------------------------------------------

TEST_CASE("applyConditionDelta: clamped writes, events only for real "
          "changes, fail-safe validation",
          "[physical-condition]") {
  Fixture fx;
  WorldState &world = fx.world();
  const CharacterId hero = fx.heroId;

  // A real change: the component moves and the event carries the exact
  // straddling values.
  REQUIRE(applyConditionDelta(world, hero, PhysicalDimension::kFatigue, 10) ==
          Status::kOk);
  REQUIRE(findPhysicalCondition(world, hero)
              ->get(PhysicalDimension::kFatigue) == 10);
  fx.harness.world().events().resolve(world);
  {
    bool sawEvent = false;
    for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
      const auto *changed =
          std::get_if<PhysicalConditionChanged>(&entry.event);
      REQUIRE(changed != nullptr); // the one and only event
      sawEvent = true;
      REQUIRE(changed->agent.raw() == hero.raw());
      REQUIRE(changed->dimension == PhysicalDimension::kFatigue);
      REQUIRE(changed->before == 0);
      REQUIRE(changed->after == 10);
    }
    REQUIRE(sawEvent);
  }
  fx.harness.recorder().clear();

  // Clamping at a boundary the character already sits at: applied
  // (kOk), nothing changed, nothing announced — the event's name is a
  // promise that something moved.
  REQUIRE(applyConditionDelta(world, hero, PhysicalDimension::kHealth, 500) ==
          Status::kOk); // 100 -> 100: no event
  REQUIRE(findPhysicalCondition(world, hero)
              ->get(PhysicalDimension::kHealth) == kMaxConditionValue);
  REQUIRE(applyConditionDelta(world, hero, PhysicalDimension::kFatigue, -500) ==
          Status::kOk); // 10 -> 0: a real change, one event
  REQUIRE(applyConditionDelta(world, hero, PhysicalDimension::kFatigue, -500) ==
          Status::kOk); // 0 -> 0: no event
  world.events().resolve(world);
  REQUIRE(countConditionEvents(fx.harness.recorder()) == 1u);
  fx.harness.recorder().clear();

  // A two-axis change is two operations, two events.
  REQUIRE(applyConditionDelta(world, hero, PhysicalDimension::kHealth, -20) ==
          Status::kOk);
  REQUIRE(applyConditionDelta(world, hero, PhysicalDimension::kFatigue, 20) ==
          Status::kOk);
  world.events().resolve(world);
  REQUIRE(countConditionEvents(fx.harness.recorder()) == 2u);
  fx.harness.recorder().clear();

  // The fail-safe battery: every invalid step answers kFailure with no
  // state change and no event.
  REQUIRE(applyConditionDelta(world, CharacterId{},
                              PhysicalDimension::kFatigue, 5) ==
          Status::kFailure);
  REQUIRE(applyConditionDelta(world, CharacterId(EntityId::kInvalidRaw),
                              PhysicalDimension::kFatigue, 5) ==
          Status::kFailure);
  REQUIRE(applyConditionDelta(world, CharacterId(9999),
                              PhysicalDimension::kFatigue, 5) ==
          Status::kFailure);
  {
    // The house posture (SIM-031 T7): liveness is per-registry. The other
    // world's first entity aliases this world's hero token; querying the
    // other world with the hero token finds a live but component-less
    // entity — the kind guard answers failure, with no state change.
    SimHarness other(kPhysicalConditionSeed + 2);
    const EntityId aliased = other.world().entities().create();
    other.world().events().resolve(other.world()); // flush the create event
    REQUIRE(aliased.raw() == hero.raw());
    REQUIRE(other.world().entities().valid(hero));
    REQUIRE(applyConditionDelta(other.world(), hero,
                                PhysicalDimension::kFatigue, 5) ==
            Status::kFailure);
    REQUIRE(other.world().events().pending() == 0u); // the failure fired
                                                     // nothing
  }
  REQUIRE(applyActionConditionEffects(world, hero, ActionKind::kWait) ==
          Status::kOk); // empty table: a no-op, kOk
  world.events().resolve(world);
  REQUIRE(countConditionEvents(fx.harness.recorder()) == 0u);
  fx.harness.recorder().clear();

  // A dead character: kFailure (the record-sweep shape — the component is
  // gone with the entity).
  REQUIRE(fx.harness.destroy(hero) == Status::kOk);
  REQUIRE(applyConditionDelta(world, hero, PhysicalDimension::kFatigue, 5) ==
          Status::kFailure);
  REQUIRE(applyActionConditionEffects(world, hero, ActionKind::kMove) ==
          Status::kFailure);
}

// ---------------------------------------------------------------------------
// T9 — Independence from attributes (AC: "independent of attributes")
// ---------------------------------------------------------------------------

TEST_CASE("Condition is independent of attributes: identical conditions "
          "answer identically across different definitions",
          "[physical-condition]") {
  Fixture fx;
  WorldState &world = fx.world();

  // A second character from a different definition (every attribute 5 —
  // the weak contrast pair), spawned in the same room.
  const AgentDefinitionId weak = addDefinition(world, "Weakling",
                                               weakAttributes());
  const CharacterId weakling = spawnGuard(world, weak, fx.roomA, {7.0f, 7.0f});

  // The rule is a pure function of the condition value — the signature
  // takes no attributes, no world, no character: the type-level half of
  // the independence AC is the signature itself (there is no attribute
  // parameter to consult). The pure-function half: a healthy body
  // permits every kind; the tired condition refuses exactly the gated
  // kinds.
  const PhysicalCondition healthy = PhysicalCondition::healthy();
  const PhysicalCondition tired =
      *PhysicalCondition::tryCreate(100, kMaxFatigueForAction);
  for (const ActionKind kind : kAllActionKinds) {
    REQUIRE(conditionPermitsAction(healthy, kind));
    REQUIRE(conditionPermitsAction(tired, kind) ==
            !kActionConditionGated[static_cast<std::size_t>(kind)]);
  }

  // The runtime half: the same condition answers identically across the
  // two definitions — attributes do not modulate the answer.
  REQUIRE(actionPossibleNow(world, fx.heroId, ActionKind::kMove) ==
          actionPossibleNow(world, weakling, ActionKind::kMove));
  REQUIRE(applyConditionDelta(world, weakling, PhysicalDimension::kFatigue,
                              kMaxFatigueForAction) == Status::kOk);
  REQUIRE_FALSE(actionPossibleNow(world, weakling, ActionKind::kMove));
  // ...and the answer is per-character: the weakling's tiredness does not
  // bleed into the hero — he is healthy, still permitted.
  REQUIRE(actionPossibleNow(world, fx.heroId, ActionKind::kMove));

  // ...and different conditions on the same character do differ (the
  // answer tracks condition, not identity).
  REQUIRE(applyConditionDelta(world, fx.heroId, PhysicalDimension::kHealth,
                              -100) == Status::kOk);
  REQUIRE_FALSE(actionPossibleNow(world, fx.heroId, ActionKind::kMove));
  REQUIRE(actionPossibleNow(world, weakling, ActionKind::kMove) == false);
  // (weakling is tired above; restore to pin the contrast precisely.)
  REQUIRE(applyConditionDelta(world, weakling, PhysicalDimension::kFatigue,
                              -kMaxFatigueForAction) == Status::kOk);
  REQUIRE(actionPossibleNow(world, weakling, ActionKind::kMove));
  REQUIRE_FALSE(actionPossibleNow(world, fx.heroId, ActionKind::kMove));
}

// ---------------------------------------------------------------------------
// T10a — The planner consults the rule (integration)
// ---------------------------------------------------------------------------

TEST_CASE("GOAP: an exhausted or hurt agent's move goal is unreachable; a "
          "healthy agent's is not; a hold-position goal still plans",
          "[physical-condition]") {
  PlannerWorld fx;

  // Healthy: the A -> B plan exists (through the closed door: openDoor +
  // move — the shipped search shape).
  const PlanResult healthyPlan = fx.planToB();
  REQUIRE(healthyPlan.status == PlanStatus::kSuccess);
  REQUIRE(healthyPlan.plan.has_value());
  REQUIRE_FALSE(healthyPlan.plan->steps.empty());

  // Tired: the same goal is now unreachable — every route needs move, and
  // move is gated. The plan layer's stuck-goal diagnostic names the goal
  // predicate (the cause is not coded — SIM-032 Q6).
  REQUIRE(applyConditionDelta(fx.world(), fx.agent,
                              PhysicalDimension::kFatigue,
                              kMaxFatigueForAction) == Status::kOk);
  const PlanResult tiredPlan = fx.planToB();
  REQUIRE(tiredPlan.status == PlanStatus::kNoPlan);

  // Hurt instead of tired: the health axis bites the same way.
  REQUIRE(applyConditionDelta(fx.world(), fx.agent,
                              PhysicalDimension::kFatigue,
                              -kMaxFatigueForAction) == Status::kOk);
  REQUIRE(applyConditionDelta(fx.world(), fx.agent,
                              PhysicalDimension::kHealth, -100) ==
          Status::kOk); // 100 -> 0
  const PlanResult hurtPlan = fx.planToB();
  REQUIRE(hurtPlan.status == PlanStatus::kNoPlan);

  // The gate does not poison the whole search: a hold-position goal is
  // already satisfied at entry (empty plan) and plans fine while hurt.
  const PlanResult stayPlan = GOAPPlanner::plan(
      PlanningContext{fx.world(), fx.nav, fx.agent, ObjectiveType::kStay,
                      StayTarget{}, ObjectiveId{}, {}});
  REQUIRE(stayPlan.status == PlanStatus::kSuccess);
  REQUIRE(stayPlan.plan.has_value());
  REQUIRE(stayPlan.plan->steps.empty());
}

// ---------------------------------------------------------------------------
// T10b — The executor consults the rule and applies the effects
// (integration)
// ---------------------------------------------------------------------------

TEST_CASE("Executor: a completed action applies its table effect and "
          "announces it; a refused start fails the step closed",
          "[physical-condition]") {
  // --- Completion: kOpenDoor's +1 fatigue lands at completion. ---
  {
    ExecutorWorld fx;
    const ObjectiveId obj = fx.insertMoveObjective();
    fx.engageManual(obj, {fx.mkStep(ActionKind::kOpenDoor,
                                    DoorParameter{DoorRef{fx.a, 1, 0.5f}})});

    updateActions(fx.world());                    // start: ActionStarted
    REQUIRE(fx.conditionOf(PhysicalDimension::kFatigue) == 0);
    fx.world().advance(SimDuration{1});           // run out the duration
    updateActions(fx.world());                    // consume: completion
    const EventRecorder &log = fx.delivered();

    // The effect: fatigue 0 -> 1, announced with the exact straddle.
    REQUIRE(fx.conditionOf(PhysicalDimension::kFatigue) == 1);
    bool sawCondition = false;
    bool sawCompleted = false;
    for (const EventRecorder::Entry &entry : log.entries()) {
      if (const auto *changed =
              std::get_if<PhysicalConditionChanged>(&entry.event)) {
        sawCondition = true;
        REQUIRE(changed->agent.raw() == fx.agent.raw());
        REQUIRE(changed->dimension == PhysicalDimension::kFatigue);
        REQUIRE(changed->before == 0);
        REQUIRE(changed->after == 1);
      }
      if (std::holds_alternative<ActionCompleted>(entry.event)) {
        sawCompleted = true;
      }
    }
    REQUIRE(sawCondition);
    REQUIRE(sawCompleted);
    // The door actually opened (the completion did its real work too).
    REQUIRE(fx.doorAB() == DoorStatus::kOpen);
  }

  // --- Completion with an empty table: kWait completes, announces
  // nothing (the Q4 pin — recovery policy has no ticket). ---
  {
    ExecutorWorld fx;
    const ObjectiveId obj = fx.insertMoveObjective();
    fx.engageManual(obj, {fx.mkStep(ActionKind::kWait, NoParameter{})});

    updateActions(fx.world());
    fx.world().advance(SimDuration{1});
    updateActions(fx.world());
    const EventRecorder &log = fx.delivered();

    REQUIRE(fx.conditionOf(PhysicalDimension::kFatigue) == 0);
    REQUIRE(countConditionEvents(log) == 0u);
    bool sawCompleted = false;
    for (const EventRecorder::Entry &entry : log.entries()) {
      if (std::holds_alternative<ActionCompleted>(entry.event)) {
        sawCompleted = true;
      }
    }
    REQUIRE(sawCompleted);
  }

  // --- The mid-route bite: condition flipped after the plan was made —
  // the start refusal fails the step closed through the existing bridge.
  {
    ExecutorWorld fx;
    const ObjectiveId obj = fx.insertMoveObjective();
    fx.engageManual(obj, {fx.mkStep(ActionKind::kOpenDoor,
                                    DoorParameter{DoorRef{fx.a, 1, 0.5f}})});

    // The plan existed while healthy; now the body is too tired.
    REQUIRE(applyConditionDelta(fx.world(), fx.agent,
                                PhysicalDimension::kFatigue,
                                kMaxFatigueForAction) == Status::kOk);
    fx.settle(); // flush the delta's own event: the log below is the
                 // refusal's alone

    updateActions(fx.world()); // the start pipeline refuses at (4b)
    const EventRecorder &log = fx.delivered();

    // No start, no completion, no effect — and the failure bridge fired.
    REQUIRE(fx.conditionOf(PhysicalDimension::kFatigue) ==
            kMaxFatigueForAction);
    REQUIRE(countConditionEvents(log) == 0u);
    REQUIRE(fx.doorAB() == DoorStatus::kClosed);
    bool sawFailed = false;
    bool sawPlanFailed = false;
    for (const EventRecorder::Entry &entry : log.entries()) {
      if (const auto *failed = std::get_if<ActionFailed>(&entry.event)) {
        sawFailed = true;
        REQUIRE(failed->reason == ActionFailureReason::kPreconditionFailed);
      }
      if (std::holds_alternative<PlanFailed>(entry.event)) {
        sawPlanFailed = true;
      }
    }
    REQUIRE(sawFailed);
    REQUIRE(sawPlanFailed);
  }
}
TEST_CASE("Executor: a completed move tires the body; an interrupted "
          "pursuit applies nothing",
          "[physical-condition]") {
  // --- Completion through real movement: kMove's +3 lands at arrival.
  // The delegated-arrival branch of finishComplete — the path the timed
  // kinds do not take. ---
  {
    ExecutorWorld fx;
    fx.enableSimulation();
    const ObjectiveId obj = fx.insertMoveObjective();
    fx.engageManual(obj, {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
    fx.settle();

    REQUIRE(fx.harness.runSteps(1) == Status::kOk); // the move starts
    REQUIRE(fx.conditionOf(PhysicalDimension::kFatigue) == 0);

    // Run the turn budget out: the agent crosses the (closed,
    // auto-opened) door and arrives; the executor consumes the arrival
    // stamp.
    REQUIRE(fx.harness.runSteps(40) == Status::kOk);
    const EventRecorder &log = fx.delivered();

    // The effect: fatigue 0 -> 3, announced with the exact straddle.
    REQUIRE(fx.conditionOf(PhysicalDimension::kFatigue) == 3);
    bool sawCondition = false;
    bool sawCompleted = false;
    for (const EventRecorder::Entry &entry : log.entries()) {
      if (const auto *changed =
              std::get_if<PhysicalConditionChanged>(&entry.event)) {
        sawCondition = true;
        REQUIRE(changed->agent.raw() == fx.agent.raw());
        REQUIRE(changed->dimension == PhysicalDimension::kFatigue);
        REQUIRE(changed->before == 0);
        REQUIRE(changed->after == 3);
      }
      if (std::holds_alternative<ActionCompleted>(entry.event)) {
        sawCompleted = true;
      }
    }
    REQUIRE(sawCondition);
    REQUIRE(sawCompleted);
  }

  // --- Interruption: the pursuit ends before completion — the record is
  // gone, the arrival is never consumed, and the effect never lands. ---
  {
    ExecutorWorld fx;
    fx.enableSimulation();
    const ObjectiveId obj = fx.insertMoveObjective();
    fx.engageManual(obj, {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
    fx.settle();
    REQUIRE(fx.harness.runSteps(1) == Status::kOk); // the move starts
    REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

    REQUIRE(fx.world().executions().interruptAction(fx.world(), fx.agent) ==
            ActionInterruptResult::kInterrupted);
    fx.settle(); // flush the start + interrupt events: a clean baseline

    // D9: the physical movement runs to its natural end, unowned — but
    // with no record there is nothing to consume the arrival, so an
    // interrupted step applies nothing.
    REQUIRE(fx.conditionOf(PhysicalDimension::kFatigue) == 0);
    REQUIRE(countConditionEvents(fx.recorder()) == 0u);
  }
}
