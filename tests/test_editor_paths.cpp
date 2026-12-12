// Path tool tests (the [editor] suite): headless coverage of the editor's
// window onto the navigation layer — buffer room pair -> compiled RoomIds ->
// findPath -> waypoint reporting (chain, per-hop door/status/weight, total).
// See path_tool.hpp. Everything links editor_lib only: no imgui, no GL.

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/path_tool.hpp"
#include "barricade_editor/rebuild.hpp"

#include "barricade/core/vec2.hpp"
#include "barricade/world/environment.hpp"

#include <catch.hpp>

#include <string>
#include <vector>

namespace {

using namespace barricade;
using namespace barricade::editor;

/// \brief An axis-aligned square ring, CCW from (x0, y0).
std::vector<Vec2> square(float x0, float y0, float w, float h) {
  return {{x0, y0}, {x0 + w, y0}, {x0 + w, y0 + h}, {x0, y0 + h}};
}

/// \brief A self-intersecting "bowtie" ring: invalid, so the rebuild skips
/// the room that uses it.
std::vector<Vec2> bowtie() {
  return {{0.0f, 0.0f}, {10.0f, 0.0f}, {0.0f, 10.0f}, {10.0f, 10.0f}};
}

/// \brief Three 10×10 rooms side by side (a at x=0, b at x=10, c at x=20),
/// rebuilt and compiled, with a door between each adjacent pair.
///
/// Doors: d0 on a's east edge (x=10, shared with b's west edge), d1 on b's
/// east edge (x=20, shared with c's west edge). All doors compile closed.
struct ChainFixture {
  EditBuffer buffer;
  RebuildReport report;
  Environment env;

  ChainFixture() {
    buffer.addRoom("a", square(0, 0, 10, 10));
    buffer.addRoom("b", square(10, 0, 10, 10));
    buffer.addRoom("c", square(20, 0, 10, 10));
    REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok); // a|b at (10, 5)
    REQUIRE(buffer.addDoor(1, 1, 0.5f, 1.0f).ok); // b|c at (20, 5)
    report = rebuildBlueprint(buffer);
    REQUIRE(report.clean());
    env.compile(report.blueprint);
  }
};

} // namespace

// ---------------------------------------------------------------------------
// The happy path: a three-room chain.
// ---------------------------------------------------------------------------

TEST_CASE("path tool finds the chain between distant buffer rooms",
          "[editor]") {
  const ChainFixture f;

  const EditorPathResult result = queryEditorPath(f.report, f.env, 0, 2);
  REQUIRE(result.status == PathResult::kOk);
  REQUIRE(result.rooms.size() == 3);
  REQUIRE(result.hops.size() == 2);
  // The chain runs a -> b -> c in buffer order.
  REQUIRE(result.bufferRooms == std::vector<std::size_t>({0, 1, 2}));
  for (std::size_t i = 0; i < result.rooms.size(); ++i) {
    REQUIRE(result.rooms[i] == f.report.roomIds[result.bufferRooms[i]]);
  }
  REQUIRE(result.rooms[0] == f.report.roomIds[0]);
  REQUIRE(result.rooms[2] == f.report.roomIds[2]);

  // Every hop spans rooms[i] -> rooms[i + 1] and carries the exact edge
  // Dijkstra traversed: pin the edge<->room alignment (a reversed or swapped
  // report would fail here), then check the door state and cost.
  for (std::size_t i = 0; i < result.hops.size(); ++i) {
    const PathHop &hop = result.hops[i];
    REQUIRE(hop.from == result.rooms[i]);
    REQUIRE(hop.to == result.rooms[i + 1]);
    REQUIRE(hop.edge.to == hop.to);
    const bool doorOnHop =
        hop.edge.doorRoom == hop.from || hop.edge.doorRoom == hop.to;
    REQUIRE(doorOnHop);
    REQUIRE(hop.doorStatus.has_value());
    REQUIRE(*hop.doorStatus == DoorStatus::kClosed);
    REQUIRE(hop.weight == Approx(2.0));
  }
  REQUIRE(result.totalWeight == Approx(4.0));
  REQUIRE(result.message.find("route found") != std::string::npos);
}

TEST_CASE("path tool queries the reverse direction and isolated queries",
          "[editor]") {
  const ChainFixture f;

  // Reverse: c -> a walks the same doors back.
  const EditorPathResult reverse = queryEditorPath(f.report, f.env, 2, 0);
  REQUIRE(reverse.status == PathResult::kOk);
  REQUIRE(reverse.bufferRooms == std::vector<std::size_t>({2, 1, 0}));
  REQUIRE(reverse.totalWeight == Approx(4.0));

  // Adjacent rooms: a direct single hop.
  const EditorPathResult hop = queryEditorPath(f.report, f.env, 0, 1);
  REQUIRE(hop.status == PathResult::kOk);
  REQUIRE(hop.rooms.size() == 2);
  REQUIRE(hop.hops.size() == 1);
  REQUIRE(hop.totalWeight == Approx(2.0));
}

TEST_CASE("path tool reports live door state and weights at query time",
          "[editor]") {
  ChainFixture f;

  const EditorPathResult before = queryEditorPath(f.report, f.env, 0, 2);
  REQUIRE(before.status == PathResult::kOk);
  REQUIRE(before.totalWeight == Approx(4.0));

  // Opening the first door makes that hop cost 1.0; the query re-resolves
  // weights live, so no recompile is needed.
  const std::size_t firstDoor = before.hops[0].edge.doorIndex;
  REQUIRE(ok(f.env.openDoorByIndex(firstDoor)));
  const EditorPathResult after = queryEditorPath(f.report, f.env, 0, 2);
  REQUIRE(after.status == PathResult::kOk);
  REQUIRE(after.hops.size() == 2);
  REQUIRE(*after.hops[0].doorStatus == DoorStatus::kOpen);
  REQUIRE(after.hops[0].weight == Approx(1.0));
  REQUIRE(*after.hops[1].doorStatus == DoorStatus::kClosed);
  REQUIRE(after.hops[1].weight == Approx(2.0));
  REQUIRE(after.totalWeight == Approx(3.0));
}

// ---------------------------------------------------------------------------
// Failure outcomes.
// ---------------------------------------------------------------------------

TEST_CASE("path tool answers kNoRoute for an unconnected goal", "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10)); // No door between them.
  const RebuildReport report = rebuildBlueprint(buffer);
  REQUIRE(report.clean());
  Environment env;
  env.compile(report.blueprint);

  const EditorPathResult result = queryEditorPath(report, env, 0, 1);
  REQUIRE(result.status == PathResult::kNoRoute);
  REQUIRE(result.rooms.empty());
  REQUIRE(result.hops.empty());
  REQUIRE(result.totalWeight == Approx(0.0));
  REQUIRE(result.message.find("no route") != std::string::npos);
}

TEST_CASE("path tool rejects same-room, out-of-range, and skipped rooms",
          "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("bad", bowtie()); // Invalid ring: the rebuild skips it.
  buffer.addRoom("c", square(10, 0, 10, 10));
  const RebuildReport report = rebuildBlueprint(buffer);
  REQUIRE(report.skippedRooms == 1);
  REQUIRE_FALSE(report.roomIds[1].valid());
  Environment env;
  env.compile(report.blueprint);

  // Same room (buffer index; the compiled ids are equal too).
  const EditorPathResult same = queryEditorPath(report, env, 0, 0);
  REQUIRE(same.status == PathResult::kInvalidEndpoints);
  REQUIRE(same.rooms.empty());
  REQUIRE(same.message.find("same room") != std::string::npos);

  // Out-of-range index.
  const EditorPathResult oob = queryEditorPath(report, env, 0, 9);
  REQUIRE(oob.status == PathResult::kInvalidEndpoints);
  REQUIRE(oob.rooms.empty());
  REQUIRE(oob.message.find("out of range") != std::string::npos);

  // Index pointing at the room the rebuild skipped.
  const EditorPathResult skipped = queryEditorPath(report, env, 0, 1);
  REQUIRE(skipped.status == PathResult::kInvalidEndpoints);
  REQUIRE(skipped.rooms.empty());
  REQUIRE(skipped.message.find("skipped") != std::string::npos);
}

TEST_CASE("path tool passes through a stale report/env pairing", "[editor]") {
  // The caller keeps the report and the environment from the same Apply &
  // compile; here they deliberately disagree. The report knows three rooms,
  // but the environment was compiled from a two-room blueprint, so index 2
  // maps to a compiled id the environment never issued. The core's fail-safe
  // kInvalidEndpoints must pass through with its generic message rather than
  // crash or be misreported as "no route".
  EditBuffer big;
  big.addRoom("a", square(0, 0, 10, 10));
  big.addRoom("b", square(10, 0, 10, 10));
  big.addRoom("c", square(20, 0, 10, 10));
  const RebuildReport report = rebuildBlueprint(big);
  REQUIRE(report.clean());
  REQUIRE(report.roomIds.size() == 3);

  EditBuffer small;
  small.addRoom("a", square(0, 0, 10, 10));
  small.addRoom("b", square(10, 0, 10, 10));
  const RebuildReport smallReport = rebuildBlueprint(small);
  Environment env;
  env.compile(smallReport.blueprint); // issues ids 1 and 2 only.

  // Index 2 is in range and its id is valid per the report, but the env has
  // no vertex for it: findPath's fail-safe answer must pass through.
  const EditorPathResult result = queryEditorPath(report, env, 0, 2);
  REQUIRE(result.status == PathResult::kInvalidEndpoints);
  REQUIRE(result.rooms.empty());
  REQUIRE(result.hops.empty());
  REQUIRE(result.message.find("invalid endpoints") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Graph details: parallel doors and determinism.
// ---------------------------------------------------------------------------

TEST_CASE("path tool reports the edge Dijkstra chose among parallel doors",
          "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  // Two doors between the same pair: the graph carries two edges; the
  // query must pick exactly one of them, and identically every time.
  REQUIRE(buffer.addDoor(0, 1, 0.25f, 1.0f).ok);
  REQUIRE(buffer.addDoor(0, 1, 0.75f, 1.0f).ok);
  const RebuildReport report = rebuildBlueprint(buffer);
  REQUIRE(report.clean());
  Environment env;
  env.compile(report.blueprint);
  REQUIRE(env.doorsRuntime().size() == 2);

  // Both closed (equal weight): deterministic, and it picks one of the two.
  const EditorPathResult first = queryEditorPath(report, env, 0, 1);
  REQUIRE(first.status == PathResult::kOk);
  REQUIRE(first.hops.size() == 1);
  const std::size_t chosen = first.hops[0].edge.doorIndex;
  REQUIRE(chosen < 2);
  const EditorPathResult second = queryEditorPath(report, env, 0, 1);
  REQUIRE(second.hops[0].edge.doorIndex == chosen);
  REQUIRE(second.totalWeight == Approx(first.totalWeight));

  // Open the sibling — the door NOT chosen. It is now strictly cheaper
  // (1.0 vs 2.0), so the route must switch to it. Only a tool that reports
  // the edge Dijkstra actually traversed can see this; one that re-resolved
  // "the first edge between the pair" would still name `chosen`.
  const std::size_t sibling = 1 - chosen;
  REQUIRE(ok(env.openDoorByIndex(sibling)));
  const EditorPathResult after = queryEditorPath(report, env, 0, 1);
  REQUIRE(after.status == PathResult::kOk);
  REQUIRE(after.hops.size() == 1);
  REQUIRE(after.hops[0].edge.doorIndex == sibling);
  REQUIRE(*after.hops[0].doorStatus == DoorStatus::kOpen);
  REQUIRE(after.hops[0].weight == Approx(1.0));
  REQUIRE(after.totalWeight == Approx(1.0));
}

// ---------------------------------------------------------------------------
// Mapping contract: the query reads the report and env it is given.
// ---------------------------------------------------------------------------

TEST_CASE("path tool maps chain rooms back through the rebuild report",
          "[editor]") {
  // Rooms a, (invalid), c: the rebuild skips the middle room but keeps ids
  // dense, so c is issued id 2 at buffer index 2. Naive "id minus one"
  // arithmetic would map c's id to buffer index 1 — the skipped room — so
  // the query maps through the report, never through id math. The two doors
  // sit on the a|c shared wall at *different* world positions (the rings
  // traverse it in opposite directions, so equal t values would land on the
  // same point and the overlap rule would refuse the second).
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("bad", bowtie());
  buffer.addRoom("c", square(10, 0, 10, 10)); // shares a's east edge
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok); // (10, 5)
  REQUIRE(buffer.addDoor(2, 3, 0.25f, 1.0f).ok); // (10, 7.5)
  const RebuildReport report = rebuildBlueprint(buffer);
  REQUIRE(report.skippedRooms == 1);
  Environment env;
  env.compile(report.blueprint);

  const EditorPathResult result = queryEditorPath(report, env, 0, 2);
  REQUIRE(result.status == PathResult::kOk);
  REQUIRE(result.bufferRooms == std::vector<std::size_t>({0, 2}));
  REQUIRE(result.rooms.size() == 2);
  REQUIRE(result.rooms[0] == report.roomIds[0]);
  REQUIRE(result.rooms[1] == report.roomIds[2]);

  // A query touching the skipped room fails before the graph is consulted.
  const EditorPathResult bad = queryEditorPath(report, env, 1, 2);
  REQUIRE(bad.status == PathResult::kInvalidEndpoints);
}