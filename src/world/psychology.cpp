// SIM-033: Psychology implementation. See psychology.hpp for the
// single-home design (the component, the accumulation channel, the
// recovery rule, the system, the queries) and the module's boundaries.

#include "barricade/world/psychology.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/vec2.hpp"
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

/// One character's frozen state for the group-influence pass (SIM-034).
///
/// The snapshot's read model: phase A fills one per live character, phases B
/// and C read only these values, so a turn's writes can never feed the same
/// turn's influences (the cascade-freedom guarantee, psychology.hpp).
struct GroupSnapshot {
  CharacterId id;             ///< Who this entry is (the write target).
  PsychologyValue fear;       ///< Frozen fear (the source's propagation fuel).
  float braveryFraction;      ///< Frozen bravery [0, 1] (the reassurance fuel).
  float stabilityFraction;    ///< Frozen stability [-1, 1] (the receiver's damping).
  RoomId room;                ///< Frozen room (the proximity gate).
  Vec2 position;              ///< Frozen world-space position (the distance).
};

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

void installFearProducers(WorldState &world) {
  // The ThreatDetected handler (SIM-107): the recognition channel's fear
  // feed — SIM-040 D9's deferral closed with the magnitude ruling
  // (kThreatDetectedFearSignal). The event's observer is the SPOTTED
  // character (events.hpp: the threat does the detecting, the character
  // is what gets spotted); the fear lands on them — SIM-046 Q5-A's
  // ruling: detection must mean something to the character.
  //
  // Cadence and determinism are the emitter's and the bus's (the docs on
  // the declaration); the handler adds one rule-modulated write through
  // the channel's single write path. Validate-first makes the drop case
  // (destroyed or component-less observer) silent — the same posture as
  // the knowledge subscriber.
  world.events().subscribe<ThreatDetected>(
      [](const ThreatDetected &event, WorldState &world) {
        static_cast<void>(
            accumulateFear(world, event.observer, kThreatDetectedFearSignal));
      });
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

// ---------------------------------------------------------------------------
// The group system (SIM-034)
// ---------------------------------------------------------------------------

void updateGroupFear(WorldState &world) {
  // Phase A — collect: freeze every live character's state. Ascending token
  // order (the SIM-012 rule); the snapshot is the pass's only read of the
  // world, so phase C's writes cannot feed back into phase B's arithmetic.
  std::vector<GroupSnapshot> snapshot;
  for (const CharacterId agent : liveCharacters(world)) {
    const EntityId eid = agent; // CharacterId -> EntityId upcast (SIM-001).
    const PsychologyState *state = findPsychologyState(world, eid);
    const CharacterState *character = findCharacter(world, agent);
    if (state == nullptr || character == nullptr) {
      continue; // Fail-safe; unreachable for spawned characters.
    }
    GroupSnapshot frozen;
    frozen.id = agent;
    frozen.fear = state->get(PsychologyDimension::kFear);
    frozen.braveryFraction = braveryFractionOf(world, eid);
    frozen.stabilityFraction = stabilityFractionOf(world, eid);
    frozen.room = character->agent.room;
    frozen.position = character->agent.position;
    snapshot.push_back(frozen);
  }

  const std::size_t count = snapshot.size();
  std::vector<float> propagation(count, 0.0f);
  std::vector<float> reassurance(count, 0.0f);

  // Phase B — compute: accumulate each ordered pair's influence into the
  // receiver's totals, reading frozen values only. Influence is directional:
  // the source's fear propagates to the receiver, and the source's bravery
  // reassures the receiver. Both effects are gated by the proximity rule (the
  // same room and within the radius); the pair loop is where a future
  // relationship weight (SIM-035) or leadership multiplier (SIM-036) would
  // multiply in, and nowhere else.
  for (std::size_t source = 0; source < count; ++source) {
    const float sourceFearFraction =
        static_cast<float>(snapshot[source].fear) /
        static_cast<float>(kMaxPsychologyValue);
    for (std::size_t receiver = 0; receiver < count; ++receiver) {
      if (source == receiver) {
        continue;
      }
      if (snapshot[source].room != snapshot[receiver].room) {
        continue; // The room gate: no influence through walls.
      }
      const float separation =
          distance(snapshot[source].position, snapshot[receiver].position);
      if (separation > kGroupInfluenceRadiusMetres) {
        continue; // Outside the radius: no influence.
      }
      const float proximity = groupInfluenceProximityFactor(separation);
      propagation[receiver] +=
          fearPropagationSignal(sourceFearFraction, proximity);
      reassurance[receiver] +=
          reassuranceAmount(snapshot[source].braveryFraction, proximity);
    }
  }

  // Phase C — apply: one aggregated, clamped write per agent, in ascending
  // token order. The propagation signal rides the receiver's own damping
  // (accumulateFearDelta — the one accumulation arithmetic site); reassurance
  // is the signed calming term. A zero net delta is a silent no-op (the write
  // path's event-only-on-change), so a fear-silent or calm-only group leaves
  // the world bit-identical.
  for (std::size_t index = 0; index < count; ++index) {
    const GroupSnapshot &frozen = snapshot[index];
    // Cap the aggregated propagation signal at the scale's cap (the channel's
    // input range is the scale), then round once to the integer signal.
    const float capped = std::min(propagation[index],
                                  static_cast<float>(kMaxPsychologyValue));
    const PsychologyValue signal =
        static_cast<PsychologyValue>(std::lround(capped));
    // The receiver's own damping — the accumulation rule reused unmodified.
    const PsychologyValue propagationDelta = static_cast<PsychologyValue>(
        std::lround(accumulateFearDelta(signal, frozen.braveryFraction,
                                        frozen.stabilityFraction)));
    // The reassurance sum, rounded once, applied as the calming term.
    const PsychologyValue reassuranceDelta =
        static_cast<PsychologyValue>(std::lround(reassurance[index]));
    const PsychologyValue netDelta = propagationDelta - reassuranceDelta;
    (void)applyPsychologyDelta(world, frozen.id, PsychologyDimension::kFear,
                               netDelta);
  }
}

} // namespace barricade