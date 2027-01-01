#include "compiler/ir/mir_x86_64_direct_internal.h"
#include "compiler/ir/mir_backend_caps.h"
#include "compiler/ir/integer_semantics.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define DIRECT_ARG0 "rcx"
#define DIRECT_ARG0_ZERO "xor ecx, ecx"
#define DIRECT_ARG1 "rdx"
#define DIRECT_ARG2 "r8"
#define DIRECT_WRITE "_write"
#else
#define DIRECT_ARG0 "rdi"
#define DIRECT_ARG0_ZERO "xor edi, edi"
#define DIRECT_ARG1 "rsi"
#define DIRECT_ARG2 "rdx"
#define DIRECT_WRITE "write"
#endif

/* Where a program goes that cannot continue, and what it says. */
enum { FAIL_ENUM, FAIL_UNREACHABLE, FAIL_NULL, FAIL_COUNT = 7 };
static const struct { const char* label; const char* message; } fail_kinds[FAIL_COUNT] = {
    [FAIL_ENUM] = { "__casprix_fail_enum", NULL },
    [FAIL_UNREACHABLE] = { "__casprix_fail_unreachable", NULL },
    [FAIL_NULL] = { "__casprix_fail_null", "Casprix runtime failure: " MIR_NULL_MESSAGE },
    { "__casprix_fail_divzero", "Casprix arithmetic failure: division by zero" },
    { "__casprix_fail_modzero", "Casprix arithmetic failure: remainder by zero" },
    { "__casprix_fail_divoverflow", "Casprix arithmetic failure: signed division overflow" },
    { "__casprix_fail_shift", "Casprix arithmetic failure: invalid shift count" },
};

typedef struct DirectEmit {
    FILE* out;
    MirModule* module;
    unsigned seq;
    bool fails[FAIL_COUNT]; /* which failure messages the program needs */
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

/* The assembler symbol of a function is its name with ".f" added, which no
 * source name, C function, register or instruction can be. Functions defined
 * elsewhere keep their name; '$' tells NASM that it is one. */
#define DIRECT_FUNCTION "%s%s%s"
#define DIRECT_FUNCTION_ARGS(name, is_extern) \
    (is_extern) ? "$" : "", (name), \
    (is_extern) || mir_x86_64_direct_is_entry(name) ? "" : ".f"

static bool label_fits(int wrote, size_t n) {
    return wrote > 0 && (size_t)wrote < n;
}

static bool block_label(char* buf, size_t n, MirFunction* func, MirBlock* block) {
    if (block == func->entry_block)
        return label_fits(mir_x86_64_direct_is_entry(func->name)
            ? snprintf(buf, n, "main")
            : snprintf(buf, n, DIRECT_FUNCTION, DIRECT_FUNCTION_ARGS(func->name, false)), n);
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
    for (int i = 0; i < FAIL_COUNT; i++)
        if (strcmp(label, fail_kinds[i].label) == 0) em->fails[i] = true;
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

/* The count of a shift if the same block says that it is a constant, or -1. */
static int64_t constant_count(const MirInst* shift) {
    for (const MirInst* def = shift->prev; def; def = def->prev)
        if (def->result == shift->as.binary.rhs)
            return def->opcode == MIR_CONST_INT ? def->as.imm_i64 : -1;
    return -1;
}

static bool emit_shift(DirectEmit* em, MirFunction* func, MirInst* inst) {
    MirType* type = inst->type;
    MirType* count_type = mir_function_value_type(func, inst->as.binary.rhs);
    unsigned width = integer_width(type);
    bool count_signed = count_type && integer_width(count_type) &&
                        !mir_type_is_unsigned(count_type);
    const int64_t count = constant_count(inst);
    unsigned id;
    const char* mnemonic = "shl";
    if (!width) return false;
    if (inst->opcode == MIR_SHR) mnemonic = "sar";
    else if (inst->opcode == MIR_USHR) mnemonic = "shr";
    if (count >= 0 && count < (int64_t)width)
        return emit_load(em->out, "rax", inst->as.binary.lhs) &&
               fprintf(em->out, "    %s rax, %d\n", mnemonic, (int)count) >= 0 &&
               emit_store_normalized(em, inst->result, type);
    id = em->seq++;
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
    unsigned src_width = src && src->kind == MIR_TYPE_BOOL ? 8 : integer_width(src);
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
    if (count < 0) return false;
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

static bool string_rodata(DirectEmit* em, const char* text, char* label, size_t label_n) {
    char chunk[128];
    const unsigned char* p = (const unsigned char*)(text ? text : "");
    unsigned id = em->seq++;
    size_t len = strlen((const char*)p);
    if ((int)snprintf(label, label_n, "cpx_str_%u", id) < 0) return false;
    if ((int)snprintf(chunk, sizeof(chunk), "%s: db ", label) < 0) return false;
    if (!append_blob(em, chunk)) return false;
    for (size_t i = 0; i < len; i++) {
        if ((int)snprintf(chunk, sizeof(chunk), "0x%02x, ", p[i]) < 0) return false;
        if (!append_blob(em, chunk)) return false;
    }
    return append_blob(em, "0\n");
}

static bool stage_reg_arg(DirectEmit* em, int slot, const char* text) {
    const MirX86_64DirectAbi* abi = mir_x86_64_direct_host_abi();
    if (!em || slot < 0 || slot >= em->marshal_slots || !text) return false;
    if (fprintf(em->out, "%s", text) < 0) return false;
    if (fprintf(em->out, "    mov qword [rbp - %u], rax\n",
                em->marshal_base + (uint32_t)slot * 8u) < 0) return false;
    (void)abi;
    return true;
}

static bool emit_runtime_call(DirectEmit* em, const char* symbol, int n_args,
                              MirValueId result) {
    const MirX86_64DirectAbi* abi = mir_x86_64_direct_host_abi();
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
        case MIR_CONST_FUNC:
            if (fprintf(em->out, "    lea rax, [rel " DIRECT_FUNCTION "]\n",
                        DIRECT_FUNCTION_ARGS(inst->as.imm_string, false)) < 0)
                return false;
            return emit_store_id(em->out, inst->result);
        case MIR_CONST_STRING: {
            char str_label[40];
            char line[96];
            if (!string_rodata(em, inst->as.imm_string, str_label, sizeof(str_label)))
                return false;
            if ((int)snprintf(line, sizeof(line), "    lea rax, [rel %s]\n", str_label) < 0)
                return false;
            if (!stage_reg_arg(em, 0, line)) return false;
            return emit_runtime_call(em, "casprix_native_str_from_cstr", 1, inst->result);
        }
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
        case MIR_LOGIC_NOT:
            return emit_load(em->out, "rax", inst->as.unary.operand) &&
                   fprintf(em->out, "    xor eax, 1\n    and eax, 1\n") >= 0 &&
                   emit_store_id(em->out, inst->result);
        case MIR_DIV: case MIR_MOD:
            return emit_divmod(em, inst);
        case MIR_SHL: case MIR_SHR: case MIR_USHR:
            return emit_shift(em, func, inst);
        case MIR_BITCAST:
            return emit_load(em->out, "rax", inst->as.unary.operand) &&
                   emit_store_id(em->out, inst->result);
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
        case MIR_UNREACHABLE:
            return emit_fail(em, fail_kinds[inst->as.trap == MIR_TRAP_ENUM ? FAIL_ENUM
                                                                          : FAIL_UNREACHABLE].label);
        case MIR_CALL:
        case MIR_CALL_INDIRECT:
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
        case MIR_METHOD_ADDR:
            /* object -> class descriptor -> method table -> slot */
            return emit_load(em->out, "rax", inst->as.gep.base) &&
                   fprintf(em->out,
                           "    mov rax, qword [rax]\n"
                           "    mov rax, qword [rax]\n"
                           "    mov rax, qword [rax + %d]\n",
                           inst->as.gep.field_index * 8) >= 0 &&
                   emit_store_id(em->out, inst->result);
        case MIR_GLOBAL_ADDR: {
            int index = mir_module_find_global(em->module, inst->as.global_name);
            if (index < 0 ||
                fprintf(em->out, "    lea rax, [rel __casprix_global_%d]\n", index) < 0)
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
                                  loaded->kind == MIR_TYPE_FUNC ||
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
                     stored->kind == MIR_TYPE_FUNC ||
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
            int heap_elem_size = 0;
            /* Trace whether base originates from MIR_ALLOC_ARRAY so untyped
             * i8* heap-array pointers use their recorded element stride while
             * stack i8 arrays keep 1-byte stride. Typed pointers (bool, i16,
             * i32, i64, ...) scale directly by mir_type_size(elem). */
            if (elem && (elem->kind == MIR_TYPE_I8 || elem->kind == MIR_TYPE_U8)) {
                MirValueId cur = inst->as.gep.base;
                for (int hops = 0; hops < 16 && cur != MIR_VALUE_NONE; hops++) {
                    MirInst* def = NULL;
                    for (MirBlock* bb = func->block_list; bb && !def; bb = bb->next_block)
                        for (MirInst* di = bb->first; di; di = di->next)
                            if (di->result == cur) { def = di; break; }
                    if (!def) break;
                    if (def->opcode == MIR_OBJ_ALLOC &&
                        def->as.obj_alloc.alloc_kind == MIR_ALLOC_ARRAY) {
                        heap_elem_size = def->as.obj_alloc.array_elem_size > 0
                            ? def->as.obj_alloc.array_elem_size : 8;
                        break;
                    }
                    if (def->opcode == MIR_COPY || def->opcode == MIR_MOVE ||
                        def->opcode == MIR_BORROW || def->opcode == MIR_BORROW_MUT) {
                        cur = def->as.transfer.source;
                        continue;
                    }
                    if (def->opcode == MIR_GET_ELEM_PTR ||
                        def->opcode == MIR_GET_FIELD_PTR) {
                        cur = def->as.gep.base;
                        continue;
                    }
                    if (def->opcode == MIR_LOAD && def->as.mem.ptr != MIR_VALUE_NONE) {
                        MirValueId found = MIR_VALUE_NONE;
                        for (MirBlock* bb = func->block_list; bb && found == MIR_VALUE_NONE; bb = bb->next_block)
                            for (MirInst* st = bb->first; st; st = st->next)
                                if (st->opcode == MIR_STORE && st->as.mem.ptr == def->as.mem.ptr) {
                                    found = st->as.mem.value;
                                    break;
                                }
                        if (found != MIR_VALUE_NONE) { cur = found; continue; }
                    }
                    break;
                }
            }
            if (heap_elem_size > 0) {
                scale = heap_elem_size;
            } else {
                if (elem && elem->kind == MIR_TYPE_ARRAY) elem = elem->as.array.elem;
                scale = elem ? mir_type_size(elem) : 0;
            }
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
            if (base && (base->kind == MIR_TYPE_REF || base->kind == MIR_TYPE_MUT_REF))
                base = base->as.ref.pointee;
            MirType* st = (base && base->kind == MIR_TYPE_PTR) ? base->as.ptr.pointee : NULL;
            size_t offset = 0;
            if (st && st->kind == MIR_TYPE_STRUCT) {
                if (!mir_direct_field_byte_offset(st, inst->as.gep.field_index, &offset)) return false;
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
            if (inst->as.gep.checked) {
                const unsigned id = em->seq++;
                if (fprintf(em->out, "    test rax, rax\n    jnz .object_%u\n", id) < 0 ||
                    !emit_fail(em, fail_kinds[FAIL_NULL].label) ||
                    fprintf(em->out, ".object_%u:\n", id) < 0) return false;
            }
            if (offset != 0 &&
                fprintf(em->out, "    add rax, %" PRIu64 "\n", (uint64_t)offset) < 0)
                return false;
            return emit_store_id(em->out, inst->result);
        }
        case MIR_OBJ_ALLOC: {
            if (inst->as.obj_alloc.alloc_kind == MIR_ALLOC_ARRAY &&
                inst->as.obj_alloc.array_elem_size > 0) {
                char line[96];
                em->saw_alloc = true;
                if ((int)snprintf(line, sizeof(line), "    mov rax, %" PRId64 "\n",
                                  inst->as.obj_alloc.array_length) < 0) return false;
                if (!stage_reg_arg(em, 0, line)) return false;
                if ((int)snprintf(line, sizeof(line), "    mov eax, %d\n",
                                  inst->as.obj_alloc.array_elem_size) < 0) return false;
                if (!stage_reg_arg(em, 1, line)) return false;
                if ((int)snprintf(line, sizeof(line), "    mov eax, %d\n",
                                  inst->as.obj_alloc.managed_elements ? 1 : 0) < 0) return false;
                if (!stage_reg_arg(em, 2, line)) return false;
                return emit_runtime_call(em, "casprix_native_array_alloc", 3, inst->result);
            }
            char name_label[40];
            char off_label[40];
            char line[96];
            if (inst->as.obj_alloc.type) {
                em->saw_alloc = true;
                snprintf(line, sizeof(line), "    lea rax, [rel __casprix_class_%d]\n",
                         inst->as.obj_alloc.type->id);
                return stage_reg_arg(em, 0, line) &&
                       emit_runtime_call(em, "casprix_native_class_new", 1, inst->result);
            }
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
        case MIR_ARC_RELEASE:
        case MIR_DROP: {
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
    const MirX86_64DirectAbi* abi = mir_x86_64_direct_host_abi();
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
    const MirX86_64DirectAbi* abi = mir_x86_64_direct_host_abi();
    bool indirect = inst->opcode == MIR_CALL_INDIRECT;
    MirFunction* callee = NULL;
    int n_args = inst->as.call.n_args;
    int regs;
    int stack;
    (void)func;
    if (!indirect) {
        if (!inst->as.call.func_name || !em->module) return false;
        callee = mir_module_find_function(em->module, inst->as.call.func_name);
        if (!callee) return false;
    }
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
    /* The target may live in an argument register, so read it first. rax is
     * neither allocatable nor an argument register. */
    if (indirect && !emit_load(em->out, "rax", inst->as.call.callee)) return false;
    for (int r = 0; r < regs; r++) {
        if (fprintf(em->out, "    mov %s, qword [rbp - %u]\n",
                    abi->arg_reg[r],
                    em->marshal_base + (uint32_t)r * 8u) < 0) return false;
    }
    if (callee && callee->is_extern) {
        int seen = 0;
        for (int i = 0; i < em->n_externs; i++) {
            if (strcmp(em->externs[i], callee->name) == 0) seen = 1;
        }
        if (!seen) {
            if (em->n_externs >= 64) return false;
            em->externs[em->n_externs++] = callee->name;
        }
    }
    if (indirect) {
        if (fprintf(em->out, "    call rax\n") < 0) return false;
    } else {
        /* A variadic C function reads the number of vector arguments from al. */
        if (callee->is_extern && fprintf(em->out, "    xor eax, eax\n") < 0) return false;
        if (fprintf(em->out, "    call " DIRECT_FUNCTION "\n",
                    DIRECT_FUNCTION_ARGS(callee->name, callee->is_extern)) < 0) return false;
    }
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

/* The message goes to stderr, after everything the program has printed. */
static bool emit_failure_runtime(FILE* out, const DirectEmit* em) {
    bool needed = false;
    for (int i = 0; i < FAIL_COUNT; i++) {
        const char* text = fail_kinds[i].message;
        if (!em->fails[i]) continue;
        if (!needed && fprintf(out, "\nextern fflush\nextern abort\nextern " DIRECT_WRITE "\n") < 0)
            return false;
        needed = true;
        if (fprintf(out, "\nsection .data\n%s_text db \"%s%s\", 10\n%s_size equ $ - %s_text\nsection .text\n"
                    "%s:\n"
                    "    lea " DIRECT_ARG1 ", [rel %s_text]\n"
                    "    mov " DIRECT_ARG2 ", %s_size\n"
                    "    call __casprix_arithmetic_failure\n"
                    "    ud2\n",
                    fail_kinds[i].label, text ? "" : "Casprix runtime failure: ",
                    text ? text : mir_trap_message(i == FAIL_ENUM ? MIR_TRAP_ENUM
                                                                  : MIR_TRAP_UNREACHABLE),
                    fail_kinds[i].label, fail_kinds[i].label, fail_kinds[i].label,
                    fail_kinds[i].label, fail_kinds[i].label) < 0)
            return false;
    }
    if (!needed) return true;
    return fprintf(out,
                   "__casprix_arithmetic_failure:\n"
                   "    push rbp\n"
                   "    mov rbp, rsp\n"
                   "    sub rsp, 48\n"
                   "    mov qword [rbp - 8], " DIRECT_ARG1 "\n"
                   "    mov qword [rbp - 16], " DIRECT_ARG2 "\n"
                   "    " DIRECT_ARG0_ZERO "\n"
                   "    call fflush\n"
                   "    mov " DIRECT_ARG0 ", 2\n"
                   "    mov " DIRECT_ARG1 ", qword [rbp - 8]\n"
                   "    mov " DIRECT_ARG2 ", qword [rbp - 16]\n"
                   "    call " DIRECT_WRITE "\n"
                   "    call abort\n"
                   "    ud2\n") >= 0;
}

/* Module variables start as zero, which is also the empty managed value: the
 * first assignment and the release at exit need no separate "initialized"
 * state. Labels are numbered so a variable can share a name with a function. */
static bool emit_module_variables(FILE* out, const MirModule* module) {
    if (module->global_count == 0) return true;
    if (fprintf(out, "\nsection .bss\n") < 0) return false;
    for (int i = 0; i < module->global_count; i++) {
        size_t size = 0;
        size_t align = 0;
        if (!mir_direct_object_measure(module->globals[i].type, 1, &size, &align) ||
            fprintf(out, "alignb %u\n__casprix_global_%d: resb %u ; %s\n",
                    (unsigned)align, i, (unsigned)size, module->globals[i].name) < 0)
            return false;
    }
    return true;
}

/* One CasprixNativeClassInfo per class (see native_class.h). It holds addresses,
 * so a position-independent image has to relocate it once at load time. */
static bool emit_classes(FILE* out, const MirModule* module) {
    if (module->class_count == 0) return true;
#if defined(_WIN32)
    if (fprintf(out, "\nsection .data align=8\n") < 0) return false;
#else
    if (fprintf(out, "\nsection .data.rel.ro progbits alloc noexec write align=8\n") < 0)
        return false;
#endif
    for (int c = 0; c < module->class_count; c++) {
        const MirClass* type = module->classes[c];
        if (type->method_count > 0) {
            fprintf(out, "align 8\n__casprix_methods_%d:\n", c);
            for (int m = 0; m < type->method_count; m++) {
                if (type->methods[m])
                    fprintf(out, "    dq " DIRECT_FUNCTION "\n",
                            DIRECT_FUNCTION_ARGS(type->methods[m], false));
                else
                    fprintf(out, "    dq 0\n");
            }
        }
        if (type->managed_count > 0) {
            fprintf(out, "align 4\n__casprix_fields_%d:\n", c);
            for (int i = 0; i < type->managed_count; i++)
                fprintf(out, "    dd %d\n", type->managed_offsets[i]);
        }
        fprintf(out, "__casprix_name_%d: db \"%s\", 0\nalign 8\n__casprix_class_%d:\n",
                c, type->name, c);
        if (type->method_count > 0) fprintf(out, "    dq __casprix_methods_%d\n", c);
        else fprintf(out, "    dq 0\n");
        fprintf(out, "    dq __casprix_name_%d\n    dd %d, %d\n", c, type->size,
                type->managed_count);
        if (type->managed_count > 0) fprintf(out, "    dq __casprix_fields_%d\n", c);
        else fprintf(out, "    dq 0\n");
        fprintf(out, "    dq 0, 0\n");
    }
    return !ferror(out);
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
    marshal = mir_direct_call_marshal_slots(func);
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
    if (!mir_direct_plan_allocated_frame(func, em->alloc, &raw_frame, em->alloca_disp)) {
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
    if (ok && !mir_x86_64_direct_is_entry(func->name)) {
        if (fprintf(out, "global " DIRECT_FUNCTION "\n",
                    DIRECT_FUNCTION_ARGS(func->name, false)) < 0) ok = false;
    }
    for (MirBlock* bb = func->block_list; ok && bb; bb = bb->next_block) {
        char label[128];
        if (!block_label(label, sizeof(label), func, bb)) {
            ok = false;
            break;
        }
        if (bb == func->entry_block) {
            ok = fprintf(out, "%s:\n    push rbp\n    mov rbp, rsp\n", label) >= 0;
            for (size_t page = MIR_X86_64_DIRECT_PAGE; ok && page <= frame_size;
                 page += MIR_X86_64_DIRECT_PAGE)
                ok = fprintf(out, "    test qword [rsp - %" PRIu64 "], rsp\n",
                             (uint64_t)page) >= 0;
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
                 mir_x86_64_direct_host_abi()->name) >= 0;
    for (int i = 0; ok && i < nfuncs; i++) {
        if (order[i]->is_extern) continue;
        ok = emit_one_function(&em, order[i]);
        if (ok) ok = fprintf(out, "\n") >= 0;
    }
    for (int i = 0; ok && i < em.n_externs; i++)
        ok = fprintf(out, "extern %s\n", em.externs[i]) >= 0;
    if (ok) ok = emit_failure_runtime(out, &em);
    if (ok) ok = emit_module_variables(out, module);
    if (ok) ok = emit_classes(out, module);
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
