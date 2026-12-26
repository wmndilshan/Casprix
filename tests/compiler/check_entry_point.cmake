# Where a program starts, which mains are allowed, and what happens to files
# that only declare things.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(main_returns_int "func main() -> int { return 7 }" 7 LEGACY)
managed_case(main_returns_wide "func main() -> i64 { return 7 }" 7 LEGACY)
managed_case(main_returns_narrow "func main() -> i8 { return 7i8 }" 7 LEGACY)
managed_case(main_returns_bool "func main() -> bool { return 3 > 2 }" 1 LEGACY)

# The exit code of a main without a result is zero, not a leftover register.
managed_case(main_returns_nothing
"func leftover() -> int { return 99 }
func main() -> void { let x: int = leftover() }"
0 LEGACY)

managed_case(statements_only
"class Box { mut v: int }
let shared: Box = new Box()
shared.v = 3"
0)

# Module variables are set before main and released once after it.
managed_case(statements_before_main
"class Box { mut v: int }
func make(v: int) -> Box { let b: Box = new Box()
 b.v = v
 return b }
mut first: Box = make(3)
let second: Box = make(first.v * 5)
func main() -> int { first = make(second.v + 1)
 return first.v + second.v }"
31)

# main is an ordinary function to the program: calling it does not start the
# program again. It still runs after the statements.
managed_print(main_called_from_statements
"func main() -> int { print(1)
 return 0 }
print(0)
main()
print(2)"
"0\n1\n2\n1\n")

managed_case(main_calls_itself
"mut n: int = 0
func main() -> int { n = n + 1
 if n < 4 { return main() }
 return n }"
4 LEGACY)

managed_case(main_as_value
"mut n: int = 0
func use(f: lambda() -> int) -> int { return f() }
func main() -> int { n = n + 1
 if n < 3 { return use(main) }
 return n }"
3)

managed_reject(main_returns_string
"func main() -> string { return \"x\" }" "'main' must return an integer, bool or nothing")
managed_reject(main_returns_float
"func main() -> f64 { return 1.0 }" "'main' must return an integer, bool or nothing")
managed_reject(main_takes_string
"func main(a: string) -> int { return 0 }" "'main' takes no parameters")
managed_reject(main_takes_three
"func main(a: int, b: rawptr, c: rawptr) -> int { return 0 }" "'main' takes no parameters")

# A file of declarations is valid, and is a library for C output, but it is
# not a program.
function(declarations_only name source)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/${name}.cpx")
    set(base "${OUTPUT_DIR}/${name}_out")
    file(WRITE "${input}" "${source}\n")
    foreach(args IN ITEMS "--check-only" "--emit-c;-o;${base}")
        execute_process(COMMAND "${CASPRIX_EXE}" ${args} "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} ${args} failed (${rc}):\n${errv}\n${outv}")
        endif()
    endforeach()
    execute_process(COMMAND "${C_COMPILER}" -std=c11 -fsyntax-only "${base}.c"
        RESULT_VARIABLE rc ERROR_VARIABLE errv TIMEOUT 60)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${name}: generated C is invalid:\n${errv}")
    endif()
    file(REMOVE "${base}${EXE_SUFFIX}")
    foreach(args IN ITEMS "--execute" "--native;-o;${base}" "--mir-native-direct;-o;${base}")
        execute_process(COMMAND "${CASPRIX_EXE}" ${args} "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
        if(NOT rc EQUAL 65 OR NOT errv MATCHES "has no entry point" OR
           EXISTS "${base}${EXE_SUFFIX}")
            message(FATAL_ERROR "${name} ${args} was not refused (${rc}):\n${errv}\n${outv}")
        endif()
    endforeach()
endfunction()

declarations_only(library_function "func f() -> int { return 1 }")
declarations_only(library_class "class Test { mut x: int
 mut y: int
 func main() -> int { return this.x } }")
declarations_only(library_extern "extern func test() -> array<int>")
declarations_only(empty_file "// nothing here")

# 'await' has no implementation; an async function is refused by every backend.
foreach(mode IN ITEMS --execute --native --mir-native-direct --legacy-backend)
    file(WRITE "${OUTPUT_DIR}/async.cpx" "async func f(x: i64) -> i64 { return x + 1 }
async func g(x: i64) -> i64 { let y: i64 = await f(x)
 return y + 1 }
func main() -> int { return 0 }\n")
    execute_process(COMMAND "${CASPRIX_EXE}" ${mode} -o "${OUTPUT_DIR}/async" "${OUTPUT_DIR}/async.cpx"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(NOT rc EQUAL 65 OR NOT "${outv}${errv}" MATCHES "async function 'f' cannot be compiled")
        message(FATAL_ERROR "async ${mode} returned ${rc}:\n${errv}\n${outv}")
    endif()
endforeach()
