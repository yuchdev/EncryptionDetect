# 02.2 deprecated_api_marked_deprecated: both probe targets must FAIL to compile, proving that
# ShannonEncryptionChecker::interrupt() and set_callback() carry [[deprecated]].
# Inputs: -DBUILD_DIR=<build dir> -DCMAKE_COMMAND_PATH=<cmake>
# On failure first check: the [[deprecated]] attributes in entropy/include/entropy/shannon_entropy.h
# and that tests/compile/deprecated_api.cpp still calls the function the probe names.
foreach(_probe deprecated_interrupt_probe deprecated_set_callback_probe)
    execute_process(
        COMMAND ${CMAKE_COMMAND_PATH} --build ${BUILD_DIR} --target ${_probe}
        RESULT_VARIABLE _rc
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err)
    if(_rc EQUAL 0)
        message(FATAL_ERROR "${_probe} compiled: the API is not marked [[deprecated]]")
    endif()
    if(NOT "${_out}${_err}" MATCHES "deprecated|4996")
        message(FATAL_ERROR "${_probe} failed for a reason other than deprecation:\n${_out}\n${_err}")
    endif()
endforeach()
