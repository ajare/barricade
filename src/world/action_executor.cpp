// ---------------------------------------------------------------------------
// SIM-027: action execution — implementation.
//
// The executor's dispatch, the start pipeline, the interruption/cancellation/
// failure matrix, the event publication and the bus handlers. See
// action_executor.hpp for the public surface and the design contract,
// docs/proposals/sim-027-action-execution.md for the rationale (D1–D13) and
// docs/systems/action-execution.md for the high-level concept doc.
//
// Determinism: ascending token order; fixed check orders (first failure
// wins); ordered std::map storage; no RNG; no clock reads beyond the world's
// simulation time; handler stamps are order-independent; the one-turn
// visibility lag (D8) is uniform. The same setup plus the same operation
// journal yields identical state and an identical event stream.
//
// Include discipline (plan_manager.cpp's): the catalog (events.hpp) and the
// evaluation surface (predicate_eval.hpp) live here, not in the header;
// world_state.hpp is included for the accessor surface the systems reach
// through.
// ---------------------------------------------------------------------------

#include "barricade/world/action_executor.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/predicate_eval.hpp"
#include "barricade/world/threat.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <vector>

namespace barricade {

namespace {

// ---------------------------------------------------------------------------
// Enumeration (the objective_generation / movement precedent)
// ---------------------------------------------------------------------------

/// Every live agent as an \c AgentId, in ascending order (SIM-043: the
/// merged walk — characters and threats interleave by token, the
/// movement.md token-order argument extended to execution).
///
/// The SIM-012 determinism rule: entt's iteration order depends on the
/// create/destroy history, so every walk that could ever become observable
/// sorts explicitly. The two kind views merge: both kinds carry their
/// kind marker (\c CharacterState / \c ThreatState, spawn-attached), so
/// this walk cannot silently widen to an unmarked kind.
std::vector<AgentId> liveAgents(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  std::vector<AgentId> out;
  {
    auto view = registry.view<CharacterState>();
    for (const entt::entity entity : view) {
      out.push_back(AgentId(EntityRegistry::tokenFromEntt(entity).raw()));
    }
  }
  {
    auto view = registry.view<ThreatState>();
    for (const entt::entity entity : view) {
      out.push_back(AgentId(EntityRegistry::tokenFromEntt(entity).raw()));
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

// ---------------------------------------------------------------------------
// Kind-keyed lookups
// ---------------------------------------------------------------------------

/// True iff \c kind delegates its duration to the movement system (kMove,
/// kFollow — D7): the movement-outcome stamp decides, not the duration.
bool isDelegatedKind(ActionKind kind) noexcept {
  return kind == ActionKind::kMove || kind == ActionKind::kFollow;
}

/// The interruption policy of \c kind (SIM-024's table). The sentinel
/// (\c kCount) is not a real kind; the defensive answer is the permissive
/// one (a garbage record is interruptible — the safe direction for a
/// caller-facing control).
ActionInterruptionPolicy policyOf(ActionKind kind) noexcept {
  const std::size_t index = static_cast<std::size_t>(kind);
  if (index >= kActionKindCount) {
    return ActionInterruptionPolicy::kInterruptible;
  }
  return kActionInterruptionPolicies[index];
}

// ---------------------------------------------------------------------------
// The current step (D3, D5)
// ---------------------------------------------------------------------------

/// \brief An agent's resolved current step: the objective whose plan is
/// running, the step index, and the step (copied — the plan may be
/// re-fetched, the copy is what the start pipeline works on).
struct CurrentStep {
  ObjectiveId objective{};
  std::size_t stepIndex = 0;
  PlannedAction step;
};

/// \brief Resolve the agent's current step (D3).
///
/// The primary slot → \c kActive → the managed plan is \c kEngaged with
/// steps remaining. Everything else (no primary, suspended, no plan,
/// interrupted / failed / completed) resolves to no current step: the
/// agent does nothing this turn. Secondaries are never read (D3 — the
/// rule is structural).
std::optional<CurrentStep> resolveCurrentStep(const WorldState &world,
                                              AgentId agent) {
  const ObjectiveSet *set = world.objectives().findSet(world, agent);
  if (set == nullptr || !set->primary.has_value()) {
    return std::nullopt;
  }
  const ObjectiveInstance &instance = set->primary->instance;
  if (instance.status != ObjectiveStatus::kActive) {
    return std::nullopt;
  }
  const ManagedPlan *plan = world.plans().find(world, instance.id);
  if (plan == nullptr || plan->state != PlanState::kEngaged) {
    return std::nullopt;
  }
  if (plan->currentStep >= plan->plan.steps.size()) {
    return std::nullopt; // Completion condition: nothing left to pursue.
  }
  CurrentStep out;
  out.objective = instance.id;
  out.stepIndex = plan->currentStep;
  out.step = plan->plan.steps[plan->currentStep]; // Copy (the plan may move).
  return out;
}

// ---------------------------------------------------------------------------
// Satisfaction (D5 step 1, D7's table)
// ---------------------------------------------------------------------------

/// \brief Is the step's goal already true for this agent?
///
/// The per-kind satisfaction check (§3.6's table): a satisfied step is
/// skipped via \c advanceStep with **no action events** (nothing was run).
/// The door kinds require the door to resolve (a no-door address is neither
/// satisfied nor startable — the door-resolution step fails it closed). A
/// malformed parameter is not satisfied (the later steps fail it closed).
bool isSatisfied(const WorldState &world, AgentId agent,
                 const PlannedAction &step, ActionKind kind) {
  switch (kind) {
  case ActionKind::kMove: {
    const RoomParameter *param = std::get_if<RoomParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    // Agent-scoped (SIM-043): the room read is findAgent's — characters'
    // composed and threats' standalone AgentState alike.
    const AgentState *agentState = findAgent(world, agent);
    return agentState != nullptr && agentState->room == param->room;
  }
  case ActionKind::kOpenDoor: {
    const DoorParameter *param = std::get_if<DoorParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    const std::optional<DoorStatus> status = world.environment().doorStatus(
        param->door.room, param->door.edgeIndex, param->door.t);
    return status.has_value() && statusAllowsPassage(*status);
  }
  case ActionKind::kCloseDoor: {
    const DoorParameter *param = std::get_if<DoorParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    const std::optional<DoorStatus> status = world.environment().doorStatus(
        param->door.room, param->door.edgeIndex, param->door.t);
    return status.has_value() && !statusAllowsPassage(*status);
  }
  case ActionKind::kWait:
    return false; // Never satisfied — the timing sink.
  case ActionKind::kFollow: {
    const EntityParameter *param = std::get_if<EntityParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    // The target's known room (D12's minimal follow): already there = the
    // step's goal is true. An unknown target is not satisfied (the
    // kKnowsAgent precondition fails it closed).
    const KnownEntity *known =
        findKnownEntity(world, agent, param->entity);
    if (known == nullptr) {
      return false;
    }
    const AgentState *agentState = findAgent(world, agent);
    return agentState != nullptr && agentState->room == known->lastKnownRoom;
  }
  case ActionKind::kStop: {
    const MovementState *movement = findMovement(world, agent);
    return movement != nullptr && movement->status == MovementStatus::kIdle;
  }
  case ActionKind::kCount:
    break; // Sentinel: never a real kind.
  }
  return false;
}

// ---------------------------------------------------------------------------
// Route selection (D5 step 5, D12)
// ---------------------------------------------------------------------------

/// \brief Compute the delegated kind's route (the caller-side route selection
/// movement.hpp R5 names — the executor is the planned-move caller).
///
/// kMove routes to the parameter's room; kFollow routes to the target's
/// **known** room (D12's minimal follow — full tracking is SIM-028's). The
/// route is the edge list \c startMovement consumes (the door decisions
/// travel with it). False when the endpoints do not resolve or no route
/// exists (the caller fails the step \c kNoRoute).
bool computeRoute(const WorldState &world, AgentId agent,
                  const PlannedAction &step, ActionKind kind,
                  std::vector<NavigationEdge> &outRoute) {
  // Agent-scoped (SIM-043): the start room is findAgent's.
  const AgentState *agentState = findAgent(world, agent);
  if (agentState == nullptr) {
    return false;
  }
  const RoomId from = agentState->room;
  RoomId to;
  if (kind == ActionKind::kMove) {
    const RoomParameter *param = std::get_if<RoomParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    to = param->room;
  } else { // kFollow
    const EntityParameter *param = std::get_if<EntityParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    const KnownEntity *known =
        findKnownEntity(world, agent, param->entity);
    if (known == nullptr) {
      return false; // Unknown target: the kKnowsAgent precondition fails it.
    }
    to = known->lastKnownRoom;
  }
  std::vector<RoomId> path; // The room chain: not consumed here, but the
                            // edge overload requires the out-parameter.
  const PathResult result =
      world.environment().findPath(from, to, path, outRoute);
  return result == PathResult::kOk;
}

// ---------------------------------------------------------------------------
// Progress (D13)
// ---------------------------------------------------------------------------

/// \brief Write the objective's progress from its plan's consumption.
///
/// \c consumedSteps / \c totalSteps, read from the managed plan **after**
/// \c advanceStep moved the index (so a completion reads \c 1.0). An empty
/// plan (\c totalSteps == 0) has no formula — \c syncCompletedProgress's
/// observation writes its \c 1.0 instead. Writes through the sanctioned
/// mutable \c find (the manager adds no mutator — SIM-018's rule honoured);
/// a missing holding (the objective ended) is a no-op. Never touches the
/// objective's status (reaching 1.0 auto-completes nothing).
void writeProgressFromPlan(WorldState &world, ObjectiveId objective) {
  const ManagedPlan *plan = world.plans().find(world, objective);
  if (plan == nullptr) {
    return;
  }
  const std::size_t total = plan->plan.steps.size();
  if (total == 0) {
    return;
  }
  const float progress =
      static_cast<float>(plan->currentStep) / static_cast<float>(total);
  if (ObjectiveEntry *entry = world.objectives().find(world, objective)) {
    entry->instance.progress = progress;
  }
}

} // namespace

// ---------------------------------------------------------------------------
// ActionExecutor: the public surface
// ---------------------------------------------------------------------------

const ActionInstance *ActionExecutor::find(const WorldState &world,
                                           AgentId agent) const
    noexcept {
  // Dead-owner invisibility: a dead agent's record is invisible here
  // (the reasoned sweep clears it, never silently).
  if (findAgent(world, agent) == nullptr) {
    return nullptr;
  }
  const auto it = records_.find(agent);
  if (it == records_.end()) {
    return nullptr;
  }
  return &it->second;
}

ActionInterruptResult ActionExecutor::interruptAction(WorldState &world,
                                                      AgentId agent) {
  // Fixed check order (agent → record → policy); the rejections change
  // nothing and publish nothing.
  if (findAgent(world, agent) == nullptr) {
    return ActionInterruptResult::kUnknownCharacter;
  }
  const auto it = records_.find(agent);
  if (it == records_.end()) {
    return ActionInterruptResult::kNoAction;
  }
  if (policyOf(it->second.kind) == ActionInterruptionPolicy::kUninterruptible) {
    return ActionInterruptResult::kWrongPolicy; // Committed once begun.
  }
  // Interruptible: clear the record, publish the reasoned ending. A
  // delegated movement is NOT cancelled (D9's flagged ruling — it runs to
  // its natural end; its arrival stamp finds no record). The plan is
  // untouched (the caller composes the plan-level response).
  const ActionId action = it->second.action;
  records_.erase(it);
  world.events().publish(ActionInterrupted{action, agent,
                                           ActionInterruptReason::kExplicit});
  return ActionInterruptResult::kInterrupted;
}

// ---------------------------------------------------------------------------
// ActionExecutor: the handler-facing stamps (friend: installActionExecutor)
// ---------------------------------------------------------------------------

void ActionExecutor::stampArrived(AgentId agent) noexcept {
  const auto it = records_.find(agent);
  if (it == records_.end() || !isDelegatedKind(it->second.kind)) {
    return; // No record, or a non-delegated record ignores movement events.
  }
  // Collision guard (D9's stamp attribution): a record carries at most one
  // movement outcome. If its movement already ended, an arrival landing now
  // belongs to a *different* movement (an external takeover whose replacement
  // finished in the same resolve window) and must not complete the step.
  // The movement system publishes the old movement's terminal event before
  // the new plan's events (movement.hpp R6), so the first stamp is the
  // in-flight movement's — first stamp wins.
  if (it->second.ended) {
    return;
  }
  it->second.arrived = true;
}

void ActionExecutor::stampMovementEnded(AgentId agent,
                                        MovementInterruptReason reason)
    noexcept {
  const auto it = records_.find(agent);
  if (it == records_.end() || !isDelegatedKind(it->second.kind)) {
    return;
  }
  // Collision guard (see stampArrived): first stamp wins. An outcome already
  // recorded is the in-flight movement's; a later stamp belongs to a different
  // movement and must not overwrite it (nor the routed reason).
  if (it->second.arrived || it->second.ended) {
    return;
  }
  it->second.ended = true;
  it->second.endingReason = reason;
}

void ActionExecutor::stampPlanReplaced(ObjectiveId objective) noexcept {
  for (auto &[agent, record] : records_) {
    if (record.objective == objective) {
      record.planReplaced = true;
    }
  }
}

// ---------------------------------------------------------------------------
// ActionExecutor: the endings (friend: updateActions)
// ---------------------------------------------------------------------------

void ActionExecutor::finishComplete(WorldState &world, AgentId agent,
                                    const ActionInstance &record,
                                    bool bridgeToPlan) {
  const ActionId action = record.action;
  const ObjectiveId objective = record.objective;
  const ActionKind kind = record.kind; // Copy: the record is erased below.
  records_.erase(agent); // State first: the record is gone before the
                             // event describes it (the house order).
  world.events().publish(ActionCompleted{action, agent});
  // SIM-032: the action's exertion lands at completion — the per-kind
  // table (physical_condition.hpp), applied after ActionCompleted (the
  // completion is recorded, then its bodily consequence) and before the
  // plan bridge. Empty table entries (wait, stop) are no-ops. The record
  // guaranteed a live agent with the component, so the call cannot
  // fail validation.
  static_cast<void>(applyActionConditionEffects(world, agent, kind));
  if (bridgeToPlan) {
    // The action event precedes the plan-layer event (ordering rule);
    // advanceStep's guard no-ops for a non-engaged plan (index preserved).
    world.plans().advanceStep(world, objective);
    writeProgressFromPlan(world, objective);
  }
}

void ActionExecutor::finishInterrupted(WorldState &world,
                                       AgentId agent,
                                       const ActionInstance &record,
                                       ActionInterruptReason reason) {
  const ActionId action = record.action;
  records_.erase(agent);
  world.events().publish(ActionInterrupted{action, agent, reason});
  // No plan-layer call: an interruption does not touch the plan — the
  // caller composes the plan-level response (SIM-028).
}

void ActionExecutor::finishFailed(WorldState &world, AgentId agent,
                                  const ActionInstance &record,
                                  ActionFailureReason reason,
                                  bool bridgeToPlan) {
  const ActionId action = record.action;
  const ObjectiveId objective = record.objective;
  records_.erase(agent);
  // ActionFailed precedes the plan-layer event (cause before effect).
  world.events().publish(ActionFailed{action, agent, reason});
  if (bridgeToPlan) {
    // The failure bridge (SIM-026 D5): kExecutionFailed carries no
    // sub-reason (the action's diagnostics ride its own records); the
    // persistence differential runs inside failPlan — a transient objective
    // ends through it exactly once.
    world.plans().failPlan(
        world, objective,
        PlanFailure{PlanFailureReason::kExecutionFailed});
  }
}

void ActionExecutor::tryCompleteTimed(WorldState &world,
                                      AgentId agent,
                                      const ActionInstance &record,
                                      bool bridgeToPlan) {
  const SimDuration elapsed = world.now() - record.startedAt;
  if (elapsed < record.duration) {
    return; // Still running — the duration is not consumed.
  }
  // The completion instant: a door kind applies its validated transition;
  // a rejection is the executor-precise failure (the broken-door edge —
  // SIM-024 §3.3). kWait has no transition and completes directly.
  if (record.kind == ActionKind::kOpenDoor ||
      record.kind == ActionKind::kCloseDoor) {
    const DoorParameter *param = std::get_if<DoorParameter>(&record.parameter);
    if (param == nullptr) {
      // Malformed (out of contract): the door kind's parameter is not a
      // DoorParameter. Fail closed.
      finishFailed(world, agent, record,
                   ActionFailureReason::kPreconditionFailed, bridgeToPlan);
      return;
    }
    const Status transition =
        (record.kind == ActionKind::kOpenDoor)
            ? world.environment().openDoor(param->door.room,
                                           param->door.edgeIndex, param->door.t)
            : world.environment().closeDoor(param->door.room,
                                            param->door.edgeIndex,
                                            param->door.t);
    if (transition != Status::kOk) {
      finishFailed(world, agent, record,
                   ActionFailureReason::kDoorTransitionRejected, bridgeToPlan);
      return;
    }
  }
  finishComplete(world, agent, record, bridgeToPlan);
}

// ---------------------------------------------------------------------------
// ActionExecutor: the consume path (D4, D8, D9)
// ---------------------------------------------------------------------------

void ActionExecutor::consumeRecord(WorldState &world, AgentId agent) {
  const auto it = records_.find(agent);
  if (it == records_.end()) {
    return; // Defensive: transitionAgent guarantees a record here.
  }
  const ActionInstance &record = it->second;

  // The plan bridge: look the record's objective up. A null result is the
  // dead-owner / not-held invisibility (the holding lookup filters; an
  // orphaned plan is invisible) — the objective ended or the owner died.
  const ManagedPlan *plan = world.plans().find(world, record.objective);
  if (plan == nullptr) {
    finishInterrupted(world, agent, record,
                      ActionInterruptReason::kObjectiveEnded);
    return;
  }

  const bool uninterruptible =
      policyOf(record.kind) == ActionInterruptionPolicy::kUninterruptible;

  // Plan replaced (the PlanReplanned stamp): the plan the step belonged to
  // is gone. Interruptible → stop (the new plan is picked up fresh); the
  // uninterruptible kinds (the door ops) run to completion without advancing
  // (the plan is gone — advancing would advance the replacement).
  if (record.planReplaced) {
    if (uninterruptible) {
      tryCompleteTimed(world, agent, record, /*bridgeToPlan=*/false);
    } else {
      finishInterrupted(world, agent, record,
                        ActionInterruptReason::kPlanReplaced);
    }
    return;
  }

  // Plan interrupted: the unconditional plan-level interruption (SIM-026
  // D6) meets the action policy here — the reconciliation the ticket names.
  if (plan->state == PlanState::kInterrupted) {
    if (uninterruptible) {
      // Run to completion; advanceStep guards to kEngaged (no-ops), so the
      // index is preserved for a later resume.
      tryCompleteTimed(world, agent, record, /*bridgeToPlan=*/true);
    } else {
      finishInterrupted(world, agent, record,
                        ActionInterruptReason::kPlanInterrupted);
    }
    return;
  }

  // Plan completed / failed under the action (out of contract — the caller
  // ended the plan while an action ran; SIM-068's territory). The matrix
  // does not cover it; clear the record with the closest reason and no plan
  // call (the plan layer already recorded its own ending).
  if (plan->state != PlanState::kEngaged) {
    finishInterrupted(world, agent, record,
                      ActionInterruptReason::kPlanInterrupted);
    return;
  }

  // Plan engaged — the normal consume.
  if (isDelegatedKind(record.kind)) {
    if (record.arrived) {
      // Arrival: the movement system already wrote the room and position
      // (the +kInRoom resolution point is movement's); the executor consumes
      // the step and completes.
      finishComplete(world, agent, record, /*bridgeToPlan=*/true);
    } else if (record.ended) {
      if (record.endingReason == MovementInterruptReason::kNoRoute ||
          record.endingReason == MovementInterruptReason::kPathInvalid) {
        // Give-up: the step's goal is unreachable and the sequence broke.
        finishFailed(world, agent, record,
                     ActionFailureReason::kMovementInterrupted,
                     /*bridgeToPlan=*/true);
      } else {
        // kCancelled / kSuperseded — external takeover (today still the
        // order channel's). The plan is NOT at fault; it is untouched.
        finishInterrupted(world, agent, record,
                          ActionInterruptReason::kCancelled);
      }
    }
    // Else: still running — the stamp has not arrived (the one-turn lag).
    return;
  }

  // Timed kind (wait, openDoor, closeDoor): the duration consumption.
  tryCompleteTimed(world, agent, record, /*bridgeToPlan=*/true);
}

// ---------------------------------------------------------------------------
// ActionExecutor: the start pipeline (D5)
// ---------------------------------------------------------------------------

void ActionExecutor::startNext(WorldState &world, AgentId agent) {
  const std::optional<CurrentStep> current =
      resolveCurrentStep(world, agent);
  if (!current.has_value()) {
    return; // Nothing to pursue this turn.
  }
  const ObjectiveId objective = current->objective;
  const PlannedAction step = current->step; // Copy (the plan may move).

  // (2) Registry: the step's ActionId resolves. (Checked first among the
  // failure sources — a step whose action does not resolve is malformed and
  // fails closed before anything else reads it.)
  const ActionDefinition *def = world.actions().get(step.action);
  if (def == nullptr) {
    world.events().publish(
        ActionFailed{step.action, agent,
                     ActionFailureReason::kPreconditionFailed});
    world.plans().failPlan(
        world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
    return;
  }
  const ActionKind kind = def->kind;

  // (1) Satisfaction check: the goal already true → skip via advanceStep,
  // no action events. (The resume reconciliation falls out of it — D10.)
  if (isSatisfied(world, agent, step, kind)) {
    world.plans().advanceStep(world, objective);
    writeProgressFromPlan(world, objective);
    return;
  }

  // (3) Door resolution: the DoorRef addresses a live door (the planner's
  // address is re-read against Environment's state); no door → fail closed.
  if (kind == ActionKind::kOpenDoor || kind == ActionKind::kCloseDoor) {
    const DoorParameter *param = std::get_if<DoorParameter>(&step.parameter);
    if (param == nullptr ||
        !world.environment()
             .doorStatus(param->door.room, param->door.edgeIndex,
                         param->door.t)
             .has_value()) {
      world.events().publish(
          ActionFailed{step.action, agent,
                       ActionFailureReason::kPreconditionFailed});
      world.plans().failPlan(
          world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
      return;
    }
  }

  // (4) Preconditions: the kind's declared preconditions, grounded with the
  // step's parameter and evaluated against **authoritative** state (the
  // planner's simulated evaluation is a model; this is the truth — D6). Any
  // ungroundable or unheld precondition fails the step closed.
  for (const PredicateKind pk :
       kActionPreconditions[static_cast<std::size_t>(kind)]) {
    const std::optional<Predicate> grounded = groundPredicate(pk, step.parameter);
    if (!grounded.has_value() ||
        !holdsPredicate(world, agent, *grounded)) {
      world.events().publish(
          ActionFailed{step.action, agent,
                       ActionFailureReason::kPreconditionFailed});
      world.plans().failPlan(
          world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
      return;
    }
  }

  // (4b) Capability (SIM-032): the single execution question — may this
  // body attempt this kind right now? The executor's only contact with
  // physical condition (actionPossibleNow resolves the live component and
  // consults the one rule). A refusal fails the step closed through the
  // same bridge as a precondition failure: the condition changed since the
  // plan was made — the mid-route bite (SIM-032 proposal §3.7: the leg in
  // flight ran to completion; this is the next boundary).
  if (!actionPossibleNow(world, agent, kind)) {
    world.events().publish(
        ActionFailed{step.action, agent,
                     ActionFailureReason::kPreconditionFailed});
    world.plans().failPlan(
        world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
    return;
  }

  // (5) Route (delegated kinds): the caller-side route selection movement.hpp
  // R5 names; the edge list startMovement consumes.
  std::vector<NavigationEdge> route;
  if (isDelegatedKind(kind) &&
      !computeRoute(world, agent, step, kind, route)) {
    world.events().publish(
        ActionFailed{step.action, agent, ActionFailureReason::kNoRoute});
    world.plans().failPlan(
        world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
    return;
  }

  // kStop is instantaneous (duration 0): the event trio in queue order
  // (ActionStarted → MovementInterrupted{kCancelled} → ActionCompleted),
  // then the plan advances. No record lingers — the action started and
  // completed within this update.
  if (kind == ActionKind::kStop) {
    world.events().publish(ActionStarted{step.action, agent});
    cancelMovement(world, agent); // Publishes kCancelled iff moving (the
                                      // satisfaction check guaranteed moving).
    world.events().publish(ActionCompleted{step.action, agent});
    // SIM-032: kStop's table entry is empty today; the call keeps every
    // completion path uniform (a no-op until the table says otherwise),
    // in the same relative order as finishComplete.
    static_cast<void>(applyActionConditionEffects(world, agent, kind));
    world.plans().advanceStep(world, objective);
    writeProgressFromPlan(world, objective);
    return;
  }

  // Delegated kinds: hand the route to the movement system (the +kMoving
  // resolution point is movement's — the kMoving contract stays in sync). A
  // validate-first rejection fails the step closed (a failed start leaves no
  // record).
  if (isDelegatedKind(kind)) {
    const Status started = startMovement(world, agent, route);
    if (started != Status::kOk) {
      world.events().publish(
          ActionFailed{step.action, agent, ActionFailureReason::kNoRoute});
      world.plans().failPlan(
          world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
      return;
    }
  }

  // (6) Commit: the record exists (state populated), then ActionStarted
  // publishes (the house order — a delivered event always describes a made
  // record).
  ActionInstance record;
  record.action = step.action;
  record.objective = objective;
  record.stepIndex = current->stepIndex;
  record.kind = kind;
  record.parameter = step.parameter;
  record.startedAt = world.now();
  record.duration = def->estimatedDuration;
  record.delegated = isDelegatedKind(kind);
  records_[agent] = record;
  world.events().publish(ActionStarted{step.action, agent});
}

// ---------------------------------------------------------------------------
// ActionExecutor: the per-turn drive (friend: updateActions)
// ---------------------------------------------------------------------------

void ActionExecutor::sweepDeadRecords(WorldState &world) {
  // Phase A: a dead owner's record is cleared through the reasoned path,
  // never silently (the guarantee §3.15). The erase uses the returned
  // iterator (safe mid-iteration); the event carries the dead agent's
  // id as data (an event payload is a snapshot, never a live token).
  for (auto it = records_.begin(); it != records_.end();) {
    if (findAgent(world, it->first) == nullptr) {
      const ActionId action = it->second.action;
      const AgentId agent = it->first;
      it = records_.erase(it);
      world.events().publish(ActionInterrupted{action, agent,
                                               ActionInterruptReason::kObjectiveEnded});
    } else {
      ++it;
    }
  }
}

void ActionExecutor::transitionAgent(WorldState &world,
                                         AgentId agent) {
  // The completed-plan progress housekeeping first (D13): an empty plan
  // that completed at engage carries 1.0 (its 0/0 has no formula).
  syncCompletedProgress(world, agent);
  if (records_.find(agent) != records_.end()) {
    consumeRecord(world, agent);
  } else {
    startNext(world, agent);
  }
}

void ActionExecutor::syncCompletedProgress(WorldState &world,
                                           AgentId agent) {
  const ObjectiveSet *set = world.objectives().findSet(world, agent);
  if (set == nullptr || !set->primary.has_value()) {
    return;
  }
  const ObjectiveInstance &instance = set->primary->instance;
  if (instance.status != ObjectiveStatus::kActive) {
    return;
  }
  const ManagedPlan *plan = world.plans().find(world, instance.id);
  if (plan == nullptr || plan->state != PlanState::kCompleted) {
    return;
  }
  // A completed plan is a completed pursuit: progress 1.0 (the empty plan's
  // already-satisfied goal included). Idempotent; never touches the status.
  if (ObjectiveEntry *entry = world.objectives().find(world, instance.id)) {
    entry->instance.progress = 1.0f;
  }
}

// ---------------------------------------------------------------------------
// The systems
// ---------------------------------------------------------------------------

void updateActions(WorldState &world) {
  ActionExecutor &executor = world.executions();
  // Phase A: clear the dead owners' records (the reasoned path).
  executor.sweepDeadRecords(world);
  // Phase B: every live agent, ascending token order, one transition
  // each (the SIM-012 rule; at most one transition per agent per turn —
  // D4).
  for (const AgentId agent : liveAgents(world)) {
    executor.transitionAgent(world, agent);
  }
}

void installActionExecutor(WorldState &world) {
  // The three thin handlers (D8): they stamp the in-flight records and leave
  // all judgement to updateActions. Once per world, before the first resolve
  // (the bus has no unsubscribe API — the installKnowledge precondition).
  world.events().subscribe<MovementCompleted>(
      [](const MovementCompleted &event, WorldState &target) {
        target.executions().stampArrived(event.character);
      });
  world.events().subscribe<MovementInterrupted>(
      [](const MovementInterrupted &event, WorldState &target) {
        target.executions().stampMovementEnded(event.character,
                                               event.reason);
      });
  world.events().subscribe<PlanReplanned>(
      [](const PlanReplanned &event, WorldState &target) {
        target.executions().stampPlanReplaced(event.objective);
      });
}

} // namespace barricade