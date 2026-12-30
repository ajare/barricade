#pragma once

/// \file
/// \brief Objective definitions: the vocabulary of reusable goal types
/// (SIM-017).
///
/// \par What this is
/// The objective layer's type vocabulary: the \c ObjectiveType enum (the
/// five goal kinds the plan lists), the target-requirement machinery (the
/// \c ObjectiveTargetKind enum, the \c kObjectiveTargetKinds table indexed
/// by type, and the \c ObjectiveTarget payload variant), the origin
/// vocabulary (\c ObjectiveSource), the persistence policy (\c
/// ObjectivePersistence) and the immutable, data-driven \c
/// ObjectiveDefinition that carries them. This is the first M2 ticket: the
/// durable thing an order or a self-generated impulse mints, and the
/// foundation every M2 consumer (instances, the manager, generation,
/// scoring, planning) builds on. See
/// docs/proposals/sim-017-objective-definitions.md.
///
/// \par Definitions, not instances
/// An \c ObjectiveDefinition is the reusable **type** of an objective —
/// which kind of goal it is, what target that kind requires, and what
/// priority/urgency defaults and persistence policy attach to it. The
/// concrete target (which room, which entity, which point) and all
/// lifecycle state (status, progress, source) belong to the objective
/// **instance**, which SIM-018 introduces. This split is the SIM-010
/// definition/runtime discipline at objective scale: definitions are pure
/// immutable value data; nothing here tracks, validates or mutates any
/// simulation state, because there is no simulation state here at all.
/// Definitions are held **by value** by instances (the struct is a small
/// POD): there is no catalog, no definition-id domain and no synchronisation
/// obligation — the invariant is structural (proposal D2/D8).
///
/// \par The type↔kind↔payload triangle
/// Every objective type requires exactly one kind of target, and every
/// payload carries exactly one kind: \c kMoveToLocation needs a room, \c
/// kFollow an entity, \c kStay nothing, \c kInvestigate a point, \c
/// kAvoidArea an area — SIM-044's \c kAttack / \c kRetreat need an entity
/// too (the \c kEntity *kind* is shared by three types), and SIM-045's
/// \c kHide needs nothing and \c kSearchArea a point (the \c kNone and
/// \c kPoint kinds are shared further; every type still has its own
/// distinct payload). The correspondence is **structural, not
/// conventional** (proposal D3), checked three ways that fail the build:
/// - \c kObjectiveTargetKinds is indexed by \c ObjectiveType (the
///   \c kFactStaleDurations precedent — the enum is a policy key, side
///   tables are indexed by it);
/// - \c ObjectiveTargetTraits maps each payload to its kind, and
///   \c ObjectiveTargetOf maps each type to its payload;
/// - generative \c static_assert folds — folded over every type, not
///   written per type, so they cover kinds added later too — tie the
///   tables together: every type's registered payload carries exactly its
///   required kind, the variant's alternative order aligns with \c
///   ObjectiveType declaration order (index \c i is the payload of type \c
///   i), and \c kObjectivePayloadKinds never drifts from the traits;
/// - a half-wired kind — a type without a payload, a payload without a
///   kind, a kind without a table entry, a missing or mis-registered \c
///   ObjectiveTargetOf specialisation — fails the build *at the add
///   site*;
/// - the kind↔payload relation is checked to cover both directions — no
///   orphan kind, no orphan payload (a kind may be shared by several
///   types; SIM-044 relaxed the earlier strict one-payload-per-kind
///   bijection).
///
/// \par Extensibility
/// Adding an objective kind is: one \c ObjectiveType enum value (append
/// before \c kCount), one entry in \c kAllObjectiveTypes, one in \c
/// kObjectiveTargetKinds, one payload struct + \c ObjectiveTarget
/// alternative + \c ObjectiveTargetTraits specialisation + \c
/// ObjectiveTargetOf specialisation. The static_asserts catch every
/// omission at compile time; consumers (SIM-018 onward) treat \c
/// ObjectiveType as an opaque policy key, so the objective manager's core
/// lifecycle never changes when kinds are added (the ticket's acceptance
/// criterion, made structural).
///
/// \par Scope boundaries
/// This header is vocabulary only: no instances, no lifecycle, no
/// manager, no generation, no scoring, no actions, no planner, no
/// execution, no events, no \c WorldState interaction — all of those are
/// later M2 tickets (SIM-018–029), and the include list below (ids, vec2,
/// variant) makes "objectives are represented independently of actions"
/// structural: this header cannot even name an action. \c ObjectiveSource
/// is defined here but **recorded on instances** by SIM-018 (proposal D1):
/// a definition is source-neutral, which is what lets one definition serve
/// a player order and an internally generated goal alike. The two M1 order
/// kinds map 1:1 onto objective types (\c MoveToRoom → \c kMoveToLocation,
/// \c StayPut → \c kStay — orders.hpp's promise); SIM-028 rewires \c
/// interpretOrder's body to create instances of these definitions without
/// touching its signature.
///
/// \par Determinism
/// Every table is \c inline constexpr and every value type is
/// value-initialisable: no randomness, no iteration order, no allocation,
/// no world access. The vocabulary is bit-identical across runs by
/// construction.

#include "barricade/core/ids.hpp"
#include "barricade/core/vec2.hpp"

#include <cstddef>
#include <iterator>
#include <type_traits>
#include <utility>
#include <variant>

namespace barricade {

// ---------------------------------------------------------------------------
// Objective types
// ---------------------------------------------------------------------------

/// \brief The kind of goal an objective pursues.
///
/// Closed enum, appended to only — the \c ObservationKind / \c KnowledgeFact
/// pattern. The enum is a **policy key**: what to look a target requirement
/// up by (\c kObjectiveTargetKinds), and — for later tickets — what to look
/// generation, scoring and diagnostic handling up by. It is deliberately not
/// a storage key: concrete target data lives in the \c ObjectiveTarget
/// payloads, so the key→type link is structural, not a convention.
///
/// The first five kinds are the plan's M2 list. The two M1 order kinds map
/// 1:1 (\c MoveToRoom → \c kMoveToLocation, \c StayPut → \c kStay —
/// orders.hpp); \c kFollow re-enters the codebase here, as SIM-015's
/// scoping decision R2 deferred it ("it re-enters as an objective type and
/// an action"). SIM-044 appended \c kAttack and \c kRetreat (the threat's
/// strike and its withdrawal) — the first additions since the enum's
/// founding. SIM-045 appended \c kHide and \c kSearchArea (the
/// concealment beat and the same-room search) — the second additions.
enum class ObjectiveType {
  kMoveToLocation, ///< Reach a room (M1: the \c MoveToRoom order).
  kFollow,         ///< Track and stay with an entity.
  kStay,           ///< Hold position (M1: the \c StayPut order).
  kInvestigate,    ///< Go to a known disturbance and look around.
  kAvoidArea,      ///< Keep out of a known or feared region.
  kAttack,         ///< Strike a known entity in the same room (SIM-044).
  kRetreat,        ///< Withdraw from a just-attacked entity (SIM-044).
  kHide,           ///< Conceal oneself (SIM-045): the acting agent's own
                   ///< concealment state is the goal.
  kSearchArea,     ///< Search a position for concealed agents (SIM-045):
                   ///< the payload is the last-known position the rule
                   ///< grounds on.
  kCount,          ///< Sentinel: never a real type; keeps the completeness
                   ///< static_asserts below compile-checked.
};

/// \brief Every objective type, in enum declaration order.
inline constexpr ObjectiveType kAllObjectiveTypes[] = {
    ObjectiveType::kMoveToLocation, ObjectiveType::kFollow,
    ObjectiveType::kStay, ObjectiveType::kInvestigate,
    ObjectiveType::kAvoidArea, ObjectiveType::kAttack,
    ObjectiveType::kRetreat, ObjectiveType::kHide,
    ObjectiveType::kSearchArea};

/// \brief The number of objective types (\c kCount as \c std::size_t) —
/// the bound of the generative checks below.
inline constexpr std::size_t kObjectiveTypeCount =
    static_cast<std::size_t>(ObjectiveType::kCount);

static_assert(
    std::size(kAllObjectiveTypes) == kObjectiveTypeCount,
    "every ObjectiveType must appear in kAllObjectiveTypes, in enum "
    "declaration order");

/// Generative membership/order check: index \c i holds exactly the \c i-th
/// declared type. A size-only assert cannot catch a duplicate entry
/// replacing a missing one; this can. It leans on the enum's implicit
/// values (no explicit initialisers) — an explicit-value refactor updates
/// this check with them.
template <std::size_t... Is>
constexpr bool kObjectiveTypesInOrder(std::index_sequence<Is...>) {
  return ((kAllObjectiveTypes[Is] == static_cast<ObjectiveType>(Is)) && ...);
}

static_assert(kObjectiveTypesInOrder(std::make_index_sequence<kObjectiveTypeCount>{}),
              "kAllObjectiveTypes must hold every ObjectiveType exactly "
              "once, in enum declaration order");

// ---------------------------------------------------------------------------
// Target requirements
// ---------------------------------------------------------------------------

/// \brief What kind of target an objective requires.
///
/// The requirement side of the ticket's "represent target requirements":
/// \c kMoveToLocation requires a room, \c kFollow an entity, \c kStay
/// nothing, \c kInvestigate a point, \c kAvoidArea an area. SIM-018's
/// instance creation validates a supplied target against the requirement of
/// the definition's type; whether the target is *valid* (a live agent, a
/// sane radius, a known room) is an instance-creation concern, because only
/// there does a \c WorldState exist to validate against.
enum class ObjectiveTargetKind {
  kRoom,   ///< A room to reach or hold (kMoveToLocation).
  kEntity, ///< An agent — to follow (kFollow), attack (kAttack) or
           ///< retreat from (kRetreat).
  kNone,   ///< No target (kStay; SIM-045's kHide — the agent hides
           ///< itself, the kStay kind).
  kPoint,  ///< A world-space point (kInvestigate; SIM-045's kSearchArea
           ///< — the searched position, the kInvestigate kind).
  kArea,   ///< A region to keep out of (kAvoidArea).
};

/// \brief The required target kind per objective type, indexed by enum
/// value.
///
/// One entry per type — the \c kFactStaleDurations precedent — with the
/// same completeness assert, plus the guarantee (checked below) that every
/// required kind is carried by a payload and every payload kind is required
/// by a type (no orphan in either direction). SIM-044 relaxed the earlier
/// *strict* bijection ("no two types share a kind"): \c kAttack and
/// \c kRetreat are entity-targeted like \c kFollow, so \c kEntity is now
/// required by three types — the shape is shared, the payloads are distinct
/// (the \c ObjectiveTarget variant keeps one alternative per type, so every
/// \c std::get stays unambiguous). SIM-045 extends the sharing further:
/// \c kHide is target-less like \c kStay (\c kNone) and \c kSearchArea is
/// point-targeted like \c kInvestigate (\c kPoint) — again the payloads
/// stay distinct types.
inline constexpr ObjectiveTargetKind kObjectiveTargetKinds[] = {
    ObjectiveTargetKind::kRoom,   // kMoveToLocation
    ObjectiveTargetKind::kEntity, // kFollow
    ObjectiveTargetKind::kNone,   // kStay
    ObjectiveTargetKind::kPoint,  // kInvestigate
    ObjectiveTargetKind::kArea,   // kAvoidArea
    ObjectiveTargetKind::kEntity, // kAttack  (SIM-044)
    ObjectiveTargetKind::kEntity, // kRetreat (SIM-044)
    ObjectiveTargetKind::kNone,   // kHide     (SIM-045 — the kStay kind)
    ObjectiveTargetKind::kPoint}; // kSearchArea (SIM-045 — the kInvestigate kind)

static_assert(
    std::size(kObjectiveTargetKinds) == kObjectiveTypeCount,
    "every ObjectiveType must have exactly one entry in "
    "kObjectiveTargetKinds");

// ---------------------------------------------------------------------------
// Target payloads
// ---------------------------------------------------------------------------

/// \brief Target payload for \c kMoveToLocation: a room to reach.
struct RoomTarget {
  RoomId room; ///< The destination room.
};

/// \brief Target payload for \c kFollow: the entity to follow.
///
/// \c EntityId, not \c CharacterId (proposal D4): knowledge is keyed by \c
/// EntityId (SIM-014), so following is knowledge-driven and entity-domain
/// typed, and SIM-039/043 (threat planning) reuse the vocabulary without
/// renaming. That the target is an *agent* is instance-creation validation
/// (SIM-018), not a type-level concern.
struct EntityTarget {
  EntityId entity; ///< The followed agent.
};

/// \brief Target payload for \c kStay: no target.
///
/// The \c StayPut{} precedent — an empty payload keeps the variant total
/// (every type has exactly one alternative to visit).
struct StayTarget {};

/// \brief Target payload for \c kInvestigate: a point to go to.
///
/// A world-space point, not an entity (proposal D5): disturbances are not
/// necessarily entities (a sound, a light — M5 territory), and a position
/// is the most general target knowledge can already supply (entity
/// positions *are* known positions). Navigation is room-granular, so
/// pursuing a point reduces to the room containing it — a SIM-021/025
/// concern.
struct PointTarget {
  Vec2 point; ///< The disturbance's known location.
};

/// \brief Target payload for \c kAvoidArea: a region to keep out of.
///
/// A circle (proposal D6): the plan names the kind *avoid-area*, and a
/// named spatial primitive matches; evaluation is a distance check with no
/// new world queries, and M5 environmental hazards (SIM-057) can author the
/// same shape. Radius validation is an instance-creation concern.
struct AreaTarget {
  Vec2 center; ///< The region's centre.
  float radius; ///< The region's radius (metres).
};

/// \brief Target payload for \c kAttack: the entity to strike (SIM-044).
///
/// Structurally an \c EntityTarget (an agent, \c EntityId — the SIM-017 D4
/// ruling), kept a **distinct type** so the \c ObjectiveTarget variant holds
/// one alternative per type and every \c std::get stays unambiguous. The
/// instance-creation validation (SIM-018) is the agent-liveness rule, as for
/// \c kFollow.
struct AttackTarget {
  EntityId entity; ///< The attacked agent.
};

/// \brief Target payload for \c kRetreat: the entity to withdraw from
/// (SIM-044).
///
/// As \c AttackTarget — an \c EntityTarget's shape, a distinct type for the
/// variant's one-alternative-per-type rule. The goal mapping flees the
/// target's *believed* room (knowledge lens), never its authoritative one.
struct RetreatTarget {
  EntityId entity; ///< The entity being retreated from.
};

/// \brief Target payload for \c kHide: no target (SIM-045).
///
/// The \c StayTarget{} precedent — the acting agent hides **itself**: no
/// entity, no room, no point. A distinct type for the variant's
/// one-alternative-per-type rule, exactly as \c AttackTarget is for
/// \c kAttack despite carrying \c EntityTarget's shape.
struct HideTarget {};

/// \brief Target payload for \c kSearchArea: the point to search
/// (SIM-045).
///
/// \c PointTarget's shape, a **distinct type** (the SIM-044 §8.2 lesson:
/// sharing \c PointTarget would make \c std::get ambiguous). The point is
/// the searched position — the rule's \c lastKnownPosition, the position
/// the threat's belief last placed the target at; the goal mapping reduces
/// it to the containing room (the \c kInvestigate mapping's
/// \c roomContaining path).
struct SearchAreaTarget {
  Vec2 point; ///< The position to search.
};

/// \brief The closed sum of target payloads (the \c PlayerOrder pattern).
///
/// A type-safe variant: pure value data, fail-closed visits (a consumer
/// that does not handle an alternative does not compile), one alternative
/// per \c ObjectiveType (SIM-044: \c kAttack and \c kRetreat share the
/// \c kEntity *kind* with \c kFollow but carry distinct payloads, so the
/// alternatives stay distinct types; SIM-045 extends the pattern —
/// \c HideTarget and \c SearchAreaTarget are distinct despite sharing
/// shapes with \c StayTarget and \c PointTarget). The alternative
/// **order is deliberately aligned with \c ObjectiveType declaration
/// order** — asserted below — so index \c i of the variant is the payload
/// of type \c i.
using ObjectiveTarget =
    std::variant<RoomTarget, EntityTarget, StayTarget, PointTarget,
                 AreaTarget, AttackTarget, RetreatTarget, HideTarget,
                 SearchAreaTarget>;

// ---------------------------------------------------------------------------
// The type↔kind↔payload triangle (structural, proposal D3)
// ---------------------------------------------------------------------------

/// \brief Trait mapping a target payload to the kind it carries.
///
/// The primary template is deliberately **undefined**: a payload without a
/// registered kind does not compile (fail-closed, the trait-table pattern).
template <typename T>
struct ObjectiveTargetTraits;

template <>
struct ObjectiveTargetTraits<RoomTarget> {
  static constexpr ObjectiveTargetKind kKind = ObjectiveTargetKind::kRoom;
};
template <>
struct ObjectiveTargetTraits<EntityTarget> {
  static constexpr ObjectiveTargetKind kKind = ObjectiveTargetKind::kEntity;
};
template <>
struct ObjectiveTargetTraits<StayTarget> {
  static constexpr ObjectiveTargetKind kKind = ObjectiveTargetKind::kNone;
};
template <>
struct ObjectiveTargetTraits<PointTarget> {
  static constexpr ObjectiveTargetKind kKind = ObjectiveTargetKind::kPoint;
};
template <>
struct ObjectiveTargetTraits<AreaTarget> {
  static constexpr ObjectiveTargetKind kKind = ObjectiveTargetKind::kArea;
};
template <>
struct ObjectiveTargetTraits<AttackTarget> {
  static constexpr ObjectiveTargetKind kKind = ObjectiveTargetKind::kEntity;
};
template <>
struct ObjectiveTargetTraits<RetreatTarget> {
  static constexpr ObjectiveTargetKind kKind = ObjectiveTargetKind::kEntity;
};
template <>
struct ObjectiveTargetTraits<HideTarget> {
  static constexpr ObjectiveTargetKind kKind = ObjectiveTargetKind::kNone;
};
template <>
struct ObjectiveTargetTraits<SearchAreaTarget> {
  static constexpr ObjectiveTargetKind kKind = ObjectiveTargetKind::kPoint;
};

/// \brief The payload type an objective type's target must carry.
///
/// The primary template is deliberately **undefined**: an objective type
/// without a registered payload does not compile (fail-closed).
template <ObjectiveType Type>
struct ObjectiveTargetOf;

template <>
struct ObjectiveTargetOf<ObjectiveType::kMoveToLocation> {
  using Type = RoomTarget;
};
template <>
struct ObjectiveTargetOf<ObjectiveType::kFollow> {
  using Type = EntityTarget;
};
template <>
struct ObjectiveTargetOf<ObjectiveType::kStay> {
  using Type = StayTarget;
};
template <>
struct ObjectiveTargetOf<ObjectiveType::kInvestigate> {
  using Type = PointTarget;
};
template <>
struct ObjectiveTargetOf<ObjectiveType::kAvoidArea> {
  using Type = AreaTarget;
};
template <>
struct ObjectiveTargetOf<ObjectiveType::kAttack> {
  using Type = AttackTarget;
};
template <>
struct ObjectiveTargetOf<ObjectiveType::kRetreat> {
  using Type = RetreatTarget;
};
template <>
struct ObjectiveTargetOf<ObjectiveType::kHide> {
  using Type = HideTarget;
};
template <>
struct ObjectiveTargetOf<ObjectiveType::kSearchArea> {
  using Type = SearchAreaTarget;
};

/// \brief The kind carried by each \c ObjectiveTarget alternative, in
/// variant order.
///
/// The payload-side mirror of \c kObjectiveTargetKinds: index \c i is the
/// kind of the variant's \c i-th alternative. Exposed (rather than hidden in
/// the asserts) because it is the join key SIM-018's validation and any
/// future kind-table consumer needs; the generative alignment check below
/// is its first consumer and its drift guard.
inline constexpr ObjectiveTargetKind kObjectivePayloadKinds[] = {
    ObjectiveTargetTraits<RoomTarget>::kKind,
    ObjectiveTargetTraits<EntityTarget>::kKind,
    ObjectiveTargetTraits<StayTarget>::kKind,
    ObjectiveTargetTraits<PointTarget>::kKind,
    ObjectiveTargetTraits<AreaTarget>::kKind,
    ObjectiveTargetTraits<AttackTarget>::kKind,
    ObjectiveTargetTraits<RetreatTarget>::kKind,
    ObjectiveTargetTraits<HideTarget>::kKind,
    ObjectiveTargetTraits<SearchAreaTarget>::kKind};

static_assert(
    std::variant_size_v<ObjectiveTarget> == kObjectiveTypeCount,
    "ObjectiveTarget must hold exactly one payload per ObjectiveType");

static_assert(
    std::size(kObjectivePayloadKinds) == std::variant_size_v<ObjectiveTarget>,
    "kObjectivePayloadKinds must cover every ObjectiveTarget alternative, "
    "in variant order");

// ---------------------------------------------------------------------------
// The generative checks
//
// All three fold over *every* type/alternative rather than being written
// per type, so they cover kinds added later too: a half-wired new kind
// fails the build here, at the add site, instead of failing closed at some
// future consumer's use site.
// ---------------------------------------------------------------------------

/// Generative triangle check: for every objective type, the payload
/// registered by \c ObjectiveTargetOf carries exactly the kind the type's
/// \c kObjectiveTargetKinds entry requires. A *missing* specialisation is
/// a compile error here (instantiation of the undefined primary template);
/// a *mis-registered* one fails the fold.
template <std::size_t... Is>
constexpr bool kObjectiveTriangleAgrees(std::index_sequence<Is...>) {
  return ((ObjectiveTargetTraits<
               typename ObjectiveTargetOf<kAllObjectiveTypes[Is]>::Type>::kKind ==
           kObjectiveTargetKinds[static_cast<std::size_t>(kAllObjectiveTypes[Is])]) &&
          ...);
}

static_assert(
    kObjectiveTriangleAgrees(std::make_index_sequence<kObjectiveTypeCount>{}),
    "every objective type's registered payload must carry exactly the kind "
    "its requirement-table entry demands");

/// Generative order-alignment check: the variant's \c i-th alternative is
/// the \c i-th objective type's payload. This is the enforcement of the
/// claim the \c ObjectiveTarget docs make — without it, swapping two
/// alternatives would compile.
template <std::size_t... Is>
constexpr bool kObjectiveVariantAligned(std::index_sequence<Is...>) {
  return ((std::is_same_v<std::variant_alternative_t<Is, ObjectiveTarget>,
                          typename ObjectiveTargetOf<kAllObjectiveTypes[Is]>::Type>) &&
          ...);
}

static_assert(
    kObjectiveVariantAligned(
        std::make_index_sequence<std::variant_size_v<ObjectiveTarget>>{}),
    "ObjectiveTarget's alternative order must align with ObjectiveType "
    "declaration order: alternative i is type i's payload");

/// Generative alignment check for \c kObjectivePayloadKinds: entry \c i is
/// the kind of the variant's \c i-th alternative. The table is a derived
/// mirror of the traits; this assert guarantees it never drifts from them.
template <std::size_t... Is>
constexpr bool kObjectivePayloadKindsAligned(std::index_sequence<Is...>) {
  return ((kObjectivePayloadKinds[Is] ==
           ObjectiveTargetTraits<
               std::variant_alternative_t<Is, ObjectiveTarget>>::kKind) &&
          ...);
}

static_assert(
    kObjectivePayloadKindsAligned(
        std::make_index_sequence<std::variant_size_v<ObjectiveTarget>>{}),
    "kObjectivePayloadKinds[i] must be the kind of ObjectiveTarget's "
    "i-th alternative");

/// Coverage check (SIM-044 relaxed the earlier strict bijection): every
/// required kind is carried by at least one payload (no orphan
/// requirement), and every payload kind is required by at least one type
/// (no orphan payload). A *kind* may now be required by several types
/// (\c kEntity: kFollow, kAttack, kRetreat) — the shape is shared, the
/// payloads stay distinct, and the type→kind→payload triangle (above) still
/// pins each type's payload to its required kind. What the old check
/// additionally forbade — two types sharing a kind — is no longer a defect.
constexpr bool kObjectiveKindsCovered = [] {
  for (ObjectiveTargetKind kind : kObjectiveTargetKinds) {
    bool carried = false;
    for (ObjectiveTargetKind payloadKind : kObjectivePayloadKinds) {
      if (payloadKind == kind) {
        carried = true;
        break;
      }
    }
    if (!carried) {
      return false; // a required kind with no payload
    }
  }
  for (ObjectiveTargetKind payloadKind : kObjectivePayloadKinds) {
    bool required = false;
    for (ObjectiveTargetKind kind : kObjectiveTargetKinds) {
      if (payloadKind == kind) {
        required = true;
        break;
      }
    }
    if (!required) {
      return false; // a payload kind no type requires
    }
  }
  return true;
}();

static_assert(kObjectiveKindsCovered,
              "the type→kind→payload relation must cover both directions: "
              "every required kind carried by a payload, every payload kind "
              "required by a type");

// ---------------------------------------------------------------------------
// Source and persistence
// ---------------------------------------------------------------------------

/// \brief Where an objective came from.
///
/// A closed enum, appended to only (M6 scenarios may add \c kScenario).
/// Neither value carries a side table yet, so there is no \c kCount
/// sentinel — sentinels exist to make indexed tables compile-checked, and
/// one without a table is noise.
///
/// **Recorded on instances, not definitions** (proposal D1): source is a
/// property of how one particular objective came to exist, and a
/// source-tagged definition could not serve both origins — the dual service
/// is what makes the definition reusable. SIM-018 records it on \c
/// ObjectiveInstance.
enum class ObjectiveSource {
  kPlayer,   ///< Created from a player order (SIM-028's interpreter).
  kInternal, ///< Generated by the agent itself (SIM-020).
};

/// \brief How an objective persists across plan interruptions.
///
/// Provisional two-value set (proposal D7): the ticket requires a
/// persistence *policy* but fixes no semantics; SIM-018's lifecycle is the
/// ticket that defines when objectives end, and may refine these values
/// (append-only). \c kPersistent is the default and matches SIM-018's
/// stated rule — an objective is preserved when its plan is interrupted,
/// unless the objective itself is no longer valid.
enum class ObjectivePersistence {
  kPersistent, ///< Survives plan interruption and replanning; ends only on
               ///< completion, abandonment or invalidation.
  kTransient,  ///< Abandoned when its plan fails or its target becomes
               ///< unattainable.
};

// ---------------------------------------------------------------------------
// The definition
// ---------------------------------------------------------------------------

/// \brief The immutable, reusable type of an objective.
///
/// A plain aggregate value: copyable, no identity, no behaviour, no
/// \c WorldState. It carries exactly what the ticket lists — the objective
/// type, its priority/urgency defaults and its persistence policy. The
/// concrete target is **not** here (proposal D2): targets reference mutable
/// world facts (an entity that can die, a room that can change), and
/// immutable definitions must not embed them — SIM-018 instances hold a
/// definition **by value** alongside the concrete target.
///
/// No validation factory (proposal D8, the \c CharacterDefinition
/// precedent): a type and two floats cannot be invalid in any way that
/// matters before a consumer exists. When SIM-022 first scores them, it can
/// demand finite values or introduce validated construction — the
/// first-consumer rule. Per-type default *values*, if SIM-020/028 want
/// them, are indexed tables added then (\c kFactStaleDurations shape); the
/// member initialisers below are the single place a "default default" is
/// spelled for now. Note that value-initialisation yields a seemingly
/// valid \c kMoveToLocation definition (the enum's zero value is a real
/// type): there is no invalid state at the type level — instance-creation
/// validation (SIM-018) is the gate.
struct ObjectiveDefinition {
  ObjectiveType type;             ///< The goal kind.
  float priorityDefault = 0.0f;   ///< Seed priority for SIM-022 scoring.
  float urgencyDefault = 0.0f;    ///< Seed urgency for SIM-022 scoring.
  ObjectivePersistence persistence =
      ObjectivePersistence::kPersistent; ///< Interruption policy (D7).
};

static_assert(std::is_trivially_copyable_v<ObjectiveDefinition>,
              "ObjectiveDefinition must be a plain value: instances hold "
              "it by value and runtime drift must be impossible");

static_assert(std::is_aggregate_v<ObjectiveDefinition>,
              "ObjectiveDefinition must be a pure aggregate: every field "
              "is data, supplied (or defaulted) by the creator — no "
              "constructor, no behaviour");

} // namespace barricade