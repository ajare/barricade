// SIM-037: psychological decision modifiers — the test battery. See
// docs/proposals/sim-037-psychological-decision-modifiers.md (§7) and
// docs/systems/objectives.md.
//
// The suite's jobs, in the proposal's order:
//   T1      the pure helpers and the neutral-preservation / composition-
//           order pins;
//   T2      the constant ranges over the whole authored space;
//   T3/T4   the two chain-level AC demonstrations: frightened reluctance
//           (AC1) and brave-without-reckless (AC2);
//   T5–T7   per-family distinguishability: personality traits, the
//           relationship arithmetic, sociability × leadership;
//   T8/T8b/T9 condition: the effort damping (SIM-069-corrected direction),
//           the chain-level deprioritisation and the evaluative pin, and
//           the feasibility regression;
//   T10–T13 the chain tier: resolution, the diagnostics record,
//           determinism, explainability.
//
// The neutral-preservation discipline runs through every case: a neutral
// personality, a neutral relationship and a healthy condition are each
// × 1.0f / pull-0 / strain-0 exactly, so the pre-SIM-037 scores are the
// neutral case rather than a special case, and new behaviour is observable
// only where the test authors explicit state.

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include "barricade/world/action.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/objective_generation.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/objective_scoring.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {

using namespace barricade;
using test::SimHarness;

constexpr std::uint64_t kPsychModSeed = 0x037C0DE7ULL;

// ---------------------------------------------------------------------------
// Helpers (the test_attribute_modifiers.cpp shapes)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy).
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

/// Register a room in a world's blueprint.
RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name = "A") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  RoomId id;
  REQUIRE(world.blueprint().addRoom(std::move(*def), id) == Status::kOk);
  return id;
}

/// Bit-exact float equality (the house memcmp shape).
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// The UtilityFactor index of \c factor.
constexpr std::size_t factorIndex(UtilityFactor factor) {
  return static_cast<std::size_t>(factor);
}

/// A trait array with the four core traits at the given values (defaults:
/// neutral — no leaning). Enum-driven, never positional.
std::array<PersonalityTendency, kPersonalityTraitCount> traitsWith(
    PersonalityTendency riskPreference = kNeutralPersonalityTendency,
    PersonalityTendency sociability = kNeutralPersonalityTendency,
    PersonalityTendency caution = kNeutralPersonalityTendency,
    PersonalityTendency stability = kNeutralPersonalityTendency) {
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  traits[static_cast<std::size_t>(PersonalityTraitKind::kRiskPreference)] =
      riskPreference;
  traits[static_cast<std::size_t>(PersonalityTraitKind::kSociability)] =
      sociability;
  traits[static_cast<std::size_t>(PersonalityTraitKind::kCaution)] = caution;
  traits[static_cast<std::size_t>(
      PersonalityTraitKind::kEmotionalStability)] = stability;
  return traits;
}

/// Add a character definition with the given attribute set and personality.
AgentDefinitionId addDefinition(WorldState &world, const std::string &name,
                                std::array<AttributeValue, kAttributeCount>
                                    attributes,
                                std::array<PersonalityTendency,
                                           kPersonalityTraitCount>
                                    tendencies) {
  AgentDefinitionId id;
  auto set = AttributeSet::tryCreate(attributes);
  REQUIRE(set.has_value());
  auto personality = PersonalityDefinition::tryCreate(tendencies);
  REQUIRE(personality.has_value());
  REQUIRE(world.catalog().add(
              CharacterDefinition{name, CharacterProperties{*set, *personality}},
              id) == Status::kOk);
  return id;
}

/// A definition with every attribute at the neutral 50 except bravery,
/// which takes \c braveryValue, and the given personality.
AgentDefinitionId addDefinitionWithBravery(
    WorldState &world, const std::string &name, AttributeValue braveryValue,
    std::array<PersonalityTendency, kPersonalityTraitCount> tendencies =
        traitsWith()) {
  std::array<AttributeValue, kAttributeCount> attributes{};
  attributes.fill(kNeutralAttributeValue);
  attributes[static_cast<std::size_t>(AttributeKind::kBravery)] = braveryValue;
  return addDefinition(world, name, attributes, tendencies);
}

/// Spawn a character; REQUIREs kOk; returns its id.
CharacterId spawnWith(WorldState &world, AgentDefinitionId def, RoomId room,
                      Vec2 position) {
  CharacterId id;
  REQUIRE(spawnCharacter(world, def, room, position, id) == Status::kOk);
  return id;
}

/// Insert a held objective; REQUIREs kInserted; returns the id.
ObjectiveId insertObjectiveFor(WorldState &world, CharacterId agent,
                               ObjectiveType type,
                               const ObjectiveTarget &target,
                               float priority) {
  ObjectiveId id;
  REQUIRE(world.objectives().insertObjective(
              world, agent, ObjectiveDefinition{type}, target,
              ObjectiveSource::kPlayer, priority, id) ==
          ObjectiveInsertResult::kInserted);
  REQUIRE(id.valid());
  return id;
}

/// A value-constructed generated candidate (the test_attribute_modifiers
/// shape) — the unit-level scoring carrier.
ObjectiveCandidate candidateOf(ObjectiveType type) {
  ObjectiveCandidate candidate;
  candidate.definition.type = type;
  candidate.priority = 0.5f;
  candidate.rule = GenerationRuleId::kRemainWithGroup;
  if (type == ObjectiveType::kFollow) {
    candidate.target = EntityTarget{EntityId(1)};
  } else if (type == ObjectiveType::kInvestigate) {
    candidate.target = PointTarget{Vec2{1.0f, 2.0f}};
  } else if (type == ObjectiveType::kMoveToLocation) {
    candidate.target = RoomTarget{};
  } else {
    candidate.target = StayTarget{};
  }
  return candidate;
}

/// The no-incumbent comparison setup: a throwaway primary (suspended after
/// insertion — collection excludes suspended entries), then the two compared
/// holdings as secondaries. With no eligible incumbent the best challenger
/// wins unconditionally (SIM-023), so the decision is a pure function of
/// the two candidates' totals — the psychological shift under test is the
/// only thing that can move it.
struct ComparisonSetup {
  ObjectiveId throwaway;
  ObjectiveId dangerous; ///< kInvestigate — the risk-attractive goal.
  ObjectiveId safe;      ///< kStay — the safe goal.
};

ComparisonSetup setupNoIncumbent(WorldState &world, CharacterId agent,
                                 float dangerousPriority,
                                 float safePriority) {
  ComparisonSetup setup;
  setup.throwaway = insertObjectiveFor(world, agent, ObjectiveType::kStay,
                                       StayTarget{}, 0.5f);
  setup.dangerous =
      insertObjectiveFor(world, agent, ObjectiveType::kInvestigate,
                         PointTarget{Vec2{1.0f, 2.0f}}, dangerousPriority);
  setup.safe = insertObjectiveFor(world, agent, ObjectiveType::kStay,
                                  StayTarget{}, safePriority);
  REQUIRE(world.objectives().suspendObjective(world, setup.throwaway) ==
          ObjectiveHoldResult::kApplied);
  return setup;
}

/// The record's evaluated-entry index for a held id (kNotFound on a miss).
constexpr std::size_t kNotFound = static_cast<std::size_t>(-1);

std::size_t indexOfHeld(const SelectionDiagnostics &record,
                        ObjectiveId id) {
  for (std::size_t i = 0; i < record.collection.evaluated.size(); ++i) {
    if (record.collection.evaluated[i].heldId == id) {
      return i;
    }
  }
  return kNotFound;
}

/// All factors of a score bit-identical to \c other's (the suite's
/// comparison workhorse).
bool scoresBitEqual(const UtilityScore &a, const UtilityScore &b) {
  if (!bitsEqual(a.total, b.total)) {
    return false;
  }
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    if (!bitsEqual(a.factors[f].raw, b.factors[f].raw) ||
        !bitsEqual(a.factors[f].weight, b.factors[f].weight) ||
        !bitsEqual(a.factors[f].weighted, b.factors[f].weighted)) {
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// T1 — The pure helpers; neutral preservation; the pinned compositions
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: the pure helpers compute their pinned "
          "rules — fractions, the affinity pull, the strain, the type tables",
          "[psychological-modifiers]") {
  // The relationship dimension fraction: the scale's single conversion.
  REQUIRE(relationshipDimensionFraction(0) == 0.0f);
  REQUIRE(relationshipDimensionFraction(50) == 0.5f);
  REQUIRE(relationshipDimensionFraction(100) == 1.0f);

  // The affinity pull: neutral is exactly 0; each dimension alone carries
  // its own weight; the four attachment axes add, hostility subtracts.
  const Relationship neutral = Relationship::neutral();
  REQUIRE(relationshipAffinityPull(neutral) == 0.0f);
  const auto oneOf = [](RelationshipDimension dim) {
    return Relationship::tryCreate(
        dim == RelationshipDimension::kFriendship ? 100 : 0,
        dim == RelationshipDimension::kTrust ? 100 : 0,
        dim == RelationshipDimension::kLoyalty ? 100 : 0,
        dim == RelationshipDimension::kHostility ? 100 : 0,
        dim == RelationshipDimension::kDependency ? 100 : 0);
  };
  for (RelationshipDimension dim : {
           RelationshipDimension::kFriendship,
           RelationshipDimension::kTrust,
           RelationshipDimension::kLoyalty,
           RelationshipDimension::kDependency}) {
    const std::optional<Relationship> rel = oneOf(dim);
    REQUIRE(rel.has_value());
    float expectedWeight = 0.0f;
    switch (dim) {
    case RelationshipDimension::kFriendship:
      expectedWeight = kRelationshipFriendshipWeight;
      break;
    case RelationshipDimension::kTrust:
      expectedWeight = kRelationshipTrustWeight;
      break;
    case RelationshipDimension::kLoyalty:
      expectedWeight = kRelationshipLoyaltyWeight;
      break;
    case RelationshipDimension::kDependency:
      expectedWeight = kRelationshipDependencyWeight;
      break;
    default:
      break;
    }
    REQUIRE(relationshipAffinityPull(*rel) == expectedWeight);
  }
  const std::optional<Relationship> hostile =
      oneOf(RelationshipDimension::kHostility);
  REQUIRE(hostile.has_value());
  REQUIRE(relationshipAffinityPull(*hostile) == -kRelationshipHostilityWeight);

  // The strain: the max of the two fractions; healthy is exactly 0.
  REQUIRE(bitsEqual(conditionStrain(PhysicalCondition::healthy()), 0.0f));
  const auto conditionOf = [](ConditionValue health,
                              ConditionValue fatigue) {
    const std::optional<PhysicalCondition> condition =
        PhysicalCondition::tryCreate(health, fatigue);
    REQUIRE(condition.has_value());
    return *condition;
  };
  REQUIRE(bitsEqual(conditionStrain(conditionOf(100, 90)), 0.9f));
  REQUIRE(bitsEqual(conditionStrain(conditionOf(10, 0)), 0.9f));
  // The max, not the sum: the dominant limitation decides.
  REQUIRE(bitsEqual(conditionStrain(conditionOf(75, 50)), 0.5f));
  REQUIRE(bitsEqual(conditionStrain(conditionOf(0, 100)), 1.0f));

  // The type tables: exerting vs social, and the fail-closed garbage.
  REQUIRE(kIsExertingObjective(ObjectiveType::kMoveToLocation));
  REQUIRE(kIsExertingObjective(ObjectiveType::kFollow));
  REQUIRE(kIsExertingObjective(ObjectiveType::kInvestigate));
  REQUIRE_FALSE(kIsExertingObjective(ObjectiveType::kStay));
  REQUIRE_FALSE(kIsExertingObjective(ObjectiveType::kAvoidArea));
  REQUIRE_FALSE(
      kIsExertingObjective(static_cast<ObjectiveType>(kObjectiveTypeCount)));
  REQUIRE(kIsSocialObjective(ObjectiveType::kFollow));
  REQUIRE_FALSE(kIsSocialObjective(ObjectiveType::kInvestigate));

  // Neutral preservation, scorer level: a context carrying neutral
  // personality / relationship / condition is bit-identical to the
  // default-constructed context — every neutral multiplier is × 1.0f
  // exactly (tendency 0, pull 0, strain 0).
  const ObjectiveCandidate investigate = candidateOf(ObjectiveType::kInvestigate);
  const ObjectiveCandidate follow = candidateOf(ObjectiveType::kFollow);
  const ObjectiveCandidate stay = candidateOf(ObjectiveType::kStay);
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);
  const std::size_t effortF = factorIndex(UtilityFactor::kTimeEffort);

  EvaluationContext authoredNeutral;
  authoredNeutral.personality = PersonalityDefinition::neutral();
  authoredNeutral.condition = PhysicalCondition::healthy();
  authoredNeutral.towardTarget = Relationship::neutral();
  const UtilityScore unmentioned =
      scoreObjective(investigate, kDefaultEvaluationTerms, EvaluationContext{});
  const UtilityScore authored =
      scoreObjective(investigate, kDefaultEvaluationTerms, authoredNeutral);
  REQUIRE(scoresBitEqual(unmentioned, authored));

  // The shipped neutral arithmetic, restated: the unmodulated priors.
  REQUIRE(bitsEqual(unmentioned.factors[riskF].raw, 0.6f));
  REQUIRE(bitsEqual(
      scoreObjective(follow, kDefaultEvaluationTerms, EvaluationContext{})
          .factors[benefitF]
          .raw,
      0.7f));
  // Exerting types carry their prior at a healthy condition; non-exerting
  // types are never strained.
  REQUIRE(bitsEqual(unmentioned.factors[effortF].raw, 0.7f));
  REQUIRE(bitsEqual(scoreObjective(stay, kDefaultEvaluationTerms,
                                   EvaluationContext{})
                        .factors[effortF]
                        .raw,
                    0.1f));

  // The risk composition order, pinned: fear → bravery → risk preference →
  // caution → clamp, left-to-right, one clamp at the end. The values are
  // chosen so the intermediates are NOT exact binary floats (fear 0.4) —
  // a reassociated or re-clamped composition would differ in the last
  // bits, and the mirror below pins the exact order.
  EvaluationContext composed;
  composed.fearFraction = 0.4f;
  composed.attributes =
      *AttributeSet::tryCreate([] {
        std::array<AttributeValue, kAttributeCount> attributes{};
        attributes.fill(kNeutralAttributeValue);
        attributes[static_cast<std::size_t>(AttributeKind::kBravery)] = 100;
        return attributes;
      }());
  composed.personality = *PersonalityDefinition::tryCreate(
      traitsWith(100, 0, -100, 0));
  const float fearMod = 1.0f - 0.4f * kFearRiskDamping;
  const float braveryMod = 1.0f + (attributeFraction(100) - 0.5f) * 2.0f *
                                  kBraveryRiskWeight;
  const float riskPrefMod = 1.0f + tendencyFraction(100) *
                                       kRiskPreferenceRiskWeight;
  const float cautionMod =
      1.0f - tendencyFraction(-100) * kCautionRiskWeight;
  const float mirroredRisk = 0.6f * fearMod * braveryMod * riskPrefMod *
                             cautionMod;
  REQUIRE(bitsEqual(scoreObjective(investigate, kDefaultEvaluationTerms,
                                   composed)
                        .factors[riskF]
                        .raw,
                    mirroredRisk));
  // The fear-only damping stays the shipped identity at fear 0 (the
  // SIM-033 pin, restated under the completed composition).
  EvaluationContext fearOnly;
  fearOnly.personality = *PersonalityDefinition::tryCreate(traitsWith());
  REQUIRE(bitsEqual(
      scoreObjective(investigate, kDefaultEvaluationTerms, fearOnly)
          .factors[riskF]
          .raw,
      0.6f));
}

// ---------------------------------------------------------------------------
// T2 — The constant ranges over the whole authored space
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: every multiplier stays positive and "
          "every raw stays in [0, 1] across the whole authored space — no "
          "extreme combination can invert a factor",
          "[psychological-modifiers]") {
  const ObjectiveCandidate investigate = candidateOf(ObjectiveType::kInvestigate);
  const ObjectiveCandidate follow = candidateOf(ObjectiveType::kFollow);
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);
  const std::size_t effortF = factorIndex(UtilityFactor::kTimeEffort);

  // The risk side: fear × bravery × risk preference × caution extremes.
  for (int fear : {0, 100}) {
    for (int bravery : {0, 100}) {
      for (int riskPref : {-100, 0, 100}) {
        for (int caution : {-100, 0, 100}) {
          EvaluationContext context;
          context.fearFraction = static_cast<float>(fear) / 100.0f;
          std::array<AttributeValue, kAttributeCount> attributes{};
          attributes.fill(kNeutralAttributeValue);
          attributes[static_cast<std::size_t>(AttributeKind::kBravery)] =
              static_cast<AttributeValue>(bravery);
          context.attributes = *AttributeSet::tryCreate(attributes);
          context.personality =
              *PersonalityDefinition::tryCreate(traitsWith(riskPref, 0,
                                                           caution, 0));
          // The multipliers themselves: positive by construction.
          const float fearMod =
              1.0f - context.fearFraction * kFearRiskDamping;
          const float braveryMod =
              1.0f + (attributeFraction(bravery) - 0.5f) * 2.0f *
                         kBraveryRiskWeight;
          const float riskPrefMod =
              1.0f + tendencyFraction(riskPref) * kRiskPreferenceRiskWeight;
          const float cautionMod =
              1.0f - tendencyFraction(caution) * kCautionRiskWeight;
          REQUIRE(fearMod > 0.0f);
          REQUIRE(braveryMod > 0.0f);
          REQUIRE(riskPrefMod > 0.0f);
          REQUIRE(cautionMod > 0.0f);
          const UtilityScore score = scoreObjective(
              investigate, kDefaultEvaluationTerms, context);
          REQUIRE(std::isfinite(score.factors[riskF].raw));
          REQUIRE(score.factors[riskF].raw >= 0.0f);
          REQUIRE(score.factors[riskF].raw <= 1.0f);
          REQUIRE(std::isfinite(score.total));
          REQUIRE(score.total >= 0.0f);
          REQUIRE(score.total <= 1.0f);
        }
      }
    }
  }

  // The relationship side: all 2^5 corners keep the modulation positive.
  for (int friendship : {0, 100}) {
    for (int trust : {0, 100}) {
      for (int loyalty : {0, 100}) {
        for (int hostility : {0, 100}) {
          for (int dependency : {0, 100}) {
            const std::optional<Relationship> rel = Relationship::tryCreate(
                friendship, trust, loyalty, hostility, dependency);
            REQUIRE(rel.has_value());
            const float pull = relationshipAffinityPull(*rel);
            REQUIRE(std::isfinite(pull));
            REQUIRE(1.0f + pull > 0.0f);
            EvaluationContext context;
            context.towardTarget = *rel;
            const UtilityScore score = scoreObjective(
                follow, kDefaultEvaluationTerms, context);
            REQUIRE(std::isfinite(score.factors[benefitF].raw));
            REQUIRE(score.factors[benefitF].raw >= 0.0f);
            REQUIRE(score.factors[benefitF].raw <= 1.0f);
          }
        }
      }
    }
  }

  // The condition side: the strain stays in [0, 1] and the effort raw in
  // [0, 1] at every corner. The damping multiplier (SIM-069 direction):
  // 1 − strain × weight, positive across the whole authored range.
  for (int health : {0, 100}) {
    for (int fatigue : {0, 100}) {
      const std::optional<PhysicalCondition> condition =
          PhysicalCondition::tryCreate(health, fatigue);
      REQUIRE(condition.has_value());
      const float strain = conditionStrain(*condition);
      REQUIRE(strain >= 0.0f);
      REQUIRE(strain <= 1.0f);
      const float effortMod = 1.0f - strain * kConditionEffortWeight;
      REQUIRE(effortMod > 0.0f);
      REQUIRE(effortMod <= 1.0f);
      EvaluationContext context;
      context.condition = *condition;
      const UtilityScore score = scoreObjective(
          investigate, kDefaultEvaluationTerms, context);
      REQUIRE(score.factors[effortF].raw >= 0.0f);
      REQUIRE(score.factors[effortF].raw <= 1.0f);
    }
  }
}

// ---------------------------------------------------------------------------
// T3 — AC1: frightened reluctance, at the chain level
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: a frightened agent turns away from the "
          "dangerous goal — the chain's recorded risk raw damps and the "
          "decision flips to the safe goal (AC1)",
          "[psychological-modifiers]") {
  SimHarness harness(kPsychModSeed);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));
  const AgentDefinitionId everyman =
      addDefinitionWithBravery(world, "Everyman", kNeutralAttributeValue);
  const CharacterId calmAgent = spawnWith(world, everyman, room, {2.0f, 5.0f});
  const CharacterId afraidAgent =
      spawnWith(world, everyman, room, {8.0f, 5.0f});
  world.events().resolve(world);

  // The same holdings and priorities for both agents (Δp = −0.55: the calm
  // agent ranks the risky goal above the safe one; fear's relative shift —
  // the risky candidate's risk contribution damps four times harder in
  // absolute terms — inverts the ranking).
  const ComparisonSetup calm =
      setupNoIncumbent(world, calmAgent, 0.4f, 0.95f);
  const ComparisonSetup afraid =
      setupNoIncumbent(world, afraidAgent, 0.4f, 0.95f);

  // Full fear on the second agent — the raw write path (no damping: the
  // accumulation channel would damp it by the agent's bravery).
  REQUIRE(applyPsychologyDelta(world, afraidAgent,
                               PsychologyDimension::kFear, 100) ==
          Status::kOk);

  // The calm agent: the risky goal wins, and its risk raw is the shipped
  // unmodulated prior.
  const SelectionDiagnostics calmPipeline =
      runDecisionSelectionTraced(world, calmAgent);
  REQUIRE(calmPipeline.decision.winner == calm.dangerous);
  REQUIRE(calmPipeline.decision.reason == SelectionReason::kPromoteHeld);
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  const std::size_t calmDangerous = indexOfHeld(calmPipeline, calm.dangerous);
  const std::size_t calmSafe = indexOfHeld(calmPipeline, calm.safe);
  REQUIRE(calmDangerous != kNotFound);
  REQUIRE(calmSafe != kNotFound);
  REQUIRE(bitsEqual(
      calmPipeline.scores[calmDangerous].factors[riskF].raw, 0.6f));
  REQUIRE(calmPipeline.scores[calmDangerous].total >
          calmPipeline.scores[calmSafe].total);

  // The frightened agent: the safe goal wins — and the recorded risk raws
  // carry the damping (the risky goal to a quarter of its prior; the safe
  // goal's contribution drops far less in absolute terms).
  const SelectionDiagnostics afraidPipeline =
      runDecisionSelectionTraced(world, afraidAgent);
  REQUIRE(afraidPipeline.decision.winner == afraid.safe);
  REQUIRE(afraidPipeline.decision.reason == SelectionReason::kPromoteHeld);
  const std::size_t afraidDangerous =
      indexOfHeld(afraidPipeline, afraid.dangerous);
  const std::size_t afraidSafe = indexOfHeld(afraidPipeline, afraid.safe);
  REQUIRE(afraidDangerous != kNotFound);
  REQUIRE(afraidSafe != kNotFound);
  REQUIRE(bitsEqual(
      afraidPipeline.scores[afraidDangerous].factors[riskF].raw, 0.15f));
  REQUIRE(bitsEqual(
      afraidPipeline.scores[afraidSafe].factors[riskF].raw, 0.025f));
  REQUIRE(afraidPipeline.scores[afraidSafe].total >
          afraidPipeline.scores[afraidDangerous].total);

  // The relative shift, stated as the gap: the frightened agent's
  // dangerous-minus-safe gap is below the calm agent's (it goes negative —
  // the ranking inverts).
  const float calmGap =
      calmPipeline.scores[calmDangerous].total -
      calmPipeline.scores[calmSafe].total;
  const float afraidGap =
      afraidPipeline.scores[afraidDangerous].total -
      afraidPipeline.scores[afraidSafe].total;
  REQUIRE(afraidGap < calmGap);
}

// ---------------------------------------------------------------------------
// T4 — AC2: bravery tolerates the risk, caution restrains it
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: equal fear and bravery, opposite caution "
          "— the reckless agent takes the risky goal, the cautious one does "
          "not (AC2: without becoming reckless)",
          "[psychological-modifiers]") {
  SimHarness harness(kPsychModSeed + 1);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));
  // The four-quadrant probe (personality.md's table): both agents are
  // bravery-100 and fully frightened; they differ ONLY in caution.
  const AgentDefinitionId recklessDef =
      addDefinitionWithBravery(world, "Hothead", 100, traitsWith(0, 0, -100, 0));
  const AgentDefinitionId cautiousDef =
      addDefinitionWithBravery(world, "Disciplined", 100, traitsWith(0, 0, 100, 0));
  const CharacterId reckless = spawnWith(world, recklessDef, room, {2.0f, 5.0f});
  const CharacterId cautious = spawnWith(world, cautiousDef, room, {8.0f, 5.0f});
  world.events().resolve(world);

  // Δp = −0.475: at full fear and bravery 100, the reckless agent's risk
  // pull still clears the safe goal, the cautious one's does not.
  const ComparisonSetup rSetup =
      setupNoIncumbent(world, reckless, 0.475f, 0.95f);
  const ComparisonSetup cSetup =
      setupNoIncumbent(world, cautious, 0.475f, 0.95f);
  REQUIRE(applyPsychologyDelta(world, reckless, PsychologyDimension::kFear,
                               100) == Status::kOk);
  REQUIRE(applyPsychologyDelta(world, cautious, PsychologyDimension::kFear,
                               100) == Status::kOk);

  const SelectionDiagnostics rPipeline =
      runDecisionSelectionTraced(world, reckless);
  const SelectionDiagnostics cPipeline =
      runDecisionSelectionTraced(world, cautious);
  REQUIRE(rPipeline.decision.winner == rSetup.dangerous);
  REQUIRE(cPipeline.decision.winner == cSetup.safe);

  // The risk raws carry the composition — mirrored, exact: fear 1.0 damps
  // × 0.25, bravery 100 scales × 1.25, caution ∓100 scales × 1.25 / × 0.75
  // (all exact binary factors over the inexact prior).
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  const float fearMod = 1.0f - 1.0f * kFearRiskDamping;
  const float braveryMod =
      1.0f + (attributeFraction(100) - 0.5f) * 2.0f * kBraveryRiskWeight;
  const float recklessMod = 1.0f - tendencyFraction(-100) * kCautionRiskWeight;
  const float cautiousMod = 1.0f - tendencyFraction(100) * kCautionRiskWeight;
  const std::size_t rDangerous = indexOfHeld(rPipeline, rSetup.dangerous);
  const std::size_t cDangerous = indexOfHeld(cPipeline, cSetup.dangerous);
  REQUIRE(rDangerous != kNotFound);
  REQUIRE(cDangerous != kNotFound);
  REQUIRE(bitsEqual(rPipeline.scores[rDangerous].factors[riskF].raw,
                    0.6f * fearMod * braveryMod * 1.0f * recklessMod));
  REQUIRE(bitsEqual(cPipeline.scores[cDangerous].factors[riskF].raw,
                    0.6f * fearMod * braveryMod * 1.0f * cautiousMod));
  // The restraint is real: the cautious agent's risk pull is strictly
  // lower — the mechanism the "without becoming reckless" AC names.
  REQUIRE(cPipeline.scores[cDangerous].factors[riskF].raw <
          rPipeline.scores[rDangerous].factors[riskF].raw);

  // Caution moves the risk coordinate ONLY — every other factor of the
  // dangerous candidate is bit-identical between the two agents (the
  // axes' independence at the decision level).
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    if (f == riskF) {
      continue;
    }
    REQUIRE(bitsEqual(rPipeline.scores[rDangerous].factors[f].raw,
                      cPipeline.scores[cDangerous].factors[f].raw));
  }
}

// ---------------------------------------------------------------------------
// T5 — AC3a: personality traits move their own factor coordinates
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: each personality trait moves exactly "
          "its billed coordinate — risk preference and caution move risk, "
          "sociability moves the social benefit, stability is scorer-inert "
          "(AC3)",
          "[psychological-modifiers]") {
  const ObjectiveCandidate investigate =
      candidateOf(ObjectiveType::kInvestigate);
  const ObjectiveCandidate follow = candidateOf(ObjectiveType::kFollow);
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);

  const UtilityScore neutral =
      scoreObjective(investigate, kDefaultEvaluationTerms, EvaluationContext{});

  // Risk preference +100: the risk raw rises (the mirror of the shipped
  // composition with the trait alone authored); every other factor is
  // bit-identical.
  EvaluationContext riskSeeking;
  riskSeeking.personality = *PersonalityDefinition::tryCreate(traitsWith(100));
  const UtilityScore seeker =
      scoreObjective(investigate, kDefaultEvaluationTerms, riskSeeking);
  REQUIRE(bitsEqual(seeker.factors[riskF].raw,
                    0.6f * (1.0f + tendencyFraction(100) *
                                 kRiskPreferenceRiskWeight)));
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    if (f != riskF) {
      REQUIRE(bitsEqual(seeker.factors[f].raw, neutral.factors[f].raw));
    }
  }

  // Caution −100 (recklessness): the same risk site, opposite direction —
  // the risk raw rises too (negative caution strengthens the pull).
  EvaluationContext reckless;
  reckless.personality = *PersonalityDefinition::tryCreate(traitsWith(0, 0, -100));
  const UtilityScore hothead =
      scoreObjective(investigate, kDefaultEvaluationTerms, reckless);
  REQUIRE(bitsEqual(hothead.factors[riskF].raw,
                    0.6f * (1.0f - tendencyFraction(-100) *
                                 kCautionRiskWeight)));

  // Caution +100: the risk raw falls — the restraint.
  EvaluationContext cautious;
  cautious.personality = *PersonalityDefinition::tryCreate(traitsWith(0, 0, 100));
  const UtilityScore careful =
      scoreObjective(investigate, kDefaultEvaluationTerms, cautious);
  REQUIRE(careful.factors[riskF].raw < neutral.factors[riskF].raw);

  // Sociability +100: the SOCIAL types' benefit raw rises; the
  // non-social candidate's benefit is bit-identical, and no risk moves.
  EvaluationContext social;
  social.personality = *PersonalityDefinition::tryCreate(traitsWith(0, 100));
  const UtilityScore socialFollow =
      scoreObjective(follow, kDefaultEvaluationTerms, social);
  const UtilityScore neutralFollow =
      scoreObjective(follow, kDefaultEvaluationTerms, EvaluationContext{});
  REQUIRE(bitsEqual(socialFollow.factors[benefitF].raw,
                    0.7f * (1.0f + tendencyFraction(100) *
                                 kSociabilitySocialWeight)));
  REQUIRE(socialFollow.factors[benefitF].raw >
          neutralFollow.factors[benefitF].raw);
  const UtilityScore socialInvestigate =
      scoreObjective(investigate, kDefaultEvaluationTerms, social);
  REQUIRE(bitsEqual(socialInvestigate.factors[benefitF].raw,
                    neutral.factors[benefitF].raw));
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    if (f != benefitF) {
      REQUIRE(bitsEqual(socialFollow.factors[f].raw,
                        neutralFollow.factors[f].raw));
    }
  }

  // Emotional stability ±100: scorer-inert by design (SIM-033's fear
  // dynamics own the trait) — every factor bit-identical at both poles.
  for (int stability : {-100, 100}) {
    EvaluationContext composed;
    composed.personality = *PersonalityDefinition::tryCreate(
        traitsWith(0, 0, 0, stability));
    const UtilityScore score =
        scoreObjective(investigate, kDefaultEvaluationTerms, composed);
    REQUIRE(scoresBitEqual(score, neutral));
  }
}

// ---------------------------------------------------------------------------
// T6 — AC3b: the relationship arithmetic, per dimension
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: the relationship's five dimensions "
          "influence the benefit in distinguishable directions — hostility "
          "lowers, the four attachment axes raise — and a maximal "
          "relationship guarantees no compliance",
          "[psychological-modifiers]") {
  const ObjectiveCandidate follow = candidateOf(ObjectiveType::kFollow);
  const ObjectiveCandidate investigate =
      candidateOf(ObjectiveType::kInvestigate);
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);

  const UtilityScore neutralFollow =
      scoreObjective(follow, kDefaultEvaluationTerms, EvaluationContext{});

  // Each dimension alone: the benefit raw carries exactly the pulled
  // modulation (leadership and sociability neutral — × 1.0f exactly), the
  // risk raw is bit-identical (the relationship never touches risk).
  const std::pair<RelationshipDimension, float> dimensions[] = {
      {RelationshipDimension::kFriendship, kRelationshipFriendshipWeight},
      {RelationshipDimension::kTrust, kRelationshipTrustWeight},
      {RelationshipDimension::kLoyalty, kRelationshipLoyaltyWeight},
      {RelationshipDimension::kDependency, kRelationshipDependencyWeight},
      {RelationshipDimension::kHostility, -kRelationshipHostilityWeight}};
  for (const auto &[dimension, weight] : dimensions) {
    // tryCreate takes the five dimensions in declaration order; build the
    // value explicitly through the enum instead.
    RelationshipValue authored[5] = {0, 0, 0, 0, 0};
    authored[static_cast<std::size_t>(dimension)] = 100;
    const std::optional<Relationship> rel = Relationship::tryCreate(
        authored[0], authored[1], authored[2], authored[3], authored[4]);
    REQUIRE(rel.has_value());
    EvaluationContext context;
    context.towardTarget = *rel;
    const UtilityScore pulled =
        scoreObjective(follow, kDefaultEvaluationTerms, context);
    REQUIRE(bitsEqual(pulled.factors[benefitF].raw,
                      0.7f * (1.0f + weight)));
    REQUIRE(bitsEqual(pulled.factors[riskF].raw,
                      neutralFollow.factors[riskF].raw));
    if (weight > 0.0f) {
      REQUIRE(pulled.factors[benefitF].raw >
              neutralFollow.factors[benefitF].raw);
    } else {
      REQUIRE(pulled.factors[benefitF].raw <
              neutralFollow.factors[benefitF].raw);
    }
    // The pull applies to every type — the non-social candidate's benefit
    // moves too (the relationship is with the target, not the type).
    const UtilityScore pulledInvestigate =
        scoreObjective(investigate, kDefaultEvaluationTerms, context);
    const UtilityScore neutralInvestigate =
        scoreObjective(investigate, kDefaultEvaluationTerms,
                       EvaluationContext{});
    REQUIRE(bitsEqual(pulledInvestigate.factors[benefitF].raw,
                      0.6f * (1.0f + weight)));
    REQUIRE(pulledInvestigate.factors[benefitF].raw !=
            neutralInvestigate.factors[benefitF].raw);
  }

  // A neutral relationship is exactly the un-mentioned context (the
  // inertness moved here — non-agent targets and every fail-safe miss).
  EvaluationContext neutralRel;
  neutralRel.towardTarget = Relationship::neutral();
  REQUIRE(scoresBitEqual(
      scoreObjective(follow, kDefaultEvaluationTerms, neutralRel),
      neutralFollow));

  // No guaranteed compliance: a maximally attached follow candidate (all
  // four attachment axes at 100) still loses to a decisively better
  // alternative — the influence shifts scores, never dictates a choice.
  const std::optional<Relationship> maximal = Relationship::tryCreate(
      100, 100, 100, 0, 100);
  REQUIRE(maximal.has_value());
  EvaluationContext attached;
  attached.towardTarget = *maximal;
  ObjectiveCandidate lovedFollow = follow;
  lovedFollow.priority = 0.2f;
  ObjectiveCandidate plainStay = candidateOf(ObjectiveType::kStay);
  plainStay.priority = 1.0f;
  const UtilityScore loved =
      scoreObjective(lovedFollow, kDefaultEvaluationTerms, attached);
  const UtilityScore plain =
      scoreObjective(plainStay, kDefaultEvaluationTerms, EvaluationContext{});
  REQUIRE(loved.total < plain.total);
}

// ---------------------------------------------------------------------------
// T7 — Sociability × leadership: two axes, two sites, no conflation
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: leadership (capacity) and sociability "
          "(disposition) compose on the social benefit without conflating — "
          "neither touches the risk or the non-social benefit",
          "[psychological-modifiers]") {
  const ObjectiveCandidate follow = candidateOf(ObjectiveType::kFollow);
  const ObjectiveCandidate investigate =
      candidateOf(ObjectiveType::kInvestigate);
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);

  const auto leaderContext = [] {
    EvaluationContext context;
    std::array<AttributeValue, kAttributeCount> attributes{};
    attributes.fill(kNeutralAttributeValue);
    attributes[static_cast<std::size_t>(AttributeKind::kLeadership)] = 100;
    context.attributes = *AttributeSet::tryCreate(attributes);
    return context;
  };
  const auto sociableContext = [] {
    EvaluationContext context;
    context.personality = *PersonalityDefinition::tryCreate(traitsWith(0, 100));
    return context;
  };
  const auto bothContext = [&] {
    EvaluationContext context = leaderContext();
    context.personality = *PersonalityDefinition::tryCreate(traitsWith(0, 100));
    return context;
  };

  const UtilityScore alone1 =
      scoreObjective(follow, kDefaultEvaluationTerms, leaderContext());
  const UtilityScore alone2 =
      scoreObjective(follow, kDefaultEvaluationTerms, sociableContext());
  const UtilityScore both =
      scoreObjective(follow, kDefaultEvaluationTerms, bothContext());
  const UtilityScore neutral =
      scoreObjective(follow, kDefaultEvaluationTerms, EvaluationContext{});

  // Each axis alone lifts the social benefit; together they compose (the
  // product clamps at 1.0 — 0.7 × 1.25 × 1.25 = 1.09375 → 1.0).
  REQUIRE(alone1.factors[benefitF].raw > neutral.factors[benefitF].raw);
  REQUIRE(alone2.factors[benefitF].raw > neutral.factors[benefitF].raw);
  REQUIRE(both.factors[benefitF].raw >= alone1.factors[benefitF].raw);
  REQUIRE(both.factors[benefitF].raw >= alone2.factors[benefitF].raw);
  REQUIRE(bitsEqual(both.factors[benefitF].raw, 1.0f));

  // Neither axis touches the risk coordinate, and neither touches the
  // non-social benefit — factor-local by construction, pinned.
  REQUIRE(bitsEqual(alone1.factors[riskF].raw, neutral.factors[riskF].raw));
  REQUIRE(bitsEqual(alone2.factors[riskF].raw, neutral.factors[riskF].raw));
  REQUIRE(bitsEqual(both.factors[riskF].raw, neutral.factors[riskF].raw));
  const UtilityScore neutralInvestigate =
      scoreObjective(investigate, kDefaultEvaluationTerms,
                     EvaluationContext{});
  const UtilityScore socialInvestigate =
      scoreObjective(investigate, kDefaultEvaluationTerms, bothContext());
  REQUIRE(bitsEqual(socialInvestigate.factors[benefitF].raw,
                    neutralInvestigate.factors[benefitF].raw));
}

// ---------------------------------------------------------------------------
// T8 — AC4: condition strains the effort of exerting types only
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: a degraded body finds exerting goals "
          "less attractive — the effort raw damps for exerting types, "
          "non-exerting types are untouched, and no other factor moves "
          "(SIM-069 direction fix)",
          "[psychological-modifiers]") {
  const ObjectiveCandidate investigate =
      candidateOf(ObjectiveType::kInvestigate);
  const ObjectiveCandidate stay = candidateOf(ObjectiveType::kStay);
  const std::size_t effortF = factorIndex(UtilityFactor::kTimeEffort);

  const auto degradedContext = [](ConditionValue health,
                                  ConditionValue fatigue) {
    EvaluationContext context;
    const std::optional<PhysicalCondition> condition =
        PhysicalCondition::tryCreate(health, fatigue);
    REQUIRE(condition.has_value());
    context.condition = *condition;
    return context;
  };

  // Healthy: the shipped priors, bit-identical.
  const UtilityScore healthyInvestigate =
      scoreObjective(investigate, kDefaultEvaluationTerms,
                     EvaluationContext{});
  REQUIRE(bitsEqual(healthyInvestigate.factors[effortF].raw, 0.7f));

  // Fatigue 90: strain 0.9 — the mirror of the shipped composition. The
  // damping LOWERS the effort raw (SIM-069's correction: under the
  // positive-contribution arithmetic, deprioritisation means a smaller
  // raw), and the total follows it down — the scoring-level statement of
  // "the exhausted agent weighs the exerting goal lower".
  const UtilityScore tired =
      scoreObjective(investigate, kDefaultEvaluationTerms,
                     degradedContext(100, 90));
  REQUIRE(bitsEqual(tired.factors[effortF].raw,
                    kUnitClamp(0.7f * (1.0f - 0.9f * kConditionEffortWeight))));
  REQUIRE(tired.factors[effortF].raw < healthyInvestigate.factors[effortF].raw);
  REQUIRE(tired.total < healthyInvestigate.total);

  // Health 10: the hurt dominates (max semantics) — the same strain as
  // fatigue 90.
  const UtilityScore hurt =
      scoreObjective(investigate, kDefaultEvaluationTerms,
                     degradedContext(10, 0));
  REQUIRE(bitsEqual(hurt.factors[effortF].raw, tired.factors[effortF].raw));

  // A mid-degradation: fatigue 50 over health 75 — strain 0.5, the mirror
  // pins the max rule at the scorer level.
  const UtilityScore strained =
      scoreObjective(investigate, kDefaultEvaluationTerms,
                     degradedContext(75, 50));
  REQUIRE(bitsEqual(strained.factors[effortF].raw,
                    kUnitClamp(0.7f * (1.0f - 0.5f * kConditionEffortWeight))));

  // Full exhaustion (0, 100): strain 1.0 — the effort raw lands at a
  // quarter of its prior at the shipped weight, and the total is the
  // degraded context's minimum for the type.
  const UtilityScore exhausted =
      scoreObjective(investigate, kDefaultEvaluationTerms,
                     degradedContext(0, 100));
  REQUIRE(bitsEqual(exhausted.factors[effortF].raw,
                    kUnitClamp(0.7f * (1.0f - 1.0f * kConditionEffortWeight))));
  REQUIRE(exhausted.total <= tired.total);

  // Non-exerting types: never strained, at any condition.
  const UtilityScore healthyStay =
      scoreObjective(stay, kDefaultEvaluationTerms, EvaluationContext{});
  const UtilityScore exhaustedStay =
      scoreObjective(stay, kDefaultEvaluationTerms, degradedContext(0, 100));
  REQUIRE(bitsEqual(exhaustedStay.factors[effortF].raw,
                    healthyStay.factors[effortF].raw));

  // Independence: degrading the condition moves the effort raw of the
  // exerting type and NOTHING else (the attribute/personality/psychology
  // coordinates stay bit-identical — the structural isolation pin).
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    if (f == effortF) {
      continue;
    }
    REQUIRE(bitsEqual(tired.factors[f].raw, healthyInvestigate.factors[f].raw));
  }
}

// ---------------------------------------------------------------------------
// T8b — SIM-069: condition-driven deprioritisation at the chain level, and
// the evaluative-not-directive pin
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: an exhausted agent turns away from the "
          "exerting goal — the chain's recorded effort raw damps and the "
          "decision flips to the resting goal (SIM-069)",
          "[psychological-modifiers]") {
  SimHarness harness(kPsychModSeed + 7);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));
  const AgentDefinitionId everyman =
      addDefinitionWithBravery(world, "Everyman", kNeutralAttributeValue);
  const CharacterId freshAgent = spawnWith(world, everyman, room, {2.0f, 5.0f});
  const CharacterId tiredAgent =
      spawnWith(world, everyman, room, {8.0f, 5.0f});
  world.events().resolve(world);

  // The same holdings and priorities for both agents (Δp = −0.55: the
  // fresh agent ranks the exerting goal above the resting one; the
  // condition's relative shift — the exerting candidate's effort
  // contribution damps, the resting candidate's never moves — inverts the
  // ranking, the T3 shape with condition in place of fear).
  const ComparisonSetup fresh =
      setupNoIncumbent(world, freshAgent, 0.4f, 0.95f);
  const ComparisonSetup tired =
      setupNoIncumbent(world, tiredAgent, 0.4f, 0.95f);

  // Full exhaustion through the shipped write path.
  REQUIRE(applyConditionDelta(world, tiredAgent, PhysicalDimension::kFatigue,
                              100) == Status::kOk);

  const std::size_t effortF = factorIndex(UtilityFactor::kTimeEffort);

  // The fresh agent: the exerting goal wins, and its effort raw is the
  // shipped unmodulated prior.
  const SelectionDiagnostics freshPipeline =
      runDecisionSelectionTraced(world, freshAgent);
  REQUIRE(freshPipeline.decision.winner == fresh.dangerous);
  REQUIRE(freshPipeline.decision.reason == SelectionReason::kPromoteHeld);
  const std::size_t freshExerting =
      indexOfHeld(freshPipeline, fresh.dangerous);
  const std::size_t freshSafe = indexOfHeld(freshPipeline, fresh.safe);
  REQUIRE(freshExerting != kNotFound);
  REQUIRE(freshSafe != kNotFound);
  REQUIRE(bitsEqual(freshPipeline.scores[freshExerting].factors[effortF].raw,
                    0.7f));
  REQUIRE(freshPipeline.scores[freshExerting].total >
          freshPipeline.scores[freshSafe].total);

  // The exhausted agent: the resting goal wins — and the recorded effort
  // raws carry the damping (the exerting goal's drops to a quarter of its
  // prior; the resting goal's is untouched, being non-exerting).
  const SelectionDiagnostics tiredPipeline =
      runDecisionSelectionTraced(world, tiredAgent);
  REQUIRE(tiredPipeline.decision.winner == tired.safe);
  REQUIRE(tiredPipeline.decision.reason == SelectionReason::kPromoteHeld);
  const std::size_t tiredExerting =
      indexOfHeld(tiredPipeline, tired.dangerous);
  const std::size_t tiredSafe = indexOfHeld(tiredPipeline, tired.safe);
  REQUIRE(tiredExerting != kNotFound);
  REQUIRE(tiredSafe != kNotFound);
  REQUIRE(bitsEqual(
      tiredPipeline.scores[tiredExerting].factors[effortF].raw,
      kUnitClamp(0.7f * (1.0f - 1.0f * kConditionEffortWeight))));
  REQUIRE(bitsEqual(
      tiredPipeline.scores[tiredSafe].factors[effortF].raw, 0.1f));
  REQUIRE(tiredPipeline.scores[tiredSafe].total >
          tiredPipeline.scores[tiredExerting].total);

  // The relative shift, stated as the gap: the exhausted agent's
  // exerting-minus-resting gap is below the fresh agent's (it goes
  // negative — the ranking inverts).
  const float freshGap =
      freshPipeline.scores[freshExerting].total -
      freshPipeline.scores[freshSafe].total;
  const float tiredGap =
      tiredPipeline.scores[tiredExerting].total -
      tiredPipeline.scores[tiredSafe].total;
  REQUIRE(tiredGap < freshGap);
}

TEST_CASE("psychological-modifiers: condition never dictates — at full "
          "strain a decisively prioritised exerting goal still wins, and the "
          "strain's whole effect is the damped effort raw (SIM-069 "
          "evaluative pin)",
          "[psychological-modifiers]") {
  ObjectiveCandidate exerting = candidateOf(ObjectiveType::kInvestigate);
  exerting.priority = 1.0f;
  ObjectiveCandidate resting = candidateOf(ObjectiveType::kStay);
  resting.priority = 0.0f;

  const std::optional<PhysicalCondition> exhaustedCondition =
      PhysicalCondition::tryCreate(0, 100);
  REQUIRE(exhaustedCondition.has_value());
  EvaluationContext exhausted;
  exhausted.condition = *exhaustedCondition;

  // The strain bit: the exerting candidate's total falls under the full
  // strain — and only through the effort raw (the independence pin, at
  // the total level).
  const UtilityScore healthyExerting =
      scoreObjective(exerting, kDefaultEvaluationTerms, EvaluationContext{});
  const UtilityScore strainedExerting =
      scoreObjective(exerting, kDefaultEvaluationTerms, exhausted);
  REQUIRE(strainedExerting.total < healthyExerting.total);

  // Not a veto: with the explicit priority channel decisively in its
  // favour, the exerting goal still wins at full strain — condition
  // shifts preference between candidates, it never removes or forces one
  // (the SIM-031 preferences-not-commands posture).
  const UtilityScore strainedResting =
      scoreObjective(resting, kDefaultEvaluationTerms, exhausted);
  REQUIRE(strainedExerting.total > strainedResting.total);
}

// ---------------------------------------------------------------------------
// T9 — AC4: the feasibility gates are untouched (regression pin)
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: physical limitations are respected — "
          "the SIM-032 feasibility gates refuse exertion exactly as "
          "before (regression pin)",
          "[psychological-modifiers]") {
  // The rule itself: gated kinds refuse a too-hurt or too-tired body;
  // ungated kinds never refuse.
  const auto conditionOf = [](ConditionValue health,
                              ConditionValue fatigue) {
    const std::optional<PhysicalCondition> condition =
        PhysicalCondition::tryCreate(health, fatigue);
    REQUIRE(condition.has_value());
    return *condition;
  };
  REQUIRE(conditionPermitsAction(conditionOf(100, 0), ActionKind::kMove));
  REQUIRE_FALSE(conditionPermitsAction(conditionOf(24, 0), ActionKind::kMove));
  REQUIRE_FALSE(conditionPermitsAction(conditionOf(100, 90), ActionKind::kMove));
  REQUIRE(conditionPermitsAction(conditionOf(25, 89), ActionKind::kMove));
  REQUIRE(conditionPermitsAction(conditionOf(0, 100), ActionKind::kWait));
  REQUIRE_FALSE(conditionPermitsAction(conditionOf(0, 100), ActionKind::kFollow));

  // The executor's question, through the live component: a wounded agent
  // cannot move, but is never refused a wait.
  SimHarness harness(kPsychModSeed + 2);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));
  const AgentDefinitionId def =
      addDefinitionWithBravery(world, "Wounded", kNeutralAttributeValue);
  const CharacterId agent = spawnWith(world, def, room, {5.0f, 5.0f});
  REQUIRE(actionPossibleNow(world, agent, ActionKind::kMove));
  REQUIRE(applyConditionDelta(world, agent, PhysicalDimension::kHealth,
                              -80) == Status::kOk);
  REQUIRE_FALSE(actionPossibleNow(world, agent, ActionKind::kMove));
  REQUIRE(actionPossibleNow(world, agent, ActionKind::kWait));
  // The fail-closed query posture: an unresolvable agent cannot be proven
  // able.
  REQUIRE_FALSE(actionPossibleNow(world, EntityId{}, ActionKind::kMove));
}

// ---------------------------------------------------------------------------
// T10 — The chain tier resolves the world's state into the record
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: the chain resolves personality, "
          "condition and fear into the recorded context — and the "
          "resolvers stay fail-safe at every miss",
          "[psychological-modifiers]") {
  SimHarness harness(kPsychModSeed + 3);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));
  const AgentDefinitionId def =
      addDefinitionWithBravery(world, "Authored", 70, traitsWith(30, -20, 60, 0));
  const CharacterId agent = spawnWith(world, def, room, {5.0f, 5.0f});
  world.events().resolve(world);

  // The resolution paths resolve (spawned characters carry everything).
  const PersonalityDefinition *personality =
      findPersonalityDefinition(world, agent);
  REQUIRE(personality != nullptr);
  REQUIRE(personality->get(PersonalityTraitKind::kRiskPreference) == 30);
  REQUIRE(personality->get(PersonalityTraitKind::kCaution) == 60);
  const PhysicalCondition *condition = findPhysicalCondition(world, agent);
  REQUIRE(condition != nullptr);
  REQUIRE(condition->get(PhysicalDimension::kHealth) == kMaxConditionValue);

  // The fail-safe posture: the default token resolves to nothing.
  REQUIRE(findPersonalityDefinition(world, EntityId{}) == nullptr);
  REQUIRE(findPhysicalCondition(world, EntityId{}) == nullptr);

  // Write state through the shipped channels: fear 60, fatigue 30.
  REQUIRE(applyPsychologyDelta(world, agent, PsychologyDimension::kFear,
                               60) == Status::kOk);
  REQUIRE(applyConditionDelta(world, agent, PhysicalDimension::kFatigue,
                              30) == Status::kOk);

  // A held goal so the chain has something to evaluate.
  insertObjectiveFor(world, agent, ObjectiveType::kStay, StayTarget{}, 0.6f);

  const SelectionDiagnostics record = runDecisionSelectionTraced(world, agent);
  // The recorded context is the world's state, exactly.
  REQUIRE(bitsEqual(record.context.fearFraction, fearFraction(world, agent)));
  REQUIRE(record.context.personality == *personality);
  const PhysicalCondition *refreshed = findPhysicalCondition(world, agent);
  REQUIRE(refreshed != nullptr);
  REQUIRE(record.context.condition == *refreshed);
  REQUIRE(record.context.condition.get(PhysicalDimension::kFatigue) == 30);
  // The agent-level context keeps towardTarget neutral — the per-candidate
  // values ride the parallel vector (T11).
  REQUIRE(record.context.towardTarget == Relationship::neutral());
  const AttributeSet *attributes = findAttributeSet(world, agent);
  REQUIRE(attributes != nullptr);
  REQUIRE(record.context.attributes == *attributes);
}

// ---------------------------------------------------------------------------
// T11 — The diagnostics record: alignment and the write-only pin
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: the kSelection record carries the "
          "resolved context and the per-candidate relationships, index-"
          "aligned with the evaluated entries — and clearing the store "
          "changes no future behaviour",
          "[psychological-modifiers]") {
  SimHarness harness(kPsychModSeed + 4);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));
  const AgentDefinitionId def =
      addDefinitionWithBravery(world, "Connected", kNeutralAttributeValue);
  const CharacterId agent = spawnWith(world, def, room, {2.0f, 5.0f});
  const CharacterId companion =
      spawnWith(world, def, room, {8.0f, 5.0f});
  world.events().resolve(world);

  // An authored relationship toward the companion — trust 40.
  REQUIRE(applyRelationshipDelta(world, EntityId(agent), EntityId(companion),
                                 RelationshipDimension::kTrust, 40) ==
          Status::kOk);
  const Relationship *authored =
      findRelationship(world, EntityId(agent), EntityId(companion));
  REQUIRE(authored != nullptr);

  // Two holdings: the follow (the agent-targeted candidate — its
  // relationship resolves) and the investigate (point-targeted — neutral).
  const ObjectiveId followId = insertObjectiveFor(
      world, agent, ObjectiveType::kFollow, EntityTarget{EntityId(companion)},
      0.5f);
  const ObjectiveId investigateId = insertObjectiveFor(
      world, agent, ObjectiveType::kInvestigate,
      PointTarget{Vec2{1.0f, 2.0f}}, 0.4f);

  const SelectionDiagnostics record = runDecisionSelectionTraced(world, agent);
  // The mirror contract: evaluated, scores and towardTargets aligned.
  REQUIRE(record.collection.evaluated.size() == record.scores.size());
  REQUIRE(record.towardTargets.size() == record.collection.evaluated.size());
  const std::size_t followIndex = indexOfHeld(record, followId);
  const std::size_t investigateIndex = indexOfHeld(record, investigateId);
  REQUIRE(followIndex != kNotFound);
  REQUIRE(investigateIndex != kNotFound);
  // The follow candidate resolved the authored relationship; the
  // point-targeted candidate stayed neutral (absence is neutral).
  REQUIRE(record.towardTargets[followIndex] == *authored);
  REQUIRE(record.towardTargets[investigateIndex] == Relationship::neutral());

  // The write-only pin, extended to the new fields: clearing the store
  // and re-running the chain produces the same record content.
  const std::vector<UtilityScore> scoresBefore = record.scores;
  const EvaluationContext contextBefore = record.context;
  const std::vector<Relationship> relationshipsBefore = record.towardTargets;
  world.diagnostics().clear(agent);
  const SelectionDiagnostics rerun = runDecisionSelectionTraced(world, agent);
  REQUIRE(rerun.scores.size() == scoresBefore.size());
  for (std::size_t i = 0; i < scoresBefore.size(); ++i) {
    REQUIRE(scoresBitEqual(rerun.scores[i], scoresBefore[i]));
  }
  REQUIRE(rerun.context.personality == contextBefore.personality);
  REQUIRE(bitsEqual(rerun.context.fearFraction, contextBefore.fearFraction));
  REQUIRE(rerun.context.condition == contextBefore.condition);
  REQUIRE(rerun.towardTargets.size() == relationshipsBefore.size());
  for (std::size_t i = 0; i < relationshipsBefore.size(); ++i) {
    REQUIRE(rerun.towardTargets[i] == relationshipsBefore[i]);
  }
}

// ---------------------------------------------------------------------------
// T12 — Determinism
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: repeat scoring and identical agents "
          "produce bit-identical records — the modulations add no "
          "order-dependence",
          "[psychological-modifiers]") {
  SimHarness harness(kPsychModSeed + 5);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));
  const AgentDefinitionId def =
      addDefinitionWithBravery(world, "Twin", 80, traitsWith(-40, 20, 0, 60));
  const CharacterId first = spawnWith(world, def, room, {2.0f, 5.0f});
  const CharacterId second = spawnWith(world, def, room, {8.0f, 5.0f});
  world.events().resolve(world);

  for (const CharacterId agent : {first, second}) {
    insertObjectiveFor(world, agent, ObjectiveType::kInvestigate,
                       PointTarget{Vec2{1.0f, 2.0f}}, 0.5f);
    insertObjectiveFor(world, agent, ObjectiveType::kStay, StayTarget{}, 0.4f);
  }
  // State writes that the context resolves: fear on both, fatigue on one
  // (the asymmetry must not leak into the other agent's record).
  REQUIRE(applyPsychologyDelta(world, first, PsychologyDimension::kFear,
                               70) == Status::kOk);
  REQUIRE(applyPsychologyDelta(world, second, PsychologyDimension::kFear,
                               70) == Status::kOk);
  REQUIRE(applyConditionDelta(world, first, PhysicalDimension::kFatigue,
                              40) == Status::kOk);

  // Repeat scoring is bit-identical (the scorer is a pure function).
  const ObjectiveCandidate investigate =
      candidateOf(ObjectiveType::kInvestigate);
  EvaluationContext context;
  context.fearFraction = 0.7f;
  context.personality = *findPersonalityDefinition(world, first);
  context.condition = *findPhysicalCondition(world, first);
  REQUIRE(scoresBitEqual(scoreObjective(investigate, kDefaultEvaluationTerms,
                                        context),
                         scoreObjective(investigate, kDefaultEvaluationTerms,
                                        context)));

  // The chain's records: the fear coordinate matches between the twins;
  // the fatigue asymmetry shows up ONLY in the first agent's effort raw
  // (per-agent isolation — cross-agent leaks would be fairness bugs).
  const SelectionDiagnostics firstRecord =
      runDecisionSelectionTraced(world, first);
  const SelectionDiagnostics secondRecord =
      runDecisionSelectionTraced(world, second);
  REQUIRE(firstRecord.scores.size() == secondRecord.scores.size());
  const std::size_t effortF = factorIndex(UtilityFactor::kTimeEffort);
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  bool effortFound = false;
  for (std::size_t i = 0; i < firstRecord.scores.size(); ++i) {
    // Both records evaluate the same held types in the same slot order;
    // the type lookup rides the first agent's set (the ids differ per
    // agent, the types do not).
    const EvaluatedEntry &entry = firstRecord.collection.evaluated[i];
    REQUIRE(entry.generated == false);
    const ObjectiveEntry *held =
        world.objectives().find(world, *entry.heldId);
    REQUIRE(held != nullptr);
    if (kIsExertingObjective(held->instance.definition.type)) {
      effortFound = true;
      // The first agent is fatigued: the condition damps its effort raw
      // below the twin's (SIM-069's corrected direction).
      REQUIRE(firstRecord.scores[i].factors[effortF].raw <
              secondRecord.scores[i].factors[effortF].raw);
    } else {
      // The fear coordinate is identical (same fear, same definition).
      REQUIRE(bitsEqual(firstRecord.scores[i].factors[riskF].raw,
                        secondRecord.scores[i].factors[riskF].raw));
    }
  }
  REQUIRE(effortFound);
}

// ---------------------------------------------------------------------------
// T13 — AC5: explainability under the full modulation stack
// ---------------------------------------------------------------------------

TEST_CASE("psychological-modifiers: with every modulation active the "
          "breakdown still sums bit-exactly, and the recorded context "
          "re-derives the risk raw — behaviour remains explainable",
          "[psychological-modifiers]") {
  SimHarness harness(kPsychModSeed + 6);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));
  const AgentDefinitionId def = addDefinitionWithBravery(
      world, "Everything", 90, traitsWith(-60, 40, 80, 20));
  const CharacterId agent = spawnWith(world, def, room, {5.0f, 5.0f});
  const CharacterId companion =
      spawnWith(world, def, room, {8.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(applyRelationshipDelta(world, EntityId(agent), EntityId(companion),
                                 RelationshipDimension::kFriendship, 60) ==
          Status::kOk);
  REQUIRE(applyPsychologyDelta(world, agent, PsychologyDimension::kFear,
                               80) == Status::kOk);
  REQUIRE(applyConditionDelta(world, agent, PhysicalDimension::kFatigue,
                              50) == Status::kOk);
  insertObjectiveFor(world, agent, ObjectiveType::kFollow,
                     EntityTarget{EntityId(companion)}, 0.5f);

  const SelectionDiagnostics record = runDecisionSelectionTraced(world, agent);
  REQUIRE(record.scores.size() == 1u);
  const UtilityScore &score = record.scores[0];

  // The explainability identity holds with the full stack active: the six
  // contributions sum bit-exactly to the total, in enum order.
  float sum = 0.0f;
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    REQUIRE(bitsEqual(score.factors[f].weighted,
                      score.factors[f].raw * score.factors[f].weight));
    sum += score.factors[f].weighted;
  }
  REQUIRE(bitsEqual(sum, score.total));

  // The recorded context re-derives the risk raw — the mirror of the
  // pinned composition, computed from the RECORD's own values: the trace
  // explains the score without consulting live state.
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  const EvaluationContext &context = record.context;
  const float fearMod =
      1.0f - kUnitClamp(context.fearFraction) * kFearRiskDamping;
  const float braveryMod =
      1.0f + (attributeFraction(context.attributes.get(AttributeKind::kBravery)) -
              0.5f) *
                 2.0f * kBraveryRiskWeight;
  const float riskPrefMod =
      1.0f + tendencyFraction(context.personality.get(
                 PersonalityTraitKind::kRiskPreference)) *
                kRiskPreferenceRiskWeight;
  const float cautionMod =
      1.0f - tendencyFraction(context.personality.get(
                 PersonalityTraitKind::kCaution)) *
                kCautionRiskWeight;
  // The follow type's risk prior is 0.4 (kDefaultEvaluationTerms' table —
  // the mirror must carry the candidate's own row, not a remembered one).
  const float mirrored =
      kUnitClamp(0.4f * fearMod * braveryMod * riskPrefMod * cautionMod);
  REQUIRE(bitsEqual(score.factors[riskF].raw, mirrored));

  // And the recorded relationship explains the benefit raw the same way.
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);
  const float leadershipMod =
      1.0f + (attributeFraction(context.attributes.get(AttributeKind::kLeadership)) -
              0.5f) *
                 2.0f * kLeadershipSocialBenefitWeight;
  const float sociabilityMod =
      1.0f + tendencyFraction(context.personality.get(
                 PersonalityTraitKind::kSociability)) *
                kSociabilitySocialWeight;
  const float relMod = 1.0f + relationshipAffinityPull(record.towardTargets[0]);
  REQUIRE(record.towardTargets[0] == *findRelationship(
              world, EntityId(agent), EntityId(companion)));
  REQUIRE(bitsEqual(score.factors[benefitF].raw,
                    kUnitClamp(0.7f * leadershipMod * sociabilityMod * relMod)));
}

} // namespace