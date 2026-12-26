# Scalar function calls on the direct native backend and the existing backends.
# Valid results are bool exit codes. The callee division trap must abort with
# the established diagnostic, or trap in CVM.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED C_COMPILER OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing direct call differential arguments")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/direct_shards.cmake")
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
    direct_shard_gate(VALID)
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
        execute_process(COMMAND "${CASPRIX_EXE}" --legacy-backend ${opt_flag} -o "${legacy_base}" "${input}"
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
            OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 600)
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

function(run_trap name trap_code message source)
    direct_shard_gate(TRAP)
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
                execute_process(COMMAND "${CASPRIX_EXE}" --legacy-backend ${opt_flag} -o "${base}" "${input}"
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
                if(rc EQUAL 0 OR NOT text MATCHES "program trapped \\(code ${trap_code}\\)")
                    message(FATAL_ERROR "${name} CVM O${level} trap ${trap_code} missing (rc ${rc}): ${text}")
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
                OUTPUT_FILE "${base}.out" ERROR_FILE "${base}.err" TIMEOUT 30)
            file(READ "${base}.out" outv)
            file(READ "${base}.err" errv)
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
run_trap(callee_div0 10 "division by zero" [=[
func boom(a: i64) -> i64 { return a / 0i64 }
func main() -> i64 { return boom(1i64) }
]=])

if(HOST_WINDOWS)
    set(N5_NEEDLE "${STACK_NEEDLE}")
    set(N6_NEEDLE "${STACK_NEEDLE}")
else()
    set(N5_NEEDLE "call mix5")
    set(N6_NEEDLE "call mix6")
endif()

run_bool(widen "call add" [=[
func add(a: i64, b: i64) -> i64 { return a + b }
func main() -> bool { return add(20, 22) == 42i64 }
]=])
run_bool(n0 "call none" [=[
func none() -> i64 { return 11i64 }
func main() -> bool { return none() == 11i64 }
]=])
run_bool(n1 "call mix1" [=[
func mix1(a: i64) -> i64 { return a }
func main() -> bool { return mix1(1i64) == 1i64 }
]=])
run_bool(n2 "call mix2" [=[
func mix2(a: i64, b: i64) -> i64 { return a * 3i64 + b }
func main() -> bool { return mix2(1i64, 2i64) == 5i64 }
]=])
run_bool(n3 "call mix3" [=[
func mix3(a: i64, b: i64, c: i64) -> i64 { return (a * 3i64 + b) * 3i64 + c }
func main() -> bool { return mix3(1i64, 2i64, 3i64) == 18i64 }
]=])
run_bool(n4 "call mix4" [=[
func mix4(a: i64, b: i64, c: i64, d: i64) -> i64 {
    return ((a * 3i64 + b) * 3i64 + c) * 3i64 + d
}
func main() -> bool { return mix4(1i64, 2i64, 3i64, 4i64) == 58i64 }
]=])
run_bool(n5 "${N5_NEEDLE}" [=[
func mix5(a: i64, b: i64, c: i64, d: i64, e: i64) -> i64 {
    return (((a * 3i64 + b) * 3i64 + c) * 3i64 + d) * 3i64 + e
}
func main() -> bool { return mix5(1i64, 2i64, 3i64, 4i64, 5i64) == 179i64 }
]=])
run_bool(n6 "${N6_NEEDLE}" [=[
func mix6(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64) -> i64 {
    return ((((a * 3i64 + b) * 3i64 + c) * 3i64 + d) * 3i64 + e) * 3i64 + f
}
func main() -> bool { return mix6(1i64, 2i64, 3i64, 4i64, 5i64, 6i64) == 543i64 }
]=])
run_bool(n7 "${STACK_NEEDLE}" [=[
func mix7(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64) -> i64 {
    return (((((a * 3i64 + b) * 3i64 + c) * 3i64 + d) * 3i64 + e) * 3i64 + f) * 3i64 + g
}
func main() -> bool { return mix7(1i64, 2i64, 3i64, 4i64, 5i64, 6i64, 7i64) == 1636i64 }
]=])
run_bool(n8 "${STACK_NEEDLE}" [=[
func mix8(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64, h: i64) -> i64 {
    return ((((((a * 3i64 + b) * 3i64 + c) * 3i64 + d) * 3i64 + e) * 3i64 + f) * 3i64 + g) * 3i64 + h
}
func main() -> bool { return mix8(1i64, 2i64, 3i64, 4i64, 5i64, 6i64, 7i64, 8i64) == 4916i64 }
]=])
run_bool(n10 "${STACK_NEEDLE}" [=[
func mix10(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64, h: i64, i: i64, j: i64) -> i64 {
    return ((((((((a * 3i64 + b) * 3i64 + c) * 3i64 + d) * 3i64 + e) * 3i64 + f) * 3i64 + g) * 3i64 + h) * 3i64 + i) * 3i64 + j
}
func main() -> bool {
    return mix10(1i64, 2i64, 3i64, 4i64, 5i64, 6i64, 7i64, 8i64, 9i64, 10i64) == 44281i64
}
]=])
run_bool(repeat "call mix3" [=[
func mix3(a: i64, b: i64, c: i64) -> i64 { return (a * 3i64 + b) * 3i64 + c }
func main() -> bool {
    let x: i64 = 7i64
    return mix3(x, x, 9i64) == 93i64
}
]=])
run_bool(neg "call mix2" [=[
func mix2(a: i64, b: i64) -> i64 { return a * 3i64 + b }
func main() -> bool { return mix2(-5i64, 3i64) == -12i64 }
]=])
run_bool(high "call mixhi" [=[
func mixhi(a: u64, b: u64) -> bool { return (a ^ (b << 1u64)) == 9223372036854775814u64 }
func main() -> bool { return mixhi(9223372036854775808u64, 3u64) }
]=])
run_bool(nest7 "${STACK_NEEDLE}" [=[
func in7(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64) -> i64 {
    return (((((a * 3i64 + b) * 3i64 + c) * 3i64 + d) * 3i64 + e) * 3i64 + f) * 3i64 + g
}
func nest7(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64) -> i64 {
    return in7(g, f, e, d, c, b, a)
}
func main() -> bool { return nest7(1i64, 2i64, 3i64, 4i64, 5i64, 6i64, 7i64) == 7108i64 }
]=])
run_bool(fib "call fib" [=[
func fib(n: i64) -> i64 {
    if n <= 1i64 { return n }
    return fib(n - 1i64) + fib(n - 2i64)
}
func main() -> bool { return fib(10i64) == 55i64 }
]=])
run_bool(accum "call accum" [=[
func accum(n: i64) -> i64 {
    if n <= 0i64 { return 0i64 }
    return n + accum(n - 1i64)
}
func main() -> bool { return accum(10i64) == 55i64 }
]=])
run_bool(down "call down" [=[
func down(n: i64) -> i64 {
    if n <= 0i64 { return 0i64 }
    return down(n - 1i64) + 1i64
}
func main() -> bool { return down(8i64) == 8i64 }
]=])
run_bool(mutual "call pong" [=[
func ping(n: i64) -> i64 {
    if n <= 0i64 { return 0i64 }
    return pong(n - 1i64) + 1i64
}
func pong(n: i64) -> i64 {
    if n <= 0i64 { return 0i64 }
    return ping(n - 1i64) + 1i64
}
func main() -> bool { return ping(6i64) == 6i64 }
]=])
run_bool(rec8 "call rec8" [=[
func rec8(n: i8) -> i8 {
    if n <= 0i8 { return 0i8 }
    return rec8(n - 1i8) + 1i8
}
func main() -> bool { return rec8(5i8) == 5i8 }
]=])
run_bool(i16id "call id16" [=[
func id16(a: i16) -> i16 { return a }
func main() -> bool { return id16(-2i16) == -2i16 }
]=])
run_bool(u16id "call idu16" [=[
func idu16(a: u16) -> u16 { return a }
func main() -> bool { return idu16(65535u16) == 65535u16 }
]=])
run_bool(boolret "call flag" [=[
func flag(a: bool) -> bool { if a { return true } return false }
func main() -> bool { return flag(true) }
]=])
run_bool(phi "call id" [=[
func id(a: i64) -> i64 { return a }
func main() -> bool {
    mut x: i64 = 0i64
    if true {
        x = id(3i64)
    } else {
        x = id(4i64)
    }
    return x == 3i64
}
]=])
run_bool(elsecall "call id" [=[
func id(a: i64) -> i64 { return a }
func main() -> bool {
    mut x: i64 = 0i64
    if false {
        x = id(4i64)
    } else {
        x = id(9i64)
    }
    return x == 9i64
}
]=])
run_bool(loopcall "call step" [=[
func step(a: i64) -> i64 { return a + 1i64 }
func main() -> i64 {
    mut i: i64 = 0i64
    mut acc: i64 = 0i64
    while i < 20000i64 {
        acc = step(acc)
        i = i + 1i64
    }
    if acc == 20000i64 { return 1i64 }
    return 0i64
}
]=])
run_bool(live "${STACK_NEEDLE}" [=[
func big(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64) -> i64 {
    return (((((a * 3i64 + b) * 3i64 + c) * 3i64 + d) * 3i64 + e) * 3i64 + f) * 3i64 + g
}
func main() -> bool {
    let saved: i64 = 40i64
    let r: i64 = big(1i64, 2i64, 3i64, 4i64, 5i64, 6i64, 7i64)
    if saved + 2i64 == 42i64 { return r == 1636i64 }
    return false
}
]=])
run_bool(corpus "call signed_div" [=[
func signed_div(a: i64, b: i64) -> i64 { return a / b }
func signed_mod(a: i64, b: i64) -> i64 { return a % b }
func wrap_i8(a: i8, b: i8) -> i8 { return a + b }
func sum3(a: i64, b: i64, c: i64) -> i64 { return a + b + c }
func const_scaled(a: i64) -> i64 { return (7i64 + 8i64) * a }
func loop_i32(n: i32) -> i32 {
    mut i: i32 = 0
    mut sum: i32 = 0
    while i < n { sum = sum + i; i = i + 1 }
    return sum
}
func main() -> bool {
    if signed_div(-84, 7) == -12i64 {
        if signed_mod(-85, 7) == -1i64 {
            if wrap_i8(127i8, 1i8) == -128i8 {
                if sum3(33i64, 12i64, -1i64) == 44i64 {
                    if const_scaled(2i64) == 30i64 { return loop_i32(10i32) == 45i32 }
                }
            }
        }
    }
    return false
}
]=])

run_trap(nested_div0 10 "division by zero" [=[
func boom(a: i64) -> i64 { return a / 0i64 }
func mid(a: i64) -> i64 { return boom(a) }
func main() -> i64 { return mid(1i64) }
]=])
run_trap(rec_div0 10 "division by zero" [=[
func r(n: i64) -> i64 {
    if n <= 0i64 { return 1i64 / 0i64 }
    return r(n - 1i64)
}
func main() -> i64 { return r(3i64) }
]=])
run_trap(branch_div0 10 "division by zero" [=[
func boom(a: i64) -> i64 { return a / 0i64 }
func main() -> i64 {
    if true { return boom(1i64) }
    return 7i64
}
]=])
run_trap(loop_div0 10 "division by zero" [=[
func boom(a: i64) -> i64 { return a / 0i64 }
func main() -> i64 {
    mut i: i64 = 0i64
    while i < 3i64 { return boom(1i64) }
    return 1i64
}
]=])
run_trap(unused_div0 10 "division by zero" [=[
func boom(a: i64) -> i64 { return a / 0i64 }
func main() -> i64 { boom(1i64); return 1i64 }
]=])
run_trap(callee_rem0 11 "remainder by zero" [=[
func boom(a: i64) -> i64 { return a % 0i64 }
func main() -> i64 { return boom(10i64) }
]=])
run_trap(callee_ovf 12 "signed division overflow" [=[
func boom() -> i64 { return (-9223372036854775807i64 - 1i64) / -1i64 }
func main() -> i64 { return boom() }
]=])
run_trap(callee_shift 13 "invalid shift count" [=[
func boom(a: i64) -> i64 { return a << -1i64 }
func main() -> i64 { return boom(1i64) }
]=])

function(run_reject name needle source)
    direct_shard_gate(REJECT)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    set(base "${OUTPUT_DIR}/${name}_reject")
    file(WRITE "${input}" "${source}\n")
    file(WRITE "${base}.asm" "sentinel-must-remain")
    execute_process(COMMAND "${CASPRIX_EXE}" --keep-asm --mir-native-direct -O0
                            -o "${base}" "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
    if(rc EQUAL 0)
        message(FATAL_ERROR "${name} was accepted:\n${outv}\n${errv}")
    endif()
    file(READ "${base}.asm" kept)
    if(NOT kept STREQUAL "sentinel-must-remain")
        message(FATAL_ERROR "${name} replaced the existing assembly artifact")
    endif()
    set(text "${outv}\n${errv}")
    if(NOT text MATCHES "${needle}")
        message(FATAL_ERROR "${name} diagnostic missing '${needle}':\n${text}")
    endif()
endfunction()

run_reject(rej_unknown "Undefined variable" [=[
func main() -> i64 { return missing(1i64) }
]=])
run_reject(rej_argc "expects" [=[
func add(a: i64, b: i64) -> i64 { return a + b }
func main() -> i64 { return add(1i64) }
]=])
run_reject(rej_signedness "type mismatch" [=[
func add(a: u64, b: u64) -> u64 { return a + b }
func main() -> bool { return add(1, 2) == 3u64 }
]=])
run_reject(rej_narrow "Type mismatch" [=[
func add(a: i64, b: i64) -> i64 { return a + b }
func main() -> bool {
    let x: i32 = add(1i64, 2i64)
    return x == 3i32
}
]=])
run_reject(rej_variadic "Expected parameter name" [=[
extern func vary(a: i64, ...) -> i64
func main() -> i64 { return 1i64 }
]=])
run_reject(rej_dup "already declared" [=[
func add(a: i64) -> i64 { return a }
func add(a: i64) -> i64 { return a + 1i64 }
func main() -> i64 { return add(1i64) }
]=])
run_reject(rej_extern_float "scalar" [=[
extern func bad(a: f64) -> i64
func main() -> i64 { return 1i64 }
]=])
# rawptr lowers to pointer-to-i8, which is a supported pointer parameter.
# A float parameter is still outside the direct scalar and pointer set.
run_reject(rej_rawptr "scalar" [=[
func take(p: f64) -> i64 { return 1i64 }
func main() -> i64 { return 1i64 }
]=])

# The integer fixture keeps a counter in a module variable and prints every
# result, so the whole program has to agree with the generated C.
if(SHARD_INDEX EQUAL 0)
set(orig "${SOURCE_ROOT}/tests/compiler/fixture_native_integer_semantics.cpx")
set(orig_expected "")
foreach(mode --native --mir-native-direct)
    foreach(opt 0 2)
        set(orig_base "${OUTPUT_DIR}/original_integer${mode}_${opt}")
        execute_process(COMMAND "${CASPRIX_EXE}" ${mode} --opt-level=${opt} -o "${orig_base}" "${orig}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "integer fixture ${mode} -O${opt} did not compile\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${orig_base}${EXE_SUFFIX}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
        if(NOT rc EQUAL 0 OR outv STREQUAL "")
            message(FATAL_ERROR "integer fixture ${mode} -O${opt} exited with ${rc}\n${errv}")
        endif()
        if(orig_expected STREQUAL "")
            set(orig_expected "${outv}")
        elseif(NOT outv STREQUAL orig_expected)
            message(FATAL_ERROR "integer fixture ${mode} -O${opt} printed\n${outv}\nexpected\n${orig_expected}")
        endif()
    endforeach()
endforeach()
endif()

message(STATUS "direct call differential valid_cells=${VALID_CELLS} fail_cells=${FAIL_CELLS}")
direct_check_cells(VALID "${VALID_CELLS}" 10)
direct_check_cells(TRAP "${FAIL_CELLS}" 10)
direct_check_total(58)
