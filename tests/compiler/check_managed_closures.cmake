# Cross-backend regression for direct-native indirect calls and ARC-managed
# closure environments (layout: [meta@0][fn@8][capture_i@16+i*8]).
# Verifies noncapturing lambdas, immediate calls, scalar/multi captures,
# managed class/string/array/strbuf captures, aliasing, loop allocation,
# spill-all mode, and fail-closed mutable capture rejection across CVM
# (no unreclaimed objects), direct native (regalloc + spill-all), and --native at O0/O2.

include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(closure_noncapturing
"func main() -> int {
    let inc = |x: int| => x + 1
    let r1 = inc(9)
    let r2 = (|x: int| => x + 2)(3)
    return r1 + r2
}"
15)

managed_case(closure_scalar_multi_and_alias
"func main() -> int {
    let a: int = 10
    let b: int = 7
    let add_ab = |x: int| => x + a + b
    let alias = add_ab
    return add_ab(3) + alias(5)
}"
42)

managed_case(closure_capture_class
"class Box {
    mut val: int
}
func main() -> int {
    let b: Box = new Box()
    b.val = 19
    let get_sum = |x: int| => b.val + x
    let alias = get_sum
    return get_sum(1) + alias(2)
}"
41)

managed_case(closure_capture_string_and_strbuf
"func main() -> int {
    let s = \"ok\"
    mut sb: strbuf = strbuf_from(\"ok\")
    let check = |x: int| -> int {
        if s == sb.to_string() {
            return x + 5
        }
        return 0
    }
    return check(12)
}"
17)

managed_case(closure_capture_array
"func main() -> int {
    let arr = [4, 8, 12]
    let pick = |i: int| => arr[i]
    return pick(0) + pick(2)
}"
16)

managed_case(closure_loop_alloc
"func main() -> int {
    mut total: int = 0
    mut i: int = 0
    while i < 20 {
        let base: int = i
        let f = |x: int| => x + base
        total = total + f(1)
        i = i + 1
    }
    return total - 190
}"
20)

managed_reject_lowering(neg_mutable_capture
"func main() -> int {
    mut count: int = 0
    let inc = |x: int| -> int {
        count = count + x
        return count
    }
    return inc(1)
}"
"mutable captures are not supported")

managed_case(closure_parameter
"func apply(f: lambda(int) -> int, x: int) -> int {
    return f(x)
}
func twice(f: lambda(int) -> int, x: int) -> int {
    return apply(f, apply(f, x))
}
func triple(x: int) -> int {
    return x * 3
}
func main() -> int {
    let k: int = 4
    let add = |x: int| => x + k
    let a: int = apply(add, 1)
    let b: int = twice(add, 2)
    let c: int = apply(|x: int| => x * k, 5)
    let d: int = twice(triple, 1)
    return a + b + c + d
}"
44)

managed_case(closure_returned
"class Box {
    mut val: int
}
func adder(n: int) -> lambda(int) -> int {
    return |x: int| => x + n
}
func reader(b: Box) -> lambda(int) -> int {
    let f = |x: int| => b.val + x
    return f
}
func main() -> int {
    let a = adder(10)
    let b = adder(20)
    let bx: Box = new Box()
    bx.val = 5
    let r = reader(bx)
    bx.val = 7
    return a(1) + b(2) + r(3) + adder(1)(1)
}"
45)

managed_case(closure_field
"class Handler {
    mut cb: lambda(int) -> int
    mut n: int
}
func dbl(x: int) -> int {
    return x * 2
}
func main() -> int {
    let k: int = 3
    let h: Handler = new Handler()
    h.cb = |x: int| => x + k
    let a: int = h.cb(4)
    h.cb = dbl
    let b: int = h.cb(5)
    let g = h.cb
    h.cb = |x: int| => 0 - x
    return a + b + g(6) + h.cb(1)
}"
28)

managed_case(closure_self_cycle
"class Node {
    mut cb: lambda(int) -> int
    mut v: int
}
func build(i: int) -> int {
    let n: Node = new Node()
    n.v = i
    n.cb = |x: int| => n.v + x
    return n.cb(1)
}
func main() -> int {
    mut s: int = 0
    mut i: int = 0
    while (i < 10) {
        s = s + build(i)
        i = i + 1
    }
    return s
}"
55)

managed_case(closure_many_args_and_nested
"class Box {
    mut val: int
}
func use(f: lambda(int, int, int, int, int, int, int) -> int) -> int {
    return f(1, 2, 3, 4, 5, 6, 7)
}
func pick(b: Box, f: lambda(Box, string) -> Box) -> Box {
    return f(b, \"abc\")
}
func main() -> int {
    let k: int = 2
    let b: Box = new Box()
    b.val = 9
    let c: Box = pick(b, |q: Box, s: string| => q)
    let o: int = (|x: int| -> int {
        let inner = |y: int| => y * k + x + c.val
        return inner(3)
    })(1)
    return use(|a: int, b2: int, c2: int, d: int, e: int, f: int, g: int| => a * g + b2 * f + c2 * e + d * k) + c.val + o
}"
67)

managed_case(closure_captures_this
"class Counter {
    mut n: int
    func bump(d: int) -> int {
        let f = |x: int| => this.n + x
        this.n = this.n + d
        return f(1)
    }
}
func main() -> int {
    let c: Counter = new Counter()
    c.n = 4
    return c.bump(6) * 2
}"
22)

managed_case(closure_stack_array_iteration
"func main() -> int {
    let k: int = 5
    let fs = [|x: int| => x + k, |x: int| => x * k]
    mut s: int = 0
    for f in fs {
        s = s + f(2)
    }
    return s + fs[0](1) + fs[1](1)
}"
28)

managed_case(closure_mutual_cycle
"class Node {
    mut cb: lambda(int) -> int
    mut v: int
}
func link(i: int) -> int {
    let p: Node = new Node()
    let q: Node = new Node()
    p.v = i
    q.v = 2
    p.cb = |x: int| => q.v + x
    q.cb = |x: int| => p.v + x
    return p.cb(0) + q.cb(0)
}
func main() -> int {
    mut s: int = 0
    for i in 0..6 {
        s = s + link(i)
    }
    return s + 3
}"
30)

managed_case(closure_replaced_while_running
"class Handler {
    mut cb: lambda(int) -> int
}
func main() -> int {
    let h: Handler = new Handler()
    let k: int = 7
    h.cb = |x: int| -> int {
        h.cb = |y: int| => y
        return x + k
    }
    let a: int = h.cb(10)
    return a + h.cb(1)
}"
18)

managed_case(closure_managed_result
"class Box {
    mut val: int
}
func main() -> int {
    let b: Box = new Box()
    b.val = 4
    let same = |x: int| => b
    let fresh = |x: int| -> Box {
        let n: Box = new Box()
        n.val = x
        return n
    }
    same(0)
    let c: Box = same(1)
    return c.val + fresh(5).val
}"
9)

managed_case(closure_drop_and_reassign
"class Box {
    mut val: int
}
func main() -> int {
    let b: Box = new Box()
    b.val = 6
    mut f: lambda(int) -> int = |x: int| => b.val + x
    let g = f
    let r: int = f(1)
    f = |x: int| => x
    let s: int = f(1)
    drop(f)
    return r + s + g(1)
}"
15)

managed_reject_lowering(neg_captured_variable_reassigned
"func main() -> int {
    mut n: int = 1
    let f = |x: int| => x + n
    n = 5
    return f(10)
}"
"assigned after a closure captured it")

managed_reject(neg_capture_borrowed_parameter
"class Box {
    mut val: int
}
func leak(b: &Box) -> int {
    let f = |x: int| => b.val + x
    return f(1)
}
func main() -> int {
    let b: Box = new Box()
    return leak(&b)
}"
"borrow")

managed_reject(neg_signature_mismatch
"func apply(f: lambda(int) -> int) -> int {
    return f(1)
}
func main() -> int {
    return apply(|a: int, b: int| => a + b)
}"
"signature|type")

message("managed closures cross-backend regression passed")

# The legacy backend keeps closures in the frame that creates them. Everything
# that would let one leave the frame, or outlive what it captured, is refused.
managed_reject_legacy(legacy_return_closure
"func mk(n: int) -> lambda(int) -> int { let k: int = n * 10
 return |x: int| => x + k }
func main() -> int { let f: lambda(int) -> int = mk(3)
 return f(4) }"
"Returning a capturing closure is not supported by the legacy backend")
managed_reject_legacy(legacy_return_closure_variable
"func mk(n: int) -> lambda(int) -> int { let k: int = n * 10
 let g: lambda(int) -> int = |x: int| => x + k
 return g }
func main() -> int { let f: lambda(int) -> int = mk(3)
 return f(4) }"
"Returning a capturing closure is not supported by the legacy backend")
managed_reject_legacy(legacy_store_closure_in_module_variable
"let z: int = 1
mut g: lambda(int) -> int = |x: int| => x + z
func st() { let k: int = 30
 g = |x: int| => x + k }
func main() -> int { st()
 return g(4) }"
"would outlive a variable captured by the closure")
managed_reject_legacy(legacy_closure_outlives_loop_variable
"func main() -> int {
 let z: int = 1
 mut g: lambda(int) -> int = |x: int| => x + z
 mut t: int = 0
 for i in 0..3 { let k: int = i * 10
  g = |x: int| => x + k
  t = t + g(1) }
 let q: int = 5
 return g(4) + t }"
"would outlive a variable captured by the closure")
managed_reject_legacy(legacy_store_closure_in_field
"class Hold { mut f: lambda(int) -> int }
func main() -> int {
    let k: int = 3
    let h: Hold = new Hold()
    h.f = |x: int| => x + k
    let g: lambda(int) -> int = h.f
    return g(1)
}"
"Storing a capturing closure is not supported by the legacy backend")
managed_reject_legacy(legacy_pass_closure
"func apply(f: lambda(int) -> int) -> int { return f(1) }
func main() -> int {
    let k: int = 3
    return apply(|x: int| => x + k)
}"
"Passing a capturing closure as an argument is not supported by the legacy backend")
managed_reject_legacy(legacy_switch_capture_count
"func main() -> int {
    let k: int = 3
    mut f: lambda(int) -> int = |x: int| => x
    if k > 2 { f = |x: int| => x + k }
    return f(1)
}"
"cannot switch between closures")
managed_case(legacy_supported_closures
"class Counter {
    mut n: int
    func bump(d: int) -> int {
        let f = |x: int| => this.n + x
        this.n = this.n + d
        return f(1)
    }
}
let base: int = 2
func twice(f: lambda(int) -> int) -> int { return f(f(1)) }
func pick() -> lambda(int) -> int { return |x: int| => x + base }
func main() -> int {
    let c: Counter = new Counter()
    let k: int = 4
    let f = |x: int| => x + k
    let g = |x: int| => f(x) * 2
    let p: lambda(int) -> int = pick()
    return c.bump(6) + g(f(1)) + twice(|x: int| => x * 3 + base) + p(1)
}"
45 LEGACY)

# A module variable is not captured: the closure uses the variable itself.
managed_case(closure_writes_module_variable
"mut count: int = 0
mut text: string = \"a\" + \"b\"
let next = |x: int| -> int { count = count + x
 return count }
func main() -> int { let add = |t: string| -> int { text = text + t
  return 1 }
 next(2)
 count = count + 10
 add(\"c\")
 if text == \"abc\" { return next(3) }
 return 0 }"
15 LEGACY)

managed_case(closure_sees_later_assignment
"class Box { mut v: int }
mut b: Box = new Box()
func main() -> int { let read = |x: int| => b.v + x
 let other: Box = new Box()
 other.v = 40
 b = other
 return read(2) }"
42)
