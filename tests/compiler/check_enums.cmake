# Enum values are plain integers. They share a source-level type category with
# objects, and must never be retained, released or passed around as pointers.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(enum_locals_and_calls
"enum Col { Red, Blue, Green }
func id(c: Col) -> Col { return c }
func main() -> int { mut c: Col = Col.Green
 let d: Col = id(c)
 c = Col.Red
 if (c == Col.Red && d == Col.Green) { return 7 }
 return 0 }"
7 LEGACY)

managed_case(enum_fields
"enum Col { Red, Blue, Green }
class Box { c: Col
 v: int
 func Box(c: Col, v: int) { this.c = c
 this.v = v }
 func col() -> Col { return this.c } }
func main() -> int { let b: Box = new Box(Col.Blue, 4)
 b.c = Col.Green
 if (b.col() == Col.Green) { return b.v }
 return 0 }"
4 LEGACY)

managed_case(enum_array_elements
"enum Col { Red, Blue, Green }
func main() -> int { mut a: Array<Col> = [Col.Red, Col.Green, Col.Blue]
 a[0] = Col.Green
 let y: Col = a[2]
 if (y == Col.Blue) { return 12 }
 return 0 }"
12 LEGACY)

managed_case(enum_array_iteration
"enum Col { Red, Blue, Green }
func main() -> int { mut a: Array<Col> = [Col.Red, Col.Green, Col.Blue]
 mut n: int = 0
 for x in a { if (x == Col.Green) { n = n + 1 } }
 return n }"
1 LEGACY)

managed_case(enum_captured
"enum Col { Red, Blue, Green }
func main() -> int { let c: Col = Col.Green
 let f: lambda(int) -> int = |x: int| -> int { if (c == Col.Green) { return x }
  return 0 }
 return f(5) }"
5 LEGACY)

managed_case(enum_closure_parameter
"enum Col { Red, Blue, Green }
func main() -> int {
 let f: lambda(Col) -> int = |x: Col| -> int { if (x == Col.Green) { return 5 }
  return 0 }
 let c: Col = Col.Green
 return f(c) }"
5 LEGACY)

managed_case(enum_function_value
"enum Col { Red, Blue, Green }
func tst(c: Col) -> int { if (c == Col.Blue) { return 9 }
 return 1 }
func main() -> int { let f: lambda(Col) -> int = tst
 return f(Col.Blue) }"
9 LEGACY)

managed_case(enum_returned_and_matched
"enum Col { Red, Blue, Green }
func pick(n: int) -> Col { if (n > 1) { return Col.Green }
 return Col.Blue }
func main() -> int { mut c: Col = Col.Red
 for i in 0..4 { c = pick(i) }
 match c { Col.Red => { return 1 }
 Col.Green => { return 3 }
 Col.Blue => { return 2 } }
 return 0 }"
3 LEGACY)

managed_case(enum_mixed_uses
"enum Col { Red, Blue, Green }
func pass(c: Col) -> Col { return c }
func all(a: Array<Col>) -> int { mut n: int = 0
 for x in a { let k: Col = pass(x)
  if (k != Col.Red) { n = n + 1 } }
 return n }
func main() -> int { let b: Array<Col> = [Col.Red, Col.Green, Col.Blue]
 let s: [Col] = b[1..3]
 mut n: int = all(b)
 for y in s { if (y == Col.Blue) { n = n + 10 } }
 let f: lambda(Col) -> Col = pass
 if (f(s[0]) == Col.Green) { n = n + 100 }
 return n }"
112 LEGACY)

# The parser used to loop forever on an arm it could not read.
managed_reject(match_arm_syntax_error
"enum Col { Red, Blue }
func main() -> int { let c: Col = Col.Red
 match c { Col.Red => { return 1 }
 case Blue(x): return 2 }
 return 0 }"
"Expected '=>' after match pattern")

# It used to crash on parameters without a body.
managed_reject(lambda_without_body
"func main() -> int { |x: int|
 return 0 }"
"Expected '=>' or '->' after lambda parameters")
