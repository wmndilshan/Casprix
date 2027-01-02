# Moves and loans through loops, branches, closures, `try` and early exits.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(move_fresh
"class P { v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> int { return p.v }
func main() -> int { mut t: int = 0
 for i in 0..5 { let p = new P(i)
  t += eat(move p) }
 return t }"
10)

managed_case(move_reinit
"class P { v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> int { return p.v }
func main() -> int { mut t: int = 0
 mut p: P = new P(0)
 for i in 0..5 { t += eat(move p)
  p = new P(i + 1) }
 return t }"
10)

managed_case(move_break
"class P { v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P(3)
 mut i: int = 0
 while i < 5 { i += 1
  if i == 2 { return eat(move p) } }
 return 0 }"
3)

managed_reject(move_break_lost
"class P { v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P(3)
 mut i: int = 0
 while i < 5 { i += 1
  if i == 2 { eat(move p)
   break } }
 return p.v }"
"moved")

managed_reject(move_cont_lost
"class P { v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P(3)
 mut i: int = 0
 while i < 5 { i += 1
  if i < 4 { eat(move p)
   continue } }
 return 0 }"
"moved")

managed_reject(move_cont_lost2
"class P { v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P(3)
 mut i: int = 0
 mut t: int = 0
 while i < 5 { i += 1
  if i < 4 { eat(move p)
   continue }
  t += p.v }
 return t }"
"moved")

managed_reject(move_loop
"class P { v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P()
 for i in 0..5 { eat(move p) }
 return 0 }"
"moved")

managed_reject(move_after_loop
"class P { v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P()
 for i in 0..1 { eat(move p)
  break }
 return p.v }"
"moved")

managed_reject(move_cond_while
"class P { v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P()
 mut i: int = 0
 while p.v + i < 5 { eat(move p)
  i += 1 }
 return 0 }"
"moved")

managed_reject(move_cond_move
"class P { v: int }
func eat(p: P) -> bool { return p.v < 3 }
func main() -> int { let p = new P()
 while eat(move p) { }
 return 0 }"
"moved")

managed_case(move_cond_move_reinit
"class P { v: int }
func eat(p: P) -> bool { return p.v > 3 }
func main() -> int { mut p: P = new P()
 while eat(move p) { p = new P() }
 return 0 }"
0)

managed_reject(move_after_cond_move
"class P { v: int }
func eat(p: P) -> bool { return p.v > 3 }
func main() -> int { mut p: P = new P()
 while eat(move p) { p = new P() }
 return p.v }"
"moved")

managed_reject(move_nested
"class P { v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { mut p: P = new P()
 for i in 0..3 { for j in 0..2 { if j == 1 { eat(move p)
    break } }
  print(p.v) }
 return 0 }"
"moved")

managed_case(move_nested_reinit
"class P { v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { mut p: P = new P()
 for i in 0..3 { for j in 0..2 { if j == 1 { eat(move p)
    break } }
  p = new P()
  print(p.v) }
 return 0 }"
0)

managed_case(move_allpaths
"class P { v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { mut p: P = new P()
 mut i: int = 0
 while i < 9 { i += 1
  if i % 3 == 0 { eat(move p)
   p = new P()
   continue }
  if i == 8 { eat(move p)
   return 0 }
  eat(p) }
 return p.v }"
0)

managed_reject(move_field_after
"class P { v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P()
 if p.v == 0 { eat(move p) }
 return p.v }"
"moved")

managed_reject(move_match_break
"class P { v: int }
enum O { A(int), B }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P()
 let o = O.A(3)
 for i in 0..3 { match o { A(x) => { eat(move p)
    break } B => { } } }
 return p.v }"
"moved")

managed_reject(move_reinit_break
"class P { v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { mut p: P = new P()
 for i in 0..3 { eat(move p)
  if i == 1 { break }
  p = new P() }
 return p.v }"
"moved")

managed_reject(global_move
"class P { v: int }
mut g: P = new P()
func eat(p: P) -> int { return p.v }
func f() -> int { return eat(move g) }
func main() -> int { f()
 return f() }"
"move")

managed_reject(slice_realloc
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 let s = a[0..2]
 a = [4]
 return s[1] }"
"borrowed")

managed_reject(slice_move
"func eat(a: Array<int>) -> int { return a[0] }
func main() -> int { let a: Array<int> = [1, 2, 3]
 let s = a[0..2]
 eat(move a)
 return s[1] }"
"borrowed")

managed_case(slice_loop
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 mut s: slice<int> = a[0..2]
 for i in 0..3 { a = [4]
  s = a[0..1] }
 return s[0] }"
4)

managed_case(slice_outlives
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 mut s: slice<int> = a[0..2]
 if true { let b: Array<int> = [7, 8]
  s = b[0..2] }
 return s[1] }"
8)

managed_case(slice_field_owner
"class H { mut a: Array<int> }
func main() -> int { let h = new H()
 h.a = [1, 2, 3]
 let s = h.a[0..2]
 h.a = [9]
 return s[1] }"
2)

managed_case(slice_temp
"func mk() -> Array<int> { return [1, 2, 3] }
func main() -> int { let s = mk()[0..2]
 return s[1] }"
2)

managed_reject(borrow_cond
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 mut s: slice<int> = a[0..2]
 mut b: Array<int> = [5, 6]
 if b[0] == 5 { s = b[0..1] }
 a = [4]
 return s[0] }"
"Cannot assign to .a. while borrowed")

managed_reject(borrow_cond2
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 mut s: slice<int> = a[0..2]
 mut b: Array<int> = [5, 6]
 if b[0] == 5 { s = b[0..1] }
 b = [4]
 return s[0] }"
"borrowed")

managed_case(borrow_loop
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 mut b: Array<int> = [5, 6]
 mut s: slice<int> = b[0..1]
 for i in 0..3 { b = [7]
  s = b[0..1] }
 return s[0] }"
7)

managed_reject(borrow_branch_slice
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 mut b: Array<int> = [5, 6]
 mut s: slice<int> = a[0..1]
 mut i: int = 0
 while i < 3 { if i == 1 { s = b[0..1]
   i += 1
   continue }
  i += 1
  a = [3] }
 return s[0] }"
"Cannot assign to .a. while borrowed")

managed_reject(ref_param_store
"class P { v: int }
class H { mut p: P }
func keep(h: H, p: &P) { h.p = p }
func main() -> int { return 0 }"
"borrow")

managed_reject(ref_ret
"class P { v: int }
func keep(p: &P) -> P { return p }
func main() -> int { return 0 }"
"borrow")

managed_reject(ref_enum
"class P { v: int }
enum O { S(P), N }
func keep(p: &P) -> O { return O.S(p) }
func main() -> int { return 0 }"
"borrow")

managed_reject(ref_field
"class P { v: int }
class H { p: P }
func keep(p: &P) -> H { return H { p: p } }
func main() -> int { return 0 }"
"borrow")

managed_reject(ref_let
"class P { v: int }
func keep(p: &P) -> P { let q = p
 return q }
func main() -> int { return 0 }"
"Cannot return borrowed value .q.")

managed_reject(ref_move
"class P { v: int }
func eat(p: P) -> int { return p.v }
func keep(p: &P) -> int { return eat(move p) }
func main() -> int { return 0 }"
"borrow")

managed_reject(two_mut
"class P { mut v: int }
func two(a: &mut P, b: &mut P) { a.v = b.v }
func main() -> int { let p = new P()
 two(&mut p, &mut p)
 return 0 }"
"borrow")

managed_reject(mut_and_shared
"class P { mut v: int }
func two(a: &mut P, b: &P) { a.v = b.v }
func main() -> int { let p = new P()
 two(&mut p, &p)
 return 0 }"
"borrow")

managed_reject(move_and_borrow
"class P { mut v: int }
func two(a: P, b: &P) -> int { return a.v }
func main() -> int { let p = new P()
 return two(move p, &p) }"
"move")

managed_reject(borrow_and_move
"class P { mut v: int }
func two(b: &P, a: P) -> int { return a.v }
func main() -> int { let p = new P()
 return two(&p, move p) }"
"borrow")

managed_reject(move_twice
"class P { mut v: int }
func two(b: P, a: P) -> int { return a.v }
func main() -> int { let p = new P()
 return two(move p, move p) }"
"move")

managed_reject(lambda_move
"class P { mut v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P()
 let f = |x: int| => eat(move p)
 return f(1) + f(2) }"
"error")

managed_reject(short_circuit
"class P { mut v: int }
func eat(p: P) -> bool { return p.v == 9 }
func main() -> int { let p = new P()
 if p.v == 1 && eat(move p) { return 1 }
 return p.v }"
"moved")

managed_reject(match_expr_move
"class P { mut v: int }
enum O { A, B(int) }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P()
 let x = match O.A { A => eat(move p), B(n) => n }
 return p.v }"
"moved")

managed_reject(try_move
"class P { mut v: int }
class E { v: int }
func eat(p: P) -> int { throw new E() }
func main() -> int { let p = new P()
 try { eat(move p) } catch (e: E) { return p.v }
 return 0 }"
"moved")

managed_reject(field_moved
"class P { mut v: int
 func get() -> int { return this.v } }
func eat(p: P) -> int { return p.v }
func main() -> int { let p = new P()
 eat(move p)
 return p.get() }"
"moved")

managed_case(question_move
"enum Res<T, E> { Ok(T), Err(E) }
class P { v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> int { return p.v }
func get(n: int) -> Res<P, string> { if n % 2 == 1 { return Res<P, string>.Err(\"odd\") }
 return Res<P, string>.Ok(new P(n)) }
func both(n: int) -> Res<int, string> { let a = new P(n)
 let b = get(n)?
 let t = eat(move a) + eat(move b)
 return Res<int, string>.Ok(t) }
func main() -> int { mut t: int = 0
 for i in 0..4 { t += match both(i) { Ok(x) => x, Err(e) => 4 } }
 return t }"
12)

managed_case(nested_payload
"enum Opt<T> { Some(T), None }
enum Res<T, E> { Ok(T), Err(E) }
class P { v: int
 func P(v: int) { this.v = v } }
func make(n: int) -> Opt<Res<P, string>> { if n == 0 { return Opt<Res<P, string>>.None }
 if n == 1 { return Opt<Res<P, string>>.Some(Res<P, string>.Err(\"no\" + \"ne\")) }
 return Opt<Res<P, string>>.Some(Res<P, string>.Ok(new P(n))) }
func main() -> int { mut t: int = 0
 mut keep: Opt<Res<P, string>> = make(0)
 for i in 0..6 { keep = make(i)
  match keep { Some(Ok(p)) => { t += p.v } Some(Err(s)) => { t += 3 } None => { t += 4 } } }
 return t }"
21)

managed_case(finally_break
"class P { v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> int { return p.v }
func main() -> int { mut p: P = new P(1)
 mut t: int = 0
 for i in 0..5 { try { t += eat(move p)
   if i == 2 { break } } finally { p = new P(i + 2) } }
 return t }"
6)

managed_reject(finally_break_lost
"class P { v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { mut p: P = new P()
 for i in 0..5 { try { if i == 2 { break } } finally { eat(move p) }
  p = new P() }
 return p.v }"
"moved")

managed_case(for_in_move
"class P { v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> int { return p.v }
func main() -> int { let a: Array<P> = [new P(1), new P(2), new P(3)]
 mut t: int = 0
 for p in a { t += eat(move p) }
 return t }"
6)

managed_reject(for_in_twice
"class P { v: int }
func eat(p: P) -> int { return p.v }
func main() -> int { let a: Array<P> = [new P()]
 for p in a { eat(move p)
  eat(move p) }
 return 0 }"
"moved")

managed_reject(drop_loop
"class P { v: int }
func main() -> int { let p = new P()
 for i in 0..3 { drop(p) }
 return 0 }"
"moved")

managed_case(drop_renew
"class P { v: int
 func P(v: int) { this.v = v } }
func main() -> int { mut p: P = new P(0)
 for i in 0..4 { drop(p)
  p = new P(i + 1) }
 return p.v }"
4)

managed_reject(cond_slice
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 mut s: slice<int> = a[0..2]
 mut b: Array<int> = [5, 6]
 if b[0] == 5 { s = b[0..1] }
 a = [4]
 return s[0] }"
"Cannot assign to .a. while borrowed")

managed_reject(cond_slice_kept
"func main() -> int { mut a: Array<int> = [1, 2, 3]
 mut s: slice<int> = a[0..2]
 mut b: Array<int> = [5, 6]
 if b[0] == 6 { s = b[0..1] }
 a = [4]
 return s[0] }"
"Cannot assign to .a. while borrowed")

managed_case(module_move
"class P { v: int
 func P(v: int) { this.v = v } }
mut g: P = new P(1)
func eat(p: P) -> int { return p.v }
func f() -> int { let r = eat(move g)
 g = new P(r + 1)
 return r }
func main() -> int { f()
 f()
 return f() + 1 }"
4)

managed_case(return_in_nested
"class P { v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> int { return p.v }
func f(n: int) -> int { let p = new P(n)
 for i in 0..3 { for j in 0..3 { if i * j == 2 { return eat(move p) } } }
 return p.v }
func main() -> int { return f(3) }"
3)
