#pragma once

/// \file
/// \brief WallRuntime: the atomic built boundary segment (SIM-009).
///
/// A wall is pure runtime geometry: a straight segment cut from the room
/// definitions during compilation, containing no interior vertex positions.
/// Walls have **no id domain** — a wall is identified by its position in
/// \c Environment's ordered wall list, and rooms reference walls by index.
///
/// \par Relationship to the definitions
/// The \c Blueprint holds the authored vertex rings (edit forms). Walls are
/// derived from them by \c Environment::compile: every room edge is cut at
/// every vertex position lying on it, and cut segments that coincide across
/// rooms (shared boundaries) are merged into a single wall. See
/// docs/systems/blueprint-compilation.md for the full pipeline.
///
/// \par Domain term
/// The domain glossary (CONTEXT.md) calls this a **Wall**; the \c Runtime
/// suffix marks the derived/runtime side of the edit/runtime split, matching
/// \c RoomRuntime and \c DoorRuntime.

#include "barricade/core/vec2.hpp"

namespace barricade {

/// \brief An atomic straight segment of the built boundary.
///
/// Value type: two endpoints, no identity, no behaviour. Endpoints are
/// vertex positions (or projections of vertex positions onto an edge line);
/// the segment contains no other vertex positions in its interior.
struct WallRuntime {
  Vec2 start; ///< One endpoint of the segment.
  Vec2 end;   ///< The other endpoint.

  // Walls are cheap immutable values between compiles; the defaults are
  // deliberate (aggregate-style initialisation: WallRuntime{a, b}).
};

} // namespace barricade