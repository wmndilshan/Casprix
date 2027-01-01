# Shared runner for the managed-memory regression scripts.
#
#   managed_case(name source exit_code)   positive program, every MIR backend
#   managed_case(... NO_DIRECT)           same, but direct native must refuse it
#   managed_case(... LEGACY)              same, and the legacy AST backend agrees
#   managed_legacy(name source exit_code) positive program, legacy AST backend
#   managed_reject(name source regex)     must fail semantic analysis
#   managed_reject_lowering(name source regex)  must fail in every MIR backend
#   managed_trap(name source regex)       must abort at run time with a message
#
# A positive program runs on CVM, direct native (register allocated and
# spill-all) and MIR-to-C, each at -O0 and -O2. Every cell checks the exit
# code and that the program released everything it allocated: `unreclaimed` is
# counted before runtime teardown, so a missing release cannot hide there.
#
# Sharding: case i runs in shard i % SHARD_COUNT, so one script can be split
# into independent CTest entries. Without SHARD_COUNT every case runs.
if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing managed regression arguments")
endif()
cmake_policy(SET CMP0057 NEW) # if(IN_LIST)
include("${CMAKE_CURRENT_LIST_DIR}/test_step.cmake")
set(WORKING_DIRECTORY "${SOURCE_ROOT}")
# The legacy backend does not release every temporary and replaced array element
# (docs/development/current-state.md). A sanitizer build still has to report its
# memory errors, so only leak detection is turned off for these programs.
set(LEGACY_RUN_ENV "ASAN_OPTIONS=detect_leaks=0")
if(NOT DEFINED SHARD_COUNT)
    set(SHARD_COUNT 1)
endif()
if(NOT DEFINED SHARD_INDEX)
    set(SHARD_INDEX 0)
endif()
if(SHARD_COUNT LESS 1 OR SHARD_INDEX LESS 0 OR NOT SHARD_INDEX LESS SHARD_COUNT)
    message(FATAL_ERROR "invalid shard ${SHARD_INDEX}/${SHARD_COUNT}")
endif()
file(MAKE_DIRECTORY "${OUTPUT_DIR}")
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
else()
    set(EXE_SUFFIX "")
endif()
set_property(GLOBAL PROPERTY CASPRIX_CASE_INDEX 0)

# A macro, so return() leaves the calling function.
macro(managed_shard_gate)
    get_property(_case_index GLOBAL PROPERTY CASPRIX_CASE_INDEX)
    math(EXPR _case_next "${_case_index} + 1")
    set_property(GLOBAL PROPERTY CASPRIX_CASE_INDEX ${_case_next})
    math(EXPR _case_shard "${_case_index} % ${SHARD_COUNT}")
    if(NOT _case_shard EQUAL SHARD_INDEX)
        return()
    endif()
endmacro()

# Checks the run of the last test_step. `tag` names the statistics line of the runtime.
function(managed_check_run cell tag expect)
    if(NOT "${STEP_RESULT}" STREQUAL "${expect}")
        message(FATAL_ERROR "${cell} did not return ${expect}\n${STEP_REPORT}")
    endif()
    if(STEP_ERR MATCHES "unreclaimed=[1-9]")
        message(FATAL_ERROR "${cell} leaked managed objects\n${STEP_REPORT}")
    endif()
    if(tag STREQUAL "CVM_ARC_STATS" AND
       NOT STEP_ERR MATCHES "CVM_ARC_STATS live_objects=0 .*unreclaimed=0")
        message(FATAL_ERROR "${cell} reported no clean statistics\n${STEP_REPORT}")
    endif()
    # A native program that never makes an object prints no statistics.
    if(DEFINED MANAGED_ALLOCATIONS AND
       (STEP_ERR MATCHES "${tag}" OR NOT MANAGED_ALLOCATIONS EQUAL 0) AND
       NOT STEP_ERR MATCHES "${tag} [^\n]*allocations=${MANAGED_ALLOCATIONS}[^0-9]")
        message(FATAL_ERROR "${cell} did not make ${MANAGED_ALLOCATIONS} objects\n${STEP_REPORT}")
    endif()
    if(STEP_ERR MATCHES "LeakSanitizer|detected memory leaks|AddressSanitizer")
        message(FATAL_ERROR "${cell} reported a sanitizer error\n${STEP_REPORT}")
    endif()
endfunction()

# Compiles with the given compiler flags (ARGN), runs, and checks one native cell.
function(managed_native_cell cell base input expect spill)
    test_step(180 "${CMAKE_COMMAND}" -E env "CASPRIX_DIRECT_SPILL_ALL=${spill}"
        "${CASPRIX_EXE}" ${ARGN} -o "${base}" "${input}")
    if(NOT "${STEP_RESULT}" STREQUAL "0")
        message(FATAL_ERROR "${cell} failed to compile\n${STEP_REPORT}")
    endif()
    set(run_env "CASPRIX_NATIVE_ARC_STATS=1")
    if("--legacy-backend" IN_LIST ARGN)
        list(APPEND run_env "${LEGACY_RUN_ENV}")
    endif()
    test_step(30 "${CMAKE_COMMAND}" -E env ${run_env} "${base}${EXE_SUFFIX}")
    managed_check_run("${cell}" NATIVE_ARC_STATS "${expect}")
endfunction()

function(managed_case name source expect)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        set(opt "--opt-level=${level}")
        test_step(60 "${CMAKE_COMMAND}" -E env "CASPRIX_CVM_ARC_STATS=1"
            "${CASPRIX_EXE}" --execute ${opt} "${input}")
        managed_check_run("${name} CVM O${level}" CVM_ARC_STATS "${expect}")

        set(base "${OUTPUT_DIR}/${name}_o${level}")
        managed_native_cell("${name} --native O${level}" "${base}_native" "${input}"
            "${expect}" 0 --native ${opt})
        if("LEGACY" IN_LIST ARGN)
            managed_native_cell("${name} legacy O${level}" "${base}_legacy" "${input}"
                "${expect}" 0 --legacy-backend ${opt})
        endif()
        if("NO_DIRECT" IN_LIST ARGN)
            execute_process(COMMAND "${CASPRIX_EXE}" --mir-native-direct ${opt}
                    -o "${base}_direct" "${input}"
                WORKING_DIRECTORY "${SOURCE_ROOT}"
                RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET TIMEOUT 60)
            if(rc EQUAL 0)
                message(FATAL_ERROR "${name} is now supported by direct native: drop NO_DIRECT")
            endif()
            continue()
        endif()
        managed_native_cell("${name} direct O${level}" "${base}_direct" "${input}"
            "${expect}" 0 --mir-native-direct ${opt})
        if(NOT "NO_SPILL" IN_LIST ARGN) # The frame would be too large
            managed_native_cell("${name} spill-all O${level}" "${base}_spill" "${input}"
                "${expect}" 1 --mir-native-direct ${opt})
        endif()
    endforeach()
endfunction()

# For programs that only the legacy backend supports or that test its own rules.
function(managed_legacy name source expect)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        managed_native_cell("${name} legacy O${level}" "${OUTPUT_DIR}/${name}_o${level}"
            "${input}" "${expect}" 0 --legacy-backend --opt-level=${level})
    endforeach()
endfunction()

function(managed_reject name source expect_regex)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    execute_process(COMMAND "${CASPRIX_EXE}" --check-only "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 30)
    # 65 is a reported error. A crash or a hang after the message is not one.
    if(NOT "${rc}" STREQUAL "65")
        message(FATAL_ERROR "${name}: expected exit code 65, got ${rc}:\n${errv}\n${outv}")
    endif()
    if(NOT "${outv}${errv}" MATCHES "${expect_regex}")
        message(FATAL_ERROR "${name} missing diagnostic '${expect_regex}':\n${errv}\n${outv}")
    endif()
endfunction()

# For forms only the legacy backend refuses; the MIR backends support them.
function(managed_reject_legacy name source expect_regex)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/${name}.cpx")
    set(output "${OUTPUT_DIR}/${name}_legacy")
    file(WRITE "${input}" "${source}\n")
    file(REMOVE "${output}${EXE_SUFFIX}")
    execute_process(COMMAND "${CASPRIX_EXE}" --legacy-backend -o "${output}" "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(rc EQUAL 0 OR EXISTS "${output}${EXE_SUFFIX}")
        message(FATAL_ERROR "${name} was accepted by the legacy backend")
    endif()
    if(NOT "${outv}${errv}" MATCHES "${expect_regex}")
        message(FATAL_ERROR "${name} legacy missing '${expect_regex}':\n${errv}\n${outv}")
    endif()
endfunction()

# Compares what a program prints on every backend at both levels. NO_DIRECT as
# in managed_case; NO_LEGACY for what the legacy backend does not have.
function(managed_print name source expect)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        foreach(mode IN ITEMS --execute --native --mir-native-direct --legacy-backend)
            set(cell "${name} ${mode} O${level}")
            if((mode STREQUAL "--mir-native-direct" AND "NO_DIRECT" IN_LIST ARGN) OR
               (mode STREQUAL "--legacy-backend" AND "NO_LEGACY" IN_LIST ARGN))
                continue()
            endif()
            if(mode STREQUAL "--execute")
                set(command "${CASPRIX_EXE}" --execute --opt-level=${level} "${input}")
            else()
                set(base "${OUTPUT_DIR}/${name}_o${level}${mode}")
                execute_process(COMMAND "${CASPRIX_EXE}" ${mode} --opt-level=${level}
                        -o "${base}" "${input}"
                    WORKING_DIRECTORY "${SOURCE_ROOT}"
                    RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
                if(NOT rc EQUAL 0)
                    message(FATAL_ERROR "${cell} failed to compile (${rc}):\n${errv}\n${outv}")
                endif()
                set(command "${base}${EXE_SUFFIX}")
                if(mode STREQUAL "--legacy-backend")
                    set(command "${CMAKE_COMMAND}" -E env "${LEGACY_RUN_ENV}" ${command})
                endif()
            endif()
            execute_process(COMMAND ${command}
                WORKING_DIRECTORY "${SOURCE_ROOT}" ENCODING UTF8
                RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 30)
            string(REPLACE "\r" "" outv "${outv}")
            string(REGEX REPLACE "  Prepared MIR:[^\n]*\n" "" outv "${outv}")
            if(NOT rc EQUAL 0 OR NOT outv STREQUAL "${expect}")
                message(FATAL_ERROR "${cell} (rc=${rc}) printed:\n${outv}\nexpected:\n${expect}\n${errv}")
            endif()
        endforeach()
    endforeach()
endfunction()

# For forms the front end accepts but MIR lowering refuses. The default native
# compiler is not consulted: it may support the form in its own way.
function(managed_reject_lowering name source expect_regex)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(mode IN ITEMS --execute --mir-native-direct --native)
        set(output "${OUTPUT_DIR}/${name}${mode}")
        file(REMOVE "${output}${EXE_SUFFIX}")
        set(output_args -o "${output}")
        if(mode STREQUAL "--execute")
            set(output_args)
        endif()
        execute_process(COMMAND "${CASPRIX_EXE}" ${mode} ${output_args} "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
        if(rc EQUAL 0 OR EXISTS "${output}${EXE_SUFFIX}")
            message(FATAL_ERROR "${name} was accepted by ${mode}")
        endif()
        if(NOT "${outv}${errv}" MATCHES "${expect_regex}")
            message(FATAL_ERROR "${name} ${mode} missing '${expect_regex}':\n${errv}\n${outv}")
        endif()
    endforeach()
endfunction()

function(managed_trap name source expect_regex)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        foreach(mode IN ITEMS --execute --native --mir-native-direct)
            set(cell "${name} ${mode} O${level}")
            set(command "${CASPRIX_EXE}" --execute --opt-level=${level} "${input}")
            if(NOT mode STREQUAL "--execute")
                set(base "${OUTPUT_DIR}/${name}_o${level}${mode}")
                execute_process(COMMAND "${CASPRIX_EXE}" ${mode} --opt-level=${level}
                        -o "${base}" "${input}"
                    WORKING_DIRECTORY "${SOURCE_ROOT}"
                    RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
                if(NOT rc EQUAL 0)
                    message(FATAL_ERROR "${cell} compile failed (${rc}):\n${errv}\n${outv}")
                endif()
                set(command "${base}${EXE_SUFFIX}")
            endif()
            execute_process(COMMAND ${command}
                WORKING_DIRECTORY "${SOURCE_ROOT}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
            if(rc EQUAL 0 OR NOT "${outv}${errv}" MATCHES "${expect_regex}")
                message(FATAL_ERROR "${cell} did not stop with '${expect_regex}' (rc=${rc}):\n${errv}\n${outv}")
            endif()
            # The interpreter cleans up after the message and returns 70. A crash
            # or a leak in the cleanup must not pass for the expected stop.
            if("${outv}${errv}" MATCHES "Sanitizer:" OR
               (mode STREQUAL "--execute" AND NOT "${rc}" STREQUAL "70"))
                message(FATAL_ERROR "${cell} did not stop cleanly (rc=${rc}):\n${errv}\n${outv}")
            endif()
        endforeach()
    endforeach()
endfunction()
