// The scenario verdict evaluator (SIM-088): the four outcome rules in one
// site. Lifted verbatim from the runner's run loop (SIM-038 §8-9) so the
// headless CLI and every future client evaluate identically.

#include "barricade/scenario/scenario_evaluator.hpp"

#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/world_state.hpp"

namespace barricade::scenario {

// ---------------------------------------------------------------------------
// PrimaryTracker
// ---------------------------------------------------------------------------

PrimaryTracker::PrimaryTracker(std::size_t instanceCount)
    : primarySeen_(instanceCount), internalSeen_(instanceCount, false) {}

void PrimaryTracker::observe(WorldState &world,
                             const std::vector<InstanceBindings> &bindings) {
  for (std::size_t i = 0; i < bindings.size() && i < primarySeen_.size(); ++i) {
    if (bindings[i].agent == invalidId<AgentId>()) {
      continue;  // The instance was never spawned.
    }
    const ObjectiveSet *set =
        world.objectives().findSet(world, bindings[i].agent);
    if (set == nullptr || !set->primary.has_value()) {
      continue;
    }
    const ObjectiveInstance &primary = set->primary->instance;
    primarySeen_[i].insert(primary.id);
    if (primary.source == ObjectiveSource::kInternal) {
      internalSeen_[i] = true;
    }
  }
}

bool PrimaryTracker::wasPrimary(std::size_t instanceIndex,
                                ObjectiveId id) const {
  return instanceIndex < primarySeen_.size() &&
         primarySeen_[instanceIndex].count(id) != 0;
}

bool PrimaryTracker::internalPrimarySeen(std::size_t instanceIndex) const {
  return instanceIndex < internalSeen_.size() && internalSeen_[instanceIndex];
}

// ---------------------------------------------------------------------------
// evaluateVerdicts
// ---------------------------------------------------------------------------

std::vector<AssertionResult> evaluateVerdicts(
    WorldState &world, const ScenarioDocument &document,
    const std::vector<InstanceBindings> &bindings,
    const std::vector<ObjectiveCompleted> &completedEvents,
    const std::vector<PlanFailed> &planFailedEvents,
    const PrimaryTracker &tracking) {
  std::vector<AssertionResult> verdicts;

  for (const Assertion &assertion : document.assertions) {
    AssertionResult verdict;
    verdict.instance = assertion.instance;
    verdict.objective = assertion.objective;
    verdict.expect = assertion.expect;

    std::size_t instanceIndex = document.instances.size();
    for (std::size_t i = 0; i < document.instances.size(); ++i) {
      if (document.instances[i].name == assertion.instance) {
        instanceIndex = i;
        break;
      }
    }
    ObjectiveId objectiveId = invalidId<ObjectiveId>();
    if (instanceIndex < bindings.size()) {
      const auto it = bindings[instanceIndex].objectives.find(assertion.objective);
      if (it != bindings[instanceIndex].objectives.end()) {
        objectiveId = it->second;
      }
    }
    if (objectiveId == invalidId<ObjectiveId>()) {
      verdict.passed = false;
      verdict.detail = "objective not found";
      verdicts.push_back(verdict);
      continue;
    }

    bool completed = false;
    for (const ObjectiveCompleted &event : completedEvents) {
      if (event.objective == objectiveId) {
        completed = true;
        break;
      }
    }
    bool planFailed = false;
    for (const PlanFailed &event : planFailedEvents) {
      if (event.objective == objectiveId) {
        planFailed = true;
        break;
      }
    }

    bool passed = false;
    switch (assertion.expect) {
      case Outcome::kCompleted:
        passed = completed;
        verdict.detail = completed ? "objective completed" : "objective was not completed";
        break;
      case Outcome::kPlanFailed:
        // A failed plan is re-plannable, so a later completion would make this
        // ambiguous; require a failure and no completion.
        passed = planFailed && !completed;
        verdict.detail = planFailed ? "plan failed" : "plan did not fail";
        break;
      case Outcome::kRejected: {
        const bool givenWasPrimary = tracking.wasPrimary(instanceIndex, objectiveId);
        const bool internalWasPrimary = tracking.internalPrimarySeen(instanceIndex);
        passed = internalWasPrimary && !givenWasPrimary;
        if (passed) {
          verdict.detail = "a personal objective was committed instead";
        } else if (givenWasPrimary) {
          verdict.detail = "the given objective was committed";
        } else {
          verdict.detail = "no personal objective was ever committed";
        }
        break;
      }
      case Outcome::kNoPlan: {
        // The planner's no-plan verdict is not an event: a never-plannable
        // objective engages no plan, and failPlan records only against an
        // engaged one, so nothing is published there (SIM-026's deliberate
        // silence — the verdict is the finding, reported by the return value
        // and the why-log). It rides the decision diagnostics instead: the
        // reconciliation record carries the replan result. Scan the agent's
        // history for a row about THIS objective whose replan answered
        // kPlannerNoPlan. The ring is bounded, but the verdict repeats every
        // turn while the objective stays unplannable, so the recent window
        // carries it; a later completion voids the expectation, exactly as
        // for planFailed.
        bool noPlanSeen = false;
        // The diagnostics store is character-keyed (until SIM-066): a threat
        // binding carries an invalid character here and skips the scan, which
        // is the honest answer — and the loader refuses noPlan expectations
        // on threat instances by name, so the skip is only observable on a
        // hand-built document.
        const CharacterId character =
            instanceIndex < bindings.size() ? bindings[instanceIndex].character
                                            : invalidId<CharacterId>();
        if (character != invalidId<CharacterId>()) {
          for (const auto &ref : world.diagnostics().history(character)) {
            const DiagnosticRecord &rec = ref.get();
            if (rec.kind != DiagnosticKind::kPlanReconciliation ||
                !rec.plan.has_value()) {
              continue;
            }
            const PlanReconciliationRecord &row = *rec.plan;
            if (!row.primary.has_value() || *row.primary != objectiveId) {
              continue;
            }
            if (row.replan.has_value() &&
                *row.replan == PlanReplanResult::kPlannerNoPlan) {
              noPlanSeen = true;
              break;
            }
          }
        }
        passed = noPlanSeen && !completed;
        if (passed) {
          verdict.detail = "the planner's no-plan verdict was recorded";
        } else if (noPlanSeen) {
          verdict.detail = "a no-plan verdict occurred, but the objective completed";
        } else {
          verdict.detail = "no no-plan verdict was recorded";
        }
        break;
      }
    }
    verdict.passed = passed;
    verdicts.push_back(verdict);
  }

  return verdicts;
}

}  // namespace barricade::scenario