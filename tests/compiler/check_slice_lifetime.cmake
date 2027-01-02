# Permanent regression for borrowed slice lifetime safety.
# Positive cases: full-range and subrange slices across CVM (no unreclaimed objects),
# direct native (regalloc + spill-all), and --native at O0 & O2.
# Negative cases: compile-time rejection of returning a slice borrowing a local,
# moving or reassigning a backing array while borrowed, and storing a slice in
# a class field.

include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(slice_full
"func main() -> int {
    let a = [10, 20, 30]
    let s = a[0..3]
    return s[0] + s[2]
}"
40)

managed_case(slice_subrange
"func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[1..3]
    return s[0] + s[1]
}"
50)

managed_reject(neg_return_local_slice
"func bad() -> int {
    let a = [1, 2, 3]
    let s = a[0..2]
    return s
}"
"Cannot return slice borrowing local variable")

managed_reject(neg_move_while_sliced
"func main() -> int {
    let a = [1, 2, 3]
    let s = a[0..2]
    let b = move a
    return s[0]
}"
"Cannot move 'a' while borrowed")

managed_reject(neg_reassign_while_sliced
"func main() -> int {
    mut a: Array = [1, 2, 3]
    let s = a[0..2]
    a = [4, 5, 6]
    return s[0]
}"
"Cannot assign to 'a' while borrowed")

managed_reject(neg_store_slice_in_field
"class Holder {
    mut x: int
}
func main() -> int {
    let a = [1, 2, 3]
    let s = a[0..2]
    let h = new Holder()
    h.x = s
    return 0
}"
"Cannot store borrowed slice into class field")

managed_case(slice_empty
"func main() -> int {
    let a = [10, 20, 30]
    let s = a[2..2]
    return a[1]
}"
20)

managed_case(slice_nested
"func main() -> int {
    let a = [10, 20, 30, 40, 50]
    let s = a[1..4]
    let t = s[1..3]
    return t[0] + t[1]
}"
70)

managed_case(slice_alias
"func main() -> int {
    let a = [10, 20, 30]
    let s1 = a[0..2]
    let s2 = s1
    return s2[0] + s2[1]
}"
30)

managed_case(slice_shadowed_owner
"func main() -> int {
    mut a: Array = [10, 20, 30]
    if true {
        let s = a[0..2]
        let a = [1, 2]
        if a[0] != 1 {
            return 99
        }
        if s[1] != 20 {
            return 98
        }
    }
    a = [40, 50]
    return a[0]
}"
40)

managed_case(slice_packed_i8
"func main() -> int {
    let x: i8 = 11i8
    let y: i8 = 22i8
    let z: i8 = 33i8
    let a = [x, y, z]
    let s = a[1..3]
    let sum: i8 = s[0] + s[1]
    if sum == 55i8 {
        return 55
    }
    return 1
}"
55)

managed_reject(neg_move_while_aliased_slice
"func main() -> int {
    let a = [1, 2, 3]
    let s1 = a[0..2]
    let s2 = s1
    let b = move a
    return s2[0]
}"
"Cannot move 'a' while borrowed")

managed_trap(rt_slice_oob_inside_backing
"func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[1..3]
    return s[2]
}"
"slice index out of bounds")

managed_trap(rt_slice_oob_neg
"func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[1..3]
    return s[-1]
}"
"slice index out of bounds")

managed_trap(rt_slice_inverted_range
"func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[3..1]
    return 0
}"
"invalid slice range")

managed_trap(rt_slice_range_past_len
"func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[0..5]
    return 0
}"
"invalid slice range")

managed_case(slice_arg_subrange
"func sum2(s: [int]) -> int {
    return s[0] + s[1]
}
func main() -> int {
    let a = [10, 20, 30, 40]
    return sum2(a[1..3])
}"
50)

managed_case(slice_arg_nested_and_var
"func sum2(s: [int]) -> int {
    return s[0] + s[1]
}
func main() -> int {
    let a = [10, 20, 30, 40, 50]
    let s = a[1..4]
    let t = s[1..3]
    return sum2(t)
}"
70)

managed_case(slice_arg_packed_i8
"func sum_i8(s: [i8]) -> int {
    let tot: i8 = s[0] + s[1]
    if tot == 55i8 {
        return 55
    }
    return 1
}
func main() -> int {
    let x: i8 = 11i8
    let y: i8 = 22i8
    let z: i8 = 33i8
    let a = [x, y, z]
    return sum_i8(a[1..3])
}"
55)

managed_case(slice_arg_multi_and_stack
"func mix(a: int, b: int, s1: [int], c: int, s2: [int], d: int) -> int {
    return a + b + s1[0] + c + s2[1] + d
}
func main() -> int {
    let arr = [10, 20, 30, 40]
    return mix(1, 2, arr[0..2], 3, arr[2..4], 4)
}"
60)

managed_case(slice_arg_empty
"func ignore_slice(s: [int]) -> int {
    return 9
}
func main() -> int {
    let a = [1, 2, 3]
    return ignore_slice(a[2..2])
}"
9)

managed_reject(neg_return_slice_param
"func bad(s: [int]) -> int {
    return s
}"
"Cannot return borrowed slice")

managed_trap(rt_slice_arg_oob_in_callee
"func bad(s: [int]) -> int {
    return s[2]
}
func main() -> int {
    let a = [10, 20, 30, 40]
    return bad(a[1..3])
}"
"slice index out of bounds")

# A slice may not leave the function whose array it points into.
managed_reject(slice_from_lambda
"func main() -> int { let a: Array<int> = [1,2,3]
 let f = |x: int| => a[0..x]
 return 0 }"
"Cannot return borrowed slice")

managed_reject(slice_from_method
"class Box { mut a: Array<int>
 func f() -> [int] { return this.a[0..1] } }
func main() -> int { return 0 }"
"Cannot return borrowed slice")

managed_reject(slice_in_module_variable
"mut g: [int] = [1,2][0..1]
func f() { let a: Array<int> = [1,2,3]
 g = a[0..2] }
func main() -> int { f()
 return g[0] }"
"Cannot store borrowed slice in a module variable")

# An outer slice keeps the inner array alive.
managed_case(slice_outlives_block
"func main() -> int { let o: Array<int> = [9]
 mut s: [int] = o[0..1]
 if (o[0] == 9) { let a: Array<int> = [1,2,3]
 s = a[0..2] }
 return s[0] }"
1 LEGACY)

# After the block, `a` is the outer array again: the slice does not borrow it.
managed_case(slice_of_shadowing_array
"func main() -> int { mut a: Array<int> = [9]
 mut s: [int] = a[0..1]
 { let a: Array<int> = [1,2,3]
 s = a[1..3] }
 a = [5]
 return s[1] * 10 + a[0] }"
35)

# Unless there is a way past the block.
managed_reject(slice_of_outer_array_on_one_path
"func main() -> int { mut a: Array<int> = [9]
 mut s: [int] = a[0..1]
 if (a[0] == 9) { let a: Array<int> = [1,2,3]
 s = a[1..3] }
 a = [5]
 return s[0] }"
"Cannot assign to 'a' while borrowed")

managed_reject(return_slice_of_inner_array
"func f() -> [int] { let o: Array<int> = [9]
 mut s: [int] = o[0..1]
 if (o[0] == 9) { let a: Array<int> = [1,2,3]
 s = a[0..2] }
 return s }
func main() -> int { return 0 }"
"Cannot return")

message("slice lifetime safety regression passed")

# A loop reads elements of the declared type, at their own distance.
managed_case(element_types
"class P { public mut v: int
 func P(v: int) -> void { this.v = v } }
func wide(a: [i64]) -> int { mut n: int = 0
 for x in a { if x == 4294967296i64 { n += 1 } }
 return n }
func bytes(a: [u8]) -> int { mut n: int = 0
 for x in a { if x == 200u8 { n += 2 } }
 return n }
func text(a: [string]) -> int { mut n: int = 0
 for x in a { if x == \"ab\" { n += 4 } }
 return n }
func objects(a: [P]) -> int { mut n: int = a[1].v
 for x in a { n += x.v }
 return n }
func rows(a: [Array<i64>]) -> int { mut n: int = 0
 for r in a { for x in r { if x == 4i64 { n += 64 } } }
 return n }
func main() -> int { let w: Array<i64> = [1i64, 4294967296i64]
 let b: Array<u8> = [200u8, 7u8]
 let t: Array<string> = [\"x\", \"a\" + \"b\"]
 let p: Array<P> = [new P(8), new P(16)]
 let r: Array<Array<i64>> = [[1i64, 2i64], [3i64, 4i64]]
 return wide(w[0..2]) + bytes(b[0..2]) + text(t[0..2]) + objects(p[0..2]) + rows(r[0..2]) }"
111)

managed_case(element_types_float
"func sum(a: [f64]) -> f64 { mut t: f64 = 0.0
 for x in a { t += x }
 return t }
func main() -> int { let a: Array<f64> = [1.0, 2.0, 4.0]
 if sum(a[1..3]) == 6.0 { return 1 }
 return 0 }"
1 NO_DIRECT)

managed_reject(element_type_mismatch
"func first(a: [i64]) -> i64 { return a[0] }
func main() -> int { let a: Array<int> = [1, 2]
 if first(a[0..2]) == 1i64 { return 1 }
 return 0 }"
"element type mismatch")

managed_case(element_types_enum
"enum C { Red, Green }
func greens(a: [C]) -> int { mut n: int = 0
 for x in a { if x == C.Green { n += 1 } }
 if a[0] == C.Red { n += 4 }
 return n }
func main() -> int { let a: Array<C> = [C.Red, C.Green, C.Green]
 return greens(a[0..3]) }"
6)
