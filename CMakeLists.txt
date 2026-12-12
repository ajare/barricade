cmake_minimum_required(VERSION 3.24)

project(barricade
  VERSION 0.1.0
  DESCRIPTION "Strategic simulated survival systems"
  LANGUAGES CXX)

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
# ---------------------------------------------------------------------------
add_library(barricade_core STATIC
  src/core/entity_registry.cpp
  src/world/blueprint.cpp
  src/world/character.cpp
  src/world/environment.cpp
  src/world/movement.cpp
  src/world/navigation.cpp
  src/world/room.cpp
  src/world/world_state.cpp
  src/world/scheduler.cpp
  src/world/event_bus.cpp
  src/world/random_service.cpp
)
target_include_directories(barricade_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(barricade_core PUBLIC entt)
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