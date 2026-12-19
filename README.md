# Barricade

Strategic simulated survival systems

## Requirements

- CMake ≥ 3.24
- A C++20 compiler (verified with GCC 15 and clang; Makefiles generator)
- No network access or package downloads needed at build time — the test
  framework (Catch2 v2.13.10) is vendored in `third_party/catch2/`.

## Build

```sh
cmake -S . -B build
cmake --build build -j
```

## Blueprint editor (optional tooling)

The blueprint editor is a desktop tool for authoring and viewing Blueprints
(rooms and doors) and for visually validating what `compile()` produces. It
is gated behind `BARRICADE_BUILD_TOOLS` (default **OFF**), so the build
above is unaffected — no windowing dependency is configured unless you turn
the option on.

```sh
cmake -S . -B build-tools -DBARRICADE_BUILD_TOOLS=ON
cmake --build build-tools -j
```

or the equivalent convenience script (extra arguments are forwarded to
cmake, e.g. `-DCMAKE_PREFIX_PATH=$HOME/.local`; the build directory can
be overridden with `BUILD_DIR=...`):

```sh
./build_editor.sh
```

The binary lands at `build-tools/tools/blueprint_editor/blueprint_editor`.

### GLFW and NFD dependencies

imgui, nlohmann/json and nativefiledialog-extended (the native
open/save dialogs behind File > Open / Save) are vendored under
`third_party/` (nothing is fetched at build time), but GLFW and the
dialog backends' platform libraries are system dependencies. On Linux,
the editor picks NFD's backend at configure time: the GTK backend if
`gtk+-3.0` dev headers (`libgtk-3-dev`) are present, otherwise the
xdg-desktop-portal backend (`libdbus-1-dev`; force it with
`-DNFD_PORTAL=ON`), failing with install hints if neither is found.
`libwayland-dev` is needed for Wayland window parenting either way.

GLFW itself:

- If your distribution ships a usable GLFW (`libglfw3-dev`), the commands
  above are all you need.
- On Wayland-only systems (or if GLFW is absent), build it from source and
  point CMake at the install prefix:

  ```sh
  git clone --branch 3.4 --depth 1 https://github.com/glfw/glfw.git
  cmake -S glfw -B build-glfw \
    -DGLFW_BUILD_X11=OFF -DGLFW_BUILD_WAYLAND=ON \
    -DCMAKE_INSTALL_PREFIX=$HOME/.local
  cmake --build build-glfw -j && cmake --install build-glfw

  cmake -S . -B build-tools -DBARRICADE_BUILD_TOOLS=ON \
    -DCMAKE_PREFIX_PATH=$HOME/.local
  cmake --build build-tools -j
  ```

No GL development headers are required: the imgui OpenGL3 backend uses its
own embedded loader, and its X11 code path is auto-disabled at configure
time when the linked GLFW lacks X11 support.

Verify with the logic tests and the headless fixture check:

```sh
./build-tools/tests/barricade_tests "[editor]"
cmake --build build-tools --target check_fixtures
```

Controls, the `barricade.blueprint` v1 file format, and the `--check` CLI
are documented in
[docs/systems/blueprint-editor.md](docs/systems/blueprint-editor.md).

## Test

```sh
ctest --test-dir build --output-on-failure
```

or run the test binary directly (Catch2 flags such as test-name filters and
`-s` for verbose output are available):

```sh
./build/tests/barricade_tests
```

Tests build against a test-only fixtures library (`barricade_test_support`,
in `tests/support/`): `SimHarness` bundles a seeded world with its scheduler
for repeatable runs, and `EventRecorder` captures delivered events. The
conventions — unit/system/scenario test tiers, named seeds, failure
reproduction — are in [docs/systems/test-harness.md](docs/systems/test-harness.md).

### Character-differentiation scenarios

The scenario suite (`tests/scenarios/*.json`, SIM-038) describes small simulation
runs and asserts the fate of each given objective. It runs through the
`barricade_scenario` CLI, gated behind `BARRICADE_BUILD_TOOLS` like the editor.
Each scenario file is registered as a CTest test (`scenario_<name>`) at configure
time — re-run cmake after adding one:

```sh
cmake -S . -B build-scenario -DBARRICADE_BUILD_TOOLS=ON
cmake --build build-scenario -j
ctest --test-dir build-scenario -R scenario --output-on-failure
```

Or run one scenario directly (exit `0` when every assertion held):

```sh
./build-scenario/tools/scenario_runner/barricade_scenario tests/scenarios/completed-move.json
```

The scenario file format and the assertion model are documented in
[docs/systems/scenarios.md](docs/systems/scenarios.md).

## Run

The project is currently at milestone M0 (architecture and foundations): a
simulation core under `include/barricade/core/` (ids, time, geometry, the
entt-backed entity registry) and the world-state layer under
`include/barricade/world/`, with implementations in `src/`. There is no game
executable yet — the test binary above is the only runnable artefact. Later
milestones add the simulation runtime.

## API documentation

The core headers carry Doxygen-style comments (`///`, `\brief`, etc.). To
generate HTML API docs:

```sh
# Install doxygen if not already present (e.g. apt install doxygen, brew install doxygen)
doxygen -g Doxyfile          # generate default config (first time only)
doxygen Doxyfile             # produce docs/html/
xdg-open docs/html/index.html   # or open in your browser
```

A minimal `Doxyfile` for this project should set:

```ini
PROJECT_NAME       = "Barricade"
INPUT              = include src
RECURSIVE          = YES
GENERATE_HTML      = YES
HTML_OUTPUT        = docs/html
EXTRACT_ALL        = NO
WARN_IF_UNDOCUMENTED = YES
```

The generated output lands in `docs/html/`; open `index.html` to browse.

## Project layout

```
include/barricade/core/   # core simulation types and entity registry
include/barricade/world/  # WorldState: authoritative simulation state
src/                      # implementations (entity registry, world state)
tools/blueprint_editor/   # optional desktop editor (BARRICADE_BUILD_TOOLS)
tools/scenario_runner/    # scenario runner CLI (BARRICADE_BUILD_TOOLS)
tests/                    # unit tests (Catch2) + support/ fixtures (SIM-007)
tests/fixtures/blueprints/ # blueprint editor fixture files (*.json)
tests/scenarios/          # character-differentiation scenarios (SIM-038)
docs/types/               # type reference documentation
docs/systems/             # high-level system documentation
docs/proposals/           # implementation proposals
third_party/catch2/       # vendored test framework
third_party/entt/         # vendored ECS library (v4.0.0)
third_party/imgui/        # vendored dear imgui (docking branch)
third_party/nlohmann/     # vendored nlohmann/json (v3.11.3)
```