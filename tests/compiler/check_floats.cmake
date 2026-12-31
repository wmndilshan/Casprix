# Floating-point values: single precision, conversions, storage and ordering.
# The direct backend rejects floating point.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(f32_storage
"class C { static mut s: f32 = 0.5f32
 mut h: f32 }
mut m: f32 = 0.25f32
func main() -> int { let c: C = new C()
 c.h = 0.75f32
 mut xs: Array<f32> = [1.5f32, 2.5f32]
 xs[0] = 4.5f32
 mut n: int = 0
 if C.s == 0.5f32 { n += 1 }
 if m == 0.25f32 { n += 2 }
 if c.h == 0.75f32 { n += 4 }
 if xs[0] == 4.5f32 { n += 8 }
 if xs[1] == 2.5f32 { n += 16 }
 return n }"
31 LEGACY NO_DIRECT)

# 2^24 + 1 has no single-precision value; the legacy backend adds in double.
managed_case(f32_rounds
"func add(a: f32, b: f32) -> f32 { return a + b }
func main() -> int { let big: f32 = 16777216.0f32
 mut n: int = 0
 if add(big, 1.0f32) == big { n += 1 }
 if add(big, 2.0f32) != big { n += 2 }
 return n }"
3 NO_DIRECT)

managed_case(f32_widens
"func half(a: f32) -> f64 { return a }
func main() -> int { if half(0.5f32) * 3.0 == 1.5 { return 7 }
 return 0 }"
7 LEGACY NO_DIRECT)

managed_case(negative_order
"func neg(a: f64) -> f64 { return 0.0 - a }
func main() -> int { mut n: int = 0
 if neg(2.0) < neg(1.0) { n += 1 }
 if neg(1.0) > neg(2.0) { n += 2 }
 if neg(2.0) >= neg(1.0) { n += 4 }
 if neg(1.0) <= neg(2.0) { n += 8 }
 if neg(1.0) < 1.0 { n += 16 }
 return n }"
19 LEGACY NO_DIRECT)

managed_case(zero_and_nan
"func id(a: f64) -> f64 { return a }
func main() -> int { mut n: int = 0
 let minus: f64 = id(0.0) * id(0.0 - 1.0)
 if minus == 0.0 { n += 1 }
 let nan: f64 = id(0.0) / id(0.0)
 if nan == nan { n += 2 }
 if nan != nan { n += 4 }
 if nan < 1.0 { n += 8 }
 if nan >= 1.0 { n += 16 }
 return n }"
5 LEGACY NO_DIRECT)

managed_case(mixed_operands
"func mul(a: int, b: f64) -> f64 { return a * b }
func widen(a: int) -> f64 { return a }
class P { public mut v: f64
 func set(v: f64) -> void { this.v = v } }
func main() -> int { mut n: int = 0
 mut t: f64 = 0.0
 for i in 0..4 { t += i }
 if t == 6.0 { n += 1 }
 if mul(3, 1.5) == 4.5 { n += 2 }
 if widen(7) == 7 { n += 4 }
 let p: P = new P()
 p.set(2)
 if p.v / 4 == 0.5 { n += 8 }
 let f: f32 = 0.5f32
 if f * 3 == 1.5f32 { n += 16 }
 if 1 < p.v { n += 32 }
 let u: u64 = 18446744073709551615u64
 let d: f64 = u
 if d > 18446744073709549568.0 { n += 64 }
 return n }"
127 NO_DIRECT)

managed_print(wide_floats
"func main() -> int { mut a: f64 = 1000000000000.0
 print(a * a)
 for i in 0..10 { a = a * a }
 print(a)
 print(0.0 - a)
 return 0 }"
"999999999999999983222784.000000\ninf\n-inf\n" NO_DIRECT)
