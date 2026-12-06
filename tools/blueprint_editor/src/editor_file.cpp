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

} // namespace editor
} // namespace barricade