// SIM-010: Character runtime state tests.
//
// Covers the ticket's acceptance criteria: characters spawn into valid
// room/position, location is queried and updated through controlled
// operations only, definitions and runtime state are separate, and invalid
// location assignments are rejected. Also covers query fail-safety (the
// registry validity posture), the EntityCreated lifecycle integration and
// determinism. See docs/proposals/sim-010-character-runtime-state.md and
// docs/systems/characters.md.

#include "barricade/world/character.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/geometry.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include <catch.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace barricade;

// State types are value types: copyable, no identity (identity is the
// entity token — see character.hpp).
static_assert(std::is_copy_constructible_v<AgentState>);
static_assert(std::is_copy_constructible_v<CharacterState>);
static_assert(std::is_copy_constructible_v<CharacterDefinition>);

// A definition id is not an entity id: the mix-up must not compile
// (SIM-002 scope rule — definitions are data, never entities).
static_assert(!std::is_convertible_v<AgentDefinitionId, EntityId>);
static_assert(!std::is_convertible_v<AgentDefinitionId, CharacterId>);

namespace {

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// CCW 10×10 square at the origin. Edges:
/// 0: (0,0)→(10,0), 1: (10,0)→(10,10), 2: (10,10)→(0,10), 3: (0,10)→(0,0).
std::vector<Vec2> roomARing() { return {{0, 0}, {10, 0}, {10, 10}, {0, 10}}; }

/// 10×10 square to the right of A; shares A's edge 1 exactly.
std::vector<Vec2> roomBRing() {
  return {{10, 0}, {20, 0}, {20, 10}, {10, 10}};
}

/// Build a valid room definition or fail the test.
RoomDefinition makeRoom(const std::vector<Vec2> &vertices,
                        const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  return std::move(*def);
}

/// Register a room in a world's blueprint; no compile (tests never need the
/// compiled runtime — spawn validation reads the definition's ring).
RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name = "room") {
  const RoomDefinition def = makeRoom(vertices, name);
  RoomId id;
  REQUIRE(world.blueprint().addRoom(def, id) == Status::kOk);
  return id;
}

/// Add a character definition to a world's catalog; returns its id.
AgentDefinitionId addDefinition(WorldState &world,
                                const std::string &name = "Guard") {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(CharacterDefinition{name, CharacterProperties{}},
                               id) == Status::kOk);
  return id;
}

/// A world with one room (A) and one definition ("Guard").
struct Fixture {
  WorldState world;
  RoomId roomA;
  AgentDefinitionId guard;

  Fixture() : roomA(addRoom(world, roomARing(), "A")), guard(addDefinition(world)) {}
};

const Vec2 kInterior{5.0f, 5.0f}; ///< Centre of room A.

} // namespace

// ---------------------------------------------------------------------------
// Catalog: definition storage and id issuance
// ---------------------------------------------------------------------------

TEST_CASE("Catalog: ids issue from 1 ascending; add/get/has agree",
          "[character]") {
  AgentCatalog catalog;
  REQUIRE(catalog.definitionCount() == 0u);

  AgentDefinitionId first;
  REQUIRE(catalog.add(CharacterDefinition{"Guard", {}}, first) ==
          Status::kOk);
  REQUIRE(first == AgentDefinitionId(1));
  REQUIRE(first.valid());

  AgentDefinitionId second;
  REQUIRE(catalog.add(CharacterDefinition{"Thug", {}}, second) ==
          Status::kOk);
  REQUIRE(second == AgentDefinitionId(2));

  REQUIRE(catalog.definitionCount() == 2u);
  REQUIRE(catalog.has(first));
  REQUIRE(catalog.has(second));
  REQUIRE_FALSE(catalog.has(AgentDefinitionId(3)));
  REQUIRE_FALSE(catalog.has(AgentDefinitionId()));

  const CharacterDefinition *def = catalog.get<CharacterDefinition>(first);
  REQUIRE(def != nullptr);
  REQUIRE(def->name == "Guard");

  // Unknown ids answer null, never throw.
  REQUIRE(catalog.get<CharacterDefinition>(AgentDefinitionId(3)) == nullptr);
  REQUIRE(catalog.get<CharacterDefinition>(AgentDefinitionId()) == nullptr);
}

// ---------------------------------------------------------------------------
// Spawning (acceptance: "Characters can be spawned into a valid room/
// position")
// ---------------------------------------------------------------------------

TEST_CASE("Spawn: valid room/position yields a live character",
          "[character]") {
  Fixture fx;
  const std::size_t before = fx.world.entities().aliveCount();

  CharacterId id;
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, kInterior, id) ==
          Status::kOk);
  REQUIRE(id.valid());
  REQUIRE(fx.world.entities().valid(id));
  REQUIRE(fx.world.entities().aliveCount() == before + 1);

  // EntityCreated was enqueued on the world's bus (lifecycle bridge).
  REQUIRE(fx.world.events().pending() == 1u);

  const CharacterState *state = findCharacter(fx.world, id);
  REQUIRE(state != nullptr);
  REQUIRE(state->definition == fx.guard);
  REQUIRE(state->agent.room == fx.roomA);
  REQUIRE(state->agent.position.x == kInterior.x);
  REQUIRE(state->agent.position.y == kInterior.y);
}

TEST_CASE("Spawn: invalid inputs are rejected with no state change",
          "[character]") {
  Fixture fx;

  SECTION("unknown definition id") {
    CharacterId id;
    REQUIRE(spawnCharacter(fx.world, AgentDefinitionId(99), fx.roomA,
                           kInterior, id) == Status::kFailure);
    REQUIRE(fx.world.entities().aliveCount() == 0u);
    REQUIRE(fx.world.events().pending() == 0u);
    REQUIRE_FALSE(id.valid()); // out untouched
  }

  SECTION("invalid definition sentinel") {
    CharacterId id;
    REQUIRE(spawnCharacter(fx.world, AgentDefinitionId(), fx.roomA, kInterior,
                           id) == Status::kFailure);
    REQUIRE(fx.world.entities().aliveCount() == 0u);
  }

  SECTION("unknown room id") {
    CharacterId id;
    REQUIRE(spawnCharacter(fx.world, fx.guard, RoomId(99), kInterior, id) ==
            Status::kFailure);
    REQUIRE(fx.world.entities().aliveCount() == 0u);
    REQUIRE(fx.world.events().pending() == 0u);
  }

  SECTION("positions outside the strict interior are rejected") {
    const std::vector<std::pair<std::string, Vec2>> bad = {
        {"outside (left)", {-1.0f, 5.0f}},
        {"outside (far)", {100.0f, 100.0f}},
        {"on wall (bottom edge)", {5.0f, 0.0f}},
        {"on wall (right edge)", {10.0f, 5.0f}},
        {"on vertex (corner)", {0.0f, 0.0f}},
        {"on vertex (near corner)", {10.0f, 10.0f}},
        {"NaN x", {std::numeric_limits<float>::quiet_NaN(), 5.0f}},
        {"NaN y", {5.0f, std::numeric_limits<float>::quiet_NaN()}},
        {"inf x", {std::numeric_limits<float>::infinity(), 5.0f}},
        {"-inf y", {5.0f, -std::numeric_limits<float>::infinity()}},
    };
    for (const auto &[label, pos] : bad) {
      CAPTURE(label);
      CharacterId id;
      REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, pos, id) ==
              Status::kFailure);
      REQUIRE(fx.world.entities().aliveCount() == 0u);
      REQUIRE(fx.world.events().pending() == 0u);
    }
  }

  SECTION("failed spawns do not consume definition ids or leak slots") {
    for (int i = 0; i < 5; ++i) {
      CharacterId id;
      REQUIRE(spawnCharacter(fx.world, AgentDefinitionId(99), fx.roomA,
                             kInterior, id) == Status::kFailure);
    }
    REQUIRE(fx.world.entities().aliveCount() == 0u);
    // The next valid spawn still gets a fresh entity and works.
    CharacterId id;
    REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, kInterior, id) ==
            Status::kOk);
    REQUIRE(fx.world.entities().aliveCount() == 1u);
  }

  SECTION("the epsilon band around walls is pinned") {
    // pointOnSegment treats points within kGeometryEpsilon (1e-6 m) of a
    // wall as on-boundary, so pointInPolygon rejects them (strict-interior
    // semantics). Pin the band edges: a refactor that changed the band
    // width would silently change spawn acceptance without this.
    const float eps = kGeometryEpsilon;
    const std::vector<std::pair<std::string, Vec2>> boundary = {
        {"inside band (0.5·eps from wall)", {5.0f, 0.5f * eps}},
        {"exactly eps from wall", {5.0f, eps}},
        {"outside band, on the far side", {5.0f, -0.5f * eps}},
    };
    for (const auto &[label, pos] : boundary) {
      CAPTURE(label);
      CharacterId id;
      REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, pos, id) ==
              Status::kFailure);
    }
    REQUIRE(fx.world.entities().aliveCount() == 0u);

    // Just outside the band: accepted (strictly interior).
    CharacterId ok;
    REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA,
                           Vec2{5.0f, 2.0f * eps}, ok) == Status::kOk);
  }

  SECTION("edge-adjacent interior points are accepted") {
    // Just inside the strict-interior epsilon band: not on the boundary.
    const std::vector<Vec2> good = {{0.01f, 5.0f}, {5.0f, 9.99f},
                                    {0.01f, 0.01f}};
    for (const Vec2 &pos : good) {
      CharacterId id;
      REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, pos, id) ==
              Status::kOk);
    }
    REQUIRE(fx.world.entities().aliveCount() == 3u);
  }
}

TEST_CASE("Spawn: multiple characters share one definition", "[character]") {
  Fixture fx;
  const RoomId roomB = addRoom(fx.world, roomBRing(), "B");

  CharacterId a, b;
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, kInterior, a) ==
          Status::kOk);
  REQUIRE(spawnCharacter(fx.world, fx.guard, roomB, Vec2{15.0f, 5.0f}, b) ==
          Status::kOk);

  const CharacterState *stateA = findCharacter(fx.world, a);
  const CharacterState *stateB = findCharacter(fx.world, b);
  REQUIRE(stateA != nullptr);
  REQUIRE(stateB != nullptr);
  REQUIRE(stateA->definition == stateB->definition);
  // Independent runtime state: different rooms and positions.
  REQUIRE(stateA->agent.room == fx.roomA);
  REQUIRE(stateB->agent.room == roomB);
  REQUIRE_FALSE(stateA->agent.position.x == stateB->agent.position.x);

  // One catalog entry backs both (definition/runtime separation).
  REQUIRE(fx.world.catalog().definitionCount() == 1u);
}

// ---------------------------------------------------------------------------
// Location queries and updates (acceptance: "Character location can be
// queried and updated through controlled operations")
// ---------------------------------------------------------------------------

TEST_CASE("setLocation: valid move updates room and position atomically",
          "[character]") {
  Fixture fx;
  const RoomId roomB = addRoom(fx.world, roomBRing(), "B");

  CharacterId id;
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, kInterior, id) ==
          Status::kOk);

  REQUIRE(setLocation(fx.world, id, roomB, Vec2{15.0f, 5.0f}) ==
          Status::kOk);
  const CharacterState *state = findCharacter(fx.world, id);
  REQUIRE(state != nullptr);
  REQUIRE(state->agent.room == roomB);
  REQUIRE(state->agent.position.x == 15.0f);
  REQUIRE(state->agent.position.y == 5.0f);

  // Move back within the same room.
  REQUIRE(setLocation(fx.world, id, fx.roomA, Vec2{1.0f, 2.0f}) ==
          Status::kOk);
  state = findCharacter(fx.world, id);
  REQUIRE(state->agent.room == fx.roomA);
  REQUIRE(state->agent.position.x == 1.0f);
}

TEST_CASE("setLocation: invalid targets are rejected without state change",
          "[character]") {
  Fixture fx;
  const RoomId roomB = addRoom(fx.world, roomBRing(), "B");

  CharacterId id;
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, kInterior, id) ==
          Status::kOk);
  const CharacterState *before = findCharacter(fx.world, id);
  REQUIRE(before != nullptr);
  const RoomId roomBefore = before->agent.room;
  const Vec2 posBefore = before->agent.position;

  SECTION("unknown room") {
    REQUIRE(setLocation(fx.world, id, RoomId(99), kInterior) ==
            Status::kFailure);
  }
  SECTION("position outside the target room") {
    // roomB is valid, but (5,5) is inside roomA, not roomB.
    REQUIRE(setLocation(fx.world, id, roomB, Vec2{5.0f, 5.0f}) ==
            Status::kFailure);
  }
  SECTION("position on the target room's wall") {
    REQUIRE(setLocation(fx.world, id, roomB, Vec2{10.0f, 5.0f}) ==
            Status::kFailure);
  }
  SECTION("invalid token") {
    REQUIRE(setLocation(fx.world, CharacterId(), roomB, Vec2{15, 5}) ==
            Status::kFailure);
    REQUIRE(setLocation(fx.world, CharacterId(12345), roomB, Vec2{15, 5}) ==
            Status::kFailure);
  }

  // Every rejected move left the state untouched.
  const CharacterState *after = findCharacter(fx.world, id);
  REQUIRE(after != nullptr);
  REQUIRE(after->agent.room == roomBefore);
  REQUIRE(after->agent.position.x == posBefore.x);
  REQUIRE(after->agent.position.y == posBefore.y);
}

TEST_CASE("setLocation: rejects entities that are not characters",
          "[character]") {
  Fixture fx;
  // A plain entity (no components) — the token is live but carries no
  // CharacterState; a character operation must not act on it.
  const EntityId plain = fx.world.entities().create();
  const CharacterId forged(plain.raw()); // explicit: same raw value

  REQUIRE(setLocation(fx.world, forged, fx.roomA, kInterior) ==
          Status::kFailure);
  REQUIRE(findCharacter(fx.world, forged) == nullptr);
}

// ---------------------------------------------------------------------------
// Query fail-safety (registry validity posture)
// ---------------------------------------------------------------------------

TEST_CASE("Queries: invalid, stale, foreign and garbage tokens answer null",
          "[character]") {
  Fixture fx;

  CharacterId id;
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, kInterior, id) ==
          Status::kOk);

  SECTION("default and sentinel ids") {
    REQUIRE(findCharacter(fx.world, CharacterId()) == nullptr);
    REQUIRE(findCharacter(fx.world,
                          CharacterId(CharacterId::kInvalidRaw)) == nullptr);
  }

  SECTION("never-issued and garbage tokens") {
    REQUIRE(findCharacter(fx.world, CharacterId(4242)) == nullptr);
    REQUIRE(findCharacter(fx.world,
                          CharacterId(std::numeric_limits<std::uint64_t>::max() -
                                      1)) == nullptr);
  }

  SECTION("stale token after destroy") {
    REQUIRE(fx.world.entities().destroy(id) == Status::kOk);
    REQUIRE(findCharacter(fx.world, id) == nullptr);
    REQUIRE(setLocation(fx.world, id, fx.roomA, kInterior) ==
            Status::kFailure);
    REQUIRE(fx.world.entities().aliveCount() == 0u);
  }

  SECTION("slot reuse within the version window never aliases (see wrap test)") {
    REQUIRE(fx.world.entities().destroy(id) == Status::kOk);
    const EntityId reused = fx.world.entities().create();
    // Version bump on reuse: the new token differs from the old one
    // (pinned by test_entity_registry.cpp, within the documented
    // 4096-reuse version window — see the wrap stress test below), so
    // the old CharacterId cannot resolve to the new entity — and the new
    // entity carries no CharacterState either.
    REQUIRE(reused.raw() != id.raw());
    REQUIRE(fx.world.entities().valid(reused));
    REQUIRE(findCharacter(fx.world, id) == nullptr);
    REQUIRE(findCharacter(fx.world, CharacterId(reused.raw())) == nullptr);
  }

  SECTION("tokens from another world are per-registry, not portable") {
    // World B is fresh: world A's character token is not live there, so
    // every query answers null — liveness is per-registry, tokens carry
    // no cross-world provenance (SIM-002 forgeability posture).
    Fixture other;
    REQUIRE(findCharacter(other.world, id) == nullptr);
    REQUIRE(findAgent(other.world, id) == nullptr);
    REQUIRE(setLocation(other.world, id, other.roomA, kInterior) ==
            Status::kFailure);

    // Both worlds issue their first entity the same packed handle, so B's
    // plain entity aliases A's token value. Pin that queries still answer
    // from B's own registry: the entity is live there but carries no
    // CharacterState, so every character query stays null.
    const EntityId aliased = other.world.entities().create();
    REQUIRE(aliased.raw() == id.raw());
    REQUIRE(other.world.entities().valid(id)); // live — in B's registry
    REQUIRE(findCharacter(other.world, id) == nullptr);
    REQUIRE(findAgent(other.world, id) == nullptr);
    REQUIRE(setLocation(other.world, id, other.roomA, kInterior) ==
            Status::kFailure);
  }
}

TEST_CASE("Slot reuse: the version wrap is a documented limitation",
          "[character]") {
  // SIM-002 accepts a limit: entt's packed handle carries a 12-bit slot
  // version that wraps after enough reuses of one slot (documented in
  // entity_registry.hpp). Empirically (pinned below), churning a fresh
  // registry re-surfaces the original handle after ~4096 cycles — and an
  // old token then resolves again, silently referring to whatever entity
  // now occupies the slot. This test pins that the limitation exists
  // exactly as documented, so an entt upgrade (or a wider version field)
  // forces a revisit instead of quietly changing aliasing behaviour. It
  // is NOT a claim that old tokens are safe: long-session churn must not
  // rely on stale CharacterIds.
  Fixture fx;
  CharacterId first;
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, kInterior, first) ==
          Status::kOk);
  REQUIRE(fx.world.entities().destroy(first) == Status::kOk);

  // Churn until the slot's version wraps and the original handle is
  // handed out again (bounded search with margin over the empirical
  // ~4096 cycles). The wrap is only observable while the resurrected
  // entity is alive, so the check happens right after create().
  bool wrapped = false;
  for (int i = 0; i < 12000 && !wrapped; ++i) {
    const EntityId tmp = fx.world.entities().create();
    if (tmp.raw() == first.raw()) {
      wrapped = true;
      // The resurrected slot now carries the OLD token's exact handle.
      // Attach character state through the seam: the stale CharacterId
      // resolves to this entity's state — aliasing, demonstrated.
      entt::entity handle{};
      REQUIRE(EntityRegistry::tokenToEntt(tmp, handle));
      fx.world.entities().enttRegistry().emplace<CharacterState>(
          handle, CharacterState{fx.guard,
                                 AgentState{fx.roomA, Vec2{6.0f, 6.0f}}});
      break;
    }
    REQUIRE(fx.world.entities().destroy(tmp) == Status::kOk);
  }
  REQUIRE(wrapped); // version wrapped: the old handle is live again

  const CharacterState *state = findCharacter(fx.world, first);
  REQUIRE(state != nullptr);
  REQUIRE(state->agent.position.x == 6.0f); // the NEW entity's state
}

TEST_CASE("findAgent: resolves characters through the shared state", "[character]") {
  Fixture fx;
  CharacterId id;
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, kInterior, id) ==
          Status::kOk);

  // CharacterId upcasts to EntityId implicitly (SIM-001).
  const AgentState *agent = findAgent(fx.world, id);
  REQUIRE(agent != nullptr);
  const CharacterState *state = findCharacter(fx.world, id);
  REQUIRE(agent == &state->agent); // same object, composed not copied
  REQUIRE(agent->room == fx.roomA);

  // Non-character entities and bad tokens answer null.
  const EntityId plain = fx.world.entities().create();
  REQUIRE(findAgent(fx.world, plain) == nullptr);
  REQUIRE(findAgent(fx.world, EntityId()) == nullptr);
}

// ---------------------------------------------------------------------------
// Definition/runtime separation (acceptance: "Character definitions and
// runtime state are separate")
// ---------------------------------------------------------------------------

TEST_CASE("Definitions: state holds a reference, not data", "[character]") {
  Fixture fx;
  CharacterId a, b;
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, kInterior, a) ==
          Status::kOk);
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, Vec2{2.0f, 2.0f},
                         b) == Status::kOk);

  // Both reference the same catalog entry; the catalog hands out the same
  // immutable value to both readers.
  const CharacterState *stateA = findCharacter(fx.world, a);
  const CharacterState *stateB = findCharacter(fx.world, b);
  REQUIRE(fx.world.catalog().get<CharacterDefinition>(stateA->definition) ==
          fx.world.catalog().get<CharacterDefinition>(stateB->definition));
  REQUIRE(fx.world.catalog().get<CharacterDefinition>(stateA->definition)
              ->name == "Guard");

  // Moving one character changes only its runtime state.
  const RoomId roomB = addRoom(fx.world, roomBRing(), "B");
  REQUIRE(setLocation(fx.world, a, roomB, Vec2{15.0f, 5.0f}) == Status::kOk);
  REQUIRE(findCharacter(fx.world, a)->agent.room == roomB);
  REQUIRE(findCharacter(fx.world, b)->agent.room == fx.roomA);
  REQUIRE(fx.world.catalog().get<CharacterDefinition>(stateB->definition)
              ->name == "Guard");
}

// ---------------------------------------------------------------------------
// Determinism
// ---------------------------------------------------------------------------

TEST_CASE("Determinism: identical operation sequences yield identical state",
          "[character]") {
  auto run = [](WorldState &world) {
    const RoomId roomA = addRoom(world, roomARing(), "A");
    const AgentDefinitionId guard = addDefinition(world);
    CharacterId first, second;
    const bool ok1 =
        spawnCharacter(world, guard, roomA, Vec2{5, 5}, first) == Status::kOk;
    const bool ok2 =
        spawnCharacter(world, guard, roomA, Vec2{6, 6}, second) == Status::kOk;
    REQUIRE(ok1);
    REQUIRE(ok2);
    REQUIRE(setLocation(world, first, roomA, Vec2{7, 7}) == Status::kOk);
    // Render the full observable state — catalog and components — as a
    // comparable string.
    std::string report =
        "cat:" + std::to_string(world.catalog().definitionCount()) + ";";
    for (std::uint64_t d = 1; d <= 4; ++d) {
      if (const CharacterDefinition *def =
              world.catalog().get<CharacterDefinition>(AgentDefinitionId(d))) {
        report += std::to_string(d) + ":" + def->name + ";";
      }
    }
    for (EntityId probe(0); probe.raw() < 8;
         probe = EntityId(probe.raw() + 1)) {
      if (const CharacterState *state =
              findCharacter(world, CharacterId(probe.raw()))) {
        report += std::to_string(probe.raw()) + ":" +
                  std::to_string(state->definition.raw()) + ":" +
                  std::to_string(state->agent.room.raw()) + ":" +
                  std::to_string(state->agent.position.x) + ":" +
                  std::to_string(state->agent.position.y) + ";";
      }
    }
    return report;
  };

  WorldState world1, world2;
  const std::string r1 = run(world1);
  const std::string r2 = run(world2);
  REQUIRE_FALSE(r1.empty());
  REQUIRE(r1 == r2);
}