# 02.3 checker_public_header_has_no_boost_include.
# Preprocesses each public library header with ONLY the library include dir (no Boost include
# directory) and fails if the transitive include list mentions boost, or if preprocessing fails.
# Inputs: -DCXX=<compiler> -DINCLUDE_DIR=<entropy/include> -DWORK_DIR=<scratch dir> [-DMSVC_MODE=ON]
# On failure first check: an #include <boost/...> added to a header under entropy/include/entropy.
file(MAKE_DIRECTORY ${WORK_DIR})
foreach(_hdr shannon_entropy.h byte_histogram.h file_scanner.h block_entropy.h region_summary.h statistics.h magic.h classifier.h)
    set(_tu ${WORK_DIR}/hdrprobe_${_hdr}.cpp)
    file(WRITE ${_tu} "#include <entropy/${_hdr}>\n")
    if(MSVC_MODE)
        set(_args /nologo /std:c++17 /showIncludes /EP /I${INCLUDE_DIR} ${_tu})
    else()
        set(_args -std=c++17 -M -I${INCLUDE_DIR} ${_tu})
    endif()
    execute_process(COMMAND ${CXX} ${_args}
        RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "${_hdr}: preprocessing failed (rc=${_rc}):\n${_out}\n${_err}")
    endif()
    if("${_out}${_err}" MATCHES "[/\\\\][Bb][Oo][Oo][Ss][Tt][/\\\\]")
        message(FATAL_ERROR "${_hdr} transitively includes a Boost header:\n${_out}${_err}")
    endif()
endforeach()
