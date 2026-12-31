// SIM-013: Basic perception implementation; SIM-040 added the hearing
// kind (D2), the authored range table on Senses (D3), the parameterised
// range calculation (D4) and the ThreatDetected recognition emission
// (D8); SIM-045 added the concealment gate to detectSameRoom (a hidden
// target is skipped — hearing untouched, SIM-048's orbit). See
// perception.hpp for the observation pipeline, the capability
// model (R1-R6) and the detection rules' contracts;
// docs/proposals/sim-013-basic-perception.md and
// docs/proposals/sim-040-threat-perception.md for the design rationale;
// docs/systems/perception.md for the system view.

#include "barricade/world/perception.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/geometry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/concealment.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/threat.hpp"
#include "barricade/world/wall.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <cmath>

namespace barricade {
namespace {

/// \brief The rule function type: one per ObservationKind (R4).
///
/// Rules are pure and read-only: they take the world state, never mutate
/// it, never publish, and return candidate records (the system stamps and
/// publishes — R5). A null answer means "no rule wired for this kind" —
/// unreachable for the closed enum, fail-safe if ever reached.
using ObservationRule =
    std::vector<Observation> (*)(const WorldState &, EntityId);

/// \brief Dispatch a kind to its rule function (fail-closed switch).
///
/// The codebase's pattern for closed sets (cf. kIsAnyEventAlternative): a
/// new enum member without a case here is a compile-time-visible gap, and
/// the null fallback keeps a hypothetical gap fail-safe rather than UB.
ObservationRule ruleForKind(ObservationKind kind) noexcept {
  switch (kind) {
    case ObservationKind::kSameRoom:
      return &detectSameRoom;
    case ObservationKind::kHearing:
      return &detectHearing;
    case ObservationKind::kMessage:
      // SIM-047: the one kind with no rule function — message records are
      // published directly by the communication pass (the sender's gated
      // beliefs), never sampled by perception. Null is the right answer.
      break;
    case ObservationKind::kCount:
      break; // Sentinel: never a real kind; fall through to the null answer.
  }
  return nullptr; // Unreachable for wired kinds; fail-safe.
}

} // namespace

const Senses *findSenses(const WorldState &world, EntityId id) noexcept {
  if (!world.entities().valid(id)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return nullptr;
  }
  return world.entities().enttRegistry().try_get<Senses>(entity);
}

std::vector<EntityId> findObservables(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  std::vector<EntityId> out;

  // The two paths findAgent resolves (character.hpp): characters compose
  // AgentState inside CharacterState; future agent kinds may attach a
  // standalone AgentState. Both are gathered, then deduplicated and sorted
  // so the seam's contract — ascending token order, one entry per entity —
  // holds regardless of entt's iteration history.
  auto characters = registry.view<CharacterState>();
  for (const entt::entity entity : characters) {
    out.push_back(EntityRegistry::tokenFromEntt(entity));
  }
  auto standalone = registry.view<AgentState>();
  for (const entt::entity entity : standalone) {
    out.push_back(EntityRegistry::tokenFromEntt(entity));
  }

  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

bool hasLineOfSight(const WorldState &world, RoomId room, const Vec2 &from,
                    const Vec2 &to) noexcept {
  // The room must be compiled: no runtime, no walls, no sight (fail-safe).
  const auto &rooms = world.environment().roomsRuntime();
  const auto it = rooms.find(room);
  if (it == rooms.end()) {
    return false;
  }
  const auto &walls = world.environment().walls();
  for (const std::size_t wallIndex : it->second.wallIndices) {
    if (wallIndex >= walls.size()) {
      // Bounds-checked fail-safe: a stale index answers "blocked", never UB.
      return false;
    }
    const WallRuntime &wall = walls[wallIndex];
    if (segmentsIntersect(from, to, wall.start, wall.end)) {
      return false;
    }
  }
  return true;
}

float effectiveRangeFrom(float baseRange, float awarenessFraction,
                         float stealthFraction) noexcept {
  // SIM-036 D6 (parameterised by SIM-040 D4): the one detection-range
  // calculation, two attribute inputs, one authored base. Both fractions
  // are sanitised through the fail-closed normaliser (a non-finite input
  // would fail the gate open: separation > NaN is false for every target);
  // the centred terms are × 1.0f exactly at neutral, so neutral/neutral
  // returns baseRange bit-for-bit — the neutral anchor is a theorem about
  // this function at any base. The arithmetic order (base × awarenessTerm
  // × stealthTerm) is the pre-SIM-040 order, so effectivePerceptionRange's
  // delegation below is bit-identical to the old standalone function.
  const float awareness = attributeFractionNormalised(awarenessFraction);
  const float stealth = attributeFractionNormalised(stealthFraction);
  const float awarenessTerm =
      1.0f + (awareness - 0.5f) * 2.0f * kAwarenessRangeWeight;
  const float stealthTerm =
      1.0f - (stealth - 0.5f) * 2.0f * kStealthVisibilityWeight;
  return baseRange * awarenessTerm * stealthTerm;
}

float effectivePerceptionRange(float awarenessFraction,
                               float stealthFraction) noexcept {
  // SIM-040 D4: a thin delegation with the M1 default base — bit-identical
  // to the pre-SIM-040 function, so every SIM-036 pin rides on unchanged.
  return effectiveRangeFrom(kPerceptionRange, awarenessFraction,
                            stealthFraction);
}

std::vector<Observation> detectSameRoom(const WorldState &world,
                                        EntityId observer) {
  std::vector<Observation> out;

  // Existence first, fail-safe: a missing or non-agent observer sees
  // nothing; invalid tokens never reach the geometry.
  const AgentState *observerState = findAgent(world, observer);
  if (observerState == nullptr) {
    return out;
  }

  // SIM-036 D6: the observer's awareness resolves once per observer
  // (loop-invariant — the range function itself stays pure); the target's
  // stealth resolves per target below, through the same centralised
  // resolver (attributeFractionsOf — fail-closed to the neutral set where
  // the definition cannot be resolved, which is exactly the pre-SIM-036
  // behaviour).
  const float observerAwareness =
      attributeFractionsOf(world, observer)
          [static_cast<std::size_t>(AttributeKind::kAwareness)];

  // SIM-040 D1/D3: the vision base is the observer's authored range —
  // Senses::rangeFor's answer (absent → kPerceptionRange, so characters
  // keep the M1 gate bit-for-bit; non-finite → 0, fail-closed at the
  // lookup). A missing Senses component answers the default too: the
  // system gates possession before calling the rule, and a direct call on
  // a component-less agent stays fail-safe at the M1 default.
  const Senses *observerSenses = findSenses(world, observer);
  const float visionBase =
      observerSenses != nullptr
          ? observerSenses->rangeFor(ObservationKind::kSameRoom)
          : kPerceptionRange;

  // Targets from the observables seam (R1), ascending token order — the
  // rule's output order is deterministic by construction.
  for (const EntityId target : findObservables(world)) {
    if (target == observer) {
      continue; // Self-observation is a rule-level exclusion (R4).
    }
    const AgentState *targetState = findAgent(world, target);
    if (targetState == nullptr) {
      continue; // Defensive: the seam answers observable entities only.
    }

    // Same room: one id compare. M1 detection never crosses rooms.
    if (targetState->room != observerState->room) {
      continue;
    }

    // SIM-045: the concealment gate — a hidden agent is excluded from
    // same-room VISION (the gate lives in this rule, not in the
    // observables seam). Hearing is untouched (SIM-048's orbit — no
    // noise model exists to gate). A missing component answers NOT
    // hidden: the shipped behaviour stays bit-identical (only entt-seam
    // injection can produce a missing component — both spawn paths
    // attach it).
    if (const ConcealmentState *concealment = findConcealment(world, target);
        concealment != nullptr && concealment->hidden) {
      continue;
    }

    // Range: inclusive boundary — exactly at maximum range is detected.
    // Fail-closed on non-finite separation: every public write path
    // validates strictly-finite positions (spawnCharacter/setLocation via
    // pointInPolygon), but the entt seam allows injection; NaN compares
    // false against every bound, so an explicit finiteness check keeps the
    // gate shut instead of failing open (bug-hunt F1). SIM-036: the bound
    // is the shared effective range (observer awareness × observed
    // stealth), not the bare constant. SIM-040: the base is the
    // observer's authored range (visionBase above) — at neutral attributes
    // and no authored entry the gate is the pre-SIM-036 constant exactly.
    const float targetStealth =
        attributeFractionsOf(world, target)
            [static_cast<std::size_t>(AttributeKind::kStealth)];
    const float separation =
        distance(observerState->position, targetState->position);
    if (!std::isfinite(separation) ||
        separation > effectiveRangeFrom(visionBase, observerAwareness,
                                        targetStealth)) {
      continue;
    }

    // Line of sight: the room's walls block (concave rooms make
    // same-room != visible, D1).
    if (!hasLineOfSight(world, observerState->room, observerState->position,
                        targetState->position)) {
      continue;
    }

    // Candidate record: geometry fields only; the system stamps time,
    // confidence and reason before publishing (R5).
    out.push_back(Observation{observer, target, targetState->room,
                              targetState->position});
  }
  return out;
}

std::vector<Observation> detectHearing(const WorldState &world,
                                       EntityId observer) {
  std::vector<Observation> out;

  // Existence first, fail-safe — the vision rule's shape: a missing or
  // non-agent observer hears nothing; invalid tokens never reach geometry.
  const AgentState *observerState = findAgent(world, observer);
  if (observerState == nullptr) {
    return out;
  }

  // SIM-040 D2/D5: the radius is the pure authored value — no attribute
  // modulation (kStealthVisibilityWeight is a visibility term; awareness→
  // hearing is unruled — recorded for the ticket that rules it). Fail-
  // closed: rangeFor has already sanitised non-finite to 0, and a
  // zero/absent radius (or a missing component) detects nothing — there
  // is no default-wide ear.
  const Senses *observerSenses = findSenses(world, observer);
  const float radius =
      observerSenses != nullptr
          ? observerSenses->rangeFor(ObservationKind::kHearing)
          : 0.0f;
  if (radius <= 0.0f) {
    return out;
  }

  // Targets from the observables seam (R1), ascending token order — the
  // rule's output order is deterministic by construction.
  for (const EntityId target : findObservables(world)) {
    if (target == observer) {
      continue; // Self-observation is a rule-level exclusion (R4).
    }
    const AgentState *targetState = findAgent(world, target);
    if (targetState == nullptr) {
      continue; // Defensive: the seam answers observable entities only.
    }

    // Same room: one id compare. M4 detection never crosses rooms —
    // cross-room sound, attenuation and noise are SIM-048's.
    if (targetState->room != observerState->room) {
      continue;
    }

    // Radius gate: inclusive boundary, the same shape as the vision
    // gate's — fail-closed on non-finite separation (seam-injected
    // positions only; every public write path validates). No line-of-
    // sight test: sound does not need a sightline (SIM-040 D2).
    const float separation =
        distance(observerState->position, targetState->position);
    if (!std::isfinite(separation) || separation > radius) {
      continue;
    }

    // Candidate record: geometry fields only; the system stamps time,
    // confidence and reason before publishing (R5).
    out.push_back(Observation{observer, target, targetState->room,
                              targetState->position});
  }
  return out;
}

void updatePerception(WorldState &world) {
  auto &registry = world.entities().enttRegistry();

  // Observers are those who have senses (the capability framing, R3) —
  // collected and sorted by token (D8, the SIM-012 rule): entt's iteration
  // order depends on create/destroy history, and multi-agent perception —
  // and its event order — must be deterministic by construction.
  std::vector<EntityId> observers;
  auto view = registry.view<Senses>();
  for (const entt::entity entity : view) {
    observers.push_back(EntityRegistry::tokenFromEntt(entity));
  }
  std::sort(observers.begin(), observers.end());

  for (const EntityId observer : observers) {
    entt::entity entity{};
    if (!EntityRegistry::tokenToEntt(observer, entity)) {
      continue; // Fail-safe; unreachable for issued tokens.
    }
    const Senses *senses = registry.try_get<Senses>(entity);
    if (senses == nullptr) {
      continue; // Fail-safe; unreachable via the view.
    }

    // The observer's kind, resolved once (SIM-040 D8): the recognition
    // event fires only for threat observers. This is the system's one
    // kind check, and it exists because the ThreatDetected payload demands
    // ThreatId/CharacterId — the kind proofs the EntityId downcasts
    // require (only the upcasts exist). It gates an extra event, never a
    // detection: the observer set stays component-driven (R3) either way.
    const bool observerIsThreat =
        registry.try_get<ThreatState>(entity) != nullptr;

    // R6 dedup, scoped to this observer's run: at most one observation per
    // observer/target pair per step, claimed by the earliest kind in enum
    // order. The set is per-step state, not knowledge — it dies here.
    std::vector<EntityId> observedThisStep;

    for (const ObservationKind kind : kAllObservationKinds) {
      if (!senses->has(kind)) {
        continue;
      }
      const ObservationRule rule = ruleForKind(kind);
      if (rule == nullptr) {
        continue; // Unreachable for the wired enum; fail-safe.
      }
      for (Observation candidate : rule(world, observer)) {
        const bool alreadyClaimed = std::find(observedThisStep.begin(),
                                              observedThisStep.end(),
                                              candidate.observed) !=
                                    observedThisStep.end();
        if (alreadyClaimed) {
          continue; // First kind wins (R6).
        }
        // Stamp (R5): one record-construction path — rules cannot drift on
        // timestamps or forget the reason tag.
        candidate.time = world.now();
        candidate.confidence = kDefaultObservationConfidence;
        candidate.reason = kind;
        // SIM-047: the provenance stamp — a perception record comes from
        // the observer itself (the message path stamps the sender).
        candidate.source = observer;
        observedThisStep.push_back(candidate.observed);
        world.events().publish(ObservationMade{candidate});

        // Recognition (SIM-040 D8): classify the pair for the domain
        // event — a threat detected a character. The target's kind check
        // is the other payload proof (CharacterId); ObservationMade went
        // out first, so belief never waits on classification. Cadence:
        // every detection, every step — repeated sightings re-emit (the
        // fear model's "producers falling silent" semantics, SIM-033 Q3).
        if (observerIsThreat) {
          entt::entity targetEntt{};
          if (EntityRegistry::tokenToEntt(candidate.observed, targetEntt) &&
              registry.try_get<CharacterState>(targetEntt) != nullptr) {
            world.events().publish(ThreatDetected{
                ThreatId(observer.raw()),
                CharacterId(candidate.observed.raw())});
          }
        }
      }
    }
  }
}

} // namespace barricade