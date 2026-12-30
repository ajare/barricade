// ---------------------------------------------------------------------------
// SIM-027: predicate grounding and evaluation — implementation (proposal
// D6). The shared lens surface: grounding moved here verbatim from
// goap_planner.cpp's detail namespace (the single source), the structural
// door-in-room rule moved here from the planner's private atDoor, and the
// authoritative evaluation written against live state. See
// docs/proposals/sim-027-action-execution.md §3.5.
//
// Determinism: pure queries over ordered containers, no RNG, no clocks, no
// unordered iteration. Fail-closed: every unresolvable input answers false.
// ---------------------------------------------------------------------------

#include "barricade/world/predicate_eval.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/concealment.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/world_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace barricade {

// ---------------------------------------------------------------------------
// Grounding — SIM-024's type-matching rule (moved from goap_planner.cpp
// verbatim; the planner adopts this definition)
// ---------------------------------------------------------------------------

std::optional<Predicate> groundPredicate(PredicateKind pk,
                                         const ActionParameter &param) {
  return std::visit(
      [&](const auto &p) -> std::optional<Predicate> {
        using T = std::decay_t<decltype(p)>;
        if constexpr (std::is_same_v<T, RoomParameter>) {
          if (pk == PredicateKind::kInRoom) {
            return Predicate{InRoomPredicate{p.room}};
          }
          if (pk == PredicateKind::kMoving) {
            return Predicate{MovingPredicate{}};
          }
          // SIM-045: kSearch's planner-facing effect — the type-matching
          // rule (the parameter's room fills the payload's RoomId field).
          // No builtin kind declares kSearched with a room parameter
          // today (kSearch is parameterless — the planner binds its
          // effect's room from the simulated state, goap_planner.cpp's
          // applyEffects); the arm is the shared grounding rule's
          // instantiation, first consumed there.
          if (pk == PredicateKind::kSearched) {
            return Predicate{SearchedPredicate{p.room}};
          }
          return std::nullopt;
        } else if constexpr (std::is_same_v<T, DoorParameter>) {
          switch (pk) {
          case PredicateKind::kAtDoor:
            return Predicate{AtDoorPredicate{p.door}};
          case PredicateKind::kDoorPassable:
            return Predicate{DoorPassablePredicate{p.door}};
          case PredicateKind::kDoorBlocked:
            return Predicate{DoorBlockedPredicate{p.door}};
          case PredicateKind::kMoving:
            return Predicate{MovingPredicate{}};
          default:
            return std::nullopt; // Fail-closed (the sentinel answers here).
          }
        } else if constexpr (std::is_same_v<T, EntityParameter>) {
          if (pk == PredicateKind::kKnowsAgent) {
            return Predicate{KnowsAgentPredicate{p.entity}};
          }
          // SIM-044: the attack's position predicate and its planner-facing
          // effect ground from the same EntityParameter (the type-matching
          // rule — the parameter's entity IS the predicate's entity).
          if (pk == PredicateKind::kSameRoomAs) {
            return Predicate{SameRoomAsPredicate{p.entity}};
          }
          if (pk == PredicateKind::kAttacked) {
            return Predicate{AttackedPredicate{p.entity}};
          }
          if (pk == PredicateKind::kMoving) {
            return Predicate{MovingPredicate{}};
          }
          return std::nullopt;
        } else { // NoParameter
          if (pk == PredicateKind::kMoving) {
            return Predicate{MovingPredicate{}};
          }
          // SIM-045: kHide's planner-facing effect — the proposition is
          // about the acting agent's own state, so the parameterless
          // grounding fills no field (the MovingPredicate precedent).
          if (pk == PredicateKind::kHidden) {
            return Predicate{HiddenPredicate{}};
          }
          return std::nullopt;
        }
      },
      param);
}

// ---------------------------------------------------------------------------
// The structural rules: door resolution and door-in-room
// ---------------------------------------------------------------------------

namespace {

/// \brief The live door a DoorRef addresses, or nullptr.
///
/// environment.hpp keeps its coordinate lookup private (the action surface
/// stays authoring-addressed through the public operations); the scan over
/// \c doorsRuntime() mirrors the planner's resolution — blueprint-scale
/// door counts, and the refs grounded here are authored from \c
/// DoorRuntime fields, so the match is exact by construction (the epsilon
/// mirrors the private lookup's semantics regardless).
const DoorRuntime *doorAtRef(const WorldState &world, const DoorRef &ref) {
  for (const DoorRuntime &d : world.environment().doorsRuntime()) {
    if (d.room == ref.room && d.edgeIndex == ref.edgeIndex &&
        std::abs(d.t - ref.t) <= kGeometryEpsilon) {
      return &d;
    }
  }
  return nullptr;
}

/// \brief The live passability answer for a DoorRef: the door's status via
/// \c statusAllowsPassage, fail-closed to "not passable" for an unaddressable
/// door (the planner's simPassable floor, minus the simulated override —
/// this lens reads live state only).
bool doorPassableAt(const WorldState &world, const DoorRef &ref) {
  const DoorRuntime *d = doorAtRef(world, ref);
  return d != nullptr && statusAllowsPassage(d->status);
}

} // namespace

bool isDoorOfRoom(const WorldState &world, RoomId room, const DoorRef &ref) {
  const auto &rooms = world.environment().roomsRuntime();
  const auto rit = rooms.find(room);
  if (rit == rooms.end()) return false;
  const DoorRuntime *dr = doorAtRef(world, ref);
  if (dr == nullptr) return false;
  const auto &walls = rit->second.wallIndices;
  return std::find(walls.begin(), walls.end(), dr->wallIndex) != walls.end();
}

// ---------------------------------------------------------------------------
// The authoritative evaluation — live state instead of SimState
// ---------------------------------------------------------------------------

bool holdsPredicate(const WorldState &world, AgentId agent,
                    const Predicate &pred) {
  return std::visit(
      [&](const auto &p) -> bool {
        using T = std::decay_t<decltype(p)>;
        if constexpr (std::is_same_v<T, InRoomPredicate>) {
          // Agent-scoped (SIM-043): the room read is findAgent's —
          // characters' composed and threats' standalone AgentState
          // alike.
          const AgentState *agentState = findAgent(world, agent);
          return agentState != nullptr && agentState->room == p.room;
        } else if constexpr (std::is_same_v<T, MovingPredicate>) {
          const MovementState *ms = findMovement(world, agent);
          return ms != nullptr && ms->status == MovementStatus::kMoving;
        } else if constexpr (std::is_same_v<T, AtDoorPredicate>) {
          const AgentState *agentState = findAgent(world, agent);
          return agentState != nullptr &&
                 isDoorOfRoom(world, agentState->room, p.door);
        } else if constexpr (std::is_same_v<T, DoorPassablePredicate>) {
          return doorPassableAt(world, p.door);
        } else if constexpr (std::is_same_v<T, DoorBlockedPredicate>) {
          // The complement of the passability answer — a no-door address is
          // not passable, hence "blocked" (the planner's fail-safe, mirrored
          // so both lenses agree on what "blocked" means).
          return !doorPassableAt(world, p.door);
        } else if constexpr (std::is_same_v<T, SameRoomAsPredicate>) {
          // SIM-044: the authoritative lens — findAgent on BOTH sides, the
          // rooms equal; either unresolvable answers false (fail-closed).
          // The planner's knowledge lens (the believed room) is
          // holdsSim's, in goap_planner.cpp — the two lenses never mix.
          const AgentState *self = findAgent(world, agent);
          const AgentState *other = findAgent(world, p.agent);
          return self != nullptr && other != nullptr &&
                 self->room == other->room;
        } else if constexpr (std::is_same_v<T, AttackedPredicate>) {
          // SIM-044: fail-closed FALSE — no strike store exists
          // (predicates are vocabulary, not truth; the file's own rule).
          // The authoritative trace of an attack is the event stream
          // (AttackResolved) plus the condition state, not a predicate.
          (void)p;
          return false;
        } else if constexpr (std::is_same_v<T, HiddenPredicate>) {
          // SIM-045: the EVALUATING agent's own concealment — the real
          // ConcealmentState (findConcealment), an honest authoritative
          // answer (the kSameRoomAs authoritative arm's precedent:
          // concealment is state, and state answers state). Missing
          // component reads as NOT hidden (the fail-safe accessor's
          // contract — the spawn paths attach it; only the entt seam can
          // produce a missing one).
          const ConcealmentState *concealment =
              findConcealment(world, agent);
          return concealment != nullptr && concealment->hidden;
        } else if constexpr (std::is_same_v<T, SearchedPredicate>) {
          // SIM-045: fail-closed FALSE — no search store exists (the
          // AttackedPredicate precedent verbatim: predicates are
          // vocabulary, not truth). The authoritative trace of a search
          // is the event stream (SearchResolved), not a predicate; the
          // planner-facing effect is goap_planner.cpp's SimState
          // searched-room set.
          (void)p;
          return false;
        } else if constexpr (std::is_same_v<T, KnowsAgentPredicate>) {
          // The knowledge lens: belief, never authoritative state
          // (SIM-025's D2 rule honoured). Slot existence is the question;
          // staleness is the replanning signal's business (SIM-026 D5),
          // not this query's.
          return findKnownEntity(world, agent, p.agent) != nullptr;
        } else {
          // Fail-closed totality (SIM-044): a predicate alternative
          // without an authoritative rule does not compile here.
          static_assert(sizeof(T) == 0,
                        "holdsPredicate: unhandled predicate alternative; "
                        "register one (SIM-027 §3.5)");
          return false;
        }
      },
      pred);
}

} // namespace barricade