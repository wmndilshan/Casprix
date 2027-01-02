#include "compiler/ir/mir_backend_caps.h"
#include "compiler/ir/mir_x86_64_direct.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static bool direct_frame_exceeds_guard_page(MirFunction* func, size_t* aligned_out) {
    size_t raw = 0;
    size_t aligned = 0;
    if (!mir_x86_64_direct_local_end(func, &raw)) {
        if (aligned_out) *aligned_out = SIZE_MAX;
        return true;
    }
    if (!mir_x86_64_direct_compute_frame_with_outgoing(
            raw, mir_x86_64_direct_outgoing_bytes(func), &aligned)) {
        if (aligned_out) *aligned_out = aligned ? aligned : SIZE_MAX;
        return true;
    }
    if (aligned_out) *aligned_out = aligned;
    return false;
}

const char* mir_capability_profile_name(MirCapabilityProfile profile) {
    switch (profile) {
        case MIR_CAP_LEGACY_NATIVE: return "legacy-native";
        case MIR_CAP_CVM:           return "cvm";
        case MIR_CAP_EMIT_C:        return "emit-c";
        case MIR_CAP_MIR_C_NATIVE:  return "mir-c-native";
        case MIR_CAP_MIR_X86_ASM:   return "mir-x86-asm";
        case MIR_CAP_MIR_X86_64_DIRECT: return "mir-x86-64-direct";
        case MIR_CAP_VM_BYTECODE:   return "vm-bytecode";
        case MIR_CAP_JIT_PACKAGE:   return "jit-package";
        default:                    return "unknown";
    }
}

static bool opcode_supported_emit_c(MirOpcode op) {
    switch (op) {
        case MIR_NOP:
        case MIR_DEBUGLOC:
        case MIR_UNDEF:
        case MIR_CONST_INT:
        case MIR_CONST_FLOAT:
        case MIR_CONST_BOOL:
        case MIR_CONST_NULL:
        case MIR_CONST_STRING:
        case MIR_CONST_FUNC:
        case MIR_GLOBAL_ADDR:
        case MIR_ALLOCA:
        case MIR_LOAD:
        case MIR_STORE:
        case MIR_GET_FIELD_PTR:
        case MIR_GET_ELEM_PTR:
        case MIR_ADD: case MIR_SUB: case MIR_MUL: case MIR_DIV: case MIR_MOD:
        case MIR_FADD: case MIR_FSUB: case MIR_FMUL: case MIR_FDIV: case MIR_FNEG:
        case MIR_NEG: case MIR_BNOT: case MIR_LOGIC_NOT:
        case MIR_BAND: case MIR_BOR: case MIR_BXOR: case MIR_SHL: case MIR_SHR: case MIR_USHR:
        case MIR_LOGIC_AND: case MIR_LOGIC_OR:
        case MIR_CMP_EQ: case MIR_CMP_NE: case MIR_CMP_LT: case MIR_CMP_LE:
        case MIR_CMP_GT: case MIR_CMP_GE:
        case MIR_CAST: case MIR_BITCAST: case MIR_TRUNC: case MIR_ZEXT: case MIR_SEXT:
        case MIR_SITOFP: case MIR_FPTOSI:
        case MIR_BR: case MIR_CONDBR: case MIR_SWITCH:
        case MIR_RET: case MIR_RET_VOID:
        case MIR_UNREACHABLE:
        case MIR_CALL: case MIR_CALL_INDIRECT: case MIR_METHOD_ADDR:
        case MIR_PHI:
        case MIR_COPY: case MIR_MOVE: case MIR_BORROW: case MIR_BORROW_MUT:
        case MIR_OBJ_ALLOC:
        case MIR_ARC_RETAIN:
        case MIR_ARC_RELEASE:
        case MIR_DROP:
            return true;
        case MIR_SUSPEND:
            return false;
        default:
            return false;
    }
}

static bool opcode_supported_mir_c_native(MirOpcode op) {
    /* Ordinary class allocation uses the shared native class runtime.
     * DROP lowers to collector-aware release; suspend remains unsupported. */
    if (op == MIR_SUSPEND)
        return false;
    return opcode_supported_emit_c(op);
}

static bool opcode_supported_mir_x86_asm(MirOpcode op) {
    /* Current x86 MIR backend only lowers MIR_VEC_*; scalars are comments. */
    return mir_opcode_is_vec(op) || op == MIR_NOP || op == MIR_DEBUGLOC;
}

static bool opcode_supported_mir_x86_64_direct(MirOpcode op) {
    switch (op) {
        case MIR_NOP: case MIR_DEBUGLOC:
        case MIR_CONST_INT: case MIR_CONST_BOOL: case MIR_CONST_NULL: case MIR_CONST_STRING: case MIR_COPY:
        case MIR_CONST_FUNC: case MIR_CALL_INDIRECT: case MIR_METHOD_ADDR:
        case MIR_MOVE: case MIR_BORROW: case MIR_BORROW_MUT:
        case MIR_OBJ_ALLOC: case MIR_ARC_RETAIN: case MIR_ARC_RELEASE: case MIR_DROP:
        case MIR_ADD: case MIR_SUB: case MIR_MUL: case MIR_DIV: case MIR_MOD:
        case MIR_NEG:
        case MIR_BAND: case MIR_BOR: case MIR_BXOR: case MIR_BNOT:
        case MIR_LOGIC_NOT:
        case MIR_SHL: case MIR_SHR: case MIR_USHR:
        case MIR_BITCAST: case MIR_ZEXT: case MIR_SEXT: case MIR_TRUNC:
        case MIR_CMP_EQ: case MIR_CMP_NE: case MIR_CMP_LT: case MIR_CMP_LE:
        case MIR_CMP_GT: case MIR_CMP_GE:
        case MIR_BR: case MIR_CONDBR: case MIR_PHI:
        case MIR_CALL:
        case MIR_ALLOCA: case MIR_LOAD: case MIR_STORE: case MIR_GLOBAL_ADDR:
        case MIR_GET_FIELD_PTR: case MIR_GET_ELEM_PTR:
        case MIR_RET: case MIR_RET_VOID: case MIR_UNREACHABLE:
            return true;
        default:
            return false;
    }
}

static bool opcode_ok(MirCapabilityProfile profile, MirOpcode op) {
    switch (profile) {
        case MIR_CAP_EMIT_C:      return opcode_supported_emit_c(op);
        case MIR_CAP_MIR_C_NATIVE: return opcode_supported_mir_c_native(op);
        case MIR_CAP_CVM:         return mir_cvm_opcode_supported(op);
        case MIR_CAP_MIR_X86_ASM: return opcode_supported_mir_x86_asm(op);
        case MIR_CAP_MIR_X86_64_DIRECT:
            return opcode_supported_mir_x86_64_direct(op);
        case MIR_CAP_VM_BYTECODE:
            /* Only opcodes with complete (non-placeholder) encodings. */
            switch (op) {
                case MIR_NOP: case MIR_DEBUGLOC:
                case MIR_CONST_INT: case MIR_CONST_FLOAT: case MIR_CONST_BOOL:
                case MIR_ADD: case MIR_SUB: case MIR_MUL:
                case MIR_CMP_EQ:
                case MIR_RET: case MIR_RET_VOID:
                case MIR_ARC_RETAIN: case MIR_ARC_RELEASE:
                    return true;
                default:
                    return false;
            }
        case MIR_CAP_JIT_PACKAGE:
            /* Standalone JIT packaging is incomplete. */
            return false;
        case MIR_CAP_LEGACY_NATIVE:
            return true;
        default:
            return false;
    }
}

static bool direct_type_is_integer(MirType* type) {
    return type && (type->kind == MIR_TYPE_I8 || type->kind == MIR_TYPE_I16 ||
                    type->kind == MIR_TYPE_I32 || type->kind == MIR_TYPE_I64 ||
                    type->kind == MIR_TYPE_U8 || type->kind == MIR_TYPE_U16 ||
                    type->kind == MIR_TYPE_U32 || type->kind == MIR_TYPE_U64);
}

static unsigned direct_int_width(MirType* type) {
    int size;
    if (!direct_type_is_integer(type)) return 0;
    size = mir_type_size(type);
    if (size != 1 && size != 2 && size != 4 && size != 8) return 0;
    return (unsigned)size * 8u;
}

static bool direct_fail(FILE* diag, MirInst* inst, const char* reason) {
    fprintf(diag,
            "MIR_CAPABILITY: backend 'mir-x86-64-direct' rejects %s at %d:%d\n",
            reason, inst ? inst->src_line : 0, inst ? inst->src_col : 0);
    return false;
}

/* The __casprix prefix belongs to the backend's own labels. The lowering also
 * uses it for the functions it makes out of top-level statements; when they are
 * the whole program, __casprix_entry is what the emitter names main. */
static bool direct_symbol_ok(const char* name) {
    if (!name || name[0] == '\0') return false;
    if (strncmp(name, "__casprix", 9) == 0)
        return mir_x86_64_direct_is_entry(name) ||
               strcmp(name, "__casprix_toplevel") == 0 ||
               strcmp(name, "__casprix_user_main") == 0 ||
               strncmp(name, "__casprix_class_id_", 19) == 0;
    if (!((name[0] >= 'A' && name[0] <= 'Z') ||
          (name[0] >= 'a' && name[0] <= 'z') || name[0] == '_'))
        return false;
    for (const char* p = name + 1; *p; p++) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
              (*p >= '0' && *p <= '9') || *p == '_'))
            return false;
    }
    return true;
}

static bool direct_scalar_type(MirType* type) {
    return type && (type->kind == MIR_TYPE_BOOL || direct_type_is_integer(type));
}

/* A borrowed object is its address, like the object. */
static MirType* without_borrow(MirType* type) {
    return type && (type->kind == MIR_TYPE_REF || type->kind == MIR_TYPE_MUT_REF) &&
           type->as.ref.pointee && type->as.ref.pointee->kind == MIR_TYPE_PTR
        ? type->as.ref.pointee : type;
}

static bool direct_same_type(MirType* a, MirType* b) {
    a = without_borrow(a);
    b = without_borrow(b);
    if (!a || !b || a->kind != b->kind) return false;
    if (a->kind == MIR_TYPE_PTR)
        return direct_same_type(a->as.ptr.pointee, b->as.ptr.pointee);
    if (a->kind == MIR_TYPE_ARRAY)
        return a->as.array.count == b->as.array.count &&
               direct_same_type(a->as.array.elem, b->as.array.elem);
    if (a->kind == MIR_TYPE_STRUCT) return a == b;
    if (a->kind == MIR_TYPE_FUNC) {
        if (a->as.func.n_params != b->as.func.n_params ||
            !direct_same_type(a->as.func.ret, b->as.func.ret))
            return false;
        for (int i = 0; i < a->as.func.n_params; i++)
            if (!direct_same_type(a->as.func.params[i], b->as.func.params[i])) return false;
    }
    return true;
}

/* A code address. It is only ever read from or written to a closure object. */
static bool direct_code_type(MirType* type) {
    return type && type->kind == MIR_TYPE_FUNC && type->as.func.ret &&
           type->as.func.n_params >= 0 &&
           (type->as.func.n_params == 0 || type->as.func.params);
}

static bool direct_value_type(MirType* type) {
    return direct_scalar_type(type) || direct_code_type(type) || mir_x86_64_direct_supported_pointer(type) ||
           (type && (type->kind == MIR_TYPE_REF || type->kind == MIR_TYPE_MUT_REF) &&
            mir_x86_64_direct_supported_object(type));
}

/* A pointer to an array addresses its elements. The builder keeps the
 * pointer-to-array type on GET_ELEM_PTR, and the load or store names the
 * element width. */
static bool direct_address_type(MirType* type) {
    return mir_x86_64_direct_supported_pointer(type) ||
           (type && (type->kind == MIR_TYPE_REF || type->kind == MIR_TYPE_MUT_REF) &&
            mir_x86_64_direct_supported_object(type->as.ref.pointee));
}

static MirType* direct_pointee(MirType* type) {
    if (!type) return NULL;
    if (type->kind == MIR_TYPE_PTR) return type->as.ptr.pointee;
    if (type->kind == MIR_TYPE_REF || type->kind == MIR_TYPE_MUT_REF)
        return type->as.ref.pointee;
    return NULL;
}

static bool direct_mem_access_ok(MirType* ptr_type, MirType* access) {
    MirType* pointee;
    if (!direct_address_type(ptr_type) || !direct_value_type(access))
        return false;
    pointee = direct_pointee(ptr_type);
    if (direct_same_type(pointee, access)) return true;
    if (!pointee || pointee->kind != MIR_TYPE_ARRAY) return false;
    return direct_scalar_type(pointee->as.array.elem) &&
           direct_same_type(pointee->as.array.elem, access);
}

static MirInst* direct_def(MirFunction* func, MirValueId id);

static bool direct_class_pointer(MirType* type) {
    return type && type->kind == MIR_TYPE_PTR && type->as.ptr.pointee &&
           (type->as.ptr.pointee->kind == MIR_TYPE_I8 ||
            type->as.ptr.pointee->kind == MIR_TYPE_U8);
}

static bool direct_class_ref_or_ptr(MirType* type) {
    if (!type) return false;
    if (direct_class_pointer(type)) return true;
    return (type->kind == MIR_TYPE_REF || type->kind == MIR_TYPE_MUT_REF) &&
           direct_class_pointer(type->as.ref.pointee);
}

static bool direct_class_object(MirFunction* func, MirValueId id, unsigned char* seen) {
    MirInst* def;
    MirType* type;
    if (!func || id == MIR_VALUE_NONE || id >= func->next_value_id) return false;
    /* 1: being visited. A phi that reaches itself through a loop gets no
     * further source from there; the other sources decide, and one that is
     * not an object fails every phi up to the value that was asked about. */
    if (seen[id] == 1) return true;
    if (seen[id] == 2) return true;
    if (seen[id] == 3) return false;
    seen[id] = 1;
    type = mir_function_value_type(func, id);
    if (!direct_class_ref_or_ptr(type)) {
        seen[id] = 3;
        return false;
    }
    for (int i = 0; i < func->param_count; i++) {
        if (func->params[i].value_id == id) {
            seen[id] = 2;
            return true;
        }
    }
    def = direct_def(func, id);
    if (!def) {
        seen[id] = 3;
        return false;
    }
    switch (def->opcode) {
        case MIR_OBJ_ALLOC:
        case MIR_CONST_NULL:
        case MIR_CONST_STRING:
        case MIR_LOAD:
        case MIR_CALL:
        case MIR_CALL_INDIRECT:
        case MIR_BITCAST: /* a small enum value, see mir_lower_enums.c */
            seen[id] = 2;
            return true;
        case MIR_COPY:
        case MIR_MOVE:
        case MIR_BORROW:
        case MIR_BORROW_MUT:
            if (direct_class_object(func, def->as.transfer.source, seen)) {
                seen[id] = 2;
                return true;
            }
            break;
        case MIR_PHI: {
            int ok = def->as.phi.n_edges > 0;
            for (int e = 0; ok && e < def->as.phi.n_edges; e++)
                ok = direct_class_object(func, def->as.phi.edges[e].value, seen);
            if (ok) {
                seen[id] = 2;
                return true;
            }
            break;
        }
        default:
            break;
    }
    seen[id] = 3;
    return false;
}

/* A reference, also through a borrow of it. The borrow of a variable is the
 * address of its stack slot instead and can have the same type. */
static bool direct_managed_reference(MirFunction* func, MirValueId id) {
    unsigned char* seen;
    bool ok;
    if (direct_class_pointer(mir_function_value_type(func, id))) return true;
    seen = (unsigned char*)calloc(func->next_value_id, 1);
    ok = seen && direct_class_object(func, id, seen);
    free(seen);
    return ok;
}

static bool direct_class_field_ptr(MirFunction* func, MirValueId id) {
    MirInst* def = direct_def(func, id);
    unsigned char* seen;
    bool ok;
    if (!def || def->opcode != MIR_GET_FIELD_PTR || def->as.gep.field_index < 0)
        return false;
    if (!direct_class_ref_or_ptr(mir_function_value_type(func, def->as.gep.base)))
        return false;
    seen = (unsigned char*)calloc(func->next_value_id, 1);
    if (!seen) return false;
    ok = direct_class_object(func, def->as.gep.base, seen);
    free(seen);
    return ok;
}

static bool direct_is_heap_array_obj(MirFunction* func, MirValueId id,
                                     unsigned char* seen) {
    MirInst* def;
    if (!func || id == MIR_VALUE_NONE || id >= func->next_value_id) return false;
    if (seen[id] == 2) return true;
    if (seen[id] == 1 || seen[id] == 3) return false;
    seen[id] = 1;
    def = direct_def(func, id);
    if (!def) {
        seen[id] = 3;
        return false;
    }
    if (def->opcode == MIR_OBJ_ALLOC &&
        def->as.obj_alloc.alloc_kind == MIR_ALLOC_ARRAY) {
        seen[id] = 2;
        return true;
    }
    if ((def->opcode == MIR_COPY || def->opcode == MIR_MOVE ||
         def->opcode == MIR_BORROW || def->opcode == MIR_BORROW_MUT) &&
        direct_is_heap_array_obj(func, def->as.transfer.source, seen)) {
        seen[id] = 2;
        return true;
    }
    if (def->opcode == MIR_GET_ELEM_PTR &&
        direct_is_heap_array_obj(func, def->as.gep.base, seen)) {
        seen[id] = 2;
        return true;
    }
    if (def->opcode == MIR_GET_FIELD_PTR &&
        def->as.gep.field_index == 2 &&
        direct_is_heap_array_obj(func, def->as.gep.base, seen)) {
        seen[id] = 2;
        return true;
    }
    if (def->opcode == MIR_LOAD && def->as.mem.ptr != MIR_VALUE_NONE) {
        int acc = 0;
        for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
            for (MirInst* st = bb->first; st; st = st->next) {
                if (st->opcode != MIR_STORE || st->as.mem.ptr != def->as.mem.ptr)
                    continue;
                if (!direct_is_heap_array_obj(func, st->as.mem.value, seen)) {
                    acc = -1;
                    break;
                }
                acc = 1;
            }
            if (acc < 0) break;
        }
        if (acc == 1) {
            seen[id] = 2;
            return true;
        }
    }
    if (def->opcode == MIR_PHI && def->as.phi.n_edges > 0) {
        int ok = 1;
        for (int e = 0; ok && e < def->as.phi.n_edges; e++)
            ok = direct_is_heap_array_obj(func, def->as.phi.edges[e].value, seen);
        if (ok) {
            seen[id] = 2;
            return true;
        }
    }
    seen[id] = 3;
    return false;
}

static bool direct_heap_array_ptr(MirFunction* func, MirValueId id) {
    unsigned char* seen;
    bool ok;
    if (!func || !mir_x86_64_direct_supported_pointer(mir_function_value_type(func, id)))
        return false;
    seen = (unsigned char*)calloc(func->next_value_id, 1);
    if (!seen) return false;
    ok = direct_is_heap_array_obj(func, id, seen);
    free(seen);
    return ok;
}

static bool direct_heap_elem_ptr(MirFunction* func, MirValueId id) {
    MirInst* def = direct_def(func, id);
    if (!def || def->opcode != MIR_GET_ELEM_PTR) return false;
    return direct_heap_array_ptr(func, def->as.gep.base);
}

static bool direct_class_name_ok(const char* name);
static bool direct_managed_layout_ok(int size, const int* offsets, int count);

static bool direct_alloc_supported(const MirInst* inst, bool check_direct_name) {
    const char* name;
    int size;
    int count;
    const int* offsets;
    if (!inst || inst->opcode != MIR_OBJ_ALLOC) return false;
    name = inst->as.obj_alloc.class_name;
    size = inst->as.obj_alloc.size;
    count = inst->as.obj_alloc.managed_field_count;
    offsets = inst->as.obj_alloc.managed_offsets;
    switch (inst->as.obj_alloc.alloc_kind) {
        case MIR_ALLOC_CLASS:
            if (check_direct_name) {
                if (!direct_class_name_ok(name)) return false;
            } else {
                if (!name || !name[0] || name[0] == '$' || name[0] == '_') return false;
            }
            return direct_managed_layout_ok(size, offsets, count);
        case MIR_ALLOC_ARRAY: {
            int64_t len = inst->as.obj_alloc.array_length;
            int32_t esz = inst->as.obj_alloc.array_elem_size;
            if (esz == 0 && len == 0) {
                /* Legacy constructed MIR fixture fallback using raw size/offsets. */
                if (count > 64) return false;
                return size >= 16 && direct_managed_layout_ok(size, offsets, count);
            }
            if (len < 0 || (esz != 1 && esz != 2 && esz != 4 && esz != 8)) return false;
            if (inst->as.obj_alloc.managed_elements && esz != 8) return false;
            return (uint64_t)len <= (SIZE_MAX - 16u) / (size_t)esz;
        }
        case MIR_ALLOC_CLOSURE:
            return direct_managed_layout_ok(size, offsets, count);
        case MIR_ALLOC_VAR:
        default:
            return false;
    }
}

static bool direct_class_name_ok(const char* name) {
    const char* p;
    if (!name || !name[0] || name[0] == '$' || name[0] == '_') return false;
    for (p = name; *p; p++) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
              (*p >= '0' && *p <= '9') || *p == '_' ||
              (*p == '.' && p > name))) /* Enum.Variant */
            return false;
    }
    return true;
}

static bool direct_managed_layout_ok(int size, const int* offsets, int count) {
    if (size < 16 || count < 0 || (count > 0 && !offsets)) return false;
    for (int i = 0; i < count; i++) {
        int off = offsets[i];
        if (off < (int)sizeof(void*) || off % (int)sizeof(void*) != 0 ||
            off > size || (int)sizeof(void*) > size - off) return false;
        for (int j = 0; j < i; j++)
            if (offsets[j] == off) return false;
    }
    return true;
}

static bool direct_validate_defined(MirFunction* func, FILE* diag);
static bool direct_validate_module_body(MirModule* module, FILE* diag);
static bool direct_prepare_capture(MirModule* module);
static void direct_release_capture(void);

bool mir_x86_64_direct_validate(MirModule* module, FILE* diag) {
    bool ok;
    if (!diag) diag = stderr;
    if (!module) {
        fprintf(diag, "MIR_CAPABILITY: direct x86-64 backend received a null module\n");
        return false;
    }
    if (!direct_prepare_capture(module)) {
        fprintf(diag, "MIR_CAPABILITY: direct x86-64 pointer-capture analysis failed\n");
        return false;
    }
    ok = direct_validate_module_body(module, diag);
    direct_release_capture();
    return ok;
}

static bool direct_validate_module_body(MirModule* module, FILE* diag) {
    int defined_main = 0;
    int seen = 0;
    if (!diag) diag = stderr;
    if (!module) {
        fprintf(diag, "MIR_CAPABILITY: direct x86-64 backend received a null module\n");
        return false;
    }
    for (int i = 0; i < module->global_count; i++) {
        if (!direct_value_type(module->globals[i].type) ||
            !mir_x86_64_direct_supported_object(module->globals[i].type)) {
            fprintf(diag, "MIR_CAPABILITY: direct x86-64 module variable '%s' is not a supported scalar or pointer\n",
                    module->globals[i].name ? module->globals[i].name : "?");
            return false;
        }
    }
    for (int c = 0; c < module->class_count; c++) {
        const MirClass* type = module->classes[c];
        for (int m = 0; m < type->method_count; m++) {
            MirFunction* code = type->methods[m]
                ? mir_module_find_function(module, type->methods[m]) : NULL;
            if (type->methods[m] && (!code || code->is_extern)) {
                fprintf(diag, "MIR_CAPABILITY: direct x86-64 method '%s' of class '%s' has no code\n",
                        type->methods[m], type->name);
                return false;
            }
        }
    }
    for (MirFunction* f = module->func_list; f; f = f->next_func) seen++;
    if (seen != module->func_count || seen < 1) {
        fprintf(diag, "MIR_CAPABILITY: direct x86-64 backend requires a defined main function\n");
        return false;
    }
    for (MirFunction* f = module->func_list; f; f = f->next_func) {
        if (!direct_symbol_ok(f->name)) {
            fprintf(diag, "MIR_CAPABILITY: direct x86-64 function symbol is not usable\n");
            return false;
        }
        for (MirFunction* other = f->next_func; other; other = other->next_func) {
            if (other->name && strcmp(other->name, f->name) == 0) {
                fprintf(diag, "MIR_CAPABILITY: direct x86-64 duplicate function symbol\n");
                return false;
            }
        }
        if (!f->return_type ||
            !(f->return_type->kind == MIR_TYPE_VOID || direct_value_type(f->return_type))) {
            fprintf(diag, "MIR_CAPABILITY: direct x86-64 function '%s' return type is not a supported scalar or pointer\n",
                    f->name);
            return false;
        }
        if (f->param_count < 0 || (f->param_count > 0 && !f->params)) {
            fprintf(diag, "MIR_CAPABILITY: direct x86-64 function '%s' has a malformed parameter list\n",
                    f->name);
            return false;
        }
        for (int i = 0; i < f->param_count; i++) {
            if (!direct_value_type(f->params[i].type)) {
                fprintf(diag, "MIR_CAPABILITY: direct x86-64 function '%s' parameter is not a supported scalar or pointer\n",
                        f->name);
                return false;
            }
        }
        if (f->is_extern) {
            if (f->is_async || f->block_count != 0 || f->entry_block) {
                fprintf(diag, "MIR_CAPABILITY: direct x86-64 extern '%s' is not a scalar declaration\n",
                        f->name);
                return false;
            }
            continue;
        }
        if (f->is_async) {
            fprintf(diag, "MIR_CAPABILITY: direct x86-64 backend rejects async function '%s'\n", f->name);
            return false;
        }
        if (mir_x86_64_direct_is_entry(f->name)) defined_main++;
        if (!direct_validate_defined(f, diag)) return false;
    }
    if (defined_main != 1) {
        fprintf(diag, "MIR_CAPABILITY: direct x86-64 backend requires exactly one defined main function\n");
        return false;
    }
    return true;
}

static MirInst* direct_def(MirFunction* func, MirValueId id) {
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (MirInst* inst = bb->first; inst; inst = inst->next) {
            if (inst->result == id) return inst;
        }
    }
    return NULL;
}

/* 2 = address whose lifetime is the caller, a parameter, or a call that
 * was not given a local address. 3 = address derived from a local object.
 * A call result is local when the result is a pointer and any argument is
 * local: identity(&x) must not look like a callee-owned pointer. */
static bool direct_ptr_kind(const MirType* type) {
    return type && (type->kind == MIR_TYPE_PTR ||
                    type->kind == MIR_TYPE_REF ||
                    type->kind == MIR_TYPE_MUT_REF);
}

static int direct_ptr_class(MirFunction* func, MirValueId id, unsigned char* state) {
    MirInst* def;
    if (!func || id == MIR_VALUE_NONE || id >= func->next_value_id) return 3;
    if (state[id] == 2 || state[id] == 3) return state[id];
    if (state[id] == 1) return 2;
    for (int i = 0; i < func->param_count; i++) {
        if (func->params[i].value_id == id) {
            state[id] = 2;
            return 2;
        }
    }
    state[id] = 1;
    def = direct_def(func, id);
    if (!def) {
        state[id] = 3;
        return 3;
    }
    switch (def->opcode) {
        case MIR_ALLOCA:
            state[id] = 3;
            return 3;
        case MIR_GET_ELEM_PTR:
            if (direct_heap_array_ptr(func, def->as.gep.base)) {
                state[id] = 3;
                return 3;
            }
            /* fallthrough */
        case MIR_GET_FIELD_PTR:
            if (def->opcode == MIR_GET_FIELD_PTR &&
                direct_heap_array_ptr(func, def->as.gep.base)) {
                state[id] = 3;
                return 3;
            }
            /* fallthrough */
        case MIR_COPY:
        case MIR_MOVE:
        case MIR_BORROW:
        case MIR_BORROW_MUT:
        case MIR_CAST:
        case MIR_BITCAST: {
            MirValueId src = (def->opcode == MIR_CAST || def->opcode == MIR_BITCAST)
                ? def->as.unary.operand
                : (def->opcode == MIR_GET_FIELD_PTR || def->opcode == MIR_GET_ELEM_PTR)
                    ? def->as.gep.base
                    : def->as.transfer.source;
            /* A number that became a pointer is the address of nothing here. */
            int cls = mir_type_is_integer(mir_function_value_type(func, src))
                ? 2 : direct_ptr_class(func, src, state);
            state[id] = (unsigned char)cls;
            return cls;
        }
        case MIR_PHI: {
            int local = 0;
            for (int e = 0; e < def->as.phi.n_edges; e++) {
                if (direct_ptr_class(func, def->as.phi.edges[e].value, state) == 3)
                    local = 1;
            }
            state[id] = local ? 3 : 2;
            return state[id];
        }
        case MIR_OBJ_ALLOC:
        case MIR_CONST_NULL:
        case MIR_CONST_STRING:
        case MIR_GLOBAL_ADDR:
        case MIR_LOAD:
            state[id] = 2;
            return 2;
        case MIR_CALL:
        case MIR_CALL_INDIRECT: {
            int local = 0;
            if (direct_ptr_kind(def->type) && def->as.call.args) {
                for (int a = 0; a < def->as.call.n_args; a++) {
                    if (direct_ptr_kind(mir_function_value_type(func, def->as.call.args[a])) &&
                        direct_ptr_class(func, def->as.call.args[a], state) == 3)
                        local = 1;
                }
            }
            state[id] = local ? 3 : 2;
            return state[id];
        }
        default:
            state[id] = 3;
            return 3;
    }
}

static bool direct_pointer_escapes(MirFunction* func, MirValueId id) {
    unsigned char* state;
    int cls;
    if (!func || func->next_value_id == 0) return true;
    state = (unsigned char*)calloc(func->next_value_id, 1);
    if (!state) return true;
    cls = direct_ptr_class(func, id, state);
    free(state);
    return cls == 3;
}

/* Per-parameter summary: a pointer parameter is capturing when a value
 * derived from it is stored or passed to a capturing callee parameter.
 * Returning the pointer is not capture. Unknown and extern callees capture
 * unless the extern carries an explicit noncapturing contract. */
typedef struct DirectCap {
    MirFunction* fn;
    unsigned char* cap;
    int n;
} DirectCap;

static DirectCap* g_caps = NULL;
static int g_caps_n = 0;

static void direct_release_capture(void) {
    if (g_caps) {
        for (int i = 0; i < g_caps_n; i++) free(g_caps[i].cap);
    }
    free(g_caps);
    g_caps = NULL;
    g_caps_n = 0;
}

static DirectCap* direct_cap_lookup(MirFunction* fn) {
    for (int i = 0; i < g_caps_n; i++) {
        if (g_caps[i].fn == fn) return &g_caps[i];
    }
    return NULL;
}

static bool direct_derived_from(MirFunction* fn, MirValueId id, MirValueId param,
                                unsigned char* seen) {
    MirInst* def;
    if (!fn || id == MIR_VALUE_NONE || id >= fn->next_value_id) return false;
    if (id == param) return true;
    if (seen[id]) return false;
    seen[id] = 1;
    def = direct_def(fn, id);
    if (!def) return false;
    switch (def->opcode) {
        case MIR_COPY:
        case MIR_MOVE:
        case MIR_BORROW:
        case MIR_BORROW_MUT:
            return direct_derived_from(fn, def->as.transfer.source, param, seen);
        case MIR_CAST:
        case MIR_BITCAST:
            return direct_derived_from(fn, def->as.unary.operand, param, seen);
        case MIR_GET_FIELD_PTR:
        case MIR_GET_ELEM_PTR:
            return direct_derived_from(fn, def->as.gep.base, param, seen);
        case MIR_PHI:
            for (int e = 0; e < def->as.phi.n_edges; e++) {
                if (direct_derived_from(fn, def->as.phi.edges[e].value, param, seen))
                    return true;
            }
            return false;
        default:
            return false;
    }
}

static bool direct_param_reaches_capture(MirFunction* fn, int param_index) {
    MirValueId param;
    unsigned char* seen;
    if (!fn || param_index < 0 || param_index >= fn->param_count) return true;
    if (!direct_ptr_kind(fn->params[param_index].type)) return false;
    if (fn->next_value_id <= 0) return false;
    param = fn->params[param_index].value_id;
    seen = (unsigned char*)calloc((size_t)fn->next_value_id, 1);
    if (!seen) return true;
    for (MirBlock* bb = fn->block_list; bb; bb = bb->next_block) {
        for (MirInst* inst = bb->first; inst; inst = inst->next) {
            if (inst->opcode == MIR_STORE) {
                MirType* stored = mir_function_value_type(fn, inst->as.mem.value);
                memset(seen, 0, (size_t)fn->next_value_id);
                if (direct_ptr_kind(stored) &&
                    direct_derived_from(fn, inst->as.mem.value, param, seen)) {
                    free(seen);
                    return true;
                }
            } else if (inst->opcode == MIR_CALL || inst->opcode == MIR_CALL_INDIRECT) {
                /* The target of an indirect call is unknown, so it captures. */
                MirFunction* callee = fn->parent && inst->as.call.func_name
                    ? mir_module_find_function(fn->parent, inst->as.call.func_name)
                    : NULL;
                for (int a = 0; a < inst->as.call.n_args; a++) {
                    MirValueId arg = inst->as.call.args ? inst->as.call.args[a] : MIR_VALUE_NONE;
                    MirType* ty = mir_function_value_type(fn, arg);
                    memset(seen, 0, (size_t)fn->next_value_id);
                    if (!direct_ptr_kind(ty) ||
                        !direct_derived_from(fn, arg, param, seen))
                        continue;
                    if (!callee || callee->is_extern) {
                        if (!callee || !callee->noncapturing) {
                            free(seen);
                            return true;
                        }
                    } else {
                        DirectCap* summary = direct_cap_lookup(callee);
                        if (!summary || a >= summary->n || !summary->cap ||
                            summary->cap[a]) {
                            free(seen);
                            return true;
                        }
                    }
                }
            }
        }
    }
    free(seen);
    return false;
}

static bool direct_prepare_capture(MirModule* module) {
    int defined = 0;
    int filled = 0;
    bool changed = true;
    int rounds = 0;
    int limit;
    direct_release_capture();
    if (!module) return false;
    for (MirFunction* fn = module->func_list; fn; fn = fn->next_func) {
        if (!fn->is_extern) defined++;
    }
    if (defined == 0) return true;
    g_caps = (DirectCap*)calloc((size_t)defined, sizeof(DirectCap));
    if (!g_caps) return false;
    g_caps_n = defined;
    for (MirFunction* fn = module->func_list; fn; fn = fn->next_func) {
        if (fn->is_extern) continue;
        if (fn->param_count > 0 && !fn->params) {
            direct_release_capture();
            return false;
        }
        g_caps[filled].fn = fn;
        g_caps[filled].n = fn->param_count;
        if (fn->param_count > 0) {
            g_caps[filled].cap = (unsigned char*)calloc((size_t)fn->param_count, 1);
            if (!g_caps[filled].cap) {
                direct_release_capture();
                return false;
            }
        }
        filled++;
    }
    limit = defined * defined + 2;
    while (changed && rounds < limit) {
        changed = false;
        rounds++;
        for (int i = 0; i < g_caps_n; i++) {
            MirFunction* fn = g_caps[i].fn;
            if (!fn) continue;
            for (int p = 0; p < g_caps[i].n; p++) {
                if (g_caps[i].cap[p]) continue;
                if (!direct_ptr_kind(fn->params[p].type)) continue;
                if (direct_param_reaches_capture(fn, p)) {
                    g_caps[i].cap[p] = 1;
                    changed = true;
                }
            }
        }
    }
    if (changed) {
        for (int i = 0; i < g_caps_n; i++) {
            MirFunction* fn = g_caps[i].fn;
            for (int p = 0; p < g_caps[i].n; p++) {
                if (fn && direct_ptr_kind(fn->params[p].type))
                    g_caps[i].cap[p] = 1;
            }
        }
    }
    return true;
}

static bool direct_arg_retained(MirFunction* callee, int arg_index) {
    DirectCap* summary;
    if (!callee) return true;
    if (callee->is_extern) return !callee->noncapturing;
    summary = direct_cap_lookup(callee);
    if (!summary || !summary->cap || arg_index < 0 || arg_index >= summary->n)
        return true;
    return summary->cap[arg_index] != 0;
}

/* A dispatched call can reach any method in its slot, and only classes the
 * module allocates have objects to dispatch on. */
static bool direct_dispatched_arg_retained(MirFunction* func, MirValueId code, int arg_index) {
    MirModule* module = func->parent;
    for (MirBlock* block = func->block_list; block; block = block->next_block) {
        for (MirInst* inst = block->first; inst; inst = inst->next) {
            if (inst->result != code) continue;
            if (inst->opcode != MIR_METHOD_ADDR) return true;
            for (int c = 0; c < module->class_count; c++) {
                const MirClass* cls = module->classes[c];
                int slot = inst->as.gep.field_index;
                if (slot >= cls->method_count || !cls->methods[slot]) continue;
                if (direct_arg_retained(mir_module_find_function(module, cls->methods[slot]),
                                        arg_index))
                    return true;
            }
            return false;
        }
    }
    return true;
}

static bool direct_validate_defined(MirFunction* func, FILE* diag) {
    MirBlock* block;
    unsigned char* defined;
    uint32_t max_id;
    int inst_count = 0;
    bool saw_return = false;
    MirInst* previous = NULL;

    if (!func->return_type ||
        !(func->return_type->kind == MIR_TYPE_VOID ||
          direct_value_type(func->return_type))) {
        fprintf(diag, "MIR_CAPABILITY: direct x86-64 main return type must be void, bool, an integer, or a supported pointer\n");
        return false;
    }
    if (func->block_count < 1 || !func->entry_block ||
        func->block_list != func->entry_block ||
        func->entry_block->parent != func || func->entry_block->pred_count != 0) {
        fprintf(diag, "MIR_CAPABILITY: direct x86-64 backend requires a predecessor-free entry block\n");
        return false;
    }
    if (func->next_value_id == 0 ||
        func->next_value_id > (uint32_t)func->value_type_capacity) {
        fprintf(diag, "MIR_CAPABILITY: direct x86-64 SSA value ids are outside the allocated frame\n");
        return false;
    }
    max_id = func->next_value_id;
    defined = (unsigned char*)calloc(max_id, 1);
    if (!defined) {
        fprintf(diag, "MIR_CAPABILITY: unable to allocate validation state\n");
        return false;
    }
    for (int p = 0; p < func->param_count; p++) {
        MirValueId id = func->params[p].value_id;
        if (id == MIR_VALUE_NONE || id >= max_id || defined[id]) {
            free(defined);
            fprintf(diag, "MIR_CAPABILITY: direct x86-64 function '%s' parameter is not a distinct SSA value\n",
                    func->name);
            return false;
        }
        defined[id] = 1;
    }
    {
        int seen_blocks = 0;
        for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
            seen_blocks++;
            if (bb->parent != func) {
                free(defined);
                return direct_fail(diag, bb->first, "basic block does not belong to main");
            }
            for (MirBlock* other = bb->next_block; other; other = other->next_block) {
                if (other->id == bb->id) {
                    free(defined);
                    fprintf(diag, "MIR_CAPABILITY: duplicate basic-block id %u\n", bb->id);
                    return false;
                }
            }
        }
        if (seen_blocks != func->block_count) {
            free(defined);
            fprintf(diag, "MIR_CAPABILITY: basic-block list does not match block_count\n");
            return false;
        }
    }

    for (block = func->block_list; block; block = block->next_block) {
    if (block->first && block->first->prev) {
        free(defined);
        return direct_fail(diag, block->first, "malformed instruction chain");
    }
    previous = NULL;
    inst_count = 0;
    {
    bool terminated = false;
    for (MirInst* inst = block->first; inst; inst = inst->next) {
        MirType* result_type = inst->type;
        MirType* lhs_type = NULL;
        MirType* rhs_type = NULL;
        MirValueId operands[2] = { MIR_VALUE_NONE, MIR_VALUE_NONE };
        int operand_count = 0;

        if (inst_count >= block->inst_count || inst->prev != previous || terminated) {
            free(defined);
            return direct_fail(diag, inst, "malformed or post-terminator instruction chain");
        }
        inst_count++;
        if (!opcode_supported_mir_x86_64_direct(inst->opcode)) {
            free(defined);
            return direct_fail(diag, inst, mir_opcode_name(inst->opcode));
        }
        switch (inst->opcode) {
            case MIR_NOP: case MIR_DEBUGLOC:
                if (inst->result != MIR_VALUE_NONE) {
                    free(defined);
                    return direct_fail(diag, inst, "metadata instruction with an SSA result");
                }
                break;
            case MIR_CONST_INT:
                if (!direct_type_is_integer(result_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "integer constant outside supported widths");
                }
                break;
            case MIR_CONST_BOOL:
                if (!result_type || result_type->kind != MIR_TYPE_BOOL) {
                    free(defined);
                    return direct_fail(diag, inst, "boolean constant with non-boolean type");
                }
                break;
            case MIR_CONST_NULL:
                if (!direct_class_pointer(result_type) &&
                    !mir_x86_64_direct_supported_pointer(result_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "null constant is not a supported pointer");
                }
                break;
            case MIR_CONST_STRING:
                if (!direct_class_pointer(result_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "string constant is not a managed pointer");
                }
                break;
            case MIR_CONST_FUNC: {
                MirFunction* target = inst->as.imm_string
                    ? mir_module_find_function(func->parent, inst->as.imm_string) : NULL;
                if (!direct_code_type(result_type) || !target || target->is_extern ||
                    target->is_async ||
                    target->param_count != result_type->as.func.n_params) {
                    free(defined);
                    return direct_fail(diag, inst, "function address is not supported");
                }
                break;
            }
            case MIR_COPY:
            case MIR_MOVE:
                operands[0] = inst->as.transfer.source;
                operand_count = 1;
                break;
            case MIR_BORROW:
            case MIR_BORROW_MUT:
                operands[0] = inst->as.transfer.source;
                operand_count = 1;
                break;
            case MIR_OBJ_ALLOC:
                if (!direct_class_pointer(result_type) ||
                    !direct_alloc_supported(inst, true)) {
                    free(defined);
                    return direct_fail(diag, inst, "managed object allocation is not supported");
                }
                break;
            case MIR_ARC_RETAIN:
            case MIR_ARC_RELEASE:
            case MIR_DROP:
                operands[0] = inst->as.refop.ptr;
                operand_count = 1;
                if (inst->result != MIR_VALUE_NONE ||
                    !direct_managed_reference(func, inst->as.refop.ptr)) {
                    free(defined);
                    return direct_fail(diag, inst, "managed reference operation is not supported");
                }
                break;
            case MIR_ADD: case MIR_SUB: case MIR_MUL: case MIR_DIV: case MIR_MOD:
            case MIR_BAND: case MIR_BOR: case MIR_BXOR:
            case MIR_SHL: case MIR_SHR: case MIR_USHR:
                operands[0] = inst->as.binary.lhs;
                operands[1] = inst->as.binary.rhs;
                operand_count = 2;
                if (!direct_type_is_integer(result_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "integer operation outside supported widths");
                }
                break;
            case MIR_LOGIC_NOT:
                operands[0] = inst->as.unary.operand;
                operand_count = 1;
                if (!result_type || result_type->kind != MIR_TYPE_BOOL) {
                    free(defined);
                    return direct_fail(diag, inst, "logical negation of a non-boolean");
                }
                break;
            case MIR_BITCAST:
                operands[0] = inst->as.unary.operand;
                operand_count = 1;
                break;
            case MIR_NEG: case MIR_BNOT:
            case MIR_ZEXT: case MIR_SEXT: case MIR_TRUNC:
                operands[0] = inst->as.unary.operand;
                operand_count = 1;
                if (!direct_type_is_integer(result_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "unary integer operation outside supported widths");
                }
                break;
            case MIR_CMP_EQ: case MIR_CMP_NE: case MIR_CMP_LT:
            case MIR_CMP_LE: case MIR_CMP_GT: case MIR_CMP_GE:
                operands[0] = inst->as.binary.lhs;
                operands[1] = inst->as.binary.rhs;
                operand_count = 2;
                if (!result_type || result_type->kind != MIR_TYPE_BOOL) {
                    free(defined);
                    return direct_fail(diag, inst, "comparison result is not bool");
                }
                break;
            case MIR_RET:
                operands[0] = inst->as.ret.value;
                operand_count = 1;
                break;
            case MIR_BR:
                if (!inst->as.br.target || inst->as.br.target->parent != func) {
                    free(defined);
                    return direct_fail(diag, inst, "branch to an invalid block");
                }
                if (inst->result != MIR_VALUE_NONE) {
                    free(defined);
                    return direct_fail(diag, inst, "branch defines an SSA value");
                }
                terminated = true;
                break;
            case MIR_CONDBR:
                operands[0] = inst->as.condbr.cond;
                operand_count = 1;
                if (!inst->as.condbr.true_bb || !inst->as.condbr.false_bb ||
                    inst->as.condbr.true_bb->parent != func ||
                    inst->as.condbr.false_bb->parent != func) {
                    free(defined);
                    return direct_fail(diag, inst, "conditional branch to an invalid block");
                }
                if (inst->result != MIR_VALUE_NONE) {
                    free(defined);
                    return direct_fail(diag, inst, "conditional branch defines an SSA value");
                }
                terminated = true;
                break;
            case MIR_PHI:
                if (inst != block->first &&
                    (!inst->prev || inst->prev->opcode != MIR_PHI)) {
                    free(defined);
                    return direct_fail(diag, inst, "phi is not grouped at the block start");
                }
                if (!direct_value_type(result_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "phi result is not a supported scalar or pointer");
                }
                if (!inst->as.phi.edges || inst->as.phi.n_edges != block->pred_count) {
                    free(defined);
                    return direct_fail(diag, inst, "phi predecessor count mismatch");
                }
                for (int e = 0; e < inst->as.phi.n_edges; e++) {
                    MirBlock* pred = inst->as.phi.edges[e].block;
                    MirValueId incoming = inst->as.phi.edges[e].value;
                    bool seen_pred = false;
                    if (!pred || pred->parent != func ||
                        incoming == MIR_VALUE_NONE || incoming >= max_id) {
                        free(defined);
                        return direct_fail(diag, inst, "phi incoming edge is invalid");
                    }
                    for (int p = 0; p < block->pred_count; p++)
                        if (block->predecessors[p] == pred) seen_pred = true;
                    for (int e2 = 0; e2 < e; e2++)
                        if (inst->as.phi.edges[e2].block == pred) seen_pred = false;
                    if (!seen_pred) {
                        free(defined);
                        return direct_fail(diag, inst, "phi incoming predecessor mismatch");
                    }
                    {
                        MirType* in_type = mir_function_value_type(func, incoming);
                        if (!direct_same_type(in_type, result_type)) {
                            free(defined);
                            return direct_fail(diag, inst, "phi incoming type mismatch");
                        }
                    }
                }
                break;
            case MIR_CALL:
            case MIR_CALL_INDIRECT: {
                bool indirect = inst->opcode == MIR_CALL_INDIRECT;
                MirFunction* callee = NULL;
                MirType* code = NULL;
                MirType* return_type;
                int param_count;
                if ((indirect ? inst->as.call.callee == MIR_VALUE_NONE ||
                                inst->as.call.callee >= max_id
                              : !inst->as.call.func_name ||
                                inst->as.call.callee != MIR_VALUE_NONE) ||
                    (inst->as.call.n_args > 0 && !inst->as.call.args)) {
                    free(defined);
                    return direct_fail(diag, inst, "malformed call");
                }
                if (indirect) {
                    code = mir_function_value_type(func, inst->as.call.callee);
                    if (!direct_code_type(code)) {
                        free(defined);
                        return direct_fail(diag, inst, "indirect call through a non-function");
                    }
                    param_count = code->as.func.n_params;
                    return_type = code->as.func.ret;
                } else {
                    callee = mir_module_find_function(func->parent, inst->as.call.func_name);
                    if (!callee || callee->is_async) {
                        free(defined);
                        return direct_fail(diag, inst, "unresolved call");
                    }
                    param_count = callee->param_count;
                    return_type = callee->return_type;
                }
                if (inst->as.call.n_args != param_count) {
                    free(defined);
                    return direct_fail(diag, inst, "call argument count mismatch");
                }
                for (int a = 0; a < inst->as.call.n_args; a++) {
                    MirValueId id = inst->as.call.args[a];
                    MirType* arg_type;
                    MirType* param_type = indirect ? code->as.func.params[a]
                                                   : callee->params[a].type;
                    if (id == MIR_VALUE_NONE || id >= max_id) {
                        free(defined);
                        return direct_fail(diag, inst, "invalid or non-dominating SSA operand");
                    }
                    arg_type = mir_function_value_type(func, id);
                    if (!direct_same_type(arg_type, param_type) &&
                        !((arg_type && (arg_type->kind == MIR_TYPE_REF ||
                                        arg_type->kind == MIR_TYPE_MUT_REF)) &&
                          direct_class_pointer(arg_type->as.ref.pointee) &&
                          direct_class_pointer(param_type))) {
                        free(defined);
                        return direct_fail(diag, inst, "call argument type mismatch");
                    }
                }
                if (!return_type) {
                    free(defined);
                    return direct_fail(diag, inst, "call return type is missing");
                }
                if (return_type->kind == MIR_TYPE_VOID) {
                    if (inst->result != MIR_VALUE_NONE) {
                        free(defined);
                        return direct_fail(diag, inst, "void call has a result");
                    }
                } else if (!direct_same_type(result_type, return_type) ||
                           inst->result == MIR_VALUE_NONE) {
                    free(defined);
                    return direct_fail(diag, inst, "call result type mismatch");
                }
                /* A local address may be passed only to a parameter that the
                 * capture summary proves does not retain it. Void, integer,
                 * and pointer returns are not evidence of noncapture. */
                for (int a = 0; a < inst->as.call.n_args; a++) {
                    MirType* arg_type = mir_function_value_type(func, inst->as.call.args[a]);
                    if (direct_ptr_kind(arg_type) &&
                        direct_pointer_escapes(func, inst->as.call.args[a]) &&
                        (indirect
                             ? direct_dispatched_arg_retained(func, inst->as.call.callee, a)
                             : direct_arg_retained(callee, a))) {
                        free(defined);
                        return direct_fail(diag, inst,
                            "call may retain a local address");
                    }
                }
                break;
            }
            case MIR_UNREACHABLE:
                terminated = true;
                break;
            case MIR_RET_VOID:
                if (func->return_type->kind != MIR_TYPE_VOID) {
                    free(defined);
                    return direct_fail(diag, inst, "void return from non-void function");
                }
                saw_return = true;
                terminated = true;
                break;
            case MIR_ALLOCA:
                if (block != func->entry_block || !inst->as.alloca.alloc_type ||
                    inst->as.alloca.count < 1 ||
                    !mir_x86_64_direct_supported_object(inst->as.alloca.alloc_type) ||
                    !mir_x86_64_direct_supported_pointer(result_type) ||
                    !direct_same_type(result_type->as.ptr.pointee, inst->as.alloca.alloc_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "allocation is not a supported fixed stack object");
                }
                break;
            case MIR_GLOBAL_ADDR: {
                int index = mir_module_find_global(func->parent, inst->as.global_name);
                if (index < 0 || !result_type || result_type->kind != MIR_TYPE_PTR ||
                    !direct_same_type(result_type->as.ptr.pointee,
                                      func->parent->globals[index].type)) {
                    free(defined);
                    return direct_fail(diag, inst, "module variable is not declared with this type");
                }
                break;
            }
            case MIR_LOAD:
                operands[0] = inst->as.mem.ptr;
                operand_count = 1;
                if (!direct_mem_access_ok(mir_function_value_type(func, inst->as.mem.ptr),
                                          result_type) &&
                    !((direct_class_field_ptr(func, inst->as.mem.ptr) ||
                       direct_heap_elem_ptr(func, inst->as.mem.ptr)) &&
                      (direct_scalar_type(result_type) || direct_class_pointer(result_type) ||
                       direct_code_type(result_type)))) {
                    free(defined);
                    return direct_fail(diag, inst, "load type does not match the pointer");
                }
                break;
            case MIR_STORE: {
                MirType* ptr_type = mir_function_value_type(func, inst->as.mem.ptr);
                MirType* val_type = mir_function_value_type(func, inst->as.mem.value);
                operands[0] = inst->as.mem.ptr;
                operands[1] = inst->as.mem.value;
                operand_count = 2;
                if (inst->result != MIR_VALUE_NONE ||
                    (!direct_mem_access_ok(ptr_type, val_type) &&
                     !((direct_class_field_ptr(func, inst->as.mem.ptr) ||
                        direct_heap_elem_ptr(func, inst->as.mem.ptr)) &&
                       (direct_scalar_type(val_type) || direct_class_pointer(val_type) ||
                        direct_code_type(val_type))))) {
                    free(defined);
                    return direct_fail(diag, inst, "store type does not match the pointer");
                }
                if (mir_x86_64_direct_supported_pointer(val_type) &&
                    direct_pointer_escapes(func, inst->as.mem.value)) {
                    free(defined);
                    return direct_fail(diag, inst, "pointer escapes its frame");
                }
                break;
            }
            case MIR_GET_ELEM_PTR: {
                MirType* base_type = mir_function_value_type(func, inst->as.gep.base);
                MirType* elem;
                operands[0] = inst->as.gep.base;
                operands[1] = inst->as.gep.index;
                operand_count = 2;
                elem = (base_type && base_type->kind == MIR_TYPE_PTR) ? base_type->as.ptr.pointee : NULL;
                if (elem && elem->kind == MIR_TYPE_ARRAY) elem = elem->as.array.elem;
                if (direct_heap_array_ptr(func, inst->as.gep.base) &&
                    direct_type_is_integer(mir_function_value_type(func, inst->as.gep.index)) &&
                    (direct_class_pointer(result_type) ||
                     mir_x86_64_direct_supported_pointer(result_type)))
                    break;
                if (!mir_x86_64_direct_supported_pointer(base_type) ||
                    !direct_type_is_integer(mir_function_value_type(func, inst->as.gep.index)) ||
                    !elem || !(direct_scalar_type(elem) || direct_class_pointer(elem)) ||
                    !mir_x86_64_direct_supported_pointer(result_type) ||
                    !(direct_same_type(result_type, base_type) ||
                      direct_same_type(result_type->as.ptr.pointee, elem))) {
                    free(defined);
                    return direct_fail(diag, inst, "address calculation is not supported");
                }
                break;
            }
            case MIR_METHOD_ADDR:
                operands[0] = inst->as.gep.base;
                operand_count = 1;
                if (inst->as.gep.field_index < 0 || inst->as.gep.field_index > 4096 ||
                    !direct_code_type(result_type) ||
                    !direct_class_pointer(mir_function_value_type(func, inst->as.gep.base))) {
                    free(defined);
                    return direct_fail(diag, inst, "method lookup on a value that is not an object");
                }
                break;
            case MIR_GET_FIELD_PTR: {
                MirType* base_type = mir_function_value_type(func, inst->as.gep.base);
                MirType* st = (base_type && base_type->kind == MIR_TYPE_PTR) ? base_type->as.ptr.pointee : NULL;
                MirType* field = NULL;
                operands[0] = inst->as.gep.base;
                operand_count = 1;
                if (st && st->kind == MIR_TYPE_STRUCT &&
                    inst->as.gep.field_index >= 0 &&
                    inst->as.gep.field_index < st->as.strct.n_fields)
                    field = st->as.strct.fields[inst->as.gep.field_index];
                if (field && mir_x86_64_direct_supported_object(field) &&
                    mir_x86_64_direct_supported_pointer(result_type) &&
                    direct_same_type(result_type->as.ptr.pointee, field))
                    break;
                if (direct_heap_array_ptr(func, inst->as.gep.base) &&
                    (inst->as.gep.field_index == 1 || inst->as.gep.field_index == 2) &&
                    mir_x86_64_direct_supported_pointer(result_type)) {
                    break;
                }
                if (direct_class_field_ptr(func, inst->result) &&
                    (direct_class_ref_or_ptr(result_type) ||
                     mir_x86_64_direct_supported_pointer(result_type) ||
                     (result_type->kind == MIR_TYPE_PTR &&
                      direct_value_type(result_type->as.ptr.pointee))) &&
                    inst->as.gep.field_index <= 4096) {
                    break;
                }
                free(defined);
                return direct_fail(diag, inst, "field address is not supported");
            }
            default:
                free(defined);
                return direct_fail(diag, inst, "unsupported instruction");
        }

        for (int i = 0; i < operand_count; i++) {
            MirValueId id = operands[i];
            if (id == MIR_VALUE_NONE || id >= max_id) {
                free(defined);
                return direct_fail(diag, inst, "invalid or non-dominating SSA operand");
            }
        }
        if (operand_count > 0) lhs_type = mir_function_value_type(func, operands[0]);
        if (operand_count > 1) rhs_type = mir_function_value_type(func, operands[1]);

        switch (inst->opcode) {
            case MIR_COPY:
            case MIR_MOVE:
                if (!direct_same_type(result_type, lhs_type) ||
                    !direct_value_type(result_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "copy changes its value type");
                }
                break;
            case MIR_BORROW:
            case MIR_BORROW_MUT:
                if (!direct_address_type(lhs_type) || !direct_value_type(result_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "borrow is not a supported place");
                }
                break;
            case MIR_ADD: case MIR_SUB: case MIR_MUL: case MIR_DIV: case MIR_MOD:
            case MIR_BAND: case MIR_BOR: case MIR_BXOR:
            case MIR_SHL: case MIR_SHR: case MIR_USHR:
                /* A shift count has its own width: emit_shift checks all of it. */
                if (!lhs_type || !rhs_type || lhs_type->kind != result_type->kind ||
                    (rhs_type->kind != result_type->kind &&
                     !(direct_type_is_integer(rhs_type) &&
                       (inst->opcode == MIR_SHL || inst->opcode == MIR_SHR ||
                        inst->opcode == MIR_USHR)))) {
                    free(defined);
                    return direct_fail(diag, inst, "binary integer operand type mismatch");
                }
                if (inst->opcode == MIR_SHR && mir_type_is_unsigned(result_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "arithmetic right shift of an unsigned value");
                }
                if (inst->opcode == MIR_USHR && !mir_type_is_unsigned(result_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "logical right shift of a signed value");
                }
                break;
            case MIR_NEG: case MIR_BNOT: case MIR_LOGIC_NOT:
                if (!lhs_type || lhs_type->kind != result_type->kind) {
                    free(defined);
                    return direct_fail(diag, inst, "unary integer operand type mismatch");
                }
                break;
            case MIR_BITCAST:
                if (!(result_type->kind == MIR_TYPE_U64 &&
                      direct_managed_reference(func, inst->as.unary.operand)) &&
                    !(lhs_type && lhs_type->kind == MIR_TYPE_U64 &&
                      direct_class_pointer(result_type))) {
                    free(defined);
                    return direct_fail(diag, inst, "bit cast between other types than u64 and pointer");
                }
                break;
            case MIR_ZEXT: case MIR_SEXT: case MIR_TRUNC: {
                unsigned src_width = lhs_type && lhs_type->kind == MIR_TYPE_BOOL &&
                    inst->opcode == MIR_ZEXT ? 8 : direct_int_width(lhs_type);
                unsigned dst_width = direct_int_width(result_type);
                if (!src_width || !dst_width) {
                    free(defined);
                    return direct_fail(diag, inst, "integer conversion outside supported widths");
                }
                if (inst->opcode == MIR_TRUNC && dst_width > src_width) {
                    free(defined);
                    return direct_fail(diag, inst, "truncation to a wider integer");
                }
                if (inst->opcode != MIR_TRUNC && dst_width < src_width) {
                    free(defined);
                    return direct_fail(diag, inst, "extension to a narrower integer");
                }
                break;
            }
            case MIR_CMP_EQ: case MIR_CMP_NE: case MIR_CMP_LT:
            case MIR_CMP_LE: case MIR_CMP_GT: case MIR_CMP_GE: {
                bool relational = inst->opcode != MIR_CMP_EQ && inst->opcode != MIR_CMP_NE;
                bool integer_pair = direct_type_is_integer(lhs_type) &&
                                    direct_type_is_integer(rhs_type) &&
                                    lhs_type->kind == rhs_type->kind;
                bool bool_pair = !relational && lhs_type && rhs_type &&
                                 lhs_type->kind == MIR_TYPE_BOOL &&
                                 rhs_type->kind == MIR_TYPE_BOOL;
                if (!integer_pair && !bool_pair) {
                    free(defined);
                    return direct_fail(diag, inst, "comparison operand type mismatch");
                }
                break;
            }
            case MIR_RET:
                if (!direct_same_type(lhs_type, func->return_type)) {
                    free(defined);
                    return direct_fail(diag, inst, "return value type mismatch");
                }
                if (mir_x86_64_direct_supported_pointer(func->return_type) &&
                    direct_pointer_escapes(func, inst->as.ret.value)) {
                    free(defined);
                    return direct_fail(diag, inst, "pointer escapes its frame");
                }
                saw_return = true;
                terminated = true;
                break;
            case MIR_CONDBR:
                if (!lhs_type || lhs_type->kind != MIR_TYPE_BOOL) {
                    free(defined);
                    return direct_fail(diag, inst, "conditional branch condition is not bool");
                }
                break;
            default:
                break;
        }

        if (inst->result != MIR_VALUE_NONE) {
            if (!result_type || inst->result >= max_id ||
                func->value_types[inst->result] != result_type || defined[inst->result]) {
                free(defined);
                return direct_fail(diag, inst, "invalid or duplicate SSA definition");
            }
            defined[inst->result] = 1;
        } else if (inst->opcode != MIR_NOP && inst->opcode != MIR_DEBUGLOC &&
                   inst->opcode != MIR_STORE &&
                   inst->opcode != MIR_RET && inst->opcode != MIR_RET_VOID &&
                   inst->opcode != MIR_BR && inst->opcode != MIR_CONDBR &&
                   inst->opcode != MIR_UNREACHABLE &&
                   !((inst->opcode == MIR_CALL || inst->opcode == MIR_CALL_INDIRECT) && inst->type &&
                     inst->type->kind == MIR_TYPE_VOID) &&
                   inst->opcode != MIR_ARC_RETAIN &&
                   inst->opcode != MIR_ARC_RELEASE &&
                   inst->opcode != MIR_DROP) {
            free(defined);
            return direct_fail(diag, inst, "value-producing instruction has no result");
        }
        previous = inst;
    }
    if (inst_count != block->inst_count || block->last != previous ||
        !mir_block_is_terminated(block)) {
        free(defined);
        return direct_fail(diag, block->last, "basic block terminator is missing or duplicated");
    }
    {
        MirOpcode term = block->last ? block->last->opcode : MIR_NOP;
        if (term != MIR_RET && term != MIR_RET_VOID && term != MIR_UNREACHABLE &&
            term != MIR_BR && term != MIR_CONDBR) {
            free(defined);
            return direct_fail(diag, block->last, "unsupported block terminator");
        }
    }
    }
    }
    if (!saw_return) {
        free(defined);
        fprintf(diag, "MIR_CAPABILITY: direct x86-64 function '%s' has no return\n",
                func->name);
        return false;
    }
    for (block = func->block_list; block; block = block->next_block) {
        for (MirInst* inst = block->first; inst; inst = inst->next) {
            MirValueId uses[2] = { MIR_VALUE_NONE, MIR_VALUE_NONE };
            int nuses = 0;
            switch (inst->opcode) {
                case MIR_COPY: case MIR_MOVE: case MIR_BORROW: case MIR_BORROW_MUT:
                case MIR_NEG: case MIR_BNOT: case MIR_LOGIC_NOT:
                case MIR_BITCAST: case MIR_ZEXT: case MIR_SEXT: case MIR_TRUNC:
                case MIR_CONDBR: case MIR_RET:
                case MIR_ARC_RETAIN: case MIR_ARC_RELEASE:
                    uses[0] = (inst->opcode == MIR_COPY || inst->opcode == MIR_MOVE ||
                               inst->opcode == MIR_BORROW || inst->opcode == MIR_BORROW_MUT)
                              ? inst->as.transfer.source :
                              (inst->opcode == MIR_ARC_RETAIN || inst->opcode == MIR_ARC_RELEASE)
                              ? inst->as.refop.ptr :
                              (inst->opcode == MIR_CONDBR) ? inst->as.condbr.cond :
                              (inst->opcode == MIR_RET) ? inst->as.ret.value :
                              inst->as.unary.operand;
                    nuses = 1;
                    break;
                case MIR_ADD: case MIR_SUB: case MIR_MUL: case MIR_DIV: case MIR_MOD:
                case MIR_BAND: case MIR_BOR: case MIR_BXOR:
                case MIR_SHL: case MIR_SHR: case MIR_USHR:
                case MIR_CMP_EQ: case MIR_CMP_NE: case MIR_CMP_LT:
                case MIR_CMP_LE: case MIR_CMP_GT: case MIR_CMP_GE:
                    uses[0] = inst->as.binary.lhs;
                    uses[1] = inst->as.binary.rhs;
                    nuses = 2;
                    break;
                case MIR_LOAD:
                    uses[0] = inst->as.mem.ptr;
                    nuses = 1;
                    break;
                case MIR_STORE:
                    uses[0] = inst->as.mem.ptr;
                    uses[1] = inst->as.mem.value;
                    nuses = 2;
                    break;
                case MIR_GET_ELEM_PTR:
                    uses[0] = inst->as.gep.base;
                    uses[1] = inst->as.gep.index;
                    nuses = 2;
                    break;
                case MIR_GET_FIELD_PTR:
                    uses[0] = inst->as.gep.base;
                    nuses = 1;
                    break;
                case MIR_CALL_INDIRECT:
                    uses[0] = inst->as.call.callee;
                    nuses = 1;
                    /* fallthrough */
                case MIR_CALL:
                    for (int a = 0; a < inst->as.call.n_args; a++) {
                        MirValueId id = inst->as.call.args[a];
                        if (id >= max_id || !defined[id]) {
                            free(defined);
                            return direct_fail(diag, inst, "invalid or undefined SSA operand");
                        }
                    }
                    break;
                case MIR_PHI:
                    for (int e = 0; e < inst->as.phi.n_edges; e++) {
                        MirValueId id = inst->as.phi.edges[e].value;
                        if (id >= max_id || !defined[id]) {
                            free(defined);
                            return direct_fail(diag, inst, "phi incoming value is undefined");
                        }
                    }
                    break;
                default:
                    break;
            }
            for (int i = 0; i < nuses; i++) {
                if (uses[i] >= max_id || !defined[uses[i]]) {
                    free(defined);
                    return direct_fail(diag, inst, "invalid or undefined SSA operand");
                }
            }
        }
    }
    free(defined);
    {
        size_t raw = 0;
        size_t aligned_frame = 0;
        if (!mir_x86_64_direct_local_end(func, &raw)) {
            fprintf(diag, "MIR_CAPABILITY: direct x86-64 frame size overflows\n");
            return false;
        }
        if (direct_frame_exceeds_guard_page(func, &aligned_frame)) {
            fprintf(diag,
                    "MIR_CAPABILITY: direct x86-64 frame of %llu bytes exceeds the %llu-byte guard-page limit\n",
                    (unsigned long long)aligned_frame,
                    (unsigned long long)MIR_X86_64_DIRECT_FRAME_LIMIT);
            return false;
        }
    }
    return true;
}

static bool instruction_supported(MirFunction* func, MirInst* inst,
                                  MirCapabilityProfile profile) {
    if (!opcode_ok(profile, inst->opcode)) return false;
    if (profile == MIR_CAP_EMIT_C || profile == MIR_CAP_MIR_C_NATIVE) {
        if (inst->opcode == MIR_OBJ_ALLOC) {
            if (!direct_alloc_supported(inst, false)) return false;
            if (inst->as.obj_alloc.managed_field_count > 64) return false;
        }
        if (inst->opcode == MIR_ARC_RETAIN || inst->opcode == MIR_ARC_RELEASE) {
            MirType* type = mir_function_value_type(func, inst->as.refop.ptr);
            if (!type || (type->kind != MIR_TYPE_PTR && type->kind != MIR_TYPE_REF &&
                          type->kind != MIR_TYPE_MUT_REF)) return false;
        }
        return true;
    }

    if (profile != MIR_CAP_CVM) return true;

    if (inst->opcode == MIR_ARC_RETAIN || inst->opcode == MIR_ARC_RELEASE ||
        inst->opcode == MIR_DROP) {
        MirType* type = mir_function_value_type(func, inst->as.refop.ptr);
        if (!type || (type->kind != MIR_TYPE_PTR && type->kind != MIR_TYPE_REF &&
                      type->kind != MIR_TYPE_MUT_REF)) return false;
    }
    if (inst->opcode == MIR_OBJ_ALLOC) {
        int size = inst->as.obj_alloc.size;
        int count = inst->as.obj_alloc.managed_field_count;
        int* offsets = inst->as.obj_alloc.managed_offsets;
        if (size <= 0 || count < 0 || (count > 0 && !offsets)) return false;
        for (int i = 0; i < count; i++) {
            int off = offsets[i];
            if (off < (int)sizeof(void*) || off % (int)_Alignof(void*) != 0 ||
                off > size || (int)sizeof(void*) > size - off) return false;
            for (int j = 0; j < i; j++)
                if (offsets[j] == off) return false;
        }
    }
    return true;
}

bool mir_backend_caps_validate(MirModule* module, MirCapabilityProfile profile,
                               FILE* diag) {
    if (!module) return false;
    if (!diag) diag = stderr;

    if (profile == MIR_CAP_MIR_X86_64_DIRECT)
        return mir_x86_64_direct_validate(module, diag);

    for (MirFunction* f = module->func_list; f; f = f->next_func) {
        for (MirBlock* bb = f->entry_block; bb; bb = bb->next_block) {
            for (MirInst* inst = bb->first; inst; inst = inst->next) {
                if (instruction_supported(f, inst, profile)) continue;
                fprintf(diag,
                        "MIR_CAPABILITY: backend '%s' does not support opcode %s (%d) "
                        "or its operand metadata in function '%s', bb%u at %d:%d\n",
                        mir_capability_profile_name(profile),
                        mir_opcode_name(inst->opcode),
                        (int)inst->opcode,
                        f->name ? f->name : "<anon>", bb->id,
                        inst->src_line, inst->src_col);
                return false;
            }
        }
    }
    return true;
}
