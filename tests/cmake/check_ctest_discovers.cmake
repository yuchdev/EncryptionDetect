# ctest_discovers_registered_tests: `ctest -N` must list at least one test.
execute_process(COMMAND ${CTEST_COMMAND} -N
    WORKING_DIRECTORY ${BUILD_DIR}
    OUTPUT_VARIABLE out RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "ctest -N failed (rc=${rc}):\n${out}")
endif()
string(REGEX MATCH "Total Tests: ([0-9]+)" _ "${out}")
if(NOT CMAKE_MATCH_1 OR CMAKE_MATCH_1 LESS 1)
    message(FATAL_ERROR "ctest -N lists no tests:\n${out}")
endif()
