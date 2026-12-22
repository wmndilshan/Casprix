# Permanent cross-backend regression for managed ARC strings.
# Verifies empty strings, literals, aliasing, concatenation, equality,
# function args/returns, and strings stored in managed class fields across
# CVM (live_objects=0), direct native (regalloc + spill-all), and --native.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing managed string test arguments")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
else()
    set(EXE_SUFFIX "")
endif()

function(run_str_case name source expect)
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

run_str_case(str_empty
"func main() -> int {
    let s = \"\"
    if s == \"\" {
        return 3
    }
    return 0
}"
3)

run_str_case(str_concat_eq
"func main() -> int {
    let a = \"hello \"
    let b = \"world\"
    let c = a + b
    let alias = c
    if alias == \"hello world\" {
        if a != b {
            return 7
        }
    }
    return 1
}"
7)

run_str_case(str_return_and_field
"class Label {
    mut text: string
}
func make_greeting() -> string {
    let g = \"hi \" + \"cpx\"
    return g
}
func main() -> int {
    let lbl = new Label()
    lbl.text = make_greeting()
    if lbl.text == \"hi cpx\" {
        return 11
    }
    return 2
}"
11)

run_str_case(str_in_cycle
"class Node {
    mut next: Node
    mut name: string
}
func main() -> int {
    let a = new Node()
    let b = new Node()
    a.name = \"alpha\"
    b.name = \"beta\"
    a.next = b
    b.next = a
    if a.name != b.name {
        return 13
    }
    return 3
}"
13)

# Legacy AST backend regression (previously crashed with 0xC0000005 on string concat).
set(legacy_input "${OUTPUT_DIR}/legacy_str_concat.cpx")
file(WRITE "${legacy_input}" "func main() -> int {
    let a = \"hi \"
    let b = \"cpx\"
    let c = a + b
    if c == \"wrong\" {
        return 99
    }
    if c == \"hi cpx\" {
        if a != b {
            return 11
        }
    }
    return 0
}\n")
set(legacy_base "${OUTPUT_DIR}/legacy_str_concat")
execute_process(COMMAND "${CASPRIX_EXE}" --legacy-backend -O0
        -o "${legacy_base}" "${legacy_input}"
    WORKING_DIRECTORY "${SOURCE_ROOT}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "legacy_str_concat compile failed (${rc}):\n${errv}\n${outv}")
endif()
execute_process(COMMAND "${legacy_base}${EXE_SUFFIX}"
    WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
if(NOT "${rc}" STREQUAL "11")
    message(FATAL_ERROR "legacy_str_concat returned ${rc}, expected 11")
endif()

message("managed strings cross-backend regression passed")
