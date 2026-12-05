// SIM-001: Unit tests for core identifiers and types.
//
// Covers the acceptance criteria: validity, comparison, hashing and
// conversion behaviour, including compile-time guarantees that ids from one
// domain cannot be mixed with another. See
// docs/proposals/sim-001-core-types.md §6 for the criterion mapping.

#include "barricade/core/direction.hpp"
#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/time.hpp"
#include "barricade/core/vec2.hpp"

#include <catch.hpp>

#include <chrono>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

using namespace barricade;

// ---------------------------------------------------------------------------
// Identifiers: validity
// ---------------------------------------------------------------------------

TEST_CASE("Ids: default-constructed ids are invalid", "[ids]") {
  EntityId id;
  REQUIRE_FALSE(id.valid());
  REQUIRE_FALSE(static_cast<bool>(id));
  REQUIRE(id.raw() == EntityId::kInvalidRaw);

  // invalidId() matches default construction.
  REQUIRE(invalidId<CharacterId>() == CharacterId());
  REQUIRE_FALSE(invalidId<RoomId>().valid());
}

TEST_CASE("Ids: sentinel is the all-ones bit pattern", "[ids]") {
  REQUIRE(EntityId::kInvalidRaw == std::numeric_limits<std::uint64_t>::max());
}

TEST_CASE("Ids: raw values round-trip through explicit construction", "[ids]") {
  EntityId id(42u);
  REQUIRE(id.valid());
  REQUIRE(id.raw() == 42u);

  // Constructing from the sentinel yields an invalid id.
  EntityId sentinel(EntityId::kInvalidRaw);
  REQUIRE_FALSE(sentinel.valid());

  // Zero is a valid raw value (only the sentinel is invalid).
  REQUIRE(EntityId(0u).valid());
}

// ---------------------------------------------------------------------------
// Identifiers: comparison
// ---------------------------------------------------------------------------

TEST_CASE("Ids: equality and ordering", "[ids]") {
  REQUIRE(EntityId(1u) == EntityId(1u));
  REQUIRE(EntityId(1u) != EntityId(2u));
  REQUIRE(EntityId(0u) < EntityId(1u));
  REQUIRE_FALSE(EntityId(2u) < EntityId(1u));
  REQUIRE(EntityId(1u) < EntityId(2u));

  // Invalid ids order like any other id (the sentinel is the max value).
  REQUIRE(EntityId(100u) < EntityId());
  REQUIRE_FALSE(EntityId() < EntityId(100u));
}

// ---------------------------------------------------------------------------
// Identifiers: hashing
// ---------------------------------------------------------------------------

TEST_CASE("Ids: hashing supports std containers", "[ids]") {
  std::unordered_set<EntityId> set;
  set.insert(EntityId(1u));
  set.insert(EntityId(2u));
  set.insert(EntityId(1u)); // duplicate
  REQUIRE(set.size() == 2u);
  REQUIRE(set.count(EntityId(1u)) == 1u);
  REQUIRE(set.count(EntityId(3u)) == 0u);

  std::unordered_map<CharacterId, int> byChar;
  byChar[CharacterId(7u)] = 3;
  REQUIRE(byChar.at(CharacterId(7u)) == 3);
}

// ---------------------------------------------------------------------------
// Identifiers: conversion / domain separation (compile-time guarantees)
// ---------------------------------------------------------------------------

TEST_CASE("Ids: domains are distinct, non-convertible types", "[ids]") {
  static_assert(!std::is_same_v<EntityId, CharacterId>);
  static_assert(!std::is_same_v<ThreatId, RoomId>);
  static_assert(!std::is_same_v<ObjectiveId, ActionId>);

  // Unrelated domains cannot construct or assign into each other.
  static_assert(!std::is_constructible_v<CharacterId, EntityId>);
  static_assert(!std::is_assignable_v<CharacterId &, EntityId>);
  static_assert(!std::is_constructible_v<RoomId, ObjectiveId>);
  static_assert(!std::is_assignable_v<RoomId &, ThreatId>);

  // Subtype upcasts: CharacterId/ThreatId implicitly convert to EntityId.
  static_assert(std::is_convertible_v<CharacterId, EntityId>);
  static_assert(std::is_convertible_v<ThreatId, EntityId>);

  // Reverse direction does NOT compile (not every entity is a character/threat).
  static_assert(!std::is_convertible_v<EntityId, CharacterId>);
  static_assert(!std::is_convertible_v<EntityId, ThreatId>);

  // Ids are not implicitly convertible to/from the raw type either.
  static_assert(!std::is_convertible_v<EntityId, std::uint64_t>);
  static_assert(!std::is_convertible_v<std::uint64_t, EntityId>);

  SUCCEED("type-level guarantees hold");
}

TEST_CASE("Ids: subtype upcast preserves raw value", "[ids]") {
  // CharacterId and ThreatId share the same token space as EntityId.
  // Upcasting reinterprets the type without changing the bits.
  const CharacterId charId(42u);
  const ThreatId threatId(99u);

  const EntityId asEntity1 = charId;   // implicit upcast
  const EntityId asEntity2 = threatId; // implicit upcast

  REQUIRE(asEntity1.raw() == 42u);
  REQUIRE(asEntity2.raw() == 99u);
  REQUIRE(asEntity1.valid());
  REQUIRE(asEntity2.valid());

  // Invalid ids also upcast correctly (sentinel preserved).
  const CharacterId invalidChar;
  const EntityId asEntity3 = invalidChar;
  REQUIRE_FALSE(asEntity3.valid());
  REQUIRE(asEntity3.raw() == EntityId::kInvalidRaw);

  // Equality across domains after upcast works via EntityId comparison.
  REQUIRE(asEntity1 == EntityId(42u));
  REQUIRE(asEntity2 == EntityId(99u));

  SUCCEED("upcast is zero-cost type reinterpretation");
}

// ---------------------------------------------------------------------------
// Time (seconds resolution)
// ---------------------------------------------------------------------------

TEST_CASE("SimDuration: seconds resolution", "[time]") {
  static_assert(std::is_same_v<SimDuration, std::chrono::seconds>);
  REQUIRE(std::chrono::duration_cast<std::chrono::seconds>(
              std::chrono::seconds(90)) == std::chrono::seconds(90));
}

TEST_CASE("SimTimePoint: construction, arithmetic and comparison", "[time]") {
  const SimTimePoint t0{std::chrono::seconds(0)};
  const SimTimePoint t1{std::chrono::seconds(250)};

  REQUIRE(t1 > t0);
  REQUIRE(t0 < t1);
  REQUIRE(t1 - t0 == std::chrono::seconds(250));
  REQUIRE(t0 + std::chrono::seconds(250) == t1);

  const SimTimePoint t0copy = t0;
  REQUIRE(t0copy == t0);
}

// ---------------------------------------------------------------------------
// Vec2 (float precision)
// ---------------------------------------------------------------------------

TEST_CASE("Vec2: arithmetic", "[vec2]") {
  static_assert(std::is_same_v<decltype(Vec2::x), float>);

  Vec2 a(1.0f, 2.0f);
  Vec2 b(3.0f, -1.0f);

  REQUIRE(a + b == Vec2(4.0f, 1.0f));
  REQUIRE(b - a == Vec2(2.0f, -3.0f));
  REQUIRE(-a == Vec2(-1.0f, -2.0f));
  REQUIRE(a * 2.0f == Vec2(2.0f, 4.0f));
  REQUIRE(2.0f * a == Vec2(2.0f, 4.0f));

  Vec2 c(1.0f, 1.0f);
  c += a;
  REQUIRE(c == Vec2(2.0f, 3.0f));
  c -= a;
  REQUIRE(c == Vec2(1.0f, 1.0f));
  c *= 3.0f;
  REQUIRE(c == Vec2(3.0f, 3.0f));

  REQUIRE(Vec2() == Vec2(0.0f, 0.0f));
}

TEST_CASE("Vec2: dot, length, distance", "[vec2]") {
  REQUIRE(dot(Vec2(3.0f, 4.0f), Vec2(0.0f, 0.0f)) == 0.0f);
  REQUIRE(dot(Vec2(1.0f, 2.0f), Vec2(3.0f, 4.0f)) == 11.0f);
  REQUIRE(length(Vec2(3.0f, 4.0f)) == 5.0f);
  REQUIRE(distance(Vec2(0.0f, 0.0f), Vec2(3.0f, 4.0f)) == 5.0f);
}

TEST_CASE("Vec2: exact vs approximate equality", "[vec2]") {
  // Exact equality rejects tiny differences; != is its negation.
  REQUIRE_FALSE(Vec2(1.0f, 1.0f) == Vec2(1.0f + 1e-6f, 1.0f));
  REQUIRE(Vec2(1.0f, 2.0f) != Vec2(1.0f, 3.0f));
  REQUIRE_FALSE(Vec2(1.0f, 2.0f) != Vec2(1.0f, 2.0f));

  // approxEqual accepts them within the default epsilon.
  REQUIRE(approxEqual(Vec2(1.0f, 1.0f), Vec2(1.0f + 1e-7f, 1.0f)));

  // ...and rejects differences beyond it.
  REQUIRE_FALSE(approxEqual(Vec2(1.0f, 1.0f), Vec2(1.1f, 1.0f)));

  // Explicit epsilon widens the tolerance.
  REQUIRE(approxEqual(Vec2(1.0f, 1.0f), Vec2(1.4f, 1.0f), 0.5f));
  REQUIRE_FALSE(approxEqual(Vec2(1.0f, 1.0f), Vec2(1.6f, 1.0f), 0.5f));
}

// ---------------------------------------------------------------------------
// Direction
// ---------------------------------------------------------------------------

TEST_CASE("Direction: unit vectors", "[direction]") {
  REQUIRE(unitVector(Direction::North) == Vec2(0.0f, 1.0f));
  REQUIRE(unitVector(Direction::East) == Vec2(1.0f, 0.0f));
  REQUIRE(unitVector(Direction::South) == Vec2(0.0f, -1.0f));
  REQUIRE(unitVector(Direction::West) == Vec2(-1.0f, 0.0f));

  const float kSqrt2Over2 = 0.70710678f;
  REQUIRE(unitVector(Direction::Northeast) == Vec2(kSqrt2Over2, kSqrt2Over2));
  REQUIRE(unitVector(Direction::Northwest) == Vec2(-kSqrt2Over2, kSqrt2Over2));
  REQUIRE(unitVector(Direction::Southwest) == Vec2(-kSqrt2Over2, -kSqrt2Over2));
  REQUIRE(unitVector(Direction::Southeast) == Vec2(kSqrt2Over2, -kSqrt2Over2));
}

TEST_CASE("Direction: all unit vectors are normalised", "[direction]") {
  for (unsigned i = 0; i < kDirectionCount; ++i) {
    const auto d = static_cast<Direction>(i);
    REQUIRE(length(unitVector(d)) == Approx(1.0f).epsilon(1e-5f));
  }
}

TEST_CASE("Direction: opposite and turning", "[direction]") {
  REQUIRE(opposite(Direction::North) == Direction::South);
  REQUIRE(opposite(Direction::Northeast) == Direction::Southwest);
  REQUIRE(opposite(opposite(Direction::East)) == Direction::East);

  REQUIRE(turnRight(Direction::North) == Direction::Northeast);
  REQUIRE(turnRight(Direction::East) == Direction::Southeast);
  REQUIRE(turnLeft(Direction::North) == Direction::Northwest);
  REQUIRE(turnLeft(Direction::West) == Direction::Southwest);

  // Four right turns reach the opposite direction; eight return to start.
  Direction d = Direction::North;
  for (int i = 0; i < 4; ++i) {
    d = turnRight(d);
  }
  REQUIRE(d == Direction::South);
  for (int i = 0; i < 4; ++i) {
    d = turnRight(d);
  }
  REQUIRE(d == Direction::North);

  REQUIRE(turnLeft(turnRight(Direction::West)) == Direction::West);
}

// ---------------------------------------------------------------------------
// Status
// ---------------------------------------------------------------------------

TEST_CASE("Status: ok() recognises success; failure is the zero value",
          "[status]") {
  REQUIRE(ok(Status::kOk));
  REQUIRE_FALSE(ok(Status::kFailure));
  REQUIRE(static_cast<std::uint8_t>(Status::kFailure) == 0);
}