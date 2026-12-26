# Static class fields: one storage per declaring class, initialized before the
# program's first statement, owned by the program until it ends.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

set(BOX "class Box { mut v: int
 func Box(v: int) { this.v = v } }
")

managed_case(scalar_from_everywhere
"class C { static mut n: int = 5
 static const K: int = 7
 func C() { C.n = C.n + 1 }
 func more() { C.n += 100 }
 static func bump() -> int { C.n = C.n + 10
  return C.n } }
func main() -> int { let a: C = new C()
 let b: int = C.bump()
 a.more()
 return C.n + C.K - b }"
107 LEGACY)

managed_case(widths_and_defaults
"class C { static mut small: i8 = 7i8
 static mut big: i64 = 5000000000
 static mut on: bool = true
 static mut zero: int
 static mut off: bool }
func main() -> int { C.zero += 3
 if C.off { return 1 }
 if C.big != 5000000000 { return 2 }
 if C.small != 7i8 { return 3 }
 if C.on { return C.zero + 40 }
 return 4 }"
43 LEGACY)

managed_case(floats
"class C { static mut f: f64 = 1.5
 static mut g: f32 = 0.5f32 }
func main() -> int { C.f = C.f * 2.0
 if C.f == 3.0 { if C.g == 0.5f32 { return 6 } }
 return 0 }"
6 NO_DIRECT)

# A subclass shares the inherited field and can hide it with its own.
managed_case(inheritance_shares_storage
"class P { static mut n: int = 1 }
class Q extends P { }
class R extends Q { }
func main() -> int { Q.n = 3
 R.n += 4
 return P.n * 10 + Q.n }"
77 LEGACY)

managed_case(subclass_hides_field
"class P { static mut n: int = 1 }
class Q extends P { static mut n: int = 2 }
class R extends Q { }
func main() -> int { R.n = 9
 return Q.n * 10 + P.n }"
91 LEGACY)

managed_case(variable_hides_class
"${BOX}class C { static mut v: int = 1 }
func read(C: Box) -> int { return C.v }
func main() -> int { let b: Box = new Box(30)
 return read(b) + C.v }"
31 LEGACY)

managed_case(same_name_as_module_variable
"mut n: int = 2
class C { static mut n: int = 30 }
func main() -> int { n = n + 1
 C.n = C.n + n
 return C.n + n }"
36 LEGACY)

# Declaration order; a field that comes later still holds zero.
managed_case(initialization_order
"${BOX}class A { static mut first: int = 4
 static mut second: int = A.first * 2
 static mut early: int = B.k + 1
 static mut b: Box = new Box(A.second) }
class B { static mut k: int = 9 }
func main() -> int { return A.b.v * 10 + A.early + B.k }"
90 LEGACY)

managed_print(ready_before_module_statements
"class C { static mut n: int = 5
 static mut s: string = \"a\" + \"b\" }
print(C.n)
print(C.s)
C.n = 6
func main() -> int { print(C.n)
 return 0 }"
"5\nab\n6\n")

managed_case(string_replacement
"class C { static mut s: string = \"start\" }
func main() -> int { mut i: int = 0
 while i < 20 { C.s = C.s + \"x\"
  i = i + 1 }
 if C.s == \"startxxxxxxxxxxxxxxxxxxxx\" { return 8 }
 return 0 }"
8)

managed_case(object_replacement
"${BOX}class C { static mut last: Box = new Box(1) }
func main() -> int { mut i: int = 0
 mut sum: int = 0
 while i < 10 { C.last = new Box(i)
  sum = sum + C.last.v
  i = i + 1 }
 C.last = C.last
 return sum + C.last.v }"
54)

managed_case(object_outlives_function
"${BOX}class C { static mut last: Box }
func keep(v: int) { let b: Box = new Box(v)
 C.last = b
 b.v = b.v + 1 }
func main() -> int { keep(20)
 let mine: Box = C.last
 C.last = new Box(5)
 return mine.v + C.last.v }"
26)

# The callee replaces the field that holds its own argument or receiver.
managed_case(argument_survives_replacement
"class Box { mut v: int
 func Box(v: int) { this.v = v }
 func swap() -> int { C.last = new Box(100)
  return this.v } }
class C { static mut last: Box = new Box(3) }
func use(b: Box) -> int { C.last = new Box(40)
 return b.v }
func main() -> int { let a: int = use(C.last)
 return a + C.last.swap() + C.last.v }"
143)

managed_case(arrays
"${BOX}class C { static mut nums: Array<int> = [1, 2, 3]
 static mut boxes: Array<Box> = [new Box(4), new Box(5)] }
func main() -> int { C.nums[1] = 20
 C.boxes[0] = new Box(6)
 C.nums[2] += 7
 return C.nums[0] + C.nums[1] + C.nums[2] + C.boxes[0].v + C.boxes[1].v }"
42)

managed_case(cycle_in_static_field
"class Node { mut next: Node
 mut v: int }
class C { static mut head: Node }
func fill(v: int) { let a: Node = new Node()
 let b: Node = new Node()
 a.next = b
 b.next = a
 a.v = v
 C.head = a }
func main() -> int { fill(3)
 fill(4)
 return C.head.next.next.v }"
4)

managed_case(function_value
"class C { static mut op: lambda(int) -> int = |x: int| => x + 1 }
func main() -> int { let a: int = C.op(10)
 C.op = |x: int| => x * 2
 return a + C.op(10) }"
31)

managed_case(generic_class
"class G<T> { static mut count: int = 0
 mut value: T
 func G(v: T) { this.value = v
  G<T>.count += 1 } }
func main() -> int { let a: G<int> = new G<int>(1)
 let b: G<int> = new G<int>(2)
 let c: G<bool> = new G<bool>(true)
 return G<int>.count * 10 + G<bool>.count }"
21)

managed_reject(assign_let
"class C { static let n: int = 1 }
func main() -> int { C.n = 2
 return 0 }"
"Cannot assign to immutable static field 'n'")

managed_reject(assign_const
"class C { static const n: int = 1 }
func main() -> int { C.n = 2
 return 0 }"
"Cannot assign to const field 'n'")

managed_reject(assign_instance_let
"class C { let n: int = 1 }
func main() -> int { let c: C = new C()
 c.n = 2
 return 0 }"
"Cannot assign to immutable field 'n' outside its constructor")

managed_reject(through_object
"class C { static mut n: int = 1 }
func main() -> int { let c: C = new C()
 return c.n }"
"Field 'n' is static; use 'C.n' instead of an object")

managed_reject(instance_field_through_class
"class C { mut n: int }
func main() -> int { return C.n }"
"Cannot access instance field 'n' on class 'C' without an instance")

managed_reject(private_field
"class C { private static mut n: int = 1 }
class D extends C { func get() -> int { return D.n } }
func main() -> int { return 0 }"
"Cannot access private member 'n'")

managed_reject(duplicate_field
"class C { static mut n: int = 1
 mut n: int }
func main() -> int { return 0 }"
"Class 'C' already has a field 'n'")

managed_reject(immutable_without_value
"class C { static let n: int }
func main() -> int { return 0 }"
"Immutable static field 'n' must have an initializer")

managed_reject(borrowed_reference
"${BOX}class C { static mut last: Box }
func keep(b: &Box) { C.last = b }
func main() -> int { return 0 }"
"Cannot store borrowed reference into class field")

managed_reject(wrong_type
"class C { static mut n: int = 1 }
func main() -> int { C.n = \"x\"
 return 0 }"
"expected")
