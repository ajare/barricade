# Proposal — Blueprint Editor: Playing a scenario

**Type:** Tooling · **Follows:** [#69 — Blueprint editor](https://github.com/ajare/barricade/issues/69) ✅, [observation view](blueprint-editor-observations.md) ✅, [turns + orders](blueprint-editor-turns-and-orders.md) ✅, [decision view](blueprint-editor-decision-view.md) ✅
**Tickets:** [#97](https://github.com/ajare/barricade/issues/97) (SIM-097 — shared map-draw extraction) ✅, [#98](https://github.com/ajare/barricade/issues/98) (SIM-098 — Play Scenario button, modal and the play loop) ✅, [#99](https://github.com/ajare/barricade/issues/99) (SIM-099 — play-window map pane) ✅, [#100](https://github.com/ajare/barricade/issues/100) (SIM-100 — agent cards with read-only readouts and the needs-objective badge) ✅, [#101](https://github.com/ajare/barricade/issues/101) (SIM-101 — objective-issuing widget on play cards) ✅, [#102](https://github.com/ajare/barricade/issues/102) (SIM-102 — play-window docs and end-to-end verification) ✅
**Status:** Implemented (§7)
**Depends on:** SIM-016 (#16, canonical turns: `stepTurn`) ✅, SIM-017→025 (objectives: definitions, instances, manager, generation, candidates, utility evaluation, selection; GOAP planner) ✅, SIM-028 (#28, integration — the decision loop running inside turns) ✅, SIM-089→091 (#89–91, scenario loading, run + verdicts, export) ✅, SIM-096 (#96, scenario authoring from scratch) ✅, #69 (the editor itself) ✅ · **Blocks:** nothing (tooling)

---

## 1. Purpose

Let the user **play** a loaded scenario. Every surface so far has been a
workbench: author a blueprint, place agents, step turns, walk the decision
chain by hand, read the scenario's verdicts after a run. The play window is
the first surface that is a *game*: a modal that runs the simulation live —
step canonical turns one press at a time, watch autonomous agents move,
perceive and decide, **supply their next objective when they run dry**, and
see the scenario's assertion verdicts when the turn limit is reached — then
restart or close and forget.

The series shipped as six tickets: the shared map helper (#97), the window
and its run controls (#98), the map pane (#99), the agent cards (#100), the
issuing widget (#101), and the docs + end-to-end verification (#102, this
document's record).

## 2. The grilling record (settled decisions)

The design was argued across the series' tickets before a line shipped.
These are the settled decisions, with the reasoning that settled them.

### 2.1 The player's role: watches autonomous agents; supplies wants

The player does **not** steer agents. No direct orders, no puppeteering:
the agents are autonomous (they generate, score, select and commit their
own objectives; they plan and act on them). The player's one lever is
**objectives** — seeding a want into any agent's holdings at any time (the
widget landed in #101). The fantasy is *supplying wants to autonomous
minds*, not driving them; every other control the fantasy might suggest
(click-to-move, pause, speed) was argued out of scope.

### 2.2 Autonomous generation stays on

Player-issued objectives **compete in the existing scoring loop** alongside
autonomously generated candidates — there is no mode that silences
generation, and the player is not a monopoly on the agent's motivational
diet. This is the simulation's own machinery doing the work: the issued
objective is an ordinary holding, scored, selected and committed (or not)
by the same chain everything else rides. The play window adds no
decision-side logic; it only feeds the holdings.

### 2.3 A separate, ephemeral session

Play runs on its **own `SimSession`**, freshly built every time the window
opens: the held scenario goes through the format's one door
(`loadScenario`), then the **current** edit buffer compiles against it
(`apply` — the scenario's room names re-resolve against it; unmatched
placements are kept-and-flagged). The authoring session and its document
are **never** touched by play (invariant 1), and the play state is fully
ephemeral: close ⇒ gone; reopen ⇒ fresh and deterministic (the scenario's
seed). The rebuild commits only on success — a scenario that no longer
loads leaves any running session untouched, with the loader's errors in
the status bar.

### 2.4 Manual pacing only

**One button press = one canonical turn** — the same verbatim `stepTurn()`
the Turn panel's *Step turn* makes (SIM-016). No auto-play, no timer, no
speed control: this reaffirms the turns-and-orders proposal's non-goal,
and the reason is honesty about determinism — a run you can only advance
by hand is a run you can fully watch, and the replay is bit-reproducible
from the scenario's seed.

### 2.5 The modal blocks the editor

The window is an ImGui **modal** (the `Confirm`/`Message` dialogs'
precedent): while it is open, no blueprint edit can happen — the play
session's compiled world cannot change under the run. The vendored modal
cannot be closed by the user (no X without a `p_open`, Escape skips
modals, outside input is blocked): it requires its **Close** button,
exactly as those dialogs do.

### 2.6 The file is play's source

The loader is the format's one door, and it takes a **path** — so the play
window reflects the scenario *file*, not the held document. In-editor
scenario edits (SIM-091/092's mutators) reach play only once saved and the
window reopened. This is also why New Scenario / Open Blueprint drop the
scenario path with the hold (a stale path could let Play load a scenario
the session no longer holds) and Save Scenario moves the path to the
export.

### 2.7 Card layout (#100)

One **read-only card per placement**, in a scrolling column — every
readout through the session's own read helpers (the thin-shell rule; the
shell never re-derives):

- **Header** — the label, plus the amber **"needs objective"** badge when
  the agent holds no eligible objective (`holdings()` null or
  `eligibleCount() == 0` — the manager's own query, a one-line predicate).
  Amber, not red: it is the player's cue that the next want is theirs to
  supply — attention, not error.
- **Identity** — the live room name and live position (through the very
  read the map's dots draw from — card and dot can never disagree).
- **Condition** — health, fatigue (`agentCondition`). The action gates
  stay out: the decision layer's business.
- **Attributes / Personality** — the 7 authored base values and the 4
  personality traits (`agentAuthoredProperties`). **No modifiers** — the
  Decision panel owns them.
- **Psychology** — the live fear state (`agentPsychology`).
- **Objectives** — one row per holding: type · target · slot · status ·
  priority, the target through the editor's single target→text mapping.
  Queried **per frame, never cached** (the manager's pointer-stability
  contract: the pointer is valid only until that agent's holdings change).

Flagged (unspawned) placements **keep their card, visibly explained** —
keep-and-flag, the same philosophy the map's red dot carries. The map
pane's selection (SIM-099) highlights the matching card and scrolls it
into view (a one-shot request; the band is a cue, never a control — the
card never writes the selection).

### 2.8 Widget shape (#101)

The card's one verb: an inline **"Add objective"** form, per card, issuing
through `SimSession::issueObjective` — the session's own write path, which
hardcodes `ObjectiveSource::kPlayer` and lets the manager validate and
place the slot (empty primary first, then first-free secondary):

- **Type** — the five runtime kinds, from the one vocabulary
  (`kDecisionObjectiveTypes`, shared with the Decision pipeline's config —
  the list exists exactly once).
- **Target** — **no click-to-target** (settled: forms carry the load): a
  room combo for MoveToLocation (buffer rooms resolved via the play
  session's `report().roomIds`; the `[INVALID]` marker rides along), an
  agent combo for Follow (the *other spawned* placements — never self,
  never unspawned), nothing for Stay, point fields for Investigate, centre
  + radius for AvoidArea. The built target summarises read-only through
  the shared target→text mapping — the same text the holdings rows carry
  once it lands.
- **Priority** — an explicit field, never a silent default (the API
  refuses): pre-filled with **`kPlayerOrderPriority` = 1.0** — the house
  player-issuance value the scenario loader, the runner and the M1 order
  interpreter share. **Not** the definition's `priorityDefault` (0.0),
  which is a scoring seed. Editable within the Decision panel's issuance
  range.
- **Definition** — aggregate data, the loader's and the runner's shape
  (`{type, 0.0, 0.0, kPersistent}`): shell-side data assembly, no
  `editor_lib` change.
- **Full slots** — the Add button disables with the reason once the set
  holds three (`kSlotsFull`: the manager refuses a fourth, no implicit
  eviction). An already-open form still submits — the manager answers its
  own refusals.
- **Refusals** surface through the existing status-message pattern
  (`"objective: " + insertResultName(result)`): the manager's result names
  the reason — invalid target, dead owner, full slots.
- Success closes the form and resets the draft — **the holdings rows are
  the receipt**. A refusal keeps the form open (fix the pick in place).
  A **Cancel** is always available — the escape hatch for when the slots
  fill mid-form (generation commits when there is room, and Next turn
  stays clickable with the form open); cancelling resets the draft, as a
  successful issue does. Drafts are per-placement and reset with the run.

**Deviation on record — no label.** #101's ticket asked for an
auto-generated label (`"<agent> · <type> · n"`). The runtime objective
vocabulary **has no label field**: `ObjectiveDefinition` is
`{type, priorityDefault, urgencyDefault, persistence}`,
`ObjectiveInstance` carries none either, and the scenario format's label
is a load-time assertion handle — consumed into the evaluator's label→id
map, never stored on an instance. Both existing issuance paths (the
scenario loader's mapping and the runner) build label-less definitions,
and the manager never checks labels. A stored label would need a core
field addition the ticket forbids ("no `editor_lib` change"), so the form
issues label-less — the honest reading of a self-contradictory ticket
bullet, agreed by both code reviews and recorded in the shipped docs.

### 2.9 The endgame

- **Verdicts at the limit, once.** At the turn limit the Next turn button
  disables and every assertion's verdict is rendered from one
  `evaluateScenario()` call — the lifted evaluator (the session's
  accumulators were harvested while the turns ran; verdicts are never
  re-derived shell-side), cached for the run.
- **Restart** re-initialises the run — the session rebuilds its world from
  the same specs and the same buffer at the same seed: a deterministic
  replay from turn 0. The session object itself stays (SIM-089's fresh-run
  model — the replay does not depend on the file still being on disk);
  the camera stays (the replay is watched from the same view); the
  run-scoped state — verdict cache, selection, issue-form drafts — resets
  with the run. A restarted run earns its objectives fresh.
- **Close** drops the play session entirely; the authoring session lives.
- **No persistence** of play-issued objectives (settled non-goal): play
  is a session, not a save file.

## 3. Non-goals (v1)

- **No auto-play, no timer, no speed control** — manual pacing is settled
  (§2.4).
- **No click-to-target** — forms carry target input (§2.8).
- **No remove/replace during play** — issuance is insert-only in v1. The
  manager supports replacement; the play loop is about supplying wants,
  and removal is a later increment if the fantasy demands it.
- **No persistence/export** of play-issued objectives.
- **No threats, no event tails** — possible later garnish.
- **No map-dot "needs objective" badge** — the card badge is the v1
  signal.
- **No modal close by X or Escape** — the vendored modal requires its
  Close button, as the `Confirm`/`Message` dialogs do.

## 4. Architecture

**Thin shell throughout; no core change.** The whole series touched no
line of `editor_lib` or `barricade_core`: every read goes through
`SimSession`'s read helpers (`scenario()`, `turnCount()`, `holdings()`,
`placements()`, `report()`, `agentCondition`, `agentPsychology`,
`agentAuthoredProperties`, the live-position read), every write through
the session's own paths (`stepTurn`, `issueObjective`, `apply`). The
shell renders; it never re-derives.

- **The separate session** (§2.3): `PlayState` holds an optional
  `SimSession`; `rebuildPlaySession` builds fresh and commits only on
  success.
- **The shared map helper** (#97): the world→draw-list rendering (rooms,
  walls, doors, agent dots — fear-tinted, selection highlight,
  flagged-red) was extracted from the Viewport into a tool-side helper
  (`map_render.cpp`) so the Viewport and the play pane call one renderer.
  Pure refactor; the Viewport keeps its camera, interaction and selection.
- **The play pane** (#99): the helper in a child pane with the play
  state's **own camera** (right-drag pan, wheel zoom — the Viewport's
  interactions mirrored, the constants drift-guarded against
  `viewport.cpp`) and **own selection** (left-click a dot; never touches
  the authoring selection). The pane mutates nothing.
- **Frame-order discipline** (#98): in the modal, everything that
  dereferences the session renders **before** the run controls — Close
  (last) drops the session, and nothing past the button row may touch it.
  The map pane and the card column each carry their own fail-closed
  null-session guard on top, so the invariant never rests on the ordering
  alone.
- **State**: `PlayState` (shell-side) — the session, the camera + fit
  flag, the map input gestures, `selectedAgent`, `cardScrollPending`,
  `issueForms` (one draft per placement, sized at open), and the verdict
  cache (`verdicts`, `verdictsAtTurn`, `hasVerdicts`).

## 5. UI layout and interaction

**Toolbar**: a **Play Scenario** button, enabled iff a file-backed
scenario is held (`session.scenario() != nullptr` and a non-empty
scenario path); without one it is disabled and the hint rides beside it
(the gate never trusts the UI alone — the open path re-checks and refuses
fail-closed).

**The window**: modal, titled `Play Scenario - <scenario name>` (the
session's own document — authoring-side name edits cannot change it
mid-play), resizable (a fixed first-use size, 840×560; the user's resize
honoured from then on).

- **Header row**: the turn counter (`turn N / limit`, plus
  `· limit reached` at the limit).
- **Watch column** (left): the map pane (SIM-099 — a fixed 300px-tall
  child, camera fitted on first draw, Restart keeps the view, a reopen
  refits), the pacing hint (until the limit), and the verdicts at the
  limit (contract strings verbatim, pass green / fail red).
- **Card column** (right, 38% clamped to 180–360px): the cards (§2.7).
- **Controls row** (spanning, below): **Next turn** (110px; disabled at
  the limit), **Restart**, **Close**. Watch the world and read the cards
  above, act below.

A window shrunk past a column's minimum collapses the columns (the
degenerate case: counter + controls) rather than overlapping or clipping
them.

## 6. File format

None. The scenario file is read, never written: the loader is the one
door, and nothing play-side touches the format or the blueprint file.

## 7. Testing story

- **The `[editor]` suite** (150 cases, ~3000 assertions) covers every
  call the UI makes, at the library level: scenario loading fail-closed
  and keep-and-flag (SIM-089), the run to the turn limit and the
  verdicts (SIM-090), `issueObjective`'s insertion and refusal battery
  (slot placement, kind/target pairing, full slots, priority bounds),
  issued objectives competing through the scoring loop, and the
  deterministic replay.
- **`check_fixtures`** — `blueprint_editor --check` over every blueprint
  fixture; the CI smoke test.
- **The imgui shell itself is deliberately untested** (the Known v1
  limits' standing posture): the manual play-through is the GUI-side
  gate. Its recipe — with the observations each step must show — lives in
  `docs/systems/blueprint-editor.md` ("Play window"), reproducible from
  the docs alone on a GUI-equipped box.
- **SIM-102's end-to-end verification** drove the play-through's exact
  call sequence headlessly against `editor_lib` (open → step → issue
  mid-play → run to the limit → verdicts → restart → close → reopen):
  every step's observation matched the docs, the scenario's own
  assertion passed, the replay and the reopen were bit-deterministic,
  and the authoring session was provably untouched.

## 8. Implementation notes

Shipped as six tickets, in order:

- **SIM-097** (#97): the shared map-draw helper — `map_render.cpp`
  (geometry + agents + `agentLivePosition`), the Viewport re-plumbed
  onto it. Pure refactor, zero behaviour change. *(commit `cf75d72`,
  with SIM-098/099)*
- **SIM-098** (#98): the play state, the window, the run controls, the
  verdict cache; the toolbar gate; the open/restart/close lifecycle.
- **SIM-099** (#99): the play map pane — own camera, mirrored
  interactions, click-to-select.
- **SIM-100** (#100): the card column — six read-only groups, the
  needs-objective badge, the selection link (band + scroll-into-view).
  *(commit `7575cef`)*
- **SIM-101** (#101): the inline issue form — type/target/priority
  controls, the per-card `PushID` scoping, the same-frame gate, the
  Cancel escape hatch, the full-slot rule, the refusal vocabulary.
  *(commit `4012a5a`)*
- **SIM-102** (#102): this proposal, the Play-window invariants section
  in `docs/systems/blueprint-editor.md`, and the end-to-end
  verification.

## 9. Follow-ups (not scheduled)

- **Remove/replace during play** — the manager already supports
  replacement; the play loop's insert-only posture is a v1 choice (§2.9),
  not a limitation of the machinery.
- **Click-to-target** for the issue form — settled out of v1; the form
  carries the load today.
- **Event tails** on the cards — possible later garnish.
- **A stored objective label** — would need a core field addition
  (`ObjectiveDefinition`/`ObjectiveInstance`); today's label-less
  definition is the honest reading (§2.8).