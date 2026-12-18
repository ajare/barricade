// SIM-032: Physical condition implementation. See physical_condition.hpp
// for the single-home design (the rule, the execution question, the
// mutation path), the mid-route ruling and the module's boundaries.

#include "barricade/world/physical_condition.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

namespace barricade {

// ---------------------------------------------------------------------------
// The query
// ---------------------------------------------------------------------------

const PhysicalCondition *findPhysicalCondition(const WorldState &world,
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
  // CharacterState (the same kind guard findMovement uses).
  if (registry.try_get<CharacterState>(entity) == nullptr) {
    return nullptr;
  }
  return registry.try_get<PhysicalCondition>(entity);
}

// ---------------------------------------------------------------------------
// The mutation path
// ---------------------------------------------------------------------------

Status applyConditionDelta(WorldState &world, CharacterId id,
                           PhysicalDimension dimension,
                           ConditionValue delta) {
  // Validate first (the setLocation shape): token, kind guard, component —
  // nothing is mutated until every check passes, so a failed operation
  // changes no state and fires no event.
  if (!world.entities().valid(id)) {
    return Status::kFailure;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return Status::kFailure;
  }
  auto &registry = world.entities().enttRegistry();
  if (registry.try_get<CharacterState>(entity) == nullptr) {
    return Status::kFailure;
  }
  PhysicalCondition *condition = registry.try_get<PhysicalCondition>(entity);
  if (condition == nullptr) {
    return Status::kFailure;
  }

  const ConditionValue before = condition->get(dimension);
  const PhysicalCondition updated = condition->withDelta(dimension, delta);
  const ConditionValue after = updated.get(dimension);
  if (before == after) {
    // The delta landed at a boundary the character already sits at (or is
    // zero): the clamping rule ran, nothing changed, nothing announced —
    // the event's name is a promise that something moved.
    return Status::kOk;
  }
  *condition = updated;
  world.events().publish(
      PhysicalConditionChanged{EntityId(id.raw()), dimension, before, after});
  return Status::kOk;
}

Status applyActionConditionEffects(WorldState &world, CharacterId id,
                                   ActionKind kind) {
  // Each entry routes through the operation — the clamping and event
  // rules are applyConditionDelta's, not duplicated here.
  for (const ConditionEffect &effect :
       kActionConditionEffects[static_cast<std::size_t>(kind)]) {
    const Status status =
        applyConditionDelta(world, id, effect.dimension, effect.delta);
    if (status != Status::kOk) {
      return status;
    }
  }
  return Status::kOk;
}

// ---------------------------------------------------------------------------
// The execution question
// ---------------------------------------------------------------------------

bool actionPossibleNow(const WorldState &world, EntityId agent,
                       ActionKind kind) noexcept {
  // Fail-closed through the nullable overload: an agent whose condition
  // cannot be resolved cannot be proven able.
  return conditionPermitsAction(findPhysicalCondition(world, agent), kind);
}

} // namespace barricade