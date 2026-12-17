// ---------------------------------------------------------------------------
// SIM-025: the GOAP planner — the M2 decision chain's fifth stage.
//
// An objective says *what* an agent wants; a plan proposes the sequence of
// actions that achieves it (plan principle 6). This header is the planner:
// `GOAPPlanner::plan` searches the action registry (SIM-024) for the
// cheapest feasible sequence of grounded actions that satisfies an
// objective's goal, and returns it as a value — success, no-plan or
// invalid-context, distinctly, with structured diagnostics.
//
// The search is a uniform-cost forward search over *grounded* simulated
// states (docs/proposals/sim-025-goap-planner.md §3.6): SIM-024's
// declarations are kind-level — preconditions and effects state predicate
// *kinds*, and the payloads (which room, which door, which entity) bind at
// grounding time by the type-matching rule. Expansion is over
// `(action, binding)` pairs, in ActionId order with fixed binding orders,
// under a total `(cost, steps)` order — the same context always produces
// the byte-identical result.
//
// **The information boundary is structural.** Every world read the planner
// performs is through the `PlanningContext`, and every *agent-information*
// read goes through the planner's own `KnowledgeBase` (the lens table,
// proposal §3.2): physical facts (doors, topology, the agent's own state)
// are world-lens; other agents' locations and states are knowledge-lens
// only. The planner never calls `findAgent` on a non-planner entity —
// "planning respects known constraints and does not use omniscient
// information" (the ticket's AC) is a property of the code path, not of
// discipline.
//
// **Pure by construction.** `plan` writes nothing: no world mutation, no
// events, no scheduler interaction. The product is `Plan` — inert data
// SIM-026 manages and SIM-027 executes. Plan steps are
// `(ActionId, ActionParameter)` pairs — the shape SIM-024 §5.1 pre-commits
// — with move costs refined from the navigation graph's own cost policy
// (SIM-024's recorded obligation).
//
// Include-level independence, mirrored from SIM-017/024: this header may
// include the vocabulary headers (the objective→goal mapping lives
// planner-side, SIM-024 D8); **no vocabulary header includes the
// planner** — `action.hpp` still cannot name an `ObjectiveType`, and cannot
// name a planner.
// ---------------------------------------------------------------------------

#ifndef BARRICADE_WORLD_GOAP_PLANNER_HPP
#define BARRICADE_WORLD_GOAP_PLANNER_HPP

#include "barricade/core/ids.hpp"
#include "barricade/world/action.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/world_state.hpp"

#include <cstddef>
#include <optional>
#include <vector>

namespace barricade {

// ---------------------------------------------------------------------------
// Bounds (proposal D9)
// ---------------------------------------------------------------------------

/// \brief The search's termination bounds — generous for M2, caller-
/// tunable; exceeding either yields \c kNoPlan with \c kDepthLimit, so a
/// bounded search always terminates *decisively* (no hang, no unbounded
/// memory; no wall-clock bounds — determinism forbids timing dependence).
struct PlanningBounds {
  std::size_t maxSteps = 32;    ///< Plan-length cap: nodes at the cap are
                                ///< not expanded.
  std::size_t maxStates = 4096; ///< Visited-state cap: a new state past it
                                ///< ends the search.
};

// ---------------------------------------------------------------------------
// The planning context (proposal §3.1) — the structural boundary
// ---------------------------------------------------------------------------

/// \brief The explicit planning input: world, planner identity, objective,
/// navigation graph, bounds. The planner's **only** world access — the
/// ticket's "explicit planning context containing only relevant agent
/// knowledge and physical constraints".
///
/// The world and navigation members are references — a non-owning view,
/// valid for the duration of the \c plan call (the house's query posture —
/// \c findAgent / \c findKnowledge take \c const WorldState & the same
/// way). The caller builds it: the navigation graph is built once per
/// environment compile (\c NavigationGraph::build(world.environment()))
/// and shared; rebuilding per call would be wasteful but never wrong.
///
/// \c target is held **by value**, not by reference (proposal §7.2's
/// recorded deviation): the target is a small value payload (the
/// \c ObjectiveTarget variant), and a reference member would dangle
/// whenever a concrete payload (\c RoomTarget &c.) is passed where
/// \c const ObjectiveTarget & is taken — the implicit conversion's
/// temporary dies with the constructing statement, and \c plan would read
/// freed memory. Value semantics also enforce plan principle 9's snapshot
/// reading: the goal the search sees is fixed at context construction,
/// never mutated under it.
///
/// \c planner is a \c CharacterId because the shipped \c findMovement
/// (the \c kMoving lens) takes one, and \c ids.hpp has no downcast — a
/// \c CharacterId upcasts to \c EntityId for every knowledge/agent query
/// (SIM-001's static polymorphism), while the reverse does not exist.
/// Threat planning (SIM-039/043) will need an EntityId-based variant when
/// threats are no longer characters-only (proposal §5.1).
struct PlanningContext {
  const WorldState &world;         ///< Physical constraints + own state.
  const NavigationGraph &nav;      ///< Route/cost source (proposal D6).
  CharacterId planner{};           ///< Whose knowledge gates the plan.
  ObjectiveType objectiveType{};   ///< The goal-mapping key (proposal D5).
  ObjectiveTarget target;          ///< The goal payload, by value
                                   ///< (proposal D5; §7.2's deviation).
  ObjectiveId objectiveId{};       ///< Pass-through for SIM-026/066 (D8).
  PlanningBounds bounds{};         ///< Termination caps (D9).
};

// ---------------------------------------------------------------------------
// Results (proposal §3.8) — the ticket's three statuses, distinctly
// ---------------------------------------------------------------------------

/// \brief The planning outcome: \c kSuccess (plan engaged — possibly
/// empty, an already-satisfied goal), \c kNoPlan (the context is
/// meaningful but the goal is unreachable — reason-coded), \c
/// kInvalidContext (the context itself is malformed — reason-coded).
enum class PlanStatus { kSuccess, kNoPlan, kInvalidContext };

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

/// \brief Structured diagnostics: a closed reason code plus the
/// applicable payloads. Meaningful iff the status is not \c kSuccess;
/// payload fields are valid per reason (e.g. \c room for \c kNoRoute,
/// \c entity for \c kGoalUnsatisfiable on a follow goal).
struct PlanDiagnostics {
  NoPlanReason noPlan = NoPlanReason::kGoalUnsupported;
  InvalidContextReason invalid = InvalidContextReason::kUnknownAgent;
  RoomId room{};         ///< The room at the centre of the failure.
  EntityId entity{};     ///< The entity at the centre of the failure.
  DoorRef door{};        ///< Reserved for door-centred failures.
  PredicateKind stuckGoal{}; ///< The goal predicate nothing could reach
                             ///< (exhaustion and depth-limit failures).
};

/// \brief The planning result: status + plan (engaged iff \c kSuccess) +
/// diagnostics (meaningful iff not \c kSuccess).
struct PlanResult {
  PlanStatus status = PlanStatus::kInvalidContext;
  std::optional<Plan> plan;
  PlanDiagnostics diagnostics;
};

// ---------------------------------------------------------------------------
// The planner (proposal D10)
// ---------------------------------------------------------------------------

/// \brief The GOAP planner — the ticket's named entry. Stateless by
/// construction (all state is in the context or on the stack): a static
/// entry costs nothing and no instance lifetime is minted.
///
/// \c plan is **not** \c noexcept: the search allocates (the house
/// posture — navigation's only throw is \c std::bad_alloc). It writes
/// nothing, fires nothing, and reads the world exactly once, at entry
/// (plan principle 9's consistent snapshot): the same context always
/// produces the byte-identical result (the ticket's determinism AC).
class GOAPPlanner {
 public:
  /// \brief Plan a sequence of actions satisfying the context's objective.
  ///
  /// The information boundary: agent information is read through the
  /// planner's \c KnowledgeBase only (the lens table, proposal §3.2);
  /// physical facts (doors, topology, the planner's own state) through
  /// the world view. Other agents are known or unknown — never observed
  /// authoritatively.
  static PlanResult plan(const PlanningContext &context);
};

} // namespace barricade

#endif // BARRICADE_WORLD_GOAP_PLANNER_HPP
