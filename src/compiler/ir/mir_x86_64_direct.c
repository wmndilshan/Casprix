#include "compiler/ir/mir_x86_64_direct.h"
#include "compiler/ir/mir_backend_caps.h"
#include "compiler/ir/mir_regalloc.h"
#include "compiler/ir/integer_semantics.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define DIRECT_ARG0 "rcx"
#define DIRECT_ARG0_ZERO "xor ecx, ecx"
#else
#define DIRECT_ARG0 "rdi"
#define DIRECT_ARG0_ZERO "xor edi, edi"
#endif

typedef struct DirectEmit {
    FILE* out;
    MirModule* module;
    unsigned seq;
    bool fail_div0;
    bool fail_mod0;
    bool fail_overflow;
    bool fail_shift;
    const char* externs[64];
    int n_externs;
    size_t* alloca_disp;
    MirRegAlloc* alloc;
    uint32_t spill_base;
    uint32_t marshal_base;
    int marshal_slots;
    bool saw_alloc;
    bool saw_retain;
    bool saw_release;
    int n_classes;
    char class_blob[16384];
    size_t class_blob_len;
} DirectEmit;

static MirRegAlloc* g_emit_alloc;
static uint32_t g_phi_base;

#if defined(_WIN32)
static const MirX86_64DirectAbi DIRECT_HOST_ABI = {
    "win64", 4, {"rcx", "rdx", "r8", "r9", NULL, NULL}, 32, 48
};
#else
static const MirX86_64DirectAbi DIRECT_HOST_ABI = {
    "sysv", 6, {"rdi", "rsi", "rdx", "rcx", "r8", "r9"}, 0, 16
};
#endif

const MirX86_64DirectAbi* mir_x86_64_direct_host_abi(void) {
    return &DIRECT_HOST_ABI;
}

bool mir_x86_64_direct_needs_failure_call(const MirFunction* func) {
    if (!func) return false;
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            if (inst->opcode == MIR_DIV || inst->opcode == MIR_MOD ||
                inst->opcode == MIR_SHL || inst->opcode == MIR_SHR ||
                inst->opcode == MIR_USHR)
                return true;
        }
    }
    return false;
}

bool mir_x86_64_direct_compute_frame_with_outgoing(size_t slot_bytes,
                                                   size_t outgoing,
                                                   size_t* frame_out) {
    size_t need;
    size_t aligned;
    if (frame_out) *frame_out = 0;
    if (outgoing == SIZE_MAX || slot_bytes > SIZE_MAX - outgoing) {
        if (frame_out) *frame_out = SIZE_MAX;
        return false;
    }
    need = slot_bytes + outgoing;
    if (need > SIZE_MAX - 15u) {
        if (frame_out) *frame_out = SIZE_MAX;
        return false;
    }
    aligned = (need + 15u) & ~(size_t)15u;
    if (frame_out) *frame_out = aligned;
    return slot_bytes <= (size_t)MIR_X86_64_DIRECT_FRAME_LIMIT &&
           aligned <= (size_t)MIR_X86_64_DIRECT_FRAME_LIMIT;
}

bool mir_x86_64_direct_compute_frame(size_t slot_bytes, bool reserve_call,
                                     size_t* frame_out) {
    return mir_x86_64_direct_compute_frame_with_outgoing(
        slot_bytes,
        reserve_call ? (size_t)MIR_X86_64_DIRECT_CALL_RESERVE : 0,
        frame_out);
}

size_t mir_x86_64_direct_outgoing_bytes(const MirFunction* func) {
    const MirX86_64DirectAbi* abi = &DIRECT_HOST_ABI;
    int max_stack = 0;
    bool user_call = false;
    bool failure;
    size_t bytes;
    if (!func) return 0;
    failure = mir_x86_64_direct_needs_failure_call(func);
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            int stack;
            if (inst->opcode == MIR_OBJ_ALLOC || inst->opcode == MIR_ARC_RETAIN ||
                inst->opcode == MIR_ARC_RELEASE) {
                user_call = true;
                continue;
            }
            if (inst->opcode != MIR_CALL || inst->as.call.n_args <= abi->reg_arg_count)
                continue;
            user_call = true;
            stack = inst->as.call.n_args - abi->reg_arg_count;
            if (stack > max_stack) max_stack = stack;
        }
    }
    for (const MirBlock* bb = func->block_list; bb && !user_call; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            if (inst->opcode == MIR_CALL || inst->opcode == MIR_OBJ_ALLOC ||
                inst->opcode == MIR_ARC_RETAIN || inst->opcode == MIR_ARC_RELEASE)
                user_call = true;
        }
    }
    if (!user_call && !failure) return 0;
    if ((size_t)max_stack > (SIZE_MAX / 8u)) return SIZE_MAX;
    if ((size_t)abi->shadow_bytes > SIZE_MAX - (size_t)max_stack * 8u) return SIZE_MAX;
    bytes = (size_t)abi->shadow_bytes + (size_t)max_stack * 8u;
    if (failure && bytes < (size_t)MIR_X86_64_DIRECT_CALL_RESERVE)
        bytes = (size_t)MIR_X86_64_DIRECT_CALL_RESERVE;
    if (bytes > SIZE_MAX - 15u) return SIZE_MAX;
    if (bytes == 0) return 0;
    return (bytes + 15u) & ~(size_t)15u;
}

static bool align_up_size(size_t value, size_t align, size_t* out) {
    size_t mask;
    if (!out || align == 0 || (align & (align - 1u)) != 0) return false;
    mask = align - 1u;
    if (value > SIZE_MAX - mask) return false;
    *out = (value + mask) & ~mask;
    return true;
}

static bool object_scalar(MirType* type) {
    return type && (type->kind == MIR_TYPE_BOOL || mir_type_is_integer(type));
}

bool mir_x86_64_direct_supported_object(MirType* type) {
    int i;
    if (!type) return false;
    if (object_scalar(type)) return mir_type_size(type) > 0 && mir_type_align(type) > 0;
    /* Class values are ptr i8. A class local is an alloca of that pointer,
     * so the slot itself is a supported object. A borrow of the local is a
     * reference to the slot address, which is already a supported pointer. */
    if (type->kind == MIR_TYPE_PTR && type->as.ptr.pointee &&
        (type->as.ptr.pointee->kind == MIR_TYPE_I8 ||
         type->as.ptr.pointee->kind == MIR_TYPE_U8))
        return mir_type_size(type) > 0 && mir_type_align(type) > 0;
    if ((type->kind == MIR_TYPE_REF || type->kind == MIR_TYPE_MUT_REF) &&
        mir_x86_64_direct_supported_pointer(type->as.ref.pointee))
        return true;
    if (type->kind == MIR_TYPE_ARRAY) {
        if (type->as.array.count < 1 || !object_scalar(type->as.array.elem)) return false;
        if (mir_type_size(type->as.array.elem) <= 0) return false;
        if ((size_t)mir_type_size(type->as.array.elem) >
            SIZE_MAX / (size_t)type->as.array.count) return false;
        return true;
    }
    if (type->kind != MIR_TYPE_STRUCT || type->as.strct.n_fields < 1 ||
        !type->as.strct.fields) return false;
    for (i = 0; i < type->as.strct.n_fields; i++) {
        MirType* field = type->as.strct.fields[i];
        if (!object_scalar(field) &&
            !(field && field->kind == MIR_TYPE_ARRAY &&
              field->as.array.count >= 1 && object_scalar(field->as.array.elem)))
            return false;
    }
    return type->as.strct.size > 0 && type->as.strct.align > 0;
}

bool mir_x86_64_direct_supported_pointer(MirType* type) {
    return type && type->kind == MIR_TYPE_PTR &&
           mir_x86_64_direct_supported_object(type->as.ptr.pointee);
}

static bool object_measure(MirType* type, int count, size_t* size_out, size_t* align_out) {
    size_t bytes;
    size_t align;
    if (!mir_x86_64_direct_supported_object(type) || count < 1) return false;
    if (type->kind == MIR_TYPE_ARRAY) {
        size_t elem = (size_t)mir_type_size(type->as.array.elem);
        align = (size_t)mir_type_align(type->as.array.elem);
        if (elem == 0 || (size_t)type->as.array.count > SIZE_MAX / elem) return false;
        bytes = elem * (size_t)type->as.array.count;
    } else {
        bytes = (size_t)mir_type_size(type);
        align = (size_t)mir_type_align(type);
    }
    if (bytes == 0 || align == 0 || align > 16u || (align & (align - 1u)) != 0)
        return false;
    if (bytes > SIZE_MAX / (size_t)count) return false;
    if (size_out) *size_out = bytes * (size_t)count;
    if (align_out) *align_out = align;
    return true;
}

static int count_phis_local(const MirBlock* block) {
    int n = 0;
    for (const MirInst* inst = block ? block->first : NULL;
         inst && inst->opcode == MIR_PHI; inst = inst->next) n++;
    return n;
}

static int call_marshal_slots(const MirFunction* func) {
    const MirX86_64DirectAbi* abi = &DIRECT_HOST_ABI;
    int max_regs = 0;
    if (!func) return 0;
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            int regs;
            if (inst->opcode == MIR_OBJ_ALLOC) regs = 4;
            else if (inst->opcode == MIR_ARC_RETAIN || inst->opcode == MIR_ARC_RELEASE)
                regs = 1;
            else if (inst->opcode != MIR_CALL) continue;
            else regs = inst->as.call.n_args < abi->reg_arg_count
                ? inst->as.call.n_args : abi->reg_arg_count;
            if (regs > max_regs) max_regs = regs;
        }
    }
    return max_regs;
}

static bool plan_allocated_frame(MirFunction* func, MirRegAlloc* alloc,
                                 size_t* end_out, size_t* alloca_disp) {
    int max_phis = 0;
    int marshal;
    size_t end;
    if (end_out) *end_out = 0;
    if (!func || !alloc) return false;
    if (!mir_regalloc_run(func, alloc)) return false;
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        int n = count_phis_local(bb);
        if (n > max_phis) max_phis = n;
    }
    marshal = call_marshal_slots(func);
    if (alloc->save_count < 0 || alloc->spill_count < 0 || max_phis < 0 || marshal < 0) {
        mir_regalloc_release(alloc);
        return false;
    }
    if ((size_t)alloc->save_count > SIZE_MAX / 8u ||
        (size_t)alloc->spill_count > SIZE_MAX / 8u ||
        (size_t)max_phis > SIZE_MAX / 8u ||
        (size_t)marshal > SIZE_MAX / 8u)
        return false;
    end = ((size_t)alloc->save_count + (size_t)alloc->spill_count +
           (size_t)max_phis + (size_t)marshal) * 8u;
    for (int s = 0; s < alloc->spill_count; s++) {
        /* Spill slot s sits immediately below the callee-saved saves. */
    }
    for (MirValueId v = 1; v < alloc->n_values; v++) {
        if (alloc->loc[v].kind == MIR_LOC_SPILL) {
            uint32_t disp = (uint32_t)(alloc->save_count + 1 + alloc->loc[v].spill) * 8u;
            alloc->loc[v].disp = disp;
        }
    }
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            size_t size = 0;
            size_t align = 0;
            size_t top = 0;
            if (inst->opcode != MIR_ALLOCA) continue;
            if (bb != func->entry_block) return false;
            if (!object_measure(inst->as.alloca.alloc_type, inst->as.alloca.count,
                                &size, &align))
                return false;
            if (size > SIZE_MAX - end) return false;
            if (!align_up_size(end + size, align, &top)) return false;
            if (alloca_disp && inst->result < func->next_value_id)
                alloca_disp[inst->result] = top;
            end = top;
        }
    }
    if (end_out) *end_out = end;
    return true;
}

bool mir_x86_64_direct_local_end(const MirFunction* func, size_t* end_out) {
    MirRegAlloc alloc;
    bool ok;
    if (end_out) *end_out = 0;
    if (!func) return false;
    memset(&alloc, 0, sizeof(alloc));
    ok = plan_allocated_frame((MirFunction*)func, &alloc, end_out, NULL);
    mir_regalloc_release(&alloc);
    return ok;
}

static bool field_byte_offset(MirType* st, int index, size_t* offset_out) {
    size_t cursor = 0;
    int i;
    if (!st || st->kind != MIR_TYPE_STRUCT || index < 0 || index >= st->as.strct.n_fields)
        return false;
    for (i = 0; i <= index; i++) {
        size_t align = (size_t)mir_type_align(st->as.strct.fields[i]);
        size_t size = (size_t)mir_type_size(st->as.strct.fields[i]);
        size_t aligned = 0;
        if (!align_up_size(cursor, align, &aligned)) return false;
        if (i == index) {
            if (offset_out) *offset_out = aligned;
            return true;
        }
        if (size > SIZE_MAX - aligned) return false;
        cursor = aligned + size;
    }
    return false;
}

static bool emit_load(FILE* out, const char* reg, MirValueId value) {
    const MirLoc* loc = mir_regalloc_loc(g_emit_alloc, value);
    const char* src;
    if (!loc) return false;
    if (loc->kind == MIR_LOC_REG) {
        src = mir_regalloc_reg_name(loc->reg);
        if (!src) return false;
        if (strcmp(reg, src) == 0) return true;
        return fprintf(out, "    mov %s, %s\n", reg, src) >= 0;
    }
    if (loc->kind != MIR_LOC_SPILL || loc->disp == 0) return false;
    return fprintf(out, "    mov %s, qword [rbp - %u]\n", reg, loc->disp) >= 0;
}

static bool emit_store_id(FILE* out, MirValueId value) {
    const MirLoc* loc = mir_regalloc_loc(g_emit_alloc, value);
    const char* dst;
    if (!loc) return false;
    if (loc->kind == MIR_LOC_REG) {
        dst = mir_regalloc_reg_name(loc->reg);
        if (!dst) return false;
        if (strcmp(dst, "rax") == 0) return true;
        return fprintf(out, "    mov %s, rax\n", dst) >= 0;
    }
    if (loc->kind != MIR_LOC_SPILL || loc->disp == 0) return false;
    return fprintf(out, "    mov qword [rbp - %u], rax\n", loc->disp) >= 0;
}

static bool emit_restore_saved(FILE* out, const MirRegAlloc* alloc) {
    if (!alloc) return true;
    for (int i = alloc->save_count - 1; i >= 0; i--) {
        uint32_t disp = (uint32_t)(i + 1) * 8u;
        if (fprintf(out, "    mov %s, qword [rbp - %u]\n",
                    alloc->save_name[i], disp) < 0)
            return false;
    }
    return true;
}

static unsigned integer_width(MirType* type) {
    if (!type) return 0;
    switch (type->kind) {
        case MIR_TYPE_I8: case MIR_TYPE_U8: return 8;
        case MIR_TYPE_I16: case MIR_TYPE_U16: return 16;
        case MIR_TYPE_I32: case MIR_TYPE_U32: return 32;
        case MIR_TYPE_I64: case MIR_TYPE_U64: return 64;
        default: return 0;
    }
}

/* Force rax into the canonical slot form for this result type. */
static bool emit_normalize_rax(FILE* out, MirType* type) {
    if (!type) return false;
    switch (type->kind) {
        case MIR_TYPE_I8:  return fprintf(out, "    movsx rax, al\n") >= 0;
        case MIR_TYPE_I16: return fprintf(out, "    movsx rax, ax\n") >= 0;
        case MIR_TYPE_I32: return fprintf(out, "    movsxd rax, eax\n") >= 0;
        case MIR_TYPE_U8:  return fprintf(out, "    movzx rax, al\n") >= 0;
        case MIR_TYPE_U16: return fprintf(out, "    movzx rax, ax\n") >= 0;
        case MIR_TYPE_U32: return fprintf(out, "    mov eax, eax\n") >= 0;
        case MIR_TYPE_I64:
        case MIR_TYPE_U64:
            return true;
        case MIR_TYPE_BOOL:
            return fprintf(out, "    and eax, 1\n") >= 0;
        default:
            return false;
    }
}

static bool emit_extend_from_width(FILE* out, unsigned width, bool sign) {
    if (sign) {
        switch (width) {
            case 8:  return fprintf(out, "    movsx rax, al\n") >= 0;
            case 16: return fprintf(out, "    movsx rax, ax\n") >= 0;
            case 32: return fprintf(out, "    movsxd rax, eax\n") >= 0;
            case 64: return true;
            default: return false;
        }
    }
    switch (width) {
        case 8:  return fprintf(out, "    movzx rax, al\n") >= 0;
        case 16: return fprintf(out, "    movzx rax, ax\n") >= 0;
        case 32: return fprintf(out, "    mov eax, eax\n") >= 0;
        case 64: return true;
        default: return false;
    }
}

static const char* compare_mnemonic(MirOpcode op, bool unsig) {
    switch (op) {
        case MIR_CMP_EQ: return "sete";
        case MIR_CMP_NE: return "setne";
        case MIR_CMP_LT: return unsig ? "setb" : "setl";
        case MIR_CMP_LE: return unsig ? "setbe" : "setle";
        case MIR_CMP_GT: return unsig ? "seta" : "setg";
        case MIR_CMP_GE: return unsig ? "setae" : "setge";
        default: return NULL;
    }
}

static int count_phis(MirBlock* block) {
    int n = 0;
    for (MirInst* inst = block->first; inst && inst->opcode == MIR_PHI; inst = inst->next)
        n++;
    return n;
}

static bool label_fits(int wrote, size_t n) {
    return wrote > 0 && (size_t)wrote < n;
}

static bool block_label(char* buf, size_t n, MirFunction* func, MirBlock* block) {
    if (block == func->entry_block)
        return label_fits(snprintf(buf, n, "%s", func->name), n);
    return label_fits(snprintf(buf, n, "L%s_bb_%u", func->name, block->id), n);
}

static bool edge_label(char* buf, size_t n, MirBlock* pred, MirBlock* succ) {
    if (count_phis(succ) == 0)
        return label_fits(snprintf(buf, n, "L%s_bb_%u", succ->parent->name, succ->id), n);
    return label_fits(snprintf(buf, n, "L%s_e_%u_%u", succ->parent->name, pred->id, succ->id), n);
}

static bool emit_parallel_phi_copies(FILE* out, MirFunction* func,
                                     MirBlock* pred, MirBlock* succ,
                                     uint32_t temp_base) {
    int slot = 0;
    (void)func;
    for (MirInst* phi = succ->first; phi && phi->opcode == MIR_PHI; phi = phi->next) {
        MirValueId src = MIR_VALUE_NONE;
        for (int i = 0; i < phi->as.phi.n_edges; i++) {
            if (phi->as.phi.edges[i].block == pred) {
                src = phi->as.phi.edges[i].value;
                break;
            }
        }
        if (src == MIR_VALUE_NONE) return false;
        if (src == phi->result) continue;
        if (!emit_load(out, "rax", src)) return false;
        if (g_phi_base == 0 ||
            fprintf(out, "    mov qword [rbp - %u], rax\n",
                    g_phi_base + (uint32_t)slot * 8u) < 0) return false;
        slot++;
    }
    slot = 0;
    for (MirInst* phi = succ->first; phi && phi->opcode == MIR_PHI; phi = phi->next) {
        MirValueId src = MIR_VALUE_NONE;
        for (int i = 0; i < phi->as.phi.n_edges; i++) {
            if (phi->as.phi.edges[i].block == pred) {
                src = phi->as.phi.edges[i].value;
                break;
            }
        }
        if (src == phi->result) continue;
        if (g_phi_base == 0 ||
            fprintf(out, "    mov rax, qword [rbp - %u]\n",
                    g_phi_base + (uint32_t)slot * 8u) < 0) return false;
        if (!emit_store_id(out, phi->result)) return false;
        slot++;
    }
    return true;
}

static bool emit_edge_body(FILE* out, MirFunction* func, MirBlock* pred,
                           MirBlock* succ, uint32_t temp_base) {
    char label[64];
    char dest[64];
    if (count_phis(succ) == 0) return true;
    if (!edge_label(label, sizeof(label), pred, succ)) return false;
    if (!block_label(dest, sizeof(dest), func, succ)) return false;
    if (fprintf(out, "%s:\n", label) < 0) return false;
    if (!emit_parallel_phi_copies(out, func, pred, succ, temp_base)) return false;
    return fprintf(out, "    jmp %s\n", dest) >= 0;
}

static bool emit_jump_to_edge(FILE* out, MirFunction* func, MirBlock* pred, MirBlock* succ) {
    char label[64];
    if (count_phis(succ) == 0) {
        if (!block_label(label, sizeof(label), func, succ)) return false;
    } else if (!edge_label(label, sizeof(label), pred, succ)) {
        return false;
    }
    return fprintf(out, "    jmp %s\n", label) >= 0;
}

static bool emit_fail(DirectEmit* em, const char* label) {
    if (strcmp(label, "__casprix_fail_divzero") == 0) em->fail_div0 = true;
    else if (strcmp(label, "__casprix_fail_modzero") == 0) em->fail_mod0 = true;
    else if (strcmp(label, "__casprix_fail_divoverflow") == 0) em->fail_overflow = true;
    else em->fail_shift = true;
    return fprintf(em->out, "    jmp %s\n", label) >= 0;
}

static bool emit_store_normalized(DirectEmit* em, MirValueId result, MirType* type) {
    if (mir_x86_64_direct_supported_pointer(type))
        return emit_store_id(em->out, result);
    return emit_normalize_rax(em->out, type) && emit_store_id(em->out, result);
}

static bool emit_divmod(DirectEmit* em, MirInst* inst) {
    MirType* type = inst->type;
    unsigned width = integer_width(type);
    bool is_signed = type && !mir_type_is_unsigned(type);
    bool is_rem = inst->opcode == MIR_MOD;
    unsigned id = em->seq++;
    const char* zero_label = is_rem ? "__casprix_fail_modzero" : "__casprix_fail_divzero";
    if (!width) return false;
    if (!emit_load(em->out, "r10", inst->as.binary.lhs)) return false;
    if (!emit_load(em->out, "r11", inst->as.binary.rhs)) return false;
    if (fprintf(em->out, "    test r11, r11\n    jnz .Ldivnz_%u\n", id) < 0) return false;
    if (!emit_fail(em, zero_label)) return false;
    if (fprintf(em->out, ".Ldivnz_%u:\n", id) < 0) return false;
    if (is_signed) {
        uint64_t min_bit = width == 64 ? (UINT64_C(1) << 63) : (UINT64_C(1) << (width - 1));
        uint64_t min_bits = cpx_int_sign_extend(min_bit, width);
        if (fprintf(em->out,
                    "    mov rax, 0x%016" PRIx64 "\n"
                    "    cmp r10, rax\n"
                    "    jne .Ldivok_%u\n"
                    "    cmp r11, -1\n"
                    "    jne .Ldivok_%u\n",
                    min_bits, id, id) < 0) return false;
        if (!emit_fail(em, "__casprix_fail_divoverflow")) return false;
        if (fprintf(em->out, ".Ldivok_%u:\n", id) < 0) return false;
    }
    if (fprintf(em->out, "    mov rax, r10\n") < 0) return false;
    if (is_signed) {
        if (fprintf(em->out, "    cqo\n    idiv r11\n") < 0) return false;
    } else if (fprintf(em->out, "    xor edx, edx\n    div r11\n") < 0) {
        return false;
    }
    if (is_rem && fprintf(em->out, "    mov rax, rdx\n") < 0) return false;
    return emit_store_normalized(em, inst->result, type);
}

static bool emit_shift(DirectEmit* em, MirFunction* func, MirInst* inst) {
    MirType* type = inst->type;
    MirType* count_type = mir_function_value_type(func, inst->as.binary.rhs);
    unsigned width = integer_width(type);
    bool count_signed = count_type && integer_width(count_type) &&
                        !mir_type_is_unsigned(count_type);
    unsigned id = em->seq++;
    const char* mnemonic = "shl";
    if (!width) return false;
    if (inst->opcode == MIR_SHR) mnemonic = "sar";
    else if (inst->opcode == MIR_USHR) mnemonic = "shr";
    if (!emit_load(em->out, "r10", inst->as.binary.lhs)) return false;
    if (!emit_load(em->out, "r11", inst->as.binary.rhs)) return false;
    if (count_signed) {
        if (fprintf(em->out, "    test r11, r11\n    jns .Lshnn_%u\n", id) < 0) return false;
        if (!emit_fail(em, "__casprix_fail_shift")) return false;
        if (fprintf(em->out, ".Lshnn_%u:\n", id) < 0) return false;
    }
    if (fprintf(em->out, "    cmp r11, %u\n    jb .Lshok_%u\n", width, id) < 0) return false;
    if (!emit_fail(em, "__casprix_fail_shift")) return false;
    if (fprintf(em->out,
                ".Lshok_%u:\n"
                "    mov rcx, r11\n"
                "    mov rax, r10\n"
                "    %s rax, cl\n",
                id, mnemonic) < 0) return false;
    return emit_store_normalized(em, inst->result, type);
}

static bool emit_convert(DirectEmit* em, MirFunction* func, MirInst* inst) {
    MirType* src = mir_function_value_type(func, inst->as.unary.operand);
    unsigned src_width = integer_width(src);
    if (!src_width || !inst->type) return false;
    if (!emit_load(em->out, "rax", inst->as.unary.operand)) return false;
    if (inst->opcode == MIR_ZEXT) {
        if (!emit_extend_from_width(em->out, src_width, false)) return false;
    } else if (inst->opcode == MIR_SEXT) {
        if (!emit_extend_from_width(em->out, src_width, true)) return false;
    }
    return emit_store_normalized(em, inst->result, inst->type);
}

static bool emit_call(DirectEmit* em, MirFunction* func, MirInst* inst);

static bool note_extern(DirectEmit* em, const char* name) {
    int i;
    if (!em || !name) return false;
    for (i = 0; i < em->n_externs; i++) {
        if (strcmp(em->externs[i], name) == 0) return true;
    }
    if (em->n_externs >= 64) return false;
    em->externs[em->n_externs++] = name;
    return true;
}

static bool append_blob(DirectEmit* em, const char* text) {
    size_t n;
    if (!em || !text) return false;
    n = strlen(text);
    if (n > sizeof(em->class_blob) - em->class_blob_len - 1u) return false;
    memcpy(em->class_blob + em->class_blob_len, text, n + 1u);
    em->class_blob_len += n;
    return true;
}

static bool class_rodata(DirectEmit* em, MirInst* inst, char* name_label, size_t name_n,
                         char* off_label, size_t off_n) {
    char chunk[512];
    const char* cls;
    int count;
    int i;
    unsigned id;
    if (!inst || !name_label || !off_label) return false;
    cls = inst->as.obj_alloc.class_name ? inst->as.obj_alloc.class_name : "Object";
    count = inst->as.obj_alloc.managed_field_count;
    if (count < 0 || count > 64) return false;
    id = em->seq++;
    if ((int)snprintf(name_label, name_n, "cpx_cls_name_%u", id) < 0) return false;
    if ((int)snprintf(off_label, off_n, "cpx_cls_off_%u", id) < 0) return false;
    if ((int)snprintf(chunk, sizeof(chunk), "%s: db \"%s\", 0\n", name_label, cls) < 0)
        return false;
    if (!append_blob(em, chunk)) return false;
    if (count == 0) {
        off_label[0] = '\0';
        return true;
    }
    if ((int)snprintf(chunk, sizeof(chunk), "align 4\n%s:\n", off_label) < 0) return false;
    if (!append_blob(em, chunk)) return false;
    for (i = 0; i < count; i++) {
        if ((int)snprintf(chunk, sizeof(chunk), "    dd %d\n",
                          inst->as.obj_alloc.managed_offsets[i]) < 0)
            return false;
        if (!append_blob(em, chunk)) return false;
    }
    em->n_classes++;
    return true;
}

static bool stage_reg_arg(DirectEmit* em, int slot, const char* text) {
    const MirX86_64DirectAbi* abi = &DIRECT_HOST_ABI;
    if (!em || slot < 0 || slot >= em->marshal_slots || !text) return false;
    if (fprintf(em->out, "%s", text) < 0) return false;
    if (fprintf(em->out, "    mov qword [rbp - %u], rax\n",
                em->marshal_base + (uint32_t)slot * 8u) < 0) return false;
    (void)abi;
    return true;
}

static bool emit_runtime_call(DirectEmit* em, const char* symbol, int n_args,
                              MirValueId result) {
    const MirX86_64DirectAbi* abi = &DIRECT_HOST_ABI;
    int i;
    if (!note_extern(em, symbol)) return false;
    if (n_args > abi->reg_arg_count || n_args > em->marshal_slots) return false;
    for (i = 0; i < n_args; i++) {
        if (fprintf(em->out, "    mov %s, qword [rbp - %u]\n",
                    abi->arg_reg[i],
                    em->marshal_base + (uint32_t)i * 8u) < 0) return false;
    }
    if (fprintf(em->out, "    call %s\n", symbol) < 0) return false;
    if (result == MIR_VALUE_NONE) return true;
    return emit_store_id(em->out, result);
}

static bool emit_instruction(DirectEmit* em, MirFunction* func, MirInst* inst) {
    const char* mnemonic;
    MirType* lhs_type;

    switch (inst->opcode) {
        case MIR_NOP:
        case MIR_DEBUGLOC:
        case MIR_PHI:
            return true;
        case MIR_CONST_INT: {
            unsigned width = integer_width(inst->type);
            uint64_t bits;
            if (!width) return false;
            bits = cpx_int_normalize(cpx_int_i64_to_bits(inst->as.imm_i64), width,
                                     !mir_type_is_unsigned(inst->type));
            if (fprintf(em->out, "    mov rax, 0x%016" PRIx64 "\n", bits) < 0) return false;
            return emit_store_id(em->out, inst->result);
        }
        case MIR_CONST_BOOL:
            if (fprintf(em->out, "    mov eax, %u\n", inst->as.imm_bool ? 1u : 0u) < 0)
                return false;
            return emit_store_id(em->out, inst->result);
        case MIR_CONST_NULL:
            if (fprintf(em->out, "    xor eax, eax\n") < 0) return false;
            return emit_store_id(em->out, inst->result);
        case MIR_COPY:
        case MIR_MOVE:
        case MIR_BORROW:
        case MIR_BORROW_MUT:
            /* MOVE transfers the pointer bits. The source slot was already
             * cleared by lowering when the move came from an owned local.
             * BORROW copies the place address and does not retain. */
            return emit_load(em->out, "rax", inst->as.transfer.source) &&
                   emit_store_id(em->out, inst->result);
        case MIR_ADD: case MIR_SUB: case MIR_MUL:
        case MIR_BAND: case MIR_BOR: case MIR_BXOR:
            if (!emit_load(em->out, "rax", inst->as.binary.lhs)) return false;
            switch (inst->opcode) {
                case MIR_ADD: mnemonic = "add"; break;
                case MIR_SUB: mnemonic = "sub"; break;
                case MIR_MUL: mnemonic = "imul"; break;
                case MIR_BAND: mnemonic = "and"; break;
                case MIR_BOR: mnemonic = "or"; break;
                default: mnemonic = "xor"; break;
            }
            if (!emit_load(em->out, "r11", inst->as.binary.rhs)) return false;
            if (fprintf(em->out, "    %s rax, r11\n", mnemonic) < 0)
                return false;
            return emit_store_normalized(em, inst->result, inst->type);
        case MIR_NEG: case MIR_BNOT:
            if (!emit_load(em->out, "rax", inst->as.unary.operand)) return false;
            if (fprintf(em->out, "    %s rax\n", inst->opcode == MIR_NEG ? "neg" : "not") < 0)
                return false;
            return emit_store_normalized(em, inst->result, inst->type);
        case MIR_DIV: case MIR_MOD:
            return emit_divmod(em, inst);
        case MIR_SHL: case MIR_SHR: case MIR_USHR:
            return emit_shift(em, func, inst);
        case MIR_ZEXT: case MIR_SEXT: case MIR_TRUNC:
            return emit_convert(em, func, inst);
        case MIR_CMP_EQ: case MIR_CMP_NE: case MIR_CMP_LT:
        case MIR_CMP_LE: case MIR_CMP_GT: case MIR_CMP_GE:
            if (!emit_load(em->out, "rax", inst->as.binary.lhs)) return false;
            if (!emit_load(em->out, "r11", inst->as.binary.rhs)) return false;
            if (fprintf(em->out, "    cmp rax, r11\n") < 0)
                return false;
            lhs_type = mir_function_value_type(func, inst->as.binary.lhs);
            mnemonic = compare_mnemonic(inst->opcode,
                                        lhs_type && mir_type_is_unsigned(lhs_type));
            if (!mnemonic || fprintf(em->out, "    %s al\n    movzx eax, al\n", mnemonic) < 0)
                return false;
            return emit_store_id(em->out, inst->result);
        case MIR_RET:
            if (!emit_load(em->out, "rax", inst->as.ret.value)) return false;
            if (inst->as.ret.value &&
                mir_function_value_type(func, inst->as.ret.value) &&
                mir_function_value_type(func, inst->as.ret.value)->kind == MIR_TYPE_BOOL) {
                if (fprintf(em->out, "    movzx eax, al\n") < 0) return false;
            }
            if (!emit_restore_saved(em->out, em->alloc)) return false;
            return fprintf(em->out, "    mov rsp, rbp\n    pop rbp\n    ret\n") >= 0;
        case MIR_RET_VOID:
            if (fprintf(em->out, "    xor eax, eax\n") < 0) return false;
            if (!emit_restore_saved(em->out, em->alloc)) return false;
            return fprintf(em->out, "    mov rsp, rbp\n    pop rbp\n    ret\n") >= 0;
        case MIR_CALL:
            return emit_call(em, func, inst);
        case MIR_ALLOCA: {
            size_t disp;
            if (!em->alloca_disp || inst->result >= func->next_value_id) return false;
            disp = em->alloca_disp[inst->result];
            if (disp == 0 || disp > 2147483647u) return false;
            if (fprintf(em->out, "    lea rax, [rbp - %" PRIu64 "]\n", (uint64_t)disp) < 0)
                return false;
            return emit_store_id(em->out, inst->result);
        }
        case MIR_LOAD: {
            MirType* loaded = inst->type;
            if (!emit_load(em->out, "rax", inst->as.mem.ptr)) return false;
            if (loaded && loaded->kind == MIR_TYPE_BOOL) {
                if (fprintf(em->out, "    movzx eax, byte [rax]\n    and eax, 1\n") < 0)
                    return false;
            } else if (loaded && loaded->kind == MIR_TYPE_I8) {
                if (fprintf(em->out, "    movsx rax, byte [rax]\n") < 0) return false;
            } else if (loaded && loaded->kind == MIR_TYPE_U8) {
                if (fprintf(em->out, "    movzx rax, byte [rax]\n") < 0) return false;
            } else if (loaded && loaded->kind == MIR_TYPE_I16) {
                if (fprintf(em->out, "    movsx rax, word [rax]\n") < 0) return false;
            } else if (loaded && loaded->kind == MIR_TYPE_U16) {
                if (fprintf(em->out, "    movzx rax, word [rax]\n") < 0) return false;
            } else if (loaded && loaded->kind == MIR_TYPE_I32) {
                if (fprintf(em->out, "    movsxd rax, dword [rax]\n") < 0) return false;
            } else if (loaded && loaded->kind == MIR_TYPE_U32) {
                if (fprintf(em->out, "    mov eax, dword [rax]\n") < 0) return false;
            } else if (loaded && (loaded->kind == MIR_TYPE_I64 || loaded->kind == MIR_TYPE_U64 ||
                                  mir_x86_64_direct_supported_pointer(loaded))) {
                if (fprintf(em->out, "    mov rax, qword [rax]\n") < 0) return false;
            } else {
                return false;
            }
            return emit_store_id(em->out, inst->result);
        }
        case MIR_STORE: {
            MirType* stored = mir_function_value_type(func, inst->as.mem.value);
            const char* width = "qword";
            if (!emit_load(em->out, "r10", inst->as.mem.ptr)) return false;
            if (!emit_load(em->out, "rax", inst->as.mem.value)) return false;
            if (!stored) return false;
            if (stored->kind == MIR_TYPE_BOOL) {
                if (fprintf(em->out, "    and eax, 1\n    mov byte [r10], al\n") < 0)
                    return false;
                return true;
            }
            if (stored->kind == MIR_TYPE_I8 || stored->kind == MIR_TYPE_U8) width = "byte";
            else if (stored->kind == MIR_TYPE_I16 || stored->kind == MIR_TYPE_U16) width = "word";
            else if (stored->kind == MIR_TYPE_I32 || stored->kind == MIR_TYPE_U32) width = "dword";
            else if (stored->kind == MIR_TYPE_I64 || stored->kind == MIR_TYPE_U64 ||
                     mir_x86_64_direct_supported_pointer(stored)) width = "qword";
            else return false;
            if (stored->kind == MIR_TYPE_I8 || stored->kind == MIR_TYPE_U8) {
                return fprintf(em->out, "    mov %s [r10], al\n", width) >= 0;
            }
            if (stored->kind == MIR_TYPE_I16 || stored->kind == MIR_TYPE_U16) {
                return fprintf(em->out, "    mov %s [r10], ax\n", width) >= 0;
            }
            if (stored->kind == MIR_TYPE_I32 || stored->kind == MIR_TYPE_U32) {
                return fprintf(em->out, "    mov %s [r10], eax\n", width) >= 0;
            }
            return fprintf(em->out, "    mov %s [r10], rax\n", width) >= 0;
        }
        case MIR_GET_ELEM_PTR: {
            MirType* base = mir_function_value_type(func, inst->as.gep.base);
            MirType* elem = (base && base->kind == MIR_TYPE_PTR) ? base->as.ptr.pointee : NULL;
            int scale;
            if (elem && elem->kind == MIR_TYPE_ARRAY) elem = elem->as.array.elem;
            scale = elem ? mir_type_size(elem) : 0;
            if (scale < 1) return false;
            if (!emit_load(em->out, "r10", inst->as.gep.base)) return false;
            if (!emit_load(em->out, "rax", inst->as.gep.index)) return false;
            if (scale != 1 &&
                fprintf(em->out, "    imul rax, rax, %d\n", scale) < 0) return false;
            if (fprintf(em->out, "    add rax, r10\n") < 0) return false;
            return emit_store_id(em->out, inst->result);
        }
        case MIR_GET_FIELD_PTR: {
            MirType* base = mir_function_value_type(func, inst->as.gep.base);
            MirType* st = (base && base->kind == MIR_TYPE_PTR) ? base->as.ptr.pointee : NULL;
            size_t offset = 0;
            if (st && st->kind == MIR_TYPE_STRUCT) {
                if (!field_byte_offset(st, inst->as.gep.field_index, &offset)) return false;
                if (offset > (size_t)st->as.strct.size) return false;
            } else if (st && (st->kind == MIR_TYPE_I8 || st->kind == MIR_TYPE_U8) &&
                       inst->as.gep.field_index >= 0) {
                /* Class objects are pointer-to-i8. Field index is the
                 * byte offset divided by 8, matching the CVM convention. */
                if ((size_t)inst->as.gep.field_index > SIZE_MAX / 8u) return false;
                offset = (size_t)inst->as.gep.field_index * 8u;
            } else {
                return false;
            }
            if (!emit_load(em->out, "rax", inst->as.gep.base)) return false;
            if (offset != 0 &&
                fprintf(em->out, "    add rax, %" PRIu64 "\n", (uint64_t)offset) < 0)
                return false;
            return emit_store_id(em->out, inst->result);
        }
        case MIR_OBJ_ALLOC: {
            char name_label[40];
            char off_label[40];
            char line[96];
            int count = inst->as.obj_alloc.managed_field_count;
            em->saw_alloc = true;
            if (!class_rodata(em, inst, name_label, sizeof(name_label),
                              off_label, sizeof(off_label))) return false;
            if ((int)snprintf(line, sizeof(line), "    mov eax, %d\n",
                              inst->as.obj_alloc.size) < 0) return false;
            if (!stage_reg_arg(em, 0, line)) return false;
            if ((int)snprintf(line, sizeof(line), "    mov eax, %d\n", count) < 0)
                return false;
            if (!stage_reg_arg(em, 1, line)) return false;
            if (count > 0) {
                if ((int)snprintf(line, sizeof(line), "    lea rax, [rel %s]\n", off_label) < 0)
                    return false;
            } else if ((int)snprintf(line, sizeof(line), "    xor eax, eax\n") < 0) {
                return false;
            }
            if (!stage_reg_arg(em, 2, line)) return false;
            if ((int)snprintf(line, sizeof(line), "    lea rax, [rel %s]\n", name_label) < 0)
                return false;
            if (!stage_reg_arg(em, 3, line)) return false;
            return emit_runtime_call(em, "casprix_native_obj_alloc", 4, inst->result);
        }
        case MIR_ARC_RETAIN:
        case MIR_ARC_RELEASE: {
            const char* symbol = inst->opcode == MIR_ARC_RETAIN
                ? "casprix_native_arc_retain" : "casprix_native_arc_release";
            if (inst->opcode == MIR_ARC_RETAIN) em->saw_retain = true;
            else em->saw_release = true;
            if (!emit_load(em->out, "rax", inst->as.refop.ptr)) return false;
            if (em->marshal_slots < 1) return false;
            if (fprintf(em->out, "    mov qword [rbp - %u], rax\n", em->marshal_base) < 0)
                return false;
            return emit_runtime_call(em, symbol, 1, MIR_VALUE_NONE);
        }
        default:
            return false;
    }
}

static bool emit_normalize_param(FILE* out, MirType* type) {
    if (!type) return false;
    if (mir_x86_64_direct_supported_pointer(type)) return true;
    if (type->kind == MIR_TYPE_BOOL)
        return fprintf(out, "    and eax, 1\n") >= 0;
    return emit_normalize_rax(out, type);
}

static bool emit_param_spills(FILE* out, MirFunction* func) {
    const MirX86_64DirectAbi* abi = &DIRECT_HOST_ABI;
    for (int i = 0; i < func->param_count; i++) {
        MirParam* param = &func->params[i];
        if (i < abi->reg_arg_count) {
            if (fprintf(out, "    mov rax, %s\n", abi->arg_reg[i]) < 0) return false;
        } else if (fprintf(out, "    mov rax, qword [rbp + %d]\n",
                           abi->incoming_stack_bias + (i - abi->reg_arg_count) * 8) < 0) {
            return false;
        }
        if (!emit_normalize_param(out, param->type)) return false;
        if (!emit_store_id(out, param->value_id)) return false;
    }
    return true;
}

static bool emit_call(DirectEmit* em, MirFunction* func, MirInst* inst) {
    const MirX86_64DirectAbi* abi = &DIRECT_HOST_ABI;
    MirFunction* callee;
    int n_args = inst->as.call.n_args;
    int regs;
    int stack;
    (void)func;
    if (!inst->as.call.func_name || !em->module) return false;
    callee = mir_module_find_function(em->module, inst->as.call.func_name);
    if (!callee) return false;
    regs = n_args < abi->reg_arg_count ? n_args : abi->reg_arg_count;
    stack = n_args - regs;
    for (int s = 0; s < stack; s++) {
        if (!emit_load(em->out, "r10", inst->as.call.args[regs + s])) return false;
        if (fprintf(em->out, "    mov qword [rsp + %d], r10\n",
                    abi->shadow_bytes + s * 8) < 0) return false;
    }
    /* Stage register arguments before writing ABI registers. r8 and r9
     * are both allocatable and argument registers, so a later argument
     * can still be sitting in a register an earlier move would clobber. */
    if (regs > 0 && (em->marshal_base == 0 || regs > em->marshal_slots)) return false;
    for (int r = 0; r < regs; r++) {
        if (!emit_load(em->out, "rax", inst->as.call.args[r])) return false;
        if (fprintf(em->out, "    mov qword [rbp - %u], rax\n",
                    em->marshal_base + (uint32_t)r * 8u) < 0) return false;
    }
    for (int r = 0; r < regs; r++) {
        if (fprintf(em->out, "    mov %s, qword [rbp - %u]\n",
                    abi->arg_reg[r],
                    em->marshal_base + (uint32_t)r * 8u) < 0) return false;
    }
    if (callee->is_extern) {
        int seen = 0;
        for (int i = 0; i < em->n_externs; i++) {
            if (strcmp(em->externs[i], callee->name) == 0) seen = 1;
        }
        if (!seen) {
            if (em->n_externs >= 64) return false;
            em->externs[em->n_externs++] = callee->name;
        }
    }
    if (fprintf(em->out, "    call %s\n", callee->name) < 0) return false;
    if (inst->result == MIR_VALUE_NONE) return true;
    return emit_store_normalized(em, inst->result, inst->type);
}

static bool emit_terminator(DirectEmit* em, MirFunction* func, MirBlock* block, MirInst* inst,
                            uint32_t temp_base) {
    if (inst->opcode == MIR_BR) {
        if (!emit_jump_to_edge(em->out, func, block, inst->as.br.target)) return false;
        return emit_edge_body(em->out, func, block, inst->as.br.target, temp_base);
    }
    if (inst->opcode == MIR_CONDBR) {
        char true_label[128];
        char false_label[128];
        MirBlock* t = inst->as.condbr.true_bb;
        MirBlock* f = inst->as.condbr.false_bb;
        if (!emit_load(em->out, "rax", inst->as.condbr.cond)) return false;
        if (count_phis(t) == 0) {
            if (!block_label(true_label, sizeof(true_label), func, t)) return false;
        } else if (!edge_label(true_label, sizeof(true_label), block, t)) {
            return false;
        }
        if (count_phis(f) == 0) {
            if (!block_label(false_label, sizeof(false_label), func, f)) return false;
        } else if (!edge_label(false_label, sizeof(false_label), block, f)) {
            return false;
        }
        if (fprintf(em->out, "    test rax, rax\n    jnz %s\n    jmp %s\n",
                    true_label, false_label) < 0) return false;
        if (!emit_edge_body(em->out, func, block, t, temp_base)) return false;
        return emit_edge_body(em->out, func, block, f, temp_base);
    }
    return emit_instruction(em, func, inst);
}

static bool emit_fail_stub(FILE* out, const char* label, const char* symbol) {
    return fprintf(out,
                   "%s:\n"
                   "    lea %s, [rel %s]\n"
                   "    call __casprix_arithmetic_failure\n"
                   "    ud2\n",
                   label, DIRECT_ARG0, symbol) >= 0;
}

static bool emit_failure_runtime(FILE* out, const DirectEmit* em) {
    if (!em->fail_div0 && !em->fail_mod0 && !em->fail_overflow && !em->fail_shift)
        return true;
    if (fprintf(out, "\nsection .data\n") < 0) return false;
    if (em->fail_div0 &&
        fprintf(out, "__casprix_err_divzero db \"Casprix arithmetic failure: division by zero\", 0\n") < 0)
        return false;
    if (em->fail_mod0 &&
        fprintf(out, "__casprix_err_modzero db \"Casprix arithmetic failure: remainder by zero\", 0\n") < 0)
        return false;
    if (em->fail_overflow &&
        fprintf(out, "__casprix_err_divoverflow db \"Casprix arithmetic failure: signed division overflow\", 0\n") < 0)
        return false;
    if (em->fail_shift &&
        fprintf(out, "__casprix_err_shift db \"Casprix arithmetic failure: invalid shift count\", 0\n") < 0)
        return false;
    if (fprintf(out,
                "\nsection .text\n"
                "extern puts\nextern fflush\nextern abort\n") < 0) return false;
    if (em->fail_div0 && !emit_fail_stub(out, "__casprix_fail_divzero", "__casprix_err_divzero"))
        return false;
    if (em->fail_mod0 && !emit_fail_stub(out, "__casprix_fail_modzero", "__casprix_err_modzero"))
        return false;
    if (em->fail_overflow &&
        !emit_fail_stub(out, "__casprix_fail_divoverflow", "__casprix_err_divoverflow"))
        return false;
    if (em->fail_shift && !emit_fail_stub(out, "__casprix_fail_shift", "__casprix_err_shift"))
        return false;
    if (fprintf(out,
                "__casprix_arithmetic_failure:\n"
                "    push rbp\n"
                "    mov rbp, rsp\n") < 0) return false;
#if defined(_WIN32)
    if (fprintf(out, "    sub rsp, 32\n") < 0) return false;
#endif
    return fprintf(out,
                   "    call puts\n"
                   "    %s\n"
                   "    call fflush\n"
                   "    call abort\n"
                   "    ud2\n",
                   DIRECT_ARG0_ZERO) >= 0;
}

static bool emit_one_function(DirectEmit* em, MirFunction* func) {
    FILE* out = em->out;
    size_t raw_frame;
    size_t frame_size = 0;
    size_t outgoing;
    int max_phis = 0;
    int marshal;
    uint32_t temp_base;
    bool ok = true;
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        int n = count_phis(bb);
        if (n > max_phis) max_phis = n;
    }
    marshal = call_marshal_slots(func);
    temp_base = func->next_value_id;
    if (temp_base > UINT32_MAX - (uint32_t)max_phis) return false;
    if ((size_t)max_phis > (SIZE_MAX / 8u) ||
        (size_t)temp_base > (SIZE_MAX / 8u) - (size_t)max_phis) return false;
    em->alloc = (MirRegAlloc*)calloc(1, sizeof(MirRegAlloc));
    if (!em->alloc) return false;
    if (func->next_value_id > 0) {
        em->alloca_disp = (size_t*)calloc(func->next_value_id, sizeof(size_t));
        if (!em->alloca_disp) {
            mir_regalloc_release(em->alloc);
            free(em->alloc);
            em->alloc = NULL;
            return false;
        }
    }
    if (!plan_allocated_frame(func, em->alloc, &raw_frame, em->alloca_disp)) {
        free(em->alloca_disp);
        em->alloca_disp = NULL;
        mir_regalloc_release(em->alloc);
        free(em->alloc);
        em->alloc = NULL;
        return false;
    }
    g_emit_alloc = em->alloc;
    g_phi_base = (uint32_t)(em->alloc->save_count + em->alloc->spill_count + 1) * 8u;
    em->marshal_slots = marshal;
    em->marshal_base = marshal > 0
        ? (uint32_t)(em->alloc->save_count + em->alloc->spill_count + max_phis + 1) * 8u
        : 0;
    (void)temp_base;
    outgoing = mir_x86_64_direct_outgoing_bytes(func);
    if (!mir_x86_64_direct_compute_frame_with_outgoing(raw_frame, outgoing, &frame_size))
        ok = false;
    if (ok && strcmp(func->name, "main") != 0) {
        if (fprintf(out, "global %s\n", func->name) < 0) ok = false;
    }
    for (MirBlock* bb = func->block_list; ok && bb; bb = bb->next_block) {
        char label[128];
        if (!block_label(label, sizeof(label), func, bb)) {
            ok = false;
            break;
        }
        if (bb == func->entry_block) {
            ok = fprintf(out, "%s:\n    push rbp\n    mov rbp, rsp\n", label) >= 0;
            if (ok && frame_size)
                ok = fprintf(out, "    sub rsp, %" PRIu64 "\n", (uint64_t)frame_size) >= 0;
            for (int s = 0; ok && em->alloc && s < em->alloc->save_count; s++) {
                ok = fprintf(out, "    mov qword [rbp - %u], %s\n",
                             (unsigned)(s + 1) * 8u, em->alloc->save_name[s]) >= 0;
            }
            if (ok) ok = emit_param_spills(out, func);
        } else {
            ok = fprintf(out, "%s:\n", label) >= 0;
        }
        for (MirInst* inst = bb->first; ok && inst; inst = inst->next) {
            if (inst->opcode == MIR_BR || inst->opcode == MIR_CONDBR ||
                inst->opcode == MIR_RET || inst->opcode == MIR_RET_VOID) {
                ok = emit_terminator(em, func, bb, inst, temp_base);
                break;
            }
            ok = emit_instruction(em, func, inst);
        }
    }
    free(em->alloca_disp);
    em->alloca_disp = NULL;
    if (em->alloc) {
        mir_regalloc_release(em->alloc);
        free(em->alloc);
        em->alloc = NULL;
    }
    g_emit_alloc = NULL;
    g_phi_base = 0;
    em->marshal_base = 0;
    em->marshal_slots = 0;
    return ok;
}

bool mir_x86_64_direct_emit(MirModule* module, const char* output_path,
                            FILE* diag) {
    FILE* out;
    DirectEmit em;
    MirFunction** order = NULL;
    int nfuncs = 0;
    int cursor;
    bool ok = true;

    if (!diag) diag = stderr;
    if (!module || !output_path ||
        !mir_x86_64_direct_validate(module, diag)) return false;
    for (MirFunction* f = module->func_list; f; f = f->next_func) nfuncs++;
    order = (MirFunction**)calloc((size_t)nfuncs, sizeof(*order));
    if (!order) {
        fprintf(diag, "MIR_X86_64_DIRECT: unable to allocate function order\n");
        return false;
    }
    cursor = nfuncs;
    for (MirFunction* f = module->func_list; f; f = f->next_func)
        order[--cursor] = f;

    out = fopen(output_path, "wb");
    if (!out) {
        free(order);
        fprintf(diag, "MIR_X86_64_DIRECT: cannot open output '%s'\n", output_path);
        return false;
    }
    memset(&em, 0, sizeof(em));
    em.out = out;
    em.module = module;

    ok = fprintf(out,
                 "; direct MIR x86-64 (stack SSA, edge phi copies)\n"
                 "; narrow signed slots are sign-extended; unsigned slots are zero-extended\n"
                 "; host integer ABI: %s\n"
                 "bits 64\nsection .text\nglobal main\n\n",
                 DIRECT_HOST_ABI.name) >= 0;
    for (int i = 0; ok && i < nfuncs; i++) {
        if (order[i]->is_extern) continue;
        ok = emit_one_function(&em, order[i]);
        if (ok) ok = fprintf(out, "\n") >= 0;
    }
    for (int i = 0; ok && i < em.n_externs; i++)
        ok = fprintf(out, "extern %s\n", em.externs[i]) >= 0;
    if (ok) ok = emit_failure_runtime(out, &em);
    if (ok && em.class_blob_len > 0) {
        ok = fprintf(out, "\nsection .rodata\n%s", em.class_blob) >= 0;
    }
#if !defined(_WIN32)
    if (ok) ok = fprintf(out, "\nsection .note.GNU-stack noalloc noexec nowrite progbits\n") >= 0;
#endif
    if (ok) ok = fprintf(out, "\n") >= 0;
    if (fflush(out) != 0 || ferror(out)) ok = false;
    if (fclose(out) != 0) ok = false;
    free(order);
    if (!ok) {
        fprintf(diag, "MIR_X86_64_DIRECT: failed while writing '%s'\n", output_path);
        remove(output_path);
    }
    return ok;
}
