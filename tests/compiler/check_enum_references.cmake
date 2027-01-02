# Enum variants that are a tagged reference to their payload, without an object of
# their own. docs/architecture/enums.md. `allocates(n)` says how many objects the next
# program may make, counted by the runtime: its own objects and no wrappers.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")
macro(allocates count)
    set(MANAGED_ALLOCATIONS ${count})
endmacro()

managed_case(all_forms
"class K { mut v: int
  func K(v: int) { this.v = v } }
enum E { A(int), B(K), C(string), D(Array<int>), F(K), G(K, int), H }
func f(e: E) -> int { return match e { A(x) => x, B(k) => k.v * 2, C(s) => if_text(s), D(a) => a[0] + a[2], F(k) => k.v * 3, G(k, n) => k.v * n, H => 100 } }
func if_text(s: string) -> int { if s == \"text\" { return 9 }
  return 0 }
func main() -> int { let k = new K(5)
  mut e: E = E.A(-3)
  mut t: int = f(e)
  e = E.B(k)
  t += f(e)
  e = E.C(\"text\")
  t += f(e)
  e = E.D([1, 2, 3])
  t += f(e)
  e = E.F(k)
  t += f(e)
  e = E.G(k, 4)
  t += f(e)
  e = E.H
  t += f(e)
  e = E.B(k)
  return t + f(e) - 123 }"
42)

allocates(1)
managed_case(same_object
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
enum E { L(K), M(K), N }
func both(a: E, b: E) -> int { return match a { L(x) => match b { L(y) => 1, M(y) => x.v * 10 + y.v, N => 2 }, M(x) => 3, N => 4 } }
func main() -> int { let k = new K(1)
  let l = E.L(k)
  let m = E.M(k)
  let o = Option<K>.Some(k)
  let r = Result<K, K>.Err(k)
  match m { M(x) => { x.v = 3 } L(x) => {} N => {} }
  if k.v != 3 || both(l, m) != 33 { return 1 }
  match o { Some(x) => { x.v += 4 } None => {} }
  return match r { Ok(x) => 2, Err(x) => x.v * 6 } }"
42)
unset(MANAGED_ALLOCATIONS)

managed_case(payload_types
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
class Sub extends K { func Sub(v: int) { super.K(v) }
  func twice() -> int { return this.v * 2 } }
struct P { x: int, y: int }
enum F { Fn(lambda(int) -> int), Buf(strbuf), No }
func add2(x: int) -> int { return x + 2 }
func call(f: F) -> int { return match f { Fn(g) => g(5), Buf(b) => b.len() as int, No => 0 } }
func main() -> int { let n = 3
  let s = Option<Sub>.Some(new Sub(4))
  let p = Option<P>.Some(P { x: 6, y: 7 })
  mut b: strbuf = strbuf_new()
  b.append(\"four\")
  mut t: int = match s { Some(x) => x.twice(), None => 0 }
  t += match p { Some(q) => q.x - q.y, None => 0 }
  t += call(F.Fn(|x: int| -> int { return x + n })) + call(F.Fn(add2)) + call(F.Buf(b)) + call(F.No)
  return t + 16 }"
42)

allocates(4)
managed_case(results
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
class X { c: int
  func X(c: int) { this.c = c } }
func a(n: int) -> Result<K, X> { if n < 0 { return Result<K, X>.Err(new X(n)) }
  return Result<K, X>.Ok(new K(n)) }
func b(n: int) -> Result<int, X> { let k = a(n)?
  return Result<int, X>.Ok(k.v + 1) }
func c(n: int) -> Result<K, int> { if n == 0 { return Result<K, int>.Err(-7) }
  return Result<K, int>.Ok(new K(n)) }
func d(n: int) -> Result<K, int> { let k = c(n)?
  k.v += 10
  return Result<K, int>.Ok(k) }
func num(r: Result<int, X>) -> int { return match r { Ok(v) => v, Err(x) => x.c * 100 } }
func obj(r: Result<K, int>) -> int { return match r { Ok(k) => k.v, Err(e) => e } }
func main() -> int { return num(b(5)) + num(b(-1)) + obj(d(3)) + obj(d(0)) + 130 - new K(0).v }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(22)
managed_case(fields_and_arrays
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
class Box { mut o: Option<K> = Option<K>.None }
func main() -> int { let box = new Box()
  mut list: Array<Option<K>> = [Option<K>.None, Option<K>.None, Option<K>.None]
  mut t: int = 0
  for i in 0..20 { let k = new K(i)
    list[i % 3] = Option<K>.Some(k)
    if i % 4 == 0 { box.o = list[i % 3] }
    if i % 7 == 0 { box.o = Option<K>.None }
    t += match box.o { Some(x) => x.v, None => 1 } }
  for o in list { t += match o { Some(x) => x.v, None => 1000 } }
  return t - 151 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(12)
managed_case(merges_and_loops
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
func pick(n: int, a: Option<K>) -> Option<K> { mut r: Option<K> = Option<K>.None
  if n % 3 == 0 { r = a }
  else { if n % 3 == 1 { r = Option<K>.Some(new K(n)) } }
  return r }
func down(n: int, o: Option<K>) -> int { if n == 0 { return match o { Some(k) => k.v, None => 0 } }
  return down(n - 1, match o { Some(k) => Option<K>.Some(k), None => Option<K>.None }) + 1 }
func main() -> int { let a = Option<K>.Some(new K(2))
  mut last: Option<K> = Option<K>.None
  mut t: int = 0
  for i in 0..30 { last = match pick(i, a) { Some(k) => Option<K>.Some(k), None => last }
    t += match last { Some(k) => k.v, None => 0 } }
  return t - 264 + down(9, a) + new K(0).v - 15 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(1)
managed_case(empty_payload
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class N { mut v: int
  mut next: N }
func main() -> int { let n = new N()
  let o = Option<N>.Some(n.next)
  let r = Result<N, N>.Err(n.next)
  let a = match o { Some(x) => 40, None => 0 }
  return a + match r { Ok(x) => 1, Err(x) => 2 } }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(5)
managed_case(nested
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
func f(o: Option<Option<K>>) -> int { return match o { Some(Some(k)) => k.v, Some(None) => 10, None => 20 } }
func g(r: Result<Option<K>, K>) -> int { return match r { Ok(Some(k)) => k.v, Ok(None) => 1, Err(k) => k.v * 2 } }
func main() -> int { let k = new K(3)
  let o = Option<K>.Some(k)
  return f(Option<Option<K>>.Some(o)) + f(Option<Option<K>>.Some(Option<K>.None)) + f(Option<Option<K>>.None) +
    g(Result<Option<K>, K>.Ok(o)) + g(Result<Option<K>, K>.Ok(Option<K>.None)) + g(Result<Option<K>, K>.Err(k)) - 1 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(40)
managed_case(cycles
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class N { v: int
  mut next: Option<N> = Option<N>.None
  mut plain: N
  mut more: Array<Option<N>>
  func N(v: int) { this.v = v } }
func round(i: int) -> int { let s = new N(i)
  s.next = Option<N>.Some(s)
  let a = new N(1)
  let b = new N(2)
  a.next = Option<N>.Some(b)
  b.next = Option<N>.Some(a)
  let c = new N(3)
  let d = new N(4)
  c.next = Option<N>.Some(d)
  d.plain = c
  let e = new N(5)
  let f = new N(6)
  e.more = [Option<N>.Some(f), Option<N>.None, Option<N>.Some(e), Option<N>.Some(f)]
  f.next = Option<N>.Some(e)
  return match s.next { Some(x) => x.v, None => 100 } + match b.next { Some(x) => x.v, None => 100 } +
    match d.plain.next { Some(x) => x.v, None => 100 } + match f.next { Some(x) => match x.more[0] { Some(y) => y.v, None => 100 }, None => 100 } }
func main() -> int { mut t: int = 0
  for i in 0..5 { t += round(i) }
  return t - 23 }"
42)
unset(MANAGED_ALLOCATIONS)

managed_case(survivors
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class N { v: int
  mut next: Option<N> = Option<N>.None
  mut plain: N
  mut more: Array<Option<N>>
  func N(v: int) { this.v = v } }
func ring(keep: N) -> int { let a = new N(1)
  let b = new N(2)
  a.next = Option<N>.Some(b)
  b.next = Option<N>.Some(a)
  a.plain = keep
  b.more = [Option<N>.Some(keep), Option<N>.None]
  return 0 }
func main() -> int { let keep = new N(40)
  keep.next = Option<N>.Some(new N(2))
  for i in 0..3000 { ring(keep) }
  return keep.v + match keep.next { Some(x) => x.v, None => 0 } }"
42)

allocates(3)
managed_case(replaced_in_arm
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
class Box { mut o: Option<K> = Option<K>.None }
func take(b: Box) -> int { match b.o { Some(k) => { b.o = Option<K>.None
      let other = new K(1)
      b.o = Option<K>.Some(other)
      return k.v + other.v } None => { return 0 } } }
func main() -> int { let b = new Box()
  b.o = Option<K>.Some(new K(40))
  return take(b) + match b.o { Some(k) => k.v, None => 0 } }"
42)
unset(MANAGED_ALLOCATIONS)

managed_case(moves_and_throws
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
class Stop { c: int
  func Stop(c: int) { this.c = c } }
enum Two { A(K), B(K, Option<K>), No }
func bad(n: int) -> Option<K> { if n > 1 { throw new Stop(n) }
  return Option<K>.Some(new K(n)) }
func eat(o: Option<K>) -> int { return match move o { Some(k) => k.v, None => 0 } }
func make(n: int) -> int { let t = Two.B(new K(n), bad(n))
  return match t { B(a, Some(b)) => a.v + b.v, _ => 50 } }
func early(o: Option<K>) -> int { match o { Some(k) => { if k.v > 5 { return k.v } } None => { return 1 } }
  return 2 }
func main() -> int { mut t: int = 0
  for i in 0..4 { try { t += make(i) } catch (s: Stop) { t += s.c * 2 } }
  let o = Option<K>.Some(new K(9))
  let p = move o
  t += eat(move p) + early(Option<K>.Some(new K(8))) + early(Option<K>.Some(new K(3))) + early(Option<K>.None)
  return t + 10 }"
42)

allocates(2)
managed_case(borrows
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
enum E { A(K), B(int, int), No }
func see(e: &E) -> int { return match e { A(k) => k.v, B(x, y) => x + y, No => 0 } }
func bump(o: &mut Option<K>) -> int { return match o { Some(k) => add(k), None => 0 } }
func add(k: K) -> int { k.v += 1
  return k.v }
func main() -> int { let k = new K(5)
  let e = E.A(k)
  let r = &e
  let b = E.B(3, 4)
  let rb = &b
  mut o: Option<K> = Option<K>.Some(k)
  let x = bump(&mut o)
  return x + see(&e) + match r { A(y) => y.v, _ => 0 } + match rb { B(y, z) => y * z, _ => 0 } + see(&b) + 5 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(3)
managed_case(stack_arguments
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
func f(a: int, o1: Option<K>, b: i64, r1: Result<K, int>, k: K, o2: Option<int>, r2: Result<int, K>, d: i16, o3: Option<K>, o4: Option<K>, n: int) -> Option<K> {
  if n > 0 { return f(a + 1, o4, b, r1, k, o2, r2, d, o1, o3, n - 1) }
  let x = match o1 { Some(v) => v.v, None => 1000 } + match o3 { Some(v) => v.v, None => 100 } * 2 + match o4 { Some(v) => v.v, None => 7 } * 3
  let y = match r1 { Ok(v) => v.v, Err(e) => e } + match r2 { Ok(v) => v, Err(e) => e.v } + match o2 { Some(v) => v, None => 50 }
  k.v = a + x + y + b as int + d as int
  return Option<K>.Some(k) }
func main() -> int { let k = new K(0)
  let p = Option<K>.Some(new K(4))
  let q = Result<int, K>.Err(new K(6))
  let r = f(1, p, 20i64, Result<K, int>.Err(-9), k, Option<int>.Some(3), q, -2i16, Option<K>.Some(k), Option<K>.None, 3)
  return match r { Some(v) => v.v + k.v - 52, None => 1 } }"
42)
unset(MANAGED_ALLOCATIONS)

managed_trap(empty_value
"enum Option<T> { Some(T), None }
class K { v: int }
class B { func B() { this.hook() }
  func hook() { } }
class D extends B { o: Option<K>
  func D() { super.B()
    this.o = Option<K>.None }
  func hook() { match this.o { Some(_) => { print(\"some\") } _ => { print(\"other\") } } } }
func main() -> int { let d = new D()
  return 0 }"
"empty reference")

managed_reject(used_after_move
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
func main() -> int { let k = new K(1)
 let a = Option<K>.Some(move k)
 return k.v + match a { Some(v) => v.v, None => 0 } }"
"Use of moved value 'k'")

file(WRITE "${OUTPUT_DIR}/reference_mod.cpx"
"public class K { public mut v: int
  public func K(v: int) { this.v = v } }
public enum Found { Yes(K), Text(string), No }
public func find(n: int) -> Found { if n > 0 { return Found.Yes(new K(n)) }
  return Found.No }
public func value(f: Found) -> int { return match f { Yes(k) => k.v, Text(_) => 1, No => 2 } }
")
allocates(2)
managed_case(imported
"import \"reference_mod\"
func main() -> int { let f = find(30)
  return value(f) + value(find(0)) + match f { Yes(k) => k.v / 3, _ => 0 } + value(Found.Yes(new K(0))) }"
42)
unset(MANAGED_ALLOCATIONS)
