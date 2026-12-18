// ---------------------------------------------------------------------------
// SIM-027: the [action-execution] suite.
//
// System-tier tests (proposal §6): real WorldStates with compiled
// blueprints, real ObjectiveManagers with holdings made through
// insertObjective, real KnowledgeBases populated through the shipped belief
// path, manual plans with steps the test chooses (the executor is the unit
// under test — the planner's output is a fixture, not the subject), and
// manual scheduler steps. The cases follow the proposal's verification
// plan: the timed-kind lifecycle, start-time preconditions, the
// satisfaction skip, the broken-door edge, kMove end-to-end through real
// movement, a multi-step plan through a closed door, kStop, kFollow, the
// interruption matrix, the failure bridge, external takeover, an objective
// ending mid-execution, replanning under execution, the progress writes,
// and the determinism pin.
//
// Fixture layout convention (the test_plan_manager/test_goap_planner
// shapes): a chain A —(door AB)— B —(door BC)— C with doors kClosed after
// compile, plus an isolated room D with no doors; the agent spawns in A, a
// second character and a follow target in B.
//
// Driving posture: the executor is driven by calling updateActions directly
// (with world.advance for the timed kinds and resolve for the event log).
// The delegated kinds that need a real movement outcome run the movement
// system too (enableSimulation registers updateMovement + updateActions and
// the harness steps them).
// ---------------------------------------------------------------------------

#include "barricade/world/action_executor.hpp"

#include <catch.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "barricade/world/character.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/world_state.hpp"
#include "support/event_recorder.hpp"
#include "support/sim_harness.hpp"

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

constexpr std::uint64_t kActionExecutionSeed = 0x027EACE551DULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_plan_manager.cpp shapes, programmatic)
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

/// Seed one belief through the shipped path: publish + resolve.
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

/// \brief The broken-door seam (test-only).
///
/// M2 has no break-door operation (lock/break mechanics arrive with a
/// later ticket), and Environment exposes no public mutable door accessor —
/// the runtime status is mutated only by the open/close transitions. The
/// broken-door edge is nonetheless a contract the executor must enforce
/// (SIM-024 §3.3), so the test sets the live status directly. The
/// \c DoorRuntime objects are non-const underneath the read-only view, so
/// the \c const_cast is sound; every reader (doorStatus, the predicate
/// lens, the transition operations) observes the new status.
void setDoorStatus(Environment &env, std::size_t doorIndex,
                   DoorStatus status) {
  const DoorRuntime *door = env.doorByIndex(doorIndex);
  REQUIRE(door != nullptr);
  const_cast<DoorStatus &>(door->status) = status;
}

// ---------------------------------------------------------------------------
// Event-stream rendering (the determinism / ordering pins)
// ---------------------------------------------------------------------------

/// A deterministic rendering of the action-, movement- and plan-lifecycle
/// events in delivery order — the ordering and determinism tests compare
/// these (payload fields that are ids or enums; every other catalog event
/// is ignored, so the rendering is stable across unrelated noise).
std::string renderLifecycle(const EventRecorder &recorder) {
  const auto num = [](auto id) { return std::to_string(id.raw()); };
  std::string out;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    const AnyEvent &event = entry.event;
    if (const auto *p = std::get_if<ActionStarted>(&event)) {
      out += "Started(" + num(p->action) + "," + num(p->actor) + ")";
    } else if (const auto *p = std::get_if<ActionCompleted>(&event)) {
      out += "Completed(" + num(p->action) + "," + num(p->actor) + ")";
    } else if (const auto *p = std::get_if<ActionInterrupted>(&event)) {
      out += "Interrupted(" + num(p->action) + "," + num(p->actor) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ActionFailed>(&event)) {
      out += "Failed(" + num(p->action) + "," + num(p->actor) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<MovementCompleted>(&event)) {
      out += "MoveCompleted(" + num(p->character) + "," + num(p->destination) +
             ")";
    } else if (const auto *p = std::get_if<MovementInterrupted>(&event)) {
      out += "MoveInterrupted(" + num(p->character) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<PlanCompleted>(&event)) {
      out += "PlanCompleted(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanFailed>(&event)) {
      out += "PlanFailed(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<ObjectiveAbandoned>(&event)) {
      out += "ObjAbandoned(" + num(p->objective) + "," + num(p->owner) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

/// The action-execution standing world: the chain A—B—C (doors closed after
/// compile) plus an isolated room D, the blueprint compiled, the knowledge
/// and action-execution systems installed, three characters spawned (the
/// pursuing agent in A; `other` and the follow `quarry` in B).
struct ExecutorWorld {
  SimHarness harness;
  RoomId a;
  RoomId b;
  RoomId c;
  RoomId isolated;
  AgentDefinitionId guard;
  CharacterId agent;   // the pursuing agent (in A)
  CharacterId other;   // a second character (in B)
  CharacterId quarry;  // the follow target (in B)
  bool systemsOn = false;

  ExecutorWorld() : harness(kActionExecutionSeed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    c = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    isolated = addRoom(world, roomSquare(40.0f, 0.0f), "D");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(b, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // The belief path and the executor's bus handlers, installed before the
    // first resolve (the once-before-first-resolve precondition).
    installKnowledge(world);
    installActionExecutor(world);
    guard = addDefinition(world);
    agent = spawnGuard(world, guard, a, {3.0f, 5.0f});
    other = spawnGuard(world, guard, b, {13.0f, 5.0f});
    quarry = spawnGuard(world, guard, b, {15.0f, 5.0f});
    settle(); // flush the spawns' events: a clean baseline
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

  /// Deliver every pending event, then expose the recorded log.
  const EventRecorder &delivered() noexcept {
    resolveAll();
    return harness.recorder();
  }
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

  /// Register the movement + action systems (once) so the harness steps run
  /// a real turn: movement consumes its budget, then the executor acts.
  void enableSimulation() {
    if (!systemsOn) {
      harness.scheduler().addSystem(updateMovement);
      harness.scheduler().addSystem(updateActions);
      systemsOn = true;
    }
  }

  /// The agent's live room (the +kInRoom resolution point's observable).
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

  /// The live status of the A—B door (the resolution point's observable).
  std::optional<DoorStatus> doorAB() const {
    return world().environment().doorStatus(a, 1, 0.5f);
  }

  /// The held objective's progress (the D13 write's observable).
  float progress(ObjectiveId id) const {
    const ObjectiveEntry *entry = objectives().find(world(), id);
    REQUIRE(entry != nullptr);
    return entry->instance.progress;
  }
};

// ---------------------------------------------------------------------------
// 1. Lifecycle order (timed kinds)
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: a timed kind starts at commit, runs out its "
          "duration, and completes at the resolution instant",
          "[action-execution]") {
  ExecutorWorld fx;
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);

  // kWait: no world effect, the pure duration sink.
  fx.engageManual(obj, fx.agent, {fx.mkStep(ActionKind::kWait, NoParameter{})});
  fx.settle();

  updateActions(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u);
  REQUIRE(fx.recorder().ofType<ActionCompleted>().empty());
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  // Still running before the duration elapses (a second tick at the same
  // instant consumes nothing).
  updateActions(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionCompleted>().empty());
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  // The resolution instant: elapsed >= duration completes it.
  REQUIRE(fx.world().advance(SimDuration{1}) == Status::kOk);
  updateActions(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionCompleted>().size() == 1u);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
  // The single-step plan completed; progress reached 1.0.
  REQUIRE(fx.recorder().ofType<PlanCompleted>().size() == 1u);
  REQUIRE(fx.progress(obj) == 1.0f);
}

TEST_CASE("ActionExecution: kOpenDoor flips the door only at its completion "
          "instant (the resolution point)",
          "[action-execution]") {
  ExecutorWorld fx;
  REQUIRE(fx.doorAB().has_value());
  REQUIRE(*fx.doorAB() == DoorStatus::kClosed);

  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  const DoorRef ab{fx.a, 1, 0.5f};
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{ab})});
  fx.settle();

  updateActions(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u);
  REQUIRE(*fx.doorAB() == DoorStatus::kClosed); // Not yet — the start commits
                                                // no world effect.

  REQUIRE(fx.world().advance(SimDuration{1}) == Status::kOk);
  updateActions(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionCompleted>().size() == 1u);
  REQUIRE(*fx.doorAB() == DoorStatus::kOpen); // Flipped at completion.
}

// ---------------------------------------------------------------------------
// 2. Preconditions at start
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: a failed precondition fails the step closed "
          "before any action runs",
          "[action-execution]") {
  ExecutorWorld fx;
  // The start pipeline's satisfaction skip runs first (D5): a door kind's
  // door-state precondition is guarded by it (a blocked door is already
  // "done" for kCloseDoor; a passable door already "done" for kOpenDoor),
  // so the precondition that genuinely fails at start is \c kAtDoor — the
  // agent is not at the door. Here the agent is in A and the step targets
  // the B—C door: kAtDoor (the door is not one of A's) fails closed.
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.c},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  const DoorRef bc{fx.b, 1, 0.5f};
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{bc})});
  fx.settle();

  updateActions(fx.world());
  fx.resolveAll();

  const std::vector<ActionFailed> failed = fx.recorder().ofType<ActionFailed>();
  REQUIRE(failed.size() == 1u);
  REQUIRE(failed[0].actor == fx.agent);
  REQUIRE(failed[0].reason == ActionFailureReason::kPreconditionFailed);
  // The failure bridges to the plan (kExecutionFailed).
  REQUIRE(fx.recorder().ofType<PlanFailed>().size() == 1u);
  // No action ran: no record, no door state change.
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
  REQUIRE(fx.world().environment()
              .doorStatus(fx.b, 1, 0.5f)
              .has_value());
  REQUIRE(*fx.world().environment().doorStatus(fx.b, 1, 0.5f) ==
          DoorStatus::kClosed); // The failed action changed nothing.
  REQUIRE(fx.recorder().ofType<ActionStarted>().empty());
  REQUIRE(fx.recorder().ofType<ActionCompleted>().empty());
}

// ---------------------------------------------------------------------------
// 3. Satisfaction skip
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: an already-true goal skips the step with no "
          "action events and the plan proceeds",
          "[action-execution]") {
  // The executor pursues the primary objective only (D3), so each skip
  // scenario gets its own world — a second objective on the same agent
  // would land in a secondary slot the executor never reads.

  // (a) kOpenDoor on an already-passable door.
  {
    ExecutorWorld fx;
    REQUIRE(fx.world().environment().openDoor(fx.a, 1, 0.5f) == Status::kOk);
    const ObjectiveId openObj = fx.insert(ObjectiveType::kMoveToLocation,
                                          RoomTarget{fx.b},
                                          ObjectivePersistence::kPersistent,
                                          fx.agent);
    const DoorRef ab{fx.a, 1, 0.5f};
    fx.engageManual(openObj, fx.agent,
                    {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{ab})});
    fx.settle();

    updateActions(fx.world());
    fx.resolveAll();
    // Skipped: no action events, the plan consumed the step and completed.
    REQUIRE(fx.recorder().ofType<ActionStarted>().empty());
    REQUIRE(fx.recorder().ofType<ActionCompleted>().empty());
    REQUIRE(fx.recorder().ofType<PlanCompleted>().size() == 1u);
    REQUIRE(fx.progress(openObj) == 1.0f);
  }

  // (b) kMove to the room the agent already occupies.
  {
    ExecutorWorld fx;
    const ObjectiveId stayObj = fx.insert(ObjectiveType::kMoveToLocation,
                                          RoomTarget{fx.a},
                                          ObjectivePersistence::kPersistent,
                                          fx.agent);
    fx.engageManual(stayObj, fx.agent,
                    {fx.mkStep(ActionKind::kMove, RoomParameter{fx.a})});
    fx.settle();

    updateActions(fx.world());
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ActionStarted>().empty());
    REQUIRE(fx.recorder().ofType<ActionCompleted>().empty());
    REQUIRE(fx.recorder().ofType<PlanCompleted>().size() == 1u);
  }

  // (c) kStop while not moving.
  {
    ExecutorWorld fx;
    const ObjectiveId stopObj = fx.insert(ObjectiveType::kMoveToLocation,
                                          RoomTarget{fx.b},
                                          ObjectivePersistence::kPersistent,
                                          fx.agent);
    fx.engageManual(stopObj, fx.agent,
                    {fx.mkStep(ActionKind::kStop, NoParameter{})});
    fx.settle();

    updateActions(fx.world());
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ActionStarted>().empty());
    REQUIRE(fx.recorder().ofType<ActionCompleted>().empty());
    REQUIRE(fx.recorder().ofType<PlanCompleted>().size() == 1u);
  }
}

// ---------------------------------------------------------------------------
// 4. The broken-door edge
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: the broken-door edge — preconditions hold at "
          "start, the validated transition rejects at completion",
          "[action-execution]") {
  ExecutorWorld fx;
  // Break the A—B door (index 0 — the first door authored). A broken door
  // is passable, so kCloseDoor's precondition holds at start; the validated
  // transition rejects it at completion.
  setDoorStatus(fx.world().environment(), 0, DoorStatus::kBroken);
  REQUIRE(*fx.doorAB() == DoorStatus::kBroken);

  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  const DoorRef ab{fx.a, 1, 0.5f};
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kCloseDoor, DoorParameter{ab})});
  fx.settle();

  updateActions(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u); // Started.

  // The completion instant: closeDoor rejects a broken door.
  REQUIRE(fx.world().advance(SimDuration{1}) == Status::kOk);
  updateActions(fx.world());
  fx.resolveAll();

  const std::vector<ActionFailed> failed = fx.recorder().ofType<ActionFailed>();
  REQUIRE(failed.size() == 1u);
  REQUIRE(failed[0].reason == ActionFailureReason::kDoorTransitionRejected);
  REQUIRE(fx.recorder().ofType<PlanFailed>().size() == 1u);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
  REQUIRE(*fx.doorAB() == DoorStatus::kBroken); // Unchanged.
}

// ---------------------------------------------------------------------------
// 5. kMove end-to-end (real movement)
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: kMove routes under live door state, runs through "
          "the movement system, and completes at arrival",
          "[action-execution]") {
  ExecutorWorld fx;
  fx.enableSimulation();
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
  fx.settle();

  // One turn: the executor starts the move (the +kMoving resolution point),
  // the movement system commits the plan.
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u);
  REQUIRE(fx.agentMovement() == MovementStatus::kMoving);

  // Run the turn budget out: the agent crosses the (closed, auto-opened)
  // door and arrives in B; the executor consumes the arrival stamp.
  REQUIRE(fx.harness.runSteps(40) == Status::kOk);
  fx.resolveAll();

  REQUIRE(fx.agentRoom() == fx.b); // The +kInRoom resolution point.
  REQUIRE(fx.agentMovement() == MovementStatus::kIdle);
  REQUIRE(fx.recorder().ofType<ActionCompleted>().size() == 1u);
  REQUIRE(fx.recorder().ofType<PlanCompleted>().size() == 1u);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
  REQUIRE(fx.progress(obj) == 1.0f);

  // The ordering pin: ActionCompleted precedes PlanCompleted.
  const std::string stream = renderLifecycle(fx.delivered());
  const std::size_t completed = stream.find("Completed(");
  const std::size_t planCompleted = stream.find("PlanCompleted(");
  REQUIRE(completed != std::string::npos);
  REQUIRE(planCompleted != std::string::npos);
  REQUIRE(completed < planCompleted);
}

// ---------------------------------------------------------------------------
// 6. Multi-step through a closed door
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: a two-step plan (open door + move) completes "
          "end to end — the executor-level SIM-028 scenario",
          "[action-execution]") {
  ExecutorWorld fx;
  fx.enableSimulation();
  REQUIRE(*fx.doorAB() == DoorStatus::kClosed);

  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  const DoorRef ab{fx.a, 1, 0.5f};
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{ab}),
                   fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
  fx.settle();

  // The door opens at its completion; the move then crosses the open door.
  REQUIRE(fx.harness.runSteps(60) == Status::kOk);
  fx.resolveAll();

  REQUIRE(*fx.doorAB() == DoorStatus::kOpen); // Opened by step 1.
  REQUIRE(fx.agentRoom() == fx.b);            // Crossed by step 2.
  REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 2u);
  REQUIRE(fx.recorder().ofType<ActionCompleted>().size() == 2u);
  REQUIRE(fx.recorder().ofType<PlanCompleted>().size() == 1u);
  REQUIRE(fx.progress(obj) == 1.0f);
}

// ---------------------------------------------------------------------------
// 7. kStop
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: kStop is instantaneous — the event trio in queue "
          "order, then the plan advances",
          "[action-execution]") {
  ExecutorWorld fx;
  // Start a movement directly (the order channel's posture): the agent is
  // moving, so kStop's precondition (kMoving) holds and its satisfaction
  // ("not moving") does not skip.
  std::vector<NavigationEdge> route;
  std::vector<RoomId> path;
  REQUIRE(fx.world().environment().findPath(fx.a, fx.b, path, route) ==
          PathResult::kOk);
  REQUIRE(startMovement(fx.world(), fx.agent, route) == Status::kOk);
  REQUIRE(fx.agentMovement() == MovementStatus::kMoving);
  fx.settle(); // Drop the supersede/spawn noise: measure only the kStop trio.

  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent, {fx.mkStep(ActionKind::kStop, NoParameter{})});
  fx.settle();

  updateActions(fx.world());
  fx.resolveAll();

  // The trio, in queue order, and the plan advanced.
  const std::string stream = renderLifecycle(fx.delivered());
  const std::string expected =
      "Started(" + std::to_string(actionIdOf(fx.world(), ActionKind::kStop).raw()) +
      "," + std::to_string(fx.agent.raw()) + ")"
      "MoveInterrupted(" + std::to_string(fx.agent.raw()) + "," +
      std::to_string(static_cast<int>(MovementInterruptReason::kCancelled)) +
      ")"
      "Completed(" + std::to_string(actionIdOf(fx.world(), ActionKind::kStop).raw()) +
      "," + std::to_string(fx.agent.raw()) + ")"
      "PlanCompleted(" + std::to_string(obj.raw()) + "," +
      std::to_string(fx.agent.raw()) + ")";
  REQUIRE(stream == expected);
  REQUIRE(fx.agentMovement() == MovementStatus::kIdle);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
}

// ---------------------------------------------------------------------------
// 8. kFollow
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: kFollow with an unknown target fails the "
          "kKnowsAgent precondition",
          "[action-execution]") {
  ExecutorWorld fx;
  // No belief seeded: the agent does not know the quarry → kKnowsAgent
  // fails at start, the step fails closed before any movement.
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kFollow, EntityTarget{fx.quarry},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kFollow, EntityParameter{fx.quarry})});
  fx.settle();

  updateActions(fx.world());
  fx.resolveAll();
  const std::vector<ActionFailed> failed = fx.recorder().ofType<ActionFailed>();
  REQUIRE(failed.size() == 1u);
  REQUIRE(failed[0].reason == ActionFailureReason::kPreconditionFailed);
  REQUIRE(fx.recorder().ofType<ActionStarted>().empty());
  REQUIRE(fx.agentMovement() == MovementStatus::kIdle);
}

TEST_CASE("ActionExecution: kFollow routes to the target's known room and "
          "moves (the minimal follow, D12)",
          "[action-execution]") {
  ExecutorWorld fx;
  fx.enableSimulation();
  // Seed the belief: the agent knows the quarry is in B. The follow routes
  // to that known room (the agent is in A, so it moves).
  seedBelief(fx.world(), fx.agent, fx.quarry, fx.b, {15.0f, 5.0f});
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kFollow, EntityTarget{fx.quarry},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kFollow, EntityParameter{fx.quarry})});
  fx.settle();

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u);
  REQUIRE(fx.agentMovement() == MovementStatus::kMoving);
}

// ---------------------------------------------------------------------------
// 9. The interruption matrix
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: a plan interrupted mid-kWait interrupts the "
          "action (the interruptible policy)",
          "[action-execution]") {
  ExecutorWorld fx;
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kWait, NoParameter{})});
  fx.settle();
  updateActions(fx.world()); // Start the kWait.
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  REQUIRE(fx.plans().interruptPlan(fx.world(), obj,
                                   PlanInterruptReason::kExplicit) ==
          PlanInterruptResult::kInterrupted);
  updateActions(fx.world()); // The interruptible action yields.
  fx.resolveAll();
  const std::vector<ActionInterrupted> interrupted =
      fx.recorder().ofType<ActionInterrupted>();
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == ActionInterruptReason::kPlanInterrupted);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
  // The plan is interrupted, its index preserved; the objective untouched.
  const ManagedPlan *plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kInterrupted);
  REQUIRE(plan->currentStep == 0);
  REQUIRE(fx.objectives().find(fx.world(), obj) != nullptr);
}

TEST_CASE("ActionExecution: an uninterruptible door op runs to completion "
          "under an interrupted plan; resume skips and proceeds (D10)",
          "[action-execution]") {
  ExecutorWorld fx;
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.c},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  const DoorRef ab{fx.a, 1, 0.5f};
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{ab}),
                   fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
  fx.settle();
  updateActions(fx.world()); // Start the kOpenDoor (uninterruptible).
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  REQUIRE(fx.plans().interruptPlan(fx.world(), obj,
                                   PlanInterruptReason::kExplicit) ==
          PlanInterruptResult::kInterrupted);
  REQUIRE(fx.world().advance(SimDuration{1}) == Status::kOk);
  updateActions(fx.world()); // Uninterruptible: runs to completion.
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionCompleted>().size() == 1u);
  REQUIRE(fx.recorder().ofType<ActionInterrupted>().empty());
  REQUIRE(*fx.doorAB() == DoorStatus::kOpen); // The op's effect landed.
  // The index is preserved (advanceStep guards to kEngaged, no-ops).
  const ManagedPlan *plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->currentStep == 0);

  // Resume: the plan re-engages at the preserved index; the door op is now
  // satisfied (the door is open) → skip → the plan proceeds.
  REQUIRE(fx.plans().resumePlan(fx.world(), obj) == PlanResumeResult::kResumed);
  fx.settle();
  updateActions(fx.world()); // Satisfaction skip consumes step 0.
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionStarted>().empty()); // Skipped.
  const ManagedPlan *resumed = fx.plans().find(fx.world(), obj);
  REQUIRE(resumed != nullptr);
  REQUIRE(resumed->currentStep == 1); // Advanced past the skipped step.
}

// ---------------------------------------------------------------------------
// 10. The failure bridge (the persistence differential)
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: a failed action bridges to the plan; a transient "
          "objective is abandoned, a persistent one survives",
          "[action-execution]") {
  ExecutorWorld fx;

  // The failing step: kOpenDoor on the B—C door while the agent is in A —
  // kAtDoor fails (the door is not one of A's), so the action fails closed
  // before it starts. (kCloseDoor on a closed door would NOT fail — the
  // satisfaction skip treats a blocked door as already done.)
  const DoorRef bc{fx.b, 1, 0.5f};

  // Transient: ActionFailed → PlanFailed → ObjectiveAbandoned{kPlanFailed}.
  const ObjectiveId transientObj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.c},
                ObjectivePersistence::kTransient, fx.agent);
  fx.engageManual(transientObj, fx.agent,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{bc})});
  fx.settle();
  updateActions(fx.world()); // The precondition fails at start.
  fx.resolveAll();

  const std::string stream = renderLifecycle(fx.delivered());
  const std::size_t failed = stream.find("Failed(");
  const std::size_t planFailed = stream.find("PlanFailed(");
  const std::size_t abandoned = stream.find("ObjAbandoned(");
  REQUIRE(failed != std::string::npos);
  REQUIRE(planFailed != std::string::npos);
  REQUIRE(abandoned != std::string::npos);
  REQUIRE(failed < planFailed);
  REQUIRE(planFailed < abandoned);
  REQUIRE(fx.objectives().find(fx.world(), transientObj) == nullptr);

  // Persistent: survives kFailed, the holding stays, the plan is
  // reconsiderable.
  const ObjectiveId persistentObj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.c},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.engageManual(persistentObj, fx.agent,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{bc})});
  fx.settle();
  updateActions(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionFailed>().size() == 1u);
  REQUIRE(fx.recorder().ofType<PlanFailed>().size() == 1u);
  REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().empty());
  REQUIRE(fx.objectives().find(fx.world(), persistentObj) != nullptr);
  const ManagedPlan *failedPlan = fx.plans().find(fx.world(), persistentObj);
  REQUIRE(failedPlan != nullptr);
  REQUIRE(failedPlan->state == PlanState::kFailed);
}

// ---------------------------------------------------------------------------
// 11. External takeover
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: an external startMovement supersedes a running "
          "kMove — the action is cancelled, the plan untouched",
          "[action-execution]") {
  ExecutorWorld fx;
  fx.enableSimulation();
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
  fx.settle();

  REQUIRE(fx.harness.runSteps(1) == Status::kOk); // The kMove starts.
  REQUIRE(fx.agentMovement() == MovementStatus::kMoving);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  // An external takeover: another startMovement supersedes the run.
  std::vector<NavigationEdge> route;
  std::vector<RoomId> path;
  REQUIRE(fx.world().environment().findPath(fx.a, fx.b, path, route) ==
          PathResult::kOk);
  REQUIRE(startMovement(fx.world(), fx.agent, route) == Status::kOk);
  fx.resolveAll(); // The supersede stamp lands.

  updateActions(fx.world()); // The cancelled movement is consumed.
  fx.resolveAll();
  const std::vector<ActionInterrupted> interrupted =
      fx.recorder().ofType<ActionInterrupted>();
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == ActionInterruptReason::kCancelled);
  // The plan is untouched (still engaged at step 0 — a takeover is not a
  // plan-level fault).
  const ManagedPlan *plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kEngaged);
  REQUIRE(plan->currentStep == 0);
  REQUIRE(fx.recorder().ofType<PlanFailed>().empty());
}

// ---------------------------------------------------------------------------
// 12. Objective ends mid-execution
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: an objective abandoned mid-kWait clears the "
          "record with kObjectiveEnded and no plan-layer event",
          "[action-execution]") {
  ExecutorWorld fx;
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kWait, NoParameter{})});
  fx.settle();
  updateActions(fx.world()); // Start the kWait.
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  // The holder ends the objective: the holding (and with it the plan's
  // visibility) is gone.
  REQUIRE(fx.objectives().abandonObjective(
              fx.world(), obj, ObjectiveAbandonReason::kExplicit) ==
          ObjectiveHoldResult::kApplied);
  fx.settle(); // Drop the abandon's own events.

  updateActions(fx.world()); // The executor sees the plan gone.
  fx.resolveAll();
  const std::vector<ActionInterrupted> interrupted =
      fx.recorder().ofType<ActionInterrupted>();
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == ActionInterruptReason::kObjectiveEnded);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
  // No plan-layer event from the executor (the discard is the caller's).
  REQUIRE(fx.recorder().ofType<PlanFailed>().empty());
  REQUIRE(fx.recorder().ofType<PlanCompleted>().empty());
}

// ---------------------------------------------------------------------------
// 13. Replan under execution
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: a replan mid-kMove interrupts with kPlanReplaced",
          "[action-execution]") {
  ExecutorWorld fx;
  fx.enableSimulation();

  // Interruptible: replan mid-kMove.
  const ObjectiveId moveObj = fx.insert(ObjectiveType::kMoveToLocation,
                                        RoomTarget{fx.b},
                                        ObjectivePersistence::kPersistent,
                                        fx.agent);
  fx.engageManual(moveObj, fx.agent,
                  {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
  fx.settle();
  REQUIRE(fx.harness.runSteps(1) == Status::kOk); // The kMove starts.
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  // The replan replaces the plan (PlanReplanned stamps the record).
  REQUIRE(fx.plans().replan(fx.world(), moveObj) ==
          PlanReplanResult::kReplanned);
  fx.resolveAll();
  updateActions(fx.world());
  fx.resolveAll();
  const std::vector<ActionInterrupted> interrupted =
      fx.recorder().ofType<ActionInterrupted>();
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == ActionInterruptReason::kPlanReplaced);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
}

TEST_CASE("ActionExecution: a replan under an uninterruptible door op lets the "
          "op complete without advancing the plan (D10)",
          "[action-execution]") {
  ExecutorWorld fx; // Isolated: only `other` carries an objective here.
  const ObjectiveId doorObj = fx.insert(ObjectiveType::kMoveToLocation,
                                        RoomTarget{fx.c},
                                        ObjectivePersistence::kPersistent,
                                        fx.other);
  const DoorRef ab{fx.a, 1, 0.5f};
  fx.engageManual(doorObj, fx.other,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{ab})});
  fx.settle();
  updateActions(fx.world()); // `other` starts the kOpenDoor.
  fx.resolveAll();
  REQUIRE(fx.world().executions().find(fx.world(), fx.other) != nullptr);

  REQUIRE(fx.plans().replan(fx.world(), doorObj) ==
          PlanReplanResult::kReplanned);
  fx.resolveAll();
  REQUIRE(fx.world().advance(SimDuration{1}) == Status::kOk);
  updateActions(fx.world()); // The door op runs to completion.
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionCompleted>().size() == 1u);
  REQUIRE(fx.recorder().ofType<ActionInterrupted>().empty());
  REQUIRE(fx.world().executions().find(fx.world(), fx.other) == nullptr);
  // The replacement plan is the live one (the completed op did not advance
  // it — the index is untouched).
  const ManagedPlan *plan = fx.plans().find(fx.world(), doorObj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->currentStep == 0);
}

// ---------------------------------------------------------------------------
// 14. Progress writes (D13)
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: progress tracks consumed steps, reaches 1.0 on "
          "completion, and auto-completes nothing",
          "[action-execution]") {
  ExecutorWorld fx;
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  // A two-step plan: wait + wait. Progress 0 → 0.5 → 1.0.
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kWait, NoParameter{}),
                   fx.mkStep(ActionKind::kWait, NoParameter{})});
  fx.settle();
  REQUIRE(fx.progress(obj) == 0.0f);

  // Step 0 starts and completes.
  updateActions(fx.world());
  REQUIRE(fx.world().advance(SimDuration{1}) == Status::kOk);
  updateActions(fx.world()); // Completes step 0 → advanceStep → 1/2.
  REQUIRE(fx.progress(obj) == 0.5f);

  // Step 1 starts and completes.
  updateActions(fx.world());
  REQUIRE(fx.world().advance(SimDuration{1}) == Status::kOk);
  updateActions(fx.world()); // Completes step 1 → advanceStep → 2/2 = 1.0.
  REQUIRE(fx.progress(obj) == 1.0f);

  // Reaching 1.0 auto-completes nothing: the objective's status is untouched.
  const ObjectiveEntry *entry = fx.objectives().find(fx.world(), obj);
  REQUIRE(entry != nullptr);
  REQUIRE(entry->instance.status == ObjectiveStatus::kActive);
  REQUIRE(fx.recorder().ofType<ObjectiveCompleted>().empty());
}

// ---------------------------------------------------------------------------
// 15. Determinism (the twin-world pin)
// ---------------------------------------------------------------------------

/// \brief One self-contained run of a fixed operation journal.
///
/// Builds a two-room world, engages a two-step plan (wait + open door), and
/// drives the executor through a fixed journal of update/advance ticks.
/// Returns the rendered lifecycle event stream and a state fingerprint —
/// the two things a deterministic run must reproduce exactly.
struct JournalRun {
  std::string events;
  std::string state;
};

JournalRun runDeterminismJournal(std::uint64_t seed) {
  SimHarness harness(seed);
  WorldState &world = harness.world();
  const RoomId ra = addRoom(world, roomSquare(0.0f, 0.0f), "A");
  const RoomId rb = addRoom(world, roomSquare(10.0f, 0.0f), "B");
  REQUIRE(world.blueprint().addDoor(ra, 1, 0.5f, 1.0f) == Status::kOk);
  world.environment().compile(world.blueprint());
  installKnowledge(world);
  installActionExecutor(world);
  const AgentDefinitionId def = addDefinition(world);
  const CharacterId who = spawnGuard(world, def, ra, {3.0f, 5.0f});

  ObjectiveId id;
  REQUIRE(world.objectives().insertObjective(
              world, who, defOf(ObjectiveType::kMoveToLocation), RoomTarget{rb},
              ObjectiveSource::kPlayer, 1.0f, id) ==
          ObjectiveInsertResult::kInserted);
  Plan plan;
  plan.objective = id;
  plan.steps = {
      PlannedAction{actionIdOf(world, ActionKind::kWait), NoParameter{}, 1.0f},
      PlannedAction{actionIdOf(world, ActionKind::kOpenDoor),
                    DoorParameter{DoorRef{ra, 1, 0.5f}},
                    1.0f},
  };
  REQUIRE(world.plans().engage(world, who, plan) == PlanEngageResult::kEngaged);
  world.events().resolve(world);
  harness.recorder().clear(); // A clean baseline: measure only the journal.

  // The journal: alternate executor ticks and one-second advances through
  // both steps (start wait, complete wait, start open, complete open).
  for (int i = 0; i < 4; ++i) {
    updateActions(world);
    REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
  }
  updateActions(world);
  world.events().resolve(world);

  JournalRun out;
  out.events = renderLifecycle(harness.recorder());
  const CharacterState *cs = findCharacter(world, who);
  const ObjectiveEntry *entry = world.objectives().find(world, id);
  REQUIRE(cs != nullptr);
  REQUIRE(entry != nullptr);
  out.state = "room=" + std::to_string(cs->agent.room.raw()) +
              ";progress=" + std::to_string(entry->instance.progress) +
              ";step=" +
              std::to_string(static_cast<int>(world.plans().find(world, id)
                                                  ->currentStep));
  return out;
}

TEST_CASE("ActionExecution: identical setup and operations yield an "
          "identical event stream and state",
          "[action-execution]") {
  const JournalRun first = runDeterminismJournal(kActionExecutionSeed);
  const JournalRun second = runDeterminismJournal(kActionExecutionSeed);
  REQUIRE(first.events == second.events);
  REQUIRE(first.state == second.state);
  REQUIRE_FALSE(first.events.empty());
  // The journal actually ran the two-step plan to completion.
  REQUIRE(first.state.find("progress=1.000000") != std::string::npos);
}

// ---------------------------------------------------------------------------
// 16. Review-round pins (SIM-027 code review + adversarial bug hunt)
//
// These close the coverage gaps the review/bug-hunt round surfaced: the
// caller-facing interrupt control (the matrix's interrupt row), the dead-owner
// sweep, the movement give-up failure bridge, the supersede/arrival stamp
// collision (the first-stamp-wins guard), the §3.8 restart edge, and the
// empty-plan progress write.
// ---------------------------------------------------------------------------

TEST_CASE("ActionExecution: interruptAction is the caller-facing control — "
          "kInterrupted, kNoAction and kUnknownCharacter, D9 movement intact",
          "[action-execution]") {
  ExecutorWorld fx;
  fx.enableSimulation();
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
  fx.settle();
  REQUIRE(fx.harness.runSteps(1) == Status::kOk); // The kMove starts.
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  // kInterrupted: an interruptible (delegated) action.
  REQUIRE(fx.world().executions().interruptAction(fx.world(), fx.agent) ==
          ActionInterruptResult::kInterrupted);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
  fx.resolveAll();
  const std::vector<ActionInterrupted> interrupted =
      fx.recorder().ofType<ActionInterrupted>();
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == ActionInterruptReason::kExplicit);
  // D9: the physical movement is NOT cancelled — it runs to its natural end.
  REQUIRE(fx.agentMovement() == MovementStatus::kMoving);
  // The plan is untouched (the caller composes the plan-level response).
  const ManagedPlan *plan = fx.plans().find(fx.world(), obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kEngaged);

  // kNoAction: the record is gone (a second interrupt finds nothing).
  REQUIRE(fx.world().executions().interruptAction(fx.world(), fx.agent) ==
          ActionInterruptResult::kNoAction);

  // kUnknownCharacter: a token that resolves to no character.
  REQUIRE(fx.world().executions().interruptAction(fx.world(), CharacterId{}) ==
          ActionInterruptResult::kUnknownCharacter);

  // The rejections change nothing and publish nothing: the single reasoned
  // interrupt above is the only one.
  REQUIRE(fx.recorder().ofType<ActionInterrupted>().size() == 1u);
}

TEST_CASE("ActionExecution: interruptAction refuses an uninterruptible door "
          "op — kWrongPolicy, the record stands, nothing is published",
          "[action-execution]") {
  ExecutorWorld fx; // Isolated: only `other` carries an objective here.
  const ObjectiveId doorObj = fx.insert(ObjectiveType::kMoveToLocation,
                                        RoomTarget{fx.c},
                                        ObjectivePersistence::kPersistent,
                                        fx.other);
  const DoorRef ab{fx.a, 1, 0.5f};
  fx.engageManual(doorObj, fx.other,
                  {fx.mkStep(ActionKind::kOpenDoor, DoorParameter{ab})});
  fx.settle();
  updateActions(fx.world()); // `other` starts the kOpenDoor.
  fx.resolveAll();
  REQUIRE(fx.world().executions().find(fx.world(), fx.other) != nullptr);

  // kWrongPolicy: committed once begun — the rejection changes nothing and
  // publishes nothing.
  REQUIRE(fx.world().executions().interruptAction(fx.world(), fx.other) ==
          ActionInterruptResult::kWrongPolicy);
  REQUIRE(fx.world().executions().find(fx.world(), fx.other) != nullptr);
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionInterrupted>().empty());
}

TEST_CASE("ActionExecution: a dead owner's record is swept through the "
          "reasoned path (kObjectiveEnded), never silently",
          "[action-execution]") {
  ExecutorWorld fx;
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kWait, NoParameter{})});
  fx.settle();
  updateActions(fx.world()); // Start the kWait.
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  // The owner dies: destroying the entity strips the CharacterState, so
  // findCharacter no longer resolves the token.
  REQUIRE(fx.world().entities().destroy(fx.agent) == Status::kOk);
  fx.settle(); // Drop the EntityDestroyed event.

  updateActions(fx.world()); // The sweep clears the record, reasoned.
  fx.resolveAll();
  const std::vector<ActionInterrupted> interrupted =
      fx.recorder().ofType<ActionInterrupted>();
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == ActionInterruptReason::kObjectiveEnded);
  // The record is invisible (the dead-owner filter and the sweep agree).
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
  // No plan-layer event from the executor (the sweep is action-layer only).
  REQUIRE(fx.recorder().ofType<PlanFailed>().empty());
  REQUIRE(fx.recorder().ofType<PlanCompleted>().empty());
}

TEST_CASE("ActionExecution: a supersede and a same-window arrival collide — "
          "first stamp wins (kCancelled, not a false completion)",
          "[action-execution]") {
  ExecutorWorld fx;
  fx.enableSimulation();
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
  fx.settle();
  REQUIRE(fx.harness.runSteps(1) == Status::kOk); // The kMove starts.
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  // The collision window (bug hunt #1): an external supersede lands, and the
  // replacement movement's terminal lands in the same resolve window. The
  // movement system publishes the old movement's terminal before the new
  // plan's events (movement.hpp R6), so the supersede stamps first; the
  // first-stamp-wins guard then refuses the later arrival (it belongs to a
  // different movement).
  fx.world().events().publish(
      MovementInterrupted{fx.agent, MovementInterruptReason::kSuperseded});
  fx.world().events().publish(MovementCompleted{fx.agent, fx.b});
  fx.resolveAll(); // Both stamps attempted; the first (the ending) wins.

  updateActions(fx.world()); // consume: ended(kSuperseded) → kCancelled.
  fx.resolveAll();
  const std::vector<ActionInterrupted> interrupted =
      fx.recorder().ofType<ActionInterrupted>();
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == ActionInterruptReason::kCancelled);
  // Not a false completion: the arrival belonged to a different movement.
  REQUIRE(fx.recorder().ofType<ActionCompleted>().empty());
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
}

TEST_CASE("ActionExecution: a mid-flight movement give-up fails the step and "
          "bridges to the plan (ActionFailed → PlanFailed)",
          "[action-execution]") {
  ExecutorWorld fx;
  fx.enableSimulation();
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
  fx.settle();
  REQUIRE(fx.harness.runSteps(1) == Status::kOk); // The kMove starts.

  // The movement gives up mid-flight (the route broke and the replan failed):
  // the terminal event carries kNoRoute.
  fx.world().events().publish(
      MovementInterrupted{fx.agent, MovementInterruptReason::kNoRoute});
  fx.resolveAll();

  updateActions(fx.world()); // consume: ended(kNoRoute) → failure + bridge.
  fx.resolveAll();
  const std::vector<ActionFailed> failed = fx.recorder().ofType<ActionFailed>();
  REQUIRE(failed.size() == 1u);
  REQUIRE(failed[0].reason == ActionFailureReason::kMovementInterrupted);
  // The bridge: the plan fails (cause before effect — ActionFailed first).
  REQUIRE(fx.recorder().ofType<PlanFailed>().size() == 1u);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
}

TEST_CASE("ActionExecution: after an external takeover the plan's pursuit "
          "wins — the action restarts (§3.8) and the agent still arrives",
          "[action-execution]") {
  ExecutorWorld fx;
  fx.enableSimulation();
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.b},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
  fx.settle();
  REQUIRE(fx.harness.runSteps(1) == Status::kOk); // The kMove starts.

  // An external takeover supersedes the run: the action is cancelled
  // (kCancelled) and the plan is untouched (a takeover is not a plan fault).
  std::vector<NavigationEdge> route;
  std::vector<RoomId> path;
  REQUIRE(fx.world().environment().findPath(fx.a, fx.b, path, route) ==
          PathResult::kOk);
  REQUIRE(startMovement(fx.world(), fx.agent, route) == Status::kOk);
  fx.resolveAll(); // The supersede stamp lands.
  updateActions(fx.world()); // The cancelled movement is consumed.
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ActionInterrupted>().size() == 1u);
  const ManagedPlan *afterTakeover = fx.plans().find(fx.world(), obj);
  REQUIRE(afterTakeover != nullptr);
  REQUIRE(afterTakeover->state == PlanState::kEngaged);

  // §3.8's restart edge: the plan stays engaged, so the next turn's start
  // pipeline runs again and the action restarts.
  REQUIRE(fx.harness.runSteps(1) == Status::kOk); // The restart turn.
  REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 2u); // Restarted.
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);

  // The plan's pursuit wins: despite the restart's self-supersede churn (a
  // known stamp-attribution limitation — proposal §7.3, D9's no-ownership
  // ruling), the agent crosses to B and the plan completes.
  REQUIRE(fx.harness.runSteps(120) == Status::kOk);
  fx.resolveAll();
  REQUIRE(fx.agentRoom() == fx.b);
  REQUIRE(fx.recorder().ofType<PlanCompleted>().size() == 1u);
  REQUIRE(fx.progress(obj) == 1.0f);
}

TEST_CASE("ActionExecution: an empty plan completes at engage and carries "
          "progress 1.0 (D13)",
          "[action-execution]") {
  ExecutorWorld fx;
  // The goal (room A) is already satisfied, so the pursued plan is empty.
  const ObjectiveId obj = fx.insert(ObjectiveType::kMoveToLocation,
                                    RoomTarget{fx.a},
                                    ObjectivePersistence::kPersistent,
                                    fx.agent);
  fx.engageManual(obj, fx.agent, {}); // An empty plan (no steps).
  fx.settle(); // Drop the engage's own events (PlanCompleted at engage).

  // The first executor tick syncs the completed plan's progress to 1.0 (an
  // empty plan's 0/0 has no formula — the housekeeping writes it).
  updateActions(fx.world());
  fx.resolveAll();
  REQUIRE(fx.progress(obj) == 1.0f);
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) == nullptr);
}

} // namespace