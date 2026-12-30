#pragma once

/// \file
/// \brief The decision loop: the per-turn composition that connects the
/// M2 decision pipeline (SIM-028).
///
/// \par What this is
/// The integration ticket's public surface: two free functions. \c
/// runDecisionLoop is the tenth canonical system (simulation.hpp's order)
/// — the per-turn walk over live **agents** (SIM-043: characters and
/// threats merge into one sorted walk) that runs each agent's unit of
/// work: selection (\c runDecisionSelectionTraced — the shipped SIM-023
/// chain plus SIM-029's record) followed by reconciliation (the matrix
/// below). The diagnostics records are character-only (SIM-043 D5 — the
/// store stays character-keyed; a threat's unit of work runs unrecorded).
/// \c installDecisionLoop subscribes the loop's thin bus handlers
/// — the orphan-reclamation discards (D8) and, since SIM-029, the three
/// diagnostics subscriptions (below) — once per world, before the first
/// resolve (the \c installActionExecutor precondition).
///
/// \par The integration composes shipped surfaces — it adds no new
/// mechanism
/// Every call the loop makes (the traced selection chain, \c replan, \c
/// checkPlanValidity, \c completeObjective, \c discardPlan, the manager
/// queries) ships and is tested; the loop's own code is policy — the
/// placement, the cadence, the reconciliation matrix, the deferral rules
/// and the diagnostics recording. SIM-028 introduced no value types, no
/// result enums, no \c WorldState members and no new event types; SIM-029
/// added the diagnostics store (a \c WorldState member) and its record
/// types — and still no new event types (the catalog is complete for every
/// moment the loop creates).
///
/// \par The unit of work (per agent, ascending token order)
/// 0. **The hold check** — an agent whose primary is suspended (a StayPut
///    hold, D9) is skipped entirely while the hold stands: the selector
///    filters suspended entries out of its collection, so with no eligible
///    incumbent it would promote a held or generated challenger over the
///    hold (SIM-023's promote-over-suspended behaviour is unchanged at the
///    API — the loop simply does not consult it during a hold). SIM-029:
///    the skip is recorded — a \c kHold diagnostic record carries the
///    suspended primary's id, so a trace explains the agent's silence.
/// 1. **Selection** — \c runDecisionSelectionTraced(world, agent) with the
///    default terms: the shipped chain (sweep → collect → score → select →
///    commit), atomic, plus SIM-029's pipeline record (the evaluated
///    entries, the exclusions with their filter reasons, the sweep diff,
///    every score with its breakdown, the suppressions, the decision). The
///    record is appended to the agent's diagnostic timeline; the decision
///    itself still reaches the world through its events (\c ObjectiveSelected
///    and the commit's manager events) — the store is the why-log beside
///    them (D7: write-only with respect to the simulation).
/// 2. **Reconciliation** — the matrix over the agent's **primary**
///    objective only (secondaries never execute — SIM-027 D3's ruling;
///    their plans stay inert). SIM-029: every row's outcome is recorded
///    (\c kPlanReconciliation — the row enum, the validity verdict when
///    the engaged row ran it, the replan result when the row called it):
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
/// \par Outcome records (SIM-029 D6) — event-derived
/// Plan failures and action interruptions/failures are recorded beside the
/// loop's own records: \c installDecisionLoop subscribes to \c PlanFailed,
/// \c ActionInterrupted and \c ActionFailed and appends their payloads to
/// the agent's diagnostic timeline. Delivery is phase 5 — after every
/// agent's phase-4 loop records — so a per-agent trace reads: decision
/// records, then outcome records (the ordering is recorded, not hidden).
/// The events already carried the complete structured payloads; the
/// subscriptions give them history (the bus keeps none — SIM-005).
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
/// The phase is tenth in phase 4 (after generation): it reads the turn's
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
/// The tenth canonical system (simulation.hpp). Walks the live **agents**
/// in ascending token order (SIM-043: the merged walk — characters and
/// threats interleave by token) and runs each agent's unit of work: \c
/// runDecisionSelectionTraced (the shipped selection chain, default terms,
/// plus SIM-029's record — appended to the agent's diagnostics ring, which
/// stays character-keyed: SIM-043 D5, a threat's run records nothing)
/// followed by the reconciliation matrix (the file documentation), whose
/// row is recorded the same way. Writes only decision state — objectives,
/// plans and enqueued events — plus the diagnostics records (write-only
/// with respect to the simulation, SIM-029 D7); never world state that
/// perception samples.
///
/// An agent whose **primary is suspended** (a StayPut hold, D9) is out of
/// the loop's reconsideration while the hold stands: selection is skipped
/// (the selector filters suspended entries out of its collection, so with
/// no eligible incumbent it would promote a held or generated challenger
/// over the hold — SIM-023's promote-over-suspended behaviour is unchanged
/// at the API, the loop simply does not consult it), and reconciliation
/// is the matrix's no-op suspended row anyway. The skip is recorded (SIM-029:
/// a \c kHold diagnostic carrying the suspended primary). Exits from the
/// hold all work through the order path (a same-type order replaces; a
/// different-type order inserts).
///
/// Does not throw and has no failure mode: every manager call it composes
/// is total over its inputs (rejections publish nothing and change
/// nothing), and the walk is over a sorted snapshot.
void runDecisionLoop(WorldState &world);

/// \brief Install the loop's bus handlers — once per world, before the
/// first resolve.
///
/// Subscribes five thin handlers (the \c installActionExecutor shape):
/// \c ObjectiveCompleted and \c ObjectiveAbandoned → \c discardPlan, the
/// orphan reclamation (D8); and — since SIM-029 — \c PlanFailed, \c
/// ActionInterrupted and \c ActionFailed → the diagnostics ring's outcome
/// records (the store's event-derived half). The discard publishes nothing
/// (the terminal event is the plan's discard record); the diagnostics
/// subscriptions write the store and nothing else. Call it **once per
/// world**, before the first \c EventBus::resolve (the bus has no
/// unsubscribe API — the \c installKnowledge precondition); double-
/// installing would double the handlers' calls (idempotent, but wasteful —
/// the diagnostics records would double).
///
/// Does not throw and has no failure mode: subscription cannot fail.
void installDecisionLoop(WorldState &world);

} // namespace barricade