# 02.4 build checks. Inputs: MODE (off|on), SOURCE_DIR, WORK_DIR, CMAKE_COMMAND_PATH,
# optional BOOST_ROOT_ARG / PREFIX_PATH_ARG.
#   off: configure with defaults -> ENTROPY_BUILD_BENCH is OFF and no bench target exists.
#   on : configure with -DENTROPY_BUILD_BENCH=ON and build the entropy_bench target.
file(REMOVE_RECURSE ${WORK_DIR})
file(MAKE_DIRECTORY ${WORK_DIR})

set(args -DENTROPY_BUILD_TESTS=OFF)
if(BOOST_ROOT_ARG)
    list(APPEND args -DMY_BOOST_DIR=${BOOST_ROOT_ARG})
endif()
if(PREFIX_PATH_ARG)
    list(APPEND args -DCMAKE_PREFIX_PATH=${PREFIX_PATH_ARG})
endif()
if(MODE STREQUAL "on")
    list(APPEND args -DENTROPY_BUILD_BENCH=ON -DCMAKE_BUILD_TYPE=Release)
endif()

execute_process(COMMAND ${CMAKE_COMMAND_PATH} ${args} ${SOURCE_DIR}
    WORKING_DIRECTORY ${WORK_DIR}
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "configure (${MODE}) failed (rc=${rc}):\n${out}\n${err}")
endif()

file(STRINGS ${WORK_DIR}/CMakeCache.txt cache_line REGEX "^ENTROPY_BUILD_BENCH:")
if(MODE STREQUAL "off")
    if(NOT cache_line MATCHES "=OFF$")
        message(FATAL_ERROR "ENTROPY_BUILD_BENCH must default to OFF, got: '${cache_line}'")
    endif()
    if(EXISTS ${WORK_DIR}/bench)
        message(FATAL_ERROR "bench/ build directory exists with the option OFF")
    endif()
    execute_process(COMMAND ${CMAKE_COMMAND_PATH} --build ${WORK_DIR} --target entropy_bench
        OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
    if(rc EQUAL 0)
        message(FATAL_ERROR "entropy_bench target exists with the option OFF")
    endif()
else()
    if(NOT cache_line MATCHES "=ON$")
        message(FATAL_ERROR "ENTROPY_BUILD_BENCH not ON: '${cache_line}'")
    endif()
    execute_process(COMMAND ${CMAKE_COMMAND_PATH} --build ${WORK_DIR} --target entropy_bench
        OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "building entropy_bench failed (rc=${rc}):\n${out}\n${err}")
    endif()
    if(NOT EXISTS ${WORK_DIR}/bench/entropy_bench)
        message(FATAL_ERROR "entropy_bench executable not found in ${WORK_DIR}/bench")
    endif()
endif()
