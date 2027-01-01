# Fixed arrays in objects, slices of them, and the bounds of every fixed array.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(field
"struct S { mut a: [int; 4]
 mut n: int }
func main() -> int { let s: S = S { a: [1, 2, 3, 4], n: 5 }
 s.a[1] = 8
 mut t: int = 0
 for v in s.a { t += v }
 return t + s.n }"
21)

managed_case(types
"struct S { mut a: [i8; 3]
 mut b: [u16; 5]
 mut c: [i64; 2]
 mut d: [bool; 9]
 mut z: int }
func main() -> int { let s: S = new S()
 s.z = 60
 mut i: int = 0
 while i < 3 { s.a[i] = 0i8 - 1i8
  i += 1 }
 i = 0
 while i < 5 { s.b[i] = 65535u16
  i += 1 }
 s.c[1] = 4294967296i64
 i = 0
 while i < 9 { s.d[i] = i % 2 == 0
  i += 1 }
 mut n: int = s.z
 if s.a[2] == -1i8 { n += 1 }
 if s.b[0] == 65535u16 { n += 2 }
 if s.b[4] == 65535u16 { n += 2 }
 if s.c[0] == 0i64 { n += 2 }
 if s.c[1] == 4294967296i64 { n += 2 }
 for d in s.d { if d { n += 1 } }
 if s.d[8] { n += 3 }
 return n }"
77)

managed_case(copy
"struct S { mut a: [int; 3]
 mut n: int = 100 }
func mk() -> S { return S { a: [7, 8, 9] } }
func main() -> int { mut x: [int; 3] = [1, 2, 3]
 let s: S = S { a: x }
 x[0] = 50
 let t: S = S { a: s.a }
 s.a[0] = 60
 let y: [int; 3] = t.a
 t.a = mk().a
 s.a = [4, 5, t.a[2]]
 let z: [int; 3] = mk().a
 return y[0] + s.a[2] + mk().a[2] + s.n }"
119)

managed_case(self
"struct S { mut a: [int; 3]
 mut o: Array<int> }
func main() -> int { mut s: S = S { a: [1, 2, 3], o: [0] }
 s.a = s.a
 s.a = [s.a[2], s.a[1], s.a[0]]
 return s.a[0] + s.a[1] + s.a[2] }"
6)

managed_case(slice
"struct S { mut a: [int; 4] }
func sum(v: &[int]) -> int { mut n: int = 0
 for x in v { n += x }
 return n }
func main() -> int { mut s: S = S { a: [1, 2, 3, 4] }
 let v = s.a[1..4]
 s = S { a: [9, 9, 9, 9] }
 return sum(&v) }"
9)

managed_case(this
"class M { public mut a: [int; 4]
 func fill(k: int) -> void { mut i: int = 0
  while i < 4 { this.a[i] = i * k
   i += 1 } }
 func sum() -> int { mut n: int = 0
  for v in this.a { n += v }
  return n } }
class K extends M { public mut z: int = 0 }
func main() -> int { let m: K = new K()
 m.fill(5)
 return m.sum() + m.z }"
30)

managed_case(free_in_index
"class G { static mut s: S = S { a: [1, 2, 3] } }
struct S { mut a: [int; 3] }
func drop_it() -> int { G.s = S { a: [7, 7, 7] }
 return 3 }
func main() -> int { let k: S = G.s
 G.s.a = [drop_it(), 0, 0]
 return G.s.a[0] }"
3)

managed_reject(reject_len
"struct S { a: [int; 3] }
func main() -> int { let s: S = S { a: [1, 2] }
 return 0 }"
"length mismatch")

managed_reject(reject_type
"struct S { a: [int; 3] }
func main() -> int { let x: [i64; 3] = [1i64, 2i64, 3i64]
 let s: S = S { a: x }
 return 0 }"
"Expected \\[i32; 3\\], got \\[i64; 3\\]")

managed_reject(reject_elem
"struct S { a: [string; 3] }
func main() -> int { return 0 }"
"needs numeric or bool elements")

managed_reject(reject_immutable
"struct S { let a: [int; 3] }
func main() -> int { let s: S = S { a: [1, 2, 3] }
 s.a[0] = 2
 return 0 }"
"immutable field 'a'")

managed_trap(trap_field_oob
"struct S { mut a: [int; 4] }
func at(s: S, i: int) -> int { return s.a[i] }
func main() -> int { return at(S { a: [1, 2, 3, 4] }, 4) }"
"slice index out of bounds")

managed_trap(trap_field_neg
"struct S { mut a: [int; 4] }
func put(s: S, i: int) -> void { s.a[i] = 7 }
func main() -> int { put(S { a: [1, 2, 3, 4] }, 0 - 1)
 return 0 }"
"slice index out of bounds")

managed_trap(trap_stack_oob
"func at(i: int) -> int { let a: [int; 4] = [1, 2, 3, 4]
 return a[i] }
func main() -> int { return at(4) }"
"slice index out of bounds")

managed_trap(trap_stack_neg
"func put(i: int) -> int { mut a: [i8; 4] = [1i8, 2i8, 3i8, 4i8]
 a[i] = 3i8
 return a[0] as int }
func main() -> int { return put(0 - 1) }"
"slice index out of bounds")

managed_trap(trap_const_oob
"func main() -> int { let a: [int; 4] = [1, 2, 3, 4]
 return a[4] }"
"slice index out of bounds")

managed_trap(trap_slice_oob
"struct S { mut a: [int; 4] }
func n(i: int) -> int { let s: S = S { a: [1, 2, 3, 4] }
 let v = s.a[1..i]
 return v[0] }
func main() -> int { return n(5) }"
"slice")

managed_reject_legacy(legacy_arr
"struct S { mut a: [int; 4] }
func main() -> int { let s: S = new S()
 return s.a[0] }"
"legacy")

managed_case(slice_stackarg
"func sum(v: [int]) -> int { mut n: int = 0
 for x in v { n += x }
 return n }
func main() -> int { let a: [int; 4] = [1, 2, 3, 4]
 return sum(a[1..4]) }"
9)

managed_case(slice_heapref
"func sum(v: &[int]) -> int { mut n: int = 0
 for x in v { n += x }
 return n }
func main() -> int { let a: Array<int> = [1, 2, 3, 4]
 let v = a[1..4]
 return sum(&v) }"
9)

managed_case(slice_heapref2
"func sum(v: &[int]) -> int { mut n: int = 0
 for x in v { n += x }
 return n }
func main() -> int { let a: Array<int> = [1, 2, 3, 4]
 return sum(&a[1..4]) }"
9)

managed_case(slice_refplain
"func sum(v: [int]) -> int { mut n: int = 0
 for x in v { n += x }
 return n }
func main() -> int { let a: Array<int> = [1, 2, 3, 4]
 let v = a[1..4]
 return sum(&v) }"
9)

managed_reject(slice_refall
"func sum(v: &[int]) -> int { mut n: int = 0
 for x in v { n += x }
 return n }
func main() -> int { let a: Array<int> = [1, 2, 3, 4]
 return sum(&a) }"
"Argument 1 type mismatch")

managed_case(slice_refmut
"func put(v: [int]) -> void { v[0] = 5 }
func main() -> int { mut a: [int; 4] = [1, 2, 3, 4]
 let v = a[1..4]
 put(&v)
 mut n: int = 0
 for x in v { n += x }
 return n }"
12)

managed_case(slice_iter_replace
"struct S { mut a: [int; 4] }
func main() -> int { mut s: S = S { a: [1, 2, 3, 4] }
 mut n: int = 0
 for x in s.a { s = S { a: [90, 90, 90, 90] }
  n += x * 2 }
 return n }"
20)

managed_case(slice_stress
"struct S { mut a: [int; 4]
 mut t: string }
func sum(v: [int]) -> int { mut n: int = 0
 for x in v { n += x }
 return n }
func main() -> int { mut i: int = 0
 mut bad: int = 0
 while i < 3000 { mut s: S = S { a: [1, 2, 3, 4], t: \"x\" + \"y\" }
  let v = s.a[1..4]
  s = S { a: [9, 9, 9, 9], t: \"p\" + \"q\" }
  let w: S = S { a: [7, 7, 7, 7], t: \"r\" + \"s\" }
  if sum(v) + sum(v[0..1]) + w.a[0] != 18 { bad += 1 }
  i += 1 }
 return 10 + bad }"
10)

managed_case(slice_alias
"struct S { mut a: [int; 4] }
func main() -> int { mut s: S = S { a: [1, 2, 3, 4] }
 mut v: [int] = s.a[1..4]
 let w = v[1..3]
 s.a[2] = 6
 v = s.a[0..2]
 s = S { a: [9, 9, 9, 9] }
 return w[0] + v[1] }"
8)

managed_case(slice_temp
"struct S { mut a: [int; 4] }
func mk() -> S { return S { a: [1, 2, 3, 4] } }
func sum(v: [int]) -> int { return v[0] + v[1] }
func main() -> int { let v = mk().a[1..3]
 if sum(mk().a[0..2]) != 3 { return 1 }
 return v[0] + v[1] }"
5)

managed_case(slice_mut
"struct S { mut a: [int; 4] }
func put(v: [int]) -> void { v[0] = 9 }
func main() -> int { let s: S = S { a: [1, 2, 3, 4] }
 put(s.a[1..4])
 return s.a[1] + s.a[2] + s.a[2] }"
15)

managed_reject(slice_ret
"struct S { mut a: [int; 4] }
func f() -> [int] { let s: S = new S()
 return s.a[0..2] }
func main() -> int { return 0 }"
"Cannot return borrowed slice")

managed_case(direct_field_idx
"struct S { mut a: [int; 4] }
func main() -> int { let s: S = S { a: [1, 2, 3, 4] }
 let v = s.a[1..4]
 return v[0] + v[1] }"
5)

managed_case(direct_iter
"struct S { mut a: [int; 4] }
func main() -> int { let s: S = S { a: [1, 2, 3, 4] }
 mut n: int = 0
 for x in s.a { mut k: int = x
  n += k }
 return n }"
10)

managed_case(direct_lit_loop
"struct S { mut a: [int; 4] }
func main() -> int { mut i: int = 0
 mut s: S = S { a: [1, 2, 3, 4] }
 while i < 3 { s = S { a: [9, 9, 9, 9] }
  i += 1 }
 return s.a[0] }"
9)

managed_case(direct_loop_alloca_rec
"func f(n: int) -> int { mut i: int = 0
 mut t: int = 0
 while i < 2 { mut a: [i64; 3] = [1i64, 2i64, 3i64]
  a[i] = (n as i64) * 10i64
  if n > 0 { t += f(n - 1) }
  t += a[i] as int
  i += 1 }
 return t }
func main() -> int { if f(2) != 80 { return 1 }
 return 42 }"
42)
