// Issue #69: the versioned JSON blueprint file format. See editor_file.hpp.

#include "barricade_editor/editor_file.hpp"

#include "barricade/core/vec2.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace barricade {
namespace editor {

namespace {

using nlohmann::json;

/// \brief Read a finite double from a JSON number node.
///
/// Rejects NaN/Infinity (which JSON cannot even represent, but a
/// hand-edited file could smuggle them in via strings or exponents the
/// parser accepts) by checking the parsed value.
bool readFiniteDouble(const json &node, double &out) {
  if (!node.is_number()) {
    return false;
  }
  const double value = node.get<double>();
  if (!std::isfinite(value)) {
    return false;
  }
  out = value;
  return true;
}

} // namespace

FileLoadResult parseBlueprintText(const std::string &text, EditBuffer &out) {
  FileLoadResult result;

  json document;
  try {
    document = json::parse(text);
  } catch (const json::exception &e) {
    result.errors.push_back(std::string("malformed JSON: ") + e.what());
    return result;
  }
  if (!document.is_object()) {
    result.errors.push_back("top-level value must be a JSON object");
    return result;
  }

  // Header: format and version. Unknown fields are ignored (additive
  // forward-compat within v1); known ones are strict.
  if (!document.contains("format") || !document["format"].is_string() ||
      document["format"] != kBlueprintFormat) {
    result.errors.push_back(
        std::string("format must be \"") + kBlueprintFormat + "\"");
    return result;
  }
  if (!document.contains("version") || !document["version"].is_number_integer()) {
    result.errors.push_back("version must be an integer");
    return result;
  }
  // Read as long long: get<int>() would silently wrap absurd values like
  // 4294967297 (2^32 + 1) down to 1 and accept them as v1.
  const long long version = document["version"].get<long long>();
  if (version != kBlueprintVersion) {
    result.errors.push_back("unsupported version " + std::to_string(version) +
                            "; this build reads v" +
                            std::to_string(kBlueprintVersion) + " only");
    return result;
  }

  if (!document.contains("rooms") || !document["rooms"].is_array()) {
    result.errors.push_back("\"rooms\" must be an array");
    return result;
  }
  const json &roomsNode = document["rooms"];
  if (!document.contains("doors")) {
    result.errors.push_back("\"doors\" must be an array");
    return result;
  }
  const json &doorsNode = document["doors"];
  if (!doorsNode.is_array()) {
    result.errors.push_back("\"doors\" must be an array");
    return result;
  }

  // Parse rooms first (doors validate against them). Entry-level errors
  // are collected across the whole file before giving up, so one pass
  // reports everything wrong with a hand-edited file.
  struct ParsedRoom {
    std::string name;
    std::vector<Vec2> vertices;
    bool structurallyOk = false; // shape valid enough to hand to the buffer
  };
  std::vector<ParsedRoom> parsedRooms;
  parsedRooms.reserve(roomsNode.size());
  for (std::size_t i = 0; i < roomsNode.size(); ++i) {
    const json &roomNode = roomsNode[i];
    const std::string where = "rooms[" + std::to_string(i) + "]";
    if (!roomNode.is_object()) {
      result.errors.push_back(where + " must be an object");
      continue;
    }
    ParsedRoom parsed;
    if (!roomNode.contains("name") || !roomNode["name"].is_string()) {
      result.errors.push_back(where + " needs a string \"name\"");
      continue;
    }
    parsed.name = roomNode["name"].get<std::string>();
    if (!roomNode.contains("vertices") || !roomNode["vertices"].is_array()) {
      result.errors.push_back(where + " needs an array \"vertices\"");
      continue;
    }
    const json &verticesNode = roomNode["vertices"];
    bool verticesOk = true;
    for (std::size_t v = 0; v < verticesNode.size(); ++v) {
      const json &pair = verticesNode[v];
      if (!pair.is_array() || pair.size() != 2) {
        result.errors.push_back(where + ".vertices[" + std::to_string(v) +
                                "] must be a [x, y] pair");
        verticesOk = false;
        break;
      }
      double x = 0.0;
      double y = 0.0;
      if (!readFiniteDouble(pair[0], x) || !readFiniteDouble(pair[1], y)) {
        result.errors.push_back(where + ".vertices[" + std::to_string(v) +
                                "] must be finite numbers");
        verticesOk = false;
        break;
      }
      parsed.vertices.emplace_back(static_cast<float>(x),
                                   static_cast<float>(y));
    }
    if (!verticesOk) {
      continue;
    }
    // A ring smaller than 3 vertices still loads: the buffer keeps it and
    // marks it invalid (same rule as dragging a room into an invalid
    // shape). Structural validity is the buffer's job, not the file's.
    parsed.structurallyOk = true;
    parsedRooms.push_back(std::move(parsed));
  }

  // Doors: every field validated against the parsed rooms.
  struct ParsedDoor {
    std::size_t roomIndex = 0;
    std::size_t edgeIndex = 0;
    float t = 0.0f;
    float width = 0.0f;
  };
  std::vector<ParsedDoor> parsedDoors;
  parsedDoors.reserve(doorsNode.size());
  for (std::size_t i = 0; i < doorsNode.size(); ++i) {
    const json &doorNode = doorsNode[i];
    const std::string where = "doors[" + std::to_string(i) + "]";
    if (!doorNode.is_object()) {
      result.errors.push_back(where + " must be an object");
      continue;
    }
    ParsedDoor parsed;
    bool fieldOk = true;

    if (!doorNode.contains("room") ||
        !doorNode["room"].is_number_integer()) {
      result.errors.push_back(where + " needs an integer \"room\" "
                                      "(0-based buffer index)");
      fieldOk = false;
    } else {
      const long long raw = doorNode["room"].get<long long>();
      const long long lastValid =
          parsedRooms.empty() ? -1 : static_cast<long long>(parsedRooms.size()) - 1;
      if (raw < 0 || raw > lastValid) {
        result.errors.push_back(where + ".room " + std::to_string(raw) +
                                " is out of range (0.." +
                                std::to_string(lastValid) + ")");
        fieldOk = false;
      } else {
        parsed.roomIndex = static_cast<std::size_t>(raw);
      }
    }

    if (!doorNode.contains("edge") ||
        !doorNode["edge"].is_number_integer()) {
      result.errors.push_back(where + " needs an integer \"edge\"");
      fieldOk = false;
    } else {
      const long long raw = doorNode["edge"].get<long long>();
      if (raw < 0) {
        result.errors.push_back(where + ".edge must not be negative");
        fieldOk = false;
      } else if (!fieldOk) {
        // Room index already failed; nothing sane to range-check against.
      } else {
        const std::size_t edgeCount =
            parsedRooms[parsed.roomIndex].vertices.size();
        if (static_cast<std::size_t>(raw) >= edgeCount) {
          const long long lastValid =
              edgeCount == 0 ? -1 : static_cast<long long>(edgeCount) - 1;
          result.errors.push_back(where + ".edge " + std::to_string(raw) +
                                  " is out of range for room " +
                                  std::to_string(parsed.roomIndex) + " (0.." +
                                  std::to_string(lastValid) + ")");
          fieldOk = false;
        } else {
          parsed.edgeIndex = static_cast<std::size_t>(raw);
        }
      }
    }

    if (!doorNode.contains("t")) {
      result.errors.push_back(where + " needs a number \"t\"");
      fieldOk = false;
    } else {
      double t = 0.0;
      if (!readFiniteDouble(doorNode["t"], t) || !(t >= 0.0 && t <= 1.0)) {
        result.errors.push_back(where + ".t must lie in [0, 1]");
        fieldOk = false;
      } else {
        parsed.t = static_cast<float>(t);
      }
    }

    if (!doorNode.contains("width")) {
      result.errors.push_back(where + " needs a number \"width\"");
      fieldOk = false;
    } else {
      double width = 0.0;
      if (!readFiniteDouble(doorNode["width"], width) || !(width > 0.0)) {
        result.errors.push_back(where + ".width must be positive");
        fieldOk = false;
      } else {
        parsed.width = static_cast<float>(width);
      }
    }

    if (fieldOk) {
      parsedDoors.push_back(parsed);
    }
  }

  if (!result.errors.empty()) {
    return result; // All-or-nothing: the caller's buffer is untouched.
  }

  // Commit: only now touch the output buffer. Doors go in verbatim
  // (appendDoorRaw): the format rules above are the load contract, and
  // geometry-level validity (shared edge, duplicate t) is the rebuild
  // step's job — a hand-authored file with a door on an exterior edge
  // loads, and the author sees the rejection when they compile.
  EditBuffer fresh;
  for (const ParsedRoom &room : parsedRooms) {
    fresh.addRoom(room.name, room.vertices);
  }
  for (const ParsedDoor &door : parsedDoors) {
    fresh.appendDoorRaw(DoorEntry{door.roomIndex, door.edgeIndex, door.t,
                                  door.width});
  }

  out = std::move(fresh);
  result.ok = true;
  return result;
}

FileLoadResult loadBlueprintFile(const std::string &path, EditBuffer &out) {
  FileLoadResult result;

  std::ifstream file(path, std::ios::binary);
  if (!file) {
    result.errors.push_back("cannot open \"" + path + "\"");
    return result;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  if (file.bad()) {
    result.errors.push_back("error reading \"" + path + "\"");
    return result;
  }

  return parseBlueprintText(buffer.str(), out);
}

bool saveBlueprintFile(const std::string &path, const EditBuffer &buffer,
                       std::string &message) {
  json document;
  document["format"] = kBlueprintFormat;
  document["version"] = kBlueprintVersion;

  json roomsNode = json::array();
  for (const RoomEntry &room : buffer.rooms()) {
    json roomNode;
    roomNode["name"] = room.name;
    json verticesNode = json::array();
    for (const Vec2 &vertex : room.vertices) {
      // Write floats as doubles at full precision so a reload reproduces
      // the buffer exactly (lossless round-trip).
      verticesNode.push_back(json::array({static_cast<double>(vertex.x),
                                          static_cast<double>(vertex.y)}));
    }
    roomNode["vertices"] = std::move(verticesNode);
    roomsNode.push_back(std::move(roomNode));
  }
  document["rooms"] = std::move(roomsNode);

  json doorsNode = json::array();
  for (const DoorEntry &door : buffer.doors()) {
    json doorNode;
    doorNode["room"] = door.roomIndex;
    doorNode["edge"] = door.edgeIndex;
    doorNode["t"] = static_cast<double>(door.t);
    doorNode["width"] = static_cast<double>(door.width);
    doorsNode.push_back(std::move(doorNode));
  }
  document["doors"] = std::move(doorsNode);

  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    message = "cannot open \"" + path + "\" for writing";
    return false;
  }
  file << document.dump(2) << "\n";
  if (!file) {
    message = "error writing \"" + path + "\"";
    return false;
  }
  message.clear();
  return true;
}

// ---------------------------------------------------------------------------
// The scenario writer (SIM-091): the mirror of the core loader. The loader
// (barricade/scenario/) stays the format's one door — it is the only site
// that parses the format — and this writer is its exact inverse: every
// field the schema requires, written out (D8's full explicitness), and
// nothing else (the loader rejects unknown fields fail-closed, so a
// successful load of the result is the proof the writer stayed inside the
// schema). The name tables below mirror the loader's v1 vocabulary
// (scenario_loader.cpp's kObjectiveTypes / kOutcomes) — a reword there is
// a format change this writer must follow.
// ---------------------------------------------------------------------------

namespace {

/// \brief The objective type's schema string (the loader's vocabulary).
const char *scenarioObjectiveTypeName(scenario::ObjectiveKind kind) {
  switch (kind) {
  case scenario::ObjectiveKind::kMoveToLocation:
    return "moveToLocation";
  case scenario::ObjectiveKind::kFollow:
    return "follow";
  case scenario::ObjectiveKind::kStay:
    return "stay";
  case scenario::ObjectiveKind::kInvestigate:
    return "investigate";
  case scenario::ObjectiveKind::kHide:
    return "hide";
  }
  // The loader never emits one (the closed D2 vocabulary). The
  // belt-and-braces answer is conspicuous ("?", as the panel's own
  // mapping): a plausible-looking string for an impossible branch could
  // slip past the loader and silently corrupt the file, while "?" fails
  // the round-trip guard loudly.
  return "?";
}

/// \brief The expected outcome's schema string (the loader's vocabulary).
const char *scenarioOutcomeName(scenario::Outcome outcome) {
  switch (outcome) {
  case scenario::Outcome::kCompleted:
    return "completed";
  case scenario::Outcome::kRejected:
    return "rejected";
  case scenario::Outcome::kPlanFailed:
    return "planFailed";
  case scenario::Outcome::kNoPlan:
    return "noPlan";
  }
  // Conspicuous fallback — see scenarioObjectiveTypeName above.
  return "?";
}

} // namespace

bool saveScenarioFile(const std::string &path,
                      const scenario::ScenarioDocument &document,
                      std::string &message) {
  json scenarioNode;
  scenarioNode["format"] = "barricade.scenario";
  scenarioNode["version"] = 1;
  // The optional descriptive metadata: written when present, omitted when
  // empty — an empty string would only be noise (the loader treats both
  // identically; the file stays self-contained evidence, D8).
  if (!document.name.empty()) {
    scenarioNode["name"] = document.name;
  }
  if (!document.notes.empty()) {
    scenarioNode["notes"] = document.notes;
  }
  scenarioNode["seed"] = document.seed;

  json runNode;
  runNode["turnLimit"] = document.turnLimit;
  scenarioNode["run"] = std::move(runNode);

  json blueprintNode;
  blueprintNode["file"] = document.blueprintPath;
  scenarioNode["blueprint"] = std::move(blueprintNode);

  json charactersNode = json::array();
  for (const scenario::CharacterType &character : document.characters) {
    json characterNode;
    characterNode["name"] = character.name;
    // Full explicitness (D8): all seven attributes and all four traits,
    // written out — no hidden defaults for the loader to reject.
    json attributesNode;
    attributesNode["bravery"] = character.attributes.bravery;
    attributesNode["intelligence"] = character.attributes.intelligence;
    attributesNode["awareness"] = character.attributes.awareness;
    attributesNode["strength"] = character.attributes.strength;
    attributesNode["agility"] = character.attributes.agility;
    attributesNode["stealth"] = character.attributes.stealth;
    attributesNode["leadership"] = character.attributes.leadership;
    characterNode["attributes"] = std::move(attributesNode);
    json personalityNode;
    personalityNode["riskPreference"] = character.personality.riskPreference;
    personalityNode["sociability"] = character.personality.sociability;
    personalityNode["caution"] = character.personality.caution;
    personalityNode["emotionalStability"] =
        character.personality.emotionalStability;
    characterNode["personality"] = std::move(personalityNode);
    charactersNode.push_back(std::move(characterNode));
  }
  scenarioNode["characters"] = std::move(charactersNode);

  // threats[] (SIM-106): the threat analogue of the block above — every
  // field written out (the loader requires all six: name, attributes,
  // capabilities, senses, priorityScales, attack). Full explicitness
  // (D8): no hidden defaults for the loader to reject. The priority
  // scales are the document's own map — the eight executable names (the
  // loader refuses the avoidArea scale by name, so a loaded document
  // never carries it, and the export of a session never authors one:
  // the session's kAvoidArea slot stays home).
  json threatsNode = json::array();
  for (const scenario::ThreatType &threat : document.threats) {
    json threatNode;
    threatNode["name"] = threat.name;
    json attributesNode;
    attributesNode["bravery"] = threat.attributes.bravery;
    attributesNode["intelligence"] = threat.attributes.intelligence;
    attributesNode["awareness"] = threat.attributes.awareness;
    attributesNode["strength"] = threat.attributes.strength;
    attributesNode["agility"] = threat.attributes.agility;
    attributesNode["stealth"] = threat.attributes.stealth;
    attributesNode["leadership"] = threat.attributes.leadership;
    threatNode["attributes"] = std::move(attributesNode);
    json capabilitiesNode;
    capabilitiesNode["canAttack"] = threat.capabilities.canAttack;
    capabilitiesNode["canHide"] = threat.capabilities.canHide;
    capabilitiesNode["canRetreat"] = threat.capabilities.canRetreat;
    capabilitiesNode["canSearch"] = threat.capabilities.canSearch;
    capabilitiesNode["canGuard"] = threat.capabilities.canGuard;
    threatNode["capabilities"] = std::move(capabilitiesNode);
    json sensesNode;
    sensesNode["vision"] = threat.senses.vision;
    sensesNode["visionRange"] = threat.senses.visionRange;
    sensesNode["hearing"] = threat.senses.hearing;
    sensesNode["hearingRange"] = threat.senses.hearingRange;
    threatNode["senses"] = std::move(sensesNode);
    // The map converts straight to a JSON object (nlohmann's std::map
    // support) — key order is the map's own, and the loader does not
    // care about order.
    threatNode["priorityScales"] = threat.priorityScales;
    json attackNode;
    attackNode["damage"] = threat.attack.damage;
    attackNode["accuracy"] = threat.attack.accuracy;
    threatNode["attack"] = std::move(attackNode);
    threatsNode.push_back(std::move(threatNode));
  }
  scenarioNode["threats"] = std::move(threatsNode);

  json instancesNode = json::array();
  for (const scenario::Instance &instance : document.instances) {
    json instanceNode;
    instanceNode["name"] = instance.name;
    // The type reference (SIM-105/106): the kind's key — the document
    // guarantees exactly one of the two (the loader enforces the pairing),
    // and the writer emits the key the instance actually names.
    if (!instance.threat.empty()) {
      instanceNode["threat"] = instance.threat;
    } else {
      instanceNode["character"] = instance.character;
    }
    instanceNode["room"] = instance.room;
    // Write floats as doubles at full precision so a reload reproduces the
    // session's positions exactly (the blueprint save's rule).
    instanceNode["position"] =
        json::array({static_cast<double>(instance.x),
                     static_cast<double>(instance.y)});
    json stateNode;
    if (!instance.threat.empty()) {
      // A threat's state carries health and fatigue only (SIM-105/106):
      // the loader refuses a "fear" key on threat instances (threats carry
      // no PsychologyState — the key could never be applied), so the
      // writer never emits one.
      stateNode["health"] = instance.state.health;
      stateNode["fatigue"] = instance.state.fatigue;
    } else {
      stateNode["fear"] = instance.state.fear;
      stateNode["health"] = instance.state.health;
      stateNode["fatigue"] = instance.state.fatigue;
    }
    instanceNode["state"] = std::move(stateNode);
    json objectivesNode = json::array();
    for (const scenario::Objective &objective : instance.objectives) {
      json objectiveNode;
      objectiveNode["label"] = objective.label;
      objectiveNode["type"] = scenarioObjectiveTypeName(objective.type);
      // The target rides only for the kinds that carry one: the loader's
      // pairing table (stay takes no target — a target key on a stay would
      // be a pairing error, and the schema omits it).
      switch (objective.target.kind) {
      case scenario::TargetKind::kRoom: {
        json targetNode;
        targetNode["room"] = objective.target.room;
        objectiveNode["target"] = std::move(targetNode);
        break;
      }
      case scenario::TargetKind::kPoint: {
        json targetNode;
        targetNode["point"] = json::array(
            {static_cast<double>(objective.target.x),
             static_cast<double>(objective.target.y)});
        objectiveNode["target"] = std::move(targetNode);
        break;
      }
      case scenario::TargetKind::kInstance: {
        json targetNode;
        targetNode["instance"] = objective.target.instance;
        objectiveNode["target"] = std::move(targetNode);
        break;
      }
      case scenario::TargetKind::kNone:
        break; // stay/hide: no target key.
      }
      objectivesNode.push_back(std::move(objectiveNode));
    }
    // The key's presence (SIM-105/106): a character instance always carries
    // the key (the loader requires ≥1 objective for characters — an empty
    // array is the rejection signal for invalid content, and the session's
    // export refuses such a placement before it ever reaches the writer).
    // A threat instance carries its objectives optionally: an empty list
    // omits the key entirely — the loader refuses an empty array for either
    // kind, and a threat with no authored objectives is legal content (the
    // threat self-generates; the format's optional-field path).
    if (!instance.objectives.empty() || instance.threat.empty()) {
      instanceNode["objectives"] = std::move(objectivesNode);
    }
    instancesNode.push_back(std::move(instanceNode));
  }
  scenarioNode["instances"] = std::move(instancesNode);

  json assertionsNode = json::array();
  for (const scenario::Assertion &assertion : document.assertions) {
    json assertionNode;
    assertionNode["check"] = "objectiveOutcome"; // The only check.
    assertionNode["instance"] = assertion.instance;
    assertionNode["objective"] = assertion.objective;
    assertionNode["expect"] = scenarioOutcomeName(assertion.expect);
    assertionsNode.push_back(std::move(assertionNode));
  }
  scenarioNode["assertions"] = std::move(assertionsNode);

  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    message = "cannot open \"" + path + "\" for writing";
    return false;
  }
  file << scenarioNode.dump(2) << "\n";
  if (!file) {
    message = "error writing \"" + path + "\"";
    return false;
  }
  message.clear();
  return true;
}

} // namespace editor
} // namespace barricade