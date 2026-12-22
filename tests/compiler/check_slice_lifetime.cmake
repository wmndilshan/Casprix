# Permanent regression for borrowed slice lifetime safety.
# Positive cases: full-range and subrange slices across CVM (live_objects=0),
# direct native (regalloc + spill-all), and --native at O0 & O2.
# Negative cases: compile-time rejection of returning a slice borrowing a local,
# moving or reassigning a backing array while borrowed, and storing a slice in
# a class field.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing slice lifetime test arguments")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
else()
    set(EXE_SUFFIX "")
endif()

function(run_slice_pos name source expect)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        if(level EQUAL 0)
            set(opt_flag -O0)
        else()
            set(opt_flag --opt-level=2)
        endif()

        execute_process(COMMAND "${CMAKE_COMMAND}" -E env "CASPRIX_CVM_ARC_STATS=1"
                "${CASPRIX_EXE}" --execute ${opt_flag} "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} CVM O${level} returned ${rc}, expected ${expect}:\n${errv}\n${outv}")
        endif()
        if(NOT errv MATCHES "CVM_ARC_STATS live_objects=0")
            message(FATAL_ERROR "${name} CVM O${level} leaked objects:\n${errv}")
        endif()

        set(direct_base "${OUTPUT_DIR}/${name}_direct_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --keep-asm --mir-native-direct ${opt_flag}
                -o "${direct_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} direct O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${direct_base}${EXE_SUFFIX}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} direct O${level} returned ${rc}, expected ${expect}")
        endif()

        set(spill_base "${OUTPUT_DIR}/${name}_spill_o${level}")
        execute_process(COMMAND "${CMAKE_COMMAND}" -E env "CASPRIX_DIRECT_SPILL_ALL=1"
                "${CASPRIX_EXE}" --mir-native-direct ${opt_flag}
                -o "${spill_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} spill-all O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${spill_base}${EXE_SUFFIX}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} spill-all O${level} returned ${rc}, expected ${expect}")
        endif()

        set(native_base "${OUTPUT_DIR}/${name}_native_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --native ${opt_flag}
                -o "${native_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} --native O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${native_base}${EXE_SUFFIX}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} --native O${level} returned ${rc}, expected ${expect}")
        endif()
    endforeach()
endfunction()

function(run_slice_neg name source expect_regex)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    execute_process(COMMAND "${CASPRIX_EXE}" --check-only "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 30)
    if(rc EQUAL 0)
        message(FATAL_ERROR "${name} unexpectedly passed semantic check")
    endif()
    if(NOT "${outv}${errv}" MATCHES "${expect_regex}")
        message(FATAL_ERROR "${name} missing expected diagnostic '${expect_regex}':\n${errv}\n${outv}")
    endif()
endfunction()

run_slice_pos(slice_full
"func main() -> int {
    let a = [10, 20, 30]
    let s = a[0..3]
    return s[0] + s[2]
}"
40)

run_slice_pos(slice_subrange
"func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[1..3]
    return s[0] + s[1]
}"
50)

run_slice_neg(neg_return_local_slice
"func bad() -> int {
    let a = [1, 2, 3]
    let s = a[0..2]
    return s
}"
"Cannot return slice borrowing local variable")

run_slice_neg(neg_move_while_sliced
"func main() -> int {
    let a = [1, 2, 3]
    let s = a[0..2]
    let b = move a
    return s[0]
}"
"Cannot move 'a' while borrowed")

run_slice_neg(neg_reassign_while_sliced
"func main() -> int {
    mut a: Array = [1, 2, 3]
    let s = a[0..2]
    a = [4, 5, 6]
    return s[0]
}"
"Cannot assign to 'a' while borrowed")

run_slice_neg(neg_store_slice_in_field
"class Holder {
    mut x: int
}
func main() -> int {
    let a = [1, 2, 3]
    let s = a[0..2]
    let h = new Holder()
    h.x = s
    return 0
}"
"Cannot store borrowed slice into class field")

run_slice_pos(slice_empty
"func main() -> int {
    let a = [10, 20, 30]
    let s = a[2..2]
    return a[1]
}"
20)

run_slice_pos(slice_nested
"func main() -> int {
    let a = [10, 20, 30, 40, 50]
    let s = a[1..4]
    let t = s[1..3]
    return t[0] + t[1]
}"
70)

run_slice_pos(slice_alias
"func main() -> int {
    let a = [10, 20, 30]
    let s1 = a[0..2]
    let s2 = s1
    return s2[0] + s2[1]
}"
30)

run_slice_pos(slice_shadowed_owner
"func main() -> int {
    mut a: Array = [10, 20, 30]
    if true {
        let s = a[0..2]
        let a = [1, 2]
        if a[0] != 1 {
            return 99
        }
        if s[1] != 20 {
            return 98
        }
    }
    a = [40, 50]
    return a[0]
}"
40)

run_slice_pos(slice_packed_i8
"func main() -> int {
    let x: i8 = 11i8
    let y: i8 = 22i8
    let z: i8 = 33i8
    let a = [x, y, z]
    let s = a[1..3]
    let sum: i8 = s[0] + s[1]
    if sum == 55i8 {
        return 55
    }
    return 1
}"
55)

run_slice_neg(neg_move_while_aliased_slice
"func main() -> int {
    let a = [1, 2, 3]
    let s1 = a[0..2]
    let s2 = s1
    let b = move a
    return s2[0]
}"
"Cannot move 'a' while borrowed")

function(run_slice_rt_neg name source expect_regex)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")

    execute_process(COMMAND "${CASPRIX_EXE}" --execute -O0 "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(NOT errv MATCHES "${expect_regex}")
        message(FATAL_ERROR "${name} CVM did not report '${expect_regex}' (rc=${rc}):\n${errv}\n${outv}")
    endif()

    set(direct_base "${OUTPUT_DIR}/${name}_direct")
    execute_process(COMMAND "${CASPRIX_EXE}" --mir-native-direct -O0
            -o "${direct_base}" "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${name} direct compile failed (${rc}):\n${errv}\n${outv}")
    endif()
    execute_process(COMMAND "${direct_base}${EXE_SUFFIX}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 30)
    if(rc EQUAL 0 OR NOT errv MATCHES "${expect_regex}")
        message(FATAL_ERROR "${name} direct did not abort with '${expect_regex}' (rc=${rc}):\n${errv}\n${outv}")
    endif()
endfunction()

run_slice_rt_neg(rt_slice_oob_inside_backing
"func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[1..3]
    return s[2]
}"
"slice index out of bounds")

run_slice_rt_neg(rt_slice_oob_neg
"func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[1..3]
    return s[-1]
}"
"slice index out of bounds")

run_slice_rt_neg(rt_slice_inverted_range
"func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[3..1]
    return 0
}"
"invalid slice range")

run_slice_rt_neg(rt_slice_range_past_len
"func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[0..5]
    return 0
}"
"invalid slice range")

run_slice_pos(slice_arg_subrange
"func sum2(s: [int]) -> int {
    return s[0] + s[1]
}
func main() -> int {
    let a = [10, 20, 30, 40]
    return sum2(a[1..3])
}"
50)

run_slice_pos(slice_arg_nested_and_var
"func sum2(s: [int]) -> int {
    return s[0] + s[1]
}
func main() -> int {
    let a = [10, 20, 30, 40, 50]
    let s = a[1..4]
    let t = s[1..3]
    return sum2(t)
}"
70)

run_slice_pos(slice_arg_packed_i8
"func sum_i8(s: [i8]) -> int {
    let tot: i8 = s[0] + s[1]
    if tot == 55i8 {
        return 55
    }
    return 1
}
func main() -> int {
    let x: i8 = 11i8
    let y: i8 = 22i8
    let z: i8 = 33i8
    let a = [x, y, z]
    return sum_i8(a[1..3])
}"
55)

run_slice_pos(slice_arg_multi_and_stack
"func mix(a: int, b: int, s1: [int], c: int, s2: [int], d: int) -> int {
    return a + b + s1[0] + c + s2[1] + d
}
func main() -> int {
    let arr = [10, 20, 30, 40]
    return mix(1, 2, arr[0..2], 3, arr[2..4], 4)
}"
60)

run_slice_pos(slice_arg_empty
"func ignore_slice(s: [int]) -> int {
    return 9
}
func main() -> int {
    let a = [1, 2, 3]
    return ignore_slice(a[2..2])
}"
9)

run_slice_neg(neg_return_slice_param
"func bad(s: [int]) -> int {
    return s
}"
"Cannot return borrowed slice")

run_slice_rt_neg(rt_slice_arg_oob_in_callee
"func bad(s: [int]) -> int {
    return s[2]
}
func main() -> int {
    let a = [10, 20, 30, 40]
    return bad(a[1..3])
}"
"slice index out of bounds")

message("slice lifetime safety regression passed")
