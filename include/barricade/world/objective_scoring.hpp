#pragma once

/// \file
/// \brief Objective utility scoring: the evaluation layer (SIM-022).
///
/// \par What this is
/// The decision pipeline's third stage (generate SIM-020 → collect
/// SIM-021 → **score** → select SIM-023 → plan → execute). SIM-021
/// assembled the evaluation set — eligible holdings plus live proposals,
/// filters applied — and left it deliberately unscored (the set carries no
/// score field; its header cannot name a scoring type). This layer turns
/// that set into **scores with breakdowns**: one number per candidate, in
/// [0, 1], plus a per-factor accounting of *why* that number. It is the
/// issue's \c UtilityEvaluator — kept as the documented concept name, as
/// SIM-021 did with \c ObjectiveCandidateGenerator — shipped in the
/// stateless layer's house shape: free functions over value types,
/// configured by one terms aggregate. See
/// docs/proposals/sim-022-objective-utility-evaluation.md.
///
/// \par The six factors
/// The ticket names them: **priority**, **urgency**, **expected benefit**,
/// **risk**, **time/effort** and **existing commitment**. Each produces one
/// normalised raw value in [0, 1] per candidate (proposal §3.2):
/// - priority — the candidate's **explicit** priority (committed for held
///   entries, the rule table's for generated ones), clamped to [0, 1].
///   This ticket establishes that scale (SIM-020 D11's billing: *"the
///   scale is established when SIM-022/028 land"*). \c
///   ObjectiveDefinition::priorityDefault is deliberately **not** read:
///   the explicit channel is authoritative, and reading the seed too
///   would double-count (proposal §5).
/// - urgency — the definition's \c urgencyDefault seed, clamped. The seed
///   is zero in every authored table today, so the factor honestly
///   contributes zero until a table authors values; the factor *slot*
///   exists so authoring urgency later changes numbers, not code.
/// - benefit / risk / effort — per-type priors from the terms table,
///   indexed by \c ObjectiveType (the policy key \c objectives.md already
///   bills for scoring weights). M2 has no attributes, no threat facts and
///   no plans, so these are authored expectations — replaceable when
///   SIM-030/031/040/041 land — not measurements. SIM-033 amendment: the
///   **risk** raw is damped by the agent context's fear fraction (the
///   \c EvaluationContext input below) before it enters the arithmetic —
///   a frightened agent weighs risk-attractive goals lower; fear 0 leaves
///   every score bit-identical (multiply-by-1.0f is exact). SIM-037
///   completes the modulations: risk preference and caution (personality)
///   join the risk composition, the candidate's relationship toward its
///   target modulates **benefit**, and the agent's physical condition
///   damps the **effort** raw of exerting goal types (SIM-069 corrected
///   the strain's direction — see the SIM-037 section below) — every
///   site neutral-preserving, every composition order pinned (the
///   SIM-037 section below; docs/systems/objectives.md).
/// - commitment — standing, not duration: held-primary > held-secondary >
///   unheld, from the terms table. A scoring-side bias; SIM-023's
///   hysteresis (switching policy) is a separate, selector-side mechanism.
///
/// The total is the **weighted sum** of the six raws — each raw × its
/// factor's weight, summed in enum order. Every raw and every weight
/// passes through \c kUnitClamp, so both are effectively in [0, 1];
/// with the weights summing to 1.0 (compile-checked for the default
/// table, tolerance for binary representation) the total is a convex
/// combination of [0, 1] values: a score between 0 and 1. The sum
/// premise is what makes it convex — in-range weights alone bound the
/// total only by their sum (six weights of 1.0 would allow 6.0).
///
/// \par The breakdown is the explanation
/// \c UtilityScore carries, per factor, the raw that entered, the weight
/// that scaled it, and the contribution it made. *"Why did this score
/// 0.62?"* answers as arithmetic, not narrative: the six contributions
/// sum — bit-exactly, in enum order — to the total. The pre-normalisation
/// values are recoverable from the candidate plus the terms (the scorer
/// is a pure function of both), so the breakdown loses nothing.
///
/// \par The decision context — non-omniscience by signature
/// No scoring function takes a \c WorldState, a \c CharacterId, a clock or
/// any world-layer handle: the include list cannot even name them. The
/// decision context **is** the evaluation set plus the caller-supplied
/// terms and the caller-supplied \c EvaluationContext (SIM-021 §5.1: the
/// set is *"self-contained (no re-querying needed to score)"*), and AC4
/// (*"the evaluator does not inspect information outside the decision
/// context"*) is structural — there is no convention to uphold, only a
/// signature to violate. The set's filters are not re-litigated either:
/// collection already applied eligibility, validity and premise; scoring
/// trusts its input. The context (SIM-033's seam, completed by SIM-037)
/// is agent state the **caller** resolved from the world before calling
/// — the chain tier reads it, the scorer still sees values only — and it
/// is neutral by default: an unmentioned context is fear 0 with a neutral
/// personality, a neutral relationship and a healthy condition, which
/// reproduces the pre-SIM-033 scores bit-identically.
/// Consequences recorded, not overlooked: elapsed-time factors would need
/// a clock the set deliberately does not carry; distance-based effort
/// would need the agent's position; knowledge reads belong to collection.
///
/// \par Terms: centralised and configurable
/// Every authored number lives in one \c EvaluationTerms aggregate; the
/// single tuning point is \c kDefaultEvaluationTerms, an \c inline
/// constexpr table (*"tuning is a table edit"* — SIM-020 §5.1's billing,
/// the \c kGenerationRules precedent). The scorers take terms as a
/// parameter defaulting to it, so future callers (per-character
/// personalities, an editor inspector) can pass custom terms per call.
/// Compile-time guards on the default: completeness, range/finiteness,
/// and the weight sum.
///
/// \par What scoring is not
/// Not a ranking (the scored output mirrors the set's order verbatim;
/// ordering, tie-breaks and hysteresis are SIM-023's selection policy —
/// proposal D3), not a decision (the selector is the sole switching
/// authority), not stored anywhere (the set stores no scores — SIM-021
/// §5.1 — the manager stores none — SIM-019 §3.10 — and a score is a
/// returned value), and not an event publisher (scoring changes nothing,
/// so it publishes nothing). Priority and score vocabularies never mix:
/// the committed priority is an *input* here, never an output, and no
/// score is ever written back as a priority (SIM-019 D3).
///
/// \par Determinism
/// A pure function of value inputs: no randomness, no clock, no
/// iteration-order dependence, no hidden state. Enum order is the
/// summation order and every product is a single IEEE-754 multiply, so
/// the same candidate scored with the same terms produces a
/// bit-identical \c UtilityScore, always (pinned by the suite's
/// repeat-scoring and world-mutation tests).
///
/// \par Fail-safe posture
/// Non-finite raw inputs (NaN/±inf — possible on the unvalidated
/// definition seeds and runtime-supplied terms) contribute zero to their
/// factor and poison nothing; out-of-range finite values clamp to the
/// bound; a garbage type enumerator scores its per-type factors zero
/// (fail-closed index guard); nothing throws (the per-candidate scorers
/// are \c noexcept; the set-level one is vector-returning, the
/// codebase-wide posture). An empty set scores to an empty scored set.

#include "barricade/world/attribute.hpp"
#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/personality.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/relationship.hpp"

#include <cstddef>
#include <iterator>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

namespace barricade {

// ---------------------------------------------------------------------------
// The factor vocabulary
// ---------------------------------------------------------------------------

/// \brief One of the six scored considerations (the ticket's factor list).
///
/// Closed enum, appended to only — the \c ObjectiveType / \c GenerationRuleId
/// pattern, and the policy key of the terms table's weight array: the enum
/// is a policy key, the side table is indexed by it, completeness is a
/// compile-checked fact. **Declaration order is load-bearing**: index \c i
/// is the weight of factor \c i in \c EvaluationTerms::weights and the
/// \c i-th breakdown entry in \c UtilityScore::factors, and enum order is
/// the score's summation order (a documented determinism fact — float
/// addition is not associative, so fixing the order fixes the result
/// bit-for-bit).
enum class UtilityFactor {
  kPriority,         ///< The candidate's explicit priority, clamped.
  kUrgency,          ///< The definition's urgency seed, clamped.
  kExpectedBenefit,  ///< The type's benefit prior.
  kRisk,             ///< The type's risk prior — semantic, never a
                     ///< probability (proposal §3.9).
  kTimeEffort,       ///< The type's effort prior.
  kCommitment,       ///< Standing: primary > secondary > unheld.
  kCount,            ///< Sentinel: never a real factor; keeps the
                     ///< completeness static_asserts compile-checked.
};

/// \brief Every utility factor, in enum declaration order.
inline constexpr UtilityFactor kAllUtilityFactors[] = {
    UtilityFactor::kPriority,     UtilityFactor::kUrgency,
    UtilityFactor::kExpectedBenefit, UtilityFactor::kRisk,
    UtilityFactor::kTimeEffort,   UtilityFactor::kCommitment};

/// \brief The number of utility factors (\c kCount as \c std::size_t).
inline constexpr std::size_t kUtilityFactorCount =
    static_cast<std::size_t>(UtilityFactor::kCount);

static_assert(
    std::size(kAllUtilityFactors) == kUtilityFactorCount,
    "every UtilityFactor must appear in kAllUtilityFactors, in enum "
    "declaration order");

/// Generative membership/order check: index \c i holds exactly the \c i-th
/// declared factor (the \c kObjectiveTypesInOrder precedent — a size-only
/// assert cannot catch a duplicate replacing a missing one; this can).
template <std::size_t... Is>
constexpr bool kUtilityFactorsInOrder(std::index_sequence<Is...>) {
  return ((kAllUtilityFactors[Is] == static_cast<UtilityFactor>(Is)) && ...);
}

static_assert(
    kUtilityFactorsInOrder(std::make_index_sequence<kUtilityFactorCount>{}),
    "kAllUtilityFactors must hold every UtilityFactor exactly once, in "
    "enum declaration order");

// ---------------------------------------------------------------------------
// The terms — the centralised, configurable surface
// ---------------------------------------------------------------------------

/// \brief One objective type's prior values: the three per-type factors.
///
/// The row the benefit/risk/effort factors read, indexed by \c
/// ObjectiveType (the policy key — \c objectives.md bills \c
/// "scoring weights (SIM-022)" against it). M2 priors: authored
/// expectations, not measurements — there are no attributes, threat facts
/// or plans to measure with, and the decision context (the set) carries
/// no position or danger. Replaceable when the input tickets land
/// (SIM-030/031 attributes/personality, SIM-040/041 threat knowledge) —
/// the factor slots and the breakdown survive the swap.
struct PerTypeTerms {
  float benefit; ///< Expected-benefit raw for the type, [0, 1].
  float risk;    ///< Risk raw for the type, [0, 1].
  float effort;  ///< Time/effort raw for the type, [0, 1].
};

static_assert(std::is_trivially_copyable_v<PerTypeTerms>,
              "PerTypeTerms must be a plain value: the terms table is "
              "data and rows must be copyable by value");

static_assert(std::is_aggregate_v<PerTypeTerms>,
              "PerTypeTerms must be a pure aggregate: every field is data, "
              "authored in the table");

/// \brief Every authored number the scorer knows: weights, per-type
/// priors, commitment values.
///
/// One aggregate carries the whole configuration — *"keep evaluation terms
/// centralised and configurable"* — and the single tuning point is \c
/// kDefaultEvaluationTerms: tuning is a table edit (SIM-020 §5.1's
/// billing, the \c kGenerationRules precedent). The scorers take terms as
/// a parameter defaulting to it, so a caller with a different model (a
/// personality, an inspector experiment) passes its own; runtime-supplied
/// terms bypass the compile-time guards by their nature, and the
/// normaliser (\c kUnitClamp) is their fail-closed net — every raw and
/// every weight passes through it at the arithmetic site.
///
/// The guards on the default are compile-checked, not conventional:
/// every value finite and within [0, 1] (the range check subsumes
/// finiteness — NaN fails \c v >= 0.0f), one row per \c ObjectiveType,
/// and the weights summing to 1.0 within a documented tolerance (decimal
/// weights are not exact binary floats; the tolerance — 1e-5 — is the
/// determinism-relevant fact, and the suite pins the default's actual
/// sum).
struct EvaluationTerms {
  /// Per-factor weights, indexed by \c UtilityFactor — declaration-order
  /// aligned (the enum is the policy key). Sums to 1.0 within tolerance,
  /// every entry strictly positive (the fold below): a weight omitted from
  /// \c kDefaultEvaluationTerms' aggregate init would value-initialise to
  /// 0.0f — in-range and sum-neutral, hence silently invisible — so the
  /// positivity fold makes the omission a build-breaking act (SIM-022 §7,
  /// review MAJOR-1). Zeroing a factor's weight is therefore a deliberate,
  /// build-forced decision, not an oversight.
  float weights[kUtilityFactorCount];
  /// One prior row per objective type, indexed by \c ObjectiveType
  /// (the \c kObjectiveTargetKinds pattern: enum is the policy key, the
  /// side table is indexed by it).
  PerTypeTerms byType[kObjectiveTypeCount];
  /// Commitment raw for a held entry in the primary slot.
  float commitmentPrimary;
  /// Commitment raw for a held entry in a secondary slot.
  float commitmentSecondary;
  /// Commitment raw for a generated (unaccepted) candidate.
  float commitmentUnheld;
};

static_assert(std::is_trivially_copyable_v<EvaluationTerms>,
              "EvaluationTerms must be a plain value: the default table is "
              "constexpr data and terms must be copyable by value");

static_assert(std::is_aggregate_v<EvaluationTerms>,
              "EvaluationTerms must be a pure aggregate: every field is "
              "data, authored in the table");

/// \brief The default terms: the single tuning point (SIM-022 §3.3).
///
/// Weights: priority leads (0.30 — the channel the manager and SIM-028
/// already author); benefit (0.20) and urgency (0.15) share the middle
/// (what a goal is worth vs. how pressing it is); risk (0.15) and effort
/// (0.10) guard against reckless or expensive pursuit; commitment (0.10)
/// is the smallest — a bias, not a veto (SIM-023's hysteresis is the real
/// stickiness mechanism). Per-type priors and commitment values are M2
/// placeholders in the same spirit as SIM-020's rule-table priorities:
/// sensible, centralised, one-number-editable (proposal §3.2's table).
inline constexpr EvaluationTerms kDefaultEvaluationTerms = {
    {0.30f, 0.15f, 0.20f, 0.15f, 0.10f, 0.10f},
    // Weights, in kAllUtilityFactors order: priority, urgency, benefit,
    // risk, effort, commitment. Σ = 1.0 within the guard's tolerance.
    // Per-type priors {benefit, risk, effort}, in kAllObjectiveTypes
    // order — M2 placeholders (proposal §3.2's table):
    {{0.5f, 0.3f, 0.5f}, // kMoveToLocation — baseline travel goal
     {0.7f, 0.4f, 0.4f},   // kFollow — staying with the group is the
                           //   surviving generation rule's business
     {0.3f, 0.1f, 0.1f},   // kStay — safe and cheap, low upside
     {0.6f, 0.6f, 0.7f},   // kInvestigate — walking toward the unknown:
                           //   valuable, risky, expensive
     {0.4f, 0.2f, 0.2f},   // kAvoidArea — the goal *is* safety, but
                           //   proximity to the feared area costs
     {0.8f, 0.6f, 0.5f},   // kAttack (SIM-044) — valuable, risky, costly
     {1.0f, 0.9f, 0.7f},   // kRetreat (SIM-104 retune) — under attack,
                           //   withdrawal is the top-stakes, top-value
                           //   goal. Every factor adds positively, so a
                           //   safe-and-cheap row would score below the
                           //   attack it must displace. SIM-063 tunes.
     {0.5f, 0.1f, 0.2f},   // kHide (SIM-045) — concealment is valuable,
                           //   low-risk, cheap (a lurk costs little; the
                           //   upside is survival, not the strike)
     {0.7f, 0.3f, 0.3f}},  // kSearchArea (SIM-045) — searching is
                           //   valuable, moderately risky, costly (the
                           //   physical sweep; the contest may find
                           //   nothing). Both SIM-045 rows are M2
                           //   placeholders — SIM-063 tunes.
    1.0f, // commitmentPrimary — full standing bias.
    0.5f, // commitmentSecondary — partial.
    0.0f  // commitmentUnheld — none; the bias is "what's in hand".
};

/// \brief True iff every authored value in \c terms is finite and within
/// [0, 1] — the compile-time guard for the default table (the
/// \c kGenerationPrioritiesFinite precedent; the range check subsumes
/// finiteness: NaN fails \c v >= 0.0f, so a non-finite value fails the
/// guard). Runtime-supplied terms are the caller's responsibility; the
/// scorer's normaliser is their fail-closed net (every raw and every
/// weight passes through it at the arithmetic site).
constexpr bool kEvaluationTermsValuesValid(const EvaluationTerms &terms) noexcept {
  for (float weight : terms.weights) {
    if (!(weight >= 0.0f && weight <= 1.0f)) {
      return false;
    }
  }
  for (const PerTypeTerms &row : terms.byType) {
    if (!(row.benefit >= 0.0f && row.benefit <= 1.0f) ||
        !(row.risk >= 0.0f && row.risk <= 1.0f) ||
        !(row.effort >= 0.0f && row.effort <= 1.0f)) {
      return false;
    }
  }
  return terms.commitmentPrimary >= 0.0f && terms.commitmentPrimary <= 1.0f &&
         terms.commitmentSecondary >= 0.0f &&
         terms.commitmentSecondary <= 1.0f && terms.commitmentUnheld >= 0.0f &&
         terms.commitmentUnheld <= 1.0f;
}

static_assert(kEvaluationTermsValuesValid(kDefaultEvaluationTerms),
              "every value in kDefaultEvaluationTerms must be finite and "
              "within [0, 1] (SIM-022 D6's compile-time half)");

static_assert(std::size(kDefaultEvaluationTerms.byType) == kObjectiveTypeCount,
              "kDefaultEvaluationTerms must carry one prior row per "
              "ObjectiveType — the enum is the policy key");

/// \brief The weights' sum — the guard's arithmetic, exposed because the
/// suite pins the default's actual sum (a pinned evaluated value beats a
/// pinned ideal when decimal weights meet binary floats).
inline constexpr float kTermsWeightSum(const EvaluationTerms &terms) noexcept {
  float sum = 0.0f;
  for (float weight : terms.weights) {
    sum += weight;
  }
  return sum;
}

/// The weight-sum guard: 1.0 within tolerance. Exact equality is not the
/// right contract — 0.30f/0.15f/... are not exact binary floats and their
/// constexpr sum need not be bit-1.0; the tolerance is the
/// determinism-relevant fact, and the default's actual sum is pinned in
/// the test suite (proposal §5).
static_assert(kTermsWeightSum(kDefaultEvaluationTerms) >= 1.0f - 1e-5f &&
                  kTermsWeightSum(kDefaultEvaluationTerms) <= 1.0f + 1e-5f,
              "kDefaultEvaluationTerms weights must sum to 1.0 within "
              "tolerance — a score is a convex combination of [0, 1] raws");

/// \brief True iff every weight is strictly positive (and non-NaN —
/// \c !(w > 0.0f) fails for NaN too). The third guard, and the one that
/// closes the aggregate-init omission gap: a missing weight entry in
/// \c kDefaultEvaluationTerms value-initialises to 0.0f, which the range
/// guard (0.0f is in [0, 1]) and the sum guard (1.0 + 0.0 = 1.0) would
/// both wave through silently; requiring strict positivity makes the
/// omission fail the build at the default table — the
/// \c kGenerationRules size-assert precedent's intent (SIM-022 §7, review
/// MAJOR-1). A zero default weight is thus a deliberate, build-forced
/// act: remove the factor or raise the guard on purpose.
constexpr bool kUtilityWeightsPositive(const EvaluationTerms &terms) noexcept {
  for (float weight : terms.weights) {
    if (!(weight > 0.0f)) {
      return false;
    }
  }
  return true;
}

static_assert(kUtilityWeightsPositive(kDefaultEvaluationTerms),
              "every weight in kDefaultEvaluationTerms must be strictly "
              "positive — an omitted aggregate-init weight would otherwise "
              "value-initialise to 0.0f and pass the range and sum guards "
              "silently (SIM-022 review MAJOR-1)");

/// \brief Clamp \c value into [0, 1], fail-closed on non-finite input.
///
/// The normaliser every raw input passes before entering the arithmetic
/// (proposal §3.7, D6): finite values in [0, 1] pass through unchanged;
/// finite values outside clamp to the bound (a priority of 1.7 reads as
/// 1.0 — "maximally important" survives; the exact magnitude was
/// out-of-scale anyway); **non-finite values (NaN, ±inf) return 0.0f** —
/// the NaN self-equality test is the \c kGenerationPriorityIsFinite
/// precedent, and a non-finite raw contributes nothing to its factor and
/// poisons nothing (\c UtilityScore::total stays finite because every
/// addend is). The normaliser is where SIM-017 D8's first-consumer fork
/// is exercised — *"demand finite values at the scoring boundary"* —
/// instead of validated \c ObjectiveDefinition construction (which would
/// ripple through every by-value holder copy).
constexpr float kUnitClamp(float value) noexcept {
  constexpr float kInf = std::numeric_limits<float>::infinity();
  if (value != value) {
    return 0.0f; // NaN: fail closed.
  }
  if (value == kInf) {
    return 0.0f; // +infinity: broken, not "maximally important" — fail
                 // closed (the fail-safe posture, not a fail-optimistic
                 // one).
  }
  if (value < 0.0f) {
    return 0.0f; // -infinity included: fail closed.
  }
  return value > 1.0f ? 1.0f : value;
}

// ---------------------------------------------------------------------------
// The agent context — SIM-033's seam
// ---------------------------------------------------------------------------

/// \brief The agent-state half of the decision context: what the agent
///   brings to the evaluation, beside the terms' model half.
///
/// Five fields ship: \c fearFraction (SIM-033), the \c attributes set and
/// \c towardTarget (SIM-036, by owner ruling), and — completing the seam
/// (SIM-037) — the \c personality definition and the \c condition state.
/// The agent's emotional, dispositional, social and bodily state are all
/// here. Every default is **neutral**: every score computed without a
/// context equals its pre-extension value bit-identically — fear 0's
/// damping is \c × 1.0f exactly, the neutral attribute set's centred
/// modulations are \c × 1.0f exactly, a neutral personality's signed
/// modulations are \c × 1.0f exactly (tendency 0), a neutral
/// relationship's affinity pull is 0, and a healthy condition's strain is
/// 0.
///
/// Plain data — trivially copyable, aggregate, the \c EvaluationTerms
/// discipline. The fields were added additively, each with a neutral
/// default, so each field's absence is the neutral behaviour and adding one
/// never changes a score computed without it. The context is a **value the
/// caller supplies** — the world-side resolution happens at the chain tier
/// (SIM-029's traced chain resolves \c fearFraction from the world,
/// \c findAttributeSet for the attribute set, \c findPersonalityDefinition
/// for the personality, \c findPhysicalCondition for the condition, and
/// \c findRelationship per candidate for \c towardTarget), and the
/// scorer's purity is untouched (no world, no agent, no clock in any
/// signature). The include direction holds: \c attribute.hpp,
/// \c personality.hpp, \c physical_condition.hpp and \c relationship.hpp
/// are world-free value modules (all forward-declare \c WorldState), so
/// this header still cannot name a world type.
///
/// Why fear rides risk and is not a seventh factor: fear is per-agent,
/// so its raw would be constant across one evaluation set — a constant
/// shift leaves every pairwise difference, and therefore the winner and
/// the margin comparison, unchanged (decision-inert). Damping the risk
/// raw instead moves candidates **relatively** (a high-risk type damps
/// harder in absolute terms than a low-risk one), which is exactly the
/// ticket's "input to decision evaluation rather than directly forcing an
/// action" (SIM-033 proposal §3.5; Q2 records the risk-semantics
/// assumption). Bravery (risk) and leadership (social benefit) ride the
/// same relatively-moving shape for the same reason; \c towardTarget's
/// arithmetic had to respect it too (a per-candidate constant is
/// decision-inert across the set — SIM-037's design space). SIM-037: the
/// relationship pull varies per candidate (the targets differ), so it
/// moves rankings; the personality and condition modulations ride the
/// relatively-moving shapes as well — they scale per-type priors (risk,
/// benefit and effort vary per type), never a constant across the set.
struct EvaluationContext {
  float fearFraction = 0.0f; ///< The agent's fear in [0, 1]; normalised at
                             ///< the arithmetic site (\c kUnitClamp —
                             ///< non-finite fails closed to 0, i.e. no
                             ///< modulation). Default-initialised neutral:
                             ///< an unmentioned context is fear 0.

  AttributeSet attributes =
      AttributeSet::neutral(); ///< The agent's authored attribute set
                               ///< (SIM-036). All seven ride in; the
                               ///< scorer's arithmetic reads exactly two —
                               ///< bravery (risk) and leadership (social
                               ///< benefit) — the other five are inert at
                               ///< the scorer by design (their effects live
                               ///< in the responsible systems). The default
                               ///< is the neutral set: every score computed
                               ///< without an authored set is bit-identical
                               ///< to the pre-SIM-036 value (the centred
                               ///< modulations are \c × 1.0f exactly at
                               ///< fraction 0.5).

  Relationship towardTarget =
      Relationship::neutral(); ///< The agent's relationship toward **this
                               ///< candidate's target** (SIM-036, owner
                               ///< ruling; SIM-035's directed-pair value).
                               ///< Resolved per candidate at the chain tier
                               ///< through \c findRelationship — an
                               ///< \c EntityTarget's agent when the
                               ///< candidate carries one, neutral for every
                               ///< other target payload and every fail-safe
                               ///< miss (absent pair *is* neutral). The
                               ///< default is neutral. SIM-037: the
                               ///< arithmetic reads it — \c
                               ///< relationshipAffinityPull modulates the
                               ///< benefit raw; a neutral relationship
                               ///< pulls 0 (\c × 1.0f exactly), so
                               ///< non-agent targets and every fail-safe
                               ///< miss stay bit-identical.

  PersonalityDefinition personality =
      PersonalityDefinition::neutral(); ///< The agent's authored personality
                                        ///< (SIM-037; SIM-031's validated
                                        ///< value). All four traits ride in;
                                        ///< the scorer's arithmetic reads
                                        ///< exactly three — risk preference
                                        ///< and caution (the risk
                                        ///< composition), sociability (the
                                        ///< social types' benefit) —
                                        ///< emotional stability is inert at
                                        ///< the scorer by design (SIM-033's
                                        ///< fear dynamics own it). The
                                        ///< default is the neutral
                                        ///< definition: every tendency 0
                                        ///< makes every signed modulation
                                        ///< \c × 1.0f exactly.

  PhysicalCondition condition =
      PhysicalCondition::healthy(); ///< The agent's current physical
                                    ///< condition (SIM-037; SIM-032's
                                    ///< validated value). Both axes ride
                                    ///< in; \c conditionStrain turns them
                                    ///< into the effort-side strain of the
                                    ///< exerting goal types. SIM-069:
                                    ///< the strain is a replaceable
                                    ///< placeholder — richer future
                                    ///< physiology grows custom logic
                                    ///< inside the helper, never a new
                                    ///< seam.
                                    ///< **Feasibility lives elsewhere**
                                    ///< (SIM-032's planner/executor gates —
                                    ///< untouched); this field is the
                                    ///< preference half. The default is the
                                    ///< healthy state: strain 0 makes the
                                    ///< effort modulation \c × 1.0f
                                    ///< exactly.
};

static_assert(std::is_trivially_copyable_v<EvaluationContext>,
              "EvaluationContext must be a plain value: the context is data "
              "the caller supplies and scorers copy by value");

static_assert(std::is_aggregate_v<EvaluationContext>,
              "EvaluationContext must be a pure aggregate: every field is "
              "data, supplied by the caller — no constructor, no behaviour");

/// \brief How strongly fear damps the risk factor's raw.
///
/// **Gameplay placeholder** (SIM-033 Q4, flagged): the risk raw is scaled
/// by \c (1 − fearFraction × this), so at full fear the risk factor
/// contributes a quarter of its unmodulated raw; at fear 0 the factor is
/// unchanged bit-exactly. One number, isolated here, editable in one place
/// (the SIM-032 Q3 precedent). The damping assumes the shipped
/// positive-contribution arithmetic reads risk as attraction/appetite
/// (SIM-033 Q2: if review rules repulsion semantics, this single site
/// flips).
inline constexpr float kFearRiskDamping = 0.75f;

// ---------------------------------------------------------------------------
// The attribute modulations — SIM-036
// ---------------------------------------------------------------------------

/// \brief How strongly bravery shifts the risk factor's raw.
///
/// **Gameplay placeholder** (SIM-036 proposal D3, flagged): the risk raw
/// is scaled by the centred multiplier \c (1 + (braveryFraction − 0.5) ×
/// 2 × this), composed with the fear damping in pinned order (fear →
/// bravery → \c kUnitClamp). Neutral bravery (0.5) is \c × 1.0f exactly;
/// bravery 100 scales risk by \c (1 + this), bravery 0 by \c (1 − this).
/// One number, isolated here, editable in one place (the SIM-032 Q3 /
/// SIM-033 Q4 precedent). The centred shape reads as *bravery strengthens
/// the risk pull, timidity weakens it* — the personality-side counterweight
/// to the shipped fear damping (risk is a pull, not a penalty:
/// psychology.md's SIM-033 billing) — never immunity, never a probability
/// (SIM-022 §3.9's posture).
inline constexpr float kBraveryRiskWeight = 0.25f;

/// \brief How strongly leadership shifts the benefit raw of social goals.
///
/// **Gameplay placeholder** (SIM-036 proposal D4, flagged): the same
/// centred shape as \c kBraveryRiskWeight, applied to the benefit raw of
/// the goal types \c kSocialObjectiveTypes marks — "coordination" today
/// means following-with-the-group; a future coordination goal extends the
/// table with one entry, never a scattered conditional.
inline constexpr float kLeadershipSocialBenefitWeight = 0.25f;

/// \brief Which goal types count as social/coordination, indexed by
///   \c ObjectiveType (completeness-asserted — the \c kActionConditionGated
///   pattern: the enum is the policy key, the table is the declaration).
///
/// Today exactly \c kFollow is true: staying with the group is the one
/// coordination goal in the shipped vocabulary. \c kStay is deliberately
/// **not** social (SIM-036 proposal Q2): staying put is safety/holding
/// behaviour, not coordination. Extending the table is a one-entry act
/// when a coordination goal exists.
inline constexpr bool kSocialObjectiveTypes[kObjectiveTypeCount] = {
    /* kMoveToLocation */ false,
    /* kFollow         */ true,
    /* kStay           */ false,
    /* kInvestigate    */ false,
    /* kAvoidArea      */ false,
    /* kAttack         */ false,
    /* kRetreat        */ false,
    /* kHide           */ false,     // SIM-045: self-concealment is not
    /* kSearchArea     */ false};    //   coordination (the kStay
                                     //   precedent: safety/holding).

static_assert(std::size(kSocialObjectiveTypes) == kObjectiveTypeCount,
              "every ObjectiveType must have exactly one entry in "
              "kSocialObjectiveTypes");

/// \brief True iff \c type is a social/coordination goal type.
///
/// Fail-closed on a garbage type enumerator (the \c perTypeTermsFor
/// posture): an out-of-range index is not social — the authored tables are
/// compile-checked in range, so the guard is defense in depth.
constexpr bool kIsSocialObjective(ObjectiveType type) noexcept {
  const std::size_t index = static_cast<std::size_t>(type);
  return index < kObjectiveTypeCount && kSocialObjectiveTypes[index];
}

// ---------------------------------------------------------------------------
// The psychological modulations — SIM-037
// ---------------------------------------------------------------------------

// The three remaining context families meet the arithmetic here: the
// personality's signed traits (risk preference, caution, sociability), the
// per-candidate relationship value, and the agent's physical condition.
// Every modulation is a pure function of context values (the validate-once
// types guarantee in-range inputs — no normaliser is needed, the same
// posture as the shipped attribute reads), every multiplier is × 1.0f
// exactly at its neutral input, and the composition orders are pinned in
// scoreFromFactors (fear → bravery → risk preference → caution for risk;
// leadership → sociability → relationship for benefit).

/// \brief How strongly risk preference shifts the risk factor's raw.
///
/// **Gameplay placeholder** (SIM-037 Q6, flagged): the risk raw is scaled
/// by the signed multiplier \c (1 + riskPreferenceFraction × this), so
/// risk-seeking (fraction +1) raises the pull toward risk-attractive goals
/// and risk-averse (−1) lowers it; neutral (0) is \c × 1.0f exactly. The
/// sign does signed work — neither pole is \"better\" (SIM-031 D3). Bounded
/// by 0.5: the multiplier stays ≥ 0.5 across the whole authored range,
/// positive by construction (the constant-range pin, T2). One number,
/// isolated here, editable in one place (the SIM-032 Q3 / SIM-033 Q4 /
/// SIM-036 D3 precedent).
inline constexpr float kRiskPreferenceRiskWeight = 0.25f;

/// \brief How strongly caution shifts the risk factor's raw.
///
/// **Gameplay placeholder** (SIM-037 Q6, flagged): the same signed shape
/// as \c kRiskPreferenceRiskWeight with the sign flipped — \c (1 −
/// cautionFraction × this): harm-averse caution (fraction +1) *weakens*
/// the risk pull, recklessness (−1) strengthens it; neutral (0) is \c
/// × 1.0f exactly. Caution is the restraint mechanism the AC's \"tolerate
/// greater risk **without becoming reckless**\" requires (personality.md's
/// billing), and it is structurally independent of bravery — no code path
/// derives one from the other. Same bound: ≥ 0.5 across the authored
/// range.
inline constexpr float kCautionRiskWeight = 0.25f;

/// \brief How strongly sociability shifts the benefit raw of social goals.
///
/// **Gameplay placeholder** (SIM-037 Q6, flagged): the signed multiplier
/// \c (1 + sociabilityFraction × this) applies to the benefit raw of the
/// \c kSocialObjectiveTypes table's types — the disposition half beside
/// leadership's capacity half (attribute vs. trait; the two compose,
/// pinned order, and neither conflates the other). Neutral (0) is \c
/// × 1.0f exactly; bounded as above.
inline constexpr float kSociabilitySocialWeight = 0.25f;

// The relationship weights — one per dimension, the affinity helper's
// tuning surface. The positive weights sum to 0.60 ≤ 1.0 and the
// hostility weight is ≤ 1.0, so the relationship modulation \c (1 + pull)
// stays positive over the whole authored range (pull ∈ [−0.40, +0.60]) —
// the constant-range pin, T2. **Gameplay placeholders** (SIM-037 Q6).

/// \brief Friendship's weight in the affinity pull (raises benefit).
inline constexpr float kRelationshipFriendshipWeight = 0.15f;
/// \brief Trust's weight in the affinity pull (raises benefit).
inline constexpr float kRelationshipTrustWeight = 0.20f;
/// \brief Loyalty's weight in the affinity pull (raises benefit).
inline constexpr float kRelationshipLoyaltyWeight = 0.10f;
/// \brief Dependency's weight in the affinity pull (raises benefit).
inline constexpr float kRelationshipDependencyWeight = 0.15f;
/// \brief Hostility's weight in the affinity pull (**lowers** benefit —
/// its own axis, never the negative of friendship).
inline constexpr float kRelationshipHostilityWeight = 0.40f;

/// \brief How strongly condition strain damps the effort raw of exerting
///   goal types.
///
/// **Gameplay placeholder** (SIM-037 Q6, flagged; direction corrected by
/// SIM-069): the effort raw of an exerting type is scaled by \c (1 −
/// strain × this), so a degraded body (high fatigue or low health) weighs
/// exertion-heavy goals lower and deprioritises them; a healthy body
/// (strain 0) is \c × 1.0f exactly. The damping is SIM-033's shape for
/// fear and the only shape the six-factor arithmetic supports: every
/// factor contributes positively, so deprioritisation means *lowering*
/// the raw — SIM-037 shipped this site as a raise and inverted the
/// effect; SIM-069 fixes the direction. Bounded so the multiplier stays
/// in \c [1 − this, 1] — positive across the whole authored range (the
/// constant-range pin, T2). The strain itself is \c conditionStrain
/// below. One number, isolated here.
inline constexpr float kConditionEffortWeight = 0.75f;

/// \brief Which goal types count as exerting, indexed by \c ObjectiveType
///   (completeness-asserted — the \c kSocialObjectiveTypes pattern: the
///   enum is the policy key, the table is the declaration).
///
/// The objective-level reading of SIM-032 Q2's exertion reasoning: the
/// types that walk or strain (travel, following, investigating a
/// disturbance, striking — SIM-044, hiding and searching — SIM-045) are
/// exerting; holding position and retreating from an area are not. The
/// planner-level action gate (\c kActionConditionGated) is a different
/// table for a different enum — this one never feeds it.
inline constexpr bool kExertingObjectiveTypes[kObjectiveTypeCount] = {
    /* kMoveToLocation */ true,
    /* kFollow         */ true,
    /* kStay           */ false,
    /* kInvestigate    */ true,
    /* kAvoidArea      */ false,
    /* kAttack         */ true,
    /* kRetreat        */ false,
    /* kHide           */ true,  // SIM-045: kHide's fatigue cost.
    /* kSearchArea     */ true}; // SIM-045: the search's physical sweep.

static_assert(std::size(kExertingObjectiveTypes) == kObjectiveTypeCount,
              "every ObjectiveType must have exactly one entry in "
              "kExertingObjectiveTypes");

/// \brief True iff \c type is an exerting goal type.
///
/// Fail-closed on a garbage type enumerator (the \c kIsSocialObjective
/// posture): an out-of-range index is not exerting.
inline constexpr bool kIsExertingObjective(ObjectiveType type) noexcept {
  const std::size_t index = static_cast<std::size_t>(type);
  return index < kObjectiveTypeCount && kExertingObjectiveTypes[index];
}

/// \brief One relationship dimension's value as a [0, 1] fraction.
///
/// The scale's single conversion rule (\c RelationshipValue is 0–100 —
/// the \c attributeFraction / \c tendencyFraction precedent: unit
/// conversion, not a probability, not a bonus). Validated inputs only —
/// every \c Relationship instance holds in-range values by construction.
inline constexpr float
relationshipDimensionFraction(RelationshipValue value) noexcept {
  return static_cast<float>(value) /
         static_cast<float>(kMaxRelationshipValue);
}

/// \brief THE affinity pull: what one relationship value exerts on the
///   benefit of a goal whose target is that agent.
///
/// \verbatim
/// pull = friendshipF × kW_friendship + trustF × kW_trust
///      + loyaltyF   × kW_loyalty    + dependencyF × kW_dependency
///      − hostilityF × kW_hostility
/// \endverbatim
///
/// The four attachment dimensions raise the pull; hostility lowers it —
/// its own axis, never the negative of friendship (relationship.hpp's
/// declaration honoured literally). Pure: no world, no agent; the
/// summation order is fixed (declaration order of the dimensions), so the
/// result is bit-deterministic. Neutral relationship ⇒ pull 0 ⇒ the
/// benefit modulation \c (1 + pull) is \c × 1.0f exactly — which is why
/// non-agent targets and every fail-safe miss (absent pair *is* neutral)
/// need no special case at the arithmetic site. The pull's range over the
/// authored space is [−0.40, +0.60] with the shipped weights (positive;
/// the constant-range pin).
inline constexpr float
relationshipAffinityPull(const Relationship &relationship) noexcept {
  return relationshipDimensionFraction(
             relationship.get(RelationshipDimension::kFriendship)) *
             kRelationshipFriendshipWeight +
         relationshipDimensionFraction(
             relationship.get(RelationshipDimension::kTrust)) *
             kRelationshipTrustWeight +
         relationshipDimensionFraction(
             relationship.get(RelationshipDimension::kLoyalty)) *
             kRelationshipLoyaltyWeight +
         relationshipDimensionFraction(
             relationship.get(RelationshipDimension::kDependency)) *
             kRelationshipDependencyWeight -
         relationshipDimensionFraction(
             relationship.get(RelationshipDimension::kHostility)) *
             kRelationshipHostilityWeight;
}

/// \brief THE strain: how much the body's worst limitation discounts the
///   effort pull of exerting goals. \c max(fatigue fraction, 1 − health
///   fraction), in [0, 1].
///
/// The **max**, not a sum: one dominant limitation decides the damping
/// (an exhausted but unhurt body and a hurt but rested one each strain
/// once), the value stays in [0, 1] without renormalisation, and a
/// healthy condition (fatigue 0, health 100) strains exactly 0 — the
/// effort modulation \c (1 − strain × kW) is then \c × 1.0f bit-exactly.
/// Pure: no world, no agent; validated inputs only. The feasibility
/// question (\"can the body attempt the action?\") is SIM-032's rule's
/// alone — this helper is the preference half only.
///
/// **Replaceable placeholder** (SIM-069 owner ruling): the two-axis
/// strain models today's simple condition (health + fatigue). Future
/// physiology — a richer set of values whose effects need custom logic —
/// replaces this helper's internals; the seam around it (the context
/// field and its chain-tier resolution) is permanent, and the scorer's
/// arithmetic site stays as it is.
inline constexpr float
conditionStrain(const PhysicalCondition &condition) noexcept {
  const float fatigue = static_cast<float>(
      condition.get(PhysicalDimension::kFatigue)) /
      static_cast<float>(kMaxConditionValue);
  const float hurt =
      1.0f - static_cast<float>(condition.get(PhysicalDimension::kHealth)) /
                 static_cast<float>(kMaxConditionValue);
  return fatigue > hurt ? fatigue : hurt;
}

// ---------------------------------------------------------------------------
// The score and the breakdown
// ---------------------------------------------------------------------------

/// \brief One factor's accounted contribution: what entered, what scaled
/// it, what it made.
///
/// The breakdown's atom — the explanation unit (AC1). \c raw is the
/// factor's normalised input in [0, 1] (after \c kUnitClamp); \c weight
/// is the terms' weight for the factor; \c weighted is \c raw × \c weight
/// — a single IEEE-754 multiply, no fused or reassociated forms. The
/// pre-normalisation value (an unclamped priority, a NaN seed, an
/// un-damped risk raw) is recoverable from the candidate, the terms and
/// the context — the scorer is a pure function of all three — so the
/// breakdown loses nothing the caller cannot recompute. SIM-033: the kRisk
/// row's \c raw is the **damped** value (what entered the arithmetic); the
/// un-damped prior stays recoverable from the terms plus the context.
struct FactorTerm {
  float raw;      ///< The normalised input, [0, 1].
  float weight;   ///< The factor's weight from the terms.
  float weighted; ///< raw * weight — the contribution to the total.
};

static_assert(std::is_trivially_copyable_v<FactorTerm>,
              "FactorTerm must be a plain value: scores are copied and "
              "compared by value, and the determinism tests compare bits");

static_assert(std::is_aggregate_v<FactorTerm>,
              "FactorTerm must be a pure aggregate: every field is data, "
              "computed by the scorer");

/// \brief One candidate's utility score: the total plus the breakdown.
///
/// \c total is the sum of the six \c weighted contributions **in enum
/// order** — a documented determinism fact (float addition is not
/// associative; fixing the order fixes the result bit-for-bit), and it
/// makes the explainability pin exact: Σ \c factors[i].weighted ==
/// \c total, bit-identically. With the terms' guards holding, the total
/// is a convex combination of [0, 1] values: a score in [0, 1], always.
///
/// A score is a **returned value**: stored nowhere — not in the set
/// (SIM-021 §5.1), not in the manager (SIM-019 §3.10), not in the world —
/// and it never becomes a priority (SIM-019 D3: the two vocabularies
/// never mix). Ranking is not here either: the total is a number to
/// compare, not an ordering — tie-breaks, hysteresis and the switching
/// decision are SIM-023's selection policy (proposal D3).
struct UtilityScore {
  float total; ///< Σ weighted, enum order; [0, 1] under the terms guards.
  FactorTerm factors[kUtilityFactorCount]; ///< Per-factor accounting,
                                           ///< indexed by \c UtilityFactor.
};

static_assert(std::is_trivially_copyable_v<UtilityScore>,
              "UtilityScore must be a plain value: scores are copied, "
              "compared and digested by value");

static_assert(std::is_aggregate_v<UtilityScore>,
              "UtilityScore must be a pure aggregate: every field is data, "
              "computed by the scorer");

/// \brief A scored evaluation set: per-factor scores mirroring the set.
///
/// \c held[i] is the score of \c set.held[i] and \c generated[i] of \c
/// set.generated[i] — **index-aligned with the input set, set order
/// preserved verbatim** (slot order for held, production order for
/// generated; the mirror contract, proposal §3.5). The vector *is* the
/// origin: no origin field, no payload copies (no duplication of the
/// candidates, no drift between what was scored and what the set holds)
/// — SIM-021 D6's rationale extended to the output side.
///
/// A mirror, not a ranking: nothing here sorts or compares entries —
/// ordering for selection is SIM-023's call (its ACs are tie-break and
/// hysteresis policy), and a shipped tie-break would pre-empt the
/// selector's one genuinely open design question. An empty set scores to
/// an empty scored set: "nothing to score" is the mirror of the set's
/// "no candidates" state — a value, not an absence.
struct ObjectiveScoreSet {
  std::vector<UtilityScore> held;      ///< Index-aligned with \c
                                       ///< ObjectiveCandidateSet::held.
  std::vector<UtilityScore> generated; ///< Index-aligned with \c
                                       ///< ObjectiveCandidateSet::generated.
};

static_assert(std::is_aggregate_v<ObjectiveScoreSet>,
              "ObjectiveScoreSet must be a pure aggregate: both vectors are "
              "data, supplied by scoring — no constructor, no behaviour, no "
              "ranking (SIM-022 D3)");

// ---------------------------------------------------------------------------
// The entry points
// ---------------------------------------------------------------------------

/// \brief Score one held candidate.
///
/// Reads exactly three things from the entry — the definition's \c type
/// (the per-type prior key) and \c urgencyDefault (the urgency seed), the
/// committed \c priority, and the \c slot (the commitment standing) — and
/// nothing else: \c progress, \c source, \c startedAt and \c
/// priorityDefault are deliberately not inputs (proposal §3.2/§5 — the
/// explicit priority channel is authoritative; no factor is billed for
/// progress or source; elapsed time would need a clock the set does not
/// carry). The set's filters are not re-litigated: an entry here is
/// already eligible and world-valid (collection is the gate), so no
/// validity, status or liveness check exists to perform.
///
/// Pure and \c noexcept: no world, no clock, no allocation, no throwing.
/// Same entry + same terms + same context → bit-identical score (§3.8's
/// determinism facts: enum-order summation, single multiplies).
///
/// \param entry the held candidate (an \c ObjectiveCandidateSet entry, or
///   any value-constructed equivalent — scoring reads no world state)
/// \param terms the evaluation terms (default: \c kDefaultEvaluationTerms)
/// \param context the agent-state inputs (default: neutral — bit-identical
///   to the pre-SIM-033 score; fear SIM-033, personality/condition SIM-037)
UtilityScore scoreObjective(const ObjectiveEntry &entry,
                            const EvaluationTerms &terms = kDefaultEvaluationTerms,
                            const EvaluationContext &context = {}) noexcept;

/// \brief Score one generated candidate.
///
/// Reads the definition's \c type and \c urgencyDefault, the candidate's
/// explicit (rule-table) \c priority, and the terms' unheld commitment
/// value — the generated half of the commitment factor, with no slot to
/// read. The same three non-inputs as the held overload (\c rule provenance
/// is diagnostics' handle, not a scored input — SIM-020's candidate docs).
///
/// Pure and \c noexcept; same guarantees as the held overload. The two
/// overloads share one arithmetic path internally, so a candidate scored
/// through either sees identical per-factor behaviour (AC2's independence
/// is a property of the factors, not of the origin).
///
/// \param candidate the generated candidate (an \c
///   ObjectiveCandidateSet entry, or any value-constructed equivalent)
/// \param terms the evaluation terms (default: \c kDefaultEvaluationTerms)
/// \param context the agent-state inputs (default: neutral — SIM-033;
///   completed by SIM-037)
UtilityScore scoreObjective(const ObjectiveCandidate &candidate,
                            const EvaluationTerms &terms = kDefaultEvaluationTerms,
                            const EvaluationContext &context = {}) noexcept;

/// \brief Score a whole evaluation set — the mirror.
///
/// Loops the set's two vectors through the matching overload; nothing
/// else. The output is index-aligned with the input (\c scored.held[i] ↔
/// \c set.held[i], likewise generated), set order preserved verbatim, no
/// sorting, no comparison across entries, no storage (the scored set is a
/// returned value). An empty set scores to an empty scored set.
///
/// Not \c noexcept: it allocates (the vectors), the codebase-wide
/// vector-returning posture (\c collectObjectiveCandidates' shape) —
/// \c bad_alloc excepted, nothing else throws.
///
/// \param set the evaluation set (SIM-021's output) — read-only
/// \param terms the evaluation terms (default: \c kDefaultEvaluationTerms)
/// \param context the agent-state inputs (default: neutral — SIM-033;
///   completed by SIM-037; the traced selection chain resolves the
///   agent's state into it)
ObjectiveScoreSet scoreObjectiveSet(const ObjectiveCandidateSet &set,
                                    const EvaluationTerms &terms = kDefaultEvaluationTerms,
                                    const EvaluationContext &context = {});

} // namespace barricade