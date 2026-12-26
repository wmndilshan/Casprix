# Branches, matches and loops whose continuation cannot be reached, with and
# without managed values. Expected results are worked out by hand.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

set(NODE "class Node { mut v: int
 mut next: Node }
func make(v: int) -> Node { let n: Node = new Node()
 n.v = v
 return n }
")

managed_case(both_branches_return
"func fact(n: int) -> int { if n <= 1 { return 1 } else { return n * fact(n - 1) } }
func main() -> int { return fact(5) }"
120 LEGACY)

managed_case(one_branch_returns
"func f(x: int) -> int { if (x > 3) { return 10 }
 return x }
func main() -> int { return f(4) + f(3) }"
13 LEGACY)

managed_case(else_if_chain_returns
"func f(x: int) -> int { if (x < 0) { return 1 } else if (x == 0) { return 2 } else if (x < 10) { return 3 } else { return 4 } }
func main() -> int { return f(0 - 5) * 27 + f(0) * 9 + f(5) * 3 + f(50) }"
58 LEGACY)

managed_case(nested_branches_return
"func f(a: bool, b: bool) -> int {
 if (a) { if (b) { return 1 } else { return 2 } } else { if (b) { return 3 } else { return 4 } } }
func main() -> int { return f(true, true) * 27 + f(true, false) * 9 + f(false, true) * 3 + f(false, false) }"
58 LEGACY)

managed_case(code_after_returning_branches
"func f(x: int) -> int { if (x > 1) { return 7 } else { return 8 }
 return 9 }
func main() -> int { return f(2) * 10 + f(0) }"
78 LEGACY)

managed_case(match_every_arm_returns
"enum Col { Red, Blue, Green }
func f(c: Col) -> int { match c { Col.Red => { return 1 }
 Col.Blue => { return 2 }
 Col.Green => { return 3 } } }
func g(x: int) -> int { match x { 0..5 => { return 4 }
 5..=9 => { return 5 }
 _ => { return 6 } } }
func h(b: bool) -> int { match b { false => { return 7 }
 true => { return 8 } } }
func main() -> int { return f(Col.Red) + f(Col.Blue) * 2 + f(Col.Green) * 3 + g(4) + g(9) * 2 + g(10) * 3 + h(true) + h(false) }"
61)

managed_case(match_some_arms_continue
"func f(x: int) -> int { mut r: int = 100
 match x { 1 => { return 5 }
 2 => { r = 20 }
 _ => { r = r + 1 } }
 return r }
func main() -> int { return f(1) + f(2) + f(3) }"
126)

managed_case(match_without_a_matching_arm
"func main() -> int { mut r: int = 9
 match r { 1 => { r = 1 }
 2 => { return 2 } }
 return r }"
9)

managed_case(loop_body_always_leaves
"func first(xs: Array<int>) -> int { for x in xs { return x }
 return 0 }
func upto(n: int) -> int { for i in 0..n { if (i == 2) { return i } else { continue } }
 return 50 }
func once(n: int) -> int { mut t: int = 0
 for i in 0..n { t = t + 1
 break }
 while (t < 9) { t = t + 4
 if (t > 6) { break } else { continue } }
 return t }
func main() -> int { return first([7, 8]) + upto(9) * 10 + upto(1) + once(3) }"
86)

managed_case(managed_values_on_returning_paths
"${NODE}func pick(a: Node, b: Node, left: bool) -> Node { let extra: Node = make(9)
 if (left) { extra.next = a
 return a } else { b.next = extra
 return b } }
func main() -> int { let a: Node = make(3)
 let b: Node = make(4)
 let p: Node = pick(a, b, true)
 let q: Node = pick(a, b, false)
 return p.v * 10 + q.v + q.next.v }"
43)

managed_case(borrowed_values_on_returning_paths
"${NODE}func f(n: &Node, up: bool) -> int { let t: Node = make(n.v)
 t.next = t
 if (up) { return t.v + 1 } else { return n.v - 1 } }
func main() -> int { let n: Node = make(20)
 return f(&n, true) + f(&n, false) + n.v }"
60)

managed_case(move_and_drop_on_returning_paths
"${NODE}func eat(n: Node) -> int { return n.v }
func f(way: int) -> int { let n: Node = make(way + 1)
 if (way == 0) { return eat(move n) } else if (way == 1) { drop(n)
 return 30 } else { return n.v } }
func main() -> int { return f(0) + f(1) + f(2) }"
34)

managed_case(managed_loop_exits
"${NODE}func find(xs: Array<Node>, v: int) -> Node { for x in xs { let seen: Node = make(x.v)
 seen.next = x
 if (x.v == v) { return x } else { continue } }
 return make(99) }
func main() -> int { let xs: Array<Node> = [make(1), make(2), make(3)]
 return find(xs, 2).v + find(xs, 7).v }"
101)

managed_case(managed_match_arms
"${NODE}func f(x: int, n: Node) -> Node { let t: Node = make(x)
 match x { 1 => { return t }
 2 => { return n }
 _ => { t.next = n
 return t.next } } }
func main() -> int { let n: Node = make(40)
 return f(1, n).v + f(2, n).v + f(3, n).v }"
81)

managed_case(lambda_and_method_branches
"class A { mut v: int
 func g(x: int) -> int { if (x > this.v) { return 1 } else { return 2 } } }
func main() -> int { let a: A = new A()
 a.v = 5
 let f = |x: int| -> int { if (x > 1) { return 10 } else { return 20 } }
 return a.g(9) + a.g(1) + f(2) + f(0) }"
33)

# These used to return 0 without a word.
# The variables of a loop change together, each from the old value of another.
managed_case(loop_swaps_variables
"func main() -> int { mut a: int = 1
 mut b: int = 2
 for i in 0..3 { let t: int = a
  a = b
  b = t }
 return a * 10 + b }"
21 LEGACY)

managed_case(loop_rotates_objects
"class Box { mut v: int }
func box(v: int) -> Box { let b: Box = new Box()
 b.v = v
 return b }
func main() -> int { mut a: Box = box(1)
 mut b: Box = box(2)
 mut c: Box = box(3)
 for i in 0..4 { let t: Box = a
  a = b
  b = c
  c = t
  if i == 9 { c = box(i) } }
 return a.v * 100 + b.v * 10 + c.v - 200 }"
31 LEGACY)

managed_case(loop_swaps_in_one_branch
"func main() -> int { mut a: int = 1
 mut b: int = 2
 mut n: int = 0
 while n < 5 { if n % 2 == 0 { let t: int = a
   a = b
   b = t } else { a = a + 1 }
  n = n + 1 }
 return a * 10 + b }"
32 LEGACY)

managed_case(loop_keeps_previous_values
"func main() -> int { mut a: int = 0
 mut b: int = 1
 for i in 0..10 { let next: int = a + b
  a = b
  b = next }
 return a }"
55 LEGACY)

managed_reject(match_may_fall_through
"func f(x: int) -> int { match x { 1 => { return 5 } } }
func main() -> int { return f(2) }"
"Function 'f' may complete without returning")

managed_reject(method_may_fall_through
"class A { mut v: int
 func g(x: int) -> int { if (x > 1) { return 1 } } }
func main() -> int { return 0 }"
"Function 'g' may complete without returning")

managed_reject(lambda_may_fall_through
"func main() -> int { let f = |x: int| -> int { if (x > 1) { return 1 } }
 return f(3) }"
"Function 'lambda' may complete without returning")

# The MIR backends used to leave out try and throw, and everything inside.
managed_reject_lowering(throw_is_not_dropped
"class E { mut v: int }
func f(x: int) -> int { if (x > 1) { throw new E() }
 return 7 }
func main() -> int { return f(5) }"
"try and throw are not supported by the MIR backends")

managed_reject_lowering(try_is_not_dropped
"class E { mut v: int }
func main() -> int { mut r: int = 0
 try { r = 5 } catch (e: E) { r = 40 }
 return r }"
"try and throw are not supported by the MIR backends")

message("control flow regression passed")
