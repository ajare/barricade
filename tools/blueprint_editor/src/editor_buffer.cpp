// Issue #69: the edit buffer. See editor_buffer.hpp for the model.

#include "barricade_editor/editor_buffer.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/world/room.hpp"
#include "barricade_editor/editor_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace barricade {
namespace editor {

namespace {

/// \brief Diagnose why \c ring fails \c isSimplePolygon, mirroring its
/// rules R0–R4.
///
/// \c RoomDefinition::tryCreate reports only failure (no message), so the
/// buffer runs the same rules a second time purely to produce a diagnostic
/// for the status bar. The authority stays \c isSimplePolygon: this runs
/// only on rings it already rejected, and any disagreement shows up as a
/// generic message rather than a wrong one.
std::string describeInvalidRing(const std::vector<Vec2> &ring) {
  const std::size_t n = ring.size();
  if (n < 3) {
    return "ring needs at least 3 vertices (has " + std::to_string(n) + ")";
  }
  for (std::size_t i = 0; i < n; ++i) {
    if (!std::isfinite(ring[i].x) || !std::isfinite(ring[i].y)) {
      return "vertex " + std::to_string(i) + " has a non-finite coordinate";
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = i + 1; j < n; ++j) {
      if (approxEqual(ring[i], ring[j])) {
        return "vertices " + std::to_string(i) + " and " +
               std::to_string(j) + " are cospatial";
      }
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    const Vec2 &previous = ring[(i + n - 1) % n];
    const Vec2 &current = ring[i];
    const Vec2 &next = ring[(i + 1) % n];
    if (std::fabs(lineSide(previous, current, next)) <= kGeometryEpsilon) {
      return "vertex " + std::to_string(i) +
             " is collinear with its neighbours (redundant corner)";
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    const std::size_t iNext = (i + 1) % n;
    for (std::size_t j = i + 1; j < n; ++j) {
      const bool adjacent = (j == i + 1) || (i == 0 && j == n - 1);
      if (adjacent) {
        continue;
      }
      const std::size_t jNext = (j + 1) % n;
      if (segmentsIntersect(ring[i], ring[iNext], ring[j], ring[jNext])) {
        return "walls " + std::to_string(i) + " and " + std::to_string(j) +
               " intersect";
      }
    }
  }
  // isSimplePolygon rejected the ring but no rule matched: should be
  // unreachable; report generically rather than claim validity.
  return "ring is not a valid simple polygon";
}

} // namespace

void EditBuffer::revalidateRoom(std::size_t roomIndex) {
  RoomEntry &entry = rooms_[roomIndex];
  const auto definition =
      RoomDefinition::tryCreate(entry.name, entry.vertices);
  entry.valid = definition.has_value();
  entry.error = entry.valid ? std::string() : describeInvalidRing(entry.vertices);
}

std::size_t EditBuffer::addRoom(std::string name,
                                std::vector<Vec2> vertices) {
  RoomEntry entry;
  entry.name = std::move(name);
  entry.vertices = std::move(vertices);
  rooms_.push_back(std::move(entry));
  revalidateRoom(rooms_.size() - 1);
  return rooms_.size() - 1;
}

void EditBuffer::renameRoom(std::size_t roomIndex, std::string name) {
  if (roomIndex >= rooms_.size()) {
    return;
  }
  rooms_[roomIndex].name = std::move(name);
}

void EditBuffer::setRoomVertices(std::size_t roomIndex,
                                 std::vector<Vec2> vertices) {
  if (roomIndex >= rooms_.size()) {
    return;
  }
  rooms_[roomIndex].vertices = std::move(vertices);
  revalidateRoom(roomIndex);
}

void EditBuffer::removeRoom(std::size_t roomIndex) {
  if (roomIndex >= rooms_.size()) {
    return;
  }
  rooms_.erase(rooms_.begin() + static_cast<std::ptrdiff_t>(roomIndex));

  // Re-key the doors: drop the ones on the removed room, shift the ones
  // past it. Doors reference rooms by buffer index, so removal is a
  // re-indexing operation, not a blueprint operation.
  std::vector<DoorEntry> kept;
  kept.reserve(doors_.size());
  for (DoorEntry &door : doors_) {
    if (door.roomIndex == roomIndex) {
      continue;
    }
    if (door.roomIndex > roomIndex) {
      door.roomIndex -= 1;
    }
    kept.push_back(door);
  }
  doors_.swap(kept);
}

BufferResult EditBuffer::insertVertex(std::size_t roomIndex,
                                      std::size_t edgeIndex, Vec2 position) {
  if (roomIndex >= rooms_.size()) {
    return {false, "room index out of range"};
  }
  const std::vector<Vec2> &ring = rooms_[roomIndex].vertices;
  if (edgeIndex >= ring.size()) {
    return {false, "edge index out of range"};
  }

  // Split edge `edgeIndex`: the new vertex sits after ring position
  // `edgeIndex`, i.e. at ring position `edgeIndex + 1`.
  const std::vector<Vec2> &oldRing = rooms_[roomIndex].vertices;
  const Vec2 edgeStart = oldRing[edgeIndex];
  const Vec2 edgeEnd = oldRing[(edgeIndex + 1) % oldRing.size()];
  const Vec2 edgeDir = edgeEnd - edgeStart;
  const float edgeLenSq = dot(edgeDir, edgeDir);

  // Parameter of the new vertex along the old edge, clamped to [0, 1].
  // The click point is only guaranteed to be *near* the edge, so project
  // it; a degenerate edge splits at 0.
  float splitT = 0.0f;
  if (edgeLenSq > 0.0f) {
    splitT = std::clamp(dot(position - edgeStart, edgeDir) / edgeLenSq, 0.0f,
                        1.0f);
  }

  rooms_[roomIndex].vertices.insert(
      rooms_[roomIndex].vertices.begin() +
          static_cast<std::ptrdiff_t>(edgeIndex) + 1,
      position);

  // Re-key the doors on this room. A door's world position along the old
  // edge is t·L; the split edge's halves are s·L and (1−s)·L. Preserving
  // the world position therefore means:
  // - t < s: still on the first half — t' = t / s (both scale with L, so
  //   this is pure parameter space; no lengths needed);
  // - t > s: now on the second half — edgeIndex + 1 and t' = (t − s)/(1−s);
  // - t == s: the door sits exactly at the new vertex — keep it on the
  //   first half at its end (t' = 1).
  // Edges after the split keep their geometry but shift index by one.
  for (DoorEntry &door : doors_) {
    if (door.roomIndex != roomIndex) {
      continue;
    }
    if (door.edgeIndex == edgeIndex) {
      if (door.t < splitT) {
        door.t /= splitT; // splitT > 0 is implied by t < splitT, t >= 0.
      } else if (door.t > splitT) {
        door.edgeIndex += 1;
        door.t = (door.t - splitT) / (1.0f - splitT); // splitT < 1 implied.
      } else {
        door.t = 1.0f;
      }
    } else if (door.edgeIndex > edgeIndex) {
      door.edgeIndex += 1;
    }
  }

  revalidateRoom(roomIndex);
  return {true, {}};
}

BufferResult EditBuffer::removeVertex(std::size_t roomIndex,
                                      std::size_t vertexIndex) {
  if (roomIndex >= rooms_.size()) {
    return {false, "room index out of range"};
  }
  std::vector<Vec2> &ring = rooms_[roomIndex].vertices;
  if (vertexIndex >= ring.size()) {
    return {false, "vertex index out of range"};
  }
  if (ring.size() <= 3) {
    return {false, "a room ring needs at least 3 vertices"};
  }

  const std::size_t n = ring.size();
  ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(vertexIndex));

  // The two edges that touched the removed vertex lose their doors: a
  // door's authoring coordinates are its identity, and silently re-homing
  // them would move doors the author never placed.
  const std::size_t edgeBefore = (vertexIndex + n - 1) % n; // ends at the vertex
  const std::size_t edgeAfter = vertexIndex;                // starts at it
  std::vector<DoorEntry> kept;
  kept.reserve(doors_.size());
  for (DoorEntry &door : doors_) {
    if (door.roomIndex == roomIndex &&
        (door.edgeIndex == edgeBefore || door.edgeIndex == edgeAfter)) {
      continue; // Dropped with the vertex.
    }
    if (door.roomIndex == roomIndex && door.edgeIndex > vertexIndex) {
      door.edgeIndex -= 1; // Edges past the removed vertex shift down.
    }
    kept.push_back(door);
  }
  doors_.swap(kept);

  revalidateRoom(roomIndex);
  return {true, {}};
}

BufferResult EditBuffer::addDoor(std::size_t roomIndex, std::size_t edgeIndex,
                                 float t, float width) {
  const BufferResult check =
      checkDoorPlacement(roomIndex, edgeIndex, t, width);
  if (!check.ok) {
    return check;
  }
  doors_.push_back(DoorEntry{roomIndex, edgeIndex, t, width});
  return {true, {}};
}

BufferResult EditBuffer::checkDoorPlacement(std::size_t roomIndex,
                                            std::size_t edgeIndex, float t,
                                            float width) const {
  if (roomIndex >= rooms_.size()) {
    return {false, "room index out of range"};
  }
  const RoomEntry &room = rooms_[roomIndex];
  if (!room.valid) {
    return {false, "room is invalid: " + room.error};
  }
  const std::size_t n = room.vertices.size();
  if (edgeIndex >= n) {
    return {false, "edge index out of range"};
  }
  // Range checks written to reject NaN as well (mirrors Blueprint::addDoor).
  if (!(t >= 0.0f && t <= 1.0f)) {
    return {false, "t must lie in [0, 1]"};
  }
  if (!std::isfinite(width) || !(width > 0.0f)) {
    return {false, "width must be positive and finite"};
  }

  // Fit rule (editor-only; Blueprint::addDoor does not check this): t is the
  // door's centre and the door spans \c width metres along the edge, so it
  // overhangs when the centre sits within width/2 of either end. Measured
  // along the edge with a kGeometryEpsilon slack so a door that exactly fills
  // the wall is not rejected on float noise.
  const Vec2 a = room.vertices[edgeIndex];
  const Vec2 b = room.vertices[(edgeIndex + 1) % n];
  const Vec2 dirRaw = b - a;
  const float edgeLen = length(dirRaw);
  const float centreAlong = t * edgeLen; // Door centre, metres from \c a.
  const float half = width * 0.5f;
  if (centreAlong - half < -kGeometryEpsilon ||
      centreAlong + half > edgeLen + kGeometryEpsilon) {
    return {false, "door does not fit entirely within the wall"};
  }

  // Conflict rules against the doors already in the buffer. Only doors that
  // survive rebuild's pre-checks participate: a raw door (file-loaded) that
  // rebuild will skip must not block a new door, or the two layers would
  // disagree on the accept set.
  //
  // 1. Duplicate position (mirrors Blueprint::addDoor): runtime queries match
  //    t within kGeometryEpsilon, so two doors closer than that on the same
  //    edge reference are indistinguishable.
  // 2. Width overlap (editor-only): a shared wall can be referenced from
  //    either room's ring, so overlap is tested by collinearity of the two
  //    edges, not by (roomIndex, edgeIndex) equality — otherwise the same
  //    physical wall could host two overlapping doors via different rooms.
  const Vec2 dir = edgeLen > 0.0f ? dirRaw * (1.0f / edgeLen)
                                  : Vec2(1.0f, 0.0f);
  for (const DoorEntry &existing : doors_) {
    if (existing.roomIndex >= rooms_.size() ||
        !rooms_[existing.roomIndex].valid) {
      continue;
    }
    const std::size_t n2 = rooms_[existing.roomIndex].vertices.size();
    if (existing.edgeIndex >= n2) {
      continue;
    }
    if (!(existing.t >= 0.0f && existing.t <= 1.0f)) {
      continue;
    }
    if (!std::isfinite(existing.width) || !(existing.width > 0.0f)) {
      continue;
    }
    if (existing.roomIndex == roomIndex && existing.edgeIndex == edgeIndex &&
        std::fabs(existing.t - t) <= kGeometryEpsilon) {
      return {false, "another door already sits on this edge at this position"};
    }
    const std::vector<Vec2> &ring2 = rooms_[existing.roomIndex].vertices;
    const Vec2 a2 = ring2[existing.edgeIndex];
    const Vec2 b2 = ring2[(existing.edgeIndex + 1) % n2];
    if (std::fabs(lineSide(a, b, a2)) > kGeometryEpsilon ||
        std::fabs(lineSide(a, b, b2)) > kGeometryEpsilon) {
      continue; // Not collinear: a different wall, cannot overlap.
    }
    const Vec2 c2 = a2 + (b2 - a2) * existing.t;
    const float otherAlong = dot(c2 - a, dir); // Metres from \c a along \c dir.
    const float lo =
        std::max(centreAlong - half, otherAlong - existing.width * 0.5f);
    const float hi =
        std::min(centreAlong + half, otherAlong + existing.width * 0.5f);
    if (hi - lo > kGeometryEpsilon) {
      return {false, "door would overlap another door on this wall"};
    }
  }

  // Shared-span rule (editor-only, deliberately stricter than
  // Blueprint::addDoor's edge-level sharing): the door's exact span —
  // t is its centre, so it occupies [t·L − width/2, t·L + width/2] along
  // the edge — must lie entirely inside the stretch where another room's
  // ring also has a wall. A neighbour overlapping the wall further down
  // does not count: with a 10 m edge shared over [3, 7], only this room
  // has a wall at 1.5 m, so a door centred there is rejected.
  if (!isDoorSpanShared(*this, roomIndex, edgeIndex, t, width)) {
    return {false, "door does not lie entirely on a span shared by two rooms"};
  }

  return {true, {}};
}

std::size_t EditBuffer::appendDoorRaw(DoorEntry entry) {
  doors_.push_back(entry);
  return doors_.size() - 1;
}

void EditBuffer::setDoorWidth(std::size_t doorIndex, float width) {
  if (doorIndex < doors_.size()) {
    doors_[doorIndex].width = width;
  }
}

void EditBuffer::removeDoor(std::size_t doorIndex) {
  if (doorIndex >= doors_.size()) {
    return;
  }
  doors_.erase(doors_.begin() + static_cast<std::ptrdiff_t>(doorIndex));
}

bool EditBuffer::hasInvalidRoom() const noexcept {
  return std::any_of(rooms_.begin(), rooms_.end(),
                     [](const RoomEntry &entry) { return !entry.valid; });
}

void EditBuffer::clear() noexcept {
  rooms_.clear();
  doors_.clear();
}

} // namespace editor
} // namespace barricade