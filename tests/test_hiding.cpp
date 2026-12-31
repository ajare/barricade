// ---------------------------------------------------------------------------
// SIM-045: the [hiding] suite — the §5 verification battery.
//
// The proposal's §5 test plan, case by case: the vision gate's symmetric
// concealment skip (AC4) and the concealment-acoustics seam (D3 —
// re-founded by SIM-048 D4: concealment does not muffle noise; hearing
// is noise arrival), the hide
// lifecycle and the order's idempotence (AC1/D4/D11), the three reveal
// paths (D2 — movement crossing, landed attack, search discovery), the
// search contest's three outcomes with the graded observation (AC2/AC3/
// AC5/D5/D6), the twin-world determinism pin (§4.3), the two generation
// rules' triggers (D8 — the search chain and the lurk), the composition
// pins (D9 — search over pursue, attack over search), the explainability
// surface (the closed reason keys riding AnyEvent) and the character-chain
// regression pin.
//
// Driving posture (the test_threat_attacks.cpp precedent): the composed
// behaviours (the hide lifecycle, the end-to-end hunt, the composition
// pins) run the FULL canonical installation (installKnowledge +
// installActionExecutor + installDecisionLoop + installSimulationSystems)
// and drive the harness; the contest mechanics (the three outcomes, the
// determinism pin) and the rule triggers call the systems and handlers
// directly — the SIM-042 handler-level pattern — because that is the
// lightest harness that honestly exercises each claim.
//
// SEEDS and the draw script (the named-seed convention): the contest's
// ONE seeded draw rides kSearchStreamKey (action_executor.cpp — the key
// is .cpp-local by the SIM-006 convention, so the suite pins the OUTCOME
// the named seeds produce, verified against the shipped stream):
//
// - kHidingSeed (0x045C0DE5): under the authored contest (searcher
//   awareness 80, contender stealth 60 / agility 70 → p = 0.488048) the
//   stream's draws are 1, 1, 0 — the first two contested searches find,
//   the third misses. Under the NEUTRAL contest (p = 0.5 exactly) the
//   draws are 1, 1, 0, 0, 1, 0.
// - kHidingMissSeed (0x45C0DE6): under the authored contest the draws
//   are 0, 1, 1 — the first contested search MISSES, and the first two
//   draws DIFFER (which is what makes case 9's no-draw pin discriminating:
//   an empty-room search that consumed a draw would shift every later
//   draw of the stream and the twin comparison fails loudly).
//
// A constant change (the key, the base chance, the weights, the engine
// derivation) fails these pins loudly — which is the point: the seeds are
// part of the contract's recorded state.
// ---------------------------------------------------------------------------

#include "barricade/world/threat_objectives.hpp"

#include <catch.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/action.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/concealment.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/goap_planner.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/objective_generation.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/objective_scoring.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/sound.hpp"
#include "barricade/world/threat.hpp"
#include "barricade/world/world_state.hpp"
#include "support/event_recorder.hpp"
#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <entt/entity/registry.hpp>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the hiding suite (the explicit named-seed convention;
/// distinct from every other suite's seed). The search stream's draw
/// script under this seed is documented in the file header.
constexpr std::uint64_t kHidingSeed = 0x045C0DE5ULL;

/// The miss-seed companion (the file header's draw script): the first
/// contested search misses; the first two draws differ — the no-draw
/// pin's discriminator.
constexpr std::uint64_t kHidingMissSeed = 0x45C0DE6ULL;

/// The authored contest attributes: the searcher's awareness, the
/// contender's stealth and agility (the contest's three inputs).
constexpr AttributeValue kSeekerAwareness = 80;
constexpr AttributeValue kHiderStealth = 60;
constexpr AttributeValue kHiderAgility = 70;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_threat_attacks.cpp / test_threat_objectives.cpp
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

// ---------------------------------------------------------------------------
// Shared helpers (the test_threat_attacks.cpp patterns)
// ---------------------------------------------------------------------------

/// Bit-exact float comparison (the scoring-suite helper, local copy).
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// Seed a belief through the knowledge layer's input seam: \c observer
/// holds \c observed in \c room at \c pos, now (the test_decision_loop.cpp
/// precedent — the perception system's output is the test's to construct).
void seedBelief(WorldState &world, EntityId observer, EntityId observed,
                RoomId room, const Vec2 &pos) {
  world.events().publish(ObservationMade{Observation{
      observer, observed, room, pos, world.now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  world.events().resolve(world);
}

/// The concealment seam write (the handler-level pins' input — the
/// production write sites are the kHide completion and the three reveal
/// paths; the test mints the same state directly so the gating/rule/contest
/// pins stay unit-level, the setRetreatRecord precedent).
void setHidden(WorldState &world, EntityId id, bool hidden) {
  entt::entity entity{};
  REQUIRE(EntityRegistry::tokenToEntt(id, entity));
  ConcealmentState *concealment =
      world.entities().enttRegistry().try_get<ConcealmentState>(entity);
  REQUIRE(concealment != nullptr); // Both spawn paths attach it.
  concealment->hidden = hidden;
}

/// The builtin ActionId of \c kind, resolved from the registry (never
/// hard-coded).
ActionId actionIdOf(const WorldState &world, ActionKind kind) {
  for (const auto &[id, def] : world.actions().definitions()) {
    if (def.kind == kind) {
      return id;
    }
  }
  return ActionId{}; // Unreachable for the builtin kinds; loud if it is.
}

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

/// The number of objectives \c owner holds (any type, any slot).
std::size_t heldCount(const WorldState &world, AgentId owner) {
  const ObjectiveSet *set = world.objectives().findSet(world, owner);
  return set == nullptr ? 0u : set->heldCount();
}

/// Insert a kSearchArea objective through the real manager; REQUIREs
/// kInserted. The hand-built shape the contest pins drive (the
/// generation-level pins live in their own cases).
ObjectiveId insertSearchObjective(WorldState &world, AgentId owner,
                                  const Vec2 &point,
                                  ObjectivePersistence persistence) {
  ObjectiveId id;
  ObjectiveDefinition def;
  def.type = ObjectiveType::kSearchArea;
  def.persistence = persistence;
  REQUIRE(world.objectives().insertObjective(
              world, owner, def, SearchAreaTarget{point},
              ObjectiveSource::kInternal, 0.8f, id) ==
          ObjectiveInsertResult::kInserted);
  return id;
}

/// Insert a kAttack objective through the real manager; REQUIREs
/// kInserted (the test_threat_attacks.cpp helper).
ObjectiveId insertAttackObjective(WorldState &world, AgentId owner,
                                  EntityId target,
                                  ObjectivePersistence persistence) {
  ObjectiveId id;
  ObjectiveDefinition def;
  def.type = ObjectiveType::kAttack;
  def.persistence = persistence;
  REQUIRE(world.objectives().insertObjective(
              world, owner, def, AttackTarget{target},
              ObjectiveSource::kInternal, 0.8f, id) ==
          ObjectiveInsertResult::kInserted);
  return id;
}

/// Engage a hand-built [kSearch] plan (the executor's input — the
/// parameterless step, the kWait/kStop shape).
void engageSearchPlan(WorldState &world, ObjectiveId objectiveId,
                      AgentId owner) {
  Plan plan;
  plan.objective = objectiveId;
  PlannedAction step;
  step.action = actionIdOf(world, ActionKind::kSearch);
  step.parameter = NoParameter{};
  step.cost = 1.0f;
  plan.steps.push_back(std::move(step));
  plan.totalCost = 1.0f; // The steps' costs summed (one step at 1.0f).
  REQUIRE(world.plans().engage(world, owner, plan) ==
          PlanEngageResult::kEngaged);
}

/// Engage a hand-built [kAttack(target)] plan (the executor's input).
void engageAttackPlan(WorldState &world, ObjectiveId objectiveId,
                      AgentId owner, EntityId target) {
  Plan plan;
  plan.objective = objectiveId;
  PlannedAction step;
  step.action = actionIdOf(world, ActionKind::kAttack);
  step.parameter = EntityParameter{target};
  step.cost = 1.0f;
  plan.steps.push_back(std::move(step));
  plan.totalCost = 1.0f;
  REQUIRE(world.plans().engage(world, owner, plan) ==
          PlanEngageResult::kEngaged);
}

/// Drive the executor one turn at the CURRENT time (the start pipeline:
/// preconditions, the gate, the commit — ActionStarted or the failure).
void execNow(SimHarness &harness) {
  WorldState &world = harness.world();
  updateActions(world);
  world.events().resolve(world);
}

/// Advance the clock one second and drive the executor one turn (the
/// timed kinds' completion point — the search's resolution).
void execTurn(SimHarness &harness) {
  WorldState &world = harness.world();
  REQUIRE(harness.advanceBy(SimDuration{1}) == Status::kOk);
  updateActions(world);
  world.events().resolve(world);
}

/// The route's edge list between two rooms (the test_movement.cpp
/// helper).
std::vector<NavigationEdge> routeBetween(WorldState &world, RoomId from,
                                         RoomId to) {
  std::vector<RoomId> path;
  std::vector<NavigationEdge> edges;
  REQUIRE(world.environment().findPath(from, to, path, edges) ==
          PathResult::kOk);
  return edges;
}

/// An attribute set: the listed axes at their values, every other axis
/// neutral (the attributesWithAxis probe shape, multi-axis).
AttributeSet authoredAttributes(
    std::initializer_list<std::pair<AttributeKind, AttributeValue>>
        overrides) {
  std::array<AttributeValue, kAttributeCount> values{};
  values.fill(kNeutralAttributeValue);
  for (const auto &[kind, value] : overrides) {
    values[static_cast<std::size_t>(kind)] = value;
  }
  auto set = AttributeSet::tryCreate(values);
  REQUIRE(set.has_value());
  return *set;
}

/// The authored threat shape, one field per knob the rules and the
/// executor read. Defaults are the fail-closed direction: no senses, no
/// capabilities, neutral attributes.
struct ThreatShape {
  bool vision = false;
  float visionRange = 0.0f;
  bool hearing = false;
  float hearingRange = 0.0f;
  bool canSearch = false;
  bool canHide = false;
  bool canGuard = false;
  bool canAttack = false;
  ConditionValue damage = 0;
  float accuracy = 0.0f;
  AttributeSet attributes = AttributeSet::neutral();
};

/// Materialise the authored shape into ThreatProperties.
ThreatProperties propertiesOf(const ThreatShape &shape) {
  ThreatProperties props;
  props.senses.vision = shape.vision;
  props.senses.visionRange = shape.visionRange;
  props.senses.hearing = shape.hearing;
  props.senses.hearingRange = shape.hearingRange;
  props.capabilities.canSearch = shape.canSearch;
  props.capabilities.canHide = shape.canHide;
  props.capabilities.canGuard = shape.canGuard;
  props.capabilities.canAttack = shape.canAttack;
  props.attack.damage = shape.damage;
  props.attack.accuracy = shape.accuracy;
  props.attributes = shape.attributes;
  return props;
}

/// The contest chance, MIRRORED from the executor's arithmetic (the
/// constants are .cpp-local — kSearchBaseChance 0.5 and the three 0.3
/// weights, action_executor.cpp — so the test carries its own copy; a
/// drift fails the pins loudly). The term order and the clamp mirror
/// resolveSearch exactly; the neutral anchor is a theorem at every
/// attribute set: 0.5/0.5/0.5 → the base bit-for-bit.
float searchChanceOf(const WorldState &world, EntityId searcher,
                     EntityId contender) {
  const std::array<float, kAttributeCount> searcherFractions =
      attributeFractionsOf(world, searcher);
  const std::array<float, kAttributeCount> contenderFractions =
      attributeFractionsOf(world, contender);
  const float awareness = attributeFractionNormalised(
      searcherFractions[static_cast<std::size_t>(AttributeKind::kAwareness)]);
  const float stealth = attributeFractionNormalised(
      contenderFractions[static_cast<std::size_t>(AttributeKind::kStealth)]);
  const float agility = attributeFractionNormalised(
      contenderFractions[static_cast<std::size_t>(AttributeKind::kAgility)]);
  const float awarenessTerm =
      1.0f + (awareness - 0.5f) * 2.0f * 0.3f;
  const float stealthTerm =
      1.0f - (stealth - 0.5f) * 2.0f * 0.3f;
  const float agilityTerm =
      1.0f - (agility - 0.5f) * 2.0f * 0.3f;
  float chance = 0.5f * awarenessTerm * stealthTerm * agilityTerm;
  if (chance < 0.0f) {
    chance = 0.0f;
  } else if (chance > 1.0f) {
    chance = 1.0f;
  }
  return chance;
}

/// True iff \c observations carries an entry observing \c target (the
/// observer-kind pins filter this way — other agents share the room).
bool seesTarget(const std::vector<Observation> &observations,
                EntityId target) {
  for (const Observation &obs : observations) {
    if (obs.observed == target) {
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// The hiding fixture: the chain A—(door)—B—(door)—C (the RetreatWorld
// shape — the movement case needs an adjacent room to cross into), the
// canonical installation, and the authored-content builders.
// ---------------------------------------------------------------------------

struct HidingWorld {
  SimHarness harness;
  RoomId a; // [0,10]×[0,10]
  RoomId b; // [10,20]×[0,10] — door AB at (10, 5)
  RoomId c; // [20,30]×[0,10] — door BC at (20, 5)
  AgentDefinitionId characterDef; // the neutral "Victim"

  explicit HidingWorld(std::uint64_t seed) : harness(seed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    c = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(b, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // The canonical installation (the test_threat_attacks.cpp recipe).
    installKnowledge(world);
    installActionExecutor(world);
    installDecisionLoop(world);
    installSimulationSystems(harness.scheduler());
    REQUIRE(world.catalog().add(CharacterDefinition{"Victim", {}},
                                characterDef) == Status::kOk);
    world.events().resolve(world);
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }
  EventRecorder &recorder() noexcept { return harness.recorder(); }
  const EventRecorder &recorder() const noexcept { return harness.recorder(); }

  /// Resolve and drop the log — the "zero events" baseline.
  void settle() {
    world().events().resolve(world());
    harness.recorder().clear();
  }

  AgentDefinitionId addThreatDef(const std::string &name,
                                 const ThreatShape &shape) {
    AgentDefinitionId id;
    REQUIRE(world().catalog().add(
                ThreatDefinition{name, propertiesOf(shape)}, id) ==
            Status::kOk);
    return id;
  }

  AgentDefinitionId addCharacterDef(const std::string &name,
                                    CharacterProperties props) {
    AgentDefinitionId id;
    REQUIRE(world().catalog().add(CharacterDefinition{name, std::move(props)},
                                  id) == Status::kOk);
    return id;
  }

  ThreatId spawnThreatAt(AgentDefinitionId definition, RoomId room,
                         const Vec2 &pos) {
    ThreatId id;
    REQUIRE(spawnThreat(world(), definition, room, pos, id) == Status::kOk);
    return id;
  }

  CharacterId spawnCharacterAt(RoomId room, const Vec2 &pos) {
    return spawnCharacterAt(characterDef, room, pos);
  }

  CharacterId spawnCharacterAt(AgentDefinitionId definition, RoomId room,
                               const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), definition, room, pos, id) ==
            Status::kOk);
    return id;
  }

  /// The agent's concealment bit (findConcealment — the fail-safe
  /// accessor; every spawned kind carries the component).
  bool hiddenOf(AgentId agent) const {
    const ConcealmentState *concealment = findConcealment(world(), agent);
    REQUIRE(concealment != nullptr);
    return concealment->hidden;
  }

  /// The agent's live room (findAgent — kind-agnostic).
  RoomId roomOf(AgentId agent) const {
    const AgentState *state = findAgent(world(), agent);
    REQUIRE(state != nullptr);
    return state->room;
  }

  /// The agent's fatigue (the exertion axis).
  ConditionValue fatigueOf(AgentId agent) const {
    const PhysicalCondition *condition = findPhysicalCondition(world(), agent);
    REQUIRE(condition != nullptr);
    return condition->get(PhysicalDimension::kFatigue);
  }

  /// The agent's health (findPhysicalCondition).
  ConditionValue healthOf(AgentId agent) const {
    const PhysicalCondition *condition = findPhysicalCondition(world(), agent);
    REQUIRE(condition != nullptr);
    return condition->get(PhysicalDimension::kHealth);
  }

  /// Run one step; true once a SearchResolved has been recorded.
  bool stepUntilSearch(std::size_t maxSteps) {
    for (std::size_t i = 0; i < maxSteps; ++i) {
      harness.runSteps(1);
      if (!recorder().ofType<SearchResolved>().empty()) {
        return true;
      }
    }
    return false;
  }

  /// Run one step; true once an AttackResolved has been recorded.
  bool stepUntilAttack(std::size_t maxSteps) {
    for (std::size_t i = 0; i < maxSteps; ++i) {
      harness.runSteps(1);
      if (!recorder().ofType<AttackResolved>().empty()) {
        return true;
      }
    }
    return false;
  }
};

// ---------------------------------------------------------------------------
// The rule fixture: rooms only, the belief handler installed, NO scheduler
// systems — every system is called manually and harness.advanceBy moves
// time alone (the ThreatObjectivesFixture posture — the staleness and
// window cases stay precise).
// ---------------------------------------------------------------------------

struct RuleWorld {
  SimHarness harness;
  RoomId a; // [0,10]×[0,10]
  RoomId b; // [10,20]×[0,10] — adjacent; no door (beliefs cross rooms
            // freely — only the rules' room compare reads them)

  explicit RuleWorld(std::uint64_t seed) : harness(seed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    world.environment().compile(world.blueprint());
    installKnowledge(world); // The belief handler, once per world.
    world.events().resolve(world);
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }
  EventRecorder &recorder() noexcept { return harness.recorder(); }

  void settle() {
    world().events().resolve(world());
    harness.recorder().clear();
  }

  /// Advance simulation time with no systems registered — time moves,
  /// beliefs age, nothing else happens.
  void advance(int seconds) {
    REQUIRE(harness.advanceBy(SimDuration{seconds}) == Status::kOk);
  }

  /// One threat-generation run + resolution.
  void generate() {
    generateThreatObjectives(world());
    world().events().resolve(world());
  }

  AgentDefinitionId addThreatDef(const std::string &name,
                                 const ThreatShape &shape) {
    AgentDefinitionId id;
    REQUIRE(world().catalog().add(
                ThreatDefinition{name, propertiesOf(shape)}, id) ==
            Status::kOk);
    return id;
  }

  ThreatId spawnThreatAt(AgentDefinitionId definition, RoomId room,
                         const Vec2 &pos) {
    ThreatId id;
    REQUIRE(spawnThreat(world(), definition, room, pos, id) == Status::kOk);
    return id;
  }

  CharacterId spawnCharacterAt(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), characterDef(), room, pos, id) ==
            Status::kOk);
    return id;
  }

 private:
  /// The neutral character definition, added lazily (the rule pins need
  /// one live character per world).
  AgentDefinitionId characterDef() {
    if (characterDef_.valid()) {
      return characterDef_;
    }
    REQUIRE(world().catalog().add(CharacterDefinition{"Prey", {}},
                                  characterDef_) == Status::kOk);
    return characterDef_;
  }

  AgentDefinitionId characterDef_;
};

// ---------------------------------------------------------------------------
// The perception fixture: rooms + the belief handler; perception is driven
// manually (updatePerception + resolve — the perceiveAndResolve shape).
// ---------------------------------------------------------------------------

struct PerceptionWorld {
  SimHarness harness;
  RoomId a;
  RoomId b;

  explicit PerceptionWorld(std::uint64_t seed) : harness(seed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    world.environment().compile(world.blueprint());
    installKnowledge(world);
    world.events().resolve(world);
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }
  EventRecorder &recorder() noexcept { return harness.recorder(); }

  void settle() {
    world().events().resolve(world());
    harness.recorder().clear();
  }

  /// One perception pass + resolution: publishes this turn's
  /// observations and installs the beliefs.
  void perceiveAndResolve() {
    updatePerception(world());
    world().events().resolve(world());
  }

  AgentDefinitionId addThreatDef(const std::string &name,
                                 const ThreatShape &shape) {
    AgentDefinitionId id;
    REQUIRE(world().catalog().add(
                ThreatDefinition{name, propertiesOf(shape)}, id) ==
            Status::kOk);
    return id;
  }

  AgentDefinitionId addCharacterDef(const std::string &name,
                                    CharacterProperties props) {
    AgentDefinitionId id;
    REQUIRE(world().catalog().add(CharacterDefinition{name, std::move(props)},
                                  id) == Status::kOk);
    return id;
  }

  ThreatId spawnThreatAt(AgentDefinitionId definition, RoomId room,
                         const Vec2 &pos) {
    ThreatId id;
    REQUIRE(spawnThreat(world(), definition, room, pos, id) == Status::kOk);
    return id;
  }

  CharacterId spawnCharacterAt(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), characterDef(), room, pos, id) ==
            Status::kOk);
    return id;
  }

  CharacterId spawnCharacterAt(AgentDefinitionId definition, RoomId room,
                               const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), definition, room, pos, id) ==
            Status::kOk);
    return id;
  }

 private:
  AgentDefinitionId characterDef() {
    if (characterDef_.valid()) {
      return characterDef_;
    }
    REQUIRE(world().catalog().add(CharacterDefinition{"Watcher", {}},
                                  characterDef_) == Status::kOk);
    return characterDef_;
  }

  AgentDefinitionId characterDef_;
};

/// The entity's entt handle or test failure (the documented seam).
entt::entity enttHandle(EntityId id) {
  entt::entity handle{};
  REQUIRE(EntityRegistry::tokenToEntt(id, handle));
  return handle;
}

} // namespace

// ---------------------------------------------------------------------------
// Case 1 (§5.1, AC4/D3): the vision gate — a hidden character is not
// observed by same-room vision, from a THREAT observer AND from a
// CHARACTER observer (symmetric gating, Q2-A); the gate order holds at
// zero range; the non-hidden path is preserved (the shipped gate stays
// bit-identical for the non-concealed); the missing-component fail-safe
// reads as not hidden.
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: the vision gate — a hidden character is unseen by "
          "same-room vision from either observer kind; the non-hidden "
          "path is preserved",
          "[hiding]") {
  PerceptionWorld fx(kHidingSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // A vision threat and a character watcher in room A — the symmetric
  // observer pair (Q2-A: the gate is kind-agnostic).
  ThreatShape seerShape;
  seerShape.vision = true;
  seerShape.visionRange = 10.0f;
  const ThreatId seer =
      fx.spawnThreatAt(fx.addThreatDef("Seer", seerShape), fx.a,
                       {5.0f, 5.0f});
  const CharacterId watcher =
      fx.spawnCharacterAt(fx.a, {5.0f, 6.0f});

  // The target: one step from the seer, well inside both ranges.
  const CharacterId target = fx.spawnCharacterAt(fx.a, {5.0f, 7.0f});

  // Hidden → unseen by BOTH observer kinds (the symmetric skip).
  setHidden(world, EntityId(target), true);
  REQUIRE_FALSE(seesTarget(detectSameRoom(world, EntityId(seer)),
                           EntityId(target)));
  REQUIRE_FALSE(seesTarget(detectSameRoom(world, EntityId(watcher)),
                           EntityId(target)));

  // The gate order: a concealed target at ZERO range is still unseen —
  // the concealment check rides before the range arithmetic (D3's
  // placement: same-room compare → concealment → range).
  setLocation(world, target, fx.a, Vec2{5.0f, 5.0f});
  REQUIRE_FALSE(seesTarget(detectSameRoom(world, EntityId(seer)),
                           EntityId(target)));
  REQUIRE_FALSE(seesTarget(detectSameRoom(world, EntityId(watcher)),
                           EntityId(target)));

  // Neutral preservation: the SAME target, unhidden, IS observed by
  // both — the gate is the only difference (the SIM-036/040 pins ride
  // on this: the non-concealed path is bit-identical).
  setHidden(world, EntityId(target), false);
  REQUIRE(seesTarget(detectSameRoom(world, EntityId(seer)),
                     EntityId(target)));
  REQUIRE(seesTarget(detectSameRoom(world, EntityId(watcher)),
                     EntityId(target)));

  // The fail-safe accessor (D3/§4.4): a hand-built target WITHOUT the
  // component (entt-seam injection only — both spawn paths attach it)
  // reads as NOT hidden — seen as before. A dedicated fixture keeps the
  // bare pair clear of the other agents' observations.
  {
    PerceptionWorld bareWorld(kHidingSeed);
    WorldState &bare = bareWorld.world();
    const EntityId observer = bare.entities().create();
    auto &registry = bare.entities().enttRegistry();
    registry.emplace<AgentState>(enttHandle(observer),
                                 AgentState{bareWorld.a, {2.0f, 2.0f}});
    const EntityId bareTarget = bare.entities().create();
    registry.emplace<AgentState>(enttHandle(bareTarget),
                                 AgentState{bareWorld.a, {3.0f, 2.0f}});
    REQUIRE(findConcealment(bare, bareTarget) == nullptr);
    const std::vector<Observation> seen =
        detectSameRoom(bare, observer);
    REQUIRE(seen.size() == 1u); // The component-less target, seen.
    REQUIRE(seen[0].observed == bareTarget);
  }
}

// ---------------------------------------------------------------------------
// Case 2 (§5.2, D3 — re-founded by SIM-048 D4's concealment ruling):
// hearing is noise-arrival detection, and concealment does not muffle
// noise. A sound at a concealed character's position is still heard (the
// write site never reads ConcealmentState), the belief channel fills, and
// the record rides reason kHearing with the flat confidence. The
// footstep-emission integration — a concealed MOVING agent's footstep
// (stealth-modulated), and the still-agent silence that gives hide its
// acoustic teeth — is pinned in test_sound.cpp (SIM-048 §5 tests 10/11,
// D6.1/D9); this case pins the concealment-acoustics policy at the write
// site and the belief channel.
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: concealment does not muffle noise — a sound at a hidden "
          "character is still heard, and the belief forms",
          "[hiding]") {
  PerceptionWorld fx(kHidingSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // A hearer with a 6 m authored radius — sensitivity 6/10 = 0.6 under
  // SIM-048 D4 (the authored radius is the sensitivity numerator) — no
  // vision (the pin isolates hearing).
  ThreatShape earShape;
  earShape.hearing = true;
  earShape.hearingRange = 6.0f;
  const ThreatId ear =
      fx.spawnThreatAt(fx.addThreatDef("Ear", earShape), fx.a,
                       {2.0f, 5.0f});
  const CharacterId hidden = fx.spawnCharacterAt(fx.a, {6.0f, 5.0f});
  setHidden(world, EntityId(hidden), true);

  // The noise model: a 10 m-range footstep at the CONCEALED character's
  // position — capacity 10 × 0.6 = 6.0, budget 4.0 — is heard.
  // Concealment does not muffle (D4's recorded ruling: the write site
  // never reads ConcealmentState).
  emitSound(world, SoundSpec{SoundCategory::kFootstep, hidden, fx.a,
                             Vec2{6.0f, 5.0f}, 10.0f});
  fx.perceiveAndResolve();
  const KnownEntity *belief =
      findKnownEntity(world, EntityId(ear), EntityId(hidden));
  REQUIRE(belief != nullptr);
  REQUIRE(belief->lastKnownRoom == fx.a);

  // The published record: reason kHearing, the sound's room and position,
  // and the FLAT confidence — only the search contest grades (D5; the
  // vision path stays 1.0 too).
  bool heardStamped = false;
  for (const ObservationMade &made :
       fx.recorder().ofType<ObservationMade>()) {
    const Observation &obs = made.observation;
    if (obs.observer != EntityId(ear) || obs.observed != EntityId(hidden)) {
      continue;
    }
    REQUIRE(obs.reason == ObservationKind::kHearing);
    REQUIRE(obs.room == fx.a);
    REQUIRE(obs.position.x == 6.0f);
    REQUIRE(bitsEqual(obs.confidence, kDefaultObservationConfidence));
    heardStamped = true;
  }
  REQUIRE(heardStamped);

  // The budget still gates (hearing's own boundary — untouched by
  // concealment): 7.5 m > 6.0 capacity — nothing, hidden or not.
  setLocation(world, hidden, fx.a, Vec2{9.5f, 5.0f});
  emitSound(world, SoundSpec{SoundCategory::kFootstep, hidden, fx.a,
                             Vec2{9.5f, 5.0f}, 10.0f});
  fx.perceiveAndResolve();
  std::size_t beyondCapacity = 0;
  for (const ObservationMade &made :
       fx.recorder().ofType<ObservationMade>()) {
    const Observation &obs = made.observation;
    if (obs.observer == EntityId(ear) && obs.observed == EntityId(hidden) &&
        obs.position.x == 9.5f) {
      ++beyondCapacity;
    }
  }
  REQUIRE(beyondCapacity == 0u);

  // The vision control: a VISION-ONLY threat does not observe the
  // hidden character — no belief forms (the gate is the only channel,
  // and hearing is the one that admits).
  {
    PerceptionWorld visionWorld(kHidingSeed);
    ThreatShape visionShape;
    visionShape.vision = true;
    visionShape.visionRange = 10.0f;
    const ThreatId seer = visionWorld.spawnThreatAt(
        visionWorld.addThreatDef("Seer", visionShape), visionWorld.a,
        {2.0f, 5.0f});
    const CharacterId hider =
        visionWorld.spawnCharacterAt(visionWorld.a, {6.0f, 5.0f});
    setHidden(visionWorld.world(), EntityId(hider), true);
    visionWorld.perceiveAndResolve();
    // The seer observes nothing of the hider: NO ObservationMade of the
    // hider rides out (the gate is the only channel, and it skips the
    // concealed), and no belief forms for the seer. (Characters are
    // perception actors too — the hider's own senses may observe the
    // UNhidden seer; the pin is about the hidden target, not the room's
    // silence.)
    for (const ObservationMade &made :
         visionWorld.recorder().ofType<ObservationMade>()) {
      REQUIRE_FALSE(made.observation.observed == EntityId(hider));
    }
    REQUIRE(findKnownEntity(visionWorld.world(), EntityId(seer),
                            EntityId(hider)) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// Case 3 (§5.3, AC1/D4/D11): the hide lifecycle — the Hide order commits
// the kHide objective, the plan [kHide] engages, ActionStarted → the
// duration elapses → the state write → ActionCompleted (the house
// ordering), and the beat tires the hider (+1, the neutral scale).
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: the hide lifecycle — order, plan, action, the state "
          "write before ActionCompleted, and the exertion",
          "[hiding]") {
  HidingWorld fx(kHidingSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  const CharacterId hero = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
  fx.settle();

  // The baseline: not hidden, no fatigue spent (spawning is not
  // hiding — the component's default).
  REQUIRE_FALSE(fx.hiddenOf(hero));
  REQUIRE(fx.fatigueOf(hero) == 0);

  // The order commits the intention (D11): kHide, kPersistent (the
  // player's intention — the order path's treatment), kPlayer source,
  // kPlayerOrderPriority, HideTarget{} — the insert branch (the set is
  // empty).
  REQUIRE(interpretOrder(world, hero, Hide{}) == OrderResult::kOk);
  world.events().resolve(world);
  const ObjectiveEntry *hide =
      findHeld(world, hero, ObjectiveType::kHide);
  REQUIRE(hide != nullptr);
  REQUIRE(hide->slot == ObjectiveSlot::kPrimary);
  REQUIRE(bitsEqual(hide->priority, kPlayerOrderPriority));
  REQUIRE(hide->instance.source == ObjectiveSource::kPlayer);
  REQUIRE(hide->instance.definition.persistence ==
          ObjectivePersistence::kPersistent);
  REQUIRE(std::holds_alternative<HideTarget>(hide->instance.target));
  const ObjectiveId hideId = hide->instance.id;

  // The pipeline composes: selection holds it, the planner maps the
  // kHide goal to [kHide] (HiddenPredicate), the executor runs the beat
  // — the completion's state write precedes ActionCompleted (the house
  // order; the observable bracket: the flag is false before the run and
  // true from the completion's delivery on).
  for (int i = 0; i < 20 && !fx.hiddenOf(hero); ++i) {
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  }
  REQUIRE(fx.hiddenOf(hero));

  // The action chain: ActionStarted OF KIND kHide (the plan-shape
  // evidence at runtime), then ActionCompleted — the resolution's
  // record pair, in order.
  const ActionId hideAction = actionIdOf(world, ActionKind::kHide);
  std::size_t startAt = std::string::npos;
  std::size_t completedAt = std::string::npos;
  const auto &entries = fx.recorder().entries();
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (const ActionStarted *started =
            std::get_if<ActionStarted>(&entries.at(i).event)) {
      if (started->actor == AgentId(hero) && started->action == hideAction) {
        startAt = i;
      }
    } else if (const ActionCompleted *completed =
                   std::get_if<ActionCompleted>(&entries.at(i).event)) {
      if (completed->actor == AgentId(hero) &&
          completed->action == hideAction) {
        completedAt = i;
      }
    }
  }
  REQUIRE(startAt != std::string::npos);
  REQUIRE(completedAt != std::string::npos);
  REQUIRE(startAt < completedAt);

  // The objective completes through the plan bridge.
  bool sawCompleted = false;
  for (const ObjectiveCompleted &event :
       fx.recorder().ofType<ObjectiveCompleted>()) {
    if (event.objective == hideId) {
      sawCompleted = true;
    }
  }
  REQUIRE(sawCompleted);

  // No domain event rides the beat (D4's recorded refusal): the state
  // + ActionCompleted ARE the record — no concealment event exists, and
  // the discovery channel stayed untouched.
  REQUIRE(fx.recorder().ofType<SearchResolved>().empty());
  REQUIRE(fx.recorder().ofType<ObservationMade>().empty());
  REQUIRE(fx.recorder().ofType<ThreatDetected>().empty());

  // The exertion: kHideConditionEffects {kFatigue, 1} at completion
  // (the neutral attribute scale: ×1.0 exactly).
  REQUIRE(fx.fatigueOf(hero) == 1);
}

// ---------------------------------------------------------------------------
// Case 4 (§5.3, D11): the hide order's idempotence — already hidden →
// kAlreadyTrue, no objective churn, no action; and the replace branch —
// a second Hide while the kHide primary is held REPLACES it (the
// moveToRoom treatment mirrored), it does not duplicate.
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: the hide order is idempotent — already hidden "
          "answers kAlreadyTrue; a held kHide is replaced, not "
          "duplicated",
          "[hiding]") {
  // Block (a): the already-hidden no-op (the StayPut precedent's shape).
  {
    HidingWorld fx(kHidingSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const CharacterId hero = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    fx.settle();
    setHidden(world, EntityId(hero), true); // Already concealed.
    fx.recorder().clear();

    REQUIRE(interpretOrder(world, hero, Hide{}) ==
            OrderResult::kAlreadyTrue);
    world.events().resolve(world);
    // No churn: no objective, no action — nothing touched.
    REQUIRE(fx.recorder().ofType<ObjectiveStarted>().empty());
    REQUIRE(fx.recorder().ofType<ActionStarted>().empty());
    REQUIRE(heldCount(world, hero) == 0);
    REQUIRE(fx.hiddenOf(hero)); // The state is the test's, untouched.
  }

  // Block (b): the replace branch — a second Hide over a held kHide
  // primary replaces it (make-before-break; the displaced abandons).
  {
    HidingWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    const CharacterId hero = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    fx.settle();

    REQUIRE(interpretOrder(world, hero, Hide{}) == OrderResult::kOk);
    const ObjectiveEntry *first =
        findHeld(world, hero, ObjectiveType::kHide);
    REQUIRE(first != nullptr);
    const ObjectiveId firstId = first->instance.id;

    REQUIRE(interpretOrder(world, hero, Hide{}) == OrderResult::kOk);
    world.events().resolve(world);
    const ObjectiveEntry *second =
        findHeld(world, hero, ObjectiveType::kHide);
    REQUIRE(second != nullptr);
    REQUIRE(heldCount(world, hero) == 1); // Replaced, not duplicated.
    REQUIRE(second->instance.id != firstId); // A fresh issuance.
  }
}

// ---------------------------------------------------------------------------
// Case 5 (§5.4, D2 path 1): the movement reveal — the door crossing
// blows cover (the state write rides the movement system's only
// room-transition site, before CharacterEnteredRoom); the within-room
// leg phase keeps the concealment (the same-room shuffle pin — the one
// that makes big rooms hideable).
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: movement reveal — the door crossing blows cover; "
          "the within-room leg phase keeps it",
          "[hiding]") {
  HidingWorld fx(kHidingSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  const CharacterId hero = fx.spawnCharacterAt(fx.a, {2.0f, 5.0f});
  setHidden(world, EntityId(hero), true);
  fx.settle();

  // The route: A → B through the door at (10, 5).
  REQUIRE(startMovement(world, hero, routeBetween(world, fx.a, fx.b)) ==
          Status::kOk);

  // The leg phase: the character walks WITHIN room A — movement events,
  // no room entry yet, and the concealment HOLDS (the shuffle pin:
  // same-room movement does not reveal).
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(fx.roomOf(hero) == fx.a);
  REQUIRE(fx.recorder().ofType<CharacterEnteredRoom>().empty());
  REQUIRE(fx.hiddenOf(hero));

  // The crossing: run to the room entry — the reveal lands AT the
  // crossing, in the step that delivers CharacterEnteredRoom (the write
  // precedes the event inside the system — the house order; the
  // observable bracket: the flag is false by the entry event's delivery,
  // never later, and was true throughout the leg phase).
  bool entered = false;
  for (int i = 0; i < 30 && !entered; ++i) {
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    entered = !fx.recorder().ofType<CharacterEnteredRoom>().empty();
  }
  REQUIRE(entered);
  REQUIRE(fx.roomOf(hero) == fx.b);
  REQUIRE_FALSE(fx.hiddenOf(hero)); // Cover blown at the crossing.

  // The entry event names the new room (the record's own field).
  const std::vector<CharacterEnteredRoom> entries =
      fx.recorder().ofType<CharacterEnteredRoom>();
  REQUIRE(entries.size() == 1u);
  REQUIRE(entries[0].character == hero);
  REQUIRE(entries[0].room == fx.b);
}

// ---------------------------------------------------------------------------
// Case 6 (§5.5, D2 path 2): the attack reveal — a HIT on a concealed
// victim reveals the victim; a MISS leaves concealment intact; and the
// documented asymmetry: attacking WHILE hidden does not reveal the
// ATTACKER (the stealthy strike — the noise half has no model, SIM-048).
// The accuracy 1.0/0.0 authors make both outcomes deterministic (no
// seed sensitivity).
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: attack reveal — a landed blow reveals the victim, a "
          "miss leaves concealment, and the hidden attacker is never "
          "revealed by its own swing",
          "[hiding]") {
  // Block (a) — the hit reveals the victim (accuracy 1.0 always hits).
  {
    HidingWorld fx(kHidingSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatShape shape;
    shape.canAttack = true;
    shape.damage = 15;
    shape.accuracy = 1.0f;
    const ThreatId brute = fx.spawnThreatAt(
        fx.addThreatDef("Brute", shape), fx.a, {2.0f, 5.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    setHidden(world, EntityId(victim), true);
    // The kAttack preconditions (kKnowsAgent + kSameRoomAs,
    // action.hpp): the attacker's belief about the target is seeded
    // through the observation seam (the attack suite's setup pattern) —
    // without it the start pipeline fails the step closed.
    seedBelief(world, EntityId(brute), EntityId(victim), fx.a,
               {4.0f, 5.0f});
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(brute), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(brute), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness); // The completion: the resolution.

    const std::vector<AttackResolved> attacks =
        fx.recorder().ofType<AttackResolved>();
    REQUIRE(attacks.size() == 1u);
    REQUIRE(attacks[0].hit);
    REQUIRE_FALSE(fx.hiddenOf(victim)); // Cover blown (the victim).
    REQUIRE(fx.healthOf(victim) == 85);
  }

  // Block (b) — the miss leaves concealment (accuracy 0.0 never hits).
  {
    HidingWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    ThreatShape shape;
    shape.canAttack = true;
    shape.damage = 15;
    shape.accuracy = 0.0f;
    const ThreatId brute = fx.spawnThreatAt(
        fx.addThreatDef("Brute", shape), fx.a, {2.0f, 5.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    setHidden(world, EntityId(victim), true);
    // The kAttack preconditions (kKnowsAgent + kSameRoomAs,
    // action.hpp): the attacker's belief about the target is seeded
    // through the observation seam (the attack suite's setup pattern) —
    // without it the start pipeline fails the step closed.
    seedBelief(world, EntityId(brute), EntityId(victim), fx.a,
               {4.0f, 5.0f});
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(brute), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(brute), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness);

    const std::vector<AttackResolved> attacks =
        fx.recorder().ofType<AttackResolved>();
    REQUIRE(attacks.size() == 1u);
    REQUIRE_FALSE(attacks[0].hit);
    REQUIRE(fx.hiddenOf(victim)); // The swing whiffed; cover holds.
    REQUIRE(fx.healthOf(victim) == 100);
  }

  // Block (c) — the stealthy strike: a HIDDEN attacker's landed blow
  // does NOT reveal the attacker (the reveal is the VICTIM's only —
  // D2's documented asymmetry).
  {
    HidingWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    ThreatShape shape;
    shape.canAttack = true;
    shape.damage = 15;
    shape.accuracy = 1.0f;
    const ThreatId brute = fx.spawnThreatAt(
        fx.addThreatDef("Brute", shape), fx.a, {2.0f, 5.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    setHidden(world, EntityId(brute), true); // The ATTACKER hides.
    seedBelief(world, EntityId(brute), EntityId(victim), fx.a,
               {4.0f, 5.0f}); // The preconditions' knowledge input.
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(brute), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(brute), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness);

    const std::vector<AttackResolved> attacks =
        fx.recorder().ofType<AttackResolved>();
    REQUIRE(attacks.size() == 1u);
    REQUIRE(attacks[0].hit);
    REQUIRE(fx.hiddenOf(brute)); // The stealthy strike: cover holds.
    REQUIRE(fx.healthOf(victim) == 85); // The blow landed anyway.
  }
}

// ---------------------------------------------------------------------------
// Case 7 (§5.6, AC2/AC3/AC5): the search contest SUCCEEDS — the full
// §4.2 chain end to end: the belief ages past the sight gap, the search
// rule fires, the plan [kSearch] engages, the seeded draw wins: the
// contender is revealed, ObservationMade publishes with confidence ==
// the computed clamped p (the graded field's FIRST grader),
// SearchResolved{kFound} rides out, and the belief refreshes through
// the shipped handler.
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: the search contest succeeds — the revealed contender, "
          "the graded observation and the refreshed belief all ride the "
          "found resolution",
          "[hiding]") {
  HidingWorld fx(kHidingSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The searcher: canSearch, authored awareness 80; no canAttack /
  // canGuard — the pursuit-only composition (case 13 owns the rest).
  ThreatShape seekerShape;
  seekerShape.canSearch = true;
  seekerShape.attributes =
      authoredAttributes({{AttributeKind::kAwareness, kSeekerAwareness}});
  const ThreatId seeker = fx.spawnThreatAt(
      fx.addThreatDef("Seeker", seekerShape), fx.a, {2.0f, 5.0f});
  // The hider: authored stealth 60, agility 70 — the contest's two
  // defender terms (Q4-A: agility is the defender's term).
  const AgentDefinitionId hiderDef = fx.addCharacterDef(
      "Hider",
      CharacterProperties{authoredAttributes(
          {{AttributeKind::kStealth, kHiderStealth},
           {AttributeKind::kAgility, kHiderAgility}})});
  const CharacterId hider = fx.spawnCharacterAt(hiderDef, fx.a,
                                                {4.0f, 5.0f});
  setHidden(world, EntityId(hider), true);

  // The belief: seeded at t0 through the knowledge input seam; the
  // character is concealed, so no perception re-observation refreshes it
  // (the gate — case 1) — the entry ages on its own as the loop runs.
  seedBelief(world, EntityId(seeker), EntityId(hider), fx.a,
             {4.0f, 5.0f});
  fx.settle();

  // The contest chance, computed from the attributes (the executor's
  // arithmetic mirrored): 80/60/70 → 0.488048 — the named seed's first
  // draw wins it (the draw script: the file header).
  const float p =
      searchChanceOf(world, EntityId(seeker), EntityId(hider));
  REQUIRE(p > 0.0f);
  REQUIRE(p < 1.0f);

  // The pipeline composes (D9's promote-after-churn): the loop runs —
  // pursuit churns on the fresh belief first, the search promotes once
  // the churn ends, and the contest resolves.
  REQUIRE(fx.stepUntilSearch(80));

  // The resolution: exactly one SearchResolved — found, the contender.
  const std::vector<SearchResolved> searches =
      fx.recorder().ofType<SearchResolved>();
  REQUIRE(searches.size() == 1u);
  REQUIRE(searches[0].searcher == AgentId(seeker));
  REQUIRE(searches[0].target == AgentId(hider));
  REQUIRE(searches[0].found);
  REQUIRE(searches[0].outcome == SearchOutcomeReason::kFound);

  // Cover blown (D2 path 3).
  REQUIRE_FALSE(fx.hiddenOf(hider));

  // The graded observation — the field's FIRST grader (flat 1.0 since
  // SIM-013): confidence == the computed clamped p, bit-for-bit; the
  // contender's ACTUAL position; reason kSameRoom.
  bool sawGraded = false;
  for (const ObservationMade &made : fx.recorder().ofType<ObservationMade>()) {
    const Observation &obs = made.observation;
    if (obs.observer != EntityId(seeker) || obs.observed != EntityId(hider)) {
      continue;
    }
    REQUIRE(bitsEqual(obs.confidence, p));
    REQUIRE(obs.room == fx.a);
    REQUIRE(obs.position.x == 4.0f);
    REQUIRE(obs.position.y == 5.0f);
    REQUIRE(obs.reason == ObservationKind::kSameRoom);
    sawGraded = true;
  }
  REQUIRE(sawGraded);

  // The belief refreshed through the shipped handler: the entry is
  // fresh at the resolution instant and the graded confidence rides in.
  const KnownEntity *belief =
      findKnownEntity(world, EntityId(seeker), EntityId(hider));
  REQUIRE(belief != nullptr);
  REQUIRE(bitsEqual(belief->confidence, p));
  REQUIRE(belief->lastKnownRoom == fx.a);
  REQUIRE(belief->lastObserved == world.now());
}

// ---------------------------------------------------------------------------
// Case 8 (§5.6, D5 step 6): the search contest MISSES — the contender
// STAYS hidden, no observation publishes, the belief does not refresh,
// and the miss still records (SearchResolved{kMissed} — an outcome, not
// a failure). Handler-level: the lightest honest harness (the
// failure-shape pins' pattern).
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: the search contest misses — the contender stays "
          "hidden, the belief does not refresh, the miss still records",
          "[hiding]") {
  HidingWorld fx(kHidingMissSeed); // The draw script: 0 first — a miss.
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  ThreatShape seekerShape;
  seekerShape.canSearch = true;
  seekerShape.attributes =
      authoredAttributes({{AttributeKind::kAwareness, kSeekerAwareness}});
  const ThreatId seeker = fx.spawnThreatAt(
      fx.addThreatDef("Seeker", seekerShape), fx.a, {2.0f, 5.0f});
  const AgentDefinitionId hiderDef = fx.addCharacterDef(
      "Hider",
      CharacterProperties{authoredAttributes(
          {{AttributeKind::kStealth, kHiderStealth},
           {AttributeKind::kAgility, kHiderAgility}})});
  const CharacterId hider = fx.spawnCharacterAt(hiderDef, fx.a,
                                                {4.0f, 5.0f});
  setHidden(world, EntityId(hider), true);
  fx.settle();

  // The hand-built contest: the search objective commits, the
  // [kSearch] plan engages, the executor runs the beat.
  const ObjectiveId obj = insertSearchObjective(
      world, AgentId(seeker), Vec2{4.0f, 5.0f},
      ObjectivePersistence::kPersistent);
  engageSearchPlan(world, obj, AgentId(seeker));
  execNow(fx.harness);
  REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u);
  execTurn(fx.harness);

  const std::vector<SearchResolved> searches =
      fx.recorder().ofType<SearchResolved>();
  REQUIRE(searches.size() == 1u);
  REQUIRE(searches[0].searcher == AgentId(seeker));
  REQUIRE(searches[0].target == AgentId(hider)); // The contested agent.
  REQUIRE_FALSE(searches[0].found);
  REQUIRE(searches[0].outcome == SearchOutcomeReason::kMissed);

  // The contender STAYS hidden; no observation of it published; the
  // belief does not refresh (none existed — and the miss adds none).
  REQUIRE(fx.hiddenOf(hider));
  for (const ObservationMade &made : fx.recorder().ofType<ObservationMade>()) {
    REQUIRE_FALSE((made.observation.observer == EntityId(seeker) &&
                   made.observation.observed == EntityId(hider)));
  }
  REQUIRE(findKnownEntity(world, EntityId(seeker), EntityId(hider)) ==
          nullptr);

  // The miss is a RESOLUTION, not a failure: the action completed; no
  // ActionFailed rode out (the failure shapes stay the start-time ones).
  REQUIRE(!fx.recorder().ofType<ActionCompleted>().empty());
  REQUIRE(fx.recorder().ofType<ActionFailed>().empty());

  // The exertion: kSearchConditionEffects {kFatigue, 2} — searching is
  // harder work than hiding.
  REQUIRE(fx.fatigueOf(seeker) == 2);
}

// ---------------------------------------------------------------------------
// Case 9 (§5.6, D5 step 7 / §4.4): the EMPTY-ROOM search — no concealed
// contender → SearchResolved{kNoConcealed}, the invalid target marker,
// and NO draw on the search stream (a stream's draws depend on the draw
// count — SIM-006). The no-draw half is a twin-world comparison: under
// kHidingMissSeed the stream's first draw misses and the second
// succeeds (0, 1, ...), so an empty-room search that consumed a draw
// would shift world A's contested search onto the second draw — it
// would FIND, and the pin fails loudly.
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: the empty-room search — kNoConcealed, the invalid "
          "target marker, and no draw on the search stream",
          "[hiding]") {
  // Block (a): the event itself. A VISIBLE character shares the room —
  // not a contender (concealment is the filter, not presence).
  {
    HidingWorld fx(kHidingSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatShape seekerShape;
    seekerShape.canSearch = true;
    const ThreatId seeker = fx.spawnThreatAt(
        fx.addThreatDef("Seeker", seekerShape), fx.a, {2.0f, 5.0f});
    const CharacterId visible = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    fx.settle();
    (void)visible; // Present, NOT concealed: not a contender.

    const ObjectiveId obj = insertSearchObjective(
        world, AgentId(seeker), Vec2{4.0f, 5.0f},
        ObjectivePersistence::kPersistent);
    engageSearchPlan(world, obj, AgentId(seeker));
    execNow(fx.harness);
    execTurn(fx.harness);

    const std::vector<SearchResolved> searches =
        fx.recorder().ofType<SearchResolved>();
    REQUIRE(searches.size() == 1u);
    REQUIRE(searches[0].searcher == AgentId(seeker));
    REQUIRE_FALSE(searches[0].found);
    REQUIRE(searches[0].outcome == SearchOutcomeReason::kNoConcealed);
    REQUIRE(!searches[0].target.valid()); // The invalid AgentId marker.
    REQUIRE(searches[0].target == invalidId<AgentId>());
    // The search completed anyway (the outcome records the resolution).
    REQUIRE(!fx.recorder().ofType<ActionCompleted>().empty());
  }

  // Block (b): the no-draw pin — the twin comparison. World A runs an
  // EMPTY search first, then the contested one; world B skips the empty
  // search. Both must MISS (the seed's first draw) — if the empty-room
  // path consumed a draw, world A's contested search lands on the
  // second draw and FINDS.
  auto runScriptedSearches = [](HidingWorld &fx, bool emptyFirst) {
    WorldState &world = fx.world();
    ThreatShape seekerShape;
    seekerShape.canSearch = true;
    const ThreatId seeker = fx.spawnThreatAt(
        fx.addThreatDef("Seeker", seekerShape), fx.a, {2.0f, 5.0f});
    const CharacterId hider = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    if (!emptyFirst) {
      setHidden(world, EntityId(hider), true);
    }
    fx.settle();

    // Search #1: the empty room (world A) or the contest (world B).
    ObjectiveId obj = insertSearchObjective(
        world, AgentId(seeker), Vec2{4.0f, 5.0f},
        ObjectivePersistence::kPersistent);
    engageSearchPlan(world, obj, AgentId(seeker));
    execNow(fx.harness);
    execTurn(fx.harness);
    if (emptyFirst) {
      // The executor pursues the PRIMARY slot only (resolveCurrentStep,
      // D3) and no decision loop runs here to end the holding — so the
      // completed plan's objective is completed through the manager
      // (erases the holding) before the next search takes the slot.
      REQUIRE(world.objectives().completeObjective(world, obj) ==
              ObjectiveHoldResult::kApplied);
      setHidden(world, EntityId(hider), true); // Now a contender.
      obj = insertSearchObjective(
          world, AgentId(seeker), Vec2{4.0f, 5.0f},
          ObjectivePersistence::kPersistent);
      engageSearchPlan(world, obj, AgentId(seeker));
      execNow(fx.harness);
      execTurn(fx.harness);
    }
    std::vector<SearchOutcomeReason> outcomes;
    const std::vector<SearchResolved> &resolved =
        fx.recorder().ofType<SearchResolved>();
    for (const SearchResolved &hit : resolved) {
      outcomes.push_back(hit.outcome);
    }
    return outcomes;
  };

  HidingWorld worldA(kHidingMissSeed);
  HidingWorld worldB(kHidingMissSeed);
  const std::vector<SearchOutcomeReason> a =
      runScriptedSearches(worldA, true);
  const std::vector<SearchOutcomeReason> b =
      runScriptedSearches(worldB, false);

  // World A: the empty search first (kNoConcealed), then the contest —
  // and the contest must land on the stream's FIRST draw (a miss).
  REQUIRE(a.size() == 2u);
  REQUIRE(a[0] == SearchOutcomeReason::kNoConcealed);
  REQUIRE(a[1] == SearchOutcomeReason::kMissed);
  // World B: the contest on the first draw — the same outcome. Had the
  // empty-room search drawn, world A's contest would have found (the
  // second draw wins) and the two would diverge.
  REQUIRE(b.size() == 1u);
  REQUIRE(b[0] == SearchOutcomeReason::kMissed);
}

// ---------------------------------------------------------------------------
// Case 10 (§5.6/§4.3): twin-world determinism — two identical worlds +
// the same seed → identical SearchResolved and observation streams (the
// house twin-world pin; outcome-only — tokens are never compared across
// worlds). The script: three contested searches under kHidingSeed's
// draw script (1, 1, 0) — found, found, missed — with the contender
// re-hidden between draws (the seam write mints the state directly).
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: twin-world determinism — identical worlds and seed "
          "produce identical SearchResolved and observation streams",
          "[hiding]") {
  // One line per delivered SearchResolved / ObservationMade, roles only
  // (the identity fields are resolved per-world against the spawns —
  // tokens are never compared across worlds).
  auto describeStream = [](const EventRecorder &recorder, EntityId seeker,
                           EntityId contender) {
    std::vector<std::string> lines;
    for (const auto &entry : recorder.entries()) {
      if (const SearchResolved *resolved =
              std::get_if<SearchResolved>(&entry.event)) {
        const char *targetTag =
            resolved->target.valid()
                ? (EntityId(AgentId(resolved->target.raw())) == contender
                       ? "C1"
                       : "?")
                : "-";
        lines.push_back("Search(" +
                        std::to_string(static_cast<int>(resolved->outcome)) +
                        ",found=" +
                        std::to_string(static_cast<int>(resolved->found)) +
                        ",target=" + targetTag + ")");
      } else if (const ObservationMade *made =
                     std::get_if<ObservationMade>(&entry.event)) {
        const Observation &obs = made->observation;
        if (obs.observer != seeker || obs.observed != contender) {
          continue; // Only the contest's own observations ride the pin.
        }
        lines.push_back("Observed(conf=" + std::to_string(obs.confidence) +
                        ",reason=" +
                        std::to_string(static_cast<int>(obs.reason)) + ")");
      }
    }
    return lines;
  };

  auto runScript = [describeStream](std::uint64_t seed) {
    HidingWorld fx(seed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    ThreatShape seekerShape;
    seekerShape.canSearch = true;
    seekerShape.attributes =
        authoredAttributes({{AttributeKind::kAwareness, kSeekerAwareness}});
    const ThreatId seeker = fx.spawnThreatAt(
        fx.addThreatDef("Seeker", seekerShape), fx.a, {2.0f, 5.0f});
    const AgentDefinitionId hiderDef = fx.addCharacterDef(
        "Hider",
        CharacterProperties{authoredAttributes(
            {{AttributeKind::kStealth, kHiderStealth},
             {AttributeKind::kAgility, kHiderAgility}})});
    const CharacterId hider = fx.spawnCharacterAt(hiderDef, fx.a,
                                                  {4.0f, 5.0f});
    setHidden(world, EntityId(hider), true);
    fx.settle();

    // Three hand-driven searches; the contender is re-hidden between
    // draws (the seam write — the setRetreatRecord precedent) so every
    // search contests. Under kHidingSeed's script (1, 1, 0): found,
    // found, missed.
    std::vector<std::string> stream;
    for (int i = 0; i < 3; ++i) {
      const ObjectiveId obj = insertSearchObjective(
          world, AgentId(seeker), Vec2{4.0f, 5.0f},
          ObjectivePersistence::kPersistent);
      engageSearchPlan(world, obj, AgentId(seeker));
      execNow(fx.harness);
      execTurn(fx.harness);
      for (const std::string &line :
           describeStream(fx.recorder(), EntityId(seeker),
                          EntityId(hider))) {
        stream.push_back(line);
      }
      fx.recorder().clear();
      // Complete the holding (the executor pursues the PRIMARY slot
      // only, and no decision loop runs here to end it) — then back in
      // cover for the next draw.
      REQUIRE(world.objectives().completeObjective(world, obj) ==
              ObjectiveHoldResult::kApplied);
      setHidden(world, EntityId(hider), true); // Back in cover.
    }
    return stream;
  };

  const std::vector<std::string> west = runScript(kHidingSeed);
  const std::vector<std::string> east = runScript(kHidingSeed);

  // The twin pin: the streams are identical, line for line.
  REQUIRE(west == east);

  // The script's CONTENT (the documented draw script — the pin fails
  // loudly if the shipped arithmetic or the stream shifts): found,
  // found, missed, with the two graded observations riding. The
  // observation precedes its resolution per search (the stream order
  // case 15 pins: writes → observation → SearchResolved).
  REQUIRE(west.size() == 5u);
  REQUIRE(west[0].rfind("Observed(", 0) == 0);
  REQUIRE(west[1].find("found=1") != std::string::npos);
  REQUIRE(west[2].rfind("Observed(", 0) == 0);
  REQUIRE(west[3].find("found=1") != std::string::npos);
  REQUIRE(west[4].find("found=0") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Case 11 (§5.8, D8): the search rule trigger — fires when the belief's
// age passes kSearchSightGap (STRICTLY past: silent at 1 s and at
// age == gap); silent when the belief is stale; silent when the target
// is believed elsewhere (searchLastKnown's domain — the right rule
// fires instead); silent without canSearch (the premise exclusion).
// Handler-level (the ThreatObjectivesFixture posture — time moves, no
// systems run).
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: the search rule trigger — the unobserved gap gates "
          "it strictly, and the belief's room and freshness decide",
          "[hiding]") {
  // Block (a): the gap gate — silent at 1 s, silent at age == gap
  // (strictly-past), fires past it. One fixture: the pursuit rule
  // commits alongside (the same fresh belief) — the search entry is
  // the pin's subject.
  {
    RuleWorld fx(kHidingSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatShape shape;
    shape.canSearch = true;
    const ThreatId seeker =
        fx.spawnThreatAt(fx.addThreatDef("Seeker", shape), fx.a,
                         {2.0f, 5.0f});
    const CharacterId prey = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    seedBelief(world, EntityId(seeker), EntityId(prey), fx.a,
               {4.0f, 5.0f});
    fx.settle();

    // Age 1 s: the belief is recent — the visible case (pursue/attack
    // own it). SILENT.
    fx.advance(1);
    fx.generate();
    REQUIRE(findHeld(world, seeker, ObjectiveType::kSearchArea) == nullptr);

    // Age == gap (2 s): the comparison is STRICTLY past (the
    // factIsStale posture verbatim). SILENT.
    fx.advance(1);
    fx.generate();
    REQUIRE(findHeld(world, seeker, ObjectiveType::kSearchArea) == nullptr);

    // Age 3 s > gap: the character has gone unseen — the search fires.
    fx.advance(1);
    fx.generate();
    const ObjectiveEntry *search =
        findHeld(world, seeker, ObjectiveType::kSearchArea);
    REQUIRE(search != nullptr);
    REQUIRE(bitsEqual(search->priority, 0.8f)); // The rule row's priority.
    REQUIRE(search->instance.source == ObjectiveSource::kInternal);
    REQUIRE(search->instance.definition.persistence ==
            ObjectivePersistence::kPersistent);
    // The target: the belief's lastKnownPosition (belief-only — the
    // knowledge layer's consumer contract).
    const SearchAreaTarget *target =
        std::get_if<SearchAreaTarget>(&search->instance.target);
    REQUIRE(target != nullptr);
    REQUIRE(target->point.x == 4.0f);
    REQUIRE(target->point.y == 5.0f);
    (void)prey;
  }

  // Block (b): the stale belief — past the kRoom staleness window
  // (30 s), the freshness gate prunes it: SILENT (nothing fires).
  {
    RuleWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    ThreatShape shape;
    shape.canSearch = true;
    const ThreatId seeker =
        fx.spawnThreatAt(fx.addThreatDef("Seeker", shape), fx.a,
                         {2.0f, 5.0f});
    const CharacterId prey = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    seedBelief(world, EntityId(seeker), EntityId(prey), fx.a,
               {4.0f, 5.0f});
    fx.settle();
    fx.advance(31); // Past the 30 s window: the belief is stale.
    fx.generate();
    REQUIRE(findHeld(world, seeker, ObjectiveType::kSearchArea) == nullptr);
    REQUIRE(heldCount(world, seeker) == 0); // Stale territory: nothing.
    (void)prey;
  }

  // Block (c): believed ELSEWHERE — searchHidden's room check
  // inverts: searchLastKnown's domain. The right rule fires instead
  // (kInvestigate at the belief's position, priority 0.5).
  {
    RuleWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    ThreatShape shape;
    shape.canSearch = true;
    const ThreatId seeker =
        fx.spawnThreatAt(fx.addThreatDef("Seeker", shape), fx.a,
                         {2.0f, 5.0f});
    const CharacterId prey = fx.spawnCharacterAt(fx.b, {14.0f, 5.0f});
    seedBelief(world, EntityId(seeker), EntityId(prey), fx.b,
               {14.0f, 5.0f}); // Believed in B; the seeker is in A.
    fx.settle();
    fx.advance(3); // Past the gap — but the room check decides.
    fx.generate();
    REQUIRE(findHeld(world, seeker, ObjectiveType::kSearchArea) == nullptr);
    const ObjectiveEntry *investigate =
        findHeld(world, seeker, ObjectiveType::kInvestigate);
    REQUIRE(investigate != nullptr); // searchLastKnown fired.
    REQUIRE(bitsEqual(investigate->priority, 0.5f));
    const PointTarget *point =
        std::get_if<PointTarget>(&investigate->instance.target);
    REQUIRE(point != nullptr);
    REQUIRE(point->point.x == 14.0f);
    REQUIRE(point->point.y == 5.0f);
  }

  // Block (d): without canSearch — the capability gate degrades
  // silently (the SIM-042 m1 pattern): both search rules produce
  // nothing, no churn, no warning.
  {
    RuleWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    ThreatShape shape; // canSearch stays false.
    const ThreatId seeker =
        fx.spawnThreatAt(fx.addThreatDef("Blind", shape), fx.a,
                         {2.0f, 5.0f});
    const CharacterId prey = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    seedBelief(world, EntityId(seeker), EntityId(prey), fx.a,
               {4.0f, 5.0f});
    fx.settle();
    fx.advance(3); // Aged, same-room — but the capability is unset.
    fx.generate();
    REQUIRE(findHeld(world, seeker, ObjectiveType::kSearchArea) == nullptr);
    REQUIRE(findHeld(world, seeker, ObjectiveType::kInvestigate) == nullptr);
    (void)prey;
  }
}

// ---------------------------------------------------------------------------
// Case 12 (§5.9, D8): the threat lurk rule — an idle canHide threat
// hides (kHideSelf → the kHide objective, primary); the canGuard-only
// threat stands guard unchanged (the matrix pin); a fresh character
// belief suppresses the lurk (pursuit owns it); already-hidden → no
// candidate (the own-concealment gate).
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: the threat lurk rule — canHide idles hide; the "
          "capability gates and the own-concealment gate hold",
          "[hiding]") {
  // Block (a): the idle canHide threat — the lurk fires, kHide is the
  // primary (the rule row's priority, kTransient persistence — the
  // self-generated beat's policy).
  {
    RuleWorld fx(kHidingSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatShape shape;
    shape.canHide = true;
    const ThreatId lurker =
        fx.spawnThreatAt(fx.addThreatDef("Lurker", shape), fx.a,
                         {2.0f, 5.0f});
    fx.generate();
    const ObjectiveEntry *hide =
        findHeld(world, lurker, ObjectiveType::kHide);
    REQUIRE(hide != nullptr);
    REQUIRE(hide->slot == ObjectiveSlot::kPrimary);
    REQUIRE(bitsEqual(hide->priority, 0.35f)); // Above guard's 0.3.
    REQUIRE(hide->instance.source == ObjectiveSource::kInternal);
    REQUIRE(hide->instance.definition.persistence ==
            ObjectivePersistence::kTransient);
    REQUIRE(std::holds_alternative<HideTarget>(hide->instance.target));
  }

  // Block (b): the canGuard-only threat — the guard rule's behaviour is
  // bit-identical (kStay); the lurk rule is gated off (no churn).
  {
    RuleWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    ThreatShape shape;
    shape.canGuard = true;
    const ThreatId guard =
        fx.spawnThreatAt(fx.addThreatDef("Guardian", shape), fx.a,
                         {2.0f, 5.0f});
    fx.generate();
    REQUIRE(findHeld(world, guard, ObjectiveType::kStay) != nullptr);
    REQUIRE(findHeld(world, guard, ObjectiveType::kHide) == nullptr);
  }

  // Block (c): a fresh character belief — the lurk's negative trigger
  // fails (something fresher wants the threat: pursuit owns the case);
  // the lurk stands down.
  {
    RuleWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    ThreatShape shape;
    shape.canHide = true;
    const ThreatId lurker =
        fx.spawnThreatAt(fx.addThreatDef("Lurker", shape), fx.a,
                         {2.0f, 5.0f});
    const CharacterId prey = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    seedBelief(world, EntityId(lurker), EntityId(prey), fx.a,
               {4.0f, 5.0f});
    fx.settle();
    fx.generate();
    REQUIRE(findHeld(world, lurker, ObjectiveType::kHide) == nullptr);
    // Pursuit (the universal rule — no capability gate) holds the
    // fresh-belief case instead.
    REQUIRE(findHeld(world, lurker, ObjectiveType::kFollow) != nullptr);
    (void)prey;
  }

  // Block (d): already concealed — the own-concealment gate: no
  // candidate, no churn (a hidden threat has nothing to want).
  {
    RuleWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    ThreatShape shape;
    shape.canHide = true;
    const ThreatId lurker =
        fx.spawnThreatAt(fx.addThreatDef("Lurker", shape), fx.a,
                         {2.0f, 5.0f});
    setHidden(world, EntityId(lurker), true);
    fx.settle();
    fx.generate();
    REQUIRE(findHeld(world, lurker, ObjectiveType::kHide) == nullptr);
    REQUIRE(heldCount(world, lurker) == 0);
  }
}

// ---------------------------------------------------------------------------
// Case 13 (§5.10, D9): the composition — search beats pursue. The
// uncommitted-frame arithmetic (the six-factor totals: 0.455 vs 0.450 —
// every factor contributes positively, so pursuit's higher risk/effort
// row does NOT save it; the 0.8-over-0.7 priority gap carries the
// ordering); the committed frame (the search starts SECONDARY behind a
// held pursuit primary and cannot switch — the shipped margin is
// dynamic); and the promote-after-churn pipeline end to end (pursuit
// churns → the search promotes → kSearch runs → the contest resolves).
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: composition — search beats pursue at the "
          "uncommitted frame; the committed frame retains; the churn "
          "promotes the search end to end",
          "[hiding]") {
  // Block (a): the uncommitted-frame arithmetic — both candidates
  // scored as generated (unheld commitment): search 0.455 vs pursue
  // 0.450. The totals mirror the scorer's six factors:
  // search = 0.8×0.30 + 0.7×0.20 + 0.3×0.15 + 0.3×0.10;
  // pursue = 0.7×0.30 + 0.7×0.20 + 0.4×0.15 + 0.4×0.10
  // (urgency and commitment contribute zero at this frame).
  {
    const GenerationRule searchRule =
        generationRuleFor(GenerationRuleId::kSearchHidden);
    const GenerationRule pursueRule =
        generationRuleFor(GenerationRuleId::kPursueTarget);
    REQUIRE(bitsEqual(searchRule.priority, 0.8f));
    REQUIRE(bitsEqual(pursueRule.priority, 0.7f));
    REQUIRE(searchRule.definition.type == ObjectiveType::kSearchArea);
    REQUIRE(pursueRule.definition.type == ObjectiveType::kFollow);

    const ObjectiveCandidate searchCandidate{
        searchRule.definition, SearchAreaTarget{Vec2{4.0f, 5.0f}},
        searchRule.priority, GenerationRuleId::kSearchHidden};
    const ObjectiveCandidate pursueCandidate{
        pursueRule.definition, EntityTarget{EntityId{}}, pursueRule.priority,
        GenerationRuleId::kPursueTarget};
    const UtilityScore searchScore = scoreObjective(
        searchCandidate, kDefaultEvaluationTerms, EvaluationContext{});
    const UtilityScore pursueScore = scoreObjective(
        pursueCandidate, kDefaultEvaluationTerms, EvaluationContext{});
    REQUIRE(std::fabs(searchScore.total - 0.455f) < 1e-6f);
    REQUIRE(std::fabs(pursueScore.total - 0.450f) < 1e-6f);
    REQUIRE(searchScore.total > pursueScore.total);
  }

  // Block (b): the committed frame — the hidden scenario's generation
  // holds BOTH (pursuit primary by dispatch order, search secondary);
  // selection RETAINS the pursuit primary: the search's secondary
  // standing (commitment 0.5 → 0.505 total) cannot clear the 0.05
  // switch margin over the incumbent's 0.55. The margin is dynamic —
  // recorded honestly here (the SIM-044 §8.3 Finding 3's family).
  {
    HidingWorld fx(kHidingSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatShape seekerShape;
    seekerShape.canSearch = true;
    const ThreatId seeker = fx.spawnThreatAt(
        fx.addThreatDef("Seeker", seekerShape), fx.a, {2.0f, 5.0f});
    const CharacterId hider = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    setHidden(world, EntityId(hider), true);
    seedBelief(world, EntityId(seeker), EntityId(hider), fx.a,
               {4.0f, 5.0f});
    fx.harness.advanceBy(SimDuration{3}); // Past the sight gap.
    generateThreatObjectives(world);
    world.events().resolve(world);
    REQUIRE(findHeld(world, seeker, ObjectiveType::kFollow) != nullptr);
    REQUIRE(findHeld(world, seeker, ObjectiveType::kSearchArea) != nullptr);

    const SelectionDiagnostics traced =
        runDecisionSelectionTraced(world, AgentId(seeker));
    world.events().resolve(world);
    REQUIRE(traced.decision.reason == SelectionReason::kRetainPrimary);
    REQUIRE(std::fabs(traced.decision.incumbentTotal - 0.55f) < 1e-6f);
    REQUIRE(std::fabs(traced.decision.challengerTotal - 0.505f) < 1e-6f);
    REQUIRE(traced.decision.challengerTotal <
            traced.decision.incumbentTotal + traced.decision.margin);
  }

  // Block (c): the promote-after-churn pipeline, end to end — the full
  // loop composes it: pursuit churns on the fresh belief (its kFollow
  // is already satisfied in-room — the churn ends fast), the search
  // promotes once the incumbent's holding ends, kSearch executes, and
  // the contest resolves (the found outcome under the named seed).
  {
    HidingWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    ThreatShape seekerShape;
    seekerShape.canSearch = true;
    const ThreatId seeker = fx.spawnThreatAt(
        fx.addThreatDef("Seeker", seekerShape), fx.a, {2.0f, 5.0f});
    const CharacterId hider = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    setHidden(world, EntityId(hider), true);
    seedBelief(world, EntityId(seeker), EntityId(hider), fx.a,
               {4.0f, 5.0f});
    fx.settle();

    REQUIRE(fx.stepUntilSearch(80));
    const std::vector<SearchResolved> searches =
        fx.recorder().ofType<SearchResolved>();
    REQUIRE(!searches.empty());
    REQUIRE(searches[0].outcome == SearchOutcomeReason::kFound);
    REQUIRE_FALSE(fx.hiddenOf(hider)); // The contest resolved: found.
  }
}

// ---------------------------------------------------------------------------
// Case 14 (§5.10, D9): attack still beats search — a canAttack +
// canSearch threat with a hidden, aged-belief target selects the
// ATTACK candidate (the blind swing at the believed position — D9's
// documented composition; the landed hit reveals the victim, case 6).
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: composition — the attack candidate still wins "
          "selection over the search (the blind swing ships)",
          "[hiding]") {
  HidingWorld fx(kHidingSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  ThreatShape bruteShape;
  bruteShape.canAttack = true;
  bruteShape.canSearch = true;
  bruteShape.damage = 15;
  bruteShape.accuracy = 1.0f;
  const ThreatId brute = fx.spawnThreatAt(
      fx.addThreatDef("Brute", bruteShape), fx.a, {2.0f, 5.0f});
  const CharacterId prey = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
  setHidden(world, EntityId(prey), true);
  seedBelief(world, EntityId(brute), EntityId(prey), fx.a,
             {4.0f, 5.0f});
  fx.harness.advanceBy(SimDuration{3}); // The belief ages past the gap.
  generateThreatObjectives(world);
  world.events().resolve(world);

  // All three fire: pursue (0.7 — primary by dispatch order), attack
  // (0.9) and search (0.8) — the set holds all three (the hard
  // capacity: one primary + two secondaries).
  REQUIRE(findHeld(world, brute, ObjectiveType::kFollow) != nullptr);
  REQUIRE(findHeld(world, brute, ObjectiveType::kAttack) != nullptr);
  REQUIRE(findHeld(world, brute, ObjectiveType::kSearchArea) != nullptr);

  // The selection: the attack (held-secondary, commitment 0.5 → 0.62
  // total) beats the pursuit primary's 0.55 by MORE than the 0.05
  // margin → kPromoteHeld — the blind swing wins, the search waits
  // (D9's ordering: attack 0.9 > search 0.8).
  const SelectionDiagnostics traced =
      runDecisionSelectionTraced(world, AgentId(brute));
  world.events().resolve(world);
  const ObjectiveEntry *attack =
      findHeld(world, brute, ObjectiveType::kAttack);
  REQUIRE(attack != nullptr);
  REQUIRE(traced.decision.reason == SelectionReason::kPromoteHeld);
  REQUIRE(traced.decision.winner == attack->instance.id);
  REQUIRE(std::fabs(traced.decision.incumbentTotal - 0.55f) < 1e-6f);
  REQUIRE(std::fabs(traced.decision.challengerTotal - 0.62f) < 1e-6f);
  REQUIRE(traced.decision.challengerTotal >
          traced.decision.incumbentTotal + traced.decision.margin);

  // The swing ships: the attack resolves first; the search has not run
  // (the search candidate waits its turn — the composition's ordering,
  // not a refusal).
  REQUIRE(fx.stepUntilAttack(40));
  REQUIRE(fx.recorder().ofType<SearchResolved>().empty());
}

// ---------------------------------------------------------------------------
// Case 15 (§5.11, AC5/D6): explainability — every search outcome
// publishes exactly one SearchResolved with its closed reason key (the
// three-way matrix); the event rides AnyEvent (the catalog's three
// places — the trait + the variant; the recorder's AnyEvent channel
// delivers and filters it); and the stream order: the resolution's
// publication rides between the writes and ActionCompleted.
// ---------------------------------------------------------------------------

/// The variant index of \c T within AnyEvent (kVariantSize when absent —
/// the compile pin's fail-closed sentinel; the test_threat_attacks.cpp
/// helper).
template <typename T, std::size_t... I>
constexpr std::size_t hidingVariantIndexOf(std::index_sequence<I...>) {
  constexpr bool matches[] = {
      std::is_same_v<std::variant_alternative_t<I, AnyEvent>, T>...};
  std::size_t found = std::variant_size_v<AnyEvent>;
  for (std::size_t i = 0; i < sizeof...(I); ++i) {
    if (matches[i]) {
      found = i;
      break;
    }
  }
  return found;
}

template <typename T>
constexpr std::size_t kHidingVariantIndex = hidingVariantIndexOf<T>(
    std::make_index_sequence<std::variant_size_v<AnyEvent>>{});

TEST_CASE("Hiding: explainability — every outcome publishes exactly one "
          "SearchResolved with its closed key, riding AnyEvent, between "
          "the writes and ActionCompleted",
          "[hiding]") {
  // The catalog's three places (the compile pins): the payload struct
  // (named above), the AnyEvent variant, the trait specialisation.
  static_assert(kIsAnyEventAlternative<SearchResolved>,
                "SearchResolved must carry the trait specialisation (the "
                "fail-closed catalog fold)");
  static_assert(kHidingVariantIndex<SearchResolved> <
                    std::variant_size_v<AnyEvent>,
                "SearchResolved must be an AnyEvent alternative");

  // The three-way matrix, handler-level (the contest pins' harness).
  // (a) FOUND — the graded observation rides beside it.
  {
    HidingWorld fx(kHidingSeed); // The draw script: 1 first — a find.
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatShape seekerShape;
    seekerShape.canSearch = true;
    const ThreatId seeker = fx.spawnThreatAt(
        fx.addThreatDef("Seeker", seekerShape), fx.a, {2.0f, 5.0f});
    const CharacterId hider = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    setHidden(world, EntityId(hider), true);
    fx.settle();

    const ObjectiveId obj = insertSearchObjective(
        world, AgentId(seeker), Vec2{4.0f, 5.0f},
        ObjectivePersistence::kPersistent);
    engageSearchPlan(world, obj, AgentId(seeker));
    execNow(fx.harness);
    execTurn(fx.harness);

    const std::vector<SearchResolved> searches =
        fx.recorder().ofType<SearchResolved>();
    REQUIRE(searches.size() == 1u); // Exactly one — the closed record.
    REQUIRE(searches[0].outcome == SearchOutcomeReason::kFound);
    REQUIRE(searches[0].found);
    REQUIRE(searches[0].target.valid());
    REQUIRE(searches[0].target == AgentId(hider));
    REQUIRE(!fx.recorder().ofType<ObservationMade>().empty());

    // The stream order (D6): the observation, then SearchResolved,
    // then ActionCompleted — the resolution's publication rides between
    // the writes and the completion (the door/attack precedent).
    const auto &entries = fx.recorder().entries();
    std::size_t obsAt = std::string::npos;
    std::size_t resolvedAt = std::string::npos;
    std::size_t completedAt = std::string::npos;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      const AnyEvent &event = entries.at(i).event;
      if (std::get_if<ObservationMade>(&event) != nullptr) {
        obsAt = i;
      } else if (std::get_if<SearchResolved>(&event) != nullptr) {
        resolvedAt = i;
      } else if (std::get_if<ActionCompleted>(&event) != nullptr) {
        completedAt = i;
      }
    }
    REQUIRE(obsAt != std::string::npos);
    REQUIRE(resolvedAt != std::string::npos);
    REQUIRE(completedAt != std::string::npos);
    REQUIRE(obsAt < resolvedAt);
    REQUIRE(resolvedAt < completedAt);
  }

  // (b) MISSED — the contested agent on the payload, no observation.
  {
    HidingWorld fx(kHidingMissSeed); // The draw script: 0 first.
    WorldState &world = fx.world();
    ThreatShape seekerShape;
    seekerShape.canSearch = true;
    const ThreatId seeker = fx.spawnThreatAt(
        fx.addThreatDef("Seeker", seekerShape), fx.a, {2.0f, 5.0f});
    const CharacterId hider = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
    setHidden(world, EntityId(hider), true);
    fx.settle();

    const ObjectiveId obj = insertSearchObjective(
        world, AgentId(seeker), Vec2{4.0f, 5.0f},
        ObjectivePersistence::kPersistent);
    engageSearchPlan(world, obj, AgentId(seeker));
    execNow(fx.harness);
    execTurn(fx.harness);

    const std::vector<SearchResolved> searches =
        fx.recorder().ofType<SearchResolved>();
    REQUIRE(searches.size() == 1u);
    REQUIRE(searches[0].outcome == SearchOutcomeReason::kMissed);
    REQUIRE_FALSE(searches[0].found);
    REQUIRE(searches[0].target == AgentId(hider));
    // The miss records too: the completion follows the resolution.
    REQUIRE(!fx.recorder().ofType<ActionCompleted>().empty());
  }

  // (c) NO CONCEALED — the invalid target marker, no draw.
  {
    HidingWorld fx(kHidingSeed);
    WorldState &world = fx.world();
    ThreatShape seekerShape;
    seekerShape.canSearch = true;
    const ThreatId seeker = fx.spawnThreatAt(
        fx.addThreatDef("Seeker", seekerShape), fx.a, {2.0f, 5.0f});
    fx.spawnCharacterAt(fx.a, {4.0f, 5.0f}); // Visible: not a contender.
    fx.settle();

    const ObjectiveId obj = insertSearchObjective(
        world, AgentId(seeker), Vec2{4.0f, 5.0f},
        ObjectivePersistence::kPersistent);
    engageSearchPlan(world, obj, AgentId(seeker));
    execNow(fx.harness);
    execTurn(fx.harness);

    const std::vector<SearchResolved> searches =
        fx.recorder().ofType<SearchResolved>();
    REQUIRE(searches.size() == 1u);
    REQUIRE(searches[0].outcome == SearchOutcomeReason::kNoConcealed);
    REQUIRE_FALSE(searches[0].found);
    REQUIRE(!searches[0].target.valid());
    REQUIRE(searches[0].target == invalidId<AgentId>());
  }
}

// ---------------------------------------------------------------------------
// Case 16 (§5.15): the character-chain regression pin — the new rules
// are threat-side; a character with no Hide order generates nothing new
// (the full suite's green is the global form; this is the cheap local
// pin: the character walk's holdings stay exactly as shipped).
// ---------------------------------------------------------------------------

TEST_CASE("Hiding: the character chain is untouched — no Hide order, no "
          "new objectives",
          "[hiding]") {
  RuleWorld fx(kHidingSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  const CharacterId loner = fx.spawnCharacterAt(fx.a, {4.0f, 5.0f});
  fx.settle();

  // The character-side generation walk (the remainWithGroup rule set):
  // a lone character, no group — nothing fires; and nothing NEW leaks
  // in (the kHide/kSearchArea rules are threat-only by dispatch).
  generatePersonalObjectives(world);
  world.events().resolve(world);
  REQUIRE(findHeld(world, loner, ObjectiveType::kHide) == nullptr);
  REQUIRE(findHeld(world, loner, ObjectiveType::kSearchArea) == nullptr);
  REQUIRE(heldCount(world, loner) == 0);

  // The Hide order remains the character's concealment channel — and
  // only that (case 3 drives it end to end; Q5-A's ruling).
}