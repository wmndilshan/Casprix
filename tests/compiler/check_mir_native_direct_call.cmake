# Scalar function calls on the direct native backend and the existing backends.
# Valid results are bool exit codes. The callee division trap must abort with
# the established diagnostic, or trap in CVM.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED C_COMPILER OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing direct call differential arguments")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
    set(STACK_NEEDLE "mov qword [rsp + 32]")
else()
    set(EXE_SUFFIX "")
    set(STACK_NEEDLE "mov qword [rsp + 0]")
endif()

set(VALID_CELLS 0)
set(FAIL_CELLS 0)

function(run_bool name mnemonic source)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        if(level EQUAL 0)
            set(opt_flag -O0)
        else()
            set(opt_flag --opt-level=2)
        endif()

        set(direct_base "${OUTPUT_DIR}/${name}_direct_o${level}")
        file(REMOVE "${direct_base}.c")
        execute_process(COMMAND "${CASPRIX_EXE}" --keep-asm --mir-native-direct ${opt_flag}
                                -o "${direct_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} direct O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        if(EXISTS "${direct_base}.c")
            message(FATAL_ERROR "${name} direct O${level} emitted C")
        endif()
        execute_process(COMMAND "${direct_base}${EXE_SUFFIX}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "1")
            message(FATAL_ERROR "${name} direct O${level} returned ${rc}, expected 1")
        endif()
        if(level EQUAL 0 AND NOT mnemonic STREQUAL "")
            file(READ "${direct_base}.asm" asm)
            string(FIND "${asm}" "${mnemonic}" at)
            if(at EQUAL -1)
                message(FATAL_ERROR "${name} O0 missing '${mnemonic}'")
            endif()
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")

        execute_process(COMMAND "${CASPRIX_EXE}" --execute ${opt_flag} "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "1")
            message(FATAL_ERROR "${name} CVM O${level} returned ${rc}")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")

        set(legacy_base "${OUTPUT_DIR}/${name}_legacy_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" ${opt_flag} -o "${legacy_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
            OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} legacy O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${legacy_base}${EXE_SUFFIX}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "1")
            message(FATAL_ERROR "${name} legacy O${level} returned ${rc}")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")

        set(cmed_base "${OUTPUT_DIR}/${name}_cmed_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --native ${opt_flag} -o "${cmed_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
            OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} C-mediated O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${cmed_base}${EXE_SUFFIX}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "1")
            message(FATAL_ERROR "${name} C-mediated O${level} returned ${rc}")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")

        set(genc_base "${OUTPUT_DIR}/${name}_genc_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --emit-c ${opt_flag} -o "${genc_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
            OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0 OR NOT EXISTS "${genc_base}.c")
            message(FATAL_ERROR "${name} emit-c O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${C_COMPILER}" "${genc_base}.c" -o "${genc_base}${EXE_SUFFIX}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
            OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} generated C compile O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${genc_base}${EXE_SUFFIX}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "1")
            message(FATAL_ERROR "${name} generated C O${level} returned ${rc}")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")
    endforeach()
    set(VALID_CELLS "${VALID_CELLS}" PARENT_SCOPE)
endfunction()

function(run_trap name message source)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        if(level EQUAL 0)
            set(opt_flag -O0)
        else()
            set(opt_flag --opt-level=2)
        endif()
        foreach(backend IN ITEMS direct legacy cvm cmediated genc)
            set(base "${OUTPUT_DIR}/${name}_${backend}_o${level}")
            if(backend STREQUAL "direct")
                execute_process(COMMAND "${CASPRIX_EXE}" --keep-asm --mir-native-direct ${opt_flag} -o "${base}" "${input}"
                    WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
                    OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
                if(NOT rc EQUAL 0)
                    message(FATAL_ERROR "${name} direct O${level} compile failed (${rc}):\n${errv}\n${outv}")
                endif()
                if(EXISTS "${base}.c")
                    message(FATAL_ERROR "${name} direct O${level} emitted C")
                endif()
                set(run_cmd "${base}${EXE_SUFFIX}")
            elseif(backend STREQUAL "legacy")
                execute_process(COMMAND "${CASPRIX_EXE}" ${opt_flag} -o "${base}" "${input}"
                    WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
                    OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
                if(NOT rc EQUAL 0)
                    message(FATAL_ERROR "${name} legacy O${level} compile failed (${rc}):\n${errv}\n${outv}")
                endif()
                set(run_cmd "${base}${EXE_SUFFIX}")
            elseif(backend STREQUAL "cvm")
                execute_process(COMMAND "${CASPRIX_EXE}" --execute ${opt_flag} "${input}"
                    WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
                    OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 30)
                set(text "${outv}\n${errv}")
                if(rc EQUAL 0 OR NOT text MATCHES "program trapped \\(code 10\\)")
                    message(FATAL_ERROR "${name} CVM O${level} trap 10 missing (rc ${rc}): ${text}")
                endif()
                math(EXPR FAIL_CELLS "${FAIL_CELLS} + 1")
                continue()
            elseif(backend STREQUAL "cmediated")
                execute_process(COMMAND "${CASPRIX_EXE}" --native ${opt_flag} -o "${base}" "${input}"
                    WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
                    OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
                if(NOT rc EQUAL 0)
                    message(FATAL_ERROR "${name} C-mediated O${level} compile failed (${rc}):\n${errv}\n${outv}")
                endif()
                set(run_cmd "${base}${EXE_SUFFIX}")
            else()
                execute_process(COMMAND "${CASPRIX_EXE}" --emit-c ${opt_flag} -o "${base}" "${input}"
                    WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
                    OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
                if(NOT rc EQUAL 0)
                    message(FATAL_ERROR "${name} emit-c O${level} failed (${rc}):\n${errv}\n${outv}")
                endif()
                execute_process(COMMAND "${C_COMPILER}" "${base}.c" -o "${base}${EXE_SUFFIX}"
                    WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
                    OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
                if(NOT rc EQUAL 0)
                    message(FATAL_ERROR "${name} generated C O${level} compile failed (${rc}):\n${errv}\n${outv}")
                endif()
                set(run_cmd "${base}${EXE_SUFFIX}")
            endif()
            execute_process(COMMAND "${run_cmd}"
                WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc
                OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 30)
            set(text "${outv}\n${errv}")
            if(rc EQUAL 0 OR NOT text MATCHES "${message}")
                message(FATAL_ERROR "${name} ${backend} O${level} lacked '${message}' (rc ${rc}): ${text}")
            endif()
            math(EXPR FAIL_CELLS "${FAIL_CELLS} + 1")
        endforeach()
    endforeach()
    set(FAIL_CELLS "${FAIL_CELLS}" PARENT_SCOPE)
endfunction()

run_bool(add "call add" [=[
func add(a: i64, b: i64) -> i64 { return a + b }
func main() -> bool { return add(20i64, 22i64) == 42i64 }
]=])
run_bool(same "call add" [=[
func add(a: i64, b: i64) -> i64 { return a + b }
func main() -> bool {
    let x: i64 = 21i64
    return add(x, x) == 42i64
}
]=])
run_bool(nested "call add" [=[
func add(a: i64, b: i64) -> i64 { return a + b }
func add3(a: i64, b: i64, c: i64) -> i64 { return add(add(a, b), c) }
func main() -> bool { return add3(10i64, 20i64, 12i64) == 42i64 }
]=])
run_bool(fact "call fact" [=[
func fact(n: i64) -> i64 {
    if n <= 1i64 { return 1i64 }
    return n * fact(n - 1i64)
}
func main() -> bool { return fact(5i64) == 120i64 }
]=])
run_bool(sum8 "${STACK_NEEDLE}" [=[
func sum8(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64, h: i64) -> i64 {
    return a + b + c + d + e + f + g + h
}
func main() -> bool { return sum8(1i64, 2i64, 3i64, 4i64, 5i64, 6i64, 7i64, 8i64) == 36i64 }
]=])
run_bool(loop "call sum_to" [=[
func sum_to(n: i64) -> i64 {
    mut i: i64 = 0i64
    mut acc: i64 = 0i64
    while i < n {
        acc = acc + i
        i = i + 1i64
    }
    return acc
}
func main() -> bool { return sum_to(5i64) == 10i64 }
]=])
run_bool(pick "call pick" [=[
func pick(flag: bool, a: i64, b: i64) -> i64 {
    if flag { return a }
    return b
}
func main() -> bool { return pick(true, 7i64, 9i64) == 7i64 }
]=])
run_bool(i8inc "call inc8" [=[
func inc8(a: i8) -> i8 { return a + 1i8 }
func main() -> bool { return inc8(127i8) == -128i8 }
]=])
run_bool(u8inc "call incu" [=[
func incu(a: u8) -> u8 { return a + 1u8 }
func main() -> bool { return incu(255u8) == 0u8 }
]=])
run_bool(i32id "call id32" [=[
func id32(a: i32) -> i32 { return a }
func main() -> bool { return id32(-2147483648i32) == -2147483648i32 }
]=])
run_bool(u32id "call idu" [=[
func idu(a: u32) -> u32 { return a }
func main() -> bool { return idu(2147483648u32) == 2147483648u32 }
]=])
run_bool(u64add "call addhi" [=[
func addhi(a: u64, b: u64) -> u64 { return a + b }
func main() -> bool { return addhi(18446744073709551615u64, 1u64) == 0u64 }
]=])
run_bool(touch "call touch" [=[
func touch(a: i64) -> void {
    if a > 0i64 { return }
    return
}
func main() -> bool { touch(4i64); return true }
]=])
run_trap(callee_div0 "division by zero" [=[
func boom(a: i64) -> i64 { return a / 0i64 }
func main() -> i64 { return boom(1i64) }
]=])

message(STATUS "direct call differential valid_cells=${VALID_CELLS} fail_cells=${FAIL_CELLS}")
