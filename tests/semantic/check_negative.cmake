# Negative semantic test helper.
# Requires: CASPRIX_EXE, SOURCE_FILE, EXPECT_REGEX, optional EXTRA_ARGS
if(NOT CASPRIX_EXE OR NOT SOURCE_FILE OR NOT EXPECT_REGEX)
    message(FATAL_ERROR "CASPRIX_EXE, SOURCE_FILE, and EXPECT_REGEX are required")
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

if(_rc EQUAL 0)
    message(FATAL_ERROR
        "Expected compilation failure for ${SOURCE_FILE}, but exit code was 0.\nOutput:\n${_combined}")
endif()

string(REGEX MATCH "${EXPECT_REGEX}" _matched "${_combined}")
if(NOT _matched)
    message(FATAL_ERROR
        "Expected diagnostic matching /${EXPECT_REGEX}/ for ${SOURCE_FILE}.\n"
        "Exit=${_rc}\nOutput:\n${_combined}")
endif()

message(STATUS "OK negative test ${SOURCE_FILE} (exit ${_rc})")
