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
# SIM-001 is header-only. When implementation sources are added under src/,
# switch this to:
#   add_library(barricade_core STATIC src/....cpp)
# and list every source file explicitly (no globbing).
# ---------------------------------------------------------------------------
add_library(barricade_core INTERFACE)
target_include_directories(barricade_core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(barricade_core INTERFACE cxx_std_20)

# ---------------------------------------------------------------------------
# Vendored Catch2 (single header, v2.13.10) in third_party/catch2.
# Nothing is fetched at build time.
# ---------------------------------------------------------------------------
add_library(catch2 INTERFACE)
target_include_directories(catch2 INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/catch2)

enable_testing()
add_subdirectory(tests)