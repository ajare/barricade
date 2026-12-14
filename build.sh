#!/bin/sh
# Compile the project: simulation core library + test suite.
#
# Configures with the project defaults (clang required — see the compiler
# policy at the top of CMakeLists.txt; a bare configure auto-selects
# clang++-19) and builds everything. The build directory defaults to
# build/ (the README's path); override with BUILD_DIR:
#
#   BUILD_DIR=/tmp/bb ./build.sh
#
# Extra arguments are forwarded to the cmake configure step, e.g. a build
# type or the tool option:
#
#   ./build.sh -DCMAKE_BUILD_TYPE=Release
#
# The blueprint editor is a separate, dependency-heavier build — use
# ./build_editor.sh for it (or -DBARRICADE_BUILD_TOOLS=ON here). For the
# named preset builds (debug/release/asan/tools-debug under build/<preset>),
# the documented preset path is:
#
#   cmake --preset release && cmake --build --preset release
#
# Requirements: cmake >= 3.24 and clang. GCC is rejected by the project
# itself (its ASan runtime livelocks on kernel 7.x hosts).
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"

if ! command -v cmake >/dev/null 2>&1; then
    echo "build: cmake not found — install cmake >= 3.24" >&2
    exit 1
fi

if ! cmake -S "$ROOT" -B "$BUILD_DIR" "$@"; then
    echo "build: configure failed — see the cmake error above." >&2
    echo "hint: if that error mentions a cache generated at another path" >&2
    echo "      (e.g. a build directory copied from another machine)," >&2
    echo "      remove it and re-run: rm -rf $BUILD_DIR" >&2
    exit 1
fi

cmake --build "$BUILD_DIR" -j

echo
echo "built: core library + tests in $BUILD_DIR"
echo "run the tests with: $BUILD_DIR/tests/barricade_tests"