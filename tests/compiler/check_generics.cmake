# Generic functions and classes: every combination of type arguments is a
# declaration of its own, with the ownership rules of the concrete types.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

set(BOX "class Box { mut v: int }
func box(v: int) -> Box { let b: Box = new Box()
 b.v = v
 return b }
")

managed_case(function_int
"func id<T>(value: T) -> T => value
func main() -> int { return id<int>(5) + id<int>(6) }"
11 LEGACY)

managed_case(function_widths
"func pick<T>(a: T, b: T, first: bool) -> T { if first { return a } else { return b } }
func main() -> int {
 let big: i64 = pick<i64>(5000000000, 7, true)
 let yes: bool = pick<bool>(false, true, false)
 if big == 5000000000 { if yes { return pick<int>(3, 4, false) } }
 return 0 }"
4 LEGACY)

managed_case(function_float
"func twice<T>(a: T) -> T { return a + a }
func main() -> int { if twice<f64>(1.25) == 2.5 { return twice<int>(4) }
 return 0 }"
8 NO_DIRECT)

managed_case(function_managed
"${BOX}func second<A, B>(a: A, b: B) -> B { return b }
func main() -> int {
 let s: string = second<Box, string>(box(1), \"ab\" + \"cd\")
 let b: Box = second<string, Box>(\"x\" + \"y\", box(9))
 if s == \"abcd\" { return b.v }
 return 0 }"
9)

managed_case(function_calls_function
"${BOX}func id<T>(value: T) -> T { return value }
func both<T>(value: T) -> T { return id<T>(id<T>(value)) }
func main() -> int { return both<Box>(box(4)).v + both<int>(3) }"
7)

managed_case(function_recursive
"func last<T>(a: T, b: T, n: int) -> T { if n == 0 { return a }
 return last<T>(b, a, n - 1) }
func main() -> int { return last<int>(3, 8, 5) }"
8)

managed_case(class_scalar
"class Cell<T> { mut value: T
 func Cell(value: T) { this.value = value }
 func get() -> T { return this.value } }
func main() -> int { let a: Cell<int> = new Cell<int>(6)
 let b: Cell<bool> = new Cell<bool>(true)
 if b.get() { return a.get() }
 return 0 }"
6)

managed_case(class_managed
"${BOX}class Pair<K, V> { mut key: K
 mut value: V
 func Pair(k: K, v: V) { this.key = k
  this.value = v }
 func swap_value(v: V) -> void { this.value = v } }
func main() -> int { let p: Pair<string, Box> = new Pair<string, Box>(\"a\" + \"b\", box(3))
 p.swap_value(box(8))
 let q: Pair<int, string> = new Pair<int, string>(2, \"c\" + \"d\")
 if p.key + q.value == \"abcd\" { return p.value.v + q.key }
 return 0 }"
10)

# The nested argument list ends in '>>'.
managed_case(class_nested
"${BOX}class Cell<T> { mut value: T
 func Cell(value: T) { this.value = value } }
func main() -> int {
 let c: Cell<Cell<Box>> = new Cell<Cell<Box>>(new Cell<Box>(box(7)))
 return c.value.value.v }"
7)

managed_case(class_with_array
"${BOX}class Stack<T> { mut items: Array<T>
 mut count: int
 func Stack(first: T) { this.items = [first, first]
  this.count = 0 }
 func push(item: T) -> void { this.items[this.count] = item
  this.count = this.count + 1 }
 func top() -> T { return this.items[this.count - 1] } }
func main() -> int { let s: Stack<Box> = new Stack<Box>(box(1))
 s.push(box(2))
 s.push(box(5))
 let n: Stack<int> = new Stack<int>(0)
 n.push(30)
 return s.top().v + n.top() }"
35)

managed_case(function_argument_function
"func apply<T>(f: lambda(T) -> T, x: T) -> T { return f(x) }
func inc(x: int) -> int { return x + 1 }
func main() -> int { return apply<int>(inc, 4) }"
5)

# A template that is never used has no concrete types and produces no code.
managed_case(unused_template
"func id<T>(value: T) -> T => value
class Cell<T> { mut value: T }
func main() -> int { return 3 }"
3 LEGACY)

# Classes with one-letter names are ordinary classes.
managed_case(one_letter_class
"class A { mut v: int }
func make(v: int) -> A { let a: A = new A()
 a.v = v
 return a }
func main() -> int { mut a: A = make(2)
 a = make(a.v + 3)
 return a.v }"
5)

# '<' is still a comparison.
managed_case(comparison_with_constant
"const LIMIT: int = 5
func f(a: int, b: int) -> int { if a < LIMIT { return b }
 return 0 }
func main() -> int { return f(3, 4) }"
4)

managed_reject(wrong_argument_type
"func id<T>(value: T) -> T => value
func main() -> int { return id<int>(\"a\") }"
"type mismatch")
managed_reject(wrong_result_type
"func id<T>(value: T) -> T => value
func main() -> int { return id<string>(\"a\") }"
"mismatch")
managed_reject(wrong_argument_count
"class Pair<K, V> { mut key: K
 mut value: V }
func main() -> int { let p: Pair<int> = new Pair<int>()
 return 0 }"
"'Pair' has 2 type parameter\\(s\\), but got 1")
managed_reject(not_generic
"class Plain { mut v: int }
func main() -> int { let p: Plain<int> = new Plain<int>()
 return 0 }"
"'Plain' has no type parameters")
managed_reject(body_does_not_fit_type
"func neg<T>(value: T) -> T { return 0 - value }
func main() -> int { let s: string = neg<string>(\"a\")
 return 0 }"
"error")
managed_reject(endless_instances
"class Cell<T> { mut value: T
 func wrap() -> Cell<Cell<T>> { return new Cell<Cell<T>>() } }
func main() -> int { let c: Cell<int> = new Cell<int>()
 return 0 }"
"Too many instances of generic declarations")
managed_reject(tuple_type
"func pair(a: int) -> Tuple<int, int> { return a }
func main() -> int { return 0 }"
"Tuple types are not implemented")

managed_case(call_as_statement
"mut total: int = 0
func add<T>(value: T, by: int) { total = total + by }
class Log<T> { static func note(by: int) { total = total + by } }
func main() -> int { add<string>(\"a\", 3)
 Log<int>.note(4)
 add<int>(1, 5)
 return total }"
12)
