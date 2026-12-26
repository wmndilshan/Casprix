# Programs that are larger or nested deeper than the compiler's tables once
# allowed. The interpreter and the C backend have no such limits.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

# generate(<variable> <count> <text>): the text once for each number, with @
# standing for the number.
function(generate out count text)
    math(EXPR last "${count} - 1")
    set(all "")
    foreach(i RANGE ${last})
        string(REPLACE "@" "${i}" one "${text}")
        string(APPEND all "${one}")
    endforeach()
    set(${out} "${all}" PARENT_SCOPE)
endfunction()

string(REPEAT "}\n" 60 close60)
string(REPEAT "}\n" 30 close30)

string(REPEAT "if t < 18 {\n" 60 open)
managed_case(nested_blocks
"func main() -> int { mut t: int = 0
${open} t = t + 18
${close60} return t }"
18 LEGACY)

string(REPEAT "while t < 18 {\n" 60 open)
managed_case(nested_while_loops
"func main() -> int { mut t: int = 0
${open} t = t + 1
${close60} return t }"
18)

string(REPEAT "for b in xs {\n" 30 open)
managed_case(nested_loops_over_objects
"class Box { mut v: int }
func main() -> int { let one: Box = new Box()
 one.v = 6
 let xs: Array<Box> = [one]
 mut t: int = 0
${open} t = t + b.v * 3
${close30} return t }"
18)

generate(objects 600 "let x@: Box = box(1)\nt = t + x@.v\n")
managed_case(many_live_objects
"class Box { mut v: int }
func box(v: int) -> Box { let b: Box = new Box()
 b.v = v
 return b }
func main() -> int { mut t: int = 0
${objects} return t - 582 }"
18)

set(constructors "")
set(params "")
foreach(i RANGE 23)
    string(APPEND constructors " func C(${params}) { this.v = ${i} }\n")
    if(NOT params STREQUAL "")
        string(APPEND params ", ")
    endif()
    string(APPEND params "p${i}: int")
endforeach()
string(REPEAT "1, " 17 args)
managed_case(many_constructors
"class C { mut v: int
${constructors}}
func main() -> int { let c: C = new C(${args}1)
 return c.v }"
18)

# More values than one interpreter frame could once hold, and more blocks than
# the optimizer could. The host compiler needs too long for it at -O2.
function(interpreted name source expect)
    managed_shard_gate()
    file(WRITE "${OUTPUT_DIR}/${name}.cpx" "${source}\n")
    foreach(level IN ITEMS 0 2)
        execute_process(COMMAND "${CASPRIX_EXE}" --execute --opt-level=${level}
                "${OUTPUT_DIR}/${name}.cpx"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
        if(NOT rc EQUAL expect)
            message(FATAL_ERROR "${name} O${level} returned ${rc}, expected ${expect}:\n${errv}\n${outv}")
        endif()
    endforeach()
endfunction()

generate(steps 2500 "if t == @ { t = t + 1 }\n")
interpreted(many_blocks "func main() -> int { mut t: int = 0\n${steps} return t - 2482 }" 18)

# Releasing the first of many objects that hold one another must not recurse.
managed_case(long_list
"class Node { mut next: Node }
class Pair { mut first: Node
 mut all: Array<Node> }
func main() -> int { mut head: Node = new Node()
 for i in 0..60000 { let one: Node = new Node()
 one.next = head
 head = one }
 let p: Pair = new Pair()
 p.first = head
 p.all = [head, head]
 head = new Node()
 return 7 }"
7)

managed_case(long_list_thrown
"class E { mut held: Node }
class Node { mut next: Node }
func f() -> void { mut head: Node = new Node()
 for i in 0..60000 { let one: Node = new Node()
 one.next = head
 head = one }
 let e: E = new E()
 e.held = head
 throw e }
func main() -> int { try { f() } catch (e: E) { return 8 }
 return 1 }"
8)

# Each frame is larger than a page of the stack, so it has to be touched in order.
string(REPEAT "0, " 1100 zeros)
managed_case(large_frames
"func deep(n: int) -> int { mut a: [int; 1101] = [${zeros}0]
 a[n] = n
 if n == 0 { return a[0] }
 return deep(n - 1) + a[n] - n + 1 }
func main() -> int { return deep(32) }"
32)

# Constants for neighbouring elements are written as one table.
generate(ones 1998 "1, ")
managed_case(large_literal
"func main() -> int { let xs: Array<int> = [${ones}7, 13]
 mut t: int = 0
 for x in xs { t = t + x }
 return t - 2000 }"
18)

generate(counted 17 "@, ")
generate(wide 17 "4000000000@, ")
managed_print(literal_extremes
"func main() -> int {
 let a: Array<i64> = [${wide}9223372036854775807, -9223372036854775807]
 let b: Array<int> = [${counted}2147483647, -2147483647]
 print(a[0]) print(a[16]) print(a[17]) print(a[18])
 print(b[16]) print(b[17]) print(b[18])
 return 0 }"
"40000000000\n400000000016\n9223372036854775807\n-9223372036854775807\n16\n2147483647\n-2147483647\n")

# A value that is not constant, a second write and a gap each end a table.
string(REPEAT "1, " 17 ones)
generate(writes 18 "h[@] = @\n")
managed_case(interrupted_literals
"func five() -> int { return 5 }
func main() -> int { let v: int = five()
 let a: Array<int> = [${ones}v, ${ones}v, ${ones}1]
 mut h: Array<int> = [${ones}1, 1, 1, 1]
 ${writes} h[17] = 1
 h[20] = 2
 mut t: int = 0
 for x in a { t = t + x }
 for x in h { t = t + x }
 return t - 185 }"
18)

# Every loop is left by its own break, and the outer ones run on.
generate(open 60 "for it@ in 0..2 {\nif it@ == 1 { break }\n")
interpreted(nested_for_loops "func main() -> int { mut t: int = 0\n${open} t = t + 18\n${close60} return t }" 18)

# The legacy backend has a limit, and says so.
generate(open 40 "for it@ in 0..2 {\n")
string(REPEAT "}\n" 40 close40)
managed_reject_legacy(legacy_nested_loops
"func main() -> int { mut t: int = 0
${open} t = 1
${close40} return t }"
"loops are nested more than 32 deep")

message("large program regression passed")
