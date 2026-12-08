// SIM-008: Room definitions tests (migrated to the Blueprint/Environment
// split by SIM-009; connectivity tests removed by SIM-011).
//
// Covers the shape-validation rules R1–R5, the geometry helpers, Blueprint
// room registration, and the WorldState wiring. Room-to-room connectivity
// moved with SIM-011: the explicit connectivity store was removed, and
// routing is tested through the navigation graph in test_navigation.cpp.
// See docs/proposals/sim-008-room-definitions.md §8 and
// docs/proposals/sim-011-navigation-graph.md.
//
// SIM-009 note: the room store (ids, definitions) lives on Blueprint now;
// Environment keeps the compiled runtime. Rooms must be compiled before
// they exist at runtime — addTestRoom below compiles after every
// registration to model the normal author flow.

#include "barricade/world/blueprint.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/room.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/world/world_state.hpp"

#include <catch.hpp>

#include <cmath>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace barricade;

// RoomDefinition is a value type: copyable, movable, no identity.
static_assert(std::is_copy_constructible_v<RoomDefinition>);
static_assert(std::is_copy_assignable_v<RoomDefinition>);
static_assert(std::is_nothrow_move_constructible_v<RoomDefinition>);
static_assert(std::is_nothrow_move_assignable_v<RoomDefinition>);

namespace {

// ---------------------------------------------------------------------------
// Shape fixtures
// ---------------------------------------------------------------------------

/// CCW 10×10 square at the origin; area +100.
std::vector<Vec2> square() {
  return {{0, 0}, {10, 0}, {10, 10}, {0, 10}};
}

/// CW variant of the same square; area -100.
std::vector<Vec2> squareCW() {
  return {{0, 0}, {0, 10}, {10, 10}, {10, 0}};
}

/// Concave L: 10×10 square minus the top-left 5×5 block; area +75,
/// concave (reflex) at (5, 5).
std::vector<Vec2> concaveL() {
  return {{0, 0}, {10, 0}, {10, 10}, {5, 10}, {5, 5}, {0, 5}};
}

/// Build a valid definition or fail the test.
RoomDefinition makeRoom(const std::vector<Vec2> &vertices,
                        const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  return std::move(*def);
}

/// Register a room in a blueprint, compile the environment, and return the
/// issued id. Compiling after every registration mirrors the author flow
/// (mutate the blueprint, then compile): the Environment only knows rooms
/// from the most recent compile.
RoomId addTestRoom(Blueprint &bp, Environment &env,
                   const std::vector<Vec2> &vertices,
                   const std::string &name = "room") {
  const RoomDefinition def = makeRoom(vertices, name);
  RoomId id;
  REQUIRE(bp.addRoom(def, id) == Status::kOk);
  env.compile(bp);
  return id;
}

} // namespace

// ---------------------------------------------------------------------------
// Geometry helpers (core/geometry.hpp)
// ---------------------------------------------------------------------------

TEST_CASE("geometry: cross product sign and zero", "[room]") {
  REQUIRE(cross({1, 0}, {0, 1}) == Approx(1.0f));   // CCW from a to b
  REQUIRE(cross({0, 1}, {1, 0}) == Approx(-1.0f));  // CW
  REQUIRE(cross({2, 0}, {3, 0}) == Approx(0.0f));   // parallel
}

TEST_CASE("geometry: signed area encodes winding and magnitude", "[room]") {
  REQUIRE(signedArea(square()) == Approx(100.0f));
  REQUIRE(signedArea(squareCW()) == Approx(-100.0f));
  REQUIRE(signedArea(concaveL()) == Approx(75.0f));
  REQUIRE(signedArea({}) == Approx(0.0f));
}

TEST_CASE("geometry: signed area is translation-invariant at large offsets",
          "[room]") {
  // Float-cancellation guard: shoelace terms over absolute coordinates
  // are O(|P|²) and must cancel down to O(area). Without translating by
  // the ring origin, a ring far from (0,0) loses sign and magnitude at
  // float precision (a 10×10 room at offset 1e5 misreports the area).
  auto translated = square();
  for (Vec2 &v : translated) {
    v.x += 100000.0f;
    v.y += 100000.0f;
  }
  REQUIRE(signedArea(translated) == Approx(100.0f));

  auto translatedCW = squareCW();
  for (Vec2 &v : translatedCW) {
    v.x += 100000.0f;
    v.y += 100000.0f;
  }
  REQUIRE(signedArea(translatedCW) == Approx(-100.0f));
}

TEST_CASE("geometry: lineSide sign, on-line and degenerate cases", "[room]") {
  REQUIRE(lineSide({0, 0}, {10, 0}, {5, 5}) > 0.0f);  // left of a→b
  REQUIRE(lineSide({0, 0}, {10, 0}, {5, -5}) < 0.0f); // right
  REQUIRE(lineSide({0, 0}, {10, 0}, {5, 0}) == Approx(0.0f)); // on the line
  // lineSide returns the raw signed distance; the epsilon check happens at
  // the call sites (lineSide itself never snaps to zero).
  REQUIRE(std::abs(lineSide({0, 0}, {10, 0}, {5, 5e-7f})) <= kGeometryEpsilon);
  REQUIRE(std::abs(lineSide({0, 0}, {10, 0}, {5, 1e-3f})) > kGeometryEpsilon);
  // Degenerate line (a == b): defined to return 0, never NaN.
  REQUIRE(lineSide({2, 2}, {2, 2}, {9, 9}) == Approx(0.0f));
}

TEST_CASE("geometry: pointOnSegment endpoints, interior and misses",
          "[room]") {
  REQUIRE(pointOnSegment({0, 0}, {0, 0}, {10, 0}));   // start endpoint
  REQUIRE(pointOnSegment({10, 0}, {0, 0}, {10, 0})); // end endpoint
  REQUIRE(pointOnSegment({5, 0}, {0, 0}, {10, 0}));  // interior
  REQUIRE(pointOnSegment({5, 5e-7f}, {0, 0}, {10, 0})); // within tolerance
  REQUIRE_FALSE(pointOnSegment({5, 1e-3f}, {0, 0}, {10, 0})); // off the line
  REQUIRE_FALSE(pointOnSegment({-1, 0}, {0, 0}, {10, 0}));   // short of span
  REQUIRE_FALSE(pointOnSegment({11, 0}, {0, 0}, {10, 0}));   // past the span
  // Degenerate segment: a point equals it, or does not.
  REQUIRE(pointOnSegment({2, 2}, {2, 2}, {2, 2}));
  REQUIRE_FALSE(pointOnSegment({3, 2}, {2, 2}, {2, 2}));
}

TEST_CASE("geometry: pointInPolygon strict interior on a convex ring",
          "[room]") {
  const auto ring = square();
  REQUIRE(pointInPolygon({5, 5}, ring));            // centre
  REQUIRE(pointInPolygon({9.9f, 9.9f}, ring));      // near a corner, inside
  REQUIRE_FALSE(pointInPolygon({5, -1}, ring));     // below
  REQUIRE_FALSE(pointInPolygon({100, 100}, ring));  // far away
  REQUIRE_FALSE(pointInPolygon({5, 0}, ring));      // on a wall
  REQUIRE_FALSE(pointInPolygon({0, 0}, ring));      // on a vertex
  // Within tolerance of a wall: still "on the wall", not inside.
  REQUIRE_FALSE(pointInPolygon({5, 5e-7f}, ring));
}

TEST_CASE("geometry: pointInPolygon is winding-agnostic", "[room]") {
  REQUIRE(pointInPolygon({5, 5}, squareCW()));
}

TEST_CASE("geometry: pointInPolygon handles concave rings", "[room]") {
  const auto ring = concaveL();
  REQUIRE(pointInPolygon({7, 2}, ring));   // in the lower arm
  REQUIRE(pointInPolygon({2, 2}, ring));   // in the body
  REQUIRE_FALSE(pointInPolygon({2, 7}, ring)); // in the missing notch
  REQUIRE_FALSE(pointInPolygon({5, 7}, ring)); // on the inner wall
  REQUIRE_FALSE(pointInPolygon({11, 5}, ring));
}

TEST_CASE("geometry: pointInPolygon rejects degenerate rings", "[room]") {
  REQUIRE_FALSE(pointInPolygon({0, 0}, {}));
  REQUIRE_FALSE(pointInPolygon({0, 0}, {{0, 0}, {1, 1}}));
}

TEST_CASE("geometry: segmentsIntersect crossing and touching cases",
          "[room]") {
  // Proper crossing.
  REQUIRE(segmentsIntersect({0, 0}, {10, 10}, {0, 10}, {10, 0}));
  // Shared endpoint (adjacent walls).
  REQUIRE(segmentsIntersect({0, 0}, {10, 0}, {10, 0}, {10, 10}));
  // T-junction: endpoint of one on the interior of the other.
  REQUIRE(segmentsIntersect({0, 0}, {10, 0}, {5, 0}, {5, 5}));
  // Collinear overlap.
  REQUIRE(segmentsIntersect({0, 0}, {10, 0}, {5, 0}, {15, 0}));
  // Collinear but disjoint.
  REQUIRE_FALSE(segmentsIntersect({0, 0}, {1, 0}, {5, 0}, {6, 0}));
  // Parallel, disjoint.
  REQUIRE_FALSE(segmentsIntersect({0, 0}, {10, 0}, {0, 1}, {10, 1}));
  // Far apart.
  REQUIRE_FALSE(segmentsIntersect({0, 0}, {1, 1}, {10, 10}, {11, 11}));
  // Degenerate segments: a point on / off the other segment.
  REQUIRE(segmentsIntersect({5, 5}, {5, 5}, {0, 5}, {10, 5}));
  REQUIRE_FALSE(segmentsIntersect({20, 20}, {20, 20}, {0, 5}, {10, 5}));
}

// ---------------------------------------------------------------------------
// RoomDefinition validation (rules R1–R5)
// ---------------------------------------------------------------------------

TEST_CASE("RoomDefinition: valid convex and concave rings are accepted",
          "[room]") {
  const RoomDefinition tri =
      makeRoom({{0, 0}, {4, 0}, {0, 3}}, "triangle");
  REQUIRE(tri.name() == "triangle");
  REQUIRE(tri.vertices().size() == 3u);
  REQUIRE(signedArea(tri.vertices()) == Approx(6.0f));

  const RoomDefinition l = makeRoom(concaveL(), "l-room");
  REQUIRE(l.vertices().size() == 6u);

  // Winding is accepted as authored: CW rings are valid too.
  REQUIRE(RoomDefinition::tryCreate("cw", squareCW()).has_value());
}

TEST_CASE("RoomDefinition: rings with fewer than 3 vertices are rejected",
          "[room]") {
  REQUIRE_FALSE(RoomDefinition::tryCreate("empty", {}).has_value());
  REQUIRE_FALSE(RoomDefinition::tryCreate("single", {{1, 1}}).has_value());
  REQUIRE_FALSE(RoomDefinition::tryCreate("pair", {{0, 0}, {1, 1}}).has_value());
}

TEST_CASE("RoomDefinition: repeating the first vertex is rejected (R5)",
          "[room]") {
  auto ring = square();
  ring.push_back(ring.front()); // the classic authoring bug
  REQUIRE_FALSE(RoomDefinition::tryCreate("closed", ring).has_value());
}

TEST_CASE("RoomDefinition: R2 tolerance boundary — within is cospatial, beyond is distinct",
          "[room]") {
  // Within tolerance (1e-7 ≤ 1e-6 per component): the pair is cospatial.
  // Note: check order in isSimplePolygon is R2 → R3 → R4, so this ring
  // fails via R2 regardless of other defects it may have.
  auto cospatial = square();
  cospatial.push_back({1e-7f, 1e-7f});
  REQUIRE_FALSE(RoomDefinition::tryCreate("cospatial", cospatial).has_value());

  // 1e-3 apart is three orders of magnitude beyond tolerance: distinct
  // vertices, and the resulting spiked ring is still simple.
  const std::vector<Vec2> spiked = {
      {0, 0}, {1e-3f, 1e-3f}, {10, 0}, {10, 10}, {0, 10}};
  REQUIRE(RoomDefinition::tryCreate("spiked", spiked).has_value());
}

TEST_CASE("RoomDefinition: collinear consecutive walls are rejected (R3)",
          "[room]") {
  // (5,0) lies exactly on the wall (0,0)→(10,0): a redundant vertex.
  const std::vector<Vec2> ring = {
      {0, 0}, {5, 0}, {10, 0}, {10, 10}, {0, 10}};
  REQUIRE_FALSE(RoomDefinition::tryCreate("collinear", ring).has_value());
}

TEST_CASE("RoomDefinition: wraparound collinearity is rejected (R3)",
          "[room]") {
  // The implicit closing wall makes (last, first, second) a real wall
  // triple: (-5,0)→(0,0)→(10,0) is collinear. The rest of the ring is a
  // valid simple polygon, so this isolates the wraparound rule.
  const std::vector<Vec2> ring = {
      {0, 0}, {10, 0}, {10, 10}, {0, 10}, {-5, 0}};
  REQUIRE_FALSE(RoomDefinition::tryCreate("wrap-collinear", ring).has_value());
}

TEST_CASE("RoomDefinition: self-intersecting rings are rejected (R4)",
          "[room]") {
  // Figure-eight: walls (10,0)→(0,10) and (10,10)→(0,0) cross at (5,5).
  const std::vector<Vec2> ring = {
      {0, 0}, {10, 0}, {0, 10}, {10, 10}};
  REQUIRE_FALSE(RoomDefinition::tryCreate("figure-eight", ring).has_value());
}

TEST_CASE("geometry: isSimplePolygon validates rings directly", "[room]") {
  // Direct helper-level coverage (tryCreate delegates to this).
  REQUIRE(isSimplePolygon(square()));
  REQUIRE(isSimplePolygon(squareCW()));   // winding-agnostic
  REQUIRE(isSimplePolygon(concaveL()));   // concavity allowed
  REQUIRE_FALSE(isSimplePolygon({}));                       // R1
  REQUIRE_FALSE(isSimplePolygon({{0, 0}, {1, 1}}));         // R1
  REQUIRE_FALSE(isSimplePolygon(                             // R2
      {{0, 0}, {10, 0}, {10, 10}, {1e-7f, 0.0f}}));
  REQUIRE_FALSE(isSimplePolygon(                             // R3
      {{0, 0}, {5, 0}, {10, 0}, {10, 10}, {0, 10}}));
  REQUIRE_FALSE(isSimplePolygon(                             // R3 wraparound
      {{0, 0}, {10, 0}, {10, 10}, {0, 10}, {-5, 0}}));
  REQUIRE_FALSE(isSimplePolygon(                             // R4
      {{0, 0}, {10, 0}, {0, 10}, {10, 10}}));
  // Adjacent walls sharing an endpoint must NOT be flagged as a violation
  // (the adjacency skip is what keeps valid rings valid): a square with a
  // penthouse extension, all six walls distinct and non-collinear.
  REQUIRE(isSimplePolygon({{0, 0}, {10, 0}, {10, 10}, {0, 10}, {-5, 5},
                           {-5, 1}}));
}

// ---------------------------------------------------------------------------
// Blueprint: registration, ids
// ---------------------------------------------------------------------------

TEST_CASE("Blueprint: addRoom issues ascending ids from 1", "[room]") {
  Blueprint bp;
  Environment env;
  const RoomId a = addTestRoom(bp, env, square(), "a");
  const RoomId b = addTestRoom(bp, env, square(), "b");
  REQUIRE(a == RoomId(1));
  REQUIRE(b == RoomId(2));
  REQUIRE(bp.roomCount() == 2u);
}

TEST_CASE("Blueprint: room() round-trips the definition", "[room]") {
  Blueprint bp;
  Environment env;
  const RoomId id = addTestRoom(bp, env, concaveL(), "l-room");
  const RoomDefinition *def = bp.room(id);
  REQUIRE(def != nullptr);
  REQUIRE(def->name() == "l-room");
  REQUIRE(def->vertices() == concaveL());
}

TEST_CASE("Blueprint: room() and hasRoom() fail safely on bad ids",
          "[room]") {
  Blueprint bp;
  Environment env;
  const RoomId id = addTestRoom(bp, env, square());
  REQUIRE_FALSE(bp.room(RoomId(999)) != nullptr);
  REQUIRE_FALSE(bp.room(invalidId<RoomId>()) != nullptr);
  REQUIRE_FALSE(bp.hasRoom(RoomId(999)));
  REQUIRE_FALSE(bp.hasRoom(invalidId<RoomId>()));
  REQUIRE(bp.hasRoom(id));
}

TEST_CASE("Blueprint: rooms() iterates in ascending id order", "[room]") {
  Blueprint bp;
  Environment env;
  const RoomId a = addTestRoom(bp, env, square(), "a");
  const RoomId b = addTestRoom(bp, env, square(), "b");
  const RoomId c = addTestRoom(bp, env, square(), "c");

  std::vector<RoomId> seen;
  std::vector<std::string> names;
  for (const auto &[id, def] : bp.rooms()) {
    seen.push_back(id);
    names.push_back(def.name());
  }
  REQUIRE(seen == std::vector<RoomId>{a, b, c});
  // The id → definition pairing survives iteration too.
  REQUIRE(names == std::vector<std::string>{"a", "b", "c"});
  // The seam is read-only in practice and consistent with per-id queries.
  REQUIRE(bp.roomCount() == bp.rooms().size());
}

// ---------------------------------------------------------------------------
// Integration with the world (SIM-003 ownership wiring)
// ---------------------------------------------------------------------------

TEST_CASE("WorldState: blueprint feeds the environment after the split",
          "[room]") {
  WorldState world;
  const RoomDefinition def = makeRoom(square(), "via-world");
  RoomId id;
  REQUIRE(world.blueprint().addRoom(def, id) == Status::kOk);
  world.environment().compile(world.blueprint());
  REQUIRE(world.blueprint().hasRoom(id));
  REQUIRE(world.blueprint().room(id)->name() == "via-world");
  // The compiled runtime knows the room too.
  REQUIRE(world.environment().roomsRuntime().count(id) == 1u);
}
// ---------------------------------------------------------------------------
// SIM-009 hardening: finiteness gate
// ---------------------------------------------------------------------------

TEST_CASE("RoomDefinition: non-finite vertices are rejected", "[room]") {
  // R0 (SIM-009): NaN/inf coordinates make every float comparison
  // downstream silently unreliable, so such rings are rejected at the
  // gate — a door shared-edge check or a compile must never see them.
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();

  std::vector<Vec2> withNaN = square();
  withNaN[2] = Vec2{nan, 10};
  REQUIRE_FALSE(RoomDefinition::tryCreate("nan", withNaN).has_value());
  REQUIRE_FALSE(isSimplePolygon(withNaN));

  std::vector<Vec2> withInf = square();
  withInf[0] = Vec2{inf, 0};
  REQUIRE_FALSE(RoomDefinition::tryCreate("inf", withInf).has_value());
  REQUIRE_FALSE(isSimplePolygon(withInf));

  // The control: the plain square still passes.
  REQUIRE(isSimplePolygon(square()));
  REQUIRE(RoomDefinition::tryCreate("ok", square()).has_value());
}
