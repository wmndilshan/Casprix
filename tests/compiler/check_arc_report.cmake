# --arc-report classifies the retains of a program and changes nothing.
file(MAKE_DIRECTORY "${OUTPUT_DIR}")
function(report name source)
    file(WRITE "${OUTPUT_DIR}/${name}.cpx" "${source}")
    execute_process(COMMAND "${CASPRIX_EXE}" --check-only --arc-report --opt-level=0 "${OUTPUT_DIR}/${name}.cpx"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${name} failed (${rc}):\n${outv}\n${errv}")
    endif()
    foreach(line IN LISTS ARGN)
        if(NOT outv MATCHES "${line}")
            message(FATAL_ERROR "${name}: no line \"${line}\" in:\n${outv}")
        endif()
    endforeach()
endfunction()

set(node "class Node { mut v: int
 mut next: Node }
func give(n: Node) -> int { return n.v }
")
report(plain "${node}
func hand_over() -> int { let n: Node = new Node()
 return give(n) }
func used_twice() -> int { let n: Node = new Node()
 let a: int = give(n)
 return a + n.v }
func main() -> int { return hand_over() + used_twice() }
"
    "ARC hand_over: retains=1 releases=1 adjacent=0 handover=1 guard=0 borrow=0 kept=0 throwing=0 crossing=0"
    "ARC used_twice: retains=1 releases=1 adjacent=0 handover=0 guard=0 borrow=0 kept=1 throwing=0 crossing=0"
    "ARC total: retains=2 releases=3 adjacent=0 handover=1 guard=0 borrow=0 kept=1 throwing=0 crossing=0")

# The release waits behind the exception test, on both of its branches.
report(throwing "${node}
class E { mut v: int }
func risky(n: Node) -> int { if n.v > 9 { throw new E() } return n.v }
func can_throw() -> int { let n: Node = new Node()
 return risky(n) }
func main() -> int { try { return can_throw() } catch (e: E) { return 1 } }
"
    "ARC can_throw: retains=1 releases=2 adjacent=0 handover=0 guard=0 borrow=0 kept=0 throwing=1 crossing=0")
