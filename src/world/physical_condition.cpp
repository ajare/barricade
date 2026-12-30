// SIM-032: Physical condition implementation. See physical_condition.hpp
// for the single-home design (the rule, the execution question, the
// mutation path), the mid-route ruling and the module's boundaries.
// SIM-043 (Q1-A): the mutation path and the resolver are agent-scoped —
// threats attach a healthy condition at spawn and tire like characters.

#include "barricade/world/physical_condition.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <cmath>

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
  // Agent-scoped (SIM-043): the kind guard is agent-shape — findAgent
  // resolves characters' composed and threats' standalone AgentState
  // alike. A live non-agent entity carries no AgentState and fails
  // fail-safe.
  if (findAgent(world, id) == nullptr) {
    return nullptr;
  }
  return world.entities().enttRegistry().try_get<PhysicalCondition>(entity);
}

// ---------------------------------------------------------------------------
// The mutation path
// ---------------------------------------------------------------------------

Status applyConditionDelta(WorldState &world, AgentId id,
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
  // Agent-scoped (SIM-043 Q1-A): live agent of any kind — characters'
  // composed and threats' standalone AgentState alike.
  if (findAgent(world, id) == nullptr) {
    return Status::kFailure;
  }
  PhysicalCondition *condition =
      world.entities().enttRegistry().try_get<PhysicalCondition>(entity);
  if (condition == nullptr) {
    return Status::kFailure; // Unreachable for spawned agents (SIM-043).
  }

  const ConditionValue before = condition->get(dimension);
  const PhysicalCondition updated = condition->withDelta(dimension, delta);
  const ConditionValue after = updated.get(dimension);
  if (before == after) {
    // The delta landed at a boundary the agent already sits at (or is
    // zero): the clamping rule ran, nothing changed, nothing announced —
    // the event's name is a promise that something moved.
    return Status::kOk;
  }
  *condition = updated;
  world.events().publish(
      PhysicalConditionChanged{EntityId(id.raw()), dimension, before, after});
  return Status::kOk;
}

Status applyActionConditionEffects(WorldState &world, AgentId id,
                                   ActionKind kind) {
  // SIM-036 D8: strength scales exertion at this single mutation path —
  // the executor's two call sites need no change, because they already
  // route here. Positive (exertion) deltas scale by the agent's own
  // exertionScale (attributeFractionsOf — fail-closed to the neutral set,
  // which is exactly × 1.0); negative (recovery) deltas pass unscaled —
  // recovery is the reserved treatment channel (SIM-051), not
  // strength-governed exertion. Rounding: lround (half away from zero),
  // exact at the neutral scale (delta × 1.0 ⇒ lround(delta) ⇒ the shipped
  // delta — no drift for the unauthored majority).
  const float scale =
      exertionScale(attributeFractionsOf(world, id)
                        [static_cast<std::size_t>(AttributeKind::kStrength)]);
  // Each entry routes through the operation — the clamping and event
  // rules are applyConditionDelta's, not duplicated here.
  for (const ConditionEffect &effect :
       kActionConditionEffects[static_cast<std::size_t>(kind)]) {
    ConditionValue delta = effect.delta;
    if (delta > 0) {
      delta = static_cast<ConditionValue>(
          std::lround(static_cast<float>(delta) * scale));
    }
    const Status status = applyConditionDelta(world, id, effect.dimension, delta);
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