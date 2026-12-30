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
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/threat.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <optional>
#include <vector>

namespace barricade {
namespace {

// ---------------------------------------------------------------------------
// Enumeration (the objective_generation / action_executor precedent)
// ---------------------------------------------------------------------------

/// Every live agent as an \c AgentId, in ascending order (SIM-043: the
/// merged walk — characters and threats interleave by token).
///
/// The SIM-012 determinism rule: entt's iteration order depends on the
/// create/destroy history, so every walk that could ever become observable
/// sorts explicitly. The two kind views merge: both kinds carry their
/// kind marker (\c CharacterState / \c ThreatState, spawn-attached), so
/// this walk cannot silently widen to an unmarked kind. (The
/// action_executor's local copy is ten lines; it stays local rather than
/// shared — the helper is a convention, not an API.)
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

/// True iff the agent has an in-flight action record (the executor's
/// one slot). SIM-027 §3.10's rule: prefer not to replan while an action
/// is in flight — the reconsideration policy has the record at hand; the
/// executor's guard is the safety net, not the policy.
bool hasInFlightRecord(const WorldState &world, AgentId agent) {
  return world.executions().find(world, agent) != nullptr;
}

/// The diagnostics store's character-domain narrowing (SIM-043 D5): the
/// store stays character-keyed (SIM-042 D6 stands — first-consumer rule;
/// no threat why-log surface exists), so the loop's record appends and the
/// outcome subscriptions record **iff the agent is a character**. The kind
/// check makes the narrowing sound by construction — resolved at record time
/// by a real liveness check, not by a blind cast that assumes the agent is a
/// character. \c nullopt means "not a character": the caller records
/// nothing (the threat unit of work runs unrecorded).
std::optional<CharacterId> characterForDiagnostics(const WorldState &world,
                                                   AgentId agent) {
  // The raw() read is the ids.hpp contract's deliberate domain exit; the
  // narrowing is sound because findCharacter's own CharacterState lookup
  // is the guard — a non-character's token answers null and records
  // nothing (D5: the kind check resolves the narrowing at record time).
  const CharacterId narrowed(agent.raw());
  if (findCharacter(world, narrowed) == nullptr) {
    return std::nullopt;
  }
  return narrowed;
}

// ---------------------------------------------------------------------------
// Reconciliation (D7's matrix) — the plan-layer work per agent
// ---------------------------------------------------------------------------

/// Reconcile one agent's **primary** objective: read its plan state, act
/// per the matrix (decision_loop.hpp's table), and return the row's record
/// (SIM-029 D5 — the matrix is now observable: one value per row, with the
/// payloads the row ran — the validity verdict and the replan result). The
/// behaviour is unchanged; the recording is additive. Secondaries are never
/// reconciled (they never execute — SIM-027 D3's ruling; their plans stay
/// inert). The matrix is total over the plan states and the objective
/// statuses; every row either composes a shipped manager call or does
/// nothing.
PlanReconciliationRecord reconcilePrimary(WorldState &world,
                                          AgentId agent) {
  const ObjectiveSet *set = world.objectives().findSet(world, agent);
  if (set == nullptr || !set->primary.has_value()) {
    // No holdings — nothing to reconcile.
    return {std::nullopt, ReconciliationOutcome::kNoHoldings, std::nullopt,
            std::nullopt};
  }

  const ObjectiveId primaryId = set->primary->instance.id;
  if (set->primary->instance.status != ObjectiveStatus::kActive) {
    // Suspended: the plan was set aside with it by StayPut's composition
    // (D9); nothing auto-suspends in M2. A terminal status cannot be held
    // (the holding invariant), so this is the suspend case only.
    // Defensive totality (SIM-029 D5): the hold guard precedes this row in
    // the loop, so the row is unreachable from the automatic loop — the
    // record exists for the matrix's totality (the kInterruptedReplan
    // precedent).
    return {primaryId, ReconciliationOutcome::kSuspendedPrimary, std::nullopt,
            std::nullopt};
  }

  const ManagedPlan *plan = world.plans().find(world, primaryId);
  if (plan == nullptr) {
    // No plan: the initial-plan row. A record implies a plan, so the
    // in-flight guard is defensive totality (unreachable in practice).
    if (!hasInFlightRecord(world, agent)) {
      const PlanReplanResult result = world.plans().replan(world, primaryId);
      return {primaryId, ReconciliationOutcome::kInitialPlan, std::nullopt,
              result};
    }
    return {primaryId, ReconciliationOutcome::kInFlightSkip, std::nullopt,
            std::nullopt};
  }

  switch (plan->state) {
    case PlanState::kEngaged: {
      if (hasInFlightRecord(world, agent)) {
        // SIM-027 §3.10: the record at hand is being consumed.
        return {primaryId, ReconciliationOutcome::kInFlightSkip, std::nullopt,
                std::nullopt};
      }
      // Staleness is exactly what replanning fixes — this is also full
      // follow-tracking (SIM-027 D12's deferral): a follow objective whose
      // target moved goes stale → replan → fresh plan to the new known
      // room. kObjectiveInvalid gets its own defensive row below (the
      // sweep ended invalid holdings before selection ran — unreachable
      // via the loop, recorded rather than mislabelled).
      const PlanValidityCheck check =
          checkPlanValidity(world, agent, *plan);
      if (check.validity == PlanValidity::kStaleAssumption) {
        const PlanReplanResult result = world.plans().replan(world, primaryId);
        return {primaryId, ReconciliationOutcome::kStaleReplan, check,
                result};
      }
      if (check.validity == PlanValidity::kObjectiveInvalid) {
        // Defensive totality (bug hunt round 2, F4): unreachable via the
        // loop — the chain's sweep ended invalid holdings before selection
        // ran. Recorded rather than mislabelled kEngagedValid: a future
        // invariant break stays visible in the why-log. No replan: the
        // objective is invalid; the next iteration's sweep ends it.
        return {primaryId, ReconciliationOutcome::kObjectiveInvalid, check,
                std::nullopt};
      }
      return {primaryId, ReconciliationOutcome::kEngagedValid, check,
              std::nullopt};
    }
    case PlanState::kInterrupted: {
      // Defensive totality: unreachable from the automatic loop (nothing
      // auto-interrupts in M2; StayPut suspends *and* interrupts as a pair,
      // and a suspended objective exited above).
      const PlanReplanResult result = world.plans().replan(world, primaryId);
      return {primaryId, ReconciliationOutcome::kInterruptedReplan,
              std::nullopt, result};
    }
    case PlanState::kFailed: {
      // The recovery path: the world may have changed (a door opened).
      // Well-typed: the transient objectives' plan failures already ended
      // them through the differential (SIM-026 D9), so held + kActive +
      // kFailed ⇒ kPersistent. The retry is stateless and silent (D7):
      // over a kFailed plan, failPlan's guard answers kWrongState (a failed
      // plan is already failed) — rejections publish nothing — so a
      // persistently unattainable goal's retry loop is event-quiet.
      if (!hasInFlightRecord(world, agent)) {
        const PlanReplanResult result = world.plans().replan(world, primaryId);
        return {primaryId, ReconciliationOutcome::kFailedRetry, std::nullopt,
                result};
      }
      return {primaryId, ReconciliationOutcome::kInFlightSkip, std::nullopt,
              std::nullopt};
    }
    case PlanState::kCompleted:
      // The done-judgement composition (SIM-027 D13): the executor wrote
      // progress 1.0 and minted nothing; the loop composes the
      // objective-layer report. The discard handler reclaims the plan in
      // phase 5 (D8). No in-flight guard needed: the record clears before
      // advanceStep (SIM-027's clear-then-advance ordering), so a record
      // can never coexist with a completed plan.
      (void)world.objectives().completeObjective(world, primaryId);
      return {primaryId, ReconciliationOutcome::kCompleted, std::nullopt,
              std::nullopt};
  }
  // Fail-closed totality (unreachable): PlanState is a closed enum and
  // every enumerator is handled above (and -Wswitch fails the build if the
  // enum ever grows without a row); the guard keeps the return total. The
  // engaged primary is deliberate: kNoHoldings documents "no holding set,
  // or no primary", so this pairing is a shape the record's own docs
  // declare impossible — a canary flagging "the enum grew, a row is
  // missing — re-examine" in the data itself, rather than a silently
  // consistent-looking no-op. The SIM-028 D7 precedent: a defensive row is
  // recorded, not hidden.
  return {primaryId, ReconciliationOutcome::kNoHoldings, std::nullopt,
          std::nullopt};
}

} // namespace

void runDecisionLoop(WorldState &world) {
  // The canonical per-agent unit of work (D3): selection (the shipped
  // chain — sweep → collect → score → select → commit, atomic; the
  // decision's record is its events) followed by reconciliation (the
  // matrix), with SIM-029's recording layered on: every character the loop
  // visits produces exactly one kSelection or kHold record, and every
  // reconciliation row produces one kPlanReconciliation record (the
  // outcome records — plan failure, action interruption/failure — arrive
  // event-derived in phase 5, D6). SIM-043 (D5): the walk covers every
  // agent kind — threats run selection and reconciliation **unrecorded**
  // (the diagnostics store stays character-keyed; the appends are
  // kind-guarded). Ascending token order (the SIM-012 rule); cross-agent
  // isolation is structural — no agent's unit of work
  // reads another's holdings, pool entries, plans or knowledge.
  for (const AgentId agent : liveAgents(world)) {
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
    // SIM-029: the guard records *why* the turn was a no-op (the kHold
    // record) — its semantics are unchanged.
    const ObjectiveSet *set = world.objectives().findSet(world, agent);
    // The predicate is the hold's own shape (`== kSuspended`);
    // reconcilePrimary's suspended row uses `!= kActive`. Under the
    // holding invariant the two coincide — a terminal status cannot be
    // held — and the asymmetry is visible only in states the invariant
    // forbids (bug hunt round 2, F6): commenting it here is the honest
    // fix; unifying would make the guard hold states it was never scoped
    // to (a terminal holding is the manager's to reclaim, not a hold).
    if (set != nullptr && set->primary.has_value() &&
        set->primary->instance.status == ObjectiveStatus::kSuspended) {
      // The hold check itself is kind-agnostic (a threat has no order
      // channel, so nothing suspends it — the check is vacuous for
      // threats, D5); the record is character-only (D5).
      if (const std::optional<CharacterId> recorded =
              characterForDiagnostics(world, agent)) {
        world.diagnostics().appendHold(
            *recorded, world.now(),
            HoldRecord{set->primary->instance.id});
      }
      continue;
    }
    const SelectionDiagnostics pipeline =
        runDecisionSelectionTraced(world, agent);
    if (const std::optional<CharacterId> recorded =
            characterForDiagnostics(world, agent)) {
      world.diagnostics().appendSelection(*recorded, world.now(), pipeline);
    }
    const PlanReconciliationRecord reconciliation =
        reconcilePrimary(world, agent);
    if (const std::optional<CharacterId> recorded =
            characterForDiagnostics(world, agent)) {
      world.diagnostics().appendPlanReconciliation(
          *recorded, world.now(), reconciliation);
    }
  }
}

void installDecisionLoop(WorldState &world) {
  // The two reclamation handlers (D8). They stamp the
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

  // SIM-044 D7 (Q1-A): the retreat consumption — the pending-withdrawal
  // record clears when a kRetreat objective COMMITS for a threat. The
  // ObjectiveStarted subscription is the one hook every commit path
  // shares: generation-direct commit (a free slot), selection commit and
  // replacement all route through startObjective, which publishes it —
  // the completion/abandonment subscriptions above fire too late (the
  // debt is consumed at COMMIT, per D7: the record is present at
  // generation and collection, consumed only at commit). Kind-guarded:
  // the owner must resolve as a threat (the registry's try_get), the
  // objective must carry the kRetreat type, and the record is cleared
  // only when it still matches the committed objective's target (a
  // record overwritten by a newer attack in between keeps its debt).
  // Lifetime: set at the attack resolution (action_executor.cpp), cleared
  // here at the retreat objective's start — bounded by the commit, or by
  // the threat's death (the record dies with the entity), or by the next
  // attack overwriting it; there is no TTL (recorded).
  world.events().subscribe<ObjectiveStarted>(
      [](const ObjectiveStarted &event, WorldState &target) {
        // Latent: publish is phase-queued and insertion is synchronous
        // within the commit, so the entry is stored at delivery (phase
        // 5); a mid-phase resolveType<ObjectiveStarted> between the two
        // would silently skip this clear.
        const ObjectiveEntry *entry =
            target.objectives().find(target, event.objective);
        if (entry == nullptr ||
            entry->instance.definition.type != ObjectiveType::kRetreat) {
          return; // Not a retreat commitment: nothing to consume.
        }
        const RetreatTarget *retreat =
            std::get_if<RetreatTarget>(&entry->instance.target);
        if (retreat == nullptr) {
          return; // Malformed (out of contract): fail closed.
        }
        entt::entity entity{};
        if (!EntityRegistry::tokenToEntt(EntityId(event.owner), entity)) {
          return; // Unresolvable owner: nothing to clear.
        }
        if (ThreatState *state =
                target.entities().enttRegistry().try_get<ThreatState>(
                    entity)) {
          if (state->retreatFrom == retreat->entity) {
            state->retreatFrom = EntityId{}; // Invalid: no withdrawal owed.
          }
        }
      });

  // SIM-029 D6: the outcome records — event-derived. The events already
  // carry the complete structured payloads (the closed reason enums); the
  // subscriptions give them history in the store (the bus keeps none —
  // SIM-005). Delivery is phase 5, after every agent's phase-4 loop
  // records (the ordering is recorded in decision_diagnostics.hpp, not
  // hidden). The records mirror the payloads by value — this file includes
  // events.hpp; the diagnostics header deliberately does not.
  // SIM-043 (D5): the payloads' agent/actor fields are \c AgentId's; the
  // store stays character-keyed, so each subscription records **iff the
  // event's agent is a character** (the same guarded narrowing the loop's
  // appends use). A threat's plan failure or action ending publishes its
  // events (the chain's records) but appends nothing here.
  world.events().subscribe<PlanFailed>(
      [](const PlanFailed &event, WorldState &target) {
        if (const std::optional<CharacterId> recorded =
                characterForDiagnostics(target, event.agent)) {
          target.diagnostics().appendPlanFailure(
              *recorded, target.now(),
              PlanFailureRecord{event.objective, event.reason, event.noPlan,
                                event.invalidContext});
        }
      });
  world.events().subscribe<ActionInterrupted>(
      [](const ActionInterrupted &event, WorldState &target) {
        if (const std::optional<CharacterId> recorded =
                characterForDiagnostics(target, event.actor)) {
          target.diagnostics().appendActionInterrupted(
              *recorded, target.now(),
              ActionInterruptRecord{event.action, event.reason});
        }
      });
  world.events().subscribe<ActionFailed>(
      [](const ActionFailed &event, WorldState &target) {
        if (const std::optional<CharacterId> recorded =
                characterForDiagnostics(target, event.actor)) {
          target.diagnostics().appendActionFailed(
              *recorded, target.now(),
              ActionFailedRecord{event.action, event.reason});
        }
      });
}

} // namespace barricade