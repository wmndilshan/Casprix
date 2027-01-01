# Numeric conversions with `as`. cast_matrix.py compares every pair of types.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(prec
"func main() -> int { let a: i64 = 300i64
 mut n: int = 0
 if a as u8 + 1u8 == 45u8 { n += 1 }
 if -1 as u8 == 255u8 { n += 4 }
 if 2 * 300 as u8 as int == 88 { n += 8 }
 return n }"
13)

managed_case(index
"func main() -> int { let a: Array<int> = [1, 2, 3]
 let i: i64 = 2i64
 let k: u8 = 1u8
 mut n: int = a[i as int] + a[k as int]
 for j in 0..k as int { n += 1 }
 return n }"
6)

managed_case(shift
"func f(x: i64) -> int { return (x >> 32) as int }
func main() -> int { return f(21474836480i64) }"
5)

managed_case(global
"let G: u8 = 300 as u8
class C { static let k: u8 = 300 as u8 }
func main() -> int { if C.k == G { return G as int }
 return 0 }"
44)

managed_reject(reject_string
"func main() -> int { return \"1\" as int }"
"Cannot convert string")

managed_reject(reject_bool
"func main() -> int { return true as int }"
"Cannot convert")

managed_reject(reject_to_bool
"func main() -> int { if 1 as bool { return 1 }
 return 0 }"
"Cannot convert")

managed_reject(reject_class
"class C { }
func main() -> int { let c: C = new C()
 return c as int }"
"Cannot convert")

managed_reject(reject_ptr
"func f(p: rawptr) -> i64 { return p as i64 }
func main() -> int { return 0 }"
"Cannot convert")

managed_reject(reject_128
"func main() -> int { let x: i64 = (5 as i128) as i64
 return 0 }"
"Cannot convert")

managed_case(int_legacy
"func w(x: int) -> u8 { return x as u8 }
func s(x: u8) -> i8 { return x as i8 }
func main() -> int { let a: i64 = w(300) as i64
 return (a as int) + (s(255u8) as int) + (true_i() as int) }
func true_i() -> i64 { return 1i64 }"
44 LEGACY)

managed_reject_legacy(legacy_float
"func f(x: int) -> f64 { return x as f64 }
func main() -> int { if f(1) == 1.0 { return 0 }
 return 1 }"
"legacy native backend rejects floating-point casts")

managed_case(float_negzero
"func id(x: f64) -> f64 { return x }
func main() -> int { mut n: int = 0
 let z: f32 = id(-0.0) as f32
 if 1.0f32 / z < 0.0f32 { n += 1 }
 let c: f32 = (-0.0) as f32
 if 1.0f32 / c < 0.0f32 { n += 2 }
 return n }"
3 NO_DIRECT)

managed_case(float_f32trip
"func id(x: f64) -> f64 { return x }
func main() -> int { mut n: int = 0
 if (id(0.1) as f32) as f64 != 0.1 { n += 1 }
 if (0.1 as f32) as f64 == (id(0.1) as f32) as f64 { n += 2 }
 if id(9999999999999999999999999999999999999999999999.0) as f32 > 340000000000000000000000000000000000000.0f32 { n += 4 }
 return n }"
7 NO_DIRECT)
