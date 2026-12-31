// SIM-012: Movement implementation — the request API, the plan builder
// (waypoint geometry included), the per-step update loop and the R3
// recovery procedures (replan / give-up). SIM-043 widened the agent domain
// (the request API takes AgentId; the walk merges both kinds in one token
// order; the position write path is kind-scoped). See movement.hpp for the
// model and the guarantees; docs/systems/movement.md for the high-level
// picture.

#include "barricade/world/movement.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/geometry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/concealment.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/sound.hpp"
#include "barricade/world/threat.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <span>
#include <utility>

namespace barricade {
namespace {

// ---------------------------------------------------------------------------
// Geometry helpers (internal; exercised through the public API)
// ---------------------------------------------------------------------------

/// \brief True iff the position lies strictly inside the room's authored
/// ring (the strict-interior invariant; same rule as spawnCharacter and
/// setLocation — character.cpp's isPlaceableIn, duplicated here because
/// it is deliberately a private validation rule of each module).
bool isStrictlyInside(const WorldState &world, RoomId room,
                      const Vec2 &position) noexcept {
  const RoomDefinition *definition = world.blueprint().room(room);
  if (definition == nullptr) {
    return false;
  }
  return pointInPolygon(position, definition->vertices());
}

/// \brief The total length of a waypoint polyline, summed in fixed order.
float polylineLength(const std::vector<Vec2> &waypoints) noexcept {
  float total = 0.0f;
  for (std::size_t i = 0; i + 1 < waypoints.size(); ++i) {
    total += length(waypoints[i + 1] - waypoints[i]);
  }
  return total;
}

/// \brief The point \c d metres along the polyline from its start.
///
/// Walks the segments in order (fixed float order — deterministic); M1
/// legs have exactly one segment. \c d beyond the total length yields the
/// last waypoint; \c d of zero yields the first.
Vec2 pointAtDistance(const std::vector<Vec2> &waypoints, float d) noexcept {
  float remaining = d;
  for (std::size_t i = 0; i + 1 < waypoints.size(); ++i) {
    const Vec2 delta = waypoints[i + 1] - waypoints[i];
    const float segLen = length(delta);
    if (remaining <= segLen) {
      // Fixed float order: start + delta * (remaining / segLen). At
      // remaining == segLen this is the next waypoint within float
      // rounding (a + (b-a)*1.0 can differ from b by 1 ulp). A
      // zero-length segment — a leg whose entry and exit waypoints
      // coincide (a character spawned at a door, or a corridor narrow
      // enough that 2δ fills it) — has no direction: its point is
      // itself. The guard keeps 0/0 from becoming NaN.
      const float t = segLen > 0.0f ? remaining / segLen : 0.0f;
      return waypoints[i] + delta * t;
    }
    remaining -= segLen;
  }
  return waypoints.back();
}

/// \brief True iff two navigation edges name the same edge of the same
/// graph: every field identical. The route a caller hands over comes from
/// the live graph (findPath's edge overload), so bit-identical values are
/// the normal case; a hand-crafted perturbation is not "the same edge".
bool edgeEquals(const NavigationEdge &lhs, const NavigationEdge &rhs) noexcept {
  return lhs.to == rhs.to && lhs.doorRoom == rhs.doorRoom &&
         lhs.doorEdgeIndex == rhs.doorEdgeIndex && lhs.doorT == rhs.doorT &&
         lhs.doorIndex == rhs.doorIndex;
}

/// \brief True iff \c edge is one of \c edges (value membership).
bool containsEdge(std::span<const NavigationEdge> edges,
                  const NavigationEdge &edge) noexcept {
  for (const NavigationEdge &candidate : edges) {
    if (edgeEquals(candidate, edge)) {
      return true;
    }
  }
  return false;
}

/// \brief Compute a door's exit and entry waypoints (proposal §3.6).
///
/// The door point \c P lies on the shared wall (compile's wallT
/// resolution); the unit normal's two ±δ candidates sit one inside each
/// room. Each room takes the candidate strictly inside its authored ring
/// (fixed order: +n first). The rooms lie on opposite sides of their
/// shared wall, so exit and entry are distinct and the crossing length is
/// exactly 2δ. No strictly-interior candidate (a door this close to a
/// corner cannot host leg geometry at this δ) answers false — the caller
/// fails the request (fail-safe).
bool computeDoorWaypoints(const WorldState &world, RoomId fromRoom,
                          RoomId toRoom, const DoorRuntime &door,
                          Vec2 &outExit, Vec2 &outEntry) noexcept {
  const std::vector<WallRuntime> &walls = world.environment().walls();
  if (door.wallIndex >= walls.size()) {
    return false; // Defensive: compile only resolves doors onto real walls.
  }
  const WallRuntime &wall = walls[door.wallIndex];
  const Vec2 wallDelta = wall.end - wall.start;
  const float wallLen = length(wallDelta);
  if (!(wallLen > kGeometryEpsilon)) {
    return false; // Defensive: no degenerate walls exist in a compile.
  }

  // The door point on the shared wall (geometric wallT, SIM-009).
  const Vec2 p = wall.start + wallDelta * door.wallT;

  // The wall's unit normal. Either orientation works: the ± candidates
  // below cover both sides of the wall regardless of which way n points.
  const Vec2 normal(-wallDelta.y / wallLen, wallDelta.x / wallLen);

  const Vec2 candidateA = p + normal * kDoorwayClearance;
  const Vec2 candidateB = p - normal * kDoorwayClearance;

  const RoomDefinition *fromDef = world.blueprint().room(fromRoom);
  const RoomDefinition *toDef = world.blueprint().room(toRoom);
  if (fromDef == nullptr || toDef == nullptr) {
    return false; // Unreachable: the chain validation admitted both rooms.
  }

  const bool aInFrom = pointInPolygon(candidateA, fromDef->vertices());
  const bool bInFrom = pointInPolygon(candidateB, fromDef->vertices());
  const bool aInTo = pointInPolygon(candidateA, toDef->vertices());
  const bool bInTo = pointInPolygon(candidateB, toDef->vertices());

  if (aInFrom) {
    outExit = candidateA;
  } else if (bInFrom) {
    outExit = candidateB;
  } else {
    return false; // No strictly-interior candidate on this side.
  }
  if (aInTo) {
    outEntry = candidateA;
  } else if (bInTo) {
    outEntry = candidateB;
  } else {
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Plan building (shared by startMovement and replan)
// ---------------------------------------------------------------------------

/// \brief Build a movement plan from a route, validating everything once.
///
/// Fills \c out (path, destination, legs, crossings, arrival point, phase
/// counters, \c status = kMoving) — or nothing at all on failure: \c out
/// is only touched on success, so the caller can build into a local and
/// commit atomically. Leg 0 starts at \c startPos (the character's
/// current position); each leg ends at its hop's exit waypoint; each
/// crossing copies its route edge's door index (R5/R6); the arrival point
/// is the last crossing's entry waypoint.
///
/// Validation (all of it, up front — the validate-once rule):
/// - the route has at least one hop and a destination different from
///   \c startRoom (D5: "already there" is not a movement request);
/// - \c startPos is strictly inside \c startRoom (defensive: the
///   invariant holds for every character);
/// - freshness + continuity: every route edge is an edge of the graph —
///   the first incident to \c startRoom, each subsequent one in the
///   previous edge's destination adjacency (a stale or broken route is
///   rejected, not repaired);
/// - geometry: every edge's door resolves by compile-time index (R6),
///   its exit/entry waypoints are computable and strictly inside their
///   rooms, and the arrival point is strictly inside the destination.
bool buildPlan(const WorldState &world, RoomId startRoom,
               const Vec2 &startPos, const std::vector<NavigationEdge> &route,
               MovementState &out) {
  const std::size_t hops = route.size();
  if (hops == 0) {
    return false;
  }
  const RoomId destination = route.back().to;
  if (destination == startRoom) {
    return false;
  }
  if (!isStrictlyInside(world, startRoom, startPos)) {
    return false;
  }

  const NavigationGraph &graph = world.environment().navigation();
  if (!containsEdge(graph.edges(startRoom), route[0])) {
    return false; // Stale route: not incident to the current room.
  }
  for (std::size_t i = 0; i < hops; ++i) {
    if (!graph.hasRoom(route[i].to)) {
      return false; // Unknown room in the route.
    }
    if (i + 1 < hops &&
        !containsEdge(graph.edges(route[i].to), route[i + 1])) {
      return false; // Broken chain.
    }
  }

  std::vector<MovementLeg> legs;
  std::vector<DoorCrossing> crossings;
  legs.reserve(hops);
  crossings.reserve(hops);

  Vec2 legStart = startPos; // Leg 0 starts where the character is.
  for (std::size_t i = 0; i < hops; ++i) {
    const NavigationEdge &edge = route[i];
    const RoomId fromRoom = (i == 0) ? startRoom : route[i - 1].to;

    const DoorRuntime *door =
        world.environment().doorByIndex(edge.doorIndex);
    if (door == nullptr) {
      return false; // Out-of-range index: bounds-checked fail-safe.
    }

    Vec2 exitPoint{};
    Vec2 entryPoint{};
    if (!computeDoorWaypoints(world, fromRoom, edge.to, *door, exitPoint,
                              entryPoint)) {
      return false; // Doorway waypoints cannot be placed at this δ.
    }

    // M1 builds exactly two waypoints per leg (start, end); the polyline
    // shape is R4's extension point for future sub-room routing.
    legs.push_back(MovementLeg{fromRoom, {legStart, exitPoint}});
    crossings.push_back(DoorCrossing{edge.to, edge.doorIndex});
    legStart = entryPoint; // The next leg starts at this crossing's entry.
  }

  // The arrival point is the last crossing's entry waypoint — strictly
  // interior by construction (validated above), so arrival needs no extra
  // geometry.
  std::vector<RoomId> path;
  path.reserve(hops + 1);
  path.push_back(startRoom);
  for (const NavigationEdge &edge : route) {
    path.push_back(edge.to);
  }

  out.path = std::move(path);
  out.destination = destination;
  out.legs = std::move(legs);
  out.crossings = std::move(crossings);
  out.arrivalPoint = legStart;
  out.legIndex = 0;
  out.phase = MovementPhase::kLeg;
  out.distanceRemaining = polylineLength(out.legs.front().waypoints);
  out.status = MovementStatus::kMoving;
  return true;
}

// ---------------------------------------------------------------------------
// State transitions (shared endings)
// ---------------------------------------------------------------------------

/// \brief Reset the state to idle: the plan fields hold no active
/// movement (R1 — the component itself is never detached). Time
/// accounting (lastUpdateAt) is not plan data and is untouched.
void resetToIdle(MovementState &state) noexcept {
  state.status = MovementStatus::kIdle;
  state.path.clear();
  state.destination = invalidId<RoomId>();
  state.legs.clear();
  state.crossings.clear();
  state.arrivalPoint = Vec2{};
  state.legIndex = 0;
  state.phase = MovementPhase::kLeg;
  state.distanceRemaining = 0.0f;
}

/// \brief Arrival: publish the terminal event, reset to idle.
void arrive(WorldState &world, AgentId id, MovementState &state,
            RoomId destination) {
  world.events().publish(MovementCompleted{id, destination});
  resetToIdle(state);
}

/// \brief Interruption (any reason): publish the terminal event, reset to
/// idle. The agent stays at its last validated position.
void interrupt(WorldState &world, AgentId id, MovementState &state,
               MovementInterruptReason reason) {
  world.events().publish(MovementInterrupted{id, reason});
  resetToIdle(state);
}

/// \brief The kind-scoped position write (SIM-043 — SIM-039 D7's decision:
/// generalise, not a threat arm). A threat writes through
/// \c setThreatLocation, a character through \c setLocation — each module
/// keeps its own strict-interior validation as a private rule (the
/// threat.hpp/movement.md precedent). The walk admits only the two kinds,
/// so the dispatch is total over it; an unforeseen kind would fall to
/// \c setLocation and fail fail-closed (its guard rejects it).
Status writeAgentPosition(WorldState &world, AgentId id, RoomId room,
                          const Vec2 &position) {
  // The kind check is findThreat's own component lookup (ThreatState
  // presence); re-tagging the token is the ids.hpp contract's deliberate
  // raw() read, sound here because the lookup — not the tag — decides.
  if (findThreat(world, ThreatId(id.raw())) != nullptr) {
    return setThreatLocation(world, ThreatId(id.raw()), room, position);
  }
  return setLocation(world, CharacterId(id.raw()), room, position);
}

/// \brief The R3 recovery procedure: re-plan to the same destination.
///
/// Triggered by a genuinely blocked crossing (door locked or missing at
/// resolution) or a failed pre-check. The destination is fixed (the goal
/// is never changed — D4 as revised): a fresh findPath from the
/// agent's **current** room to the same destination, validated and
/// built exactly like a fresh request, with execution continuing from the
/// current position (remaining budget included; re-planning consumes no
/// time — lastUpdateAt is untouched).
///
/// \return true when a new plan is committed and the movement continues;
///   false when the movement ended — the goal was reached (arrival) or no
///   route exists / the route cannot be built (give up, kNoRoute).
bool replan(WorldState &world, AgentId id, const AgentState &agent,
            MovementState &state) {
  const RoomId from = agent.room;
  const RoomId destination = state.destination;

  if (from == destination) {
    // Goal reached however the agent got here (external relocation into
    // the destination room).
    arrive(world, id, state, destination);
    return false;
  }

  std::vector<RoomId> routeRooms;
  std::vector<NavigationEdge> route;
  if (world.environment().findPath(from, destination, routeRooms, route) !=
      PathResult::kOk) {
    // No route: the agent gives up and stays where it is (R3).
    interrupt(world, id, state, MovementInterruptReason::kNoRoute);
    return false;
  }

  MovementState plan;
  if (!buildPlan(world, from, agent.position, route, plan)) {
    // The new route cannot be built (geometry fail-safe): give up.
    interrupt(world, id, state, MovementInterruptReason::kNoRoute);
    return false;
  }

  // Commit the new plan. Re-planning consumes no time: lastUpdateAt
  // carries over untouched.
  const SimTimePoint lastUpdateAt = state.lastUpdateAt;
  state = plan;
  state.lastUpdateAt = lastUpdateAt;
  world.events().publish(MovementReplanned{id, destination});
  return true;
}

// ---------------------------------------------------------------------------
// Per-agent step processing
// ---------------------------------------------------------------------------

/// \brief One agent's processing within a single updateMovement step.
///
/// See movement.hpp's updateMovement contract and proposal §3.4 for the
/// loop's shape and the properties it guarantees.
void processAgent(WorldState &world, AgentId id) {
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return; // Unreachable: the token came from the registry this step.
  }
  auto &registry = world.entities().enttRegistry();
  // Agent-scoped (SIM-043): the kind guard is agent-shape — findAgent
  // resolves characters' composed and threats' standalone AgentState
  // alike (the same field both kinds carry).
  const AgentState *agent = findAgent(world, id);
  MovementState *state = registry.try_get<MovementState>(entity);
  if (agent == nullptr || state == nullptr) {
    return; // Not an agent, or the state vanished: nothing to do.
  }
  if (state->status != MovementStatus::kMoving) {
    return; // Idle (or superseded within the step): nothing to consume.
  }

  // Plan-shape guard (fail-safe; unreachable through the public API —
  // every committed plan satisfies these invariants).
  if (state->legs.empty() || state->legIndex >= state->legs.size() ||
      state->crossings.size() != state->legs.size()) {
    interrupt(world, id, *state, MovementInterruptReason::kPathInvalid);
    return;
  }

  // Time accounting (D6): the elapsed simulation time becomes the
  // movement budget, whatever advanced the clock. A zero/negative delta
  // moves nobody and fires nothing; lastUpdateAt is untouched then.
  const SimTimePoint now = world.now();
  const SimDuration elapsed = now - state->lastUpdateAt;
  if (elapsed <= SimDuration::zero()) {
    return;
  }
  state->lastUpdateAt = now;
  // SIM-036 D9: the budget is the agent's own agility-scaled speed ×
  // elapsed. The definition resolves through the centralised resolver
  // (attributeFractionsOf — the agent's OWN definition: movement reads no
  // cross-agent state, simulation.hpp invariant 5); fail-closed to the
  // neutral set means an unresolvable definition moves at exactly the
  // pre-SIM-036 baseline. The multiply happens per agent inside the
  // existing token-ordered loop — determinism by construction.
  const float speed =
      movementSpeed(attributeFractionsOf(world, id)
                        [static_cast<std::size_t>(AttributeKind::kAgility)]);
  float budget = speed * static_cast<float>(elapsed.count());

  // Pre-check (D2 safety net; R3 relocation/recompile trigger): the
  // position must still be strictly inside the current leg's room.
  {
    const MovementLeg &leg = state->legs[state->legIndex];
    if (!isStrictlyInside(world, leg.room, agent->position)) {
      if (agent->room == state->destination) {
        // Goal reached however the agent got here.
        arrive(world, id, *state, state->destination);
        return;
      }
      if (!replan(world, id, *agent, *state)) {
        return; // Ended: gave up (or arrived through the re-plan).
      }
      // New plan committed: fall through into the budget loop with it.
    }
  }

  // Consume the budget through legs and crossings. Every iteration
  // either breaks, returns, or spends budget (or swaps in one finite
  // re-planned plan), so the loop is finite by construction.
  while (budget > 0.0f) {
    if (state->status != MovementStatus::kMoving) {
      break; // A re-plan ended the movement: nothing left to consume.
    }

    if (state->phase == MovementPhase::kLeg) {
      // ---------------------------------------------------------------
      // Leg phase: walk the polyline, writing positions through
      // setLocation only (SIM-010's obligation, discharged).
      // ---------------------------------------------------------------
      const MovementLeg &currentLeg = state->legs[state->legIndex];
      const float legLength = polylineLength(currentLeg.waypoints);
      const float consume = std::min(budget, state->distanceRemaining);
      // The distance already walked is the leg length minus what is
      // left; the walk from the leg start is in fixed float order
      // (deterministic; M1 = one segment).
      const float walked = legLength - state->distanceRemaining;
      const Vec2 next = pointAtDistance(currentLeg.waypoints, walked + consume);
      const Vec2 from = agent->position;
      if (writeAgentPosition(world, id, currentLeg.room, next) != Status::kOk) {
        // The write would leave the room's interior (concave clip, D2).
        // Terminal, NO re-plan: unchanged geometry reproduces the same
        // leg deterministically, so a re-plan could only fail the same
        // way — kPathInvalid is the only honest outcome.
        interrupt(world, id, *state, MovementInterruptReason::kPathInvalid);
        return;
      }
      world.events().publish(CharacterMoved{id, from, next});
      budget -= consume;
      state->distanceRemaining -= consume;
      if (state->distanceRemaining > 0.0f) {
        break; // Leg not finished: the progress carries across steps.
      }
      // Leg finished: enter the crossing phase. The crossing length is
      // paid from the remaining budget (D3); a step that ends mid-
      // doorway keeps the partial payment in distanceRemaining.
      state->phase = MovementPhase::kCrossing;
      state->distanceRemaining = 2.0f * kDoorwayClearance;
      continue;
    }

    // -----------------------------------------------------------------
    // Crossing phase: pay the doorway length, then resolve the hop.
    // -----------------------------------------------------------------
    const DoorCrossing &crossing = state->crossings[state->legIndex];
    const float consume = std::min(budget, state->distanceRemaining);
    budget -= consume;
    state->distanceRemaining -= consume;
    if (state->distanceRemaining > 0.0f) {
      break; // Mid-doorway at step end: the partial payment is kept.
    }

    // Crossing fully paid: resolve it — the door window (R2). The door
    // is read live at the resolution instant (no caching), by
    // compile-time index (O(1), R6), in token order: concurrent
    // characters serialise through open→pass→close with no closed-door
    // window, and an external change between steps is seen and handled.
    const DoorRuntime *door =
        world.environment().doorByIndex(crossing.doorIndex);
    if (door == nullptr || door->status == DoorStatus::kLocked) {
      // Genuinely blocked (R3): re-plan to the same destination. A
      // failed re-plan ends the movement (gave up, or arrived through
      // the re-plan); either way the state is idle and the loop stops.
      if (!replan(world, id, *agent, *state)) {
        return;
      }
      continue; // New plan committed: the loop resumes on it.
    }

    bool opened = false;
    if (door->status == DoorStatus::kClosed) {
      // kClosed → kOpen: the index is valid and the status was just
      // read, so this must succeed; the defensive failure interrupts
      // with nothing to restore yet.
      if (world.environment().openDoorByIndex(crossing.doorIndex) !=
          Status::kOk) {
        interrupt(world, id, *state, MovementInterruptReason::kPathInvalid);
        return;
      }
      opened = true;
    }
    // A kOpen / kBroken / kDestroyed door is passed untouched — "if
    // required" (R2): no requirement, no operation, no restoration.

    // Flip room and position atomically to the next leg's first
    // waypoint — or the arrival point on the last leg. Entry waypoints
    // are strictly interior by construction (validated at request
    // time), so the write cannot fail; the fail-safe branch restores
    // the door before interrupting.
    const Vec2 flipTo =
        (state->legIndex + 1 < state->legs.size())
            ? state->legs[state->legIndex + 1].waypoints.front()
            : state->arrivalPoint;
    const Vec2 from = agent->position;
    if (writeAgentPosition(world, id, crossing.to, flipTo) != Status::kOk) {
      if (opened) {
        world.environment().closeDoorByIndex(crossing.doorIndex);
      }
      interrupt(world, id, *state, MovementInterruptReason::kPathInvalid);
      return;
    }
    // SIM-045 — moving blows cover: the crossing is the movement system's
    // only room-transition site (the leg-phase write above stays inside
    // the current leg's room, which is the agent's room by construction),
    // and a room change reveals a hidden agent — concealment is
    // same-room concealment (concealment.hpp's reveal path 1). The
    // reveal is a state write, so it precedes the movement events (the
    // house order). A missing component (entt-seam injection only — both
    // spawn paths attach it) skips the write fail-safe.
    if (ConcealmentState *concealment =
            registry.try_get<ConcealmentState>(entity)) {
      concealment->hidden = false;
    }
    world.events().publish(CharacterMoved{id, from, flipTo});
    world.events().publish(CharacterEnteredRoom{id, crossing.to});

    // Restore: the crossing found the door kClosed, so it closes it
    // again — a door always ends a crossing in the state it was found
    // (R2). The whole check→open→flip→close window runs inside this
    // system step, so no other operation can interleave.
    if (opened) {
      world.environment().closeDoorByIndex(crossing.doorIndex);
    }

    if (state->legIndex + 1 == state->legs.size()) {
      // Arrival: the last crossing resolved.
      arrive(world, id, *state, state->destination);
      return;
    }
    ++state->legIndex;
    state->phase = MovementPhase::kLeg;
    state->distanceRemaining =
        polylineLength(state->legs[state->legIndex].waypoints);
    // continue: the remaining budget walks the next leg.
  }
}

} // namespace

// ---------------------------------------------------------------------------
// The speed function (SIM-036 D9)
// ---------------------------------------------------------------------------

float movementSpeed(float agilityFraction) noexcept {
  // SIM-036 D9: the baseline scaled by the agility-scaled centred
  // multiplier. The fraction is sanitised through the fail-closed
  // normaliser (a hand-supplied non-finite fraction fails closed to the
  // neutral speed); neutral agility is × 1.0f exactly, so
  // movementSpeed(0.5f) == kDefaultMovementSpeed bit-for-bit.
  const float agility = attributeFractionNormalised(agilityFraction);
  const float multiplier = 1.0f + (agility - 0.5f) * 2.0f * kAgilitySpeedWeight;
  return kDefaultMovementSpeed * multiplier;
}

// ---------------------------------------------------------------------------
// Controlled operations
// ---------------------------------------------------------------------------

Status startMovement(WorldState &world, AgentId id,
                     std::vector<NavigationEdge> route) {
  // Validate first: nothing is mutated until every check passes — no
  // events, no component change, the existing movement (if any)
  // untouched (the spawnCharacter posture). The guard is agent-shape
  // (SIM-043): findAgent resolves characters' composed and threats'
  // standalone AgentState alike.
  const AgentState *agent = findAgent(world, id);
  if (agent == nullptr) {
    return Status::kFailure;
  }
  if (route.empty()) {
    return Status::kFailure;
  }
  if (route.back().to == agent->room) {
    return Status::kFailure; // "Already there" is not a request (D5).
  }

  MovementState plan;
  if (!buildPlan(world, agent->room, agent->position, route, plan)) {
    return Status::kFailure;
  }

  // All validated: commit. The state is always present on agents
  // (R1); a miss is a foreign/corrupt entity and fails fail-safe.
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return Status::kFailure; // Unreachable: findAgent resolved it.
  }
  MovementState *state =
      world.entities().enttRegistry().try_get<MovementState>(entity);
  if (state == nullptr) {
    return Status::kFailure;
  }

  // Supersession first (D5): the old movement's terminal event precedes
  // the new plan's events in the queue.
  if (state->status == MovementStatus::kMoving) {
    world.events().publish(
        MovementInterrupted{id, MovementInterruptReason::kSuperseded});
  }

  plan.lastUpdateAt = world.now();
  *state = plan;
  return Status::kOk;
}

Status cancelMovement(WorldState &world, AgentId id) {
  if (findAgent(world, id) == nullptr) {
    return Status::kFailure; // Invalid/foreign token or non-agent.
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return Status::kFailure; // Unreachable: findAgent resolved it.
  }
  MovementState *state =
      world.entities().enttRegistry().try_get<MovementState>(entity);
  if (state == nullptr) {
    return Status::kFailure; // Unreachable for agents (R1).
  }
  if (state->status == MovementStatus::kMoving) {
    world.events().publish(
        MovementInterrupted{id, MovementInterruptReason::kCancelled});
  }
  // Idempotent: an agent that exists but is not moving is a
  // successful no-op (the openDoor-on-open-door precedent).
  resetToIdle(*state);
  return Status::kOk;
}

const MovementState *findMovement(const WorldState &world,
                                  AgentId id) noexcept {
  if (!world.entities().valid(id)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return nullptr;
  }
  // Agent-scoped (SIM-043): the kind guard is agent-shape — findAgent
  // resolves characters' composed and threats' standalone AgentState
  // alike; a live non-agent entity (no AgentState) fails fail-safe.
  if (findAgent(world, id) == nullptr) {
    return nullptr;
  }
  return world.entities().enttRegistry().try_get<MovementState>(entity);
}

// ---------------------------------------------------------------------------
// The per-step system
// ---------------------------------------------------------------------------

void updateMovement(WorldState &world) {
  auto &registry = world.entities().enttRegistry();

  // Collect the moving agents and sort by token (D8; SIM-043): entt's
  // iteration order depends on create/destroy history, and multi-agent
  // updates — and their event order — must be deterministic by
  // construction. The two kind views merge into ONE sorted walk
  // (characters and threats interleave by token — door crossings
  // serialise across kinds, the movement.md token-order argument
  // extended).
  std::vector<AgentId> moving;
  {
    auto view = registry.view<CharacterState, MovementState>();
    for (const entt::entity entity : view) {
      if (registry.get<MovementState>(entity).status ==
          MovementStatus::kMoving) {
        moving.push_back(
            AgentId(EntityRegistry::tokenFromEntt(entity).raw()));
      }
    }
  }
  {
    auto view = registry.view<ThreatState, MovementState>();
    for (const entt::entity entity : view) {
      if (registry.get<MovementState>(entity).status ==
          MovementStatus::kMoving) {
        moving.push_back(
            AgentId(EntityRegistry::tokenFromEntt(entity).raw()));
      }
    }
  }
  std::sort(moving.begin(), moving.end());

  for (const AgentId id : moving) {
    // SIM-048 D6.1: footsteps — one kFootstep per agent per step whose
    // position changed, emitted at the post-consumption position. The
    // position is read before and after the consumption; a zero-distance
    // step emits nothing (still = silent, D9's recorded sub-ruling). The
    // emission hangs off the step's finalisation, not the per-leg
    // CharacterMoved — one emission across multiple legs or a crossing.
    // Stealth modulates the range (D4): the agent's own definition through
    // the centralised resolver, fail-closed to neutral (a threat — no
    // attribute set — emits at base range).
    const AgentState *before = findAgent(world, id);
    const Vec2 beforePos = before != nullptr ? before->position : Vec2{};
    processAgent(world, id);
    const AgentState *after = findAgent(world, id);
    if (after == nullptr || beforePos == after->position) {
      continue; // Not an agent any more, or it did not move: silent.
    }
    const float stealth =
        attributeFractionsOf(world, id)
            [static_cast<std::size_t>(AttributeKind::kStealth)];
    emitSound(world, SoundSpec{SoundCategory::kFootstep, id, after->room,
                               after->position, footstepSoundRange(stealth)});
  }
}

} // namespace barricade