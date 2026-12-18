// SIM-031: Personality definitions tests.
//
// Covers the ticket's acceptance criteria — personality is separate from
// attributes (T9: independent axes, no derivation), definitions are
// data-driven (T2/T8: authored, catalog-stored) and testable
// independently (this file, tag [personality]) — plus the design's
// validate-once posture (the signed -100..+100 range, all-or-nothing)
// and the evaluate helper's unit-conversion posture. Also pins the
// neutral-default backward compatibility the pre-SIM-031 construction
// sites rely on and the definition/runtime separation. See
// docs/proposals/sim-031-personality-definitions.md and
// docs/systems/personality.md.

#include "barricade/world/personality.hpp"

#include "barricade/world/character.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include <catch.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <vector>

using namespace barricade;

// The definition is a value type: trivially copyable (SIM-031 D5 — a
// plain authored value, no identity, no behaviour).
static_assert(std::is_trivially_copyable_v<PersonalityDefinition>);
static_assert(std::is_copy_constructible_v<PersonalityDefinition>);

// The four traits are exactly four, and the completeness machinery is
// compile-checked (the runtime pins live in T1).
static_assert(kPersonalityTraitCount == 4u);
static_assert(std::size(kAllPersonalityTraits) == kPersonalityTraitCount);

namespace {

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// CCW 10×10 square at the origin (the test_characters.cpp pattern).
std::vector<Vec2> roomARing() { return {{0, 0}, {10, 0}, {10, 10}, {0, 10}}; }

const Vec2 kInterior{5.0f, 5.0f}; ///< Centre of room A.

/// The seven distinct in-range attribute values used by the fixture, in
/// kAllAttributes order: 10, 20, …, 70 (the test_attributes.cpp values).
std::array<AttributeValue, kAttributeCount> distinctAttributes() {
  std::array<AttributeValue, kAttributeCount> values{};
  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    values[i] = static_cast<AttributeValue>(10 * (i + 1));
  }
  return values;
}

/// The four distinct in-range tendencies used by the round-trip and
/// separation tests, in kAllPersonalityTraits order: +60, -20, +40, -70 —
/// distinct and mixed-sign, so the signed scale is exercised end to end.
std::array<PersonalityTendency, kPersonalityTraitCount> distinctTendencies() {
  return {60, -20, 40, -70};
}

/// Build a validated set or fail the test.
AttributeSet makeSet(const std::array<AttributeValue, kAttributeCount>
                         &values) {
  auto set = AttributeSet::tryCreate(values);
  REQUIRE(set.has_value());
  return *set;
}

/// Build a validated definition or fail the test.
PersonalityDefinition
makePersonality(const std::array<PersonalityTendency, kPersonalityTraitCount>
                    &tendencies) {
  auto definition = PersonalityDefinition::tryCreate(tendencies);
  REQUIRE(definition.has_value());
  return *definition;
}

/// A world with one room (A) and one definition carrying the distinct
/// authored content ("Hero": attributes 10, 20, …, 70; tendencies
/// +60, -20, +40, -70).
struct Fixture {
  WorldState world;
  RoomId roomA;
  AgentDefinitionId hero;

  Fixture() {
    auto room = RoomDefinition::tryCreate("A", roomARing());
    REQUIRE(room.has_value());
    REQUIRE(world.blueprint().addRoom(std::move(*room), roomA) == Status::kOk);

    const AttributeSet set = makeSet(distinctAttributes());
    const PersonalityDefinition personality = makePersonality(distinctTendencies());
    REQUIRE(world.catalog().add(
                CharacterDefinition{"Hero",
                                    CharacterProperties{set, personality}},
                hero) == Status::kOk);
  }
};

} // namespace

// ---------------------------------------------------------------------------
// T1 — Completeness (AC: "Define data-driven traits")
// ---------------------------------------------------------------------------

TEST_CASE("PersonalityTraitKind: exactly four traits, all listed in order",
          "[personality]") {
  // Compile-time half: kPersonalityTraitCount == 4 and the size
  // static_asserts above. Runtime half: every listed trait occupies a
  // distinct index below kPersonalityTraitCount, and the array matches
  // declaration order.
  REQUIRE(kPersonalityTraitCount == 4u);
  REQUIRE(std::size(kAllPersonalityTraits) == 4u);

  bool seen[4] = {false, false, false, false};
  for (std::size_t i = 0; i < kPersonalityTraitCount; ++i) {
    const std::size_t index =
        static_cast<std::size_t>(kAllPersonalityTraits[i]);
    REQUIRE(index < kPersonalityTraitCount);
    REQUIRE_FALSE(seen[index]); // distinct
    seen[index] = true;
    // Declaration order: the i-th listed trait is the i-th enum value.
    REQUIRE(index == i);
  }
  for (bool flag : seen) {
    REQUIRE(flag); // total
  }

  // The four names are the ticket's four, individually addressable.
  (void)PersonalityTraitKind::kRiskPreference;
  (void)PersonalityTraitKind::kSociability;
  (void)PersonalityTraitKind::kCaution;
  (void)PersonalityTraitKind::kEmotionalStability;
}

// ---------------------------------------------------------------------------
// T2 — Round-trip: authored tendencies come back out per trait
// ---------------------------------------------------------------------------

TEST_CASE("PersonalityDefinition: tryCreate/get round-trip distinct values",
          "[personality]") {
  const std::array<PersonalityTendency, kPersonalityTraitCount> values =
      distinctTendencies();
  const PersonalityDefinition definition = makePersonality(values);

  for (std::size_t i = 0; i < kPersonalityTraitCount; ++i) {
    REQUIRE(definition.get(kAllPersonalityTraits[i]) == values[i]);
  }

  // Value comparison: one differing tendency distinguishes the sets.
  std::array<PersonalityTendency, kPersonalityTraitCount> perturbed = values;
  perturbed[1] += 1; // -20 -> -19, still valid
  const PersonalityDefinition other = makePersonality(perturbed);
  REQUIRE(definition != other);
  REQUIRE(definition == definition);
}

// ---------------------------------------------------------------------------
// T3 — Validation boundaries, per trait (D2: validate-once)
// ---------------------------------------------------------------------------

TEST_CASE("PersonalityDefinition: tryCreate validates the -100..+100 range "
          "per trait",
          "[personality]") {
  // The battery iterates kAllPersonalityTraits, so an added trait is
  // covered automatically (SIM-031 D5).
  for (const PersonalityTraitKind trait : kAllPersonalityTraits) {
    const std::size_t index = static_cast<std::size_t>(trait);
    CAPTURE(static_cast<int>(trait));

    SECTION("bounds are inclusive, neutral accepted") {
      auto atMin = distinctTendencies();
      atMin[index] = kMinPersonalityTendency;
      REQUIRE(PersonalityDefinition::tryCreate(atMin).has_value());

      auto atMax = distinctTendencies();
      atMax[index] = kMaxPersonalityTendency;
      REQUIRE(PersonalityDefinition::tryCreate(atMax).has_value());

      auto atNeutral = distinctTendencies();
      atNeutral[index] = kNeutralPersonalityTendency;
      REQUIRE(PersonalityDefinition::tryCreate(atNeutral).has_value());
    }

    SECTION("one below / one above are rejected") {
      auto below = distinctTendencies();
      below[index] = kMinPersonalityTendency - 1;
      REQUIRE_FALSE(PersonalityDefinition::tryCreate(below).has_value());

      auto above = distinctTendencies();
      above[index] = kMaxPersonalityTendency + 1;
      REQUIRE_FALSE(PersonalityDefinition::tryCreate(above).has_value());
    }

    SECTION("wildly out of range are rejected") {
      auto negative = distinctTendencies();
      negative[index] = std::numeric_limits<PersonalityTendency>::min();
      REQUIRE_FALSE(PersonalityDefinition::tryCreate(negative).has_value());

      auto huge = distinctTendencies();
      huge[index] = std::numeric_limits<PersonalityTendency>::max();
      REQUIRE_FALSE(PersonalityDefinition::tryCreate(huge).has_value());
    }
  }
}

// ---------------------------------------------------------------------------
// T4 — All-or-nothing construction; neutral agreement
// ---------------------------------------------------------------------------

TEST_CASE("PersonalityDefinition: one bad value rejects the whole set",
          "[personality]") {
  std::array<PersonalityTendency, kPersonalityTraitCount> values =
      distinctTendencies();
  values[2] = kMaxPersonalityTendency + 1;
  REQUIRE_FALSE(PersonalityDefinition::tryCreate(values).has_value());

  // Repairing the single bad value constructs the definition.
  values[2] = distinctTendencies()[2];
  REQUIRE(PersonalityDefinition::tryCreate(values).has_value());

  // The neutral fill is exactly what neutral() produces.
  std::array<PersonalityTendency, kPersonalityTraitCount> allNeutral;
  allNeutral.fill(kNeutralPersonalityTendency);
  REQUIRE(PersonalityDefinition::tryCreate(allNeutral) ==
          PersonalityDefinition::neutral());
}

// ---------------------------------------------------------------------------
// T5 — The fraction rule: unit conversion, total and monotone over the
// domain ("probabilistic or evaluative" influence is the consumers'
// arithmetic, not this helper's — SIM-031 proposal §3.7)
// ---------------------------------------------------------------------------

TEST_CASE("tendencyFraction: -100..+100 maps linearly into [-1, 1]",
          "[personality]") {
  // Endpoints and interior linearity points (the SIM-030 review's OBS-B
  // lesson: a kinked mapping would pass endpoint-only checks).
  REQUIRE(tendencyFraction(kMinPersonalityTendency) == -1.0f);
  REQUIRE(tendencyFraction(-50) == -0.5f);
  REQUIRE(tendencyFraction(kNeutralPersonalityTendency) == 0.0f);
  REQUIRE(tendencyFraction(25) == 0.25f);
  REQUIRE(tendencyFraction(kMaxPersonalityTendency) == 1.0f);

  float previous = -2.0f;
  for (PersonalityTendency tendency = kMinPersonalityTendency;
       tendency <= kMaxPersonalityTendency; ++tendency) {
    const float fraction = tendencyFraction(tendency);
    CAPTURE(tendency);
    REQUIRE(fraction >= -1.0f);
    REQUIRE(fraction <= 1.0f);
    REQUIRE(fraction >= previous); // monotone non-decreasing
    previous = fraction;
  }

  // Sign-preserving: the sign carries the direction, unmolested.
  REQUIRE(tendencyFraction(-1) < 0.0f);
  REQUIRE(tendencyFraction(1) > 0.0f);
}

// ---------------------------------------------------------------------------
// T6 — The access chain: resolution
// ---------------------------------------------------------------------------

TEST_CASE("findPersonalityDefinition: resolves a live character's definition "
          "personality",
          "[personality]") {
  Fixture fx;
  CharacterId id;
  REQUIRE(spawnCharacter(fx.world, fx.hero, fx.roomA, kInterior, id) ==
          Status::kOk);

  // CharacterId converts implicitly to EntityId (SIM-001 upcast); the
  // resolution chain reaches the definition's authored personality.
  const PersonalityDefinition *personality =
      findPersonalityDefinition(fx.world, id);
  REQUIRE(personality != nullptr);
  REQUIRE(*personality == makePersonality(distinctTendencies()));

  const PersonalityDefinition *again = findPersonalityDefinition(fx.world, id);
  REQUIRE(again == personality); // the catalog's value, not a copy
}

// ---------------------------------------------------------------------------
// T7 — The access chain: the fail-safe battery
// ---------------------------------------------------------------------------

TEST_CASE("findPersonalityDefinition: invalid, stale and foreign tokens "
          "answer null",
          "[personality]") {
  Fixture fx;
  CharacterId id;
  REQUIRE(spawnCharacter(fx.world, fx.hero, fx.roomA, kInterior, id) ==
          Status::kOk);

  SECTION("default and sentinel ids") {
    REQUIRE(findPersonalityDefinition(fx.world, EntityId()) == nullptr);
    REQUIRE(findPersonalityDefinition(
        fx.world, EntityId(EntityId::kInvalidRaw)) == nullptr);
  }

  SECTION("never-issued and garbage tokens") {
    REQUIRE(findPersonalityDefinition(fx.world, EntityId(4242)) == nullptr);
    REQUIRE(findPersonalityDefinition(
        fx.world,
        EntityId(std::numeric_limits<std::uint64_t>::max() - 1)) == nullptr);
  }

  SECTION("live entity without a CharacterState") {
    // A bare entity (no components) is live but carries no character
    // state: the chain stops at the component check.
    const EntityId bare = fx.world.entities().create();
    REQUIRE(fx.world.entities().valid(bare));
    REQUIRE(findPersonalityDefinition(fx.world, bare) == nullptr);
  }

  SECTION("stale token after destroy") {
    REQUIRE(fx.world.entities().destroy(id) == Status::kOk);
    REQUIRE(findPersonalityDefinition(fx.world, id) == nullptr);
  }

  SECTION("tokens from another world") {
    // Liveness is per-registry: world B answers null for A's token even
    // where the raw value aliases a live entity there (the component
    // check keeps the answer null — the test_characters.cpp posture).
    Fixture other;
    const EntityId aliased = other.world.entities().create();
    REQUIRE(aliased.raw() == id.raw());
    REQUIRE(other.world.entities().valid(id)); // live — in B's registry
    REQUIRE(findPersonalityDefinition(other.world, id) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// T8 — Definition/runtime separation (D1)
// ---------------------------------------------------------------------------

TEST_CASE("Personality lives in the definition; runtime state copies none",
          "[personality]") {
  Fixture fx;
  CharacterId first;
  CharacterId second;
  REQUIRE(spawnCharacter(fx.world, fx.hero, fx.roomA, kInterior, first) ==
          Status::kOk);
  REQUIRE(spawnCharacter(fx.world, fx.hero, fx.roomA, kInterior, second) ==
          Status::kOk);

  // Two characters from one definition resolve to the same catalog value:
  // one personality, shared by value at query time — no per-instance copy
  // exists. This pointer identity is the machine-checkable pin; the
  // type-shape assert below pins only the definition field's type (it
  // cannot pin the absence of future members — the SIM-030 review's
  // MINOR-1 lesson).
  const PersonalityDefinition *setA = findPersonalityDefinition(fx.world, first);
  const PersonalityDefinition *setB = findPersonalityDefinition(fx.world, second);
  REQUIRE(setA != nullptr);
  REQUIRE(setB != nullptr);
  REQUIRE(setA == setB); // the identical catalog object
  REQUIRE(*setA == *setB);

  const CharacterState *state = findCharacter(fx.world, first);
  REQUIRE(state != nullptr);
  REQUIRE(state->definition == fx.hero);
  static_assert(std::is_same_v<decltype(state->definition), AgentDefinitionId>);
}

// ---------------------------------------------------------------------------
// T9 — Non-conflation: traits and attributes are independent axes (the
// ticket's directive; SIM-031 proposal §3.5)
// ---------------------------------------------------------------------------

TEST_CASE("A brave character can be reckless; a timid one careful — the axes "
          "are independent",
          "[personality]") {
  // The two quadrants a bravery-derived caution would delete
  // (SIM-031 proposal §3.5): the hothead (high bravery, low caution) and
  // the anxious safe-hand (low bravery, high caution). Both author and
  // read back exactly as authored — nothing derives one axis from the
  // other.
  Fixture fx;

  auto attributesWithBravery = [](AttributeValue bravery) {
    std::array<AttributeValue, kAttributeCount> values;
    values.fill(kNeutralAttributeValue);
    values[static_cast<std::size_t>(AttributeKind::kBravery)] = bravery;
    return values;
  };
  auto tendenciesWith =
      [](PersonalityTendency risk, PersonalityTendency caution) {
        std::array<PersonalityTendency, kPersonalityTraitCount> values{};
        values[static_cast<std::size_t>(
            PersonalityTraitKind::kRiskPreference)] = risk;
        values[static_cast<std::size_t>(PersonalityTraitKind::kCaution)] =
            caution;
        return values;
      };

  AgentDefinitionId hotheadDef;
  REQUIRE(fx.world.catalog().add(
              CharacterDefinition{
                  "Hothead",
                  CharacterProperties{makeSet(attributesWithBravery(90)),
                                      makePersonality(tendenciesWith(80, -70))}},
              hotheadDef) == Status::kOk);
  AgentDefinitionId anxiousDef;
  REQUIRE(fx.world.catalog().add(
              CharacterDefinition{
                  "Anxious",
                  CharacterProperties{makeSet(attributesWithBravery(10)),
                                      makePersonality(tendenciesWith(-80, 70))}},
              anxiousDef) == Status::kOk);

  CharacterId hothead;
  REQUIRE(spawnCharacter(fx.world, hotheadDef, fx.roomA, kInterior, hothead) ==
          Status::kOk);
  CharacterId anxious;
  REQUIRE(spawnCharacter(fx.world, anxiousDef, fx.roomA, kInterior, anxious) ==
          Status::kOk);

  const AttributeSet *hotheadAttributes = findAttributeSet(fx.world, hothead);
  const PersonalityDefinition *hotheadPersonality =
      findPersonalityDefinition(fx.world, hothead);
  const AttributeSet *anxiousAttributes = findAttributeSet(fx.world, anxious);
  const PersonalityDefinition *anxiousPersonality =
      findPersonalityDefinition(fx.world, anxious);
  REQUIRE(hotheadAttributes != nullptr);
  REQUIRE(hotheadPersonality != nullptr);
  REQUIRE(anxiousAttributes != nullptr);
  REQUIRE(anxiousPersonality != nullptr);

  // High bravery coexists with low caution; low bravery coexists with
  // high caution — each axis reads back exactly as authored.
  REQUIRE(hotheadAttributes->get(AttributeKind::kBravery) == 90);
  REQUIRE(hotheadPersonality->get(PersonalityTraitKind::kRiskPreference) == 80);
  REQUIRE(hotheadPersonality->get(PersonalityTraitKind::kCaution) == -70);
  REQUIRE(anxiousAttributes->get(AttributeKind::kBravery) == 10);
  REQUIRE(anxiousPersonality->get(PersonalityTraitKind::kRiskPreference) == -80);
  REQUIRE(anxiousPersonality->get(PersonalityTraitKind::kCaution) == 70);
}

// ---------------------------------------------------------------------------
// T10 — Neutral default / backward compatibility / triviality (SIM-031
// D3/D6/D9, §3.9)
// ---------------------------------------------------------------------------

TEST_CASE("CharacterProperties{} carries the neutral personality",
          "[personality]") {
  // neutral() is all-0 and valid.
  const PersonalityDefinition neutral = PersonalityDefinition::neutral();
  for (const PersonalityTraitKind trait : kAllPersonalityTraits) {
    REQUIRE(neutral.get(trait) == kNeutralPersonalityTendency);
  }
  REQUIRE(neutral == PersonalityDefinition::tryCreate(
                          [] {
                            std::array<PersonalityTendency,
                                       kPersonalityTraitCount>
                                a;
                            a.fill(kNeutralPersonalityTendency);
                            return a;
                          }())
                      .value());

  // The unauthored path the pre-SIM-031 construction sites use: the
  // member default makes every existing construction shape keep working
  // and mean "average capability, no leaning".
  const CharacterProperties properties;
  REQUIRE(properties.personality == neutral);
  REQUIRE(properties.attributes == AttributeSet::neutral());

  // Both pre-SIM-030 construction shapes keep compiling: the aggregate
  // with an omitted second member, and the explicit empty-properties form.
  AgentCatalog catalog;
  AgentDefinitionId first;
  REQUIRE(catalog.add(CharacterDefinition{"Guard", {}}, first) == Status::kOk);
  AgentDefinitionId second;
  REQUIRE(catalog.add(CharacterDefinition{"Thug", CharacterProperties{}},
                      second) == Status::kOk);
  const CharacterDefinition *def = catalog.get<CharacterDefinition>(first);
  REQUIRE(def != nullptr);
  REQUIRE(def->properties.personality == neutral);
  REQUIRE(def->properties.attributes == AttributeSet::neutral());
  const CharacterDefinition *other = catalog.get<CharacterDefinition>(second);
  REQUIRE(other != nullptr);
  REQUIRE(other->properties.personality == neutral);
  REQUIRE(other->properties.attributes == AttributeSet::neutral());

  // Compile-time construction and comparison: a constexpr variable of the
  // type pins literal-type-ness (a non-literal type cannot have one); the
  // validate-once factories are constexpr end to end.
  static constexpr auto kLeaning = PersonalityDefinition::tryCreate([] {
    std::array<PersonalityTendency, kPersonalityTraitCount> a;
    a.fill(kNeutralPersonalityTendency);
    a[static_cast<std::size_t>(PersonalityTraitKind::kCaution)] =
        kMaxPersonalityTendency;
    return a;
  }());
  static_assert(kLeaning.has_value());
  static_assert(kLeaning->get(PersonalityTraitKind::kCaution) ==
                kMaxPersonalityTendency);
  static_assert(PersonalityDefinition::neutral() ==
                PersonalityDefinition::neutral());

  // Determinism: identical authored values produce equal definitions; the
  // scale constants are the single source of the range.
  const PersonalityDefinition firstAuthored = makePersonality(distinctTendencies());
  const PersonalityDefinition secondAuthored =
      makePersonality(distinctTendencies());
  REQUIRE(firstAuthored == secondAuthored);

  REQUIRE(kMinPersonalityTendency == -100);
  REQUIRE(kMaxPersonalityTendency == 100);
  REQUIRE(kNeutralPersonalityTendency == 0);
}