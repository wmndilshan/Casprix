# How enum values are stored: small ones are numbers, the others objects.
# docs/architecture/enums.md. `allocates(n)` says how many objects the next program
# may make, counted by the runtime.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")
macro(allocates count)
    set(MANAGED_ALLOCATIONS ${count})
endmacro()

allocates(0)
managed_case(widths
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func i8_back(v: i8) -> i8 { return match Option<i8>.Some(v) { Some(x) => x, None => v } }
func i8_ok(v: i8) -> bool { let a = Result<i8, i8>.Ok(v)
 let b = Result<i8, i8>.Err(v)
 match a { Ok(x) => { if (x != v) { return false } } Err(_) => { return false } }
 match b { Ok(_) => { return false } Err(x) => { return x == v } } }
func u8_back(v: u8) -> u8 { return match Option<u8>.Some(v) { Some(x) => x, None => v } }
func u8_ok(v: u8) -> bool { let a = Result<u8, u8>.Ok(v)
 let b = Result<u8, u8>.Err(v)
 match a { Ok(x) => { if (x != v) { return false } } Err(_) => { return false } }
 match b { Ok(_) => { return false } Err(x) => { return x == v } } }
func i16_back(v: i16) -> i16 { return match Option<i16>.Some(v) { Some(x) => x, None => v } }
func i16_ok(v: i16) -> bool { let a = Result<i16, i16>.Ok(v)
 let b = Result<i16, i16>.Err(v)
 match a { Ok(x) => { if (x != v) { return false } } Err(_) => { return false } }
 match b { Ok(_) => { return false } Err(x) => { return x == v } } }
func u16_back(v: u16) -> u16 { return match Option<u16>.Some(v) { Some(x) => x, None => v } }
func u16_ok(v: u16) -> bool { let a = Result<u16, u16>.Ok(v)
 let b = Result<u16, u16>.Err(v)
 match a { Ok(x) => { if (x != v) { return false } } Err(_) => { return false } }
 match b { Ok(_) => { return false } Err(x) => { return x == v } } }
func int_back(v: int) -> int { return match Option<int>.Some(v) { Some(x) => x, None => v } }
func int_ok(v: int) -> bool { let a = Result<int, int>.Ok(v)
 let b = Result<int, int>.Err(v)
 match a { Ok(x) => { if (x != v) { return false } } Err(_) => { return false } }
 match b { Ok(_) => { return false } Err(x) => { return x == v } } }
func u32_back(v: u32) -> u32 { return match Option<u32>.Some(v) { Some(x) => x, None => v } }
func u32_ok(v: u32) -> bool { let a = Result<u32, u32>.Ok(v)
 let b = Result<u32, u32>.Err(v)
 match a { Ok(x) => { if (x != v) { return false } } Err(_) => { return false } }
 match b { Ok(_) => { return false } Err(x) => { return x == v } } }
func bool_back(v: bool) -> bool { return match Option<bool>.Some(v) { Some(x) => x, None => v } }
func bool_ok(v: bool) -> bool { let a = Result<bool, bool>.Ok(v)
 let b = Result<bool, bool>.Err(v)
 match a { Ok(x) => { if (x != v) { return false } } Err(_) => { return false } }
 match b { Ok(_) => { return false } Err(x) => { return x == v } } }
func main() -> int { mut good: int = 0
 if (i8_ok(-128i8) && i8_back(-128i8) == -128i8) { good += 1 }
 if (i8_ok(-1i8) && i8_back(-1i8) == -1i8) { good += 1 }
 if (i8_ok(0i8) && i8_back(0i8) == 0i8) { good += 1 }
 if (i8_ok(127i8) && i8_back(127i8) == 127i8) { good += 1 }
 if (u8_ok(0u8) && u8_back(0u8) == 0u8) { good += 1 }
 if (u8_ok(1u8) && u8_back(1u8) == 1u8) { good += 1 }
 if (u8_ok(128u8) && u8_back(128u8) == 128u8) { good += 1 }
 if (u8_ok(255u8) && u8_back(255u8) == 255u8) { good += 1 }
 if (i16_ok(-32768i16) && i16_back(-32768i16) == -32768i16) { good += 1 }
 if (i16_ok(-1i16) && i16_back(-1i16) == -1i16) { good += 1 }
 if (i16_ok(0i16) && i16_back(0i16) == 0i16) { good += 1 }
 if (i16_ok(32767i16) && i16_back(32767i16) == 32767i16) { good += 1 }
 if (u16_ok(0u16) && u16_back(0u16) == 0u16) { good += 1 }
 if (u16_ok(32768u16) && u16_back(32768u16) == 32768u16) { good += 1 }
 if (u16_ok(65535u16) && u16_back(65535u16) == 65535u16) { good += 1 }
 if (int_ok((-2147483647 - 1)) && int_back((-2147483647 - 1)) == (-2147483647 - 1)) { good += 1 }
 if (int_ok(-1) && int_back(-1) == -1) { good += 1 }
 if (int_ok(0) && int_back(0) == 0) { good += 1 }
 if (int_ok(2147483647) && int_back(2147483647) == 2147483647) { good += 1 }
 if (u32_ok(0u32) && u32_back(0u32) == 0u32) { good += 1 }
 if (u32_ok(2147483648u32) && u32_back(2147483648u32) == 2147483648u32) { good += 1 }
 if (u32_ok(4294967295u32) && u32_back(4294967295u32) == 4294967295u32) { good += 1 }
 if (bool_ok(true) && bool_back(true) == true) { good += 1 }
 if (bool_ok(false) && bool_back(false) == false) { good += 1 }
 return good + 18 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(5)
managed_case(wide_numbers
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func i64_ok(v: i64) -> bool { match Option<i64>.Some(v) { Some(x) => { return x == v } None => { return false } } }
func u64_ok(v: u64) -> bool { match Option<u64>.Some(v) { Some(x) => { return x == v } None => { return false } } }
func main() -> int { mut good: int = 0
 if (i64_ok((-9223372036854775807 - 1))) { good += 1 }
 if (i64_ok(-1)) { good += 1 }
 if (i64_ok(9223372036854775807)) { good += 1 }
 if (u64_ok(0u64)) { good += 1 }
 if (u64_ok(18446744073709551615u64)) { good += 1 }
 match Option<i64>.None { Some(_) => { return 1 } None => { return good + 37 } } }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(2)
managed_case(float_payloads
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func f(o: Option<f64>) -> f64 { return match o { Some(x) => x, None => 0.5 } }
func g(o: Option<f32>) -> f32 { return match o { Some(x) => x, None => 0.25f32 } }
func main() -> int { return (f(Option<f64>.Some(-1.25)) * 2.0 + f(Option<f64>.None) * 4.0) as int + (g(Option<f32>.Some(41.5f32)) + g(Option<f32>.None) * 6.0f32) as int - 1 }"
42 NO_DIRECT)
unset(MANAGED_ALLOCATIONS)

allocates(0)
managed_case(neighbours
"enum E { A(i8, int, i16), B(i8, bool, i8, bool, i8, bool, i8), D(i16, i16, i16) }
func f(e: E) -> int { return match e {
  A(a, b, c) => if_eq(a as int, -1) + if_eq(b, 5) * 2 + if_eq(c as int, -2) * 4,
  B(a, b, c, d, e2, f2, g) => if_eq(a as int, -128) + bit(b, 2) + if_eq(c as int, 127) * 4 + bit(d, 8) + if_eq(e2 as int, -1) * 16 + bit(f2, 32) + if_eq(g as int, 0) * 64,
  D(a, b, c) => if_eq(a as int, -32768) + if_eq(b as int, 0) * 2 + if_eq(c as int, 32767) * 4 } }
func bit(b: bool, n: int) -> int { if b { return n } return 0 }
func if_eq(a: int, b: int) -> int { if a == b { return 1 } return 0 }
func main() -> int {
  if f(E.A(-1i8, 5, -2i16)) != 7 { return 1 }
  if f(E.B(-128i8, true, 127i8, false, -1i8, true, 0i8)) != 1 + 2 + 4 + 16 + 32 + 64 { return 2 }
  if f(E.D(-32768i16, 0i16, 32767i16)) != 7 { return 3 }
  return 42 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(3)
managed_case(one_bit_too_many
"enum E { P(int, int), Q(int, i16, i8), R }
func f(e: E) -> int { return match e { P(a, b) => a - b, Q(a, b, c) => a + b + c, R => 100 } }
func main() -> int { mut t: int = 0
  for i in 0..3 { t += f(E.P(i, -i)) + f(E.Q(i, -1i16, 1i8)) + f(E.R) }
  return t - 267 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(0)
managed_case(nested
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
enum C { Red, Green, Blue }
func f(o: Option<Option<Option<int>>>) -> int { return match o { Some(Some(Some(-7))) => 1, Some(Some(Some(v))) => v, Some(Some(None)) => 2, Some(None) => 3, None => 4 } }
func g(r: Result<Option<C>, bool>) -> int { return match r { Ok(Some(C.Blue)) => 1, Ok(Some(c)) => 2, Ok(None) => 3, Err(true) => 4, Err(false) => 5 } }
func s(v: int) -> Option<Option<Option<int>>> { return Option<Option<Option<int>>>.Some(Option<Option<int>>.Some(Option<int>.Some(v))) }
func main() -> int {
  let a = f(s(-7)) * 10000 + f(s(9)) * 1000 + f(Option<Option<Option<int>>>.Some(Option<Option<int>>.Some(Option<int>.None))) * 100 + f(Option<Option<Option<int>>>.Some(Option<Option<int>>.None)) * 10 + f(Option<Option<Option<int>>>.None)
  let b = g(Result<Option<C>, bool>.Ok(Option<C>.Some(C.Blue))) * 10000 + g(Result<Option<C>, bool>.Ok(Option<C>.Some(C.Red))) * 1000 + g(Result<Option<C>, bool>.Ok(Option<C>.None)) * 100 + g(Result<Option<C>, bool>.Err(true)) * 10 + g(Result<Option<C>, bool>.Err(false))
  if a == 19234 && b == 12345 { return 42 }
  return 1 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(4)
managed_case(objects_and_numbers
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class P { v: int
  func P(v: int) { this.v = v } }
enum E { Ref(P), Num(int), Nothing }
func make(n: int) -> E { if n % 3 == 0 { return E.Ref(new P(n)) }
  if n % 3 == 1 { return E.Num(n) }
  return E.Nothing }
func get(e: E) -> int { return match e { Ref(p) => p.v, Num(n) => n * 10, Nothing => 1 } }
func main() -> int { mut e: E = E.Nothing
  mut t: int = 0
  for i in 0..6 { e = make(i)
    let e2 = e
    t += get(e2) }
  return t - 13 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(2)
managed_case(merged_branches
"enum E { Big(i64), Small(int), No }
func pick(n: int) -> E { mut e: E = E.No
  if n > 2 { e = E.Big(n as i64) } else { if n > 0 { e = E.Small(n) } }
  return e }
func main() -> int { mut last: E = E.No
  mut t: int = 0
  for i in 0..5 { match last { Big(v) => { t += v as int } Small(v) => { t += v * 2 } No => { t += 10 } }
    last = pick(i) }
  match last { Big(v) => { t += v as int } Small(_) => { t += 1 } No => { t += 1 } }
  return t + 9 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(3)
managed_case(places
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class H { mut o: Option<int> = Option<int>.Some(1)
  static mut s: Option<int> = Option<int>.Some(2) }
mut m: Option<int> = Option<int>.Some(3)
func v(o: Option<int>) -> int { return match o { Some(x) => x, None => 0 } }
func main() -> int { let h = new H()
  mut t: int = v(h.o) + v(H.s) + v(m)
  h.o = Option<int>.None
  H.s = Option<int>.Some(5)
  m = H.s
  t += v(h.o) + v(H.s) + v(m)
  mut a: Array<Option<int>> = [Option<int>.Some(4), Option<int>.None, m]
  a[1] = Option<int>.Some(6)
  for x in a { t += v(x) }
  let big = a[0]
  let f = |k: int| -> int { return v(big) + k }
  return t + f(1) + 6 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(0)
managed_case(question_mark
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func a(n: int) -> Result<int, string> { if n < 0 { return Result<int, string>.Err(\"neg\") }
  return Result<int, string>.Ok(n % 7) }
func b(n: int) -> Result<int, string> { return Result<int, string>.Ok(a(n)? + a(n + 1)?) }
func c(n: int) -> Option<int> { if n == 5 { return Option<int>.None } return Option<int>.Some(n) }
func d(n: int) -> Option<bool> { return Option<bool>.Some(c(n)? > 2) }
func main() -> int { mut t: int = 0
  for i in 0..10 { t += match b(i) { Ok(v) => v, Err(_) => 1000 }
    t += match d(i) { Some(true) => 100, Some(false) => 10, None => 1 } }
  return t - 620 + 42 - 62 }"
42)
unset(MANAGED_ALLOCATIONS)

managed_case(question_mark_failure
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func a(n: int) -> Result<int, string> { if n % 2 == 1 { return Result<int, string>.Err(\"o\" + \"dd\") }
  return Result<int, string>.Ok(n) }
func b(n: int) -> Result<bool, string> { let keep = \"x\" + \"y\"
  let v = a(n)?
  return Result<bool, string>.Ok(v > 1 && keep == \"xy\") }
func main() -> int { mut t: int = 0
  for i in 0..6 { t += match b(i) { Ok(true) => 10, Ok(false) => 1, Err(\"odd\") => 7, Err(_) => 100 } }
  return t }"
42)

allocates(7)
managed_case(recursion
"enum Ex { Num(int), Add(Ex, Ex), Neg(Ex) }
func make(d: int) -> Ex { if d == 0 { return Ex.Num(-3) }
  return Ex.Add(make(d - 1), make(d - 1)) }
func eval(e: Ex) -> int { return match e { Num(n) => n, Add(a, b) => eval(a) + eval(b), Neg(a) => 0 - eval(a) } }
func main() -> int { return 18 - eval(make(3)) }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(50000)
managed_case(list
"enum List { Nil, Cons(int, List) }
func main() -> int { mut l: List = List.Nil
  for i in 0..50000 { l = List.Cons(i, l) }
  mut n: int = 0
  mut go: bool = true
  while go { mut next: List = List.Nil
    match l { Nil => { go = false } Cons(v, rest) => { n += v % 2
      next = rest } }
    l = next }
  return n - 24958 }"
42)
unset(MANAGED_ALLOCATIONS)

managed_case(moves_and_throws
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class X { }
func fail(n: int) -> int { if n == 1 { throw new X() } return n }
enum E { Two(string, int), One(int) }
func f(n: int) -> int { mut e: E = E.One(3)
  try { e = E.Two(\"a\" + \"b\", fail(n)) } catch (x: X) { return match move e { One(v) => v, Two(_, _) => 0 } }
  let k = move e
  return match k { Two(s, v) => v, One(_) => 50 } }
func g(o: Option<int>) -> int { let p = move o
  return match p { Some(v) => v, None => 0 } }
func main() -> int { return f(1) + f(9) + g(Option<int>.Some(30)) }"
42)

managed_case(cycle_through_numbers
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class N { mut a: Option<N> = Option<N>.None
  mut b: Option<int> = Option<int>.Some(4)
  mut c: Result<N, int> = Result<N, int>.Err(1) }
func ring() -> int { let x = new N()
  let y = new N()
  x.a = Option<N>.Some(y)
  y.c = Result<N, int>.Ok(x)
  return match x.a { Some(n) => match n.b { Some(v) => v, None => 0 }, None => 0 } }
func main() -> int { mut t: int = 2
  for i in 0..10 { t += ring() }
  return t }"
42)

allocates(3)
managed_case(many_variants
"enum Big128 { V0(int), V1(int), V2(int), V3(int), V4(int), V5(int), V6(int), V7(int), V8(int), V9(int), V10(int), V11(int), V12(int), V13(int), V14(int), V15(int), V16(int), V17(int), V18(int), V19(int), V20(int), V21(int), V22(int), V23(int), V24(int), V25(int), V26(int), V27(int), V28(int), V29(int), V30(int), V31(int), V32(int), V33(int), V34(int), V35(int), V36(int), V37(int), V38(int), V39(int), V40(int), V41(int), V42(int), V43(int), V44(int), V45(int), V46(int), V47(int), V48(int), V49(int), V50(int), V51(int), V52(int), V53(int), V54(int), V55(int), V56(int), V57(int), V58(int), V59(int), V60(int), V61(int), V62(int), V63(int), V64(int), V65(int), V66(int), V67(int), V68(int), V69(int), V70(int), V71(int), V72(int), V73(int), V74(int), V75(int), V76(int), V77(int), V78(int), V79(int), V80(int), V81(int), V82(int), V83(int), V84(int), V85(int), V86(int), V87(int), V88(int), V89(int), V90(int), V91(int), V92(int), V93(int), V94(int), V95(int), V96(int), V97(int), V98(int), V99(int), V100(int), V101(int), V102(int), V103(int), V104(int), V105(int), V106(int), V107(int), V108(int), V109(int), V110(int), V111(int), V112(int), V113(int), V114(int), V115(int), V116(int), V117(int), V118(int), V119(int), V120(int), V121(int), V122(int), V123(int), V124(int), V125(int), V126(int), V127(int) }
func at128(b: Big128) -> int { return match b { V0(x) => x, V127(x) => x + 1, _ => 9 } }
enum Big129 { V0(int), V1(int), V2(int), V3(int), V4(int), V5(int), V6(int), V7(int), V8(int), V9(int), V10(int), V11(int), V12(int), V13(int), V14(int), V15(int), V16(int), V17(int), V18(int), V19(int), V20(int), V21(int), V22(int), V23(int), V24(int), V25(int), V26(int), V27(int), V28(int), V29(int), V30(int), V31(int), V32(int), V33(int), V34(int), V35(int), V36(int), V37(int), V38(int), V39(int), V40(int), V41(int), V42(int), V43(int), V44(int), V45(int), V46(int), V47(int), V48(int), V49(int), V50(int), V51(int), V52(int), V53(int), V54(int), V55(int), V56(int), V57(int), V58(int), V59(int), V60(int), V61(int), V62(int), V63(int), V64(int), V65(int), V66(int), V67(int), V68(int), V69(int), V70(int), V71(int), V72(int), V73(int), V74(int), V75(int), V76(int), V77(int), V78(int), V79(int), V80(int), V81(int), V82(int), V83(int), V84(int), V85(int), V86(int), V87(int), V88(int), V89(int), V90(int), V91(int), V92(int), V93(int), V94(int), V95(int), V96(int), V97(int), V98(int), V99(int), V100(int), V101(int), V102(int), V103(int), V104(int), V105(int), V106(int), V107(int), V108(int), V109(int), V110(int), V111(int), V112(int), V113(int), V114(int), V115(int), V116(int), V117(int), V118(int), V119(int), V120(int), V121(int), V122(int), V123(int), V124(int), V125(int), V126(int), V127(int), V128(int) }
func at129(b: Big129) -> int { return match b { V0(x) => x, V128(x) => x + 1, _ => 9 } }
func main() -> int { if at128(Big128.V0(-1)) != -1 || at128(Big128.V127(-5)) != -4 || at128(Big128.V126(0)) != 9 { return 1 }
 if at129(Big129.V0(-1)) != -1 || at129(Big129.V128(-5)) != -4 || at129(Big129.V126(0)) != 9 { return 2 }
 return 42 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(0)
managed_case(generic_functions
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func or<T>(o: Option<T>, d: T) -> T { return match o { Some(v) => v, None => d } }
func wrap<T>(v: T) -> Option<T> { return Option<T>.Some(v) }
func main() -> int { if !or<bool>(wrap<bool>(true), false) { return 1 }
  if or<u8>(Option<u8>.None, 200u8) != 200u8 { return 2 }
  return or<int>(wrap<int>(-2), 0) + match or<Option<int>>(wrap<Option<int>>(wrap<int>(44)), Option<int>.None) { Some(v) => v, None => 0 } }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(0)
managed_case(chars
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func back(v: char) -> char { return match Option<char>.Some(v) { Some(x) => x, None => 1 } }
func main() -> int { return match Option<char>.Some(65) { Some(65) => 40, _ => 0 } + match Option<char>.Some(back(200)) { Some(200) => 2, _ => 0 } }"
42 NO_DIRECT)
unset(MANAGED_ALLOCATIONS)

managed_case(stack_arguments
"enum Option<T> { Some(T), None }
enum R { Ok(int), Err(string) }
func f(a: int, o1: Option<int>, b: i64, r1: R, c: bool, o2: Option<u8>, r2: R, d: i16, o3: Option<Option<int>>, o4: Option<int>, n: int) -> Option<int> {
 if n > 0 { return f(a + 1, o4, b, r2, c, o2, r1, d, o3, o1, n - 1) }
 let x = match o1 { Some(v) => v, None => 1000 } * 2 + match o4 { Some(v) => v, None => 500 }
 let y = match r1 { Ok(v) => v, Err(_) => 7 } * 3 + match r2 { Ok(v) => v, Err(_) => 9 }
 let z = match o2 { Some(v) => v as int, None => 0 } + match o3 { Some(Some(v)) => v, Some(None) => 1, None => 2 }
 if !c { return Option<int>.None }
 return Option<int>.Some(a + x + y + z + (b as int) + (d as int)) }
func main() -> int {
 let v = f(1, Option<int>.Some(-5), 10i64, R.Ok(-4), true, Option<u8>.Some(255u8), R.Err(\"e\"), -3i16, Option<Option<int>>.Some(Option<int>.Some(-20)), Option<int>.Some(6), 3)
 return match v { Some(t) => t - 228, None => 1 } }"
42)

allocates(4)
managed_case(borrowed_arguments
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
enum E { A(int), B(string) }
enum Plain { R, G, Q }
class K { mut o: Option<int>
  func K() { this.o = Option<int>.Some(6) }
  func add(o: &Option<int>) -> int { return get(o) + get(&this.o) } }
func get(o: &Option<int>) -> int { return match o { Some(x) => x, None => 0 } }
func change(k: &mut K) -> int { k.o = Option<int>.None
  return 1 }
func any<T>(o: &Option<T>) -> int { return match o { Some(_) => 1, None => 0 } }
func mixed(e: &mut E) -> int { return match e { A(x) => x, B(s) => 7 } }
func plain(p: &Plain) -> int { return match p { R => 1, G => 2, Q => 3 } }
func main() -> int { let k = new K()
  let o = Option<int>.Some(5)
  let list = [Option<int>.Some(4), Option<int>.None]
  let q = Plain.Q
  mut a: E = E.A(5)
  mut b: E = E.B(\"x\")
  let sum = k.add(&o) + get(&list[0]) + get(&list[1]) + any<int>(&o) + plain(&q) + mixed(&mut a) + mixed(&mut b)
  return sum + get(&o) + change(&mut k) + get(&k.o) + 5 }"
42)
unset(MANAGED_ALLOCATIONS)

allocates(20)
managed_case(borrowed_locals
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
class K { mut v: int
  func K(v: int) { this.v = v } }
enum E { A(int), B(K) }
func main() -> int { mut t: int = 0
  for i in 0..10 { let k = new K(i)
    let e = E.B(k)
    let o = Option<int>.Some(i)
    let rk = &k
    let re = &e
    let ro = &o
    t += rk.v - match ro { Some(x) => x, None => 9 } + match re { A(x) => x, B(n) => n.v } }
  return t - 3 }"
42 NO_DIRECT)
unset(MANAGED_ALLOCATIONS)

managed_trap(empty_number
"enum Option<T> { Some(T), None }
class B { func B() { this.hook() }
  func hook() { } }
class D extends B { o: Option<int>
  func D() { super.B()
    this.o = Option<int>.None }
  func hook() { match this.o { Some(_) => { print(\"some\") } _ => { print(\"other\") } } } }
func main() -> int { let d = new D()
  return 0 }"
"empty reference")

managed_trap(empty_object
"enum Option<T> { Some(T), None }
class B { func B() { this.hook() }
  func hook() { } }
class D extends B { o: Option<string>
  func D() { super.B()
    this.o = Option<string>.None }
  func hook() { match this.o { Some(_) => { print(\"some\") } _ => { print(\"other\") } } } }
func main() -> int { let d = new D()
  return 0 }"
"empty reference")

managed_reject(used_after_move
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func main() -> int { let a = Option<int>.Some(1)
 let b = move a
 return match a { Some(v) => v, None => 0 } }"
"Use of moved value 'a'")

managed_reject(not_compared
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func main() -> int { if Option<int>.Some(1) == Option<int>.Some(1) { return 1 }
 return 0 }"
"error")

managed_reject(not_converted
"enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
func main() -> int { return Option<int>.Some(1) as int }"
"error")
