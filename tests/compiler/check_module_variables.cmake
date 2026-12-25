# Module-level variables: every backend must give all functions one storage
# location, initialize it before main and release it exactly once.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(global_scalars
"const N: int = 5
let m: int = N + 2
func rd() -> int { return N * 10 + m }
func main() -> int { return rd() }"
57 NO_DIRECT LEGACY)

managed_case(global_written_by_functions
"mut c: int = 1
func bump(n: int) -> int { c = c + n; return c }
func get() -> int { return c }
func main() -> int {
  bump(4)
  bump(5)
  c = c * 2
  return get()
}"
20 NO_DIRECT LEGACY)

managed_case(global_shadowed_by_parameter
"mut x: int = 7
func f(x: int) -> int { return x + 1 }
func g() -> int { let x: int = 3; return x }
func h() -> int { return x }
func main() -> int { let a: int = f(10); let b: int = g(); return a * 10 + b + h() }"
120 NO_DIRECT LEGACY)

managed_case(global_without_main
"mut x: int = 7
func h() -> int { x = x + 1; return x }
for i in 0..3 { let y: int = h(); x = x + y }
if (x != 70) { let z: int = 1 / 0 }"
0 NO_DIRECT LEGACY)

managed_case(global_managed_replacement
"mut s: string = \"ab\"
let t: string = s + \"cd\"
class Box { mut v: int; func Box(v: int) { this.v = v } }
mut b: Box = new Box(4)
func grow() -> int { s = s + \"x\"; return 1 }
func setb(n: int) { b = new Box(n) }
func getb() -> Box { return b }
func main() -> int {
  grow()
  setb(30)
  let q: Box = getb()
  setb(2)
  let r: Box = getb()
  if s == \"abx\" { grow() } if t != \"abcd\" { return 1 } if s != \"abxx\" { return 2 } return b.v + q.v + r.v
}"
34 NO_DIRECT LEGACY)

managed_case(global_moved_and_dropped
"class Box { mut v: int; func Box(v: int) { this.v = v } }
mut b: Box = new Box(4)
mut c: Box = new Box(9)
func main() -> int {
  let d: Box = move b
  drop(c)
  b = new Box(6)
  return d.v * 10 + b.v
}"
46 NO_DIRECT LEGACY)

managed_case(managed_arguments_share_ownership
"class Box { mut v: int; func Box(v: int) { this.v = v } }
mut b: Box = new Box(4)
func id(x: Box) -> Box { return x }
func set(x: Box) -> int { b = x; return b.v }
func main() -> int {
  let q: Box = id(b)
  let n: int = set(new Box(5))
  let m: int = set(q)
  set(b)
  b = b
  return q.v * 100 + n * 10 + m - 400 + b.v
}"
58 NO_DIRECT LEGACY)

managed_case(global_initialization_order
"class Box { mut v: int; mut nx: Box }
let a: Box = new Box()
let b: Box = a
a.v = 3
mut total: int = b.v + 1
while (total < 10) { let t: Box = new Box(); t.v = total; total = total + t.v; b.nx = t }
{ let inner: int = 5; total = total + inner }
func peek() -> int { return a.v + b.nx.v + total }
func main() -> int { return peek() }"
32 NO_DIRECT LEGACY)

managed_case(shadowing_in_nested_scopes
"mut x: int = 7
let k: int = 100
mut seen: int = 0
if x == 7 { let x: int = 50; seen = seen + x }
for k in 0..2 { seen = seen + k }
func f() -> int {
  let a: int = x
  let x: int = 20
  mut r: int = a + x
  if r > 0 { let x: int = 3; r = r + x; if r > 0 { let r: int = 9; } }
  while r > 1000 { let x: int = 1 }
  return r + x
}
func main() -> int { return f() + seen + x + k }"
208 NO_DIRECT LEGACY)

managed_case(global_float
"let f: f64 = 2.5

func g() -> f64 { return f * 2.0 }
func a() -> int { return 5 }
func main() -> int { if (g() == 5.0) { return a() + 3 } return 1 }"
8 NO_DIRECT LEGACY)

managed_case(global_seen_by_closure
"mut z: int = 1
let g: lambda(int) -> int = |x: int| => x + z
func main() -> int {
 z = 50
 return g(4) }"
54 NO_DIRECT LEGACY)

managed_case(global_closure
"mut k: int = 3
let add: lambda(int) -> int = |x: int| => x + k
func use(n: int) -> int { return add(n) }
func main() -> int { return use(4) }"
7 NO_DIRECT LEGACY)

# Legacy arithmetic once used integer instructions on floating-point values.
managed_case(float_arithmetic
"func ck(a: f64, b: f64) -> int {
  mut r: int = 0
  if a < b { r = r + 1 }
  if a <= b { r = r + 2 }
  if a > b { r = r + 4 }
  if a >= b { r = r + 8 }
  if a == b { r = r + 16 }
  if a != b { r = r + 32 }
  return r
}
func main() -> int {
  let a: f64 = 1.5
  let b: f64 = -a
  let c: f64 = (a + 3.0) / 1.5 - a * 2.0
  if c != 0.0 { return 1 }
  if ck(b, a) != 35 { return 2 }
  if ck(a, b) != 44 { return 3 }
  if ck(a, a) != 26 { return 4 }
  return 5
}"
5 NO_DIRECT LEGACY)
