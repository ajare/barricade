#pragma once

/// \file
/// \brief Objective decision selection: the selection layer (SIM-023).
///
/// \par What this is
/// The decision pipeline's fourth stage (generate SIM-020 → collect
/// SIM-021 → score SIM-022 → **select** → plan → execute) and its first
/// *decision*: the stage allowed to change what an agent holds. SIM-022
/// turned the evaluation set into scores with breakdowns and shipped them
/// deliberately unordered; this layer compares them, applies the
/// switching policy with hysteresis, records the decision, and commits
/// it through the manager. It is the issue's \c DecisionSelector — kept
/// as the documented concept name, as SIM-021 did with
/// \c ObjectiveCandidateGenerator and SIM-022 with \c UtilityEvaluator —
/// in the stateless layer's house shape: free functions over value types,
/// configured by terms aggregates. See
/// docs/proposals/sim-023-decision-selection.md.
///
/// \par The three entry points
/// - \c selectObjective — **pure** (\c noexcept, no \c WorldState in the
///   signature): the set pair (SIM-021's set + SIM-022's index-aligned
///   scored set, zipped) plus the selection terms in, a
///   \c SelectionDecision out. The decision context *is* the pair — AC4
///   ("deterministic for the same decision context") is structural, the
///   SIM-022 §3.6 posture extended.
/// - \c commitSelection — the mutating half: applies the decision through
///   the manager (insert / replace / promote) and publishes exactly one
///   \c ObjectiveSelected per decision that selects an objective —
///   **retains included** (the ticket's "the reason for switching *or
///   remaining committed*"). The decision is self-contained, so the
///   commit takes no set and cannot drift from the snapshot the decision
///   was made on.
/// - \c runDecisionSelection — the chain composition: sweep → collect →
///   score → select → commit, per agent, in fixed order, returning the
///   decision. The world-wide sweep walk and the reconsider cadence stay
///   SIM-028's (SIM-021/SIM-022's billings); nothing here runs in a turn.
///
/// \par The switching policy
/// One incumbent — the eligible entry in the agent's **primary slot**,
/// identified by its \c slot field, never by position in the set (the
/// suspended-primary case makes position unreliable: collection filters
/// the suspended occupant out, so \c held[0] can be a secondary) —
/// versus the best **challenger** (a held secondary or a generated
/// candidate, after same-type suppression). The challenger switches only
/// if \c challenger.total > incumbent.total + switchMargin (strict):
/// ties and within-margin flips retain, so similarly attractive
/// objectives cannot oscillate (AC1). After a switch the new incumbent
/// inherits the margin protection — switching back needs the full margin
/// again, so a fixed score pair can never oscillate. With no eligible
/// incumbent the best challenger wins unconditionally (nothing to be
/// sticky *about*; the suspended-primary occupant is the live path that
/// reaches it). The scan is a single pass in set order with strict
/// \c > — exactly equivalent to (total desc, set index asc): a total
/// order with no sort, and ties falling to the earliest entry, which is
/// the incumbent, doubling as stickiness.
///
/// \par Hysteresis: stateless, by ruling
/// The margin threshold is the whole mechanism — no per-agent storage,
/// no clock, no switch counters (SIM-019: "hysteresis is selector-side
/// state, not manager state" — state the selector *derives*, namely the
/// primary slot). Recorded consequence: oscillating *inputs* with
/// amplitude above the margin still switch — the threshold working as
/// designed; AC1's "similarly scored" is exactly the within-margin case
/// the threshold refuses. The two commitment mechanisms stay distinct
/// (SIM-022 §5.1's warning): SIM-022's \c kCommitment *factor* is a
/// scoring-side **bias** (up to 0.10 of total swing, making sticking
/// cheaper); this margin is the selector-side **stickiness** that makes
/// switching harder. Neither is tuned through the other's table.
///
/// \par The decision record
/// \c SelectionDecision is the ticket's "record the selected objective
/// and the reason": the winner (by id for held winners, by payload for
/// generated ones — the record is self-contained, unlike the scored
/// set's mirror philosophy: a record must outlive the set and the pool
/// moving on), the incumbent, and the three numbers the policy compared
/// (incumbent total, challenger total, the margin applied). "Why did it
/// switch?" answers as arithmetic — the comparison re-derives the reason
/// (AC3), exactly like SIM-022's breakdown; the winner's *score*
/// explanation lives one layer down, in the \c UtilityScore breakdown.
/// A returned value and an event payload; stored nowhere else.
///
/// \par The record channel: ObjectiveSelected
/// \c commitSelection publishes one \c ObjectiveSelected{objective,
/// reason} per decision that selects an objective — retains included —
/// **after the state change succeeds**; \c kNoCandidates and every
/// failed commit publish nothing (the manager's rejections publish
/// nothing; a decision that did not happen is not recorded as having
/// happened). The payload id for a generated commit is the **newly
/// issued** id (issuance happens inside insert/replace, before the
/// publish). Replace-path event order: \c ObjectiveStarted (new) →
/// \c ObjectiveAbandoned{displaced, kSuperseded} (old — SIM-019's fixed
/// order) → \c ObjectiveSelected. Promotion publishes nothing of its own
/// (the slot-movement policy — SIM-019); the decision event is the
/// record. Cadence consequence, recorded: a retain publishes, so once
/// SIM-028 wires a per-turn cadence the stream carries one retain per
/// agent per run — the event log becomes the decision log, which is what
/// the record-channel ruling bought.
///
/// \par Same-type suppression (SIM-021's deferred policy)
/// Generated candidates whose \c definition.type matches an **eligible
/// held** entry's type are excluded from the challenger pool before
/// ranking — SIM-020 D2's "one held objective per type" policy extended
/// to the one commit window generation cannot cover (SIM-021's recorded
/// collision window), as a *decline to pick*, not as dedup machinery
/// (\c insertObjective is unchanged; the manager still does not dedup).
/// Recorded gap: a **suspended** same-type holding is invisible to the
/// set, so it does not block — a commit can leave a same-type pair that
/// coexists on resume. Accepted in M2 (closing it fully would need a
/// world read in the pure selector or a second source of the policy).
///
/// \par What selection is not
/// Not a re-filter (the set's eligibility/validity/premise filters are
/// collection's, trusted input — ground rule 1); not a score (SIM-022's
/// numbers are compared, never recomputed or stored here); not a
/// priority writer (the committed generated candidate carries **its own
/// explicit rule-table priority** — SIM-019 D3's conversion billing —
/// and no score, total or utility is ever written back as a priority);
/// not a turn system (the cadence is SIM-028's); not the manager
/// (deciding is this layer's job; every state change executes through
/// the manager's rules — the one new one being \c promoteObjective,
/// SIM-019's deferred promote/demote question, decided: fill-or-swap,
/// no event, no cascade, and **no demote** — the first-consumer rule).
///
/// \par Determinism
/// \c selectObjective is a pure function of value inputs: no randomness,
/// no clock, no iteration-order dependence (the scan order is the set's
/// own — slot order, then production order), no hidden state. The same
/// set pair + terms produce a bit-identical decision, always. Commit's
/// effects are the manager's deterministic operations in the fixed event
/// order above — same inputs, same state change, same event stream.
///
/// \par Fail-safe posture
/// The selector cannot fail: the empty set (or a misaligned set pair —
/// the mirror guard) decides \c kNoCandidates — a decision, not an
/// absence. Commit fails closed
/// into result values: every bad path is a manager rejection (\c
/// kSlotsFull, the dead-owner filtering, \c kWrongStatus, stale ids) or
/// a malformed decision record, all mapping to \c kFailed with no event
/// and no state change. A non-finite margin makes every comparison
/// false — fail-closed toward commitment. Nothing throws.

#include "barricade/world/objective_manager.hpp"
#include "barricade/world/objective_scoring.hpp"

#include <optional>
#include <type_traits>

namespace barricade {

class WorldState; ///< Methods take it by reference only (the house pattern).

// ---------------------------------------------------------------------------
// The reason vocabulary
// ---------------------------------------------------------------------------

/// \brief Why a decision came out the way it did — the closed value
/// enum the decision record and the \c ObjectiveSelected event carry.
///
/// The \c ObjectiveAbandonReason shape: a value enum with **no \c
/// kCount** (never an array index or a policy key), values appended,
/// never renumbered or removed. Total over the decision space: every
/// outcome of the selection policy maps to exactly one value, and every
/// value maps to exactly one commit path.
enum class SelectionReason {
  kNoCandidates,   ///< Nothing decidable: no incumbent and no challenger —
                   ///< which for this selector means the empty set (or a
                   ///< misaligned set pair, the mirror guard). Suppression
                   ///< never produces this alone: a held entry that enables
                   ///< it is either the incumbent (a decision exists) or a
                   ///< challenger. Commits to nothing; publishes nothing.
  kRetainPrimary,  ///< The incumbent stays: no challenger existed, or the
                   ///< best challenger did not beat incumbent + margin.
                   ///< Always carries an incumbent.
  kCommitNew,      ///< A generated challenger wins and there is no
                   ///< eligible incumbent — it commits through
                   ///< \c insertObjective (the conversion: the candidate's
                   ///< own explicit priority, source \c kInternal).
  kReplacePrimary, ///< A generated challenger beats the incumbent by the
                   ///< margin — \c replaceObjective supersedes it
                   ///< (make-before-break, SIM-019 D6).
  kPromoteHeld,    ///< A held challenger wins (with or without an
                   ///< incumbent) — \c promoteObjective moves it up.
};

// ---------------------------------------------------------------------------
// The terms — the selector's single authored number
// ---------------------------------------------------------------------------

/// \brief The selection policy's configuration: one number.
///
/// The margin threshold and nothing else — the tie policy is structural
/// (strict \c >), a determinism fact rather than a preference, and the
/// switching vocabulary is the closed enum above. The SIM-022 terms
/// pattern: one aggregate, one \c inline constexpr default table whose
/// edit *is* the tuning, the entry points taking terms as a parameter
/// defaulting to it (per-character \c SelectionTerms — SIM-030/031/037's
/// seam — pass per call).
struct SelectionTerms {
  /// The strict advantage a challenger needs over the incumbent's total
  /// to switch: finite, within [0, 1] (the guard below). \c 0.0f is a
  /// legal, meaningful edit — pure strict-\c > selection, ties still to
  /// the incumbent; \c 1.0f locks commitment absolutely (the max
  /// reachable total is 0.830000103 under SIM-022's default terms).
  float switchMargin;
};

static_assert(std::is_trivially_copyable_v<SelectionTerms>,
              "SelectionTerms must be a plain value: the default table is "
              "constexpr data and terms must be copyable by value");

static_assert(std::is_aggregate_v<SelectionTerms>,
              "SelectionTerms must be a pure aggregate: every field is "
              "data, authored in the table");

/// \brief The default terms: the single tuning point (SIM-023 D7).
///
/// 0.05f — five points of utility on the [0, 1] score scale. With
/// SIM-022's default weights a type change alone (e.g. benefit 0.7 vs
/// 0.5 × weight 0.20 = 0.04 of total) does not clear it; the priority
/// channel (weight 0.30) can. A placeholder in the same spirit as
/// SIM-020's rule-table priorities and SIM-022's per-type priors —
/// sensible, centralised, one-number-editable.
inline constexpr SelectionTerms kDefaultSelectionTerms = {0.05f};

/// \brief True iff every authored value in \c terms is finite and within
/// [0, 1] — the compile-time guard for the default table (the
/// \c kEvaluationTermsValuesValid precedent; the range check subsumes
/// finiteness: NaN fails \c v >= 0.0f). Runtime-supplied terms are the
/// caller's responsibility (§3.4's billing): the margin is a comparison
/// operand, not an input to float accumulation, so there is no
/// fail-closed normaliser analogue — a non-finite margin makes every
/// comparison false, fail-closed toward commitment.
constexpr bool kSelectionTermsValid(const SelectionTerms &terms) noexcept {
  return terms.switchMargin >= 0.0f && terms.switchMargin <= 1.0f;
}

static_assert(kSelectionTermsValid(kDefaultSelectionTerms),
              "kDefaultSelectionTerms.switchMargin must be finite and "
              "within [0, 1] (SIM-023 D7's compile-time half)");

// ---------------------------------------------------------------------------
// The decision record
// ---------------------------------------------------------------------------

/// \brief One decision: the reason, the winner, and the arithmetic.
///
/// Self-contained (SIM-023 D8) — deliberately contrasted with the scored
/// set's mirror-no-payloads rationale (SIM-021 D6): a mirror's
/// index-alignment is its anti-drift guarantee; a **record** must survive
/// the set and the pool moving on (the next generation run clears the
/// pool), and its commit must need nothing but (world, agent, decision).
/// Held winners are carried by \c ObjectiveId; generated winners by the
/// \c ObjectiveCandidate **by value** (definition, target, priority,
/// rule provenance — trivially copyable, pinned independent of later
/// mutation). The numbers are the explanation (AC3): \c challengerTotal
/// vs \c incumbentTotal + \c margin re-derives the reason exactly —
/// the policy step's arithmetic, with the winner's score explanation one
/// layer down in the \c UtilityScore breakdown (SIM-022).
///
/// A pure aggregate, asserted trivially copyable: every field is data
/// (\c std::optional of a trivially-copyable type is trivially
/// copyable). A returned value and an event payload; stored nowhere else.
struct SelectionDecision {
  SelectionReason reason; ///< Why — the policy step taken.
  std::optional<ObjectiveId> winner; ///< The held winner's id: engaged
                                     ///< for \c kRetainPrimary (the
                                     ///< incumbent) and \c kPromoteHeld.
                                     ///< Empty for the generated reasons
                                     ///< (no id exists until issuance) and
                                     ///< \c kNoCandidates.
  std::optional<ObjectiveCandidate> challenger; ///< The winning generated
                                                ///< candidate, by value —
                                                ///< engaged for
                                                ///< \c kCommitNew /
                                                ///< \c kReplacePrimary.
  std::optional<ObjectiveId> incumbent; ///< Engaged iff an eligible
                                        ///< incumbent existed.
  float incumbentTotal;                 ///< Its score total; 0.0f when
                                        ///< disengaged.
  float challengerTotal;                ///< The best challenger's total;
                                        ///< 0.0f when no challenger existed
                                        ///< (retain-by-absence).
  float margin;                         ///< The \c switchMargin that was
                                        ///< applied — the threshold the
                                        ///< comparison used (a decision
                                        ///< made under custom terms
                                        ///< explains itself under those
                                        ///< terms, forever).
};

static_assert(std::is_trivially_copyable_v<SelectionDecision>,
              "SelectionDecision must be a plain value: decisions are "
              "compared and digested by value, and the determinism tests "
              "compare bits");

static_assert(std::is_aggregate_v<SelectionDecision>,
              "SelectionDecision must be a pure aggregate: every field is "
              "data, supplied by the selector — no constructor, no "
              "behaviour");

// ---------------------------------------------------------------------------
// The commit outcome
// ---------------------------------------------------------------------------

/// \brief The outcome of \c commitSelection.
///
/// Deliberately coarse (SIM-023 §5): the specific rejection is
/// inspectable — the state is unchanged and no event published — and the
/// consumers with a use for finer granularity (SIM-028's order-result
/// mapping) can call the manager directly. A fine-grained pass-through
/// enum would duplicate three manager result enums for one caller's
/// hypothetical need (the first-consumer rule).
enum class SelectionCommitResult {
  kCommitted, ///< A state change happened (insert/replace/promote) — or
              ///< the operation was a satisfied no-op (a promote winner
              ///< already primary) — and \c ObjectiveSelected was
              ///< published.
  kRetained,  ///< No state change; \c ObjectiveSelected{incumbent,
              ///< kRetainPrimary} was published — the retain is the
              ///< decision the ticket asks to record.
  kNoCandidates, ///< The decision was \c kNoCandidates: nothing happened,
                 ///< nothing published.
  kFailed,    ///< The manager rejected (a full set, a dead or foreign
              ///< agent, a stale id, a wrong-status entry) or the record
              ///< was malformed. Nothing changed, nothing published.
};

// ---------------------------------------------------------------------------
// The entry points
// ---------------------------------------------------------------------------

/// \brief Select — the pure decision function.
///
/// Zips the set pair (SIM-022's mirror contract: \c scored.held[i] is
/// \c set.held[i]'s score, likewise generated), finds the incumbent by
/// its \c slot field (never by position — §3.3's suspended-primary
/// case), scans the challenger pool (held entries minus the incumbent,
/// then generated candidates after same-type suppression) for the first
/// strict maximum in set order, and applies the margin comparison. The
/// set's filters are not re-litigated: collection's output is trusted
/// input (ground rule 1) — selection never reads validity, status,
/// premise or liveness.
///
/// Fail-closed mirror guard: a misaligned pair (the scored set not
/// matching the set's sizes — SIM-022's contract, defensively enforced
/// because selection is the first zipping consumer) has no decision
/// context and decides \c kNoCandidates — the safe direction.
///
/// Pure and \c noexcept: no world, no clock, no allocation, no throwing.
/// Same set pair + same terms → bit-identical decision (AC4).
///
/// \param set the evaluation set (SIM-021's output) — read-only
/// \param scored the scored set (SIM-022's output), index-aligned with
///   \c set
/// \param terms the selection terms (default: \c kDefaultSelectionTerms)
SelectionDecision selectObjective(const ObjectiveCandidateSet &set,
                                  const ObjectiveScoreSet &scored,
                                  const SelectionTerms &terms =
                                      kDefaultSelectionTerms) noexcept;

/// \brief Commit — apply a decision through the manager, recording it.
///
/// The paths, fixed by reason (§3.7): \c kNoCandidates returns
/// \c kNoCandidates (no event, no state change); \c kRetainPrimary
/// publishes \c ObjectiveSelected{incumbent, kRetainPrimary} and returns
/// \c kRetained; \c kCommitNew calls \c insertObjective (source
/// \c kInternal, the candidate's own explicit priority — SIM-019 D3's
/// conversion), \c kReplacePrimary calls \c replaceObjective (the
/// displaced supersedes with \c kSuperseded, make-before-break), and
/// \c kPromoteHeld calls \c promoteObjective — each publishing
/// \c ObjectiveSelected with the resulting id on success and returning
/// \c kCommitted. Every failure mode of those manager-mediated paths —
/// a full set (\c kSlotsFull), a dead or foreign \c agent, a stale
/// decision whose ids no longer resolve, a promoted entry that left
/// \c kActive between select and commit, a malformed record — maps to
/// \c kFailed with **no event published** (the manager's rejections
/// publish nothing; a decision that did not happen is not recorded as
/// having happened).
///
/// Two asymmetries, recorded (SIM-023 review): the **retain path
/// consults no manager** — a \c kRetainPrimary decision commits as
/// retained and publishes even for a dead agent (the record names the
/// incumbent id as data, the catalog's payload-id posture); and a
/// **promote of an already-primary entry is a satisfied no-op** that
/// still commits and publishes. Both are unreachable from
/// \c selectObjective (its held challenger is never the incumbent) and
/// inside \c runDecisionSelection select and commit are atomic, so the
/// ids are fresh — a caller splitting them across phases must
/// re-validate (SIM-028's note, proposal §5.1).
///
/// The commit takes no set: the decision is self-contained (D8), so it
/// cannot drift from the snapshot the decision was made on. Agent
/// liveness is the manager's check, not re-run here — insert validates
/// the owner, replace/promote inherit the dead-owner filtering (one
/// check, in the place that owns it).
///
/// \param world the world state — mutated only through the manager's
///   rules; \c ObjectiveSelected published on success
/// \param agent whose holdings the decision applies to
/// \param decision the decision to apply (from \c selectObjective, or a
///   value-constructed equivalent)
SelectionCommitResult commitSelection(WorldState &world, CharacterId agent,
                                      const SelectionDecision &decision);

/// \brief Run the chain — sweep → collect → score → select → commit.
///
/// The composition \c objectives.md billed to this ticket ("the decision
/// chain lands at SIM-023, the chain's first consumer"), per agent and in
/// fixed order: \c sweepInvalidObjectives (end invalid holdings through
/// the wrappers — the sweep runs first so collection snapshots what
/// remains, SIM-021's collect-then-end discipline one step earlier in
/// the chain), \c collectObjectiveCandidates, \c scoreObjectiveSet,
/// \c selectObjective, \c commitSelection. Returns the decision — the
/// committed one, or the \c kNoCandidates/\c kRetained one (SIM-029's
/// trace handle; the chain's observable output is the state change, the
/// event stream, and this value).
///
/// The world-wide sweep walk is **not** here (SIM-028's billing); the
/// composition is per-agent by design, and nothing wires it into a turn
/// (the reconsider cadence is SIM-028's — "Define when agents reconsider
/// decisions", issue #28).
///
/// \param world the world state
/// \param agent whose decision to run
/// \param evalTerms the scoring terms (default:
///   \c kDefaultEvaluationTerms)
/// \param selTerms the selection terms (default:
///   \c kDefaultSelectionTerms)
///
/// \note SIM-029: this entry delegates to \c runDecisionSelectionTraced and
/// takes its \c .decision — the chain lives in one place; the behaviour is
/// bit-identical (the shipped selection tests pin it untouched).
SelectionDecision runDecisionSelection(WorldState &world, CharacterId agent,
                                       const EvaluationTerms &evalTerms =
                                           kDefaultEvaluationTerms,
                                       const SelectionTerms &selTerms =
                                           kDefaultSelectionTerms);

// ---------------------------------------------------------------------------
// The traced chain (SIM-029)
// ---------------------------------------------------------------------------

/// \brief The decision chain's record shape — defined in
/// \c decision_diagnostics.hpp (the diagnostics layer owns it; that header
/// includes this one for \c SelectionDecision, so the cycle is broken by
/// this forward declaration). A by-value return with an incomplete type is
/// legal at declaration; every call site and the definition see the
/// complete type.
struct SelectionDiagnostics;

/// \brief \c runDecisionSelection **plus the pipeline record** — the same
/// chain, in the same fixed order (sweep → collect → score → select →
/// commit), assembled into one value (SIM-029 D3).
///
/// The record is built from the intermediates the chain already holds —
/// nothing is recomputed, nothing is re-derived, and the pure layers are
/// not instrumented (their omniscience-free signatures are untouched):
/// - the pre-collection sweep's ended ids (a read-only snapshot diff —
///   SIM-026 D8's "every discard is a decision" extended to the loop's own
///   pre-collection step);
/// - the evaluated entries with their identity, the exclusions with their
///   filter reasons (\c collectObjectiveCandidatesDetailed — the plain
///   collection entry delegates to it, one walk, two outputs);
/// - every score with its per-factor breakdown (the SIM-022 mirror
///   contract, flattened to the evaluated order);
/// - the same-type suppressions (SIM-023 §3.6's policy predicate
///   re-applied at this composition tier — the pure selector is not
///   instrumented);
/// - the \c SelectionDecision itself, by value.
///
/// \c runDecisionSelection delegates here and takes \c .decision — its
/// behaviour is bit-identical (the shipped selection tests pin it
/// untouched). The loop (SIM-028's \c runDecisionLoop) calls this form and
/// appends the record; direct callers may call either — only the loop
/// appends, and any caller that wants the record can have it without one.
///
/// \param world the world state
/// \param agent whose decision to run
/// \param evalTerms the scoring terms (default:
///   \c kDefaultEvaluationTerms)
/// \param selTerms the selection terms (default:
///   \c kDefaultSelectionTerms)
SelectionDiagnostics runDecisionSelectionTraced(WorldState &world,
                                                CharacterId agent,
                                                const EvaluationTerms &evalTerms =
                                                    kDefaultEvaluationTerms,
                                                const SelectionTerms &selTerms =
                                                    kDefaultSelectionTerms);

} // namespace barricade