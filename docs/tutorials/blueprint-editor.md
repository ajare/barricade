# Blueprint editor tutorial: from empty canvas to a regression-tested scenario

This tutorial walks through the blueprint editor end to end: you draw a small
three-room map, put doors in its walls, author two contrasting characters
**and a threat**, place and seed them, run and walk turns, watch the decision
layer work, **play a loaded scenario in the play window** — stepping turns,
issuing objectives mid-play, watching the verdicts — and finish by exporting
a scenario that joins the CTest regression suite. It covers **every feature
currently implemented** in the editor. The capstone (Part 16) then puts it all
together: you author the shipped *Narrow Escape* encounter from scratch on the
mansion's ground-floor map.

Each step states its **purpose** (why you are doing it) and then **how** (the
concrete actions, with the exact button and field names as they appear in the
UI). "You should see" lines tell you what to expect if it worked.

The system reference is
[docs/systems/blueprint-editor.md](../systems/blueprint-editor.md); the
scenario format is [docs/systems/scenarios.md](../systems/scenarios.md). This
tutorial is a guided path through them, not a replacement.

---

## Part 0 — Concepts, build, and the interface

### Step 0.1 — Understand what persists and what doesn't

**Purpose.** The editor has two layers with different lifetimes, and every
confusion later traces back to mixing them up:

| Layer | Contents | Lifetime |
| --- | --- | --- |
| **Blueprint document** | Rooms (name + vertex rings) and doors. The `.blueprint.json` file. | Saved to disk; `File > Save Blueprint` |
| **Session state** | Placed agents, authored character definitions, seeded state, authored relationships, the loaded scenario document (assertions, seed, turn limit), turns, orders, decisions. | Never serialised into the blueprint; reset by New/Open. Scenarios are the exception: they *are* session content, and `File > Save Scenario` exports them back out. |

Two rules follow from this and recur everywhere:

- **Apply & compile is the commit point.** Character-definition edits, room
  edits and everything else land in the world at the next **Apply & compile**.
  A recompile is a *fresh run*: agents return to their spec positions, seeds
  and relationship pairs are re-applied, door statuses reset to closed, and
  plan/probe snapshots are dropped.
- **Keep and flag.** Invalid shapes and unplaceable agents are never silently
  dropped — they stay in the buffer/session flagged red with a message. The
  editor shows you the problem instead of hiding your work.

**How.** No action needed — just remember the table while you work.

### Step 0.2 — Build and launch the editor

**Purpose.** The editor is optional tooling gated behind
`BARRICADE_BUILD_TOOLS` (default OFF), so the normal build never touches it.
You need a C++20 compiler, CMake ≥ 3.24, GLFW, and one of the native-dialog
backends (`libgtk-3-dev` preferred, else `libdbus-1-dev`, plus
`libwayland-dev` on Wayland). Everything else (imgui, nlohmann/json, NFD,
Catch2, entt) is vendored.

**How.**

```sh
cmake -S . -B build-tools -DBARRICADE_BUILD_TOOLS=ON
cmake --build build-tools -j
```

or the convenience script (extra arguments are forwarded to cmake, e.g.
`-DCMAKE_PREFIX_PATH=$HOME/.local` for a source-built GLFW):

```sh
./build_editor.sh
```

The binary lands at `build-tools/tools/blueprint_editor/blueprint_editor`.
Launch it with no arguments for an empty session:

```sh
./build-tools/tools/blueprint_editor/blueprint_editor
```

You should see the main window: a menu bar (**File**, **View**), the toolbar
(**Add room**, **Apply & compile**, **Fit**, **Place agent**, **Step turn**,
**Play Scenario**) and twelve dockable panels arranged around a central
**Viewport**.

> On a Wayland-only box GLFW may need building from source — the README and
> [docs/systems/blueprint-editor.md](../systems/blueprint-editor.md) carry the
> exact recipe.

### Step 0.3 — Know the command-line modes

**Purpose.** The binary doubles as a headless validator and a scenario
loader; CI uses these modes and you will too later in this tutorial.

**How.** Run from the repository root:

```sh
blueprint_editor                          # empty GUI session
blueprint_editor --load FILE.json         # open a blueprint file
blueprint_editor --scenario FILE.json     # open a scenario (and its blueprint)
blueprint_editor --check FILE.json        # headless validation, exit 0/1
```

`--check` never touches the windowing stack (safe headless/CI); `--check`,
`--load` and `--scenario` are mutually exclusive. Try it now on a shipped
fixture:

```sh
./build-tools/tools/blueprint_editor/blueprint_editor \
    --check tests/fixtures/blueprints/two_rooms_door.json
```

You should see a success message and exit code 0.

### Step 0.4 — Tour the interface

**Purpose.** Every later step points at a panel by name; this is the map.

**How.** Look at each region of the window:

- **Menu bar — File:** **New** (confirm popup when there is unsaved work),
  **New Scenario** (author a scenario from scratch — the map survives, the
  session holds a fresh empty scenario; Step 11.6), **Open Blueprint** /
  **Save Blueprint** (native dialog, filtered to `*.blueprint.json`), **Open
  Scenario** and **Save Scenario** (filtered to `*.scenario.json`; Save
  appends the suffix to a name that lacks it; gates refuse fail-closed in
  the status bar).
- **Menu bar — View:** **Grid** (draw the grid), **Snap to grid** (round
  dragged vertices to the nearest grid line), **Grid size** (*Half size
  (0.5 m)* / *Current size (1 m)* / *Double size (2 m)*), **Runtime view**
  (switch the viewport between the two views).
- **Toolbar (Blueprint panel):** **Add room** (a 5×5 square centred in
  view), **Apply & compile**, **Fit**, **Place agent** (toggles, reads
  **Place agent: ON** when armed) with a **kind picker** beside it —
  **Agent** (the default) or **Threat** (SIM-106: places from the selected
  threat definition instead), **Step turn** (one canonical turn),
  **Play Scenario** (opens the play window — enabled only with a
  file-backed scenario; Part 12).
- **Panels** (all dockable; drag/float freely):
  - **Blueprint** — toolbar + the room/door tree (select; right-click context
    menus **Remove room** / **Remove door**).
  - **Viewport** — the drawing (DrawList rendering).
  - **Inspector** — the current selection's editing surface: room name +
    vertex readout, door `t`/width/status controls, wall readout; for an
    agent, the name/character pickers, the **Seed** sliders, the
    **Relationships** authoring widgets and **Delete selected agent**; plus
    validation errors.
  - **Paths** — the path tool: two room pickers + **Find path**.
  - **Perception** — agent list and the read-only simulation readouts:
    spec-vs-live state, the seed/live seed readout, the authored-relationship
    readback, knowledge, observations, turn log.
  - **Decision** — objectives, the decision pipeline, planner, why-log,
    action vocabulary (tabbed with Perception).
  - **Turn** — the scheduler's turn lifecycle, phase by phase (tabbed with
    Perception and Decision).
  - **Scenario** — the loaded scenario's run and verdicts + authoring UI
    (tabbed with the simulation views).
  - **State** — the selected agent's live M3 state (tabbed with the
    simulation views).
  - **Characters + Threats** — authored character definitions and (below a
    separator) threat definitions — both pools the Place agent tool places
    from, by the toolbar's kind picker (SIM-106; tabbed with the
    simulation views).
  - **Objectives** — the selected agent's objective holdings and the
    authoring form (tabbed with the simulation views; authoring happens
    before any run, like Characters).
  - **Status** — counts, dirty flags, last message.
- **Status bar (bottom):** room/wall/door counts, **UNSAVED COMPILE** when the
  buffer is newer than the last compile, **unsaved file** when the document
  has edits not written to disk, and the last status message.

**Viewport controls** (memorise these — the rest of the tutorial uses them):

| Input | Action |
| --- | --- |
| Left-drag a vertex dot | move it (ring re-validated live; snaps to grid when enabled) |
| Left-click a shared edge *(Definition view)* | place a door (ghost preview while hovering) |
| Left-click a room *(Definition view)* | select it |
| Left-click near a wall *(Runtime view)* | select the wall |
| Left-click an agent *(any view, any mode)* | select it (click again to deselect) — takes priority over door/room/wall clicks |
| Left-click *(Place agent mode)* | place an agent in the room under the cursor — the toolbar's kind picker chooses Agent or Threat (SIM-106) |
| Right-click an edge | insert a vertex at the click point |
| Right-click a vertex | remove it (refused below 3 vertices) |
| Right-drag | pan |
| Wheel | zoom around the cursor |
| `F` | fit everything |

Doors are the exception to viewport selection: no click selects an existing
door — a shared-edge click places a *new* one. Select doors only through the
**Blueprint** tree's **Doors** node.

---

## Part 1 — Draw a small map

You will build three rooms: **west** (10×10 m), **east** (10×10 m, sharing
west's right wall), and **store** (6×6 m, sharing part of west's top wall).
Two rooms are enough for a map, but the third gives you a second door and a
path worth walking.

### Step 1.1 — Turn on the grid and snapping

**Purpose.** Grid snapping makes rooms share edges *exactly* — which the door
placement rules require — and gives you readable coordinates to verify with.

**How.** In the menu bar: **View → Grid** (tick it), **View → Snap to grid**
(tick it), leave **Grid size** at *Current size (1 m)*.

You should see a 1 m grid over the viewport, with a heavier major line every
fifth step.

### Step 1.2 — Create and shape the "west" room

**Purpose.** The first room anchors the map. The **Add room** button drops a
5×5 square centred in view; you will resize it to 10×10 by dragging its
vertices to exact grid coordinates, verifying each with the Inspector's vertex
readout.

**How.**

1. Click **Add room** (Blueprint panel toolbar). It is named `room-0` and
   selected.
2. Select it in the **Blueprint** tree if it isn't already. The **Inspector**
   shows a **Name** field, `Vertices: 4`, `Ring: valid` (green), and one line
   per vertex: `v0: (x, y)` …
3. Type `west` into the **Name** field.
4. Drag the four vertex dots until the Inspector reads, in order:
   `v0: (0.00, 0.00)`, `v1: (10.00, 0.00)`, `v2: (10.00, 10.00)`,
   `v3: (0.00, 10.00)`. With snapping on, each drag lands on the nearest grid
   intersection; zoom (wheel) and pan (right-drag) as needed. Ring order
   doesn't matter as long as the four corners are hit — the ring just must
   not self-intersect.

You should see a faint interior fill inside a bright outline (brighter because
it's selected), with four vertex dots.

> If a drag ever produces a self-intersecting ring, the editor keeps it and
> flags it: the outline turns red, the Inspector shows `Ring: INVALID` with an
> error, and the status bar explains. Fix the vertex — never expect the
> editor to clean up after you.

### Step 1.3 — Create the "east" room sharing west's right wall

**Purpose.** Doors only exist where two rooms *share a wall*, so the second
room's left side must coincide exactly with west's right edge
(`x = 10`, `y` from 0 to 10).

**How.**

1. Click **Add room** again (now `room-1`).
2. In the Inspector, rename it `east`.
3. Drag its vertices to: `v0: (10.00, 0.00)`, `v1: (20.00, 0.00)`,
   `v2: (20.00, 10.00)`, `v3: (10.00, 10.00)`. The two left vertices land
   exactly on west's right-edge vertices.
4. Click **Fit** (toolbar) if the room is off-screen.

You should see two filled squares side by side, touching along `x = 10`.
Hover the cursor near that touching line: a **ghost door** — a translucent
amber bar — should appear where a click would succeed (more on that in
Part 2).

### Step 1.4 — Create the "store" room on part of west's top wall

**Purpose.** A partial shared edge: store's bottom side (6 m) sits inside
west's top wall (10 m). This exercises the *shared-span* door rule — a door
must fit entirely within the stretch the two rooms actually share.

**How.**

1. Click **Add room** (`room-2`); rename it `store` in the Inspector.
2. Drag its vertices to: `v0: (0.00, 10.00)`, `v1: (6.00, 10.00)`,
   `v2: (6.00, 16.00)`, `v3: (0.00, 16.00)`.

You should see an L-shaped arrangement: west and east on the bottom row,
store sitting on the left part of west's roof.

> Rooms may be concave (the interior fill is ear-clipped), and you can shape
> them further: right-click an edge to insert a vertex there (doors on that
> edge rescale to preserve their world position), right-click a vertex to
> remove it (doors on the two adjacent edges go with it; refused below 3
> vertices).

### Step 1.5 — Save the blueprint

**Purpose.** The document only exists on disk once saved, and several later
gates (scenario export, door status toggles) require a clean saved state.
By convention blueprint files carry the `.blueprint.json` extension; the
editor's dialogs filter on it.

**How.** **File → Save Blueprint**, choose a location (e.g.
`my-map.blueprint.json` inside the repo, or anywhere you like), and save.

You should see the status bar drop its **unsaved file** flag. Round-trip is
lossless: `save(load(x))` is byte-identical, so re-opening gives you back
exactly what you drew.

---

## Part 2 — Place doors

### Step 2.1 — Place the west–east door

**Purpose.** A door is an opening through a *shared* wall carrying a state
(open/closed/…) that governs traversal. In the **Definition view** you place
doors by clicking shared edges; the ghost preview is honest — it reuses the
same placement checks a click runs, so it never appears where a click would
be rejected.

**How.**

1. Make sure you are in the Definition view (**View → Runtime view** unticked).
2. Hover the cursor over the shared edge between west and east (`x = 10`).
   A translucent amber ghost bar should appear, centred on the nearest point
   of the shared edge, sized to the default width (1.0 m).
3. Left-click. The door is placed at the clicked position (`t` is the click's
   projection along the edge, in `[0, 1]`; width defaults to 1.0 m).
4. The new door is selected automatically, and the **Inspector** shows it:
   `Room index` and `edge` (the door's identity — read-only), `t`, and a
   **Width** drag-field (the only editable geometric property). To select a
   *different* door later, click its row in the **Blueprint** tree's **Doors**
   node — the viewport cannot pick an existing door (a click on a shared edge
   places a new one).

You should see a solid amber bar across the shared edge in the Definition
view. The status bar should read something like `3/3 room(s) · UNSAVED COMPILE
· unsaved file`.

### Step 2.2 — Understand the three placement rules

**Purpose.** On top of the core's checks, `EditBuffer::addDoor` enforces
three editor-only rules. Knowing them tells you why a click was refused and
why the ghost preview sometimes vanishes:

- **Fit** — the door must lie entirely within its edge. `t` is the *centre*
  and the door spans its `width`, so a centre within `width/2` of either edge
  end overhangs and is rejected.
- **Overlap** — a door must not overlap another door on the same wall. The
  test is by *edge collinearity* (the same physical wall reached through
  either room counts), then a 1-D interval overlap in metres.
- **Shared span** — the door's exact span `[t·L − width/2, t·L + width/2]`
  must sit entirely inside the stretch where the other room also has a wall.
  With store sharing only `x ∈ [0, 6]` of west's 10 m top edge, a door
  centred at `x = 8` is refused even though west has a wall there.

The buffer is deliberately *stricter* than the compiler: a door the buffer
accepts is always one the rebuild would accept, but not vice versa.

**How.** Nothing to do — but try hovering near store's bottom-right corner
and watch the ghost appear and disappear as you cross the shared-span
boundary. That is the rule working.

### Step 2.3 — Place the west–store door

**Purpose.** A second door, on a partially shared wall.

**How.** Hover the shared edge between west and store (`y = 10`, between
`x = 0` and `x = 6`) and left-click near its middle (the ghost will centre on
the shared stretch). You should now have two amber door bars.

### Step 2.4 — Adjust or remove a door

**Purpose.** Doors are editable objects: width is authorable, position is
identity.

**How.** Select a door by clicking its row in the **Blueprint** panel's
**Doors** tree (the viewport cannot pick doors). In the Inspector:

- Drag **Width** to change the door's span (the viewport redraws it at once).
- **Remove door** deletes it (also available from the tree's right-click
  context menu). Rooms likewise: **Remove room** in the Inspector or the
  tree context menu — dropping a room drops its agents and re-indexes the
  survivors.

**File → Save Blueprint** again when you're happy with the map.

---

## Part 3 — Compile and inspect the runtime

### Step 3.1 — Apply & compile

**Purpose.** **Apply & compile** rebuilds a fresh `Blueprint` from the buffer
(rooms in buffer order → ids 1..n; invalid rooms and doors referencing them
are skipped with a message), compiles the environment into walls and runtime
doors, and constructs a **fresh `WorldState`** with the full simulation
recipe installed (knowledge subscriber, action executor, decision loop, the
canonical ten systems). It is also the point where every authored change —
room edits, character definitions — lands in the world.

**How.** Click **Apply & compile** (toolbar).

You should see:

- The status bar's **UNSAVED COMPILE** flag clear (buffer no longer newer
  than the last compile).
- Wall/door counts appear: `3/3 room(s) · N wall(s) · 2 door(s) compiled`.
- A fresh session: any agents you placed before are back at their spec
  positions (this is the fresh-run model).

### Step 3.2 — Inspect the compiled geometry (Runtime view)

**Purpose.** The Runtime view is the visual-validation payload: it shows what
`compile()` actually produced — merged walls with endpoint markers, door
markers coloured by live status — rather than the authored rings. Walls render
**red while the buffer is newer than the last compile** (the stale state) and
white otherwise.

**How.** Tick **View → Runtime view**. Then:

- Left-click near a wall to select it. The **Inspector** shows its (read-only)
  endpoints, length, and the doors sitting on it; the selected wall draws
  thicker so it reads as highlighted even where walls cross.
- Note the shared wall `x = 10` is now a *single* merged wall — rooms that
  share a boundary reference the same wall.
- Toggle **View → Runtime view** off and on to compare the two views.

> Selections are positional in the runtime: a wall is identified by its place
  in the compile output's ordered wall list, so a recompile drops the wall
  selection unless the wall at that index kept identical endpoints.

### Step 3.3 — Toggle door status

**Purpose.** Doors carry live status (closed/open/locked/broken/destroyed);
the Inspector's **Open** / **Close** buttons mutate the compiled environment
directly — the inspection side of the simulation view.

**How.** Doors are selected in the **Blueprint** panel, not by clicking the
viewport (a shared-edge click places a *new* door; Runtime-view clicks select
walls/rooms and clear the door selection). Expand the **Doors** tree and
click the west–east door's row — the first door you placed; row labels read
`room · edge · t · w`. The Inspector shows `Compiled status: closed` with
**Open** and **Close** buttons. Click **Open**; the status bar says
`door opened`, and the Runtime view's door marker changes colour.

Two honest limits, both displayed:

- The toggle works only against a clean compile — edit anything and it shows
  `Stale - Apply & compile to refresh door status` (the buffer→runtime door
  index mapping is only valid for a clean compile).
- **Recompiling resets every door status to closed.**

---

## Part 4 — Author character definitions

### Step 4.1 — Create two contrasting characters

**Purpose.** The **Characters** panel authors character definitions — a name,
seven attributes (0–100: what an agent *can* do) and four personality traits
(−100…+100: how it *tends to behave*) — as session state. Definitions are the
cast **Place agent** places from; placing without a selected definition spawns
the shared **Observer** fallback (neutral everything).

**How.**

1. Open the **Characters** panel (tabbed with the simulation views).
2. Click **Add definition**. It appears as `character-0`, selected, starting
   neutral.
3. In the **Name** field type `scout`.
4. Set the **Attributes (0–100)** sliders: Bravery 80, Intelligence 60,
   Awareness 70, Strength 50, Agility 80, Stealth 60, Leadership 40.
5. Set the **Personality (-100...+100)** sliders: Risk preference +50,
   Sociability 0, Caution −40, Emotional stability +30.
6. Click **Add definition** again; name the second `veteran` with: Bravery 90,
   Intelligence 70, Awareness 60, Strength 70, Agility 40, Stealth 30,
   Leadership 80; Risk preference +20, Sociability +40, Caution +10,
   Emotional stability +60.

You should see both in the list as `scout - 0 agent(s)` and
`veteran - 0 agent(s)`, with an `[in use]` marker appearing once agents are
placed from them.

Validation is **validate-once**: an empty name rejects the whole definition
(the status bar says `definition not updated - the name cannot be empty`);
values are never silently clamped. Sliders are bounded to the valid ranges, so
rejections are rare in practice.

### Step 4.2 — Understand how definitions apply

**Purpose.** Definitions are session state: a definition added *after* the
last compile is not in the current world yet — placing from it fails honestly
until the next **Apply & compile**. At compile, every live definition is
registered into the fresh world's catalog in session order, and every placed
agent re-spawns from its (possibly edited) definition — the spec holds the
definition's *index*, not a copy, so edits land on the next compile.

**How.** Remember: edit a definition, then **Apply & compile**, and watch
placed agents respawn with the new properties (the **State** panel's Authored
section, below, reads them back).

**Delete definition** refuses while a definition is in use (the button is
disabled with the reason shown); remove or re-place the agents first. The
slot is tombstoned, so placement indices never shift.

---

## Part 5 — Place and seed agents

### Step 5.1 — Place two agents

**Purpose.** Placements are transient session state: `{ label, room, position,
definition, seed }` specs, re-applied after every rebuild. The **Place agent**
toggle arms a click-to-place tool; it places the Characters panel's selected
definition (or the Observer when none is selected). Both placing and stepping
are gated on a **clean compile** — agents must sit against the environment
being drawn.

**How.**

1. Click **Place agent** (toolbar) — it reads **Place agent: ON**.
2. Click inside **west** (e.g. near its centre). The agent is placed with the
   *selected* definition — select `scout` in the Characters panel first if you
   want scout, not the Observer. It is labelled `agent-0` (labels count from
   the number of existing placements).
3. Select `veteran` in the Characters panel, then click inside **east**. Now
   `agent-1` spawns from it.
4. Click **Place agent** again to disarm (the toggle stays clickable even
   while the buffer is dirty, so the mode can always be turned off).

You should see both agents as labelled dots in the viewport — in *both*
views, at their live positions.

### Step 5.2 — Read and manage placements

**Purpose.** The **Perception** panel's Agents section is the placement
roster: each entry shows `label (definition name)`, and for the selected agent
the **spec vs live** readout — the spec is the spawn definition, the live
position is where turns have moved it to.

**How.**

1. Open the **Perception** panel. Its header reads
   `Turn 0 · t=0s · 2 agent(s) · 0 observation(s)`.
2. Click an agent in the list (or click its dot in the viewport — selection
   works in any view, any mode, and takes priority over door/room/wall
   clicks). The selected entry shows:
   - `live: (x, y) in <room> · idle` (or `moving`),
   - `spec: (x, y) in <room>`,
   - the seed line (below).
3. The entry is read-only — an agent's editing (name, character, seed,
   relationships) and **Delete selected agent** live in the **Inspector**.
   Deleting removes the selected placement; knowledge of it clears on the
   *next* turn (eventual consistency, visible in the Knowledge section).

Selecting an agent also draws its overlays in the viewport: a translucent
**perception circle** — its effective range against a neutral-stealth target
(an authored awareness of 100 visibly widens it) — and the **group-fear
influence radius** in a fear-family hue.

### Step 5.3 — Seed the starting runtime state

**Purpose.** Each placement carries an authored **starting runtime state** —
fear, health, fatigue (0–100 each) — exactly as the scenario format carries
it. Condition is deliberately *not* definition-side content, so the seed lives
on the placement. The seed editor lives in the **Inspector** (the agent's
**Seed** subtree); the Perception panel keeps the read-only spec-vs-live
readout. Seeding goes through the controlled write paths only: one gesture,
one seed write, one event per axis that moved (the turn log shows exactly
that).

**How.**

1. Select `agent-1` (the veteran) in the Perception panel.
2. Its Perception entry shows the read-only pair: `seed: fear 0 · health 100 ·
   fatigue 0` and a `live:` line with the current values.
3. In the **Inspector**, expand the agent's **Seed** subtree, drag the **Fear**
   slider to 70 and *release*. The status bar says
   `seed applied - re-seeds at every compile`.
4. Give `agent-0` (scout) **Health 20** the same way — below the action gate
   (`kMinHealthForAction` = 25) — so the Condition gate lights up red later
   (Step 6.1).

Two behaviours to notice:

- Sliders **commit on release** — the drag moves the draft alone; the seed
  fires once when the drag ends.
- **Every recompile re-seeds**: agents return to their seed values like they
  return to their spec positions. Fear decays from the next turn (the
  recovery tick runs inside each turn).

### Step 5.4 — Seed a relationship

**Purpose.** The **Relationships** subtree in the **Inspector** authors
*directed* relationships between placed agents: five dimensions (friendship,
trust, loyalty, hostility, dependency), 0–100 each, **asymmetric by
construction** — A→B is the holder's own state and never touches B's toward
A. Absence is neutral: an unwritten pair reads `(unset)`, never a stored
zero. The Perception panel's **Relationships (selected agent)** section
keeps the read-only readback of the authored pairs.

**How.**

1. With `agent-0` (scout) selected, expand the **Relationships** subtree in
   the **Inspector**.
2. In the **Target** picker choose `agent-1`. (Only *other spawned* agents
   are offered — the strict contract needs both endpoints live.)
3. Set **trust** to 60 and **friendship** to 40 with the sliders, then click
   **Apply relationship**.
4. Now select `agent-1` and read the Perception panel's **Relationships
   (selected agent)** section: the pairs involving it are listed — and the
   reverse direction (agent-1 → agent-0) reads `(unset)`. That asymmetry is
   the point.
5. Select `agent-0` again: its readback lists the authored pair
   (agent-0 → agent-1) with the **live** value beside each spec line.

Relationships ship with no producers yet, so authoring is the only way they
move — and the decision layer's `relationshipAffinityPull` consumes them (you
will see the pull in the Score stage, Part 9). Pairs are re-applied at every
recompile, like seeds.

---

## Part 6 — Read the selected agent's state

### Step 6.1 — The State panel

**Purpose.** The **State** panel is the face of the M3 read surface: four
sections showing the selected agent's live state, queried per frame through
public queries — never cached, never re-derived in the shell.

**How.** With `agent-1` (veteran, fear seeded to 70) selected, open the
**State** panel:

- **Psychology** — `Fear 70 / 100 · fraction 0.70`.
- **Condition** — `Health 100 / 100 · action gate: >= …` and
  `Fatigue 0 / 100 · action gate: < …`. The gate constants are read from
  their source; a **violated gate marks its line in red** (select `agent-0`,
  seeded at health 20 in Step 5.3, to see one — 20 < the health gate of 25).
- **Relationships** — the five dimensions toward each *other* placed agent,
  by label; an unwritten pair reads neutral (the lazy-entry rule made
  visible). Select `agent-0` to see its authored trust 60 / friendship 40
  toward `agent-1`.
- **Authored** — the definition the agent was placed from: `from definition:
  veteran`, then its seven attributes and four traits. (An Observer agent
  answers the neutral properties until a definition is authored and the agent
  re-spawns from it.)

The no-selection and no-world states are facts, not errors ("no agent
selected" / "not compiled"), and the panel is never gated — it is inspection,
not mutation.

---

## Part 7 — Run the simulation

### Step 7.1 — Step a turn

**Purpose.** **Step turn** runs one **canonical turn**: the scheduler's full
lifecycle — snapshot preparation, time advancement, scheduled work, the system
update (all ten systems, in registration order), event resolution. There is
no auto-play: the world advances only on a manual step.

**How.** Click **Step turn** (toolbar; gated on a clean compile).

You should see the status bar report
`turn 1, t=Ns: N observation(s), N event(s)`, and in the viewport:

- The agents are still where they were (their only objective is the default **stay** — nothing moves them).
- Because scout and veteran are in different rooms, no sight-lines: only
  observations that *were* generated draw a line, and a blocked or
  out-of-range pair draws nothing — which is the point.
- The veteran's dot is **tinted with its fear fraction** (calm green → amber
  → alarm); the selected dot stays white (the selection cue outranks the
  tint).

Step a few more turns: watch the veteran's fear **recover** toward calm in the
turn log (`Fear 70 -> 63` style lines — the recovery tick, SIM-033), and the
State panel's Psychology section count down with it.

### Step 7.2 — Walk a turn phase by phase (Turn panel)

**Purpose.** The **Turn** panel exposes the scheduler's lifecycle one phase
at a time — the editor's window into *how a turn actually runs*. Clicking a
phase runs the turn *up to* that phase: the next phase steps it alone, later
phases fast-forward through everything in between. A fully walked turn is
bit-identical to a stepped one.

**How.**

1. Open the **Turn** panel. It reads `Turn N - …` with the walk state and
   five rows: **1 Snapshot prep**, **2 Time advance**, **3 Scheduled work**,
   **4 System update**, **5 Event resolve**, each with a **Run** button.
2. Click **Run** on phase 1, then 2, and so on. Each button is disabled once
   its phase has run — **there is no rewind**; the walk only moves forward,
   and once a turn is complete the next click begins the *next* turn.
3. Expand phase 3 with **[+]**: due one-shot tasks (the shipped simulation
   never schedules any — it usually reads `none scheduled`; phase 3's Run
   executes the whole due batch as one substep).
4. Expand phase 4 with **[+]**: the ten systems, each individually runnable
   — **Movement** (positions, door crossings, arrivals finalize),
   **Actions** (start/progress/clear against final movement), **Perception**
   (read-only; enqueues observations), **Beliefs** (this turn's observations
   become beliefs now), **Knowledge** (time-driven belief prune), **Fear**
   (recovery toward calm), **Group fear** (influence and reassurance),
   **Objectives** (per-agent self-generated objectives), **Threat objectives**
   (per-threat self-generated objectives), **Decision loop** (selection +
   reconciliation).
5. Alternatively, just click **Step turn** mid-walk: it *completes an
   in-progress walk* rather than putting a second driver on the world — and
   the turn counter counts turns *started*, so nothing double-counts.

### Step 7.3 — Make someone move

**Purpose.** Agents don't move until they hold an objective with a committed
plan. The quickest route is the Decision panel's pipeline (Part 9), but you
can also watch the machinery now: give scout a move objective later and step
turns — the dot walks a route **through the door**, the room entry and
arrival land in the turn log, and sight-lines/knowledge track it.

**How.** For now, step a couple more turns and watch the veteran's fear
recovery and (once scout moves near, later) the group-fear spread between
same-room agents — the group-fear circle drawn around the selected agent is
the rule's footprint.

---

## Part 8 — Observe: the Perception panel

### Step 8.1 — Read knowledge, observations and the turn log

**Purpose.** The Perception panel is the simulation's window: what agents
know (per-agent belief, never authoritative truth), what the latest turn
observed, and what happened (the turn log).

**How.** With an agent selected, expand its sections:

- **Knowledge** — the selected agent's `KnowledgeBase`, read live: per entity
  the label, last-known position and room, age, confidence and a staleness
  tag; the rooms it has ever known; and its cumulative observation log (newest
  first, capped at eight). Turns advance simulation time, so ages and
  staleness are the honest ones — a belief ages exactly as fast as the sim.
  (For an observation you need two agents in the same room within range:
  place a second observer next to the veteran, or move scout to east and step
  turns until it arrives, then watch the knowledge of west's contents age.)
- **Observations** — the latest turn's observations, with the observer/observed
  labels and rooms.
- **Turn log** — the latest turn's events: arrivals, interruptions, room
  entries, the objective lifecycle (starts, suspends, resumes, completions,
  abandons, decision records) and the M3 state deltas (psychology, condition,
  relationship — `before -> after`). It shows the sixteen most recent entries
  with an `... N earlier event(s)` counter when a turn held more, and carries
  its own grey legend stating the line grammar. The events are
  cause-agnostic by design — the payload says *what* moved, not why; the
  reasons live with the log's Why-log (Part 9) and are never guessed into the
  payloads.

---

## Part 9 — Decide: the Decision panel

### Step 9.1 — Open it and read the holdings

**Purpose.** The **Decision** panel (tabbed with Perception) answers two
questions about the selected agent: **which objectives it holds**, and **how
it comes to decide**. It is gated on the turn walk — it stays hidden until a
walk reaches phase 4's **Objectives** system, because before that no agent
holds a fresh belief and the pipeline could only come back empty.

**How.** Select an agent, then open the **Decision** panel (if hidden, step a
turn or walk to phase 4 first). The header reads `Decision view · <label>`.
The **Objectives (selected agent)** section lists the live holdings: slot,
type, id, priority, status, source, target — or `(holds nothing - issue one
below, generate, or run the chain)`.

### Step 9.2 — Configure an objective and ask the planner

**Purpose.** The **Objective (issue / plan config)** section is one shared
configuration for both the **Issue** button (inserts it as a player objective)
and the **Plan** button (a pure GOAP query for *this* configured objective —
writes nothing, fires nothing). Six objective types, each with its own target
controls: **move to location** (room picker), **follow** (agent picker),
**stay** (no target), **investigate** (point), **avoid area** (centre +
radius), **hide** (no target — SIM-108; the summary reads "conceal") — plus
an explicit **Priority** (0–1).

**How.**

1. Select `agent-0` (scout). In the config section set **Type** to
   *move to location* and **Destination** to `east`. The readout under the
   controls confirms `target: east`.
2. Click **Plan**. Beneath it the plan result reads out: the applied **search
   reach** (`search reach: maxSteps N · maxStates 4096` — the bounds the
   search ran under, scaled by the agent's own intelligence: below neutral
   the plan-length cap shrinks toward a floor of 1), per-step
   action kind → parameter → cost, the total cost, and the plan's knowledge
   assumptions — or a structured failure reason (a depth-limit verdict reads
   as search-reach exhaustion: the mechanism, visible).
3. Tick **Show plan in viewport**: the plan's shape draws — move steps' goal
   room walls thicker in the plan's magenta, door steps as markers, and the
   route as a polyline from the agent's live position through every hop's
   door to the destination room's centre.

### Step 9.3 — Run the decision pipeline, stage by stage

**Purpose.** The **Decision pipeline** table shows every action in series;
each button is disabled until its turn comes (nothing can be pressed out of
sequence), and each stage stores its snapshot and invalidates everything
downstream — a readout can never mix stages from different runs.

**How.** In the pipeline table (rows top to bottom):

| Stage | Button | Unlocks when / does |
| --- | --- | --- |
| Add player | **Issue** | a valid target is set — inserts the configured objective as a player objective (it enters the **primary** slot) |
| Add agent | **Generate** | always — this agent's rules run on its own fresh beliefs; candidates **commit directly** when the set has room (the pool is the overflow path) |
| 1 Collect | **Collect** | an objective exists (held or pooled) — assembles the evaluation set |
| 2 Score | **Score** | Collect has run — scored through the agent's **live decision context**: the context line shows the strain inputs it resolved (fear fraction, health, fatigue — raw), and the score table's pull column shows the per-candidate affinity pull (scout's trust 60 toward veteran is what feeds it) |
| 3 Select | **Select** | Score has run — the decision: reason, incumbent/challenger totals, the applied margin |
| 4 Commit | **Commit** | Select has run — the commit outcome |
| Shortcut | **Run full chain** | always — Collect→Commit in one call; the event lands in the turn log, the record in the why-log |

Try the staged walk first (**Collect** → **Score** → **Select** →
**Commit**), reading each readout: pooled candidates with rule provenance, the
evaluation set (`held · pooled`), the score table (one column per factor —
priority, urgency, expected benefit, risk, time/effort, commitment — plus the
total and the per-candidate pull; each cell is the scorer's own
`raw × weight = weighted` accounting, the six summing to the total), the
selection decision, the commit outcome. Then press **Run full chain** on a
fresh selection to see the whole thing in one press.

Then click **Step turn**: the decision loop runs every turn automatically, so
scout's committed move plan executes — open the door, walk to east — and the
turn log fills with the lifecycle (`ObjectiveSelected`, room entries,
`ObjectiveCompleted`).

### Step 9.4 — Read the why-log

**Purpose.** The turn log says *what* was decided; the **Why-log** section
(the SIM-029 diagnostics store read through the session) says *why*: the
per-agent record timeline, newest-first. Since the M3 work, every selection
record carries the resolved context (fear, attributes, personality,
condition) and per-candidate relationship values, so "why was risk damped?"
answers from the record alone.

**How.** In the Decision panel, expand the **Why-log** rows:

- A `kSelection` record expands into its full shape: the collection (evaluated
  entries with identity and origin, swept-invalid ids, the excluded held and
  pooled entries with their filter reasons), the score table (the staged
  probe's shape, from the record's own members), the context (the SIM-084
  row's fields from the record, plus the per-candidate relationship values),
  the suppressions, the decision (incumbent/challenger totals, applied
  margin) and the commit outcome.
- The five lifecycle/outcome kinds render flat and answer "why did *nothing*
  happen" / "why did it *fail*": `kHold` (the suspended primary),
  `kPlanReconciliation` (outcome, validity verdict, replan result),
  `kPlanFailure` (objective, failure class, the planner's reason detail),
  `kActionInterrupted` / `kActionFailed` (action id and the closed reason
  the core published).

Every rendered field traces to a record member — no editor-side
re-derivation. The 64-record ring self-evicts; clearing is a test seam with
no UI button.

### Step 9.5 — Browse the action vocabulary

**Purpose.** The **Action vocabulary** section lists the action registry's
definitions (id, kind, estimated cost, duration) — the actions the planner
composes from. Useful for reading plan steps against their definitions.

**How.** Expand it at the bottom of the Decision panel and compare a plan
step's kind → parameter → cost against the registry entry.

---

## Part 10 — Paths (inspection only)

### Step 10.1 — Find a path between two rooms

**Purpose.** The **Paths** panel is the path tool: pick two rooms, **Find
path**, and the route draws in the viewport's **Runtime view** only. It is
inspection-only — paths stay queries; the walk-a-route workflow is place +
order (give an agent a move-to-location objective instead).

**How.**

1. Open the **Paths** panel. Pick `west` and `store` in the two room
   pickers and click **Find path**.
2. Switch to the Runtime view (**View → Runtime view** ticked) to see the
   route — it should go through the west–store door. **Clear** resets the
   tool.

The path respects doors: consecutive rooms must be joined by a navigation edge
(a door), which is exactly the environment's own connectivity.

---

## Part 11 — Scenarios: load, run, verdict, author, export

### Step 11.1 — Load a shipped scenario

**Purpose.** **File → Open Scenario** loads a character-differentiation
scenario: its blueprint becomes the open document (scenario and blueprint are
one self-contained test), and the cast reflects into the session's own state
surfaces — each `characters[]` entry an authored definition, each `instances[]`
a placement with seeded state and its objectives, re-issued at every
recompile. The world builds with the scenario's seed. Room mapping is
keep-and-flag: a scenario room that no longer resolves flags its placement
(`unknown room "…"`) rather than dropping it; failed objectives flag the same
way and never drop the placement.

**How.**

1. **File → Open Scenario**. The dialog filters to `*.scenario.json` —
   blueprints (`*.blueprint.json`) and plain `.json` files stay out of the
   listing. (The shipped fixtures are plain `.json`: to load one through
   the dialog, type its path into the file-name field, or copy it under a
   `.scenario.json` name.)
2. Choose `tests/scenarios/completed-move.json`. (If you have unsaved work a
   confirm popup asks: *Discard unsaved changes and load "…"?* → **Discard &
   load** / **Cancel**.)

You should see the two-room fixture map in the viewport, the **Scenario**
panel populated (`Scenario · scout-completes-move`, seed, turn limit 300,
1 character, 1 instance, 1 assertion), and the status bar reporting the load:
`… 1 character(s), 1 instance(s), 1 assertion(s) held`.

### Step 11.2 — Run to the turn limit and read verdicts

**Purpose.** The **Scenario** panel is the payoff surface: **Run to turn
limit** steps the session's turns to the scenario's limit (the manual run the
no-auto-play rule allows; stepping stays available turn by turn in the Turn
panel), and **Evaluate now** answers at any point, honestly — a not-yet-decided
objective reads as its expectation not held, with the detail saying so. The
panel renders the evaluator's own pass/fail detail strings **verbatim** — a
reword would be a behaviour change.

**How.**

1. In the Scenario panel click **Run to turn limit**. The status bar reports
   `scenario run to turn limit 300 (300 turn(s) run)`.
2. Read the verdicts: `scout-1 / move-east · expect completed` with the
   evaluator's detail — **pass**, because the scout walks east and completes
   the objective. The verdicts are compile-bound like everything else: a
   recompile is a fresh run, and verdicts are earned by running it.

The shipped scenarios produce verdicts **bit-identical to the CLI runner** —
two world owners, one evaluator (pinned in `tests/test_sim_session.cpp`).

> The play window (Part 12) is the live surface for the same run: a
> separate session you step turn by turn, issue objectives into mid-play,
> and watch to the same verdicts.

### Step 11.3 — Author the expectation side

**Purpose.** The **Authoring** tree edits the
held document in place — the run and verdict surfaces read the edits live,
and every successful edit resets the verdict cache (the cached verdicts
describe the run these edits changed). It splits the two kinds of field into
their own sub-trees: **Scenario (name, notes, seed, turn limit)** holds the
document-level fields — one value for the whole run; the seed seeds the run
every assertion is judged against, it is not per-assertion — and
**Assertions** holds the per-assertion fields, the add form and the authored
list. An assertion picks an **instance**
(a placement), one of that instance's **objective holdings**, and the expected
**outcome** — the author's choice, never guessed by the editor. The outcome
vocabulary: `completed`, `rejected`, `planFailed`, `noPlan`.

**How.**

1. Expand **Authoring** — both sub-trees (**Scenario**, **Assertions**) open
   by default.
2. Change the **Turn limit** (e.g. to 60) — a value outside 1..1000000 is
   refused and snaps back (`turn limit must be 1..1000000 - keeping …`).
3. In the add-assertion form pick Instance `scout-1`, Objective `move-east`,
   Expect `completed`, and click **Add assertion**. (Duplicates are refused —
   the list already has that one.)
4. Click **Evaluate now** — the verdicts refresh against the edited document.

> Honesty note from the format's own docs: a `rejected` expectation is only
> meaningful with a *second* character competing, and today the M2 engine
> cannot produce that verdict end-to-end (a given objective inserts into the
> primary slot at issuance and no generated candidate beats it). The
> evaluator's rule is correct; the state is simply unreachable — the finding
> is reported rather than fixed (SIM-090).

### Step 11.4 — Export the scenario

**Purpose.** **File → Save Scenario** closes the loop: the session's authored
content becomes a scenario file — the missing comparisons (brave-vs-timid
`rejected`, leadership) are a designer workflow: open a scenario, build the
cast by eye, attach assertions, export. The gates refuse fail-closed, in the
status bar, *before* the dialog: **no scenario loaded**, **no open blueprint
file** (save the blueprint first — the scenario references the open
document's file), or **a dirty buffer** (the on-disk blueprint would not
match the session). The export itself refuses everything the loader would
refuse, plus writer-side stricteners (duplicate names, an instance without an
authored definition, dangling assertion/follow targets, authored
relationships — the format carries none, and silently dropping them would
misrepresent the run).

**How.**

1. With the scenario still loaded and the buffer clean, choose **File → Save
   Scenario**. The dialog defaults to the open blueprint's folder and stem
   (with the scenario's own extension).
2. Save (e.g. `scout-completes-move-exported.json`). The status bar confirms
   `scenario saved: … (re-run cmake to join the CTest suite)`.
3. The round-trip proof is the loader itself: **File → Open Scenario** on the
   exported file parses fail-closed and reproduces the same document and
   session.

### Step 11.5 — Join the CTest regression suite

**Purpose.** Each `tests/scenarios/*.json` is registered as a CTest test
(`scenario_<name>`) **at configure time** — the glob is evaluated at configure
time, so re-run cmake after adding a scenario file. The headless runner
`barricade_scenario` executes each one; exit 0 when every assertion held.

**How.**

```sh
cp scout-completes-move-exported.json tests/scenarios/
cmake -S . -B build-scenario -DBARRICADE_BUILD_TOOLS=ON
cmake --build build-scenario -j
ctest --test-dir build-scenario -R scenario --output-on-failure
```

Or run one scenario directly:

```sh
./build-scenario/tools/scenario_runner/barricade_scenario \
    tests/scenarios/scout-completes-move-exported.json
```

### Step 11.6 — Author a scenario from scratch

**Purpose.** Steps 11.1–11.5 start from a scenario file that already exists on
disk. SIM-096 closes the other end of the path: **File → New Scenario** holds
a fresh, empty scenario in the session (the map survives — the agreed rule is
everything but geometry), and the whole authoring workflow runs from there:
**New Scenario → save blueprint → place + define + objectives + seed +
assertions → Save Scenario → the file joins the CTest suite**. The systems
doc carries the full contract ([Scenario authoring from
scratch](../systems/blueprint-editor.md#scenario-authoring-from-scratch-sim-096));
this step is the walkthrough.

**How.**

1. **File → New Scenario.** The confirm popup appears only when the session
   has content; accept it. The status bar reads "new scenario (the map is
   kept)" — the rooms survive, and the session now holds an empty scenario.
2. **File → Save Blueprint** and save (e.g. `from-scratch.blueprint.json`).
   The scenario references the blueprint by path, so the file must exist
   before the export resolves the reference — save the blueprint first.
3. **Characters panel**: add a character definition (a name, attributes, a
   personality — e.g. a scout), select it, then **Apply & compile**. The
   compile registers the definition into the world, and a placement can only
   spawn from a registered definition.
4. **Place agent** (toolbar), then click a room (e.g. the west room). The
   tool places from the selected definition — the status bar confirms
   `- definition <name>`; with none selected it falls back to the shared
   Observer. The placed agent is auto-selected.
5. **Objectives panel**: with the agent selected, author its objective (e.g.
   a move to the east room, labelled `move-east`). The panel is
   selection-driven and not gated on compiling — authoring happens before
   any run.
6. **Inspector → Seed** sliders: set the agent's starting state (fear,
   health, fatigue — a non-default seed makes the round-trip meaningful).
7. **Scenario panel**: set the scenario's name, seed and turn limit, then add
   the assertion — the instance, one of its objective holdings (`move-east`)
   and the expected outcome (e.g. the agent reaches the east room).
8. **File → Save Scenario.** The gates refuse fail-closed until the format's
   minimums are met (at least one definition, one instance, one objective,
   one assertion; the blueprint file on disk). Save (e.g. `from-scratch` —
   the dialog appends `.scenario.json` to a name that lacks it).
9. The exported file joins the CTest suite exactly as in Step 11.5: copy it
   into `tests/scenarios/`, re-run cmake (the glob is evaluated at configure
   time), and `ctest -R scenario` runs it headless.

**The round-trip proof.** `tests/test_sim_session.cpp` pins the whole path
end to end: the from-scratch case authors a two-room scenario (west and east
joined by a door), places an agent, authors a move-east objective and a
completed-move assertion, exports, saves, reloads to an identical document
and session, and re-runs the verdicts twice — identical both times. And the
refusal case proves the export catches a dangling assertion: removing the
objective an assertion names refuses the export ("holds no objective
labelled …").

---

## Part 12 — Play a scenario: the play window

### Step 12.1 — Open the play window

**Purpose.** The **Play Scenario** button (toolbar) opens the play loop: a
modal that runs a *separate* simulation session, freshly built from the
loaded scenario file, where you watch autonomous agents turn by turn,
supply their next objective when they run dry, and read the scenario's
verdicts at the turn limit. The authoring session is never touched, and
the modal blocks the editor while open — no blueprint edit can happen
mid-play. The button is enabled only with a file-backed scenario held
(Step 11.1); without one it is disabled and the hint rides beside it.

**How.**

1. With `tests/scenarios/completed-move.json` loaded (Step 11.1), click
   **Play Scenario** (toolbar).

You should see the modal **Play Scenario - scout-completes-move**: the
header reads `turn 0 / 300`; the left column holds the map pane; the right
column holds one card per placement; below the columns, the **action log**
(a bordered strip, empty for now); the run controls **Next turn**,
**Restart** and **Close** span the width below. The editor behind is
blocked.

Two facts define the window (the full contract:
[Play window — settled invariants](../systems/blueprint-editor.md#play-window--settled-invariants-sim-102)):

- **The file is play's source.** The window reflects the scenario *file*;
  in-editor scenario edits reach play only once saved and the window is
  reopened.
- **The session is ephemeral.** Close ⇒ gone; reopen ⇒ fresh and
  deterministic (the scenario's seed).

### Step 12.2 — Watch the map, read a card

**Purpose.** The map pane renders the world through the same helper the
Viewport uses — with the play window's **own camera** (the Viewport's is
never touched): right-drag pans, the wheel zooms around the cursor, and a
left click on an agent dot selects it (click again to deselect). Dots read
exactly as in the Viewport: fear-tinted, the selection white, flagged
(unspawned) placements red — keep-and-flag, visible and explained. The
card column is the readout: one read-only card per placement, every line
through the session's own read helpers — **Identity** (live room +
position), **Condition** (health, fatigue), **Attributes** and
**Personality** (the authored base values, no modifiers), **Psychology**
(live fear), **Objectives** (one row per holding: type · target · slot ·
status · priority). The amber **needs objective** badge appears when an
agent holds no eligible objective — the cue that the next want is yours to
supply.

**How.** Pan and zoom inside the pane (the Viewport's camera stays put);
left-click the scout's dot.

You should see: the scout-1 card, its **Objectives** group showing the
scenario's holding — a move-to-location objective toward `east`, primary
slot, active, priority 1.00 — and the dot's selection mirrored on the card
(a band in the header colour, scrolled into view).

### Step 12.3 — Step turns

**Purpose.** Manual pacing: **one press = one canonical turn** — the same
verbatim `stepTurn()` the toolbar's **Step turn** makes (Part 7). No
auto-play, no timer: a run you advance by hand is a run you can fully
watch, and the replay is reproducible from the seed.

**How.** Press **Next turn**.

You should see: the counter reads `turn 1 / 300`, and the scout's dot
walks its route toward `east` (through the door); the card's **Identity**
line moves with it — the card and the dot read the same live position and
can never disagree. The pacing hint (`one press = one canonical turn; the
verdicts arrive at the turn limit`) states the contract until the limit.

**The action log.** Each stepped turn also appends to the strip below the
columns — what each agent did, turn by turn, one line per event:

```
turn 2   scout-1: open door started
turn 3   scout-1: open door completed
turn 6   scout-1: arrived in east
turn 6   scout-1: entered east
```

The log carries the agent-action families — action starts/completions/
interruptions/failures, movement arrivals, room entries, the objective
lifecycle and plan failures. The M3 state deltas (fear, condition,
relationships) stay out — they are state changes, not actions (the Turn
panel's log keeps them; the two logs render through the same formatter,
so an event reads one way in every surface). The strip scrolls to the
newest line on each step; scroll back any time between steps. **Restart**
clears it with the run — a restarted run earns its lines by running.

### Step 12.4 — Issue an objective mid-play

**Purpose.** The card's one verb: **Add objective** opens an inline form
that issues a player objective into that agent's holdings — through the
session's own write path (`ObjectiveSource::kPlayer`). The issued
objective competes with autonomously generated candidates through the
existing scoring loop: generation stays on, and the player is one voice in
the agent's motivational diet, not a monopoly.

**How.**

1. On the scout's card click **Add objective** — the form opens below the
   card.
2. Set **Type** to *move to location*: a **Destination** room combo
   appears (the buffer's rooms; a skipped room carries the Decision
   panel's `[INVALID]` marker). The other types carry their own inputs:
   *follow* offers a **Follow** combo of the other spawned placements,
   *stay* needs no target, *investigate* takes **Point x** / **Point y**,
   *avoid area* takes **Center x** / **Center y** + **Radius**, and
   *hide* (SIM-108) needs no target — its read-only summary reads
   `conceal`.
3. The read-only summary confirms the pick (`target: east`).
4. **Priority** is pre-filled `1.00` — the house player-issuance value
   (`kPlayerOrderPriority`), editable within 0–1. It is *not* the
   definition's default (0.0, a scoring seed).
5. Click **Issue**.

You should see: the form closes, and the card's **Objectives** group gains
a row — the issued objective, in the free slot (empty primary first, then
the first-free secondary), active, priority 1.00. It competes in the
turn's decision loop from the next turn on.

The limits and refusals, all visible:

- A **refusal** (invalid target, dead owner, …) keeps the form open — fix
  the pick in place; the status bar names the reason (`objective: …`).
- **Full slots**: the set holds three (primary + two secondaries). Once
  full, **Add objective** disables with the hint `(slots full - the set
  holds three)` — the manager refuses a fourth, never evicting. An
  already-open form still submits, and the bar carries the refusal.
- **Cancel** is always available (it closes the form and resets the
  draft) — including the case where the slots fill while the form is
  open.
- Issuance is **insert-only in v1**: nothing removes or replaces during
  play.

### Step 12.5 — Reach the turn limit: the verdicts

**Purpose.** At the limit the run's verdicts arrive — rendered from one
`evaluateScenario()` call (the lifted evaluator; the shell renders the
evaluator's verdicts, never re-derives them), contract strings verbatim.

**How.** Keep pressing **Next turn** to turn 300 — 300 presses is the
honest pace (the no-auto-play rule; the Scenario panel's **Run to turn
limit** is the authoring session's batch equivalent, Step 11.2).

You should see: the counter reads `turn 300 / 300   ·   limit reached`,
**Next turn** disables, and under the map the verdicts render:
`verdicts   ·   evaluated at turn 300`, then
`scout-1 / move-east   ·   expect completed   ·   PASS   ·   objective
completed` — pass green, fail red.

### Step 12.6 — Restart and close

**Purpose.** **Restart** re-initialises the run — the session rebuilds its
world from the same specs, the same buffer and the same seed: a
deterministic replay from turn 0. The verdict cache drops (a fresh run
earns its verdicts by running), the camera stays (the replay is watched
from the same view), and the run-scoped state — selection, issue-form
drafts — resets with the run. **Close** drops the play session entirely;
the authoring session and its document are untouched.

**How.** Click **Restart**: the counter reads `turn 0 / 300`, and the
card's holdings are back to the scenario's own objective alone — the
issued objective is gone (a restarted run earns its objectives fresh). Step a
few turns: the scout lands in the same places as before (same seed). Then
**Close**: the modal disappears and the editor carries on exactly as it
was. Reopening **Play Scenario** builds a fresh, deterministic run.

---

## Part 13 — Threats: author, place, run, watch (SIM-106)

Threats are the second agent kind: they author, place, run and read like
characters, with their own definition pool, their own senses and objective
generation, and their own honest reads where the character systems do not
apply (no psychology, no relationship holding, no diagnostics until
SIM-066). This part walks the whole arc on the map you have been building.

### Step 13.1 — Author a threat definition

**Purpose.** Threat definitions live in the same **Characters + Threats**
panel as characters, below the separator: name, the same seven attributes
(0–100), five capabilities (can attack / hide / retreat / search / guard),
the threat's senses (vision + range, hearing + range), eight objective
priority scales (one per objective type — the *avoid area* slot is never
authored or exported), and the attack (damage 0–100, accuracy 0–1).

**How.** In the panel's **Threat definitions** section, click **Add threat
definition**: a `threat-1` appears, selected, with the neutral draft loaded.
Set a name (say `stalker`), raise a couple of attributes, tick **can
attack**, set **vision** on with a range of 8, leave hearing off, and give
the attack a damage of 20 and an accuracy of 0.7. Every edit writes through
to the session immediately (the same keep-and-flag posture as characters:
a refusal rides in the status bar, never a silent clamp).

**You should see.** The definition listed with its use count (0 placed so
far). **Delete** stays disabled while anything references it — remove or
re-place the agents first, exactly like character definitions.

### Step 13.2 — Place a threat

**Purpose.** The Place agent tool places both kinds: the toolbar's kind
picker chooses. A threat placement references the selected threat
definition (there is no shared fallback — threats have no Observer
equivalent).

**How.** Select `stalker` in the Threat definitions section, set the
toolbar's kind picker to **Threat**, click **Place agent**, and click
inside a room.

**You should see.** A **violet diamond** at the click point (characters stay
circles), labelled `threat-1`. The Agents list in the Perception panel shows
it with a `, threat` tag. Selecting it opens the Inspector with the kind in
the header ("Threat 1"), and the definition picker offers the threat pool
only.

### Step 13.3 — Read a threat's state honestly

**Purpose.** Threats carry condition and knowledge like any agent, but not
psychology, not relationships as holder, not diagnostics yet. Every read
says so rather than dressing up a zero.

**How.** Select the threat and look around:

- **State panel** — the header carries the kind tag; **Psychology** reads
  "threats have no psychology"; **Condition** works (health/fatigue and the
  action gates); a **Concealment** node appears once the agent carries the
  component (the kHide action's write — SIM-045); **Authored** reads the
  threat definition's attributes, capabilities, senses and attack.
- **Inspector** — the **Seed** subtree has no fear slider ("Fear: n/a
  (threats have no psychology)"); health and fatigue seed like any agent's.
  **Relationships** refuses the holder side ("threats do not hold
  relationships — characters only"), while the *target* picker accepts any
  spawned agent, threats included.
- **Perception panel** — the seed-vs-live readout splits on kind (threats:
  health/fatigue only); knowledge reads the threat's own knowledge base
  (detections write into it).

### Step 13.4 — Run a turn with a threat

**Purpose.** Threats run the same canonical turn: their objectives generate
from their own definition (the world-scoped threat generator), their
senses drive detection, and the M4 events ride the turn log.

**How.** With the threat placed (and a character nearby to detect), click
**Step turn** a few times. In the **Decision** panel, select the threat:
the pipeline stages work through its own token — Collect pools its
generated objectives, Score reads its condition (the context line reads
"fear n/a (threat)"), the planner plans for it, and the follow picker and
target pickers accept threats as targets.

**You should see.** In the turn log: `ThreatDetected` ("stalker-1 detected
scout-1"), and once it can reach and attack: `AttackResolved` (hit/miss +
damage); searches resolve with their outcome (`found`, `missed`, or
`no concealed contender`). The threat's **Why-log** node says honestly that
threats record no diagnostics — the store is character-keyed until SIM-066.

### Step 13.5 — Threats and the scenario round-trip

**Purpose.** Threats persist through scenarios: the format's threats slot
(SIM-105) carries the threat types and the threat instances, and the editor
authors and exports both.

**How.** With a scenario held (load one or author from scratch — the format
requires at least one character even in a threat-bearing scenario), open the
**Scenario** panel: a **Threat types** node lists the document's threats
(attributes, capabilities, senses, attack), and the **Instances** node tags
threat instances "[threat, threat]" with health/fatigue seeds only. In the
assertion authoring UI, threat instances appear in the instance picker with
a `(threat)` tag.

**You should see.** **Save Scenario** exports the threats slot; a threat
instance without authored objectives omits the `objectives` key (the format
refuses an empty array). One honest refusal to know about: a `noPlan`
assertion against a threat is refused by the session — the diagnostics are
character-keyed until SIM-066 — and the status bar carries it.

### Step 13.6 — Watch threats in the play window

**Purpose.** The play window shows threats like any agent — violet diamond,
read-only card — with the run's own honesty.

**How.** Open **Play Scenario** with a threat-bearing scenario loaded (the
shipped `tests/scenarios/threat-move.json` is the reference) and step turns.

**You should see.** The threat on the play map as a violet diamond (a
concealed agent carries the thin concealment ring, in the editor and the
play pane alike); its card tagged "[threat]" with no "needs objective"
badge and a read-only issue note ("threat - autonomous; objectives come
from its definition and generation") — threats take no issued objectives in
the play window. The follow picker and target pickers list threats with
"(threat)" tags, and the action log formats the M4 events.

---

## Part 14 — Headless validation in CI

### Step 14.1 — Use `--check`

**Purpose.** `blueprint_editor --check FILE.json` validates a blueprint
headlessly (never touches the windowing stack — safe on CI and under
sanitisers) and exits 0/1. The repo's own CI net runs it over every fixture:
the `check_fixtures` CMake target fails the build on any non-zero exit.

**How.**

```sh
./build-tools/tools/blueprint_editor/blueprint_editor --check \
    tests/fixtures/blueprints/concave_l.json
```

Handy before committing any blueprint you hand-edited: the loader is
all-or-nothing (every rule violation is collected, the load fails as one
unit), and rings shorter than 3 vertices *load* but are flagged invalid by
the buffer — a hand-edited file can describe a broken room, and the editor
shows it rather than refusing to open.

---

## Part 15 — Limits and gotchas

**Purpose.** So you don't mistake a design decision for a bug.

**How.** Keep these in mind:

- **No undo/redo.** Edits are immediate; the only safety net is keep-and-flag
  plus the file's lossless round-trip.
- **Session state is transient.** Placed agents (characters and threats
  alike), character and threat definitions, seeds, relationships and turns
  are never written into the blueprint file. New/Open reset them. The only
  way to persist authored content is a **scenario** (File → Save Scenario),
  and its gates require a loaded scenario, an open blueprint file, and a
  clean buffer.
- **No auto-play.** The world advances only on **Step turn** (or the Turn
  panel's phase walks, a scenario's Run to turn limit, or the play
  window's **Next turn**).
- **Recompile = fresh run.** Agents return to spec positions, seeds and
  relationship pairs re-apply, door statuses reset to closed, plan/probe
  snapshots and run evidence are dropped. Verdicts are earned by running.
- **Clean-compile gating.** Place agent, Step turn, door Open/Close and the
  Scenario run buttons all require `compiled && !bufferDirty`; the status bar
  shows **UNSAVED COMPILE** when the buffer is ahead. Selection is never
  gated — inspection works everywhere.
- **Stricter-than-compiler doors.** The buffer's fit/overlap/shared-span
  rules may refuse a door the core compiler would accept — one-directional by
  design (`buffer.ok ⇒ core.ok`).
- **No path execution, no decision execution.** The Paths panel inspects
  routes; the Decision panel reads the M2 chain and drives the staged probe,
  but nothing acts on a committed decision beyond what the turn's decision
  loop does.
- **Threat reads are kind-honest.** Threats have no psychology (no fear
  seed, no psychology read), hold no relationships, and record no
  diagnostics until SIM-066 — every such surface says so instead of
  dressing up a zero. Threats take no issued objectives in the play window
  (they are autonomous; the card says so). The *avoid area* priority slot
  is never authored or exported.
- **ASCII + middle dot only** in rendered panel strings — the embedded font
  covers ASCII + Latin-1, so a glyph outside that range would render as the
  fallback character.
- **The imgui shell itself is deliberately untested** (input handling,
  docking behaviour); the logic under it — `editor_lib`, linked without any
  imgui or GL — is where the invariants live, and it is thoroughly covered by
  the `[editor]` test suite.

---

## Part 16 — Capstone: create the "Narrow Escape" scenario from scratch

Everything before this part taught one feature at a time on a three-room map.
This capstone puts them all together: you author a real, shipped scenario —
`the-narrow-escape` — from scratch, on the mansion's ground-floor blueprint.

The story: **Marlow** the footman and **Hale** the housekeeper are in the
**Living room** when a **Burglar** works his way in. Marlow's order is to duck
into concealment the moment the room turns hostile and then make for the
**Garden** through the Conservatory; Hale's order is the Garden too, a pace
behind him. Three assertions pin the escape — Marlow conceals, Marlow reaches
the Garden, Hale reaches the Garden. Whether the burglar's search finds Marlow
behind the drapes, and whether his blows land on the run, is the trace's
business; the escape's verdict is not.

The walkthrough follows the from-scratch contract's forced ordering
([Scenario authoring from
scratch](../systems/blueprint-editor.md#scenario-authoring-from-scratch-sim-096)):
new scenario → metadata → define the cast → compile → place → objectives →
seed → assertions → export. It reuses the panels from Parts 4, 5, 11 and 13 —
cross-referenced at each step rather than re-taught.

### Step 16.1 — Open the mansion map

**Purpose.** A scenario is self-contained — a blueprint reference plus the cast
and assertions — and this scenario's map is the mansion's ground floor:
fifteen rooms, the escape running Living room → Conservatory → Garden. Open it
as the session's document; **File → New Scenario** keeps it (Part 11.6's rule:
everything but geometry).

**How.** **File → Open Blueprint** and choose
`resources/mansion-ground-floor.blueprint.json` (a confirm popup asks about any
unsaved work). Optionally walk the escape route first: the **Paths** panel,
`Living room` → `Garden`, **Find path** — in the Runtime view it runs through
the Conservatory.

You should see the mansion in the viewport: the Living room, the Conservatory
off its west wall, the Garden beyond that, the Ballroom and the rest arranged
around them.

> The blueprint file is already on disk, which is what the export's "blueprint
> file" gate checks (Step 16.11). If you edit the map, save it (**File → Save
> Blueprint**) before exporting.

### Step 16.2 — Start a fresh scenario

**Purpose.** **File → New Scenario** holds an empty scenario in the session —
the door SIM-096 added — and keeps the map.

**How.** **File → New Scenario** and accept the confirm popup.

You should see the status bar read "new scenario (the map is kept)" and the
**Scenario** panel show an empty scenario: the default seed, the authoring turn
limit (300), no instances.

### Step 16.3 — Set the scenario's metadata

**Purpose.** The document-level fields live in the **Scenario** panel's
**Authoring → Scenario** subtree (Part 11.3). The seed seeds the run every
assertion is judged against; the turn limit caps it. The shipped scenario runs
60 turns on seed 7.

**How.** Name it `the-narrow-escape`, set **Seed** to `7` and **Turn limit** to
`60`. **Notes** is optional — the shipped file carries the story there, and the
field takes any text.

You should see the fields take the values; the turn limit validates against the
loader's 1..1000000 range.

### Step 16.4 — Author the two characters

**Purpose.** Marlow and Hale are character definitions — seven attributes
(what they *can* do) and four personality traits (how they *tend to behave*),
Part 4.

**How.** In the **Characters** panel, **Add definition**, name it `Marlow` and
set the sliders: Bravery 65, Intelligence 55, Awareness 70, Strength 50,
Agility 75, Stealth 60, Leadership 40; Risk preference +20, Sociability +10,
Caution −20, Emotional stability +10. **Add definition** again for `Hale`:
Bravery 55, Intelligence 60, Awareness 55, Strength 45, Agility 45, Stealth 40,
Leadership 55; Risk preference −10, Sociability +30, Caution +20, Emotional
stability +30.

You should see both listed; each gains its `[in use]` marker once an agent is
placed from it (Step 16.7).

### Step 16.5 — Author the Burglar

**Purpose.** The burglar is a threat definition (Part 13.1): the same seven
attributes, five capabilities, senses, eight priority scales and the attack.
He can attack and search; he cannot hide, retreat or guard. One scale is not
neutral — **attack** at 1.25, so his strikes weigh heavier in his own
generation.

**How.** In the **Characters + Threats** panel's **Threat definitions** section,
**Add threat definition**, name it `Burglar`, and set:

- **Attributes** — Bravery 70, Intelligence 55, Awareness 65, Strength 70,
  Agility 60, Stealth 45, Leadership 0.
- **Capabilities** — tick **can attack** and **can search**; leave the rest off.
- **Senses** — **vision** on with range `8.0`; **hearing** off (range `0`).
- **Priority scales** — **attack** `1.25`, every other scale `1.0`.
- **Attack** — damage `12`, accuracy `0.5`.

You should see the definition listed with its use count (0 placed so far).

### Step 16.6 — Compile to register the cast

**Purpose.** Definitions register into the world at **Apply & compile** — a
placement can only spawn from a registered definition (the from-scratch
contract's ordering, step 4).

**How.** Click **Apply & compile**.

You should see the status bar's compile counts appear; all three definitions
are now in the world's catalog.

### Step 16.7 — Place the cast

**Purpose.** The **Place agent** tool places both kinds — the toolbar's kind
picker chooses Agent or Threat (Parts 5 and 13.2). All three spawn in the
Living room: the escape starts the moment the room turns hostile.

**How.**

1. Select `Marlow` in the Characters panel, set the kind picker to **Agent**,
   click **Place agent**, and click the Living room near `(14.5, 6.5)`.
2. Select `Hale` and place her likewise near `(17.0, 6.5)`.
3. Select `Burglar` in the Threat definitions section, set the kind picker to
   **Threat**, and click the Living room near `(18.5, 8.0)` — a violet diamond.
4. Click **Place agent** again to disarm.

You should see two circles and a violet diamond in the Living room, and the
**Perception** panel's Agents list reading `marlow-1 (Marlow)`,
`hale-1 (Hale)`, `burglar-1 (Burglar, threat)`.

> The click point becomes the placement's position. The shipped scenario uses
> exactly the coordinates above; small offsets are harmless — the escape
> verdicts are robust to them — but the trace is only bit-reproducible at the
> exact spec positions.

### Step 16.8 — Author the objectives

**Purpose.** The **Objectives** panel authors each agent's holdings
(selection-driven, not gated on compiling). Order matters: the first objective
authored takes the **primary** slot and the second a secondary — so Marlow's
`hide` is authored first (his primary at spawn, the "duck into concealment"
order) and `garden-run` second.

**How.**

1. Select `marlow-1`. In the **Objectives** panel's add form set **Label**
   `hide`, **Type** *hide* — its target line reads "(hide carries no target)" —
   and click **Add objective**. Then set **Label** `garden-run`, **Type** *move
   to location*, **Room** `Garden`, and **Add objective** again.
2. Select `hale-1` and author `garden-run` (move to location → `Garden`) the
   same way.
3. The burglar takes no authored objectives — threats self-generate (Part 13).

You should see Marlow holding `hide` (primary) and `garden-run` (secondary),
Hale holding `garden-run`, and the burglar holding nothing.

### Step 16.9 — Seed the starting states

**Purpose.** Each placement carries its starting runtime state (Inspector →
**Seed**, Part 5.3). For this scenario the seeds are the defaults — the cast
spawns calm — and their fear is *earned* during the run: the burglar's
detection drives it through the fear wiring (SIM-107), not the seed.

**How.** Select each agent and confirm (or set) **Seed**: fear `0`, health
`100`, fatigue `0`. The burglar's seed carries health and fatigue only —
threats have no psychology (Part 13.3).

You should see the seed rows read back. A non-default seed would make the
round-trip below more meaningful; the shipped cast simply starts clean.

### Step 16.10 — Add the assertions

**Purpose.** The **Scenario** panel's **Authoring → Assertions** subtree adds
the per-assertion fields: an instance, one of its objective holdings, and the
expected outcome — the author's choice, never guessed (Part 11.3).

**How.** Add the three assertions the escape pins:

| Instance | Objective | Expect |
| --- | --- | --- |
| `marlow-1` | `hide` | `completed` |
| `marlow-1` | `garden-run` | `completed` |
| `hale-1` | `garden-run` | `completed` |

You should see the three listed under **Assertions**.

### Step 16.11 — Export the scenario

**Purpose.** **File → Save Scenario** writes the session's authored content to
disk. The gates refuse fail-closed until the format's minimums are met — at
least one definition, one instance, one objective, one assertion, and the
blueprint file on disk (Step 16.1).

**How.** With the buffer clean, **File → Save Scenario**, navigate to
`tests/scenarios/`, name it `encounter-narrow-escape`, and save.

You should see the status bar confirm
`scenario saved: … (re-run cmake to join the CTest suite)`. Saving into
`tests/scenarios/` is what makes the blueprint reference resolve to
`../../resources/mansion-ground-floor.blueprint.json` — the same path the
shipped file carries, because the editor computes it relative to the scenario
file's directory.

### Step 16.12 — Verify the round-trip

**Purpose.** The proof is the loader and the runner, not your eyes: the
exported file must parse fail-closed, reproduce the session, and earn its
verdicts.

**How.** Either reopen it — **File → Open Scenario** on the exported file
reloads the same document and session — or run it headless and join the suite:

```sh
./build-scenario/tools/scenario_runner/barricade_scenario \
    tests/scenarios/encounter-narrow-escape.json
# or, with the whole suite:
cmake -S . -B build-scenario -DBARRICADE_BUILD_TOOLS=ON
cmake --build build-scenario -j
ctest --test-dir build-scenario -R scenario
```

You should see the three verdicts pass — `marlow-1 / hide`,
`marlow-1 / garden-run` and `hale-1 / garden-run`, all `completed` — and exit
code 0. Add `--trace` to watch the escape turn by turn: the detection, the
fear climb, Marlow slipping into concealment, and both of them reaching the
Garden.

> Your export is the shipped scenario in substance — the writer emits the
> format's full explicitness, so the document, the session and the verdicts
> match `tests/scenarios/encounter-narrow-escape.json` (the hand-authored
> file's byte formatting may differ from the editor's). To watch it live, load
> it and open the **Play Scenario** window (Part 12): the same escape, stepped
> turn by turn, with the verdicts at the limit.

---

## Appendix A — Quick reference

**Toolbar:** `Add room` · `Apply & compile` · `Fit` · `Place agent` (kind
picker: `Agent` / `Threat`) · `Step turn` · `Play Scenario`

**Play window:** `Next turn` · `Restart` · `Close`; per-card issue form:
`Add objective` → `Type` / target / `Priority` → `Issue` / `Cancel`

**Menus:** File → `New` / `New Scenario` / `Open Blueprint` / `Save
Blueprint` / `Open Scenario` / `Save Scenario` · View → `Grid` / `Snap to
grid` / `Grid size` / `Runtime view`

**Panels:** Blueprint · Viewport · Inspector · Paths · Perception · Decision ·
Turn · Scenario · State · Characters + Threats · Objectives · Status

**Objective types (Decision config):** move to location · follow · stay ·
investigate · avoid area · hide

**Attributes:** Bravery · Intelligence · Awareness · Strength · Agility ·
Stealth · Leadership (0–100)

**Personality traits:** Risk preference · Sociability · Caution · Emotional
stability (−100…+100)

**Relationship dimensions:** friendship · trust · loyalty · hostility ·
dependency (0–100, directed)

**Seed axes:** fear · health · fatigue (0–100)

**Scenario outcomes:** completed · rejected · planFailed · noPlan

**Turn phases:** 1 Snapshot prep · 2 Time advance · 3 Scheduled work ·
4 System update · 5 Event resolve

**Phase-4 systems (registration order):** Movement · Actions · Perception ·
Beliefs · Knowledge · Fear · Group fear · Objectives · Threat objectives ·
Decision loop

**Threat definition (SIM-106):** name · seven attributes (0–100) ·
capabilities (attack / hide / retreat / search / guard) · senses (vision +
range, hearing + range) · eight objective priority scales (avoid area never
authored) · attack (damage 0–100, accuracy 0–1)

## Appendix B — File formats at a glance

**Blueprint (`barricade.blueprint` v1)** — rooms + doors only; the file the
editor saves:

```json
{
  "format": "barricade.blueprint",
  "version": 1,
  "rooms": [
    { "name": "room-a", "vertices": [[0, 0], [10, 0], [10, 10], [0, 10]] }
  ],
  "doors": [
    { "room": 0, "edge": 1, "t": 0.5, "width": 1.0 }
  ]
}
```

`doors[].room` is a 0-based index into `rooms` (authoring order), never a
`RoomId`. Load is all-or-nothing; save is byte-identical round-trip.

**Scenario (`barricade.scenario` v1)** — the self-contained test: blueprint
reference (relative to the scenario file's directory), seed, turn limit,
`characters[]` (attributes + personality), `instances[]` (room, position,
seeded state, objectives), `assertions[]` (instance + objective + expect)
and the optional `threats[]` slot (SIM-105: threat types and threat
instances — health/fatigue seeds only; a threat instance without authored
objectives omits the `objectives` key). See
[docs/systems/scenarios.md](../systems/scenarios.md) for the full schema;
`tests/scenarios/*.json` are worked examples (`threat-move.json` carries
threats).