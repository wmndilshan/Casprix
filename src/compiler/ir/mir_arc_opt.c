/*
 * Removes reference counting that changes nothing.
 *
 * Both passes use the same argument. Between a retain and a later release of the
 * same object the count is one higher than without the two. They can go if the
 * object stays alive without that one, because then nobody can see the
 * difference: the language has no way to read a count.
 *
 * A release has a second effect. When it leaves references, it tells the cycle
 * collector that the rest may be a cycle. An object that moves from a variable
 * into memory without such a release can be in a cycle that is never found.
 *
 * docs/research/arc-optimization-roadmap.md has the plan these belong to.
 */
#include "mir_opt.h"

#include <stdlib.h>
#include <string.h>

/* Everything not listed may release an object, start a collection or hand
 * control to code that does. */
static bool keeps_counts(const MirInst* inst) {
    switch (inst->opcode) {
        case MIR_CONST_INT: case MIR_CONST_FLOAT: case MIR_CONST_BOOL:
        case MIR_CONST_NULL:
        case MIR_ADD: case MIR_SUB: case MIR_MUL:
        case MIR_NEG:
        case MIR_BAND: case MIR_BOR: case MIR_BXOR: case MIR_BNOT:
        case MIR_CMP_EQ: case MIR_CMP_NE: case MIR_CMP_LT:
        case MIR_CMP_LE: case MIR_CMP_GT: case MIR_CMP_GE:
        case MIR_LOGIC_AND: case MIR_LOGIC_OR: case MIR_LOGIC_NOT:
        case MIR_CAST: case MIR_BITCAST: case MIR_TRUNC: case MIR_ZEXT: case MIR_SEXT:
        case MIR_SITOFP: case MIR_FPTOSI: case MIR_COPY: case MIR_METHOD_ADDR:
        case MIR_GET_FIELD_PTR: case MIR_GET_ELEM_PTR: case MIR_GLOBAL_ADDR:
        case MIR_LOAD: case MIR_STORE: case MIR_ARC_RETAIN:
        case MIR_NOP:
            return true;
        default:
            return false;
    }
}

static void erase(MirInst* inst) {
    inst->opcode = MIR_NOP;
}

/* Arithmetic and the like: neither memory nor counts. */
static bool leaves_memory_alone(const MirInst* inst) {
    return keeps_counts(inst) && inst->opcode != MIR_LOAD &&
           inst->opcode != MIR_STORE && inst->opcode != MIR_ARC_RETAIN &&
           inst->opcode != MIR_METHOD_ADDR;
}

typedef struct {
    MirInst**    defs;      /* by value */
    MirFunction* func;
} Origins;

static bool find_origins(MirFunction* func, Origins* o) {
    o->func = func;
    o->defs = (MirInst**)calloc(func->next_value_id + 1, sizeof(MirInst*));
    if (!o->defs) return false;
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block)
        for (MirInst* inst = bb->first; inst; inst = inst->next)
            if (inst->result != MIR_VALUE_NONE) o->defs[inst->result] = inst;
    return true;
}

/* A small enum value in the type of a reference, which is odd. One that carries an
 * address is not; see mir_lower_enums.c. */
static bool is_number(const Origins* o, MirValueId value) {
    const MirInst* def = o->defs[value];
    if (!def) return false;
    if (def->opcode == MIR_CONST_INT) return (def->as.imm_i64 & 1) != 0;
    if (def->opcode == MIR_BITCAST) return is_number(o, def->as.unary.operand);
    return def->opcode == MIR_BOR &&
           (is_number(o, def->as.binary.lhs) || is_number(o, def->as.binary.rhs));
}

/* A value that holds no reference to anything, so it is in no cycle. */
static bool refers_to_nothing(const Origins* o, MirValueId value) {
    const MirInst* def = o->defs[value];
    MirType* type = mir_function_value_type(o->func, value);
    if (type && (type->kind == MIR_TYPE_BOOL || mir_type_is_integer(type) ||
                 type->kind == MIR_TYPE_F32 || type->kind == MIR_TYPE_F64))
        return true;
    if (!def) return false;
    return def->opcode == MIR_CONST_NULL || def->opcode == MIR_CONST_STRING ||
           is_number(o, value) ||
           (def->opcode == MIR_OBJ_ALLOC &&
            (def->as.obj_alloc.alloc_kind == MIR_ALLOC_CLASS ||
             def->as.obj_alloc.alloc_kind == MIR_ALLOC_ARRAY) &&
            def->as.obj_alloc.managed_field_count == 0 &&
            !def->as.obj_alloc.managed_elements);
}

/* ================================================================
 * A retain and a release with nothing between them that needs them
 *
 * As long as no count goes down, the object lives. From the first release of
 * something else on it may die early, which is harmless if nothing looks at it
 * or at a part of it any more. That is what storing a value into a field leaves
 * when the variable it came from dies: retain, store, release the old value,
 * release the variable.
 *
 * If a reference was stored in between, the release may be the only one that
 * tells the collector about a new cycle. It stays unless one of the two objects
 * cannot be in a cycle.
 * ================================================================ */

static MirInst* matching_release(const Origins* o, MirInst* retain) {
    const MirValueId object = retain->as.refop.ptr;
    const bool leaf = refers_to_nothing(o, object);
    MirInst* inst = retain->next;
    for (; inst && keeps_counts(inst); inst = inst->next)
        if (inst->opcode == MIR_STORE && !leaf &&
            !refers_to_nothing(o, inst->as.mem.value))
            return NULL;
    for (; inst; inst = inst->next) {
        if (inst->opcode == MIR_ARC_RELEASE) {
            if (inst->as.refop.ptr == object) return inst;
        } else if (!leaves_memory_alone(inst) || mir_inst_uses(inst, object)) {
            return NULL;
        }
    }
    return NULL;
}

int mir_pass_arc_elision(MirFunction* func) {
    int changes = 0;
    Origins origins;
    if (func->is_extern || !find_origins(func, &origins)) return 0;
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (MirInst* retain = bb->first; retain; retain = retain->next) {
            MirInst* release;
            if ((retain->opcode == MIR_ARC_RETAIN || retain->opcode == MIR_ARC_RELEASE) &&
                is_number(&origins, retain->as.refop.ptr)) {
                erase(retain);
                changes++;
                continue;
            }
            if (retain->opcode != MIR_ARC_RETAIN) continue;
            release = matching_release(&origins, retain);
            if (!release) continue;
            erase(retain);
            erase(release);
            changes++;
        }
    }
    free(origins.defs);
    return changes;
}

/* ================================================================
 * The last reference of a variable goes to the function that is called
 *
 *     arc.retain x  (for the callee)          call f(x)
 *     call f(x)                        =>
 *     arc.release x (the variable dies)
 *
 * The caller holds a reference of its own from before the retain until the
 * release. The callee gets that one. What has to be true:
 *
 * - `x` is an object this function made, received or was given by a call. A
 *   value read from a field belongs to the field, and the callee could clear it.
 * - The callee sees `x` once, and nothing else that lives only as long as `x`:
 *   it may let go of `x` and go on using a borrowed part of it.
 * - After the call nothing is read or written until the release, because it
 *   could be a part of `x`. Nothing is stored either, so the callee's own
 *   release is late enough to tell the collector about a cycle.
 *
 * The pass runs before inlining. Only then is a retain that lowering made for a
 * callee still followed by the call it was made for.
 * ================================================================ */

static bool is_parameter(const MirFunction* func, MirValueId value) {
    for (int i = 0; i < func->param_count; i++)
        if (func->params[i].value_id == value) return true;
    return false;
}

static bool is_held_here(const Origins* o, MirValueId value) {
    const MirInst* def = o->defs[value];
    if (!def) return is_parameter(o->func, value);
    return def->opcode == MIR_OBJ_ALLOC || def->opcode == MIR_CALL ||
           def->opcode == MIR_CALL_INDIRECT || def->opcode == MIR_CONST_STRING;
}

/* A pointer argument that stays valid if the callee lets go of the others. */
static bool stands_alone(const Origins* o, const MirInst* call, MirValueId arg) {
    const MirInst* def = o->defs[arg];
    while (def && (def->opcode == MIR_BORROW || def->opcode == MIR_BORROW_MUT ||
                   def->opcode == MIR_COPY)) {
        arg = def->as.transfer.source;
        def = o->defs[arg];
    }
    if (is_held_here(o, arg) || (def && def->opcode == MIR_CONST_NULL)) return true;
    for (const MirInst* inst = call->prev; inst; inst = inst->prev) {
        if (inst->opcode == MIR_CALL || inst->opcode == MIR_CALL_INDIRECT) return false;
        if (inst->opcode == MIR_ARC_RETAIN && inst->as.refop.for_callee &&
            inst->as.refop.ptr == arg)
            return true;
    }
    return false;
}

static bool passes_only_once(const Origins* o, const MirInst* call, MirValueId object) {
    int seen = 0;
    if (call->as.call.callee == object && call->opcode == MIR_CALL_INDIRECT) return false;
    for (int i = 0; i < call->as.call.n_args; i++) {
        const MirValueId arg = call->as.call.args[i];
        if (arg == MIR_VALUE_NONE) return false;
        if (arg == object) seen++;
        else if (mir_type_is_pointer(mir_function_value_type(o->func, arg)) &&
                 !stands_alone(o, call, arg))
            return false;
    }
    return seen == 1;
}

/* The call that gets the reference of `retain`, if nothing else uses it. */
static MirInst* receiving_call(MirInst* retain) {
    const MirValueId object = retain->as.refop.ptr;
    for (MirInst* inst = retain->next; inst; inst = inst->next) {
        if (!mir_inst_uses(inst, object)) continue;
        if (inst->opcode == MIR_CALL || inst->opcode == MIR_CALL_INDIRECT) return inst;
        if (inst->opcode != MIR_GET_FIELD_PTR && inst->opcode != MIR_GET_ELEM_PTR &&
            inst->opcode != MIR_LOAD)
            return NULL;
    }
    return NULL;
}

static bool reads_a_number_of_the_module(const Origins* o, const MirInst* inst) {
    const MirInst* place = inst->opcode == MIR_LOAD ? o->defs[inst->as.mem.ptr] : NULL;
    return place && place->opcode == MIR_GLOBAL_ADDR &&
           mir_type_is_integer(mir_function_value_type(o->func, inst->result));
}

/* The release of `object` between `inst` and `end`, if nothing before it could
 * look at the object. The test for an exception reads a module variable.
 * `clear` tells whether everything up to `end` was harmless. */
static MirInst* prompt_release(const Origins* o, MirInst* inst, const MirInst* end,
                               MirValueId object, bool* clear) {
    *clear = false;
    for (; inst != end; inst = inst->next) {
        if (inst->opcode == MIR_ARC_RELEASE) {
            if (inst->as.refop.ptr == object) return inst;
        } else if ((!leaves_memory_alone(inst) && !reads_a_number_of_the_module(o, inst)) ||
                   mir_inst_uses(inst, object)) {
            return NULL;
        }
    }
    *clear = true;
    return NULL;
}

static bool hand_over(const Origins* o, MirBlock* bb, MirInst* retain) {
    const MirValueId object = retain->as.refop.ptr;
    MirInst* releases[2] = { NULL, NULL };
    MirInst* call;
    bool clear;

    if (!is_held_here(o, object)) return false;
    call = receiving_call(retain);
    if (!call || !passes_only_once(o, call, object)) return false;

    releases[0] = prompt_release(o, call->next, bb->last, object, &clear);
    if (!releases[0]) {
        /* It may die on both ways out: the normal one and the exception. */
        if (!clear || bb->last->opcode != MIR_CONDBR || bb->succ_count != 2) return false;
        for (int i = 0; i < 2; i++) {
            MirBlock* next = bb->successors[i];
            if (next->pred_count != 1) return false;
            releases[i] = prompt_release(o, next->first, NULL, object, &clear);
            if (!releases[i]) return false;
        }
    }
    erase(retain);
    for (int i = 0; i < 2; i++)
        if (releases[i]) erase(releases[i]);
    return true;
}

int mir_pass_arc_handover(MirFunction* func) {
    int changes = 0;
    Origins origins;
    if (func->is_extern || !find_origins(func, &origins)) return 0;
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block)
        for (MirInst* inst = bb->first; inst; inst = inst->next)
            if (inst->opcode == MIR_ARC_RETAIN && inst->as.refop.for_callee &&
                hand_over(&origins, bb, inst))
                changes++;
    free(origins.defs);
    return changes;
}
