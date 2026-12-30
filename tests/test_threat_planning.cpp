// ---------------------------------------------------------------------------
// SIM-043: the [threat-planning] suite — threat planning and movement.
//
// The first end-to-end verification that a threat's committed objective
// gets SELECTED → PLANNED → EXECUTED → moves/acts (proposal §0:
// SIM-042 committed threat objectives and left them inert; this ticket
// widens the acting chain to AgentId and makes them live). The cases follow
// the proposal's §5 verification plan: the four behaviours (pursuit, search,
// investigate, guard) through the canonical recipe, the replan paths (target
// movement, route change, dead target), the condition gate (Q1-A), the
// premise regression net (SIM-042 m1), the scoring-neutrality and no-leak
// battery, determinism (the merged walk included), destroy integrity and
// the character-chain regression.
//
// Driving posture (the test_decision_loop.cpp precedent): the end-to-end
// cases run the FULL canonical installation (installKnowledge +
// installActionExecutor + installDecisionLoop + installSimulationSystems)
// on a door-connected world and drive harness.runSteps; the unit-level pins
// (condition, premise, isolation) call the systems and handlers directly —
// the SIM-042 handler-level pattern — because that is the lightest harness
// that honestly exercises each claim.
//
// Planner semantics the movement cases lean on (goap_planner.cpp §3.4):
// kFollow's goal is the target's BELIEVED room (findKnownEntity); a
// same-room pursuit is therefore already-satisfied → EMPTY plan → immediate
// completion, NO movement (pinned as case 1). Real threat movement needs
// the believed room to differ from the threat's own — the search /
// investigate path (case 2) — which is where the end-to-end movement
// assertions live (the proposal §5 case 1's "threat moves" reconciliation:
// movement rides the search path, the same-room pursuit is the
// empty-plan/immediate-completion pin).
// ---------------------------------------------------------------------------

#include "barricade/world/threat_objectives.hpp"

#include <catch.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include "barricade/world/action.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/goap_planner.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/objective_generation.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/objective_scoring.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/threat.hpp"
#include "barricade/world/world_state.hpp"
#include "support/event_recorder.hpp"
#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the threat-planning suite (the explicit named-seed
/// convention; distinct from every other suite's seed).
constexpr std::uint64_t kThreatPlanningSeed = 0x043E4ADEDULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_decision_loop.cpp / test_threat_objectives.cpp
// shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy).
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

/// Register a room in a world's blueprint; REQUIREs kOk.
RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  RoomId id;
  REQUIRE(world.blueprint().addRoom(std::move(*def), id) == Status::kOk);
  return id;
}

/// Add a character definition to a world's catalog; returns its id.
AgentDefinitionId addCharacterDefinition(
    WorldState &world, const std::string &name = "Guard",
    CharacterProperties properties = {}) {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(CharacterDefinition{name, std::move(properties)},
                               id) == Status::kOk);
  return id;
}

/// Add a threat definition to a world's catalog; returns its id.
AgentDefinitionId addThreatDefinition(WorldState &world,
                                      const std::string &name = "Stalker",
                                      ThreatProperties properties = {}) {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(ThreatDefinition{name, std::move(properties)},
                               id) == Status::kOk);
  return id;
}

// ---------------------------------------------------------------------------
// Authored threat content (the test_threat_objectives.cpp shape: one field
// per knob the rules read; defaults are the fail-closed direction)
// ---------------------------------------------------------------------------

struct ThreatAuthored {
  bool vision = false;
  float visionRange = 0.0f;
  bool hearing = false;
  float hearingRange = 0.0f;
  bool canSearch = false;
  bool canGuard = false;
  // Preference scales (multiplicative on the rule row's priority); the
  // neutral 1.0 leaves the committed priority at the row's value.
  float followScale = 1.0f;      ///< ObjectiveType::kFollow.
  float investigateScale = 1.0f; ///< ObjectiveType::kInvestigate.
  float stayScale = 1.0f;        ///< ObjectiveType::kStay.
};

/// Materialise the authored shape into ThreatProperties.
ThreatProperties authoredProperties(const ThreatAuthored &a) {
  ThreatProperties props;
  props.senses.vision = a.vision;
  props.senses.visionRange = a.visionRange;
  props.senses.hearing = a.hearing;
  props.senses.hearingRange = a.hearingRange;
  props.capabilities.canSearch = a.canSearch;
  props.capabilities.canGuard = a.canGuard;
  props.objectives.priorityScale[static_cast<std::size_t>(
      ObjectiveType::kFollow)] = a.followScale;
  props.objectives.priorityScale[static_cast<std::size_t>(
      ObjectiveType::kInvestigate)] = a.investigateScale;
  props.objectives.priorityScale[static_cast<std::size_t>(
      ObjectiveType::kStay)] = a.stayScale;
  return props;
}

/// The full threat: vision + hearing, canSearch + canGuard, neutral scales.
ThreatAuthored fullAuthored() {
  ThreatAuthored a;
  a.vision = true;
  a.visionRange = 10.0f;
  a.hearing = true;
  a.hearingRange = 10.0f;
  a.canSearch = true;
  a.canGuard = true;
  return a;
}

// ---------------------------------------------------------------------------
// Holding / candidate queries (the test_threat_objectives.cpp shape)
// ---------------------------------------------------------------------------

/// The held objective of \c type in \c owner's set, or \c nullptr.
const ObjectiveEntry *findHeld(const WorldState &world, AgentId owner,
                               ObjectiveType type) {
  const ObjectiveSet *set = world.objectives().findSet(world, owner);
  if (set == nullptr) {
    return nullptr;
  }
  if (set->primary.has_value() &&
      set->primary->instance.definition.type == type) {
    return &*set->primary;
  }
  for (const std::optional<ObjectiveEntry> &secondary : set->secondaries) {
    if (secondary.has_value() &&
        secondary->instance.definition.type == type) {
      return &*secondary;
    }
  }
  return nullptr;
}

/// The number of objectives \c owner holds (any type, any status).
std::size_t heldCount(const WorldState &world, AgentId owner) {
  const ObjectiveSet *set = world.objectives().findSet(world, owner);
  return set == nullptr ? 0u : set->heldCount();
}

/// One line per held objective: type, target shape, source, priority (the
/// determinism comparison's holdings dump).
std::vector<std::string> dumpHoldings(const WorldState &world,
                                      std::vector<AgentId> owners) {
  std::vector<std::string> lines;
  std::sort(owners.begin(), owners.end());
  for (const AgentId owner : owners) {
    const ObjectiveSet *set = world.objectives().findSet(world, owner);
    if (set == nullptr) {
      continue;
    }
    const auto emit = [&lines](const ObjectiveEntry &entry) {
      std::string target = "?";
      std::visit(
          [&target](const auto &t) {
            using T = std::decay_t<decltype(t)>;
            if constexpr (std::is_same_v<T, RoomTarget>) {
              target = "room(" + std::to_string(t.room.raw()) + ")";
            } else if constexpr (std::is_same_v<T, EntityTarget>) {
              target = "entity(" + std::to_string(t.entity.raw()) + ")";
            } else if constexpr (std::is_same_v<T, StayTarget>) {
              target = "stay";
            } else if constexpr (std::is_same_v<T, PointTarget>) {
              target = "point(" + std::to_string(t.point.x) + "," +
                       std::to_string(t.point.y) + ")";
            } else {
              target = "area";
            }
          },
          entry.instance.target);
      lines.push_back("hold(type=" +
                      std::to_string(static_cast<int>(entry.instance.definition
                                                           .type)) +
                      ",src=" +
                      std::to_string(static_cast<int>(entry.instance.source)) +
                      ",pri=" + std::to_string(entry.priority) + "," +
                      target + ")");
    };
    if (set->primary.has_value()) {
      emit(*set->primary);
    }
    for (const std::optional<ObjectiveEntry> &secondary : set->secondaries) {
      if (secondary.has_value()) {
        emit(*secondary);
      }
    }
  }
  return lines;
}

/// One line per held plan: objective id, state, step kinds — the plan
/// digest for the determinism comparison (owners in token order, slot
/// order within an owner; the kinds resolve through the registry, never
/// hard-coded).
std::vector<std::string> dumpPlans(const WorldState &world,
                                   std::vector<AgentId> owners) {
  std::vector<std::string> lines;
  std::sort(owners.begin(), owners.end());
  for (const AgentId owner : owners) {
    const ObjectiveSet *set = world.objectives().findSet(world, owner);
    if (set == nullptr) {
      continue;
    }
    const auto emit = [&world, &lines](const ObjectiveEntry &entry) {
      const ManagedPlan *plan = world.plans().find(world, entry.instance.id);
      std::string detail = "noplan";
      if (plan != nullptr) {
        detail = "state=" + std::to_string(static_cast<int>(plan->state)) +
                 ",steps=";
        for (const PlannedAction &step : plan->plan.steps) {
          const auto &definitions = world.actions().definitions();
          const auto it = definitions.find(step.action);
          const int kind =
              it == definitions.end() ? -1 : static_cast<int>(it->second.kind);
          detail += std::to_string(kind) + ";";
        }
      }
      lines.push_back("plan(" + std::to_string(entry.instance.id.raw()) + "," +
                      detail + ")");
    };
    if (set->primary.has_value()) {
      emit(*set->primary);
    }
    for (const std::optional<ObjectiveEntry> &secondary : set->secondaries) {
      if (secondary.has_value()) {
        emit(*secondary);
      }
    }
  }
  return lines;
}

// ---------------------------------------------------------------------------
// Event-stream rendering (the determinism / ordering pins)
// ---------------------------------------------------------------------------

/// A deterministic rendering of the pipeline events in delivery order — the
/// ordering and determinism tests compare these. Every catalog event the
/// decision pipeline produces is named; any other event renders as "Other"
/// so unrelated noise is still stable.
std::string renderPipeline(const EventRecorder &recorder) {
  const auto num = [](auto id) { return std::to_string(id.raw()); };
  std::string out;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    const AnyEvent &event = entry.event;
    if (const auto *p = std::get_if<ObjectiveStarted>(&event)) {
      out += "ObjStarted(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<ObjectiveSelected>(&event)) {
      out += "ObjSelected(" + num(p->objective) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ObjectiveCompleted>(&event)) {
      out += "ObjCompleted(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<ObjectiveAbandoned>(&event)) {
      out += "ObjAbandoned(" + num(p->objective) + "," + num(p->owner) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<PlanEngaged>(&event)) {
      out += "PlanEngaged(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanReplanned>(&event)) {
      out += "PlanReplanned(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanCompleted>(&event)) {
      out += "PlanCompleted(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanFailed>(&event)) {
      out += "PlanFailed(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<ActionStarted>(&event)) {
      out += "ActStarted(" + num(p->action) + "," + num(p->actor) + ")";
    } else if (const auto *p = std::get_if<ActionCompleted>(&event)) {
      out += "ActCompleted(" + num(p->action) + "," + num(p->actor) + ")";
    } else if (const auto *p = std::get_if<ActionInterrupted>(&event)) {
      out += "ActInterrupted(" + num(p->action) + "," + num(p->actor) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ActionFailed>(&event)) {
      out += "ActFailed(" + num(p->action) + "," + num(p->actor) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<MovementCompleted>(&event)) {
      out += "MoveCompleted(" + num(p->character) + "," +
             num(p->destination) + ")";
    } else if (const auto *p = std::get_if<MovementInterrupted>(&event)) {
      out += "MoveInterrupted(" + num(p->character) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<CharacterMoved>(&event)) {
      out += "Moved(" + num(p->character) + ")";
    } else if (const auto *p = std::get_if<CharacterEnteredRoom>(&event)) {
      out += "Entered(" + num(p->character) + "," + num(p->room) + ")";
    } else {
      out += "Other"; // Any other catalog event (perception, generation...).
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

/// The threat-planning standing world: the chain A—(door AB)—B—(door
/// BC)—C with doors closed after compile, plus an isolated room D (no doors
/// — the never-perceived and unreachable fixture). The blueprint is
/// compiled and the FULL canonical installation runs: installKnowledge,
/// installActionExecutor and installDecisionLoop (once per world, before
/// the first resolve), then installSimulationSystems (the canonical order —
/// SIM-043: the loop's walk covers threats too). No agent spawns in the
/// fixture: every scenario authors its own cast, so each case's world is
/// exactly the one its comments describe.
struct ThreatPlanningWorld {
  SimHarness harness;
  RoomId a;        // [0,10]×[0,10]
  RoomId b;        // [10,20]×[0,10] — door AB at (10, 5)
  RoomId c;        // [20,30]×[0,10] — door BC at (20, 5)
  RoomId isolated; // [40,50]×[0,10] — no doors
  AgentDefinitionId characterDef;

  ThreatPlanningWorld() : harness(kThreatPlanningSeed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    c = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    isolated = addRoom(world, roomSquare(40.0f, 0.0f), "D");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(b, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // The world-level bus subscriptions, before the first resolve (the
    // once-before-first-resolve precondition), then the canonical system
    // order — the ten systems, the decision loop among them.
    installKnowledge(world);
    installActionExecutor(world);
    installDecisionLoop(world);
    installSimulationSystems(harness.scheduler());
    characterDef = addCharacterDefinition(world);
    // Flush the installs' events: a clean baseline.
    world.events().resolve(world);
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }
  ObjectiveManager &objectives() noexcept { return world().objectives(); }
  const ObjectiveManager &objectives() const noexcept {
    return world().objectives();
  }
  PlanManager &plans() noexcept { return world().plans(); }
  const PlanManager &plans() const noexcept { return world().plans(); }
  EventRecorder &recorder() noexcept { return harness.recorder(); }
  const EventRecorder &recorder() const noexcept { return harness.recorder(); }

  void resolveAll() { world().events().resolve(world()); }
  /// Resolve and drop the log — the "zero events" baseline.
  void settle() {
    resolveAll();
    recorder().clear();
  }

  AgentDefinitionId addThreatDef(const ThreatAuthored &authored,
                                 const std::string &name = "Threat") {
    return addThreatDefinition(world(), name, authoredProperties(authored));
  }

  ThreatId spawnThreatAt(AgentDefinitionId definition, RoomId room,
                         const Vec2 &pos) {
    ThreatId id;
    REQUIRE(spawnThreat(world(), definition, room, pos, id) == Status::kOk);
    return id;
  }

  CharacterId spawnCharacterAt(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), characterDef, room, pos, id) ==
            Status::kOk);
    return id;
  }

  /// The agent's live room (findAgent — kind-agnostic, both kinds).
  RoomId roomOf(AgentId agent) const {
    const AgentState *state = findAgent(world(), agent);
    REQUIRE(state != nullptr);
    return state->room;
  }

  /// The agent's live position (findAgent — kind-agnostic).
  Vec2 positionOf(AgentId agent) const {
    const AgentState *state = findAgent(world(), agent);
    REQUIRE(state != nullptr);
    return state->position;
  }

  /// The agent's movement status (findMovement — agent-scoped since
  /// SIM-043; a threat's MovementState resolves like a character's).
  MovementStatus movementOf(AgentId agent) const {
    const MovementState *state = findMovement(world(), agent);
    REQUIRE(state != nullptr);
    return state->status;
  }

  /// The live status of the A—B door.
  std::optional<DoorStatus> doorAB() const {
    return world().environment().doorStatus(a, 1, 0.5f);
  }

  /// The builtin ActionId of \c kind, resolved from the registry (never
  /// hard-coded).
  ActionId actionIdOf(ActionKind kind) const {
    for (const auto &[id, def] : world().actions().definitions()) {
      if (def.kind == kind) {
        return id;
      }
    }
    return ActionId{}; // Unreachable for the builtin six; loud if it ever is.
  }

  /// The kind of an action id (the registry read).
  ActionKind kindOfAction(ActionId id) const {
    const auto &definitions = world().actions().definitions();
    const auto it = definitions.find(id);
    REQUIRE(it != definitions.end());
    return it->second.kind;
  }

  /// Insert an objective through the real manager; REQUIREs kInserted.
  ObjectiveId insert(ObjectiveType type, const ObjectiveTarget &objTarget,
                     ObjectivePersistence persistence, AgentId owner,
                     float priority = 1.0f) {
    ObjectiveId id;
    ObjectiveDefinition def;
    def.type = type;
    def.persistence = persistence;
    REQUIRE(objectives().insertObjective(
                world(), owner, def, objTarget, ObjectiveSource::kPlayer,
                priority, id) == ObjectiveInsertResult::kInserted);
    return id;
  }

  /// Engage a hand-built plan (the executor's input); REQUIREs kEngaged.
  void engageManual(ObjectiveId objectiveId, AgentId who,
                    std::vector<PlannedAction> steps) {
    Plan plan;
    plan.objective = objectiveId;
    plan.steps = std::move(steps);
    plan.totalCost = 0.0f;
    REQUIRE(plans().engage(world(), who, plan) == PlanEngageResult::kEngaged);
  }

  /// A step of the given kind carrying \c param (builtin ActionId).
  PlannedAction mkStep(ActionKind kind, ActionParameter param) const {
    PlannedAction step;
    step.action = actionIdOf(kind);
    step.parameter = std::move(param);
    step.cost = 1.0f;
    return step;
  }

  /// The route from findPath's edge overload (the test_movement.cpp
  /// caller flow — the door choices Dijkstra made travel with the route).
  std::vector<NavigationEdge> routeBetween(RoomId from, RoomId to) const {
    std::vector<RoomId> path;
    std::vector<NavigationEdge> edges;
    REQUIRE(world().environment().findPath(from, to, path, edges) ==
            PathResult::kOk);
    return edges;
  }

  /// One candidate injected straight into \c owner's pool entry (the raw
  /// append — the premise/collection pins hand-build the candidate the rule
  /// would have produced, then break its premise under collection).
  void injectCandidate(AgentId owner, const ObjectiveCandidate &candidate) {
    world().candidatePool().add(owner, candidate);
  }

  /// The candidate a rule would produce (the rule table's own definition +
  /// priority — the premise pins reuse the shipped rows, not copies).
  ObjectiveCandidate candidateFor(GenerationRuleId rule,
                                  const ObjectiveTarget &target) const {
    const GenerationRule row = generationRuleFor(rule);
    return ObjectiveCandidate{row.definition, target, row.priority, rule};
  }
};

} // namespace

// ---------------------------------------------------------------------------
// §5.1: end-to-end pursuit (AC1) — the same-room reconciliation. A
// character perceived in the threat's room commits kFollow; the planner's
// goal is the target's BELIEVED room (the threat's own), so the goal is
// already satisfied: EMPTY plan, immediate completion, NO movement. The
// movement assertion lives on the search case (§5.2) — the believed room
// has to differ from the threat's for a plan to have legs.
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: same-room pursuit commits, plans empty and "
          "completes — the threat never moves",
          "[threat-planning]") {
  ThreatPlanningWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The vision-only variant isolates the pursuit chain: hearing would add
  // an investigate candidate (the hearing log reads the same-room noise),
  // which is §5.2/§5.4's subject, not this case's.
  ThreatAuthored seer;
  seer.vision = true;
  seer.visionRange = 10.0f;
  const AgentDefinitionId def = fx.addThreatDef(seer, "Seer");
  const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
  const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
  fx.settle();

  // Turn 1: perception installs the belief (the character is in the
  // threat's room); generation commits kFollow; the loop grounds the plan
  // at the BELIEVED room — the threat's own — so the goal already holds:
  // the empty plan engages and completes at once (the D5 already-satisfied
  // case), the objective's done-judgement lands next turn.
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  fx.resolveAll();

  const ObjectiveEntry *follow =
      findHeld(world, threat, ObjectiveType::kFollow);
  REQUIRE(follow != nullptr);
  REQUIRE(follow->instance.source == ObjectiveSource::kInternal);
  REQUIRE(follow->instance.owner == AgentId(threat));
  REQUIRE(std::get<EntityTarget>(follow->instance.target).entity ==
          EntityId(character));
  const ObjectiveId followId = follow->instance.id;

  // The plan is the empty plan: the same-room pursuit's whole semantic.
  const ManagedPlan *plan = fx.plans().find(world, followId);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->plan.steps.empty());
  REQUIRE(plan->state == PlanState::kCompleted); // Empty plan: done at engage.

  // NO movement: the threat stands exactly where it spawned. (The
  // proposal §5 case 1's "threat moves" wording is reconciled here:
  // same-room pursuit completes without moving; real movement is the
  // search case's subject.)
  REQUIRE(fx.positionOf(threat) == Vec2{4.0f, 5.0f});
  REQUIRE(fx.movementOf(threat) == MovementStatus::kIdle);
  for (const CharacterMoved &event : fx.recorder().ofType<CharacterMoved>()) {
    REQUIRE_FALSE(event.character == AgentId(threat));
  }
  for (const MovementCompleted &event :
       fx.recorder().ofType<MovementCompleted>()) {
    REQUIRE_FALSE(event.character == AgentId(threat));
  }

  // The pipeline's record channel, in order: started, selected, engaged,
  // completed — the threat ran the whole acting chain.
  const std::string stream = renderPipeline(fx.recorder());
  REQUIRE(stream.find("ObjStarted(") != std::string::npos);
  REQUIRE(stream.find("PlanEngaged(") != std::string::npos);

  // Turn 2: the done-judgement composes — the objective completes and the
  // discard handler reclaims the plan. The threat STILL has not moved.
  fx.settle();
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  fx.resolveAll();
  REQUIRE(fx.objectives().find(world, followId) == nullptr); // Completed.
  REQUIRE(fx.plans().find(world, followId) == nullptr);      // Reclaimed.
  REQUIRE(fx.positionOf(threat) == Vec2{4.0f, 5.0f});
  REQUIRE(fx.movementOf(threat) == MovementStatus::kIdle);
  const std::string stream2 = renderPipeline(fx.recorder());
  REQUIRE(stream2.find("ObjCompleted(") != std::string::npos);
}

// ---------------------------------------------------------------------------
// §5.2: end-to-end search (AC4) — the movement case. The character is
// perceived (fresh belief), then LEAVES; the threat (canSearch) commits
// kInvestigate at the belief's last-known position, the plan reduces the
// point to its room, the threat walks there and arrives, the objective
// completes. Belief-vs-truth: the character's post-belief position never
// enters the plan — the threat walks to the believed room, never to where
// the character authoritatively is.
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: search walks to the believed room — end to end, "
          "belief over truth",
          "[threat-planning]") {
  ThreatPlanningWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The searcher: vision + canSearch + canGuard, NO hearing — the hearing
  // log would fire the investigate-disturbance rule on the same-room turn
  // and muddy which rule committed the candidate (the rule's own pin is
  // §5.4's subject).
  ThreatAuthored authored;
  authored.vision = true;
  authored.visionRange = 10.0f;
  authored.canSearch = true;
  authored.canGuard = true;
  const AgentDefinitionId def = fx.addThreatDef(authored, "Searcher");
  const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
  const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
  fx.settle();

  // Turn 1: the belief installs (the character is in A); pursuit commits
  // the same-room kFollow (empty plan — §5.1's shape).
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  fx.resolveAll();
  REQUIRE(findHeld(world, threat, ObjectiveType::kFollow) != nullptr);

  // Belief-vs-truth setup: the character LEAVES for C while the belief
  // still places it in A. Turn 2 drains the pursuit cycle (the kFollow
  // completes; the set empties) — the belief's 30 s window is still open.
  REQUIRE(setLocation(world, character, fx.c, {24.0f, 5.0f}) == Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  fx.resolveAll();
  REQUIRE(heldCount(world, threat) == 0u);

  // The threat is repositioned to B — a scenario placement through the
  // shipped write path (the SIM-042 fixture's search shape): the belief
  // says the character is in A, the threat stands in B — search's domain
  // (a fresh other-room belief).
  REQUIRE(setThreatLocation(world, threat, fx.b, {14.0f, 5.0f}) ==
          Status::kOk);
  fx.settle();

  // Generation commits the search: kInvestigate at the BELIEF's
  // last-known position ({6, 5} — in room A), not an entity target and
  // never the character's authoritative position (room C).
  generateThreatObjectives(world);
  fx.resolveAll();
  const ObjectiveEntry *search =
      findHeld(world, threat, ObjectiveType::kInvestigate);
  REQUIRE(search != nullptr);
  REQUIRE(search->instance.source == ObjectiveSource::kInternal);
  const PointTarget point = std::get<PointTarget>(search->instance.target);
  REQUIRE(point.point.x == 6.0f);
  REQUIRE(point.point.y == 5.0f);
  const ObjectiveId searchId = search->instance.id;
  // Pursuit does not fire: the belief places the character elsewhere.
  REQUIRE(findHeld(world, threat, ObjectiveType::kFollow) == nullptr);

  // The decision loop plans it: the point reduces to room A (the believed
  // room); the threat is in B — a REAL plan with a kMove step to A.
  runDecisionLoop(world);
  fx.resolveAll();
  const ManagedPlan *plan = fx.plans().find(world, searchId);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kEngaged);
  REQUIRE_FALSE(plan->plan.steps.empty());
  bool sawMoveToA = false;
  for (const PlannedAction &step : plan->plan.steps) {
    if (fx.kindOfAction(step.action) == ActionKind::kMove) {
      const RoomParameter *room = std::get_if<RoomParameter>(&step.parameter);
      REQUIRE(room != nullptr);
      REQUIRE(room->room == fx.a); // The BELIEVED room — never C.
      sawMoveToA = true;
    }
  }
  REQUIRE(sawMoveToA);

  // Belief-vs-truth, at plan time: the character authoritatively sits in
  // C; the threat's belief still places it in A — and the plan targets A.
  REQUIRE(fx.roomOf(character) == fx.c);
  const KnownEntity *belief = findKnownEntity(world, threat, character);
  REQUIRE(belief != nullptr);
  REQUIRE(belief->lastKnownRoom == fx.a);

  // The canonical turn runs the plan: the executor starts the steps, the
  // threat walks B→A, arrives, the plan completes, the objective completes.
  REQUIRE(fx.harness.runSteps(40) == Status::kOk);
  fx.resolveAll();
  REQUIRE(fx.roomOf(threat) == fx.a); // Arrived at the BELIEVED room.
  REQUIRE(fx.objectives().find(world, searchId) == nullptr); // Completed.
  REQUIRE(fx.plans().find(world, searchId) == nullptr);      // Reclaimed.
  REQUIRE(fx.movementOf(threat) == MovementStatus::kIdle);

  // The character never moved of its own accord: still in C — the threat
  // walked to where it was BELIEVED, not to where it was.
  REQUIRE(fx.roomOf(character) == fx.c);

  // The movement happened: the threat's token carries the walk (the
  // re-typed movement payloads publish AgentId — the threat's arrival is
  // on the record channel like any agent's).
  bool sawThreatMoved = false;
  for (const CharacterMoved &event : fx.recorder().ofType<CharacterMoved>()) {
    if (event.character == AgentId(threat)) {
      sawThreatMoved = true;
    }
  }
  REQUIRE(sawThreatMoved);
}

// ---------------------------------------------------------------------------
// §5.3: guard behaviour — no fresh belief + canGuard → kStay commits →
// the empty plan completes (the two-turn cycle pinned honestly);
// canGuard off → no candidate, no churn.
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: guard cycles commit-and-complete; canGuard off "
          "is silent",
          "[threat-planning]") {
  ThreatPlanningWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);

  // The guarding threat: canGuard + vision. The character exists but sits
  // in the isolated room D — never perceived (vision is same-room only),
  // so the negative trigger holds: nothing fresher wants the threat.
  ThreatAuthored guarder;
  guarder.vision = true;
  guarder.visionRange = 10.0f;
  guarder.canGuard = true;
  const AgentDefinitionId def = fx.addThreatDef(guarder, "Guarder");
  const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
  fx.spawnCharacterAt(fx.isolated, {43.0f, 5.0f});
  fx.settle();

  // Six canonical turns: the two-turn guard cycle runs (commit → empty
  // plan completes at engage → done-judgement → next generation commits
  // again). The threat holds its position throughout — kStay's goal is the
  // current room, already true: no movement, ever.
  REQUIRE(fx.harness.runSteps(6) == Status::kOk);
  fx.resolveAll();

  // The cycle committed and completed at least twice (the churn is the
  // shipped lifecycle doing its job — recorded, not a defect, D6).
  std::size_t started = 0;
  std::size_t completed = 0;
  for (const ObjectiveStarted &event :
       fx.recorder().ofType<ObjectiveStarted>()) {
    if (event.owner == AgentId(threat)) {
      ++started;
    }
  }
  for (const ObjectiveCompleted &event :
       fx.recorder().ofType<ObjectiveCompleted>()) {
    if (event.owner == AgentId(threat)) {
      ++completed;
    }
  }
  REQUIRE(started >= 2u);
  REQUIRE(completed >= 2u);

  // No movement: the guard holds position.
  REQUIRE(fx.positionOf(threat) == Vec2{4.0f, 5.0f});
  REQUIRE(fx.movementOf(threat) == MovementStatus::kIdle);
  for (const CharacterMoved &event : fx.recorder().ofType<CharacterMoved>()) {
    REQUIRE_FALSE(event.character == AgentId(threat));
  }
  for (const MovementCompleted &event :
       fx.recorder().ofType<MovementCompleted>()) {
    REQUIRE_FALSE(event.character == AgentId(threat));
  }

  // canGuard off: the same world shape, the capability unset — the rule
  // degrades silently (permissions, never obligations). No candidate, no
  // commit, no churn, no movement.
  {
    ThreatPlanningWorld fx2;
    SIM_HARNESS_CONTEXT(fx2.harness);
    ThreatAuthored plain;
    plain.vision = true;
    plain.visionRange = 10.0f;
    const AgentDefinitionId plainDef = fx2.addThreatDef(plain, "Plain");
    const ThreatId plainThreat =
        fx2.spawnThreatAt(plainDef, fx2.a, {4.0f, 5.0f});
    fx2.spawnCharacterAt(fx2.isolated, {43.0f, 5.0f});
    fx2.settle();
    REQUIRE(fx2.harness.runSteps(6) == Status::kOk);
    fx2.resolveAll();
    REQUIRE(heldCount(fx2.world(), plainThreat) == 0u);
    for (const ObjectiveStarted &event :
         fx2.recorder().ofType<ObjectiveStarted>()) {
      REQUIRE_FALSE(event.owner == AgentId(plainThreat));
    }
    REQUIRE(fx2.positionOf(plainThreat) == Vec2{4.0f, 5.0f});
  }
}

// ---------------------------------------------------------------------------
// §5.4: replan on target movement — the belief moves, the engaged plan's
// assumption goes stale, the loop's stale row replans to the NEWLY believed
// room. (The stale row itself is pinned character-side in
// test_decision_loop.cpp case 13; this is the threat-side run of the same
// row, with the belief seeded through the shipped publish path.)
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: an engaged follow plan whose belief moved "
          "replans to the newly believed room",
          "[threat-planning]") {
  ThreatPlanningWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The threat in A; the character in B. The belief is seeded through the
  // shipped path — a published observation (the knowledge layer's input is
  // the test's to construct; the test_decision_loop.cpp precedent): the
  // threat believes the character in B.
  ThreatAuthored seer;
  seer.vision = true;
  seer.visionRange = 10.0f;
  const AgentDefinitionId def = fx.addThreatDef(seer, "Replaner");
  const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
  const CharacterId character = fx.spawnCharacterAt(fx.b, {13.0f, 5.0f});
  fx.settle();
  world.events().publish(ObservationMade{Observation{
      threat, character, fx.b, {13.0f, 5.0f}, world.now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();

  // The kFollow objective (manual insertion — the SIM-028 shape): the loop
  // grounds the plan at the BELIEVED room B — a real plan (the threat is in
  // A) carrying the entity assumption.
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kFollow, EntityTarget{EntityId(character)},
                ObjectivePersistence::kPersistent, threat);
  runDecisionLoop(world);
  fx.resolveAll();
  const ManagedPlan *plan = fx.plans().find(world, obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kEngaged);
  REQUIRE(plan->plan.assumptions.size() == 1u);
  REQUIRE(plan->plan.assumptions[0].kind == AssumptionKind::kEntity);
  REQUIRE(plan->plan.assumptions[0].room == fx.b);
  bool sawMoveToB = false;
  for (const PlannedAction &step : plan->plan.steps) {
    if (fx.kindOfAction(step.action) == ActionKind::kMove) {
      const RoomParameter *room = std::get_if<RoomParameter>(&step.parameter);
      REQUIRE(room != nullptr);
      if (room->room == fx.b) {
        sawMoveToB = true;
      }
    }
  }
  REQUIRE(sawMoveToB);

  // The character changes rooms (B → C): truth moves and the belief with it
  // — a second observation places the character in C. The plan's assumption
  // (the character in B) is now stale.
  REQUIRE(setLocation(world, character, fx.c, {23.0f, 5.0f}) == Status::kOk);
  world.events().publish(ObservationMade{Observation{
      threat, character, fx.c, {23.0f, 5.0f}, world.now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  REQUIRE(checkPlanValidity(world, threat, *plan).validity ==
          PlanValidity::kStaleAssumption);

  // The loop's stale row: reconciliation replans. The new plan's goal is
  // the NEWLY believed room C — a real plan (the threat is still in A),
  // and the assumption records the moved belief.
  runDecisionLoop(world);
  fx.resolveAll();
  bool sawReplan = false;
  for (const PlanReplanned &event : fx.recorder().ofType<PlanReplanned>()) {
    if (event.objective == obj) {
      sawReplan = true;
    }
  }
  REQUIRE(sawReplan);
  plan = fx.plans().find(world, obj);
  REQUIRE(plan != nullptr);
  REQUIRE(plan->state == PlanState::kEngaged);
  REQUIRE(plan->plan.assumptions.size() == 1u);
  REQUIRE(plan->plan.assumptions[0].room == fx.c); // The NEW belief.
  bool sawMoveToC = false;
  for (const PlannedAction &step : plan->plan.steps) {
    if (fx.kindOfAction(step.action) == ActionKind::kMove) {
      const RoomParameter *room = std::get_if<RoomParameter>(&step.parameter);
      REQUIRE(room != nullptr);
      if (room->room == fx.c) {
        sawMoveToC = true;
      }
    }
  }
  REQUIRE(sawMoveToC);
}

// ---------------------------------------------------------------------------
// §5.5 (first half): the route change under the threat — the closed door on
// the route. The crossing reads the door's LIVE state (never a cache):
// opens, passes, restores (R2 — a door always ends a crossing in the state
// it was found). Threat-side: the re-typed movement entry points drive it —
// a threat's MovementState is drivable, not just resolvable.
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: a closed door on the threat's route is opened, "
          "passed and restored (R2, threat-side)",
          "[threat-planning]") {
  ThreatPlanningWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The threat routes A→B over the CLOSED door AB through the direct
  // movement entry point (startMovement is agent-scoped since SIM-043).
  const AgentDefinitionId def = fx.addThreatDef(fullAuthored(), "Walker");
  const ThreatId threat = fx.spawnThreatAt(def, fx.a, {5.0f, 5.0f});
  fx.settle();
  REQUIRE(fx.doorAB() == DoorStatus::kClosed); // Compile-closed.

  REQUIRE(startMovement(world, threat,
                        fx.routeBetween(fx.a, fx.b)) == Status::kOk);
  REQUIRE(fx.movementOf(threat) == MovementStatus::kMoving);

  // The canonical turn runs the walk: the crossing finds the door closed —
  // opens, passes, restores.
  REQUIRE(fx.harness.runSteps(8) == Status::kOk);
  fx.resolveAll();
  REQUIRE(fx.roomOf(threat) == fx.b);
  REQUIRE(fx.movementOf(threat) == MovementStatus::kIdle);
  // The net effect: the door ended kClosed — opened, passed, restored.
  REQUIRE(fx.doorAB() == DoorStatus::kClosed);

  // The threat's arrival is on the record channel (the re-typed movement
  // payloads publish AgentId — any agent kind).
  bool sawEntered = false;
  for (const CharacterEnteredRoom &event :
       fx.recorder().ofType<CharacterEnteredRoom>()) {
    if (event.character == AgentId(threat) && event.room == fx.b) {
      sawEntered = true;
    }
  }
  REQUIRE(sawEntered);
  bool sawCompleted = false;
  for (const MovementCompleted &event :
       fx.recorder().ofType<MovementCompleted>()) {
    if (event.character == AgentId(threat) && event.destination == fx.b) {
      sawCompleted = true;
    }
  }
  REQUIRE(sawCompleted);
}

// ---------------------------------------------------------------------------
// §5.5 (second half): the no-route discovery + the kFailed recovery row.
// The locked-door trigger is unreachable through the public API today (no
// lock/damage operations — pinned in test_goap_planner.cpp and
// test_navigation.cpp); the isolated room exercises navigation's kNoRoute
// policy through its other half: the absent route.
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: an unreachable goal stays a persistent, "
          "event-quiet retry; a failed plan recovers through the kFailed "
          "row",
          "[threat-planning]") {
  // Block 1 — the no-route discovery: room D has no doors, so the goal is
  // unreachable even allowing every closed door to be opened.
  {
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    ThreatAuthored authored;
    authored.vision = true;
    authored.visionRange = 10.0f;
    authored.canSearch = true;
    const AgentDefinitionId def = fx.addThreatDef(authored, "Seeker");
    const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
    const CharacterId character =
        fx.spawnCharacterAt(fx.isolated, {43.0f, 5.0f});
    fx.settle();
    // The belief is seeded through the shipped path: the threat believes
    // the character in the isolated room D.
    world.events().publish(ObservationMade{Observation{
        threat, character, fx.isolated, {43.0f, 5.0f}, world.now(),
        kDefaultObservationConfidence, ObservationKind::kSameRoom}});
    fx.resolveAll();

    // The search commits: kInvestigate at the believed position (in D).
    generateThreatObjectives(world);
    fx.resolveAll();
    const ObjectiveEntry *search =
        findHeld(world, threat, ObjectiveType::kInvestigate);
    REQUIRE(search != nullptr);
    const ObjectiveId searchId = search->instance.id;

    // The planner's structured finding: D is unreachable — kNoRoute (the
    // absent-route half of the policy).
    const NavigationGraph nav = NavigationGraph::build(world.environment());
    const PlanningContext ctx{world,
                              nav,
                              threat,
                              ObjectiveType::kInvestigate,
                              PointTarget{{43.0f, 5.0f}},
                              ObjectiveId{},
                              PlanningBounds{}};
    const PlanResult planned = GOAPPlanner::plan(ctx);
    REQUIRE(planned.status == PlanStatus::kNoPlan);
    REQUIRE(planned.diagnostics.noPlan == NoPlanReason::kNoRoute);

    // The loop's initial-plan row: the replan fails with the planner's
    // reason; with no plan existing to fail, nothing is stored and nothing
    // published (the planner's verdict is the finding).
    runDecisionLoop(world);
    fx.resolveAll();
    REQUIRE(fx.plans().find(world, searchId) == nullptr); // Nothing stored.
    REQUIRE(fx.objectives().find(world, searchId) != nullptr); // Survives.

    // The persistent retry: stateless and event-quiet (D7) — repeated loop
    // passes publish nothing on the plan/objective channels and store
    // nothing. (The selection chain's retain record is the chain's own
    // per-pass record, not the retry's — the retry channels stay quiet.)
    const std::size_t planFailedBefore =
        fx.recorder().ofType<PlanFailed>().size();
    const std::size_t abandonedBefore =
        fx.recorder().ofType<ObjectiveAbandoned>().size();
    const std::size_t startedBefore =
        fx.recorder().ofType<ObjectiveStarted>().size();
    runDecisionLoop(world);
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<PlanFailed>().size() == planFailedBefore);
    REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().size() ==
            abandonedBefore);
    REQUIRE(fx.recorder().ofType<ObjectiveStarted>().size() ==
            startedBefore);
    REQUIRE(fx.objectives().find(world, searchId) != nullptr);
    REQUIRE(fx.plans().find(world, searchId) == nullptr);
  }

  // Block 2 — the kFailed recovery row (the SIM-028 row, threat-side): a
  // plan that fails under the threat recovers through the loop's retry —
  // the retry replans, the fresh plan engages, the threat walks to the goal.
  {
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    // A blank threat (no senses, no capabilities): generation stays out of
    // the picture — the objective is the test's.
    const AgentDefinitionId def = fx.addThreatDef(ThreatAuthored{}, "Blank");
    const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
    fx.settle();

    // A kInvestigate objective at a point in B, and a hand-built plan that
    // cannot work: kOpenDoor on the B—C door while the threat stands in A —
    // the kAtDoor precondition fails at the executor.
    const ObjectiveId obj = fx.insert(ObjectiveType::kInvestigate,
                                      PointTarget{{13.0f, 5.0f}},
                                      ObjectivePersistence::kPersistent,
                                      threat);
    fx.engageManual(obj, threat,
                    {fx.mkStep(ActionKind::kOpenDoor,
                               DoorParameter{DoorRef{fx.c, 1, 0.5f}})});

    // The executor starts the step: the precondition fails — ActionFailed
    // → the fail-bridge's failPlan → the plan kFailed. The objective is
    // persistent: it survives the plan's failure.
    updateActions(world);
    fx.resolveAll();
    bool sawFailed = false;
    for (const ActionFailed &event : fx.recorder().ofType<ActionFailed>()) {
      if (event.actor == AgentId(threat)) {
        sawFailed = true;
      }
    }
    REQUIRE(sawFailed);
    REQUIRE(fx.objectives().find(world, obj) != nullptr); // Survives.
    const ManagedPlan *failed = fx.plans().find(world, obj);
    REQUIRE(failed != nullptr);
    REQUIRE(failed->state == PlanState::kFailed);
    bool sawPlanFailed = false;
    for (const PlanFailed &event : fx.recorder().ofType<PlanFailed>()) {
      if (event.objective == obj && event.agent == AgentId(threat)) {
        sawPlanFailed = true;
      }
    }
    REQUIRE(sawPlanFailed);

    // The loop's kFailed row: the retry replans — the planner finds the
    // real route (the point reduces to room B; A→B is openable).
    runDecisionLoop(world);
    fx.resolveAll();
    const ManagedPlan *recovered = fx.plans().find(world, obj);
    REQUIRE(recovered != nullptr);
    REQUIRE(recovered->state == PlanState::kEngaged);
    bool sawMoveToB = false;
    for (const PlannedAction &step : recovered->plan.steps) {
      if (fx.kindOfAction(step.action) == ActionKind::kMove) {
        const RoomParameter *room =
            std::get_if<RoomParameter>(&step.parameter);
        REQUIRE(room != nullptr);
        if (room->room == fx.b) {
          sawMoveToB = true;
        }
      }
    }
    REQUIRE(sawMoveToB);

    // The canonical turn runs the recovered plan: the threat walks to B and
    // the objective completes — the recovery row's full arc.
    REQUIRE(fx.harness.runSteps(40) == Status::kOk);
    fx.resolveAll();
    REQUIRE(fx.roomOf(threat) == fx.b);
    REQUIRE(fx.objectives().find(world, obj) == nullptr); // Completed.
    REQUIRE(fx.plans().find(world, obj) == nullptr);      // Reclaimed.
  }
}

// ---------------------------------------------------------------------------
// §5.6: dead target — the sweep ends the follow through the composed end
// path (ObjectiveAbandoned::kTargetInvalid), the discard handler reclaims
// the plan, and the next generation commits what belief now wants (guard,
// with canGuard).
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: a dead target ends the follow through the sweep "
          "— plan reclaimed, guard commits next",
          "[threat-planning]") {
  ThreatPlanningWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The pursuing threat (vision-only — the hearing variant would muddy the
  // commit; canGuard for the next generation's commit) and the character it
  // believes.
  ThreatAuthored authored;
  authored.vision = true;
  authored.visionRange = 10.0f;
  authored.canGuard = true;
  const AgentDefinitionId def = fx.addThreatDef(authored, "Pursuer");
  const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
  const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
  fx.settle();

  // The belief installs (the shipped perception path); pursuit commits the
  // kFollow.
  updatePerception(world);
  fx.resolveAll();
  generateThreatObjectives(world);
  fx.resolveAll();
  const ObjectiveEntry *follow =
      findHeld(world, threat, ObjectiveType::kFollow);
  REQUIRE(follow != nullptr);
  const ObjectiveId followId = follow->instance.id;

  // A plan exists for the follow (hand-built — the discard pin needs one
  // to reclaim): a kMove step to B.
  fx.engageManual(followId, threat,
                  {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});
  REQUIRE(fx.plans().find(world, followId) != nullptr);

  // The character dies: EntityDestroyed drops the threat's belief about it
  // (the knowledge-layer handler).
  REQUIRE(world.entities().destroy(EntityId(character)) == Status::kOk);
  fx.resolveAll();
  REQUIRE(findKnownEntity(world, threat, character) == nullptr);

  // The chain's sweep ends the follow through the composed end path:
  // ObjectiveAbandoned::kTargetInvalid — and the discard handler reclaims
  // the plan in the same turn.
  runDecisionSelection(world, threat);
  fx.resolveAll();
  bool sawAbandoned = false;
  for (const ObjectiveAbandoned &event :
       fx.recorder().ofType<ObjectiveAbandoned>()) {
    if (event.objective == followId && event.owner == AgentId(threat) &&
        event.reason == ObjectiveAbandonReason::kTargetInvalid) {
      sawAbandoned = true;
    }
  }
  REQUIRE(sawAbandoned);
  REQUIRE(fx.objectives().find(world, followId) == nullptr); // Ended.
  REQUIRE(fx.plans().find(world, followId) == nullptr);      // Reclaimed.
  REQUIRE(findHeld(world, threat, ObjectiveType::kFollow) == nullptr);

  // The next generation commits what belief now wants: the belief is gone
  // (pursuit and search both dry), canGuard holds — kStay commits. (The
  // guard's own cycle is §5.3's subject.)
  generateThreatObjectives(world);
  fx.resolveAll();
  REQUIRE(findHeld(world, threat, ObjectiveType::kStay) != nullptr);
  REQUIRE(findHeld(world, threat, ObjectiveType::kFollow) == nullptr);
}

// ---------------------------------------------------------------------------
// §5.7: condition behaviour (Q1-A) — the threat spawns with a healthy
// PhysicalCondition; exertion scales with strength at the single mutation
// path; the gate refuses the gated kinds at fatigue ≥ 90 (the planner
// refuses too); the ungated kinds never are; the garbage-token posture
// survives the widening (a token that resolves to no agent has no
// condition — and the rule answers permit-false, fail-closed).
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: condition — attach at spawn, exertion scales "
          "with strength, the gate refuses at the threshold (Q1-A)",
          "[threat-planning]") {
  ThreatPlanningWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // Q1-A: the threat spawns with a healthy PhysicalCondition (the
  // character's spawn path already did — both spawn paths attach).
  const AgentDefinitionId def = fx.addThreatDef(fullAuthored(), "Tired");
  const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
  const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
  fx.settle();
  const PhysicalCondition *fresh = findPhysicalCondition(world, threat);
  REQUIRE(fresh != nullptr);
  REQUIRE(fresh->get(PhysicalDimension::kHealth) == 100);
  REQUIRE(fresh->get(PhysicalDimension::kFatigue) == 0);
  REQUIRE(findPhysicalCondition(world, character) != nullptr);

  // The effect path: kMove's exertion (3, neutral strength) applied at
  // completed steps — 30 applications reach the gate (fatigue 90).
  for (int i = 0; i < 30; ++i) {
    REQUIRE(applyActionConditionEffects(world, threat,
                                        ActionKind::kMove) == Status::kOk);
  }
  REQUIRE(findPhysicalCondition(world, threat)
              ->get(PhysicalDimension::kFatigue) == 90);

  // The gate: at fatigue ≥ 90 the gated kinds are refused; the ungated
  // kinds (wait, stop) never are.
  REQUIRE_FALSE(actionPossibleNow(world, threat, ActionKind::kMove));
  REQUIRE_FALSE(actionPossibleNow(world, threat, ActionKind::kOpenDoor));
  REQUIRE_FALSE(actionPossibleNow(world, threat, ActionKind::kCloseDoor));
  REQUIRE_FALSE(actionPossibleNow(world, threat, ActionKind::kFollow));
  REQUIRE(actionPossibleNow(world, threat, ActionKind::kWait));
  REQUIRE(actionPossibleNow(world, threat, ActionKind::kStop));

  // The planner refuses too: the condition snapshot gates the search's
  // expansions — a cross-room goal is unattainable for the tired threat.
  const NavigationGraph nav = NavigationGraph::build(world.environment());
  const PlanningContext tired{world,
                              nav,
                              threat,
                              ObjectiveType::kInvestigate,
                              PointTarget{{14.0f, 5.0f}},
                              ObjectiveId{},
                              PlanningBounds{}};
  const PlanResult tiredPlan = GOAPPlanner::plan(tired);
  REQUIRE(tiredPlan.status == PlanStatus::kNoPlan);

  // Sanity: a fresh threat plans the same context fine — the gate (not
  // the context) is what refuses.
  const AgentDefinitionId freshDef = fx.addThreatDef(fullAuthored(), "Fresh");
  const ThreatId freshThreat = fx.spawnThreatAt(freshDef, fx.a, {5.0f, 5.0f});
  const PlanningContext ok{world,
                           nav,
                           freshThreat,
                           ObjectiveType::kInvestigate,
                           PointTarget{{14.0f, 5.0f}},
                           ObjectiveId{},
                           PlanningBounds{}};
  const PlanResult okPlan = GOAPPlanner::plan(ok);
  REQUIRE(okPlan.status == PlanStatus::kSuccess);

  // Strength scales the exertion at the single mutation path: a strength-100
  // threat tires at half the rate (scale 0.5 → lround(3 × 0.5) = 2 per
  // move, vs 3 at neutral strength).
  ThreatProperties strongProps = authoredProperties(fullAuthored());
  std::array<AttributeValue, kAttributeCount> values{};
  values.fill(kNeutralAttributeValue);
  values[static_cast<std::size_t>(AttributeKind::kStrength)] = 100;
  auto attrs = AttributeSet::tryCreate(values);
  REQUIRE(attrs.has_value());
  strongProps.attributes = *attrs;
  const AgentDefinitionId strongDef =
      addThreatDefinition(world, "Strong", std::move(strongProps));
  const ThreatId strongThreat = fx.spawnThreatAt(strongDef, fx.a, {5.0f, 6.0f});
  REQUIRE(applyActionConditionEffects(world, strongThreat,
                                      ActionKind::kMove) == Status::kOk);
  REQUIRE(findPhysicalCondition(world, strongThreat)
              ->get(PhysicalDimension::kFatigue) == 2); // Scaled.

  // The character is unchanged: no action ran for it — fatigue stays 0.
  REQUIRE(findPhysicalCondition(world, character)
              ->get(PhysicalDimension::kFatigue) == 0);

  // The garbage-token posture survives the widening: a token that resolves
  // to no agent has no condition — the rule answers permit-false
  // (fail-closed), never permit.
  const AgentId garbage{9999};
  REQUIRE(findPhysicalCondition(world, garbage) == nullptr);
  REQUIRE_FALSE(actionPossibleNow(world, garbage, ActionKind::kMove));
  REQUIRE(applyConditionDelta(world, garbage, PhysicalDimension::kFatigue,
                              1) == Status::kFailure);
  REQUIRE_FALSE(conditionPermitsAction(
      static_cast<const PhysicalCondition *>(nullptr), ActionKind::kMove));
}

// ---------------------------------------------------------------------------
// §5.8: the premise regression net (SIM-042 m1) — the four rulePremiseHolds
// threat cases exercised through collection: a pooled candidate whose
// premise fails (a dead target, a hearing out of the retention window, a
// stale belief, a fresh belief where the guard rule requires none) is
// excluded with kPremiseFails — visible in the collection result.
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: a pooled candidate whose premise fails is "
          "excluded through collection (the four-rule net)",
          "[threat-planning]") {
  // Block 8a — pursue: the target dies.
  {
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatAuthored seer;
    seer.vision = true;
    seer.visionRange = 10.0f;
    const AgentDefinitionId def = fx.addThreatDef(seer, "Premise");
    const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
    const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
    fx.settle();
    world.events().publish(ObservationMade{Observation{
        threat, character, fx.a, {6.0f, 5.0f}, world.now(),
        kDefaultObservationConfidence, ObservationKind::kSameRoom}});
    fx.resolveAll();

    // The candidate the pursuit rule would produce; the premise holds.
    const ObjectiveCandidate candidate = fx.candidateFor(
        GenerationRuleId::kPursueTarget, EntityTarget{EntityId(character)});
    fx.injectCandidate(threat, candidate);
    CollectionResult sanity =
        collectObjectiveCandidatesDetailed(world, threat);
    REQUIRE(sanity.set.generated.size() == 1u);
    REQUIRE(sanity.excludedGenerated.empty());

    // The target dies: the rule's findCharacter gate fails — the premise
    // fails, the candidate is excluded (and visible in the result).
    REQUIRE(world.entities().destroy(EntityId(character)) == Status::kOk);
    fx.resolveAll();
    const CollectionResult excluded =
        collectObjectiveCandidatesDetailed(world, threat);
    REQUIRE(excluded.set.generated.empty());
    REQUIRE(excluded.excludedGenerated.size() == 1u);
    REQUIRE(excluded.excludedGenerated[0].reason ==
            CollectionFilterReason::kPremiseFails);
    REQUIRE(excluded.excludedGenerated[0].candidate.rule ==
            GenerationRuleId::kPursueTarget);
  }

  // Block 8b — investigate: the hearing leaves the retention window.
  {
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatAuthored listener;
    listener.hearing = true;
    listener.hearingRange = 10.0f;
    const AgentDefinitionId def = fx.addThreatDef(listener, "Listener");
    const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
    const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
    fx.settle();
    // The hearing record: a same-room hearing observation at the point the
    // candidate carries (the premise reads the hearing log, not a belief).
    world.events().publish(ObservationMade{Observation{
        threat, character, fx.a, {6.0f, 5.0f}, world.now(),
        kDefaultObservationConfidence, ObservationKind::kHearing}});
    fx.resolveAll();

    const ObjectiveCandidate candidate = fx.candidateFor(
        GenerationRuleId::kInvestigateDisturbance,
        PointTarget{{6.0f, 5.0f}});
    fx.injectCandidate(threat, candidate);
    CollectionResult sanity =
        collectObjectiveCandidatesDetailed(world, threat);
    REQUIRE(sanity.set.generated.size() == 1u);

    // The hearing ages out of the retention window (30 s): the premise
    // fails — no record at the point anymore.
    REQUIRE(fx.harness.advanceBy(SimDuration{31}) == Status::kOk);
    const CollectionResult excluded =
        collectObjectiveCandidatesDetailed(world, threat);
    REQUIRE(excluded.set.generated.empty());
    REQUIRE(excluded.excludedGenerated.size() == 1u);
    REQUIRE(excluded.excludedGenerated[0].reason ==
            CollectionFilterReason::kPremiseFails);
    REQUIRE(excluded.excludedGenerated[0].candidate.rule ==
            GenerationRuleId::kInvestigateDisturbance);
  }

  // Block 8c — search: the belief goes stale.
  {
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatAuthored seer;
    seer.vision = true;
    seer.visionRange = 10.0f;
    const AgentDefinitionId def = fx.addThreatDef(seer, "Staler");
    const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
    const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
    fx.settle();
    world.events().publish(ObservationMade{Observation{
        threat, character, fx.a, {6.0f, 5.0f}, world.now(),
        kDefaultObservationConfidence, ObservationKind::kSameRoom}});
    fx.resolveAll();

    const ObjectiveCandidate candidate = fx.candidateFor(
        GenerationRuleId::kSearchLastKnown, PointTarget{{6.0f, 5.0f}});
    fx.injectCandidate(threat, candidate);
    CollectionResult sanity =
        collectObjectiveCandidatesDetailed(world, threat);
    REQUIRE(sanity.set.generated.size() == 1u);

    // The belief ages past the staleness window: no fresh handle — the
    // premise fails.
    REQUIRE(fx.harness.advanceBy(SimDuration{31}) == Status::kOk);
    const CollectionResult excluded =
        collectObjectiveCandidatesDetailed(world, threat);
    REQUIRE(excluded.set.generated.empty());
    REQUIRE(excluded.excludedGenerated.size() == 1u);
    REQUIRE(excluded.excludedGenerated[0].reason ==
            CollectionFilterReason::kPremiseFails);
    REQUIRE(excluded.excludedGenerated[0].candidate.rule ==
            GenerationRuleId::kSearchLastKnown);
  }

  // Block 8d — guard: a fresh character belief appears (the negative
  // trigger lapses).
  {
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatAuthored guarder;
    guarder.vision = true;
    guarder.visionRange = 10.0f;
    guarder.canGuard = true;
    const AgentDefinitionId def = fx.addThreatDef(guarder, "Lapsed");
    const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
    fx.settle();

    // No belief yet: the guard's negative trigger holds — the candidate is
    // collected (the positive direction, pinned for contrast).
    const ObjectiveCandidate candidate =
        fx.candidateFor(GenerationRuleId::kGuardLocation, StayTarget{});
    fx.injectCandidate(threat, candidate);
    CollectionResult sanity =
        collectObjectiveCandidatesDetailed(world, threat);
    REQUIRE(sanity.set.generated.size() == 1u);
    REQUIRE(sanity.excludedGenerated.empty());

    // A fresh character belief appears: the trigger lapses — the premise
    // fails, the candidate is excluded.
    const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
    world.events().publish(ObservationMade{Observation{
        threat, character, fx.a, {6.0f, 5.0f}, world.now(),
        kDefaultObservationConfidence, ObservationKind::kSameRoom}});
    fx.resolveAll();
    const CollectionResult excluded =
        collectObjectiveCandidatesDetailed(world, threat);
    REQUIRE(excluded.set.generated.empty());
    REQUIRE(excluded.excludedGenerated.size() == 1u);
    REQUIRE(excluded.excludedGenerated[0].reason ==
            CollectionFilterReason::kPremiseFails);
    REQUIRE(excluded.excludedGenerated[0].candidate.rule ==
            GenerationRuleId::kGuardLocation);
  }
}

// ---------------------------------------------------------------------------
// §5.9: scoring neutrality + no-leak battery — a threat's resolved scoring
// context is neutral (fear 0, authored attributes, healthy condition, no
// personality): its scores are bit-identical to the default context's. A
// threat's belief never leaks into another threat's work; a threat's unit
// of work never reads another's holdings/plans/pool; and the authoritative
// position never enters a threat's plan (the planner-level belief-vs-truth
// pin).
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: scoring is neutral, belief never leaks, units "
          "of work are isolated, truth never enters a plan",
          "[threat-planning]") {
  // Block 9a — scoring neutrality: the traced chain resolves a NEUTRAL
  // context for a neutral threat, and its scores are bit-identical to the
  // default context's.
  {
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addThreatDef(fullAuthored(), "Neutral");
    const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
    fx.settle();

    // The guard candidate (the premise holds: no belief at all).
    const ObjectiveCandidate candidate =
        fx.candidateFor(GenerationRuleId::kGuardLocation, StayTarget{});
    fx.injectCandidate(threat, candidate);

    const SelectionDiagnostics diag =
        runDecisionSelectionTraced(world, threat);
    // The resolved context is neutral: fear 0, healthy condition.
    REQUIRE(diag.context.fearFraction == 0.0f);
    REQUIRE(diag.context.condition.get(PhysicalDimension::kHealth) == 100);
    REQUIRE(diag.context.condition.get(PhysicalDimension::kFatigue) == 0);
    // The attributes are the authored (neutral) set — every axis 50.
    for (const AttributeKind kind : kAllAttributes) {
      REQUIRE(diag.context.attributes.get(kind) == kNeutralAttributeValue);
    }
    // Bit-identical scores: the resolved context and the default context
    // score the candidate the same (the neutrality's operational meaning).
    REQUIRE(scoreObjective(candidate, kDefaultEvaluationTerms, diag.context)
                .total ==
            scoreObjective(candidate, kDefaultEvaluationTerms,
                           EvaluationContext{})
                .total);
  }

  // Block 9b — no leak: t1 believes the character; t2 (in the isolated
  // room) never does. t2's committed objective and collection reference no
  // character entity.
  {
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatAuthored seer;
    seer.vision = true;
    seer.visionRange = 10.0f;
    ThreatAuthored guarder;
    guarder.vision = true;
    guarder.visionRange = 10.0f;
    guarder.canGuard = true;
    const AgentDefinitionId seerDef = fx.addThreatDef(seer, "Believer");
    const AgentDefinitionId guardDef = fx.addThreatDef(guarder, "Isolated");
    const ThreatId t1 = fx.spawnThreatAt(seerDef, fx.a, {4.0f, 5.0f});
    const ThreatId t2 = fx.spawnThreatAt(guardDef, fx.isolated, {43.0f, 5.0f});
    const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
    fx.settle();

    // Only t1 perceives the character (vision is same-room only).
    updatePerception(world);
    fx.resolveAll();
    generateThreatObjectives(world);
    fx.resolveAll();

    // t1: the pursuit committed (the entity target).
    const ObjectiveEntry *t1Follow =
        findHeld(world, AgentId(t1), ObjectiveType::kFollow);
    REQUIRE(t1Follow != nullptr);
    REQUIRE(std::get<EntityTarget>(t1Follow->instance.target).entity ==
            EntityId(character));
    // t2: the guard committed (the stay target) — and t2 never believed.
    const ObjectiveEntry *t2Stay =
        findHeld(world, AgentId(t2), ObjectiveType::kStay);
    REQUIRE(t2Stay != nullptr);
    REQUIRE(std::holds_alternative<StayTarget>(t2Stay->instance.target));
    REQUIRE(findKnownEntity(world, AgentId(t2), character) == nullptr);

    // t2's collection references no character entity — the belief stays in
    // t1's head (structural: the candidate/holding targets carry no such
    // reference).
    const ObjectiveCandidateSet t2Set =
        collectObjectiveCandidates(world, AgentId(t2));
    for (const ObjectiveEntry &entry : t2Set.held) {
      const EntityTarget *entity =
          std::get_if<EntityTarget>(&entry.instance.target);
      if (entity != nullptr) {
        REQUIRE(entity->entity != EntityId(character));
      }
    }
    for (const ObjectiveCandidate &candidate : t2Set.generated) {
      const EntityTarget *entity =
          std::get_if<EntityTarget>(&candidate.target);
      if (entity != nullptr) {
        REQUIRE(entity->entity != EntityId(character));
      }
    }
  }

  // Block 9c — unit-of-work isolation: t1's chain run never reads or
  // writes t2's holdings, plans or pool (the dumps are byte-identical
  // across t1's unit of work).
  {
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatAuthored seer;
    seer.vision = true;
    seer.visionRange = 10.0f;
    ThreatAuthored guarder;
    guarder.vision = true;
    guarder.visionRange = 10.0f;
    guarder.canGuard = true;
    const AgentDefinitionId seerDef = fx.addThreatDef(seer, "Worker1");
    const AgentDefinitionId guardDef = fx.addThreatDef(guarder, "Worker2");
    const ThreatId t1 = fx.spawnThreatAt(seerDef, fx.a, {4.0f, 5.0f});
    const ThreatId t2 = fx.spawnThreatAt(guardDef, fx.isolated, {43.0f, 5.0f});
    fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
    fx.settle();
    updatePerception(world);
    fx.resolveAll();
    generateThreatObjectives(world);
    fx.resolveAll();

    // t2's state, snapshotted.
    const std::vector<std::string> holdingsBefore =
        dumpHoldings(world, {AgentId(t2)});
    const std::vector<std::string> plansBefore =
        dumpPlans(world, {AgentId(t2)});
    const auto *t2PoolBefore = findGeneratedCandidates(world, AgentId(t2));
    const std::size_t poolBefore =
        t2PoolBefore == nullptr ? 0u : t2PoolBefore->size();
    // t1's unit of work runs — t1's chain only.
    runDecisionSelection(world, AgentId(t1));
    fx.resolveAll();
    // t2's state is byte-identical: t1's work never touched it.
    REQUIRE(dumpHoldings(world, {AgentId(t2)}) == holdingsBefore);
    REQUIRE(dumpPlans(world, {AgentId(t2)}) == plansBefore);
    const auto *t2PoolAfter = findGeneratedCandidates(world, AgentId(t2));
    const std::size_t poolAfter =
        t2PoolAfter == nullptr ? 0u : t2PoolAfter->size();
    REQUIRE(poolAfter == poolBefore);
  }

  // Block 9d — truth never enters a plan (the planner-level pin): the
  // threat believes the character in A; the character authoritatively sits
  // in C; the threat's plan targets A — the believed room, never C.
  {
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatAuthored seer;
    seer.vision = true;
    seer.visionRange = 10.0f;
    const AgentDefinitionId def = fx.addThreatDef(seer, "Planner");
    const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
    const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
    fx.settle();
    world.events().publish(ObservationMade{Observation{
        threat, character, fx.a, {6.0f, 5.0f}, world.now(),
        kDefaultObservationConfidence, ObservationKind::kSameRoom}});
    fx.resolveAll();
    // The threat is repositioned to B; the character authoritatively moves
    // to C — the belief still places it in A.
    REQUIRE(setThreatLocation(world, threat, fx.b, {14.0f, 5.0f}) ==
            Status::kOk);
    REQUIRE(setLocation(world, character, fx.c, {24.0f, 5.0f}) ==
            Status::kOk);

    const NavigationGraph nav = NavigationGraph::build(world.environment());
    const PlanningContext ctx{world,
                              nav,
                              threat,
                              ObjectiveType::kInvestigate,
                              PointTarget{{6.0f, 5.0f}},
                              ObjectiveId{},
                              PlanningBounds{}};
    const PlanResult result = GOAPPlanner::plan(ctx);
    REQUIRE(result.status == PlanStatus::kSuccess);
    bool sawMoveToBelieved = false;
    for (const PlannedAction &step : result.plan->steps) {
      if (fx.kindOfAction(step.action) == ActionKind::kMove) {
        const RoomParameter *room =
            std::get_if<RoomParameter>(&step.parameter);
        REQUIRE(room != nullptr);
        REQUIRE(room->room == fx.a); // The BELIEVED room — never C.
        sawMoveToBelieved = true;
      }
    }
    REQUIRE(sawMoveToBelieved);
    // Belief-vs-truth data: the belief says A; the truth says C.
    const KnownEntity *belief = findKnownEntity(world, threat, character);
    REQUIRE(belief != nullptr);
    REQUIRE(belief->lastKnownRoom == fx.a);
    REQUIRE(fx.roomOf(character) == fx.c);
  }
}

// ---------------------------------------------------------------------------
// §5.10: determinism — twin worlds with the same seed and the same step
// sequence produce byte-identical positions, holdings, plans and event
// streams; and the merged walk serialises door crossings in token order
// (threat-first and character-first — the order is the token's, never the
// kind's).
// ---------------------------------------------------------------------------

/// The twin determinism scenario: the threat believes the character, the
/// character leaves, the threat is repositioned — the search commits at the
/// believed point and the threat walks. Returns the run's full digest.
struct TwinDigest {
  std::vector<std::string> holdings;
  std::vector<std::string> plans;
  std::string events;
  Vec2 threatPos;
  Vec2 characterPos;
};

TwinDigest runThreatTwinScenario() {
  ThreatPlanningWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  const AgentDefinitionId def = fx.addThreatDef(fullAuthored(), "Twin");
  const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
  const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
  fx.settle();
  // Turn 1: the belief installs; the same-room pursuit cycle runs.
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  fx.resolveAll();
  // Belief-vs-truth: the character leaves for C; the threat is
  // repositioned to B — the pursuit's goal (the believed room A) now
  // differs from the threat's own: a real plan, and the threat walks.
  REQUIRE(setLocation(world, character, fx.c, {24.0f, 5.0f}) == Status::kOk);
  REQUIRE(setThreatLocation(world, threat, fx.b, {14.0f, 5.0f}) ==
          Status::kOk);
  REQUIRE(fx.harness.runSteps(25) == Status::kOk);
  fx.resolveAll();
  TwinDigest digest;
  digest.holdings = dumpHoldings(world, {AgentId(threat), AgentId(character)});
  digest.plans = dumpPlans(world, {AgentId(threat), AgentId(character)});
  digest.events = renderPipeline(fx.recorder());
  digest.threatPos = fx.positionOf(threat);
  digest.characterPos = fx.positionOf(character);
  return digest;
}

TEST_CASE("Threat planning: determinism — twin worlds are byte-identical, "
          "the merged walk serialises in token order",
          "[threat-planning]") {
  // Block 10a — the merged walk: threat and character route through the
  // same closed door; the crossings serialise in token order (the lower
  // token's events precede the higher token's, within every step).
  {
    // Threat spawned first: the threat's token precedes the character's.
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addThreatDef(fullAuthored(), "First");
    const ThreatId threat = fx.spawnThreatAt(def, fx.a, {5.0f, 5.0f});
    const CharacterId character = fx.spawnCharacterAt(fx.a, {3.0f, 5.0f});
    REQUIRE(threat.raw() < character.raw()); // Spawn order == token order.
    fx.settle();
    REQUIRE(startMovement(world, threat,
                          fx.routeBetween(fx.a, fx.b)) == Status::kOk);
    REQUIRE(startMovement(world, character,
                          fx.routeBetween(fx.a, fx.b)) == Status::kOk);
    REQUIRE(fx.harness.runSteps(8) == Status::kOk);
    fx.resolveAll();
    REQUIRE(fx.roomOf(threat) == fx.b);
    REQUIRE(fx.roomOf(character) == fx.b);
    // The door ends kClosed: each crossing found it closed (the first
    // restored it after its own passage), opened, passed and restored.
    REQUIRE(fx.doorAB() == DoorStatus::kClosed);
    const std::vector<CharacterEnteredRoom> entered =
        fx.recorder().ofType<CharacterEnteredRoom>();
    REQUIRE(entered.size() == 2u);
    REQUIRE(entered[0].character == AgentId(threat)); // Lower token first.
    REQUIRE(entered[1].character == AgentId(character));
  }
  {
    // The reverse spawn order: the character's token precedes the threat's
    // — the character crosses first (the order is the token's, never the
    // kind's).
    ThreatPlanningWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const CharacterId character = fx.spawnCharacterAt(fx.a, {5.0f, 5.0f});
    const AgentDefinitionId def = fx.addThreatDef(fullAuthored(), "Second");
    const ThreatId threat = fx.spawnThreatAt(def, fx.a, {3.0f, 5.0f});
    REQUIRE(character.raw() < threat.raw());
    fx.settle();
    REQUIRE(startMovement(world, character,
                          fx.routeBetween(fx.a, fx.b)) == Status::kOk);
    REQUIRE(startMovement(world, threat,
                          fx.routeBetween(fx.a, fx.b)) == Status::kOk);
    REQUIRE(fx.harness.runSteps(8) == Status::kOk);
    fx.resolveAll();
    REQUIRE(fx.roomOf(threat) == fx.b);
    REQUIRE(fx.roomOf(character) == fx.b);
    REQUIRE(fx.doorAB() == DoorStatus::kClosed);
    const std::vector<CharacterEnteredRoom> entered =
        fx.recorder().ofType<CharacterEnteredRoom>();
    REQUIRE(entered.size() == 2u);
    REQUIRE(entered[0].character == AgentId(character)); // Lower token first.
    REQUIRE(entered[1].character == AgentId(threat));
  }

  // Block 10b — twin worlds: the same seed and the same step sequence
  // produce byte-identical positions, holdings, plans and event streams.
  const TwinDigest first = runThreatTwinScenario();
  const TwinDigest second = runThreatTwinScenario();
  // The scenario ran something (a non-trivial digest — the walk happened).
  REQUIRE(first.events.find("ObjStarted(") != std::string::npos);
  REQUIRE(first.events.find("Moved(") != std::string::npos);
  // Byte-identical across the twins.
  REQUIRE(second.holdings == first.holdings);
  REQUIRE(second.plans == first.plans);
  REQUIRE(second.events == first.events);
  REQUIRE(second.threatPos.x == first.threatPos.x);
  REQUIRE(second.threatPos.y == first.threatPos.y);
  REQUIRE(second.characterPos.x == first.characterPos.x);
  REQUIRE(second.characterPos.y == first.characterPos.y);
}

// ---------------------------------------------------------------------------
// §5.11: destroy integrity — a threat destroyed mid-move: its record is
// swept (sweepDeadRecords, the reasoned path), its holdings and plan are
// invisible (the dead-owner filter), nothing dangles and nothing crashes;
// the character's own chain runs on, unaffected.
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: a threat destroyed mid-move leaves no dangling "
          "state — the character's chain runs on",
          "[threat-planning]") {
  ThreatPlanningWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The threat (vision + canSearch) believes the character in B; the
  // character carries its own kMoveToLocation objective (a hand-built plan
  // — the character's chain runs in parallel).
  ThreatAuthored authored;
  authored.vision = true;
  authored.visionRange = 10.0f;
  authored.canSearch = true;
  const AgentDefinitionId def = fx.addThreatDef(authored, "Doomed");
  const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
  const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
  fx.settle();
  world.events().publish(ObservationMade{Observation{
      threat, character, fx.b, {13.0f, 5.0f}, world.now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  generateThreatObjectives(world);
  fx.resolveAll();
  const ObjectiveEntry *search =
      findHeld(world, threat, ObjectiveType::kInvestigate);
  REQUIRE(search != nullptr);
  const ObjectiveId searchId = search->instance.id;
  runDecisionLoop(world);
  fx.resolveAll();

  // The character's own objective + plan (parallel work).
  const ObjectiveId charObj = fx.insert(ObjectiveType::kMoveToLocation,
                                        RoomTarget{fx.b},
                                        ObjectivePersistence::kPersistent,
                                        character);
  fx.engageManual(charObj, character,
                  {fx.mkStep(ActionKind::kMove, RoomParameter{fx.b})});

  // Drive both walks until the threat is mid-move with its record in
  // flight (the kMove step started, the movement active). Time advances
  // with each tick: the door op is a timed action (its duration must be
  // consumed before the kMove step starts).
  for (int i = 0; i < 8; ++i) {
    REQUIRE(fx.harness.advanceBy(SimDuration{1}) == Status::kOk);
    updateActions(world);
    updateMovement(world);
    fx.resolveAll();
    const MovementState *mv = findMovement(world, threat);
    if (mv != nullptr && mv->status == MovementStatus::kMoving &&
        world.executions().find(world, threat) != nullptr) {
      break;
    }
  }
  const MovementState *midMove = findMovement(world, threat);
  REQUIRE(midMove != nullptr);
  REQUIRE(midMove->status == MovementStatus::kMoving);
  REQUIRE(world.executions().find(world, threat) != nullptr); // In flight.

  // The threat dies mid-move.
  REQUIRE(world.entities().destroy(EntityId(threat)) == Status::kOk);
  fx.resolveAll();
  REQUIRE(findAgent(world, threat) == nullptr);
  REQUIRE(findMovement(world, threat) == nullptr); // Fail-closed: null.

  // The record is swept through the reasoned path (ActionInterrupted, the
  // dead agent's id as data); the holdings and plan are invisible.
  updateActions(world);
  fx.resolveAll();
  REQUIRE(world.executions().find(world, threat) == nullptr); // Swept.
  bool sawInterrupted = false;
  for (const ActionInterrupted &event :
       fx.recorder().ofType<ActionInterrupted>()) {
    if (event.actor == AgentId(threat)) {
      sawInterrupted = true;
    }
  }
  REQUIRE(sawInterrupted);
  REQUIRE(fx.objectives().findSet(world, threat) == nullptr); // Invisible.
  REQUIRE(fx.plans().find(world, searchId) == nullptr);       // Invisible.

  // Nothing crashes, nothing dangles: the systems run on over the world
  // without the threat.
  runDecisionLoop(world);
  generateThreatObjectives(world);
  updateMovement(world);
  fx.resolveAll();

  // The character's chain runs on, unaffected: it arrives at B and its
  // objective completes (the canonical turn composes the done-judgement).
  REQUIRE(fx.harness.runSteps(40) == Status::kOk);
  fx.resolveAll();
  REQUIRE(fx.roomOf(character) == fx.b);
  REQUIRE(fx.objectives().find(world, charObj) == nullptr); // Completed.
  REQUIRE(fx.plans().find(world, charObj) == nullptr);      // Reclaimed.
}

// ---------------------------------------------------------------------------
// §5.12: the character-chain regression + diagnostics — the character's
// decision/movement/planning surface runs untouched beside a live threat
// (the full suite's green is the global form; this is the compact pin),
// and the diagnostics store records CHARACTERS ONLY (the kind guard: a
// threat runs the chain UNRECORDED — its event stream appends, the store
// does not).
// ---------------------------------------------------------------------------

TEST_CASE("Threat planning: the character chain runs untouched beside the "
          "threat — diagnostics record characters only",
          "[threat-planning]") {
  ThreatPlanningWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The threat (vision + canGuard) cycles its same-room pursuit; the
  // character runs its own order-driven chain through the closed door.
  const AgentDefinitionId def = fx.addThreatDef(fullAuthored(), "Neighbor");
  const ThreatId threat = fx.spawnThreatAt(def, fx.a, {4.0f, 5.0f});
  const CharacterId character = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
  fx.settle();

  // The character's order: walk to B (the closed-door walk — the
  // character-side movement surface, exercised beside a live threat).
  REQUIRE(interpretOrder(world, character, MoveToRoom{fx.b}) ==
          OrderResult::kOk);
  fx.settle();

  // The canonical turn runs both chains: the character selects, plans and
  // walks to B; the threat cycles its pursuit (no movement — same room).
  REQUIRE(fx.harness.runSteps(40) == Status::kOk);
  fx.resolveAll();

  // The character's chain completed: it arrived at B.
  REQUIRE(fx.roomOf(character) == fx.b);
  bool sawCharacterMoved = false;
  for (const CharacterMoved &event : fx.recorder().ofType<CharacterMoved>()) {
    if (event.character == AgentId(character)) {
      sawCharacterMoved = true;
    }
  }
  REQUIRE(sawCharacterMoved);

  // The threat ran the chain UNRECORDED: its event stream appended (the
  // objective lifecycle is on the record channel), but the diagnostics
  // store — keyed by CharacterId only — records characters ONLY.
  bool sawThreatObjective = false;
  for (const ObjectiveStarted &event :
       fx.recorder().ofType<ObjectiveStarted>()) {
    if (event.owner == AgentId(threat)) {
      sawThreatObjective = true;
    }
  }
  REQUIRE(sawThreatObjective); // The threat's chain ran (events appended).
  REQUIRE(world.diagnostics().latest(CharacterId(character)) != nullptr);
  // The kind guard: the threat's raw token, forced into a CharacterId, has
  // NO diagnostic record — the store never recorded it.
  REQUIRE(world.diagnostics().latest(CharacterId(threat.raw())) == nullptr);
}