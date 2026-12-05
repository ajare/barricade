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

## Run

The project is currently at milestone M0 (architecture and foundations): a
header-only simulation core under `include/barricade/core/` plus its test
suite. There is no game executable yet — the test binary above is the only
runnable artefact. Later milestones add the simulation runtime.

## Project layout

```
include/barricade/core/   # core simulation types (header-only)
tests/                    # unit tests (Catch2)
docs/types/               # type reference documentation
docs/proposals/           # implementation proposals
third_party/catch2/       # vendored test framework
```