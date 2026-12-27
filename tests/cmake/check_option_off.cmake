# tests_not_built_when_option_off: configuring with -DENTROPY_BUILD_TESTS=OFF
# must produce no test targets, and `ctest -N` must list none.
file(REMOVE_RECURSE ${WORK_DIR})
file(MAKE_DIRECTORY ${WORK_DIR})

set(args -DENTROPY_BUILD_TESTS=OFF)
if(BOOST_ROOT_ARG)
    list(APPEND args -DMY_BOOST_DIR=${BOOST_ROOT_ARG})
endif()
if(PREFIX_PATH_ARG)
    list(APPEND args -DCMAKE_PREFIX_PATH=${PREFIX_PATH_ARG})
endif()

execute_process(COMMAND ${CMAKE_COMMAND_PATH} ${args} ${SOURCE_DIR}
    WORKING_DIRECTORY ${WORK_DIR}
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "configure with tests OFF failed (rc=${rc}):\n${out}\n${err}")
endif()

execute_process(COMMAND ${CTEST_COMMAND} -N
    WORKING_DIRECTORY ${WORK_DIR}
    OUTPUT_VARIABLE out RESULT_VARIABLE rc)
if(NOT out MATCHES "Total Tests: 0")
    message(FATAL_ERROR "expected no tests with option OFF:\n${out}")
endif()

if(EXISTS ${WORK_DIR}/tests)
    message(FATAL_ERROR "tests/ build directory exists with option OFF")
endif()
