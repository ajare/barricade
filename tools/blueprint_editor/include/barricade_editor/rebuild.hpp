#pragma once

/// \file
/// \brief The rebuild step: edit buffer → fresh \c Blueprint
/// (proposal §4.2).
///
/// "Deletion" is modelled as rebuild-without-entry: the buffer is the
/// truth, the blueprint is a derived, disposable view. Rooms are added in
/// buffer order (ids 1..n in that order), doors are mapped through the
/// index table — the file format and the buffer store **buffer indices**,
/// never raw \c RoomIds, because ids are re-issued per blueprint.
///
/// Invalid room entries are skipped and flagged; doors referencing a
/// skipped room, or failing \c Blueprint::addDoor's validation, are
/// skipped with a message. Rebuild never fails wholesale: the author keeps
/// whatever is valid.

#include "barricade/world/blueprint.hpp"
#include "barricade_editor/editor_buffer.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace barricade {
namespace editor {

/// \brief Sentinel in \c RebuildReport::doorRuntimeIndices: the door was
/// skipped, no compiled door exists for it.
inline constexpr std::size_t kNoRuntimeIndex = static_cast<std::size_t>(-1);

/// \brief Outcome of a rebuild: the fresh blueprint plus what was skipped.
struct RebuildReport {
  /// The freshly built blueprint. Empty when every entry was skipped.
  Blueprint blueprint;

  /// One message per skipped room or door, in buffer order. Empty means
  /// everything made it into the blueprint.
  std::vector<std::string> messages;

  /// Number of room entries skipped (invalid rings).
  std::size_t skippedRooms = 0;

  /// Number of door entries skipped.
  std::size_t skippedDoors = 0;

  /// Per buffer room: the issued \c RoomId, or an invalid id when the room
  /// was skipped. Lets the app map a selected buffer room to the compiled
  /// environment. Issued ids exist only for the lifetime of this blueprint
  /// — never persist them.
  std::vector<RoomId> roomIds;

  /// Per buffer door: the index into \c Environment::doorsRuntime() after
  /// compiling this blueprint, or \c npos when the door was skipped. The
  /// runtime list follows blueprint definition order, i.e. buffer order
  /// minus the skips.
  std::vector<std::size_t> doorRuntimeIndices;

  /// \brief True iff nothing was skipped.
  bool clean() const noexcept { return messages.empty(); }
};

/// \brief Build a fresh \c Blueprint from the buffer.
///
/// Deterministic: the same buffer always produces the same blueprint
/// (rooms in buffer order, doors in buffer order). The issued ids are
/// 1..n in room order — never persisted, never cached across rebuilds.
RebuildReport rebuildBlueprint(const EditBuffer &buffer);

} // namespace editor
} // namespace barricade