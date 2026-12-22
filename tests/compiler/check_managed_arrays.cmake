# Permanent cross-backend regression for heap dynamic array literals.
# Verifies slot 0 metadata preservation (fixes historical CVM 0xC0000005 crash),
# length at slot 1, elements starting at slot 2, no redundant retain on fresh
# array literals, element read/write, and managed class element cycle reclaim.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing managed array test arguments")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
else()
    set(EXE_SUFFIX "")
endif()

function(run_array_case name source expect)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        if(level EQUAL 0)
            set(opt_flag -O0)
        else()
            set(opt_flag --opt-level=2)
        endif()

        # CVM: must return expected value AND report zero live objects.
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
        if(errv MATCHES "LeakSanitizer" OR errv MATCHES "detected memory leaks")
            message(FATAL_ERROR "${name} CVM O${level} reported sanitizer leak:\n${errv}")
        endif()

        # Direct native (register allocation enabled)
        set(direct_base "${OUTPUT_DIR}/${name}_direct_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --keep-asm --mir-native-direct ${opt_flag}
                -o "${direct_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} direct O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${direct_base}${EXE_SUFFIX}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} direct O${level} returned ${rc}, expected ${expect}")
        endif()

        # Direct native (spill-all mode)
        set(spill_base "${OUTPUT_DIR}/${name}_spill_o${level}")
        execute_process(COMMAND "${CMAKE_COMMAND}" -E env "CASPRIX_DIRECT_SPILL_ALL=1"
                "${CASPRIX_EXE}" --mir-native-direct ${opt_flag}
                -o "${spill_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} spill-all O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${spill_base}${EXE_SUFFIX}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} spill-all O${level} returned ${rc}, expected ${expect}")
        endif()

        # MIR -> C -> native
        set(native_base "${OUTPUT_DIR}/${name}_native_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --native ${opt_flag}
                -o "${native_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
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

run_array_case(prim_read
"func main() -> int {
    let a = [10, 20, 30]
    return a[1]
}"
20)

run_array_case(prim_empty
"func main() -> int {
    let a = []
    return 4
}"
4)

run_array_case(prim_write
"func main() -> int {
    mut a: Array = [1, 2, 3]
    a[2] = 17
    return a[0] + a[2]
}"
18)

run_array_case(managed_elem_cycle
"class Node {
    mut next: Node
    mut val: int
}
func main() -> int {
    let a = new Node()
    let b = new Node()
    a.val = 5
    b.val = 9
    a.next = b
    b.next = a
    let arr = [a, b]
    return a.val + b.val
}"
14)

# 70 managed elements — exceeds the historical 64-offset cap!
set(elems70 "")
foreach(i RANGE 0 69)
    if(i GREATER 0)
        string(APPEND elems70 ", ")
    endif()
    string(APPEND elems70 "n")
endforeach()
run_array_case(managed_70_elems
"class Node {
    mut val: int
}
func main() -> int {
    let n = new Node()
    n.val = 19
    let arr = [${elems70}]
    return n.val
}"
19)

# Negative runtime bounds-check tests (must trap on CVM and abort on native).
function(run_oob_case name source)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")

    execute_process(COMMAND "${CASPRIX_EXE}" --execute -O0 "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(NOT errv MATCHES "out of bounds")
        message(FATAL_ERROR "${name} CVM did not report out of bounds (rc=${rc}):\n${errv}\n${outv}")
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
    if(rc EQUAL 0 OR NOT errv MATCHES "out of bounds")
        message(FATAL_ERROR "${name} direct did not abort out of bounds (rc=${rc}):\n${errv}\n${outv}")
    endif()
endfunction()

run_oob_case(oob_pos
"func main() -> int {
    let a = [1, 2, 3]
    return a[3]
}")

run_oob_case(oob_neg
"func main() -> int {
    let a = [1, 2, 3]
    return a[-1]
}")

run_oob_case(oob_empty
"func main() -> int {
    let a = []
    return a[0]
}")

run_array_case(packed_i8
"func main() -> int {
    let x: i8 = 12i8
    let y: i8 = 25i8
    let z: i8 = -5i8
    let a = [x, y, z]
    let sum: i8 = a[0] + a[1] + a[2]
    if sum == 32i8 {
        if a[2] < 0i8 {
            return 32
        }
    }
    return 1
}"
32)

run_array_case(packed_u8
"func main() -> int {
    let x: u8 = 200u8
    let y: u8 = 10u8
    let a = [x, y]
    let diff: u8 = a[0] - a[1]
    if diff == 190u8 {
        if a[0] > a[1] {
            return 190
        }
    }
    return 1
}"
190)

run_array_case(packed_i16
"func main() -> int {
    let x: i16 = 30i16
    let y: i16 = -7i16
    let a = [x, y]
    let sum: i16 = a[0] + a[1]
    if sum == 23i16 {
        if a[1] < 0i16 {
            return 23
        }
    }
    return 1
}"
23)

run_array_case(packed_i32
"func main() -> int {
    let a = [100, -40, 15]
    return a[0] + a[1] + a[2]
}"
75)

run_array_case(packed_bool
"func main() -> int {
    let a = [true, false, true]
    if a[0] {
        if a[1] {
            return 1
        }
        if a[2] {
            return 7
        }
    }
    return 1
}"
7)

message("managed arrays cross-backend regression passed")
