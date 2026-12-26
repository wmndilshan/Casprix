#ifndef CASPRIX_MIR_X86_64_DIRECT_H
#define CASPRIX_MIR_X86_64_DIRECT_H

#include "compiler/ir/mir.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Largest aligned frame this backend will emit. The guard page below the stack
 * is one page, so a frame must not step over it: the prologue touches every
 * MIR_X86_64_DIRECT_PAGE of a larger frame, from the top down, before it moves
 * rsp. The rest after the last probe stays below a page, as a small frame does.
 * The limit keeps the probes a short straight line of code. */
#define MIR_X86_64_DIRECT_FRAME_LIMIT 65520u
#define MIR_X86_64_DIRECT_PAGE 4096u

/* Bytes reserved below the SSA slots when the function can call
 * __casprix_arithmetic_failure. The region is the Windows x64 32-byte
 * shadow space plus alignment slack. It is included in the prologue
 * allocation and still has to fit under MIR_X86_64_DIRECT_FRAME_LIMIT.
 * Functions without a checked operation do not reserve it. */
#define MIR_X86_64_DIRECT_CALL_RESERVE 48u

/* Addressable locals sit below the SSA and PHI slots and above the
 * outgoing-call area. An alloca result is the address of that object.
 * The object is not written until a store. Fixed allocas are rejected
 * outside the entry block so a loop cannot reuse one slot as a fresh
 * dynamic allocation. */

/* The function the C startup code calls: a user main, or the function that
 * holds the top-level statements when the program has no main. */
bool mir_x86_64_direct_is_entry(const char* function_name);

bool mir_x86_64_direct_supported_object(MirType* type);
bool mir_x86_64_direct_supported_pointer(MirType* type);

/* Byte length of the SSA, PHI, and local-object region. False when an
 * allocation size, alignment, or offset overflows or is unsupported. */
bool mir_x86_64_direct_local_end(const MirFunction* func, size_t* end_out);

/* Narrow integers stay in the existing 8-byte SSA slots.
 * Signed values are stored sign-extended to 64 bits.
 * Unsigned values are stored zero-extended to 64 bits.
 * Booleans are stored as 0 or 1.
 * Arithmetic, bitwise, shift, division, remainder, and conversion
 * results are normalized to that form before they are stored.
 * Copies and phi assignments move the full 64-bit pattern. */

bool mir_x86_64_direct_needs_failure_call(const MirFunction* func);

/* Writes the 16-byte-aligned prologue size. Returns false when the
 * allocation would pass the guard-page limit or the size overflows. */
bool mir_x86_64_direct_compute_frame(size_t slot_bytes, bool reserve_call,
                                     size_t* frame_out);

/* Host integer ABI used by this build. Register arguments are ordinary
 * integer or boolean scalars. Stack arguments follow shadow_bytes.
 * incoming_stack_bias is the rbp offset of the first stack argument
 * after the callee has executed push rbp; mov rbp, rsp. */
typedef struct MirX86_64DirectAbi {
    const char* name;
    int reg_arg_count;
    const char* arg_reg[6];
    int shadow_bytes;
    int incoming_stack_bias;
} MirX86_64DirectAbi;

const MirX86_64DirectAbi* mir_x86_64_direct_host_abi(void);

/* 16-byte-aligned outgoing call area for this function, or 0 when it
 * makes no calls. Checked arithmetic keeps the historical 48-byte
 * reserve when that is larger than the ABI area. SIZE_MAX means the
 * size cannot be represented. */
size_t mir_x86_64_direct_outgoing_bytes(const MirFunction* func);

bool mir_x86_64_direct_compute_frame_with_outgoing(size_t slot_bytes,
                                                   size_t outgoing,
                                                   size_t* frame_out);

/* Emit NASM syntax for the supported scalar module. */
bool mir_x86_64_direct_emit(MirModule* module, const char* output_path,
                            FILE* diag);

#endif
