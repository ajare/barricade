# Proposal — Blueprint Editor (imgui docking)

**Type:** Tooling · **Ticket:** [#69 — Blueprint editor](https://github.com/ajare/barricade/issues/69) (M1 — Core simulation)
**Status:** Implemented (issue #69) — see `docs/systems/blueprint-editor.md`
for what shipped. Open questions Q1–Q4 resolved with the recommended
defaults (GLFW+OpenGL3, vendored nlohmann/json, `BARRICADE_BUILD_TOOLS`
default OFF, tracked as issue #69 in milestone M1). Q5 (undo timing)
remains open; the recommendation is *immediately after v1*.
**Depends on:** SIM-008 (#8, room definitions) ✅, SIM-009 (#9, doors +
Blueprint/Environment split) ✅ · **Blocks:** nothing (tooling)

---

## 1. Purpose

A small desktop editor to **create and view Blueprints** — room and door
definitions — for two purposes:

1. **Authoring test data**: build blueprint fixture files that the test
   suite and future scenario work consume (the "for testing" half).
2. **Visual validation**: see what `compile()` actually produces — walls,
   merged shared boundaries, T-junction cuts, resolved door placements —
   instead of inferring it from unit tests (the "visually validate" half).

The editor is a *consumer* of the public API only. It must not require
changes to `barricade_core`, and nothing in the simulation may depend on
the editor.

## 2. Non-goals (v1)

- **No connectivity editing** (`connectRooms`/`exits`): the editor authors
  *definitions*; structural connectivity stays an API/system concern.
  (Follow-up candidate: read-only display of exits as debug text.)
- **No undo/redo** (v1 is destructive; the buffer is small enough to
  rebuild by hand). Follow-up candidate: snapshot-based undo, cheap once
  the buffer is the single source of truth.
- **No door/room deletion semantics**: `Blueprint` only grows by design;
  the editor models deletion by rebuilding a fresh `Blueprint` from its
  own edit buffer minus the removed entry (see §4.2). The shipped API is
  unchanged.
- **No simulation playback, pathfinding, or runtime state**: the editor
  shows the *compiled* environment as far as SIM-009 defines it (walls,
  rooms, doors + status).
- **No multi-viewport / multi-window**: one OS window, docked panels
  inside it (that is what the docking branch gives us; multi-viewport is
  orthogonal and off).
- **No importers/exporters** beyond the editor's own JSON format.

## 3. Dependencies and vendoring

Follow the existing vendoring conventions (`third_party/entt/VERSION` +
`MANIFEST.sha256`, nothing fetched at build time):

| Dependency | Version | Why | How |
| --- | --- | --- | --- |
| dear imgui | `docking` branch, pinned commit | Docking panels (the requested feature). Docking is a *branch*, not a flag on master — the sources must come from `docking`. | Vendored: `imgui/*.cpp/h` + `backends/imgui_impl_glfw.*` + `backends/imgui_impl_opengl3.*` from the pinned commit, `VERSION` + `MANIFEST.sha256`. |
| GLFW + OpenGL 3 | system packages (`libglfw3-dev`, `libgl1-mesa-dev` on Linux) | Window + GL context; imgui's recommended minimal backend pair. Cross-platform (Win/macOS work the same). | System dep, **not** vendored — tooling only, and the repo already tolerates system toolchain deps. |
| nlohmann/json | v3.11.3, single header | Blueprint file format (§6). Single header, MIT, no build integration needed. | Vendored like catch2: `third_party/nlohmann/json.hpp` + `VERSION` + `MANIFEST.sha256`. |

**Open question Q1**: SDL2+OpenGL3 instead of GLFW+OpenGL3? GLFW has
fewer moving parts for a single-window tool; SDL2 wins only if the game
itself later standardises on SDL. **Recommendation: GLFW.**

**Open question Q2**: hand-rolled minimal parser instead of vendoring
nlohmann/json? The format is small, but a hand-rolled JSON parser is a
classic bug farm and the format will grow. **Recommendation: vendor
nlohmann/json.**

## 4. Architecture

### 4.1 Layout

```
tools/blueprint_editor/
  CMakeLists.txt
  include/barricade_editor/
    editor_buffer.hpp     # the edit buffer (plain data, no imgui)
    editor_file.hpp       # JSON load/save + validation report
    rebuild.hpp           # buffer -> Blueprint + Environment
  src/
    editor_buffer.cpp
    editor_file.cpp
    rebuild.cpp
    main.cpp              # platform entry, arg parsing, --check
    app.hpp / app.cpp     # imgui app shell: panels, viewport, input
    viewport.cpp          # DrawList rendering of walls/rooms/doors
  tests/                  # (see §8 — tests live in the main tests/ dir)
```

Two layers, strictly separated:

- **`editor_lib`** (static lib: buffer + file format + rebuild): **no
  imgui, no GL, no window**. Pure logic over `barricade_core` types.
  This is what makes the tool testable (§8).
- **The app** (imgui + GLFW + GL): a thin shell that renders the buffer
  and forwards input. All geometry math it needs (projection of a click
  onto an edge, shared-edge detection for ghost doors) lives in
  `editor_lib`, not in the shell.

### 4.2 The edit buffer and the rebuild rule

The editor keeps its own **edit buffer**: a vector of room entries
(`name` + vertex ring as plain `Vec2`s) and door entries (room *index*,
`edgeIndex`, `t`, `width`) — the same shape as the file format (§6).

Applying changes to the simulation means: **build a fresh `Blueprint`
from the buffer** (rooms in order → collect issued ids → doors mapped
through the index table), then `Environment::compile`. This respects two
SIM-009 properties without weakening them:

- `Blueprint` has no removal API — the editor models "deletion" as
  rebuild-without-entry; the buffer is the truth, the blueprint is a
  derived, disposable view.
- Door entries reference rooms by **buffer index**, never by raw
  `RoomId`: ids are issued per-blueprint and re-minted on every rebuild,
  so persisting or caching them across rebuilds would be a bug. (Same
  reason the file format stores indices — §6.)

The buffer is also what `tryCreate` validates against, live: an invalid
ring is kept in the buffer (so the author can fix it) but marked
invalid, and rebuild skips/flags it.

### 4.3 Build gating

New option in the root `CMakeLists.txt`:

```cmake
option(BARRICADE_BUILD_TOOLS "Build desktop tooling (blueprint editor)" OFF)
```

Default **OFF**: `barricade_core` stays platform-independent and headless
builds (CI, sanitizers) never touch imgui/GLFW/GL. When ON, the tool
target builds against `barricade_core` + vendored imgui/json + system
GLFW/GL. **Open question Q3**: default ON on Linux where deps are
present? Not recommended — an explicit opt-in keeps the core build
hermetic.

## 5. UI layout and interaction (v1)

One window, three dockable panels (the docking branch's whole point —
the user can rearrange/float them; layout is not hard-coded):

```
┌────────────┬──────────────────────────────┬────────────┐
│ Blueprint  │  Viewport (DrawList)         │ Inspector  │
│ tree       │  walls / rooms / doors       │ selected   │
│ + buttons  │  grid, pan/zoom/fit          │ room/door  │
│            │                              │ + errors   │
├────────────┴──────────────────────────────┴────────────┤
│ Status bar: room/wall/door counts, last validation msg │
└────────────────────────────────────────────────────────┘
```

**Viewport rendering** — plain `ImDrawList` primitives, no meshes:

- walls: bright lines (from `Environment::walls()` after compile);
- room interiors: faint fill + outline, vertices as draggable dots;
- doors: markers on their resolved wall, coloured by status
  (`kClosed` amber, `kOpen` green, other statuses grey);
- invalid rings: red outline + the `tryCreate`/`addDoor` error message in
  the status bar;
- grid + world-coordinate readout under the cursor; wheel = zoom,
  right-drag = pan, `F` = fit all.

**Room authoring:**

- *Add room* button → new entry with a 5×5 square centred in view;
- drag vertices; right-click an edge → insert vertex at the clicked
  point; right-click a vertex → remove (ring re-validated immediately);
- every mutation runs `RoomDefinition::tryCreate`; failures are shown,
  not hidden (see §4.2 buffer rule).

**Door authoring:**

- hover a *shared* edge → ghost door marker at the hovered position
  (shared-edge detection via `editor_lib`, same interval logic as
  `Blueprint::addDoor` — the ghost is a preview, `addDoor` remains the
  authority);
- click → door entry at the projected `t` (clamped to `[0, 1]`), default
  width 1.0; inspector exposes width and a note that `t`/edge are the
  door's identity;
- *open/close* buttons operate on the compiled `Environment`
  (`openDoor`/`closeDoor`) so status colours are live; recompiling resets
  statuses (SIM-009 rule) — the status bar says so.

**Toolbar:** New · Load · Save · **Apply & compile** (rebuild + compile,
per §4.2) · Fit.

Deliberately absent in v1: undo, copy/paste, vertex snap beyond grid
rounding, door width visualisation beyond a marker, connectivity display.

## 6. File format

JSON (nlohmann), versioned, human-editable (it is test data):

```json
{
  "format": "barricade.blueprint",
  "version": 1,
  "rooms": [
    { "name": "room-a", "vertices": [[0, 0], [10, 0], [10, 10], [0, 10]] },
    { "name": "room-b", "vertices": [[10, 0], [20, 0], [20, 10], [10, 10]] }
  ],
  "doors": [
    { "room": 0, "edge": 1, "t": 0.5, "width": 1.0 }
  ]
}
```

Rules:

- `doors[].room` is a **0-based index into `rooms`** (authoring order),
  never a `RoomId` — ids are re-issued per blueprint (§4.2). Unknown
  index, out-of-range edge, `t ∉ [0,1]`, non-positive width → load
  failure with the offending entry reported.
- Load order is deterministic: rooms are added in file order (ids 1..n),
  doors in file order — so a file loads to an identical `Blueprint`
  every time, which the determinism guarantee of `compile()` then makes
  observable.
- `version` is checked on load; unknown major version → refuse with a
  message (forward-compat policy: additive fields only within v1).
- Round-trip is lossless: save(load(x)) ≡ x, and
  rebuild(load(x)) compiles identically across runs.

## 7. CLI

```
blueprint_editor                     # empty session
blueprint_editor --load FILE.json    # open a file
blueprint_editor --check FILE.json   # headless: load → rebuild → compile
                                     # → exit 0/1 with a report; no window,
                                     # no GL context created (CI-usable)
```

`--check` exits before any windowing code runs, so it works on headless
CI and under sanitizers.

## 8. Testing story ("for testing")

Three layers, cheapest first:

1. **Unit tests for `editor_lib`** (Catch2, in the existing
   `tests/` tree, tag `[editor]`): buffer→blueprint rebuild (index
   mapping, id issuance order), file round-trip, invalid-file rejection
   per rule, rebuild-skips-invalid behavior. No imgui, no GL — runs
   everywhere the rest of the suite runs.
2. **Fixture tests**: `tests/fixtures/blueprints/*.json` — each fixture
   compiled through `editor_lib` + `Environment::compile`, asserting the
   invariants that matter for visual validation (wall counts after
   merging, door resolution, T-junction cuts). Fixtures are *also* what
   authors produce in the editor, so the format is exercised by real
   usage, not just by hand-written test strings.
3. **`--check` mode** as the smoke test: CI runs it over every fixture
   (exit code = pass/fail), giving the tool itself a regression net
   without a display.

What is *not* tested in v1: the imgui shell (input handling, docking
layout). It is a thin renderer over `editor_lib`; if it ever grows real
logic, that logic moves down into the library first.

## 9. Phased plan

| Phase | Content | Est. |
| --- | --- | --- |
| P1 | Vendor imgui (docking, pinned) + json; GLFW window with imgui demo; `BARRICADE_BUILD_TOOLS` gate; verify docking works | 0.5 d |
| P2 | `editor_lib`: buffer, rebuild, file format + unit tests (§8.1) | 1 d |
| P3 | Viewport rendering + room authoring (add/drag/insert/remove vertices, live validation) | 1–1.5 d |
| P4 | Door authoring (ghost preview, click-place, width, status toggles) + compile loop | 0.5–1 d |
| P5 | Save/load + `--check` + fixture tests (§8.2–3) | 0.5 d |
| P6 | Docs: `docs/systems/blueprint-editor.md` (usage + format reference); CONTEXT.md note if warranted | 0.5 h |

Total ≈ 4–5 focused days. P1–P2 are independently shippable: after P2
the format and rebuild logic exist and are tested even if the UI lags.

## 10. Open questions

- **Q1** Backend: GLFW+OpenGL3 (recommended) vs SDL2+OpenGL3?
  → **Resolved: GLFW+OpenGL3.**
- **Q2** JSON: vendor nlohmann/json (recommended) vs hand-rolled parser?
  → **Resolved: vendor nlohmann/json v3.11.3.**
- **Q3** `BARRICADE_BUILD_TOOLS` default OFF (recommended) vs auto-on
  when deps found? → **Resolved: default OFF, explicit opt-in.**
- **Q4** Track this as a GitHub issue (tooling label) or keep it
  proposal-only until implementation starts?
  → **Resolved: published as [#69](https://github.com/ajare/barricade/issues/69),
  milestone M1 — Core simulation.**
- **Q5** Undo in v1 or immediately after (snapshot-based, §2)?
  → **Open; recommendation: immediately after v1.**