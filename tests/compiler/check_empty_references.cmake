# A field, element or static that was never assigned holds no object: using it
# must stop the program with a message, never read memory.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_trap(null_read
"class N { v: int
 next: N }
func main() -> int { let n = new N()
 return n.next.v }"
"null")

managed_trap(null_write
"class N { v: int
 next: N }
func main() -> int { let n = new N()
 n.next.v = 4
 return 0 }"
"null")

managed_trap(null_method
"class N { v: int
 next: N
 func get() -> int { return this.v } }
func main() -> int { let n = new N()
 return n.next.get() }"
"null")

managed_trap(null_method_nofield
"class N { v: int
 next: N
 func get() -> int { return 5 } }
func main() -> int { let n = new N()
 return n.next.get() }"
"null")

managed_trap(null_virtual
"class N { v: int
 next: N
 func get() -> int { return 5 } }
class M extends N { func get() -> int { return 6 } }
func main() -> int { let n = new N()
 return n.next.get() }"
"null")

managed_trap(null_arr_index
"class N { a: Array<int> }
func main() -> int { let n = new N()
 return n.a[0] }"
"null")

managed_trap(null_arr_set
"class N { a: Array<int> }
func main() -> int { let n = new N()
 n.a[0] = 3
 return 0 }"
"null")

managed_trap(null_arr_forin
"class N { a: Array<int> }
func main() -> int { let n = new N()
 mut t: int = 0
 for x in n.a { t += x }
 return t }"
"null")

managed_trap(null_arr_slice
"class N { a: Array<int> }
func main() -> int { let n = new N()
 let s = n.a[0..1]
 return s[0] }"
"null")

managed_trap(null_closure
"class N { f: lambda(int) -> int }
func main() -> int { let n = new N()
 return n.f(3) }"
"null")

managed_case(null_strbuf
"class N { b: strbuf }
func main() -> int { let n = new N()
 n.b.append(\"x\")
 return 0 }"
0)

managed_case(null_string
"class N { s: string }
func main() -> int { let n = new N()
 print(n.s + \"x\")
 if n.s == \"\" { return 0 }
 return 1 }"
0)

managed_trap(null_fixed
"class N { next: N
 a: [int; 4] }
func main() -> int { let n = new N()
 return n.next.a[2] }"
"null")

managed_trap(null_throw
"class E { v: int }
class N { e: E }
func main() -> int { let n = new N()
 try { throw n.e } catch (e: E) { return e.v }
 return 1 }"
"null")

managed_reject(null_global
"class N { v: int }
mut g: N
func f() -> int { return g.v }
func main() -> int { return f() }"
"uninitialized")

managed_trap(null_static
"class N { v: int }
class K { static mut n: N }
func main() -> int { return K.n.v }"
"null")

managed_trap(null_param
"class N { v: int
 next: N }
func f(n: N) -> int { return n.v }
func main() -> int { let n = new N()
 return f(n.next) }"
"null")

managed_case(null_eq
"class N { v: int
 next: N }
func main() -> int { let n = new N()
 let m = new N()
 if n.next == m.next { return 1 }
 return 0 }"
1 NO_DIRECT)

managed_case(null_walk
"class N { v: int
 next: N
 func N(v: int) { this.v = v } }
func main() -> int { let a = new N(1)
 a.next = new N(2)
 a.next.next = new N(3)
 mut c: N = a
 mut t: int = 0
 for i in 0..3 { t += c.v
  c = c.next }
 return t }"
6)

managed_trap(null_inactive
"class N { v: int }
enum O { S(N), E }
class H { n: N }
func main() -> int { let h = new H()
 let o = O.S(h.n)
 return match o { S(n) => n.v, E => 2 } }"
"null")
