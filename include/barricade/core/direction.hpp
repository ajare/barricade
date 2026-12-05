#pragma once

/// \file
/// \brief Facing directions shared by movement, perception and facing logic
/// (SIM-001).
///
/// Eight-way compass directions. Conventions (documented in
/// docs/types/core-types.md): North is +y, East is +x; diagonals are
/// normalised unit vectors at float precision.

#include "barricade/core/vec2.hpp"

#include <cstddef>
#include <cmath>

namespace barricade {

/// \brief Eight-way compass direction.
///
/// Ordered so that turning helpers can operate on the underlying integer:
/// clockwise increments the value (mod 8).
enum class Direction : unsigned char {
  North,     ///< +y
  Northeast, ///< (+x, +y) normalised
  East,      ///< +x
  Southeast, ///< (+x, -y) normalised
  South,     ///< -y
  Southwest, ///< (-x, -y) normalised
  West,      ///< -x
  Northwest, ///< (-x, +y) normalised
};

/// \brief Number of distinct directions.
constexpr std::size_t kDirectionCount = 8;

/// \brief Unit vector for a direction (normalised, including diagonals).
///
/// North is +y, East is +x. Diagonal components are 1/sqrt(2) at float
/// precision.
constexpr Vec2 unitVector(Direction direction) noexcept {
  constexpr float kSqrt2Over2 = 0.70710678f;
  switch (direction) {
  case Direction::North:
    return Vec2(0.0f, 1.0f);
  case Direction::Northeast:
    return Vec2(kSqrt2Over2, kSqrt2Over2);
  case Direction::East:
    return Vec2(1.0f, 0.0f);
  case Direction::Southeast:
    return Vec2(kSqrt2Over2, -kSqrt2Over2);
  case Direction::South:
    return Vec2(0.0f, -1.0f);
  case Direction::Southwest:
    return Vec2(-kSqrt2Over2, -kSqrt2Over2);
  case Direction::West:
    return Vec2(-1.0f, 0.0f);
  case Direction::Northwest:
    return Vec2(-kSqrt2Over2, kSqrt2Over2);
  }
  return Vec2(0.0f, 0.0f); // unreachable for valid enum values
}

/// \brief The direction exactly opposite the given one (180° turn).
constexpr Direction opposite(Direction direction) noexcept {
  return static_cast<Direction>(
      (static_cast<unsigned>(direction) +
       static_cast<unsigned>(kDirectionCount) / 2u) %
      static_cast<unsigned>(kDirectionCount));
}

/// \brief Turn clockwise by 45 degrees.
constexpr Direction turnRight(Direction direction) noexcept {
  return static_cast<Direction>(
      (static_cast<unsigned>(direction) + 1u) %
      static_cast<unsigned>(kDirectionCount));
}

/// \brief Turn counter-clockwise by 45 degrees.
constexpr Direction turnLeft(Direction direction) noexcept {
  return static_cast<Direction>(
      (static_cast<unsigned>(direction) +
       static_cast<unsigned>(kDirectionCount) - 1u) %
      static_cast<unsigned>(kDirectionCount));
}

} // namespace barricade