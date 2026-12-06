// Issue #69: blueprint editor logic tests (the [editor] suite).
//
// Covers acceptance criterion 3: rebuild (index mapping, id issuance),
// lossless file round-trip, and per-rule invalid-file rejection — plus the
// edit-buffer operations whose index bookkeeping is the easiest place to
// hide a bug, and the geometry helpers the viewport relies on. Everything
// here links against editor_lib only: no imgui, no GL, no window
// (proposal §4.1).

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/editor_file.hpp"
#include "barricade_editor/editor_geometry.hpp"
#include "barricade_editor/rebuild.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/room.hpp"

#include <catch.hpp>

#include <nlohmann/json.hpp>

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using namespace barricade;
using namespace barricade::editor;

/// \brief An axis-aligned square ring, CCW from (x0, y0).
std::vector<Vec2> square(float x0, float y0, float w, float h) {
  return {{x0, y0}, {x0 + w, y0}, {x0 + w, y0 + h}, {x0, y0 + h}};
}

/// \brief The ring that fails rule R4 (non-adjacent edges cross at (5,5)):
/// a bowtie instead of a simple polygon.
std::vector<Vec2> bowtie() {
  return {{0.0f, 0.0f}, {10.0f, 0.0f}, {0.0f, 10.0f}, {10.0f, 10.0f}};
}

/// \brief A validated room definition, or test failure.
RoomDefinition mustRoom(const std::string &name,
                        const std::vector<Vec2> &ring) {
  const std::optional<RoomDefinition> def = RoomDefinition::tryCreate(name, ring);
  REQUIRE(def.has_value());
  return *def;
}

/// \brief World-space point of a buffer door, from its ring geometry.
Vec2 doorWorldPoint(const EditBuffer &buffer, std::size_t doorIndex) {
  const DoorEntry &door = buffer.doors()[doorIndex];
  const std::vector<Vec2> &ring = buffer.rooms()[door.roomIndex].vertices;
  const Vec2 &a = ring[door.edgeIndex];
  const Vec2 &b = ring[(door.edgeIndex + 1) % ring.size()];
  return a + (b - a) * door.t;
}

/// \brief Component-wise approximate Vec2 equality (Approx is scalar-only).
bool approxVec(const Vec2 &lhs, const Vec2 &rhs, float epsilon = 1e-4f) {
  return std::fabs(lhs.x - rhs.x) <= epsilon &&
         std::fabs(lhs.y - rhs.y) <= epsilon;
}

/// \brief A unique temp path for round-trip tests (removed by the test).
std::filesystem::path tempPath(const std::string &tag) {
  return std::filesystem::temp_directory_path() /
         ("barricade_editor_test_" + tag + ".json");
}

/// \brief The v1 document skeleton every format test mutates.
nlohmann::json baseDocument() {
  nlohmann::json doc;
  doc["format"] = kBlueprintFormat;
  doc["version"] = kBlueprintVersion;
  doc["rooms"] = nlohmann::json::array(
      {nlohmann::json{{"name", "r0"},
                      {"vertices",
                       nlohmann::json::array(
                           {nlohmann::json::array({0.0, 0.0}),
                            nlohmann::json::array({10.0, 0.0}),
                            nlohmann::json::array({10.0, 10.0}),
                            nlohmann::json::array({0.0, 10.0})})}}});
  doc["doors"] = nlohmann::json::array();
  return doc;
}

} // namespace

// ---------------------------------------------------------------------------
// Rebuild: index mapping and id issuance.
// ---------------------------------------------------------------------------

TEST_CASE("editor rebuild issues room ids in buffer order", "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  buffer.addRoom("c", square(20, 0, 10, 10));

  const RebuildReport report = rebuildBlueprint(buffer);
  REQUIRE(report.clean());
  REQUIRE(report.roomIds.size() == 3);
  REQUIRE(report.roomIds[0].raw() == 1);
  REQUIRE(report.roomIds[1].raw() == 2);
  REQUIRE(report.roomIds[2].raw() == 3);
}

TEST_CASE("editor rebuild skips invalid rooms and maps doors through",
          "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("bad", bowtie()); // Kept + flagged, never silently dropped.
  REQUIRE_FALSE(buffer.rooms()[1].valid);
  buffer.addRoom("c", square(10, 0, 10, 10)); // shares a's east edge

  // d0: a|c shared edge. d1: raw door on the invalid room (addDoor would
  // refuse it — invalid rooms take no new doors — but file-loaded buffers
  // can carry one, so the rebuild skip path must handle it). d2: c's west
  // edge, shared with a.
  REQUIRE(buffer.addDoor(0, 1, 0.25f, 1.0f).ok);
  buffer.appendDoorRaw(DoorEntry{1, 0, 0.5f, 1.0f});
  // t=0.5 keeps d2 clear of d0 on the shared wall (d0 sits at t=0.25 from
  // the other side); the overlap rule would reject a colliding placement.
  REQUIRE(buffer.addDoor(2, 3, 0.5f, 1.0f).ok);

  const RebuildReport report = rebuildBlueprint(buffer);
  REQUIRE(report.skippedRooms == 1);
  REQUIRE(report.skippedDoors == 1); // the door on the skipped room
  REQUIRE(report.roomIds.size() == 3);
  REQUIRE(report.roomIds[0].valid());
  REQUIRE_FALSE(report.roomIds[1].valid());
  REQUIRE(report.roomIds[2].valid());
  // Door order minus the skip: d0 -> 0, d1 -> none, d2 -> 1.
  REQUIRE(report.doorRuntimeIndices[0] == 0);
  REQUIRE(report.doorRuntimeIndices[1] == kNoRuntimeIndex);
  REQUIRE(report.doorRuntimeIndices[2] == 1);

  Environment env;
  env.compile(report.blueprint);
  REQUIRE(env.roomsRuntime().size() == 2);
  REQUIRE(env.doorsRuntime().size() == 2);
}

TEST_CASE("editor rebuild door runtime indices follow buffer order minus skips",
          "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("bad", bowtie());
  buffer.addRoom("c", square(10, 0, 10, 10));

  // Doors in buffer order: d0 on a (valid), d1 raw on bad (skipped
  // room), d2 on a (valid), d3 on c's west edge (10,10)-(10,0), shared
  // with a's edge 1.
  REQUIRE(buffer.addDoor(0, 1, 0.25f, 1.0f).ok);
  buffer.appendDoorRaw(DoorEntry{1, 0, 0.5f, 1.0f});
  REQUIRE(buffer.addDoor(0, 1, 0.75f, 1.0f).ok);
  REQUIRE(buffer.addDoor(2, 3, 0.5f, 1.0f).ok);

  const RebuildReport report = rebuildBlueprint(buffer);
  REQUIRE(report.skippedRooms == 1);
  REQUIRE(report.skippedDoors == 1);
  REQUIRE(report.messages.size() == 2); // one room, one door
  REQUIRE(report.doorRuntimeIndices.size() == 4);
  REQUIRE(report.doorRuntimeIndices[0] == 0);
  REQUIRE(report.doorRuntimeIndices[1] == kNoRuntimeIndex);
  REQUIRE(report.doorRuntimeIndices[2] == 1);
  REQUIRE(report.doorRuntimeIndices[3] == 2);

  Environment env;
  env.compile(report.blueprint);
  REQUIRE(env.doorsRuntime().size() == 3);
  // The compiled doors keep the buffer's definition order.
  REQUIRE(env.doorsRuntime()[0].t == Approx(0.25f));
  REQUIRE(env.doorsRuntime()[1].t == Approx(0.75f));
  REQUIRE(env.doorsRuntime()[2].t == Approx(0.5f));
}

TEST_CASE("editor rebuild skips doors whose room was invalidated after placement",
          "[editor]") {
  // The realistic editing flow: the door was placed while the ring was
  // valid; a later vertex drag broke it. Rebuild must skip the room and
  // every door that depended on it, with messages.
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok); // shared a|b

  // Break b's ring (self-intersecting).
  buffer.setRoomVertices(1, {{10.0f, 0.0f}, {20.0f, 0.0f},
                             {10.0f, 10.0f}, {20.0f, 10.0f}});
  REQUIRE_FALSE(buffer.rooms()[1].valid);

  const RebuildReport report = rebuildBlueprint(buffer);
  REQUIRE(report.skippedRooms == 1);
  REQUIRE(report.skippedDoors == 1); // the a|b door lost its other half
  REQUIRE(report.roomIds[0].valid());
  REQUIRE_FALSE(report.roomIds[1].valid());
  REQUIRE(report.doorRuntimeIndices[0] == kNoRuntimeIndex);

  Environment env;
  env.compile(report.blueprint);
  REQUIRE(env.doorsRuntime().empty());
}

// ---------------------------------------------------------------------------
// File format: round-trip and per-rule rejection.
// ---------------------------------------------------------------------------

TEST_CASE("editor file round-trips a buffer losslessly", "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("west", square(0, 0, 10, 10));
  buffer.addRoom("east", square(10, 0, 10, 10));
  // A room with off-grid, negative and float-awkward coordinates: the
  // round-trip must be bit-exact through float -> double -> float.
  buffer.addRoom("odd",
                 {{1.234567f, 8.91011f}, {5.5f, -2.25f}, {9.876543f, 3.0f}});

  REQUIRE(buffer.addDoor(0, 1, 0.123456f, 0.987654f).ok); // shared edge
  // Semantically odd doors still round-trip: the file is verbatim storage,
  // validity is the rebuild step's job.
  buffer.appendDoorRaw(DoorEntry{2, 0, 0.0f, 2.5f});
  buffer.appendDoorRaw(DoorEntry{0, 3, 1.0f, 0.5f});

  const std::filesystem::path path = tempPath("roundtrip");
  std::string message;
  REQUIRE(saveBlueprintFile(path.string(), buffer, message));
  REQUIRE(message.empty());

  EditBuffer loaded;
  const FileLoadResult result = loadBlueprintFile(path.string(), loaded);
  REQUIRE(result.ok);
  REQUIRE(result.errors.empty());

  REQUIRE(loaded.roomCount() == buffer.roomCount());
  for (std::size_t i = 0; i < buffer.roomCount(); ++i) {
    REQUIRE(loaded.rooms()[i].name == buffer.rooms()[i].name);
    REQUIRE(loaded.rooms()[i].valid == buffer.rooms()[i].valid);
    REQUIRE(loaded.rooms()[i].vertices.size() ==
            buffer.rooms()[i].vertices.size());
    for (std::size_t v = 0; v < buffer.rooms()[i].vertices.size(); ++v) {
      // Bit-exact: floats survive the double detour.
      REQUIRE(loaded.rooms()[i].vertices[v].x ==
              buffer.rooms()[i].vertices[v].x);
      REQUIRE(loaded.rooms()[i].vertices[v].y ==
              buffer.rooms()[i].vertices[v].y);
    }
  }
  REQUIRE(loaded.doorCount() == buffer.doorCount());
  for (std::size_t d = 0; d < buffer.doorCount(); ++d) {
    REQUIRE(loaded.doors()[d].roomIndex == buffer.doors()[d].roomIndex);
    REQUIRE(loaded.doors()[d].edgeIndex == buffer.doors()[d].edgeIndex);
    REQUIRE(loaded.doors()[d].t == buffer.doors()[d].t);
    REQUIRE(loaded.doors()[d].width == buffer.doors()[d].width);
  }

  std::filesystem::remove(path);
}

TEST_CASE("editor file round-trip keeps invalid rooms flagged", "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("bowtie", bowtie());
  REQUIRE_FALSE(buffer.rooms()[0].valid);
  REQUIRE_FALSE(buffer.rooms()[0].error.empty());

  const std::filesystem::path path = tempPath("invalid_roundtrip");
  std::string message;
  REQUIRE(saveBlueprintFile(path.string(), buffer, message));

  EditBuffer loaded;
  const FileLoadResult result = loadBlueprintFile(path.string(), loaded);
  REQUIRE(result.ok); // Invalid rings load; they are flagged, not rejected.
  REQUIRE(loaded.roomCount() == 1);
  REQUIRE(loaded.rooms()[0].vertices.size() == 4);
  REQUIRE_FALSE(loaded.rooms()[0].valid);
  REQUIRE_FALSE(loaded.rooms()[0].error.empty());

  std::filesystem::remove(path);
}

TEST_CASE("editor file rejects malformed JSON without touching the output",
          "[editor]") {
  EditBuffer out;
  out.addRoom("keep", square(0, 0, 10, 10));

  const FileLoadResult result = parseBlueprintText("{ not json", out);
  REQUIRE_FALSE(result.ok);
  REQUIRE_FALSE(result.errors.empty());
  // All-or-nothing: the caller's buffer is untouched on failure.
  REQUIRE(out.roomCount() == 1);
  REQUIRE(out.rooms()[0].name == "keep");
}

TEST_CASE("editor file rejects bad headers", "[editor]") {
  SECTION("wrong format string") {
    nlohmann::json doc = baseDocument();
    doc["format"] = "something.else";
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("missing format") {
    nlohmann::json doc = baseDocument();
    doc.erase("format");
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("missing version") {
    nlohmann::json doc = baseDocument();
    doc.erase("version");
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("unsupported version") {
    nlohmann::json doc = baseDocument();
    doc["version"] = 2;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("non-integer version") {
    nlohmann::json doc = baseDocument();
    doc["version"] = 1.5;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("string version") {
    nlohmann::json doc = baseDocument();
    doc["version"] = "1";
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("missing rooms array") {
    nlohmann::json doc = baseDocument();
    doc.erase("rooms");
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("missing doors array") {
    nlohmann::json doc = baseDocument();
    doc.erase("doors");
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
}

TEST_CASE("editor file rejects malformed rooms", "[editor]") {
  SECTION("rooms not an array") {
    nlohmann::json doc = baseDocument();
    doc["rooms"] = "nope";
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("room not an object") {
    nlohmann::json doc = baseDocument();
    doc["rooms"] = nlohmann::json::array({"nope"});
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("room without name") {
    nlohmann::json doc = baseDocument();
    doc["rooms"][0].erase("name");
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("room name not a string") {
    nlohmann::json doc = baseDocument();
    doc["rooms"][0]["name"] = 42;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("room without vertices") {
    nlohmann::json doc = baseDocument();
    doc["rooms"][0].erase("vertices");
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("vertex not a pair") {
    nlohmann::json doc = baseDocument();
    doc["rooms"][0]["vertices"][0] = nlohmann::json::array({1.0});
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("vertex not numeric") {
    nlohmann::json doc = baseDocument();
    doc["rooms"][0]["vertices"][0][0] = "x";
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("vertex not finite") {
    // 1e400 overflows double, so it is not a valid C++ floating literal;
    // the document is built as raw text instead. Whether nlohmann rejects
    // the overflow at parse time or hands us an infinity, readFiniteDouble
    // must refuse it — either way the load fails.
    const std::string text =
        R"({"format":"barricade.blueprint","version":1,)"
        R"("rooms":[{"name":"r","vertices":[[1e400,0.0],[10.0,0.0],)"
        R"([10.0,10.0],[0.0,10.0]]}],"doors":[]})";
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(text, out).ok);
  }
}

TEST_CASE("editor file rejects malformed doors", "[editor]") {
  // Base document carries one door so each section mutates a live door.
  auto withDoor = []() {
    nlohmann::json doc = baseDocument();
    doc["doors"] = nlohmann::json::array(
        {nlohmann::json{{"room", 0}, {"edge", 0}, {"t", 0.5}, {"width", 1.0}}});
    return doc;
  };

  SECTION("door room out of range") {
    nlohmann::json doc = withDoor();
    doc["doors"][0]["room"] = 7;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("door room negative") {
    nlohmann::json doc = withDoor();
    doc["doors"][0]["room"] = -1;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("door room non-integer") {
    nlohmann::json doc = withDoor();
    doc["doors"][0]["room"] = 0.5;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("door edge out of range") {
    nlohmann::json doc = withDoor();
    doc["doors"][0]["edge"] = 4; // ring has 4 vertices: 0..3 valid
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("door edge negative") {
    nlohmann::json doc = withDoor();
    doc["doors"][0]["edge"] = -1;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("door t above one") {
    nlohmann::json doc = withDoor();
    doc["doors"][0]["t"] = 1.5;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("door t below zero") {
    nlohmann::json doc = withDoor();
    doc["doors"][0]["t"] = -0.1;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("door t missing") {
    nlohmann::json doc = withDoor();
    doc["doors"][0].erase("t");
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("door width zero") {
    nlohmann::json doc = withDoor();
    doc["doors"][0]["width"] = 0.0;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("door width negative") {
    nlohmann::json doc = withDoor();
    doc["doors"][0]["width"] = -1.0;
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("door width missing") {
    nlohmann::json doc = withDoor();
    doc["doors"][0].erase("width");
    EditBuffer out;
    REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);
  }
  SECTION("errors accumulate across the whole file") {
    // Two broken doors: both must be reported in one pass. The second
    // door's room is out of range, so its edge is not range-checked (the
    // loader skips checks that need a valid room) — room, t and width are.
    nlohmann::json doc = withDoor();
    doc["doors"].push_back(nlohmann::json{{"room", 99}, {"edge", 99},
                                          {"t", 9.0}, {"width", -1.0}});
    EditBuffer out;
    const FileLoadResult result = parseBlueprintText(doc.dump(), out);
    REQUIRE_FALSE(result.ok);
    REQUIRE(result.errors.size() == 3);
  }
}

TEST_CASE("editor file ignores unknown fields", "[editor]") {
  nlohmann::json doc = baseDocument();
  doc["author"] = "someone";
  doc["rooms"][0]["color"] = "red";
  doc["futureField"] = 123;
  EditBuffer out;
  const FileLoadResult result = parseBlueprintText(doc.dump(), out);
  REQUIRE(result.ok);
  REQUIRE(out.roomCount() == 1);
  REQUIRE(out.rooms()[0].name == "r0");
}

TEST_CASE("editor file loads short rings as flagged-invalid rooms",
          "[editor]") {
  nlohmann::json doc = baseDocument();
  doc["rooms"][0]["vertices"] = nlohmann::json::array(
      {nlohmann::json::array({0.0, 0.0}), nlohmann::json::array({10.0, 0.0})});
  EditBuffer out;
  const FileLoadResult result = parseBlueprintText(doc.dump(), out);
  REQUIRE(result.ok); // Format rules pass; shape validity is the buffer's.
  REQUIRE(out.roomCount() == 1);
  REQUIRE_FALSE(out.rooms()[0].valid);
  REQUIRE_FALSE(out.rooms()[0].error.empty());
}

// ---------------------------------------------------------------------------
// Edit buffer: index bookkeeping under mutation.
// ---------------------------------------------------------------------------

TEST_CASE("editor buffer removeRoom drops its doors and re-keys the rest",
          "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  buffer.addRoom("c", square(20, 0, 10, 10));
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok); // a|b shared edge
  REQUIRE(buffer.addDoor(1, 1, 0.5f, 1.0f).ok); // b|c shared edge
  REQUIRE(buffer.doorCount() == 2);

  buffer.removeRoom(0);
  REQUIRE(buffer.roomCount() == 2);
  REQUIRE(buffer.rooms()[0].name == "b");
  REQUIRE(buffer.rooms()[1].name == "c");
  // The door on room a went with it; the b|c door re-keyed 1 -> 0.
  REQUIRE(buffer.doorCount() == 1);
  REQUIRE(buffer.doors()[0].roomIndex == 0);
  REQUIRE(buffer.doors()[0].edgeIndex == 1);
}

TEST_CASE("editor buffer insertVertex preserves door world positions",
          "[editor]") {
  SECTION("door before the split stays on edge 0, t rescaled") {
    EditBuffer buffer;
    buffer.addRoom("r", square(0, 0, 10, 10));
    buffer.addRoom("below", square(0, -10, 10, 10)); // makes edge 0 shared
    REQUIRE(buffer.addDoor(0, 0, 0.1f, 1.0f).ok); // world (1, 0)
    const Vec2 before = doorWorldPoint(buffer, 0);

    REQUIRE(buffer.insertVertex(0, 0, Vec2(7.0f, 0.0f)).ok);
    REQUIRE(buffer.rooms()[0].vertices.size() == 5);
    REQUIRE(buffer.doors()[0].edgeIndex == 0); // still the first half
    // t' = t / s = 0.1 / 0.7 = 1/7 -> world 7 * (1/7) = 1.
    REQUIRE(buffer.doors()[0].t == Approx(1.0f / 7.0f));
    REQUIRE(approxVec(doorWorldPoint(buffer, 0), before));
  }
  SECTION("door after the split moves to edge+1, t rescaled") {
    EditBuffer buffer;
    buffer.addRoom("r", square(0, 0, 10, 10));
    buffer.addRoom("below", square(0, -10, 10, 10));
    REQUIRE(buffer.addDoor(0, 0, 0.9f, 1.0f).ok); // world (9, 0)
    const Vec2 before = doorWorldPoint(buffer, 0);

    REQUIRE(buffer.insertVertex(0, 0, Vec2(3.0f, 0.0f)).ok);
    REQUIRE(buffer.doors()[0].edgeIndex == 1); // second half
    // t' = (t - s) / (1 - s) = (0.9 - 0.3) / 0.7 = 6/7.
    REQUIRE(buffer.doors()[0].t == Approx(6.0f / 7.0f));
    REQUIRE(approxVec(doorWorldPoint(buffer, 0), before));
  }
  SECTION("door exactly at the split point sits at the new vertex") {
    EditBuffer buffer;
    buffer.addRoom("r", square(0, 0, 10, 10));
    buffer.addRoom("below", square(0, -10, 10, 10));
    REQUIRE(buffer.addDoor(0, 0, 0.5f, 1.0f).ok); // world (5, 0)
    const Vec2 before = doorWorldPoint(buffer, 0);

    REQUIRE(buffer.insertVertex(0, 0, Vec2(5.0f, 0.0f)).ok);
    REQUIRE(buffer.doors()[0].edgeIndex == 0);
    REQUIRE(buffer.doors()[0].t == Approx(1.0f));
    REQUIRE(approxVec(doorWorldPoint(buffer, 0), before));
  }
  SECTION("doors on other edges shift index but keep t") {
    EditBuffer buffer;
    buffer.addRoom("r", square(0, 0, 10, 10));
    buffer.addRoom(" neighbour", square(10, 0, 10, 10));
    REQUIRE(buffer.addDoor(0, 1, 0.4f, 1.0f).ok); // shared edge, untouched
    // t=0.2 (not 0.6): from this side 0.6 would land on the *same* world
    // point as the t=0.4 door above, which the overlap rule now rejects.
    REQUIRE(buffer.addDoor(1, 3, 0.2f, 1.0f).ok);
    REQUIRE(buffer.insertVertex(0, 0, Vec2(5.0f, 0.0f)).ok);
    // Edge 1 -> 2 on room 0; the door follows, t unchanged.
    REQUIRE(buffer.doors()[0].edgeIndex == 2);
    REQUIRE(buffer.doors()[0].t == Approx(0.4f));
    // Room 1's edges are untouched by room 0's split.
    REQUIRE(buffer.doors()[1].edgeIndex == 3);
    REQUIRE(buffer.doors()[1].t == Approx(0.2f));
  }
  SECTION("doors on other rooms are untouched") {
    EditBuffer buffer;
    buffer.addRoom("a", square(0, 0, 10, 10));
    buffer.addRoom("b", square(10, 0, 10, 10));
    REQUIRE(buffer.addDoor(1, 3, 0.5f, 1.0f).ok);
    REQUIRE(buffer.insertVertex(0, 0, Vec2(5.0f, 0.0f)).ok);
    REQUIRE(buffer.doors()[0].roomIndex == 1);
    REQUIRE(buffer.doors()[0].edgeIndex == 3);
    REQUIRE(buffer.doors()[0].t == Approx(0.5f));
  }
  SECTION("out-of-range room and edge are rejected") {
    EditBuffer buffer;
    buffer.addRoom("r", square(0, 0, 10, 10));
    REQUIRE_FALSE(buffer.insertVertex(5, 0, Vec2(1.0f, 0.0f)).ok);
    REQUIRE_FALSE(buffer.insertVertex(0, 9, Vec2(1.0f, 0.0f)).ok);
    REQUIRE(buffer.rooms()[0].vertices.size() == 4); // unchanged
  }
}

TEST_CASE("editor buffer removeVertex drops touching doors and re-keys",
          "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("r", square(0, 0, 10, 10));
  // Neighbours on all four sides so every edge carries a legal door.
  buffer.addRoom("below", square(0, -10, 10, 10));  // shares r edge 0
  buffer.addRoom("right", square(10, 0, 10, 10));   // shares r edge 1
  buffer.addRoom("above", square(0, 10, 10, 10));   // shares r edge 2
  buffer.addRoom("left", square(-10, 0, 10, 10));   // shares r edge 3
  REQUIRE(buffer.addDoor(0, 0, 0.5f, 1.0f).ok); // edge v0->v1: dropped
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok); // edge v1->v2: -> edge 0
  REQUIRE(buffer.addDoor(0, 2, 0.5f, 1.0f).ok); // edge v2->v3: -> edge 1
  REQUIRE(buffer.addDoor(0, 3, 0.5f, 1.0f).ok); // edge v3->v0: dropped

  REQUIRE(buffer.removeVertex(0, 0).ok);
  REQUIRE(buffer.rooms()[0].vertices.size() == 3);
  REQUIRE(buffer.doorCount() == 2);
  // Survivors: the old edge 1 (now 0) and old edge 2 (now 1), t intact.
  REQUIRE(buffer.doors()[0].edgeIndex == 0);
  REQUIRE(buffer.doors()[0].t == Approx(0.5f));
  REQUIRE(buffer.doors()[1].edgeIndex == 1);
  REQUIRE(buffer.doors()[1].t == Approx(0.5f));
}

TEST_CASE("editor buffer removeVertex refuses to go below three vertices",
          "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("r", square(0, 0, 10, 10));
  REQUIRE(buffer.removeVertex(0, 0).ok); // ring now has 3 vertices
  REQUIRE(buffer.rooms()[0].vertices.size() == 3);

  const BufferResult result = buffer.removeVertex(0, 0);
  REQUIRE_FALSE(result.ok);
  REQUIRE_FALSE(result.message.empty());
  REQUIRE(buffer.rooms()[0].vertices.size() == 3); // unchanged
}

TEST_CASE("editor buffer addDoor never accepts more than Blueprint::addDoor",
          "[editor]") {
  // Safety invariant: the buffer's live validation must never accept a door
  // that rebuild (Blueprint::addDoor) would drop, or the UI would place
  // doors the compiler silently discards. The buffer is deliberately
  // *stricter* than the compiler — it also enforces the editor-only fit and
  // overlap rules — so "compiler accepts, buffer rejects" is expected and
  // fine; only "buffer accepts, compiler rejects" is a bug. Hence the
  // one-directional implication below rather than full equivalence.
  EditBuffer buffer;
  buffer.addRoom("west", square(0, 0, 10, 10));
  buffer.addRoom("east", square(10, 0, 10, 10));
  buffer.addRoom("lonely", {{30.0f, 0.0f}, {40.0f, 0.0f}, {35.0f, 8.0f}});

  Blueprint blueprint;
  RoomId westId{};
  RoomId eastId{};
  RoomId lonelyId{};
  REQUIRE(ok(blueprint.addRoom(mustRoom("west", square(0, 0, 10, 10)), westId)));
  REQUIRE(ok(blueprint.addRoom(mustRoom("east", square(10, 0, 10, 10)), eastId)));
  REQUIRE(ok(blueprint.addRoom(
      mustRoom("lonely", {{30.0f, 0.0f}, {40.0f, 0.0f}, {35.0f, 8.0f}}),
      lonelyId)));

  struct Attempt {
    std::size_t room;
    std::size_t edge;
    float t;
    float width;
    const char *why;
  };
  const RoomId ids[] = {westId, eastId, lonelyId};
  const Attempt attempts[] = {
      {0, 1, 0.5f, 1.0f, "shared edge, mid"},
      {1, 3, 0.5f, 1.0f, "same wall from the other side (buffer overlap)"},
      {0, 0, 0.5f, 1.0f, "exterior edge"},
      {2, 0, 0.5f, 1.0f, "exterior edge, lonely room"},
      {0, 1, -0.1f, 1.0f, "t below zero"},
      {0, 1, 1.1f, 1.0f, "t above one"},
      {0, 1, 0.0f, 1.0f, "t at zero (core valid; buffer fit)"},
      {0, 1, 1.0f, 1.0f, "t at one (core valid; buffer fit)"},
      {0, 9, 0.5f, 1.0f, "edge out of range"},
      {0, 1, 0.5f, 0.0f, "zero width"},
      {0, 1, 0.5f, -1.0f, "negative width"},
      {5, 0, 0.5f, 1.0f, "room out of range"},
      {0, 1, 0.3f, 1.0f, "distinct t on a used edge (valid)"},
      {0, 1, 0.3f + 1e-7f, 1.0f, "duplicate t within epsilon"},
      {0, 1, 0.3f + 2e-6f, 1.0f, "t beyond epsilon (core valid; buffer overlap)"},
      {2, 0, 0.5f, 1.0f, "repeat of an earlier exterior attempt"},
  };

  for (const Attempt &attempt : attempts) {
    INFO(attempt.why);
    const BufferResult bufferResult =
        buffer.addDoor(attempt.room, attempt.edge, attempt.t, attempt.width);
    const Status coreStatus = attempt.room < 3
                                  ? blueprint.addDoor(ids[attempt.room],
                                                      attempt.edge, attempt.t,
                                                      attempt.width)
                                  : Status::kFailure;
    CAPTURE(attempt.room, attempt.edge, attempt.t, attempt.width);
    // One-directional: a door the buffer accepts must also be one the
    // compiler accepts. The converse is intentionally not required (the
    // buffer's fit/overlap rules are stricter than the compiler's). Computed
    // as a plain bool because Catch2 v2 cannot decompose `||` in REQUIRE.
    const bool coreAlsoAccepts = !bufferResult.ok || ok(coreStatus);
    REQUIRE(coreAlsoAccepts);
  }
}

TEST_CASE("editor buffer addDoor requires the door to fit entirely within the wall",
          "[editor]") {
  // west edge 1 = (10,0)-(10,10): length 10, shared with east. t is the door
  // centre, so a 1 m door centred at t=0 or t=1 overhangs the end — the core
  // accepts those, the buffer must not.
  EditBuffer buffer;
  buffer.addRoom("west", square(0, 0, 10, 10));
  buffer.addRoom("east", square(10, 0, 10, 10));

  SECTION("centre within width/2 of an edge end overhangs and is rejected") {
    REQUIRE_FALSE(buffer.addDoor(0, 1, 0.0f, 1.0f).ok);  // extent [-0.5, 0.5]
    REQUIRE_FALSE(buffer.addDoor(0, 1, 1.0f, 1.0f).ok);  // extent [9.5, 10.5]
    REQUIRE_FALSE(buffer.addDoor(0, 1, 0.02f, 1.0f).ok); // extent [-0.3, 0.3]
    REQUIRE(buffer.doorCount() == 0);
  }

  SECTION("a door just inside both ends is accepted") {
    // width 1.0 spanning [0, 1] -> centre 0.5 m -> t = 0.05.
    REQUIRE(buffer.addDoor(0, 1, 0.05f, 1.0f).ok);
    REQUIRE(buffer.doorCount() == 1);
  }

  SECTION("a door exactly filling the wall is accepted") {
    REQUIRE(buffer.addDoor(0, 1, 0.5f, 10.0f).ok); // extent [0, 10]
    REQUIRE(buffer.doorCount() == 1);
  }

  SECTION("a door wider than the edge can never fit") {
    REQUIRE_FALSE(buffer.addDoor(0, 1, 0.5f, 12.0f).ok); // extent [-1, 11]
    REQUIRE(buffer.doorCount() == 0);
  }
}

TEST_CASE("editor buffer addDoor rejects doors overlapping on the same wall",
          "[editor]") {
  // Two shared walls: west edge 1 / east edge 3 (the x=10 line) and west
  // edge 2 / north edge 0 (the y=10 line). A shared wall is referenced by
  // both rooms' rings, so overlap is a collinearity test, not a
  // (roomIndex, edgeIndex) equality test.
  EditBuffer buffer;
  buffer.addRoom("west", square(0, 0, 10, 10));
  buffer.addRoom("east", square(10, 0, 10, 10));
  buffer.addRoom("north", square(0, 10, 10, 10));

  SECTION("two doors on the same edge far apart are both accepted") {
    REQUIRE(buffer.addDoor(0, 1, 0.25f, 1.0f).ok); // x=10 wall, centre 2.5 m
    REQUIRE(buffer.addDoor(0, 1, 0.75f, 1.0f).ok); // x=10 wall, centre 7.5 m
    REQUIRE(buffer.doorCount() == 2);
  }

  SECTION("two doors overlapping on the same edge are rejected") {
    REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok);        // centre 5.0 m
    REQUIRE_FALSE(buffer.addDoor(0, 1, 0.55f, 1.0f).ok); // centre 5.5 m
    REQUIRE(buffer.doorCount() == 1);
  }

  SECTION("overlap through the other room's reference is rejected") {
    REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok); // x=10 wall, world (10, 5)
    // east edge 3 runs (10,10)->(10,0); t=0.5 is the very same world point.
    REQUIRE_FALSE(buffer.addDoor(1, 3, 0.5f, 1.0f).ok);
    REQUIRE(buffer.doorCount() == 1);
  }

  SECTION("a clear door through the other room's reference is accepted") {
    REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok); // x=10 wall, world (10, 5)
    // east edge 3 at t=0.8 is world (10, 2) — 3 m clear of the first door.
    REQUIRE(buffer.addDoor(1, 3, 0.8f, 1.0f).ok);
    REQUIRE(buffer.doorCount() == 2);
  }

  SECTION("perpendicular shared walls do not conflict") {
    REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok); // x=10 wall
    REQUIRE(buffer.addDoor(0, 2, 0.5f, 1.0f).ok); // y=10 wall, perpendicular
    REQUIRE(buffer.doorCount() == 2);
  }
}

TEST_CASE("editor buffer addDoor requires the door's full span inside the "
          "shared stretch",
          "[editor]") {
  // Reviewer-reported gap: "shared" was tested at edge level, so any part
  // of an edge overlapping a neighbour collinearly made the *whole* edge
  // door-placeable. Room A's 10 m top edge is shared with room B over
  // [3, 7] only, so only doors whose full width sits inside that stretch
  // are placeable there.
  //   A: (0,0) (0,10) (10,10) (10,0)   top edge 1: (0,10)->(10,10)
  //   B: (3,10) (3,15) (7,15) (7,10)   bottom edge 3: (7,10)->(3,10)
  EditBuffer buffer;
  buffer.addRoom("A", {{0.0f, 0.0f}, {0.0f, 10.0f}, {10.0f, 10.0f},
                       {10.0f, 0.0f}});
  buffer.addRoom("B", {{3.0f, 10.0f}, {3.0f, 15.0f}, {7.0f, 15.0f},
                       {7.0f, 10.0f}});
  REQUIRE(buffer.rooms()[0].valid);
  REQUIRE(buffer.rooms()[1].valid);

  SECTION("doors outside the shared stretch are rejected") {
    // World (1.5, 10) and (8.5, 10): on A's edge, but B's wall covers
    // only [3, 7] — nowhere else does a second room back the edge.
    const BufferResult left = buffer.addDoor(0, 1, 0.15f, 1.0f);
    REQUIRE_FALSE(left.ok); // extent [1.0, 2.0]
    REQUIRE(left.message.find("span") != std::string::npos);
    const BufferResult right = buffer.addDoor(0, 1, 0.85f, 1.0f);
    REQUIRE_FALSE(right.ok); // extent [8.0, 9.0]
    REQUIRE(right.message.find("span") != std::string::npos);
    REQUIRE(buffer.doorCount() == 0);
  }

  SECTION("centres that overhang a shared end are rejected") {
    // Width is part of the rule: a 1 m door centred at 3.0 reaches back to
    // 2.5, past the start of the shared stretch.
    REQUIRE_FALSE(buffer.addDoor(0, 1, 0.30f, 1.0f).ok); // [2.5, 3.5]
    REQUIRE_FALSE(buffer.addDoor(0, 1, 0.70f, 1.0f).ok); // [6.5, 7.5]
    REQUIRE(buffer.doorCount() == 0);
  }

  SECTION("spans flush inside the shared stretch are accepted") {
    REQUIRE(buffer.addDoor(0, 1, 0.35f, 1.0f).ok); // extent [3.0, 4.0]
    REQUIRE(buffer.addDoor(0, 1, 0.50f, 1.0f).ok); // extent [4.5, 5.5]
    REQUIRE(buffer.addDoor(0, 1, 0.65f, 1.0f).ok); // extent [6.0, 7.0]
    REQUIRE(buffer.doorCount() == 3);
  }

  SECTION("a door exactly filling the stretch is accepted") {
    REQUIRE(buffer.addDoor(0, 1, 0.5f, 4.0f).ok); // extent [3.0, 7.0]
    REQUIRE(buffer.doorCount() == 1);
  }

  SECTION("a door wider than the stretch is rejected on the span rule") {
    // No earlier door, so the overlap rule cannot fire: the rejection must
    // come from the shared-span rule.
    const BufferResult result = buffer.addDoor(0, 1, 0.5f, 4.2f);
    REQUIRE_FALSE(result.ok); // would extent to [2.9, 7.1]
    REQUIRE(result.message.find("span") != std::string::npos);
    REQUIRE(buffer.doorCount() == 0);
  }

  SECTION("the same stretch places from the neighbour's ring too") {
    // B's edge 3 runs (7,10)->(3,10); t=0.5 is world (5, 10), whose span
    // lies fully inside A's edge — shared from this side as well.
    REQUIRE(buffer.addDoor(1, 3, 0.5f, 1.0f).ok);
    REQUIRE(approxVec(doorWorldPoint(buffer, 0), Vec2(5.0f, 10.0f)));
  }
}

// ---------------------------------------------------------------------------
// Geometry helpers.
// ---------------------------------------------------------------------------

TEST_CASE("editor buffer addDoor rejects edges shared only with invalid rooms",
          "[editor]") {
  // Reviewer finding: the rebuilt blueprint contains only validated
  // rooms, so an edge overlapping an *invalid* ring is not shared as far
  // as the compiler is concerned. Live validation must agree, or the UI
  // places doors rebuild then drops.
  EditBuffer buffer;
  buffer.addRoom("valid", {{0.0f, 0.0f}, {4.0f, 0.0f}, {4.0f, 4.0f},
                           {0.0f, 4.0f}});
  // Collinear-vertex ring: invalid (rule R3), kept + flagged. Its edge
  // (4,0)-(4,2) overlaps the valid room's edge (4,0)-(4,4).
  buffer.addRoom("collinear", {{4.0f, 0.0f}, {4.0f, 2.0f}, {4.0f, 4.0f}});
  REQUIRE_FALSE(buffer.rooms()[1].valid);

  const BufferResult result = buffer.addDoor(0, 1, 0.5f, 1.0f);
  REQUIRE_FALSE(result.ok);
  REQUIRE_FALSE(result.message.empty());
  REQUIRE(buffer.doorCount() == 0);

  // ... and rebuild agrees: the same buffer produces no doors.
  const RebuildReport report = rebuildBlueprint(buffer);
  REQUIRE(report.clean() == false);
  REQUIRE(report.skippedRooms == 1);

  // With the invalid ring replaced by a valid neighbour, the door is
  // accepted again (and rebuild keeps it).
  buffer.removeRoom(1);
  buffer.addRoom("east", {{4.0f, 0.0f}, {8.0f, 0.0f}, {8.0f, 4.0f},
                          {4.0f, 4.0f}});
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok);
  const RebuildReport clean = rebuildBlueprint(buffer);
  REQUIRE(clean.clean());
  REQUIRE(clean.doorRuntimeIndices.size() == 1);
}

TEST_CASE("editor buffer duplicate-t ignores raw doors rebuild would skip",
          "[editor]") {
  // Reviewer finding: a file-loaded (raw) door that rebuild pre-skips
  // must not participate in the duplicate-position rule, or the buffer
  // and the compiler disagree on the accept set.
  EditBuffer buffer;
  buffer.addRoom("west", square(0, 0, 10, 10));
  buffer.addRoom("east", square(10, 0, 10, 10));

  // A zero-width raw door is skipped by rebuild (Blueprint::addDoor rejects
  // non-positive width), so it must not participate in the buffer's duplicate
  // / overlap rules either. It sits at the same t as the real door below to
  // prove the skip: were it counted, the real door would be rejected. (A
  // t-out-of-range raw door would also be skipped, but a t=1.0 real door no
  // longer fits the wall, so the skip reason is moved to width.)
  buffer.appendDoorRaw(DoorEntry{0, 1, 0.5f, 0.0f});
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok);

  const RebuildReport report = rebuildBlueprint(buffer);
  REQUIRE(report.skippedDoors == 1); // the raw one
  REQUIRE(report.doorRuntimeIndices[0] == kNoRuntimeIndex);
  REQUIRE(report.doorRuntimeIndices[1] == 0);
}

TEST_CASE("editor file rejects version values that wrap around to one",
          "[editor]") {
  // Reviewer finding: get<int>() would wrap 2^32 + 1 down to 1.
  nlohmann::json doc = baseDocument();
  doc["version"] = 4294967297LL; // 2^32 + 1
  EditBuffer out;
  REQUIRE_FALSE(parseBlueprintText(doc.dump(), out).ok);

  nlohmann::json doc2 = baseDocument();
  doc2["version"] = -4294967295LL; // wraps to 1 in 32 bits
  EditBuffer out2;
  REQUIRE_FALSE(parseBlueprintText(doc2.dump(), out2).ok);
}

TEST_CASE("editor geometry segmentsCollinearOverlap", "[editor]") {
  REQUIRE(segmentsCollinearOverlap({0, 0}, {10, 0}, {5, 0}, {15, 0}));
  REQUIRE(segmentsCollinearOverlap({0, 0}, {10, 0}, {10, 0}, {0, 0}));
  REQUIRE(segmentsCollinearOverlap({0, 0}, {10, 0}, {2, 0}, {3, 0}));
  // Vertical, opposite winding.
  REQUIRE(segmentsCollinearOverlap({10, 0}, {10, 10}, {10, 10}, {10, 0}));
  // Endpoint touch: overlap of zero length is not overlap.
  REQUIRE_FALSE(segmentsCollinearOverlap({0, 0}, {10, 0}, {10, 0}, {20, 0}));
  // Parallel but offset.
  REQUIRE_FALSE(segmentsCollinearOverlap({0, 0}, {10, 0}, {0, 1}, {10, 1}));
  // Not collinear at all.
  REQUIRE_FALSE(segmentsCollinearOverlap({0, 0}, {10, 0}, {0, 0}, {0, 10}));
  // Degenerate source edge.
  REQUIRE_FALSE(segmentsCollinearOverlap({5, 5}, {5, 5}, {0, 5}, {10, 5}));
}

TEST_CASE("editor geometry projectPointOntoSegment", "[editor]") {
  {
    const SegmentProjection p =
        projectPointOntoSegment({5, 0}, {0, 0}, {10, 0});
    REQUIRE(p.t == Approx(0.5f));
    REQUIRE(p.lineDistance == Approx(0.0f));
    REQUIRE(p.distance == Approx(0.0f));
  }
  {
    const SegmentProjection p =
        projectPointOntoSegment({15, 0}, {0, 0}, {10, 0});
    REQUIRE(p.t == Approx(1.0f)); // clamped
    REQUIRE(p.distance == Approx(5.0f));
    REQUIRE(p.lineDistance == Approx(0.0f));
  }
  {
    const SegmentProjection p =
        projectPointOntoSegment({5, 3}, {0, 0}, {10, 0});
    REQUIRE(p.t == Approx(0.5f));
    REQUIRE(p.lineDistance == Approx(3.0f));
    REQUIRE(p.distance == Approx(3.0f));
  }
  {
    const SegmentProjection p =
        projectPointOntoSegment({15, 3}, {0, 0}, {10, 0});
    REQUIRE(p.t == Approx(1.0f));
    REQUIRE(p.lineDistance == Approx(3.0f));
    REQUIRE(p.distance == Approx(std::sqrt(34.0f)));
  }
  {
    // Degenerate segment: the line has no defined direction, so
    // lineDistance collapses to 0 and everything is the point distance.
    const SegmentProjection p =
        projectPointOntoSegment({3, 4}, {0, 0}, {0, 0});
    REQUIRE(p.t == Approx(0.0f));
    REQUIRE(p.distance == Approx(5.0f));
    REQUIRE(p.lineDistance == Approx(0.0f));
  }
}

TEST_CASE("editor geometry findSharedEdgesNear", "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("west", square(0, 0, 10, 10));
  buffer.addRoom("east", square(10, 0, 10, 10));

  SECTION("a point on the shared edge finds it") {
    const std::vector<SharedEdgeHit> hits =
        findSharedEdgesNear(buffer, {10, 5}, 1.0f);
    REQUIRE_FALSE(hits.empty());
    // The shared wall is authored from both sides; both hits are valid
    // previews of the same place.
    for (const SharedEdgeHit &hit : hits) {
      REQUIRE(hit.t == Approx(0.5f));
      REQUIRE(hit.distance == Approx(0.0f));
      REQUIRE(hit.roomIndex < 2);
      // west's shared edge is 1, east's is 3 (Catch2 v2 cannot decompose
      // `a == 1 || a == 3` directly).
      const bool sideEdge = (hit.edgeIndex == 1) || (hit.edgeIndex == 3);
      REQUIRE(sideEdge);
    }
  }
  SECTION("a point on an exterior shared-less edge finds nothing") {
    // (5, 0) is west's bottom edge: exterior, not shared.
    REQUIRE(findSharedEdgesNear(buffer, {5, 0}, 1.0f).empty());
  }
  SECTION("maxDistance filters") {
    REQUIRE(findSharedEdgesNear(buffer, {12, 5}, 1.0f).empty());
    REQUIRE_FALSE(findSharedEdgesNear(buffer, {12, 5}, 3.0f).empty());
  }
  SECTION("nearest hit comes first") {
    // Two shared-edge candidates near (10, 5): the one at distance 0 wins
    // over the one at distance 2.
    const std::vector<SharedEdgeHit> hits =
        findSharedEdgesNear(buffer, {10, 5}, 5.0f);
    REQUIRE_FALSE(hits.empty());
    for (std::size_t i = 1; i < hits.size(); ++i) {
      REQUIRE(hits[i].distance >= hits[i - 1].distance);
    }
  }
}

TEST_CASE("editor geometry isEdgeShared matches addDoor's rule", "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("west", square(0, 0, 10, 10));
  buffer.addRoom("east", square(10, 0, 10, 10));
  buffer.addRoom("lonely", {{30.0f, 0.0f}, {40.0f, 0.0f}, {35.0f, 8.0f}});

  REQUIRE(isEdgeShared(buffer, 0, 1)); // west|east
  REQUIRE(isEdgeShared(buffer, 1, 3)); // east|west
  REQUIRE_FALSE(isEdgeShared(buffer, 0, 0)); // exterior
  REQUIRE_FALSE(isEdgeShared(buffer, 2, 0)); // lonely room: nothing shared
  REQUIRE_FALSE(isEdgeShared(buffer, 9, 0)); // out of range: never shared
}