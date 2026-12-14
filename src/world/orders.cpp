// SIM-015: Player movement orders — the basic order interpreter. See
// orders.hpp for the model and the guarantees; the design decisions
// (R1-R4, D1-D6) live in docs/proposals/sim-015-player-movement-orders.md.

#include "barricade/world/orders.hpp"

#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/world_state.hpp"

#include <type_traits>
#include <utility>
#include <vector>

namespace barricade {
namespace {

// ---------------------------------------------------------------------------
// Internal helpers (exercised through interpretOrder)
// ---------------------------------------------------------------------------

/// \brief Publish the rejection report (D3): the ticket's "report
/// unreachable destinations" channel. Publishing only enqueues (SIM-005);
/// delivery happens at the next bus resolution. (No noexcept marker: the
/// movement module's publishers carry none either — the repo-wide "expected
/// not to throw" posture is a convention, not a signature.)
void reject(WorldState &world, CharacterId id, OrderResult reason) {
  world.events().publish(OrderRejected{id, reason});
}

/// \brief Translate a MoveToRoom order: validate, route, commit.
///
/// \c current is the character's room at issue time (read by the caller,
/// which has already resolved the character). Validate-first: every
/// failure path changes no simulation state; the only side effect is the
/// queued OrderRejected.
OrderResult moveToRoom(WorldState &world, CharacterId id, RoomId room,
                       RoomId current) {
  // The target must be a room of the blueprint (the authored environment —
  // an unknown or garbage room id fails here, before any query).
  if (world.blueprint().room(room) == nullptr) {
    reject(world, id, OrderResult::kInvalidTarget);
    return OrderResult::kInvalidTarget;
  }

  // The ordered state of affairs holds: a successful no-op (D1). The
  // movement layer's "already there is not a movement request" rejection
  // is never reached — the interpreter simply does not forward the case,
  // and any in-flight movement stays untouched.
  if (current == room) {
    return OrderResult::kAlreadyTrue;
  }

  // Route selection: navigation's edge-returning overload — the door
  // choices Dijkstra made travel with the route (R5), handed to movement
  // verbatim. The interpreter chooses which route, never how it is
  // walked. A non-kOk result is kNoRoute (the target is unreachable at
  // finite weight); a defensive kInvalidEndpoints cannot occur here (both
  // endpoints are compiled and distinct) but would be a routing failure
  // all the same, so it reports as unreachable rather than lying with a
  // more specific value.
  std::vector<RoomId> path;
  std::vector<NavigationEdge> edges;
  if (world.environment().findPath(current, room, path, edges) !=
      PathResult::kOk) {
    reject(world, id, OrderResult::kUnreachable);
    return OrderResult::kUnreachable;
  }

  // Commit: startMovement validates the route freshly and supersedes any
  // in-flight movement (publishing MovementInterrupted{kSuperseded}
  // itself). A rejection here is a geometry failure on a route navigation
  // did find (doorway waypoints cannot be placed) — reported distinctly
  // from "no route exists" (D5).
  if (startMovement(world, id, std::move(edges)) != Status::kOk) {
    reject(world, id, OrderResult::kRouteRejected);
    return OrderResult::kRouteRejected;
  }
  return OrderResult::kOk;
}

/// \brief Translate a StayPut order: cancel, idempotent (D2).
///
/// cancelMovement is the successful no-op for an idle character (the
/// openDoor-on-open-door precedent) and publishes MovementInterrupted
/// {kCancelled} when it stops a moving one. It can only fail for invalid,
/// foreign or non-character tokens — which interpretOrder has already
/// excluded by resolving the character — so the result is always kOk here.
OrderResult stayPut(WorldState &world, CharacterId id) {
  (void)cancelMovement(world, id);
  return OrderResult::kOk;
}

} // namespace

OrderResult interpretOrder(WorldState &world, CharacterId id,
                           const PlayerOrder &order) {
  // Existence first (fail-safe posture): invalid, stale, foreign or
  // garbage tokens — and live non-characters — answer kInvalidCharacter
  // with no event and no state change (D3).
  const CharacterState *character = findCharacter(world, id);
  if (character == nullptr) {
    return OrderResult::kInvalidCharacter;
  }

  // Fail-closed dispatch over the closed sum: the else branch's
  // static_assert rejects any PlayerOrder alternative that is not
  // explicitly translated, so a new kind cannot ship without one (D4).
  return std::visit(
      [&](const auto &payload) -> OrderResult {
        using T = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<T, MoveToRoom>) {
          return moveToRoom(world, id, payload.room, character->agent.room);
        } else {
          static_assert(std::is_same_v<T, StayPut>,
                        "unhandled PlayerOrder alternative: add its "
                        "translation here");
          return stayPut(world, id);
        }
      },
      order);
}

} // namespace barricade