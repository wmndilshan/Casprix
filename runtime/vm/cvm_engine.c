/*
 * Casprix VM — Register-Based MIR Interpreter
 *
 * Dispatch strategy
 * ─────────────────
 * GCC / Clang: computed goto (`&&label` addresses → void* table + `goto *pc`).
 *   This eliminates the branch predictor miss from a switch misprediction on
 *   nearly every instruction boundary.  Measured speedup on tight loops:
 *   ~15–25% vs. switch on modern x86-64.
 *
 * MSVC / unknown: falls back to a plain switch inside a `for(;;)` loop.
 *
 * Register file
 * ─────────────
 * Every MirValueId is an index into a flat `CvmReg*` array allocated on the
 * C heap for each call frame.  All values are stored as 64-bit slots:
 *   - Integers / booleans / pointers: raw uint64
 *   - Doubles: bit-cast to uint64 (cvm_f64_to_bits / cvm_bits_to_f64)
 *
 * This design means the interpreter never does type dispatch in the hot path;
 * the MIR type system (proven sound at compile time) tells us which arithmetic
 * variant to use.
 *
 * JIT tiering
 * ───────────
 * On each function CALL instruction the CvmProfile for the callee is
 * incremented.  When call_count >= CVM_JIT_THRESHOLD and a CvmJitBridge is
 * attached, cjb_compile_function() is called once (profile->tier moves to
 * CVM_TIER_JIT_PENDING then CVM_TIER_NATIVE).  Subsequent calls bypass the
 * interpreter and use cjb_call() instead.
 *
 * GC integration
 * ──────────────
 * cvm_gc_scan_frames() walks the linked list of CvmFrame objects and adds every
 * non-zero register slot whose corresponding MirType is a pointer/ref to the
 * GC root set via nuwan_gc_add_root().
 */

/* MIR headers first to avoid TokenType clashes with windows.h */
#include "../../src/compiler/ir/mir.h"
#include "../../src/compiler/ir/mir_backend_caps.h"
#include "../../src/compiler/ir/integer_semantics.h"
#include "cvm_engine.h"
#include "jit_bridge.h"
#include "../io/direct_io.h"
#include "../io/fast_format.h"
#include "../memory/arc.h"
#include "../memory/cycle_gc.h"
#include "../memory/memory.h"
#include "../memory/native_string.h"
#include "../memory/native_strbuf.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <limits.h>

#if defined(__GNUC__) || defined(__clang__)
#  define CVM_LIKELY(x)   __builtin_expect(!!(x), 1)
#  define CVM_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#  define CVM_LIKELY(x)   (x)
#  define CVM_UNLIKELY(x) (x)
#endif

/* ─────────────────────────────────────────────────────────────
 * Internal helpers
 * ───────────────────────────────────────────────────────────── */

static void cvm_diag(CvmState* vm, const char* fmt, ...) {
    (void)vm;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    size_t n = cpx_fmt_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    (void)cpx_io_write_all_fd(2, buf, n);
}

static void cvm_trap_unsupported_inst(CvmState* vm, MirFunction* func,
                                      MirBlock* block, MirInst* inst,
                                      const char* dispatch) {
    const char* opname = (int)inst->opcode >= 0 && inst->opcode <= MIR_DEBUGLOC
        ? mir_opcode_name(inst->opcode) : "<unknown-opcode>";
    cvm_diag(vm,
             "[CVM] unsupported MIR opcode %s (%d) in %s:bb%u at %d:%d (%s dispatch)\n",
             opname, (int)inst->opcode,
             func && func->name ? func->name : "<anonymous>",
             block ? block->id : 0, inst->src_line, inst->src_col,
             dispatch ? dispatch : "unknown");
    vm->trap_code = CVM_TRAP_UNSUPPORTED_MIR;
}

static bool cvm_class_layout_valid(size_t size, const int* offsets,
                                   int n_managed);

static bool cvm_function_supported(CvmState* vm, MirFunction* func,
                                   const char* dispatch) {
    for (MirBlock* block = func ? func->entry_block : NULL;
         block; block = block->next_block) {
        for (MirInst* inst = block->first; inst; inst = inst->next) {
            if (!mir_cvm_opcode_supported(inst->opcode)) {
                cvm_trap_unsupported_inst(vm, func, block, inst, dispatch);
                return false;
            }
            if (inst->opcode == MIR_ARC_RETAIN ||
                inst->opcode == MIR_ARC_RELEASE || inst->opcode == MIR_DROP) {
                MirType* type = mir_function_value_type(func, inst->as.refop.ptr);
                if (!type || (type->kind != MIR_TYPE_PTR &&
                              type->kind != MIR_TYPE_REF &&
                              type->kind != MIR_TYPE_MUT_REF)) {
                    cvm_diag(vm, "[CVM] invalid ARC operand type for %s in %s:bb%u\n",
                             mir_opcode_name(inst->opcode),
                             func->name ? func->name : "<anonymous>", block->id);
                    vm->trap_code = CVM_TRAP_UNSUPPORTED_MIR;
                    return false;
                }
            }
            if (inst->opcode == MIR_OBJ_ALLOC) {
                if (inst->as.obj_alloc.size <= 0) {
                    cvm_diag(vm, "[CVM] invalid object size in %s:bb%u at %d:%d\n",
                             func->name ? func->name : "<anonymous>", block->id,
                             inst->src_line, inst->src_col);
                    vm->trap_code = CVM_TRAP_INVALID_OBJECT_LAYOUT;
                    return false;
                }
                size_t size = (size_t)inst->as.obj_alloc.size;
                if (size < 16u) size = 16u;
                if (!cvm_class_layout_valid(size,
                        inst->as.obj_alloc.managed_offsets,
                        inst->as.obj_alloc.managed_field_count)) {
                    cvm_diag(vm, "[CVM] invalid managed-field metadata in %s:bb%u at %d:%d\n",
                             func->name ? func->name : "<anonymous>", block->id,
                             inst->src_line, inst->src_col);
                    vm->trap_code = CVM_TRAP_INVALID_OBJECT_LAYOUT;
                    return false;
                }
            }
        }
    }
    return true;
}

static bool cvm_module_supported(CvmState* vm, const char* dispatch) {
    if (!vm || !vm->module) return false;
    for (MirFunction* func = vm->module->func_list; func; func = func->next_func) {
        if (!cvm_function_supported(vm, func, dispatch)) return false;
    }
    return true;
}

static bool cvm_function_has_checked_integer_op(MirFunction* func) {
    for (MirBlock* block = func ? func->entry_block : NULL; block; block = block->next_block)
        for (MirInst* inst = block->first; inst; inst = inst->next)
            if (inst->opcode == MIR_DIV || inst->opcode == MIR_MOD ||
                inst->opcode == MIR_SHL || inst->opcode == MIR_SHR ||
                inst->opcode == MIR_USHR)
                return true;
    return false;
}

static unsigned cvm_integer_width(MirType* type) {
    unsigned bytes = mir_type_size(type);
    unsigned width = bytes <= 8 ? bytes * 8 : 0;
    return cpx_int_width_valid(width) ? width : 0;
}

static bool cvm_integer_result(CvmState* vm, CpxIntResult result, MirType* type,
                              CvmReg* out) {
    if (result.status != CPX_INT_OK) {
        vm->trap_code = CVM_TRAP_UNSUPPORTED_MIR;
        return false;
    }
    *out = cpx_int_normalize(result.bits, cvm_integer_width(type),
                             !mir_type_is_unsigned(type));
    return true;
}

static bool cvm_integer_wrap(CvmState* vm, CvmReg lhs, CvmReg rhs,
                             MirType* type, MirOpcode opcode, CvmReg* out) {
    unsigned width = cvm_integer_width(type);
    CpxIntResult result;
    if (opcode == MIR_ADD) result = cpx_int_add_checked(lhs, rhs, width);
    else if (opcode == MIR_SUB) result = cpx_int_sub_checked(lhs, rhs, width);
    else result = cpx_int_mul_checked(lhs, rhs, width);
    return cvm_integer_result(vm, result, type, out);
}

static bool cvm_integer_divmod(CvmState* vm, CvmReg lhs_bits, CvmReg rhs_bits,
                               MirType* type, bool remainder, CvmReg* out) {
    unsigned width = cvm_integer_width(type);
    bool is_unsigned = mir_type_is_unsigned(type);
    CpxIntResult result = cpx_int_divmod(lhs_bits, rhs_bits, width,
        !is_unsigned, remainder);
    if (result.status != CPX_INT_OK) {
        switch (result.status) {
            case CPX_INT_DIVISION_BY_ZERO: vm->trap_code = CVM_TRAP_DIVISION_BY_ZERO; break;
            case CPX_INT_REMAINDER_BY_ZERO: vm->trap_code = CVM_TRAP_REMAINDER_BY_ZERO; break;
            case CPX_INT_SIGNED_OVERFLOW: vm->trap_code = CVM_TRAP_INTEGER_OVERFLOW; break;
            default: vm->trap_code = CVM_TRAP_UNSUPPORTED_MIR; break;
        }
        return false;
    }
    *out = cpx_int_normalize(result.bits, width, !is_unsigned);
    return true;
}

static bool cvm_integer_shift(CvmState* vm, CvmReg value, CvmReg count_bits,
                              MirType* type, MirOpcode opcode, CvmReg* out) {
    CpxIntResult shifted = cpx_int_shift(value,
        cpx_int_bits_to_i64(count_bits), cvm_integer_width(type),
        opcode == MIR_SHR && !mir_type_is_unsigned(type), opcode == MIR_SHL);
    if (shifted.status != CPX_INT_OK) {
        vm->trap_code = shifted.status == CPX_INT_INVALID_SHIFT
            ? CVM_TRAP_INVALID_SHIFT : CVM_TRAP_UNSUPPORTED_MIR;
        return false;
    }
    *out = cpx_int_normalize(shifted.bits, cvm_integer_width(type),
                             !mir_type_is_unsigned(type));
    return true;
}

static int cvm_integer_compare(CvmReg lhs, CvmReg rhs, MirType* type) {
    unsigned width = cvm_integer_width(type);
    return cpx_int_compare(lhs, rhs, width, !mir_type_is_unsigned(type));
}

static inline CvmReg cvm_safe_fptosi(double d) {
    if (!isfinite(d)) return 0;
    if (d >= (double)INT64_MAX) return (CvmReg)(uint64_t)INT64_MAX;
    if (d <= (double)INT64_MIN) return (CvmReg)(uint64_t)INT64_MIN;
    return (CvmReg)(uint64_t)(int64_t)d;
}

/* ─────────────────────────────────────────────────────────────
 * Profile management
 * ───────────────────────────────────────────────────────────── */

CvmProfile* cvm_get_profile(CvmState* vm, MirFunction* func) {
    /* Linear scan — profile count is small (number of functions in module). */
    for (int i = 0; i < vm->profile_count; i++) {
        const char* existing = vm->profiles[i].func_name;
        if (existing == func->name ||
            (existing && func->name && strcmp(existing, func->name) == 0)) {
            return &vm->profiles[i];
        }
    }
    /* Grow and insert */
    if (vm->profile_count >= vm->profile_cap) {
        int new_cap = vm->profile_cap ? vm->profile_cap * 2 : 16;
        CvmProfile* new_profiles = (CvmProfile*)realloc(
            vm->profiles, (size_t)new_cap * sizeof(CvmProfile));
        if (!new_profiles) {
            cvm_diag(vm, "[CVM] OOM growing profile table\n");
            vm->trap_code = 1;
            return NULL;
        }
        vm->profiles = new_profiles;
        vm->profile_cap = new_cap;
    }
    CvmProfile* p = &vm->profiles[vm->profile_count++];
    memset(p, 0, sizeof(*p));
    p->func_name = func->name;
    p->tier = CVM_TIER_INTERPRET;
    return p;
}

/* ─────────────────────────────────────────────────────────────
 * GC frame scanning
 * ───────────────────────────────────────────────────────────── */

/*
 * Register all live pointer-typed VM register slots as GC roots.
 * The GC (nuwan_gc_add_root) is declared in include/casprix/gc.h but
 * we do not want to pull that header transitively into the runtime VM.
 * We use a weak declaration and a guard so the VM can run without the GC.
 */
#ifdef CASPRIX_GC_ENABLED
#  include "../../include/casprix/gc.h"
extern gc_context_t* g_gc_ctx;   /* global GC context — defined in gc.c */
#endif

void cvm_gc_scan_frames(CvmState* vm) {
#ifdef CASPRIX_GC_ENABLED
    if (!g_gc_ctx) return;
    for (CvmFrame* f = vm->frame_stack; f; f = f->prev) {
        if (!f->func || !f->regs) continue;
        MirFunction* fn = f->func;
        /* Walk every value_id that has a pointer type */
        for (int vid = 1; vid < fn->next_value_id && vid < f->reg_count; vid++) {
            if ((uint32_t)vid >= (uint32_t)fn->value_type_capacity) break;
            MirType* t = fn->value_types[vid];
            if (!t) continue;
            if (t->kind == MIR_TYPE_PTR || t->kind == MIR_TYPE_REF ||
                t->kind == MIR_TYPE_MUT_REF) {
                void* ptr = (void*)(uintptr_t)f->regs[vid];
                if (ptr) nuwan_gc_add_root(g_gc_ctx, ptr);
            }
        }
    }
#else
    (void)vm;
#endif
}

/* ─────────────────────────────────────────────────────────────
 * Core interpreter loop
 * ───────────────────────────────────────────────────────────── */

/*
 * Execute all instructions in `block`, following branches.
 * Returns the integer/bits result of the function (from MIR_RET),
 * or 0 for void returns.
 */
static CvmReg cvm_exec_function(CvmState* vm, MirFunction* func,
                                CvmReg* args, int n_args);

/* Forward-declare recursive call helper */
static CvmReg cvm_dispatch_call(CvmState* vm, CvmFrame* caller_frame,
                                const char* func_name,
                                MirValueId* arg_ids, int n_args);

/* ARC-backed object allocator for MIR_OBJ_ALLOC (strong count starts at 1). */
static void* cvm_heap_object_alloc_ex(CvmState* vm, size_t size,
                                     const char* class_name,
                                     const int* managed_offsets,
                                     int n_managed, const MirClass* type);
static const char* cvm_method_code(CvmState* vm, void* object, int slot);
static void* cvm_heap_object_alloc_array(CvmState* vm, int64_t length,
                                         int32_t elem_size,
                                         bool managed_elements);
static void cvm_heap_object_untrack(CvmState* vm, void* obj);
static void cvm_arc_release_managed(CvmState* vm, void* obj);
static MemoryManager* cvm_mm(void);
static void cvm_collect_cycles(void);

static void* cvm_track_managed_ptr(CvmState* vm, void* mem) {
    if (!vm || !mem) return mem;
    if (vm->heap_obj_count >= vm->heap_obj_cap) {
        int new_cap = vm->heap_obj_cap ? vm->heap_obj_cap * 2 : 16;
        void** grown = (void**)realloc(vm->heap_objs,
                                       (size_t)new_cap * sizeof(void*));
        if (!grown) {
            arc_release(mem);
            vm->trap_code = 1;
            return NULL;
        }
        vm->heap_objs = grown;
        vm->heap_obj_cap = new_cap;
    }
    vm->heap_objs[vm->heap_obj_count++] = mem;
    return mem;
}

static CvmReg* cvm_global_addr(CvmState* vm, const char* name) {
    if (!vm || !vm->module || !name) return NULL;
    for (int i = 0; i < vm->module->global_count; i++) {
        const char* candidate = vm->module->globals[i].name;
        if (candidate && strcmp(candidate, name) == 0)
            return &vm->globals[i];
    }
    return NULL;
}

static inline CvmReg cvm_reg_get(CvmState* vm, CvmFrame* frame, MirValueId id) {
    if (id == MIR_VALUE_NONE) return 0;
    if (CVM_UNLIKELY((int)id >= frame->reg_count)) {
        vm->trap_code = 5;
        return 0;
    }
    return frame->regs[id];
}

static inline void cvm_reg_set(CvmState* vm, CvmFrame* frame, MirValueId id, CvmReg value) {
    if (id == MIR_VALUE_NONE) return;
    if (CVM_UNLIKELY((int)id >= frame->reg_count)) {
        vm->trap_code = 5;
        return;
    }
    frame->regs[id] = value;
}

/* Canonical MIR memory is byte-addressed. Object size and alignment come
 * from mir_type_size / mir_type_align. Pointer-to-array element scale is the
 * element size, and pointer-to-struct field offsets use that align-and-add
 * layout. Pointer-to-i8 stays word-scaled: heap arrays keep their length
 * slot and class objects keep field_index * 8. */
static size_t cvm_alloca_bytes(const MirInst* inst) {
    int count = inst && inst->as.alloca.count > 0 ? inst->as.alloca.count : 1;
    int sz = inst ? mir_type_size(inst->as.alloca.alloc_type) : 0;
    if (sz < 1) sz = 8;
    if (count < 1) return 0;
    if ((size_t)sz > SIZE_MAX / (size_t)count) return 0;
    return (size_t)sz * (size_t)count;
}

static int cvm_mem_width(const MirType* ty) {
    if (!ty) return 8;
    switch (ty->kind) {
        case MIR_TYPE_BOOL:
        case MIR_TYPE_I8:
        case MIR_TYPE_U8:  return 1;
        case MIR_TYPE_I16:
        case MIR_TYPE_U16: return 2;
        case MIR_TYPE_I32:
        case MIR_TYPE_U32:
        case MIR_TYPE_F32: return 4;
        default:           return 8;
    }
}

static uint64_t cvm_load_bits(const void* ptr, const MirType* ty) {
    uint64_t v = 0;
    memcpy(&v, ptr, (size_t)cvm_mem_width(ty));
    if (!ty) return v;
    switch (ty->kind) {
        case MIR_TYPE_BOOL: return v & 1u;
        case MIR_TYPE_I8:   return (uint64_t)(int64_t)(int8_t)v;
        case MIR_TYPE_U8:   return v & 0xffu;
        case MIR_TYPE_I16:  return (uint64_t)(int64_t)(int16_t)v;
        case MIR_TYPE_U16:  return v & 0xffffu;
        case MIR_TYPE_I32:  return (uint64_t)(int64_t)(int32_t)v;
        case MIR_TYPE_U32:  return v & 0xffffffffu;
        default:            return v;
    }
}

static void cvm_store_bits(void* ptr, uint64_t v, const MirType* ty) {
    if (ty && ty->kind == MIR_TYPE_BOOL) v &= 1u;
    memcpy(ptr, &v, (size_t)cvm_mem_width(ty));
}

/* 1 = address of a typed alloca (byte layout of the pointee).
 * 2 = address of an OBJ_ALLOC heap object (word slots, length at 0).
 * 0 = representation not proved. Callers trap instead of guessing. */
enum { CVM_ORIGIN_UNKNOWN = 0, CVM_ORIGIN_TYPED = 1, CVM_ORIGIN_HEAP = 2 };

static MirInst* cvm_def(MirFunction* func, MirValueId id) {
    if (!func || id == MIR_VALUE_NONE) return NULL;
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (MirInst* inst = bb->first; inst; inst = inst->next) {
            if (inst->result == id) return inst;
        }
    }
    return NULL;
}

static int cvm_pointer_origin(MirFunction* func, MirValueId id,
                              unsigned char* color, int* memo, int depth) {
    MirInst* def;
    if (depth > 64) return CVM_ORIGIN_UNKNOWN;
    if (!func || id == MIR_VALUE_NONE || id >= func->next_value_id)
        return CVM_ORIGIN_UNKNOWN;
    if (color[id] == 2) return memo[id];
    if (color[id] == 1) return CVM_ORIGIN_UNKNOWN;
    color[id] = 1;
    def = cvm_def(func, id);
    int origin = CVM_ORIGIN_UNKNOWN;
    if (!def) {
        for (int p = 0; p < func->param_count; p++) {
            if (func->params[p].value_id == id && func->params[p].is_typed_ptr) {
                origin = CVM_ORIGIN_TYPED;
                break;
            }
        }
    }
    if (def) {
        switch (def->opcode) {
            case MIR_OBJ_ALLOC:
                origin = CVM_ORIGIN_HEAP;
                break;
            case MIR_ALLOCA:
                origin = CVM_ORIGIN_TYPED;
                break;
            case MIR_COPY:
            case MIR_MOVE:
            case MIR_BORROW:
            case MIR_BORROW_MUT:
                origin = cvm_pointer_origin(func, def->as.transfer.source, color, memo, depth + 1);
                break;
            case MIR_CAST:
            case MIR_BITCAST:
                origin = cvm_pointer_origin(func, def->as.unary.operand, color, memo, depth + 1);
                break;
            case MIR_GET_ELEM_PTR:
            case MIR_GET_FIELD_PTR:
                origin = cvm_pointer_origin(func, def->as.gep.base, color, memo, depth + 1);
                break;
            case MIR_PHI: {
                int acc = -1;
                if (!def->as.phi.edges) break;
                for (int e = 0; e < def->as.phi.n_edges; e++) {
                    int one = cvm_pointer_origin(func, def->as.phi.edges[e].value, color, memo, depth + 1);
                    if (acc < 0) acc = one;
                    else if (acc != one) acc = CVM_ORIGIN_UNKNOWN;
                }
                origin = acc < 0 ? CVM_ORIGIN_UNKNOWN : acc;
                break;
            }
            case MIR_LOAD: {
                int acc = -1;
                for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
                    for (MirInst* inst = bb->first; inst; inst = inst->next) {
                        if (inst->opcode != MIR_STORE || inst->as.mem.ptr != def->as.mem.ptr)
                            continue;
                        int one = cvm_pointer_origin(func, inst->as.mem.value, color, memo, depth + 1);
                        if (acc < 0) acc = one;
                        else if (acc != one) acc = CVM_ORIGIN_UNKNOWN;
                    }
                }
                origin = acc < 0 ? CVM_ORIGIN_UNKNOWN : acc;
                break;
            }
            default:
                origin = CVM_ORIGIN_UNKNOWN;
                break;
        }
    }
    memo[id] = origin;
    color[id] = 2;
    return origin;
}

static int cvm_pointer_origin_of(MirFunction* func, MirValueId id) {
    unsigned char* color;
    int* memo;
    int origin;
    if (!func || func->next_value_id <= 0) return CVM_ORIGIN_UNKNOWN;
    color = (unsigned char*)calloc((size_t)func->next_value_id, 1);
    memo = (int*)calloc((size_t)func->next_value_id, sizeof(int));
    if (!color || !memo) {
        free(color);
        free(memo);
        return CVM_ORIGIN_UNKNOWN;
    }
    origin = cvm_pointer_origin(func, id, color, memo, 0);
    free(color);
    free(memo);
    return origin;
}

static uint64_t cvm_heap_array_elem_size(MirFunction* func, MirValueId base) {
    MirValueId cur = base;
    for (int hops = 0; hops < 16 && cur != MIR_VALUE_NONE; hops++) {
        MirInst* def = cvm_def(func, cur);
        if (!def) break;
        if (def->opcode == MIR_OBJ_ALLOC &&
            def->as.obj_alloc.alloc_kind == MIR_ALLOC_ARRAY &&
            def->as.obj_alloc.array_elem_size > 0) {
            return (uint64_t)def->as.obj_alloc.array_elem_size;
        }
        if (def->opcode == MIR_COPY || def->opcode == MIR_MOVE ||
            def->opcode == MIR_BORROW || def->opcode == MIR_BORROW_MUT) {
            cur = def->as.transfer.source;
            continue;
        }
        if (def->opcode == MIR_GET_ELEM_PTR || def->opcode == MIR_GET_FIELD_PTR) {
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
    return 0u;
}

static uint64_t cvm_elem_scale(MirFunction* func, MirValueId base) {
    MirType* bt = mir_function_value_type(func, base);
    MirType* pointee = (bt && bt->kind == MIR_TYPE_PTR) ? bt->as.ptr.pointee : NULL;
    int sz;
    int origin;
    if (pointee && pointee->kind == MIR_TYPE_ARRAY) {
        sz = mir_type_size(pointee->as.array.elem);
        return sz > 0 ? (uint64_t)sz : 0u;
    }
    if (pointee && pointee->kind != MIR_TYPE_I8 && pointee->kind != MIR_TYPE_U8) {
        sz = mir_type_size(pointee);
        if (sz > 0) return (uint64_t)sz;
    }
    /* Untyped i8* heap objects use their array element size (or 8 for
     * legacy/class allocations). A typed alloca uses the pointee's byte
     * size. An unproved i8* is not assumed to be a heap array. */
    origin = cvm_pointer_origin_of(func, base);
    if (origin == CVM_ORIGIN_HEAP) {
        uint64_t esz = cvm_heap_array_elem_size(func, base);
        return esz > 0u ? esz : 8u;
    }
    if (origin == CVM_ORIGIN_TYPED && pointee) {
        sz = mir_type_size(pointee);
        return sz > 0 ? (uint64_t)sz : 0u;
    }
    return 0u;
}

static bool cvm_field_index_ok(MirFunction* func, MirValueId base, int index) {
    MirType* bt;
    MirType* pointee;
    if (index < 0) return false;
    bt = mir_function_value_type(func, base);
    pointee = (bt && bt->kind == MIR_TYPE_PTR) ? bt->as.ptr.pointee : NULL;
    if (pointee && pointee->kind == MIR_TYPE_STRUCT)
        return index < pointee->as.strct.n_fields;
    return true;
}

static uint64_t cvm_field_offset(MirFunction* func, MirValueId base, int index) {
    MirType* bt = mir_function_value_type(func, base);
    MirType* pointee = (bt && bt->kind == MIR_TYPE_PTR) ? bt->as.ptr.pointee : NULL;
    if (pointee && pointee->kind == MIR_TYPE_STRUCT &&
        index >= 0 && index < pointee->as.strct.n_fields) {
        int off = 0;
        for (int i = 0; i <= index; i++) {
            int al = mir_type_align(pointee->as.strct.fields[i]);
            int sz = mir_type_size(pointee->as.strct.fields[i]);
            if (al < 1) al = 1;
            off = (off + al - 1) & ~(al - 1);
            if (i == index) return (uint64_t)off;
            if (sz > 0) off += sz;
        }
    }
    if (index < 0) return 0;
    return (uint64_t)(uint32_t)index * 8u;
}

static bool cvm_frame_track_alloca(CvmFrame* frame, void* mem) {
    if (!mem) return false;
    if (frame->alloca_count >= frame->alloca_cap) {
        int new_cap = frame->alloca_cap ? frame->alloca_cap * 2 : 16;
        void** new_ptrs = (void**)realloc(frame->allocas, (size_t)new_cap * sizeof(void*));
        if (!new_ptrs) return false;
        frame->allocas = new_ptrs;
        frame->alloca_cap = new_cap;
    }
    frame->allocas[frame->alloca_count++] = mem;
    return true;
}

static void cvm_frame_free_allocas(CvmFrame* frame) {
    for (int i = frame->alloca_count - 1; i >= 0; --i) {
        free(frame->allocas[i]);
    }
    free(frame->allocas);
    frame->allocas = NULL;
    frame->alloca_count = 0;
    frame->alloca_cap = 0;
}

#if !defined(CVM_FORCE_SWITCH) && (defined(__GNUC__) || defined(__clang__))
#  define CVM_USE_COMPUTED_GOTO 1
#else
#  define CVM_USE_COMPUTED_GOTO 0
#endif

/* ─────────────────────────────────────────────────────────────
 * Dispatch preparation
 * ───────────────────────────────────────────────────────────── */

static void cvm_prepare_dispatch(CvmState* vm, MirModule* module, const void** table) {
    if (!module || !table) return;
    for (MirFunction* func = module->func_list; func; func = func->next_func) {
        for (MirBlock* blk = func->entry_block; blk; blk = blk->next_block) {
            for (MirInst* inst = blk->first; inst; inst = inst->next) {
                int oc = (int)inst->opcode;
                inst->vm_data = (void*)table[
                    oc >= 0 && oc <= MIR_DEBUGLOC ? oc : MIR_DEBUGLOC + 1];
            }
        }
    }
}

static CvmReg cvm_exec_function(CvmState* vm, MirFunction* func,
                                CvmReg* args, int n_args) {
    if (!cvm_function_supported(vm, func, "CVM")) return 0;
    /* Allocate register file */
    int reg_count = func->next_value_id > 0 ? (int)func->next_value_id : 1;
    if (reg_count > CVM_MAX_REGS) reg_count = CVM_MAX_REGS;

    /* Keep register file cacheline-aligned to reduce split-line slot accesses. */
    CvmReg* regs = NULL;
#if defined(_ISOC11_SOURCE)
    size_t reg_bytes = (size_t)reg_count * sizeof(CvmReg);
    size_t aligned_size = (reg_bytes + 63u) & ~(size_t)63u;
    regs = (CvmReg*)aligned_alloc(64u, aligned_size);
    if (regs) memset(regs, 0, aligned_size);
#else
    regs = (CvmReg*)calloc((size_t)reg_count, sizeof(CvmReg));
#endif
    if (!regs) {
        cvm_diag(vm, "[CVM] OOM allocating register file for %s\n", func->name);
        vm->trap_code = 1;
        return 0;
    }

    /* Copy arguments into params' value slots */
    int copy_count = n_args < func->param_count ? n_args : func->param_count;
    for (int i = 0; i < copy_count; i++) {
        MirValueId pid = func->params[i].value_id;
        if (pid && pid < (MirValueId)reg_count) regs[pid] = args[i];
    }

    /* Push call frame (for GC scanning) */
    CvmFrame frame_val = {
        .func       = func,
        .regs       = regs,
        .reg_count  = reg_count,
        .allocas    = NULL,
        .alloca_count = 0,
        .alloca_cap = 0,
        .prev       = vm->frame_stack,
    };
    CvmFrame* frame = &frame_val;
#define REG(id)      cvm_reg_get(vm, frame, (id))
#define SET(id, val) cvm_reg_set(vm, frame, (id), (val))
    vm->frame_stack = frame;
    vm->frame_depth++;
    if (vm->frame_depth > vm->frame_depth_peak) vm->frame_depth_peak = vm->frame_depth;
    if (vm->frame_depth > CVM_MAX_CALL_DEPTH) {
        cvm_diag(vm, "[CVM] Stack overflow in %s\n", func->name);
        vm->trap_code = 2;
        vm->frame_stack = frame->prev;
        vm->frame_depth--;
        free(regs);
        return 0;
    }

    CvmReg retval = 0;
    MirBlock* cur_block = func->entry_block;
    /* Predecessor tracking for PHI resolution: the block we transitioned
     * *from* into `cur_block`. NULL on function entry. Updated at every
     * block transition (BR / CONDBR / SWITCH / fall-through) before the new
     * block's instructions — including its PHI nodes — are executed. */
    MirBlock* prev_block = NULL;
    (void)prev_block;

#if CVM_USE_COMPUTED_GOTO
    /* ────────────────────────────────────────────────────
     * Computed-goto dispatch table — one label per MirOpcode.
     * IMPORTANT: table indices MUST match the MirOpcode enum
     * values defined in mir.h (MIR_CONST_INT = 0, …).
     * ──────────────────────────────────────────────────── */
    static const void* dispatch_table[] = {
        /* [MIR_CONST_INT]    */ &&op_const_int,
        /* [MIR_CONST_FLOAT]  */ &&op_const_float,
        /* [MIR_CONST_BOOL]   */ &&op_const_bool,
        /* [MIR_CONST_STRING] */ &&op_const_string,
        /* [MIR_CONST_FUNC]   */ &&op_const_func,
        /* [MIR_CONST_NULL]   */ &&op_const_null,
        /* [MIR_GLOBAL_ADDR]  */ &&op_global_addr,
        /* [MIR_ADD]          */ &&op_add,
        /* [MIR_SUB]          */ &&op_sub,
        /* [MIR_MUL]          */ &&op_mul,
        /* [MIR_DIV]          */ &&op_div,
        /* [MIR_MOD]          */ &&op_mod,
        /* [MIR_NEG]          */ &&op_neg,
        /* [MIR_FADD]         */ &&op_fadd,
        /* [MIR_FSUB]         */ &&op_fsub,
        /* [MIR_FMUL]         */ &&op_fmul,
        /* [MIR_FDIV]         */ &&op_fdiv,
        /* [MIR_FNEG]         */ &&op_fneg,
        /* [MIR_BAND]         */ &&op_band,
        /* [MIR_BOR]          */ &&op_bor,
        /* [MIR_BXOR]         */ &&op_bxor,
        /* [MIR_BNOT]         */ &&op_bnot,
        /* [MIR_SHL]          */ &&op_shl,
        /* [MIR_SHR]          */ &&op_shr,
        /* [MIR_USHR]         */ &&op_ushr,
        /* [MIR_CMP_EQ]       */ &&op_cmp_eq,
        /* [MIR_CMP_NE]       */ &&op_cmp_ne,
        /* [MIR_CMP_LT]       */ &&op_cmp_lt,
        /* [MIR_CMP_LE]       */ &&op_cmp_le,
        /* [MIR_CMP_GT]       */ &&op_cmp_gt,
        /* [MIR_CMP_GE]       */ &&op_cmp_ge,
        /* [MIR_LOGIC_AND]    */ &&op_logic_and,
        /* [MIR_LOGIC_OR]     */ &&op_logic_or,
        /* [MIR_LOGIC_NOT]    */ &&op_logic_not,
        /* [MIR_CAST]         */ &&op_cast,
        /* [MIR_BITCAST]      */ &&op_bitcast,
        /* [MIR_TRUNC]        */ &&op_trunc,
        /* [MIR_ZEXT]         */ &&op_zext,
        /* [MIR_SEXT]         */ &&op_sext,
        /* [MIR_SITOFP]       */ &&op_sitofp,
        /* [MIR_FPTOSI]       */ &&op_fptosi,
        /* [MIR_ALLOCA]       */ &&op_alloca,
        /* [MIR_LOAD]         */ &&op_load,
        /* [MIR_STORE]        */ &&op_store,
        /* [MIR_GET_FIELD_PTR]*/ &&op_get_field_ptr,
        /* [MIR_GET_ELEM_PTR] */ &&op_get_elem_ptr,
        /* [MIR_BR]           */ &&op_br,
        /* [MIR_CONDBR]       */ &&op_condbr,
        /* [MIR_SWITCH]       */ &&op_switch,
        /* [MIR_RET]          */ &&op_ret,
        /* [MIR_RET_VOID]     */ &&op_ret_void,
        /* [MIR_UNREACHABLE]  */ &&op_unreachable,
        /* [MIR_CALL]         */ &&op_call,
        /* [MIR_CALL_INDIRECT]*/ &&op_call_indirect,
        /* [MIR_METHOD_ADDR]  */ &&op_method_addr,
        /* [MIR_PHI]          */ &&op_phi,
        /* [MIR_COPY]         */ &&op_copy,
        /* [MIR_ARC_RETAIN]   */ &&op_arc_retain,
        /* [MIR_ARC_RELEASE]  */ &&op_arc_release,
        /* [MIR_OBJ_ALLOC]    */ &&op_obj_alloc,
        /* [MIR_BORROW]       */ &&op_borrow,
        /* [MIR_BORROW_MUT]   */ &&op_borrow,
        /* [MIR_MOVE]         */ &&op_move,
        /* [MIR_DROP]         */ &&op_drop,
        /* [MIR_STRUCT_INIT]  */ &&op_unsupported,
        /* [MIR_EXTRACT]      */ &&op_unsupported,
        /* [MIR_INSERT]       */ &&op_unsupported,
        /* [MIR_VEC_LOAD]     */ &&op_unsupported,
        /* [MIR_VEC_LOAD_UNALIGNED]  */ &&op_unsupported,
        /* [MIR_VEC_STORE]           */ &&op_unsupported,
        /* [MIR_VEC_STORE_UNALIGNED] */ &&op_unsupported,
        /* [MIR_VEC_BROADCAST]       */ &&op_unsupported,
        /* [MIR_VEC_ADD]             */ &&op_unsupported,
        /* [MIR_VEC_SUB]             */ &&op_unsupported,
        /* [MIR_VEC_MUL]             */ &&op_unsupported,
        /* [MIR_VEC_DIV]             */ &&op_unsupported,
        /* [MIR_VEC_MIN]             */ &&op_unsupported,
        /* [MIR_VEC_MAX]             */ &&op_unsupported,
        /* [MIR_VEC_AND]             */ &&op_unsupported,
        /* [MIR_VEC_OR]              */ &&op_unsupported,
        /* [MIR_VEC_XOR]             */ &&op_unsupported,
        /* [MIR_VEC_FMA]             */ &&op_unsupported,
        /* [MIR_VEC_REDUCE_SUM]      */ &&op_unsupported,
        /* [MIR_VEC_DOT]             */ &&op_unsupported,
        /* [MIR_VEC_CMP_EQ]          */ &&op_unsupported,
        /* [MIR_VEC_CMP_LT]          */ &&op_unsupported,
        /* [MIR_VEC_CMP_GT]          */ &&op_unsupported,
        /* [MIR_VEC_SELECT]          */ &&op_unsupported,
        /* [MIR_NOP]                 */ &&op_nop,
        /* [MIR_UNDEF]               */ &&op_unsupported,
        /* [MIR_SUSPEND]             */ &&op_unsupported,
        /* [MIR_DEBUGLOC]            */ &&op_nop,
        /* Unknown opcode sentinel. */ &&op_unsupported,
    };

    /* One-time initialization of the module for direct threading. */
    if (CVM_UNLIKELY(!func->entry_block->first->vm_data)) {
        cvm_prepare_dispatch(vm, vm->module, dispatch_table);
    }

#  define NEXT_INST()  do { \
        if (CVM_UNLIKELY(vm->trap_code)) goto done; \
        inst = inst->next; \
        if (!inst) goto block_end; \
        vm->inst_executed++; \
        goto *inst->vm_data; \
    } while(0)

    MirInst* inst = NULL;
    (void)inst; /* silence unused-variable on MSVC path */

block_start:
    if (!cur_block) goto done;
    inst = cur_block->first;
    if (!inst) goto block_end;
    vm->inst_executed++;
    goto *inst->vm_data;

    /* ── Instruction handlers ── */

op_nop:
    NEXT_INST();

op_unsupported:
    cvm_trap_unsupported_inst(vm, func, cur_block, inst, "computed-goto");
    goto done;

op_const_int:
    SET(inst->result, (CvmReg)(uint64_t)inst->as.imm_i64);
    NEXT_INST();

op_const_float:
    SET(inst->result, cvm_f64_to_bits(inst->as.imm_f64));
    NEXT_INST();

op_const_bool:
    SET(inst->result, (CvmReg)(inst->as.imm_bool ? 1u : 0u));
    NEXT_INST();

op_const_string: {
    /* Wrap literal in an acyclic ARC string so release/concat/equality share
     * one ownership contract without touching static .rodata. */
    char* s = casprix_native_str_from_cstr(inst->as.imm_string);
    if (CVM_UNLIKELY(!s || !cvm_track_managed_ptr(vm, s))) {
        vm->trap_code = 1;
        goto done;
    }
    SET(inst->result, (CvmReg)(uintptr_t)s);
    NEXT_INST();
}

op_const_func:
    SET(inst->result, (CvmReg)(uintptr_t)inst->as.imm_string);
    NEXT_INST();

op_method_addr: {
    const char* code = cvm_method_code(vm, (void*)(uintptr_t)REG(inst->as.gep.base),
                                       inst->as.gep.field_index);
    if (CVM_UNLIKELY(!code)) goto done;
    SET(inst->result, (CvmReg)(uintptr_t)code);
    NEXT_INST();
}

op_const_null:
    SET(inst->result, 0);
    NEXT_INST();

op_add:
op_sub:
op_mul: {
    MirType* t = mir_function_value_type(func, inst->as.binary.lhs);
    CvmReg result;
    if (!cvm_integer_wrap(vm, REG(inst->as.binary.lhs), REG(inst->as.binary.rhs),
                          t, inst->opcode, &result)) goto done;
    SET(inst->result, result);
    NEXT_INST();
}
op_div: {
    CvmReg d = REG(inst->as.binary.rhs);
    CvmReg n = REG(inst->as.binary.lhs);
    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
    CvmReg result;
    if (!cvm_integer_divmod(vm, n, d, type, false, &result)) goto done;
    SET(inst->result, result);
    NEXT_INST();
}
op_mod: {
    CvmReg d = REG(inst->as.binary.rhs);
    CvmReg n = REG(inst->as.binary.lhs);
    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
    CvmReg result;
    if (!cvm_integer_divmod(vm, n, d, type, true, &result)) goto done;
    SET(inst->result, result);
    NEXT_INST();
}
op_neg: {
    MirType* t = mir_function_value_type(func, inst->as.unary.operand);
    CvmReg result;
    if (!cvm_integer_result(vm, cpx_int_negate_checked(
            REG(inst->as.unary.operand), cvm_integer_width(t)), t, &result)) goto done;
    SET(inst->result, result);
    NEXT_INST();
}

op_fadd: SET(inst->result, cvm_f64_to_bits(cvm_bits_to_f64(REG(inst->as.binary.lhs)) + cvm_bits_to_f64(REG(inst->as.binary.rhs)))); NEXT_INST();
op_fsub: SET(inst->result, cvm_f64_to_bits(cvm_bits_to_f64(REG(inst->as.binary.lhs)) - cvm_bits_to_f64(REG(inst->as.binary.rhs)))); NEXT_INST();
op_fmul: SET(inst->result, cvm_f64_to_bits(cvm_bits_to_f64(REG(inst->as.binary.lhs)) * cvm_bits_to_f64(REG(inst->as.binary.rhs)))); NEXT_INST();
op_fdiv: SET(inst->result, cvm_f64_to_bits(cvm_bits_to_f64(REG(inst->as.binary.lhs)) / cvm_bits_to_f64(REG(inst->as.binary.rhs)))); NEXT_INST();
op_fneg: SET(inst->result, cvm_f64_to_bits(-cvm_bits_to_f64(REG(inst->as.unary.operand)))); NEXT_INST();

op_band:
op_bor:
op_bxor: {
    MirType* t = mir_function_value_type(func, inst->as.binary.lhs);
    char op = inst->opcode == MIR_BAND ? '&' : inst->opcode == MIR_BOR ? '|' : '^';
    CvmReg result;
    if (!cvm_integer_result(vm, cpx_int_bitwise_checked(REG(inst->as.binary.lhs),
            REG(inst->as.binary.rhs), cvm_integer_width(t), op), t, &result)) goto done;
    SET(inst->result, result);
    NEXT_INST();
}
op_bnot: {
    MirType* t = mir_function_value_type(func, inst->as.unary.operand);
    CvmReg result;
    if (!cvm_integer_result(vm, cpx_int_bitwise_checked(REG(inst->as.unary.operand),
            0, cvm_integer_width(t), '~'), t, &result)) goto done;
    SET(inst->result, result);
    NEXT_INST();
}
op_shl: {
    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
    CvmReg result;
    if (!cvm_integer_shift(vm, REG(inst->as.binary.lhs), REG(inst->as.binary.rhs), type, MIR_SHL, &result)) goto done;
    SET(inst->result, result);
    NEXT_INST();
}
op_shr: {
    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
    CvmReg result;
    if (!cvm_integer_shift(vm, REG(inst->as.binary.lhs), REG(inst->as.binary.rhs), type, MIR_SHR, &result)) goto done;
    SET(inst->result, result);
    NEXT_INST();
}
op_ushr: {
    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
    CvmReg result;
    if (!cvm_integer_shift(vm, REG(inst->as.binary.lhs), REG(inst->as.binary.rhs), type, MIR_USHR, &result)) goto done;
    SET(inst->result, result);
    NEXT_INST();
}

op_cmp_eq: SET(inst->result, REG(inst->as.binary.lhs) == REG(inst->as.binary.rhs) ? 1u : 0u); NEXT_INST();
op_cmp_ne: SET(inst->result, REG(inst->as.binary.lhs) != REG(inst->as.binary.rhs) ? 1u : 0u); NEXT_INST();
op_cmp_lt: {
    CvmReg lhs = REG(inst->as.binary.lhs), rhs = REG(inst->as.binary.rhs);
    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
    SET(inst->result, cvm_integer_compare(lhs, rhs, type) < 0 ? 1u : 0u); NEXT_INST();
}
op_cmp_le: {
    CvmReg lhs = REG(inst->as.binary.lhs), rhs = REG(inst->as.binary.rhs);
    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
    SET(inst->result, cvm_integer_compare(lhs, rhs, type) <= 0 ? 1u : 0u); NEXT_INST();
}
op_cmp_gt: {
    CvmReg lhs = REG(inst->as.binary.lhs), rhs = REG(inst->as.binary.rhs);
    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
    SET(inst->result, cvm_integer_compare(lhs, rhs, type) > 0 ? 1u : 0u); NEXT_INST();
}
op_cmp_ge: {
    CvmReg lhs = REG(inst->as.binary.lhs), rhs = REG(inst->as.binary.rhs);
    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
    SET(inst->result, cvm_integer_compare(lhs, rhs, type) >= 0 ? 1u : 0u); NEXT_INST();
}

op_logic_and: SET(inst->result, (REG(inst->as.binary.lhs) && REG(inst->as.binary.rhs)) ? 1u : 0u); NEXT_INST();
op_logic_or:  SET(inst->result, (REG(inst->as.binary.lhs) || REG(inst->as.binary.rhs)) ? 1u : 0u); NEXT_INST();
op_logic_not: SET(inst->result, !REG(inst->as.unary.operand) ? 1u : 0u); NEXT_INST();

op_cast:
    /* Integer widening / narrowing / float conversion based on target_type */
    if (inst->as.unary.target_type) {
        MirTypeKind k = inst->as.unary.target_type->kind;
        if (k == MIR_TYPE_F64 || k == MIR_TYPE_F32) {
            SET(inst->result, cvm_f64_to_bits((double)(int64_t)REG(inst->as.unary.operand)));
        } else {
            SET(inst->result, REG(inst->as.unary.operand));
        }
    } else {
        SET(inst->result, REG(inst->as.unary.operand));
    }
    NEXT_INST();

op_bitcast:
    SET(inst->result, REG(inst->as.unary.operand));
    NEXT_INST();

op_trunc:
    SET(inst->result, REG(inst->as.unary.operand) & 0xFFFFFFFFu);
    NEXT_INST();

op_zext:
    SET(inst->result, REG(inst->as.unary.operand));
    NEXT_INST();

op_sext:
    /* Sign-extend 32-bit to 64-bit */
    SET(inst->result, (CvmReg)(int64_t)(int32_t)REG(inst->as.unary.operand));
    NEXT_INST();

op_sitofp:
    SET(inst->result, cvm_f64_to_bits((double)(int64_t)REG(inst->as.unary.operand)));
    NEXT_INST();

op_fptosi:
    SET(inst->result, cvm_safe_fptosi(cvm_bits_to_f64(REG(inst->as.unary.operand))));
    NEXT_INST();

op_global_addr: {
    CvmReg* slot = cvm_global_addr(vm, inst->as.global_name);
    if (CVM_UNLIKELY(!slot)) {
        cvm_diag(vm, "[CVM] unresolved global '%s' in %s\n",
                 inst->as.global_name ? inst->as.global_name : "(null)",
                 func->name);
        vm->trap_code = 7;
        goto done;
    }
    SET(inst->result, (CvmReg)(uintptr_t)slot);
    NEXT_INST();
}

op_alloca: {
    /* Heap-allocate a slot (in a real VM this would use a bump allocator) */
    size_t nbytes = cvm_alloca_bytes(inst);
    if (CVM_UNLIKELY(nbytes == 0)) {
        vm->trap_code = 1;
        goto done;
    }
    void* mem = calloc(1, nbytes);
    if (CVM_UNLIKELY(!mem || !cvm_frame_track_alloca(frame, mem))) {
        free(mem);
        vm->trap_code = 1;
        goto done;
    }
    SET(inst->result, (CvmReg)(uintptr_t)mem);
    NEXT_INST();
}

op_load: {
    void* ptr = (void*)(uintptr_t)REG(inst->as.mem.ptr);
    if (ptr) {
        SET(inst->result, cvm_load_bits(ptr, inst->type));
    } else {
        cvm_diag(vm, "[CVM] null dereference in %s\n", func->name);
        vm->trap_code = 3;
        goto done;
    }
    NEXT_INST();
}

op_store: {
    void* ptr = (void*)(uintptr_t)REG(inst->as.mem.ptr);
    if (ptr) {
        cvm_store_bits(ptr, REG(inst->as.mem.value),
                       mir_function_value_type(func, inst->as.mem.value));
    }
    NEXT_INST();
}

op_obj_alloc: {
    void* mem;
    if (inst->as.obj_alloc.alloc_kind == MIR_ALLOC_ARRAY &&
        inst->as.obj_alloc.array_elem_size > 0) {
        mem = cvm_heap_object_alloc_array(vm, inst->as.obj_alloc.array_length,
                                          inst->as.obj_alloc.array_elem_size,
                                          inst->as.obj_alloc.managed_elements);
    } else {
        int sz = inst->as.obj_alloc.size > 0 ? inst->as.obj_alloc.size : 64;
        mem = cvm_heap_object_alloc_ex(vm, (size_t)sz,
                                       inst->as.obj_alloc.class_name,
                                       inst->as.obj_alloc.managed_offsets,
                                       inst->as.obj_alloc.managed_field_count,
                                       inst->as.obj_alloc.type);
    }
    if (CVM_UNLIKELY(!mem)) {
        vm->trap_code = 1;
        goto done;
    }
    SET(inst->result, (CvmReg)(uintptr_t)mem);
    NEXT_INST();
}

op_get_field_ptr: {
    uintptr_t base = (uintptr_t)REG(inst->as.gep.base);
    if (CVM_UNLIKELY(!cvm_field_index_ok(func, inst->as.gep.base, inst->as.gep.field_index))) {
        vm->trap_code = 6;
        goto done;
    }
    uint64_t off = cvm_field_offset(func, inst->as.gep.base, inst->as.gep.field_index);
    SET(inst->result, (CvmReg)(base + (uintptr_t)off));
    NEXT_INST();
}

op_get_elem_ptr: {
    uintptr_t base = (uintptr_t)REG(inst->as.gep.base);
    uint64_t idx = (uint64_t)REG(inst->as.gep.index);
    uint64_t scale = cvm_elem_scale(func, inst->as.gep.base);
    if (CVM_UNLIKELY(scale == 0 || idx > UINT64_MAX / scale)) {
        vm->trap_code = 6;
        goto done;
    }
    SET(inst->result, (CvmReg)(base + (uintptr_t)(idx * scale)));
    NEXT_INST();
}

op_br:
    prev_block = cur_block;
    cur_block = inst->as.br.target;
    goto block_start;

op_condbr:
    prev_block = cur_block;
    cur_block = REG(inst->as.condbr.cond) ? inst->as.condbr.true_bb
                                           : inst->as.condbr.false_bb;
    goto block_start;

op_switch: {
    int64_t disc = (int64_t)REG(inst->as.sw.discriminant);
    prev_block = cur_block;
    cur_block = inst->as.sw.default_bb;
    for (int ci = 0; ci < inst->as.sw.n_cases; ci++) {
        if (inst->as.sw.case_values[ci] == disc) {
            cur_block = inst->as.sw.targets[ci];
            break;
        }
    }
    goto block_start;
}

op_ret:
    retval = REG(inst->as.ret.value);
    goto done;

op_ret_void:
    retval = 0;
    goto done;

op_unreachable:
    cvm_diag(vm, "[CVM] unreachable reached in %s\n", func->name);
    vm->trap_code = 4;
    goto done;

op_call: {
    CvmReg result = cvm_dispatch_call(vm, frame,
                                      inst->as.call.func_name,
                                      inst->as.call.args,
                                      inst->as.call.n_args);
    if (inst->result != MIR_VALUE_NONE) SET(inst->result, result);
    NEXT_INST();
}

op_call_indirect: {
    const char* fn = (const char*)(uintptr_t)REG(inst->as.call.callee);
    if (CVM_UNLIKELY(!fn)) {
        cvm_diag(vm, "[CVM] null indirect call target\n");
        vm->trap_code = 6;
        goto done;
    }
    CvmReg result = cvm_dispatch_call(vm, frame, fn,
                                      inst->as.call.args,
                                      inst->as.call.n_args);
    if (inst->result != MIR_VALUE_NONE) SET(inst->result, result);
    NEXT_INST();
}

op_phi: {
    /* Predecessor-aware PHI: pick the incoming value on the edge whose
     * source block is the one we actually transitioned from (prev_block),
     * as recorded by the BR / CONDBR / SWITCH / fall-through handlers.
     * This is required for loop-carried values: without it a loop counter's
     * PHI always reads the entry-edge value and the loop never terminates. */
    CvmReg phi_val = 0;
    bool matched = false;
    for (int ei = 0; ei < inst->as.phi.n_edges; ei++) {
        if (inst->as.phi.edges[ei].block == prev_block) {
            if (inst->as.phi.edges[ei].value != MIR_VALUE_NONE)
                phi_val = REG(inst->as.phi.edges[ei].value);
            matched = true;
            break;
        }
    }
    if (!matched) {
        /* No edge matched prev_block (e.g. entry block has a PHI, or the
         * predecessor list is incomplete). Fall back to the first non-NONE
         * edge so behaviour is no worse than before. */
        for (int ei = 0; ei < inst->as.phi.n_edges; ei++) {
            if (inst->as.phi.edges[ei].value != MIR_VALUE_NONE) {
                phi_val = REG(inst->as.phi.edges[ei].value);
                break;
            }
        }
    }
    SET(inst->result, phi_val);
    NEXT_INST();
}

op_copy:
    SET(inst->result, REG(inst->as.transfer.source));
    NEXT_INST();

op_borrow:
    /* Borrowing: in the VM, just copy the register value (address). */
    SET(inst->result, REG(inst->as.transfer.source));
    NEXT_INST();

op_move:
    SET(inst->result, REG(inst->as.transfer.source));
    /* Lowering clears the moved variable's slot. The source register must stay:
     * after SSA promotion other variables may hold the same value. */
    NEXT_INST();

op_arc_retain: {
    void* obj = (void*)(uintptr_t)REG(inst->as.refop.ptr);
    if (obj) (void)arc_retain(obj);
    NEXT_INST();
}

op_arc_release: {
    void* obj = (void*)(uintptr_t)REG(inst->as.refop.ptr);
    cvm_arc_release_managed(vm, obj);
    NEXT_INST();
}

op_drop: {
    /* DROP of a managed object reference releases one strong ownership. */
    void* obj = (void*)(uintptr_t)REG(inst->as.refop.ptr);
    cvm_arc_release_managed(vm, obj);
    NEXT_INST();
}

block_end:
    /* Block ended without a terminator — treat as fall-through to next block */
    if (cur_block) { prev_block = cur_block; cur_block = cur_block->next_block; }
    goto block_start;

done:
    /* Pop frame */
    vm->frame_stack = frame->prev;
    vm->frame_depth--;
    cvm_frame_free_allocas(frame);
    free(regs);
    return retval;

#else   /* ── Switch-based fallback ── */

    MirInst* inst;

    for (;;) {
        if (!cur_block) break;
        for (inst = cur_block->first; inst; inst = inst->next) {
            vm->inst_executed++;
            switch (inst->opcode) {
                case MIR_CONST_INT:   SET(inst->result, (CvmReg)(uint64_t)inst->as.imm_i64); break;
                case MIR_CONST_FLOAT: SET(inst->result, cvm_f64_to_bits(inst->as.imm_f64)); break;
                case MIR_CONST_BOOL:  SET(inst->result, inst->as.imm_bool ? 1u : 0u); break;
                case MIR_CONST_STRING: {
                    char* s = casprix_native_str_from_cstr(inst->as.imm_string);
                    if (CVM_UNLIKELY(!s || !cvm_track_managed_ptr(vm, s))) {
                        vm->trap_code = 1;
                        goto done_sw;
                    }
                    SET(inst->result, (CvmReg)(uintptr_t)s);
                    break;
                }
                case MIR_METHOD_ADDR: {
                    const char* code = cvm_method_code(vm,
                        (void*)(uintptr_t)REG(inst->as.gep.base), inst->as.gep.field_index);
                    if (CVM_UNLIKELY(!code)) goto done_sw;
                    SET(inst->result, (CvmReg)(uintptr_t)code);
                    break;
                }
                case MIR_CONST_FUNC:
                    SET(inst->result, (CvmReg)(uintptr_t)inst->as.imm_string);
                    break;
                case MIR_CONST_NULL:  SET(inst->result, 0); break;
                case MIR_ADD: case MIR_SUB: case MIR_MUL: {
                    MirType* t = mir_function_value_type(func, inst->as.binary.lhs);
                    CvmReg result;
                    if (!cvm_integer_wrap(vm, REG(inst->as.binary.lhs), REG(inst->as.binary.rhs), t, inst->opcode, &result)) goto done_sw;
                    SET(inst->result, result); break;
                }
                case MIR_DIV: case MIR_MOD: {
                    CvmReg d = REG(inst->as.binary.rhs), n = REG(inst->as.binary.lhs), result;
                    MirType* t = mir_function_value_type(func, inst->as.binary.lhs);
                    if (!cvm_integer_divmod(vm, n, d, t, inst->opcode == MIR_MOD, &result)) goto done_sw;
                    SET(inst->result, result); break;
                }
                case MIR_NEG: { MirType* t = mir_function_value_type(func, inst->as.unary.operand); CvmReg result; if (!cvm_integer_result(vm, cpx_int_negate_checked(REG(inst->as.unary.operand), cvm_integer_width(t)), t, &result)) goto done_sw; SET(inst->result, result); break; }
                case MIR_FADD: SET(inst->result, cvm_f64_to_bits(cvm_bits_to_f64(REG(inst->as.binary.lhs)) + cvm_bits_to_f64(REG(inst->as.binary.rhs)))); break;
                case MIR_FSUB: SET(inst->result, cvm_f64_to_bits(cvm_bits_to_f64(REG(inst->as.binary.lhs)) - cvm_bits_to_f64(REG(inst->as.binary.rhs)))); break;
                case MIR_FMUL: SET(inst->result, cvm_f64_to_bits(cvm_bits_to_f64(REG(inst->as.binary.lhs)) * cvm_bits_to_f64(REG(inst->as.binary.rhs)))); break;
                case MIR_FDIV: SET(inst->result, cvm_f64_to_bits(cvm_bits_to_f64(REG(inst->as.binary.lhs)) / cvm_bits_to_f64(REG(inst->as.binary.rhs)))); break;
                case MIR_FNEG: SET(inst->result, cvm_f64_to_bits(-cvm_bits_to_f64(REG(inst->as.unary.operand)))); break;
                case MIR_BAND: case MIR_BOR: case MIR_BXOR: { MirType* t = mir_function_value_type(func, inst->as.binary.lhs); char op = inst->opcode == MIR_BAND ? '&' : inst->opcode == MIR_BOR ? '|' : '^'; CvmReg result; if (!cvm_integer_result(vm, cpx_int_bitwise_checked(REG(inst->as.binary.lhs), REG(inst->as.binary.rhs), cvm_integer_width(t), op), t, &result)) goto done_sw; SET(inst->result, result); break; }
                case MIR_BNOT: { MirType* t = mir_function_value_type(func, inst->as.unary.operand); CvmReg result; if (!cvm_integer_result(vm, cpx_int_bitwise_checked(REG(inst->as.unary.operand), 0, cvm_integer_width(t), '~'), t, &result)) goto done_sw; SET(inst->result, result); break; }
                case MIR_SHL: case MIR_SHR: case MIR_USHR: {
                    MirType* t = mir_function_value_type(func, inst->as.binary.lhs);
                    CvmReg shifted;
                    if (!cvm_integer_shift(vm, REG(inst->as.binary.lhs), REG(inst->as.binary.rhs), t, inst->opcode, &shifted)) goto done_sw;
                    SET(inst->result, shifted);
                    break;
                }
                case MIR_CMP_EQ: SET(inst->result, REG(inst->as.binary.lhs) == REG(inst->as.binary.rhs) ? 1u : 0u); break;
                case MIR_CMP_NE: SET(inst->result, REG(inst->as.binary.lhs) != REG(inst->as.binary.rhs) ? 1u : 0u); break;
                case MIR_CMP_LT: { MirType* t=mir_function_value_type(func,inst->as.binary.lhs); SET(inst->result,cvm_integer_compare(REG(inst->as.binary.lhs),REG(inst->as.binary.rhs),t)<0?1u:0u); break; }
                case MIR_CMP_LE: { MirType* t=mir_function_value_type(func,inst->as.binary.lhs); SET(inst->result,cvm_integer_compare(REG(inst->as.binary.lhs),REG(inst->as.binary.rhs),t)<=0?1u:0u); break; }
                case MIR_CMP_GT: { MirType* t=mir_function_value_type(func,inst->as.binary.lhs); SET(inst->result,cvm_integer_compare(REG(inst->as.binary.lhs),REG(inst->as.binary.rhs),t)>0?1u:0u); break; }
                case MIR_CMP_GE: { MirType* t=mir_function_value_type(func,inst->as.binary.lhs); SET(inst->result,cvm_integer_compare(REG(inst->as.binary.lhs),REG(inst->as.binary.rhs),t)>=0?1u:0u); break; }
                case MIR_LOGIC_AND: SET(inst->result, (REG(inst->as.binary.lhs) && REG(inst->as.binary.rhs)) ? 1u : 0u); break;
                case MIR_LOGIC_OR:  SET(inst->result, (REG(inst->as.binary.lhs) || REG(inst->as.binary.rhs)) ? 1u : 0u); break;
                case MIR_LOGIC_NOT: SET(inst->result, !REG(inst->as.unary.operand) ? 1u : 0u); break;
                case MIR_CAST:
                case MIR_BITCAST:
                case MIR_ZEXT:
                case MIR_SEXT:
                    SET(inst->result, REG(inst->as.unary.operand)); break;
                case MIR_TRUNC:
                    SET(inst->result, REG(inst->as.unary.operand) & 0xFFFFFFFFu); break;
                case MIR_SITOFP:
                    SET(inst->result, cvm_f64_to_bits((double)(int64_t)REG(inst->as.unary.operand))); break;
                case MIR_FPTOSI:
                    SET(inst->result, cvm_safe_fptosi(cvm_bits_to_f64(REG(inst->as.unary.operand)))); break;
                case MIR_GLOBAL_ADDR: {
                    CvmReg* slot = cvm_global_addr(vm, inst->as.global_name);
                    if (!slot) { vm->trap_code = 7; goto done_sw; }
                    SET(inst->result, (CvmReg)(uintptr_t)slot);
                    break;
                }
                case MIR_ALLOCA: {
                    size_t nbytes = cvm_alloca_bytes(inst);
                    if (nbytes == 0) { vm->trap_code = 1; goto done_sw; }
                    void* mem = calloc(1, nbytes);
                    if (!mem || !cvm_frame_track_alloca(frame, mem)) {
                        free(mem);
                        vm->trap_code = 1;
                        goto done_sw;
                    }
                    SET(inst->result, (CvmReg)(uintptr_t)mem);
                    break;
                }
                case MIR_OBJ_ALLOC: {
                    void* mem;
                    if (inst->as.obj_alloc.alloc_kind == MIR_ALLOC_ARRAY &&
                        inst->as.obj_alloc.array_elem_size > 0) {
                        mem = cvm_heap_object_alloc_array(vm, inst->as.obj_alloc.array_length,
                                                          inst->as.obj_alloc.array_elem_size,
                                                          inst->as.obj_alloc.managed_elements);
                    } else {
                        int sz = inst->as.obj_alloc.size > 0 ? inst->as.obj_alloc.size : 64;
                        mem = cvm_heap_object_alloc_ex(vm, (size_t)sz,
                                                       inst->as.obj_alloc.class_name,
                                                       inst->as.obj_alloc.managed_offsets,
                                                       inst->as.obj_alloc.managed_field_count,
                                                       inst->as.obj_alloc.type);
                    }
                    if (!mem) { vm->trap_code = 1; goto done_sw; }
                    SET(inst->result, (CvmReg)(uintptr_t)mem);
                    break;
                }
                case MIR_LOAD: {
                    void* ptr = (void*)(uintptr_t)REG(inst->as.mem.ptr);
                    if (ptr) SET(inst->result, cvm_load_bits(ptr, inst->type));
                    break;
                }
                case MIR_STORE: {
                    void* ptr = (void*)(uintptr_t)REG(inst->as.mem.ptr);
                    if (ptr) cvm_store_bits(ptr, REG(inst->as.mem.value),
                                            mir_function_value_type(func, inst->as.mem.value));
                    break;
                }
                case MIR_GET_FIELD_PTR: {
                    uint8_t* b = (uint8_t*)(uintptr_t)REG(inst->as.gep.base);
                    if (!cvm_field_index_ok(func, inst->as.gep.base, inst->as.gep.field_index)) {
                        vm->trap_code = 6; goto done_sw;
                    }
                    uint64_t off = cvm_field_offset(func, inst->as.gep.base, inst->as.gep.field_index);
                    SET(inst->result, (CvmReg)(uintptr_t)(b + off)); break;
                }
                case MIR_GET_ELEM_PTR: {
                    uint8_t* b = (uint8_t*)(uintptr_t)REG(inst->as.gep.base);
                    uint64_t idx = (uint64_t)REG(inst->as.gep.index);
                    uint64_t scale = cvm_elem_scale(func, inst->as.gep.base);
                    if (scale == 0 || idx > UINT64_MAX / scale) { vm->trap_code = 6; goto done_sw; }
                    SET(inst->result, (CvmReg)(uintptr_t)(b + idx * scale)); break;
                }
                case MIR_COPY:      SET(inst->result, REG(inst->as.transfer.source)); break;
                case MIR_BORROW:
                case MIR_BORROW_MUT:SET(inst->result, REG(inst->as.transfer.source)); break;
                case MIR_MOVE:
                    SET(inst->result, REG(inst->as.transfer.source));
                    break;
                case MIR_ARC_RETAIN: {
                    void* obj = (void*)(uintptr_t)REG(inst->as.refop.ptr);
                    if (obj) (void)arc_retain(obj);
                    break;
                }
                case MIR_ARC_RELEASE:
                case MIR_DROP: {
                    void* obj = (void*)(uintptr_t)REG(inst->as.refop.ptr);
                    cvm_arc_release_managed(vm, obj);
                    break;
                }
                case MIR_CALL:
                {
                    CvmReg r = cvm_dispatch_call(vm, frame,
                                                 inst->as.call.func_name,
                                                 inst->as.call.args,
                                                 inst->as.call.n_args);
                    if (inst->result != MIR_VALUE_NONE) SET(inst->result, r);
                    break;
                }
                case MIR_CALL_INDIRECT:
                {
                    const char* fn = (const char*)(uintptr_t)REG(inst->as.call.callee);
                    if (CVM_UNLIKELY(!fn)) {
                        cvm_diag(vm, "[CVM] null indirect call target\n");
                        vm->trap_code = 6;
                        goto done_sw;
                    }
                    CvmReg r = cvm_dispatch_call(vm, frame, fn,
                                                 inst->as.call.args,
                                                 inst->as.call.n_args);
                    if (inst->result != MIR_VALUE_NONE) SET(inst->result, r);
                    break;
                }
                case MIR_PHI: {
                    /* Predecessor-aware PHI (see the computed-goto op_phi). */
                    CvmReg pv = 0;
                    bool m = false;
                    for (int ei = 0; ei < inst->as.phi.n_edges; ei++) {
                        if (inst->as.phi.edges[ei].block == prev_block) {
                            if (inst->as.phi.edges[ei].value != MIR_VALUE_NONE)
                                pv = REG(inst->as.phi.edges[ei].value);
                            m = true;
                            break;
                        }
                    }
                    if (!m) {
                        for (int ei = 0; ei < inst->as.phi.n_edges; ei++)
                            if (inst->as.phi.edges[ei].value != MIR_VALUE_NONE) {
                                pv = REG(inst->as.phi.edges[ei].value); break;
                            }
                    }
                    SET(inst->result, pv);
                    break;
                }
                case MIR_BR:
                    prev_block = cur_block;
                    cur_block = inst->as.br.target;
                    goto next_block_sw;
                case MIR_CONDBR:
                    prev_block = cur_block;
                    cur_block = REG(inst->as.condbr.cond) ? inst->as.condbr.true_bb
                                                          : inst->as.condbr.false_bb;
                    goto next_block_sw;
                case MIR_SWITCH: {
                    int64_t disc = (int64_t)REG(inst->as.sw.discriminant);
                    prev_block = cur_block;
                    cur_block = inst->as.sw.default_bb;
                    for (int ci = 0; ci < inst->as.sw.n_cases; ci++)
                        if (inst->as.sw.case_values[ci] == disc) { cur_block = inst->as.sw.targets[ci]; break; }
                    goto next_block_sw;
                }
                case MIR_RET:
                    retval = REG(inst->as.ret.value);
                    goto done_sw;
                case MIR_RET_VOID:
                    retval = 0;
                    goto done_sw;
                case MIR_UNREACHABLE:
                    vm->trap_code = 4;
                    goto done_sw;
                case MIR_NOP:
                case MIR_DEBUGLOC:
                    break;
                default:
                    cvm_trap_unsupported_inst(vm, func, cur_block, inst, "switch");
                    goto done_sw;
            }
            if (CVM_UNLIKELY(vm->trap_code)) goto done_sw;
        }
        /* fall-through to next block */
        prev_block = cur_block;
        cur_block = cur_block ? cur_block->next_block : NULL;
        continue;
next_block_sw:
        continue;
    }
done_sw:
    vm->frame_stack = frame->prev;
    vm->frame_depth--;
    cvm_frame_free_allocas(frame);
    free(regs);
    return retval;
#endif  /* CVM_USE_COMPUTED_GOTO */
#undef REG
#undef SET
}

/* ─────────────────────────────────────────────────────────────
 * Host intrinsics
 *
 * MIR lowering emits ordinary MIR_CALL instructions to a fixed set of
 * runtime output functions (nuwan_print_*).  Under `--execute` there is no
 * linker step, so these are not in the module's function list.  We provide
 * a tiny built-in dispatch table, checked BEFORE in-module resolution, that
 * maps each name to a C shim writing to stdout via the same fast-format /
 * direct-io helpers the native runtime uses.
 *
 * v1 supports the four scalar print variants the type checker already
 * selects at lowering time: int (i64), float (f64), bool, and string
 * (NUL-terminated char* — MIR_CONST_STRING stores a plain pointer).
 * ───────────────────────────────────────────────────────────── */

static CvmReg cvm_intrin_print_int(CvmReg* args, int n) {
    int64_t v = (n > 0) ? (int64_t)args[0] : 0;
    char buf[48];
    CpxFmtBuffer out;
    cpx_fmt_init(&out, buf, sizeof(buf));
    cpx_fmt_append_i64(&out, v);
    cpx_fmt_putc(&out, '\n');
    (void)cpx_io_write_all_fd(1, buf, out.len);
    return 0;
}

static CvmReg cvm_intrin_print_uint(CvmReg* args, int n) {
    uint64_t v = (n > 0) ? (uint64_t)args[0] : 0;
    char buf[48];
    CpxFmtBuffer out;
    cpx_fmt_init(&out, buf, sizeof(buf));
    cpx_fmt_append_u64(&out, v);
    cpx_fmt_putc(&out, '\n');
    (void)cpx_io_write_all_fd(1, buf, out.len);
    return 0;
}

static CvmReg cvm_intrin_print_float(CvmReg* args, int n) {
    double v = (n > 0) ? cvm_bits_to_f64(args[0]) : 0.0;
    char buf[64];
    CpxFmtBuffer out;
    cpx_fmt_init(&out, buf, sizeof(buf));
    cpx_fmt_append_f64_6(&out, v);
    cpx_fmt_putc(&out, '\n');
    (void)cpx_io_write_all_fd(1, buf, out.len);
    return 0;
}

static CvmReg cvm_intrin_print_bool(CvmReg* args, int n) {
    int truthy = (n > 0) && (args[0] != 0);
    const char* s = truthy ? "true\n" : "false\n";
    (void)cpx_io_write_all_fd(1, s, truthy ? 5 : 6);
    return 0;
}

static CvmReg cvm_intrin_print_str(CvmReg* args, int n) {
    const char* v = (n > 0) ? (const char*)(uintptr_t)args[0] : NULL;
    if (v) {
        (void)cpx_io_write_all_fd(1, v, strlen(v));
    }
    (void)cpx_io_write_all_fd(1, "\n", 1);
    return 0;
}

typedef struct {
    const char* name;
    CvmReg (*fn)(CvmReg* args, int n);
} CvmIntrinsic;

static CvmReg cvm_intrin_str_from_cstr(CvmReg* args, int n) {
    const char* s = (n > 0) ? (const char*)(uintptr_t)args[0] : "";
    return (CvmReg)(uintptr_t)casprix_native_str_from_cstr(s);
}

static CvmReg cvm_intrin_str_concat(CvmReg* args, int n) {
    const char* a = (n > 0) ? (const char*)(uintptr_t)args[0] : "";
    const char* b = (n > 1) ? (const char*)(uintptr_t)args[1] : "";
    return (CvmReg)(uintptr_t)casprix_native_str_concat(a, b);
}

static CvmReg cvm_intrin_str_len(CvmReg* args, int n) {
    const char* s = (n > 0) ? (const char*)(uintptr_t)args[0] : NULL;
    return (CvmReg)casprix_native_str_len(s);
}

static CvmReg cvm_intrin_str_eq(CvmReg* args, int n) {
    const char* a = (n > 0) ? (const char*)(uintptr_t)args[0] : NULL;
    const char* b = (n > 1) ? (const char*)(uintptr_t)args[1] : NULL;
    return (CvmReg)(casprix_native_str_eq(a, b) ? 1 : 0);
}

static CvmReg cvm_intrin_strbuf_new(CvmReg* args, int n) {
    (void)args; (void)n;
    return (CvmReg)(uintptr_t)casprix_native_strbuf_new();
}

static CvmReg cvm_intrin_strbuf_with_cap(CvmReg* args, int n) {
    int64_t cap = (n > 0) ? (int64_t)args[0] : 0;
    return (CvmReg)(uintptr_t)casprix_native_strbuf_with_cap(cap);
}

static CvmReg cvm_intrin_strbuf_from_cstr(CvmReg* args, int n) {
    const char* s = (n > 0) ? (const char*)(uintptr_t)args[0] : NULL;
    return (CvmReg)(uintptr_t)casprix_native_strbuf_from_cstr(s);
}

static CvmReg cvm_intrin_strbuf_append(CvmReg* args, int n) {
    CasprixStrBuf* sb = (n > 0) ? (CasprixStrBuf*)(uintptr_t)args[0] : NULL;
    const char* s = (n > 1) ? (const char*)(uintptr_t)args[1] : NULL;
    casprix_native_strbuf_append(sb, s);
    return 0;
}

static CvmReg cvm_intrin_strbuf_append_buf(CvmReg* args, int n) {
    CasprixStrBuf* sb = (n > 0) ? (CasprixStrBuf*)(uintptr_t)args[0] : NULL;
    const CasprixStrBuf* other = (n > 1) ? (const CasprixStrBuf*)(uintptr_t)args[1] : NULL;
    casprix_native_strbuf_append_buf(sb, other);
    return 0;
}

static CvmReg cvm_intrin_strbuf_clear(CvmReg* args, int n) {
    CasprixStrBuf* sb = (n > 0) ? (CasprixStrBuf*)(uintptr_t)args[0] : NULL;
    casprix_native_strbuf_clear(sb);
    return 0;
}

static CvmReg cvm_intrin_strbuf_len(CvmReg* args, int n) {
    const CasprixStrBuf* sb = (n > 0) ? (const CasprixStrBuf*)(uintptr_t)args[0] : NULL;
    return (CvmReg)casprix_native_strbuf_len(sb);
}

static CvmReg cvm_intrin_strbuf_cap(CvmReg* args, int n) {
    const CasprixStrBuf* sb = (n > 0) ? (const CasprixStrBuf*)(uintptr_t)args[0] : NULL;
    return (CvmReg)casprix_native_strbuf_cap(sb);
}

static CvmReg cvm_intrin_strbuf_to_string(CvmReg* args, int n) {
    const CasprixStrBuf* sb = (n > 0) ? (const CasprixStrBuf*)(uintptr_t)args[0] : NULL;
    return (CvmReg)(uintptr_t)casprix_native_strbuf_to_string(sb);
}

static const CvmIntrinsic CVM_INTRINSICS[] = {
    { "nuwan_print_int",                  cvm_intrin_print_int           },
    { "nuwan_print_uint",                 cvm_intrin_print_uint          },
    { "nuwan_print_float",                cvm_intrin_print_float         },
    { "nuwan_print_bool",                 cvm_intrin_print_bool          },
    { "nuwan_print_str",                  cvm_intrin_print_str           },
    { "casprix_native_str_from_cstr",     cvm_intrin_str_from_cstr       },
    { "casprix_native_str_concat",        cvm_intrin_str_concat          },
    { "casprix_native_str_len",           cvm_intrin_str_len             },
    { "casprix_native_str_eq",            cvm_intrin_str_eq              },
    { "casprix_native_strbuf_new",        cvm_intrin_strbuf_new          },
    { "casprix_native_strbuf_with_cap",   cvm_intrin_strbuf_with_cap     },
    { "casprix_native_strbuf_from_cstr",  cvm_intrin_strbuf_from_cstr    },
    { "casprix_native_strbuf_append",     cvm_intrin_strbuf_append       },
    { "casprix_native_strbuf_append_buf", cvm_intrin_strbuf_append_buf   },
    { "casprix_native_strbuf_clear",      cvm_intrin_strbuf_clear        },
    { "casprix_native_strbuf_len",        cvm_intrin_strbuf_len          },
    { "casprix_native_strbuf_cap",        cvm_intrin_strbuf_cap          },
    { "casprix_native_strbuf_to_string",  cvm_intrin_strbuf_to_string    },
};

static const CvmIntrinsic* cvm_find_intrinsic(const char* name) {
    if (!name) return NULL;
    for (size_t i = 0; i < sizeof(CVM_INTRINSICS) / sizeof(CVM_INTRINSICS[0]); i++) {
        if (strcmp(CVM_INTRINSICS[i].name, name) == 0) return &CVM_INTRINSICS[i];
    }
    return NULL;
}

/* ─────────────────────────────────────────────────────────────
 * Dispatch helper: look up callee, check tiering, recurse
 * ───────────────────────────────────────────────────────────── */

static CvmReg cvm_dispatch_call(CvmState* vm, CvmFrame* caller_frame,
                                const char* func_name,
                                MirValueId* arg_ids, int n_args) {
    if (vm->trap_code) return 0;

    /* Collect argument register values (needed for both intrinsics and
     * in-module calls). */
    CvmReg args[64];
    int actual = n_args < 64 ? n_args : 64;
    for (int i = 0; i < actual; i++) {
        if (!arg_ids || arg_ids[i] == MIR_VALUE_NONE) {
            args[i] = 0;
            continue;
        }
        MirValueId aid = arg_ids[i];
        if (CVM_UNLIKELY((int)aid >= caller_frame->reg_count)) {
            vm->trap_code = 5;
            return 0;
        }
        args[i] = caller_frame->regs[aid];
    }

    /* Checked heap-array bounds helper traps cleanly inside CVM instead of
     * aborting the host process. */
    if (func_name && strcmp(func_name, "casprix_native_array_bounds_check") == 0) {
        const void* arr = (actual > 0) ? (const void*)(uintptr_t)args[0] : NULL;
        int64_t idx = (actual > 1) ? (int64_t)args[1] : -1;
        if (!arr) {
            cvm_diag(vm, "[CVM] array index out of bounds (null array)\n");
            vm->trap_code = 7;
            return 0;
        }
        int64_t len = *(const int64_t*)((const char*)arr + 8);
        if (idx < 0 || idx >= len) {
            cvm_diag(vm, "[CVM] array index out of bounds (index=%lld, len=%lld)\n",
                     (long long)idx, (long long)len);
            vm->trap_code = 7;
            return 0;
        }
        return 0;
    }
    if (func_name &&
        (strcmp(func_name, "casprix_native_slice_range_check") == 0 ||
         strcmp(func_name, "casprix_native_slice_subrange_check") == 0)) {
        bool is_arr = strcmp(func_name, "casprix_native_slice_range_check") == 0;
        int64_t parent_len = 0;
        if (is_arr) {
            const void* arr = (actual > 0) ? (const void*)(uintptr_t)args[0] : NULL;
            if (!arr) {
                cvm_diag(vm, "[CVM] invalid slice range (null array)\n");
                vm->trap_code = 7;
                return 0;
            }
            parent_len = *(const int64_t*)((const char*)arr + 8);
        } else {
            parent_len = (actual > 0) ? (int64_t)args[0] : -1;
        }
        int64_t start = (actual > 1) ? (int64_t)args[1] : -1;
        int64_t end = (actual > 2) ? (int64_t)args[2] : -1;
        int32_t inclusive = (actual > 3) ? (int32_t)args[3] : 0;
        if (parent_len < 0 || (inclusive && end == INT64_MAX)) {
            cvm_diag(vm, "[CVM] invalid slice range (overflow/len=%lld)\n",
                     (long long)parent_len);
            vm->trap_code = 7;
            return 0;
        }
        int64_t excl_end = inclusive ? (end + 1) : end;
        if (start < 0 || excl_end < start || excl_end > parent_len) {
            cvm_diag(vm, "[CVM] invalid slice range (start=%lld, end=%lld, len=%lld)\n",
                     (long long)start, (long long)excl_end, (long long)parent_len);
            vm->trap_code = 7;
            return 0;
        }
        return (CvmReg)(excl_end - start);
    }
    if (func_name && strcmp(func_name, "casprix_native_slice_bounds_check") == 0) {
        int64_t idx = (actual > 0) ? (int64_t)args[0] : -1;
        int64_t slen = (actual > 1) ? (int64_t)args[1] : -1;
        if (idx < 0 || idx >= slen) {
            cvm_diag(vm, "[CVM] slice index out of bounds (index=%lld, len=%lld)\n",
                     (long long)idx, (long long)slen);
            vm->trap_code = 7;
            return 0;
        }
        return 0;
    }

    /* Host intrinsics take priority over in-module resolution. */
    const CvmIntrinsic* intrin = cvm_find_intrinsic(func_name);
    if (intrin) {
        CvmReg res = intrin->fn(args, actual);
        if (strcmp(func_name, "casprix_native_str_from_cstr") == 0 ||
            strcmp(func_name, "casprix_native_str_concat") == 0 ||
            strcmp(func_name, "casprix_native_strbuf_new") == 0 ||
            strcmp(func_name, "casprix_native_strbuf_with_cap") == 0 ||
            strcmp(func_name, "casprix_native_strbuf_from_cstr") == 0 ||
            strcmp(func_name, "casprix_native_strbuf_to_string") == 0) {
            if (!cvm_track_managed_ptr(vm, (void*)(uintptr_t)res)) {
                vm->trap_code = 1;
                return 0;
            }
        }
        return res;
    }

    /* Resolve callee */
    MirFunction* callee = mir_module_find_function(vm->module, func_name);
    if (!callee) {
        cvm_diag(vm, "[CVM] unresolved function '%s'\n", func_name ? func_name : "(null)");
        vm->trap_code = CVM_TRAP_UNSUPPORTED_MIR;
        return 0;
    }

    if (!callee->entry_block) {
        cvm_diag(vm, "[CVM] extern function '%s' is not available to --execute\n", func_name);
        vm->trap_code = CVM_TRAP_UNSUPPORTED_MIR;
        return 0;
    }

    if (!cvm_function_supported(vm, callee, "CVM")) return 0;

    /* Tiering check */
    CvmProfile* prof = cvm_get_profile(vm, callee);
    if (!prof) return 0;
    prof->call_count++;

    if (prof->tier == CVM_TIER_NATIVE && prof->native_fn &&
        !cvm_function_has_checked_integer_op(callee)) {
        vm->jit_calls++;
        /* Delegate to JIT bridge */
        CvmReg jit_regs[64];
        memcpy(jit_regs, args, (size_t)actual * sizeof(CvmReg));
        if (vm->jit) cjb_call(vm->jit, prof, jit_regs, actual);
        else prof->native_fn(jit_regs, actual);
        return jit_regs[0];
    }

    /* Lightweight profiling: compile at threshold, then sample every 64 calls.
     * CVM_TIER_JIT_DENIED functions are skipped forever (no repeated attempts
     * on a hot but permanently-ineligible function). */
    if (prof->tier == CVM_TIER_INTERPRET && vm->jit &&
        !cvm_function_has_checked_integer_op(callee) &&
        (prof->call_count == CVM_JIT_THRESHOLD ||
         (prof->call_count > CVM_JIT_THRESHOLD && (prof->call_count & 63) == 0))) {
        /* Trigger compilation */
        prof->tier = CVM_TIER_JIT_PENDING;
        JitResult jr = cjb_compile_function(vm->jit, vm->module, callee, prof);
        if (jr != JIT_OK) {
            /* Compilation failed — never retry this function. */
            prof->tier = CVM_TIER_JIT_DENIED;
        }
    }

    /* Interpret */
    return cvm_exec_function(vm, callee, args, actual);
}

/* ─────────────────────────────────────────────────────────────
 * Public API implementation
 * ───────────────────────────────────────────────────────────── */

/* Process-lifetime collector for CVM managed objects. Threshold 1 matches
 * the native class runtime so a surviving scanned object is collected
 * without waiting for a large suspect buffer. The collector itself is the
 * existing Bacon-Rajan implementation behind mem_arc_release. */
static MemoryManager* g_cvm_mm = NULL;

static MemoryManager* cvm_mm(void) {
    CycleGCConfig config;
    if (g_cvm_mm) return g_cvm_mm;
    config.collection_threshold = 1;
    config.max_suspects = CYCLE_GC_DEFAULT_MAX_SUSPECTS;
    config.enabled = true;
    g_cvm_mm = mem_init_with_config(config);
    return g_cvm_mm;
}

static void cvm_collect_cycles(void) {
    MemoryManager* mm = cvm_mm();
    if (mm && mm->cycle_collector)
        (void)cycle_gc_collect(mm->cycle_collector);
}

/* `unreclaimed` is what the program itself failed to release: the objects left
 * after cycle collection but before teardown reclaims them. live_objects is
 * read after that reclaim, so on its own it cannot reveal a program leak. */
static void cvm_report_arc_stats(int unreclaimed) {
    const char* flag = getenv("CASPRIX_CVM_ARC_STATS");
    ArcStats stats;
    CycleGCStats gc;
    MemoryManager* mm;
    if (!flag || !flag[0] || flag[0] == '0') return;
    stats = arc_get_stats();
    mm = g_cvm_mm;
    gc = (mm && mm->cycle_collector) ? cycle_gc_get_stats(mm->cycle_collector)
                                     : (CycleGCStats){0};
    fprintf(stderr,
            "CVM_ARC_STATS live_objects=%llu live_bytes=%llu allocations=%llu "
            "releases=%llu collections=%llu suspects=%llu collected=%llu "
            "unreclaimed=%d\n",
            (unsigned long long)stats.current_objects,
            (unsigned long long)stats.current_bytes,
            (unsigned long long)stats.total_allocations,
            (unsigned long long)stats.total_releases,
            (unsigned long long)gc.collections_run,
            (unsigned long long)gc.suspects_buffered,
            (unsigned long long)gc.objects_collected, unreclaimed);
}

CvmState* cvm_state_create(MirModule* module, CvmJitBridge* jit) {
    CvmState* vm = calloc(1, sizeof(CvmState));
    if (!vm) return NULL;
    if (!cvm_mm()) {
        free(vm);
        return NULL;
    }
    vm->module = module;
    vm->jit    = jit;
    vm->diag   = stderr;
    vm->global_count = module ? module->global_count : 0;
    if (vm->global_count > 0) {
        vm->globals = (CvmReg*)calloc((size_t)vm->global_count,
                                     sizeof(CvmReg));
        if (!vm->globals) {
            free(vm);
            return NULL;
        }
    }
    return vm;
}

static void cvm_heap_object_untrack(CvmState* vm, void* obj) {
    if (!vm || !obj) return;
    for (int i = 0; i < vm->heap_obj_count; i++) {
        if (vm->heap_objs[i] == obj) {
            vm->heap_objs[i] = vm->heap_objs[vm->heap_obj_count - 1];
            vm->heap_obj_count--;
            return;
        }
    }
}

static void cvm_live_alloc_untrack(CvmState* vm, void* obj) {
    if (!vm || !obj) return;
    for (int i = 0; i < vm->live_alloc_count; i++) {
        if (vm->live_allocs[i] == obj) {
            vm->live_allocs[i] = vm->live_allocs[vm->live_alloc_count - 1];
            vm->live_alloc_count--;
            return;
        }
    }
}

static void cvm_arc_release_managed(CvmState* vm, void* obj) {
    MemoryManager* mm;
    if (!obj) return;
    /* MIR ARC_RELEASE / DROP accounts for one ownership action. Always remove
     * the allocation from emergency-cleanup tracking — even if other strong
     * owners remain — so VM shutdown cannot release foreign references.
     *
     * Ordinary managed releases use mem_arc_release so a surviving scanned
     * object is registered as a cycle suspect. Destructor, cycle-clear, and
     * collector-internal child releases stay on arc_release_survived. */
    mm = cvm_mm();
    if (!mm) {
        if (vm) vm->trap_code = 1;
        return;
    }
    mem_arc_release(mm, obj);
    cvm_heap_object_untrack(vm, obj);
}

/* Shared per-class layout (managed field offsets). */
typedef struct CvmClassInfo {
    char*       name;
    int         size;
    int         n_managed;
    size_t      object_refs;
    int*        field_offsets; /* byte offsets from object base */
    struct CvmClassInfo* next;
} CvmClassInfo;

/* Per-object header stored at offset 0. Carries owning VM for nested
 * destruction without a global active-VM pointer. */
typedef struct CvmObjHeader {
    CvmClassInfo* info;
    CvmState*     owner_vm;
    const MirClass* type;   /* method table, NULL if the object has none */
} CvmObjHeader;

static CvmClassInfo* g_cvm_class_infos = NULL;

static bool cvm_class_layout_valid(size_t size, const int* offsets,
                                   int n_managed) {
    if (n_managed < 0 || (n_managed > 0 && !offsets)) return false;
    for (int i = 0; i < n_managed; i++) {
        int off = offsets[i];
        if (off < (int)sizeof(void*) ||
            off % (int)_Alignof(void*) != 0 ||
            (size_t)off > size || sizeof(void*) > size - (size_t)off)
            return false;
        for (int j = 0; j < i; j++) {
            if (offsets[j] == off) return false;
        }
    }
    return true;
}

static void cvm_class_info_release(CvmClassInfo* info) {
    CvmClassInfo** link;
    if (!info || info->object_refs == 0) return;
    if (--info->object_refs != 0) return;
    for (link = &g_cvm_class_infos; *link; link = &(*link)->next) {
        if (*link == info) {
            *link = info->next;
            free(info->field_offsets);
            free(info->name);
            free(info);
            return;
        }
    }
}

/* Functions are called by name, so a method's "address" is its name. */
static const char* cvm_method_code(CvmState* vm, void* object, int slot) {
    const MirClass* type;
    if (!object) {
        cvm_diag(vm, "[CVM] method call on a null object\n");
        vm->trap_code = 6;
        return NULL;
    }
    type = (*(CvmObjHeader**)object)->type;
    if (!type || slot < 0 || slot >= type->method_count || !type->methods[slot]) {
        cvm_diag(vm, "[CVM] class '%s' has no method in slot %d\n",
                 type ? type->name : "?", slot);
        vm->trap_code = 6;
        return NULL;
    }
    return type->methods[slot];
}

static CvmClassInfo* cvm_obj_info(void* obj) {
    CvmObjHeader* hdr;
    if (!obj) return NULL;
    hdr = *(CvmObjHeader**)obj;
    return hdr ? hdr->info : NULL;
}

static void cvm_class_dtor(void* obj);
static void cvm_array_dtor(void* obj);

/* Call before releasing a child whose parent dies. Classes and arrays leave
 * the VM's tracking from their own destructors; strings and strbufs come from
 * the shared runtime, which does not know about the VM. */
static void cvm_untrack_dying_leaf(CvmState* vm, void* child) {
    const ArcHeader* header = arc_get_header(child);
    if (!vm || arc_strong_count(child) > 1) return;
    if (header && (header->destructor == cvm_class_dtor || header->destructor == cvm_array_dtor))
        return;
    cvm_heap_object_untrack(vm, child);
}

/* Break managed edges before white-set finalization:
 * WHITE children are collected (not released); surviving children are released. */
static void cvm_class_cycle_clear(void* obj, void (*collect_white_child)(void* child)) {
    CvmObjHeader* hdr;
    CvmClassInfo* info;
    int i;
    if (!obj) return;
    hdr = *(CvmObjHeader**)obj;
    if (!hdr || !hdr->info) return;
    info = hdr->info;
    for (i = 0; i < info->n_managed; i++) {
        void** slot = (void**)((char*)obj + info->field_offsets[i]);
        void* child = *slot;
        ArcHeader* ch;
        *slot = NULL;
        if (!child) continue;
        ch = arc_get_header(child);
        if (!ch) continue;
        if (ch->color == ARC_COLOR_WHITE) {
            if (collect_white_child) collect_white_child(child);
            continue;
        }
        if (arc_is_deallocating(child) || arc_strong_count(child) <= 0) continue;
        cvm_untrack_dying_leaf(hdr->owner_vm, child);
        (void)arc_release_survived(child);
    }
}

static void cvm_class_dtor(void* obj) {
    CvmObjHeader* hdr;
    CvmClassInfo* info;
    CvmState* owner_vm;
    int i;
    bool cycle_finalize;
    if (!obj) return;
    cycle_finalize = arc_is_cycle_finalizing(obj);
    hdr = *(CvmObjHeader**)obj;
    if (!hdr) return;
    info = hdr->info;
    owner_vm = hdr->owner_vm;
    hdr->owner_vm = NULL;
    *(CvmObjHeader**)obj = NULL;
    if (owner_vm) {
        cvm_live_alloc_untrack(owner_vm, obj);
        cvm_heap_object_untrack(owner_vm, obj);
    }
    free(hdr);
    if (!info) return;
    for (i = 0; i < info->n_managed; i++) {
        void** slot = (void**)((char*)obj + info->field_offsets[i]);
        void* child = *slot;
        *slot = NULL;
        if (!child) continue;
        /* Edges to the white set were already cleared by cycle_clear.
         * Any remaining child here during cycle finalize would be a bug;
         * skip to avoid UAF. Normal destruction still releases children. */
        if (cycle_finalize) continue;
        /* A surviving scanned child can be the last external edge into a
         * cycle. Ordinary destructor releases therefore use the
         * collector-aware contract. Cycle finalization skips children
         * because cycle-clear already broke those edges. */
        cvm_untrack_dying_leaf(owner_vm, child);
        mem_arc_release(cvm_mm(), child);
    }
    cvm_class_info_release(info);
}

static void cvm_class_scan(void* obj, void (*visit)(void* field_ptr)) {
    CvmClassInfo* info;
    int i;
    if (!obj || !visit) return;
    info = cvm_obj_info(obj);
    if (!info) return;
    for (i = 0; i < info->n_managed; i++) {
        void* child = *(void**)((char*)obj + info->field_offsets[i]);
        if (child) visit(child);
    }
}

static CvmClassInfo* cvm_class_info_get(const char* name, int size,
                                       const int* offsets, int n_managed) {
    CvmClassInfo* info;
    const char* canonical_name = name ? name : "$anon";
    if (size <= 0 || !cvm_class_layout_valid((size_t)size, offsets, n_managed))
        return NULL;
    for (info = g_cvm_class_infos; info; info = info->next) {
        if (strcmp(info->name, canonical_name) == 0 && info->size == size &&
            info->n_managed == n_managed &&
            (n_managed == 0 ||
             memcmp(info->field_offsets, offsets,
                    (size_t)n_managed * sizeof(int)) == 0)) {
            if (info->object_refs == SIZE_MAX) return NULL;
            info->object_refs++;
            return info;
        }
    }
    info = (CvmClassInfo*)calloc(1, sizeof(CvmClassInfo));
    if (!info) return NULL;
    {
        size_t nlen = strlen(canonical_name) + 1;
        char* copy = (char*)malloc(nlen);
        if (!copy) {
            free(info);
            return NULL;
        }
        memcpy(copy, canonical_name, nlen);
        info->name = copy;
    }
    info->size = size;
    info->n_managed = n_managed;
    info->object_refs = 1;
    if (n_managed > 0) {
        info->field_offsets = (int*)malloc((size_t)info->n_managed * sizeof(int));
        if (!info->field_offsets) {
            free((void*)info->name);
            free(info);
            return NULL;
        }
        memcpy(info->field_offsets, offsets, (size_t)info->n_managed * sizeof(int));
    }
    info->next = g_cvm_class_infos;
    g_cvm_class_infos = info;
    return info;
}

static void cvm_array_scan(void* obj, void (*visit)(void* field_ptr)) {
    CvmObjHeader* hdr;
    int64_t len;
    if (!obj || !visit) return;
    hdr = *(CvmObjHeader**)obj;
    if (!hdr || !hdr->info || !hdr->info->n_managed) return;
    len = *(const int64_t*)((const char*)obj + 8);
    for (int64_t i = 0; i < len; i++) {
        void* child = *(void**)((char*)obj + 16 + (size_t)i * sizeof(void*));
        if (child) visit(child);
    }
}

static void cvm_array_cycle_clear(void* obj, void (*collect_white_child)(void* child)) {
    CvmObjHeader* hdr;
    int64_t len;
    if (!obj) return;
    hdr = *(CvmObjHeader**)obj;
    if (!hdr || !hdr->info || !hdr->info->n_managed) return;
    len = *(const int64_t*)((const char*)obj + 8);
    for (int64_t i = 0; i < len; i++) {
        void** slot = (void**)((char*)obj + 16 + (size_t)i * sizeof(void*));
        void* child = *slot;
        ArcHeader* ch;
        *slot = NULL;
        if (!child) continue;
        ch = arc_get_header(child);
        if (!ch) continue;
        if (ch->color == ARC_COLOR_WHITE) {
            if (collect_white_child) collect_white_child(child);
            continue;
        }
        if (arc_is_deallocating(child) || arc_strong_count(child) <= 0) continue;
        cvm_untrack_dying_leaf(hdr->owner_vm, child);
        (void)arc_release_survived(child);
    }
}

static void cvm_array_dtor(void* obj) {
    CvmObjHeader* hdr;
    CvmClassInfo* info;
    CvmState* owner_vm;
    int64_t len;
    bool cycle_finalize;
    if (!obj) return;
    cycle_finalize = arc_is_cycle_finalizing(obj);
    hdr = *(CvmObjHeader**)obj;
    if (!hdr) return;
    info = hdr->info;
    owner_vm = hdr->owner_vm;
    hdr->owner_vm = NULL;
    len = *(const int64_t*)((const char*)obj + 8);
    *(CvmObjHeader**)obj = NULL;
    if (owner_vm) {
        cvm_live_alloc_untrack(owner_vm, obj);
        cvm_heap_object_untrack(owner_vm, obj);
    }
    free(hdr);
    if (!info) return;
    if (info->n_managed && !cycle_finalize) {
        for (int64_t i = 0; i < len; i++) {
            void** slot = (void**)((char*)obj + 16 + (size_t)i * sizeof(void*));
            void* child = *slot;
            *slot = NULL;
            if (!child) continue;
            cvm_untrack_dying_leaf(owner_vm, child);
            mem_arc_release(cvm_mm(), child);
        }
    }
    cvm_class_info_release(info);
}

static void* cvm_heap_object_alloc_array(CvmState* vm, int64_t length,
                                         int32_t elem_size,
                                         bool managed_elements) {
    CvmClassInfo* info;
    CvmObjHeader* hdr;
    void* mem;
    size_t total_bytes;
    int managed_flag = managed_elements ? 1 : 0;
    if (length < 0 || elem_size <= 0 ||
        (managed_elements && elem_size != (int32_t)sizeof(void*)) ||
        (uint64_t)length > (SIZE_MAX - 16u) / (size_t)elem_size) {
        cvm_diag(vm, "[CVM] invalid heap array allocation (len=%lld, elem=%d)\n",
                 (long long)length, elem_size);
        vm->trap_code = CVM_TRAP_INVALID_OBJECT_LAYOUT;
        return NULL;
    }
    total_bytes = 16u + (size_t)length * (size_t)elem_size;
    info = NULL;
    for (CvmClassInfo* it = g_cvm_class_infos; it; it = it->next) {
        if (it->name && strcmp(it->name, "$array") == 0 &&
            it->size == elem_size && it->n_managed == managed_flag) {
            if (it->object_refs == SIZE_MAX) return NULL;
            it->object_refs++;
            info = it;
            break;
        }
    }
    if (!info) {
        info = (CvmClassInfo*)calloc(1, sizeof(CvmClassInfo));
        if (!info) return NULL;
        info->name = (char*)malloc(7);
        if (!info->name) { free(info); return NULL; }
        memcpy(info->name, "$array", 7);
        info->size = elem_size;
        info->n_managed = managed_flag;
        info->object_refs = 1;
        info->field_offsets = NULL;
        info->next = g_cvm_class_infos;
        g_cvm_class_infos = info;
    }
    if (managed_elements && length > 0) {
        mem = arc_alloc_full(total_bytes, cvm_array_dtor, cvm_array_scan);
        if (mem) arc_set_cycle_clear(mem, cvm_array_cycle_clear);
    } else {
        mem = arc_alloc_full(total_bytes, cvm_array_dtor, NULL);
        if (mem) arc_mark_acyclic(mem);
    }
    if (!mem) {
        cvm_class_info_release(info);
        return NULL;
    }
    hdr = (CvmObjHeader*)calloc(1, sizeof(CvmObjHeader));
    if (!hdr) {
        arc_release(mem);
        cvm_class_info_release(info);
        return NULL;
    }
    hdr->info = info;
    hdr->owner_vm = vm;
    *(CvmObjHeader**)mem = hdr;
    *(int64_t*)((char*)mem + 8) = length;
    if (vm->heap_obj_count >= vm->heap_obj_cap) {
        int new_cap = vm->heap_obj_cap ? vm->heap_obj_cap * 2 : 16;
        void** grown = (void**)realloc(vm->heap_objs, (size_t)new_cap * sizeof(void*));
        if (!grown) { arc_release(mem); return NULL; }
        vm->heap_objs = grown;
        vm->heap_obj_cap = new_cap;
    }
    vm->heap_objs[vm->heap_obj_count++] = mem;
    if (vm->live_alloc_count >= vm->live_alloc_cap) {
        int new_cap = vm->live_alloc_cap ? vm->live_alloc_cap * 2 : 16;
        void** grown = (void**)realloc(vm->live_allocs, (size_t)new_cap * sizeof(void*));
        if (!grown) { cvm_heap_object_untrack(vm, mem); arc_release(mem); return NULL; }
        vm->live_allocs = grown;
        vm->live_alloc_cap = new_cap;
    }
    vm->live_allocs[vm->live_alloc_count++] = mem;
    return mem;
}

static void* cvm_heap_object_alloc_ex(CvmState* vm, size_t size,
                                     const char* class_name,
                                     const int* managed_offsets,
                                     int n_managed, const MirClass* type) {
    void* mem;
    CvmClassInfo* info;
    if (size < 16) size = 16;

    if (size > INT_MAX || !cvm_class_layout_valid(size, managed_offsets, n_managed)) {
        cvm_diag(vm, "[CVM] invalid managed-field layout for class '%s' (size=%llu, fields=%d)\n",
                 class_name ? class_name : "$anon",
                 (unsigned long long)size, n_managed);
        vm->trap_code = CVM_TRAP_INVALID_OBJECT_LAYOUT;
        return NULL;
    }

    info = cvm_class_info_get(class_name ? class_name : "$anon",
                              (int)size, managed_offsets, n_managed);
    if (!info) return NULL;
    if (info && info->n_managed > 0) {
        mem = arc_alloc_full(size, cvm_class_dtor, cvm_class_scan);
        if (mem) arc_set_cycle_clear(mem, cvm_class_cycle_clear);
    } else if (info) {
        mem = arc_alloc_full(size, cvm_class_dtor, NULL);
        if (mem) arc_mark_acyclic(mem);
    }
    if (!mem) {
        cvm_class_info_release(info);
        return NULL;
    }

    if (info) {
        CvmObjHeader* hdr = (CvmObjHeader*)calloc(1, sizeof(CvmObjHeader));
        if (!hdr) {
            arc_release(mem);
            cvm_class_info_release(info);
            return NULL;
        }
        hdr->info = info;
        hdr->owner_vm = vm;
        hdr->type = type;
        *(CvmObjHeader**)mem = hdr;
    }

    if (vm->heap_obj_count >= vm->heap_obj_cap) {
        int new_cap = vm->heap_obj_cap ? vm->heap_obj_cap * 2 : 16;
        void** grown = (void**)realloc(vm->heap_objs,
                                      (size_t)new_cap * sizeof(void*));
        if (!grown) {
            arc_release(mem);
            return NULL;
        }
        vm->heap_objs = grown;
        vm->heap_obj_cap = new_cap;
    }
    vm->heap_objs[vm->heap_obj_count++] = mem;

    if (vm->live_alloc_count >= vm->live_alloc_cap) {
        int new_cap = vm->live_alloc_cap ? vm->live_alloc_cap * 2 : 16;
        void** grown = (void**)realloc(vm->live_allocs,
                                      (size_t)new_cap * sizeof(void*));
        if (!grown) {
            cvm_heap_object_untrack(vm, mem);
            arc_release(mem);
            return NULL;
        }
        vm->live_allocs = grown;
        vm->live_alloc_cap = new_cap;
    }
    vm->live_allocs[vm->live_alloc_count++] = mem;
    return mem;
}

void cvm_state_destroy(CvmState* vm) {
    int unreclaimed;
    if (!vm) return;
    /* Collect cycles that became unreachable after MIR releases. Residual
     * objects still owned by this VM remain rooted until the reclaim below.
     * Keep owner_vm live during teardown collection and emergency reclaim so
     * cvm_class_cycle_clear and cvm_class_dtor can untrack freed leaf
     * children (e.g. strings owned solely by a cyclic class) from heap_objs. */
    cvm_collect_cycles();
    unreclaimed = vm->live_alloc_count;
    /* Emergency reclaim: one residual ownership per MIR-unaccounted object. */
    while (vm->heap_obj_count > 0) {
        void* obj = vm->heap_objs[vm->heap_obj_count - 1];
        MemoryManager* mm = cvm_mm();
        vm->heap_obj_count--;
        if (!obj) continue;
        if (!mm) continue;
        mem_arc_release(mm, obj);
    }
    /* Residual releases can drop the last external root of a cycle. */
    cvm_collect_cycles();
    /* Sever owner_vm back-pointers on any surviving objects before freeing vm
     * so destructors that run later (external owners) never touch it. */
    for (int i = 0; i < vm->live_alloc_count; i++) {
        void* obj = vm->live_allocs[i];
        ArcHeader* ah;
        CvmObjHeader* hdr;
        if (!obj) continue;
        ah = arc_get_header(obj);
        if (!ah || (ah->destructor != cvm_class_dtor && ah->destructor != cvm_array_dtor)) continue;
        hdr = *(CvmObjHeader**)obj;
        if (hdr && hdr->owner_vm == vm)
            hdr->owner_vm = NULL;
    }
    free(vm->heap_objs);
    free(vm->live_allocs);
    free(vm->globals);
    free(vm->profiles);
    free(vm);
    cvm_report_arc_stats(unreclaimed);
}

int64_t cvm_run(CvmState* vm, const char* entry, int64_t* args, int n_args) {
    if (!vm || !vm->module) return 0;
    if (!cvm_module_supported(vm, "CVM")) return 0;
    MirFunction* func = mir_module_find_function(vm->module, entry);
    if (!func) {
        cvm_diag(vm, "[CVM] entry function '%s' not found\n", entry);
        return -1;
    }
    CvmReg reg_args[64];
    int cnt = n_args < 64 ? n_args : 64;
    for (int i = 0; i < cnt; i++) reg_args[i] = (CvmReg)args[i];

    CvmProfile* prof = cvm_get_profile(vm, func);
    if (!prof) return 0;
    prof->call_count++;

    /* Tiering check — same logic as cvm_dispatch_call */
    if (prof->tier == CVM_TIER_NATIVE && prof->native_fn &&
        !cvm_function_has_checked_integer_op(func)) {
        vm->jit_calls++;
        CvmReg jit_regs[64];
        memcpy(jit_regs, reg_args, (size_t)cnt * sizeof(CvmReg));
        if (vm->jit) cjb_call(vm->jit, prof, jit_regs, cnt);
        else prof->native_fn(jit_regs, cnt);
        return (int64_t)jit_regs[0];
    }
    if (prof->tier == CVM_TIER_INTERPRET && vm->jit &&
        !cvm_function_has_checked_integer_op(func) &&
        (prof->call_count == CVM_JIT_THRESHOLD ||
         (prof->call_count > CVM_JIT_THRESHOLD && (prof->call_count & 63) == 0))) {
        prof->tier = CVM_TIER_JIT_PENDING;
        JitResult jr = cjb_compile_function(vm->jit, vm->module, func, prof);
        if (jr != JIT_OK) {
            prof->tier = CVM_TIER_JIT_DENIED;   /* never retry */
        }
    }

    return (int64_t)cvm_exec_function(vm, func, reg_args, cnt);
}

CvmReg cvm_call_function(CvmState* vm, MirFunction* func,
                          CvmReg* args, int n_args) {
    if (!vm || !func || !cvm_function_supported(vm, func, "CVM")) return 0;
    CvmProfile* prof = cvm_get_profile(vm, func);
    if (!prof) return 0;
    prof->call_count++;
    return cvm_exec_function(vm, func, args, n_args);
}

void cvm_print_stats(CvmState* vm, FILE* out) {
    (void)out;
    char line[256];
    size_t n = cpx_fmt_snprintf(line, sizeof(line), "CVM Statistics\n");
    (void)cpx_io_write_all_fd(1, line, n);
    n = cpx_fmt_snprintf(line, sizeof(line), "  Instructions executed : %llu\n",
                         (unsigned long long)vm->inst_executed);
    (void)cpx_io_write_all_fd(1, line, n);
    n = cpx_fmt_snprintf(line, sizeof(line), "  JIT calls             : %llu\n",
                         (unsigned long long)vm->jit_calls);
    (void)cpx_io_write_all_fd(1, line, n);
    n = cpx_fmt_snprintf(line, sizeof(line), "  Frame depth peak      : %d\n", vm->frame_depth_peak);
    (void)cpx_io_write_all_fd(1, line, n);
    n = cpx_fmt_snprintf(line, sizeof(line), "  Trap code             : %d\n", vm->trap_code);
    (void)cpx_io_write_all_fd(1, line, n);
    n = cpx_fmt_snprintf(line, sizeof(line), "  Functions profiled    : %d\n", vm->profile_count);
    (void)cpx_io_write_all_fd(1, line, n);
    for (int i = 0; i < vm->profile_count; i++) {
        CvmProfile* p = &vm->profiles[i];
        n = cpx_fmt_snprintf(line, sizeof(line), "    [%s] calls=%d tier=%s\n",
                             p->func_name ? p->func_name : "(unnamed)",
                             p->call_count,
                             p->tier == CVM_TIER_NATIVE ? "native"
                             : p->tier == CVM_TIER_JIT_PENDING ? "pending"
                             : p->tier == CVM_TIER_JIT_DENIED ? "denied"
                             : "interpret");
        (void)cpx_io_write_all_fd(1, line, n);
    }
}
