# Blueprint editor

Issue #69 (M1 — tooling) ships a small desktop editor for authoring and
inspecting **Blueprints** — room and door definitions — and for visually
validating what `Environment::compile()` produces. The viewport has two
views: a **Definition** view for authoring (rooms, doors, vertices) and a
**Runtime** view for inspecting the compiled geometry (walls, door
statuses). An **observation view** places transient agents into the compiled
blueprint and steps the real perception system to show which agents detect
which. The design rationale lives in `docs/proposals/blueprint-editor.md`
and `docs/proposals/blueprint-editor-observations.md`; this doc describes
what was built, how to build and run it, and the invariants it preserves.

The editor is a pure *consumer* of the public core API: `barricade_core`
was not modified for it, and nothing in the simulation depends on it.

## Build gating

The editor is behind `BARRICADE_BUILD_TOOLS`, **default OFF**:

```sh
cmake -B build-tools -DBARRICADE_BUILD_TOOLS=ON -S .
cmake --build build-tools -j
```

With the option off, the configure step references no glfw/imgui targets at
all, `tests/` gains no extra sources, and CI is unaffected — verified by a
fresh default build producing the identical test suite minus the
`[editor]` cases.

### Dependencies

| Dependency | How | Notes |
| --- | --- | --- |
| dear imgui | Vendored, `docking` branch | Docking is a *branch*, not a master-branch flag. Pinned commit + `VERSION` + `MANIFEST.sha256` in `third_party/imgui/` (16 files, `imconfig.h` included). Verify with `sha256sum -c MANIFEST.sha256` from `third_party/`. |
| nlohmann/json | Vendored, single header | v3.11.3 at `third_party/nlohmann/json.hpp` + `VERSION`. Exposed to consumers as the `nlohmann_json` interface target (include root `third_party/`). |
| nativefiledialog-extended | Vendored | v1.4.1 at `third_party/nfd/` + `VERSION` + `MANIFEST.sha256`. Native open/save dialogs behind File > Open / Save; consumed via `add_subdirectory` with nfd's own tests and install targets off. |
| GLFW | System dep, **not** vendored | Tooling-only. See below for Wayland-only boxes. |

NFD's platform backends need system packages: on Linux, `gtk+-3.0`
(`libgtk-3-dev`) for the GTK backend or `dbus-1` (`libdbus-1-dev`) for
the xdg-desktop-portal backend, plus `wayland-client` and
`wayland-scanner` (`libwayland-dev`) for Wayland window parenting. The
tools build probes for the two backends at configure time and picks
whichever exists (GTK preferred — this repo's Wayland-only development
boxes often lack GTK dev headers, so the portal backend is the expected
fallback there); `-DNFD_PORTAL=ON/OFF` forces a choice, and finding
neither fails configuration with install hints. Windows and macOS get
their native dialogs from nfd's Win32/Cocoa backends with no extra setup.

GLFW on a Wayland-only box: distro packages may be absent or X11-focused.
Building from source, Wayland-only, works and is the configuration this
repo was developed against:

```sh
git clone --branch 3.4 --depth 1 https://github.com/glfw/glfw.git
cmake -S glfw -B build-glfw \
  -DGLFW_BUILD_X11=OFF -DGLFW_BUILD_WAYLAND=ON \
  -DCMAKE_INSTALL_PREFIX=$HOME/.local
cmake --build build-glfw -j && cmake --install build-glfw
# then configure the editor with:
cmake -B build-tools -DBARRICADE_BUILD_TOOLS=ON \
  -DCMAKE_PREFIX_PATH=$HOME/.local -S .
```

Two build hardening details worth knowing:

- **X11 probe.** imgui's GLFW backend has an X11 code path referencing
  `glfwGetX11*` symbols that only exist in X11-enabled GLFW builds.
  `tools/blueprint_editor/CMakeLists.txt` probes for those symbols with
  `check_cxx_source_compiles` and defines the backend's own supported
  `IMGUI_IMPL_GLFW_DISABLE_X11` macro when they are missing — no vendored
  source modification, and the failure mode is cosmetic (floating-window
  polish), never a broken build. The same probe results feed nfd's GLFW
  glue header (a Wayland probe was added alongside), so dialog window
  parenting is enabled per platform the linked GLFW actually exposes;
  an absent platform degrades to an unparented dialog. The probes link
  whichever GLFW target is real — the namespaced `glfw3::glfw` may be an
  alias, and `try_compile` cannot forward aliases.
- **X11 `Status` macro.** `glfw3native.h` drags in the X11 headers, and
  `X11/X.h` leaks `#define Status int` into the global namespace — which
  would silently turn every `barricade::Status` into an `int`. `app.cpp`
  `#undef`s `Status` after the nfd includes (imgui.h does the same
  internally, but only for includes that precede it).
- **No system GL headers.** The imgui target defines `GLFW_INCLUDE_NONE`
  for its own translation units: the GLFW backend would otherwise drag in
  `/usr/include/GL/gl.h`, and the OpenGL3 backend uses its own embedded
  dlopen loader (`imgui_impl_opengl3_loader.h`). The tools build needs no
  GL development headers and links no GL library.

## Architecture

```
tools/blueprint_editor/
  include/barricade_editor/
    editor_buffer.hpp     EditBuffer — the edit side's source of truth
    editor_geometry.hpp   shared-edge / projection helpers
    editor_file.hpp       v1 JSON load/save
    rebuild.hpp           EditBuffer → Blueprint (+ report)
    sim_session.hpp       SimSession — WorldState owner, placements, perception
    app.hpp               AppState + runApp (GUI shell)
  src/
    editor_buffer.cpp  editor_geometry.cpp  editor_file.cpp  rebuild.cpp
    sim_session.cpp
    app.cpp  viewport.cpp  main.cpp         (imgui/GLFW shell + CLI)
```

The split that matters: **`editor_lib`** (buffer, geometry, file, rebuild,
sim session) contains no imgui or GL includes and is what the test suite
links against; the **shell** (`app.cpp`, `viewport.cpp`, `main.cpp`) is the
untested imgui layer. Tests therefore exercise every rule that matters
without a display.

### The edit buffer and the rebuild rule

`EditBuffer` holds rooms and doors as plain entries addressed by **buffer
index** (never `RoomId` — ids are re-issued per blueprint). Two rules keep
the editor honest:

1. **Invalid shapes are kept and flagged, never dropped.** A vertex drag
   that produces a self-intersecting ring stays in the buffer with an
   error message; the viewport draws it red and the status bar explains.
   Hiding the user's in-progress work would be worse than showing the
   problem.
2. **Live validation mirrors the core, then adds editor-only rules.**
   Every door mutation runs `Blueprint::addDoor`'s checks — room and edge
   ranges, `t`/`width` sanity, near-duplicate `t` — plus three placement
   rules the compiler does not enforce (below), one of which is a
   *stricter* notion of "shared": the compiler accepts a door anywhere on
   an edge that overlaps a neighbour's edge somewhere, while the buffer
   requires the door's exact span to sit fully inside the shared stretch.
   That makes the buffer deliberately *stricter* than the rebuild
   authority, so the acceptance invariant is one-directional: a door the
   buffer accepts is always one the rebuild would accept
   (`buffer.ok ⇒ core.ok`), but the buffer may reject a door the core
   would accept. A door whose only shared counterpart room is *invalid*
   does not count as shared (the rebuilt blueprint contains only validated
   rooms).

**Apply & compile** rebuilds a fresh `Blueprint` from the buffer (rooms in
buffer order → ids 1..n ascending; doors in buffer order), skipping
invalid rooms and any door referencing them, then calls
`Environment::compile()`. The report carries the buffer→runtime door index
mapping the Inspector uses for Open/Close; because that mapping is only
valid for a clean compile, the Inspector disables the toggle while the
buffer is newer than the last compile ("UNSAVED COMPILE" in the status
bar).

### Door placement rules

On top of the core's checks, `EditBuffer::addDoor` enforces three
editor-only rules. None exists in `Blueprint::addDoor` — which checks
sharing only at *edge* level, while the buffer's span rule is strictly
stronger — and together they are what makes the buffer stricter than the
compiler:

- **Fit.** A door must lie entirely within its edge. `t` is the door's
  *centre* and the door spans `width` metres, so a door whose centre sits
  within `width/2` of either edge end overhangs and is rejected. The check
  uses a `kGeometryEpsilon` slack so a door that exactly fills the wall is
  not rejected on float noise.
- **Overlap.** A door must not overlap another door on the same wall. A
  shared wall can be referenced from *either* room's ring, so overlap is
  tested by **edge collinearity** — not by `(roomIndex, edgeIndex)`
  equality — and then as a 1-D interval overlap in metres along the shared
  line. This catches the same physical wall reached through two different
  rooms; an index-equality test would miss it.
- **Shared span.** The door's exact span — `[t·L − width/2, t·L + width/2]`
  metres along an edge of length `L` — must lie entirely inside the stretch
  where another room's ring also has a wall (`isDoorSpanShared`). Edge-level
  overlap is not enough: with a 10 m edge shared over `[3, 7]` by the
  neighbour, a door centred at 1.5 m is rejected because only one room has
  a wall there, while one centred at 3.5 m (span `[3, 4]`, flush with the
  shared end) is accepted.

All three live in `editor_lib` (`EditBuffer::checkDoorPlacement`, which
`addDoor` calls and the ghost-door preview reuses), so they are unit
tested and the preview never shows a placement a click would reject.

## Views

The viewport renders one of two views, toggled from **View → Runtime
view** (the Definition view is the default). The split keeps authoring
actions and inspection actions from fighting over the same click.

### Definition view

The buffer, as authored:

- **Rooms** — a faint interior fill (validated rings only, ear-clipped),
  an outline (red when the ring is invalid, brighter when selected),
  vertex dots, and an "invalid" label on broken rings.
- **Doors** — an amber bar across the shared edge at each door's position,
  sized to its width. Buffer doors carry no runtime status, so they use
  the authored colour.
- **Ghost-door preview** — a translucent bar at the nearest shared edge
  while hovering, drawn *only where a click would actually succeed*: it
  reuses `checkDoorPlacement`, so it never previews a rejected fit,
  overlap, or unshared span.

Left-click here places doors and selects rooms; right-click inserts and
removes vertices.

### Runtime view

The compiled geometry — the visual-validation payload:

- **Walls** — each `WallRuntime` as a line with endpoint markers at its
  runtime corners. Walls render **red when the buffer is newer than the
  last compile** (`bufferDirty` — the stale state) and white otherwise, so
  a stale runtime is obvious at a glance.
- **Doors** — markers coloured by live `DoorStatus`, sized to width.
- **Selected wall** — drawn last and thicker, so it reads as highlighted
  even where walls cross.

Left-click selects the nearest wall (the runtime analogue of picking a
room); door placement and room picking do not happen here, and the
Inspector shows the selected wall's endpoints, length, and the doors
sitting on it. Walls have no id domain — they are identified by position
in the compile output's ordered wall list — so the selection is dropped on
recompile unless the wall at that index kept identical endpoints.

## Observation view (agents + perception)

An observation view turns the editor into a small simulation *window*: place
a few transient **agents** into the compiled blueprint, run the real
perception system once, and *see* which agents detect which — as sight-lines
in the viewport plus a readable log — instead of inferring it from unit
tests. The design lives in
`docs/proposals/blueprint-editor-observations.md`. It is deliberately the
smallest step in that direction and remains a pure consumer of the public
core API (`barricade_core` was not modified): agents are **transient** (never
serialised — the file format is untouched), there is **no movement and no
playback**, and perception advances only on a manual **Step**.

### The simulation session

`SimSession` (`sim_session.hpp/cpp`, in `editor_lib`) is the runtime owner.
**Apply & compile** now rebuilds the blueprint from the buffer *and constructs
a fresh `WorldState`* — worlds are non-movable and their blueprints only
grow, so the session rebuilds rather than mutates. It replays the report's
rooms and doors into the world's blueprint in ascending id order (so the
re-issued `RoomId`s match `RebuildReport.roomIds`), compiles the environment,
adds the shared **Observer** character definition, subscribes the observation
collector to the new bus, installs the **knowledge subscriber**
(`installKnowledge`, SIM-014 — so each step's observations also become the
observing agents' durable beliefs), and re-applies transient placements.
`AppState` holds the session; the viewport, inspector and path tool read the
environment through it (`state.env()`), replacing the old standalone
`Environment`.

### Transient placements

A placement is a spec — `{ label, bufferRoom, position }` plus its spawned
character and a flag/error — stored as **session state, not document state**,
and re-applied after every rebuild. Each spawns via `spawnCharacter`, which
validates strictly-interior placement for free; a spec whose position no
longer lands inside its room (edited, or skipped as invalid) is **kept and
flagged**, never silently dropped, matching the editor's keep-and-flag rule.
Removing a room drops its agents and re-indexes the survivors exactly as
`EditBuffer::removeRoom` does. Agents are never written to the file; New/Open
reset them.

### Placement and stepping

The toolbar's **Place agent** toggle arms a click-to-place tool; **Step
perception** runs `updatePerception` and the bus `resolve()` for real (not a
re-implementation), collecting `ObservationMade` events through an
editor-side `ObservationCollector`. Both actions are gated on a **clean
compile** (`compiled && !bufferDirty`), so agents and observations always sit
against the environment being drawn; a generation counter labels each step.
Clicking an agent **selects** it (highlighting its range circle) in **any**
mode — selection is inspection, not mutation, so it is never gated; only
*placing* needs the toggle and a clean compile.

### Rendering

Agents draw as labelled dots in **both** views (world-space overlays); the
selected agent shows a translucent `kPerceptionRange` circle (the constant is
public, so the radius is honest), and each observation of the current step
draws a sight-line from observer to observed. A dockable **Perception** panel
lists the agents (select/delete), the selected agent's knowledge, and the
current step's observations. Only detections that *were* generated draw a
line — a blocked or out-of-range pair draws nothing, which is the point.

### Knowledge (selected agent)

The Perception panel's third section shows the selected agent's
`KnowledgeBase` — SIM-014's belief layer, read live through `findKnowledge`:
what the agent knows (per entity: label, last-known position and room, age,
confidence, and a staleness tag), the rooms it has ever known, and its
cumulative observation log (newest first, capped at eight entries for
readability). The session installs the real `installKnowledge` subscriber at
apply time, so the panel shows exactly what the system produces — the same
records the `[editor]` suite asserts — not an editor-side re-implementation.
Simulation time is frozen in the session (perception consumes none), so ages
read 0 s and entries stay fresh until the session grows a clock. Removing an
observed agent clears other agents' beliefs about it on the *next* step —
D1's event-driven invalidation, observable right in the panel.

## Usage

```
blueprint_editor                     # empty session
blueprint_editor --load FILE.json    # open a file
blueprint_editor --check FILE.json   # headless validation, exit 0/1
```

`--check` never touches the windowing stack — safe on headless CI and
under sanitizers. `--check` and `--load` are mutually exclusive; a missing
filename is an error, not a silent fallthrough.

### Panels

One window, five dockable panels (drag/float freely; the layout is applied
once and never reapplied): **Blueprint** (toolbar + room/door tree),
**Viewport** (DrawList rendering), **Inspector** (selection + errors),
**Perception** (agent list + observation log), **Status** (counts, dirty
flags, last message).

### Menu bar

**File** — **New** (confirm popup when there is unsaved work), **Open**
and **Save**, which present the platform's native file dialog (NFD)
filtered to `*.blueprint.json`. The dialog defaults to the current file's folder
(and file name for Save); opening over unsaved work keeps the
confirm-when-unsaved guard. The dialog runs outside the imgui frame —
it blocks in the platform's own modal loop. **View** — three checkable
items: **Grid** (draw the grid), **Snap to grid** (round dragged
vertices to the nearest grid line), and **Runtime view** (switch between
the two viewport views).

The grid spacing adapts to zoom: it is the smallest step from
`{0.1, 0.25, 0.5, 1, 2.5, 5, 10, 25, …}` whose on-screen size is at least
28 px, so the grid never turns into moiré, with a heavier major line every
fifth step. At the default zoom that is a 1 m grid. Snapping rounds each
axis independently to the nearest multiple of the current step.

### Viewport controls

| Input | Action |
| --- | --- |
| Left-drag a vertex dot | move it (ring re-validated live; snaps to grid when enabled) |
| Left-click a shared edge *(Definition)* | place a door — only where its exact span fits entirely within the wall, lies fully inside the stretch shared with another room, and overlaps no existing door (ghost preview while hovering; default width 1.0) |
| Left-click a room *(Definition)* | select it |
| Left-click near a wall *(Runtime)* | select the wall |
| Left-click an agent *(any view, any mode)* | select it (click again to deselect) — agents are always selectable, and this takes priority over the door/room/wall clicks |
| Left-click *(Place agent mode)* | place an agent in the room under the cursor — gated on a clean compile (clicking an existing agent selects it instead) |
| Right-click an edge | insert a vertex at the click point (doors on that edge rescale to preserve world position) |
| Right-click a vertex | remove it (doors on the two adjacent edges go with it; refused below 3 vertices) |
| Right-drag | pan |
| Wheel | zoom around the cursor |
| `F` | fit everything (suppressed while a text field has focus) |

Gestures are button-independent: a right-click during a vertex drag does
not cancel it, and a release that happens outside the Viewport panel ends
the gesture without firing click actions — a stranded drag mode would
otherwise leave a vertex following the mouse with no button held.

### Toolbar

**Add room** (5×5 square centred in view) · **Apply & compile** · **Fit** ·
**Place agent** (toggle the click-to-place tool) · **Step perception** (run
one perception step). Both observation actions are gated on a clean compile
(`compiled && !bufferDirty`). (New / Open / Save live in the File menu.)

The Inspector shows the current selection: per-room vertex count and name;
per-door edge/`t`/width plus Open/Close on the compiled environment
(recompiling resets every status to closed — the SIM-009 rule — and a stale
buffer adds a "Stale — Apply & compile" hint); and, for a wall selected in
the Runtime view, its read-only endpoints, length, and the doors sitting on
it.

## File format (`barricade.blueprint` v1)

By convention, blueprint files carry the `.blueprint.json` extension —
the editor's native file dialogs filter on it. The loader itself is
extension-agnostic (it validates the `format` field), so a file keeps
loading under any name; the dialogs' "All files" entry still reaches
other names.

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

Rules enforced by the loader (`editor_file.cpp`):

- `doors[].room` is a **0-based index into `rooms`** (authoring order),
  never a `RoomId`.
- Load is **all-or-nothing**: every rule violation in the file is
  collected (rooms and doors are checked across the whole document, not
  first-error-wins) and the load fails as one unit. When a door's room
  entry itself failed, that door's edge range-check is skipped — there is
  nothing sane to range-check against.
- Header: `format` must be exactly `barricade.blueprint`; `version` must
  be the integer `1` (read as `long long`, so values that wrap around to
  1 in 32 bits are rejected, not accepted).
- Vertices must be finite numbers; `t ∈ [0, 1]`; `width` positive and
  finite. Unknown fields are ignored (forward-compat: additive fields only
  within v1).
- Rings shorter than 3 vertices **load** but are flagged invalid by the
  buffer — a hand-edited file can describe a broken room, and the editor
  shows it rather than refusing to open.
- Doors are loaded verbatim (no shared-edge re-validation at load time):
  semantic validity is the rebuild's job, and a file may legitimately
  contain a door the rebuild will skip with a message.

Round-trip is lossless: save(load(x)) is byte-identical for any well-formed
x, including odd vertex counts and raw doors the rebuild would skip. Save
writes `dump(2)` plus a trailing newline; floats go out as doubles.

## Testing

- `tests/test_editor.cpp` (tag `[editor]`) — rebuild id issuance and skip
  behaviour, door runtime-index mapping, the one-directional buffer↔core
  acceptance invariant, the door **fit**, **overlap**, and **shared-span**
  placement rules (including cross-room-reference overlap and rejection of
  doors outside the shared stretch), file round-trip, per-rule
  invalid-file rejection, and geometry helpers (shared-edge detection,
  projection, vertex insert/remove door re-keying). Links `editor_lib`
  only — no imgui, no GL.
- `tests/test_sim_session.cpp` (tag `[editor]`) — the observation view's
  library logic: building a fresh world from a buffer, transient placements
  (spawn, re-index on room removal, recompile survival, keep-and-flag when a
  room becomes invalid or is skipped), and perception stepping against
  SIM-013's own geometry (same-room detection, the room and range gates,
  concave occlusion, determinism). Links `editor_lib` only — no imgui, no GL.
- `tests/test_editor_fixtures.cpp` (tag `[editor]`) — each fixture in
  `tests/fixtures/blueprints/` loaded, rebuilt, compiled, and asserted
  against the invariants that matter: wall counts after merging, T-junction
  cuts, door resolution onto the shared wall. A directory-coverage guard
  fails if a fixture is added without a test.
- `check_fixtures` CMake target — runs `blueprint_editor --check` over
  every `tests/fixtures/blueprints/*.json`; any non-zero exit fails the
  build. This is the CI regression net for the tool itself.

## Known v1 limits

Per the proposal's non-goals: no undo/redo, no connectivity editing or
display, no door/room deletion semantics beyond the buffer-side rebuild
rule, no simulation playback, no agent persistence (placed agents are
transient session state — the observation view is a step-only slice with no
movement), no multi-viewport, no importers beyond the editor's own JSON. The
imgui shell itself (input handling, docking behaviour) is deliberately
untested — the logic under it is where the invariants live.