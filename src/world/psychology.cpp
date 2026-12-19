// SIM-033: Psychology implementation. See psychology.hpp for the
// single-home design (the component, the accumulation channel, the
// recovery rule, the system, the queries) and the module's boundaries.

#include "barricade/world/psychology.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/personality.hpp"
#include "barricade/world/world_state.hpp"

#include <algorithm>
#include <cmath>
#include <entt/entity/registry.hpp>
#include <vector>

namespace barricade {

namespace {

/// Every live character as a \c CharacterId, in ascending order.
///
/// The SIM-012 determinism rule (the decision_loop / objective_generation
/// precedent): entt's iteration order depends on the create/destroy
/// history, so every walk that could ever become observable sorts
/// explicitly. \c CharacterState is the character-ness marker — every
/// character carries it (spawn-attached), so this walk cannot silently
/// widen. (The helper is a convention, not an API — it stays local.)
std::vector<CharacterId> liveCharacters(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  std::vector<CharacterId> out;
  auto view = registry.view<CharacterState>();
  for (const entt::entity entity : view) {
    out.push_back(CharacterId(EntityRegistry::tokenFromEntt(entity).raw()));
  }
  std::sort(out.begin(), out.end());
  return out;
}

/// The agent's bravery as a [0, 1] fraction, fail-closed 0.0f.
///
/// Resolved through \c findAttributeSet (the centralised access path —
/// SIM-030's contract): a definition that cannot be resolved contributes
/// the neutral fraction, never a failure and never an invented value.
float braveryFractionOf(const WorldState &world, EntityId id) noexcept {
  const AttributeSet *attributes = findAttributeSet(world, id);
  if (attributes == nullptr) {
    return 0.0f;
  }
  return attributeFraction(attributes->get(AttributeKind::kBravery));
}

/// The agent's emotional stability as a [−1, 1] fraction, fail-closed 0.0f.
///
/// Resolved through \c findPersonalityDefinition (the SIM-031 access path):
/// the same fail-closed posture as \c braveryFractionOf.
float stabilityFractionOf(const WorldState &world, EntityId id) noexcept {
  const PersonalityDefinition *personality = findPersonalityDefinition(world, id);
  if (personality == nullptr) {
    return 0.0f;
  }
  return tendencyFraction(personality->get(PersonalityTraitKind::kEmotionalStability));
}

} // namespace

// ---------------------------------------------------------------------------
// The rules
// ---------------------------------------------------------------------------

PsychologyValue fearRecoveryPerTurn(float braveryFraction,
                                    float stabilityFraction) noexcept {
  // Single IEEE-754 multiplies and one rounding op (round-half-away-from-
  // zero) — deterministic for the same inputs on the same platform, the
  // same posture as the scorer's float arithmetic (SIM-022 §3.8). The
  // constant ranges keep the result in [3, 11] for every authored
  // bravery/stability (the header pins the arithmetic; the battery pins
  // the range over the full input space).
  const float recovery =
      static_cast<float>(kBaseRecoveryPerTurn) *
      (1.0f + stabilityFraction * kStabilityRecoveryWeight) *
      (1.0f + braveryFraction * kBraveryRecoveryWeight);
  return static_cast<PsychologyValue>(std::lround(recovery));
}

// ---------------------------------------------------------------------------
// The queries
// ---------------------------------------------------------------------------

const PsychologyState *findPsychologyState(const WorldState &world,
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
  // CharacterState (the same kind guard findPhysicalCondition uses).
  if (registry.try_get<CharacterState>(entity) == nullptr) {
    return nullptr;
  }
  return registry.try_get<PsychologyState>(entity);
}

float fearFraction(const WorldState &world, EntityId id) noexcept {
  // Fail-closed: every step where the component cannot be resolved answers
  // the neutral fraction — an agent without psychology modulates nothing.
  const PsychologyState *state = findPsychologyState(world, id);
  if (state == nullptr) {
    return 0.0f;
  }
  return static_cast<float>(
             state->get(PsychologyDimension::kFear)) /
         static_cast<float>(kMaxPsychologyValue);
}

// ---------------------------------------------------------------------------
// The mutation path
// ---------------------------------------------------------------------------

Status applyPsychologyDelta(WorldState &world, CharacterId id,
                            PsychologyDimension dimension,
                            PsychologyValue delta) {
  // Validate first (the applyConditionDelta shape): token, kind guard,
  // component — nothing is mutated until every check passes, so a failed
  // operation changes no state and fires no event.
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
  PsychologyState *state = registry.try_get<PsychologyState>(entity);
  if (state == nullptr) {
    return Status::kFailure;
  }

  const PsychologyValue before = state->get(dimension);
  const PsychologyState updated = state->withDelta(dimension, delta);
  const PsychologyValue after = updated.get(dimension);
  if (before == after) {
    // The delta landed at a boundary the character already sits at (or is
    // zero): the clamping rule ran, nothing changed, nothing announced —
    // the event's name is a promise that something moved.
    return Status::kOk;
  }
  *state = updated;
  world.events().publish(
      PsychologyChanged{EntityId(id.raw()), dimension, before, after});
  return Status::kOk;
}

Status accumulateFear(WorldState &world, CharacterId id,
                      PsychologyValue signal) {
  // Validate-first (the channel's contract): the signal is a psychology-
  // scale magnitude; negative and out-of-range inputs are rejected whole —
  // no partial write, no event (the tryCreate discipline applied to the
  // input).
  if (signal < kMinPsychologyValue || signal > kMaxPsychologyValue) {
    return Status::kFailure;
  }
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
  if (registry.try_get<PsychologyState>(entity) == nullptr) {
    return Status::kFailure;
  }

  // The rule, with the definition fractions resolved fail-closed: the
  // float result rounds once (half away from zero) to the scale's integer
  // step, then routes through the write path — the clamping and event
  // rules are applyPsychologyDelta's, not duplicated here.
  const float effective = accumulateFearDelta(
      signal, braveryFractionOf(world, EntityId(id)),
      stabilityFractionOf(world, EntityId(id)));
  const PsychologyValue delta =
      static_cast<PsychologyValue>(std::lround(effective));
  return applyPsychologyDelta(world, id, PsychologyDimension::kFear, delta);
}

// ---------------------------------------------------------------------------
// The system
// ---------------------------------------------------------------------------

void updateFear(WorldState &world) {
  // Ascending token order (the SIM-012 rule); own-state-only writes — the
  // fairness argument extends unchanged (simulation.hpp's order holds).
  for (const CharacterId agent : liveCharacters(world)) {
    const PsychologyState *state =
        findPsychologyState(world, EntityId(agent));
    if (state == nullptr) {
      continue; // Fail-safe; unreachable for spawned characters.
    }
    const PsychologyValue recovery =
        fearRecoveryPerTurn(braveryFractionOf(world, EntityId(agent)),
                            stabilityFractionOf(world, EntityId(agent)));
    // The write path's event-only-on-change makes the calm no-op silent;
    // a recovery clamped at the floor lands at 0 without publishing.
    (void)applyPsychologyDelta(world, agent, PsychologyDimension::kFear,
                               -recovery);
  }
}

} // namespace barricade