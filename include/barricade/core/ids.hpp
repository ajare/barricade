#pragma once

/// \file
/// \brief Core identifiers for the simulation (SIM-001).
///
/// Strongly typed identifiers prevent accidental mixing of domains: an
/// EntityId cannot be passed where a CharacterId is expected, and no implicit
/// conversion exists between unrelated identifier types or to/from the raw
/// value.
///
/// \par Subtype relationships
/// Some domains are subtypes of others: a CharacterId *is* an AgentId, a
/// ThreatId *is* an AgentId, and an AgentId *is* an EntityId. These
/// relationships are expressed as implicit conversions (static
/// polymorphism): CharacterId → AgentId compiles, but AgentId →
/// CharacterId does not. The underlying raw values are identical — the
/// conversion is zero-cost type reinterpretation with no registry
/// involvement. See IdUpcastTraits below. (C++ user-defined conversions do
/// not chain, so the direct CharacterId → EntityId and ThreatId →
/// EntityId upcasts stay declared alongside the Agent layer.)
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
/// own tag type. Separation between *unrelated* domains is enforced by the
/// type system: cross-domain construction and assignment do not compile.
/// Subtype domains (Character→Entity, Threat→Entity) are the explicit
/// exception, governed by IdUpcastTraits.
///
/// \par Allocation
/// This header defines identity only. Allocation, generation and lifecycle
/// (monotonic vs generational handles) are the responsibility of the entity
/// registry (SIM-002). The 64-bit raw space accommodates either scheme.

#include <cstdint>
#include <functional>
#include <limits>
#include <type_traits>

namespace barricade {

// Forward declaration: IdUpcastTraits is specialised after domain tags are
// defined, but must be visible here for the conversion operator in Id<Tag>.
template <typename FromTag, typename ToTag>
struct IdUpcastTraits;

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

  // -----------------------------------------------------------------------
  // Implicit upcast to supertype domains (static polymorphism).
  //
  // Enabled only when IdUpcastTraits<Tag, OtherTag>::kUpcasts is true.
  // Zero-cost: reinterprets the same raw bits under a different type tag.
  // No registry involvement; the caller is responsible for ensuring the
  // token actually belongs to the target domain (e.g. a CharacterId was
  // minted by the registry as an entity).
  // -----------------------------------------------------------------------

  /// \brief Implicit conversion to a supertype identifier domain.
  ///
  /// Only participates in overload resolution when this domain declares an
  /// upcast to \c OtherTag via IdUpcastTraits.
  template <typename OtherTag = Tag,
            typename = std::enable_if_t<IdUpcastTraits<Tag, OtherTag>::kUpcasts>>
  constexpr operator Id<OtherTag>() const noexcept {
    return Id<OtherTag>(value_);
  }

private:
  std::uint64_t value_ = kInvalidRaw;
};

// ---------------------------------------------------------------------------
// Upcast traits: declare that one Id domain implicitly converts to another.
//
// Specialise this for subtype relationships (e.g. CharacterId → EntityId).
// The primary template declares "no upcast"; specialisations enable it.
// When a trait is specialised, Id<Tag> gains an implicit converting
// constructor from its own raw value to the target Id type.
// ---------------------------------------------------------------------------

/// \brief Trait declaring whether Id<FromTag> implicitly converts to Id<ToTag>.
///
/// Primary template: no upcast (the default for all domains).
/// Specialise to inherit-style subtyping.
template <typename FromTag, typename ToTag>
struct IdUpcastTraits {
  static constexpr bool kUpcasts = false;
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
/// \brief Tag for the AgentId domain (the supertype of every agent kind:
/// characters and threats — SIM-042). Agents act in the built environment
/// (CONTEXT.md's Agent term); the domain exists so agent-level surfaces —
/// objective ownership among them — can be typed once across kinds
/// instead of per kind.
struct AgentTag {};
/// \brief Tag for the RoomId domain (world rooms/areas).
struct RoomTag {};
/// \brief Tag for the AgentDefinitionId domain (authored agent definitions:
/// characters now, threats from SIM-039). Definitions are authored data,
/// never entities (SIM-002 scope rule), so this domain deliberately has no
/// upcast trait to EntityTag.
struct AgentDefinitionTag {};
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
/// \brief Identifier for an agent — the supertype of characters and
/// threats (SIM-042). An objective's owner is an AgentId: whichever agent
/// kind holds it.
using AgentId = Id<AgentTag>;
/// \brief Identifier for a room.
using RoomId = Id<RoomTag>;
/// \brief Identifier for an authored agent definition (SIM-010).
using AgentDefinitionId = Id<AgentDefinitionTag>;
/// \brief Identifier for an objective.
using ObjectiveId = Id<ObjectiveTag>;
/// \brief Identifier for an action.
using ActionId = Id<ActionTag>;

// ---------------------------------------------------------------------------
// Subtype relationships (static polymorphism).
//
// Characters and threats ARE entities, and both ARE agents. These
// specialisations enable implicit upcast from subtype domains to their
// supertypes. The raw values are identical — a CharacterId(5), an
// AgentId(5) and an EntityId(5) refer to the same underlying token.
//
// Direction matters: CharacterId → AgentId compiles; AgentId →
// CharacterId does not (not every agent is a character). The Agent layer
// sits between the kind domains and EntityId: CharacterId → AgentId →
// EntityId. User-defined conversions do not chain, so the direct
// CharacterId → EntityId and ThreatId → EntityId upcasts are declared
// alongside — every pair in the lattice has its own specialisation.
// ---------------------------------------------------------------------------

template <>
struct IdUpcastTraits<CharacterTag, EntityTag> {
  static constexpr bool kUpcasts = true;
};

template <>
struct IdUpcastTraits<ThreatTag, EntityTag> {
  static constexpr bool kUpcasts = true;
};

template <>
struct IdUpcastTraits<CharacterTag, AgentTag> {
  static constexpr bool kUpcasts = true;
};

template <>
struct IdUpcastTraits<ThreatTag, AgentTag> {
  static constexpr bool kUpcasts = true;
};

template <>
struct IdUpcastTraits<AgentTag, EntityTag> {
  static constexpr bool kUpcasts = true;
};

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