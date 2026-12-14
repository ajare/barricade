# Proposal — Blueprint Editor: Turn stepping and movement orders

**Type:** Tooling · **Follows:** [#69 — Blueprint editor](https://github.com/ajare/barricade/issues/69) ✅, [observation view](blueprint-editor-observations.md) ✅
**Ticket:** none (proposal-only, per request) — implemented directly on request, no separate issue opened
**Status:** Implemented (§11)
**Depends on:** SIM-015 (#15, player orders: `interpretOrder`, `OrderResult`, `OrderRejected`) ✅, SIM-016 (#16, turn resolution: `installSimulationSystems`, the canonical turn) ✅, SIM-013/014 (perception + knowledge, already consumed by the observation view) ✅, #69 (the editor itself) ✅ · **Blocks:** nothing (tooling)

---

## 1. Purpose

Give the editor its **first real unit of time**. The observation view's
"Step perception" button was always a stopgap — perception is stepped
manually because, when it shipped (SIM-013), there was nothing honest to
step it *beside*: no scheduler integration, no movement, no time. That
deferral is on record ("**No movement, no playback loop** … Movement
integration is a later, larger step" — observation proposal §2), and the
two pieces it waited for have now landed:

- **SIM-015** shipped the order surface: `interpretOrder` turns player
  intent (`MoveToRoom`, `StayPut`) into committed movement plans, with
  explicit outcomes and the `OrderRejected` report event.
- **SIM-016** shipped the turn: `installSimulationSystems` registers the
  canonical system order (movement → perception → knowledge), and one
  `Scheduler::step()` is one consistent, documented turn.

This proposal connects both to the editor: place agents, **order them
around the blueprint**, **step canonical turns**, and watch the result —
agents walking routes through doors, sight-lines tracking them, knowledge
updating, and *rejected orders becoming visible during authoring* ("this
room is unreachable from here" is exactly the kind of feedback a blueprint
author needs, and today it only exists in unit tests).

The editor remains a *consumer* of the public core API only: nothing in
`barricade_core` changes, and nothing in the simulation may depend on the
editor. SIM-015/016 already ship everything needed (`interpretOrder`,
`PlayerOrder`, `OrderResult`, `OrderRejected`, `installSimulationSystems`,
`Scheduler`) — all public.

## 2. Non-goals (v1)

- **No serialisation.** Turns, orders, positions and movement state are
  **session state**, exactly like the observation view's placements: the
  `barricade.blueprint` file format is untouched (rooms + doors only), and
  nothing is written on save. Input recording for replay belongs to
  SIM-065, not here.
- **No auto-play, no timer.** One button press = one turn, manually, as
  today. A "play at N turns/s" mode would drag wall-clock coupling into a
  tool whose whole point is deterministic stepping; it is UI sugar over
  `stepTurn` for whoever asks.
- **No path-tool execution.** The path tool's contract is inspection
  ("paths are never executed"); it stays pure. The walk-a-route workflow
  is covered without crossing that boundary: place an agent at the path's
  start room, order it to the end room.
- **No M2 machinery.** The panel issues M1 orders only — no objectives,
  plans, decisions or diagnostics (SIM-017→028); when those land, they get
  their own surface.
- **No agent dragging / editing-in-place.** Click-to-place, click-to-select,
  delete, as today.
- **No threats, no per-definition senses** (SIM-039/040), **no multi-viewport**,
  **no run comparison or replay** (SIM-065).

## 3. Current state (what exists to build on)

`SimSession` ([sim_session.hpp](../../tools/blueprint_editor/include/barricade_editor/sim_session.hpp))
owns the editor's runtime counterpart to the `EditBuffer`: a fresh
`WorldState` per Apply & compile, transient `AgentPlacement` specs
re-applied (re-spawned) after every compile through `RebuildReport::roomIds`,
an `ObservationCollector` subscribed to the fresh bus, and `stepPerception()`
(`updatePerception` + `resolve`). `installKnowledge` already runs at apply
time, so observations become belief. The observation view inspects
`KnowledgeBase` per selected agent; the viewport draws agents and
sight-lines from live state.

The app shell ([app.hpp](../../tools/blueprint_editor/include/barricade_editor/app.hpp),
[app.cpp](../../tools/blueprint_editor/src/app.cpp)) gates placing and
stepping on a clean compile (`compiled && !bufferDirty`), and the thin-shell
rule keeps every piece of logic in `editor_lib` (imgui-free, covered by the
`[editor]` suite: `tests/test_editor*.cpp`, built with
`BARRICADE_BUILD_TOOLS=ON`).

What is missing is precisely what SIM-015/016 now provide: there is no
`Scheduler` in the session, no movement, no orders, and no time — the
session world's clock never advances.

## 4. Architecture

### 4.1 The session gains a scheduler and a turn step

`SimSession` gains a `Scheduler scheduler_` member (default step: one
second, matching the core default) and adopts the SIM-016 setup recipe at
apply time, beside the existing `installKnowledge` call:

```cpp
void SimSession::apply(const EditBuffer &buffer) {
  // ... fresh world, replay blueprint, compile, add definition, ...
  installKnowledge(*world_);                    // existing
  installSimulationSystems(scheduler_);         // new: the canonical order
  // ... subscribe collector, re-apply placements ...
}
```

New method:

```cpp
/// \brief Run one canonical turn: scheduler_.step(*world_) — movement,
/// perception, knowledge prune, event resolution (SIM-016's order).
void stepTurn();
```

The generation counter becomes the **turn count**; `world_->now()` gives
the simulation time for the status bar ("turn 7, t=7s"). `stepPerception`
stays in the library (tested, harmless — the "sample without time" probe)
but the UI stops offering it: **one button, one time model** (Q1).

### 4.2 Order issuance

```cpp
/// \brief Issue an order to a placed agent: interpretOrder against the
/// live character. Maps the placement index; unspawned/foreign placements
/// fail without touching the world. Surfaces the OrderResult to the caller.
OrderResult issueOrder(std::size_t placementIndex, const PlayerOrder &order);
```

The editor-facing wrapper does two things the raw call does not: maps the
**placement index** (the UI's selection currency) to the live
`CharacterId`, and refuses unspawned placements (flagged specs) without
reaching the world. The `OrderResult` goes to the status bar; the
`OrderRejected` event reaches the log through the bus (4.3) — no
special-casing, the SIM-015 report channel works as designed.

### 4.3 Event collection: from observations to a turn log

`ObservationCollector` stays as-is (per-step observation set, sight-lines).
A second, small subscriber — a **turn event log** — collects the events
that make a turn *readable*:

| Event | Why it is in the log |
|---|---|
| `MovementCompleted`, `MovementInterrupted` | arrivals and interruptions (with reasons) |
| `CharacterEnteredRoom` | room crossings — the door machinery made visible |
| `OrderRejected` | the authoring feedback this feature exists for |
| `ObservationMade` | already collected; the log may reference counts |

Cleared per turn like the collector; capped (Q3). The log is the
editor's answer to "what just happened, and why didn't my order work?"

### 4.4 Placements vs. live movement (the one real subtlety)

Placement specs (`{label, bufferRoom, position}`) remain the **spawn
definition**; a moving character's live position diverges from its spec.
Apply & compile destroys the world and re-spawns every spec at its spawn
position — **the run resets**. That is the session's founding model (fresh
world per compile: room ids are re-issued, the world is non-movable), and
this proposal keeps it honestly rather than working around it:

- Turns are session state; recompiling starts a fresh run. Documented,
  not fixed.
- The UI distinguishes **spec** (spawn room/position) from **live**
  (current room/position, read from `findCharacter`) per agent — after a
  crossing these differ, and showing both is the point.
- `MovementState` (`kMoving`/`kIdle`, destination, remaining leg) is
  surfaced in the Inspector for the selected agent — the plan the order
  committed, made inspectable.

### 4.5 Rendering

Agents are already drawn from live state, so **movement through doors is
visible for free**: positions advance each turn, room crossings happen,
doors open and restore at crossings (the runtime view draws door state).
Sight-lines (per-turn observation set) now track *moving* targets — the
observation view's original promise, with the targets finally moving. No
viewport architecture changes; the additions are readouts (live vs. spec,
movement state), not new rendering layers.

### 4.6 Thin-shell rule (unchanged)

All logic — scheduler ownership, `stepTurn`, `issueOrder`, the log
collector, the spec/live mapping — lives in `editor_lib`, imgui-free and
covered by the `[editor]` suite without a display. `app.cpp`/`viewport.cpp`
stay thin renderers over it: a button, a room picker, two order buttons,
a log list, readouts.

## 5. UI layout and interaction (v1)

- **"Step turn" button** replaces "Step perception" (same gating:
  compiled + clean buffer — stepping a stale world would show something
  that does not match the buffer being edited). Status bar:
  `turn 7, t=7s: 3 observation(s), 1 event(s)`.
- **Order panel** (Inspector section for the selected agent): destination
  room picker listing buffer rooms (mapped through `report().roomIds`),
  **Move** and **Stay put** buttons; the `OrderResult` of the last order
  in the status bar (`order: kUnreachable — no finite-weight route`);
  `OrderRejected` entries in the turn log with their reason.
- **Turn log panel** (Perception panel extension or a sibling dock): the
  current turn's event stream (4.3), with the turn counter.
- **Inspector readouts**: per agent — live room/position vs. spec,
  movement status/destination; knowledge inspection unchanged.
- **Path tool: unchanged.** Its panel keeps its "not executed" wording;
  the walk-a-route workflow is place + order (§2).

## 6. File format

**Unchanged.** Rooms + doors only; placements, orders, turns, positions
and movement state are never serialised (the observation proposal's
lossless-round-trip invariant stands). New/Clear/Load drop the session as
today — a loaded file starts a fresh, untimed world until turned.

## 7. Testing story

`[editor]` suite (headless; `BARRICADE_BUILD_TOOLS=ON`), extending
`tests/test_editor*.cpp` — the established pattern (library-level asserts,
no display):

1. **Turn stepping** — `stepTurn` advances `world.now()` by one step and
   runs the canonical order: an agent with a committed plan moves; an
   observer's belief updates across turns; the turn counter tracks.
2. **Order issuance** — `issueOrder` surfaces every reachable `OrderResult`:
   `kOk` (plan committed, `findMovement` `kMoving`), `kAlreadyTrue` (order
   to the agent's current room), `kInvalidTarget` / `kUnreachable` (isolated
   room in the fixture blueprint) with `OrderRejected` in the log;
   unspawned placements refused without world contact.
3. **Spec vs. live** — after turns move an agent, the spec is unchanged
   and the live readout differs; after a re-compile (apply), the agent is
   back at its spec position, idle (the run resets — pinned, documented).
4. **Determinism** — two sessions built from the same buffer with the same
   placements and the same order/step sequence produce identical turn logs
   and knowledge state (the editor-side reproducibility criterion).
5. **Gating** — `stepTurn`/`issueOrder` against a stale or uncompiled
   session behave as documented (no-op/failure, no partial state).

## 8. Phased plan

1. **Phase 1 — the turn** (library): `SimSession` scheduler + `stepTurn`
   + turn counter; tests 1, 4. No UI change beyond relabelling the button.
2. **Phase 2 — orders** (library + shell): `issueOrder`, the turn event
   log collector, the order panel and log panel; tests 2, 5.
3. **Phase 3 — readability** (shell + docs): spec-vs-live and movement
   readouts in the Inspector/viewport; `docs/systems/blueprint-editor.md`
   update (observation view → simulation view wording); the
   observation-view proposal's §2 deferral note marked resolved.

## 9. Open questions

- **Q1 — keep "Step perception" in the UI?** Recommendation: **no** — one
  button, one time model; the library API stays for the suite. Alternative:
  keep both (a "sample without time" probe), at the cost of two time
  models in one tool.
- **Q2 — where does the order panel live?** Recommendation: an **Orders**
  section in the Inspector (it is per-selected-agent state, like the
  knowledge inspection). Alternative: the Perception panel (puts orders
  next to the observations they produce).
- **Q3 — turn log scope and cap.** Recommendation: the movement/order/
  observation subset (4.3), capped per turn with an overflow marker (the
  editor is not a replay recorder; SIM-065 owns complete input capture).
- **Q4 — placement changes mid-run.** Placing/removing an agent acts on
  the current world immediately (today's behaviour); should it also reset
  the run (turn counter to 0)? Recommendation: **no reset** — the run
  continues with the new cast; a re-compile is the documented reset point.
- **Q5 — session seed.** The session world is constructed with the core
  default seed; movement, perception, knowledge and orders consume no
  randomness, so runs are deterministic regardless (the SIM-016
  reproducibility criterion holds editor-side). Recommendation: document
  it; no seed UI until a system consumes randomness.

## 10. Downstream notes

- **SIM-065 (replay):** when input recording lands, the order stream this
  feature produces is exactly the input journal replay needs; the turn log
  (4.3) is a candidate seed for that format — worth keeping the entries
  by-value and ordered.
- **M2 (SIM-017→028):** objectives, plans and decisions will eventually
  deserve their own editor surface (decision diagnostics, SIM-029); this
  proposal's order panel is the placeholder shape they extend, not the
  final one.
- **Issue #71 (editor bugs)** is independent of this work; nothing here
  blocks or overlaps it.

## 11. Implementation notes

Implemented as specified, with the deviations below recorded.

**Shipped as designed:**

- `SimSession` owns a per-apply `Scheduler` (`std::unique_ptr`, rebuilt on
  every `apply` — re-registering systems on a kept scheduler would
  double-run them, the system list is not a set) with
  `installSimulationSystems` + `installKnowledge` per the SIM-016 recipe;
  `stepTurn()` is one `Scheduler::step()`, `turnCount()` counts turns, and
  `reset()`/`apply()` reset the run (spec positions, idle, counters zero).
- `issueOrder(placementIndex, PlayerOrder)` maps the index, refuses
  unspawned/out-of-range placements with `kInvalidCharacter` without world
  contact, and passes `interpretOrder`'s result through; `OrderRejected`
  reaches the log through the bus, no special channel.
- `TurnEventCollector` subscribes the four turn-relevant types
  (`MovementCompleted`, `MovementInterrupted`, `CharacterEnteredRoom`,
  `OrderRejected`), stores `{when, AnyEvent}` by value (the `EventRecorder`
  pattern), cleared per turn. Formatting stays in the shell (the
  fail-closed `get_if` chain in `app.cpp`), so the library never formats UI
  text.
- UI: "Step perception" → **"Step turn"** (Q1 resolved as recommended —
  `stepPerception` remains a library-only time-less probe); Orders section
  with destination picker + Move/Stay + `OrderResult` in the status bar;
  turn log panel (capped at 16 shown entries with an overflow marker, Q3);
  viewport draws, picks and range-circles agents at their **live**
  positions (`livePositionOf`), with the spec-vs-live + movement readout in
  the Agents section; path tool untouched; file format untouched.

**Deviations (recorded):**

- **Q2 resolved differently than recommended**: the Orders section lives in
  the **Perception panel** (next to the agent list it acts on), not the
  Inspector — selection and the knowledge readout are already there, and
  the Inspector stays document-focused (rooms/doors/walls/paths).
- **`orderTargetRoom` is a buffer room index**, not a world `RoomId` — the
  same spec-vs-world discipline as `AgentPlacement::bufferRoom`, mapped
  through `report().roomIds` at issue time (a stored `RoomId` would go
  stale across room removals).
- **Knowledge section comment corrected**: turns advance simulation time,
  so ages/staleness are honest (the old "session freezes time" note is
  gone); the per-agent live readout covers the proposal's "Inspector
  readouts" item within the Perception panel.
- **Two counters, not one**: §4.1 said "the generation counter becomes the
  turn count"; since `stepPerception` stays in the library (§4.1/Q1), the
  implementation keeps **both** — `generation()` counts time-less probe
  calls, `turnCount()` counts turns — rather than repurposing one.

**Review fixes (folded in):**

- **Order-target reset discipline** (shell review, MAJOR): `orderTargetRoom`
  is a buffer index, and room removal re-indexes later rooms (load/new
  replace the document) — a surviving index would silently order to a
  *different* room. `resetOrderTarget` now runs at the same four sites as
  `resetPathTool` (load, New, both Remove-room paths), mirroring the path
  tool's existing guard against exactly this hazard. The pick still survives
  agent switches and buffer edits (it is per-document, not per-agent).
- **Stale vs. unspawned messaging**: the Orders section distinguishes
  "(not placed — Apply & compile to place)" (flagged spec) from "Stale —
  Apply & compile to order" (placed, buffer ahead of the world) — the door
  panel's staleness pattern.
- **Combo preview consistency**: the destination combo's closed preview and
  its items share one label helper (`<unnamed>` fallback, `[INVALID]`
  marker), so the preview never diverges from the list.
- **Spec-vs-live completed**: the Agents section now reads out both halves
  — "live: (x, y) in R · moving/idle" and "spec: (x, y) in R" — closing
  §5's "live room/position vs. spec" honestly.

## 12. Follow-up: plan breakdown and viewport route

A follow-up request after the implementation shipped: **show a breakdown of
the selected agent's plan** — for movement, the path — **and a toggle to
show the path in the viewport**. Shipped as:

- **Library** — `plannedRoutePoints(const MovementState &)`
  (sim_session.hpp): the drawable route assembly — every leg's waypoints in
  order, consecutive legs bridged by straight segments (a `DoorCrossing`
  carries no waypoints of its own; the bridge is the honest drawing of the
  door hop), ending at the arrival point. Empty when idle. Route assembly
  is real geometry logic, so per the thin-shell rule it lives in
  `editor_lib` — tested: idle-empty, the commit-instant route, waypoint
  order, the arrival endpoint, and mid-walk stability.
- **Orders-section breakdown** — for a moving agent: the room chain
  (`a → b → c`), the current phase (`leg i/n (room) · walking / crossing
  into R · X.X m left`), and a **Plan details** tree **in execution
  order** — leg 0, crossing 0, leg 1, crossing 1, …, arrival (legs and
  crossings share indices, so one loop walks the plan in the order the
  character walks it): per leg (room, length, waypoint count, current
  marker), per crossing (door index with its `t`/width from the compiled
  door, target room, current marker), and the arrival point. Entries are
  **coloured by progress** — complete (green), current (white), pending
  (light grey); a leg's walk counts as complete once the plan has moved
  past it, including while its crossing is being paid, so exactly one
  entry is "current" at a time.
- **Viewport toggle** — a "Show plan in viewport" checkbox (`AppState::
  showPlanPath`) draws the selected agent's plan as a magenta route overlay
  in **both** views, with an arrival-point dot — a hue distinct from the
  path tool's cyan inspection routes. The overlay follows the selection
  (deselecting hides it); the flag survives until changed.

The breakdown reads committed plan state only (`MovementState` is public —
no new core surface), and the overlay is presentation over
`plannedRoutePoints`.

**Verification:** the two route-assembly cases pin the contract —
single-leg assembly (endpoint/order/size) and the multi-leg bridge
contract (three-room corridor: bridge length == `2 × kDoorwayClearance`,
bridge endpoints adjacent in the route) — inside the `[editor]` suite
(73 cases / 861 assertions); the Plan-details tree walks legs and
crossings in execution order with exactly one "← current" marker (the leg
while `kLeg`, its crossing while `kCrossing`). The shell re-passes
`-fsyntax-only -Wall -Wextra` against the vendored imgui.

**Verification:** the `[editor]` suite passes headlessly against
`editor_lib` (73 cases / 861 assertions as of §12; §11 shipped at 71 /
827, the delta being §12's two route-assembly cases — including the six
§7 cases in `tests/test_editor_turns.cpp`, the fifth split into
order-outcomes and unspawned-guard cases after review); the core suite is
unchanged (243 cases / 253,641 assertions). The imgui shell (`app.cpp`,
`viewport.cpp`,
`main.cpp`) was syntax-checked against the vendored imgui; a full editor
build additionally needs the toolchain deps the container lacks
(`libglfw3-dev`, a nfd backend — GTK or dbus) under
`BARRICADE_BUILD_TOOLS=ON`.