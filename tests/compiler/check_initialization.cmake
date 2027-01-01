# Every path that ends a constructor or reaches a read must have given the value.
# Rules: docs/architecture/memory-safety.md.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_reject(missing
"enum S { A(int), B }
class C { s: S
 n: int
 func C(n: int) { this.n = n } }
func main() -> int { let c = new C(3)
 return match c.s { A(x) => x, B => 7 } }"
"no value")

managed_reject(cond
"enum S { A(int), B }
class C { s: S
 func C(n: int) { if n > 3 { this.s = S.A(n) } } }
func main() -> int { let c = new C(3)
 return match c.s { A(x) => x, B => 7 } }"
"no value")

managed_reject(publish
"enum S { A(int), B }
class C { s: S
 func C(n: int) { this.show()
  this.s = S.A(n) }
 func show() { print(match this.s { A(x) => x, B => 7 }) } }
func main() -> int { let c = new C(3)
 return 0 }"
"no value")

managed_reject(parent
"enum S { A(int), B }
class P { s: S
 func P(n: int) { this.s = S.A(n) } }
class C extends P { n: int
 func C(n: int) { this.n = n } }
func main() -> int { let c = new C(3)
 return match c.s { A(x) => x, B => 7 } }"
"base class")

managed_case(superctor
"enum S { A(int), B }
class P { s: S
 func P(n: int) { this.s = S.A(n) } }
class C extends P { n: int
 func C(n: int) { super.P(n)
  this.n = n } }
func main() -> int { let c = new C(3)
 return match c.s { A(x) => x, B => 7 } }"
3)

managed_case(all_paths
"enum S { A(int), B }
class C { s: S
 func C(n: int) { if n > 3 { this.s = S.A(n) } else { this.s = S.B } } }
func v(c: C) -> int { return match c.s { A(x) => x, B => 7 } }
func main() -> int { return v(new C(5)) + v(new C(1)) }"
12)

managed_case(match_paths
"enum S { A(int), B }
class C { s: S
 func C(n: S) { match n { A(x) => { this.s = S.A(x + 1) }
  B => { this.s = S.B } } } }
func main() -> int { let c = new C(S.A(4))
 return match c.s { A(x) => x, B => 7 } }"
5)

managed_reject(loop_zero
"enum S { A(int), B }
class C { s: S
 func C(n: int) { for i in 0..n { this.s = S.A(i) } } }
func main() -> int { return 0 }"
"no value")

managed_reject(while_zero
"enum S { A(int), B }
class C { s: S
 func C(n: int) { mut i: int = 0
  while i < n { this.s = S.A(i)
   i += 1 } } }
func main() -> int { return 0 }"
"no value")

managed_case(loop_then
"enum S { A(int), B }
class C { s: S
 func C(n: int) { this.s = S.B
  for i in 0..n { this.s = S.A(i) } } }
func main() -> int { let c = new C(5)
 return match c.s { A(x) => x, B => 7 } }"
4)

managed_reject(early_return
"enum S { A(int), B }
class C { s: S
 func C(n: int) { if n > 3 { return }
  this.s = S.B } }
func main() -> int { return 0 }"
"no value")

managed_case(early_return_ok
"enum S { A(int), B }
class C { s: S
 func C(n: int) { this.s = S.B
  if n > 3 { return }
  this.s = S.A(n) } }
func main() -> int { let c = new C(5)
 return match c.s { A(x) => x, B => 7 } }"
7)

managed_reject(break
"enum S { A(int), B }
class C { s: S
 func C(n: int) { for i in 0..n { if i == 2 { break }
   this.s = S.B } } }
func main() -> int { return 0 }"
"no value")

managed_case(throw_path
"enum S { A(int), B }
class E { v: int
 func E(v: int) { this.v = v } }
class C { s: S
 func C(n: int) { if n > 3 { throw new E(9) }
  this.s = S.B } }
func main() -> int { try { let c = new C(5)
  return 1 } catch (e: E) { return e.v }
 return 2 }"
9)

managed_case(throw_partial
"enum S { A(int), B }
class N { v: int }
class E { v: int
 func E(v: int) { this.v = v } }
class C { a: N
 s: S
 b: N
 t: S
 func C(n: int) { this.a = new N()
  this.s = S.A(1)
  if n > 3 { throw new E(9) }
  this.b = new N()
  this.t = S.B } }
func main() -> int { mut t: int = 0
 for i in 0..20 { try { let c = new C(i)
   t += 0 } catch (e: E) { t = e.v } }
 return t }"
9)

managed_reject(try
"enum S { A(int), B }
class E { v: int }
func f(n: int) -> int { if n > 2 { throw new E() }
 return n }
class C { s: S
 func C(n: int) { try { this.s = S.A(f(n)) } catch () { } } }
func main() -> int { return 0 }"
"no value")

managed_case(try_ok
"enum S { A(int), B }
class E { v: int }
func f(n: int) -> int { if n > 2 { throw new E() }
 return n }
class C { s: S
 func C(n: int) { try { this.s = S.A(f(n)) } catch () { this.s = S.B } } }
func main() -> int { let c = new C(5)
 return match c.s { A(x) => x, B => 7 } }"
7)

managed_case(finally_ok
"enum S { A(int), B }
class C { s: S
 func C(n: int) { try { print(n) } finally { this.s = S.B } } }
func main() -> int { let c = new C(5)
 return match c.s { A(x) => x, B => 7 } }"
7)

managed_reject(read_early
"enum S { A(int), B }
class C { s: S
 t: S
 func C(n: int) { this.s = this.t
  this.t = S.B } }
func main() -> int { return 0 }"
"uninitialized")

managed_reject(pass_this
"enum S { A(int), B }
class C { s: S
 func C(n: int) { look(this)
  this.s = S.B } }
func look(c: C) { }
func main() -> int { return 0 }"
"as a whole")

managed_reject(store_this
"enum S { A(int), B }
class H { c: C }
class C { s: S
 func C(h: H) { h.c = this
  this.s = S.B } }
func main() -> int { return 0 }"
"as a whole")

managed_reject(lambda_this
"enum S { A(int), B }
class C { s: S
 func C(n: int) { let f = |q: int| -> int { return match this.s { A(x) => x, B => 1 } }
  this.s = S.B } }
func main() -> int { return 0 }"
"as a whole")

managed_case(lambda_after
"enum S { A(int), B }
class C { s: S
 r: int
 func C(n: int) { this.s = S.B
  let f = |q: int| -> int { return match this.s { A(x) => x, B => 1 } }
  this.r = f(1) } }
func main() -> int { return new C(3).r }"
1)

managed_reject(lambda_assign
"enum S { A(int), B }
class C { s: S
 func C(n: int) { let f = |q: int| -> void { this.s = S.B } } }
func main() -> int { return 0 }"
"as a whole")

managed_case(default
"enum S { A(int), B }
class C { s: S = S.B
 n: int
 func C(n: int) { this.n = n } }
func main() -> int { let c = new C(3)
 return match c.s { A(x) => x, B => 7 } }"
7)

managed_reject(default_this
"enum S { A(int), B }
class H { c: C
 func H(c: C) { this.c = c } }
class C { h: H = new H(this)
 s: S = S.B }
func main() -> int { return 0 }"
"as a whole")

managed_case(default_order
"enum S { A(int), B }
class C { s: S = S.B
 t: S = this.s }
func main() -> int { let c = new C()
 return match c.t { A(x) => x, B => 7 } }"
7)

managed_reject(default_order_bad
"enum S { A(int), B }
class C { t: S = this.s
 s: S = S.B }
func main() -> int { return 0 }"
"uninitialized")

managed_reject(super_cond
"enum S { A(int), B }
class P { s: S
 func P(n: int) { this.s = S.A(n) } }
class C extends P { func C(n: int) { if n > 2 { super.P(n) } } }
func main() -> int { return 0 }"
"base class")

managed_case(super_grand
"enum S { A(int), B }
class G { s: S
 func G(n: int) { this.s = S.A(n) } }
class P extends G { func P(n: int) { super.G(n) } }
class C extends P { t: S
 func C(n: int) { super.P(n)
  this.t = S.B } }
func main() -> int { let c = new C(3)
 return match c.s { A(x) => x, B => 7 } }"
3)

managed_trap(virtual_early
"enum S { A(int), B }
class P { n: int
 func P(n: int) { this.n = this.show() }
 func show() -> int { return 1 } }
class C extends P { s: S
 func C(n: int) { super.P(n)
  this.s = S.B }
 func show() -> int { return match this.s { A(x) => x, B => 7 } } }
func main() -> int { let c = new C(3)
 return c.n }"
"null")

managed_reject(generic
"enum O<T> { S(T), N }
class C<T> { s: O<T>
 func C(n: T) { } }
func main() -> int { let c = new C<int>(3)
 return 0 }"
"no value")

managed_case(generic_ok
"enum O<T> { S(T), N }
class C<T> { s: O<T>
 func C(n: T) { this.s = O<T>.S(n) } }
func main() -> int { let c = new C<int>(3)
 return match c.s { S(x) => x, N => 7 } }"
3)

managed_case(reassign
"enum S { A(P), B }
class P { v: int
 func P(v: int) { this.v = v } }
class C { s: S
 func C() { this.s = S.A(new P(1))
  this.s = S.B
  this.s = S.A(new P(3)) } }
func main() -> int { mut t: int = 0
 for i in 0..10 { let c = new C()
  t += match c.s { A(x) => x.v, B => 7 } }
 return t }"
30)

managed_reject(two_ctors
"enum S { A(int), B }
class C { s: S
 func C(n: int) { this.s = S.A(n) }
 func C() { } }
func main() -> int { return 0 }"
"no value")

managed_case(plain_enum
"enum K { X, Y }
class C { k: K
 func C() { } }
func main() -> int { let c = new C()
 return match c.k { X => 0, Y => 1 } }"
0)

managed_case(ret_type_enum
"enum S { A(int), B }
class C { s: S
 func C(n: int) { this.s = pick(n) } }
func pick(n: int) -> S { if n > 2 { return S.A(n) }
 return S.B }
func main() -> int { return match new C(4).s { A(x) => x, B => 7 } }"
4)

managed_reject(init_branch
"class P { mut v: int }
func main() -> int { mut p: P
 if 1 < 2 { p = new P() }
 return p.v }"
"uninitialized")

managed_reject(init_loop
"class P { mut v: int }
func main() -> int { mut p: P
 for i in 0..2 { p = new P() }
 return p.v }"
"uninitialized")

managed_reject(init_break
"func main() -> int { mut x: int
 while true { if 1 < 2 { break }
  x = 3
  break }
 return x }"
"uninitialized")

managed_case(init_all
"func main() -> int { mut x: int
 if 1 < 2 { x = 3 } else { return 1 }
 return x }"
3)

managed_reject(init_try
"func f() -> int { return 3 }
func main() -> int { mut x: int
 try { x = f() } catch () { }
 return x }"
"uninitialized")

managed_reject(init_switch
"func main() -> int { mut x: int
 match 3 { 1 => { x = 3 } _ => { } }
 return x }"
"uninitialized")

managed_reject(init_lambda
"func main() -> int { mut x: int
 let f = |a: int| => a + x
 x = 3
 return f(1) }"
"uninitialized")

managed_reject(static_enum
"enum O { S(int), N }
class K { static mut o: O }
func main() -> int { return match K.o { S(x) => x, N => 3 } }"
"value")

managed_reject(ctor_enum_literal
"enum O { S(int), N }
class H { o: O
 n: int }
func main() -> int { let h = H { n: 3 }
 return 0 }"
"error")

managed_reject(nested_struct_enum
"enum O { S(int), N }
class H { o: O
 func H(x: int) { } }
class G { h: H }
func main() -> int { let g = new G()
 return match g.h.o { S(x) => x, N => 1 } }"
"no value")

managed_case(cycle_through_enum
"enum Link { To(N), End }
class N { mut next: Link
 v: int
 func N(v: int) { this.v = v
  this.next = Link.End } }
func main() -> int { for i in 0..50 { let a = new N(1)
  let b = new N(2)
  a.next = Link.To(b)
  b.next = Link.To(a) }
 return 0 }"
0)

managed_case(ctor_call_throws
"enum S { A(P), B }
class P { v: int
 func P(v: int) { if v % 2 == 1 { throw new X() }
  this.v = v } }
class X { }
class C { a: P
 s: S
 b: P
 func C(n: int) { this.a = new P(0)
  this.s = S.A(new P(2))
  this.b = new P(n) } }
func main() -> int { mut t: int = 0
 for i in 0..20 { try { let c = new C(i)
   t += match c.s { A(p) => p.v, B => 9 } } catch () { } }
 return t }"
20)

managed_trap(arithmetic_failure_in_constructor
"enum S { A(int), B }
class C { s: S
 a: Array<int>
 func C(n: int) { this.a = [1, 2]
  this.s = S.A(8 / n) } }
func main() -> int { let c = new C(0)
 return 0 }"
"division by zero|code 10")

# The program stops in the middle of something: what the interpreter frees then
# depends on who owned it (an object of a field, a cycle, a list, a payload).
managed_trap(stop_field_owned
"class N { mut a: Array<int>
 v: int }
func f(n: int) -> int { mut t: int = 0
 for i in 0..50 { let c = new N()
  c.a = [1, 2]
  t += 8 / (n - i) }
 return t }
func main() -> int { return f(40) }"
"division by zero|code 10")

managed_trap(stop_cycle
"class N { mut next: N
 mut s: string }
func main() -> int { let a = new N()
 let b = new N()
 a.next = b
 b.next = a
 a.s = \"x\" + \"y\"
 b.s = a.s
 mut z: int = 0
 return 4 / z }"
"division by zero|code 10")

managed_trap(stop_alias
"class N { mut next: N
 mut s: string }
func g(p: N, z: int) -> int { let q = p
 let r = q
 return 4 / z }
func main() -> int { let a = new N()
 a.next = new N()
 a.next.s = \"q\" + \"r\"
 let l: Array<N> = [a, a.next, a]
 return g(l[1], 0) }"
"division by zero|code 10")

managed_trap(stop_long_list
"class N { mut next: N }
func main() -> int { mut h: N = new N()
 for i in 0..20000 { let n = new N()
  n.next = h
  h = n }
 mut z: int = 0
 return 4 / z }"
"division by zero|code 10")

managed_trap(stop_enum
"enum E { A(string, E), B }
func mk(z: int) -> E { let x = E.A(\"a\" + \"b\", E.A(\"c\" + \"d\", E.B))
 return E.A(\"e\" + \"f\", E.A(\"x\" + \"y\", bad(x, z))) }
func bad(e: E, z: int) -> E { let k = 3 / z
 return e }
func main() -> int { mk(0)
 return 0 }"
"division by zero|code 10")

managed_trap(stop_global
"class N { mut next: N }
mut g: N = new N()
func main() -> int { g.next = new N()
 mut z: int = 0
 return 4 / z }"
"division by zero|code 10")
