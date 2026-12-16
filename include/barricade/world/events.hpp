#pragma once

/// \file
/// \brief The SIM-005 event catalog: payload structs and the \c AnyEvent
/// union.
///
/// \par What this is
/// The complete list of things that can *happen* in the simulation as far
/// the event system is concerned. Each event is a plain payload struct
/// carrying by-value data (identifiers, positions); it holds no behaviour
/// and knows nothing about the bus that queues it or the handlers that
/// receive it. \c AnyEvent is the closed \c std::variant union of all of
/// them — the single type the event queue stores.
///
/// \par Events vs scheduled tasks (the conceptual difference)
/// Events and SIM-004 scheduled tasks are orthogonal mechanisms:
/// - A **scheduled task** answers *"when"*: deferred work with a due time,
///   owned by the code that scheduled it, always run, no payload.
/// - An **event** answers *"what happened"*: a notification carrying data,
///   published by one system and delivered by type to any number of
///   subscribers that the publisher neither knows nor references.
/// See \c event_bus.hpp and docs/systems/event-system.md for the full
/// discussion; the two compose freely (a task may publish events).
///
/// \par Extending the catalog
/// Adding an event type is a deliberate three-place change: define the
/// payload struct, add it to the \c AnyEvent variant **and** to the
/// \c kIsAnyEventAlternative specialisations below. The trait exists so
/// \c EventBus::subscribe/publish reject unknown types with a clear
/// diagnostic at the call site instead of a deep template error; forgetting
/// to update it fails to compile (fail-closed).
///
/// \par Payload semantics
/// Ids inside events are **data, not live tokens**: notably an
/// \c EntityDestroyed payload's id no longer resolves
/// (\c EntityRegistry::valid() is false for it). Handlers must treat every
/// payload field as a snapshot of the moment of publication.

#include "barricade/core/ids.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/perception.hpp"

#include <variant>

namespace barricade {

/// \brief An entity was created (registry-backed: character, threat, object).
struct EntityCreated {
  EntityId entity; ///< The entity that came into existence.
};

/// \brief An entity was destroyed.
///
/// The payload id is a snapshot: it does **not** resolve after the
/// destruction (the registry rejects it), it identifies *what* was
/// destroyed.
struct EntityDestroyed {
  EntityId entity; ///< The entity that ceased to exist.
};

/// \brief A character changed position.
struct CharacterMoved {
  CharacterId character; ///< Who moved.
  Vec2 from;             ///< Position before the move.
  Vec2 to;               ///< Position after the move.
};

/// \brief A character entered a room.
///
/// Rooms are environment data, not entities (SIM-002 scope rule); \c RoomId
/// is the room's identity type and nothing more.
struct CharacterEnteredRoom {
  CharacterId character; ///< Who entered.
  RoomId room;           ///< The room entered.
};

/// \brief An action began (M2 payload; declared from SIM-005 onward).
struct ActionStarted {
  ActionId action; ///< The action that started.
  CharacterId actor; ///< Who started it.
};

/// \brief An action completed (M2 payload; declared from SIM-005 onward).
struct ActionCompleted {
  ActionId action; ///< The action that completed.
  CharacterId actor; ///< Who completed it.
};

/// \brief A threat detected a character.
struct ThreatDetected {
  ThreatId threat;   ///< The threat doing the detecting.
  CharacterId observer; ///< The character that was spotted.
};

/// \brief A character completed its movement (SIM-012).
struct MovementCompleted {
  CharacterId character; ///< Who arrived.
  RoomId destination;    ///< The room reached (payload snapshot).
};

/// \brief A character's movement ended before arrival (SIM-012).
struct MovementInterrupted {
  CharacterId character;          ///< Who stopped.
  MovementInterruptReason reason; ///< Why (movement.hpp).
};

/// \brief A character's movement re-planned its route mid-execution
/// (SIM-012, R3). The movement **continues**: the original route became
/// infeasible and a new route to the same destination is now executing.
struct MovementReplanned {
  CharacterId character; ///< Who re-planned.
  RoomId destination;    ///< The unchanged destination (snapshot).
};

/// \brief An agent's perception detected an entity (SIM-013).
///
/// The payload carries the whole \c Observation record by value — a
/// snapshot: ids, room and position are data frozen at the moment of
/// detection, never live references (the payload semantics above). The
/// system stamps the record before publishing (time, confidence, reason),
/// so a delivered observation is always fully stamped. Perception stores
/// nothing: this event is a notification, and SIM-014's KnowledgeBase is
/// its first durable consumer.
struct ObservationMade {
  Observation observation; ///< The detection record (perception.hpp).
};

/// \brief A player order was rejected (SIM-015).
///
/// The report channel for \c interpretOrder's failures (the ticket's
/// "report unreachable destinations"): the same \c OrderResult value the
/// interpreter returned travels in the payload, so report and return
/// value can never disagree. Fired for \c kInvalidTarget, \c
/// kUnreachable and \c kRouteRejected only — never for \c
/// kInvalidCharacter (the issuing caller holds the invalid token anyway)
/// and never for the successes.
struct OrderRejected {
  CharacterId character; ///< Who was ordered.
  OrderResult reason;    ///< Which failure (orders.hpp).
};

/// \brief An objective started (SIM-018).
///
/// Published by \c startObjective after the instance is fully
/// populated, so a delivered event always describes a made instance.
/// The \c ObjectiveId is the instance's id **as data**: no registry
/// stands behind objective ids yet, so "resolves" is not a meaningful
/// word for it and no consumer may assume one. \c owner rides on every
/// objective payload so handlers can route per-agent without a lookup
/// (the \c ActionStarted{action, actor} shape).
struct ObjectiveStarted {
  ObjectiveId objective; ///< The objective that started.
  CharacterId owner;     ///< Whose objective it is.
};

/// \brief An objective was suspended (SIM-018).
///
/// The interruption half of the lifecycle: every tracked field of the
/// instance survives suspension intact — this event records that it
/// was set aside, never that it was diminished.
struct ObjectiveSuspended {
  ObjectiveId objective; ///< The objective that was suspended.
  CharacterId owner;     ///< Whose objective it is.
};

/// \brief An objective was resumed (SIM-018).
struct ObjectiveResumed {
  ObjectiveId objective; ///< The objective that was resumed.
  CharacterId owner;     ///< Whose objective it is.
};

/// \brief An objective was completed (SIM-018).
struct ObjectiveCompleted {
  ObjectiveId objective; ///< The objective that was completed.
  CharacterId owner;     ///< Whose objective it is.
};

/// \brief An objective was abandoned (SIM-018).
///
/// The one terminal event type for every non-achievement ending:
/// explicit cancellation, invalidation (the composed
/// checkObjectiveValidity → abandon path), replacement (SIM-019's
/// appended \c kSuperseded) and — once SIM-026 appends its reason value
/// — plan failure. Invalidation is deliberately **not** a separate
/// event: it is not a transition, and what the world needs recorded is
/// the ending.
struct ObjectiveAbandoned {
  ObjectiveId objective;         ///< The objective that was abandoned.
  CharacterId owner;             ///< Whose objective it is.
  ObjectiveAbandonReason reason; ///< Why (objective_instance.hpp).
};

/// \brief An objective was selected — the decision's record (SIM-023).
///
/// Published by \c commitSelection exactly once per decision that
/// selects an objective — **retains included** (the ticket's "the reason
/// for switching *or remaining committed*") — after the state change
/// succeeds; \c kNoCandidates and failed commits publish nothing (the
/// manager's rejections publish nothing; a decision that did not happen
/// is not recorded as having happened). This is the *decision-level*
/// record; the \c ObjectiveAbandoned{displaced, kSuperseded} event of a
/// replacement stays the *lifecycle* record of the displaced (SIM-019
/// §5.1's framing, addition rather than amendment).
///
/// The \c objective id is the selected objective's: the incumbent's for
/// a retain, the promoted winner's, or — for a generated commit — the
/// **newly issued** id (issuance happens inside insert/replace, before
/// this publishes). As with every catalog payload, the id is data: no
/// registry stands behind objective ids, and handlers must treat the
/// payload as a snapshot of the moment of publication.
struct ObjectiveSelected {
  ObjectiveId objective;    ///< The selected objective.
  SelectionReason reason;   ///< Why: the decision's reason
                            ///< (objective_selection.hpp).
};

/// \brief True iff \c T is one of the \c AnyEvent alternatives.
///
/// Explicit specialisations per event type (fail-closed: a type without a
/// specialisation is rejected by \c EventBus::subscribe/publish with a
/// clear static_assert at the call site). Keep in sync with \c AnyEvent.
template <typename T>
inline constexpr bool kIsAnyEventAlternative = false;

template <> inline constexpr bool kIsAnyEventAlternative<EntityCreated> = true;
template <> inline constexpr bool kIsAnyEventAlternative<EntityDestroyed> = true;
template <> inline constexpr bool kIsAnyEventAlternative<CharacterMoved> = true;
template <> inline constexpr bool kIsAnyEventAlternative<CharacterEnteredRoom> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ActionStarted> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ActionCompleted> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ThreatDetected> = true;
template <> inline constexpr bool kIsAnyEventAlternative<MovementCompleted> = true;
template <> inline constexpr bool kIsAnyEventAlternative<MovementInterrupted> = true;
template <> inline constexpr bool kIsAnyEventAlternative<MovementReplanned> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ObservationMade> = true;
template <> inline constexpr bool kIsAnyEventAlternative<OrderRejected> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ObjectiveStarted> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ObjectiveSuspended> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ObjectiveResumed> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ObjectiveCompleted> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ObjectiveAbandoned> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ObjectiveSelected> = true;

/// \brief The closed union of all event types.
///
/// The event queue is homogeneous in this type; handlers receive the
/// concrete payload via \c std::get_if inside the bus's dispatch wrappers.
using AnyEvent = std::variant<EntityCreated, EntityDestroyed, CharacterMoved,
                              CharacterEnteredRoom, ActionStarted,
                              ActionCompleted, ThreatDetected,
                              MovementCompleted, MovementInterrupted,
                              MovementReplanned, ObservationMade,
                              OrderRejected, ObjectiveStarted,
                              ObjectiveSuspended, ObjectiveResumed,
                              ObjectiveCompleted, ObjectiveAbandoned,
                              ObjectiveSelected>;

} // namespace barricade