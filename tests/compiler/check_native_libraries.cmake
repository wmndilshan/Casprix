# Which runtime archives a native program is linked with: the managed runtime
# alone for ordinary programs, the full one for declared runtime functions, the
# GUI ones for GUI modules, and a clear refusal when one is missing.
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
else()
    set(EXE_SUFFIX "")
endif()
file(REMOVE_RECURSE "${OUTPUT_DIR}")
file(MAKE_DIRECTORY "${OUTPUT_DIR}")

function(compile compiler name mode expect)
    set(ENV{CASPRIX_RUNTIME_LIB} "")
    execute_process(COMMAND "${compiler}" -v ${mode} -o "${OUTPUT_DIR}/${name}" "${INPUT}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
    if(NOT rc EQUAL expect)
        message(FATAL_ERROR "${name}: compiler returned ${rc}, expected ${expect}:\n${errv}\n${outv}")
    endif()
    set(LOG "${outv}${errv}" PARENT_SCOPE)
endfunction()

function(run name expect)
    execute_process(COMMAND "${OUTPUT_DIR}/${name}${EXE_SUFFIX}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 30)
    if(NOT rc EQUAL expect)
        message(FATAL_ERROR "${name} returned ${rc}, expected ${expect}:\n${outv}${errv}")
    endif()
endfunction()

function(source text)
    file(WRITE "${OUTPUT_DIR}/program.cpx" "${text}\n")
    set(INPUT "${OUTPUT_DIR}/program.cpx" PARENT_SCOPE)
endfunction()

foreach(mode IN ITEMS --native --legacy-backend)
    source("extern func strlen(s: string) -> int
func main() -> int { if strlen(\"abc\") == 3 { return 5 }
 return 0 }")
    compile("${CASPRIX_EXE}" plain${mode} ${mode} 0)
    if(NOT LOG MATCHES "casprix_managed_rt" OR LOG MATCHES "casprix_runtime|skia|ws2_32")
        message(FATAL_ERROR "an ordinary program was linked with optional libraries:\n${LOG}")
    endif()
    run(plain${mode} 5)

    source("extern func nuwan_math_sqrt(x: f64) -> f64
func main() -> int { if nuwan_math_sqrt(9.0) == 3.0 { return 6 }
 return 0 }")
    compile("${CASPRIX_EXE}" math${mode} ${mode} 0)
    if(NOT LOG MATCHES "casprix_runtime" OR LOG MATCHES "skia")
        message(FATAL_ERROR "a runtime function did not select the full runtime:\n${LOG}")
    endif()
    run(math${mode} 6)

    # Integers and floats mixed: System V numbers their registers separately.
    source("extern func ldexp(x: f64, e: int) -> f64
func main() -> int { if ldexp(3.0, 2) != 12.0 { return 1 }
 return 8 }")
    compile("${CASPRIX_EXE}" mixed${mode} ${mode} 0)
    run(mixed${mode} 8)

    source("import \"lib/std/sync/atomic\"
extern func nuwan_socket_init() -> int
extern func nuwan_socket_cleanup() -> void
extern func nuwan_socket_create(domain: int, type: int, protocol: int) -> int
extern func nuwan_socket_close(sockfd: int) -> int
func main() -> int { let a: rawptr = cpx_atomic_int_create(4)
 cpx_atomic_int_add(a, 3)
 let n: i64 = cpx_atomic_int_load(a)
 cpx_atomic_int_destroy(a)
 if nuwan_socket_init() != 0 { return 1 }
 let s: int = nuwan_socket_create(2, 1, 0)
 if s < 0 { return 2 }
 if nuwan_socket_close(s) != 0 { return 3 }
 nuwan_socket_cleanup()
 if n == 7 { return 7 }
 return 4 }")
    compile("${CASPRIX_EXE}" net${mode} ${mode} 0)
    run(net${mode} 7)

    source("extern func no_such_function_anywhere(x: int) -> int
func main() -> int { return no_such_function_anywhere(1) }")
    compile("${CASPRIX_EXE}" missing${mode} ${mode} 74)
    if(NOT LOG MATCHES "has to be part of the C library or of the Casprix runtime")
        message(FATAL_ERROR "no hint about the missing function:\n${LOG}")
    endif()
    if(EXISTS "${OUTPUT_DIR}/missing${mode}${EXE_SUFFIX}")
        message(FATAL_ERROR "a failed link published an executable")
    endif()

    # Linked, not launched: these programs open a window.
    if(HAVE_GUI)
        foreach(gui IN ITEMS examples/gui/modern_gui_demo examples/android/hello_android)
            get_filename_component(name "${gui}" NAME)
            set(INPUT "${SOURCE_ROOT}/${gui}.cpx")
            compile("${CASPRIX_EXE}" ${name}${mode} ${mode} 0)
            if(NOT LOG MATCHES "skia_gui" OR NOT EXISTS "${OUTPUT_DIR}/${name}${mode}${EXE_SUFFIX}")
                message(FATAL_ERROR "${gui} was not linked with the GUI runtime:\n${LOG}")
            endif()
        endforeach()
    endif()
endforeach()

# An installation without the GUI archives.
get_filename_component(exe_name "${CASPRIX_EXE}" NAME)
get_filename_component(exe_dir "${CASPRIX_EXE}" DIRECTORY)
set(install "${OUTPUT_DIR}/install")
file(COPY "${CASPRIX_EXE}" "${exe_dir}/libcasprix_managed_rt.a"
    "${exe_dir}/libcasprix_managed_rt.a.casprix-sanitizers" DESTINATION "${install}")
file(MAKE_DIRECTORY "${install}/lib/skia")
file(WRITE "${install}/lib/skia/skia.cpx" "extern func sg_example() -> void\n")
file(WRITE "${install}/gui.cpx" "import \"lib/skia/skia\"\nfunc main() -> int { return 0 }\n")
foreach(mode IN ITEMS --native --legacy-backend)
    execute_process(COMMAND "${install}/${exe_name}" ${mode} -o gui gui.cpx
        WORKING_DIRECTORY "${install}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    if(NOT rc EQUAL 74 OR NOT errv MATCHES "this installation has no GUI")
        message(FATAL_ERROR "missing GUI runtime ${mode}: returned ${rc}:\n${errv}\n${outv}")
    endif()
endforeach()
