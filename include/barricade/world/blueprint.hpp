#pragma once

/// \file
/// \brief Blueprint: the owner of the authored (edit-form) environment data
/// (SIM-009).
///
/// The blueprint is the **edit side** of the edit/runtime split: it holds
/// the stable authored inputs — \c RoomDefinition values and \c
/// DoorDefinition values — and issues \c RoomIds. Nothing here is runtime
/// state: the blueprint never changes once a room or door is added (it only
/// grows), and it contains no geometry derived from those inputs.
///
/// \par Relationship to Environment
/// \c Environment owns the **runtime side** (\c WallRuntime, \c
/// RoomRuntime, \c DoorRuntime) and builds it by calling \c
/// Environment::compile(const Blueprint&). The caller orchestrates: mutate
/// the blueprint, then compile. The environment cannot observe blueprint
/// mutations, so until \c compile runs the runtime reflects the last
/// compiled blueprint.
///
/// \par What the blueprint is not
/// Per the SIM-002 scope rule, rooms and doors are explicit data structures,
/// never entities: the blueprint never touches \c EntityRegistry or entt.
/// It is also not a simulation object — no systems mutate it during play;
/// doors change status on the \c Environment's runtime side instead.
///
/// \par Determinism
/// Rooms are held in a \c std::map keyed by issued \c RoomId (ascending
/// issuance, ordered iteration); door definitions keep insertion order.
/// Compilation is a pure function of these two stores.

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/room.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace barricade {

/// \brief Owner of the authored environment: room and door definitions.
class Blueprint {
public:
  /// \brief Construct an empty blueprint: no rooms, no doors.
  Blueprint() = default;

  /// \brief Register a room and issue its identity.
  ///
  /// The definition is copied into the blueprint; the caller keeps its own
  /// copy. The issued id is the next in the blueprint's ascending sequence,
  /// starting at \c RoomId(1) and never the invalid sentinel.
  ///
  /// \param definition the room to register (already validated by
  ///   \c RoomDefinition::tryCreate).
  /// \param out receives the issued id on success.
  /// \return \c Status::kOk and a valid \c out, or \c Status::kFailure with
  ///   no state change if the id space is exhausted (practically
  ///   unreachable; keeps the invalid sentinel unallocatable for every
  ///   input, mirroring \c WorldState::advance's overflow guard).
  ///
  /// Moved here from \c Environment in SIM-009: the blueprint owns the room
  /// store, so it mints the ids.
  Status addRoom(const RoomDefinition &definition, RoomId &out);

  /// \brief Author a door against a room edge.
  ///
  /// The door is placed on the edge from \c vertices[edgeIndex] to
  /// \c vertices[(edgeIndex + 1) % n] of room \c room, at parameter
  /// \c t ∈ [0, 1] along that edge, with the given \c width. Validation
  /// (validate-once): the room must exist, the edge index must be in range,
  /// \c t must lie in [0, 1], \c width must be positive and finite, no
  /// other door on the same edge may already exist within
  /// \c kGeometryEpsilon of this \c t (runtime queries match \c t with
  /// that tolerance, so two doors closer than it would be
  /// indistinguishable), and the edge must be
  /// be **shared** — at least one other room's ring must contain an edge
  /// collinear with and overlapping this one. A door on an exterior edge
  /// has nothing to connect and is rejected.
  ///
  /// Sharing is an **edge-level** property: on a partially-shared (T-junction)
  /// edge, a door is accepted at any position along the edge, including
  /// positions outside the overlap itself. Position-level refinement is a
  /// deliberate follow-up beyond SIM-009.
  ///
  /// On success the definition is appended (insertion order) and nothing
  /// else changes: the runtime side updates on the next
  /// \c Environment::compile. On failure nothing is recorded.
  ///
  /// Doors have no id: the authoring coordinate triple
  /// (\c room, \c edgeIndex, \c t) is the door's identity, and it never
  /// changes once authored.
  ///
  /// \return \c Status::kOk on success, \c Status::kFailure otherwise.
  Status addDoor(RoomId room, std::size_t edgeIndex, float t, float width);

  /// \brief True iff a room with this id is registered.
  bool hasRoom(RoomId id) const noexcept;

  /// \brief The definition for \c id, or \c nullptr if unregistered.
  const RoomDefinition *room(RoomId id) const noexcept;

  /// \brief Number of registered rooms.
  std::size_t roomCount() const noexcept;

  /// \brief All registered rooms, keyed by issued id (ascending).
  const std::map<RoomId, RoomDefinition> &rooms() const noexcept;

  /// \brief All door definitions, in authoring (insertion) order.
  const std::vector<DoorDefinition> &doors() const noexcept;

private:
  /// Registered rooms, keyed by issued id. Ordered map: deterministic
  /// iteration in RoomId order.
  std::map<RoomId, RoomDefinition> rooms_;

  /// Authored doors, in insertion order. Compilation is a pure function of
  /// this sequence and \c rooms_.
  std::vector<DoorDefinition> doorDefinitions_;

  /// Next id to issue. Starts at 1 (0 is never issued, keeping ids
  /// unambiguous in diagnostics) and stops short of the invalid sentinel.
  std::uint64_t nextRoomId_ = 1;
};

} // namespace barricade