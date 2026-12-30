#pragma once

/// \file
/// \brief Personal objective generation: where self-generated wants come
/// from (SIM-020).
///
/// \par What this is
/// The generation layer's public surface: the \c GenerationRuleId enum (the
/// rule vocabulary), the \c GenerationRule row and the \c kGenerationRules
/// table (the data-driven rules — trigger identity, definition, explicit
/// priority), the \c ObjectiveCandidate hand-off value, the world-held \c
/// ObjectiveCandidatePool (unaccepted candidates), and the two entry
/// points: \c generatePersonalObjectives (the per-turn \c SimTask) and \c
/// findGeneratedCandidates (the fail-safe query). This is the first ticket
/// of the decision pipeline (generate → collect → score → select → plan →
/// execute, SIM-020–028) and the simulation's first producer of any kind:
/// before this ticket, nothing could put an objective into the \c
/// ObjectiveManager at all. See
/// docs/proposals/sim-020-personal-objective-generation.md.
///
/// \par What the generator does
/// Once per turn, for every live character in ascending token order, the
/// rule table is consulted over the agent's own state and beliefs; each
/// firing rule emits zero or one candidate; a candidate whose type is
/// already held — or already produced for this agent this run — is
/// suppressed (same-type suppression, D2); the rest commit through \c
/// ObjectiveManager::insertObjective with \c ObjectiveSource::kInternal and
/// the rule table's explicit priority, whenever a slot is free. A full set
/// rejecting generation is correct behaviour, not a failure (SIM-019 §5.1):
/// the candidate lands in the pool instead, where SIM-021's candidate set
/// meets it. The generator never replaces, never suspends, never abandons —
/// player holdings are untouched by construction (D1).
///
/// \par The input gap — why one rule is live
/// The ticket's example list (remain with group, seek a safe location,
/// avoid a known danger, investigate a known disturbance, address an
/// immediate personal need) is illustrative, and four of the five have no
/// trigger knowledge to fire on: M1 knowledge holds position and room
/// beliefs about observed entities and nothing else (\c ObservationKind has
/// exactly one member). Per the owner's scope ruling (proposal §1), only
/// the one rule whose inputs exist — \c kRemainWithGroup — is registered;
/// the deferred four are roadmap prose, never dormant enum values or stubs.
/// Adding one later is the append pattern: one \c GenerationRuleId value
/// (before \c kCount), one \c kAllGenerationRules entry, one
/// \c kGenerationRules row, one rule body — the completeness static_asserts
/// below fail the build at the add site if any step is missed.
///
/// \par Non-omniscience (D5)
/// A rule reads exactly three things, all the generating agent's own: its \c
/// AgentState (\c findAgent on its own token — authoritative about itself),
/// its \c KnowledgeBase (\c findKnowledge — beliefs, freshness-gated), and
/// its holdings (\c findSet — for dedup). Never another entity's truth,
/// never another agent's beliefs, never the perception system directly. The
/// boundary is structural — what the rule bodies can name and read — and
/// test-pinned (truth-exists-belief-absent generates nothing).
///
/// \par The decision-model seam (D4)
/// The table + dispatcher is the first candidate-production strategy. A
/// future decision model (issue #20's comment: give the model all possible
/// objectives plus character state and ask what it wants) replaces candidate
/// *production* behind the same seam — same inputs (the agent's state,
/// beliefs and holdings), same outputs (\c ObjectiveCandidate) — with no API
/// churn: the system entry point, the candidate struct, the commit path and
/// the pool all stay.
///
/// \par SIM-042: the rule vocabulary goes all-agent
/// SIM-042 appends four threat rules (pursue, investigate disturbance,
/// search last-known, guard) and widens the owner domain: the pool, the
/// commit path and the premise query are keyed/typed by \c AgentId, so
/// threats hold objectives through the same manager and the same
/// produce → dedup → commit-or-pool discipline (\c
/// commitGeneratedCandidates — the shared commit step both walkers
/// compose). The table is the all-agent rule table; **dispatch is
/// kind-scoped** — \c generatePersonalObjectives fires the character rule,
/// \c generateThreatObjectives (threat_objectives.hpp) fires the threat
/// rules. One vocabulary, one table, one premise dispatch; two rule sets.
///
/// \par Determinism (D3)
/// Inherited discipline, applied — nothing new invented: the agent walk is
/// a sorted token list (the SIM-012 rule), the belief scan iterates \c
/// std::map key order, rule dispatch is fixed table order, multi-candidate
/// selection is the lowest entity token (a total order), and no randomness
/// is consumed anywhere. The pool is a per-turn hand-off, not a cache: it
/// is cleared at run start and refilled per agent, so there is no eviction
/// policy and no rotting state, and repeat runs are natural no-ops via
/// dedup. Same world setup + same turn sequence → bit-identical holdings,
/// pool contents and event stream (pinned by the two-world test).
///
/// \par Scope boundaries
/// This header cannot name a scoring, plan, action or scheduler type (the
/// include list makes it so — SIM-019's pattern for scores): scoring is
/// SIM-022, selection SIM-023, planning SIM-024–026, execution SIM-027,
/// integration SIM-028. The generator publishes no events of its own (D6) —
/// commitment is observable through the instance layer's existing \c
/// ObjectiveStarted, and pool state is queryable. Acting on generated
/// objectives is out: a held follow objective is inert until the action
/// tickets land. No group, trust or distance semantics (SIM-033/034/035/049
/// own those); no confidence use (constant until SIM-030); no player-order
/// rewire (SIM-028).

#include "barricade/core/ids.hpp"
#include "barricade/world/objective.hpp"

#include <cstddef>
#include <limits>
#include <map>
#include <type_traits>
#include <utility>
#include <vector>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// The rule vocabulary
// ---------------------------------------------------------------------------

/// \brief A kind of personal-objective generation rule.
///
/// Closed enum, appended to only — the \c ObservationKind / \c KnowledgeFact
/// pattern. The enum is a **policy key**: what to look a rule row up by (\c
/// kGenerationRules is indexed by it) and what candidate provenance carries.
/// It is deliberately not a storage key, and it is deliberately keyed by
/// *rule* rather than by \c ObjectiveType: a rule is a unit of generation
/// logic (trigger + output + priority), and several rules may later share
/// one output type — the goal vocabulary stays \c ObjectiveType, and the two
/// meet in \c ObjectiveCandidate's \c definition field.
///
/// Exactly one character rule is live today: \c kRemainWithGroup (D9).
/// The character ticket's other four examples are deferred by input
/// dependency (file-level doc, "The input gap") and are registered
/// nowhere. SIM-042 appends the four **threat** rules below, SIM-044
/// appends \c kAttackTarget and \c kRetreatTarget, SIM-045 appends
/// \c kSearchHidden and \c kHideSelf — the append pattern is the
/// documented one (rule value, table row, dispatch line, premise case),
/// and the completeness static_asserts fail the build at the add site if
/// a step is missed.
enum class GenerationRuleId {
  kRemainWithGroup, ///< Remain with the agents one currently believes are
                    ///< present — naively, \c kFollow on a freshly believed
                    ///< same-room agent (D9).
  kPursueTarget,    ///< Threat: pursue a live character freshly believed to
                    ///< be in the threat's own room — \c kFollow on the
                    ///< lowest-token qualifier (SIM-042).
  kInvestigateDisturbance, ///< Threat: investigate a point heard within
                           ///< the retention window — \c kInvestigate at
                           ///< the most recent hearing's position (SIM-042).
  kSearchLastKnown, ///< Threat: search the last-known position of a live
                    ///< character believed elsewhere — \c kInvestigate,
                    ///< gated \c canSearch (SIM-042).
  kGuardLocation,   ///< Threat: guard position — \c kStay when nothing
                    ///< fresher wants the threat, gated \c canGuard
                    ///< (SIM-042).
  kAttackTarget,    ///< Threat: attack a live character freshly believed
                    ///< to be in the threat's own room — \c kAttack on
                    ///< the lowest-token qualifier, gated \c canAttack
                    ///< (SIM-044).
  kRetreatTarget,   ///< Threat: withdraw from the entity just attacked —
                    ///< \c kRetreat on the pending-withdrawal record's
                    ///< target, gated \c canRetreat (SIM-044, Q1-A).
  kSearchHidden,    ///< Threat: search a live character believed present
                    ///< in the threat's OWN room but unobserved for the
                    ///< gap — \c kSearchArea at the last-known position,
                    ///< gated \c canSearch (SIM-045).
  kHideSelf,        ///< Threat: lurk — \c kHide on itself when nothing
                    ///< fresher wants the threat and it is not already
                    ///< concealed, gated \c canHide (SIM-045).
  kCount,           ///< Sentinel: never a real rule; keeps the completeness
                    ///< static_asserts below compile-checked.
};

/// \brief Every generation rule, in enum declaration order.
inline constexpr GenerationRuleId kAllGenerationRules[] = {
    GenerationRuleId::kRemainWithGroup,
    GenerationRuleId::kPursueTarget,
    GenerationRuleId::kInvestigateDisturbance,
    GenerationRuleId::kSearchLastKnown,
    GenerationRuleId::kGuardLocation,
    GenerationRuleId::kAttackTarget,
    GenerationRuleId::kRetreatTarget,
    GenerationRuleId::kSearchHidden,
    GenerationRuleId::kHideSelf};

/// \brief The number of generation rules (\c kCount as \c std::size_t) —
/// the bound of the generative checks below.
inline constexpr std::size_t kGenerationRuleCount =
    static_cast<std::size_t>(GenerationRuleId::kCount);

static_assert(
    std::size(kAllGenerationRules) == kGenerationRuleCount,
    "every GenerationRuleId must appear in kAllGenerationRules, in enum "
    "declaration order");

/// Generative membership/order check: index \c i holds exactly the \c i-th
/// declared rule. A size-only assert cannot catch a duplicate entry
/// replacing a missing one; this can. It leans on the enum's implicit
/// values (no explicit initialisers) — an explicit-value refactor updates
/// this check with them.
template <std::size_t... Is>
constexpr bool kGenerationRulesInOrder(std::index_sequence<Is...>) {
  return ((kAllGenerationRules[Is] == static_cast<GenerationRuleId>(Is)) &&
          ...);
}

static_assert(kGenerationRulesInOrder(
                  std::make_index_sequence<kGenerationRuleCount>{}),
              "kAllGenerationRules must hold every GenerationRuleId exactly "
              "once, in enum declaration order");

// ---------------------------------------------------------------------------
// The rule table
// ---------------------------------------------------------------------------

/// \brief One generation rule's data row: identity, output definition and
/// committed priority.
///
/// A plain aggregate value: the table is \c inline constexpr data, copied
/// into candidates by value, and nothing here tracks, validates or mutates
/// any simulation state. The concrete target is **not** here (it depends on
/// what the agent believes at run time — the rule body supplies it); the
/// definition is (the goal kind is the rule's fixed output).
struct GenerationRule {
  GenerationRuleId id;                ///< Which rule this row is.
  ObjectiveDefinition definition;     ///< The goal type produced (SIM-017
                                      ///< D2: held by value; source-neutral
                                      ///< — SIM-017 D1: source lives on the
                                      ///< instance, never here).
  float priority = 0.0f;              ///< The explicit committed priority
                                      ///< passed to \c insertObjective if
                                      ///< the candidate commits (D11: the
                                      ///< manager never seeds from \c
                                      ///< priorityDefault, and generation
                                      ///< does not either; M2 values are
                                      ///< placeholders — the scale is
                                      ///< established when SIM-022/028 land,
                                      ///< and tuning is a table edit).
};

/// \brief True iff \c value is finite — the compile-time guard for table
/// priorities (D11). NaN fails the self-equality test; ±infinity fails the
/// bound test (\c std::numeric_limits is constexpr, and the comparisons are
/// constexpr over floats). Mirrors the manager's runtime \c isfinite guard
/// at the one place a non-finite priority could be authored.
constexpr bool kGenerationPriorityIsFinite(float value) noexcept {
  constexpr float kInf = std::numeric_limits<float>::infinity();
  return value == value && value > -kInf && value < kInf;
}

/// \brief Every rule row, in \c GenerationRuleId order.
///
/// One row per rule, indexed by enum value — the \c kFactStaleDurations / \c
/// kObjectiveTargetKinds pattern: the enum is a policy key, the side table
/// is indexed by it, completeness is a compile-checked fact. Dispatch is
/// fixed table order (D3/D4); the table is also the decision-model seam's
/// anchor (file-level doc): a future model replaces production, not this
/// data's role.
inline constexpr GenerationRule kGenerationRules[] = {
    {GenerationRuleId::kRemainWithGroup,
     ObjectiveDefinition{ObjectiveType::kFollow, 0.0f, 0.0f,
                         ObjectivePersistence::kPersistent},
     0.5f},
    // The four threat rows (SIM-042). Priorities are M2-style
    // placeholders, ordered by signal freshness: a fresh pursuit target
    // outranks a fresh hearing, which outranks a fresh-but-unconfirmed
    // belief, which outranks an idle posture. Within-run dedup makes
    // investigate outrank search for the shared \c kInvestigate type
    // (dispatch order = enum order, first-wins) — consistent with these
    // priorities.
    {GenerationRuleId::kPursueTarget,
     ObjectiveDefinition{ObjectiveType::kFollow, 0.0f, 0.0f,
                         ObjectivePersistence::kPersistent},
     0.7f},
    {GenerationRuleId::kInvestigateDisturbance,
     ObjectiveDefinition{ObjectiveType::kInvestigate, 0.0f, 0.0f,
                         ObjectivePersistence::kPersistent},
     0.6f},
    {GenerationRuleId::kSearchLastKnown,
     ObjectiveDefinition{ObjectiveType::kInvestigate, 0.0f, 0.0f,
                         ObjectivePersistence::kPersistent},
     0.5f},
    {GenerationRuleId::kGuardLocation,
     ObjectiveDefinition{ObjectiveType::kStay, 0.0f, 0.0f,
                         ObjectivePersistence::kPersistent},
     0.3f},
    // The two SIM-044 rows, retuned by SIM-104 so the hit-and-run
    // composes. Priorities continue the signal-freshness ordering and now
    // clear the selection margin: a fresh attack target (0.9) beats a
    // fresh pursuit (0.7) by more than the 0.05 switch margin, and a
    // pending withdrawal (1.0) ranks above both. Paired with the raised
    // kRetreat scoring row (objective_scoring.hpp), the post-swing
    // selection commits the retreat — the threat attacks, then withdraws —
    // instead of re-attacking every cycle. SIM-104 resolved the
    // oscillation SIM-044 recorded here; SIM-063 owns the final tuning.
    {GenerationRuleId::kAttackTarget,
     ObjectiveDefinition{ObjectiveType::kAttack, 0.0f, 0.0f,
                         ObjectivePersistence::kPersistent},
     0.9f},
    {GenerationRuleId::kRetreatTarget,
     ObjectiveDefinition{ObjectiveType::kRetreat, 0.0f, 0.0f,
                         ObjectivePersistence::kTransient},
     1.0f},
    // The two SIM-045 rows. Priorities continue the signal-freshness
    // ordering (SIM-104's retune note above): a hidden-but-believed
    // target sits ABOVE pursue's 0.7 — searching beats pursuing churn —
    // and BELOW attack's 0.9 (the blind swing owns the fresh-belief
    // case) and retreat's 1.0. Hide (0.35) sits above guard's 0.3 — the
    // ambush posture: a canHide threat with nothing fresher wants LURKS
    // instead of standing. Persistence follows the objective types'
    // policy (SIM-045 D7): a committed search intent survives plan
    // interruption (the kSearchLastKnown precedent); the hide beat is
    // transient (the kRetreat precedent — a failed plan abandons it).
    //
    // The search's 0.8 is SIM-045's composition-verification value, not
    // the proposal's 0.75 (D9's placeholder): the six-factor arithmetic
    // does NOT carry a 0.05 priority gap — every factor contributes
    // positively, so pursue's higher risk/effort row ({0.7, 0.4, 0.4}
    // vs kSearchArea's {0.7, 0.3, 0.3}) out-scores search by 0.01 at
    // 0.75 (0.45 vs 0.44 uncommitted), and 0.8 clears it (0.455 vs
    // 0.45). Attack (0.9 → 0.57 total) and retreat (1.0 → 0.705) stay
    // above (D9's ordering holds). SIM-063 owns the final tuning.
    {GenerationRuleId::kSearchHidden,
     ObjectiveDefinition{ObjectiveType::kSearchArea, 0.0f, 0.0f,
                         ObjectivePersistence::kPersistent},
     0.80f},
    {GenerationRuleId::kHideSelf,
     ObjectiveDefinition{ObjectiveType::kHide, 0.0f, 0.0f,
                         ObjectivePersistence::kTransient},
     0.35f}};

static_assert(
    std::size(kGenerationRules) == kGenerationRuleCount,
    "every GenerationRuleId must have exactly one entry in kGenerationRules");

/// Generative alignment check: index \c i holds exactly rule \c i's row —
/// the table can never drift from the enum (a duplicate or missing row
/// fails the fold).
template <std::size_t... Is>
constexpr bool kGenerationRowsAligned(std::index_sequence<Is...>) {
  return ((kGenerationRules[Is].id == static_cast<GenerationRuleId>(Is)) &&
          ...);
}

static_assert(kGenerationRowsAligned(
                  std::make_index_sequence<kGenerationRuleCount>{}),
              "kGenerationRules[i].id must be the i-th GenerationRuleId");

/// Generative priority guard (D11): every table priority is finite, so the
/// manager's \c kInvalidPriority rejection is unreachable from authored
/// rows.
template <std::size_t... Is>
constexpr bool kGenerationPrioritiesFinite(std::index_sequence<Is...>) {
  return (kGenerationPriorityIsFinite(kGenerationRules[Is].priority) && ...);
}

static_assert(kGenerationPrioritiesFinite(
                  std::make_index_sequence<kGenerationRuleCount>{}),
              "every kGenerationRules priority must be finite (D11)");

/// In-range type guard: every table row proposes a real \c ObjectiveType —
/// the commit gate indexes a fixed array by the type enumerator, so a row
/// authored with a sentinel or garbage enumerator would be out-of-bounds.
/// Fails the build at the add site (the runtime path additionally drops
/// out-of-range indices fail-closed — defense in depth, the same posture
/// as \c startObjective's \c kInvalidType).
template <std::size_t... Is>
constexpr bool kGenerationTypesInRange(std::index_sequence<Is...>) {
  return ((static_cast<std::size_t>(kGenerationRules[Is].definition.type) <
           kObjectiveTypeCount) &&
          ...);
}

static_assert(kGenerationTypesInRange(
                  std::make_index_sequence<kGenerationRuleCount>{}),
              "every kGenerationRules row must propose a real ObjectiveType");

/// \brief The rule row for \c id (index lookup; the enum is the policy
/// key). Fail-closed on the sentinel: \c kCount answers a default-constructed
/// row rather than reading out of bounds — unreachable for wired rules, the
/// \c staleDurationFor posture.
constexpr GenerationRule generationRuleFor(GenerationRuleId id) noexcept {
  constexpr GenerationRule kInvalid{GenerationRuleId::kCount,
                                    ObjectiveDefinition{}, 0.0f};
  const std::size_t index = static_cast<std::size_t>(id);
  return index < kGenerationRuleCount ? kGenerationRules[index] : kInvalid;
}

// ---------------------------------------------------------------------------
// The candidate
// ---------------------------------------------------------------------------

/// \brief One rule's proposed objective for one agent in one run.
///
/// The pipeline's hand-off value: definition (what kind of goal) + concrete
/// target + explicit priority + rule provenance. The provenance field is
/// the diagnostic handle — "which trigger proposed this" — that the type
/// field cannot carry: dedup and scoring key off the type (D2, SIM-022's
/// policy key), diagnostics key off the rule (SIM-029). A type→rules index
/// ("which rules can produce type X") is deliberately **not** derived yet —
/// no consumer exists; the first-consumer rule (SIM-017's discipline) says
/// it lands when SIM-021/022/029 actually asks (D10).
struct ObjectiveCandidate {
  ObjectiveDefinition definition; ///< The goal kind produced (by value).
  ObjectiveTarget target;         ///< The concrete target (the variant —
                                  ///< the rule body supplies it from belief).
  float priority = 0.0f;          ///< The committed importance if accepted
                                  ///< (the rule row's explicit priority).
  GenerationRuleId rule = GenerationRuleId::kCount; ///< Provenance: which
                                  ///< rule proposed this (never \c kCount
                                  ///< for a produced candidate).
};

static_assert(std::is_trivially_copyable_v<ObjectiveCandidate>,
              "ObjectiveCandidate must be a plain value: the pool stores "
              "copies and candidates must be independent");

static_assert(std::is_aggregate_v<ObjectiveCandidate>,
              "ObjectiveCandidate must be a pure aggregate: every field is "
              "data, supplied by the rule body — no constructor, no "
              "behaviour");

// ---------------------------------------------------------------------------
// The candidate pool (unaccepted candidates)
// ---------------------------------------------------------------------------

/// \brief The world's store of generated-but-uncommitted candidates (D8).
///
/// A candidate the agent could not commit — a full set rejecting generation
/// (SIM-019 D5's \c kSlotsFull) — lives here, **outside** the manager: the
/// manager holds accepted objectives only (SIM-019 §3.10), and SIM-021's
/// candidate set is assembled from two sources this design keeps apart: the
/// manager (\c findSet) and the generator's pool (\c
/// findGeneratedCandidates). That is what makes scoring able to weigh
/// candidates the agent does not hold.
///
/// **A per-turn hand-off, not a cache** (D3): \c
/// generatePersonalObjectives clears the pool at run start and refills it
/// per agent, so candidates never survive a run — there is no eviction
/// policy and no rotting state, and a reader (SIM-021) always sees at most
/// one generation run old.
///
/// **Dead-owner invisibility** (the SIM-019 D12 pattern): the per-run
/// clear erases dead owners' entries at the next run, and the public query
/// (\c findGeneratedCandidates) liveness-filters in the meantime — a dead
/// owner's candidates are invisible, never actionable. There is no purge API
/// beyond the per-run clear (proposal §1.6).
///
/// Storage is a \c std::map keyed by \c AgentId (SIM-042 — the owner
/// domain widened with the manager's; characters and threats pool
/// alike) — owner order,
/// deterministic iteration, the manager's shape. Non-copyable, the
/// WorldState/OBJECTIVE-layer posture: one pool per world, held by value
/// inside it (SIM-003's ownership contract). Copy is deleted; move is
/// defaulted — unlike \c ObjectiveManager (which deletes all four, to
/// keep its issuance counter single), the pool holds no identity of its
/// own to duplicate, and as a WorldState member it is never moved
/// independently in any case.
class ObjectiveCandidatePool {
public:
  /// \brief Construct an empty pool.
  ObjectiveCandidatePool() = default;

  ObjectiveCandidatePool(const ObjectiveCandidatePool &) = delete;
  ObjectiveCandidatePool &operator=(const ObjectiveCandidatePool &) = delete;
  ObjectiveCandidatePool(ObjectiveCandidatePool &&) = default;
  ObjectiveCandidatePool &operator=(ObjectiveCandidatePool &&) = default;

  /// \brief Erase every entry — the run-start reset (D3).
  ///
  /// Called once per generation run, before any agent is processed: the
  /// pool is rebuilt from scratch each run, which is what makes candidates
  /// a hand-off rather than a cache (and erases dead owners' entries as a
  /// side effect — there is no separate purge path).
  void clear() noexcept;

  /// \brief Erase \c owner's entry — the per-agent run's scoped reset.
  ///
  /// \c clear is the world-wide run's whole-pool reset (D3); this is the
  /// one-owner form the per-agent entry point uses, so a per-agent run
  /// rebuilds its owner's hand-off and leaves every other owner's entry
  /// untouched. Erasing an absent owner is a no-op.
  void remove(AgentId owner) noexcept;

  /// \brief Append one unaccepted candidate to \c owner's entry (creating
  /// the entry if absent).
  ///
  /// Order is production order (table order within a run, ascending owner
  /// order across runs) — the pool records, it never re-sorts.
  void add(AgentId owner, const ObjectiveCandidate &candidate);

  /// \brief \c owner's unaccepted candidates, or \c nullptr.
  ///
  /// Null when the pool holds no entry for \c owner. No liveness
  /// filtering happens here: a dead owner's stale entry is answered until
  /// the next run's clear erases it — the liveness layer is the public
  /// query's job (\c findGeneratedCandidates), not this raw lookup's.
  /// Never throws.
  const std::vector<ObjectiveCandidate> *find(AgentId owner) const noexcept;

  /// \brief True iff the pool holds no entries at all.
  bool empty() const noexcept;

private:
  std::map<AgentId, std::vector<ObjectiveCandidate>>
      pools_; ///< Owner-keyed entries, owner order (std::map).
};

// ---------------------------------------------------------------------------
// The systems
// ---------------------------------------------------------------------------

/// \brief The per-turn generation system: every live character proposes,
/// dedups and commits (or pools) its self-generated objectives.
///
/// A \c SimTask (\c void(WorldState&)), registered in phase 4 after \c
/// resolveObservations and \c updateKnowledge, before event resolution
/// (D7; SIM-016's canonical order). The former one-turn belief lag is
/// gone: \c resolveObservations installs this turn's perceptions as belief
/// before generation runs, so an agent acts on what it knew as of **this
/// turn's** resolution.
///
/// Per run: the pool is cleared, then every live character is processed
/// once in ascending token order (the SIM-012 rule — sorted walk, never entt
/// iteration order). For each agent: the rule table is consulted over its
/// own state and beliefs (D5); candidates are deduped (same-type
/// suppression against holdings and within-run, D2); survivors commit
/// through \c insertObjective with \c ObjectiveSource::kInternal and the
/// rule row's priority — \c kSlotsFull candidates go to the pool, any other
/// rejection is dropped (unreachable from live rules, pinned in tests;
/// D1). The generator never replaces, suspends or abandons anything.
///
/// The only events a run causes are the instance layer's \c
/// ObjectiveStarted for committed candidates (D6 — generation publishes
/// nothing of its own). Fail-safe throughout: a dead or component-less
/// agent contributes nothing and changes nothing; the function never
/// throws.
void generatePersonalObjectives(WorldState &world);

/// \brief \c owner's generation run — the world-wide system, scoped to one
/// agent.
///
/// The same produce → dedup → commit-or-pool discipline as the world-wide
/// run (D1, D2, D6), for \c owner alone: \c owner's pool entry is rebuilt
/// at run start (the D3 hand-off semantics, scoped — every other owner's
/// pool entry is untouched), and \c owner's rule table runs over \c
/// owner's own state and beliefs. Deterministic for the same world state.
/// Fail-safe: an invalid, dead or foreign \c owner contributes nothing and
/// changes nothing — the pool entry included (the D12 liveness boundary,
/// the same check \c findGeneratedCandidates makes).
///
/// The per-turn system registered on the scheduler remains the world-wide
/// \c generatePersonalObjectives(WorldState&); this entry point is the
/// per-agent caller's handle (the editor's Generate button) — pressing it
/// runs one agent's rules, not everyone's.
void generatePersonalObjectives(WorldState &world, CharacterId owner);

/// \brief The shared commit step of the generation discipline (SIM-042).
///
/// Dedup then commit-or-pool, exactly as the walkers' inner loop: a
/// candidate whose type was already produced this run (the \c produced
/// array's within-run collapse, first-wins in the given order) or is
/// already held (any slot, any status) is suppressed (D2); survivors
/// commit through \c insertObjective with \c ObjectiveSource::kInternal
/// and the candidate's priority — \c kSlotsFull lands the candidate in
/// the pool, any other rejection is dropped (unreachable from live rules
/// by construction). Both walkers compose it — the character walker via
/// its \c processAgent, the threat walker (threat_objectives.hpp)
/// directly — so the discipline is shared and the rule sets are not.
///
/// Not a per-turn entry point and not a system: it performs no walk, no
/// reset and no owner-liveness check — the caller's contract supplies a
/// live owner and the candidates its rules produced. The only events it
/// causes are the instance layer's \c ObjectiveStarted (D6).
void commitGeneratedCandidates(WorldState &world, AgentId owner,
                               const std::vector<ObjectiveCandidate>
                                   &candidates);

/// \brief \c owner's generated-but-uncommitted candidates, or \c nullptr.
///
/// The fail-safe query (the \c findKnowledge posture): null for invalid,
/// dead or foreign tokens — a dead owner's candidates are invisible (the
/// SIM-019 D12 pattern) — and null for a live owner with no unaccepted
/// candidates. Non-null answers are the run's production order. SIM-021's
/// second input source (SIM-019 §5.1's pair: \c findSet for held, this for
/// unaccepted).
///
/// SIM-042: the owner domain is \c AgentId — the liveness check is
/// \c findAgent, the kind-agnostic resolver, so threat owners resolve
/// too. The raw-value kind-confusion posture is the \c ids.hpp
/// contract's: a \c CharacterId value naming a threat entity resolves as
/// an agent (it is one) — the caller is responsible for the domain it
/// passes, and every walk mints kind-typed tokens from kind-guaranteed
/// views.
///
/// \warning The answer is a pointer into the pool's storage, valid only
/// until the next generation run: the world-wide run clears the whole pool
/// and the per-agent run rebuilds its owner's entry (D3) — either run
/// invalidates every pointer it ever handed out for the entries it
/// cleared. The read window is "after a run, before the next" (the pool is
/// a hand-off, not a cache): copy what you need within the window, or
/// re-query after each run. Never hold the pointer across a generation
/// run.
const std::vector<ObjectiveCandidate> *findGeneratedCandidates(
    const WorldState &world, AgentId owner) noexcept;

/// \brief Whether the candidate's generating premise still holds — the
/// knowledge/world support the rule's trigger rested on.
///
/// SIM-021's premise filter (proposal §3.5, D4): an unaccepted candidate is
/// a proposal, and proposals die with their premise — the query answers
/// "is this candidate still worth considering?" for \c agent's knowledge and
/// the live world. The rule layer owns its rules' trigger knowledge and
/// exports the answer here; the candidate layer composes it and never
/// re-derives rule internals (the same discipline as SIM-021's sweep
/// composing \c checkObjectiveValidity). This export is SIM-021's — its
/// first consumer (the first-consumer rule).
///
/// Per-rule dispatch on \c candidate.rule, fail-closed on \c kCount (the
/// \c staleDurationFor posture — unreachable for produced candidates: the
/// pool never holds a \c kCount-rule entry). The \c kRemainWithGroup case
/// asks two things:
///
/// - **World half** — the candidate's target must be an \c EntityTarget
///   (a hand-mismatched candidate fails closed) resolving via \c findAgent
///   as a live agent: the validity authority for \c kFollow (SIM-017 D4),
///   the same one \c checkObjectiveValidity uses.
///
/// Two boundary notes: a **self-target** fails closed too — the rule's own
/// semantics exclude it (the rule body never follows itself), so such a
/// candidate is malformed, not merely stale; unreachable for produced
/// candidates (the rule body's self-skip keeps self-targets out of the
/// pool). And the premise checks the target's *kind* — what it must read
/// to answer — while a candidate's \c definition.type consistency with the
/// rule stays the producer's contract (generation always pairs the rule's
/// definition with the rule's target kind).
/// - **Knowledge half** — \c agent's \c KnowledgeBase must hold a belief
///   record for the target that is **fresh** (\c factIsStale against the
///   record — checked against \c kRoom, the trigger fact the rule gated on;
///   M2's uniform staleness window makes the fact choice moot, and a future
///   per-fact window divergence is a revisit point).
///
/// The trigger's **same-room condition is deliberately not part of the
/// premise**: it was the trigger's selection condition, not a pursuability
/// condition — a followed entity that moved away is still pursuable (SIM-018:
/// target movement never invalidates; where it is now is knowledge, not
/// identity). The premise asks only: is the target still live, and does the
/// agent still have a fresh handle on it?
///
/// **The silent-exclude risk, owned** (proposal §3.5): a future rule that
/// forgets its premise case has its candidates silently excluded (the
/// fail-closed default). The append recipe's premise step
/// (SIM-021 §5.1, step six) and review carry the mitigation — C++20 cannot
/// exhaustiveness-check a switch over an enum without a table of
/// function-pointers (rejected: it would change the rule row's shape for a
/// one-rule table).
///
/// SIM-042 appends the four threat premise cases (the agent parameter is
/// \c AgentId — the premise reads the generating agent's own knowledge,
/// whatever its kind):
///
/// - **\c kPursueTarget** — mirrors the rule body: an \c EntityTarget
///   resolving as a **live character** (the rule's \c findCharacter gate —
///   a threat belief will not silently become a pursuit target), and the
///   agent still holds a **fresh** belief record for it.
/// - **\c kInvestigateDisturbance** — the point still answers to a hearing:
///   \c recentHearings holds a record at the candidate's position (exact
///   value match — the candidate copied that record's position) within the
///   retention window.
/// - **\c kSearchLastKnown** — the agent still holds a fresh belief about a
///   live character whose \c lastKnownPosition matches the candidate's
///   point.
/// - **\c kGuardLocation** — the negative trigger still holds: **no** fresh
///   belief about any live character exists. (When a belief appears, the
///   guard *proposal* is excluded; a held guard survives — the
///   held/generated asymmetry.)
///
/// \param world the world state — read-only
/// \param agent the agent whose knowledge the premise is checked against
///   (the generating agent — the pool entry's owner; any agent kind,
///   SIM-042)
/// \param candidate the proposed candidate to check
/// \return true iff the premise still holds; false excludes the candidate
///   from SIM-021's evaluation set
bool rulePremiseHolds(const WorldState &world, AgentId agent,
                      const ObjectiveCandidate &candidate) noexcept;

} // namespace barricade