#pragma once

/// \file
/// \brief Environment: owner of the runtime (built) environment data
/// (SIM-003 ownership boundary; filled by SIM-008, split by SIM-009,
/// navigation added by SIM-011).
///
/// SIM-009 introduced the edit/runtime split: the authored inputs live in a
/// \c Blueprint (rooms and doors as designed), and the \c Environment owns
/// only the **runtime forms** derived from them:
/// - \c WallRuntime — the atomic built boundary segments, cut from the room
///   rings and shared between rooms that share a boundary;
/// - \c RoomRuntime — each room's boundary as wall references;
/// - \c DoorRuntime — each door's resolved placement plus its live status;
/// - the navigation graph (\c NavigationGraph, SIM-011) — the weighted room
///   graph built from doors: vertices are rooms, edges are door-derived
///   links. SIM-011 removed SIM-008's explicit connectivity store
///   (\c connectRooms / \c exits): doors are the single source of
///   connectivity, and the graph is its single query surface.
///
/// \par Compilation
/// \c compile(const Blueprint&) is the single writer of the derived runtime
/// state: it discards the previous walls / room runtimes / door runtimes and
/// navigation graph and rebuilds them from scratch, so nothing can go stale
/// when rooms or doors are added. Compilation is explicit — the caller
/// mutates the blueprint, then compiles; the environment never observes
/// blueprint mutations. A compile **resets every door status to
/// \c DoorStatus::kClosed** (runtime state is derived, not persisted). The
/// navigation graph is rebuilt in the same pass — its structure changes only
/// at compile; door open/close never touches it (edge weights are read live
/// at query time). See docs/systems/blueprint-compilation.md for the full
/// pipeline.
///
/// \par What rooms and doors are not
/// Per the SIM-002 scope rule, rooms and doors are explicit data structures,
/// never entities: they never touch \c EntityRegistry or entt. World-object
/// *entity instances* (characters, threats, objects that are entities)
/// remain registry-backed; \c Environment holds no parallel object store.
///
/// \par Determinism
/// All backing stores are ordered: the wall list is emitted in a canonical,
/// deterministic order, room runtimes iterate in \c RoomId order, door
/// runtimes follow blueprint definition order, and the navigation graph's
/// vertices and adjacency follow the same orders. Query results never depend
/// on pointer values, hash order, or operation interleaving beyond the
/// operation sequence itself.
///
/// \par Exception safety
/// \c compile builds all runtime state — including the navigation graph —
/// in locals and move-assigns at the end (moves are no-throw), giving a
/// strong guarantee: an allocation failure mid-compile leaves the previous
/// runtime state intact.
///
/// \par Scope of SIM-009
/// Door status mutation (open/close) and passability queries only: no door
/// removal, no door events, no locks/keys, no physical traversal (later M1
/// tickets consume \c isPassable).
///
/// \par Scope of SIM-011
/// Navigation graph ownership and querying: the graph is rebuilt by
/// \c compile and queried through \c findPath; edge weights come from the
/// \c edgeWeight seam (navigation.hpp). SIM-008's explicit connectivity
/// (\c connectRooms / \c exits) was removed in the same change: doors are
/// the single source of connectivity. See docs/systems/navigation.md.

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/wall.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <vector>

namespace barricade {

/// \brief Owner of runtime environment data: walls, room runtimes, doors,
/// navigation.
class Environment {
public:
  /// \brief Construct an empty environment: no walls, no doors, no
  /// connections. Compile a blueprint to populate the derived state.
  Environment() = default;

  /// \brief Rebuild all runtime state from a blueprint.
  ///
  /// Discards the previous \c walls(), \c roomsRuntime(), \c doorsRuntime()
  /// and navigation graph and rebuilds them from the blueprint's
  /// definitions: room edges are merged into collinear runs and cut at every
  /// vertex position lying on them (atomic walls), shared boundaries collapse
  /// to single walls referenced by both rooms, every door definition is
  /// resolved to the wall containing its authored point, and the navigation
  /// graph is rebuilt from the fresh doors and rooms. Door statuses reset to
  /// \c DoorStatus::kClosed.
  ///
  /// Strong guarantee: the new state is built entirely in locals and
  /// move-assigned at the end, so an exception (e.g. allocation failure)
  /// leaves the previous runtime state intact.
  ///
  /// Pure and deterministic: the same blueprint always produces the same
  /// runtime state, byte for byte.
  void compile(const Blueprint &blueprint);

  // -------------------------------------------------------------------------
  // Navigation (SIM-011)
  // -------------------------------------------------------------------------

  /// \brief The shortest route between two rooms under the current door
  /// state.
  ///
  /// Runs Dijkstra over \c navigation() with live edge weights (the
  /// \c edgeWeight seam): base \c 1.0 for open/broken/destroyed doors, base
  /// + 1 for closed doors, infinite for locked doors (never relaxed). On
  /// \c PathResult::kOk, \c outPath is \c [from, …, to] inclusive; on any
  /// other result \c outPath is cleared. Unknown room ids (including the
  /// invalid sentinel) and \c from == \c to yield
  /// \c PathResult::kInvalidEndpoints. Invalid input is fail-safe and never
  /// throws; the only throw is \c std::bad_alloc on allocation failure.
  PathResult findPath(RoomId from, RoomId to,
                      std::vector<RoomId> &outPath) const;

  /// \brief The shortest route between two rooms, **with the edges used**
  /// (SIM-012 amendment, R5).
  ///
  /// Additive overload: the search, the cost policy and the determinism are
  /// identical to the room-only \c findPath; on \c PathResult::kOk,
  /// \c outEdges additionally holds the predecessor navigation edges of the
  /// winning route, in travel order — one edge per consecutive room pair,
  /// so \c outEdges.size() == \c outPath.size() - 1. Consumers (movement,
  /// SIM-012) execute **these** edges: the door decisions Dijkstra made
  /// travel with the route and are never re-made downstream, which
  /// eliminates the divergence parallel doors would otherwise create.
  /// On any other result both out-parameters are cleared (a failed query
  /// never leaves stale output).
  PathResult findPath(RoomId from, RoomId to,
                      std::vector<RoomId> &outPath,
                      std::vector<NavigationEdge> &outEdges) const;

  /// \brief The compiled navigation graph: vertices are rooms, one edge per
  /// door.
  ///
  /// Rebuilt by every \c compile; never touched by door open/close (weights
  /// resolve live through each edge's door reference).
  const NavigationGraph &navigation() const noexcept;

  // -------------------------------------------------------------------------
  // Doors (SIM-009): mutation and passability queries
  // -------------------------------------------------------------------------
  //
  // Doors are addressed by their authoring coordinates — (room, edgeIndex,
  // t) — which are stable across recompiles. room and edgeIndex must match
  // exactly; t is matched within kGeometryEpsilon (Blueprint::addDoor keeps
  // two doors on the same edge further apart than that, so at most one door
  // can ever match). An unmatched triple refers to no door.

  /// \brief Open a closed door.
  ///
  /// \c kClosed → \c kOpen; an already-open door is a successful no-op.
  /// Fails (no state change) for unknown doors and for any other status
  /// (\c kLocked, \c kBroken, \c kDestroyed — these need operations that do
  /// not exist yet).
  Status openDoor(RoomId room, std::size_t edgeIndex, float t);

  /// \brief Close an open door.
  ///
  /// \c kOpen → \c kClosed; an already-closed door is a successful no-op.
  /// Fails (no state change) for unknown doors and for any other status.
  Status closeDoor(RoomId room, std::size_t edgeIndex, float t);

  /// \brief True iff traversal through the door is currently allowed.
  ///
  /// Derived directly from the door's live \c DoorStatus via
  /// \c statusAllowsPassage — there is no separate passability flag, so the
  /// answer always reflects the current state. False for unknown doors
  /// (fail-safe: no door, no passage). Note this is the *physical*
  /// passability question (unassisted passage); navigation plans routes a
  /// character can open its way along — see navigation.hpp's cost policy.
  bool isPassable(RoomId room, std::size_t edgeIndex, float t) const;

  /// \brief The door's current status, or \c std::nullopt if no door exists
  /// at those authoring coordinates.
  std::optional<DoorStatus> doorStatus(RoomId room, std::size_t edgeIndex,
                                       float t) const;

  // -------------------------------------------------------------------------
  // Doors by compile-time index (SIM-012, R6)
  // -------------------------------------------------------------------------
  //
  // Every compiled door carries a dense index: its position in the
  // compiled door list (authoring order). Under the recorded M1 invariants
  // — the blueprint only grows and geometry is immutable — compile is
  // deterministic and doors are only ever appended, so an assigned index
  // never changes: indices are stable identifiers, not ephemeral handles.
  // These operations are the O(1), bounds-checked door access for
  // movement hot paths (Dijkstra edge weights, crossing resolution,
  // crossing door operations); the coordinate-addressed API above stays
  // the authoring/action surface. Every use is bounds-checked fail-safe.

  /// \brief The compiled door at its index, or \c nullptr (bounds-checked).
  ///
  /// \param doorIndex a door's compile-time index: its position in
  ///   \c doorsRuntime() (authoring order). Out-of-range indices answer
  ///   \c nullptr — the fail-safe posture, never UB.
  const DoorRuntime *doorByIndex(std::size_t doorIndex) const noexcept;

  /// \brief Open a closed door by its compile-time index.
  ///
  /// The same validate-once transitions as \c openDoor (\c kClosed →
  /// \c kOpen; an already-open door is a successful no-op), resolved in
  /// O(1) with no coordinate lookup. Fails (no state change) for
  /// out-of-range indices and for any other status.
  Status openDoorByIndex(std::size_t doorIndex);

  /// \brief Close an open door by its compile-time index.
  ///
  /// The same validate-once transitions as \c closeDoor (\c kOpen →
  /// \c kClosed; an already-closed door is a successful no-op), resolved
  /// in O(1). Fails (no state change) for out-of-range indices and for any
  /// other status.
  Status closeDoorByIndex(std::size_t doorIndex);

  // -------------------------------------------------------------------------
  // Read-only runtime views
  // -------------------------------------------------------------------------

  /// \brief The atomic walls, in deterministic compile order.
  ///
  /// Wall indices used by \c RoomRuntime and \c DoorRuntime refer into this
  /// list. Rebuilt (and reordered) by every \c compile.
  const std::vector<WallRuntime> &walls() const noexcept;

  /// \brief Each compiled room's boundary as wall references, keyed by id.
  const std::map<RoomId, RoomRuntime> &roomsRuntime() const noexcept;

  /// \brief The compiled doors, in blueprint definition order.
  const std::vector<DoorRuntime> &doorsRuntime() const noexcept;

private:
  /// \brief The runtime door at the authoring coordinates, or \c nullptr.
  ///
  /// Matches (room, edgeIndex, t) within \c kGeometryEpsilon.
  const DoorRuntime *findDoor(RoomId room, std::size_t edgeIndex,
                              float t) const noexcept;

  /// Mutable twin of \c findDoor for the status-mutating operations.
  DoorRuntime *findDoor(RoomId room, std::size_t edgeIndex, float t) noexcept;

  /// The single open transition (SIM-012): \c kClosed → \c kOpen, or a
  /// successful no-op for \c kOpen; failure for every other status. The
  /// coordinate-addressed and index-addressed open operations share this
  /// core, so the transition has exactly one implementation.
  static Status applyOpen(DoorRuntime &door) noexcept;

  /// The single close transition (SIM-012): \c kOpen → \c kClosed, or a
  /// successful no-op for \c kClosed; failure for every other status.
  static Status applyClose(DoorRuntime &door) noexcept;

  /// Atomic walls, in deterministic compile order. The single referent of
  /// every wall index in the runtime state.
  std::vector<WallRuntime> walls_;

  /// Compiled room boundaries, keyed by issued id.
  std::map<RoomId, RoomRuntime> roomsRuntime_;

  /// Compiled doors, in blueprint definition order.
  std::vector<DoorRuntime> doorsRuntime_;

  /// Navigation graph: rebuilt by every compile, queried through findPath.
  NavigationGraph navigation_;
};

} // namespace barricade
