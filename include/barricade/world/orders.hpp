#pragma once

/// \file
/// \brief Player movement orders: the instruction path from player intent
/// to committed intentions (SIM-015; rewired by SIM-028).
///
/// \par What this is
/// The order layer's public surface: the \c PlayerOrder value model (a
/// closed \c std::variant over the order kinds M1 ships), the \c
/// OrderResult outcome vocabulary and the one entry point, \c
/// interpretOrder — the basic \c OrderInterpreter the ticket asks for. An
/// order is a player-intent instruction issued to a character (CONTEXT.md,
/// *Order*): a request for a state of affairs — reaching a room, holding
/// position — never a sequence of low-level steps.
///
/// \par Issue-time commands, pipeline-committed (SIM-028)
/// An order is applied **at issue time, outside the scheduler's update
/// cycle**: \c interpretOrder validates the character and the target, and
/// commits an **objective** — the agent's durable *why* — never a route
/// (SIM-028's rewire: the M1 direct-translation fast path is subsumed by
/// the decision pipeline). \c MoveToRoom creates or modifies a
/// \c kMoveToLocation intention (replace-or-insert, \c kPlayer source);
/// \c StayPut cancels any in-flight movement and suspends the active
/// primary with its plan (the \c kObjectiveSuspended composition);
/// \c Hide (SIM-045) commits a \c kHide intention — replace-or-insert,
/// the \c MoveToRoom treatment — with an idempotent no-op for an
/// already-hidden character. The
/// decision loop (SIM-028) then selects, plans and executes through the
/// M2 chain; routing, planning and movement are the pipeline's, not the
/// order layer's. Reachability is still answered at issue time
/// (\c kUnreachable — the validation-only \c findPath the M1 path kept),
/// and rejections are reported by the \c OrderRejected event. No order
/// component is attached to characters and there is no per-step order
/// system.
///
/// \par The translation boundary
/// The interpreter commits *what* the agent wants; the decision pipeline
/// owns *how* it is pursued. It never produces routes, legs, waypoints or
/// path steps, never writes positions and never starts movement — the two
/// movement operations it performs are both \c cancelMovement (StayPut's
/// hold, and the replace path's immediate supersession, SIM-028 D4), and
/// \c startMovement's initial route selection belongs to the move action
/// (SIM-024's), no longer to the order channel. Validation is
/// validate-first: every failure path mutates no simulation state; the
/// single deliberate side effect of a failure is the queued
/// \c OrderRejected — the ticket's "report unreachable destinations"
/// requirement, not state.
///
/// \par Extensibility
/// \c PlayerOrder is a closed sum: adding an order kind (follow — deferred
/// to the objective layer, SIM-017/024 — investigate, avoid-area) is one
/// new alternative plus one translation case, with no change to existing
/// code. The alternatives are pure value data (a room id, nothing else),
/// which is what maps each kind 1:1 onto a future objective target type.
///
/// \par Determinism
/// One character per call: no iteration over candidate sets, no
/// randomness. The reachability query is findPath's deterministic
/// Dijkstra result; the commit is the manager's fixed check order. The
/// same setup and the same order sequence yield bit-identical holdings,
/// positions and event streams.
///
/// \par Scope boundaries
/// M1: move-to-room and stay only; follow deferred (scoping decision R2 of
/// docs/proposals/sim-015-player-movement-orders.md — it re-enters as an
/// objective type and an action); no order queues, cancellation or
/// re-issue APIs beyond \c StayPut; no player-knowledge modelling (the M1
/// player issues orders directly). See docs/systems/orders.md.

#include "barricade/core/ids.hpp"

#include <variant>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// The order model
// ---------------------------------------------------------------------------

/// \brief Order kind: reach a room.
///
/// The order commits a \c kMoveToLocation intention toward \c room
/// (SIM-028: replace-or-insert into the agent's holdings; the decision
/// pipeline plans and executes the approach). Pure data: the room id is a
/// reference into the blueprint, never a live pointer (the order carries
/// no time, no issuer and no identity — SIM-010's identity rule).
struct MoveToRoom {
  RoomId room; ///< The requested destination room.
};

/// \brief Order kind: hold position.
///
/// Any in-flight movement is cancelled (\c cancelMovement — the character
/// stays at its last validated position); an idle character is a
/// successful no-op. If the agent holds an active primary objective, it
/// is suspended (slot-retaining, no cascade) and its engaged plan is set
/// aside (\c PlanInterruptReason::kObjectiveSuspended — SIM-028 D9); no
/// \c kStay objective is created. Idempotent: a second \c StayPut is
/// again \c kOk.
struct StayPut {};

/// \brief Order kind: conceal the character (SIM-045 D11).
///
/// Player-driven concealment — the ruled character hide trigger (Q5:
/// order only; fear-driven autonomous hiding is SIM-046's). The order
/// commits a \c kHide intention (the acting agent hides **itself** — no
/// target, no position; the \c StayPut{} empty-payload precedent), and
/// the pipeline plans and executes the beat ([kHide], or empty when the
/// character is already hidden). Idempotent: a second \c Hide on an
/// already-hidden character is a successful no-op (\c kAlreadyTrue —
/// the \c MoveToRoom same-room precedent).
struct Hide {};

/// \brief A player order: the closed sum of the order kinds.
///
/// A type-safe variant (the \c AgentCatalog / \c AnyEvent precedent):
/// extending the model is adding an alternative plus its translation in
/// \c interpretOrder — the visit there is fail-closed, so a kind cannot
/// ship without one. M1 shipped move-to-room and stay; SIM-045 appended
/// Hide.
using PlayerOrder = std::variant<MoveToRoom, StayPut, Hide>;

// ---------------------------------------------------------------------------
// The outcome vocabulary
// ---------------------------------------------------------------------------

/// \brief The explicit outcome of \c interpretOrder.
///
/// A closed enum (the \c PathResult precedent — \c Status is deliberately
/// two-valued and the ticket requires invalid and unreachable destinations
/// handled *explicitly*). The first two values are successes; the rest are
/// failures — each a distinct, testable outcome, reported through the
/// \c OrderRejected event except \c kInvalidCharacter (the issuing caller
/// holds the invalid token anyway). The
/// same values travel in the \c OrderRejected event payload, so the report
/// and the return value can never disagree.
enum class OrderResult {
  kOk,               ///< Applied: the intention was committed (inserted
                     ///< or replaced), or the hold was applied.
  kAlreadyTrue,      ///< Success no-op: the ordered condition already
                     ///< holds — a move order to the character's current
                     ///< room. Nothing is touched, including any in-flight
                     ///< movement.
  kInvalidCharacter, ///< The token is invalid, stale, foreign or a live
                     ///< non-character. No event is published (the issuing
                     ///< caller holds the token anyway).
  kInvalidTarget,    ///< The order payload is invalid: the room is not in
                     ///< the blueprint. Reported.
  kUnreachable,      ///< The target is valid but no finite-weight route
                     ///< exists (navigation's \c PathResult::kNoRoute; a
                     ///< defensive \c kInvalidEndpoints also lands here —
                     ///< e.g. an uncompiled environment). Reported. The
                     ///< query is validation-only (SIM-028): no route is
                     ///< committed at issue time.
  kRouteRejected,    ///< Navigation found a route but \c startMovement
                     ///< rejected it (doorway waypoint geometry cannot be
                     ///< placed). Distinct from \c kUnreachable: topology
                     ///< and geometry failures are different facts.
                     ///< **[Retired from the order path by SIM-028: no
                     ///< route is committed at issue time, so no geometry
                     ///< rejection can occur there. The value stays — the
                     ///< vocabulary is append-only — and geometry failures
                     ///< now surface at execution as \c ActionFailed →
                     ///< \c PlanFailed.]** Reported when a producer exists.
  kSlotsFull,        ///< The agent's objective set is full (all three
                     ///< slots occupied) — the manager's insertion
                     ///< rejection mirrored 1:1 (SIM-028 D5). \c
                     ///< kIdExhausted collapses into this value (a
                     ///< different cause, an identical caller response:
                     ///< "this agent cannot take another objective right
                     ///< now"). Reported.
};

/// \brief The explicit priority a player order commits with (SIM-028 D6).
///
/// SIM-022 established the [0,1] priority scale and left player-order
/// priorities to be authored into it; the order path is the author, and
/// this constant is the single place the number is spelled. At the
/// priority weight (0.30), 1.0 versus the generation rule table's 0.5
/// gives a +0.15 total advantage — over SIM-023's 0.05 switch margin — so
/// player intentions win different-type competition decisively (the
/// principal-agent reading: the player's order outranks the agent's
/// self-generated wants). If M3 ever wants agent resistance to orders,
/// this constant is the one place to edit.
inline constexpr float kPlayerOrderPriority = 1.0f;

// ---------------------------------------------------------------------------
// The interpreter
// ---------------------------------------------------------------------------

/// \brief Interpret an order for one character: validate, commit the
/// intention (SIM-028).
///
/// The order interpreter, in one function. Control flow for \c
/// MoveToRoom: the character must exist (fail-safe — \c findCharacter's
/// posture); the room must be in the blueprint (else \c kInvalidTarget);
/// the character's current room answers \c kAlreadyTrue without touching
/// anything when it equals the target; reachability is validated with
/// \c findPath (the route is **not** committed — else \c kUnreachable);
/// then the intention is committed — a same-type primary is replaced
/// (\c replaceObjective, make-before-break; the displaced abandons \c
/// kSuperseded; \c cancelMovement stops the old walk — M1's immediate
/// supersession preserved), otherwise \c insertObjective adds it at
/// \c kPlayerOrderPriority (else \c kSlotsFull). For \c StayPut: \c
/// cancelMovement, then suspend the active primary and set aside its
/// engaged plan (SIM-028 D9); idempotent. For \c Hide (SIM-045): the
/// character's own concealment answers \c kAlreadyTrue without touching
/// anything when it already holds; otherwise a \c kHide intention is
/// committed — a same-type primary is replaced, otherwise \c
/// insertObjective adds it at \c kPlayerOrderPriority (else \c
/// kSlotsFull); no movement is cancelled (the order's goal is the
/// agent's own state, not a new destination).
///
/// Validate-first: every failure path changes no simulation state — no
/// component change, no position write, existing movement untouched
/// (except the replace path's deliberate \c cancelMovement, which follows
/// a successful commit). The only side effect of \c kInvalidTarget,
/// \c kUnreachable or \c kSlotsFull is the queued \c
/// OrderRejected{character, reason} (delivered at the next bus
/// resolution, SIM-005 posture). \c kInvalidCharacter publishes nothing.
///
/// The interpreter never writes positions, never starts movement, never
/// touches doors, never reads or writes knowledge, consumes no randomness
/// and never throws. It is total over every token/order combination:
/// invalid input answers a failure result, never UB.
///
/// \par Issue timing
/// Orders are applied at issue time — typically between scheduler steps,
/// by the driving code. In-step issuance is legal and follows the
/// caller's registration order: an order issued in phase 3 (a scheduled
/// task) is committed before phase 4's decision loop runs, so the
/// intention is selected and planned the same turn (its first action step
/// starts the next turn — the one-turn engage→execute lag, SIM-028 D1);
/// the interpreter does not police this — the canonical system ordering
/// is SIM-016's.
OrderResult interpretOrder(WorldState &world, CharacterId id,
                           const PlayerOrder &order);

} // namespace barricade