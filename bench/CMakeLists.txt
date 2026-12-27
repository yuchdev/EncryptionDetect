# Micro-benchmark (story 02.4). Included only when ENTROPY_BUILD_BENCH is ON.
# Links `entropy` only; std::filesystem is used by the bench alone.
add_executable(entropy_bench ${CMAKE_CURRENT_SOURCE_DIR}/bench.cpp)
set_target_properties(entropy_bench PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_link_libraries(entropy_bench PRIVATE entropy)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9.1)
    target_link_libraries(entropy_bench PRIVATE stdc++fs)
endif()
