# C functions declared with `extern func`, on the native MIR backends. The
# interpreter cannot call C; check_managed_lifetimes covers its message.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

# ffi_case(name source exit_code stdout [NO_DIRECT])
function(ffi_case name source expect expect_out)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        foreach(cell IN ITEMS native direct spill_all)
            set(mode --mir-native-direct)
            if(cell STREQUAL "native")
                set(mode --native)
            elseif("NO_DIRECT" IN_LIST ARGN)
                continue()
            endif()
            set(spill 0)
            if(cell STREQUAL "spill_all")
                set(spill 1)
            endif()
            set(base "${OUTPUT_DIR}/${name}_${cell}${level}")
            execute_process(COMMAND "${CMAKE_COMMAND}" -E env "CASPRIX_DIRECT_SPILL_ALL=${spill}"
                    "${CASPRIX_EXE}" ${mode} --opt-level=${level} -o "${base}" "${input}"
                WORKING_DIRECTORY "${SOURCE_ROOT}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
            managed_check_run("${name} ${cell} O${level} compile" "" "${rc}" 0 "${errv}${outv}")
            execute_process(COMMAND "${CMAKE_COMMAND}" -E env "CASPRIX_NATIVE_ARC_STATS=1"
                    "${base}${EXE_SUFFIX}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 30)
            string(REPLACE "\r" "" outv "${outv}")
            if(NOT rc EQUAL "${expect}" OR NOT outv STREQUAL "${expect_out}")
                message(FATAL_ERROR "${name} ${cell} O${level} returned ${rc}, expected ${expect}; printed:\n${outv}\nexpected:\n${expect_out}\n${errv}")
            endif()
            if(errv MATCHES "unreclaimed=[1-9]")
                message(FATAL_ERROR "${name} ${cell} O${level} leaked:\n${errv}")
            endif()
        endforeach()
    endforeach()
endfunction()

ffi_case(printf_void
"extern func printf(format: string) -> void
func main() -> int { printf(\"hello\\n\")
 return 3 }"
3 "hello\n")

ffi_case(printf_arguments
"extern func printf(f: string, a: int, b: int, c: int, d: int, e: i64, s: string) -> int
func main() -> int { return printf(\"%d %d %d %d %lld %s\\n\", 1, 2, 3, 4, 5000000000, \"end\") }"
23 "1 2 3 4 5000000000 end\n")

ffi_case(printf_float
"extern func printf(f: string, x: f64, n: int) -> int
func main() -> int { return printf(\"%.2f %d\\n\", 2.5, 7) }"
7 "2.50 7\n" NO_DIRECT)

ffi_case(math_result
"extern func sqrt(x: f64) -> f64
extern func pow(x: f64, y: f64) -> f64
func main() -> int { if sqrt(16.0) == 4.0 { if pow(2.0, 5.0) == 32.0 { return 9 } }
 return 1 }"
9 "" NO_DIRECT)

ffi_case(raw_memory
"extern func malloc(size: int) -> rawptr
extern func memset(p: rawptr, c: int, n: int) -> rawptr
extern func puts(text: rawptr) -> int
extern func strlen(text: rawptr) -> int
extern func free(p: rawptr) -> void
func main() -> int { let p: rawptr = malloc(8)
 memset(p, 0, 8)
 memset(p, 65, 5)
 puts(p)
 let n: int = strlen(p)
 free(p)
 return n }"
5 "AAAAA\n")

ffi_case(managed_string_is_lent
"extern func strlen(text: string) -> int
extern func strcmp(a: string, b: string) -> int
func main() -> int { let a: string = \"ab\" + \"cd\"
 let n: int = strlen(a)
 if strcmp(a, \"ab\" + \"cd\") == 0 { return strlen(a + \"efg\") + n - 4 }
 return 0 }"
7 "")

ffi_case(extern_as_value
"extern func abs(x: int) -> int
func use(f: lambda(int) -> int) -> int { return f(0 - 7) }
func main() -> int { return use(abs) + abs(0 - 2) }"
9 "")

# A program's own function may have the name of a C function, a C keyword, a
# register or an instruction.
ffi_case(own_functions_with_c_names
"func abs(x: int) -> int { return x + 1 }
func index(x: int) -> int { return x + 2 }
func double(x: int) -> int { return x * 2 }
func rax(x: int) -> int { return x + 3 }
func puts(x: int) -> int { return x + 4 }
class mov { mut v: int
 func add(x: int) -> int { return this.v + x } }
func main() -> int { let m: mov = new mov()
 m.v = 5
 return abs(3) + index(4) + double(5) + rax(1) + puts(2) + m.add(6) }"
41 "")

managed_reject_lowering(pointer_declared_as_int
"extern func malloc(size: int) -> int
func main() -> int { return malloc(4) }"
"extern 'malloc' is declared to return i32")

managed_reject_lowering(int_passed_as_pointer
"extern func free(p: int) -> void
func main() -> int { free(0)
 return 0 }"
"parameter 'p' of extern 'free' is declared as i32")

managed_reject_lowering(string_given_to_free
"extern func free(p: string) -> void
func main() -> int { free(\"a\")
 return 0 }"
"parameter 'p' of extern 'free' is declared as string")

managed_reject_lowering(c_string_declared_managed
"extern func getenv(name: string) -> string
func main() -> int { let p: string = getenv(\"PATH\")
 return 0 }"
"extern 'getenv' is declared to return string")

managed_reject_lowering(invented_result
"extern func free(p: rawptr) -> int
func main() -> int { return 0 }"
"extern 'free' is declared to return i32, but the C function returns nothing")

managed_reject_lowering(argument_cut_off
"extern func abs(x: i64) -> int
func main() -> int { return 0 }"
"parameter 'x' of extern 'abs' is declared as i64")

managed_reject_lowering(result_widened
"extern func abs(x: int) -> i64
func main() -> int { return 0 }"
"extern 'abs' is declared to return i64")

managed_reject_lowering(too_few_parameters
"extern func strcmp(a: string) -> int
func main() -> int { return 0 }"
"extern 'strcmp' is declared with too few parameters")

managed_reject_lowering(too_many_parameters
"extern func puts(a: string, b: string) -> int
func main() -> int { return 0 }"
"extern 'puts' is declared with too many parameters")

managed_reject_lowering(narrow_variadic_argument
"extern func printf(f: string, small: i16) -> int
func main() -> int { return 0 }"
"parameter 'small' of extern 'printf' is declared as i16")
