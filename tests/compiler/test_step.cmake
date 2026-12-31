# test_step(<limit in seconds> <command> [<argument>...])
#
# Runs one command in WORKING_DIRECTORY and sets STEP_RESULT, STEP_OUT, STEP_ERR
# and STEP_REPORT. The report is for failure messages: the command, how it
# ended, how long it took and what it printed.
function(test_step limit)
    string(TIMESTAMP started "%s" UTC)
    execute_process(COMMAND ${ARGN}
        WORKING_DIRECTORY "${WORKING_DIRECTORY}"
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT ${limit})
    string(TIMESTAMP ended "%s" UTC)
    math(EXPR seconds "${ended} - ${started}")
    string(REPLACE ";" " " command "${ARGN}")
    set(STEP_RESULT "${result}" PARENT_SCOPE)
    set(STEP_OUT "${out}" PARENT_SCOPE)
    set(STEP_ERR "${err}" PARENT_SCOPE)
    set(STEP_REPORT "command: ${command}\nresult: ${result} after ${seconds} s (limit ${limit} s)\n${err}\n${out}"
        PARENT_SCOPE)
endfunction()
