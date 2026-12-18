// ---------------------------------------------------------------------------
// SIM-026: the planning vocabulary — the types the planner produces and
// plan management consumes, extracted from goap_planner.hpp (proposal D1).
//
// \par Why this header exists
// The plan value types shipped with SIM-025 inside `goap_planner.hpp` —
// but that header includes `world_state.hpp` (the planning context's
// world reference), and two structural needs of plan management cannot
// reach through that edge: the event catalog must carry the plan reason
// codes (`events.hpp` includes vocabulary headers, never the reverse —
// SIM-018's one-way rule), and `world_state.hpp` may hold a
// `PlanManager` member only if the manager's header does not transitively
// re-enter `world_state.hpp`. A cycle through `goap_planner.hpp` would
// compile in exactly one of six include orders — discipline, not
// structure. So the vocabulary moves here, following the split SIM-024
// already made (`action.hpp` declares the action vocabulary;
// `goap_planner.cpp` holds the search): this header is *vocabulary* —
// values and closed enums, no behaviour, no world access — and it names
// no system.
//
// \par What moved, verbatim
// `PlannedAction`, `Assumption`, `AssumptionKind`, `Plan`, `NoPlanReason`
// and `InvalidContextReason` are SIM-025's declarations moved unchanged
// (fields, defaults and doc text); `goap_planner.hpp` includes this
// header and re-exports them, so every SIM-025 consumer compiles
// untouched — SIM-025's suite passing unchanged is the verification.
//
// \par What is new here
// The management vocabulary SIM-026 adds: `PlanState` (where a managed
// plan stands in its lifecycle), `PlanInterruptReason` and
// `PlanFailureReason` (the closed keys every reasoned removal carries —
// they ride events and are stored nowhere else, the
// `ObjectiveAbandonReason` channel rule).
//
// \par Include rules (the graph this header makes legal)
// `plan.hpp` includes only `ids.hpp` and `action.hpp` (for
// `ActionParameter`) — vocabulary-only, neither reaching `world_state.hpp`.
// Consumers: `events.hpp` (reason enums on payloads), `plan_manager.hpp`
// (the managed plan), `goap_planner.hpp` (re-export + the planner's own
// use). No vocabulary header includes the planner (SIM-024/025's rule,
// extended): nothing here names a `PlanManager`, a planner, or the world.
// ---------------------------------------------------------------------------

#ifndef BARRICADE_WORLD_PLAN_HPP
#define BARRICADE_WORLD_PLAN_HPP

#include "barricade/core/ids.hpp"
#include "barricade/world/action.hpp"

#include <vector>

namespace barricade {

// ---------------------------------------------------------------------------
// The plan value (SIM-025 D8, moved verbatim)
// ---------------------------------------------------------------------------

/// \brief One plan step — SIM-024 §5.1's pre-committed shape: \c
/// (ActionId, parameter binding), plus the refined step cost (proposal
/// D8). The steps' costs sum to \c Plan::totalCost — one source of truth.
struct PlannedAction {
  ActionId action{};         ///< Registry id; resolves via \c get().
  ActionParameter parameter; ///< The grounded binding.
  float cost = 0.0f;         ///< Refined step cost: move steps carry the
                             ///< navigation route cost, others the
                             ///< registered estimate.
};

/// \brief What kind of knowledge dependency an \c Assumption records.
enum class AssumptionKind {
  kEntity, ///< A believed entity (and the room belief placed it in).
  kRoom,   ///< A believed room — reserved for knowledge-room goals; no
           ///< M2 mapping emits it yet (the follow plan's room rides
           ///< along with its \c kEntity entry).
};

/// \brief A knowledge dependency the plan rests on (proposal D8): which
/// known entities and believed rooms grounding consulted. A follow plan
/// assumes the target is where belief put it — objectives.md's "replanning,
/// not invalidation" is SIM-026's to act on, but the dependencies must be
/// named to be acted on. Physical dependencies (door states) are *not*
/// assumptions: they are world-lens constraints re-read at execution.
struct Assumption {
  AssumptionKind kind = AssumptionKind::kEntity;
  EntityId entity{}; ///< \c kEntity: the believed entity.
  RoomId room{};     ///< The believed room (both kinds).
};

/// \brief A planned sequence: the planner's product, inert data.
struct Plan {
  ObjectiveId objective{};             ///< Pass-through (D8).
  std::vector<PlannedAction> steps;    ///< Execution order; empty = the
                                       ///< goal was already satisfied.
  float totalCost = 0.0f;              ///< Sum of the step costs.
  std::vector<Assumption> assumptions; ///< Ordered, deduplicated.
};

/// \brief Why a meaningful context produced no plan — closed, structured
/// keys for SIM-029's records (no free-form strings, SIM-024's note).
///
/// There is deliberately no "empty registry" reason: the registry only
/// grows (SIM-024's store contract), so an empty one is unconstructable —
/// the code would be noise the house rule rejects (proposal §7.2 records
/// the amendment).
enum class NoPlanReason {
  kGoalUnsupported,    ///< The objective type has no goal mapping (e.g.
                       ///< \c kAvoidArea — the vocabulary deferral,
                       ///< proposal D5: named, not silent).
  kGoalUnsatisfiable,  ///< The goal mapped, but no sequence reaches it
                       ///< (e.g. a follow target never observed).
  kNoRoute,            ///< The goal room is unreachable even allowing
                       ///< every closed door to be opened (locked doors
                       ///< and absent routes — navigation's policy).
  kDepthLimit,         ///< A \c PlanningBounds cap was exceeded.
};

/// \brief Why a context is malformed — closed, structured keys (D7).
enum class InvalidContextReason {
  kUnknownAgent,      ///< The planner token is invalid, stale, or carries
                      ///< no \c AgentState (not an agent).
  kUnknownRoom,       ///< The target room is not a vertex of the navigation
                      ///< graph (unknown ids — navigation's
                      ///< \c kInvalidEndpoints analogue; an empty graph
                      ///< answers unknown).
  kTargetMismatch,    ///< The objective's type and target disagree (a
                      ///< hand-built context; \c ObjectiveInstance creation
                      ///< already validates the pairing, SIM-018).
  kPointOutsideRooms, ///< A \c PointTarget lies in no room (strict-interior
                      ///< semantics: walls belong to no room).
};

// ---------------------------------------------------------------------------
// The management vocabulary (SIM-026)
// ---------------------------------------------------------------------------

/// \brief Where a managed plan stands in its lifecycle (SIM-026 D3).
///
/// Closed enum, appended to only. \c kEngaged and \c kInterrupted are the
/// non-terminal states; \c kCompleted absorbs every further transition
/// (the terminal rule, SIM-018's); \c kFailed is *re-plannable* — a fresh
/// plan may replace it ("invalid plans are reconsidered") — but not
/// resumable or advanceable (a failed sequence is not paused; only a
/// fresh plan resumes pursuit).
///
/// Plan state and objective status (\c ObjectiveStatus) are independent:
/// no operation moves both, except the single persistence-differential
/// bridge at plan failure (SIM-026 D9). The two states move only through
/// their own layers' operations, composed by the caller — nothing
/// auto-transitions (SIM-018's no-hidden-destruction posture, extended).
enum class PlanState {
  kEngaged,    ///< Pursued: steps are up for execution (SIM-027's input).
  kInterrupted, ///< Set aside: the plan and its index are preserved intact.
  kCompleted,  ///< Terminal: every step consumed, or an empty plan's
               ///< already-satisfied goal (SIM-026 D10).
  kFailed,     ///< Terminal for pursuit: the sequence broke; reconsiderable
               ///< by replanning, never by resume or advance.
};

/// \brief Why a plan was interrupted (SIM-026 D8) — closed, structured
/// keys, appended to only. The reason rides the \c PlanInterrupted event
/// and is stored nowhere else (the \c ObjectiveAbandonReason channel
/// rule).
///
/// The values name the classes of caller that interrupt a plan; the
/// manager itself never interrupts (no automatic discard exists — D8),
/// so every interruption is a recorded decision by its caller (SIM-027's
/// execution failures, SIM-028's selection switches and suspensions).
enum class PlanInterruptReason {
  kExplicit,           ///< The caller ended the pursuit deliberately.
  kObjectiveSuspended, ///< The objective was suspended; the plan is set
                       ///< aside with it (the caller composes the pair —
                       ///< nothing auto-interrupts).
  kSelectionSwitch,    ///< Selection committed another objective (SIM-023
                       ///< / SIM-028's composition); this plan waits.
  kConditionChanged,   ///< Circumstances changed under the plan in a way
                       ///< the caller judges interruption-worthy.
};

/// \brief Why a plan failed (SIM-026 D9) — closed, structured keys,
/// appended to only. The reason rides the \c PlanFailed event (with the
/// planner's sub-reason where applicable) and is stored nowhere else.
///
/// Plan failure is one signal, whatever stage detects it: SIM-026's
/// replanning maps the planner's no-plan and invalid-context results onto
/// it, and SIM-027's executor reports its own action failures through
/// \c kExecutionFailed. The persistence differential runs at the signal
/// (D9): a failed plan ends a \c kTransient objective and is survived by
/// a \c kPersistent one — a failed plan is a plan-layer fact, and the
/// only bridge to an objective-layer ending is the policy.
enum class PlanFailureReason {
  kPlannerNoPlan,         ///< Replanning returned \c kNoPlan — the
                          ///< planner's \c NoPlanReason rides the event.
  kPlannerInvalidContext, ///< Replanning returned \c kInvalidContext (a
                          ///< caller bug, fail-closed) — the planner's
                          ///< \c InvalidContextReason rides the event.
  kExecutionFailed,       ///< The executor reported an action failure
                          ///< (SIM-027's input; its own diagnostics are
                          ///< its records — no sub-reason here).
};

} // namespace barricade

#endif // BARRICADE_WORLD_PLAN_HPP