// The scenario runner: build the world, run it, evaluate the outcomes (SIM-038).

#include "scenario_runner.hpp"

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/personality.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/threat.hpp"
#include "barricade/world/world_state.hpp"

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/editor_file.hpp"
#include "barricade_editor/rebuild.hpp"

#include "event_format.hpp"
#include "support/sim_harness.hpp"

#include <array>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace barricade::scenario {
namespace {

using test::SimHarness;

/// Map a scenario objective kind onto the engine's objective type.
ObjectiveType engineType(ObjectiveKind kind) {
  switch (kind) {
    case ObjectiveKind::kMoveToLocation:
      return ObjectiveType::kMoveToLocation;
    case ObjectiveKind::kFollow:
      return ObjectiveType::kFollow;
    case ObjectiveKind::kStay:
      return ObjectiveType::kStay;
    case ObjectiveKind::kInvestigate:
      return ObjectiveType::kInvestigate;
    case ObjectiveKind::kHide:
      return ObjectiveType::kHide;
  }
  return ObjectiveType::kMoveToLocation;
}

/// Map a format objective-type name onto the engine's ObjectiveType (SIM-105:
/// the priority-scale vocabulary). \c ObjectiveType::kCount is the sentinel
/// for a name the table does not know — the loader refuses unknown scale keys,
/// so this is defense against a hand-built document, and an unknown name keeps
/// the neutral scale (the loader is the gate).
ObjectiveType objectiveTypeByName(const std::string &name) {
  if (name == "moveToLocation") return ObjectiveType::kMoveToLocation;
  if (name == "follow") return ObjectiveType::kFollow;
  if (name == "stay") return ObjectiveType::kStay;
  if (name == "investigate") return ObjectiveType::kInvestigate;
  if (name == "avoidArea") return ObjectiveType::kAvoidArea;
  if (name == "attack") return ObjectiveType::kAttack;
  if (name == "retreat") return ObjectiveType::kRetreat;
  if (name == "hide") return ObjectiveType::kHide;
  if (name == "searchArea") return ObjectiveType::kSearchArea;
  return ObjectiveType::kCount;
}

/// The trace name for an engine objective type (SIM-109). The trace's
/// objective table is keyed by authored labels; a generated (threat)
/// objective would otherwise print as a bare "#<id>". This maps the type
/// onto the scenario vocabulary so the trace reads, e.g.,
/// "watchman-1:investigate" — the sound mechanic made visible.
const char *objectiveTypeTraceName(ObjectiveType type) {
  switch (type) {
    case ObjectiveType::kMoveToLocation: return "moveToLocation";
    case ObjectiveType::kFollow: return "follow";
    case ObjectiveType::kStay: return "stay";
    case ObjectiveType::kInvestigate: return "investigate";
    case ObjectiveType::kAvoidArea: return "avoidArea";
    case ObjectiveType::kAttack: return "attack";
    case ObjectiveType::kRetreat: return "retreat";
    case ObjectiveType::kHide: return "hide";
    case ObjectiveType::kSearchArea: return "searchArea";
    case ObjectiveType::kCount: break;
  }
  return "objective";
}

}  // namespace

RunResult runScenario(const ScenarioDocument &document, bool trace) {
  RunResult result;

  // -- 1. Load and rebuild the referenced blueprint. -----------------------
  editor::EditBuffer buffer;
  const editor::FileLoadResult load = editor::loadBlueprintFile(document.blueprintPath, buffer);
  if (!load.ok) {
    for (const std::string &error : load.errors) {
      result.errors.push_back("blueprint: " + error);
    }
    return result;
  }
  const editor::RebuildReport report = editor::rebuildBlueprint(buffer);
  if (!report.clean()) {
    // A rebuild that skipped rooms would leave the world incomplete; the
    // scenario's room references could then silently miss. Fail loudly.
    for (const std::string &message : report.messages) {
      result.errors.push_back("blueprint rebuild: " + message);
    }
    return result;
  }

  // -- 2. Build the world from the blueprint. ------------------------------
  SimHarness harness(document.seed);
  WorldState &world = harness.world();

  // Replay the rebuilt blueprint into the world, keeping the mapping from the
  // report's room ids (which line up with the buffer's room order) to the ids
  // the world handed out.
  std::map<RoomId, RoomId> reportToWorld;
  for (const auto &entry : report.blueprint.rooms()) {
    RoomId issued;
    if (ok(world.blueprint().addRoom(entry.second, issued))) {
      reportToWorld.emplace(entry.first, issued);
    }
  }
  for (const DoorDefinition &door : report.blueprint.doors()) {
    const auto it = reportToWorld.find(door.room);
    if (it == reportToWorld.end()) {
      continue;
    }
    world.blueprint().addDoor(it->second, door.edgeIndex, door.t, door.width);
  }
  world.environment().compile(world.blueprint());

  // -- 3. Resolve room names to world room ids. ----------------------------
  // Room names live only in the editor buffer (the engine's RoomDefinition has
  // no name), so this is the one place a scenario's room label is bound to an
  // id.
  std::map<std::string, RoomId> roomByName;
  for (std::size_t i = 0; i < buffer.rooms().size(); ++i) {
    const auto it = reportToWorld.find(report.roomIds[i]);
    if (it == reportToWorld.end()) {
      continue;
    }
    const std::string &name = buffer.rooms()[i].name;
    if (roomByName.count(name) != 0) {
      result.errors.push_back("blueprint: duplicate room name \"" + name + "\"");
      continue;
    }
    roomByName[name] = it->second;
  }

  // -- 4. Install the canonical systems. -----------------------------------
  installKnowledge(world);
  installActionExecutor(world);
  installDecisionLoop(world);
  // The detection→fear producer (SIM-107): the same one-world-level-
  // subscriber design as the installs above, before the first resolve —
  // a scenario world's ThreatDetected events then feed the spotted
  // character's fear through accumulateFear at the ruled magnitude.
  installFearProducers(world);
  installSimulationSystems(harness.scheduler());

  // -- 5. Register one character definition per authored type. -------------
  std::map<std::string, AgentDefinitionId> characterDefs;
  for (const CharacterType &character : document.characters) {
    const std::array<AttributeValue, kAttributeCount> attributeValues = {
        static_cast<AttributeValue>(character.attributes.bravery),
        static_cast<AttributeValue>(character.attributes.intelligence),
        static_cast<AttributeValue>(character.attributes.awareness),
        static_cast<AttributeValue>(character.attributes.strength),
        static_cast<AttributeValue>(character.attributes.agility),
        static_cast<AttributeValue>(character.attributes.stealth),
        static_cast<AttributeValue>(character.attributes.leadership)};
    const auto attributeSet = AttributeSet::tryCreate(attributeValues);
    if (!attributeSet.has_value()) {
      result.errors.push_back("character \"" + character.name + "\": invalid attribute set");
      continue;
    }
    const std::array<PersonalityTendency, kPersonalityTraitCount> personalityValues = {
        static_cast<PersonalityTendency>(character.personality.riskPreference),
        static_cast<PersonalityTendency>(character.personality.sociability),
        static_cast<PersonalityTendency>(character.personality.caution),
        static_cast<PersonalityTendency>(character.personality.emotionalStability)};
    const auto personality = PersonalityDefinition::tryCreate(personalityValues);
    if (!personality.has_value()) {
      result.errors.push_back("character \"" + character.name + "\": invalid personality");
      continue;
    }
    AgentDefinitionId definitionId;
    const CharacterDefinition definition{character.name,
                                         CharacterProperties{*attributeSet, *personality}};
    if (!ok(world.catalog().add<CharacterDefinition>(definition, definitionId))) {
      result.errors.push_back("character \"" + character.name + "\": definition registration failed");
      continue;
    }
    characterDefs[character.name] = definitionId;
  }

  // -- 5b. Register one threat definition per authored type (SIM-105). ------
  // The threat analogue of step 5: the scenario's threats[] becomes the
  // catalog's ThreatDefinition variant, spawnThreat validates against.
  std::map<std::string, AgentDefinitionId> threatDefs;
  for (const ThreatType &threat : document.threats) {
    const std::array<AttributeValue, kAttributeCount> attributeValues = {
        static_cast<AttributeValue>(threat.attributes.bravery),
        static_cast<AttributeValue>(threat.attributes.intelligence),
        static_cast<AttributeValue>(threat.attributes.awareness),
        static_cast<AttributeValue>(threat.attributes.strength),
        static_cast<AttributeValue>(threat.attributes.agility),
        static_cast<AttributeValue>(threat.attributes.stealth),
        static_cast<AttributeValue>(threat.attributes.leadership)};
    const auto attributeSet = AttributeSet::tryCreate(attributeValues);
    if (!attributeSet.has_value()) {
      result.errors.push_back("threat \"" + threat.name + "\": invalid attribute set");
      continue;
    }
    ThreatProperties properties;
    properties.attributes = *attributeSet;
    // Qualified: inside barricade::scenario the document's type-pool structs
    // (scenario::ThreatCapabilities / scenario::ThreatSenses) shadow the
    // engine's same-named structs.
    properties.capabilities = barricade::ThreatCapabilities{
        threat.capabilities.canAttack, threat.capabilities.canHide,
        threat.capabilities.canRetreat, threat.capabilities.canSearch,
        threat.capabilities.canGuard};
    properties.senses = barricade::ThreatSenses{
        threat.senses.vision, static_cast<float>(threat.senses.visionRange),
        threat.senses.hearing, static_cast<float>(threat.senses.hearingRange)};
    // Priority scales: the neutral factory first, then the authored entries
    // overwrite their slots. The loader guarantees the key set; an unknown
    // name on a hand-built document keeps the neutral slot (above).
    for (const auto &entry : threat.priorityScales) {
      const ObjectiveType type = objectiveTypeByName(entry.first);
      if (type != ObjectiveType::kCount) {
        properties.objectives.priorityScale[static_cast<std::size_t>(type)] =
            static_cast<float>(entry.second);
      }
    }
    properties.attack = ThreatAttackProperties{
        static_cast<ConditionValue>(threat.attack.damage),
        static_cast<float>(threat.attack.accuracy)};
    AgentDefinitionId definitionId;
    const ThreatDefinition definition{threat.name, properties};
    if (!ok(world.catalog().add<ThreatDefinition>(definition, definitionId))) {
      result.errors.push_back("threat \"" + threat.name + "\": definition registration failed");
      continue;
    }
    threatDefs[threat.name] = definitionId;
  }

  // -- 6. Spawn every instance and seed its state. -------------------------
  // The bindings (spawned agent + label→id per instance) are the evaluator's
  // evidence; they run parallel to document.instances (SIM-088). Since
  // SIM-105 an instance is a threat as much as a character: the kind branches
  // on which type-pool key the instance names, and the binding carries the
  // agent-domain token (the kind-specific character token rides alongside for
  // the diagnostics-keyed surfaces).
  std::vector<InstanceBindings> bindings(document.instances.size());
  std::map<std::string, AgentId> agentByInstance;

  for (std::size_t i = 0; i < document.instances.size(); ++i) {
    const Instance &instance = document.instances[i];
    // The loader enforces exactly-one; a hand-built document that breaks the
    // invariant is refused here, fail-closed.
    const bool isThreat = !instance.threat.empty();
    const bool isCharacter = !instance.character.empty();
    if (isThreat == isCharacter) {
      result.errors.push_back("instance \"" + instance.name +
                              "\": must name exactly one type — character XOR threat");
      continue;
    }
    const auto roomIt = roomByName.find(instance.room);
    if (roomIt == roomByName.end()) {
      result.errors.push_back(
          "instance \"" + instance.name + "\": unknown room \"" + instance.room + "\"");
      continue;
    }
    const Vec2 position(static_cast<float>(instance.x), static_cast<float>(instance.y));

    AgentId agent = invalidId<AgentId>();
    if (isThreat) {
      const auto definitionIt = threatDefs.find(instance.threat);
      if (definitionIt == threatDefs.end()) {
        result.errors.push_back(
            "instance \"" + instance.name + "\": unknown threat \"" + instance.threat + "\"");
        continue;
      }
      ThreatId threat;
      if (!ok(spawnThreat(world, definitionIt->second, roomIt->second, position, threat))) {
        result.errors.push_back("instance \"" + instance.name + "\": spawn failed");
        continue;
      }
      agent = threat;  // The ThreatId upcasts to AgentId.
    } else {
      const auto definitionIt = characterDefs.find(instance.character);
      if (definitionIt == characterDefs.end()) {
        result.errors.push_back(
            "instance \"" + instance.name + "\": unknown character \"" + instance.character + "\"");
        continue;
      }
      CharacterId character;
      if (!ok(spawnCharacter(world, definitionIt->second, roomIt->second, position, character))) {
        result.errors.push_back("instance \"" + instance.name + "\": spawn failed");
        continue;
      }
      bindings[i].character = character;
      agent = character;  // The CharacterId upcasts to AgentId.
    }
    bindings[i].agent = agent;
    agentByInstance[instance.name] = agent;

    // Seed the initial state. The only write paths are the delta appliers, so
    // each seeded value is applied as (target - current). An instance without
    // an authored state (optional for threats, SIM-105) keeps its spawn
    // defaults; the fear branch is character-only by its own guard — a threat
    // carries no PsychologyState (threat.hpp's spawn component set).
    if (instance.hasState && !isThreat) {
      if (const PsychologyState *psychology = findPsychologyState(world, bindings[i].character)) {
        const int delta = instance.state.fear - psychology->get(PsychologyDimension::kFear);
        if (delta != 0) {
          applyPsychologyDelta(world, bindings[i].character, PsychologyDimension::kFear, delta);
        }
      }
    }
    if (instance.hasState) {
      if (const PhysicalCondition *condition = findPhysicalCondition(world, agent)) {
        const int healthDelta = instance.state.health - condition->get(PhysicalDimension::kHealth);
        const int fatigueDelta = instance.state.fatigue - condition->get(PhysicalDimension::kFatigue);
        if (healthDelta != 0) {
          applyConditionDelta(world, agent, PhysicalDimension::kHealth, healthDelta);
        }
        if (fatigueDelta != 0) {
          applyConditionDelta(world, agent, PhysicalDimension::kFatigue, fatigueDelta);
        }
      }
    }
  }

  // -- 7. Insert the given objectives. -------------------------------------
  // Done after every spawn so a follow objective can name an instance that is
  // already in the world, whatever the declaration order. Since SIM-105 the
  // owner and the follow-target pool are both agent-domain: a character may
  // be given a threat to follow, and a threat may hold an authored objective.
  for (std::size_t i = 0; i < document.instances.size(); ++i) {
    const Instance &instance = document.instances[i];
    if (bindings[i].agent == invalidId<AgentId>()) {
      continue;  // Spawn failed; the error was already recorded.
    }
    for (const Objective &objective : instance.objectives) {
      ObjectiveTarget target;
      bool targetOk = true;
      switch (objective.target.kind) {
        case TargetKind::kRoom: {
          const auto roomIt = roomByName.find(objective.target.room);
          if (roomIt == roomByName.end()) {
            result.errors.push_back(
                "objective \"" + objective.label + "\": unknown target room \"" + objective.target.room + "\"");
            targetOk = false;
          } else {
            target = RoomTarget{roomIt->second};
          }
          break;
        }
        case TargetKind::kPoint:
          target = PointTarget{Vec2(static_cast<float>(objective.target.x),
                                    static_cast<float>(objective.target.y))};
          break;
        case TargetKind::kInstance: {
          const auto targetIt = agentByInstance.find(objective.target.instance);
          if (targetIt == agentByInstance.end()) {
            result.errors.push_back(
                "objective \"" + objective.label + "\": unknown follow target \"" +
                objective.target.instance + "\"");
            targetOk = false;
          } else {
            target = EntityTarget{targetIt->second};  // The AgentId upcasts to EntityId.
          }
          break;
        }
        case TargetKind::kNone:
          // stay and hide both author as "no target" (the format's kNone),
          // but the engine keeps one payload type per objective type —
          // the split rides the objective's own kind (SIM-108).
          target = objective.type == ObjectiveKind::kHide
                       ? ObjectiveTarget{HideTarget{}}
                       : ObjectiveTarget{StayTarget{}};
          break;
      }
      if (!targetOk) {
        continue;
      }

      ObjectiveDefinition definition;
      definition.type = engineType(objective.type);
      ObjectiveId objectiveId;
      const ObjectiveInsertResult inserted = world.objectives().insertObjective(
          world, bindings[i].agent, definition, target, ObjectiveSource::kPlayer,
          kPlayerOrderPriority, objectiveId);
      if (inserted != ObjectiveInsertResult::kInserted) {
        result.errors.push_back("objective \"" + objective.label + "\": insertion failed");
        continue;
      }
      bindings[i].objectives[objective.label] = objectiveId;
    }
  }

  // -- 8. Run, tracking which objective (if any) is committed each turn. ---
  // The per-turn sampling the "rejected" verdict needs is the shared
  // PrimaryTracker (SIM-088): sample after every step rather than once at the
  // end, because a committed objective that later completes clears the slot.
  // The --trace journal (SIM-046) rides the same loop: the recorder the
  // harness already keeps records every delivered event in delivery order,
  // so each turn's delta is exactly the events the step resolved. The
  // resolver tables invert the maps the build just produced — instance
  // names for agent tokens (one raw token space across the agent/character/
  // threat/entity id kinds, the upcast doctrine's identity), room names,
  // and instance:label for objective ids (ObjectiveSelected carries no
  // owner, so the label rides the instance name).
  trace::TraceNames traceNames;
  if (trace) {
    std::map<std::uint64_t, std::string> nameByAgent;
    for (const auto &[name, agent] : agentByInstance) {
      nameByAgent[agent.raw()] = name;
      traceNames.agents[agent.raw()] = name;
    }
    for (const auto &[name, room] : roomByName) {
      traceNames.rooms[room.raw()] = name;
    }
    for (std::size_t i = 0; i < bindings.size(); ++i) {
      const auto nameIt = nameByAgent.find(bindings[i].agent.raw());
      const std::string owner = nameIt != nameByAgent.end() ? nameIt->second : "?";
      for (const auto &[label, id] : bindings[i].objectives) {
        traceNames.objectives[id.raw()] = owner + ":" + label;
      }
    }
    std::cout << "# trace: scenario=\"" << document.name << "\" seed=" << document.seed
              << " turnLimit=" << document.turnLimit << "\n";
  }
  PrimaryTracker tracking(document.instances.size());
  for (int turn = 0; turn < document.turnLimit; ++turn) {
    const std::size_t mark = trace ? harness.recorder().entries().size() : 0;
    if (!ok(harness.step())) {
      result.errors.push_back("simulation step failed at turn " + std::to_string(turn));
      break;
    }
    if (trace) {
      // SIM-109: name generated (unauthored) objectives by type so the
      // trace shows what a threat actually committed — "watchman-1:
      // investigate" instead of a bare "#<id>". Authored labels already
      // in the table win; this only fills the gaps. Sampled after the
      // step, so an objective born this turn is named before its own
      // ObjectiveStarted line is formatted.
      for (std::size_t bi = 0; bi < bindings.size(); ++bi) {
        if (bindings[bi].agent == invalidId<AgentId>()) continue;
        std::string owner = "?";
        if (const auto nameIt = traceNames.agents.find(bindings[bi].agent.raw());
            nameIt != traceNames.agents.end()) {
          owner = nameIt->second;
        }
        const ObjectiveSet *set =
            world.objectives().findSet(world, bindings[bi].agent);
        if (set == nullptr) continue;
        auto fill = [&](const ObjectiveEntry &entry) {
          const auto raw = entry.instance.id.raw();
          if (traceNames.objectives.count(raw) != 0) return;
          traceNames.objectives[raw] =
              owner + ":" + objectiveTypeTraceName(entry.instance.definition.type);
        };
        if (set->primary.has_value()) fill(*set->primary);
        for (const auto &sec : set->secondaries)
          if (sec.has_value()) fill(*sec);
      }
      const auto &entries = harness.recorder().entries();
      auto it = entries.begin();
      std::advance(it, static_cast<std::ptrdiff_t>(mark));
      for (; it != entries.end(); ++it) {
        std::cout << "turn " << turn << " @" << it->when.time_since_epoch().count()
                  << " " << trace::formatEvent(it->event, traceNames) << "\n";
      }
    }
    tracking.observe(world, bindings);
  }

  // -- 9. Evaluate the assertions. -----------------------------------------
  // The verdict rules live in the shared evaluator (SIM-088), not here: the
  // runner supplies the evidence it collected while running.
  const std::vector<ObjectiveCompleted> completedEvents =
      harness.recorder().ofType<ObjectiveCompleted>();
  const std::vector<PlanFailed> planFailedEvents =
      harness.recorder().ofType<PlanFailed>();
  result.assertions = evaluateVerdicts(world, document, bindings,
                                       completedEvents, planFailedEvents, tracking);

  return result;
}

}  // namespace barricade::scenario
