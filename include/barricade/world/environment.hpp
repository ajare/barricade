#pragma once

/// \file
/// \brief Environment: the single owner of environment data (SIM-003
/// ownership boundary, filled by SIM-008).
///
/// SIM-003 pinned the ownership decision: environment data has exactly one
/// owner, and it lives here — \c WorldState holds one \c Environment by
/// value, and SIM-009 (doors) will add members to this class rather than
/// introduce a second environment owner.
///
/// SIM-008 fills the boundary with the room store:
/// - \c RoomDefinition values, held by id;
/// - \c RoomId issuance (rooms are **not** entities per the SIM-002 scope
///   rule, so the entity registry cannot mint these ids — the Environment's
///   own counter does);
/// - structural connectivity: which rooms are connected by an edge. Doors
///   (SIM-009) will gate these edges; they never duplicate them, which is
///   what makes "room connections and door state cannot disagree silently"
///   achievable.
///
/// \par What rooms are not
/// Per the SIM-002 scope rule, rooms are explicit data structures, never
/// entities: they never touch \c EntityRegistry or entt. World-object
/// *entity instances* (characters, threats, objects that are entities)
/// remain registry-backed; \c Environment holds no parallel object store.
///
/// \par Determinism
/// All backing stores are ordered: ids are issued ascending, adjacency lists
/// are kept sorted, and iteration (\c rooms()) follows \c RoomId order.
/// Query results never depend on pointer values, hash order, or operation
/// interleaving beyond the operation sequence itself.
///
/// \par Exception safety
/// \c connectRooms offers a **strong guarantee**: the two adjacency inserts
/// are not jointly no-throw (each may allocate), so if the second throws
/// the first is rolled back via \c removeExit — which allocates nothing and
/// cannot throw, making it safe inside the catch block. The symmetry
/// invariant (\c isConnected(a,b) ⇔ \c isConnected(b,a)) therefore survives
/// an allocation failure; no one-sided edge is ever left behind. Caveat:
/// the rollback path needs fault injection to reach and has no dedicated
/// unit test — it is covered by the adjacency fuzz invariants and the
/// symmetry tests instead.
///
/// \par Scope of SIM-008
/// No navigation logic (SIM-011 builds algorithms on top of this data), no
/// runtime room mutation (M1 rooms have nothing mutable; doors carry the
/// mutable connectivity state), no events (nothing consumes them yet).

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/world/room.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

namespace barricade {

/// \brief Owner of environment data: rooms, (later) doors, connectivity.
class Environment {
public:
  /// \brief Construct an empty environment: no rooms, no connections.
  Environment() = default;

  /// \brief Register a room and issue its identity.
  ///
  /// The definition is copied into the environment; the caller keeps its
  /// own copy. The issued id is the next in the environment's ascending
  /// sequence, starting at \c RoomId(1) and never the invalid sentinel.
  ///
  /// \param definition the room to register (already validated by
  ///   \c RoomDefinition::tryCreate).
  /// \param out receives the issued id on success.
  /// \return \c Status::kOk and a valid \c out, or \c Status::kFailure with
  ///   no state change if the id space is exhausted (practically
  ///   unreachable; keeps the invalid sentinel unallocatable for every
  ///   input, mirroring \c WorldState::advance's overflow guard).
  Status addRoom(const RoomDefinition &definition, RoomId &out);

  /// \brief True iff a room with this id is registered.
  ///
  /// Safe for every input, including the invalid sentinel and never-issued
  /// values: they simply resolve to false.
  bool hasRoom(RoomId id) const noexcept;

  /// \brief The definition of a registered room, or null.
  ///
  /// Null for unregistered, invalid or never-issued ids — safe for every
  /// input. The pointer is stable for the lifetime of the environment
  /// (rooms are never removed in M1, and \c std::map insertion never
  /// invalidates references to existing elements).
  const RoomDefinition *room(RoomId id) const noexcept;

  /// \brief Structurally connect two registered rooms.
  ///
  /// Connection is symmetric and recorded in both adjacency lists;
  /// \c isConnected(a, b) == isConnected(b, a) afterwards. This is the
  /// *structural* connection SIM-008 defines: SIM-009 doors will gate
  /// traversal over these edges without changing them.
  ///
  /// \return \c Status::kOk on success; \c Status::kFailure with no state
  ///   change if either id is unregistered, the two ids are equal, or the
  ///   rooms are already connected.
  ///
  /// \throws nothing of its own. The two adjacency inserts are not jointly
  ///   no-throw, so the edge is recorded with a **strong guarantee**: if the
  ///   second insert throws (allocation failure), the first is undone before
  ///   the exception propagates, leaving the symmetry invariant above intact
  ///   rather than a one-sided edge no query can see from both ends.
  Status connectRooms(RoomId a, RoomId b);

  /// \brief True iff a structural connection exists between the two rooms.
  ///
  /// False for unregistered ids and for \c a == \c b (a room is not
  /// connected to itself). Safe for every input.
  bool isConnected(RoomId a, RoomId b) const noexcept;

  /// \brief The exits of a room, ascending by \c RoomId.
  ///
  /// Empty for an unregistered room or a room with no connections. The
  /// span is stable while the environment is unmodified.
  std::span<const RoomId> exits(RoomId id) const noexcept;

  /// \brief Number of registered rooms.
  std::size_t roomCount() const noexcept { return rooms_.size(); }

  /// \brief All registered rooms, keyed by \c RoomId in ascending order.
  ///
  /// Read-only iteration seam: SIM-011 builds the navigation graph by
  /// iterating rooms and their exits. The backing map is ordered, so
  /// iteration order is deterministic and equals id order.
  const std::map<RoomId, RoomDefinition> &rooms() const noexcept {
    return rooms_;
  }

private:
  /// \brief Append \c exitId to \c owner's adjacency list, keeping it
  /// sorted. \c owner must be registered and the edge must not already
  /// exist (connectRooms checks both).
  void addExitSorted(RoomId owner, RoomId exitId);

  /// \brief Erase \c exitId from \c owner's adjacency list; no-op if absent.
  ///
  /// Rollback half of \c connectRooms' strong guarantee. Does not allocate
  /// and cannot throw, so it is safe to call from a catch block.
  void removeExit(RoomId owner, RoomId exitId);

  /// Registered rooms, keyed by issued id. Ordered map: deterministic
  /// iteration in RoomId order.
  std::map<RoomId, RoomDefinition> rooms_;

  /// Structural adjacency: room id -> sorted list of connected room ids.
  /// Every registered room has an entry (empty when unconnected), so
  /// lookups are uniform.
  std::map<RoomId, std::vector<RoomId>> exits_;

  /// Next id to issue. Starts at 1 (0 is never issued, keeping ids
  /// unambiguous in diagnostics) and stops short of the invalid sentinel.
  std::uint64_t nextRoomId_ = 1;
};

} // namespace barricade