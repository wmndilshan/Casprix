# Reference counting that the optimizer removes, and cases where it must not.
# managed_case checks results and that nothing is left allocated; a sanitizer
# build of the compiler also finds an object that was freed too early.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

# The callee drops the object and goes on using a borrowed part of it.
managed_case(replaced_param
"class Box { mut v: int
 mut next: Box }
func f(b: Box, part: &Box) -> int { b = new Box()
 b.v = 1
 return b.v + part.v }
func main() -> int { let b: Box = new Box()
 b.v = 4
 b.next = new Box()
 b.next.v = 5
 return f(b, &b.next) }"
6)

# The object belongs to a field that the callee replaces.
managed_case(cleared_field
"class Box { mut v: int }
class Holder { mut item: Box }
func f(b: Box, h: &mut Holder) -> int { h.item = new Box()
 return b.v }
func main() -> int { let h: Holder = new Holder()
 h.item = new Box()
 h.item.v = 7
 return f(h.item, &mut h) + h.item.v }"
7)

# A part of the object is read after the call.
managed_case(read_after
"class Box { mut v: int
 mut next: Box }
func f(b: Box) -> int { return b.v }
func main() -> int { let b: Box = new Box()
 b.v = 6
 b.next = new Box()
 b.next.v = 7
 let r: int = f(b)
 return r + b.next.v }"
13)

# Passed twice, and one of the two is replaced.
managed_case(twice
"class Box { mut v: int }
func f(a: Box, b: Box) -> int { a = new Box()
 return a.v + b.v }
func main() -> int { let b: Box = new Box()
 b.v = 6
 let x: int = f(b, b)
 return x + f(b, b) }"
12)

# The callee keeps it.
managed_case(stored
"class Box { mut v: int }
class Holder { mut item: Box }
func keep(h: &mut Holder, b: Box) -> void { h.item = b }
func make() -> Holder { let h: Holder = new Holder()
 let b: Box = new Box()
 b.v = 8
 keep(&mut h, b)
 return h }
func main() -> int { let h: Holder = make()
 return h.item.v }"
8)

# It dies on both ways out of a call, or lives on in the exception.
managed_case(throws
"class Box { mut v: int }
class E { mut b: Box }
func f(b: Box) -> int { if b.v > 5 { let e: E = new E()
 e.b = b
 throw e }
 return b.v }
func g(n: int) -> int { let b: Box = new Box()
 b.v = n
 return f(b) }
func main() -> int { let low: int = g(3)
 try { return g(18) } catch (e: E) { return e.b.v + low }
 return 1 }"
21)

# One object dies in each turn, the other one after the loop.
managed_case(in_loop
"class Box { mut v: int }
func f(b: Box) -> int { return b.v }
func main() -> int { mut s: int = 0
 let one: Box = new Box()
 one.v = 1
 for i in 0..10 { let b: Box = new Box()
 b.v = i - 1
 s = s + f(b) + f(one) }
 return s }"
45)

# The callee makes a cycle of it.
managed_case(cycle
"class Node { mut v: int
 mut next: Node }
func tie(n: Node) -> int { n.next = n
 return n.v }
func main() -> int { mut t: int = 0
 for i in 0..4 { let n: Node = new Node()
 n.v = i
 t = t + tie(n) }
 return t }"
6)

# The variable's release is what tells the collector about the cycle. Nothing
# may read the object after the store, or the release is needed anyway.
managed_case(own_cycle
"class Node { mut v: int
 mut next: Node }
func self(i: int) -> int { let a: Node = new Node()
 a.v = i
 a.next = a
 return i }
func main() -> int { mut t: int = 0
 for i in 0..4 { t = t + self(i) }
 return t }"
6)

managed_case(ring
"class Node { mut v: int
 mut next: Node }
func ring(i: int) -> int { let a: Node = new Node()
 let b: Node = new Node()
 let c: Node = new Node()
 a.next = b
 b.next = c
 c.v = i
 c.next = a
 return i }
func main() -> int { mut t: int = 0
 for i in 0..4 { t = t + ring(i) }
 return t }"
6)

# The callee closes the cycle with the reference it was given.
managed_case(closed_by_callee
"class Node { mut v: int
 mut next: Node }
func tie(a: &mut Node, b: Node) -> int { a.next = b
 return b.v }
func same(n: Node) -> Node { return n }
func turn(i: int) -> int { let a: Node = new Node()
 let b: Node = new Node()
 b.v = i
 b.next = a
 let c: Node = new Node()
 c.next = same(c)
 return tie(&mut a, b) }
func main() -> int { mut t: int = 0
 for i in 0..4 { t = t + turn(i) }
 return t }"
6)

# A second variable holds the same object.
managed_case(alias_var
"class Box { mut v: int }
func f(b: Box) -> int { b.v = b.v + 1
 return b.v }
func main() -> int { let a: Box = new Box()
 a.v = 4
 let c: Box = a
 let r: int = f(a)
 return r + f(c) }"
11)

# Receiver and argument are the same object.
managed_case(method_and_arg
"class Box { mut v: int
 func add(o: Box) -> int { return this.v + o.v } }
func main() -> int { let a: Box = new Box()
 a.v = 5
 return a.add(a) }"
10)

# left(<name> <level> <expected text> <source>): what --arc-report counts.
function(left name level expect source)
    managed_shard_gate()
    file(WRITE "${OUTPUT_DIR}/${name}.cpx" "${source}\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env ${ARGN}
            "${CASPRIX_EXE}" --check-only --arc-report --opt-level=${level} "${OUTPUT_DIR}/${name}.cpx"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(NOT rc EQUAL 0 OR NOT outv MATCHES "${expect}")
        message(FATAL_ERROR "${name} (rc=${rc}): no \"${expect}\" in:\n${outv}\n${errv}")
    endif()
endfunction()

set(last_use "class Box { mut v: int }
func see(b: Box) -> int { return b.v }
func main() -> int { let b: Box = new Box()
 b.v = 3
 return see(b) }")
left(handed_over 1 "ARC total: retains=0 releases=1" "${last_use}")
left(handover_off 1 "ARC total: retains=1 releases=2" "${last_use}" CASPRIX_SKIP_PASSES=arc-elision,arc-handover)

left(handed_over_throwing 1 "ARC total: retains=0 releases=6" "class Box { mut v: int }
class E { mut v: int }
func see(b: Box) -> int { if b.v > 5 { throw new E() }
 return b.v }
func middle(n: int) -> int { let b: Box = new Box()
 b.v = n
 return see(b) }
func main() -> int { try { return middle(3) } catch (e: E) { return 1 } }"
CASPRIX_SKIP_PASSES=arc-elision)

# An object that refers to nothing can move into a field; a Node cannot, because
# it may be part of a cycle.
left(moved_leaf 1 "ARC total: retains=0 " "class Box { mut v: int }
class Holder { mut item: Box }
func main() -> int { let h: Holder = new Holder()
 let b: Box = new Box()
 h.item = b
 return 3 }")
left(moved_node 1 "ARC total: retains=1 " "class Node { mut next: Node }
class Holder { mut item: Node }
func main() -> int { let h: Holder = new Holder()
 let b: Node = new Node()
 h.item = b
 return 3 }")

# The method replaces the variable that its own object came from.
set(guarded "class Box { static mut shared: Box
 mut v: int
 func see() -> int { Box.shared = new Box()
 return this.v } }
func main() -> int { Box.shared = new Box()
 Box.shared.v = 6
 return Box.shared.see() }")
managed_case(guarded "${guarded}" 6)
left(guard_stays 1 "ARC total: retains=1 .*guard=1" "${guarded}")

message("reference counting passes passed")
