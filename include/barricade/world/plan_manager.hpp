// ---------------------------------------------------------------------------
// SIM-026: plan management — the M2 decision chain's sixth stage.
//
// \par What this is
// SIM-025's product is a `Plan`: inert data, the planner's proposed
// sequence, pure by construction. This header is where the plan stops
// being a return value and becomes **state with a lifecycle**: a managed
// plan (`ManagedPlan` — the planner's value plus the current action index
// and a lifecycle state), a per-world `PlanManager` that stores them and
// owns the rules over time — engagement, interruption, resumption,
// completion, failure and replanning — and a two-lens validity query that
// tells the caller when a plan's knowledge assumptions have gone stale.
// See docs/proposals/sim-026-plan-management.md and
// docs/systems/planning.md.
//
// The triad (plan principle 6) stays distinct in code as well as
// vocabulary: the objective is the durable *why* (SIM-018/019), the plan
// is the proposed sequence (SIM-025, stored here), the action is the
// concrete operation (SIM-024, executed by SIM-027). This header includes
// no execution surface — `ManagedPlan` cannot hold an action instance —
// and reaches the objective layer only through its manager's API.
//
// \par The lifecycle (the transition table is the spec)
// \code
// operation                 from                          to
// engage                    — (creates)                   kEngaged
// engage (replace)          kEngaged/kInterrupted/kFailed kEngaged (fresh)
// engage (empty plan)       — or replaceable              kCompleted (D10)
// advanceStep               kEngaged                      kEngaged (step+1)
// advanceStep (last step)   kEngaged                      kCompleted
// completePlan              kEngaged                      kCompleted
// interruptPlan(reason)     kEngaged                      kInterrupted
// resumePlan                kInterrupted                  kEngaged (index kept)
// failPlan(reason)          kEngaged/kInterrupted         kFailed (+D9 bridge)
// replan                    —/kEngaged/kInterrupted/kFailed kEngaged (fresh)
// discardPlan               any                           erased
// \endcode
// `kCompleted` absorbs every further transition; `kFailed` is
// re-plannable but never resumable or advanceable. Plan state and
// objective status are independent: no operation moves both, except the
// single persistence-differential bridge at plan failure (D9) — a
// failed plan ends a `kTransient` objective and is survived by a
// `kPersistent` one, so **a failed plan is not an abandoned objective**.
//
// \par Reasoned removal (AC4, structural)
// There is no automatic discard anywhere in the manager — no TTL, no
// sweep, no invalidity-triggered cleanup, no terminal-objective reaper.
// Every operation that discards or replaces a plan takes a closed reason
// and every meaningful removal publishes an event; `discardPlan` is the
// bare cleanup primitive, for the one case where the record already
// exists: the objective has ended, and *its* terminal event is the
// plan's discard record. The API has no reason-less removal overload.
//
// \par Determinism
// Fixed check orders per operation (first failure wins; the same bad
// input always reports the same value), ordered `std::map` storage keyed
// by typed ids, no RNG, no clock reads (no timestamps are stored), no
// unordered containers in any decision path, and a single world read per
// operation (principle 9's snapshot at the manager tier; processing-order
// fairness is the caller's — SIM-028 invokes in the turn's decision
// phase). Two identically built worlds driven by the same operation
// sequence produce identical state and an identical event stream.
//
// \par Scope boundaries
// No execution (SIM-027): no `MovementState` write, no action start, no
// precondition validation — `advanceStep`/`failPlan` are the executor's
// inputs, not execution. No integration (SIM-028): the manager never
// self-invokes `replan`, never watches, never auto-composes with the
// objective lifecycle. No diagnostics records (SIM-029): the events and
// closed reason codes are stable keys; writing records from them is that
// ticket's. SIM-043 completed the agent domain here: `engage` and
// `checkPlanValidity` take an `AgentId` (as `PlanningContext` does), and
// the plan layer no longer narrows owners to characters.
//
// \par Include rules (the graph D1 made legal)
// This header includes `plan.hpp` (the vocabulary), `ids.hpp` and
// `objective_instance.hpp` (the validity enum it reports) — and *never*
// `events.hpp` (the catalog depends on vocabulary, one way; the `.cpp`
// publishes), `goap_planner.hpp` (replan's planner call lives in the
// `.cpp`), or `world_state.hpp` (forward-declared; the methods take it
// by reference, the house's query posture). `WorldState` holds this
// manager by value (SIM-019's pattern) without any cycle: nothing here
// re-enters `world_state.hpp`.
// ---------------------------------------------------------------------------

#ifndef BARRICADE_WORLD_PLAN_MANAGER_HPP
#define BARRICADE_WORLD_PLAN_MANAGER_HPP

#include "barricade/core/ids.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/plan.hpp"

#include <cstddef>
#include <map>
#include <type_traits>

namespace barricade {

class WorldState; ///< Methods below take it by reference only.

// ---------------------------------------------------------------------------
// The managed plan (D2)
// ---------------------------------------------------------------------------

/// \brief A plan under management: the planner's product plus the
/// management state around it — the ticket's "Plan, current action index
/// and PlanManager" in one value.
///
/// A plain aggregate: the plan value is the planner's inert product held
/// by value, \c currentStep is the pursuit position, \c state is the
/// lifecycle position. Deliberately **not** trivially copyable (the
/// `Plan` holds vectors) — recorded deviation from `ObjectiveEntry`'s
/// structural assert, inherent to storing the planner's product.
///
/// Deliberately absent, per the SIM-018 "waits for its first consumer"
/// rule: an owner field (the owner is the objective instance's, derived
/// through the holding lookup — one source of truth), an engagement
/// timestamp (no clock read exists in any operation; SIM-029 can request
/// one), interruption history and a stored failure reason (reasons ride
/// the events and are stored nowhere else — the `ObjectiveAbandonReason`
/// channel rule).
struct ManagedPlan {
  Plan plan;                   ///< The planner's product, by value.
  std::size_t currentStep = 0; ///< The step pursued **next**: the index
                               ///< of the step being pursued; equals
                               ///< \c plan.steps.size() when every step
                               ///< is consumed (the completion condition).
                               ///< An empty plan never rests at an index —
                               ///< it completes at engage (D10). An
                               ///< explicit \c completePlan report leaves
                               ///< the index where pursuit stopped (it
                               ///< consumes no steps); \c kCompleted
                               ///< absorbs every operation, so the index
                               ///< is not read again.
  PlanState state = PlanState::kEngaged; ///< Lifecycle position (plan.hpp).
};

static_assert(std::is_aggregate_v<ManagedPlan>,
              "ManagedPlan must be a pure aggregate: every field is data, "
              "supplied by the manager's operations — no constructor, no "
              "behaviour");

// ---------------------------------------------------------------------------
// Failure payload (D9's refinement of the proposal's signature)
// ---------------------------------------------------------------------------

/// \brief The failure input to \c PlanManager::failPlan: the closed
/// reason plus the planner's sub-reason where applicable.
///
/// The struct carries SIM-025's structured diagnostics posture onto the
/// failure signal: a replan-mapped failure passes the planner's
/// \c NoPlanReason / \c InvalidContextReason through to the \c PlanFailed
/// event, so SIM-029's records cite structured keys without string
/// parsing; a direct failure (SIM-027's \c kExecutionFailed) passes
/// nothing — the sub-reason fields are meaningful per \c reason only,
/// and their defaults are never read for non-planner reasons.
struct PlanFailure {
  PlanFailureReason reason = PlanFailureReason::kExecutionFailed;
  NoPlanReason noPlan = NoPlanReason::kGoalUnsupported; ///< Meaningful
    /// iff \c reason is \c kPlannerNoPlan.
  InvalidContextReason invalidContext =
      InvalidContextReason::kUnknownAgent; ///< Meaningful iff \c reason is
    /// \c kPlannerInvalidContext.
};

// ---------------------------------------------------------------------------
// Result enums (closed, success-first — the OrderResult/PathResult/
// ObjectiveHoldResult pattern; every rejection class names a fixed
// check-order step, so the same bad input always reports the same value)
// ---------------------------------------------------------------------------

/// \brief The outcome of \c PlanManager::engage.
///
/// The rejection classes mirror the engagement check order (D4): agent →
/// plan identity → holding → status → absorb. Nothing is stored or
/// published before the checks pass; a rejected engagement touches no
/// state.
enum class PlanEngageResult {
  kEngaged,                 ///< The plan engaged (empty plans complete at
                            ///< engage — D10; a replacement publishes
                            ///< \c PlanReplanned first).
  kUnknownAgent,            ///< The agent does not resolve to a live
                            ///< agent (the \c interpretOrder /
                            ///< \c insertObjective precedent; SIM-043
                            ///< widened the guard to agents).
  kInvalidPlan,             ///< The plan's \c objectiveId is the invalid
                            ///< sentinel, or a step's \c ActionId does not
                            ///< resolve in the registry (identity only —
                            ///< preconditions are validated at action
                            ///< start, SIM-027).
  kUnknownObjective,        ///< The objective is not held (or its owner
                            ///< is dead — the holding is invisible).
  kObjectiveOwnerMismatch,  ///< The objective is held — but by another
                            ///< agent (the association is per-agent).
  kObjectiveNotActive,      ///< The objective is suspended (or terminal):
                            ///< a suspended objective is not pursued, so
                            ///< it has no engaging plan (the caller
                            ///< resumes first — composition, not
                            ///< auto-transition).
  kWrongState,              ///< The objective's existing plan absorbs: it
                            ///< is \c kCompleted (the terminal rule, D3 —
                            ///< a completed plan is a completed fact;
                            ///< engaging a fresh plan over it is
                            ///< out of contract, SIM-068's territory).
};

/// \brief The outcome of \c PlanManager::advanceStep.
///
/// \c kWrongState covers both the state guard (the plan is not engaged)
/// and its precondition (no managed plan exists — no plan is not an
/// engaged plan); a completed plan absorbs every further advance.
enum class PlanAdvanceResult {
  kAdvanced,   ///< The index moved forward; steps remain.
  kCompleted,  ///< The last step was consumed: the plan completed and
               ///< \c PlanCompleted published.
  kWrongState, ///< No managed plan, or not \c kEngaged.
  kUnknownObjective, ///< The objective is not held (dead owner invisible).
};

/// \brief The outcome of \c PlanManager::completePlan — the explicit
/// completion report (the executor's judgement; SIM-018's rule honoured:
/// completion is the outcome of pursuit, never automatic). \c kWrongState
/// covers the state guard and the no-plan precondition.
enum class PlanCompleteResult {
  kCompleted, ///< The plan completed; \c PlanCompleted published.
  kWrongState, ///< No managed plan, or not \c kEngaged.
  kUnknownObjective, ///< The objective is not held.
};

/// \brief The outcome of \c PlanManager::interruptPlan. The plan and its
/// index are preserved intact; the objective is untouched (AC2,
/// structural — interruption has no call into the objective layer).
enum class PlanInterruptResult {
  kInterrupted, ///< The plan was interrupted; \c PlanInterrupted published.
  kWrongState,  ///< No managed plan, or not \c kEngaged.
  kUnknownObjective, ///< The objective is not held.
};

/// \brief The outcome of \c PlanManager::resumePlan — mechanical, never
/// re-checking validity (SIM-018's composed posture: the caller composes
/// \c checkPlanValidity around its own resume policy). \c kWrongState
/// covers the state guard and the no-plan precondition.
enum class PlanResumeResult {
  kResumed, ///< The plan resumed at its preserved index; \c PlanResumed
            ///< published.
  kWrongState, ///< No managed plan, or not \c kInterrupted.
  kUnknownObjective, ///< The objective is not held.
};

/// \brief The outcome of \c PlanManager::failPlan. \c kWrongState covers
/// the state guard (only \c kEngaged/\c kInterrupted fail — a completed
/// plan has nothing to fail, a failed plan is already failed) and the
/// no-plan precondition. The persistence differential (D9) runs on
/// \c kFailed: a \c kTransient objective is then abandoned
/// (\c ObjectiveAbandoned with \c kPlanFailed, published after
/// \c PlanFailed) and its plan discarded; a \c kPersistent objective is
/// untouched.
enum class PlanFailResult {
  kFailed,      ///< The plan failed; \c PlanFailed published (and the
                ///< differential ran — the objective's ending, if any,
                ///< publishes \c ObjectiveAbandoned after it).
  kWrongState,  ///< No managed plan, or not \c kEngaged/\c kInterrupted.
  kUnknownObjective, ///< The objective is not held.
};

/// \brief The outcome of \c PlanManager::replan.
///
/// The check order: holding → status → absorb → objective validity →
/// planner. The absorb and validity guards run **before** the planner
/// call: a completed plan absorbs (D3 — no replan of a completed fact),
/// and an invalid objective is not planned for (the caller composes the
/// abandon path) — neither consumes a search. A planner failure maps
/// onto the failure signal (\c failPlan with the matching \c PlanFailure),
/// so the plan ends \c kFailed with \c PlanFailed published — and when no
/// managed plan existed to fail, nothing is stored and nothing published
/// (the planner's verdict is the finding; the result value reports it).
enum class PlanReplanResult {
  kReplanned, ///< A fresh plan engaged (an empty one completes at once —
              ///< D10; a replacement published \c PlanReplanned first).
  kUnknownObjective, ///< The objective is not held (dead owner invisible).
  kObjectiveNotActive, ///< The objective is suspended: a suspended
                       ///< objective is not pursued (engage's rule, D4 —
                       ///< replan is total over the same contract).
  kWrongState,      ///< The existing plan absorbs: it is \c kCompleted
                    ///< (D3's terminal rule). No planner call.
  kObjectiveInvalid, ///< \c checkObjectiveValidity failed; no planner
                     ///< call; plan state untouched.
  kPlannerNoPlan,    ///< The planner returned \c kNoPlan — the plan
                     ///< failed with the planner's \c NoPlanReason (when
                     ///< a plan existed to fail).
  kPlannerInvalidContext, ///< The planner returned \c kInvalidContext (a
                          ///< caller bug, fail-closed) — the plan failed
                          ///< with the planner's \c InvalidContextReason.
};

// ---------------------------------------------------------------------------
// Validity (D5) — a const query, separate from ending
// ---------------------------------------------------------------------------

/// \brief The plan's validity verdict — closed enum, one value per class.
///
/// \c kValid is the only non-invalid value. Staleness is a **replan
/// signal**, never a failure and never an invalidation: objectives.md's
/// "target movement never invalidates — replanning, not invalidation",
/// made operational. An invalid verdict ends nothing — SIM-018's
/// identify/terminate separation, inherited: the caller composes the
/// objective-layer abandon path around it.
enum class PlanValidity {
  kValid,             ///< The objective is valid and every assumption
                      ///< still matches the agent's knowledge.
  kStaleAssumption,   ///< A recorded knowledge dependency no longer
                      ///< matches belief (the index names the first
                      ///< stale one — replan, do not discard).
  kObjectiveInvalid,  ///< The objective failed \c checkObjectiveValidity
                      ///< — or is not held at all (fail-closed: a plan
                      ///< whose objective is gone cannot be valid; the
                      ///< \c objective payload is meaningful only when the
                      ///< holding resolved).
};

/// \brief The validity query's result: verdict plus the applicable
/// payloads. Meaningful per \c validity: \c assumption indexes
/// \c plan.plan.assumptions iff \c kStaleAssumption; \c objective carries
/// SIM-018's verdict iff the holding resolved and the verdict is
/// \c kObjectiveInvalid (default \c kValid otherwise — no verdict was
/// rendered).
struct PlanValidityCheck {
  PlanValidity validity = PlanValidity::kValid;
  std::size_t assumption = 0; ///< First stale assumption's index.
  ObjectiveValidity objective = ObjectiveValidity::kValid; ///< SIM-018's
    /// world-lens verdict (objective_instance.hpp).
};

/// \brief The plan's validity against the live world and the agent's
/// knowledge — a const query: never mutates, never publishes, never
/// caches (a cache would be a second source of truth; SIM-018's query
/// posture inherited).
///
/// Two lenses, checked in fixed order — objective first, then assumptions
/// by index (first stale wins):
///
/// 1. **World lens (identification)** — \c checkObjectiveValidity on the
///    plan's objective instance (SIM-018's query, delegated, unchanged):
///    an invalidated target makes the plan invalid. The objective is
///    located through the holding lookup; not held (or owned by another
///    agent) → \c kObjectiveInvalid, fail-closed.
/// 2. **Knowledge lens (assumptions)** — each \c Assumption re-read
///    against \c agent's \c KnowledgeBase only (plan principle 5; the
///    planner's own boundary, applied in reverse): a \c kEntity
///    assumption is stale iff the entity is no longer known
///    (\c findKnownEntity null) **or** its \c lastKnownRoom differs from
///    the room grounding assumed; the reserved \c kRoom kind is stale iff
///    \c knowsRoom fails (no M2 mapping emits it — the rule is total
///    anyway).
///
/// What the query deliberately does **not** do: no physical checks (door
/// states are world-lens constraints re-read at execution — SIM-025's
/// ruling), no staleness ageing (SIM-014 owns it; a belief that *changed*
/// is checked, a belief that merely *aged* is not), and no termination
/// (invalidity identified here ends nothing).
PlanValidityCheck checkPlanValidity(const WorldState &world,
                                    AgentId agent,
                                    const ManagedPlan &plan);

// ---------------------------------------------------------------------------
// The manager (D6, D12)
// ---------------------------------------------------------------------------

/// \brief Per-world plan management: storage, the lifecycle operations,
/// and the rules over them.
///
/// Held by value inside \c WorldState (one owner per state category —
/// SIM-019's pattern); reached through \c WorldState::plans(). Non-copyable
/// and non-movable (all four special members deleted, the
/// \c WorldState/\c ObjectiveManager precedent — a copied manager would
/// duplicate authority). Default construction yields the empty state.
///
/// \par Method posture
/// Every fallible operation takes \c WorldState & first (the house's
/// system-entry style) and resolves the objective's holding before
/// touching plan state — the event payloads need the owner, and a dead
/// owner's holding is invisible (\c kUnknownObjective, fail-closed;
/// orphaned plans are SIM-068's invariant territory). State guards are
/// per the transition table (file header); rejections change nothing and
/// publish nothing. Events publish **after** state is populated (the
/// channel rule): a delivered event always describes a made state.
///
/// \par What the manager never does
/// No automatic discard of any kind (D8 — no TTL, no sweep, no
/// invalidity-triggered cleanup, no terminal-objective reaper); no
/// objective-status writes except the single persistence-differential
/// bridge at plan failure (D9); no self-invoked replanning (the *when* is
/// the caller's — SIM-028's composition; the *how* is here); no execution
/// (SIM-027's).
class PlanManager {
public:
  /// \brief Default construction: the empty state.
  ///
  /// Explicitly defaulted — deleting the copy/move operations below
  /// suppresses the implicit default constructor, and the manager is held
  /// by value inside \c WorldState (which default-constructs its members).
  PlanManager() = default;

  PlanManager(const PlanManager &) = delete;
  PlanManager &operator=(const PlanManager &) = delete;
  PlanManager(PlanManager &&) = delete;
  PlanManager &operator=(PlanManager &&) = delete;

  /// \brief Engage a plan for an objective — the creation contract (D4).
  ///
  /// Fixed check order (first failure wins; nothing stored or published
  /// before the checks pass):
  /// 1. **Agent** — \c findAgent resolves a live agent (the
  ///    \c interpretOrder / \c insertObjective precedent: an agent
  ///    operation never acts on an invalid, stale or non-agent token).
  /// 2. **Plan identity** — \c plan.objectiveId is not the invalid
  ///    sentinel; every step's \c ActionId resolves in the world's action
  ///    registry. *Identity, not semantics*: preconditions and effects are
  ///    validated at action start by the executor (SIM-027's
  ///    validate-once posture); a plan whose steps resolve is engageable
  ///    even if a precondition would fail today.
  /// 3. **Holding** — the objective is held by *that* agent (dead-owner
  ///    holdings invisible → \c kUnknownObjective; another agent's
  ///    holding → \c kObjectiveOwnerMismatch — the association is
  ///    per-agent, AC1's "associated with an objective" read the way
  ///    holdings are).
  /// 4. **Status** — the objective is \c kActive (a suspended objective
  ///    is not pursued, so it has no engaging plan; the caller resumes
  ///    first — composition, not auto-transition).
  /// 5. **Absorb** — an existing plan for the objective absorbs if it is
  ///    \c kCompleted (D3's terminal rule: a completed plan is a
  ///    completed fact; engaging over it is out of contract).
  ///
  /// On success the plan engages at step 0. Over an existing plan it
  /// **replaces** it: the old plan is discarded and \c PlanReplanned
  /// records the replacement **before** \c PlanEngaged (every
  /// replacement is recorded, whoever initiated it — D8). An empty plan
  /// (`kStay`'s already-satisfied goal) engages to \c kCompleted at once
  /// (D10): \c PlanEngaged then \c PlanCompleted. The objective's
  /// completion report (\c completeObjective) remains the caller's
  /// composed action — the manager reports plan facts, never objective
  /// facts (except D9's bridge).
  ///
  /// \param world the world state (agent validation, registry identity
  ///   checks, holding lookup, event publication)
  /// \param agent whose agent engages the plan (must be the objective's
  ///   owner)
  /// \param plan the planner's product (SIM-025's value; held by value)
  PlanEngageResult engage(WorldState &world, AgentId agent,
                          const Plan &plan);

  /// \brief Advance the current action index by one — the executor's
  /// input (SIM-027), guarded to \c kEngaged.
  ///
  /// Moves \c currentStep forward and applies the completion condition:
  /// reaching \c plan.steps.size() transitions to \c kCompleted and
  /// publishes \c PlanCompleted. The operation **never validates an
  /// action** — whether step \c i could execute (preconditions against
  /// authoritative state, interruption policy, world changes under the
  /// plan) is SIM-027's start-of-action validation; the manager is a
  /// ledger of pursuit position, not a gatekeeper of execution.
  PlanAdvanceResult advanceStep(WorldState &world, ObjectiveId objectiveId);

  /// \brief Complete the plan explicitly — the completion report.
  ///
  /// The executor's judgement channel (SIM-018's rule: completion is the
  /// outcome of pursuit, its explicit report — never automatic). Guards
  /// to \c kEngaged; publishes \c PlanCompleted. Reporting the
  /// *objective's* completion (\c completeObjective) is the caller's
  /// composed action, never this operation's.
  PlanCompleteResult completePlan(WorldState &world, ObjectiveId objectiveId);

  /// \brief Interrupt the plan (AC2) — set aside, never diminished.
  ///
  /// The plan and its \c currentStep survive intact; the objective is
  /// **untouched** — interruption has no call into the objective layer
  /// (AC2, "plan interruption does not automatically discard the
  /// objective", structural: the code path contains no such call). The
  /// reason rides the \c PlanInterrupted event and is stored nowhere
  /// else. Whether a *running action* may stop mid-flight is
  /// \c ActionInterruptionPolicy's business (SIM-024's data, SIM-027's
  /// enforcement) — plan-level interruption is unconditional: a plan is
  /// not an action (plan principle 6).
  PlanInterruptResult interruptPlan(WorldState &world,
                                    ObjectiveId objectiveId,
                                    PlanInterruptReason reason);

  /// \brief Resume an interrupted plan — mechanical, index preserved.
  ///
  /// Never re-checks validity (SIM-018's composed posture: the caller
  /// composes \c checkPlanValidity around its own resume policy; an
  /// interruption cycle is never a hidden destruction path *or* a hidden
  /// replanning path). Guards to \c kInterrupted.
  PlanResumeResult resumePlan(WorldState &world, ObjectiveId objectiveId);

  /// \brief Fail the plan — the plan-failure signal (D9).
  ///
  /// Guards to \c kEngaged/\c kInterrupted (a completed plan has nothing
  /// to fail; a failed plan is already failed), sets \c kFailed and
  /// publishes \c PlanFailed (the reason + the planner's sub-reason where
  /// applicable), then applies the **persistence differential** — the
  /// semantics objectives.md dated to SIM-026/027:
  ///
  /// - \c kPersistent objective: **nothing further** — the objective is
  ///   untouched and still held, the plan sits failed, reconsiderable by
  ///   \c replan. A failed plan has not abandoned anything.
  /// - \c kTransient objective: delegate \c
  ///   ObjectiveManager::abandonObjective(\c kPlanFailed) — the enum
  ///   value SIM-018's D7 reserved — and discard the plan entry on
  ///   \c kApplied. Event order is fixed: \c PlanFailed first (the plan
  ///   fact), \c ObjectiveAbandoned after (the objective fact — cause
  ///   before effect).
  ///
  /// The bridge exists exactly once, in this operation: "a failed plan is
  /// never silently an abandoned objective" is checkable (SIM-068), not
  /// aspirational. SIM-027 feeds the same signal from execution
  /// (\c kExecutionFailed); the rule does not move.
  PlanFailResult failPlan(WorldState &world, ObjectiveId objectiveId,
                          const PlanFailure &failure);

  /// \brief Replan: discard the current plan and engage a fresh one (D7).
  ///
  /// The manager owns the *how*; the caller owns the *when* — the manager
  /// never self-invokes this, watches, or auto-triggers (planning.md's
  /// "SIM-026 decides when to call it again", read at the right tier:
  /// the planner never self-invokes; the decision-loop policy is
  /// SIM-028's composition).
  ///
  /// Fixed sequence: resolve the holding (dead owner invisible →
  /// \c kUnknownObjective) → status \c kActive required (engage's rule —
  /// a suspended objective is not pursued) → absorb guard (an existing
  /// \c kCompleted plan absorbs — D3; no planner call) →
  /// \c checkObjectiveValidity: invalid → \c kObjectiveInvalid, **no
  /// planner call** (don't plan for a dead objective; the caller composes
  /// the abandon path) → build the \c PlanningContext from \c WorldState
  /// alone (the instance's owner/type/target/id;
  /// \c world.environment().navigation() — the Environment owns the
  /// graph, rebuilt on compile; default bounds) → \c GOAPPlanner::plan →
  /// map:
  ///
  /// - \c kSuccess → engage (the replacement records via
  ///   \c PlanReplanned + \c PlanEngaged; an empty plan completes at
  ///   engage — D10).
  /// - \c kNoPlan → \c failPlan(\c kPlannerNoPlan) carrying the
  ///   planner's \c NoPlanReason.
  /// - \c kInvalidContext → \c failPlan(\c kPlannerInvalidContext)
  ///   carrying the planner's \c InvalidContextReason — a malformed
  ///   context is a caller bug, fail-closed, and the failure is still
  ///   *recorded* rather than swallowed.
  ///
  /// Assumption staleness is **not** a replan blocker — staleness is
  /// exactly what replanning fixes (the caller may replan without
  /// checking, or compose \c checkPlanValidity first; both are honest).
  /// When no managed plan existed and the planner fails, nothing is
  /// stored and nothing published (the planner's verdict is the finding;
  /// the result value reports it).
  PlanReplanResult replan(WorldState &world, ObjectiveId objectiveId);

  /// \brief Discard a plan — the bare cleanup primitive (D8).
  ///
  /// Erasure only: no event, no checks, no world access. Its contract:
  /// the objective has ended (completed, abandoned, reclaimed) and *its*
  /// terminal event is the plan's discard record — the reason channel
  /// already exists, so none is invented here (the
  /// \c ObjectiveAbandonReason precedent: the reason rides an event and
  /// is stored nowhere else). A caller that discards a valid plan while
  /// its objective is live is out of contract; SIM-068's invariant check
  /// is where that assumption gets recorded. Orphaned plans (objective
  /// gone) are the one case every operation cannot reach (they read as
  /// \c kUnknownObjective everywhere else) — this is their exit.
  void discardPlan(ObjectiveId objectiveId);

  /// \brief One managed plan by objective id — const form.
  ///
  /// Null when no plan is managed for the id, **or** when the objective
  /// is not held (dead-owner invisibility, transitively — the holding
  /// lookup filters; an orphaned plan is invisible here and \c
  /// discardPlan's to erase). Pointer stability: the returned pointer
  /// remains valid until that plan is replaced or discarded (the
  /// \c ObjectiveManager::find contract, mirrored).
  const ManagedPlan *find(const WorldState &world,
                          ObjectiveId objectiveId) const noexcept;

  /// \brief One managed plan by objective id — mutable form.
  ///
  /// The same lookup, handing out storage for **consumer-owned writes**
  /// — sanctioned for consumer-owned fields on the stored plan (SIM-027's
  /// progress-style writes). Writes to \c plan.objective, \c state or
  /// the lifecycle fields through it are **out of contract**: they bypass
  /// the manager's rules and void its invariants (SIM-068 records that
  /// assumption). The boundary is a documented contract, not an enforced
  /// one (the \c ObjectiveManager::find mutable form's posture).
  ManagedPlan *find(WorldState &world, ObjectiveId objectiveId) noexcept;

private:
  /// \brief The managed plans, keyed by objective id (D2): globally
  /// unique ids, no per-agent nesting (plans have no capacity/slot
  /// semantics — objective capacity already bounds the count), ordered
  /// by typed id for deterministic iteration.
  std::map<ObjectiveId, ManagedPlan> plans_;
};

} // namespace barricade

#endif // BARRICADE_WORLD_PLAN_MANAGER_HPP