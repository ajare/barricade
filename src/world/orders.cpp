// SIM-015: Player movement orders — the basic order interpreter. SIM-028
// rewired the commit: orders create or modify intentions (objectives),
// never routes. See orders.hpp for the model and the guarantees; the
// design decisions (R1-R4, D1-D6) live in
// docs/proposals/sim-015-player-movement-orders.md, and the rewire's
// (D4-D6) in docs/proposals/sim-028-integration.md.

#include "barricade/world/orders.hpp"

#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/concealment.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/plan_manager.hpp"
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

/// \brief Translate a MoveToRoom order: validate, then commit the
/// intention (SIM-028 D4).
///
/// \c current is the character's room at issue time (read by the caller,
/// which has already resolved the character). Validate-first: every
/// failure path changes no simulation state; the only side effect is the
/// queued OrderRejected. The commit is replace-or-insert: the order
/// creates or modifies an intention, never a route — \c findPath is a
/// validation-only query (the route is not committed) and \c startMovement
/// is never called from the order path.
OrderResult moveToRoom(WorldState &world, CharacterId id, RoomId room,
                       RoomId current) {
  // The target must be a room of the blueprint (the authored environment —
  // an unknown or garbage room id fails here, before any query).
  if (world.blueprint().room(room) == nullptr) {
    reject(world, id, OrderResult::kInvalidTarget);
    return OrderResult::kInvalidTarget;
  }

  // The ordered state of affairs holds: a successful no-op (D1). The
  // pipeline would reach the same truth turns later (the planner's
  // empty-plan case), but the instant honest answer is what the M1 path
  // gave and what the player-facing report channel is for.
  if (current == room) {
    return OrderResult::kAlreadyTrue;
  }

  // Reachability, validation-only (SIM-028 D4): the same navigation query
  // the planner's route steps use, so issue-time validation and planning
  // agree on topology. The route is NOT committed — nothing is handed to
  // movement. A non-kOk result is kNoRoute (the target is unreachable at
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

  // The commit (D4): replace-or-insert, source kPlayer. The definition is
  // authored deliberately: kPersistent (the player's intention survives
  // plan failure and interruption — the differential's persistent half),
  // zero seeds (scoring reads the explicit channel, never the seed —
  // SIM-022's ruling).
  const ObjectiveDefinition def{ObjectiveType::kMoveToLocation,
                                0.0f, 0.0f,
                                ObjectivePersistence::kPersistent};
  const ObjectiveTarget target{RoomTarget{room}};

  // Replace-or-insert (the issue's "creates or modifies intentions"): a
  // same-type primary is replaced (make-before-break; the displaced
  // abandons with kSuperseded; the new entry takes its slot — capacity can
  // never block it). Same-type secondaries are NOT replaced — the order
  // speaks to the current pursuit; held alternatives survive for selection
  // and validity to govern.
  const ObjectiveSet *set = world.objectives().findSet(world, id);
  ObjectiveId newId;
  if (set != nullptr && set->primary.has_value() &&
      set->primary->instance.definition.type ==
          ObjectiveType::kMoveToLocation) {
    if (world.objectives().replaceObjective(
            world, set->primary->instance.id, def, target,
            ObjectiveSource::kPlayer, kPlayerOrderPriority, newId) ==
        ObjectiveReplaceResult::kReplaced) {
      // M1's pinned supersession semantics (D4): the newer move order
      // stops the current walk immediately, through the objective
      // pipeline. The cancel lands the old movement's terminal on the OLD
      // record (the new plan's first step starts turns later), retiring
      // the no-ownership-token collision class on this path.
      (void)cancelMovement(world, id);
      return OrderResult::kOk;
    }
    // The only reachable rejection here is kIdExhausted (practically
    // unreachable), which collapses into kSlotsFull (D5: different cause,
    // identical caller response). kUnknownObjective (the displaced vanished
    // between the read and the call — impossible single-threaded),
    // kInvalidPriority (a finite constant), kTargetKindMismatch and
    // kTargetInvalid (the structural pairing plus the blueprint-room check
    // above pre-validate their ground) are unreachable via the order path
    // (D5's documented-collapse pattern).
    reject(world, id, OrderResult::kSlotsFull);
    return OrderResult::kSlotsFull;
  }

  // Insert: the set has room (or no same-type primary). kSlotsFull is the
  // reachable rejection (a full set — SIM-019's design creates it);
  // kIdExhausted collapses into it (D5). kInvalidOwner (the character was
  // just resolved), kInvalidPriority (a finite constant),
  // kTargetKindMismatch and kTargetInvalid (pre-validated above) are
  // unreachable via the order path.
  if (world.objectives().insertObjective(
          world, id, def, target, ObjectiveSource::kPlayer,
          kPlayerOrderPriority, newId) == ObjectiveInsertResult::kInserted) {
    return OrderResult::kOk;
  }
  reject(world, id, OrderResult::kSlotsFull);
  return OrderResult::kSlotsFull;
}

/// \brief Translate a StayPut order: cancel, suspend, set aside (D9).
///
/// cancelMovement is the successful no-op for an idle character (the
/// openDoor-on-open-door precedent) and publishes MovementInterrupted
/// {kCancelled} when it stops a moving one. It can only fail for invalid,
/// foreign or non-character tokens — which interpretOrder has already
/// excluded by resolving the character — so the result is always kOk here.
///
/// Then the hold is made durable through the pipeline (SIM-028 D9): an
/// active primary is suspended (slot-retaining, no cascade — the cascade
/// would promote a secondary and resume pursuit, contradicting "hold")
/// and its engaged plan is set aside with the reserved
/// kObjectiveSuspended composition (cause before effect: the objective
/// suspends first, the plan interrupts second). No kStay objective is
/// created — its goal (the current room) is already true at entry, so it
/// would plan empty and complete at once: a formality, not a hold.
/// Secondaries are held but not pursued — nothing to suspend or set aside.
/// Idempotent: a second StayPut finds the primary suspended (skips both
/// calls) and the movement idle (no-op).
OrderResult stayPut(WorldState &world, CharacterId id) {
  (void)cancelMovement(world, id);

  const ObjectiveSet *set = world.objectives().findSet(world, id);
  if (set != nullptr && set->primary.has_value() &&
      set->primary->instance.status == ObjectiveStatus::kActive) {
    const ObjectiveId primaryId = set->primary->instance.id;
    if (world.objectives().suspendObjective(world, primaryId) ==
        ObjectiveHoldResult::kApplied) {
      const ManagedPlan *plan = world.plans().find(world, primaryId);
      if (plan != nullptr && plan->state == PlanState::kEngaged) {
        (void)world.plans().interruptPlan(
            world, primaryId, PlanInterruptReason::kObjectiveSuspended);
      }
    }
  }
  return OrderResult::kOk;
}

/// \brief Translate a Hide order (SIM-045 D11): commit the concealment
/// intention.
///
/// Player-driven concealment: the character hides **itself** (no target —
/// the \c Hide{} payload is empty). Idempotent no-op first (the
/// \c MoveToRoom same-room precedent — the ordered condition already
/// holds): an already-hidden character answers \c kAlreadyTrue — nothing
/// is touched, no objective churn, no event (the \c kAlreadyTrue
/// vocabulary's contract: the report channel stays for rejections only).
///
/// The commit mirrors \c moveToRoom's replace-or-insert treatment
/// exactly: a same-type (\c kHide) primary is replaced (make-before-break;
/// the displaced abandons with \c kSuperseded; capacity can never block
/// it); anything else inserts (the manager's slot dynamics govern —
/// \c kSlotsFull is the reachable rejection, \c kIdExhausted collapsing
/// into it per SIM-028 D5). No \c cancelMovement: MoveToRoom's replace
/// path cancels because the superseded order's *walk* is obsolete; a
/// kHide primary never walks, and an insert leaves any in-flight
/// movement to the pipeline's selection and validity (the hide objective
/// competes for the slot — the same treatment any other inserted order
/// gets).
///
/// The definition is authored ad-hoc like MoveToRoom's (no catalog — the
/// order path's shape): \c kPersistent — the player's intention survives
/// plan failure and interruption (MoveToRoom's treatment mirrored; the
/// generation rule's \c kTransient is the self-generated beat's policy,
/// SIM-045 D7 — the order's commitment is the player's), zero seeds
/// (scoring reads the explicit channel, never the seed — SIM-022's
/// ruling).
OrderResult hide(WorldState &world, CharacterId id) {
  // The ordered state of affairs already holds: a successful no-op.
  // findConcealment's fail-safe posture (missing component reads as not
  // hidden) keeps the check honest for the entt seam's component-less
  // injections.
  const ConcealmentState *concealment = findConcealment(world, id);
  if (concealment != nullptr && concealment->hidden) {
    return OrderResult::kAlreadyTrue;
  }

  const ObjectiveDefinition def{ObjectiveType::kHide,
                                0.0f, 0.0f,
                                ObjectivePersistence::kPersistent};
  const ObjectiveTarget target{HideTarget{}};

  // Replace-or-insert (the moveToRoom treatment mirrored): a same-type
  // primary is replaced; anything else inserts.
  const ObjectiveSet *set = world.objectives().findSet(world, id);
  ObjectiveId newId;
  if (set != nullptr && set->primary.has_value() &&
      set->primary->instance.definition.type == ObjectiveType::kHide) {
    if (world.objectives().replaceObjective(
            world, set->primary->instance.id, def, target,
            ObjectiveSource::kPlayer, kPlayerOrderPriority, newId) ==
        ObjectiveReplaceResult::kReplaced) {
      return OrderResult::kOk;
    }
    // The only reachable rejection here is kIdExhausted (practically
    // unreachable), which collapses into kSlotsFull (D5: different cause,
    // identical caller response). The other rejection values are
    // unreachable via the order path (D5's documented-collapse pattern).
    reject(world, id, OrderResult::kSlotsFull);
    return OrderResult::kSlotsFull;
  }

  if (world.objectives().insertObjective(
          world, id, def, target, ObjectiveSource::kPlayer,
          kPlayerOrderPriority, newId) == ObjectiveInsertResult::kInserted) {
    return OrderResult::kOk;
  }
  reject(world, id, OrderResult::kSlotsFull);
  return OrderResult::kSlotsFull;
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
        } else if constexpr (std::is_same_v<T, StayPut>) {
          return stayPut(world, id);
        } else {
          static_assert(std::is_same_v<T, Hide>,
                        "unhandled PlayerOrder alternative: add its "
                        "translation here");
          return hide(world, id);
        }
      },
      order);
}

} // namespace barricade