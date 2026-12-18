// SIM-028: Integrate objective, planning and action systems — the decision
// loop. See decision_loop.hpp for the model and the guarantees; the design
// decisions (D1-D12) live in docs/proposals/sim-028-integration.md, and the
// high-level concept doc in docs/systems/decision-loop.md.
//
// The integration composes shipped surfaces — it adds no new mechanism.
// Every call below (runDecisionSelection, replan, checkPlanValidity,
// completeObjective, discardPlan, the manager queries) ships and is tested;
// this file is policy only: the placement, the cadence, the reconciliation
// matrix and the deferral rules.

#include "barricade/world/decision_loop.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <vector>

namespace barricade {
namespace {

// ---------------------------------------------------------------------------
// Enumeration (the objective_generation / action_executor precedent)
// ---------------------------------------------------------------------------

/// Every live character as a \c CharacterId, in ascending order.
///
/// The SIM-012 determinism rule: entt's iteration order depends on the
/// create/destroy history, so every walk that could ever become observable
/// sorts explicitly. \c CharacterState is the character-ness marker — every
/// character carries it (spawn-attached), so this walk cannot silently
/// widen. (The action_executor's local copy is eight lines; it stays local
/// rather than shared — the helper is a convention, not an API.)
std::vector<CharacterId> liveCharacters(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  std::vector<CharacterId> out;
  auto view = registry.view<CharacterState>();
  for (const entt::entity entity : view) {
    out.push_back(CharacterId(EntityRegistry::tokenFromEntt(entity).raw()));
  }
  std::sort(out.begin(), out.end());
  return out;
}

/// True iff the character has an in-flight action record (the executor's
/// one slot). SIM-027 §3.10's rule: prefer not to replan while an action
/// is in flight — the reconsideration policy has the record at hand; the
/// executor's guard is the safety net, not the policy.
bool hasInFlightRecord(const WorldState &world, CharacterId agent) {
  return world.executions().find(world, agent) != nullptr;
}

// ---------------------------------------------------------------------------
// Reconciliation (D7's matrix) — the plan-layer work per agent
// ---------------------------------------------------------------------------

/// Reconcile one agent's **primary** objective: read its plan state, act
/// per the matrix (decision_loop.hpp's table). Secondaries are never
/// reconciled (they never execute — SIM-027 D3's ruling; their plans stay
/// inert). The matrix is total over the plan states and the objective
/// statuses; every row either composes a shipped manager call or does
/// nothing.
void reconcilePrimary(WorldState &world, CharacterId agent) {
  const ObjectiveSet *set = world.objectives().findSet(world, agent);
  if (set == nullptr || !set->primary.has_value()) {
    return; // No holdings — nothing to reconcile.
  }

  const ObjectiveId primaryId = set->primary->instance.id;
  if (set->primary->instance.status != ObjectiveStatus::kActive) {
    // Suspended: the plan was set aside with it by StayPut's composition
    // (D9); nothing auto-suspends in M2. A terminal status cannot be held
    // (the holding invariant), so this is the suspend case only.
    return;
  }

  const ManagedPlan *plan = world.plans().find(world, primaryId);
  if (plan == nullptr) {
    // No plan: the initial-plan row. A record implies a plan, so the
    // in-flight guard is defensive totality (unreachable in practice).
    if (!hasInFlightRecord(world, agent)) {
      (void)world.plans().replan(world, primaryId);
    }
    return;
  }

  switch (plan->state) {
    case PlanState::kEngaged: {
      if (hasInFlightRecord(world, agent)) {
        return; // SIM-027 §3.10: the record at hand is being consumed.
      }
      // Staleness is exactly what replanning fixes — this is also full
      // follow-tracking (SIM-027 D12's deferral): a follow objective whose
      // target moved goes stale → replan → fresh plan to the new known
      // room. kObjectiveInvalid cannot arise here: the chain's sweep ended
      // invalid holdings before selection ran (defensive totality — do
      // nothing).
      const PlanValidityCheck check =
          checkPlanValidity(world, agent, *plan);
      if (check.validity == PlanValidity::kStaleAssumption) {
        (void)world.plans().replan(world, primaryId);
      }
      return;
    }
    case PlanState::kInterrupted:
      // Defensive totality: unreachable from the automatic loop (nothing
      // auto-interrupts in M2; StayPut suspends *and* interrupts as a pair,
      // and a suspended objective exited above).
      (void)world.plans().replan(world, primaryId);
      return;
    case PlanState::kFailed:
      // The recovery path: the world may have changed (a door opened).
      // Well-typed: the transient objectives' plan failures already ended
      // them through the differential (SIM-026 D9), so held + kActive +
      // kFailed ⇒ kPersistent. The retry is stateless and silent (D7):
      // over a kFailed plan, failPlan's guard answers kWrongState (a failed
      // plan is already failed) — rejections publish nothing — so a
      // persistently unattainable goal's retry loop is event-quiet.
      if (!hasInFlightRecord(world, agent)) {
        (void)world.plans().replan(world, primaryId);
      }
      return;
    case PlanState::kCompleted:
      // The done-judgement composition (SIM-027 D13): the executor wrote
      // progress 1.0 and minted nothing; the loop composes the
      // objective-layer report. The discard handler reclaims the plan in
      // phase 5 (D8). No in-flight guard needed: the record clears before
      // advanceStep (SIM-027's clear-then-advance ordering), so a record
      // can never coexist with a completed plan.
      (void)world.objectives().completeObjective(world, primaryId);
      return;
  }
}

} // namespace

void runDecisionLoop(WorldState &world) {
  // The canonical per-agent unit of work (D3): selection (the shipped
  // chain — sweep → collect → score → select → commit, atomic; the
  // decision's record is its events) followed by reconciliation (the
  // matrix). Ascending token order (the SIM-012 rule); cross-agent
  // isolation is structural — no agent's unit of work reads another's
  // holdings, pool entries, plans or knowledge.
  for (const CharacterId agent : liveCharacters(world)) {
    // The hold (D9): a suspended primary is set aside, and the agent is
    // out of the loop's reconsideration while it stands. The selection
    // chain filters suspended entries out of its collection — with the
    // primary suspended there is no eligible incumbent, and the
    // selector's promote-over-suspended path (SIM-023's pinned behaviour,
    // unchanged) would hand the primary slot to a held or generated
    // challenger and invert the hold. The loop simply does not consult
    // the selector during a hold; reconciliation is a no-op for a
    // suspended primary anyway (the matrix's suspended row). Exits from
    // the hold all work: a same-type order replaces through the order
    // path's replace branch (which never consults selection), and a
    // different-type order inserts into the free slots. The sweep is the
    // one thing a held agent forgoes — acceptable for a hold (the
    // suspended holding is inert; the bug hunt's recorded limitation).
    const ObjectiveSet *set = world.objectives().findSet(world, agent);
    if (set != nullptr && set->primary.has_value() &&
        set->primary->instance.status == ObjectiveStatus::kSuspended) {
      continue;
    }
    (void)runDecisionSelection(world, agent);
    reconcilePrimary(world, agent);
  }
}

void installDecisionLoop(WorldState &world) {
  // The two thin handlers (D8): the orphan reclamation. They stamp the
  // plan's discard and leave all judgement to the manager. Once per world,
  // before the first resolve (the bus has no unsubscribe API — the
  // installKnowledge precondition). The discard publishes nothing (the
  // terminal event is the plan's discard record — SIM-026 D8).
  world.events().subscribe<ObjectiveCompleted>(
      [](const ObjectiveCompleted &event, WorldState &target) {
        target.plans().discardPlan(event.objective);
      });
  world.events().subscribe<ObjectiveAbandoned>(
      [](const ObjectiveAbandoned &event, WorldState &target) {
        target.plans().discardPlan(event.objective);
      });
}

} // namespace barricade