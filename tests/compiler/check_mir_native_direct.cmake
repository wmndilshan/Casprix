if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED SOURCE_ROOT OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED C_COMPILER OR
   NOT DEFINED NASM_EXE OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing direct MIR native test arguments")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
    set(NASM_FORMAT win64)
else()
    set(EXE_SUFFIX "")
    set(NASM_FORMAT elf64)
endif()

function(run_binary label base expected)
    execute_process(COMMAND "${base}${EXE_SUFFIX}"
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 30)
    if(NOT "${result}" STREQUAL "${expected}")
        message(FATAL_ERROR "${label}: executable returned ${result}, expected ${expected}\n${error}\n${output}")
    endif()
endfunction()

function(run_workload name expected mnemonic source)
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    foreach(level IN ITEMS 0 2)
        if(level EQUAL 0)
            set(opt_flag -O0)
        else()
            set(opt_flag --opt-level=2)
        endif()

        set(direct_base "${OUTPUT_DIR}/${name}_direct_o${level}")
        set(direct_args --verbose --keep-asm --mir-native-direct ${opt_flag})
        if(name STREQUAL "add" OR name STREQUAL "loop_10" OR name STREQUAL "if_else_phi")
            list(APPEND direct_args --dump-mir)
        endif()
        execute_process(COMMAND "${CASPRIX_EXE}" ${direct_args} -o "${direct_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE direct_rc OUTPUT_VARIABLE direct_out ERROR_VARIABLE direct_err TIMEOUT 180)
        if(NOT direct_rc EQUAL 0)
            message(FATAL_ERROR "${name} direct native O${level} compilation failed (${direct_rc}):\n${direct_err}\n${direct_out}")
        endif()
        run_binary("${name} direct O${level}" "${direct_base}" "${expected}")

        if(level EQUAL 0 AND NOT mnemonic STREQUAL "-")
            file(READ "${direct_base}.asm" asm)
            string(TOLOWER "${asm}" asm_lower)
            string(FIND "${asm_lower}" "${mnemonic}" mnemonic_at)
            if(mnemonic_at EQUAL -1)
                message(FATAL_ERROR "${name} O0 did not emit the expected arithmetic instruction '${mnemonic}':\n${asm}")
            endif()
        endif()
        if(name STREQUAL "ssa_slots" AND level EQUAL 0)
            # Values may live in allocated registers or spill slots. The
            # constants that feed both the add and the subtract must keep
            # distinct homes, and a callee-saved home must be saved.
            string(REGEX MATCHALL "mov (rbx|rsi|rdi|r12|r13|r14|r15|r8|r9), rax" reg_homes "${asm}")
            string(REGEX MATCHALL "mov qword \\[rbp - [0-9]+\\], rax" spill_homes "${asm}")
            set(homes ${reg_homes} ${spill_homes})
            list(REMOVE_DUPLICATES homes)
            list(LENGTH homes unique_homes)
            if(unique_homes LESS 4)
                message(FATAL_ERROR "SSA values did not receive distinct homes; saw ${unique_homes}:\n${asm}")
            endif()
            if(asm MATCHES "mov rbx, rax" AND NOT asm MATCHES "mov qword \\[rbp - [0-9]+\\], rbx")
                message(FATAL_ERROR "ssa_slots used rbx without saving it:\n${asm}")
            endif()
        endif()

        if(name STREQUAL "loop_10" AND level EQUAL 0)
            file(READ "${direct_base}.asm" loop_asm)
            string(FIND "${loop_asm}" "jmp " loop_jmp)
            string(FIND "${loop_asm}" "Lmain_" loop_label)
            if(loop_jmp EQUAL -1 OR loop_label EQUAL -1)
                message(FATAL_ERROR "loop_10 O0 did not emit a real branch:\n${loop_asm}")
            endif()
            string(REGEX MATCHALL "sub rsp" loop_frames "${loop_asm}")
            list(LENGTH loop_frames loop_frame_count)
            if(NOT loop_frame_count EQUAL 1)
                message(FATAL_ERROR "loop_10 allocated a frame ${loop_frame_count} times:\n${loop_asm}")
            endif()
        endif()
        if((name STREQUAL "add" OR name STREQUAL "loop_10" OR name STREQUAL "if_else_phi") AND level EQUAL 0)
            if(NOT "${direct_out}${direct_err}" MATCHES "MIR \(prepared\)" AND
               NOT "${direct_out}${direct_err}" MATCHES "Prepared MIR")
                message(FATAL_ERROR "direct compilation did not report canonical MIR preparation")
            endif()
            string(TOLOWER "${direct_err}${direct_out}" command_log)
            get_filename_component(compiler_name "${C_COMPILER}" NAME)
            foreach(tool_token IN ITEMS "nasm" "${compiler_name}" ".o")
                string(FIND "${command_log}" "${tool_token}" tool_at)
                if(tool_at EQUAL -1)
                    message(FATAL_ERROR "direct native log omitted ${tool_token} evidence:\n${direct_err}\n${direct_out}")
                endif()
            endforeach()
            if(EXISTS "${direct_base}.c")
                message(FATAL_ERROR "direct MIR-native path unexpectedly emitted generated C")
            endif()

            set(proof_object "${direct_base}.proof.o")
            execute_process(COMMAND "${NASM_EXE}" -f "${NASM_FORMAT}"
                                    "${direct_base}.asm" -o "${proof_object}"
                RESULT_VARIABLE nasm_rc OUTPUT_VARIABLE nasm_out ERROR_VARIABLE nasm_err TIMEOUT 30)
            if(NOT nasm_rc EQUAL 0 OR NOT EXISTS "${proof_object}")
                message(FATAL_ERROR "NASM proof assembly failed (${nasm_rc}): ${nasm_err}\n${nasm_out}")
            endif()
            file(SIZE "${proof_object}" object_size)
            if(object_size LESS 1)
                message(FATAL_ERROR "NASM produced an empty proof object")
            endif()
        endif()

        # Independent in-process MIR interpreter oracle.
        execute_process(COMMAND "${CASPRIX_EXE}" --execute ${opt_flag} "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE cvm_rc OUTPUT_VARIABLE cvm_out ERROR_VARIABLE cvm_err TIMEOUT 30)
        if(NOT "${cvm_rc}" STREQUAL "${expected}")
            message(FATAL_ERROR "${name} CVM O${level}: got ${cvm_rc}, expected ${expected}\n${cvm_err}\n${cvm_out}")
        endif()

        # Legacy AST codegen remains an independent native implementation.
        set(legacy_base "${OUTPUT_DIR}/${name}_legacy_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --legacy-backend --verbose --keep-asm ${opt_flag}
                                -o "${legacy_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE legacy_rc OUTPUT_VARIABLE legacy_out ERROR_VARIABLE legacy_err TIMEOUT 180)
        if(NOT legacy_rc EQUAL 0)
            message(FATAL_ERROR "${name} legacy O${level} compilation failed (${legacy_rc}):\n${legacy_err}\n${legacy_out}")
        endif()
        run_binary("${name} legacy O${level}" "${legacy_base}" "${expected}")

        # The existing --native route remains MIR-to-C-to-host-compiler.
        set(cnative_base "${OUTPUT_DIR}/${name}_cmediated_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --verbose --keep-asm --native ${opt_flag}
                                -o "${cnative_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE cnative_rc OUTPUT_VARIABLE cnative_out ERROR_VARIABLE cnative_err TIMEOUT 180)
        if(NOT cnative_rc EQUAL 0)
            message(FATAL_ERROR "${name} C-mediated MIR-native O${level} compilation failed (${cnative_rc}):\n${cnative_err}\n${cnative_out}")
        endif()
        run_binary("${name} C-mediated MIR-native O${level}" "${cnative_base}" "${expected}")
        if(NOT EXISTS "${cnative_base}.c")
            message(FATAL_ERROR "${name} --native did not preserve its generated-C intermediate")
        endif()

        # Standalone generated C, compiled by the host compiler outside --native.
        set(genc_base "${OUTPUT_DIR}/${name}_genc_o${level}")
        execute_process(COMMAND "${CASPRIX_EXE}" --emit-c ${opt_flag} -o "${genc_base}" "${input}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE genc_rc OUTPUT_VARIABLE genc_out ERROR_VARIABLE genc_err TIMEOUT 180)
        if(NOT genc_rc EQUAL 0 OR NOT EXISTS "${genc_base}.c")
            message(FATAL_ERROR "${name} --emit-c O${level} failed (${genc_rc}):\n${genc_err}\n${genc_out}")
        endif()
        execute_process(COMMAND "${C_COMPILER}" "${genc_base}.c" -o "${genc_base}${EXE_SUFFIX}"
            WORKING_DIRECTORY "${SOURCE_ROOT}"
            RESULT_VARIABLE gcc_rc OUTPUT_VARIABLE gcc_out ERROR_VARIABLE gcc_err TIMEOUT 180)
        if(NOT gcc_rc EQUAL 0)
            message(FATAL_ERROR "${name} generated C O${level} host compile failed (${gcc_rc}):\n${gcc_err}\n${gcc_out}")
        endif()
        run_binary("${name} generated C O${level}" "${genc_base}" "${expected}")
    endforeach()
endfunction()

run_workload(add 1 add [[func main() -> bool {
    let a: i64 = 7i64
    let b: i64 = 9i64
    let sum: i64 = a + b
    return sum == 16i64
}]] )
run_workload(sub 1 sub [[func main() -> bool { return 7i64 - 9i64 == -2i64 }]] )
run_workload(mul 1 imul [[func main() -> bool { return 7i64 * 9i64 == 63i64 }]] )
run_workload(neg 1 neg [[func main() -> bool {
    let x: i64 = 13i64
    return -x == -13i64
}]] )
run_workload(complement 1 not [[func main() -> bool { return ~0u64 == 18446744073709551615u64 }]] )
run_workload(bit_and 1 and [[func main() -> bool { return (85u64 & 51u64) == 17u64 }]] )
run_workload(bit_or 1 or [[func main() -> bool { return (64u64 | 3u64) == 67u64 }]] )
run_workload(bit_xor 1 xor [[func main() -> bool { return (85u64 ^ 51u64) == 102u64 }]] )
run_workload(signed_lt 1 setl [[func main() -> bool { return -9i64 < 2i64 }]] )
run_workload(signed_le 1 setle [[func main() -> bool { return -9i64 <= -9i64 }]] )
run_workload(signed_gt 1 setg [[func main() -> bool { return 2i64 > -9i64 }]] )
run_workload(signed_ge 1 setge [[func main() -> bool { return -9i64 >= -9i64 }]] )
run_workload(unsigned_lt 1 setb [[func main() -> bool { return 1u64 < 9223372036854775808u64 }]] )
run_workload(unsigned_le 1 setbe [[func main() -> bool { return 7u64 <= 7u64 }]] )
run_workload(unsigned_gt 1 seta [[func main() -> bool { return 18446744073709551615u64 > 1u64 }]] )
run_workload(unsigned_ge 1 setae [[func main() -> bool { return 18446744073709551615u64 >= 1u64 }]] )
run_workload(equal 1 sete [[func main() -> bool { return 42i64 == 42i64 }]] )
run_workload(not_equal 1 setne [[func main() -> bool { return 42u64 != 43u64 }]] )
run_workload(wrap_i64_add 1 add [[func main() -> bool {
    return 9223372036854775807i64 + 1i64 == -9223372036854775808i64
}]] )
run_workload(wrap_u64_add 1 add [[func main() -> bool {
    return 18446744073709551615u64 + 1u64 == 0u64
}]] )
run_workload(wrap_i64_mul 1 imul [[func main() -> bool {
    return 9223372036854775807i64 * 2i64 == -2i64
}]] )
run_workload(wrap_i64_sub 1 sub [[func main() -> bool {
    return -9223372036854775808i64 - 1i64 == 9223372036854775807i64
}]] )
run_workload(ssa_slots 1 sub [[func main() -> bool {
    let a: i64 = 11i64
    let b: i64 = 19i64
    let c: i64 = a + b
    let d: i64 = a - b
    return c == 30i64
}]] )
run_workload(false_return 0 - [[func main() -> bool { return false }]] )
run_workload(if_true 1 - [[func main() -> bool {
    let c: bool = true
    if c { return true }
    return false
}]] )
run_workload(if_false 1 - [[func main() -> bool {
    let c: bool = false
    if c { return false }
    return true
}]] )
run_workload(if_else_phi 1 - [[func main() -> bool {
    mut x: i64 = 1i64
    let c: bool = true
    if c { x = 10i64 } else { x = 20i64 }
    return x == 10i64
}]] )
run_workload(if_else_phi_false 1 - [[func main() -> bool {
    mut x: i64 = 1i64
    let c: bool = false
    if c { x = 10i64 } else { x = 20i64 }
    return x == 20i64
}]] )
run_workload(critical_keep 1 - [[func main() -> bool {
    mut x: i64 = 1i64
    let c: bool = false
    if c { x = 10i64 }
    return x == 1i64
}]] )
run_workload(critical_take 1 - [[func main() -> bool {
    mut x: i64 = 1i64
    let c: bool = true
    if c { x = 10i64 }
    return x == 10i64
}]] )
run_workload(nested_if 1 - [[func main() -> bool {
    let a: bool = true
    let b: bool = false
    mut x: i64 = 0i64
    if a {
        if b { x = 1i64 } else { x = 2i64 }
    } else {
        x = 3i64
    }
    return x == 2i64
}]] )
run_workload(loop_10 1 - [[func main() -> bool {
    mut i: i64 = 0i64
    while i < 10i64 { i = i + 1i64 }
    return i == 10i64
}]] )
run_workload(loop_zero 1 - [[func main() -> bool {
    mut i: i64 = 0i64
    while i < 0i64 { i = i + 1i64 }
    return i == 0i64
}]] )
run_workload(loop_acc 1 - [[func main() -> bool {
    mut i: i64 = 0i64
    mut s: i64 = 0i64
    while i < 10i64 {
        s = s + i
        i = i + 1i64
    }
    return s == 45i64
}]] )
run_workload(loop_swap 1 - [[func main() -> bool {
    mut a: i64 = 1i64
    mut b: i64 = 2i64
    mut i: i64 = 0i64
    while i < 1i64 {
        let old: i64 = a
        a = b
        b = old
        i = i + 1i64
    }
    return a == 2i64
}]] )
run_workload(early_ret 7 - [[func main() -> i64 {
    let c: bool = true
    if c { return 7i64 }
    return 9i64
}]] )
run_workload(early_ret_false 9 - [[func main() -> i64 {
    let c: bool = false
    if c { return 7i64 }
    return 9i64
}]] )
run_workload(loop_one 1 - [[func main() -> bool {
    mut i: i64 = 0i64
    while i < 1i64 { i = i + 1i64 }
    return i == 1i64
}]] )
run_workload(nested_loop 1 - [[func main() -> bool {
    mut s: i64 = 0i64
    mut i: i64 = 0i64
    while i < 3i64 {
        mut j: i64 = 0i64
        while j < 4i64 {
            s = s + 1i64
            j = j + 1i64
        }
        i = i + 1i64
    }
    return s == 12i64
}]] )
run_workload(loop_branch 1 - [[func main() -> bool {
    mut i: i64 = 0i64
    mut s: i64 = 0i64
    while i < 4i64 {
        if i < 2i64 { s = s + 10i64 } else { s = s + 1i64 }
        i = i + 1i64
    }
    return s == 22i64
}]] )
run_workload(three_way 1 - [[func main() -> bool {
    mut x: i64 = 0i64
    let a: bool = false
    let b: bool = true
    if a { x = 1i64 } else if b { x = 2i64 } else { x = 3i64 }
    return x == 2i64
}]] )
run_workload(multi_phi 1 - [[func main() -> bool {
    mut x: i64 = 1i64
    mut y: i64 = 2i64
    let c: bool = true
    if c { x = 10i64
           y = 20i64 } else { x = 30i64
           y = 40i64 }
    return x + y == 30i64
}]] )
run_workload(wide_u64_branch 1 - [[func main() -> bool {
    mut x: u64 = 0u64
    let c: bool = true
    if c { x = 18446744073709551615u64 } else { x = 1u64 }
    return x == 18446744073709551615u64
}]] )
run_workload(signed_branch 1 - [[func main() -> bool {
    mut x: i64 = 0i64
    let c: bool = false
    if c { x = 4i64 } else { x = -1i64 }
    return x < 0i64
}]] )

# Shifts are part of the integer contract. This probe is an unsupported
# float constant: rejection happens before assembly or linking and must
# leave an existing executable untouched.
set(negative_source "${OUTPUT_DIR}/unsupported_float.cpx")
file(WRITE "${negative_source}" "func main() -> bool {\n    let x: f64 = 1.0 + 2.0\n    return true\n}\n")
set(negative_base "${OUTPUT_DIR}/unsupported_float")
set(negative_final "${negative_base}${EXE_SUFFIX}")
set(sentinel "existing executable must survive unsupported MIR\n")
file(WRITE "${negative_final}" "${sentinel}")
execute_process(COMMAND "${CASPRIX_EXE}" --mir-native-direct -O0 -o "${negative_base}" "${negative_source}"
    WORKING_DIRECTORY "${SOURCE_ROOT}"
    RESULT_VARIABLE negative_rc OUTPUT_VARIABLE negative_out ERROR_VARIABLE negative_err TIMEOUT 30)
if(negative_rc EQUAL 0)
    message(FATAL_ERROR "direct backend accepted an unsupported float instruction")
endif()
file(READ "${negative_final}" after)
if(NOT after STREQUAL sentinel)
    message(FATAL_ERROR "unsupported direct compilation changed the existing executable")
endif()
if(NOT "${negative_out}${negative_err}" MATCHES "MIR_CAPABILITY.*const\\.float")
    message(FATAL_ERROR "unsupported float rejection omitted its capability diagnostic:\n${negative_out}\n${negative_err}")
endif()
if(EXISTS "${negative_base}.asm")
    message(FATAL_ERROR "unsupported direct MIR emitted an assembly artifact")
endif()

message(STATUS "Direct MIR-native differential: 44 source workloads × 5 paths × O0/O2 passed")
