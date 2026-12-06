#pragma once

/// \file
/// \brief Geometry helpers the editor app needs, kept in editor_lib
/// (proposal §4.1: "All geometry math it needs ... lives in editor_lib,
/// not in the shell").
///
/// Pure functions over \c Vec2 and the \c EditBuffer; no imgui, no GL.
/// \c isEdgeShared mirrors \c Blueprint::addDoor's edge-level sharing
/// (src/world/blueprint.cpp) and feeds the ghost preview's candidate
/// search; \c isDoorSpanShared is the stricter, editor-only placement
/// gate, so a previewed placement is never refused on click.

#include "barricade/core/vec2.hpp"
#include "barricade_editor/editor_buffer.hpp"

#include <cstddef>
#include <vector>

namespace barricade {
namespace editor {

/// \brief True iff segments \c [a0, a1] and \c [b0, b1] are collinear
/// (within \c kGeometryEpsilon) and overlap in more than a point.
///
/// The same rule \c Blueprint::addDoor applies to decide whether an edge
/// is shared; segments that only touch at an endpoint do not overlap.
bool segmentsCollinearOverlap(const Vec2 &a0, const Vec2 &a1, const Vec2 &b0,
                              const Vec2 &b1);

/// \brief True iff room \c roomIndex's edge \c edgeIndex is shared with
/// some other room's ring (any edge, collinear and overlapping).
bool isEdgeShared(const EditBuffer &buffer, std::size_t roomIndex,
                  std::size_t edgeIndex);

/// \brief True iff the exact span a door would occupy is fully shared.
///
/// Stricter than \c isEdgeShared: a door centred at \c t with \c width
/// metres occupies \c [t·L − width/2, t·L + width/2] along the edge
/// (\c L its length), and the span counts as shared only when some other
/// valid room's ring has a **collinear edge covering the whole span**.
/// A neighbour that merely overlaps the wall further down does not make
/// the rest of the edge placeable.
///
/// Editor-only: \c Blueprint::addDoor checks sharing at edge level, so
/// this can reject doors the core would accept but never the reverse.
/// \c EditBuffer::checkDoorPlacement (and thus the ghost preview) gates
/// on it.
bool isDoorSpanShared(const EditBuffer &buffer, std::size_t roomIndex,
                      std::size_t edgeIndex, float t, float width);

/// \brief The projection of a point onto a segment.
struct SegmentProjection {
  /// Parameter along \c [a, b]: 0 at \c a, 1 at \c b; clamped to [0, 1]
  /// for points beyond the segment's ends.
  float t = 0.0f;

  /// Euclidean distance from the point to the segment's infinite line.
  float lineDistance = 0.0f;

  /// Euclidean distance from the point to the nearest point of the segment
  /// (0 when the projection lies within [0, 1]).
  float distance = 0.0f;
};

/// \brief Project \c p onto segment \c [a, b].
///
/// Degenerate segment (\c a ≈ \c b): \c t is 0 and the distances collapse
/// to the distance to the point.
SegmentProjection projectPointOntoSegment(const Vec2 &p, const Vec2 &a,
                                          const Vec2 &b);

/// \brief A candidate door position on a shared edge.
struct SharedEdgeHit {
  std::size_t roomIndex = 0; ///< Buffer index of the room owning the edge.
  std::size_t edgeIndex = 0; ///< Index into that room's vertex ring.
  float t = 0.0f;            ///< Projected position along the edge, clamped
                             ///< to [0, 1] (door-placement convention).

  /// Distance from the query point to the edge, for sorting.
  float distance = 0.0f;
};

/// \brief Find every shared edge near \c point, for the ghost-door preview.
///
/// For each room edge within \c maxDistance of \c point that is shared
/// (see \c isEdgeShared), records the projected, clamped \c t. Results are
/// sorted by distance (nearest first); the caller typically takes the
/// first. A hit is only an **edge-level candidate**: the placement gate
/// (\c EditBuffer::checkDoorPlacement, via \c isDoorSpanShared) still
/// applies the stricter span rule before a door lands.
std::vector<SharedEdgeHit>
findSharedEdgesNear(const EditBuffer &buffer, const Vec2 &point,
                    float maxDistance);

} // namespace editor
} // namespace barricade