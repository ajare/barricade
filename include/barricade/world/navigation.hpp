#pragma once

/// \file
/// \brief Navigation graph: weighted routing between rooms through doors
/// (SIM-011).
///
/// The navigation graph answers one question for the rest of the
/// simulation: **which rooms can be reached from which, and at what cost?**
/// It is a weighted, undirected graph whose vertices are rooms and whose
/// edges are doors — an edge exists **only where a door exists**.
///
/// \par Concepts and terminology
/// - **Vertex / room**: a compiled room, identified by \c RoomId. A room
///   without doors is an isolated vertex.
/// - **Navigation edge**: the link between two rooms a door connects. One
///   edge per \c DoorRuntime; two doors between the same room pair give two
///   edges. Edges reference their door by authoring coordinates
///   (\c doorRoom, \c doorEdgeIndex, \c doorT) — the stable door identity of
///   SIM-009 — so weights resolve against live door state at query time,
///   and by the door's compile-time index (\c doorIndex, SIM-012/R6) — the
///   exact runtime instance, resolved in O(1).
/// - **Path**: an ordered list of rooms in which each consecutive pair is
///   joined by a navigation edge (the \c CONTEXT.md term).
/// - **Edge weight**: the cost of crossing an edge, computed at query time by
///   the \c edgeWeight seam. Weights are never stored on edges: cost depends
///   on live door state, and the cost model is still evolving.
///
/// \par Cost policy (SIM-011 reviewer decisions)
/// \c doorCrossingCost maps a \c DoorStatus to its crossing cost:
/// \c kOpen, \c kBroken and \c kDestroyed cost the base \c 1.0; \c kClosed
/// costs base **+ 1** (crossable — an opening operation must happen first);
/// \c kLocked is **infinite** (impassable: no opening operation exists yet).
/// The policy is layered **on top of** SIM-009's physical passability
/// (\c statusAllowsPassage): a closed door blocks *unassisted* passage, but
/// navigation plans routes a character can open its way along.
///
/// \par Infinite semantics
/// Dijkstra never relaxes an infinite-weight edge, so a locked door is
/// indistinguishable from an absent one at query time: rooms reachable only
/// through locked doors yield \c PathResult::kNoRoute.
///
/// \par Ownership and lifecycle
/// The graph is derived runtime state **owned by the \c Environment** and
/// rebuilt inside \c Environment::compile — the same single-writer pass that
/// rebuilds walls, room runtimes and door runtimes. It is never rebuilt on
/// door open/close: structure changes only when doors are added (compile),
/// while state changes are read live through each edge's door reference.
/// \c NavigationGraph itself is a plain value: buildable, copyable, and
/// testable in isolation.
///
/// \par Determinism
/// Vertices iterate in \c RoomId order; adjacency per room follows door
/// definition order; Dijkstra breaks ties by \c (distance, RoomId). The same
/// environment state always produces bit-identical graphs, distances and
/// paths.
///
/// \par Scope boundaries
/// Room-level only (no sub-room waypoints); no movement execution (SIM-012);
/// no preference-aware routing; no least-bad routing through locked doors.
/// The \c edgeWeight seam and the door references carried on edges are the
/// extension points for all three.

#include "barricade/core/ids.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/room.hpp"

#include <cstddef>
#include <map>
#include <span>
#include <vector>

namespace barricade {

// The graph is built from, and queried through, an Environment; a reference
// parameter needs only the declaration here (environment.hpp includes this
// header, so including it back would be circular).
class Environment;

/// \brief The outcome of a shortest-path query.
enum class PathResult {
  kOk,               ///< Route found; the out-path holds it.
  kNoRoute,          ///< Endpoints valid; no finite-weight route exists.
  kInvalidEndpoints, ///< Unknown room id(s), or \c from == \c to.
};

/// \brief One navigation edge: a door seen as a link between two rooms.
///
/// Aggregate value; the graph stores one instance per directed use of a door
/// (both directions of every door). The door reference is the authoring
/// coordinate triple — the stable identity of SIM-009 — so an edge's weight
/// can be resolved against live door state at query time. Since SIM-012 the
/// edge also carries its door's **compile-time index** (R6): the exact
/// \c DoorRuntime instance, resolved in O(1) bounds-checked random access
/// instead of a per-edge coordinate scan. The coordinate triple stays on the
/// edge (recorded edge semantics; reachable and meaningful for existing
/// consumers and logging) — the index is additive, not a replacement.
struct NavigationEdge {
  RoomId to;                 ///< The neighbouring vertex.
  RoomId doorRoom;           ///< Door reference: the authoring room.
  std::size_t doorEdgeIndex; ///< Door reference: ring edge index.
  float doorT;               ///< Door reference: position along the ring edge.
  std::size_t doorIndex;     ///< The door's compile-time index (R6): its
                             ///< position in the compiled door list — the
                             ///< exact \c DoorRuntime instance (SIM-012).
};

/// \brief The cost of crossing a door in a given state: the cost policy as a
/// pure function.
///
/// A pure mapping so the full policy table is testable even for statuses
/// today's API cannot produce (there are no lock or damage operations yet):
/// - \c kOpen, \c kBroken, \c kDestroyed: base cost \c 1.0 — the opening no
///   longer seals the doorway.
/// - \c kClosed: \c 2.0 (base + 1) — crossable, but an opening operation must
///   happen first.
/// - \c kLocked: infinity — impassable; no opening operation exists yet.
double doorCrossingCost(DoorStatus status) noexcept;

/// \brief The effective weight of \c edge traversed from vertex \c from.
///
/// The cost-model seam for SIM-011: the edge's door state, resolved against
/// live environment state and mapped through \c doorCrossingCost. Since
/// SIM-012 (R6) the resolution is O(1): the door is read by its compile-time
/// index (\c Environment::doorByIndex) instead of a coordinate scan. An edge
/// whose door cannot be found — an out-of-range index, impossible for
/// compiled edges — fails safe to infinity. \c from is reserved for future
/// asymmetric cost models and is unused today. Future cost models (room
/// areas, manhattan door distances, …) replace this body without touching
/// the graph, the algorithm, or the result type.
double edgeWeight(const Environment &env, RoomId from,
                  const NavigationEdge &edge);

/// \brief Weighted room graph built from doors (SIM-011).
///
/// Vertices are compiled rooms; edges are door-derived links (one per door,
/// both directions). The graph carries no stored weights: \c shortestPath
/// computes every edge's effective weight live, through \c edgeWeight, so
/// door open/close changes costs without any rebuild.
///
/// Built by \c Environment::compile (see \c build); queried through
/// \c Environment::findPath or directly. A value type: copyable, movable,
/// default-constructible (the default is an empty graph with no vertices).
class NavigationGraph {
 public:
  /// \brief An empty graph: no vertices, no edges.
  NavigationGraph() = default;

  /// \brief Build the graph from an environment's compiled state.
  ///
  /// Reads \c roomsRuntime() and \c doorsRuntime(); equivalent to calling the
  /// runtime-pieces overload with those views. Deterministic: identical
  /// inputs produce byte-identical graphs.
  static NavigationGraph build(const Environment &env);

  /// \brief Build the graph from runtime pieces (the compile seam).
  ///
  /// \c Environment::compile uses this overload so the graph is assembled in
  /// locals alongside the other runtime state, before the no-throw commit —
  /// preserving compile's strong exception guarantee.
  ///
  /// One edge pair (both directions) is emitted per door, in door definition
  /// order, referencing the door by authoring coordinates. The partner room
  /// of a door is the room whose runtime ring contains the door's resolved
  /// wall: shared boundaries are how doors connect rooms. SIM-009 validates
  /// door sharing at edge level only (position-level refinement is a
  /// documented follow-up), so a door can be authored on a wall segment no
  /// other room shares — e.g. outside a T-junction's overlap. A door whose
  /// wall has no other owner — or more than one, which would make the
  /// partner ambiguous — is skipped defensively: the door still exists at
  /// runtime (and is passable), but contributes no edge, and the build never
  /// fails on it.
  static NavigationGraph
  build(const std::map<RoomId, RoomRuntime> &roomsRuntime,
        const std::vector<DoorRuntime> &doorsRuntime);

  /// \brief Shortest route between two rooms under the current door state.
  ///
  /// Dijkstra over the graph with live weights (the \c edgeWeight seam):
  /// base \c 1.0 for open/broken/destroyed doors, base + 1 for closed doors,
  /// infinite for locked doors (never relaxed). On \c PathResult::kOk,
  /// \c outPath is \c [from, …, to] inclusive, with every consecutive pair
  /// joined by an edge whose door is unlocked. On any other result
  /// \c outPath is cleared (a failed query never leaves a stale path).
  ///
  /// \c PathResult::kInvalidEndpoints for unknown room ids (including the
  /// invalid sentinel) and for \c from == \c to — "already there" is a
  /// character-location question (SIM-012), not a pathfinding outcome.
  /// \c PathResult::kNoRoute when the goal is unreachable at finite weight.
  ///
  /// Deterministic and total: ties resolve by \c (distance, RoomId), so
  /// identical inputs always yield the identical path. Invalid input is
  /// fail-safe and never throws; the only throw is \c std::bad_alloc on
  /// allocation failure.
  PathResult shortestPath(const Environment &env, RoomId from, RoomId to,
                          std::vector<RoomId> &outPath) const;

  /// \brief Shortest route **with the edges used** (SIM-012 amendment, R5).
  ///
  /// Additive overload: the search, the cost policy and the determinism are
  /// identical to the room-only \c shortestPath; on \c PathResult::kOk,
  /// \c outEdges additionally holds the predecessor navigation edges of the
  /// winning route, in travel order — one edge per consecutive room pair,
  /// so \c outEdges.size() == \c outPath.size() - 1, and \c outEdges[i] is
  /// the edge traversed from \c outPath[i] to \c outPath[i + 1]. The edges
  /// are exactly the ones the relaxation used, so consumers executing them
  /// reproduce the route's door decisions (parallel doors included) instead
  /// of re-resolving hops downstream. On any other result both out-
  /// parameters are cleared.
  PathResult shortestPath(const Environment &env, RoomId from, RoomId to,
                          std::vector<RoomId> &outPath,
                          std::vector<NavigationEdge> &outEdges) const;

  /// \brief The edges of \c id, in door definition order.
  ///
  /// Empty for isolated rooms and for unknown ids. The structural view:
  /// passability/weight is resolved live through the edges' door references,
  /// not stored here.
  std::span<const NavigationEdge> edges(RoomId id) const noexcept;

  /// \brief True iff \c id is a vertex — a room of the compiled blueprint.
  bool hasRoom(RoomId id) const noexcept;

 private:
  /// The single Dijkstra implementation (SIM-012): the room-only and
  /// edge-returning public overloads share it, so the search exists exactly
  /// once. \c outEdges, when non-null, receives the relaxing edge per
  /// traversed hop on \c PathResult::kOk (travel order); the room-only
  /// overload passes null and pays nothing for it.
  PathResult shortestPathImpl(const Environment &env, RoomId from, RoomId to,
                              std::vector<RoomId> &outPath,
                              std::vector<NavigationEdge> *outEdges) const;

  /// Room id -> outgoing edges, in door definition order. Every compiled
  /// room has an entry (possibly empty): the vertex set is the full room
  /// set, not just the rooms with edges.
  std::map<RoomId, std::vector<NavigationEdge>> edges_;
};

} // namespace barricade