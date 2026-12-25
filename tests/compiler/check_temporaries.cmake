# Temporaries as places and receivers: writing to, reading from, slicing or
# calling a value that no variable owns must evaluate it once and release it
# once. Programs with a module variable need NO_DIRECT.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(write_element_of_temporary
"class Box { mut v: int; mut n: Box
 func Box(v: int) { this.v = v }
 func get() -> int { return this.v }
 func next() -> Box { return this.n } }
mut calls: int = 0
mut g: Box = new Box(3)
func mk(v: int) -> Box { calls = calls + 1
 return new Box(v) }
func chain(v: int) -> Box { let b: Box = new Box(v)
 b.n = new Box(v + 1)
 return b }
func arr() -> Array { calls = calls + 1
 return [1, 2, 3] }
func objs() -> Array<Box> { let r: Array<Box> = [new Box(1), new Box(2)]
 return r }
func swap() -> int { g = new Box(9)
 return 0 }
func main() -> int { arr()[0] = 7
 return calls }"
1 NO_DIRECT LEGACY)

managed_case(write_managed_element_of_temporary
"class Box { mut v: int; mut n: Box
 func Box(v: int) { this.v = v }
 func get() -> int { return this.v }
 func next() -> Box { return this.n } }
mut calls: int = 0
mut g: Box = new Box(3)
func mk(v: int) -> Box { calls = calls + 1
 return new Box(v) }
func chain(v: int) -> Box { let b: Box = new Box(v)
 b.n = new Box(v + 1)
 return b }
func arr() -> Array { calls = calls + 1
 return [1, 2, 3] }
func objs() -> Array<Box> { let r: Array<Box> = [new Box(1), new Box(2)]
 return r }
func swap() -> int { g = new Box(9)
 return 0 }
func main() -> int { objs()[1] = new Box(5)
 objs()[0] = g
 return g.v }"
3 NO_DIRECT LEGACY)

managed_case(write_field_of_temporary
"class Box { mut v: int; mut n: Box
 func Box(v: int) { this.v = v }
 func get() -> int { return this.v }
 func next() -> Box { return this.n } }
mut calls: int = 0
mut g: Box = new Box(3)
func mk(v: int) -> Box { calls = calls + 1
 return new Box(v) }
func chain(v: int) -> Box { let b: Box = new Box(v)
 b.n = new Box(v + 1)
 return b }
func arr() -> Array { calls = calls + 1
 return [1, 2, 3] }
func objs() -> Array<Box> { let r: Array<Box> = [new Box(1), new Box(2)]
 return r }
func swap() -> int { g = new Box(9)
 return 0 }
func main() -> int { mk(1).v = 7
 mk(2).n = new Box(4)
 mk(3).n = g
 chain(1).n.n = g
 chain(1).next().n = new Box(2)
 return g.v + calls }"
6 NO_DIRECT LEGACY)

managed_case(compound_assignment_evaluates_once
"class Box { mut v: int; mut n: Box
 func Box(v: int) { this.v = v }
 func get() -> int { return this.v }
 func next() -> Box { return this.n } }
mut calls: int = 0
mut g: Box = new Box(3)
func mk(v: int) -> Box { calls = calls + 1
 return new Box(v) }
func chain(v: int) -> Box { let b: Box = new Box(v)
 b.n = new Box(v + 1)
 return b }
func arr() -> Array { calls = calls + 1
 return [1, 2, 3] }
func objs() -> Array<Box> { let r: Array<Box> = [new Box(1), new Box(2)]
 return r }
func swap() -> int { g = new Box(9)
 return 0 }
func main() -> int { arr()[1] += 5
 mk(1).v += 2
 mut a: Array<int> = [1, 2, 3]
 a[mk(1).v] += 10
 return calls * 10 + a[1] - 12 }"
30 NO_DIRECT)

managed_case(read_through_temporary
"class Box { mut v: int; mut n: Box
 func Box(v: int) { this.v = v }
 func get() -> int { return this.v }
 func next() -> Box { return this.n } }
mut calls: int = 0
mut g: Box = new Box(3)
func mk(v: int) -> Box { calls = calls + 1
 return new Box(v) }
func chain(v: int) -> Box { let b: Box = new Box(v)
 b.n = new Box(v + 1)
 return b }
func arr() -> Array { calls = calls + 1
 return [1, 2, 3] }
func objs() -> Array<Box> { let r: Array<Box> = [new Box(1), new Box(2)]
 return r }
func swap() -> int { g = new Box(9)
 return 0 }
func main() -> int { return mk(4).get() + chain(1).next().get() + chain(5).n.v + objs()[1].v + objs()[0].get() + arr()[2] + new Box(6).get() }"
24 NO_DIRECT LEGACY)

managed_case(place_evaluation_replaces_value
"class Box { mut v: int; mut n: Box
 func Box(v: int) { this.v = v }
 func get() -> int { return this.v }
 func next() -> Box { return this.n } }
mut calls: int = 0
mut g: Box = new Box(3)
func mk(v: int) -> Box { calls = calls + 1
 return new Box(v) }
func chain(v: int) -> Box { let b: Box = new Box(v)
 b.n = new Box(v + 1)
 return b }
func arr() -> Array { calls = calls + 1
 return [1, 2, 3] }
func objs() -> Array<Box> { let r: Array<Box> = [new Box(1), new Box(2)]
 return r }
func swap() -> int { g = new Box(9)
 return 0 }
func main() -> int { let b: Box = new Box(0)
 mut xs: Array<Box> = [new Box(1), new Box(2)]
 xs[swap()] = g
 let q: Box = xs[0]
 return q.v }"
3 NO_DIRECT LEGACY)

managed_case(owner_evaluation_replaces_value
"class Box { mut v: int; mut n: Box
 func Box(v: int) { this.v = v }
 func get() -> int { return this.v }
 func next() -> Box { return this.n } }
mut calls: int = 0
mut g: Box = new Box(3)
func mk(v: int) -> Box { calls = calls + 1
 return new Box(v) }
func chain(v: int) -> Box { let b: Box = new Box(v)
 b.n = new Box(v + 1)
 return b }
func arr() -> Array { calls = calls + 1
 return [1, 2, 3] }
func objs() -> Array<Box> { let r: Array<Box> = [new Box(1), new Box(2)]
 return r }
func swap() -> int { g = new Box(9)
 return 0 }
func pick(b: Box) -> Box { swap()
 return b }
func main() -> int { pick(g).n = g
 mk(swap()).n = g.n
 return g.v }"
9 NO_DIRECT LEGACY)

managed_case(temporary_strbuf
"func sb(s: string) -> strbuf { return strbuf_from(s) }
func main() -> int {
 let n: i64 = sb(\"abc\").len() + strbuf_from(\"x\" + \"yz\").len()
 let s: string = sb(\"a\" + \"b\").to_string() + \"c\"
 sb(\"q\").append(\"zz\" + s)
 if n != 6i64 { return 1 }
 if s != \"abc\" { return 2 }
 return 5 }"
5)

managed_case(temporary_closure
"class Box { mut v: int; func Box(v: int) { this.v = v } }
func mk(k: int) -> lambda(int) -> int { let b: Box = new Box(k)
 return |x: int| => x + b.v }
func main() -> int {
 let n: int = 2
 return mk(3)(4) + (|x: int| => x * n)(5) + mk(new Box(1).v)(1) }"
19)

managed_case(slice_of_temporary
"func arr() -> Array<int> { return [1, 2, 3] }
func sum(s: [int]) -> int { return s[0] + s[1] }
func main() -> int { arr()[0..2][1] = 4
 return arr()[1..3][0] }"
2 LEGACY)

managed_case(slice_keeps_array_alive
"class Box { mut v: int }
class H { mut a: Array<int>
 func rep(s: [int]) -> int { this.a = [50, 60]
  return s[0] + s[1] } }
func arr() -> Array<int> { return [1, 2, 3, 4] }
func bs() -> Array<Box> { let b: Box = new Box()
 b.v = 7
 return [b, b] }
func sum(s: [int]) -> int { mut t: int = 0
 for x in s { t = t + x }
 return t }
func main() -> int { let h: H = new H()
 h.a = [1, 2, 3]
 mut t: int = h.rep(h.a[1..3])
 for x in h.a[0..2] { h.a = [x]
  t = t + x }
 for x in arr()[1..3] { t = t + x }
 let q: Box = bs()[0..2][1..2][0]
 t = t + q.v + sum(arr()[0..2]) + arr()[1..4][1..3][1]
 return t }"
134)

managed_case(slice_of_field_survives_replacement
"class H { mut a: Array<int> }
func main() -> int { let h: H = new H()
 h.a = [1,2,3]
 let s = h.a[0..2]
 h.a = [9,9,9]
 return s[1] }"
2 LEGACY)

managed_case(slice_variable_of_temporary
"func arr() -> Array<int> { return [1, 2, 3] }
func main() -> int { let s = arr()[0..2]
 return s[1] }"
2 LEGACY)

managed_case(slice_variable_reassigned
"class H { mut a: Array<int> }
func mk(n: int) -> Array<int> { return [n, n + 1, n + 2] }
func main() -> int {
  let h: H = new H()
  h.a = mk(1)
  mut s: [int] = h.a[0..3]
  mut t: int = 0
  for i in 0..3 {
    let u = s[0..2]
    s = mk(i * 10)[1..3]
    h.a = mk(50)
    t = t + u[1] + s[0]
  }
  s = h.a[1..2]
  h.a = mk(0)
  return t + s[0]
}"
100)

# An index into a slice expression used to skip the bounds check.
managed_trap(trap_index_past_slice_expression
"func main() -> int { let a = [1,2,3]
 let k: int = a[0..2][2]
 return k }"
"slice index out of bounds")

managed_reject_lowering(neg_module_slice
"let a: Array<int> = [1, 2, 3]
let s = a[0..2]
func main() -> int { return s[1] }"
"module-level slice variable 's' is not supported")
