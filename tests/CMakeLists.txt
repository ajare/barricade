# ---------------------------------------------------------------------------
# barricade_test_support: test fixtures for the simulation test suites
# (SIM-007). Test-only code — never linked into production targets. This
# directory is the include root, so headers are included as
# "support/<name>.hpp". The library itself is Catch2-free; the Catch2 glue
# lives in support/harness_catch.hpp and is used by test files.
# ---------------------------------------------------------------------------
add_library(barricade_test_support STATIC
  support/sim_harness.cpp
)

target_include_directories(barricade_test_support PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(barricade_test_support PUBLIC barricade_core)

add_executable(barricade_tests
  test_main.cpp
  test_core_types.cpp
  test_entity_registry.cpp
  test_world_state.cpp
  test_scheduler.cpp
  test_event_bus.cpp
  test_random.cpp
  test_harness.cpp
  test_room_definitions.cpp
  test_doors.cpp
)

target_link_libraries(barricade_tests PRIVATE
  barricade_core
  barricade_test_support
  catch2
)

add_test(NAME barricade_tests COMMAND barricade_tests)