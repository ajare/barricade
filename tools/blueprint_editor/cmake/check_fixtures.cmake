# Run blueprint_editor --check over every fixture JSON.
# Invoked via: cmake -DBINARY=... -DFIXTURE_DIR=... -P check_fixtures.cmake
# Exits non-zero if any fixture fails to check (CI smoke test).

file(GLOB FIXTURES "${FIXTURE_DIR}/*.json")
list(SORT FIXTURES)

if(NOT FIXTURES)
  message(FATAL_ERROR "no fixtures found in ${FIXTURE_DIR}")
endif()

set(FAILED 0)
foreach(FIXTURE IN LISTS FIXTURES)
  message(STATUS "checking ${FIXTURE}")
  execute_process(
    COMMAND "${BINARY}" --check "${FIXTURE}"
    RESULT_VARIABLE RESULT
    OUTPUT_VARIABLE OUTPUT
    ERROR_VARIABLE ERROR_OUTPUT
  )
  if(NOT RESULT EQUAL 0)
    math(EXPR FAILED "${FAILED} + 1")
    message(WARNING "check failed (${RESULT}):\n${OUTPUT}\n${ERROR_OUTPUT}")
  else()
    message(STATUS "  ok")
  endif()
endforeach()

if(FAILED GREATER 0)
  message(FATAL_ERROR "${FAILED} fixture(s) failed --check")
endif()
message(STATUS "all ${FIXTURES} fixtures check clean")