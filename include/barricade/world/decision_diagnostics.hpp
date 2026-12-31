#pragma once

/// \file
/// \brief Decision diagnostics: the per-agent record timeline (SIM-029).
///
/// \par What this is
/// The M2 decision pipeline (generate SIM-020 → collect SIM-021 → score
/// SIM-022 → select SIM-023 → plan SIM-025/026 → execute SIM-027, wired by
/// SIM-028) already produces **structured data at every layer** — closed
/// enums and value types, no free-form strings anywhere. What it did not
/// have was **persistence, correlation and completeness**: the chain's
/// intermediates (the scored set, the rejected alternatives, the decision)
/// were returned values the loop discarded, the filtered-out universe left
/// no record, and the event stream — the bus's no-history design (SIM-005)
/// — could not answer "why did this happen last turn?". This layer is the
/// answer: a bounded, append-only, per-agent timeline of \c
/// DiagnosticRecord s owned by \c WorldState, fed by the decision loop and
/// by subscriptions on the outcome events, queryable by tests today and by
/// the editor later. See
/// docs/proposals/sim-029-decision-diagnostics.md and
/// docs/systems/decision-diagnostics.md.
///
/// \par The why-log beside the decision log
/// The event stream remains the **decision log**: what happened, delivered
/// live, no history (replay is SIM-065's). The store is the **why-log**:
/// decisions *and their reasons* — candidates considered, scores with their
/// per-factor breakdowns, rejected alternatives, filter exclusions,
/// reconciliation rows, failure classes — with bounded history. The two are
/// complementary and deliberately non-overlapping: no new event types were
/// added (candidate-level events would multiply the stream by the set size
/// every turn), and the store publishes nothing (D9).
///
/// \par Write-only with respect to the simulation
/// SIM-022 ruled its scores "stored nowhere" and SIM-023 its decision
/// "stored nowhere else"; SIM-029 amends both rulings **for diagnostics
/// only**, and the amendment's boundary is the safety line: **no decision
/// function reads the store**. Structural, not conventional — the scorer,
/// selector and collection signatures are unchanged and take no
/// \c DiagnosticsStore &; the only readers are the store's own query API.
/// Records are appended *after* the state change they describe, so a record
/// can never influence the turn that produced it, and scores still never
/// become priorities (SIM-019 D3). Pinned by the clear-then-rerun test
/// (proposal T11): clearing the store changes no future behaviour.
///
/// \par The record kinds
/// One flat, kind-tagged record per thing that happened (\c
/// DiagnosticKind):
/// - \c kSelection — the pipeline record (D3): what was evaluated, what was
///   excluded and why, every score with its breakdown, the same-type
///   suppressions, and the \c SelectionDecision itself — the whole decision
///   in one value (AC1's "traced through candidate generation, evaluation
///   and selection"). SIM-037: the record also carries the resolved decision
///   context and the per-candidate relationship values, so the store answers
///   "why was risk damped?" and "why did this goal score higher?" from the
///   record alone;
/// - \c kHold — SIM-028's hold guard skipped selection during a suspended
///   primary (the record says *why* the agent was silent);
/// - \c kPlanReconciliation — the matrix row the agent's primary took
///   (decision_loop.cpp's reconciliation), with the validity verdict and
///   the replan result when the row ran them;
/// - \c kPlanFailure / \c kActionInterrupted / \c kActionFailed — the
///   outcome records, event-derived (D6): the closed reason enums the
///   pipeline already publishes, now with history.
///
/// \par Character-keyed store (SIM-042 D6, stands under SIM-043)
/// The store is keyed by \c CharacterId and records characters only. SIM-043
/// widened the decision loop's walk to every agent kind, but the diagnostic
/// appends (\c kHold, \c kSelection, \c kPlanReconciliation) and the outcome
/// subscriptions are kind-guarded: a **threat's** unit of work runs selection
/// and reconciliation **unrecorded**. This is the first-consumer rule (SIM-042
/// D6) — the store serves the character why-log demand that exists, with no
/// speculative threat surface. SIM-066 is the named ticket if a threat
/// why-log demand lands.
///
/// \par Bounds and determinism
/// Per-agent rings, capped at \c kDefaultDiagnosticRecordCap records each
/// (oldest evicted): memory is bounded without any purge mechanism, and a
/// busy agent cannot crowd out a quiet one. Every recorded value is a pure
/// function of (world state, terms, delivery order) — the scorer is already
/// pure, the sweep diff and the suppression derivation are set functions,
/// the event payloads are shipped values — so identical worlds produce
/// bit-identical histories, floats included. The only map is keyed per
/// agent and never walked (no iteration-order observability; the SIM-012
/// sort rule has nothing to sort).
///
/// \par Ordering within a turn
/// The loop's own records (kSelection, kHold, kPlanReconciliation) are
/// appended in phase 4, ascending-agent order; the outcome records arrive
/// when the bus delivers in phase 5 — *after* every agent's loop records.
/// A per-agent trace therefore reads: decision records first, then outcome
/// records, with \c time stamps identical within the turn (the world clock
/// advances per resolve step) and append order as the tie-break. Recorded,
/// not hidden (proposal §3.4).
///
/// \par Fail-safe posture
/// Nothing throws: appends allocate within the cap, queries answer null for
/// unknown agents, clears are idempotent. A record is a past-tense
/// snapshot — the store is not a second source of truth, never caches a
/// verdict, and queries that need live state still read the managers.
/// Single-threaded like the rest of the library; no locking.

#include "barricade/core/ids.hpp"
#include "barricade/core/time.hpp"

#include "barricade/world/action.hpp"
#include "barricade/world/communication.hpp"
#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/objective_scoring.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/relationship.hpp"

#include <cstddef>
#include <deque>
#include <functional>
#include <optional>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace barricade {

// ---------------------------------------------------------------------------
// The record kinds and the filter vocabulary
// ---------------------------------------------------------------------------

/// \brief What one diagnostic record is about — closed, appended to only.
///
/// One value per producer. \c kSelection is the pipeline record (the traced
/// chain's full output); \c kHold and \c kPlanReconciliation are the loop's
/// own (the hold guard's skip, the reconciliation row); the remaining three
/// are event-derived (D6 — the subscriptions in \c installDecisionLoop copy
/// the payloads the pipeline already publishes). Every \c DiagnosticRecord
/// engages exactly one payload, matching its kind — the store's typed
/// appenders are the only way in, so the invariant holds by construction.
enum class DiagnosticKind {
  kSelection,          ///< The pipeline record: collection + scoring +
                       ///< selection in one value (D3).
  kHold,               ///< The loop skipped selection during a suspended
                       ///< primary (SIM-028's hold guard, D5).
  kPlanReconciliation, ///< A reconciliation row executed for the primary
                       ///< (decision_loop.cpp's matrix, D5).
  kPlanFailure,        ///< \c PlanFailed delivered — the failure class and
                       ///< the planner's reason (D6).
  kActionInterrupted,  ///< \c ActionInterrupted delivered (D6).
  kActionFailed,       ///< \c ActionFailed delivered (D6).
  kShare,              ///< A communication share evaluation (SIM-047):
                       ///< admitted or withheld, with the gate's reason —
                       ///< the share pass's why-log record (owner ruling
                       ///< Q3: withholds are diagnostics-only, never bus
                       ///< events).
};

// ---------------------------------------------------------------------------
// The collection stage (D4)
// ---------------------------------------------------------------------------

// The exclusion vocabulary — \c CollectionFilterReason, \c ExcludedHeld and
// \c ExcludedGenerated — is defined in objective_candidates.hpp (the
// collection layer owns its filter vocabulary; this header re-uses it, it
// does not redefine it — D4). The validity verdict rides the exclusion when
// the filter was validity, so the record carries the *class* of the
// constraint (AC2), not a narrative.

/// \brief One entry that entered evaluation — the identity half of the
/// mirror contract.
///
/// SIM-022's scored set is identity-free by design ("the vector *is* the
/// origin" — the candidate values carry the identity); the pipeline record
/// pairs it with this entry list so the scores have names: held entries by
/// id and slot, generated by candidate value. \c evaluated is in set order
/// verbatim — held in slot order (primary first), then generated in
/// production order — and \c SelectionDiagnostics::scores is index-aligned
/// with it, the same mirror SIM-022 ships.
struct EvaluatedEntry {
  bool generated = false;                   ///< Origin half: false held,
                                            ///< true generated.
  std::optional<ObjectiveId> heldId;        ///< Engaged iff held.
  std::optional<ObjectiveSlot> slot;        ///< Engaged iff held.
  std::optional<ObjectiveCandidate> candidate; ///< Engaged iff generated —
                                               /// by value.
};

static_assert(std::is_trivially_copyable_v<EvaluatedEntry>,
              "EvaluatedEntry must be a plain value: records are copied into "
              "the ring by value, and the determinism tests compare bits");
static_assert(std::is_aggregate_v<EvaluatedEntry>,
              "EvaluatedEntry must be a pure aggregate: every field is data, "
              "supplied by the traced chain — no constructor, no behaviour");

// ---------------------------------------------------------------------------
// The selection stage (D3)
// ---------------------------------------------------------------------------

/// \brief A generated candidate selection declined at same-type suppression
/// (SIM-023 §3.6): the challenger by value and the eligible held entry
/// whose type matched. The decline leaves no event today; this is its
/// record.
struct SuppressedCandidate {
  ObjectiveCandidate candidate; ///< The declined candidate, by value.
  ObjectiveId matchedHeld;      ///< The eligible held entry of the same type.
};

static_assert(std::is_trivially_copyable_v<SuppressedCandidate>,
              "SuppressedCandidate must be a plain value: the decline is "
              "copied into the ring by value, and the determinism tests "
              "compare bits");
static_assert(std::is_aggregate_v<SuppressedCandidate>,
              "SuppressedCandidate must be a pure aggregate: every field is "
              "data, supplied by the composition tier — no constructor, no "
              "behaviour");

/// \brief The collection stage's record: what entered evaluation, what was
/// excluded and why — plus the ids the pre-collection sweep ended.
///
/// The sweep coverage closes the last "why wasn't X considered?" gap:
/// \c runDecisionSelection's chain starts with \c sweepInvalidObjectives,
/// which *ends* invalid holdings before collection ever sees them — they
/// can never appear in an exclusion list. \c sweptInvalid is the snapshot
/// diff (ids present before the sweep minus ids present after it), taken
/// read-only inside the traced chain; the *reason* rides the existing
/// record channel — each ending publishes \c
/// ObjectiveAbandoned::kTargetInvalid (SIM-026's differential), and the
/// record correlates by objective id (SIM-026 D8's discipline — every
/// discard is a decision — extended to the loop's own pre-collection step).
struct CollectionRecord {
  std::vector<ObjectiveId> sweptInvalid; ///< Ended by the pre-collection
                                         ///< sweep, slot order.
  std::vector<EvaluatedEntry> evaluated; ///< Entered scoring, set order.
  std::vector<ExcludedHeld> excludedHeld;
  std::vector<ExcludedGenerated> excludedGenerated;
};

static_assert(std::is_aggregate_v<CollectionRecord>,
              "CollectionRecord must be a pure aggregate: all four vectors "
              "are data, supplied by the traced chain — no constructor, no "
              "behaviour");

/// \brief The whole decision in one value (D3): the collection record, the
/// full scored set (every candidate's \c UtilityScore with its breakdown),
/// the resolved decision context and the per-candidate relationship values
/// (SIM-037), the same-type suppressions, and the \c SelectionDecision
/// itself.
///
/// AC1's trace, assembled from intermediates the chain already holds —
/// nothing is recomputed, nothing is re-derived:
/// - *"Why did this score 0.62?"* — the score's six contributions sum
///   bit-exactly to the total (SIM-022's breakdown, carried verbatim).
/// - *"Why did B lose to A?"* — B's score is in \c scores; the decision's
///   totals and the applied margin re-derive the comparison (SIM-023's
///   "arithmetic, not narrative" philosophy, inherited whole).
/// - *"Why wasn't X considered?"* — swept, excluded (with the filter
///   reason), suppressed, or scored-and-lost: the record answers all four.
///
/// The decision is a copy: the record outlives the manager's state moving
/// on. Not trivially copyable itself — the vectors own memory; the payload
/// types inside are asserted at their definition sites (this header for the
/// SIM-029 additions, the layer headers for the rest), and the record
/// copies them by value.
struct SelectionDiagnostics {
  CollectionRecord collection;            ///< What was considered — and
                                          ///< what wasn't, and why not.
  std::vector<UtilityScore> scores;       ///< Index-aligned with
                                          ///\ c CollectionRecord::evaluated
                                          /// — set order verbatim (held slot
                                          /// order, then generated production
                                          /// order), the SIM-022 mirror
                                          /// contract extended.
  EvaluationContext context;              ///< The agent-level resolved
                                          ///< decision context the scoring
                                          ///< ran under (SIM-037): fear,
                                          ///< attributes, personality and
                                          ///< condition exactly as the chain
                                          ///< tier resolved them. \c
                                          ///< towardTarget stays neutral at
                                          ///< this level — it is
                                          ///< per-candidate, and rides
                                          ///< \c towardTargets below. The
                                          ///< breakdown carries the
                                          ///< modulated raws; this carries
                                          ///< the inputs that produced them
                                          ///< (SIM-033 Q6's billing: the
                                          ///< fear level itself, and its
                                          ///< companions).
  std::vector<Relationship> towardTargets; ///< The per-candidate
                                           ///< relationship values the chain
                                           ///< resolved — index-aligned with
                                           ///< \c collection.evaluated and
                                           ///< \c scores (the mirror contract
                                           ///< once more). Neutral for
                                           ///< non-agent targets and every
                                           ///< fail-safe miss (an absent pair
                                           ///< *is* neutral).
  std::vector<SuppressedCandidate> suppressed; ///< Same-type declines
                                               /// (selection-side).
  SelectionDecision decision;             ///< The decision itself, by value.
  SelectionCommitResult commit =          ///< What the commit did —
      SelectionCommitResult::kNoCandidates; ///< the record never claims a
                                            /// commit the manager rejected:
                                            /// a full set answers
                                            /// \c kSlotsFull (the direct
                                            /// tier's blind spot — the loop
                                            /// tier cannot reach it, the
                                            /// hold guard skips a suspended
                                            /// primary), and \c kFailed
                                            /// says so here. The traced
                                            /// chain always populates it;
                                            /// the default is the
                                            /// "nothing happened" shape.
};

static_assert(std::is_aggregate_v<SelectionDiagnostics>,
              "SelectionDiagnostics must be a pure aggregate: every field "
              "is data, supplied by the traced chain — no constructor, no "
              "behaviour");

// ---------------------------------------------------------------------------
// The loop's own records (D5)
// ---------------------------------------------------------------------------

/// \brief The hold-guard record: SIM-028's guard skipped selection and
/// reconciliation during a suspended primary. Carries the suspended
/// holding's id, so a trace explains a silent agent without consulting the
/// manager. The guard's semantics are unchanged — this only records *why*
/// the turn was a no-op.
struct HoldRecord {
  ObjectiveId suspendedPrimary; ///< The holding whose suspension holds the
                                ///< agent out of reconsideration.
};

static_assert(std::is_trivially_copyable_v<HoldRecord>,
              "HoldRecord must be a plain value: records are copied into "
              "the ring by value");
static_assert(std::is_aggregate_v<HoldRecord>,
              "HoldRecord must be a pure aggregate: the id is data, supplied "
              "by the loop — no constructor, no behaviour");

/// \brief The reconciliation matrix's row enum — one value per row of
/// decision_loop.cpp's table, closed and total (the SIM-028 D7 precedent:
/// defensive-totality rows are recorded, not hidden).
enum class ReconciliationOutcome {
  kNoHoldings,        ///< No holding set, or no primary — nothing to
                      ///< reconcile.
  kSuspendedPrimary,  ///< Defensive totality: the hold guard precedes this
                      ///< row in the loop, so it is unreachable from the
                      ///< automatic loop (recorded for the matrix's
                      ///< totality, like \c kInterruptedReplan).
  kInitialPlan,       ///< No plan and no in-flight record — a replan was
                      ///< attempted (the initial-plan row).
  kInFlightSkip,      ///< An in-flight record is at hand — nothing done
                      ///< (SIM-027 §3.10's preference; the no-plan, engaged
                      ///< or failed row).
  kEngagedValid,      ///< Engaged plan, validity check answered
                      ///< \c kValid — nothing done (the verdict rides the
                      /// record).
  kStaleReplan,       ///< Engaged plan, \c kStaleAssumption — a replan was
                      ///< attempted (the check rides the record).
  kObjectiveInvalid,  ///< Defensive totality: the engaged row's validity
                      ///< check answered \c kObjectiveInvalid — unreachable
                      ///< from the automatic loop (the chain's sweep ended
                      ///< invalid holdings before selection ran); recorded
                      ///< so the row never mislabels as \c kEngagedValid
                      ///< (the SIM-028 D7 precedent: a defensive row is
                      ///< recorded, not hidden).
  kInterruptedReplan, ///< Defensive totality row (unreachable from the
                      ///< automatic loop — nothing auto-interrupts in M2).
  kFailedRetry,       ///< \c kFailed plan, no in-flight record — the
                      ///< stateless silent retry attempted (SIM-028 D7).
  kCompleted,         ///< \c kCompleted plan — the done-judgement
                      ///< composition ran (SIM-027 D13).
};

/// \brief The reconciliation record: which row the agent's primary took,
/// with the payloads the row produced.
///
/// \c validity is engaged iff the engaged row ran \c checkPlanValidity —
/// carrying the \c kStaleAssumption's assumption index and the world-lens
/// verdict (AC2's "relevant constraints" for the staleness path). \c replan
/// is engaged iff the row called \c replan — the result class (\c
/// PlanReplanResult); the planner's fine detail (\c NoPlanReason,
/// \c InvalidContextReason) rides the \c PlanFailed event, which the store
/// records separately in phase 5 (D6) — the two records correlate by
/// objective id and turn.
struct PlanReconciliationRecord {
  std::optional<ObjectiveId> primary; ///< Engaged iff a primary existed.
  ReconciliationOutcome outcome = ReconciliationOutcome::kNoHoldings;
  std::optional<PlanValidityCheck> validity;
  std::optional<PlanReplanResult> replan;
};

static_assert(std::is_trivially_copyable_v<PlanReconciliationRecord>,
              "PlanReconciliationRecord must be a plain value: records are "
              "copied into the ring by value");
static_assert(std::is_aggregate_v<PlanReconciliationRecord>,
              "PlanReconciliationRecord must be a pure aggregate: every "
              "field is data, supplied by the loop — no constructor, no "
              "behaviour");

// ---------------------------------------------------------------------------
// The outcome records (D6) — event-derived mirrors, by value
// ---------------------------------------------------------------------------

/// \brief The plan-failure record: a copy of the \c PlanFailed payload.
/// The store does not alias the event catalog (this header does not include
/// \c events.hpp); the subscriptions in \c installDecisionLoop do the
/// field-by-field copy. \c noPlan is meaningful iff \c reason is
/// \c kPlannerNoPlan; \c invalidContext iff \c kPlannerInvalidContext (the
/// event's own documentation, carried over).
struct PlanFailureRecord {
  ObjectiveId objective; ///< The objective whose plan failed.
  PlanFailureReason reason = PlanFailureReason::kExecutionFailed;
  NoPlanReason noPlan;               ///< Meaningful iff \c kPlannerNoPlan.
  InvalidContextReason invalidContext; ///< Meaningful iff
                                       ///< \c kPlannerInvalidContext.
};

static_assert(std::is_trivially_copyable_v<PlanFailureRecord>,
              "PlanFailureRecord must be a plain value: records are copied "
              "into the ring by value");
static_assert(std::is_aggregate_v<PlanFailureRecord>,
              "PlanFailureRecord must be a pure aggregate: every field is "
              "data, copied from the event payload — no constructor, no "
              "behaviour");

/// \brief The action-interruption record: a copy of the \c
/// ActionInterrupted payload (the actor is the record's agent).
struct ActionInterruptRecord {
  ActionId action;
  ActionInterruptReason reason = ActionInterruptReason::kExplicit;
};

static_assert(std::is_trivially_copyable_v<ActionInterruptRecord>,
              "ActionInterruptRecord must be a plain value: records are "
              "copied into the ring by value");
static_assert(std::is_aggregate_v<ActionInterruptRecord>,
              "ActionInterruptRecord must be a pure aggregate: every field "
              "is data, copied from the event payload — no constructor, no "
              "behaviour");

/// \brief The action-failure record: a copy of the \c ActionFailed payload
/// (the actor is the record's agent).
struct ActionFailedRecord {
  ActionId action;
  ActionFailureReason reason = ActionFailureReason::kPreconditionFailed;
};

static_assert(std::is_trivially_copyable_v<ActionFailedRecord>,
              "ActionFailedRecord must be a plain value: records are copied "
              "into the ring by value");
static_assert(std::is_aggregate_v<ActionFailedRecord>,
              "ActionFailedRecord must be a pure aggregate: every field is "
              "data, copied from the event payload — no constructor, no "
              "behaviour");

/// \brief One communication share evaluation (SIM-047) — the share
/// pass's why-log record.
///
/// Every gate evaluation the pass records: admitted **and** withheld
/// (owner ruling Q3 — the withhold is what makes "why didn't anyone warn
/// anyone?" traceable; the admit's world effect is the receiver's
/// installed belief and the published record, the diagnostics entry is
/// the sender-side record of the decision). The sender is the record's
/// agent (the store is per-agent, the evaluation was the sender's);
/// \c subject is the believed entity (for \c kCondition, the sender
/// itself); \c admitted distinguishes the two outcomes; \c reason is the
/// gate's withhold reason (kNone on the admit path).
struct ShareRecord {
  ContentKind content = ContentKind::kSighting; ///< What was considered.
  EntityId subject{};                           ///< The believed entity.
  EntityId receiver{};                          ///< Who it was considered for.
  bool admitted = false;                        ///< Gate outcome.
  ShareWithholdReason reason = ShareWithholdReason::kNone; ///< Why withheld.
};

static_assert(std::is_trivially_copyable_v<ShareRecord>,
              "ShareRecord must be a plain value: records are copied into "
              "the ring by value");
static_assert(std::is_aggregate_v<ShareRecord>,
              "ShareRecord must be a pure aggregate: every field is data, "
              "supplied by the share pass — no constructor, no behaviour");

// ---------------------------------------------------------------------------
// The record
// ---------------------------------------------------------------------------

/// \brief One thing that happened, for one agent, at one time — the store's
/// unit.
///
/// Flat and kind-tagged: exactly one payload optional is engaged, matching
/// \c kind. The invariant holds by construction — the typed appenders are
/// the only mutators, and each engages exactly one payload — and is
/// documented rather than runtime-enforced (the house's fail-closed
/// posture lives at the enum and the appender, not in a debug check).
///
/// \c time is the world clock at append time: records within one turn share
/// a stamp (the clock advances per resolve step); append order is the
/// tie-break (phase 4's ascending-agent order, then phase 5's delivery
/// order — both deterministic).
struct DiagnosticRecord {
  CharacterId agent;        ///< Whose decision/turn this is.
  SimTimePoint time{};      ///< The world clock at append time.
  DiagnosticKind kind = DiagnosticKind::kSelection;
  std::optional<SelectionDiagnostics> selection;
  std::optional<HoldRecord> hold;
  std::optional<PlanReconciliationRecord> plan;
  std::optional<PlanFailureRecord> planFailure;
  std::optional<ActionInterruptRecord> actionInterrupted;
  std::optional<ActionFailedRecord> actionFailed;
  std::optional<ShareRecord> share;
};

static_assert(std::is_aggregate_v<DiagnosticRecord>,
              "DiagnosticRecord must be a pure aggregate: every field is "
              "data, supplied by the typed appenders — no constructor, no "
              "behaviour");
static_assert(std::is_copy_constructible_v<DiagnosticRecord>,
              "DiagnosticRecord must be copy-constructible: history hands "
              "out references, tests copy records to compare them, and the "
              "ring owns its own storage");

// ---------------------------------------------------------------------------
// The store
// ---------------------------------------------------------------------------

/// \brief The default per-agent record cap: 64 records ≈ 16–32 turns of
/// full decision history per agent at M2's record cadence (2–4 records per
/// agent per turn). Bounded memory without a purge mechanism (dead agents'
/// records age out with the ring — SIM-068's lifecycle territory); full
/// history is replay's job (SIM-065), not the store's. A fixed constant,
/// not a per-world setting: the cap, not a toggle, is the bound (proposal
/// Q3 — always-on, bounded cost, no "why is my trace empty?" trap).
inline constexpr std::size_t kDefaultDiagnosticRecordCap = 64;

/// \brief The world's diagnostic timeline: per-agent, append-only, bounded.
///
/// Owned by \c WorldState (the \c plans() / \c executions() pattern —
/// production placement, D1: the ticket's purpose is debugging practicality
/// and the consumers include the editor, not only tests). The typed
/// appenders are the **only mutators** — each stamps (agent, time), pushes
/// one record and evicts the oldest when the cap is exceeded. Queries are
/// const and non-throwing; clears are idempotent.
///
/// Per-agent rings, not one world timeline (proposal Q5): queries are
/// per-agent, isolation is structural (one agent's appends cannot evict
/// another's history), and the cap is per-agent. The map is keyed per agent
/// and never walked — no whole-world iteration exists, so the SIM-012 sort
/// rule has nothing to sort; a future whole-world walk must sort by
/// (time, agent) explicitly (recorded so the rule is not re-litigated).
///
/// Write-only with respect to the simulation (D7): nothing in the decision
/// pipeline reads this class. A record is appended *after* the state change
/// it describes; clearing the store changes no future behaviour.
class DiagnosticsStore {
public:
  /// \brief Construct an empty store.
  DiagnosticsStore() = default;

  DiagnosticsStore(const DiagnosticsStore &) = delete;
  DiagnosticsStore &operator=(const DiagnosticsStore &) = delete;
  DiagnosticsStore(DiagnosticsStore &&) = delete;
  DiagnosticsStore &operator=(DiagnosticsStore &&) = delete;

  // -- The typed appenders: the only mutators -----------------------------

  /// \brief Append the pipeline record (one per agent per traced chain
  /// run — the loop's \c kSelection record).
  void appendSelection(CharacterId agent, SimTimePoint time,
                       SelectionDiagnostics record);

  /// \brief Append a hold-guard record (the loop skipped selection during
  /// a suspended primary).
  void appendHold(CharacterId agent, SimTimePoint time, HoldRecord record);

  /// \brief Append a reconciliation record (the matrix row the primary
  /// took).
  void appendPlanReconciliation(CharacterId agent, SimTimePoint time,
                                PlanReconciliationRecord record);

  /// \brief Append a plan-failure record (the \c PlanFailed payload,
  /// phase-5 delivery).
  void appendPlanFailure(CharacterId agent, SimTimePoint time,
                         PlanFailureRecord record);

  /// \brief Append an action-interruption record (the \c ActionInterrupted
  /// payload, phase-5 delivery).
  void appendActionInterrupted(CharacterId agent, SimTimePoint time,
                               ActionInterruptRecord record);

  /// \brief Append an action-failure record (the \c ActionFailed payload,
  /// phase-5 delivery).
  void appendActionFailed(CharacterId agent, SimTimePoint time,
                          ActionFailedRecord record);

  /// \brief Append a share evaluation record (SIM-047: admitted or
  /// withheld — the share pass's why-log).
  void appendShare(CharacterId agent, SimTimePoint time, ShareRecord record);

  // -- The query surface (const, non-throwing) -----------------------------

  /// \brief The agent's most recent record, or null when the agent has no
  /// history (unknown agent, or cleared).
  ///
  /// The pointer is a view into the ring: valid until that record is
  /// evicted by the agent's next append, or until the agent's ring is
  /// cleared — the same read window as \c history().
  const DiagnosticRecord *latest(CharacterId agent) const noexcept;

  /// \brief The agent's current ring contents, append order (oldest first).
  ///
  /// References into the store's storage — valid until the agent's next
  /// append evicts them, or until the agent's ring (or the whole store) is
  /// cleared (the documented single-threaded read window; tests read
  /// synchronously, the editor copies what it keeps).
  std::vector<std::reference_wrapper<const DiagnosticRecord>>
  history(CharacterId agent) const;

  /// \brief Drop one agent's history (test isolation; the write-only pin
  /// — clearing changes no future behaviour, D7).
  void clear(CharacterId agent);

  /// \brief Drop every agent's history.
  void clear();

  /// \brief The per-agent record cap (the ring bound — fixed constant,
  /// \c kDefaultDiagnosticRecordCap).
  std::size_t recordCap() const noexcept;

private:
  /// The shared append step: push + cap eviction. Every appender funnels
  /// through it, so the bound lives in one place; each appender builds the
  /// record with exactly one payload engaged, matching its kind.
  void appendRecord(DiagnosticRecord record);

  std::unordered_map<CharacterId, std::deque<DiagnosticRecord>> byAgent_;
};

} // namespace barricade