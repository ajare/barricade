# ---------------------------------------------------------------------------
# barricade_scenario: character-differentiation scenario runner (SIM-038).
#
# A standalone CLI, not a Catch2 case: it builds the world described by a
# scenario file, runs it for the scenario's turn limit, and reports whether
# each assertion held. The format's document, loader and verdict evaluator are
# shared core seams (SIM-088: barricade/scenario/); what remains here is the
# world-build recipe and the run loop. It reuses editor_lib (blueprint
# load/rebuild) and barricade_test_support (SimHarness), so — like the editor —
# it is only configured under BARRICADE_BUILD_TOOLS.
# ---------------------------------------------------------------------------
add_executable(barricade_scenario
  main.cpp
  scenario_runner.cpp
)
target_include_directories(barricade_scenario PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(barricade_scenario PRIVATE
  barricade_core
  editor_lib
  barricade_test_support
)
target_compile_features(barricade_scenario PRIVATE cxx_std_20)

# ---------------------------------------------------------------------------
# CTest: one test per scenario file under tests/scenarios/. Each runs
# barricade_scenario, which exits 0 only when every assertion in that scenario
# held. The blueprint path inside a scenario is resolved relative to the
# scenario file, so the working directory does not matter.
#
# The glob is evaluated at configure time: after adding a scenario file,
# re-run cmake (or `cmake --fresh`) so the new test is registered.
# ---------------------------------------------------------------------------
set(BARRICADE_SCENARIO_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/scenarios)
file(GLOB BARRICADE_SCENARIO_FILES ${BARRICADE_SCENARIO_DIR}/*.json)
foreach(scenario_file ${BARRICADE_SCENARIO_FILES})
  get_filename_component(scenario_name ${scenario_file} NAME_WE)
  add_test(NAME scenario_${scenario_name}
    COMMAND barricade_scenario ${scenario_file})
endforeach()
