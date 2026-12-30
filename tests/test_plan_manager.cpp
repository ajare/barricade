// ---------------------------------------------------------------------------
// SIM-026: the [plan-manager] suite.
//
// System-tier tests (proposal §6): real WorldStates with compiled
// blueprints, real ObjectiveManagers with holdings made through
// insertObjective, real KnowledgeBases populated through the shipped
// belief path, and the GOAPPlanner itself for replan tests — the planner
// is the ticket's upstream, its results are fixtures, not mocks.
//
// The eleven areas follow the proposal's verification plan: association
// (AC1), interruption preserving the objective (AC2), the validity
// lenses (world + knowledge), advance/completion/empty plans, replanning,
// the failure-vs-abandonment differential, reasoned removal (AC4),
// storage, determinism, and the orphan/absorb guards.
//
// Fixture layout convention (the test_goap_planner/test_objective_manager
// shapes): a chain A —(door AB)— B —(door BC)— C with doors kClosed after
// compile (the compile rule), plus an isolated room D with no doors (the
// no-route shape); the agent spawns in A, a second character and a follow
// target in B.
// ---------------------------------------------------------------------------

#include "barricade/world/plan_manager.hpp"

#include <catch.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/goap_planner.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_manager.hpp"
#include "support/event_recorder.hpp"
#include "support/sim_harness.hpp"

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

constexpr std::uint64_t kPlanManagerSeed = 0x026BAADC0DEULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_goap_planner.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy).
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  RoomId id;
  REQUIRE(world.blueprint().addRoom(std::move(*def), id) == Status::kOk);
  return id;
}

AgentDefinitionId addDefinition(WorldState &world,
                                const std::string &name = "Guard") {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(CharacterDefinition{name, CharacterProperties{}},
                               id) == Status::kOk);
  return id;
}

CharacterId spawnGuard(WorldState &world, AgentDefinitionId def, RoomId room,
                       Vec2 position) {
  CharacterId id;
  REQUIRE(spawnCharacter(world, def, room, position, id) == Status::kOk);
  return id;
}

/// Seed one belief through the shipped path: publish + resolve. The tests
/// are about what the manager reads from the KnowledgeBase, so the belief
/// is real, not component surgery.
void seedBelief(WorldState &world, CharacterId observer, CharacterId observed,
                RoomId room, Vec2 position) {
  world.events().publish(
      ObservationMade{Observation{observer, observed, room, position,
                                  SimTimePoint{},
                                  kDefaultObservationConfidence,
                                  ObservationKind::kSameRoom}});
  world.events().resolve(world);
}

/// A definition of the given type with the chosen persistence policy.
ObjectiveDefinition defOf(ObjectiveType type,
                          ObjectivePersistence persistence =
                              ObjectivePersistence::kPersistent) {
  ObjectiveDefinition def;
  def.type = type;
  def.persistence = persistence;
  return def;
}

/// The destination room of a step's parameter (the planner suite's
/// helper, mirrored).
RoomId roomOf(const ActionParameter &parameter) {
  REQUIRE(parameter.index() == 0); // RoomParameter
  return std::get<RoomParameter>(parameter).room;
}

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

/// The plan-management standing world: the chain A—B—C (doors closed
/// after compile) plus an isolated room D, the blueprint compiled, the
/// knowledge system installed, three characters spawned (the pursuing
/// agent in A; `other` and the follow `target` in B). The recorder starts
/// from a settled baseline: every test measures only its own operations.
struct PlanWorld {
  SimHarness harness;
  RoomId a;
  RoomId b;
  RoomId c;
  RoomId isolated;
  AgentDefinitionId guard;
  CharacterId agent;  // the pursuing agent (in A)
  CharacterId other;  // a second character (in B) — owner-mismatch probes
  CharacterId target; // the follow target (in B)

  PlanWorld() : harness(kPlanManagerSeed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    c = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    isolated = addRoom(world, roomSquare(40.0f, 0.0f), "D");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(b, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // The belief path: without the subscriber, published observations
    // evaporate (the bus keeps no history) and seedBelief seeds nothing.
    installKnowledge(world);
    guard = addDefinition(world);
    agent = spawnGuard(world, guard, a, {3.0f, 5.0f});
    other = spawnGuard(world, guard, b, {13.0f, 5.0f});
    target = spawnGuard(world, guard, b, {15.0f, 5.0f});
    settle(); // flush the spawns' events: a clean "nothing published" baseline
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }
  PlanManager &plans() noexcept { return world().plans(); }
  const PlanManager &plans() const noexcept { return world().plans(); }
  ObjectiveManager &objectives() noexcept { return world().objectives(); }
  const ObjectiveManager &objectives() const noexcept {
    return world().objectives();
  }
  EventRecorder &recorder() noexcept { return harness.recorder(); }
  const EventRecorder &recorder() const noexcept {
    return harness.recorder();
  }

  /// \brief Deliver every pending event, then expose the recorded log.
  ///
  /// The house idiom in one call: a read of the log must never observe
  /// undelivered events (publish queues, resolve delivers — event_bus.hpp).
  /// Every test read goes through here, so a missed resolve is impossible.
  /// resolve is idempotent, so repeated reads are safe.
  const EventRecorder &delivered() noexcept {
    resolveAll();
    return harness.recorder();
  }

  /// Flush every queued event so `pending() == 0` is a clean baseline.
  void resolveAll() { world().events().resolve(world()); }

  /// Resolve and drop the log — the "zero events" baseline.
  void settle() {
    resolveAll();
    recorder().clear();
  }

  /// Insert an objective through the real manager; REQUIREs kInserted.
  ObjectiveId insert(ObjectiveType type, const ObjectiveTarget &target,
                     ObjectivePersistence persistence, CharacterId who,
                     float priority = 1.0f) {
    ObjectiveId id;
    REQUIRE(objectives().insertObjective(
                world(), who, defOf(type, persistence), target,
                ObjectiveSource::kPlayer, priority, id) ==
            ObjectiveInsertResult::kInserted);
    return id;
  }

  /// Plan through the real planner, from the objective's own shape.
  PlanResult planFor(ObjectiveType type, const ObjectiveTarget &target,
                     ObjectiveId objectiveId,
                     CharacterId who) const {
    const PlanningContext context{world(), world().environment().navigation(),
                                  who, type, target, objectiveId,
                                  PlanningBounds{}};
    return GOAPPlanner::plan(context);
  }

  /// Plan + engage in one step (REQUIREs success); returns the plan.
  Plan engagePlanned(ObjectiveId objectiveId, ObjectiveType type,
                     const ObjectiveTarget &target,
                     CharacterId who) {
    const PlanResult result = planFor(type, target, objectiveId, who);
    REQUIRE(result.status == PlanStatus::kSuccess);
    REQUIRE(result.plan->objective == objectiveId); // the pass-through
    REQUIRE(plans().engage(world(), who, *result.plan) ==
            PlanEngageResult::kEngaged);
    return *result.plan;
  }

  void openAB() {
    REQUIRE(world().environment().openDoor(a, 1, 0.5f) == Status::kOk);
  }
};

/// The scalar snapshot of a held objective — the "byte-intact" proxy the
/// interruption tests compare (the target variant carries no equality; the
/// fields below are every scalar the lifecycle and the manager touch).
struct ObjectiveSnapshot {
  ObjectiveId id{};
  AgentId owner{}; // SIM-042: the owner domain widened to AgentId.
  ObjectiveStatus status = ObjectiveStatus::kActive;
  float progress = 0.0f;
  ObjectiveSource source = ObjectiveSource::kPlayer;
  SimTimePoint startedAt{};
  ObjectiveType type = ObjectiveType::kStay;
  ObjectivePersistence persistence = ObjectivePersistence::kPersistent;
  ObjectiveSlot slot = ObjectiveSlot::kPrimary;
  float priority = 0.0f;
};

/// Field-wise equality — the "byte-intact" comparison the interruption
/// tests use. Every scalar the lifecycle and the manager touch; the target
/// variant carries no equality and is not something any manager operation
/// writes, so its absence from the comparison is the point, not a gap.
inline bool operator==(const ObjectiveSnapshot &a,
                       const ObjectiveSnapshot &b) {
  return a.id == b.id && a.owner == b.owner && a.status == b.status &&
         a.progress == b.progress && a.source == b.source &&
         a.startedAt == b.startedAt && a.type == b.type &&
         a.persistence == b.persistence && a.slot == b.slot &&
         a.priority == b.priority;
}

ObjectiveSnapshot snapshotOf(const PlanWorld &fx, ObjectiveId id) {
  const ObjectiveEntry *entry = fx.objectives().find(fx.world(), id);
  REQUIRE(entry != nullptr);
  ObjectiveSnapshot out;
  out.id = entry->instance.id;
  out.owner = entry->instance.owner;
  out.status = entry->instance.status;
  out.progress = entry->instance.progress;
  out.source = entry->instance.source;
  out.startedAt = entry->instance.startedAt;
  out.type = entry->instance.definition.type;
  out.persistence = entry->instance.definition.persistence;
  out.slot = entry->slot;
  out.priority = entry->priority;
  return out;
}

/// A deterministic rendering of the plan/objective event stream — the
/// twin-world determinism test compares these (payload fields that are
/// ids or enums; the full catalog's non-plan events are trivially
/// identical between identically built worlds and pinned by the count).
std::string renderPlanEvents(const EventRecorder &recorder) {
  std::string out;
  const auto num = [](auto id) { return std::to_string(id.raw()); };
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    const AnyEvent &event = entry.event;
    if (const auto *p = std::get_if<PlanEngaged>(&event)) {
      out += "Engaged(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanInterrupted>(&event)) {
      out += "Interrupted(" + num(p->objective) + "," + num(p->agent) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<PlanResumed>(&event)) {
      out += "Resumed(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanCompleted>(&event)) {
      out += "Completed(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanFailed>(&event)) {
      out += "Failed(" + num(p->objective) + "," + num(p->agent) + "," +
             std::to_string(static_cast<int>(p->reason)) + "," +
             std::to_string(static_cast<int>(p->noPlan)) + "," +
             std::to_string(static_cast<int>(p->invalidContext)) + ")";
    } else if (const auto *p = std::get_if<PlanReplanned>(&event)) {
      out += "Replanned(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<ObjectiveStarted>(&event)) {
      out += "ObjStarted(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<ObjectiveSuspended>(&event)) {
      out += "ObjSuspended(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<ObjectiveResumed>(&event)) {
      out += "ObjResumed(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<ObjectiveCompleted>(&event)) {
      out += "ObjCompleted(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<ObjectiveAbandoned>(&event)) {
      out += "ObjAbandoned(" + num(p->objective) + "," + num(p->owner) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    }
  }
  return out;
}

/// A deterministic rendering of one managed plan's state — the
/// determinism test compares these field-for-field (ActionParameter is a
/// variant without equality; the step's ActionId, the plan's cost and the
/// assumption payloads pin the plan's identity).
std::string renderManagedPlan(const ManagedPlan &plan) {
  std::string out = "state=" + std::to_string(static_cast<int>(plan.state)) +
                    ";step=" + std::to_string(plan.currentStep) +
                    ";cost=" + std::to_string(plan.plan.totalCost) +
                    ";objective=" + std::to_string(plan.plan.objective.raw());
  for (const PlannedAction &step : plan.plan.steps) {
    out += ";step(" + std::to_string(step.action.raw()) + "," +
           std::to_string(step.cost) + ")";
  }
  for (const Assumption &assumption : plan.plan.assumptions) {
    out += ";assume(" + std::to_string(static_cast<int>(assumption.kind)) +
           "," + std::to_string(assumption.entity.raw()) + "," +
           std::to_string(assumption.room.raw()) + ")";
  }
  return out;
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Association (AC1): the engage contract and every rejection class
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: a plan is associated with an objective; every "
          "rejection class is distinct",
          "[plan-manager]") {
  PlanWorld fx;
  const ObjectiveId id =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);

  SECTION("engage binds the plan to the held objective") {
    const Plan plan = fx.engagePlanned(id, ObjectiveType::kMoveToLocation,
                                       RoomTarget{fx.b}, fx.agent);
    REQUIRE(plan.objective == id);
    const ManagedPlan *managed = fx.plans().find(fx.world(), id);
    REQUIRE(managed != nullptr);
    REQUIRE(managed->state == PlanState::kEngaged);
    REQUIRE(managed->currentStep == 0);
    REQUIRE(managed->plan.objective == id);
    // Re-engaging the same objective replaces it — recorded first.
    fx.settle();
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, plan) ==
            PlanEngageResult::kEngaged);
    fx.resolveAll(); // deliver before reading the log
    const auto replanned = fx.delivered().ofType<PlanReplanned>();
    const auto engaged = fx.delivered().ofType<PlanEngaged>();
    REQUIRE(replanned.size() == 1);
    REQUIRE(engaged.size() == 1);
    REQUIRE(replanned[0].objective == id);
    REQUIRE(replanned[0].agent == fx.agent);
  }

  SECTION("every rejection class is produced by its own construction") {
    // Setup: engage the plan under test, then clear the baseline so the
    // probes below are measured against an empty recorder.
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation,
                     RoomTarget{fx.b}, fx.agent);
    fx.settle();

    // kUnknownAgent — the agent does not resolve.
    Plan probe = fx.planFor(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                            id, fx.agent).plan.value();
    REQUIRE(fx.plans().engage(fx.world(), CharacterId{}, probe) ==
            PlanEngageResult::kUnknownAgent);

    // kInvalidPlan — the objective id is the invalid sentinel.
    probe.objective = ObjectiveId{};
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, probe) ==
            PlanEngageResult::kInvalidPlan);

    // kInvalidPlan — a step's ActionId does not resolve (identity check;
    // the objective is held, so the holding check would pass).
    probe.objective = id;
    probe.steps.push_back(PlannedAction{ActionId{}, NoParameter{}, 1.0f});
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, probe) ==
            PlanEngageResult::kInvalidPlan);

    // kUnknownObjective — a valid-but-unheld objective id.
    probe.steps.clear();
    probe.objective = ObjectiveId{424242};
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, probe) ==
            PlanEngageResult::kUnknownObjective);

    // kObjectiveOwnerMismatch — held, but by another agent.
    probe.objective = id;
    REQUIRE(fx.plans().engage(fx.world(), fx.other, probe) ==
            PlanEngageResult::kObjectiveOwnerMismatch);

    // The rejections published nothing (checked here, before the suspend
    // below — suspending legitimately publishes its own event).
    REQUIRE(fx.delivered().entries().size() == 0);

    // kObjectiveNotActive — the objective is suspended.
    REQUIRE(fx.objectives().suspendObjective(fx.world(), id) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, probe) ==
            PlanEngageResult::kObjectiveNotActive);

    // The plan is untouched by every rejection: still held, still engaged.
    const ManagedPlan *managed = fx.plans().find(fx.world(), id);
    REQUIRE(managed != nullptr);
    REQUIRE(managed->state == PlanState::kEngaged);
  }

  SECTION("a completed plan absorbs: engage over it is out of contract") {
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kCompleted);
    const Plan plan =
        fx.planFor(ObjectiveType::kMoveToLocation, RoomTarget{fx.b}, id,
                   fx.agent).plan.value();
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, plan) ==
            PlanEngageResult::kWrongState);
  }
}

// ---------------------------------------------------------------------------
// 2. Interruption preserves the objective (AC2); resumption restores the
//    index
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: interruption does not discard the objective; "
          "resumption restores the preserved index",
          "[plan-manager]") {
  PlanWorld fx;
  const ObjectiveId id =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  // The closed door makes it a two-step plan: [open door, move].
  fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                   fx.agent);
  REQUIRE(fx.plans().find(fx.world(), id)->plan.steps.size() == 2);

  const ObjectiveSnapshot before = snapshotOf(fx, id);

  SECTION("interrupt sets the plan aside; the objective is untouched") {
    REQUIRE(fx.plans().advanceStep(fx.world(), id) ==
            PlanAdvanceResult::kAdvanced);
    REQUIRE(fx.plans().interruptPlan(fx.world(), id,
                                     PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kInterrupted);

    // AC2, pinned: the objective is byte-intact and still held.
    REQUIRE(snapshotOf(fx, id) == before);
    REQUIRE(fx.objectives().find(fx.world(), id) != nullptr);
    REQUIRE(fx.objectives().find(fx.world(), id)->instance.status ==
            ObjectiveStatus::kActive);

    // The event carries the reason.
    fx.resolveAll(); // deliver before reading the log
    const auto interrupted = fx.delivered().ofType<PlanInterrupted>();
    REQUIRE(interrupted.size() == 1);
    REQUIRE(interrupted[0].reason == PlanInterruptReason::kExplicit);
    REQUIRE(interrupted[0].objective == id);
    REQUIRE(interrupted[0].agent == fx.agent);

    // Resumption restores the preserved index — mechanically.
    REQUIRE(fx.plans().resumePlan(fx.world(), id) ==
            PlanResumeResult::kResumed);
    const ManagedPlan *managed = fx.plans().find(fx.world(), id);
    REQUIRE(managed->state == PlanState::kEngaged);
    REQUIRE(managed->currentStep == 1); // preserved, not reset
    fx.resolveAll(); // deliver the resume before reading the log
    const auto resumed = fx.delivered().ofType<PlanResumed>();
    REQUIRE(resumed.size() == 1);

    // Guards: resume from engaged, interrupt from interrupted.
    REQUIRE(fx.plans().resumePlan(fx.world(), id) ==
            PlanResumeResult::kWrongState);
    REQUIRE(fx.plans().interruptPlan(fx.world(), id,
                                     PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kInterrupted);
    REQUIRE(fx.plans().interruptPlan(fx.world(), id,
                                     PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kWrongState);
  }

  SECTION("the objective lifecycle composes with the plan lifecycle, "
          "never drives it") {
    // Suspending the objective does not auto-interrupt the plan (the
    // caller composes — nothing auto-transitions).
    REQUIRE(fx.objectives().suspendObjective(fx.world(), id) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kEngaged);
    // The composed pair: interrupt the plan, resume the objective.
    REQUIRE(fx.plans().interruptPlan(fx.world(), id,
                                     PlanInterruptReason::kObjectiveSuspended) ==
            PlanInterruptResult::kInterrupted);
    REQUIRE(fx.objectives().resumeObjective(fx.world(), id) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(fx.plans().resumePlan(fx.world(), id) ==
            PlanResumeResult::kResumed);
    // The cycle ends with the objective exactly as it started.
    const ObjectiveSnapshot after = snapshotOf(fx, id);
    REQUIRE(after.status == before.status);
    REQUIRE(after.progress == before.progress);
    REQUIRE(after.priority == before.priority);
    REQUIRE(after.slot == before.slot);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kEngaged);
  }
}

// ---------------------------------------------------------------------------
// 3. Validity — the world lens: identification without termination
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: validity — the world lens identifies objective "
          "invalidity and ends nothing",
          "[plan-manager]") {
  PlanWorld fx;
  seedBelief(fx.world(), fx.agent, fx.target, fx.b, {15.0f, 5.0f});
  const ObjectiveId id = fx.insert(ObjectiveType::kFollow,
                                   EntityTarget{fx.target},
                                   ObjectivePersistence::kPersistent,
                                   fx.agent);
  fx.engagePlanned(id, ObjectiveType::kFollow, EntityTarget{fx.target},
                   fx.agent);
  REQUIRE(fx.plans().find(fx.world(), id)->plan.assumptions.size() == 1);

  REQUIRE(checkPlanValidity(fx.world(), fx.agent,
                            *fx.plans().find(fx.world(), id))
              .validity == PlanValidity::kValid);

  // The target is destroyed: the objective is now invalid — a query
  // verdict, not an ending.
  REQUIRE(fx.world().entities().destroy(fx.target) == Status::kOk);
  const PlanValidityCheck check =
      checkPlanValidity(fx.world(), fx.agent, *fx.plans().find(fx.world(), id));
  REQUIRE(check.validity == PlanValidity::kObjectiveInvalid);
  REQUIRE(check.objective == ObjectiveValidity::kEntityDestroyed);

  // The plan is untouched and the objective still held: identification
  // is separate from ending (SIM-018's posture, inherited).
  REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kEngaged);
  REQUIRE(fx.objectives().find(fx.world(), id) != nullptr);
  REQUIRE(fx.objectives().find(fx.world(), id)->instance.status ==
          ObjectiveStatus::kActive);

  // Replan refuses: don't plan for a dead objective, and consume no
  // search (the plan state is untouched).
  REQUIRE(fx.plans().replan(fx.world(), id) ==
          PlanReplanResult::kObjectiveInvalid);
  REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kEngaged);

  // The composed end path (the caller's, not the manager's): identify,
  // then abandon with the reason — the objective layer's own terminal.
  REQUIRE(fx.objectives().abandonObjective(
              fx.world(), id, ObjectiveAbandonReason::kTargetInvalid) ==
          ObjectiveHoldResult::kApplied);
  const auto abandoned = fx.delivered().ofType<ObjectiveAbandoned>();
  REQUIRE(abandoned.size() == 1);
  REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kTargetInvalid);
}

// ---------------------------------------------------------------------------
// 4. Validity — the knowledge lens: staleness is a replan signal, never a
//    failure
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: validity — the knowledge lens turns belief change "
          "into a replan signal, never a failure",
          "[plan-manager]") {
  PlanWorld fx;
  seedBelief(fx.world(), fx.agent, fx.target, fx.b, {15.0f, 5.0f});
  const ObjectiveId id = fx.insert(ObjectiveType::kFollow,
                                   EntityTarget{fx.target},
                                   ObjectivePersistence::kPersistent,
                                   fx.agent);
  fx.engagePlanned(id, ObjectiveType::kFollow, EntityTarget{fx.target},
                   fx.agent);
  const ManagedPlan *managed = fx.plans().find(fx.world(), id);
  REQUIRE(managed->plan.assumptions.size() == 1);
  REQUIRE(managed->plan.assumptions[0].kind == AssumptionKind::kEntity);
  REQUIRE(managed->plan.assumptions[0].entity == fx.target);
  REQUIRE(managed->plan.assumptions[0].room == fx.b);

  SECTION("the belief moving is staleness — and the plan survives it") {
    REQUIRE(checkPlanValidity(fx.world(), fx.agent, *managed).validity ==
            PlanValidity::kValid);

    // The target is observed in C: the belief moved since grounding
    // assumed B. "Target movement never invalidates — replanning, not
    // invalidation" (objectives.md), made operational.
    seedBelief(fx.world(), fx.agent, fx.target, fx.c, {25.0f, 5.0f});
    // The belief seed itself published an ObservationMade; drop it so the
    // "the query publishes nothing" claim below is measured cleanly.
    fx.settle();
    const PlanValidityCheck check =
        checkPlanValidity(fx.world(), fx.agent, *managed);
    REQUIRE(check.validity == PlanValidity::kStaleAssumption);
    REQUIRE(check.assumption == 0);

    // Staleness is a signal, not a verdict: the plan stays engaged, the
    // objective stays held, and the validity query published nothing.
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kEngaged);
    REQUIRE(fx.objectives().find(fx.world(), id) != nullptr);
    REQUIRE(fx.delivered().entries().size() == 0);

    // Replanning fixes it: the fresh plan rests on the NEW belief — the
    // replacement is recorded (PlanReplanned before PlanEngaged).
    fx.settle();
    REQUIRE(fx.plans().replan(fx.world(), id) ==
            PlanReplanResult::kReplanned);
    const ManagedPlan *fresh = fx.plans().find(fx.world(), id);
    REQUIRE(fresh != nullptr);
    REQUIRE(fresh->state == PlanState::kEngaged);
    REQUIRE(fresh->currentStep == 0);
    REQUIRE(fresh->plan.assumptions.size() == 1);
    REQUIRE(fresh->plan.assumptions[0].room == fx.c); // the new belief
    REQUIRE(roomOf(fresh->plan.steps.back().parameter) == fx.c);
    const auto replanned = fx.delivered().ofType<PlanReplanned>();
    const auto engaged = fx.delivered().ofType<PlanEngaged>();
    REQUIRE(replanned.size() == 1);
    REQUIRE(engaged.size() == 1);
    REQUIRE(fresh->plan.assumptions[0].room == fx.c);
    // And the fresh plan is valid again.
    REQUIRE(checkPlanValidity(fx.world(), fx.agent, *fresh).validity ==
            PlanValidity::kValid);
  }

  SECTION("a forgotten entity is staleness too") {
    // Past the staleness window: the prune removes the fully-stale
    // belief (the shipped knowledge path — updateKnowledge is the
    // per-step system).
    REQUIRE(fx.world().advance(SimDuration{31}) == Status::kOk);
    updateKnowledge(fx.world());
    REQUIRE(findKnownEntity(fx.world(), fx.agent, fx.target) == nullptr);

    const PlanValidityCheck check =
        checkPlanValidity(fx.world(), fx.agent, *managed);
    REQUIRE(check.validity == PlanValidity::kStaleAssumption);
    REQUIRE(check.assumption == 0);
    // Still a signal, never a failure.
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kEngaged);
  }

  SECTION("an unheld objective's plan fails closed to invalid") {
    // Not held (the objective never existed under this id — a hand-built
    // probe): the query cannot render an objective verdict, so it fails
    // closed rather than claiming validity.
    ManagedPlan orphan;
    orphan.plan.objective = ObjectiveId{424242};
    orphan.plan.assumptions.push_back(
        Assumption{AssumptionKind::kEntity, fx.target, fx.b});
    const PlanValidityCheck check =
        checkPlanValidity(fx.world(), fx.agent, orphan);
    REQUIRE(check.validity == PlanValidity::kObjectiveInvalid);
  }
}

// ---------------------------------------------------------------------------
// 5. Advance, completion, and the empty plan (D10)
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: advance walks the index; the last step completes; "
          "an empty plan completes at engage",
          "[plan-manager]") {
  PlanWorld fx;
  const ObjectiveId id =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                   fx.agent);

  SECTION("the last step's consumption completes the plan") {
    REQUIRE(fx.plans().advanceStep(fx.world(), id) ==
            PlanAdvanceResult::kAdvanced);
    REQUIRE(fx.plans().find(fx.world(), id)->currentStep == 1);
    REQUIRE(fx.plans().advanceStep(fx.world(), id) ==
            PlanAdvanceResult::kCompleted);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kCompleted);
    REQUIRE(fx.plans().find(fx.world(), id)->currentStep == 2);
    const auto completed = fx.delivered().ofType<PlanCompleted>();
    REQUIRE(completed.size() == 1);
    REQUIRE(completed[0].objective == id);
    // A completed plan absorbs everything.
    REQUIRE(fx.plans().advanceStep(fx.world(), id) ==
            PlanAdvanceResult::kWrongState);
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kWrongState);
    REQUIRE(fx.plans().interruptPlan(fx.world(), id,
                                     PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kWrongState);
    REQUIRE(fx.plans().resumePlan(fx.world(), id) ==
            PlanResumeResult::kWrongState);
    REQUIRE(fx.plans().failPlan(fx.world(), id,
                                PlanFailure{}) ==
            PlanFailResult::kWrongState);
  }

  SECTION("the explicit completion report") {
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kCompleted);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kCompleted);
    // The objective is NOT auto-completed: reporting it is the caller's
    // composed action (SIM-018's rule honoured).
    REQUIRE(fx.objectives().find(fx.world(), id)->instance.status ==
            ObjectiveStatus::kActive);
  }

  SECTION("the empty plan (kStay) completes at engage") {
    const ObjectiveId stay =
        fx.insert(ObjectiveType::kStay, StayTarget{},
                  ObjectivePersistence::kPersistent, fx.agent);
    // The goal is already satisfied: the planner returns success with
    // zero steps (SIM-025 D5).
    const PlanResult result =
        fx.planFor(ObjectiveType::kStay, StayTarget{}, stay, fx.agent);
    REQUIRE(result.status == PlanStatus::kSuccess);
    REQUIRE(result.plan->steps.empty());
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, *result.plan) ==
            PlanEngageResult::kEngaged);
    const ManagedPlan *managed = fx.plans().find(fx.world(), stay);
    REQUIRE(managed->state == PlanState::kCompleted); // D10
    REQUIRE(managed->currentStep == 0);
    // PlanEngaged then PlanCompleted — engagement first, completion after.
    const auto entries = fx.delivered().entries();
    bool seenEngaged = false;
    bool seenCompleted = false;
    for (const EventRecorder::Entry &entry : entries) {
      if (std::get_if<PlanEngaged>(&entry.event) != nullptr) {
        seenEngaged = true;
      } else if (std::get_if<PlanCompleted>(&entry.event) != nullptr) {
        REQUIRE(seenEngaged);
        seenCompleted = true;
      }
    }
    REQUIRE(seenEngaged);
    REQUIRE(seenCompleted);
  }

  SECTION("a held objective with no plan has nothing to advance") {
    const ObjectiveId idle =
        fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                  ObjectivePersistence::kPersistent, fx.agent);
    REQUIRE(fx.plans().find(fx.world(), idle) == nullptr);
    REQUIRE(fx.plans().advanceStep(fx.world(), idle) ==
            PlanAdvanceResult::kWrongState);
    REQUIRE(fx.plans().completePlan(fx.world(), idle) ==
            PlanCompleteResult::kWrongState);
    REQUIRE(fx.plans().failPlan(fx.world(), idle, PlanFailure{}) ==
            PlanFailResult::kWrongState);
  }
}

// ---------------------------------------------------------------------------
// 6. Replanning: the how is the manager's, the when is the caller's
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: replanning replaces plans, refuses dead objectives "
          "and absorbs completed ones",
          "[plan-manager]") {
  PlanWorld fx;

  SECTION("replan with no plan engages fresh; an unreachable goal reports "
          "the planner's verdict without storing anything") {
    const ObjectiveId idle =
        fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.isolated},
                  ObjectivePersistence::kPersistent, fx.agent);
    // The isolated room has no doors: unreachable under every view.
    const PlanResult result =
        fx.planFor(ObjectiveType::kMoveToLocation, RoomTarget{fx.isolated},
                   idle, fx.agent);
    REQUIRE(result.status == PlanStatus::kNoPlan);
    REQUIRE(result.diagnostics.noPlan == NoPlanReason::kNoRoute);

    fx.settle();
    REQUIRE(fx.plans().replan(fx.world(), idle) ==
            PlanReplanResult::kPlannerNoPlan);
    // No plan existed to fail: nothing stored, nothing published — the
    // planner's verdict is the finding, and the result value reports it.
    REQUIRE(fx.plans().find(fx.world(), idle) == nullptr);
    REQUIRE(fx.delivered().entries().size() == 0);

    // A reachable goal with no current plan engages fresh.
    const ObjectiveId fresh =
        fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                  ObjectivePersistence::kPersistent, fx.agent);
    REQUIRE(fx.plans().replan(fx.world(), fresh) ==
            PlanReplanResult::kReplanned);
    REQUIRE(fx.plans().find(fx.world(), fresh) != nullptr);
    REQUIRE(fx.plans().find(fx.world(), fresh)->state == PlanState::kEngaged);
    const auto engaged = fx.delivered().ofType<PlanEngaged>();
    REQUIRE(engaged.size() == 1);
    REQUIRE(engaged[0].objective == fresh);
  }

  SECTION("replan refuses what it must not plan for") {
    // Not held.
    REQUIRE(fx.plans().replan(fx.world(), ObjectiveId{424242}) ==
            PlanReplanResult::kUnknownObjective);

    // Suspended: a suspended objective is not pursued (engage's rule).
    const ObjectiveId suspended =
        fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                  ObjectivePersistence::kPersistent, fx.agent);
    REQUIRE(fx.objectives().suspendObjective(fx.world(), suspended) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(fx.plans().replan(fx.world(), suspended) ==
            PlanReplanResult::kObjectiveNotActive);

    // Completed: the absorb rule (D3) — no planner call.
    const ObjectiveId done =
        fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                  ObjectivePersistence::kPersistent, fx.agent);
    fx.engagePlanned(done, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    REQUIRE(fx.plans().completePlan(fx.world(), done) ==
            PlanCompleteResult::kCompleted);
    REQUIRE(fx.plans().replan(fx.world(), done) ==
            PlanReplanResult::kWrongState);
  }

  SECTION("a failed plan is reconsidered: replan replaces it") {
    const ObjectiveId id =
        fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                  ObjectivePersistence::kPersistent, fx.agent);
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    REQUIRE(fx.plans().failPlan(
                fx.world(), id,
                PlanFailure{PlanFailureReason::kExecutionFailed,
                            NoPlanReason{}, InvalidContextReason{}}) ==
            PlanFailResult::kFailed);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kFailed);
    fx.settle();
    // "Invalid plans are reconsidered" (AC3): the fresh plan replaces the
    // failed one, recorded as a replacement.
    REQUIRE(fx.plans().replan(fx.world(), id) ==
            PlanReplanResult::kReplanned);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kEngaged);
    const auto replanned = fx.delivered().ofType<PlanReplanned>();
    REQUIRE(replanned.size() == 1);
  }
}

// ---------------------------------------------------------------------------
// 7. A failed plan vs an abandoned objective (D9): the persistence
//    differential
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: a failed plan ends a transient objective and is "
          "survived by a persistent one",
          "[plan-manager]") {
  PlanWorld fx;

  SECTION("kPersistent: the plan fails, the objective survives") {
    const ObjectiveId id =
        fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                  ObjectivePersistence::kPersistent, fx.agent);
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    fx.settle();

    REQUIRE(fx.plans().failPlan(
                fx.world(), id,
                PlanFailure{PlanFailureReason::kExecutionFailed,
                            NoPlanReason{}, InvalidContextReason{}}) ==
            PlanFailResult::kFailed);

    // The plan fact is recorded...
    const auto failed = fx.delivered().ofType<PlanFailed>();
    REQUIRE(failed.size() == 1);
    REQUIRE(failed[0].objective == id);
    REQUIRE(failed[0].agent == fx.agent);
    REQUIRE(failed[0].reason == PlanFailureReason::kExecutionFailed);
    // ...and NOTHING objective-layer happened: a failed plan has not
    // abandoned anything.
    REQUIRE(fx.delivered().ofType<ObjectiveAbandoned>().empty());
    REQUIRE(fx.objectives().find(fx.world(), id) != nullptr);
    REQUIRE(fx.objectives().find(fx.world(), id)->instance.status ==
            ObjectiveStatus::kActive);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kFailed);

    // The failed plan sits, reconsiderable — and replanning works.
    REQUIRE(fx.plans().replan(fx.world(), id) ==
            PlanReplanResult::kReplanned);
  }

  SECTION("kTransient: the plan failure ends the objective — after the "
          "plan fact (cause before effect)") {
    const ObjectiveId id =
        fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                  ObjectivePersistence::kTransient, fx.agent);
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    fx.settle();

    REQUIRE(fx.plans().failPlan(
                fx.world(), id,
                PlanFailure{PlanFailureReason::kExecutionFailed,
                            NoPlanReason{}, InvalidContextReason{}}) ==
            PlanFailResult::kFailed);

    // The fixed event order: PlanFailed first (the plan fact),
    // ObjectiveAbandoned after (the objective fact).
    const auto &entries = fx.delivered().entries();
    int planFailedAt = -1;
    int abandonedAt = -1;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (std::get_if<PlanFailed>(&entries.at(i).event) != nullptr &&
          planFailedAt < 0) {
        planFailedAt = static_cast<int>(i);
      }
      if (const auto *p = std::get_if<ObjectiveAbandoned>(&entries.at(i).event);
          p != nullptr && p->reason == ObjectiveAbandonReason::kPlanFailed) {
        abandonedAt = static_cast<int>(i);
      }
    }
    REQUIRE(planFailedAt >= 0);
    REQUIRE(abandonedAt > planFailedAt);

    // The holding is erased (the manager wrapper's rule) and the plan
    // entry goes with it.
    REQUIRE(fx.objectives().find(fx.world(), id) == nullptr);
    REQUIRE(fx.plans().find(fx.world(), id) == nullptr);
  }

  SECTION("the planner's sub-reasons ride the failure event") {
    const ObjectiveId id =
        fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                  ObjectivePersistence::kPersistent, fx.agent);
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    fx.settle();
    REQUIRE(fx.plans().failPlan(
                fx.world(), id,
                PlanFailure{PlanFailureReason::kPlannerNoPlan,
                            NoPlanReason::kNoRoute,
                            InvalidContextReason{}}) ==
            PlanFailResult::kFailed);
    const auto failed = fx.delivered().ofType<PlanFailed>();
    REQUIRE(failed.size() == 1);
    REQUIRE(failed[0].reason == PlanFailureReason::kPlannerNoPlan);
    REQUIRE(failed[0].noPlan == NoPlanReason::kNoRoute); // structured key
  }

  SECTION("guards: only engaged and interrupted plans fail") {
    const ObjectiveId id =
        fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                  ObjectivePersistence::kPersistent, fx.agent);
    // Not held.
    REQUIRE(fx.plans().failPlan(fx.world(), ObjectiveId{424242},
                                PlanFailure{}) ==
            PlanFailResult::kUnknownObjective);
    // No plan.
    REQUIRE(fx.plans().failPlan(fx.world(), id, PlanFailure{}) ==
            PlanFailResult::kWrongState);
    // Completed absorbs; failed is already failed.
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kCompleted);
    REQUIRE(fx.plans().failPlan(fx.world(), id, PlanFailure{}) ==
            PlanFailResult::kWrongState);
  }
}

// ---------------------------------------------------------------------------
// 8. Reasoned removal (AC4): every discard is a decision, and decisions
//    are recorded; nothing auto-discards
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: every removal is reasoned and recorded; nothing "
          "auto-discards",
          "[plan-manager]") {
  PlanWorld fx;
  seedBelief(fx.world(), fx.agent, fx.target, fx.b, {15.0f, 5.0f});
  const ObjectiveId id =
      fx.insert(ObjectiveType::kFollow, EntityTarget{fx.target},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.engagePlanned(id, ObjectiveType::kFollow, EntityTarget{fx.target},
                   fx.agent);

  SECTION("interruption carries its reason; replacement is recorded") {
    fx.settle();
    REQUIRE(fx.plans().interruptPlan(
                fx.world(), id, PlanInterruptReason::kSelectionSwitch) ==
            PlanInterruptResult::kInterrupted);
    const auto interrupted = fx.delivered().ofType<PlanInterrupted>();
    REQUIRE(interrupted.size() == 1);
    REQUIRE(interrupted[0].reason == PlanInterruptReason::kSelectionSwitch);

    // A bare engage over the interrupted plan replaces it — recorded.
    fx.settle();
    const Plan plan =
        fx.planFor(ObjectiveType::kFollow, EntityTarget{fx.target}, id,
                   fx.agent).plan.value();
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, plan) ==
            PlanEngageResult::kEngaged);
    const auto replanned = fx.delivered().ofType<PlanReplanned>();
    REQUIRE(replanned.size() == 1); // the discard is a decision, recorded
  }

  SECTION("discardPlan erases silently — the objective's event is the "
          "record") {
    fx.settle();
    fx.plans().discardPlan(id);
    REQUIRE(fx.plans().find(fx.world(), id) == nullptr);
    REQUIRE(fx.delivered().entries().empty()); // no event: the contract
  }

  SECTION("nothing auto-discards: staleness and suspension leave the plan "
          "in place") {
    // Stale belief: the plan survives (the signal is the caller's to act
    // on — D8: no invalidity-triggered cleanup).
    seedBelief(fx.world(), fx.agent, fx.target, fx.c, {25.0f, 5.0f});
    REQUIRE(checkPlanValidity(fx.world(), fx.agent,
                              *fx.plans().find(fx.world(), id))
                .validity == PlanValidity::kStaleAssumption);
    REQUIRE(fx.plans().find(fx.world(), id) != nullptr);

    // Suspended objective: the plan survives (composition, not
    // auto-transition).
    REQUIRE(fx.objectives().suspendObjective(fx.world(), id) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(fx.plans().find(fx.world(), id) != nullptr);
    REQUIRE(fx.objectives().resumeObjective(fx.world(), id) ==
            ObjectiveHoldResult::kApplied);

    // (Objective completion is the objective layer's terminal — it erases
    // the holding and orphans the plan; the plan manager takes no action.
    // That orphan path is exercised in the orphan/absorb suite below.)
  }
}

// ---------------------------------------------------------------------------
// 9. Storage: independence, pointer stability, dead-owner invisibility
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: storage is per-objective, pointer-stable, and "
          "dead owners are invisible",
          "[plan-manager]") {
  PlanWorld fx;
  const ObjectiveId mine =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  const ObjectiveId theirs =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.c},
                ObjectivePersistence::kPersistent, fx.other);
  fx.engagePlanned(mine, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                   fx.agent);
  fx.engagePlanned(theirs, ObjectiveType::kMoveToLocation, RoomTarget{fx.c},
                   fx.other);

  SECTION("two agents' plans coexist and are independent") {
    REQUIRE(fx.plans().find(fx.world(), mine) != nullptr);
    REQUIRE(fx.plans().find(fx.world(), theirs) != nullptr);
    REQUIRE(fx.plans().find(fx.world(), mine)->plan.objective == mine);
    REQUIRE(fx.plans().find(fx.world(), theirs)->plan.objective == theirs);
    // Operations on one do not touch the other.
    REQUIRE(fx.plans().interruptPlan(fx.world(), mine,
                                     PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kInterrupted);
    REQUIRE(fx.plans().find(fx.world(), theirs)->state ==
            PlanState::kEngaged);
  }

  SECTION("find hands out storage with the pointer-stability contract") {
    ManagedPlan *managed = fx.plans().find(fx.world(), mine);
    REQUIRE(managed != nullptr);
    // Unrelated storage activity does not invalidate it (std::map's
    // reference stability — the contract the ObjectiveManager::find
    // posture mirrors).
    fx.plans().interruptPlan(fx.world(), theirs,
                             PlanInterruptReason::kExplicit);
    REQUIRE(managed->state == PlanState::kEngaged);
    REQUIRE(managed->plan.objective == mine);
    // Discarding the plan ends the pointer's life (the contract's edge).
    fx.plans().discardPlan(mine);
    REQUIRE(fx.plans().find(fx.world(), mine) == nullptr);
  }

  SECTION("a dead owner's plans are invisible — and discardPlan is their "
          "exit") {
    REQUIRE(fx.plans().find(fx.world(), mine) != nullptr);
    REQUIRE(fx.world().entities().destroy(fx.agent) == Status::kOk);
    // The holding lookup filters dead owners, transitively: the plan
    // reads as absent everywhere, and operations are fail-closed.
    REQUIRE(fx.plans().find(fx.world(), mine) == nullptr);
    REQUIRE(fx.plans().advanceStep(fx.world(), mine) ==
            PlanAdvanceResult::kUnknownObjective);
    REQUIRE(fx.plans().interruptPlan(fx.world(), mine,
                                     PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kUnknownObjective);
    REQUIRE(fx.plans().replan(fx.world(), mine) ==
            PlanReplanResult::kUnknownObjective);
    // The other agent's plans are untouched.
    REQUIRE(fx.plans().find(fx.world(), theirs) != nullptr);
    // discardPlan needs no world: it is the orphan's exit.
    fx.plans().discardPlan(mine);
  }
}

// ---------------------------------------------------------------------------
// 10. Determinism: twin worlds produce identical state and events
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: results are deterministic for the same operations",
          "[plan-manager]") {
  // The same operation sequence, run twice on identically built worlds.
  const auto runSequence = [](PlanWorld &fx) {
    const ObjectiveId id =
        fx.insert(ObjectiveType::kFollow, EntityTarget{fx.target},
                  ObjectivePersistence::kPersistent, fx.agent);
    seedBelief(fx.world(), fx.agent, fx.target, fx.b, {15.0f, 5.0f});
    fx.engagePlanned(id, ObjectiveType::kFollow, EntityTarget{fx.target},
                     fx.agent);
    fx.plans().advanceStep(fx.world(), id);
    fx.plans().interruptPlan(fx.world(), id,
                             PlanInterruptReason::kSelectionSwitch);
    fx.plans().resumePlan(fx.world(), id);
    // Belief moves: replan under the new belief.
    seedBelief(fx.world(), fx.agent, fx.target, fx.c, {25.0f, 5.0f});
    fx.plans().replan(fx.world(), id);
    // Fail, then reconsider, then complete.
    fx.plans().failPlan(fx.world(), id,
                        PlanFailure{PlanFailureReason::kExecutionFailed,
                                    NoPlanReason{}, InvalidContextReason{}});
    fx.plans().replan(fx.world(), id);
    fx.plans().completePlan(fx.world(), id);
  };

  PlanWorld first;
  PlanWorld second;
  runSequence(first);
  runSequence(second);

  // The recorded plan/objective event streams are identical...
  REQUIRE(renderPlanEvents(first.delivered()) ==
          renderPlanEvents(second.delivered()));
  // ...and so are the total delivery counts (the non-plan events are
  // trivially identical between identically built worlds; the count pins
  // them anyway).
  REQUIRE(first.delivered().entries().size() ==
          second.delivered().entries().size());

  // The manager state is field-for-field identical.
  const ObjectiveId id = ObjectiveId{1}; // the first issuance, both worlds
  const ManagedPlan *a = first.plans().find(first.world(), id);
  const ManagedPlan *b = second.plans().find(second.world(), id);
  REQUIRE(a != nullptr);
  REQUIRE(b != nullptr);
  REQUIRE(renderManagedPlan(*a) == renderManagedPlan(*b));
}

// ---------------------------------------------------------------------------
// 11. Orphans and absorbs: the guards SIM-068's invariants rest on
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: orphaned plans are inert; completed plans absorb",
          "[plan-manager]") {
  PlanWorld fx;
  const ObjectiveId id =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                   fx.agent);

  SECTION("an objective ended without discarding its plan leaves an inert "
          "orphan") {
    // The caller ends the objective (its own terminal event is the
    // record) and does NOT compose the discard: the plan is now an
    // orphan — invisible to every operation, and discardPlan's to erase.
    REQUIRE(fx.objectives().abandonObjective(
                fx.world(), id, ObjectiveAbandonReason::kExplicit) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(fx.plans().find(fx.world(), id) == nullptr); // invisible
    REQUIRE(fx.plans().advanceStep(fx.world(), id) ==
            PlanAdvanceResult::kUnknownObjective);
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kUnknownObjective);
    REQUIRE(fx.plans().interruptPlan(fx.world(), id,
                                     PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kUnknownObjective);
    REQUIRE(fx.plans().resumePlan(fx.world(), id) ==
            PlanResumeResult::kUnknownObjective);
    REQUIRE(fx.plans().failPlan(fx.world(), id, PlanFailure{}) ==
            PlanFailResult::kUnknownObjective);
    REQUIRE(fx.plans().replan(fx.world(), id) ==
            PlanReplanResult::kUnknownObjective);
    // The exit: erase without ceremony.
    fx.plans().discardPlan(id);
  }

  SECTION("a completed plan absorbs every operation, silently") {
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kCompleted);
    fx.settle();
    // Every operation from a completed plan is a silent rejection: no
    // state change, no event (the terminal rule, SIM-018's).
    REQUIRE(fx.plans().advanceStep(fx.world(), id) ==
            PlanAdvanceResult::kWrongState);
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kWrongState);
    REQUIRE(fx.plans().interruptPlan(fx.world(), id,
                                     PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kWrongState);
    REQUIRE(fx.plans().resumePlan(fx.world(), id) ==
            PlanResumeResult::kWrongState);
    REQUIRE(fx.plans().failPlan(fx.world(), id, PlanFailure{}) ==
            PlanFailResult::kWrongState);
    REQUIRE(fx.plans().replan(fx.world(), id) ==
            PlanReplanResult::kWrongState);
    REQUIRE(fx.plans().engage(fx.world(), fx.agent,
                              fx.planFor(ObjectiveType::kMoveToLocation,
                                         RoomTarget{fx.b}, id, fx.agent)
                                      .plan.value()) ==
            PlanEngageResult::kWrongState);
    REQUIRE(fx.delivered().entries().empty());
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kCompleted);
  }
}

// ---------------------------------------------------------------------------
// 12. Review-round regression pins: invariants the first-round suite left
//     implicit, made explicit after the SIM-026 code review and the
//     adversarial bug hunt. Every pin here passes against the shipped
//     implementation — they close coverage gaps, they change no behaviour.
// ---------------------------------------------------------------------------

TEST_CASE("Plan manager: review-round regression pins", "[plan-manager]") {
  PlanWorld fx;

  SECTION("a second failure on a failed plan is a silent kWrongState") {
    const ObjectiveId id = fx.insert(ObjectiveType::kMoveToLocation,
                                     RoomTarget{fx.b},
                                     ObjectivePersistence::kPersistent,
                                     fx.agent);
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    fx.settle();
    REQUIRE(fx.plans().failPlan(
                fx.world(), id,
                PlanFailure{PlanFailureReason::kExecutionFailed,
                            NoPlanReason{}, InvalidContextReason{}}) ==
            PlanFailResult::kFailed);
    fx.settle(); // drop the first PlanFailed: a clean baseline
    REQUIRE(fx.plans().failPlan(
                fx.world(), id,
                PlanFailure{PlanFailureReason::kExecutionFailed,
                            NoPlanReason{}, InvalidContextReason{}}) ==
            PlanFailResult::kWrongState);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kFailed);
    REQUIRE(fx.delivered().entries().empty());
  }

  SECTION("an interrupted plan refuses advance and completion but fails; "
          "a failed plan moves for replan alone") {
    const ObjectiveId id = fx.insert(ObjectiveType::kMoveToLocation,
                                     RoomTarget{fx.b},
                                     ObjectivePersistence::kPersistent,
                                     fx.agent);
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    REQUIRE(fx.plans().interruptPlan(
                fx.world(), id, PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kInterrupted);
    fx.settle();
    // Advance and completion are defined from kEngaged only.
    REQUIRE(fx.plans().advanceStep(fx.world(), id) ==
            PlanAdvanceResult::kWrongState);
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kWrongState);
    // Failure is defined from kInterrupted too (the transition table).
    REQUIRE(fx.plans().failPlan(
                fx.world(), id,
                PlanFailure{PlanFailureReason::kExecutionFailed,
                            NoPlanReason{}, InvalidContextReason{}}) ==
            PlanFailResult::kFailed);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kFailed);
    fx.settle();
    // A failed plan is broken, not paused: only replan moves it (AC3).
    REQUIRE(fx.plans().advanceStep(fx.world(), id) ==
            PlanAdvanceResult::kWrongState);
    REQUIRE(fx.plans().resumePlan(fx.world(), id) ==
            PlanResumeResult::kWrongState);
    REQUIRE(fx.plans().interruptPlan(
                fx.world(), id, PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kWrongState);
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kWrongState);
    REQUIRE(fx.delivered().entries().empty()); // none of those published
    REQUIRE(fx.plans().replan(fx.world(), id) ==
            PlanReplanResult::kReplanned);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kEngaged);
  }

  SECTION("the transient differential fires through the replan-mapped "
          "no-plan path") {
    seedBelief(fx.world(), fx.agent, fx.target, fx.b, {15.0f, 5.0f});
    const ObjectiveId id = fx.insert(ObjectiveType::kFollow,
                                     EntityTarget{fx.target},
                                     ObjectivePersistence::kTransient,
                                     fx.agent);
    fx.engagePlanned(id, ObjectiveType::kFollow, EntityTarget{fx.target},
                     fx.agent);
    // Forget the target: the prune removes the belief, so the follow goal
    // can no longer be grounded and the planner reports no plan.
    REQUIRE(fx.world().advance(SimDuration{31}) == Status::kOk);
    updateKnowledge(fx.world());
    REQUIRE(findKnownEntity(fx.world(), fx.agent, fx.target) == nullptr);
    fx.settle();

    REQUIRE(fx.plans().replan(fx.world(), id) ==
            PlanReplanResult::kPlannerNoPlan);

    // The plan fact (carrying the planner's structured reason) strictly
    // precedes the objective fact; the differential erased both.
    const auto &entries = fx.delivered().entries();
    int planFailedAt = -1;
    int abandonedAt = -1;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (const auto *p = std::get_if<PlanFailed>(&entries.at(i).event)) {
        if (planFailedAt < 0) {
          planFailedAt = static_cast<int>(i);
          REQUIRE(p->reason == PlanFailureReason::kPlannerNoPlan);
          REQUIRE(p->noPlan == NoPlanReason::kGoalUnsatisfiable);
        }
      }
      if (const auto *p =
              std::get_if<ObjectiveAbandoned>(&entries.at(i).event);
          p != nullptr && p->reason == ObjectiveAbandonReason::kPlanFailed) {
        abandonedAt = static_cast<int>(i);
      }
    }
    REQUIRE(planFailedAt >= 0);
    REQUIRE(abandonedAt > planFailedAt);
    REQUIRE(fx.objectives().find(fx.world(), id) == nullptr);
    REQUIRE(fx.plans().find(fx.world(), id) == nullptr);
  }

  SECTION("first-stale-wins across assumptions; the objective lens outranks") {
    seedBelief(fx.world(), fx.agent, fx.target, fx.b, {15.0f, 5.0f});
    seedBelief(fx.world(), fx.agent, fx.other, fx.b, {13.0f, 5.0f});
    const ObjectiveId id = fx.insert(ObjectiveType::kFollow,
                                     EntityTarget{fx.target},
                                     ObjectivePersistence::kPersistent,
                                     fx.agent);
    // A hand-built probe over the held objective: TWO entity assumptions.
    ManagedPlan probe;
    probe.plan.objective = id;
    probe.plan.assumptions.push_back(
        Assumption{AssumptionKind::kEntity, fx.target, fx.b});
    probe.plan.assumptions.push_back(
        Assumption{AssumptionKind::kEntity, fx.other, fx.b});
    REQUIRE(checkPlanValidity(fx.world(), fx.agent, probe).validity ==
            PlanValidity::kValid);

    // Both beliefs move: the FIRST stale assumption is the one reported.
    seedBelief(fx.world(), fx.agent, fx.target, fx.c, {25.0f, 5.0f});
    seedBelief(fx.world(), fx.agent, fx.other, fx.c, {23.0f, 5.0f});
    fx.settle();
    const PlanValidityCheck both =
        checkPlanValidity(fx.world(), fx.agent, probe);
    REQUIRE(both.validity == PlanValidity::kStaleAssumption);
    REQUIRE(both.assumption == 0); // first-stale-wins, not index 1

    // The objective lens is checked first: destroying the followed target
    // outranks the stale assumptions (and its payload names the cause).
    REQUIRE(fx.world().entities().destroy(fx.target) == Status::kOk);
    const PlanValidityCheck invalid =
        checkPlanValidity(fx.world(), fx.agent, probe);
    REQUIRE(invalid.validity == PlanValidity::kObjectiveInvalid);
    REQUIRE(invalid.objective == ObjectiveValidity::kEntityDestroyed);
  }

  SECTION("an empty plan engaged over a live plan completes the replacement") {
    const ObjectiveId id = fx.insert(ObjectiveType::kMoveToLocation,
                                     RoomTarget{fx.b},
                                     ObjectivePersistence::kPersistent,
                                     fx.agent);
    const Plan live = fx.planFor(ObjectiveType::kMoveToLocation,
                                 RoomTarget{fx.b}, id, fx.agent)
                          .plan.value();
    REQUIRE(live.steps.size() > 0);
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, live) ==
            PlanEngageResult::kEngaged);
    fx.settle();

    // The empty plan (kStay's shape) engaged over it: the replacement is
    // recorded, the engagement recorded, and the empty plan completes at
    // engage (D10) — three events, in the fixed order.
    Plan empty;
    empty.objective = id; // no steps: the goal is true at plan time
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, empty) ==
            PlanEngageResult::kEngaged);
    const auto &entries = fx.delivered().entries();
    REQUIRE(entries.size() == 3);
    REQUIRE(std::get_if<PlanReplanned>(&entries.at(0).event) != nullptr);
    REQUIRE(std::get_if<PlanEngaged>(&entries.at(1).event) != nullptr);
    REQUIRE(std::get_if<PlanCompleted>(&entries.at(2).event) != nullptr);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kCompleted);
  }

  SECTION("engage over a failed plan replaces it") {
    const ObjectiveId id = fx.insert(ObjectiveType::kMoveToLocation,
                                     RoomTarget{fx.b},
                                     ObjectivePersistence::kPersistent,
                                     fx.agent);
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    REQUIRE(fx.plans().failPlan(
                fx.world(), id,
                PlanFailure{PlanFailureReason::kExecutionFailed,
                            NoPlanReason{}, InvalidContextReason{}}) ==
            PlanFailResult::kFailed);
    fx.settle();
    const Plan fresh = fx.planFor(ObjectiveType::kMoveToLocation,
                                  RoomTarget{fx.b}, id, fx.agent)
                           .plan.value();
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, fresh) ==
            PlanEngageResult::kEngaged);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kEngaged);
    REQUIRE(fx.delivered().ofType<PlanReplanned>().size() == 1);
    REQUIRE(fx.delivered().ofType<PlanEngaged>().size() == 1);
  }

  SECTION("payloads carry their full fields; replan records before engage") {
    // PlanCompleted carries the objective AND the agent.
    const ObjectiveId id = fx.insert(ObjectiveType::kMoveToLocation,
                                     RoomTarget{fx.b},
                                     ObjectivePersistence::kPersistent,
                                     fx.agent);
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    fx.settle();
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kCompleted);
    const auto completed = fx.delivered().ofType<PlanCompleted>();
    REQUIRE(completed.size() == 1);
    REQUIRE(completed[0].objective == id);
    REQUIRE(completed[0].agent == fx.agent);
    fx.settle();

    // PlanResumed carries the objective AND the agent.
    const ObjectiveId resumed = fx.insert(ObjectiveType::kMoveToLocation,
                                          RoomTarget{fx.c},
                                          ObjectivePersistence::kPersistent,
                                          fx.agent);
    fx.engagePlanned(resumed, ObjectiveType::kMoveToLocation, RoomTarget{fx.c},
                     fx.agent);
    REQUIRE(fx.plans().interruptPlan(
                fx.world(), resumed, PlanInterruptReason::kExplicit) ==
            PlanInterruptResult::kInterrupted);
    REQUIRE(fx.plans().resumePlan(fx.world(), resumed) ==
            PlanResumeResult::kResumed);
    const auto resumedEvents = fx.delivered().ofType<PlanResumed>();
    REQUIRE(resumedEvents.size() == 1);
    REQUIRE(resumedEvents[0].objective == resumed);
    REQUIRE(resumedEvents[0].agent == fx.agent);
    fx.settle();

    // The replacement records BEFORE the fresh engagement — the order
    // SIM-028's handlers and the determinism renderings rely on.
    const ObjectiveId replaced = fx.insert(ObjectiveType::kMoveToLocation,
                                           RoomTarget{fx.c},
                                           ObjectivePersistence::kPersistent,
                                           fx.agent);
    fx.engagePlanned(replaced, ObjectiveType::kMoveToLocation,
                     RoomTarget{fx.c}, fx.agent); // fresh
    fx.settle();
    fx.engagePlanned(replaced, ObjectiveType::kMoveToLocation,
                     RoomTarget{fx.c}, fx.agent); // replacement
    const auto &entries = fx.delivered().entries();
    int replannedAt = -1;
    int engagedAt = -1;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (std::get_if<PlanReplanned>(&entries.at(i).event) != nullptr &&
          replannedAt < 0) {
        replannedAt = static_cast<int>(i);
      }
      if (std::get_if<PlanEngaged>(&entries.at(i).event) != nullptr &&
          engagedAt < 0) {
        engagedAt = static_cast<int>(i);
      }
    }
    REQUIRE(replannedAt >= 0);
    REQUIRE(engagedAt > replannedAt); // PlanReplanned BEFORE PlanEngaged
  }

  SECTION("a dead agent is kUnknownAgent, before the plan is looked at") {
    const ObjectiveId id = fx.insert(ObjectiveType::kMoveToLocation,
                                     RoomTarget{fx.b},
                                     ObjectivePersistence::kPersistent,
                                     fx.agent);
    // A plan that would fail the identity check (an unregistered action),
    // paired with a destroyed agent: the agent check is first, so the
    // verdict is kUnknownAgent, not kInvalidPlan.
    Plan invalid;
    invalid.objective = id;
    invalid.steps.push_back(
        PlannedAction{ActionId{999999}, NoParameter{}, 0.0f});
    REQUIRE(fx.world().entities().destroy(fx.agent) == Status::kOk);
    fx.settle(); // drop the insert's and the destroy's events: a clean baseline
    REQUIRE(fx.plans().engage(fx.world(), fx.agent, invalid) ==
            PlanEngageResult::kUnknownAgent);
    REQUIRE(fx.delivered().entries().empty()); // the rejection published nothing
  }

  SECTION("composition ops run against a suspended objective's plan") {
    const ObjectiveId id = fx.insert(ObjectiveType::kMoveToLocation,
                                     RoomTarget{fx.b},
                                     ObjectivePersistence::kPersistent,
                                     fx.agent);
    fx.engagePlanned(id, ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                     fx.agent);
    // Suspension does not auto-interrupt the plan (SIM-018's posture,
    // extended to plans): the plan rests engaged.
    REQUIRE(fx.objectives().suspendObjective(fx.world(), id) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(fx.plans().find(fx.world(), id)->state == PlanState::kEngaged);
    // The composition ops carry no status guard — only creation ops
    // require kActive. The caller composes; the manager does not
    // second-guess.
    REQUIRE(fx.plans().advanceStep(fx.world(), id) ==
            PlanAdvanceResult::kAdvanced);
    REQUIRE(fx.plans().completePlan(fx.world(), id) ==
            PlanCompleteResult::kCompleted);
  }

  SECTION("a kStay plan is valid — the empty plan has no assumptions") {
    const ObjectiveId stay =
        fx.insert(ObjectiveType::kStay, StayTarget{},
                  ObjectivePersistence::kPersistent, fx.agent);
    fx.engagePlanned(stay, ObjectiveType::kStay, StayTarget{}, fx.agent);
    // The empty plan completes at engage (D10); the validity query still
    // renders it valid — kStay's target has nothing to invalidate, and
    // there are no assumptions to stale.
    REQUIRE(fx.plans().find(fx.world(), stay)->plan.steps.empty());
    REQUIRE(checkPlanValidity(fx.world(), fx.agent,
                              *fx.plans().find(fx.world(), stay))
                .validity == PlanValidity::kValid);
  }
}