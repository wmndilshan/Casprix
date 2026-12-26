# `print` must link and give the same text on every backend.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_print(print_integers_booleans_strings
"class Box { mut s: string }
func main() -> int {
 let b: Box = new Box()
 b.s = \"hi\" + \"!\"
 let i: i8 = -5i8
 let u: u64 = 18446744073709551615u64
 print(i)
 print(-7)
 print(u)
 print(true)
 print(b.s)
 print(\"lit\" + b.s)
 print(3 > 4)
 return 0 }"
"-5\n-7\n18446744073709551615\ntrue\nhi!\nlithi!\nfalse\n")

managed_print(print_unsigned_enums_floats
"enum Col { Red, Blue }
func main() -> int {
 let u: u8 = 200u8
 let n: u32 = 4000000000u32
 print(u)
 print(n)
 print(Col.Blue)
 print(2.5)
 print(0.0 - 1.25)
 return 0 }"
"200\n4000000000\n1\n2.500000\n-1.250000\n" NO_DIRECT)

foreach(value IN ITEMS "new Box()" "[1, 2]" "|x: int| => x")
    managed_reject(neg_print_object
"class Box { mut v: int }
func main() -> int {
    print(${value})
    return 0
}"
"Cannot print a value of type")
endforeach()
