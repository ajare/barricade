// SIM-009: Blueprint — owner of the authored (edit-form) environment data.
// See blueprint.hpp for the edit/runtime split and the ownership model.

#include "barricade/world/blueprint.hpp"

#include "barricade/core/geometry.hpp"

#include <algorithm>
#include <cmath>

namespace barricade {

namespace {

/// \brief True iff segments e0→e1 and f0→f1 are collinear (within
/// kGeometryEpsilon) and overlap in more than a point.
///
/// Collinearity is the perpendicular distance of both of the other
/// segment's endpoints from the source edge's line. The overlap is
/// measured on the source edge's parameter axis and converted back to
/// metres, so the threshold is a Euclidean length like everywhere else.
/// Segments that only touch at an endpoint (two exterior edges meeting at
/// a corner) do not overlap — a door there would connect nothing.
bool segmentsCollinearOverlap(const Vec2 &e0, const Vec2 &e1, const Vec2 &f0,
                              const Vec2 &f1) {
  if (std::fabs(lineSide(e0, e1, f0)) > kGeometryEpsilon) {
    return false;
  }
  if (std::fabs(lineSide(e0, e1, f1)) > kGeometryEpsilon) {
    return false;
  }
  const Vec2 dir = e1 - e0;
  const float lenSq = dot(dir, dir);
  if (lenSq <= 0.0f) {
    return false; // Degenerate source edge; rings never contain one.
  }
  const float tf0 = dot(f0 - e0, dir) / lenSq;
  const float tf1 = dot(f1 - e0, dir) / lenSq;
  const float lo = std::max(0.0f, std::min(tf0, tf1));
  const float hi = std::min(1.0f, std::max(tf0, tf1));
  // Parameter overlap converted to metres: (hi − lo)·|dir|.
  return (hi - lo) * std::sqrt(lenSq) > kGeometryEpsilon;
}

} // namespace

Status Blueprint::addRoom(const RoomDefinition &definition, RoomId &out) {
  // Id-space guard: never issue the invalid sentinel (and nothing above
  // it). Practically unreachable, but the guarantee holds for every input,
  // mirroring WorldState::advance's overflow guard.
  if (nextRoomId_ >= RoomId::kInvalidRaw) {
    return Status::kFailure;
  }
  const RoomId id(nextRoomId_);
  rooms_.emplace(id, definition);
  out = id;
  ++nextRoomId_;
  return Status::kOk;
}

Status Blueprint::addDoor(RoomId room, std::size_t edgeIndex, float t,
                          float width) {
  // Validate-once: every field is checked here so that a definition that
  // exists is a valid author input, and the compile pass can treat it as
  // an invariant.
  const auto roomIt = rooms_.find(room);
  if (roomIt == rooms_.end()) {
    return Status::kFailure; // Unknown room.
  }
  const std::vector<Vec2> &ring = roomIt->second.vertices();
  if (edgeIndex >= ring.size()) {
    return Status::kFailure; // Edge index outside the room's ring.
  }
  // Range checks written to reject NaN as well: NaN fails every comparison,
  // so !(t >= 0 && t <= 1) catches t = NaN.
  if (!(t >= 0.0f && t <= 1.0f)) {
    return Status::kFailure;
  }
  if (!std::isfinite(width) || !(width > 0.0f)) {
    return Status::kFailure;
  }

  // Shared-edge requirement: a door only lands where two rooms share a
  // wall. The authored edge must be collinear with and overlap an edge of
  // some other room; an exterior edge has nothing to connect.
  const Vec2 e0 = ring[edgeIndex];
  const Vec2 e1 = ring[(edgeIndex + 1) % ring.size()];
  bool shared = false;
  for (const auto &[otherId, otherDef] : rooms_) {
    if (otherId == room) {
      continue; // A simple polygon cannot share an edge with itself.
    }
    const std::vector<Vec2> &otherRing = otherDef.vertices();
    for (std::size_t k = 0; k < otherRing.size(); ++k) {
      if (segmentsCollinearOverlap(e0, e1, otherRing[k],
                                   otherRing[(k + 1) % otherRing.size()])) {
        shared = true;
        break;
      }
    }
    if (shared) {
      break;
    }
  }
  if (!shared) {
    return Status::kFailure;
  }

  // The authoring coordinate triple is the door's identity, and runtime
  // queries match t within kGeometryEpsilon: reject anything within that
  // tolerance of an existing door on the same edge, so two doors can never
  // exist that queries cannot tell apart.
  for (const DoorDefinition &existing : doorDefinitions_) {
    if (existing.room == room && existing.edgeIndex == edgeIndex &&
        std::fabs(existing.t - t) <= kGeometryEpsilon) {
      return Status::kFailure;
    }
  }

  doorDefinitions_.push_back(DoorDefinition{room, edgeIndex, t, width});
  return Status::kOk;
}

bool Blueprint::hasRoom(RoomId id) const noexcept {
  return rooms_.find(id) != rooms_.end();
}

const RoomDefinition *Blueprint::room(RoomId id) const noexcept {
  const auto it = rooms_.find(id);
  return it != rooms_.end() ? &it->second : nullptr;
}

std::size_t Blueprint::roomCount() const noexcept { return rooms_.size(); }

const std::map<RoomId, RoomDefinition> &Blueprint::rooms() const noexcept {
  return rooms_;
}

const std::vector<DoorDefinition> &Blueprint::doors() const noexcept {
  return doorDefinitions_;
}

} // namespace barricade