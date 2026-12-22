# Cross-backend regression suite for explicit &Class / &mut Class borrowed
# parameters, borrow aliasing conflicts, and explicit drop(x) -> MIR_DROP.
# Verifies CVM (live_objects=0), direct native (regalloc + spill-all), and
# --native at O0 & O2, plus compile-time negative rejections.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing explicit ownership test arguments")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
else()
    set(EXE_SUFFIX "")
endif()

function(run_own_pos name source expect)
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
        execute_process(COMMAND "${CASPRIX_EXE}" --mir-native-direct ${opt_flag}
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

function(run_own_neg name source expect_regex)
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

run_own_pos(borrow_read
"class Box {
    mut val: int
}
func read_box(b: &Box) -> int {
    return b.val
}
func main() -> int {
    let b = new Box()
    b.val = 14
    let r = read_box(&b)
    return r + b.val
}"
28)

run_own_pos(borrow_mut_field
"class Box {
    mut val: int
}
func bump(b: &mut Box) -> void {
    b.val = b.val + 5
}
func main() -> int {
    mut b: Box = new Box()
    b.val = 10
    bump(&mut b)
    bump(&mut b)
    return b.val
}"
20)

run_own_pos(borrow_nested_and_shared
"class Box {
    mut val: int
}
func leaf(b: &Box) -> int {
    return b.val
}
func both(x: &Box, y: &Box) -> int {
    return leaf(x) + leaf(y)
}
func main() -> int {
    let b = new Box()
    b.val = 9
    return both(&b, &b)
}"
18)

run_own_pos(drop_shared_survives
"class Box {
    mut val: int
}
func main() -> int {
    let a = new Box()
    a.val = 23
    let b = a
    drop(a)
    return b.val
}"
23)

run_own_pos(drop_then_reinit
"class Box {
    mut val: int
}
func main() -> int {
    mut a: Box = new Box()
    a.val = 11
    drop(a)
    a = new Box()
    a.val = 31
    return a.val
}"
31)

run_own_pos(drop_conditional
"class Box {
    mut val: int
}
func choose(flag: bool) -> int {
    let a = new Box()
    a.val = 7
    if flag {
        drop(a)
        return 17
    }
    return a.val
}
func main() -> int {
    return choose(true) + choose(false)
}"
24)

run_own_pos(take_owned_retains_caller
"class Box {
    mut val: int
}
func peek_owned(b: Box) -> int {
    return b.val
}
func main() -> int {
    let b = new Box()
    b.val = 12
    let r = peek_owned(b)
    return r + b.val
}"
24)

run_own_neg(neg_return_borrowed_param
"class Box {
    mut val: int
}
func bad(b: &Box) -> Box {
    return b
}"
"Cannot return borrowed parameter")

run_own_neg(neg_store_borrowed_param
"class Box {
    mut val: int
}
class Holder {
    mut inner: Box
}
func bad(h: &mut Holder, b: &Box) -> void {
    h.inner = b
}"
"Cannot store borrowed reference into class field")

run_own_neg(neg_mutate_via_shared_borrow
"class Box {
    mut val: int
}
func bad(b: &Box) -> void {
    b.val = 5
}"
"Cannot mutate field through immutable borrow")

run_own_neg(neg_conflict_shared_mut_call
"class Box {
    mut val: int
}
func pair(a: &Box, b: &mut Box) -> int {
    return a.val + b.val
}
func main() -> int {
    mut b: Box = new Box()
    return pair(&b, &mut b)
}"
"Cannot borrow 'b' mutably while borrowed")

run_own_neg(neg_conflict_mut_mut_call
"class Box {
    mut val: int
}
func pair(a: &mut Box, b: &mut Box) -> int {
    return a.val + b.val
}
func main() -> int {
    mut b: Box = new Box()
    return pair(&mut b, &mut b)
}"
"Cannot borrow 'b' mutably while borrowed")

run_own_neg(neg_double_drop
"class Box {
    mut val: int
}
func main() -> int {
    let b = new Box()
    drop(b)
    drop(b)
    return 0
}"
"Use of moved value")

run_own_neg(neg_use_after_drop
"class Box {
    mut val: int
}
func main() -> int {
    let b = new Box()
    b.val = 3
    drop(b)
    return b.val
}"
"Use of moved value")

run_own_neg(neg_drop_after_move
"class Box {
    mut val: int
}
func main() -> int {
    let b = new Box()
    let c = move b
    drop(b)
    return c.val
}"
"Use of moved value")

run_own_neg(neg_drop_borrowed_param
"class Box {
    mut val: int
}
func bad(b: &Box) -> void {
    drop(b)
}"
"Cannot drop borrowed parameter")

run_own_neg(neg_transfer_borrowed_to_owned
"class Box {
    mut val: int
}
func take(b: Box) -> int {
    return b.val
}
func bad(b: &Box) -> int {
    return take(b)
}"
"Cannot move or transfer borrowed reference")

message("explicit ownership regression passed")
