// Issue #69: editor geometry helpers. See editor_geometry.hpp.

#include "barricade_editor/editor_geometry.hpp"

#include "barricade/core/geometry.hpp"

#include <algorithm>
#include <cmath>

namespace barricade {
namespace editor {

bool segmentsCollinearOverlap(const Vec2 &a0, const Vec2 &a1, const Vec2 &b0,
                              const Vec2 &b1) {
  // Mirrors src/world/blueprint.cpp's anonymous-namespace helper exactly:
  // collinearity is the perpendicular distance of both of the other
  // segment's endpoints from the source line; the overlap is measured on
  // the source edge's parameter axis and converted back to metres.
  if (std::fabs(lineSide(a0, a1, b0)) > kGeometryEpsilon) {
    return false;
  }
  if (std::fabs(lineSide(a0, a1, b1)) > kGeometryEpsilon) {
    return false;
  }
  const Vec2 dir = a1 - a0;
  const float lenSq = dot(dir, dir);
  if (lenSq <= 0.0f) {
    return false; // Degenerate source edge; rings never contain one.
  }
  const float tb0 = dot(b0 - a0, dir) / lenSq;
  const float tb1 = dot(b1 - a0, dir) / lenSq;
  const float lo = std::max(0.0f, std::min(tb0, tb1));
  const float hi = std::min(1.0f, std::max(tb0, tb1));
  // Parameter overlap converted to metres: (hi − lo)·|dir|.
  return (hi - lo) * std::sqrt(lenSq) > kGeometryEpsilon;
}

bool isEdgeShared(const EditBuffer &buffer, std::size_t roomIndex,
                  std::size_t edgeIndex) {
  if (roomIndex >= buffer.roomCount()) {
    return false;
  }
  const RoomEntry &room = buffer.rooms()[roomIndex];
  const std::size_t n = room.vertices.size();
  if (edgeIndex >= n || n == 0) {
    return false;
  }
  const Vec2 e0 = room.vertices[edgeIndex];
  const Vec2 e1 = room.vertices[(edgeIndex + 1) % n];
  for (std::size_t other = 0; other < buffer.roomCount(); ++other) {
    if (other == roomIndex) {
      continue; // A simple polygon cannot share an edge with itself.
    }
    // Invalid rings never make it into the rebuilt blueprint, so they
    // can never be the other half of a shared edge — counting them here
    // would let addDoor accept doors rebuild then rejects.
    if (!buffer.rooms()[other].valid) {
      continue;
    }
    const std::vector<Vec2> &otherRing = buffer.rooms()[other].vertices;
    for (std::size_t k = 0; k < otherRing.size(); ++k) {
      if (segmentsCollinearOverlap(e0, e1, otherRing[k],
                                   otherRing[(k + 1) % otherRing.size()])) {
        return true;
      }
    }
  }
  return false;
}

bool isDoorSpanShared(const EditBuffer &buffer, std::size_t roomIndex,
                      std::size_t edgeIndex, float t, float width) {
  if (roomIndex >= buffer.roomCount()) {
    return false;
  }
  const RoomEntry &room = buffer.rooms()[roomIndex];
  const std::size_t n = room.vertices.size();
  if (edgeIndex >= n || n == 0) {
    return false;
  }
  const Vec2 a = room.vertices[edgeIndex];
  const Vec2 b = room.vertices[(edgeIndex + 1) % n];
  const Vec2 dirRaw = b - a;
  const float edgeLen = length(dirRaw);
  if (edgeLen <= kGeometryEpsilon) {
    return false; // Degenerate edge: lineSide is meaningless on it.
  }
  const Vec2 dir = dirRaw * (1.0f / edgeLen);
  // The door's span along the edge, in metres from \c a (t is its centre).
  const float spanLo = t * edgeLen - width * 0.5f;
  const float spanHi = t * edgeLen + width * 0.5f;
  for (std::size_t other = 0; other < buffer.roomCount(); ++other) {
    if (other == roomIndex) {
      continue; // A room cannot be its own neighbour.
    }
    // Same reasoning as isEdgeShared: an invalid ring never reaches the
    // rebuilt blueprint, so it can never be the other half of a shared
    // span — accepting here would let addDoor place doors rebuild drops.
    if (!buffer.rooms()[other].valid) {
      continue;
    }
    const std::vector<Vec2> &otherRing = buffer.rooms()[other].vertices;
    for (std::size_t k = 0; k < otherRing.size(); ++k) {
      const Vec2 p = otherRing[k];
      const Vec2 q = otherRing[(k + 1) % otherRing.size()];
      // Collinear with this edge's line (same test as the overlap rules).
      if (std::fabs(lineSide(a, b, p)) > kGeometryEpsilon ||
          std::fabs(lineSide(a, b, q)) > kGeometryEpsilon) {
        continue;
      }
      // The neighbour edge's extent on this edge's axis, metres from \c a.
      const float s0 = dot(p - a, dir);
      const float s1 = dot(q - a, dir);
      const float nbrLo = std::min(s0, s1);
      const float nbrHi = std::max(s0, s1);
      // Shared only when the neighbour covers the door's whole span; an
      // overlap further down the wall leaves part of the span unbacked.
      if (spanLo >= nbrLo - kGeometryEpsilon &&
          spanHi <= nbrHi + kGeometryEpsilon) {
        return true;
      }
    }
  }
  return false;
}

SegmentProjection projectPointOntoSegment(const Vec2 &p, const Vec2 &a,
                                          const Vec2 &b) {
  SegmentProjection out;
  const Vec2 dir = b - a;
  const float lenSq = dot(dir, dir);
  if (lenSq <= kGeometryEpsilon * kGeometryEpsilon) {
    // Degenerate segment: everything collapses to the point.
    out.t = 0.0f;
    out.lineDistance = 0.0f;
    out.distance = length(p - a);
    return out;
  }
  out.t = dot(p - a, dir) / lenSq;
  out.lineDistance = std::fabs(lineSide(a, b, p));
  if (out.t < 0.0f) {
    out.t = 0.0f;
    out.distance = length(p - a);
  } else if (out.t > 1.0f) {
    out.t = 1.0f;
    out.distance = length(p - b);
  } else {
    // Distance to the line when the projection lies within the segment.
    out.distance = out.lineDistance;
  }
  return out;
}

std::vector<SharedEdgeHit>
findSharedEdgesNear(const EditBuffer &buffer, const Vec2 &point,
                    float maxDistance) {
  std::vector<SharedEdgeHit> hits;
  if (maxDistance <= 0.0f) {
    return hits;
  }
  for (std::size_t roomIndex = 0; roomIndex < buffer.roomCount();
       ++roomIndex) {
    const RoomEntry &room = buffer.rooms()[roomIndex];
    const std::size_t n = room.vertices.size();
    for (std::size_t edge = 0; edge < n; ++edge) {
      const Vec2 a = room.vertices[edge];
      const Vec2 b = room.vertices[(edge + 1) % n];
      const SegmentProjection projection = projectPointOntoSegment(point, a, b);
      if (projection.distance > maxDistance) {
        continue;
      }
      // Door placement convention: t is clamped to [0, 1] (projectPoint
      // already clamps), and only shared edges can host a door.
      if (!isEdgeShared(buffer, roomIndex, edge)) {
        continue;
      }
      hits.push_back(SharedEdgeHit{roomIndex, edge, projection.t,
                                   projection.distance});
    }
  }
  std::stable_sort(hits.begin(), hits.end(),
                   [](const SharedEdgeHit &lhs, const SharedEdgeHit &rhs) {
                     return lhs.distance < rhs.distance;
                   });
  return hits;
}

} // namespace editor
} // namespace barricade