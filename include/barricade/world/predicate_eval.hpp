#pragma once

/// \file
/// \brief Predicate grounding and evaluation: the shared lens surface
/// (SIM-027, proposal D6).
///
/// \par What this is
/// The one public surface for the two rules every predicate consumer must
/// agree on: **grounding** (SIM-024's type-matching rule — a kind's
/// parameter fills the payload field of matching type) and **evaluation**
/// (does a grounded predicate hold?). SIM-025's planner evaluates grounded
/// predicates against its *simulated* state (lens-internal,
/// `goap_planner.cpp`); SIM-027's executor validates preconditions against
/// **authoritative** state at action start — and the two must not drift:
/// a re-derived \c kAtDoor rule or grounding binding would mean plans that
/// systematically pass planning and fail at start. SIM-025 §3.2 reserved
/// exactly this first-consumer exposure; this header spends it.
///
/// \par The three functions
/// - \c groundPredicate — the planner's grounding rule, made the single
///   source (the planner's private copy is gone; `goap_planner.cpp` adopts
///   this one — behaviour-preserving, the `[planner]` suite is the gate).
/// - \c holdsPredicate — the **authoritative** evaluation of a grounded
///   predicate: live agent room (\c findAgent — characters' composed and
///   threats' standalone \c AgentState alike, SIM-043), live \c
///   MovementState status,
///   live door status via \c statusAllowsPassage, the shared structural
///   door-in-room rule, and the knowledge lens (\c kKnowsAgent reads the
///   acting agent's \c KnowledgeBase — never authoritative state;
///   SIM-025's D2 rule honoured). It differs from the planner's
///   \c holdsSim in exactly one way: live state instead of \c SimState.
/// - \c isDoorOfRoom — the structural door-in-room rule (the door's atomic
///   wall lies in the room's boundary ring), shared by both lenses so
///   "at a door" agrees by construction.
///
/// \par Fail-closed
/// Every query answers \c false / \c nullopt for inputs it cannot resolve
/// (unknown rooms, unaddressable doors, invalid tokens): no door is not
/// passable, an ungroundable predicate does not hold, and the door pair's
/// semantics mirror the planner's (`kDoorBlocked` is the complement of
/// passability — a no-door address is not passable, hence "blocked").
///
/// \par Scope boundaries
/// Vocabulary-adjacent: includes only vocabulary headers plus what the
/// evaluation reads (agents, movement, knowledge, environment, doors).
/// No planner, no executor, no events — the surface is stateless queries.
/// Consumers: SIM-027's executor (start validation, satisfaction checks);
/// SIM-025's planner (grounding, the structural rule). Future consumers
/// (SIM-029's explanations, SIM-032+'s resource predicates) slot in with
/// no change here beyond the evaluation table's growth.
/// See docs/proposals/sim-027-action-execution.md §3.5.

#include "barricade/core/ids.hpp"
#include "barricade/world/action.hpp"
#include "barricade/world/door.hpp"

#include <optional>

namespace barricade {

class WorldState; ///< Queries below take it by reference only.

/// \brief Ground a declared predicate kind with an action parameter: the
/// parameter fills the payload field of matching type (SIM-024's
/// type-matching rule).
///
/// A predicate whose payload the parameter cannot fill does not ground —
/// \c std::nullopt, fail-closed (declarations are per-kind constants and
/// the builtin tables are consistent; a mismatch means a hand-registered
/// definition, and the safe direction is exclusion). \c kMoving carries no
/// payload and grounds against any parameter.
///
/// This is the single source of the rule: SIM-025's planner and SIM-027's
/// executor both call it — one grounding, two lenses (simulated and
/// authoritative).
std::optional<Predicate> groundPredicate(PredicateKind pk,
                                         const ActionParameter &param);

/// \brief Does a grounded predicate hold against **authoritative** state?
///
/// The executor's start-time lens (SIM-025 §5.1: *"the planner's simulated
/// evaluation is a model, your validation is the truth"*):
///
/// | Predicate            | Reads                                              |
/// |----------------------|----------------------------------------------------|
/// | \c kInRoom{room}     | the agent's live \c AgentState room               |
/// | \c kMoving           | the agent's live \c MovementState status            |
/// | \c kAtDoor{door}     | \c isDoorOfRoom on the agent's live room            |
/// | \c kDoorPassable{d}  | the live door's \c statusAllowsPassage              |
/// | \c kDoorBlocked{d}   | the complement of the passability answer            |
/// | \c kKnowsAgent{e}    | the agent's \c KnowledgeBase belief (SIM-014)       |
///
/// Fail-closed throughout: an invalid or foreign agent token, an unknown
/// room, or an unaddressable door answers \c false (a no-door address is
/// not passable — the planner's fail-safe, mirrored). The knowledge lens
/// is belief, never truth: \c kKnowsAgent asks what the agent believes
/// (slot existence — staleness is the replanning signal's business,
/// SIM-026 D5), never where the entity is.
bool holdsPredicate(const WorldState &world, AgentId agent,
                    const Predicate &pred);

/// \brief The structural door-in-room rule: the door's atomic wall lies in
/// the room's boundary ring.
///
/// The one rule behind \c kAtDoor for both lenses (the planner's
/// \c atDoor and this surface's evaluator agree by construction). A door
/// whose wall has no room owner is never "at" — and contributes no
/// navigation edge either (the planner's D3 adjacency rule, verbatim).
/// Fail-closed: an unknown room or an unaddressable door answers
/// \c false.
bool isDoorOfRoom(const WorldState &world, RoomId room, const DoorRef &ref);

} // namespace barricade