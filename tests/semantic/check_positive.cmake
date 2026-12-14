# Positive semantic/MIR check helper.
# Requires: CASPRIX_EXE, SOURCE_FILE, optional EXTRA_ARGS
if(NOT CASPRIX_EXE OR NOT SOURCE_FILE)
    message(FATAL_ERROR "CASPRIX_EXE and SOURCE_FILE are required")
endif()

set(_args ${EXTRA_ARGS})
execute_process(
    COMMAND "${CASPRIX_EXE}" ${_args} --check-only "${SOURCE_FILE}"
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE _err
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE
)
set(_combined "${_out}\n${_err}")

if(NOT _rc EQUAL 0)
    message(FATAL_ERROR
        "Expected success for ${SOURCE_FILE}, exit=${_rc}.\nOutput:\n${_combined}")
endif()

message(STATUS "OK positive test ${SOURCE_FILE}")
