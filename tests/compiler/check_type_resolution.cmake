# Generic types in declarations nobody uses, type arguments, and unknown names.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(generic_unused_class
"class Box<T> { v: T
 func Box(v: T) { this.v = v } }
func f<T>(x: T) -> T { let b = new Box<T>(x)
 return b.v }
func main() -> int { let b = new Box<int>(2)
 return b.v }"
2)

managed_case(generic_unused_class_never
"class Box<T> { v: T
 func Box(v: T) { this.v = v } }
func f<T>(x: T) -> T { let b = new Box<T>(x)
 return b.v }
func main() -> int { return 2 }"
2)

managed_case(generic_unused_param
"class Box<T> { v: T }
func f<T>(b: Box<T>) -> T { return b.v }
func main() -> int { return 2 }"
2)

managed_case(generic_unused_nested
"class Box<T> { v: T }
func f<T>(b: Box<Box<T>>) -> T { return b.v.v }
func main() -> int { return 2 }"
2)

managed_case(generic_unused_method
"class Box<T> { v: T
 func get() -> T { return this.v } }
func f<T>(b: Box<T>) -> T { return b.get() }
func main() -> int { return 2 }"
2)

managed_case(generic_unused_struct
"struct Box<T> { v: T }
func g<T>(x: T) -> Box<T> { return Box<T> { v: x } }
func main() -> int { return 2 }"
2)

managed_case(generic_class_in_class
"class Box<T> { v: T }
class Two<T> { a: Box<T>
 b: Box<T> }
func main() -> int { return 2 }"
2)

managed_case(generic_class_in_class_used
"class Box<T> { v: T
 func Box(v: T) { this.v = v } }
class Two<T> { a: Box<T>
 func Two(v: T) { this.a = new Box<T>(v) }
 func get() -> T { return this.a.v } }
func main() -> int { let t = new Two<int>(5)
 return t.get() }"
5)

managed_reject(generic_bad_class
"class Box<T> { v: T }
func f<T>(x: T) -> T { let b = new Nope<T>(x)
 return x }
func main() -> int { return 2 }"
"Nope")

managed_reject(generic_bad_plain
"func f<T>(x: T) -> T { let b = new Nope(x)
 return x }
func main() -> int { return 2 }"
"Nope")

managed_reject(generic_bad_var
"func f<T>(x: T) -> T { let b = zzz
 return x }
func main() -> int { return 2 }"
"zzz")

managed_reject(generic_arity
"class Box<T> { v: T }
func f<T>(b: Box<T, T>) -> T { return b.v }
func main() -> int { return 2 }"
"error")

managed_reject(generic_unbound
"class Box<T> { v: T }
func f<T>(b: Box<U>) -> int { return 1 }
func main() -> int { return 2 }"
"error")

managed_reject(generic_call_untyped
"func f<T>(x: T) -> T { return x }
func main() -> int { return f(3) }"
"error")

managed_reject(generic_call_untyped_used
"func f<T>(x: T) -> T { return x }
func main() -> int { return f<int>(3) + f(3) }"
"error")

managed_reject(generic_new_untyped
"class Box<T> { v: T
 func Box(v: T) { this.v = v } }
func main() -> int { let b = new Box(3)
 return 1 }"
"error")

managed_reject(generic_new_untyped_used
"class Box<T> { v: T
 func Box(v: T) { this.v = v } }
func main() -> int { let c = new Box<int>(3)
 let b = new Box(3)
 return 1 }"
"error")

managed_reject(generic_type_untyped_used
"class Box<T> { v: T
 func Box(v: T) { this.v = v } }
func g(b: Box) -> int { return 2 }
func main() -> int { let c = new Box<int>(3)
 return 1 }"
"error")

managed_reject(generic_type_untyped
"class Box<T> { v: T
 func Box(v: T) { this.v = v } }
func g(b: Box) -> int { return 2 }
func main() -> int { return 1 }"
"error")

managed_case(generic_enum_used
"enum Opt<T> { Some(T), None }
class Box<T> { v: Opt<T>
 func Box(v: T) { this.v = Opt<T>.Some(v) } }
func f<T>(x: Box<T>) -> Opt<T> { return x.v }
func g<T>(x: Box<T>) -> T { return match x.v { Some(a) => a, None => 1 } }
func main() -> int { let b = new Box<int>(7)
 return match f<int>(b) { Some(a) => a, None => 1 } }"
7)

managed_case(generic_deferred
"func f<T>(x: T) -> T { let b = new Box<T>(x)
 return b.get() }
class Box<T> { v: T
 func Box(v: T) { this.v = v }
 func get() -> T { return this.v } }
func unused<T>(b: Box<Box<T>>, c: Two<T, T>) -> T { return b.get().get() }
class Two<A, B> { a: A
 b: B }
func main() -> int { return f<int>(9) }"
9)

managed_reject(generic_arity_used
"class Box<T> { v: T }
func f<T>(b: Box<T, T>) -> T { return b.v }
func main() -> int { let b = new Box<int>()
 return 2 }"
"type parameter")

managed_reject(type_param
"func g(b: Nope) -> int { return 2 }
func main() -> int { return 1 }"
"error")

managed_reject(type_ret
"func g() -> Nope { return g() }
func main() -> int { return 1 }"
"error")

managed_reject(type_local
"func main() -> int { mut x: Nope
 return 1 }"
"error")

managed_reject(type_arr
"func main(){ let a: Array<Nope> = [1] }"
"error")

managed_reject(type_gen
"enum Opt<T> { Some(T), None }
func g(b: Opt) -> int { return 2 }
func main() -> int { return 1 }"
"error")

managed_reject(type_lambda
"func main() -> int { let f = lambda(x: Nope) -> int { return 1 }
 return 1 }"
"error")

managed_reject(type_method
"class C { func f(x: Nope) { } }
func main() -> int { return 1 }"
"error")

# Templates of another module: one used here, one used by nobody.
file(WRITE "${OUTPUT_DIR}/generic_mod.cpx"
"public class Cell<T> { v: T
 func Cell(v: T) { this.v = v }
 func get() -> T { return this.v } }
public func wrap<T>(x: T) -> Cell<T> { return new Cell<T>(x) }
public func unused<T>(x: Cell<Cell<T>>) -> T { return x.get().get() }
")
managed_case(generic_imported
"import \"generic_mod\"
func twice<T>(x: T) -> Cell<Cell<T>> { return new Cell<Cell<T>>(wrap<T>(x)) }
func main() -> int { return twice<int>(6).get().get() }"
6)
