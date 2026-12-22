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
    ClassSymbol* cs;
    /* Heap arrays and classes/strings are ARC-managed slots.
     * Static arrays are stack-allocated; slices are non-owning interior
     * pointers (must never be retained or released directly). */
    if (dt != TYPE_CLASS && dt != TYPE_STRING && dt != TYPE_STRBUF &&
        dt != TYPE_ARRAY)
        return false;
    if (dt != TYPE_CLASS) return true;
    if (!ctx->symtable || !class_name) return true;
    cs = lookup_class(ctx->symtable, class_name);
    if (cs && cs->is_enum) return false;
    return true;
}

void mir_lower_arc_owned_push(MirLowerCtx* ctx, MirValueId alloca_id) {
    if (alloca_id == MIR_VALUE_NONE) return;
    if (ctx->arc_owned_count >= ctx->arc_owned_capacity) {
        ctx->arc_owned_capacity = ctx->arc_owned_capacity ? ctx->arc_owned_capacity * 2 : 32;
        ctx->arc_owned = realloc(ctx->arc_owned,
                                 (size_t)ctx->arc_owned_capacity * sizeof(ctx->arc_owned[0]));
    }
    ctx->arc_owned[ctx->arc_owned_count].alloca_id = alloca_id;
    ctx->arc_owned[ctx->arc_owned_count].scope_depth = ctx->arc_scope_depth;
    ctx->arc_owned[ctx->arc_owned_count].moved = false;
    ctx->arc_owned_count++;
}

void mir_lower_arc_owned_mark_moved(MirLowerCtx* ctx, MirValueId alloca_id) {
    for (int i = ctx->arc_owned_count - 1; i >= 0; i--) {
        if (ctx->arc_owned[i].alloca_id == alloca_id) {
            ctx->arc_owned[i].moved = true;
            return;
        }
    }
}

void mir_lower_arc_owned_mark_unmoved(MirLowerCtx* ctx, MirValueId alloca_id) {
    for (int i = ctx->arc_owned_count - 1; i >= 0; i--) {
        if (ctx->arc_owned[i].alloca_id == alloca_id) {
            ctx->arc_owned[i].moved = false;
            return;
        }
    }
}

void mir_lower_emit_arc_release_slot(MirLowerCtx* ctx, MirValueId alloca_id) {
    MirType* ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    MirValueId val = mir_build_load(&ctx->builder, alloca_id, ptr_ty);
    mir_build_arc_release(&ctx->builder, val);
}

void mir_lower_emit_arc_releases_from(MirLowerCtx* ctx, int min_depth,
                                      MirValueId skip_alloca) {
    if (mir_block_is_terminated(ctx->builder.current_block)) return;
    for (int i = ctx->arc_owned_count - 1; i >= 0; i--) {
        if (ctx->arc_owned[i].scope_depth < min_depth) break;
        if (ctx->arc_owned[i].moved) continue;
        if (ctx->arc_owned[i].alloca_id == skip_alloca) continue;
        mir_lower_emit_arc_release_slot(ctx, ctx->arc_owned[i].alloca_id);
    }
}

void mir_lower_arc_scope_pop_to(MirLowerCtx* ctx, int new_depth) {
    while (ctx->arc_owned_count > 0 &&
           ctx->arc_owned[ctx->arc_owned_count - 1].scope_depth > new_depth) {
        ctx->arc_owned_count--;
    }
    ctx->arc_scope_depth = new_depth;
}

bool mir_lower_expr_transfers_fresh_arc(Expr* expr) {
    if (!expr) return false;
    if (expr->type == EXPR_NEW || expr->type == EXPR_ARRAY_LITERAL) return true;
    if (expr->type == EXPR_LITERAL && expr->as.literal.type == TYPE_STRING) return true;
    if (expr->type == EXPR_BINARY && expr->as.binary.operator == TOKEN_PLUS &&
        expr->data_type == TYPE_STRING)
        return true;
    if (expr->type == EXPR_CALL &&
        (expr->data_type == TYPE_CLASS || expr->data_type == TYPE_STRING ||
         expr->data_type == TYPE_STRBUF || expr->data_type == TYPE_ARRAY))
        return true;
    if (expr->type == EXPR_MEMBER_ACCESS && expr->as.member.is_method_call &&
        expr->data_type == TYPE_STRING &&
        expr->as.member.object &&
        expr->as.member.object->data_type == TYPE_STRBUF)
        return true;
    if (expr->type == EXPR_VARIABLE && expr->as.variable.is_move) return true;
    if (expr->type == EXPR_UNARY && expr->as.unary.operator == TOKEN_MOVE) return true;
    return false;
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
