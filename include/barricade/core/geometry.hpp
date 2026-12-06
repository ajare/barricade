#pragma once

/// \file
/// \brief 2D geometry helpers for the simulation core (SIM-008).
///
/// Pure, stateless functions over \c Vec2 rings and segments. The primary
/// consumer is \c RoomDefinition validation (\c world/room.hpp), but the
/// helpers are general core geometry: SIM-010 (spawn validity), SIM-013
/// (perception) and SIM-011 (navigation) build on the same primitives.
///
/// \par Tolerances
/// All tolerance-based checks use \c kGeometryEpsilon (1e-6f) as a
/// **perpendicular (Euclidean) distance** — "on a wall" and "collinear"
/// mean "within that distance", never exact float equality. Note that this
/// coincides numerically with \c approxEqual's default (\c vec2.hpp) but
/// not definitionally: \c approxEqual compares components individually
/// (Chebyshev metric), so two points 1e-6 apart on both axes are
/// \c approxEqual while being 1.4e-6 apart in Euclidean distance. The
/// numeric match is a convention, not a definition — changing one does not
/// imply changing the other.
///
/// \par Complexity
/// Ring-level checks (\c isSimplePolygon) are O(n²) in vertex count. Room
/// rings have tens of vertices at most, so this is deliberate: correctness
/// over cleverness, and the same routines must stay easy to test and
/// deterministic.

#include "barricade/core/vec2.hpp"

#include <cmath>
#include <cstddef>
#include <vector>

namespace barricade {

/// \brief Geometric tolerance for collinearity / on-segment checks.
///
/// Interpreted as a perpendicular distance in metres; numerically equal to
/// the default epsilon of \c approxEqual (\c vec2.hpp) but not the same
/// metric — see the file-level tolerance notes.
inline constexpr float kGeometryEpsilon = 1e-6f;

/// \brief Scalar z-component of the 2D cross product \c a × \c b.
///
/// Geometrically, the signed area of the parallelogram spanned by the two
/// vectors; positive when \c b is counter-clockwise from \c a. Used as the
/// building block for orientation and collinearity tests.
constexpr float cross(const Vec2 &a, const Vec2 &b) noexcept {
  return a.x * b.y - a.y * b.x;
}

/// \brief Signed area of a polygon ring (shoelace formula).
///
/// Positive for counter-clockwise rings, negative for clockwise ones. The
/// sign therefore encodes winding order; the magnitude is the enclosed area.
/// Winding is never normalised or enforced — see the SIM-008 proposal §9:
/// rings are accepted as authored.
///
/// The ring is translated by its first vertex before summing. Shoelace
/// terms over **absolute** coordinates are O(|P|²) and must cancel down to
/// O(area); at float precision that cancellation loses the sign and
/// magnitude for rings far from the origin (a 10×10 room at offset 1e5
/// misreports). Translation is area-preserving, so the result is unchanged.
///
/// \param ring the vertex ring; the closing edge (last → first) is implicit.
/// \return 0 for an empty ring; otherwise the signed area. A well-formed
/// ring has at least 3 vertices (\c isSimplePolygon enforces this).
inline float signedArea(const std::vector<Vec2> &ring) noexcept {
  if (ring.empty()) {
    return 0.0f;
  }
  const Vec2 origin = ring.front();
  float sum = 0.0f;
  for (std::size_t i = 0; i < ring.size(); ++i) {
    const Vec2 a = ring[i] - origin;
    const Vec2 b = ring[(i + 1) % ring.size()] - origin;
    // Shoelace term relative to the translated origin.
    sum += cross(a, b);
  }
  return 0.5f * sum;
}

/// \brief Signed perpendicular distance from point \c c to the infinite line
/// through \c a and \c b.
///
/// Positive when \c c lies to the left of the directed line a→b, negative to
/// the right, zero when collinear (within \c kGeometryEpsilon). A degenerate
/// line (\c a ≈ \c b) reports 0: callers that must distinguish degenerate
/// input check vertex equality first (e.g. R2 in \c isSimplePolygon).
inline float lineSide(const Vec2 &a, const Vec2 &b, const Vec2 &c) noexcept {
  const Vec2 direction = b - a;
  const float lineLength = length(direction);
  if (lineLength <= kGeometryEpsilon) {
    return 0.0f;
  }
  return cross(direction, c - a) / lineLength;
}

/// \brief True iff point \c p lies on segment \c [a, b] (endpoints included).
///
/// Within \c kGeometryEpsilon perpendicular distance of the segment and
/// within its span. Used for wall-touch tests: a point on a wall is *not*
/// considered inside a room (strict-interior semantics, see
/// \c pointInPolygon).
///
/// Note the three closeness notions below are deliberately different: a
/// perpendicular tolerance for the off-line test, an exact span test (a
/// projection parameter outside [0, 1] is off the segment regardless of
/// epsilon), and \c approxEqual for the degenerate zero-length case. The
/// mix is harmless at these scales; do not "unify" it without re-checking
/// the validation rules.
inline bool pointOnSegment(const Vec2 &p, const Vec2 &a,
                           const Vec2 &b) noexcept {
  if (std::fabs(lineSide(a, b, p)) > kGeometryEpsilon) {
    return false;
  }
  const Vec2 direction = b - a;
  const float lengthSquared = dot(direction, direction);
  if (lengthSquared <= kGeometryEpsilon * kGeometryEpsilon) {
    // Degenerate segment: "on segment" collapses to "at the point".
    return approxEqual(p, a);
  }
  const float t = dot(p - a, direction) / lengthSquared;
  return t >= 0.0f && t <= 1.0f;
}

/// \brief True iff segment \c [a0, a1] intersects segment \c [b0, b1].
///
/// "Intersects" includes touching: shared endpoints, T-junctions and
/// collinear overlaps all report true. Proper crossings are detected by
/// opposite side tests; touching cases by on-segment tests, all within
/// \c kGeometryEpsilon.
///
/// Degenerate inputs (zero-length segments) are handled: they intersect
/// another segment iff their point lies on it.
inline bool segmentsIntersect(const Vec2 &a0, const Vec2 &a1, const Vec2 &b0,
                              const Vec2 &b1) noexcept {
  // Proper crossing: each segment's endpoints strictly on opposite sides of
  // the other's line.
  const float d1 = lineSide(a0, a1, b0);
  const float d2 = lineSide(a0, a1, b1);
  const float d3 = lineSide(b0, b1, a0);
  const float d4 = lineSide(b0, b1, a1);
  const bool proper =
      ((d1 > kGeometryEpsilon && d2 < -kGeometryEpsilon) ||
       (d1 < -kGeometryEpsilon && d2 > kGeometryEpsilon)) &&
      ((d3 > kGeometryEpsilon && d4 < -kGeometryEpsilon) ||
       (d3 < -kGeometryEpsilon && d4 > kGeometryEpsilon));
  if (proper) {
    return true;
  }
  // Touching or collinear overlap: any endpoint of one segment lying on the
  // other (this also covers shared endpoints of adjacent walls).
  return pointOnSegment(b0, a0, a1) || pointOnSegment(b1, a0, a1) ||
         pointOnSegment(a0, b0, b1) || pointOnSegment(a1, b0, b1);
}

/// \brief True iff point \c p lies strictly inside the polygon ring.
///
/// **Strict-interior semantics:** a point on a wall (within
/// \c kGeometryEpsilon) or on a vertex is *not* inside — walls belong to the
/// room's boundary, which is what lets SIM-010 reject spawning on one.
///
/// Implementation: ray cast in the +x direction with the standard half-open
/// vertex rule; boundary points are rejected first, so the ray cast never
/// has to disambiguate an on-boundary point.
///
/// \param ring the vertex ring (closing edge implicit); rings with fewer
/// than 3 vertices contain no interior and report false.
inline bool pointInPolygon(const Vec2 &p,
                           const std::vector<Vec2> &ring) noexcept {
  if (ring.size() < 3) {
    return false;
  }
  for (std::size_t i = 0; i < ring.size(); ++i) {
    if (pointOnSegment(p, ring[i], ring[(i + 1) % ring.size()])) {
      return false;
    }
  }
  bool inside = false;
  for (std::size_t i = 0; i < ring.size(); ++i) {
    const Vec2 &a = ring[i];
    const Vec2 &b = ring[(i + 1) % ring.size()];
    // Half-open rule: count the edge iff exactly one endpoint is above p.y.
    // This guarantees b.y != a.y, so the division below is safe.
    if ((a.y > p.y) != (b.y > p.y)) {
      const float xIntersect =
          a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
      if (p.x < xIntersect) {
        inside = !inside;
      }
    }
  }
  return inside;
}

/// \brief True iff the ring is a valid simple polygon (the "manifold" shape
/// contract of \c RoomDefinition).
///
/// A simple polygon is closed, non-self-intersecting, and free of
/// degenerate walls. Checked here (mirroring the SIM-008 validation rules):
///
/// - at least 3 vertices;
/// - every vertex coordinate finite (no NaN/inf) — SIM-009 hardening:
///   non-finite coordinates make every tolerance comparison downstream
///   (approxEqual, lineSide, pointOnSegment) silently unreliable, so such
///   rings are rejected at the gate;
/// - no two cospatial vertices (any pair, within \c approxEqual tolerance) —
///   this also rejects a ring that repeats its first vertex at the end;
/// - no three consecutive vertices collinear, **including the wraparound
///   triple** (last, first, second): the implicit closing wall makes that
///   corner a real wall corner;
/// - no two non-adjacent wall segments intersect, touching included.
///   Adjacent walls share exactly one vertex and, given the rules above,
///   cannot meet anywhere else.
///
/// Winding order is not checked: CW and CCW rings are both valid.
///
/// \param ring the vertex ring (closing edge implicit; do not repeat the
/// first vertex).
inline bool isSimplePolygon(const std::vector<Vec2> &ring) noexcept {
  const std::size_t n = ring.size();
  if (n < 3) {
    return false;
  }

  // Rule R0 (SIM-009 hardening): finite vertices only. Every later rule
  // and every consumer relies on float comparisons that NaN silently
  // defeats (NaN fails all of <, >, == except !=), so a ring with a
  // non-finite coordinate is rejected before it can poison anything.
  for (const Vec2 &v : ring) {
    if (!std::isfinite(v.x) || !std::isfinite(v.y)) {
      return false;
    }
  }

  // Rule R2: no cospatial vertices (checked before R3 so lineSide never
  // sees a degenerate wall).
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = i + 1; j < n; ++j) {
      if (approxEqual(ring[i], ring[j])) {
        return false;
      }
    }
  }

  // Rule R3: no collinear consecutive walls, with wraparound. The measure
  // is the perpendicular distance of `next` from the line through
  // `previous, current`, normalised by the incoming wall length —
  // equivalently |next − current|·sin(turn angle at `current`), so a
  // shallow turn on a short outgoing wall also counts as collinear. That
  // is intended: such a vertex is redundant (the corner it "creates" is
  // visually and topologically flat at room scale).
  for (std::size_t i = 0; i < n; ++i) {
    const Vec2 &previous = ring[(i + n - 1) % n];
    const Vec2 &current = ring[i];
    const Vec2 &next = ring[(i + 1) % n];
    if (std::fabs(lineSide(previous, current, next)) <= kGeometryEpsilon) {
      return false;
    }
  }

  // Rule R4: no intersections between non-adjacent walls.
  for (std::size_t i = 0; i < n; ++i) {
    const std::size_t iNext = (i + 1) % n;
    for (std::size_t j = i + 1; j < n; ++j) {
      // Skip edges that share a vertex: consecutive ones, plus the wrap
      // pair (first, last).
      const bool adjacent = (j == i + 1) || (i == 0 && j == n - 1);
      if (adjacent) {
        continue;
      }
      const std::size_t jNext = (j + 1) % n;
      if (segmentsIntersect(ring[i], ring[iNext], ring[j], ring[jNext])) {
        return false;
      }
    }
  }

  return true;
}

} // namespace barricade