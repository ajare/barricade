// Blueprint editor: canonical turn stepping (the [editor] suite).
//
// Covers the SimSession's canonical turns (SIM-016 integration) and the
// spec-vs-live placement lifecycle across recompiles. Everything here links
// against editor_lib only: no imgui, no GL, no window.

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/rebuild.hpp"
#include "barricade_editor/sim_session.hpp"

#include "barricade/world/character.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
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

} // namespace

// ---------------------------------------------------------------------------
// 1. Turn stepping: a canonical turn advances time and feeds perception →
//    belief (proposal §7 item 1).
// ---------------------------------------------------------------------------

TEST_CASE("editor session: a canonical turn advances time and feeds belief",
          "[editor]") {
  const EditBuffer buffer = makeBuffer();
  SimSession session;
  session.apply(buffer);
  placeWalkerAndWatcher(session);
  const RoomId roomA = session.report().roomIds[0];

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
// 3. Spec vs. live: the placement spec is the spawn definition; a re-compile
//    resets the run (proposal §7 item 3).
// ---------------------------------------------------------------------------

TEST_CASE("editor session: specs are spawn definitions; recompile resets",
          "[editor]") {
  const EditBuffer buffer = makeBuffer();
  SimSession session;
  session.apply(buffer);
  placeWalkerAndWatcher(session);

  const Vec2 specPosition = session.placements()[0].position;
  REQUIRE(specPosition == Vec2{5.0f, 5.0f});

  // Turns never touch the spec: it is the spawn definition; the live
  // character is what turns read.
  session.stepTurn();
  REQUIRE(session.placements()[0].position == specPosition);
  REQUIRE(session.placements()[0].bufferRoom == 0);
  REQUIRE(livePosition(session, 0) == specPosition);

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
// 5. Guards: stepping without a world is a safe no-op (proposal §7 item 5).
// ---------------------------------------------------------------------------

TEST_CASE("editor session: no-world guards", "[editor]") {
  SimSession session; // Never applied.
  REQUIRE_FALSE(session.compiled());
  REQUIRE(session.world() == nullptr);

  // A turn without a world is a safe no-op: no crash, no counter movement.
  session.stepTurn();
  REQUIRE(session.turnCount() == 0);
  REQUIRE(session.world() == nullptr);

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
}
// ---------------------------------------------------------------------------
// 6. Turn phase walk: the editor's turn-mechanics view. The session drives
//    the Scheduler's step lifecycle phase by phase over one StepCursor —
//    the same code path stepTurn uses — so a fully walked turn is
//    bit-identical to a stepped one, and the walk never rewinds.
// ---------------------------------------------------------------------------

TEST_CASE("editor turn walk: a full walk matches a stepped turn", "[editor]") {
  const EditBuffer buffer = makeBuffer();

  // The reference: one canonical turn via stepTurn.
  SimSession stepped;
  stepped.apply(buffer);
  placeWalkerAndWatcher(stepped);
  stepped.stepTurn();

  // The walked session: every substep one at a time (the first run starts
  // the turn), visiting the canonical phase order.
  SimSession walked;
  walked.apply(buffer);
  placeWalkerAndWatcher(walked);
  REQUIRE(walked.walkPhase() == 0); // idle before the first substep.
  REQUIRE(walked.runNextSubstep() == Status::kOk); // starts turn 1, phase 1.
  while (walked.walkActive()) {
    REQUIRE(walked.runNextSubstep() == Status::kOk);
  }
  REQUIRE(walked.walkComplete());
  REQUIRE(walked.walkPhase() == 6);

  // The walk and the step land on the same world: same clock, same turn
  // count, same observations, same belief.
  REQUIRE(walked.world()->now() == stepped.world()->now());
  REQUIRE(walked.turnCount() == stepped.turnCount());
  REQUIRE(walked.observations().size() == stepped.observations().size());
  REQUIRE(walked.observations().size() >= 2);
  REQUIRE(beliefDump(walked, 0, 1) == beliefDump(stepped, 0, 1));
  REQUIRE(beliefDump(walked, 1, 0) == beliefDump(stepped, 1, 0));
}

TEST_CASE("editor turn walk: the phase sequence is the canonical five",
          "[editor]") {
  SimSession session;
  session.apply(makeBuffer());
  placeWalkerAndWatcher(session);

  // 1 snapshot → 2 time → 3 scheduled → 4 system (one substep per system) → 5 resolve.
  REQUIRE(session.runNextSubstep() == Status::kOk); // phase 1.
  REQUIRE(session.walkPhase() == 2);
  REQUIRE(session.runNextSubstep() == Status::kOk); // phase 2 (time +1).
  REQUIRE(session.walkPhase() == 3);
  REQUIRE(session.world()->now().time_since_epoch() == SimDuration{1});
  REQUIRE(session.runNextSubstep() == Status::kOk); // phase 3.
  REQUIRE(session.walkPhase() == 4);
  // Phase 4 runs one substep per registered system; the walk stays in
  // phase 4 until the last one, after which event resolution (phase 5) is
  // next. The count is read from the session, not hardcoded — the system
  // count itself is pinned by the "steps per system" test above.
  const int systemCount = static_cast<int>(session.walkSystemCount());
  for (int system = 0; system < systemCount - 1; ++system) {
    REQUIRE(session.runNextSubstep() == Status::kOk); // a phase-4 system.
    REQUIRE(session.walkPhase() == 4);
  }
  REQUIRE(session.runNextSubstep() == Status::kOk); // the last system.
  REQUIRE(session.walkPhase() == 5); // resolve is next.
  REQUIRE(session.walkSystemsDone() == static_cast<std::size_t>(systemCount));
  REQUIRE(session.runNextSubstep() == Status::kOk); // phase 5 (resolve).
  REQUIRE(session.walkComplete());
  REQUIRE(session.walkPhase() == 6);
  // The walk is spent. The next run begins a *fresh* turn and steps it —
  // the walk only ever moves forward, it never rewinds into the turn that
  // just finished.
  REQUIRE(session.runNextSubstep() == Status::kOk);
  REQUIRE(session.turnCount() == 2);
  REQUIRE(session.walkPhase() == 2); // the new turn's phase 1 has run.
}

TEST_CASE("editor turn walk: fast-forward and no rewind", "[editor]") {
  SimSession session;
  session.apply(makeBuffer());
  placeWalkerAndWatcher(session);

  // Fast-forward to phase 2: phases 1-2 run, the clock advances by one.
  REQUIRE(session.runUntilPhase(2) == Status::kOk);
  REQUIRE(session.walkPhase() == 3); // phase 2 is done; 3 is next.
  REQUIRE(session.world()->now().time_since_epoch() == SimDuration{1});

  // Clicking an earlier phase is a no-op: no rewind, the clock stands.
  REQUIRE(session.runUntilPhase(1) == Status::kOk);
  REQUIRE(session.walkPhase() == 3);
  REQUIRE(session.world()->now().time_since_epoch() == SimDuration{1});

  // Out-of-range phases fail closed.
  REQUIRE(session.runUntilPhase(0) == Status::kFailure);
  REQUIRE(session.runUntilPhase(6) == Status::kFailure);

  // Fast-forward to the end: the turn completes.
  REQUIRE(session.runUntilPhase(5) == Status::kOk);
  REQUIRE(session.walkComplete());
  REQUIRE(session.walkPhase() == 6);
  REQUIRE(session.turnCount() == 1);
}

TEST_CASE("editor turn walk: the system update steps per system", "[editor]") {
  SimSession session;
  session.apply(makeBuffer());
  placeWalkerAndWatcher(session);
  const std::size_t systems = session.walkSystemCount();
  REQUIRE(systems == 10); // installSimulationSystems' canonical recipe.

  // Up to the first system: phases 1-3 then system 0.
  REQUIRE(session.runSystemThrough(0) == Status::kOk);
  REQUIRE(session.walkPhase() == 4);
  REQUIRE(session.walkSystemsDone() == 1);

  // Up to the third system.
  REQUIRE(session.runSystemThrough(2) == Status::kOk);
  REQUIRE(session.walkSystemsDone() == 3);

  // An already-run system is a no-op — no rewind inside phase 4.
  REQUIRE(session.runSystemThrough(1) == Status::kOk);
  REQUIRE(session.walkSystemsDone() == 3);

  // Out-of-range systems fail closed.
  REQUIRE(session.runSystemThrough(-1) == Status::kFailure);
  REQUIRE(session.runSystemThrough(static_cast<int>(systems)) == Status::kFailure);

  // Through the last system, then resolve to complete the turn.
  REQUIRE(session.runSystemThrough(static_cast<int>(systems) - 1) == Status::kOk);
  REQUIRE(session.walkSystemsDone() == systems);
  REQUIRE(session.runUntilPhase(5) == Status::kOk);
  REQUIRE(session.walkComplete());
}

TEST_CASE("editor turn walk: stepTurn completes an in-progress turn",
          "[editor]") {
  SimSession session;
  session.apply(makeBuffer());
  placeWalkerAndWatcher(session);

  // Start a turn and run through phase 2 (the clock advanced by one).
  REQUIRE(session.runUntilPhase(2) == Status::kOk);
  REQUIRE(session.turnCount() == 1);
  REQUIRE(session.world()->now().time_since_epoch() == SimDuration{1});

  // stepTurn completes this turn (phases 3-5); it does not start a second
  // driver on the same world, so the turn count and the clock stand.
  session.stepTurn();
  REQUIRE(session.turnCount() == 1);
  REQUIRE(session.walkComplete());
  REQUIRE(session.world()->now().time_since_epoch() == SimDuration{1});

  // A fresh stepTurn now starts the next turn.
  session.stepTurn();
  REQUIRE(session.turnCount() == 2);
  REQUIRE(session.world()->now().time_since_epoch() == SimDuration{2});
}

TEST_CASE("editor turn walk: no-world guards", "[editor]") {
  SimSession session; // Never applied.
  REQUIRE_FALSE(session.compiled());
  REQUIRE(session.walkPhase() == 0);
  REQUIRE_FALSE(session.walkActive());
  REQUIRE_FALSE(session.walkComplete());
  REQUIRE(session.walkSystemCount() == 0);
  REQUIRE(session.walkSystemsDone() == 0);
  REQUIRE(session.runNextSubstep() == Status::kFailure);
  REQUIRE(session.runUntilPhase(3) == Status::kFailure);
  REQUIRE(session.runSystemThrough(0) == Status::kFailure);
  REQUIRE(session.turnCount() == 0);
}

TEST_CASE("editor: the phase-3 scheduled-work peek is empty and safe",
          "[editor]") {
  // The shipped simulation never schedules one-shot tasks (the scheduler's
  // task queue is an extension point), so the Turn view's phase-3 peek is
  // empty — and it must be safe on an uncompiled session too.
  SimSession session;
  REQUIRE(session.dueScheduledTasks().empty()); // no world yet.

  session.apply(makeBuffer());
  placeWalkerAndWatcher(session);
  REQUIRE(session.dueScheduledTasks().empty()); // compiled: nothing due.

  // A full turn schedules and runs no tasks, so it stays empty.
  session.stepTurn();
  REQUIRE(session.dueScheduledTasks().empty());
  REQUIRE(session.walkComplete());
}
