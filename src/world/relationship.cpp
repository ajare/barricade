// SIM-035: Relationships implementation. See relationship.hpp for the
// single-home design (the value, the component, the write path, the
// queries and the cleanup handler) and the module's boundaries.

#include "barricade/world/relationship.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/world_state.hpp"

#include <algorithm>
#include <entt/entity/registry.hpp>
#include <vector>

namespace barricade {

namespace {

/// \brief The entities holding a \c RelationshipMap, ascending token order.
///
/// The SIM-012 determinism rule (the \c knowledgeHolders shape): entt's
/// iteration order depends on the create/destroy history, so every walk
/// that could ever become observable sorts explicitly. Only characters
/// carry the component (spawn-attached, SIM-035), so this walk cannot
/// silently widen. (The helper is a convention, not an API — it stays
/// local.)
std::vector<EntityId> relationshipHolders(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  std::vector<EntityId> out;
  auto view = registry.view<RelationshipMap>();
  for (const entt::entity entity : view) {
    out.push_back(EntityRegistry::tokenFromEntt(entity));
  }
  std::sort(out.begin(), out.end());
  return out;
}

/// \brief The holder's live \c RelationshipMap, or \c nullptr.
///
/// The mutable sibling of \c findRelationshipMap (the
/// \c findKnowledgeMutable shape): validity-checked, never throws, never
/// UB. The cleanup handler's write route; character-scoped by construction
/// (only characters carry the component, so the kind guard the public
/// query applies is already implied by holder membership).
RelationshipMap *findRelationshipMapMutable(WorldState &world,
                                            EntityId id) noexcept {
  if (!world.entities().valid(id)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return nullptr;
  }
  return world.entities().enttRegistry().try_get<RelationshipMap>(entity);
}

} // namespace

// ---------------------------------------------------------------------------
// The queries
// ---------------------------------------------------------------------------

const RelationshipMap *findRelationshipMap(const WorldState &world,
                                           EntityId id) noexcept {
  if (!world.entities().valid(id)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return nullptr;
  }
  const auto &registry = world.entities().enttRegistry();
  // Character-scoped: a live non-character entity carries no
  // CharacterState (the same kind guard findPsychologyState uses).
  if (registry.try_get<CharacterState>(entity) == nullptr) {
    return nullptr;
  }
  return registry.try_get<RelationshipMap>(entity);
}

const Relationship *findRelationship(const WorldState &world, EntityId from,
                                     EntityId to) noexcept {
  const RelationshipMap *map = findRelationshipMap(world, from);
  if (map == nullptr) {
    return nullptr;
  }
  const auto entry = map->outgoing.find(to);
  if (entry == map->outgoing.end()) {
    return nullptr; // Absence is neutral (the lazy-entry rule).
  }
  // The target-liveness re-check (the knowledge double-safety posture):
  // an entry pointing at a destroyed agent is inert even where
  // installRelationships was never called. The packed generational token
  // makes the hazard structural — a reused slot mints a different token
  // (the entt version bits differ), so the stale entry can never alias
  // the new occupant.
  if (!world.entities().valid(to)) {
    return nullptr;
  }
  return &entry->second;
}

// ---------------------------------------------------------------------------
// The mutation path
// ---------------------------------------------------------------------------

Status applyRelationshipDelta(WorldState &world, EntityId from, EntityId to,
                              RelationshipDimension dimension,
                              RelationshipValue delta) {
  // Validate first (the applyPsychologyDelta shape): token, kind guards,
  // component — nothing is mutated until every check passes, so a failed
  // operation changes no state and fires no event.
  if (!world.entities().valid(from) || !world.entities().valid(to)) {
    return Status::kFailure;
  }
  if (from == to) {
    // A self-relationship is a programming error (the holder's own map
    // entry for itself): rejected like any invalid input.
    return Status::kFailure;
  }
  entt::entity holderEntity{};
  entt::entity targetEntity{};
  if (!EntityRegistry::tokenToEntt(from, holderEntity) ||
      !EntityRegistry::tokenToEntt(to, targetEntity)) {
    return Status::kFailure;
  }
  auto &registry = world.entities().enttRegistry();
  // Kind guards: the holder must be a character (only characters own a
  // RelationshipMap). The target may be any live agent — SIM-103 widens
  // the target from characters to agents via findAgent (SIM-039's
  // recorded extension point: authored relationships involving threats;
  // a validation change, never a signature change). Non-agents (rooms,
  // bare entities) still fail closed.
  if (registry.try_get<CharacterState>(holderEntity) == nullptr ||
      findAgent(world, to) == nullptr) {
    return Status::kFailure;
  }
  RelationshipMap *map = registry.try_get<RelationshipMap>(holderEntity);
  if (map == nullptr) {
    return Status::kFailure;
  }

  // The clamping rule runs exactly once (Relationship::withDelta — the
  // definition exists exactly once); the entry is created lazily by the
  // first write that actually moves a value. A no-op materialises nothing:
  // absence stays neutral rather than becoming a stored zero.
  const auto entry = map->outgoing.find(to);
  const Relationship current =
      (entry == map->outgoing.end()) ? Relationship::neutral() : entry->second;
  const RelationshipValue before = current.get(dimension);
  const Relationship updated = current.withDelta(dimension, delta);
  const RelationshipValue after = updated.get(dimension);
  if (before == after) {
    // The delta landed at a boundary the pair already sits at (or is
    // zero): the clamping rule ran, nothing changed, nothing announced —
    // the event's name is a promise that something moved.
    return Status::kOk;
  }
  // insert_or_assign, not operator[]: the mapped value has a private
  // default constructor (the validate-once posture), so the map must not
  // default-construct a slot — and no slot should ever exist unassigned.
  map->outgoing.insert_or_assign(to, updated);
  world.events().publish(
      RelationshipChanged{from, to, dimension, before, after});
  return Status::kOk;
}

// ---------------------------------------------------------------------------
// The event-driven surface
// ---------------------------------------------------------------------------

void installRelationships(WorldState &world) {
  // The EntityDestroyed handler (the knowledge proposal D1 precedent):
  // drop the destroyed token from every holder's map. A registry-integrity
  // measure rather than gameplay — agents would otherwise hold entries for
  // agents that no longer exist. The queries stay honest even without the
  // install (findRelationship re-validates the target's liveness); the
  // handler is what keeps the maps clean and the iteration surface (the
  // cohesion scan's) free of dead tokens.
  world.events().subscribe<EntityDestroyed>(
      [](const EntityDestroyed &event, WorldState &world) {
        for (const EntityId holder : relationshipHolders(world)) {
          if (RelationshipMap *map =
                  findRelationshipMapMutable(world, holder)) {
            map->outgoing.erase(event.entity);
          }
        }
      });
}

} // namespace barricade