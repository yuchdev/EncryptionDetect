# Fails if any CLI/library source still references the removed Boost progress API.
# Inputs: -DSOURCE_DIR=<repo root>
# On failure first check: the file(s) listed in the error message.
set(_needles "boost/progress.hpp" "progress_display")
file(GLOB_RECURSE _files
    "${SOURCE_DIR}/entropy_calculator/*.cpp" "${SOURCE_DIR}/entropy_calculator/*.h"
    "${SOURCE_DIR}/entropy_calculator/*.txt"
    "${SOURCE_DIR}/entropy/*.cpp" "${SOURCE_DIR}/entropy/*.h" "${SOURCE_DIR}/entropy/*.txt")
list(LENGTH _files _n)
if(_n EQUAL 0)
    message(FATAL_ERROR "No sources found under ${SOURCE_DIR}; check is vacuous")
endif()
set(_bad "")
foreach(_f IN LISTS _files)
    file(READ "${_f}" _content)
    foreach(_needle IN LISTS _needles)
        string(FIND "${_content}" "${_needle}" _pos)
        if(NOT _pos EQUAL -1)
            list(APPEND _bad "${_f}: ${_needle}")
        endif()
    endforeach()
endforeach()
if(_bad)
    string(REPLACE ";" "\n  " _msg "${_bad}")
    message(FATAL_ERROR "Deprecated Boost progress API referenced:\n  ${_msg}")
endif()
