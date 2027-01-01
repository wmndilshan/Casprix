#include "mir_backend.h"
#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    FILE* out;
    MirModule* module;
    MirFunction* current_func;
    MirBlock* current_block;
    bool had_error;
    const char* entry; /* The C function that starts the program, or NULL */
    bool uses_managed;
    unsigned alloc_seq;
    int stores_written; /* Coming stores that a table has done already */
} CBackendData;

static bool c_module_uses_managed(MirModule* module) {
    MirFunction* func;
    if (!module) return false;
    for (func = module->func_list; func; func = func->next_func) {
        MirBlock* block;
        for (block = func->block_list; block; block = block->next_block) {
            MirInst* inst;
            for (inst = block->first; inst; inst = inst->next) {
                switch (inst->opcode) {
                    case MIR_OBJ_ALLOC:
                    case MIR_CONST_STRING:
                    case MIR_ARC_RETAIN:
                    case MIR_ARC_RELEASE:
                    case MIR_DROP:
                        return true;
                    default:
                        break;
                }
            }
        }
    }
    return false;
}

static bool c_is_pointer_like(MirType* type) {
    if (!type) return false;

    switch (type->kind) {
        case MIR_TYPE_PTR:
        case MIR_TYPE_REF:
        case MIR_TYPE_MUT_REF:
        case MIR_TYPE_FUNC:
        case MIR_TYPE_STRUCT:
        case MIR_TYPE_ARRAY:
        case MIR_TYPE_SLICE:
        case MIR_TYPE_AGGREGATE:
            return true;
        default:
            return false;
    }
}

static void c_type_name(MirType* type, char* buf, size_t buf_size) {
    if (!type) {
        snprintf(buf, buf_size, "void");
        return;
    }

    switch (type->kind) {
        case MIR_TYPE_VOID:  snprintf(buf, buf_size, "void"); break;
        case MIR_TYPE_BOOL:  snprintf(buf, buf_size, "bool"); break;
        case MIR_TYPE_I8:    snprintf(buf, buf_size, "int8_t"); break;
        case MIR_TYPE_I16:   snprintf(buf, buf_size, "int16_t"); break;
        case MIR_TYPE_I32:   snprintf(buf, buf_size, "int32_t"); break;
        case MIR_TYPE_I64:   snprintf(buf, buf_size, "int64_t"); break;
        case MIR_TYPE_U8:    snprintf(buf, buf_size, "uint8_t"); break;
        case MIR_TYPE_U16:   snprintf(buf, buf_size, "uint16_t"); break;
        case MIR_TYPE_U32:   snprintf(buf, buf_size, "uint32_t"); break;
        case MIR_TYPE_U64:   snprintf(buf, buf_size, "uint64_t"); break;
        case MIR_TYPE_F32:   snprintf(buf, buf_size, "float"); break;
        case MIR_TYPE_F64:   snprintf(buf, buf_size, "double"); break;
        case MIR_TYPE_FUNC:  snprintf(buf, buf_size, "void*"); break;
        default:             snprintf(buf, buf_size, "void*"); break;
    }
}

static void c_global_symbol_name(MirModule* module, const char* name,
                                 char* buf, size_t buf_size) {
    int idx = mir_module_find_global(module, name);
    size_t pos;

    if (idx < 0) idx = 0;

    pos = (size_t)snprintf(buf, buf_size, "cpx_g_%d_", idx);
    if (pos >= buf_size) {
        buf[buf_size - 1] = '\0';
        return;
    }

    while (*name && pos + 1 < buf_size) {
        unsigned char ch = (unsigned char)*name++;
        buf[pos++] = (char)(isalnum(ch) || ch == '_' ? ch : '_');
    }
    buf[pos] = '\0';
}

static void c_emit_global_decls(FILE* out, MirModule* module) {
    for (int i = 0; i < module->global_count; i++) {
        char type_buf[64];
        char symbol_buf[128];
        MirType* type = module->globals[i].type;

        c_type_name(type, type_buf, sizeof(type_buf));
        c_global_symbol_name(module, module->globals[i].name, symbol_buf, sizeof(symbol_buf));

        if (c_is_pointer_like(type)) {
            fprintf(out, "static %s %s = NULL;\n", type_buf, symbol_buf);
        } else if (type && type->kind == MIR_TYPE_BOOL) {
            fprintf(out, "static bool %s = false;\n", symbol_buf);
        } else {
            fprintf(out, "static %s %s = 0;\n", type_buf, symbol_buf);
        }
    }

    if (module->global_count > 0) {
        fputc('\n', out);
    }
}

static void c_emit_func_pointer_type(FILE* out, MirType* func_type,
                                     MirInst* inst, MirFunction* func) {
    MirType* ret_type = (func_type && func_type->kind == MIR_TYPE_FUNC)
        ? func_type->as.func.ret
        : inst->type;
    char ret_buf[64];

    c_type_name(ret_type, ret_buf, sizeof(ret_buf));
    fprintf(out, "(%s (*)(", ret_buf);

    if (func_type && func_type->kind == MIR_TYPE_FUNC) {
        if (func_type->as.func.n_params == 0) {
            fputs("void", out);
        } else {
            for (int i = 0; i < func_type->as.func.n_params; i++) {
                char param_buf[64];
                c_type_name(func_type->as.func.params[i], param_buf, sizeof(param_buf));
                if (i > 0) fputs(", ", out);
                fputs(param_buf, out);
            }
        }
    } else if (inst->as.call.n_args == 0) {
        fputs("void", out);
    } else {
        for (int i = 0; i < inst->as.call.n_args; i++) {
            MirType* arg_type = mir_function_value_type(func, inst->as.call.args[i]);
            char arg_buf[64];
            c_type_name(arg_type, arg_buf, sizeof(arg_buf));
            if (i > 0) fputs(", ", out);
            fputs(arg_buf, out);
        }
    }

    fputs("))", out);
}

static void c_emit_escaped_string(FILE* out, const char* text) {
    const unsigned char* p = (const unsigned char*)(text ? text : "");
    fputc('"', out);
    while (*p) {
        unsigned char c = *p++;
        switch (c) {
            case '\\': fputs("\\\\", out); break;
            case '"':  fputs("\\\"", out); break;
            case '\n': fputs("\\n", out); break;
            case '\r': fputs("\\r", out); break;
            case '\t': fputs("\\t", out); break;
            default:
                /* Octal: a hexadecimal escape would take following digits in. */
                if (c < 32 || c > 126) fprintf(out, "\\%03o", c);
                else fputc((int)c, out);
                break;
        }
    }
    fputc('"', out);
}

/* Part of the generated file, so that a program with nothing but fixed arrays
 * needs no runtime library. */
static bool c_is_bounds_check(const char* name) {
    return name && strcmp(name, "casprix_native_slice_bounds_check") == 0;
}

/* Names the C side has to find keep their spelling. All others get a prefix:
 * a program may call its function `abs`, `index` or `double`. */
static void c_emit_function_name(FILE* out, MirModule* module, const char* name) {
    if (c_is_bounds_check(name)) name = "cpx_slice_bounds_check";
    MirFunction* func = name ? mir_module_find_function(module, name) : NULL;
    if (func && !func->is_extern && strcmp(name, "main") != 0 &&
        strcmp(name, "__casprix_entry") != 0)
        fputs("cpx_f_", out);
    fputs(name ? name : "cpx_unknown_function", out);
}

/* C's main returns int, whatever the program declares. */
static bool c_is_main(const MirFunction* func) {
    return !func->is_extern && strcmp(func->name, "main") == 0;
}

static void c_emit_signature(FILE* out, const char* prefix, MirFunction* func) {
    char ret_buf[64];
    if (c_is_main(func)) snprintf(ret_buf, sizeof(ret_buf), "int32_t");
    else c_type_name(func->return_type, ret_buf, sizeof(ret_buf));
    if (prefix && prefix[0] != '\0') fprintf(out, "%s ", prefix);
    fprintf(out, "%s ", ret_buf);
    c_emit_function_name(out, func->parent, func->name);
    fputc('(', out);
    for (int i = 0; i < func->param_count; i++) {
        char param_buf[64];
        c_type_name(func->params[i].type, param_buf, sizeof(param_buf));
        if (i > 0) fputs(", ", out);
        fprintf(out, "%s arg%d", param_buf, i);
    }
    if (func->param_count == 0) fputs("void", out);
    fputs(")", out);
}

/* A source-level main must retain external linkage so the platform C startup
 * code can find it. Other lowered functions remain translation-unit local. */
static const char* c_function_linkage(MirFunction* func) {
    if (func->is_extern) return "extern";
    if (c_is_main(func)) return "";
    return "static";
}

static void c_emit_decl_for_value(FILE* out, const MirInst* inst) {
    const MirValueId id = inst->result;
    if (!inst->type) return;

    if (inst->opcode == MIR_ALLOCA) {
        char ptr_buf[64];
        int count = inst->as.alloca.count > 0 ? inst->as.alloca.count : 1;
        int one = mir_type_size(inst->as.alloca.alloc_type);
        int align = mir_type_align(inst->as.alloca.alloc_type);
        int bytes;
        if (one < 1) one = 1;
        if (align < 1 || (align & (align - 1)) != 0) align = 1;
        if (align > 16) align = 16;
        if (count < 1 || one > INT_MAX / count) {
            fprintf(out, "#error allocation size overflow\n");
            one = 1;
            count = 1;
        }
        bytes = one * count;
        c_type_name(inst->type, ptr_buf, sizeof(ptr_buf));
        fprintf(out, "    _Alignas(%d) unsigned char cpx_v%u_storage[%d] = {0};\n",
                align, id, bytes);
        fprintf(out, "    %s cpx_v%u = (%s)cpx_v%u_storage;\n", ptr_buf, id, ptr_buf, id);
        return;
    }

    {
        char type_buf[64];
        c_type_name(inst->type, type_buf, sizeof(type_buf));
        if (c_is_pointer_like(inst->type)) fprintf(out, "    %s cpx_v%u = NULL;\n", type_buf, id);
        else if (inst->type->kind == MIR_TYPE_BOOL) fprintf(out, "    bool cpx_v%u = false;\n", id);
        else fprintf(out, "    %s cpx_v%u = 0;\n", type_buf, id);
    }
}

static void c_emit_locals(FILE* out, MirFunction* func) {
    /* The instruction that defines each value; parameters have none. */
    const MirInst** defs = calloc((size_t)func->next_value_id + 1, sizeof(*defs));
    for (int i = 0; i < func->param_count; i++) {
        char type_buf[64];
        c_type_name(func->params[i].type, type_buf, sizeof(type_buf));
        fprintf(out, "    %s cpx_v%u = arg%d;\n", type_buf, func->params[i].value_id, i);
    }

    for (MirBlock* block = func->block_list; block; block = block->next_block)
        for (const MirInst* inst = block->first; inst; inst = inst->next)
            defs[inst->result] = inst;

    for (MirValueId id = 1; id < func->next_value_id; id++)
        if (defs[id]) c_emit_decl_for_value(out, defs[id]);
    free(defs);
}

static void c_emit_value(FILE* out, MirFunction* func, MirValueId id, MirType* expected_type) {
    MirType* actual_type;
    char expected_buf[64];
    char actual_buf[64];

    if (id == MIR_VALUE_NONE) {
        fputs("0", out);
        return;
    }

    actual_type = mir_function_value_type(func, id);
    if (!expected_type || !actual_type) {
        fprintf(out, "cpx_v%u", id);
        return;
    }

    c_type_name(expected_type, expected_buf, sizeof(expected_buf));
    c_type_name(actual_type, actual_buf, sizeof(actual_buf));

    if (c_is_pointer_like(actual_type) && !c_is_pointer_like(expected_type)) {
        fprintf(out, "(*((%s*)cpx_v%u))", expected_buf, id);
        return;
    }

    if (!c_is_pointer_like(actual_type) && c_is_pointer_like(expected_type)) {
        fprintf(out, "((%s)(intptr_t)cpx_v%u)", expected_buf, id);
        return;
    }

    if (!c_is_pointer_like(actual_type) && !c_is_pointer_like(expected_type) && strcmp(expected_buf, actual_buf) != 0) {
        fprintf(out, "((%s)cpx_v%u)", expected_buf, id);
        return;
    }

    fprintf(out, "cpx_v%u", id);
}

static void c_emit_binary(CBackendData* data, MirInst* inst, const char* op) {
    char type_buf[64];
    MirType* lhs_type = mir_function_value_type(data->current_func, inst->as.binary.lhs);
    MirType* rhs_type = mir_function_value_type(data->current_func, inst->as.binary.rhs);
    c_type_name(inst->type, type_buf, sizeof(type_buf));
    fprintf(data->out, "    cpx_v%u = (", inst->result);
    fprintf(data->out, "%s)(", type_buf);
    c_emit_value(data->out, data->current_func, inst->as.binary.lhs, lhs_type);
    fprintf(data->out, " %s ", op);
    c_emit_value(data->out, data->current_func, inst->as.binary.rhs, rhs_type);
    fprintf(data->out, ");\n");
}

static unsigned c_integer_width(MirType* type) {
    if (!type) return 0;
    switch (type->kind) {
        case MIR_TYPE_I8: case MIR_TYPE_U8: return 8;
        case MIR_TYPE_I16: case MIR_TYPE_U16: return 16;
        case MIR_TYPE_I32: case MIR_TYPE_U32: return 32;
        case MIR_TYPE_I64: case MIR_TYPE_U64: return 64;
        default: return 0;
    }
}

static bool c_integer_is_signed(MirType* type) {
    return type && type->kind >= MIR_TYPE_I8 && type->kind <= MIR_TYPE_I64;
}

static uint64_t c_integer_literal_bits(int64_t value) {
    return value >= 0 ? (uint64_t)value
                      : UINT64_MAX - (uint64_t)(-(value + 1));
}

/* An integer as plain C. A conversion helper around each literal would be a call
 * that the C compiler has to inline. The smallest number of a width has no
 * literal of its own. */
static void c_emit_literal(FILE* out, int64_t value, MirType* type) {
    const unsigned width = c_integer_width(type);
    const uint64_t mask = width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1;
    const uint64_t bits = c_integer_literal_bits(value) & mask;
    if (!c_integer_is_signed(type))
        fprintf(out, "UINT64_C(%llu)", (unsigned long long)bits);
    else if (bits >> (width - 1))
        fprintf(out, "(-INT64_C(%llu) - 1)", (unsigned long long)(mask - bits));
    else
        fprintf(out, "INT64_C(%llu)", (unsigned long long)bits);
}

/* Division, remainder and shifts have cases to check and go through helpers.
 * The others wrap around, as unsigned C arithmetic and the conversion back do.
 * They are written directly: inside deep loops, GCC needed seconds to minutes
 * to work out the ranges of the inlined helpers. */
static bool c_wraps_plainly(char op) {
    return op == '+' || op == '-' || op == '*' || op == '&' || op == '|' || op == '^';
}

static void c_emit_integer_binary(CBackendData* data, MirInst* inst, char op) {
    char type_buf[64];
    MirType* lhs_type = mir_function_value_type(data->current_func, inst->as.binary.lhs);
    MirType* rhs_type = mir_function_value_type(data->current_func, inst->as.binary.rhs);
    unsigned width = c_integer_width(inst->type);
    bool is_signed = c_integer_is_signed(inst->type);
    bool arithmetic_signed = is_signed && inst->opcode != MIR_USHR;
    const char* helper = op == '<' || op == '>' ? "cpx_int_shift" : "cpx_int_binary";
    char suffix[32];
    if (is_signed) snprintf(suffix, sizeof(suffix), ", %u)", width);
    else suffix[0] = '\0';
    c_type_name(inst->type, type_buf, sizeof(type_buf));
    fprintf(data->out, "    cpx_v%u = ", inst->result);
    if (c_wraps_plainly(op)) {
        fprintf(data->out, "(%s)((uint64_t)(", type_buf);
        c_emit_value(data->out, data->current_func, inst->as.binary.lhs, lhs_type);
        fprintf(data->out, ") %c (uint64_t)(", op);
        c_emit_value(data->out, data->current_func, inst->as.binary.rhs, rhs_type);
        fprintf(data->out, "));\n");
        return;
    }
    if (is_signed) fprintf(data->out, "(%s)cpx_int_signed_value(%s((uint64_t)(", type_buf, helper);
    else fprintf(data->out, "(%s)%s((uint64_t)(", type_buf, helper);
    c_emit_value(data->out, data->current_func, inst->as.binary.lhs, lhs_type);
    fprintf(data->out, "), (uint64_t)(");
    c_emit_value(data->out, data->current_func, inst->as.binary.rhs, rhs_type);
    fprintf(data->out, "), %u, %s, '%c')%s;\n",
            width, arithmetic_signed ? "true" : "false", op, suffix);
}

static void c_emit_integer_unary(CBackendData* data, MirInst* inst, char op) {
    char type_buf[64];
    c_type_name(inst->type, type_buf, sizeof(type_buf));
    fprintf(data->out, "    cpx_v%u = (%s)(%s(uint64_t)(", inst->result, type_buf,
            op == '-' ? "UINT64_C(0) - " : "~");
    c_emit_value(data->out, data->current_func, inst->as.unary.operand, inst->type);
    fprintf(data->out, "));\n");
}

static MirValueId c_phi_input(const MirInst* phi, const MirBlock* from) {
    for (int i = 0; i < phi->as.phi.n_edges; i++)
        if (phi->as.phi.edges[i].block == from) return phi->as.phi.edges[i].value;
    return phi->result;
}

/* Leaves the current block for `target`, giving the phis there their values.
 * The phis change together: in a loop that swaps two variables, each phi is
 * the input of the other, so then all inputs are read first. */
static void c_emit_jump(CBackendData* data, MirBlock* target) {
    FILE* out = data->out;
    const MirBlock* from = data->current_block;
    bool overlap = false;
    char type_buf[64];

    if (!target) {
        fprintf(out, "abort();");
        return;
    }
    for (MirInst* phi = target->first; phi && phi->opcode == MIR_PHI; phi = phi->next) {
        MirValueId input = c_phi_input(phi, from);
        for (MirInst* other = target->first; other != phi; other = other->next)
            if (other->result == input) overlap = true;
    }
    for (int pass = overlap ? 0 : 1; pass < 2; pass++) {
        for (MirInst* phi = target->first; phi && phi->opcode == MIR_PHI; phi = phi->next) {
            MirValueId input = c_phi_input(phi, from);
            if (input == phi->result) continue;
            if (pass == 1 && overlap) {
                fprintf(out, "cpx_v%u = cpx_in%u; ", phi->result, phi->result);
                continue;
            }
            c_type_name(phi->type, type_buf, sizeof(type_buf));
            if (overlap) fprintf(out, "%s cpx_in%u = ", type_buf, phi->result);
            else fprintf(out, "cpx_v%u = ", phi->result);
            c_emit_value(out, data->current_func, input, phi->type);
            fprintf(out, "; ");
        }
    }
    fprintf(out, "goto bb%u;", target->id);
}

/* One CasprixNativeClassInfo per class (see native_class.h). */
static void c_emit_classes(FILE* out, MirModule* module) {
    for (int c = 0; c < module->class_count; c++) {
        const MirClass* type = module->classes[c];
        if (type->method_count > 0) {
            fprintf(out, "static void (*const cpx_methods_%d[])(void) = {", c);
            for (int m = 0; m < type->method_count; m++) {
                if (type->methods[m]) {
                    fprintf(out, "%s(void (*)(void))", m ? ", " : "");
                    c_emit_function_name(out, module, type->methods[m]);
                } else fprintf(out, "%sNULL", m ? ", " : "");
            }
            fprintf(out, "};\n");
        }
        if (type->managed_count > 0) {
            fprintf(out, "static const int cpx_fields_%d[] = {", c);
            for (int i = 0; i < type->managed_count; i++)
                fprintf(out, "%s%d", i ? ", " : "", type->managed_offsets[i]);
            fprintf(out, "};\n");
        }
        fprintf(out, "static const CasprixNativeClassInfo cpx_class_%d = {", c);
        if (type->method_count > 0) fprintf(out, "cpx_methods_%d", c);
        else fprintf(out, "NULL");
        fprintf(out, ", \"%s\", %d, %d, ", type->name, type->size, type->managed_count);
        if (type->managed_count > 0) fprintf(out, "cpx_fields_%d", c);
        else fprintf(out, "NULL");
        fprintf(out, ", 0, NULL};\n");
    }
    if (module->class_count > 0) fprintf(out, "\n");
}

static bool c_begin_module(MirBackend* self, MirModule* module) {
    CBackendData* data = (CBackendData*)self->data;
    data->module = module;
    data->entry = NULL;
    data->had_error = false;
    data->uses_managed = c_module_uses_managed(module);
    data->alloc_seq = 0;
    data->out = fopen(self->config.output_path, "w");
    if (!data->out) return false;

    fprintf(data->out, "#include <stdbool.h>\n");
    fprintf(data->out, "#include <stdint.h>\n");
    fprintf(data->out, "#include <stdlib.h>\n");
    fprintf(data->out, "#include <stdio.h>\n");
    fprintf(data->out, "#include <string.h>\n");
    fprintf(data->out, "#include <math.h>\n\n");
    fprintf(data->out,
        "static void cpx_fail(const char* why) { fflush(stdout); fprintf(stderr, \"Casprix runtime failure: %%s\\n\", why); abort(); }\n"
        "static uint8_t* cpx_object(void* p) { if (!p) cpx_fail(\"" MIR_NULL_MESSAGE "\"); return (uint8_t*)p; }\n"
        "static void cpx_arithmetic_fail(const char* why) { fprintf(stderr, \"Casprix arithmetic failure: %%s\\n\", why); abort(); }\n"
        "static uint64_t cpx_int_mask(unsigned w) { return w == 64 ? UINT64_MAX : ((UINT64_C(1) << w) - 1); }\n"
        "static uint64_t cpx_int_binary(uint64_t a, uint64_t b, unsigned w, bool s, char op) {\n"
        "    uint64_t m = cpx_int_mask(w), sign = UINT64_C(1) << (w - 1); a &= m; b &= m;\n"
        "    switch (op) {\n"
        "    case '/': case '%%': {\n"
        "        if (!b) cpx_arithmetic_fail(op == '/' ? \"division by zero\" : \"remainder by zero\");\n"
        "        if (!s) return op == '/' ? a / b : a %% b;\n"
        "        if (a == sign && b == m) cpx_arithmetic_fail(\"signed division overflow\");\n"
        "        bool an = (a & sign) != 0, bn = (b & sign) != 0;\n"
        "        uint64_t am = an ? (UINT64_C(0) - a) & m : a, bm = bn ? (UINT64_C(0) - b) & m : b;\n"
        "        uint64_t q = op == '/' ? am / bm : am %% bm; bool neg = op == '/' ? (an != bn) : an;\n"
        "        return (neg ? UINT64_C(0) - q : q) & m; }\n"
        "    default: cpx_arithmetic_fail(\"unsupported integer operation\"); return 0; }\n"
        "}\n"
        /* The count has its own width, so all of it is checked. */
        "static uint64_t cpx_int_shift(uint64_t a, uint64_t b, unsigned w, bool s, char op) {\n"
        "    uint64_t m = cpx_int_mask(w); a &= m;\n"
        "    if (b >= w) cpx_arithmetic_fail(\"invalid shift count\");\n"
        "    if (op == '<') return (a << (unsigned)b) & m;\n"
        "    if (!s || !(a >> (w - 1)) || b == 0) return a >> (unsigned)b;\n"
        "    return (a >> (unsigned)b) | (m ^ (m >> (unsigned)b));\n"
        "}\n"
        "static void cpx_slice_bounds_check(int64_t i, int64_t n) {\n"
        "    if (i >= 0 && i < n) return;\n"
        "    fprintf(stderr, \"NATIVE SLICE ERROR: slice index out of bounds (index=%%lld, len=%%lld)\\n\", (long long)i, (long long)n);\n"
        "    abort();\n"
        "}\n"
        "static int64_t cpx_float_to_signed(double v, unsigned w) {\n"
        "    double limit = (double)(UINT64_C(1) << (w - 1));\n"
        "    if (v != v) return 0;\n"
        "    if (v >= limit) return (int64_t)((UINT64_C(1) << (w - 1)) - 1);\n"
        "    if (v <= -limit) return -(int64_t)((UINT64_C(1) << (w - 1)) - 1) - 1;\n"
        "    return (int64_t)v;\n"
        "}\n"
        "static uint64_t cpx_float_to_unsigned(double v, unsigned w) {\n"
        "    if (v >= (double)(UINT64_C(1) << (w - 1)) * 2.0) return cpx_int_mask(w);\n"
        "    return v > 0.0 ? (uint64_t)v : 0;\n"
        "}\n"
        "static int64_t cpx_int_signed_value(uint64_t a, unsigned w) { uint64_t m = cpx_int_mask(w), sign = UINT64_C(1) << (w - 1); a &= m; return (a & sign) ? -1 - (int64_t)(m - a) : (int64_t)a; }\n"
        "\n");
    /* Managed class objects use the shared native class runtime. The
     * generated C file must be linked against libcasprix_runtime or the
     * equivalent runtime sources. A calloc stub is not an ARC implementation.
     * Scalar programs must not require that runtime: emit-c integer tests
     * compile generated C with only a print shim. */
    if (data->uses_managed) {
        fprintf(data->out,
                "typedef struct CasprixNativeClassInfo { void (*const* methods)(void); "
                "const char* name; int size; int n_managed; const int* offsets; size_t refs; "
                "struct CasprixNativeClassInfo* next; } CasprixNativeClassInfo;\n"
                "void* casprix_native_class_new(const CasprixNativeClassInfo* type);\n");
        fprintf(data->out, "void* casprix_native_obj_alloc(int32_t size, int32_t n_managed, const int32_t* offsets, const char* name);\n");
        fprintf(data->out, "void* casprix_native_array_alloc(int64_t length, int32_t elem_size, int32_t managed_elems);\n");
        fprintf(data->out, "void casprix_native_arc_retain(void* obj);\n");
        fprintf(data->out, "void casprix_native_arc_release(void* obj);\n");
        fprintf(data->out, "int casprix_native_collect_cycles(void);\n");
        fprintf(data->out, "char* casprix_native_str_from_cstr(const char* lit);\n");
        fprintf(data->out, "static void cpx_collect_at_exit(void) { (void)casprix_native_collect_cycles(); }\n\n");
    }
    c_emit_global_decls(data->out, module);

    for (MirFunction* func = module->func_list; func; func = func->next_func) {
        if (func->in_c_header || c_is_bounds_check(func->name)) continue;
        c_emit_signature(data->out, c_function_linkage(func), func);
        fprintf(data->out, ";\n");
        /* A main of the program's own takes the module's statements with it. */
        if (strcmp(func->name, "__casprix_entry") == 0 ||
            (strcmp(func->name, "main") == 0 && !func->is_extern))
            data->entry = func->name;
    }
    fprintf(data->out, "\n");
    c_emit_classes(data->out, module);
    return true;
}

static void c_end_module(MirBackend* self) {
    CBackendData* data = (CBackendData*)self->data;
    if (!data->out) return;

    if (data->entry) {
        const char* entry = self->config.entry_symbol;
        if (entry && entry[0]) {
            const unsigned char* p = (const unsigned char*)entry;
            if (!(isalpha(*p) || *p == '_')) {
                data->had_error = true;
                return;
            }
            for (++p; *p; ++p) {
                if (!(isalnum(*p) || *p == '_')) {
                    data->had_error = true;
                    return;
                }
            }
            fprintf(data->out, "void %s(void* context) {\n", entry);
            fprintf(data->out, "    (void)context;\n");
            fprintf(data->out, "    %s();\n", data->entry);
            if (data->uses_managed)
                fprintf(data->out, "    casprix_native_collect_cycles();\n");
            fprintf(data->out, "}\n");
        } else if (strcmp(data->entry, "main") != 0) {
            fprintf(data->out, "int main(int argc, char** argv) {\n");
            fprintf(data->out, "    (void)argc;\n");
            fprintf(data->out, "    (void)argv;\n");
            fprintf(data->out, "    __casprix_entry();\n");
            if (data->uses_managed)
                fprintf(data->out, "    casprix_native_collect_cycles();\n");
            fprintf(data->out, "    return 0;\n");
            fprintf(data->out, "}\n");
        }
    }
}

static bool c_begin_function(MirBackend* self, MirFunction* func) {
    CBackendData* data = (CBackendData*)self->data;
    data->current_func = func;
    if (func->is_extern) return true;

    c_emit_signature(data->out, c_function_linkage(func), func);
    fprintf(data->out, " {\n");
    if (data->uses_managed && func->name && strcmp(func->name, "main") == 0)
        fprintf(data->out, "    atexit(cpx_collect_at_exit);\n");
    c_emit_locals(data->out, func);
    fprintf(data->out, "    goto bb%u;\n\n", func->entry_block ? func->entry_block->id : 0);
    return true;
}

static void c_end_function(MirBackend* self) {
    CBackendData* data = (CBackendData*)self->data;
    if (!data->current_func || data->current_func->is_extern) return;
    fprintf(data->out, "}\n\n");
    data->current_func = NULL;
    data->current_block = NULL;
}

static void c_emit_block_label(MirBackend* self, MirBlock* block) {
    CBackendData* data = (CBackendData*)self->data;
    if (!data->current_func || data->current_func->is_extern) return;
    data->current_block = block;
    fprintf(data->out, "bb%u:\n", block->id);
    fprintf(data->out, "    (void)0;\n");
}

/* Distance in bytes between the elements that a GET_ELEM_PTR steps over. */
static int c_elem_size(MirFunction* func, const MirInst* inst) {
    MirType* base_type = mir_function_value_type(func, inst->as.gep.base);
    MirType* elem_type = (base_type && base_type->kind == MIR_TYPE_PTR) ? base_type->as.ptr.pointee : NULL;
    int elem_size;
    int heap_elem_size = 0;
    if (elem_type && (elem_type->kind == MIR_TYPE_I8 || elem_type->kind == MIR_TYPE_U8)) {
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
        elem_size = heap_elem_size;
    } else {
        if (elem_type && elem_type->kind == MIR_TYPE_ARRAY)
            elem_type = elem_type->as.array.elem;
        elem_size = mir_type_size(elem_type);
        if (elem_size <= 0) elem_size = 8;
    }
    return elem_size;
}

/* A run of constants stored into neighbouring elements, as array literals make
 * it, becomes one table and one copy. As separate stores, GCC compares each with
 * all the others: 2000 elements took it 40 seconds. Between the stores of a run
 * there are only constants and element addresses, so writing all of it at the
 * first store changes nothing that the program can see. */
#define C_TABLE_MIN 16

static const MirInst* c_nearby_def(const MirInst* from, MirValueId id) {
    const MirInst* inst = from->prev;
    for (int i = 0; inst && i < 8; i++, inst = inst->prev)
        if (inst->result == id) return inst;
    return NULL;
}

/* The constant that a store writes, and which element of which array. */
static const MirInst* c_constant_store(MirFunction* func, const MirInst* store,
                                       MirType** type, MirValueId* base, int64_t* index) {
    const MirInst* value = c_nearby_def(store, store->as.mem.value);
    const MirInst* place = c_nearby_def(store, store->as.mem.ptr);
    const MirInst* at;
    *type = mir_function_value_type(func, store->as.mem.value);
    if (!value || !place || place->opcode != MIR_GET_ELEM_PTR ||
        value->opcode != MIR_CONST_INT || c_integer_width(*type) == 0)
        return NULL;
    at = c_nearby_def(place, place->as.gep.index);
    if (!at || at->opcode != MIR_CONST_INT) return NULL;
    *base = place->as.gep.base;
    *index = at->as.imm_i64;
    return value;
}

static int c_store_run_length(MirFunction* func, const MirInst* first) {
    MirType *type, *next_type;
    MirValueId base, next_base;
    int64_t index, next_index;
    int length = 1;
    if (!c_constant_store(func, first, &type, &base, &index)) return 0;
    if (c_elem_size(func, c_nearby_def(first, first->as.mem.ptr)) * 8 != (int)c_integer_width(type))
        return 0;
    for (const MirInst* inst = first->next; inst; inst = inst->next) {
        if (inst->opcode == MIR_CONST_INT || inst->opcode == MIR_GET_ELEM_PTR ||
            inst->opcode == MIR_NOP)
            continue;
        if (inst->opcode != MIR_STORE ||
            !c_constant_store(func, inst, &next_type, &next_base, &next_index) ||
            next_type->kind != type->kind || next_base != base || next_index != index + length)
            break;
        length++;
    }
    return length;
}

/* Returns the number of stores written, 0 to write this one as usual. */
static int c_emit_store_run(CBackendData* data, MirFunction* func, const MirInst* first) {
    const int length = c_store_run_length(func, first);
    MirType* type;
    MirValueId base;
    int64_t index;
    char name[64];
    int done = 0;
    if (length < C_TABLE_MIN) return 0;
    c_type_name(mir_function_value_type(func, first->as.mem.value), name, sizeof(name));
    fprintf(data->out, "    { static const %s cpx_table[] = {", name);
    for (const MirInst* inst = first; done < length; inst = inst->next) {
        const MirInst* value;
        if (inst->opcode != MIR_STORE) continue;
        value = c_constant_store(func, inst, &type, &base, &index);
        fprintf(data->out, done == 0 ? "" : done % 16 == 0 ? ",\n        " : ", ");
        c_emit_literal(data->out, value->as.imm_i64, type);
        done++;
    }
    fprintf(data->out, "};\n      memcpy(");
    c_emit_value(data->out, func, first->as.mem.ptr, NULL);
    fprintf(data->out, ", cpx_table, sizeof cpx_table); }\n");
    return length;
}

static void c_emit_inst(MirBackend* self, MirInst* inst, MirFunction* func) {
    CBackendData* data = (CBackendData*)self->data;
    MirFunction* callee;
    MirType* value_type;
    char type_buf[64];

    if (!data->out || !func || func->is_extern) return;
    if (inst->opcode == MIR_PHI) return;

    switch (inst->opcode) {
        case MIR_CONST_INT:
            c_type_name(inst->type, type_buf, sizeof(type_buf));
            if (mir_type_is_integer(inst->type)) {
                fprintf(data->out, "    cpx_v%u = (%s)", inst->result, type_buf);
                c_emit_literal(data->out, inst->as.imm_i64, inst->type);
                fprintf(data->out, ";\n");
            } else {
                fprintf(data->out, "    cpx_v%u = (%s)%lld;\n", inst->result,
                        type_buf,
                        (long long)inst->as.imm_i64);
            }
            break;
        case MIR_CONST_FLOAT:
            c_type_name(inst->type, type_buf, sizeof(type_buf));
            fprintf(data->out, "    cpx_v%u = (%s)", inst->result, type_buf);
            if (isnan(inst->as.imm_f64)) fprintf(data->out, "NAN;\n");
            else if (isinf(inst->as.imm_f64))
                fprintf(data->out, "%sINFINITY;\n", inst->as.imm_f64 < 0 ? "-" : "");
            else fprintf(data->out, "%.16e;\n", inst->as.imm_f64); /* never an integer: -0 */
            break;
        case MIR_CONST_BOOL:
            fprintf(data->out, "    cpx_v%u = %s;\n", inst->result, inst->as.imm_bool ? "true" : "false");
            break;
        case MIR_CONST_STRING:
            fprintf(data->out, "    cpx_v%u = (void*)casprix_native_str_from_cstr(", inst->result);
            c_emit_escaped_string(data->out, inst->as.imm_string);
            fprintf(data->out, ");\n");
            break;
        case MIR_METHOD_ADDR:
            fprintf(data->out, "    cpx_v%u = (void*)(*(const CasprixNativeClassInfo* const*)",
                    inst->result);
            c_emit_value(data->out, func, inst->as.gep.base, NULL);
            fprintf(data->out, ")->methods[%d];\n", inst->as.gep.field_index);
            break;
        case MIR_CONST_FUNC:
            fprintf(data->out, "    cpx_v%u = (void*)&", inst->result);
            c_emit_function_name(data->out, data->module, inst->as.imm_string);
            fputs(";\n", data->out);
            break;
        case MIR_CONST_NULL:
            fprintf(data->out, "    cpx_v%u = NULL;\n", inst->result);
            break;
        case MIR_UNDEF:
            /* Explicit undefined SSA value (e.g. uninit alloca after mem2reg).
             * Emit a typed zero; consumers must not rely on the bit pattern. */
            c_type_name(inst->type, type_buf, sizeof(type_buf));
            if (!inst->type || strcmp(type_buf, "void") == 0)
                fprintf(data->out, "    cpx_v%u = NULL;\n", inst->result);
            else if (c_is_pointer_like(inst->type))
                fprintf(data->out, "    cpx_v%u = NULL;\n", inst->result);
            else
                fprintf(data->out, "    cpx_v%u = (%s)0;\n", inst->result, type_buf);
            break;
        case MIR_GLOBAL_ADDR: {
            char symbol_buf[128];
            c_global_symbol_name(data->module,
                                 inst->as.global_name ? inst->as.global_name : "",
                                 symbol_buf, sizeof(symbol_buf));
            fprintf(data->out, "    cpx_v%u = (void*)&%s;\n", inst->result, symbol_buf);
            break;
        }
        case MIR_ALLOCA:
            fprintf(data->out, "    /* alloca cpx_v%u */\n", inst->result);
            break;
        case MIR_STORE:
            if (data->stores_written == 0)
                data->stores_written = c_emit_store_run(data, func, inst);
            if (data->stores_written > 0) {
                data->stores_written--;
                break;
            }
            value_type = mir_function_value_type(func, inst->as.mem.value);
            c_type_name(value_type, type_buf, sizeof(type_buf));
            if (!value_type || strcmp(type_buf, "void") == 0) {
                fprintf(data->out, "    *((uintptr_t*)");
                c_emit_value(data->out, func, inst->as.mem.ptr, NULL);
                fprintf(data->out, ") = (uintptr_t)");
                c_emit_value(data->out, func, inst->as.mem.value, NULL);
                fprintf(data->out, ";\n");
                break;
            }
            /* memcpy keeps the access defined when storage is an unsigned
             * char object. A typed pointer cast would be an effective-type
             * violation under C strict aliasing. */
            fprintf(data->out, "    { %s cpx_tmp = ", type_buf);
            c_emit_value(data->out, func, inst->as.mem.value, value_type);
            fprintf(data->out, "; memcpy(");
            c_emit_value(data->out, func, inst->as.mem.ptr, NULL);
            fprintf(data->out, ", &cpx_tmp, sizeof cpx_tmp); }\n");
            break;
        case MIR_LOAD:
            c_type_name(inst->type, type_buf, sizeof(type_buf));
            fprintf(data->out, "    { %s cpx_tmp; memcpy(&cpx_tmp, ", type_buf);
            c_emit_value(data->out, func, inst->as.mem.ptr, NULL);
            fprintf(data->out, ", sizeof cpx_tmp); cpx_v%u = cpx_tmp; }\n",
                    inst->result);
            break;
        case MIR_GET_FIELD_PTR: {
            MirType* base_type = mir_function_value_type(func, inst->as.gep.base);
            MirType* st = (base_type && base_type->kind == MIR_TYPE_PTR)
                ? base_type->as.ptr.pointee : NULL;
            int off = inst->as.gep.field_index * 8;
            if (st && st->kind == MIR_TYPE_STRUCT &&
                inst->as.gep.field_index >= 0 &&
                inst->as.gep.field_index < st->as.strct.n_fields) {
                int cursor = 0;
                for (int i = 0; i <= inst->as.gep.field_index; i++) {
                    int al = mir_type_align(st->as.strct.fields[i]);
                    int sz = mir_type_size(st->as.strct.fields[i]);
                    if (al < 1) al = 1;
                    cursor = (cursor + al - 1) & ~(al - 1);
                    if (i == inst->as.gep.field_index) { off = cursor; break; }
                    if (sz > 0) cursor += sz;
                }
            }
            fprintf(data->out, "    cpx_v%u = (void*)(%s(", inst->result,
                    inst->as.gep.checked ? "cpx_object" : "(uint8_t*)");
            c_emit_value(data->out, func, inst->as.gep.base, NULL);
            fprintf(data->out, ") + %d);\n", off);
            break;
        }
        case MIR_GET_ELEM_PTR: {
            const int elem_size = c_elem_size(func, inst);
            fprintf(data->out, "    cpx_v%u = (void*)((uint8_t*)", inst->result);
            c_emit_value(data->out, func, inst->as.gep.base, NULL);
            fprintf(data->out, " + (");
            c_emit_value(data->out, func, inst->as.gep.index, NULL);
            fprintf(data->out, " * %d));\n", elem_size);
            break;
        }
        case MIR_OBJ_ALLOC: {
            if (inst->as.obj_alloc.alloc_kind == MIR_ALLOC_ARRAY &&
                inst->as.obj_alloc.array_elem_size > 0) {
                fprintf(data->out,
                        "    cpx_v%u = casprix_native_array_alloc(%lldLL, %d, %d);\n",
                        inst->result,
                        (long long)inst->as.obj_alloc.array_length,
                        inst->as.obj_alloc.array_elem_size,
                        inst->as.obj_alloc.managed_elements ? 1 : 0);
                break;
            }
            if (inst->as.obj_alloc.type) {
                fprintf(data->out, "    cpx_v%u = casprix_native_class_new(&cpx_class_%d);\n",
                        inst->result, inst->as.obj_alloc.type->id);
                break;
            }
            const char* cls = inst->as.obj_alloc.class_name
                ? inst->as.obj_alloc.class_name : "Object";
            int count = inst->as.obj_alloc.managed_field_count;
            MirAllocKind kind = inst->as.obj_alloc.alloc_kind;
            unsigned id = data->alloc_seq++;
            int i;
            if ((kind != MIR_ALLOC_CLASS && kind != MIR_ALLOC_ARRAY &&
                 kind != MIR_ALLOC_CLOSURE) ||
                (kind == MIR_ALLOC_CLASS && (!cls[0] || cls[0] == '$' || cls[0] == '_')) ||
                count < 0 || count > 64) {
                data->had_error = true;
                break;
            }
            if (count > 0) {
                fprintf(data->out, "    static const int32_t cpx_off_%u[] = {", id);
                for (i = 0; i < count; i++) {
                    fprintf(data->out, "%s%d", i ? ", " : "",
                            inst->as.obj_alloc.managed_offsets[i]);
                }
                fprintf(data->out, "};\n");
                fprintf(data->out,
                        "    cpx_v%u = casprix_native_obj_alloc(%d, %d, cpx_off_%u, \"%s\");\n",
                        inst->result, inst->as.obj_alloc.size, count, id, cls);
            } else {
                fprintf(data->out,
                        "    cpx_v%u = casprix_native_obj_alloc(%d, 0, NULL, \"%s\");\n",
                        inst->result, inst->as.obj_alloc.size, cls);
            }
            break;
        }
        case MIR_CALL:
            callee = mir_module_find_function(data->module, inst->as.call.func_name);
            if (inst->result != MIR_VALUE_NONE) {
                fprintf(data->out, "    cpx_v%u = ", inst->result);
            } else {
                fprintf(data->out, "    ");
            }
            c_emit_function_name(data->out, data->module, inst->as.call.func_name);
            fputc('(', data->out);
            for (int i = 0; i < inst->as.call.n_args; i++) {
                MirType* expected = (callee && i < callee->param_count) ? callee->params[i].type : NULL;
                if (i > 0) fprintf(data->out, ", ");
                c_emit_value(data->out, func, inst->as.call.args[i], expected);
            }
            fprintf(data->out, ");\n");
            break;
        case MIR_CALL_INDIRECT: {
            MirType* callee_type = mir_function_value_type(func, inst->as.call.callee);
            if (inst->result != MIR_VALUE_NONE) {
                fprintf(data->out, "    cpx_v%u = ", inst->result);
            } else {
                fprintf(data->out, "    ");
            }
            fputc('(', data->out);
            c_emit_func_pointer_type(data->out, callee_type, inst, func);
            c_emit_value(data->out, func, inst->as.call.callee, NULL);
            fprintf(data->out, ")(");
            for (int i = 0; i < inst->as.call.n_args; i++) {
                MirType* expected = (callee_type && callee_type->kind == MIR_TYPE_FUNC &&
                                     i < callee_type->as.func.n_params)
                    ? callee_type->as.func.params[i]
                    : NULL;
                if (i > 0) fprintf(data->out, ", ");
                c_emit_value(data->out, func, inst->as.call.args[i], expected);
            }
            fprintf(data->out, ");\n");
            break;
        }
        case MIR_ADD:
        case MIR_SUB:
        case MIR_MUL:
        case MIR_DIV:
        case MIR_MOD:
        case MIR_BAND:
        case MIR_BOR:
        case MIR_BXOR:
        case MIR_SHL:
        case MIR_SHR:
        case MIR_USHR: {
            char op = inst->opcode == MIR_ADD ? '+' : inst->opcode == MIR_SUB ? '-' :
                      inst->opcode == MIR_MUL ? '*' : inst->opcode == MIR_DIV ? '/' :
                      inst->opcode == MIR_MOD ? '%' : inst->opcode == MIR_BAND ? '&' :
                      inst->opcode == MIR_BOR ? '|' : inst->opcode == MIR_BXOR ? '^' :
                      inst->opcode == MIR_SHL ? '<' : '>';
            if (c_integer_width(inst->type)) c_emit_integer_binary(data, inst, op);
            else c_emit_binary(data, inst, inst->opcode == MIR_ADD ? "+" : inst->opcode == MIR_SUB ? "-" : inst->opcode == MIR_MUL ? "*" : inst->opcode == MIR_DIV ? "/" : inst->opcode == MIR_MOD ? "%" : inst->opcode == MIR_BAND ? "&" : inst->opcode == MIR_BOR ? "|" : inst->opcode == MIR_BXOR ? "^" : inst->opcode == MIR_SHL ? "<<" : ">>");
            break;
        }
        case MIR_FADD:     c_emit_binary(data, inst, "+"); break;
        case MIR_FSUB:     c_emit_binary(data, inst, "-"); break;
        case MIR_FMUL:     c_emit_binary(data, inst, "*"); break;
        case MIR_FDIV:     c_emit_binary(data, inst, "/"); break;
        case MIR_LOGIC_AND:c_emit_binary(data, inst, "&&"); break;
        case MIR_LOGIC_OR: c_emit_binary(data, inst, "||"); break;
        case MIR_CMP_EQ:   c_emit_binary(data, inst, "=="); break;
        case MIR_CMP_NE:   c_emit_binary(data, inst, "!="); break;
        case MIR_CMP_LT:   c_emit_binary(data, inst, "<"); break;
        case MIR_CMP_LE:   c_emit_binary(data, inst, "<="); break;
        case MIR_CMP_GT:   c_emit_binary(data, inst, ">"); break;
        case MIR_CMP_GE:   c_emit_binary(data, inst, ">="); break;
        case MIR_NEG:
        case MIR_FNEG:
            if (inst->opcode == MIR_NEG && c_integer_width(inst->type)) c_emit_integer_unary(data, inst, '-');
            else {
                c_type_name(inst->type, type_buf, sizeof(type_buf));
                fprintf(data->out, "    cpx_v%u = (%s)(-", inst->result, type_buf);
                c_emit_value(data->out, func, inst->as.unary.operand, inst->type);
                fprintf(data->out, ");\n");
            }
            break;
        case MIR_LOGIC_NOT:
            c_type_name(inst->type, type_buf, sizeof(type_buf));
            fprintf(data->out, "    cpx_v%u = (%s)(!", inst->result, type_buf);
            c_emit_value(data->out, func, inst->as.unary.operand, inst->type);
            fprintf(data->out, ");\n");
            break;
        case MIR_BNOT:
            if (c_integer_width(inst->type)) c_emit_integer_unary(data, inst, '~');
            else {
                c_type_name(inst->type, type_buf, sizeof(type_buf));
                fprintf(data->out, "    cpx_v%u = (%s)(~", inst->result, type_buf);
                c_emit_value(data->out, func, inst->as.unary.operand, inst->type);
                fprintf(data->out, ");\n");
            }
            break;
        case MIR_BITCAST: /* between a pointer and a number, see mir_build_bitcast */
            c_type_name(inst->type, type_buf, sizeof(type_buf));
            fprintf(data->out, "    cpx_v%u = (%s)(uintptr_t)cpx_v%u;\n", inst->result, type_buf,
                    inst->as.unary.operand);
            break;
        case MIR_CAST:
        case MIR_TRUNC:
        case MIR_ZEXT:
        case MIR_SEXT:
        case MIR_SITOFP:
        case MIR_FPTOSI:
            c_type_name(inst->type, type_buf, sizeof(type_buf));
            if (c_integer_width(inst->type) &&
                mir_type_is_float(mir_function_value_type(func, inst->as.unary.operand))) {
                /* Out of range is undefined in C. */
                fprintf(data->out, "    cpx_v%u = (%s)cpx_float_to_%s(", inst->result, type_buf,
                        mir_type_is_unsigned(inst->type) ? "unsigned" : "signed");
                c_emit_value(data->out, func, inst->as.unary.operand, NULL);
                fprintf(data->out, ", %u);\n", c_integer_width(inst->type));
                break;
            }
            fprintf(data->out, "    cpx_v%u = (%s)", inst->result, type_buf);
            c_emit_value(data->out, func, inst->as.unary.operand, inst->type);
            fprintf(data->out, ";\n");
            break;
        case MIR_COPY:
        case MIR_BORROW:
        case MIR_BORROW_MUT:
        case MIR_MOVE:
            fprintf(data->out, "    cpx_v%u = ", inst->result);
            c_emit_value(data->out, func, inst->as.transfer.source, inst->type);
            fprintf(data->out, ";\n");
            break;
        case MIR_ARC_RETAIN:
            fprintf(data->out, "    casprix_native_arc_retain(");
            c_emit_value(data->out, func, inst->as.refop.ptr, NULL);
            fprintf(data->out, ");\n");
            break;
        case MIR_ARC_RELEASE:
            fprintf(data->out, "    casprix_native_arc_release(");
            c_emit_value(data->out, func, inst->as.refop.ptr, NULL);
            fprintf(data->out, ");\n");
            break;
        case MIR_DROP:
            /* Production lowering emits ARC_RELEASE. DROP remains rejected by
             * the native capability profiles; emit-c keeps the historical
             * release elaboration if a DROP instruction is present. */
            fprintf(data->out, "    casprix_native_arc_release(");
            c_emit_value(data->out, func, inst->as.refop.ptr, NULL);
            fprintf(data->out, ");\n");
            break;
        case MIR_NOP:
        case MIR_DEBUGLOC:
            break;
        case MIR_BR:
            fprintf(data->out, "    { ");
            c_emit_jump(data, inst->as.br.target);
            fprintf(data->out, " }\n");
            break;
        case MIR_CONDBR:
            fprintf(data->out, "    if (");
            c_emit_value(data->out, func, inst->as.condbr.cond, NULL);
            fprintf(data->out, ") { ");
            c_emit_jump(data, inst->as.condbr.true_bb);
            fprintf(data->out, " } else { ");
            c_emit_jump(data, inst->as.condbr.false_bb);
            fprintf(data->out, " }\n");
            break;
        case MIR_SWITCH:
            fprintf(data->out, "    switch ((int64_t)");
            c_emit_value(data->out, func, inst->as.sw.discriminant, NULL);
            fprintf(data->out, ") {\n");
            for (int i = 0; i < inst->as.sw.n_cases; i++) {
                fprintf(data->out, "        case %lld: { ", (long long)inst->as.sw.case_values[i]);
                c_emit_jump(data, inst->as.sw.targets[i]);
                fprintf(data->out, " }\n");
            }
            fprintf(data->out, "        default: { ");
            c_emit_jump(data, inst->as.sw.default_bb);
            fprintf(data->out, " }\n");
            fprintf(data->out, "    }\n");
            break;
        case MIR_RET:
            fprintf(data->out, c_is_main(func) ? "    return (int32_t)" : "    return ");
            c_emit_value(data->out, func, inst->as.ret.value, func->return_type);
            fprintf(data->out, ";\n");
            break;
        case MIR_RET_VOID:
            fprintf(data->out, c_is_main(func) ? "    return 0;\n" : "    return;\n");
            break;
        case MIR_UNREACHABLE:
            fprintf(data->out, "    cpx_fail(\"%s\");\n", mir_trap_message(inst->as.trap));
            break;
        default:
            fprintf(data->out, "    /* unsupported MIR opcode %d */\n", inst->opcode);
            data->had_error = true;
            break;
    }
}

static bool c_finalize(MirBackend* self, const char* output_path) {
    CBackendData* data = (CBackendData*)self->data;
    (void)output_path;
    if (data->out) {
        fclose(data->out);
        data->out = NULL;
    }
    return !data->had_error;
}

static void c_destroy(MirBackend* self) {
    CBackendData* data = (CBackendData*)self->data;
    if (data) {
        if (data->out) fclose(data->out);
        free(data);
    }
    free(self);
}

MirBackend* mir_backend_create_c(MirBackendConfig config) {
    MirBackend* backend = (MirBackend*)calloc(1, sizeof(MirBackend));
    CBackendData* data = (CBackendData*)calloc(1, sizeof(CBackendData));
    if (!backend || !data) {
        free(backend);
        free(data);
        return NULL;
    }

    backend->name = "c";
    backend->config = config;
    backend->begin_module = c_begin_module;
    backend->end_module = c_end_module;
    backend->begin_function = c_begin_function;
    backend->end_function = c_end_function;
    backend->emit_inst = c_emit_inst;
    backend->emit_block_label = c_emit_block_label;
    backend->finalize = c_finalize;
    backend->destroy = c_destroy;
    backend->data = data;
    return backend;
}
