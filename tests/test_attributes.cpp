// SIM-030: Character attributes tests.
//
// Covers the ticket's acceptance criteria: all seven attributes are
// represented, values are validated (the 0--100 range, all-or-nothing),
// systems query attributes through the centralised access path without
// duplicating calculation rules, and attributes stay separate from
// runtime state. Also pins the evaluate helper's unit-conversion posture
// and the neutral-default backward compatibility the pre-SIM-030
// construction sites rely on. See
// docs/proposals/sim-030-character-attributes.md and
// docs/systems/attributes.md.

#include "barricade/world/attribute.hpp"

#include "barricade/world/character.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include <catch.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

using namespace barricade;

// The set is a value type: trivially copyable (SIM-030 D5 — a plain
// authored value, no identity, no behaviour).
static_assert(std::is_trivially_copyable_v<AttributeSet>);
static_assert(std::is_copy_constructible_v<AttributeSet>);

// The seven kinds are exactly seven, and the completeness machinery is
// compile-checked (the runtime pins live in T1).
static_assert(kAttributeCount == 7u);
static_assert(std::size(kAllAttributes) == kAttributeCount);

namespace {

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// CCW 10×10 square at the origin (the test_characters.cpp pattern).
std::vector<Vec2> roomARing() { return {{0, 0}, {10, 0}, {10, 10}, {0, 10}}; }

const Vec2 kInterior{5.0f, 5.0f}; ///< Centre of room A.

/// The seven distinct in-range values used by the round-trip and
/// separation tests, in kAllAttributes order: 10, 20, …, 70.
std::array<AttributeValue, kAttributeCount> distinctValues() {
  std::array<AttributeValue, kAttributeCount> values{};
  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    values[i] = static_cast<AttributeValue>(10 * (i + 1));
  }
  return values;
}

/// Build a validated set or fail the test.
AttributeSet makeSet(const std::array<AttributeValue, kAttributeCount>
                         &values) {
  auto set = AttributeSet::tryCreate(values);
  REQUIRE(set.has_value());
  return *set;
}

/// A world with one room (A) and one definition carrying the distinct
/// authored set ("Hero": 10, 20, …, 70).
struct Fixture {
  WorldState world;
  RoomId roomA;
  AgentDefinitionId hero;

  Fixture() {
    auto room = RoomDefinition::tryCreate("A", roomARing());
    REQUIRE(room.has_value());
    REQUIRE(world.blueprint().addRoom(std::move(*room), roomA) == Status::kOk);

    const AttributeSet set = makeSet(distinctValues());
    REQUIRE(world.catalog().add(
                CharacterDefinition{"Hero",
                                    CharacterProperties{set}},
                hero) == Status::kOk);
  }
};

} // namespace

// ---------------------------------------------------------------------------
// T1 — Completeness (AC1: "All seven attributes are represented")
// ---------------------------------------------------------------------------

TEST_CASE("AttributeKind: exactly seven kinds, all listed in order",
          "[attribute]") {
  // Compile-time half: kAttributeCount == 7 and the size static_asserts
  // above. Runtime half: every listed kind occupies a distinct index
  // below kAttributeCount, and the array matches declaration order.
  REQUIRE(kAttributeCount == 7u);
  REQUIRE(std::size(kAllAttributes) == 7u);

  bool seen[7] = {false, false, false, false, false, false, false};
  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    const std::size_t index = static_cast<std::size_t>(kAllAttributes[i]);
    REQUIRE(index < kAttributeCount);
    REQUIRE_FALSE(seen[index]); // distinct
    seen[index] = true;
    // Declaration order: the i-th listed kind is the i-th enum value.
    REQUIRE(index == i);
  }
  for (bool flag : seen) {
    REQUIRE(flag); // total
  }

  // The seven names are the ticket's seven, individually addressable.
  (void)AttributeKind::kBravery;
  (void)AttributeKind::kIntelligence;
  (void)AttributeKind::kAwareness;
  (void)AttributeKind::kStrength;
  (void)AttributeKind::kAgility;
  (void)AttributeKind::kStealth;
  (void)AttributeKind::kLeadership;
}

// ---------------------------------------------------------------------------
// T2 — Round-trip: authored values come back out per kind
// ---------------------------------------------------------------------------

TEST_CASE("AttributeSet: tryCreate/get round-trip distinct values",
          "[attribute]") {
  const std::array<AttributeValue, kAttributeCount> values = distinctValues();
  const AttributeSet set = makeSet(values);

  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    REQUIRE(set.get(kAllAttributes[i]) == values[i]);
  }

  // Value comparison: one differing value distinguishes the sets.
  std::array<AttributeValue, kAttributeCount> perturbed = values;
  perturbed[0] += 1;
  const AttributeSet other = makeSet(perturbed);
  REQUIRE(set != other);
  REQUIRE(set == set);
}

// ---------------------------------------------------------------------------
// T3 — Validation boundaries, per kind (AC3: "Attribute values are
// validated")
// ---------------------------------------------------------------------------

TEST_CASE("AttributeSet: tryCreate validates the 0--100 range per kind",
          "[attribute]") {
  // The battery iterates kAllAttributes, so an added kind is covered
  // automatically (SIM-030 D5).
  for (const AttributeKind kind : kAllAttributes) {
    const std::size_t index = static_cast<std::size_t>(kind);
    CAPTURE(static_cast<int>(kind));

    SECTION("bounds are inclusive") {
      auto atMin = distinctValues();
      atMin[index] = kMinAttributeValue;
      REQUIRE(AttributeSet::tryCreate(atMin).has_value());

      auto atMax = distinctValues();
      atMax[index] = kMaxAttributeValue;
      REQUIRE(AttributeSet::tryCreate(atMax).has_value());
    }

    SECTION("one below / one above are rejected") {
      auto below = distinctValues();
      below[index] = kMinAttributeValue - 1;
      REQUIRE_FALSE(AttributeSet::tryCreate(below).has_value());

      auto above = distinctValues();
      above[index] = kMaxAttributeValue + 1;
      REQUIRE_FALSE(AttributeSet::tryCreate(above).has_value());
    }

    SECTION("wildly out of range are rejected") {
      auto negative = distinctValues();
      negative[index] = std::numeric_limits<AttributeValue>::min();
      REQUIRE_FALSE(AttributeSet::tryCreate(negative).has_value());

      auto huge = distinctValues();
      huge[index] = std::numeric_limits<AttributeValue>::max();
      REQUIRE_FALSE(AttributeSet::tryCreate(huge).has_value());
    }
  }
}

// ---------------------------------------------------------------------------
// T4 — All-or-nothing construction; neutral agreement
// ---------------------------------------------------------------------------

TEST_CASE("AttributeSet: one bad value rejects the whole set", "[attribute]") {
  std::array<AttributeValue, kAttributeCount> values = distinctValues();
  values[3] = kMaxAttributeValue + 1;
  REQUIRE_FALSE(AttributeSet::tryCreate(values).has_value());

  // Repairing the single bad value constructs the set.
  values[3] = distinctValues()[3];
  REQUIRE(AttributeSet::tryCreate(values).has_value());

  // The neutral fill is exactly what neutral() produces.
  std::array<AttributeValue, kAttributeCount> allNeutral;
  allNeutral.fill(kNeutralAttributeValue);
  REQUIRE(AttributeSet::tryCreate(allNeutral) == AttributeSet::neutral());
}

// ---------------------------------------------------------------------------
// T5 — The fraction rule: unit conversion, total and monotone over the
// domain ("relative capabilities, not direct probabilities")
// ---------------------------------------------------------------------------

TEST_CASE("attributeFraction: 0--100 maps linearly into [0, 1]",
          "[attribute]") {
  REQUIRE(attributeFraction(kMinAttributeValue) == 0.0f);
  REQUIRE(attributeFraction(kNeutralAttributeValue) == 0.5f);
  REQUIRE(attributeFraction(kMaxAttributeValue) == 1.0f);

  float previous = -1.0f;
  for (AttributeValue value = kMinAttributeValue;
       value <= kMaxAttributeValue; ++value) {
    const float fraction = attributeFraction(value);
    CAPTURE(value);
    REQUIRE(fraction >= 0.0f);
    REQUIRE(fraction <= 1.0f);
    REQUIRE(fraction >= previous); // monotone non-decreasing
    previous = fraction;
  }
}

// ---------------------------------------------------------------------------
// T6 — The access chain (AC4: "Systems can query attributes without
// duplicating calculation rules")
// ---------------------------------------------------------------------------

TEST_CASE("findAttributeSet: resolves a live character's definition set",
          "[attribute]") {
  Fixture fx;
  CharacterId id;
  REQUIRE(spawnCharacter(fx.world, fx.hero, fx.roomA, kInterior, id) ==
          Status::kOk);

  // CharacterId converts implicitly to EntityId (SIM-001 upcast); the
  // resolution chain reaches the definition's authored set.
  const AttributeSet *set = findAttributeSet(fx.world, id);
  REQUIRE(set != nullptr);
  REQUIRE(*set == makeSet(distinctValues()));

  const AttributeSet *viaCharacter = findAttributeSet(fx.world, id);
  REQUIRE(viaCharacter == set); // the catalog's value, not a copy
}

TEST_CASE("findAttributeSet: invalid, stale and foreign tokens answer null",
          "[attribute]") {
  Fixture fx;
  CharacterId id;
  REQUIRE(spawnCharacter(fx.world, fx.hero, fx.roomA, kInterior, id) ==
          Status::kOk);

  SECTION("default and sentinel ids") {
    REQUIRE(findAttributeSet(fx.world, EntityId()) == nullptr);
    REQUIRE(findAttributeSet(fx.world,
                             EntityId(EntityId::kInvalidRaw)) == nullptr);
  }

  SECTION("never-issued and garbage tokens") {
    REQUIRE(findAttributeSet(fx.world, EntityId(4242)) == nullptr);
    REQUIRE(findAttributeSet(
        fx.world,
        EntityId(std::numeric_limits<std::uint64_t>::max() - 1)) == nullptr);
  }

  SECTION("live entity without a CharacterState") {
    // A bare entity (no components) is live but carries no character
    // state: the chain stops at the component check.
    const EntityId bare = fx.world.entities().create();
    REQUIRE(fx.world.entities().valid(bare));
    REQUIRE(findAttributeSet(fx.world, bare) == nullptr);
  }

  SECTION("stale token after destroy") {
    REQUIRE(fx.world.entities().destroy(id) == Status::kOk);
    REQUIRE(findAttributeSet(fx.world, id) == nullptr);
  }

  SECTION("tokens from another world") {
    // Liveness is per-registry: world B answers null for A's token even
    // where the raw value aliases a live entity there (the component
    // check keeps the answer null — the test_characters.cpp posture).
    Fixture other;
    const EntityId aliased = other.world.entities().create();
    REQUIRE(aliased.raw() == id.raw());
    REQUIRE(other.world.entities().valid(id)); // live — in B's registry
    REQUIRE(findAttributeSet(other.world, id) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// T7 — Definition/runtime separation (ticket bullet 5)
// ---------------------------------------------------------------------------

TEST_CASE("Attributes live in the definition; runtime state copies none",
          "[attribute]") {
  Fixture fx;
  CharacterId first;
  CharacterId second;
  REQUIRE(spawnCharacter(fx.world, fx.hero, fx.roomA, kInterior, first) ==
          Status::kOk);
  REQUIRE(spawnCharacter(fx.world, fx.hero, fx.roomA, kInterior, second) ==
          Status::kOk);

  // Two characters from one definition resolve to the same catalog value:
  // one set, shared by value at query time — no per-instance copy exists.
  const AttributeSet *setA = findAttributeSet(fx.world, first);
  const AttributeSet *setB = findAttributeSet(fx.world, second);
  REQUIRE(setA != nullptr);
  REQUIRE(setB != nullptr);
  REQUIRE(setA == setB); // the identical catalog object
  REQUIRE(*setA == *setB);

  // The runtime state carries the definition reference only: no attribute
  // data is stored on the entity (structural — CharacterState is
  // {definition id, AgentState}; pinned by the type's shape).
  const CharacterState *state = findCharacter(fx.world, first);
  REQUIRE(state != nullptr);
  REQUIRE(state->definition == fx.hero);
  static_assert(std::is_same_v<decltype(state->definition), AgentDefinitionId>);
}

// ---------------------------------------------------------------------------
// T8 — Neutral default / backward compatibility (SIM-030 D3)
// ---------------------------------------------------------------------------

TEST_CASE("CharacterProperties{} carries the neutral set", "[attribute]") {
  // neutral() is all-50 and valid.
  const AttributeSet neutral = AttributeSet::neutral();
  for (const AttributeKind kind : kAllAttributes) {
    REQUIRE(neutral.get(kind) == kNeutralAttributeValue);
  }
  REQUIRE(neutral == AttributeSet::tryCreate(
                        [] {
                          std::array<AttributeValue, kAttributeCount> a;
                          a.fill(kNeutralAttributeValue);
                          return a;
                        }())
                      .value());

  // The unauthored path the pre-SIM-030 construction sites use: the
  // member default makes every existing construction shape keep working
  // and mean "an average character".
  const CharacterProperties properties;
  REQUIRE(properties.attributes == neutral);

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
  REQUIRE(def->properties.attributes == neutral);
  const CharacterDefinition *other = catalog.get<CharacterDefinition>(second);
  REQUIRE(other != nullptr);
  REQUIRE(other->properties.attributes == neutral);
}

// ---------------------------------------------------------------------------
// T9 — Triviality and determinism (SIM-030 D4/D5, §3.8)
// ---------------------------------------------------------------------------

TEST_CASE("AttributeSet: constexpr-constructible and deterministic",
          "[attribute]") {
  // Compile-time construction and comparison: authored sets can be
  // constexpr data (the inline-constexpr constant style of the house).
  static constexpr auto kHero = AttributeSet::tryCreate([] {
    std::array<AttributeValue, kAttributeCount> a;
    a.fill(kNeutralAttributeValue);
    a[static_cast<std::size_t>(AttributeKind::kBravery)] =
        kMaxAttributeValue;
    return a;
  }());
  static_assert(kHero.has_value());
  static_assert(kHero->get(AttributeKind::kBravery) == kMaxAttributeValue);
  static_assert(AttributeSet::neutral() == AttributeSet::neutral());

  // Determinism: identical authored values produce equal sets; the scale
  // constants are the single source of the range.
  const AttributeSet first = makeSet(distinctValues());
  const AttributeSet second = makeSet(distinctValues());
  REQUIRE(first == second);

  REQUIRE(kMinAttributeValue == 0);
  REQUIRE(kMaxAttributeValue == 100);
  REQUIRE(kNeutralAttributeValue == 50);
}