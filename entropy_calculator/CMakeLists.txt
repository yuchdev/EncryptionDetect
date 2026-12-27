set(TARGET entropy_calculator)

find_package(Boost ${BOOST_MIN_VERSION} COMPONENTS program_options filesystem REQUIRED)

add_executable(${TARGET})

target_include_directories(${TARGET} 
PRIVATE 
    ${Boost_INCLUDE_DIRS} 
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_sources(${TARGET} 
PRIVATE 
    ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt
    ${CMAKE_CURRENT_SOURCE_DIR}/src/command_line_parser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/batch_fs.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/random_distributions.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/command_line_parser.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/random_distributions.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/progress.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/cancel_handler.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/size_parser.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/block_table.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/report.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/report_text.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/report_json.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/report_renderer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/report_scan.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/batch_options.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/glob.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/batch_fs.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/batch_row.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/batch_walker.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/batch_scan.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/batch_text.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/file_list.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/${TARGET}/stdin_scan.h
)

target_link_libraries(${TARGET}
PRIVATE
    ${Boost_LIBRARIES}
    entropy
    Threads::Threads
)

add_dependencies(${TARGET} entropy)
