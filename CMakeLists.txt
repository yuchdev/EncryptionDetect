cmake_minimum_required(VERSION 3.12)
project(entropy_calculator CXX)

set(BOOST_MIN_VERSION "1.61.0")
set(Boost_ADDITIONAL_VERSIONS "1.61.0" "1.61")
set(Boost_USE_STATIC_LIBS ON)
set(BOOST_ROOT ${MY_BOOST_DIR})

# Turn on -fPIC -fPIE
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Use Visual Studio folders
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# Require Boost and threade (pthread) support
find_package(Boost ${BOOST_MIN_VERSION} REQUIRED)
find_package(Threads REQUIRED)

if(${CMAKE_CXX_COMPILER_ID} STREQUAL "Clang")
    message("UNIX congiguration, Clang")
    set(CMAKE_CXX_FLAGS "-stdlib=libc++")
elseif(${CMAKE_COMPILER_IS_GNUCXX})
    message("UNIX congiguration, GCC")
elseif(${WIN32})
    message("Windows configuraion")
    set(CMAKE_CXX_FLAGS "/EHsc")
    set(MY_BOOST_DIR ${WINDOWS_BOOST_DIR})
    add_definitions(-D_SCL_SECURE_NO_WARNINGS)
endif()

# Sanitizer builds (05.3): ENTROPY_SANITIZE=thread | address,undefined (also: address, undefined). ThreadSanitizer
# cannot be combined with the address/undefined family (configure error). The flags apply to every target of
# the tree (library, CLI and tests), so the CLI the tests spawn is instrumented as well. -Werror is kept.
set(ENTROPY_SANITIZE "" CACHE STRING "Sanitizers to build with: thread, or a comma list of address,undefined")
if(ENTROPY_SANITIZE)
    string(REPLACE "," ";" _entropy_san_list "${ENTROPY_SANITIZE}")
    foreach(_san IN LISTS _entropy_san_list)
        if(NOT _san MATCHES "^(thread|address|undefined)$")
            message(FATAL_ERROR "ENTROPY_SANITIZE: unknown sanitizer '${_san}' (use thread, or address,undefined)")
        endif()
    endforeach()
    if("thread" IN_LIST _entropy_san_list AND ("address" IN_LIST _entropy_san_list OR "undefined" IN_LIST _entropy_san_list))
        message(FATAL_ERROR "ENTROPY_SANITIZE: 'thread' cannot be combined with 'address'/'undefined'")
    endif()
    if(MSVC)
        message(FATAL_ERROR "ENTROPY_SANITIZE is only supported with GCC/Clang")
    endif()
    add_compile_options(-fsanitize=${ENTROPY_SANITIZE} -O1 -g -fno-omit-frame-pointer -Wall -Wextra -Werror)
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=${ENTROPY_SANITIZE}")
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -fsanitize=${ENTROPY_SANITIZE}")
endif()

add_subdirectory(entropy)
add_subdirectory(entropy_calculator)

option(ENTROPY_BUILD_BENCH "Build the throughput micro-benchmark (manual, not run in CI)" OFF)
if(ENTROPY_BUILD_BENCH)
    add_subdirectory(bench)
endif()

option(ENTROPY_BUILD_TESTS "Build tests" ON)
if(ENTROPY_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()


