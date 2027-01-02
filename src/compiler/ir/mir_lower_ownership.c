/*
 * Casprix Compiler — MIR Ownership & ARC Lowering Helpers
 *
 * Extracted from mir_lower.c. Manages per-scope owned ARC slot tracking,
 * move/reinit transitions, fresh-ownership classification, managed stores,
 * and scope-exit / return release emission.
 *
 * Note: production lowering emits MIR_ARC_RETAIN / MIR_ARC_RELEASE rather
 * than MIR_DROP.
 */

#include "mir_lower_internal.h"
#include <stdlib.h>

bool mir_lower_type_is_arc_class(MirLowerCtx* ctx, DataType dt,
                                 const char* class_name) {
    /* Heap arrays and classes/strings are ARC-managed slots.
     * Static arrays are stack-allocated; slices are non-owning interior
     * pointers (must never be retained or released directly). */
    if (dt != TYPE_CLASS && dt != TYPE_STRING && dt != TYPE_STRBUF &&
        dt != TYPE_ARRAY && dt != TYPE_FUNC)
        return false;
    return dt != TYPE_CLASS || !mir_lower_enum_type(ctx, class_name);
}

void mir_lower_own_slot(MirLowerCtx* ctx, MirValueId alloca_id) {
    if (alloca_id == MIR_VALUE_NONE) return;
    if (ctx->arc_owned_count >= ctx->arc_owned_capacity) {
        ctx->arc_owned_capacity = ctx->arc_owned_capacity ? ctx->arc_owned_capacity * 2 : 32;
        ctx->arc_owned = realloc(ctx->arc_owned,
                                 (size_t)ctx->arc_owned_capacity * sizeof(ctx->arc_owned[0]));
    }
    ctx->arc_owned[ctx->arc_owned_count].alloca_id = alloca_id;
    ctx->arc_owned[ctx->arc_owned_count].scope_depth = ctx->arc_scope_depth;
    ctx->arc_owned[ctx->arc_owned_count].cleanup = NULL;
    ctx->arc_owned_count++;
}

bool mir_lower_slot_is_owned(MirLowerCtx* ctx, MirValueId alloca_id) {
    for (int i = ctx->arc_owned_count - 1; i >= 0; i--)
        if (ctx->arc_owned[i].alloca_id == alloca_id) return true;
    return false;
}

void mir_lower_emit_arc_releases_from(MirLowerCtx* ctx, int min_depth) {
    MirType* ptr_ty;
    if (mir_block_is_terminated(ctx->builder.current_block)) return;
    ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    for (int i = ctx->arc_owned_count - 1; i >= 0; i--) {
        if (ctx->arc_owned[i].scope_depth < min_depth) break;
        mir_build_arc_release(&ctx->builder,
            mir_build_load(&ctx->builder, ctx->arc_owned[i].alloca_id, ptr_ty));
    }
}

void mir_lower_arc_scope_pop_to(MirLowerCtx* ctx, int new_depth) {
    while (ctx->arc_owned_count > 0 &&
           ctx->arc_owned[ctx->arc_owned_count - 1].scope_depth > new_depth) {
        ctx->arc_owned_count--;
    }
    ctx->arc_scope_depth = new_depth;
}

bool mir_lower_expr_transfers_fresh_arc(MirLowerCtx* ctx, Expr* expr) {
    if (!expr) return false;
    switch (expr->type) {
        case EXPR_NEW:
        case EXPR_ARRAY_LITERAL:
        case EXPR_LAMBDA:
            return true;
        case EXPR_LITERAL:
            return expr->as.literal.type == TYPE_STRING;
        case EXPR_BINARY:
            return expr->as.binary.operator == TOKEN_PLUS && expr->data_type == TYPE_STRING;
        case EXPR_VARIABLE:
            return expr->as.variable.is_move || mir_lower_is_function_reference(ctx, expr);
        case EXPR_UNARY:
            return expr->as.unary.operator == TOKEN_MOVE ||
                   (expr->as.unary.operator == TOKEN_BITAND &&
                    mir_lower_expr_transfers_fresh_arc(ctx, expr->as.unary.operand));
        /* Every callable returns managed values at +1 (see lower_return). */
        case EXPR_CALL:
        case EXPR_MATCH: /* the arms store it at +1 */
            return mir_lower_type_is_arc_class(ctx, expr->data_type, expr->class_name);
        case EXPR_MEMBER_ACCESS:
            /* Reading a field of a temporary retains the field before the
             * temporary is released (see lower_member_access). */
            return mir_lower_type_is_arc_class(ctx, expr->data_type, expr->class_name) &&
                   (expr->as.member.is_method_call ||
                    mir_lower_expr_transfers_fresh_arc(ctx, expr->as.member.object));
        case EXPR_SUPER:
            return expr->as.super_expr.is_method_call &&
                   mir_lower_type_is_arc_class(ctx, expr->data_type, expr->class_name);
        case EXPR_STATIC_ACCESS:
            return expr->as.static_access.is_method_call &&
                   mir_lower_type_is_arc_class(ctx, expr->data_type, expr->class_name);
        case EXPR_INDEX:
            /* Indexing a temporary array retains the element before the
             * array itself is released (see lower_index). */
            return !mir_lower_expr_is_slice_range(expr) &&
                   mir_lower_type_is_arc_class(ctx, expr->data_type, expr->class_name) &&
                   mir_lower_expr_transfers_fresh_arc(ctx,
                       mir_lower_slice_base(expr->as.index.array));
        default:
            return false;
    }
}

void mir_lower_release_if_fresh(MirLowerCtx* ctx, Expr* expr, MirValueId value) {
    if (expr && value != MIR_VALUE_NONE &&
        mir_lower_type_is_arc_class(ctx, expr->data_type, expr->class_name) &&
        mir_lower_expr_transfers_fresh_arc(ctx, expr))
        mir_build_arc_release(&ctx->builder, value);
}

void mir_lower_store_arc_owned(MirLowerCtx* ctx, MirValueId slot_ptr,
                               MirValueId value, bool value_is_fresh) {
    MirType* ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    MirValueId old = mir_build_load(&ctx->builder, slot_ptr, ptr_ty);
    if (!value_is_fresh) {
        mir_build_arc_retain(&ctx->builder, value);
    }
    mir_build_store(&ctx->builder, slot_ptr, value);
    mir_build_arc_release(&ctx->builder, old);
}

bool mir_lower_hold(MirLowerCtx* ctx, Expr* expr, MirValueId value) {
    if (!expr || !mir_lower_type_is_arc_class(ctx, expr->data_type, expr->class_name))
        return false;
    if (mir_lower_expr_transfers_fresh_arc(ctx, expr)) return true;
    if (expr->type == EXPR_UNARY && expr->as.unary.operator == TOKEN_BITAND)
        expr = expr->as.unary.operand;
    /* No callee can reassign this function's own locals. */
    if (expr->type == EXPR_THIS) return false;
    if (expr->type == EXPR_VARIABLE &&
        mir_lower_var_get(ctx, expr->as.variable.name, NULL) != MIR_VALUE_NONE)
        return false;
    mir_build_arc_retain(&ctx->builder, value);
    return true;
}

bool mir_lower_expr_may_call(const Expr* expr) {
    if (!expr) return false;
    switch (expr->type) {
        case EXPR_LITERAL:
        case EXPR_VARIABLE:
        case EXPR_THIS:
        case EXPR_LAMBDA: /* creating a closure does not run it */
            return false;
        case EXPR_UNARY:
            return mir_lower_expr_may_call(expr->as.unary.operand);
        case EXPR_BINARY:
            return mir_lower_expr_may_call(expr->as.binary.left) ||
                   mir_lower_expr_may_call(expr->as.binary.right);
        case EXPR_INDEX:
            return mir_lower_expr_may_call(expr->as.index.array) ||
                   mir_lower_expr_may_call(expr->as.index.index);
        case EXPR_MEMBER_ACCESS:
            return expr->as.member.is_method_call ||
                   mir_lower_expr_may_call(expr->as.member.object);
        case EXPR_STATIC_ACCESS:
            return expr->as.static_access.is_method_call;
        default:
            return true;
    }
}
