if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_FILE OR
   NOT DEFINED C_COMPILER OR NOT DEFINED OUTPUT_BASE)
    message(FATAL_ERROR "CASPRIX_EXE, SOURCE_FILE, C_COMPILER, OUTPUT_BASE are required")
endif()

set(expected [=[-12
-12
12
-12
-1
1
-85
9223372036854775807
5
18446744073709551615
true
9223372036854775807
-4
44
-128
0
-32768
0
-2147483648
0
-9223372036854775808
0
-128
24464
-4
64
-128
65535
-12
-1
6553
5
127
144
true
true
-300
60000
45
30
5
1
-9223372036854775808
18446744073709551615]=])
get_filename_component(output_dir "${OUTPUT_BASE}" DIRECTORY)
file(MAKE_DIRECTORY "${output_dir}")
set(native_executable_suffix "")
if(DEFINED HOST_WINDOWS AND HOST_WINDOWS)
    set(native_executable_suffix ".exe")
elseif(WIN32)
    set(native_executable_suffix ".exe")
endif()
set(sanitizer_flags)
if(DEFINED SANITIZER_FLAGS AND NOT SANITIZER_FLAGS STREQUAL "")
    separate_arguments(sanitizer_flags NATIVE_COMMAND "${SANITIZER_FLAGS}")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/test_step.cmake")
# The compilers compete for the processor with other tests, so they get the
# limit of managed_harness.cmake. The programs themselves take no time.
set(COMPILE_LIMIT 120)
set(RUN_LIMIT 30)

# Sets STEP_* to the run of `source` with one backend; it has to compile.
macro(run_with backend level source base what)
    set(run_command "${base}${native_executable_suffix}")
    if("${backend}" STREQUAL "cvm")
        set(run_command "${CASPRIX_EXE}" --execute --opt-level=${level} "${source}")
    else()
        if("${backend}" STREQUAL "legacy")
            set(mode --legacy-backend)
        elseif("${backend}" STREQUAL "generated_c")
            set(mode --emit-c)
        else()
            set(mode --native)
        endif()
        test_step(${COMPILE_LIMIT} "${CASPRIX_EXE}" ${mode} --opt-level=${level} -o "${base}" "${source}")
        if("${STEP_RESULT}" STREQUAL "0" AND "${backend}" STREQUAL "generated_c")
            # Sanitizer flags instrument the emitted C as well as its final link.
            test_step(${COMPILE_LIMIT} "${C_COMPILER}" -O${level} "${base}.c" ${sanitizer_flags}
                "${PRINT_SHIM}" -o "${base}.exe")
            set(run_command "${base}.exe")
        endif()
        if(NOT "${STEP_RESULT}" STREQUAL "0")
            message(FATAL_ERROR "${backend} O${level} compilation of ${what} failed\n${STEP_REPORT}")
        endif()
    endif()
    test_step(${RUN_LIMIT} ${run_command})
endmacro()

foreach(level IN ITEMS 0 2)
    foreach(backend IN ITEMS legacy cvm generated_c mir_native)
        run_with(${backend} ${level} "${SOURCE_FILE}" "${OUTPUT_BASE}_${backend}_o${level}" "the value program")
        if(NOT "${STEP_RESULT}" STREQUAL "0")
            message(FATAL_ERROR "${backend} O${level} execution failed\n${STEP_REPORT}")
        endif()
        set(actual "${STEP_OUT}")

        string(REPLACE "\r\n" "\n" actual "${actual}")
        string(REGEX REPLACE "\n[ \t]*Prepared MIR:.*$" "" actual "${actual}")
        string(REPLACE "True" "true" actual "${actual}")
        string(REPLACE "False" "false" actual "${actual}")
        string(STRIP "${actual}" actual)
        if(NOT actual STREQUAL expected)
            message(FATAL_ERROR "${backend} O${level} output mismatch.\nExpected:\n${expected}\nActual:\n${actual}")
        endif()
    endforeach()
endforeach()

if(DEFINED INVALID_SOURCE_FILE)
    set(invalid_cases division_zero remainder_zero signed_div_overflow signed_mod_overflow
        negative_shift shift_at_width shift_above_width unsigned_division_zero
        unsigned_remainder_zero unused_division zero_product_division narrow_shift_at_width
        large_shift unused_remainder unused_shift nested_division control_flow_division)
    foreach(invalid_case IN LISTS invalid_cases)
        if(invalid_case STREQUAL "division_zero")
            set(invalid_source "${INVALID_SOURCE_FILE}")
        elseif(invalid_case STREQUAL "remainder_zero")
            set(invalid_text [=[func op(a: i64, b: i64) -> i64 { return a % b }
func main() -> i64 { print(op(10i64, 0i64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "signed_div_overflow")
            set(invalid_text [=[func minval() -> i64 { return -9223372036854775807i64 - 1i64 }
func op(a: i64, b: i64) -> i64 { return a / b }
func main() -> i64 { print(op(minval(), -1i64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "signed_mod_overflow")
            set(invalid_text [=[func minval() -> i64 { return -9223372036854775807i64 - 1i64 }
func op(a: i64, b: i64) -> i64 { return a % b }
func main() -> i64 { print(op(minval(), -1i64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "negative_shift")
            set(invalid_text [=[func op(a: i64, n: i64) -> i64 { return a << n }
func main() -> i64 { print(op(1i64, -1i64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "shift_at_width")
            set(invalid_text [=[func op(a: i64, n: i64) -> i64 { return a >> n }
func main() -> i64 { print(op(1i64, 64i64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "shift_above_width")
            set(invalid_text [=[func op(a: i64, n: i64) -> i64 { return a << n }
func main() -> i64 { print(op(1i64, 65i64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "unsigned_division_zero")
            set(invalid_text [=[func op(a: u64, b: u64) -> u64 { return a / b }
func main() -> i64 { print(op(10u64, 0u64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "unsigned_remainder_zero")
            set(invalid_text [=[func op(a: u64, b: u64) -> u64 { return a % b }
func main() -> i64 { print(op(10u64, 0u64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "unused_division")
            set(invalid_text [=[func op(a: i64, b: i64) -> i64 { let ignored: i64 = a / b; print(1); return 0 }
func main() -> i64 { print(op(1i64, 0i64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "zero_product_division")
            set(invalid_text [=[func op(a: i64, b: i64) -> i64 { return a / b }
func main() -> i64 { print(op(1i64, 0i64) * 0i64); return 0 }
]=])
        elseif(invalid_case STREQUAL "narrow_shift_at_width")
            set(invalid_text [=[func op(a: i8, n: i8) -> i8 { return a << n }
func main() -> i64 { print(op(1i8, 8i8)); return 0 }
]=])
        elseif(invalid_case STREQUAL "large_shift")
            set(invalid_text [=[func max_u64() -> u64 { return 0u64 - 1u64 }
func op(a: u64, n: u64) -> u64 { return a >> n }
func main() -> i64 { print(op(1u64, max_u64())); return 0 }
]=])
        elseif(invalid_case STREQUAL "unused_remainder")
            set(invalid_text [=[func op(a: i64, b: i64) -> i64 { let ignored: i64 = a % b; print(1); return 0 }
func main() -> i64 { print(op(1i64, 0i64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "unused_shift")
            set(invalid_text [=[func op(a: i64, n: i64) -> i64 { let ignored: i64 = a << n; print(1); return 0 }
func main() -> i64 { print(op(1i64, 64i64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "nested_division")
            set(invalid_text [=[func inner(a: i64, b: i64) -> i64 { return a / b }
func outer(a: i64, b: i64) -> i64 { return inner(a, b) }
func main() -> i64 { print(outer(1i64, 0i64)); return 0 }
]=])
        elseif(invalid_case STREQUAL "control_flow_division")
            set(invalid_text [=[func op(a: i64, b: i64) -> i64 { return a / b }
func main() -> i64 { mut enter: bool = true; if enter { print(op(1i64, 0i64)) } return 0 }
]=])
        endif()
        if(NOT invalid_case STREQUAL "division_zero")
            set(invalid_source "${OUTPUT_BASE}_invalid_${invalid_case}.cpx")
            file(WRITE "${invalid_source}" "${invalid_text}")
        endif()
    foreach(level IN ITEMS 0 2)
        foreach(backend IN ITEMS legacy cvm generated_c mir_native)
            run_with(${backend} ${level} "${invalid_source}"
                "${OUTPUT_BASE}_invalid_${invalid_case}_${backend}_o${level}" "${invalid_case}")
            if("${STEP_RESULT}" STREQUAL "0" OR "${STEP_RESULT}" MATCHES "timeout")
                message(FATAL_ERROR "${backend} O${level} ${invalid_case} did not fail as it should\n${STEP_REPORT}")
            endif()
            set(failure_text "${STEP_REPORT}")
            if(backend STREQUAL "cvm")
                if(invalid_case STREQUAL "remainder_zero" OR invalid_case STREQUAL "unsigned_remainder_zero" OR invalid_case STREQUAL "unused_remainder")
                    set(expected_trap_code 11)
                elseif(invalid_case STREQUAL "signed_div_overflow" OR invalid_case STREQUAL "signed_mod_overflow")
                    set(expected_trap_code 12)
                elseif(invalid_case MATCHES "shift")
                    set(expected_trap_code 13)
                else()
                    set(expected_trap_code 10)
                endif()
                if(NOT failure_text MATCHES "program trapped \\(code ${expected_trap_code}\\)")
                    message(FATAL_ERROR "CVM O${level} reported the wrong trap for ${invalid_case}: ${failure_text}")
                endif()
            else()
                if(invalid_case STREQUAL "remainder_zero" OR invalid_case STREQUAL "unsigned_remainder_zero" OR invalid_case STREQUAL "unused_remainder")
                    set(expected_failure "Casprix arithmetic failure: remainder by zero")
                elseif(invalid_case STREQUAL "signed_div_overflow" OR invalid_case STREQUAL "signed_mod_overflow")
                    set(expected_failure "Casprix arithmetic failure: signed division overflow")
                elseif(invalid_case MATCHES "shift")
                    set(expected_failure "Casprix arithmetic failure: invalid shift count")
                else()
                    set(expected_failure "Casprix arithmetic failure: division by zero")
                endif()
                if(NOT failure_text MATCHES "${expected_failure}")
                    message(FATAL_ERROR "${backend} O${level} ${invalid_case} lacked '${expected_failure}': ${failure_text}")
                endif()
            endif()
        endforeach()
    endforeach()
    endforeach()
endif()
