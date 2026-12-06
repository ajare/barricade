// SIM-009: Door tests.
//
// Covers the ticket's acceptance criteria: doors are authored against room
// edges in the blueprint, compilation resolves them onto the shared wall,
// status drives passability, and recompiles keep doors addressable. Also
// covers the wall-cutting pipeline (shared-boundary merging, T-junction
// splits) and compile determinism. See
// docs/proposals/sim-009-world-objects-and-doors.md and
// docs/systems/blueprint-compilation.md.

#include "barricade/world/blueprint.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/wall.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/world/world_state.hpp"

#include <catch.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

using namespace barricade;

// Door types are value types: copyable, no identity.
static_assert(std::is_copy_constructible_v<DoorDefinition>);
static_assert(std::is_copy_constructible_v<DoorRuntime>);
static_assert(std::is_copy_constructible_v<WallRuntime>);

namespace {

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// CCW 10×10 square at the origin. Edges:
/// 0: (0,0)→(10,0), 1: (10,0)→(10,10), 2: (10,10)→(0,10), 3: (0,10)→(0,0).
std::vector<Vec2> roomA() {
  return {{0, 0}, {10, 0}, {10, 10}, {0, 10}};
}

/// 10×10 square to the right of A; shares A's edge 1 exactly (reversed).
/// Edges: 0: (10,0)→(20,0), 1: (20,0)→(20,10), 2: (20,10)→(10,10),
/// 3: (10,10)→(10,0).
std::vector<Vec2> roomB() {
  return {{10, 0}, {20, 0}, {20, 10}, {10, 10}};
}

/// CW variant of B: same ring, opposite winding.
std::vector<Vec2> roomBReversed() {
  return {{10, 0}, {10, 10}, {20, 10}, {20, 0}};
}

/// 10×10 square below A; shares A's edge 0 exactly (reversed).
/// Edges: 0: (0,-10)→(10,-10), 1: (10,-10)→(10,0), 2: (10,0)→(0,0),
/// 3: (0,0)→(0,-10).
std::vector<Vec2> roomD() {
  return {{0, -10}, {10, -10}, {10, 0}, {0, 0}};
}

/// 10×10 square below-right of A, overlapping A's bottom edge from (5,0) to
/// (15,0): a T-junction at (5,0) and (10,0). Edges:
/// 0: (5,0)→(15,0), 1: (15,0)→(15,-10), 2: (15,-10)→(5,-10),
/// 3: (5,-10)→(5,0).
std::vector<Vec2> roomC() {
  return {{5, 0}, {15, 0}, {15, -10}, {5, -10}};
}

/// Build a valid definition or fail the test.
RoomDefinition makeRoom(const std::vector<Vec2> &vertices,
                        const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  return std::move(*def);
}

/// Register a room in the blueprint (no compile; tests compile explicitly).
RoomId addRoom(Blueprint &bp, const std::vector<Vec2> &vertices,
               const std::string &name = "room") {
  const RoomDefinition def = makeRoom(vertices, name);
  RoomId id;
  REQUIRE(bp.addRoom(def, id) == Status::kOk);
  return id;
}

/// Two rooms sharing an edge, with a door authored on A's shared edge.
struct DoorFixture {
  Blueprint bp;
  Environment env;
  RoomId a;
  RoomId b;
};

DoorFixture makeDoorFixture() {
  DoorFixture f;
  f.a = addRoom(f.bp, roomA(), "a");
  f.b = addRoom(f.bp, roomB(), "b");
  REQUIRE(f.bp.addDoor(f.a, 1, 0.5f, 1.0f) == Status::kOk);
  f.env.compile(f.bp);
  return f;
}

/// Convenience: the runtime door at authoring coordinates, failing if absent.
DoorRuntime doorAt(const Environment &env, RoomId room, std::size_t edgeIndex,
                   float t) {
  REQUIRE(env.doorStatus(room, edgeIndex, t).has_value());
  for (const DoorRuntime &door : env.doorsRuntime()) {
    if (door.room == room && door.edgeIndex == edgeIndex &&
        std::fabs(door.t - t) <= kGeometryEpsilon) {
      return door;
    }
  }
  CAPTURE("door not found in doorsRuntime()");
  REQUIRE(false);
  return DoorRuntime{};
}

/// The wall index referenced by both rooms' runtimes, failing if none.
std::size_t sharedWallIndex(const RoomRuntime &lhs, const RoomRuntime &rhs) {
  for (const std::size_t w : lhs.wallIndices) {
    if (std::find(rhs.wallIndices.begin(), rhs.wallIndices.end(), w) !=
        rhs.wallIndices.end()) {
      return w;
    }
  }
  CAPTURE("no wall referenced by both rooms");
  REQUIRE(false);
  return 0;
}

} // namespace

// ---------------------------------------------------------------------------
// Blueprint::addDoor validation
// ---------------------------------------------------------------------------

TEST_CASE("Blueprint: addDoor accepts a shared edge and rejects exterior ones",
          "[door]") {
  Blueprint bp;
  const RoomId a = addRoom(bp, roomA(), "a");
  const RoomId b = addRoom(bp, roomB(), "b");

  // A's edge 1 is shared with B's edge 3 (exact, reversed).
  REQUIRE(bp.addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
  // B's edge 3 is shared the other way round.
  REQUIRE(bp.addDoor(b, 3, 0.25f, 2.0f) == Status::kOk);
  REQUIRE(bp.doors().size() == 2u);

  // A's edge 0 is collinear with B's edge 0 but only touches at (10,0):
  // an endpoint touch is not a shared wall — no door there.
  REQUIRE(bp.addDoor(a, 0, 1.0f, 1.0f) == Status::kFailure);
  // A's edge 2 faces open space.
  REQUIRE(bp.addDoor(a, 2, 0.5f, 1.0f) == Status::kFailure);
  REQUIRE(bp.doors().size() == 2u); // failures record nothing

  // The accepted definitions keep their authoring inputs verbatim.
  REQUIRE(bp.doors()[0].room == a);
  REQUIRE(bp.doors()[0].edgeIndex == 1u);
  REQUIRE(bp.doors()[0].t == Approx(0.5f));
  REQUIRE(bp.doors()[0].width == Approx(1.0f));
}

TEST_CASE("Blueprint: addDoor rejects invalid inputs", "[door]") {
  Blueprint bp;
  const RoomId a = addRoom(bp, roomA(), "a");
  const RoomId b = addRoom(bp, roomB(), "b");

  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();

  // Unknown / invalid room.
  REQUIRE(bp.addDoor(RoomId(999), 1, 0.5f, 1.0f) == Status::kFailure);
  REQUIRE(bp.addDoor(invalidId<RoomId>(), 1, 0.5f, 1.0f) == Status::kFailure);
  // Edge index out of range (4 edges: valid 0..3).
  REQUIRE(bp.addDoor(a, 4, 0.5f, 1.0f) == Status::kFailure);
  REQUIRE(bp.addDoor(a, 999, 0.5f, 1.0f) == Status::kFailure);
  // t outside [0, 1], including NaN.
  REQUIRE(bp.addDoor(a, 1, -0.1f, 1.0f) == Status::kFailure);
  REQUIRE(bp.addDoor(a, 1, 1.1f, 1.0f) == Status::kFailure);
  REQUIRE(bp.addDoor(a, 1, nan, 1.0f) == Status::kFailure);
  // Width not positive / not finite.
  REQUIRE(bp.addDoor(a, 1, 0.5f, 0.0f) == Status::kFailure);
  REQUIRE(bp.addDoor(a, 1, 0.5f, -1.0f) == Status::kFailure);
  REQUIRE(bp.addDoor(a, 1, 0.5f, nan) == Status::kFailure);
  REQUIRE(bp.addDoor(a, 1, 0.5f, inf) == Status::kFailure);
  REQUIRE(bp.doors().empty());

  // Positive control: valid inputs on the other room's shared edge pass.
  REQUIRE(bp.addDoor(b, 3, 0.5f, 1.0f) == Status::kOk);

  // Boundary values that are valid.
  REQUIRE(bp.addDoor(a, 1, 0.0f, 1.0f) == Status::kOk);
  REQUIRE(bp.addDoor(a, 1, 1.0f, 1.0f) == Status::kOk);
}

TEST_CASE("Blueprint: addDoor rejects a near-duplicate", "[door]") {
  Blueprint bp;
  const RoomId a = addRoom(bp, roomA(), "a");
  addRoom(bp, roomB(), "b");

  REQUIRE(bp.addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
  // The authoring coordinate triple is the door's identity, and runtime
  // queries match t within kGeometryEpsilon: anything closer than the
  // tolerance would be indistinguishable from the first door, so it is
  // rejected at authoring time.
  REQUIRE(bp.addDoor(a, 1, 0.5f + 5e-7f, 1.0f) == Status::kFailure);
  REQUIRE(bp.addDoor(a, 1, 0.5f - 5e-7f, 1.0f) == Status::kFailure);
  // A different t beyond the tolerance is a different door.
  REQUIRE(bp.addDoor(a, 1, 0.5f + 1e-3f, 1.0f) == Status::kOk);
  REQUIRE(bp.doors().size() == 2u);
}

TEST_CASE("Blueprint: addDoor accepts a partial (T-junction) overlap",
          "[door]") {
  Blueprint bp;
  const RoomId a = addRoom(bp, roomA(), "a");
  const RoomId c = addRoom(bp, roomC(), "c");
  // C's edge 0 overlaps A's edge 0 from (5,0) to (10,0) only.
  REQUIRE(bp.addDoor(a, 0, 0.75f, 1.0f) == Status::kOk);
  REQUIRE(bp.addDoor(c, 0, 0.25f, 1.0f) == Status::kOk);
  // Sharing is an edge-level property (SIM-009 contract): a door anywhere
  // on a partially-shared edge is accepted — including a position outside
  // the overlap itself. Position-level refinement is a deliberate
  // follow-up, not part of this ticket.
  REQUIRE(bp.addDoor(a, 0, 0.25f, 1.0f) == Status::kOk);
}

// ---------------------------------------------------------------------------
// Compile: wall cutting and door resolution
// ---------------------------------------------------------------------------

TEST_CASE("Compile: a shared boundary collapses to one wall referenced twice",
          "[door]") {
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomA(), "a");
  const RoomId b = addRoom(bp, roomB(), "b");
  env.compile(bp);

  // Two squares sharing one edge: 4 + 4 edges minus the shared wall.
  REQUIRE(env.walls().size() == 7u);

  // Both rooms reference the shared wall by the same index.
  const RoomRuntime &ra = env.roomsRuntime().at(a);
  const RoomRuntime &rb = env.roomsRuntime().at(b);
  REQUIRE(ra.wallIndices.size() == 4u);
  REQUIRE(rb.wallIndices.size() == 4u);
  std::size_t sharedCount = 0;
  for (const std::size_t wa : ra.wallIndices) {
    if (std::find(rb.wallIndices.begin(), rb.wallIndices.end(), wa) !=
        rb.wallIndices.end()) {
      ++sharedCount;
    }
  }
  REQUIRE(sharedCount == 1u);

  // The shared wall runs (10,0)→(10,10) in canonical orientation.
  const WallRuntime &wall = env.walls()[sharedWallIndex(ra, rb)];
  REQUIRE(approxEqual(wall.start, Vec2{10, 0}));
  REQUIRE(approxEqual(wall.end, Vec2{10, 10}));
}

TEST_CASE("Compile: a door resolves onto the shared wall", "[door]") {
  const DoorFixture f = makeDoorFixture();

  REQUIRE(f.env.doorsRuntime().size() == 1u);
  const DoorRuntime &door = f.env.doorsRuntime().front();
  // Authoring coordinates round-trip unchanged.
  REQUIRE(door.room == f.a);
  REQUIRE(door.edgeIndex == 1u);
  REQUIRE(door.t == Approx(0.5f));
  REQUIRE(door.width == Approx(1.0f));
  // The door point (10, 5) sits mid-wall.
  REQUIRE(door.wallT == Approx(0.5f));
  const WallRuntime &wall = f.env.walls().at(door.wallIndex);
  REQUIRE(pointOnSegment(Vec2{10, 5}, wall.start, wall.end));
  REQUIRE(door.status == DoorStatus::kClosed);
}

TEST_CASE("Compile: a T-junction cuts walls at the vertex positions",
          "[door]") {
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomA(), "a");
  const RoomId c = addRoom(bp, roomC(), "c");
  // Doors at the same physical point (7.5, 0), authored from both rooms.
  REQUIRE(bp.addDoor(a, 0, 0.75f, 1.0f) == Status::kOk);
  REQUIRE(bp.addDoor(c, 0, 0.25f, 1.0f) == Status::kOk);
  env.compile(bp);

  // A's bottom edge is cut at (5,0) by C's vertex; C's top edge is cut at
  // (10,0) by A's vertex. Walls: A 2+3, C 2+3, minus the merged (5,0)→(10,0).
  REQUIRE(env.walls().size() == 9u);

  // Exactly one wall contains (7.5, 0): the merged segment (5,0)→(10,0).
  std::size_t containing = 0;
  for (const WallRuntime &wall : env.walls()) {
    if (pointOnSegment(Vec2{7.5f, 0}, wall.start, wall.end)) {
      REQUIRE_FALSE(pointOnSegment(Vec2{2.5f, 0}, wall.start, wall.end));
      ++containing;
      REQUIRE(wall.start.x == Approx(5.0f));
      REQUIRE(wall.end.x == Approx(10.0f));
    }
  }
  REQUIRE(containing == 1u);

  // Both doors resolve onto that same wall, mid-point.
  REQUIRE(doorAt(env, a, 0, 0.75f).wallT == Approx(0.5f));
  REQUIRE(doorAt(env, c, 0, 0.25f).wallT == Approx(0.5f));
  REQUIRE(doorAt(env, a, 0, 0.75f).wallIndex ==
          doorAt(env, c, 0, 0.25f).wallIndex);

  // Room runtimes: A references the merged wall, C references it too.
  const RoomRuntime &ra = env.roomsRuntime().at(a);
  const RoomRuntime &rc = env.roomsRuntime().at(c);
  REQUIRE(ra.wallIndices.size() == 5u); // bottom edge cut into 2
  REQUIRE(rc.wallIndices.size() == 5u);
}

TEST_CASE("Compile: recompiling resets door status and keeps addressing",
          "[door]") {
  DoorFixture f = makeDoorFixture();
  REQUIRE(f.env.openDoor(f.a, 1, 0.5f) == Status::kOk);
  REQUIRE(f.env.isConnected(f.a, f.b) == false); // connectivity is separate
  REQUIRE(f.env.connectRooms(f.a, f.b) == Status::kOk);

  // Author another room sharing A's bottom edge, then recompile.
  addRoom(f.bp, roomD(), "d");
  f.env.compile(f.bp);

  // The door is still addressable by its authoring coordinates — but its
  // runtime status reset to closed (runtime state is derived, not persisted).
  REQUIRE(f.env.doorStatus(f.a, 1, 0.5f) == DoorStatus::kClosed);
  REQUIRE_FALSE(f.env.isPassable(f.a, 1, 0.5f));
  REQUIRE(f.env.openDoor(f.a, 1, 0.5f) == Status::kOk);
  REQUIRE(f.env.isPassable(f.a, 1, 0.5f));

  // Connectivity survived the recompile (it is explicit, not derived).
  REQUIRE(f.env.isConnected(f.a, f.b));

  // The new room merged with A's bottom edge: 7 + 4 - 1 walls.
  REQUIRE(f.env.walls().size() == 10u);
  REQUIRE(f.env.doorsRuntime().size() == 1u);
}

TEST_CASE("Compile: doors at edge endpoints resolve", "[door]") {
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomA(), "a");
  addRoom(bp, roomB(), "b");
  REQUIRE(bp.addDoor(a, 1, 0.0f, 1.0f) == Status::kOk); // corner (10,0)
  REQUIRE(bp.addDoor(a, 1, 1.0f, 1.0f) == Status::kOk); // corner (10,10)
  env.compile(bp);

  REQUIRE(env.doorsRuntime().size() == 2u);
  REQUIRE(env.doorStatus(a, 1, 0.0f) == DoorStatus::kClosed);
  REQUIRE(env.doorStatus(a, 1, 1.0f) == DoorStatus::kClosed);
  REQUIRE(env.doorsRuntime()[0].wallT == Approx(0.0f));
  REQUIRE(env.doorsRuntime()[1].wallT == Approx(1.0f));
}

TEST_CASE("Compile: a door exactly at a cut point resolves", "[door]") {
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomA(), "a");
  const RoomId c = addRoom(bp, roomC(), "c");
  // (5,0) is the T-junction vertex where C's ring cuts A's bottom edge;
  // t = 0.5 on A's edge 0 lands exactly on that cut.
  REQUIRE(bp.addDoor(a, 0, 0.5f, 1.0f) == Status::kOk);
  env.compile(bp);

  REQUIRE(env.doorsRuntime().size() == 1u);
  REQUIRE(env.doorStatus(a, 0, 0.5f) == DoorStatus::kClosed);
  REQUIRE(env.openDoor(a, 0, 0.5f) == Status::kOk);
  // Whichever adjacent wall it lands on, the door sits at that wall's end.
  const DoorRuntime &door = doorAt(env, a, 0, 0.5f);
  REQUIRE((door.wallT < 1e-6f || door.wallT > 1.0f - 1e-6f));
  // The resolved wall touches C's corner vertex — the T-junction point
  // that cut A's edge. (Which of the two adjacent walls wins at an exact
  // cut point is sort-order-arbitrary but deterministic; position-level
  // refinement is a deliberate follow-up.)
  const WallRuntime &doorWall = env.walls().at(door.wallIndex);
  const Vec2 junction = bp.room(c)->vertices().front();
  REQUIRE((approxEqual(doorWall.start, junction) ||
           approxEqual(doorWall.end, junction)));
}

TEST_CASE("Compile: doors resolve at large coordinate offsets", "[door]") {
  // Float-precision guard: rooms far from the origin (the codebase
  // explicitly supports 1e5-scale offsets — cf. the signedArea translation
  // test) still resolve doors onto the correct wall. Resolution matches in
  // the source edge's parameter space, so no geometric round-trip error is
  // introduced.
  const float off = 1e5f;
  const std::vector<Vec2> farA{{off, off},
                               {off + 10, off},
                               {off + 10, off + 10},
                               {off, off + 10}};
  const std::vector<Vec2> farB{{off + 10, off},
                               {off + 20, off},
                               {off + 20, off + 10},
                               {off + 10, off + 10}};
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, farA, "a");
  addRoom(bp, farB, "b");
  REQUIRE(bp.addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
  env.compile(bp);

  REQUIRE(env.doorsRuntime().size() == 1u);
  const DoorRuntime &door = env.doorsRuntime().front();
  REQUIRE(door.wallT == Approx(0.5f));
  const WallRuntime &wall = env.walls().at(door.wallIndex);
  REQUIRE(pointOnSegment(Vec2{off + 10, off + 5}, wall.start, wall.end));
  REQUIRE_FALSE(env.isPassable(a, 1, 0.5f));
  REQUIRE(env.openDoor(a, 1, 0.5f) == Status::kOk);
  REQUIRE(env.isPassable(a, 1, 0.5f));
}

// ---------------------------------------------------------------------------
// Door status and passability
// ---------------------------------------------------------------------------

TEST_CASE("Door: status drives passability through the open/close cycle",
          "[door]") {
  DoorFixture f = makeDoorFixture();

  // Fresh compile: closed and impassable.
  REQUIRE(f.env.doorStatus(f.a, 1, 0.5f) == DoorStatus::kClosed);
  REQUIRE_FALSE(f.env.isPassable(f.a, 1, 0.5f));

  REQUIRE(f.env.openDoor(f.a, 1, 0.5f) == Status::kOk);
  REQUIRE(f.env.doorStatus(f.a, 1, 0.5f) == DoorStatus::kOpen);
  REQUIRE(f.env.isPassable(f.a, 1, 0.5f));

  // Re-opening an open door: successful no-op.
  REQUIRE(f.env.openDoor(f.a, 1, 0.5f) == Status::kOk);
  REQUIRE(f.env.isPassable(f.a, 1, 0.5f));

  REQUIRE(f.env.closeDoor(f.a, 1, 0.5f) == Status::kOk);
  REQUIRE(f.env.doorStatus(f.a, 1, 0.5f) == DoorStatus::kClosed);
  REQUIRE_FALSE(f.env.isPassable(f.a, 1, 0.5f));

  // Re-closing a closed door: successful no-op.
  REQUIRE(f.env.closeDoor(f.a, 1, 0.5f) == Status::kOk);
}

TEST_CASE("Door: unknown coordinates fail safely", "[door]") {
  DoorFixture f = makeDoorFixture();

  // No door at these authoring coordinates.
  REQUIRE_FALSE(f.env.isPassable(f.a, 0, 0.5f));
  REQUIRE_FALSE(f.env.isPassable(f.b, 3, 0.5f)); // other side: no definition
  REQUIRE_FALSE(f.env.isPassable(RoomId(999), 1, 0.5f));
  REQUIRE_FALSE(f.env.isPassable(invalidId<RoomId>(), 1, 0.5f));
  REQUIRE_FALSE(f.env.isPassable(f.a, 1, 0.25f)); // t outside tolerance

  REQUIRE_FALSE(f.env.doorStatus(f.a, 0, 0.5f).has_value());
  REQUIRE_FALSE(f.env.doorStatus(RoomId(999), 1, 0.5f).has_value());

  REQUIRE(f.env.openDoor(f.a, 0, 0.5f) == Status::kFailure);
  REQUIRE(f.env.closeDoor(RoomId(999), 1, 0.5f) == Status::kFailure);
  REQUIRE(f.env.doorStatus(f.a, 1, 0.5f) == DoorStatus::kClosed); // untouched
}

TEST_CASE("Door: passability vocabulary matches the domain model", "[door]") {
  // CONTEXT.md: a door connects two rooms and its status governs whether
  // the connection may be traversed. kBroken/kDestroyed no longer seal the
  // opening, so they pass; kLocked blocks like kClosed.
  REQUIRE(statusAllowsPassage(DoorStatus::kOpen));
  REQUIRE(statusAllowsPassage(DoorStatus::kBroken));
  REQUIRE(statusAllowsPassage(DoorStatus::kDestroyed));
  REQUIRE_FALSE(statusAllowsPassage(DoorStatus::kClosed));
  REQUIRE_FALSE(statusAllowsPassage(DoorStatus::kLocked));
}

// ---------------------------------------------------------------------------
// Determinism
// ---------------------------------------------------------------------------

TEST_CASE("Compile: identical blueprints produce identical runtime state",
          "[door]") {
  auto build = [](bool reversedWinding) {
    Blueprint bp;
    Environment env;
    const RoomId a = addRoom(bp, roomA(), "a");
    const RoomId b = addRoom(bp, reversedWinding ? roomBReversed() : roomB(),
                             "b");
    REQUIRE(bp.addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    env.compile(bp);
    return std::make_tuple(a, b, env);
  };

  const auto [a1, b1, env1] = build(false);
  const auto [a2, b2, env2] = build(false);
  const auto [a3, b3, env3] = build(true);

  // Same blueprint sequence → byte-identical runtime state.
  REQUIRE(env1.walls().size() == env2.walls().size());
  for (std::size_t i = 0; i < env1.walls().size(); ++i) {
    REQUIRE(env1.walls()[i].start.x == env2.walls()[i].start.x);
    REQUIRE(env1.walls()[i].start.y == env2.walls()[i].start.y);
    REQUIRE(env1.walls()[i].end.x == env2.walls()[i].end.x);
    REQUIRE(env1.walls()[i].end.y == env2.walls()[i].end.y);
  }
  REQUIRE(env1.doorsRuntime().size() == env2.doorsRuntime().size());
  REQUIRE(env1.roomsRuntime().at(a1).wallIndices ==
          env2.roomsRuntime().at(a2).wallIndices);
  REQUIRE(env1.roomsRuntime().at(b1).wallIndices ==
          env2.roomsRuntime().at(b2).wallIndices);

  // Reversed winding of the shared room: the same walls result (the shared
  // boundary is authored from the other side), so the door — authored from
  // A — still resolves onto the same geometry.
  REQUIRE(env1.walls().size() == env3.walls().size());
  for (std::size_t i = 0; i < env1.walls().size(); ++i) {
    REQUIRE(env1.walls()[i].start == env3.walls()[i].start);
    REQUIRE(env1.walls()[i].end == env3.walls()[i].end);
  }
  REQUIRE(env3.doorsRuntime().front().wallT ==
          Approx(env1.doorsRuntime().front().wallT));
}

TEST_CASE("Compile: an empty blueprint compiles to empty runtime state",
          "[door]") {
  Blueprint bp;
  Environment env;
  env.compile(bp);
  REQUIRE(env.walls().empty());
  REQUIRE(env.roomsRuntime().empty());
  REQUIRE(env.doorsRuntime().empty());
  // Recompiling the empty blueprint repeatedly stays empty.
  env.compile(bp);
  REQUIRE(env.walls().empty());
}

// ---------------------------------------------------------------------------
// Integration with the world (SIM-003 ownership wiring)
// ---------------------------------------------------------------------------

TEST_CASE("WorldState: blueprint and environment wire through the world",
          "[door]") {
  WorldState world;
  const RoomId a = addRoom(world.blueprint(), roomA(), "a");
  const RoomId b = addRoom(world.blueprint(), roomB(), "b");
  REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
  world.environment().compile(world.blueprint());

  REQUIRE(world.environment().doorsRuntime().size() == 1u);
  REQUIRE_FALSE(world.environment().isPassable(a, 1, 0.5f));
  REQUIRE(world.environment().openDoor(a, 1, 0.5f) == Status::kOk);
  REQUIRE(world.environment().isPassable(a, 1, 0.5f));
  REQUIRE(world.blueprint().doors().size() == 1u);
  REQUIRE(world.blueprint().hasRoom(a));
  REQUIRE(world.blueprint().hasRoom(b));
  REQUIRE(world.environment().roomsRuntime().size() == 2u);
  REQUIRE(world.environment().walls().size() == 7u);
}