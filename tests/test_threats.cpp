// SIM-039: Threat definitions and runtime state tests.
//
// Covers the ticket's acceptance criteria: threats spawn into valid
// room/position through validate-first operations (a failed validation mints
// no entity and fires no event), threat variety is authored definition data —
// attributes, capabilities, senses — with no per-archetype code, and threats
// coexist with characters through the shared agent infrastructure (the
// AgentCatalog variant, the standalone AgentState arm of findAgent, the
// EntityId resolver signatures). Also covers the fail-safe query posture, the
// character-family resolvers' fail-closed answers for threats, the
// setThreatLocation kind guard both ways, definition lifetime and
// determinism. ThreatDetected emission and the authored-senses mapping are
// SIM-040's and tested in test_threat_perception.cpp (the spawn-component
// pin here covers the fail-closed empty mapping). See
// docs/proposals/sim-039-threat-definitions.md and
// docs/systems/threats.md.

#include "barricade/world/threat.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include <catch.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace barricade;

// State and definition types are value types: copyable, no identity
// (identity is the entity token — see threat.hpp).
static_assert(std::is_copy_constructible_v<ThreatState>);
static_assert(std::is_copy_constructible_v<ThreatDefinition>);
static_assert(std::is_copy_constructible_v<ThreatProperties>);
static_assert(std::is_copy_constructible_v<ThreatCapabilities>);
static_assert(std::is_copy_constructible_v<ThreatSenses>);

// A ThreatId IS an EntityId (SIM-001 subtype relationship): the upcast
// compiles; the reverse does not — not every entity is a threat.
static_assert(std::is_convertible_v<ThreatId, EntityId>);
static_assert(!std::is_convertible_v<EntityId, ThreatId>);

// A definition id is an entity id of neither kind: the mix-up must not
// compile (SIM-002 scope rule — definitions are data, never entities).
static_assert(!std::is_convertible_v<AgentDefinitionId, EntityId>);
static_assert(!std::is_convertible_v<AgentDefinitionId, ThreatId>);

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
AgentDefinitionId addCharacterDefinition(WorldState &world,
                                         const std::string &name = "Guard") {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(CharacterDefinition{name, CharacterProperties{}},
                               id) == Status::kOk);
  return id;
}

/// Add a threat definition to a world's catalog; returns its id.
AgentDefinitionId addThreatDefinition(WorldState &world,
                                      const std::string &name = "Stalker",
                                      ThreatProperties properties = {}) {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(ThreatDefinition{name, std::move(properties)},
                               id) == Status::kOk);
  return id;
}

/// A world with room A, one character definition ("Guard") and one threat
/// definition ("Stalker") — the coexistence fixture.
struct Fixture {
  WorldState world;
  RoomId roomA;
  AgentDefinitionId guard;   ///< Character definition (neutral properties).
  AgentDefinitionId stalker; ///< Threat definition (neutral properties).

  Fixture()
      : roomA(addRoom(world, roomARing(), "A")),
        guard(addCharacterDefinition(world)),
        stalker(addThreatDefinition(world)) {}
};

const Vec2 kInterior{5.0f, 5.0f}; ///< Centre of room A.

/// A validated NON-neutral attribute set (kAllAttributes order: bravery,
/// intelligence, awareness, strength, agility, stealth, leadership).
AttributeSet stalkerAttributes() {
  auto set = AttributeSet::tryCreate({10, 90, 80, 20, 70, 95, 5});
  REQUIRE(set.has_value());
  return std::move(*set);
}

/// A second authored set, deliberately different (character-side).
AttributeSet heroAttributes() {
  auto set = AttributeSet::tryCreate({100, 25, 50, 75, 0, 50, 50});
  REQUIRE(set.has_value());
  return std::move(*set);
}

/// The entity's entt handle or test failure (the documented seam).
entt::entity enttHandle(EntityId id) {
  entt::entity handle{};
  REQUIRE(EntityRegistry::tokenToEntt(id, handle));
  return handle;
}

} // namespace

// ---------------------------------------------------------------------------
// Spawning (acceptance: "Threats can be spawned into a valid room/position")
// ---------------------------------------------------------------------------

TEST_CASE("spawnThreat: valid room/position yields a live threat", "[threat]") {
  Fixture fx;
  const std::size_t before = fx.world.entities().aliveCount();

  ThreatId id;
  REQUIRE(spawnThreat(fx.world, fx.stalker, fx.roomA, kInterior, id) ==
          Status::kOk);
  REQUIRE(id.valid());
  REQUIRE(fx.world.entities().valid(id));
  REQUIRE(fx.world.entities().aliveCount() == before + 1);

  // EntityCreated was enqueued on the world's bus (lifecycle bridge).
  REQUIRE(fx.world.events().pending() == 1u);

  // The kind marker and its definition reference (definition/runtime split:
  // the state holds the id by value; the catalog holds the data).
  const ThreatState *state = findThreat(fx.world, id);
  REQUIRE(state != nullptr);
  REQUIRE(state->definition == fx.stalker);
  const ThreatDefinition *def =
      fx.world.catalog().get<ThreatDefinition>(state->definition);
  REQUIRE(def != nullptr);
  REQUIRE(def->name == "Stalker");

  // Location model (threat.hpp): the standalone AgentState component —
  // findAgent resolves it with no change and no kind check, and the pointer
  // is the component itself, not a copy.
  const AgentState *agent = findAgent(fx.world, id);
  REQUIRE(agent != nullptr);
  REQUIRE(agent->room == fx.roomA);
  REQUIRE(agent->position.x == kInterior.x);
  REQUIRE(agent->position.y == kInterior.y);
  REQUIRE(agent ==
          fx.world.entities().enttRegistry()
              .try_get<AgentState>(enttHandle(id)));

  // The M1 agent-infrastructure component set: the Senses component —
  // attached always, never detached — mapped from the definition's authored
  // ThreatSenses (SIM-040 D6). The fixture's stalker authors no senses, so
  // the mapping is fail-closed: empty kinds, empty ranges, the threat
  // detects nothing. (The authored-mapping batteries live in
  // test_threat_perception.cpp.) Plus the empty KnowledgeBase (SIM-014).
  const Senses *senses = findSenses(fx.world, id);
  REQUIRE(senses != nullptr);
  REQUIRE(senses->kinds.empty());
  REQUIRE(senses->ranges.empty());

  const KnowledgeBase *knowledge = findKnowledge(fx.world, id);
  REQUIRE(knowledge != nullptr);
  REQUIRE(knowledge->known.empty());
  REQUIRE(knowledge->observations.empty());
  REQUIRE(knowledge->knownRooms.empty());

  // The idle MovementState (SIM-012 R1 — always present, never detached).
  // SIM-043: findMovement is agent-scoped (the merged movement walk), so
  // the public query resolves the threat's movement state directly — no
  // entt seam needed — and it is idle at spawn; the threat-driven movement
  // path (SIM-043) drives it from here.
  const MovementState *movement = findMovement(fx.world, id);
  REQUIRE(movement != nullptr);
  REQUIRE(movement->status == MovementStatus::kIdle);
}

TEST_CASE("spawnThreat: invalid inputs are rejected with no state change",
          "[threat]") {
  Fixture fx;

  SECTION("a character definition id is rejected (variant type safety)") {
    // The catalog's variant makes the mix-up structural: get<ThreatDefinition>
    // answers null for a CharacterDefinition id — a rejected get, not a
    // misread (character.hpp AgentCatalog).
    ThreatId id;
    REQUIRE(spawnThreat(fx.world, fx.guard, fx.roomA, kInterior, id) ==
            Status::kFailure);
    REQUIRE(fx.world.entities().aliveCount() == 0u);
    REQUIRE(fx.world.events().pending() == 0u);
    REQUIRE_FALSE(id.valid()); // out untouched
  }

  SECTION("unknown definition id") {
    ThreatId id;
    REQUIRE(spawnThreat(fx.world, AgentDefinitionId(99), fx.roomA, kInterior,
                        id) == Status::kFailure);
    REQUIRE(fx.world.entities().aliveCount() == 0u);
    REQUIRE(fx.world.events().pending() == 0u);
    REQUIRE_FALSE(id.valid()); // out untouched
  }

  SECTION("invalid definition sentinel") {
    ThreatId id;
    REQUIRE(spawnThreat(fx.world, AgentDefinitionId(), fx.roomA, kInterior,
                        id) == Status::kFailure);
    REQUIRE(fx.world.entities().aliveCount() == 0u);
  }

  SECTION("unknown room id") {
    ThreatId id;
    REQUIRE(spawnThreat(fx.world, fx.stalker, RoomId(99), kInterior, id) ==
            Status::kFailure);
    REQUIRE(fx.world.entities().aliveCount() == 0u);
    REQUIRE(fx.world.events().pending() == 0u);
  }

  SECTION("positions outside the strict interior are rejected") {
    // The same strict-interior rule as spawnCharacter (character.hpp),
    // applied identically by spawnThreat (threat.hpp "Behaviour").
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
      ThreatId id;
      REQUIRE(spawnThreat(fx.world, fx.stalker, fx.roomA, pos, id) ==
              Status::kFailure);
      REQUIRE(fx.world.entities().aliveCount() == 0u);
      REQUIRE(fx.world.events().pending() == 0u);
      REQUIRE_FALSE(id.valid());
    }
  }

  SECTION("failed spawns do not consume definition ids or leak slots") {
    for (int i = 0; i < 5; ++i) {
      ThreatId id;
      REQUIRE(spawnThreat(fx.world, AgentDefinitionId(99), fx.roomA, kInterior,
                          id) == Status::kFailure);
    }
    REQUIRE(fx.world.entities().aliveCount() == 0u);
    // The next valid spawn still gets a fresh entity and works.
    ThreatId id;
    REQUIRE(spawnThreat(fx.world, fx.stalker, fx.roomA, kInterior, id) ==
            Status::kOk);
    REQUIRE(fx.world.entities().aliveCount() == 1u);
  }
}

TEST_CASE("spawnThreat: multiple threats share one definition", "[threat]") {
  Fixture fx;
  const RoomId roomB = addRoom(fx.world, roomBRing(), "B");

  ThreatId a, b;
  REQUIRE(spawnThreat(fx.world, fx.stalker, fx.roomA, kInterior, a) ==
          Status::kOk);
  REQUIRE(spawnThreat(fx.world, fx.stalker, roomB, Vec2{15.0f, 5.0f}, b) ==
          Status::kOk);

  const ThreatState *stateA = findThreat(fx.world, a);
  const ThreatState *stateB = findThreat(fx.world, b);
  REQUIRE(stateA != nullptr);
  REQUIRE(stateB != nullptr);
  REQUIRE(stateA->definition == stateB->definition);
  // Independent runtime state: different rooms and positions.
  REQUIRE(findAgent(fx.world, a)->room == fx.roomA);
  REQUIRE(findAgent(fx.world, b)->room == roomB);
  // One catalog entry backs both (definition/runtime separation).
  REQUIRE(fx.world.catalog().definitionCount() == 2u); // guard + stalker
}

// ---------------------------------------------------------------------------
// Query fail-safety (registry validity posture — the findCharacter analogue)
// ---------------------------------------------------------------------------

TEST_CASE("findThreat: invalid, stale, foreign and garbage tokens answer null",
          "[threat]") {
  Fixture fx;

  ThreatId id;
  REQUIRE(spawnThreat(fx.world, fx.stalker, fx.roomA, kInterior, id) ==
          Status::kOk);

  SECTION("default and sentinel ids") {
    REQUIRE(findThreat(fx.world, ThreatId()) == nullptr);
    REQUIRE(findThreat(fx.world,
                       ThreatId(ThreatId::kInvalidRaw)) == nullptr);
  }

  SECTION("never-issued and garbage tokens") {
    REQUIRE(findThreat(fx.world, ThreatId(4242)) == nullptr);
    REQUIRE(findThreat(fx.world, ThreatId(std::numeric_limits<std::uint64_t>::
                                                          max() -
                                                  1)) == nullptr);
  }

  SECTION("a character entity is not a threat (kind guard)") {
    // The raw value of a live character, reinterpreted as a ThreatId: the
    // entity is valid but carries no ThreatState, so the answer is null —
    // the same posture findCharacter takes on threat entities.
    CharacterId character;
    REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, Vec2{2.0f, 2.0f},
                           character) == Status::kOk);
    REQUIRE(findThreat(fx.world, ThreatId(character.raw())) == nullptr);

    // A plain entity (no components) likewise.
    const EntityId plain = fx.world.entities().create();
    REQUIRE(findThreat(fx.world, ThreatId(plain.raw())) == nullptr);
  }

  SECTION("stale token after destroy") {
    REQUIRE(fx.world.entities().destroy(id) == Status::kOk);
    REQUIRE(findThreat(fx.world, id) == nullptr);
    REQUIRE(setThreatLocation(fx.world, id, fx.roomA, kInterior) ==
            Status::kFailure);
    REQUIRE(fx.world.entities().aliveCount() == 0u);
  }
}

// ---------------------------------------------------------------------------
// Coexistence (acceptance criterion 4: "Characters and threats coexist...")
// ---------------------------------------------------------------------------

TEST_CASE("Coexistence: characters and threats resolve through the shared "
          "infrastructure",
          "[threat]") {
  Fixture fx;

  // A character and a threat with deliberately different authored attribute
  // sets, spawned into the same room.
  CharacterProperties characterProps;
  characterProps.attributes = heroAttributes();
  AgentDefinitionId hero;
  REQUIRE(fx.world.catalog().add(CharacterDefinition{"Hero", characterProps},
                                   hero) == Status::kOk);

  ThreatProperties threatProps;
  threatProps.attributes = stalkerAttributes();
  AgentDefinitionId spectre;
  REQUIRE(fx.world.catalog().add(ThreatDefinition{"Spectre", threatProps},
                                   spectre) == Status::kOk);

  CharacterId character;
  ThreatId threat;
  REQUIRE(spawnCharacter(fx.world, hero, fx.roomA, kInterior, character) ==
          Status::kOk);
  REQUIRE(spawnThreat(fx.world, spectre, fx.roomA, Vec2{2.0f, 7.0f}, threat) ==
          Status::kOk);

  // findAgent resolves BOTH kinds through one signature: the character's
  // composed AgentState (same object, not a copy) and the threat's
  // standalone AgentState component directly.
  const CharacterState *characterState = findCharacter(fx.world, character);
  REQUIRE(characterState != nullptr);
  const AgentState *characterAgent = findAgent(fx.world, character);
  REQUIRE(characterAgent == &characterState->agent);

  const AgentState *threatAgent = findAgent(fx.world, threat);
  REQUIRE(threatAgent != nullptr);
  REQUIRE(threatAgent->room == fx.roomA);
  REQUIRE(threatAgent->position.x == 2.0f);
  REQUIRE(threatAgent->position.y == 7.0f);

  // findAttributeSet resolves both kinds through the same EntityId
  // signature (SIM-039's promised extension — no signature change); each
  // resolves its OWN definition's authored set.
  const AttributeSet *characterAttrs = findAttributeSet(fx.world, character);
  const AttributeSet *threatAttrs = findAttributeSet(fx.world, threat);
  REQUIRE(characterAttrs != nullptr);
  REQUIRE(threatAttrs != nullptr);
  REQUIRE(*characterAttrs == heroAttributes());
  REQUIRE(*threatAttrs == stalkerAttributes());
  // Character attributes are unaffected by the threat's resolution.
  REQUIRE_FALSE(*characterAttrs == *threatAttrs);

  // attributeFractionsOf works for threats: the authored values as [0, 1]
  // fractions in kAllAttributes order (10→0.10 … 5→0.05).
  const std::array<float, kAttributeCount> threatFractions = {
      0.10f, 0.90f, 0.80f, 0.20f, 0.70f, 0.95f, 0.05f};
  REQUIRE(attributeFractionsOf(fx.world, threat) == threatFractions);
  // … and still for characters (100→1.0, 25→0.25, 50→0.5, 75→0.75, 0→0.0).
  const std::array<float, kAttributeCount> characterFractions = {
      1.0f, 0.25f, 0.5f, 0.75f, 0.0f, 0.5f, 0.5f};
  REQUIRE(attributeFractionsOf(fx.world, character) == characterFractions);

  // The observables seam resolves both kinds (perception.hpp: the two paths
  // findAgent reads — composed and standalone AgentState), deduplicated and
  // sorted: exactly the two agents.
  const std::vector<EntityId> observables = findObservables(fx.world);
  REQUIRE(observables.size() == 2u);
  REQUIRE(std::find(observables.begin(), observables.end(),
                    EntityId(character.raw())) != observables.end());
  REQUIRE(std::find(observables.begin(), observables.end(),
                    EntityId(threat.raw())) != observables.end());

  // The kind guards hold the other way: a threat token does not resolve as
  // a character, and vice versa (the cross-domain construction is explicit —
  // the type system rejects an implicit ThreatId → CharacterId).
  REQUIRE(findCharacter(fx.world, CharacterId(threat.raw())) == nullptr);
  REQUIRE(findThreat(fx.world, ThreatId(character.raw())) == nullptr);
}

// ---------------------------------------------------------------------------
// Variety is data (acceptance criteria 2+3: "Threat definitions support
// varying attributes, capabilities and senses"; "avoid one hard-coded
// subclass per monster archetype")
// ---------------------------------------------------------------------------

TEST_CASE("Variety is data: distinct authored definitions resolve distinctly",
          "[threat]") {
  Fixture fx;

  // Two threat definitions with different capabilities, senses and
  // attributes — authored data, no type hierarchy.
  ThreatProperties attackerProps;
  attackerProps.attributes = stalkerAttributes();
  attackerProps.capabilities.canAttack = true;
  attackerProps.capabilities.canGuard = true;
  attackerProps.senses.vision = true;
  attackerProps.senses.visionRange = 12.0f;
  attackerProps.senses.hearing = true;
  attackerProps.senses.hearingRange = 6.0f;

  ThreatProperties watcherProps;
  watcherProps.capabilities.canSearch = true;
  watcherProps.capabilities.canRetreat = true;
  watcherProps.senses.vision = true;
  watcherProps.senses.visionRange = 3.0f;
  // (watcher keeps the default neutral attributes and no hearing.)

  const AgentDefinitionId attacker =
      addThreatDefinition(fx.world, "Attacker", attackerProps);
  const AgentDefinitionId watcher =
      addThreatDefinition(fx.world, "Watcher", watcherProps);

  ThreatId attackerId, watcherId;
  REQUIRE(spawnThreat(fx.world, attacker, fx.roomA, kInterior, attackerId) ==
          Status::kOk);
  REQUIRE(spawnThreat(fx.world, watcher, fx.roomA, Vec2{2.0f, 2.0f},
                      watcherId) == Status::kOk);

  // Both resolve through the same catalog signature — their authored content
  // round-trips intact.
  const ThreatDefinition *attackerDef =
      fx.world.catalog().get<ThreatDefinition>(attacker);
  const ThreatDefinition *watcherDef =
      fx.world.catalog().get<ThreatDefinition>(watcher);
  REQUIRE(attackerDef != nullptr);
  REQUIRE(watcherDef != nullptr);
  REQUIRE(attackerDef->name == "Attacker");
  REQUIRE(watcherDef->name == "Watcher");

  REQUIRE(attackerDef->properties.attributes == stalkerAttributes());
  REQUIRE(attackerDef->properties.capabilities.canAttack);
  REQUIRE_FALSE(attackerDef->properties.capabilities.canHide);
  REQUIRE_FALSE(attackerDef->properties.capabilities.canRetreat);
  REQUIRE_FALSE(attackerDef->properties.capabilities.canSearch);
  REQUIRE(attackerDef->properties.capabilities.canGuard);
  REQUIRE(attackerDef->properties.senses.vision);
  REQUIRE(attackerDef->properties.senses.visionRange == 12.0f);
  REQUIRE(attackerDef->properties.senses.hearing);
  REQUIRE(attackerDef->properties.senses.hearingRange == 6.0f);

  REQUIRE(watcherDef->properties.attributes == AttributeSet::neutral());
  REQUIRE_FALSE(watcherDef->properties.capabilities.canAttack);
  REQUIRE_FALSE(watcherDef->properties.capabilities.canHide);
  REQUIRE(watcherDef->properties.capabilities.canRetreat);
  REQUIRE(watcherDef->properties.capabilities.canSearch);
  REQUIRE_FALSE(watcherDef->properties.capabilities.canGuard);
  REQUIRE(watcherDef->properties.senses.vision);
  REQUIRE(watcherDef->properties.senses.visionRange == 3.0f);
  REQUIRE_FALSE(watcherDef->properties.senses.hearing);
  REQUIRE(watcherDef->properties.senses.hearingRange == 0.0f);

  // SIM-040 D6: authored senses are wired at spawn — the runtime Senses
  // component mirrors the definition's ThreatSenses (fail-closed per
  // sense). The attacker authored vision (12 m) and hearing (6 m): both
  // kinds are possessed, both ranges are the authored values.
  const Senses *attackerSenses = findSenses(fx.world, attackerId);
  REQUIRE(attackerSenses != nullptr);
  REQUIRE(attackerSenses->kinds.size() == 2u);
  REQUIRE(attackerSenses->has(ObservationKind::kSameRoom));
  REQUIRE(attackerSenses->has(ObservationKind::kHearing));
  REQUIRE(attackerSenses->rangeFor(ObservationKind::kSameRoom) == 12.0f);
  REQUIRE(attackerSenses->rangeFor(ObservationKind::kHearing) == 6.0f);

  // The runtime state resolves through the catalog, not through copied data:
  // both threats' definitions are exactly the catalog entries.
  const ThreatState *attackerState = findThreat(fx.world, attackerId);
  const ThreatState *watcherState = findThreat(fx.world, watcherId);
  REQUIRE(attackerState != nullptr);
  REQUIRE(watcherState != nullptr);
  REQUIRE(attackerState->definition == attacker);
  REQUIRE(watcherState->definition == watcher);
  // Each threat's attributes resolve through the shared signature — the
  // watcher's are the authored neutral set (0.5 fractions), not the
  // attacker's.
  const std::array<float, kAttributeCount> neutralFractions{
      0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f};
  REQUIRE(attributeFractionsOf(fx.world, watcherId) == neutralFractions);
  REQUIRE(attributeFractionsOf(fx.world, attackerId) != neutralFractions);
}

TEST_CASE("Defaults: ThreatProperties is all-false / neutral until authored",
          "[threat]") {
  const ThreatProperties props; // default-constructed

  // Attributes: the neutral set (all-50, "average across the board").
  REQUIRE(props.attributes == AttributeSet::neutral());
  for (const AttributeKind kind : kAllAttributes) {
    CAPTURE(static_cast<int>(kind));
    REQUIRE(props.attributes.get(kind) == kNeutralAttributeValue);
  }

  // Capabilities: every flag false — the fail-closed direction for a
  // capability a system has not yet earned.
  REQUIRE_FALSE(props.capabilities.canAttack);
  REQUIRE_FALSE(props.capabilities.canHide);
  REQUIRE_FALSE(props.capabilities.canRetreat);
  REQUIRE_FALSE(props.capabilities.canSearch);
  REQUIRE_FALSE(props.capabilities.canGuard);

  // Senses: zero/false means "no such sense" (SIM-040's fail-closed input).
  REQUIRE_FALSE(props.senses.vision);
  REQUIRE(props.senses.visionRange == 0.0f);
  REQUIRE_FALSE(props.senses.hearing);
  REQUIRE(props.senses.hearingRange == 0.0f);
}

// ---------------------------------------------------------------------------
// Resolver posture (fail-closed for the character-family components)
// ---------------------------------------------------------------------------

TEST_CASE("Resolver posture: character-family resolvers fail closed on "
          "threats except condition (SIM-043 Q1-A)",
          "[threat]") {
  Fixture fx;

  ThreatId threat;
  REQUIRE(spawnThreat(fx.world, fx.stalker, fx.roomA, kInterior, threat) ==
          Status::kOk);
  CharacterId character;
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, Vec2{2.0f, 2.0f},
                         character) == Status::kOk);

  // SIM-043 Q1-A: a threat now carries a healthy PhysicalCondition
  // (spawnThreat attaches it — the condition gate's landing), so
  // findPhysicalCondition resolves it. The remaining character-family
  // components (PersonalityState, PsychologyState, RelationshipMap) are
  // still absent and the fail-closed resolvers answer null — for threats
  // that lack the component AND for the kind guard; either way the answer
  // is null, never UB. (ThreatId upcasts to EntityId implicitly — SIM-001.)
  REQUIRE(findPersonalityDefinition(fx.world, threat) == nullptr);
  const PhysicalCondition *threatCondition =
      findPhysicalCondition(fx.world, threat);
  REQUIRE(threatCondition != nullptr);
  REQUIRE(*threatCondition == PhysicalCondition::healthy());
  REQUIRE(findPsychologyState(fx.world, threat) == nullptr);
  REQUIRE(findRelationshipMap(fx.world, threat) == nullptr);

  // The contrast: the same resolvers answer non-null for a spawned
  // character — the nulls above are the threat's posture, not a broken
  // resolver.
  REQUIRE(findPersonalityDefinition(fx.world, character) != nullptr);
  REQUIRE(findPhysicalCondition(fx.world, character) != nullptr);
  REQUIRE(findPsychologyState(fx.world, character) != nullptr);
  REQUIRE(findRelationshipMap(fx.world, character) != nullptr);

  // The Senses component IS present on a threat (attached always, SIM-013
  // R3) and resolves through the EntityId signature — but the fixture's
  // stalker authors no senses, so the SIM-040 D6 mapping is fail-closed:
  // empty kinds. Component presence is not capability possession.
  const Senses *senses = findSenses(fx.world, threat);
  REQUIRE(senses != nullptr);
  REQUIRE(senses->kinds.empty());
}

// ---------------------------------------------------------------------------
// Location updates (the setLocation analogue)
// ---------------------------------------------------------------------------

TEST_CASE("setThreatLocation: valid move updates room and position atomically",
          "[threat]") {
  Fixture fx;
  const RoomId roomB = addRoom(fx.world, roomBRing(), "B");

  ThreatId id;
  REQUIRE(spawnThreat(fx.world, fx.stalker, fx.roomA, kInterior, id) ==
          Status::kOk);

  REQUIRE(setThreatLocation(fx.world, id, roomB, Vec2{15.0f, 5.0f}) ==
          Status::kOk);
  // findAgent (the kind-agnostic read) sees the new location.
  const AgentState *agent = findAgent(fx.world, id);
  REQUIRE(agent != nullptr);
  REQUIRE(agent->room == roomB);
  REQUIRE(agent->position.x == 15.0f);
  REQUIRE(agent->position.y == 5.0f);
  // The kind marker and definition reference are untouched by the move.
  REQUIRE(findThreat(fx.world, id) != nullptr);
  REQUIRE(findThreat(fx.world, id)->definition == fx.stalker);
  const ThreatDefinition *stalkerEntry =
      fx.world.catalog().get<ThreatDefinition>(fx.stalker);
  REQUIRE(stalkerEntry != nullptr);
  REQUIRE(stalkerEntry->name == "Stalker");

  // Move back within the same room.
  REQUIRE(setThreatLocation(fx.world, id, fx.roomA, Vec2{1.0f, 2.0f}) ==
          Status::kOk);
  agent = findAgent(fx.world, id);
  REQUIRE(agent->room == fx.roomA);
  REQUIRE(agent->position.x == 1.0f);
  REQUIRE(agent->position.y == 2.0f);
}

TEST_CASE("setThreatLocation: invalid targets are rejected without state "
          "change",
          "[threat]") {
  Fixture fx;
  const RoomId roomB = addRoom(fx.world, roomBRing(), "B");

  ThreatId id;
  REQUIRE(spawnThreat(fx.world, fx.stalker, fx.roomA, kInterior, id) ==
          Status::kOk);
  const AgentState *before = findAgent(fx.world, id);
  REQUIRE(before != nullptr);
  const RoomId roomBefore = before->room;
  const Vec2 posBefore = before->position;

  SECTION("unknown room") {
    REQUIRE(setThreatLocation(fx.world, id, RoomId(99), kInterior) ==
            Status::kFailure);
  }
  SECTION("position outside the target room") {
    // roomB is valid, but (5,5) is inside roomA, not roomB.
    REQUIRE(setThreatLocation(fx.world, id, roomB, Vec2{5.0f, 5.0f}) ==
            Status::kFailure);
  }
  SECTION("position on the target room's wall") {
    REQUIRE(setThreatLocation(fx.world, id, roomB, Vec2{10.0f, 5.0f}) ==
            Status::kFailure);
  }
  SECTION("position non-finite") {
    REQUIRE(setThreatLocation(fx.world, id, fx.roomA,
                              Vec2{std::numeric_limits<float>::quiet_NaN(),
                                   5.0f}) == Status::kFailure);
  }
  SECTION("invalid tokens") {
    REQUIRE(setThreatLocation(fx.world, ThreatId(), roomB, Vec2{15, 5}) ==
            Status::kFailure);
    REQUIRE(setThreatLocation(fx.world, ThreatId(12345), roomB, Vec2{15, 5}) ==
            Status::kFailure);
  }
  SECTION("a character entity is not a threat (kind guard both ways)") {
    // Characters move through setLocation; a threat operation never acts on
    // a non-threat entity — the character's raw value as a ThreatId is
    // rejected.
    CharacterId character;
    REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, Vec2{2.0f, 2.0f},
                           character) == Status::kOk);
    REQUIRE(setThreatLocation(fx.world, ThreatId(character.raw()), roomB,
                              Vec2{15.0f, 5.0f}) == Status::kFailure);
    // The character's own state is untouched.
    REQUIRE(findCharacter(fx.world, character)->agent.room == fx.roomA);

    // A plain entity (live token, no components) likewise.
    const EntityId plain = fx.world.entities().create();
    REQUIRE(setThreatLocation(fx.world, ThreatId(plain.raw()), roomB,
                              Vec2{15.0f, 5.0f}) == Status::kFailure);
  }

  // Every rejected move left the state untouched — atomicity: room AND
  // position are both unchanged (they swap atomically or not at all).
  const AgentState *after = findAgent(fx.world, id);
  REQUIRE(after != nullptr);
  REQUIRE(after->room == roomBefore);
  REQUIRE(after->position.x == posBefore.x);
  REQUIRE(after->position.y == posBefore.y);
}

// ---------------------------------------------------------------------------
// Definition lifetime (definitions outlive instances)
// ---------------------------------------------------------------------------

TEST_CASE("Definition lifetime: destroy removes state; the catalog entry "
          "outlives",
          "[threat]") {
  Fixture fx;

  ThreatId id;
  REQUIRE(spawnThreat(fx.world, fx.stalker, fx.roomA, kInterior, id) ==
          Status::kOk);
  REQUIRE(fx.world.entities().destroy(id) == Status::kOk);

  // The entity and all its components are gone; no dangling.
  REQUIRE(findThreat(fx.world, id) == nullptr);
  REQUIRE(findAgent(fx.world, id) == nullptr);
  REQUIRE(fx.world.entities().aliveCount() == 0u);

  // The catalog entry is untouched (definition/runtime separation): it
  // still resolves, with its authored content intact.
  REQUIRE(fx.world.catalog().definitionCount() == 2u); // guard + stalker
  const ThreatDefinition *def =
      fx.world.catalog().get<ThreatDefinition>(fx.stalker);
  REQUIRE(def != nullptr);
  REQUIRE(def->name == "Stalker");
  REQUIRE(def->properties.attributes == AttributeSet::neutral());

  // A second threat can spawn from the same definition afterwards.
  ThreatId again;
  REQUIRE(spawnThreat(fx.world, fx.stalker, fx.roomA, kInterior, again) ==
          Status::kOk);
  REQUIRE(findThreat(fx.world, again) != nullptr);
  REQUIRE(findThreat(fx.world, again)->definition == fx.stalker);
}

// ---------------------------------------------------------------------------
// Determinism
// ---------------------------------------------------------------------------

TEST_CASE("Determinism: mixed character/threat adds issue sequential ids",
          "[threat]") {
  // Issuance is one ascending counter across BOTH variant alternatives
  // (character.hpp AgentCatalog): ids are deterministic in add order.
  AgentCatalog catalog;
  AgentDefinitionId c1, t1, c2, t2;
  REQUIRE(catalog.add(CharacterDefinition{"Guard", {}}, c1) == Status::kOk);
  REQUIRE(catalog.add(ThreatDefinition{"Stalker", {}}, t1) == Status::kOk);
  REQUIRE(catalog.add(CharacterDefinition{"Thug", {}}, c2) == Status::kOk);
  REQUIRE(catalog.add(ThreatDefinition{"Watcher", {}}, t2) == Status::kOk);
  REQUIRE(c1 == AgentDefinitionId(1));
  REQUIRE(t1 == AgentDefinitionId(2));
  REQUIRE(c2 == AgentDefinitionId(3));
  REQUIRE(t2 == AgentDefinitionId(4));
  REQUIRE(catalog.definitionCount() == 4u);
  REQUIRE(catalog.has(c1));
  REQUIRE(catalog.has(t1));
  REQUIRE(catalog.has(c2));
  REQUIRE(catalog.has(t2));

  // The variant's type safety: each id resolves as its own kind only — a
  // character id answers null as a ThreatDefinition and vice versa (the
  // structural kind check spawnThreat/spawnCharacter rely on).
  REQUIRE(catalog.get<CharacterDefinition>(c1)->name == "Guard");
  REQUIRE(catalog.get<ThreatDefinition>(c1) == nullptr);
  REQUIRE(catalog.get<ThreatDefinition>(t1)->name == "Stalker");
  REQUIRE(catalog.get<CharacterDefinition>(t1) == nullptr);
  REQUIRE(catalog.get<CharacterDefinition>(c2)->name == "Thug");
  REQUIRE(catalog.get<ThreatDefinition>(c2) == nullptr);
  REQUIRE(catalog.get<ThreatDefinition>(t2)->name == "Watcher");
  REQUIRE(catalog.get<CharacterDefinition>(t2) == nullptr);

  // Two worlds running the identical mixed operation sequence produce
  // identical observable state (catalog contents + spawned agents).
  auto run = [](WorldState &world) {
    const RoomId roomA = addRoom(world, roomARing(), "A");
    AgentDefinitionId guard, stalker;
    REQUIRE(world.catalog().add(CharacterDefinition{"Guard", {}}, guard) ==
            Status::kOk);
    REQUIRE(world.catalog().add(ThreatDefinition{"Stalker", {}}, stalker) ==
            Status::kOk);
    CharacterId character;
    ThreatId threat;
    REQUIRE(spawnCharacter(world, guard, roomA, Vec2{5, 5}, character) ==
            Status::kOk);
    REQUIRE(spawnThreat(world, stalker, roomA, Vec2{6, 6}, threat) ==
            Status::kOk);
    REQUIRE(setThreatLocation(world, threat, roomA, Vec2{7, 7}) ==
            Status::kOk);
    // Render the full observable state — catalog and components — as a
    // comparable string.
    std::string report =
        "cat:" + std::to_string(world.catalog().definitionCount()) + ";";
    for (std::uint64_t d = 1; d <= 2; ++d) {
      const AgentDefinitionId id(d);
      if (const CharacterDefinition *def =
              world.catalog().get<CharacterDefinition>(id)) {
        report += std::to_string(d) + ":c:" + def->name + ";";
      }
      if (const ThreatDefinition *def =
              world.catalog().get<ThreatDefinition>(id)) {
        report += std::to_string(d) + ":t:" + def->name + ";";
      }
    }
    for (EntityId probe(0); probe.raw() < 8;
         probe = EntityId(probe.raw() + 1)) {
      if (const AgentState *agent = findAgent(world, probe)) {
        report += std::to_string(probe.raw()) + ":" +
                  std::to_string(agent->room.raw()) + ":" +
                  std::to_string(agent->position.x) + ":" +
                  std::to_string(agent->position.y) + ";";
      }
      if (const ThreatState *state =
              findThreat(world, ThreatId(probe.raw()))) {
        report += std::to_string(probe.raw()) + ":def:" +
                  std::to_string(state->definition.raw()) + ";";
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

// ---------------------------------------------------------------------------
// Perceptual liveness (SIM-039 proposal D5's recorded consequence,
// authored-driven since SIM-040 D6)
// ---------------------------------------------------------------------------

TEST_CASE("Perceptual liveness: an authored threat observes from spawn "
          "through the shipped pipeline",
          "[threat]") {
  // The shipped perception and knowledge systems are component-based, not
  // kind-based: updatePerception collects every Senses holder, and the
  // ObservationMade handler writes every KnowledgeBase holder. So a threat
  // whose authored senses wired a capability (SIM-040 D6) is an observer
  // through the existing pipeline from spawn. Every *acting* system stays
  // character-guarded (that is SIM-043+'s territory); this test pins the
  // observer side only. The fixture's neutral stalker authors no senses
  // and observes nothing — the fail-closed half is pinned in the spawn
  // and resolver-posture cases above and in test_threat_perception.cpp.
  Fixture fx;
  fx.world.environment().compile(fx.world.blueprint());
  // The ObservationMade -> KnowledgeBase handler is installed explicitly
  // (the fixture/harness does not auto-install; the test_decision_loop /
  // test_objective_scoring precedent) — without it the events fire into
  // nothing and the KB stays empty.
  installKnowledge(fx.world);

  ThreatProperties seeingProps;
  seeingProps.senses.vision = true;
  seeingProps.senses.visionRange = 10.0f;
  const AgentDefinitionId seer =
      addThreatDefinition(fx.world, "Seer", seeingProps);

  CharacterId hero;
  REQUIRE(spawnCharacter(fx.world, fx.guard, fx.roomA, Vec2{4.0f, 5.0f},
                         hero) == Status::kOk);
  ThreatId stalkerId;
  REQUIRE(spawnThreat(fx.world, seer, fx.roomA, Vec2{6.0f, 5.0f},
                      stalkerId) == Status::kOk);

  updatePerception(fx.world);
  // The event bus is deferred (event_bus.hpp): publish enqueues, and the
  // knowledge resolver — the simulation's belief-installation phase
  // (knowledge.hpp's resolveObservations) — delivers. A direct pipeline
  // call must resolve explicitly; this mirrors the per-step order a
  // stepped run drives.
  resolveObservations(fx.world);

  // The threat observed the character: the observation sits in the threat's
  // KnowledgeBase channel history, stamped with the character as observed.
  const KnowledgeBase *threatKb =
      findKnowledge(fx.world, static_cast<EntityId>(stalkerId));
  REQUIRE(threatKb != nullptr);
  bool threatSawHero = false;
  for (const Observation &obs : threatKb->observations) {
    if (obs.observed == static_cast<EntityId>(hero)) {
      threatSawHero = true;
      REQUIRE(obs.observer == static_cast<EntityId>(stalkerId));
      REQUIRE(obs.room == fx.roomA);
    }
  }
  REQUIRE(threatSawHero);

  // The symmetric M1 behaviour: the character observed the threat too (the
  // pipeline was kind-agnostic in both directions before SIM-039; it stays
  // so — the record shape's EntityId observer/observed was built for it).
  const KnowledgeBase *heroKb =
      findKnowledge(fx.world, static_cast<EntityId>(hero));
  REQUIRE(heroKb != nullptr);
  bool heroSawThreat = false;
  for (const Observation &obs : heroKb->observations) {
    if (obs.observed == static_cast<EntityId>(stalkerId)) {
      heroSawThreat = true;
    }
  }
  REQUIRE(heroSawThreat);
}