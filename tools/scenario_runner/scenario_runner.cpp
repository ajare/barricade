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
#include "barricade/world/world_state.hpp"

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/editor_file.hpp"
#include "barricade_editor/rebuild.hpp"

#include "support/sim_harness.hpp"

#include <array>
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
  }
  return ObjectiveType::kMoveToLocation;
}

}  // namespace

RunResult runScenario(const ScenarioDocument &document) {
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

  // -- 6. Spawn every instance and seed its state. -------------------------
  // The bindings (spawned character + label→id per instance) are the
  // evaluator's evidence; they run parallel to document.instances (SIM-088).
  std::vector<InstanceBindings> bindings(document.instances.size());
  std::map<std::string, CharacterId> characterByInstance;

  for (std::size_t i = 0; i < document.instances.size(); ++i) {
    const Instance &instance = document.instances[i];
    const auto definitionIt = characterDefs.find(instance.character);
    if (definitionIt == characterDefs.end()) {
      result.errors.push_back(
          "instance \"" + instance.name + "\": unknown character \"" + instance.character + "\"");
      continue;
    }
    const auto roomIt = roomByName.find(instance.room);
    if (roomIt == roomByName.end()) {
      result.errors.push_back(
          "instance \"" + instance.name + "\": unknown room \"" + instance.room + "\"");
      continue;
    }
    CharacterId character;
    const Vec2 position(static_cast<float>(instance.x), static_cast<float>(instance.y));
    if (!ok(spawnCharacter(world, definitionIt->second, roomIt->second, position, character))) {
      result.errors.push_back("instance \"" + instance.name + "\": spawn failed");
      continue;
    }
    bindings[i].character = character;
    characterByInstance[instance.name] = character;

    // Seed the initial state. The only write paths are the delta appliers, so
    // each seeded value is applied as (target - current).
    if (const PsychologyState *psychology = findPsychologyState(world, character)) {
      const int delta = instance.state.fear - psychology->get(PsychologyDimension::kFear);
      if (delta != 0) {
        applyPsychologyDelta(world, character, PsychologyDimension::kFear, delta);
      }
    }
    if (const PhysicalCondition *condition = findPhysicalCondition(world, character)) {
      const int healthDelta = instance.state.health - condition->get(PhysicalDimension::kHealth);
      const int fatigueDelta = instance.state.fatigue - condition->get(PhysicalDimension::kFatigue);
      if (healthDelta != 0) {
        applyConditionDelta(world, character, PhysicalDimension::kHealth, healthDelta);
      }
      if (fatigueDelta != 0) {
        applyConditionDelta(world, character, PhysicalDimension::kFatigue, fatigueDelta);
      }
    }
  }

  // -- 7. Insert the given objectives. -------------------------------------
  // Done after every spawn so a follow objective can name an instance that is
  // already in the world, whatever the declaration order.
  for (std::size_t i = 0; i < document.instances.size(); ++i) {
    const Instance &instance = document.instances[i];
    if (bindings[i].character == invalidId<CharacterId>()) {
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
          const auto targetIt = characterByInstance.find(objective.target.instance);
          if (targetIt == characterByInstance.end()) {
            result.errors.push_back(
                "objective \"" + objective.label + "\": unknown follow target \"" +
                objective.target.instance + "\"");
            targetOk = false;
          } else {
            target = EntityTarget{targetIt->second};
          }
          break;
        }
        case TargetKind::kNone:
          target = StayTarget{};
          break;
      }
      if (!targetOk) {
        continue;
      }

      ObjectiveDefinition definition;
      definition.type = engineType(objective.type);
      ObjectiveId objectiveId;
      const ObjectiveInsertResult inserted = world.objectives().insertObjective(
          world, bindings[i].character, definition, target, ObjectiveSource::kPlayer,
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
  PrimaryTracker tracking(document.instances.size());
  for (int turn = 0; turn < document.turnLimit; ++turn) {
    if (!ok(harness.step())) {
      result.errors.push_back("simulation step failed at turn " + std::to_string(turn));
      break;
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
