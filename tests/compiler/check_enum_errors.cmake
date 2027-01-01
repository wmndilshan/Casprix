# What the checks of enums, patterns and `?` refuse.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_reject(wrongcount
"enum S { A(int), B }
func main() -> int { let s: S = S.A(1, 2)
 return 0 }"
"takes 1 value\\(s\\), got 2")

managed_reject(missingparts
"enum S { A(int), B }
func main() -> int { let s: S = S.A
 return 0 }"
"takes 1 value\\(s\\), got 0")

managed_reject(wrongtype
"enum S { A(int), B }
func main() -> int { let s: S = S.A(\"x\")
 return 0 }"
"type")

managed_reject(wrongclass
"class P { x: int }
class Q { x: int }
enum S { A(P), B }
func main() -> int { let s: S = S.A(new Q())
 return 0 }"
"Expected 'P', got 'Q'")

managed_reject(wronginstance
"enum Option<T> { Some(T), None }
func main() -> int { let s: Option<int> = Option<f64>.Some(1.0)
 return 0 }"
"got")

managed_reject(wrongnested
"enum Option<T> { Some(T), None }
func main() -> int { let s: Option<Option<int>> = Option<Option<int>>.Some(Option<f64>.None)
 return 0 }"
"got")

managed_reject(novariant
"enum S { A(int), B }
func main() -> int { let s: S = S.C
 return 0 }"
"has no variant 'C'")

managed_reject(generic_noargs
"enum Option<T> { Some(T), None }
func main() -> int { let s = Option.Some(1)
 return 0 }"
"Option")

managed_reject(argcount
"enum Option<T> { Some(T), None }
func main() -> int { let s = Option<int, int>.Some(1)
 return 0 }"
"type parameter")

managed_reject(newenum
"enum S { A(int), B }
func main() -> int { let s = new S()
 return 0 }"
"is an enum")

managed_reject(newplain
"enum S { A, B }
func main() -> int { let s = new S()
 return 0 }"
"is an enum")

managed_reject(extendsenum
"enum S { A(int), B }
class X extends S { y: int }
func main() -> int { return 0 }"
"extends the enum")

managed_reject(nonexh
"enum S { A(int), B }
func main() -> int { let s: S = S.B
 match s { A(x) => { return x } }
 return 0 }"
"Non-exhaustive")

managed_reject(nonexh_nested
"enum Option<T> { Some(T), None }
func main() -> int { let s = Option<Option<int>>.None
 return match s { Some(Some(x)) => x, None => 1 } }"
"'Some' is missing, or some")

managed_reject(nonexh_lit
"enum Option<T> { Some(T), None }
func main() -> int { let s = Option<int>.None
 return match s { Some(1) => 2, None => 1 } }"
"Non-exhaustive")

managed_reject(nonexh_bool
"enum P { B(bool, bool) }
func main() -> int { return match P.B(true, false) { B(true, _) => 2, B(_, true) => 1 } }"
"Non-exhaustive")

managed_reject(dup
"enum S { A(int), B }
func main() -> int { let s: S = S.B
 return match s { A(x) => x, B => 1, A(3) => 2 } }"
"never runs")

managed_reject(dup_int
"func main() -> int { return match 4 { 1 => 1, 0..3 => 3, 2 => 2, _ => 0 } }"
"never runs")

managed_reject(after_wild
"func main() -> int { return match 4 { 1 => 1, _ => 2, 3 => 0 } }"
"never runs")

managed_reject(twowild
"func main() -> int { return match 4 { 1 => 1, _ => 2, _ => 0 } }"
"never runs")

managed_reject(dup_str
"func main() -> int { return match \"a\" { \"a\" => 1, \"a\" => 2, _ => 0 } }"
"never runs")

managed_reject(bind_twice
"enum P { B(int, int) }
func main() -> int { return match P.B(1, 2) { B(x, x) => x } }"
"bound twice")

managed_reject(badvariant
"enum S { A(int), B }
func main() -> int { return match S.B { C(x) => x, _ => 1 } }"
"is not a variant")

managed_reject(otherenum
"enum S { A(int), B }
enum T { A(int), B }
func main() -> int { return match S.B { T.A(x) => x, _ => 1 } }"
"different enum")

managed_reject(otherplain
"enum C { Red, Blue }
enum D { X, Y }
enum S { A(C), B }
func main() -> int { return match S.B { A(D.X) => 1, _ => 1 } }"
"different enum")

managed_reject(pattype
"enum S { A(int), B }
func main() -> int { return match S.B { A(\"x\") => 1, _ => 1 } }"
"cannot match")

managed_reject(pattype2
"func main() -> int { return match 1 { \"x\" => 1, _ => 1 } }"
"cannot match")

managed_reject(patcall
"enum S { A(int), B }
func f() -> int { return 1 }
func main() -> int { return match S.B { A(f()) => 1, _ => 1 } }"
"Inside a variant")

managed_reject(patcount
"enum S { A(int, int), B }
func main() -> int { return match S.B { A(x) => 1, _ => 1 } }"
"takes 2 value\\(s\\), got 1")

managed_reject(scope
"enum S { A(int), B }
func main() -> int { match S.B { A(x) => {} B => { return x } }
 return 0 }"
"Undefined variable 'x'")

managed_reject(scope2
"enum S { A(int), B }
func main() -> int { match S.B { A(x) => {} B => {} }
 return x }"
"Undefined variable 'x'")

managed_reject(immut
"enum S { A(int), B }
func main() -> int { match S.B { A(x) => { x = 3 } B => {} }
 return 0 }"
"immutable")

managed_reject(eq
"enum S { A(int), B }
func main() -> int { if (S.B == S.B) { return 1 }
 return 0 }"
"cannot be compared")

managed_reject(prnt
"enum S { A(int), B }
func main() -> int { print(S.B)
 return 0 }"
"Cannot print")

managed_reject(member
"enum S { A(int), B }
func main() -> int { let s = S.A(1)
 return s.tag }"
"not found")

managed_reject(slicepay
"enum S { A([int]), B }
func main() -> int { return 0 }"
"cannot be in the payload")

managed_reject(arrpay
"enum S { A([int; 3]), B }
func main() -> int { return 0 }"
"cannot be in the payload")

managed_reject(borrowpay
"enum S { A(&int), B }
func main() -> int { return 0 }"
"cannot hold a borrow")

managed_reject(undefpay
"enum S { A(Foo), B }
func main() -> int { return 0 }"
"Undefined type")

managed_reject(dupvar
"enum S { A(int), A(f64) }
func main() -> int { return 0 }"
"Duplicate variant")

managed_reject(dupname
"enum S { A(x: int, x: int) }
func main() -> int { return 0 }"
"Duplicate name")

managed_reject(i128pay
"enum S { A(i128) }
func main() -> int { return 0 }"
"i128")

managed_reject(armtypes
"func main() -> int { let x = match 3 { 1 => 1, _ => \"a\" }
 return 0 }"
"different types")

managed_reject(armnovalue
"func main() -> int { let x = match 3 { 1 => { print(1) } _ => 4 }
 return 0 }"
"has to be an expression")

managed_reject(valnoexh
"func main() -> int { return match 3 { 1 => 1, 2 => 4 } }"
"must cover every case")

managed_reject(novalue
"func main() -> int { let x = match 3 { _ => return 1 }
 return 0 }"
"No arm")

managed_reject(voidval
"func f() { }
func main() -> int { let x = match 3 { _ => f() }
 return 0 }"
"void")

managed_reject(q_plainfn
"enum Option<T> { Some(T), None }
func main() -> int { return Option<int>.Some(1)? }"
"has to declare a result type")

managed_reject(q_errtype
"enum Result<T, E> { Ok(T), Err(E) }
func f() -> Result<int, string> { return Result<int, string>.Ok(1) }
func g() -> Result<int, int> { return Result<int, int>.Ok(f()?) }
func main() -> int { return 0 }"
"type")

managed_reject(q_mixed
"enum Result<T, E> { Ok(T), Err(E) }
enum Option<T> { Some(T), None }
func f() -> Option<int> { return Option<int>.Some(1) }
func g() -> Result<int, int> { return Result<int, int>.Ok(f()?) }
func main() -> int { return 0 }"
"has to declare a result type")

managed_reject(q_shape
"enum S { A(int), B }
func g() -> S { return S.A(S.B?) }
func main() -> int { return 0 }"
"needs an enum with")

managed_reject(q_finally
"enum Option<T> { Some(T), None }
func g(o: Option<int>) -> Option<int> { try { print(1) } finally { print(o?) }
 return o }
func main() -> int { return 0 }"
"finally")

managed_reject(init_one_arm
"func main() -> int { mut x: int
 match 3 { 1 => { x = 1 } _ => {} }
 return x }"
"initialized")

managed_reject(init_prev_arm
"func main() -> int { mut x: int
 match 3 { 1 => { x = 1 } _ => { return x } }
 return x }"
"initialized")

managed_reject(moved
"class P { v: int }
enum S { A(P), B }
func main() -> int { let p = new P()
 let s = S.A(move p)
 return p.v }"
"move")

managed_reject(moved_arm
"class P { v: int }
enum S { A(P), B }
func eat(p: P) -> int { return p.v }
func main() -> int { let s = S.B
 let n = match s { A(x) => 1, B => eat(move s2()) }
 return 0 }"
"move")

managed_reject(infinite
"enum N<T> { A(N<N<T>>), B }
func main() -> int { let x = N<int>.B
 return 0 }"
"Too many instances")

managed_reject(throwenum
"enum S { A(int), B }
func main() -> int { throw S.B }"
"Only an object")

managed_reject_legacy(legacy
"enum S { A(int), B }
func main() -> int { let s = S.A(1)
 return 0 }"
"legacy backend")

managed_reject_legacy(legacy2
"func main() -> int { return match 2 { 2 => 0, _ => 1 } }"
"legacy backend")

managed_reject(lambda_ret
"enum Option<T> { Some(T), None }
func main() -> int { let f = |x: int| -> Option<int> { return Option<f64>.None }
 return 0 }"
"got")

managed_reject(plainwrong
"enum C { Red, Blue }
enum D { X, Y }
func main() -> int { let c: C = D.X
 return 0 }"
"got")

managed_reject(moved_in_arm
"class P { v: int }
enum S { A(int), B }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P()
 match S.B { A(x) => { eat(move p) } B => {} }
 return p.v }"
"move")

managed_reject(castint
"enum S { A(int), B }
func main() -> int { return S.B as int }"
"cast")

managed_reject(concat
"enum S { A(int), B }
func main() -> int { let s = \"a\" + S.B
 return 0 }"
"Cannot add")

managed_reject(toint
"enum S { A(int), B }
func main() -> int { let s: int = S.B
 return 0 }"
"type")

managed_reject(nullv
"enum S { A(int), B }
func main() -> int { let s: S = null
 return 0 }"
"error")

managed_reject(unknowntarg
"enum Option<T> { Some(T), None }
func main() -> int { let s = Option<Foo>.None
 return 0 }"
"Foo")

managed_reject(variant_as_type
"enum S { A(int), B }
func main() -> int { let s: S.A = S.B
 return 0 }"
"error")

managed_reject(badret
"enum S { A(int), B }
func f() -> S { return 3 }
func main() -> int { return 0 }"
"type")

managed_reject(badarg
"enum S { A(int), B }
enum T { X(int), Y }
func f(s: S) { }
func main() -> int { f(T.Y)
 return 0 }"
"error")

managed_reject(badelem
"enum S { A(int), B }
enum T { X(int), Y }
func main() -> int { let a: Array<S> = [S.B, T.Y]
 return 0 }"
"Expected 'S', got 'T'")

managed_reject(settag
"enum S { A(int), B }
func main() -> int { let s = S.A(1)
 s.0 = 4
 return 0 }"
"error")

managed_reject(setnamed
"enum S { A(x: int), B }
func main() -> int { let s = S.A(1)
 s.x = 4
 return 0 }"
"error")

managed_reject(arm_bad_pattern_type
"enum Option<T> { Some(T), None }
func main() -> int { return match Option<Option<int>>.None { Some(3) => 1, _ => 0 } }"
"cannot match")

managed_reject(badmethret
"enum S { A(int), B }
enum T { X(int), Y }
class K { func f() -> S { return T.Y } }
func main() -> int { return 0 }"
"Expected 'S', got 'T'")

managed_reject(open_binding
"enum Option<T> { Some(T), None }
func f<T>(o: Option<T>, d: T) -> T { return match o { Some(v) => w, None => d } }
func main() -> int { return 0 }"
"Undefined variable 'w'")

managed_reject(empty_field
"enum E { A(int), B }
class C { mut e: E }
class D extends C { n: int }
func main() -> int { let c = new D()
 return 0 }"
"Field 'e' of 'C' would have no value")

managed_reject(empty_generic_field
"enum E { A(int), B }
class C<T> { mut e: T }
func main() -> int { let c = new C<E>()
 return 0 }"
"would have no value")

managed_reject(lambda_target
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 let f = |i: int| => a[match i { 0 => 1, _ => 0 }] = 5
 return f(1) }"
"cannot contain a match")

managed_reject(name_not_exhaustive
"func f(n: bool, b: bool) -> int { return match n { b => 1, true => 2 } }
func main() -> int { return 0 }"
"must cover every case")

managed_reject(name_after_wildcard
"func f(n: int, b: int) -> int { return match n { _ => 1, b => 2 } }
func main() -> int { return 0 }"
"never runs")
