#pragma once

/// \file
/// \brief Player movement orders: the first instruction path from player
/// intent to character movement (SIM-015).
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
/// \par Stateless, issue-time commands
/// An order is applied **at issue time, outside the scheduler's update
/// cycle**: \c interpretOrder validates the character and the target,
/// selects the route (\c Environment::findPath's edge overload — the door
/// choices navigation made), and hands it to \c startMovement (or \c
/// cancelMovement, for \c StayPut) in one call. No order component is
/// attached to characters and there is no per-step order system: from the
/// moment an order is accepted, the character is an ordinary moving agent
/// and \c updateMovement (SIM-012) executes the committed plan. Completion
/// is observed through the existing movement events (\c MovementCompleted,
/// \c MovementInterrupted); rejections are reported by the \c OrderRejected
/// event (SIM-015's only catalog addition). Persistent order state and
/// lifecycles belong to SIM-018/019, which replace this translation with
/// objective creation without changing the entry point's shape.
///
/// \par The translation boundary
/// The interpreter chooses *which* route; movement owns *how* it is
/// walked. It never produces legs, waypoints or path steps, never writes
/// positions and never touches doors — movement.hpp documents SIM-015's
/// order interpreter as one of the two authorised callers of
/// \c startMovement's initial route selection (the other: SIM-024's move
/// action). Validation is validate-first: every failure path mutates no
/// simulation state; the single deliberate side effect of a failure is
/// the queued \c OrderRejected — the ticket's "report unreachable
/// destinations" requirement, not state.
///
/// \par Extensibility
/// \c PlayerOrder is a closed sum: adding an order kind (follow — deferred
/// to the objective layer, SIM-017/024 — investigate, avoid-area) is one
/// new alternative plus one translation case, with no change to existing
/// code. The alternatives are pure value data (a room id, nothing else),
/// which is what maps each kind 1:1 onto a future objective target type.
///
/// \par Determinism
/// One character per call, one route per call: no iteration over candidate
/// sets, no randomness. The route is findPath's deterministic Dijkstra
/// result. The same setup and the same order sequence yield bit-identical
/// \c MovementState, positions and event streams.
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
/// The character moves to \c room via the shortest navigation route at
/// issue time. Pure data: the room id is a reference into the blueprint,
/// never a live pointer (the order carries no time, no issuer and no
/// identity — SIM-010's identity rule).
struct MoveToRoom {
  RoomId room; ///< The requested destination room.
};

/// \brief Order kind: hold position.
///
/// Any in-flight movement is cancelled (\c cancelMovement — the character
/// stays at its last validated position); an idle character is a
/// successful no-op. Idempotent: a second \c StayPut is again \c kOk.
struct StayPut {};

/// \brief A player order: the closed sum of M1's order kinds.
///
/// A type-safe variant (the \c AgentCatalog / \c AnyEvent precedent):
/// extending the model is adding an alternative plus its translation in
/// \c interpretOrder — the visit there is fail-closed, so a kind cannot
/// ship without one.
using PlayerOrder = std::variant<MoveToRoom, StayPut>;

// ---------------------------------------------------------------------------
// The outcome vocabulary
// ---------------------------------------------------------------------------

/// \brief The explicit outcome of \c interpretOrder.
///
/// A closed enum (the \c PathResult precedent — \c Status is deliberately
/// two-valued and the ticket requires invalid and unreachable destinations
/// handled *explicitly*). The first two values are successes; the rest are
/// failures with reported reasons, each a distinct, testable outcome. The
/// same values travel in the \c OrderRejected event payload, so the report
/// and the return value can never disagree.
enum class OrderResult {
  kOk,               ///< Applied: movement started, or stay applied.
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
                     ///< e.g. an uncompiled environment). Reported.
  kRouteRejected,    ///< Navigation found a route but \c startMovement
                     ///< rejected it (doorway waypoint geometry cannot be
                     ///< placed). Distinct from \c kUnreachable: topology
                     ///< and geometry failures are different facts.
                     ///< Reported.
};

// ---------------------------------------------------------------------------
// The interpreter
// ---------------------------------------------------------------------------

/// \brief Interpret an order for one character: validate, route, commit.
///
/// The whole M1 order interpreter, in one function. Control flow for
/// \c MoveToRoom: the character must exist (fail-safe — \c findCharacter's
/// posture); the room must be in the blueprint; the character's current
/// room answers \c kAlreadyTrue without touching anything when it equals
/// the target; otherwise \c findPath's edge overload selects the route and
/// \c startMovement commits it (a character already moving is superseded —
/// \c MovementInterrupted{kSuperseded} is published by \c startMovement
/// itself). For \c StayPut: \c cancelMovement, idempotent.
///
/// Validate-first: every failure path changes no simulation state — no
/// component change, no position write, existing movement untouched. The
/// only side effect of \c kInvalidTarget, \c kUnreachable or
/// \c kRouteRejected is the queued \c OrderRejected{character, reason}
/// (delivered at the next bus resolution, SIM-005 posture). \c
/// kInvalidCharacter publishes nothing.
///
/// The interpreter never writes positions, never touches doors, never
/// reads or writes knowledge, consumes no randomness and never throws. It
/// is total over every token/order combination: invalid input answers a
/// failure result, never UB.
///
/// \par Issue timing
/// Orders are applied at issue time — typically between scheduler steps,
/// by the driving code. In-step issuance is legal and follows the
/// caller's registration order (an order issued before \c updateMovement
/// runs in a step can be consumed the same step; after it, not until the
/// next); the interpreter does not police this — the canonical system
/// ordering is SIM-016's.
OrderResult interpretOrder(WorldState &world, CharacterId id,
                           const PlayerOrder &order);

} // namespace barricade