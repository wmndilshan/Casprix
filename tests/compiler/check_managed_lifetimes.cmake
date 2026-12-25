# Permanent regressions for value lifetimes at every control-flow and call
# boundary: loop exits, returns, discarded results, method and constructor
# arguments, and iteration. Each program must also release all it allocated.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

# `break` and `continue` leave the loop body scope.
managed_case(exits_release_locals
"class Box { mut val: int }
func main() -> int {
    mut i: int = 0
    while i < 1000 {
        i = i + 1
        let b: Box = new Box()
        b.val = i
        if i % 2 == 0 { continue }
        let c: Box = new Box()
        if i > 900 { break }
    }
    return i % 256
}"
133)

# A loop-local value once left an `undef` phi cycle behind.
managed_case(dead_loop_phi
"class Box { mut val: int }
func main() -> int {
    mut i: int = 0
    while i < 10 {
        i = i + 1
        let b: Box = new Box()
        if i > 5 { break }
    }
    return i
}"
6)

# Methods, constructors and static methods follow the function ownership ABI.
managed_case(method_owned_arguments
"class Quad { mut v: int
  func Quad(x: int) { this.v = x }
  static func pick(a: Quad, k: int) -> int { return a.v + k }
  func add(o: Quad) -> int { return this.v + o.v }
  func dup(o: Quad) -> Quad { return o }
}
class Wrap { mut q: Quad
  func Wrap(q: Quad) { this.q = q } }
func main() -> int {
    let a: Quad = new Quad(5)
    let w: Wrap = new Wrap(a)
    let z: Wrap = new Wrap(new Quad(7))
    let r: Quad = a.dup(new Quad(1))
    return Quad.pick(a, 3) + a.add(w.q) + z.q.v + r.v + a.add(new Quad(2))
}"
33)

# Returning a field hands out a new reference.
managed_case(return_field_retains
"class Box { mut val: int }
class Hold { mut b: Box }
func get(h: Hold) -> Box { return h.b }
func main() -> int {
    let h: Hold = new Hold()
    h.b = new Box()
    h.b.val = 9
    let x: Box = get(h)
    let y: Box = get(h)
    return x.val + y.val + h.b.val
}"
27)

# A managed result nobody binds is released.
managed_case(discarded_results_released
"class Box { mut val: int }
func make() -> Box {
    let b: Box = new Box()
    b.val = 3
    return b
}
func main() -> int {
    make()
    new Box()
    return 5
}"
5)

# for-in over managed arrays, stack arrays and slices.
managed_case(for_in_every_sequence
"class Quad { mut v: int }
func total() -> int {
    let a = [new Quad(), new Quad(), new Quad()]
    a[1].v = 4
    mut t: int = 0
    for q in a {
        q.v = q.v + 1
        if q.v == 5 { continue }
        t = t + q.v
    }
    for q in a {
        t = t + q.v
        if q.v == 5 { break }
    }
    return t
}
func main() -> int {
    mut t: int = total()
    let b: [int; 3] = [1, 2, 3]
    for x in b { t = t + x }
    let h = [10, 20, 30]
    for x in h[1..3] { t = t + x }
    let p: Quad = [new Quad()][0]
    return t + p.v
}"
64)

# Whole stack arrays are initialized, copied and reassigned by element.
managed_case(stack_array_values
"func main() -> int {
    let b: [i64; 4] = [1, 2, 3, 4]
    mut c: [i64; 4] = b
    c[0] = 40
    c = [7, 8, 9, 10]
    let d: i64 = b[0] + c[3]
    if d == 11 { return 3 }
    return 4
}"
3)

# Stores, returns and operands widen to the destination.
managed_case(integer_width_at_boundaries
"func f(k: int) -> i64 {
    mut x: i64 = 1
    x = k
    return x
}
func g(k: int) -> i64 { return k }
func main() -> int {
    if f(-3) + g(3) == 0 { return 6 }
    return 1
}"
6)

managed_case(own_method_arguments_borrowed
"class Box { mut val: int
    func Box(v: int) { this.val = v }
    func peek(other: &Box) -> int { return this.val + other.val }
    func bump(other: &mut Box) { other.val = other.val + 1 }
}
func main() -> int {
    let a: Box = new Box(3)
    mut b: Box = new Box(4)
    a.bump(&mut b)
    return a.peek(&b)
}"
8)

managed_reject(neg_method_borrow_requires_place
"class Box { mut val: int
    func peek(other: &Box) -> int { return other.val }
}
func main() -> int {
    let a: Box = new Box()
    return a.peek(a)
}"
"Borrowed parameter requires")

managed_reject(neg_constructor_takes_borrow
"class Box { mut val: int }
class Hold { mut item: Box
    func Hold(b: Box) { this.item = b }
}
func main() -> int {
    let a: Box = new Box()
    let h: Hold = new Hold(&a)
    return 0
}"
"Cannot pass borrowed reference to owning parameter")

managed_reject(neg_stack_array_length
"func main() -> int {
    mut a: [int; 3] = [1, 2, 3]
    a = [1, 2]
    return a[0]
}"
"Static array length mismatch")

managed_trap(stack_array_slice_range
"func main() -> int {
    let b: [int; 4] = [1, 2, 3, 4]
    let s = b[1..5]
    return s[0]
}"
"slice range")

# A value read from a field stays valid when the call it is lent to replaces
# that field.
managed_case(lent_field_overwritten_by_call
"class Box {
    mut val: int
}
class Holder {
    mut b: Box
    func swap_read(x: Box) -> int {
        let n: Box = new Box()
        n.val = 100
        this.b = n
        return x.val
    }
}
func clobber(h: Holder, x: Box) -> int {
    let n: Box = new Box()
    n.val = 50
    h.b = n
    return x.val
}
extern func putchar(c: int) -> int
func main() -> int {
    let h: Holder = new Holder()
    let a: Box = new Box()
    a.val = 3
    h.b = a
    let r: int = h.swap_read(h.b)
    let s: int = clobber(h, h.b)
    return r + s - 90
}"
13)

# Fields declared in a base class are released with the derived object.
managed_case(inherited_managed_fields
"class Leaf {
    mut v: int
}
class Base {
    mut leaf: Leaf
    mut name: string
}
class Derived extends Base {
    mut other: Leaf
}
func main() -> int {
    mut t: int = 0
    mut i: int = 0
    while (i < 5) {
        let d: Derived = new Derived()
        let a: Leaf = new Leaf()
        a.v = i
        d.leaf = a
        d.other = new Leaf()
        d.name = \"x\" + \"y\"
        t = t + d.leaf.v
        i = i + 1
    }
    return t
}"
10)

# Loop variables: declared width, own scope, inclusive end at the type limit.
managed_case(range_loop_variable
"func id(x: int) -> int {
    return x
}
func main() -> int {
    let i: int = 100
    mut s: int = 0
    for i in 0..=3 {
        for j in i..3 {
            if (j == 2) { continue }
            s = s + id(i) * 10 + j
        }
    }
    for k in 2147483646..=2147483647 {
        s = s + 1
    }
    return s + i
}"
114)

# The right operand of && and || runs only when needed.
set(short_circuit "class Boxy {
    mut v: int
}
func boom(b: Boxy) -> bool {
    b.v = b.v + 1
    return true
}
func main() -> int {
    let b: Boxy = new Boxy()
    let no: bool = false
    if (no && boom(b)) {
        return 99
    }
    if (true || boom(b)) {
        b.v = b.v + 10
    }
    return b.v
}")
managed_case(short_circuit "${short_circuit}" 10)
managed_legacy(legacy_short_circuit "${short_circuit}" 10)

# Element types survive parameters, fields and results.
managed_case(packed_array_parameter
"func second(a: Array<bool>) -> int {
    if (a[2]) {
        return 1
    }
    return 2
}
func main() -> int {
    let bytes: Array<bool> = [true, false, true]
    return second(bytes)
}"
1)
managed_case(array_field_and_result
"class Rows {
    mut data: Array<string>
}
func make() -> Array<bool> {
    return [false, true]
}
func main() -> int {
    let r: Rows = new Rows()
    r.data = [\"ab\", \"cd\"]
    let q = r.data
    let m = make()
    if (q[1] == \"cd\" && m[1]) {
        return 7
    }
    return 3
}"
7)
managed_case(managed_array_parameters
"class Leaf {
    mut v: int
}
func sum(xs: Array<Leaf>, names: Array<string>) -> int {
    mut t: int = 0
    for x in xs {
        t = t + x.v
    }
    if (names[1] == \"bb\") {
        t = t + xs[1].v
    }
    xs[0] = xs[1]
    return t + xs[0].v
}
func pickf(fs: Array<lambda(int) -> int>, i: int) -> int {
    return fs[i](3)
}
func main() -> int {
    let a: Leaf = new Leaf()
    a.v = 1
    let b: Leaf = new Leaf()
    b.v = 5
    let k: int = 4
    let small: Array<i64> = [1, 2]
    return sum([a, b], [\"aa\", \"bb\"]) + pickf([|x: int| => x * k, |x: int| => x + k], 1)
}"
23)

# Values whose memory layout differs from the declared type are refused.
managed_reject(neg_array_element_type
"func total(a: Array) -> int {
    let s: string = \"ab\" + \"cd\"
    return a[1]
}
func main() -> int {
    let bytes: Array<bool> = [true, false, true]
    return total(bytes)
}"
"Array element type mismatch")
managed_reject(neg_unrelated_class_argument
"class Aaa {
    mut v: int
}
class Bbb {
    mut s: string
}
func take(a: Aaa) -> int {
    return a.v
}
func main() -> int {
    let b: Bbb = new Bbb()
    return take(b)
}"
"Expected 'Aaa', got 'Bbb'")
managed_reject(neg_unrelated_class_binding
"class Aaa {
    mut v: int
}
class Bbb {
    mut s: string
}
class Hold {
    mut a: Aaa
}
func give() -> Aaa {
    return new Bbb()
}
func main() -> int {
    let b: Bbb = new Bbb()
    let a: Aaa = b
    let h: Hold = new Hold()
    h.a = b
    return 0
}"
"Expected 'Aaa', got 'Bbb'")

# Top-level statements run before main, and top-level variables are released
# when it returns.
managed_case(globals_with_main
"class Box { mut v: int }
const N: int = 5
mut a: Box = new Box()
a.v = N
let b = a
func bump() -> int {
    b.v = b.v + 1
    return b.v
}
func main() -> int {
    let f: lambda(int) -> int = |x: int| => x + 1
    bump()
    a = new Box()
    return b.v * 10 + f(N)
}"
66 NO_DIRECT)

managed_case(globals_dropped_moved_cyclic
"class Box {
    mut v: int
    mut o: Box
}
let a: Box = new Box()
drop(a)
let c: Box = new Box()
let d: Box = move c
for i in 0..3 {
    let t = new Box()
    t.v = i
    d.v = d.v + t.v
}
d.o = d
let f = |x: int| => x + d.v
let s = \"x\" + \"y\"
func main() -> int {
    if s == \"xy\" { return f(4) }
    return 0
}"
7 NO_DIRECT)

# A loop or catch variable once shared the scope number of an unrelated block.
managed_case(loop_variable_scope
"class Box { mut v: int }
func f(x: int, b: Box) -> int {
    mut t: int = 0
    if x > 0 {
        let k: int = 7
        for i in 0..3 {
            let i2: int = i * 2
            for j in 0..2 {
                let c: Box = new Box()
                c.v = j + k
                t = t + c.v + i2
            }
        }
        t = t + k + x
    }
    return t + b.v + x
}
func main() -> int {
    let b: Box = new Box()
    b.v = 1
    return f(2, b)
}"
69)

# The interpreter cannot call into C libraries; it must say so.
function(check_cvm_extern)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/cvm_extern.cpx")
    file(WRITE "${input}" "extern func abs(x: int) -> int
func main() -> int {
    return abs(3)
}\n")
    execute_process(COMMAND "${CASPRIX_EXE}" --execute "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(NOT rc EQUAL 70 OR NOT errv MATCHES "extern function 'abs' is not available")
        message(FATAL_ERROR "cvm_extern did not trap cleanly (${rc}):\n${errv}\n${outv}")
    endif()
endfunction()
check_cvm_extern()

# Overridden methods need virtual dispatch, which MIR does not have.
managed_reject_lowering(neg_virtual_dispatch
"class Shape {
    mut n: int
    func area() -> int {
        return 1
    }
}
class Sq extends Shape {
    func area() -> int {
        return this.n * this.n
    }
}
func f(s: Shape) -> int {
    return s.area()
}
func main() -> int {
    let q: Sq = new Sq()
    q.n = 5
    return f(q)
}"
"virtual dispatch is not supported")
