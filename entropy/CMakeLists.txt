set(TARGET entropy)

add_library(${TARGET})

target_include_directories(${TARGET}
PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_sources(${TARGET} 
PRIVATE 
    ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt
    ${CMAKE_CURRENT_SOURCE_DIR}/src/block_entropy.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/file_scanner.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/region_summary.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/shannon_entropy.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/block_entropy.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/byte_histogram.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/classifier.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/file_scanner.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/magic.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/region_summary.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/shannon_entropy.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/statistics.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/uint8_codecvt.h
)
