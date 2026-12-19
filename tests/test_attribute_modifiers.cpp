// SIM-036: attribute modifiers — the test battery. See
// docs/proposals/sim-036-attribute-modifiers.md (§6) and
// docs/systems/attribute-modifiers.md.
//
// The suite's jobs, in the proposal's order:
//   T1/T2   the central resolver and the scale normaliser;
//   T3–T8   each attribute's domain, pure arithmetic + world integration;
//   T9–T12  the chain tier: resolution, the relationship seam's arithmetic
//           (SIM-037: the seam shipped inert, the arithmetic lands here),
//           the mirror shape — and T10, the "no universal bonus" AC as a
//           per-attribute domain-isolation pin.
//
// The neutral-preservation discipline runs through every case: at attribute
// 50 each formula returns the shipped baseline bit-exactly, so the
// pre-SIM-036 suite passes unmodified and new behaviour is observable only
// where explicit AttributeSets are authored.

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include "barricade/world/action.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/goap_planner.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/objective_generation.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/objective_scoring.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {

using namespace barricade;
using test::SimHarness;

constexpr std::uint64_t kAttrModSeed = 0x036C0DEULL;

// ---------------------------------------------------------------------------
// Helpers (the test_psychology.cpp / test_movement.cpp shapes)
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

/// An attribute array with every attribute at the neutral 50 except one
/// axis, which takes \c value (the one-authored-axis probe shape).
std::array<AttributeValue, kAttributeCount>
attributesWithAxis(AttributeKind kind, AttributeValue value) {
  std::array<AttributeValue, kAttributeCount> values{};
  values.fill(kNeutralAttributeValue);
  values[static_cast<std::size_t>(kind)] = value;
  return values;
}

/// Add a character definition with one authored axis; returns its id.
AgentDefinitionId addDefinitionWithAxis(WorldState &world,
                                        const std::string &name,
                                        AttributeKind kind,
                                        AttributeValue value) {
  AgentDefinitionId id;
  auto set = AttributeSet::tryCreate(attributesWithAxis(kind, value));
  REQUIRE(set.has_value());
  REQUIRE(world.catalog().add(
              CharacterDefinition{name, CharacterProperties{*set}}, id) ==
          Status::kOk);
  return id;
}

/// Spawn a character; REQUIREs kOk; returns its id.
CharacterId spawnWith(WorldState &world, AgentDefinitionId def, RoomId room,
                      Vec2 position) {
  CharacterId id;
  REQUIRE(spawnCharacter(world, def, room, position, id) == Status::kOk);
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

/// The all-neutral fraction array (attributeFractionsOf's fail-closed
/// answer and every unauthored character's).
std::array<float, kAttributeCount> neutralFractions() {
  std::array<float, kAttributeCount> fractions;
  fractions.fill(0.5f);
  return fractions;
}

/// A generated candidate of \c type with a rule-table priority (the
/// scorer's input shape; targets are irrelevant to the arithmetic).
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

/// The UtilityFactor index of \c factor.
constexpr std::size_t factorIndex(UtilityFactor factor) {
  return static_cast<std::size_t>(factor);
}

/// One attribute's fraction from a context's set.
float fractionOf(const EvaluationContext &context, AttributeKind kind) {
  return attributeFraction(context.attributes.get(kind));
}

/// A context carrying one authored axis.
EvaluationContext contextWith(AttributeKind kind, AttributeValue value) {
  EvaluationContext context;
  auto set = AttributeSet::tryCreate(attributesWithAxis(kind, value));
  REQUIRE(set.has_value());
  context.attributes = *set;
  return context;
}

// ---------------------------------------------------------------------------
// T2 — The scale normaliser (attributeFractionNormalised)
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: the normaliser passes [0,1], clamps finite "
          "out-of-range, fails non-finite closed to neutral",
          "[attribute-modifiers]") {
  // In-range passes bit-exactly.
  REQUIRE(bitsEqual(attributeFractionNormalised(0.0f), 0.0f));
  REQUIRE(bitsEqual(attributeFractionNormalised(0.25f), 0.25f));
  REQUIRE(bitsEqual(attributeFractionNormalised(0.5f), 0.5f));
  REQUIRE(bitsEqual(attributeFractionNormalised(1.0f), 1.0f));
  // Finite out-of-range clamps (the kUnitClamp philosophy).
  REQUIRE(bitsEqual(attributeFractionNormalised(1.7f), 1.0f));
  REQUIRE(bitsEqual(attributeFractionNormalised(-0.3f), 0.0f));
  // Non-finite fails closed to the neutral — the no-modulation input of
  // every centred consumer formula (a NaN range would fail a gate open).
  const float inf = std::numeric_limits<float>::infinity();
  const float nan = std::numeric_limits<float>::quiet_NaN();
  REQUIRE(bitsEqual(attributeFractionNormalised(nan), 0.5f));
  REQUIRE(bitsEqual(attributeFractionNormalised(inf), 0.5f));
  REQUIRE(bitsEqual(attributeFractionNormalised(-inf), 0.5f));
}

// ---------------------------------------------------------------------------
// T1 — The central resolver (attributeFractionsOf)
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: attributeFractionsOf resolves the authored "
          "set and fails closed to the neutral",
          "[attribute-modifiers]") {
  SimHarness harness(kAttrModSeed);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));

  const AgentDefinitionId def =
      addDefinitionWithAxis(world, "Hero", AttributeKind::kBravery, 80);
  const CharacterId hero = spawnWith(world, def, room, {5.0f, 5.0f});

  const std::array<float, kAttributeCount> got =
      attributeFractionsOf(world, EntityId(hero));
  // The authored axis reads through the one scale rule; everything else
  // is the neutral 50's fraction.
  REQUIRE(bitsEqual(got[static_cast<std::size_t>(AttributeKind::kBravery)],
                    attributeFraction(80)));
  for (const AttributeKind kind : kAllAttributes) {
    if (kind == AttributeKind::kBravery) {
      continue;
    }
    REQUIRE(bitsEqual(got[static_cast<std::size_t>(kind)], 0.5f));
  }

  // Fail-closed battery: unissued tokens, bare entities (no CharacterState)
  // and destroyed characters all answer the neutral set — never a throw,
  // never an extreme.
  const std::array<float, kAttributeCount> neutral = neutralFractions();
  REQUIRE(attributeFractionsOf(world, CharacterId(999)) == neutral); // unissued
  REQUIRE(attributeFractionsOf(world, EntityId{}) == neutral); // invalid
  const EntityId bare = harness.spawn(); // no components at all
  REQUIRE(attributeFractionsOf(world, bare) == neutral);
  const CharacterId doomed = spawnWith(world, def, room, {3.0f, 3.0f});
  REQUIRE(world.entities().destroy(doomed) == Status::kOk);
  REQUIRE(attributeFractionsOf(world, EntityId(doomed)) == neutral);
}

// ---------------------------------------------------------------------------
// T5/D6 — The shared detection-range function (pure)
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: effectivePerceptionRange is the shared "
          "detection calculation — neutral exact, monotonic, fail-closed",
          "[attribute-modifiers]") {
  // Neutral/neutral is the shipped constant, bit-for-bit.
  REQUIRE(bitsEqual(effectivePerceptionRange(0.5f, 0.5f), kPerceptionRange));
  // Monotonic in awareness (wider sight), anti-monotonic in stealth.
  float prev = -1.0f;
  for (float a = 0.0f; a <= 1.0f; a += 0.25f) {
    const float range = effectivePerceptionRange(a, 0.5f);
    REQUIRE(range > prev);
    prev = range;
  }
  prev = kPerceptionRange * 2.0f;
  for (float s = 0.0f; s <= 1.0f; s += 0.25f) {
    const float range = effectivePerceptionRange(0.5f, s);
    REQUIRE(range < prev);
    prev = range;
  }
  // The extremes: awareness 100 + stealth 0 widens by 1.3×1.3; the mirror
  // narrows by 0.7×0.7.
  REQUIRE(effectivePerceptionRange(1.0f, 0.0f) ==
          Approx(kPerceptionRange * 1.3f * 1.3f));
  REQUIRE(effectivePerceptionRange(0.0f, 1.0f) ==
          Approx(kPerceptionRange * 0.7f * 0.7f));
  // Fail-closed: a non-finite fraction is the neutral — the range stays
  // finite, never NaN (which would fail the gate open).
  const float nan = std::numeric_limits<float>::quiet_NaN();
  REQUIRE(bitsEqual(effectivePerceptionRange(nan, nan), kPerceptionRange));
  REQUIRE(bitsEqual(effectivePerceptionRange(1.0f, nan),
                    effectivePerceptionRange(1.0f, 0.5f)));
}

// ---------------------------------------------------------------------------
// D9 — Movement speed (pure)
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: movementSpeed scales the baseline by "
          "agility — neutral exact, fail-closed",
          "[attribute-modifiers]") {
  REQUIRE(bitsEqual(movementSpeed(0.5f), kDefaultMovementSpeed));
  REQUIRE(bitsEqual(movementSpeed(1.0f), kDefaultMovementSpeed * 1.5f));
  REQUIRE(bitsEqual(movementSpeed(0.0f), kDefaultMovementSpeed * 0.5f));
  // Monotonic across the domain.
  float prev = -1.0f;
  for (float a = 0.0f; a <= 1.0f; a += 0.25f) {
    const float speed = movementSpeed(a);
    REQUIRE(speed > prev);
    prev = speed;
  }
  // Fail-closed: non-finite → the neutral baseline.
  REQUIRE(bitsEqual(movementSpeed(std::numeric_limits<float>::quiet_NaN()),
                    kDefaultMovementSpeed));
}

// ---------------------------------------------------------------------------
// D7 — Intelligence-scaled search bounds (pure)
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: planningBoundsFor shrinks reach below "
          "neutral — neutral exact, floor 1, capped at the default",
          "[attribute-modifiers]") {
  // Neutral and above: the shipped default caps, bit-for-bit (shrink-only,
  // SIM-036 proposal Q4).
  REQUIRE(planningBoundsFor(0.5f).maxSteps == kDefaultPlanningMaxSteps);
  REQUIRE(planningBoundsFor(0.75f).maxSteps == kDefaultPlanningMaxSteps);
  REQUIRE(planningBoundsFor(1.0f).maxSteps == kDefaultPlanningMaxSteps);
  REQUIRE(planningBoundsFor(0.5f).maxStates == kDefaultPlanningMaxStates);
  // Below neutral: maxSteps shrinks linearly toward the floor (round of
  // 32 × 2f): 0.25 → 16, 0.1 → 6, 0 → the floor 1.
  REQUIRE(planningBoundsFor(0.25f).maxSteps == 16);
  REQUIRE(planningBoundsFor(0.1f).maxSteps == 6);
  REQUIRE(planningBoundsFor(0.0f).maxSteps == 1);
  REQUIRE(planningBoundsFor(0.0f).maxStates == kDefaultPlanningMaxStates);
  // Monotonic non-increasing below neutral.
  std::size_t prev = kDefaultPlanningMaxSteps;
  for (float f = 0.5f; f >= 0.0f; f -= 0.125f) {
    const std::size_t steps = planningBoundsFor(f).maxSteps;
    REQUIRE(steps <= prev);
    prev = steps;
  }
  // Fail-closed: non-finite → the default caps.
  REQUIRE(planningBoundsFor(std::numeric_limits<float>::quiet_NaN()).maxSteps ==
          kDefaultPlanningMaxSteps);
}

// ---------------------------------------------------------------------------
// D8 — Exertion scale (pure)
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: exertionScale inverts the centred "
          "multiplier — neutral exact, strong tires less",
          "[attribute-modifiers]") {
  REQUIRE(bitsEqual(exertionScale(0.5f), 1.0f));
  REQUIRE(bitsEqual(exertionScale(1.0f), 1.0f - kStrengthExertionWeight));
  REQUIRE(bitsEqual(exertionScale(0.0f), 1.0f + kStrengthExertionWeight));
  // Anti-monotonic: stronger → smaller scale.
  float prev = 2.0f;
  for (float s = 0.0f; s <= 1.0f; s += 0.25f) {
    const float scale = exertionScale(s);
    REQUIRE(scale < prev);
    prev = scale;
  }
  REQUIRE(bitsEqual(exertionScale(std::numeric_limits<float>::quiet_NaN()),
                    1.0f));
}

// ---------------------------------------------------------------------------
// T3 — Bravery: the risk raw (scorer arithmetic)
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: bravery shifts the risk raw — monotonic, "
          "neutral bit-exact, composed with fear in pinned order",
          "[attribute-modifiers]") {
  const ObjectiveCandidate candidate = candidateOf(ObjectiveType::kInvestigate);
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);

  // Monotonic: the risk raw rises with bravery. The shipped model treats
  // risk as a pull (psychology.md: fear "damps that pull"), so bravery —
  // the personality-side counterweight that reduces fear (SIM-033's
  // accumulation resistance and recovery bonus) — strengthens the pull:
  // brave agents weigh risk-attractive goals higher, timid agents lower.
  float prev = -1.0f;
  for (int bravery = 0; bravery <= 100; bravery += 25) {
    const UtilityScore score = scoreObjective(
        candidate, kDefaultEvaluationTerms,
        contextWith(AttributeKind::kBravery, bravery));
    REQUIRE(score.factors[riskF].raw > prev);
    prev = score.factors[riskF].raw;
  }
  // Neutral bravery is bit-identical to the un-mentioned context (the
  // centred multiplier is × 1.0f exactly).
  const UtilityScore neutralAuthored = scoreObjective(
      candidate, kDefaultEvaluationTerms,
      contextWith(AttributeKind::kBravery, 50));
  const UtilityScore unmentioned =
      scoreObjective(candidate, kDefaultEvaluationTerms, EvaluationContext{});
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    REQUIRE(bitsEqual(neutralAuthored.factors[f].raw,
                      unmentioned.factors[f].raw));
    REQUIRE(bitsEqual(neutralAuthored.total, unmentioned.total));
  }
  // Composition with fear, order pinned (fear → bravery): at full fear,
  // the brave agent's risk raw is higher than the timid one's — fear damps
  // the pull, bravery amplifies it, and both ride one product.
  EvaluationContext scared{1.0f};
  scared.attributes =
      *AttributeSet::tryCreate(attributesWithAxis(AttributeKind::kBravery, 0));
  EvaluationContext scaredBrave{1.0f};
  scaredBrave.attributes =
      *AttributeSet::tryCreate(attributesWithAxis(AttributeKind::kBravery, 100));
  const float timid =
      scoreObjective(candidate, kDefaultEvaluationTerms, scared)
          .factors[riskF].raw;
  const float brave =
      scoreObjective(candidate, kDefaultEvaluationTerms, scaredBrave)
          .factors[riskF].raw;
  REQUIRE(brave > timid);
  // The breakdown still explains the score: Σ weighted == total, bit-exact.
  const UtilityScore score =
      scoreObjective(candidate, kDefaultEvaluationTerms, scaredBrave);
  float sum = 0.0f;
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    sum += score.factors[f].weighted;
  }
  REQUIRE(bitsEqual(sum, score.total));
  // Benefit is untouched by bravery (the factor-independence shape).
  REQUIRE(bitsEqual(score.factors[benefitF].raw,
                    kDefaultEvaluationTerms
                        .byType[static_cast<std::size_t>(
                            ObjectiveType::kInvestigate)]
                        .benefit));
}

// ---------------------------------------------------------------------------
// T4 — Leadership: the social benefit raw
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: leadership shifts the benefit raw of "
          "social types only",
          "[attribute-modifiers]") {
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);

  // The social type (kFollow): the benefit raw rises with leadership.
  const ObjectiveCandidate follow = candidateOf(ObjectiveType::kFollow);
  float prev = -1.0f;
  for (int leadership = 0; leadership <= 100; leadership += 25) {
    const float raw = scoreObjective(
                          follow, kDefaultEvaluationTerms,
                          contextWith(AttributeKind::kLeadership, leadership))
                          .factors[benefitF].raw;
    REQUIRE(raw > prev);
    prev = raw;
  }
  // Non-social types: bit-identical at every leadership value (kStay is
  // deliberately not social — SIM-036 proposal Q2).
  for (const ObjectiveType type :
       {ObjectiveType::kMoveToLocation, ObjectiveType::kStay,
        ObjectiveType::kInvestigate, ObjectiveType::kAvoidArea}) {
    const ObjectiveCandidate other = candidateOf(type);
    float first = -1.0f;
    for (int leadership = 0; leadership <= 100; leadership += 25) {
      const float raw = scoreObjective(
                            other, kDefaultEvaluationTerms,
                            contextWith(AttributeKind::kLeadership, leadership))
                            .factors[benefitF].raw;
      if (leadership == 0) {
        first = raw;
      } else {
        REQUIRE(bitsEqual(raw, first));
      }
    }
  }
  // Neutral leadership is bit-identical to the un-mentioned context.
  const UtilityScore neutralAuthored = scoreObjective(
      follow, kDefaultEvaluationTerms,
      contextWith(AttributeKind::kLeadership, 50));
  const UtilityScore unmentioned =
      scoreObjective(follow, kDefaultEvaluationTerms, EvaluationContext{});
  REQUIRE(bitsEqual(neutralAuthored.total, unmentioned.total));
}

// ---------------------------------------------------------------------------
// T10 — No universal bonus: domain isolation, per attribute
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: varying one attribute moves only its own "
          "domain — no universal performance bonus",
          "[attribute-modifiers]") {
  // The fingerprint of one authored attribute value across every consumer
  // surface: [0] perception range, [1] movement speed, [2] search reach,
  // [3] exertion scale, [4] follow risk raw, [5] follow benefit raw,
  // [6] investigate risk raw.
  auto fingerprint = [](AttributeKind varied, AttributeValue value) {
    const EvaluationContext context =
        contextWith(varied, value);
    std::array<float, 7> fp{};
    fp[0] = effectivePerceptionRange(fractionOf(context, AttributeKind::kAwareness),
                                     fractionOf(context, AttributeKind::kStealth));
    fp[1] = movementSpeed(fractionOf(context, AttributeKind::kAgility));
    fp[2] = static_cast<float>(
        planningBoundsFor(fractionOf(context, AttributeKind::kIntelligence))
            .maxSteps);
    fp[3] = exertionScale(fractionOf(context, AttributeKind::kStrength));
    const ObjectiveCandidate follow = candidateOf(ObjectiveType::kFollow);
    const ObjectiveCandidate investigate =
        candidateOf(ObjectiveType::kInvestigate);
    fp[4] = scoreObjective(follow, kDefaultEvaluationTerms, context)
                .factors[factorIndex(UtilityFactor::kRisk)]
                .raw;
    fp[5] = scoreObjective(follow, kDefaultEvaluationTerms, context)
                .factors[factorIndex(UtilityFactor::kExpectedBenefit)]
                .raw;
    fp[6] = scoreObjective(investigate, kDefaultEvaluationTerms, context)
                .factors[factorIndex(UtilityFactor::kRisk)]
                .raw;
    return fp;
  };

  // The all-neutral base (every attribute at 50).
  const std::array<float, 7> base = fingerprint(AttributeKind::kBravery, 50);
  REQUIRE(bitsEqual(base[0], kPerceptionRange));
  REQUIRE(bitsEqual(base[1], kDefaultMovementSpeed));
  REQUIRE(base[2] == static_cast<float>(kDefaultPlanningMaxSteps));
  REQUIRE(bitsEqual(base[3], 1.0f));

  // Each attribute varied to 0 moves exactly its own domain's coordinates
  // and leaves every other bit-identical. (Value 0 for all — the one axis
  // that does not move upward, intelligence, is shrink-only by design and
  // its pure test pins both directions.)
  struct DomainCase {
    AttributeKind kind;
    std::size_t moved;   // index that must move
    std::size_t moved2;  // second moving index (kBravery moves both risk
                         // raws; std::size_t(-1) = none)
  };
  const DomainCase cases[] = {
      {AttributeKind::kAwareness, 0, static_cast<std::size_t>(-1)},
      {AttributeKind::kStealth, 0, static_cast<std::size_t>(-1)},
      {AttributeKind::kAgility, 1, static_cast<std::size_t>(-1)},
      {AttributeKind::kIntelligence, 2, static_cast<std::size_t>(-1)},
      {AttributeKind::kStrength, 3, static_cast<std::size_t>(-1)},
      {AttributeKind::kBravery, 4, 6},
      {AttributeKind::kLeadership, 5, static_cast<std::size_t>(-1)}};
  for (const DomainCase &testCase : cases) {
    const std::array<float, 7> varied = fingerprint(testCase.kind, 0);
    for (std::size_t i = 0; i < 7; ++i) {
      const bool shouldMove =
          (i == testCase.moved) ||
          (testCase.moved2 != static_cast<std::size_t>(-1) && i == testCase.moved2);
      INFO("attribute " << static_cast<int>(testCase.kind) << " index " << i);
      if (shouldMove) {
        REQUIRE(!bitsEqual(varied[i], base[i]));
      } else {
        REQUIRE(bitsEqual(varied[i], base[i]));
      }
    }
  }
}

// ---------------------------------------------------------------------------
// T5 (integration) — perception detects at the effective range
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: perception honours awareness and stealth "
          "at the detection gate",
          "[attribute-modifiers]") {
  SimHarness harness(kAttrModSeed);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));
  // The sight rule fail-safes on uncompiled rooms (no runtime, no walls,
  // no sight) — compile before spawning.
  world.environment().compile(world.blueprint());

  const AgentDefinitionId neutralDef =
      addDefinitionWithAxis(world, "Neutral", AttributeKind::kBravery, 50);
  const AgentDefinitionId awareDef =
      addDefinitionWithAxis(world, "Aware", AttributeKind::kAwareness, 100);
  const AgentDefinitionId stealthyDef =
      addDefinitionWithAxis(world, "Stealthy", AttributeKind::kStealth, 100);

  // Configuration 1 — distance 12.73 m (the room's diagonal): beyond the
  // neutral 10 m range, within the awareness-100 range (13 m).
  const CharacterId neutralEye =
      spawnWith(world, neutralDef, room, {0.5f, 0.5f});
  const CharacterId awareEye = spawnWith(world, awareDef, room, {0.5f, 0.5f});
  const CharacterId farTarget = spawnWith(world, neutralDef, room, {9.5f, 9.5f});

  auto detects = [&](CharacterId observer, CharacterId target) {
    for (const Observation &observation : detectSameRoom(world, observer)) {
      if (observation.observed == EntityId(target)) {
        return true;
      }
    }
    return false;
  };
  REQUIRE_FALSE(detects(neutralEye, farTarget));
  REQUIRE(detects(awareEye, farTarget));

  // Configuration 2 — equal distance 8.25 m, one visible and one hidden:
  // within the neutral range (10 m), beyond the stealthy target's shrunk
  // range (7 m). Same observer, same distance — only the target's
  // stealth differs.
  const CharacterId neutralEye2 =
      spawnWith(world, neutralDef, room, {0.5f, 5.0f});
  const CharacterId plainTarget =
      spawnWith(world, neutralDef, room, {8.5f, 3.0f});
  const CharacterId stealthyTarget =
      spawnWith(world, stealthyDef, room, {8.5f, 7.0f});
  REQUIRE(detects(neutralEye2, plainTarget));
  REQUIRE_FALSE(detects(neutralEye2, stealthyTarget));
}

// ---------------------------------------------------------------------------
// T7 (integration) — strength scales exertion at the mutation path
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: strength scales exertion at the single "
          "mutation path — neutral exact, strong tires less",
          "[attribute-modifiers]") {
  SimHarness harness(kAttrModSeed);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));

  const AgentDefinitionId weakDef =
      addDefinitionWithAxis(world, "Weak", AttributeKind::kStrength, 0);
  const AgentDefinitionId neutralDef =
      addDefinitionWithAxis(world, "Neutral", AttributeKind::kStrength, 50);
  const AgentDefinitionId strongDef =
      addDefinitionWithAxis(world, "Strong", AttributeKind::kStrength, 100);
  const CharacterId weak = spawnWith(world, weakDef, room, {2.0f, 5.0f});
  const CharacterId neutralWalker =
      spawnWith(world, neutralDef, room, {5.0f, 5.0f});
  const CharacterId strong = spawnWith(world, strongDef, room, {8.0f, 5.0f});

  const auto fatigueOf = [&](CharacterId who) {
    const PhysicalCondition *condition =
        findPhysicalCondition(world, EntityId(who));
    REQUIRE(condition != nullptr);
    return condition->get(PhysicalDimension::kFatigue);
  };

  // kMove's declared effect: fatigue +3. Scales: weak ×1.5 → lround(4.5)
  // = 5 (half away from zero); neutral ×1.0 → 3 (exact — the
  // neutral-preservation pin); strong ×0.5 → lround(1.5) = 2.
  REQUIRE(applyActionConditionEffects(world, weak, ActionKind::kMove) ==
          Status::kOk);
  REQUIRE(applyActionConditionEffects(world, neutralWalker, ActionKind::kMove) ==
          Status::kOk);
  REQUIRE(applyActionConditionEffects(world, strong, ActionKind::kMove) ==
          Status::kOk);
  REQUIRE(fatigueOf(weak) == 5);
  REQUIRE(fatigueOf(neutralWalker) == 3);
  REQUIRE(fatigueOf(strong) == 2);

  // kOpenDoor's declared effect: fatigue +1. The strong agent's lround(0.5)
  // = 1 — the floor effect at small deltas, pinned.
  REQUIRE(applyActionConditionEffects(world, strong, ActionKind::kOpenDoor) ==
          Status::kOk);
  REQUIRE(fatigueOf(strong) == 3);

  // kWait declares no effects — nothing to scale.
  REQUIRE(applyActionConditionEffects(world, weak, ActionKind::kWait) ==
          Status::kOk);
  REQUIRE(fatigueOf(weak) == 5);

  // The gate is unchanged by strength: a tired-but-able body permits,
  // an exhausted one refuses — the rule still takes the condition value
  // alone (SIM-032's type fact).
  REQUIRE(conditionPermitsAction(findPhysicalCondition(world, EntityId(weak)),
                                 ActionKind::kMove));
  auto tired = PhysicalCondition::tryCreate(100, 95);
  REQUIRE(tired.has_value());
  REQUIRE_FALSE(conditionPermitsAction(&*tired, ActionKind::kMove));
}

// ---------------------------------------------------------------------------
// T8 (integration) — agility scales the movement budget
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: agility scales the movement budget — fast "
          "agents arrive sooner, neutral is the shipped baseline",
          "[attribute-modifiers]") {
  SimHarness harness(kAttrModSeed);
  WorldState &world = harness.world();
  const RoomId roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
  const RoomId roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
  REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
  world.environment().compile(world.blueprint());
  harness.addSystem(updateMovement);

  const AgentDefinitionId fastDef =
      addDefinitionWithAxis(world, "Fast", AttributeKind::kAgility, 100);
  const AgentDefinitionId neutralDef =
      addDefinitionWithAxis(world, "Neutral", AttributeKind::kAgility, 50);
  const AgentDefinitionId slowDef =
      addDefinitionWithAxis(world, "Slow", AttributeKind::kAgility, 0);
  const CharacterId fast = spawnWith(world, fastDef, roomA, {5.0f, 5.0f});
  const CharacterId neutralWalker =
      spawnWith(world, neutralDef, roomA, {5.0f, 5.0f});
  const CharacterId slow = spawnWith(world, slowDef, roomA, {5.0f, 5.0f});
  world.events().resolve(world); // settle the spawns

  // The standard caller flow (R5): one route, three agents.
  std::vector<RoomId> path;
  std::vector<NavigationEdge> edges;
  REQUIRE(world.environment().findPath(roomA, roomB, path, edges) ==
          PathResult::kOk);
  REQUIRE(startMovement(world, fast, edges) == Status::kOk);
  REQUIRE(startMovement(world, neutralWalker, edges) == Status::kOk);
  REQUIRE(startMovement(world, slow, edges) == Status::kOk);

  // The route is 5.25 m (4.75 m leg + 0.5 m crossing): at 1.5 m/s the
  // fast agent arrives within step 4; at the neutral 1.0 m/s within step 6
  // (the shipped baseline — the happy-path test's 6-step number); at 0.5
  // m/s within step 11.
  REQUIRE(harness.runSteps(4) == Status::kOk);
  REQUIRE(findMovement(world, fast)->status == MovementStatus::kIdle);
  REQUIRE(findMovement(world, neutralWalker)->status == MovementStatus::kMoving);
  REQUIRE(findMovement(world, slow)->status == MovementStatus::kMoving);
  REQUIRE(harness.runSteps(2) == Status::kOk); // 6 total
  REQUIRE(findMovement(world, neutralWalker)->status == MovementStatus::kIdle);
  REQUIRE(findMovement(world, slow)->status == MovementStatus::kMoving);
  REQUIRE(harness.runSteps(5) == Status::kOk); // 11 total
  REQUIRE(findMovement(world, slow)->status == MovementStatus::kIdle);
}

// ---------------------------------------------------------------------------
// T9/T11/T12 — The chain tier: resolution, relationship arithmetic, mirror
// shape (SIM-037: the seam SIM-036 shipped inert now reads — the pin
// inverts from "passed but reads nothing" to "the per-candidate mirror
// reproduces the chain, and the authored value moves the benefit raw")
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: the chain resolves the authored attributes "
          "and the per-candidate relationship (SIM-037: the relationship "
          "is read), in the mirror shape",
          "[attribute-modifiers]") {
  SimHarness harness(kAttrModSeed);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f));

  // alpha: authored bravery 100 (the resolution must be observable);
  // beta: the follow target and relationship holder's counterpart.
  const AgentDefinitionId alphaDef =
      addDefinitionWithAxis(world, "Alpha", AttributeKind::kBravery, 100);
  const AgentDefinitionId betaDef = addDefinitionWithAxis(
      world, "Beta", AttributeKind::kBravery, kNeutralAttributeValue);
  const CharacterId alpha = spawnWith(world, alphaDef, room, {2.0f, 5.0f});
  const CharacterId beta = spawnWith(world, betaDef, room, {8.0f, 5.0f});
  world.events().resolve(world);

  // Two holdings — the mirror's held half (primary first): kFollow toward
  // beta (the entity-targeted candidate whose relationship the chain
  // resolves) and kInvestigate (the risk-difference probe).
  ObjectiveId followId;
  ObjectiveId investigateId;
  REQUIRE(world.objectives().insertObjective(
              world, alpha, ObjectiveDefinition{ObjectiveType::kFollow},
              EntityTarget{EntityId(beta)}, ObjectiveSource::kPlayer, 0.5f,
              followId) == ObjectiveInsertResult::kInserted);
  REQUIRE(world.objectives().insertObjective(
              world, alpha, ObjectiveDefinition{ObjectiveType::kInvestigate},
              PointTarget{Vec2{1.0f, 2.0f}}, ObjectiveSource::kPlayer, 0.4f,
              investigateId) == ObjectiveInsertResult::kInserted);
  REQUIRE(followId.valid());
  REQUIRE(investigateId.valid());

  // Author a real relationship alpha → beta — the value the chain resolves
  // for the follow candidate.
  REQUIRE(applyRelationshipDelta(world, EntityId(alpha), EntityId(beta),
                                 RelationshipDimension::kTrust, 40) ==
          Status::kOk);

  // The manual expectations: the chain's context resolution, mirrored.
  // withAuthoredAttrs carries alpha's authored set AND the per-candidate
  // relationship resolution (what the chain must produce — SIM-037: the
  // affinity arithmetic reads towardTarget, so a set-level mirror under a
  // neutral relationship no longer reproduces the chain); withNeutralAttrs
  // is the un-resolved comparison (what the chain must NOT produce —
  // bravery 100 changes the risk raw).
  const ObjectiveCandidateSet set = collectObjectiveCandidates(world, alpha);
  REQUIRE(set.held.size() == 2);
  EvaluationContext resolved{fearFraction(world, alpha)};
  const AttributeSet *alphaAttributes = findAttributeSet(world, EntityId(alpha));
  REQUIRE(alphaAttributes != nullptr);
  resolved.attributes = *alphaAttributes;
  // The mirror of the chain's per-candidate loop (held slots first, then
  // generated production order): an EntityTarget's agent reads through
  // findRelationship exactly like relationshipTowardTarget does; every
  // other target payload stays neutral (the fail-safe miss is neutral).
  const auto mirrorScores = [&](const ObjectiveCandidateSet &s) {
    ObjectiveScoreSet mirrored;
    mirrored.held.reserve(s.held.size());
    mirrored.generated.reserve(s.generated.size());
    for (const ObjectiveEntry &entry : s.held) {
      EvaluationContext c = resolved;
      if (const EntityTarget *entity =
              std::get_if<EntityTarget>(&entry.instance.target)) {
        if (const Relationship *rel =
                findRelationship(world, alpha, entity->entity)) {
          c.towardTarget = *rel;
        }
      }
      mirrored.held.push_back(
          scoreObjective(entry, kDefaultEvaluationTerms, c));
    }
    for (const ObjectiveCandidate &candidate : s.generated) {
      EvaluationContext c = resolved;
      if (const EntityTarget *entity =
              std::get_if<EntityTarget>(&candidate.target)) {
        if (const Relationship *rel =
                findRelationship(world, alpha, entity->entity)) {
          c.towardTarget = *rel;
        }
      }
      mirrored.generated.push_back(
          scoreObjective(candidate, kDefaultEvaluationTerms, c));
    }
    return mirrored;
  };
  const ObjectiveScoreSet withAuthoredAttrs = mirrorScores(set);
  const ObjectiveScoreSet withNeutralAttrs = scoreObjectiveSet(
      set, kDefaultEvaluationTerms, EvaluationContext{fearFraction(world, alpha)});

  // The chain.
  const SelectionDiagnostics pipeline =
      runDecisionSelectionTraced(world, alpha);
  REQUIRE(pipeline.scores.size() ==
          withAuthoredAttrs.held.size() + withAuthoredAttrs.generated.size());
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);

  // (T12 mirror shape + T9 relationship arithmetic — SIM-037): the
  // chain's recorded scores equal the per-candidate mirror, across every
  // factor and both holdings, bit-for-bit — the chain's loop reproduces
  // the mirror exactly, and the authored relationship is now read (its
  // affinity pull modulates the follow candidate's benefit raw; the
  // point-targeted candidate stays neutral — pull 0, × 1.0f exactly).
  for (std::size_t i = 0; i < set.held.size(); ++i) {
    REQUIRE(bitsEqual(pipeline.scores[i].total,
                      withAuthoredAttrs.held[i].total));
    for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
      REQUIRE(bitsEqual(pipeline.scores[i].factors[f].raw,
                        withAuthoredAttrs.held[i].factors[f].raw));
      REQUIRE(bitsEqual(pipeline.scores[i].factors[f].weighted,
                        withAuthoredAttrs.held[i].factors[f].weighted));
    }
  }

  // (T11 observable resolution): the chain's risk raws differ from the
  // neutral-attribute scoring — alpha's authored bravery 100 rides the
  // context the chain resolved. (The follow candidate's target is an
  // agent, so its relationship resolves too — and, since SIM-037, it is
  // read.)
  bool riskMoved = false;
  for (std::size_t i = 0; i < set.held.size(); ++i) {
    if (!bitsEqual(pipeline.scores[i].factors[riskF].raw,
                   withNeutralAttrs.held[i].factors[riskF].raw)) {
      riskMoved = true;
    }
  }
  REQUIRE(riskMoved);

  // (T9 inverted — SIM-037 shipped the arithmetic): the authored
  // relationship is now read. Scoring the same set under the same
  // authored attributes but a neutral relationship (the set-level path —
  // every candidate neutral) moves the agent-targeted candidate's
  // benefit raw and leaves the point-targeted one bit-identical: the
  // inertness moved to the neutral case, where it is exact (pull 0).
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);
  const ObjectiveScoreSet neutralRelationship =
      scoreObjectiveSet(set, kDefaultEvaluationTerms, resolved);
  bool relationshipMoved = false;
  bool pointTargetUnmoved = false;
  for (std::size_t i = 0; i < set.held.size(); ++i) {
    const bool moved = !bitsEqual(withAuthoredAttrs.held[i].factors[benefitF].raw,
                                  neutralRelationship.held[i].factors[benefitF].raw);
    if (moved) {
      relationshipMoved = true;
    }
    // The point-targeted holding (kInvestigate — inserted second): its
    // relationship resolves neutral at both tiers, so the two scorings
    // must agree bit-for-bit there.
    if (set.held[i].instance.definition.type == ObjectiveType::kInvestigate) {
      pointTargetUnmoved = !moved;
    }
  }
  REQUIRE(relationshipMoved);
  REQUIRE(pointTargetUnmoved);
}

// ---------------------------------------------------------------------------
// T8 (determinism) — the two-world pin under scaled speeds
// ---------------------------------------------------------------------------

TEST_CASE("attribute-modifiers: the agility-scaled budget keeps the "
          "two-world determinism pin — same journal, bit-identical "
          "positions",
          "[attribute-modifiers]") {
  // One scenario runner: three agility bands, one route, eleven steps.
  // Returns the three final positions for bit-comparison across worlds.
  auto runScenario = [](std::uint64_t seed) {
    SimHarness harness(seed);
    WorldState &world = harness.world();
    const RoomId roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    const RoomId roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    harness.addSystem(updateMovement);

    const AgentDefinitionId fastDef =
        addDefinitionWithAxis(world, "Fast", AttributeKind::kAgility, 100);
    const AgentDefinitionId neutralDef =
        addDefinitionWithAxis(world, "Neutral", AttributeKind::kAgility, 50);
    const AgentDefinitionId slowDef =
        addDefinitionWithAxis(world, "Slow", AttributeKind::kAgility, 0);
    const CharacterId fast = spawnWith(world, fastDef, roomA, {5.0f, 5.0f});
    const CharacterId neutralWalker =
        spawnWith(world, neutralDef, roomA, {5.0f, 5.0f});
    const CharacterId slow = spawnWith(world, slowDef, roomA, {5.0f, 5.0f});
    world.events().resolve(world);

    std::vector<RoomId> path;
    std::vector<NavigationEdge> edges;
    REQUIRE(world.environment().findPath(roomA, roomB, path, edges) ==
            PathResult::kOk);
    REQUIRE(startMovement(world, fast, edges) == Status::kOk);
    REQUIRE(startMovement(world, neutralWalker, edges) == Status::kOk);
    REQUIRE(startMovement(world, slow, edges) == Status::kOk);
    REQUIRE(harness.runSteps(11) == Status::kOk);

    const auto positionOf = [&](CharacterId who) {
      const auto *character = findCharacter(world, who);
      REQUIRE(character != nullptr);
      return character->agent.position;
    };
    return std::array<Vec2, 3>{positionOf(fast), positionOf(neutralWalker),
                               positionOf(slow)};
  };

  // Two worlds, same seed, same journal: the per-agent speed reads are
  // pure functions of the authored definitions inside the token-ordered
  // loop, so the positions agree bit-for-bit (the movement suite's
  // determinism posture, extended under scaled speeds).
  const std::array<Vec2, 3> first = runScenario(kAttrModSeed);
  const std::array<Vec2, 3> second = runScenario(kAttrModSeed);
  for (std::size_t i = 0; i < 3; ++i) {
    REQUIRE(bitsEqual(first[i].x, second[i].x));
    REQUIRE(bitsEqual(first[i].y, second[i].y));
  }
}

} // namespace