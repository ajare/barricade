// SIM-022: Objective utility scoring — the evaluation layer. See
// objective_scoring.hpp for the public surface and the design decisions
// (D1-D7), docs/proposals/sim-022-objective-utility-evaluation.md for the
// rationale, and docs/systems/objectives.md for the high-level concept doc.

#include "barricade/world/objective_scoring.hpp"

#include <cstddef>
#include <vector>

namespace barricade {

namespace {

/// The per-type prior row for \c type — fail-closed on a garbage type
/// enumerator: an out-of-range index (hand-built definition, corrupted
/// value) scores the three per-type factors zero instead of reading out
/// of bounds (the \c generationRuleFor sentinel posture; the authored
/// tables are compile-checked in range, so the guard is defense in
/// depth).
PerTypeTerms perTypeTermsFor(ObjectiveType type,
                             const EvaluationTerms &terms) noexcept {
  const std::size_t index = static_cast<std::size_t>(type);
  return index < kObjectiveTypeCount ? terms.byType[index]
                                     : PerTypeTerms{0.0f, 0.0f, 0.0f};
}

/// The one arithmetic path both overloads share: assemble the six raws
/// (normalised, enum order), pair each with its weight, and sum in enum
/// order — the determinism facts (single multiplies; fixed summation
/// order) live here, once (proposal §3.8).
///
/// \c type keys the per-type row; \c priority, \c urgency and \c
/// commitment arrive already resolved by the caller (each origin knows
/// where its own numbers live — the committed priority, the definition's
/// seed, the slot's standing), so the two overloads stay thin and the
/// per-factor behaviour is identical across origins by construction.
///
/// SIM-033: the \c context's fear fraction damps the **risk** raw at the
/// one arithmetic site below — \c (1 − fear × damping) scales it, so fear
/// 0 is the identity (multiply-by-1.0f is exact: every pre-SIM-033 score
/// is bit-identical under the neutral context) and a frightened agent
/// weighs risk-attractive goals lower relative to safe ones. SIM-036:
/// bravery shifts the same raw (centred multiplier, composed after the
/// fear damping in pinned order) and leadership shifts the **benefit** raw
/// of the social goal types. SIM-037 completes the context's reach: risk
/// preference and caution (signed, personality) join the risk composition
/// (pinned order fear → bravery → risk preference → caution → clamp);
/// leadership → sociability (signed, social types only) → the relationship
/// affinity pull compose onto the **benefit** raw; and the **effort** raw
/// of the exerting goal types is damped by the agent's physical condition
/// (SIM-069 corrected the strain's direction — see the composition site).
/// No other factor reads the context, and every neutral input
/// is \c × 1.0f exactly, so the neutral context reproduces every
/// pre-SIM-037 score bit-identically.
UtilityScore scoreFromFactors(ObjectiveType type, float priority, float urgency,
                              float commitment,
                              const EvaluationTerms &terms,
                              const EvaluationContext &context) noexcept {
  const PerTypeTerms row = perTypeTermsFor(type, terms);
  // The risk composition (SIM-033 §3.5 + SIM-036 D3 + SIM-037 D2), order
  // pinned fear → bravery → risk preference → caution → clamp: the fear
  // fraction passes through the existing fail-closed normaliser first
  // (non-finite → 0 → no modulation), then scales the clamped prior; the
  // centred bravery multiplier (1 + (f − 0.5) × 2 × w) scales the
  // fear-damped product; SIM-037's signed personality multipliers —
  // risk preference (1 + pref × w) and caution (1 − caution × w) —
  // complete the chain. Neutral fear, neutral bravery and neutral traits
  // are each × 1.0f exactly, so the neutral context reproduces the
  // pre-SIM-033 factor bit-identically (multiply-by-1.0f is exact;
  // left-to-right association is the documented order). The weights are
  // bounded so every multiplier stays positive across the whole authored
  // range — the product cannot invert a factor's sign before the clamp.
  const float fear = kUnitClamp(context.fearFraction);
  const float bravery =
      attributeFraction(context.attributes.get(AttributeKind::kBravery));
  const float braveryRiskMod =
      1.0f + (bravery - 0.5f) * 2.0f * kBraveryRiskWeight;
  const float riskPreference = tendencyFraction(
      context.personality.get(PersonalityTraitKind::kRiskPreference));
  const float riskPreferenceRiskMod =
      1.0f + riskPreference * kRiskPreferenceRiskWeight;
  const float caution = tendencyFraction(
      context.personality.get(PersonalityTraitKind::kCaution));
  const float cautionRiskMod = 1.0f - caution * kCautionRiskWeight;
  const float risk =
      kUnitClamp(kUnitClamp(kUnitClamp(row.risk) *
                            (1.0f - fear * kFearRiskDamping) *
                            braveryRiskMod * riskPreferenceRiskMod *
                            cautionRiskMod));
  // The benefit composition (SIM-036 D4 + SIM-037 D3), order pinned
  // leadership → sociability → relationship → clamp. Leadership shifts
  // the benefit raw of social/coordination types only
  // (kSocialObjectiveTypes is the declaration; a garbage type is not
  // social — fail-closed); SIM-037's sociability (signed, social types
  // only — the disposition beside leadership's capacity) and the
  // relationship affinity pull (every type — \c towardTarget is neutral
  // for non-agent targets and every fail-safe miss, so the pull is 0
  // there and the multiplier × 1.0f exactly) join. Neutral leadership,
  // neutral sociability and a neutral relationship are each × 1.0f
  // exactly, so every non-social type and every neutral-context evaluation
  // is bit-identical to the unmodulated value.
  const float leadership =
      attributeFraction(context.attributes.get(AttributeKind::kLeadership));
  const float leadershipBenefitMod =
      1.0f + (leadership - 0.5f) * 2.0f * kLeadershipSocialBenefitWeight;
  const float sociability =
      tendencyFraction(context.personality.get(
          PersonalityTraitKind::kSociability));
  const float sociabilityBenefitMod =
      1.0f + sociability * kSociabilitySocialWeight;
  const float relationshipBenefitMod =
      1.0f + relationshipAffinityPull(context.towardTarget);
  const float benefit =
      kIsSocialObjective(type)
          ? kUnitClamp(kUnitClamp(row.benefit) * leadershipBenefitMod *
                       sociabilityBenefitMod * relationshipBenefitMod)
          : kUnitClamp(kUnitClamp(row.benefit) * relationshipBenefitMod);
  // The effort composition (SIM-037 D4, direction corrected by SIM-069):
  // the agent's physical condition damps the effort raw of the exerting
  // goal types only (kExertingObjectiveTypes is the declaration; a
  // garbage type is not exerting — fail-closed). Strain is the body's
  // worst limitation (max of the fatigue fraction and the hurt
  // fraction); a healthy condition strains exactly 0, so it is × 1.0f.
  // The damping is the only coherent direction under the
  // positive-contribution arithmetic (SIM-033 Q2): every factor adds
  // positively, so a degraded body deprioritises exertion-heavy goals by
  // weighing their effort raw lower — SIM-037 shipped this site as a
  // raise and inverted the effect. Feasibility lives in SIM-032's gates —
  // this is the preference half only.
  const float strain = conditionStrain(context.condition);
  const float effortMod = 1.0f - strain * kConditionEffortWeight;
  const float effort = kIsExertingObjective(type)
                           ? kUnitClamp(kUnitClamp(row.effort) * effortMod)
                           : kUnitClamp(row.effort);
  // Deduced-size array + size assert (the kGenerationRules precedent,
  // applied locally): a new factor whose raw entry is forgotten here would
  // otherwise value-initialise to 0.0f — silently invisible, the same
  // aggregate-init omission class the header's positive-weight fold
  // closes (SIM-022 §7, review MAJOR-1). The assert makes the omission a
  // build-breaking act at this site.
  const float raws[] = {
      kUnitClamp(priority), // kPriority
      kUnitClamp(urgency),  // kUrgency
      benefit,              // kExpectedBenefit (leadership/sociability/
                            //   relationship-modulated, above)
      risk,                 // kRisk (fear-damped, bravery/risk-preference/
                            //   caution-modulated, above)
      effort,               // kTimeEffort (condition-damped for the
                            //   exerting types, above)
      kUnitClamp(commitment)}; // kCommitment
  static_assert(std::size(raws) == kUtilityFactorCount,
                "scoreFromFactors must supply one raw per UtilityFactor, in "
                "kAllUtilityFactors order — a missing entry would "
                "value-initialise to 0.0f and pass silently (SIM-022 review "
                "MAJOR-1)");

  UtilityScore score{};
  for (std::size_t factor = 0; factor < kUtilityFactorCount; ++factor) {
    // The weight passes through the same normaliser as the raws: runtime
    // terms bypass the compile-time guards by their nature, and a NaN
    // weight would otherwise poison the total (0.0 × inf = NaN) — the
    // fail-closed net must cover both channels (SIM-022 bug-hunt round,
    // REAL BUG 1). The default weights are all in (0, 1] and pass through
    // bit-exactly; an out-of-range finite weight clamps ("matters a lot"
    // survives); a non-finite weight contributes zero. The breakdown
    // reports the effective weight, so the explainability arithmetic
    // (raw × weight == weighted) stays exact.
    const float weight = kUnitClamp(terms.weights[factor]);
    score.factors[factor].raw = raws[factor];
    score.factors[factor].weight = weight;
    score.factors[factor].weighted = raws[factor] * weight;
    score.total += score.factors[factor].weighted;
  }
  return score;
}

} // namespace

UtilityScore scoreObjective(const ObjectiveEntry &entry,
                            const EvaluationTerms &terms,
                            const EvaluationContext &context) noexcept {
  // The commitment factor is standing, not duration: the slot is the
  // input (proposal §3.2). Anything but the primary slot reads the
  // secondary value — the enum has two values and no sentinel, and a
  // garbage slot fails toward the smaller bias (fail-closed posture).
  const float commitment =
      entry.slot == ObjectiveSlot::kPrimary ? terms.commitmentPrimary
                                            : terms.commitmentSecondary;
  return scoreFromFactors(entry.instance.definition.type, entry.priority,
                          entry.instance.definition.urgencyDefault, commitment,
                          terms, context);
}

UtilityScore scoreObjective(const ObjectiveCandidate &candidate,
                            const EvaluationTerms &terms,
                            const EvaluationContext &context) noexcept {
  // The generated half: the rule-table priority, the definition's seed,
  // and the unheld commitment value — no slot to read (SIM-021 D6: the
  // origin is carried by the type, and so it is here).
  return scoreFromFactors(candidate.definition.type, candidate.priority,
                          candidate.definition.urgencyDefault,
                          terms.commitmentUnheld, terms, context);
}

ObjectiveScoreSet scoreObjectiveSet(const ObjectiveCandidateSet &set,
                                    const EvaluationTerms &terms,
                                    const EvaluationContext &context) {
  // The mirror: index-aligned with the input, set order preserved
  // verbatim, no sorting and no comparison across entries (proposal
  // D3 — ordering for selection is SIM-023's call). SIM-033: the
  // caller-supplied context (the traced chain resolves the agent's fear
  // into it) passes through to every candidate's scoring.
  ObjectiveScoreSet scored;
  scored.held.reserve(set.held.size());
  scored.generated.reserve(set.generated.size());
  for (const ObjectiveEntry &entry : set.held) {
    scored.held.push_back(scoreObjective(entry, terms, context));
  }
  for (const ObjectiveCandidate &candidate : set.generated) {
    scored.generated.push_back(scoreObjective(candidate, terms, context));
  }
  return scored;
}

} // namespace barricade