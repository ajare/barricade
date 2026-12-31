// SIM-048: sound propagation — position-based noise and noise-arrival
// hearing. The acoustic model: a budget of metres spent on distance (within a
// room, Euclidean, no line-of-sight test) and door crossings (the live
// DoorStatus sets the penalty), heard where the remaining budget is
// non-negative, scaled by the listener's sensitivity. Emission-driven: no
// store, no sweep, no twelfth system. See sound.hpp for the model, the
// contracts and the scope boundaries; docs/proposals/sim-048-sound-propagation.md
// for the design rationale and the owner rulings (Q-A noise model replaces the
// radius rule; Q-B communication rides the model; Q-C instantaneous; Q-D shared
// retention window); docs/systems/sound.md for the system view.

#include "barricade/world/sound.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/wall.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <queue>
#include <utility>
#include <vector>

namespace barricade {
namespace {

/// \brief The sentinel door index for the source's virtual entry (the origin
/// state): the sound starts at its source position, not at a door.
constexpr std::size_t kOriginDoor = std::numeric_limits<std::size_t>::max();

/// \brief A Dijkstra state: (room, the door the sound is at / entered through).
/// \c door == kOriginDoor is the source's virtual entry (source position).
struct AcousticState {
  RoomId room;
  std::size_t door;
};

/// \brief The min-heap item: (cost, roomRaw, door). Ties resolve by (cost,
/// RoomId, doorIndex) — the deterministic order (D8).
struct AcousticNode {
  float cost;
  std::uint64_t roomRaw;
  std::size_t door;
};

/// \brief The heap's comparator: lowest (cost, roomRaw, door) pops first.
struct AcousticNodeGreater {
  bool operator()(const AcousticNode &a, const AcousticNode &b) const noexcept {
    if (a.cost != b.cost) {
      return a.cost > b.cost;
    }
    if (a.roomRaw != b.roomRaw) {
      return a.roomRaw > b.roomRaw;
    }
    return a.door > b.door;
  }
};

/// \brief The door's world-space position, or a non-finite sentinel.
///
/// Resolved from the compiled geometry: \c DoorRuntime.wallIndex/wallT lerped
/// over \c WallRuntime.start/end (the shipped door-position derivation, D3).
/// Bounds-checked fail-safe: an out-of-range door index or wall index, or a
/// non-finite \c wallT, answers a non-finite position (the callers' finiteness
/// checks fail closed — never UB, never a throw).
Vec2 doorPosition(const Environment &env, std::size_t doorIndex) noexcept {
  const DoorRuntime *door = env.doorByIndex(doorIndex);
  if (door == nullptr) {
    return Vec2{std::numeric_limits<float>::quiet_NaN(),
                std::numeric_limits<float>::quiet_NaN()};
  }
  const std::vector<WallRuntime> &walls = env.walls();
  if (door->wallIndex >= walls.size()) {
    return Vec2{std::numeric_limits<float>::quiet_NaN(),
                std::numeric_limits<float>::quiet_NaN()};
  }
  const WallRuntime &wall = walls[door->wallIndex];
  const float t = door->wallT;
  if (!std::isfinite(t)) {
    return Vec2{std::numeric_limits<float>::quiet_NaN(),
                std::numeric_limits<float>::quiet_NaN()};
  }
  return Vec2{wall.start.x + (wall.end.x - wall.start.x) * t,
              wall.start.y + (wall.end.y - wall.start.y) * t};
}

/// \brief True iff a position is finite (the fail-closed geometry gate).
bool isFinitePosition(const Vec2 &p) noexcept {
  return std::isfinite(p.x) && std::isfinite(p.y);
}

/// \brief The listener set: entities holding \c Senses with \c kHearing and a
/// positive radius, ascending token order (the capability framing, D4).
///
/// A listener with no usable radius (absent/zero/non-finite) is excluded —
/// there is no default-wide ear (the \c rangeFor fail-closed posture). The
/// walk is the registry's \c Senses view, sorted by token (the SIM-012 rule:
/// never entt's create/destroy-dependent iteration order).
std::vector<EntityId> collectListeners(const WorldState &world) {
  std::vector<EntityId> out;
  const auto &registry = world.entities().enttRegistry();
  auto view = registry.view<Senses>();
  for (const entt::entity entity : view) {
    const Senses *senses = registry.try_get<Senses>(entity);
    if (senses == nullptr) {
      continue; // Fail-safe; unreachable via the view.
    }
    if (!senses->has(ObservationKind::kHearing)) {
      continue;
    }
    if (!(senses->rangeFor(ObservationKind::kHearing) > 0.0f)) {
      continue; // Fail-closed: no usable radius, no ear.
    }
    out.push_back(EntityRegistry::tokenFromEntt(entity));
  }
  std::sort(out.begin(), out.end());
  return out;
}

/// \brief The acoustic Dijkstra (D3): the metres consumed to reach each state.
///
/// State = (room, door), \c door == \c kOriginDoor being the source's virtual
/// entry. From a state the sound either travels within the room to one of the
/// room's doors (Euclidean, no LOS test — hearing's shipped posture) or, if it
/// sits at a door, crosses it into the partner room (the door's live-status
/// penalty). Ties resolve by (cost, RoomId, doorIndex); adjacency follows door
/// definition order (the navigation graph's own orders) — deterministic by
/// construction. Rooms connect exactly where the navigation graph connects
/// them: a shared wall without a doorway carries no edge, so no sound crosses
/// it (walls block, openings attenuate).
///
/// The result maps each reachable state to its minimum cost; unreachable
/// states are absent (the callers treat absence as infinity — fail-closed).
std::map<std::pair<std::uint64_t, std::size_t>, float>
acousticDistances(const Environment &env, const NavigationGraph &graph,
                  RoomId sourceRoom, const Vec2 &sourcePos) {
  std::map<std::pair<std::uint64_t, std::size_t>, float> dist;
  std::priority_queue<AcousticNode, std::vector<AcousticNode>,
                      AcousticNodeGreater>
      pq;

  dist[{sourceRoom.raw(), kOriginDoor}] = 0.0f;
  pq.push(AcousticNode{0.0f, sourceRoom.raw(), kOriginDoor});

  while (!pq.empty()) {
    const AcousticNode current = pq.top();
    pq.pop();
    const auto known = dist.find({current.roomRaw, current.door});
    if (known == dist.end() || current.cost > known->second) {
      continue; // Stale heap entry.
    }
    const RoomId room(current.roomRaw);

    // The entry point: the source position (virtual entry) or the door's
    // position. A non-finite door position fails closed (skip the state's
    // transitions).
    Vec2 entryPos;
    if (current.door == kOriginDoor) {
      entryPos = sourcePos;
    } else {
      entryPos = doorPosition(env, current.door);
      if (!isFinitePosition(entryPos)) {
        continue;
      }
    }

    // Transition 1: travel within the room to each of the room's doors.
    for (const NavigationEdge &edge : graph.edges(room)) {
      const Vec2 doorPos = doorPosition(env, edge.doorIndex);
      if (!isFinitePosition(doorPos)) {
        continue; // Fail-closed: an unresolvable door carries no acoustic edge.
      }
      const float newCost = current.cost + distance(entryPos, doorPos);
      auto slot = dist.find({current.roomRaw, edge.doorIndex});
      if (slot == dist.end() || newCost < slot->second) {
        dist[{current.roomRaw, edge.doorIndex}] = newCost;
        pq.push(AcousticNode{newCost, current.roomRaw, edge.doorIndex});
      }
    }

    // Transition 2: cross the door the sound sits at, into the partner room.
    if (current.door != kOriginDoor) {
      const DoorRuntime *door = env.doorByIndex(current.door);
      if (door == nullptr) {
        continue; // Fail-closed; unreachable for a state reached via an edge.
      }
      const float penalty = doorAcousticPenalty(door->status);
      for (const NavigationEdge &edge : graph.edges(room)) {
        if (edge.doorIndex != current.door) {
          continue; // The one edge of this door in this room.
        }
        const float newCost = current.cost + penalty;
        auto slot = dist.find({edge.to.raw(), current.door});
        if (slot == dist.end() || newCost < slot->second) {
          dist[{edge.to.raw(), current.door}] = newCost;
          pq.push(AcousticNode{newCost, edge.to.raw(), current.door});
        }
        break;
      }
    }
  }
  return dist;
}

/// \brief The cheapest budget with which a sound reaches \c listener.
///
/// The minimum over the listener's room's acoustic states: the virtual entry
/// (only when the listener shares the source room — the same-room case is the
/// direct Euclidean path) plus the distance from each state's entry point to
/// the listener. \c std::numeric_limits<float>::infinity() when unreachable.
float arrivalBudget(
    const std::map<std::pair<std::uint64_t, std::size_t>, float> &dist,
    const Environment &env, const NavigationGraph &graph, RoomId sourceRoom,
    const Vec2 &sourcePos, RoomId listenerRoom, const Vec2 &listenerPos) {
  float best = std::numeric_limits<float>::infinity();

  // The virtual entry (the source room's origin state).
  if (listenerRoom == sourceRoom) {
    const auto it = dist.find({sourceRoom.raw(), kOriginDoor});
    if (it != dist.end()) {
      best = std::min(best, it->second + distance(sourcePos, listenerPos));
    }
  }

  // Each door state in the listener's room.
  for (const NavigationEdge &edge : graph.edges(listenerRoom)) {
    const auto it = dist.find({listenerRoom.raw(), edge.doorIndex});
    if (it == dist.end()) {
      continue; // Unreachable state: this door carries nothing.
    }
    const Vec2 doorPos = doorPosition(env, edge.doorIndex);
    if (!isFinitePosition(doorPos)) {
      continue;
    }
    best = std::min(best, it->second + distance(doorPos, listenerPos));
  }
  return best;
}

} // namespace

float doorAcousticPenalty(DoorStatus status) noexcept {
  switch (status) {
    case DoorStatus::kOpen:
    case DoorStatus::kBroken:
    case DoorStatus::kDestroyed:
      return kDoorPenaltyOpen;
    case DoorStatus::kClosed:
    case DoorStatus::kLocked:
      return kDoorPenaltyClosed;
  }
  return kDoorPenaltyClosed; // Unreachable for the wired enum; fail-safe.
}

float footstepSoundRange(float stealthFraction) noexcept {
  // SIM-048 D4: the centred stealth term, the same arithmetic family as
  // effectiveRangeFrom's stealth term. The fraction is sanitised through the
  // fail-closed normaliser (a non-finite fraction → neutral), so the neutral
  // anchor is a theorem: footstepSoundRange(0.5f) == kFootstepSoundRange
  // bit-for-bit (the term is × 1.0f exactly at neutral).
  const float stealth = attributeFractionNormalised(stealthFraction);
  const float term = 1.0f - (stealth - 0.5f) * 2.0f * kStealthNoiseWeight;
  return kFootstepSoundRange * term;
}

void emitSound(WorldState &world, const SoundSpec &spec) {
  // Validate the spec — fail-closed: garbage produces no arrivals, never a
  // throw (the only escape is bad_alloc, as everywhere).
  if (!std::isfinite(spec.range) || spec.range < 0.0f) {
    return;
  }
  if (!isFinitePosition(spec.position)) {
    return;
  }
  if (!spec.room.valid()) {
    return;
  }

  const Environment &env = world.environment();
  const NavigationGraph &graph = env.navigation();
  if (!graph.hasRoom(spec.room)) {
    return; // Unknown room: nothing propagates (fail-closed).
  }

  const std::vector<EntityId> listeners = collectListeners(world);
  if (listeners.empty()) {
    return; // No ear in the world: nothing to publish.
  }

  const std::map<std::pair<std::uint64_t, std::size_t>, float> dist =
      acousticDistances(env, graph, spec.room, spec.position);
  const SimTimePoint now = world.now();

  for (const EntityId listener : listeners) {
    if (listener == spec.source) {
      continue; // The emitter never hears its own sound (D4).
    }
    const AgentState *listenerState = findAgent(world, listener);
    if (listenerState == nullptr) {
      continue; // Defensive: the listener set resolves agents only.
    }
    const Senses *senses = findSenses(world, listener);
    if (senses == nullptr) {
      continue; // Defensive: unreachable via the listener set.
    }

    // Sensitivity — the authored radius over the neutral anchor (D4): a
    // neutral listener hears exactly range; a 2×-radius listener hears 2×
    // farther. rangeFor has already sanitised non-finite to 0, and the
    // listener set excluded radius ≤ 0, so sensitivity > 0 here.
    const float sensitivity =
        senses->rangeFor(ObservationKind::kHearing) / kDefaultHearingRange;
    const float capacity = spec.range * sensitivity;
    if (!(capacity > 0.0f)) {
      continue; // Fail-closed (defensive; the listener set gates radius > 0).
    }

    const float budget = arrivalBudget(dist, env, graph, spec.room,
                                       spec.position, listenerState->room,
                                       listenerState->position);
    if (!std::isfinite(budget) || budget > capacity) {
      continue; // Unreachable, or the budget ran out: not heard.
    }

    // The heard record (D5): the shipped channel, reason kHearing. room and
    // position are the sound's (the deliberate schema extension); observed is
    // the source (invalid for entity-less — the handler's documented
    // tolerance). confidence is flat at the default in v1 (D5's sanctioned
    // fallback; arrival-strength grading is a recorded refinement).
    Observation record;
    record.observer = listener;
    record.observed = spec.source;
    record.room = spec.room;
    record.position = spec.position;
    record.time = now;
    record.confidence = kDefaultObservationConfidence;
    record.reason = ObservationKind::kHearing;
    record.source = spec.source;
    world.events().publish(ObservationMade{record});
  }
}

} // namespace barricade