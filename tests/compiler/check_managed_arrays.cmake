# Permanent cross-backend regression for heap dynamic array literals.
# Verifies slot 0 metadata preservation (fixes historical CVM 0xC0000005 crash),
# length at slot 1, elements starting at slot 2, no redundant retain on fresh
# array literals, element read/write, and managed class element cycle reclaim.

include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(prim_read
"func main() -> int {
    let a = [10, 20, 30]
    return a[1]
}"
20)

managed_case(prim_empty
"func main() -> int {
    let a = []
    return 4
}"
4)

managed_case(prim_write
"func main() -> int {
    mut a: Array = [1, 2, 3]
    a[2] = 17
    return a[0] + a[2]
}"
18)

managed_case(managed_elem_cycle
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
managed_case(managed_70_elems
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
managed_trap(oob_pos
"func main() -> int {
    let a = [1, 2, 3]
    return a[3]
}"
"out of bounds")

managed_trap(oob_neg
"func main() -> int {
    let a = [1, 2, 3]
    return a[-1]
}"
"out of bounds")

managed_trap(oob_empty
"func main() -> int {
    let a = []
    return a[0]
}"
"out of bounds")

managed_case(packed_i8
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

managed_case(packed_u8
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

managed_case(packed_i16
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

managed_case(packed_i32
"func main() -> int {
    let a = [100, -40, 15]
    return a[0] + a[1] + a[2]
}"
75)

managed_case(packed_bool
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
