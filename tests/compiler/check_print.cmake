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

# A non-ASCII byte directly before characters that are hexadecimal digits.
managed_print(print_non_ascii_before_digits
"func main() -> int { print(\"√16 éa\")
 return 0 }"
"√16 éa\n")

managed_reject(neg_function_declared_twice
"func f(x: int) -> int { return 1 }
func f(x: string) -> int { return 2 }
func main() -> int { return f(1) }"
"Function 'f' already declared")

managed_print(print_escapes
"func main() -> int { print(\"a\\tb\\nc 50% %d \\\"q\\\" \\\\n\")
 return 0 }"
"a\tb\nc 50% %d \"q\" \\n\n")

# Output of C functions and of print appears in the order of the program.
if(SHARD_INDEX EQUAL 0)
    file(WRITE "${OUTPUT_DIR}/order.cpx" "extern func puts(s: string) -> int
func main() -> int { print(1)
 puts(\"two\")
 print(\"three\")
 puts(\"four\")
 return 0 }\n")
    foreach(mode IN ITEMS --native --mir-native-direct)
        execute_process(COMMAND "${CASPRIX_EXE}" ${mode} -o "${OUTPUT_DIR}/order" "${OUTPUT_DIR}/order.cpx"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "order ${mode} failed to compile:\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${OUTPUT_DIR}/order${EXE_SUFFIX}" OUTPUT_VARIABLE outv TIMEOUT 30)
        string(REPLACE "\r" "" outv "${outv}")
        if(NOT outv STREQUAL "1\ntwo\nthree\nfour\n")
            message(FATAL_ERROR "order ${mode} printed:\n${outv}")
        endif()
        # Lost output is not silent.
        if(EXISTS /dev/full)
            execute_process(COMMAND sh -c "exec \"$0\" > /dev/full" "${OUTPUT_DIR}/order"
                ERROR_VARIABLE errv TIMEOUT 30)
            if(NOT errv MATCHES "output could not be written")
                message(FATAL_ERROR "order ${mode} lost its output and said nothing:\n${errv}")
            endif()
        endif()
    endforeach()
endif()
