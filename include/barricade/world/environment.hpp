#pragma once

/// \file
/// \brief Environment: owner of the runtime (built) environment data
/// (SIM-003 ownership boundary; filled by SIM-008, split by SIM-009).
///
/// SIM-009 introduced the edit/runtime split: the authored inputs live in a
/// \c Blueprint (rooms and doors as designed), and the \c Environment owns
/// only the **runtime forms** derived from them:
/// - \c WallRuntime — the atomic built boundary segments, cut from the room
///   rings and shared between rooms that share a boundary;
/// - \c RoomRuntime — each room's boundary as wall references;
/// - \c DoorRuntime — each door's resolved placement plus its live status;
/// - structural connectivity (\c connectRooms / \c exits): explicit room-to-
///   room edges, unchanged from SIM-008. Doors gate traversal on top of
///   connectivity; they never duplicate it.
///
/// \par Compilation
/// \c compile(const Blueprint&) is the single writer of the derived runtime
/// state: it discards the previous walls / room runtimes / door runtimes and
/// rebuilds them from scratch, so nothing can go stale when rooms or doors
/// are added. Compilation is explicit — the caller mutates the blueprint,
/// then compiles; the environment never observes blueprint mutations. A
/// compile **resets every door status to \c DoorStatus::kClosed** (runtime
/// state is derived, not persisted). Connectivity (\c exits_) is not
/// derived and survives recompiles. See
/// docs/systems/blueprint-compilation.md for the full pipeline.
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
/// runtimes follow blueprint definition order, and adjacency lists are kept
/// sorted. Query results never depend on pointer values, hash order, or
/// operation interleaving beyond the operation sequence itself.
///
/// \par Exception safety
/// \c compile builds all runtime state in locals and move-assigns at the
/// end (moves are no-throw), giving a strong guarantee: an allocation
/// failure mid-compile leaves the previous runtime state intact. \c
/// connectRooms keeps SIM-008's strong guarantee: the two adjacency inserts
/// are rolled back via \c removeExit — which allocates nothing and cannot
/// throw — if the second throws, so no one-sided edge is ever left behind.
///
/// \par Scope of SIM-009
/// Door status mutation (open/close) and passability queries only: no door
/// removal, no door events, no locks/keys, no physical traversal (later M1
/// tickets consume \c isPassable).

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/wall.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace barricade {

/// \brief Owner of runtime environment data: walls, room runtimes, doors,
/// connectivity.
class Environment {
public:
  /// \brief Construct an empty environment: no walls, no doors, no
  /// connections. Compile a blueprint to populate the derived state.
  Environment() = default;

  /// \brief Rebuild all runtime state from a blueprint.
  ///
  /// Discards the previous \c walls(), \c roomsRuntime() and
  /// \c doorsRuntime() and rebuilds them from the blueprint's definitions:
  /// room edges are merged into collinear runs and cut at every vertex
  /// position lying on them (atomic walls), shared boundaries collapse to
  /// single walls referenced by both rooms, and every door definition is
  /// resolved to the wall containing its authored point. Door statuses reset
  /// to \c DoorStatus::kClosed. Connectivity (\c exits_) is not derived, so
  /// it survives recompiles — except that edges referencing rooms absent
  /// from the compiled blueprint are pruned, keeping the invariant that the
  /// environment never knows an uncompiled room.
  ///
  /// Strong guarantee: the new state is built entirely in locals and
  /// move-assigned at the end, so an exception (e.g. allocation failure)
  /// leaves the previous runtime state intact.
  ///
  /// Pure and deterministic: the same blueprint always produces the same
  /// runtime state, byte for byte.
  void compile(const Blueprint &blueprint);

  // -------------------------------------------------------------------------
  // Structural connectivity (SIM-008; validated against the compiled rooms)
  // -------------------------------------------------------------------------

  /// \brief Record that two rooms are connected, in both directions.
  ///
  /// Connectivity is explicit and geometric-independent (SIM-008): rooms do
  /// not need to share a wall to be connected. Doors (SIM-009) gate
  /// traversal on top of these edges; they never duplicate them.
  ///
  /// Both ids must exist in the **most recently compiled blueprint** (the
  /// environment only knows compiled rooms); compile a blueprint after
  /// adding rooms, before connecting them.
  ///
  /// \return \c Status::kOk and both adjacency lists updated; \c
  ///   Status::kFailure with no state change if either id is unknown, the
  ///   ids are equal (no self-loops), or the rooms are already connected
  ///   (explicit rejection rather than silent idempotence).
  Status connectRooms(RoomId a, RoomId b);

  /// \brief True iff a structural edge exists between \c a and \c b.
  ///
  /// Symmetric by construction. False for unknown ids and for \c a == \c b.
  bool isConnected(RoomId a, RoomId b) const noexcept;

  /// \brief The sorted list of rooms connected to \c id.
  ///
  /// Empty span for unknown ids. Structural only: door state does not
  /// appear here (check \c isPassable for traversal).
  std::span<const RoomId> exits(RoomId id) const noexcept;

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
  /// (fail-safe: no door, no passage).
  bool isPassable(RoomId room, std::size_t edgeIndex, float t) const;

  /// \brief The door's current status, or \c std::nullopt if no door exists
  /// at those authoring coordinates.
  std::optional<DoorStatus> doorStatus(RoomId room, std::size_t edgeIndex,
                                       float t) const;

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
  /// \brief Insert \c exitId into \c owner's adjacency list, keeping it
  /// sorted. Creates the list if absent.
  void addExitSorted(RoomId owner, RoomId exitId);

  /// \brief Erase \c exitId from \c owner's adjacency list; no-op if absent.
  ///
  /// Rollback half of \c connectRooms' strong guarantee. Does not allocate
  /// and cannot throw, so it is safe to call from a catch block.
  void removeExit(RoomId owner, RoomId exitId);

  /// \brief True iff \c id exists in the most recently compiled blueprint.
  bool hasCompiledRoom(RoomId id) const noexcept;

  /// \brief The runtime door at the authoring coordinates, or \c nullptr.
  ///
  /// Matches (room, edgeIndex, t) within \c kGeometryEpsilon.
  const DoorRuntime *findDoor(RoomId room, std::size_t edgeIndex,
                              float t) const noexcept;

  /// Mutable twin of \c findDoor for the status-mutating operations.
  DoorRuntime *findDoor(RoomId room, std::size_t edgeIndex, float t) noexcept;

  /// Atomic walls, in deterministic compile order. The single referent of
  /// every wall index in the runtime state.
  std::vector<WallRuntime> walls_;

  /// Compiled room boundaries, keyed by issued id.
  std::map<RoomId, RoomRuntime> roomsRuntime_;

  /// Compiled doors, in blueprint definition order.
  std::vector<DoorRuntime> doorsRuntime_;

  /// Structural adjacency: room id -> sorted list of connected room ids.
  /// Survives recompiles (connectivity is explicit, not derived); looked up
  /// defensively, so rooms without an entry are simply unconnected.
  std::map<RoomId, std::vector<RoomId>> exits_;
};

} // namespace barricade