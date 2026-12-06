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
tests/                    # unit tests (Catch2) + support/ fixtures (SIM-007)
docs/types/               # type reference documentation
docs/systems/             # high-level system documentation
docs/proposals/           # implementation proposals
third_party/catch2/       # vendored test framework
third_party/entt/         # vendored ECS library (v4.0.0)
```