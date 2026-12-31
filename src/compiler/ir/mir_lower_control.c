/* Lowering of branches, loops and matches. */
#include "mir_lower_internal.h"

/* Continues in `block`, if anything branches to it. Otherwise it is taken back
 * and lowering stays in a finished block, so callers emit nothing more. */
bool mir_lower_continue_in(MirLowerCtx* ctx, MirBlock* block) {
    if (block->pred_count == 0) {
        mir_function_discard_block(ctx->builder.func, block);
        return false;
    }
    mir_builder_set_block(&ctx->builder, block);
    return true;
}

void mir_lower_if(MirLowerCtx* ctx, Stmt* stmt) {
    IfStmt* if_s = &stmt->as.if_stmt;

    MirBlock* then_bb = mir_function_add_block(ctx->builder.func, "if.then");
    MirBlock* else_bb = if_s->else_branch
                        ? mir_function_add_block(ctx->builder.func, "if.else")
                        : NULL;
    MirBlock* merge_bb = mir_function_add_block(ctx->builder.func, "if.merge");

    MirValueId cond = mir_lower_expr(ctx, if_s->condition);
    mir_build_condbr(&ctx->builder, cond, then_bb, else_bb ? else_bb : merge_bb);

    /* Then branch */
    mir_builder_set_block(&ctx->builder, then_bb);
    mir_lower_stmt(ctx, if_s->then_branch);
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_build_br(&ctx->builder, merge_bb);
    }

    /* Else branch */
    if (else_bb) {
        mir_builder_set_block(&ctx->builder, else_bb);
        mir_lower_stmt(ctx, if_s->else_branch);
        if (!mir_block_is_terminated(ctx->builder.current_block)) {
            mir_build_br(&ctx->builder, merge_bb);
        }
    }

    (void)mir_lower_continue_in(ctx, merge_bb);
}

static void enter_loop(MirLowerCtx* ctx, MirLoop* loop, MirBlock* break_bb,
                       MirBlock* continue_bb) {
    loop->break_bb = break_bb;
    loop->continue_bb = continue_bb;
    loop->arc_depth = ctx->arc_scope_depth;
    loop->handler = ctx->unwind.handler;
    loop->outer = ctx->loop;
    ctx->loop = loop;
}

void mir_lower_while(MirLowerCtx* ctx, Stmt* stmt) {
    WhileStmt* w = &stmt->as.while_stmt;

    MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "while.cond");
    MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "while.body");
    MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "while.exit");

    MirLoop loop;
    enter_loop(ctx, &loop, exit_bb, cond_bb);

    mir_build_br(&ctx->builder, cond_bb);

    /* Condition */
    mir_builder_set_block(&ctx->builder, cond_bb);
    MirValueId cond = mir_lower_expr(ctx, w->condition);
    mir_build_condbr(&ctx->builder, cond, body_bb, exit_bb);

    /* Body */
    mir_builder_set_block(&ctx->builder, body_bb);
    mir_lower_stmt(ctx, w->body);
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_build_br(&ctx->builder, cond_bb);
    }

    ctx->loop = loop.outer;
    mir_builder_set_block(&ctx->builder, exit_bb);
}

void mir_lower_for(MirLowerCtx* ctx, Stmt* stmt) {
    ForStmt* f = &stmt->as.for_stmt;

    /* Initializer */
    if (f->variable) {
        MirType* var_type = mir_lower_type(ctx, f->var_type);
        MirValueId alloca_id = mir_build_alloca(&ctx->builder, var_type);
        mir_lower_var_set(ctx, f->variable, alloca_id, var_type);
        if (f->initializer) {
            MirValueId init = mir_lower_expr(ctx, f->initializer);
            mir_build_store(&ctx->builder, alloca_id, init);
        }
    }

    MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "for.cond");
    MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "for.body");
    MirBlock* incr_bb = mir_function_add_block(ctx->builder.func, "for.incr");
    MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "for.exit");

    MirLoop loop;
    enter_loop(ctx, &loop, exit_bb, incr_bb);

    mir_build_br(&ctx->builder, cond_bb);

    /* Condition */
    mir_builder_set_block(&ctx->builder, cond_bb);
    if (f->condition) {
        MirValueId cond = mir_lower_expr(ctx, f->condition);
        mir_build_condbr(&ctx->builder, cond, body_bb, exit_bb);
    } else {
        mir_build_br(&ctx->builder, body_bb); /* infinite loop */
    }

    /* Body */
    mir_builder_set_block(&ctx->builder, body_bb);
    mir_lower_stmt(ctx, f->body);
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_build_br(&ctx->builder, incr_bb);
    }

    /* Increment */
    if (mir_lower_continue_in(ctx, incr_bb)) {
        if (f->increment) mir_lower_stmt(ctx, f->increment);
        mir_build_br(&ctx->builder, cond_bb);
    }

    ctx->loop = loop.outer;
    (void)mir_lower_continue_in(ctx, exit_bb);
}

/* A sequence being iterated: where its elements start and how many it has. */
typedef struct {
    MirValueId data;
    MirValueId length;
} IterSource;

/* Own the array for the whole loop: the body may reassign or drop the binding
 * it came from. */
static void own_iterated_array(MirLowerCtx* ctx, Expr* expr, MirValueId array) {
    MirValueId home = mir_build_alloca(&ctx->builder,
        mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    if (!mir_lower_expr_transfers_fresh_arc(ctx, expr))
        mir_build_arc_retain(&ctx->builder, array);
    mir_build_store(&ctx->builder, home, array);
    mir_lower_own_slot(ctx, home);
}

static IterSource lower_iter_source(MirLowerCtx* ctx, Expr* iterable, DataType elem_dt,
                                    const char* class_name) {
    MirType* i64_ty = mir_type_i64(ctx->module);
    IterSource src = { MIR_VALUE_NONE, MIR_VALUE_NONE };

    if (iterable->data_type == TYPE_SLICE) {
        MirSlice slice = mir_lower_slice_value(ctx, iterable);
        src.data = slice.data;
        src.length = slice.length;
        if (slice.object != MIR_VALUE_NONE)
            own_iterated_array(ctx, slice.array, slice.object);
    } else if (iterable->data_type == TYPE_STATIC_ARRAY) {
        src.length = mir_lower_static_array_length(ctx, iterable);
        src.data = mir_lower_expr(ctx, iterable);
    } else {
        MirValueId array = mir_lower_expr(ctx, iterable);
        own_iterated_array(ctx, iterable, array);
        src.length = mir_build_load(&ctx->builder,
            mir_build_get_field_ptr_typed(&ctx->builder, array, 1,
                                          mir_type_ptr(ctx->module, i64_ty)), i64_ty);
        src.data = mir_build_get_field_ptr_typed(&ctx->builder, array, 2,
            mir_lower_heap_array_data_ptr_type(ctx, iterable, elem_dt, class_name));
    }
    return src;
}

static void lower_for_in_array(MirLowerCtx* ctx, ForInStmt* f) {
    MirType* i64_ty = mir_type_i64(ctx->module);
    MirType* elem_ty = mir_lower_named_type(ctx, f->var_type, f->var_class_name);
    int outer_depth = ctx->arc_scope_depth;
    int outer_vars = ctx->var_map_count;
    MirValueId one = mir_build_const_int(&ctx->builder, 1, i64_ty);

    ctx->arc_scope_depth++; /* scope of the iterated array */
    IterSource src = lower_iter_source(ctx, f->iterable, f->var_type, f->var_class_name);
    if (src.data == MIR_VALUE_NONE || src.length == MIR_VALUE_NONE) {
        mir_lower_error(ctx, "for-in: unsupported iterable expression");
        ctx->arc_scope_depth = outer_depth;
        return;
    }

    MirValueId idx_ptr = mir_build_alloca(&ctx->builder, i64_ty);
    MirValueId var_ptr = mir_build_alloca(&ctx->builder, elem_ty);
    bool managed = mir_lower_type_is_arc_class(ctx, f->var_type, f->var_class_name);
    mir_build_store(&ctx->builder, idx_ptr, mir_build_const_int(&ctx->builder, 0, i64_ty));

    MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "foreach.cond");
    MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "foreach.body");
    MirBlock* incr_bb = mir_function_add_block(ctx->builder.func, "foreach.incr");
    MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "foreach.exit");
    MirLoop loop;
    enter_loop(ctx, &loop, exit_bb, incr_bb);
    mir_build_br(&ctx->builder, cond_bb);

    mir_builder_set_block(&ctx->builder, cond_bb);
    MirValueId idx = mir_build_load(&ctx->builder, idx_ptr, i64_ty);
    mir_build_condbr(&ctx->builder, mir_build_cmp_lt(&ctx->builder, idx, src.length),
                     body_bb, exit_bb);

    mir_builder_set_block(&ctx->builder, body_bb);
    ctx->arc_scope_depth++; /* scope of the loop variable */
    MirValueId elem = mir_build_load(&ctx->builder,
        mir_build_get_elem_ptr(&ctx->builder, src.data, idx), elem_ty);
    if (managed) mir_build_arc_retain(&ctx->builder, elem);
    mir_build_store(&ctx->builder, var_ptr, elem);
    mir_lower_var_set(ctx, f->var_name, var_ptr, elem_ty);
    if (managed) mir_lower_own_slot(ctx, var_ptr);
    mir_lower_stmt(ctx, f->body);
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_lower_emit_arc_releases_from(ctx, ctx->arc_scope_depth);
        mir_build_br(&ctx->builder, incr_bb);
    }
    mir_lower_arc_scope_pop_to(ctx, outer_depth + 1);

    if (mir_lower_continue_in(ctx, incr_bb)) {
        idx = mir_build_load(&ctx->builder, idx_ptr, i64_ty);
        mir_build_store(&ctx->builder, idx_ptr, mir_build_add(&ctx->builder, idx, one));
        mir_build_br(&ctx->builder, cond_bb);
    }

    ctx->loop = loop.outer;
    mir_builder_set_block(&ctx->builder, exit_bb);
    mir_lower_emit_arc_releases_from(ctx, outer_depth + 1);
    mir_lower_arc_scope_pop_to(ctx, outer_depth);
    ctx->var_map_count = outer_vars;
}

void mir_lower_for_in(MirLowerCtx* ctx, Stmt* stmt) {
    ForInStmt* f = &stmt->as.for_in_stmt;
    if (!f->iterable) return;

    bool is_range = f->iterable->type == EXPR_BINARY &&
        (f->iterable->as.binary.operator == TOKEN_RANGE ||
         f->iterable->as.binary.operator == TOKEN_RANGE_INCLUSIVE);

    if (!is_range) {
        lower_for_in_array(ctx, f);
        return;
    }

    BinaryExpr* range = &f->iterable->as.binary;
    MirType* int_type = mir_type_i64(ctx->module);
    MirType* var_type = mir_lower_type(ctx, f->var_type);
    int outer_vars = ctx->var_map_count;
    /* The counter is 64 bits wide so that an inclusive range can end at the
     * largest value of the loop variable's type. */
    MirValueId counter_ptr = mir_build_alloca(&ctx->builder, int_type);
    MirValueId var_ptr = mir_build_alloca(&ctx->builder, var_type);
    MirValueId end_ptr = mir_build_alloca(&ctx->builder, int_type);
    mir_build_store(&ctx->builder, counter_ptr,
        mir_lower_coerce(ctx, mir_lower_expr(ctx, range->left), int_type));
    mir_build_store(&ctx->builder, end_ptr,
        mir_lower_coerce(ctx, mir_lower_expr(ctx, range->right), int_type));

    MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "range.cond");
    MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "range.body");
    MirBlock* incr_bb = mir_function_add_block(ctx->builder.func, "range.incr");
    MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "range.exit");

    MirLoop loop;
    enter_loop(ctx, &loop, exit_bb, incr_bb);
    mir_build_br(&ctx->builder, cond_bb);

    mir_builder_set_block(&ctx->builder, cond_bb);
    MirValueId current = mir_build_load(&ctx->builder, counter_ptr, int_type);
    MirValueId end = mir_build_load(&ctx->builder, end_ptr, int_type);
    MirValueId cond = range->operator == TOKEN_RANGE_INCLUSIVE
        ? mir_build_cmp_le(&ctx->builder, current, end)
        : mir_build_cmp_lt(&ctx->builder, current, end);
    mir_build_condbr(&ctx->builder, cond, body_bb, exit_bb);

    mir_builder_set_block(&ctx->builder, body_bb);
    mir_build_store(&ctx->builder, var_ptr, mir_lower_coerce(ctx, current, var_type));
    mir_lower_var_set(ctx, f->var_name, var_ptr, var_type);
    mir_lower_stmt(ctx, f->body);
    ctx->var_map_count = outer_vars;
    if (!mir_block_is_terminated(ctx->builder.current_block))
        mir_build_br(&ctx->builder, incr_bb);

    if (mir_lower_continue_in(ctx, incr_bb)) {
        current = mir_build_load(&ctx->builder, counter_ptr, int_type);
        MirValueId one = mir_build_const_int(&ctx->builder, 1, int_type);
        mir_build_store(&ctx->builder, counter_ptr,
                        mir_build_add(&ctx->builder, current, one));
        mir_build_br(&ctx->builder, cond_bb);
    }

    ctx->loop = loop.outer;
    mir_builder_set_block(&ctx->builder, exit_bb);
}

void mir_lower_match(MirLowerCtx* ctx, Stmt* stmt) {
    MatchStmt* m = &stmt->as.match_stmt;
    MirValueId subject = mir_lower_expr(ctx, m->subject);
    MirBlock* merge_bb = mir_function_add_block(ctx->builder.func, "match.merge");

    /* Lower each arm as a conditional chain */
    MirBlock* next_test = NULL;
    for (int i = 0; i < m->arm_count; i++) {
        MatchArm* arm = &m->arms[i];
        MirBlock* arm_bb = mir_function_add_block(ctx->builder.func, "match.arm");
        /* A wildcard takes what is left. So does the last arm of a match that
         * covers every value. */
        bool takes_rest = !arm->pattern || (m->is_exhaustive && i + 1 == m->arm_count);

        next_test = NULL;
        if (takes_rest) {
            mir_build_br(&ctx->builder, arm_bb);
        } else {
            next_test = (i + 1 < m->arm_count)
                        ? mir_function_add_block(ctx->builder.func, "match.test")
                        : merge_bb;
            if (arm->pattern->type == EXPR_BINARY &&
                (arm->pattern->as.binary.operator == TOKEN_RANGE ||
                 arm->pattern->as.binary.operator == TOKEN_RANGE_INCLUSIVE)) {
                BinaryExpr* range = &arm->pattern->as.binary;
                MirValueId value = subject;
                MirValueId lower = mir_lower_expr(ctx, range->left);
                mir_lower_common_type(ctx, &value, &lower);
                MirValueId above_lower = mir_build_cmp_ge(&ctx->builder, value, lower);
                MirBlock* upper_test = mir_function_add_block(
                    ctx->builder.func, "match.range.upper");
                mir_build_condbr(&ctx->builder, above_lower, upper_test, next_test);
                mir_builder_set_block(&ctx->builder, upper_test);
                MirValueId upper = mir_lower_expr(ctx, range->right);
                value = subject;
                mir_lower_common_type(ctx, &value, &upper);
                MirValueId below_upper = range->operator == TOKEN_RANGE_INCLUSIVE
                    ? mir_build_cmp_le(&ctx->builder, value, upper)
                    : mir_build_cmp_lt(&ctx->builder, value, upper);
                mir_build_condbr(&ctx->builder, below_upper, arm_bb, next_test);
            } else {
                MirValueId pat_val = mir_lower_expr(ctx, arm->pattern);
                MirValueId value = subject;
                mir_lower_common_type(ctx, &value, &pat_val);
                MirValueId cond = mir_build_cmp_eq(&ctx->builder, value, pat_val);
                mir_build_condbr(&ctx->builder, cond, arm_bb, next_test);
            }
        }

        mir_builder_set_block(&ctx->builder, arm_bb);
        if (arm->body) mir_lower_stmt(ctx, arm->body);
        if (!mir_block_is_terminated(ctx->builder.current_block)) {
            mir_build_br(&ctx->builder, merge_bb);
        }

        if (takes_rest) break;
        if (next_test != merge_bb) mir_builder_set_block(&ctx->builder, next_test);
    }

    (void)mir_lower_continue_in(ctx, merge_bb);
}
