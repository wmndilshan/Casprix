# Splits a differential script into independent CTest entries: case i runs in
# shard i % SHARD_COUNT. Without SHARD_COUNT every case runs.
if(NOT DEFINED SHARD_COUNT)
    set(SHARD_COUNT 1)
endif()
if(NOT DEFINED SHARD_INDEX)
    set(SHARD_INDEX 0)
endif()
set_property(GLOBAL PROPERTY DIRECT_CASES 0)

# A macro, so return() leaves the calling function. `kind` counts the cases of
# that kind that this shard runs, see direct_cases_run.
macro(direct_shard_gate kind)
    get_property(_case GLOBAL PROPERTY DIRECT_CASES)
    math(EXPR _next "${_case} + 1")
    math(EXPR _owner "${_case} % ${SHARD_COUNT}")
    set_property(GLOBAL PROPERTY DIRECT_CASES ${_next})
    if(NOT _owner EQUAL SHARD_INDEX)
        return()
    endif()
    set_property(GLOBAL APPEND PROPERTY DIRECT_RUN_${kind} "${_case}")
endmacro()

# Fails unless this shard's `cells` is `each` per case of `kind`.
function(direct_check_cells kind cells each)
    get_property(run GLOBAL PROPERTY DIRECT_RUN_${kind})
    list(LENGTH run count)
    math(EXPR expected "${count} * ${each}")
    if(NOT cells EQUAL expected)
        message(FATAL_ERROR "${kind}: ${cells} cells for ${count} cases, expected ${expected}")
    endif()
endfunction()

# Fails if a case was added or lost without updating the script.
function(direct_check_total expected)
    get_property(total GLOBAL PROPERTY DIRECT_CASES)
    if(NOT total EQUAL expected)
        message(FATAL_ERROR "the script has ${total} cases, expected ${expected}")
    endif()
endfunction()
