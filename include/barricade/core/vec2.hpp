#pragma once

/// \file
/// \brief Basic 2D geometry for the simulation core (SIM-001).
///
/// Positions are continuous world-space coordinates in metres, stored at
/// **float precision** (explicit review decision; sufficient for room-scale
/// worlds). Comparison is exact by default; use approxEqual for
/// tolerance-based geometric checks.
///
/// Deliberately absent: grid/snapping/collision logic. Those belong to the
/// movement and navigation milestones (M1), and the M0 milestone forbids
/// premature gameplay commitments.

#include <cmath>

namespace barricade {

/// \brief 2D vector / world position at float precision.
struct Vec2 {
  float x = 0.0f; ///< East-west component (+x = east).
  float y = 0.0f; ///< North-south component (+y = north).

  constexpr Vec2() = default;
  constexpr Vec2(float x_, float y_) : x(x_), y(y_) {}

  /// \brief Component-wise addition in place.
  constexpr Vec2 &operator+=(const Vec2 &rhs) noexcept {
    x += rhs.x;
    y += rhs.y;
    return *this;
  }

  /// \brief Component-wise subtraction in place.
  constexpr Vec2 &operator-=(const Vec2 &rhs) noexcept {
    x -= rhs.x;
    y -= rhs.y;
    return *this;
  }

  /// \brief Uniform scaling in place.
  constexpr Vec2 &operator*=(float scalar) noexcept {
    x *= scalar;
    y *= scalar;
    return *this;
  }
};

/// \brief Vector addition.
constexpr Vec2 operator+(Vec2 lhs, const Vec2 &rhs) noexcept {
  lhs += rhs;
  return lhs;
}

/// \brief Vector subtraction (lhs - rhs).
constexpr Vec2 operator-(Vec2 lhs, const Vec2 &rhs) noexcept {
  lhs -= rhs;
  return lhs;
}

/// \brief Vector negation.
constexpr Vec2 operator-(const Vec2 &v) noexcept { return Vec2(-v.x, -v.y); }

/// \brief Uniform scaling.
constexpr Vec2 operator*(Vec2 v, float scalar) noexcept {
  v *= scalar;
  return v;
}

/// \brief Uniform scaling (commutative form).
constexpr Vec2 operator*(float scalar, Vec2 v) noexcept { return v * scalar; }

/// \brief Exact equality. Use approxEqual for tolerance-based checks.
constexpr bool operator==(const Vec2 &lhs, const Vec2 &rhs) noexcept {
  return lhs.x == rhs.x && lhs.y == rhs.y;
}

/// \brief Exact inequality.
constexpr bool operator!=(const Vec2 &lhs, const Vec2 &rhs) noexcept {
  return !(lhs == rhs);
}

/// \brief Dot product.
inline float dot(const Vec2 &lhs, const Vec2 &rhs) noexcept {
  return lhs.x * rhs.x + lhs.y * rhs.y;
}

/// \brief Euclidean length.
inline float length(const Vec2 &v) noexcept { return std::sqrt(dot(v, v)); }

/// \brief Euclidean distance between two points.
inline float distance(const Vec2 &lhs, const Vec2 &rhs) noexcept {
  return length(lhs - rhs);
}

/// \brief Tolerance-based equality for geometric comparisons.
///
/// Default epsilon (1e-6f) suits metre-scale coordinates at float precision.
inline bool approxEqual(const Vec2 &lhs, const Vec2 &rhs,
                        float epsilon = 1e-6f) noexcept {
  return std::fabs(lhs.x - rhs.x) <= epsilon &&
         std::fabs(lhs.y - rhs.y) <= epsilon;
}

/// \brief World position alias.
using Position = Vec2;

} // namespace barricade