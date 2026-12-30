// SIM-035: Relationships and trust — the test battery (the proposal's
// §6.1 plan, T1–T14). Tag [relationships]; the canonical-run cases
// (T12/T14) also carry [relationship-scenario].
//
// The battery mirrors tests/test_psychology.cpp's shapes: programmatic
// rooms and characters, explicit named seeds, EventRecorder for events,
// SimHarness for turn-level steps, and the value-type static_asserts the
// SIM-030/031/032/033 suites pin.

#include "barricade/world/relationship.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/world_state.hpp"
#include "support/event_recorder.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

// The state is a value type: trivially copyable and copy-constructible
// (the SIM-030/031/032/033 lesson — the private constexpr default
// constructor and the defaulted friend operator== require it).
static_assert(std::is_trivially_copyable_v<Relationship>);
static_assert(std::is_copy_constructible_v<Relationship>);

// The dimension vocabulary is exactly five axes today, and the
// completeness machinery is compile-checked (the runtime pins live in T2).
static_assert(kRelationshipDimensionCount == 5u);
static_assert(std::size(kAllRelationshipDimensions) == kRelationshipDimensionCount);

namespace {

constexpr std::uint64_t kRelationshipSeed = 0x035C0FFEULL;

// ---------------------------------------------------------------------------
// Fixtures and helpers (the test_psychology.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square at the origin (the test_characters.cpp pattern).
std::vector<Vec2> roomARing() { return {{0, 0}, {10, 0}, {10, 10}, {0, 10}}; }

/// Register a room in a world's blueprint.
RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name) {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  RoomId id;
  REQUIRE(world.blueprint().addRoom(std::move(*def), id) == Status::kOk);
  return id;
}

/// Add a definition with the neutral CharacterProperties (average
/// attributes, no leaning — relationships never read either, the battery
/// pins that independence behaviourally in T12).
AgentDefinitionId addNeutralDefinition(WorldState &world,
                                       const std::string &name) {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(CharacterDefinition{name, CharacterProperties{}},
                              id) == Status::kOk);
  return id;
}

/// Spawn a character; REQUIREs kOk; returns its id.
CharacterId spawnGuard(WorldState &world, AgentDefinitionId def, RoomId room,
                       Vec2 position) {
  CharacterId id;
  REQUIRE(spawnCharacter(world, def, room, position, id) == Status::kOk);
  return id;
}

/// The count of \c RelationshipChanged events in the recorder.
std::size_t countRelationshipEvents(const EventRecorder &recorder) {
  std::size_t count = 0;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    if (std::holds_alternative<RelationshipChanged>(entry.event)) {
      ++count;
    }
  }
  return count;
}

/// The variant indices of every recorded event except \c
/// RelationshipChanged, in delivery order (T12's comparison surface: the
/// decision pipeline's output must be bit-identical with and without
/// relationship writes).
std::vector<std::size_t> nonRelationshipIndices(const EventRecorder &recorder) {
  std::vector<std::size_t> out;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    if (!std::holds_alternative<RelationshipChanged>(entry.event)) {
      out.push_back(entry.event.index());
    }
  }
  return out;
}

/// One holder→target entry of a full map snapshot (T13's comparison
/// surface — the module's entire observable state, by value).
struct MapSnapshotEntry {
  EntityId holder;
  EntityId target;
  std::array<RelationshipValue, kRelationshipDimensionCount> values{};

  friend bool operator==(const MapSnapshotEntry &lhs,
                         const MapSnapshotEntry &rhs) {
    return lhs.holder == rhs.holder && lhs.target == rhs.target &&
           lhs.values == rhs.values;
  }
};

/// Every RelationshipMap's contents, by value, sorted by (holder, target)
/// — entt's view order depends on the create/destroy history, so the
/// comparison surface sorts explicitly (the SIM-012 rule).
std::vector<MapSnapshotEntry> snapshotAllMaps(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  auto view = registry.view<RelationshipMap>();
  std::vector<MapSnapshotEntry> out;
  for (const entt::entity entity : view) {
    const auto *map = registry.try_get<RelationshipMap>(entity);
    if (map == nullptr) {
      continue;
    }
    const EntityId holder = EntityRegistry::tokenFromEntt(entity);
    for (const auto &[target, relationship] : map->outgoing) {
      MapSnapshotEntry entry;
      entry.holder = holder;
      entry.target = target;
      for (std::size_t i = 0; i < kRelationshipDimensionCount; ++i) {
        entry.values[i] = relationship.get(kAllRelationshipDimensions[i]);
      }
      out.push_back(entry);
    }
  }
  std::sort(out.begin(), out.end(),
            [](const MapSnapshotEntry &a, const MapSnapshotEntry &b) {
              if (a.holder != b.holder) {
                return a.holder < b.holder;
              }
              return a.target < b.target;
            });
  return out;
}

/// \brief The lightweight world: one room (A), a neutral definition and
///   two spawned characters (alice at {5,5}, bob at {2,2}). No doors, no
///   compile — the unit tests never need them.
struct Fixture {
  SimHarness harness;
  RoomId roomA;
  AgentDefinitionId neutral;
  CharacterId alice;
  CharacterId bob;

  Fixture() : harness(kRelationshipSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomARing(), "A");
    neutral = addNeutralDefinition(world, "Neutral");
    alice = spawnGuard(world, neutral, roomA, {5.0f, 5.0f});
    bob = spawnGuard(world, neutral, roomA, {2.0f, 2.0f});
    // Flush the spawns' events: a clean baseline (the settle() shape).
    world.events().resolve(world);
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }

  /// A third/fourth/… character in the same room (positions strictly
  /// interior, distinct).
  CharacterId spawnExtra(Vec2 position) {
    return spawnGuard(world(), neutral, roomA, position);
  }

  /// Deliver the queued events (the phase-5 semantics) so the recorder's
  /// log reflects them — the recorder reads delivered events only (the
  /// physical-condition suite's resolve-before-count pattern).
  void settle() { world().events().resolve(world()); }
};

// ---------------------------------------------------------------------------
// T1 — The validate-once value
// ---------------------------------------------------------------------------

TEST_CASE("relationships: tryCreate rejects out of range on every dimension, "
          "neutral is the all-zero floor, get round-trips, == discriminates",
          "[relationships]") {
  // tryCreate takes the five values in kAllRelationshipDimensions order;
  // the helper unpacks an array so the battery can mutate one slot.
  auto tryArr = [](const std::array<RelationshipValue, 5> &values) {
    return Relationship::tryCreate(values[0], values[1], values[2], values[3],
                                   values[4]);
  };

  // The all-in-range interior and the bounds themselves: valid.
  REQUIRE(tryArr({{50, 50, 50, 50, 50}}).has_value());
  REQUIRE(tryArr({{0, 100, 0, 100, 0}}).has_value());

  // Every dimension, at both ends: rejected all-or-nothing (one bad slot
  // rejects the whole state — the AttributeSet battery's shape).
  for (std::size_t dim = 0; dim < kRelationshipDimensionCount; ++dim) {
    std::array<RelationshipValue, 5> low{{50, 50, 50, 50, 50}};
    low[dim] = kMinRelationshipValue - 1;
    REQUIRE_FALSE(tryArr(low).has_value());
    std::array<RelationshipValue, 5> high{{50, 50, 50, 50, 50}};
    high[dim] = kMaxRelationshipValue + 1;
    REQUIRE_FALSE(tryArr(high).has_value());
  }

  // neutral(): the all-zero floor — every dimension at kMin, and the
  // "no particular feeling" state every absent pair answers as.
  const Relationship neutral = Relationship::neutral();
  for (const RelationshipDimension dimension : kAllRelationshipDimensions) {
    REQUIRE(neutral.get(dimension) == kMinRelationshipValue);
  }
  REQUIRE(neutral == Relationship::neutral());

  // get round-trips every dimension of an explicit state.
  const std::optional<Relationship> explicitRel =
      Relationship::tryCreate(10, 20, 30, 40, 50);
  REQUIRE(explicitRel.has_value());
  REQUIRE(explicitRel->get(RelationshipDimension::kFriendship) == 10);
  REQUIRE(explicitRel->get(RelationshipDimension::kTrust) == 20);
  REQUIRE(explicitRel->get(RelationshipDimension::kLoyalty) == 30);
  REQUIRE(explicitRel->get(RelationshipDimension::kHostility) == 40);
  REQUIRE(explicitRel->get(RelationshipDimension::kDependency) == 50);

  // operator== discriminates: identical values equal, one axis differing
  // not equal (the determinism pins ride on this).
  const std::optional<Relationship> other =
      Relationship::tryCreate(10, 20, 30, 41, 50);
  REQUIRE(other.has_value());
  REQUIRE_FALSE(*explicitRel == *other);
  REQUIRE(*explicitRel == *explicitRel);
  REQUIRE_FALSE(neutral == *explicitRel);
}

// ---------------------------------------------------------------------------
// T2 — The dimension vocabulary is complete
// ---------------------------------------------------------------------------

TEST_CASE("relationships: the dimension vocabulary is complete — five axes "
          "in declaration order, the sentinel never listed",
          "[relationships]") {
  // Declaration order, explicitly (the completeness static_asserts are
  // compile-checked at the file top; the runtime pins the order).
  REQUIRE(kAllRelationshipDimensions[0] == RelationshipDimension::kFriendship);
  REQUIRE(kAllRelationshipDimensions[1] == RelationshipDimension::kTrust);
  REQUIRE(kAllRelationshipDimensions[2] == RelationshipDimension::kLoyalty);
  REQUIRE(kAllRelationshipDimensions[3] == RelationshipDimension::kHostility);
  REQUIRE(kAllRelationshipDimensions[4] == RelationshipDimension::kDependency);
  REQUIRE(kRelationshipDimensionCount == 5u);

  // Every listed dimension is distinct and below the sentinel.
  for (std::size_t i = 0; i < kRelationshipDimensionCount; ++i) {
    REQUIRE(kAllRelationshipDimensions[i] != RelationshipDimension::kCount);
    for (std::size_t j = i + 1; j < kRelationshipDimensionCount; ++j) {
      REQUIRE(kAllRelationshipDimensions[i] != kAllRelationshipDimensions[j]);
    }
  }

  // The sentinel is one past the last real dimension (append-only
  // machinery: a sixth dimension shifts kCount, and the array-sized
  // loops follow automatically).
  REQUIRE(static_cast<std::underlying_type_t<RelationshipDimension>>(
              RelationshipDimension::kCount) ==
          static_cast<std::underlying_type_t<RelationshipDimension>>(
              RelationshipDimension::kDependency) + 1u);
}

// ---------------------------------------------------------------------------
// T3 — withDelta clamps at both bounds, overflow-safe, pure
// ---------------------------------------------------------------------------

TEST_CASE("relationships: withDelta clamps at both bounds, is overflow-safe "
          "on every dimension, and is pure",
          "[relationships]") {
  constexpr RelationshipValue extreme = std::numeric_limits<RelationshipValue>::max();

  for (const RelationshipDimension dimension : kAllRelationshipDimensions) {
    const Relationship base = Relationship::neutral(); // all-zero
    const Relationship full =
        Relationship::tryCreate(100, 100, 100, 100, 100)
            .value_or(Relationship::neutral());

    // Interior deltas move exactly.
    REQUIRE(base.withDelta(dimension, 25).get(dimension) == 25);
    REQUIRE(full.withDelta(dimension, -25).get(dimension) == 75);

    // Both bounds clamp — never reject, never wrap.
    REQUIRE(full.withDelta(dimension, 1).get(dimension) == 100);
    REQUIRE(base.withDelta(dimension, -1).get(dimension) == 0);

    // Overflow-safety at the int32 extremes (the comparison is against
    // the distance to the bound, never value + delta — SIM-033's lesson):
    // a positive extreme lands at the cap, a negative at the floor, from
    // every starting point, with no undefined behaviour.
    const Relationship middle =
        Relationship::tryCreate(50, 50, 50, 50, 50).value_or(base);
    REQUIRE(middle.withDelta(dimension, extreme).get(dimension) == 100);
    REQUIRE(middle.withDelta(dimension, -extreme - 1).get(dimension) == 0);
    REQUIRE(full.withDelta(dimension, extreme).get(dimension) == 100);
    REQUIRE(base.withDelta(dimension, -extreme - 1).get(dimension) == 0);

    // Purity: the receiver is untouched (withDelta writes nothing).
    REQUIRE(middle == Relationship::tryCreate(50, 50, 50, 50, 50).value_or(base));
    REQUIRE(base == Relationship::neutral());
    REQUIRE(full.get(dimension) == 100);
  }
}

// ---------------------------------------------------------------------------
// T4 — Spawn attaches the empty map; findRelationshipMap is null at every
// fail-safe step
// ---------------------------------------------------------------------------

TEST_CASE("relationships: spawnCharacter attaches the empty map; "
          "findRelationshipMap is null at every fail-safe step",
          "[relationships]") {
  Fixture fx;

  // The spawn default: attached, empty, in range.
  const RelationshipMap *map = findRelationshipMap(fx.world(), fx.alice);
  REQUIRE(map != nullptr);
  REQUIRE(map->outgoing.empty());

  // The default-constructed id is the invalid sentinel: null at the first
  // step.
  REQUIRE(findRelationshipMap(fx.world(), EntityId{}) == nullptr);

  // A valid-but-unissued raw: null (the registry does not know it).
  REQUIRE(findRelationshipMap(fx.world(), EntityId(9999)) == nullptr);

  // A live entity without the component (a bare harness spawn carries no
  // CharacterState): null at the kind guard.
  const EntityId bare = fx.harness.spawn();
  REQUIRE(findRelationshipMap(fx.world(), bare) == nullptr);

  // A foreign world's token: the house posture (SIM-031 T7 — liveness is
  // per-registry). The aliasing entity in the other world carries no
  // character components — the kind guard keeps the answer null.
  {
    SimHarness other(kRelationshipSeed + 1);
    const EntityId aliased = other.world().entities().create();
    REQUIRE(aliased.raw() == fx.alice.raw());
    REQUIRE(other.world().entities().valid(fx.alice)); // live — in other
    REQUIRE(findRelationshipMap(other.world(), fx.alice) == nullptr);
  }

  // A destroyed character: stale token answers null (the sweep path).
  REQUIRE(fx.harness.destroy(fx.alice) == Status::kOk);
  REQUIRE(findRelationshipMap(fx.world(), fx.alice) == nullptr);
}

// ---------------------------------------------------------------------------
// T5 — The write path's validation battery
// ---------------------------------------------------------------------------

TEST_CASE("relationships: applyRelationshipDelta is validate-first — "
          "kFailure at every invalid step, no state change, no event",
          "[relationships]") {
  Fixture fx;
  WorldState &world = fx.world();
  const EntityId bare = fx.harness.spawn(); // live, no components

  // Invalid and unissued tokens, both endpoints.
  REQUIRE(applyRelationshipDelta(world, EntityId(9999), fx.bob,
                                 RelationshipDimension::kTrust, 10) ==
          Status::kFailure);
  REQUIRE(applyRelationshipDelta(world, fx.alice, EntityId(9999),
                                 RelationshipDimension::kTrust, 10) ==
          Status::kFailure);
  REQUIRE(applyRelationshipDelta(world, EntityId{}, fx.bob,
                                 RelationshipDimension::kTrust, 10) ==
          Status::kFailure);
  REQUIRE(applyRelationshipDelta(world, fx.alice, EntityId{},
                                 RelationshipDimension::kTrust, 10) ==
          Status::kFailure);

  // Live non-agent endpoints: the kind guards. The holder must be a
  // character (only characters own a RelationshipMap); since SIM-103
  // the target guard widened from characters to any live agent
  // (findAgent) — but a bare entity is neither: no CharacterState, no
  // AgentState. (A threat — a live agent — now PASSES as a target; that
  // case lives in test_threat_attacks.cpp, whose fixture has the
  // threat-spawn helpers this character-only fixture lacks.)
  REQUIRE(applyRelationshipDelta(world, bare, fx.bob,
                                 RelationshipDimension::kTrust, 10) ==
          Status::kFailure);
  REQUIRE(applyRelationshipDelta(world, fx.alice, bare,
                                 RelationshipDimension::kTrust, 10) ==
          Status::kFailure);

  // Self-relationship: a programming error, rejected like any invalid
  // input (the holder's own map entry for itself).
  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.alice,
                                 RelationshipDimension::kTrust, 10) ==
          Status::kFailure);
  REQUIRE(applyRelationshipDelta(world, fx.bob, fx.bob,
                                 RelationshipDimension::kTrust, 10) ==
          Status::kFailure);

  // A destroyed target: stale token, kFailure (and the holder's map is
  // untouched — nothing was created for it).
  const CharacterId victim = fx.spawnExtra({8.0f, 8.0f});
  REQUIRE(applyRelationshipDelta(world, fx.alice, victim,
                                 RelationshipDimension::kTrust, 10) ==
          Status::kOk);
  fx.settle();
  fx.harness.recorder().clear(); // the legitimate write above is accounted
  REQUIRE(fx.harness.destroy(victim) == Status::kOk);
  REQUIRE(applyRelationshipDelta(world, fx.alice, victim,
                                 RelationshipDimension::kTrust, 5) ==
          Status::kFailure);

  // Nothing above changed any state or announced anything.
  fx.settle();
  REQUIRE(countRelationshipEvents(fx.harness.recorder()) == 0u);
  const RelationshipMap *aliceMap = findRelationshipMap(world, fx.alice);
  REQUIRE(aliceMap != nullptr);
  REQUIRE(aliceMap->outgoing.count(fx.bob) == 0u); // bob was never written
  REQUIRE(aliceMap->outgoing.count(EntityId(victim)) == 1u); // the pre-destroy entry stands
  REQUIRE(findRelationship(world, fx.alice, victim) == nullptr); // ...but is inert
}

// ---------------------------------------------------------------------------
// T6 — The write path's success and event discipline
// ---------------------------------------------------------------------------

TEST_CASE("relationships: applyRelationshipDelta — lazy creation, clamped "
          "writes, RelationshipChanged only on real movement",
          "[relationships]") {
  Fixture fx;
  WorldState &world = fx.world();
  const CharacterId carol = fx.spawnExtra({8.0f, 2.0f});

  // A real move: kOk, the entry created lazily, the event published with
  // before/after straddling the change.
  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.bob,
                                 RelationshipDimension::kTrust, 30) ==
          Status::kOk);
  const Relationship *trust =
      findRelationship(world, fx.alice, fx.bob);
  REQUIRE(trust != nullptr);
  REQUIRE(trust->get(RelationshipDimension::kTrust) == 30);
  // Every other dimension sits at neutral on the fresh entry.
  REQUIRE(trust->get(RelationshipDimension::kFriendship) == 0);
  REQUIRE(trust->get(RelationshipDimension::kLoyalty) == 0);
  REQUIRE(trust->get(RelationshipDimension::kHostility) == 0);
  REQUIRE(trust->get(RelationshipDimension::kDependency) == 0);

  fx.settle();
  REQUIRE(countRelationshipEvents(fx.harness.recorder()) == 1u);
  bool found = false;
  for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
    const auto *changed = std::get_if<RelationshipChanged>(&entry.event);
    if (changed == nullptr) {
      continue;
    }
    found = true;
    REQUIRE(changed->holder == fx.alice);
    REQUIRE(changed->target == fx.bob);
    REQUIRE(changed->dimension == RelationshipDimension::kTrust);
    REQUIRE(changed->before == 0);
    REQUIRE(changed->after == 30);
  }
  REQUIRE(found);

  // Clamping, never rejection: +200 lands at the cap, one event with the
  // post-clamp straddle.
  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.bob,
                                 RelationshipDimension::kTrust, 200) ==
          Status::kOk);
  REQUIRE(findRelationship(world, fx.alice, fx.bob)
              ->get(RelationshipDimension::kTrust) == 100);
  fx.settle();
  REQUIRE(countRelationshipEvents(fx.harness.recorder()) == 2u);

  // The cap no-op: kOk, nothing moved, nothing announced (the event's
  // name is a promise that something changed).
  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.bob,
                                 RelationshipDimension::kTrust, 5) ==
          Status::kOk);
  fx.settle();
  REQUIRE(countRelationshipEvents(fx.harness.recorder()) == 2u);

  // The floor no-op on a FRESH pair: kOk, nothing announced, and no
  // entry materialised — absence stays neutral rather than becoming a
  // stored zero (the lazy-entry rule's edge).
  REQUIRE(applyRelationshipDelta(world, fx.alice, carol,
                                 RelationshipDimension::kLoyalty, -5) ==
          Status::kOk);
  REQUIRE(findRelationship(world, fx.alice, carol) == nullptr);
  const RelationshipMap *aliceMap = findRelationshipMap(world, fx.alice);
  REQUIRE(aliceMap != nullptr);
  REQUIRE(aliceMap->outgoing.count(carol) == 0u);
  fx.settle();
  REQUIRE(countRelationshipEvents(fx.harness.recorder()) == 2u);

  // A zero delta on an existing pair: kOk, silent (same posture).
  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.bob,
                                 RelationshipDimension::kTrust, 0) ==
          Status::kOk);
  fx.settle();
  REQUIRE(countRelationshipEvents(fx.harness.recorder()) == 2u);

  // The floor clamp on a moved value: −1000 from 100 lands at 0, one
  // event straddling 100 → 0.
  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.bob,
                                 RelationshipDimension::kTrust, -1000) ==
          Status::kOk);
  REQUIRE(findRelationship(world, fx.alice, fx.bob)
              ->get(RelationshipDimension::kTrust) == 0);
  fx.settle();
  REQUIRE(countRelationshipEvents(fx.harness.recorder()) == 3u);
}

// ---------------------------------------------------------------------------
// T7 — Asymmetry (the AC: individual and potentially asymmetric)
// ---------------------------------------------------------------------------

TEST_CASE("relationships: A toward B and B toward A are independent "
          "entries — asymmetry is structural",
          "[relationships]") {
  Fixture fx;
  WorldState &world = fx.world();

  // Alice trusts Bob heavily; Bob trusts Alice barely.
  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.bob,
                                 RelationshipDimension::kTrust, 80) ==
          Status::kOk);
  REQUIRE(applyRelationshipDelta(world, fx.bob, fx.alice,
                                 RelationshipDimension::kTrust, 10) ==
          Status::kOk);
  REQUIRE(findRelationship(world, fx.alice, fx.bob)
              ->get(RelationshipDimension::kTrust) == 80);
  REQUIRE(findRelationship(world, fx.bob, fx.alice)
              ->get(RelationshipDimension::kTrust) == 10);

  // The entries live in the two separate components: alice's map holds
  // exactly one entry (toward bob), bob's exactly one (toward alice).
  const RelationshipMap *aliceMap = findRelationshipMap(world, fx.alice);
  const RelationshipMap *bobMap = findRelationshipMap(world, fx.bob);
  REQUIRE(aliceMap != nullptr);
  REQUIRE(bobMap != nullptr);
  REQUIRE(aliceMap->outgoing.size() == 1u);
  REQUIRE(bobMap->outgoing.size() == 1u);
  REQUIRE(aliceMap->outgoing.count(fx.bob) == 1u);
  REQUIRE(bobMap->outgoing.count(fx.alice) == 1u);

  // Writing bob's side leaves alice's side bit-identical (the write path
  // never touches the target's map).
  const Relationship aliceSideBefore = *findRelationship(world, fx.alice, fx.bob);
  REQUIRE(applyRelationshipDelta(world, fx.bob, fx.alice,
                                 RelationshipDimension::kHostility, 60) ==
          Status::kOk);
  REQUIRE(*findRelationship(world, fx.alice, fx.bob) == aliceSideBefore);
  REQUIRE(findRelationship(world, fx.bob, fx.alice)
              ->get(RelationshipDimension::kHostility) == 60);

  // The mixed case the separate-axes design exists for: alice is
  // hostile toward bob while bob is friendly toward alice — one entry
  // per direction, no coupling between them.
  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.bob,
                                 RelationshipDimension::kHostility, 50) ==
          Status::kOk);
  REQUIRE(applyRelationshipDelta(world, fx.bob, fx.alice,
                                 RelationshipDimension::kFriendship, 70) ==
          Status::kOk);
  REQUIRE(findRelationship(world, fx.alice, fx.bob)
              ->get(RelationshipDimension::kHostility) == 50);
  REQUIRE(findRelationship(world, fx.alice, fx.bob)
              ->get(RelationshipDimension::kFriendship) == 0);
  REQUIRE(findRelationship(world, fx.bob, fx.alice)
              ->get(RelationshipDimension::kFriendship) == 70);
  // Bob's hostility (60, his own, set two steps above) stands exactly
  // where it was: alice's hostility toward bob moved nothing on his side,
  // and his friendship moved nothing of alice's.
  REQUIRE(findRelationship(world, fx.bob, fx.alice)
              ->get(RelationshipDimension::kHostility) == 60);
}

// ---------------------------------------------------------------------------
// T8 — Dimension independence (the AC: dimensions are independent)
// ---------------------------------------------------------------------------

TEST_CASE("relationships: a delta on one dimension leaves the other four "
          "bit-identical",
          "[relationships]") {
  Fixture fx;
  WorldState &world = fx.world();
  const CharacterId carol = fx.spawnExtra({8.0f, 8.0f});

  // A fresh pair carrying all five dimensions at distinct values.
  constexpr std::array<RelationshipValue, 5> kDistinct{{10, 20, 30, 40, 50}};
  for (std::size_t i = 0; i < kRelationshipDimensionCount; ++i) {
    REQUIRE(applyRelationshipDelta(world, fx.alice, carol,
                                   kAllRelationshipDimensions[i],
                                   kDistinct[i]) == Status::kOk);
  }
  const Relationship *snapshotPtr = findRelationship(world, fx.alice, carol);
  REQUIRE(snapshotPtr != nullptr);
  const Relationship snapshot = *snapshotPtr;
  for (std::size_t i = 0; i < kRelationshipDimensionCount; ++i) {
    REQUIRE(snapshot.get(kAllRelationshipDimensions[i]) == kDistinct[i]);
  }

  // Every dimension, in turn: moving one leaves the other four exactly
  // where the snapshot had them (the AC's independence, per axis).
  for (std::size_t moved = 0; moved < kRelationshipDimensionCount; ++moved) {
    const RelationshipDimension dim = kAllRelationshipDimensions[moved];
    REQUIRE(applyRelationshipDelta(world, fx.alice, carol, dim, 7) ==
            Status::kOk);
    const Relationship after = *findRelationship(world, fx.alice, carol);
    REQUIRE(after.get(dim) == kDistinct[moved] + 7);
    for (std::size_t i = 0; i < kRelationshipDimensionCount; ++i) {
      if (i == moved) {
        continue;
      }
      REQUIRE(after.get(kAllRelationshipDimensions[i]) ==
              snapshot.get(kAllRelationshipDimensions[i]));
    }
    // Restore, so the next iteration starts from the snapshot.
    REQUIRE(applyRelationshipDelta(world, fx.alice, carol, dim, -7) ==
            Status::kOk);
    REQUIRE(*findRelationship(world, fx.alice, carol) == snapshot);
  }
}

// ---------------------------------------------------------------------------
// T9 — findRelationship is fail-closed at every step
// ---------------------------------------------------------------------------

TEST_CASE("relationships: findRelationship — null at every fail-safe step; "
          "a stale target is inert even without the cleanup handler",
          "[relationships]") {
  Fixture fx;
  WorldState &world = fx.world();

  // An absent pair: null (absence IS neutral — no pointer dressed up as
  // data).
  REQUIRE(findRelationship(world, fx.alice, fx.bob) == nullptr);

  // Holder-side fail-safe steps (the findRelationshipMap battery):
  // invalid, unissued, non-character, foreign.
  REQUIRE(findRelationship(world, EntityId{}, fx.bob) == nullptr);
  REQUIRE(findRelationship(world, EntityId(9999), fx.bob) == nullptr);
  const EntityId bare = fx.harness.spawn();
  REQUIRE(findRelationship(world, bare, fx.bob) == nullptr);
  {
    SimHarness other(kRelationshipSeed + 2);
    const EntityId aliased = other.world().entities().create();
    REQUIRE(aliased.raw() == fx.alice.raw()); // alice is the other world's alias
    REQUIRE(other.world().entities().valid(fx.alice)); // live — in other
    REQUIRE(findRelationship(other.world(), fx.alice, fx.bob) == nullptr);
  }

  // A live write, then the target is destroyed — with the cleanup handler
  // NOT installed (this fixture never installs it).
  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.bob,
                                 RelationshipDimension::kTrust, 40) ==
          Status::kOk);
  REQUIRE(findRelationship(world, fx.alice, fx.bob) != nullptr);
  REQUIRE(fx.harness.destroy(fx.bob) == Status::kOk);
  fx.settle(); // the EntityDestroyed resolves — nobody erases (no install)

  // The stale entry stands in the map...
  const RelationshipMap *aliceMap = findRelationshipMap(world, fx.alice);
  REQUIRE(aliceMap != nullptr);
  REQUIRE(aliceMap->outgoing.size() == 1u);
  // ...but the query's target-liveness re-check keeps it inert: null.
  REQUIRE(findRelationship(world, fx.alice, fx.bob) == nullptr);

  // The dead holder answers null too.
  REQUIRE(findRelationship(world, fx.bob, fx.alice) == nullptr);

  // Token recycling: a new character spawned after the destroy carries a
  // DIFFERENT token (the entt version bits differ), so the stale entry
  // can never alias it.
  const CharacterId recycled = fx.spawnExtra({8.0f, 2.0f});
  REQUIRE(recycled.raw() != fx.bob.raw());
  REQUIRE(findRelationship(world, fx.alice, recycled) == nullptr);
  REQUIRE(aliceMap->outgoing.count(recycled) == 0u);
}

// ---------------------------------------------------------------------------
// T10 — installRelationships: the EntityDestroyed cleanup handler
// ---------------------------------------------------------------------------

TEST_CASE("relationships: installRelationships erases destroyed targets from "
          "every holder's map — phase-5 delivery, idempotent",
          "[relationships]") {
  // A fixture that installs the handler BEFORE the first resolve (the
  // precondition), so every delivery the world makes rides the same bus
  // the cleanup watches.
  struct CleanupFixture {
    SimHarness harness;
    RoomId roomA;
    AgentDefinitionId neutral;
    CharacterId alice, bob, carol, dave;

    CleanupFixture() : harness(kRelationshipSeed) {
      WorldState &world = harness.world();
      installRelationships(world);
      roomA = addRoom(world, roomARing(), "A");
      neutral = addNeutralDefinition(world, "Neutral");
      alice = spawnGuard(world, neutral, roomA, {5.0f, 5.0f});
      bob = spawnGuard(world, neutral, roomA, {2.0f, 2.0f});
      carol = spawnGuard(world, neutral, roomA, {8.0f, 2.0f});
      dave = spawnGuard(world, neutral, roomA, {8.0f, 8.0f});
      world.events().resolve(world);
      harness.recorder().clear();
    }
    WorldState &world() noexcept { return harness.world(); }
    void settle() { world().events().resolve(world()); }
  } fx;
  WorldState &world = fx.world();

  // Four directed entries: alice→bob, carol→bob, bob→alice, carol→alice.
  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.bob,
                                 RelationshipDimension::kTrust, 40) ==
          Status::kOk);
  REQUIRE(applyRelationshipDelta(world, fx.carol, fx.bob,
                                 RelationshipDimension::kTrust, 20) ==
          Status::kOk);
  REQUIRE(applyRelationshipDelta(world, fx.bob, fx.alice,
                                 RelationshipDimension::kLoyalty, 30) ==
          Status::kOk);
  REQUIRE(applyRelationshipDelta(world, fx.carol, fx.alice,
                                 RelationshipDimension::kFriendship, 25) ==
          Status::kOk);

  // Destroy bob: the EntityDestroyed queues (the lifecycle bridge) and
  // the entries stand until phase-5 resolution.
  REQUIRE(fx.harness.destroy(fx.bob) == Status::kOk);
  {
    const RelationshipMap *aliceMap = findRelationshipMap(world, fx.alice);
    REQUIRE(aliceMap != nullptr);
    REQUIRE(aliceMap->outgoing.count(fx.bob) == 1u); // queued, not yet delivered
  }
  fx.settle();

  // Every holder's entry for the destroyed token is erased...
  {
    const RelationshipMap *aliceMap = findRelationshipMap(world, fx.alice);
    const RelationshipMap *carolMap = findRelationshipMap(world, fx.carol);
    REQUIRE(aliceMap != nullptr);
    REQUIRE(carolMap != nullptr);
    REQUIRE(aliceMap->outgoing.count(fx.bob) == 0u);
    REQUIRE(carolMap->outgoing.count(fx.bob) == 0u);
  }
  // ...the queries are null...
  REQUIRE(findRelationship(world, fx.alice, fx.bob) == nullptr);
  REQUIRE(findRelationship(world, fx.carol, fx.bob) == nullptr);
  // ...the destroyed agent's OWN map is gone with the entity...
  REQUIRE(findRelationshipMap(world, fx.bob) == nullptr);
  // ...and the entries that were never about bob survive: carol→alice.
  {
    const RelationshipMap *carolMap = findRelationshipMap(world, fx.carol);
    REQUIRE(carolMap != nullptr);
    REQUIRE(carolMap->outgoing.count(fx.alice) == 1u);
  }
  REQUIRE(findRelationship(world, fx.carol, fx.alice)
              ->get(RelationshipDimension::kFriendship) == 25);

  // Double-install: wasteful, not wrong (the erase is idempotent). The
  // second subscription scans again per destruction; the outcome is the
  // same.
  installRelationships(world);

  // Destroy alice: carol's entry for her is erased; dave's world stands.
  REQUIRE(fx.harness.destroy(fx.alice) == Status::kOk);
  fx.settle();
  {
    const RelationshipMap *carolMap = findRelationshipMap(world, fx.carol);
    REQUIRE(carolMap != nullptr);
    REQUIRE(carolMap->outgoing.count(fx.alice) == 0u);
  }
  REQUIRE(findRelationship(world, fx.carol, fx.alice) == nullptr);

  // The handler erases ONLY the destroyed token: a fresh entry written
  // after both destroys stands (dave is alive; nothing about him was
  // erased).
  REQUIRE(applyRelationshipDelta(world, fx.carol, fx.dave,
                                 RelationshipDimension::kTrust, 30) ==
          Status::kOk);
  {
    const RelationshipMap *carolMap = findRelationshipMap(world, fx.carol);
    REQUIRE(carolMap != nullptr);
    REQUIRE(carolMap->outgoing.size() == 1u); // only dave
    REQUIRE(carolMap->outgoing.count(fx.dave) == 1u);
  }
  REQUIRE(findRelationship(world, fx.carol, fx.dave) != nullptr);
}

// ---------------------------------------------------------------------------
// T11 — The event shape (the catalog discipline)
// ---------------------------------------------------------------------------

TEST_CASE("relationships: RelationshipChanged is a catalog event — the "
          "recorder's subscribeAll compiles it, the payload round-trips",
          "[relationships]") {
  // The compile-time half: EventRecorder::subscribe subscribes every
  // AnyEvent alternative (subscribeAll over variant_size_v<AnyEvent>) —
  // this file compiling at all proves RelationshipChanged joined the
  // variant AND the kIsAnyEventAlternative specialisations (the bus's
  // static_assert gate rejects anything else).

  Fixture fx;
  WorldState &world = fx.world();

  REQUIRE(applyRelationshipDelta(world, fx.alice, fx.bob,
                                 RelationshipDimension::kDependency, 60) ==
          Status::kOk);
  fx.settle();

  // The delivery half: exactly one RelationshipChanged, every field as
  // published, retrieved through the variant (std::get_if).
  REQUIRE(countRelationshipEvents(fx.harness.recorder()) == 1u);
  bool found = false;
  for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
    const auto *changed = std::get_if<RelationshipChanged>(&entry.event);
    if (changed == nullptr) {
      continue;
    }
    found = true;
    REQUIRE(changed->holder == fx.alice);
    REQUIRE(changed->target == fx.bob);
    REQUIRE(changed->dimension == RelationshipDimension::kDependency);
    REQUIRE(changed->before == 0);
    REQUIRE(changed->after == 60);
    // The payload ids are data: they resolve while the target lives.
    REQUIRE(world.entities().valid(changed->holder));
    REQUIRE(world.entities().valid(changed->target));
  }
  REQUIRE(found);
}

// ---------------------------------------------------------------------------
// T12 — No AI coupling (the AC: queryable without coupling to AI
// implementation) — the canonical pipeline runs identically with and
// without relationship writes
// ---------------------------------------------------------------------------

TEST_CASE("relationship-scenario: the canonical systems behave identically "
          "with and without relationship writes",
          "[relationships][relationship-scenario]") {
  // The journal: two spawns, three canonical turns, and (run B only) a
  // relationship write between turns — the full install recipe
  // (installKnowledge + installActionExecutor + installDecisionLoop +
  // installSimulationSystems — SIM-028's recipe, the test_simulation.cpp
  // shape).
  auto runJournal = [](SimHarness &harness, bool withRelationships) {
    WorldState &world = harness.world();
    installKnowledge(world);
    installActionExecutor(world);
    installDecisionLoop(world);
    installSimulationSystems(harness.scheduler());

    const RoomId room = addRoom(world, roomARing(), "A");
    world.environment().compile(world.blueprint());
    const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
    const CharacterId a = spawnGuard(world, def, room, {5.0f, 5.0f});
    const CharacterId b = spawnGuard(world, def, room, {2.0f, 2.0f});
    world.events().resolve(world);
    harness.recorder().clear();

    REQUIRE(harness.runSteps(1) == Status::kOk);
    if (withRelationships) {
      // Writes the canonical systems must not observe: three dimensions,
      // one clamp, one silent no-op.
      REQUIRE(applyRelationshipDelta(world, a, b,
                                     RelationshipDimension::kTrust, 40) ==
              Status::kOk);
      REQUIRE(applyRelationshipDelta(world, a, b,
                                     RelationshipDimension::kHostility, 20) ==
              Status::kOk);
      REQUIRE(applyRelationshipDelta(world, b, a,
                                     RelationshipDimension::kFriendship, 90) ==
              Status::kOk);
      REQUIRE(applyRelationshipDelta(world, a, b,
                                     RelationshipDimension::kTrust, 500) ==
              Status::kOk); // clamps to 100
      REQUIRE(applyRelationshipDelta(world, a, b,
                                     RelationshipDimension::kTrust, 5) ==
              Status::kOk); // silent no-op at the cap
    }
    REQUIRE(harness.runSteps(2) == Status::kOk);
    world.events().resolve(world);
    return std::make_pair(a, b);
  };

  SimHarness first(kRelationshipSeed);
  SimHarness second(kRelationshipSeed);
  const auto idsFirst = runJournal(first, false);
  const auto idsSecond = runJournal(second, true);

  // The decision pipeline's output is identical: every non-relationship
  // event, in the same order, with the same variant (any behavioural
  // difference — a generated objective, a selection, a plan — would show
  // as a different index or a different stream length).
  const std::vector<std::size_t> streamFirst =
      nonRelationshipIndices(first.recorder());
  const std::vector<std::size_t> streamSecond =
      nonRelationshipIndices(second.recorder());
  REQUIRE(streamFirst == streamSecond);

  // The holdings agree too (the direct query surface): whatever the
  // canonical turns produced, relationship writes changed none of it.
  const ObjectiveSet *setFirstA =
      first.world().objectives().findSet(first.world(), idsFirst.first);
  const ObjectiveSet *setSecondA =
      second.world().objectives().findSet(second.world(), idsSecond.first);
  REQUIRE((setFirstA == nullptr) == (setSecondA == nullptr));
  if (setFirstA != nullptr && setSecondA != nullptr) {
    REQUIRE(setFirstA->heldCount() == setSecondA->heldCount());
  }

  // And run B's relationship events are exactly the writes it made: four
  // real moves (the silent no-op published nothing), asymmetric.
  REQUIRE(countRelationshipEvents(second.recorder()) == 4u);
  REQUIRE(first.recorder().entries().size() ==
          second.recorder().entries().size() - 4u);
}

// ---------------------------------------------------------------------------
// T13 — Determinism: same seed + same journal ⇒ same state and event stream
// ---------------------------------------------------------------------------

TEST_CASE("relationships: same seed + same journal ⇒ identical maps and "
          "identical event stream",
          "[relationships]") {
  // The journal: spawns, a mixed write sequence (real moves, a clamp, a
  // floor no-op, a rejected self-write, a rejected invalid token), then
  // resolution — run on a given harness (the fixture is non-movable, so
  // the journal takes the harness by reference rather than returning one;
  // the SIM-033 T13 shape).
  auto runJournal = [](SimHarness &harness) {
    WorldState &world = harness.world();
    const RoomId room = addRoom(world, roomARing(), "A");
    const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
    const CharacterId a = spawnGuard(world, def, room, {5.0f, 5.0f});
    const CharacterId b = spawnGuard(world, def, room, {2.0f, 2.0f});
    const CharacterId c = spawnGuard(world, def, room, {8.0f, 8.0f});
    world.events().resolve(world);
    harness.recorder().clear();

    REQUIRE(applyRelationshipDelta(world, a, b,
                                   RelationshipDimension::kTrust, 40) ==
            Status::kOk);
    REQUIRE(applyRelationshipDelta(world, b, a,
                                   RelationshipDimension::kTrust, 10) ==
            Status::kOk);
    REQUIRE(applyRelationshipDelta(world, a, c,
                                   RelationshipDimension::kHostility, 500) ==
            Status::kOk); // clamps to 100
    REQUIRE(applyRelationshipDelta(world, a, c,
                                   RelationshipDimension::kTrust, -5) ==
            Status::kOk); // floor no-op on the existing entry: silent
    REQUIRE(applyRelationshipDelta(world, a, a,
                                   RelationshipDimension::kTrust, 5) ==
            Status::kFailure); // self: rejected
    REQUIRE(applyRelationshipDelta(world, a, EntityId(9999),
                                   RelationshipDimension::kTrust, 5) ==
            Status::kFailure); // invalid target: rejected
    REQUIRE(applyRelationshipDelta(world, c, b,
                                   RelationshipDimension::kLoyalty, -1000) ==
            Status::kOk); // floor no-op on an absent pair: silent, no entry
    world.events().resolve(world);
  };

  SimHarness first(kRelationshipSeed);
  SimHarness second(kRelationshipSeed);
  runJournal(first);
  runJournal(second);

  // The final maps agree, entry for entry (sorted by holder/target — the
  // snapshot surface sorts explicitly, the SIM-012 rule).
  const std::vector<MapSnapshotEntry> mapsFirst =
      snapshotAllMaps(first.world());
  const std::vector<MapSnapshotEntry> mapsSecond =
      snapshotAllMaps(second.world());
  REQUIRE(mapsFirst == mapsSecond);
  REQUIRE_FALSE(mapsFirst.empty()); // the journal left state behind

  // The event streams agree, entry for entry (variant index; and for the
  // relationship events, the full payload).
  const auto &logFirst = first.recorder().entries();
  const auto &logSecond = second.recorder().entries();
  REQUIRE(logFirst.size() == logSecond.size());
  for (std::size_t i = 0; i < logFirst.size(); ++i) {
    const EventRecorder::Entry &a = logFirst.at(i);
    const EventRecorder::Entry &b = logSecond.at(i);
    REQUIRE(a.event.index() == b.event.index());
    if (const auto *ea = std::get_if<RelationshipChanged>(&a.event)) {
      const auto *eb = std::get_if<RelationshipChanged>(&b.event);
      REQUIRE(eb != nullptr);
      REQUIRE(ea->holder == eb->holder);
      REQUIRE(ea->target == eb->target);
      REQUIRE(ea->dimension == eb->dimension);
      REQUIRE(ea->before == eb->before);
      REQUIRE(ea->after == eb->after);
    }
  }
}

// ---------------------------------------------------------------------------
// T14 — Neutral compatibility: no writes ⇒ no events, empty maps, the
// canonical turn untouched
// ---------------------------------------------------------------------------

TEST_CASE("relationship-scenario: a world with no relationship writes "
          "publishes nothing and carries empty maps through canonical turns",
          "[relationships][relationship-scenario]") {
  SimHarness harness(kRelationshipSeed);
  WorldState &world = harness.world();
  installKnowledge(world);
  installActionExecutor(world);
  installDecisionLoop(world);
  installSimulationSystems(harness.scheduler());

  const RoomId room = addRoom(world, roomARing(), "A");
  world.environment().compile(world.blueprint());
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId a = spawnGuard(world, def, room, {5.0f, 5.0f});
  const CharacterId b = spawnGuard(world, def, room, {2.0f, 2.0f});
  world.events().resolve(world);
  harness.recorder().clear();

  REQUIRE(harness.runSteps(3) == Status::kOk);
  world.events().resolve(world);

  // The component attaches empty and stays empty...
  const RelationshipMap *mapA = findRelationshipMap(world, a);
  const RelationshipMap *mapB = findRelationshipMap(world, b);
  REQUIRE(mapA != nullptr);
  REQUIRE(mapB != nullptr);
  REQUIRE(mapA->outgoing.empty());
  REQUIRE(mapB->outgoing.empty());
  // ...and nothing announced anything: the pre-SIM-035 behaviour, bit for
  // bit on the relationship surface (the rest of the suite's regression
  // is the "every other surface untouched" half of this guarantee).
  REQUIRE(countRelationshipEvents(harness.recorder()) == 0u);
  REQUIRE(findRelationship(world, a, b) == nullptr);
  REQUIRE(findRelationship(world, b, a) == nullptr);
}

} // namespace