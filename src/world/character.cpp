// SIM-010: Character runtime state implementation. See character.hpp for
// the definition/runtime split, the location model and the controlled
// operations' contracts.

#include "barricade/world/character.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/geometry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/concealment.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

namespace barricade {
namespace {

/// \brief True iff the position is valid for the room: the room must be
/// registered and the position strictly inside its ring.
///
/// The single validation rule shared by spawnCharacter and setLocation,
/// so the two operations can never drift apart. Non-finite coordinates
/// (NaN/inf) fail here: pointInPolygon returns false for every non-finite
/// position — NaN fails all boundary and crossing comparisons, and the
/// ray-cast parity of a closed polygon rejects every infinite case
/// (pinned by tests/test_characters.cpp).
bool isPlaceableIn(const WorldState &world, RoomId room,
                   const Vec2 &position) noexcept {
  const RoomDefinition *definition = world.blueprint().room(room);
  if (definition == nullptr) {
    return false;
  }
  return pointInPolygon(position, definition->vertices());
}

} // namespace

Status spawnCharacter(WorldState &world, AgentDefinitionId definition,
                      RoomId room, const Vec2 &position, CharacterId &out) {
  // Validate first: nothing is mutated until every check passes, so a
  // failed spawn mints no entity, fires no event and leaks no slot.
  if (world.catalog().get<CharacterDefinition>(definition) == nullptr) {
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

  // State: components attach through the documented seam, never by
  // routing identity operations through it. SIM-012 (R1): the idle
  // MovementState is attached alongside the CharacterState and is never
  // detached — arrival, interruption and cancellation reset it to kIdle.
  // SIM-013 (R3): every character is spawned with the same-room senses —
  // the M1 capability set, attached here and never detached. Characters
  // attach no range entries: their vision gate reads the default
  // kPerceptionRange (SIM-040 D1/D3 — definition-authored senses are the
  // threats' authoring surface, ThreatSenses).
  world.entities().enttRegistry().emplace<CharacterState>(
      entity, CharacterState{definition, AgentState{room, position}});
  world.entities().enttRegistry().emplace<MovementState>(entity);
  world.entities().enttRegistry().emplace<Senses>(
      entity, Senses{{ObservationKind::kSameRoom}, {}});
  // SIM-045: the ConcealmentState is attached here and never detached
  // (the Senses/MovementState precedent): always attached, default NOT
  // hidden — spawning is not hiding. Concealment is runtime state: the
  // kHide action's completion sets it, and the three reveal paths
  // (concealment.hpp — room-changing movement, a landed attack, a
  // successful search) clear it.
  world.entities().enttRegistry().emplace<ConcealmentState>(entity);
  // SIM-014: the empty KnowledgeBase is attached here and never detached
  // (the Senses/MovementState precedent). It is updated only by the
  // installed knowledge subscriber (installKnowledge) — perception
  // publishes observations, this component is where they become belief.
  world.entities().enttRegistry().emplace<KnowledgeBase>(entity);
  // SIM-032: the uninjured, fresh PhysicalCondition is attached here and
  // never detached (the same family). It is the character's *current*
  // bodily state — runtime data, not authored definition content — and
  // moves only through applyConditionDelta (the module's single write
  // path). Condition is independent of attributes and personality: no
  // derivation runs here or anywhere (SIM-032 proposal §1.2).
  world.entities().enttRegistry().emplace<PhysicalCondition>(
      entity, PhysicalCondition::healthy());
  // SIM-033: the untroubled PsychologyState is attached here and never
  // detached (the same family). It is the character's *current* emotional
  // state — runtime data, not authored definition content — and moves only
  // through applyPsychologyDelta (the module's single write path). The
  // modulating fractions (bravery, emotional stability) are read from the
  // definition at rule time, never derived or copied here.
  world.entities().enttRegistry().emplace<PsychologyState>(
      entity, PsychologyState::calm());
  // SIM-035: the empty RelationshipMap is attached here and never
  // detached (the same family). It is the character's *directed social
  // state toward other agents* — runtime data, not authored definition
  // content — and moves only through applyRelationshipDelta (the module's
  // single write path). Entries are lazy: an absent pair is the neutral
  // all-zero relationship. The cleanup handler (installRelationships)
  // erases entries pointing at destroyed agents.
  world.entities().enttRegistry().emplace<RelationshipMap>(entity);

  // CharacterId <- EntityId: the raw values are identical, but the
  // conversion must be explicit — only the CharacterId -> EntityId
  // upcast exists (SIM-001); EntityId -> CharacterId does not compile.
  out = CharacterId(token.raw());
  return Status::kOk;
}

Status setLocation(WorldState &world, CharacterId id, RoomId room,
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
    // spawnCharacter's fail-safe shape.
    return Status::kFailure;
  }

  // The component check also guards against kind confusion: a live token
  // for a non-character entity (future threats, world objects) carries no
  // CharacterState and is rejected here.
  auto &registry = world.entities().enttRegistry();
  CharacterState *state = registry.try_get<CharacterState>(entity);
  if (state == nullptr) {
    return Status::kFailure;
  }

  // Atomic swap of the two location fields: the invariant
  // pointInPolygon(position, room.vertices()) was validated above and
  // holds after the assignment.
  state->agent.room = room;
  state->agent.position = position;
  return Status::kOk;
}

const CharacterState *findCharacter(const WorldState &world,
                                    CharacterId id) noexcept {
  if (!world.entities().valid(id)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return nullptr;
  }
  return world.entities().enttRegistry().try_get<CharacterState>(entity);
}

const AgentState *findAgent(const WorldState &world, EntityId id) noexcept {
  if (!world.entities().valid(id)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return nullptr;
  }
  const auto &registry = world.entities().enttRegistry();
  // Characters compose the shared state inside CharacterState; agent kinds
  // that attach a standalone AgentState are found directly — SIM-039's
  // threats are exactly that kind (threat.hpp "Location model"), so this
  // resolves them with no change.
  if (const CharacterState *character =
          registry.try_get<CharacterState>(entity)) {
    return &character->agent;
  }
  return registry.try_get<AgentState>(entity);
}

const AttributeSet *findAttributeSet(const WorldState &world,
                                     EntityId id) noexcept {
  // The findCharacter chain, plus the catalog hop: the attributes live in
  // the definition, so the query resolves the reference and reads through
  // it. Fail-safe at every step (the header's contract).
  if (!world.entities().valid(id)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return nullptr;
  }
  const auto &registry = world.entities().enttRegistry();
  // The state arm (SIM-039's promised extension): characters compose the
  // definition reference inside CharacterState; threats carry a standalone
  // ThreatState beside their AgentState. Both resolve through the same
  // signature; everything else answers null. No path attaches both states
  // (the two spawns are the only attach sites, and destroy removes the
  // whole entity), so the arm order is a convention, not a resolution
  // rule.
  if (const CharacterState *state =
          registry.try_get<CharacterState>(entity)) {
    // The catalog is append-only and spawn validated the definition, so a
    // live character's definition always resolves; the null check keeps the
    // fail-safe posture should that ever stop holding.
    const CharacterDefinition *definition =
        world.catalog().get<CharacterDefinition>(state->definition);
    if (definition == nullptr) {
      return nullptr;
    }
    return &definition->properties.attributes;
  }
  if (const ThreatState *state = registry.try_get<ThreatState>(entity)) {
    const ThreatDefinition *definition =
        world.catalog().get<ThreatDefinition>(state->definition);
    if (definition == nullptr) {
      return nullptr;
    }
    return &definition->properties.attributes;
  }
  return nullptr;
}

std::array<float, kAttributeCount> attributeFractionsOf(const WorldState &world,
                                                        EntityId id) noexcept {
  // The centralised resolution (SIM-036 D1): the findAttributeSet chain
  // plus the one scale rule, per kind in kAllAttributes order. Fail-closed
  // to the neutral fractions — an unresolvable agent is average, never
  // extreme, and every centred consumer formula is exact at neutral.
  std::array<float, kAttributeCount> fractions{};
  fractions.fill(0.5f);
  const AttributeSet *attributes = findAttributeSet(world, id);
  if (attributes == nullptr) {
    return fractions;
  }
  for (const AttributeKind kind : kAllAttributes) {
    fractions[static_cast<std::size_t>(kind)] =
        attributeFraction(attributes->get(kind));
  }
  return fractions;
}

const PersonalityDefinition *findPersonalityDefinition(const WorldState &world,
                                                       EntityId id) noexcept {
  // The findAttributeSet chain: the personality lives in the definition,
  // so the query resolves the reference and reads through it. Fail-safe at
  // every step (the header's contract).
  if (!world.entities().valid(id)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return nullptr;
  }
  const CharacterState *state =
      world.entities().enttRegistry().try_get<CharacterState>(entity);
  if (state == nullptr) {
    return nullptr;
  }
  // The catalog is append-only and spawn validated the definition, so a
  // live character's definition always resolves; the null check keeps the
  // fail-safe posture should that ever stop holding.
  const CharacterDefinition *definition =
      world.catalog().get<CharacterDefinition>(state->definition);
  if (definition == nullptr) {
    return nullptr;
  }
  return &definition->properties.personality;
}

} // namespace barricade