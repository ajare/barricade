// ---------------------------------------------------------------------------
// SIM-025: the [planner] suite.
//
// System-tier tests (proposal §6): real WorldStates with compiled
// blueprints, real KnowledgeBases populated through the shipped belief
// path, real NavigationGraphs — the planner is exercised end to end
// through its public entry, GOAPPlanner::plan.
//
// The ten areas follow the proposal's verification plan: goal mapping,
// reachability + cost refinement, door plans, no-plan clarity, no
// omniscience, determinism, invalid-context distinctness, simulated-state
// semantics, registry integration, purity.
//
// Fixture layout convention (the test_knowledge/test_navigation shapes):
// roomSquare(dx, dy) is a CCW 10×10 square; edges in ring order are
// 0 bottom, 1 right, 2 top, 3 left. A chain A—B—C along +x shares walls
// through doors authored on each room's right edge at t = 0.5. Compile
// resets every door to kClosed (the compile rule), so "closed" is the
// default and tests open explicitly.
// ---------------------------------------------------------------------------

#include "barricade/world/goap_planner.hpp"

#include <catch.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/objective.hpp"

using namespace barricade;

namespace {

// ---------------------------------------------------------------------------
// Shape fixtures (the test_knowledge.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy).
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

RoomDefinition makeRoom(const std::vector<Vec2> &vertices,
                        const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  return std::move(*def);
}

RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name = "room") {
  const RoomDefinition def = makeRoom(vertices, name);
  RoomId id;
  REQUIRE(world.blueprint().addRoom(def, id) == Status::kOk);
  return id;
}

AgentDefinitionId addDefinition(WorldState &world,
                                const std::string &name = "Guard") {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(CharacterDefinition{name, CharacterProperties{}},
                               id) == Status::kOk);
  return id;
}

CharacterId spawnGuard(WorldState &world, AgentDefinitionId def, RoomId room,
                       Vec2 position) {
  CharacterId id;
  REQUIRE(spawnCharacter(world, def, room, position, id) == Status::kOk);
  return id;
}

/// Seed one belief through the shipped path: publish + resolve. The tests
/// are about what the planner reads from the KnowledgeBase, so the belief
/// is real, not component surgery.
void seedBelief(WorldState &world, CharacterId observer, CharacterId observed,
                RoomId room, Vec2 position) {
  world.events().publish(
      ObservationMade{Observation{observer, observed, room, position,
                                  SimTimePoint{},
                                  kDefaultObservationConfidence,
                                  ObservationKind::kSameRoom}});
  world.events().resolve(world);
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// The chain world: A —(door AB)— B —(door BC)— C, every door kClosed
/// after compile; the planner spawns in A. Doors are opened explicitly
/// (openDoor is the validate-once kClosed → kOpen transition).
struct ChainWorld {
  WorldState world;
  NavigationGraph nav;
  RoomId a;
  RoomId b;
  RoomId c;
  AgentDefinitionId guard;
  CharacterId planner;

  ChainWorld() {
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    c = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(b, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // The belief path: without the subscriber, published observations
    // evaporate (the bus keeps no history) and seedBelief seeds nothing.
    installKnowledge(world);
    nav = NavigationGraph::build(world.environment());
    guard = addDefinition(world);
    planner = spawnGuard(world, guard, a, {3.0f, 5.0f});
  }

  void openAB() {
    REQUIRE(world.environment().openDoor(a, 1, 0.5f) == Status::kOk);
  }
  void openBC() {
    REQUIRE(world.environment().openDoor(b, 1, 0.5f) == Status::kOk);
  }
};

/// The parallel-door world: A and B share a wall carrying **two** doors
/// (t = 0.3 and t = 0.7, both closed after compile). The equal-cost plans
/// through each door pin the frontier's (cost, steps) total order.
struct ParallelWorld {
  WorldState world;
  NavigationGraph nav;
  RoomId a;
  RoomId b;
  AgentDefinitionId guard;
  CharacterId planner;

  ParallelWorld() {
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.3f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(a, 1, 0.7f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    nav = NavigationGraph::build(world.environment());
    guard = addDefinition(world);
    planner = spawnGuard(world, guard, a, {3.0f, 5.0f});
  }
};

/// The isolated-room world: the chain A—B plus room I with **no doors** —
/// a graph vertex with no edges, unreachable under every view (the
/// kNoRoute construction; kLocked is unreachable through the public API,
/// so an isolated room is the no-route shape).
struct IsolatedWorld {
  WorldState world;
  NavigationGraph nav;
  RoomId a;
  RoomId b;
  RoomId isolated;
  AgentDefinitionId guard;
  CharacterId planner;

  IsolatedWorld() {
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    isolated = addRoom(world, roomSquare(40.0f, 0.0f), "I");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    nav = NavigationGraph::build(world.environment());
    guard = addDefinition(world);
    planner = spawnGuard(world, guard, a, {3.0f, 5.0f});
  }
};

// ---------------------------------------------------------------------------
// Context + result helpers
// ---------------------------------------------------------------------------

PlanningContext ctxFor(const WorldState &world, const NavigationGraph &nav,
                       CharacterId planner, ObjectiveType type,
                       const ObjectiveTarget &target,
                       PlanningBounds bounds = PlanningBounds{}) {
  return PlanningContext{world, nav, planner, type, target, ObjectiveId{},
                         bounds};
}

PlanningContext ctxFor(const ChainWorld &fx, ObjectiveType type,
                       const ObjectiveTarget &target,
                       PlanningBounds bounds = PlanningBounds{}) {
  return ctxFor(fx.world, fx.nav, fx.planner, type, target, bounds);
}

RoomId roomOf(const ActionParameter &parameter) {
  REQUIRE(parameter.index() == 0); // RoomParameter
  return std::get<RoomParameter>(parameter).room;
}

DoorRef doorOf(const ActionParameter &parameter) {
  REQUIRE(parameter.index() == 1); // DoorParameter
  return std::get<DoorParameter>(parameter).door;
}

/// Builtin ids are pinned (SIM-024: install order fixes ids 1..6): no
/// minimal plan carries the timing sink or the stop.
void requireNoFillerSteps(const Plan &plan) {
  for (const PlannedAction &step : plan.steps) {
    REQUIRE(step.action.raw() != 4); // kWait
    REQUIRE(step.action.raw() != 6); // kStop
  }
}

/// Field-for-field result equality — the determinism pin (proposal §6
/// test 6): status, plan (objective, steps with payloads and costs, total,
/// assumptions) and diagnostics.
bool resultsEqual(const PlanResult &x, const PlanResult &y) {
  if (x.status != y.status) return false;
  if (x.plan.has_value() != y.plan.has_value()) return false;
  if (x.diagnostics.noPlan != y.diagnostics.noPlan) return false;
  if (x.diagnostics.invalid != y.diagnostics.invalid) return false;
  if (x.diagnostics.room != y.diagnostics.room) return false;
  if (x.diagnostics.entity != y.diagnostics.entity) return false;
  if (x.diagnostics.stuckGoal != y.diagnostics.stuckGoal) return false;
  if (!x.plan.has_value()) return true;
  const Plan &p = *x.plan;
  const Plan &q = *y.plan;
  if (p.objective.raw() != q.objective.raw()) return false;
  if (p.totalCost != q.totalCost) return false;
  if (p.steps.size() != q.steps.size()) return false;
  for (std::size_t i = 0; i < p.steps.size(); ++i) {
    const PlannedAction &sa = p.steps[i];
    const PlannedAction &sb = q.steps[i];
    if (sa.action.raw() != sb.action.raw()) return false;
    if (sa.cost != sb.cost) return false;
    if (sa.parameter.index() != sb.parameter.index()) return false;
    switch (sa.parameter.index()) {
    case 0:
      if (std::get<RoomParameter>(sa.parameter).room !=
          std::get<RoomParameter>(sb.parameter).room) {
        return false;
      }
      break;
    case 1: {
      const DoorRef da = std::get<DoorParameter>(sa.parameter).door;
      const DoorRef db = std::get<DoorParameter>(sb.parameter).door;
      if (da.room != db.room || da.edgeIndex != db.edgeIndex || da.t != db.t) {
        return false;
      }
      break;
    }
    case 2:
      if (std::get<EntityParameter>(sa.parameter).entity !=
          std::get<EntityParameter>(sb.parameter).entity) {
        return false;
      }
      break;
    default:
      break; // NoParameter
    }
  }
  if (p.assumptions.size() != q.assumptions.size()) return false;
  for (std::size_t i = 0; i < p.assumptions.size(); ++i) {
    if (p.assumptions[i].kind != q.assumptions[i].kind) return false;
    if (p.assumptions[i].entity != q.assumptions[i].entity) return false;
    if (p.assumptions[i].room != q.assumptions[i].room) return false;
  }
  return true;
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Goal mapping (D5): all five objective types
// ---------------------------------------------------------------------------

TEST_CASE("Planner: the goal mapping covers all five objective types",
          "[planner]") {
  ChainWorld fx;
  fx.openAB();
  fx.openBC();

  // kMoveToLocation -> kInRoom{room}: one grounded move.
  const RoomTarget toB{fx.b};
  PlanResult r =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toB));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.size() == 1);
  REQUIRE(roomOf(r.plan->steps[0].parameter) == fx.b);

  // kStay: the goal is the current room — already satisfied, empty plan.
  const StayTarget stay{};
  r = GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kStay, stay));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.empty());
  REQUIRE(r.plan->totalCost == 0.0f);

  // kInvestigate: the point reduces to the room containing it.
  const PointTarget inside{{15.0f, 5.0f}}; // strictly inside B
  r = GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kInvestigate, inside));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.size() == 1);
  REQUIRE(roomOf(r.plan->steps[0].parameter) == fx.b);

  // kFollow: provisional semantics — the goal is the target's *known*
  // room; the assumption names the belief the plan rests on.
  const CharacterId target =
      spawnGuard(fx.world, fx.guard, fx.b, {13.0f, 5.0f});
  seedBelief(fx.world, fx.planner, target, fx.b, {13.0f, 5.0f});
  const EntityTarget follow{target};
  r = GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kFollow, follow));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.size() == 1);
  REQUIRE(roomOf(r.plan->steps[0].parameter) == fx.b);
  REQUIRE(r.plan->assumptions.size() == 1);
  REQUIRE(r.plan->assumptions[0].kind == AssumptionKind::kEntity);
  REQUIRE(r.plan->assumptions[0].entity == target);
  REQUIRE(r.plan->assumptions[0].room == fx.b);

  // kAvoidArea: the vocabulary deferral — named in the result, not silent.
  const AreaTarget avoid{{25.0f, 5.0f}, 3.0f};
  r = GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kAvoidArea, avoid));
  REQUIRE(r.status == PlanStatus::kNoPlan);
  REQUIRE(r.diagnostics.noPlan == NoPlanReason::kGoalUnsupported);

  // Type/target disagreement: a hand-built context fails closed.
  r = GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, follow));
  REQUIRE(r.status == PlanStatus::kInvalidContext);
  REQUIRE(r.diagnostics.invalid == InvalidContextReason::kTargetMismatch);
}

// ---------------------------------------------------------------------------
// 2. Reachability (AC1) + the move-cost refinement obligation
// ---------------------------------------------------------------------------

TEST_CASE("Planner: finds plans for reachable objectives; move cost is the "
          "route, not the nominal",
          "[planner]") {
  ChainWorld fx;
  fx.openAB();
  fx.openBC();

  // Adjacent goal: one move step; cost = the route's length (1 edge).
  const RoomTarget toB{fx.b};
  PlanResult r =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toB));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.size() == 1);
  REQUIRE(r.plan->steps[0].action.raw() == 1); // the builtin kMove
  REQUIRE(roomOf(r.plan->steps[0].parameter) == fx.b);
  REQUIRE(r.plan->steps[0].cost == 1.0f);
  REQUIRE(r.plan->totalCost == 1.0f);
  requireNoFillerSteps(*r.plan);

  // Multi-hop: route compression — one step whose cost is the *route*,
  // two edges. The nominal 1.0 estimate would make this 1.0: the
  // refinement obligation (SIM-024 D5), pinned numerically.
  const RoomTarget toC{fx.c};
  r = GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toC));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.size() == 1);
  REQUIRE(roomOf(r.plan->steps[0].parameter) == fx.c);
  REQUIRE(r.plan->steps[0].cost == 2.0f);
  REQUIRE(r.plan->totalCost == 2.0f);

  // Already satisfied: success with an empty plan, zero cost.
  REQUIRE(setLocation(fx.world, fx.planner, fx.b, {13.0f, 5.0f}) ==
          Status::kOk);
  r = GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toB));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.empty());
  REQUIRE(r.plan->totalCost == 0.0f);
}

// ---------------------------------------------------------------------------
// 3. Door plans (D6): closed doors force explicit open-door steps
// ---------------------------------------------------------------------------

TEST_CASE("Planner: a closed door on the only route forces an explicit "
          "open-door step",
          "[planner]") {
  ChainWorld fx; // both doors closed after compile
  fx.openBC();   // B—C open; A—B closed

  const RoomTarget toC{fx.c};
  PlanResult r =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toC));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.size() == 2);

  // Step 0: open door AB — the builtin kOpenDoor (id 2), grounded at the
  // door's authoring coordinates (SIM-027 resolves via findDoor).
  REQUIRE(r.plan->steps[0].action.raw() == 2);
  const DoorRef ab = doorOf(r.plan->steps[0].parameter);
  REQUIRE(ab.room == fx.a);
  REQUIRE(ab.edgeIndex == 1);
  REQUIRE(ab.t == 0.5f);

  // Step 1: move to C — feasible only because the plan opened the door
  // (the simulated view flips); the route spans A→B→C.
  REQUIRE(r.plan->steps[1].action.raw() == 1);
  REQUIRE(roomOf(r.plan->steps[1].parameter) == fx.c);
  REQUIRE(r.plan->steps[1].cost == 2.0f); // two edges under the view
  REQUIRE(r.plan->totalCost == 3.0f);     // open 1.0 + route 2.0
  requireNoFillerSteps(*r.plan);

  // Open the door first: the plan shrinks to the move alone — no open
  // step, cost drops (the second plan reflects the new world state).
  fx.openAB();
  r = GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toC));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.size() == 1);
  REQUIRE(r.plan->steps[0].action.raw() == 1);
  REQUIRE(r.plan->totalCost == 2.0f);
}

// ---------------------------------------------------------------------------
// 4. No-plan clarity (AC2): every reason code, decisively
// ---------------------------------------------------------------------------

TEST_CASE("Planner: impossible objectives produce a clear, reason-coded "
          "no-plan",
          "[planner]") {
  // kNoRoute: the goal room has no edges — unreachable even allowing
  // every closed door to be opened (the openable-view pre-check).
  {
    IsolatedWorld fx;
    const RoomTarget toI{fx.isolated};
    const PlanResult r =
        GOAPPlanner::plan(ctxFor(fx.world, fx.nav, fx.planner,
                                 ObjectiveType::kMoveToLocation, toI));
    REQUIRE(r.status == PlanStatus::kNoPlan);
    REQUIRE(r.diagnostics.noPlan == NoPlanReason::kNoRoute);
    REQUIRE(r.diagnostics.room == fx.isolated);
    REQUIRE_FALSE(r.plan.has_value());
  }

  // kGoalUnsatisfiable: the follow target was never observed — the
  // "SIM-025's no-plan" case objectives.md names (D5/D7).
  {
    ChainWorld fx;
    const CharacterId target =
        spawnGuard(fx.world, fx.guard, fx.b, {13.0f, 5.0f});
    const EntityTarget follow{target};
    const PlanResult r =
        GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kFollow, follow));
    REQUIRE(r.status == PlanStatus::kNoPlan);
    REQUIRE(r.diagnostics.noPlan == NoPlanReason::kGoalUnsatisfiable);
    REQUIRE(r.diagnostics.entity == target);
  }

  // kGoalUnsupported: the kAvoidArea deferral (test 1 pins the reason;
  // here the payload check — no room/entity is meaningful, the status is
  // no-plan, not invalid).
  {
    ChainWorld fx;
    const AreaTarget avoid{{25.0f, 5.0f}, 3.0f};
    const PlanResult r =
        GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kAvoidArea, avoid));
    REQUIRE(r.status == PlanStatus::kNoPlan);
    REQUIRE(r.diagnostics.noPlan == NoPlanReason::kGoalUnsupported);
  }

  // kDepthLimit: the step cap below the plan's length — the search
  // terminates decisively (a 4-step door plan needs the cap at 1).
  {
    ChainWorld fx; // both doors closed: goal C needs [open, move, open, move]
    const RoomTarget toC{fx.c};
    const PlanResult r = GOAPPlanner::plan(
        ctxFor(fx, ObjectiveType::kMoveToLocation, toC,
               PlanningBounds{1, 4096}));
    REQUIRE(r.status == PlanStatus::kNoPlan);
    REQUIRE(r.diagnostics.noPlan == NoPlanReason::kDepthLimit);
  }

  // kDepthLimit: the state cap — the start state fills the budget, the
  // first successor ends the search.
  {
    ChainWorld fx;
    fx.openAB();
    const RoomTarget toC{fx.c};
    const PlanResult r = GOAPPlanner::plan(
        ctxFor(fx, ObjectiveType::kMoveToLocation, toC,
               PlanningBounds{32, 1}));
    REQUIRE(r.status == PlanStatus::kNoPlan);
    REQUIRE(r.diagnostics.noPlan == NoPlanReason::kDepthLimit);
  }

  // kNoActions is *not* shipped: the registry only grows (SIM-024's
  // store contract), so an empty registry is unconstructable — the
  // reason code would be noise the house rule rejects. Recorded in the
  // proposal's §7.2.
}

// ---------------------------------------------------------------------------
// 5. No omniscience (AC3): belief, never authoritative state
// ---------------------------------------------------------------------------

TEST_CASE("Planner: plans use the agent's knowledge, not omniscient "
          "information",
          "[planner]") {
  ChainWorld fx;
  fx.openAB();
  const CharacterId target =
      spawnGuard(fx.world, fx.guard, fx.b, {13.0f, 5.0f});
  seedBelief(fx.world, fx.planner, target, fx.b, {13.0f, 5.0f});

  // The target moves: truth is C now; belief still says B.
  REQUIRE(setLocation(fx.world, target, fx.c, {23.0f, 5.0f}) == Status::kOk);
  REQUIRE(findKnownEntity(fx.world, fx.planner, target)->lastKnownRoom ==
          fx.b);
  REQUIRE(findAgent(fx.world, target)->room == fx.c);

  // The follow plan aims at the *believed* room — the omniscient plan
  // would aim at C.
  const EntityTarget follow{target};
  const PlanResult r =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kFollow, follow));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.size() == 1);
  REQUIRE(roomOf(r.plan->steps[0].parameter) == fx.b);
  REQUIRE(roomOf(r.plan->steps[0].parameter) != fx.c);

  // Bystander invariance: an unrelated entity's position never enters a
  // plan. Move a bystander into the goal room; the plan is identical.
  const CharacterId bystander =
      spawnGuard(fx.world, fx.guard, fx.c, {25.0f, 5.0f});
  const RoomTarget toB{fx.b};
  const PlanResult before =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toB));
  REQUIRE(setLocation(fx.world, bystander, fx.b, {15.0f, 5.0f}) ==
          Status::kOk);
  const PlanResult after =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toB));
  REQUIRE(before.status == PlanStatus::kSuccess);
  REQUIRE(resultsEqual(before, after));
}

// ---------------------------------------------------------------------------
// 6. Determinism (AC4): same context, twin worlds, pinned tie-breaks
// ---------------------------------------------------------------------------

TEST_CASE("Planner: results are deterministic for the same context",
          "[planner]") {
  ChainWorld fx;
  fx.openAB();
  const RoomTarget toB{fx.b};
  const PlanningContext ctx = ctxFor(fx, ObjectiveType::kMoveToLocation, toB);

  // Same context twice: byte-identical results.
  const PlanResult r1 = GOAPPlanner::plan(ctx);
  const PlanResult r2 = GOAPPlanner::plan(ctx);
  REQUIRE(r1.status == PlanStatus::kSuccess);
  REQUIRE(resultsEqual(r1, r2));

  // Twin worlds: independent WorldStates, identical construction order
  // (room ids issue identically — pinned), identical plans.
  ChainWorld twin;
  twin.openAB();
  REQUIRE(twin.a == fx.a);
  REQUIRE(twin.b == fx.b);
  const RoomTarget twinB{twin.b};
  const PlanResult r3 =
      GOAPPlanner::plan(ctxFor(twin, ObjectiveType::kMoveToLocation, twinB));
  REQUIRE(resultsEqual(r1, r3));

  // Parallel doors: two equal-cost plans (via either door); the
  // (cost, steps) total order pins the choice — the lower door address
  // (t = 0.3) wins, every time.
  ParallelWorld fx2;
  const RoomTarget toB2{fx2.b};
  const PlanResult p1 =
      GOAPPlanner::plan(ctxFor(fx2.world, fx2.nav, fx2.planner,
                               ObjectiveType::kMoveToLocation, toB2));
  const PlanResult p2 =
      GOAPPlanner::plan(ctxFor(fx2.world, fx2.nav, fx2.planner,
                               ObjectiveType::kMoveToLocation, toB2));
  REQUIRE(p1.status == PlanStatus::kSuccess);
  REQUIRE(p1.plan->steps.size() == 2);
  REQUIRE(doorOf(p1.plan->steps[0].parameter).t == 0.3f);
  REQUIRE(roomOf(p1.plan->steps[1].parameter) == fx2.b);
  REQUIRE(p1.plan->totalCost == 2.0f);
  REQUIRE(resultsEqual(p1, p2));
}

// ---------------------------------------------------------------------------
// 7. Invalid-context distinctness (D7): malformed input, never no-plan
// ---------------------------------------------------------------------------

TEST_CASE("Planner: invalid contexts are distinct from no-plan results",
          "[planner]") {
  ChainWorld fx;
  const RoomTarget toB{fx.b};

  // An invalid planner token.
  {
    const PlanningContext ctx =
        ctxFor(fx.world, fx.nav, CharacterId{}, ObjectiveType::kMoveToLocation,
               toB);
    const PlanResult r = GOAPPlanner::plan(ctx);
    REQUIRE(r.status == PlanStatus::kInvalidContext);
    REQUIRE(r.diagnostics.invalid == InvalidContextReason::kUnknownAgent);
  }

  // A live entity that is not an agent (no AgentState).
  {
    const EntityId plain = fx.world.entities().create();
    const PlanningContext ctx = ctxFor(
        fx.world, fx.nav, CharacterId(plain.raw()),
        ObjectiveType::kMoveToLocation, toB);
    const PlanResult r = GOAPPlanner::plan(ctx);
    REQUIRE(r.status == PlanStatus::kInvalidContext);
    REQUIRE(r.diagnostics.invalid == InvalidContextReason::kUnknownAgent);
  }

  // An unknown target room (valid id, not a graph vertex).
  {
    const RoomTarget bogus{RoomId(0xDEADBEEULL)};
    const PlanResult r =
        GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, bogus));
    REQUIRE(r.status == PlanStatus::kInvalidContext);
    REQUIRE(r.diagnostics.invalid == InvalidContextReason::kUnknownRoom);
  }

  // An empty graph: every room answers unknown.
  {
    const NavigationGraph empty;
    const PlanningContext ctx =
        ctxFor(fx.world, empty, fx.planner, ObjectiveType::kMoveToLocation,
               toB);
    const PlanResult r = GOAPPlanner::plan(ctx);
    REQUIRE(r.status == PlanStatus::kInvalidContext);
    REQUIRE(r.diagnostics.invalid == InvalidContextReason::kUnknownRoom);
  }

  // A point in no room (strict-interior semantics: (100, 100) is outside
  // every ring; a point on a wall answers the same way).
  {
    const PointTarget outside{{100.0f, 100.0f}};
    const PlanResult r =
        GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kInvestigate, outside));
    REQUIRE(r.status == PlanStatus::kInvalidContext);
    REQUIRE(r.diagnostics.invalid == InvalidContextReason::kPointOutsideRooms);

    const PointTarget onWall{{10.0f, 5.0f}}; // the A|B shared wall
    const PlanResult w =
        GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kInvestigate, onWall));
    REQUIRE(w.status == PlanStatus::kInvalidContext);
    REQUIRE(w.diagnostics.invalid == InvalidContextReason::kPointOutsideRooms);
  }

  // The distinction runs both ways: kAvoidArea is a *no-plan* (the
  // context is meaningful; the goal is unsupported), never invalid.
  {
    const AreaTarget avoid{{25.0f, 5.0f}, 3.0f};
    const PlanResult r =
        GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kAvoidArea, avoid));
    REQUIRE(r.status == PlanStatus::kNoPlan);
  }
}

// ---------------------------------------------------------------------------
// 8. Simulated-state semantics (§3.5): functional kInRoom, exclusivity,
//    no arrival clearing, no filler steps
// ---------------------------------------------------------------------------

TEST_CASE("Planner: simulated state advances correctly through a plan",
          "[planner]") {
  // A—B open, B—C closed: the plan [move(B), open(BC), move(C)] is
  // feasible only because move(B) *replaced* the simulated room — the
  // open step's kAtDoor(BC) precondition evaluates against B. A stale-
  // room leak (non-functional kInRoom) makes the goal unreachable.
  ChainWorld fx;
  fx.openAB();
  const RoomTarget toC{fx.c};
  const PlanResult r =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toC));
  REQUIRE(r.status == PlanStatus::kSuccess);
  REQUIRE(r.plan->steps.size() == 3);
  REQUIRE(r.plan->steps[0].action.raw() == 1); // move
  REQUIRE(roomOf(r.plan->steps[0].parameter) == fx.b);
  REQUIRE(r.plan->steps[1].action.raw() == 2); // open door
  const DoorRef bc = doorOf(r.plan->steps[1].parameter);
  REQUIRE(bc.room == fx.b);
  REQUIRE(bc.edgeIndex == 1);
  REQUIRE(bc.t == 0.5f);
  REQUIRE(r.plan->steps[2].action.raw() == 1); // move
  REQUIRE(roomOf(r.plan->steps[2].parameter) == fx.c);
  REQUIRE(r.plan->totalCost == 3.0f); // 1.0 + 1.0 + 1.0
  requireNoFillerSteps(*r.plan);

  // Door-pair exclusivity: the door is opened exactly once — no
  // double-open, no close-after-open churn (the override map holds one
  // truth per door; the reopened precondition gate excludes repeats).
  int openSteps = 0;
  for (const PlannedAction &step : r.plan->steps) {
    if (step.action.raw() == 2 &&
        doorOf(step.parameter).room == fx.b) {
      ++openSteps;
    }
  }
  REQUIRE(openSteps == 1);

  // kMoving bookkeeping (D4): no M2 goal requires ¬kMoving, so no plan
  // carries a trailing kStop, and an idle planner never gains one (its
  // precondition, kMoving, excludes it). requireNoFillerSteps above
  // pins both for every plan this suite produces.
}

// ---------------------------------------------------------------------------
// 9. Registry integration: the planner consumes the registry, not a table
// ---------------------------------------------------------------------------

TEST_CASE("Planner: plans reference the world's registry, custom definitions "
          "included",
          "[planner]") {
  ChainWorld fx;
  fx.openAB();
  const RoomTarget toB{fx.b};
  const PlanResult r =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toB));
  REQUIRE(r.status == PlanStatus::kSuccess);

  // Every step resolves through the world's registry; the definition's
  // kind matches the step's role; builtin ids are the install order.
  for (const PlannedAction &step : r.plan->steps) {
    const ActionDefinition *def = fx.world.actions().get(step.action);
    REQUIRE(def != nullptr);
    REQUIRE(def->kind == ActionKind::kMove);
    REQUIRE(step.action.raw() == 1);
  }

  // A custom definition is searched like a builtin: its estimate flows
  // into the search. A cheap custom open-door (id 10, cost 0.5) beats
  // the builtin (id 2, cost 1.0) on the closed-door chain — observable
  // proof the planner iterates the registry and consumes its data.
  ActionDefinition cheap;
  cheap.kind = ActionKind::kOpenDoor;
  cheap.estimatedDuration = SimDuration{1};
  cheap.estimatedCost = 0.5f;
  cheap.interruptionPolicy = ActionInterruptionPolicy::kUninterruptible;

  ChainWorld fx2; // both doors closed
  ActionId customId;
  REQUIRE(fx2.world.actions().add(cheap, customId) == Status::kOk);
  REQUIRE(customId.raw() == 10); // SIM-045 grew the builtin nine

  const RoomTarget toB2{fx2.b};
  const PlanResult r2 =
      GOAPPlanner::plan(ctxFor(fx2, ObjectiveType::kMoveToLocation, toB2));
  REQUIRE(r2.status == PlanStatus::kSuccess);
  REQUIRE(r2.plan->steps.size() == 2);
  REQUIRE(r2.plan->steps[0].action.raw() == customId.raw()); // the cheap one
  REQUIRE(r2.plan->steps[0].cost == 0.5f);
  REQUIRE(r2.plan->steps[1].action.raw() == 1); // builtin move
  REQUIRE(r2.plan->totalCost == 1.5f);          // 0.5 + 1.0

  // Without the custom definition, the builtin open wins by default:
  // the same scenario costs 2.0 with ids 2 then 1.
  ChainWorld fx3;
  const PlanResult r3 =
      GOAPPlanner::plan(ctxFor(fx3, ObjectiveType::kMoveToLocation, toB2));
  REQUIRE(r3.status == PlanStatus::kSuccess);
  REQUIRE(r3.plan->steps.size() == 2);
  REQUIRE(r3.plan->steps[0].action.raw() == 2);
  REQUIRE(r3.plan->steps[1].action.raw() == 1);
  REQUIRE(r3.plan->totalCost == 2.0f);
}

// ---------------------------------------------------------------------------
// 10. Purity: planning mutates nothing
// ---------------------------------------------------------------------------

TEST_CASE("Planner: planning mutates nothing", "[planner]") {
  ChainWorld fx;
  fx.openAB();
  const CharacterId target =
      spawnGuard(fx.world, fx.guard, fx.b, {13.0f, 5.0f});
  seedBelief(fx.world, fx.planner, target, fx.b, {13.0f, 5.0f});

  // Snapshot: the agents' states, every door's status, the clock, and
  // the belief log.
  const auto snapshotAgents = [&]() {
    std::vector<std::pair<RoomId, Vec2>> out;
    for (const CharacterId c : {fx.planner, target}) {
      const AgentState *as = findAgent(fx.world, c);
      REQUIRE(as != nullptr);
      out.push_back({as->room, as->position});
    }
    return out;
  };
  const auto snapshotDoors = [&]() {
    std::vector<DoorStatus> out;
    for (const DoorRuntime &d : fx.world.environment().doorsRuntime()) {
      out.push_back(d.status);
    }
    return out;
  };
  const auto agentsBefore = snapshotAgents();
  const auto doorsBefore = snapshotDoors();
  const SimTimePoint timeBefore = fx.world.now();
  const std::size_t observationsBefore =
      findKnowledge(fx.world, fx.planner)->observations.size();

  const RoomTarget toB{fx.b};
  const PlanResult r1 =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toB));
  REQUIRE(r1.status == PlanStatus::kSuccess);

  REQUIRE(snapshotAgents() == agentsBefore);
  REQUIRE(snapshotDoors() == doorsBefore);
  REQUIRE(fx.world.now() == timeBefore);
  REQUIRE(findKnowledge(fx.world, fx.planner)->observations.size() ==
          observationsBefore);

  // A second sequential plan sees the first's absence: identical results.
  const PlanResult r2 =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toB));
  REQUIRE(resultsEqual(r1, r2));
}

// ---------------------------------------------------------------------------
// SIM-036: intelligence-scaled search bounds (D7)
// ---------------------------------------------------------------------------

TEST_CASE("Planner: intelligence-scaled bounds degrade a 4-step plan "
          "decisively below neutral — neutral plans it",
          "[planner][attribute-modifiers]") {
  // Both doors closed: reaching C needs [open, move, open, move] — the
  // 4-step chain the depth-cap tests above use. The bounds come from
  // planningBoundsFor — the very function the plan manager feeds the
  // context from the planner's own intelligence.
  ChainWorld fx;
  const RoomTarget toC{fx.c};

  // Intelligence 0 → the floor (1 step): the search terminates
  // decisively one step short of the chain (kDepthLimit — no hang, no
  // ambiguity; SIM-025's termination guarantee under a scaled bound).
  const PlanResult low =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toC,
                               planningBoundsFor(0.0f)));
  REQUIRE(low.status == PlanStatus::kNoPlan);
  REQUIRE(low.diagnostics.noPlan == NoPlanReason::kDepthLimit);

  // Below neutral but above the floor (0.25 → 16 steps): the chain fits —
  // the bound degrades reach, it does not break planning that fits.
  const PlanResult mid =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toC,
                               planningBoundsFor(0.25f)));
  REQUIRE(mid.status == PlanStatus::kSuccess);

  // Neutral → the shipped default caps, bit-for-bit: the pre-SIM-036 plan,
  // 4 steps (shrink-only, capped at the default — SIM-036 proposal Q4).
  const PlanResult neutral =
      GOAPPlanner::plan(ctxFor(fx, ObjectiveType::kMoveToLocation, toC,
                               planningBoundsFor(0.5f)));
  REQUIRE(neutral.status == PlanStatus::kSuccess);
  REQUIRE(neutral.plan->steps.size() == 4);
}
