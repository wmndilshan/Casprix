/*
 * Casprix Compiler — MIR Parameter and Argument Lowering
 *
 * Single definition of the source-level calling convention. Functions,
 * methods, constructors, static methods, and closures all expand their
 * parameters and arguments here, so the caller and callee cannot disagree:
 *
 *   - A slice occupies two MIR parameters: data pointer, then i64 length.
 *   - An owned managed parameter transfers one strong reference. The caller
 *     retains unless the argument is already a fresh +1 value; the callee
 *     releases it at scope exit.
 *   - A borrowed managed parameter receives the object pointer with no
 *     reference-count change on either side.
 *   - An extern callee does not take part in ARC. Arguments are lent for the
 *     duration of the call and fresh temporaries are released afterwards.
 */

#include "mir_lower_internal.h"
#include "compiler/sema/type_compat.h"
#include <stdio.h>
#include <string.h>

/* ── Callee side ─────────────────────────────────────────────────────── */

static DataType slice_param_elem_type(const Parameter* p) {
    if (p->type_info && p->type_info->element_type)
        return p->type_info->element_type->base;
    return TYPE_INT;
}

int mir_lower_param_slots(const Parameter* params, int count) {
    int slots = 0;
    for (int i = 0; i < count; i++)
        slots += params[i].type == TYPE_SLICE ? 2 : 1;
    return slots;
}

void mir_lower_fill_params(MirLowerCtx* ctx, const Parameter* params, int count,
                           MirParam* out) {
    int slot = 0;
    for (int i = 0; i < count; i++) {
        const Parameter* p = &params[i];
        out[slot].name = p->name;
        out[slot].value_id = MIR_VALUE_NONE;
        if (p->type != TYPE_SLICE) {
            out[slot++].type = mir_lower_named_type(ctx, p->type, p->class_name);
            continue;
        }
        {
            DataType et = slice_param_elem_type(p);
            bool scalar = mir_lower_scalar_elem_type(et);
            char len_name[160];
            snprintf(len_name, sizeof(len_name), "%s__len", p->name ? p->name : "slice");
            out[slot].type = mir_type_ptr(ctx->module, scalar
                ? mir_lower_type(ctx, et) : mir_type_i8(ctx->module));
            /* The interpreter needs to know that this pointer has a packed
             * element stride; an untyped ptr i8 means 8-byte slots. */
            out[slot++].is_typed_ptr = scalar;
            out[slot].name = mir_arena_strdup(ctx->module->arena, len_name);
            out[slot].type = mir_type_i64(ctx->module);
            out[slot++].value_id = MIR_VALUE_NONE;
        }
    }
}

static MirValueId bind_param_slot(MirLowerCtx* ctx, const MirParam* param) {
    MirValueId slot = mir_build_alloca(&ctx->builder, param->type);
    mir_build_store(&ctx->builder, slot, param->value_id);
    return slot;
}

void mir_lower_bind_params(MirLowerCtx* ctx, const Parameter* params, int count,
                           MirFunction* func, int first) {
    int slot = first;
    for (int i = 0; i < count; i++) {
        const Parameter* p = &params[i];
        const MirParam* mp = &func->params[slot++];
        MirValueId home = bind_param_slot(ctx, mp);
        mir_lower_var_set(ctx, mp->name, home, mp->type);
        if (p->type == TYPE_SLICE) {
            MirValueId len = bind_param_slot(ctx, &func->params[slot++]);
            mir_lower_var_set_slice_len(ctx, home, len);
            mir_lower_var_set_elem_type(ctx, home, slice_param_elem_type(p));
        } else if (p->ownership == OWNERSHIP_OWNED &&
                   mir_lower_type_is_arc_class(ctx, p->type, p->class_name)) {
            mir_lower_own_slot(ctx, home);
        }
        if (array_type_element(p->type_info))
            mir_lower_var_set_elem_type(ctx, home, array_type_element(p->type_info)->base);
    }
}

/* ── Caller side ─────────────────────────────────────────────────────── */

MirValueId mir_lower_widen_integer(MirLowerCtx* ctx, MirValueId value,
                                   DataType from, DataType to) {
    int from_rank;
    int to_rank;
    if (value == MIR_VALUE_NONE || from == to)
        return value;
    if (type_conversion_kind(from, to) != TYPE_CONV_IMPLICIT)
        return value;
    from_rank = type_int_rank(from);
    to_rank = type_int_rank(to);
    if (from_rank < 0 || to_rank <= from_rank)
        return value;
    if (type_is_unsigned(from))
        return mir_build_zext(&ctx->builder, value, mir_lower_type(ctx, to));
    if (type_is_signed(from) || from == TYPE_CHAR)
        return mir_build_sext(&ctx->builder, value, mir_lower_type(ctx, to));
    return value;
}

/* Lends a slice for the call. `*held` is the array object to release after it,
 * or MIR_VALUE_NONE if nothing the callee does can free the elements. */
static MirValueId lower_slice_arg(MirLowerCtx* ctx, Expr* arg, MirValueId* len,
                                  MirValueId* held) {
    MirSlice slice = mir_lower_slice_value(ctx, arg);
    *len = slice.length;
    *held = MIR_VALUE_NONE;
    if (slice.object != MIR_VALUE_NONE && mir_lower_hold(ctx, slice.array, slice.object))
        *held = slice.object;
    /* Unknown length: an empty view makes every callee access trap. */
    if (*len == MIR_VALUE_NONE)
        *len = mir_build_const_int(&ctx->builder, 0, mir_type_i64(ctx->module));
    return slice.data;
}

static bool is_managed_borrow(MirLowerCtx* ctx, const Expr* arg) {
    const Expr* place;
    if (arg->type != EXPR_UNARY || arg->as.unary.operator != TOKEN_BITAND) return false;
    place = arg->as.unary.operand;
    return place && mir_lower_type_is_arc_class(ctx, place->data_type, place->class_name);
}

void mir_lower_call_args(MirLowerCtx* ctx, Expr** exprs, int count,
                         const MirCallSig* sig, int hidden, MirCallArgs* out) {
    size_t cap = (size_t)hidden + (size_t)count * 2u;
    int n = hidden;
    out->temp_count = 0;
    out->temp_mark = mir_lower_temp_mark(ctx);
    out->is_extern = sig->is_extern;
    out->temps = NULL;
    out->args = NULL;
    if (cap > 0)
        out->args = (MirValueId*)mir_arena_alloc(ctx->module->arena, cap * sizeof(MirValueId));
    if (count > 0)
        out->temps = (MirValueId*)mir_arena_alloc(ctx->module->arena,
                                                  (size_t)count * sizeof(MirValueId));
    for (int i = 0; i < count; i++) {
        Expr* arg = exprs[i];
        bool typed = sig->types && i < sig->count;
        DataType expected = typed ? sig->types[i] : TYPE_ERROR;
        OwnershipMode own = (sig->owns && i < sig->count) ? sig->owns[i] : OWNERSHIP_OWNED;
        MirValueId value;

        if (!arg) {
            out->args[n++] = MIR_VALUE_NONE;
            continue;
        }
        if (expected == TYPE_SLICE) {
            MirValueId len;
            MirValueId held;
            out->args[n++] = lower_slice_arg(ctx, arg, &len, &held);
            out->args[n++] = len;
            if (held != MIR_VALUE_NONE) out->temps[out->temp_count++] = held;
            mir_lower_temp_push(ctx, held);
            continue;
        }
        if (own != OWNERSHIP_OWNED && is_managed_borrow(ctx, arg)) {
            /* Pass the object pointer, not the address of the local slot. */
            value = mir_lower_expr(ctx, arg->as.unary.operand);
            out->args[n++] = arg->as.unary.is_mut
                ? mir_build_borrow_mut(&ctx->builder, value)
                : mir_build_borrow(&ctx->builder, value);
            continue;
        }

        value = mir_lower_expr(ctx, arg);
        if (own == OWNERSHIP_OWNED &&
            mir_lower_type_is_arc_class(ctx, arg->data_type, arg->class_name)) {
            bool fresh = mir_lower_expr_transfers_fresh_arc(ctx, arg);
            if (sig->is_extern) {
                if (mir_lower_hold(ctx, arg, value)) {
                    out->temps[out->temp_count++] = value;
                    mir_lower_temp_push(ctx, value);
                }
            } else {
                if (!fresh) mir_build_arc_retain_for_callee(&ctx->builder, value);
                mir_lower_temp_push(ctx, value);
            }
        }
        if (typed) value = mir_lower_widen_integer(ctx, value, arg->data_type, expected);
        out->args[n++] = value;
    }
    out->count = n;
}

void mir_lower_finish_call(MirLowerCtx* ctx, const MirCallArgs* args) {
    /* The callee has taken the owned arguments, also when it throws. */
    mir_lower_temp_pop_to(ctx, args->temp_mark);
    if (!args->is_extern) {
        for (int i = 0; i < args->temp_count; i++) mir_lower_temp_push(ctx, args->temps[i]);
        mir_lower_check_call(ctx);
        mir_lower_temp_pop_to(ctx, args->temp_mark);
    }
    for (int i = 0; i < args->temp_count; i++)
        mir_build_arc_release(&ctx->builder, args->temps[i]);
}
