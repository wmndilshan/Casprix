# Cross-backend regression for ARC-managed mutable strbuf.
# Verifies creation, append, growth, clear, to_string snapshot independence,
# function args/returns, class fields, aliasing, cyclic leaf cleanup, drop(sb),
# and compile-time safety rejections across CVM (live_objects=0), direct native
# (regalloc + spill-all), and --native at O0 and O2.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing managed strbuf test arguments")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
else()
    set(EXE_SUFFIX "")
endif()

function(run_strbuf_case name source expect)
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
        if(errv MATCHES "LeakSanitizer" OR errv MATCHES "detected memory leaks")
            message(FATAL_ERROR "${name} CVM O${level} reported sanitizer leak:\n${errv}")
        endif()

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

function(run_strbuf_neg name source needle)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    execute_process(COMMAND "${CASPRIX_EXE}" --execute -O0 "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(rc EQUAL 0)
        message(FATAL_ERROR "${name} unexpectedly succeeded:\n${outv}\n${errv}")
    endif()
    if(NOT "${errv}\n${outv}" MATCHES "${needle}")
        message(FATAL_ERROR "${name} missing diagnostic '${needle}':\n${errv}\n${outv}")
    endif()
endfunction()

run_strbuf_case(strbuf_basic_growth
"func main() -> int {
    mut sb: strbuf = strbuf_new()
    sb.append(\"hello \")
    sb.append(\"casprix \")
    sb.append(\"strbuf!\")
    let snap = sb.to_string()
    let ln = sb.len()
    sb.clear()
    if sb.len() == 0i64 {
        if ln == 21i64 {
            if snap == \"hello casprix strbuf!\" {
                return 7
            }
        }
    }
    return 1
}"
7)

run_strbuf_case(strbuf_with_cap_and_from
"func make_buf() -> strbuf {
    mut b: strbuf = strbuf_from(\"ab\")
    b.append(\"cd\")
    return b
}
func main() -> int {
    mut sb: strbuf = strbuf_with_cap(4)
    let other: strbuf = make_buf()
    sb.append(other)
    sb.append(\"efghijklmnop\")
    if sb.len() == 16i64 {
        if sb.cap() >= 16i64 {
            if sb.to_string() == \"abcdefghijklmnop\" {
                return 11
            }
        }
    }
    return 2
}"
11)

run_strbuf_case(strbuf_in_cycle_and_field
"class Node {
    mut next: Node
    mut buf: strbuf
}
func main() -> int {
    let a: Node = new Node()
    let b: Node = new Node()
    a.buf = strbuf_from(\"alpha\")
    b.buf = strbuf_from(\"beta\")
    a.next = b
    b.next = a
    if a.buf.to_string() != b.buf.to_string() {
        return 13
    }
    return 3
}"
13)

run_strbuf_case(strbuf_drop_and_reinit
"func main() -> int {
    mut sb: strbuf = strbuf_from(\"first\")
    drop(sb)
    sb = strbuf_from(\"second\")
    if sb.to_string() == \"second\" {
        return 17
    }
    return 4
}"
17)

run_strbuf_neg(neg_strbuf_slice
"func main() -> int {
    mut sb: strbuf = strbuf_from(\"abc\")
    let s = sb[0..2]
    return 0
}"
"Cannot index or slice mutable strbuf")

run_strbuf_neg(neg_strbuf_index
"func main() -> int {
    mut sb: strbuf = strbuf_from(\"abc\")
    let c = sb[0]
    return 0
}"
"Cannot index or slice mutable strbuf")

run_strbuf_neg(neg_strbuf_mutate_immutable
"func main() -> int {
    let sb: strbuf = strbuf_from(\"abc\")
    sb.append(\"x\")
    return 0
}"
"Cannot mutate immutable strbuf")

run_strbuf_neg(neg_strbuf_mutate_borrowed
"func main() -> int {
    mut sb: strbuf = strbuf_from(\"abc\")
    let r = &sb
    sb.append(\"x\")
    return 0
}"
"Cannot mutate strbuf .* while borrowed")

run_strbuf_neg(neg_strbuf_implicit_from_string
"func main() -> int {
    let sb: strbuf = \"abc\"
    return 0
}"
"mismatch|incompatible|strbuf")

message("managed strbuf cross-backend regression passed")
