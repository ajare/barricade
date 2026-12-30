// ---------------------------------------------------------------------------
// SIM-026: plan management — implementation (plan_manager.hpp's TU).
//
// The operations, the two-lens validity query, the replan entry and the
// persistence differential. Every fallible operation resolves the
// objective's holding before touching plan state (the event payloads need
// the owner; dead-owner holdings are invisible — fail-closed), guards
// state per the transition table (plan_manager.hpp's file header), and
// publishes events only after state is populated (the channel rule: a
// delivered event always describes a made state). Rejections change
// nothing and publish nothing.
//
// Determinism (plan principle 8): fixed check orders (first failure
// wins), ordered std::map storage keyed by typed ids, no RNG, no clock
// reads (no timestamps are stored), no unordered containers in any
// decision path, and a single world read per operation (principle 9's
// snapshot at the manager tier). replan's only planner interaction is
// GOAPPlanner::plan — pure and deterministic by SIM-025's guarantees,
// inherited untouched.
// ---------------------------------------------------------------------------

#include "barricade/world/plan_manager.hpp"

#include "barricade/world/character.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/goap_planner.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/world_state.hpp"

namespace barricade {

// ---------------------------------------------------------------------------
// Helpers (TU-local)
// ---------------------------------------------------------------------------

namespace {

/// \brief The objective holding a plan id resolves to, or nullptr — the
/// dead-owner-invisible lookup every operation starts from (the holding
/// filters dead owners; an orphaned plan is invisible, and discardPlan is
/// its only exit).
const ObjectiveEntry *holdingFor(const WorldState &world,
                                 ObjectiveId objectiveId) {
  return world.objectives().find(world, objectiveId);
}

/// \brief Narrow an objective owner to \c CharacterId for the plan layer.
///
/// SIM-042 widened the instance owner to \c AgentId; the plan layer is
/// the **character** decision chain (SIM-025/026) and its API stays
/// \c CharacterId-typed until SIM-043 brings threat planning. The cast
/// is sound at every call site by construction: each is reached only
/// after the per-agent holding check passed — the holding's owner
/// equals the caller's character — so the owner value is a character
/// token. The \c raw() read is the ids.hpp contract's deliberate domain
/// exit (an owner comparison elsewhere in this TU leans on the implicit
/// CharacterId → AgentId upcast instead — both directions of the same
/// lattice, no third domain).
CharacterId planOwnerCharacter(AgentId owner) noexcept {
  return CharacterId(owner.raw());
}

} // namespace

// ---------------------------------------------------------------------------
// engage — the creation contract (D4)
// ---------------------------------------------------------------------------

PlanEngageResult PlanManager::engage(WorldState &world, CharacterId agent,
                                     const Plan &plan) {
  // 1. Agent — a live character (the interpretOrder/insertObjective
  // precedent: a doomed engage consumes no state).
  if (findCharacter(world, agent) == nullptr) {
    return PlanEngageResult::kUnknownAgent;
  }
  // 2. Plan identity — the objective id is real, and every step's
  // ActionId resolves in the registry. Identity, not semantics:
  // preconditions are validated at action start (SIM-027's
  // validate-once posture); re-litigating the planner's simulated view
  // here would be a second, divergent validation.
  if (!plan.objective.valid()) {
    return PlanEngageResult::kInvalidPlan;
  }
  for (const PlannedAction &step : plan.steps) {
    if (world.actions().get(step.action) == nullptr) {
      return PlanEngageResult::kInvalidPlan;
    }
  }
  // 3. Holding — held by THAT agent (AC1's association is per-agent).
  const ObjectiveEntry *entry = holdingFor(world, plan.objective);
  if (entry == nullptr) {
    return PlanEngageResult::kUnknownObjective;
  }
  if (entry->instance.owner != agent) {
    return PlanEngageResult::kObjectiveOwnerMismatch;
  }
  // 4. Status — kActive only: a suspended objective is not pursued, so
  // it has no engaging plan (the caller resumes first — composition,
  // not auto-transition).
  if (entry->instance.status != ObjectiveStatus::kActive) {
    return PlanEngageResult::kObjectiveNotActive;
  }
  // 5. Absorb — a completed plan absorbs (D3's terminal rule): a
  // completed plan is a completed fact, and engaging a fresh plan over
  // it is out of contract (kEngaged/kInterrupted/kFailed are the
  // replaceable states — the transition table).
  const auto existing = plans_.find(plan.objective);
  if (existing != plans_.end() &&
      existing->second.state == PlanState::kCompleted) {
    return PlanEngageResult::kWrongState;
  }

  const bool replacement = existing != plans_.end();

  // Store, then publish — the channel rule: every event describes a made
  // state. An empty plan completes at engage (D10): the goal is true at
  // plan time (the planner's verdict, not a runtime observation
  // re-litigated here); there is no step to pursue, and holding a
  // completed fact in a pursuing state would invite the churn AC4
  // forbids. The objective's completion report remains the caller's
  // composed action.
  ManagedPlan &stored = plans_[plan.objective];
  stored.plan = plan;
  stored.currentStep = 0;
  stored.state = plan.steps.empty() ? PlanState::kCompleted
                                    : PlanState::kEngaged;

  // Replacement: record the discard before the fresh engagement (every
  // replacement is recorded, whoever initiated it — D8). Published after
  // the store so the event describes the made replacement; the queued bus
  // delivers both only at resolve, after the operation, so the relative
  // order PlanReplanned → PlanEngaged — the record's whole content — is
  // unchanged.
  if (replacement) {
    world.events().publish(PlanReplanned{plan.objective, agent});
  }
  world.events().publish(PlanEngaged{plan.objective, agent});
  if (plan.steps.empty()) {
    world.events().publish(PlanCompleted{plan.objective, agent});
  }
  return PlanEngageResult::kEngaged;
}

// ---------------------------------------------------------------------------
// advanceStep — the executor's index input (SIM-027), guarded
// ---------------------------------------------------------------------------

PlanAdvanceResult PlanManager::advanceStep(WorldState &world,
                                           ObjectiveId objectiveId) {
  const ObjectiveEntry *entry = holdingFor(world, objectiveId);
  if (entry == nullptr) {
    return PlanAdvanceResult::kUnknownObjective;
  }
  const auto it = plans_.find(objectiveId);
  if (it == plans_.end() || it->second.state != PlanState::kEngaged) {
    // No managed plan is not an engaged plan; a non-engaged plan has
    // nothing to advance. Same rejection class, documented in the enum.
    return PlanAdvanceResult::kWrongState;
  }
  ManagedPlan &plan = it->second;
  ++plan.currentStep;
  // The completion condition: every step consumed. (An empty plan never
  // rests engaged — D10 — but the >= keeps the operation total.)
  if (plan.currentStep >= plan.plan.steps.size()) {
    plan.state = PlanState::kCompleted;
    world.events().publish(PlanCompleted{
        objectiveId, planOwnerCharacter(entry->instance.owner)});
    return PlanAdvanceResult::kCompleted;
  }
  return PlanAdvanceResult::kAdvanced;
}

// ---------------------------------------------------------------------------
// completePlan — the explicit completion report
// ---------------------------------------------------------------------------

PlanCompleteResult PlanManager::completePlan(WorldState &world,
                                             ObjectiveId objectiveId) {
  const ObjectiveEntry *entry = holdingFor(world, objectiveId);
  if (entry == nullptr) {
    return PlanCompleteResult::kUnknownObjective;
  }
  const auto it = plans_.find(objectiveId);
  if (it == plans_.end() || it->second.state != PlanState::kEngaged) {
    return PlanCompleteResult::kWrongState;
  }
  it->second.state = PlanState::kCompleted;
  world.events().publish(
      PlanCompleted{objectiveId, planOwnerCharacter(entry->instance.owner)});
  return PlanCompleteResult::kCompleted;
}

// ---------------------------------------------------------------------------
// interruptPlan / resumePlan — the interruption cycle (AC2)
// ---------------------------------------------------------------------------

PlanInterruptResult PlanManager::interruptPlan(WorldState &world,
                                               ObjectiveId objectiveId,
                                               PlanInterruptReason reason) {
  const ObjectiveEntry *entry = holdingFor(world, objectiveId);
  if (entry == nullptr) {
    return PlanInterruptResult::kUnknownObjective;
  }
  const auto it = plans_.find(objectiveId);
  if (it == plans_.end() || it->second.state != PlanState::kEngaged) {
    return PlanInterruptResult::kWrongState;
  }
  // Set aside, never diminished: the plan and its index survive intact,
  // and the objective is untouched — this operation has no call into the
  // objective layer (AC2, structural). Plan-level interruption is
  // unconditional: whether a running action may stop mid-flight is
  // ActionInterruptionPolicy's business (SIM-027's enforcement).
  it->second.state = PlanState::kInterrupted;
  world.events().publish(PlanInterrupted{
      objectiveId, planOwnerCharacter(entry->instance.owner), reason});
  return PlanInterruptResult::kInterrupted;
}

PlanResumeResult PlanManager::resumePlan(WorldState &world,
                                         ObjectiveId objectiveId) {
  const ObjectiveEntry *entry = holdingFor(world, objectiveId);
  if (entry == nullptr) {
    return PlanResumeResult::kUnknownObjective;
  }
  const auto it = plans_.find(objectiveId);
  if (it == plans_.end() || it->second.state != PlanState::kInterrupted) {
    return PlanResumeResult::kWrongState;
  }
  // Mechanical, index preserved — never re-checks validity (SIM-018's
  // composed posture: the caller composes checkPlanValidity around its
  // own resume policy; an interruption cycle is never a hidden
  // destruction path or a hidden replanning path).
  it->second.state = PlanState::kEngaged;
  world.events().publish(
      PlanResumed{objectiveId, planOwnerCharacter(entry->instance.owner)});
  return PlanResumeResult::kResumed;
}

// ---------------------------------------------------------------------------
// failPlan — the plan-failure signal + persistence differential (D9)
// ---------------------------------------------------------------------------

PlanFailResult PlanManager::failPlan(WorldState &world,
                                     ObjectiveId objectiveId,
                                     const PlanFailure &failure) {
  const ObjectiveEntry *entry = holdingFor(world, objectiveId);
  if (entry == nullptr) {
    return PlanFailResult::kUnknownObjective;
  }
  const auto it = plans_.find(objectiveId);
  if (it == plans_.end()) {
    return PlanFailResult::kWrongState;
  }
  ManagedPlan &plan = it->second;
  if (plan.state != PlanState::kEngaged &&
      plan.state != PlanState::kInterrupted) {
    // A completed plan has nothing to fail; a failed plan is already
    // failed (re-plannable, never re-failable).
    return PlanFailResult::kWrongState;
  }

  // 1. The plan fact, recorded first (cause before effect).
  plan.state = PlanState::kFailed;
  world.events().publish(
      PlanFailed{objectiveId, planOwnerCharacter(entry->instance.owner),
                 failure.reason, failure.noPlan, failure.invalidContext});

  // 2. The persistence differential — the bridge exists exactly once.
  // A kPersistent objective is untouched: the plan sits failed,
  // reconsiderable by replan. A kTransient objective's plan failure ends
  // it through the objective layer's own terminal path (the reserved
  // kPlanFailed append), and the plan entry goes with the holding.
  if (entry->instance.definition.persistence ==
      ObjectivePersistence::kTransient) {
    const ObjectiveHoldResult abandoned =
        world.objectives().abandonObjective(
            world, objectiveId, ObjectiveAbandonReason::kPlanFailed);
    // abandonObjective is defined from both non-terminals and the
    // holding resolved above, so kApplied is the expected outcome;
    // anything else leaves the plan failed and stored (fail-closed —
    // SIM-068's invariant territory).
    if (abandoned == ObjectiveHoldResult::kApplied) {
      plans_.erase(it);
    }
  }
  return PlanFailResult::kFailed;
}

// ---------------------------------------------------------------------------
// replan — the how; the caller owns the when (D7)
// ---------------------------------------------------------------------------

PlanReplanResult PlanManager::replan(WorldState &world,
                                     ObjectiveId objectiveId) {
  // 1. Holding — dead owner invisible (fail-closed).
  const ObjectiveEntry *entry = holdingFor(world, objectiveId);
  if (entry == nullptr) {
    return PlanReplanResult::kUnknownObjective;
  }
  // 2. Status — engage's rule, D4: a suspended objective is not pursued,
  // so replanning one is out of contract (the caller resumes first).
  if (entry->instance.status != ObjectiveStatus::kActive) {
    return PlanReplanResult::kObjectiveNotActive;
  }
  // 3. Absorb — a completed plan absorbs (D3): no replan of a completed
  // fact, and no planner search consumed on the rejection.
  const auto existing = plans_.find(objectiveId);
  if (existing != plans_.end() &&
      existing->second.state == PlanState::kCompleted) {
    return PlanReplanResult::kWrongState;
  }
  // 4. Objective validity — before the planner call: don't plan for a
  // dead objective (the caller composes the abandon path). No planner
  // search is consumed on this rejection, and plan state is untouched.
  const ObjectiveValidity validity =
      checkObjectiveValidity(world, entry->instance);
  if (validity != ObjectiveValidity::kValid) {
    return PlanReplanResult::kObjectiveInvalid;
  }
  // 5. Build the context from WorldState alone — the instance's
  // owner/type/target/id (the pass-through's second use: association on
  // the way in), the Environment's navigation graph (rebuilt on compile,
  // shared — the caller supplies nothing), and the bounds SIM-036 scales
  // from the planner's own intelligence (attributeFractionsOf — the
  // planner's OWN definition; fail-closed to the neutral set means the
  // shipped default caps, bit-for-bit).
  const PlanningContext context{world,
                                world.environment().navigation(),
                                planOwnerCharacter(entry->instance.owner),
                                entry->instance.definition.type,
                                entry->instance.target,
                                objectiveId,
                                planningBoundsFor(attributeFractionsOf(
                                    world, entry->instance.owner)
                                    [static_cast<std::size_t>(
                                        AttributeKind::kIntelligence)])};
  // 6. The planner — pure and deterministic by SIM-025's guarantees,
  // inherited untouched; the world is read once, at its entry.
  const PlanResult result = GOAPPlanner::plan(context);

  switch (result.status) {
    case PlanStatus::kSuccess: {
      // engage re-runs the creation contract (its checks are a superset
      // of the guards above — every one re-passes by construction), so
      // the replacement records through the same path every other
      // engagement does: PlanReplanned (when a plan existed) then
      // PlanEngaged; an empty plan completes at once (D10).
      const PlanEngageResult engaged =
          engage(world, planOwnerCharacter(entry->instance.owner),
                 *result.plan);
      // Unreachable rejection: engage's checks are a strict superset of
      // replan's guards — the holding filter guarantees a live agent, the
      // planner's output is registry-grounded (identity passes), and
      // holding/status/absorb were re-checked above — so every one
      // re-passes by construction. House style carries no assert idiom;
      // the unreachable-fallback precedent is direction.hpp's.
      (void)engaged;
      return PlanReplanResult::kReplanned;
    }
    case PlanStatus::kNoPlan:
      // The plan fact (when a plan existed to fail) records the
      // planner's structured reason; when none existed, nothing is stored
      // and nothing published — the planner's verdict is the finding,
      // and this result value reports it.
      failPlan(world, objectiveId,
               PlanFailure{PlanFailureReason::kPlannerNoPlan,
                           result.diagnostics.noPlan,
                           InvalidContextReason{}});
      return PlanReplanResult::kPlannerNoPlan;
    case PlanStatus::kInvalidContext:
      // A malformed context is a caller bug, fail-closed — and the
      // failure is still recorded rather than swallowed.
      failPlan(world, objectiveId,
               PlanFailure{PlanFailureReason::kPlannerInvalidContext,
                           NoPlanReason{}, result.diagnostics.invalid});
      return PlanReplanResult::kPlannerInvalidContext;
  }
  // Unreachable: PlanStatus is closed and every alternative returned.
  return PlanReplanResult::kUnknownObjective;
}

// ---------------------------------------------------------------------------
// discardPlan — the bare cleanup primitive (D8)
// ---------------------------------------------------------------------------

void PlanManager::discardPlan(ObjectiveId objectiveId) {
  // Erasure only: no event, no checks, no world access. The objective's
  // terminal event is the plan's discard record — the reason channel
  // already exists, so none is invented here. This is also the one exit
  // from orphanhood (every other operation reads an orphan as
  // kUnknownObjective).
  plans_.erase(objectiveId);
}

// ---------------------------------------------------------------------------
// find — pointer-stable storage handout
// ---------------------------------------------------------------------------

const ManagedPlan *PlanManager::find(const WorldState &world,
                                     ObjectiveId objectiveId) const
    noexcept {
  // Dead-owner invisibility, transitively: the holding lookup filters.
  // An orphaned plan is invisible here — discardPlan is its exit.
  if (holdingFor(world, objectiveId) == nullptr) {
    return nullptr;
  }
  const auto it = plans_.find(objectiveId);
  return it == plans_.end() ? nullptr : &it->second;
}

ManagedPlan *PlanManager::find(WorldState &world,
                               ObjectiveId objectiveId) noexcept {
  if (holdingFor(world, objectiveId) == nullptr) {
    return nullptr;
  }
  const auto it = plans_.find(objectiveId);
  return it == plans_.end() ? nullptr : const_cast<ManagedPlan *>(&it->second);
}

// ---------------------------------------------------------------------------
// checkPlanValidity — the two-lens const query (D5)
// ---------------------------------------------------------------------------

PlanValidityCheck checkPlanValidity(const WorldState &world,
                                    CharacterId agent,
                                    const ManagedPlan &plan) {
  PlanValidityCheck out;

  // 1. World lens — objective validity (identification; ends nothing —
  // SIM-018's identify/terminate separation, inherited). Not held (or
  // held by another agent) is fail-closed kObjectiveInvalid: a plan whose
  // objective is gone cannot be valid; the objective payload is
  // meaningful only when the holding resolved.
  const ObjectiveEntry *entry = holdingFor(world, plan.plan.objective);
  if (entry == nullptr || entry->instance.owner != agent) {
    out.validity = PlanValidity::kObjectiveInvalid;
    return out;
  }
  const ObjectiveValidity objective =
      checkObjectiveValidity(world, entry->instance);
  if (objective != ObjectiveValidity::kValid) {
    out.validity = PlanValidity::kObjectiveInvalid;
    out.objective = objective;
    return out;
  }

  // 2. Knowledge lens — the assumptions, in order (first stale wins —
  // deterministic, and the query is a replan signal, never a verdict on
  // the objective). The agent's KnowledgeBase is the only route: plan
  // principle 5, the planner's own boundary applied in reverse. No
  // physical checks (door states are re-read at execution — SIM-025's
  // ruling), no staleness ageing (SIM-014 owns it).
  for (std::size_t i = 0; i < plan.plan.assumptions.size(); ++i) {
    const Assumption &assumption = plan.plan.assumptions[i];
    bool stale = false;
    if (assumption.kind == AssumptionKind::kEntity) {
      const KnownEntity *known =
          findKnownEntity(world, agent, assumption.entity);
      // Forgotten, or the belief moved since grounding assumed it:
      // "target movement never invalidates — replanning, not
      // invalidation" (objectives.md), made operational.
      stale = (known == nullptr) ||
              (known->lastKnownRoom != assumption.room);
    } else {
      // AssumptionKind::kRoom — reserved (no M2 mapping emits it); the
      // rule is total anyway, fail-closed.
      stale = !knowsRoom(world, agent, assumption.room);
    }
    if (stale) {
      out.validity = PlanValidity::kStaleAssumption;
      out.assumption = i;
      return out;
    }
  }

  out.validity = PlanValidity::kValid;
  return out;
}

} // namespace barricade