// SIM-018: objective instances and lifecycle — implementation.
//
// The declarations and their full contracts live in
// include/barricade/world/objective_instance.hpp; this TU is where the
// world is actually *taken* (the header forward-declares WorldState and
// never includes the event catalog — the dependency runs one way only).
// See docs/proposals/sim-018-objective-instances.md §3 and
// docs/systems/objectives.md.

#include "barricade/world/objective_instance.hpp"

#include "barricade/world/character.hpp"   // findAgent (the owner check)
#include "barricade/world/events.hpp"      // the five objective payloads
#include "barricade/world/world_state.hpp" // events(), now(), blueprint()

#include <cmath>
#include <cstddef>
#include <type_traits>

namespace barricade {
namespace {

/// Finite-coordinate check for a point/centre (the SIM-009 R0
/// finite-coordinates precedent: non-finite geometry makes every
/// downstream tolerance comparison meaningless).
bool isFinitePoint(const Vec2 &v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y);
}

/// The per-kind validity rules (proposal §3.6), consumed fail-closed
/// via \c std::visit: a new \c ObjectiveTarget alternative without a
/// registered rule fails the build here, at the add site — the same
/// contract SIM-017's triangle asserts for the tables.
///
/// The rules read the payload's own kind, not the definition's type:
/// the query answers "is the target this instance holds valid", and
/// kind agreement with the definition is a *creation* concern
/// (startObjective step 3). Valid instances always agree anyway.
ObjectiveValidity validityOfTarget(const WorldState &world,
                                   const ObjectiveTarget &target) {
  ObjectiveValidity validity = ObjectiveValidity::kValid;
  std::visit(
      [&validity, &world](const auto &payload) {
        using T = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<T, RoomTarget>) {
          // The blueprint is the durable authority (it only grows; rooms
          // are never destroyed) and matches the M1 order path's
          // validation — the compiled environment would make validity
          // depend on compile state.
          if (!world.blueprint().hasRoom(payload.room)) {
            validity = ObjectiveValidity::kRoomMissing;
          }
        } else if constexpr (std::is_same_v<T, EntityTarget>) {
          // SIM-017 D4's delegation: the followed target must be a live
          // *agent*, not merely a live entity (world objects are
          // entities and are no one's follow target).
          if (findAgent(world, payload.entity) == nullptr) {
            validity = ObjectiveValidity::kEntityDestroyed;
          }
        } else if constexpr (std::is_same_v<T, AttackTarget> ||
                             std::is_same_v<T, RetreatTarget>) {
          // SIM-044: the attacked / withdrawn-from target must resolve
          // as a live *agent* — the EntityTarget arm's rule mirrored
          // exactly (the payload types are distinct, the rule is one).
          if (findAgent(world, payload.entity) == nullptr) {
            validity = ObjectiveValidity::kEntityDestroyed;
          }
        } else if constexpr (std::is_same_v<T, StayTarget>) {
          // Always valid: there is nothing to invalidate.
        } else if constexpr (std::is_same_v<T, HideTarget>) {
          // SIM-045: the kStay arm — the acting agent hides itself;
          // there is nothing to invalidate.
        } else if constexpr (std::is_same_v<T, PointTarget>) {
          if (!isFinitePoint(payload.point)) {
            validity = ObjectiveValidity::kMalformedGeometry;
          }
        } else if constexpr (std::is_same_v<T, SearchAreaTarget>) {
          // SIM-045: the kInvestigate point-validity arm — the searched
          // point must carry finite coordinates (the non-finite geometry
          // rule verbatim; the room-containment reduction is the goal
          // mapping's concern, goap_planner.cpp — the instance layer
          // validates the payload, not the navigation).
          if (!isFinitePoint(payload.point)) {
            validity = ObjectiveValidity::kMalformedGeometry;
          }
        } else if constexpr (std::is_same_v<T, AreaTarget>) {
          // Both checks are load-bearing: isfinite rejects NaN and
          // ±infinity, while !(radius > 0) rejects zero and negatives —
          // either alone would accept what the other rejects (an
          // unordered NaN comparison is false; +inf > 0 is true).
          if (!isFinitePoint(payload.center) ||
              !std::isfinite(payload.radius) || !(payload.radius > 0.0f)) {
            validity = ObjectiveValidity::kMalformedGeometry;
          }
        } else {
          static_assert(sizeof(T) == 0,
                        "ObjectiveTarget alternative has no validity rule; "
                        "register one (SIM-018 proposal §3.6)");
        }
      },
      target);
  return validity;
}

} // namespace

ObjectiveStartResult startObjective(WorldState &world, ObjectiveInstance &out,
                                    AgentId owner, ObjectiveId id,
                                    const ObjectiveDefinition &definition,
                                    const ObjectiveTarget &target,
                                    ObjectiveSource source) {
  // 1. Owner: a live **agent** (SIM-042 — the owner domain widened from
  //    characters to agents). findAgent is the kind-agnostic liveness
  //    check: characters and threats resolve through it, world objects
  //    and invalid/stale/foreign tokens do not (no AgentState).
  if (findAgent(world, owner) == nullptr) {
    return ObjectiveStartResult::kInvalidOwner;
  }
  // 2. Id: the holder mints, this function checks (fail-safe against
  //    the sentinel, not against a registry — there is none yet).
  if (!id.valid()) {
    return ObjectiveStartResult::kInvalidId;
  }
  // 3. Kind: the runtime face of SIM-017's triangle. The variant's
  //    alternative order aligns with ObjectiveType declaration order
  //    (compile-time asserted there), and kObjectivePayloadKinds /
  //    kObjectiveTargetKinds are the two join-key tables; equality of
  //    the required and carried kinds is the kind check. A kCount or
  //    garbage enumerator is not a real type: fail-safe rejection.
  const std::size_t typeIndex = static_cast<std::size_t>(definition.type);
  if (typeIndex >= kObjectiveTypeCount ||
      kObjectivePayloadKinds[target.index()] != kObjectiveTargetKinds[typeIndex]) {
    return ObjectiveStartResult::kTargetKindMismatch;
  }
  // 4. Semantics: the target must satisfy its kind's live-world rules.
  if (validityOfTarget(world, target) != ObjectiveValidity::kValid) {
    return ObjectiveStartResult::kTargetInvalid;
  }

  // Populate atomically, then publish: a delivered ObjectiveStarted
  // always describes a made instance.
  out.id = id;
  out.owner = owner;
  out.definition = definition;
  out.target = target;
  out.status = ObjectiveStatus::kActive;
  out.progress = 0.0f;
  out.source = source;
  out.startedAt = world.now();
  world.events().publish(ObjectiveStarted{id, owner});
  return ObjectiveStartResult::kStarted;
}

ObjectiveTransitionResult suspendObjective(WorldState &world,
                                           ObjectiveInstance &instance) {
  // The id guard comes first: kActive is the status enum's zero value,
  // so a garbage instance must never reach the status check (the
  // creation contract, enforced).
  if (!instance.id.valid()) {
    return ObjectiveTransitionResult::kInvalidInstance;
  }
  if (instance.status != ObjectiveStatus::kActive) {
    return ObjectiveTransitionResult::kWrongStatus;
  }
  instance.status = ObjectiveStatus::kSuspended;
  world.events().publish(ObjectiveSuspended{instance.id, instance.owner});
  return ObjectiveTransitionResult::kApplied;
}

ObjectiveTransitionResult resumeObjective(WorldState &world,
                                          ObjectiveInstance &instance) {
  if (!instance.id.valid()) {
    return ObjectiveTransitionResult::kInvalidInstance;
  }
  if (instance.status != ObjectiveStatus::kSuspended) {
    return ObjectiveTransitionResult::kWrongStatus;
  }
  instance.status = ObjectiveStatus::kActive;
  world.events().publish(ObjectiveResumed{instance.id, instance.owner});
  return ObjectiveTransitionResult::kApplied;
}

ObjectiveTransitionResult completeObjective(WorldState &world,
                                            ObjectiveInstance &instance) {
  if (!instance.id.valid()) {
    return ObjectiveTransitionResult::kInvalidInstance;
  }
  // Defined only from kActive: completion is the outcome of pursuit,
  // and a suspended objective is not being pursued (abandon it —
  // abandon is defined from both non-terminals).
  if (instance.status != ObjectiveStatus::kActive) {
    return ObjectiveTransitionResult::kWrongStatus;
  }
  instance.status = ObjectiveStatus::kCompleted;
  world.events().publish(
      ObjectiveCompleted{instance.id, instance.owner});
  return ObjectiveTransitionResult::kApplied;
}

ObjectiveTransitionResult abandonObjective(WorldState &world,
                                           ObjectiveInstance &instance,
                                           ObjectiveAbandonReason reason) {
  if (!instance.id.valid()) {
    return ObjectiveTransitionResult::kInvalidInstance;
  }
  // The general exit: defined from both non-terminal statuses. The
  // reason rides on the event and is stored nowhere else.
  if (instance.status != ObjectiveStatus::kActive &&
      instance.status != ObjectiveStatus::kSuspended) {
    return ObjectiveTransitionResult::kWrongStatus;
  }
  instance.status = ObjectiveStatus::kAbandoned;
  world.events().publish(
      ObjectiveAbandoned{instance.id, instance.owner, reason});
  return ObjectiveTransitionResult::kApplied;
}

ObjectiveValidity checkObjectiveValidity(const WorldState &world,
                                         const ObjectiveInstance &instance) {
  // Const, non-publishing, uncached: identification is separate from
  // ending (the holder composes query -> abandonObjective).
  return validityOfTarget(world, instance.target);
}

} // namespace barricade