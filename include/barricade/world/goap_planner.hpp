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
// name a planner. SIM-026 D1 extends the rule downward: the plan *value*
// types (Plan, PlannedAction, Assumption, the reason codes) live in
// `plan.hpp` — re-exported here, unchanged — so the event catalog and the
// plan manager can consume the vocabulary without reaching the world
// through this header.
// ---------------------------------------------------------------------------

#ifndef BARRICADE_WORLD_GOAP_PLANNER_HPP
#define BARRICADE_WORLD_GOAP_PLANNER_HPP

#include "barricade/core/ids.hpp"
#include "barricade/world/action.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/world_state.hpp"

#include <cstddef>
#include <optional>
#include <vector>

namespace barricade {

// ---------------------------------------------------------------------------
// Bounds (proposal D9)
// ---------------------------------------------------------------------------

/// \brief The shipped plan-length cap — the value \c PlanningBounds
///   defaulted to, named for SIM-036's \c planningBoundsFor (the
///   neutral-preserving baseline the attribute function scales from).
inline constexpr std::size_t kDefaultPlanningMaxSteps = 32;

/// \brief The shipped visited-state cap — \c planningBoundsFor never scales
///   it (only plan reach degrades with intelligence; state budget is
///   search-cost policy, SIM-025 D9).
inline constexpr std::size_t kDefaultPlanningMaxStates = 4096;

/// \brief The search's termination bounds — generous for M2, caller-
/// tunable; exceeding either yields \c kNoPlan with \c kDepthLimit, so a
/// bounded search always terminates *decisively* (no hang, no unbounded
/// memory; no wall-clock bounds — determinism forbids timing dependence).
struct PlanningBounds {
  std::size_t maxSteps = kDefaultPlanningMaxSteps; ///< Plan-length cap:
                                                   ///< nodes at the cap are
                                                   ///< not expanded.
  std::size_t maxStates = kDefaultPlanningMaxStates; ///< Visited-state cap:
                                                     ///< a new state past it
                                                     ///< ends the search.
};

/// \brief Intelligence-scaled search bounds (SIM-036 D7).
///
/// Problem-solving **capacity** as search reach: an agent that cannot plan
/// long chains gets fewer steps to search them in, and the bounded search
/// reports it decisively (\c kNoPlan / \c kDepthLimit — no hang, no
/// unbounded memory, SIM-025's termination guarantee). The fraction is
/// sanitised through \c attributeFractionNormalised; at or above neutral
/// (50) the shipped default caps apply exactly, bit-for-bit; below
/// neutral \c maxSteps shrinks linearly toward a floor of 1 (\c
/// max(1, round(32 × 2f))) while \c maxStates is untouched. **Shrink-only
/// by design** (SIM-036 proposal Q4): the shipped caps are "generous for
/// M2", and expanding them above neutral would multiply worst-case search
/// for no acceptance criterion — the meaningful half of "planning
/// quality" is degradation, not super-search. Pure and \c constexpr:
/// no world, no agent — the caller (the plan manager's context
/// construction) resolves the planner's own definition through
/// \c attributeFractionsOf.
constexpr PlanningBounds planningBoundsFor(
    float intelligenceFraction) noexcept {
  const float intelligence = attributeFractionNormalised(intelligenceFraction);
  if (intelligence >= 0.5f) {
    return PlanningBounds{}; // Neutral or above: the default caps.
  }
  const float steps =
      static_cast<float>(kDefaultPlanningMaxSteps) * 2.0f * intelligence;
  std::size_t maxSteps = static_cast<std::size_t>(steps + 0.5f);
  if (maxSteps < 1) {
    maxSteps = 1; // The floor: even a mind at zero gets one step.
  }
  return PlanningBounds{maxSteps, kDefaultPlanningMaxStates};
}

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

// ---------------------------------------------------------------------------
// The plan value types live in plan.hpp (SIM-026 D1) — the planning
// vocabulary (PlannedAction, Assumption, AssumptionKind, Plan,
// NoPlanReason, InvalidContextReason) moved there verbatim so the event
// catalog and the plan manager can reach them without re-entering
// world_state.hpp through this header. They are re-exported by the
// include above: every SIM-025 consumer compiles unchanged.
// ---------------------------------------------------------------------------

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
