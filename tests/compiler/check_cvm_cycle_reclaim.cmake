# Permanent CVM cycle-reclaim regression.
# Success requires the program result, a zero live-object count after VM
# teardown, and no LeakSanitizer report when the compiler is instrumented.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED OUTPUT_DIR)
    message(FATAL_ERROR "missing CVM cycle reclaim arguments")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
set(src "${OUTPUT_DIR}/cycle.cpx")
file(WRITE "${src}"
"class Node {
    mut next: Node
}
func main() -> int {
    let a = new Node()
    let b = new Node()
    a.next = b
    b.next = a
    return 2
}
")

set(nested "${OUTPUT_DIR}/nested_parent_cycle.cpx")
file(WRITE "${nested}"
"class Node {
    mut next: Node
}
class Box {
    mut child: Node
}
func main() -> int {
    let box = new Box()
    if true {
        let a = new Node()
        let b = new Node()
        a.next = b
        b.next = a
        box.child = a
    }
    return 2
}
")

foreach(level IN ITEMS 0 2)
    if(level EQUAL 0)
        set(opt_flag -O0)
    else()
        set(opt_flag --opt-level=2)
    endif()
    foreach(fixture IN ITEMS "${src}" "${nested}")
        execute_process(COMMAND "${CASPRIX_EXE}" --execute ${opt_flag} "${fixture}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
        if(NOT "${rc}" STREQUAL "2")
            message(FATAL_ERROR "CVM cycle O${level} ${fixture} returned ${rc}, expected 2:\n${errv}\n${outv}")
        endif()
        if(NOT errv MATCHES "CVM_ARC_STATS live_objects=0 .*unreclaimed=0")
            message(FATAL_ERROR "CVM cycle O${level} ${fixture} did not report zero live objects:\n${errv}")
        endif()
        if(errv MATCHES "LeakSanitizer" OR errv MATCHES "detected memory leaks")
            message(FATAL_ERROR "CVM cycle O${level} ${fixture} leaked under sanitizer observation:\n${errv}")
        endif()
    endforeach()
endforeach()

message("CVM cycle reclaim: O0 and O2 reported live_objects=0")
