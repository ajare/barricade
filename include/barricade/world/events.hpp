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
#include "barricade/world/action.hpp"
#include "barricade/world/communication.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"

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

/// \brief An agent changed position (SIM-012; SIM-043 widened the payload
/// to the agent domain — threats move through the same system). The struct
/// name keeps its SIM-012 spelling: recorded naming debt — the rename lands
/// with the first threat-facing display surface (SIM-040's deferral
/// precedent).
struct CharacterMoved {
  AgentId character; ///< Who moved (any agent kind).
  Vec2 from;             ///< Position before the move.
  Vec2 to;               ///< Position after the move.
};

/// \brief An agent entered a room (SIM-012; payload widened in SIM-043 —
/// the struct name is the same recorded naming debt as \c CharacterMoved).
///
/// Rooms are environment data, not entities (SIM-002 scope rule); \c RoomId
/// is the room's identity type and nothing more.
struct CharacterEnteredRoom {
  AgentId character; ///< Who entered (any agent kind).
  RoomId room;           ///< The room entered.
};

/// \brief An action began (SIM-027 publishes it: the executor commits the
/// in-flight record and publishes — after state is populated, so a
/// delivered event always describes a made record).
struct ActionStarted {
  ActionId action;   ///< The action that started.
  AgentId actor;     ///< Who started it.
};

/// \brief An action completed (SIM-027 publishes it: the record cleared,
/// the step consumed through \c PlanManager::advanceStep).
struct ActionCompleted {
  ActionId action;   ///< The action that completed.
  AgentId actor;     ///< Who completed it.
};

/// \brief An action's pursuit ended before completion (SIM-027).
///
/// The reason rides this event and is stored nowhere else (the closed-key
/// channel rule); \c ActionInterruptReason names *who ended the pursuit*.
/// A delegated action's movement keeps running after this — the executor
/// never cancels movement it does not provably own.
struct ActionInterrupted {
  ActionId action;               ///< The action that was interrupted.
  AgentId actor;                 ///< Who ran it.
  ActionInterruptReason reason;  ///< Why the pursuit ended.
};

/// \brief An action could not run or did not succeed (SIM-027).
///
/// The failure signal that bridges to \c PlanFailureReason::kExecutionFailed
/// (the executor calls \c PlanManager::failPlan after publishing this —
/// cause before effect). \c ActionFailureReason is the closed key; a
/// delegated movement's own sub-reason rides the \c MovementInterrupted
/// event published before this one.
struct ActionFailed {
  ActionId action;              ///< The action that failed.
  AgentId actor;                ///< Who ran it.
  ActionFailureReason reason;   ///< Why it failed.
};

/// \brief A threat detected a character.
///
/// The recognition channel (SIM-040 D8): \c updatePerception publishes it
/// beside the \c ObservationMade of every detection whose observer resolves
/// through \c ThreatState and whose target through \c CharacterState — the
/// kind checks are the payload's proof for the \c EntityId downcasts (only
/// upcasts exist). Cadence: every detection, every step (repeated sightings
/// re-emit; the fear model's "producers falling silent" semantics, SIM-033
/// Q3). The fear wiring landed with SIM-107 (SIM-046 Q5-A's ruling, closing
/// SIM-040 D9's deferral): \c installFearProducers routes this event
/// through \c accumulateFear on the spotted character — the \c observer —
/// at the ruled magnitude (\c kThreatDetectedFearSignal).
struct ThreatDetected {
  ThreatId threat;   ///< The threat doing the detecting.
  CharacterId observer; ///< The character that was spotted.
};

/// \brief An agent completed its movement (SIM-012; payload widened to the
/// agent domain in SIM-043).
struct MovementCompleted {
  AgentId character; ///< Who arrived (any agent kind).
  RoomId destination;    ///< The room reached (payload snapshot).
};

/// \brief An agent's movement ended before arrival (SIM-012; payload
/// widened in SIM-043).
struct MovementInterrupted {
  AgentId character;          ///< Who stopped (any agent kind).
  MovementInterruptReason reason; ///< Why (movement.hpp).
};

/// \brief An agent's movement re-planned its route mid-execution
/// (SIM-012, R3; payload widened in SIM-043). The movement **continues**:
/// the original route became infeasible and a new route to the same
/// destination is now executing.
struct MovementReplanned {
  AgentId character; ///< Who re-planned (any agent kind).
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
/// kUnreachable and \c kSlotsFull — never for \c kInvalidCharacter (the
/// issuing caller holds the invalid token anyway) and never for the
/// successes. (\c kRouteRejected has had no order-path producer since
/// SIM-028 — the order path commits intentions, never routes; geometry
/// failures surface at execution.)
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
  AgentId owner;          ///< Whose objective it is (SIM-042: any agent).
};

/// \brief An objective was suspended (SIM-018).
///
/// The interruption half of the lifecycle: every tracked field of the
/// instance survives suspension intact — this event records that it
/// was set aside, never that it was diminished.
struct ObjectiveSuspended {
  ObjectiveId objective; ///< The objective that was suspended.
  AgentId owner;          ///< Whose objective it is (SIM-042: any agent).
};

/// \brief An objective was resumed (SIM-018).
struct ObjectiveResumed {
  ObjectiveId objective; ///< The objective that was resumed.
  AgentId owner;          ///< Whose objective it is (SIM-042: any agent).
};

/// \brief An objective was completed (SIM-018).
struct ObjectiveCompleted {
  ObjectiveId objective; ///< The objective that was completed.
  AgentId owner;          ///< Whose objective it is (SIM-042: any agent).
};

/// \brief An objective was abandoned (SIM-018).
///
/// The one terminal event type for every non-achievement ending:
/// explicit cancellation, invalidation (the composed
/// checkObjectiveValidity → abandon path), replacement (SIM-019's
/// appended \c kSuperseded), and plan failure (SIM-026's appended
/// \c kPlanFailed — the persistence differential of a \c kTransient
/// objective whose plan failed; the \c PlanFailed event, published
/// before this one, carries the plan-layer cause). Invalidation is
/// deliberately **not** a separate event: it is not a transition, and
/// what the world needs recorded is the ending.
struct ObjectiveAbandoned {
  ObjectiveId objective;         ///< The objective that was abandoned.
  AgentId owner;                 ///< Whose objective (SIM-042: any agent).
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

/// \brief A plan was engaged for an objective (SIM-026).
///
/// Published by \c PlanManager::engage after the managed plan is stored,
/// so a delivered event always describes a made plan — the plan-layer
/// counterpart of \c ObjectiveStarted. A replacement engagement publishes
/// \c PlanReplanned (the discarded plan's record) **before** this one; an
/// empty plan's engagement is followed by \c PlanCompleted (SIM-026 D10).
/// The \c objective/\c agent pair routes handlers per-agent without a
/// lookup (the \c ActionStarted shape).
struct PlanEngaged {
  ObjectiveId objective; ///< The objective the plan was planned for.
  AgentId agent;         ///< Whose plan it is (the objective's owner).
};

/// \brief A plan was interrupted (SIM-026).
///
/// The plan and its current action index are preserved intact —
/// interruption sets the plan aside, it does not diminish it — and the
/// objective is **untouched**: no operation other than the persistence
/// differential at plan failure bridges plan state to objective status
/// (SIM-026 D9). The reason rides the event and is stored nowhere else.
struct PlanInterrupted {
  ObjectiveId objective;       ///< The objective whose plan was interrupted.
  AgentId agent;               ///< Whose plan it is.
  PlanInterruptReason reason;  ///< Why (plan.hpp).
};

/// \brief An interrupted plan was resumed (SIM-026).
///
/// The mirror of \c PlanInterrupted; \c currentStep is **not** reset —
/// resumption continues the sequence where it stopped. Mechanical per
/// SIM-018's composed posture: resumption never re-checks validity, and
/// the caller composes \c checkPlanValidity around its own resume policy.
struct PlanResumed {
  ObjectiveId objective; ///< The objective whose plan was resumed.
  AgentId agent;         ///< Whose plan it is.
};

/// \brief A plan was completed (SIM-026).
///
/// Two doors, one record: the explicit completion report (\c
/// PlanManager::completePlan — the executor's judgement, SIM-018's rule
/// honoured) and the sequence's own end (\c advanceStep consuming the
/// last step). An empty plan's engagement completes at once (SIM-026
/// D10). Plan completion is a **plan fact**: reporting the *objective's*
/// completion (\c ObjectiveCompleted) is the caller's composed report,
/// never automatic.
struct PlanCompleted {
  ObjectiveId objective; ///< The objective whose plan completed.
  AgentId agent;         ///< Whose plan it is.
};

/// \brief A plan failed (SIM-026).
///
/// The plan-failure signal (SIM-026 D9): published when \c failPlan moves
/// the plan to \c kFailed — directly (the executor's \c
/// PlanFailureReason::kExecutionFailed) or replan-mapped (the planner's
/// no-plan / invalid-context results, with the planner's sub-reason
/// riding the payload — SIM-025's structured-diagnostics posture, no
/// string parsing). The sub-reason fields are meaningful per
/// \c PlanFailureReason: \c noPlan iff \c kPlannerNoPlan, \c invalid
/// iff \c kPlannerInvalidContext; \c kExecutionFailed carries neither
/// (SIM-027's own diagnostics are its records).
///
/// The persistence differential follows this event: a \c kTransient
/// objective is then abandoned (\c ObjectiveAbandoned with \c
/// kPlanFailed, published **after** this one — cause before effect)
/// and its plan discarded; a \c kPersistent objective is untouched and
/// the plan sits failed, reconsiderable by replanning. A failed plan has
/// not abandoned anything by itself.
struct PlanFailed {
  ObjectiveId objective;           ///< The objective whose plan failed.
  AgentId agent;                   ///< Whose plan it is.
  PlanFailureReason reason;        ///< Why (plan.hpp).
  NoPlanReason noPlan;             ///< Planner's reason, meaningful iff
                                   ///< \c kPlannerNoPlan (plan.hpp).
  InvalidContextReason invalidContext; ///< Planner's reason, meaningful
                                       ///< iff \c kPlannerInvalidContext.
};

/// \brief A plan was replaced by a fresh one for the same objective
/// (SIM-026).
///
/// Records the discard half of every replacement — published **before**
/// the \c PlanEngaged of the fresh plan, whether the replacement came
/// from \c PlanManager::replan or from a bare \c engage over an existing
/// plan, so no replacement goes unrecorded (SIM-026 D8: every discard is
/// a decision, and decisions are recorded). The discarded plan's state
/// and index are gone with it; its history lives in the event stream
/// around this record.
struct PlanReplanned {
  ObjectiveId objective; ///< The objective whose plan was replaced.
  AgentId agent;         ///< Whose plan it is.
};

/// \brief An agent's physical condition changed (SIM-032; SIM-043 Q1-A
/// widened the mutation path to threats — the payload was always
/// \c EntityId).
///
/// Published by the mutation path (\c applyConditionDelta) — one per delta
/// that actually moved a value; a delta clamped at a boundary the agent
/// already sits at publishes nothing (the event's name is a promise that
/// something changed). The payload is cause-agnostic: an action's exertion,
/// an attack's damage (SIM-044) and a scenario author's adjustment are
/// indistinguishable here — the producer knows, and diagnostics read the
/// stream. \c before/\c after are the in-range values straddling the
/// change (post-clamp).
struct PhysicalConditionChanged {
  EntityId agent;              ///< Whose condition changed.
  PhysicalDimension dimension; ///< Which axis moved.
  ConditionValue before;       ///< The value pre-delta.
  ConditionValue after;        ///< The value post-delta.
};

/// \brief An agent's psychology moved (SIM-033).
///
/// Published by \c applyPsychologyDelta — the only write path — only when
/// the value actually moved (a clamped no-op publishes nothing: the
/// event's name is a promise that something changed). The payload is
/// cause-agnostic: recovery (\c updateFear), an accumulation
/// (\c accumulateFear), a scenario author's adjustment and (SIM-034/044)
/// group influence or attack damage are indistinguishable here — the
/// producer knows, and diagnostics read the stream. \c before/\c after are
/// the in-range values straddling the change (post-clamp).
struct PsychologyChanged {
  EntityId agent;               ///< Whose psychology changed.
  PsychologyDimension dimension; ///< Which axis moved.
  PsychologyValue before;       ///< The value pre-delta.
  PsychologyValue after;        ///< The value post-delta.
};

/// \brief An agent's relationship toward another agent moved (SIM-035).
///
/// Published by \c applyRelationshipDelta — the only write path — only
/// when the value actually moved (a clamped no-op publishes nothing: the
/// event's name is a promise that something changed). The payload is
/// cause-agnostic: a scenario author's adjustment, (SIM-044) attack-driven
/// hostility and (SIM-049) cooperation-driven trust are indistinguishable
/// here — the producer knows, and diagnostics read the stream. \c before/
/// \c after are the in-range values straddling the change (post-clamp);
/// \c holder is the agent whose map moved (the one feeling), \c target the
/// agent the feeling is directed at.
struct RelationshipChanged {
  EntityId holder;              ///< Whose map moved — the agent feeling.
  EntityId target;              ///< Toward whom the feeling is directed.
  RelationshipDimension dimension; ///< Which axis moved.
  RelationshipValue before;     ///< The value pre-delta.
  RelationshipValue after;      ///< The value post-delta.
};

/// \brief An attack resolved (SIM-044) — the attack's own record.
///
/// Published by the executor's resolution block at a \c kAttack completion,
/// after the resolution's writes (damage, the producers, the retreat record)
/// and before \c ActionCompleted (the door precedent: the world change
/// precedes the lifecycle event). A **miss** publishes too (\c hit false,
/// \c damage 0 — the attack resolved). The outcome: \c hit (the seeded hit
/// check's result) and \c damage (the resolved magnitude, ≥ 0, pre-clamp —
/// the actual health movement rides \c PhysicalConditionChanged, the
/// authoritative record). The cause: a failure rides \c ActionFailed's
/// closed key (the resolution never reaches this event when it fails); the
/// success intent is reconstructable via the plan/objective chain. The
/// payload is \c AgentId-domain (the executor's domain — a threat attacks
/// and a character is attacked by generation; the concrete kinds are
/// recoverable through \c findThreat/\c findCharacter, the upcast doctrine).
struct AttackResolved {
  AgentId attacker;   ///< Who attacked (any agent kind; threat by generation).
  AgentId target;     ///< Who was attacked (character by generation).
  bool hit;           ///< The seeded hit check's result.
  ConditionValue damage; ///< The resolved damage magnitude (≥ 0, pre-clamp).
};

/// \brief Why a search resolved the way it did (SIM-045).
///
/// The closed key on \c SearchResolved — the reason rides the event and
/// is stored nowhere else (the \c AttackResolved / closed-key channel
/// rule). Appended to only.
enum class SearchOutcomeReason {
  kFound,      ///< The seeded contest succeeded: a concealed contender
               ///< shared the searcher's room and is now revealed (cover
               ///< blown — \c ConcealmentState.hidden cleared). The
               ///< \c ObservationMade of the find rode out beside the
               ///< resolution (the one observation channel).
  kNoConcealed, ///< No concealed contender existed in the searcher's room
               ///< at resolution time (including an unresolvable
               ///< searcher): **no draw was made** — a stream's draws
               ///< depend on the draw count (SIM-006), so the contest
               ///< draws only when there is someone to contest — and
               ///< \c target carries the invalid AgentId marker.
  kMissed,     ///< A concealed contender existed but the seeded contest
               ///< missed: the contender stays hidden; \c target is the
               ///< contested agent.
};

/// \brief A search resolved (SIM-045) — the search's own record.
///
/// The \c AttackResolved template: published by the executor's resolution
/// block at a \c kSearch completion, after the resolution's writes (the
/// reveal on a found contender) and before \c ActionCompleted (the door
/// precedent: the world change precedes the lifecycle event). **Every
/// outcome publishes** — a miss and an empty room publish too (the search
/// resolved; \c outcome says how). \c found mirrors \c (outcome ==
/// kFound) for the readers that want the bool alone. \c target is the
/// contested agent — the **invalid AgentId marker** (the default-
/// constructed \c AgentId, \c invalidId&lt;AgentId&gt;()) when \c outcome
/// is \c kNoConcealed (no contender was contested). The payload is
/// \c AgentId-domain (the executor's domain — the upcast doctrine; the
/// concrete kinds are recoverable through \c findCharacter/\c findThreat,
/// the upcast doctrine's recovery path).
struct SearchResolved {
  AgentId searcher; ///< Who looked (any agent kind).
  AgentId target;   ///< The contested agent (invalid when kNoConcealed).
  bool found;       ///< The seeded contest's result (outcome == kFound).
  SearchOutcomeReason outcome; ///< How the search resolved.
};

/// \brief A request was published (SIM-047).
///
/// The request channel's publication event: the sender-side record of a
/// \c RequestProposal entering the world's pending store, broadcast to the
/// nearby (owner ruling Q2 — the receiver set is resolved at collection
/// time, not frozen here; the nearby agents are whoever shares the
/// requester's room when collection reads the proposal). Published once
/// per proposal — the pending store's requester dedup is what keeps an
/// injured sender from re-publishing every turn (D7). The consideration
/// side publishes nothing of its own: acceptance/refusal ride SIM-023's
/// selection-decision event (D11).
struct RequestProposed {
  EntityId requester; ///< Who published the request.
  RequestKind kind{}; ///< What it asks for.
  SimTimePoint time{}; ///< When (the world clock at publication).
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
template <> inline constexpr bool kIsAnyEventAlternative<ActionInterrupted> = true;
template <> inline constexpr bool kIsAnyEventAlternative<ActionFailed> = true;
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
template <> inline constexpr bool kIsAnyEventAlternative<PlanEngaged> = true;
template <> inline constexpr bool kIsAnyEventAlternative<PlanInterrupted> = true;
template <> inline constexpr bool kIsAnyEventAlternative<PlanResumed> = true;
template <> inline constexpr bool kIsAnyEventAlternative<PlanCompleted> = true;
template <> inline constexpr bool kIsAnyEventAlternative<PlanFailed> = true;
template <> inline constexpr bool kIsAnyEventAlternative<PlanReplanned> = true;
template <> inline constexpr bool
kIsAnyEventAlternative<PhysicalConditionChanged> = true;
template <> inline constexpr bool kIsAnyEventAlternative<PsychologyChanged> =
    true;
template <> inline constexpr bool kIsAnyEventAlternative<RelationshipChanged> =
    true;
template <> inline constexpr bool kIsAnyEventAlternative<AttackResolved> =
    true;
template <> inline constexpr bool kIsAnyEventAlternative<SearchResolved> =
    true;
template <> inline constexpr bool kIsAnyEventAlternative<RequestProposed> =
    true;

/// \brief The closed union of all event types.
///
/// The event queue is homogeneous in this type; handlers receive the
/// concrete payload via \c std::get_if inside the bus's dispatch wrappers.
using AnyEvent = std::variant<EntityCreated, EntityDestroyed, CharacterMoved,
                              CharacterEnteredRoom, ActionStarted,
                              ActionCompleted, ActionInterrupted, ActionFailed,
                              ThreatDetected,
                              MovementCompleted, MovementInterrupted,
                              MovementReplanned, ObservationMade,
                              OrderRejected, ObjectiveStarted,
                              ObjectiveSuspended, ObjectiveResumed,
                              ObjectiveCompleted, ObjectiveAbandoned,
                              ObjectiveSelected, PlanEngaged,
                              PlanInterrupted, PlanResumed, PlanCompleted,
                              PlanFailed, PlanReplanned,
                              PhysicalConditionChanged, PsychologyChanged,
                              RelationshipChanged, AttackResolved,
                              SearchResolved, RequestProposed>;

} // namespace barricade