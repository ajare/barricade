// Simulation session tests (the [editor] suite): headless coverage of the
// editor's observation-view session — buffer -> fresh WorldState, transient
// agent placements (spawn / re-apply / re-index / flag), scenario loading
// (SIM-089: the cast reflects, the world builds with the scenario's seed,
// recompiles re-apply the whole cast), scenario runs and verdicts (SIM-090:
// the run-to-limit and the lifted evaluator's verdicts, bit-identical
// against the CLI runner on the shipped scenarios), and perception stepping
// with observation collection. See sim_session.hpp. Everything links
// editor_lib only: no imgui, no GL.
//
// The perception cases re-use SIM-013's own geometry (the concave U-room and
// its occlusion coordinates), so the editor view is checked against the same
// ground truth as the system itself.

#include "barricade_editor/sim_session.hpp"

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/editor_file.hpp"
#include "barricade_editor/rebuild.hpp"
// The CLI runner's run loop (SIM-090's parity ground truth): linked into
// the test target by tests/CMakeLists.txt (main() stays out).
#include "scenario_runner.hpp"

#include "barricade/core/vec2.hpp"
#include "barricade/scenario/scenario_evaluator.hpp"
#include "barricade/scenario/scenario_loader.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"
#include "barricade/world/world_state.hpp"

#include <catch.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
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

/// \brief CCW U-shaped room (SIM-013's concave-visibility fixture): a 12x12
/// square with a 6x8 notch cut from the top centre. The arms are 3 m wide; a
/// sightline between the arms at y = 8 crosses the notch walls (x = 3 and
/// x = 9) and is blocked, while the bottom band (y < 4) sees across.
std::vector<Vec2> roomU() {
  return {{0.0f, 0.0f},
          {12.0f, 0.0f},
          {12.0f, 12.0f},
          {9.0f, 12.0f},
          {9.0f, 4.0f},
          {3.0f, 4.0f},
          {3.0f, 12.0f},
          {0.0f, 12.0f}};
}

/// Bit-exact float equality (the house memcmp shape).
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// Bit-exact equality of two utility scores (the house memcmp shape,
/// extended to the per-factor accounting): total and every factor's raw,
/// weight and weighted.
bool scoresBitEqual(const UtilityScore &a, const UtilityScore &b) {
  if (!bitsEqual(a.total, b.total)) {
    return false;
  }
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    if (!bitsEqual(a.factors[f].raw, b.factors[f].raw) ||
        !bitsEqual(a.factors[f].weight, b.factors[f].weight) ||
        !bitsEqual(a.factors[f].weighted, b.factors[f].weighted)) {
      return false;
    }
  }
  return true;
}

/// Bit-exact equality of two scored sets — the mirror contract included
/// (same sizes, held-then-generated, index-aligned).
bool scoreSetsBitEqual(const ObjectiveScoreSet &a,
                       const ObjectiveScoreSet &b) {
  if (a.held.size() != b.held.size() ||
      a.generated.size() != b.generated.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.held.size(); ++i) {
    if (!scoresBitEqual(a.held[i], b.held[i])) {
      return false;
    }
  }
  for (std::size_t i = 0; i < a.generated.size(); ++i) {
    if (!scoresBitEqual(a.generated[i], b.generated[i])) {
      return false;
    }
  }
  return true;
}

/// True when two scores agree bit-for-bit on every factor except \c skip
/// (the "one domain moved, the rest did not" pin).
bool factorsAgreeExcept(const UtilityScore &a, const UtilityScore &b,
                        std::size_t skip) {
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    if (f == skip) {
      continue;
    }
    if (!bitsEqual(a.factors[f].raw, b.factors[f].raw) ||
        !bitsEqual(a.factors[f].weighted, b.factors[f].weighted)) {
      return false;
    }
  }
  return true;
}

/// A hand-built one-entry set (the fail-safe battery needs a set that
/// exists without a world): one kInvestigate at \c priority, primary
/// slot. The scorer reads only the definition, target, priority and slot
/// — ids, status and timestamps are never consulted, so placeholder
/// values are honest here.
ObjectiveCandidateSet handSet(float priority) {
  const ObjectiveDefinition definition{ObjectiveType::kInvestigate, 0.0f,
                                       0.5f,
                                       ObjectivePersistence::kPersistent};
  const ObjectiveInstance instance{ObjectiveId{1}, CharacterId{2}, definition,
                                   PointTarget{{1.0f, 1.0f}},
                                   ObjectiveStatus::kActive, 0.0f,
                                   ObjectiveSource::kPlayer, SimTimePoint{}};
  ObjectiveCandidateSet set;
  set.held.push_back(
      ObjectiveEntry{instance, priority, ObjectiveSlot::kPrimary});
  return set;
}

} // namespace

// ---------------------------------------------------------------------------
// Session lifecycle.
// ---------------------------------------------------------------------------

TEST_CASE("session: apply builds a compiled world from the buffer",
          "[editor]") {
  SimSession session;
  REQUIRE_FALSE(session.compiled());
  REQUIRE(session.world() == nullptr);

  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok);
  session.apply(buffer);

  REQUIRE(session.compiled());
  REQUIRE(session.world() != nullptr);
  REQUIRE(session.report().clean());
  // The world's blueprint and environment reflect the buffer.
  REQUIRE(session.world()->blueprint().roomCount() == 2);
  // Two rooms sharing an edge merge to 7 walls (test_editor_fixtures pins the
  // same value for this geometry).
  REQUIRE(session.world()->environment().walls().size() == 7);
  // The shared observer definition exists in the fresh catalog.
  REQUIRE(session.observerDefinition().valid());
  REQUIRE(session.world()
              ->catalog()
              .get<CharacterDefinition>(session.observerDefinition()) !=
          nullptr);
  // No placements yet.
  REQUIRE(session.placements().empty());
  REQUIRE(session.generation() == 0);
}

TEST_CASE("session: placing or stepping before compiling is a safe no-op",
          "[editor]") {
  SimSession session;
  REQUIRE_FALSE(ok(session.placeAgent(0, {5, 5}, "x")));
  REQUIRE(session.placements().empty());
  session.stepPerception(); // No world: no-op, must not crash.
  REQUIRE(session.observations().empty());
  REQUIRE(session.generation() == 0);
}

TEST_CASE("session: apply on an empty buffer compiles an empty world",
          "[editor]") {
  SimSession session;
  EditBuffer buffer; // Zero rooms.
  session.apply(buffer);

  REQUIRE(session.compiled());
  REQUIRE(session.world() != nullptr);
  REQUIRE(session.world()->blueprint().roomCount() == 0);
  REQUIRE(session.report().roomIds.empty());
  // There is no room to place into, and stepping is a safe no-op.
  REQUIRE_FALSE(ok(session.placeAgent(0, {5, 5}, "x")));
  session.stepPerception();
  REQUIRE(session.observations().empty());
}

// ---------------------------------------------------------------------------
// Placement.
// ---------------------------------------------------------------------------

TEST_CASE("session: placeAgent spawns a strictly-interior agent",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);

  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(session.placements().size() == 1);
  const AgentPlacement &p = session.placements()[0];
  REQUIRE(p.label == "alpha");
  REQUIRE(p.bufferRoom == 0);
  REQUIRE(p.spawned);
  REQUIRE(p.error.empty());

  const AgentState *st = findAgent(*session.world(), p.character);
  REQUIRE(st != nullptr);
  REQUIRE(st->room == session.report().roomIds[0]);
  REQUIRE(st->position.x == Approx(5.0f));
  REQUIRE(st->position.y == Approx(5.0f));
}

TEST_CASE("session: placeAgent rejects positions outside the room",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);

  // A vertex is on the boundary, not strictly interior.
  REQUIRE_FALSE(ok(session.placeAgent(0, {0, 0}, "corner")));
  // (15, 5) is inside room b, but the placement targets room a (index 0):
  // room and position are validated together, so this fails too.
  REQUIRE_FALSE(ok(session.placeAgent(0, {15, 5}, "wrong room")));
  // An out-of-range room index fails.
  REQUIRE_FALSE(ok(session.placeAgent(7, {5, 5}, "no room")));
  // Nothing was appended by any of the failures.
  REQUIRE(session.placements().empty());
}

TEST_CASE("session: placeAgent into a room the rebuild skipped fails",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("bad", square(0, 0, 10, 10));
  buffer.addRoom("good", square(20, 0, 10, 10));
  session.apply(buffer);

  // Invalidate room 0: the next rebuild skips it, so its room id is the
  // invalid sentinel while room 1 keeps a valid one.
  buffer.setRoomVertices(0, bowtie());
  REQUIRE_FALSE(buffer.rooms()[0].valid);
  session.apply(buffer);

  REQUIRE_FALSE(session.report().roomIds[0].valid());
  REQUIRE(session.report().roomIds[1].valid());

  // Placing into the skipped room fails on the room-id check (the position is
  // irrelevant); placing into the good room succeeds.
  REQUIRE_FALSE(ok(session.placeAgent(0, {5, 5}, "x")));
  REQUIRE(ok(session.placeAgent(1, {25, 5}, "y")));
  REQUIRE(session.placements().size() == 1);
  REQUIRE(session.placements()[0].label == "y");
}

TEST_CASE("session: removeAgent destroys the entity and drops the spec",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  const CharacterId character = session.placements()[0].character;
  REQUIRE(session.world()->entities().valid(character));

  REQUIRE(ok(session.removeAgent(0)));
  REQUIRE(session.placements().empty());
  REQUIRE_FALSE(session.world()->entities().valid(character));
  REQUIRE(findAgent(*session.world(), character) == nullptr);

  // Out-of-range removal is a no-op failure.
  REQUIRE_FALSE(ok(session.removeAgent(0)));
}

TEST_CASE("session: removeAgent on an unspawned placement drops the spec",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(1, {15, 5}, "beta")));
  REQUIRE(ok(session.placeAgent(1, {18, 5}, "gamma")));
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40))); // touches alpha
  REQUIRE(ok(session.setRelationship(1, 2, RelationshipDimension::kTrust,
                                     30))); // survives the removal

  // Invalidate room a so the recompile flags the placement unspawned.
  buffer.setRoomVertices(0, bowtie());
  session.apply(buffer);
  REQUIRE(session.placements().size() == 3);
  REQUIRE_FALSE(session.placements()[0].spawned);
  REQUIRE(session.placements()[1].spawned);
  REQUIRE(session.placements()[2].spawned);

  // Removing an unspawned placement skips the destroy (there is no live
  // entity) but still drops the spec — and the relationship specs re-index
  // exactly like the placements (SIM-076): the pairs touching alpha drop,
  // beta -> gamma's indices decrement.
  REQUIRE(ok(session.removeAgent(0)));
  REQUIRE(session.placements().size() == 2);
  REQUIRE(session.placements()[0].label == "beta");
  REQUIRE(session.placements()[1].label == "gamma");
  REQUIRE(session.relationships().size() == 1);
  REQUIRE(session.relationships()[0].fromPlacement == 0);
  REQUIRE(session.relationships()[0].toPlacement == 1);
  REQUIRE(session.relationships()[0].dimension ==
          RelationshipDimension::kTrust);
  REQUIRE(session.relationships()[0].value == 30);
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kTrust)
              .value_or(-1) == 30);
}

TEST_CASE("session: onRoomRemoved re-indexes placements like the buffer",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  buffer.addRoom("c", square(20, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "in a")));
  REQUIRE(ok(session.placeAgent(1, {15, 5}, "in b")));
  REQUIRE(ok(session.placeAgent(2, {25, 5}, "in c")));

  // Remove room a: the buffer drops its doors and decrements later rooms;
  // the session mirrors that for placements.
  buffer.removeRoom(0);
  session.onRoomRemoved(0);

  REQUIRE(session.placements().size() == 2);
  REQUIRE(session.placements()[0].label == "in b");
  REQUIRE(session.placements()[0].bufferRoom == 0);
  REQUIRE(session.placements()[1].label == "in c");
  REQUIRE(session.placements()[1].bufferRoom == 1);
}

TEST_CASE("session: onRoomRemoved decrements rooms after a middle removal",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  buffer.addRoom("c", square(20, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "in a")));
  REQUIRE(ok(session.placeAgent(1, {15, 5}, "in b")));
  REQUIRE(ok(session.placeAgent(2, {25, 5}, "in c")));

  // Remove the middle room b: "in a" keeps index 0, "in c" shifts 2 -> 1.
  buffer.removeRoom(1);
  session.onRoomRemoved(1);

  REQUIRE(session.placements().size() == 2);
  REQUIRE(session.placements()[0].label == "in a");
  REQUIRE(session.placements()[0].bufferRoom == 0);
  REQUIRE(session.placements()[1].label == "in c");
  REQUIRE(session.placements()[1].bufferRoom == 1);
}

// ---------------------------------------------------------------------------
// Recompile survival.
// ---------------------------------------------------------------------------

TEST_CASE("session: placements survive a recompile", "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));

  // Edit the buffer (skew room b — the agent in room a is unaffected).
  std::vector<Vec2> bRing = buffer.rooms()[1].vertices;
  bRing[1].x += 1.0f;
  buffer.setRoomVertices(1, bRing);
  REQUIRE(buffer.rooms()[1].valid);

  session.apply(buffer); // Recompile: fresh world, placements re-applied.

  REQUIRE(session.placements().size() == 1);
  const AgentPlacement &p = session.placements()[0];
  REQUIRE(p.spawned);
  REQUIRE(p.label == "alpha");
  REQUIRE(p.bufferRoom == 0);
  // The fresh world minted a fresh token at the same position.
  const AgentState *st = findAgent(*session.world(), p.character);
  REQUIRE(st != nullptr);
  REQUIRE(st->position.x == Approx(5.0f));
  REQUIRE(st->position.y == Approx(5.0f));
}

TEST_CASE(
    "session: deleting a room drops its agent and survivors respawn after a "
    "recompile",
    "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  buffer.addRoom("c", square(20, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "in a")));
  REQUIRE(ok(session.placeAgent(1, {15, 5}, "in b")));
  REQUIRE(ok(session.placeAgent(2, {25, 5}, "in c")));

  // Delete room a (holding an agent): its placement is dropped and the later
  // rooms shift down; then recompile against the edited buffer.
  buffer.removeRoom(0);
  session.onRoomRemoved(0);
  session.apply(buffer);

  // Survivors "in b" and "in c" now live in buffer rooms 0 and 1, and both
  // respawned into the fresh world at their original positions.
  REQUIRE(session.placements().size() == 2);
  REQUIRE(session.placements()[0].label == "in b");
  REQUIRE(session.placements()[0].bufferRoom == 0);
  REQUIRE(session.placements()[0].spawned);
  REQUIRE(session.placements()[1].label == "in c");
  REQUIRE(session.placements()[1].bufferRoom == 1);
  REQUIRE(session.placements()[1].spawned);

  const AgentState *b =
      findAgent(*session.world(), session.placements()[0].character);
  const AgentState *c =
      findAgent(*session.world(), session.placements()[1].character);
  REQUIRE(b != nullptr);
  REQUIRE(c != nullptr);
  REQUIRE(b->position.x == Approx(15.0f));
  REQUIRE(c->position.x == Approx(25.0f));
}

TEST_CASE("session: a placement whose room becomes invalid is flagged",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));

  // Make room a invalid: the rebuild skips it, so the placement can no
  // longer spawn — but it is kept and flagged, never silently dropped.
  buffer.setRoomVertices(0, bowtie());
  REQUIRE_FALSE(buffer.rooms()[0].valid);

  session.apply(buffer);

  REQUIRE(session.placements().size() == 1);
  const AgentPlacement &p = session.placements()[0];
  REQUIRE_FALSE(p.spawned);
  REQUIRE_FALSE(p.error.empty());
}

TEST_CASE("session: reset clears the world and placements", "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "beta")));
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40)));
  session.stepPerception();

  session.reset();
  REQUIRE_FALSE(session.compiled());
  REQUIRE(session.world() == nullptr);
  REQUIRE(session.placements().empty());
  REQUIRE(session.relationships().empty()); // The pair specs go too (SIM-076).
  // Without a world the read-back answers the honest nullopt, and the
  // write refuses — both fail-safe steps, not crashes.
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kFriendship) ==
          std::nullopt);
  REQUIRE_FALSE(
      ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                 40)));
  REQUIRE(session.observations().empty());
  REQUIRE(session.generation() == 0);
}

// ---------------------------------------------------------------------------
// Perception stepping (re-uses SIM-013's geometry as ground truth).
// ---------------------------------------------------------------------------

TEST_CASE("session: two agents in one room detect each other", "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);

  REQUIRE(ok(session.placeAgent(0, {3, 5}, "x")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "y")));
  session.stepPerception();

  REQUIRE(session.generation() == 1);
  const std::vector<Observation> &obs = session.observations();
  REQUIRE(obs.size() == 2); // Each detects the other.
  for (const Observation &o : obs) {
    REQUIRE(o.room == session.report().roomIds[0]);
    REQUIRE(o.reason == ObservationKind::kSameRoom);
  }
  // The two observations are the two directions of the pair.
  REQUIRE(obs[0].observer == obs[1].observed);
  REQUIRE(obs[0].observed == obs[1].observer);
  // The positions are the observed entities' positions: {(3,5), (7,5)}.
  const bool atX = obs[0].position.x == Approx(3.0f) &&
                   obs[0].position.y == Approx(5.0f);
  const bool atY = obs[0].position.x == Approx(7.0f) &&
                   obs[0].position.y == Approx(5.0f);
  REQUIRE(atX != atY); // Exactly one observation carries each position.
}

TEST_CASE("session: agents in different rooms detect nothing (room gate)",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);

  REQUIRE(ok(session.placeAgent(0, {5, 5}, "in a")));
  REQUIRE(ok(session.placeAgent(1, {15, 5}, "in b")));
  session.stepPerception();

  REQUIRE(session.observations().empty());
}

TEST_CASE("session: agents beyond perception range detect nothing",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("wide", square(0, 0, 20, 10));
  session.apply(buffer);

  REQUIRE(ok(session.placeAgent(0, {2, 5}, "left")));
  REQUIRE(ok(session.placeAgent(0, {13, 5}, "right"))); // 11 m apart.
  session.stepPerception();

  REQUIRE(session.observations().empty());
}

TEST_CASE("session: concave occlusion blocks a sight line", "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("U", roomU());
  session.apply(buffer);

  // Both arms at y = 8: same room, in range (9 m), but the notch walls
  // (x = 3 and x = 9) block the sightline.
  REQUIRE(ok(session.placeAgent(0, {1.5f, 8.0f}, "left arm")));
  REQUIRE(ok(session.placeAgent(0, {10.5f, 8.0f}, "right arm")));
  session.stepPerception();

  REQUIRE(session.observations().empty());
}

TEST_CASE("session: the bottom band of the U-room sees across", "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("U", roomU());
  session.apply(buffer);

  // Both at y = 2 (the solid bottom band): same room, in range, unobstructed.
  REQUIRE(ok(session.placeAgent(0, {1.5f, 2.0f}, "left")));
  REQUIRE(ok(session.placeAgent(0, {10.5f, 2.0f}, "right")));
  session.stepPerception();

  REQUIRE(session.observations().size() == 2);
}

TEST_CASE("session: each step re-emits observations and bumps the generation",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "x")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "y")));

  session.stepPerception();
  REQUIRE(session.generation() == 1);
  REQUIRE(session.observations().size() == 2);

  // D4: perception samples every step; a second step re-emits the same set
  // (the collector replaces, never accumulates).
  session.stepPerception();
  REQUIRE(session.generation() == 2);
  REQUIRE(session.observations().size() == 2);
}

TEST_CASE(
    "session: identical buffer + placements + step yields identical "
    "observations",
    "[editor]") {
  auto run = []() {
    SimSession session;
    EditBuffer buffer;
    buffer.addRoom("a", square(0, 0, 10, 10));
    buffer.addRoom("b", square(10, 0, 10, 10));
    session.apply(buffer);
    session.placeAgent(0, {3, 5}, "x");
    session.placeAgent(0, {7, 5}, "y");
    session.stepPerception();
    return session.observations();
  };
  const std::vector<Observation> first = run();
  const std::vector<Observation> second = run();

  REQUIRE(first.size() == 2);
  REQUIRE(first.size() == second.size());
  for (std::size_t i = 0; i < first.size(); ++i) {
    // Two identical sessions mint identical tokens, so even the ids match.
    REQUIRE(first[i].observer == second[i].observer);
    REQUIRE(first[i].observed == second[i].observed);
    REQUIRE(first[i].room == second[i].room);
    REQUIRE(first[i].reason == second[i].reason);
    REQUIRE(first[i].position.x == Approx(second[i].position.x));
    REQUIRE(first[i].position.y == Approx(second[i].position.y));
  }
}

// ---------------------------------------------------------------------------
// Knowledge (SIM-014): the session installs the knowledge subscriber at
// apply time, so every step's observations become the observing agents'
// durable beliefs — the observation view's knowledge panel reads exactly
// these records. Time stays frozen in the session (perception consumes
// none), so belief timestamps equal the epoch throughout.
// ---------------------------------------------------------------------------

TEST_CASE("session: stepping fills each agent's knowledge independently",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);

  REQUIRE(ok(session.placeAgent(0, {3, 5}, "x")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "y")));
  REQUIRE(ok(session.placeAgent(1, {15, 5}, "z")));

  // Before the first step: the bases exist (spawn attaches them) but hold
  // nothing.
  for (const AgentPlacement &p : session.placements()) {
    const KnowledgeBase *kb =
        findKnowledge(*session.world(), static_cast<EntityId>(p.character));
    REQUIRE(kb != nullptr);
    REQUIRE(kb->known.empty());
    REQUIRE(kb->observations.empty());
    REQUIRE(kb->knownRooms.empty());
  }

  session.stepPerception();

  const CharacterId x = session.placements()[0].character;
  const CharacterId y = session.placements()[1].character;
  const CharacterId z = session.placements()[2].character;
  const RoomId roomA = session.report().roomIds[0];
  const RoomId roomB = session.report().roomIds[1];

  // x and y know each other, with the observed positions and room.
  const KnownEntity *knownY = findKnownEntity(*session.world(),
                                              static_cast<EntityId>(x),
                                              static_cast<EntityId>(y));
  REQUIRE(knownY != nullptr);
  REQUIRE(knownY->lastKnownPosition.x == Approx(7.0f));
  REQUIRE(knownY->lastKnownPosition.y == Approx(5.0f));
  REQUIRE(knownY->lastKnownRoom == roomA);
  REQUIRE(knownY->lastObserved == session.world()->now());
  REQUIRE(findKnownEntity(*session.world(), static_cast<EntityId>(y),
                          static_cast<EntityId>(x)) != nullptr);

  // z is in the other room: it observed nothing, and knows nothing of a or
  // of room a (the room gate, at the knowledge layer).
  const KnowledgeBase *kbZ =
      findKnowledge(*session.world(), static_cast<EntityId>(z));
  REQUIRE(kbZ != nullptr);
  REQUIRE(kbZ->known.empty());
  REQUIRE(kbZ->observations.empty());
  REQUIRE(kbZ->knownRooms.empty());
  REQUIRE_FALSE(knowsRoom(*session.world(), static_cast<EntityId>(z), roomA));

  // Belief index and channel history agree for x.
  const KnowledgeBase *kbX =
      findKnowledge(*session.world(), static_cast<EntityId>(x));
  REQUIRE(kbX->known.size() == 1u);
  REQUIRE(kbX->observations.size() == 1u);
  REQUIRE(kbX->observations[0].observed == static_cast<EntityId>(y));
  REQUIRE(kbX->knownRooms.count(roomA) == 1u);
  REQUIRE(kbX->knownRooms.count(roomB) == 0u);
}

TEST_CASE("session: the knowledge log accumulates across steps; the belief "
          "slot stays single",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "x")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "y")));

  session.stepPerception();
  session.stepPerception();

  const CharacterId x = session.placements()[0].character;
  const KnowledgeBase *kbX =
      findKnowledge(*session.world(), static_cast<EntityId>(x));
  REQUIRE(kbX != nullptr);
  // R7: the log is append-only — two steps, two records. R3: the belief is
  // one atomic slot (the second step's equal-timestamp record re-stamps
  // it; the monotonicity guard admits equal, rejects older).
  REQUIRE(kbX->observations.size() == 2u);
  REQUIRE(kbX->known.size() == 1u);
  const KnownEntity *known = &kbX->known.begin()->second;
  REQUIRE(known->lastObserved == session.world()->now());
}

TEST_CASE("session: removing an observed agent drops the belief on the next "
          "resolve",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "x")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "y")));
  session.stepPerception();

  const CharacterId x = session.placements()[0].character;
  const CharacterId y = session.placements()[1].character;
  REQUIRE(findKnownEntity(*session.world(), static_cast<EntityId>(x),
                          static_cast<EntityId>(y)) != nullptr);

  // D1's destroy-invalidation is event-driven: removeAgent destroys the
  // entity (queuing EntityDestroyed), but the belief survives until the
  // next resolve — the next step.
  REQUIRE(ok(session.removeAgent(1)));
  REQUIRE(findKnownEntity(*session.world(), static_cast<EntityId>(x),
                          static_cast<EntityId>(y)) != nullptr);

  session.stepPerception();
  REQUIRE(findKnownEntity(*session.world(), static_cast<EntityId>(x),
                          static_cast<EntityId>(y)) == nullptr);
  // History outlives belief: x's log still carries the raw record, and the
  // room knowledge is unaffected.
  const KnowledgeBase *kbX =
      findKnowledge(*session.world(), static_cast<EntityId>(x));
  REQUIRE(kbX != nullptr);
  REQUIRE(kbX->observations.size() == 1u);
  REQUIRE(kbX->knownRooms.count(session.report().roomIds[0]) == 1u);
}

// ---------------------------------------------------------------------------
// The M2 decision surface (SIM-018–025): the navigation graph, the planner,
// the decision chain and manual issuance. System-tier like the rest of the
// suite: real worlds, real placements, real beliefs.
// ---------------------------------------------------------------------------

namespace {

/// \brief A three-room chain a—b—c plus one isolated room d: a—b share a
/// door (authored on a's right edge at t = 0.5, the compile-reset default is
/// closed), b—c share a door, d has none. Returns the compiled world's room
/// ids in \c out (a, b, c, d).
struct DecisionFixture {
  SimSession session;
  RoomId a, b, c, d;

  explicit DecisionFixture(bool placeAgents = true) {
    EditBuffer buffer;
    buffer.addRoom("a", square(0, 0, 10, 10));
    buffer.addRoom("b", square(10, 0, 10, 10));
    buffer.addRoom("c", square(20, 0, 10, 10));
    buffer.addRoom("d", square(40, 0, 10, 10));
    REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok);
    REQUIRE(buffer.addDoor(1, 1, 0.5f, 1.0f).ok);
    session.apply(buffer);
    REQUIRE(session.report().clean());
    a = session.report().roomIds[0];
    b = session.report().roomIds[1];
    c = session.report().roomIds[2];
    d = session.report().roomIds[3];
    if (placeAgents) {
      REQUIRE(ok(session.placeAgent(0, {5, 5}, "in a")));
    }
  }

  /// Open the a—b door in the compiled world.
  void openAB() {
    REQUIRE(ok(session.world()->environment().openDoor(a, 1, 0.5f)));
  }
};

/// \brief Bit equality of two search bounds (SIM-085's pins): integer
/// members, so == is exact.
bool boundsEqual(PlanningBounds a, PlanningBounds b) {
  return a.maxSteps == b.maxSteps && a.maxStates == b.maxStates;
}

/// \brief A deterministic dump of a turn log's M3 entries (SIM-077): type
/// tag, the raw token(s) involved, dimension, before, after — enough to pin
/// walked-vs-stepped bit identity exactly for the
/// psychology/condition/relationship family (token assignment is
/// deterministic given identical spawn sequences, so the raw values are a
/// safe identity field; they never cross module boundaries beyond the dump).
std::string m3LogDump(const SimSession &session) {
  std::string dump;
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    std::visit(
        [&dump](const auto &event) {
          using T = std::decay_t<decltype(event)>;
          if constexpr (std::is_same_v<T, PsychologyChanged>) {
            dump += "P:" + std::to_string(event.agent.raw()) + ":" +
                    std::to_string(static_cast<int>(event.dimension)) + ":" +
                    std::to_string(event.before) + ":" +
                    std::to_string(event.after) + "\n";
          } else if constexpr (std::is_same_v<T, PhysicalConditionChanged>) {
            dump += "C:" + std::to_string(event.agent.raw()) + ":" +
                    std::to_string(static_cast<int>(event.dimension)) + ":" +
                    std::to_string(event.before) + ":" +
                    std::to_string(event.after) + "\n";
          } else if constexpr (std::is_same_v<T, RelationshipChanged>) {
            dump += "R:" + std::to_string(event.holder.raw()) + ":" +
                    std::to_string(event.target.raw()) + ":" +
                    std::to_string(static_cast<int>(event.dimension)) + ":" +
                    std::to_string(event.before) + ":" +
                    std::to_string(event.after) + "\n";
          }
        },
        entry.event);
  }
  return dump;
}

/// \brief Whether the turn log holds an \c ObjectiveStarted for \c owner.
bool logHasStarted(const SimSession &session, CharacterId owner) {
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    if (const ObjectiveStarted *started =
            std::get_if<ObjectiveStarted>(&entry.event)) {
      if (started->owner == owner) {
        return true;
      }
    }
  }
  return false;
}

} // namespace

TEST_CASE("session: the navigation graph is built with the world",
          "[editor]") {
  SimSession bare;
  // Not compiled: the empty graph answers — every room unknown.
  REQUIRE_FALSE(bare.nav().hasRoom(RoomId(1)));

  const DecisionFixture fx;
  REQUIRE(fx.session.nav().hasRoom(fx.a));
  REQUIRE(fx.session.nav().hasRoom(fx.b));
  REQUIRE(fx.session.nav().hasRoom(fx.c));
  // The isolated room is a vertex with no edges.
  REQUIRE(fx.session.nav().hasRoom(fx.d));
  REQUIRE(fx.session.nav().edges(fx.d).empty());
  // One edge per door, in both directions: a—b and b—c.
  REQUIRE(fx.session.nav().edges(fx.a).size() == 1);
  REQUIRE(fx.session.nav().edges(fx.b).size() == 2);
  REQUIRE(fx.session.nav().edges(fx.c).size() == 1);
}

TEST_CASE("session: planFor plans moves with explicit door steps",
          "[editor]") {
  DecisionFixture fx;
  SimSession &session = fx.session;

  // An open door: one move step at the route's cost.
  fx.openAB();
  PlanResult open =
      session.planFor(0, ObjectiveType::kMoveToLocation, RoomTarget{fx.b});
  REQUIRE(open.status == PlanStatus::kSuccess);
  REQUIRE(open.plan.has_value());
  REQUIRE(open.plan->steps.size() == 1);
  REQUIRE(open.plan->totalCost == Approx(1.0f));
  const ActionDefinition *moved =
      session.world()->actions().get(open.plan->steps[0].action);
  REQUIRE(moved != nullptr);
  REQUIRE(moved->kind == ActionKind::kMove);

  // A closed door: the opening step is explicit (the planner never absorbs
  // a closed door into a move route).
  REQUIRE(ok(session.world()->environment().closeDoor(fx.a, 1, 0.5f)));
  PlanResult closed =
      session.planFor(0, ObjectiveType::kMoveToLocation, RoomTarget{fx.b});
  REQUIRE(closed.status == PlanStatus::kSuccess);
  REQUIRE(closed.plan.has_value());
  REQUIRE(closed.plan->steps.size() == 2);
  const ActionDefinition *opened =
      session.world()->actions().get(closed.plan->steps[0].action);
  REQUIRE(opened != nullptr);
  REQUIRE(opened->kind == ActionKind::kOpenDoor);

  // The isolated room: unreachable full stop.
  PlanResult isolated =
      session.planFor(0, ObjectiveType::kMoveToLocation, RoomTarget{fx.d});
  REQUIRE(isolated.status == PlanStatus::kNoPlan);
  REQUIRE(isolated.diagnostics.noPlan == NoPlanReason::kNoRoute);
  REQUIRE(isolated.diagnostics.room == fx.d);

  // kStay: the goal is satisfied at entry — success with an empty plan.
  PlanResult stay = session.planFor(0, ObjectiveType::kStay, StayTarget{});
  REQUIRE(stay.status == PlanStatus::kSuccess);
  REQUIRE(stay.plan.has_value());
  REQUIRE(stay.plan->steps.empty());
  REQUIRE(stay.plan->totalCost == Approx(0.0f));
}

TEST_CASE("session: the plan bounds are the agent's own", "[editor]") {
  // SIM-085: the session resolves the agent's search reach through the
  // shipped public rule — the plan manager's own composition (plan_manager
  // composes attributeFractionsOf, fail-closed neutral, then
  // planningBoundsFor, shrink-only), not a re-derivation. One authored mind
  // below neutral, one above, the Observer fallback at neutral.
  SimSession session;
  std::array<AttributeValue, kAttributeCount> attributes{};
  attributes.fill(kNeutralAttributeValue);
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  traits.fill(kNeutralPersonalityTendency);
  attributes[static_cast<std::size_t>(AttributeKind::kIntelligence)] = 0;
  const std::optional<std::size_t> dim =
      session.addCharacterDefinition("Dim", attributes, traits);
  attributes[static_cast<std::size_t>(AttributeKind::kIntelligence)] = 25;
  const std::optional<std::size_t> mid =
      session.addCharacterDefinition("Mid", attributes, traits);
  attributes[static_cast<std::size_t>(AttributeKind::kIntelligence)] = 100;
  const std::optional<std::size_t> wise =
      session.addCharacterDefinition("Wise", attributes, traits);
  REQUIRE(dim.has_value());
  REQUIRE(mid.has_value());
  REQUIRE(wise.has_value());

  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 14, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {2, 5}, "dim", *dim)));
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "mid", *mid)));
  REQUIRE(ok(session.placeAgent(0, {8, 5}, "wise", *wise)));
  REQUIRE(ok(session.placeAgent(0, {11, 5}, "observer"))); // Fallback.

  // The bounds match planningBoundsFor at the authored intelligence — the
  // ticket's examples: 25 → 16 steps, 0 → the floor of 1. The rule's own
  // arithmetic is pinned core-side (the attribute-modifiers battery);
  // these pins are the session's composition through it.
  REQUIRE(boundsEqual(session.planningBoundsFor(0),
                      planningBoundsFor(0.0f)));
  REQUIRE(session.planningBoundsFor(0).maxSteps == 1); // The floor.
  REQUIRE(session.planningBoundsFor(0).maxStates == kDefaultPlanningMaxStates);
  REQUIRE(boundsEqual(session.planningBoundsFor(1),
                      planningBoundsFor(25.0f / 100.0f)));
  REQUIRE(session.planningBoundsFor(1).maxSteps == 16);
  REQUIRE(session.planningBoundsFor(1).maxStates == kDefaultPlanningMaxStates);
  // At or above neutral — and shrink-only means above-neutral never
  // expands: the default caps bit-for-bit (Wise and the Observer alike).
  REQUIRE(boundsEqual(session.planningBoundsFor(2), PlanningBounds{}));
  REQUIRE(boundsEqual(session.planningBoundsFor(3), PlanningBounds{}));
  REQUIRE(session.planningBoundsFor(2).maxSteps == kDefaultPlanningMaxSteps);
  REQUIRE(session.planningBoundsFor(2).maxStates == kDefaultPlanningMaxStates);

  // Fail-safe: every miss answers the default caps — exactly what the
  // fail-closed neutral resolution gives, so the two answers never
  // diverge. No world, an out-of-range index, an unspawned placement (the
  // broken-room flag), a registry-dead character (the stale spawned flag —
  // only an external producer can reach it).
  SimSession bare;
  REQUIRE(boundsEqual(bare.planningBoundsFor(0), PlanningBounds{}));
  REQUIRE(boundsEqual(session.planningBoundsFor(99), PlanningBounds{}));
  buffer.setRoomVertices(0, bowtie());
  session.apply(buffer);
  REQUIRE_FALSE(session.placements()[0].spawned);
  REQUIRE(boundsEqual(session.planningBoundsFor(0), PlanningBounds{}));
  buffer.setRoomVertices(0, square(0, 0, 14, 10));
  session.apply(buffer);
  REQUIRE(session.placements()[0].spawned);
  REQUIRE(ok(session.world()->entities().destroy(
      session.placements()[0].character)));
  REQUIRE(session.placements()[0].spawned); // Stale by design.
  REQUIRE(boundsEqual(session.planningBoundsFor(0), PlanningBounds{}));
}

TEST_CASE("session: intelligence-scaled bounds degrade the plan decisively "
          "below neutral",
          "[editor]") {
  // SIM-085's acceptance geometry — the shipped intelligence-no-plan
  // scenario's mechanism at the session: the closed-door journey (the
  // compile-reset default) the scenario's dim mind (intelligence 2 →
  // fraction 0.02 → reach round(64 × 0.02) = 1) can never plan — two steps,
  // open the closed door then move — while the default reach plans it. The
  // verdict is decisive: kNoPlan/kDepthLimit, no hang (SIM-025's termination
  // guarantee under a scaled bound).
  SimSession session;
  std::array<AttributeValue, kAttributeCount> attributes{};
  attributes.fill(kNeutralAttributeValue);
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  traits.fill(kNeutralPersonalityTendency);
  attributes[static_cast<std::size_t>(AttributeKind::kIntelligence)] = 2;
  const std::optional<std::size_t> dim =
      session.addCharacterDefinition("Dim", attributes, traits);
  REQUIRE(dim.has_value());
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok);
  session.apply(buffer);
  REQUIRE(session.report().clean());
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "dim", *dim)));
  REQUIRE(ok(session.placeAgent(0, {2, 5}, "neutral"))); // The Observer.

  // The reach tells the story first: one step.
  REQUIRE(session.planningBoundsFor(0).maxSteps == 1);

  const RoomId b = session.report().roomIds[1];
  // The dim mind: the journey is two steps, the bounded search never
  // reaches the goal, and the verdict is the depth cap — not a hang and
  // not an ambiguous "unsatisfiable".
  PlanResult dimPlan =
      session.planFor(0, ObjectiveType::kMoveToLocation, RoomTarget{b});
  REQUIRE(dimPlan.status == PlanStatus::kNoPlan);
  REQUIRE(dimPlan.diagnostics.noPlan == NoPlanReason::kDepthLimit);
  REQUIRE_FALSE(dimPlan.plan.has_value());

  // The neutral twin, same world, same geometry, same objective: the
  // default reach plans the very journey — the open + move pair. The fix
  // only bites where authored state exists (the M3 house rule).
  PlanResult neutralPlan =
      session.planFor(1, ObjectiveType::kMoveToLocation, RoomTarget{b});
  REQUIRE(neutralPlan.status == PlanStatus::kSuccess);
  REQUIRE(neutralPlan.plan.has_value());
  REQUIRE(neutralPlan.plan->steps.size() == 2);
  REQUIRE(boundsEqual(session.planningBoundsFor(1), PlanningBounds{}));
}

TEST_CASE("session: the why-log accumulates across turns and full-chain "
          "runs",
          "[editor]") {
  // SIM-086: the SIM-029 store read through the session. The decision loop
  // records per agent every turn (it visits every live character: one
  // kSelection-or-kHold plus one kPlanReconciliation), and the session's
  // full-chain run records its traced chain too — the editor's button is a
  // decision that happened, and the store is where what-happened lives.
  // The snapshot is a value copy; the clear seam mirrors the store's own
  // (behaviourally safe — SIM-029 D7).
  DecisionFixture fx;
  SimSession &session = fx.session;

  // No history answers honestly: the empty vector, not an error.
  REQUIRE(session.diagnosticsFor(0).empty());

  // One turn: the loop visits the agent — selection then reconciliation in
  // the store's append order; newest-first here reverses them. Nothing held:
  // the selection record's decision is kNoCandidates and the reconciliation
  // row the no-holdings one — both recorded, not hidden.
  session.stepTurn();
  const std::vector<DiagnosticRecord> afterTurn = session.diagnosticsFor(0);
  REQUIRE(afterTurn.size() == 2);
  REQUIRE(afterTurn[0].kind == DiagnosticKind::kPlanReconciliation);
  REQUIRE(afterTurn[1].kind == DiagnosticKind::kSelection);
  REQUIRE(afterTurn[0].plan.has_value());
  REQUIRE(afterTurn[0].plan->outcome == ReconciliationOutcome::kNoHoldings);
  REQUIRE(afterTurn[1].selection.has_value());
  REQUIRE(afterTurn[1].selection->decision.reason ==
          SelectionReason::kNoCandidates);
  REQUIRE(afterTurn[1].selection->commit ==
          SelectionCommitResult::kNoCandidates);
  // The records' agent and stamp are the loop's own.
  REQUIRE(afterTurn[0].agent == session.placements()[0].character);
  REQUIRE(afterTurn[1].agent == session.placements()[0].character);
  REQUIRE(afterTurn[0].time == afterTurn[1].time); // One turn, one stamp.

  // The full chain records too (SIM-086): the traced form's pipeline record
  // rides the store — the button's chain, distinct from the turn's.
  REQUIRE(session.runDecisionChain(0).reason ==
          SelectionReason::kNoCandidates);
  const std::vector<DiagnosticRecord> afterChain = session.diagnosticsFor(0);
  REQUIRE(afterChain.size() == 3);
  REQUIRE(afterChain[0].kind == DiagnosticKind::kSelection);
  REQUIRE(afterChain[0].selection.has_value());
  REQUIRE(afterChain[0].selection->decision.reason ==
          SelectionReason::kNoCandidates);
  REQUIRE(afterChain[0].time == session.world()->now());

  // The snapshot is a value copy: later appends don't mutate an earlier
  // snapshot (the generatedCandidates pattern's promise — the shell may
  // hold a snapshot across frames safely).
  session.stepTurn();
  REQUIRE(session.diagnosticsFor(0).size() == 5);
  REQUIRE(afterChain.size() == 3);
  REQUIRE(afterChain[0].kind == DiagnosticKind::kSelection);
  REQUIRE(afterChain[0].selection.has_value());
  REQUIRE(afterChain[0].selection->decision.reason ==
          SelectionReason::kNoCandidates);
  // The deep content survives too: the snapshot's older entries are still
  // the turn's records, unchanged (not just the newest one).
  REQUIRE(afterChain[1].kind == DiagnosticKind::kPlanReconciliation);
  REQUIRE(afterChain[2].kind == DiagnosticKind::kSelection);

  // The clear seam mirrors the store's clear — and recording continues
  // after it (the write-only pin, editor-side: clearing changes the
  // readable history and no future behaviour).
  session.clearDiagnostics(0);
  REQUIRE(session.diagnosticsFor(0).empty());
  session.stepTurn();
  REQUIRE(session.diagnosticsFor(0).size() == 2);

  // Fail-safe: no world, an out-of-range index, an unspawned placement (the
  // broken-room flag), a registry-dead character (the stale spawned flag —
  // only an external producer can reach it). The store keeps a dead agent's
  // ring (its records age out with it — SIM-068's territory), but the
  // session's read surface is liveness-gated: it never answers from a dead
  // entity's ghosts, and the clear seam refuses without world contact.
  {
    SimSession session2;
    REQUIRE(session2.diagnosticsFor(0).empty());
    session2.clearDiagnostics(0); // No world: refuses, no crash.

    EditBuffer buffer;
    buffer.addRoom("a", square(0, 0, 10, 10));
    session2.apply(buffer);
    REQUIRE(ok(session2.placeAgent(0, {5, 5}, "x")));
    REQUIRE(session2.diagnosticsFor(99).empty()); // Out of range.

    // Unspawned: the room becomes a bowtie, the recompile flags the spec.
    buffer.setRoomVertices(0, bowtie());
    session2.apply(buffer);
    REQUIRE_FALSE(session2.placements()[0].spawned);
    REQUIRE(session2.diagnosticsFor(0).empty());
    session2.clearDiagnostics(0); // Refuses without world contact.

    // The write-side guard (SIM-086): the chain answers the fail-safe
    // outcome for an unspawned placement and an out-of-range index - and
    // records NOTHING: no ring for the invalid token in the store. The pin
    // queries the store directly, because the read-side guard alone would
    // mask a dropped write guard (diagnosticsFor answers empty either way).
    REQUIRE(session2.runDecisionChain(0).reason ==
            SelectionReason::kNoCandidates);
    REQUIRE(session2.runDecisionChain(99).reason ==
            SelectionReason::kNoCandidates);
    REQUIRE(session2.world()->diagnostics().history(CharacterId{}).empty());

    buffer.setRoomVertices(0, square(0, 0, 10, 10));
    session2.apply(buffer);
    REQUIRE(session2.placements()[0].spawned);

    // Registry-dead: records exist, then the entity is destroyed from
    // underneath — the guard answers, not the ring's emptiness.
    session2.stepTurn();
    REQUIRE_FALSE(session2.diagnosticsFor(0).empty());
    REQUIRE(ok(session2.world()->entities().destroy(
        session2.placements()[0].character)));
    REQUIRE(session2.placements()[0].spawned); // Stale by design.
    REQUIRE(session2.diagnosticsFor(0).empty());
    session2.clearDiagnostics(0); // Refuses: no ghost clears.

    // The write-side liveness gate (hunt-086's find): the chain still
    // answers the fail-safe outcome, but records NOTHING for a character no
    // longer in the world — its token would pass a validity check and write
    // an orphan the read surface refuses. The store's ring for the dead
    // token stays exactly what the turn left.
    const CharacterId dead = session2.placements()[0].character;
    REQUIRE(session2.world()->diagnostics().history(dead).size() == 2);
    REQUIRE(session2.runDecisionChain(0).reason ==
            SelectionReason::kNoCandidates);
    REQUIRE(session2.world()->diagnostics().history(dead).size() == 2);
  }
}

TEST_CASE("session: the selection record answers why from itself alone",
          "[editor]") {
  // SIM-086's marquee pin: the record carries the resolved decision context
  // and the per-candidate relationship values (SIM-033/036/037), so "why
  // was risk damped?" and "why did this goal score higher?" answer from the
  // record alone. An authored mind (bravery 0, leadership 100), a seeded
  // fear (80), an authored relationship (friendship 60 toward the follow
  // target): the full-chain record carries all of it, and the decision's
  // own numbers trace to the record's scores.
  SimSession session;
  std::array<AttributeValue, kAttributeCount> attributes{};
  attributes.fill(kNeutralAttributeValue);
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  traits.fill(kNeutralPersonalityTendency);
  attributes[static_cast<std::size_t>(AttributeKind::kBravery)] = 0;
  attributes[static_cast<std::size_t>(AttributeKind::kLeadership)] = 100;
  const std::optional<std::size_t> bold =
      session.addCharacterDefinition("Bold", attributes, traits);
  REQUIRE(bold.has_value());

  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(session.report().clean());
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "bold", *bold)));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "mate")));

  // The seeded fear and the authored relationship — both through the
  // controlled write paths, both resolved by the chain into the record.
  const AgentStateSeed seed{80, 100, 0};
  REQUIRE(ok(session.seedState(0, seed)));
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                      60)));

  // One held follow objective, issued by the player (it takes the primary
  // slot — the incumbent the chain retains).
  const EntityTarget followMate{
      static_cast<EntityId>(session.placements()[1].character)};
  ObjectiveId followId{};
  const ObjectiveDefinition followDef{ObjectiveType::kFollow, 0.0f, 0.0f,
                                      ObjectivePersistence::kPersistent};
  REQUIRE(session.issueObjective(0, followDef, followMate, 0.5f,
                                 followId) == ObjectiveInsertResult::kInserted);

  // The full chain: the traced form records itself (no turn stepped — the
  // button's record is the only one).
  REQUIRE(session.runDecisionChain(0).reason ==
          SelectionReason::kRetainPrimary);
  const std::vector<DiagnosticRecord> records = session.diagnosticsFor(0);
  REQUIRE(records.size() == 1);
  REQUIRE(records[0].kind == DiagnosticKind::kSelection);
  REQUIRE(records[0].agent == session.placements()[0].character);
  REQUIRE(records[0].time == session.world()->now());
  REQUIRE(records[0].selection.has_value());
  const SelectionDiagnostics &sel = *records[0].selection;

  // Collection: the held follow entered evaluation (identity + origin);
  // nothing was swept or excluded.
  REQUIRE(sel.collection.evaluated.size() == 1);
  REQUIRE_FALSE(sel.collection.evaluated[0].generated);
  REQUIRE(sel.collection.evaluated[0].heldId == followId);
  REQUIRE(sel.collection.evaluated[0].slot.has_value());
  REQUIRE(*sel.collection.evaluated[0].slot == ObjectiveSlot::kPrimary);
  REQUIRE(sel.collection.sweptInvalid.empty());
  REQUIRE(sel.collection.excludedHeld.empty());
  REQUIRE(sel.collection.excludedGenerated.empty());

  // Scores: index-aligned with the evaluated entry (the mirror contract).
  REQUIRE(sel.scores.size() == 1);

  // Context: the resolved inputs the scoring ran under — the seeded fear
  // as its fraction, the authored attributes (bravery 0, leadership 100,
  // the rest neutral), the neutral personality, the healthy condition.
  REQUIRE(sel.context.fearFraction == Approx(0.8f));
  REQUIRE(sel.context.attributes.get(AttributeKind::kBravery) == 0);
  REQUIRE(sel.context.attributes.get(AttributeKind::kLeadership) == 100);
  REQUIRE(sel.context.attributes.get(AttributeKind::kIntelligence) ==
          kNeutralAttributeValue);
  REQUIRE(sel.context.personality.get(PersonalityTraitKind::kRiskPreference) ==
          kNeutralPersonalityTendency);
  REQUIRE(sel.context.condition.get(PhysicalDimension::kHealth) ==
          kMaxConditionValue);
  REQUIRE(sel.context.condition.get(PhysicalDimension::kFatigue) == 0);

  // The per-candidate relationship: the authored friendship toward the
  // follow target, carried by the record (index-aligned; the pull is the
  // public arithmetic over the record's own value — positive for
  // friendship, pinned core-side).
  REQUIRE(sel.towardTargets.size() == 1);
  REQUIRE(sel.towardTargets[0].get(RelationshipDimension::kFriendship) == 60);
  REQUIRE(sel.towardTargets[0].get(RelationshipDimension::kHostility) == 0);
  REQUIRE(relationshipAffinityPull(sel.towardTargets[0]) > 0.0f);

  // Suppressed: none (a single held entry, no same-type challenger).
  REQUIRE(sel.suppressed.empty());

  // The decision and the commit — and the record's numbers trace to its own
  // scores (the incumbent's total is the scored set's entry), while the
  // world agrees with the record (the holding is still primary).
  REQUIRE(sel.decision.reason == SelectionReason::kRetainPrimary);
  REQUIRE(sel.decision.incumbent == followId);
  REQUIRE(sel.decision.winner == followId);
  REQUIRE_FALSE(sel.decision.challenger.has_value());
  REQUIRE(sel.decision.incumbentTotal == sel.scores[0].total);
  REQUIRE(sel.decision.challengerTotal == 0.0f);
  REQUIRE(sel.decision.margin == kDefaultSelectionTerms.switchMargin);
  REQUIRE(sel.commit == SelectionCommitResult::kRetained);
  const ObjectiveSet *held = session.holdings(0);
  REQUIRE(held != nullptr);
  REQUIRE(held->primary.has_value());
  REQUIRE(held->primary->instance.id == followId);
}

TEST_CASE("session: a test-suspended primary produces the hold record",
          "[editor]") {
  // SIM-087: the kHold record — SIM-028's hold guard, recorded. The editor
  // has no lifecycle producer (the Decision panel's standing non-goal), so
  // holds are usually absent in practice; this drives one through the
  // manager's public suspend API and pins the record the guard writes.
  DecisionFixture fx;
  SimSession &session = fx.session;

  // A move objective: the first holding is the primary (the manager's rule).
  ObjectiveId id{};
  const ObjectiveDefinition moveDef{ObjectiveType::kMoveToLocation, 0.0f, 0.0f,
                                    ObjectivePersistence::kPersistent};
  REQUIRE(session.issueObjective(0, moveDef, RoomTarget{fx.b}, 0.5f,
                                 id) == ObjectiveInsertResult::kInserted);
  REQUIRE(id.valid());

  // Suspend the primary through the manager's public API. Suspend is
  // slot-retaining (it never cascades), so the primary slot keeps its
  // occupant — now kSuspended — which is exactly the hold guard's
  // predicate.
  REQUIRE(session.world()->objectives().suspendObjective(*session.world(), id) ==
          ObjectiveHoldResult::kApplied);

  // Step the turn: the guard skips selection and reconciliation and records
  // why the agent went silent — one kHold, and nothing else (the guard's
  // regression pin: no selection record is ever produced during the hold,
  // and the absent kinds read as absent entries, not errors).
  session.stepTurn();
  const std::vector<DiagnosticRecord> records = session.diagnosticsFor(0);
  REQUIRE(records.size() == 1);
  REQUIRE(records[0].kind == DiagnosticKind::kHold);
  REQUIRE(records[0].hold.has_value());
  REQUIRE(records[0].hold->suspendedPrimary == id);
  REQUIRE(records[0].agent == session.placements()[0].character);

  // The hold stands: the next turn records another kHold, still no
  // selection — the guard's semantics are unchanged, the record additive.
  session.stepTurn();
  const std::vector<DiagnosticRecord> twoTurns = session.diagnosticsFor(0);
  REQUIRE(twoTurns.size() == 2);
  REQUIRE(twoTurns[0].kind == DiagnosticKind::kHold);
  REQUIRE(twoTurns[1].kind == DiagnosticKind::kHold);
  REQUIRE(twoTurns[0].hold->suspendedPrimary == id);
  REQUIRE(twoTurns[1].hold->suspendedPrimary == id);
}

TEST_CASE("session: a condition-gated refusal records the action failure",
          "[editor]") {
  // SIM-087: the kActionFailed record from the condition gate — the
  // capability refusal (SIM-032's actionPossibleNow / conditionPermitsAction)
  // landing as kPreconditionFailed (the shared granularity, SIM-032 Q8).
  // The a—b door is opened first so the plan is a bare move: kMove declares
  // NO preconditions (action.hpp's table), so a move failing with
  // kPreconditionFailed can only be the capability gate — the route failure
  // would be kNoRoute, and a door precondition would not exist to fail.
  DecisionFixture fx;
  SimSession &session = fx.session;
  fx.openAB(); // The journey a→b is now a bare move.

  ObjectiveId id{};
  const ObjectiveDefinition moveDef{ObjectiveType::kMoveToLocation, 0.0f, 0.0f,
                                    ObjectivePersistence::kPersistent};
  REQUIRE(session.issueObjective(0, moveDef, RoomTarget{fx.b}, 0.5f, id) ==
          ObjectiveInsertResult::kInserted);

  // The fresh agent plans the move (the decision loop's initial-plan row).
  session.stepTurn();

  // Cross the gate: fatigue to 100 (>= kMaxFatigueForAction = 90). The move
  // is already engaged; the gate is consulted at execution, not at plan time
  // (the planner saw a fresh body).
  REQUIRE(ok(session.seedState(0, {0, 100, 100})));

  // Step: the executor starts the move — the capability gate refuses the
  // exhausted body — ActionFailed{kPreconditionFailed}, bridged to a plan
  // failure (kExecutionFailed), both delivered in phase 5 and recorded.
  session.stepTurn();

  const std::vector<DiagnosticRecord> records = session.diagnosticsFor(0);
  bool foundActionFailure = false;
  for (const DiagnosticRecord &r : records) {
    if (r.kind == DiagnosticKind::kActionFailed) {
      foundActionFailure = true;
      REQUIRE(r.actionFailed.has_value());
      REQUIRE(r.actionFailed->reason ==
              ActionFailureReason::kPreconditionFailed);
      REQUIRE(r.agent == session.placements()[0].character);
    }
  }
  REQUIRE(foundActionFailure);
}

TEST_CASE("session: the interrupted follow's replan records the depth-cap "
          "reason kDepthLimit",
          "[editor]") {
  // SIM-087's preferred planner detail (kDepthLimit — SIM-085's reason).
  // FLAG for the ticket author: the kInterruptedReplan row is documented
  // unreachable from the AUTOMATIC loop (nothing auto-interrupts in M2),
  // so this test drives the caller-facing interruption cycle (SIM-026's
  // public interruptPlan) — the row's designed input. The stale-row
  // variant (the proven mechanism) yields kNoRoute, not kDepthLimit; a dim
  // mind cannot reach kDepthLimit through the stale row: its initial plan
  // must fit one step (a pure move step that updateActions starts
  // immediately — no skip window), and two-step journeys are never
  // plannable by a dim mind at all.
  //
  // Geometry: the dim mind (intelligence 2 → reach 1 step, SIM-085's
  // setup) in a; the target in b behind the open door — the one-step
  // follow plan the dim mind CAN plan engages. Interrupt the plan (the
  // objective stays active), and a published observation moves the belief
  // to c — reachable, but two hops: the replan's bounded search exhausts
  // at maxSteps 1 → kNoPlan/kDepthLimit → failPlan publishes over the
  // INTERRUPTED plan (the publish window covers kEngaged and
  // kInterrupted) → the kPlanFailure record.
  SimSession session;
  std::array<AttributeValue, kAttributeCount> attributes{};
  attributes.fill(kNeutralAttributeValue);
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  traits.fill(kNeutralPersonalityTendency);
  attributes[static_cast<std::size_t>(AttributeKind::kIntelligence)] = 2;
  const std::optional<std::size_t> dim =
      session.addCharacterDefinition("Dim", attributes, traits);
  REQUIRE(dim.has_value());

  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  buffer.addRoom("c", square(20, 0, 10, 10));
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok); // a—b (room a, edge 1).
  REQUIRE(buffer.addDoor(1, 1, 0.5f, 1.0f).ok); // b—c (room b, edge 1).
  session.apply(buffer);
  REQUIRE(session.report().clean());
  const RoomId a = session.report().roomIds[0];
  REQUIRE(ok(session.placeAgent(0, {5.0f, 5.0f}, "dim", *dim)));
  REQUIRE(ok(session.placeAgent(1, {15.0f, 5.0f}, "y")));
  const CharacterId x = session.placements()[0].character;
  const CharacterId y = session.placements()[1].character;
  REQUIRE(session.planningBoundsFor(0).maxSteps == 1); // The reach tells.
  REQUIRE(ok(session.world()->environment().openDoor(a, 1, 0.5f)));

  // The belief: X knows Y in b (published; the real bus, the real
  // knowledge subscriber).
  session.world()->events().publish(ObservationMade{Observation{
      static_cast<EntityId>(x), static_cast<EntityId>(y),
      session.report().roomIds[1], {15.0f, 5.0f}, session.world()->now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  session.stepPerception();

  ObjectiveId followId{};
  REQUIRE(session.issueObjective(
              0,
              ObjectiveDefinition{ObjectiveType::kFollow, 0.0f, 0.0f,
                                  ObjectivePersistence::kPersistent},
              EntityTarget{static_cast<EntityId>(y)}, 1.0f, followId) ==
          ObjectiveInsertResult::kInserted);

  // Turn 1: the one-step follow plan engages (the dim mind CAN plan the
  // open-door hop); isolate the critical turn.
  session.stepTurn();
  session.clearDiagnostics(0);

  // The caller-facing interruption: the plan is set aside, the objective
  // untouched (still active — the row's precondition).
  REQUIRE(session.world()->plans().interruptPlan(
              *session.world(), followId, PlanInterruptReason::kExplicit) ==
          PlanInterruptResult::kInterrupted);

  // The belief moves to c — reachable, two hops from a.
  session.world()->events().publish(ObservationMade{Observation{
      static_cast<EntityId>(x), static_cast<EntityId>(y),
      session.report().roomIds[2], {25.0f, 5.0f}, session.world()->now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});

  // The critical turn: updateActions resolves nothing (the interrupted
  // plan has no current step — no in-flight record can interfere), and
  // the loop's interrupted row replans: the goal grounds at c, the
  // pre-check passes (reachable allowing closed doors — b—c is closed but
  // openable), and the bounded search exhausts at the dim mind's one step
  // — kDepthLimit. failPlan publishes over the interrupted plan.
  session.stepTurn();
  const std::vector<DiagnosticRecord> recs = session.diagnosticsFor(0);
  REQUIRE(recs.size() == 3);
  REQUIRE(recs[0].kind == DiagnosticKind::kPlanFailure);
  REQUIRE(recs[0].agent == x);
  REQUIRE(recs[0].planFailure.has_value());
  REQUIRE(recs[0].planFailure->objective == followId);
  REQUIRE(recs[0].planFailure->reason == PlanFailureReason::kPlannerNoPlan);
  REQUIRE(recs[0].planFailure->noPlan == NoPlanReason::kDepthLimit);
  REQUIRE(recs[0].planFailure->invalidContext == InvalidContextReason{});

  REQUIRE(recs[1].kind == DiagnosticKind::kPlanReconciliation);
  REQUIRE(recs[1].plan.has_value());
  REQUIRE(recs[1].plan->outcome == ReconciliationOutcome::kInterruptedReplan);
  REQUIRE(recs[1].plan->primary == followId);
  // The interrupted row runs no validity check.
  REQUIRE_FALSE(recs[1].plan->validity.has_value());
  REQUIRE(recs[1].plan->replan == PlanReplanResult::kPlannerNoPlan);

  REQUIRE(recs[2].kind == DiagnosticKind::kSelection);
  REQUIRE(recs[2].selection.has_value());
  REQUIRE(recs[2].selection->decision.reason ==
          SelectionReason::kRetainPrimary);
  REQUIRE(recs[1].time == recs[2].time);
}

TEST_CASE("session: planRoutePreview traces the plan's move route",
          "[editor]") {
  DecisionFixture fx;
  SimSession &session = fx.session;
  const CharacterId agent = session.placements()[0].character;

  // The natural plan a → c. The b—c door is closed at compile (the planner
  // adds its explicit opening step); the route traces the doors regardless —
  // a closed door is crossable, and the polyline previews the route, not
  // the door work.
  fx.openAB();
  PlanResult result =
      session.planFor(0, ObjectiveType::kMoveToLocation, RoomTarget{fx.c});
  REQUIRE(result.status == PlanStatus::kSuccess);
  REQUIRE(result.plan.has_value());

  // Agent (5, 5) → a—b door (10, 5) → b—c door (20, 5) → c's centre (25, 5).
  const std::vector<Vec2> route =
      planRoutePreview(*session.world(), session.nav(), *result.plan, agent);
  REQUIRE(route.size() == 4);
  REQUIRE(route[0].x == Approx(5.0f));
  REQUIRE(route[0].y == Approx(5.0f));
  REQUIRE(route[1].x == Approx(10.0f));
  REQUIRE(route[1].y == Approx(5.0f));
  REQUIRE(route[2].x == Approx(20.0f));
  REQUIRE(route[2].y == Approx(5.0f));
  REQUIRE(route[3].x == Approx(25.0f));
  REQUIRE(route[3].y == Approx(5.0f));

  // A plan with no move steps (kStay) draws no route.
  PlanResult stay = session.planFor(0, ObjectiveType::kStay, StayTarget{});
  REQUIRE(stay.status == PlanStatus::kSuccess);
  REQUIRE(planRoutePreview(*session.world(), session.nav(), *stay.plan, agent)
              .empty());

  // No location, no route: an invalid agent answers empty, fail-safe.
  REQUIRE(planRoutePreview(*session.world(), session.nav(), *result.plan,
                           invalidId<CharacterId>())
              .empty());

  // A hand-built two-step chain — c first, then back to b — routes each
  // step from the previous step's destination: (5, 5) → (10, 5) → (20, 5)
  // → the b—c door again (20, 5) → b's centre (15, 5).
  ActionId moveId{};
  for (const PlannedAction &step : result.plan->steps) {
    const ActionDefinition *def = session.world()->actions().get(step.action);
    if (def != nullptr && def->kind == ActionKind::kMove) {
      moveId = step.action;
    }
  }
  REQUIRE(moveId.valid());
  const Plan chained{result.plan->objective,
                     {PlannedAction{moveId, RoomParameter{fx.c}, 0.0f},
                      PlannedAction{moveId, RoomParameter{fx.b}, 0.0f}},
                     0.0f, {}};
  const std::vector<Vec2> chain =
      planRoutePreview(*session.world(), session.nav(), chained, agent);
  REQUIRE(chain.size() == 5);
  REQUIRE(chain[0].x == Approx(5.0f));
  REQUIRE(chain[0].y == Approx(5.0f));
  REQUIRE(chain[1].x == Approx(10.0f));
  REQUIRE(chain[1].y == Approx(5.0f));
  REQUIRE(chain[2].x == Approx(20.0f));
  REQUIRE(chain[2].y == Approx(5.0f));
  REQUIRE(chain[3].x == Approx(20.0f));
  REQUIRE(chain[3].y == Approx(5.0f));
  REQUIRE(chain[4].x == Approx(15.0f));
  REQUIRE(chain[4].y == Approx(5.0f));
}

TEST_CASE("session: issueObjective inserts holdings and records the start",
          "[editor]") {
  DecisionFixture fx;
  SimSession &session = fx.session;

  ObjectiveId id{};
  const ObjectiveDefinition moveDef{ObjectiveType::kMoveToLocation, 0.0f, 0.0f,
                                    ObjectivePersistence::kPersistent};
  REQUIRE(session.issueObjective(0, moveDef, RoomTarget{fx.b}, 0.5f,
                                 id) == ObjectiveInsertResult::kInserted);
  REQUIRE(id.valid());

  const ObjectiveSet *set = session.holdings(0);
  REQUIRE(set != nullptr);
  REQUIRE(set->heldCount() == 1);
  REQUIRE(set->primary.has_value());
  REQUIRE(set->primary->instance.id == id);
  REQUIRE(set->primary->instance.definition.type ==
          ObjectiveType::kMoveToLocation);
  REQUIRE(set->primary->instance.status == ObjectiveStatus::kActive);
  REQUIRE(set->primary->priority == Approx(0.5f));

  // The kind/target pairing is validated fail-closed.
  ObjectiveId mismatched{};
  REQUIRE(session.issueObjective(0, moveDef, EntityTarget{EntityId(999)}, 0.5f,
                                 mismatched) ==
          ObjectiveInsertResult::kTargetKindMismatch);

  // The start is recorded — delivered at the next resolve.
  session.stepPerception();
  REQUIRE(logHasStarted(session, session.placements()[0].character));

  // Slots are fixed: a full set rejects the fourth without evicting.
  ObjectiveId filler{};
  REQUIRE(session.issueObjective(0, moveDef, RoomTarget{fx.c}, 0.1f,
                                 filler) == ObjectiveInsertResult::kInserted);
  REQUIRE(session.issueObjective(0, moveDef, RoomTarget{fx.c}, 0.1f,
                                 filler) == ObjectiveInsertResult::kInserted);
  REQUIRE(session.holdings(0)->heldCount() == 3);
  REQUIRE(session.issueObjective(0, moveDef, RoomTarget{fx.c}, 0.1f,
                                 filler) == ObjectiveInsertResult::kSlotsFull);
  REQUIRE(session.holdings(0)->heldCount() == 3);
}

TEST_CASE("session: the decision chain runs end to end", "[editor]") {
  // Part 1 — per-agent generation commits directly: the pool is the
  // overflow path (kSlotsFull), not the normal one. Two agents who believe
  // each other; generating for x alone commits x's follow candidate (a
  // free set accepts) and leaves y untouched - the per-agent scoping the
  // pipeline's other stages already had.
  {
    SimSession session;
    EditBuffer buffer;
    buffer.addRoom("a", square(0, 0, 10, 10));
    session.apply(buffer);
    REQUIRE(ok(session.placeAgent(0, {3, 5}, "x")));
    REQUIRE(ok(session.placeAgent(0, {7, 5}, "y")));
    // Seed the mutual belief through the shipped path.
    session.stepPerception();

    session.runGeneration(0);

    // x committed a follow objective on y — the rule row's definition,
    // priority and target, source kInternal.
    const ObjectiveSet *held = session.holdings(0);
    REQUIRE(held != nullptr);
    REQUIRE(held->heldCount() == 1);
    REQUIRE(held->primary.has_value());
    REQUIRE(held->primary->instance.definition.type == ObjectiveType::kFollow);
    REQUIRE(held->primary->instance.source == ObjectiveSource::kInternal);
    REQUIRE(held->primary->priority == Approx(0.5f));
    const EntityTarget *followed =
        std::get_if<EntityTarget>(&held->primary->instance.target);
    REQUIRE(followed != nullptr);
    REQUIRE(followed->entity ==
            static_cast<EntityId>(session.placements()[1].character));

    // The pool is the overflow path only: nothing landed there.
    REQUIRE(session.generatedCandidates(0).empty());

    // Per-agent scoping: y's generation never ran - y holds nothing,
    // where a world-wide run would have committed y's follow on x.
    REQUIRE(session.holdings(1) == nullptr);
    REQUIRE(session.generatedCandidates(1).empty());

    // The instance layer published x's start — delivered at the next
    // resolve — and nothing for y.
    session.stepPerception();
    REQUIRE(logHasStarted(session, session.placements()[0].character));
    REQUIRE(!logHasStarted(session, session.placements()[1].character));
  }

  // Part 2 — the staged probe, and a real decision: a held challenger
  // (the secondary) outscores the incumbent (the primary) by the margin
  // and gets promoted. The numbers are the default terms' arithmetic:
  // priority 0.9 vs 0.1 with the commitment standing the other way.
  {
    SimSession session;
    EditBuffer buffer;
    buffer.addRoom("a", square(0, 0, 10, 10));
    buffer.addRoom("b", square(10, 0, 10, 10));
    session.apply(buffer);
    REQUIRE(ok(session.placeAgent(0, {5, 5}, "x")));
    REQUIRE(ok(session.placeAgent(1, {15, 5}, "y")));
    const RoomId b = session.report().roomIds[1];
    const EntityTarget followY{static_cast<EntityId>(
        session.placements()[1].character)};

    // Issue both by hand: the move first (it takes the primary slot).
    ObjectiveId moveId{};
    ObjectiveId followId{};
    const ObjectiveDefinition moveDef{ObjectiveType::kMoveToLocation, 0.0f,
                                      0.0f, ObjectivePersistence::kPersistent};
    const ObjectiveDefinition followDef{ObjectiveType::kFollow, 0.0f, 0.0f,
                                        ObjectivePersistence::kPersistent};
    REQUIRE(session.issueObjective(0, moveDef, RoomTarget{b}, 0.1f,
                                   moveId) == ObjectiveInsertResult::kInserted);
    REQUIRE(session.issueObjective(0, followDef, followY, 0.9f,
                                   followId) == ObjectiveInsertResult::kInserted);

    // Collect: both held, slot order (primary first).
    const ObjectiveCandidateSet set = session.collectCandidates(0);
    REQUIRE(set.held.size() == 2);
    REQUIRE(set.held[0].instance.id == moveId);
    REQUIRE(set.held[0].slot == ObjectiveSlot::kPrimary);
    REQUIRE(set.held[1].instance.id == followId);
    REQUIRE(set.held[1].slot == ObjectiveSlot::kSecondary);
    REQUIRE(set.generated.empty());

    // Score: index-aligned, the secondary's higher priority outweighing
    // the incumbent's commitment standing. (SIM-084: through agent 0's
    // real context - an unauthored Observer with no relationships, so the
    // numbers are the same neutral ones the pure signature answered.)
    const ObjectiveScoreSet scored = session.scoreCandidates(0, set);
    REQUIRE(scored.held.size() == 2);
    REQUIRE(scored.held[1].total > scored.held[0].total);

    // Select: the held challenger wins by the switch margin.
    const SelectionDecision decision = session.selectCandidates(set, scored);
    REQUIRE(decision.reason == SelectionReason::kPromoteHeld);
    REQUIRE(decision.incumbent == moveId);
    REQUIRE(decision.winner == followId);
    REQUIRE(decision.incumbentTotal == Approx(scored.held[0].total));
    REQUIRE(decision.challengerTotal == Approx(scored.held[1].total));

    // Commit: the slot movement (fill or swap — here a swap: the
    // incumbent steps down to secondary, nothing ends) and the record.
    REQUIRE(session.commitDecision(0, decision) ==
            SelectionCommitResult::kCommitted);
    const ObjectiveSet *held = session.holdings(0);
    REQUIRE(held != nullptr);
    REQUIRE(held->heldCount() == 2);
    REQUIRE(held->primary->instance.id == followId);
    REQUIRE(held->primary->slot == ObjectiveSlot::kPrimary);
    session.stepPerception(); // Deliver the decision record.
    bool sawSelected = false;
    for (const TurnEventCollector::Entry &entry : session.turnLog()) {
      if (const ObjectiveSelected *selected =
              std::get_if<ObjectiveSelected>(&entry.event)) {
        sawSelected = selected->objective == followId &&
                    selected->reason == SelectionReason::kPromoteHeld;
      }
    }
    REQUIRE(sawSelected);

    // The full chain lands the same outcome for a fresh agent in one
    // call: nothing held, nothing generated — kNoCandidates.
    REQUIRE(session.runDecisionChain(1).reason ==
            SelectionReason::kNoCandidates);
  }
}

TEST_CASE("session: the decision surface fails safe without world or agent",
          "[editor]") {
  SimSession session;

  // Not compiled: every method answers the underlying API's fail-safe.
  const PlanResult noWorld =
      session.planFor(0, ObjectiveType::kStay, StayTarget{});
  REQUIRE(noWorld.status == PlanStatus::kInvalidContext);
  REQUIRE(noWorld.diagnostics.invalid == InvalidContextReason::kUnknownAgent);
  session.runGeneration(0); // No-op.
  REQUIRE(session.generatedCandidates(0).empty());
  const ObjectiveCandidateSet emptySet = session.collectCandidates(0);
  REQUIRE(emptySet.held.empty());
  REQUIRE(emptySet.generated.empty());
  REQUIRE(session.holdings(0) == nullptr);
  ObjectiveId id{};
  REQUIRE(session.issueObjective(0, ObjectiveDefinition{ObjectiveType::kStay},
                                 StayTarget{}, 0.0f, id) ==
          ObjectiveInsertResult::kInvalidOwner);
  REQUIRE(session.commitDecision(0, SelectionDecision{}) ==
          SelectionCommitResult::kFailed);
  REQUIRE(session.runDecisionChain(0).reason == SelectionReason::kNoCandidates);
  // The staged Score's fail-safe step (SIM-084): without a world the
  // context cannot resolve, and the answer is the fail-closed neutral
  // context itself - bit-identical to the pure score, never a crash and
  // never a dressed-up guess.
  const ObjectiveCandidateSet probeSet = handSet(0.5f);
  REQUIRE(scoreSetsBitEqual(session.scoreCandidates(0, probeSet),
                            scoreObjectiveSet(probeSet)));

  // Compiled, but an out-of-range index answers the same way (the
  // unspawned placement's step lives in the neutral-context case below).
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "x")));

  const PlanResult oob =
      session.planFor(99, ObjectiveType::kStay, StayTarget{});
  REQUIRE(oob.status == PlanStatus::kInvalidContext);
  REQUIRE(oob.diagnostics.invalid == InvalidContextReason::kUnknownAgent);
  REQUIRE(session.generatedCandidates(99).empty());
  REQUIRE(session.collectCandidates(99).held.empty());
  REQUIRE(session.holdings(99) == nullptr);
  REQUIRE(session.issueObjective(99, ObjectiveDefinition{ObjectiveType::kStay},
                                 StayTarget{}, 0.0f, id) ==
          ObjectiveInsertResult::kInvalidOwner);
  REQUIRE(session.commitDecision(99, SelectionDecision{}) ==
          SelectionCommitResult::kFailed);
  REQUIRE(scoreSetsBitEqual(session.scoreCandidates(99, probeSet),
                            scoreObjectiveSet(probeSet)));
}

// ---------------------------------------------------------------------------
// The staged Score's decision context (SIM-084).
// ---------------------------------------------------------------------------

TEST_CASE("session: the staged Score scores through the agent's real state",
          "[editor]") {
  // SIM-084: the staged probe resolves the agent's decision context exactly
  // as the chain tier does, so the factor table shows what the turn's real
  // decision sees. The pins are the acceptance criteria's: fear damps risk
  // against a neutral twin (kFearRiskDamping), authored bravery/
  // leadership/personality modulate their domains, condition strain
  // modulates effort - and every neutral input is x 1.0f exactly, so the
  // factors no domain touches stay bit-identical (the M3 house rule).
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 20, 10));

  // The authored definitions (SIM-074's catalog path), one domain off
  // neutral at a time: bold (bravery 100), timid (bravery 0), leader
  // (leadership 100), dare (risk preference +100), wary (caution +100).
  std::array<AttributeValue, kAttributeCount> attributes{};
  attributes.fill(kNeutralAttributeValue);
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  traits.fill(kNeutralPersonalityTendency);

  std::array<AttributeValue, kAttributeCount> boldAttributes = attributes;
  boldAttributes[static_cast<std::size_t>(AttributeKind::kBravery)] = 100;
  const std::optional<std::size_t> boldDef =
      session.addCharacterDefinition("Bold", boldAttributes, traits);
  REQUIRE(boldDef.has_value());
  std::array<AttributeValue, kAttributeCount> timidAttributes = attributes;
  timidAttributes[static_cast<std::size_t>(AttributeKind::kBravery)] = 0;
  const std::optional<std::size_t> timidDef =
      session.addCharacterDefinition("Timid", timidAttributes, traits);
  REQUIRE(timidDef.has_value());
  std::array<AttributeValue, kAttributeCount> leaderAttributes = attributes;
  leaderAttributes[static_cast<std::size_t>(AttributeKind::kLeadership)] =
      100;
  const std::optional<std::size_t> leaderDef =
      session.addCharacterDefinition("Leader", leaderAttributes, traits);
  REQUIRE(leaderDef.has_value());
  std::array<PersonalityTendency, kPersonalityTraitCount> dareTraits = traits;
  dareTraits[static_cast<std::size_t>(
      PersonalityTraitKind::kRiskPreference)] = 100;
  const std::optional<std::size_t> dareDef =
      session.addCharacterDefinition("Dare", attributes, dareTraits);
  REQUIRE(dareDef.has_value());
  std::array<PersonalityTendency, kPersonalityTraitCount> waryTraits = traits;
  waryTraits[static_cast<std::size_t>(
      PersonalityTraitKind::kCaution)] = 100;
  const std::optional<std::size_t> waryDef =
      session.addCharacterDefinition("Wary", attributes, waryTraits);
  REQUIRE(waryDef.has_value());

  session.apply(buffer);
  // scared (seeded fear 100), calm (the neutral twin), bold, timid, leader,
  // followed (the follow target), dare, wary, tired (seeded fatigue 100),
  // healthy (the condition twin), ltwin (the leadership twin).
  REQUIRE(ok(session.placeAgent(0, {2, 4}, "scared")));
  REQUIRE(ok(session.placeAgent(0, {5, 4}, "calm")));
  REQUIRE(ok(session.placeAgent(0, {8, 4}, "bold", *boldDef)));
  REQUIRE(ok(session.placeAgent(0, {11, 4}, "timid", *timidDef)));
  REQUIRE(ok(session.placeAgent(0, {14, 4}, "leader", *leaderDef)));
  REQUIRE(ok(session.placeAgent(0, {17, 4}, "followed")));
  REQUIRE(ok(session.placeAgent(0, {2, 8}, "dare", *dareDef)));
  REQUIRE(ok(session.placeAgent(0, {5, 8}, "wary", *waryDef)));
  REQUIRE(ok(session.placeAgent(0, {8, 8}, "tired")));
  REQUIRE(ok(session.placeAgent(0, {11, 8}, "healthy")));
  REQUIRE(ok(session.placeAgent(0, {14, 8}, "ltwin")));

  // The seeds (SIM-075's path): scared's fear 100 is fraction 1.0 exactly;
  // tired's fatigue 100 (health 100) is strain 1.0 exactly.
  REQUIRE(ok(session.seedState(0, AgentStateSeed{100, 100, 0})));
  REQUIRE(ok(session.seedState(8, AgentStateSeed{0, 100, 100})));

  // The risk-positive objective the fear/bravery/personality agents share
  // (kInvestigate: risk prior 0.6), the social type the leadership pair
  // shares (kFollow on the same agent), and the condition pair's exerting
  // + non-exerting holdings.
  const ObjectiveDefinition investigateDef{
      ObjectiveType::kInvestigate, 0.0f, 0.5f, ObjectivePersistence::kPersistent};
  const PointTarget somewhere{{1.0f, 1.0f}};
  for (const std::size_t i : {0, 1, 2, 3, 6, 7}) {
    ObjectiveId id{};
    REQUIRE(session.issueObjective(i, investigateDef, somewhere, 0.5f, id) ==
            ObjectiveInsertResult::kInserted);
  }
  const ObjectiveDefinition followDef{ObjectiveType::kFollow, 0.0f, 0.5f,
                                      ObjectivePersistence::kPersistent};
  const EntityTarget followedTarget{
      static_cast<EntityId>(session.placements()[5].character)};
  for (const std::size_t i : {4, 10}) {
    ObjectiveId id{};
    REQUIRE(session.issueObjective(i, followDef, followedTarget, 0.5f, id) ==
            ObjectiveInsertResult::kInserted);
  }
  const ObjectiveDefinition stayDef{ObjectiveType::kStay, 0.0f, 0.5f,
                                    ObjectivePersistence::kPersistent};
  for (const std::size_t i : {8, 9}) {
    ObjectiveId id{};
    REQUIRE(session.issueObjective(i, investigateDef, somewhere, 0.5f, id) ==
            ObjectiveInsertResult::kInserted);
    REQUIRE(session.issueObjective(i, stayDef, StayTarget{}, 0.5f, id) ==
            ObjectiveInsertResult::kInserted);
  }

  const std::size_t riskFactor =
      static_cast<std::size_t>(UtilityFactor::kRisk);
  const std::size_t benefitFactor =
      static_cast<std::size_t>(UtilityFactor::kExpectedBenefit);
  const std::size_t effortFactor =
      static_cast<std::size_t>(UtilityFactor::kTimeEffort);

  const ObjectiveScoreSet scaredScores =
      session.scoreCandidates(0, session.collectCandidates(0));
  const ObjectiveScoreSet calmScores =
      session.scoreCandidates(1, session.collectCandidates(1));

  // (a) Fear damps risk against the neutral twin - pinned exactly: fear 100
  // is fraction 1.0, the damping factor (1 - 1.0 x kFearRiskDamping) is
  // 0.25 exactly, and a multiply by a power of two is exact - the scared
  // agent's risk raw is the calm twin's quarter, bit for bit. Fear touches
  // risk alone: every other factor is bit-identical (both agents are
  // otherwise neutral - Observer definitions, healthy, point target, no
  // relationships).
  REQUIRE(scaredScores.held.size() == 1);
  REQUIRE(calmScores.held.size() == 1);
  REQUIRE(bitsEqual(scaredScores.held[0].factors[riskFactor].raw,
                    calmScores.held[0].factors[riskFactor].raw *
                        (1.0f - 1.0f * kFearRiskDamping)));
  REQUIRE(factorsAgreeExcept(scaredScores.held[0], calmScores.held[0],
                             riskFactor));
  REQUIRE(scaredScores.held[0].total < calmScores.held[0].total);

  // (b) Authored bravery modulates the risk domain (the centred mapping):
  // bravery 100 -> x (1 + kBraveryRiskWeight), bravery 0 -> x (1 -
  // kBraveryRiskWeight), against the same neutral twin. "Bravery damps,
  // never makes immune" (SIM-036): both stay positive.
  const ObjectiveScoreSet boldScores =
      session.scoreCandidates(2, session.collectCandidates(2));
  const ObjectiveScoreSet timidScores =
      session.scoreCandidates(3, session.collectCandidates(3));
  const float braveMod =
      1.0f + (attributeFraction(static_cast<AttributeValue>(100)) - 0.5f) *
                 2.0f * kBraveryRiskWeight;
  const float timidMod =
      1.0f + (attributeFraction(static_cast<AttributeValue>(0)) - 0.5f) *
                 2.0f * kBraveryRiskWeight;
  REQUIRE(bitsEqual(boldScores.held[0].factors[riskFactor].raw,
                    calmScores.held[0].factors[riskFactor].raw * braveMod));
  REQUIRE(bitsEqual(timidScores.held[0].factors[riskFactor].raw,
                    calmScores.held[0].factors[riskFactor].raw * timidMod));
  REQUIRE(boldScores.held[0].factors[riskFactor].raw > 0.0f);
  REQUIRE(timidScores.held[0].factors[riskFactor].raw > 0.0f);
  REQUIRE(factorsAgreeExcept(boldScores.held[0], calmScores.held[0],
                             riskFactor));
  REQUIRE(factorsAgreeExcept(timidScores.held[0], calmScores.held[0],
                             riskFactor));

  // (c) Authored leadership modulates the social benefit domain: the
  // leader and a neutral twin both follow the same agent; only the
  // leader's benefit moves (kLeadershipSocialBenefitWeight, centred).
  const ObjectiveScoreSet leaderScores =
      session.scoreCandidates(4, session.collectCandidates(4));
  const ObjectiveScoreSet ltwinScores =
      session.scoreCandidates(10, session.collectCandidates(10));
  const float leaderMod =
      1.0f + (attributeFraction(static_cast<AttributeValue>(100)) - 0.5f) *
                 2.0f * kLeadershipSocialBenefitWeight;
  REQUIRE(bitsEqual(leaderScores.held[0].factors[benefitFactor].raw,
                    ltwinScores.held[0].factors[benefitFactor].raw *
                        leaderMod));
  REQUIRE(factorsAgreeExcept(leaderScores.held[0], ltwinScores.held[0],
                             benefitFactor));

  // (d) Authored personality modulates the risk domain: a risk-preference
  // +100 character raises it (kRiskPreferenceRiskWeight), a caution +100
  // character lowers it (kCautionRiskWeight) - same twin, same pins.
  const ObjectiveScoreSet dareScores =
      session.scoreCandidates(6, session.collectCandidates(6));
  const ObjectiveScoreSet waryScores =
      session.scoreCandidates(7, session.collectCandidates(7));
  const float dareMod =
      1.0f + tendencyFraction(static_cast<PersonalityTendency>(100)) *
                 kRiskPreferenceRiskWeight;
  const float waryMod =
      1.0f - tendencyFraction(static_cast<PersonalityTendency>(100)) *
                 kCautionRiskWeight;
  REQUIRE(bitsEqual(dareScores.held[0].factors[riskFactor].raw,
                    calmScores.held[0].factors[riskFactor].raw * dareMod));
  REQUIRE(bitsEqual(waryScores.held[0].factors[riskFactor].raw,
                    calmScores.held[0].factors[riskFactor].raw * waryMod));
  REQUIRE(factorsAgreeExcept(dareScores.held[0], calmScores.held[0],
                             riskFactor));
  REQUIRE(factorsAgreeExcept(waryScores.held[0], calmScores.held[0],
                             riskFactor));

  // (e) Condition strain modulates effort - the exerting type only:
  // fatigue 100 (health 100) is strain 1.0, the modulation (1 - 1.0 x
  // kConditionEffortWeight) is 0.25 exactly; the non-exerting type is
  // untouched (bit-identical effort). Slot order: investigate (primary)
  // first, stay (secondary) second.
  const ObjectiveCandidateSet tiredSet = session.collectCandidates(8);
  REQUIRE(tiredSet.held.size() == 2);
  REQUIRE(tiredSet.held[0].instance.definition.type ==
          ObjectiveType::kInvestigate);
  REQUIRE(tiredSet.held[1].instance.definition.type == ObjectiveType::kStay);
  const ObjectiveScoreSet tiredScores = session.scoreCandidates(8, tiredSet);
  const ObjectiveScoreSet healthyScores =
      session.scoreCandidates(9, session.collectCandidates(9));
  REQUIRE(bitsEqual(tiredScores.held[0].factors[effortFactor].raw,
                    healthyScores.held[0].factors[effortFactor].raw *
                        (1.0f - 1.0f * kConditionEffortWeight)));
  REQUIRE(bitsEqual(tiredScores.held[1].factors[effortFactor].raw,
                    healthyScores.held[1].factors[effortFactor].raw));
  REQUIRE(factorsAgreeExcept(tiredScores.held[0], healthyScores.held[0],
                             effortFactor));
  REQUIRE(factorsAgreeExcept(tiredScores.held[1], healthyScores.held[1],
                             effortFactor));
}

TEST_CASE("session: the staged Score's affinity pull moves entity targets "
          "only",
          "[editor]") {
  // SIM-084's per-candidate rule: the relationship toward an EntityTarget's
  // agent modulates that candidate's benefit (the scorer's own public
  // arithmetic), per candidate - not per agent, and not for room/point
  // targets (neutral towardTarget, x 1.0f exactly, bit-identical to the
  // pure score).
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 14, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "holder")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "buddy")));
  REQUIRE(ok(session.placeAgent(0, {11, 5}, "stranger")));

  // The holder's friendship toward buddy: 100 -> the pull is
  // kRelationshipFriendshipWeight exactly (the other four dimensions are
  // neutral: 0 x w is exact, and adding zero terms is exact).
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     100)));

  // The holder holds three: follow->buddy (entity), investigate->point,
  // move->room - a full set, in issue order (primary first).
  const ObjectiveDefinition followDef{ObjectiveType::kFollow, 0.0f, 0.5f,
                                      ObjectivePersistence::kPersistent};
  const ObjectiveDefinition investigateDef{
      ObjectiveType::kInvestigate, 0.0f, 0.5f,
      ObjectivePersistence::kPersistent};
  const ObjectiveDefinition moveDef{ObjectiveType::kMoveToLocation, 0.0f, 0.5f,
                                    ObjectivePersistence::kPersistent};
  ObjectiveId id{};
  REQUIRE(session.issueObjective(
              0, followDef,
              EntityTarget{static_cast<EntityId>(
                  session.placements()[1].character)},
              0.5f, id) == ObjectiveInsertResult::kInserted);
  REQUIRE(session.issueObjective(0, investigateDef, PointTarget{{1.0f, 1.0f}},
                                 0.5f, id) == ObjectiveInsertResult::kInserted);
  REQUIRE(session.issueObjective(
              0, moveDef, RoomTarget{session.report().roomIds[0]}, 0.5f, id) ==
          ObjectiveInsertResult::kInserted);

  const ObjectiveCandidateSet set = session.collectCandidates(0);
  REQUIRE(set.held.size() == 3);
  const ObjectiveScoreSet scores = session.scoreCandidates(0, set);
  const ObjectiveScoreSet pure = scoreObjectiveSet(set);

  // The entity-targeted candidate: the benefit raised by the affinity pull
  // - the scorer's own public arithmetic, bit for bit (friendship 100 is
  // fraction 1.0; the other dimensions contribute exact zeros).
  const std::size_t benefitFactor =
      static_cast<std::size_t>(UtilityFactor::kExpectedBenefit);
  const float expectedPull =
      relationshipDimensionFraction(static_cast<RelationshipValue>(100)) *
      kRelationshipFriendshipWeight;
  REQUIRE(bitsEqual(scores.held[0].factors[benefitFactor].raw,
                    pure.held[0].factors[benefitFactor].raw *
                        (1.0f + expectedPull)));

  // The room- and point-targeted candidates: bit-identical to the pure
  // score - no relationship to consult, neutral towardTarget, x 1.0f
  // exactly. And the entity candidate's other factors: bit-identical too -
  // the pull touches benefit alone.
  REQUIRE(scoresBitEqual(scores.held[1], pure.held[1]));
  REQUIRE(scoresBitEqual(scores.held[2], pure.held[2]));
  REQUIRE(factorsAgreeExcept(scores.held[0], pure.held[0], benefitFactor));

  // Per-candidate, not per-agent: a second holder with no relationship
  // toward the stranger scores the same follow candidate unmodulated -
  // bit-identical to its own pure score.
  REQUIRE(ok(session.placeAgent(0, {3, 2}, "holder2")));
  ObjectiveId id2{};
  REQUIRE(session.issueObjective(
              3, followDef,
              EntityTarget{static_cast<EntityId>(
                  session.placements()[2].character)},
              0.5f, id2) == ObjectiveInsertResult::kInserted);
  const ObjectiveCandidateSet set2 = session.collectCandidates(3);
  REQUIRE(set2.held.size() == 1);
  REQUIRE(scoreSetsBitEqual(session.scoreCandidates(3, set2),
                            scoreObjectiveSet(set2)));
}

TEST_CASE("session: the staged Score is bit-identical to the pure score "
          "under a neutral context",
          "[editor]") {
  // SIM-084's neutral-preservation rule (the M3 house rule): an agent with
  // neutral attributes, fear 0 and a healthy condition scores bit-
  // identically to the pre-fix pure values - every neutral input is
  // x 1.0f exactly at every modulation site, so the fix only bites where
  // authored or injected state exists. The set is a real-path mix (three
  // holdings plus a pooled candidate), so the mirror's order and index
  // alignment are pinned too: held slots first, then generated production
  // order.
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 14, 10));
  buffer.addRoom("b", square(20, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "neutral")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "followed")));
  // The mutual belief is the generation rule's fuel (SIM-020's path).
  session.stepPerception();

  // Three holdings with distinct priorities - the alignment is observable:
  // a swapped order would swap the totals.
  ObjectiveId id{};
  REQUIRE(session.issueObjective(
              0,
              ObjectiveDefinition{ObjectiveType::kStay, 0.0f, 0.5f,
                                  ObjectivePersistence::kPersistent},
              StayTarget{}, 0.9f, id) == ObjectiveInsertResult::kInserted);
  REQUIRE(session.issueObjective(
              0,
              ObjectiveDefinition{ObjectiveType::kInvestigate, 0.0f, 0.5f,
                                  ObjectivePersistence::kPersistent},
              PointTarget{{1.0f, 1.0f}}, 0.1f, id) ==
          ObjectiveInsertResult::kInserted);
  REQUIRE(session.issueObjective(
              0,
              ObjectiveDefinition{ObjectiveType::kMoveToLocation, 0.0f, 0.5f,
                                  ObjectivePersistence::kPersistent},
              RoomTarget{session.report().roomIds[0]}, 0.5f, id) ==
          ObjectiveInsertResult::kInserted);
  // Generation overflows into the pool: the set is full (kSlotsFull), the
  // follow candidate lands in the pool instead of committing (the overflow
  // path the end-to-end case's Part 1 only pinned from the other side).
  session.runGeneration(0);
  const ObjectiveCandidateSet set = session.collectCandidates(0);
  REQUIRE(set.held.size() == 3);
  REQUIRE(set.generated.size() == 1);

  const ObjectiveScoreSet scored = session.scoreCandidates(0, set);
  REQUIRE(scoreSetsBitEqual(scored, scoreObjectiveSet(set)));

  // The fail-safe steps answer the same neutral context: an unspawned
  // placement (the broken-room flag) and a registry-dead character (the
  // stale spawned flag - only an external producer can reach it). The set's
  // stale entity references answer neutral through the fail-closed
  // resolutions - a set collected against an older compile scores safely,
  // never crashes.
  buffer.setRoomVertices(0, bowtie());
  session.apply(buffer);
  REQUIRE_FALSE(session.placements()[0].spawned);
  REQUIRE(scoreSetsBitEqual(session.scoreCandidates(0, set),
                            scoreObjectiveSet(set)));

  buffer.setRoomVertices(0, square(0, 0, 14, 10));
  session.apply(buffer);
  REQUIRE(session.placements()[0].spawned);
  const CharacterId neutral = session.placements()[0].character;
  REQUIRE(ok(session.world()->entities().destroy(neutral)));
  REQUIRE(session.placements()[0].spawned); // The flag is stale by design.
  REQUIRE(scoreSetsBitEqual(session.scoreCandidates(0, set),
                            scoreObjectiveSet(set)));
}

TEST_CASE("session: the staged Score's mirror agrees with the traced chain "
          "bit-for-bit",
          "[editor]") {
  // SIM-084's drift pin (the mirror's key design risk): editor_lib mirrors
  // the chain tier's context resolution over the public API because the
  // chain's resolver is .cpp-local — this test pins the mirror against the
  // chain itself. A richly non-neutral world (seeded fear/health/fatigue,
  // authored attributes + personality, a two-dimension authored
  // relationship, a full held set — stay, point and room targets — plus a
  // pooled generated follow, the set's entity target): the traced chain's
  // own scores and the session's mirror scores must be bit-identical, per
  // candidate, in the mirror's order. If core ever changes the chain's
  // context resolution and the mirror does not follow, this fails — the
  // panel can never silently contradict the world's decision again.
  SimSession session;
  // The authored definition: distinctive attributes + personality. Added
  // before Apply — a definition added after a compile is not in the world
  // yet (placeAgent's contract: Apply & compile first).
  std::array<AttributeValue, kAttributeCount> attributes{};
  attributes.fill(kNeutralAttributeValue);
  attributes[static_cast<std::size_t>(AttributeKind::kBravery)] = 90;
  attributes[static_cast<std::size_t>(AttributeKind::kLeadership)] = 70;
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  traits.fill(kNeutralPersonalityTendency);
  traits[static_cast<std::size_t>(
      PersonalityTraitKind::kRiskPreference)] = 40;
  traits[static_cast<std::size_t>(PersonalityTraitKind::kCaution)] = -30;
  const std::optional<std::size_t> tracedDef =
      session.addCharacterDefinition("Traced", attributes, traits);
  REQUIRE(tracedDef.has_value());
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 14, 10));
  buffer.addRoom("b", square(20, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "holder", *tracedDef)));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "buddy")));
  // Non-neutral on every axis the context resolves: fear 80, health 60
  // (the hurt side of the strain max), fatigue 20.
  REQUIRE(ok(session.seedState(0, AgentStateSeed{80, 60, 20})));
  // A two-dimension relationship: the pull is friendship 0.6 x 0.15 minus
  // hostility 0.1 x 0.4 — neither dimension alone.
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     60)));
  REQUIRE(ok(
      session.setRelationship(0, 1, RelationshipDimension::kHostility, 10)));
  // The belief the generation rule feeds on.
  session.stepPerception();

  // Three holdings with distinct priorities - stay, investigate (point) and
  // move (another room) - so the generation overflows into the pool (the
  // set is full: kSlotsFull). No follow is held, so the remain-with-group
  // rule's candidate is novel (the neutral case's proven overflow shape):
  // the pool carries the set's only entity target, which the per-candidate
  // resolution keys on.
  ObjectiveId id{};
  REQUIRE(session.issueObjective(
              0,
              ObjectiveDefinition{ObjectiveType::kStay, 0.0f, 0.5f,
                                  ObjectivePersistence::kPersistent},
              StayTarget{}, 0.9f, id) == ObjectiveInsertResult::kInserted);
  REQUIRE(session.issueObjective(
              0,
              ObjectiveDefinition{ObjectiveType::kInvestigate, 0.0f, 0.4f,
                                  ObjectivePersistence::kPersistent},
              PointTarget{{1.0f, 1.0f}}, 0.4f, id) ==
          ObjectiveInsertResult::kInserted);
  REQUIRE(session.issueObjective(
              0,
              ObjectiveDefinition{ObjectiveType::kMoveToLocation, 0.0f, 0.6f,
                                  ObjectivePersistence::kPersistent},
              RoomTarget{session.report().roomIds[1]}, 0.6f, id) ==
          ObjectiveInsertResult::kInserted);
  session.runGeneration(0);
  const ObjectiveCandidateSet set = session.collectCandidates(0);
  REQUIRE(set.held.size() == 3);
  REQUIRE(set.generated.size() == 1);

  // The staged probe, through the mirror — captured before the traced run
  // (the chain commits internally; the diagnostics assemble pre-commit).
  const ObjectiveScoreSet mirrored = session.scoreCandidates(0, set);

  // The chain's own traced run over the same world: the sweep ends nothing
  // here (every target valid), so it evaluates the same set.
  const SelectionDiagnostics traced = runDecisionSelectionTraced(
      *session.world(), session.placements()[0].character);
  REQUIRE(traced.collection.sweptInvalid.empty());
  REQUIRE(traced.collection.evaluated.size() ==
          set.held.size() + set.generated.size());
  REQUIRE(traced.scores.size() == traced.collection.evaluated.size());

  // The chain evaluated the staged set, in the mirror's order ...
  std::size_t held = 0;
  std::size_t generated = 0;
  for (const EvaluatedEntry &entry : traced.collection.evaluated) {
    if (!entry.generated) {
      REQUIRE(held < set.held.size());
      REQUIRE(entry.heldId == set.held[held].instance.id);
      REQUIRE(entry.slot == set.held[held].slot);
      ++held;
    } else {
      REQUIRE(generated < set.generated.size());
      REQUIRE(entry.candidate.has_value());
      // The generated candidate is the remain-with-group rule's follow on
      // the believed same-room agent — the entity target the per-candidate
      // resolution keys on.
      const EntityTarget *staged =
          std::get_if<EntityTarget>(&set.generated[generated].target);
      const EntityTarget *chained =
          std::get_if<EntityTarget>(&entry.candidate->target);
      REQUIRE(staged != nullptr);
      REQUIRE(chained != nullptr);
      REQUIRE(staged->entity == chained->entity);
      REQUIRE(entry.candidate->definition.type ==
              set.generated[generated].definition.type);
      ++generated;
    }
  }
  REQUIRE(held == set.held.size());
  REQUIRE(generated == set.generated.size());

  // ... and scored it bit-identically to the mirror: held first, then
  // generated, index-aligned (the SIM-022 mirror contract on both sides).
  std::size_t i = 0;
  for (const UtilityScore &score : mirrored.held) {
    REQUIRE(scoresBitEqual(traced.scores[i], score));
    ++i;
  }
  for (const UtilityScore &score : mirrored.generated) {
    REQUIRE(scoresBitEqual(traced.scores[i], score));
    ++i;
  }
  REQUIRE(i == traced.scores.size());
}

// ---------------------------------------------------------------------------
// Authored character definitions (SIM-074).
// ---------------------------------------------------------------------------

namespace {

/// \brief Distinctive-but-valid test values: attributes in enum order
/// (bravery, intelligence, awareness, strength, agility, stealth,
/// leadership), traits in enum order (risk preference, sociability,
/// caution, emotional stability).
std::array<AttributeValue, kAttributeCount> testAttributes() {
  return {80, 10, 20, 30, 40, 50, 60};
}
std::array<PersonalityTendency, kPersonalityTraitCount> testTraits() {
  return {15, -25, 35, -45};
}

} // namespace

TEST_CASE("definitions: authored definitions validate, store in session order, "
          "and register at apply",
          "[editor]") {
  SimSession session;
  // Authoring works before compiling: definitions are session state.
  const auto guard =
      session.addCharacterDefinition("Guard", testAttributes(), testTraits());
  REQUIRE(guard.has_value());
  REQUIRE(*guard == 0);
  const auto scout =
      session.addCharacterDefinition("Scout", testAttributes(), testTraits());
  REQUIRE(scout.has_value());
  REQUIRE(*scout == 1); // Session order: append order is the index.
  REQUIRE(session.characterDefinitions().size() == 2);

  // Values stored as validated instances, read back through the public API.
  const CharacterDefinitionSpec &spec = session.characterDefinitions()[0];
  REQUIRE(spec.name == "Guard");
  REQUIRE(spec.attributes.get(AttributeKind::kBravery) == 80);
  REQUIRE(spec.attributes.get(AttributeKind::kLeadership) == 60);
  REQUIRE(spec.personality.get(PersonalityTraitKind::kRiskPreference) == 15);
  REQUIRE(spec.personality.get(PersonalityTraitKind::kSociability) == -25);
  REQUIRE_FALSE(spec.deleted);

  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);

  // Placed from the definition, the agent's definition reference resolves
  // through the catalog to the authored properties — the spawn carried the
  // authored kind, not the observer placeholder.
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha", *guard)));
  const AgentPlacement &p = session.placements()[0];
  REQUIRE(p.spawned);
  REQUIRE(p.definition == *guard);
  const CharacterState *cs =
      findCharacter(*session.world(), p.character);
  REQUIRE(cs != nullptr);
  const CharacterDefinition *def =
      session.world()->catalog().get<CharacterDefinition>(cs->definition);
  REQUIRE(def != nullptr);
  REQUIRE(def->name == "Guard");
  REQUIRE(def->properties.attributes.get(AttributeKind::kBravery) == 80);
  REQUIRE(def->properties.attributes.get(AttributeKind::kLeadership) == 60);
  REQUIRE(def->properties.personality.get(PersonalityTraitKind::kCaution) ==
          35);
  // The observer definition is still there, distinct from the authored one.
  REQUIRE(session.observerDefinition().valid());
  REQUIRE(session.observerDefinition() != cs->definition);
}

TEST_CASE("definitions: out-of-range and empty inputs are rejected and leave "
          "nothing",
          "[editor]") {
  SimSession session;
  std::array<AttributeValue, kAttributeCount> attrs = testAttributes();
  std::array<PersonalityTendency, kPersonalityTraitCount> traits =
      testTraits();

  // Attributes: both ends of the range, rejected — never clamped.
  attrs[static_cast<std::size_t>(AttributeKind::kStrength)] = 101;
  REQUIRE_FALSE(
      session.addCharacterDefinition("x", attrs, traits).has_value());
  attrs[static_cast<std::size_t>(AttributeKind::kStrength)] = -1;
  REQUIRE_FALSE(
      session.addCharacterDefinition("x", attrs, traits).has_value());
  attrs[static_cast<std::size_t>(AttributeKind::kStrength)] = 30;

  // Traits: both ends of the bipolar range, rejected.
  traits[static_cast<std::size_t>(PersonalityTraitKind::kCaution)] = 101;
  REQUIRE_FALSE(
      session.addCharacterDefinition("x", attrs, traits).has_value());
  traits[static_cast<std::size_t>(PersonalityTraitKind::kCaution)] = -101;
  REQUIRE_FALSE(
      session.addCharacterDefinition("x", attrs, traits).has_value());
  traits[static_cast<std::size_t>(PersonalityTraitKind::kCaution)] = 35;

  // An empty name rejects too.
  REQUIRE_FALSE(session.addCharacterDefinition("", attrs, traits).has_value());

  // Rejected, never half-stored.
  REQUIRE(session.characterDefinitions().empty());

  // The range endpoints are valid.
  attrs.fill(0);
  traits.fill(-100);
  REQUIRE(
      session.addCharacterDefinition("low", attrs, traits).has_value());
  attrs.fill(100);
  traits.fill(100);
  REQUIRE(
      session.addCharacterDefinition("high", attrs, traits).has_value());
  REQUIRE(session.characterDefinitions().size() == 2);
}

TEST_CASE("definitions: the observer remains the fallback definition",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);

  // The default (no definition argument) places from the observer, exactly
  // as before SIM-074 — the pre-existing call sites are untouched.
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(session.placements()[0].definition == kNoCharacterDefinition);
  const CharacterState *cs =
      findCharacter(*session.world(), session.placements()[0].character);
  REQUIRE(cs != nullptr);
  REQUIRE(cs->definition == session.observerDefinition());
}

TEST_CASE("definitions: edits land at the next compile (the spec holds the "
          "index, not a copy)",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  // Author first, then compile: the definition is in the world from the
  // start (a definition added after the last apply is not placeable until
  // the next compile — pinned by its own case below).
  const auto def =
      session.addCharacterDefinition("Guard", testAttributes(), testTraits());
  REQUIRE(def.has_value());
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha", *def)));
  const CharacterId before = session.placements()[0].character;

  // Edit the definition: new name + new values.
  std::array<AttributeValue, kAttributeCount> attrs = testAttributes();
  attrs.fill(70);
  REQUIRE(session.updateCharacterDefinition(*def, "Warden", attrs,
                                            testTraits()));
  // The current world keeps the old definition until the next apply (the
  // catalog is immutable per world).
  const CharacterState *cs = findCharacter(*session.world(), before);
  REQUIRE(cs != nullptr);
  const CharacterDefinition *old =
      session.world()->catalog().get<CharacterDefinition>(cs->definition);
  REQUIRE(old != nullptr);
  REQUIRE(old->name == "Guard");

  // The recompile re-spawns the agent from the edited definition. (Entity
  // tokens are world-local: a fresh registry may legitimately re-issue the
  // same token value, so the respawn is proven through the definition the
  // new character resolves to, not by token inequality.)
  session.apply(buffer);
  REQUIRE(session.placements().size() == 1);
  const AgentPlacement &p = session.placements()[0];
  REQUIRE(p.spawned);
  REQUIRE(p.definition == *def);
  const CharacterState *cs2 = findCharacter(*session.world(), p.character);
  REQUIRE(cs2 != nullptr);
  const CharacterDefinition *edited =
      session.world()->catalog().get<CharacterDefinition>(cs2->definition);
  REQUIRE(edited != nullptr);
  REQUIRE(edited->name == "Warden");
  REQUIRE(edited->properties.attributes.get(AttributeKind::kBravery) == 70);
  REQUIRE(edited->properties.attributes.get(AttributeKind::kStrength) == 70);
}

TEST_CASE("definitions: update rejects out-of-range and leaves the old "
          "definition untouched",
          "[editor]") {
  SimSession session;
  const auto def =
      session.addCharacterDefinition("Guard", testAttributes(), testTraits());
  REQUIRE(def.has_value());

  std::array<AttributeValue, kAttributeCount> attrs = testAttributes();
  attrs[static_cast<std::size_t>(AttributeKind::kBravery)] = 101;
  REQUIRE_FALSE(session.updateCharacterDefinition(*def, "Guard", attrs,
                                                  testTraits()));
  REQUIRE_FALSE(session.updateCharacterDefinition(*def, "", testAttributes(),
                                                  testTraits()));
  REQUIRE_FALSE(session.updateCharacterDefinition(
      99, "x", testAttributes(), testTraits()));
  // The old definition is untouched.
  REQUIRE(session.characterDefinitions()[0].name == "Guard");
  REQUIRE(session.characterDefinitions()[0].attributes.get(
              AttributeKind::kBravery) == 80);
}

TEST_CASE("definitions: deletion refuses in-use definitions and tombstones "
          "unused ones",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  // Author first, then compile: both definitions are in the world from the
  // start (a definition added after the last apply is not placeable until
  // the next compile — pinned by its own case below).
  const auto guard =
      session.addCharacterDefinition("Guard", testAttributes(), testTraits());
  const auto scout =
      session.addCharacterDefinition("Scout", testAttributes(), testTraits());
  REQUIRE(guard.has_value());
  REQUIRE(scout.has_value());
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha", *guard)));

  // In use: refused, and the definition stays.
  REQUIRE(session.characterDefinitionUseCount(*guard) == 1);
  REQUIRE_FALSE(ok(session.removeCharacterDefinition(*guard)));
  REQUIRE(session.characterDefinitions().size() == 2);
  REQUIRE_FALSE(session.characterDefinitions()[*guard].deleted);

  // Free its agent, then remove: tombstoned — the slot stays (the other
  // definition's index never shifts), and a second removal is refused.
  REQUIRE(ok(session.removeAgent(0)));
  REQUIRE(session.characterDefinitionUseCount(*guard) == 0);
  REQUIRE(ok(session.removeCharacterDefinition(*guard)));
  // Tombstone, not erasure: the slot stays for index stability.
  REQUIRE(session.characterDefinitions().size() == 2);
  REQUIRE(session.characterDefinitions()[*guard].deleted);
  REQUIRE(session.characterDefinitions()[*scout].name == "Scout");
  REQUIRE_FALSE(ok(session.removeCharacterDefinition(*guard)));

  // Placing from a deleted or unknown definition fails; the survivor still
  // spawns, and the recompile keeps it.
  REQUIRE_FALSE(ok(session.placeAgent(0, {5, 5}, "x", *guard)));
  REQUIRE_FALSE(ok(session.placeAgent(0, {5, 5}, "x", 99)));
  REQUIRE(session.placements().empty());
  REQUIRE(ok(session.placeAgent(0, {2, 2}, "beta", *scout)));
  session.apply(buffer);
  REQUIRE(session.placements().size() == 1);
  REQUIRE(session.placements()[0].spawned);
  REQUIRE(session.placements()[0].definition == *scout);
}

TEST_CASE("definitions: a definition added after the last apply is not "
          "placeable until the next compile",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);

  const auto def =
      session.addCharacterDefinition("Guard", testAttributes(), testTraits());
  REQUIRE(def.has_value());
  // The current world's catalog predates the definition: placing from it
  // fails honestly (Apply & compile first), nothing is appended.
  REQUIRE_FALSE(ok(session.placeAgent(0, {5, 5}, "alpha", *def)));
  REQUIRE(session.placements().empty());

  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha", *def)));
  REQUIRE(session.placements()[0].spawned);
}

TEST_CASE("definitions: reset drops the authored definitions (New / Load)",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(session
              .addCharacterDefinition("Guard", testAttributes(), testTraits())
              .has_value());

  session.reset();
  REQUIRE(session.characterDefinitions().empty());
  REQUIRE_FALSE(session.compiled());
  // Authoring works again after the reset.
  REQUIRE(session
              .addCharacterDefinition("Scout", testAttributes(), testTraits())
              .has_value());
  REQUIRE(session.characterDefinitions()[0].name == "Scout");
}
// ---------------------------------------------------------------------------
// Authored starting runtime state (SIM-075): fear/health/fatigue seeds on
// placements — spec state, applied through the controlled write paths only.
// ---------------------------------------------------------------------------

TEST_CASE("session: seedState stores the seed and applies it live",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));

  // A fresh agent carries the fresh-spawn defaults: untroubled fear,
  // uninjured/fresh condition (PsychologyState::calm / PhysicalCondition::
  // healthy, attached at spawn).
  const CharacterId alpha = session.placements()[0].character;
  const PsychologyState *freshPsych =
      findPsychologyState(*session.world(), alpha);
  const PhysicalCondition *freshCondition =
      findPhysicalCondition(*session.world(), alpha);
  REQUIRE(freshPsych != nullptr);
  REQUIRE(freshCondition != nullptr);
  REQUIRE(freshPsych->get(PsychologyDimension::kFear) == 0);
  REQUIRE(freshCondition->get(PhysicalDimension::kHealth) == 100);
  REQUIRE(freshCondition->get(PhysicalDimension::kFatigue) == 0);

  REQUIRE(ok(session.seedState(0, AgentStateSeed{25, 75, 15})));
  REQUIRE(session.placements()[0].seed.fear == 25);
  REQUIRE(session.placements()[0].seed.health == 75);
  REQUIRE(session.placements()[0].seed.fatigue == 15);
  // Applied live, through the controlled paths: readable immediately.
  const PsychologyState *psychology =
      findPsychologyState(*session.world(), alpha);
  const PhysicalCondition *condition =
      findPhysicalCondition(*session.world(), alpha);
  REQUIRE(psychology != nullptr);
  REQUIRE(condition != nullptr);
  REQUIRE(psychology->get(PsychologyDimension::kFear) == 25);
  REQUIRE(condition->get(PhysicalDimension::kHealth) == 75);
  REQUIRE(condition->get(PhysicalDimension::kFatigue) == 15);

  // A seed equal to the live values is an honest no-op: kOk, nothing moves.
  REQUIRE(ok(session.seedState(0, AgentStateSeed{25, 75, 15})));
  REQUIRE(psychology->get(PsychologyDimension::kFear) == 25);
  REQUIRE(condition->get(PhysicalDimension::kHealth) == 75);
}

TEST_CASE("session: seeded state survives a recompile (the fresh-run model)",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(session.seedState(0, AgentStateSeed{25, 75, 15})));

  // A recompile is a fresh run: the world (and with it the agent entity) is
  // rebuilt, and the spec re-seeds — agents return to their seed values
  // like they return to their spec positions.
  session.apply(buffer);
  REQUIRE(session.placements().size() == 1);
  const AgentPlacement &placement = session.placements()[0];
  REQUIRE(placement.spawned);
  const PsychologyState *psychology =
      findPsychologyState(*session.world(), placement.character);
  const PhysicalCondition *condition =
      findPhysicalCondition(*session.world(), placement.character);
  REQUIRE(psychology != nullptr);
  REQUIRE(condition != nullptr);
  REQUIRE(psychology->get(PsychologyDimension::kFear) == 25);
  REQUIRE(condition->get(PhysicalDimension::kHealth) == 75);
  REQUIRE(condition->get(PhysicalDimension::kFatigue) == 15);
}

TEST_CASE("session: seeding publishes delta events with correct before/after",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  const CharacterId alpha = session.placements()[0].character;

  std::vector<PsychologyChanged> psychologyEvents;
  std::vector<PhysicalConditionChanged> conditionEvents;
  session.world()->events().subscribe<PsychologyChanged>(
      [&](const PsychologyChanged &event, WorldState &) {
        psychologyEvents.push_back(event);
      });
  session.world()->events().subscribe<PhysicalConditionChanged>(
      [&](const PhysicalConditionChanged &event, WorldState &) {
        conditionEvents.push_back(event);
      });

  // fear 0 -> 40; health 100 -> 90; fatigue 0 -> 5.
  REQUIRE(ok(session.seedState(0, AgentStateSeed{40, 90, 5})));
  session.stepPerception(); // Resolve the bus: the deltas ride it as designed.

  REQUIRE(psychologyEvents.size() == 1);
  REQUIRE(psychologyEvents[0].agent == alpha);
  REQUIRE(psychologyEvents[0].dimension == PsychologyDimension::kFear);
  REQUIRE(psychologyEvents[0].before == 0);
  REQUIRE(psychologyEvents[0].after == 40);
  REQUIRE(conditionEvents.size() == 2);
  // One event per axis, in the applier's order: health then fatigue.
  REQUIRE(conditionEvents[0].dimension == PhysicalDimension::kHealth);
  REQUIRE(conditionEvents[0].before == 100);
  REQUIRE(conditionEvents[0].after == 90);
  REQUIRE(conditionEvents[1].dimension == PhysicalDimension::kFatigue);
  REQUIRE(conditionEvents[1].before == 0);
  REQUIRE(conditionEvents[1].after == 5);

  // A re-seed to the same values publishes nothing: a zero delta writes
  // nothing at all (a clamped no-op is silent by the same rule).
  REQUIRE(ok(session.seedState(0, AgentStateSeed{40, 90, 5})));
  session.stepPerception();
  REQUIRE(psychologyEvents.size() == 1);
  REQUIRE(conditionEvents.size() == 2);
}

TEST_CASE("session: seedState rejects invalid indices and values, changing nothing",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(session.seedState(0, AgentStateSeed{25, 75, 15})));

  // Out-of-range values reject the whole seed, never clamped: the spec and
  // the live state keep the old values.
  REQUIRE_FALSE(ok(session.seedState(0, AgentStateSeed{101, 75, 15})));
  REQUIRE_FALSE(ok(session.seedState(0, AgentStateSeed{-1, 75, 15})));
  REQUIRE_FALSE(ok(session.seedState(0, AgentStateSeed{25, 101, 15})));
  REQUIRE_FALSE(ok(session.seedState(0, AgentStateSeed{25, 75, -1})));
  REQUIRE(session.placements()[0].seed.fear == 25);
  REQUIRE(session.placements()[0].seed.health == 75);
  REQUIRE(session.placements()[0].seed.fatigue == 15);
  const PsychologyState *psychology =
      findPsychologyState(*session.world(), session.placements()[0].character);
  REQUIRE(psychology != nullptr);
  REQUIRE(psychology->get(PsychologyDimension::kFear) == 25);

  // Out-of-range index: nothing changes.
  REQUIRE_FALSE(ok(session.seedState(1, AgentStateSeed{0, 0, 0})));
  REQUIRE(session.placements().size() == 1);

  // Endpoints are valid (0 and 100 inclusive).
  REQUIRE(ok(session.seedState(0, AgentStateSeed{0, 100, 0})));
  REQUIRE(session.placements()[0].seed.fear == 0);
  REQUIRE(session.placements()[0].seed.health == 100);
  REQUIRE(session.placements()[0].seed.fatigue == 0);
}

TEST_CASE("session: an unspawned placement refuses a seed without world contact",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));

  // Break the room: the rebuild skips it, so the placement can no longer
  // spawn — kept and flagged, like every other broken spec.
  buffer.setRoomVertices(0, bowtie());
  session.apply(buffer);
  REQUIRE_FALSE(session.placements()[0].spawned);

  std::size_t psychologyEvents = 0;
  std::size_t conditionEvents = 0;
  session.world()->events().subscribe<PsychologyChanged>(
      [&](const PsychologyChanged &, WorldState &) { ++psychologyEvents; });
  session.world()->events().subscribe<PhysicalConditionChanged>(
      [&](const PhysicalConditionChanged &, WorldState &) {
        ++conditionEvents;
      });

  // The seed refuses: there is no live character to seed, so nothing is
  // stored and nothing touches the world (the fail-safe convention —
  // rejection leaves the instance exactly as it was).
  REQUIRE_FALSE(ok(session.seedState(0, AgentStateSeed{25, 75, 15})));
  REQUIRE(session.placements()[0].seed.fear == 0);
  REQUIRE(session.placements()[0].seed.health == 100);
  REQUIRE(session.placements()[0].seed.fatigue == 0);
  session.stepPerception(); // Resolve: nothing publishes — the refusal.
  REQUIRE(psychologyEvents == 0);
  REQUIRE(conditionEvents == 0);

  // Fix the room: the recompile respawns the agent — fresh and unseeded
  // (the refused seed was never stored).
  buffer.setRoomVertices(0, square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(session.placements()[0].spawned);
  const PsychologyState *psychology = findPsychologyState(
      *session.world(), session.placements()[0].character);
  const PhysicalCondition *condition = findPhysicalCondition(
      *session.world(), session.placements()[0].character);
  REQUIRE(psychology != nullptr);
  REQUIRE(condition != nullptr);
  REQUIRE(psychology->get(PsychologyDimension::kFear) == 0);
  REQUIRE(condition->get(PhysicalDimension::kHealth) == 100);
  REQUIRE(condition->get(PhysicalDimension::kFatigue) == 0);

  // Now spawned: the seed applies — live, immediately.
  REQUIRE(ok(session.seedState(0, AgentStateSeed{25, 75, 15})));
  REQUIRE(psychology->get(PsychologyDimension::kFear) == 25);
  REQUIRE(condition->get(PhysicalDimension::kHealth) == 75);
  REQUIRE(condition->get(PhysicalDimension::kFatigue) == 15);
}

TEST_CASE("session: same seeds give identical state after N turns",
          "[editor]") {
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));

  // Two fresh sessions, the same buffer, the same seed, the same turns:
  // identical state at the end. The recovery tick (updateFear) runs inside
  // stepTurn, so the seeded fear decays identically in both runs —
  // determinism is the point, not the exact values.
  SimSession first;
  first.apply(buffer);
  REQUIRE(ok(first.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(first.seedState(0, AgentStateSeed{30, 80, 10})));

  SimSession second;
  second.apply(buffer);
  REQUIRE(ok(second.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(second.seedState(0, AgentStateSeed{30, 80, 10})));

  for (int turn = 0; turn < 3; ++turn) {
    first.stepTurn();
    second.stepTurn();
  }

  const PsychologyState *firstPsych =
      findPsychologyState(*first.world(), first.placements()[0].character);
  const PsychologyState *secondPsych =
      findPsychologyState(*second.world(), second.placements()[0].character);
  const PhysicalCondition *firstCondition =
      findPhysicalCondition(*first.world(), first.placements()[0].character);
  const PhysicalCondition *secondCondition =
      findPhysicalCondition(*second.world(), second.placements()[0].character);
  REQUIRE(firstPsych != nullptr);
  REQUIRE(secondPsych != nullptr);
  REQUIRE(firstCondition != nullptr);
  REQUIRE(secondCondition != nullptr);
  REQUIRE(firstPsych->get(PsychologyDimension::kFear) ==
          secondPsych->get(PsychologyDimension::kFear));
  REQUIRE(firstCondition->get(PhysicalDimension::kHealth) ==
          secondCondition->get(PhysicalDimension::kHealth));
  REQUIRE(firstCondition->get(PhysicalDimension::kFatigue) ==
          secondCondition->get(PhysicalDimension::kFatigue));
  // The seed survived the turns: fear decayed from 30 (the recovery tick),
  // health/fatigue held (no actions ran — nothing else writes condition).
  REQUIRE(firstPsych->get(PsychologyDimension::kFear) < 30);
  REQUIRE(firstCondition->get(PhysicalDimension::kHealth) == 80);
  REQUIRE(firstCondition->get(PhysicalDimension::kFatigue) == 10);
}

TEST_CASE("session: a seeded agent returns to its seed after drifting turns",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(session.seedState(0, AgentStateSeed{25, 75, 15})));

  // Drift first: the recovery tick decays fear across turns; health and
  // fatigue hold (no actions run — nothing else writes condition).
  session.stepTurn();
  session.stepTurn();
  const PsychologyState *drifted = findPsychologyState(
      *session.world(), session.placements()[0].character);
  REQUIRE(drifted != nullptr);
  REQUIRE(drifted->get(PsychologyDimension::kFear) < 25);

  // The recompile is a fresh run: the agent RETURNS to its seed values —
  // the fresh-run model's actual claim, pinned with drift in between (a
  // seed-and-immediately-recompile would pass even if re-seeding did
  // nothing).
  session.apply(buffer);
  const PsychologyState *reseeded = findPsychologyState(
      *session.world(), session.placements()[0].character);
  const PhysicalCondition *condition = findPhysicalCondition(
      *session.world(), session.placements()[0].character);
  REQUIRE(reseeded != nullptr);
  REQUIRE(condition != nullptr);
  REQUIRE(reseeded->get(PsychologyDimension::kFear) == 25);
  REQUIRE(condition->get(PhysicalDimension::kHealth) == 75);
  REQUIRE(condition->get(PhysicalDimension::kFatigue) == 15);
}

TEST_CASE("session: the re-seed publishes its deltas on the fresh world's bus",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(session.seedState(0, AgentStateSeed{25, 75, 15})));

  // Recompile: the re-seed publishes during apply — on the fresh world's
  // bus (the old bus and its subscribers died with the old world; the
  // session's own collectors re-subscribe in apply, but they do not watch
  // psychology/condition — that arrives with the M3 inspection work).
  session.apply(buffer);

  // Subscribing before the next resolve still receives the queued events:
  // resolve drains the whole queue to whoever is subscribed at drain time
  // (event-major delivery; the subscriber list is snapshotted at drain
  // start).
  std::vector<PsychologyChanged> psychologyEvents;
  std::vector<PhysicalConditionChanged> conditionEvents;
  session.world()->events().subscribe<PsychologyChanged>(
      [&](const PsychologyChanged &event, WorldState &) {
        psychologyEvents.push_back(event);
      });
  session.world()->events().subscribe<PhysicalConditionChanged>(
      [&](const PhysicalConditionChanged &event, WorldState &) {
        conditionEvents.push_back(event);
      });
  session.stepPerception(); // Resolve: delivers the queued re-seed deltas.

  // The fresh agent spawns calm/healthy, then re-seeds: fear 0 -> 25,
  // health 100 -> 75, fatigue 0 -> 15.
  REQUIRE(psychologyEvents.size() == 1);
  REQUIRE(psychologyEvents[0].dimension == PsychologyDimension::kFear);
  REQUIRE(psychologyEvents[0].before == 0);
  REQUIRE(psychologyEvents[0].after == 25);
  REQUIRE(conditionEvents.size() == 2);
  REQUIRE(conditionEvents[0].dimension == PhysicalDimension::kHealth);
  REQUIRE(conditionEvents[0].before == 100);
  REQUIRE(conditionEvents[0].after == 75);
  REQUIRE(conditionEvents[1].dimension == PhysicalDimension::kFatigue);
  REQUIRE(conditionEvents[1].before == 0);
  REQUIRE(conditionEvents[1].after == 15);
}

// ---------------------------------------------------------------------------
// Authored relationships (SIM-076): directed pair specs between placed
// agents — session state, applied through the module's single write path,
// re-applied at every recompile like seeds.
// ---------------------------------------------------------------------------

TEST_CASE("session: setRelationship stores the pair and applies it live, "
          "asymmetrically",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "beta")));
  const CharacterId alpha = session.placements()[0].character;
  const CharacterId beta = session.placements()[1].character;

  // alpha -> beta: friendship 60, trust 20. beta -> alpha: friendship 90.
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     60)));
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kTrust,
                                     20)));
  REQUIRE(ok(session.setRelationship(1, 0, RelationshipDimension::kFriendship,
                                     90)));

  // Both directions read back correctly through findRelationship — the
  // asymmetry is structural: each direction is the holder's own map, and
  // the write path never touches the target's.
  const Relationship *alphaTowardBeta =
      findRelationship(*session.world(), alpha, beta);
  const Relationship *betaTowardAlpha =
      findRelationship(*session.world(), beta, alpha);
  REQUIRE(alphaTowardBeta != nullptr);
  REQUIRE(betaTowardAlpha != nullptr);
  REQUIRE(alphaTowardBeta->get(RelationshipDimension::kFriendship) == 60);
  REQUIRE(alphaTowardBeta->get(RelationshipDimension::kTrust) == 20);
  // Untouched dimensions of a materialised entry read the neutral 0.
  REQUIRE(alphaTowardBeta->get(RelationshipDimension::kLoyalty) == 0);
  REQUIRE(betaTowardAlpha->get(RelationshipDimension::kFriendship) == 90);
  REQUIRE(betaTowardAlpha->get(RelationshipDimension::kTrust) == 0);

  // The read-back helper answers the same values.
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kFriendship)
              .value_or(-1) == 60);
  // beta's map holds an entry for alpha (materialised by the friendship
  // write): the never-authored trust reads the stored neutral 0 — the
  // write path never touched the target's map, and the entry says so.
  REQUIRE(session.relationshipValue(1, 0, RelationshipDimension::kTrust)
              .value_or(-1) == 0);

  // One spec per (from, to, dimension) triple, in authoring order.
  REQUIRE(session.relationships().size() == 3);
  REQUIRE(session.relationships()[0].fromPlacement == 0);
  REQUIRE(session.relationships()[0].toPlacement == 1);
  REQUIRE(session.relationships()[0].dimension ==
          RelationshipDimension::kFriendship);
  REQUIRE(session.relationships()[0].value == 60);
  REQUIRE(session.relationships()[2].fromPlacement == 1);
  REQUIRE(session.relationships()[2].dimension ==
          RelationshipDimension::kFriendship);
  REQUIRE(session.relationships()[2].value == 90);

  // Upsert: re-authoring the same triple replaces the spec in place — the
  // list never holds two specs for one (from, to, dimension).
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     75)));
  REQUIRE(session.relationships().size() == 3);
  REQUIRE(session.relationships()[0].value == 75);
  REQUIRE(alphaTowardBeta->get(RelationshipDimension::kFriendship) == 75);
}

TEST_CASE("session: an unset pair answers neutral/absent honestly",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "beta")));
  const CharacterId alpha = session.placements()[0].character;
  const CharacterId beta = session.placements()[1].character;

  // A fresh pair is absent: the lazy-entry rule — absence *is* the neutral
  // all-zero Relationship, and the query pair answers nullptr, not a
  // dangling pointer dressed up as data.
  REQUIRE(findRelationship(*session.world(), alpha, beta) == nullptr);
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kFriendship) ==
          std::nullopt);
  // The neutral value itself: every dimension at 0.
  const Relationship neutral = Relationship::neutral();
  for (const RelationshipDimension dimension : kAllRelationshipDimensions) {
    REQUIRE(neutral.get(dimension) == kMinRelationshipValue);
  }

  // Authoring 0 materialises nothing: a zero delta writes nothing, so the
  // pair stays absent even though a spec exists (the spec is the authored
  // intent; absence is the live truth).
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     0)));
  REQUIRE(session.relationships().size() == 1);
  REQUIRE(session.relationships()[0].value == 0);
  REQUIRE(findRelationship(*session.world(), alpha, beta) == nullptr);
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kFriendship) ==
          std::nullopt);

  // Authoring a real value materialises the entry; the untouched dimensions
  // of that entry read the stored neutral 0.
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     30)));
  const Relationship *relationship =
      findRelationship(*session.world(), alpha, beta);
  REQUIRE(relationship != nullptr);
  REQUIRE(relationship->get(RelationshipDimension::kFriendship) == 30);
  REQUIRE(relationship->get(RelationshipDimension::kTrust) == 0);
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kTrust)
              .value_or(-1) == 0);
}

TEST_CASE("session: relationships publish RelationshipChanged deltas",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "beta")));
  const CharacterId alpha = session.placements()[0].character;
  const CharacterId beta = session.placements()[1].character;

  std::vector<RelationshipChanged> events;
  session.world()->events().subscribe<RelationshipChanged>(
      [&](const RelationshipChanged &event, WorldState &) {
        events.push_back(event);
      });

  // The first authoring moves 0 -> 40: one event, holder is the feeler,
  // target the target, before/after straddle the change.
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40)));
  session.stepPerception(); // Resolve the bus: the deltas ride it as designed.
  REQUIRE(events.size() == 1);
  REQUIRE(events[0].holder == alpha);
  REQUIRE(events[0].target == beta);
  REQUIRE(events[0].dimension == RelationshipDimension::kFriendship);
  REQUIRE(events[0].before == 0);
  REQUIRE(events[0].after == 40);

  // Re-authoring the same value publishes nothing: a zero delta writes
  // nothing at all (the event's name is a promise that something changed).
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40)));
  session.stepPerception();
  REQUIRE(events.size() == 1);

  // A change from the live value publishes the straddle: 40 -> 65.
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     65)));
  session.stepPerception();
  REQUIRE(events.size() == 2);
  REQUIRE(events[1].before == 40);
  REQUIRE(events[1].after == 65);
}

TEST_CASE("session: setRelationship rejects invalid inputs, changing nothing",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "beta")));

  std::size_t relationshipEvents = 0;
  session.world()->events().subscribe<RelationshipChanged>(
      [&](const RelationshipChanged &, WorldState &) { ++relationshipEvents; });

  // A valid baseline to protect against clobbering.
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40)));

  // Out-of-range values reject the whole write, never clamped: the spec and
  // the live state keep the old value, and nothing publishes.
  REQUIRE_FALSE(
      ok(session.setRelationship(0, 1, RelationshipDimension::kTrust, 101)));
  REQUIRE_FALSE(
      ok(session.setRelationship(0, 1, RelationshipDimension::kTrust, -1)));
  REQUIRE(session.relationships().size() == 1);
  REQUIRE(session.relationships()[0].value == 40);
  // The entry (materialised by the baseline friendship write) reads the
  // untouched trust as the stored neutral 0 — the rejection added nothing.
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kTrust)
              .value_or(-1) == 0);

  // Out-of-range indices change nothing.
  REQUIRE_FALSE(
      ok(session.setRelationship(5, 1, RelationshipDimension::kTrust, 50)));
  REQUIRE_FALSE(
      ok(session.setRelationship(0, 5, RelationshipDimension::kTrust, 50)));
  REQUIRE(session.relationships().size() == 1);

  // A self-pair is rejected (applyRelationshipDelta rejects it too): the
  // spec list never holds an entry that could never apply.
  REQUIRE_FALSE(
      ok(session.setRelationship(0, 0, RelationshipDimension::kTrust, 50)));
  REQUIRE(session.relationships().size() == 1);

  // The sentinel dimension is never a real dimension.
  REQUIRE_FALSE(ok(session.setRelationship(
      0, 1, static_cast<RelationshipDimension>(kRelationshipDimensionCount),
      50)));
  REQUIRE(session.relationships().size() == 1);

  session.stepPerception(); // Resolve: the rejections published nothing.
  REQUIRE(relationshipEvents == 1); // Only the baseline authoring.

  // Endpoints are valid (0 and 100 inclusive).
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kTrust,
                                     100)));
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kTrust)
              .value_or(-1) == 100);
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kTrust, 0)));
  // 100 -> 0 is a real move (the entry exists, the value lands on the
  // floor): the read-back answers the stored 0, and the spec stores the
  // authored 0 — both honest.
  REQUIRE(session.relationships().size() == 2);
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kTrust)
              .value_or(-1) == 0);
}

TEST_CASE("session: a dead entity refuses a seed and a relationship without "
          "world contact",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "beta")));
  const CharacterId alpha = session.placements()[0].character;

  // The token sentinel is not registry liveness: destroying alpha's entity
  // directly (the session's own removal path drops the spec in the same
  // call, so only an external producer can reach this state) leaves a
  // spawned flag with a dead token. The write paths reject dead entities —
  // the session must refuse too, so "stored and applied" never becomes
  // "stored, apply silently failed".
  REQUIRE(ok(session.world()->entities().destroy(alpha)));
  REQUIRE(session.placements()[0].spawned); // The flag is stale by design.

  REQUIRE_FALSE(ok(session.seedState(0, AgentStateSeed{25, 75, 15})));
  REQUIRE(session.placements()[0].seed.fear == 0);
  REQUIRE(session.placements()[0].seed.health == 100);
  REQUIRE(session.placements()[0].seed.fatigue == 0);

  REQUIRE_FALSE(
      ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                 40)));
  REQUIRE_FALSE( // The dead endpoint poisons both directions.
      ok(session.setRelationship(1, 0, RelationshipDimension::kFriendship,
                                 40)));
  REQUIRE(session.relationships().empty());
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kFriendship) ==
          std::nullopt);
}

TEST_CASE("session: an unspawned endpoint refuses a relationship without "
          "world contact",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(1, {15, 5}, "beta")));

  // A valid pair first — the baseline the refusal must not clobber.
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40)));

  // Break beta's room: the rebuild skips it, so beta can no longer spawn —
  // kept and flagged, like every other broken spec. alpha stays spawned:
  // one unspawned endpoint is enough to refuse (both endpoints are required).
  buffer.setRoomVertices(1, bowtie());
  session.apply(buffer);
  REQUIRE(session.placements()[0].spawned);
  REQUIRE_FALSE(session.placements()[1].spawned);

  std::size_t relationshipEvents = 0;
  session.world()->events().subscribe<RelationshipChanged>(
      [&](const RelationshipChanged &, WorldState &) { ++relationshipEvents; });

  // The write refuses: there is no live pair to write to, so nothing is
  // stored and nothing touches the world (the fail-safe convention).
  REQUIRE_FALSE(
      ok(session.setRelationship(0, 1, RelationshipDimension::kTrust, 50)));
  REQUIRE(session.relationships().size() == 1); // The baseline, untouched.
  REQUIRE(session.relationships()[0].value == 40);
  session.stepPerception(); // Resolve: nothing publishes — the refusal.
  REQUIRE(relationshipEvents == 0);

  // Fix the room: the recompile respawns both — and re-applies the pair
  // that survived (specs survive recompiles; the re-apply skips unspawned
  // endpoints and resumes once they spawn again).
  buffer.setRoomVertices(1, square(10, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(session.placements()[0].spawned);
  REQUIRE(session.placements()[1].spawned);
  const Relationship *relationship = findRelationship(
      *session.world(), session.placements()[0].character,
      session.placements()[1].character);
  REQUIRE(relationship != nullptr);
  REQUIRE(relationship->get(RelationshipDimension::kFriendship) == 40);

  // Now both spawned: the authoring applies — live, immediately.
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kTrust,
                                     50)));
  REQUIRE(relationship->get(RelationshipDimension::kTrust) == 50);
}

TEST_CASE("session: authored relationships survive a recompile "
          "(the fresh-run model)",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "beta")));
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40)));
  REQUIRE(ok(session.setRelationship(1, 0, RelationshipDimension::kTrust,
                                     15)));

  // Drift first, through the module's write path (a producer's footprint):
  // alpha's friendship toward beta falls to 0.
  REQUIRE(ok(applyRelationshipDelta(*session.world(),
                                    session.placements()[0].character,
                                    session.placements()[1].character,
                                    RelationshipDimension::kFriendship, -40)));
  const Relationship *drifted =
      findRelationship(*session.world(), session.placements()[0].character,
                       session.placements()[1].character);
  REQUIRE(drifted != nullptr);
  REQUIRE(drifted->get(RelationshipDimension::kFriendship) == 0);

  // The recompile is a fresh run: the world (and with it the agent entities)
  // is rebuilt, and the specs re-apply — the pairs return to their authored
  // values like the agents return to their spec positions (a
  // set-and-immediately-recompile would pass even if re-applying did
  // nothing; the drift in between is the point).
  session.apply(buffer);
  REQUIRE(session.relationships().size() == 2); // Specs survive, unchanged.
  REQUIRE(session.relationships()[0].value == 40);
  REQUIRE(session.relationships()[1].value == 15);
  const Relationship *reapplied = findRelationship(
      *session.world(), session.placements()[0].character,
      session.placements()[1].character);
  const Relationship *reverse = findRelationship(
      *session.world(), session.placements()[1].character,
      session.placements()[0].character);
  REQUIRE(reapplied != nullptr);
  REQUIRE(reverse != nullptr);
  REQUIRE(reapplied->get(RelationshipDimension::kFriendship) == 40);
  REQUIRE(reverse->get(RelationshipDimension::kTrust) == 15);
}

TEST_CASE("session: the re-apply publishes its deltas on the fresh world's "
          "bus",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "beta")));
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40)));
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kHostility,
                                     10)));

  // Recompile: the re-apply publishes during apply — on the fresh world's
  // bus (the old bus and its subscribers died with the old world).
  session.apply(buffer);

  // Subscribing before the next resolve still receives the queued events:
  // resolve drains the whole queue to whoever is subscribed at drain time.
  std::vector<RelationshipChanged> events;
  session.world()->events().subscribe<RelationshipChanged>(
      [&](const RelationshipChanged &event, WorldState &) {
        events.push_back(event);
      });
  session.stepPerception(); // Resolve: delivers the queued re-apply deltas.

  // Both specs re-applied, in authoring order, from the neutral absence.
  REQUIRE(events.size() == 2);
  REQUIRE(events[0].dimension == RelationshipDimension::kFriendship);
  REQUIRE(events[0].before == 0);
  REQUIRE(events[0].after == 40);
  REQUIRE(events[1].dimension == RelationshipDimension::kHostility);
  REQUIRE(events[1].before == 0);
  REQUIRE(events[1].after == 10);
  REQUIRE(events[0].holder == session.placements()[0].character);
  REQUIRE(events[0].target == session.placements()[1].character);
}

TEST_CASE("session: removing one side leaves the survivor's map clean",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "beta")));
  const CharacterId alpha = session.placements()[0].character;
  const CharacterId beta = session.placements()[1].character;

  // Both directions authored: alpha's map holds an entry for beta.
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40)));
  REQUIRE(ok(session.setRelationship(1, 0, RelationshipDimension::kTrust,
                                     15)));
  REQUIRE(findRelationshipMap(*session.world(), alpha) != nullptr);
  REQUIRE(findRelationshipMap(*session.world(), alpha)
              ->outgoing.count(beta) == 1);

  // Remove beta: the entity is destroyed immediately, but the cleanup
  // handler (installRelationships) runs in the next resolve — the
  // eventual-consistency semantics the knowledge view already shows.
  REQUIRE(ok(session.removeAgent(1)));
  // Until the resolve, the survivor's map still holds the stale entry —
  // but the query stays honest: findRelationship's target-liveness
  // re-check answers null for it.
  REQUIRE(findRelationship(*session.world(), alpha, beta) == nullptr);
  REQUIRE(findRelationshipMap(*session.world(), alpha)
              ->outgoing.count(beta) == 1);
  // And the pair specs dropped: the keep-and-flag rule's "drop" arm,
  // mirrored library-side (a pair needs both sides).
  REQUIRE(session.relationships().empty());

  // The resolve runs the cleanup handler: the survivor's map is clean.
  session.stepPerception();
  REQUIRE(findRelationshipMap(*session.world(), alpha)
              ->outgoing.count(beta) == 0);
  REQUIRE(findRelationship(*session.world(), alpha, beta) == nullptr);
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kFriendship) ==
          std::nullopt);
}

TEST_CASE("session: relationship specs re-index when a placement is removed",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {2, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "beta")));
  REQUIRE(ok(session.placeAgent(0, {8, 5}, "gamma")));
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40))); // alpha -> beta
  REQUIRE(ok(session.setRelationship(1, 2, RelationshipDimension::kTrust,
                                     30))); // beta -> gamma
  REQUIRE(ok(session.setRelationship(2, 0, RelationshipDimension::kLoyalty,
                                     20))); // gamma -> alpha

  // Remove alpha (index 0): the pairs touching it drop; beta -> gamma's
  // indices decrement (1 -> 0, 2 -> 1).
  REQUIRE(ok(session.removeAgent(0)));
  REQUIRE(session.relationships().size() == 1);
  REQUIRE(session.relationships()[0].fromPlacement == 0);
  REQUIRE(session.relationships()[0].toPlacement == 1);
  REQUIRE(session.relationships()[0].dimension ==
          RelationshipDimension::kTrust);
  REQUIRE(session.relationships()[0].value == 30);

  // The read-back follows the re-index: beta now feels toward gamma at
  // index (0, 1) — the live world agrees.
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kTrust)
              .value_or(-1) == 30);
  // The entry (materialised by the trust write) reads the untouched
  // friendship as the stored neutral 0; the dropped alpha -> beta pair is
  // gone from the specs and from the live world alike.
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kFriendship)
              .value_or(-1) == 0);
  const Relationship *betaTowardGamma = findRelationship(
      *session.world(), session.placements()[0].character,
      session.placements()[1].character);
  REQUIRE(betaTowardGamma != nullptr);
  REQUIRE(betaTowardGamma->get(RelationshipDimension::kTrust) == 30);

  // The recompile re-applies the re-indexed spec — the fresh-run model on
  // top of the re-index.
  session.apply(buffer);
  REQUIRE(session.relationships().size() == 1);
  const Relationship *reapplied = findRelationship(
      *session.world(), session.placements()[0].character,
      session.placements()[1].character);
  REQUIRE(reapplied != nullptr);
  REQUIRE(reapplied->get(RelationshipDimension::kTrust) == 30);
}

TEST_CASE("session: relationship specs re-index when a room is removed",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));  // room a
  REQUIRE(ok(session.placeAgent(1, {15, 5}, "beta")));  // room b
  REQUIRE(ok(session.placeAgent(1, {18, 5}, "gamma"))); // room b
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                     40))); // alpha -> beta
  REQUIRE(ok(session.setRelationship(1, 2, RelationshipDimension::kLoyalty,
                                     20))); // beta -> gamma
  REQUIRE(ok(session.setRelationship(2, 0, RelationshipDimension::kHostility,
                                     10))); // gamma -> alpha

  // Remove room a: alpha drops with it; beta and gamma stay (rooms
  // decrement 1 -> 0, placement indices 1 -> 0 and 2 -> 1). The specs
  // re-index exactly like the placements.
  buffer.removeRoom(0);
  session.onRoomRemoved(0);
  REQUIRE(session.placements().size() == 2);
  REQUIRE(session.placements()[0].label == "beta");
  REQUIRE(session.placements()[1].label == "gamma");
  REQUIRE(session.relationships().size() == 1);
  REQUIRE(session.relationships()[0].fromPlacement == 0); // beta
  REQUIRE(session.relationships()[0].toPlacement == 1);   // gamma
  REQUIRE(session.relationships()[0].dimension ==
          RelationshipDimension::kLoyalty);
  REQUIRE(session.relationships()[0].value == 20);
  REQUIRE(session.relationshipValue(0, 1, RelationshipDimension::kLoyalty)
              .value_or(-1) == 20);

  // The recompile re-applies the re-indexed spec.
  session.apply(buffer);
  REQUIRE(session.placements()[0].spawned);
  REQUIRE(session.placements()[1].spawned);
  const Relationship *reapplied = findRelationship(
      *session.world(), session.placements()[0].character,
      session.placements()[1].character);
  REQUIRE(reapplied != nullptr);
  REQUIRE(reapplied->get(RelationshipDimension::kLoyalty) == 20);
}

TEST_CASE("session: relationship specs survive an empty room removal and "
          "drop with the last room",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(1, {15, 5}, "beta"))); // room b only
  REQUIRE(ok(session.placeAgent(1, {18, 5}, "gamma"))); // room b only
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kTrust,
                                     30)));

  // Remove room a — it holds no placements: the identity remap leaves the
  // specs untouched, and the survivors' room indices decrement (the
  // placements' own rule).
  buffer.removeRoom(0);
  session.onRoomRemoved(0);
  REQUIRE(session.placements().size() == 2);
  REQUIRE(session.placements()[0].label == "beta");
  REQUIRE(session.placements()[0].bufferRoom == 0);
  REQUIRE(session.relationships().size() == 1);
  REQUIRE(session.relationships()[0].fromPlacement == 0);
  REQUIRE(session.relationships()[0].toPlacement == 1);
  REQUIRE(session.relationships()[0].value == 30);

  // Remove the last room: every placement and every spec drops.
  buffer.removeRoom(0);
  session.onRoomRemoved(0);
  REQUIRE(session.placements().empty());
  REQUIRE(session.relationships().empty());
}

// ---------------------------------------------------------------------------
// M3 state reads and turn-log events (SIM-077). The read helpers answer the
// M3 dynamics the turn now makes visible — fear recovery and spread,
// condition deltas, relationship movement — and the turn log carries the
// three M3 event types. Everything here is public API; no dependency on
// SIM-075's authoring surface beyond the session's own seed write path.
// ---------------------------------------------------------------------------

TEST_CASE("session: the M3 read helpers answer fail-safe without world or "
          "agent",
          "[editor]") {
  SimSession session;
  // No world: every read answers the honest fail-safe.
  REQUIRE_FALSE(session.agentPsychology(0).has_value());
  REQUIRE_FALSE(session.agentCondition(0).has_value());
  REQUIRE(session.agentRelationships(0).empty());
  REQUIRE_FALSE(session.agentAuthoredProperties(0).has_value());
  REQUIRE_FALSE(session.agentEffectivePerceptionRange(0).has_value());

  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {8, 5}, "beta")));

  // Out-of-range index: the same honest answer.
  REQUIRE_FALSE(session.agentPsychology(2).has_value());
  REQUIRE_FALSE(session.agentCondition(2).has_value());
  REQUIRE(session.agentRelationships(2).empty());
  REQUIRE_FALSE(session.agentAuthoredProperties(2).has_value());
  REQUIRE_FALSE(session.agentEffectivePerceptionRange(2).has_value());

  // Unspawned placement (the broken-room flag): same.
  buffer.setRoomVertices(0, bowtie());
  session.apply(buffer);
  REQUIRE_FALSE(session.placements()[0].spawned);
  REQUIRE_FALSE(session.placements()[1].spawned);
  REQUIRE_FALSE(session.agentPsychology(0).has_value());
  REQUIRE_FALSE(session.agentCondition(0).has_value());
  REQUIRE(session.agentRelationships(0).empty());
  REQUIRE_FALSE(session.agentAuthoredProperties(0).has_value());
  REQUIRE_FALSE(session.agentEffectivePerceptionRange(0).has_value());

  // A registry-dead character (the stale spawned flag — only an external
  // producer can reach this state): the reads refuse world contact too.
  buffer.setRoomVertices(0, square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(session.placements()[0].spawned);
  REQUIRE(session.placements()[1].spawned);
  const CharacterId alpha = session.placements()[0].character;
  REQUIRE(ok(session.world()->entities().destroy(alpha)));
  REQUIRE(session.placements()[0].spawned); // The flag is stale by design.
  REQUIRE_FALSE(session.agentPsychology(0).has_value());
  REQUIRE_FALSE(session.agentCondition(0).has_value());
  REQUIRE(session.agentRelationships(0).empty());
  REQUIRE_FALSE(session.agentAuthoredProperties(0).has_value());
  REQUIRE_FALSE(session.agentEffectivePerceptionRange(0).has_value());
  // The survivor still reads — but the dead target answers no entry.
  REQUIRE(session.agentRelationships(1).empty());
}

TEST_CASE("session: the M3 read helpers answer the live state", "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 12, 12));

  // An authored definition with distinct values, so the definition-chain
  // readout can be pinned end to end (SIM-074's catalog path).
  std::array<AttributeValue, kAttributeCount> attributes{};
  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    attributes[i] = static_cast<AttributeValue>(5 + 5 * i);
  }
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  for (std::size_t i = 0; i < kPersonalityTraitCount; ++i) {
    traits[i] = static_cast<PersonalityTendency>(10 + 5 * i);
  }
  const std::optional<std::size_t> guard =
      session.addCharacterDefinition("Guard", attributes, traits);
  REQUIRE(guard.has_value());

  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {4, 4}, "guard", *guard)));
  REQUIRE(ok(session.placeAgent(0, {8, 4}, "observer-bot")));
  REQUIRE(ok(session.seedState(0, AgentStateSeed{40, 90, 5})));
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kTrust,
                                      30)));

  // Psychology: the seeded fear and its fraction.
  const std::optional<AgentPsychologyReadout> psychology =
      session.agentPsychology(0);
  REQUIRE(psychology.has_value());
  REQUIRE(psychology->fear == 40);
  REQUIRE(psychology->fearFraction == Approx(0.4f));

  // Condition: the seeded health and fatigue.
  const std::optional<AgentConditionReadout> condition =
      session.agentCondition(0);
  REQUIRE(condition.has_value());
  REQUIRE(condition->health == 90);
  REQUIRE(condition->fatigue == 5);

  // Relationships: one entry per other placement, in placement order.
  // The materialised pair answers its stored values (trust 30; the
  // untouched dimensions of a materialised entry read stored neutral 0 —
  // the lazy-entry rule's other face).
  const std::vector<AgentRelationshipReadout> forward =
      session.agentRelationships(0);
  REQUIRE(forward.size() == 1);
  REQUIRE(forward[0].targetPlacement == 1);
  REQUIRE(forward[0].target == session.placements()[1].character);
  for (std::size_t dimension = 0; dimension < kRelationshipDimensionCount;
       ++dimension) {
    const RelationshipValue expected =
        dimension == static_cast<std::size_t>(RelationshipDimension::kTrust)
            ? 30
            : 0;
    REQUIRE(forward[0].values[dimension] == expected);
  }
  // The reverse direction is absent — asymmetric by construction — and
  // answers neutral (the all-zero fill), never the forward pair's values.
  const std::vector<AgentRelationshipReadout> reverse =
      session.agentRelationships(1);
  REQUIRE(reverse.size() == 1);
  REQUIRE(reverse[0].targetPlacement == 0);
  REQUIRE(reverse[0].target == session.placements()[0].character);
  for (const RelationshipValue value : reverse[0].values) {
    REQUIRE(value == 0);
  }

  // Authored properties: the authored definition answers its own content.
  const std::optional<AgentAuthoredReadout> authored =
      session.agentAuthoredProperties(0);
  REQUIRE(authored.has_value());
  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    REQUIRE(authored->attributes[i] == attributes[i]);
  }
  for (std::size_t i = 0; i < kPersonalityTraitCount; ++i) {
    REQUIRE(authored->personality[i] == traits[i]);
  }
  // The Observer agent (no authored definition) answers the neutral
  // properties — until SIM-074's authoring gives it a definition.
  const std::optional<AgentAuthoredReadout> observer =
      session.agentAuthoredProperties(1);
  REQUIRE(observer.has_value());
  for (const AttributeValue value : observer->attributes) {
    REQUIRE(value == kNeutralAttributeValue);
  }
  for (const PersonalityTendency tendency : observer->personality) {
    REQUIRE(tendency == 0);
  }
}

TEST_CASE("session: seeded fear recovers across a turn, announced in the "
          "turn log",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "alpha")));
  const CharacterId alpha = session.placements()[0].character;
  REQUIRE(ok(session.seedState(0, AgentStateSeed{60, 100, 0})));

  session.stepTurn(); // updateFear runs every turn (system 6).

  // The read helper tracks the dynamics: fear recovered (the rule's pinned
  // range is [3, 11] per turn — the assertion stays inside it), and the
  // fraction agrees with the value.
  const std::optional<AgentPsychologyReadout> psychology =
      session.agentPsychology(0);
  REQUIRE(psychology.has_value());
  REQUIRE(psychology->fear < 60);
  REQUIRE(psychology->fear >= 60 - 11);
  REQUIRE(psychology->fearFraction == Approx(psychology->fear / 100.0f));

  // The log carries both psychology deltas with correct before/after: the
  // seed's (queued at seedState, resolved by the turn) and the recovery's.
  bool sawSeed = false;
  bool sawRecovery = false;
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    if (const PsychologyChanged *e =
            std::get_if<PsychologyChanged>(&entry.event)) {
      if (e->agent != alpha ||
          e->dimension != PsychologyDimension::kFear) {
        continue;
      }
      if (e->before == 0 && e->after == 60) {
        sawSeed = true;
      }
      if (e->before == 60 && e->after == psychology->fear) {
        sawRecovery = true;
      }
    }
  }
  REQUIRE(sawSeed);
  REQUIRE(sawRecovery);

  // The acceptance pin: a fully walked turn is bit-identical to a stepped
  // one — here over the M3 log family the walk delivers.
  SimSession walked;
  walked.apply(buffer);
  REQUIRE(ok(walked.placeAgent(0, {5, 5}, "alpha")));
  REQUIRE(ok(walked.seedState(0, AgentStateSeed{60, 100, 0})));
  REQUIRE(walked.runNextSubstep() == Status::kOk); // starts turn 1, phase 1.
  while (walked.walkActive()) {
    REQUIRE(walked.runNextSubstep() == Status::kOk);
  }
  REQUIRE(walked.walkComplete());
  REQUIRE(m3LogDump(walked) == m3LogDump(session));
  REQUIRE_FALSE(m3LogDump(session).empty());
}

TEST_CASE("session: group fear spreads within a room, announced in the turn "
          "log",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  // One metre apart — well within the 5 m influence radius, same room.
  REQUIRE(ok(session.placeAgent(0, {4, 4}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {5, 4}, "beta")));
  const CharacterId beta = session.placements()[1].character;
  // Alpha scared: fear 100 seeds; the turn's recovery leaves it at 94
  // before the group system (system 7) reads the frozen snapshot.
  REQUIRE(ok(session.seedState(0, AgentStateSeed{100, 100, 0})));

  session.stepTurn();

  // Beta (calm) accumulated fear from alpha: a PsychologyChanged on beta
  // published by the turn, and the read helper agrees.
  bool sawSpread = false;
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    if (const PsychologyChanged *e =
            std::get_if<PsychologyChanged>(&entry.event)) {
      if (e->agent == beta && e->dimension == PsychologyDimension::kFear &&
          e->before == 0 && e->after > 0) {
        sawSpread = true;
      }
    }
  }
  REQUIRE(sawSpread);
  const std::optional<AgentPsychologyReadout> betaPsychology =
      session.agentPsychology(1);
  REQUIRE(betaPsychology.has_value());
  REQUIRE(betaPsychology->fear > 0);
}

TEST_CASE("session: M3 delta writes publish into the turn log with correct "
          "before/after",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {4, 4}, "alpha")));
  REQUIRE(ok(session.placeAgent(0, {7, 4}, "beta")));
  const CharacterId alpha = session.placements()[0].character;
  const CharacterId beta = session.placements()[1].character;

  // The seed's and the pair's deltas queue; the probe's resolve delivers
  // them into the log (which it fills without clearing). No turn is
  // stepped here, so no M3 system can run between the writes and the
  // probe's resolve — the log holds exactly these deltas.
  REQUIRE(ok(session.seedState(0, AgentStateSeed{40, 90, 5})));
  REQUIRE(ok(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                      25)));
  session.stepPerception();

  std::size_t m3Entries = 0;
  bool sawFear = false;
  bool sawHealth = false;
  bool sawFatigue = false;
  bool sawFriendship = false;
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    if (const PsychologyChanged *e =
            std::get_if<PsychologyChanged>(&entry.event)) {
      ++m3Entries;
      sawFear = e->agent == alpha &&
                e->dimension == PsychologyDimension::kFear &&
                e->before == 0 && e->after == 40;
    } else if (const PhysicalConditionChanged *e =
                   std::get_if<PhysicalConditionChanged>(&entry.event)) {
      ++m3Entries;
      if (e->agent != alpha) {
        continue;
      }
      if (e->dimension == PhysicalDimension::kHealth) {
        sawHealth = e->before == 100 && e->after == 90;
      }
      if (e->dimension == PhysicalDimension::kFatigue) {
        sawFatigue = e->before == 0 && e->after == 5;
      }
    } else if (const RelationshipChanged *e =
                   std::get_if<RelationshipChanged>(&entry.event)) {
      ++m3Entries;
      sawFriendship =
          e->holder == alpha && e->target == beta &&
          e->dimension == RelationshipDimension::kFriendship &&
          e->before == 0 && e->after == 25;
    }
  }
  // Exactly the four authored deltas — nothing else publishes here.
  REQUIRE(m3Entries == 4);
  REQUIRE(sawFear);
  REQUIRE(sawHealth);
  REQUIRE(sawFatigue);
  REQUIRE(sawFriendship);
}

TEST_CASE("session: the turn collector carries the action-execution family",
          "[editor]") {
  // The play window's action log reads the executor's own lifecycle —
  // ActionStarted / ActionCompleted / ActionInterrupted / ActionFailed —
  // so the collector subscribes them (the catalogue's rule: whatever the
  // editor does, the log says so). The payloads are stored by value and
  // the id is never resolved here, so the test publishes the four types
  // straight onto the bus and checks the delivery round-trips intact.
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "x")));
  const CharacterId actor = session.placements()[0].character;

  ActionId actionId{};
  REQUIRE(ok(session.world()
                 ->actions()
                 .add(ActionDefinition{ActionKind::kOpenDoor}, actionId)));

  session.world()->events().publish(ActionStarted{actionId, actor});
  session.world()->events().publish(ActionCompleted{actionId, actor});
  session.world()->events().publish(
      ActionInterrupted{actionId, actor, ActionInterruptReason::kExplicit});
  session.world()->events().publish(
      ActionFailed{actionId, actor, ActionFailureReason::kNoRoute});
  session.stepPerception(); // Deliver the bus.

  bool sawStarted = false;
  bool sawCompleted = false;
  bool sawInterrupted = false;
  bool sawFailed = false;
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    if (const ActionStarted *e = std::get_if<ActionStarted>(&entry.event)) {
      sawStarted = e->action == actionId && e->actor == actor;
    } else if (const ActionCompleted *e =
                   std::get_if<ActionCompleted>(&entry.event)) {
      sawCompleted = e->action == actionId && e->actor == actor;
    } else if (const ActionInterrupted *e =
                   std::get_if<ActionInterrupted>(&entry.event)) {
      sawInterrupted = e->action == actionId && e->actor == actor &&
                       e->reason == ActionInterruptReason::kExplicit;
    } else if (const ActionFailed *e =
                   std::get_if<ActionFailed>(&entry.event)) {
      sawFailed = e->action == actionId && e->actor == actor &&
                  e->reason == ActionFailureReason::kNoRoute;
    }
  }
  REQUIRE(sawStarted);
  REQUIRE(sawCompleted);
  REQUIRE(sawInterrupted);
  REQUIRE(sawFailed);
}

TEST_CASE("session: the effective-range helper pins the detection weights "
          "and the neutral anchor",
          "[editor]") {
  // SIM-080: the circle's radius is the agent's effective perception range
  // against a neutral-stealth target — the detection gate's own
  // calculation — not the bare constant. The shipped weights are pinned
  // here through the session's read surface (kAwarenessRangeWeight 0.3:
  // × 1.3 at awareness 100, × 0.7 at 0, × 1.0 — bit-exactly — at 50);
  // the fail-safe steps are the battery case's above.
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 12, 12));

  // The authored definitions (the SIM-074 catalog path), everything else
  // neutral — the Observer definition's own content: Hawk awareness 100,
  // Plain all-neutral, Mole awareness 0, and Ghost neutral-aware with
  // stealth 0 — the neutral-target pin: the helper must answer the
  // neutral 10 m for Ghost whatever its own stealth is (the ticket's
  // "stealth held at 0.5"; a helper that read the agent's own stealth
  // would answer 13 m and fail the bitsEqual pin below).
  std::array<AttributeValue, kAttributeCount> attributes{};
  attributes.fill(kNeutralAttributeValue);
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  attributes[static_cast<std::size_t>(AttributeKind::kAwareness)] =
      static_cast<AttributeValue>(100);
  const std::optional<std::size_t> hawkDefinition =
      session.addCharacterDefinition("Hawk", attributes, traits);
  REQUIRE(hawkDefinition.has_value());
  attributes[static_cast<std::size_t>(AttributeKind::kAwareness)] =
      kNeutralAttributeValue;
  const std::optional<std::size_t> plainDefinition =
      session.addCharacterDefinition("Plain", attributes, traits);
  REQUIRE(plainDefinition.has_value());
  attributes[static_cast<std::size_t>(AttributeKind::kAwareness)] =
      static_cast<AttributeValue>(0);
  const std::optional<std::size_t> moleDefinition =
      session.addCharacterDefinition("Mole", attributes, traits);
  REQUIRE(moleDefinition.has_value());
  attributes.fill(kNeutralAttributeValue);
  attributes[static_cast<std::size_t>(AttributeKind::kStealth)] =
      static_cast<AttributeValue>(0);
  const std::optional<std::size_t> ghostDefinition =
      session.addCharacterDefinition("Ghost", attributes, traits);
  REQUIRE(ghostDefinition.has_value());

  session.apply(buffer);
  // The end-to-end geometry: watcher (the Observer agent) and hawk stand
  // together at x = 1.0, far sits at x = 11.5 — 10.5 m from both, same
  // room, clear sightline. 10.5 m is inside the 13 m an awareness-100
  // agent actually detects and outside the neutral 10 m, so the pair of
  // assertions below is the awareness difference alone — identical
  // geometry, identical target.
  REQUIRE(ok(session.placeAgent(0, {1.0f, 6.0f}, "watcher")));
  REQUIRE(ok(session.placeAgent(0, {1.0f, 6.0f}, "hawk", *hawkDefinition)));
  REQUIRE(ok(session.placeAgent(0, {5.5f, 6.0f}, "plain", *plainDefinition)));
  REQUIRE(ok(session.placeAgent(0, {11.0f, 6.0f}, "mole", *moleDefinition)));
  REQUIRE(ok(session.placeAgent(0, {11.5f, 6.0f}, "far")));
  REQUIRE(ok(session.placeAgent(0, {7.0f, 6.0f}, "ghost", *ghostDefinition)));
  const EntityId watcher =
      static_cast<EntityId>(session.placements()[0].character);
  const EntityId hawk =
      static_cast<EntityId>(session.placements()[1].character);
  const EntityId far =
      static_cast<EntityId>(session.placements()[4].character);

  // The value pins: the Observer agent answers kPerceptionRange
  // bit-exactly (the shared definition's neutral content through the
  // catalog chain — the headless pin of "the Observer's circle is
  // pixel-identical to today": same radius, same draw call), the authored
  // 50 lands on the anchor through its own path bit-exactly, 100 widens
  // × 1.3 and 0 narrows × 0.7 — the shipped weights through the read
  // surface.
  const std::optional<float> watcherRange =
      session.agentEffectivePerceptionRange(0);
  REQUIRE(watcherRange.has_value());
  REQUIRE(bitsEqual(*watcherRange, kPerceptionRange));
  const std::optional<float> plainRange =
      session.agentEffectivePerceptionRange(2);
  REQUIRE(plainRange.has_value());
  REQUIRE(bitsEqual(*plainRange, kPerceptionRange));
  const std::optional<float> hawkRange =
      session.agentEffectivePerceptionRange(1);
  REQUIRE(hawkRange.has_value());
  REQUIRE(*hawkRange == Approx(kPerceptionRange * 1.3f));
  const std::optional<float> moleRange =
      session.agentEffectivePerceptionRange(3);
  REQUIRE(moleRange.has_value());
  REQUIRE(*moleRange == Approx(kPerceptionRange * 0.7f));
  // The neutral-target pin: Ghost's own stealth is 0 (max visibility), but
  // the helper holds stealth at neutral — the answer is the neutral 10 m,
  // bit-exactly, never the 13 m a self-stealth read would give.
  const std::optional<float> ghostRange =
      session.agentEffectivePerceptionRange(5);
  REQUIRE(ghostRange.has_value());
  REQUIRE(bitsEqual(*ghostRange, kPerceptionRange));

  // The honesty pin, end to end: the helper's value is the range the
  // detection gate actually applies. hawk sees "far" across 10.5 m —
  // beyond the bare constant — and watcher (neutral, same position, same
  // target, same sightline) does not: the drawn circle and the observed
  // difference are one calculation.
  session.stepPerception();
  bool hawkSeesFar = false;
  bool watcherSeesFar = false;
  for (const Observation &o : session.observations()) {
    if (o.observed != far) {
      continue;
    }
    hawkSeesFar = hawkSeesFar || o.observer == hawk;
    watcherSeesFar = watcherSeesFar || o.observer == watcher;
  }
  REQUIRE(hawkSeesFar);
  REQUIRE_FALSE(watcherSeesFar);

  // The compile-bound story: a definition edit lands at the next Apply &
  // compile (the catalog is immutable per world; placements re-spawn from
  // the current session state), and the helper tracks it — the circle
  // follows the agent's actual awareness. The pins above were the
  // compiled world's answers; now Hawk's definition is edited to awareness
  // 0 and re-applied, and the helper answers 7 m — the pre-edit 13 m pin
  // above is the compile-bound answer this replaces.
  attributes.fill(kNeutralAttributeValue);
  attributes[static_cast<std::size_t>(AttributeKind::kAwareness)] =
      static_cast<AttributeValue>(0);
  REQUIRE(session.updateCharacterDefinition(*hawkDefinition, "Hawk",
                                            attributes, traits));
  session.apply(buffer);
  const std::optional<float> editedHawkRange =
      session.agentEffectivePerceptionRange(1);
  REQUIRE(editedHawkRange.has_value());
  REQUIRE(*editedHawkRange == Approx(kPerceptionRange * 0.7f));
}

// ---------------------------------------------------------------------------
// Scenario loading (SIM-089): the session holds a scenario — its cast,
// seeded state, objectives and assertions — so the headless differentiation
// setups become inspectable and steppable in the editor. The shipped
// scenarios are the ground truth: their world state must match what the
// runner's build produces (the same document through the same engine
// calls — cast, seeded state, objectives).
// ---------------------------------------------------------------------------

namespace {

/// \brief Every shipped scenario file, sorted by name.
std::vector<std::string> shippedScenarioPaths() {
  std::vector<std::string> paths;
  for (const auto &entry :
       std::filesystem::directory_iterator(BARRICADE_SCENARIO_DIR)) {
    if (entry.is_regular_file() && entry.path().extension() == ".json") {
      paths.push_back(entry.path().string());
    }
  }
  std::sort(paths.begin(), paths.end());
  return paths;
}

/// \brief A unique temp path for the scenario tests (removed by the test).
std::filesystem::path scenarioTempPath(const std::string &tag) {
  return std::filesystem::temp_directory_path() /
         ("barricade_editor_scenario_test_" + tag + ".json");
}

/// \brief The shipped completed-move scenario as mutable JSON, with its
/// blueprint repointed at the absolute fixture path — a mutated copy lives
/// in the temp directory, and D6 resolves the blueprint relative to the
/// scenario file's directory.
nlohmann::json completedMoveJson() {
  const std::filesystem::path source =
      std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json";
  std::ifstream file(source);
  REQUIRE(file.good());
  nlohmann::json document;
  file >> document;
  REQUIRE_NOTHROW(document.contains("instances"));
  document["blueprint"]["file"] =
      (std::filesystem::path(BARRICADE_FIXTURE_DIR) / "two_rooms_door.json")
          .string();
  return document;
}

/// \brief Write a scenario document to a temp file (the test removes it).
void writeScenario(const nlohmann::json &document,
                   const std::filesystem::path &path) {
  std::ofstream file(path);
  REQUIRE(file.good());
  file << document.dump();
  REQUIRE(file.good());
}

/// \brief The engine objective type the scenario kind maps onto — the test
/// side of the mapping the session owns (a mirror that drifts fails here).
ObjectiveType expectedEngineType(scenario::ObjectiveKind kind) {
  switch (kind) {
  case scenario::ObjectiveKind::kMoveToLocation:
    return ObjectiveType::kMoveToLocation;
  case scenario::ObjectiveKind::kFollow:
    return ObjectiveType::kFollow;
  case scenario::ObjectiveKind::kStay:
    return ObjectiveType::kStay;
  case scenario::ObjectiveKind::kInvestigate:
    return ObjectiveType::kInvestigate;
  case scenario::ObjectiveKind::kHide:
    return ObjectiveType::kHide;
  }
  return ObjectiveType::kMoveToLocation;
}

/// \brief The held entries (primary first, then secondaries in order).
std::vector<const ObjectiveEntry *> heldEntries(const ObjectiveSet &set) {
  std::vector<const ObjectiveEntry *> held;
  if (set.primary.has_value()) {
    held.push_back(&*set.primary);
  }
  for (const auto &secondary : set.secondaries) {
    if (secondary.has_value()) {
      held.push_back(&*secondary);
    }
  }
  return held;
}

/// \brief The world room id of a buffer room name (the placements'
/// bufferRoom discipline, resolved through the rebuild's mapping).
RoomId roomByName(const EditBuffer &buffer, const SimSession &session,
                  const std::string &name) {
  for (std::size_t i = 0; i < buffer.rooms().size(); ++i) {
    if (buffer.rooms()[i].name == name) {
      REQUIRE(i < session.report().roomIds.size());
      return session.report().roomIds[i];
    }
  }
  return invalidId<RoomId>();
}

} // namespace

TEST_CASE("scenario: the shipped scenarios load with the runner's cast, "
          "seeded state and objectives",
          "[editor]") {
  const std::vector<std::string> paths = shippedScenarioPaths();
  REQUIRE(paths.size() >= 3); // The shipped three (the drift guard's floor).

  for (const std::string &path : paths) {
    CAPTURE(path);
    // The document the test verifies against (the loader is the one door).
    const scenario::LoadResult parsed = scenario::loadScenarioFile(path);
    REQUIRE(parsed.ok());
    const scenario::ScenarioDocument &document = parsed.document;

    // SIM-106: threat scenarios load like any other — the session reflects
    // both type pools and both instance kinds (the SIM-105 refusal is
    // lifted; the parity test below pins the reflection).

    EditBuffer buffer;
    const FileLoadResult blueprint =
        loadBlueprintFile(document.blueprintPath, buffer);
    REQUIRE(blueprint.ok);

    SimSession session;
    const scenario::LoadResult loaded = session.loadScenario(path);
    REQUIRE(loaded.ok());

    // The held document: assertions, seed and turn limit ride for the
    // evaluator (SIM-090).
    REQUIRE(session.scenario() != nullptr);
    REQUIRE(session.scenario()->seed == document.seed);
    REQUIRE(session.scenario()->turnLimit == document.turnLimit);
    REQUIRE(session.scenario()->assertions.size() ==
            document.assertions.size());

    // The cast reflects before any world exists (the world builds at
    // apply — with the scenario's seed).
    REQUIRE_FALSE(session.compiled());
    REQUIRE(session.characterDefinitions().size() ==
            document.characters.size());
    // SIM-106: the threat pool reflects the document's threats[] the same
    // way (session order, the loader's duplicate-name rule already
    // enforced).
    REQUIRE(session.threatDefinitions().size() == document.threats.size());
    for (std::size_t t = 0; t < document.threats.size(); ++t) {
      const scenario::ThreatType &type = document.threats[t];
      const ThreatDefinitionSpec &spec = session.threatDefinitions()[t];
      REQUIRE(spec.name == type.name);
      REQUIRE(spec.capabilities.canAttack == type.capabilities.canAttack);
      REQUIRE(spec.capabilities.canHide == type.capabilities.canHide);
      REQUIRE(spec.capabilities.canRetreat == type.capabilities.canRetreat);
      REQUIRE(spec.capabilities.canSearch == type.capabilities.canSearch);
      REQUIRE(spec.capabilities.canGuard == type.capabilities.canGuard);
      REQUIRE(spec.senses.vision == type.senses.vision);
      REQUIRE(spec.senses.visionRange ==
              Approx(static_cast<float>(type.senses.visionRange)));
      REQUIRE(spec.senses.hearing == type.senses.hearing);
      REQUIRE(spec.senses.hearingRange ==
              Approx(static_cast<float>(type.senses.hearingRange)));
      REQUIRE(spec.attack.damage == type.attack.damage);
      REQUIRE(spec.attack.accuracy ==
              Approx(static_cast<float>(type.attack.accuracy)));
      // The priority scales: the document's map lands on the engine's
      // per-type array (the eight executable names; the kAvoidArea slot
      // stays neutral — the format refuses that scale by name).
      const std::map<std::string, ObjectiveType> scaleNames = {
          {"moveToLocation", ObjectiveType::kMoveToLocation},
          {"follow", ObjectiveType::kFollow},
          {"stay", ObjectiveType::kStay},
          {"investigate", ObjectiveType::kInvestigate},
          {"attack", ObjectiveType::kAttack},
          {"retreat", ObjectiveType::kRetreat},
          {"hide", ObjectiveType::kHide},
          {"searchArea", ObjectiveType::kSearchArea}};
      for (const auto &[name, scale] : type.priorityScales) {
        REQUIRE(scaleNames.count(name) == 1);
        REQUIRE(spec.priorityScale[static_cast<std::size_t>(scaleNames.at(name))] ==
                Approx(static_cast<float>(scale)));
      }
      REQUIRE(spec.priorityScale[static_cast<std::size_t>(
          ObjectiveType::kAvoidArea)] == Approx(1.0f));
    }
    REQUIRE(session.placements().size() == document.instances.size());
    for (std::size_t i = 0; i < document.instances.size(); ++i) {
      const scenario::Instance &instance = document.instances[i];
      const AgentPlacement &placement = session.placements()[i];
      REQUIRE(placement.label == instance.name);
      REQUIRE(placement.roomName == instance.room);
      REQUIRE_FALSE(placement.spawned);
      REQUIRE(placement.objectiveError.empty());
      // SIM-106: the kind branch — each instance reflects into its own
      // type pool (the loader enforces exactly one kind key per instance).
      if (instance.threat.empty()) {
        REQUIRE_FALSE(placement.isThreat);
        REQUIRE(placement.definition < session.characterDefinitions().size());
        REQUIRE(session.characterDefinitions()[placement.definition].name ==
                instance.character);
        REQUIRE(placement.seed.fear == instance.state.fear);
      } else {
        REQUIRE(placement.isThreat);
        REQUIRE(placement.definition < session.threatDefinitions().size());
        REQUIRE(session.threatDefinitions()[placement.definition].name ==
                instance.threat);
        // A threat's seed carries health and fatigue only — the format
        // refuses the fear key on threat instances, so the field is zero
        // by contract and the reflection says so.
        REQUIRE(placement.seed.fear == 0);
      }
      REQUIRE(placement.seed.health == instance.state.health);
      REQUIRE(placement.seed.fatigue == instance.state.fatigue);
      REQUIRE(placement.objectives.size() == instance.objectives.size());
      for (std::size_t o = 0; o < instance.objectives.size(); ++o) {
        REQUIRE(placement.objectives[o].label == instance.objectives[o].label);
        REQUIRE(placement.objectives[o].type == instance.objectives[o].type);
        REQUIRE(placement.objectives[o].target.kind ==
                instance.objectives[o].target.kind);
        REQUIRE(placement.objectives[o].target.room ==
                instance.objectives[o].target.room);
        REQUIRE(placement.objectives[o].target.instance ==
                instance.objectives[o].target.instance);
        REQUIRE(placement.objectives[o].target.x ==
                Approx(instance.objectives[o].target.x));
        REQUIRE(placement.objectives[o].target.y ==
                Approx(instance.objectives[o].target.y));
      }
    }

    // Apply builds the world with the scenario's seed (recorded fidelity —
    // SIM-038 §8.2).
    session.apply(buffer);
    REQUIRE(session.compiled());
    REQUIRE(session.world()->random().seed() == document.seed);

    for (std::size_t i = 0; i < document.instances.size(); ++i) {
      const scenario::Instance &instance = document.instances[i];
      const AgentPlacement &placement = session.placements()[i];

      // The placement spawned into the scenario's room.
      REQUIRE(placement.spawned);
      REQUIRE(placement.error.empty());
      REQUIRE(placement.objectiveError.empty());
      REQUIRE(placement.bufferRoom < session.report().roomIds.size());
      REQUIRE(session.report().roomIds[placement.bufferRoom].valid());

      // The live agent stands where the scenario places it — the kind's
      // token (SIM-106: both kinds carry an AgentState; the find resolves
      // ThreatState through the same query).
      const EntityId agentToken = placement.isThreat
                                      ? static_cast<EntityId>(placement.threat)
                                      : static_cast<EntityId>(placement.character);
      const AgentState *state = findAgent(*session.world(), agentToken);
      REQUIRE(state != nullptr);
      REQUIRE(state->room == session.report().roomIds[placement.bufferRoom]);
      REQUIRE(state->position.x == Approx(instance.x));
      REQUIRE(state->position.y == Approx(instance.y));

      // The seeded state is live (SIM-075's surface) — kind-aware: the
      // condition seeds both kinds; the psychology seeds characters only
      // (a threat has no PsychologyState, and the honest read is nullopt).
      if (placement.isThreat) {
        REQUIRE_FALSE(session.agentPsychology(i).has_value());
      } else {
        const auto psychology = session.agentPsychology(i);
        REQUIRE(psychology.has_value());
        REQUIRE(psychology->fear == instance.state.fear);
      }
      const auto condition = session.agentCondition(i);
      REQUIRE(condition.has_value());
      REQUIRE(condition->health == instance.state.health);
      REQUIRE(condition->fatigue == instance.state.fatigue);

      // The authored properties resolved through the definition chain
      // (kAllAttributes / kPersonalityTraitCount declaration order — the
      // document's field order mirrors both) — characters only (SIM-106:
      // a threat's authored properties read through its definition spec;
      // the world-side readout does not exist for the kind).
      if (placement.isThreat) {
        REQUIRE_FALSE(session.agentAuthoredProperties(i).has_value());
      } else {
      const auto authored = session.agentAuthoredProperties(i);
      REQUIRE(authored.has_value());
      const scenario::CharacterType *type = nullptr;
      for (const scenario::CharacterType &candidate : document.characters) {
        if (candidate.name == instance.character) {
          type = &candidate;
          break;
        }
      }
      REQUIRE(type != nullptr);
      const std::array<AttributeValue, kAttributeCount> expectedAttributes = {
          {static_cast<AttributeValue>(type->attributes.bravery),
           static_cast<AttributeValue>(type->attributes.intelligence),
           static_cast<AttributeValue>(type->attributes.awareness),
           static_cast<AttributeValue>(type->attributes.strength),
           static_cast<AttributeValue>(type->attributes.agility),
           static_cast<AttributeValue>(type->attributes.stealth),
           static_cast<AttributeValue>(type->attributes.leadership)}};
      for (std::size_t a = 0; a < kAttributeCount; ++a) {
        REQUIRE(authored->attributes[a] == expectedAttributes[a]);
      }
      const std::array<PersonalityTendency, kPersonalityTraitCount>
          expectedTraits = {{
              static_cast<PersonalityTendency>(type->personality.riskPreference),
              static_cast<PersonalityTendency>(type->personality.sociability),
              static_cast<PersonalityTendency>(type->personality.caution),
              static_cast<PersonalityTendency>(
                  type->personality.emotionalStability)}};
      for (std::size_t t = 0; t < kPersonalityTraitCount; ++t) {
        REQUIRE(authored->personality[t] == expectedTraits[t]);
      }
      } // characters only (SIM-106).

      // The objectives are held, with the format's target mapping, the
      // player source and the runner's priority (the runner's issuance
      // pattern, end to end). A threat instance with no authored objectives
      // holds no set at apply time (SIM-106): nothing was ever issued —
      // the threat walker fills the candidate pool, not the set, and the
      // decision loop's commits land at runtime. The honest answer is
      // nullptr, and there is nothing to match below.
      const ObjectiveSet *set = session.holdings(i);
      if (instance.objectives.empty()) {
        REQUIRE(set == nullptr);
        continue;
      }
      REQUIRE(set != nullptr);
      REQUIRE(set->heldCount() == instance.objectives.size());
      std::vector<const ObjectiveEntry *> held = heldEntries(*set);
      std::vector<bool> consumed(held.size(), false);
      for (const scenario::Objective &objective : instance.objectives) {
        const ObjectiveType expected = expectedEngineType(objective.type);
        const ObjectiveEntry *match = nullptr;
        for (std::size_t h = 0; h < held.size(); ++h) {
          if (consumed[h] || held[h]->instance.definition.type != expected) {
            continue;
          }
          bool targetOk = false;
          switch (objective.target.kind) {
          case scenario::TargetKind::kRoom: {
            const RoomId expectedRoom = roomByName(buffer, session,
                                                   objective.target.room);
            REQUIRE(expectedRoom.valid());
            if (const auto *target =
                    std::get_if<RoomTarget>(&held[h]->instance.target)) {
              targetOk = target->room == expectedRoom;
            }
            break;
          }
          case scenario::TargetKind::kPoint: {
            if (const auto *target =
                    std::get_if<PointTarget>(&held[h]->instance.target)) {
              targetOk = target->point.x == Approx(objective.target.x) &&
                         target->point.y == Approx(objective.target.y);
            }
            break;
          }
          case scenario::TargetKind::kInstance: {
            // SIM-106: the follow target resolves across kinds — the
            // agent-domain token of the named instance, whichever kind it
            // is (the session's label map carries both).
            AgentId followed = invalidId<AgentId>();
            for (const AgentPlacement &p : session.placements()) {
              if (p.label == objective.target.instance && p.spawned) {
                if (p.isThreat) {
                  followed = p.threat; // ThreatId → AgentId.
                } else {
                  followed = p.character;
                }
                break; // First match — the house resolution rule.
              }
            }
            REQUIRE(followed.valid());
            if (const auto *target =
                    std::get_if<EntityTarget>(&held[h]->instance.target)) {
              targetOk = target->entity == static_cast<EntityId>(followed);
            }
            break;
          }
          case scenario::TargetKind::kNone:
            // SIM-108: stay and hide both author the format's kNone target,
            // but the engine keeps one payload type per objective type —
            // the split rides the objective's own kind (the runner's
            // mapping, end to end): stay ⇒ StayTarget, hide ⇒ HideTarget.
            targetOk = expected == ObjectiveType::kHide
                           ? std::holds_alternative<HideTarget>(
                                 held[h]->instance.target)
                           : std::holds_alternative<StayTarget>(
                                 held[h]->instance.target);
            break;
          }
          if (targetOk) {
            match = held[h];
            consumed[h] = true;
            break;
          }
        }
        REQUIRE(match != nullptr);
        REQUIRE(match->instance.source == ObjectiveSource::kPlayer);
        REQUIRE(match->priority == kPlayerOrderPriority);
      }
    }
  }
}

TEST_CASE("scenario: a malformed scenario fails closed and changes nothing",
          "[editor]") {
  // A live baseline: the shipped scenario, loaded and applied.
  const std::string shipped =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();
  SimSession session;
  REQUIRE(session.loadScenario(shipped).ok());
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);
  REQUIRE(session.compiled());
  const CharacterId baselineCharacter = session.placements()[0].character;
  const std::string baselineName = session.scenario()->name;

  // The rejection needle helper: the error list must carry a message
  // naming the refused construct (the runner's posture).
  const auto carries = [](const std::vector<std::string> &errors,
                          const std::string &needle) {
    return std::any_of(errors.begin(), errors.end(),
                       [&needle](const std::string &error) {
                         return error.find(needle) != std::string::npos;
                       });
  };
  const auto unchanged = [&]() {
    REQUIRE(session.compiled());
    REQUIRE(session.placements().size() == 1);
    REQUIRE(session.placements()[0].character == baselineCharacter);
    REQUIRE(session.scenario()->name == baselineName);
  };

  // (a) A format violation: an unknown expect.
  {
    nlohmann::json document = completedMoveJson();
    document["assertions"][0]["expect"] = "bogus";
    const std::filesystem::path temp = scenarioTempPath("bad-expect");
    writeScenario(document, temp);
    const scenario::LoadResult result = session.loadScenario(temp.string());
    REQUIRE_FALSE(result.ok());
    REQUIRE(carries(result.errors, "unknown expect"));
    std::filesystem::remove(temp);
  }
  unchanged();

  // (b) A dangling cast reference: an instance referencing a character
  // type the document does not define. The loader's validateReferences
  // catches it first (its message names the construct); the session's own
  // guard is defense-in-depth.
  {
    nlohmann::json document = completedMoveJson();
    document["instances"][0]["character"] = "ghost";
    const std::filesystem::path temp = scenarioTempPath("unknown-character");
    writeScenario(document, temp);
    const scenario::LoadResult result = session.loadScenario(temp.string());
    REQUIRE_FALSE(result.ok());
    REQUIRE(carries(result.errors, "does not match any characters[].name"));
    std::filesystem::remove(temp);
  }
  unchanged();

  // (c) An empty character name: the loader accepts the empty string, the
  // definition surface (SIM-074's validate-once posture) refuses it.
  {
    nlohmann::json document = completedMoveJson();
    document["characters"][0]["name"] = "";
    document["instances"][0]["character"] = "";
    const std::filesystem::path temp = scenarioTempPath("empty-character");
    writeScenario(document, temp);
    const scenario::LoadResult result = session.loadScenario(temp.string());
    REQUIRE_FALSE(result.ok());
    REQUIRE(carries(result.errors, "empty character name"));
    std::filesystem::remove(temp);
  }
  unchanged();
}

TEST_CASE("scenario: an unknown room keeps and flags its placement (and a "
          "second load replaces the cast)",
          "[editor]") {
  // A live baseline first: the second load must replace the session's cast,
  // not add to it (the scenario replaces the cast the way New would).
  const std::string shipped =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();
  SimSession session;
  REQUIRE(session.loadScenario(shipped).ok());
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);
  REQUIRE(session.placements().size() == 1);

  // The mutated scenario: the instance's room does not exist in the
  // blueprint.
  nlohmann::json document = completedMoveJson();
  document["instances"][0]["room"] = "nowhere";
  const std::filesystem::path temp = scenarioTempPath("unknown-room");
  writeScenario(document, temp);

  // The room mapping is an apply-time concern: the load itself succeeds.
  const scenario::LoadResult loaded = session.loadScenario(temp.string());
  REQUIRE(loaded.ok());
  REQUIRE(session.placements().size() == 1); // Replaced, not added.
  session.apply(buffer);
  std::filesystem::remove(temp);

  // The placement is kept and flagged — never dropped silently (the
  // editor's philosophy over the runner's fail-loud).
  REQUIRE(session.compiled());
  REQUIRE(session.placements().size() == 1);
  const AgentPlacement &placement = session.placements()[0];
  REQUIRE(placement.label == "scout-1");
  REQUIRE_FALSE(placement.spawned);
  REQUIRE(placement.error.find("unknown room") != std::string::npos);
  REQUIRE(placement.error.find("nowhere") != std::string::npos);
  // The objectives never attempted (the placement is unspawned).
  REQUIRE(placement.objectiveError.empty());
  REQUIRE(session.holdings(0) == nullptr);
  // The world still exists — a partial world is inspectable.
  REQUIRE(session.world()->blueprint().roomCount() == 2);
}

TEST_CASE("scenario: a recompile re-spawns the cast from the scenario spec "
          "(the fresh-run model)",
          "[editor]") {
  // A non-default seed value and a custom seed make the re-seed and the
  // recorded fidelity observable.
  nlohmann::json document = completedMoveJson();
  document["seed"] = 7;
  document["instances"][0]["state"]["fear"] = 40;
  // A second objective covers the point-target mapping (investigate) and
  // multi-objective placement.
  document["instances"][0]["objectives"].push_back({
      {"label", "look"},
      {"type", "investigate"},
      {"target", {{"point", {15.0, 5.0}}}}});
  const std::filesystem::path temp = scenarioTempPath("recompile");
  writeScenario(document, temp);

  SimSession session;
  REQUIRE(session.loadScenario(temp.string()).ok());
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);
  std::filesystem::remove(temp);

  REQUIRE(session.world()->random().seed() == 7);
  REQUIRE(session.placements()[0].spawned);
  REQUIRE(session.agentPsychology(0)->fear == 40);
  REQUIRE(session.holdings(0)->heldCount() == 2);

  // Drift first: the recovery tick decays fear across turns (the existing
  // seed-drift tests pin the mechanism), so a seed-and-immediately-recompile
  // would pass even if re-seeding did nothing.
  session.stepTurn();
  session.stepTurn();
  REQUIRE(session.agentPsychology(0)->fear < 40);

  // The recompile is a fresh run: the cast RETURNS to the scenario spec —
  // seeded state, position, objectives — and the world keeps the scenario's
  // seed.
  session.apply(buffer);
  REQUIRE(session.compiled());
  REQUIRE(session.world()->random().seed() == 7);
  REQUIRE(session.turnCount() == 0);
  const AgentPlacement &placement = session.placements()[0];
  REQUIRE(placement.spawned);
  REQUIRE(placement.label == "scout-1");
  REQUIRE(placement.roomName == "west"); // The spec survived the apply.
  REQUIRE(placement.objectives.size() == 2);
  REQUIRE(placement.error.empty());
  REQUIRE(placement.objectiveError.empty());
  REQUIRE(session.agentPsychology(0)->fear == 40);
  const AgentState *state =
      findAgent(*session.world(), placement.character);
  REQUIRE(state != nullptr);
  REQUIRE(state->position.x == Approx(5.0f));
  REQUIRE(state->position.y == Approx(5.0f));
  const ObjectiveSet *set = session.holdings(0);
  REQUIRE(set != nullptr);
  REQUIRE(set->heldCount() == 2);
  // The point-target mapping lands (the shipped-scenario test pins the
  // room mapping; this pins investigate's point).
  const ObjectiveEntry *investigate = nullptr;
  for (const ObjectiveEntry *entry : heldEntries(*set)) {
    if (entry->instance.definition.type == ObjectiveType::kInvestigate) {
      investigate = entry;
      break;
    }
  }
  REQUIRE(investigate != nullptr);
  const auto *point = std::get_if<PointTarget>(&investigate->instance.target);
  REQUIRE(point != nullptr);
  REQUIRE(point->point.x == Approx(15.0f));
  REQUIRE(point->point.y == Approx(5.0f));
}

TEST_CASE("scenario: an unspawned follow target flags the objective, not "
          "the placement",
          "[editor]") {
  // scout-1 becomes the followed "leader" — and the break: its room does
  // not exist. A second instance follows it. The assertion rides along
  // (the loader validates assertion references too; evaluation is
  // SIM-090's job).
  nlohmann::json document = completedMoveJson();
  document["instances"][0]["name"] = "leader";
  document["instances"][0]["room"] = "nowhere";
  document["instances"][0]["objectives"] = nlohmann::json::array(
      {nlohmann::json{{"label", "hold"}, {"type", "stay"}}});
  document["assertions"][0]["instance"] = "follower";
  document["assertions"][0]["objective"] = "chase";
  document["instances"].push_back({
      {"name", "follower"},
      {"character", "scout"},
      {"room", "east"},
      {"position", {15.0, 5.0}},
      {"state", {{"fear", 0}, {"health", 100}, {"fatigue", 0}}},
      {"objectives",
       nlohmann::json::array({
           nlohmann::json{{"label", "chase"},
                          {"type", "follow"},
                          {"target", {{"instance", "leader"}}}},
           nlohmann::json{{"label", "hold"}, {"type", "stay"}}})}});
  const std::filesystem::path temp = scenarioTempPath("follow-target");
  writeScenario(document, temp);

  SimSession session;
  REQUIRE(session.loadScenario(temp.string()).ok());
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);
  std::filesystem::remove(temp);

  // The leader: flagged, never dropped.
  REQUIRE(session.placements().size() == 2);
  REQUIRE_FALSE(session.placements()[0].spawned);
  REQUIRE(session.placements()[0].error.find("unknown room") !=
          std::string::npos);

  // The follower: spawned, the follow objective flagged (the follow
  // target is a name that resolves to no live character).
  REQUIRE(session.placements()[1].spawned);
  REQUIRE(session.placements()[1].error.empty());
  REQUIRE(session.placements()[1].objectiveError.find("unknown follow target") !=
          std::string::npos);
  REQUIRE(session.placements()[1].objectiveError.find("leader") !=
          std::string::npos);
  // Partial failure: the follow flagged, the stay still inserted — the
  // pass continues past a failure (kNone -> StayTarget, the type that
  // always inserts).
  REQUIRE(session.holdings(1) != nullptr);
  const std::vector<const ObjectiveEntry *> held =
      heldEntries(*session.holdings(1));
  REQUIRE(held.size() == 1);
  REQUIRE(held[0]->instance.definition.type == ObjectiveType::kStay);
  REQUIRE(std::holds_alternative<StayTarget>(held[0]->instance.target));
}

TEST_CASE("scenario: room removal keeps scenario placements (flagged next "
          "apply) while manual placements drop with their room",
          "[editor]") {
  const std::string shipped =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();
  SimSession session;
  REQUIRE(session.loadScenario(shipped).ok());
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);

  // A manual placement in the scenario placement's room.
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "manual")));
  REQUIRE(session.placements().size() == 2);

  // Remove the room: the buffer and the session mirror each other.
  buffer.removeRoom(0);
  session.onRoomRemoved(0);
  REQUIRE(session.placements().size() == 1); // The manual one dropped.
  REQUIRE(session.placements()[0].label == "scout-1");

  // The next apply flags the scenario placement — the room is gone from
  // the buffer, and the name no longer resolves. Nothing vanished
  // silently.
  session.apply(buffer);
  REQUIRE_FALSE(session.placements()[0].spawned);
  REQUIRE(session.placements()[0].error.find("unknown room") !=
          std::string::npos);
  REQUIRE(session.placements()[0].error.find("west") != std::string::npos);
}

TEST_CASE("scenario: a fourth objective fails insertion and flags the "
          "placement",
          "[editor]") {
  // The set holds three (primary + two secondaries): the fourth insertion
  // refuses rather than evicting, and the keep-and-flag rule flags it —
  // the placement lives, the overflow objective is named.
  nlohmann::json document = completedMoveJson();
  document["instances"][0]["objectives"] = nlohmann::json::array({
      nlohmann::json{{"label", "one"},
                     {"type", "investigate"},
                     {"target", {{"point", {15.0, 5.0}}}}},
      nlohmann::json{{"label", "two"},
                     {"type", "investigate"},
                     {"target", {{"point", {15.0, 5.0}}}}},
      nlohmann::json{{"label", "three"},
                     {"type", "investigate"},
                     {"target", {{"point", {15.0, 5.0}}}}},
      nlohmann::json{{"label", "four"},
                     {"type", "investigate"},
                     {"target", {{"point", {15.0, 5.0}}}}}});
  // The assertion rides along (the loader validates assertion references;
  // evaluation is SIM-090's job).
  document["assertions"][0]["objective"] = "one";
  const std::filesystem::path temp = scenarioTempPath("insertion-full");
  writeScenario(document, temp);

  SimSession session;
  REQUIRE(session.loadScenario(temp.string()).ok());
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);
  std::filesystem::remove(temp);

  const AgentPlacement &placement = session.placements()[0];
  REQUIRE(placement.spawned); // Kept, never dropped.
  REQUIRE(placement.objectiveError.find("insertion failed") !=
          std::string::npos);
  REQUIRE(placement.objectiveError.find("four") != std::string::npos);
  REQUIRE(session.holdings(0)->heldCount() == 3);
}

// ---------------------------------------------------------------------------
// Scenario runs and verdicts (SIM-090): the session runs the loaded scenario
// to its turn limit and evaluates every assertion through the lifted
// evaluator — the CLI runner's own recipe, in the editor's session. The
// acceptance criterion is bit-identical verdicts against the runner on the
// shipped scenarios; the other cases pin the session's own surfaces: honest
// mid-run reads, the manufactured rejected state (the M2 engine cannot
// produce it end-to-end — the case's comment carries the finding), and the
// fail-safe guards.
// ---------------------------------------------------------------------------

TEST_CASE("scenario: the shipped scenarios run to the limit with the "
          "runner's verdicts, bit for bit",
          "[editor]") {
  const std::vector<std::string> paths = shippedScenarioPaths();
  REQUIRE(paths.size() >= 3); // The shipped three (the drift guard's floor).

  for (const std::string &path : paths) {
    CAPTURE(path);
    // The runner's own run — the CLI's recipe (SIM-038), the ground truth.
    const scenario::LoadResult parsed = scenario::loadScenarioFile(path);
    REQUIRE(parsed.ok());

    // SIM-106: threat scenarios run the full parity path like any other —
    // the session reflects both kinds and steps them through the same
    // canonical system recipe (installSimulationSystems), so the
    // bit-identical verdict comparison covers threat-move.json too (the
    // SIM-105 refusal pin is lifted; the reflection battery above pins the
    // cast side).

    const scenario::RunResult runner = scenario::runScenario(parsed.document);
    REQUIRE(runner.ok());
    REQUIRE(runner.allPassed()); // The shipped scenarios hold (SIM-088).

    // The session's run: the same document through the session's own
    // world-build and step paths, verdicts through the lifted evaluator.
    SimSession session;
    REQUIRE(session.loadScenario(path).ok());
    EditBuffer buffer;
    REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
    session.apply(buffer);

    REQUIRE(session.runScenarioToLimit() == Status::kOk);
    REQUIRE(session.turnCount() == parsed.document.turnLimit);

    const std::vector<scenario::AssertionResult> verdicts =
        session.evaluateScenario();
    REQUIRE(verdicts.size() == runner.assertions.size());
    for (std::size_t i = 0; i < verdicts.size(); ++i) {
      CAPTURE(i);
      const scenario::AssertionResult &mine = verdicts[i];
      const scenario::AssertionResult &theirs = runner.assertions[i];
      // Bit-identical: every field, the contract strings included (the
      // evaluator is one site — the parity is the plumbing's).
      REQUIRE(mine.instance == theirs.instance);
      REQUIRE(mine.objective == theirs.objective);
      REQUIRE(mine.expect == theirs.expect);
      REQUIRE(mine.passed == theirs.passed);
      REQUIRE(mine.detail == theirs.detail);
    }
  }
}

// ---------------------------------------------------------------------------
// SIM-105: the threats slot — runner surface. A threat scenario runs
// end-to-end through the runner (spawn, plan, movement, completion) and is
// reproducible from its seed: two runs of the same document give
// bit-identical verdicts. The session's side of the contract — refusing the
// load until SIM-106 reflects threats — is pinned in the shipped-parity test
// above; this case pins the runner half.
// ---------------------------------------------------------------------------

TEST_CASE("scenario: the runner runs a threat scenario reproducibly",
          "[editor]") {
  const std::filesystem::path path =
      std::filesystem::path(BARRICADE_SCENARIO_DIR) / "threat-move.json";

  // Two independent loads and runs of the same file: the verdicts are
  // bit-identical, field for field (the reproducibility record).
  scenario::RunResult first;
  scenario::RunResult second;
  {
    const scenario::LoadResult parsed = scenario::loadScenarioFile(path.string());
    REQUIRE(parsed.ok());
    first = scenario::runScenario(parsed.document);
  }
  {
    const scenario::LoadResult parsed = scenario::loadScenarioFile(path.string());
    REQUIRE(parsed.ok());
    second = scenario::runScenario(parsed.document);
  }
  REQUIRE(first.ok());
  REQUIRE(second.ok());
  REQUIRE(first.allPassed());
  REQUIRE(first.assertions.size() == second.assertions.size());
  for (std::size_t i = 0; i < first.assertions.size(); ++i) {
    CAPTURE(i);
    REQUIRE(first.assertions[i].instance == second.assertions[i].instance);
    REQUIRE(first.assertions[i].objective == second.assertions[i].objective);
    REQUIRE(first.assertions[i].expect == second.assertions[i].expect);
    REQUIRE(first.assertions[i].passed == second.assertions[i].passed);
    REQUIRE(first.assertions[i].detail == second.assertions[i].detail);
  }
  // The fixture's threat actually ran: its authored objective completed.
  REQUIRE(first.assertions.size() == 1);
  REQUIRE(first.assertions[0].instance == "stalker-1");
  REQUIRE(first.assertions[0].passed);

  // Cross-kind follow target: a character given a threat to follow resolves
  // through the agent-domain target pool — the run completes with no setup
  // error and the fixture's verdict stands. Completion semantics are not
  // asserted here; target resolution is what this pins.
  const scenario::LoadResult parsed = scenario::loadScenarioFile(path.string());
  REQUIRE(parsed.ok());
  scenario::ScenarioDocument document = parsed.document;
  scenario::Objective chase;
  chase.label = "chase";
  chase.type = scenario::ObjectiveKind::kFollow;
  chase.target.kind = scenario::TargetKind::kInstance;
  chase.target.instance = "stalker-2"; // The idle threat in the east room.
  document.instances[0].objectives.push_back(chase); // scout-1.
  const scenario::RunResult withFollow = scenario::runScenario(document);
  REQUIRE(withFollow.ok());
  for (const std::string &error : withFollow.errors) {
    CAPTURE(error);
    CHECK(error.find("unknown follow target") == std::string::npos);
  }
  REQUIRE(withFollow.allPassed());
}

TEST_CASE("scenario: a rejected verdict — a personal objective committed "
          "instead of the given one",
          "[editor]") {
  // The engine cannot produce this state end-to-end (SIM-090's finding,
  // reported): a given objective inserts into the primary slot at
  // issuance, and no generated candidate can beat it — the scoring terms
  // give every player primary priority 1.0 against the follow rule's 0.5,
  // and the commitment bias widens the gap past the switch margin, so the
  // follow never wins (the probe + arithmetic prove it for every
  // attribute/personality combination). The format promises rejected; the
  // M2 engine cannot reach it. So the test manufactures the state the rule
  // reads: complete the given objective before the first step (the
  // manager's own terminal transition), then run one turn — generation's
  // follow candidate commits into the emptied primary slot as a personal
  // (kInternal) objective, and the tracker sees exactly what the rejected
  // rule asks: the given never primary, a personal objective primary. What
  // the case exercises is the session's verdict plumbing — bindings, the
  // tracker, the accumulators and the evaluator's wiring — not the
  // engine's unreachability.
  nlohmann::json document = completedMoveJson();
  // A companion in scout-1's room: the follow rule reads fresh beliefs,
  // and beliefs need someone to perceive (the loader requires every
  // instance to hold an objective — the companion holds a stay).
  document["instances"].push_back(nlohmann::json{
      {"name", "companion"},
      {"character", "scout"},
      {"room", "west"},
      {"position", {7.0, 5.0}},
      {"state", {{"fear", 0}, {"health", 100}, {"fatigue", 0}}},
      {"objectives", nlohmann::json::array(
                         {nlohmann::json{{"label", "stay-put"},
                                         {"type", "stay"}}})}});
  // The assertion expects the given objective rejected.
  document["assertions"] = nlohmann::json::array(
      {nlohmann::json{{"check", "objectiveOutcome"},
                      {"instance", "scout-1"},
                      {"objective", "move-east"},
                      {"expect", "rejected"}}});
  const std::filesystem::path temp = scenarioTempPath("rejected-manufactured");
  writeScenario(document, temp);

  SimSession session;
  REQUIRE(session.loadScenario(temp.string()).ok());
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);
  std::filesystem::remove(temp);

  // Manufacture: the given objective completes before the first step. Its
  // ObjectiveCompleted queues on the bus (the deferred-delivery model) and
  // is delivered by the first turn's phase-5 resolve — after the turn log
  // clears at turn start — so it does join the run accumulators; that is
  // harmless here: the rejected rule reads the tracker, not completions,
  // so the manufacturing leaves the rule's evidence untouched.
  WorldState *world = session.world();
  REQUIRE(world != nullptr);
  const ObjectiveSet *holds = session.holdings(0);
  REQUIRE(holds != nullptr);
  REQUIRE(holds->primary.has_value());
  const ObjectiveId given = holds->primary->instance.id;
  REQUIRE(world->objectives().completeObjective(*world, given) ==
          ObjectiveHoldResult::kApplied);

  // One turn: perception installs the companion belief, generation commits
  // the follow into the emptied primary slot as kInternal, and the
  // tracker samples the fresh primary after the step (the harvest).
  session.stepTurn();

  const std::vector<scenario::AssertionResult> verdicts =
      session.evaluateScenario();
  REQUIRE(verdicts.size() == 1);
  REQUIRE(verdicts[0].instance == "scout-1");
  REQUIRE(verdicts[0].objective == "move-east");
  REQUIRE(verdicts[0].expect == scenario::Outcome::kRejected);
  REQUIRE(verdicts[0].passed);
  REQUIRE(verdicts[0].detail == "a personal objective was committed instead");
}

TEST_CASE("scenario: run-to-limit finishes an open walk — the final turn's "
          "evidence is never dropped",
          "[editor]") {
  // The started-vs-completed gap, pinned (SIM-090's hunt finding): the
  // turn counter counts turns STARTED, but the evidence harvests on turn
  // COMPLETION (phase 5's resolve delivers the turn's events). A turn
  // walked partway through the Turn panel — phase 4 run, phase 5 pending —
  // with the limit already reached must be finished by Run-to-limit: its
  // phase-5 deliveries are the scenario's final-turn evidence, and dropping
  // them while answering kOk would silently falsify the verdicts.
  nlohmann::json document = completedMoveJson();
  document["run"]["turnLimit"] = 1;
  const std::filesystem::path temp = scenarioTempPath("run-limit-open-walk");
  writeScenario(document, temp);

  SimSession session;
  REQUIRE(session.loadScenario(temp.string()).ok());
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);
  std::filesystem::remove(temp);

  // Manufacture the final turn's evidence: the completion queues on the
  // bus (the deferred-delivery model) and rides the turn's phase-5 resolve
  // — which the partial walk below leaves pending (the same manufacturing
  // the rejected case uses).
  WorldState *world = session.world();
  REQUIRE(world != nullptr);
  const ObjectiveSet *holds = session.holdings(0);
  REQUIRE(holds != nullptr);
  REQUIRE(holds->primary.has_value());
  REQUIRE(world->objectives().completeObjective(*world,
                                                holds->primary->instance.id) ==
          ObjectiveHoldResult::kApplied);

  // Walk turn 1 partway: phase 4 runs, phase 5 (the resolve that delivers
  // the queued completion) stays pending — the limit is reached with the
  // walk still open.
  REQUIRE(session.runUntilPhase(4) == Status::kOk);
  REQUIRE(session.turnCount() == 1);
  REQUIRE(session.walkActive());

  // Run-to-limit must finish the open walk even at the limit: the
  // completion is delivered and harvested, and the verdict reads it.
  REQUIRE(session.runScenarioToLimit() == Status::kOk);
  REQUIRE_FALSE(session.walkActive());
  const std::vector<scenario::AssertionResult> verdicts =
      session.evaluateScenario();
  REQUIRE(verdicts.size() == 1);
  REQUIRE(verdicts[0].passed);
  REQUIRE(verdicts[0].detail == "objective completed");

  // The limit is now genuinely reached with no open walk: a second press
  // is the no-op it always was.
  REQUIRE(session.runScenarioToLimit() == Status::kOk);
  REQUIRE(session.turnCount() == 1);
}

TEST_CASE("scenario: evaluate-now mid-run answers honestly — a not-yet-"
          "decided objective reads as its expectation not held",
          "[editor]") {
  // The runner answers only at the run's end; the editor answers at any
  // point (the ticket's mid-run honesty criterion). Zero turns run: the
  // tracker has sampled nothing, no completion is in the evidence — the
  // completed expectation reads as not held, with the evaluator's own
  // detail saying so.
  const std::string path =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();
  SimSession session;
  REQUIRE(session.loadScenario(path).ok());
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);

  REQUIRE(session.turnCount() == 0);
  const std::vector<scenario::AssertionResult> verdicts =
      session.evaluateScenario();
  REQUIRE(verdicts.size() == 1);
  REQUIRE_FALSE(verdicts[0].passed);
  REQUIRE(verdicts[0].detail == "objective was not completed");

  // The run is available from exactly this state: running to the limit
  // earns the verdict the runner earns (the parity case's ground).
  REQUIRE(session.runScenarioToLimit() == Status::kOk);
  REQUIRE(session.turnCount() == session.scenario()->turnLimit);
  const std::vector<scenario::AssertionResult> afterRun =
      session.evaluateScenario();
  REQUIRE(afterRun.size() == 1);
  REQUIRE(afterRun[0].passed);
  REQUIRE(afterRun[0].detail == "objective completed");

  // At the limit already: a second press is a no-op answering kOk (the
  // limit is the scenario's run length, not an increment).
  REQUIRE(session.runScenarioToLimit() == Status::kOk);
  REQUIRE(session.turnCount() == session.scenario()->turnLimit);
}

TEST_CASE("scenario: the run and verdict surfaces fail safe without a "
          "world or a loaded scenario",
          "[editor]") {
  SimSession session;

  // Fresh: no world, no scenario — both surfaces refuse, nothing touched.
  REQUIRE(session.evaluateScenario().empty());
  REQUIRE(session.runScenarioToLimit() == Status::kFailure);

  // A loaded scenario, no world yet (the world builds at apply): the
  // surfaces still refuse — there is nothing to run against and nothing
  // to evaluate.
  const std::string scenarioPath =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();
  REQUIRE(session.loadScenario(scenarioPath).ok());
  REQUIRE(session.scenario() != nullptr);
  REQUIRE_FALSE(session.compiled());
  REQUIRE(session.evaluateScenario().empty());
  REQUIRE(session.runScenarioToLimit() == Status::kFailure);

  // A world without a scenario (manual placements only): the surfaces
  // refuse — a run needs a scenario's cast, limit and assertions.
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile((std::filesystem::path(BARRICADE_FIXTURE_DIR) /
                             "two_rooms_door.json")
                                .string(),
                            buffer)
            .ok);
  session.reset(); // The scenario drops with the session state.
  session.apply(buffer);
  REQUIRE(session.world() != nullptr);
  REQUIRE(session.scenario() == nullptr);
  REQUIRE(session.evaluateScenario().empty());
  REQUIRE(session.runScenarioToLimit() == Status::kFailure);
}

// ---------------------------------------------------------------------------
// Scenario export (SIM-091): the loop closes — the session's authored
// content becomes a scenario file (the writer's mirror of the loader), the
// export round-trips to an identical session with identical verdicts, and
// the writer refuses everything the fail-closed loader would refuse. The
// shipped scenarios are the ground truth for the round-trip; the authoring
// mutators (assertions, seed, turn limit) feed the export's expectation
// side.
// ---------------------------------------------------------------------------

namespace {

/// \brief Require two scenario documents identical, field by field (the
/// round-trip's identity check — every field the writer emits).
void requireSameScenarioDocument(const scenario::ScenarioDocument &a,
                                 const scenario::ScenarioDocument &b) {
  REQUIRE(a.name == b.name);
  REQUIRE(a.notes == b.notes);
  REQUIRE(a.seed == b.seed);
  REQUIRE(a.turnLimit == b.turnLimit);
  REQUIRE(a.blueprintPath == b.blueprintPath);
  REQUIRE(a.characters.size() == b.characters.size());
  for (std::size_t i = 0; i < a.characters.size(); ++i) {
    CAPTURE(i);
    REQUIRE(a.characters[i].name == b.characters[i].name);
    // Full explicitness (D8): every attribute and trait rides.
    REQUIRE(a.characters[i].attributes.bravery ==
            b.characters[i].attributes.bravery);
    REQUIRE(a.characters[i].attributes.intelligence ==
            b.characters[i].attributes.intelligence);
    REQUIRE(a.characters[i].attributes.awareness ==
            b.characters[i].attributes.awareness);
    REQUIRE(a.characters[i].attributes.strength ==
            b.characters[i].attributes.strength);
    REQUIRE(a.characters[i].attributes.agility ==
            b.characters[i].attributes.agility);
    REQUIRE(a.characters[i].attributes.stealth ==
            b.characters[i].attributes.stealth);
    REQUIRE(a.characters[i].attributes.leadership ==
            b.characters[i].attributes.leadership);
    REQUIRE(a.characters[i].personality.riskPreference ==
            b.characters[i].personality.riskPreference);
    REQUIRE(a.characters[i].personality.sociability ==
            b.characters[i].personality.sociability);
    REQUIRE(a.characters[i].personality.caution ==
            b.characters[i].personality.caution);
    REQUIRE(a.characters[i].personality.emotionalStability ==
            b.characters[i].personality.emotionalStability);
  }
  // SIM-106: the threat pool compares field by field like the character
  // pool (every field the writer emits — full explicitness, D8).
  REQUIRE(a.threats.size() == b.threats.size());
  for (std::size_t i = 0; i < a.threats.size(); ++i) {
    CAPTURE(i);
    const scenario::ThreatType &ta = a.threats[i];
    const scenario::ThreatType &tb = b.threats[i];
    REQUIRE(ta.name == tb.name);
    REQUIRE(ta.attributes.bravery == tb.attributes.bravery);
    REQUIRE(ta.attributes.intelligence == tb.attributes.intelligence);
    REQUIRE(ta.attributes.awareness == tb.attributes.awareness);
    REQUIRE(ta.attributes.strength == tb.attributes.strength);
    REQUIRE(ta.attributes.agility == tb.attributes.agility);
    REQUIRE(ta.attributes.stealth == tb.attributes.stealth);
    REQUIRE(ta.attributes.leadership == tb.attributes.leadership);
    REQUIRE(ta.capabilities.canAttack == tb.capabilities.canAttack);
    REQUIRE(ta.capabilities.canHide == tb.capabilities.canHide);
    REQUIRE(ta.capabilities.canRetreat == tb.capabilities.canRetreat);
    REQUIRE(ta.capabilities.canSearch == tb.capabilities.canSearch);
    REQUIRE(ta.capabilities.canGuard == tb.capabilities.canGuard);
    REQUIRE(ta.senses.vision == tb.senses.vision);
    REQUIRE(ta.senses.visionRange == tb.senses.visionRange);
    REQUIRE(ta.senses.hearing == tb.senses.hearing);
    REQUIRE(ta.senses.hearingRange == tb.senses.hearingRange);
    REQUIRE(ta.priorityScales.size() == tb.priorityScales.size());
    for (const auto &[name, scale] : ta.priorityScales) {
      const auto found = tb.priorityScales.find(name);
      REQUIRE(found != tb.priorityScales.end());
      REQUIRE(scale == found->second);
    }
    REQUIRE(ta.attack.damage == tb.attack.damage);
    REQUIRE(ta.attack.accuracy == tb.attack.accuracy);
  }
  REQUIRE(a.instances.size() == b.instances.size());
  for (std::size_t i = 0; i < a.instances.size(); ++i) {
    CAPTURE(i);
    const scenario::Instance &ia = a.instances[i];
    const scenario::Instance &ib = b.instances[i];
    REQUIRE(ia.name == ib.name);
    REQUIRE(ia.character == ib.character);
    // SIM-106: the kind key — exactly one of the two names the type.
    REQUIRE(ia.threat == ib.threat);
    REQUIRE(ia.room == ib.room);
    // Positions compare float-exactly by construction: the session stores
    // float (Vec2), the format stores double, and the reload maps back —
    // a position that is not exactly float-representable drifts on the
    // first crossing (inherent to the float world model; the shipped
    // scenarios use float-exact values).
    REQUIRE(ia.x == ib.x);
    REQUIRE(ia.y == ib.y);
    REQUIRE(ia.state.fear == ib.state.fear);
    REQUIRE(ia.state.health == ib.state.health);
    REQUIRE(ia.state.fatigue == ib.state.fatigue);
    REQUIRE(ia.objectives.size() == ib.objectives.size());
    for (std::size_t o = 0; o < ia.objectives.size(); ++o) {
      CAPTURE(o);
      const scenario::Objective &oa = ia.objectives[o];
      const scenario::Objective &ob = ib.objectives[o];
      REQUIRE(oa.label == ob.label);
      REQUIRE(oa.type == ob.type);
      REQUIRE(oa.target.kind == ob.target.kind);
      REQUIRE(oa.target.room == ob.target.room);
      REQUIRE(oa.target.x == ob.target.x);
      REQUIRE(oa.target.y == ob.target.y);
      REQUIRE(oa.target.instance == ob.target.instance);
    }
  }
  REQUIRE(a.assertions.size() == b.assertions.size());
  for (std::size_t i = 0; i < a.assertions.size(); ++i) {
    CAPTURE(i);
    REQUIRE(a.assertions[i].instance == b.assertions[i].instance);
    REQUIRE(a.assertions[i].objective == b.assertions[i].objective);
    REQUIRE(a.assertions[i].expect == b.assertions[i].expect);
  }
}

/// \brief Require two sessions' reflected cast identical (the round-trip's
/// session-side identity check: definitions, placements' specs, and the
/// held document's metadata).
void requireSameSessionCast(const SimSession &a, const SimSession &b) {
  REQUIRE(a.characterDefinitions().size() == b.characterDefinitions().size());
  for (std::size_t i = 0; i < a.characterDefinitions().size(); ++i) {
    CAPTURE(i);
    REQUIRE(a.characterDefinitions()[i].name ==
            b.characterDefinitions()[i].name);
    REQUIRE(a.characterDefinitions()[i].attributes ==
            b.characterDefinitions()[i].attributes);
    REQUIRE(a.characterDefinitions()[i].personality ==
            b.characterDefinitions()[i].personality);
  }
  // SIM-106: the threat pool compares field by field like the character
  // pool (the round-trip's session-side identity).
  REQUIRE(a.threatDefinitions().size() == b.threatDefinitions().size());
  for (std::size_t i = 0; i < a.threatDefinitions().size(); ++i) {
    CAPTURE(i);
    const ThreatDefinitionSpec &ta = a.threatDefinitions()[i];
    const ThreatDefinitionSpec &tb = b.threatDefinitions()[i];
    REQUIRE(ta.name == tb.name);
    REQUIRE(ta.attributes == tb.attributes);
    REQUIRE(ta.capabilities.canAttack == tb.capabilities.canAttack);
    REQUIRE(ta.capabilities.canHide == tb.capabilities.canHide);
    REQUIRE(ta.capabilities.canRetreat == tb.capabilities.canRetreat);
    REQUIRE(ta.capabilities.canSearch == tb.capabilities.canSearch);
    REQUIRE(ta.capabilities.canGuard == tb.capabilities.canGuard);
    REQUIRE(ta.senses.vision == tb.senses.vision);
    REQUIRE(ta.senses.visionRange == tb.senses.visionRange);
    REQUIRE(ta.senses.hearing == tb.senses.hearing);
    REQUIRE(ta.senses.hearingRange == tb.senses.hearingRange);
    REQUIRE(ta.priorityScale == tb.priorityScale);
    REQUIRE(ta.attack.damage == tb.attack.damage);
    REQUIRE(ta.attack.accuracy == tb.attack.accuracy);
  }
  REQUIRE(a.placements().size() == b.placements().size());
  for (std::size_t i = 0; i < a.placements().size(); ++i) {
    CAPTURE(i);
    const AgentPlacement &pa = a.placements()[i];
    const AgentPlacement &pb = b.placements()[i];
    REQUIRE(pa.label == pb.label);
    REQUIRE(pa.roomName == pb.roomName);
    REQUIRE(pa.position == pb.position);
    // SIM-106: the kind branch — each placement resolves its definition
    // name through its own pool (the format references types by name, D7;
    // the semantic cast is what must round-trip).
    REQUIRE(pa.isThreat == pb.isThreat);
    if (pa.isThreat) {
      REQUIRE(pa.definition < a.threatDefinitions().size());
      REQUIRE(pb.definition < b.threatDefinitions().size());
      REQUIRE(a.threatDefinitions()[pa.definition].name ==
              b.threatDefinitions()[pb.definition].name);
    } else {
      REQUIRE((pa.definition == kNoCharacterDefinition) ==
              (pb.definition == kNoCharacterDefinition));
      if (pa.definition != kNoCharacterDefinition) {
        REQUIRE(pa.definition < a.characterDefinitions().size());
        REQUIRE(pb.definition < b.characterDefinitions().size());
        REQUIRE(a.characterDefinitions()[pa.definition].name ==
                b.characterDefinitions()[pb.definition].name);
      }
    }
    REQUIRE(pa.seed.fear == pb.seed.fear);
    REQUIRE(pa.seed.health == pb.seed.health);
    REQUIRE(pa.seed.fatigue == pb.seed.fatigue);
    REQUIRE(pa.objectives.size() == pb.objectives.size());
    for (std::size_t o = 0; o < pa.objectives.size(); ++o) {
      CAPTURE(o);
      REQUIRE(pa.objectives[o].label == pb.objectives[o].label);
      REQUIRE(pa.objectives[o].type == pb.objectives[o].type);
      REQUIRE(pa.objectives[o].target.kind == pb.objectives[o].target.kind);
      REQUIRE(pa.objectives[o].target.room == pb.objectives[o].target.room);
      REQUIRE(pa.objectives[o].target.x == pb.objectives[o].target.x);
      REQUIRE(pa.objectives[o].target.y == pb.objectives[o].target.y);
      REQUIRE(pa.objectives[o].target.instance ==
              pb.objectives[o].target.instance);
    }
  }
  REQUIRE(a.scenario() != nullptr);
  REQUIRE(b.scenario() != nullptr);
  REQUIRE(a.scenario()->name == b.scenario()->name);
  REQUIRE(a.scenario()->notes == b.scenario()->notes);
  REQUIRE(a.scenario()->seed == b.scenario()->seed);
  REQUIRE(a.scenario()->turnLimit == b.scenario()->turnLimit);
}

/// \brief The brave-vs-timid pair (SIM-038 §8.1's comparison) as mutable
/// JSON, with its blueprint repointed at the absolute fixture path — the
/// same given objective for both, brave expecting completed and timid
/// rejected (the author's choice: the editor never guesses the outcome).
/// The M2 engine cannot produce the rejected verdict end-to-end (SIM-090's
/// finding) — what this fixture proves is the authoring workflow: the pair
/// exports to a valid scenario carrying the author's expectation.
nlohmann::json braveVsTimidJson() {
  nlohmann::json document;
  document["format"] = "barricade.scenario";
  document["version"] = 1;
  document["name"] = "brave-vs-timid";
  document["notes"] =
      "the same given objective; brave completes, timid rejects "
      "(the author's expectation)";
  document["seed"] = 7;
  document["run"] = {{"turnLimit", 60}};
  document["blueprint"] = {
      {"file",
       (std::filesystem::path(BARRICADE_FIXTURE_DIR) / "two_rooms_door.json")
           .string()}};
  const auto neutralAttributes = [] {
    return nlohmann::json{{"bravery", 50}, {"intelligence", 50},
                          {"awareness", 50}, {"strength", 50},
                          {"agility", 50}, {"stealth", 50},
                          {"leadership", 50}};
  };
  const auto neutralPersonality = [] {
    return nlohmann::json{{"riskPreference", 0}, {"sociability", 0},
                          {"caution", 0}, {"emotionalStability", 0}};
  };
  nlohmann::json brave = neutralAttributes();
  brave["bravery"] = 90;
  nlohmann::json braveMind = neutralPersonality();
  braveMind["riskPreference"] = 40;
  braveMind["caution"] = -40;
  braveMind["emotionalStability"] = 50;
  nlohmann::json timid = neutralAttributes();
  timid["bravery"] = 10;
  nlohmann::json timidMind = neutralPersonality();
  timidMind["riskPreference"] = -40;
  timidMind["sociability"] = 50;
  timidMind["caution"] = 80;
  timidMind["emotionalStability"] = -20;
  document["characters"] = nlohmann::json::array(
      {nlohmann::json{{"name", "brave"},
                      {"attributes", brave},
                      {"personality", braveMind}},
       nlohmann::json{{"name", "timid"},
                      {"attributes", timid},
                      {"personality", timidMind}},
       nlohmann::json{{"name", "companion"},
                      {"attributes", neutralAttributes()},
                      {"personality", neutralPersonality()}}});
  const auto moveEast = [] {
    return nlohmann::json{{"label", "move-east"},
                          {"type", "moveToLocation"},
                          {"target", {{"room", "east"}}}};
  };
  const auto freshState =
      nlohmann::json{{"fear", 0}, {"health", 100}, {"fatigue", 0}};
  document["instances"] = nlohmann::json::array(
      {nlohmann::json{
           {"name", "brave-1"}, {"character", "brave"}, {"room", "west"},
           {"position", {5.0, 5.0}}, {"state", freshState},
           {"objectives", nlohmann::json::array({moveEast()})}},
       nlohmann::json{
           {"name", "timid-1"}, {"character", "timid"}, {"room", "west"},
           {"position", {7.0, 5.0}}, {"state", freshState},
           {"objectives", nlohmann::json::array({moveEast()})}},
       nlohmann::json{
           {"name", "companion-1"}, {"character", "companion"},
           {"room", "west"}, {"position", {6.0, 6.0}}, {"state", freshState},
           {"objectives", nlohmann::json::array(
                              {nlohmann::json{{"label", "stay-put"},
                                              {"type", "stay"}}})}}});
  document["assertions"] = nlohmann::json::array(
      {nlohmann::json{{"check", "objectiveOutcome"},
                      {"instance", "brave-1"},
                      {"objective", "move-east"},
                      {"expect", "completed"}},
       nlohmann::json{{"check", "objectiveOutcome"},
                      {"instance", "timid-1"},
                      {"objective", "move-east"},
                      {"expect", "rejected"}}});
  return document;
}

} // namespace

TEST_CASE("scenario: the export round-trips — the exported file reloads to "
          "an identical session and the verdicts match",
          "[editor]") {
  const std::vector<std::string> paths = shippedScenarioPaths();
  REQUIRE(paths.size() >= 3); // The shipped three (the drift guard's floor).

  for (const std::string &path : paths) {
    CAPTURE(path);
    // SIM-106: threat scenarios round-trip like any other — the session
    // reflects both type pools, and the export writes both kinds'
    // instances (the SIM-105 skip is lifted; the helpers below compare
    // the threat fields field-by-field).
    // The session as authored: loaded, not even compiled — the export is
    // pure spec serialization (world-state facts are deliberately not
    // checked; the regression suite is the runner-side validator).
    SimSession source;
    REQUIRE(source.loadScenario(path).ok());
    const scenario::ScenarioDocument original = *source.scenario();

    // Export → save → the loader is the guard: a successful parse proves
    // the writer emitted exactly the schema's fields (the loader rejects
    // unknown fields fail-closed).
    const std::filesystem::path temp = scenarioTempPath("export-roundtrip");
    const ScenarioExportResult exported =
        source.exportScenario(temp.string(), original.blueprintPath);
    REQUIRE(exported.ok());
    std::string message;
    REQUIRE(saveScenarioFile(temp.string(), exported.document, message));

    // The blueprint reference rides relative (the D6 inverse — computed
    // against the save file's directory), and resolves back to the same
    // absolute blueprint on reload.
    std::ifstream raw(temp);
    REQUIRE(raw.good());
    nlohmann::json rawText;
    REQUIRE_NOTHROW(raw >> rawText);
    const std::string reference =
        rawText["blueprint"]["file"].get<std::string>();
    REQUIRE_FALSE(reference.empty());
    REQUIRE(reference != original.blueprintPath);

    // The reloaded document: identical to the original, field for field —
    // the blueprint reference included (D6 resolves it back).
    const scenario::LoadResult reloaded = scenario::loadScenarioFile(temp.string());
    REQUIRE(reloaded.ok());
    requireSameScenarioDocument(original, reloaded.document);

    // The reloaded session reflects the same cast and state.
    SimSession again;
    REQUIRE(again.loadScenario(temp.string()).ok());
    requireSameSessionCast(source, again);
    std::filesystem::remove(temp);
  }

  // A bare-filename save path resolves against the cwd (the documented
  // contract): the save directory is the parent of the *absolute* save
  // path, so an empty parent_path() never reaches absolute() (which
  // throws on the empty path and would refuse an otherwise-valid export).
  {
    SimSession session;
    REQUIRE(session.loadScenario(paths[0]).ok());
    const ScenarioExportResult bare =
        session.exportScenario("bare-save-name.json",
                               session.scenario()->blueprintPath);
    REQUIRE(bare.ok());
    REQUIRE_FALSE(bare.document.blueprintPath.empty());
  }
}

TEST_CASE("scenario: the round-trip verdicts match — the exported cast runs "
          "the same run",
          "[editor]") {
  // Every shipped scenario through both sessions: the source (as authored)
  // and the round-trip (export → save → reload), run to the limit and
  // evaluated — bit-identical verdicts, the authoring workflow's payoff
  // check (the docs' claim: every shipped scenario round-trips with
  // bit-identical verdicts).
  const std::vector<std::string> paths = shippedScenarioPaths();
  REQUIRE(paths.size() >= 3); // The shipped three (the drift guard's floor).

  for (const std::string &path : paths) {
    CAPTURE(path);
    // SIM-106: threat scenarios round-trip their verdicts like any other
    // (the SIM-105 skip is lifted).
    SimSession source;
    REQUIRE(source.loadScenario(path).ok());
    const scenario::ScenarioDocument original = *source.scenario();

    const std::filesystem::path temp = scenarioTempPath("export-verdicts");
    const ScenarioExportResult exported =
        source.exportScenario(temp.string(), original.blueprintPath);
    REQUIRE(exported.ok());
    std::string message;
    REQUIRE(saveScenarioFile(temp.string(), exported.document, message));

    SimSession again;
    REQUIRE(again.loadScenario(temp.string()).ok());
    std::filesystem::remove(temp);

    // Both sessions: the same blueprint, the same run.
    EditBuffer bufferA;
    REQUIRE(loadBlueprintFile(source.scenario()->blueprintPath, bufferA).ok);
    source.apply(bufferA);
    EditBuffer bufferB;
    REQUIRE(loadBlueprintFile(again.scenario()->blueprintPath, bufferB).ok);
    again.apply(bufferB);
    REQUIRE(source.runScenarioToLimit() == Status::kOk);
    REQUIRE(again.runScenarioToLimit() == Status::kOk);
    REQUIRE(source.turnCount() == again.turnCount());

    const std::vector<scenario::AssertionResult> verdictsA =
        source.evaluateScenario();
    const std::vector<scenario::AssertionResult> verdictsB =
        again.evaluateScenario();
    REQUIRE(verdictsA.size() == verdictsB.size());
    REQUIRE_FALSE(verdictsA.empty());
    for (std::size_t i = 0; i < verdictsA.size(); ++i) {
      CAPTURE(i);
      REQUIRE(verdictsA[i].instance == verdictsB[i].instance);
      REQUIRE(verdictsA[i].objective == verdictsB[i].objective);
      REQUIRE(verdictsA[i].expect == verdictsB[i].expect);
      REQUIRE(verdictsA[i].passed == verdictsB[i].passed);
      REQUIRE(verdictsA[i].detail == verdictsB[i].detail);
      // The shipped scenario holds (SIM-088's pin) — both sessions agree
      // on the verdict, and the verdict is a pass.
      REQUIRE(verdictsA[i].passed);
    }
  }
}

TEST_CASE("scenario: the authored brave-vs-timid pair exports to a valid "
          "rejected-expecting scenario",
          "[editor]") {
  // The issue's acceptance criterion: the pair becomes a designer
  // workflow — the fixture stands in for the authored cast, the export
  // carries the author's expectations (completed / rejected — the editor
  // never guesses), and the file loads: valid, fail-closed.
  const nlohmann::json document = braveVsTimidJson();
  const std::filesystem::path source = scenarioTempPath("brave-timid-source");
  writeScenario(document, source);

  SimSession session;
  REQUIRE(session.loadScenario(source.string()).ok());
  const scenario::ScenarioDocument original = *session.scenario();

  const std::filesystem::path temp = scenarioTempPath("brave-timid-export");
  const ScenarioExportResult exported =
      session.exportScenario(temp.string(), original.blueprintPath);
  REQUIRE(exported.ok());
  std::string message;
  REQUIRE(saveScenarioFile(temp.string(), exported.document, message));
  std::filesystem::remove(source);

  // The exported document carries the author's expectations and the full
  // cast (the D8 explicitness: the brave/timid difference rides).
  REQUIRE(exported.document.characters.size() == 3);
  REQUIRE(exported.document.characters[0].attributes.bravery == 90);
  REQUIRE(exported.document.characters[1].attributes.bravery == 10);
  REQUIRE(exported.document.assertions.size() == 2);
  REQUIRE(exported.document.assertions[0].expect ==
          scenario::Outcome::kCompleted);
  REQUIRE(exported.document.assertions[1].expect ==
          scenario::Outcome::kRejected);

  // The writer's vocabulary, verbatim in the file's text (the schema
  // strings the loader reads — a reword is a format change).
  std::ifstream raw(temp);
  REQUIRE(raw.good());
  nlohmann::json rawText;
  REQUIRE_NOTHROW(raw >> rawText);
  REQUIRE(rawText["assertions"][1]["expect"].get<std::string>() == "rejected");
  REQUIRE(rawText["assertions"][0]["expect"].get<std::string>() == "completed");
  REQUIRE(rawText["characters"][0]["attributes"]["bravery"].get<int>() == 90);
  REQUIRE(rawText["characters"][1]["attributes"]["bravery"].get<int>() == 10);

  // The file loads — the fail-closed loader accepts what the writer
  // emitted — and the rejected expectation survives the round-trip.
  const scenario::LoadResult reloaded =
      scenario::loadScenarioFile(temp.string());
  REQUIRE(reloaded.ok());
  REQUIRE(reloaded.document.assertions.size() == 2);
  REQUIRE(reloaded.document.assertions[1].instance == "timid-1");
  REQUIRE(reloaded.document.assertions[1].expect ==
          scenario::Outcome::kRejected);

  // The reloaded session reflects the pair.
  SimSession again;
  REQUIRE(again.loadScenario(temp.string()).ok());
  REQUIRE(again.characterDefinitions().size() == 3);
  REQUIRE(again.scenario()->assertions.size() == 2);
  REQUIRE(again.scenario()->assertions[1].expect ==
          scenario::Outcome::kRejected);
  std::filesystem::remove(temp);
}

TEST_CASE("scenario: the export refuses what the format cannot carry",
          "[editor]") {
  const std::string completedMove =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();
  const std::string blueprint =
      (std::filesystem::path(BARRICADE_FIXTURE_DIR) / "two_rooms_door.json")
          .string();

  // No scenario: the format's expectation side is scenario-side content —
  // the manual-placement workflow (no objectives) cannot fill it.
  {
    SimSession fresh;
    const ScenarioExportResult result =
        fresh.exportScenario("/tmp/never-written.json", blueprint);
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.errors.size() == 1);
    REQUIRE(result.errors[0].find("no loaded scenario") != std::string::npos);
  }

  // No blueprint file: save the blueprint first (the issue's rule).
  {
    SimSession session;
    REQUIRE(session.loadScenario(completedMove).ok());
    const ScenarioExportResult result =
        session.exportScenario("/tmp/never-written.json", std::string());
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.errors.size() == 1);
    REQUIRE(result.errors[0].find("no blueprint file") != std::string::npos);
  }

  // Duplicate character names: the session allows them, the format
  // refuses — rename one first.
  {
    SimSession session;
    REQUIRE(session.loadScenario(completedMove).ok());
    const std::array<AttributeValue, kAttributeCount>
        neutralAttributes{{50, 50, 50, 50, 50, 50, 50}};
    const std::array<PersonalityTendency, kPersonalityTraitCount>
        neutralTraits{{0, 0, 0, 0}};
    REQUIRE(session.addCharacterDefinition("scout", neutralAttributes,
                                           neutralTraits)
            .has_value());
    const ScenarioExportResult result =
        session.exportScenario("/tmp/never-written.json", blueprint);
    REQUIRE_FALSE(result.ok());
    bool sawDuplicate = false;
    for (const std::string &error : result.errors) {
      sawDuplicate |=
          error.find("duplicate character name") != std::string::npos;
    }
    REQUIRE(sawDuplicate);
  }

  // An empty assertion list: the format requires at least one (reachable
  // through the authoring mutator — remove them all).
  {
    SimSession session;
    REQUIRE(session.loadScenario(completedMove).ok());
    while (!session.scenario()->assertions.empty()) {
      REQUIRE(session.removeScenarioAssertion(0) == Status::kOk);
    }
    const ScenarioExportResult result =
        session.exportScenario("/tmp/never-written.json", blueprint);
    REQUIRE_FALSE(result.ok());
    bool sawEmpty = false;
    for (const std::string &error : result.errors) {
      sawEmpty |= error.find("at least one assertion") != std::string::npos;
    }
    REQUIRE(sawEmpty);
  }

  // A dangling assertion: the placement is gone (removeAgent), the held
  // document does not edit (the SIM-089 posture) — the loader would
  // refuse, so the export refuses.
  {
    SimSession session;
    REQUIRE(session.loadScenario(completedMove).ok());
    REQUIRE(session.removeAgent(0) == Status::kOk);
    const ScenarioExportResult result =
        session.exportScenario("/tmp/never-written.json", blueprint);
    REQUIRE_FALSE(result.ok());
    bool sawDangling = false;
    for (const std::string &error : result.errors) {
      sawDangling |= error.find("matches no placement") != std::string::npos;
    }
    REQUIRE(sawDangling);
  }

  // Authored relationships: the format carries none, and a file that
  // silently dropped them would misrepresent the run (D8's
  // self-contained-evidence rule) — the export refuses rather than
  // truncates.
  {
    const nlohmann::json document = braveVsTimidJson();
    const std::filesystem::path source =
        scenarioTempPath("refuse-relationships-source");
    writeScenario(document, source);
    SimSession session;
    REQUIRE(session.loadScenario(source.string()).ok());
    EditBuffer buffer;
    REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
    session.apply(buffer);
    std::filesystem::remove(source);
    // The pair applies through the module's single write path (both
    // endpoints spawned — the strict contract).
    REQUIRE(session.setRelationship(0, 1, RelationshipDimension::kFriendship,
                                    10) == Status::kOk);
    const ScenarioExportResult result =
        session.exportScenario("/tmp/never-written.json",
                               session.scenario()->blueprintPath);
    REQUIRE_FALSE(result.ok());
    bool sawRelationships = false;
    for (const std::string &error : result.errors) {
      sawRelationships |=
          error.find("carries no relationships") != std::string::npos;
    }
    REQUIRE(sawRelationships);
  }

  // A dangling follow target: the followed placement is gone, the
  // following spec keeps its reference — the runner's world-build errors
  // on it ("unknown follow target"), so the writer never emits one.
  {
    nlohmann::json document = braveVsTimidJson();
    // The companion follows brave-1 (the loader accepts the reference;
    // only the runner's build enforces it).
    document["instances"][2]["objectives"] = nlohmann::json::array(
        {nlohmann::json{{"label", "follow-brave"},
                        {"type", "follow"},
                        {"target", {{"instance", "brave-1"}}}}});
    const std::filesystem::path source =
        scenarioTempPath("refuse-follow-source");
    writeScenario(document, source);
    SimSession session;
    REQUIRE(session.loadScenario(source.string()).ok());
    REQUIRE(session.removeAgent(0) == Status::kOk); // brave-1 is gone.
    std::filesystem::remove(source);
    const ScenarioExportResult result =
        session.exportScenario("/tmp/never-written.json",
                               session.scenario()->blueprintPath);
    REQUIRE_FALSE(result.ok());
    bool sawFollow = false;
    for (const std::string &error : result.errors) {
      sawFollow |= error.find("unknown follow target") != std::string::npos;
    }
    REQUIRE(sawFollow);
  }
}

TEST_CASE("scenario: the authoring mutators validate, and their edits ride "
          "the export",
          "[editor]") {
  const std::string completedMove =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();
  const std::string blueprint =
      (std::filesystem::path(BARRICADE_FIXTURE_DIR) / "two_rooms_door.json")
          .string();

  // Fail-safe without a scenario: every mutator refuses, nothing touched.
  {
    SimSession fresh;
    REQUIRE(fresh.addScenarioAssertion({"scout-1", "move-east",
                                        scenario::Outcome::kCompleted}) ==
            Status::kFailure);
    REQUIRE(fresh.removeScenarioAssertion(0) == Status::kFailure);
    REQUIRE(fresh.setScenarioSeed(9) == Status::kFailure);
    REQUIRE(fresh.setScenarioTurnLimit(500) == Status::kFailure);
  }

  SimSession session;
  REQUIRE(session.loadScenario(completedMove).ok());
  REQUIRE(session.scenario()->assertions.size() == 1);

  // The add form validates against the current placements: the instance
  // names a placement, the objective a label that placement holds.
  REQUIRE(session.addScenarioAssertion({"ghost", "move-east",
                                        scenario::Outcome::kCompleted}) ==
          Status::kFailure);
  REQUIRE(session.addScenarioAssertion({"scout-1", "nope",
                                        scenario::Outcome::kCompleted}) ==
          Status::kFailure);
  REQUIRE(session.scenario()->assertions.size() == 1); // Nothing appended.

  // The valid add joins the held document — the run and evaluate surfaces
  // read it live.
  REQUIRE(session.addScenarioAssertion({"scout-1", "move-east",
                                        scenario::Outcome::kNoPlan}) ==
          Status::kOk);
  REQUIRE(session.scenario()->assertions.size() == 2);
  REQUIRE(session.scenario()->assertions[1].expect ==
          scenario::Outcome::kNoPlan);

  // Remove: out of range refuses; the valid removal leaves the list.
  REQUIRE(session.removeScenarioAssertion(99) == Status::kFailure);
  REQUIRE(session.removeScenarioAssertion(1) == Status::kOk);
  REQUIRE(session.scenario()->assertions.size() == 1);

  // Seed and turn limit: validate-once (the loader's range, never
  // clamped), and the edits ride the export.
  REQUIRE(session.setScenarioTurnLimit(0) == Status::kFailure);
  REQUIRE(session.setScenarioTurnLimit(1000001) == Status::kFailure);
  REQUIRE(session.scenario()->turnLimit == 300); // Untouched.
  REQUIRE(session.setScenarioTurnLimit(500) == Status::kOk);
  REQUIRE(session.scenario()->turnLimit == 500);
  REQUIRE(session.setScenarioSeed(9) == Status::kOk);
  REQUIRE(session.scenario()->seed == 9);

  const ScenarioExportResult exported =
      session.exportScenario("/tmp/never-written.json", blueprint);
  REQUIRE(exported.ok());
  REQUIRE(exported.document.seed == 9);
  REQUIRE(exported.document.turnLimit == 500);
  REQUIRE(exported.document.assertions.size() == 1);
  REQUIRE(exported.document.assertions[0].expect ==
          scenario::Outcome::kCompleted);
}

TEST_CASE("scenario: authoring begins from a fresh empty document the "
          "metadata mutators land on",
          "[editor]") {
  const std::string completedMove =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();
  const std::string blueprint =
      (std::filesystem::path(BARRICADE_FIXTURE_DIR) / "two_rooms_door.json")
          .string();

  // Fail-safe without a document: the metadata mutators refuse, nothing
  // touched.
  {
    SimSession fresh;
    REQUIRE(fresh.setScenarioName("ghost") == Status::kFailure);
    REQUIRE(fresh.setScenarioNotes("ghost") == Status::kFailure);
  }

  SimSession session;
  REQUIRE(session.loadScenario(completedMove).ok());
  REQUIRE(session.scenario() != nullptr);
  REQUIRE_FALSE(session.placements().empty());

  // Authoring begins: the loaded scenario and its cast drop; a fresh
  // empty document is held with the session's defaults.
  session.beginScenarioAuthoring();
  REQUIRE(session.scenario() != nullptr);
  REQUIRE(session.scenario()->name.empty());
  REQUIRE(session.scenario()->notes.empty());
  REQUIRE(session.scenario()->seed == kDefaultSimulationSeed);
  REQUIRE(session.scenario()->turnLimit == 300);
  REQUIRE(session.scenario()->characters.empty());
  REQUIRE(session.scenario()->instances.empty());
  REQUIRE(session.scenario()->assertions.empty());
  REQUIRE(session.placements().empty());

  // The metadata mutators land on the fresh document.
  REQUIRE(session.setScenarioName("my scenario") == Status::kOk);
  REQUIRE(session.scenario()->name == "my scenario");
  REQUIRE(session.setScenarioNotes("a from-scratch run") == Status::kOk);
  REQUIRE(session.scenario()->notes == "a from-scratch run");

  // The export reads the held document: the gate passes (no "no loaded
  // scenario" refusal), the format's requirements still bind on the
  // empty cast, the default turn limit rides in range, and the authored
  // metadata rides the refusal's payload.
  const ScenarioExportResult exported =
      session.exportScenario("/tmp/never-written.json", blueprint);
  REQUIRE_FALSE(exported.ok());
  bool sawCharacter = false, sawInstance = false, sawAssertion = false,
       sawNoScenario = false, sawTurnLimit = false;
  for (const std::string &error : exported.errors) {
    sawCharacter =
        sawCharacter || error.find("at least one character") != std::string::npos;
    sawInstance =
        sawInstance || error.find("at least one instance") != std::string::npos;
    sawAssertion =
        sawAssertion || error.find("at least one assertion") != std::string::npos;
    sawNoScenario =
        sawNoScenario || error.find("no loaded scenario") != std::string::npos;
    sawTurnLimit =
        sawTurnLimit || error.find("out of range") != std::string::npos;
  }
  REQUIRE(sawCharacter);
  REQUIRE(sawInstance);
  REQUIRE(sawAssertion);
  REQUIRE_FALSE(sawNoScenario); // The held document satisfies the gate.
  REQUIRE_FALSE(sawTurnLimit);  // The 300 default is loader-valid.
  REQUIRE(exported.document.name == "my scenario");
  REQUIRE(exported.document.notes == "a from-scratch run");
  REQUIRE(exported.document.seed == kDefaultSimulationSeed);
  REQUIRE(exported.document.turnLimit == 300);

  // Reset drops the authored document: the mutators refuse again.
  session.reset();
  REQUIRE(session.scenario() == nullptr);
  REQUIRE(session.setScenarioName("ghost") == Status::kFailure);
}

TEST_CASE("session: the objective mutators validate against the loader's "
          "contract and author the spec",
          "[editor]") {
  const std::string completedMove =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();

  SimSession session;
  REQUIRE(session.loadScenario(completedMove).ok());
  // Unspawned (no world yet): the spec-only surface.
  REQUIRE(session.placements().size() == 1);
  REQUIRE_FALSE(session.placements()[0].spawned);
  REQUIRE(session.placements()[0].objectives.size() == 1);

  // Out-of-range placements refuse.
  const scenario::Objective probe{"probe", scenario::ObjectiveKind::kStay,
                                  scenario::Target{}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 99, probe) ==
          Status::kFailure);

  // The label: non-empty, unique within the instance.
  const scenario::Objective emptyLabel{"", scenario::ObjectiveKind::kStay,
                                       scenario::Target{}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, emptyLabel) ==
          Status::kFailure);
  const scenario::Objective dupe{"move-east", scenario::ObjectiveKind::kStay,
                                 scenario::Target{}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, dupe) ==
          Status::kFailure);
  REQUIRE(session.placements()[0].objectives.size() == 1); // Nothing appended.

  // The type: the closed five-kind vocabulary (a cast garbage cannot
  // ride).
  const scenario::Objective garbage{"garbage",
                                    static_cast<scenario::ObjectiveKind>(9),
                                    scenario::Target{}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, garbage) ==
          Status::kFailure);

  // The pairing: targetPairsWithType, mirrored exactly (moveToLocation
  // takes a room; a kNone target is unpaired).
  const scenario::Objective mismatch{"mismatch",
                                     scenario::ObjectiveKind::kMoveToLocation,
                                     scenario::Target{}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, mismatch) ==
          Status::kFailure);
  REQUIRE(session.placements()[0].objectives.size() == 1);

  // The valid authoring joins the spec — unspawned, so spec-only: the
  // objective lands at the next compile (no mirror, no id slots).
  const scenario::Objective hold{"hold", scenario::ObjectiveKind::kStay,
                                 scenario::Target{}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, hold) ==
          Status::kOk);
  REQUIRE(session.placements()[0].objectives.size() == 2);
  REQUIRE(session.placements()[0].objectives[1].label == "hold");
  REQUIRE(session.placements()[0].objectiveIds.empty());

  // SIM-108: hide joins the pairing table exactly like stay — the range
  // check widens to kMoveToLocation..kHide (five kinds), and kHide pairs
  // with kNone only: every other target shape refuses, nothing appended.
  const scenario::Objective hideRoom{"hide-room",
                                     scenario::ObjectiveKind::kHide,
                                     scenario::Target{.kind = scenario::TargetKind::kRoom,
                                                      .room = "east",
                                                      .instance = ""}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, hideRoom) ==
          Status::kFailure);
  const scenario::Objective hidePoint{"hide-point",
                                      scenario::ObjectiveKind::kHide,
                                      scenario::Target{.kind = scenario::TargetKind::kPoint,
                                                       .room = "",
                                                       .x = 1.0,
                                                       .y = 2.0,
                                                       .instance = ""}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, hidePoint) ==
          Status::kFailure);
  const scenario::Objective hideInstance{"hide-instance",
                                         scenario::ObjectiveKind::kHide,
                                         scenario::Target{
                                             .kind = scenario::TargetKind::kInstance,
                                             .room = "",
                                             .instance = "scout-1"}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, hideInstance) ==
          Status::kFailure);
  REQUIRE(session.placements()[0].objectives.size() == 2);

  // The valid hide authoring joins the spec like stay's does: kHide with
  // the default (kNone) target.
  const scenario::Objective lurk{"lurk", scenario::ObjectiveKind::kHide,
                                 scenario::Target{}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, lurk) ==
          Status::kOk);
  REQUIRE(session.placements()[0].objectives.size() == 3);
  REQUIRE(session.placements()[0].objectives[2].label == "lurk");
  REQUIRE(session.placements()[0].objectives[2].type ==
          scenario::ObjectiveKind::kHide);
  REQUIRE(session.placements()[0].objectives[2].target.kind ==
          scenario::TargetKind::kNone);
  REQUIRE(session.placements()[0].objectiveIds.empty());

  // Out-of-range objective indexes refuse on removal, nothing removed.
  REQUIRE(session.removePlacementObjective(99, 0) == Status::kFailure);
  REQUIRE(session.removePlacementObjective(0, 99) == Status::kFailure);
  REQUIRE(session.placements()[0].objectives.size() == 3);
}

TEST_CASE("scenario: a hide objective round-trips through the export",
          "[editor]") {
  // SIM-108: the writer mirrors the loader for the fifth kind — "hide" as
  // the type name, the "target" key omitted for the kNone target (stay's
  // rule, one switch), and the reload reflects kHide / kNone. The shipped
  // scenarios are the ground truth for the round-trip (SIM-091); none
  // authors a hide yet, so this pins the writer's hide branch directly.
  const std::string completedMove =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();

  SimSession session;
  REQUIRE(session.loadScenario(completedMove).ok());

  // Author the hide objective (unspawned: spec-only, the mutator's path).
  const scenario::Objective lurk{"lurk", scenario::ObjectiveKind::kHide,
                                 scenario::Target{}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, lurk) ==
          Status::kOk);

  // Export → save → the raw text: the type name is "hide" and the target
  // key is absent — the file the fail-closed loader would refuse on a
  // stray target, written the way the schema asks.
  const std::filesystem::path temp = scenarioTempPath("hide-roundtrip");
  const ScenarioExportResult exported =
      session.exportScenario(temp.string(),
                             session.scenario()->blueprintPath);
  REQUIRE(exported.ok());
  std::string message;
  REQUIRE(saveScenarioFile(temp.string(), exported.document, message));

  std::ifstream raw(temp);
  REQUIRE(raw.good());
  nlohmann::json rawText;
  REQUIRE_NOTHROW(raw >> rawText);
  const nlohmann::json &authored =
      rawText["instances"][0]["objectives"][1];
  REQUIRE(authored["label"].get<std::string>() == "lurk");
  REQUIRE(authored["type"].get<std::string>() == "hide");
  REQUIRE_FALSE(authored.contains("target"));

  // The reload: kHide with a kNone target — the loader's optional-target
  // path for hide, the mirror of the writer's omission.
  const scenario::LoadResult reloaded =
      scenario::loadScenarioFile(temp.string());
  REQUIRE(reloaded.ok());
  REQUIRE(reloaded.document.instances[0].objectives.size() == 2);
  REQUIRE(reloaded.document.instances[0].objectives[1].label == "lurk");
  REQUIRE(reloaded.document.instances[0].objectives[1].type ==
          scenario::ObjectiveKind::kHide);
  REQUIRE(reloaded.document.instances[0].objectives[1].target.kind ==
          scenario::TargetKind::kNone);

  // The reloaded session reflects the same cast as the authoring one.
  SimSession again;
  REQUIRE(again.loadScenario(temp.string()).ok());
  requireSameSessionCast(session, again);

  std::filesystem::remove(temp);
}

TEST_CASE("scenario: an authored objective mirrors the spawned world, and "
          "removal unwinds it",
          "[editor]") {
  const std::string completedMove =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();

  SimSession session;
  REQUIRE(session.loadScenario(completedMove).ok());
  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);
  REQUIRE(session.placements()[0].spawned);
  REQUIRE(session.holdings(0)->heldCount() == 1);

  // A valid authoring inserts into the manager now: the spec and the live
  // set agree immediately, and the issued id lands in the index-parallel
  // slot.
  const scenario::Objective headEast{
      "head-east", scenario::ObjectiveKind::kMoveToLocation,
      scenario::Target{.kind = scenario::TargetKind::kRoom, .room = "west",
                       .instance = ""}};
  REQUIRE(session.addPlacementObjective(buffer, 0, headEast) == Status::kOk);
  REQUIRE(session.placements()[0].objectives.size() == 2);
  REQUIRE(session.placements()[0].objectiveIds.size() == 2);
  REQUIRE(session.placements()[0].objectiveIds[1].valid());
  REQUIRE(session.holdings(0)->heldCount() == 2);
  REQUIRE(session.placements()[0].objectiveError.empty());

  // An unknown-room target keeps and flags: the spec holds it, the flag
  // names it, the id slot stays invalid, and the rest of the set stands.
  const scenario::Objective ghost{
      "ghost-room", scenario::ObjectiveKind::kMoveToLocation,
      scenario::Target{.kind = scenario::TargetKind::kRoom, .room = "nowhere",
                       .instance = ""}};
  REQUIRE(session.addPlacementObjective(buffer, 0, ghost) == Status::kOk);
  REQUIRE(session.placements()[0].objectives.size() == 3);
  REQUIRE_FALSE(session.placements()[0].objectiveIds[2].valid());
  REQUIRE(session.holdings(0)->heldCount() == 2); // The rest of the set stands.
  REQUIRE(session.placements()[0].objectiveError.find("unknown target room") !=
          std::string::npos);

  // A valid authoring still inserts while the flag stands (first failure
  // wins — the flag keeps naming the unknown-room objective).
  const scenario::Objective overlook{
      "overlook", scenario::ObjectiveKind::kInvestigate,
      scenario::Target{.kind = scenario::TargetKind::kPoint, .room = "",
                       .x = 12.0, .y = 3.0, .instance = ""}};
  REQUIRE(session.addPlacementObjective(buffer, 0, overlook) == Status::kOk);
  REQUIRE(session.placements()[0].objectiveIds[3].valid());
  REQUIRE(session.holdings(0)->heldCount() == 3);
  REQUIRE(session.placements()[0].objectiveError.find("ghost-room") !=
          std::string::npos);

  // Removal unwinds: the flagged spec entry leaves (and the flag with it —
  // it named the removed objective); the un-issued id had no holding.
  REQUIRE(session.removePlacementObjective(0, 2) == Status::kOk);
  REQUIRE(session.placements()[0].objectives.size() == 3);
  REQUIRE(session.placements()[0].objectiveIds.size() == 3);
  REQUIRE(session.placements()[0].objectiveError.empty());
  REQUIRE(session.holdings(0)->heldCount() == 3);

  // Removing an issued holding abandons it — the manager's set shrinks.
  REQUIRE(session.removePlacementObjective(0, 0) == Status::kOk); // move-east.
  REQUIRE(session.placements()[0].objectives.size() == 2);
  REQUIRE(session.holdings(0)->heldCount() == 2);

  // Emptying the spec: the flag's documented invariant (holds none — the
  // record empties with it), and the manager's set empties too —
  // erase-on-empty makes a holding-less set not exist in storage, so
  // findSet answers null ("holds nothing" and "no entry" are the same
  // fact).
  REQUIRE(session.removePlacementObjective(0, 0) == Status::kOk); // head-east.
  REQUIRE(session.removePlacementObjective(0, 0) == Status::kOk); // overlook.
  REQUIRE(session.placements()[0].objectives.empty());
  REQUIRE(session.placements()[0].objectiveError.empty());
  REQUIRE(session.holdings(0) == nullptr);
}

TEST_CASE("scenario: an unspawned authoring lands at the next compile",
          "[editor]") {
  const std::string completedMove =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();

  SimSession session;
  REQUIRE(session.loadScenario(completedMove).ok());
  // Unspawned: no world yet — the authoring is spec-only.
  REQUIRE_FALSE(session.placements()[0].spawned);
  const scenario::Objective look{
      "look", scenario::ObjectiveKind::kInvestigate,
      scenario::Target{.kind = scenario::TargetKind::kPoint, .room = "",
                       .x = 15.0, .y = 5.0, .instance = ""}};
  REQUIRE(session.addPlacementObjective(EditBuffer{}, 0, look) ==
          Status::kOk);
  REQUIRE(session.placements()[0].objectives.size() == 2);
  REQUIRE(session.placements()[0].objectiveIds.empty()); // No mirror.

  EditBuffer buffer;
  REQUIRE(loadBlueprintFile(session.scenario()->blueprintPath, buffer).ok);
  session.apply(buffer);
  REQUIRE(session.placements()[0].spawned);
  // The compile re-issued both objectives from the spec — the fresh-run
  // model, the authored one indistinguishable from the loaded one.
  REQUIRE(session.holdings(0)->heldCount() == 2);
  REQUIRE(session.placements()[0].objectiveIds.size() == 2);
  REQUIRE(session.placements()[0].objectiveIds[0].valid());
  REQUIRE(session.placements()[0].objectiveIds[1].valid());
  REQUIRE(session.placements()[0].objectiveError.empty());
}

TEST_CASE("scenario: removing the followed instance refuses the export's "
          "dangling follow",
          "[editor]") {
  const std::filesystem::path temp = scenarioTempPath("dangling-follow");
  nlohmann::json document = completedMoveJson();
  const std::string followed =
      document["instances"][0]["name"].get<std::string>();

  // A second instance that follows the first.
  nlohmann::json buddy = nlohmann::json::object();
  buddy["name"] = "buddy";
  buddy["character"] = document["instances"][0]["character"];
  buddy["room"] = document["instances"][0]["room"];
  buddy["position"] = {1.0, 1.0};
  buddy["state"] = document["instances"][0]["state"];
  buddy["objectives"] = nlohmann::json::array();
  buddy["objectives"].push_back({{"label", "stick"},
                                 {"type", "follow"},
                                 {"target", {{"instance", followed}}}});
  document["instances"].push_back(buddy);
  writeScenario(document, temp);

  SimSession session;
  REQUIRE(session.loadScenario(temp.string()).ok());
  REQUIRE(session.placements().size() == 2);

  // The followed placement goes; the following spec keeps its reference —
  // the held-document posture (the document does not edit on removal).
  REQUIRE(session.removeAgent(0) == Status::kOk);
  REQUIRE(session.placements().size() == 1);
  REQUIRE(session.placements()[0].label == "buddy");

  // The export refuses the dangling follow — and the assertion that named
  // the removed instance (both reachable through removeAgent; the export
  // never emits a scenario the suite cannot run).
  const ScenarioExportResult exported = session.exportScenario(
      "/tmp/never-written.json", session.scenario()->blueprintPath);
  REQUIRE_FALSE(exported.ok());
  bool sawFollow = false, sawAssertion = false;
  for (const std::string &error : exported.errors) {
    sawFollow =
        sawFollow || error.find("unknown follow target") != std::string::npos;
    sawAssertion =
        sawAssertion || error.find("matches no placement") != std::string::npos;
  }
  REQUIRE(sawFollow);
  REQUIRE(sawAssertion);

  std::filesystem::remove(temp);
}

TEST_CASE("scenario: from-scratch authoring round-trips end to end",
          "[editor]") {
  // SIM-096's whole path: New Scenario → save blueprint → place + define +
  // objectives + seed + assertions → Save Scenario → the file reloads to
  // an identical document and cast, and the reloaded cast runs to
  // bit-identical verdicts.
  SimSession session;
  session.beginScenarioAuthoring();
  REQUIRE(session.scenario() != nullptr);
  REQUIRE(session.scenario()->instances.empty());
  REQUIRE(session.characterDefinitions().empty());

  // The author's metadata.
  REQUIRE(session.setScenarioName("from-scratch-roundtrip") == Status::kOk);
  REQUIRE(session.setScenarioNotes("authored end to end (SIM-096)") ==
          Status::kOk);
  REQUIRE(session.setScenarioSeed(7) == Status::kOk);
  REQUIRE(session.setScenarioTurnLimit(300) == Status::kOk);

  // A two-room blueprint (west + east, a door on the shared edge), saved
  // first — the scenario references the blueprint by path, so the file
  // must exist before the export resolves the reference.
  EditBuffer buffer;
  buffer.addRoom("west", square(0, 0, 10, 10));
  buffer.addRoom("east", square(10, 0, 10, 10));
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok);
  const std::filesystem::path blueprintPath =
      scenarioTempPath("from-scratch-blueprint");
  std::string message;
  REQUIRE(saveBlueprintFile(blueprintPath.string(), buffer, message));

  // Define the character, then compile: apply registers the definition
  // into the fresh world (definitionIds_), so placeAgent can spawn from
  // it — the ordering the session's contract demands.
  const std::array<AttributeValue, kAttributeCount> neutralAttributes{
      {50, 50, 50, 50, 50, 50, 50}};
  const std::array<PersonalityTendency, kPersonalityTraitCount>
      neutralTraits{{0, 0, 0, 0}};
  const std::optional<std::size_t> scout =
      session.addCharacterDefinition("scout", neutralAttributes,
                                     neutralTraits);
  REQUIRE(scout.has_value());
  session.apply(buffer);

  // Place the agent in west on the authored definition: the placement
  // carries the room name the blueprint issued (SIM-096's fix), so the
  // export can name its room.
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "scout-1", *scout)));
  REQUIRE(session.placements()[0].roomName == "west");

  // The objective: move to east.
  scenario::Target moveTarget;
  moveTarget.kind = scenario::TargetKind::kRoom;
  moveTarget.room = "east";
  const scenario::Objective moveEast{"move-east",
                                     scenario::ObjectiveKind::kMoveToLocation,
                                     moveTarget};
  REQUIRE(session.addPlacementObjective(buffer, 0, moveEast) ==
          Status::kOk);

  // The seeded state (a mild, non-default seed — the spec carries it).
  AgentStateSeed seed;
  seed.fear = 20;
  seed.health = 80;
  seed.fatigue = 5;
  REQUIRE(session.seedState(0, seed) == Status::kOk);

  // The assertion (the placement now holds the objective it names).
  REQUIRE(session.addScenarioAssertion({"scout-1", "move-east",
                                        scenario::Outcome::kCompleted}) ==
          Status::kOk);

  // Save Scenario.
  const std::filesystem::path savePath =
      scenarioTempPath("from-scratch-scenario");
  const ScenarioExportResult exported =
      session.exportScenario(savePath.string(), blueprintPath.string());
  REQUIRE(exported.ok());
  REQUIRE(saveScenarioFile(savePath.string(), exported.document, message));

  // The blueprint reference rides relative (the D6 inverse); the loader
  // resolves it back to the absolute blueprint. Normalize the authored
  // document the same way so the comparison is on equal footing.
  scenario::ScenarioDocument authored = exported.document;
  authored.blueprintPath =
      (std::filesystem::absolute(savePath).parent_path() /
       authored.blueprintPath)
          .lexically_normal()
          .string();

  const scenario::LoadResult reloaded =
      scenario::loadScenarioFile(savePath.string());
  REQUIRE(reloaded.ok());
  requireSameScenarioDocument(authored, reloaded.document);

  // The reloaded session reflects the same cast.
  SimSession again;
  REQUIRE(again.loadScenario(savePath.string()).ok());
  requireSameSessionCast(session, again);

  // The reloaded cast runs the same run — and a fresh reload of the same
  // file runs it to bit-identical verdicts (the determinism the authoring
  // workflow promises).
  EditBuffer runBuffer;
  REQUIRE(loadBlueprintFile(again.scenario()->blueprintPath, runBuffer).ok);
  again.apply(runBuffer);
  REQUIRE(again.runScenarioToLimit() == Status::kOk);
  const std::vector<scenario::AssertionResult> verdicts =
      again.evaluateScenario();
  REQUIRE(verdicts.size() == 1);
  REQUIRE(verdicts[0].instance == "scout-1");
  REQUIRE(verdicts[0].objective == "move-east");
  REQUIRE(verdicts[0].expect == scenario::Outcome::kCompleted);

  SimSession twice;
  REQUIRE(twice.loadScenario(savePath.string()).ok());
  EditBuffer twiceBuffer;
  REQUIRE(loadBlueprintFile(twice.scenario()->blueprintPath, twiceBuffer).ok);
  twice.apply(twiceBuffer);
  REQUIRE(twice.runScenarioToLimit() == Status::kOk);
  const std::vector<scenario::AssertionResult> verdictsTwice =
      twice.evaluateScenario();
  REQUIRE(verdictsTwice.size() == verdicts.size());
  for (std::size_t i = 0; i < verdicts.size(); ++i) {
    CAPTURE(i);
    REQUIRE(verdicts[i].instance == verdictsTwice[i].instance);
    REQUIRE(verdicts[i].objective == verdictsTwice[i].objective);
    REQUIRE(verdicts[i].expect == verdictsTwice[i].expect);
    REQUIRE(verdicts[i].passed == verdictsTwice[i].passed);
    REQUIRE(verdicts[i].detail == verdictsTwice[i].detail);
  }

  std::filesystem::remove(savePath);
  std::filesystem::remove(blueprintPath);
}

TEST_CASE("scenario: removing the objective an assertion names refuses the "
          "export",
          "[editor]") {
  // The held-document posture (SIM-089): removing an objective does not
  // edit the held document's assertion list, so the assertion dangles —
  // the export refuses rather than emit a scenario the loader rejects.
  const std::string completedMove =
      (std::filesystem::path(BARRICADE_SCENARIO_DIR) / "completed-move.json")
          .string();
  const std::string blueprint =
      (std::filesystem::path(BARRICADE_FIXTURE_DIR) / "two_rooms_door.json")
          .string();

  SimSession session;
  REQUIRE(session.loadScenario(completedMove).ok());
  REQUIRE(session.placements()[0].objectives.size() == 1); // move-east.
  REQUIRE(session.scenario()->assertions.size() == 1);     // names it.

  // The objective leaves the spec; the assertion (held document) does not.
  REQUIRE(session.removePlacementObjective(0, 0) == Status::kOk);
  REQUIRE(session.placements()[0].objectives.empty());
  REQUIRE(session.scenario()->assertions.size() == 1); // Still held.

  const ScenarioExportResult exported =
      session.exportScenario("/tmp/never-written.json", blueprint);
  REQUIRE_FALSE(exported.ok());
  bool sawDangling = false;
  for (const std::string &error : exported.errors) {
    sawDangling |=
        error.find("holds no objective labelled") != std::string::npos;
  }
  REQUIRE(sawDangling);
}

// ---------------------------------------------------------------------------
// SIM-106: full threat support across authoring, play and diagnostics — the
// session-side batteries. The threat definition trio's contract, the kind-
// aware placement/seed/read surfaces, the M4 event family's collection, and
// the from-scratch threat authoring round-trip (the export's noPlan-on-
// threat refusal included — the writer never emits a file the fail-closed
// loader would refuse).
// ---------------------------------------------------------------------------

TEST_CASE("session: threat definitions validate, and the trio's contract holds",
          "[editor]") {
  SimSession session;
  const std::array<AttributeValue, kAttributeCount> neutral{
      {50, 50, 50, 50, 50, 50, 50}};
  ThreatCapabilities caps{};
  caps.canAttack = true;
  ThreatSenses senses{};
  senses.vision = true;
  senses.visionRange = 8.0f;
  std::array<float, kObjectiveTypeCount> scales{};
  scales.fill(1.0f);
  scales[static_cast<std::size_t>(ObjectiveType::kAttack)] = 2.0f;
  ThreatAttackProperties attack{5, 0.7f};

  // The add: session order, the index answers.
  const std::optional<std::size_t> first =
      session.addThreatDefinition("stalker", neutral, caps, senses, scales,
                                  attack);
  REQUIRE(first.has_value());
  REQUIRE(*first == 0);
  REQUIRE(session.threatDefinitions().size() == 1);
  REQUIRE(session.threatDefinitions()[0].name == "stalker");
  const std::optional<AttributeSet> expectedAttributes =
      AttributeSet::tryCreate(neutral);
  REQUIRE(expectedAttributes.has_value());
  REQUIRE(session.threatDefinitions()[0].attributes == *expectedAttributes);
  REQUIRE(session.threatDefinitions()[0].capabilities.canAttack);
  REQUIRE_FALSE(session.threatDefinitions()[0].capabilities.canHide);
  REQUIRE(session.threatDefinitions()[0].senses.vision);
  REQUIRE(session.threatDefinitions()[0].senses.visionRange == Approx(8.0f));
  REQUIRE_FALSE(session.threatDefinitions()[0].senses.hearing);
  REQUIRE(session.threatDefinitions()[0].priorityScale
                                   [static_cast<std::size_t>(
                                       ObjectiveType::kAttack)] ==
          Approx(2.0f));
  // The kAvoidArea slot stays home (the format refuses that scale by
  // name — the deferred objective type).
  REQUIRE(session.threatDefinitions()[0].priorityScale
                                   [static_cast<std::size_t>(
                                       ObjectiveType::kAvoidArea)] ==
          Approx(1.0f));
  REQUIRE(session.threatDefinitions()[0].attack.damage == 5);
  REQUIRE(session.threatDefinitions()[0].attack.accuracy == Approx(0.7f));

  // The rejections (validate-once): one invalid value rejects the whole
  // definition — nothing appended, nothing clamped.
  REQUIRE_FALSE(session
                     .addThreatDefinition("", neutral, caps, senses, scales,
                                          attack)
                     .has_value());
  const std::array<AttributeValue, kAttributeCount> tooHigh{{50, 50, 50, 50,
                                                             50, 50, 101}};
  REQUIRE_FALSE(session
                     .addThreatDefinition("bad-attr", tooHigh, caps, senses,
                                          scales, attack)
                     .has_value());
  ThreatSenses negativeRange{};
  negativeRange.vision = true;
  negativeRange.visionRange = -1.0f;
  REQUIRE_FALSE(session
                     .addThreatDefinition("bad-range", neutral, caps,
                                          negativeRange, scales, attack)
                     .has_value());
  std::array<float, kObjectiveTypeCount> nanScales{};
  nanScales.fill(1.0f);
  nanScales[static_cast<std::size_t>(ObjectiveType::kHide)] =
      std::numeric_limits<float>::quiet_NaN();
  REQUIRE_FALSE(session
                     .addThreatDefinition("bad-scale", neutral, caps, senses,
                                          nanScales, attack)
                     .has_value());
  const ThreatAttackProperties badDamage{101, 0.5f};
  REQUIRE_FALSE(session
                     .addThreatDefinition("bad-damage", neutral, caps, senses,
                                          scales, badDamage)
                     .has_value());
  const ThreatAttackProperties negativeAccuracy{5, -0.1f};
  REQUIRE_FALSE(session
                     .addThreatDefinition("bad-accuracy", neutral, caps,
                                          senses, scales, negativeAccuracy)
                     .has_value());
  // Only the first definition exists.
  REQUIRE(session.threatDefinitions().size() == 1);
  REQUIRE(session.threatDefinitions()[0].name == "stalker");

  // The update: lands in full; a rejection leaves the old untouched.
  ThreatCapabilities newCaps{};
  newCaps.canSearch = true;
  REQUIRE(session.updateThreatDefinition(0, "hunter", neutral, newCaps,
                                         senses, scales, attack));
  REQUIRE(session.threatDefinitions()[0].name == "hunter");
  REQUIRE(session.threatDefinitions()[0].capabilities.canSearch);
  REQUIRE_FALSE(session.threatDefinitions()[0].capabilities.canAttack);
  REQUIRE_FALSE(session.updateThreatDefinition(0, "", neutral, newCaps, senses,
                                               scales, attack));
  REQUIRE(session.threatDefinitions()[0].name == "hunter"); // Untouched.
  REQUIRE_FALSE(session.updateThreatDefinition(1, "ghost", neutral, newCaps,
                                               senses, scales, attack));

  // The removal: unused, so it succeeds — a tombstone, not an erasure.
  REQUIRE(session.threatDefinitionUseCount(0) == 0);
  REQUIRE(session.removeThreatDefinition(0) == Status::kOk);
  REQUIRE(session.threatDefinitions().size() == 1); // The slot stays.
  REQUIRE(session.threatDefinitions()[0].deleted);
  REQUIRE_FALSE(session.updateThreatDefinition(0, "again", neutral, newCaps,
                                               senses, scales, attack));
  REQUIRE(session.removeThreatDefinition(0) == Status::kFailure); // Already
                                                                  // gone.
}

TEST_CASE("session: threat placements spawn, seed and read kind-aware",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));

  // Both definitions, then the compile: the ids register into the fresh
  // world (definitionIds_ / threatDefinitionIds_) so placements can spawn
  // from them — the ordering the session's contract demands.
  const std::array<AttributeValue, kAttributeCount> neutral{
      {50, 50, 50, 50, 50, 50, 50}};
  const std::array<PersonalityTendency, kPersonalityTraitCount>
      neutralTraits{{0, 0, 0, 0}};
  const std::optional<std::size_t> scout =
      session.addCharacterDefinition("scout", neutral, neutralTraits);
  REQUIRE(scout.has_value());
  ThreatCapabilities caps{};
  ThreatSenses senses{};
  std::array<float, kObjectiveTypeCount> scales{};
  scales.fill(1.0f);
  ThreatAttackProperties attack{};
  const std::optional<std::size_t> stalker =
      session.addThreatDefinition("stalker", neutral, caps, senses, scales,
                                  attack);
  REQUIRE(stalker.has_value());
  session.apply(buffer);

  // The sentinel is refused for a threat placement: threats have no shared
  // fallback definition (the character-side Observer does not exist for
  // the kind).
  REQUIRE_FALSE(ok(session.placeAgent(0, {5, 5}, "stalker-1",
                                      kNoCharacterDefinition, true)));
  REQUIRE(session.placements().empty());

  // The threat placement: spawns on its own token, the character token
  // stays invalid, and the default "stay" objective joins the spec (both
  // kinds — a hand-placed threat is never objective-less). The world-side
  // issuance is compile-bound (the session's discipline): the holdings read
  // answers the empty until the next apply re-issues the spec.
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "stalker-1", *stalker, true)));
  REQUIRE(session.placements()[0].isThreat);
  REQUIRE(session.placements()[0].threat.valid());
  REQUIRE_FALSE(session.placements()[0].character.valid());
  REQUIRE(session.placements()[0].spawned);
  REQUIRE(session.placements()[0].error.empty());
  REQUIRE(session.placements()[0].objectives.size() == 1);
  REQUIRE(session.placements()[0].objectives[0].label == "stay");
  const ThreatId stalkerId = session.placements()[0].threat;
  const AgentState *state = findAgent(*session.world(), stalkerId);
  REQUIRE(state != nullptr); // Both kinds carry an AgentState.
  REQUIRE(session.holdings(0) == nullptr); // Compile-bound: see above.
  session.apply(buffer); // The recompile re-spawns and issues the spec.
  REQUIRE(session.holdings(0) != nullptr);
  REQUIRE(session.holdings(0)->heldCount() == 1);

  // The reads answer honestly (SIM-106): psychology / authored properties /
  // effective perception are the character-side surfaces — nullopt for the
  // kind, never a dressed-up value. The condition is the threat's whole
  // state — it reads.
  REQUIRE_FALSE(session.agentPsychology(0).has_value());
  REQUIRE_FALSE(session.agentAuthoredProperties(0).has_value());
  REQUIRE_FALSE(session.agentEffectivePerceptionRange(0).has_value());
  const auto condition = session.agentCondition(0);
  REQUIRE(condition.has_value());
  REQUIRE(condition->health == 100);
  REQUIRE(condition->fatigue == 0);
  // The why-log is character-keyed until SIM-066 — the honest empty.
  REQUIRE(session.diagnosticsFor(0).empty());

  // The seed: health and fatigue land; a non-zero fear is refused (the
  // format refuses the key on threat instances, and the component does not
  // exist for the kind).
  REQUIRE(ok(session.seedState(0, AgentStateSeed{0, 70, 10})));
  REQUIRE(session.agentCondition(0)->health == 70);
  REQUIRE(session.agentCondition(0)->fatigue == 10);
  REQUIRE_FALSE(ok(session.seedState(0, AgentStateSeed{30, 70, 10})));
  REQUIRE(session.agentCondition(0)->health == 70); // Untouched.

  // The relationships: a threat reads as a target (SIM-103 widened the
  // core's target guard); a threat holds nothing (the holder guard is
  // characters only) — both directions honest.
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "scout-1", *scout)));
  REQUIRE_FALSE(session.placements()[1].isThreat);
  REQUIRE(ok(session.setRelationship(1, 0, RelationshipDimension::kFriendship,
                                      25)));
  REQUIRE(session
              .relationshipValue(1, 0, RelationshipDimension::kFriendship)
              .has_value());
  REQUIRE(*session.relationshipValue(1, 0,
                                     RelationshipDimension::kFriendship) ==
          25);
  REQUIRE_FALSE(session
                    .relationshipValue(0, 1, RelationshipDimension::kFriendship)
                    .has_value()); // A threat holds nothing.
  REQUIRE_FALSE(ok(session.setRelationship(0, 1,
                                           RelationshipDimension::kFriendship,
                                           25))); // Threat holder refused.
  REQUIRE(session.agentRelationships(0).empty()); // Holder: not applicable.
  const std::vector<AgentRelationshipReadout> scoutReads =
      session.agentRelationships(1);
  REQUIRE(scoutReads.size() == 1);
  REQUIRE(scoutReads[0].targetPlacement == 0);
  // The live token (the recompile above re-spawned the threat — the
  // pre-recompile token is stale by contract).
  REQUIRE(scoutReads[0].target ==
          static_cast<AgentId>(session.placements()[0].threat));

  // The use-count and the deletion guard: in use refuses; the character
  // pool stays isolated (a character placement's index never counts here);
  // removal lands once the threat leaves.
  REQUIRE(session.threatDefinitionUseCount(*stalker) == 1);
  REQUIRE(session.removeThreatDefinition(*stalker) == Status::kFailure);
  REQUIRE(session.threatDefinitionUseCount(99) == 0); // Out of range.
  REQUIRE(session.removeAgent(0) == Status::kOk);
  REQUIRE(session.threatDefinitionUseCount(*stalker) == 0);
  REQUIRE(session.removeThreatDefinition(*stalker) == Status::kOk);
  REQUIRE(session.threatDefinitions()[*stalker].deleted);
  // The tombstoned index refuses at placement (the kind-branched guard).
  REQUIRE_FALSE(
      ok(session.placeAgent(0, {5, 5}, "stalker-2", *stalker, true)));
}

TEST_CASE("session: the turn collector carries the M4 event family",
          "[editor]") {
  // The play window's log reads the M4 events — ThreatDetected /
  // AttackResolved / SearchResolved — so the collector subscribes them
  // (the catalogue's rule: whatever the editor does, the log says so). The
  // payloads are stored by value and the ids are never resolved here, so
  // the test publishes the three types straight onto the bus and checks
  // the delivery round-trips intact (the action-execution family's
  // pattern).
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "x")));
  const CharacterId observer = session.placements()[0].character;
  const AgentId agent = observer; // The upcast: any agent token rides.
  ThreatId threat{};

  session.world()->events().publish(ThreatDetected{threat, observer});
  session.world()->events().publish(
      AttackResolved{agent, agent, true, 10});
  session.world()->events().publish(SearchResolved{agent, agent, true,
                                                   SearchOutcomeReason::kFound});
  session.stepPerception(); // Deliver the bus.

  bool sawDetected = false;
  bool sawAttack = false;
  bool sawSearch = false;
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    if (const ThreatDetected *e = std::get_if<ThreatDetected>(&entry.event)) {
      sawDetected = e->threat == threat && e->observer == observer;
    } else if (const AttackResolved *e =
                   std::get_if<AttackResolved>(&entry.event)) {
      sawAttack =
          e->attacker == agent && e->target == agent && e->hit && e->damage == 10;
    } else if (const SearchResolved *e =
                   std::get_if<SearchResolved>(&entry.event)) {
      sawSearch = e->searcher == agent && e->target == agent && e->found &&
                  e->outcome == SearchOutcomeReason::kFound;
    }
  }
  REQUIRE(sawDetected);
  REQUIRE(sawAttack);
  REQUIRE(sawSearch);
}

TEST_CASE("scenario: from-scratch threat authoring round-trips end to end",
          "[editor]") {
  // SIM-106's whole path for the threat kind: New Scenario → save
  // blueprint → author a threat definition + place a threat + objective +
  // seed → Save Scenario → the file reloads to an identical document and
  // cast, and the reloaded cast runs to the author's expectation. The
  // export's noPlan-on-threat refusal rides along (the writer never emits
  // a file the fail-closed loader would refuse).
  SimSession session;
  session.beginScenarioAuthoring();
  REQUIRE(session.scenario() != nullptr);
  REQUIRE(session.threatDefinitions().empty());
  REQUIRE(session.setScenarioName("from-scratch-threat") == Status::kOk);
  REQUIRE(session.setScenarioSeed(11) == Status::kOk);
  REQUIRE(session.setScenarioTurnLimit(300) == Status::kOk);

  // The two-room blueprint (west + east, a door on the shared edge).
  EditBuffer buffer;
  buffer.addRoom("west", square(0, 0, 10, 10));
  buffer.addRoom("east", square(10, 0, 10, 10));
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok);
  const std::filesystem::path blueprintPath =
      scenarioTempPath("from-scratch-threat-blueprint");
  std::string message;
  REQUIRE(saveBlueprintFile(blueprintPath.string(), buffer, message));

  // The threat definition and a character type, then the compile: the ids
  // register into the fresh world, so the placements can spawn from them.
  // The character rides because the format requires a non-empty
  // characters[] even in a threat-bearing scenario (the loader's floor —
  // the export mirrors it); an unreferenced type is legal content, but the
  // shipped threat-move shape (a character holding position while the
  // threat moves) is the more honest end-to-end proof.
  const std::array<AttributeValue, kAttributeCount> neutral{
      {50, 50, 50, 50, 50, 50, 50}};
  const std::array<PersonalityTendency, kPersonalityTraitCount>
      neutralTraits{{0, 0, 0, 0}};
  const std::optional<std::size_t> scout =
      session.addCharacterDefinition("scout", neutral, neutralTraits);
  REQUIRE(scout.has_value());
  ThreatCapabilities caps{};
  ThreatSenses senses{};
  std::array<float, kObjectiveTypeCount> scales{};
  scales.fill(1.0f);
  ThreatAttackProperties attack{};
  const std::optional<std::size_t> stalker =
      session.addThreatDefinition("stalker", neutral, caps, senses, scales,
                                  attack);
  REQUIRE(stalker.has_value());
  session.apply(buffer);

  // The character holding position (the default "stay" objective joins
  // the spec at placement).
  REQUIRE(ok(session.placeAgent(0, {7, 5}, "scout-1", *scout)));

  // The threat placement and its objective: move to east (the runtime's
  // threat walker and decision loop carry it there — the shipped
  // threat-move scenario proves the recipe).
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "stalker-1", *stalker, true)));
  REQUIRE(session.placements()[1].roomName == "west");
  scenario::Target moveTarget;
  moveTarget.kind = scenario::TargetKind::kRoom;
  moveTarget.room = "east";
  const scenario::Objective moveEast{"move-east",
                                     scenario::ObjectiveKind::kMoveToLocation,
                                     moveTarget};
  REQUIRE(session.addPlacementObjective(buffer, 1, moveEast) ==
          Status::kOk);
  // The default "stay" leaves the threat's spec (placeAgent seeds it; the
  // shipped threat-move shape carries the authored objective alone — the
  // proven runtime recipe, and the decision loop's committed primary stays
  // the author's intent).
  REQUIRE(session.removePlacementObjective(1, 0) == Status::kOk);
  REQUIRE(session.placements()[1].objectives.size() == 1);

  // The seeded state: health and fatigue only (the threat's whole state).
  REQUIRE(ok(session.seedState(1, AgentStateSeed{0, 90, 0})));

  // The noPlan refusal: the export mirrors the loader's refusal of a
  // noPlan expectation on a threat instance (the diagnostics are
  // character-keyed until SIM-066 — the verdict could never be observed).
  REQUIRE(session.addScenarioAssertion({"stalker-1", "move-east",
                                        scenario::Outcome::kNoPlan}) ==
          Status::kOk);
  const ScenarioExportResult refused =
      session.exportScenario("/tmp/never-written-threat.json",
                             blueprintPath.string());
  REQUIRE_FALSE(refused.ok());
  bool sawNoPlanRefusal = false;
  for (const std::string &error : refused.errors) {
    sawNoPlanRefusal |= error.find(
                            "noPlan expectations cannot be observed for "
                            "threat instance") != std::string::npos;
  }
  REQUIRE(sawNoPlanRefusal);
  REQUIRE(session.removeScenarioAssertion(0) == Status::kOk);

  // The author's real expectation: the move completes.
  REQUIRE(session.addScenarioAssertion({"stalker-1", "move-east",
                                        scenario::Outcome::kCompleted}) ==
          Status::kOk);

  // Save Scenario.
  const std::filesystem::path savePath =
      scenarioTempPath("from-scratch-threat-scenario");
  const ScenarioExportResult exported =
      session.exportScenario(savePath.string(), blueprintPath.string());
  REQUIRE(exported.ok());
  REQUIRE(saveScenarioFile(savePath.string(), exported.document, message));

  // The blueprint reference rides relative (the D6 inverse); normalize the
  // authored document the same way so the comparison is on equal footing.
  scenario::ScenarioDocument authored = exported.document;
  authored.blueprintPath =
      (std::filesystem::absolute(savePath).parent_path() /
       authored.blueprintPath)
          .lexically_normal()
          .string();

  const scenario::LoadResult reloaded =
      scenario::loadScenarioFile(savePath.string());
  REQUIRE(reloaded.ok());
  requireSameScenarioDocument(authored, reloaded.document);

  // The reloaded session reflects the same cast — both pools.
  SimSession again;
  REQUIRE(again.loadScenario(savePath.string()).ok());
  requireSameSessionCast(session, again);

  // The reloaded cast runs the same run: the threat reaches east and the
  // authored objective completes (the verdict the author expected).
  EditBuffer runBuffer;
  REQUIRE(loadBlueprintFile(again.scenario()->blueprintPath, runBuffer).ok);
  again.apply(runBuffer);
  REQUIRE(again.runScenarioToLimit() == Status::kOk);
  const std::vector<scenario::AssertionResult> verdicts =
      again.evaluateScenario();
  REQUIRE(verdicts.size() == 1);
  REQUIRE(verdicts[0].instance == "stalker-1");
  REQUIRE(verdicts[0].objective == "move-east");
  REQUIRE(verdicts[0].expect == scenario::Outcome::kCompleted);
  REQUIRE(verdicts[0].passed);

  std::filesystem::remove(savePath);
  std::filesystem::remove(blueprintPath);
}

// ---------------------------------------------------------------------------
// SIM-107 (SIM-046 Q5-A): the session-side parity pin. The scenario runner
// installs the same producer function (structural parity — its install
// site sits after installDecisionLoop, like the session's apply path);
// this test proves the session side end to end: a world applied through
// SimSession carries the installFearProducers subscription, so a natural
// perception detection raises the spotted character's fear through the
// channel. The recipe is the SIM-106 threat batteries' own: author the
// character and the threat, place both in one room, compile/apply, step
// one canonical turn.
// ---------------------------------------------------------------------------

TEST_CASE("session: a natural threat detection raises the spotted "
          "character's fear — the SIM-107 producer rides the apply path",
          "[editor]") {
  SimSession session;
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));

  // The character definition (neutral attributes — bravery 50 rides the
  // 0.5 accumulation fraction) and the threat definition whose vision
  // covers the room.
  const std::array<AttributeValue, kAttributeCount> neutral{
      {50, 50, 50, 50, 50, 50, 50}};
  const std::array<PersonalityTendency, kPersonalityTraitCount>
      neutralTraits{{0, 0, 0, 0}};
  const std::optional<std::size_t> scout =
      session.addCharacterDefinition("scout", neutral, neutralTraits);
  REQUIRE(scout.has_value());
  ThreatCapabilities caps{};
  ThreatSenses senses{};
  senses.vision = true;
  senses.visionRange = 8.0f; // the 10×10 room's sightlines all fall inside
  std::array<float, kObjectiveTypeCount> scales{};
  scales.fill(1.0f);
  ThreatAttackProperties attack{};
  const std::optional<std::size_t> stalker =
      session.addThreatDefinition("stalker", neutral, caps, senses, scales,
                                  attack);
  REQUIRE(stalker.has_value());
  session.apply(buffer); // the apply path installs the fear producers

  // Both agents in the SAME room, two metres apart — inside the vision
  // range and inside each other's sightline (a convex room sees point to
  // point). The default "stay" objectives keep both in place, so the
  // detection holds turn after turn.
  REQUIRE(ok(session.placeAgent(0, {5, 5}, "scout-1", *scout)));
  REQUIRE(ok(session.placeAgent(0, {3, 5}, "stalker-1", *stalker, true)));
  REQUIRE(session.placements()[0].spawned);
  REQUIRE(session.placements()[1].spawned);

  // The baseline: calm.
  const std::optional<AgentPsychologyReadout> before =
      session.agentPsychology(0);
  REQUIRE(before.has_value());
  REQUIRE(before->fear == 0);

  // One canonical turn: perception (system 3) detects → ThreatDetected
  // publishes; recovery (system 6) runs on the calm state (a silent
  // no-op); phase 5 delivers ThreatDetected to the installed producer →
  // accumulateFear lands the modulated delta on the spotted character.
  session.stepTurn();

  // The acceptance pin: the detection means something to the character —
  // fear is above zero the turn it is spotted.
  const std::optional<AgentPsychologyReadout> after =
      session.agentPsychology(0);
  REQUIRE(after.has_value());
  REQUIRE(after->fear > 0);
  // The exact mechanism: round(30 × (1 − 0.5×0.75) × (1 − 0×0.5)) = 19 —
  // the ruled signal at the neutral character's fractions, not a flat
  // write (the session's run agrees with the world-level battery's pin).
  REQUIRE(after->fear == 19);

  // The threat stays calm — no PsychologyState for the kind (the honest
  // nullopt), and the detection is on the turn log's record too (the M4
  // family the collector carries).
  REQUIRE_FALSE(session.agentPsychology(1).has_value());
  bool sawDetection = false;
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    if (const ThreatDetected *e = std::get_if<ThreatDetected>(&entry.event)) {
      sawDetection = e->observer == session.placements()[0].character;
    }
  }
  REQUIRE(sawDetection);
}
