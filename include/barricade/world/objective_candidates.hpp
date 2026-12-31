#pragma once

/// \file
/// \brief Objective candidate generation: the evaluation set (SIM-021).
///
/// \par What this is
/// The decision pipeline's second stage (generate → **collect** → score →
/// select → plan → execute, SIM-020–028). SIM-020 landed the pipeline's
/// first producer — characters can want things — and left the wants in two
/// places the design keeps apart: the manager's holdings (accepted
/// objectives) and the world's candidate pool (unaccepted proposals). This
/// layer is their meeting point: it assembles the two sources into one
/// evaluation set — the objectives eligible for scoring — applies the
/// filters the earlier tickets reserved for it, and ends invalid holdings
/// through the composition path SIM-018/SIM-019 planned. See
/// docs/proposals/sim-021-objective-candidate-generation.md.
///
/// \par The two entry points
/// \c collectObjectiveCandidates is the const half: it reads the agent's
/// own holding and pool entry, applies three filters (eligibility, world
/// validity, premise), and returns a self-contained snapshot. It never
/// mutates and never publishes. \c sweepInvalidObjectives is the mutating
/// half — this layer's only state change: it ends every invalid
/// non-terminal holding through \c ObjectiveManager::abandonObjective's
/// \c kTargetInvalid path (the instance transition, the event, the
/// erase-on-empty and the auto-promotion cascade all come from the
/// manager's wrappers — SIM-019 §5.1's "as planned" composition). Under
/// the wiring ruling (proposal D1, option A) neither function is a turn
/// system yet; the decision chain composes them in SIM-023's
/// \c runDecisionSelection — library-only, the set's first consumer
/// (turn wiring is SIM-028's).
///
/// \par The three filters
/// Held entries are filtered by **status** (only \c kActive is eligible —
/// SIM-019 D9) and **world validity** (\c checkObjectiveValidity — SIM-018;
/// invalid entries are excluded here and ended by the sweep). Generated
/// entries are filtered by **premise** (\c rulePremiseHolds — the
/// generating rule's trigger facts must still stand in the agent's
/// knowledge, and the target must still be live in the world). The
/// held/generated asymmetry is deliberate: a committed want outlives its
/// triggering belief (SIM-018 — belief staleness never invalidates what is
/// held), while an unaccepted want is a proposal that dies with its
/// premise.
///
/// \par Separation from scoring
/// Structural, not conventional (SIM-019's pattern for scores): the set
/// carries no score field, this header cannot name a scoring type, and
/// collection computes no utility of its own — it copies priorities that
/// already exist (the committed priority for held entries, the rule
/// table's for generated ones). Scoring is SIM-022's; selection is SIM-023's
/// sole authority.
///
/// \par Non-omniscience
/// Collection reads exactly: the agent's own holding (liveness-filtered),
/// the agent's own pool entry (liveness-filtered), the agent's own
/// knowledge (through \c rulePremiseHolds), and world-side validity of
/// *targets* (the sanctioned world read — an objective's target validity is
/// a world fact, SIM-018). Never another agent's knowledge; the boundary is
/// structural and test-pinned.
///
/// \par Fail-safe posture
/// Invalid, dead or foreign agent tokens collect to the empty set and
/// sweep to a no-op; neither function ever throws. The set is a value:
/// "no candidates" is one of its states, not an absence-of-entry fact.

#include "barricade/world/objective_generation.hpp"
#include "barricade/world/objective_manager.hpp"

#include <optional>
#include <type_traits>
#include <vector>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// The evaluation set
// ---------------------------------------------------------------------------

/// \brief One agent's evaluation set: the objectives eligible for scoring.
///
/// The ticket's "set of objectives eligible for evaluation", assembled from
/// SIM-019 §5.1's pair — \c findSet (held, eligibility-filtered) plus \c
/// findGeneratedCandidates (unaccepted) — extended by SIM-047's external-
/// proposal source (the pending request store, walked after the generated
/// half) — and filtered (§3.3 of the proposal):
///
/// - \c held: eligible (\c kActive — SIM-019 D9) **and** world-valid
///   (\c checkObjectiveValidity == \c kValid), in slot order (primary, then
///   the secondaries in insertion order — the manager's documented
///   determinism facts). Invalid held entries are **excluded** here and
///   **ended** by \c sweepInvalidObjectives (D3: exclude, not mark — the
///   sweep's \c ObjectiveAbandoned events are the record channel).
/// - \c generated: live candidates whose premise still holds, from the
///   pool's production order and then from the external-proposal source
///   (SIM-047's pending requests — \c collectObjectiveCandidatesDetailed
///   walks \c PendingRequestStore after the generated half; the candidate
///   carries the request kind's table row and \c GenerationRuleId::kCount
///   as its provenance marker, and the requester's current state is its
///   premise check). Stale-premise exclusions are silent by design for
///   the pool half — the pool is a per-turn hand-off (SIM-020 D3), so an
///   excluded candidate is invisible next turn anyway.
///
/// **A value snapshot, self-contained.** The vectors copy: held entries are
/// \c ObjectiveEntry copies (id, instance, priority, slot — everything
/// SIM-022's "existing commitment" factor could want), generated entries
/// are \c ObjectiveCandidate copies (definition, target, table priority,
/// rule provenance). The copies are taken inside the pool's documented read
/// window (\c findGeneratedCandidates' \c \\warning), so a set outlives the
/// next generation run unchanged and never aliases pool storage.
///
/// **What the set is not.** Not a ranking (order is slot/production order —
/// ranking and selection are SIM-023's, per SIM-022 D3: scoring ships
/// scores, not order), not a score sheet (no score field exists; scoring
/// stores nothing here — the manager's "storage separate from scoring"
/// posture extends), not a decision (the selector is SIM-023's sole
/// authority — SIM-020 §5.1). No owner field (the caller knows the agent)
/// and no timestamp (the set answers "at this instant"; the re-collection
/// cadence is the caller's).
///
/// Not trivially copyable — the vectors own memory; the payload types
/// inside are (asserted in their own headers), and the set copies them by
/// value.
struct ObjectiveCandidateSet {
  std::vector<ObjectiveEntry> held;        ///< Eligible ∧ world-valid,
                                           ///< slot order (primary first).
  std::vector<ObjectiveCandidate> generated; ///< Premise holds, pool
                                             ///< production order, then
                                             ///< SIM-047's pending requests
                                             ///< (rule = kCount).
};

static_assert(std::is_aggregate_v<ObjectiveCandidateSet>,
              "ObjectiveCandidateSet must be a pure aggregate: both vectors "
              "are data, supplied by collection — no constructor, no "
              "behaviour, and no score field (SIM-021 §3.7)");

// ---------------------------------------------------------------------------
// The exclusion vocabulary (SIM-029)
// ---------------------------------------------------------------------------

/// \brief Why a holding or a generated candidate did not enter evaluation —
/// closed, one value per collection filter (SIM-021 §3.3's three).
///
/// Held entries are filtered by eligibility (status — only \c kActive is
/// eligible, SIM-019 D9) and world validity (\c checkObjectiveValidity);
/// generated candidates by premise (\c rulePremiseHolds). SIM-029 made the
/// exclusions recordable (the diagnostics layer consumes them); the filter
/// behaviour itself is unchanged — the detailed entry walks exactly the
/// same predicates, in the same order, and the plain entry delegates to it.
enum class CollectionFilterReason {
  kSuspended,      ///< Held: set aside (SIM-019 D9) — not eligible.
  kTargetInvalid,  ///< Held: \c checkObjectiveValidity answered an invalid
                   /// verdict (the verdict value rides the exclusion).
  kPremiseFails,   ///< Generated: the rule's premise no longer holds.
};

/// \brief A held entry collection excluded — the holding by value, the
/// filter that excluded it, and the validity verdict when the filter was
/// validity. A copy (the set's snapshot discipline extended): the exclusion
/// outlives the holding moving on.
struct ExcludedHeld {
  ObjectiveEntry entry; ///< The excluded holding, by value.
  CollectionFilterReason reason = CollectionFilterReason::kSuspended;
  std::optional<ObjectiveValidity> validity; ///< Engaged iff \c reason is
                                             ///< \c kTargetInvalid — the
                                             ///< per-kind verdict (SIM-018's
                                             ///< closed class).
};

/// \brief A pooled generated candidate collection excluded — the candidate
/// by value. The reason is always \c kPremiseFails (the only filter the
/// generated half has); kept as a field for uniformity with \c ExcludedHeld.
struct ExcludedGenerated {
  ObjectiveCandidate candidate; ///< The excluded candidate, by value.
  CollectionFilterReason reason = CollectionFilterReason::kPremiseFails;
};

/// \brief The detailed collection result: the set plus what the filters
/// excluded, in filter-walk order (held slot order, then pool production
/// order).
///
/// The set half is bit-identical to \c collectObjectiveCandidates' return
/// (the plain entry delegates here and takes \c .set); the exclusion halves
/// are the record SIM-029's pipeline trace consumes. Same const-pure
/// contract as the plain entry: no mutation, no publication, invalid/dead/
/// foreign agent → empty set with empty exclusion lists (fail-safe
/// posture inherited).
struct CollectionResult {
  ObjectiveCandidateSet set;                 ///< What entered evaluation.
  std::vector<ExcludedHeld> excludedHeld;    ///< Held exclusions, slot order.
  std::vector<ExcludedGenerated> excludedGenerated; ///< Generated exclusions,
                                                    /// production order.
};

static_assert(std::is_aggregate_v<CollectionResult>,
              "CollectionResult must be a pure aggregate: every field is "
              "data, supplied by the filter walk — no constructor, no "
              "behaviour");

// ---------------------------------------------------------------------------
// The entry points
// ---------------------------------------------------------------------------

/// \brief Assemble \c agent's evaluation set — the const half.
///
/// Reads exactly the agent's own holding (\c findSet, owner-liveness
/// filtered), own pool entry (\c findGeneratedCandidates, liveness
/// filtered), own knowledge (through \c rulePremiseHolds) and the world-side
/// validity of targets (\c checkObjectiveValidity). Applies the three
/// filters (proposal §3.3): eligibility + validity for held entries, premise
/// for generated ones. **No re-dedup**: same-type suppression (SIM-020 D2)
/// is generation's contract at its commit path — a pooled candidate whose
/// type matches a held type (possible only in the window between a same-type
/// commit and the next generation run) is reported as-is; the policy at
/// commit is SIM-023's — shipped: selection suppresses same-type
/// generated challengers against eligible held entries (SIM-023 §3.6,
/// \c objective_selection.hpp), and the suspended-gap that leaves is
/// accepted behaviour, not a dedup hole.
///
/// Const and pure: holdings, pool and world are byte-identical afterwards,
/// and nothing is published (guarantee 1). Fail-safe: an invalid, dead or
/// foreign \c agent collects to the empty set (both source queries answer
/// null); never throws. An agent with nothing to offer — no holdings, no
/// pool entry — also collects to the empty set: the set is a value, and
/// "no candidates" is a normal state.
///
/// \param world the world state — read-only
/// \param agent whose evaluation set to assemble
///
/// \note SIM-029: this entry delegates to
/// \c collectObjectiveCandidatesDetailed and takes its \c .set — the
/// filter walk lives in one place; the behaviour is bit-identical (the
/// shipped collection tests pin it untouched).
ObjectiveCandidateSet collectObjectiveCandidates(const WorldState &world,
                                                 AgentId agent);

/// \brief Assemble \c agent's evaluation set **and record what the filters
/// excluded** — the SIM-029 diagnostic half.
///
/// The same walk as \c collectObjectiveCandidates — the same three filters,
/// the same order, the same fail-safe posture — with one addition: every
/// exclusion is recorded (the holding or candidate by value, the filter
/// reason, and the \c ObjectiveValidity verdict when the filter was
/// validity). The set half of the result is bit-identical to the plain
/// entry's return; the plain entry delegates here.
///
/// Const and pure, exactly like the plain entry: holdings, pool and world
/// are byte-identical afterwards, and nothing is published.
///
/// \param world the world state — read-only
/// \param agent whose evaluation set to assemble
CollectionResult collectObjectiveCandidatesDetailed(const WorldState &world,
                                                    AgentId agent);

/// \brief End \c agent's invalid holdings — the sweep, the mutating half.
///
/// SIM-019 §5.1's composition, verbatim: \c checkObjectiveValidity per held
/// instance → \c abandonObjective(\c kTargetInvalid) through the manager's
/// wrappers — the instance transition, the \c ObjectiveAbandoned event, the
/// erase-on-empty and the auto-promotion cascade all come from the manager.
/// This is the holder-side composition SIM-018's resume policy anticipates
/// ("the holder composes checkObjectiveValidity → abandonObjective around
/// its own resume policy"); nothing auto-terminates, and the sweep is the
/// composition.
///
/// **Collect-then-end, two passes** (proposal §3.6): pass 1 walks the
/// agent's non-terminal holdings in slot order (primary, then the
/// secondaries — deterministic) and collects the invalid ids; pass 2 ends
/// each through the wrappers. The two-pass shape is cascade-immune: the
/// auto-promotion cascade re-slots entries when a primary empties, so a
/// live mutating walk could skip or re-process; the collected id list makes
/// the pass order-independent of the cascade.
///
/// **Scope: all non-terminal statuses** (D2) — \c kActive and \c kSuspended
/// alike. \c abandonObjective is defined from both non-terminals (SIM-018),
/// and active-only would leave dead suspended holdings in place until a
/// resume nothing performs today. The holding invariant means terminal
/// instances are never held, so the status check is belt-and-braces: it
/// documents the scope and fails closed if the invariant ever changes.
///
/// Idempotent: a second sweep over a clean set does nothing (no events, no
/// state change). Fail-safe: an invalid, dead or foreign \c agent is a
/// no-op (\c findSet answers null); never throws. Per-agent entry only —
/// the world-wide sorted walk (the \c SimTask shape) lands with the wiring
/// (proposal §1.6, first-consumer rule).
///
/// The invariants after the sweep are the manager's, structurally: the
/// holding invariant holds because the sweep only calls the wrappers, and
/// the cascade postcondition holds because the wrappers own it. The sweep
/// has no other tools — it never commits, replaces, suspends or selects
/// (SIM-020 §5.1: the selector is the sole switching authority).
///
/// \param world the world state — mutated only through the manager's
///   wrappers (each ending publishes \c ObjectiveAbandoned there)
/// \param agent whose holdings to sweep
void sweepInvalidObjectives(WorldState &world, AgentId agent);

} // namespace barricade