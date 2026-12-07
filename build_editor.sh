#!/bin/sh
# Compile the blueprint editor (issue #69 tooling).
#
# Configures the project with BARRICADE_BUILD_TOOLS=ON and builds. The
# build directory defaults to build-tools/; override with BUILD_DIR:
#
#   BUILD_DIR=/tmp/be ./build_editor.sh
#
# Extra arguments are forwarded to the cmake configure step, e.g. a
# source-built GLFW prefix (README, "GLFW and NFD dependencies"):
#
#   ./build_editor.sh -DCMAKE_PREFIX_PATH=$HOME/.local
#
# Requirements: cmake >= 3.24, a C++20 compiler, system GLFW, and the
# NFD backend libraries (GTK+ 3 dev headers, or -DNFD_PORTAL=ON for the
# D-Bus portal backend; libwayland-dev for Wayland window parenting).
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-tools}"

if ! command -v cmake >/dev/null 2>&1; then
    echo "build_editor: cmake not found — install cmake >= 3.24" >&2
    exit 1
fi

if ! cmake -S "$ROOT" -B "$BUILD_DIR" -DBARRICADE_BUILD_TOOLS=ON "$@"; then
    echo "build_editor: configure failed — see the cmake error above." >&2
    echo "hint: if that error mentions a cache generated at another path" >&2
    echo "      (e.g. a build directory copied from another machine)," >&2
    echo "      remove it and re-run: rm -rf $BUILD_DIR" >&2
    exit 1
fi

cmake --build "$BUILD_DIR" -j

echo
echo "blueprint editor built: $BUILD_DIR/tools/blueprint_editor/blueprint_editor"
echo "verify with: $BUILD_DIR/tests/barricade_tests \"[editor]\" &&"
echo "             cmake --build $BUILD_DIR --target check_fixtures"