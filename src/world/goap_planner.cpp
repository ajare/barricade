// ---------------------------------------------------------------------------
// SIM-025: the GOAP planner — implementation.
//
// The design lives in docs/proposals/sim-025-goap-planner.md; the section
// references below (§3.x) are to that proposal. The shape, in one breath:
// a uniform-cost forward search over grounded simulated states, with the
// lens table (§3.2) as the only route to information, the objective→goal
// mapping (§3.4) planner-side, and planner-local route queries (§3.7) over
// the navigation graph's edges under the simulated door view.
//
// Determinism (the ticket's AC) is a property list, honoured throughout:
// ActionId-ordered expansion, fixed binding orders, `(distance, RoomId)`
// route tie-breaks, a total `(cost, steps)` frontier order, ordered
// containers only, no RNG, no clocks, and the world read exactly once at
// entry.
// ---------------------------------------------------------------------------

#include "barricade/world/goap_planner.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/concealment.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/predicate_eval.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <utility>
#include <vector>

namespace barricade {
namespace {

// ---------------------------------------------------------------------------
// Simulated state (§3.5) — the search's canonical state value
// ---------------------------------------------------------------------------

/// \brief DoorRef ordering: door.hpp ships no comparison; the simulated
/// state's override map needs one (determinism: ordered containers only).
struct DoorRefLess {
  bool operator()(const DoorRef &a, const DoorRef &b) const noexcept {
    if (a.room != b.room) return a.room < b.room;
    if (a.edgeIndex != b.edgeIndex) return a.edgeIndex < b.edgeIndex;
    return a.t < b.t;
  }
};

/// \brief The planner's model of the world after a candidate sequence:
/// the agent's room (functional — SIM-024's structural rule: one room,
/// replacement is the only removal), the moving flag, door
/// passability **overrides only** (absent entries evaluate against live
/// state — the simulated state stays small regardless of blueprint size),
/// SIM-044's struck-entity set (the kAttack effect's resolution point —
/// the doors map's pattern: ordered, deterministic), and SIM-045's
/// concealment flag + searched-room set (the kHide / kSearch effects'
/// resolution points — the struck set's pattern).
struct SimState {
  RoomId room;
  bool moving = false;
  std::map<DoorRef, bool, DoorRefLess> doors;
  std::set<EntityId> struck; ///< Entities this sequence has attacked
                             ///< (kAttack's +kAttacked effect; ordered —
                             ///< the determinism rule).
  bool hidden = false;       ///< The agent is concealed (kHide's
                             ///< +kHidden effect; initialised from the
                             ///< planning agent's REAL ConcealmentState
                             ///< at plan start — the simulated state
                             ///< starts from the truth about itself).
  std::set<RoomId> searched; ///< Rooms this sequence has searched
                             ///< (kSearch's +kSearched effect; ordered —
                             ///< the determinism rule, the struck set's
                             ///< pattern).
};

/// \brief Lexicographic map comparison: \c std::map's relational operators
/// compare (key, value) pairs with the pair's own \c operator<, which needs
/// a \c DoorRef \c operator< that door.hpp deliberately does not ship —
/// so the ordering walks the entries through \c DoorRefLess instead.
bool doorsLess(const std::map<DoorRef, bool, DoorRefLess> &a,
               const std::map<DoorRef, bool, DoorRefLess> &b) {
  auto ia = a.begin();
  auto ib = b.begin();
  const auto iaEnd = a.end();
  const auto ibEnd = b.end();
  while (ia != iaEnd && ib != ibEnd) {
    if (DoorRefLess{}(ia->first, ib->first)) return true;
    if (DoorRefLess{}(ib->first, ia->first)) return false;
    if (ia->second != ib->second) return ia->second < ib->second;
    ++ia;
    ++ib;
  }
  return (ia == iaEnd) && (ib != ibEnd);
}

bool operator<(const SimState &a, const SimState &b) noexcept {
  if (a.room != b.room) return a.room < b.room;
  if (a.moving != b.moving) return a.moving < b.moving;
  if (doorsLess(a.doors, b.doors)) return true;
  if (doorsLess(b.doors, a.doors)) return false;
  // SIM-044: the struck set compares after the doors (std::set ships a
  // lexicographic operator< — EntityId has one, ids.hpp).
  if (a.struck != b.struck) return a.struck < b.struck;
  // SIM-045: the concealment flag compares after the struck set, the
  // searched set last — the order is fixed and documented (the
  // determinism rule: the state's canonical form must not depend on
  // declaration luck; every member compares, in one fixed sequence).
  if (a.hidden != b.hidden) return a.hidden < b.hidden;
  return a.searched < b.searched;
}

// ---------------------------------------------------------------------------
// Step ordering — the frontier's total order (§3.6, §3.9)
// ---------------------------------------------------------------------------

bool parameterLess(const ActionParameter &a, const ActionParameter &b) {
  if (a.index() != b.index()) return a.index() < b.index();
  // Same alternative (the variant's order is asserted in action.hpp:
  // RoomParameter, DoorParameter, EntityParameter, NoParameter): compare
  // the payloads field for field. A two-argument visit would instantiate
  // the callable for *every* alternative combination, so the comparison
  // switches on the index instead.
  switch (a.index()) {
  case 0:
    return std::get<RoomParameter>(a).room < std::get<RoomParameter>(b).room;
  case 1:
    return DoorRefLess{}(std::get<DoorParameter>(a).door,
                         std::get<DoorParameter>(b).door);
  case 2:
    return std::get<EntityParameter>(a).entity <
           std::get<EntityParameter>(b).entity;
  default:
    return false; // NoParameter: indistinguishable.
  }
}

bool stepLess(const PlannedAction &a, const PlannedAction &b) {
  if (a.action.raw() != b.action.raw()) return a.action.raw() < b.action.raw();
  return parameterLess(a.parameter, b.parameter);
}

bool stepsLess(const std::vector<PlannedAction> &a,
               const std::vector<PlannedAction> &b) {
  const std::size_t n = std::min(a.size(), b.size());
  for (std::size_t i = 0; i < n; ++i) {
    if (stepLess(a[i], b[i])) return true;
    if (stepLess(b[i], a[i])) return false;
  }
  return a.size() < b.size();
}

/// \brief A frontier entry: state + cost + the steps taken to reach it.
/// M2 plans are short (the step cap is 32 by default), so carrying the
/// sequence per entry keeps reconstruction trivial and gives the frontier
/// its deterministic tie-break: equal-cost plans resolve lexicographically
/// by steps — (ActionId, parameter) order — a function of the context
/// alone.
struct Node {
  SimState state;
  float cost = 0.0f;
  std::vector<PlannedAction> steps;
};

/// \brief Min-heap order: the best node pops first — lower cost first,
/// then lexicographic steps (the total order §3.9 pins).
///
/// The comparator answers "does \c a have lower priority than \c b" (the
/// std::priority_queue convention — the top is the element no other beats),
/// so \c a is worse when its cost is higher *or* its steps compare larger:
/// the tie direction matters — with \c stepsLess(a, b) here the equal-cost
/// plan with the lexicographically largest steps pops first (it returned
/// [move, stop, open, move] over [move, open, move] in development —
/// \c kStop's 0.0 estimate makes it free to insert wherever \c kMoving
/// holds, and only the total order keeps it out).
struct NodeWorse {
  bool operator()(const Node &a, const Node &b) const noexcept {
    if (a.cost != b.cost) return a.cost > b.cost;
    return stepsLess(b.steps, a.steps);
  }
};

// ---------------------------------------------------------------------------
// Lens evaluation (§3.2) — the only route to information
// ---------------------------------------------------------------------------

/// \brief The door at a runtime index, or nullptr (defensive: edge indices
/// come from the graph, which the environment compiled).
const DoorRuntime *doorAtIndex(const PlanningContext &ctx,
                               std::size_t index) {
  const auto &doors = ctx.world.environment().doorsRuntime();
  if (index >= doors.size()) return nullptr;
  return &doors[index];
}

/// \brief The live door a DoorRef addresses, or nullptr.
///
/// environment.hpp keeps its coordinate lookup private (the action surface
/// stays authoring-addressed through the public operations); the scan over
/// \c doorsRuntime() is the planner's resolution — blueprint-scale door
/// counts, and the refs the planner grounds are authored from \c
/// DoorRuntime fields, so the match is exact by construction (the epsilon
/// mirrors the private lookup's semantics regardless).
const DoorRuntime *doorAtRef(const PlanningContext &ctx,
                             const DoorRef &ref) {
  for (const DoorRuntime &d : ctx.world.environment().doorsRuntime()) {
    if (d.room == ref.room && d.edgeIndex == ref.edgeIndex &&
        std::abs(d.t - ref.t) <= kGeometryEpsilon) {
      return &d;
    }
  }
  return nullptr;
}

/// \brief Door passability under the simulated view: an override from a
/// planned door action wins; otherwise the live status (the world lens —
/// SIM-024's statusAllowsPassage derivation). An address that resolves to
/// no runtime door is not passable (fail-closed).
bool simPassable(const PlanningContext &ctx, const SimState &sim,
                 const DoorRef &ref) {
  const auto it = sim.doors.find(ref);
  if (it != sim.doors.end()) return it->second;
  const DoorRuntime *dr = doorAtRef(ctx, ref);
  return dr != nullptr && statusAllowsPassage(dr->status);
}

/// \brief The adjacency rule (D3) is the shared \c isDoorOfRoom
/// (predicate_eval.hpp — SIM-027 D6's first-consumer exposure): the agent
/// is *at* a door iff the door's atomic wall is in the agent's room's
/// boundary ring, and the planner's evaluation calls the same structural
/// rule the executor's authoritative evaluation does, so the two lenses
/// agree on "at a door" by construction.

/// \brief Evaluate one grounded predicate against the simulated state.
/// The fail-closed visit is exhaustive: a predicate alternative without
/// an arm does not compile here (the closed-sum discipline, extended by
/// SIM-044's two new alternatives — the final else static_asserts).
bool holdsSim(const PlanningContext &ctx, const SimState &sim,
              const Predicate &p) {
  return std::visit(
      [&](const auto &pred) {
        using T = std::decay_t<decltype(pred)>;
        if constexpr (std::is_same_v<T, InRoomPredicate>) {
          return sim.room == pred.room;
        } else if constexpr (std::is_same_v<T, MovingPredicate>) {
          return sim.moving;
        } else if constexpr (std::is_same_v<T, AtDoorPredicate>) {
          return isDoorOfRoom(ctx.world, sim.room, pred.door);
        } else if constexpr (std::is_same_v<T, DoorPassablePredicate>) {
          return simPassable(ctx, sim, pred.door);
        } else if constexpr (std::is_same_v<T, DoorBlockedPredicate>) {
          return !simPassable(ctx, sim, pred.door);
        } else if constexpr (std::is_same_v<T, SameRoomAsPredicate>) {
          // SIM-044's knowledge lens: the entity's BELIEVED room equals
          // the simulated room; unknown or roomless belief answers false
          // (fail-closed — the information boundary is structural: the
          // planner never reads another agent's authoritative position).
          const KnownEntity *known =
              findKnownEntity(ctx.world, ctx.planner, pred.agent);
          return known != nullptr && known->lastKnownRoom.valid() &&
                 known->lastKnownRoom == sim.room;
        } else if constexpr (std::is_same_v<T, AttackedPredicate>) {
          // SIM-044: the struck set — kAttack's planner-facing effect.
          return sim.struck.count(pred.target) > 0;
        } else if constexpr (std::is_same_v<T, HiddenPredicate>) {
          // SIM-045: the agent's own concealment — the simulated state's
          // flag (kHide's +kHidden effect; initialised from the REAL
          // ConcealmentState at plan start, so an already-hidden agent's
          // kHide goal is already satisfied).
          return sim.hidden;
        } else if constexpr (std::is_same_v<T, SearchedPredicate>) {
          // SIM-045: the searched-room set — kSearch's planner-facing
          // effect (the struck set's pattern).
          return sim.searched.count(pred.room) > 0;
        } else if constexpr (std::is_same_v<T, KnowsAgentPredicate>) {
          // The knowledge lens: belief or nothing, never authoritative
          // state (D2).
          return findKnownEntity(ctx.world, ctx.planner, pred.agent) !=
                 nullptr;
        } else {
          // Fail-closed totality (SIM-044): a predicate alternative
          // without a simulated rule does not compile here.
          static_assert(sizeof(T) == 0,
                        "holdsSim: unhandled predicate alternative; "
                        "register one (SIM-025 §3.2)");
          return false;
        }
      },
      p);
}

/// \brief The kind of a grounded predicate (SIM-024's traits).
PredicateKind kindOf(const Predicate &p) {
  return std::visit(
      [](const auto &pred) {
        using T = std::decay_t<decltype(pred)>;
        return PredicateTraits<T>::kKind;
      },
      p);
}

// ---------------------------------------------------------------------------
// Grounding (§3.3) — the type-matching rule, applied to declarations
//
// SIM-027 D6: the grounding rule moved to the shared surface
// (predicate_eval.hpp — the first-consumer exposure SIM-025 §5.1 reserved).
// The planner's private copy is gone; calls below resolve to
// barricade::groundPredicate, so the planner and the executor ground with
// one implementation and cannot drift.
// ---------------------------------------------------------------------------

/// \brief Every declared precondition of \c kind, grounded with \c param,
/// holds in the simulated state. A precondition that cannot ground makes
/// the candidate ineligible (fail-closed — declarations are per-kind
/// constants and the builtin tables are consistent; a mismatch means a
/// hand-registered definition, and the safe direction is exclusion).
bool preconditionsHold(const PlanningContext &ctx, const SimState &sim,
                       ActionKind kind, const ActionParameter &param) {
  for (const PredicateKind pk :
       kActionPreconditions[static_cast<std::size_t>(kind)]) {
    const std::optional<Predicate> grounded = groundPredicate(pk, param);
    if (!grounded.has_value()) return false;
    if (!holdsSim(ctx, sim, *grounded)) return false;
  }
  return true;
}

/// \brief Apply a grounded action's declared effects (§3.5).
///
/// The structural rules made concrete: \c kInRoom is functional (add =
/// replace; remove is ignored — replacement is the only removal, SIM-024);
/// the door pair collapses to one passability truth per door (either
/// polarity updates the same boolean — open's \c {+kDoorPassable,
/// −kDoorBlocked} agree, close's mirror agrees). Ungroundable effects are
/// skipped (fail-closed, as above); \c kAtDoor and \c kKnowsAgent carry no
/// declared effects, SIM-044's \c kAttacked lands on the struck set, and
/// SIM-045's \c kHidden / \c kSearched land on the concealment flag and
/// the searched-room set.
void applyEffects(SimState &sim, ActionKind kind, const ActionParameter &param) {
  for (const ActionEffect &eff :
       kActionEffects[static_cast<std::size_t>(kind)]) {
    std::optional<Predicate> grounded = groundPredicate(eff.kind, param);
    if (!grounded.has_value() &&
        eff.kind == PredicateKind::kSearched &&
        std::holds_alternative<NoParameter>(param)) {
      // SIM-045: kSearch is parameterless — it searches the agent's
      // CURRENT room (D5: the contender set is resolved at execution from
      // the searcher's room, and the plan's kMove leg has already moved
      // the simulated room there by the time this step applies). The
      // +kSearched effect's room therefore binds from the simulated
      // state — the type-matching rule has no field to fill from a
      // NoParameter, so the grounding re-runs with the simulated room as
      // the parameter (the shared surface stays the single grounding
      // implementation).
      grounded = groundPredicate(eff.kind, RoomParameter{sim.room});
    }
    if (!grounded.has_value()) continue;
    std::visit(
        [&](const auto &pred) {
          using T = std::decay_t<decltype(pred)>;
          if constexpr (std::is_same_v<T, InRoomPredicate>) {
            if (eff.polarity == EffectPolarity::kAdd) sim.room = pred.room;
          } else if constexpr (std::is_same_v<T, MovingPredicate>) {
            sim.moving = (eff.polarity == EffectPolarity::kAdd);
          } else if constexpr (std::is_same_v<T, DoorPassablePredicate>) {
            sim.doors[pred.door] = (eff.polarity == EffectPolarity::kAdd);
          } else if constexpr (std::is_same_v<T, DoorBlockedPredicate>) {
            sim.doors[pred.door] = (eff.polarity != EffectPolarity::kAdd);
          } else if constexpr (std::is_same_v<T, AttackedPredicate>) {
            // SIM-044: the struck set — kAttack's declared effect.
            if (eff.polarity == EffectPolarity::kAdd) {
              sim.struck.insert(pred.target);
            } else {
              sim.struck.erase(pred.target);
            }
          } else if constexpr (std::is_same_v<T, HiddenPredicate>) {
            // SIM-045: the concealment flag — kHide's declared effect
            // (the struck set's add/remove handling mirrored: no kind
            // declares the remove polarity today, the arm stays total).
            sim.hidden = (eff.polarity == EffectPolarity::kAdd);
          } else if constexpr (std::is_same_v<T, SearchedPredicate>) {
            // SIM-045: the searched-room set — kSearch's declared
            // effect (the struck set's add/remove handling mirrored).
            if (eff.polarity == EffectPolarity::kAdd) {
              sim.searched.insert(pred.room);
            } else {
              sim.searched.erase(pred.room);
            }
          }
          // AtDoor / KnowsAgent / SameRoomAs: no declared effects;
          // nothing to do.
        },
        *grounded);
  }
}

// ---------------------------------------------------------------------------
// Route queries (§3.7, D6) — planner-local Dijkstra, graph untouched
// ---------------------------------------------------------------------------

/// \brief Shortest distances from \c from over the graph's edges, under
/// one of two door views:
///
/// - **Simulated view** (\c sim non-null): an edge is usable iff its door
///   is passable in the simulated state (planned overrides win, live
///   status otherwise). Move bindings read their cost from here.
/// - **Openable view** (\c sim null): an edge is usable iff its door is
///   live-passable **or closed** — the kNoRoute pre-check's view
///   ("an opening operation must happen first"; locked doors are never
///   relaxed, navigation's policy).
///
/// Every traversed edge costs the base 1.0 — \c doorCrossingCost's value
/// for a passable door — so a closed door's +1 is never charged here (the
/// explicit open-door step's own estimate is the opening's cost; charging
/// both would double-count, D6). Tie-breaks and the relaxation discipline
/// mirror \c NavigationGraph::shortestPath: \c (distance, RoomId),
/// deterministic, total. Weights are the graph's own policy, not a new
/// one — planner and router can never disagree about a route's cost.
void routeDistances(const PlanningContext &ctx, RoomId from,
                    const SimState *sim, std::map<RoomId, double> &out) {
  out.clear();
  out[from] = 0.0;
  using Entry = std::pair<double, RoomId>;
  std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> q;
  q.push({0.0, from});
  while (!q.empty()) {
    const Entry top = q.top();
    q.pop();
    const auto known = out.find(top.second);
    if (known != out.end() && top.first > known->second) continue; // stale
    for (const NavigationEdge &edge : ctx.nav.edges(top.second)) {
      bool usable = false;
      if (sim == nullptr) {
        const DoorRuntime *dr = doorAtIndex(ctx, edge.doorIndex);
        usable = dr != nullptr &&
                 (statusAllowsPassage(dr->status) ||
                  dr->status == DoorStatus::kClosed);
      } else {
        const DoorRef ref{edge.doorRoom, edge.doorEdgeIndex, edge.doorT};
        usable = simPassable(ctx, *sim, ref);
      }
      if (!usable) continue;
      const double next = top.first + 1.0;
      const auto it = out.find(edge.to);
      if (it == out.end() || next < it->second) {
        out[edge.to] = next;
        q.push({next, edge.to});
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Goal mapping helpers (§3.4)
// ---------------------------------------------------------------------------

/// \brief The room strictly containing \c p, or nullopt. Overlapping rooms
/// resolve to the lowest \c RoomId (blueprint map order — deterministic);
/// strict-interior semantics: a point on a wall is in no room.
std::optional<RoomId> roomContaining(const WorldState &world, const Vec2 &p) {
  for (const auto &[id, def] : world.blueprint().rooms()) {
    if (pointInPolygon(p, def.vertices())) return id;
  }
  return std::nullopt;
}

/// \brief The first goal predicate \c sim does not satisfy (the diagnostic
/// payload: the goal predicate nothing could reach), or nullopt when the
/// state satisfies all of them.
std::optional<PredicateKind> firstUnsatisfied(const PlanningContext &ctx,
                                              const SimState &sim,
                                              const std::vector<Predicate> &goal) {
  for (const Predicate &p : goal) {
    if (!holdsSim(ctx, sim, p)) return kindOf(p);
  }
  return std::nullopt;
}

bool goalSatisfied(const PlanningContext &ctx, const SimState &sim,
                   const std::vector<Predicate> &goal) {
  for (const Predicate &p : goal) {
    if (!holdsSim(ctx, sim, p)) return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Result builders
// ---------------------------------------------------------------------------

PlanResult invalidContext(InvalidContextReason reason) {
  PlanResult result;
  result.status = PlanStatus::kInvalidContext;
  result.diagnostics.invalid = reason;
  return result;
}

PlanResult noPlan(NoPlanReason reason) {
  PlanResult result;
  result.status = PlanStatus::kNoPlan;
  result.diagnostics.noPlan = reason;
  return result;
}

// ---------------------------------------------------------------------------
// The search (§3.6)
// ---------------------------------------------------------------------------

/// \brief The per-invocation search state: the context, the mapped goal,
/// and the goal-bound entity's knowledge dependencies (the assumption
/// record — the entity slot, shared by kFollow and SIM-044's kAttack).
struct Search {
  const PlanningContext &ctx;
  std::vector<Predicate> goal;
  bool haveFollowEntity = false;
  EntityId followEntity{};
  RoomId followBelievedRoom{};
  /// SIM-032: the planner's physical-condition snapshot — read exactly
  /// once at entry (the purity posture: the search writes nothing, so the
  /// value is constant for the whole search). Null only for an agent
  /// without the component (unreachable for spawned characters; SIM-039's
  /// threats resolve through the same signature) — the nullable rule
  /// overload fails closed. Not a \c SimState member: condition is not
  /// simulated state, it is a fixed input (the snapshot reading).
  const PhysicalCondition *condition = nullptr;

  explicit Search(const PlanningContext &c) : ctx(c) {}

  /// \brief The assumption set for a successful plan: the knowledge the
  /// plan rests on. M2 emits the goal-bound entity's belief (follow, and
  /// SIM-044's attack); physical dependencies are world-lens constraints,
  /// not assumptions (D8).
  std::vector<Assumption> assumptions() const {
    std::vector<Assumption> out;
    if (haveFollowEntity) {
      out.push_back(Assumption{AssumptionKind::kEntity, followEntity,
                               followBelievedRoom});
    }
    return out;
  }

  PlanResult success(const std::vector<PlannedAction> &steps,
                     float totalCost) const {
    PlanResult result;
    result.status = PlanStatus::kSuccess;
    Plan plan;
    plan.objective = ctx.objectiveId;
    plan.steps = steps;
    plan.totalCost = totalCost;
    plan.assumptions = assumptions();
    result.plan = std::move(plan);
    return result;
  }
};

/// \brief Run the uniform-cost forward search. Bounded (D9), total, and
/// deterministic: the frontier's total order (cost, steps) makes
/// equal-cost choices a function of the context alone.
PlanResult runSearch(Search &search) {
  const PlanningContext &ctx = search.ctx;

  // SIM-032: the condition snapshot — the planner's only contact with
  // physical condition. Read at entry (the world-read-once posture; the
  // search writes nothing, so the value is constant). The rule is
  // consulted per expansion below; nothing else in the search reads
  // condition (no cost pricing — SIM-032 D11 defers it to a consumer).
  search.condition = findPhysicalCondition(ctx.world, ctx.planner);

  std::map<SimState, float> best; // visited: canonical state -> best cost
  std::priority_queue<Node, std::vector<Node>, NodeWorse> frontier;

  SimState start;
  start.room = findAgent(ctx.world, ctx.planner)->room;
  const MovementState *mv = findMovement(ctx.world, ctx.planner);
  start.moving = (mv != nullptr && mv->status == MovementStatus::kMoving);
  // SIM-045: the simulated state starts from the truth about the
  // planner's OWN concealment (the real ConcealmentState — the
  // findConcealment fail-safe posture: missing component reads as not
  // hidden). An already-hidden agent's kHide goal is already satisfied
  // (the empty-plan case, D5).
  const ConcealmentState *concealment =
      findConcealment(ctx.world, ctx.planner);
  start.hidden = (concealment != nullptr && concealment->hidden);

  best[start] = 0.0f;
  frontier.push(Node{start, 0.0f, {}});

  bool depthCapped = false;
  // Best-effort diagnostic tracking: the popped state closest to the goal
  // (most goal predicates satisfied, then lowest cost) — its first
  // unsatisfied predicate names the failure (D8).
  std::size_t bestSatisfied = 0;
  float bestCost = 0.0f;
  bool haveBest = false;
  SimState bestState = start;

  while (!frontier.empty()) {
    const Node node = frontier.top();
    frontier.pop();

    // Stale entries (a cheaper path to the same state already settled)
    // are skipped — lazy Dijkstra.
    const auto settled = best.find(node.state);
    if (settled != best.end() && node.cost > settled->second) continue;

    // Goal test on pop: the first goal state popped is optimal.
    if (goalSatisfied(ctx, node.state, search.goal)) {
      return search.success(node.steps, node.cost);
    }

    // Diagnostic tracking.
    std::size_t satisfied = 0;
    for (const Predicate &p : search.goal) {
      if (holdsSim(ctx, node.state, p)) ++satisfied;
    }
    if (!haveBest || satisfied > bestSatisfied ||
        (satisfied == bestSatisfied && node.cost < bestCost)) {
      bestSatisfied = satisfied;
      bestCost = node.cost;
      bestState = node.state;
      haveBest = true;
    }

    // Step cap: the node still counts as settled (its goal test ran),
    // but it expands no further.
    if (node.steps.size() >= ctx.bounds.maxSteps) {
      depthCapped = true;
      continue;
    }

    // Expansion: every registered definition, in ActionId order; for
    // each, the kind's fixed binding-candidate order (§3.3).
    for (const auto &[actionId, def] : ctx.world.actions().definitions()) {
      const ActionKind kind = def.kind;

      // SIM-032: the single GOAP-side question — may this body attempt
      // this kind? A refusal produces zero candidate steps and skips the
      // kind's whole candidate work (move's Dijkstra included). The rule
      // is the planner's only condition contact (snapshot: set once at
      // entry); the predicate vocabulary is untouched (SIM-032 D12).
      if (!conditionPermitsAction(search.condition, kind)) {
        continue;
      }

      const ActionParameterKind paramKind =
          kActionParameterKinds[static_cast<std::size_t>(kind)];

      // Route distances for move candidates: one Dijkstra per expansion
      // from the node's simulated room, under the simulated view.
      std::map<RoomId, double> dist;
      if (paramKind == ActionParameterKind::kRoom) {
        routeDistances(ctx, node.state.room, &node.state, dist);
      }

      // Returns a result when the search must end here: the state cap
      // (D9) ends it decisively rather than skipping states.
      const auto tryStep = [&](const ActionParameter &param,
                               float stepCost) -> std::optional<PlanResult> {
        if (!preconditionsHold(ctx, node.state, kind, param)) {
          return std::nullopt;
        }
        SimState succ = node.state;
        applyEffects(succ, kind, param);
        const float next = node.cost + stepCost;
        const auto vit = best.find(succ);
        if (vit == best.end()) {
          if (best.size() >= ctx.bounds.maxStates) {
            PlanResult result = noPlan(NoPlanReason::kDepthLimit);
            if (haveBest) {
              if (const auto stuck =
                      firstUnsatisfied(ctx, bestState, search.goal)) {
                result.diagnostics.stuckGoal = *stuck;
              }
            }
            return result;
          }
          best[succ] = next;
          Node child{succ, next, node.steps};
          child.steps.push_back(PlannedAction{actionId, param, stepCost});
          frontier.push(std::move(child));
        } else if (next < vit->second) {
          vit->second = next;
          Node child{succ, next, node.steps};
          child.steps.push_back(PlannedAction{actionId, param, stepCost});
          frontier.push(std::move(child));
        }
        return std::nullopt;
      };

      switch (paramKind) {
      case ActionParameterKind::kRoom: {
        // Every graph vertex but the current room, in RoomId order; the
        // route must exist under the simulated view (D6 — a closed door
        // on an otherwise-viable route is not absorbed: the search
        // reaches it by opening, through the kDoor candidates below).
        for (const auto &[roomId, roomDef] : ctx.world.blueprint().rooms()) {
          (void)roomDef;
          if (roomId == node.state.room) continue;
          if (!ctx.nav.hasRoom(roomId)) continue;
          const auto dit = dist.find(roomId);
          if (dit == dist.end()) continue; // no route under the view
          if (auto stop =
                  tryStep(RoomParameter{roomId}, static_cast<float>(dit->second))) {
            return *stop;
          }
        }
        break;
      }
      case ActionParameterKind::kDoor: {
        // Doors the agent is at (D3 adjacency vs the simulated room),
        // in doorsRuntime() authoring order — navigation's own order.
        // The kind's preconditions (kDoorBlocked / kDoorPassable) do the
        // filtering; the enumeration stays uniform.
        for (const DoorRuntime &d : ctx.world.environment().doorsRuntime()) {
          const DoorRef ref{d.room, d.edgeIndex, d.t};
          if (!isDoorOfRoom(ctx.world, node.state.room, ref)) continue;
          if (auto stop = tryStep(DoorParameter{ref}, def.estimatedCost)) {
            return *stop;
          }
        }
        break;
      }
      case ActionParameterKind::kEntity: {
        // The goal-bound entity — one candidate; kKnowsAgent gates it (§3.3).
        // The binding is goal-driven (M2's provisional semantics) and shared
        // by kFollow and SIM-044's kAttack: a kind the goal does not consume
        // still grounds here, but its branch is strictly costlier with no
        // goal progress, so uniform-cost search never pops it into the plan.
        if (search.haveFollowEntity) {
          if (auto stop =
                  tryStep(EntityParameter{search.followEntity}, def.estimatedCost)) {
            return *stop;
          }
        }
        break;
      }
      case ActionParameterKind::kNone: {
        if (auto stop = tryStep(NoParameter{}, def.estimatedCost)) {
          return *stop;
        }
        break;
      }
      }
    }
  }

  // Frontier exhausted: the goal is unreachable under the context.
  PlanResult result =
      noPlan(depthCapped ? NoPlanReason::kDepthLimit
                         : NoPlanReason::kGoalUnsatisfiable);
  if (haveBest) {
    if (const auto stuck = firstUnsatisfied(ctx, bestState, search.goal)) {
      result.diagnostics.stuckGoal = *stuck;
    }
  }
  return result;
}

} // namespace

// ---------------------------------------------------------------------------
// GOAPPlanner::plan — entry point (§3.1, §3.8)
// ---------------------------------------------------------------------------

PlanResult GOAPPlanner::plan(const PlanningContext &context) {
  // 1. Invalid context: the planner must be a live agent (the fail-safe
  //    posture — an invalid/stale token or a non-agent entity answers
  //    null, and planning without an agent is meaningless, D7).
  const AgentState *agent = findAgent(context.world, context.planner);
  if (agent == nullptr) {
    return invalidContext(InvalidContextReason::kUnknownAgent);
  }

  // 2. Goal mapping (§3.4): exhaustive over the objective types; the
  //    sentinel answers fail-closed (the knowledge.hpp dispatch posture).
  //    Type/target agreement is validated first for every type (a
  //    hand-built context; ObjectiveInstance creation already validates
  //    the pairing, SIM-018).
  Search search(context);
  switch (context.objectiveType) {
  case ObjectiveType::kMoveToLocation: {
    if (!std::holds_alternative<RoomTarget>(context.target)) {
      return invalidContext(InvalidContextReason::kTargetMismatch);
    }
    const RoomId room = std::get<RoomTarget>(context.target).room;
    if (!room.valid() || !context.nav.hasRoom(room)) {
      return invalidContext(InvalidContextReason::kUnknownRoom);
    }
    search.goal.push_back(Predicate{InRoomPredicate{room}});
    break;
  }
  case ObjectiveType::kInvestigate: {
    if (!std::holds_alternative<PointTarget>(context.target)) {
      return invalidContext(InvalidContextReason::kTargetMismatch);
    }
    const std::optional<RoomId> room =
        roomContaining(context.world, std::get<PointTarget>(context.target).point);
    if (!room.has_value()) {
      return invalidContext(InvalidContextReason::kPointOutsideRooms);
    }
    if (!context.nav.hasRoom(*room)) {
      return invalidContext(InvalidContextReason::kUnknownRoom);
    }
    search.goal.push_back(Predicate{InRoomPredicate{*room}});
    break;
  }
  case ObjectiveType::kFollow: {
    if (!std::holds_alternative<EntityTarget>(context.target)) {
      return invalidContext(InvalidContextReason::kTargetMismatch);
    }
    const EntityId entity = std::get<EntityTarget>(context.target).entity;
    // Knowledge-gated: the target's *known* position at grounding
    // (actions.md's provisional semantics). Unknown entity — the
    // "SIM-025's no-plan" case objectives.md names — is a plan-level
    // truth, not malformed input (D7).
    const KnownEntity *belief =
        findKnownEntity(context.world, context.planner, entity);
    if (belief == nullptr || !belief->lastKnownRoom.valid()) {
      PlanResult result = noPlan(NoPlanReason::kGoalUnsatisfiable);
      result.diagnostics.entity = entity;
      return result;
    }
    search.haveFollowEntity = true;
    search.followEntity = entity;
    search.followBelievedRoom = belief->lastKnownRoom;
    search.goal.push_back(Predicate{InRoomPredicate{belief->lastKnownRoom}});
    break;
  }
  case ObjectiveType::kStay: {
    if (!std::holds_alternative<StayTarget>(context.target)) {
      return invalidContext(InvalidContextReason::kTargetMismatch);
    }
    // Hold position: the goal is the planner's current room — already
    // true at entry, so the plan is empty (D5's already-satisfied case).
    search.goal.push_back(Predicate{InRoomPredicate{agent->room}});
    break;
  }
  case ObjectiveType::kAvoidArea: {
    if (!std::holds_alternative<AreaTarget>(context.target)) {
      return invalidContext(InvalidContextReason::kTargetMismatch);
    }
    // The vocabulary deferral (D5): no predicate expresses "outside the
    // area"; the deferral is named in the result, not silent.
    return noPlan(NoPlanReason::kGoalUnsupported);
  }
  case ObjectiveType::kAttack: {
    if (!std::holds_alternative<AttackTarget>(context.target)) {
      return invalidContext(InvalidContextReason::kTargetMismatch);
    }
    const EntityId entity = std::get<AttackTarget>(context.target).entity;
    // Knowledge-gated like kFollow: the target must be known with a
    // valid believed room — unknown is a plan-level truth (D7), not
    // malformed input (the kFollow precedent).
    const KnownEntity *belief =
        findKnownEntity(context.world, context.planner, entity);
    if (belief == nullptr || !belief->lastKnownRoom.valid()) {
      PlanResult result = noPlan(NoPlanReason::kGoalUnsatisfiable);
      result.diagnostics.entity = entity;
      return result;
    }
    // SIM-044: the goal is kAttack's own effect — the search grounds
    // kAttack(entity) (its preconditions read the knowledge lens: the
    // belief holds, the believed room equals the simulated room) and
    // the +kAttacked effect satisfies it. The entity binding rides the
    // follow-entity slot — the search's one kEntity binding (the
    // goal-driven binding's provisional semantics, §3.3) — and the
    // assumption records the belief the mapping consulted, exactly as
    // kFollow does (the stale-assumption replan then guards the
    // attack's position premise).
    search.haveFollowEntity = true;
    search.followEntity = entity;
    search.followBelievedRoom = belief->lastKnownRoom;
    search.goal.push_back(Predicate{AttackedPredicate{entity}});
    break;
  }
  case ObjectiveType::kRetreat: {
    if (!std::holds_alternative<RetreatTarget>(context.target)) {
      return invalidContext(InvalidContextReason::kTargetMismatch);
    }
    const EntityId retreatEntity =
        std::get<RetreatTarget>(context.target).entity;
    // SIM-044 D7's destination policy: the LOWEST-RoomId
    // navigation-adjacent room of the agent's current room that is NOT
    // the target's believed room (deterministic — the (distance,
    // RoomId) tie-break posture's RoomId ordering; belief-vs-truth
    // holds: the threat flees from where it BELIEVES the target is).
    // A null/invalid belief forbids no room.
    RoomId forbidden;
    bool haveForbidden = false;
    if (const KnownEntity *belief =
            findKnownEntity(context.world, context.planner, retreatEntity)) {
      if (belief->lastKnownRoom.valid()) {
        forbidden = belief->lastKnownRoom;
        haveForbidden = true;
      }
    }
    RoomId destination;
    bool found = false;
    for (const NavigationEdge &edge : context.nav.edges(agent->room)) {
      if (haveForbidden && edge.to == forbidden) {
        continue; // The target's room: not a destination.
      }
      if (!found || edge.to < destination) {
        destination = edge.to;
        found = true;
      }
    }
    if (!found) {
      // The leaf-room edge: no adjacent room qualifies → fail-closed,
      // honest (the kTransient abandonment resolves the hold, D7).
      PlanResult result = noPlan(NoPlanReason::kGoalUnsatisfiable);
      result.diagnostics.entity = retreatEntity;
      return result;
    }
    search.goal.push_back(Predicate{InRoomPredicate{destination}});
    break;
  }
  case ObjectiveType::kHide: {
    if (!std::holds_alternative<HideTarget>(context.target)) {
      return invalidContext(InvalidContextReason::kTargetMismatch);
    }
    // SIM-045: the agent is its own target — the goal is the acting
    // agent's own concealment state (self-state: no entity binding, no
    // knowledge gate, no room reading). The plan is [kHide] — or empty
    // when the agent is already hidden (the initial state's concealment
    // flag reads the real ConcealmentState, so the already-satisfied
    // check below answers that naturally — the kStay empty-plan
    // sibling).
    search.goal.push_back(Predicate{HiddenPredicate{}});
    break;
  }
  case ObjectiveType::kSearchArea: {
    if (!std::holds_alternative<SearchAreaTarget>(context.target)) {
      return invalidContext(InvalidContextReason::kTargetMismatch);
    }
    // SIM-045: the searched point reduces to its containing room — the
    // kInvestigate mapping's roomContaining validation verbatim (point
    // outside every room → kPointOutsideRooms; a room navigation does
    // not know → kUnknownRoom; both fail-closed, honest).
    const std::optional<RoomId> room =
        roomContaining(context.world,
                       std::get<SearchAreaTarget>(context.target).point);
    if (!room.has_value()) {
      return invalidContext(InvalidContextReason::kPointOutsideRooms);
    }
    if (!context.nav.hasRoom(*room)) {
      return invalidContext(InvalidContextReason::kUnknownRoom);
    }
    // No entity binding (the kAttack precedent's contrast, deliberate):
    // the search contest picks its contenders at execution — the room's
    // concealment population is truth, and truth is re-read at the
    // executor, not frozen in the plan (D5). The goal is kSearch's own
    // effect: the room has been searched; the plan composes as
    // [kMove(room)?, kSearch] — the move leg only when the room is not
    // the agent's (the search grounds against the simulated state, its
    // effect binding the room the agent is in).
    search.goal.push_back(Predicate{SearchedPredicate{*room}});
    break;
  }
  default:
    // kCount — the sentinel answers fail-closed, as an unsupported goal.
    return noPlan(NoPlanReason::kGoalUnsupported);
  }

  // 3. Already satisfied? The goal holds in the initial state: success
  //    with an empty plan (D5) — the assumptions still record the belief
  //    the mapping consulted.
  {
    SimState initial;
    initial.room = agent->room;
    const MovementState *mv = findMovement(context.world, context.planner);
    initial.moving = (mv != nullptr && mv->status == MovementStatus::kMoving);
    // SIM-045: the same own-state initialisation runSearch starts from
    // (the concealment flag reads the REAL ConcealmentState) — the
    // already-satisfied check must see the same truth the search does.
    const ConcealmentState *concealment =
        findConcealment(context.world, context.planner);
    initial.hidden = (concealment != nullptr && concealment->hidden);
    if (goalSatisfied(context, initial, search.goal)) {
      return search.success({}, 0.0f);
    }
  }

  // 4. The kNoRoute pre-check (D6/D7): the goal rooms, checked for
  //    reachability *allowing every closed door to be opened* (locked
  //    doors are never relaxed — navigation's policy). A goal room
  //    unreachable under that view is unreachable full stop, whatever
  //    the search does.
  for (const Predicate &p : search.goal) {
    if (const InRoomPredicate *inRoom = std::get_if<InRoomPredicate>(&p)) {
      if (inRoom->room == agent->room) continue;
      std::map<RoomId, double> openable;
      routeDistances(context, agent->room, nullptr, openable);
      if (openable.find(inRoom->room) == openable.end()) {
        PlanResult result = noPlan(NoPlanReason::kNoRoute);
        result.diagnostics.room = inRoom->room;
        return result;
      }
    }
  }

  // 5. The search itself.
  return runSearch(search);
}

} // namespace barricade
