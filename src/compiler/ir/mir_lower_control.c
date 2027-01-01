/* Lowering of branches, loops and matches. */
#include "mir_lower_internal.h"

#include <string.h>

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
    loop->temp_base = mir_lower_temp_mark(ctx);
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
        MirStaticArray fixed = mir_lower_static_array(ctx, iterable);
        src.length = mir_build_const_int(&ctx->builder, fixed.type->as.array.count, i64_ty);
        src.data = fixed.ptr;
        if (fixed.owner) own_iterated_array(ctx, fixed.owner, fixed.object);
    } else {
        MirValueId array = mir_lower_expr(ctx, iterable);
        own_iterated_array(ctx, iterable, array);
        src.length = mir_build_load(&ctx->builder,
            mir_build_checked(&ctx->builder,
                mir_build_get_field_ptr_typed(&ctx->builder, array, 1,
                                              mir_type_ptr(ctx->module, i64_ty))), i64_ty);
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

/* ── Match ───────────────────────────────────────────────────────────── */

static ClassSymbol* pattern_variant(MirLowerCtx* ctx, const Expr* pattern) {
    ClassSymbol* cls = pattern->type == EXPR_NEW
        ? lookup_class(ctx->symtable, pattern->as.new_expr.class_name) : NULL;
    return cls && cls->is_variant ? cls : NULL;
}

static MirValueId load_field(MirLowerCtx* ctx, MirValueId object, const FieldSymbol* field) {
    return mir_build_load(&ctx->builder, mir_lower_class_field(ctx, object, field, NULL),
                          mir_lower_named_type(ctx, field->type, field->class_name));
}

static MirValueId load_tag(MirLowerCtx* ctx, MirValueId object, ClassSymbol* type) {
    return mir_build_load(&ctx->builder,
        mir_build_checked(&ctx->builder,
            mir_lower_class_field(ctx, object, find_field(type, ENUM_TAG_FIELD), NULL)),
        mir_type_i64(ctx->module));
}

/* Goes on in a new block if `cond` holds, and to `fail` if not. */
static void require(MirLowerCtx* ctx, MirValueId cond, MirBlock* fail) {
    MirBlock* next = mir_function_add_block(ctx->builder.func, "match.test");
    mir_build_condbr(&ctx->builder, cond, next, fail);
    mir_builder_set_block(&ctx->builder, next);
}

static MirValueId equals(MirLowerCtx* ctx, MirValueId value, Expr* pattern) {
    MirValueId wanted = mir_lower_expr(ctx, pattern);
    if (pattern->data_type == TYPE_STRING) {
        MirType* text = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
        MirType* types[2] = { text, text };
        MirValueId args[2] = { value, wanted };
        MirValueId same = mir_lower_runtime_call(ctx, "casprix_native_str_eq",
                                                 mir_type_bool(ctx->module), types, 2, args);
        mir_lower_release_if_fresh(ctx, pattern, wanted);
        return same;
    }
    mir_lower_common_type(ctx, &value, &wanted);
    return mir_build_cmp_eq(&ctx->builder, value, wanted);
}

/* Continues where `value` matches, and goes to `fail` if it does not. `tag` is
 * the tag of an enum value if it has been read already. */
static void lower_test(MirLowerCtx* ctx, Expr* pattern, MirValueId value, MirValueId tag,
                       MirBlock* fail) {
    ClassSymbol* variant;
    if (!pattern || pattern->type == EXPR_VARIABLE) return; /* _ or a new name */
    variant = pattern_variant(ctx, pattern);
    if (variant) {
        if (tag == MIR_VALUE_NONE) tag = load_tag(ctx, value, variant->parent);
        require(ctx, mir_build_cmp_eq(&ctx->builder, tag,
                    mir_build_const_int(&ctx->builder, variant->variant_index,
                                        mir_type_i64(ctx->module))), fail);
        for (int i = 0; i < variant->field_count; i++) {
            Expr* part = pattern->as.new_expr.arguments[i];
            if (part->type != EXPR_VARIABLE)
                lower_test(ctx, part, load_field(ctx, value, &variant->fields[i]),
                           MIR_VALUE_NONE, fail);
        }
    } else if (pattern->type == EXPR_BINARY &&
               (pattern->as.binary.operator == TOKEN_RANGE ||
                pattern->as.binary.operator == TOKEN_RANGE_INCLUSIVE)) {
        const BinaryExpr* range = &pattern->as.binary;
        MirValueId from = value;
        MirValueId lower = mir_lower_expr(ctx, range->left);
        MirValueId upper;
        mir_lower_common_type(ctx, &from, &lower);
        require(ctx, mir_build_cmp_ge(&ctx->builder, from, lower), fail);
        upper = mir_lower_expr(ctx, range->right);
        mir_lower_common_type(ctx, &value, &upper);
        require(ctx, range->operator == TOKEN_RANGE_INCLUSIVE
                ? mir_build_cmp_le(&ctx->builder, value, upper)
                : mir_build_cmp_lt(&ctx->builder, value, upper), fail);
    } else {
        require(ctx, equals(ctx, value, pattern), fail);
    }
}

/* Gives the names in a pattern that matched their values. Each one is a
 * variable of the arm with a reference of its own. */
static void lower_bindings(MirLowerCtx* ctx, const Expr* pattern, MirValueId value) {
    ClassSymbol* variant = pattern ? pattern_variant(ctx, pattern) : NULL;
    if (!variant) return;
    for (int i = 0; i < variant->field_count; i++) {
        const FieldSymbol* field = &variant->fields[i];
        const Expr* part = pattern->as.new_expr.arguments[i];
        MirValueId slot;
        MirValueId content;
        MirType* type;
        bool managed;
        if (part->type == EXPR_NEW) {
            lower_bindings(ctx, part, load_field(ctx, value, field));
            continue;
        }
        if (part->type != EXPR_VARIABLE || strcmp(part->as.variable.name, "_") == 0) continue;
        type = mir_lower_named_type(ctx, field->type, field->class_name);
        managed = mir_lower_type_is_arc_class(ctx, field->type, field->class_name);
        content = load_field(ctx, value, field);
        if (managed) mir_build_arc_retain(&ctx->builder, content);
        slot = mir_build_alloca(&ctx->builder, type);
        mir_build_store(&ctx->builder, slot, content);
        mir_lower_var_set(ctx, part->as.variable.name, slot, type);
        if (managed) mir_lower_own_slot(ctx, slot);
        if (is_array_type(part->type_info))
            mir_lower_var_set_elem_type(ctx, slot, array_type_element(part->type_info)
                ? array_type_element(part->type_info)->base : TYPE_INT);
    }
}

static bool patterns_may_call(const MatchStmt* m) {
    for (int i = 0; i < m->arm_count; i++)
        if (m->arms[i].pattern && m->arms[i].pattern->type != EXPR_NEW &&
            mir_lower_expr_may_call(m->arms[i].pattern))
            return true;
    return false;
}

void mir_lower_match(MirLowerCtx* ctx, Stmt* stmt) {
    MatchStmt* m = &stmt->as.match_stmt;
    MirValueId subject = mir_lower_expr(ctx, m->subject);
    ClassSymbol* type = m->subject->data_type == TYPE_CLASS && m->subject->class_name
        ? lookup_class(ctx->symtable, m->subject->class_name) : NULL;
    MirValueId tag = type && type->has_payloads ? load_tag(ctx, subject, type) : MIR_VALUE_NONE;
    MirBlock* merge_bb = mir_function_add_block(ctx->builder.func, "match.merge");
    /* The subject is needed until an arm has been chosen. */
    bool held = patterns_may_call(m) ? mir_lower_hold(ctx, m->subject, subject)
        : mir_lower_type_is_arc_class(ctx, m->subject->data_type, m->subject->class_name) &&
          mir_lower_expr_transfers_fresh_arc(ctx, m->subject);

    for (int i = 0; i < m->arm_count; i++) {
        MatchArm* arm = &m->arms[i];
        /* A wildcard takes what is left. So does the last arm of a match that
         * covers every value; but memory can hold an enum that is none of its
         * variants, and then the payload is not what the arm expects. */
        bool takes_rest = !arm->pattern || (m->is_exhaustive && i + 1 == m->arm_count);
        bool verify = takes_rest && arm->pattern && type && type->enum_variants;
        MirBlock* next = takes_rest && !verify ? NULL
            : mir_function_add_block(ctx->builder.func, verify ? "match.invalid" : "match.next");
        int outer_depth = ctx->arc_scope_depth;
        int outer_vars = ctx->var_map_count;
        int mark = mir_lower_temp_mark(ctx);

        if (held) mir_lower_temp_push(ctx, subject);
        if (next && arm->pattern->type == EXPR_VARIABLE) /* binds only inside a variant */
            require(ctx, equals(ctx, subject, arm->pattern), next);
        else if (next)
            lower_test(ctx, arm->pattern, subject, tag, next);
        mir_lower_temp_pop_to(ctx, mark);

        ctx->arc_scope_depth++;
        lower_bindings(ctx, arm->pattern, subject);
        if (held) mir_build_arc_release(&ctx->builder, subject);
        if (arm->body) mir_lower_stmt(ctx, arm->body);
        if (!mir_block_is_terminated(ctx->builder.current_block)) {
            mir_lower_emit_arc_releases_from(ctx, outer_depth + 1);
            mir_build_br(&ctx->builder, merge_bb);
        }
        mir_lower_arc_scope_pop_to(ctx, outer_depth);
        ctx->var_map_count = outer_vars;

        if (verify) {
            mir_builder_set_block(&ctx->builder, next);
            mir_build_unreachable(&ctx->builder, MIR_TRAP_ENUM);
        }
        if (takes_rest) {
            (void)mir_lower_continue_in(ctx, merge_bb);
            return;
        }
        mir_builder_set_block(&ctx->builder, next);
    }
    if (held) mir_build_arc_release(&ctx->builder, subject);
    mir_build_br(&ctx->builder, merge_bb);
    mir_builder_set_block(&ctx->builder, merge_bb);
}

MirValueId mir_lower_match_value(MirLowerCtx* ctx, Expr* expr) {
    MirValueId outer_slot = ctx->match_slot;
    MirType* outer_type = ctx->match_type;
    MirType* type = mir_lower_named_type(ctx, expr->data_type, expr->class_name);
    MirValueId slot = mir_build_alloca(&ctx->builder, type);
    ctx->match_slot = slot;
    ctx->match_type = type;
    mir_lower_match(ctx, expr->as.match);
    ctx->match_slot = outer_slot;
    ctx->match_type = outer_type;
    return mir_build_load(&ctx->builder, slot, type);
}

void mir_lower_give_match_value(MirLowerCtx* ctx, Expr* value) {
    MirValueId slot = ctx->match_slot;
    MirType* type = ctx->match_type;
    MirValueId content = mir_lower_expr(ctx, value);
    if (mir_lower_type_is_arc_class(ctx, value->data_type, value->class_name) &&
        !mir_lower_expr_transfers_fresh_arc(ctx, value))
        mir_build_arc_retain(&ctx->builder, content);
    mir_build_store(&ctx->builder, slot, mir_lower_coerce(ctx, content, type));
}
