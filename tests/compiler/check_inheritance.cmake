# Inheritance: the object's class picks the method, super reaches the parent's
# version, and inherited managed fields are scanned, cleared and released.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(dispatch_through_base
"class Shape { mut k: int
 func Shape(k: int) { this.k = k }
 func area() -> int { return 0 }
 func twice() -> int { return this.area() * 2 } }
class Sq extends Shape { mut s: int
 func Sq(s: int) { this.k = 1
  this.s = s }
 func area() -> int { return this.s * this.s } }
class Cube extends Sq { func Cube(s: int) { this.k = 2
  this.s = s }
 func area() -> int { return super.area() * 6 } }
func f(x: Shape) -> int { return x.area() }
func main() -> int { let a: Shape = new Shape(1)
 let b: Shape = new Sq(3)
 let c: Shape = new Cube(1)
 return f(a) + f(b) + f(c) + b.twice() + c.twice() + b.k + c.k - 1 + (new Cube(0)).twice() }"
47 LEGACY)

managed_case(dispatch_array_elements
"class Shape { mut k: int
 func Shape(k: int) { this.k = k }
 func area() -> int { return 0 }
 func twice() -> int { return this.area() * 2 } }
class Sq extends Shape { mut s: int
 func Sq(s: int) { this.k = 1
  this.s = s }
 func area() -> int { return this.s * this.s } }
class Cube extends Sq { func Cube(s: int) { this.k = 2
  this.s = s }
 func area() -> int { return super.area() * 6 } }
func main() -> int { mut a: Array<Shape> = [new Shape(1), new Sq(2), new Cube(1)]
 mut n: int = 0
 for x in a { n = n + x.area() }
 a[0] = new Sq(5)
 for x in a { n = n + x.area() }
 a = [a[0]]
 return n + a[0].area() + 5 - 0 - 0 }"
75 LEGACY)

managed_case(inherited_managed_fields_in_cycle
"class Box { v: int
 func Box(v: int) { this.v = v } }
class Base { mut a: Box
 func Base(a: Box) { this.a = a }
 func get() -> Box { return this.a }
 func sum() -> int { return this.a.v } }
class Mid extends Base { mut b: Box
 func Mid(a: Box, b: Box) { this.a = a
  this.b = b }
 func sum() -> int { return super.sum() + this.b.v } }
class Leaf extends Mid { mut c: Box
 mut n: Leaf
 func Leaf(a: Box, b: Box, c: Box) { this.a = a
  this.b = b
  this.c = c }
 func get() -> Box { return this.c }
 func sum() -> int { let q: Box = super.get()
  return super.sum() + this.c.v + q.v } }
func main() -> int { let l: Leaf = new Leaf(new Box(1), new Box(2), new Box(4))
 l.n = l
 let b: Base = l
 let g: Box = b.get()
 l.a = new Box(8)
 return b.sum() + g.v + b.get().v + (new Mid(new Box(1), new Box(2))).sum() }"
33 LEGACY)

managed_case(abstract_method
"abstract class Animal { mut n: int
 abstract func f() -> int
 func g() -> int { return this.f() + 1 } }
class B2 extends Animal { func B2() { this.n = 5 }
 func f() -> int { return this.n * 2 } }
func run(a: Animal) -> int { return a.g() }
func main() -> int { return run(new B2()) + 1 }"
12 LEGACY)

managed_case(subclass_declared_first
"class Dog extends Animal { mut d: int
 func Dog() { this.a = 4
  this.d = 5 }
 func n() -> int { return this.a + this.d } }
class Animal { mut a: int
 func n() -> int { return 1 } }
func main() -> int { let x: Animal = new Dog()
 return x.n() }"
9 LEGACY)

managed_case(override_ownership
"class Box { v: int
 func Box(v: int) { this.v = v } }
class H { mut kept: Box
 func H() { this.kept = new Box(0) }
 func put(b: Box) -> int { return b.v }
 func peek(b: &Box) -> int { return b.v }
 func make(n: int) -> Box { return new Box(n) }
 func name() -> string { return \"base\" } }
class K extends H { func K() { this.kept = new Box(1) }
 func put(b: Box) -> int { this.kept = b
  return this.kept.v }
 func peek(b: &Box) -> int { return b.v + this.kept.v }
 func make(n: int) -> Box { return this.kept }
 func name() -> string { return super.name() + \"!\" } }
func main() -> int { let h: H = new K()
 let b: Box = new Box(5)
 mut r: int = h.put(b) + h.put(new Box(3)) + h.peek(&b)
 r = r + h.make(9).v
 h.make(2)
 if (h.name() == \"base!\") { r = r + 2 }
 return r }"
21)

managed_case(closure_captures_inherited_object
"class Animal { mut v: int
 func Animal(v: int) { this.v = v }
 func f(x: int) -> int { return x }
 func mk() -> lambda(int) -> int { return |x: int| => this.f(x) } }
class B2 extends Animal { func B2(v: int) { this.v = v }
 func f(x: int) -> int { return x + this.v }
 func mk() -> lambda(int) -> int { return |x: int| => super.f(x) + this.f(x) } }
func main() -> int { let a: Animal = new B2(3)
 let g: lambda(int) -> int = a.mk()
 return g(5) }"
13)

managed_case(dispatch_on_module_variable
"class Shape { mut k: int
 func Shape(k: int) { this.k = k }
 func area() -> int { return 0 }
 func twice() -> int { return this.area() * 2 } }
class Sq extends Shape { mut s: int
 func Sq(s: int) { this.k = 1
  this.s = s }
 func area() -> int { return this.s * this.s } }
class Cube extends Sq { func Cube(s: int) { this.k = 2
  this.s = s }
 func area() -> int { return super.area() * 6 } }
mut g: Shape = new Shape(7)
func set(x: Shape) { g = x }
func main() -> int { mut r: int = g.area() + g.k
 set(new Sq(4))
 r = r + g.area() + g.twice()
 g = new Cube(1)
 r = r + g.area() + g.twice() + 4
 return r }"
77 LEGACY)

managed_case(dispatch_with_stack_arguments
"class Animal { func f(a: int, b: int, c: i64, d: bool, e: int, g: int, h: int) -> int { return 0 } }
class B2 extends Animal { mut z: int
 func f(a: int, b: int, c: i64, d: bool, e: int, g: int, h: int) -> int { let q: int = 3
  if (d) { return a + b * 2 + q + e + g + h * 3 + this.z }
  return 1 } }
func main() -> int { let o: Animal = new B2()
 return o.f(1, 2, 3i64, true, 5, 6, 7) + o.f(1, 1, 1i64, true, 1, 1, 1) - 4 }"
47 LEGACY)

managed_case(override_returns_subclass
"class Animal { mut v: int
 func Animal(v: int) { this.v = v }
 func clone() -> Animal { return new Animal(this.v) }
 func val() -> int { return this.v } }
class B2 extends Animal { func B2(v: int) { this.v = v }
 func clone() -> B2 { return new B2(this.v + 1) }
 func val() -> int { return this.v * 2 } }
func main() -> int { let a: Animal = new B2(1)
 let b: Animal = a.clone().clone()
 return b.val() }"
6 LEGACY)

managed_case(inherited_static_method
"class Animal { static mut count: int = 0
 mut v: int
 static func make() -> int { return 5 } }
class Dog extends Animal { func n() -> int { return 1 } }
func main() -> int { return Dog.make() + (new Dog()).n() }"
6 LEGACY)

managed_case(super_field
"class Animal { mut v: int
 func Animal(v: int) { this.v = v }
 func n() -> int { return this.v } }
class Dog extends Animal { mut w: int
 func Dog() { this.v = 5 }
 func n() -> int { return super.v } }
func main() -> int { let a: Animal = new Dog()
 return a.n() }"
5 LEGACY)

managed_case(dispatch_in_constructor
"class Animal { mut v: int
 func Animal() { this.v = this.k() }
 func k() -> int { return 1 }
 func eq(o: Animal) -> int { return o.k() } }
class Dog extends Animal { func k() -> int { return 2 } }
func pick(b: bool) -> Animal { if (b) { return new Dog() }
 return new Animal() }
func main() -> int { return pick(true).k() + pick(false).k() }"
3 LEGACY)

managed_case(dispatch_with_mutable_borrow
"class Animal { func k(x: &mut int) -> int { return 1 } }
class Dog extends Animal { func k(x: &mut int) -> int { return 4 } }
func main() -> int { mut n: int = 1
 let a: Animal = new Dog()
 return a.k(&mut n) }"
4 LEGACY)

managed_case(super_returns_closure
"class Animal {
 mut v: int
 func handler() -> lambda(int) -> int { return |x: int| => x + this.v } }
class Dog extends Animal {
 func handler() -> lambda(int) -> int { let inner = super.handler()
 return |x: int| => inner(x) * 2 } }
func main() -> int { let a: Animal = new Dog()
 a.v = 3
 let f = a.handler()
 return f(4) }"
14)

managed_reject_lowering(static_field
"class Tally { static mut count: int = 4
 func n() -> int { return 1 } }
func main() -> int { return Tally.count }"
"static fields are not supported by the MIR backends")

# An override is called through the declaration it replaces.
managed_reject(override_parameter_count
"class A { func f(a: int) -> int { return 1 } }
class B2 extends A { func f() -> int { return 1 } }
func main() -> int { return 0 }"
"with 0 parameters instead of 1")

managed_reject(override_parameter_type
"class A { func f(a: int) -> int { return 1 } }
class B2 extends A { func f(a: string) -> int { return 1 } }
func main() -> int { return 0 }"
"must have the same type")

managed_reject(override_parameter_class
"class X1 { v: int }
class X2 { v: int }
class A { func f(a: X1) -> int { return 1 } }
class B2 extends A { func f(a: X2) -> int { return 1 } }
func main() -> int { return 0 }"
"must have the same type")

managed_reject(override_parameter_ownership
"class X1 { v: int }
class A { func f(a: X1) -> int { return 1 } }
class B2 extends A { func f(a: &X1) -> int { return 1 } }
func main() -> int { return 0 }"
"must have the same ownership")

managed_reject(override_return_type
"class A { func f() -> int { return 1 } }
class B2 extends A { func f() -> string { return \"a\" } }
func main() -> int { return 0 }"
"must return the same type")

managed_reject(override_static
"class A { func f() -> int { return 1 } }
class B2 extends A { static func f() -> int { return 1 } }
func main() -> int { return 0 }"
"one of them is static")

managed_reject(inheritance_cycle
"class A extends B2 { v: int }
class B2 extends A { w: int }
func main() -> int { return 0 }"
"extends itself")

managed_reject(unknown_parent
"class A extends Nope { v: int }
func main() -> int { return 0 }"
"extends unknown class")

managed_reject(duplicate_method
"class A { func f() -> int { return 1 }
 func f() -> int { return 2 } }
func main() -> int { return 0 }"
"is declared twice")

managed_reject(super_argument_type
"class Animal { func eat(n: int) -> int { return n } }
class Dog extends Animal { func eat(n: int) -> int { return super.eat(\"bone\") } }
func main() -> int { return 0 }"
"Argument 1 type mismatch")

managed_reject(super_private_method
"class Animal { private func secret() -> int { return 1 } }
class Dog extends Animal { func eat() -> int { return super.secret() } }
func main() -> int { return 0 }"
"Cannot access private member")
