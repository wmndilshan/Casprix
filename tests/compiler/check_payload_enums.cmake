# Enums whose variants carry values, `match` with patterns and a value, and `?`.
# An independent model checks random programs: docs/architecture/enums.md.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(basic
"enum Shape { Circle(f64), Rect(w: f64, h: f64), Empty }
func area(s: Shape) -> f64 {
  match s {
    Shape.Circle(r) => { return r * r }
    Rect(w, h) => { return w * h }
    Empty => { return 0.0 }
  }
}
func main() -> int {
  let c: Shape = Shape.Circle(3.0)
  let r = Shape.Rect(5.0, 6.5)
  mut e: Shape = Shape.Empty
  mut t: f64 = area(c) + area(r) + area(e)
  e = Shape.Circle(0.5)
  t = t + area(e) + 0.25
  return t as int
}"
42 NO_DIRECT)

managed_case(strs
"enum Msg { Text(string), Num(int), Two(string, string) }
func len(m: Msg) -> int {
  match m { Text(s) => { if (s == \"ab\") { return 1 } return 2 }
    Num(n) => { return n }
    Two(a, b) => { if (a + b == \"xy\") { return 7 } return 0 } }
}
func main() -> int { return len(Msg.Text(\"a\" + \"b\")) + len(Msg.Num(3)) + len(Msg.Two(\"x\", \"y\")) }"
11)

managed_case(generic
"enum Option<T> { Some(T), None }
func get(o: Option<int>, d: int) -> int { match o { Some(v) => { return v } None => { return d } } }
func main() -> int {
  let a: Option<int> = Option<int>.Some(20)
  let b = Option<int>.None
  let s: Option<string> = Option<string>.Some(\"hi\")
  match s { Option.Some(t) => { if (t == \"hi\") { return get(a, 1) + get(b, 3) } } _ => {} }
  return 0
}"
23)

managed_case(value
"enum Option<T> { Some(T), None }
func main() -> int {
  let a = Option<int>.Some(5)
  let x = match a { Some(3) => 1, Some(4..=6) => 10, Some(_) => 2, None => 0 }
  let n = match x { 1 => \"one\", 10 => \"ten\", _ => \"other\" }
  return x + match n { \"ten\" => 6, _ => 0 }
}"
16)

managed_case(nested
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func f(k: int) -> Option<Result<int, string>> {
  if (k == 0) { return Option<Result<int, string>>.None }
  if (k == 1) { return Option<Result<int, string>>.Some(Result<int, string>.Ok(7)) }
  return Option<Result<int, string>>.Some(Result<int, string>.Err(\"bad\")) }
func g(k: int) -> int { return match f(k) { Some(Ok(n)) => n, Some(Err(\"bad\")) => 13, Some(Err(_)) => 99, None => 1 } }
func main() -> int { return g(0) + g(1) + g(2) }"
21)

managed_case(question
"enum Result<T, E> { Ok(T), Err(E) }
func parse(k: int) -> Result<int, string> { if (k < 0) { return Result<int, string>.Err(\"neg\" + \"ative\") } return Result<int, string>.Ok(k * 2) }
func sum(a: int, b: int) -> Result<string, string> { let x = parse(a)? + parse(b)?
  if (x == 10) { return Result<string, string>.Ok(\"t\" + \"en\") } return Result<string, string>.Ok(\"no\") }
func code(r: Result<string, string>) -> int { return match r { Ok(\"ten\") => 5, Ok(_) => 1, Err(\"negative\") => 40, Err(_) => 90 } }
func main() -> int { return code(sum(2, 3)) + code(sum(2, 0 - 1)) }"
45)

managed_case(question_temps
"enum Result<T, E> { Ok(T), Err(E) }
class B { v: int
 func B(v: int) { this.v = v } }
func mk(k: int) -> Result<B, string> { if (k == 0) { return Result<B, string>.Err(\"z\" + \"ero\") } return Result<B, string>.Ok(new B(k)) }
func add(a: B, s: string, b: B) -> int { return a.v + b.v }
func run(a: int, b: int) -> Result<int, string> { return Result<int, string>.Ok(add(new B(1), \"q\" + \"r\", mk(a)?) + add(mk(a)?, \"q\" + \"r\", mk(b)?)) }
func main() -> int { return match run(2, 0) { Ok(n) => n, Err(e) => 1 } + match run(2, 1) { Ok(n) => n, Err(e) => 100 } }"
7)

managed_case(list
"enum List { Nil, Cons(int, List) }
func sum(l: List) -> int { return match l { Nil => 0, Cons(h, t) => h + sum(t) } }
func main() -> int { mut l: List = List.Nil
 for i in 1..6 { l = List.Cons(i, l) }
 return sum(l) }"
15)

managed_case(classes_cycle
"enum Link { To(Node), End }
class Node { next: Link
 v: int
 func Node(v: int) { this.v = v
 this.next = Link.End } }
func main() -> int { let a = new Node(1)
 let b = new Node(2)
 a.next = Link.To(b)
 b.next = Link.To(a)
 return match a.next { To(n) => n.v + match n.next { To(m) => m.v, End => 50 }, End => 90 } }"
3)

managed_case(arrays
"enum Data { Ints(Array<int>), Bytes(Array<i64>), Fn(lambda(int) -> int) }
func go(d: Data) -> int { match d { Ints(a) => { mut t: int = 0
  for x in a { t = t + x } return t + a[0] } Bytes(b) => { return b[1] as int } Fn(f) => { return f(4) } } }
func main() -> int { let k = 6
 return go(Data.Ints([1, 2, 3])) + go(Data.Bytes([1, 29, 3])) + go(Data.Fn(|x: int| => x * k)) }"
60)

managed_case(throws
"enum Option<T> { Some(T), None }
class Bad { c: int
 func Bad(c: int) { this.c = c } }
func f(o: Option<string>) -> int { let n = match o { Some(\"x\") => 4, Some(s) => throw new Bad(5), None => 0 }
 return n }
func main() -> int { mut r: int = f(Option<string>.Some(\"x\"))
 try { r = r + f(Option<string>.Some(\"y\" + \"z\")) } catch (b: Bad) { r = r + b.c }
 return r }"
9)

managed_case(vec_of_opts
"enum Option<T> { Some(T), None }
func main() -> int { let a: Array<Option<int>> = [Option<int>.Some(10), Option<int>.None, Option<int>.Some(50)]
 mut t: int = 0
 for o in a { match o { Some(v) => { t = t + v } None => {} } }
 return t }"
60)

managed_case(struct_with_enum
"enum Option<T> { Some(T), None }
struct Pair<A, B> { a: A
 b: B }
func main() -> int { let p = Pair<Option<int>, int> { a: Option<int>.Some(5), b: 10 }
 return p.b + match p.a { Some(x) => x, None => 0 } }"
15)

managed_case(enum_with_struct
"struct Box<T> { v: T }
enum E<T> { Full(Box<T>), Empty }
func main() -> int { let e = E<int>.Full(Box<int> { v: 12 })
 return match e { Full(b) => b.v, Empty => 0 } }"
12)

managed_case(tree
"enum Tree<T> { Leaf, Node(Tree<T>, T, Tree<T>) }
func build(d: int) -> Tree<int> { if (d == 0) { return Tree<int>.Leaf }
 return Tree<int>.Node(build(d - 1), d, build(d - 1)) }
func sum(t: Tree<int>) -> int { return match t { Leaf => 0, Node(l, v, r) => sum(l) + v + sum(r) } }
func main() -> int { return sum(build(3)) + sum(build(4)) - 9 }"
28)

managed_case(generic_fn
"enum Option<T> { Some(T), None }
func unwrap<T>(o: Option<T>, d: T) -> T { return match o { Some(v) => v, None => d } }
func wrap<T>(v: T) -> Option<T> { return Option<T>.Some(v) }
func main() -> int { let s = unwrap<string>(wrap<string>(\"a\" + \"b\"), \"c\")
 if (s == \"ab\") { return unwrap<int>(Option<int>.None, 9) }
 return 0 }"
9)

managed_case(capture
"enum Option<T> { Some(T), None }
func main() -> int { let o = Option<int>.Some(4)
 let x = 100
 let f = |k: int| -> int { return match o { Some(x) => x + k, None => k } }
 return f(10) }"
14)

managed_case(bind_captured
"enum E { S(string, int), N }
func main() -> int { mut f: lambda(int) -> int = |k: int| => 0
 match E.S(\"a\" + \"b\", 10) { S(s, n) => { f = |k: int| -> int { if (s == \"ab\") { return n * k }
  return 0 } } N => {} }
 return f(3) }"
30)

managed_case(nested_match_value
"enum Option<T> { Some(T), None }
func main() -> int { let a = Option<int>.Some(3)
 let b = Option<int>.Some(30)
 let s = match a { Some(x) => match b { Some(y) => x + y, None => 1 }, None => 2 }
 return s }"
33)

managed_case(subject_once
"enum Option<T> { Some(T), None }
class C { n: int }
func next(c: C) -> Option<int> { c.n = c.n + 1
 return Option<int>.Some(c.n) }
func main() -> int { let c = new C()
 let r = match next(c) { Some(7) => 1, Some(8) => 2, Some(9) => 3, Some(x) => x * 10, None => 0 }
 return r + c.n }"
11)

managed_case(order
"enum E { P(int, int, int) }
class C { n: int }
func s(c: C, d: int) -> int { c.n = c.n * 10 + d
 return d }
func main() -> int { let c = new C()
 let e = E.P(s(c, 1), s(c, 2), s(c, 3))
 return c.n }"
123)

managed_case(reassign_variant
"enum E { A(string), B(int), C }
func main() -> int { mut e: E = E.A(\"x\" + \"y\")
 mut n: int = 0
 for i in 0..6 { match e { A(s) => { e = E.B(1)
   if (s == \"xy\") { n = n + 1 } } B(k) => { e = E.C
   n = n + k } C => { e = E.A(\"x\" + \"y\")
   n = n + 1 } } }
 return n }"
6)

managed_case(move_sub
"class P { v: int }
enum E { A(P), B }
func eat(e: E) -> P { return match move e { A(p) => p, B => new P() } }
func main() -> int { let p = new P()
 p.v = 5
 let e = E.A(move p)
 return eat(move e).v }"
5)

managed_case(bor
"enum E { A(string), B }
func peek(e: &E) -> int { return match e { A(s) => 4, B => 0 } }
func main() -> int { let e = E.A(\"q\" + \"r\")
 return peek(&e) + peek(&e) }"
8)

managed_case(early
"enum E { A(string, string), B }
func f(e: E) -> int { mut i: int = 0
 while (i < 10) { match e { A(a, b) => { if (a == b) { return 1 }
   i = i + 1
   if (i == 2) { break }
   continue } B => { return 9 } } }
 return i }
func main() -> int { return f(E.A(\"a\" + \"b\", \"c\" + \"d\")) }"
2)

managed_case(cond
"enum E { A(string), B }
func main() -> int { mut e: E
 mut t: int = 0
 for i in 0..4 { if (i % 2 == 0) { e = E.A(\"a\" + \"b\") } else { e = E.B }
  match e { A(s) => { t = t + 2 } B => {} } }
 return t }"
4)

managed_case(plain_generic
"enum Flag<T> { On, Off }
func main() -> int { let a = Flag<int>.On
 let b = Flag<f64>.Off
 mut n: int = 0
 match a { On => { n = 1 } Off => { n = 2 } }
 match b { Flag.On => { n = n + 1 } Flag.Off => { n = n + 4 } }
 return n }"
5)

managed_case(plain_match_val
"enum C { Red, Green, Blue }
func f(c: C) -> int { return match c { Red => 1, C.Green => 2, Blue => 4 } }
func main() -> int { return f(C.Red) + f(Green) + f(Blue) }"
7)

managed_case(enum_in_enum
"enum C { Red, Green, Blue }
enum E { K(C, bool), N(i64), U(u64), F(f32) }
func f(e: E) -> int { return match e { K(Red, true) => 1, K(Red, false) => 2, K(C.Green, _) => 3, K(Blue, b) => 4, N(-5) => 5, N(_) => 50, U(18446744073709551615u64) => 6, U(_) => 60, F(_) => 0 } }
func main() -> int { return f(E.K(C.Red, true)) + f(E.K(C.Red, false)) + f(E.K(C.Green, false)) + f(E.K(C.Blue, false)) + f(E.N(-5)) + f(E.U(18446744073709551615u64)) }"
21)

managed_case(widths
"enum W { A(i8, u8, i16, u16, i32, u32, i64, u64, f32, f64, bool, char) }
func main() -> int { let w = W.A(-128 as i8, 255u8, -32768 as i16, 65535u16, -2147483647, 4294967295u32, -9223372036854775807, 18446744073709551615u64, 1.5f32, 0.1, true, 65)
 match w { A(a, b, c, d, e, f, g, h, i, j, k, l) => {
  if (a as i64 == 0 - 128 && b as i64 == 255 && c as i64 == 0 - 32768 && d as i64 == 65535 && e == 0 - 2147483647 && f as i64 == 4294967295 && g == 0 - 9223372036854775807 && h == 18446744073709551615u64 && i == 1.5f32 && j == 0.1 && k && l == 65) { return 1 } } }
 return 0 }"
1 NO_DIRECT)

managed_case(cycle_opt
"enum Option<T> { Some(T), None }
class N { v: int
 next: Option<N>
 func N(v: int) { this.v = v
 this.next = Option<N>.None } }
func make() -> int { let a = new N(1)
 let b = new N(2)
 a.next = Option<N>.Some(b)
 b.next = Option<N>.Some(a)
 return match a.next { Some(n) => n.v + 1, None => 0 } }
func main() -> int { mut r: int = 0
 for i in 0..50 { r = make() }
 return r }"
3)

managed_case(global_enum
"enum E { A(string, int), B }
let g: E = E.A(\"x\" + \"y\", 9)
func f() -> int { return match g { A(s, n) => n, B => 0 } }
func main() -> int { return f() }"
9)

managed_case(finally_ret
"enum R<T, E> { Ok(T), Err(E) }
class L { n: int }
func f(l: L, r: R<string, string>) -> R<int, string> { try { let s = r?
   l.n = l.n + 1
   return R<int, string>.Ok(4) } finally { l.n = l.n + 10 } }
func main() -> int { let l = new L()
 let a = f(l, R<string, string>.Ok(\"a\" + \"b\"))
 let b = f(l, R<string, string>.Err(\"a\" + \"b\"))
 return l.n + match a { Ok(n) => n, Err(_) => 90 } + match b { Ok(n) => 70, Err(\"ab\") => 6, Err(_) => 80 } }"
31)

managed_case(q_option
"enum Option<T> { Some(T), None }
func h(n: int) -> Option<int> { if (n > 3) { return Option<int>.None }
 return Option<int>.Some(n) }
func s(a: int, b: int) -> Option<f64> { return Option<f64>.Some((h(a)? + h(b)?) as f64) }
func main() -> int { return match s(1, 2) { Some(x) => x as int, None => 100 } + match s(1, 5) { Some(_) => 100, None => 9 } }"
12 NO_DIRECT)

managed_case(q_loop
"enum R<T, E> { Ok(T), Err(E) }
func p(s: string, i: int) -> R<string, int> { if (i == 5) { return R<string, int>.Err(i) }
 return R<string, int>.Ok(s + \"x\") }
func run() -> R<string, int> { mut s: string = \"\"
 for i in 0..10 { s = s + p(\"k\", i)? + \"-\" }
 return R<string, int>.Ok(s) }
func main() -> int { return match run() { Ok(_) => 0, Err(n) => n + 1 } }"
6)

managed_case(q_method
"enum R<T, E> { Ok(T), Err(E) }
class C { v: int
 func get(k: int) -> R<C, string> { if (k == 0) { return R<C, string>.Err(\"e\" + \"f\") }
  return R<C, string>.Ok(this) }
 func both(a: int) -> R<int, string> { return R<int, string>.Ok(this.get(a)?.v + this.get(1)?.v) } }
func main() -> int { let c = new C()
 c.v = 3
 return match c.both(1) { Ok(n) => n, Err(_) => 50 } + match c.both(0) { Ok(n) => 50, Err(_) => 1 } }"
7)

managed_case(q_lambda
"enum Option<T> { Some(T), None }
func main() -> int { let f = |o: Option<int>| -> Option<int> { return Option<int>.Some(o? + 1) }
 return match f(Option<int>.Some(6)) { Some(n) => n, None => 50 } + match f(Option<int>.None) { Some(n) => 50, None => 1 } }"
8)

managed_case(arm_break
"enum Option<T> { Some(T), None }
func two(a: string, b: int) -> int { return b }
func main() -> int { mut n: int = 0
 for i in 0..10 { let k = two(\"a\" + \"b\", match i { 3 => { break } _ => 1 })
  n = n + k }
 return n }"
3)

managed_case(arm_try
"class X { c: int }
func two(a: string, b: int) -> int { return b }
func thr(i: int) -> int { if (i == 1) { let x = new X()
  x.c = 4
  throw x }
 return 1 }
func f(i: int) -> int { return two(\"a\" + \"b\", match i { 5 => 5, _ => { try { return two(\"c\" + \"d\", thr(i)) } catch (x: X) { return x.c } } }) }
func main() -> int { return f(5) + f(1) }"
9)

managed_case(arm_throw
"class X { c: int }
func two(a: string, b: int) -> int { return b }
func f(i: int) -> int { return two(\"a\" + \"b\", match i { 5 => 5, _ => throw new X() }) }
func main() -> int { try { return f(5) + f(1) } catch (x: X) { return 7 } }"
7)

managed_case(result_before
"func f(k: int) -> Result<int, string> { return Result<int, string>.Ok(k) }
enum Result<T, E> { Ok(T), Err(E) }
func main() -> int { return match f(4) { Ok(n) => n, Err(_) => 0 } }"
4)

managed_case(legacy_result
"func f() -> Result<int, Error> { return 1 }
func main() -> int { let v = f()?
 return v }"
1)

managed_case(strarr
"enum E { L(Array<string>), M(Array<Array<int>>) }
func f(e: E) -> int { return match e { L(a) => if2(a[1] == \"bc\"), M(a) => a[1][0] } }
func if2(b: bool) -> int { if (b) { return 1 }
 return 9 }
func main() -> int { return f(E.L([\"a\", \"b\" + \"c\"])) + f(E.M([[0], [1, 2]])) }"
2)

managed_case(match_arr
"func main() -> int { let a = match 3 { 3 => [1, 2, 5], _ => [0, 0, 0] }
 return a[2] }"
5)

managed_case(infer_arr_lit
"enum E { L(Array<i64>) }
func main() -> int { return match E.L([]) { L(a) => 4 } }"
4)

managed_case(infix
"func main() -> int { let x = 3
 return 1 + match x { 1..=5 => 2, _ => 0 } * 4 }"
9)

managed_case(in_cond
"func main() -> int { if (match 3 { 3 => true, _ => false }) { return 1 }
 return 0 }"
1)

managed_case(f64val
"func main() -> int { let x: f64 = match 3 { 3 => 1.5, _ => 2 }
 if (x == 1.5) { return 1 }
 return 0 }"
1 NO_DIRECT)

managed_case(deep
"enum L { N, C(int, L) }
func main() -> int { mut l: L = L.N
 for i in 0..20000 { l = L.C(i, l) }
 return match l { C(19999, _) => 1, _ => 0 } }"
1)

managed_case(partial_throw
"class X { c: int }
enum E { P(string, int, string), N }
func thr(k: int) -> int { if (k == 1) { let x = new X()
  x.c = 20
  throw x }
 return 3 }
func mk(k: int) -> E { return E.P(\"a\" + \"b\", thr(k), \"c\" + \"d\") }
func main() -> int { mut r: int = 0
 for k in 0..2 { try { r = r + match mk(k) { P(_, n, _) => n, N => 90 } } catch (x: X) { r = r + x.c } }
 return r }"
23)

managed_case(partial_question
"enum Option<T> { Some(T), None }
enum E { P(string, Option<int>, string), N }
func g(k: int) -> Option<int> { if (k == 1) { return Option<int>.None }
 return Option<int>.Some(k) }
func mk(k: int) -> Option<E> { return Option<E>.Some(E.P(\"a\" + \"b\", Option<int>.Some(g(k)?), \"c\" + \"d\")) }
func main() -> int { return match mk(1) { Some(_) => 50, None => 0 } + match mk(0) { Some(P(a, Some(0), \"cd\")) => 1, _ => 70 } }"
1)

managed_case(throw_in_arm
"class X { c: int }
enum E { A(string, string), B }
func f(e: E, l: X) -> int { try { match e { A(a, b) => { let s = a + b
     if (s == \"pq\") { l.c = l.c + 1
      throw l }
     return 2 } B => { return 3 } } } finally { l.c = l.c + 10 }
 return 99 }
func main() -> int { let l = new X()
 mut r: int = f(E.B, l) + f(E.A(\"p\", \"p\" + \"p\"), l)
 l.c = 0
 try { r = r + f(E.A(\"p\", \"\" + \"q\"), l) } catch (x: X) { r = r + x.c }
 return r }"
16)

managed_case(subclass_payload
"class A { func v() -> int { return 1 } }
class B extends A { s: string = \"k\"
 func v() -> int { return 11 } }
enum E { H(A), N }
func f(e: E) -> int { return match e { H(a) => a.v(), N => 0 } }
func main() -> int { return f(E.H(new B())) + f(E.H(new A())) }"
12)

managed_case(mutual
"enum Ex { Num(int), Un(Op), None }
enum Op { Neg(Ex), Add(Ex, Ex), Group(Wrap) }
struct Wrap { e: Ex }
func ev(e: Ex) -> int { return match e { Num(n) => n, Un(Neg(Num(n))) => 0 - n, Un(Neg(x)) => 0 - ev(x),
  Un(Add(a, b)) => ev(a) + ev(b), Un(Group(w)) => ev(w.e), None => 0 } }
func main() -> int { let w = Wrap { e: Ex.Un(Op.Neg(Ex.Num(0 - 7))) }
 return ev(Ex.Un(Op.Add(Ex.Un(Op.Group(w)), Ex.Un(Op.Neg(Ex.Un(Op.Neg(Ex.Num(3)))))))) }"
10)

managed_case(used_before
"func main() -> int { return f(E.A(6)) }
func f(e: E) -> int { return match e { A(x) => x, B => 0 } }
enum E { A(int), B }"
6)

managed_case(field_default
"enum E { A(int), B }
class C { e: E = E.A(7)
 static s: E = E.B }
func v(e: E) -> int { return match e { A(x) => x, B => 1 } }
func main() -> int { let c = new C()
 let r = v(c.e) + v(C.s)
 C.s = c.e
 c.e = E.B
 return r - v(c.e) * 7 + v(C.s) }"
8)

managed_case(big_payload
"enum E { Z, A(int, int, int, int, int, int, int, int, int, int, int, int, int, int, int, int, int, int, int, int) }
func main() -> int { return match E.A(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20) { Z => 0,
  A(a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p, q, r, s, t) => a + b + c + d + e + f + g + h + i + j + k + l + m + n + o + p + q + r + s + t } }"
210)

managed_case(many_params
"enum E { A(f64), I(int) }
func v(e: E) -> int { return match e { A(x) => x as int, I(n) => n } }
func f(a: E, b: f64, c: E, d: int, e: E, g: E, h: f64, i: E, j: E, k: int, l: E, m: E) -> int {
 return v(a) + (b as int) + v(c) + d + v(e) + v(g) + (h as int) + v(i) + v(j) + k + v(l) + v(m) }
func main() -> int { return f(E.A(1.0), 2.0, E.I(3), 4, E.A(5.0), E.I(6), 7.0, E.A(8.0), E.I(9), 10, E.A(11.0), E.I(12)) }"
78 NO_DIRECT)

managed_case(fn_payload
"enum E { F(lambda(int) -> int), S(strbuf), N }
func main() -> int { let s = \"a\" + \"b\"
 let e = E.F(|x: int| -> int { if (s == \"ab\") { return x * 2 }
  return 0 })
 return match e { F(f) => f(7), S(_) => 1, N => 0 } }"
14)

managed_case(move_loop
"class P { v: int }
enum E { A(P), B }
func main() -> int { mut t: int = 0
 for i in 1..4 { let p = new P()
  p.v = i
  let e = E.A(move p)
  match move e { A(q) => { t = t + q.v } B => {} } }
 return t }"
6)

managed_case(move_question
"class P { v: int }
enum R<T, E> { Ok(T), Err(E) }
func f(r: R<P, string>) -> R<P, string> { let p = (move r)?
 p.v = p.v + 1
 return R<P, string>.Ok(move p) }
func main() -> int { let p = new P()
 p.v = 8
 return match f(R<P, string>.Ok(p)) { Ok(q) => q.v, Err(_) => 0 } }"
9)

managed_case(cycle_stress
"enum Link { To(Node, string), Many(Array<Link>), End }
class Node { mut next: Link = Link.End
 v: int }
func ring(n: int) -> int { let first = new Node()
 mut at: Node = first
 for i in 1..n { let x = new Node()
  x.v = i
  at.next = Link.To(x, \"s\" + \"t\")
  at = x }
 at.next = Link.Many([Link.To(first, \"a\" + \"b\"), Link.End, Link.To(at, \"c\" + \"d\")])
 return at.v }
func main() -> int { mut r: int = 0
 for i in 0..3000 { r = ring(8) }
 return r }"
7)

managed_case(graph_drop
"enum Link { To(Node), End }
class Node { mut next: Link = Link.End }
func main() -> int { let a = new Node()
 a.next = Link.To(a)
 mut l: Link = a.next
 for i in 0..1000 { l = Link.To(a)
  a.next = l }
 a.next = Link.End
 return match l { To(n) => match n.next { End => 4, To(_) => 1 }, End => 0 } }"
4)

managed_case(ifs_merge
"enum E { A(string, int), B(int), C }
func pick(k: int) -> E { mut e: E = E.C
 if (k > 0) { if (k > 1) { e = E.A(\"x\" + \"y\", k) } else { e = E.B(k) } }
 return e }
func main() -> int { mut t: int = 0
 mut i: int = 0
 while (i < 6) { let e = pick(i)
  i = i + 1
  t = t + match e { A(\"xy\", n) => n, A(_, _) => 100, B(n) => n, C => 0 } }
 return t }"
15)

managed_case(recursion_result
"enum R<T, E> { Ok(T), Err(E) }
func fact(n: int) -> R<int, string> { if (n < 0) { return R<int, string>.Err(\"neg\" + \"\") }
 if (n == 0) { return R<int, string>.Ok(1) }
 return R<int, string>.Ok(n * fact(n - 1)?) }
func main() -> int { return match fact(5) { Ok(n) => n, Err(_) => 0 } + match fact(0 - 1) { Ok(_) => 50, Err(\"neg\") => 0, Err(_) => 60 } }"
120)

managed_case(nested_err
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func a(k: int) -> Result<Option<string>, int> { if (k == 0) { return Result<Option<string>, int>.Err(30) }
 if (k == 1) { return Result<Option<string>, int>.Ok(Option<string>.None) }
 return Result<Option<string>, int>.Ok(Option<string>.Some(\"o\" + \"k\")) }
func b(k: int) -> Result<int, int> { let o = a(k)?
 return Result<int, int>.Ok(match o { Some(\"ok\") => 1, Some(_) => 50, None => 2 }) }
func s(k: int) -> int { return match b(k) { Ok(n) => n, Err(e) => e } }
func main() -> int { return s(0) + s(1) + s(2) }"
33)

managed_case(generic_class
"enum Option<T> { Some(T), None }
class Stack<T> { mut top: Option<T> = Option<T>.None
 func put(v: T) { this.top = Option<T>.Some(v) }
 func get(d: T) -> T { return match this.top { Some(v) => v, None => d } } }
func main() -> int { let s = new Stack<int>()
 let a = s.get(1)
 s.put(4)
 let t = new Stack<string>()
 t.put(\"a\" + \"b\")
 if (t.get(\"\") == \"ab\") { return a + s.get(1) }
 return 0 }"
5)

managed_case(loop_control
"enum Tok { Num(int), Skip(string), Stop }
func main() -> int { let ts: Array<Tok> = [Tok.Num(4), Tok.Skip(\"a\" + \"b\"), Tok.Num(20), Tok.Stop, Tok.Num(100)]
 mut t: int = 0
 for k in ts { match k { Num(n) => { t = t + n } Skip(s) => { continue } Stop => { break } } }
 return t }"
24)

managed_case(arr_replace
"enum E { A(string), N(int) }
func main() -> int { mut a: Array<E> = [E.A(\"x\" + \"y\"), E.N(3)]
 a[0] = a[1]
 a[1] = E.A(\"z\" + \"w\")
 return match a[0] { N(n) => n, A(_) => 50 } + match a[1] { A(\"zw\") => 4, _ => 60 } }"
7)

managed_case(char_float_pat
"enum E { C(char), F(f64) }
func f(e: E) -> int { return match e { C(65) => 1, C(_) => 10, F(0.5) => 2, F(-1.5) => 4, F(_) => 20 } }
func main() -> int { return f(E.C(65)) + f(E.F(0.5)) + f(E.F(0.0 - 1.5)) }"
7 NO_DIRECT)

managed_case(shadow_arm
"enum E { A(int), B }
func main() -> int { let x = 5
 mut t: int = 0
 match E.A(7) { A(x) => { t = t + x } B => {} }
 return t + x }"
12)

managed_case(interfn_ptr
"enum E { A(int), B }
func k(e: E) -> int { return match e { A(n) => n, B => 1 } }
func app(f: lambda(E) -> int, e: E) -> int { return f(e) }
func main() -> int { return app(|e: E| => k(e), E.A(2)) + app(|e: E| -> int { return k(e) }, E.B) }"
3)

managed_case(unused_value
"enum E { A(string), B }
func main() -> int { E.A(\"a\" + \"b\")
 let u = E.A(\"c\" + \"d\")
 match E.A(\"e\" + \"f\") { _ => {} }
 return 1 }"
1)

managed_case(tail_generic_chain
"enum Option<T> { Some(T), None }
func flat<T>(o: Option<Option<T>>) -> Option<T> { return match o { Some(i) => i, None => Option<T>.None } }
func main() -> int { return match flat<string>(Option<Option<string>>.Some(Option<string>.Some(\"a\" + \"b\"))) { Some(\"ab\") => 9, _ => 0 } }"
9)

managed_case(unused_templates
"enum Option<T> { Some(T), None }
enum R<T, E> { Ok(T), Err(E) }
func q<T>(o: Option<T>) -> Option<T> { let v = o?
 return Option<T>.Some(v) }
func r<T, E>(o: R<Option<T>, E>, d: T) -> T { return match o { Ok(Some(v)) => v, R.Ok(None) => d, Err(e) => d } }
class K<T> { o: Option<T>
 func get(d: T) -> T { return match this.o { Some(v) => v, None => d } } }
func main() -> int { return match Option<int>.Some(2) { Some(v) => v, None => 0 } }"
2)

managed_case(nested_templates
"enum Option<T> { Some(T), None }
struct Box<T> { v: T }
func deep<T>(x: T) -> Option<Box<Option<T>>> { return Option<Box<Option<T>>>.Some(Box<Option<T>> { v: Option<T>.Some(x) }) }
func main() -> int { return match deep<int>(6) { Some(b) => match b.v { Some(n) => n, None => 0 }, None => 1 } }"
6)

managed_case(plain_generic_nested
"enum Flag<T> { On, Off }
enum Option<T> { Some(T), None }
func f(o: Option<Flag<int>>) -> int { return match o { Some(On) => 1, Some(Flag.Off) => 5, None => 0 } }
func main() -> int { return f(Option<Flag<int>>.Some(Flag<int>.On)) + f(Option<Flag<int>>.Some(Flag<int>.Off)) + f(Option<Flag<int>>.None) }"
6)

managed_case(doc_example
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
enum Shape { Dot, Circle(int), Rect(w: int, h: int) }
func area(s: Shape) -> int {
    return match s {
        Dot => 0,
        Circle(r) => 3 * r * r,
        Rect(w, h) => w * h
    }
}
func half(n: int) -> Result<int, string> {
    if n % 2 == 1 { return Result<int, string>.Err(\"odd\") }
    return Result<int, string>.Ok(n / 2)
}
func quarter(n: int) -> Result<int, string> {
    let h = half(n)?
    return half(h)
}
func main() -> int {
    let limit = 3
    mut t: int = 0
    match 3 { limit => { t = 4 } _ => {} }
    return t + area(Shape.Rect(2, 2)) + area(Shape.Circle(1)) + match quarter(12) { Ok(n) => n, Err(_) => 90 } + area(Shape.Dot)
}"
14)

managed_case(match_in_target
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 for i in 0..3 { a[match i { 0 => 1, 1 => 2, _ => 0 }] += 5 }
 a[match 1 { 1 => 2, _ => 0 }] = 14
 return a[0] + a[1] + a[2] }"
27)

managed_case(name_patterns
"func f(n: int, limit: int) -> int { match n { limit => { return 1 } 5 => { return 2 } _ => { return 3 } } }
func g(s: string, t: string) -> int { return match s { t => 10, \"b\" => 20, _ => 30 } }
func main() -> int { return f(4, 4) + f(5, 4) + f(6, 4) * 5 + f(5, 5) + g(\"a\" + \"\", \"a\") + g(\"b\", \"a\") + g(\"c\", \"a\") + g(\"x\", \"y\") + match true { _ => 12 } }"
121)

# Whole values, not only an exit code.
managed_print(printed_values
"enum V { I(i64), U(u64), F(f64), S(string), L(Array<V>), N }
func show(v: V) {
  match v {
    I(x) => { print(x) }
    U(x) => { print(x) }
    F(x) => { print(x) }
    S(x) => { print(x) }
    L(x) => { for y in x { show(y) } }
    N => { print(\"none\") }
  }
}
func main() -> int {
  let inner = V.L([V.S(\"a\" + \"b\"), V.N])
  show(V.L([V.I(-9223372036854775807), V.U(18446744073709551615u64), V.F(-0.125), inner]))
  return 0
}"
"-9223372036854775807\n18446744073709551615\n-0.125000\nab\nnone\n" NO_DIRECT NO_LEGACY)

# Enums of another module. `Result` is declared there, after this file has used it.
file(WRITE "${OUTPUT_DIR}/enum_mod.cpx"
"public enum Result<T, E> { Ok(T), Err(E) }
public enum Shape { Dot, Rect(w: int, h: int), Named(string, Shape) }
public func area(s: Shape) -> int {
 return match s { Dot => 0, Rect(w, h) => w * h, Named(_, inner) => area(inner) } }
public func half(n: int) -> Result<int, string> {
 if (n % 2 == 1) { return Result<int, string>.Err(\"odd\" + \"\") }
 return Result<int, string>.Ok(n / 2) }
")
managed_case(imported
"import \"enum_mod\"
func quarter(n: int) -> Result<int, string> { return Result<int, string>.Ok(half(half(n)?)?) }
func code(r: Result<int, string>) -> int { return match r { Ok(n) => n, Err(\"odd\") => 40, Err(_) => 90 } }
func main() -> int {
 let s = Shape.Named(\"a\" + \"b\", Shape.Rect(2, 3))
 return area(s) + match s { Named(\"ab\", Rect(w, _)) => w, _ => 50 } + code(quarter(12)) + code(quarter(6)) }"
51)
managed_case(imported_alias
"import \"enum_mod\" as m
func main() -> int { return m.area(Shape.Rect(3, 4)) }"
12)
managed_reject(imported_not_exhaustive
"import \"enum_mod\"
func main() -> int { match Shape.Dot { Dot => { return 0 } Rect(_, _) => { return 1 } } return 2 }"
"'Named' is missing")
