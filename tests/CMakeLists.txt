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
  test_characters.cpp
  test_threats.cpp
  test_threat_perception.cpp
  test_threat_knowledge.cpp
  test_threat_objectives.cpp
  test_threat_planning.cpp
  test_threat_attacks.cpp
  test_hiding.cpp
  test_attributes.cpp
  test_attribute_modifiers.cpp
  test_personality.cpp
  test_physical_condition.cpp
  test_psychology.cpp
  test_group_psychology.cpp
  test_communication.cpp
  test_relationships.cpp
  test_psychological_modifiers.cpp
  test_movement.cpp
  test_navigation.cpp
  test_orders.cpp
  test_objective_definitions.cpp
  test_objective_instances.cpp
  test_objective_manager.cpp
  test_objective_generation.cpp
  test_objective_candidates.cpp
  test_objective_scoring.cpp
  test_objective_selection.cpp
  test_decision_loop.cpp
  test_decision_diagnostics.cpp
  test_action_definitions.cpp
  test_goap_planner.cpp
  test_plan_manager.cpp
  test_action_execution.cpp
  test_perception.cpp
  test_knowledge.cpp
  test_sound.cpp
  test_simulation.cpp
  test_scenario_format.cpp
)

# SIM-088: the scenario format's guards run in the ungated default build —
# the format is core, so the loader/evaluator tests need no tools enabled.
target_compile_definitions(barricade_tests PRIVATE
  BARRICADE_SCENARIO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenarios"
)

target_link_libraries(barricade_tests PRIVATE
  barricade_core
  barricade_test_support
  catch2
)

# ---------------------------------------------------------------------------
# Issue #69: the [editor] suite. Only built when the tools are enabled,
# because the tests link editor_lib; with BARRICADE_BUILD_TOOLS=OFF the
# core test target is byte-for-byte what it was before (acceptance
# criterion 1: default build unaffected).
# ---------------------------------------------------------------------------
if(BARRICADE_BUILD_TOOLS)
  target_sources(barricade_tests PRIVATE
    test_editor.cpp
    test_editor_fixtures.cpp
    test_editor_paths.cpp
    test_editor_turns.cpp
    test_sim_session.cpp
    # SIM-090: the CLI runner's run loop, linked into the tests so the
    # parity cases can compare the session's run against the runner's on
    # the same document (bit-identical verdicts are the acceptance
    # criterion). main() lives in main.cpp and stays out of the test
    # target.
    ${CMAKE_CURRENT_SOURCE_DIR}/../tools/scenario_runner/scenario_runner.cpp
  )
  target_include_directories(barricade_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../tools/scenario_runner
  )
  target_link_libraries(barricade_tests PRIVATE editor_lib)
  target_compile_definitions(barricade_tests PRIVATE
    BARRICADE_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/blueprints"
  )
endif()

add_test(NAME barricade_tests COMMAND barricade_tests)