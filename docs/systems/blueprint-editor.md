# Blueprint editor

Issue #69 (M1 — tooling) ships a small desktop editor for authoring and
inspecting **Blueprints** — room and door definitions — and for visually
validating what `Environment::compile()` produces. The viewport has two
views: a **Definition** view for authoring (rooms, doors, vertices) and a
**Runtime** view for inspecting the compiled geometry (walls, door
statuses). A **simulation view** places transient agents into the compiled
blueprint, orders them around the map, and steps canonical turns to watch the
simulation run — whole, or **phase by phase** through the scheduler's
lifecycle (the **Turn** view below). The design rationale
lives in `docs/proposals/blueprint-editor.md`,
`docs/proposals/blueprint-editor-observations.md` and
`docs/proposals/blueprint-editor-turns-and-orders.md`; this doc describes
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
| nativefiledialog-extended | Vendored | v1.4.1 at `third_party/nfd/` + `VERSION` + `MANIFEST.sha256`. Native open/save dialogs behind File > Open Blueprint / Save Blueprint / Open Scenario / Save Scenario; consumed via `add_subdirectory` with nfd's own tests and install targets off. |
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
    sim_session.hpp       SimSession — WorldState owner, placements, turns, orders
    map_render.hpp        shared map-draw helper (SIM-097: Viewport + play pane)
    app.hpp               AppState + runApp (GUI shell)
  src/
    editor_buffer.cpp  editor_geometry.cpp  editor_file.cpp  rebuild.cpp
    sim_session.cpp
    app.cpp  viewport.cpp  map_render.cpp  main.cpp  (imgui/GLFW shell + CLI)
```

The split that matters: **`editor_lib`** (buffer, geometry, file, rebuild,
sim session) contains no imgui or GL includes and is what the test suite
links against; the **shell** (`app.cpp`, `viewport.cpp`, `map_render.cpp`,
`main.cpp`) is the untested imgui layer. Tests therefore exercise every
rule that matters without a display.

The map rendering itself — rooms, walls, doors, agents — lives in
**`map_render.cpp`** (SIM-097), a shell-side shared helper: the Viewport
and the play-window map pane (SIM-099) call one renderer instead of
growing two. It is parameterised by a camera, the pane's screen frame and
a `MapDrawParams` description of what to draw, and it changes no state —
each caller keeps its own camera, interaction and selection. It ships as
the map's two draw layers (`drawMapGeometry`, then `drawMapAgents`) so a
caller can interleave its own overlays between them — the Viewport does
exactly that (path-tool overlay, ghost door, perception circles, plan
overlay); a pane with no overlays calls the two back to back.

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

## Simulation view (agents + turns + orders + decisions)

The simulation view turns the editor into a small simulation *window*: place
a few transient **agents** into the compiled blueprint, **order them around
the map**, **step canonical turns**, and *see* the result — agents walking
routes through doors, sight-lines tracking them, knowledge aging, and
rejected orders landing in a readable log — instead of inferring it from unit
tests. The **Decision view** extends it into the M2 decision layer: what the
agents *want* (their objective holdings) and *how they come to decide* (the
generation → scoring → selection chain, stage by stage, plus the GOAP
planner). The design lives in
`docs/proposals/blueprint-editor-observations.md` (the original observation
view),
`docs/proposals/blueprint-editor-turns-and-orders.md` (turns + orders), and
`docs/proposals/blueprint-editor-decision-view.md` (the decision view). It
remains a pure consumer of the public core API (`barricade_core` was not
modified): agents, orders, turns, objectives and decisions are **transient**
session state (never serialised — the file format is untouched), there is
**no auto-play**, and the world advances only on a manual **Step turn** —
each Step turn runs the full canonical pipeline, the decision loop
included: `SimSession`'s apply installs the full world-level recipe
(`installKnowledge`, `installActionExecutor`, `installDecisionLoop`,
`installFearProducers`) and `installSimulationSystems`, so SIM-028's loop —
systems *and* discard handlers — is fully adopted (SIM-028 D12; the handler
install was added during SIM-028's bug hunt — without it the loop's
terminated objectives would orphan their plans for the applied world's
lifetime).

### The simulation session

`SimSession` (`sim_session.hpp/cpp`, in `editor_lib`) is the runtime owner.
**Apply & compile** now rebuilds the blueprint from the buffer *and constructs
a fresh `WorldState`* — worlds are non-movable and their blueprints only
grow, so the session rebuilds rather than mutates. It replays the report's
rooms and doors into the world's blueprint in ascending id order (so the
re-issued `RoomId`s match `RebuildReport.roomIds`), compiles the environment,
adds the shared **Observer** character definition, registers the **authored
character definitions** (SIM-074 — session state; see below), subscribes the
observation collector *and* the turn event collector to the new bus, installs
the world-
level recipe — the **knowledge subscriber** (`installKnowledge`, SIM-014 —
so each turn's observations also become the observing agents' durable
beliefs), the **action executor's stamps** (`installActionExecutor`,
SIM-027), the **decision loop's discard handlers** (`installDecisionLoop`,
SIM-028) and the **fear producer** (`installFearProducers`, SIM-107 — the
detection→fear feed, so editor runs and scenario runs agree by
construction) — builds a fresh **`Scheduler`** with the canonical systems
installed
(`installSimulationSystems`, SIM-016 — the session adopts the documented
setup recipe), and re-applies transient placements. A re-compile is a fresh
run: every agent is back at its spec position, idle, with the counters
reset. `AppState` holds the session; the viewport, inspector and path tool
read the environment through it (`state.env()`), replacing the old standalone
`Environment`.

### Transient placements

A placement is a spec — `{ label, bufferRoom, position, definition, seed }`
plus its spawned character and a flag/error — stored as **session state, not
document state**, and re-applied after every rebuild. `definition` is the
index of an **authored character definition** (below) or the sentinel for the
shared Observer; `seed` is the placement's **starting runtime state** (also
below); each spawns via `spawnCharacter`, which validates
strictly-interior placement for free; a spec whose position no longer lands
inside its room (edited, or skipped as invalid) is **kept and flagged**,
never silently dropped, matching the editor's keep-and-flag rule. The spec is
the **spawn definition**: turns move the *live* character away from it, and
the viewport draws — and picks — the live position while the Inspector
readout shows both. Removing a room drops its agents and re-indexes the
survivors exactly as `EditBuffer::removeRoom` does. Agents are never written
to the file; New/Open reset them.

### Authored character definitions (SIM-074)

The **Characters** panel authors character definitions — name, seven
attributes (0–100), four personality traits (−100…+100) — as **session state,
never serialised** (the blueprint v1 format is rooms + doors only). The
library owns the list (`SimSession::addCharacterDefinition` /
`updateCharacterDefinition` / `removeCharacterDefinition`): validation is
validate-once (`AttributeSet`/`PersonalityDefinition`'s posture — an empty
name or one out-of-range value rejects the whole definition, never clamped),
and placements reference definitions by **session index**, never by the
world's `AgentDefinitionId`. At **Apply & compile** every live definition is
registered into the fresh world's catalog in session order (deterministic
ids; the Observer stays first), and every placement re-spawns from its
(possibly edited) definition — the spec holds the index, not a copy, so
edits land on the next compile. Deletion **refuses while in use** (remove or
re-place the agents first) and tombstones the slot otherwise — indices never
shift, so placement references stay valid. A definition added after the last
compile is not in the current world yet: placing from it fails honestly
until the next Apply & compile. The shared **Observer** definition remains
the fallback — a placement without an authored definition (the pre-SIM-074
call shape, and the Place-agent tool's choice when nothing is selected)
spawns from it, bit-identically. The Perception panel's agent list shows
each agent's definition name beside its label.

### Authored threat definitions and threats across the editor (SIM-106)

Threats are the second agent kind, and the editor supports them end to
end: authorable, placeable, runnable and visible. The session layer owns
the threat pool with the same lifecycle as characters —
`SimSession::addThreatDefinition` / `updateThreatDefinition` /
`removeThreatDefinition` (validate-once, refuse-while-in-use with use
counts, tombstoned slots so indices never shift) — and a threat
definition carries the engine's threat shape: name, the seven attributes,
five capabilities (can attack / hide / retreat / search / guard), the
senses (vision + range, hearing + range), eight objective priority scales
(one per objective type — the *avoid area* slot is never authored or
exported; the format refuses it by name), and the attack (damage,
accuracy). There is **no shared fallback definition**: a threat placement
without a threat definition refuses honestly, because threats have no
Observer equivalent.

**Authoring.** The **Characters + Threats** panel carries a **Threat
definitions** section below the character list: selection + draft sync
(the owner-stamp discipline), the full editor (name, attributes, the five
capability checkboxes, senses with ranges, the eight priority scales,
damage and accuracy), write-through via `updateThreatDefinition` with an
honest refusal message, and delete disabled while in use. The toolbar's
**Place agent** tool grew a kind picker (**Agent** / **Threat**): in threat
mode the click places from the selected threat definition (refusing with
"select a threat definition first" when none is selected), labelled
`threat-N`. The Characters panel's list rows and the Perception panel's
Agents list tag threats; the Inspector's header reads "Threat N".

**Reads are kind-honest.** Threats carry no `PsychologyState` and hold no
relationships, and the diagnostics store is character-keyed until SIM-066
— every such surface says so instead of dressing up a zero: the seed
editor has no fear slider ("Fear: n/a (threats have no psychology)"),
`seedState` refuses non-zero fear on threats, the relationship holder
message reads "(threats do not hold relationships - characters only;
...)", the relationship *target* picker is widened to spawned agents of
both kinds, the State panel's psychology/authored nodes branch on kind,
the why-log reads "(threats record no diagnostics - the store is
character-keyed until SIM-066)", and the decision probe's context line
reads "fear n/a (threat) · health … · fatigue …" (the resolver's own
fail-safe: the absent fear axis reads 0). Condition, knowledge, movement
and the AgentState all work for threats — they are agents.

**Runs.** Threat placements spec like any placement (the default "stay"
objective rides the spec, spec-only until the re-apply issues it); the
Objectives panel authors threat objectives through the same form; the
Decision panel's pipeline (Collect / Score / Select / Commit, generation,
the planner) runs through the threat's own token — generation is the
world-scoped threat generator the session installs. The turn log formats
the M4 events: `ThreatDetected` ("X detected Y"), `AttackResolved`
(hit/miss + damage), `SearchResolved` (found / missed / no concealed
contender).

**The play window.** Threat cards carry a "[threat]" tag, skip the "needs
objective" badge, and their issue form is read-only ("threat - autonomous;
objectives come from its definition and generation") — the Q3-A ruling:
threat cards take no issued objectives. The follow picker, the decision
follow target and the play card's follow target all accept threats (tagged
"(threat)"). The map pane draws threat diamonds through the shared
map-draw helper, and the action log formats the M4 events.

**Scenario round-trip.** Threat definitions and instances ride the
scenario format's threats slot (SIM-105): the editor's scenario authoring
loads and exports them, the Scenario panel's **Threat types** node renders
the document's threats, and the instances node tags threat instances with
health/fatigue seeds only. A threat instance without authored objectives
omits the `objectives` key (the format refuses an empty array). The format
still requires at least one character even in a threat-bearing scenario —
the loader's floor and the exporter mirror it. The assertion authoring UI
offers threat instances (tagged "(threat)"); one refusal is honest by
design: a `noPlan` assertion against a threat is refused by the session —
the diagnostics are character-keyed until SIM-066 — and the status bar
carries the refusal.

### Starting runtime state (SIM-075)

Each placement carries an authored **starting runtime state** — fear,
health, fatigue (0–100 each) — per instance, exactly as the scenario format
carries it (`state: {fear, health, fatigue}`): condition is deliberately
*not* definition-side content, so the seed lives on the placement spec
(`AgentPlacement::seed`), not on the character definition. The defaults are
the fresh-spawn values (untroubled fear 0; uninjured, fresh condition —
health 100, fatigue 0), so a seed equal to them applies no delta. Seeding
goes through the **controlled write paths only** — (target − current)
deltas via `applyPsychologyDelta` / `applyConditionDelta`, the scenario
runner's pattern — never a direct component write; `PsychologyChanged` /
`PhysicalConditionChanged` ride the bus as designed (the turn log shows
them — SIM-077). `SimSession::seedState(index,
seed)` requires a spawned **and live** placement: it stores the seed on the
spec and applies it live. An unspawned placement (a broken room or position
— kept and flagged) refuses the seed without world contact, spec untouched
— the liveness check is the registry's, not the token sentinel's, so a
placement whose entity was destroyed externally refuses too; the fail-safe
convention — rejection leaves the instance exactly as it was. Fix the room,
recompile, then seed. Values outside 0–100 reject the whole
seed, never clamped (validate-once, the definition-side posture).
**Every recompile re-seeds**: agents return to their seed values like they
return to their spec positions — the fresh-run model, kept honest. The
Agents section of the Perception panel shows **seed vs. live** for the
selected agent (the spec-vs-live pattern the positions established,
extended) — read-only; the seed editor is the Inspector's **Seed**
subtree, three bounded sliders (disabled for `[not placed]` agents — a
seed needs a placed agent). Sliders **commit on release**: the drag moves
the draft alone, and `seedState` fires once when the drag ends — one
gesture, one seed write, one `PsychologyChanged` / `PhysicalConditionChanged`
per axis that moved (the turn log shows exactly that, not the drag's
intermediate values; SIM-077's events made the difference visible). Fear
decays from the next turn (the recovery tick runs inside `stepTurn`).

### Authored relationships (SIM-076)

The Inspector's **Relationships** subtree authors **directed
relationships** between placed agents — the five dimensions (friendship,
trust, loyalty, hostility, dependency), 0–100 each, **asymmetric by
construction**: A→B need not equal B→A, because each direction is the
holder's own `RelationshipMap` entry and the write path never touches the
target's. Pairs are **session state, never serialised**: the library owns a
list of pair specs (`{ fromPlacement, toPlacement, dimension, value }`, one
spec per triple — `SimSession::setRelationship` upserts), applied through
the relationship module's **single write path only** — (target − current)
deltas via `applyRelationshipDelta`, clamped, announced by
`RelationshipChanged` only when a value moves, never a direct map write.
Authoring requires **both** endpoints spawned **and live** — SIM-075's
strict contract, extended to pairs: an unspawned (or dead) endpoint refuses
without world contact, spec untouched (fix the room, recompile, then
author; the liveness check is the registry's, not the token sentinel's, so
an external destroy can never turn a write into "stored, apply silently
failed"); self-pairs and the
sentinel dimension are rejected before storing, so the spec list never holds
an entry that could never apply. Values outside 0–100 reject the whole
write, never clamped (validate-once). `SimSession::relationshipValue` is
the read-back helper over `findRelationship`: **absence is neutral** (the
lazy-entry rule — an absent pair answers `nullopt`, never a stored zero
dressed up as data), and the target's liveness re-check keeps it honest if
an agent is removed. Placement indices re-index exactly like the placements
themselves — pairs touching a removed placement drop, later indices
decrement (`removeAgent` / `onRoomRemoved` mirror the rule) — and the
survivor's live map is cleaned by the `installRelationships` subscriber at
the next resolve (the D1 eventual-consistency the knowledge view shows).
**Every recompile re-applies** the pairs, like seeds — the fresh-run model,
kept honest; specs whose endpoint is unspawned skip and resume once it
spawns again. The Perception panel's **Relationships (selected agent)**
section is the read-only readback: the selection's authored pairs with
their **live** read-back values — an unmaterialised pair reads *(unset)*
(absence is neutral), and an unspawned endpoint shows the spec's value
marked *(unplaced)*, so a non-zero author never reads as lost. Authoring
happens in the Inspector's **Relationships** subtree — a target picker plus
five bounded sliders and an explicit **Apply** — the draft syncs from the
specs on selection/target change and snaps back honestly on any rejection. Relationships ship with no producers yet
(SIM-049/050's billing), so seeding is the only way they move — and the
SIM-036/037 `relationshipAffinityPull` consumes them from here.

### M3 state reads and turn-log events (SIM-077)

The M3 dynamics already ran in the editor — the turn walk executes
`updateFear` and `updateGroupFear` every turn — but nothing read the
results. SIM-077 builds the read surface and wires the events in, as the
foundation the State panel (SIM-078), the viewport rendering (SIM-079) and
the range fix (SIM-080) read through. `SimSession` gains four **copy-value
read helpers** keyed by placement index (the `generatedCandidates` copy
pattern — the shell may hold results across frames safely), all fail-safe
(no world, out-of-range index, unspawned placement or registry-dead
character answers `nullopt` / the empty vector — never a crash, never a
dressed-up guess): `agentPsychology` (the fear value + its `[0, 1]`
fraction, over `findPsychologyState` / `fearFraction`), `agentCondition`
(health + fatigue, over `findPhysicalCondition`), `agentRelationships`
(one entry per **other spawned placement**, in placement order — a
materialised pair answers its stored values, an absent pair answers
neutral, the all-zero fill of the lazy-entry rule, so the vector never
misses a placed target; unspawned targets answer no entry) and
`agentAuthoredProperties` (attributes + personality resolved through the
public definition chain — `CharacterState::definition` →
`AgentCatalog::get<CharacterDefinition>`; an Observer agent answers the
neutral properties until SIM-074 authors a definition and the agent
re-spawns from it). The editor stays a **pure consumer** of the public core
API: every surface above is already public, and no `barricade_core`
surface changes. `TurnEventCollector::subscribe` adds the three M3 event
types (`PsychologyChanged`, `PhysicalConditionChanged`,
`RelationshipChanged`), payloads stored by value like the rest of the
catalogue, and the shell formats the log entries with its own name tables
(dimension names, `before -> after` deltas — fail-closed switches with
explicit sentinel cases; the core keeps no name tables). The turn log now
tells what moved: fear recovery and group spread, condition deltas and
relationship movement — cause-agnostic by design (the payload says what
moved, not why; the producer knows, and the diagnostics read the stream).

### State panel (SIM-078)

The face of the feature: a dockable **State** panel — a tab with the
Perception/Decision/Turn group — showing the selected agent's M3 state live,
so the dynamics SIM-077 makes readable are readable by eye. Four readout
sections, all queried **per frame** through SIM-077's helpers (never cached),
so every readout traces to a public query and none is re-derived in the
shell: **Psychology** (the fear value + its fraction), **Condition**
(health/fatigue with the action gates marked in place — the public
`kMinHealthForAction` / `kMaxFatigueForAction` constants read from their
source, never re-typed; a violated gate marks its line in red),
**Relationships** (the five dimensions toward each other placed agent, by
label — an absent pair reads neutral, the lazy-entry rule made visible) and
**Authored** (the seven attributes and four traits of the definition the
agent was placed from; an Observer answers the neutral properties until a
definition is authored and the agent re-spawns from it). The no-selection
and no-world states are **facts, not errors** ("no agent selected" / "not
compiled", the holdings-panel precedent), and selection is never gated: the
panel is inspection, not mutation, and reads fail safe against a stale
buffer like the rest of the simulation view. Its rendered strings stay
ASCII plus the middle dot — the embedded font covers ASCII + Latin-1 only,
so a glyph outside that range would render as the fallback character.

### Placement, turns and orders

The toolbar's **Place agent** toggle arms a click-to-place tool; **Step
turn** runs one **canonical turn** (SIM-016): `Scheduler::step()` over the
session's scheduler — movement, perception and the knowledge prune in the
canonical order, then event resolution. Simulation time advances by one
scheduler step per turn, so movement budgets, belief ages and staleness all
behave as in the core simulation. Placing and stepping are gated on a
**clean compile** (`compiled && !bufferDirty`), so agents and observations
always sit against the environment being drawn. The time-less
`stepPerception` probe remains in the library (perception without advancing
the clock) but the UI offers one time model: the turn. Clicking an agent
**selects** it (highlighting its range and group-fear circles) in **any**
mode — selection is inspection, not mutation, so it is never gated; only
*placing* and *stepping* need a clean compile.

### Rendering

Agents draw as labelled dots in **both** views (world-space overlays), at
their **live** positions — turns move the dots through doors and rooms.
**Threats draw as violet diamonds, characters as circles (SIM-106)** — the
shared map-draw helper's kind branch, so the editor viewport and the play
window's map pane read the same way. A spawned *character's* dot **tints
with its fear fraction** (SIM-079): calm is
the dot's existing green, rising through amber to alarm — queried per
frame through SIM-077's `agentPsychology` helper, never re-derived, so
fear 0 renders the dot exactly as today. (Threats carry no psychology:
their diamond carries no tint.) The selected dot stays white
(the selection cue outranks the tint; the State panel reads the selected
agent's fear exactly) and a flagged agent stays red — it has no live state
to tint from. A **hidden** agent (SIM-045's `ConcealmentState`, either
kind) carries a thin outer ring — the detection gate's own state, visible
at a glance. The selected agent shows a translucent perception circle
centred on its live position — its **effective range against a
neutral-stealth target** (SIM-080: the session helper
`agentEffectivePerceptionRange` over `effectivePerceptionRange`, the
detection gate's own calculation — at awareness 50 `kPerceptionRange`
bit-exactly, so neutral agents render exactly as before, and an authored
awareness 100 widens the circle to the range the gate actually applies),
**plus the group-fear influence radius `kGroupInfluenceRadiusMetres`
(SIM-079) — the same circle pattern in a fear-family hue distinct from the
perception green, the plan magenta and the path cyan — so the group-fear
story (SIM-034) reads spatially: the distance half of `updateGroupFear`'s
influence rule, the same-room half not drawn** (the circle is the footprint
of the rule, shown whether or not the selected agent currently carries
fear). A selected **threat** shows its definition's **vision-range circle
in the threat's violet** instead (SIM-106) — no group-fear circle (threats
carry no fear to influence), and no hearing circle (the detection gate
reads vision, so a hearing range has no spatial rule yet). Each observation
of the latest turn draws a sight-line from
observer to observed — threats are observation endpoints like any other
agent (SIM-106), so the detection story draws through the same map.
A dockable **Perception** panel lists the agents (select, with a
spec-vs-live and movement-status readout; the per-agent editing — name,
character, seed, relationships — and **Delete selected agent** live in the
Inspector), its knowledge, the latest turn's
observations, and the latest turn's **turn log** — arrivals, interruptions,
room entries, the objective lifecycle (starts,
suspends, resumes, completions, abandons, decision records) and the M3
state deltas (psychology, condition, relationship — `before -> after`,
SIM-077), formatted from
the typed payloads the `TurnEventCollector` stores by value; the panel
shows the sixteen most recent entries for readability — honest tail
truncation with an "... N earlier event(s)" counter when a turn held more.
The log carries its own reference — a grey legend stating the line grammar
(what produces a fear line and in what turn order): the events are
cause-agnostic by design, so the reasons live *with the log*, never
guessed into the payloads. Only detections that *were* generated draw
a line — a blocked or out-of-range pair draws nothing, which is the point.

### Knowledge (selected agent)

The Perception panel's knowledge section shows the selected agent's
`KnowledgeBase` — SIM-014's belief layer, read live through `findKnowledge`:
what the agent knows (per entity: label, last-known position and room, age,
confidence, and a staleness tag), the rooms it has ever known, and its
cumulative observation log (newest first, capped at eight entries for
readability). The session installs the real `installKnowledge` subscriber at
apply time, so the panel shows exactly what the system produces — the same
records the `[editor]` suite asserts — not an editor-side re-implementation.
Turns advance simulation time, so ages and staleness are the honest ones — a
belief ages exactly as fast as the sim. Removing an observed agent clears
other agents' beliefs about it on the *next* turn — D1's event-driven
invalidation, observable right in the panel.

### Decision view (SIM-017→025)

The dockable **Decision** panel (tabbed with Perception) answers two
questions about the selected agent: **which objectives it holds**, and **how
it comes to decide**. All of it is the shipped M2 chain — and since SIM-028
the session's Step turns run it automatically (the decision loop is
adopted via `installSimulationSystems`); the panel stays a read-only view
of what the pipeline decided, and the editor itself never issues or
overrides a decision.

The panel is gated on the turn walk: it stays hidden until the walk reaches
phase 4's **Objectives** system (`generatePersonalObjectives`). Before that
`resolveObservations` has not run, so no agent holds a fresh belief and the
pipeline could only ever come back empty; the gate keeps the probe out of
the way until it can do something. Starting a new turn's walk hides it again
until that walk reaches Objectives in turn.

- **Objectives** — the agent's live holdings (the `ObjectiveSet`): per entry,
  slot, type, id, priority, status, source and target, queried per frame
  through the session's `holdings` (the pointer is valid only until holdings
  change — never cached).
- **Objective config** — the type combo (all six objective types — the five
  executable scenario kinds, `hide` having joined with SIM-108, plus *avoid
  area*) with per-type target controls (room picker, agent picker, point,
  area + radius; *stay* and *hide* carry none — a hide objective's target
  renders as "conceal" in the target-summary readout) and the priority; one
  configuration shared by the Issue button, so the controls cannot diverge
  from what it acts on. **Plan** lives here too — it
  runs `GOAPPlanner` for *this* configured objective (a pure query, writes
  nothing, fires nothing) under the agent's own search bounds (SIM-085,
  below) — and the plan result reads out right beneath it: the applied
  search reach ("search reach: maxSteps N · maxStates 4096"), per-step
  action kind → parameter → cost, total cost, the plan's knowledge
  assumptions, or the structured failure reason (a depth-limit verdict
  reads as search-reach exhaustion — the mechanism, visible). **Show plan
  in viewport**
  draws the plan's shape and route: a move step's goal room reads as its
  walls drawn thicker in the plan's magenta; an open/close door step reads
  as a marker over the door's position; and the move steps' route reads as
  a polyline — the agent's live position through every hop's door
  (`planRoutePreview`: `NavigationGraph::shortestPath` per move step, each
  edge's door resolved by compile-time index) to the destination room's
  centre.
- **Decision pipeline** — every action in one table, in series, each button
  disabled until its turn comes (nothing can be pressed out of sequence).
  The rows, top to bottom: **Issue** (the player inserts the configured
  objective, `ObjectiveSource::kPlayer`; unlocks with a valid target) ·
  **Generate** (this agent proposes an objective from its own fresh
  beliefs — per-agent, like the rest of the pipeline; a Step turn still
  generates world-wide for everyone; always
  available) · **Collect** (assembles the evaluation set; unlocks once an
  objective exists — held or pooled) ·
  **Score** (unlocks once Collect has run; scores through the agent's live
  decision context — SIM-084, see below) · **Select** (unlocks once Score
  has run) · **Commit** (unlocks once Select has run) · **Run full chain**
  (Collect→Commit in one call; always available). Each stage stores its
  snapshot and invalidates every snapshot downstream of it, so a readout can
  never mix stages from different runs — Issue invalidates too, since a new
  objective makes the evaluation set stale, and so does a selection change
  (the probe belongs to the agent that was selected when the stages ran —
  SIM-084). The readouts: pooled candidates
  with rule provenance, the evaluation set (held · pooled), the context
  line (the agent's fear fraction, health and fatigue — the strain inputs
  the Score resolved, read raw), the score table (one column per factor —
  priority, urgency, expected benefit, risk, time/effort, commitment —
  plus the total and the per-candidate affinity pull; each cell is the
  scorer's own raw × weight accounting, the six summing to the total), the
  selection decision (reason, incumbent/challenger totals, the applied
  margin), and the commit outcome. Note the shipped generation semantics:
  candidates **commit directly** when a set has room — the pool is the
  `kSlotsFull` overflow path, not the normal one.
- **Why-log** (SIM-086, SIM-087) — the SIM-029 diagnostics store read
  through the session's `diagnosticsFor` snapshot: what the pipeline
  *actually did*, newest-first — the turn log carries the decision
  *events*; this carries the reasons beside them. SIM-087: every kind
  expands into its payload — `kSelection` into the full shape below, the
  five lifecycle/outcome kinds (`kHold`, `kPlanReconciliation`,
  `kPlanFailure`, `kActionInterrupted`, `kActionFailed`) into their flat
  reason fields. The `kSelection` record expands into its full shape: the collection
  (evaluated entries with identity and origin, swept-invalid ids, the
  excluded held and pooled entries with their filter reasons — the held half
  carries the validity verdict when the filter was target-invalid), the
  score table (the staged probe's shape reused — cells are the factor's own
  `raw × weight = weighted` accounting, plus the total and the per-candidate
  pull over the record's resolved relationship), the context (the resolved
  fear fraction, attributes, personality and condition — the SIM-084 row's
  fields, now from the record — plus the per-candidate relationship values),
  the suppressions, the decision (incumbent/challenger totals, the applied
  margin) and the commit outcome. Every rendered field traces to a record
  member — no editor-side re-derivation (the pull is the public
  `relationshipAffinityPull` over the record's own value).
- **Action vocabulary** — the action registry's definitions (id, kind,
  estimated cost, duration): the actions the planner composes from.

The turn log now carries the objective lifecycle too — starts, suspends,
resumes, completions, abandons and the decision record (`ObjectiveSelected`,
retains included) — formatted from the typed payloads the collector stores.
`ObjectiveSelected` carries no owner (SIM-023's payload), so its line names
the objective and the reason only. The plan result and the probe snapshots
are compile-bound (dropped by the next Apply & compile, the path result's
discipline); the probe snapshots are also selection-bound (dropped on a
selection change — SIM-084); room/agent picks reset wherever indices shift
(load, new, room removal). Actions gate on a clean compile like everything
else.

### Staged Score context (SIM-084)

The staged **Score** scores through the selected agent's real decision
context, exactly as the turn's real decision (`runDecisionSelection`)
resolves it — the factor table shows what the world actually weighs, not a
context-free idealisation. The chain tier's resolver is `.cpp`-local, so
`editor_lib` mirrors it over the public API only (no `barricade_core`
change): the session's `scoreCandidates(placementIndex, set)` resolves
fear (`fearFraction`), the authored attribute set, personality and physical
condition — each fail-closed to neutral/healthy on a miss, the chain's own
doctrine — and the relationship toward each candidate's target **per
candidate** (an `EntityTarget`'s agent through `findRelationship`; neutral
for every other target and every absent pair — the mirrored invariant,
"absence *is* neutral", is documented core contract). Scoring loops the
public `scoreObjective` overloads in the mirror's own order: held slots
first, then generated production order, index-aligned (the SIM-022 mirror
contract).

The placement-keyed signature replaces the pure-value one on purpose: a
pure signature invited the lying probe — the panel's Score stage
contradicting the decision the same world actually makes. The staleness
case it existed for is the panel's clean-compile gate's, and a set
collected against an older compile scores safely anyway — every context
resolution is fail-closed, so stale entity references answer neutral
rather than crash. Without a world, or for an out-of-range or unspawned
placement, the answer is the fail-closed neutral context itself —
bit-identical to the pure score (every neutral input is × 1.0f exactly at
every modulation site, the M3 house rule: the fix only bites where authored
or injected state exists).

The readouts beside the score table answer "why was risk damped?", and are
**Score-press snapshots**, not live reads: the context line shows the strain
inputs the Score resolved (fear fraction, health, fatigue — raw, no
editor-side re-derivation), and the table's pull column shows the
per-candidate affinity pull the scoring resolved. Capturing both at press
time keeps them consistent with the factor table they explain across a
slider drag or a Step turn (the panel's snapshot discipline); the pulls come
from the session's `affinityPull` — the same mirror the scoring uses, over
the public `relationshipAffinityPull` — never re-derived shell-side (the
thin-shell rule), so the readout and the factor table can never diverge.
Non-entity targets have no relationship to consult ("-"); an absent pair is
neutral (pull 0).

### Intelligence-scaled plan bounds (SIM-085)

The **Plan** query runs under the agent's own search reach, not the default
caps: `SimSession::planFor` resolves the placement's intelligence fraction
through `attributeFractionsOf` (fail-closed neutral on a miss) and passes
`planningBoundsFor(fraction)` — the shipped, shrink-only rule (SIM-036 D7),
composed exactly as the plan manager's context construction composes it,
over the public API only (no `barricade_core` change). Below neutral the
plan-length cap shrinks linearly toward a floor of 1 (the state budget never
changes); at or above neutral the default caps apply bit-for-bit — the
Observer fallback and every agent at intelligence ≥ 50 plan exactly as
before, so the fix only bites where authored state exists. The readout
beneath the Plan button is the applied bounds, captured with the result at
the Plan press (it is the bounds the search ran under, never a later
re-resolution) and riding the result's compile-bound discipline; a
`kNoPlan`/`kDepthLimit` verdict reads as search-reach exhaustion — the caps
ended the search, not the goal being unsatisfiable. That is the mechanism of
the shipped `intelligence-no-plan` scenario, visible rather than inferred.
The session's `planningBoundsFor(placementIndex)` is the same resolution the
planner used, exposed as a read; every fail-safe step (no world, an
out-of-range index, an unspawned placement, a registry-dead character)
answers the default caps, which is exactly what the fail-closed neutral
resolution gives — the two answers never diverge.

### Why-log (SIM-086, SIM-087)

The Decision panel's **Why-log** section reads the SIM-029 diagnostics
store — the per-agent record timeline the decision loop and the outcome
subscriptions fill — through the session: the events (the turn log) say
*what* was decided; the records say *why*. Since SIM-033/036/037, each
`kSelection` record carries the resolved `EvaluationContext` (fear,
attributes, personality, condition) and the per-candidate relationship
values, so "why was risk damped?" answers from the record alone.

The library surface is two methods over the public store API (no
`barricade_core` change). `SimSession::diagnosticsFor(placementIndex)`
answers a **copy-value snapshot** of the agent's ring, newest-first —
`history()` hands out references valid only until the next append/eviction/
clear (the documented read window), so the session copies by value (the
`generatedCandidates` pattern) and reverses into the turn log's display
order; the guard is `liveCharacter`, the SIM-077 read contract (the store
keeps a dead agent's ring until its records age out — SIM-068's territory —
but the session never answers from a dead entity's ghosts). An agent with
no history answers the empty vector — an honest answer, not an error — and
every fail-safe step (no world, out-of-range index, unspawned placement,
registry-dead character) answers the same. `clearDiagnostics(placementIndex)`
mirrors the store's `clear(CharacterId)`: idempotent, **behaviourally safe**
(the store is write-only with respect to the simulation — SIM-029 D7 — so
clearing changes no future behaviour, only the readable history), and a test
seam only — no UI button; the 64-record ring self-evicts.

`runDecisionChain` runs the chain in its **traced form** and records it:
`runDecisionSelection` is exactly the traced form's decision-taking wrapper
(bit-identical behaviour), so the switch costs nothing — but the editor's
full-chain run is a decision that happened, and its pipeline record now
joins the why-log beside the decision loop's per-turn records. The record
lands only for a character that is **in the world** — the same liveness gate
the read surface keeps: an unspawned placement or an out-of-range index
answers the fail-safe outcome and records nothing, and neither does a
registry-dead character (its token stays valid under a stale spec, but a
record written for it would be orphaned history `diagnosticsFor` refuses).

The shell section is per-selected-agent like the Objectives section and
queries per frame (the holdings posture — the store is the source of truth;
the session answers a value copy, safe to hold across frames). The header
makes the event/record division explicit; rows are one line each (time,
kind, summary — the summary's fields are the record's own payloads), and
SIM-087 gives every kind a payload expansion: the five lifecycle/outcome
kinds render flat (see below), and `kSelection` records expand into the
full shape: collection (the
evaluated entries with identity and origin, the swept-invalid ids, the
excluded held and pooled entries with their filter reasons — the held half
carries the validity verdict when the filter was target-invalid),
the score table (the staged probe's shape reused — cells render the
`FactorTerm`'s own `raw × weight = weighted`, all three read from the
member, no editor-side arithmetic), the context (the SIM-084 row's fields
from the record — fear fraction, health, fatigue — extended to the authored
attributes and personality, plus the per-candidate `towardTargets` values,
index-aligned with the evaluated entries), the suppressions, the decision
(incumbent/challenger totals, the applied margin) and the commit outcome
(the record never claims a commit the manager rejected). The pull column is
the public `relationshipAffinityPull` over the record's own resolved
relationship — the one blessed computation; every other rendered field
traces to a record member, never re-derived shell-side (the thin-shell
rule). Row expansion rides imgui's per-id state over the record's content
(scoped by the selection index), never its display position — a later
append cannot shift the open state onto the wrong record.

**SIM-087** completes the log with the five remaining kinds — the ones
that answer "why did *nothing* happen" and "why did it *fail*" (the
recorded consequence side of the condition gate and the unreachable plan).
Each renders flat, every field a record member read through the shell's
closed name tables (the `orderResultName` pattern, fail-closed to
"unknown"): `kHold` names the suspended primary; `kPlanReconciliation`
gives the row's outcome, the validity verdict — with the stale assumption's
index or the invalid objective's world-lens verdict, each only for the
verdict it belongs to — and the replan result when the row replanned;
`kPlanFailure` gives the objective, the failure class and the planner's
`NoPlanReason` / `InvalidContextReason` detail (likewise only for its
reason class); `kActionInterrupted` / `kActionFailed` give the action id
and the closed reason the core published — never an invented one. Holds are
usually **absent** — the editor has no lifecycle producer (the Decision
panel's standing non-goal) — and the absence reads honestly, per the log's
own philosophy: the record renders whenever one exists. The timeline reads
in the store's order — phase-4 decision records (ascending-agent) then
phase-5 outcome records (bus delivery), identical stamps within a turn,
newest-first — so a turn's trace is coherent.

### Turn view (phase-by-phase turn mechanics)

The dockable **Turn** panel (tabbed with Perception and Decision) exposes the
scheduler's turn lifecycle one phase at a time — the editor's window into
*how a turn actually runs*, not just its result. It mirrors the Decision
pipeline's table: five phase rows (snapshot preparation, time advancement,
scheduled work, system update, event resolution), each with a **Run** button.

- **Run a phase** — clicking a phase runs the turn *up to* that phase: the
  next phase steps it alone, a later phase fast-forwards through everything
  in between (phase 4 runs all of its systems). This is
  `SimSession::runUntilPhase`, over the same `Scheduler::StepCursor` that
  `step()` itself runs — so a fully walked turn is bit-identical to a stepped
  one.
- **No rewind** — a phase that has already run cannot be re-run: its button
  is disabled and the session's walk refuses to go backwards. The walk only
  ever moves forward; once a turn is complete, the next click begins the
  *next* turn.
- **Expandable scheduled work** — phase 3 carries a `[+]` toggle that expands
  to its due scheduled tasks (via `SimSession::dueScheduledTasks`, a read-only
  peek at `Scheduler::dueTasks`). The shipped simulation never schedules
  one-shot tasks (the queue is an extension point), so this usually reads
  "none scheduled". Unlike systems, tasks run as one batch in phase 3, so
  there are no per-task Run buttons — phase 3's Run button executes the whole
  due batch.
- **Expandable system update** — phase 4 carries a `[+]` toggle that expands
  its ten systems (`updateMovement`, `updateActions`, `updatePerception`,
  `resolveObservations`, `updateKnowledge`, `updateFear`, `updateGroupFear`,
  `generatePersonalObjectives`, `generateThreatObjectives`,
  `runDecisionLoop` — the `installSimulationSystems` registration order), each
  individually runnable
  via `SimSession::runSystemThrough`. A system that has run is disabled like
  a past phase.
- **Gating** — the panel reads its state from the session (`walkPhase`,
  `walkActive`, `walkComplete`, `walkSystemCount`, `walkSystemsDone`) and,
  like the rest of the simulation view, gates on a clean compile
  (`compiled && !bufferDirty`).

The toolbar's **Step turn** and the Turn panel share one walk: Step turn is
`runUntilPhase(5)`, so it *completes an in-progress turn* rather than putting
a second driver on the same world. The turn counter counts turns *started*,
so completing a partially walked turn never double-counts it.

### Scenario loading (SIM-089)

**File > Open Scenario** (or `--scenario FILE.json` at startup) loads a
character-differentiation scenario ([scenarios.md](scenarios.md)) into the
session: its blueprint becomes the open document (the scenario and its
blueprint are one self-contained test), and the cast reflects into the
session's own state surfaces — each `characters[]` entry an authored
definition, each `instances[]` a placement with seeded state and its
objectives, re-issued at every recompile (the scenario is the document's
authoring state, not a one-shot world). The world builds with the scenario's
seed (recorded fidelity — today's runs are seed-independent). Room mapping is
keep-and-flag: a scenario room that no longer resolves flags its placement
(`unknown room "…"`) rather than dropping it — the editor's philosophy over
the runner's fail-loud, because in the editor a partial world is inspectable.
Objective failures flag the same way (the placement's `objectiveError`,
shown in the Agents panel and counted in the load status): a failed
objective never drops the placement, and the pass continues past it.
The load itself is fail-closed and atomic: a malformed scenario leaves buffer
and session untouched, the errors joining the status bar. Assertions and the
turn limit ride as session state for the evaluator (SIM-090).

### Scenario run and verdicts (SIM-090)

The **Scenario** panel (tabbed with the simulation views) is the payoff
surface for a loaded scenario: the document as authored (name, notes, seed,
turn limit, cast, instances, assertions) and the run control. **Run to turn
limit** steps the session's turns — the `stepTurn` path — to the scenario's
limit: the manual run the established no-auto-play rule allows (stepping stays
available turn by turn in the Turn panel). An open walk — a turn started
through the Turn panel and not yet completed — is finished first even at or
past the limit: the evidence harvests on turn *completion* (phase 5's
resolve), and dropping a final turn's unharvested deliveries while answering
success would silently falsify the verdicts. **Evaluate now** answers at any
point, honestly: the lifted evaluator ([scenarios.md](scenarios.md)) fed from
the session's own evidence — the instance bindings resolved from the current
placements (first match on the instance name; a refused objective's invalid id
never binds), the `ObjectiveCompleted` / `PlanFailed` payloads harvested from
each completed turn (`TurnEventCollector` subscribes `PlanFailed` — the
verdict evidence), and the shared `PrimaryTracker` (SIM-088's sampler) sampled
after every completed turn: the runner's loop body, turn by turn. The run
evidence is compile-bound like the decision view's snapshots — a recompile is
a fresh run, and its verdicts are earned by running it. The panel renders
verdicts; it never re-derives them: pass/fail with the evaluator's own detail
strings verbatim (a reword is a behaviour change, pinned by tests), and a
not-yet-decided objective reads as its expectation not held, with the detail
saying so (mid-run honesty). A step failure reports to the status bar the
runner's way (`simulation step failed at turn N`, 0-based); the evidence
collected up to the failure stands. Without a world or a loaded scenario both
surfaces fail safe (the failure Status / the empty verdict list).

The tests pin the acceptance criterion: the three shipped scenarios run to
their limits in the session produce **bit-identical verdicts to the CLI
runner** (`tests/test_sim_session.cpp` links the runner's run loop for the
parity cases — two world owners, one evaluator). The `rejected` verdict is
pinned against a manufactured state (the test completes the given objective
before the first step, then runs one turn): the M2 engine cannot produce that
state end-to-end — a given objective inserts into the primary slot at
issuance, and no generated candidate beats it (the scoring terms give every
player primary priority 1.0 against the follow rule's 0.5, and the commitment
bias widens the gap past the switch margin) — so the format's promise and the
engine's reach diverge today; the evaluator's rule is correct, the state is
simply unreachable, and the finding is reported rather than fixed.

### Scenario export (SIM-091)

**File > Save Scenario** closes the loop: the session's authored content
becomes a scenario file, so the missing comparisons (brave-vs-timid
`rejected`, leadership) are a designer workflow — open a scenario, build the
cast by eye, attach assertions, export, and the file joins the CTest
regression suite on the next cmake run (the glob is configure-time —
[scenarios.md](scenarios.md) says so). The editor stays a pure consumer of
the format: the writer (`saveScenarioFile`, editor_lib) is tool-side and the
loader stays the format's one door.

`SimSession::exportScenario` builds the document at full explicitness (D8):
the non-deleted definitions become `characters[]` in session order, the
placements `instances[]` (room names, positions, seeded state, objectives —
every field written out), and the held document's expectation side (assertions,
seed, turn limit, name/notes) rides along. The blueprint reference is computed
at the save site's request — the D6 inverse, relative to the scenario file's
directory, so the exported file resolves back to the same blueprint from any
cwd. The round-trip proof is the loader itself: a successful fail-closed parse
of the exported text means the writer emitted exactly the schema's fields.

The gates refuse fail-closed, in the status bar, before the dialog: no loaded
scenario (the format's objectives, assertions and turn limit are
scenario-side content — the manual-placement workflow cannot fill them, but a
from-scratch session holds one: see [Scenario authoring from
scratch](#scenario-authoring-from-scratch-sim-096)), no
open blueprint file (save the blueprint first — the scenario references the
open document's file), a dirty buffer (the on-disk blueprint would not match
the session, and the scenario and its blueprint are one self-contained test).
The export itself refuses everything the loader would refuse, plus two
writer-side stricteners: duplicate character/instance/objective-label names,
an instance without an authored definition, a dangling assertion or follow
target (reachable through `removeAgent` — the held document does not edit),
and authored relationships (the format carries none, and a file that
silently dropped them would misrepresent the run — D8's self-contained-
evidence rule); an empty room name (the loader accepts `""`; the format's
semantics require one) and an instance without objectives (belt-and-braces
mirror of the loader's check — the only zero-objective source,
`placeAgent`, leaves the room empty, so the room check fires first anyway).
World-state facts are deliberately not checked: a flagged placement (an
unknown room, a position no longer interior) still exports its authored spec —
the keep-and-flag philosophy; the regression suite is the runner-side
validator.

The **Scenario** panel carries the authoring UI: assertions (add — an
instance, one of that instance's objective holdings, and the expected outcome
picked by the author, never guessed by the editor — and remove) alongside
seed and turn-limit inputs. The mutators edit the held document in place, so
the run and verdict surfaces read the edits live, and every successful edit
resets the verdict cache (the cached verdicts describe the run these edits
changed). The inputs draw from the session every frame, so a rejected value
snaps back (validate-once — the turn limit's 1..1000000 is the loader's
range; the seed rides any `uint64`).

The tests pin the acceptance criteria (`tests/test_sim_session.cpp`): the
shipped scenarios round-trip — export, save, reload to an identical document
and session, the blueprint reference resolving back — with bit-identical
verdicts; the authored brave-vs-timid pair exports to a valid
`rejected`-expecting scenario (the expectation rides the author's choice —
the M2 engine still cannot produce that verdict end-to-end, SIM-090's
finding, unchanged); the refusal battery; and the mutators' validation.

### Scenario authoring from scratch (SIM-096)

Before SIM-096 a scenario could only enter the editor from disk
(**Open Scenario**) — the editor could edit, run and export a scenario, but
could not start one. SIM-096 adds the from-scratch door and proves the whole
path end to end: **New Scenario → save blueprint → place + define +
objectives + seed + assertions → Save Scenario → the file joins the CTest
suite**.

**The door.** **File → New Scenario** keeps the edit buffer, paths and dirty
flags — the map survives New Scenario (the agreed rule: everything but
geometry) — and resets everything else: the compiled world, the selections,
the drafts, the path tool, the decision view and the verdict cache. It then
calls `beginScenarioAuthoring()`, which holds a fresh empty scenario: no
instances, no definitions, the default seed and the authoring turn limit
(300). The confirm popup fires only when the session has content, and the
status bar reads "new scenario (the map is kept)". Because the session now
holds a scenario, the export's first gate (`!scenario_.has_value()`) passes —
the format's scenario-side requirements (objectives, assertions, turn limit)
become the author's job to fill.

**The forced ordering.** The session's contract fixes the sequence (the
from-scratch round-trip test pins it):

1. **New Scenario** — hold the empty scenario (the map may stay).
2. **Metadata** — the name, notes, seed and turn limit, on the **Scenario**
   panel's inputs (validate-once: the turn limit's 1..1000000 is the
   loader's range; the seed rides any `uint64`).
3. **Save Blueprint first.** The scenario references the blueprint by path,
   so the file must exist before the export resolves the reference — the
   export refuses with no open blueprint file ("no blueprint file - save the
   blueprint first").
4. **Define the cast before placing it.** `addCharacterDefinition` adds the
   definition to the session, and **Apply & compile** registers it into the
   world (`definitionIds_`) — the ordering the session's contract demands:
   the definition must be registered before `placeAgent` can spawn from it.
5. **Place the agents.** The Place agent tool spawns from the selected
   authored definition (none selected places from the shared Observer), and
   the placement carries its room name from the compiled blueprint — SIM-096
   derives it from the compiled world rather than guessing. The Inspector's
   character picker re-binds an agent to a definition, and the pick lands at
   the next Apply & compile (the catalog is immutable per world).
6. **Author the objectives.** The **Objectives** panel authors each agent's
   holdings (`addPlacementObjective`); an assertion may only name an
   objective a placement actually holds.
7. **Seed the state** (`seedState`) and **add the assertions** on the
   **Scenario** panel — an instance, one of its objective holdings, and the
   expected outcome picked by the author, never guessed.
8. **Save Scenario** — the gates, then the dialog.

**The export's minimums.** The from-scratch path must fill what the format
requires: at least one character definition, one instance, one objective and
one assertion; the blueprint file must exist and resolve; every assertion
must name a held objective; the seed and turn limit must be in range. The
refusal battery covers each — including the dangling-assertion case the
Objectives panel exposes: removing the objective an assertion names refuses
the export ("holds no objective labelled …").

**The round-trip proof.** `tests/test_sim_session.cpp` carries two `[editor]`
cases. "scenario: from-scratch authoring round-trips end to end" walks the
whole sequence — two rooms joined by a door, an agent placed in the west
room, a move-east objective, a completed-move assertion — then exports,
saves, reloads to an identical document and session, and re-runs the verdicts
twice from the reloaded session: identical both times (the test pins the
verdicts' structure and determinism, not a particular outcome — the
expectation rides the author's choice). And "scenario: removing the
objective an assertion names refuses the export" pins the dangling-assertion
refusal. A saved scenario joins the CTest suite by copying it into
`tests/scenarios/` and re-running cmake — the glob is evaluated at configure
time.

### Play Scenario window (SIM-098)

**Play Scenario** (toolbar) opens the play window — a modal that lets the
user *play* a loaded scenario: manual pacing, one canonical turn per press,
the assertion verdicts rendered when the turn limit is reached. The button
is enabled only with a file-backed scenario held; otherwise it is disabled
and the hint rides beside it.

**The separate session.** The window plays a **separate** `SimSession`,
freshly built each time it opens: the held scenario goes through the
format's one door (`loadScenario` — the same call File → Open Scenario
makes), then the **current** edit buffer compiles against it (`apply` — the
scenario's room names re-resolve against it; unmatched placements are kept
and flagged). The authoring session and its document are never touched, and
the play state is fully ephemeral: closing the window drops the session and
all runtime state with it, and reopening builds a fresh, deterministic run
(the scenario's seed). This is why New Scenario and Open Blueprint drop the
scenario path with the hold: a from-scratch hold has no file to play, and a
stale path could let Play load a scenario the session no longer holds — and
why Save Scenario moves the path to the export: the gate rests on the path
naming the file the held scenario lives at.

**The file is play's source.** The loader is the format's one door, and it
takes a path — so the play window reflects the scenario *file*. In-editor
scenario edits (SIM-091/092's mutators — assertions, seed, turn limit,
name) reach play only once they are saved and the window is reopened; there
is no shell-side way to re-reflect a held document into a fresh session.

**The window.** The header row carries the turn counter (`turnCount()`
against the held document's `turnLimit`); below it sit two columns (SIM-100):
the **watch column** — the map pane (SIM-099), the pacing hint, and the
verdicts — and the **card column** (SIM-100's agent cards). The run controls
span the width below the columns: **Next turn** (a single verbatim
`stepTurn()`; disabled at the limit), **Restart** (re-initialises the run —
the session rebuilds its world from the same specs and the same buffer at
the same seed, so the replay is deterministic; the session object itself
stays — SIM-089's fresh-run model — and the replay does not depend on the
scenario file; the camera stays, the run-scoped state resets) and **Close**.
The counter, both columns and the verdicts render before the controls:
Close drops the session, and nothing past the button row touches it (each
column also carries its own fail-closed null-session guard, so the
invariant does not rest on the ordering alone). At the turn limit
every assertion's verdict is rendered from one `evaluateScenario()` call —
the shell renders the evaluator's verdicts, never re-derives them; a restart
drops the cache (the fresh run earns its verdicts by running, SIM-090's
discipline). The window is resizable and blocks the editor while open, so
no blueprint edit can happen mid-play. The play state also carries the play
pane's own camera and agent pick (SIM-099's map pane).

### Play map pane (SIM-099)

The play window's map is a child pane of the modal, rendered **through the
shared map-draw helper (SIM-097)** — the same two calls the Viewport makes,
back to back (the pane has no interleaved overlays): the compiled world's
walls and doors, the agents' dots and labels. No second renderer; the dots
read exactly as the Viewport's — fear-tinted, the selection white, flagged
(unspawned) placements red.

**The own camera.** Right-drag pans, the wheel zooms around the cursor —
the Viewport's interactions, on the play state's own camera. The Viewport's
camera is never touched, and while the modal is open it receives no hover,
clicks, or keys — a right-pan already in flight when the window opens
completes inside it (the Viewport's ungated pan continuation); nothing
about the Viewport can be started or steered from behind the modal. The
first draw fits the camera to the buffer — the Viewport's camera-fit
pattern — so the world is in view when the window opens; Restart keeps the
view (the replay is watched from the same view), a reopen refits.

**The selection.** Left-click an agent dot selects it (click again to
deselect) — the grab radius is the Viewport's, the pick happens at the dot's
live position (exactly where the helper draws it), flagged placements
included: they stay visible, red, and selectable (keep-and-flag). The
selection is play-local (`PlayState::selectedAgent` — SIM-100's cards
consume it) and never touches the authoring selection. The pane mutates
nothing: no right-click surgery, no placement — the world is watched, not
edited.

### Play agent cards (SIM-100)

The card column: a scrolling child of the modal, **one read-only card per
placement**. Every readout comes from the session's read helpers — the
shell renders, never re-derives:

- **Header** — the label, plus the **"needs objective" badge** when the
  agent holds no eligible objective: the manager's own query
  (`holdings()` null or `eligibleCount() == 0`), a one-line predicate.
  Amber — attention (the player's turn to supply the objective), not error.
- **Identity** — the live room name (the world's character state, the read
  the map resolves through) and the live position (through
  `agentLivePosition` — the very read the map's dots draw from; the card
  and the dot can never disagree about where the agent is).
- **Condition** — health and fatigue (`agentCondition`). The action gates
  stay out: they are the decision layer's business.
- **Attributes / Personality** — the 7 authored base values and the 4
  personality traits (`agentAuthoredProperties`). **No modifiers** —
  modifiers are the decision layer's business (the Decision panel owns
  them).
- **Psychology** — the live fear state (`agentPsychology`), value and
  fraction as the readout carries them.
- **Objectives** — one row per holding: type · target · slot · status ·
  priority, the target through the editor's single target→text mapping
  (the Decision panel's rows read the same one). The holdings are queried
  **per frame, never cached** (the manager's pointer-stability contract:
  the pointer is valid only until that agent's holdings change). An
  authored objective that failed to insert stays flagged on the card
  (keep-and-flag, the objective mirror — SIM-089).

Flagged (unspawned) placements keep their card, visibly explained — the
same keep-and-flag fact the map's red dot carries, with the placement's
error on the card. The column is a readout: nothing replaces or removes
during play — its one verb is the inline issue form below (SIM-101).

**Threat cards (SIM-106).** A threat's card carries a "[threat]" tag in
the header, skips the "needs objective" badge (threats are autonomous —
the badge would demand an objective the player must not supply), and its
issue form is a read-only note ("threat - autonomous; objectives come
from its definition and generation"). Identity reads through `findAgent`
(the token-agnostic read — threats are agents), Attributes through the
threat definition pool, and the Psychology line reads "(threats have no
psychology)". The follow picker and target pickers list threats with
"(threat)" tags.

**The selection link.** The map pane's pick (SIM-099) highlights the
matching card — a band in the style's own header colour behind the label —
and scrolls it into view (a one-shot request the column consumes when it
reaches the card; the scroll fires only when the card is out of sight).
The band is a cue, not a control: the card never writes the selection;
only the map pane does.

### Objective issuing on cards (SIM-101)

The card's one verb: an inline **"Add objective"** form issues a
`kPlayer` objective into that agent's holdings mid-play — through
`SimSession::issueObjective`'s own write path (the manager validates and
places the slot: empty primary first, then first-free secondary). The
issued objective competes with autonomously generated candidates through
the existing scoring loop — generation stays on.

- **Type** — the six runtime kinds, from the one vocabulary
  (`kDecisionObjectiveTypes`, shared with the Decision pipeline's config —
  the list exists exactly once; `hide` joined with SIM-108).
- **Target** — no click-to-target; the form carries the load: a room combo
  for MoveToLocation (buffer rooms resolved via the play session's
  `report().roomIds`; the Decision panel's `[INVALID]` marker rides along —
  issuing to a skipped room is refused by the manager and named in the
  bar), an agent combo for Follow (the **other spawned placements** —
  never self, never unspawned; with none to offer the hint says so),
  nothing for Stay, nothing for Hide (SIM-108 — its target reads as
  "conceal" in the summary), point fields for Investigate, centre + radius
  for AvoidArea. The built target summarises read-only through the shared
  target→text mapping — the same text the holdings rows will carry once it
  lands.
- **Priority** — an explicit field, never a silent default (the API
  refuses): pre-filled with `kPlayerOrderPriority` (1.0 — the house
  player-issuance value the scenario loader, the runner and the M1 order
  interpreter share; **not** the definition's `priorityDefault` 0.0, which
  is a scoring seed), editable within the Decision panel's issuance range.
- **Definition** — aggregate data, the loader's and the runner's shape
  (`{type, 0.0, 0.0, kPersistent}`); shell-side data assembly, no
  `editor_lib` change. **No label**: the runtime objective vocabulary keeps
  none — the scenario format's label is a load-time assertion handle,
  consumed into the evaluator's map, never stored on an instance, and both
  existing issuance paths build label-less definitions.
- **Full slots** — the button disables with the reason once the set holds
  three (`kSlotsFull`: the manager refuses a fourth, no implicit
  eviction). An already-open form still submits — the manager answers its
  own refusals.
- **Refusals** surface through the existing status-message pattern
  (`"objective: " + insertResultName(result)` — the Decision panel's own
  pattern): invalid target, dead owner, full slots — the manager's result
  names the reason.

Success closes the form and resets its draft — the holdings rows are the
receipt (the per-frame query shows where it landed). A refusal keeps the
form open: fix the pick in place, the bar carries the reason. The form also
carries a **Cancel** — the always-available way out: when the slots fill
mid-form (generation commits when there is room, and Next turn stays
clickable with the form open), the full-slot rule disables the Add button,
and Cancel is what lets the player close; cancelling resets the draft, as
a successful issue does. The drafts are per-placement
(`PlayState::issueForms` — placements are fixed mid-play), sized when the
window opens, reset with the run (a restarted run earns its objectives
fresh). Unspawned placements carry no button — the card already explains
the absence, and issuing there could only ever be refused. The verdict
cache needs no invalidation on issue: verdicts bind scenario-issued
objectives through `placement.objectiveIds`, which play issuance never
touches.

### Play window — settled invariants (SIM-102)

The play window's sections above (SIM-098…101) describe the parts; this
section records the invariants the whole window stands on, and the
play-through that verifies them end to end. The design record — the
grilling that settled each decision, with its reasoning — lives in the
proposal [`blueprint-editor-play.md`](../proposals/blueprint-editor-play.md).

1. **A separate, ephemeral session.** Play runs on its own `SimSession`,
   freshly built each time the window opens (the held scenario through
   the format's one door, then the current buffer compiled against it —
   unmatched placements kept-and-flagged). The authoring session and its
   document are never mutated by play; closing the window drops the play
   session entirely; reopening builds a fresh, deterministic run (the
   scenario's seed).
2. **Manual pacing.** One press = one canonical turn — the same verbatim
   `stepTurn()` the Turn panel's *Step turn* makes. No auto-play, no
   timer: determinism stays honest, and the replay is reproducible from
   the seed.
3. **Verdicts through the lifted evaluator.** At the turn limit, one
   `evaluateScenario()` call is cached for the run and rendered verbatim
   — the shell renders the evaluator's verdicts, never re-derives them.
   A restart drops the cache: the fresh run earns its verdicts by
   running (SIM-090's discipline).
4. **Insert-only `kPlayer` issuance at `kPlayerOrderPriority`.** The
   card's inline form issues through `SimSession::issueObjective` — the
   session's own write path (`ObjectiveSource::kPlayer` hardcoded) — at
   the house player-issuance priority (1.0, from `orders.hpp`; editable
   per issue, never a silent default). The manager validates and places
   the slot; issued objectives compete with generated candidates through
   the existing scoring loop (generation stays on). Nothing removes or
   replaces during play in v1.
5. **Card readouts via the session read helpers only.** Every readout on
   the cards (and the map pane) comes from `SimSession`'s own reads —
   the thin-shell rule: the shell renders, never re-derives. Holdings
   are queried per frame, never cached (the manager's pointer-stability
   contract).

Two disciplines hold the window together: the modal blocks the editor
while open (no blueprint edit can happen mid-play), and everything that
dereferences the session renders before the run controls — Close (last)
drops the session, and each surface also carries its own fail-closed
null-session guard, so the invariant never rests on the ordering alone.
No `editor_lib` or `barricade_core` change shipped with the series.

#### Reproducing the play-through

The manual play-through (the GUI-side gate; the imgui shell is
deliberately untested — the logic under it is where the invariants
live). On a GUI-equipped box (`build_editor.sh`, GLFW installed):

1. **Open the fixture**: File → Open Scenario →
   `tests/scenarios/completed-move.json` (a scout with a move-to-location
   objective; 300-turn limit). The toolbar's **Play Scenario** button
   enables (it is disabled, with its hint, without a file-backed
   scenario).
2. **Open the play window**: click **Play Scenario** — the modal
   `Play Scenario - scout-completes-move` opens at `turn 0 / 300`, the
   map pane fitted to the world, one card for scout-1 (live position,
   condition, attributes, personality, fear, and the holdings row: the
   scenario's move-to-location objective, primary slot, active, priority
   1.00).
3. **Step turns**: press **Next turn** — one press, one canonical turn;
   the counter advances and the dot walks the route (watch the card's
   live position and the map agree — they read the same value). The
   pacing hint states the contract until the limit.
4. **Issue an objective mid-play**: on the card, **Add objective** →
   type *Stay* (or any kind; the target inputs follow the type) →
   priority pre-filled 1.00 → **Issue**. The form closes; the holdings
   gain a row — stay, the free slot, active, priority 1.00, and the
   issued objective competes in the turn's decision loop. A refusal
   (full slots, invalid target) keeps the form open and names the reason
   in the status bar; **Cancel** is always available.
5. **Reach the limit**: keep pressing **Next turn** to turn 300 — the
   counter reads `turn 300 / 300 · limit reached`, **Next turn**
   disables, and the verdicts render:
   `scout-1 / move-east · expect completed · PASS · objective completed`.
6. **Restart**: **Restart** replays deterministically from turn 0 — the
   verdict cache drops, the card's holdings reset to the scenario's own
   objective (the issued stay is gone — a restarted run earns its
   objectives fresh), and the camera stays. Stepping the same turns
   lands the scout in the same places (the scenario's seed).
7. **Close**: **Close** drops the play session entirely; the authoring
   session and its document are untouched (invariant 1). Reopening
   **Play Scenario** builds a fresh, deterministic run.

The library-level equivalent of steps 2–7 runs in the `[editor]` suite
(`tests/test_sim_session.cpp` — scenario load/apply, the run to the turn
limit and the verdicts, `issueObjective`'s insertion and refusal
battery), and the suite is the regression gate: green before and after
any play-window change.

### Play window action log

Below the two columns the play window carries a third surface: the
**action log** — a fixed-height, bordered strip recording what each
agent did, turn by turn (`turn 2   agent-0: open door started`).

- **Source.** After every stepped turn the shell appends the session's
  own per-turn event log (`SimSession::turnLog()`), formatted through
  the same turn-event formatter the Turn panel's log renders with
  (`formatTurnEvent`), tagged with the turn number. The lines accumulate
  in `PlayState::log`, capped at 1000 (the oldest fall off the front —
  the editor is not a replay recorder).
- **Scope.** The agent-action families only: the action-execution
  lifecycle (`ActionStarted` / `ActionCompleted` / `ActionInterrupted` /
  `ActionFailed` — the executor's own events, now part of the
  collector's catalogue), movement (`MovementCompleted` /
  `MovementInterrupted`), room entry (`CharacterEnteredRoom`), the
  objective lifecycle (started / suspended / resumed / completed /
  abandoned / selected), `PlanFailed`, and the M4 threat events (SIM-106:
  `ThreatDetected` / `AttackResolved` / `SearchResolved` — the formatter
  renders them like any other family). The M3 state deltas
  (`PsychologyChanged` / `PhysicalConditionChanged` /
  `RelationshipChanged`) stay out — they are state changes, not actions;
  the Turn panel's log keeps them.
- **Lifecycle.** Run-scoped, like the verdict cache: **Restart** (and a
  reopen) clears it — a restarted run earns its lines by running;
  **Close** drops it with the session. Each append scrolls the strip to
  the newest line (the one-shot pattern, as the card column's) — the
  appends are user-initiated (the **Next turn** press), so following is
  the expected behaviour; the view can be scrolled back between steps.
- **Library side.** The collector extension — `TurnEventCollector` now
  subscribes the four action types — is the first change the play
  window's side made to `editor_lib` (the SIM-098…101 series shipped
  none), covered by the `[editor]` suite (`tests/test_sim_session.cpp`:
  *the turn collector carries the action-execution family*). The
  invariants above are unchanged.

## Usage

```
blueprint_editor                          # empty session
blueprint_editor --load FILE.json         # open a blueprint file
blueprint_editor --scenario FILE.json     # open a scenario (and its blueprint)
blueprint_editor --check FILE.json        # headless validation, exit 0/1
```

`--check` never touches the windowing stack — safe on headless CI and
under sanitizers. `--check`, `--load` and `--scenario` are mutually
exclusive (a scenario brings its own blueprint); a missing filename is an
error, not a silent fallthrough.

### Panels

One window, twelve dockable panels (drag/float freely; the layout is applied
once and never reapplied): **Blueprint** (toolbar + room/door tree),
**Viewport** (DrawList rendering),
**Inspector** (the selection's editing surface — agents: name/character,
seed, relationships, delete; rooms/doors/walls: name, vertices, door `t`/
width/status; + validation errors),
**Paths** (the path tool: endpoint pickers + waypoint readout; the route
itself draws in the viewport's Runtime view only),
**Perception** (agent list + read-only seed/relationship readbacks + orders
+ observation and turn logs + knowledge), **Decision** (wants + the decision probe + planner + action
vocabulary; tabbed with Perception; hidden until the turn walk reaches the
Objectives system), **Turn** (the scheduler's turn
lifecycle, phase by phase; tabbed with Perception and Decision),
**Scenario** (the loaded scenario's run and verdicts — the manual
run-to-limit and evaluate-now, the live verdicts with the evaluator's own
details, the cast and instances readout, and the SIM-091 authoring UI —
assertions and the seed/turn-limit inputs; tabbed with the simulation views),
**State** (the selected agent's live M3 state — psychology, condition,
relationships, authored properties; tabbed with the simulation views;
inspection only, never gated),
**Characters + Threats** (authored character definitions and — below a
separator — threat definitions, SIM-106: the cast the Place agent tool
places from, by its kind picker; tabbed with the simulation views),
**Objectives** (the selected agent's objective holdings and the authoring
form — add and remove, driven by the selection; the type list is the
format's five executable objective types, `hide` having joined with
SIM-108; tabbed with the simulation views; not gated on compiling — the
specs land at the next compile, and authoring happens before any run, like
Characters), **Status** (counts,
dirty flags, last message).

### Menu bar

**File** — **New** (confirm popup when there is unsaved work), **New
Scenario** (the from-scratch door, [Scenario authoring from
scratch](#scenario-authoring-from-scratch-sim-096): the confirm popup only
when the session has content, then the session's scenario hold is replaced by
a fresh empty one — the map survives, the agreed rule being everything but
geometry), **Open Blueprint** and **Save Blueprint**, which present the
platform's native file dialog (NFD) filtered to `*.blueprint.json`. The
dialog defaults to the current file's folder (and file name for Save);
opening over unsaved work keeps the confirm-when-unsaved guard. **Open Scenario** loads a scenario file
([Scenario loading](#scenario-loading-sim-089)): the dialog is filtered to
`*.scenario.json` — blueprints and plain `.json` files stay out of the
listing. **Save Scenario** ([Scenario export](#scenario-export-sim-091))
exports the session's authored content back into the format — the dialog
defaults to the open blueprint's folder and stem, with the `.scenario.json`
suffix appended to a name that lacks it; the gates refuse fail-closed
(no scenario, no blueprint file, dirty buffer), in the status bar, before the
dialog. The dialog runs outside the imgui frame — it blocks in the
platform's own modal loop. **View** — three checkable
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
**Place agent** (toggle the click-to-place tool; it places the **Characters +
Threats** panel's selected definition of the toolbar's **kind** — **Agent**
(the default: the character pool's selection, or the shared Observer when
none is selected) or **Threat** (the threat pool's selection; no selection
refuses honestly — threats have no shared fallback), SIM-106) ·
**Step turn** (run one
canonical turn — the scheduler's full lifecycle, resolved; it *completes an
in-progress Turn-panel walk* rather than starting a second driver on the
same world) · **Play Scenario** (SIM-098: opens the play window — a separate
session, manual pacing, verdicts at the turn limit; enabled only with a
file-backed scenario held, the hint riding beside the disabled button). Both
observation actions (Place agent, Step turn) are gated on a clean compile
(`compiled && !bufferDirty`). (New / New Scenario / Open Blueprint / Save
Blueprint / Open Scenario / Save Scenario live in the File menu.)

The Inspector shows the current selection: per-room vertex count and name;
per-door edge/`t`/width plus Open/Close on the compiled environment
(recompiling resets every status to closed — the SIM-009 rule — and a stale
buffer adds a "Stale - Apply & compile" hint); and, for a wall selected in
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
  room becomes invalid or is skipped), authored character definitions
  (SIM-074), starting-state seeds (SIM-075), authored directed
  relationships (SIM-076 — asymmetric read-back, neutral absence,
  `RelationshipChanged` deltas, the strict unspawned contract, survivor-map
  cleanliness on removal, spec re-indexing), M3 state reads and turn-log
  events (SIM-077 — the four read helpers' fail-safe and live contracts,
  seeded-fear recovery announced in the log, group-fear spread between
  same-room agents, delta writes with exact before/after, and the
  walked-vs-stepped log identity pin), the effective-perception-range
  helper (SIM-080), and the staged Score's decision context (SIM-084 — the
  chain tier's context mirrored over the public API: fear damping against a
  neutral twin, authored bravery/leadership/personality modulation,
  condition strain on effort, the per-candidate affinity pull over entity
  targets only, neutral bit-identity and mirror order, the fail-safe
  steps, and the drift pin — the mirror's scores bit-identical to the
  traced chain's own over a richly non-neutral world), the agent's own plan
  bounds (SIM-085 — the authored-intelligence bounds matching the shipped
  rule at 25 → 16 and 0 → the floor of 1, neutral bit-identity, the
  intelligence-no-plan degradation to `kDepthLimit` where the default caps
  plan, and the fail-safe battery), the why-log (SIM-086 — records
  accumulate across turns and full-chain runs, the snapshot is a value copy
  later appends cannot mutate, the clear seam with recording continuing
  after it, the fail-safe battery including the registry-dead guard, and
  the selection record answering "why" from itself alone — authored
  attributes, the seeded fear fraction, the carried relationship values,
  the decision tracing to its own scores), the remaining why-log record
  types (SIM-087 — the hold record from a test-suspended primary and only
  the hold, the action failure recorded when the capability gate refuses an
  exhausted body, and the plan failure carrying the planner's `kDepthLimit`
  detail from an interrupted follow's exhausted bounded replan), and
  perception stepping against SIM-013's own geometry
  (same-room detection, the room and range gates, concave occlusion,
  determinism), and the scenario workflow (SIM-089–091 — fail-closed
  loading, the run to the turn limit and the verdicts, the export
  round-trip and refusal battery; the objective-holding mutators; SIM-096 —
  the from-scratch authoring round-trip and the dangling-assertion
  refusal). Links `editor_lib` only — no imgui, no GL.
- `tests/test_editor_turns.cpp` (tag `[editor]`) — the simulation view's
  library logic (proposal
  `blueprint-editor-turns-and-orders.md` §7): canonical turns advancing
  time while perception feeds belief, the spec-vs-live placement lifecycle
  across recompiles, the no-world guards, and the **turn phase walk** — a
  fully walked turn bit-identical to a stepped one, the canonical five-phase
  order, per-system fast-forward inside phase 4, the no-rewind rule,
  `stepTurn` completing an in-progress turn, and the no-world guards. Links
  `editor_lib` only — no imgui, no GL.
- `tests/test_editor_fixtures.cpp` (tag `[editor]`) — each fixture in
  `tests/fixtures/blueprints/` loaded, rebuilt, compiled, and asserted
  against the invariants that matter: wall counts after merging, T-junction
  cuts, door resolution onto the shared wall. A directory-coverage guard
  fails if a fixture is added without a test.
- `check_fixtures` CMake target — runs `blueprint_editor --check` over
  every `tests/fixtures/blueprints/*.json`; any non-zero exit fails the
  build. This is the CI regression net for the tool itself.

## Known v1 limits

Per the proposals' non-goals: no undo/redo, no connectivity editing or
display, no door/room deletion semantics beyond the buffer-side rebuild
rule, no simulation auto-play (turns advance only on a manual Step turn), no
agent persistence (placed agents, orders and turns are transient session
state — the file format is untouched), no path-tool execution (paths stay
inspection-only; the walk-a-route workflow is place + order), no decision
execution (the Decision view drives the M2 chain explicitly and reads every
stage; nothing acts on a committed decision — execution is SIM-026–029's),
no multi-viewport, no importers beyond the editor's own JSON. The imgui shell
itself (input handling, docking behaviour) is deliberately untested — the
logic under it is where the invariants live.