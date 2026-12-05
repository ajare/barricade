#pragma once

/// \file
/// \brief Core identifiers for the simulation (SIM-001).
///
/// Strongly typed identifiers prevent accidental mixing of domains: an
/// EntityId cannot be passed where a CharacterId is expected, and no implicit
/// conversion exists between identifier types or to/from the raw value.
///
/// \par Invalid / null semantics
/// A default-constructed Id is **invalid**. The invalid representation is the
/// all-ones bit pattern (\c Id::kInvalidRaw, i.e.
/// \c std::numeric_limits<std::uint64_t>::max()). The entity registry
/// (SIM-002) must never allocate this value, so a valid id never carries the
/// sentinel. Constructing an Id explicitly with \c kInvalidRaw also yields an
/// invalid id.
///
/// \par Domain separation
/// Each identifier domain is a distinct instantiation of \c Id<Tag> with its
/// own tag type. The separation is enforced by the type system: cross-domain
/// construction and assignment do not compile.
///
/// \par Allocation
/// This header defines identity only. Allocation, generation and lifecycle
/// (monotonic vs generational handles) are the responsibility of the entity
/// registry (SIM-002). The 64-bit raw space accommodates either scheme.

#include <cstdint>
#include <functional>
#include <limits>

namespace barricade {

/// \brief Strongly typed identifier parameterised by a domain tag.
///
/// \tparam Tag Empty tag struct identifying the domain (e.g. EntityTag).
///
/// Default-constructed ids are invalid. All conversions to and from the raw
/// representation are explicit; use valid() / operator bool to test, and
/// raw() as a deliberate escape hatch (e.g. for serialisation or registry
/// lookups).
template <typename Tag>
class Id {
public:
  /// Tag type identifying the domain of this identifier.
  using TagType = Tag;

  /// \brief Raw value reserved for invalid identifiers.
  ///
  /// The all-ones bit pattern. Never handed out by the entity registry, so
  /// any id coming from the registry is valid.
  static constexpr std::uint64_t kInvalidRaw =
      std::numeric_limits<std::uint64_t>::max();

  /// \brief Default constructor: produces an invalid identifier.
  constexpr Id() noexcept = default;

  /// \brief Explicit construction from a raw value.
  ///
  /// Passing kInvalidRaw yields an invalid identifier.
  explicit constexpr Id(std::uint64_t raw) noexcept : value_(raw) {}

  /// \brief True unless this id carries the invalid sentinel.
  constexpr bool valid() const noexcept { return value_ != kInvalidRaw; }

  /// \brief Shorthand for valid(); explicit to avoid accidental numeric use.
  explicit constexpr operator bool() const noexcept { return valid(); }

  /// \brief The raw underlying value.
  ///
  /// For an invalid id this is kInvalidRaw. Explicit by design: leaking raw
  /// values across module boundaries silently is exactly what typed ids
  /// exist to prevent.
  constexpr std::uint64_t raw() const noexcept { return value_; }

  /// \brief Equality. Invalid ids are equal to other invalid ids of the
  /// same domain.
  friend constexpr bool operator==(Id, Id) = default;

  /// \brief Inequality.
  friend constexpr bool operator!=(Id, Id) = default;

  /// \brief Total ordering over raw values.
  ///
  /// Gives a deterministic iteration order for ordered containers and a
  /// stable total order for diagnostics. The invalid sentinel orders as the
  /// maximum value.
  friend constexpr bool operator<(Id lhs, Id rhs) noexcept {
    return std::uint64_t(lhs.value_) < std::uint64_t(rhs.value_);
  }

private:
  std::uint64_t value_ = kInvalidRaw;
};

// ---------------------------------------------------------------------------
// Domain tags. Each identifier domain gets its own tag so ids from different
// domains are distinct, non-interchangeable types. Adding a new domain is a
// new tag struct plus a using-alias (see docs/types/core-types.md).
// ---------------------------------------------------------------------------

/// \brief Tag for the EntityId domain (runtime entities).
struct EntityTag {};
/// \brief Tag for the CharacterId domain (player-controlled/ally characters).
struct CharacterTag {};
/// \brief Tag for the ThreatId domain (antagonist agents).
struct ThreatTag {};
/// \brief Tag for the RoomId domain (world rooms/areas).
struct RoomTag {};
/// \brief Tag for the ObjectiveId domain (objectives, M2).
struct ObjectiveTag {};
/// \brief Tag for the ActionId domain (actions, M2).
struct ActionTag {};

/// \brief Identifier for a runtime entity in the simulation.
using EntityId = Id<EntityTag>;
/// \brief Identifier for a character.
using CharacterId = Id<CharacterTag>;
/// \brief Identifier for a threat.
using ThreatId = Id<ThreatTag>;
/// \brief Identifier for a room.
using RoomId = Id<RoomTag>;
/// \brief Identifier for an objective.
using ObjectiveId = Id<ObjectiveTag>;
/// \brief Identifier for an action.
using ActionId = Id<ActionTag>;

/// \brief Factory for an invalid identifier of the given id type.
///
/// Equivalent to default construction, e.g. invalidId<CharacterId>().
/// Parameterised by the id type (not the tag) so the spelling matches the
/// type names used everywhere else.
template <typename IdType>
constexpr IdType invalidId() noexcept {
  return IdType();
}

} // namespace barricade

namespace std {

/// \brief Hash support so ids can key unordered containers.
template <typename Tag>
struct hash<::barricade::Id<Tag>> {
  std::size_t operator()(const ::barricade::Id<Tag> &id) const noexcept {
    return std::hash<std::uint64_t>{}(id.raw());
  }
};

} // namespace std