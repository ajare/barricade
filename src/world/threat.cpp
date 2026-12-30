// SIM-039: Threat definitions and runtime state implementation; SIM-040
// (D6) replaced the fixed same-room senses attach with the authored
// ThreatSenses mapping. See threat.hpp for the definition/runtime split,
// the standalone-AgentState location model, the spawn component set and
// the controlled operations' contracts.

#include "barricade/world/threat.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/geometry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp" // AgentState — included directly,
                                         // not via world_state.hpp's transitive
                                         // chain (include-what-you-use).
#include "barricade/world/concealment.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <cmath>

namespace barricade {
namespace {

/// \brief True iff the position is valid for the room: the room must be
/// registered and the position strictly inside its ring.
///
/// The strict-interior invariant is character.hpp's (spawnCharacter/
/// setLocation); this module applies the same rule. Deliberately a private
/// validation rule of this module, not a shared export — the movement.cpp
/// precedent ("duplicated here because it is deliberately a private
/// validation rule of each module"). Non-finite coordinates fail here:
/// pointInPolygon returns false for every non-finite position.
bool isPlaceableIn(const WorldState &world, RoomId room,
                   const Vec2 &position) noexcept {
  const RoomDefinition *definition = world.blueprint().room(room);
  if (definition == nullptr) {
    return false;
  }
  return pointInPolygon(position, definition->vertices());
}

} // namespace

Status spawnThreat(WorldState &world, AgentDefinitionId definition,
                   RoomId room, const Vec2 &position, ThreatId &out) {
  // Validate first: nothing is mutated until every check passes, so a
  // failed spawn mints no entity, fires no event and leaks no slot. The
  // catalog's variant makes the kind check structural: a character
  // definition id (or any unknown id) answers null here.
  const ThreatDefinition *authored =
      world.catalog().get<ThreatDefinition>(definition);
  if (authored == nullptr) {
    return Status::kFailure;
  }
  if (!isPlaceableIn(world, room, position)) {
    return Status::kFailure;
  }

  // Identity: the registry is the only door for entity creation (SIM-002).
  const EntityId token = world.entities().create();

  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(token, entity)) {
    // Unreachable for issued tokens (registry invariant, pinned by
    // tests/test_entity_registry.cpp). If it ever happened, roll the
    // identity back: the matched EntityCreated/EntityDestroyed pair the
    // registry fires keeps observers consistent (the validation-failure
    // promise in the header is about pre-create checks, which never reach
    // this point).
    world.entities().destroy(token);
    return Status::kFailure;
  }

  // State: components attach through the documented seam, never by routing
  // identity operations through it. The kind marker and its definition
  // reference first; the location is the standalone AgentState beside it —
  // the shape findAgent reserves for future agent kinds (threat.hpp "Location
  // model"), so kind-agnostic systems read it without a kind check.
  // retreatFrom starts invalid (no withdrawal owed — SIM-044's record is
  // set at the first attack resolution); the explicit member keeps the
  // aggregate init complete (the second-member warning).
  world.entities().enttRegistry().emplace<ThreatState>(
      entity, ThreatState{definition, EntityId{}});
  world.entities().enttRegistry().emplace<AgentState>(
      entity, AgentState{room, position});
  // SIM-012 (R1): the idle MovementState is attached alongside and is never
  // detached — threats move through the same movement infrastructure
  // (SIM-043 drives it; the character-side write path is setLocation's, and
  // setThreatLocation is this kind's).
  world.entities().enttRegistry().emplace<MovementState>(entity);
  // SIM-013 (R3) + SIM-040 (D6): the runtime senses are mapped from the
  // definition's authored ThreatSenses, fail-closed at the authoring
  // boundary — a sense is wired iff its flag is true and its range is
  // finite and positive; anything else means "no such sense" (the
  // ThreatSenses doctrine), and the garbage never reaches a detection
  // gate. The component is attached regardless (always present, never
  // detached): a threat that authors no senses gets an empty Senses
  // component — in the observer set, detecting nothing.
  Senses senses;
  const ThreatSenses &source = authored->properties.senses;
  if (source.vision && std::isfinite(source.visionRange) &&
      source.visionRange > 0.0f) {
    senses.kinds.push_back(ObservationKind::kSameRoom);
    senses.ranges[ObservationKind::kSameRoom] = source.visionRange;
  }
  if (source.hearing && std::isfinite(source.hearingRange) &&
      source.hearingRange > 0.0f) {
    senses.kinds.push_back(ObservationKind::kHearing);
    senses.ranges[ObservationKind::kHearing] = source.hearingRange;
  }
  world.entities().enttRegistry().emplace<Senses>(entity, senses);
  // SIM-045: the ConcealmentState is attached here and never detached
  // (the Senses/MovementState precedent): always attached, default NOT
  // hidden — threats conceal on exactly the same binary rule as
  // characters (concealment.hpp), and the search contest treats both
  // kinds alike (the observables seam is kind-agnostic).
  world.entities().enttRegistry().emplace<ConcealmentState>(entity);
  // SIM-014: the empty KnowledgeBase is attached here and never detached
  // (the Senses/MovementState precedent). SIM-041's threat content —
  // detected characters, last-known positions, heard disturbances —
  // arrives through the knowledge system's own component-based handlers,
  // with no attach-side change; the ticket's new surface is read-side
  // (recentHearings, knowledge.hpp — SIM-041 D1/D2).
  world.entities().enttRegistry().emplace<KnowledgeBase>(entity);
  // SIM-043 (Q1-A / D7-A): the healthy PhysicalCondition is attached here
  // and never detached — the same component and the same healthy() shape
  // spawnCharacter uses. This is the condition gate's landing: with the
  // component present, the single fail-closed rule (conditionPermitsAction)
  // decides for threats exactly as it does for characters — threats tire
  // under exertion and refuse gated kinds at the same thresholds. No
  // exemption overload was added (the nullable contract stays fail-closed;
  // D7-B was not taken).
  world.entities().enttRegistry().emplace<PhysicalCondition>(
      entity, PhysicalCondition::healthy());
  // The remaining character-family runtime components (PsychologyState,
  // RelationshipMap) are deliberately absent: their modules' write paths
  // are character-kind-guarded and no ticket requires them on a threat
  // (threat.hpp "Component set at spawn"). The fail-closed resolvers
  // answer null for them until a ticket extends a guard (SIM-044's
  // threat-damage decision is the named revisit).

  // ThreatId <- EntityId: the raw values are identical, but the conversion
  // must be explicit — only the ThreatId -> EntityId upcast exists
  // (SIM-001); EntityId -> ThreatId does not compile.
  out = ThreatId(token.raw());
  return Status::kOk;
}

const ThreatState *findThreat(const WorldState &world, ThreatId id) noexcept {
  if (!world.entities().valid(id)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return nullptr;
  }
  return world.entities().enttRegistry().try_get<ThreatState>(entity);
}

const ThreatDefinition *findThreatDefinition(const WorldState &world,
                                             ThreatId id) noexcept {
  // The findThreat chain, then the catalog hop: the ThreatState's
  // definition reference resolves through the catalog, whose variant
  // answers null for a wrong-kind or unknown id (the spawnThreat
  // check's shape). Fail-closed end to end: null for invalid, stale,
  // foreign or garbage tokens, for live non-threat entities, and for a
  // dangling definition reference (unreachable from spawnThreat —
  // which validates against the catalog — but answered safely anyway).
  const ThreatState *state = findThreat(world, id);
  if (state == nullptr) {
    return nullptr;
  }
  return world.catalog().get<ThreatDefinition>(state->definition);
}

Status setThreatLocation(WorldState &world, ThreatId id, RoomId room,
                         const Vec2 &position) {
  // Validate before touching anything: room/position first, then the
  // entity. All checks are reads.
  if (!isPlaceableIn(world, room, position)) {
    return Status::kFailure;
  }
  if (!world.entities().valid(id)) {
    return Status::kFailure;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    // valid() already implies the token converts; kept for symmetry with
    // spawnThreat's fail-safe shape.
    return Status::kFailure;
  }

  // The kind guard both ways (threat.hpp "setThreatLocation"): the entity
  // must carry a ThreatState (a character token — or any non-threat kind —
  // is rejected; characters move through setLocation) and its standalone
  // AgentState (present by the spawn invariant; the null check keeps the
  // fail-safe posture should that ever stop holding).
  auto &registry = world.entities().enttRegistry();
  if (registry.try_get<ThreatState>(entity) == nullptr) {
    return Status::kFailure;
  }
  AgentState *state = registry.try_get<AgentState>(entity);
  if (state == nullptr) {
    return Status::kFailure;
  }

  // Atomic swap of the two location fields: the invariant
  // pointInPolygon(position, room.vertices()) was validated above and
  // holds after the assignment.
  state->room = room;
  state->position = position;
  return Status::kOk;
}

} // namespace barricade