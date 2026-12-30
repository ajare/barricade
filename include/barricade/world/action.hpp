#pragma once

/// \file
/// \brief Action definitions and registry: the vocabulary of concrete
/// operations (SIM-024).
///
/// \par What this is
/// The action layer's type vocabulary and its store: the \c ActionKind
/// enum (the six operations the plan lists), the ground-parameter triangle
/// (what each kind needs as a value to be invocable against), the
/// \c PredicateKind vocabulary (the propositions goals, preconditions and
/// effects are stated in), the per-kind precondition/effect declaration
/// tables, the estimates and interruption policies, the immutable \c
/// ActionDefinition, and the \c ActionRegistry that stores definitions,
/// issues \c ActionIds and is the planner's discovery surface. This is the
/// triad's third member (plan principle 6): the objective says *why*, the
/// plan (SIM-026) proposes the *sequence*, and the action is the concrete
/// *operation*. See docs/proposals/sim-024-action-definitions.md.
///
/// \par The three layers
/// 1. **Kinds and parameters** (§ below): \c ActionKind is the policy key
///    — SIM-025's search looks up parameters, declarations, policies and
///    estimates by kind; SIM-027's executor dispatches on it. Each kind
///    requires exactly one ground parameter (move → room, open/close door
///    → door, follow → entity, wait/stop → none), checked by the SIM-017
///    triangle pattern: \c kActionParameterKinds indexed by kind,
///    fail-closed \c ActionParameterTraits / \c ActionParameterOf, and
///    generative folds that fail the build at the add site of a half-wired
///    kind. Kind→payload is deliberately **many-to-one** (two door kinds,
///    two no-parameter kinds), so the kind-level bijection check of
///    objective.hpp does not apply; the parameter-kind↔payload bijection
///    does.
/// 2. **Predicates**: \c PredicateKind + the \c Predicate payload variant —
///    the one representation every declaration and (later) every goal
///    condition is stated in. Predicates are **vocabulary, not truth**:
///    which lens evaluates one — authoritative world state, an agent's
///    knowledge, the agent's own state — is SIM-025's planning-context
///    decision, never encoded here. The name avoids *fact*: the knowledge
///    domain owns that term (\c KnowledgeFact, SIM-014). The door pair
///    (\c kDoorPassable / \c kDoorBlocked) is **derived from**
///    \c statusAllowsPassage — door.hpp's single passability truth — so
///    the planner and the navigation graph agree on what "blocked" means.
/// 3. **Declarations**: the per-kind precondition/effect tables, kind-keyed
///    and completeness-asserted. Declarations are **ungrounded**: payloads
///    bind from the kind's single parameter at grounding time (SIM-025),
///    by the type-matching rule — the kind's parameter fills the payload
///    field of matching type (move's room fills \c kInRoom's \c RoomId;
///    the door parameter fills every \c DoorRef field; follow's entity
///    fills \c kKnowsAgent's \c EntityId). Two structural rules carry the
///    rest: \c kInRoom is **functional** (an agent is in exactly one room,
///    so \c +kInRoom(x) replaces any other — move's old-room removal needs
///    no declaration) and the door pair is **mutually exclusive per door**
///    (one \c DoorStatus, one truth).
///
/// \par Definitions, estimates and policy
/// \c ActionDefinition is a plain aggregate (the \c ObjectiveDefinition
/// precedent: \c is_aggregate / \c is_trivially_copyable asserted) — kind,
/// duration/cost estimates, interruption policy. **The builtins' estimate
/// values are placeholders** (proposal D5): there are no existing constants
/// to derive them from, and move's true duration is path-dependent —
/// SIM-025 must refine the move estimate from \c NavigationGraph path cost
/// before cost-driven plan comparisons mean anything (recorded obligation).
/// \c ActionInterruptionPolicy is two-valued with door operations
/// committed (proposal D6 — a gameplay value, flagged for review).
///
/// \par The registry
/// \c ActionRegistry is the \c AgentCatalog shape at one definition type:
/// ordered map, monotonic \c ActionId issuance **from 1**, exhaustion
/// guard, deterministic id-ordered iteration through \c definitions() —
/// the discovery surface the ticket asks for. It is world-owned
/// (\c WorldState::actions()) and \c installBuiltinActions registers every
/// \c ActionKind exactly once, in declaration order — the builtin six
/// today, ids 1..6; a kind added to the enum is builtin by being added.
/// Install once per registry: caller discipline, documented, not policed
/// (the \c installSimulationSystems posture). Definitions are data, never
/// entities (SIM-002 scope rule): the registry is not an entt store and
/// never touches \c EntityRegistry.
///
/// \par Independence from objectives (the ticket's AC, structural)
/// The include list below makes it a build fact: this header names no
/// objective type, so actions are represented independently of objectives
/// exactly as objectives are represented independently of actions
/// (objective.hpp's mirror guarantee). The objective-target → goal-predicate
/// mapping (e.g. \c kMoveToLocation's \c RoomTarget → goal \c kInRoom) is
/// deliberately **not** here — it lives planner-side (SIM-025), which may
/// include both headers; the dependency stays one-directional.
///
/// \par Scope boundaries
/// This header is vocabulary plus one store: **no planner, no search, no
/// predicate evaluation, no grounding, no plans, no executor, no effect
/// application, no events, no turn integration** — all SIM-025–028. The
/// execution mapping each builtin will run through (move →
/// \c startMovement with caller-side route selection, per movement.hpp R5;
/// door ops → \c Environment's validated transitions; stop →
/// \c cancelMovement) is recorded in the proposal §3.7 for SIM-027, built
/// by no one here. Resource requirements are **not a field**: they are
/// predicate preconditions, arriving with the first resource consumer
/// (SIM-032/052 — proposal D7). \c ActionStarted / \c ActionCompleted are
/// published by SIM-027's executor; SIM-027's two lifecycle reason enums
/// (\c ActionInterruptReason / \c ActionFailureReason — the closed keys on
/// \c ActionInterrupted / \c ActionFailed) live here too: the vocabulary
/// home keeps the event catalog's include graph one-way.
///
/// \par Determinism
/// Every table is \c inline constexpr, the registry is an ordered map with
/// monotonic issuance, and builtin ids are fixed by install order. No
/// randomness, no world access, no unordered iteration, no allocation in
/// the vocabulary. The vocabulary and the builtin set are bit-identical
/// across runs and worlds by construction.

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/time.hpp"
#include "barricade/world/door.hpp"

#include <cstddef>
#include <iterator>
#include <map>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>

namespace barricade {

// ---------------------------------------------------------------------------
// Action kinds
// ---------------------------------------------------------------------------

/// \brief The kind of operation an action performs.
///
/// Closed enum, appended to only — the \c ObjectiveType pattern. The enum
/// is a **policy key**: SIM-025 looks up parameters, declarations, policies
/// and estimates by kind; SIM-027's executor dispatches on it. It is
/// deliberately not a storage key — the registry holds definitions, and
/// the kind→everything link is the indexed tables below, structural not
/// conventional.
///
/// The six kinds are the ticket's list. \c kFollow re-enters the codebase
/// here (orders.hpp R2: follow "re-enters as an objective type and an
/// action" — the type half shipped with SIM-017); \c kMove is the
/// pre-announced future caller of \c startMovement that movement.hpp R5
/// names ("SIM-024's move action").
enum class ActionKind {
  kMove,      ///< Travel a route to a room (executes through SIM-012).
  kOpenDoor,  ///< Open a door the agent is at.
  kCloseDoor, ///< Close a door the agent is at.
  kWait,      ///< Consume time without changing anything.
  kFollow,    ///< Track and stay with a known entity.
  kStop,      ///< Cancel the agent's current movement.
  kAttack,    ///< Strike a known entity in the same room (SIM-044).
  kHide,      ///< Conceal oneself (SIM-045): the completion sets the
              ///< agent's ConcealmentState.
  kSearch,    ///< Look around for concealed agents (SIM-045): the
              ///< completion runs the seeded detection contest.
  kCount,     ///< Sentinel: never a real kind; keeps the completeness
              ///< static_asserts below compile-checked.
};

/// \brief Every action kind, in enum declaration order.
inline constexpr ActionKind kAllActionKinds[] = {
    ActionKind::kMove, ActionKind::kOpenDoor, ActionKind::kCloseDoor,
    ActionKind::kWait, ActionKind::kFollow, ActionKind::kStop,
    ActionKind::kAttack, ActionKind::kHide, ActionKind::kSearch};

/// \brief The number of action kinds (\c kCount as \c std::size_t) —
/// the bound of the generative checks below.
inline constexpr std::size_t kActionKindCount =
    static_cast<std::size_t>(ActionKind::kCount);

static_assert(
    std::size(kAllActionKinds) == kActionKindCount,
    "every ActionKind must appear in kAllActionKinds, in enum declaration "
    "order");

/// Generative membership/order check: index \c i holds exactly the \c i-th
/// declared kind. It leans on the enum's implicit values (no explicit
/// initialisers) — an explicit-value refactor updates this check with them
/// (the kObjectiveTypesInOrder precedent).
template <std::size_t... Is>
constexpr bool kActionKindsInOrder(std::index_sequence<Is...>) {
  return ((kAllActionKinds[Is] == static_cast<ActionKind>(Is)) && ...);
}

static_assert(kActionKindsInOrder(std::make_index_sequence<kActionKindCount>{}),
              "kAllActionKinds must hold every ActionKind exactly once, in "
              "enum declaration order");

// ---------------------------------------------------------------------------
// Ground parameters: kind table + payload variant (proposal D2)
// ---------------------------------------------------------------------------

/// \brief What kind of value an action kind needs as a ground parameter.
///
/// The requirement side of "what an action needs to be invocable": \c
/// kMove requires a room, \c kOpenDoor / \c kCloseDoor a door, \c kFollow
/// and \c kAttack an entity, \c kWait / \c kStop / \c kHide / \c kSearch
/// nothing. SIM-025's grounding binds a concrete parameter (an objective
/// target, a planner choice) against this requirement. No \c kCount
/// sentinel: no table is indexed by this enum (the \c ObjectiveTargetKind
/// precedent) — \c kAllActionParameterKinds below is the enumeration,
/// with its own completeness guard.
enum class ActionParameterKind {
  kRoom,   ///< A destination room (kMove).
  kDoor,   ///< A door to operate on (kOpenDoor, kCloseDoor).
  kEntity, ///< An agent to follow or attack (kFollow, kAttack).
  kNone,   ///< No parameter (kWait, kStop, kHide, kSearch).
};

/// \brief Every action parameter kind, in enum declaration order.
inline constexpr ActionParameterKind kAllActionParameterKinds[] = {
    ActionParameterKind::kRoom, ActionParameterKind::kDoor,
    ActionParameterKind::kEntity, ActionParameterKind::kNone};

static_assert(
    std::size(kAllActionParameterKinds) == 4,
    "kAllActionParameterKinds must list every ActionParameterKind exactly "
    "once (four kinds ship); a new enumerator updates this array and the "
    "size guard with it");

template <std::size_t... Is>
constexpr bool kActionParameterKindsInOrder(std::index_sequence<Is...>) {
  return ((kAllActionParameterKinds[Is] ==
           static_cast<ActionParameterKind>(Is)) &&
          ...);
}

static_assert(
    kActionParameterKindsInOrder(
        std::make_index_sequence<std::size(kAllActionParameterKinds)>{}),
    "kAllActionParameterKinds must hold every ActionParameterKind exactly "
    "once, in enum declaration order");

/// \brief The required parameter kind per action kind, indexed by enum
/// value.
///
/// One entry per kind — the \c kObjectiveTargetKinds precedent — with the
/// completeness assert below. The kind→parameter-kind relation is
/// deliberately many-to-one (kDoor serves two kinds; kNone serves four —
/// SIM-045's kHide and kSearch join the kWait/kStop precedent).
inline constexpr ActionParameterKind kActionParameterKinds[] = {
    ActionParameterKind::kRoom,   // kMove
    ActionParameterKind::kDoor,   // kOpenDoor
    ActionParameterKind::kDoor,   // kCloseDoor
    ActionParameterKind::kNone,   // kWait
    ActionParameterKind::kEntity, // kFollow
    ActionParameterKind::kNone,   // kStop
    ActionParameterKind::kEntity, // kAttack
    ActionParameterKind::kNone,   // kHide
    ActionParameterKind::kNone};  // kSearch

static_assert(
    std::size(kActionParameterKinds) == kActionKindCount,
    "every ActionKind must have exactly one entry in kActionParameterKinds");

/// \brief Parameter payload for \c kRoom: a destination room.
struct RoomParameter {
  RoomId room; ///< The destination room.
};

/// \brief Parameter payload for \c kDoor: the door to operate on.
///
/// The coordinate address (door.hpp's "no id is issued" stays true), not
/// an identity: SIM-027 resolves it via \c Environment::findDoor.
struct DoorParameter {
  DoorRef door; ///< The door's authoring-coordinate address.
};

/// \brief Parameter payload for \c kEntity: the agent to follow or attack.
///
/// \c EntityId, not \c CharacterId — the SIM-017 D4 ruling for the same
/// reason: knowledge is keyed by \c EntityId, following is knowledge-
/// driven, and SIM-039/043 (threat planning) reuse the vocabulary without
/// renaming. SIM-044 reuses it again for the attack target (the upcast
/// recipe is unchanged — "the agent to follow or attack").
struct EntityParameter {
  EntityId entity; ///< The followed or attacked agent.
};

/// \brief Parameter payload for \c kNone: no parameter.
///
/// The \c StayTarget{} precedent — an empty payload keeps the variant
/// total (every kind has exactly one payload to visit).
struct NoParameter {};

/// \brief The closed sum of ground-parameter payloads.
///
/// A type-safe variant: pure value data, fail-closed visits. The
/// alternative **order aligns with \c ActionParameterKind declaration
/// order** — asserted below — so index \c i is the payload of kind \c i.
using ActionParameter =
    std::variant<RoomParameter, DoorParameter, EntityParameter, NoParameter>;

/// \brief Trait mapping a parameter payload to the kind it carries.
///
/// The primary template is deliberately **undefined**: a payload without
/// a registered kind does not compile (fail-closed, the trait-table
/// pattern).
template <typename T>
struct ActionParameterTraits;

template <>
struct ActionParameterTraits<RoomParameter> {
  static constexpr ActionParameterKind kKind = ActionParameterKind::kRoom;
};
template <>
struct ActionParameterTraits<DoorParameter> {
  static constexpr ActionParameterKind kKind = ActionParameterKind::kDoor;
};
template <>
struct ActionParameterTraits<EntityParameter> {
  static constexpr ActionParameterKind kKind = ActionParameterKind::kEntity;
};
template <>
struct ActionParameterTraits<NoParameter> {
  static constexpr ActionParameterKind kKind = ActionParameterKind::kNone;
};

/// \brief The payload type an action kind's parameter must carry.
///
/// The primary template is deliberately **undefined**: an action kind
/// without a registered payload does not compile (fail-closed). Generative
/// folds below instantiate it per kind, so a new kind without a
/// specialisation fails the build *at the add site*.
template <ActionKind Kind>
struct ActionParameterOf;

template <>
struct ActionParameterOf<ActionKind::kMove> {
  using Type = RoomParameter;
};
template <>
struct ActionParameterOf<ActionKind::kOpenDoor> {
  using Type = DoorParameter;
};
template <>
struct ActionParameterOf<ActionKind::kCloseDoor> {
  using Type = DoorParameter;
};
template <>
struct ActionParameterOf<ActionKind::kWait> {
  using Type = NoParameter;
};
template <>
struct ActionParameterOf<ActionKind::kFollow> {
  using Type = EntityParameter;
};
template <>
struct ActionParameterOf<ActionKind::kStop> {
  using Type = NoParameter;
};
template <>
struct ActionParameterOf<ActionKind::kAttack> {
  using Type = EntityParameter;
};
template <>
struct ActionParameterOf<ActionKind::kHide> {
  using Type = NoParameter;
};
template <>
struct ActionParameterOf<ActionKind::kSearch> {
  using Type = NoParameter;
};

/// Generative triangle check: for every action kind, the payload registered
/// by \c ActionParameterOf carries exactly the kind the kind's
/// \c kActionParameterKinds entry requires. A *missing* specialisation is
/// a compile error here; a *mis-registered* one fails the fold.
template <std::size_t... Is>
constexpr bool kActionParameterTriangleAgrees(std::index_sequence<Is...>) {
  return ((ActionParameterTraits<
               typename ActionParameterOf<kAllActionKinds[Is]>::Type>::kKind ==
           kActionParameterKinds[static_cast<std::size_t>(kAllActionKinds[Is])]) &&
          ...);
}

static_assert(
    kActionParameterTriangleAgrees(
        std::make_index_sequence<kActionKindCount>{}),
    "every action kind's registered payload must carry exactly the kind its "
    "requirement-table entry demands");

/// One alternative per parameter kind: the variant's size is the number of
/// parameter kinds.
static_assert(
    std::variant_size_v<ActionParameter> ==
        std::size(kAllActionParameterKinds),
    "ActionParameter must hold exactly one payload per ActionParameterKind");

/// Generative order-alignment check: the variant's \c i-th alternative is
/// the \c i-th parameter kind's payload (alternative \c i carries kind
/// \c i). Without it, swapping two alternatives would compile.
template <std::size_t... Is>
constexpr bool kActionParameterVariantAligned(std::index_sequence<Is...>) {
  return ((ActionParameterTraits<
               std::variant_alternative_t<Is, ActionParameter>>::kKind ==
           kAllActionParameterKinds[Is]) &&
          ...);
}

static_assert(
    kActionParameterVariantAligned(
        std::make_index_sequence<std::variant_size_v<ActionParameter>>{}),
    "ActionParameter's alternative order must align with ActionParameterKind "
    "declaration order: alternative i is kind i's payload");

// ---------------------------------------------------------------------------
// Predicates: the one representation for goals, preconditions and effects
// (proposal D3)
// ---------------------------------------------------------------------------

/// \brief A planner-facing proposition over the simulation.
///
/// Closed enum, appended to only. Predicates are **vocabulary, not truth**:
/// which lens evaluates one — authoritative world state, an agent's
/// knowledge, the agent's own state — is SIM-025's planning-context
/// decision, never encoded here. The name deliberately avoids *fact*: the
/// knowledge domain owns that term (\c KnowledgeFact, SIM-014).
///
/// The initial set is the minimum the six actions and the five objective
/// goal-shapes need (proposal D3). SIM-044 spent the reserved position
/// predicate slot with \c kSameRoomAs (the attack's range) and added
/// \c kAttacked (its effect). SIM-045 appends the concealment pair:
/// \c kHidden (kHide's effect — the acting agent is concealed) and
/// \c kSearched (kSearch's effect — the acting agent has searched a
/// room). Missing on purpose: resource/item predicates (SIM-032/052 —
/// the first resource consumers), and door-status-precision predicates
/// (the broken-door edge case is recorded in the \c kDoorPassable docs
/// and accepted for M2).
///
/// \c kCount ships even though no table is indexed by this enum *yet*:
/// SIM-025's evaluation rules are the first indexed table, next ticket,
/// and the generative checks below bound over the sentinel (the
/// objective.hpp rule is about sentinels that will never have tables).
enum class PredicateKind {
  kInRoom,       ///< The agent occupies a room. Functional: exactly one.
  kDoorPassable, ///< A door allows passage (statusAllowsPassage-derived).
  kDoorBlocked,  ///< A door blocks passage. Exclusive of kDoorPassable.
  kAtDoor,       ///< The agent is at a door (evaluation: distance — SIM-025).
  kMoving,       ///< The agent has an active movement plan.
  kKnowsAgent,   ///< The agent knows an entity (knowledge lens).
  kSameRoomAs,   ///< The agent and an entity share a room (SIM-044).
  kAttacked,     ///< The agent has attacked an entity (SIM-044's effect).
  kHidden,       ///< The acting agent is concealed (SIM-045's effect).
  kSearched,     ///< The acting agent has searched the given room
                 ///< (SIM-045's effect).
  kCount,        ///< Sentinel: never a real kind; bounds the generative
                 ///< checks below.
};

/// \brief Every predicate kind, in enum declaration order.
inline constexpr PredicateKind kAllPredicateKinds[] = {
    PredicateKind::kInRoom,      PredicateKind::kDoorPassable,
    PredicateKind::kDoorBlocked, PredicateKind::kAtDoor,
    PredicateKind::kMoving,      PredicateKind::kKnowsAgent,
    PredicateKind::kSameRoomAs,  PredicateKind::kAttacked,
    PredicateKind::kHidden,      PredicateKind::kSearched};

/// \brief The number of predicate kinds (\c kCount as \c std::size_t).
inline constexpr std::size_t kPredicateKindCount =
    static_cast<std::size_t>(PredicateKind::kCount);

static_assert(
    std::size(kAllPredicateKinds) == kPredicateKindCount,
    "every PredicateKind must appear in kAllPredicateKinds, in enum "
    "declaration order");

template <std::size_t... Is>
constexpr bool kPredicateKindsInOrder(std::index_sequence<Is...>) {
  return ((kAllPredicateKinds[Is] == static_cast<PredicateKind>(Is)) && ...);
}

static_assert(
    kPredicateKindsInOrder(std::make_index_sequence<kPredicateKindCount>{}),
    "kAllPredicateKinds must hold every PredicateKind exactly once, in "
    "enum declaration order");

/// \brief Predicate payload for \c kInRoom: the room occupied.
///
/// The **functional ruling** lives in the evaluation semantics (SIM-025):
/// an agent is in exactly one room, so \c +kInRoom(x) replaces any other
/// \c kInRoom — declarations need no old-room removals.
struct InRoomPredicate {
  RoomId room; ///< The occupied room.
};

/// \brief Predicate payload for \c kDoorPassable: the door allows passage.
///
/// **Derived from \c statusAllowsPassage** (door.hpp's single passability
/// truth), not from status equality: it aligns the planner with navigation
/// (blocked doors are no-route) and with M2's de-facto binary door reality
/// (compile resets every door to \c kClosed). Recorded edge case, accepted
/// for M2: a *broken* door is passable, so close-door's precondition holds
/// — but the executor's validated transition rejects closing it (SIM-027).
///
/// A distinct type from \c DoorBlockedPredicate / \c AtDoorPredicate even
/// though the payload field is identical: variant alternatives must be
/// distinct types, and each door proposition needs its own kind
/// registration (the alignment check below enforces the correspondence).
struct DoorPassablePredicate {
  DoorRef door; ///< The door the proposition is about.
};

/// \brief Predicate payload for \c kDoorBlocked: the door blocks passage.
///
/// Mutually exclusive with \c kDoorPassable per door (one \c DoorStatus,
/// one truth — the exclusivity ruling is evaluation-side, SIM-025).
struct DoorBlockedPredicate {
  DoorRef door; ///< The door the proposition is about.
};

/// \brief Predicate payload for \c kAtDoor: the agent is at the door.
///
/// Evaluation is distance-based (SIM-025's planning context); the
/// vocabulary only names the proposition.
struct AtDoorPredicate {
  DoorRef door; ///< The door the agent is at.
};

/// \brief Predicate payload for \c kMoving: no data — the proposition is
/// about the acting agent's own movement state.
struct MovingPredicate {};

/// \brief Predicate payload for \c kKnowsAgent: the known entity.
///
/// Knowledge-lens predicate: it holds iff the *evaluating* agent's
/// \c KnowledgeBase knows the entity (SIM-014 keys knowledge by \c
/// EntityId — the SIM-017 D4 ruling again).
struct KnowsAgentPredicate {
  EntityId agent; ///< The known agent.
};

/// \brief Predicate payload for \c kSameRoomAs: the entity whose room the
/// acting agent shares.
///
/// The position predicate this file's doc reserved (SIM-044 D1). Two
/// lenses, one declaration: the planner's lens is **knowledge** (the
/// entity's *believed* room equals the simulated room; an unknown entity →
/// false — the information boundary is structural: the planner never reads
/// another agent's authoritative position); the executor's lens is
/// **authoritative** (\c findAgent on both — the rooms equal; either
/// unresolvable → false).
struct SameRoomAsPredicate {
  EntityId agent; ///< The entity the acting agent shares a room with.
};

/// \brief Predicate payload for \c kAttacked: the entity the acting agent
/// has attacked.
///
/// The planner-facing effect of \c kAttack (SIM-044 D1): the goal a search
/// reaches. The authoritative lens answers **false, fail-closed** — no
/// strike store exists (predicates are vocabulary, not truth); the
/// authoritative trace of an attack is the event stream plus the condition
/// state, not a predicate.
struct AttackedPredicate {
  EntityId target; ///< The entity that was attacked.
};

/// \brief Predicate payload for \c kHidden: no data — the proposition is
/// about the acting agent's own concealment (SIM-045).
///
/// The \c MovingPredicate shape: the acting agent is concealed — its
/// \c ConcealmentState says \c hidden. The authoritative lens reads the
/// REAL state (an honest answer — the \c kSameRoomAs authoritative arm's
/// precedent); the planner's lens reads the simulated state's initial
/// concealment (goap_planner.cpp's \c holdsSim).
struct HiddenPredicate {};

/// \brief Predicate payload for \c kSearched: the room searched
/// (SIM-045's effect of \c kSearch).
///
/// "The acting agent has searched the given room." The authoritative lens
/// answers **false, fail-closed** — no search store exists (predicates are
/// vocabulary, not truth; the \c AttackedPredicate precedent verbatim):
/// the authoritative trace of a search is the event stream
/// (\c SearchResolved), not a predicate. The planner-facing effect is the
/// \c SimState searched-room set.
struct SearchedPredicate {
  RoomId room; ///< The room that was searched.
};

/// \brief The closed sum of predicate payloads.
///
/// Fail-closed visits; alternative order aligns with \c PredicateKind
/// declaration order — asserted below — so index \c i is the payload of
/// kind \c i.
///
using Predicate = std::variant<InRoomPredicate, DoorPassablePredicate,
                               DoorBlockedPredicate, AtDoorPredicate,
                               MovingPredicate, KnowsAgentPredicate,
                               SameRoomAsPredicate, AttackedPredicate,
                               HiddenPredicate, SearchedPredicate>;

/// \brief Trait mapping a predicate payload to the kind it carries.
///
/// The primary template is deliberately **undefined** (fail-closed).
/// The three door payloads are distinct types sharing one field shape
/// (\c DoorRef) — each carries its own registration below, and the
/// variant's alignment check ties each alternative to its kind.
template <typename T>
struct PredicateTraits;

template <>
struct PredicateTraits<InRoomPredicate> {
  static constexpr PredicateKind kKind = PredicateKind::kInRoom;
};
template <>
struct PredicateTraits<DoorPassablePredicate> {
  static constexpr PredicateKind kKind = PredicateKind::kDoorPassable;
};
template <>
struct PredicateTraits<DoorBlockedPredicate> {
  static constexpr PredicateKind kKind = PredicateKind::kDoorBlocked;
};
template <>
struct PredicateTraits<AtDoorPredicate> {
  static constexpr PredicateKind kKind = PredicateKind::kAtDoor;
};
template <>
struct PredicateTraits<MovingPredicate> {
  static constexpr PredicateKind kKind = PredicateKind::kMoving;
};
template <>
struct PredicateTraits<KnowsAgentPredicate> {
  static constexpr PredicateKind kKind = PredicateKind::kKnowsAgent;
};
template <>
struct PredicateTraits<SameRoomAsPredicate> {
  static constexpr PredicateKind kKind = PredicateKind::kSameRoomAs;
};
template <>
struct PredicateTraits<AttackedPredicate> {
  static constexpr PredicateKind kKind = PredicateKind::kAttacked;
};
template <>
struct PredicateTraits<HiddenPredicate> {
  static constexpr PredicateKind kKind = PredicateKind::kHidden;
};
template <>
struct PredicateTraits<SearchedPredicate> {
  static constexpr PredicateKind kKind = PredicateKind::kSearched;
};

/// \brief The payload type a predicate kind's propositions carry.
///
/// The primary template is deliberately **undefined** (fail-closed);
/// generative folds instantiate it per kind, so a new kind without a
/// specialisation fails the build *at the add site*.
template <PredicateKind Kind>
struct PredicateOf;

template <>
struct PredicateOf<PredicateKind::kInRoom> {
  using Type = InRoomPredicate;
};
template <>
struct PredicateOf<PredicateKind::kDoorPassable> {
  using Type = DoorPassablePredicate;
};
template <>
struct PredicateOf<PredicateKind::kDoorBlocked> {
  using Type = DoorBlockedPredicate;
};
template <>
struct PredicateOf<PredicateKind::kAtDoor> {
  using Type = AtDoorPredicate;
};
template <>
struct PredicateOf<PredicateKind::kMoving> {
  using Type = MovingPredicate;
};
template <>
struct PredicateOf<PredicateKind::kKnowsAgent> {
  using Type = KnowsAgentPredicate;
};
template <>
struct PredicateOf<PredicateKind::kSameRoomAs> {
  using Type = SameRoomAsPredicate;
};
template <>
struct PredicateOf<PredicateKind::kAttacked> {
  using Type = AttackedPredicate;
};
template <>
struct PredicateOf<PredicateKind::kHidden> {
  using Type = HiddenPredicate;
};
template <>
struct PredicateOf<PredicateKind::kSearched> {
  using Type = SearchedPredicate;
};

/// Generative triangle check: for every predicate kind, the payload
/// registered by \c PredicateOf carries exactly that kind.
template <std::size_t... Is>
constexpr bool kPredicateTriangleAgrees(std::index_sequence<Is...>) {
  return ((PredicateTraits<
               typename PredicateOf<kAllPredicateKinds[Is]>::Type>::kKind ==
           kAllPredicateKinds[Is]) &&
          ...);
}

static_assert(
    kPredicateTriangleAgrees(
        std::make_index_sequence<kPredicateKindCount>{}),
    "every PredicateKind's registered payload must carry exactly that kind");

/// Generative order-alignment check: the variant's \c i-th alternative is
/// the \c i-th predicate kind's payload.
template <std::size_t... Is>
constexpr bool kPredicateVariantAligned(std::index_sequence<Is...>) {
  return ((PredicateTraits<
               std::variant_alternative_t<Is, Predicate>>::kKind ==
           kAllPredicateKinds[Is]) &&
          ...);
}

static_assert(
    kPredicateVariantAligned(
        std::make_index_sequence<std::variant_size_v<Predicate>>{}),
    "Predicate's alternative order must align with PredicateKind declaration "
    "order: alternative i is kind i's payload");

// ---------------------------------------------------------------------------
// Effects and the per-kind declaration tables (proposal D4)
// ---------------------------------------------------------------------------

/// \brief Whether an action establishes or removes a predicate.
///
/// Polarity ships now, not deferred: M2 has real consumers — \c kStop
/// removes \c kMoving, the door actions swap the passable/blocked pair.
enum class EffectPolarity {
  kAdd,    ///< The action establishes the predicate.
  kRemove, ///< The action removes the predicate.
};

/// \brief One declared effect: a predicate kind and its polarity.
///
/// Ungrounded: the payload binds from the action kind's parameter at
/// grounding time (SIM-025's binding rule — see the file comment).
struct ActionEffect {
  PredicateKind kind;      ///< The predicate the effect touches.
  EffectPolarity polarity; ///< Establish or remove.
};

// Per-kind declaration lists. Empty sets (move's preconditions, wait's
// both) are spelled with the dispatch spans' empty form below —
// zero-length arrays are not standard C++.

/// \brief kMove's effects: establish movement, establish occupancy.
///
/// The old room needs no removal: the functional ruling on \c kInRoom
/// (file comment) replaces it. Resolution points (SIM-027's duty):
/// \c +kMoving at movement start, \c +kInRoom at arrival.
inline constexpr ActionEffect kMoveEffects[] = {
    {PredicateKind::kMoving, EffectPolarity::kAdd},
    {PredicateKind::kInRoom, EffectPolarity::kAdd}};

/// \brief kOpenDoor's preconditions: be at the door; it must be blocked.
inline constexpr PredicateKind kOpenDoorPreconditions[] = {
    PredicateKind::kAtDoor, PredicateKind::kDoorBlocked};

/// \brief kOpenDoor's effects: the door becomes passable, ceases to be
/// blocked. Resolution point (SIM-027): completion.
inline constexpr ActionEffect kOpenDoorEffects[] = {
    {PredicateKind::kDoorPassable, EffectPolarity::kAdd},
    {PredicateKind::kDoorBlocked, EffectPolarity::kRemove}};

/// \brief kCloseDoor's preconditions: be at the door; it must be passable.
///
/// The broken-door edge case (proposal §3.3): a *broken* door is
/// passable, so this precondition holds — but the executor's validated
/// transition rejects closing it. Planner-coarse, executor-precise,
/// accepted for M2.
inline constexpr PredicateKind kCloseDoorPreconditions[] = {
    PredicateKind::kAtDoor, PredicateKind::kDoorPassable};

/// \brief kCloseDoor's effects: the door becomes blocked, ceases to be
/// passable. Resolution point (SIM-027): completion.
inline constexpr ActionEffect kCloseDoorEffects[] = {
    {PredicateKind::kDoorBlocked, EffectPolarity::kAdd},
    {PredicateKind::kDoorPassable, EffectPolarity::kRemove}};

/// \brief kFollow's preconditions: the target must be known.
inline constexpr PredicateKind kFollowPreconditions[] = {
    PredicateKind::kKnowsAgent};

/// \brief kFollow's effects: the agent keeps moving.
///
/// Provisional (proposal §3.4): the room-level outcome derives from the
/// target's *known* position at grounding (SIM-025); full tracking
/// semantics (re-plan on target movement) are SIM-027/028's. The
/// declaration records the planner-visible core.
inline constexpr ActionEffect kFollowEffects[] = {
    {PredicateKind::kMoving, EffectPolarity::kAdd}};

/// \brief kStop's preconditions: only planned while moving.
///
/// A planner-model constraint, not a runtime permission: \c cancelMovement
/// stays the documented idempotent no-op it is (movement.hpp's
/// "idempotent-cancel ergonomics") — the two layers answer different
/// questions.
inline constexpr PredicateKind kStopPreconditions[] = {
    PredicateKind::kMoving};

/// \brief kStop's effects: movement ends.
///
/// Resolution point (SIM-027): cancellation; arrival ends movement too
/// (the executor keeps the \c kMoving contract and \c MovementState in
/// sync).
inline constexpr ActionEffect kStopEffects[] = {
    {PredicateKind::kMoving, EffectPolarity::kRemove}};

/// \brief kAttack's preconditions: the target must be known and share the
/// acting agent's room.
///
/// The pair is explicit redundancy by design (SIM-044 D1): \c kSameRoomAs
/// subsumes \c kKnowsAgent in the planner's knowledge lens, but the
/// executor's authoritative lens splits them (belief vs truth) — declaring
/// both keeps each lens honest. Both ground from \c EntityParameter (the
/// attack target).
inline constexpr PredicateKind kAttackPreconditions[] = {
    PredicateKind::kKnowsAgent, PredicateKind::kSameRoomAs};

/// \brief kAttack's effects: the target has been attacked.
///
/// The planner-facing effect of the strike (SIM-044 D1); resolution point
/// (SIM-027's duty, extended by SIM-044): completion.
inline constexpr ActionEffect kAttackEffects[] = {
    {PredicateKind::kAttacked, EffectPolarity::kAdd}};

/// \brief kHide's effects: the agent is concealed (SIM-045).
///
/// The planner-facing effect of the concealment beat (SIM-045 D10); the
/// \c kAttackEffects shape — one add. Resolution point (SIM-027's duty,
/// extended by SIM-045): completion — the executor's \c ConcealmentState
/// write, which the planner's simulated state mirrors.
inline constexpr ActionEffect kHideEffects[] = {
    {PredicateKind::kHidden, EffectPolarity::kAdd}};

/// \brief kSearch's effects: the agent's room has been searched
/// (SIM-045).
///
/// The planner-facing effect of the search (SIM-045 D10); the
/// \c kAttackEffects shape — one add. Resolution point: completion — the
/// executor's \c resolveSearch, whose authoritative trace is the
/// \c SearchResolved event stream, not a predicate (the
/// \c AttackedPredicate precedent).
inline constexpr ActionEffect kSearchEffects[] = {
    {PredicateKind::kSearched, EffectPolarity::kAdd}};

/// \brief Preconditions per action kind, indexed by \c ActionKind.
///
/// The ticket's "consistent representation" made structural: one
/// mechanism, one table, every kind. kMove and kWait declare none — move
/// is driven by its goal (\c kInRoom of the destination) and wait is the
/// timing sink whose whole planner-visible content is its duration
/// estimate. SIM-045's kHide and kSearch declare none too (the kWait
/// shape): hide's already-hidden skip lives in the executor's
/// satisfaction check, and search's goal is achieved by resolution —
/// neither needs a grounded precondition.
inline constexpr std::span<const PredicateKind> kActionPreconditions[] = {
    /* kMove      */ {},
    /* kOpenDoor  */ kOpenDoorPreconditions,
    /* kCloseDoor */ kCloseDoorPreconditions,
    /* kWait      */ {},
    /* kFollow    */ kFollowPreconditions,
    /* kStop      */ kStopPreconditions,
    /* kAttack    */ kAttackPreconditions,
    /* kHide      */ {},
    /* kSearch    */ {}};

/// \brief Effects per action kind, indexed by \c ActionKind.
///
/// kWait declares none: an action with an empty planner-facing footprint
/// is legitimate — its duration estimate is its whole content.
///
/// SIM-045's kHide and kSearch declare the concealment pair's effects
/// (\c +kHidden / \c +kSearched — the decision side of the ticket): the
/// planner's simulated state mirrors the executor's completion writes
/// (the \c ConcealmentState set, the search contest), so a search plan's
/// goal (\c kSearched) is reachable in planning exactly as an attack's
/// (\c +kAttacked, SIM-044).
inline constexpr std::span<const ActionEffect> kActionEffects[] = {
    /* kMove      */ kMoveEffects,
    /* kOpenDoor  */ kOpenDoorEffects,
    /* kCloseDoor */ kCloseDoorEffects,
    /* kWait      */ {},
    /* kFollow    */ kFollowEffects,
    /* kStop      */ kStopEffects,
    /* kAttack    */ kAttackEffects,
    /* kHide      */ kHideEffects,
    /* kSearch    */ kSearchEffects};

static_assert(std::size(kActionPreconditions) == kActionKindCount,
              "every ActionKind must have exactly one precondition set");

static_assert(std::size(kActionEffects) == kActionKindCount,
              "every ActionKind must have exactly one effect set");

// ---------------------------------------------------------------------------
// Lifecycle reason codes (SIM-027)
// ---------------------------------------------------------------------------

/// \brief Why an in-flight action's pursuit ended before completion
/// (SIM-027).
///
/// The closed key on \c ActionInterrupted — the reason rides the event and
/// is stored nowhere else (the \c ObjectiveAbandonReason / plan-reason
/// channel rule). Appended to only. The values name *who ended the
/// pursuit*, not how the action physically stopped: a delegated action's
/// movement keeps running after an interruption (the executor never
/// cancels movement it does not provably own — the ownership-token recipe
/// is SIM-027 proposal §3.8's flagged alternative).
enum class ActionInterruptReason {
  kExplicit,      ///< A caller stopped it through \c interruptAction (the
                  ///< executor's one caller-facing control; the
                  ///< `ActionInterruptionPolicy` was honoured first).
  kPlanInterrupted, ///< The plan was interrupted while the action ran and
                  ///< the action is interruptible (uninterruptible actions
                  ///< run to completion — SIM-024 D6).
  kPlanReplaced,  ///< The plan the step belonged to was replaced (a
                  ///< `PlanReplanned` was observed); the pursuit this
                  ///< action served is gone.
  kCancelled,     ///< The action's movement was taken over externally (a
                  ///< newer `startMovement` superseded it — today still the
                  ///< order channel's). The plan is **not** at fault; the
                  ///< superseding caller composes the plan-level response.
  kObjectiveEnded, ///< The objective ended (or the owner died) while the
                  ///< action ran: the holding is invisible, the record
                  ///< clears through the reasoned path — no silent sweep.
};

/// \brief Why an action could not run or did not succeed (SIM-027).
///
/// The closed key on \c ActionFailed — the failure signal that bridges to
/// \c PlanFailureReason::kExecutionFailed (SIM-026's \c failPlan input;
/// the persistence differential runs there). Appended to only. Delegated
/// movement's own sub-reason (\c MovementInterruptReason) rides the
/// movement event, published before this one — diagnostics read both, no
/// string parsing, ever.
enum class ActionFailureReason {
  kPreconditionFailed, ///< A declared precondition did not hold against
                       ///< **authoritative** state at start (or the step's
                       ///< action/door could not be resolved — fail-closed).
  kNoRoute,            ///< A delegated kind's route query found no route
                       ///< under the live door state (including an endpoint
                       ///< that no longer resolves).
  kDoorTransitionRejected, ///< The kind's start succeeded but its
                       ///< completion-time validated transition was
                       ///< rejected (the broken-door edge: the precondition
                       ///< held at start — a broken door is passable — but
                       ///< `Environment`'s `kOpen → kClosed` close
                       ///< transition refuses it).
  kMovementInterrupted, ///< The action's delegated movement ended in
                       ///< give-up (`kNoRoute`/`kPathInvalid`): the step's
                       ///< goal is unreachable and the sequence broke.
  kTargetUnavailable,   ///< A timed kind's completion-time re-check found
                        ///< its target gone (left the room, destroyed, or
                        ///< otherwise not resolvable): the world moved under
                        ///< the swing (SIM-044 D8 — the
                        ///< \c kDoorTransitionRejected precedent for a
                        ///< completion-time rejection).
};

// ---------------------------------------------------------------------------
// Interruption policy and estimates (proposals D5, D6)
// ---------------------------------------------------------------------------

/// \brief Whether an action may be abandoned mid-execution.
///
/// Two provisional values (the \c ObjectivePersistence precedent): the
/// door operations are **committed once begun** (D6 — a half-opened door
/// is an incoherent state and SIM-027's executor stays simple); the rest
/// are interruptible. Gameplay values, flagged for review; append-only if
/// SIM-033+ ever needs finer interruption semantics.
enum class ActionInterruptionPolicy {
  kInterruptible,   ///< May be abandoned mid-execution (SIM-027).
  kUninterruptible, ///< Committed once begun.
};

/// \brief Interruption policy per action kind, indexed by \c ActionKind.
inline constexpr ActionInterruptionPolicy kActionInterruptionPolicies[] = {
    ActionInterruptionPolicy::kInterruptible,   // kMove
    ActionInterruptionPolicy::kUninterruptible, // kOpenDoor  (D6)
    ActionInterruptionPolicy::kUninterruptible, // kCloseDoor (D6)
    ActionInterruptionPolicy::kInterruptible,   // kWait
    ActionInterruptionPolicy::kInterruptible,   // kFollow
    ActionInterruptionPolicy::kInterruptible,   // kStop
    ActionInterruptionPolicy::kInterruptible,   // kAttack (SIM-044 D1)
    ActionInterruptionPolicy::kInterruptible,   // kHide (SIM-045)
    ActionInterruptionPolicy::kInterruptible};  // kSearch (SIM-045)

static_assert(
    std::size(kActionInterruptionPolicies) == kActionKindCount,
    "every ActionKind must have exactly one entry in "
    "kActionInterruptionPolicies");

/// \brief Duration estimate per action kind, indexed by \c ActionKind.
///
/// **Placeholders** (D5): there are no existing constants to derive them
/// from (doorway-crossing costs are movement-geometry costs, not
/// door-operation durations), and tuning is SIM-025's (plan-cost realism)
/// and later's (gameplay). The move row carries a recorded obligation: a
/// nominal move cost makes plan comparisons degenerate, so SIM-025 must
/// refine it from \c NavigationGraph path cost.
inline constexpr SimDuration kActionDurationEstimates[] = {
    SimDuration{1}, // kMove      — nominal seed; SIM-025 refines from path cost
    SimDuration{1}, // kOpenDoor  — placeholder (D5)
    SimDuration{1}, // kCloseDoor — placeholder (D5)
    SimDuration{1}, // kWait      — placeholder (D5)
    SimDuration{1}, // kFollow    — placeholder (D5)
    SimDuration{0}, // kStop      — instantaneous (cancelMovement is synchronous)
    SimDuration{1}, // kAttack    — placeholder (SIM-044 D1)
    SimDuration{1}, // kHide      — placeholder (SIM-063 tunes)
    SimDuration{1}, // kSearch    — placeholder (SIM-063 tunes)
};

/// \brief Cost estimate per action kind, indexed by \c ActionKind.
///
/// The planner's plan-cost input (SIM-025 sums action costs along a
/// sequence); same placeholder status and same move obligation as
/// \c kActionDurationEstimates.
inline constexpr float kActionCostEstimates[] = {
    1.0f, // kMove      — nominal seed; SIM-025 refines from path cost
    1.0f, // kOpenDoor  — placeholder (D5)
    1.0f, // kCloseDoor — placeholder (D5)
    1.0f, // kWait      — placeholder (D5)
    1.0f, // kFollow    — placeholder (D5)
    0.0f, // kStop      — instantaneous
    1.0f, // kAttack    — placeholder (SIM-044 D1)
    1.0f, // kHide      — placeholder (SIM-063 tunes)
    1.0f, // kSearch    — placeholder (SIM-063 tunes)
};

static_assert(std::size(kActionDurationEstimates) == kActionKindCount,
              "every ActionKind must have exactly one duration estimate");

static_assert(std::size(kActionCostEstimates) == kActionKindCount,
              "every ActionKind must have exactly one cost estimate");

// ---------------------------------------------------------------------------
// The definition
// ---------------------------------------------------------------------------

/// \brief The immutable, reusable description of one action kind.
///
/// A plain aggregate value (the \c ObjectiveDefinition precedent): copyable,
/// no identity of its own (the registry's \c ActionId is the identity), no
/// behaviour, no \c WorldState. It carries exactly what the ticket lists on
/// the definition side — kind, duration/cost estimates, interruption
/// policy; preconditions and effects are the kind-keyed tables above (the
/// SIM-017 "target requirements ship as a table, not a field" precedent:
/// M2's facts are per-kind constants, and definition-carried lists would be
/// two sources of truth). Resource requirements are **not a field** (D7):
/// they are predicate preconditions, arriving with the first resource
/// consumer (SIM-032/052).
///
/// The member initialisers only make value-initialisation well-formed;
/// \c installBuiltinActions fills the fields from the indexed tables — the
/// single place builtin values are spelled. Value-initialised
/// \c ActionDefinition{} yields a seemingly valid \c kMove (the enum's zero
/// value is a real kind): there is no invalid state at the type level — the
/// registry's \c add is the gate, not the type (the objective.hpp note
/// verbatim).
struct ActionDefinition {
  ActionKind kind;                          ///< The operation kind.
  SimDuration estimatedDuration = SimDuration::zero(); ///< Estimate only.
  float estimatedCost = 0.0f;               ///< Estimate only.
  ActionInterruptionPolicy interruptionPolicy =
      ActionInterruptionPolicy::kInterruptible;
};

static_assert(std::is_trivially_copyable_v<ActionDefinition>,
              "ActionDefinition must be a plain value: the registry stores "
              "it and runtime drift must be impossible");

static_assert(std::is_aggregate_v<ActionDefinition>,
              "ActionDefinition must be a pure aggregate: every field is "
              "data, supplied (or defaulted) by the creator — no "
              "constructor, no behaviour");

// ---------------------------------------------------------------------------
// The registry
// ---------------------------------------------------------------------------

/// \brief Store of action definitions; issues \c ActionIds.
///
/// The \c AgentCatalog shape at one definition type (SIM-010): immutable
/// once added (the store only grows), held in a \c std::map keyed by issued
/// id (ascending issuance, ordered iteration — determinism), ids from 1
/// (0 is never issued, keeping ids unambiguous in diagnostics) and never
/// the invalid sentinel. The registry is **not** an entt store and never
/// touches \c EntityRegistry: action definitions are data, not entities
/// (SIM-002 scope rule).
///
/// No variant alternative (the catalog hedges for SIM-039's
/// \c ThreatDefinition; a second action-definition *type* does not exist
/// and would be the moment to mirror that hedge). \c definitions() is the
/// planner's discovery surface the ticket asks for: total, id-ordered,
/// allocation-free.
class ActionRegistry {
public:
  /// \brief Construct an empty registry: no definitions.
  ActionRegistry() = default;

  /// \brief Append a definition and issue its identity.
  ///
  /// The definition is moved into the registry; the caller keeps no
  /// reference to it. Issued ids start at 1 and never take the invalid
  /// sentinel (the \c AgentCatalog::add guards verbatim).
  ///
  /// \param out receives the issued id on success.
  /// \return \c Status::kOk and a valid \c out, or \c Status::kFailure with
  ///   no state change if the id space is exhausted (practically
  ///   unreachable; keeps the invalid sentinel unallocatable for every
  ///   input).
  Status add(ActionDefinition def, ActionId &out) {
    if (nextId_ >= ActionId::kInvalidRaw) {
      return Status::kFailure;
    }
    const ActionId id(nextId_);
    defs_.emplace(id, def);
    out = id;
    ++nextId_;
    return Status::kOk;
  }

  /// \brief The definition for \c id, or \c nullptr if the id is unknown.
  const ActionDefinition *get(ActionId id) const noexcept {
    const auto it = defs_.find(id);
    if (it == defs_.end()) {
      return nullptr;
    }
    return &it->second;
  }

  /// \brief True iff \c id resolves to a stored definition.
  bool has(ActionId id) const noexcept { return defs_.find(id) != defs_.end(); }

  /// \brief Number of stored definitions.
  std::size_t definitionCount() const noexcept { return defs_.size(); }

  /// \brief All definitions, in id order — the deterministic discovery
  /// surface.
  ///
  /// The planner (SIM-025) enumerates this to search the capability set;
  /// diagnostics (SIM-029) read it for records. Ordered map: iteration is
  /// ascending by issued id, never create/destroy-dependent.
  const std::map<ActionId, ActionDefinition> &definitions() const noexcept {
    return defs_;
  }

private:
  /// Definitions keyed by issued id. Ordered map: deterministic iteration
  /// in id order (the AgentCatalog rationale verbatim).
  std::map<ActionId, ActionDefinition> defs_;

  /// Next id to issue. Starts at 1 (0 is never issued, keeping ids
  /// unambiguous in diagnostics) and stops short of the invalid sentinel.
  std::uint64_t nextId_ = 1;
};

/// \brief Register the engine-builtin actions.
///
/// Registers **every \c ActionKind exactly once, in declaration order** —
/// the builtin nine today (move=1, openDoor=2, closeDoor=3, wait=4,
/// follow=5, stop=6, attack=7, hide=8, search=9 — SIM-045 appends the
/// concealment pair); a kind added to the enum is builtin by being added,
/// and the table completeness asserts guarantee its declarations exist.
/// Estimates and policy are read from the indexed tables — the single
/// place builtin values are spelled.
///
/// \par Install once per registry
/// Caller discipline, documented, not policed (the \c
/// installSimulationSystems posture): \c WorldState's constructor installs
/// once; a second install on the same registry would duplicate every kind
/// under new ids. The registry starts empty, so the world's constructor is
/// the canonical caller — there is no ordering precondition to remember
/// (contrast \c installKnowledge's once-before-first-resolve rule, which
/// exists because bus subscriptions must precede resolution; ids issued in
/// construction order are inherently ordered).
///
/// Does not throw and has no failure mode: \c add's only failure is id
/// exhaustion (~2^64 additions away), unreachable for this caller.
inline void installBuiltinActions(ActionRegistry &registry) {
  for (ActionKind kind : kAllActionKinds) {
    const std::size_t i = static_cast<std::size_t>(kind);
    ActionDefinition def;
    def.kind = kind;
    def.estimatedDuration = kActionDurationEstimates[i];
    def.estimatedCost = kActionCostEstimates[i];
    def.interruptionPolicy = kActionInterruptionPolicies[i];
    ActionId id;
    static_cast<void>(registry.add(def, id));
  }
}

} // namespace barricade