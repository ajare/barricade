// ---------------------------------------------------------------------------
// SIM-044: the [threat-attacks] suite — the full §5 verification battery.
//
// The proposal's §5 test plan, case by case: the end-to-end attack (the
// selection pin, the plan, the resolution chain), the range/state failure
// shapes, the damage's condition effects, determinism (twin worlds, the
// golden draw, the merged walk's token order), the explainable-failure
// surface, the capability gates, the producers (Q2-A — SIM-103 resolved
// the SIM-039 finding below; the hostility/trust producers now fire),
// retreat (Q1-A — the mechanism pins, and SIM-104's hit-and-run
// composition), the scoring-table rows, the event catalog, the
// character-chain regression and the destroy integrity.
//
// Driving posture (the test_threat_planning.cpp precedent): the composed
// behaviours run the FULL canonical installation (installKnowledge +
// installActionExecutor + installDecisionLoop + installSimulationSystems)
// and drive harness.runSteps; the pins (the failure shapes, the producers,
// the retreat mechanism) call the systems and handlers directly — the
// SIM-042 handler-level pattern — because that is the lightest harness
// that honestly exercises each claim.
//
// TWO RECORDED DEVIATIONS from §5's literal text — BOTH RESOLVED: the
// first by SIM-103 (the producer write path), the second by SIM-104's
// scoring retune (the hit-and-run now composes; the resolution rides
// each bullet):
//
// 1. The producers (case 7): §5.7's literal text says hostility up + trust
//    down ride RelationshipChanged. SIM-039 originally recorded a
//    deviation here: the shipped write path (applyRelationshipDelta)
//    carried a character-only kind guard, so a threat attacker's deltas
//    failed closed. SIM-103 RESOLVED that deviation — the target guard
//    widened from characters to any live agent (findAgent, SIM-039's
//    recorded extension point) — so the hostility/trust producers now
//    FIRE on a threat attack: hostility +5 then trust −5 (fixed
//    placeholders, hit or miss — not damage-scaled). On a neutral victim
//    the hostility write creates the entry and publishes one
//    RelationshipChanged; the trust write clamps at the 0 floor (a
//    silent no-op — trust's decrease is demonstrated on a pre-seeded
//    victim in the SIM-103 producer-write case below). The suite pins
//    all three producers firing (fear: the damage-derived signal + the
//    bravery modulation; hostility/trust: the write path, the events and
//    the read-back).
//
// 2. Retreat (case 8): §5's "0.9 beats attack's 0.8 — hit-and-run" was
//    empirically false under SIM-044's shipped scoring (a fresh kAttack
//    candidate out-totaled the kRetreat priority, so under sustained
//    attack the attack candidate displaced the retreat every cycle and
//    the kTransient retreat never got a plan — the oscillation SIM-044
//    recorded). SIM-104 RESOLVED it with the scoring retune (kAttackTarget
//    priority 0.9, kRetreatTarget priority 1.0, the kRetreat row
//    {1.0, 0.9, 0.7}): the hit-and-run composes — after an attack
//    resolves and sets the retreatFrom record, the post-swing selection
//    (retreat-held-SECONDARY 0.755 vs attack-held-PRIMARY 0.668875 —
//    the attacker's fatigue-3 strain damps the exerting row, see the
//    case below — margin 0.05) commits the retreat and the threat
//    WITHDRAWS (the hit-and-run case pins that composition). The
//    mechanism pins stay at the unit/handler level: the resolution sets
//    the record, the rule produces the candidate, the planner's
//    destination policy is deterministic, the consumption hook clears
//    the record at commit, and the leaf-room edge fails closed. A
//    feasible end-to-end retreat (the belief moves away, so attack
//    candidates stop) is pinned as the bonus.
// ---------------------------------------------------------------------------

#include "barricade/world/threat_objectives.hpp"

#include <catch.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/action.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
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
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"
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

/// Named seed for the attack suite (the explicit named-seed convention;
/// distinct from every other suite's seed).
constexpr std::uint64_t kAttackSeed = 0x044E4ADEDULL;

/// The authored damage: one hit takes the character from 100 to 85.
constexpr ConditionValue kDamage = 15;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_threat_planning.cpp shapes, programmatic)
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
// Shared helpers (the test_threat_planning.cpp / test_objective_scoring.cpp
// patterns)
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

/// The kind of an action id (the registry read).
ActionKind kindOfAction(const WorldState &world, ActionId id) {
  const auto &definitions = world.actions().definitions();
  const auto it = definitions.find(id);
  REQUIRE(it != definitions.end());
  return it->second.kind;
}

/// Insert a kAttack objective through the real manager; REQUIREs
/// kInserted. The hand-built shape the failure-shape pins drive (the
/// generation-level pins live in their own cases).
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
  plan.totalCost = 1.0f; // The steps' costs summed (one step at 1.0f).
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
/// timed kinds' completion point — the attack's resolution).
void execTurn(SimHarness &harness) {
  WorldState &world = harness.world();
  REQUIRE(harness.advanceBy(SimDuration{1}) == Status::kOk);
  updateActions(world);
  world.events().resolve(world);
}

/// The pending-withdrawal record's seam write (the handler-level pins'
/// input — the resolution sets it in production; the test mints the same
/// state directly so the rule/planner/consumption pins stay unit-level).
void setRetreatRecord(WorldState &world, ThreatId threat, EntityId target) {
  entt::entity entity{};
  REQUIRE(EntityRegistry::tokenToEntt(EntityId(threat), entity));
  ThreatState *state =
      world.entities().enttRegistry().try_get<ThreatState>(entity);
  REQUIRE(state != nullptr);
  state->retreatFrom = target;
}

// ---------------------------------------------------------------------------
// The attack fixture: one attacker-capable threat, one character, two
// door-connected rooms (the test_threat_planning.cpp recipe)
// ---------------------------------------------------------------------------

struct AttackWorld {
  SimHarness harness;
  RoomId west;
  RoomId east;
  AgentDefinitionId characterDef;

  /// The determinism digest: the outcome values only (the event's
  /// identity fields are resolved per-world against the spawns — tokens
  /// are never compared across worlds).
  struct Digest {
    bool hit;
    ConditionValue damage;
    ConditionValue health;
  };

  explicit AttackWorld(std::uint64_t seed) : harness(seed) {
    WorldState &world = harness.world();
    west = addRoom(world, roomSquare(0.0f, 0.0f), "West");
    east = addRoom(world, roomSquare(10.0f, 0.0f), "East");
    REQUIRE(world.blueprint().addDoor(west, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // The canonical installation (the test_threat_planning.cpp recipe):
    // the world-level bus subscriptions before the first resolve, then
    // the ten systems, the decision loop among them.
    installKnowledge(world);
    installActionExecutor(world);
    installDecisionLoop(world);
    installSimulationSystems(harness.scheduler());
    // A plain character (neutral properties — the attack's target needs
    // nothing of its own).
    REQUIRE(world.catalog().add(CharacterDefinition{"Victim", {}},
                                characterDef) == Status::kOk);
    // Flush the installs' events: a clean baseline.
    world.events().resolve(world);
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }
  EventRecorder &recorder() noexcept { return harness.recorder(); }
  const EventRecorder &recorder() const noexcept { return harness.recorder(); }

  /// An attacker-capable threat definition: vision (the belief the attack
  /// rule reads), canAttack, and the authored attack configuration.
  AgentDefinitionId addAttackerDef(ConditionValue damage, float accuracy,
                                   bool canRetreat = false) {
    ThreatProperties props;
    props.senses.vision = true;
    props.senses.visionRange = 10.0f;
    props.capabilities.canAttack = true;
    props.capabilities.canRetreat = canRetreat;
    props.attack.damage = damage;
    props.attack.accuracy = accuracy;
    AgentDefinitionId id;
    REQUIRE(world().catalog().add(ThreatDefinition{"Attacker", props}, id) ==
            Status::kOk);
    return id;
  }

  /// An authored character definition (the producer pins' bravery
  /// modulation needs authored attributes).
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

  /// The agent's health (findPhysicalCondition — the SIM-043 Q1-A spawn
  /// attaches a healthy condition to every kind).
  ConditionValue healthOf(AgentId agent) const {
    const PhysicalCondition *condition = findPhysicalCondition(world(), agent);
    REQUIRE(condition != nullptr);
    return condition->get(PhysicalDimension::kHealth);
  }

  /// The agent's live room (findAgent — kind-agnostic, both kinds).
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

  /// The character's fear value (the producer's output channel).
  PsychologyValue fearOf(CharacterId character) const {
    const PsychologyState *psych =
        findPsychologyState(world(), EntityId(character));
    REQUIRE(psych != nullptr);
    return psych->get(PsychologyDimension::kFear);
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
// The retreat fixture: the chain A—(door)—B—(door)—C (the destination
// policy needs an agent with TWO adjacent rooms; the leaf-room edge needs
// a room with ONE).
// ---------------------------------------------------------------------------

struct RetreatWorld {
  SimHarness harness;
  RoomId a; // [0,10]×[0,10]
  RoomId b; // [10,20]×[0,10] — door AB at (10, 5)
  RoomId c; // [20,30]×[0,10] — door BC at (20, 5)
  AgentDefinitionId characterDef;

  explicit RetreatWorld(std::uint64_t seed) : harness(seed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    c = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(b, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    installKnowledge(world);
    installActionExecutor(world);
    installDecisionLoop(world);
    installSimulationSystems(harness.scheduler());
    REQUIRE(world.catalog().add(CharacterDefinition{"Victim", {}},
                                characterDef) == Status::kOk);
    world.events().resolve(world);
    harness.recorder().clear();
    // The policy pins lean on the token order being the spawn order.
    REQUIRE(a.raw() < b.raw());
    REQUIRE(b.raw() < c.raw());
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }
  EventRecorder &recorder() noexcept { return harness.recorder(); }
  const EventRecorder &recorder() const noexcept { return harness.recorder(); }

  /// The full threat: vision (the belief), canAttack + canRetreat (the
  /// two Q1-A gates), the authored attack configuration.
  AgentDefinitionId addAttackerDef(ConditionValue damage, float accuracy) {
    ThreatProperties props;
    props.senses.vision = true;
    props.senses.visionRange = 10.0f;
    props.capabilities.canAttack = true;
    props.capabilities.canRetreat = true;
    props.attack.damage = damage;
    props.attack.accuracy = accuracy;
    AgentDefinitionId id;
    REQUIRE(world().catalog().add(ThreatDefinition{"Attacker", props}, id) ==
            Status::kOk);
    return id;
  }

  /// The canRetreat-off variant (the capability matrix's off half).
  AgentDefinitionId addNoRetreatDef() {
    ThreatProperties props;
    props.senses.vision = true;
    props.senses.visionRange = 10.0f;
    props.capabilities.canAttack = true;
    props.capabilities.canRetreat = false;
    props.attack.damage = kDamage;
    props.attack.accuracy = 1.0f;
    AgentDefinitionId id;
    REQUIRE(world().catalog().add(ThreatDefinition{"NoRetreat", props},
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
    REQUIRE(spawnCharacter(world(), characterDef, room, pos, id) ==
            Status::kOk);
    return id;
  }

  ConditionValue healthOf(AgentId agent) const {
    const PhysicalCondition *condition = findPhysicalCondition(world(), agent);
    REQUIRE(condition != nullptr);
    return condition->get(PhysicalDimension::kHealth);
  }

  /// The agent's live room (findAgent — kind-agnostic, both kinds).
  RoomId roomOf(AgentId agent) const {
    const AgentState *state = findAgent(world(), agent);
    REQUIRE(state != nullptr);
    return state->room;
  }
};

} // namespace

// ---------------------------------------------------------------------------
// Case 1 (§5.1): the end-to-end attack — the generation pin (pursuit AND
// attack both commit: 0.7 / 0.9), the selection pin (SIM-104's retune:
// attack-held-SECONDARY 0.62 beats pursuit-held-PRIMARY 0.55 by MORE
// than the switch margin — the FIRST pass PROMOTES the attack
// (kPromoteHeld); pre-retune the 0.59 total sat within the 0.05 margin
// and the pass silently retained — the bug SIM-104 fixes), the execution
// (ActionStarted of kind kAttack → duration → resolution: health drops
// via PhysicalConditionChanged, AttackResolved hit=true, ActionCompleted)
// → the objective completes (the plan bridge). The attacker tires (+3).
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: a committed attack resolves — damage lands, "
          "AttackResolved publishes, the attacker tires",
          "[threat-attacks]") {
  AttackWorld fx(kAttackSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The attacker and the victim in the SAME room (the attack's range).
  const AgentDefinitionId attackerDef = fx.addAttackerDef(kDamage, 1.0f);
  const ThreatId threat = fx.spawnThreatAt(attackerDef, fx.west, {2.0f, 2.0f});
  const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});

  // The baseline: a healthy victim, no events of interest yet.
  REQUIRE(fx.healthOf(victim) == 100);
  REQUIRE(fx.recorder().ofType<AttackResolved>().empty());

  // --- The generation pin (handler-level): the belief installs, the
  // rules propose BOTH pursuit (0.7) and attack (0.9), and BOTH commit
  // (the set holds primary + secondaries; dispatch order + primary-first
  // fill put pursuit in the primary slot, attack in the secondary).
  seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
             {4.0f, 5.0f});
  generateThreatObjectives(world);
  world.events().resolve(world);
  const ObjectiveEntry *attack =
      findHeld(world, threat, ObjectiveType::kAttack);
  const ObjectiveEntry *pursuit =
      findHeld(world, threat, ObjectiveType::kFollow);
  REQUIRE(attack != nullptr);
  REQUIRE(pursuit != nullptr); // Both commit — the runner-up holds a slot.
  REQUIRE(bitsEqual(attack->priority, 0.9f));
  REQUIRE(bitsEqual(pursuit->priority, 0.7f));
  const ObjectiveId attackId = attack->instance.id;

  // --- The selection pin (SIM-104's retune — the traced decision):
  // attack-held-SECONDARY (priority 0.9, row {0.8, 0.6, 0.5}, commitment
  // 0.5 → 0.62) vs pursuit-held-PRIMARY (priority 0.7, row {0.7, 0.4,
  // 0.4}, commitment 1.0 → 0.55). 0.62 > 0.55 + 0.05 — the attack
  // PROMOTES (kPromoteHeld): the first pass commits the attack, which is
  // what §5.1's "0.8 beats 0.7" narrative always meant. Pre-retune the
  // attack totalled 0.59 — the 0.04 edge fell WITHIN the 0.05 margin and
  // the pass silently retained (kRetainPrimary); the attack then won only
  // the NEXT pass, once pursuit's satisfied goal ended it. That silent
  // retain was the oscillation's first half; SIM-104 fixed the table so
  // the composition promotes on the first pass.
  const SelectionDiagnostics traced =
      runDecisionSelectionTraced(world, AgentId(threat));
  world.events().resolve(world);
  REQUIRE(traced.decision.reason == SelectionReason::kPromoteHeld);
  REQUIRE(traced.decision.winner == attackId);
  REQUIRE(std::fabs(traced.decision.incumbentTotal - 0.55f) < 1e-6f);
  REQUIRE(std::fabs(traced.decision.challengerTotal - 0.62f) < 1e-6f);
  REQUIRE(traced.decision.challengerTotal >
          traced.decision.incumbentTotal + traced.decision.margin);

  // --- The execution + resolution (the canonical turn composes it):
  // ActionStarted (of kind kAttack — the plan-shape evidence at runtime)
  // → the duration elapses → the resolution block.
  REQUIRE(fx.stepUntilAttack(40));

  // The resolution: the hit published with the authored damage...
  const std::vector<AttackResolved> attacks =
      fx.recorder().ofType<AttackResolved>();
  REQUIRE(attacks.size() == 1);
  REQUIRE(attacks[0].attacker == AgentId(threat));
  REQUIRE(attacks[0].target == AgentId(victim));
  REQUIRE(attacks[0].hit);
  REQUIRE(attacks[0].damage == kDamage);

  // ...the damage landed on the character's health (the single write
  // path, SIM-032), and the condition event rides the bus.
  REQUIRE(fx.healthOf(victim) == 100 - kDamage);
  REQUIRE(!fx.recorder().ofType<PhysicalConditionChanged>().empty());

  // The action chain: an ActionStarted OF KIND kAttack (the plan-shape
  // evidence at runtime — the grounded plan's step), preceded the
  // resolution's event, ActionCompleted followed it (§4.2 step 6).
  bool sawAttackStart = false;
  for (const ActionStarted &event : fx.recorder().ofType<ActionStarted>()) {
    if (event.actor == AgentId(threat) &&
        event.action == actionIdOf(world, ActionKind::kAttack)) {
      sawAttackStart = true;
    }
  }
  REQUIRE(sawAttackStart);
  REQUIRE(!fx.recorder().ofType<ActionCompleted>().empty());

  // The objective completes through the plan bridge: the committed
  // objective is gone (its id ends; the next generation may re-fire a
  // fresh one — the id-specific pin is the claim).
  fx.harness.runSteps(2);
  world.events().resolve(world);
  REQUIRE(world.objectives().find(world, attackId) == nullptr);
  bool sawCompleted = false;
  for (const ObjectiveCompleted &event :
       fx.recorder().ofType<ObjectiveCompleted>()) {
    if (event.objective == attackId) {
      sawCompleted = true;
    }
  }
  REQUIRE(sawCompleted);

  // The attacker's exertion: kActionConditionEffects[kAttack] tires the
  // attacker at completion (the neutral attribute scale: 3 points).
  REQUIRE(fx.fatigueOf(threat) == 3);
}

// ---------------------------------------------------------------------------
// Case 2 (§5.2): range and state — the three failure shapes. (a) start-time
// stale belief → kSameRoomAs fails authoritatively → kPreconditionFailed
// (the kPersistent differential: the objective survives, reconsiderable);
// (b) completion-time target leaves mid-swing → kTargetUnavailable;
// (c) the condition gate → kPreconditionFailed (the mid-route bite).
// The plan breaks at each boundary (the fail bridge fires once).
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: range and state — the stale belief, the "
          "mid-swing departure and the gate each fail closed",
          "[threat-attacks]") {
  // Block (a) — start-time: the believed room has drifted (the target
  // moved rooms); the declared kSameRoomAs fails against AUTHORITATIVE
  // state at the start pipeline.
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});

    // Truth moves; the belief does NOT (the knowledge layer's input is
    // observations, never direct movement — belief-vs-truth diverges).
    REQUIRE(setLocation(world, victim, fx.east, {14.0f, 5.0f}) ==
            Status::kOk);
    world.events().resolve(world);
    fx.recorder().clear();
    const KnownEntity *belief = findKnownEntity(world, threat, victim);
    REQUIRE(belief != nullptr);
    REQUIRE(belief->lastKnownRoom == fx.west); // The belief still says west.
    REQUIRE(fx.roomOf(victim) == fx.east);     // The truth says east.

    // The kPersistent differential (§5.2's persistence note): the
    // objective SURVIVES the plan failure — reconsiderable, not ended.
    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kPersistent);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);

    const std::vector<ActionFailed> failures =
        fx.recorder().ofType<ActionFailed>();
    REQUIRE(failures.size() == 1u);
    REQUIRE(failures[0].actor == AgentId(threat));
    REQUIRE(failures[0].reason == ActionFailureReason::kPreconditionFailed);
    REQUIRE(fx.recorder().ofType<ActionStarted>().empty()); // Never started.
    REQUIRE(fx.recorder().ofType<AttackResolved>().empty());
    // The fail bridge broke the plan; the objective is still held.
    REQUIRE(world.objectives().find(world, obj) != nullptr);
    // No silent retry: further turns add no second failure (no plan, no
    // record — the executor has nothing to pursue).
    for (int i = 0; i < 3; ++i) {
      execTurn(fx.harness);
    }
    REQUIRE(fx.recorder().ofType<ActionFailed>().size() == 1u);
  }

  // Block (b) — completion-time: the target leaves the room MID-SWING;
  // the resolution's authoritative re-check fails → kTargetUnavailable
  // (the distinctive completion-time reason — D8).
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    fx.recorder().clear();

    // The swing starts (the duration runs); then the target leaves.
    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u);

    REQUIRE(setLocation(world, victim, fx.east, {14.0f, 5.0f}) ==
            Status::kOk);
    world.events().resolve(world);
    fx.recorder().clear();
    execTurn(fx.harness);

    const std::vector<ActionFailed> failures =
        fx.recorder().ofType<ActionFailed>();
    REQUIRE(failures.size() == 1u);
    REQUIRE(failures[0].actor == AgentId(threat));
    REQUIRE(failures[0].reason == ActionFailureReason::kTargetUnavailable);
    REQUIRE(fx.recorder().ofType<AttackResolved>().empty()); // No swing lands.
    REQUIRE(fx.healthOf(victim) == 100); // No damage.
    // The transient objective ended through the fail bridge — once.
    REQUIRE(world.objectives().find(world, obj) == nullptr);
    for (int i = 0; i < 3; ++i) {
      execTurn(fx.harness);
    }
    REQUIRE(fx.recorder().ofType<ActionFailed>().size() == 1u);
  }

  // Block (c) — the gate: the threat's fatigue at the threshold
  // (kMaxFatigueForAction) → actionPossibleNow refuses the gated kind →
  // kPreconditionFailed at the next boundary (the mid-route bite,
  // threat-side — D9: the gate IS the semantics).
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});

    // The exertion to the gate: fatigue 90 (the threshold, inclusive).
    REQUIRE(applyConditionDelta(world, AgentId(threat),
                                PhysicalDimension::kFatigue, 90) ==
            Status::kOk);
    REQUIRE_FALSE(actionPossibleNow(world, EntityId(threat),
                                    ActionKind::kAttack));
    world.events().resolve(world);
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);

    const std::vector<ActionFailed> failures =
        fx.recorder().ofType<ActionFailed>();
    REQUIRE(failures.size() == 1u);
    REQUIRE(failures[0].reason == ActionFailureReason::kPreconditionFailed);
    REQUIRE(fx.recorder().ofType<ActionStarted>().empty()); // Refused.
    REQUIRE(fx.recorder().ofType<AttackResolved>().empty());
    REQUIRE(fx.healthOf(victim) == 100);
    REQUIRE(world.objectives().find(world, obj) == nullptr); // Ended once.
  }
}

// ---------------------------------------------------------------------------
// Case 3 (§5.3): damage modifies condition — the health delta lands
// (clamped; event-only-on-change, the payload pinned); the incapacitated
// target's silent clamp; the attacker's exertion (+3, strength-scaled);
// the hand-built target without the component fails closed.
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: damage lands on the condition — the payload, "
          "the silent clamp, the exertion and the component-less target",
          "[threat-attacks]") {
  // Block (i) — the health delta lands with its event payload; the
  // attacker tires at completion (the effect table's neutral value).
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness);

    REQUIRE(fx.healthOf(victim) == 100 - kDamage);
    // The condition event's payload: the single write path's record.
    const std::vector<PhysicalConditionChanged> changes =
        fx.recorder().ofType<PhysicalConditionChanged>();
    bool sawHealth = false;
    for (const PhysicalConditionChanged &change : changes) {
      if (change.agent == EntityId(victim) &&
          change.dimension == PhysicalDimension::kHealth) {
        REQUIRE(change.before == 100);
        REQUIRE(change.after == 100 - kDamage);
        sawHealth = true;
      }
    }
    REQUIRE(sawHealth);
    // The attacker's exertion: the effect table's kAttack row (the
    // neutral attribute scale: fatigue +3).
    REQUIRE(fx.fatigueOf(threat) == 3);
    REQUIRE(kActionConditionEffects[static_cast<std::size_t>(
                ActionKind::kAttack)].size() == 1u);
    REQUIRE(kActionConditionEffects[static_cast<std::size_t>(
                ActionKind::kAttack)][0].dimension ==
            PhysicalDimension::kFatigue);
    REQUIRE(kActionConditionEffects[static_cast<std::size_t>(
                ActionKind::kAttack)][0].delta == 3);
  }

  // Block (ii) — the incapacitated target (health 0): the hit lands at
  // the floor SILENTLY — no event (the name is a promise that something
  // changed); the pre-clamp magnitude still rides AttackResolved.
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    // Incapacitate first (the direct write — the pre-attack baseline).
    REQUIRE(applyConditionDelta(world, AgentId(victim),
                                PhysicalDimension::kHealth, -100) ==
            Status::kOk);
    REQUIRE(fx.healthOf(victim) == 0);
    world.events().resolve(world);
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness);

    const std::vector<AttackResolved> attacks =
        fx.recorder().ofType<AttackResolved>();
    REQUIRE(attacks.size() == 1u);
    REQUIRE(attacks[0].hit);          // The draw is a hit...
    REQUIRE(attacks[0].damage == kDamage); // ...pre-clamp (the record).
    REQUIRE(fx.healthOf(victim) == 0);     // The clamp is the semantics.
    // The silent clamp: NO condition event (0 → 0 moved nothing).
    for (const PhysicalConditionChanged &change :
         fx.recorder().ofType<PhysicalConditionChanged>()) {
      const bool isVictimHealth =
          (change.agent == EntityId(victim)) &&
          (change.dimension == PhysicalDimension::kHealth);
      REQUIRE_FALSE(isVictimHealth);
    }
  }

  // Block (iii) — strength scales the exertion at the single mutation
  // path: a strength-100 attacker tires at half the rate (scale 0.5 →
  // lround(3 × 0.5) = 2).
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    std::array<AttributeValue, kAttributeCount> values{};
    values.fill(kNeutralAttributeValue);
    values[static_cast<std::size_t>(AttributeKind::kStrength)] = 100;
    auto attrs = AttributeSet::tryCreate(values);
    REQUIRE(attrs.has_value());
    ThreatProperties props;
    props.senses.vision = true;
    props.senses.visionRange = 10.0f;
    props.capabilities.canAttack = true;
    props.attack.damage = kDamage;
    props.attack.accuracy = 1.0f;
    props.attributes = *attrs;
    AgentDefinitionId strongDef;
    REQUIRE(world.catalog().add(ThreatDefinition{"Strong", props},
                                strongDef) == Status::kOk);
    const ThreatId threat = fx.spawnThreatAt(strongDef, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness);

    REQUIRE(fx.fatigueOf(threat) == 2); // Scaled: 3 × 0.5 → 2.
  }

  // Block (iv) — the belt-and-braces arm: a target WITHOUT the
  // PhysicalCondition component (hand-built — unreachable via spawn,
  // every spawned kind carries one since SIM-043 Q1-A) fails the
  // resolution's re-check closed: kTargetUnavailable.
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    // Strip the component through the entt seam (the test_psychology.cpp
    // pattern): the character is live, the component is gone.
    entt::entity entity{};
    REQUIRE(EntityRegistry::tokenToEntt(EntityId(victim), entity));
    world.entities().enttRegistry().remove<PhysicalCondition>(entity);
    REQUIRE(findPhysicalCondition(world, victim) == nullptr);
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);  // Starts: the preconditions never read the target's
                          // condition — the re-check owns that question.
    REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u);
    execTurn(fx.harness); // The completion-time re-check fails closed.

    const std::vector<ActionFailed> failures =
        fx.recorder().ofType<ActionFailed>();
    REQUIRE(failures.size() == 1u);
    REQUIRE(failures[0].reason == ActionFailureReason::kTargetUnavailable);
    REQUIRE(fx.recorder().ofType<AttackResolved>().empty());
  }
}

// ---------------------------------------------------------------------------
// Case 4 (§5.4): determinism — twin worlds + the same seed → bit-identical
// hit/miss, condition values and event digests; the golden-draw pin (the
// SIM-006 posture — the stream's observable output pinned with a golden
// vector; the distributions by range and frequency); the merged-walk order
// with two attackers (the resolution order is the token order).
// ---------------------------------------------------------------------------

/// The golden draw (the SIM-006 posture): the hit/miss sequence ('1' hit,
/// '0' miss) the named seed's attack stream produces for twelve
/// resolutions at accuracy 0.5. Captured from the run, pinned here — a
/// stream change is a deliberate act (the RNG is deterministic by
/// construction; the pin makes any consumption-order edit visible).
const std::string kGoldenDraw = "111100011100";

/// One determinism run: twelve resolutions at accuracy 0.5; returns the
/// hit/miss rendering and the victim's final health.
struct DrawRun {
  std::string sequence;
  ConditionValue health;
};

DrawRun runGoldenDraw(std::uint64_t seed) {
  AttackWorld fx(seed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  const AgentDefinitionId def = fx.addAttackerDef(kDamage, 0.5f);
  const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
  const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
  REQUIRE(fx.roomOf(threat) == fx.west); // Both stay put (the fixture).
  DrawRun run;
  for (std::size_t i = 0; i < 200 &&
                      fx.recorder().ofType<AttackResolved>().size() < 12;
       ++i) {
    fx.harness.runSteps(1);
  }
  world.events().resolve(world);
  const std::vector<AttackResolved> attacks =
      fx.recorder().ofType<AttackResolved>();
  REQUIRE(attacks.size() == 12u);
  for (const AttackResolved &attack : attacks) {
    run.sequence += attack.hit ? '1' : '0';
  }
  run.health = fx.healthOf(victim);
  return run;
}

TEST_CASE("Threat attacks: the same seed yields the same hit, the same "
          "damage, the same health — the first RNG consumer is reproducible",
          "[threat-attacks]") {
  // Block 4a — the smoke layer's anchors (the original pin, kept):
  // twin worlds, one seed, one outcome.
  const auto runOnce = [](std::uint64_t seed) {
    AttackWorld fx(seed);
    const AgentDefinitionId attackerDef = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat =
        fx.spawnThreatAt(attackerDef, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    REQUIRE(fx.stepUntilAttack(40));
    const std::vector<AttackResolved> attacks =
        fx.recorder().ofType<AttackResolved>();
    REQUIRE(attacks.size() == 1);
    // The digest: the event's identity fields resolved per-world (the
    // tokens are compared against this run's spawns, never across runs)
    // plus the outcome values — the deterministic content.
    REQUIRE(attacks[0].attacker == AgentId(threat));
    REQUIRE(attacks[0].target == AgentId(victim));
    return AttackWorld::Digest{attacks[0].hit, attacks[0].damage,
                               fx.healthOf(victim)};
  };

  const AttackWorld::Digest first = runOnce(kAttackSeed);
  const AttackWorld::Digest second = runOnce(kAttackSeed);
  REQUIRE(first.hit == second.hit);
  REQUIRE(first.damage == second.damage);
  REQUIRE(first.health == second.health);
  // The pinned values (the smoke layer's anchors): a hit at the authored
  // damage, and the health that follows from it.
  REQUIRE(first.hit);
  REQUIRE(first.damage == kDamage);
  REQUIRE(first.health == 100 - kDamage);

  // Block 4b — the golden draw: the stream's observable output over
  // twelve resolutions at accuracy 0.5. The distributions' posture: the
  // range (every value a bool) and the frequency (both outcomes occur —
  // the draw is live, not degenerate); the exact sequence is the golden
  // vector (the SIM-006 posture — the raw stream is internal to the
  // executor, so the pin rides its observable output).
  const DrawRun golden = runGoldenDraw(kAttackSeed);
  REQUIRE(golden.sequence == kGoldenDraw);
  REQUIRE(golden.sequence.find('0') != std::string::npos); // Misses occur.
  REQUIRE(golden.sequence.find('1') != std::string::npos); // Hits occur.
  // The twin: the same seed reproduces the sequence bit-identically.
  const DrawRun twin = runGoldenDraw(kAttackSeed);
  REQUIRE(twin.sequence == golden.sequence);
  REQUIRE(twin.health == golden.health);
  // A different seed draws differently (the stream is seeded, not fixed).
  const DrawRun other = runGoldenDraw(kAttackSeed + 1);
  REQUIRE(other.sequence != golden.sequence);

  // Block 4c — the merged walk's order: two attackers, one victim — the
  // resolutions serialise in ascending attacker-token order (the SIM-043
  // merged-walk rule applied to the executor's agent walk).
  const auto runPair = [](std::uint64_t seed) {
    AttackWorld fx(seed);
    SIM_HARNESS_CONTEXT(fx.harness);
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId first = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const ThreatId second = fx.spawnThreatAt(def, fx.west, {3.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {5.0f, 5.0f});
    REQUIRE(first.raw() < second.raw()); // Spawn order == token order.
    for (std::size_t i = 0; i < 60 &&
                        fx.recorder().ofType<AttackResolved>().size() < 2;
         ++i) {
      fx.harness.runSteps(1);
    }
    const std::vector<AttackResolved> attacks =
        fx.recorder().ofType<AttackResolved>();
    REQUIRE(attacks.size() == 2u);
    REQUIRE(fx.healthOf(victim) == 100 - 2 * kDamage); // Both hits landed.
    return std::pair<ThreatId, ThreatId>(
        attacks[0].attacker == AgentId(first) ? first : second,
        attacks[1].attacker == AgentId(second) ? second : first);
  };
  const std::pair<ThreatId, ThreatId> ordered = runPair(kAttackSeed);
  // The lower token resolved first — the order is the token's.
  REQUIRE(ordered.first.raw() < ordered.second.raw());
  const std::pair<ThreatId, ThreatId> orderedTwin =
      runPair(kAttackSeed);
  REQUIRE(orderedTwin.first.raw() == ordered.first.raw());
  REQUIRE(orderedTwin.second.raw() == ordered.second.raw());
}

// ---------------------------------------------------------------------------
// Case 5 (§5.5): the explainable-failure surface — every invalid case
// publishes its closed-key reason; no silent retries (the fail bridge
// fires once). The shapes case 2 pinned carry over; this case adds the
// ungroundable target and the non-threat attacker (the hand-built
// config failure — fail-closed), and pins the single-fire discipline
// over extra turns.
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: every failure publishes its closed-key reason "
          "— and fires exactly once",
          "[threat-attacks]") {
  // Block (i) — the ungroundable target: the belief is dropped (the
  // target destroyed before the start) → the kKnowsAgent precondition
  // cannot ground → kPreconditionFailed.
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    // The objective + plan first (the insert-time validity requires the
    // live target — the generation-time check; the start-time check is
    // the executor's, and that is what this block pins).
    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));

    // The target dies before the swing starts.
    REQUIRE(world.entities().destroy(EntityId(victim)) == Status::kOk);
    world.events().resolve(world);
    // The knowledge layer's registry-integrity handler dropped it.
    REQUIRE(findKnownEntity(world, threat, victim) == nullptr);
    fx.recorder().clear();

    execNow(fx.harness);

    const std::vector<ActionFailed> failures =
        fx.recorder().ofType<ActionFailed>();
    REQUIRE(failures.size() == 1u);
    REQUIRE(failures[0].reason == ActionFailureReason::kPreconditionFailed);
    REQUIRE(fx.recorder().ofType<ActionStarted>().empty());
    for (int i = 0; i < 3; ++i) {
      execTurn(fx.harness);
    }
    REQUIRE(fx.recorder().ofType<ActionFailed>().size() == 1u); // Once.
  }

  // Block (ii) — the non-threat attacker (hand-built — unreachable via
  // generation): the resolution's config read fails closed →
  // kPreconditionFailed; NOTHING of the resolution lands (no damage, no
  // producers, no record).
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    // The character attacker: its OWN belief about its target (the
    // knowledge layer's input is the test's to construct — any observer
    // with a KnowledgeBase grounds), same room, healthy.
    seedBelief(world, EntityId(victim), EntityId(threat), fx.west,
               {2.0f, 2.0f});
    fx.recorder().clear();

    // The character owns the attack objective against... a non-threat
    // config is resolved from the ATTACKER: the character attacks the
    // threat (the re-check passes — both live, same room); the config
    // read (findThreatDefinition on a character) fails closed.
    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(victim), AgentId(threat),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(victim), AgentId(threat));
    execNow(fx.harness);
    REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u);
    execTurn(fx.harness);

    const std::vector<ActionFailed> failures =
        fx.recorder().ofType<ActionFailed>();
    REQUIRE(failures.size() == 1u);
    REQUIRE(failures[0].actor == AgentId(victim));
    REQUIRE(failures[0].reason == ActionFailureReason::kPreconditionFailed);
    REQUIRE(fx.recorder().ofType<AttackResolved>().empty());
    // Nothing of the resolution landed.
    REQUIRE(fx.healthOf(threat) == 100);
    REQUIRE(fx.fearOf(victim) == 0);
    for (int i = 0; i < 3; ++i) {
      execTurn(fx.harness);
    }
    REQUIRE(fx.recorder().ofType<ActionFailed>().size() == 1u); // Once.
  }
}

// ---------------------------------------------------------------------------
// Case 6 (§5.6): the capability gate — canAttack off → no candidate, no
// churn (the premise exclusion — the collection-level pin, the SIM-042 m1
// pattern); the canAttack-on/target-off matrix; the canRetreat matrix.
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: the capability gates — canAttack off produces "
          "nothing; the matrix pins both rules' on/off halves",
          "[threat-attacks]") {
  // Block (a) — canAttack OFF: the fresh same-room belief exists, but the
  // rule degrades silently ("permissions, never obligations"): no kAttack
  // candidate, no churn. (Pursuit still fires — the gate is the attack
  // rule's own.)
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    ThreatProperties props;
    props.senses.vision = true;
    props.senses.visionRange = 10.0f;
    props.capabilities.canAttack = false; // The gate's off half.
    props.attack.damage = kDamage;
    props.attack.accuracy = 1.0f;
    AgentDefinitionId def;
    REQUIRE(world.catalog().add(ThreatDefinition{"Pacifist", props}, def) ==
            Status::kOk);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    fx.recorder().clear();

    generateThreatObjectives(world);
    world.events().resolve(world);

    REQUIRE(findHeld(world, threat, ObjectiveType::kAttack) == nullptr);
    // No kAttack candidate in the pool either (the collection-level pin).
    const std::vector<ObjectiveCandidate> *pooled =
        findGeneratedCandidates(world, AgentId(threat));
    // Null is the normal post-run answer (the commit step re-adds only
    // kSlotsFull rejections); the liveness pin rules out the dead-owner
    // null cause, so the walk below cannot skip on a wrong-reason miss.
    REQUIRE(findThreat(world, threat) != nullptr);
    if (pooled != nullptr) {
      for (const ObjectiveCandidate &candidate : *pooled) {
        REQUIRE(candidate.definition.type != ObjectiveType::kAttack);
      }
    }
    // No churn: no ObjectiveStarted delivered for a kAttack objective.
    for (const ObjectiveStarted &event :
         fx.recorder().ofType<ObjectiveStarted>()) {
      const ObjectiveEntry *entry =
          world.objectives().find(world, event.objective);
      REQUIRE(entry != nullptr); // Delivered means stored — no silent skip.
      REQUIRE(entry->instance.definition.type != ObjectiveType::kAttack);
    }
    // The victim is untouched (the gate held end to end).
    REQUIRE(fx.healthOf(victim) == 100);
    REQUIRE(fx.recorder().ofType<AttackResolved>().empty());
  }

  // Block (b) — canAttack ON: the same setup produces the kAttack
  // candidate at the rule row's priority (0.9 × the neutral scale).
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});

    generateThreatObjectives(world);
    world.events().resolve(world);

    const ObjectiveEntry *attack =
        findHeld(world, threat, ObjectiveType::kAttack);
    REQUIRE(attack != nullptr);
    REQUIRE(bitsEqual(attack->priority, 0.9f));
  }

  // Block (c) — the canRetreat matrix: the record present, the gate off
  // → no kRetreat candidate (the record stays owed); the gate on → the
  // kRetreat candidate at 1.0, and the commit-side consumption clears
  // the record (the ObjectiveStarted delivery).
  {
    RetreatWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    // The off half.
    const AgentDefinitionId offDef = fx.addNoRetreatDef();
    const ThreatId offThreat = fx.spawnThreatAt(offDef, fx.b, {14.0f, 5.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.b, {16.0f, 5.0f});
    setRetreatRecord(world, offThreat, EntityId(victim));
    generateThreatObjectives(world);
    world.events().resolve(world);
    REQUIRE(findHeld(world, offThreat, ObjectiveType::kRetreat) == nullptr);
    const std::vector<ObjectiveCandidate> *offPooled =
        findGeneratedCandidates(world, AgentId(offThreat));
    if (offPooled != nullptr) {
      for (const ObjectiveCandidate &candidate : *offPooled) {
        REQUIRE(candidate.definition.type != ObjectiveType::kRetreat);
      }
    }
    // The record stays owed (nothing consumed it).
    const ThreatState *offState = findThreat(world, offThreat);
    REQUIRE(offState != nullptr);
    REQUIRE(offState->retreatFrom == EntityId(victim));

    // The on half.
    const AgentDefinitionId onDef = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId onThreat = fx.spawnThreatAt(onDef, fx.b, {12.0f, 5.0f});
    setRetreatRecord(world, onThreat, EntityId(victim));
    generateThreatObjectives(world);
    world.events().resolve(world);
    const ObjectiveEntry *retreat =
        findHeld(world, onThreat, ObjectiveType::kRetreat);
    REQUIRE(retreat != nullptr);
    REQUIRE(bitsEqual(retreat->priority, 1.0f));
    const RetreatTarget *target =
        std::get_if<RetreatTarget>(&retreat->instance.target);
    REQUIRE(target != nullptr);
    REQUIRE(target->entity == EntityId(victim));
    // The consumption hook: the committed kRetreat's ObjectiveStarted
    // delivery cleared the record (the commit-side consumption).
    const ThreatState *onState = findThreat(world, onThreat);
    REQUIRE(onState != nullptr);
    REQUIRE_FALSE(onState->retreatFrom.valid());
  }
}

// ---------------------------------------------------------------------------
// Case 7 (§5.7) — SIM-103 RESOLVED Finding 1: ALL the producers fire.
// The FEAR producer fires (the damage-derived signal; the bravery
// modulation pins the effective delta). Hostility/trust LAND:
// applyRelationshipDelta's target guard widened from characters to any
// live agent (findAgent — SIM-103, SIM-039's recorded extension point),
// so a threat attacker now writes hostility +5 then trust −5 (the fixed
// placeholders — hit or miss, not damage-scaled). On a neutral victim
// the hostility write creates the map entry and publishes exactly ONE
// RelationshipChanged (0→5); the trust write then clamps at the 0 floor
// (before == after — a silent no-op, no event, no stored value). The
// trust DECREASE is demonstrated end-to-end on a pre-seeded victim in
// the SIM-103 producer-write case below.
//
// The handler-level drive (no harness steps): the fear pin is the
// producer's OUTPUT at the resolution — the per-turn fear RECOVERY system
// (updateFear, canonical #6) runs after the executor (#2) within a step
// and would decay the value; driving the executor directly pins the
// producer alone (the §5-sanctioned unit-level composition).
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: the producers — fear fires (bravery-modulated); "
          "hostility/trust land under the widened SIM-103 guard",
          "[threat-attacks]") {
  // Block (a) — the neutral victim: fear rises by the damage-derived
  // signal (15 × (1 − 0.5 × 0.75) × (1 − 0 × 0.5) = 9.375 → 9), the
  // PsychologyChanged rides the bus; hostility/trust LAND (SIM-103
  // resolved Finding 1 — the fixed placeholders, not damage-scaled).
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    fx.recorder().clear();
    REQUIRE(fx.fearOf(victim) == 0);

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness);

    REQUIRE(fx.recorder().ofType<AttackResolved>().size() == 1u);
    // Fear: the producer fired — the value and the event.
    REQUIRE(fx.fearOf(victim) == 9);
    const std::vector<PsychologyChanged> psych =
        fx.recorder().ofType<PsychologyChanged>();
    REQUIRE(psych.size() == 1u);
    REQUIRE(psych[0].agent == EntityId(victim));
    REQUIRE(psych[0].dimension == PsychologyDimension::kFear);
    REQUIRE(psych[0].before == 0);
    REQUIRE(psych[0].after == 9);

    // Hostility/trust: the producers FIRE (SIM-103 resolved Finding 1 —
    // the write path's target guard widened to any live agent). The
    // hostility write (+5) lands FIRST: it creates the map entry and
    // publishes exactly ONE RelationshipChanged (hostility 0→5). The
    // trust write (−5) then clamps at the 0 floor on this neutral
    // victim — before == after, so it is a silent no-op: no event, no
    // stored value (the lazy-entry posture holds for the trust axis;
    // trust's decrease is pinned on a pre-seeded victim in the SIM-103
    // producer-write case below).
    const std::vector<RelationshipChanged> rels =
        fx.recorder().ofType<RelationshipChanged>();
    REQUIRE(rels.size() == 1u);
    REQUIRE(rels[0].holder == EntityId(victim));
    REQUIRE(rels[0].target == EntityId(threat));
    REQUIRE(rels[0].dimension == RelationshipDimension::kHostility);
    REQUIRE(rels[0].before == 0);
    REQUIRE(rels[0].after == 5);
    const Relationship *rel =
        findRelationship(world, EntityId(victim), AgentId(threat));
    REQUIRE(rel != nullptr);
    REQUIRE(rel->get(RelationshipDimension::kHostility) == 5);
    // Trust clamps at the floor: 0 − 5 stays 0 (the no-op, not −5).
    REQUIRE(rel->get(RelationshipDimension::kTrust) == 0);
  }

  // Block (b) — the bravery modulation: an authored bravery-100 victim's
  // effective delta is damped (15 × (1 − 1.0 × 0.75) × 1 = 3.75 → 4 —
  // below the neutral 9; bravery damps, never to zero).
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    std::array<AttributeValue, kAttributeCount> values{};
    values.fill(kNeutralAttributeValue);
    values[static_cast<std::size_t>(AttributeKind::kBravery)] = 100;
    auto attrs = AttributeSet::tryCreate(values);
    REQUIRE(attrs.has_value());
    CharacterProperties props;
    props.attributes = *attrs;
    const AgentDefinitionId braveDef =
        fx.addCharacterDef("Brave", std::move(props));
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(braveDef, fx.west,
                                                   {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness);

    // The authored bravery pins the effective delta: 4 < the neutral 9.
    REQUIRE(fx.fearOf(victim) == 4);
    const std::vector<PsychologyChanged> psych =
        fx.recorder().ofType<PsychologyChanged>();
    REQUIRE(psych.size() == 1u);
    REQUIRE(psych[0].after == 4);
  }

  // Block (c) — the miss: fear SILENT (the signal 0 → the channel's
  // no-op — no event); hostility/trust STILL fire (the fixed
  // placeholders are not damage-scaled — only the fear signal is
  // damage-derived; SIM-103 resolved Finding 1, so the writes land).
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    // Always miss.
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 0.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness);

    const std::vector<AttackResolved> attacks =
        fx.recorder().ofType<AttackResolved>();
    REQUIRE(attacks.size() == 1u);
    REQUIRE_FALSE(attacks[0].hit);   // The miss resolved...
    REQUIRE(attacks[0].damage == 0); // ...at zero damage.
    REQUIRE(fx.healthOf(victim) == 100);
    // Fear silent: the 0 signal is the channel's no-op — no event.
    REQUIRE(fx.recorder().ofType<PsychologyChanged>().empty());
    REQUIRE(fx.fearOf(victim) == 0);
    // Hostility/trust: the SAME fixed placeholders ride the miss (not
    // damage-scaled) — hostility 0→5 lands and publishes one
    // RelationshipChanged; trust clamps at the 0 floor (no-op).
    const std::vector<RelationshipChanged> missRels =
        fx.recorder().ofType<RelationshipChanged>();
    REQUIRE(missRels.size() == 1u);
    REQUIRE(missRels[0].dimension == RelationshipDimension::kHostility);
    REQUIRE(missRels[0].before == 0);
    REQUIRE(missRels[0].after == 5);
    const Relationship *missRel =
        findRelationship(world, EntityId(victim), AgentId(threat));
    REQUIRE(missRel != nullptr);
    REQUIRE(missRel->get(RelationshipDimension::kHostility) == 5);
    REQUIRE(missRel->get(RelationshipDimension::kTrust) == 0);
  }
}

// ---------------------------------------------------------------------------
// SIM-103 — the write path's guard matrix at the unit level: the target
// guard widened from characters to any live agent (findAgent), so a
// threat is now a VALID target; the holder guard is unchanged (only
// characters own a RelationshipMap, so a threat holder still fails
// closed); non-agents (bare entities) still fail closed. (These
// threat-as-target cases live HERE rather than in test_relationships.cpp:
// that file's Fixture spawns characters only — no threat helpers — and
// this suite owns the threat-spawn recipe.)
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: the write-path guard — a threat is a valid "
          "target, never a holder; non-agents fail closed (SIM-103)",
          "[threat-attacks][relationships]") {
  AttackWorld fx(kAttackSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
  const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
  const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
  // Deliver and flush the spawns' events: a clean baseline.
  world.events().resolve(world);
  fx.recorder().clear();

  // (a) Threat as TARGET: kOk — SIM-103 widened the target guard to any
  // live agent (findAgent). The write lands: one RelationshipChanged
  // (hostility 0→5), and findRelationship resolves the threat as the
  // counterparty.
  REQUIRE(applyRelationshipDelta(world, EntityId(victim), EntityId(threat),
                                 RelationshipDimension::kHostility, 5) ==
          Status::kOk);
  world.events().resolve(world);
  const std::vector<RelationshipChanged> rels =
      fx.recorder().ofType<RelationshipChanged>();
  REQUIRE(rels.size() == 1u);
  REQUIRE(rels[0].holder == EntityId(victim));
  REQUIRE(rels[0].target == EntityId(threat));
  REQUIRE(rels[0].dimension == RelationshipDimension::kHostility);
  REQUIRE(rels[0].before == 0);
  REQUIRE(rels[0].after == 5);
  const Relationship *rel =
      findRelationship(world, EntityId(victim), EntityId(threat));
  REQUIRE(rel != nullptr);
  REQUIRE(rel->get(RelationshipDimension::kHostility) == 5);

  // (b) Threat as HOLDER: still kFailure — the holder guard is
  // unchanged (only characters carry a RelationshipMap; a threat has
  // neither the component nor a CharacterState).
  REQUIRE(applyRelationshipDelta(world, EntityId(threat), EntityId(victim),
                                 RelationshipDimension::kHostility, 5) ==
          Status::kFailure);

  // (c) Non-agent target (a bare harness spawn — live, no components):
  // still kFailure — the widened guard accepts any live AGENT, not any
  // live entity (rooms and bare entities fail closed).
  const EntityId bare = fx.harness.spawn();
  REQUIRE(applyRelationshipDelta(world, EntityId(victim), bare,
                                 RelationshipDimension::kHostility, 5) ==
          Status::kFailure);

  // The failed writes changed nothing and announced nothing: (a)'s
  // legitimate hostility write is still the only recorded event.
  world.events().resolve(world);
  REQUIRE(fx.recorder().ofType<RelationshipChanged>().size() == 1u);
}

// ---------------------------------------------------------------------------
// SIM-103 — the end-to-end producer write (the ticket's acceptance
// criterion #1): after a threat attack lands, the victim's relationship
// toward the threat shows the placeholder hostility increase AND the
// trust decrease. The trust decrease needs a victim whose trust toward
// the threat starts ABOVE the 0 floor (on a neutral victim the −5
// clamps at 0 — a no-op; pinned in case 7's block (a) and re-pinned in
// block (b) below): seed the trust first (a legitimate character→threat
// write, itself enabled by SIM-103 — not circular), then attack, then
// verify BOTH axes moved (TWO RelationshipChanged events from the
// attack: hostility 0→5, then trust 10→5) and the read-back agrees.
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: the producer write end-to-end — hostility rises "
          "and trust falls toward the attacker (SIM-103)",
          "[threat-attacks]") {
  // Block (a) — the pre-seeded victim: trust starts at 10, so the
  // attack's trust −5 is a REAL move (10→5, an event) alongside the
  // hostility 0→5.
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});

    // The seed: the victim's trust toward the threat starts at 10 (the
    // character→threat target write — SIM-103's widened guard). Deliver
    // and flush the seed's own event so only the attack's events count.
    REQUIRE(applyRelationshipDelta(world, EntityId(victim), EntityId(threat),
                                   RelationshipDimension::kTrust, 10) ==
            Status::kOk);
    world.events().resolve(world);
    const Relationship *seeded =
        findRelationship(world, EntityId(victim), EntityId(threat));
    REQUIRE(seeded != nullptr);
    REQUIRE(seeded->get(RelationshipDimension::kTrust) == 10);
    fx.recorder().clear();

    // The attack resolves (the hand-built plan — the same resolution the
    // canonical turn composes): a hit at damage 15.
    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness);
    REQUIRE(fx.recorder().ofType<AttackResolved>().size() == 1u);
    REQUIRE(fx.healthOf(victim) == 100 - kDamage);

    // The producer writes: hostility FIRST (0→5 — the entry already
    // exists from the seed, but the hostility axis moves), then trust
    // (10→5 — a real decrease, not the floor no-op). TWO events from the
    // attack, in write order.
    const std::vector<RelationshipChanged> rels =
        fx.recorder().ofType<RelationshipChanged>();
    REQUIRE(rels.size() == 2u);
    REQUIRE(rels[0].holder == EntityId(victim));
    REQUIRE(rels[0].target == EntityId(threat));
    REQUIRE(rels[0].dimension == RelationshipDimension::kHostility);
    REQUIRE(rels[0].before == 0);
    REQUIRE(rels[0].after == 5);
    REQUIRE(rels[1].holder == EntityId(victim));
    REQUIRE(rels[1].target == EntityId(threat));
    REQUIRE(rels[1].dimension == RelationshipDimension::kTrust);
    REQUIRE(rels[1].before == 10);
    REQUIRE(rels[1].after == 5);

    // The read-back: both axes moved — acceptance criterion #1's two
    // halves, end-to-end through the resolution and the query.
    const Relationship *rel =
        findRelationship(world, EntityId(victim), EntityId(threat));
    REQUIRE(rel != nullptr);
    REQUIRE(rel->get(RelationshipDimension::kHostility) == 5);
    REQUIRE(rel->get(RelationshipDimension::kTrust) == 5);
  }

  // Block (b) — the neutral victim (the floor no-op, pinned honestly):
  // hostility 0→5 lands; trust 0−5 clamps at 0 (before == after — no
  // event, no stored value; the lazy-entry posture holds for trust).
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    execTurn(fx.harness);

    const std::vector<RelationshipChanged> rels =
        fx.recorder().ofType<RelationshipChanged>();
    REQUIRE(rels.size() == 1u); // The trust write is the silent no-op.
    REQUIRE(rels[0].dimension == RelationshipDimension::kHostility);
    REQUIRE(rels[0].before == 0);
    REQUIRE(rels[0].after == 5);
    const Relationship *rel =
        findRelationship(world, EntityId(victim), EntityId(threat));
    REQUIRE(rel != nullptr);
    REQUIRE(rel->get(RelationshipDimension::kHostility) == 5);
    REQUIRE(rel->get(RelationshipDimension::kTrust) == 0);
  }
}

// ---------------------------------------------------------------------------
// Case 8 (§5.8) — the retreat mechanism pins (SIM-044's Finding 2 — the
// scoring tension — is RESOLVED by SIM-104; the composition it unblocked
// gets its own case below).
// (a) the attack resolution sets ThreatState.retreatFrom; (b) the
// retreatTarget rule produces the candidate (canRetreat + the record);
// (c) the planner's kRetreat destination policy is deterministic (the
// lowest-RoomId nav-adjacent room ≠ the target's believed room — the
// twin-world pin); (d) the consumption hook clears the record at the
// kRetreat commit; (e) the leaf-room edge fails closed
// (kNoPlan{kGoalUnsatisfiable}). The bonus: a FEASIBLE end-to-end retreat
// (the belief moves away, so attack candidates stop — pre-SIM-104 a
// stationary victim made the attack candidate displace the retreat every
// cycle; SIM-104's retune resolved that oscillation).
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: retreat — the record, the rule, the "
          "destination policy, the consumption and the leaf edge",
          "[threat-attacks]") {
  // Block (a)+(b) — the resolution sets the record; the rule produces the
  // kRetreat candidate at 1.0 (the record present, canRetreat, the
  // record's target a live character). Handler-level: no generation ran
  // yet, so the record survives to the rule's read.
  RetreatWorld fx(kAttackSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
  const ThreatId threat = fx.spawnThreatAt(def, fx.b, {14.0f, 5.0f});
  const CharacterId victim = fx.spawnCharacterAt(fx.b, {16.0f, 5.0f});
  seedBelief(world, EntityId(threat), EntityId(victim), fx.b, {16.0f, 5.0f});

  // The attack resolves (the hand-built plan — the same resolution the
  // canonical turn composes): the record is set at the resolution.
  const ObjectiveId obj = insertAttackObjective(
      world, AgentId(threat), EntityId(victim),
      ObjectivePersistence::kTransient);
  engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
  execNow(fx.harness);
  execTurn(fx.harness);
  REQUIRE(fx.recorder().ofType<AttackResolved>().size() == 1u);
  REQUIRE(fx.healthOf(victim) == 100 - kDamage);
  // (a) The record: set at the resolution, the target riding it.
  const ThreatState *state = findThreat(world, threat);
  REQUIRE(state != nullptr);
  REQUIRE(state->retreatFrom == EntityId(victim));

  // (b) The rule: generation produces the kRetreat candidate (the
  // attack candidate co-produces — the belief is fresh and same-room;
  // which one SELECTION lands on under sustained attack was Finding 2's
  // recorded tension — SIM-104 resolved it in the retreat's favour, the
  // hit-and-run case below pins that composition; this pin's claim is the
  // rule's candidate production).
  generateThreatObjectives(world);
  const ObjectiveEntry *retreat =
      findHeld(world, threat, ObjectiveType::kRetreat);
  REQUIRE(retreat != nullptr);
  REQUIRE(bitsEqual(retreat->priority, 1.0f));
  const RetreatTarget *retreatTarget =
      std::get_if<RetreatTarget>(&retreat->instance.target);
  REQUIRE(retreatTarget != nullptr);
  REQUIRE(retreatTarget->entity == EntityId(victim));

  // (d) The consumption: the commit's ObjectiveStarted delivery clears
  // the record (the commit-side consumption — the premise stays
  // consistent across generation and collection).
  world.events().resolve(world);
  state = findThreat(world, threat);
  REQUIRE(state != nullptr);
  REQUIRE_FALSE(state->retreatFrom.valid()); // Consumed at the commit.
  // The next generation holds no retreat candidate (the record gone;
  // the held objective dedup-suppresses a second one).
  generateThreatObjectives(world);
  world.events().resolve(world);
  const std::vector<ObjectiveCandidate> *pooled =
      findGeneratedCandidates(world, AgentId(threat));
  // Null is the normal post-run answer (the commit step re-adds only
  // kSlotsFull rejections); the owner's liveness is pinned above (the
  // findThreat/state REQUIREs), so the walk cannot skip on a
  // wrong-reason miss.
  if (pooled != nullptr) {
    for (const ObjectiveCandidate &candidate : *pooled) {
      REQUIRE(candidate.definition.type != ObjectiveType::kRetreat);
    }
  }

  // (c) The destination policy — driven directly (the planner is
  // stateless): the threat in B; the belief places the target in A; the
  // destination is the lowest-RoomId nav-adjacent room of B that is NOT
  // the believed room: {A, C} minus A → C. Belief-vs-truth holds: the
  // victim's TRUE room is B — the policy flees from where it BELIEVES.
  {
    seedBelief(world, EntityId(threat), EntityId(victim), fx.a,
               {4.0f, 5.0f});
    const NavigationGraph nav = NavigationGraph::build(world.environment());
    const PlanningContext context{world,
                                  nav,
                                  threat,
                                  ObjectiveType::kRetreat,
                                  RetreatTarget{EntityId(victim)},
                                  ObjectiveId{},
                                  PlanningBounds{}};
    const PlanResult result = GOAPPlanner::plan(context);
    REQUIRE(result.status == PlanStatus::kSuccess);
    REQUIRE(result.plan.has_value());
    // The plan's movement leg: exactly one kMove step, to C — the
    // lowest-RoomId nav-adjacent room of B that is not the believed room
    // ({A, C} − {A} → C). (The door op the planner may prepend rides
    // the route — the policy's claim is the kMove's destination.)
    const RoomParameter *room = nullptr;
    std::size_t moveSteps = 0;
    for (const PlannedAction &step : result.plan->steps) {
      const ActionKind stepKind = kindOfAction(world, step.action);
      const bool isMoveOrDoor =
          (stepKind == ActionKind::kMove) ||
          (stepKind == ActionKind::kOpenDoor);
      REQUIRE(isMoveOrDoor);
      if (stepKind == ActionKind::kMove) {
        ++moveSteps;
        const RoomParameter *stepRoom =
            std::get_if<RoomParameter>(&step.parameter);
        REQUIRE(stepRoom != nullptr);
        REQUIRE(stepRoom->room == fx.c);
        room = stepRoom;
      }
    }
    REQUIRE(moveSteps == 1u);
    REQUIRE(room != nullptr);
    // The twin: the same world plans identically (the policy is pure
    // over (nav, belief, agent room) — no hidden state).
    const PlanResult twin = GOAPPlanner::plan(context);
    REQUIRE(twin.status == PlanStatus::kSuccess);
    REQUIRE(twin.plan.has_value());
    for (const PlannedAction &step : twin.plan->steps) {
      if (kindOfAction(world, step.action) == ActionKind::kMove) {
        const RoomParameter *twinRoom =
            std::get_if<RoomParameter>(&step.parameter);
        REQUIRE(twinRoom != nullptr);
        REQUIRE(twinRoom->room == room->room);
      }
    }
    // Belief-vs-truth: the policy's output never reads the target's
    // true room (the victim sits in B; the destination escaped it).
    REQUIRE(fx.roomOf(victim) == fx.b);
    REQUIRE(room->room != fx.b);
  }

  // (e) The leaf-room edge: the threat in A — its only nav-adjacent room
  // IS the target's believed room → no destination → the fail-closed,
  // honest kNoPlan{kGoalUnsatisfiable} (the kTransient abandonment
  // resolves the hold).
  {
    const AgentDefinitionId leafDef = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId leafThreat =
        fx.spawnThreatAt(leafDef, fx.a, {4.0f, 5.0f});
    seedBelief(world, EntityId(leafThreat), EntityId(victim), fx.b,
               {16.0f, 5.0f});
    const NavigationGraph nav = NavigationGraph::build(world.environment());
    const PlanningContext context{world,
                                  nav,
                                  leafThreat,
                                  ObjectiveType::kRetreat,
                                  RetreatTarget{EntityId(victim)},
                                  ObjectiveId{},
                                  PlanningBounds{}};
    const PlanResult result = GOAPPlanner::plan(context);
    REQUIRE(result.status == PlanStatus::kNoPlan);
    REQUIRE(result.diagnostics.noPlan == NoPlanReason::kGoalUnsatisfiable);
    REQUIRE_FALSE(result.plan.has_value());
  }

  // The bonus — a FEASIBLE end-to-end retreat: the belief moves away (the
  // victim relocates to C), so the attack candidates STOP (the believed
  // room differs) and the retreat wins selection, plans and EXECUTES
  // (kMove — the shipped chain). Pre-SIM-104 a stationary victim made the
  // attack candidate displace the retreat every cycle (Finding 2's
  // oscillation); SIM-104's retune resolved it — the sustained-attack
  // composition (the post-swing selection commits the retreat) is pinned
  // by the hit-and-run case above. The dry-candidates flight stays pinned
  // here on its own path.
  {
    RetreatWorld fx2(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx2.harness);
    WorldState &world2 = fx2.world();
    const AgentDefinitionId def2 = fx2.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat2 = fx2.spawnThreatAt(def2, fx2.b, {14.0f, 5.0f});
    const CharacterId victim2 = fx2.spawnCharacterAt(fx2.b, {16.0f, 5.0f});
    seedBelief(world2, EntityId(threat2), EntityId(victim2), fx2.b,
               {16.0f, 5.0f});

    // The attack resolves (the record set); the manual objective ends
    // through one decision-loop turn (the plan bridge's done-judgement).
    const ObjectiveId obj2 = insertAttackObjective(
        world2, AgentId(threat2), EntityId(victim2),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world2, obj2, AgentId(threat2), EntityId(victim2));
    execNow(fx2.harness);
    execTurn(fx2.harness);
    REQUIRE(fx2.recorder().ofType<AttackResolved>().size() == 1u);
    runDecisionLoop(world2);
    world2.events().resolve(world2);
    REQUIRE(world2.objectives().find(world2, obj2) == nullptr);

    // The belief moves away: the victim relocates to C (truth) and the
    // threat's belief follows (the observation seam) — the attack rule's
    // same-room premise dies.
    REQUIRE(setLocation(world2, victim2, fx2.c, {24.0f, 5.0f}) ==
            Status::kOk);
    seedBelief(world2, EntityId(threat2), EntityId(victim2), fx2.c,
               {24.0f, 5.0f});
    fx2.recorder().clear();

    // Generation: ONLY the retreat candidate (the record present; the
    // attack/pursuit/guard rules all dry).
    generateThreatObjectives(world2);
    world2.events().resolve(world2);
    const ObjectiveEntry *retreat2 =
        findHeld(world2, threat2, ObjectiveType::kRetreat);
    REQUIRE(retreat2 != nullptr);
    REQUIRE(findHeld(world2, threat2, ObjectiveType::kAttack) == nullptr);
    // The record consumed at the commit.
    const ThreatState *state2 = findThreat(world2, threat2);
    REQUIRE(state2 != nullptr);
    REQUIRE_FALSE(state2->retreatFrom.valid());

    // Selection + planning: the retreat is the incumbent; the goal is
    // InRoom of the destination — {A, C} minus the believed C → A.
    runDecisionLoop(world2);
    world2.events().resolve(world2);
    const ObjectiveId retreatId = retreat2->instance.id;
    const ManagedPlan *plan2 = world2.plans().find(world2, retreatId);
    REQUIRE(plan2 != nullptr);
    bool sawMoveToA = false;
    for (const PlannedAction &step : plan2->plan.steps) {
      if (kindOfAction(world2, step.action) == ActionKind::kMove) {
        const RoomParameter *room =
            std::get_if<RoomParameter>(&step.parameter);
        REQUIRE(room != nullptr);
        if (room->room == fx2.a) {
          sawMoveToA = true;
        }
      }
    }
    REQUIRE(sawMoveToA);

    // The flight executes (kMove — the shipped chain): the threat walks
    // B → A; the arrival stamp is consumed a turn later (the executor's
    // cadence), the plan completes, and the done-judgement ends the
    // objective — so the loop runs to the objective's end, not merely to
    // the arrival.
    for (int i = 0; i < 30 &&
                  world2.objectives().find(world2, retreatId) != nullptr;
         ++i) {
      REQUIRE(fx2.harness.runSteps(1) == Status::kOk);
      world2.events().resolve(world2);
    }
    REQUIRE(world2.objectives().find(world2, retreatId) == nullptr);
    REQUIRE(fx2.roomOf(threat2) == fx2.a);
    bool sawRetreatCompleted = false;
    for (const ObjectiveCompleted &event :
         fx2.recorder().ofType<ObjectiveCompleted>()) {
      if (event.objective == retreatId) {
        sawRetreatCompleted = true;
      }
    }
    REQUIRE(sawRetreatCompleted);
    // No attack re-fired (the belief is in C; the victim took only the
    // first hit — a second swing would land at 70).
    REQUIRE(fx2.healthOf(victim2) == 100 - kDamage);
    REQUIRE(fx2.recorder().ofType<AttackResolved>().empty());
  }
}

// ---------------------------------------------------------------------------
// SIM-104: the hit-and-run composes — the sustained-attack flow's
// post-swing shape, driven phase by phase (the handler-level pattern:
// each pin is the traced decision at a fixed world state, not a race
// against the canonical turn's cadence).
//
// The shape the retune buys: the attack resolves (the retreatFrom
// record set) → the set holds attack-held-PRIMARY (T0's promotion's
// incumbent) + the newly committed retreat (a SECONDARY) → the T1
// selection: retreat-held-SECONDARY (0.755: priority 1.0, row
// {1.0, 0.9, 0.7}, commitment 0.5) vs attack-held-PRIMARY (0.668875
// post-swing: priority 0.9, row {0.8, 0.6, 0.5}, commitment 1.0, the
// exerting effort raw damped by the attacker's fatigue-3 strain) —
// 0.755 > 0.668875 + 0.05, so the retreat PROMOTES (kPromoteHeld) and
// the threat WITHDRAWS. The record is consumed at the retreat's commit
// (the ObjectiveStarted delivery). The test FAILS against the
// pre-SIM-104 table (attack 0.8 / retreat 0.9 / row {0.3, 0.1, 0.1}:
// the T1 comparison is 0.405 vs 0.638875 + 0.05 — a silent retain, the
// oscillation SIM-104 fixed; the T0 pass retains there too, 0.59 vs
// 0.55 + 0.05).
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: SIM-104's hit-and-run — the attack resolves, "
          "then the retuned selection commits the withdrawal",
          "[threat-attacks]") {
  RetreatWorld fx(kAttackSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
  const ThreatId threat = fx.spawnThreatAt(def, fx.b, {14.0f, 5.0f});
  const CharacterId victim = fx.spawnCharacterAt(fx.b, {16.0f, 5.0f});
  seedBelief(world, EntityId(threat), EntityId(victim), fx.b, {16.0f, 5.0f});

  // --- T0's generation: pursuit (0.7) takes the primary slot, attack
  // (0.9) the secondary — dispatch order + primary-first fill.
  generateThreatObjectives(world);
  world.events().resolve(world);
  const ObjectiveEntry *attack0 =
      findHeld(world, threat, ObjectiveType::kAttack);
  REQUIRE(attack0 != nullptr);
  REQUIRE(bitsEqual(attack0->priority, 0.9f));
  const ObjectiveId attackId = attack0->instance.id;

  // --- T0's selection (the Case-1 fix, the same arithmetic): the
  // attack-held-SECONDARY 0.62 beats the pursuit-held-PRIMARY 0.55 by
  // more than the margin — kPromoteHeld; the attack becomes the
  // incumbent. (Pre-retune: 0.59 ≤ 0.60 — the silent retain.)
  const SelectionDiagnostics t0 =
      runDecisionSelectionTraced(world, AgentId(threat));
  world.events().resolve(world);
  REQUIRE(t0.decision.reason == SelectionReason::kPromoteHeld);
  REQUIRE(t0.decision.winner == attackId);

  // --- The attack resolves (the hand-built plan on the committed
  // objective — the resolution the canonical turn composes): the damage
  // lands and the retreatFrom record is set at the resolution (the
  // executor's write — the debt the withdrawal owes).
  engageAttackPlan(world, attackId, AgentId(threat), EntityId(victim));
  execNow(fx.harness);
  execTurn(fx.harness);
  REQUIRE(fx.recorder().ofType<AttackResolved>().size() == 1u);
  REQUIRE(fx.healthOf(victim) == 100 - kDamage);
  const ThreatState *state = findThreat(world, threat);
  REQUIRE(state != nullptr);
  REQUIRE(state->retreatFrom == EntityId(victim)); // The debt: owed.

  // --- T1's generation: the attack is still held (its done-judgement
  // is the reconcile phase's, not the sweep's — the dedup holds), so
  // ONLY the retreat (the record present, canRetreat) commits — into a
  // secondary slot. The commit's ObjectiveStarted delivery consumes the
  // record at the commit (the commit-side consumption).
  generateThreatObjectives(world);
  world.events().resolve(world);
  const ObjectiveEntry *retreat1 =
      findHeld(world, threat, ObjectiveType::kRetreat);
  REQUIRE(retreat1 != nullptr);
  REQUIRE(bitsEqual(retreat1->priority, 1.0f));
  const ObjectiveId retreatId = retreat1->instance.id;
  state = findThreat(world, threat);
  REQUIRE(state != nullptr);
  REQUIRE_FALSE(state->retreatFrom.valid()); // Consumed at the commit.

  // --- T1's selection — THE PIN: retreat-held-SECONDARY (0.755) vs
  // attack-held-PRIMARY, margin 0.05. 0.755 > 0.72: the retreat
  // PROMOTES (kPromoteHeld) — the threat withdraws instead of
  // re-attacking. (Pre-retune: 0.405 vs 0.638875 + 0.05 — the silent
  // retain, the oscillation.) The weaker "retreat beats fresh attack"
  // comparison (0.705 vs 0.57) would pass under the old table's shape
  // too — this is the post-swing shape that genuinely pins the retune.
  //
  // The incumbent's total is 0.668875, not a fresh 0.67: the attacker
  // just paid the attack's exertion (fatigue 3 — strain 3/100), and the
  // condition seam (SIM-037, direction-corrected by SIM-069) damps the
  // EXERTING type's effort raw by (1 − strain × 0.75) = 0.9775:
  // 0.27 + 0.16 + 0.09 + 0.5×0.9775×0.10 + 0.10 = 0.668875. kRetreat
  // is not exerting — its 0.755 rides undamped. The margin comparison
  // is unaffected: 0.755 > 0.668875 + 0.05.
  const SelectionDiagnostics t1 =
      runDecisionSelectionTraced(world, AgentId(threat));
  world.events().resolve(world);
  REQUIRE(t1.decision.reason == SelectionReason::kPromoteHeld);
  REQUIRE(t1.decision.winner == retreatId);
  REQUIRE(std::fabs(t1.decision.incumbentTotal - 0.668875f) < 1e-6f);
  REQUIRE(std::fabs(t1.decision.challengerTotal - 0.755f) < 1e-6f);
  REQUIRE(t1.decision.challengerTotal >
          t1.decision.incumbentTotal + t1.decision.margin);
  // The committed objective IS the retreat: the primary slot now holds
  // the kRetreat (the withdrawal committed).
  const ObjectiveSet *set =
      world.objectives().findSet(world, AgentId(threat));
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  REQUIRE(set->primary->instance.id == retreatId);
  REQUIRE(set->primary->instance.definition.type == ObjectiveType::kRetreat);

  // --- The flight runs to arrival (the mechanism composes): the
  // retreat plans kMove B→A (the destination policy: the lowest-RoomId
  // nav-adjacent room of B that is not the believed room — {A, C}, the
  // believed room B among neither → A), the threat walks, the objective
  // completes. The victim took exactly ONE hit — attack, then withdraw.
  fx.recorder().clear();
  for (int i = 0; i < 30 &&
                world.objectives().find(world, retreatId) != nullptr;
       ++i) {
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    world.events().resolve(world);
  }
  REQUIRE(world.objectives().find(world, retreatId) == nullptr);
  REQUIRE(fx.roomOf(threat) == fx.a);
  bool sawRetreatCompleted = false;
  for (const ObjectiveCompleted &event :
       fx.recorder().ofType<ObjectiveCompleted>()) {
    if (event.objective == retreatId) {
      sawRetreatCompleted = true;
    }
  }
  REQUIRE(sawRetreatCompleted);
  REQUIRE(fx.healthOf(victim) == 100 - kDamage); // One hit only.
  REQUIRE(fx.recorder().ofType<AttackResolved>().empty());
}

// ---------------------------------------------------------------------------
// Case 9 (§5.9): the scoring-table consistency — the kAttack/kRetreat
// rows finite and in range (the compile guard) with their actual values
// and the weight sum pinned (the scoring-suite pattern).
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: the scoring rows — the attack/retreat values "
          "and the weight sum",
          "[threat-attacks]") {
  // The guard (the compile-time half already asserts it; the runtime
  // re-pin documents the contract).
  REQUIRE(kEvaluationTermsValuesValid(kDefaultEvaluationTerms));

  // The kAttack row: {benefit, risk, effort} = {0.8, 0.6, 0.5} — the
  // header table's placeholders, pinned bit-exactly from the test side.
  const PerTypeTerms &attack =
      kDefaultEvaluationTerms.byType[static_cast<std::size_t>(
          ObjectiveType::kAttack)];
  REQUIRE(bitsEqual(attack.benefit, 0.8f));
  REQUIRE(bitsEqual(attack.risk, 0.6f));
  REQUIRE(bitsEqual(attack.effort, 0.5f));

  // The kRetreat row: {1.0, 0.9, 0.7} — SIM-104's retune: under attack,
  // withdrawal is the top-stakes, top-value goal (every factor adds
  // positively, so a safe-and-cheap row would score below the attack it
  // must displace). SIM-063 tunes.
  const PerTypeTerms &retreat =
      kDefaultEvaluationTerms.byType[static_cast<std::size_t>(
          ObjectiveType::kRetreat)];
  REQUIRE(bitsEqual(retreat.benefit, 1.0f));
  REQUIRE(bitsEqual(retreat.risk, 0.9f));
  REQUIRE(bitsEqual(retreat.effort, 0.7f));

  // The rows are in range (the guard subsumes finiteness) — re-pinned
  // per row for the failure report's clarity.
  for (const PerTypeTerms *row : {&attack, &retreat}) {
    REQUIRE(row->benefit >= 0.0f);
    REQUIRE(row->benefit <= 1.0f);
    REQUIRE(row->risk >= 0.0f);
    REQUIRE(row->risk <= 1.0f);
    REQUIRE(row->effort >= 0.0f);
    REQUIRE(row->effort <= 1.0f);
  }

  // The weight sum: within the guard's tolerance, and pinned to the
  // evaluated value (the scoring-suite pattern — decimal weights meet
  // binary floats).
  REQUIRE(kTermsWeightSum(kDefaultEvaluationTerms) >= 1.0f - 1e-5f);
  REQUIRE(kTermsWeightSum(kDefaultEvaluationTerms) <= 1.0f + 1e-5f);
  float expectedSum = 0.0f;
  for (float weight : {0.30f, 0.15f, 0.20f, 0.15f, 0.10f, 0.10f}) {
    expectedSum += weight;
  }
  REQUIRE(bitsEqual(kTermsWeightSum(kDefaultEvaluationTerms), expectedSum));

  // The membership tables: kAttack exerts (the strike strains); neither
  // new type is social (the one coordination goal stays kFollow).
  REQUIRE(kExertingObjectiveTypes[static_cast<std::size_t>(
      ObjectiveType::kAttack)]);
  REQUIRE_FALSE(kExertingObjectiveTypes[static_cast<std::size_t>(
      ObjectiveType::kRetreat)]);
  REQUIRE_FALSE(kSocialObjectiveTypes[static_cast<std::size_t>(
      ObjectiveType::kAttack)]);
  REQUIRE_FALSE(kSocialObjectiveTypes[static_cast<std::size_t>(
      ObjectiveType::kRetreat)]);
}

// ---------------------------------------------------------------------------
// Case 10 (§5.10): the event catalog — AttackResolved's three places
// (the variant + the trait — the compile pin); the digest includes it;
// the stream-order pin (the resolution's writes → AttackResolved →
// ActionCompleted).
// ---------------------------------------------------------------------------

/// The variant index of \c T within AnyEvent (kVariantSize when absent —
/// the compile pin's fail-closed sentinel).
template <typename T, std::size_t... I>
constexpr std::size_t variantIndexOf(std::index_sequence<I...>) {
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
constexpr std::size_t kVariantIndex = variantIndexOf<T>(
    std::make_index_sequence<std::variant_size_v<AnyEvent>>{});

TEST_CASE("Threat attacks: the event catalog — AttackResolved in the "
          "variant, the digest and the stream order",
          "[threat-attacks]") {
  // The three places (the compile pin): the payload struct (this file
  // names it), the AnyEvent variant, the trait specialisation.
  static_assert(kIsAnyEventAlternative<AttackResolved>,
                "AttackResolved must carry the trait specialisation (the "
                "fail-closed catalog fold)");
  static_assert(kVariantIndex<AttackResolved> <
                    std::variant_size_v<AnyEvent>,
                "AttackResolved must be an AnyEvent alternative");
  static_assert(std::variant_size_v<AnyEvent> == 32,
                "the catalog grew 31 → 32 with RequestProposed (SIM-047)");

  // The stream order (the D2 composition): the resolution's writes
  // (the condition, the producers) precede AttackResolved, which
  // precedes ActionCompleted (the door precedent — the world change
  // precedes the completion).
  AttackWorld fx(kAttackSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
  const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
  const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
  seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
             {4.0f, 5.0f});
  fx.recorder().clear();

  const ObjectiveId obj = insertAttackObjective(
      world, AgentId(threat), EntityId(victim),
      ObjectivePersistence::kTransient);
  engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
  execNow(fx.harness);
  execTurn(fx.harness);

  // The entry indices (the delivery order — the bus is event-major, so
  // delivery order IS publication order).
  long idxHealth = -1;
  long idxPsych = -1;
  long idxAttack = -1;
  long idxCompleted = -1;
  std::size_t index = 0;
  for (const EventRecorder::Entry &entry : fx.recorder().entries()) {
    const AnyEvent &event = entry.event;
    if (const auto *p = std::get_if<PhysicalConditionChanged>(&event)) {
      if (p->agent == EntityId(victim) &&
          p->dimension == PhysicalDimension::kHealth) {
        idxHealth = static_cast<long>(index);
      }
    } else if (const auto *p = std::get_if<PsychologyChanged>(&event)) {
      if (p->agent == EntityId(victim)) {
        idxPsych = static_cast<long>(index);
      }
    } else if (std::holds_alternative<AttackResolved>(event)) {
      idxAttack = static_cast<long>(index);
    } else if (const auto *p = std::get_if<ActionCompleted>(&event)) {
      if (p->actor == AgentId(threat)) {
        idxCompleted = static_cast<long>(index);
      }
    }
    ++index;
  }
  REQUIRE(idxHealth >= 0);
  REQUIRE(idxPsych >= 0); // The fear producer fired (the hit's signal).
  REQUIRE(idxAttack >= 0);
  REQUIRE(idxCompleted >= 0);
  // The D2 order: writes → producers → AttackResolved → ActionCompleted.
  REQUIRE(idxHealth < idxPsych);
  REQUIRE(idxPsych < idxAttack);
  REQUIRE(idxAttack < idxCompleted);

  // The digest includes it: the variant-index digest of the run's stream
  // carries AttackResolved's catalog position.
  std::vector<std::size_t> digest;
  for (const EventRecorder::Entry &entry : fx.recorder().entries()) {
    digest.push_back(entry.event.index());
  }
  REQUIRE(digest.size() > 0u);
  bool sawAttackInDigest = false;
  for (const std::size_t index : digest) {
    if (index == kVariantIndex<AttackResolved>) {
      sawAttackInDigest = true;
    }
  }
  REQUIRE(sawAttackInDigest);
}

// ---------------------------------------------------------------------------
// Case 11 (§5.11): the character-chain regression — the additions are
// additive (the vocabulary grows; character behaviour does not change —
// the full suite's green is the global form; the compact pin: the
// character's order-driven chain runs untouched beside a live threat's
// attack) and the diagnostics store records CHARACTERS ONLY (unchanged —
// a threat runs the chain unrecorded).
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: the character chain runs untouched beside the "
          "attack — diagnostics record characters only",
          "[threat-attacks]") {
  // The additive vocabulary (the counts grew with SIM-044; the
  // character surface did not).
  static_assert(kActionKindCount == 9, "+kAttack; +kHide, +kSearch (SIM-045)");
  static_assert(kObjectiveTypeCount == 9,
                "+kAttack, +kRetreat; +kHide, +kSearchArea (SIM-045)");
  static_assert(kPredicateKindCount == 10,
                "+kSameRoomAs, +kAttacked; +kHidden, +kSearched (SIM-045)");
  static_assert(kGenerationRuleCount == 9,
                "+kAttackTarget, +kRetreatTarget; +kSearchHidden, +kHideSelf "
                "(SIM-045)");

  AttackWorld fx(kAttackSeed);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
  const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
  const CharacterId victim = fx.spawnCharacterAt(fx.west, {7.0f, 5.0f});
  fx.recorder().clear();

  // The character's own order: walk to the east room (the order-driven
  // chain — the character-side surface, exercised beside a live threat).
  REQUIRE(interpretOrder(world, victim, MoveToRoom{fx.east}) ==
          OrderResult::kOk);
  fx.recorder().clear();

  // The canonical turn runs both chains: the threat's attack resolves
  // (the victim still in the west room — the attack's range) and the
  // character walks on, unaffected.
  REQUIRE(fx.stepUntilAttack(40));
  for (std::size_t i = 0; i < 60 && fx.roomOf(victim) != fx.east; ++i) {
    fx.harness.runSteps(1);
  }
  world.events().resolve(world);

  // The attack landed (the threat's chain).
  const std::vector<AttackResolved> attacks =
      fx.recorder().ofType<AttackResolved>();
  REQUIRE(!attacks.empty());
  REQUIRE(attacks[0].attacker == AgentId(threat));
  REQUIRE(attacks[0].hit);
  // The character's chain ran on: it arrived at the east room.
  REQUIRE(fx.roomOf(victim) == fx.east);

  // The diagnostics store records CHARACTERS ONLY (the SIM-043 kind
  // guard, unchanged): the character's chain left records; the threat's
  // raw token, forced into a CharacterId, has NONE.
  REQUIRE(world.diagnostics().latest(CharacterId(victim)) != nullptr);
  REQUIRE(world.diagnostics().latest(CharacterId(threat.raw())) == nullptr);
}

// ---------------------------------------------------------------------------
// Case 12 (§5.12): destroy integrity — destroying the target mid-swing:
// the completion-time re-check fails closed (kTargetUnavailable);
// destroying the attacker mid-swing: the record sweeps
// (sweepDeadRecords), the holdings go invisible, the plan orphans are
// reclaimed (the SIM-043 §5.11 pattern, threat-side).
// ---------------------------------------------------------------------------

TEST_CASE("Threat attacks: destroy integrity — the victim's death fails "
          "the swing; the attacker's death sweeps the record",
          "[threat-attacks]") {
  // Block (a) — the target destroyed mid-swing: the completion-time
  // re-check finds no live agent → kTargetUnavailable; the belief drops
  // (the knowledge layer's registry-integrity handler); no resolution.
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u);

    // The victim dies mid-swing.
    REQUIRE(world.entities().destroy(EntityId(victim)) == Status::kOk);
    world.events().resolve(world);
    REQUIRE(findKnownEntity(world, threat, victim) == nullptr); // Belief gone.
    fx.recorder().clear();
    execTurn(fx.harness);

    const std::vector<ActionFailed> failures =
        fx.recorder().ofType<ActionFailed>();
    REQUIRE(failures.size() == 1u);
    REQUIRE(failures[0].reason == ActionFailureReason::kTargetUnavailable);
    REQUIRE(fx.recorder().ofType<AttackResolved>().empty());
    // The failed step applies no exertion (the failed/interrupted steps
    // apply nothing).
    REQUIRE(fx.fatigueOf(threat) == 0);
  }

  // Block (b) — the attacker destroyed mid-swing: the record sweeps
  // through the reasoned path (ActionInterrupted, the dead agent's id as
  // data); the holdings and the plan go invisible (the dead-owner
  // filter); nothing dangles and the systems run on.
  {
    AttackWorld fx(kAttackSeed);
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    const AgentDefinitionId def = fx.addAttackerDef(kDamage, 1.0f);
    const ThreatId threat = fx.spawnThreatAt(def, fx.west, {2.0f, 2.0f});
    const CharacterId victim = fx.spawnCharacterAt(fx.west, {4.0f, 5.0f});
    seedBelief(world, EntityId(threat), EntityId(victim), fx.west,
               {4.0f, 5.0f});
    fx.recorder().clear();

    const ObjectiveId obj = insertAttackObjective(
        world, AgentId(threat), EntityId(victim),
        ObjectivePersistence::kTransient);
    engageAttackPlan(world, obj, AgentId(threat), EntityId(victim));
    execNow(fx.harness);
    REQUIRE(fx.recorder().ofType<ActionStarted>().size() == 1u);
    REQUIRE(world.executions().find(world, threat) != nullptr); // In flight.

    // The attacker dies mid-swing.
    REQUIRE(world.entities().destroy(EntityId(threat)) == Status::kOk);
    world.events().resolve(world);
    fx.recorder().clear();

    // The sweep: the reasoned path (ActionInterrupted, never silent).
    updateActions(world);
    world.events().resolve(world);
    REQUIRE(world.executions().find(world, threat) == nullptr); // Swept.
    bool sawInterrupted = false;
    for (const ActionInterrupted &event :
         fx.recorder().ofType<ActionInterrupted>()) {
      if (event.actor == AgentId(threat)) {
        sawInterrupted = true;
        REQUIRE(event.reason == ActionInterruptReason::kObjectiveEnded);
      }
    }
    REQUIRE(sawInterrupted);
    // The holdings and the plan are invisible (the dead-owner filter).
    REQUIRE(world.objectives().findSet(world, AgentId(threat)) == nullptr);
    REQUIRE(world.plans().find(world, obj) == nullptr);
    // Nothing crashes, nothing dangles: the systems run on without the
    // threat (the victim untouched — no record ever landed).
    generateThreatObjectives(world);
    updateActions(world);
    world.events().resolve(world);
    REQUIRE(fx.healthOf(victim) == 100);
    REQUIRE(fx.recorder().ofType<AttackResolved>().empty());
  }
}