cmake_minimum_required(VERSION 3.24)

# ---------------------------------------------------------------------------
# Compiler policy: barricade is built with clang, never GCC.
#
# GCC 12's AddressSanitizer runtime livelocks on kernel 7.x hosts (its
# DEADLYSIGNAL handler re-faults instead of reporting and exiting), which
# makes the sanitizer configuration unusable with GCC; clang's runtime is
# unaffected. The CMake presets (cmake --preset debug|release|asan|
# tools-debug) pin clang++-19; a bare configure defaults to it too. An
# explicitly requested non-clang compiler is rejected below.
# ---------------------------------------------------------------------------
if(NOT CMAKE_CXX_COMPILER)
  find_program(BARRICADE_CLANGXX NAMES clang++-19 clang++ REQUIRED)
  set(CMAKE_CXX_COMPILER "${BARRICADE_CLANGXX}"
      CACHE FILEPATH "C++ compiler (clang required; see compiler policy)" FORCE)
endif()

project(barricade
  VERSION 0.1.0
  DESCRIPTION "Strategic simulated survival systems"
  LANGUAGES CXX)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  message(FATAL_ERROR
    "barricade must be built with clang, not ${CMAKE_CXX_COMPILER_ID} "
    "(${CMAKE_CXX_COMPILER}). Configure with a CMake preset (e.g. "
    "`cmake --preset debug && cmake --build --preset debug`) or pass "
    "-DCMAKE_CXX_COMPILER=clang++-19. GCC is unsupported: its "
    "AddressSanitizer runtime livelocks on kernel 7.x hosts.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

add_compile_options(-Wall -Wextra)

# ---------------------------------------------------------------------------
# barricade_core: simulation core (platform-independent, no UI/rendering deps)
#
# Explicit source list; no globbing. Add new .cpp files here as they appear.
#
# SIM-088: the scenario format's shared seams (document, loader, verdict
# evaluator) live here — the format is a client-facing contract, so every
# client (the runner, the editor, future tools) consumes one site. The loader
# is the only JSON consumer, so nlohmann_json is a PUBLIC dependency of the
# core; the document header itself stays pure standard library.
# ---------------------------------------------------------------------------
add_library(barricade_core STATIC
  src/core/entity_registry.cpp
  src/scenario/scenario_evaluator.cpp
  src/scenario/scenario_loader.cpp
  src/world/action_executor.cpp
  src/world/blueprint.cpp
  src/world/character.cpp
  src/world/concealment.cpp
  src/world/decision_loop.cpp
  src/world/decision_diagnostics.cpp
  src/world/environment.cpp
  src/world/goap_planner.cpp
  src/world/communication.cpp
  src/world/knowledge.cpp
  src/world/movement.cpp
  src/world/navigation.cpp
  src/world/objective_instance.cpp
  src/world/objective_manager.cpp
  src/world/objective_generation.cpp
  src/world/objective_candidates.cpp
  src/world/objective_scoring.cpp
  src/world/objective_selection.cpp
  src/world/orders.cpp
  src/world/perception.cpp
  src/world/physical_condition.cpp
  src/world/plan_manager.cpp
  src/world/predicate_eval.cpp
  src/world/psychology.cpp
  src/world/relationship.cpp
  src/world/room.cpp
  src/world/simulation.cpp
  src/world/sound.cpp
  src/world/threat.cpp
  src/world/threat_objectives.cpp
  src/world/world_state.cpp
  src/world/scheduler.cpp
  src/world/event_bus.cpp
  src/world/random_service.cpp
)
target_include_directories(barricade_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(barricade_core PUBLIC entt nlohmann_json)
target_compile_features(barricade_core PUBLIC cxx_std_20)

# ---------------------------------------------------------------------------
# entt: vendored ECS library (module tree from tag v4.0.0, unmodified).
# See third_party/entt/VERSION and MANIFEST.sha256. Header-only consumption;
# entt's own CMake (min 3.28) is deliberately not used.
# ---------------------------------------------------------------------------
add_library(entt INTERFACE)
target_include_directories(entt INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/entt)
target_compile_features(entt INTERFACE cxx_std_20)

# ---------------------------------------------------------------------------
# Vendored Catch2 (single header, v2.13.10) in third_party/catch2.
# Nothing is fetched at build time.
# ---------------------------------------------------------------------------
add_library(catch2 INTERFACE)
target_include_directories(catch2 INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/catch2)

# ---------------------------------------------------------------------------
# Vendored nlohmann/json v3.11.3 (single header). See third_party/nlohmann/
# VERSION + the imgui MANIFEST.sha256 convention. Header-only consumption;
# included as <nlohmann/json.hpp>, so the include root is third_party/. This
# lives at the root (not under tools/) because the core's scenario loader and
# the blueprint editor consume it.
# ---------------------------------------------------------------------------
add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)
target_compile_features(nlohmann_json INTERFACE cxx_std_20)

# ---------------------------------------------------------------------------
# Desktop tooling (blueprint editor, issue #69). Default OFF keeps core,
# test and sanitizer builds hermetic: nothing under tools/ (imgui, GLFW,
# OpenGL) is ever configured unless the option is explicitly enabled.
# ---------------------------------------------------------------------------
option(BARRICADE_BUILD_TOOLS "Build desktop tooling (blueprint editor)" OFF)
if(BARRICADE_BUILD_TOOLS)
  add_subdirectory(tools/blueprint_editor)
endif()

enable_testing()
add_subdirectory(tests)

# ---------------------------------------------------------------------------
# barricade_scenario: character-differentiation scenario runner (SIM-038).
# Needs editor_lib (blueprint load/rebuild, from tools/) and
# barricade_test_support (SimHarness, from tests/), so it is configured only
# when the tools are enabled.
# ---------------------------------------------------------------------------
if(BARRICADE_BUILD_TOOLS)
  add_subdirectory(tools/scenario_runner)
endif()
