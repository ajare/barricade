#pragma once

/// \file
/// \brief The decision loop: the per-turn composition that connects the
/// M2 decision pipeline (SIM-028).
///
/// \par What this is
/// The integration ticket's public surface: two free functions. \c
/// runDecisionLoop is the sixth canonical system (simulation.hpp's order)
/// — the per-turn walk over live characters that runs each agent's unit of
/// work: selection (\c runDecisionSelection, shipped by SIM-023) followed
/// by reconciliation (the matrix below). \c installDecisionLoop subscribes
/// the loop's two thin bus handlers — the orphan-reclamation discard
/// (D8) — once per world, before the first resolve (the
/// \c installActionExecutor precondition).
///
/// \par The integration composes shipped surfaces — it adds no new
/// mechanism
/// Every call the loop makes (\c runDecisionSelection, \c replan, \c
/// checkPlanValidity, \c completeObjective, \c discardPlan, the manager
/// queries) ships and is tested; the loop's own code is policy — the
/// placement, the cadence, the reconciliation matrix and the deferral
/// rules. It introduces no value types, no result enums, no \c WorldState
/// members and no new event types (the catalog is complete for every
/// moment the loop creates).
///
/// \par The unit of work (per agent, ascending token order)
/// 0. **The hold check** — an agent whose primary is suspended (a StayPut
///    hold, D9) is skipped entirely while the hold stands: the selector
///    filters suspended entries out of its collection, so with no eligible
///    incumbent it would promote a held or generated challenger over the
///    hold (SIM-023's promote-over-suspended behaviour is unchanged at the
///    API — the loop simply does not consult it during a hold).
/// 1. **Selection** — \c runDecisionSelection(world, agent) with the
///    default terms: the shipped chain (sweep → collect → score → select →
///    commit), atomic. The decision it returns is not consumed — the
///    events are the record (\c ObjectiveSelected and the commit's manager
///    events); the loop has no use for the value (first-consumer rule).
/// 2. **Reconciliation** — the matrix over the agent's **primary**
///    objective only (secondaries never execute — SIM-027 D3's ruling;
///    their plans stay inert):
///
/// | Primary objective state        | Loop action                                  |
/// |--------------------------------|----------------------------------------------|
/// | \c kActive, no plan            | \c replan — the initial plan                 |
/// | \c kActive, \c kEngaged plan,  | nothing — the record at hand is being        |
/// |   record in flight             | consumed (SIM-027 §3.10's rule)              |
/// | \c kActive, \c kEngaged plan,  | \c replan — staleness is what replanning     |
/// |   \c kStaleAssumption          | fixes (also full follow-tracking)            |
/// | \c kActive, \c kFailed plan    | \c replan — the recovery path (the world may |
/// |                                | have changed). Well-typed: held + \c kActive |
/// |                                | + \c kFailed ⇒ \c kPersistent (the           |
/// |                                | differential ended the transient ones)       |
/// | plan \c kCompleted             | \c completeObjective — the done-judgement    |
/// |                                | composition (SIM-027 D13); the discard       |
/// |                                | handler reclaims the plan in phase 5         |
/// | plan \c kInterrupted           | \c replan — defensive totality (unreachable  |
/// |                                | from the automatic loop)                     |
/// | suspended / no primary / dead  | nothing                                      |
/// | owner                          |                                              |
///
/// \c kObjectiveInvalid cannot arise in the stale row: the chain's sweep
/// ended invalid holdings before selection ran.
///
/// \par Give-up policy: none — stateless silent retry
/// A persistently unattainable goal retries every turn; the repeat
/// publishes **nothing** (\c failPlan's guard: "a failed plan is already
/// failed", and the no-plan precondition fails for a planless objective —
/// rejections publish nothing), so there is no event spam; the cost is one
/// bounded search per turn (\c PlanningBounds caps it). The system
/// self-heals without it: selection switches away from dead weight when a
/// better challenger exists (the margin hysteresis keeps the switch
/// sticky). The silent finding — the planner's verdict is invisible in the
/// event stream — is recorded as a limitation; SIM-029 can surface it from
/// queries.
///
/// \par Orphan reclamation (D8)
/// \c installDecisionLoop subscribes \c ObjectiveCompleted and \c
/// ObjectiveAbandoned → \c discardPlan(objective). Delivered in phase 5,
/// the turn the objective ends; the discard publishes nothing (the
/// terminal event *is* the plan's discard record — SIM-026 D8). It covers
/// the automatic ending sites uniformly — sweep, replacement, completion,
/// the persistence differential (whose internal discard makes the handler's
/// a no-op erase) — because the loop cannot enumerate plans (the manager
/// exposes no iteration) and cannot observe every ending site. (Owner death
/// is *not* covered: \c purgeAgent has no shipped caller — the lifecycle
/// bridge does not yet connect death to reclamation; the leak is invisible
/// — every query filters dead owners — and recorded as a limitation.)
///
/// \par Placement and the turn (D1, D2)
/// The phase is sixth in phase 4 (after generation): it reads the turn's
/// **finalized** facts — positions, door states and movement outcomes
/// after \c updateMovement and \c updateActions — so decisions and
/// planning act on the most recent authoritative state, and generation's
/// output feeds selection the same turn. It writes only decision state
/// (objectives, plans, enqueued events), never world state that perception
/// samples, so SIM-016's fairness argument extends unchanged. The cost: a
/// plan engaged this turn starts its first step **next turn** — the
/// one-turn-lagged execution SIM-027 pre-blessed. The belief lag (decisions
/// read knowledge at most one turn old — phase-5 installation) is accepted;
/// no scheduler change.
///
/// \par Determinism
/// Ascending token order everywhere (the SIM-012 rule, explicit sort);
/// fixed check orders (the matrix's rows are a switch; the interpreter's
/// validation ladder is ordered); no RNG; no clock reads (selection,
/// validity, replan and completion are all clock-free); ordered \c
/// std::map storage throughout; cross-agent isolation is structural (no
/// agent's unit of work reads another's decision state). Identical setups
/// and identical order sequences produce bit-identical state and event
/// streams.
///
/// \par Scope boundaries
/// Character-scoped this milestone (the movement system's scope rule):
/// threat decisioning (SIM-039/043) plans through the same \c
/// PlanningContext with their own \c KnowledgeBase — generalising the walk
/// is that ticket's first step. No give-up vocabulary, no cooldowns, no
/// auto-suspension, no demotion API, no follow order kind (deferred — the
/// fail-closed visit in orders.hpp is the extensibility guard). See
/// docs/systems/decision-loop.md and
/// docs/proposals/sim-028-integration.md.

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

/// \brief Run the decision phase: selection + reconciliation, per agent.
///
/// The sixth canonical system (simulation.hpp). Walks the live characters
/// in ascending token order and runs each agent's unit of work: \c
/// runDecisionSelection (the shipped selection chain, default terms)
/// followed by the reconciliation matrix (the file documentation). Writes
/// only decision state — objectives, plans and enqueued events — never
/// world state that perception samples.
///
/// An agent whose **primary is suspended** (a StayPut hold, D9) is out of
/// the loop's reconsideration while the hold stands: selection is skipped
/// (the selector filters suspended entries out of its collection, so with
/// no eligible incumbent it would promote a held or generated challenger
/// over the hold — SIM-023's promote-over-suspended behaviour is unchanged
/// at the API, the loop simply does not consult it), and reconciliation
/// is the matrix's no-op suspended row anyway. Exits from the hold all
/// work through the order path (a same-type order replaces; a
/// different-type order inserts).
///
/// Does not throw and has no failure mode: every manager call it composes
/// is total over its inputs (rejections publish nothing and change
/// nothing), and the walk is over a sorted snapshot.
void runDecisionLoop(WorldState &world);

/// \brief Install the loop's bus handlers — once per world, before the
/// first resolve.
///
/// Subscribes two thin handlers (the \c installActionExecutor shape):
/// \c ObjectiveCompleted and \c ObjectiveAbandoned → \c discardPlan, the
/// orphan reclamation (D8). The discard publishes nothing (the terminal
/// event is the plan's discard record). Call it **once per world**, before
/// the first \c EventBus::resolve (the bus has no unsubscribe API — the
/// \c installKnowledge precondition); double-installing would double the
/// discard calls (idempotent, but wasteful).
///
/// Does not throw and has no failure mode: subscription cannot fail.
void installDecisionLoop(WorldState &world);

} // namespace barricade