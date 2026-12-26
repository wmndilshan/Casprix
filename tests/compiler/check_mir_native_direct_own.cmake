# Source-level managed class workloads.
# Direct native, CVM, generated C, and --native are compared at O0 and O2.
# CVM cells also require live_objects=0. Matching return values alone are
# not lifecycle proof.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing direct ownership differential arguments")
endif()

cmake_policy(SET CMP0057 NEW) # if(IN_LIST)
include("${CMAKE_CURRENT_LIST_DIR}/direct_shards.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIR}")
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
    set(NASM_FORMAT "win64")
else()
    set(EXE_SUFFIX "")
    set(NASM_FORMAT "elf64")
endif()
if(NOT DEFINED NASM_EXE)
    set(NASM_EXE nasm)
endif()
if(NOT DEFINED C_COMPILER)
    set(C_COMPILER gcc)
endif()
if(NOT DEFINED RUNTIME_LIB)
    set(RUNTIME_LIB "$ENV{CASPRIX_RUNTIME_LIB}")
endif()
set(sanitizer_flags)
if(DEFINED SANITIZER_FLAGS AND NOT SANITIZER_FLAGS STREQUAL "")
    separate_arguments(sanitizer_flags NATIVE_COMMAND "${SANITIZER_FLAGS}")
endif()

set(VALID_CELLS 0)
set(REJECT_CELLS 0)
set(FAIL_CELLS 0)

function(run_own name source expect)
    direct_shard_gate(VALID)
    set_property(GLOBAL APPEND PROPERTY OWN_COMPILED "${name}")
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        if(level EQUAL 0)
            set(opt_flag -O0)
        else()
            set(opt_flag --opt-level=2)
        endif()

        set(direct_base "${OUTPUT_DIR}/${name}_direct_o${level}")
        file(REMOVE "${direct_base}.c")
        execute_process(COMMAND "${CASPRIX_EXE}" --keep-asm --mir-native-direct ${opt_flag}
                                -o "${direct_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} direct O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        if(EXISTS "${direct_base}.c")
            message(FATAL_ERROR "${name} direct O${level} emitted C")
        endif()
        if(EXISTS "${direct_base}.asm")
            file(READ "${direct_base}.asm" asm_text)
            if(asm_text MATCHES "ArcHeader" OR asm_text MATCHES "strong_count")
                message(FATAL_ERROR "${name} direct O${level} hard-coded an ARC header field")
            endif()
            if(NOT asm_text MATCHES "casprix_native_(obj_alloc|class_new)")
                message(FATAL_ERROR "${name} direct O${level} did not call the native allocator")
            endif()
        endif()
        execute_process(COMMAND "${direct_base}${EXE_SUFFIX}"
            WORKING_DIRECTORY "${SOURCE_ROOT}" RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} direct O${level} returned ${rc}, expected ${expect}")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")
        set(VALID_CELLS "${VALID_CELLS}" PARENT_SCOPE)

        execute_process(COMMAND "${CMAKE_COMMAND}" -E env "CASPRIX_CVM_ARC_STATS=1"
                "${CASPRIX_EXE}" --execute ${opt_flag} "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} CVM O${level} returned ${rc}, expected ${expect}:\n${errv}")
        endif()
        if(NOT errv MATCHES "CVM_ARC_STATS live_objects=0 .*unreclaimed=0")
            message(FATAL_ERROR "${name} CVM O${level} did not report zero live objects:\n${errv}")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")
        set(VALID_CELLS "${VALID_CELLS}" PARENT_SCOPE)

        set(genc_base "${OUTPUT_DIR}/${name}_genc_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --emit-c ${opt_flag} -o "${genc_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} generated C O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        if(NOT EXISTS "${genc_base}.c")
            message(FATAL_ERROR "${name} generated C O${level} succeeded without a C file")
        endif()
        file(READ "${genc_base}.c" genc_text)
        if(genc_text MATCHES "cpx_obj_alloc" OR genc_text MATCHES "calloc\\(1, size\\)")
            message(FATAL_ERROR "${name} generated C O${level} still contains the calloc stub")
        endif()
        if(NOT genc_text MATCHES "casprix_native_(obj_alloc|class_new)")
            message(FATAL_ERROR "${name} generated C O${level} did not call the native allocator")
        endif()
        if(NOT RUNTIME_LIB)
            message(FATAL_ERROR "RUNTIME_LIB is required to execute generated C")
        endif()
        if(HOST_WINDOWS)
            execute_process(COMMAND "${C_COMPILER}" -O0 ${sanitizer_flags} "${genc_base}.c" "${RUNTIME_LIB}"
                    -I "${SOURCE_ROOT}/runtime" -lws2_32 -lpthread -o "${genc_base}${EXE_SUFFIX}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv)
        else()
            execute_process(COMMAND "${C_COMPILER}" -O0 -no-pie ${sanitizer_flags} "${genc_base}.c" "${RUNTIME_LIB}"
                    -I "${SOURCE_ROOT}/runtime" -lm -lpthread -o "${genc_base}${EXE_SUFFIX}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv)
        endif()
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} generated C O${level} link failed:\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${genc_base}${EXE_SUFFIX}"
            RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} generated C O${level} returned ${rc}, expected ${expect}")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")
        set(VALID_CELLS "${VALID_CELLS}" PARENT_SCOPE)

        set(native_base "${OUTPUT_DIR}/${name}_native_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --native ${opt_flag} -o "${native_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} --native O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${native_base}${EXE_SUFFIX}"
            RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} --native O${level} returned ${rc}, expected ${expect}")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")
        set(VALID_CELLS "${VALID_CELLS}" PARENT_SCOPE)

        set(legacy_base "${OUTPUT_DIR}/${name}_legacy_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --legacy-backend ${opt_flag} -o "${legacy_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} legacy O${level} failed (${rc}):\n${errv}\n${outv}")
        endif()
        execute_process(COMMAND "${legacy_base}${EXE_SUFFIX}"
            RESULT_VARIABLE rc TIMEOUT 30)
        if(NOT "${rc}" STREQUAL "${expect}")
            message(FATAL_ERROR "${name} legacy O${level} returned ${rc}, expected ${expect}")
        endif()
        math(EXPR VALID_CELLS "${VALID_CELLS} + 1")
        set(VALID_CELLS "${VALID_CELLS}" PARENT_SCOPE)
    endforeach()
endfunction()

function(run_reject name source needle)
    direct_shard_gate(REJECT)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    execute_process(COMMAND "${CASPRIX_EXE}" --mir-native-direct -O0 -o "${OUTPUT_DIR}/${name}_direct" "${input}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
    if(rc EQUAL 0)
        message(FATAL_ERROR "${name} direct accepted an unsupported program")
    endif()
    if(NOT errv MATCHES "${needle}" AND NOT outv MATCHES "${needle}")
        message(FATAL_ERROR "${name} direct rejection did not mention ${needle}:\n${errv}\n${outv}")
    endif()
    math(EXPR REJECT_CELLS "${REJECT_CELLS} + 1")
    set(REJECT_CELLS "${REJECT_CELLS}" PARENT_SCOPE)
endfunction()

run_own(fresh
"class Box {
    mut n: int
}
func main() -> int {
    let b = new Box()
    b.n = 7
    return b.n
}"
7)

run_own(ctor
"class Box {
    public mut value: i32
    public func Box(value: i32) -> void {
        this.value = value
    }
}
func main() -> int {
    let b = new Box(6)
    return b.value
}"
6)

run_own(method
"class Box {
    mut n: int
    func set_n(v: int) {
        this.n = v
    }
    func get_n() -> int {
        return this.n
    }
}
func main() -> int {
    let b = new Box()
    b.set_n(8)
    return b.get_n()
}"
8)

run_own(share
"class Box {
    mut n: int
}
func main() -> int {
    let a = new Box()
    a.n = 4
    let b = a
    return b.n
}"
4)

run_own(assign
"class Box {
    mut n: int
}
func main() -> int {
    mut a: Box = new Box()
    a.n = 1
    a = new Box()
    a.n = 5
    return a.n
}"
5)

run_own(self_assign
"class Box {
    mut n: int
}
func main() -> int {
    mut a: Box = new Box()
    a.n = 3
    a = a
    return a.n
}"
3)

run_own(ret_obj
"class Box {
    mut n: int
}
func make() -> Box {
    let b = new Box()
    b.n = 11
    return b
}
func main() -> int {
    let b = make()
    return b.n
}"
11)

run_own(nested_scope
"class Box {
    mut n: int
}
func main() -> int {
    mut n: int = 0
    if true {
        let b = new Box()
        b.n = 1
        n = b.n
    }
    return n
}"
1)

run_own(early
"class Box {
    mut n: int
}
func pick(flag: bool) -> int {
    let b = new Box()
    b.n = 3
    if flag {
        return b.n
    }
    return 0
}
func main() -> int {
    return pick(true)
}"
3)

run_own(cond
"class Box {
    mut n: int
}
func main() -> int {
    mut a: Box = new Box()
    a.n = 1
    if true {
        a = new Box()
        a.n = 2
    }
    return a.n
}"
2)

run_own(loop
"class Box {
    mut n: int
}
func main() -> int {
    mut i: int = 0
    mut last: int = 0
    while i < 10 {
        let b = new Box()
        b.n = i
        last = b.n
        i = i + 1
    }
    return last
}"
9)

run_own(fields
"class Inner {
    mut n: int
}
class Outer {
    mut child: Inner
}
func main() -> int {
    let inner = new Inner()
    inner.n = 12
    let outer = new Outer()
    outer.child = inner
    return outer.child.n
}"
12)

run_own(move_ret
"class Box {
    mut n: int
}
func take(b: Box) -> int {
    return b.n
}
func main() -> int {
    let b = new Box()
    b.n = 9
    return take(move b)
}"
9)

run_own(cycle
"class Node {
    mut next: Node
}
func main() -> int {
    let a = new Node()
    let b = new Node()
    a.next = b
    b.next = a
    return 2
}"
2)

run_own(nested_cycle
"class Node {
    mut next: Node
}
class Box {
    mut child: Node
}
func main() -> int {
    let box = new Box()
    if true {
        let a = new Node()
        let b = new Node()
        a.next = b
        b.next = a
        box.child = a
    }
    return 2
}"
2)

function(run_observe name expect destroys)
    # Uses the assembly that run_own left, so it runs in the same shard.
    get_property(compiled GLOBAL PROPERTY OWN_COMPILED)
    if(NOT "${name}" IN_LIST compiled)
        return()
    endif()
    set(asm "${OUTPUT_DIR}/${name}_direct_o0.asm")
    set(obs_asm "${OUTPUT_DIR}/${name}_obs.asm")
    set(obs_obj "${OUTPUT_DIR}/${name}_obs.o")
    set(obs_exe "${OUTPUT_DIR}/${name}_obs${EXE_SUFFIX}")
    if(NOT EXISTS "${asm}")
        message(FATAL_ERROR "${name} observe is missing ${asm}")
    endif()
    if(NOT RUNTIME_LIB)
        message(FATAL_ERROR "RUNTIME_LIB is required for source lifecycle observation")
    endif()
    file(READ "${asm}" asm_text)
    string(REPLACE "global main" "global casprix_case" asm_text "${asm_text}")
    string(REPLACE "\nmain:" "\ncasprix_case:" asm_text "${asm_text}")
    file(WRITE "${obs_asm}" "${asm_text}")
    execute_process(COMMAND "${NASM_EXE}" -f ${NASM_FORMAT} "${obs_asm}" -o "${obs_obj}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${name} observe assemble failed:\n${errv}\n${outv}")
    endif()
    if(HOST_WINDOWS)
        execute_process(COMMAND "${C_COMPILER}" -O0 ${sanitizer_flags} "${obs_obj}"
                "${SOURCE_ROOT}/tests/compiler/own_observe.c" "${RUNTIME_LIB}"
                -I "${SOURCE_ROOT}/runtime" -lws2_32 -lpthread -o "${obs_exe}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv)
    else()
        execute_process(COMMAND "${C_COMPILER}" -O0 -no-pie ${sanitizer_flags} "${obs_obj}"
                "${SOURCE_ROOT}/tests/compiler/own_observe.c" "${RUNTIME_LIB}"
                -I "${SOURCE_ROOT}/runtime" -o "${obs_exe}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv)
    endif()
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${name} observe link failed:\n${errv}\n${outv}")
    endif()
    execute_process(COMMAND "${obs_exe}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 30)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${name} observe leaked or crashed (${rc}):\n${outv}\n${errv}")
    endif()
    string(STRIP "${outv}" observed)
    if(NOT observed MATCHES "^${expect} 0 ${destroys}$")
        message(FATAL_ERROR "${name} observe got '${observed}', expected '${expect} 0 ${destroys}'")
    endif()
endfunction()

run_observe(fresh 7 1)
run_observe(cycle 2 2)
run_observe(nested_cycle 2 3)
run_observe(ret_obj 11 1)
run_observe(fields 12 2)
run_observe(ctor 6 1)

run_reject(float_local
"func main() -> int {
    let s: float = 1.5
    return 0
}"
"MIR_CAPABILITY")

run_reject(use_after_move
"class Box {
    mut n: int
}
func main() -> int {
    let a = new Box()
    a.n = 1
    let b = move a
    return a.n
}"
"moved")

message("direct ownership differentials: ${VALID_CELLS} valid cells, ${REJECT_CELLS} rejected cells")
direct_check_total(17)
