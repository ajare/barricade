// Blueprint editor: turn stepping and movement orders (the [editor] suite).
//
// Covers docs/proposals/blueprint-editor-turns-and-orders.md §7: the
// SimSession's canonical turns (SIM-016 integration), order issuance
// (SIM-015 integration), the spec-vs-live placement lifecycle across
// recompiles, editor-side determinism, and the no-world guards. Everything
// here links against editor_lib only: no imgui, no GL, no window.

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/rebuild.hpp"
#include "barricade_editor/sim_session.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/world_state.hpp"

#include <catch.hpp>

#include <cmath>
#include <string>
#include <vector>

namespace {

using namespace barricade;
using namespace barricade::editor;

/// \brief An axis-aligned square ring, CCW from (x0, y0).
std::vector<Vec2> square(float x0, float y0, float w, float h) {
  return {{x0, y0}, {x0 + w, y0}, {x0 + w, y0 + h}, {x0, y0 + h}};
}

/// \brief The test buffer: rooms a|b|c in a row, a|b sharing a wall with a
/// door at t=0.5, and c isolated (no door — the unreachable-destination
/// fixture). Buffer order fixes the room ids: a=1, b=2, c=3.
EditBuffer makeBuffer() {
  EditBuffer buffer;
  buffer.addRoom("a", square(0.0f, 0.0f, 10.0f, 10.0f));
  buffer.addRoom("b", square(10.0f, 0.0f, 10.0f, 10.0f));
  buffer.addRoom("c", square(20.0f, 0.0f, 10.0f, 10.0f));
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok); // a's east edge = b's west edge.
  return buffer;
}

/// \brief Places the two test agents: walker in room a, watcher in room a
/// (both strictly interior). Requires a compiled session.
void placeWalkerAndWatcher(SimSession &session) {
  REQUIRE(ok(session.placeAgent(0, {5.0f, 5.0f}, "walker")));
  REQUIRE(ok(session.placeAgent(0, {3.0f, 3.0f}, "watcher")));
  REQUIRE(session.placements().size() == 2);
}

/// \brief The live position of a placement's character, or NaN when unspawned.
Vec2 livePosition(const SimSession &session, std::size_t index) {
  const AgentPlacement &p = session.placements()[index];
  if (!p.spawned || session.world() == nullptr) {
    return {std::nanf(""), std::nanf("")};
  }
  const CharacterState *cs = findCharacter(*session.world(), p.character);
  REQUIRE(cs != nullptr);
  return cs->agent.position;
}

/// \brief The movement status of a placement's character.
MovementStatus movementStatus(const SimSession &session, std::size_t index) {
  const AgentPlacement &p = session.placements()[index];
  if (!p.spawned || session.world() == nullptr) {
    return MovementStatus::kIdle;
  }
  const MovementState *ms = findMovement(*session.world(), p.character);
  return ms != nullptr ? ms->status : MovementStatus::kIdle;
}

/// \brief What the observer believes about the target, or an empty string.
/// Determinism-friendly: no pointers, no addresses, exact field values.
std::string beliefDump(const SimSession &session, std::size_t observer,
                       std::size_t target) {
  const WorldState &world = *session.world();
  const AgentPlacement &o = session.placements()[observer];
  const AgentPlacement &t = session.placements()[target];
  const KnownEntity *known =
      findKnownEntity(world, static_cast<EntityId>(o.character),
                      static_cast<EntityId>(t.character));
  if (known == nullptr) {
    return "<none>";
  }
  return "room=" + std::to_string(known->lastKnownRoom.raw()) +
         " pos=(" + std::to_string(known->lastKnownPosition.x) + "," +
         std::to_string(known->lastKnownPosition.y) + ")" +
         " t=" +
         std::to_string(known->lastObserved.time_since_epoch().count()) +
         " conf=" + std::to_string(known->confidence);
}

/// \brief A compact, comparable description of one turn-log entry (kind tag
/// plus payload fields — no addresses, no library-formatted text).
std::string describeEntry(const TurnEventCollector::Entry &entry) {
  if (const MovementCompleted *e = std::get_if<MovementCompleted>(&entry.event)) {
    return "completed char=" + std::to_string(e->character.raw()) +
           " dest=" + std::to_string(e->destination.raw()) +
           " t=" + std::to_string(entry.when.time_since_epoch().count());
  }
  if (const MovementInterrupted *e =
          std::get_if<MovementInterrupted>(&entry.event)) {
    return "interrupted char=" + std::to_string(e->character.raw()) +
           " reason=" + std::to_string(static_cast<int>(e->reason)) +
           " t=" + std::to_string(entry.when.time_since_epoch().count());
  }
  if (const CharacterEnteredRoom *e =
          std::get_if<CharacterEnteredRoom>(&entry.event)) {
    return "entered char=" + std::to_string(e->character.raw()) +
           " room=" + std::to_string(e->room.raw()) +
           " t=" + std::to_string(entry.when.time_since_epoch().count());
  }
  if (const OrderRejected *e = std::get_if<OrderRejected>(&entry.event)) {
    return "rejected char=" + std::to_string(e->character.raw()) +
           " reason=" + std::to_string(static_cast<int>(e->reason)) +
           " t=" + std::to_string(entry.when.time_since_epoch().count());
  }
  return "<other>";
}

/// \brief Runs turns until the walker's movement goes idle (arrival or
/// interruption), bounded. Returns the number of turns run.
int runUntilIdle(SimSession &session, std::size_t index, int maxTurns) {
  int turns = 0;
  while (turns < maxTurns &&
         movementStatus(session, index) == MovementStatus::kMoving) {
    session.stepTurn();
    ++turns;
  }
  return turns;
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Turn stepping: a canonical turn moves the agent, advances time, and
//    feeds perception → belief (proposal §7 item 1).
// ---------------------------------------------------------------------------

TEST_CASE("editor session: a turn moves an agent through a door",
          "[editor]") {
  const EditBuffer buffer = makeBuffer();
  SimSession session;
  session.apply(buffer);
  placeWalkerAndWatcher(session);
  const RoomId roomA = session.report().roomIds[0];
  const RoomId roomB = session.report().roomIds[1];

  // The canonical turn is the session's unit: time starts at zero.
  REQUIRE(session.world()->now() == SimTimePoint{});
  REQUIRE(session.turnCount() == 0);

  // One turn of cohabitation: both agents observe each other (kSameRoom),
  // and the observations become belief at the turn's resolution — the
  // SIM-016 phase order made visible in the editor.
  session.stepTurn();
  REQUIRE(session.turnCount() == 1);
  REQUIRE(session.world()->now().time_since_epoch() == SimDuration{1});
  REQUIRE(session.observations().size() >= 2); // walker sees watcher, back.
  REQUIRE(beliefDump(session, 0, 1) != "<none>");
  REQUIRE(beliefDump(session, 1, 0) != "<none>");
  REQUIRE(beliefDump(session, 1, 0).find("room=" + std::to_string(roomA.raw())) !=
          std::string::npos);

  // Order the walker to room b: the plan commits at issue time (SIM-015's
  // commit-instant semantics), so the very next turn consumes budget.
  REQUIRE(session.issueOrder(0, MoveToRoom{roomB}) == OrderResult::kOk);
  REQUIRE(movementStatus(session, 0) == MovementStatus::kMoving);

  // Walk until arrival (bounded: the route is ~5.25 m — a 4.75 m leg to the
  // door plus one 0.5 m crossing — at 1 m/s, so ~6 turns).
  const int turns = runUntilIdle(session, 0, 40);
  REQUIRE(turns > 0);
  REQUIRE(turns < 40);
  REQUIRE(movementStatus(session, 0) == MovementStatus::kIdle);

  // Time tracks turns exactly (one scheduler step per turn).
  REQUIRE(session.turnCount() == turns + 1);
  REQUIRE(session.world()->now().time_since_epoch() ==
          SimDuration{turns + 1});

  // The arrival turn's log carries the completion and the room entry.
  bool sawCompleted = false;
  bool sawEnteredB = false;
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    if (const MovementCompleted *e =
            std::get_if<MovementCompleted>(&entry.event)) {
      REQUIRE(e->character == session.placements()[0].character);
      REQUIRE(e->destination == roomB);
      sawCompleted = true;
    }
    if (const CharacterEnteredRoom *e =
            std::get_if<CharacterEnteredRoom>(&entry.event)) {
      REQUIRE(e->room == roomB);
      sawEnteredB = true;
    }
  }
  REQUIRE(sawCompleted);
  REQUIRE(sawEnteredB);

  // The walker ended up inside room b; the watcher never saw it there
  // (kSameRoom: no sight through the wall) — its belief about the walker
  // still names room a, and it stays frozen after the last observation
  // (one more turn changes nothing: no new observation lands).
  const Vec2 walkerPos = livePosition(session, 0);
  // The arrival point is the last crossing's entry waypoint: exactly
  // kDoorwayClearance (0.25 m) inside room b, so x = 10.25 — past the wall,
  // not at the room's centre.
  REQUIRE(walkerPos.x > 10.0f);
  const std::string afterArrival = beliefDump(session, 1, 0);
  REQUIRE(afterArrival.find("room=" + std::to_string(roomA.raw())) !=
          std::string::npos);
  session.stepTurn();
  REQUIRE(beliefDump(session, 1, 0) == afterArrival);

  // After arrival the agents are in different rooms: the latest turn
  // observed nothing (the observation set is per-turn, cleared each turn).
  REQUIRE(session.observations().empty());

  // The time-less probe still works beside turns: it samples the current
  // state without advancing the clock (the UI no longer offers it, but the
  // library API stands).
  const SimTimePoint before = session.world()->now();
  const int turnsBefore = session.turnCount();
  session.stepPerception();
  REQUIRE(session.world()->now() == before);
  REQUIRE(session.turnCount() == turnsBefore);
  REQUIRE(session.generation() == 1);
}

// ---------------------------------------------------------------------------
// 2. Order issuance: every reachable OrderResult surfaces, rejections reach
//    the turn log through the bus, and a rejection never disturbs movement
//    (proposal §7 item 2).
// ---------------------------------------------------------------------------

TEST_CASE("editor session: issueOrder surfaces every reachable outcome",
          "[editor]") {
  const EditBuffer buffer = makeBuffer();
  SimSession session;
  session.apply(buffer);
  placeWalkerAndWatcher(session);
  const RoomId roomA = session.report().roomIds[0];
  const RoomId roomB = session.report().roomIds[1];
  const RoomId roomC = session.report().roomIds[2]; // Isolated: no door.

  // kInvalidTarget: a room that is not in the blueprint.
  REQUIRE(session.issueOrder(0, MoveToRoom{RoomId{9999}}) ==
          OrderResult::kInvalidTarget);

  // kUnreachable: a valid room with no finite-weight route from here.
  REQUIRE(session.issueOrder(0, MoveToRoom{roomC}) == OrderResult::kUnreachable);

  // kOk: the real order — a plan commits.
  REQUIRE(session.issueOrder(0, MoveToRoom{roomB}) == OrderResult::kOk);
  REQUIRE(movementStatus(session, 0) == MovementStatus::kMoving);

  // kAlreadyTrue: the ordered condition already holds (the walker is still
  // in room a — the order to its current room is a success no-op).
  REQUIRE(session.issueOrder(0, MoveToRoom{roomA}) == OrderResult::kAlreadyTrue);

  // kInvalidCharacter: an out-of-range placement index never touches the
  // world — and queues no OrderRejected (only real orders do).
  REQUIRE(session.issueOrder(99, MoveToRoom{roomB}) ==
          OrderResult::kInvalidCharacter);
  REQUIRE(session.issueOrder(99, StayPut{}) == OrderResult::kInvalidCharacter);

  // The rejections queued above are delivered at the next resolution: the
  // next turn's log carries them (the session adds no special channel).
  session.stepTurn();
  int rejectedCount = 0;
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    if (const OrderRejected *e = std::get_if<OrderRejected>(&entry.event)) {
      REQUIRE(e->character == session.placements()[0].character);
      REQUIRE((e->reason == OrderResult::kInvalidTarget ||
               e->reason == OrderResult::kUnreachable));
      ++rejectedCount;
    }
  }
  REQUIRE(rejectedCount == 2);

  // The rejected orders left the committed plan untouched: the walker is
  // still moving toward room b.
  REQUIRE(movementStatus(session, 0) == MovementStatus::kMoving);
  const MovementState *ms =
      findMovement(*session.world(), session.placements()[0].character);
  REQUIRE(ms != nullptr);
  REQUIRE(ms->destination == roomB);

  // StayPut cancels the in-flight plan (kOk: the order applied).
  REQUIRE(session.issueOrder(0, StayPut{}) == OrderResult::kOk);
  REQUIRE(movementStatus(session, 0) == MovementStatus::kIdle);
}

// ---------------------------------------------------------------------------
// 2b. Orders to unspawned placements: a flagged re-spawn (the spec's
//     position no longer lands inside its room) answers kInvalidCharacter
//     without world contact and queues no OrderRejected (proposal §7 item
//     2's unspawned case).
// ---------------------------------------------------------------------------

TEST_CASE("editor session: orders to unspawned placements are refused",
          "[editor]") {
  EditBuffer buffer = makeBuffer();
  SimSession session;
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5.0f, 5.0f}, "walker")));
  REQUIRE(session.placements()[0].spawned);

  // Shrink room a so the spec position no longer lands inside it: the
  // re-apply keeps the spec and flags it (keep-and-flag), unspawned.
  buffer.setRoomVertices(0, square(0.0f, 0.0f, 2.0f, 2.0f));
  session.apply(buffer);
  REQUIRE_FALSE(session.placements()[0].spawned);
  REQUIRE_FALSE(session.placements()[0].error.empty());

  // Orders to the flagged placement answer kInvalidCharacter without world
  // contact — and queue no OrderRejected (only real orders do).
  REQUIRE(session.issueOrder(0, StayPut{}) == OrderResult::kInvalidCharacter);
  REQUIRE(session.issueOrder(0, MoveToRoom{session.report().roomIds[1]}) ==
          OrderResult::kInvalidCharacter);
  REQUIRE(session.world()->events().pending() == 0);

  // A turn runs fine with the flagged spec present (there is no movement
  // state to consume), and the turn log stays empty.
  session.stepTurn();
  REQUIRE(session.turnCount() == 1);
  REQUIRE(session.turnLog().empty());
}

// ---------------------------------------------------------------------------
// 2c. plannedRoutePoints: the library's route assembly for the viewport's
//     plan overlay — legs in order, bridged through the doors, ending at
//     the arrival point (proposal §12's plan-path toggle).
// ---------------------------------------------------------------------------

TEST_CASE("editor session: plannedRoutePoints assembles the drawable route",
          "[editor]") {
  const EditBuffer buffer = makeBuffer();
  SimSession session;
  session.apply(buffer);
  placeWalkerAndWatcher(session);
  const RoomId roomB = session.report().roomIds[1];

  // Idle: nothing to draw.
  const MovementState *idle =
      findMovement(*session.world(), session.placements()[0].character);
  REQUIRE(idle != nullptr);
  REQUIRE(plannedRoutePoints(*idle).empty());

  // The committed plan assembles a route.
  REQUIRE(session.issueOrder(0, MoveToRoom{roomB}) == OrderResult::kOk);
  const MovementState *ms =
      findMovement(*session.world(), session.placements()[0].character);
  REQUIRE(ms != nullptr);
  REQUIRE(ms->status == MovementStatus::kMoving);
  REQUIRE_FALSE(ms->legs.empty());

  const std::vector<Vec2> route = plannedRoutePoints(*ms);
  // Starts at the first leg's start (the commit-instant position) and ends
  // at the arrival point.
  REQUIRE(route.size() >= 3);
  REQUIRE(route.front() == ms->legs[0].waypoints.front());
  REQUIRE(route.back() == ms->arrivalPoint);
  // Every leg waypoint appears, in order, and the size is exactly the leg
  // waypoints plus the arrival hop (the door bridges are segments between
  // existing points, not extra points).
  std::size_t legWaypoints = 0;
  for (const MovementLeg &leg : ms->legs) {
    for (const Vec2 &wp : leg.waypoints) {
      REQUIRE(legWaypoints < route.size());
      REQUIRE(route[legWaypoints] == wp);
      ++legWaypoints;
    }
  }
  REQUIRE(route.size() == legWaypoints + 1);

  // The route is the full plan, committed at issue time: one turn in, the
  // agent is still moving (the route costs 5.25 m against a 1.0 m/turn
  // budget), and the assembled route is unchanged — the plan does not
  // drift while it is being walked.
  session.stepTurn();
  const MovementState *ms2 =
      findMovement(*session.world(), session.placements()[0].character);
  REQUIRE(ms2 != nullptr);
  REQUIRE(ms2->status == MovementStatus::kMoving);
  REQUIRE(plannedRoutePoints(*ms2) == route);
}

TEST_CASE("editor session: plannedRoutePoints bridges consecutive legs",
          "[editor]") {
  // A three-room corridor — the multi-leg case the one-door fixture can't
  // reach: two legs, two crossings, and the bridge contract between them
  // (proposal §12).
  EditBuffer buffer;
  buffer.addRoom("a", square(0, 0, 10, 10));
  buffer.addRoom("b", square(10, 0, 10, 10));
  buffer.addRoom("c", square(20, 0, 10, 10));
  REQUIRE(buffer.addDoor(0, 1, 0.5f, 1.0f).ok);
  REQUIRE(buffer.addDoor(1, 1, 0.5f, 1.0f).ok);

  SimSession session;
  session.apply(buffer);
  REQUIRE(ok(session.placeAgent(0, {5.0f, 5.0f}, "walker")));
  const RoomId roomC = session.report().roomIds[2];

  REQUIRE(session.issueOrder(0, MoveToRoom{roomC}) == OrderResult::kOk);
  const MovementState *ms =
      findMovement(*session.world(), session.placements()[0].character);
  REQUIRE(ms != nullptr);
  REQUIRE(ms->status == MovementStatus::kMoving);
  REQUIRE(ms->legs.size() == 2);
  REQUIRE(ms->crossings.size() == 2);

  const std::vector<Vec2> route = plannedRoutePoints(*ms);
  // The size formula holds with two legs: the leg waypoints plus the
  // arrival hop (the bridges are segments between existing points, not
  // extra points).
  std::size_t legWaypoints = 0;
  for (const MovementLeg &leg : ms->legs) {
    legWaypoints += leg.waypoints.size();
  }
  REQUIRE(route.size() == legWaypoints + 1);
  REQUIRE(route.front() == ms->legs[0].waypoints.front());
  REQUIRE(route.back() == ms->arrivalPoint);

  // The bridge contract: leg i's exit and leg i+1's entry are adjacent
  // route points, and the hop between them is exactly the crossing's 2δ —
  // exit/entry are door ± kDoorwayClearance along the door normal, so the
  // straight bridge is the honest drawing of the hop (and passes through
  // the door itself).
  for (std::size_t i = 0; i + 1 < ms->legs.size(); ++i) {
    const Vec2 exit = ms->legs[i].waypoints.back();
    const Vec2 entry = ms->legs[i + 1].waypoints.front();
    REQUIRE(length(entry - exit) == Approx(2.0f * kDoorwayClearance));
    bool adjacent = false;
    for (std::size_t p = 0; p + 1 < route.size(); ++p) {
      if (route[p] == exit && route[p + 1] == entry) {
        adjacent = true;
      }
    }
    REQUIRE(adjacent);
  }
}

// ---------------------------------------------------------------------------
// 3. Spec vs. live: the placement spec is the spawn definition; turns move
//    the live character; a re-compile resets the run (proposal §7 item 3).
// ---------------------------------------------------------------------------

TEST_CASE("editor session: specs are spawn definitions; recompile resets",
          "[editor]") {
  const EditBuffer buffer = makeBuffer();
  SimSession session;
  session.apply(buffer);
  placeWalkerAndWatcher(session);
  const RoomId roomB = session.report().roomIds[1];

  const Vec2 specPosition = session.placements()[0].position;
  REQUIRE(specPosition == Vec2{5.0f, 5.0f});

  REQUIRE(session.issueOrder(0, MoveToRoom{roomB}) == OrderResult::kOk);
  runUntilIdle(session, 0, 40);

  // The spec is untouched; the live character has moved away from it.
  REQUIRE(session.placements()[0].position == specPosition);
  REQUIRE(session.placements()[0].bufferRoom == 0);
  const Vec2 moved = livePosition(session, 0);
  REQUIRE(std::fabs(moved.x - specPosition.x) > 1.0f);

  // A re-compile is a fresh run: the world (and with it every movement
  // state and belief) is destroyed; the spec re-spawns at its spawn
  // position, idle, with the counters reset.
  session.apply(buffer);
  REQUIRE(session.turnCount() == 0);
  REQUIRE(session.generation() == 0);
  REQUIRE(session.turnLog().empty());
  REQUIRE(session.observations().empty());
  REQUIRE(session.world()->now() == SimTimePoint{});
  REQUIRE(session.placements()[0].position == specPosition);
  REQUIRE(livePosition(session, 0) == specPosition);
  REQUIRE(movementStatus(session, 0) == MovementStatus::kIdle);
  // Beliefs are gone with the old world: a fresh world knows nothing yet.
  REQUIRE(beliefDump(session, 0, 1) == "<none>");
}

// ---------------------------------------------------------------------------
// 4. Determinism: two identical sessions produce identical turn streams and
//    identical knowledge (proposal §7 item 4).
// ---------------------------------------------------------------------------

TEST_CASE("editor session: identical sessions turn identically",
          "[editor]") {
  const EditBuffer buffer = makeBuffer();

  // The two runs: same buffer, same placements, same orders, same turns.
  SimSession first;
  SimSession second;
  first.apply(buffer);
  second.apply(buffer);
  REQUIRE(ok(first.placeAgent(0, {5.0f, 5.0f}, "walker")));
  REQUIRE(ok(first.placeAgent(0, {3.0f, 3.0f}, "watcher")));
  REQUIRE(ok(second.placeAgent(0, {5.0f, 5.0f}, "walker")));
  REQUIRE(ok(second.placeAgent(0, {3.0f, 3.0f}, "watcher")));

  const RoomId roomB = first.report().roomIds[1];
  REQUIRE(first.issueOrder(0, MoveToRoom{roomB}) == OrderResult::kOk);
  REQUIRE(second.issueOrder(0, MoveToRoom{roomB}) == OrderResult::kOk);

  // Twenty turns: enough to cross the door and settle past arrival. The
  // turn logs are compared **per turn** — turnLog() holds only the latest
  // turn's entries (cleared per turn), so a post-loop comparison would
  // compare two empty logs and pin nothing.
  int totalEvents = 0;
  for (int i = 0; i < 20; ++i) {
    first.stepTurn();
    second.stepTurn();
    const auto &logA = first.turnLog();
    const auto &logB = second.turnLog();
    REQUIRE(logA.size() == logB.size());
    for (std::size_t n = 0; n < logA.size(); ++n) {
      REQUIRE(describeEntry(logA[n]) == describeEntry(logB[n]));
    }
    totalEvents += static_cast<int>(logA.size());
  }
  // The per-turn comparison above is not vacuous: the walk produced events.
  REQUIRE(totalEvents > 0);

  // Time and counters agree.
  REQUIRE(first.turnCount() == second.turnCount());
  REQUIRE(first.world()->now() == second.world()->now());

  // Positions and beliefs agree.
  REQUIRE(livePosition(first, 0) == livePosition(second, 0));
  REQUIRE(livePosition(first, 1) == livePosition(second, 1));
  REQUIRE(beliefDump(first, 0, 1) == beliefDump(second, 0, 1));
  REQUIRE(beliefDump(first, 1, 0) == beliefDump(second, 1, 0));
  const KnowledgeBase *kbA =
      findKnowledge(*first.world(), static_cast<EntityId>(first.placements()[0].character));
  const KnowledgeBase *kbB =
      findKnowledge(*second.world(), static_cast<EntityId>(second.placements()[0].character));
  REQUIRE(kbA != nullptr);
  REQUIRE(kbB != nullptr);
  REQUIRE(kbA->known.size() == kbB->known.size());
  REQUIRE(kbA->observations.size() == kbB->observations.size());
  REQUIRE(kbA->knownRooms.size() == kbB->knownRooms.size());
}

// ---------------------------------------------------------------------------
// 5. Guards: stepping and ordering without a world are safe no-ops /
//    rejections (proposal §7 item 5).
// ---------------------------------------------------------------------------

TEST_CASE("editor session: no-world guards", "[editor]") {
  SimSession session; // Never applied.
  REQUIRE_FALSE(session.compiled());
  REQUIRE(session.world() == nullptr);

  // A turn without a world is a safe no-op: no crash, no counter movement.
  session.stepTurn();
  REQUIRE(session.turnCount() == 0);
  REQUIRE(session.world() == nullptr);

  // Orders without a world answer kInvalidCharacter without world contact.
  REQUIRE(session.issueOrder(0, StayPut{}) == OrderResult::kInvalidCharacter);
  REQUIRE(session.issueOrder(0, MoveToRoom{RoomId{1}}) ==
          OrderResult::kInvalidCharacter);

  // The same guards hold after a reset (New / Load drops the world).
  const EditBuffer buffer = makeBuffer();
  session.apply(buffer);
  REQUIRE(session.compiled());
  REQUIRE(ok(session.placeAgent(0, {5.0f, 5.0f}, "walker")));
  session.stepTurn();
  REQUIRE(session.turnCount() == 1);
  session.reset();
  REQUIRE_FALSE(session.compiled());
  session.stepTurn();
  REQUIRE(session.turnCount() == 0);
  REQUIRE(session.issueOrder(0, StayPut{}) == OrderResult::kInvalidCharacter);
}