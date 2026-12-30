#pragma once

/// \file
/// \brief Movement: executing requested routes over simulation time
/// (SIM-012).
///
/// \par What this is
/// The movement system's public surface: the explicit per-character
/// movement state (\c MovementState, an entt component always present on
/// every character), the request API (\c startMovement / \c cancelMovement
/// / \c findMovement) and the per-step system entry point
/// (\c updateMovement). Movement is the executor, never the chooser: a
/// movement runs an explicit route — a chain of \c NavigationEdge handed
/// over by an action or other authorised operation — and never selects an
/// agent's goal (CONTEXT.md, *Movement*). Its only routing of its own is
/// the reactive re-plan to the **same destination** when the requested
/// route becomes infeasible mid-execution.
///
/// \par The movement model: legs and crossings
/// Navigation answers *which rooms*; SIM-010 fixed *where* an agent is (a
/// world-space \c Vec2, strictly inside its room). Movement connects the
/// two: a route is expanded once, at request time, into a deterministic
/// sequence of **legs** (straight moves inside one room — a polyline of
/// waypoints) separated by **doorway crossings** (discrete room transitions
/// through a door). A crossing consumes its geometric length
/// (2 × \c kDoorwayClearance) from the movement budget while the
/// character's position stays at the exit waypoint, then flips room and
/// position atomically to the entry waypoint: the doorway traversal is
/// instantaneous in position, continuous in time — the strict-interior
/// invariant (every stored position lies strictly inside a room) is never
/// violated.
///
/// \par Doors at crossings
/// At a crossing's resolution instant the door is read live by its
/// compile-time index (O(1), bounds-checked): a \c kClosed door is opened,
/// the character passes and the door is closed again — a door always ends
/// a crossing in the state the crossing found it. A \c kOpen / \c kBroken /
/// \c kDestroyed door is passed untouched. A genuinely blocked crossing
/// (locked or missing door) triggers the re-plan; with no route the agent
/// gives up and stays where it is.
///
/// \par Determinism
/// Legs, crossings and waypoints are computed once at request time in path
/// order; movement consumes no randomness. Per step, moving agents are
/// processed in ascending token order (explicit sort — never entt's
/// create/destroy-dependent iteration order); float arithmetic runs in a
/// fixed order; door transitions happen at resolution instants in token
/// order. The same world setup plus the same operation sequence yields
/// bit-identical positions, state and event sequences.
///
/// \par Behaviour
/// State types are inert data. All entry points are free functions taking
/// \c WorldState& (the SIM-003 access contract); no method runs the
/// simulation, and \c updateMovement is an ordinary \c SimTask the caller
/// registers with the \c Scheduler — the update sequence across systems is
/// SIM-016's.
///
/// \par Scope boundaries
/// Agent-scoped (\c AgentId — SIM-043 completed the widening SIM-012's
/// scope boundary reserved for SIM-039/043): the legs/crossings machinery
/// carries no character-specific data, and the request API takes the agent
/// domain — characters and threats move through one system, one walk, one
/// order rule (global ascending token order, the merge crossing kinds). The
/// position write path is kind-scoped at its one site (a threat writes
/// through \c setThreatLocation, a character through \c setLocation —
/// SIM-039 D7's decision: generalise, not a threat arm). No goal selection,
/// no player-facing door
/// actions, no door events, no sub-room pathfinding. Speed is the baseline
/// \c kDefaultMovementSpeed scaled per agent by agility (SIM-036 — the
/// constant is the neutral baseline, and movement still reads no
/// cross-agent state).
/// See docs/systems/movement.md.

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/time.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/navigation.hpp"

#include <cstddef>
#include <vector>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

/// \brief Default movement speed: metres per second of simulation time.
///
/// The speed seam SIM-030/032 were billed to replace — SIM-036 ships the
/// replacement as \c movementSpeed's neutral baseline: at agility 50 the
/// function returns this constant exactly, so the constant survives as the
/// neutral anchor. Distance per unit time is a single float multiplication
/// in a fixed order — deterministic by construction.
inline constexpr float kDefaultMovementSpeed = 1.0f;

/// \brief How much agility scales movement speed (SIM-036 D9).
///
/// **Gameplay placeholder** (SIM-036 proposal, flagged): the centred
/// multiplier \c (1 + (f − 0.5) × 2 × this) — neutral (50) is \c × 1.0f
/// exactly; agility 100 moves at 1.5 × the baseline, agility 0 at 0.5 ×.
/// One number, isolated here, editable in one place (the SIM-032 Q3
/// precedent). **Evasion is recorded, not built**: no evasion mechanic
/// exists in the simulation today (SIM-045 owns hiding/detection
/// interactions), so agility's second ticket domain has no consumer yet —
/// the first-consumer rule ships the movement half and records the hook
/// (agility as a target-side detection term, or a dodge roll) for the
/// first ticket that lands one.
inline constexpr float kAgilitySpeedWeight = 0.5f;

/// \brief The per-agent movement speed (SIM-036 D9).
///
/// \c kDefaultMovementSpeed × the agility-scaled centred multiplier. The
/// fraction is sanitised through \c attributeFractionNormalised (a
/// hand-supplied non-finite fraction fails closed to the neutral speed,
/// never to an unbounded one). Pure and \c noexcept: no world, no agent —
/// the caller resolves the agent's **own** definition through
/// \c attributeFractionsOf (movement reads no cross-agent state,
/// \c simulation.hpp invariant 5) and consumes the result inside the
/// existing token-ordered per-agent loop, so determinism holds: same
/// world + same operations ⇒ bit-identical positions.
float movementSpeed(float agilityFraction) noexcept;

/// \brief Doorway clearance: the waypoint inset from a door's wall point.
///
/// A door's wall point lies **on** the shared wall; the strict-interior
/// invariant forbids storing a position there. Exit/entry waypoints sit
/// \c kDoorwayClearance metres inside each room from the wall point
/// (candidates \c P ± n·δ, the strictly-interior one winning), and a
/// crossing consumes exactly 2δ of movement budget. Deliberately a named
/// constant, not derived from door width: this is clearance *into the
/// room*, and door width bounds the doorway, not the interior depth.
inline constexpr float kDoorwayClearance = 0.25f;

// ---------------------------------------------------------------------------
// Movement state (entt component)
// ---------------------------------------------------------------------------

/// \brief Why a movement ended before arrival.
enum class MovementInterruptReason {
  kNoRoute,     ///< Genuinely blocked and no available route to the
                ///< destination — the character gives up (R3). Also the
                ///< outcome when a re-plan cannot be built.
  kPathInvalid, ///< The current leg is not physically executable and a
                ///< re-plan cannot help: a leg write would leave the room's
                ///< interior (concave clip) — unchanged geometry reproduces
                ///< the failure deterministically, so there is no re-plan.
  kCancelled,   ///< cancelMovement() was called.
  kSuperseded,  ///< A newer movement request replaced this one.
};

/// \brief One sub-move, wholly inside one room: a polyline of straight
/// segments through its waypoints.
///
/// The first waypoint is the start, the last the end; every waypoint lies
/// strictly inside \c room. M1 always builds exactly two waypoints per leg
/// (start, end); the vector shape is the extension point for future
/// sub-room routing (concave-room interior anchors, door-approach
/// geometry) — no API or struct-shape change lands with it.
struct MovementLeg {
  RoomId room;               ///< The room this leg is inside.
  std::vector<Vec2> waypoints; ///< ≥ 2 points, first = start, last = end,
                               ///< each strictly inside \c room.
};

/// \brief One doorway crossing: the hop between consecutive legs.
///
/// Built from the route's navigation edge (R5): the edge fixes *which*
/// door; the door's live state at the resolution instant decides *how* the
/// crossing goes. The door is referenced by its compile-time index (R6) —
/// O(1), bounds-checked random access into the compiled door list. The
/// index names the exact \c DoorRuntime instance: no scan, no epsilon
/// matching, no first-match ambiguity.
struct DoorCrossing {
  RoomId to;             ///< The room entered after the crossing.
  std::size_t doorIndex; ///< The door's compile-time index — copied from
                         ///< the route edge (R6).
};

/// \brief What \c MovementState::distanceRemaining is counting down.
enum class MovementPhase {
  kLeg,      ///< Walking legs[legIndex]'s polyline (first → last waypoint).
  kCrossing, ///< Paying crossings[legIndex]'s 2δ length (position parked at
             ///< the leg's last waypoint until the crossing resolves).
};

/// \brief Whether a movement plan is active.
enum class MovementStatus {
  kIdle,   ///< Not moving; the plan fields hold no active movement.
  kMoving, ///< A movement plan is active and being consumed.
};

/// \brief Per-agent movement state (SIM-012; agent-scoped since SIM-043).
///
/// Inert data — behaviour lives in \c updateMovement. No identity field
/// (SIM-010 rule: identity is the entity token, never a component field).
/// Always present on every agent (R1): \c spawnCharacter attaches it
/// \c kIdle alongside the \c CharacterState, \c spawnThreat alongside the
/// \c ThreatState (SIM-039), and it is never detached —
/// arrival, interruption and cancellation reset it to \c kIdle and clear
/// the plan fields. \c status is the query: \c kMoving means a plan is
/// active; \c findMovement answers null only for invalid tokens and
/// non-agents.
struct MovementState {
  MovementStatus status = MovementStatus::kIdle; ///< Active plan or not.
  std::vector<RoomId> path; ///< Requested path, [start … destination];
                            ///< empty while idle.
  RoomId destination;       ///< Arrival room (== path.back()); invalid
                            ///< while idle.
  std::vector<MovementLeg> legs; ///< One leg per room before the
                                 ///< destination; empty while idle.
  std::vector<DoorCrossing> crossings; ///< One crossing per leg (same
                                       ///< index); empty while idle.
  Vec2 arrivalPoint;        ///< Final position, strictly inside
                            ///< destination; undefined while idle.
  std::size_t legIndex = 0; ///< Current leg — the "path segment".
  MovementPhase phase = MovementPhase::kLeg; ///< What is being paid for.
  float distanceRemaining = 0.0f; ///< Metres left in the current phase
                                  ///< (leg length, or the crossing's 2δ).
  SimTimePoint lastUpdateAt{};    ///< Last time movement consumed time:
                                  ///< movement consumes exactly the
                                  ///< simulation time that elapsed, whatever
                                  ///< advanced it (scheduler step or direct
                                  ///< advance).
};

// ---------------------------------------------------------------------------
// Controlled operations (system-side behaviour; free functions)
// ---------------------------------------------------------------------------

/// \brief Request movement along an explicit route.
///
/// \param route the chain of navigation edges to follow — exactly what
///   \c Environment::findPath's edge-returning overload outputs. The
///   caller hands over the door choices navigation made (R5); movement
///   validates them but never re-picks. **Initial** route selection is the
///   caller's job (SIM-024's move action — since SIM-028 the order channel
///   no longer commits a route: it commits an objective, and its only
///   movement operation is \c cancelMovement).
///
/// Validate-first: nothing mutates on failure — no events, no component
/// change, the existing movement (if any) untouched. Validation covers:
/// the agent exists (any kind — \c findAgent resolves characters' composed
/// and threats' standalone \c AgentState alike); the route has at least one
/// hop; the destination
/// (\c route.back().to) differs from the agent's current room
/// ("already there" is not a valid movement request); the route is fresh
/// (its first edge is incident to the current room — a stale route is
/// rejected, not repaired); the chain is continuous (every next edge is in
/// the previous room's adjacency, every visited room compiled); and the
/// geometry validates once (each edge's door resolves by index, its exit/
/// entry waypoints and the arrival point are computable and strictly
/// inside their rooms).
///
/// On success: an agent already moving is superseded —
/// \c MovementInterrupted{kSuperseded} is published for the old movement
/// first — then the plan is committed into the (always-present)
/// \c MovementState with \c status = \c kMoving.
///
/// \return \c Status::kOk on success; \c Status::kFailure on any invalid
///   input, with no state change.
Status startMovement(WorldState &world, AgentId id,
                     std::vector<NavigationEdge> route);

/// \brief Cancel an agent's movement, if any.
///
/// A moving agent stops: \c MovementInterrupted{kCancelled} is
/// published and the state resets to \c kIdle; the agent stays at its
/// last validated position. An agent that exists but is not moving is a
/// **successful no-op** (the \c openDoor-on-open-door precedent —
/// idempotent-cancel ergonomics; no event). Fails (no state change) for
/// invalid/foreign tokens and for live non-agent entities.
///
/// Authorised callers beyond the executor's own kStop: the order channel
/// (SIM-028) — \c StayPut's hold, and the replace path's immediate
/// supersession of a prior move order (the objective pipeline's committed
/// walk is then re-routed from the live position by the new plan).
///
/// \return \c Status::kOk on success; \c Status::kFailure otherwise.
Status cancelMovement(WorldState &world, AgentId id);

/// \brief The agent's movement state, or \c nullptr.
///
/// Null for invalid, stale, foreign or garbage tokens (same safety posture
/// as \c findCharacter — never throws, never UB) and for live
/// non-agent entities. Non-null for **every** agent, moving or
/// idle (R1): \c status answers "is it moving?".
const MovementState *findMovement(const WorldState &world,
                                  AgentId id) noexcept;

/// \brief The per-step movement system: the ticket's "MovementSystem".
///
/// A \c SimTask (\c void(WorldState&)) the caller registers with the
/// \c Scheduler; the update sequence across systems is SIM-016's. Per
/// step, every **moving** agent is processed in ascending token order
/// (explicit sort — determinism, D8; SIM-043: characters and threats
/// merge into one sorted walk, so door crossings serialise across kinds):
/// the elapsed simulation time becomes
/// a movement budget (\c kDefaultMovementSpeed × elapsed), a pre-check
/// catches positions that left their leg's room (external relocation,
/// recompile staleness — re-plan, arrive, or give up), and legs and
/// crossings are consumed against the budget — positions written through
/// the kind-scoped write path (a threat via \c setThreatLocation, a
/// character via \c setLocation), doors opened and restored at crossings,
/// arrivals and interruptions published as events.
///
/// A step without time advancement moves nobody and fires nothing. The
/// function publishes (enqueues) but never runs handlers; it is not
/// reentrant, matching the scheduler's documented posture.
void updateMovement(WorldState &world);

} // namespace barricade