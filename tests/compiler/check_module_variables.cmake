# Module-level variables: every backend must give all functions one storage
# location, initialize it before main and release it exactly once.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(global_scalars
"const N: int = 5
let m: int = N + 2
func rd() -> int { return N * 10 + m }
func main() -> int { return rd() }"
57 LEGACY)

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
20 LEGACY)

managed_case(global_shadowed_by_parameter
"mut x: int = 7
func f(x: int) -> int { return x + 1 }
func g() -> int { let x: int = 3; return x }
func h() -> int { return x }
func main() -> int { let a: int = f(10); let b: int = g(); return a * 10 + b + h() }"
120 LEGACY)

managed_case(global_without_main
"mut x: int = 7
func h() -> int { x = x + 1; return x }
for i in 0..3 { let y: int = h(); x = x + y }
if (x != 70) { let z: int = 1 / 0 }"
0 LEGACY)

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
34 LEGACY)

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
46 LEGACY)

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
58 LEGACY)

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
32 LEGACY)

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
208 LEGACY)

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
54 LEGACY)

managed_case(global_closure
"mut k: int = 3
let add: lambda(int) -> int = |x: int| => x + k
func use(n: int) -> int { return add(n) }
func main() -> int { return use(4) }"
7 LEGACY)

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

managed_case(module_variables_bool_and_enum
"enum Col { Red, Blue }
mut b: bool = false
mut c: Col = Col.Blue
mut n1: int = 0 - 5
mut n2: int = 9
func flip() { b = !b
 n1 = n1 * 2 }
func main() -> int {
 flip()
 flip()
 flip()
 mut r: int = 0
 if (b) { r = r + 1 }
 if (c == Col.Blue) { r = r + 2 }
 if (n1 == 0 - 40) { r = r + 4 }
 if (n2 == 9) { r = r + 8 }
 return r
}"
15 LEGACY)

managed_case(module_variables_managed_cycle
"class Node { v: int
 next: Node
 func Node(v: int) { this.v = v } }
mut head: Node = new Node(1)
func link(n: Node) { head.next = n }
func keep(n: Node) { head = n }
func main() -> int {
 let t: Node = new Node(20)
 t.next = head
 link(t)
 keep(t)
 head.next.v = 22
 return head.v + head.next.v
}"
42 LEGACY)

managed_case(module_variables_closure_and_string
"class Acc { t: int
 func Acc(t: int) { this.t = t }
 func add(n: int) -> int { this.t = this.t + n
 return this.t } }
mut acc: Acc = new Acc(1)
mut f: lambda(int) -> int = |x: int| => x + 1
mut s: string = \"ab\"
func use(n: int) -> int { let g: lambda(int) -> int = f
 return g(n) }
func main() -> int {
 let k: Acc = acc
 f = |x: int| => x + k.t
 acc = new Acc(100)
 s = s + \"c\"
 if (s != \"abc\") { return 1 }
 return use(5) + k.add(1) + acc.add(2)
}"
110)

managed_case(module_variables_arrays
"class Box { v: int
 func Box(v: int) { this.v = v } }
mut nums: Array<int> = [1, 2, 3, 4]
mut boxes: Array<Box> = [new Box(5), new Box(6)]
func bump(i: int) -> int { nums[i] = nums[i] + 10
 return nums[i] }
func swap() { boxes[0] = new Box(boxes[1].v + 1) }
func main() -> int {
 let a: int = bump(2)
 swap()
 nums = [a, 4, boxes[0].v]
 let s: [int] = nums[1..3]
 mut t: int = 0
 for b in boxes { t = t + b.v }
 return nums[0] + s[0] + s[1] + t
}"
37)

managed_case(module_variables_recursion
"mut g: int = 1
func rec(n: int) -> int { if (n == 0) { return g } g = g + n
 let r: int = rec(n - 1)
 return r + g }
func main() -> int { return rec(4) % 200 }"
55 LEGACY)
