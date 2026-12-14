# Proposal — Blueprint Editor: Observation view (agents + perception)

**Type:** Tooling · **Follows:** [#69 — Blueprint editor](https://github.com/ajare/barricade/issues/69) ✅ and SIM-013 (#13, basic perception) ✅
**Ticket:** none (proposal-only, per request) — this doc is the design; the implementation is complete (§10).
**Status:** Implemented
**Depends on:** SIM-013 (#13, perception: `Observation`, `Senses`, `updatePerception`, `ObservationMade`) ✅, SIM-010 (#10, `spawnCharacter` / `AgentCatalog`) ✅, SIM-009 (#9, Blueprint/Environment split) ✅ · **Blocks:** nothing (tooling)

---

## 1. Purpose

Make the editor able to **show perception happening**: place a few agents
into a blueprint, run the perception system once, and *see* which agents
detect which — as sight-lines in the viewport plus a readable observation
log — instead of inferring it from unit tests.

This is the observation half of making the editor a simulation *window*,
not just a blueprint author. It is deliberately the smallest possible step
in that direction:

1. **See the rules bite**: same-room / range / line-of-sight detection made
   visible on real geometry — a sight-line that stops at a wall in a concave
   room is the kind of thing no assertion shows as clearly.
2. **Validate perception authoring-by-eye**: as SIM-039/040 add threat
   senses, this is the surface a designer will use to sanity-check them.

The editor remains a *consumer* of the public core API only: this feature
must not require changes to `barricade_core`, and nothing in the simulation
may depend on the editor. (SIM-013 already ships everything needed:
`spawnCharacter`, `AgentCatalog`, `updatePerception`, `Observation`,
`ObservationMade` — all public.)

## 2. Non-goals (v1)

- **No agent persistence.** Placed agents are **transient** session state.
  The `barricade.blueprint` file format is untouched (still rooms + doors
  only); agents are never serialised, and a New/Clear drops them. This keeps
  the format's lossless round-trip invariant intact and defers the
  "where does scenario data live" question.
- **No movement, no playback loop.** Perception consumes no simulation time,
  so a manual **"Step perception"** button is sufficient; there is no
  scheduler, no ticking, no agents walking. (Movement integration is a
  later, larger step — *resolved*: it shipped as turns + orders, see
  [blueprint-editor-turns-and-orders.md](blueprint-editor-turns-and-orders.md);
  the UI's stepping unit is now "Step turn", and `stepPerception` remains
  only as a time-less library probe.)
- **No threats, no per-definition senses.** All placed agents are characters
  sharing one definition with the `kSameRoom` capability. Threat placement
  and definition-authored senses arrive with SIM-039/040.
- **No knowledge base.** We show *observations as generated* (the SIM-013
  output), not what an agent *believes* — that is SIM-014's `KnowledgeBase`.
- **No other observation kinds.** Only `kSameRoom` exists; no sound,
  lighting, or cross-room sight.
- **No agent dragging / editing-in-place.** v1 placement is click-to-place,
  click-to-select, delete. Dragging an agent is a later nicety.
- **No multi-viewport.** One viewport, as today.

## 3. Current state (what exists to build on)

`AppState` ([app.hpp](../../tools/blueprint_editor/include/barricade_editor/app.hpp))
owns an `EditBuffer`, a `RebuildReport`, and a standalone compiled
`Environment`; the viewport draws the buffer (definition view) or the
compiled walls/doors (runtime view); the path tool queries the compiled
environment. There is **no `WorldState`, no entity registry, no
`AgentCatalog`, no event bus, and no ticking** — the original proposal's
"no simulation playback / runtime state" non-goal (which the read-only
path tool already reopened as precedent).

Two facts shape the design:

- **`RebuildReport` mints a fresh `Blueprint` per Apply & compile**, with
  `RoomId`s re-issued per blueprint (1..n in room order) and never persisted
  ([rebuild.hpp](../../tools/blueprint_editor/include/barricade_editor/rebuild.hpp)).
  Runtime identity is therefore per-compile.
- **`WorldState` is non-copyable and non-movable** (SIM-003), and its
  `Blueprint` grows by design (no reset). So the session cannot mutate a
  world's blueprint in place across edits; it rebuilds.

## 4. Architecture

### 4.1 The simulation session (the real first piece)

Agent placement and perception both need a **`WorldState`** to live in, and
the editor does not have one. The session introduces it as the **single
runtime owner**:

- `AppState` gains a `std::unique_ptr<WorldState> world` (unique_ptr because
  `WorldState` is non-movable and is recreated per compile).
- **Apply & compile** becomes: rebuild the blueprint from the buffer
  (as today) → construct a **fresh `WorldState`** → populate its blueprint
  (rooms + doors, in buffer order, so re-issued ids match `RebuildReport`) →
  `world->environment().compile(...)` → add the agent definition(s) to the
  world's `AgentCatalog` → **re-apply transient agent placements** (see
  §4.2) → subscribe the observation collector to the new bus.
- The viewport, inspector and path tool switch their compiled-environment
  reads from `state.env` to `state.world()->environment()`. This is a
  mechanical substitution; `RebuildReport.roomIds` still maps buffer rooms to
  compiled `RoomId`s, and the staleness rule (`bufferDirty` ⇒ last result is
  stale) is unchanged.

**Why a fresh world per compile, and why it replaces `state.env`:** the
blueprint and its ids are per-compile anyway, `Blueprint` cannot be reset in
place, and SIM-003's philosophy is one authoritative owner of runtime state —
keeping a second, standalone `Environment` beside a `WorldState` would be a
duplicate that can drift. The cost (rebuilding a small world on each compile,
re-subscribing the collector) is negligible and deterministic.

*Alternative considered:* keep `state.env` for viewing and add a separate
perception-only `WorldState` (lower blast radius, touches no existing code).
Rejected: two compiled environments derived from one blueprint is exactly
the second-source-of-truth the repo avoids; the substitution in §4.1 is
mechanical.

### 4.2 Transient agent placements

Placements are **session state, not document state**, but they must survive
recompiles (a geometry edit shouldn't wipe the agents you're observing). So
the session stores a small vector of **placement specs** —
`{ label, bufferRoomIndex, position }` — and re-applies them after every
rebuild:

- On each fresh world, each spec is turned into a real character via
  `spawnCharacter(world, definition, room, position)`, mapping
  `bufferRoomIndex → RoomId` through `RebuildReport.roomIds` (the same
  indirection doors and the path tool already use).
- `spawnCharacter` validates strictly-interior placement for free; a spec
  whose position no longer lands inside its (possibly edited or now-skipped)
  room **fails and is flagged** — kept and marked invalid in the UI rather
  than silently dropped, matching the editor's "keep and flag" rebuild
  philosophy. The author fixes or deletes it.
- Placements are never written to the file; New/Clear empties them.

v1 uses **one shared character definition** ("Observer") added to each
world's catalog; all placed agents share it (all have `kSameRoom` anyway).
Labels distinguish agents in the UI. Per-definition senses are a SIM-039/040
concern.

### 4.3 Placement interaction

- A **"Place agent"** tool toggle (toolbar). While active, a left-click in a
  room places an agent at the clicked world position; `spawnCharacter`
  rejects non-interior clicks with a status message (no silent failure).
  Placement requires a clean compile (`!bufferDirty`) — the same staleness
  gate the path tool uses — so agents always sit against the environment
  being drawn.
- Click an existing agent to **select** it (it and its perception-range
  circle highlight); **Delete** removes it. No dragging in v1.
- Agents draw as a labelled dot in the viewport; the selected agent shows a
  translucent `kPerceptionRange` circle (the constant is public, so the
  radius is honest).

### 4.4 Stepping perception and collecting observations

- A **"Step perception"** button runs the *real* system, not a re-implementation:
  subscribe an editor-side **`ObservationCollector`** (the library analogue
  of the test `EventRecorder`) to the world's bus for `ObservationMade`, call
  `updatePerception(*world)`, then `world->events().resolve()`, and read the
  collected observations. This exercises stamping, the bus, and the event
  payload exactly as the simulation does.
- Each step replaces the displayed observation set (the collector clears per
  step); a **generation counter** increments so the UI can say "step N".
  Observations carry observer/observed `EntityId`s, `room`, `position`,
  `time`, `confidence`, `reason` — everything needed to draw and list them.

### 4.5 Rendering the observations

- **Sight-lines:** for each collected observation, a line from the observer's
  position to the observed entity's position (both resolvable from
  `AgentState` / the observation snapshot), drawn in the viewport. Only
  observations that *were* generated are drawn — unsuccessful detection draws
  nothing, which is the point.
- **Observation log:** a dockable **Perception** panel (alongside Blueprint /
  Viewport / Inspector / Status) listing the current step's observations
  (observer → observed, room, confidence, reason) and the generation counter,
  with the Step-perception and Place-agent controls. Selection in the log
  highlights the matching sight-line.

### 4.6 Thin-shell rule (unchanged)

All new logic — world/session ownership, placement-spec management and
re-validation, perception stepping, observation collection — lives in
**`editor_lib`** (pure, imgui-free, testable), in a new module
`sim_session.hpp/cpp` (plus the collector). The imgui shell
(`app.cpp`/`viewport.cpp`) only renders and forwards input, exactly as the
editor's existing layers do.

## 5. UI layout and interaction (v1)

| Surface | Addition |
| --- | --- |
| Toolbar | **Place agent** toggle; **Step perception** button (enabled when compiled and ≥1 agent). |
| Viewport | Agent dots + labels; selected agent's `kPerceptionRange` circle; observation sight-lines. |
| New **Perception** panel | Generation counter; Step-perception; agent list (select/delete); observation log for the current step. |
| Inspector / Status | Selected-agent readout; placement/validation messages. |

Views: agents and sight-lines are drawn in **both** the definition and
runtime views (they are world-space overlays); placement requires a clean
compile. (Open question Q1.)

## 6. File format

**Unchanged.** The `barricade.blueprint` v1 document stays rooms + doors.
Agent placements are transient session state and are never serialised; the
lossless round-trip invariant is untouched. (Persisting agents is a later,
separate decision — a v2/additive field or a separate scenario file.)

## 7. Testing story

Per the thin-shell rule, the `[editor]` suite covers the **library** logic
without a display:

- **Session:** building a world from a buffer yields a compiled environment
  whose `roomIds` match the report; recompiling after a buffer edit produces
  a consistent fresh world.
- **Placement:** a spec maps through `roomIds` and spawns; a spec whose
  position is no longer strictly interior (edited room, skipped room) is
  flagged, not silently dropped; placements survive a recompile.
- **Perception:** stepping a known geometry (reuse `two_rooms_door`,
  `concave_l` fixtures) yields exactly the expected `ObservationMade` set —
  same-room detections present, cross-room and out-of-range absent, concave
  occlusion blocking a sight-line. This re-uses SIM-013's own test geometry,
  so the editor view is checked against the same ground truth as the system.
- **Determinism:** identical buffer + placements + step ⇒ identical collected
  observations (perception consumes no randomness).

The imgui rendering (agent dots, sight-lines, panel) stays untested, per the
existing shell rule.

## 8. Phased plan

- **Phase 1 — session + logic (library, tested):** `WorldState` ownership and
  rebuild/compile integration; placement specs + re-validation; perception
  stepping + `ObservationCollector`; `state.env → world->environment()`
  substitution across viewport/inspector/path tool. Green `[editor]` suite.
- **Phase 2 — surface (shell):** toolbar toggles, agent + range-circle +
  sight-line rendering, the Perception panel, selection wiring.

Phase 1 is the risk-bearing half (the ownership refactor); Phase 2 is
presentational.

## 9. Open questions

- **Q1 — which views show agents/sight-lines?** Recommendation: both (they are
  world-space overlays); placement gated on a clean compile. Alternative:
  runtime view only.
- **Q2 — one shared definition or several?** Recommendation: one shared
  "Observer" definition for v1 (all agents have `kSameRoom`); per-definition
  senses come with SIM-039/040.
- **Q3 — observation set per step or cumulative?** Recommendation: the
  viewport shows the **current step's** observations (sight-lines reflect the
  latest step); the panel may keep a short running log. Cumulative
  sight-lines would clutter.
- **Q4 — show the perception-range circle?** Recommendation: yes, for the
  selected agent only (honest radius from `kPerceptionRange`); it makes the
  range rule legible. Off by default if it reads as clutter.
- **Q5 — recreate the world on every compile, or lazily?** Recommendation:
  recreate on Apply & compile (the environment only changes then). A lazily
  rebuilt perception world would let it drift from the displayed environment.

## 10. Implementation notes

Implemented in the two planned phases (session + logic in `editor_lib`, then
the imgui surface); the `[editor]` suite covers the library half headlessly
(`tests/test_sim_session.cpp`). The five open questions were resolved per
their recommendations: agents and sight-lines draw in **both** views (Q1), one
shared **Observer** definition (Q2), the viewport shows the **current step's**
observations (Q3), the selected agent shows its `kPerceptionRange` circle (Q4),
and the world is **recreated on every Apply & compile** (Q5).

Deviations from this design, all presentational:

- The **Step perception** and **Place agent** controls live in the toolbar
  (with the other actions) rather than inside the Perception panel (§4.5/§5).
- The observation log lists **observer → observed, the observation kind
  (`reason`), and room**. The `confidence` column (§4.5) stays omitted: v1
  emits it as a constant (1.0), so it would add noise, not information; it
  returns when attribute-driven perception (SIM-030+) gives it graded
  semantics.
- **Selection in the log highlights the matching sight-line** (§4.5) is not
  implemented; selecting an agent highlights its range circle and dot instead.
- Agent deletion is a **panel button** (plus click-to-select in the
  viewport), not a `Delete` key (§4.3).

A post-implementation code-review and bug-check pass fixed two minor shell
interaction bugs: the Place-agent toggle could become un-turn-off-able and
re-arm silently after a recompile, and a left click during a right-drag pan
could interrupt the pan. Per §1 and §6, the `barricade.blueprint` file format
is unchanged and `barricade_core` was not modified. The as-built description
lives in `docs/systems/blueprint-editor.md`.