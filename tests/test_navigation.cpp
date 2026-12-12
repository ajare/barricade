// SIM-011: Navigation graph tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan of
// docs/proposals/sim-011-navigation-graph.md: doors are the single source
// of connectivity (an edge exists only where a door exists), routes are
// found over live-weighted edges (base 1.0 for open/broken/destroyed, base
// + 1 for closed, infinity for locked), results distinguish success / no
// route / invalid endpoints, structure changes only through compile, and
// identical blueprints produce identical graphs and paths. See
// docs/systems/navigation.md.

#include "barricade/world/blueprint.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/room.hpp"

#include <catch.hpp>

#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace barricade;

namespace {

// ---------------------------------------------------------------------------
// Shape fixtures
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy). Edges (ring
/// order): 0 bottom, 1 right, 2 top, 3 left.
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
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

/// Diagnostic label for a room id (ids have no operator<<).
std::string idStr(RoomId id) { return std::to_string(id.raw()); }

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// Two rooms sharing an edge (a's right edge / b's left edge) with one door
/// authored on a's shared edge at t = 0.5. After compile the door is
/// kClosed (compile resets every status).
struct TwoRoomFixture {
  Blueprint bp;
  Environment env;
  RoomId a;
  RoomId b;
};

TwoRoomFixture makeTwoRoomFixture() {
  TwoRoomFixture f;
  f.a = addRoom(f.bp, roomSquare(0.0f, 0.0f), "a");
  f.b = addRoom(f.bp, roomSquare(10.0f, 0.0f), "b");
  REQUIRE(f.bp.addDoor(f.a, 1, 0.5f, 1.0f) == Status::kOk);
  f.env.compile(f.bp);
  return f;
}

/// Chain a–b–c: three squares in a row, one door on each shared wall
/// (a's right edge, b's right edge). After compile both doors are kClosed.
struct ChainFixture {
  Blueprint bp;
  Environment env;
  RoomId a;
  RoomId b;
  RoomId c;
};

ChainFixture makeChainFixture() {
  ChainFixture f;
  f.a = addRoom(f.bp, roomSquare(0.0f, 0.0f), "a");
  f.b = addRoom(f.bp, roomSquare(10.0f, 0.0f), "b");
  f.c = addRoom(f.bp, roomSquare(20.0f, 0.0f), "c");
  REQUIRE(f.bp.addDoor(f.a, 1, 0.5f, 1.0f) == Status::kOk);
  REQUIRE(f.bp.addDoor(f.b, 1, 0.5f, 1.0f) == Status::kOk);
  f.env.compile(f.bp);
  return f;
}

/// Cost-preference fixture giving a→c two distinct-cost routes:
/// - a at the origin: [0,10]×[0,10];
/// - c directly below a: [0,10]×[-10,0] — a's bottom edge is shared with
///   c's top edge exactly (the direct a–c door);
/// - b to the right, straddling the a/c junction: [10,20]×[-5,5]. Its left
///   edge runs (10,5)→(10,-5), sharing (10,0)→(10,5) with a and
///   (10,-5)→(10,0) with c (T-junctions at (10,0), (10,5) and (10,-5)).
/// Doors: a–c on a's bottom edge; a–b on a's right edge at t=0.25 →
/// (10,2.5), inside the a–b shared segment; b–c on b's left edge at
/// t=0.75 → (10,-2.5), inside the b–c shared segment. All doors are kClosed
/// after compile.
struct TriangleFixture {
  Blueprint bp;
  Environment env;
  RoomId a;
  RoomId b;
  RoomId c;
};

TriangleFixture makeTriangleFixture() {
  TriangleFixture f;
  f.a = addRoom(f.bp, roomSquare(0.0f, 0.0f), "a");
  f.c = addRoom(f.bp, roomSquare(0.0f, -10.0f), "c");
  f.b = addRoom(f.bp, roomSquare(10.0f, -5.0f), "b");
  // Direct a–c door on a's bottom edge (shared with c exactly).
  REQUIRE(f.bp.addDoor(f.a, 0, 0.5f, 1.0f) == Status::kOk);
  // a–b door on a's right edge: (10, 2.5) lies inside the shared segment
  // (10,0)→(10,5).
  REQUIRE(f.bp.addDoor(f.a, 1, 0.25f, 1.0f) == Status::kOk);
  // b–c door on b's left edge: (10, -2.5) lies inside the shared segment
  // (10,-5)→(10,0).
  REQUIRE(f.bp.addDoor(f.b, 3, 0.75f, 1.0f) == Status::kOk);
  f.env.compile(f.bp);
  return f;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

/// The edge from `from` to `to`, or nullptr if none exists.
const NavigationEdge *findEdge(const Environment &env, RoomId from,
                               RoomId to) {
  for (const NavigationEdge &edge : env.navigation().edges(from)) {
    if (edge.to == to) {
      return &edge;
    }
  }
  return nullptr;
}

/// Validate a kOk path (§6's test-local helper): endpoints match the query,
/// no room repeats, and every consecutive pair is joined by at least one
/// edge whose door is currently unlocked (finite doorCrossingCost). When
/// `expectedWeight` is not NaN, the path's total crossing cost must equal it
/// too — the hand-computed optimum, i.e. the Dijkstra distance for the
/// graph. Run over every kOk result in the suite.
void requireValidPath(const Environment &env, RoomId from, RoomId to,
                      const std::vector<RoomId> &path,
                      double expectedWeight =
                          std::numeric_limits<double>::quiet_NaN()) {
  REQUIRE(path.size() >= 2u);
  REQUIRE(path.front() == from);
  REQUIRE(path.back() == to);

  // No duplicate rooms.
  for (std::size_t i = 0; i < path.size(); ++i) {
    for (std::size_t j = i + 1; j < path.size(); ++j) {
      CAPTURE(idStr(path[i]), idStr(path[j]));
      REQUIRE_FALSE(path[i] == path[j]);
    }
  }

  // Every hop is backed by a door that is not locked at query time; the
  // hops' crossing costs are summed for the optimality check below.
  double total = 0.0;
  for (std::size_t i = 0; i + 1 < path.size(); ++i) {
    const RoomId x = path[i];
    const RoomId y = path[i + 1];
    bool joined = false;
    for (const NavigationEdge &edge : env.navigation().edges(x)) {
      if (edge.to != y) {
        continue;
      }
      // Resolve the edge's door through its authoring-coordinate reference.
      const std::optional<DoorStatus> status =
          env.doorStatus(edge.doorRoom, edge.doorEdgeIndex, edge.doorT);
      if (status.has_value() &&
          doorCrossingCost(*status) < std::numeric_limits<double>::infinity()) {
        total += doorCrossingCost(*status);
        joined = true;
        break;
      }
    }
    CAPTURE(idStr(x) + " -> " + idStr(y));
    REQUIRE(joined);
  }

  // Optimality: the total crossing cost equals the hand-computed optimum.
  if (!std::isnan(expectedWeight)) {
    CAPTURE(total);
    REQUIRE(total == Approx(expectedWeight));
  }
}

} // namespace

// ---------------------------------------------------------------------------
// Cost policy table (§6)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: doorCrossingCost encodes the full policy table",
          "[navigation]") {
  const double inf = std::numeric_limits<double>::infinity();

  // Base cost: the opening no longer seals the doorway.
  REQUIRE(doorCrossingCost(DoorStatus::kOpen) == Approx(1.0));
  REQUIRE(doorCrossingCost(DoorStatus::kBroken) == Approx(1.0));
  REQUIRE(doorCrossingCost(DoorStatus::kDestroyed) == Approx(1.0));

  // Closed is passable at base + 1 — a cost, not a barrier.
  REQUIRE(doorCrossingCost(DoorStatus::kClosed) == Approx(2.0));
  REQUIRE(doorCrossingCost(DoorStatus::kClosed) ==
          doorCrossingCost(DoorStatus::kOpen) + 1.0);

  // Locked is impassable: infinity, never relaxed by Dijkstra.
  REQUIRE(doorCrossingCost(DoorStatus::kLocked) == inf);

  // kBroken/kDestroyed/kLocked are unreachable through today's public API
  // (no lock/damage operations exist), which is exactly why the pure policy
  // function carries the full table; only kOpen/kClosed are integration-
  // testable end-to-end (covered below).
}

// ---------------------------------------------------------------------------
// Known graphs, success (§6)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: chain A-B-C finds the hop-optimal route both ways",
          "[navigation]") {
  const ChainFixture f = makeChainFixture();

  // Fresh compile: every door is kClosed, so every edge carries base + 1.
  // With uniform weights the route is simply the chain.
  std::vector<RoomId> path;
  REQUIRE(f.env.findPath(f.a, f.c, path) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({f.a, f.b, f.c}));
  requireValidPath(f.env, f.a, f.c, path, 4.0); // two closed hops

  // Undirected: the reverse query finds the reversed chain.
  REQUIRE(f.env.findPath(f.c, f.a, path) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({f.c, f.b, f.a}));
  requireValidPath(f.env, f.c, f.a, path, 4.0);

  // Adjacent rooms route directly.
  REQUIRE(f.env.findPath(f.a, f.b, path) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({f.a, f.b}));
  requireValidPath(f.env, f.a, f.b, path, 2.0);
}

// ---------------------------------------------------------------------------
// No route / door-less edges (§6)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: rooms without a door have no route, however adjacent",
          "[navigation]") {
  // Regression case for the removed connectivity store: two rooms sharing a
  // wall — the exact pair connectRooms would have linked — still return no
  // route, because edges exist only where doors exist.
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomSquare(0.0f, 0.0f), "a");
  const RoomId b = addRoom(bp, roomSquare(10.0f, 0.0f), "b");
  // Deliberately no door between a and b.
  // An isolated room far from everything.
  const RoomId isolated = addRoom(bp, roomSquare(40.0f, 40.0f), "isolated");
  env.compile(bp);

  // Both rooms are vertices ...
  REQUIRE(env.navigation().hasRoom(a));
  REQUIRE(env.navigation().hasRoom(b));
  REQUIRE(env.navigation().hasRoom(isolated));
  // ... but no door, no edges.
  REQUIRE(env.navigation().edges(a).empty());
  REQUIRE(env.navigation().edges(b).empty());
  REQUIRE(env.navigation().edges(isolated).empty());

  std::vector<RoomId> path{a, b}; // stale content: must be cleared
  REQUIRE(env.findPath(a, b, path) == PathResult::kNoRoute);
  REQUIRE(path.empty());
  REQUIRE(env.findPath(b, a, path) == PathResult::kNoRoute);
  REQUIRE(path.empty());

  // The isolated room has no route against anything, in both directions.
  REQUIRE(env.findPath(a, isolated, path) == PathResult::kNoRoute);
  REQUIRE(path.empty());
  REQUIRE(env.findPath(isolated, a, path) == PathResult::kNoRoute);
  REQUIRE(path.empty());
  REQUIRE(env.findPath(b, isolated, path) == PathResult::kNoRoute);
  REQUIRE(path.empty());
  REQUIRE(env.findPath(isolated, b, path) == PathResult::kNoRoute);
  REQUIRE(path.empty());
}

// ---------------------------------------------------------------------------
// Invalid endpoints (§6)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: invalid endpoints are rejected and clear the out-path",
          "[navigation]") {
  const TwoRoomFixture f = makeTwoRoomFixture();

  // Unknown room id at either endpoint, including on the valid side.
  std::vector<RoomId> path{f.a, f.b}; // stale content: must be cleared
  REQUIRE(f.env.findPath(RoomId(999), f.b, path) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  REQUIRE(f.env.findPath(f.a, RoomId(999), path) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());

  // The invalid sentinel id fails like any other unknown id.
  REQUIRE(f.env.findPath(invalidId<RoomId>(), f.b, path) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  REQUIRE(f.env.findPath(f.a, invalidId<RoomId>(), path) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  REQUIRE(f.env.findPath(invalidId<RoomId>(), invalidId<RoomId>(), path) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());

  // from == to is invalid in both (trivially identical) orders —
  // "already there" is a character-location question, not a path result.
  REQUIRE(f.env.findPath(f.a, f.a, path) == PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  REQUIRE(f.env.findPath(f.b, f.b, path) == PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
}

// ---------------------------------------------------------------------------
// Door-state integration + live weights (§6: open-then-query)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: closed doors are routable and weights update live",
          "[navigation]") {
  TwoRoomFixture f = makeTwoRoomFixture();

  // Compile reset the door to closed.
  REQUIRE(f.env.doorStatus(f.a, 1, 0.5f) == DoorStatus::kClosed);

  // Exactly one edge per door, referencing it by authoring coordinates.
  const std::span<const NavigationEdge> edgesA = f.env.navigation().edges(f.a);
  REQUIRE(edgesA.size() == 1u);
  REQUIRE(edgesA[0].to == f.b);
  REQUIRE(edgesA[0].doorRoom == f.a);
  REQUIRE(edgesA[0].doorEdgeIndex == 1u);
  REQUIRE(edgesA[0].doorT == Approx(0.5f));

  // Closed is passable at base + 1: the route exists immediately.
  REQUIRE(edgeWeight(f.env, f.a, edgesA[0]) == Approx(2.0));
  std::vector<RoomId> path;
  REQUIRE(f.env.findPath(f.a, f.b, path) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({f.a, f.b}));
  requireValidPath(f.env, f.a, f.b, path, 2.0);

  // Open without recompiling: the weight drops to base live — the graph was
  // never rebuilt, the edge resolves its door state at query time.
  REQUIRE(f.env.openDoor(f.a, 1, 0.5f) == Status::kOk);
  REQUIRE(edgeWeight(f.env, f.a, edgesA[0]) == Approx(1.0));
  REQUIRE(f.env.findPath(f.a, f.b, path) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({f.a, f.b}));
  requireValidPath(f.env, f.a, f.b, path, 1.0);

  // Close again: the weight rises back to base + 1, route still exists.
  REQUIRE(f.env.closeDoor(f.a, 1, 0.5f) == Status::kOk);
  REQUIRE(edgeWeight(f.env, f.a, edgesA[0]) == Approx(2.0));
  REQUIRE(f.env.findPath(f.a, f.b, path) == PathResult::kOk);
  requireValidPath(f.env, f.a, f.b, path, 2.0);

  // Fail-safe seam: an edge whose door cannot be found (impossible for
  // compiled edges) weighs infinite and would never be relaxed. SIM-012
  // (R6): resolution is by compile-time index now, so the fail-safe case
  // is an out-of-range index.
  const NavigationEdge unknownEdge{f.b, RoomId(999), 0, 0.5f, 999};
  REQUIRE(edgeWeight(f.env, f.a, unknownEdge) ==
          std::numeric_limits<double>::infinity());
}

// ---------------------------------------------------------------------------
// Cost preference beats hop count (§6)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: lower total cost wins over fewer hops", "[navigation]") {
  TriangleFixture f = makeTriangleFixture();

  // Open only b–c. Routes a→c:
  // - direct a–c (door closed):            weight 2
  // - detour a–b (closed) + b–c (open):    weight 2 + 1 = 3
  // Hop count would prefer the 2-hop detour; the cost model must not.
  REQUIRE(f.env.openDoor(f.b, 3, 0.75f) == Status::kOk);

  // The deciding weights, checked directly at the seam.
  const NavigationEdge *ac = findEdge(f.env, f.a, f.c);
  const NavigationEdge *ab = findEdge(f.env, f.a, f.b);
  const NavigationEdge *bc = findEdge(f.env, f.b, f.c);
  REQUIRE(ac != nullptr);
  REQUIRE(ab != nullptr);
  REQUIRE(bc != nullptr);
  REQUIRE(edgeWeight(f.env, f.a, *ac) == Approx(2.0)); // direct, closed
  REQUIRE(edgeWeight(f.env, f.a, *ab) == Approx(2.0)); // detour leg 1, closed
  REQUIRE(edgeWeight(f.env, f.b, *bc) == Approx(1.0)); // detour leg 2, open

  // The direct 1-hop route (weight 2) beats the 2-hop detour (weight 3).
  std::vector<RoomId> path;
  REQUIRE(f.env.findPath(f.a, f.c, path) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({f.a, f.c}));
  requireValidPath(f.env, f.a, f.c, path, 2.0);
}

// ---------------------------------------------------------------------------
// Determinism (§6)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: identical blueprints produce identical graphs and paths",
          "[navigation]") {
  // Both environments get the tie state: a–c closed (direct weight 2) and
  // a–b, b–c open (detour weight 1 + 1 = 2). The tie must resolve the same
  // way everywhere — under the (distance, RoomId) order the first strict
  // improver wins, which is the direct hop discovered when a was relaxed.
  auto build = [] {
    TriangleFixture f = makeTriangleFixture();
    REQUIRE(f.env.openDoor(f.a, 1, 0.25f) == Status::kOk); // a–b open
    REQUIRE(f.env.openDoor(f.b, 3, 0.75f) == Status::kOk); // b–c open
    return f;
  };
  const TriangleFixture f1 = build();
  const TriangleFixture f2 = build();

  // Same authoring sequence ⇒ same issued ids.
  REQUIRE(f1.a == f2.a);
  REQUIRE(f1.b == f2.b);
  REQUIRE(f1.c == f2.c);

  // Identical adjacency, element by element, in door definition order.
  const std::vector<RoomId> rooms{f1.a, f1.b, f1.c};
  for (const RoomId r : rooms) {
    const std::span<const NavigationEdge> e1 = f1.env.navigation().edges(r);
    const std::span<const NavigationEdge> e2 = f2.env.navigation().edges(r);
    REQUIRE(e1.size() == e2.size());
    for (std::size_t i = 0; i < e1.size(); ++i) {
      CAPTURE(idStr(r), i);
      REQUIRE(e1[i].to == e2[i].to);
      REQUIRE(e1[i].doorRoom == e2[i].doorRoom);
      REQUIRE(e1[i].doorEdgeIndex == e2[i].doorEdgeIndex);
      REQUIRE(e1[i].doorT == Approx(e2[i].doorT));
    }
  }

  // Identical paths for several queries, including the tied a→c query.
  // Expected weights: a–b and b–c are open (1.0); the a–c tie resolves to
  // the direct closed hop (2.0), never the equal-cost detour.
  struct Query {
    RoomId from;
    RoomId to;
    double weight;
  };
  const std::vector<Query> queries{
      {f1.a, f1.b, 1.0}, {f1.b, f1.a, 1.0}, {f1.a, f1.c, 2.0},
      {f1.c, f1.a, 2.0}, {f1.b, f1.c, 1.0}, {f1.c, f1.b, 1.0}};
  for (const Query &q : queries) {
    std::vector<RoomId> p1;
    std::vector<RoomId> p2;
    const PathResult r1 = f1.env.findPath(q.from, q.to, p1);
    REQUIRE(r1 == PathResult::kOk); // every pair is connected
    REQUIRE(f2.env.findPath(q.from, q.to, p2) == r1);
    REQUIRE(p1 == p2); // bit-identical path, query after query
    requireValidPath(f1.env, q.from, q.to, p1, q.weight);
  }

  // The tie resolves deterministically to the direct hop: no strict
  // improvement (2 is not < 2) ever replaces the predecessor recorded when
  // the direct edge was first relaxed.
  std::vector<RoomId> tiePath;
  REQUIRE(f1.env.findPath(f1.a, f1.c, tiePath) == PathResult::kOk);
  REQUIRE(tiePath == std::vector<RoomId>({f1.a, f1.c}));
  requireValidPath(f1.env, f1.a, f1.c, tiePath, 2.0);
  REQUIRE(f2.env.findPath(f2.a, f2.c, tiePath) == PathResult::kOk);
  REQUIRE(tiePath == std::vector<RoomId>({f2.a, f2.c}));
}

// ---------------------------------------------------------------------------
// Compile rebuild (§6)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: structure changes only through compile", "[navigation]") {
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomSquare(0.0f, 0.0f), "a");
  const RoomId b = addRoom(bp, roomSquare(10.0f, 0.0f), "b");
  env.compile(bp);

  // Adjacent rooms, no door: no edges, no route (the door-less-edge
  // regression case from the other direction).
  REQUIRE(env.navigation().edges(a).empty());
  REQUIRE(env.navigation().edges(b).empty());
  std::vector<RoomId> path;
  REQUIRE(env.findPath(a, b, path) == PathResult::kNoRoute);
  REQUIRE(path.empty());

  // Author a door on the existing shared edge and recompile: the edge
  // appears. No other runtime surface changed — structure moves only via
  // compile.
  REQUIRE(bp.addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
  env.compile(bp);

  REQUIRE(env.navigation().edges(a).size() == 1u);
  REQUIRE(env.navigation().edges(b).size() == 1u);
  REQUIRE(env.findPath(a, b, path) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({a, b}));
  requireValidPath(env, a, b, path, 2.0);
}

// ---------------------------------------------------------------------------
// Parallel doors (§6)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: two doors between one room pair give two edges",
          "[navigation]") {
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomSquare(0.0f, 0.0f), "a");
  const RoomId b = addRoom(bp, roomSquare(10.0f, 0.0f), "b");
  // Two doors on the same shared edge at distinct t (mirrors the
  // two_rooms_two_doors.json fixture's geometry).
  REQUIRE(bp.addDoor(a, 1, 0.3f, 1.0f) == Status::kOk);
  REQUIRE(bp.addDoor(a, 1, 0.8f, 1.0f) == Status::kOk);
  env.compile(bp);

  // One edge per door, per direction: both rooms list both edges.
  const std::span<const NavigationEdge> edgesA = env.navigation().edges(a);
  const std::span<const NavigationEdge> edgesB = env.navigation().edges(b);
  REQUIRE(edgesA.size() == 2u);
  REQUIRE(edgesB.size() == 2u);
  bool sawLowT = false;
  bool sawHighT = false;
  for (const NavigationEdge &edge : edgesA) {
    REQUIRE(edge.to == b);
    REQUIRE(edge.doorRoom == a);
    REQUIRE(edge.doorEdgeIndex == 1u);
    if (edge.doorT == Approx(0.3f)) {
      sawLowT = true;
    }
    if (edge.doorT == Approx(0.8f)) {
      sawHighT = true;
    }
  }
  REQUIRE(sawLowT);
  REQUIRE(sawHighT);
  for (const NavigationEdge &edge : edgesB) {
    REQUIRE(edge.to == a);
  }

  // Both doors are closed after compile, yet exactly one route exists.
  REQUIRE(env.doorStatus(a, 1, 0.3f) == DoorStatus::kClosed);
  REQUIRE(env.doorStatus(a, 1, 0.8f) == DoorStatus::kClosed);
  std::vector<RoomId> path;
  REQUIRE(env.findPath(a, b, path) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({a, b}));
  requireValidPath(env, a, b, path, 2.0);
}

TEST_CASE("Navigation: parallel doors authored from both rooms give two edges",
          "[navigation]") {
  // Two doors on the same shared wall, authored from opposite rooms (the
  // "two definitions, one wall" case of doors.md): each door emits its own
  // edge pair, referencing its own authoring coordinates.
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomSquare(0.0f, 0.0f), "a");
  const RoomId b = addRoom(bp, roomSquare(10.0f, 0.0f), "b");
  REQUIRE(bp.addDoor(a, 1, 0.3f, 1.0f) == Status::kOk); // (10, 3) from a
  REQUIRE(bp.addDoor(b, 3, 0.8f, 1.0f) == Status::kOk); // (10, 2) from b
  env.compile(bp);

  const std::span<const NavigationEdge> edgesA = env.navigation().edges(a);
  const std::span<const NavigationEdge> edgesB = env.navigation().edges(b);
  REQUIRE(edgesA.size() == 2u);
  REQUIRE(edgesB.size() == 2u);
  // The two edges carry the two different authoring references.
  bool sawFromA = false;
  bool sawFromB = false;
  for (const NavigationEdge &edge : edgesA) {
    REQUIRE(edge.to == b);
    if (edge.doorRoom == a && edge.doorT == Approx(0.3f)) {
      sawFromA = true;
    }
    if (edge.doorRoom == b && edge.doorT == Approx(0.8f)) {
      sawFromB = true;
    }
  }
  REQUIRE(sawFromA);
  REQUIRE(sawFromB);
  for (const NavigationEdge &edge : edgesB) {
    REQUIRE(edge.to == a);
  }

  std::vector<RoomId> path;
  REQUIRE(env.findPath(a, b, path) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({a, b}));
  requireValidPath(env, a, b, path, 2.0); // one closed hop either way
}

// ---------------------------------------------------------------------------
// Single-owner wall (door outside a T-junction's overlap)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: a door outside every overlap contributes no edge",
          "[navigation]") {
  // SIM-009 validates door sharing at edge level only (position-level
  // refinement is a documented follow-up): this door is authored on a's
  // right edge at (10, 7.5), outside the (10,0)→(10,5) segment that a and c
  // actually share. It compiles and resolves onto a single-owner wall, so
  // navigation skips it defensively — the door exists and is passable, but
  // there is no route. Pins the fail-safe rather than a crash or a phantom
  // edge.
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomSquare(0.0f, 0.0f), "a");
  const RoomId c = addRoom(bp, roomSquare(10.0f, -5.0f), "c");
  REQUIRE(bp.addDoor(a, 1, 0.75f, 1.0f) == Status::kOk); // (10, 7.5)
  env.compile(bp);

  // The door exists at runtime, and opening it makes it physically
  // passable...
  REQUIRE(env.doorStatus(a, 1, 0.75f) == DoorStatus::kClosed);
  REQUIRE(env.openDoor(a, 1, 0.75f) == Status::kOk);
  REQUIRE(env.isPassable(a, 1, 0.75f));
  // ...but it resolved onto a wall no other room shares: even passable, it
  // contributes no edge, and there is no route.
  REQUIRE(env.navigation().edges(a).empty());
  REQUIRE(env.navigation().edges(c).empty());
  std::vector<RoomId> path;
  REQUIRE(env.findPath(a, c, path) == PathResult::kNoRoute);
  REQUIRE(path.empty());
}

// ---------------------------------------------------------------------------
// Degenerate cases (§6)
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: empty environments and door-less rooms degenerate safely",
          "[navigation]") {
  // Never compiled: no rooms exist, so every query is an invalid endpoint.
  Environment env;
  std::vector<RoomId> path{RoomId(1), RoomId(2)}; // stale: must be cleared
  REQUIRE(env.findPath(RoomId(1), RoomId(2), path) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  REQUIRE(env.findPath(invalidId<RoomId>(), RoomId(1), path) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  REQUIRE(env.findPath(RoomId(1), RoomId(1), path) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  // The default graph has no vertices and no adjacency for unknown ids.
  REQUIRE_FALSE(env.navigation().hasRoom(RoomId(1)));
  REQUIRE(env.navigation().edges(RoomId(1)).empty());

  // Compiled empty blueprint: same answers.
  Blueprint bp;
  Environment compiled;
  compiled.compile(bp);
  REQUIRE(compiled.findPath(RoomId(1), RoomId(2), path) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  REQUIRE_FALSE(compiled.navigation().hasRoom(RoomId(1)));

  // A compiled room with no doors is a vertex with empty adjacency: it has
  // no route against the door-connected pair, which still routes normally.
  Blueprint bp2;
  Environment env2;
  const RoomId a = addRoom(bp2, roomSquare(0.0f, 0.0f), "a");
  const RoomId b = addRoom(bp2, roomSquare(10.0f, 0.0f), "b");
  const RoomId isolated = addRoom(bp2, roomSquare(40.0f, 40.0f), "isolated");
  REQUIRE(bp2.addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
  env2.compile(bp2);

  REQUIRE(env2.navigation().hasRoom(isolated));
  REQUIRE(env2.navigation().edges(isolated).empty());
  REQUIRE(env2.findPath(isolated, a, path) == PathResult::kNoRoute);
  REQUIRE(path.empty());
  REQUIRE(env2.findPath(a, isolated, path) == PathResult::kNoRoute);
  REQUIRE(path.empty());

  REQUIRE(env2.findPath(a, b, path) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({a, b}));
  requireValidPath(env2, a, b, path, 2.0);
}

// ---------------------------------------------------------------------------
// SIM-012 amendment (R5): the edge-returning findPath overload
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: findPath edge overload returns the route's edges in "
          "travel order",
          "[navigation]") {
  // Single hop: one edge, the door's forward edge.
  {
    const TwoRoomFixture f = makeTwoRoomFixture();
    std::vector<RoomId> path;
    std::vector<NavigationEdge> edges;
    REQUIRE(f.env.findPath(f.a, f.b, path, edges) == PathResult::kOk);
    REQUIRE(path == std::vector<RoomId>({f.a, f.b}));
    REQUIRE(edges.size() == 1u); // one edge per consecutive room pair
    REQUIRE(edges[0].to == f.b);
    REQUIRE(edges[0].doorRoom == f.a);
    REQUIRE(edges[0].doorEdgeIndex == 1u);
    REQUIRE(edges[0].doorT == Approx(0.5f));
    // The edge resolves to the exact compiled door (R6).
    const DoorRuntime *door = f.env.doorByIndex(edges[0].doorIndex);
    REQUIRE(door != nullptr);
    REQUIRE(door->room == f.a);
    REQUIRE(door->edgeIndex == 1u);
    REQUIRE(door->t == Approx(0.5f));
  }

  // Multi-hop: edges unwind in travel order, each joining consecutive
  // rooms, and every edge resolves to its door by index.
  {
    const ChainFixture f = makeChainFixture();
    std::vector<RoomId> path;
    std::vector<NavigationEdge> edges;
    REQUIRE(f.env.findPath(f.a, f.c, path, edges) == PathResult::kOk);
    REQUIRE(path == std::vector<RoomId>({f.a, f.b, f.c}));
    REQUIRE(edges.size() == 2u);
    REQUIRE(edges[0].to == f.b); // a -> b
    REQUIRE(edges[0].doorRoom == f.a);
    REQUIRE(edges[1].to == f.c); // b -> c
    REQUIRE(edges[1].doorRoom == f.b);
    for (std::size_t i = 0; i < edges.size(); ++i) {
      const DoorRuntime *door = f.env.doorByIndex(edges[i].doorIndex);
      REQUIRE(door != nullptr);
      REQUIRE(door->room == edges[i].doorRoom);
      REQUIRE(door->edgeIndex == edges[i].doorEdgeIndex);
      REQUIRE(door->t == Approx(edges[i].doorT));
    }
  }

  // The edge overload and the room-only overload agree on the path.
  {
    const ChainFixture f = makeChainFixture();
    std::vector<RoomId> pathOnly;
    std::vector<RoomId> pathWith;
    std::vector<NavigationEdge> edges;
    REQUIRE(f.env.findPath(f.a, f.c, pathOnly) == PathResult::kOk);
    REQUIRE(f.env.findPath(f.a, f.c, pathWith, edges) == PathResult::kOk);
    REQUIRE(pathOnly == pathWith);
  }
}

TEST_CASE("Navigation: failed findPath edge overload clears both outputs",
          "[navigation]") {
  const TwoRoomFixture f = makeTwoRoomFixture();

  // kNoRoute: a room with no door to the target.
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomSquare(0.0f, 0.0f), "a");
  const RoomId b = addRoom(bp, roomSquare(10.0f, 0.0f), "b");
  const RoomId isolated = addRoom(bp, roomSquare(40.0f, 40.0f), "isolated");
  REQUIRE(bp.addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
  env.compile(bp);

  std::vector<RoomId> p{a}; // stale: must be cleared
  std::vector<NavigationEdge> e{NavigationEdge{b, a, 1, 0.5f, 0}};
  REQUIRE(env.findPath(a, isolated, p, e) == PathResult::kNoRoute);
  REQUIRE(p.empty());
  REQUIRE(e.empty());

  // kInvalidEndpoints: from == to, and unknown ids (on the two-room
  // fixture, which has a valid door to exercise the clear on a live env).
  std::vector<RoomId> path{f.a, f.b};
  std::vector<NavigationEdge> edges{NavigationEdge{f.b, f.a, 1, 0.5f, 0}};
  REQUIRE(f.env.findPath(f.a, f.a, path, edges) == PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  REQUIRE(edges.empty());
  REQUIRE(f.env.findPath(RoomId(999), f.b, path, edges) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  REQUIRE(edges.empty());
  REQUIRE(f.env.findPath(f.b, RoomId(999), path, edges) ==
          PathResult::kInvalidEndpoints);
  REQUIRE(path.empty());
  REQUIRE(edges.empty());
}

TEST_CASE("Navigation: parallel doors — the edge overload returns the door "
          "Dijkstra chose",
          "[navigation]") {
  // Two doors between one room pair at distinct t (the later-defined one
  // open, the earlier one closed, so Dijkstra prefers the later door by
  // cost). The edge overload must return the LATER door's edge — the one
  // the search actually used — not the first-defined one.
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomSquare(0.0f, 0.0f), "a");
  const RoomId b = addRoom(bp, roomSquare(10.0f, 0.0f), "b");
  REQUIRE(bp.addDoor(a, 1, 0.3f, 1.0f) == Status::kOk); // first-defined, closed
  REQUIRE(bp.addDoor(a, 1, 0.8f, 1.0f) == Status::kOk); // later, opened
  env.compile(bp);
  REQUIRE(env.openDoor(a, 1, 0.8f) == Status::kOk); // open costs 1 < 2

  std::vector<RoomId> path;
  std::vector<NavigationEdge> edges;
  REQUIRE(env.findPath(a, b, path, edges) == PathResult::kOk);
  REQUIRE(path == std::vector<RoomId>({a, b}));
  REQUIRE(edges.size() == 1u);
  // The chosen edge is the t=0.8 door (open, weight 1), not t=0.3 (closed,
  // weight 2). Pre-R5/D7 would have re-resolved to the first-defined door.
  REQUIRE(edges[0].doorT == Approx(0.8f));
  const DoorRuntime *door = env.doorByIndex(edges[0].doorIndex);
  REQUIRE(door != nullptr);
  REQUIRE(door->t == Approx(0.8f));
}

TEST_CASE("Navigation: equal-cost parallel doors break ties to the first "
          "defined",
          "[navigation]") {
  // Both doors closed: equal weight (base + 1 each). Strict-improvement
  // relaxation over definition-ordered edges keeps the first discoverer,
  // so the tie resolves to the first-defined door — and the edge overload
  // returns exactly that edge.
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomSquare(0.0f, 0.0f), "a");
  const RoomId b = addRoom(bp, roomSquare(10.0f, 0.0f), "b");
  REQUIRE(bp.addDoor(a, 1, 0.3f, 1.0f) == Status::kOk); // first-defined
  REQUIRE(bp.addDoor(a, 1, 0.8f, 1.0f) == Status::kOk); // later
  env.compile(bp);

  std::vector<RoomId> path;
  std::vector<NavigationEdge> edges;
  REQUIRE(env.findPath(a, b, path, edges) == PathResult::kOk);
  REQUIRE(edges.size() == 1u);
  REQUIRE(edges[0].doorT == Approx(0.3f)); // first-defined wins the tie
}

// ---------------------------------------------------------------------------
// SIM-012 amendment (R6): compile-time door indices
// ---------------------------------------------------------------------------

TEST_CASE("Navigation: every compiled edge carries its door's index",
          "[navigation]") {
  const TriangleFixture f = makeTriangleFixture();
  // Three doors compiled => indices 0, 1, 2 in authoring order. Every edge
  // (both directions of each door) resolves by index to its door.
  REQUIRE(f.env.doorsRuntime().size() == 3u);
  const std::vector<RoomId> rooms{f.a, f.b, f.c};
  for (const RoomId r : rooms) {
    for (const NavigationEdge &edge : f.env.navigation().edges(r)) {
      const DoorRuntime *door = f.env.doorByIndex(edge.doorIndex);
      REQUIRE(door != nullptr);
      REQUIRE(door->room == edge.doorRoom);
      REQUIRE(door->edgeIndex == edge.doorEdgeIndex);
      REQUIRE(door->t == Approx(edge.doorT));
    }
  }
}

TEST_CASE("Navigation: duplicate-position doors get distinct indices (R6)",
          "[navigation]") {
  // Two doors authored at the SAME wall position from opposite rooms (the
  // "two definitions, one wall" case). A coordinate scan cannot tell them
  // apart — findDoor's first match shadows the second (the pre-R6
  // ambiguity); with compile-time indices each door is its own exact
  // address. The blueprint's proximity rule is per (room, edgeIndex), so
  // this authoring is legal.
  Blueprint bp;
  Environment env;
  const RoomId a = addRoom(bp, roomSquare(0.0f, 0.0f), "a");
  const RoomId b = addRoom(bp, roomSquare(10.0f, 0.0f), "b");
  REQUIRE(bp.addDoor(a, 1, 0.5f, 1.0f) == Status::kOk); // (10, 5) from a
  REQUIRE(bp.addDoor(b, 3, 0.5f, 1.0f) == Status::kOk); // (10, 5) from b
  env.compile(bp);

  // Distinct indices, same resolved wall position.
  REQUIRE(env.doorsRuntime().size() == 2u);
  const DoorRuntime *d0 = env.doorByIndex(0);
  const DoorRuntime *d1 = env.doorByIndex(1);
  REQUIRE(d0 != nullptr);
  REQUIRE(d1 != nullptr);
  REQUIRE(d0 != d1);
  REQUIRE(d0->room == a);
  REQUIRE(d1->room == b);
  REQUIRE(d0->wallIndex == d1->wallIndex); // the same shared wall
  REQUIRE(d0->wallT == Approx(d1->wallT));

  // Each is individually addressable: open one by index, the other stays
  // closed — the index surface has no first-match shadow.
  REQUIRE(env.openDoorByIndex(1) == Status::kOk);
  REQUIRE(env.doorByIndex(0)->status == DoorStatus::kClosed);
  REQUIRE(env.doorByIndex(1)->status == DoorStatus::kOpen);

  // Both doors are navigable edges; the open one wins the cost preference,
  // and the edge overload names it exactly.
  std::vector<RoomId> path;
  std::vector<NavigationEdge> edges;
  REQUIRE(env.findPath(a, b, path, edges) == PathResult::kOk);
  REQUIRE(edges.size() == 1u);
  REQUIRE(edges[0].doorIndex == 1u); // the open door (weight 1 < 2)

  // Bounds-checked fail-safe: out-of-range indices answer nullptr / kFailure.
  REQUIRE(env.doorByIndex(2) == nullptr);
  REQUIRE(env.doorByIndex(999) == nullptr);
  REQUIRE(env.openDoorByIndex(2) == Status::kFailure);
  REQUIRE(env.closeDoorByIndex(999) == Status::kFailure);
}

TEST_CASE("Navigation: doorByIndex and the index door operations (R6)",
          "[navigation]") {
  TwoRoomFixture f = makeTwoRoomFixture();
  // The single compiled door is index 0.
  REQUIRE(f.env.doorsRuntime().size() == 1u);
  const DoorRuntime *door = f.env.doorByIndex(0);
  REQUIRE(door != nullptr);
  REQUIRE(door->status == DoorStatus::kClosed);

  // openDoorByIndex: kClosed -> kOpen; already-open is a successful no-op.
  REQUIRE(f.env.openDoorByIndex(0) == Status::kOk);
  REQUIRE(f.env.doorByIndex(0)->status == DoorStatus::kOpen);
  REQUIRE(f.env.openDoorByIndex(0) == Status::kOk); // no-op

  // closeDoorByIndex: kOpen -> kClosed; already-closed is a no-op.
  REQUIRE(f.env.closeDoorByIndex(0) == Status::kOk);
  REQUIRE(f.env.doorByIndex(0)->status == DoorStatus::kClosed);
  REQUIRE(f.env.closeDoorByIndex(0) == Status::kOk); // no-op

  // The index operations and the coordinate operations agree (same core).
  REQUIRE(f.env.openDoorByIndex(0) == Status::kOk);
  REQUIRE(f.env.doorStatus(f.a, 1, 0.5f) == DoorStatus::kOpen);
  REQUIRE(f.env.closeDoor(f.a, 1, 0.5f) == Status::kOk);
  REQUIRE(f.env.doorByIndex(0)->status == DoorStatus::kClosed);
}