# Methods from impl blocks and structs, field initializers, trait checks,
# `public` declarations, imports, and shift counts of another width.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(impl_methods
"trait Shape { func area() -> int
 func twice() -> int }
class Box { public mut w: int
 func Box(w: int) -> void { this.w = w } }
impl Shape for Box { func area() -> int { return this.w * this.w }
 func twice() -> int => this.area() * 2 }
impl Box { func grow(self: &mut Box, by: int) -> void { self.w += by } }
func main() -> int { let b: Box = new Box(3)
 b.grow(1)
 return b.area() + b.twice() }"
48 LEGACY)

managed_case(struct_methods
"struct P { x: int, y: int }
impl P { func sum(self: &P) -> int => self.x + self.y }
struct L { name: string
 func size(self: &L, n: int) -> int { if self.name == \"ab\" { return n }
 return 0 } }
func main() -> int { let p: P = new P()
 p.x = 3
 p.y = 4
 let l: L = new L()
 l.name = \"a\" + \"b\"
 return p.sum() + l.size(10) }"
17 LEGACY)

# Initializers run base class first and before the constructor.
managed_case(field_initializers
"class A { public let k: int = 2
 public mut a: int = 3
 public mut s: string = \"x\" + \"y\" }
class B extends A { public mut b: int = 5
 public mut c: int
 public mut o: A = new A()
 func B() -> void { this.c = this.a * 10 + this.b } }
class G<T> { public mut v: T
 public mut n: int = 7
 func G(v: T) -> void { this.v = v } }
func main() -> int { let b: B = new B()
 mut n: int = b.c
 if b.s == \"xy\" { n += 1 }
 if b.o.s == \"xy\" { n += 1 }
 let g: G<string> = new G<string>(\"q\")
 return n + g.n + b.k }"
46 LEGACY)

managed_case(field_initializer_throws
"class E { public mut code: int = 4 }
func make() -> string { throw new E() }
class H { public mut a: string = \"a\" + \"b\"
 public mut b: string = make() }
func main() -> int { try { let h: H = new H()
 return 1 } catch (e: E) { return e.code }
 return 2 }"
4)

managed_reject(trait_method_missing
"trait T { func f() -> int }
class C implements T { func g() -> int { return 1 } }
func main() -> int { return 0 }"
"f")

managed_reject(receiver_of_other_class
"struct P { x: int }
struct Q { x: int }
impl P { func get(self: &Q) -> int => self.x }
func main() -> int { return 0 }"
"self")

managed_reject(private_top_level
"private func f() -> int { return 1 }
func main() -> int { return f() }"
"'private' is only supported for class members")

managed_reject(import_missing
"import \"no_such_module\"
func main() -> int { return 0 }"
"Cannot find module 'no_such_module'")

file(WRITE "${OUTPUT_DIR}/decl_mod.cpx"
"public class Pt { public mut x: int = 4 }
public func twice(p: Pt) -> int { return p.x * 2 }
")
managed_case(import_public
"import \"decl_mod\"
func main() -> int { return twice(new Pt()) }"
8)

# The error names the file it is in, not the one that imports it.
file(WRITE "${OUTPUT_DIR}/decl_bad.cpx" "func ok() -> int { return 1 }\n\nfunc bad() -> int { return nothere }\n")
managed_reject(import_error_place
"import \"decl_bad\"
func main() -> int { return ok() }"
"decl_bad.cpx:3:")

managed_case(shift_count_width
"func left(a: int, n: i64) -> int { return a << n }
func right(a: u8, n: u64) -> u8 { return a >> n }
func arith(a: i64, n: i8) -> i64 { return a >> n }
func main() -> int { mut n: int = left(1, 3i64)
 if right(128u8, 7u64) == 1u8 { n += 1 }
 if arith(0i64 - 4294967296i64, 32i8) == 0i64 - 1i64 { n += 2 }
 let b: u32 = 4294967280u32
 if b >> 2 == 1073741820u32 { n += 4 }
 return n }"
15 LEGACY)

managed_trap(shift_count_wide
"func left(a: int, n: i64) -> int { return a << n }
func main() -> int { return left(1, 4294967296i64) }"
"invalid shift count|code 13")

# Patterns are written as int but compared at the width of the value.
managed_case(match_wide_patterns
"func f(x: i64) -> int { match x { 1 => { return 1 }
 4294967297 => { return 2 }
 10..20 => { return 4 }
 _ => { return 8 } } }
func main() -> int { return f(4294967297i64) + f(1i64) + f(4294967306i64) + f(10i64) }"
15)

# Documented as implemented once, although no program could use one.
managed_reject(union_refused
"union U { a: int, b: float }
func main() -> int { return 0 }"
"Unions are not supported yet: 'U'")
