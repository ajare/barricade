#pragma once

/// \file
/// \brief Room types: RoomDefinition (edit form, SIM-008) and RoomRuntime
/// (runtime form, SIM-009).
///
/// A room is a contiguous interior space enclosed by a closed,
/// non-self-intersecting boundary — an ordered ring of \c Vec2 vertices,
/// concave permitted, where the wall segment from the last vertex back to
/// the first is **implicit** (never repeat the first vertex at the end).
/// See CONTEXT.md for the domain terms Room and Wall.
///
/// \par Validate-once invariant
/// The only way to obtain a \c RoomDefinition is \c tryCreate, which
/// validates the ring with \c isSimplePolygon (core/geometry.hpp). Once a
/// definition exists, its shape is guaranteed to be a valid simple polygon:
/// downstream consumers — SIM-010 spawn checks, SIM-013 perception, SIM-011
/// navigation — may trust the invariant without re-validating. Invalid
/// rooms are unconstructable, not merely discouraged.
///
/// \par Identity
/// A definition carries **no id**. Identity (\c RoomId) is issued by
/// \c Blueprint at registration time (SIM-009 moved the room store and id
/// issuance out of \c Environment): the definition is a pure value that
/// can be built and validated in isolation (tests construct room data
/// without a world), and connectivity references ids that only exist after
/// registration.

#include "barricade/core/vec2.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace barricade {

/// \brief Room properties — deliberately empty placeholder (SIM-008).
///
/// Exists so later milestones have a named, typed home for room flags
/// (M3/M5: lighting, interior/exterior, …) without changing the definition's
/// shape. No content is defined here: nothing consumes room properties yet.
struct RoomProperties {};

/// \brief Immutable definition of a room: name, shape, properties.
///
/// Value type: copyable, no identity, no behaviour. Constructed only via
/// \c tryCreate (the default constructor is private precisely so that no
/// unvalidated definition can exist).
class RoomDefinition {
public:
  /// \brief Validate a ring and construct a definition.
  ///
  /// \param name diagnostic label; not an identity, duplicates allowed.
  ///   Moved into the definition.
  /// \param vertices the ordered vertex ring; the closing wall (last → first)
  ///   is implicit, so the first vertex must not be repeated at the end.
  ///   Moved into the definition on success.
  /// \return the validated definition, or \c std::nullopt when the ring is
  ///   not a valid simple polygon (see \c isSimplePolygon for the rules).
  ///   There is no failure state in between: either the ring is valid and
  ///   the definition exists, or it does not.
  static std::optional<RoomDefinition> tryCreate(std::string name,
                                                 std::vector<Vec2> vertices);

  // Value semantics: definitions are cheap immutable values. Move
  // operations are explicitly defaulted — declaring the copy operations
  // suppresses the implicit moves, and without these every hand-off
  // (including tryCreate's return) deep-copies the ring.
  RoomDefinition(const RoomDefinition &) = default;
  RoomDefinition &operator=(const RoomDefinition &) = default;
  RoomDefinition(RoomDefinition &&) = default;
  RoomDefinition &operator=(RoomDefinition &&) = default;

  /// \brief The diagnostic label. Never used for identity or lookup.
  const std::string &name() const noexcept { return name_; }

  /// \brief The validated vertex ring (closing edge implicit).
  const std::vector<Vec2> &vertices() const noexcept { return vertices_; }

  /// \brief The (currently empty) properties.
  const RoomProperties &properties() const noexcept { return properties_; }

private:
  /// Private: only \c tryCreate constructs definitions, so every instance
  /// satisfies the simple-polygon invariant.
  RoomDefinition() = default;

  std::string name_;
  std::vector<Vec2> vertices_;
  RoomProperties properties_;
};

/// \brief Runtime form of a room: its boundary as wall references (SIM-009).
///
/// Built by \c Environment::compile from the corresponding \c
/// RoomDefinition. Where the definition stores the authored vertex ring,
/// the runtime form stores the **atomic walls** that ring was cut into —
/// references (indices) into \c Environment's ordered wall list, in ring
/// order. Edges that run through other rooms' vertices appear as several
/// consecutive walls; a boundary shared with another room references the
/// same walls as that room.
///
/// The runtime form carries no room id: it is held by the \c Environment
/// keyed by \c RoomId, and references walls by index. See
/// docs/systems/blueprint-compilation.md for the edit/runtime split.
struct RoomRuntime {
  /// \brief Wall indices in ring order: one entry per atomic wall the room's
  /// boundary is cut into. Edges of the ring appear as consecutive entries,
  /// in the order the ring visits them (the closing edge last).
  std::vector<std::size_t> wallIndices;
};

} // namespace barricade