// SIM-011: Navigation graph implementation — the door-derived weighted room
// graph, Dijkstra shortest paths over live weights, and the edge-weight
// cost-model seam. See navigation.hpp for the concepts, the cost policy and
// the guarantees; docs/systems/navigation.md for the high-level picture.

#include "barricade/world/navigation.hpp"

#include "barricade/world/environment.hpp"

#include <cmath>
#include <limits>
#include <optional>
#include <queue>
#include <utility>

namespace barricade {

namespace {

/// \brief Base cost of crossing an edge (open / broken / destroyed door).
constexpr double kBaseCrossingCost = 1.0;

/// \brief Extra cost of crossing a closed door: an opening operation must
/// happen first, so the route is feasible but dearer.
constexpr double kClosedDoorSurcharge = 1.0;

/// \brief Impassable cost (locked doors, unknown doors). Dijkstra never
/// relaxes an infinite-weight edge, which is what makes a locked door
/// indistinguishable from an absent one at query time.
constexpr double kInfiniteCost = std::numeric_limits<double>::infinity();

} // namespace

double doorCrossingCost(DoorStatus status) noexcept {
  switch (status) {
  case DoorStatus::kOpen:
  case DoorStatus::kBroken:
  case DoorStatus::kDestroyed:
    // The opening does not seal the doorway: unassisted crossing.
    return kBaseCrossingCost;
  case DoorStatus::kClosed:
    // Crossable, but an opening operation must happen first.
    return kBaseCrossingCost + kClosedDoorSurcharge;
  case DoorStatus::kLocked:
    break; // Falls through to the infinite cost below.
  }
  // Locked (and any future blocking status): impassable.
  return kInfiniteCost;
}

double edgeWeight(const Environment &env, RoomId from,
                  const NavigationEdge &edge) {
  (void)from; // Reserved for future asymmetric cost models; unused today.
  // SIM-012 (R6): O(1) bounds-checked random access by the door's
  // compile-time index, instead of a per-relaxation coordinate scan.
  const DoorRuntime *door = env.doorByIndex(edge.doorIndex);
  if (door == nullptr) {
    // Fail-safe; impossible for edges compiled from live doors.
    return kInfiniteCost;
  }
  return doorCrossingCost(door->status);
}

NavigationGraph NavigationGraph::build(const Environment &env) {
  return build(env.roomsRuntime(), env.doorsRuntime());
}

NavigationGraph NavigationGraph::build(
    const std::map<RoomId, RoomRuntime> &roomsRuntime,
    const std::vector<DoorRuntime> &doorsRuntime) {
  NavigationGraph graph;

  // 1. Vertices: every compiled room. Seeded with empty edge lists so an
  //    isolated room is a vertex with no edges, and the vertex set is the
  //    full room set rather than "rooms with edges".
  for (const auto &[roomId, runtime] : roomsRuntime) {
    graph.edges_.emplace(roomId, std::vector<NavigationEdge>{});
  }

  // 2. Wall ownership: wall index -> the rooms whose runtime ring references
  //    it. A shared boundary maps to both rooms; this is how a door's
  //    resolved wall identifies its partner room.
  std::map<std::size_t, std::vector<RoomId>> wallOwners;
  for (const auto &[roomId, runtime] : roomsRuntime) {
    for (const std::size_t wallIndex : runtime.wallIndices) {
      wallOwners[wallIndex].push_back(roomId);
    }
  }

  // 3. Edges: one pair (both directions) per door, in definition order. The
  //    partner is the room — other than the authoring room — referencing the
  //    door's wall. SIM-009 validates sharing at edge level only, so a door
  //    authored outside the overlap of a T-junction resolves onto a
  //    single-owner wall; zero other owners, or several (an ambiguous
  //    partner), are skipped defensively rather than guessed at. The door
  //    still exists at runtime — it simply contributes no edge.
  //    SIM-012 (R6): each emitted edge also carries the door's compile-time
  //    index — its position in the compiled door list, which is this loop's
  //    index — so weights and downstream consumers resolve the exact
  //    DoorRuntime in O(1).
  for (std::size_t doorIndex = 0; doorIndex < doorsRuntime.size();
       ++doorIndex) {
    const DoorRuntime &door = doorsRuntime[doorIndex];
    const auto owners = wallOwners.find(door.wallIndex);
    if (owners == wallOwners.end()) {
      continue; // Unreachable: compile only emits doors onto real walls.
    }
    std::optional<RoomId> partner;
    bool ambiguous = false;
    for (const RoomId owner : owners->second) {
      if (owner == door.room) {
        continue;
      }
      if (partner.has_value()) {
        ambiguous = true;
        break;
      }
      partner = owner;
    }
    if (!partner.has_value() || ambiguous) {
      continue;
    }

    const NavigationEdge forward{*partner, door.room, door.edgeIndex,
                                 door.t, doorIndex};
    const NavigationEdge backward{door.room, door.room, door.edgeIndex,
                                  door.t, doorIndex};
    const auto fromRow = graph.edges_.find(door.room);
    const auto toRow = graph.edges_.find(*partner);
    if (fromRow == graph.edges_.end() || toRow == graph.edges_.end()) {
      continue; // Unreachable: both rooms come from the same compile.
    }
    fromRow->second.push_back(forward);
    toRow->second.push_back(backward);
  }

  return graph;
}

PathResult NavigationGraph::shortestPath(const Environment &env, RoomId from,
                                         RoomId to,
                                         std::vector<RoomId> &outPath) const {
  return shortestPathImpl(env, from, to, outPath, nullptr);
}

PathResult NavigationGraph::shortestPath(const Environment &env, RoomId from,
                                         RoomId to,
                                         std::vector<RoomId> &outPath,
                                         std::vector<NavigationEdge> &outEdges)
    const {
  return shortestPathImpl(env, from, to, outPath, &outEdges);
}

PathResult NavigationGraph::shortestPathImpl(const Environment &env, RoomId from,
                                             RoomId to,
                                             std::vector<RoomId> &outPath,
                                             std::vector<NavigationEdge> *outEdges)
    const {
  // Atomic: a failed query never leaves a stale path (or stale edges).
  outPath.clear();
  if (outEdges != nullptr) {
    outEdges->clear();
  }
  if (from == to || !hasRoom(from) || !hasRoom(to)) {
    return PathResult::kInvalidEndpoints;
  }

  // Dijkstra with a (distance, RoomId) total order: fully deterministic
  // under identical inputs, independent of hash or pointer values. Weights
  // are positive (base 1.0 or more, or infinite), so the first pop of a
  // vertex is its final distance.
  struct QueueEntry {
    double dist;
    RoomId room;
  };
  const auto queueOrder = [](const QueueEntry &a, const QueueEntry &b) {
    if (a.dist != b.dist) {
      return a.dist > b.dist; // Min-heap by distance.
    }
    // Then by RoomId: total order. Id exposes operator< only, so the
    // reversed comparison goes through raw().
    return a.room.raw() > b.room.raw();
  };
  std::priority_queue<QueueEntry, std::vector<QueueEntry>,
                      decltype(queueOrder)>
      queue(queueOrder);

  std::map<RoomId, double> dist;
  std::map<RoomId, RoomId> predecessor;
  // SIM-012 (R5): the relaxing edge per vertex, recorded in lockstep with
  // the room predecessor — the edge-returning overload unwinds it into the
  // route's door decisions. Only filled when the caller asked for edges.
  std::map<RoomId, NavigationEdge> predecessorEdge;
  dist.emplace(from, 0.0);
  queue.push(QueueEntry{0.0, from});

  while (!queue.empty()) {
    const QueueEntry top = queue.top();
    queue.pop();
    const auto known = dist.find(top.room);
    if (known == dist.end() || known->second != top.dist) {
      continue; // Stale entry: the vertex was improved since it was queued.
    }
    const auto roomEdges = edges_.find(top.room);
    if (roomEdges == edges_.end()) {
      continue; // Unreachable: every vertex has an entry.
    }
    // Adjacency order is door definition order — fixed by the graph, so the
    // relaxation sequence is fully determined.
    for (const NavigationEdge &edge : roomEdges->second) {
      const double weight = edgeWeight(env, top.room, edge);
      if (!std::isfinite(weight)) {
        continue; // Infinite weight: never relaxed.
      }
      const double candidate = known->second + weight;
      const auto seen = dist.find(edge.to);
      if (seen == dist.end()) {
        dist.emplace(edge.to, candidate);
        predecessor.emplace(edge.to, top.room);
        if (outEdges != nullptr) {
          predecessorEdge.emplace(edge.to, edge);
        }
        queue.push(QueueEntry{candidate, edge.to});
      } else if (candidate < seen->second) {
        // Strict improvement only: equal-cost alternates never replace the
        // first discoverer, keeping the result a function of the inputs.
        seen->second = candidate;
        predecessor[edge.to] = top.room;
        if (outEdges != nullptr) {
          predecessorEdge[edge.to] = edge;
        }
        queue.push(QueueEntry{candidate, edge.to});
      }
    }
  }

  const auto goal = dist.find(to);
  if (goal == dist.end()) {
    return PathResult::kNoRoute; // Unreachable at finite weight.
  }

  // Walk predecessors back from the goal, then reverse into [from, …, to].
  std::vector<RoomId> reversed;
  RoomId current = to;
  while (current != from) {
    reversed.push_back(current);
    current = predecessor.at(current);
  }
  reversed.push_back(from);
  outPath.assign(reversed.rbegin(), reversed.rend());

  // SIM-012 (R5): unwind the recorded edges in the same backward walk, then
  // reverse into travel order — outEdges[i] is the edge traversed from
  // outPath[i] to outPath[i + 1]. Every hop on the recovered path relaxed
  // its vertex, so the predecessor chain is complete by construction.
  if (outEdges != nullptr) {
    std::vector<NavigationEdge> reversedEdges;
    current = to;
    while (current != from) {
      reversedEdges.push_back(predecessorEdge.at(current));
      current = predecessor.at(current);
    }
    outEdges->assign(reversedEdges.rbegin(), reversedEdges.rend());
  }
  return PathResult::kOk;
}

std::span<const NavigationEdge>
NavigationGraph::edges(RoomId id) const noexcept {
  const auto row = edges_.find(id);
  if (row == edges_.end()) {
    return {};
  }
  return {row->second.data(), row->second.size()};
}

bool NavigationGraph::hasRoom(RoomId id) const noexcept {
  return edges_.find(id) != edges_.end();
}

} // namespace barricade