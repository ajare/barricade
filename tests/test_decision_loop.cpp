// ---------------------------------------------------------------------------
// SIM-028: the [decision-loop] suite.
//
// System-tier tests (proposal §6): real WorldStates with compiled
// blueprints, real holdings made through the manager, real plans through
// the planner, and the FULL canonical installation (installKnowledge +
// installActionExecutor + installDecisionLoop + installSimulationSystems —
// the installed order is the ticket's subject, so the tests run the shipped
// registration, not a hand-rolled sequence). The cases follow the proposal's
// verification plan: the end-to-end decision pipeline (a MoveToRoom order
// through a closed door to a destination room), recovery from a failed
// plan, replacement mid-pursuit, StayPut's set-aside, the issue-time
// reports, cross-agent isolation, the reconciliation matrix (empty-plan
// done-judgement, the suspended row), orphan reclamation, the stateless
// silent retry, and the determinism pin.
//
// Driving posture: the end-to-end cases run the canonical turn through
// harness.runSteps (the installed order does the work). The matrix/retry
// cases call runDecisionLoop directly with hand-built state, so a row's
// behaviour is isolated from the turn's other systems.
// ---------------------------------------------------------------------------

#include "barricade/world/decision_loop.hpp"

#include <catch.hpp>

#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "barricade/world/action_executor.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/world_state.hpp"
#include "support/event_recorder.hpp"
#include "support/sim_harness.hpp"

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

constexpr std::uint64_t kDecisionLoopSeed = 0x028DE51EDULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_action_execution.cpp shapes, programmatic)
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

/// The builtin ActionId of \c kind, resolved from the registry (never
/// hard-coded — the builtin install order is documented but the test reads
/// it, so a reorder cannot silently retarget a step).
ActionId actionIdOf(const WorldState &world, ActionKind kind) {
  for (const auto &[id, def] : world.actions().definitions()) {
    if (def.kind == kind) {
      return id;
    }
  }
  return ActionId{}; // Unreachable for the builtin six; loud if it ever is.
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

// ---------------------------------------------------------------------------
// Event-stream rendering (the determinism / ordering pins)
// ---------------------------------------------------------------------------

/// A deterministic rendering of the decision-, plan- and action-lifecycle
/// events in delivery order — the ordering and determinism tests compare
/// these. Every catalog event the decision pipeline produces is named; any
/// other event renders as its kind's first letters so unrelated noise is
/// still stable.
std::string renderPipeline(const EventRecorder &recorder) {
  const auto num = [](auto id) { return std::to_string(id.raw()); };
  std::string out;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    const AnyEvent &event = entry.event;
    if (const auto *p = std::get_if<ObjectiveStarted>(&event)) {
      out += "ObjStarted(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<ObjectiveSelected>(&event)) {
      out += "ObjSelected(" + num(p->objective) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ObjectiveCompleted>(&event)) {
      out += "ObjCompleted(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<ObjectiveAbandoned>(&event)) {
      out += "ObjAbandoned(" + num(p->objective) + "," + num(p->owner) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ObjectiveSuspended>(&event)) {
      out += "ObjSuspended(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<PlanEngaged>(&event)) {
      out += "PlanEngaged(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanReplanned>(&event)) {
      out += "PlanReplanned(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanCompleted>(&event)) {
      out += "PlanCompleted(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanFailed>(&event)) {
      out += "PlanFailed(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanInterrupted>(&event)) {
      out += "PlanInterrupted(" + num(p->objective) + "," + num(p->agent) +
             "," + std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ActionStarted>(&event)) {
      out += "ActStarted(" + num(p->action) + "," + num(p->actor) + ")";
    } else if (const auto *p = std::get_if<ActionCompleted>(&event)) {
      out += "ActCompleted(" + num(p->action) + "," + num(p->actor) + ")";
    } else if (const auto *p = std::get_if<ActionInterrupted>(&event)) {
      out += "ActInterrupted(" + num(p->action) + "," + num(p->actor) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ActionFailed>(&event)) {
      out += "ActFailed(" + num(p->action) + "," + num(p->actor) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<MovementCompleted>(&event)) {
      out += "MoveCompleted(" + num(p->character) + "," + num(p->destination) +
             ")";
    } else if (const auto *p = std::get_if<MovementInterrupted>(&event)) {
      out += "MoveInterrupted(" + num(p->character) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<OrderRejected>(&event)) {
      out += "OrderRejected(" + num(p->character) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else {
      out += "Other"; // Any other catalog event (perception, generation...).
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

/// The decision-loop standing world: the chain A—(door AB)—B—(door BC)—C
/// with doors closed after compile, plus an isolated room D (no doors —
/// the unreachable-destination fixture). The blueprint is compiled and the
/// FULL canonical installation runs: installKnowledge, installActionExecutor
/// and installDecisionLoop (once per world, before the first resolve), then
/// installSimulationSystems (the canonical order — the decision loop is its
/// sixth system). The agent spawns in A.
struct DecisionWorld {
  SimHarness harness;
  RoomId a;
  RoomId b;
  RoomId c;
  RoomId isolated;
  AgentDefinitionId guard;
  CharacterId agent; // the pursuing agent (in A)

  DecisionWorld() : harness(kDecisionLoopSeed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    c = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    isolated = addRoom(world, roomSquare(40.0f, 0.0f), "D");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(b, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // The world-level bus subscriptions, before the first resolve (the
    // once-before-first-resolve precondition).
    installKnowledge(world);
    installActionExecutor(world);
    installDecisionLoop(world);
    // The canonical system order (the decision loop is its sixth system).
    installSimulationSystems(harness.scheduler());
    guard = addDefinition(world);
    agent = spawnGuard(world, guard, a, {3.0f, 5.0f});
    // Flush the spawns' events: a clean baseline.
    world.events().resolve(world);
    harness.recorder().clear();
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
  const EventRecorder &recorder() const noexcept { return harness.recorder(); }

  void resolveAll() { world().events().resolve(world()); }
  /// Resolve and drop the log — the "zero events" baseline.
  void settle() {
    resolveAll();
    recorder().clear();
  }

  /// Insert an objective through the real manager; REQUIREs kInserted.
  ObjectiveId insert(ObjectiveType type, const ObjectiveTarget &objTarget,
                     ObjectivePersistence persistence, CharacterId who,
                     float priority = 1.0f) {
    ObjectiveId id;
    REQUIRE(objectives().insertObjective(
                world(), who, defOf(type, persistence), objTarget,
                ObjectiveSource::kPlayer, priority, id) ==
            ObjectiveInsertResult::kInserted);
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
  void engageManual(ObjectiveId objectiveId, CharacterId who,
                    std::vector<PlannedAction> steps) {
    Plan plan;
    plan.objective = objectiveId;
    plan.steps = std::move(steps);
    plan.totalCost = 0.0f;
    REQUIRE(plans().engage(world(), who, plan) == PlanEngageResult::kEngaged);
  }

  /// The agent's live room.
  RoomId agentRoom() const {
    const CharacterState *cs = findCharacter(world(), agent);
    REQUIRE(cs != nullptr);
    return cs->agent.room;
  }

  /// The agent's movement status.
  MovementStatus agentMovement() const {
    const MovementState *ms = findMovement(world(), agent);
    REQUIRE(ms != nullptr);
    return ms->status;
  }

  /// The live status of the A—B door.
  std::optional<DoorStatus> doorAB() const {
    return world().environment().doorStatus(a, 1, 0.5f);
  }

  /// The held objective's id, or an invalid sentinel (the primary slot).
  ObjectiveId primaryId() const {
    const ObjectiveSet *set = objectives().findSet(world(), agent);
    if (set == nullptr || !set->primary.has_value()) {
      return ObjectiveId{};
    }
    return set->primary->instance.id;
  }
};

} // namespace

// ---------------------------------------------------------------------------
// 1. The ticket's scenario: a MoveToRoom order through a closed door to a
//    destination room, end to end (the acceptance-criteria chain)
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: a MoveToRoom order through a closed door reaches "
          "the destination end to end",
          "[decision-loop]") {
  DecisionWorld fx;
  REQUIRE(*fx.doorAB() == DoorStatus::kClosed);

  // The order commits the intention (insert path — the set was empty).
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.b}) ==
          OrderResult::kOk);
  const ObjectiveId obj = fx.primaryId();
  REQUIRE(obj.valid());
  fx.settle(); // Drop the ObjectiveStarted/OrderRejected noise: measure only
              // the decision pipeline below.

  // The canonical turn does the rest: the decision loop selects and plans
  // (the planner's open-door step for the closed door), the executor runs
  // it, the agent crosses and arrives, the plan completes, the loop
  // composes the done-judgement, the discard handler reclaims the plan.
  REQUIRE(fx.harness.runSteps(60) == Status::kOk);
  fx.resolveAll();

  REQUIRE(*fx.doorAB() == DoorStatus::kOpen);  // Opened by the plan's step.
  REQUIRE(fx.agentRoom() == fx.b);             // Crossed and arrived.
  REQUIRE(fx.agentMovement() == MovementStatus::kIdle);
  // The objective completed (erased) and the plan was reclaimed.
  REQUIRE(fx.objectives().find(fx.world(), obj) == nullptr);
  REQUIRE(fx.plans().find(fx.world(), obj) == nullptr);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);

  // The pipeline's record channel, in order: the objective was selected, a
  // plan engaged, the two actions ran, the plan completed, the objective
  // completed.
  const std::string stream = renderPipeline(fx.recorder());
  REQUIRE(stream.find("ObjSelected(") != std::string::npos);
  REQUIRE(stream.find("PlanEngaged(") != std::string::npos);
  REQUIRE(stream.find("ActStarted(") != std::string::npos);
  REQUIRE(stream.find("ActCompleted(") != std::string::npos);
  const std::size_t planCompleted = stream.find("PlanCompleted(");
  const std::size_t objCompleted = stream.find("ObjCompleted(");
  REQUIRE(planCompleted != std::string::npos);
  REQUIRE(objCompleted != std::string::npos);
  REQUIRE(planCompleted < objCompleted); // Cause before effect.
}

// ---------------------------------------------------------------------------
// 2. Recovery from a failed plan: the persistent objective survives, the
//    decision loop replans, and the agent recovers (AC6)
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: a failed plan recovers — the persistent objective "
          "survives, replans, and the agent arrives",
          "[decision-loop]") {
  DecisionWorld fx;

  // A persistent objective toward B, with a deliberately bad hand-built
  // plan: kOpenDoor on the B—C door while the agent is in A fails the
  // kAtDoor precondition at start — a deterministic plan failure.
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  const DoorRef bc{fx.b, 1, 0.5f};
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{bc})});
  fx.settle();

  // Drive the failure directly (the decision loop has not run yet, so the
  // failed plan is still the objective's plan when we inspect it).
  updateActions(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionFailed>().size() == 1u);
  REQUIRE(fx.recorder().ofType<PlanFailed>().size() == 1u);
  // The persistence differential: a kPersistent objective survives.
  REQUIRE(fx.objectives().find(fx.world(), obj) != nullptr);
  const ManagedPlan *failedPlan = fx.plans().find(fx.world(), obj);
  REQUIRE(failedPlan != nullptr);
  REQUIRE(failedPlan->state == PlanState::kFailed);

  // The canonical turn now recovers: the decision loop's kFailed row
  // replans (the planner produces the correct open-door + move plan), the
  // executor runs it, and the agent arrives.
  REQUIRE(fx.harness.runSteps(60) == Status::kOk);
  fx.resolveAll();
  REQUIRE(fx.agentRoom() == fx.b);
  REQUIRE(fx.objectives().find(fx.world(), obj) == nullptr); // Completed.
  REQUIRE(fx.plans().find(fx.world(), obj) == nullptr);      // Reclaimed.

  // The recovery engage replanned the failed plan — the kFailed row's
  // event record (the stream carries the replan before the arrival).
  const std::string stream = renderPipeline(fx.recorder());
  REQUIRE(stream.find("PlanReplanned(") != std::string::npos);
}

// ---------------------------------------------------------------------------
// 3. Replacement mid-pursuit: a newer move order replaces the primary, stops
//    the current walk, and the agent follows the new order (AC1 "modifies
//    intentions")
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: a newer move order replaces the primary mid-pursuit "
          "and the agent follows the new order",
          "[decision-loop]") {
  DecisionWorld fx;

  // Head for C (through B), let the pipeline pursue it until the agent is
  // actually moving (the plan's door step runs first, then the walk leg).
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.c}) ==
          OrderResult::kOk);
  const ObjectiveId objC = fx.primaryId();
  REQUIRE(objC.valid());
  REQUIRE(fx.harness.runSteps(4) == Status::kOk);
  for (int i = 0; i < 20 && fx.agentMovement() != MovementStatus::kMoving;
       ++i) {
    REQUIRE(fx.harness.step() == Status::kOk);
  }
  REQUIRE(fx.agentMovement() == MovementStatus::kMoving);
  const Vec2 walkPosition =
      findCharacter(fx.world(), fx.agent)->agent.position;

  // Change the order to B mid-pursuit: replace-or-insert takes the replace
  // path (the primary is a same-type kMoveToLocation). The replace path's
  // one operational exception (D4): cancelMovement stops the current walk
  // immediately — M1's supersession semantics preserved through the
  // objective pipeline.
  fx.settle();
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.b}) ==
          OrderResult::kOk);
  fx.resolveAll();
  // The walk stopped immediately: the cancel's terminal landed on the old
  // movement, and the agent stands where it was.
  bool sawCancelled = false;
  for (const MovementInterrupted &event :
       fx.recorder().ofType<MovementInterrupted>()) {
    if (event.character == fx.agent &&
        event.reason == MovementInterruptReason::kCancelled) {
      sawCancelled = true;
    }
  }
  REQUIRE(sawCancelled);
  REQUIRE(fx.agentMovement() == MovementStatus::kIdle);
  REQUIRE(findCharacter(fx.world(), fx.agent)->agent.position == walkPosition);
  // The displaced objective is abandoned (kSuperseded) and the new one is
  // committed.
  REQUIRE(fx.objectives().find(fx.world(), objC) == nullptr);
  const ObjectiveId objB = fx.primaryId();
  REQUIRE(objB.valid());
  REQUIRE(objB != objC);
  const std::vector<ObjectiveAbandoned> abandoned =
      fx.recorder().ofType<ObjectiveAbandoned>();
  bool sawSuperseded = false;
  for (const ObjectiveAbandoned &event : abandoned) {
    if (event.objective == objC &&
        event.reason == ObjectiveAbandonReason::kSuperseded) {
      sawSuperseded = true;
    }
  }
  REQUIRE(sawSuperseded);
  // The displaced plan is reclaimed the same turn (the discard handler on
  // ObjectiveAbandoned) — the orphan never outlives its objective.
  REQUIRE(fx.plans().find(fx.world(), objC) == nullptr);

  // The in-flight walk record settles through the reasoned path: the
  // objective ended, so the consume path's plan bridge interrupts it
  // (kObjectiveEnded — the plan the step belonged to is gone).
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  fx.resolveAll();
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
  bool sawObjectiveEnded = false;
  for (const ActionInterrupted &event :
       fx.recorder().ofType<ActionInterrupted>()) {
    if (event.actor == fx.agent &&
        event.reason == ActionInterruptReason::kObjectiveEnded) {
      sawObjectiveEnded = true;
    }
  }
  REQUIRE(sawObjectiveEnded);

  // The new plan pursues B; the agent arrives there (and never at C).
  REQUIRE(fx.harness.runSteps(60) == Status::kOk);
  fx.resolveAll();
  REQUIRE(fx.agentRoom() == fx.b);
  REQUIRE(fx.objectives().find(fx.world(), objB) == nullptr); // Completed.
}

// ---------------------------------------------------------------------------
// 4. StayPut's set-aside: the active primary is suspended, its plan set
//    aside, and the agent holds (AC5 "appropriately interrupted")
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: StayPut suspends the active primary, sets aside its "
          "plan, and the agent holds",
          "[decision-loop]") {
  DecisionWorld fx;

  // Pursue B, let the pipeline engage a plan and start moving.
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.b}) ==
          OrderResult::kOk);
  const ObjectiveId obj = fx.primaryId();
  REQUIRE(fx.harness.runSteps(4) == Status::kOk);
  fx.settle();

  // StayPut: cancel, suspend, set aside.
  REQUIRE(interpretOrder(fx.world(), fx.agent, StayPut{}) == OrderResult::kOk);
  fx.resolveAll();

  // The objective is suspended (slot retained) and its plan interrupted
  // with the reserved reason (cause before effect: suspended first).
  const ObjectiveEntry *entry = fx.objectives().find(fx.world(), obj);
  REQUIRE(entry != nullptr);
  REQUIRE(entry->instance.status == ObjectiveStatus::kSuspended);
  const std::string stream = renderPipeline(fx.recorder());
  const std::size_t suspended = stream.find("ObjSuspended(");
  const std::size_t interrupted = stream.find("PlanInterrupted(");
  REQUIRE(suspended != std::string::npos);
  REQUIRE(interrupted != std::string::npos);
  REQUIRE(suspended < interrupted);
  // The interrupt reason is the reserved kObjectiveSuspended.
  bool sawSuspendedReason = false;
  for (const PlanInterrupted &event : fx.recorder().ofType<PlanInterrupted>()) {
    if (event.objective == obj &&
        event.reason == PlanInterruptReason::kObjectiveSuspended) {
      sawSuspendedReason = true;
    }
  }
  REQUIRE(sawSuspendedReason);

  // The agent holds: no further movement, no replan (the suspended primary
  // is left alone by the decision loop).
  const RoomId heldRoom = fx.agentRoom();
  REQUIRE(fx.harness.runSteps(5) == Status::kOk);
  REQUIRE(fx.agentMovement() == MovementStatus::kIdle);
  REQUIRE(fx.agentRoom() == heldRoom);
  const ManagedPlan *plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kInterrupted);

  // Idempotence: a second StayPut is again kOk (the primary is suspended —
  // both calls are skipped; the movement is idle — no-op).
  REQUIRE(interpretOrder(fx.world(), fx.agent, StayPut{}) == OrderResult::kOk);
  REQUIRE(fx.world().events().pending() == 0u);
}

// ---------------------------------------------------------------------------
// 5. The issue-time reports: unreachable, already-true, invalid character,
//    and the full set (kSlotsFull)
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: issue-time reports — unreachable, already-true, "
          "invalid character and the full set",
          "[decision-loop]") {
  DecisionWorld fx;

  // The isolated room is compiled and valid, but no finite-weight route
  // exists: unreachable, reported, no objective committed.
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.isolated}) ==
          OrderResult::kUnreachable);
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<OrderRejected>().size() == 1u);
  REQUIRE(fx.recorder().ofType<OrderRejected>()[0].reason ==
          OrderResult::kUnreachable);
  REQUIRE(fx.objectives().findSet(fx.world(), fx.agent) == nullptr);
  fx.recorder().clear();

  // The current room: kAlreadyTrue, nothing touched, nothing published.
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.a}) ==
          OrderResult::kAlreadyTrue);
  REQUIRE(fx.world().events().pending() == 0u);
  REQUIRE(fx.objectives().findSet(fx.world(), fx.agent) == nullptr);

  // An invalid character token: kInvalidCharacter, no event.
  REQUIRE(interpretOrder(fx.world(), CharacterId(999), MoveToRoom{fx.b}) ==
          OrderResult::kInvalidCharacter);
  REQUIRE(fx.world().events().pending() == 0u);

  // Fill the set with a non-kMoveToLocation primary (so the order path
  // takes the insert branch) and two secondaries: kStay primary, then two
  // kMoveToLocation secondaries.
  fx.insert(ObjectiveType::kStay, StayTarget{}, ObjectivePersistence::kPersistent,
            fx.agent);
  fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
            ObjectivePersistence::kPersistent, fx.agent);
  fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.c},
            ObjectivePersistence::kPersistent, fx.agent);
  REQUIRE(fx.objectives().findSet(fx.world(), fx.agent)->heldCount() == 3u);

  // A move order onto the full set: kSlotsFull, reported, nothing committed.
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.b}) ==
          OrderResult::kSlotsFull);
  fx.resolveAll();
  const std::vector<OrderRejected> rejected =
      fx.recorder().ofType<OrderRejected>();
  REQUIRE(rejected.size() == 1u);
  REQUIRE(rejected[0].reason == OrderResult::kSlotsFull);
  REQUIRE(fx.objectives().findSet(fx.world(), fx.agent)->heldCount() == 3u);
}

// ---------------------------------------------------------------------------
// 6. Cross-agent isolation: one agent's order commit changes nothing of
//    another's (principle 9's snapshot fairness, structural)
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: cross-agent isolation — one agent's order changes "
          "nothing of another's",
          "[decision-loop]") {
  DecisionWorld fx;
  // A second character in the isolated room D — no doors, unreachable, and
  // never the ordered agent's destination. It can never share a room with
  // the agent, so it never perceives it and "remain with group" never
  // fires for it: whatever the first agent's order does, nothing of the
  // second's changes.
  const CharacterId other =
      spawnGuard(fx.world(), fx.guard, fx.isolated, {43.0f, 5.0f});
  fx.settle();

  // Order the first agent toward B; the second is untouched.
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.b}) ==
          OrderResult::kOk);
  REQUIRE(fx.objectives().findSet(fx.world(), other) == nullptr);
  const Vec2 otherAt = findCharacter(fx.world(), other)->agent.position;

  REQUIRE(fx.harness.runSteps(30) == Status::kOk);
  fx.resolveAll();

  // The first agent pursued its order; the second's holdings, position and
  // movement are exactly as they were.
  REQUIRE(fx.agentRoom() == fx.b);
  REQUIRE(fx.objectives().findSet(fx.world(), other) == nullptr);
  REQUIRE(findCharacter(fx.world(), other)->agent.position == otherAt);
  REQUIRE(findMovement(fx.world(), other)->status == MovementStatus::kIdle);
}

// ---------------------------------------------------------------------------
// 7. The reconciliation matrix — the empty-plan done-judgement: an
//    already-true goal plans empty, completes at engage, and the loop
//    composes the objective-layer report the next turn (D7, SIM-027 D13)
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: an already-true goal plans empty and the objective "
          "is completed the next turn",
          "[decision-loop]") {
  DecisionWorld fx;

  // An objective toward the agent's current room: the goal is already true.
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.a},
                ObjectivePersistence::kPersistent, fx.agent);

  // One decision-loop pass: selection retains, reconciliation finds no plan
  // and replans — the planner's empty plan completes at engage.
  runDecisionLoop(fx.world());
  fx.resolveAll();
  const ManagedPlan *plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kCompleted); // Empty plan completed.
  // The objective is still held: the done-judgement is composed next turn
  // (the loop's uniform observation rhythm).
  REQUIRE(fx.objectives().find(fx.world(), obj) != nullptr);

  // The second pass: reconciliation sees kCompleted and composes
  // completeObjective; the discard handler reclaims the plan at phase 5.
  runDecisionLoop(fx.world());
  fx.resolveAll();
  REQUIRE(fx.objectives().find(fx.world(), obj) == nullptr); // Completed.
  REQUIRE(fx.plans().find(fx.world(), obj) == nullptr);      // Reclaimed.
  REQUIRE(fx.recorder().ofType<ObjectiveCompleted>().size() == 1u);
}

// ---------------------------------------------------------------------------
// 8. The reconciliation matrix — the suspended row: a suspended objective is
//    left alone (no plan, no replan)
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: a suspended objective is left alone",
          "[decision-loop]") {
  DecisionWorld fx;

  const ObjectiveId obj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  REQUIRE(fx.objectives().suspendObjective(fx.world(), obj) ==
          ObjectiveHoldResult::kApplied);
  fx.settle();

  // Several decision-loop passes: the suspended primary is never planned.
  for (int i = 0; i < 3; ++i) {
    runDecisionLoop(fx.world());
    fx.resolveAll();
  }
  REQUIRE(fx.plans().find(fx.world(), obj) == nullptr); // Never planned.
  const ObjectiveEntry *entry = fx.objectives().find(fx.world(), obj);
  REQUIRE(entry != nullptr);
  REQUIRE(entry->instance.status == ObjectiveStatus::kSuspended);
}

// ---------------------------------------------------------------------------
// 9. Orphan reclamation: an objective's terminal event discards its plan at
//    phase 5 (D8) — tested here at the abandonment site
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: an abandoned objective's plan is reclaimed at "
          "phase 5",
          "[decision-loop]") {
  DecisionWorld fx;

  const ObjectiveId obj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  // Engage a plan so there is an orphan to reclaim.
  const DoorRef ab{fx.a, 1, 0.5f};
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{ab})});
  fx.settle();
  REQUIRE(fx.plans().find(fx.world(), obj) != nullptr);

  // Abandon the objective (a terminal site); the discard handler reclaims
  // the plan at the next resolution.
  REQUIRE(fx.objectives().abandonObjective(fx.world(), obj,
                                           ObjectiveAbandonReason::kExplicit) ==
          ObjectiveHoldResult::kApplied);
  fx.resolveAll();
  REQUIRE(fx.objectives().find(fx.world(), obj) == nullptr);
  REQUIRE(fx.plans().find(fx.world(), obj) == nullptr); // Reclaimed.
}

// ---------------------------------------------------------------------------
// 10. The stateless silent retry: a persistently unattainable objective
//     retries every turn and publishes nothing (D7)
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: an unattainable objective retries silently",
          "[decision-loop]") {
  DecisionWorld fx;
  // A follow target that is a live agent (so the objective is valid) but
  // never observed (so the planner has no belief to pursue): the planner
  // answers kGoalUnsatisfiable every turn.
  const CharacterId target =
      spawnGuard(fx.world(), fx.guard, fx.b, {13.0f, 5.0f});
  fx.settle();
  const ObjectiveId obj = fx.insert(ObjectiveType::kFollow,
                                    EntityTarget{target},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);

  // Several decision-loop passes: the planner fails every turn, but the
  // failure is silent (failPlan's no-plan precondition absorbs the repeat)
  // and the objective stays held, planless.
  for (int i = 0; i < 3; ++i) {
    runDecisionLoop(fx.world());
    fx.resolveAll();
  }
  REQUIRE(fx.recorder().ofType<PlanFailed>().empty()); // Event-quiet.
  REQUIRE(fx.objectives().find(fx.world(), obj) != nullptr); // Still held.
  REQUIRE(fx.plans().find(fx.world(), obj) == nullptr);      // Planless.
}

// ---------------------------------------------------------------------------
// 11. Determinism: identical setups and order sequences produce
//     bit-identical event streams
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: two identical runs produce bit-identical recorder "
          "output",
          "[decision-loop]") {
  auto run = [] {
    DecisionWorld fx;
    // A fixed issue sequence mixing outcomes, then the canonical turn runs.
    REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.a}) ==
            OrderResult::kAlreadyTrue);
    REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.isolated}) ==
            OrderResult::kUnreachable);
    REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.b}) ==
            OrderResult::kOk);
    REQUIRE(fx.harness.runSteps(20) == Status::kOk);
    REQUIRE(interpretOrder(fx.world(), fx.agent, StayPut{}) ==
            OrderResult::kOk);
    REQUIRE(fx.harness.runSteps(5) == Status::kOk);
    REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.c}) ==
            OrderResult::kOk);
    REQUIRE(fx.harness.runSteps(40) == Status::kOk);
    fx.resolveAll();
    return renderPipeline(fx.recorder());
  };

  const std::string first = run();
  const std::string second = run();
  REQUIRE(first == second);
  REQUIRE_FALSE(first.empty());
}

// ---------------------------------------------------------------------------
// 12. The hold against a held secondary (the bug hunt's Finding 1): the
//     loop skips selection while the primary is suspended, so the
//     selector's promote-over-suspended path (SIM-023, pinned at the API)
//     never inverts the hold. The agent holds; a later same-type order
//     replaces cleanly through the order path's replace branch.
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: StayPut holds against a held secondary — no "
          "promotion, no resumed pursuit",
          "[decision-loop]") {
  DecisionWorld fx;

  // A move primary with a stay secondary held beside it — the shape the
  // generation rule produces in a multi-character scene (hand-built here
  // for determinism).
  const ObjectiveId moveId =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  const ObjectiveId stayId =
      fx.insert(ObjectiveType::kStay, StayTarget{},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();

  // StayPut: cancel, suspend, set aside (D9).
  REQUIRE(interpretOrder(fx.world(), fx.agent, StayPut{}) == OrderResult::kOk);
  fx.resolveAll();
  const ObjectiveSet *set = fx.objectives().findSet(fx.world(), fx.agent);
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  REQUIRE(set->primary->instance.id == moveId);
  REQUIRE(set->primary->instance.status == ObjectiveStatus::kSuspended);
  fx.settle();

  // Eight canonical turns: the hold stands. The suspended primary is never
  // reconsidered (the loop skips the agent — the hold guard), the
  // secondary is never promoted, and the agent never moves.
  REQUIRE(fx.harness.runSteps(8) == Status::kOk);
  fx.resolveAll();
  for (const ObjectiveSelected &event :
       fx.recorder().ofType<ObjectiveSelected>()) {
    INFO("selection event: obj=" << event.objective.raw() << " reason="
         << static_cast<int>(event.reason));
    REQUIRE_FALSE(event.objective == stayId); // No promotion of the secondary.
  }
  set = fx.objectives().findSet(fx.world(), fx.agent);
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  REQUIRE(set->primary->instance.id == moveId);
  REQUIRE(set->primary->instance.status == ObjectiveStatus::kSuspended);
  REQUIRE(fx.agentMovement() == MovementStatus::kIdle);
  REQUIRE(fx.agentRoom() == fx.a);

  // The exit works: a later same-type order takes the replace branch (the
  // primary is the suspended move objective — orders.cpp checks the
  // primary's type, not its status): clean replacement, the suspended
  // original does not linger.
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.c}) ==
          OrderResult::kOk);
  fx.resolveAll();
  set = fx.objectives().findSet(fx.world(), fx.agent);
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  REQUIRE(set->primary->instance.id != moveId);
  REQUIRE(set->primary->instance.status == ObjectiveStatus::kActive);
  REQUIRE(fx.objectives().find(fx.world(), moveId) == nullptr);
}

// ---------------------------------------------------------------------------
// 13. The stale-assumption row (D7's headline follow-tracking): an engaged
//     plan whose entity belief moved replans. The belief change goes
//     through the shipped path (a fabricated observation — the knowledge
//     layer's input is the test's to construct; the manager-tier query is
//     pinned first, so the construction is verified, not assumed).
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: an engaged plan whose entity belief moved replans "
          "(the stale-assumption row)",
          "[decision-loop]") {
  DecisionWorld fx;
  // The follow target: a second character in B.
  const CharacterId target =
      spawnGuard(fx.world(), fx.guard, fx.b, {13.0f, 5.0f});
  fx.settle();

  // Seed the belief through the shipped path: the agent observes the
  // target in B (consistent with the target's physical position).
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, target, fx.b, {13.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();

  // A follow objective: the loop grounds the plan at the believed room
  // and records the entity assumption.
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kFollow, EntityTarget{target},
                ObjectivePersistence::kPersistent, fx.agent);
  runDecisionLoop(fx.world());
  fx.resolveAll();
  const ManagedPlan *plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kEngaged);
  REQUIRE(plan->plan.assumptions.size() == 1u);
  REQUIRE(plan->plan.assumptions[0].kind == AssumptionKind::kEntity);
  REQUIRE(plan->plan.assumptions[0].room == fx.b);

  // The belief moves: a second observation places the target in the
  // agent's own room. The assumption (target in B) is stale — the
  // target's movement never invalidates the objective, it replans
  // (objectives.md's rule, made operational).
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, target, fx.a, {5.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  const PlanValidityCheck stale =
      checkPlanValidity(fx.world(), fx.agent, *plan);
  REQUIRE(stale.validity == PlanValidity::kStaleAssumption);

  // The loop's stale row: replan. The target is now believed in the
  // agent's own room — the goal is already true — so the replan is the
  // empty plan (whose assumption still records the moved belief).
  fx.settle();
  runDecisionLoop(fx.world());
  fx.resolveAll();
  bool sawReplan = false;
  for (const PlanReplanned &event : fx.recorder().ofType<PlanReplanned>()) {
    if (event.objective == obj) {
      sawReplan = true;
    }
  }
  REQUIRE(sawReplan);
  plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kCompleted); // Empty, completed at engage.
  // The objective survives (the completion judgement is the next pass).
  REQUIRE(fx.objectives().find(fx.world(), obj) != nullptr);
}

// ---------------------------------------------------------------------------
// 14. The deferral row (SIM-027 §3.10's rule): an engaged plan with a
//     record in flight is not reconsidered — even when its assumption is
//     stale. The replan waits for the record to clear.
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: a stale plan with a record in flight defers — the "
          "replan waits for the record to clear",
          "[decision-loop]") {
  DecisionWorld fx;
  const CharacterId target =
      spawnGuard(fx.world(), fx.guard, fx.b, {13.0f, 5.0f});
  // Open the A—B door: the follow plan is then a single move step — the
  // delegated walk keeps the record in flight across turns.
  REQUIRE(fx.world().environment().openDoor(fx.a, 1, 0.5f) == Status::kOk);
  fx.settle();

  // Seed the belief (target in B) and commit the follow objective; the
  // loop engages the move plan.
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, target, fx.b, {13.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kFollow, EntityTarget{target},
                ObjectivePersistence::kPersistent, fx.agent);
  runDecisionLoop(fx.world());
  fx.resolveAll();
  const ManagedPlan *plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kEngaged);
  REQUIRE(plan->plan.steps.size() == 1u); // The open door: a single move.

  // The belief moves: the assumption is stale (as in the stale-row test).
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, target, fx.a, {5.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();

  // The walk is in flight: updateActions issues the move step (delegated —
  // the record persists until the movement ends; one transition per
  // character per turn, so the issue does not consume anything else).
  updateActions(fx.world());
  fx.resolveAll();
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);
  REQUIRE(fx.agentMovement() == MovementStatus::kMoving);

  // The deferral row: engaged + record in flight → nothing, even though
  // the plan's assumption is stale. No replan this pass.
  fx.settle();
  runDecisionLoop(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<PlanReplanned>().empty());
  plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kEngaged);

  // The record clears: the walk is cancelled — the stamp lands on the
  // record; the plan is not at fault (the step stays).
  cancelMovement(fx.world(), fx.agent);
  fx.resolveAll();
  updateActions(fx.world()); // Consume the stamped record.
  fx.resolveAll();
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
  plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kEngaged);

  // Now the stale row fires: replan (the belief moved; the goal — the
  // target in the agent's own room — is already true, so the replan is
  // the empty plan).
  fx.settle();
  runDecisionLoop(fx.world());
  fx.resolveAll();
  bool sawReplan = false;
  for (const PlanReplanned &event : fx.recorder().ofType<PlanReplanned>()) {
    if (event.objective == obj) {
      sawReplan = true;
    }
  }
  REQUIRE(sawReplan);
}

// ---------------------------------------------------------------------------
// 15. The ascending walk (the SIM-012 rule): the lower token's unit of
//     work completes before the higher token's begins — observable in the
//     event stream's order.
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: the per-agent walk is ascending — the lower "
          "token's unit of work comes first",
          "[decision-loop]") {
  DecisionWorld fx;
  const CharacterId other =
      spawnGuard(fx.world(), fx.guard, fx.b, {13.0f, 5.0f});
  fx.settle();

  const ObjectiveId agentObj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  const ObjectiveId otherObj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, other);
  fx.settle();

  runDecisionLoop(fx.world());
  fx.resolveAll();

  // Both holdings predate the pass, so selection retains both — and the
  // stream records the agent's (lower token — spawned first) decision
  // before the other's.
  const std::string stream = renderPipeline(fx.recorder());
  const std::string agentDecision =
      "ObjSelected(" + std::to_string(agentObj.raw()) + ",";
  const std::string otherDecision =
      "ObjSelected(" + std::to_string(otherObj.raw()) + ",";
  const std::size_t atAgent = stream.find(agentDecision);
  const std::size_t atOther = stream.find(otherDecision);
  REQUIRE(atAgent != std::string::npos);
  REQUIRE(atOther != std::string::npos);
  REQUIRE(atAgent < atOther);
}

// ---------------------------------------------------------------------------
// 16. The generation → selection cadence (D2): a want committed by this
//     turn's generation is planned by the same turn's decision loop — the
//     phase ordering's whole point.
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: a generation-committed want is planned the same "
          "turn (the generation → selection cadence)",
          "[decision-loop]") {
  DecisionWorld fx;
  // A companion in the agent's own room: this turn's perception installs
  // the mutual belief (resolveObservations, system 4), this turn's
  // generation commits the follow — and this turn's decision loop plans
  // it. With the belief lag gone the whole cadence lands in ONE turn.
  const CharacterId other =
      spawnGuard(fx.world(), fx.guard, fx.a, {7.0f, 5.0f});
  fx.settle(); // Flush the companion's spawn events — a clean baseline.

  REQUIRE(fx.harness.runSteps(1) == Status::kOk); // Observe, believe, generate, plan.
  fx.resolveAll();

  // The follow was committed this turn (generation's insertObjective).
  bool sawStarted = false;
  for (const ObjectiveStarted &event :
       fx.recorder().ofType<ObjectiveStarted>()) {
    if (event.owner == fx.agent) {
      sawStarted = true;
    }
  }
  REQUIRE(sawStarted);
  // ... and planned the same turn (the empty plan — the companion is
  // already in the agent's room — completes at engage; the cadence is the
  // plan's existence, not its shape).
  const ObjectiveSet *set = fx.objectives().findSet(fx.world(), fx.agent);
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  REQUIRE(set->primary->instance.definition.type == ObjectiveType::kFollow);
  REQUIRE(fx.plans().find(fx.world(), set->primary->instance.id) != nullptr);
  // The companion ran the same rule (the belief is mutual) — both hold
  // the generated follow.
  const ObjectiveSet *otherSet = fx.objectives().findSet(fx.world(), other);
  REQUIRE(otherSet != nullptr);
  REQUIRE(otherSet->primary.has_value());
  REQUIRE(otherSet->primary->instance.definition.type == ObjectiveType::kFollow);
}

// ---------------------------------------------------------------------------
// 17. The cascade through the loop's done-judgement (the manager's §3.9b
//     cascade, pinned at the system tier): a completing primary promotes
//     its best eligible secondary into the vacated slot.
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: a completing primary promotes its secondary "
          "(the cascade fires through the done-judgement)",
          "[decision-loop]") {
  DecisionWorld fx;

  // An already-true primary (empty plan, completes in two passes) with a
  // stay secondary held beside it. The scoring keeps the incumbent
  // (commitment bias + the move type's benefit prior): selection retains
  // the primary, so the completion — not a switch — is what vacates the
  // slot and fires the cascade.
  const ObjectiveId moveId =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.a},
                ObjectivePersistence::kPersistent, fx.agent);
  const ObjectiveId stayId =
      fx.insert(ObjectiveType::kStay, StayTarget{},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();

  // Pass 1: selection retains; reconcile replans the empty plan (the goal
  // is already true — it completes at engage).
  runDecisionLoop(fx.world());
  fx.resolveAll();
  const ManagedPlan *plan = fx.plans().find(fx.world(), moveId);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kCompleted);

  // Pass 2: the kCompleted row completes the objective — the manager's
  // cascade promotes the best eligible secondary into the vacated slot.
  runDecisionLoop(fx.world());
  fx.resolveAll();
  REQUIRE(fx.objectives().find(fx.world(), moveId) == nullptr);
  const ObjectiveSet *set = fx.objectives().findSet(fx.world(), fx.agent);
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  REQUIRE(set->primary->instance.id == stayId);
  REQUIRE(set->primary->instance.status == ObjectiveStatus::kActive);
}

// ---------------------------------------------------------------------------
// 18. The D9 recorded edge: a same-type order replaces a suspended
//     primary cleanly — the order path checks the primary's type, not its
//     status; the suspended original abandons kSuperseded and does not
//     linger.
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: a same-type order replaces a suspended primary "
          "cleanly (the D9 recorded edge)",
          "[decision-loop]") {
  DecisionWorld fx;

  // A move primary, suspended (the StayPut shape — no secondary, so this
  // exercises the order path's replace branch, not the hold guard).
  const ObjectiveId oldId =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  REQUIRE(fx.objectives().suspendObjective(fx.world(), oldId) ==
          ObjectiveHoldResult::kApplied);
  fx.settle();

  // The same-type order takes the replace branch even though the occupant
  // is suspended: the suspended original abandons kSuperseded and the new
  // commitment takes its slot.
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.c}) ==
          OrderResult::kOk);
  fx.resolveAll();

  const ObjectiveSet *set = fx.objectives().findSet(fx.world(), fx.agent);
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  REQUIRE(set->primary->instance.id != oldId);
  REQUIRE(set->primary->instance.status == ObjectiveStatus::kActive);
  REQUIRE(fx.objectives().find(fx.world(), oldId) == nullptr);
  // The replace path's cancelMovement is the silent no-op for an idle
  // character (no walk to stop).
  for (const MovementInterrupted &event :
       fx.recorder().ofType<MovementInterrupted>()) {
    INFO("movement interrupted: char=" << event.character.raw()
         << " reason=" << static_cast<int>(event.reason));
    REQUIRE_FALSE(event.character == fx.agent);
  }
}

// ---------------------------------------------------------------------------
// 19. The switch-away (the self-healing the silent retry relies on): a
//     held challenger whose score strictly beats the incumbent's (past
//     the margin hysteresis) takes the primary slot — the same selection
//     path the persistently-failing primary's retry loop runs through.
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: a held challenger that strictly beats the "
          "incumbent is promoted (the switch-away)",
          "[decision-loop]") {
  DecisionWorld fx;

  // The incumbent: kStay (safe and cheap — the lowest benefit prior).
  // The challenger: kFollow held beside it (the highest benefit prior —
  // staying with the group). With the default terms the challenger's
  // total strictly beats the incumbent's past the switch margin, so
  // selection promotes it (kPromoteHeld — the held challenger wins, the
  // swap exchanges the slots).
  const CharacterId target =
      spawnGuard(fx.world(), fx.guard, fx.b, {13.0f, 5.0f});
  fx.settle();
  const ObjectiveId stayId =
      fx.insert(ObjectiveType::kStay, StayTarget{},
                ObjectivePersistence::kPersistent, fx.agent);
  const ObjectiveId followId =
      fx.insert(ObjectiveType::kFollow, EntityTarget{target},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();

  runDecisionLoop(fx.world());
  fx.resolveAll();

  bool sawPromotion = false;
  for (const ObjectiveSelected &event :
       fx.recorder().ofType<ObjectiveSelected>()) {
    INFO("selection event: obj=" << event.objective.raw() << " reason="
         << static_cast<int>(event.reason));
    if (event.objective == followId &&
        event.reason == SelectionReason::kPromoteHeld) {
      sawPromotion = true;
    }
  }
  REQUIRE(sawPromotion);
  const ObjectiveSet *set = fx.objectives().findSet(fx.world(), fx.agent);
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  REQUIRE(set->primary->instance.id == followId);
  REQUIRE(set->secondaries[0].has_value());
  REQUIRE(set->secondaries[0]->instance.id == stayId);
}

// ---------------------------------------------------------------------------
// 20. The persistence differential's internal discard (SIM-026 D9): a
//     transient objective's plan failure ends it through the objective
//     layer's own terminal path and reclaims the plan itself — the
//     handler's discard on ObjectiveAbandoned is then a no-op erase, and
//     the ending is on the record channel exactly once.
// ---------------------------------------------------------------------------

TEST_CASE("Decision loop: the persistence differential's internal discard "
          "makes the handler's a no-op (the double-discard edge)",
          "[decision-loop]") {
  DecisionWorld fx;

  // A transient objective with a deliberately bad plan (the wrong-door
  // openDoor — the kAtDoor precondition fails at start): the plan failure
  // ends the transient objective through the differential.
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kTransient, fx.agent);
  const DoorRef bc{fx.b, 1, 0.5f};
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{bc})});
  fx.settle();

  updateActions(fx.world()); // The precondition fails: ActionFailed.
  fx.resolveAll();

  // The differential ended the objective and reclaimed the plan itself.
  REQUIRE(fx.objectives().find(fx.world(), obj) == nullptr);
  REQUIRE(fx.plans().find(fx.world(), obj) == nullptr);
  // The handler's discard ran on the same resolve (no-op erase) — the
  // objective's ending is on the record channel exactly once.
  const std::vector<ObjectiveAbandoned> abandoned =
      fx.recorder().ofType<ObjectiveAbandoned>();
  REQUIRE(abandoned.size() == 1u);
  REQUIRE(abandoned[0].objective == obj);
  REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kPlanFailed);
}
