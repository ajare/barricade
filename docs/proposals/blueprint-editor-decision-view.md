# Proposal — Blueprint Editor: the Decision view

**Type:** Tooling · **Follows:** [#69 — Blueprint editor](https://github.com/ajare/barricade/issues/69) ✅, [observation view](blueprint-editor-observations.md) ✅, [turns + orders](blueprint-editor-turns-and-orders.md) ✅
**Ticket:** none (proposal-only, per request) — implemented directly on request, no separate issue opened
**Status:** Implemented (§9)
**Depends on:** SIM-017→024 (objectives: definitions, instances, manager, generation, candidates, utility evaluation, selection, action definitions) ✅, SIM-025 (#25, GOAP planner: `GOAPPlanner`, `PlanningContext`, `PlanResult`) ✅, SIM-011 (#11, `NavigationGraph` — the planner's route/cost source) ✅, #69 (the editor itself) ✅ · **Blocks:** nothing (tooling)

---

## 1. Purpose

Give the editor a window into the **M2 decision layer**: what a Character
*wants* to do, and *how it comes to that decision*. Milestone 2 shipped the
whole decision chain as public core API — objective holdings and their
lifecycle events (SIM-017→019), personal generation (SIM-020/021), utility
scoring with a full factor breakdown (SIM-022), selection with reasons and
margins (SIM-023), and the GOAP planner (SIM-025) — but none of it was
reachable from any surface. The editor is where that changes: author a
blueprint, place agents, and then **ask them what they want and watch the
chain produce the answer, stage by stage**.

The two questions the panel is built around, in the ticket's words:

- **"What does the agent want?"** — the holdings (the `ObjectiveSet`:
  primary + secondaries, each with type, target, priority, status, source),
  queried live from the manager, plus the manual issuance of new objectives.
- **"How did it come to that decision?"** — the decision chain run one
  stage at a time (generation → collection → scoring → selection →
  commit), every intermediate value readable: the pooled candidates with
  their rule provenance, the evaluation set, the per-factor score
  breakdown, the selection decision with incumbent/challenger totals and
  the margin that was applied, and the commit outcome. Plus the planner:
  the action sequence a given objective would produce, with its assumptions
  and its failures' reasons.

The editor remains a *consumer* of the public core API only: nothing in
`barricade_core` changes, and nothing in the simulation may depend on the
editor. SIM-017→025 ship everything needed — all public.

## 2. Non-goals (v1)

- **No execution.** The chain *decides*; nothing *acts*. Committing an
  objective changes holdings and publishes events — no character moves,
  opens doors or follows anyone because of it. Execution is SIM-026–029's
  billing, and the panel says so in its own text.
- **No automatic decision-making.** The simulation runs none of the M2
  chain automatically (the world-wide sweep walk and the reconsider cadence
  are SIM-028's integration). The editor drives the stages **explicitly**,
  one button per stage — which is the point: a chain nobody wired into
  turns is exactly the chain an author needs to walk by hand.
- **No serialisation.** Holdings, decisions, plans and probe snapshots are
  **session state**, exactly like placements, orders and turns: the
  `barricade.blueprint` file format is untouched, and nothing decision-side
  is written on save.
- **No custom terms.** Scoring and selection run on the shipped default
  terms tables (`kDefaultEvaluationTerms`, `kDefaultSelectionTerms`). The
  factor breakdown shows every weight and raw value, so a curious author can
  see *why* a number came out; editing the terms is a future surface.
- **No objective lifecycle authoring.** No suspend/resume/complete/abandon
  buttons: the lifecycle transitions the simulation does not yet produce
  (SIM-026+) would have no honest producer here. The turn log subscribes to
  every lifecycle event anyway — an absent event reads honestly as an
  absent entry.
- **No plan execution preview beyond the route.** The viewport overlay draws
  the plan's geometry (goal-room walls, door-step markers) and the route its
  move steps imply (`planRoutePreview`: agent → doors → destination centre);
  it does not animate a walk. The Orders section (the editor's only agent
  movement) has since been removed — nothing in the editor walks agents
  until objective execution (SIM-026+) lands.

## 3. Current state (what exists to build on)

The M2 chain, as shipped:

- **Holdings** — `ObjectiveManager` (via `WorldState::objectives()`):
  `insertObjective` (validates owner, kind/target pairing, target validity,
  priority; publishes `ObjectiveStarted`), `findSet` (null for unknown/dead/
  empty), `promoteObjective`/`replaceObjective` (slot movement), the
  lifecycle wrappers. Three slots: one primary + two secondaries, erase-on-
  empty.
- **Generation** — `generatePersonalObjectives` (per-turn system shape,
  callable directly): the `kRemainWithGroup` rule proposes `kFollow` on a
  freshly believed same-room agent (the lowest-token qualifying one).
  Survivors **commit directly** when the set has room (the instance layer
  publishes the start); `kSlotsFull` lands the candidate in the
  `ObjectiveCandidatePool` — the pool is the **overflow** path, not the
  normal one. `findGeneratedCandidates` hands out pool pointers valid only
  until the next run.
- **Collection** — `collectObjectiveCandidates`: held (eligible ∧
  world-valid, slot order) + generated (premise holds, pool order), after
  the three filters.
- **Scoring** — `scoreObjectiveSet` with `kDefaultEvaluationTerms`: six
  weighted factors (priority, urgency, benefit, risk, effort, commitment)
  over per-type priors, every factor's raw/weight/weighted recorded — the
  explainability arithmetic stays exact.
- **Selection** — `selectObjective` + `commitSelection` (+ the
  `runDecisionSelection` composition: sweep → collect → score → select →
  commit): reasons `kNoCandidates` / `kRetainPrimary` / `kCommitNew` /
  `kReplacePrimary` / `kPromoteHeld`, the switch margin, and
  `ObjectiveSelected{objective, reason}` published on every decided
  outcome — **retains included**.
- **Planning** — `GOAPPlanner::plan` (SIM-025): a pure function over a
  `PlanningContext` (world, nav graph, planner, objective type + target,
  bounds). `PlanResult` carries status, the plan (steps as pre-committed
  `(ActionId, parameter, cost)` + assumptions) or the structured failure
  reason. Needs a `NavigationGraph` — `NavigationGraph::build(environment)`.

The editor side: `SimSession` already owns the fresh-per-apply world, the
collectors, the placements and the turn discipline; the Perception panel
already selects agents, gate on clean compiles, and format the turn log.

## 4. Architecture

### 4.1 The session gains the decision surface

`SimSession` grows the M2 surface — thin, fail-safe wrappers over the
public API, all keyed by **placement index** (the UI's selection currency)
and resolving to the live character internally:

- `nav()` — the world's `NavigationGraph`, built at apply from the compiled
  environment (the planner's route/cost source); an empty graph when not
  compiled, the same fail-safe posture as `AppState::env()`.
- `planFor(placement, type, target, objectiveId, bounds)` — assembles the
  `PlanningContext` from the session's own world, nav graph and the
  placement's character; `kInvalidContext`/`kUnknownAgent` for
  uncompiled/unspawned (the planning analogue of `issueOrder`'s
  `kInvalidCharacter`).
- `runGeneration(placement)` / `generatedCandidates(placement)` — the
  generator, **per-agent** like the rest of the pipeline (the core's
  per-agent entry point: one agent's rules over its own fresh beliefs;
  the per-turn system on Step turn still generates world-wide); the pool
  query **copied** within its window (the shell
  may hold results across frames safely).
- `collectCandidates` / `scoreCandidates` / `selectCandidates` /
  `commitDecision` / `runDecisionChain` — the chain's stages, each a direct
  delegation (scoring and selection are pure over values; commit and chain
  touch the world and publish).
- `issueObjective(placement, definition, target, priority, out)` — manual
  issuance with `ObjectiveSource::kPlayer` (the category a player order
  lands in; SIM-028's interpreter is the shipped producer of it).
- `holdings(placement)` — the manager's set query; **query per frame, never
  cache** (the pointer is valid only until holdings change).

### 4.2 Event collection: the decision log

`TurnEventCollector` subscribes the objective lifecycle family on top of
the four turn-relevant types: `ObjectiveStarted`, `ObjectiveSuspended`,
`ObjectiveResumed`, `ObjectiveCompleted`, `ObjectiveAbandoned`,
`ObjectiveSelected`. Whatever the editor does, the turn log says so —
issuance, decisions (retains included) and endings all land in the same
readable log as arrivals and rejections. One presentation note the payloads
forced: `ObjectiveSelected` carries **no owner** (SIM-023's payload is the
objective + the reason), so its log line names the objective and the reason
only — no label can be routed, and the line says so honestly.

### 4.3 The Decision panel

A dockable **Decision** panel, tabbed with Perception (same dock node = tab
group; the simulation view stays one docked region). Five sections, all
operating on the **selected agent** (the Perception panel's selection — one
selection currency for the whole editor):

1. **Objectives (selected agent)** — the live holdings: per entry, slot, type,
   id, priority, status, source, and the target as text (room name,
   "follows \<label\>", point, area). Queried per frame; the "holds
   nothing" state is a fact, not an error.
2. **Objective (issue / plan config)** — the type combo (all five types)
   with per-type target controls (room picker / agent picker / none /
   point / area+radius) and the priority. One configuration, shared by the
   Issue button — the controls cannot diverge from what it acts on. The
   **Plan** button lives here too (it runs the planner for *this* configured
   objective — a pure query, writes nothing, fires nothing), and the plan
   result reads out right beneath it: status, per-step action kind →
   parameter → cost, total cost, the plan's knowledge assumptions, or the
   structured failure reason (no-plan / invalid-context with the room/entity
   at the centre of the failure). **Show plan in viewport** toggles the
   overlay.
3. **Decision pipeline (selected agent)** — every action in one table, in
   series, each button disabled until its turn comes (nothing can be pressed
   out of sequence). The rows, top to bottom: **Issue** (inserts the
   configured objective through the session, `kPlayer` source; unlocks with a
   valid target) · **Generate** (the agent proposes an objective from fresh
   beliefs; always available) · **Collect** (assembles the evaluation set;
   unlocks once an objective exists — held or pooled) · **Score** (unlocks
   once Collect has run) · **Select** (unlocks once Score has run) ·
   **Commit** (unlocks once Select has run) · **Run full chain** (the core
   composition, Collect→Commit in one call; always available). Each stage stores its snapshot and
   invalidates every snapshot downstream of it, so a readout can never mix
   stages from different runs — Issue invalidates too, since a new objective
   makes the evaluation set stale. The readouts: pooled candidates with rule
   provenance; the evaluation set's sizes (held · pooled); the per-factor score breakdown
   (`total 0.560 pri 0.27 urg 0.00 ben 0.14 risk 0.06 eff 0.05 com 0.05`);
   the decision (reason, incumbent id + total, challenger type/rule/
   priority + total, the margin); the commit outcome.
4. **Action vocabulary** — the registry's definitions (id, kind, estimated
   cost, duration): the actions the planner composes from, so a plan step's
   `move → room b · cost 1.00` reads against its source.

Gating and staleness follow the established discipline: actions need a
clean compile (`!bufferDirty`); a placed-but-stale agent says so; the plan
result and probe snapshots are compile-bound and **drop on the next Apply &
compile** (the path result's discipline); room/agent picks reset wherever
indices shift (load, new, room removal — `resetDecisionView`).

### 4.4 Rendering

The planner result draws as a **shape + route overlay** (both views, like
the agents): a move step's goal room reads as its walls drawn thicker in the
plan's magenta; an open/close door step reads as a marker over the door's
position (the runtime door marker's geometry, in the plan's own colour, so
the live status underneath stays readable); and the move steps' route reads
as a polyline — the agent's live position through every hop's door to the
destination room's centre (`planRoutePreview`: `NavigationGraph::shortestPath`
per move step, chained through the steps in execution order; each edge's
door resolved by its compile-time index; straight in-room segments — the
preview's honest approximation, like the committed-plan overlay's doorway
bridges). Compile-bound and defensive throughout — geometry the current
compile no longer matches simply drops out of the drawing (the path tool's
posture), and an unroutable hop draws no route at all. `Environment::findDoor`
is private, so the door-step lookup scans `doorsRuntime()` on the authoring
triple `(room, edgeIndex, t)` within `kGeometryEpsilon` — the same match the
environment makes internally.

### 4.5 Thin-shell rule (unchanged)

All logic stays in `editor_lib` (`SimSession`); the shell renders and
forwards. The panel's name tables (objective type/status/source, insert
result, plan status/reasons, selection reason, commit result, generation
rule, action kind) are presentation — the core keeps no name tables, and
each is a closed, fail-closed switch (the `orderResultName` pattern,
extended). Sentinel enum values (`kCount`) get explicit cases — the
`ObservationKind::kCount` precedent.

## 5. UI layout and interaction (v1)

The Decision panel docks as a tab with Perception (bottom of the left
column). Everything operates on the selected agent; the header names the
selected agent (or asks for one). Interaction is click-driven: combos for
type/room/agent, drag-floats for point/radius/priority, one button per
chain stage. No new viewport gestures.

## 6. File format

Untouched. The `barricade.blueprint` v1 format (rooms + doors) is the only
serialised artefact; holdings, decisions, plans and probe snapshots are
session state, dropped by New/Open and by every re-compile's
snapshot-reset.

## 7. Testing story

The `[editor]` suite (`tests/test_sim_session.cpp`, system-tier: real
worlds, real placements, real beliefs) gains five cases:

- **the navigation graph is built with the world** — empty before compile;
  vertices and per-room edge counts after (including the isolated room's
  empty edge set).
- **planFor plans moves with explicit door steps** — open door: one move
  step at the route cost; closed door: the opening step is explicit (the
  planner never absorbs it); isolated room: `kNoRoute` with the room at the
  centre; `kStay`: success with an empty plan.
- **issueObjective inserts holdings and records the start** — insertion,
  holdings shape (id/type/status/priority), kind/target mismatch rejection,
  the start in the turn log after resolve, slots-full rejection without
  eviction.
- **the decision chain runs end to end** — part 1: generation **commits
  directly** (two mutually-believing agents each hold a `kFollow` on the
  other, source `kInternal`, rule priority; the pool stays empty — it is
  the overflow path); part 2: the staged probe with a real decision — a
  held secondary (higher priority) outscores the primary incumbent by the
  margin, `kPromoteHeld`, the slot swap, and the `ObjectiveSelected`
  record in the turn log.
- **the decision surface fails safe without world or agent** — uncompiled,
  out-of-range: every method answers the underlying API's fail-safe
  (invalid context / empty set / null holdings / `kInvalidOwner` /
  `kFailed` / `kNoCandidates`).

The shell (`app.cpp`, `viewport.cpp`, `app.hpp`) re-passes
`-fsyntax-only -Wall -Wextra` against the vendored imgui (with GLFW stubs
on hosts lacking the dev package); a full editor build additionally needs
the toolchain deps the container lacks (`libglfw3-dev`, a nfd backend —
GTK or dbus) under `BARRICADE_BUILD_TOOLS=ON`.

## 8. Downstream notes

- **SIM-026–029 (execution/integration/diagnostics)**: the panel's stage
  buttons are the manual version of the per-agent chain SIM-028 will run on
  a cadence; when execution lands, the committed objective's plan becomes
  walkable and the panel's Issue/Plan section becomes the natural home for
  "execute this plan" and plan-failure readouts. The turn log already
  carries every event those systems will publish.
- **`ObjectiveSelected` has no owner**: the events header's "owner rides on
  every objective payload" comment is true of every lifecycle event
  *except* `ObjectiveSelected` (SIM-023's payload is `{objective, reason}`).
  Per-agent routing of the decision record needs either an owner field or a
  registry behind objective ids — SIM-026+'s call, not the editor's.
- **Threats/per-definition senses (SIM-039/040)**: the generation rule's
  "freshly believed" premise and the belief maps the panel displays grow
  with them; no editor change expected beyond the name tables.

## 9. Implementation notes

**What shipped** (working tree, uncommitted):

- `tools/blueprint_editor/include/barricade_editor/sim_session.hpp` +
  `src/sim_session.cpp` — the decision surface (§4.1): `nav()` (+ the
  `nav_` graph built at apply, reset with the world), `planFor`,
  `runGeneration`, `generatedCandidates`, `collectCandidates`,
  `scoreCandidates`, `selectCandidates`, `commitDecision`,
  `runDecisionChain`, `issueObjective`, `holdings`; `TurnEventCollector`
  subscribes the six objective lifecycle events.
- `tools/blueprint_editor/include/barricade_editor/app.hpp` — the
  decision-view state: the config (type/room/agent/point/radius/priority),
  the plan result + overlay flag, the probe snapshots (each stage gated by
  its own `has*` flag).
- `tools/blueprint_editor/src/app.cpp` — `drawDecisionPanel` (§4.3) + the
  name tables (§4.5) + `resetDecisionView` at the four index-shift sites +
  the compile-bound snapshot drop in `applyAndCompile` + the turn log's
  six new event formats + the DockBuilder tab docking + the main loop's
  panel block.
- `tools/blueprint_editor/src/viewport.cpp` — the plan shape overlay
  (§4.4): goal-room walls, door-step markers, defensive throughout.
- `tests/test_sim_session.cpp` — the five cases (§7).
- `docs/systems/blueprint-editor.md` — the Decision view section + panel
  list.

**Deviations from the plan** (recorded per house rule):

1. **`ObjectiveSelected` carries no owner** — the log line names the
   objective + reason only (§8). Not worked around; the payload is SIM-023's
   shipped shape.
2. **Generation's direct-commit semantics shaped the end-to-end test** —
   the first draft of the chain test assumed a pool-first flow (generate →
   pool → collect-from-pool); the shipped generator commits directly when
   the set has room, and the pool is the `kSlotsFull` overflow. The test
   now pins the shipped semantics in both parts (direct commit; the
   held-challenger promotion as the staged-decision demo).

**Verification:** the `[editor]` suite passes headlessly against
`editor_lib` — 78 cases / 974 assertions (the five new cases included);
the full suite is green at **407 cases / 259,080 assertions** via the
manual compile harness (`clang++-19 -std=c++20 -Wall -Wextra`, the exact
CMake flags, linked against the built `barricade_core` + test support —
the tools subtree cannot configure on this host: no glfw3/nfd backend).
The imgui shell (`app.cpp`, `viewport.cpp`) re-passes `-fsyntax-only
-Wall -Wextra` against the vendored imgui with minimal GLFW stubs (the
only remaining warnings are third-party nfd header warnings in the stub
context). A first live run caught one runtime-only defect the syntax check
cannot: the Objective section opened a tree without closing it
("Missing TreePop()" at window end) — fixed, and the whole file now audits
balanced (17 `TreeNodeEx` / 17 `TreePop`, no early return between an open
and its pop). A full editor build on a machine with the toolchain deps
(`libglfw3-dev`, a nfd backend) under `BARRICADE_BUILD_TOOLS=ON` is the
outstanding check — the shell mirrors the existing panels' patterns
exactly, but it has not been *compiled* against real GLFW here.