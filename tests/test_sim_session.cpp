// Simulation session tests (the [editor] suite): headless coverage of the
// editor's observation-view session — buffer -> fresh WorldState, transient
// agent placements (spawn / re-apply / re-index / flag), and perception
// stepping with observation collection. See sim_session.hpp. Everything links
// editor_lib only: no imgui, no GL.
//
// The perception cases re-use SIM-013's own geometry (the concave U-room and
// its occlusion coordinates), so the editor view is checked against the same
// ground truth as the system itself.

#include "barricade_editor/sim_session.hpp"

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/rebuild.hpp"

#include "barricade/core/vec2.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/world_state.hpp"

#include <catch.hpp>

#include <cstddef>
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

  // Invalidate room a so the recompile flags the placement unspawned.
  buffer.setRoomVertices(0, bowtie());
  session.apply(buffer);
  REQUIRE(session.placements().size() == 1);
  REQUIRE_FALSE(session.placements()[0].spawned);

  // Removing an unspawned placement skips the destroy (there is no live
  // entity) but still drops the spec and succeeds.
  REQUIRE(ok(session.removeAgent(0)));
  REQUIRE(session.placements().empty());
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
  session.stepPerception();

  session.reset();
  REQUIRE_FALSE(session.compiled());
  REQUIRE(session.world() == nullptr);
  REQUIRE(session.placements().empty());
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