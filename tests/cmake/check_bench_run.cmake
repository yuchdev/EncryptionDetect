# 02.4 run checks (counts/format only, never thresholds). Inputs: MODE
# (output|tmpfile|seed|readme), BENCH_EXE, WORK_DIR, README.
#   output : stdout has exactly two MiB_per_s lines in the stable format, one per figure.
#   tmpfile: a private ENTROPY_BENCH_TMPDIR is empty after the run (temp file removed).
#   seed   : two runs print the same seed and the same data fingerprint.
#   readme : README mentions ENTROPY_BUILD_BENCH, the run command and a reference line.
if(MODE STREQUAL "readme")
    file(READ ${README} text)
    foreach(needle "ENTROPY_BUILD_BENCH" "entropy_bench" "Reference numbers")
        string(FIND "${text}" "${needle}" pos)
        if(pos EQUAL -1)
            message(FATAL_ERROR "README.md does not mention '${needle}'")
        endif()
    endforeach()
    if(NOT text MATCHES "byte_histogram_update_MiB_per_s: [0-9]+\\.[0-9]" OR
       NOT text MATCHES "file_scan_MiB_per_s: [0-9]+\\.[0-9]" OR
       NOT text MATCHES "CPU: [^\n]+")
        message(FATAL_ERROR "README.md lacks reference numbers with a named CPU")
    endif()
    return()
endif()

file(REMOVE_RECURSE ${WORK_DIR})
file(MAKE_DIRECTORY ${WORK_DIR})

function(run_bench out_var)
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E env
            ENTROPY_BENCH_MIB=4 ENTROPY_BENCH_REPEATS=2 ENTROPY_BENCH_TMPDIR=${WORK_DIR}
            ${BENCH_EXE}
        OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "bench failed (rc=${rc}):\n${out}\n${err}")
    endif()
    set(${out_var} "${out}" PARENT_SCOPE)
endfunction()

run_bench(out1)

if(MODE STREQUAL "output")
    string(REGEX MATCHALL "[^\n]*MiB_per_s[^\n]*" lines "${out1}")
    list(LENGTH lines n)
    if(NOT n EQUAL 2)
        message(FATAL_ERROR "expected exactly 2 MiB_per_s lines, got ${n}:\n${out1}")
    endif()
    if(NOT out1 MATCHES "(^|\n)byte_histogram_update_MiB_per_s: [0-9]+\\.[0-9]\n")
        message(FATAL_ERROR "bad/missing update line:\n${out1}")
    endif()
    if(NOT out1 MATCHES "\nfile_scan_MiB_per_s: [0-9]+\\.[0-9]\n")
        message(FATAL_ERROR "bad/missing file-scan line:\n${out1}")
    endif()
elseif(MODE STREQUAL "tmpfile")
    file(GLOB left ${WORK_DIR}/*)
    if(left)
        message(FATAL_ERROR "temporary file(s) left behind: ${left}")
    endif()
elseif(MODE STREQUAL "seed")
    run_bench(out2)
    foreach(key seed data_fingerprint)
        string(REGEX MATCH "(^|\n)${key}: [0-9a-f]+\n" a "${out1}")
        string(REGEX MATCH "(^|\n)${key}: [0-9a-f]+\n" b "${out2}")
        if(a STREQUAL "" OR NOT a STREQUAL b)
            message(FATAL_ERROR "'${key}' missing or differs between runs: '${a}' vs '${b}'")
        endif()
    endforeach()
else()
    message(FATAL_ERROR "unknown MODE ${MODE}")
endif()
