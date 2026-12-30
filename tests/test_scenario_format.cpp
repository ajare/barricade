// ---------------------------------------------------------------------------
// SIM-088: the scenario format's shared seams — document, loader, evaluator.
//
// The format lives in the core now, so these guards run in the hermetic
// default test build: no BARRICADE_BUILD_TOOLS, no editor_lib. Two surfaces
// are pinned here:
//
//   - the loader: the fail-closed vocabulary, branch by branch (every
//     rejection names its construct and lists the supported vocabulary —
//     the drift guard the blueprint fixtures established, extended to
//     scenarios), plus the shipped files themselves;
//   - the evaluator: the four verdict rules and their detail strings, which
//     are part of the format's contract (the runner prints them on every
//     run's verdict lines, so a reword is a behaviour change).
//
// The end-to-end parity guard remains the scenario_* CTest registrations,
// which run the runner binary over tests/scenarios/ (tools-gated by nature —
// the runner needs editor_lib to build a world).
// ---------------------------------------------------------------------------

#include "barricade/scenario/scenario_evaluator.hpp"
#include "barricade/scenario/scenario_loader.hpp"

#include "barricade/core/status.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"
#include "support/sim_harness.hpp"

#include <nlohmann/json.hpp>

#include <catch.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

using namespace barricade;
using namespace barricade::scenario;
using test::SimHarness;

namespace {

// ---------------------------------------------------------------------------
// Loader surface.
// ---------------------------------------------------------------------------

// The minimal valid document: every required field, neutral values. Every
// rejection case below is this document with exactly one position perturbed,
// so a failing case names the branch it guards.
const char *const kBaseScenario = R"JSON({
  "format": "barricade.scenario",
  "version": 1,
  "seed": 7,
  "run": { "turnLimit": 10 },
  "blueprint": { "file": "bp.json" },
  "characters": [
    {
      "name": "scout",
      "attributes": {
        "bravery": 50, "intelligence": 50, "awareness": 50, "strength": 50,
        "agility": 50, "stealth": 50, "leadership": 50
      },
      "personality": {
        "riskPreference": 0, "sociability": 0, "caution": 0, "emotionalStability": 0
      }
    }
  ],
  "instances": [
    {
      "name": "scout-1", "character": "scout", "room": "west",
      "position": [1.0, 2.0],
      "state": { "fear": 0, "health": 100, "fatigue": 0 },
      "objectives": [
        { "label": "go", "type": "moveToLocation", "target": { "room": "east" } }
      ]
    }
  ],
  "assertions": [
    { "check": "objectiveOutcome", "instance": "scout-1", "objective": "go",
      "expect": "completed" }
  ]
})JSON";

/// Perturb the base document one way, parse it, and require that one of the
/// rejection reasons contains \p needle (the loader accumulates every problem
/// it can still see, so the needle may ride alongside others).
void checkRejected(const std::function<void(nlohmann::json &)> &mutate,
                   const std::string &needle) {
  nlohmann::json document = nlohmann::json::parse(kBaseScenario);
  mutate(document);
  INFO("needle: " << needle);
  const LoadResult load = parseScenarioText(document.dump(), "");
  REQUIRE_FALSE(load.ok());
  bool found = false;
  for (const std::string &error : load.errors) {
    if (error.find(needle) != std::string::npos) {
      found = true;
      break;
    }
  }
  REQUIRE(found);
}

}  // namespace

// ---------------------------------------------------------------------------
// The shipped files: the drift guard. Every *.json under tests/scenarios/
// must load clean — a format change that alters a shipped file's parse is
// caught here even without the tools build.
// ---------------------------------------------------------------------------

TEST_CASE("every shipped scenario file loads clean", "[scenario]") {
  const std::filesystem::path dir(BARRICADE_SCENARIO_DIR);
  int loaded = 0;
  for (const auto &entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() != ".json") {
      continue;
    }
    INFO(entry.path().string());
    const LoadResult load = loadScenarioFile(entry.path().string());
    REQUIRE(load.ok());
    REQUIRE_FALSE(load.document.characters.empty());
    REQUIRE_FALSE(load.document.instances.empty());
    REQUIRE_FALSE(load.document.assertions.empty());
    ++loaded;
  }
  // The guard is the drift detector; the floor keeps a silent directory
  // deletion from passing vacuously.
  REQUIRE(loaded >= 3);
}

TEST_CASE("the loader parses the minimal document and resolves blueprint paths",
          "[scenario]") {
  // The base document itself must be valid — every rejection case below is
  // only meaningful against a working baseline.
  const LoadResult base = parseScenarioText(kBaseScenario, "");
  REQUIRE(base.ok());
  const ScenarioDocument &document = base.document;
  REQUIRE(document.seed == 7);
  REQUIRE(document.turnLimit == 10);
  REQUIRE(document.blueprintPath == "bp.json");  // no source path: as given.
  REQUIRE(document.characters.size() == 1);
  REQUIRE(document.characters[0].name == "scout");
  REQUIRE(document.characters[0].attributes.bravery == 50);
  REQUIRE(document.characters[0].personality.emotionalStability == 0);
  REQUIRE(document.instances.size() == 1);
  REQUIRE(document.instances[0].name == "scout-1");
  REQUIRE(document.instances[0].x == 1.0);
  REQUIRE(document.instances[0].y == 2.0);
  REQUIRE(document.instances[0].state.health == 100);
  REQUIRE(document.instances[0].objectives.size() == 1);
  REQUIRE(document.instances[0].objectives[0].label == "go");
  REQUIRE(document.instances[0].objectives[0].type == ObjectiveKind::kMoveToLocation);
  REQUIRE(document.instances[0].objectives[0].target.kind == TargetKind::kRoom);
  REQUIRE(document.instances[0].objectives[0].target.room == "east");
  REQUIRE(document.assertions.size() == 1);
  REQUIRE(document.assertions[0].expect == Outcome::kCompleted);

  // D6: the blueprint path resolves relative to the scenario file's directory.
  const LoadResult resolved = parseScenarioText(kBaseScenario, "dir/scenario.json");
  REQUIRE(resolved.ok());
  REQUIRE(resolved.document.blueprintPath == "dir/bp.json");
}

TEST_CASE("the loader parses the hide objective (SIM-108)", "[scenario]") {
  // hide mirrors stay exactly: the target field is optional, and a present
  // empty object is the kNone pairing. Both authoring shapes land at
  // kHide / kNone — the engine's HideTarget{} payload rides from there.
  {
    nlohmann::json document = nlohmann::json::parse(kBaseScenario);
    document["instances"][0]["objectives"][0]["type"] = "hide";
    document["instances"][0]["objectives"][0]["target"] =
        nlohmann::json::object();
    const LoadResult load = parseScenarioText(document.dump(), "");
    REQUIRE(load.ok());
    REQUIRE(load.document.instances[0].objectives.size() == 1);
    REQUIRE(load.document.instances[0].objectives[0].type ==
            ObjectiveKind::kHide);
    REQUIRE(load.document.instances[0].objectives[0].target.kind ==
            TargetKind::kNone);
  }
  {
    nlohmann::json document = nlohmann::json::parse(kBaseScenario);
    document["instances"][0]["objectives"][0]["type"] = "hide";
    document["instances"][0]["objectives"][0].erase("target");
    const LoadResult load = parseScenarioText(document.dump(), "");
    REQUIRE(load.ok());
    REQUIRE(load.document.instances[0].objectives.size() == 1);
    REQUIRE(load.document.instances[0].objectives[0].type ==
            ObjectiveKind::kHide);
    REQUIRE(load.document.instances[0].objectives[0].target.kind ==
            TargetKind::kNone);
  }
}

TEST_CASE("the loader fails closed on every rejection branch", "[scenario]") {
  // Malformed text and a non-object root.
  {
    const LoadResult load = parseScenarioText("{ not json", "");
    REQUIRE_FALSE(load.ok());
    REQUIRE(load.errors.size() == 1);
    CHECK(load.errors[0].find("malformed JSON") == 0);
  }
  checkRejected([](nlohmann::json &j) { j = nlohmann::json::array(); },
                "expected an object");

  // Top-level vocabulary and required fields.
  checkRejected([](nlohmann::json &j) { j["extra"] = 1; },
                "unknown field \"extra\"");
  checkRejected([](nlohmann::json &j) { j["format"] = "barricade.blueprint"; },
                "\"format\" must be the string");
  checkRejected([](nlohmann::json &j) { j["version"] = 2; },
                "\"version\" must be 1");
  checkRejected([](nlohmann::json &j) { j.erase("seed"); },
                "missing required field \"seed\"");
  checkRejected([](nlohmann::json &j) { j["seed"] = -1; },
                "must not be negative");
  checkRejected([](nlohmann::json &j) { j["seed"] = "seven"; },
                "\"seed\" must be an integer");
  checkRejected([](nlohmann::json &j) { j.erase("run"); },
                "missing required field \"run\"");
  checkRejected([](nlohmann::json &j) { j["run"]["turnLimit"] = 0; },
                "must be within [1, 1000000]");
  checkRejected([](nlohmann::json &j) { j["run"]["turnLimit"] = "ten"; },
                "must be an integer");
  checkRejected([](nlohmann::json &j) { j.erase("blueprint"); },
                "missing required field \"blueprint\"");
  checkRejected([](nlohmann::json &j) { j["characters"] = nlohmann::json::array(); },
                "\"characters\" must hold at least one character");
  checkRejected([](nlohmann::json &j) { j["characters"] = {{"name", "x"}}; },
                "missing required field \"characters\" (an array)");
  checkRejected([](nlohmann::json &j) { j["instances"] = nlohmann::json::array(); },
                "\"instances\" must hold at least one instance");
  checkRejected([](nlohmann::json &j) { j["instances"] = {{"name", "x"}}; },
                "missing required field \"instances\" (an array)");
  checkRejected([](nlohmann::json &j) { j["assertions"] = nlohmann::json::array(); },
                "\"assertions\" must hold at least one assertion");
  checkRejected([](nlohmann::json &j) { j["assertions"] = {{"check", "x"}}; },
                "missing required field \"assertions\" (an array)");

  // Character vocabulary: ranges are closed, unknown fields refused.
  checkRejected([](nlohmann::json &j) {
    j["characters"][0]["attributes"]["bravery"] = 101;
  }, "must be within [0, 100]");
  checkRejected([](nlohmann::json &j) {
    j["characters"][0]["attributes"]["courage"] = 50;
  }, "unknown field \"courage\"");
  checkRejected([](nlohmann::json &j) {
    j["characters"][0]["personality"]["riskPreference"] = 101;
  }, "must be within [-100, 100]");
  checkRejected([](nlohmann::json &j) { j["characters"][0].erase("attributes"); },
                "missing required field \"attributes\"");
  checkRejected([](nlohmann::json &j) { j["characters"][0].erase("personality"); },
                "missing required field \"personality\"");
  checkRejected([](nlohmann::json &j) { j["characters"][0]["name"] = 5; },
                "must be a string");

  // Instance vocabulary.
  checkRejected([](nlohmann::json &j) { j["instances"][0].erase("state"); },
                "missing required field \"state\"");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["state"]["fear"] = -1;
  }, "must be within [0, 100]");
  checkRejected([](nlohmann::json &j) { j["instances"][0]["room"] = 5; },
                "must be a string");
  checkRejected([](nlohmann::json &j) { j["instances"][0].erase("position"); },
                "missing required field \"position\"");
  checkRejected([](nlohmann::json &j) { j["instances"][0]["position"] = {1.0}; },
                "must be a [x, y] array");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["position"] = {"a", "b"};
  }, "must contain two numbers");
  checkRejected([](nlohmann::json &j) { j["instances"][0].erase("objectives"); },
                "missing required field \"objectives\"");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"] = nlohmann::json::array();
  }, "must hold at least one objective");

  // The objective vocabulary: the executable subset only (five kinds —
  // SIM-108 widened it with hide), targets paired exactly (the engine's
  // ObjectiveTargetOf table, mirrored).
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["type"] = 5;
  }, "must be a string");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0].erase("type");
  }, "missing required field \"type\"");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["type"] = "teleport";
  }, "unknown objective type \"teleport\"");
  // SIM-108: the same refusal now lists the widened vocabulary — the five
  // executable names, hide included (avoidArea stays refused by its own
  // name below, never joining this list).
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["type"] = "teleport";
  }, "unknown objective type \"teleport\"; supported: moveToLocation, "
     "follow, stay, investigate, hide");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["type"] = "avoidArea";
  }, "objective type \"avoidArea\" is deferred");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0].erase("target");
  }, "missing required field \"target\"");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["target"] = nlohmann::json::object();
  }, "target is empty but required");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["target"] = {{"point", {1.0, 2.0}}};
  }, "takes a \"room\" target");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["target"] = {{"room", "east"},
                                                    {"point", {1.0, 2.0}}};
  }, "more than one target kind");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["type"] = "stay";
    j["instances"][0]["objectives"][0]["target"] = {{"room", "east"}};
  }, "stay takes no target");
  // SIM-108: hide takes no target either — the refusal names hide (the
  // stay message is unchanged), and every target shape is refused.
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["type"] = "hide";
    j["instances"][0]["objectives"][0]["target"] = {{"room", "east"}};
  }, "hide takes no target");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["type"] = "hide";
    j["instances"][0]["objectives"][0]["target"] = {{"point", {1.0, 2.0}}};
  }, "hide takes no target");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["type"] = "hide";
    j["instances"][0]["objectives"][0]["target"] = {{"instance", "scout-1"}};
  }, "hide takes no target");

  // The assertion vocabulary: one check, four outcomes.
  checkRejected([](nlohmann::json &j) {
    j["assertions"][0].erase("check");
  }, "missing required field \"check\"");
  checkRejected([](nlohmann::json &j) {
    j["assertions"][0]["check"] = "roomExists";
  }, "unknown check \"roomExists\"");
  checkRejected([](nlohmann::json &j) {
    j["assertions"][0].erase("expect");
  }, "missing required field \"expect\"");
  checkRejected([](nlohmann::json &j) {
    j["assertions"][0]["expect"] = 5;
  }, "must be a string");
  checkRejected([](nlohmann::json &j) {
    j["assertions"][0]["expect"] = "ignored";
  }, "unknown expect \"ignored\"");

  // Cross-references: names must resolve, labels must be unique, a follow
  // must not target its own instance.
  checkRejected([](nlohmann::json &j) {
    const nlohmann::json copy = j["characters"][0];
    j["characters"].push_back(copy);
  }, "duplicate character name");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["character"] = "ghost";
  }, "does not match any characters[].name");
  checkRejected([](nlohmann::json &j) {
    j["assertions"][0]["instance"] = "scout-2";
  }, "does not match any instances[].name");
  checkRejected([](nlohmann::json &j) {
    j["assertions"][0]["objective"] = "nowhere";
  }, "holds no objective labelled \"nowhere\"");
  checkRejected([](nlohmann::json &j) {
    j["instances"].push_back(j["instances"][0]);
  }, "duplicate instance name");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"].push_back(j["instances"][0]["objectives"][0]);
  }, "duplicate objective label");
  checkRejected([](nlohmann::json &j) {
    j["instances"][0]["objectives"][0]["type"] = "follow";
    j["instances"][0]["objectives"][0]["target"] = {{"instance", "scout-1"}};
  }, "follows its own instance");

  // The file door: an unreadable path is a load error, not a crash.
  {
    const LoadResult load = loadScenarioFile("/no/such/scenario.json");
    REQUIRE_FALSE(load.ok());
    REQUIRE(load.errors.size() == 1);
    CHECK(load.errors[0].find("cannot open scenario file") == 0);
  }
}

// ---------------------------------------------------------------------------
// Evaluator surface. The world is only consulted for the noPlan scan, so a
// bare harness world with one spawned character is the full fixture: the
// event-driven branches take their evidence by value, and the tracking is
// driven through the shared PrimaryTracker exactly as a client would.
// ---------------------------------------------------------------------------

constexpr std::uint64_t kScenarioSeed = 0x0880DEC0DEULL;

struct OwnerFixture {
  SimHarness harness{kScenarioSeed};
  CharacterId character;

  explicit OwnerFixture() {
    WorldState &world = harness.world();
    auto room = RoomDefinition::tryCreate(
        "room", std::vector<Vec2>{{0.0f, 0.0f}, {10.0f, 0.0f},
                                  {10.0f, 10.0f}, {0.0f, 10.0f}});
    REQUIRE(room.has_value());
    RoomId roomId;
    REQUIRE(world.blueprint().addRoom(std::move(*room), roomId) == Status::kOk);
    AgentDefinitionId definition;
    REQUIRE(world.catalog().add(CharacterDefinition{"Scout", CharacterProperties{}},
                                definition) == Status::kOk);
    REQUIRE(spawnCharacter(world, definition, roomId, Vec2{5.0f, 5.0f}, character) ==
            Status::kOk);
  }
};

/// Insert one objective for the fixture's character and return its id.
ObjectiveId insertObjective(OwnerFixture &fixture, ObjectiveSource source) {
  ObjectiveDefinition definition;
  definition.type = ObjectiveType::kStay;
  ObjectiveId id;
  const ObjectiveInsertResult inserted = fixture.harness.world().objectives().insertObjective(
      fixture.harness.world(), fixture.character, definition, StayTarget{}, source,
      kPlayerOrderPriority, id);
  REQUIRE(inserted == ObjectiveInsertResult::kInserted);
  return id;
}

/// A document holding one instance ("scout-1") with one given objective
/// ("go"), and one assertion about it.
ScenarioDocument singleAssertionDocument(Outcome expect) {
  ScenarioDocument document;
  Instance instance;
  instance.name = "scout-1";
  Objective objective;
  objective.label = "go";
  instance.objectives.push_back(objective);
  document.instances.push_back(instance);
  Assertion assertion;
  assertion.instance = "scout-1";
  assertion.objective = "go";
  assertion.expect = expect;
  document.assertions.push_back(assertion);
  return document;
}

std::vector<InstanceBindings> bindingsFor(CharacterId character, ObjectiveId given,
                                          ObjectiveId internal) {
  InstanceBindings bindings;
  bindings.character = character;
  bindings.agent = character; // SIM-105: the agent-domain token (upcast).
  bindings.objectives["go"] = given;
  if (internal != invalidId<ObjectiveId>()) {
    bindings.objectives["internal"] = internal;
  }
  return {bindings};
}

TEST_CASE("the evaluator reports completed and not-completed", "[scenario]") {
  OwnerFixture fixture;
  const ObjectiveId given = insertObjective(fixture, ObjectiveSource::kPlayer);
  const ScenarioDocument document = singleAssertionDocument(Outcome::kCompleted);
  const std::vector<InstanceBindings> bindings = bindingsFor(fixture.character, given, invalidId<ObjectiveId>());
  PrimaryTracker tracking(document.instances.size());

  SECTION("a completion event passes the assertion") {
    const std::vector<ObjectiveCompleted> completed = {
        ObjectiveCompleted{given, fixture.character}};
    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, completed,
                         {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK(verdicts[0].passed);
    CHECK(verdicts[0].detail == "objective completed");
  }

  SECTION("no event fails it with the pinned detail") {
    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, {}, {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK_FALSE(verdicts[0].passed);
    CHECK(verdicts[0].detail == "objective was not completed");
  }

  SECTION("an event for another objective does not count") {
    const ObjectiveId other = insertObjective(fixture, ObjectiveSource::kPlayer);
    const std::vector<ObjectiveCompleted> completed = {
        ObjectiveCompleted{other, fixture.character}};
    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, completed,
                         {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK_FALSE(verdicts[0].passed);
    CHECK(verdicts[0].detail == "objective was not completed");
  }
}

TEST_CASE("the evaluator requires plan failure without completion", "[scenario]") {
  OwnerFixture fixture;
  const ObjectiveId given = insertObjective(fixture, ObjectiveSource::kPlayer);
  const ScenarioDocument document = singleAssertionDocument(Outcome::kPlanFailed);
  const std::vector<InstanceBindings> bindings = bindingsFor(fixture.character, given, invalidId<ObjectiveId>());
  PrimaryTracker tracking(document.instances.size());
  const std::vector<PlanFailed> failed = {
      PlanFailed{given, fixture.character, PlanFailureReason::kExecutionFailed,
                 NoPlanReason::kGoalUnsupported, InvalidContextReason::kUnknownAgent}};

  SECTION("a failure without completion passes") {
    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, {}, failed,
                         tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK(verdicts[0].passed);
    CHECK(verdicts[0].detail == "plan failed");
  }

  SECTION("a later completion voids it, detail unchanged") {
    // The pinned quirk: the detail reports what was seen (the failure),
    // the pass/fail reports the rule (failure AND no completion).
    const std::vector<ObjectiveCompleted> completed = {
        ObjectiveCompleted{given, fixture.character}};
    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, completed,
                         failed, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK_FALSE(verdicts[0].passed);
    CHECK(verdicts[0].detail == "plan failed");
  }

  SECTION("no failure fails it with the pinned detail") {
    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, {}, {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK_FALSE(verdicts[0].passed);
    CHECK(verdicts[0].detail == "plan did not fail");
  }
}

TEST_CASE("the evaluator reads the committed set through the shared tracker",
          "[scenario]") {
  const ScenarioDocument document = singleAssertionDocument(Outcome::kRejected);

  SECTION("an internal primary that displaces nothing passes the assertion") {
    OwnerFixture fixture;
    // Insertion placement is the rule under test's driver: the first insert
    // lands in the empty primary slot, the second in a secondary. An internal
    // objective inserted first is therefore the committed one.
    const ObjectiveId internal = insertObjective(fixture, ObjectiveSource::kInternal);
    const ObjectiveId given = insertObjective(fixture, ObjectiveSource::kPlayer);
    const std::vector<InstanceBindings> bindings = bindingsFor(fixture.character, given, internal);
    PrimaryTracker tracking(document.instances.size());
    tracking.observe(fixture.harness.world(), bindings);

    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, {}, {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK(verdicts[0].passed);
    CHECK(verdicts[0].detail == "a personal objective was committed instead");
  }

  SECTION("the given objective committed fails it") {
    OwnerFixture fixture;
    const ObjectiveId given = insertObjective(fixture, ObjectiveSource::kPlayer);
    const std::vector<InstanceBindings> bindings = bindingsFor(fixture.character, given, invalidId<ObjectiveId>());
    PrimaryTracker tracking(document.instances.size());
    tracking.observe(fixture.harness.world(), bindings);

    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, {}, {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK_FALSE(verdicts[0].passed);
    CHECK(verdicts[0].detail == "the given objective was committed");
  }

  SECTION("nothing ever committed fails it with the pinned detail") {
    OwnerFixture fixture;
    const ObjectiveId given = insertObjective(fixture, ObjectiveSource::kPlayer);
    const std::vector<InstanceBindings> bindings = bindingsFor(fixture.character, given, invalidId<ObjectiveId>());
    PrimaryTracker tracking(document.instances.size());
    // Never observed: an empty turn history is its own honest answer.

    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, {}, {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK_FALSE(verdicts[0].passed);
    CHECK(verdicts[0].detail == "no personal objective was ever committed");
  }

  SECTION("an unspawned instance is skipped, never crashes") {
    OwnerFixture fixture;
    InstanceBindings broken;  // character stays invalidId.
    PrimaryTracker tracking(1);
    tracking.observe(fixture.harness.world(), {broken});
    CHECK_FALSE(tracking.wasPrimary(0, invalidId<ObjectiveId>()));
    CHECK_FALSE(tracking.internalPrimarySeen(0));
  }
}

TEST_CASE("the evaluator scans the why-log for the no-plan verdict", "[scenario]") {
  OwnerFixture fixture;
  const ObjectiveId given = insertObjective(fixture, ObjectiveSource::kPlayer);
  const ScenarioDocument document = singleAssertionDocument(Outcome::kNoPlan);
  const std::vector<InstanceBindings> bindings = bindingsFor(fixture.character, given, invalidId<ObjectiveId>());
  PrimaryTracker tracking(document.instances.size());

  SECTION("an empty history records no verdict") {
    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, {}, {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK_FALSE(verdicts[0].passed);
    CHECK(verdicts[0].detail == "no no-plan verdict was recorded");
  }

  SECTION("an unspawned instance scans nothing") {
    // A binding that carries an objective id but no live character: the
    // scan guard must skip it rather than query the store for a dead id.
    InstanceBindings broken;  // character stays invalidId.
    broken.objectives["go"] = given;
    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, {broken}, {}, {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK_FALSE(verdicts[0].passed);
    CHECK(verdicts[0].detail == "no no-plan verdict was recorded");
  }

  // The positive branch (a kPlanReconciliation row answering kPlannerNoPlan)
  // is end-to-end covered by the intelligence-no-plan scenario's CTest
  // registration, which runs the real decision loop; injecting a record by
  // hand would pin the store's write path instead of the evaluator's rule.
}

TEST_CASE("the evaluator refuses an unresolvable assertion", "[scenario]") {
  OwnerFixture fixture;
  const ObjectiveId given = insertObjective(fixture, ObjectiveSource::kPlayer);
  const std::vector<InstanceBindings> bindings = bindingsFor(fixture.character, given, invalidId<ObjectiveId>());
  PrimaryTracker tracking(1);

  SECTION("an unknown label is 'objective not found'") {
    ScenarioDocument document = singleAssertionDocument(Outcome::kCompleted);
    document.assertions[0].objective = "nowhere";
    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, {}, {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK_FALSE(verdicts[0].passed);
    CHECK(verdicts[0].detail == "objective not found");
  }

  SECTION("an unknown instance never indexes out of bounds") {
    // The loader refuses this document, but the evaluator is a core seam:
    // a hand-built document must not crash it.
    ScenarioDocument document = singleAssertionDocument(Outcome::kRejected);
    document.assertions[0].instance = "ghost";
    const std::vector<AssertionResult> verdicts =
        evaluateVerdicts(fixture.harness.world(), document, bindings, {}, {}, tracking);
    REQUIRE(verdicts.size() == 1);
    CHECK_FALSE(verdicts[0].passed);
    CHECK(verdicts[0].detail == "objective not found");
  }
}
// ---------------------------------------------------------------------------
// SIM-105: the threats slot — loader surface. The same fail-closed posture as
// the character side, branch by branch, plus the two kind rules the slot
// introduces: an instance names exactly one type pool, and a threat instance's
// state carries health and fatigue only (no fear — threats have no
// PsychologyState). The noPlan refusal on threat instances rides here too:
// the verdict is observable through the decision diagnostics, which are
// character-keyed until SIM-066.
// ---------------------------------------------------------------------------

namespace {

// A valid document with threats: a character and a threat, one threat type,
// one threat instance with an authored state and objective, one without
// either (the optional-field paths). Every rejection case below is this
// document with exactly one position perturbed.
const char *const kThreatScenario = R"JSON({
  "format": "barricade.scenario",
  "version": 1,
  "seed": 9,
  "run": { "turnLimit": 10 },
  "blueprint": { "file": "bp.json" },
  "characters": [
    {
      "name": "scout",
      "attributes": {
        "bravery": 50, "intelligence": 50, "awareness": 50, "strength": 50,
        "agility": 50, "stealth": 50, "leadership": 50
      },
      "personality": {
        "riskPreference": 0, "sociability": 0, "caution": 0, "emotionalStability": 0
      }
    }
  ],
  "threats": [
    {
      "name": "stalker",
      "attributes": {
        "bravery": 50, "intelligence": 50, "awareness": 50, "strength": 50,
        "agility": 50, "stealth": 50, "leadership": 50
      },
      "capabilities": {
        "canAttack": true, "canHide": false, "canRetreat": false,
        "canSearch": true, "canGuard": false
      },
      "senses": {
        "vision": true, "visionRange": 3.5, "hearing": false, "hearingRange": 0.0
      },
      "priorityScales": {
        "moveToLocation": 1.0, "follow": 1.5, "stay": 1.0, "investigate": 1.0,
        "attack": 1.0, "retreat": 1.0, "hide": 1.0, "searchArea": 1.0
      },
      "attack": { "damage": 12, "accuracy": 0.75 }
    }
  ],
  "instances": [
    {
      "name": "scout-1", "character": "scout", "room": "west",
      "position": [1.0, 2.0],
      "state": { "fear": 0, "health": 100, "fatigue": 0 },
      "objectives": [
        { "label": "go", "type": "moveToLocation", "target": { "room": "east" } }
      ]
    },
    {
      "name": "stalker-1", "threat": "stalker", "room": "east",
      "position": [3.0, 4.0],
      "state": { "health": 80, "fatigue": 10 },
      "objectives": [
        { "label": "hunt", "type": "moveToLocation", "target": { "room": "west" } }
      ]
    },
    {
      "name": "stalker-2", "threat": "stalker", "room": "east",
      "position": [5.0, 6.0]
    }
  ],
  "assertions": [
    { "check": "objectiveOutcome", "instance": "scout-1", "objective": "go",
      "expect": "completed" },
    { "check": "objectiveOutcome", "instance": "stalker-1", "objective": "hunt",
      "expect": "completed" }
  ]
})JSON";

// The threats analogue of checkRejected: perturb kThreatScenario one way and
// require one rejection reason to contain the needle.
void checkThreatRejected(const std::function<void(nlohmann::json &)> &mutate,
                         const std::string &needle) {
  nlohmann::json document = nlohmann::json::parse(kThreatScenario);
  mutate(document);
  INFO("needle: " << needle);
  const LoadResult load = parseScenarioText(document.dump(), "");
  REQUIRE_FALSE(load.ok());
  bool found = false;
  for (const std::string &error : load.errors) {
    if (error.find(needle) != std::string::npos) {
      found = true;
      break;
    }
  }
  REQUIRE(found);
}

}  // namespace

TEST_CASE("the loader parses the threats slot", "[scenario]") {
  const LoadResult load = parseScenarioText(kThreatScenario, "");
  REQUIRE(load.ok());
  const ScenarioDocument &document = load.document;

  // The threat type: every field lands as authored.
  REQUIRE(document.threats.size() == 1);
  const ThreatType &stalker = document.threats[0];
  CHECK(stalker.name == "stalker");
  CHECK(stalker.attributes.agility == 50);
  CHECK(stalker.capabilities.canAttack);
  CHECK_FALSE(stalker.capabilities.canHide);
  CHECK(stalker.capabilities.canSearch);
  CHECK_FALSE(stalker.capabilities.canGuard);
  CHECK(stalker.senses.vision);
  CHECK(stalker.senses.visionRange == 3.5);
  CHECK_FALSE(stalker.senses.hearing);
  CHECK(stalker.senses.hearingRange == 0.0);
  REQUIRE(stalker.priorityScales.size() == 8);
  CHECK(stalker.priorityScales.at("follow") == 1.5);
  CHECK(stalker.priorityScales.at("moveToLocation") == 1.0);
  CHECK(stalker.priorityScales.at("searchArea") == 1.0);
  CHECK(stalker.attack.damage == 12);
  CHECK(stalker.attack.accuracy == 0.75);

  // The threat instance with an authored state and objectives.
  REQUIRE(document.instances.size() == 3);
  const Instance &hunted = document.instances[1];
  CHECK(hunted.name == "stalker-1");
  CHECK(hunted.threat == "stalker");
  CHECK(hunted.character.empty());
  CHECK(hunted.hasState);
  CHECK(hunted.state.health == 80);
  CHECK(hunted.state.fatigue == 10);
  REQUIRE(hunted.objectives.size() == 1);
  CHECK(hunted.objectives[0].label == "hunt");

  // The threat instance without state or objectives: both optional paths.
  const Instance &idle = document.instances[2];
  CHECK(idle.threat == "stalker");
  CHECK_FALSE(idle.hasState);
  CHECK(idle.objectives.empty());

  // A character instance is unchanged by the slot.
  CHECK(document.instances[0].character == "scout");
  CHECK(document.instances[0].threat.empty());
  CHECK(document.instances[0].hasState);

  // The character-only documents still parse to an empty threats vector:
  // every file shipped before SIM-105 is bit-identical in content.
  const LoadResult base = parseScenarioText(kBaseScenario, "");
  REQUIRE(base.ok());
  CHECK(base.document.threats.empty());
  CHECK(base.document.instances[0].threat.empty());
  CHECK(base.document.instances[0].hasState);

  // An explicit empty threats array carries the same content as absent.
  nlohmann::json emptied = nlohmann::json::parse(kBaseScenario);
  emptied["threats"] = nlohmann::json::array();
  const LoadResult emptySection = parseScenarioText(emptied.dump(), "");
  REQUIRE(emptySection.ok());
  CHECK(emptySection.document.threats.empty());
}

TEST_CASE("the loader fails closed on the threats slot", "[scenario]") {
  // Section shape.
  checkThreatRejected([](nlohmann::json &j) { j["threats"] = 5; },
                      "\"threats\" must be an array");

  // Every required section of a threat type.
  checkThreatRejected([](nlohmann::json &j) { j["threats"][0].erase("name"); },
                      "threats[0]: missing required field \"name\"");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0].erase("attributes"); },
      "threats[0]: missing required field \"attributes\"");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0].erase("capabilities"); },
      "threats[0]: missing required field \"capabilities\"");
  checkThreatRejected([](nlohmann::json &j) { j["threats"][0].erase("senses"); },
                      "threats[0]: missing required field \"senses\"");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0].erase("priorityScales"); },
      "threats[0]: missing required field \"priorityScales\"");
  checkThreatRejected([](nlohmann::json &j) { j["threats"][0].erase("attack"); },
                      "threats[0]: missing required field \"attack\"");
  checkThreatRejected([](nlohmann::json &j) { j["threats"][0]["extra"] = 1; },
                      "unknown field \"extra\"; supported: name, attributes, "
                      "capabilities, senses, priorityScales, attack");

  // Attributes: the character bounds, reused.
  checkThreatRejected([](nlohmann::json &j) { j["threats"][0]["attributes"]["bravery"] = 101; },
                      "must be within [0, 100]");

  // Capabilities: all five required, boolean-typed, no extras.
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["capabilities"].erase("canGuard"); },
      "missing required field \"canGuard\"");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["capabilities"]["canAttack"] = "yes"; },
      "\"canAttack\" must be a boolean");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["capabilities"]["canFlee"] = true; },
      "unknown field \"canFlee\"; supported: canAttack, canHide, canRetreat, "
      "canSearch, canGuard");

  // Senses: flags and finite non-negative ranges, no extras.
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["senses"]["visionRange"] = -1.0; },
      "\"visionRange\" must be >= 0");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["senses"].erase("hearingRange"); },
      "missing required field \"hearingRange\"");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["senses"]["vision"] = "true"; },
      "\"vision\" must be a boolean");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["senses"]["smell"] = true; },
      "unknown field \"smell\"; supported: vision, visionRange, hearing, hearingRange");

  // Priority scales: the executable vocabulary, complete, finite; avoidArea
  // refused by name exactly as the objective type is.
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["priorityScales"].erase("follow"); },
      "missing required priority scale \"follow\"");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["priorityScales"]["teleport"] = 1.0; },
      "unknown field \"teleport\"; supported: moveToLocation, follow, stay, "
      "investigate, attack, retreat, hide, searchArea");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["priorityScales"]["avoidArea"] = 1.0; },
      "priority scale \"avoidArea\" is deferred");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["priorityScales"]["attack"] = "high"; },
      "\"attack\" must be a number");

  // Attack: damage in the condition channel's bounds; accuracy a number.
  checkThreatRejected([](nlohmann::json &j) { j["threats"][0]["attack"]["damage"] = 101; },
                      "must be within [0, 100]");
  checkThreatRejected([](nlohmann::json &j) { j["threats"][0]["attack"]["damage"] = -1; },
                      "must be within [0, 100]");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"][0]["attack"].erase("accuracy"); },
      "missing required field \"accuracy\"");

  // The kind invariant: exactly one of character / threat.
  checkThreatRejected(
      [](nlohmann::json &j) { j["instances"][0]["threat"] = "stalker"; },
      "found both");
  checkThreatRejected(
      [](nlohmann::json &j) { j["instances"][0].erase("character"); },
      "found neither");

  // A threat instance's state: health and fatigue only.
  checkThreatRejected(
      [](nlohmann::json &j) { j["instances"][1]["state"]["fear"] = 50; },
      "unknown field \"fear\"; supported: health, fatigue");
  checkThreatRejected(
      [](nlohmann::json &j) { j["instances"][1]["state"].erase("health"); },
      "missing required field \"health\"");

  // Objectives: optional for threats, but a present array is non-empty.
  checkThreatRejected(
      [](nlohmann::json &j) { j["instances"][1]["objectives"] = nlohmann::json::array(); },
      "must hold at least one objective");

  // Type-pool references and duplicate names.
  checkThreatRejected(
      [](nlohmann::json &j) { j["instances"][1]["threat"] = "ghost"; },
      "threat \"ghost\" does not match any threats[].name");
  checkThreatRejected(
      [](nlohmann::json &j) { j["instances"][0]["character"] = "ghost"; },
      "character \"ghost\" does not match any characters[].name");
  checkThreatRejected(
      [](nlohmann::json &j) { j["threats"].push_back(j["threats"][0]); },
      "duplicate threat name \"stalker\"");

  // The noPlan refusal: the verdict rides the decision diagnostics, which are
  // character-keyed until SIM-066 — a threat instance could never satisfy it.
  checkThreatRejected(
      [](nlohmann::json &j) { j["assertions"][1]["expect"] = "noPlan"; },
      "noPlan expectations cannot be observed for threat instance");

  // ... while the same expectation on a character instance still parses.
  {
    nlohmann::json document = nlohmann::json::parse(kThreatScenario);
    document["assertions"][0]["expect"] = "noPlan";
    const LoadResult load = parseScenarioText(document.dump(), "");
    REQUIRE(load.ok());
  }
}
