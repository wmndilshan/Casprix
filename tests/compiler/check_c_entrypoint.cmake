if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_FILE OR NOT DEFINED OUTPUT_BASE)
    message(FATAL_ERROR "CASPRIX_EXE, SOURCE_FILE, and OUTPUT_BASE are required")
endif()

execute_process(
    COMMAND "${CASPRIX_EXE}" --emit-c -k -o "${OUTPUT_BASE}" "${SOURCE_FILE}"
    RESULT_VARIABLE compile_result
    OUTPUT_VARIABLE compile_stdout
    ERROR_VARIABLE compile_stderr
)
if(NOT compile_result EQUAL 0)
    message(FATAL_ERROR "C emission failed:\n${compile_stdout}\n${compile_stderr}")
endif()

set(generated_c "${OUTPUT_BASE}.c")
if(NOT EXISTS "${generated_c}")
    message(FATAL_ERROR "Expected generated C file: ${generated_c}")
endif()

file(READ "${generated_c}" generated_source)
if(generated_source MATCHES "static[ \t\r\n]+int32_t[ \t\r\n]+main")
    message(FATAL_ERROR "Generated main incorrectly has internal linkage")
endif()
if(NOT generated_source MATCHES "int32_t[ \t\r\n]+main\\(void\\)")
    message(FATAL_ERROR "Generated C does not contain an externally linked main(void)")
endif()

# With --c-entry the host's own program calls the Casprix one, whichever C
# function that starts with: statements, statements that can throw, or main.
set(statements "print(1)\n")
set(throwing "class E { mut v: int }
func f(i: int) -> void { if i > 1 { throw new E() } }
f(0)\n")
set(main "func main() -> int { print(1) return 3 }\n")
foreach(program IN ITEMS statements throwing main)
    file(WRITE "${OUTPUT_BASE}_${program}.cpx" "${${program}}")
    execute_process(
        COMMAND "${CASPRIX_EXE}" --emit-c --c-entry host_start -o "${OUTPUT_BASE}_${program}" "${OUTPUT_BASE}_${program}.cpx"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${program}: C emission failed:\n${outv}\n${errv}")
    endif()
    file(READ "${OUTPUT_BASE}_${program}.c" generated_source)
    if(NOT generated_source MATCHES "void host_start\\(void\\* context\\) {[^}]*    (main|__casprix_entry)\\(\\);")
        message(FATAL_ERROR "${program}: no function host_start that starts the program")
    endif()
endforeach()
