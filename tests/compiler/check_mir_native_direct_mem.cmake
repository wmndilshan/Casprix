# Source memory workloads on the direct backend and CVM.
# Each successful comparison is one cell. Exit code 1 is the bool true result.
# Static arrays are zero-based. Heap arrays still use the length-slot bias.
# These programs use [int; N] and only touch elements they have written.
# The legacy native backend rejects static arrays and is not a cell here.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED C_COMPILER OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing direct memory differential arguments")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/direct_shards.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIR}")
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
else()
    set(EXE_SUFFIX "")
endif()

set(VALID_CELLS 0)
set(FAIL_CELLS 0)

function(run_mem name source)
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
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")

        execute_process(COMMAND "${CASPRIX_EXE}" --execute ${opt_flag} "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "1")
            message(FATAL_ERROR "${name} CVM O${level} returned ${rc}")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")

        set(genc_base "${OUTPUT_DIR}/${name}_genc_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --emit-c ${opt_flag} -o "${genc_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0 OR NOT EXISTS "${genc_base}.c")
            message(FATAL_ERROR "${name} generated C O${level} failed (${rc}):\n${errv}")
        endif()
        set(san_flags "")
        if(NOT HOST_WINDOWS)
            set(san_flags "-fsanitize=address,undefined")
        endif()
        execute_process(COMMAND "${C_COMPILER}" -std=c11 -O1 ${san_flags}
                -o "${genc_base}${EXE_SUFFIX}" "${genc_base}.c"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} generated C O${level} host compile failed:\n${errv}")
        endif()
        execute_process(COMMAND "${genc_base}${EXE_SUFFIX}"
            RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "1")
            message(FATAL_ERROR "${name} generated C O${level} returned ${rc}, expected 1")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")

        set(native_base "${OUTPUT_DIR}/${name}_native_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --native ${opt_flag} -o "${native_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} C-mediated O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${native_base}${EXE_SUFFIX}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "1")
            message(FATAL_ERROR "${name} C-mediated O${level} returned ${rc}, expected 1")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")
    endforeach()
    set(VALID_CELLS "${VALID_CELLS}" PARENT_SCOPE)
endfunction()

run_mem(pair [=[
func main() -> bool {
    mut a: [int; 4]
    a[0] = 7
    a[1] = 11
    return a[0] + a[1] == 18
}
]=])
run_mem(negative [=[
func main() -> bool {
    mut a: [int; 4]
    a[0] = -4
    a[1] = 20
    a[2] = 21
    return a[0] + a[1] + a[2] == 37
}
]=])
run_mem(three [=[
func main() -> bool {
    mut a: [int; 4]
    a[0] = 1
    a[1] = 2
    a[2] = 3
    return a[0] + a[1] + a[2] == 6
}
]=])
run_mem(neighbors [=[
func main() -> bool {
    mut a: [int; 4]
    mut b: [int; 4]
    a[0] = 1
    b[0] = 2
    a[1] = 3
    return a[0] + b[0] + a[1] == 6
}
]=])
run_mem(overwrite [=[
func main() -> bool {
    mut a: [int; 4]
    a[0] = 1
    a[0] = 4
    a[1] = 5
    return a[0] + a[1] == 9
}
]=])
run_mem(loop [=[
func main() -> bool {
    mut a: [int; 4]
    mut i: int = 0
    a[0] = 0
    a[1] = 0
    a[2] = 0
    while i < 3 {
        a[0] = a[0] + 1
        a[1] = a[1] + 1
        a[2] = a[2] + 1
        i = i + 1
    }
    return a[0] + a[1] + a[2] == 9
}
]=])
run_mem(branch [=[
func main() -> bool {
    mut a: [int; 4]
    if true {
        a[0] = 7
    } else {
        a[0] = 9
    }
    return a[0] == 7
}
]=])
run_mem(recurse [=[
func rec(n: int) -> int {
    mut slot: [int; 2]
    slot[0] = n
    if n <= 0 { return slot[0] }
    return slot[0] + rec(n - 1)
}
func main() -> bool { return rec(4) == 10 }
]=])
run_mem(leaf [=[
func leaf(n: int) -> int {
    mut s: [int; 2]
    s[0] = n
    return s[0]
}
func main() -> bool {
    mut t: [int; 2]
    t[0] = 4
    return t[0] + leaf(5) == 9
}
]=])
run_mem(repeat [=[
func main() -> bool {
    mut a: [int; 2]
    a[0] = 1
    a[0] = a[0] + 1
    a[0] = a[0] + 1
    a[0] = a[0] + 1
    return a[0] == 4
}
]=])
run_mem(split [=[
func main() -> bool {
    mut a: [int; 4]
    mut b: [int; 4]
    a[0] = 9
    b[0] = 8
    if a[0] == 9 { return b[0] == 8 }
    return false
    return b[0] == 8
}
]=])
run_mem(middle [=[
func main() -> bool {
    mut a: [int; 4]
    a[0] = 3
    a[2] = 4
    return a[0] + a[2] == 7
}
]=])
run_mem(acc [=[
func main() -> bool {
    mut a: [int; 4]
    mut n: int = 0
    a[0] = 0
    while n < 4 {
        a[0] = a[0] + 1
        n = n + 1
    }
    return a[0] == 4
}
]=])
run_mem(nested [=[
func main() -> bool {
    mut a: [int; 4]
    if true {
        if true { a[0] = 6 }
        else { a[0] = 1 }
    } else {
        a[0] = 2
    }
    return a[0] == 6
}
]=])
run_mem(down [=[
func main() -> bool {
    mut a: [int; 4]
    mut n: int = 3
    a[0] = 0
    while n > 0 {
        a[0] = a[0] + n
        n = n - 1
    }
    return a[0] == 6
}
]=])
run_mem(keep [=[
func main() -> bool {
    mut a: [int; 4]
    a[0] = 2
    a[1] = 9
    a[0] = a[0] + 3
    return a[0] + a[1] == 14
}
]=])
run_mem(other [=[
func side() -> int {
    mut local: [int; 2]
    local[0] = 12
    return local[0]
}
func main() -> bool {
    mut mine: [int; 2]
    mine[0] = 30
    return mine[0] + side() == 42
}
]=])
run_mem(pick [=[
func main() -> bool {
    mut a: [int; 4]
    mut flag: int = 1
    if flag == 1 { a[0] = 7 }
    else { a[0] = 9 }
    return a[0] == 7
}
]=])
run_mem(four [=[
func main() -> bool {
    mut a: [int; 4]
    a[0] = 10
    a[1] = 20
    a[2] = 12
    return a[0] + a[1] + a[2] == 42
}
]=])
run_mem(twice [=[
func main() -> bool {
    mut a: [int; 4]
    mut b: [int; 4]
    a[0] = 5
    b[0] = a[0]
    b[0] = b[0] + a[0]
    return b[0] == 10
}
]=])
run_mem(ends [=[
func main() -> bool {
    mut a: [int; 4]
    a[0] = 10
    a[3] = 32
    return a[0] + a[3] == 42
}
]=])
run_mem(i8neg [=[
func main() -> bool {
    mut a: [i8; 3]
    a[0] = 1i8
    a[1] = -2i8
    a[2] = 4i8
    return a[0] + a[1] + a[2] == 3i8
}
]=])
run_mem(i16neg [=[
func main() -> bool {
    mut a: [i16; 2]
    a[0] = 8i16
    a[1] = -3i16
    return a[0] + a[1] == 5i16
}
]=])
run_mem(u8pair [=[
func main() -> bool {
    mut a: [u8; 2]
    a[0] = 200u8
    a[1] = 55u8
    return a[0] + a[1] == 255u8
}
]=])
run_mem(u16pair [=[
func main() -> bool {
    mut a: [u16; 2]
    a[0] = 1000u16
    a[1] = 234u16
    return a[0] + a[1] == 1234u16
}
]=])
run_mem(u32pair [=[
func main() -> bool {
    mut a: [u32; 2]
    a[0] = 40u32
    a[1] = 2u32
    return a[0] + a[1] == 42u32
}
]=])
run_mem(u64pair [=[
func main() -> bool {
    mut a: [u64; 2]
    a[0] = 40u64
    a[1] = 2u64
    return a[0] + a[1] == 42u64
}
]=])
run_mem(i64pair [=[
func main() -> bool {
    mut a: [i64; 2]
    a[0] = 7i64
    a[1] = 11i64
    return a[0] + a[1] == 18i64
}
]=])
run_mem(bools [=[
func main() -> bool {
    mut a: [bool; 2]
    a[0] = false
    a[1] = true
    return a[1] == true
}
]=])
run_mem(fullscan [=[
func main() -> bool {
    mut a: [int; 4]
    mut i: int = 0
    mut s: int = 0
    a[0] = 1
    a[1] = 2
    a[2] = 3
    a[3] = 4
    while i < 4 {
        s = s + a[i]
        i = i + 1
    }
    return s == 10
}
]=])
run_mem(apart [=[
func main() -> bool {
    mut a: [i8; 4]
    a[0] = 9i8
    a[1] = 8i8
    a[0] = 7i8
    return a[0] + a[1] == 15i8
}
]=])
run_mem(onlyfirst [=[
func main() -> bool {
    mut a: [int; 8]
    a[0] = 42
    return a[0] == 42
}
]=])
run_mem(onlylast [=[
func main() -> bool {
    mut a: [int; 8]
    a[7] = 42
    return a[7] == 42
}
]=])
run_mem(onlymid [=[
func main() -> bool {
    mut a: [int; 8]
    a[3] = 21
    a[4] = 21
    return a[3] + a[4] == 42
}
]=])
run_mem(branchtwo [=[
func main() -> bool {
    mut a: [int; 2]
    if true {
        a[0] = 4
        a[1] = 5
    } else {
        a[0] = 1
        a[1] = 1
    }
    return a[0] + a[1] == 9
}
]=])
run_mem(leaf64 [=[
func leaf(n: i64) -> i64 {
    mut s: [i64; 1]
    s[0] = n
    return s[0]
}
func main() -> bool {
    return leaf(42i64) == 42i64
}
]=])
run_mem(hold [=[
func main() -> bool {
    mut a: [int; 2]
    mut b: [int; 2]
    a[0] = 3
    b[0] = 4
    a[1] = b[0]
    b[1] = a[0]
    return a[1] + b[1] == 7
}
]=])
run_mem(wide [=[
func main() -> bool {
    mut a: [i32; 1]
    a[0] = 42
    return a[0] == 42
}
]=])
run_mem(byte0 [=[
func main() -> bool {
    mut a: [u8; 1]
    a[0] = 42u8
    return a[0] == 42u8
}
]=])
run_mem(step [=[
func main() -> bool {
    mut a: [int; 3]
    mut n: int = 0
    a[0] = 1
    a[1] = 1
    a[2] = 1
    while n < 5 {
        a[0] = a[0] + a[1]
        n = n + 1
    }
    return a[0] == 6
}
]=])

function(expect_reject name source needle)
    direct_shard_gate(REJECT)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    execute_process(COMMAND "${CASPRIX_EXE}" --check-only "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(rc EQUAL 0)
        message(FATAL_ERROR "${name} was accepted:\n${outv}\n${errv}")
    endif()
    string(FIND "${errv}${outv}" "${needle}" at)
    if(at LESS 0)
        message(FATAL_ERROR "${name} missing '${needle}':\n${errv}\n${outv}")
    endif()
endfunction()

expect_reject(uninit_elem [=[
func main() -> int {
    mut a: [int; 4]
    a[0] = 10
    return a[3]
}
]=] "uninitialized array element")

expect_reject(uninit_dynamic [=[
func main() -> int {
    mut a: [int; 4]
    mut i: int = 0
    a[0] = 10
    return a[i]
}
]=] "uninitialized array element")

expect_reject(uninit_loop_scalar [=[
func main() -> int {
    mut x: int
    mut i: int = 0
    while i < 0 {
        x = 1
        i = i + 1
    }
    return x
}
]=] "uninitialized variable")

expect_reject(uninit_loop_elem [=[
func main() -> int {
    mut a: [int; 2]
    mut i: int = 0
    while i < 0 {
        a[0] = 1
        i = i + 1
    }
    return a[0]
}
]=] "uninitialized array element")

run_mem(len1 [=[
func main() -> bool {
    mut a: [int; 1]
    a[0] = 4
    return a[0] == 4
}
]=])
run_mem(len63 [=[
func main() -> bool {
    mut a: [int; 63]
    a[0] = 1
    a[62] = 2
    return a[0] + a[62] == 3
}
]=])
run_mem(len64 [=[
func main() -> bool {
    mut a: [int; 64]
    a[0] = 1
    a[63] = 2
    return a[0] + a[63] == 3
}
]=])
run_mem(len65 [=[
func main() -> bool {
    mut a: [int; 65]
    a[0] = 1
    a[64] = 2
    return a[0] + a[64] == 3
}
]=])
run_mem(len200 [=[
func main() -> bool {
    mut a: [i8; 200]
    a[0] = 1i8
    a[199] = 2i8
    return a[0] + a[199] == 3i8
}
]=])
run_mem(loop_partial [=[
func main() -> bool {
    mut a: [int; 4]
    mut i: int = 0
    a[0] = 1
    a[1] = 2
    while i < 0 {
        a[2] = 9
        i = i + 1
    }
    return a[0] + a[1] == 3
}
]=])

set(legacy_in "${OUTPUT_DIR}/legacy_static.cpx")
set(legacy_out "${OUTPUT_DIR}/legacy_static")
file(WRITE "${legacy_in}" "func main() -> int {\n    mut a: [int; 2]\n    a[0] = 1\n    return a[0]\n}\n")
file(REMOVE "${legacy_out}${EXE_SUFFIX}")
execute_process(COMMAND "${CASPRIX_EXE}" --legacy-backend -o "${legacy_out}" "${legacy_in}"
    WORKING_DIRECTORY "${SOURCE_ROOT}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
if(rc EQUAL 0 OR EXISTS "${legacy_out}${EXE_SUFFIX}")
    message(FATAL_ERROR "legacy static array compiled or linked (rc=${rc})")
endif()
string(FIND "${errv}${outv}" "legacy native backend rejects static arrays" at)
if(at LESS 0)
    message(FATAL_ERROR "legacy rejection missing:\n${errv}\n${outv}")
endif()

function(run_genc name source)
    direct_shard_gate(GENC)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    set(base "${OUTPUT_DIR}/${name}_genc")
    file(WRITE "${input}" "${source}\n")
    execute_process(COMMAND "${CASPRIX_EXE}" --emit-c -O0 -o "${base}" "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(NOT rc EQUAL 0 OR NOT EXISTS "${base}.c")
        message(FATAL_ERROR "${name} emit-c failed (${rc}):\n${errv}")
    endif()
    set(san_flags "")
    if(NOT HOST_WINDOWS)
        set(san_flags "-fsanitize=address,undefined")
    endif()
    execute_process(COMMAND "${C_COMPILER}" -std=c11 -O1 ${san_flags}
            -o "${base}${EXE_SUFFIX}" "${base}.c"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${name} generated C failed to compile:\n${errv}")
    endif()
    execute_process(COMMAND "${base}${EXE_SUFFIX}"
        RESULT_VARIABLE rc TIMEOUT 30)
    if(NOT "${rc}" STREQUAL "1")
        message(FATAL_ERROR "${name} generated C returned ${rc}, expected 1")
    endif()
endfunction()

run_genc(genc_i8 [=[
func main() -> bool {
    mut a: [i8; 3]
    a[0] = 1i8
    a[1] = 2i8
    a[2] = 3i8
    return a[0] + a[2] == 4i8
}
]=])
run_genc(genc_ends [=[
func main() -> bool {
    mut a: [int; 4]
    a[0] = 10
    a[3] = 32
    return a[0] + a[3] == 42
}
]=])

message(STATUS "direct memory source cells valid=${VALID_CELLS} failed=${FAIL_CELLS}")
direct_check_cells(VALID "${VALID_CELLS}" 8)
direct_check_total(52)
