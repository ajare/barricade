#pragma once

/// \file
/// \brief The editor's edit buffer: plain-data room and door entries
/// (issue #69, proposal §4.2).
///
/// The buffer is the editor's single source of truth. It deliberately
/// mirrors the file format (tools/blueprint_editor/docs §6 of the proposal):
/// rooms are an ordered vector of \c RoomEntry, doors reference rooms by
/// **buffer index** — never by \c RoomId, because ids are issued per
/// blueprint and re-minted on every rebuild.
///
/// \par The rebuild rule
/// Applying buffer changes to the simulation means building a fresh
/// \c barricade::Blueprint from the buffer (see rebuild.hpp) and compiling
/// it. \c Blueprint only grows by design; the editor models deletion as
/// rebuild-without-entry, so the shipped API stays untouched.
///
/// \par Live validation
/// Every room mutation runs \c RoomDefinition::tryCreate. An invalid ring
/// is **kept** in the buffer (so the author can fix it) but marked invalid
/// with the error message; rebuild skips and flags it.
///
/// No imgui, no GL: this header is pure data over core types.

#include "barricade/core/vec2.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace barricade {
namespace editor {

/// \brief One authored room: name + vertex ring, plus live validation state.
struct RoomEntry {
  /// Diagnostic label (may repeat; never used for identity).
  std::string name;

  /// The ordered vertex ring; the closing wall (last → first) is implicit,
  /// so the first vertex must not be repeated at the end.
  std::vector<Vec2> vertices;

  /// \c true iff the ring currently passes \c RoomDefinition::tryCreate.
  /// Updated on every mutation; \c false rings are kept so the author can
  /// fix them (proposal §4.2).
  bool valid = false;

  /// Validation message from the last \c tryCreate attempt; empty when
  /// \c valid.
  std::string error;
};

/// \brief One authored door: room by buffer index, edge, position, width.
///
/// Same shape as the file format's door entries. \c roomIndex is an index
/// into \c EditBuffer::rooms — never a \c RoomId.
struct DoorEntry {
  /// Index into the buffer's room vector (authoring order).
  std::size_t roomIndex = 0;

  /// Index into the referenced room's vertex ring: the edge runs from
  /// \c vertices[edgeIndex] to \c vertices[(edgeIndex + 1) % n].
  std::size_t edgeIndex = 0;

  /// Position along that edge, in [0, 1].
  float t = 0.0f;

  /// Door width in metres, > 0.
  float width = 1.0f;
};

/// \brief Result of a fallible buffer operation: success or a diagnostic.
struct BufferResult {
  bool ok = false;
  std::string message; ///< Diagnostic on failure; empty on success.
};

/// \brief The edit buffer: rooms and doors as plain data.
///
/// All mutating operations keep the buffer self-consistent:
/// - removing a room re-indexes (or drops) the doors that referenced it;
/// - inserting a vertex shifts the \c edgeIndex of doors on edges at or
///   after the insertion point;
/// - removing a vertex drops the doors on the two edges that touched it.
///
/// Door *geometry* validity (shared-edge requirement, duplicate \c t) is
/// re-checked by rebuild (via \c Blueprint::addDoor, the authority) and by
/// \c EditBuffer::addDoor for live feedback; a door entry that exists in
/// the buffer is a candidate, not a guarantee.
class EditBuffer {
public:
  // -----------------------------------------------------------------------
  // Rooms
  // -----------------------------------------------------------------------

  /// \brief Append a room entry and validate its ring.
  ///
  /// The ring is checked with \c RoomDefinition::tryCreate; an invalid ring
  /// is still appended (marked invalid with the error message) so the author
  /// can fix it in place.
  ///
  /// \return the buffer index of the new entry.
  std::size_t addRoom(std::string name, std::vector<Vec2> vertices);

  /// \brief Rename a room (diagnostic label only). No-op for unknown index.
  void renameRoom(std::size_t roomIndex, std::string name);

  /// \brief Replace a room's vertex ring and re-validate it.
  ///
  /// No-op for unknown index. Does **not** re-key door \c edgeIndex values:
  /// callers that change edge topology (insert/remove vertex) use
  /// \c insertVertex / \c removeVertex, which do. A wholesale ring
  /// replacement keeps the doors as-is; rebuild re-validates them against
  /// the new geometry and flags whatever no longer holds.
  void setRoomVertices(std::size_t roomIndex, std::vector<Vec2> vertices);

  /// \brief Remove a room entry.
  ///
  /// Doors referencing the removed room are dropped; doors referencing
  /// later rooms have their \c roomIndex decremented. No-op for unknown
  /// index.
  void removeRoom(std::size_t roomIndex);

  /// \brief Number of room entries.
  std::size_t roomCount() const noexcept { return rooms_.size(); }

  /// \brief The room entries, in authoring order.
  const std::vector<RoomEntry> &rooms() const noexcept { return rooms_; }

  /// \brief True iff \c roomIndex is in range.
  bool hasRoom(std::size_t roomIndex) const noexcept {
    return roomIndex < rooms_.size();
  }

  // -----------------------------------------------------------------------
  // Vertices (edge-topology aware)
  // -----------------------------------------------------------------------

  /// \brief Insert a vertex into a room's ring, splitting one edge.
  ///
  /// The new vertex is inserted at ring position \c vertexIndex (0-based,
  /// after the vertex \c edgeIndex), splitting edge \c edgeIndex into two.
  /// Doors on edges after the split have their \c edgeIndex incremented;
  /// doors on the split edge itself keep their edge and rescale \c t, so
  /// they stay at the world position the author placed them at. The room
  /// is re-validated (the ring may become invalid — e.g. a vertex dragged
  /// onto another — and the entry is flagged).
  ///
  /// \return success, or failure when the room/edge is out of range.
  BufferResult insertVertex(std::size_t roomIndex, std::size_t edgeIndex,
                            Vec2 position);

  /// \brief Remove a vertex from a room's ring.
  ///
  /// The two edges that touched \c vertexIndex lose their doors (a door's
  /// authoring coordinates are its identity; silently re-homing them would
  /// move doors the author never placed). All other edge indices at or
  /// after \c vertexIndex shift down by one; the room is re-validated.
  ///
  /// Refuses to drop the ring below 3 vertices (the minimum a valid room
  /// can have).
  ///
  /// \return success, or failure when the room/vertex is out of range or
  ///   removal would leave fewer than 3 vertices.
  BufferResult removeVertex(std::size_t roomIndex, std::size_t vertexIndex);

  // -----------------------------------------------------------------------
  // Doors
  // -----------------------------------------------------------------------

  /// \brief Test whether a door could be appended, without appending it.
  ///
  /// Runs the full placement validation that \c addDoor applies, so the
  /// ghost-door preview can show a door only where a click would actually
  /// succeed. Live checks mirroring \c Blueprint::addDoor (the rebuild
  /// authority): the room exists and is valid, the edge index is in range,
  /// \c t lies in [0, 1] (NaN rejected), \c width is positive and finite,
  /// and no other door in the buffer sits on the same edge within
  /// \c kGeometryEpsilon of this \c t.
  ///
  /// On top of that, three editor-only placement rules. The compiler does
  /// not enforce these, so the buffer is deliberately stricter than the
  /// rebuild authority — it can reject a door the compiler would accept,
  /// never the reverse:
  /// - \b fit: the door must lie entirely within its edge. \c t is the
  ///   centre and the door spans \c width metres, so a door whose centre is
  ///   within \c width/2 of an edge end overhangs and is rejected.
  /// - \b overlap: the door must not overlap another door on the same wall.
  ///   A shared wall can be referenced from either room's ring, so this is
  ///   tested by edge collinearity, not by \c (roomIndex, edgeIndex)
  ///   equality.
  /// - \b shared span: the door's exact span — \c [t·L − width/2,
  ///   t·L + width/2] metres along an edge of length \c L — must lie
  ///   entirely inside the stretch where another room's ring also has a
  ///   wall (\c isDoorSpanShared). \c Blueprint::addDoor only checks that
  ///   the edges overlap \em somewhere, so a neighbour covering the wall
  ///   further down does not make the rest of the edge placeable.
  ///
  /// \return success, or failure with the reason in \c message.
  BufferResult checkDoorPlacement(std::size_t roomIndex, std::size_t edgeIndex,
                                  float t, float width) const;

  /// \brief Append a door entry after validating it against the buffer.
  ///
  /// Validation is exactly \c checkDoorPlacement (see there for the rules);
  /// on success the entry is appended, on failure nothing changes.
  ///
  /// \return success, or failure with the reason in \c message; nothing is
  ///   appended on failure.
  BufferResult addDoor(std::size_t roomIndex, std::size_t edgeIndex, float t,
                       float width);

  /// \brief Append a door entry verbatim, without validation.
  ///
  /// For callers that have already enforced the format-level rules (the
  /// file loader): geometry-level validity — shared edge, duplicate \c t —
  /// stays the rebuild step's job, so a hand-authored file loads even when
  /// a door cannot compile, and the author sees the rejection in the
  /// status bar instead of losing the whole file. Interactive callers
  /// want \c addDoor.
  ///
  /// \return the buffer index of the new entry.
  std::size_t appendDoorRaw(DoorEntry entry);

  /// \brief Set a door's width (inspector edit). No range enforcement:
  /// rebuild re-validates and flags a non-positive or non-finite width.
  /// No-op for unknown index.
  void setDoorWidth(std::size_t doorIndex, float width);

  /// \brief Remove a door entry; later entries shift down.
  /// No-op for unknown index.
  void removeDoor(std::size_t doorIndex);

  /// \brief Number of door entries.
  std::size_t doorCount() const noexcept { return doors_.size(); }

  /// \brief The door entries, in authoring order.
  const std::vector<DoorEntry> &doors() const noexcept { return doors_; }

  /// \brief True iff \c doorIndex is in range.
  bool hasDoor(std::size_t doorIndex) const noexcept {
    return doorIndex < doors_.size();
  }

  // -----------------------------------------------------------------------
  // Whole-buffer state
  // -----------------------------------------------------------------------

  /// \brief True iff any room entry is currently invalid.
  bool hasInvalidRoom() const noexcept;

  /// \brief Drop every room and door (New).
  void clear() noexcept;

private:
  /// Re-validate \c rooms_[roomIndex] in place (updates \c valid / \c error).
  void revalidateRoom(std::size_t roomIndex);

  std::vector<RoomEntry> rooms_;
  std::vector<DoorEntry> doors_;
};

} // namespace editor
} // namespace barricade