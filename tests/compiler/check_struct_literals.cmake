# Struct literals: order, initializers, ownership, and what is refused.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(basic
"struct P { x: int
 y: int }
func main() -> int { let p: P = P { x: 3, y: 4 }
 return p.x + p.y }"
7)

managed_case(order
"class Log { static mut n: int = 0 }
func t(d: int) -> int { Log.n = Log.n * 10 + d
 return d }
struct P { a: int
 b: int
 c: int }
func main() -> int { let p: P = P { c: t(1), a: t(2), b: t(3) }
 if p.a != 2 { return 1 }
 if p.c != 1 { return 2 }
 return Log.n }"
123)

managed_case(nested
"struct A { x: int
 name: string }
struct B { a: A
 mut k: i64 }
func mk(n: int) -> B { return B { a: A { x: n, name: \"q\" + \"r\" }, k: 7i64 } }
func use(b: B) -> int { return b.a.x + (b.k as int) }
func main() -> int { let b: B = mk(5)
 b.k = 50i64
 mut n: int = use(b) + use(B { a: b.a, k: 0i64 })
 if b.a.name == \"qr\" { n += 5 }
 return n }"
65)

managed_case(defaults
"class Cnt { static mut n: int = 0 }
func one() -> int { Cnt.n += 1
 return Cnt.n }
struct D { a: int = 40
 b: int
 s: string = \"d\" + \"e\"
 c: int = one() }
func main() -> int { let d: D = D { b: 2 }
 let e: D = D { b: 3, a: 1, s: \"z\" + \"z\" }
 mut n: int = d.a + d.b
 if d.s == \"de\" { n += 1 }
 if e.s == \"zz\" { n += 1 }
 if e.a + e.b == 4 { n += 1 }
 return n + e.c }"
47)

managed_case(managed_share
"class N { public mut v: int
 func N(v: int) -> void { this.v = v } }
struct H { mut a: N
 mut b: N
 mut l: Array<int> }
func main() -> int { let n: N = new N(1)
 mut i: int = 0
 mut s: int = 0
 while i < 3 { let h: H = H { a: n, b: new N(i), l: [i, 2, 3] }
  h.a = h.b
  s += h.a.v + h.l[0]
  i += 1 }
 return s }"
6)

managed_case(replaced_source
"class N { public mut v: int
 func N(v: int) -> void { this.v = v } }
class G { static mut cur: N = new N(2) }
func swap() -> int { G.cur = new N(9)
 return 3 }
struct H { a: N
 k: int }
func main() -> int { let h: H = H { a: G.cur, k: swap() }
 return h.a.v + h.k }"
5)

managed_case(throw
"class E { public mut code: int = 4 }
struct H { a: string
 b: Array<string>
 c: string }
func bad(n: int) -> string { if n == 1 { throw new E() }
 return \"ok\" + \"!\" }
struct W { q: string = bad(1)
 r: string }
func main() -> int { mut n: int = 0
 try { let h: H = H { a: \"x\" + \"y\", b: [\"p\" + \"q\", \"r\"], c: bad(1) }
  n = 100 } catch (e: E) { n = e.code }
 try { let w: W = W { r: \"a\" + \"b\" }
  n = 100 } catch (e: E) { n += 10 }
 return n }"
14)

managed_case(temporary
"struct P { x: int
 s: string
 func dbl() -> int { return this.x * 2 } }
func main() -> int { P { x: 1, s: \"a\" + \"b\" }
 P { x: 1, s: \"a\" + \"b\" }.dbl()
 let q: int = P { x: 3, s: \"a\" + \"b\" }.x
 return q + P { x: 3, s: \"c\" + \"d\" }.dbl() }"
9)

managed_case(heads
"struct P { x: int }
func f(p: P) -> bool { return p.x == 1 }
func main() -> int { let x: int = 1
 let b: bool = true
 mut n: int = 0
 if b { n += 1 }
 if f(P { x: 1 }) { n += 2 }
 if (P { x: 5 }).x == 5 { n += 4 }
 mut go: bool = true
 while go { go = false
  n += 8 }
 while (n < 20) && (b) { n += 16 }
 match (x) { 1 => { return n } _ => { return 0 } }
 return 0 }"
31)

managed_case(block_after
"func main() -> int { let a: int = 3
 { let c: int = 4 }
 return a }"
3)

managed_case(inherit
"class A { public mut a: int
 public mut z: int = 5 }
class B extends A { public mut b: int }
func up(x: A) -> int { return x.a + x.z }
func main() -> int { return up(B { b: 4, a: 3 }) + B { b: 4, a: 3 }.b }"
12)

managed_case(generic
"class Box<T> { public mut v: T
 public mut n: int = 1 }
func main() -> int { let b: Box<int> = Box<int> { v: 16 }
 let s: Box<string> = Box<string> { v: \"a\" + \"b\" }
 if s.v == \"ab\" { return b.v + b.n + s.n }
 return 0 }"
18)

managed_case(empty
"struct Z { a: int = 5 }
func main() -> int { return Z {}.a }"
5)

managed_case(enum_fn
"enum Color { Red, Green, Blue }
struct P { c: Color
 f: lambda(int) -> int
 w: u8
 d: i64 }
func inc(x: int) -> int { return x + 1 }
func main() -> int { let p: P = P { c: Color.Blue, f: inc, w: 3u8, d: 1 }
 if p.c == Color.Blue { return p.f(6) + (p.d as int) }
 return 0 }"
8)

managed_case(loop_stress
"struct N { mut v: int
 mut s: string }
func main() -> int { mut i: int = 0
 mut t: int = 0
 while i < 2000 { let n: N = N { v: i, s: \"a\" + \"b\" }
  if n.s == \"ab\" { t = (t + n.v) % 47 }
  i += 1 }
 return t }"
43)

managed_case(return_lambda
"struct P { x: int }
func main() -> int { let f = |a: int| => P { x: a }
 let p: P = f(11)
 return p.x }"
11)

managed_reject(reject_unknown
"struct P { x: int }
func main() -> int { let p: P = P { x: 1, z: 2 }
 return 0 }"
"Field 'z' of 'P' does not exist")

managed_reject(reject_dup
"struct P { x: int }
func main() -> int { let p: P = P { x: 1, x: 2 }
 return 0 }"
"is given twice")

managed_reject(reject_missing
"struct P { x: int
 y: string }
func main() -> int { let p: P = P { x: 1 }
 return 0 }"
"Missing field 'y' in 'P' literal")

managed_reject(reject_missing_inherited
"class A { public a: int }
class B extends A { public b: int }
func main() -> int { let p: B = B { b: 1 }
 return 0 }"
"Missing field 'a' in 'B' literal")

managed_reject(reject_type
"struct P { x: int }
func main() -> int { let p: P = P { x: \"s\" }
 return 0 }"
"Type mismatch for field 'x'")

managed_reject(reject_narrow
"struct P { x: u8 }
func main() -> int { let p: P = P { x: 3 }
 return 0 }"
"Type mismatch for field 'x'")

managed_reject(reject_class
"class Q { }
class R { }
struct P { x: Q }
func main() -> int { let p: P = P { x: new R() }
 return 0 }"
"Expected 'Q', got 'R'")

managed_reject(reject_elem
"struct P { x: Array<int> }
func main() -> int { let p: P = P { x: [\"a\"] }
 return 0 }"
"Array element type mismatch")

managed_reject(reject_ctor
"class P { x: int
 func P() -> void { this.x = 1 } }
func main() -> int { let p: P = P { x: 1 }
 return 0 }"
"has a constructor")

managed_reject(reject_abstract
"abstract class P { x: int }
func main() -> int { let p: P = P { x: 1 }
 return 0 }"
"abstract")

managed_reject(reject_private
"class P { private x: int }
func main() -> int { let p: P = P { x: 1 }
 return 0 }"
"private")

managed_reject(reject_slice
"struct P { x: Array<int> }
func main() -> int { let a: Array<int> = [1, 2]
 let p: P = P { x: a[0..1] }
 return 0 }"
"Cannot store borrowed slice")

managed_reject(reject_borrow
"struct Q { v: int }
struct P { x: Q }
func f(q: &Q) -> P { return P { x: q } }
func main() -> int { return 0 }"
"borrowed")

managed_reject(reject_borrow2
"struct Q { v: int }
struct P { x: Q }
func main() -> int { let q: Q = Q { v: 1 }
 let p: P = P { x: &q }
 return 0 }"
"borrowed")

managed_reject(reject_moved
"struct Q { v: int }
struct P { x: Q
 y: Q }
func main() -> int { let q: Q = Q { v: 1 }
 let p: P = P { x: move q, y: q }
 return 0 }"
"moved")

managed_reject(reject_enum
"enum C { A, B }
func main() -> int { let p = C { x: 1 }
 return 0 }"
"not a struct")

managed_reject(reject_static
"class P { static mut k: int = 1 }
func main() -> int { let p: P = P { k: 1 }
 return 0 }"
"is static")

managed_reject(reject_head
"struct P { x: int }
func main() -> int { if P { x: 1 }.x == 1 { return 1 }
 return 0 }"
"Expected expression")

managed_reject_legacy(legacy_lit
"struct P { x: int }
func main() -> int { let p: P = P { x: 1 }
 return p.x }"
"legacy")

managed_case(closure
"struct P { x: int
 s: string }
func run(f: lambda(int) -> P) -> int { return f(4).x }
func main() -> int { let k: int = 3
 return run(|a: int| => P { x: a * k, s: \"a\" + \"b\" }) }"
12)

managed_case(loop
"struct P { x: int
 n: string }
func main() -> int { mut t: int = 0
 for i in 0..5 { let p: P = P { x: i, n: \"k\" + \"z\" }
  if p.n == \"kz\" { t += p.x * 3 } }
 return t }"
30)

managed_reject(arr_value
"struct S { mut a: [int; 4] }
func f(x: int) -> int { return x }
func main() -> int { let s: S = new S()
 return f(s.a) }"
"Argument")

managed_case(this
"class C { private v: int
 public static func mk(n: int) -> C { return C { v: n } }
 public func twice() -> C { return C { v: this.v * 2 } }
 public func get() -> int { return this.v } }
func main() -> int { return C.mk(3).twice().get() }"
6)

managed_case(strbuf
"class K { public mut b: strbuf
 public n: int }
func main() -> int { let k: K = K { b: strbuf_new(), n: 5 }
 return k.n }"
5)

managed_case(generic_struct
"struct Box<T> { v: T }
func main() -> int { let b: Box<int> = Box<int> { v: 3 }
 return b.v }"
3)

file(WRITE "${OUTPUT_DIR}/literal_mod.cpx"
"public struct V { public x: int
 public y: int = 4
 public mut a: [int; 3] }
public struct Cell<T> { public v: T }
public class H { private s: int
 public t: int }
public func mk(n: int) -> V { return V { x: n, a: [n, n + 1, n + 2] } }
")
managed_case(imported
"import \"literal_mod\"
func main() -> int { let v: V = V { x: 5, a: [1, 2, 3] }
 let w: V = mk(5)
 w.a[0] = 3
 let c: Cell<int> = Cell<int> { v: 3 }
 return v.x + v.y + v.a[2] + c.v + w.y + w.a[0] + w.a[2] }"
29)

# The alias and the conversion are the same word.
managed_case(imported_alias
"import \"literal_mod\" as m
func main() -> int { return m.mk(5 as int).x + (4i64 as int) }"
9)

managed_reject(imported_private
"import \"literal_mod\"
func main() -> int { let h: H = H { s: 1, t: 2 }
 return h.t }"
"private")

file(WRITE "${OUTPUT_DIR}/literal_bad.cpx"
"public struct V { public x: int }
public func bad() -> V {
 return V { z: 1 } }
")
managed_reject(imported_error_place
"import \"literal_bad\"
func main() -> int { return bad().x }"
"literal_bad.cpx:3:")
