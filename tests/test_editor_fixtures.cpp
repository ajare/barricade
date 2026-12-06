// Issue #69: fixture tests (acceptance criterion 7).
//
// Every file in tests/fixtures/blueprints/ is loaded, rebuilt and compiled
// here, and the compiled wall set is asserted against hand-derived
// expectations: wall merging (collinear splits, dedupe by endpoint set)
// and door resolution onto merged walls. The same files are also checked
// headlessly by the `check_fixtures` CMake target via the editor's
// --check mode; this suite asserts the *semantics*, not just the exit
// code.

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/editor_file.hpp"
#include "barricade_editor/rebuild.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/environment.hpp"

#include <catch.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using namespace barricade;
using namespace barricade::editor;

bool samePoint(const Vec2 &lhs, const Vec2 &rhs, float epsilon = 1e-3f) {
  return std::fabs(lhs.x - rhs.x) <= epsilon &&
         std::fabs(lhs.y - rhs.y) <= epsilon;
}

/// \brief True iff the wall spans {a, b} in either direction.
bool wallSpans(const WallRuntime &wall, const Vec2 &a, const Vec2 &b) {
  return (samePoint(wall.start, a) && samePoint(wall.end, b)) ||
         (samePoint(wall.start, b) && samePoint(wall.end, a));
}

std::size_t countWalls(const std::vector<WallRuntime> &walls, const Vec2 &a,
                       const Vec2 &b) {
  std::size_t count = 0;
  for (const WallRuntime &wall : walls) {
    count += wallSpans(wall, a, b) ? 1 : 0;
  }
  return count;
}

float totalWallLength(const std::vector<WallRuntime> &walls) {
  float total = 0.0f;
  for (const WallRuntime &wall : walls) {
    total += length(wall.end - wall.start);
  }
  return total;
}

/// \brief The world-space point a compiled door sits on, derived from the
/// resolved wall (direction-agnostic: robust to canonicalisation flips).
Vec2 doorPointOnWall(const Environment &env, const DoorRuntime &door) {
  const WallRuntime &wall = env.walls()[door.wallIndex];
  return wall.start + (wall.end - wall.start) * door.wallT;
}

struct Fixture {
  EditBuffer buffer;
  RebuildReport report;
  Environment env;
};

/// \brief Load + rebuild + compile a fixture; the shared preamble of every
/// test below. Also asserts the fixture is clean — every fixture is a
/// valid blueprint, so any skip would be a regression in the fixture set.
Fixture loadFixture(const std::string &name) {
  Fixture out;
  const std::filesystem::path path =
      std::filesystem::path(BARRICADE_FIXTURE_DIR) / name;
  const FileLoadResult result = loadBlueprintFile(path.string(), out.buffer);
  CAPTURE(name);
  REQUIRE(result.ok);
  REQUIRE(result.errors.empty());
  out.report = rebuildBlueprint(out.buffer);
  REQUIRE(out.report.clean());
  out.env.compile(out.report.blueprint);
  return out;
}

} // namespace

TEST_CASE("fixture single_room compiles to the hall's four walls",
          "[editor]") {
  const Fixture fx = loadFixture("single_room.json");
  REQUIRE(fx.env.walls().size() == 4);
  // A 10x10 hall: perimeter 40, four walls of 10 each.
  REQUIRE(totalWallLength(fx.env.walls()) == Approx(40.0f));
  REQUIRE(countWalls(fx.env.walls(), {0, 0}, {10, 0}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {10, 0}, {10, 10}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {10, 10}, {0, 10}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {0, 10}, {0, 0}) == 1);
  REQUIRE(fx.env.doorsRuntime().empty());
}

TEST_CASE("fixture two_rooms_door merges the shared wall once and resolves the door",
          "[editor]") {
  const Fixture fx = loadFixture("two_rooms_door.json");
  // 2 bottom + 2 top + 1 left + 1 right + 1 shared = 7. The collinear
  // overlap between west's edge 1 and east's edge 3 must dedupe to a
  // single wall, not survive as two.
  REQUIRE(fx.env.walls().size() == 7);
  REQUIRE(countWalls(fx.env.walls(), {10, 0}, {10, 10}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {0, 0}, {10, 0}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {10, 0}, {20, 0}) == 1);

  REQUIRE(fx.env.doorsRuntime().size() == 1);
  const DoorRuntime &door = fx.env.doorsRuntime()[0];
  // Authoring coordinates survive the round-trip verbatim.
  REQUIRE(door.room.raw() == 1); // buffer room 0 -> issued id 1
  REQUIRE(door.edgeIndex == 1);
  REQUIRE(door.t == Approx(0.5f));
  REQUIRE(door.width == Approx(1.0f));
  // The door resolves onto the shared wall, at its midpoint (so wallT is
  // 0.5 regardless of which direction canonicalisation picked).
  REQUIRE(wallSpans(fx.env.walls()[door.wallIndex], {10, 0}, {10, 10}));
  REQUIRE(door.wallT == Approx(0.5f));
  REQUIRE(samePoint(doorPointOnWall(fx.env, door), {10, 5}));
  // Compile resets door statuses.
  REQUIRE(door.status == DoorStatus::kClosed);
}

TEST_CASE("fixture two_rooms_two_doors resolves both doors onto the shared wall",
          "[editor]") {
  const Fixture fx = loadFixture("two_rooms_two_doors.json");
  REQUIRE(fx.env.walls().size() == 7);
  REQUIRE(fx.env.doorsRuntime().size() == 2);

  const DoorRuntime &first = fx.env.doorsRuntime()[0];
  const DoorRuntime &second = fx.env.doorsRuntime()[1];

  // Authored from opposite sides of the shared edge (room 0 edge 1
  // t=0.3 -> (10,3); room 1 edge 3 t=0.8 -> (10,2)) but both land on the
  // same merged wall.
  REQUIRE(first.wallIndex == second.wallIndex);
  REQUIRE(wallSpans(fx.env.walls()[first.wallIndex], {10, 0}, {10, 10}));
  REQUIRE(samePoint(doorPointOnWall(fx.env, first), {10, 3}));
  REQUIRE(samePoint(doorPointOnWall(fx.env, second), {10, 2}));
  REQUIRE(first.width == Approx(1.0f));
  REQUIRE(second.width == Approx(1.2f));
  // wallT follows the wall's canonical direction; the point check above
  // is the direction-agnostic truth, so only sanity-check here.
  REQUIRE(first.wallT >= 0.0f);
  REQUIRE(first.wallT <= 1.0f);
  REQUIRE(second.wallT >= 0.0f);
  REQUIRE(second.wallT <= 1.0f);
}

TEST_CASE("fixture t_junction splits and merges the overlapping walls correctly",
          "[editor]") {
  const Fixture fx = loadFixture("t_junction.json");
  // south's east edge is cut at the wing's corner (10,5); the wing's west
  // edge is cut at south's corner (10,10); the overlapping fragment
  // (10,5)-(10,10) dedupes to one wall. Result: 3 walls on x=10, plus 3
  // per room's remaining edges = 9.
  REQUIRE(fx.env.walls().size() == 9);
  REQUIRE(countWalls(fx.env.walls(), {10, 0}, {10, 5}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {10, 5}, {10, 10}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {10, 10}, {10, 15}) == 1);
  // The unsplit span must NOT exist: the cut points are real.
  REQUIRE(countWalls(fx.env.walls(), {10, 0}, {10, 10}) == 0);
  REQUIRE(countWalls(fx.env.walls(), {10, 5}, {10, 15}) == 0);
}

TEST_CASE("fixture concave_l compiles to the L's six walls", "[editor]") {
  const Fixture fx = loadFixture("concave_l.json");
  // A single room never merges with itself: one wall per edge.
  REQUIRE(fx.env.walls().size() == 6);
  // Perimeter: 10 + 5 + 5 + 5 + 5 + 10 = 40.
  REQUIRE(totalWallLength(fx.env.walls()) == Approx(40.0f));
  REQUIRE(countWalls(fx.env.walls(), {0, 0}, {10, 0}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {10, 0}, {10, 5}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {10, 5}, {5, 5}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {5, 5}, {5, 10}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {5, 10}, {0, 10}) == 1);
  REQUIRE(countWalls(fx.env.walls(), {0, 10}, {0, 0}) == 1);
}

TEST_CASE("every fixture in the directory is covered by this suite",
          "[editor]") {
  // Guard against a fixture being added without a test: the suite above
  // covers exactly these names; fail loudly if the directory drifts.
  std::vector<std::string> covered = {
      "single_room.json", "two_rooms_door.json", "two_rooms_two_doors.json",
      "t_junction.json", "concave_l.json"};
  std::vector<std::string> present;
  for (const auto &entry :
       std::filesystem::directory_iterator(BARRICADE_FIXTURE_DIR)) {
    if (entry.path().extension() == ".json") {
      present.push_back(entry.path().filename().string());
    }
  }
  std::sort(present.begin(), present.end());
  std::sort(covered.begin(), covered.end());
  REQUIRE(present == covered);
}