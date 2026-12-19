// The scenario runner: build the world, run it, evaluate the outcomes (SIM-038).

#include "scenario_runner.hpp"

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/plan_manager.hpp"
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
#include <set>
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
  struct InstanceRuntime {
    CharacterId character = invalidId<CharacterId>();
    std::map<std::string, ObjectiveId> objectiveIds;  // label -> id
  };
  std::vector<InstanceRuntime> runtimes(document.instances.size());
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
    runtimes[i].character = character;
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
    if (runtimes[i].character == invalidId<CharacterId>()) {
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
          world, runtimes[i].character, definition, target, ObjectiveSource::kPlayer,
          kPlayerOrderPriority, objectiveId);
      if (inserted != ObjectiveInsertResult::kInserted) {
        result.errors.push_back("objective \"" + objective.label + "\": insertion failed");
        continue;
      }
      runtimes[i].objectiveIds[objective.label] = objectiveId;
    }
  }

  // -- 8. Run, tracking which objective (if any) is committed each turn. ---
  // A "rejected" outcome is only observable while it happens: a personal
  // objective that is committed and later completed clears the primary slot.
  // So we sample the committed set after every step rather than once at the
  // end.
  std::vector<std::set<ObjectiveId>> primarySeen(runtimes.size());
  std::vector<bool> internalSeen(runtimes.size(), false);
  for (int turn = 0; turn < document.turnLimit; ++turn) {
    if (!ok(harness.step())) {
      result.errors.push_back("simulation step failed at turn " + std::to_string(turn));
      break;
    }
    for (std::size_t i = 0; i < runtimes.size(); ++i) {
      if (runtimes[i].character == invalidId<CharacterId>()) {
        continue;
      }
      const ObjectiveSet *set = world.objectives().findSet(world, runtimes[i].character);
      if (set == nullptr || !set->primary.has_value()) {
        continue;
      }
      const ObjectiveInstance &primary = set->primary->instance;
      primarySeen[i].insert(primary.id);
      if (primary.source == ObjectiveSource::kInternal) {
        internalSeen[i] = true;
      }
    }
  }

  // -- 9. Evaluate the assertions. -----------------------------------------
  const std::vector<ObjectiveCompleted> completedEvents =
      harness.recorder().ofType<ObjectiveCompleted>();
  const std::vector<PlanFailed> planFailedEvents = harness.recorder().ofType<PlanFailed>();

  for (const Assertion &assertion : document.assertions) {
    AssertionResult verdict;
    verdict.instance = assertion.instance;
    verdict.objective = assertion.objective;
    verdict.expect = assertion.expect;

    std::size_t instanceIndex = document.instances.size();
    for (std::size_t i = 0; i < document.instances.size(); ++i) {
      if (document.instances[i].name == assertion.instance) {
        instanceIndex = i;
        break;
      }
    }
    ObjectiveId objectiveId = invalidId<ObjectiveId>();
    if (instanceIndex < runtimes.size()) {
      const auto it = runtimes[instanceIndex].objectiveIds.find(assertion.objective);
      if (it != runtimes[instanceIndex].objectiveIds.end()) {
        objectiveId = it->second;
      }
    }
    if (objectiveId == invalidId<ObjectiveId>()) {
      verdict.passed = false;
      verdict.detail = "objective not found";
      result.assertions.push_back(verdict);
      continue;
    }

    bool completed = false;
    for (const ObjectiveCompleted &event : completedEvents) {
      if (event.objective == objectiveId) {
        completed = true;
        break;
      }
    }
    bool planFailed = false;
    for (const PlanFailed &event : planFailedEvents) {
      if (event.objective == objectiveId) {
        planFailed = true;
        break;
      }
    }

    bool passed = false;
    switch (assertion.expect) {
      case Outcome::kCompleted:
        passed = completed;
        verdict.detail = completed ? "objective completed" : "objective was not completed";
        break;
      case Outcome::kPlanFailed:
        // A failed plan is re-plannable, so a later completion would make this
        // ambiguous; require a failure and no completion.
        passed = planFailed && !completed;
        verdict.detail = planFailed ? "plan failed" : "plan did not fail";
        break;
      case Outcome::kRejected: {
        const bool givenWasPrimary =
            instanceIndex < primarySeen.size() && primarySeen[instanceIndex].count(objectiveId) != 0;
        const bool internalWasPrimary = instanceIndex < internalSeen.size() && internalSeen[instanceIndex];
        passed = internalWasPrimary && !givenWasPrimary;
        if (passed) {
          verdict.detail = "a personal objective was committed instead";
        } else if (givenWasPrimary) {
          verdict.detail = "the given objective was committed";
        } else {
          verdict.detail = "no personal objective was ever committed";
        }
        break;
      }
      case Outcome::kNoPlan: {
        // The planner's no-plan verdict is not an event: a never-plannable
        // objective engages no plan, and failPlan records only against an
        // engaged one, so nothing is published there (SIM-026's deliberate
        // silence — the verdict is the finding, reported by the return value
        // and the why-log). It rides the decision diagnostics instead: the
        // reconciliation record carries the replan result. Scan the agent's
        // history for a row about THIS objective whose replan answered
        // kPlannerNoPlan. The ring is bounded, but the verdict repeats every
        // turn while the objective stays unplannable, so the recent window
        // carries it; a later completion voids the expectation, exactly as
        // for planFailed.
        bool noPlanSeen = false;
        const auto charIt = characterByInstance.find(assertion.instance);
        if (charIt != characterByInstance.end()) {
          for (const auto &ref : world.diagnostics().history(charIt->second)) {
            const DiagnosticRecord &rec = ref.get();
            if (rec.kind != DiagnosticKind::kPlanReconciliation ||
                !rec.plan.has_value()) {
              continue;
            }
            const PlanReconciliationRecord &row = *rec.plan;
            if (!row.primary.has_value() || *row.primary != objectiveId) {
              continue;
            }
            if (row.replan.has_value() &&
                *row.replan == PlanReplanResult::kPlannerNoPlan) {
              noPlanSeen = true;
              break;
            }
          }
        }
        passed = noPlanSeen && !completed;
        if (passed) {
          verdict.detail = "the planner's no-plan verdict was recorded";
        } else if (noPlanSeen) {
          verdict.detail = "a no-plan verdict occurred, but the objective completed";
        } else {
          verdict.detail = "no no-plan verdict was recorded";
        }
        break;
      }
    }
    verdict.passed = passed;
    result.assertions.push_back(verdict);
  }

  return result;
}

}  // namespace barricade::scenario