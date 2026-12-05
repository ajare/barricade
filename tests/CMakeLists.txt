add_executable(barricade_tests
  test_main.cpp
  test_core_types.cpp
  test_entity_registry.cpp
  test_world_state.cpp
  test_scheduler.cpp
  test_event_bus.cpp
  test_random.cpp
)

target_link_libraries(barricade_tests PRIVATE
  barricade_core
  catch2
)

add_test(NAME barricade_tests COMMAND barricade_tests)