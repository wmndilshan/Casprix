# Cross-backend regression suite for explicit &Class / &mut Class borrowed
# parameters, borrow aliasing conflicts, and explicit drop(x) -> MIR_DROP.
# Verifies CVM (no unreclaimed objects), direct native (regalloc + spill-all), and
# --native at O0 & O2, plus compile-time negative rejections.

include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(borrow_read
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

managed_case(borrow_mut_field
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

managed_case(borrow_nested_and_shared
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

managed_case(drop_shared_survives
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

managed_case(drop_then_reinit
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

managed_case(drop_conditional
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

managed_case(take_owned_retains_caller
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

managed_reject(neg_return_borrowed_param
"class Box {
    mut val: int
}
func bad(b: &Box) -> Box {
    return b
}"
"Cannot return borrowed parameter")

managed_reject(neg_store_borrowed_param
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

managed_reject(neg_mutate_via_shared_borrow
"class Box {
    mut val: int
}
func bad(b: &Box) -> void {
    b.val = 5
}"
"Cannot mutate field through immutable borrow")

managed_reject(neg_conflict_shared_mut_call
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

managed_reject(neg_conflict_mut_mut_call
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

managed_reject(neg_double_drop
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

managed_reject(neg_use_after_drop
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

managed_reject(neg_drop_after_move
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

managed_reject(neg_drop_borrowed_param
"class Box {
    mut val: int
}
func bad(b: &Box) -> void {
    drop(b)
}"
"Cannot drop borrowed parameter")

managed_reject(neg_transfer_borrowed_to_owned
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
