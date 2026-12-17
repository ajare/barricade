#pragma once

/// \file
/// \brief Door types: status, definition (edit form) and runtime form
/// (SIM-009).
///
/// A door is an opening through a wall that connects two rooms and carries a
/// state governing whether the connection may be traversed (CONTEXT.md,
/// *Door*). Doors are **not entities** (SIM-002 scope rule) and have **no id
/// domain**: a door is addressed by its authoring coordinates — the room it
/// was authored against, the edge index of that room's vertex ring, and the
/// position along that edge (\c DoorRef names that address, SIM-024).
///
/// \par Edit / runtime split
/// - \c DoorDefinition is the **edit form**: authored once via
///   \c Blueprint::addDoor, never mutated afterwards.
/// - \c DoorRuntime is the **runtime form**: rebuilt from scratch by
///   \c Environment::compile on every compile. It carries the authoring
///   coordinates (so doors stay addressable across recompiles), the resolved
///   wall placement, and the one mutable fact a door has: its \c DoorStatus.
///
/// Note that compiling **resets every door status to \c DoorStatus::kClosed**:
/// runtime state is derived, not persisted across recompiles. See
/// docs/systems/blueprint-compilation.md.

#include "barricade/core/ids.hpp"

#include <cstddef>

namespace barricade {

/// \brief The condition of a door.
///
/// Passability is derived from the status via \c statusAllowsPassage — there
/// is no separate passability flag, so queries can never disagree with the
/// door's state.
enum class DoorStatus {
  kOpen,      ///< Traversable.
  kClosed,    ///< Blocks traversal.
  kLocked,    ///< Blocks traversal. Lock mechanics arrive with a later
              ///< ticket; the state exists so they need no migration.
  kBroken,    ///< Traversable (a broken door no longer seals the opening).
  kDestroyed, ///< Traversable (the doorway is gone).
};

/// \brief True iff the status allows traversal.
///
/// The single source of passability truth: \c kOpen, \c kBroken and
/// \c kDestroyed pass; \c kClosed and \c kLocked block. Unknown-to-be
/// statuses block (fail-safe).
inline bool statusAllowsPassage(DoorStatus status) noexcept {
  return status == DoorStatus::kOpen || status == DoorStatus::kBroken ||
         status == DoorStatus::kDestroyed;
}

/// \brief The door's authoring-coordinate address (SIM-024).
///
/// The named form of the file-level declaration above: a door has no id
/// domain (SIM-009) — it is addressed by its authoring coordinates, which
/// are stable across recompiles. \c DoorRef gives that address a name so
/// consumers outside the environment (the action predicate payloads, the
/// SIM-025 planner, the SIM-027 executor) can carry "which door" as a
/// value type.
///
/// Not an identity: no registry issues, stores or validates it, and it is
/// not embedded in \c DoorDefinition or \c DoorRuntime (those carry the
/// same three fields plus their own content — the duplication keeps the
/// shipped forms untouched). \c Environment::findDoor resolves a ref
/// against the compiled environment.
struct DoorRef {
  RoomId room;           ///< The room the door was authored against.
  std::size_t edgeIndex; ///< Edge index in that room's vertex ring.
  float t;               ///< Position along that edge, in [0, 1].
};

/// \brief Immutable definition of a door: where it is authored, how wide.
///
/// Edit form (see file comment). Created only by \c Blueprint::addDoor,
/// which validates every field; a definition that exists is a valid author
/// input. Identity is the authoring coordinate triple
/// (\c room, \c edgeIndex, \c t) — no id is issued.
struct DoorDefinition {
  RoomId room;         ///< The room the door was authored against.
  std::size_t edgeIndex; ///< Index into that room's vertex ring: the edge
                         ///< runs from \c vertices[i] to
                         ///< \c vertices[(i + 1) % n].
  float t;             ///< Position along that edge, in [0, 1].
  float width;         ///< Door width in metres, > 0.
};

/// \brief Runtime form of a door: resolved placement plus live status.
///
/// Built by \c Environment::compile from a \c DoorDefinition. The authoring
/// coordinates are copied verbatim so the door stays addressable across
/// recompiles; the placement fields are the compile output. \c status is the
/// only mutable field — everything else is fixed until the next compile.
struct DoorRuntime {
  // --- Authoring coordinates (copied from the definition; stable identity) ---
  RoomId room;           ///< The room the door was authored against.
  std::size_t edgeIndex; ///< Edge index in that room's ring.
  float t;               ///< Position along that edge, in [0, 1].
  float width;           ///< Door width in metres.

  // --- Compile output ---
  std::size_t wallIndex; ///< Index into \c Environment's ordered wall list:
                         ///< the atomic wall the door sits on.
  float wallT;           ///< Position along that wall, in [0, 1].
  DoorStatus status;     ///< Live condition; reset to \c kClosed on compile.
};

} // namespace barricade