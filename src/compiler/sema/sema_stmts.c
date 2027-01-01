/* Statements. */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"
#include "compiler/sema/sema_closures.h"

static Symbol* slice_backing_sym(SemanticAnalyzer* analyzer, Expr* expr) {
    while (expr) {
        if (expr->type == EXPR_VARIABLE && expr->as.variable.name) {
            Symbol* target = (Symbol*)ownership_borrow_target_sym(&analyzer->memory->ownership,
                                                                  expr->as.variable.name);
            if (target) return target;
            if (expr->data_type == TYPE_SLICE) return NULL;
            return lookup_symbol(analyzer->symbols, expr->as.variable.name);
        }
        if (expr->type == EXPR_INDEX && expr->as.index.array) {
            expr = expr->as.index.array;
            continue;
        }
        break;
    }
    return NULL;
}

static const char* slice_backing_var_name(SemanticAnalyzer* analyzer, Expr* expr) {
    while (expr) {
        if (expr->type == EXPR_VARIABLE && expr->as.variable.name) {
            const char* target = ownership_borrow_target(&analyzer->memory->ownership,
                                                         expr->as.variable.name);
            return target ? target : (expr->data_type == TYPE_SLICE ? NULL : expr->as.variable.name);
        }
        if (expr->type == EXPR_INDEX && expr->as.index.array) {
            expr = expr->as.index.array;
            continue;
        }
        break;
    }
    return NULL;
}

static void analyze_declaration_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    DeclarationStmt* decl = &stmt->as.declaration;

    bool unsupported_type = sema_reject_unsupported_integer_type(decl->type, stmt->line, stmt->column);
    unsupported_type |= sema_reject_unsupported_type_info(decl->type_info, stmt->line, stmt->column);

    if (!decl->name) {
        report_semantic_error(stmt->line, stmt->column,
            "Invalid variable declaration");
        return;
    }
    if (decl->type == TYPE_CLASS)
        unsupported_type |= !sema_check_type_name(analyzer, decl->class_name,
                                                  stmt->line, stmt->column);
    if (unsupported_type) return;

    /* Immutable local bindings must be initialized at their declaration.
     * Besides preventing reads of indeterminate storage, this keeps `let`
     * semantics aligned with the language's Swift/Rust-inspired surface.
     * Mutable bindings remain allowed without an initializer so the existing
     * definite-initialization tracking can validate their later use. */
    if (!decl->initializer && !decl->is_mutable && !decl->is_const) {
        report_semantic_error(stmt->line, stmt->column,
            "Immutable binding requires an initializer");
    }

    // Analyze initializer first
    if (decl->initializer) {
        sema_analyze_expr(analyzer, decl->initializer);

        if (decl->type == TYPE_STATIC_ARRAY)
            sema_coerce_static_array_literal(decl->type_info, decl->initializer);

        /* A capturing lambda with mutable captures may be bound to a let/mut:
         * mutated captures are bound by reference in codegen so writes inside
         * the lambda reach the original variable. UNCHECKED SAFETY (v1): the
         * borrow checker does not verify that the captured variables outlive
         * the binding or that no conflicting aliases exist. Returning such a
         * closure from a function is still rejected (analyze_return_stmt). */

        if (decl->type != TYPE_ERROR) {
            TypeInfo* declared = decl->type_info ? clone_type_info(decl->type_info)
                : decl->class_name ? create_named_type(decl->type, decl->class_name)
                                   : create_type_info(decl->type);
            sema_check_value_type(analyzer, decl->initializer, declared);
            free_type_info(declared);
        }

        // Type inference: if type is TYPE_ERROR (from := syntax), infer from initializer
        if (decl->type == TYPE_ERROR && decl->initializer->data_type != TYPE_ERROR) {
            decl->type = decl->initializer->data_type;
            // Also copy class name for class types
            if (decl->type == TYPE_CLASS && decl->initializer->class_name) {
                decl->class_name = strdup(decl->initializer->class_name);
            }
        }

        if (decl->initializer->type_info &&
            decl->type == decl->initializer->data_type) {
            if (decl->type_info) {
                free_type_info(decl->type_info);
            }
            decl->type_info = clone_type_info(decl->initializer->type_info);
        }

        if (decl->initializer->data_type != TYPE_ERROR &&
            decl->type != TYPE_ERROR &&
            !types_compatible(decl->initializer->data_type, decl->type) &&
            !(decl->initializer->data_type == TYPE_ARRAY && is_array_type(decl->type_info))) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Type mismatch in variable initialization (expected %s, got %s)",
                     datatype_to_string(decl->type),
                     datatype_to_string(decl->initializer->data_type));
            report_type_error(stmt->line, stmt->column, msg);
        }
    }

    // Error if using := without initializer
    if (decl->type == TYPE_ERROR && !decl->initializer) {
        report_semantic_error(stmt->line, stmt->column,
            "Type inference (:=) requires an initializer expression");
        return;
    }

    // Add to symbol table
    if (!add_symbol(analyzer->symbols, decl->name, SYMBOL_VARIABLE,
                    decl->type, analyzer->scope_depth)) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Variable '%s' already declared in this scope", decl->name);
        report_semantic_error(stmt->line, stmt->column, msg);
        return;
    }

    {
        Symbol* created = lookup_symbol(analyzer->symbols, decl->name);
        if (created && !decl->initializer)
            sema_declare_array_element(created, decl->class_name, decl->type_info);
        if (created && decl->type == TYPE_STATIC_ARRAY && decl->type_info) {
            int n = decl->type_info->static_size;
            created->array_type_info = decl->type_info;
            created->array_len = 0;
            if (n > 0 && n <= STATIC_ARRAY_TRACK_MAX) {
                if (n > 64) {
                    int bytes = (n - 64 + 7) / 8;
                    created->elem_extra = (uint8_t*)calloc((size_t)bytes, 1);
                    if (!created->elem_extra) n = 0;
                }
                created->array_len = n;
                if (decl->initializer && n > 0)
                    sema_static_array_fill_elems(created);
            }
        }
    }

    // Mark as initialized if there's an initializer expression. Even when the
    // initializer has a type error, the binding was written and must not be
    // reported as uninitialized (type errors are reported separately).
    if (decl->initializer) {
        Symbol* symbol = lookup_symbol(analyzer->symbols, decl->name);
        if (symbol) {
            symbol->is_initialized = true;
            symbol->is_mutable = decl->is_mutable;
            symbol->is_const = decl->is_const;

            if (decl->initializer->data_type != TYPE_ERROR) {
            /* Propagate the heap-array / slice element type. */
            sema_bind_array_element(analyzer, symbol, decl->initializer);

            /* Bind loan holder → place so scope exit releases the loan. */
            if (decl->initializer->type == EXPR_UNARY &&
                decl->initializer->as.unary.operator == TOKEN_BITAND &&
                decl->initializer->as.unary.operand &&
                decl->initializer->as.unary.operand->type == EXPR_VARIABLE &&
                decl->initializer->as.unary.operand->as.variable.name) {
                ownership_bind_loan(&analyzer->memory->ownership, decl->name,
                    decl->initializer->as.unary.operand->as.variable.name,
                    decl->initializer->as.unary.is_mut);
            } else if (decl->initializer->data_type == TYPE_SLICE) {
                Symbol* owner_sym = slice_backing_sym(analyzer, decl->initializer);
                const char* owner = owner_sym && owner_sym->name
                    ? owner_sym->name
                    : slice_backing_var_name(analyzer, decl->initializer);
                if (owner_sym) {
                    if (add_borrow_sym(&analyzer->memory->ownership, owner_sym, stmt->line)) {
                        ownership_bind_loan_sym(&analyzer->memory->ownership, decl->name,
                                                owner, owner_sym, false);
                    }
                } else if (owner) {
                    if (add_borrow(&analyzer->memory->ownership, owner, stmt->line)) {
                        ownership_bind_loan(&analyzer->memory->ownership, decl->name, owner, false);
                    }
                }
            }

            if (decl->type == TYPE_FUNC &&
                ((decl->initializer && decl->initializer->type_info) || decl->type_info)) {
                TypeInfo* fn_info = decl->type_info ? decl->type_info : decl->initializer->type_info;
                sema_apply_fn_signature_to_symbol(symbol, fn_info);

                sema_bind_function_value(analyzer, symbol, decl->initializer);
            }

            /* ── Linear Type System: register String / StringView ────────
             * This is the single point at which the AST→MIR boundary
             * captures the parent ↔ view relationship.  We register:
             *   - every owning String binding with the drop planner so the
             *     surviving-view check has something to anchor against;
             *   - every StringView binding with both the ownership checker
             *     (linear-consume tracking) and the drop planner (parent
             *     dependency edge).                                         */
            if (linear_view_decl_is_string(decl)) {
                drop_planner_register(&analyzer->memory->drops, decl->name,
                                       /*stack_offset*/ 0, DROP_DTOR,
                                       /*dtor_name*/ "string_release",
                                       /*is_param*/ false);
            } else if (linear_view_decl_is_view(decl)) {
                const char* parent =
                    linear_view_infer_parent(analyzer, decl->initializer);
                register_linear_view(&analyzer->memory->ownership, decl->name,
                                     parent, stmt->line);
                drop_planner_register_linear_view(&analyzer->memory->drops, decl->name,
                                                  parent, stmt->line);
                /* Also copy into the function-level log so escape promotion
                 * can still see this view after the declaring scope exits
                 * and the Symbol (with its ownership_data) is freed. */
                linear_view_log_add(&analyzer->memory->views, decl->name,
                                    parent, stmt->line);
            }

            // If this is a class type, set class_info from various sources
            if (decl->type == TYPE_CLASS) {
                ClassSymbol* class_sym = NULL;

                // Try to get class from declaration type annotation
                if (decl->class_name) {
                    class_sym = lookup_class(analyzer->symbols, decl->class_name);
                }
                // Or from initializer expression class_name
                else if (decl->initializer->class_name) {
                    class_sym = lookup_class(analyzer->symbols, decl->initializer->class_name);
                }
                // Or if initializer is a New expression
                else if (decl->initializer->type == EXPR_NEW) {
                    NewExpr* new_expr = &decl->initializer->as.new_expr;
                    class_sym = lookup_class(analyzer->symbols, new_expr->class_name);
                }

                if (class_sym) {
                    symbol->class_info = class_sym;
                }
            }
            } /* end type-ok wiring */
        }
    } else {
        Symbol* symbol = lookup_symbol(analyzer->symbols, decl->name);
        if (symbol) {
            symbol->is_mutable = decl->is_mutable;
            symbol->is_const = decl->is_const;
            if (decl->type == TYPE_CLASS && decl->class_name) {
                ClassSymbol* class_sym = lookup_class(analyzer->symbols, decl->class_name);
                if (class_sym) symbol->class_info = class_sym;
            }
        }
    }
}

static void analyze_assignment_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    AssignmentStmt* assign = &stmt->as.assignment;

    if (!assign->target) {
        sema_analyze_match_value(analyzer, stmt);
        return;
    }

    if (!assign->value) {
        report_semantic_error(stmt->line, stmt->column,
            "Missing assignment value");
        return;
    }

    sema_record_reassigned_captures(analyzer, assign->target);

    // Analyze the target expression (l-value) — skip definite-init reads.
    analyzer->in_lvalue = true;
    sema_analyze_expr(analyzer, assign->target);
    analyzer->in_lvalue = false;

    // Analyze the value expression (r-value)
    sema_analyze_expr(analyzer, assign->value);
    sema_check_assigned_type(analyzer, assign->target, assign->value);

    if (assign->target->type != EXPR_VARIABLE &&
        !sema_check_closure_stays(analyzer, assign->value, "Storing a capturing closure"))
        return;

    if (assign->value->data_type == TYPE_SLICE &&
        assign->target->type == EXPR_MEMBER_ACCESS) {
        report_semantic_error(stmt->line, stmt->column,
                              "Cannot store borrowed slice into class field");
        return;
    }
    /* The array may be a local one; the variable outlives the function. */
    if (assign->value->data_type == TYPE_SLICE && analyzer->in_function &&
        assign->target->type == EXPR_VARIABLE) {
        const Symbol* target = lookup_symbol(analyzer->symbols,
                                             assign->target->as.variable.name);
        if (target && target->scope_depth == 0) {
            report_semantic_error(stmt->line, stmt->column,
                                  "Cannot store borrowed slice in a module variable");
            return;
        }
    }

    if (assign->target->type == EXPR_MEMBER_ACCESS &&
        assign->target->as.member.object &&
        assign->target->as.member.object->type == EXPR_VARIABLE &&
        assign->target->as.member.object->as.variable.name) {
        Symbol* recv = lookup_symbol(analyzer->symbols,
                                     assign->target->as.member.object->as.variable.name);
        if (recv && recv->kind == SYMBOL_PARAMETER &&
            recv->param_ownership == OWNERSHIP_BORROW) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Cannot mutate field through immutable borrow '%s'",
                     assign->target->as.member.object->as.variable.name);
            report_semantic_error(stmt->line, stmt->column, msg);
            return;
        }
    }

    if ((assign->target->type == EXPR_MEMBER_ACCESS ||
         assign->target->type == EXPR_STATIC_ACCESS) &&
        assign->value->type == EXPR_VARIABLE &&
        assign->value->as.variable.name) {
        Symbol* vs = lookup_symbol(analyzer->symbols, assign->value->as.variable.name);
        if (vs && vs->kind == SYMBOL_PARAMETER &&
            vs->param_ownership != OWNERSHIP_OWNED &&
            (vs->type == TYPE_CLASS || vs->type == TYPE_STRING ||
             vs->type == TYPE_STRBUF)) {
            report_semantic_error(stmt->line, stmt->column,
                                  "Cannot store borrowed reference into class field");
            return;
        }
    }

    // Type checking
    if (assign->target->data_type != TYPE_ERROR &&
        assign->value->data_type != TYPE_ERROR &&
        !types_compatible(assign->value->data_type, assign->target->data_type)) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Type mismatch in assignment (expected %s, got %s)",
                 datatype_to_string(assign->target->data_type),
                 datatype_to_string(assign->value->data_type));
        report_type_error(stmt->line, stmt->column, msg);
    }

    /* An element write initializes the local array object. */
    if (assign->target->type == EXPR_INDEX &&
        assign->target->as.index.array &&
        assign->target->as.index.array->type == EXPR_VARIABLE &&
        assign->target->as.index.array->as.variable.name) {
        Symbol* symbol = lookup_symbol(analyzer->symbols,
                                       assign->target->as.index.array->as.variable.name);
        if (symbol && symbol->kind == SYMBOL_VARIABLE) {
            if (!symbol->is_mutable) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Cannot assign to immutable binding '%s'",
                         assign->target->as.index.array->as.variable.name);
                report_semantic_error(stmt->line, stmt->column, msg);
            } else if (symbol->type == TYPE_STATIC_ARRAY) {
                /* One element store does not initialize the other elements.
                 * A dynamic index does not initialize any constant element. */
                int n = sema_static_array_track_len(symbol);
                int64_t k = 0;
                if (n > 0 && sema_literal_index(assign->target->as.index.index, &k) &&
                    k >= 0 && k < n)
                    sema_static_array_mark_elem(symbol, (int)k);
                if (sema_static_array_elems_complete(symbol))
                    symbol->is_initialized = true;
            } else {
                symbol->is_initialized = true;
            }
        }
    }

    // Mark variable as initialized if the target is a simple variable
    if (assign->target->type == EXPR_VARIABLE) {
        Symbol* symbol = lookup_symbol(analyzer->symbols, assign->target->as.variable.name);
        if (symbol) {
            if (symbol->is_const) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Cannot assign to constant '%s'",
                         assign->target->as.variable.name);
                report_semantic_error(stmt->line, stmt->column, msg);
                return;
            }
            if (symbol->kind == SYMBOL_PARAMETER &&
                symbol->param_ownership != OWNERSHIP_OWNED) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Cannot reassign borrowed parameter '%s'",
                         assign->target->as.variable.name);
                report_semantic_error(stmt->line, stmt->column, msg);
                return;
            }
            if (!symbol->is_mutable) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Cannot assign to immutable binding '%s'",
                         assign->target->as.variable.name);
                report_semantic_error(stmt->line, stmt->column, msg);
                return;
            }
            if (ownership_is_borrowed(&analyzer->memory->ownership, assign->target->as.variable.name)) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Cannot assign to '%s' while borrowed",
                         assign->target->as.variable.name);
                report_semantic_error(stmt->line, stmt->column, msg);
                return;
            }
            symbol->is_initialized = true;
            /* Reinitialization restores ownership after a prior move. */
            mark_unmoved(&analyzer->memory->ownership, assign->target->as.variable.name);

            if (symbol->type == TYPE_SLICE) {
                ownership_unbind_loan(&analyzer->memory->ownership, assign->target->as.variable.name);
                if (assign->value && assign->value->data_type == TYPE_SLICE) {
                    Symbol* owner_sym = slice_backing_sym(analyzer, assign->value);
                    const char* owner = owner_sym && owner_sym->name
                        ? owner_sym->name
                        : slice_backing_var_name(analyzer, assign->value);
                    if (owner_sym) {
                        if (add_borrow_sym(&analyzer->memory->ownership, owner_sym, stmt->line)) {
                            ownership_bind_loan_sym(&analyzer->memory->ownership,
                                                    assign->target->as.variable.name,
                                                    owner, owner_sym, false);
                        }
                    } else if (owner) {
                        if (add_borrow(&analyzer->memory->ownership, owner, stmt->line)) {
                            ownership_bind_loan(&analyzer->memory->ownership,
                                                assign->target->as.variable.name,
                                                owner, false);
                        }
                    }
                }
            }

            if (!symbol->has_heap_array_elem_type)
                sema_bind_array_element(analyzer, symbol, assign->value);

            if (symbol->type == TYPE_FUNC) {
                if (!sema_check_closure_assignment(analyzer, symbol, assign->value)) return;
                sema_bind_function_value(analyzer, symbol, assign->value);
            }
        }
    }

    if (!analyzer->memory->lambda_scope) sema_field_written(analyzer, assign->target);
    sema_validate_assignment_target_mutability(analyzer, stmt);
}

static void analyze_print_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    PrintStmt* print = &stmt->as.print;

    if (!print->expression) {
        report_semantic_error(stmt->line, stmt->column,
            "Print statement requires an expression");
        return;
    }

    sema_analyze_expr(analyzer, print->expression);
    if (print->expression->data_type == TYPE_STRBUF)
        report_type_error(stmt->line, stmt->column,
            "Cannot print a strbuf directly (use to_string())");
    else if (!sema_is_printable(analyzer, print->expression)) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Cannot print a value of type %s",
                 datatype_to_string(print->expression->data_type));
        report_type_error(stmt->line, stmt->column, msg);
    }
}

static void free_loop_exits(SemaLoop* loop) {
    own_state_free(&loop->breaks);
    own_state_free(&loop->continues);
}

/* One round from the state at the head of the loop. Leaves the state in which
 * the next round would start, and stores the one in which the loop ends. */
static void analyze_round(SemanticAnalyzer* analyzer, SemaLoop* loop, Expr* condition,
                          const char* condition_error, const char* fresh, Stmt* body, Stmt* step,
                          OwnStateSnapshot* exit) {
    OwnershipChecker* checker = &analyzer->memory->ownership;
    InitFlagSnap entry_init;
    const OwnStateSnapshot nothing = { 0 };
    const bool endless = condition && condition->type == EXPR_LITERAL &&
                         condition->as.literal.type == TYPE_BOOL &&
                         condition->as.literal.value.bool_value;

    if (condition) {
        sema_analyze_expr(analyzer, condition);
        if (condition->data_type != TYPE_ERROR && condition->data_type != TYPE_BOOL)
            report_type_error(condition->line, condition->column, condition_error);
    }
    *exit = nothing;
    if (!endless) own_state_snapshot(checker, exit);

    /* The body may not run at all, so nothing it assigns is definite. */
    sema_init_flags_capture(analyzer->symbols, &entry_init);
    if (fresh) mark_unmoved(checker, fresh);
    loop->break_count = loop->continue_count = 0;
    analyzer->memory->loop = loop;
    analyzer->loop_depth++;
    sema_analyze_stmt(analyzer, body);
    analyzer->loop_depth--;
    analyzer->memory->loop = loop->outer;
    sema_init_flags_restore(&entry_init);

    if (sema_branch_diverges(body)) own_state_restore(checker, &nothing);
    own_state_merge_union(&checker->move_state, &loop->continues);
    if (step) sema_analyze_stmt(analyzer, step);
    own_state_merge_union(exit, &loop->breaks);
    sema_init_flags_restore(&entry_init);
    sema_init_flags_free(&entry_init);
    free_loop_exits(loop);
}

/* `fresh` is a variable that gets a new value in every round.
 *
 * Whether a variable is moved at the end of a round depends on its own state
 * at the start only, so one silent round finds every move that reaches the
 * next round, and the second one sees all states that can occur. */
static void analyze_loop(SemanticAnalyzer* analyzer, Expr* condition, const char* condition_error,
                         const char* fresh, Stmt* body, Stmt* step) {
    OwnershipChecker* checker = &analyzer->memory->ownership;
    const bool silent = checker->suppress_diagnostics;
    SemaLoop loop = { 0 };
    OwnStateSnapshot exit;
    bool settled = !sema_expr_has_move(condition) && !sema_stmt_has_move(body) &&
                   !sema_stmt_has_move(step);

    loop.scope_depth = analyzer->scope_depth;
    loop.outer = analyzer->memory->loop;
    if (!settled) {
        OwnStateSnapshot entry;
        own_state_snapshot(checker, &entry);
        checker->suppress_diagnostics = true;
        analyze_round(analyzer, &loop, condition, condition_error, fresh, body, step, &exit);
        checker->suppress_diagnostics = silent;
        own_state_merge_union(&checker->move_state, &entry);
        /* Nothing new reaches the head: keeps nested silent rounds linear. */
        settled = silent && own_state_equal(&checker->move_state, &entry);
        own_state_free(&entry);
        if (settled) {
            own_state_restore(checker, &exit);
            own_state_free(&exit);
            return;
        }
        own_state_free(&exit);
    }
    analyze_round(analyzer, &loop, condition, condition_error, fresh, body, step, &exit);
    own_state_restore(checker, &exit);
    own_state_free(&exit);
}

static void analyze_if_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    IfStmt* if_stmt = &stmt->as.if_stmt;

    if (!if_stmt->condition) {
        report_semantic_error(stmt->line, stmt->column,
            "Missing if condition");
        return;
    }

    sema_analyze_expr(analyzer, if_stmt->condition);

    if (if_stmt->condition->data_type != TYPE_ERROR &&
        if_stmt->condition->data_type != TYPE_BOOL) {
        report_type_error(if_stmt->condition->line, if_stmt->condition->column,
            "If condition must be boolean");
    }

    /* Path-sensitive move + init analysis: analyse each branch from a common
     * pre-branch snapshot, then merge so a move/init on one path does not
     * incorrectly apply to the other. */
    OwnStateSnapshot pre;
    own_state_snapshot(&analyzer->memory->ownership, &pre);
    InitFlagSnap init_pre;
    sema_init_flags_capture(analyzer->symbols, &init_pre);

    OwnStateSnapshot then_s;
    if (if_stmt->then_branch) {
        sema_analyze_stmt(analyzer, if_stmt->then_branch);
    }
    own_state_snapshot(&analyzer->memory->ownership, &then_s);
    InitFlagSnap init_then;
    sema_init_flags_capture(analyzer->symbols, &init_then);

    own_state_restore(&analyzer->memory->ownership, &pre);
    sema_init_flags_restore(&init_pre);
    OwnStateSnapshot else_s;
    if (if_stmt->else_branch) {
        sema_analyze_stmt(analyzer, if_stmt->else_branch);
    }
    own_state_snapshot(&analyzer->memory->ownership, &else_s);
    InitFlagSnap init_else;
    sema_init_flags_capture(analyzer->symbols, &init_else);

    bool then_div = sema_branch_diverges(if_stmt->then_branch);
    bool else_div = if_stmt->else_branch ? sema_branch_diverges(if_stmt->else_branch) : false;

    /* Move merge (union / possibly-moved). Diverging branches excluded. */
    if (then_div && else_div) {
        own_state_restore(&analyzer->memory->ownership, &pre);
        sema_init_flags_restore(&init_pre);
    } else if (then_div) {
        own_state_restore(&analyzer->memory->ownership, &else_s);
        sema_init_flags_restore(&init_else);
    } else if (else_div) {
        own_state_restore(&analyzer->memory->ownership, &then_s);
        sema_init_flags_restore(&init_then);
    } else {
        OwnStateSnapshot merged;
        own_state_copy(&merged, &then_s);
        if (if_stmt->else_branch) {
            own_state_merge_union(&merged, &else_s);
        } else {
            own_state_merge_union(&merged, &pre);
        }
        own_state_restore(&analyzer->memory->ownership, &merged);
        own_state_free(&merged);
        /* Init merge (intersection / definitely-initialized). */
        sema_init_flags_merge(&init_pre, &init_then, &init_else,
                              if_stmt->else_branch != NULL);
    }

    own_state_free(&pre);
    own_state_free(&then_s);
    own_state_free(&else_s);
    sema_init_flags_free(&init_pre);
    sema_init_flags_free(&init_then);
    sema_init_flags_free(&init_else);
}

static void analyze_for_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    ForStmt* for_stmt = &stmt->as.for_stmt;

    enter_scope(analyzer->symbols, &analyzer->scope_depth);

    if (!for_stmt->variable) {
        report_semantic_error(stmt->line, stmt->column,
            "For loop requires a variable");
        exit_scope(analyzer->symbols, &analyzer->scope_depth);
        return;
    }

    // Add loop variable
    if (!add_symbol(analyzer->symbols, for_stmt->variable, SYMBOL_VARIABLE,
                    for_stmt->var_type, analyzer->scope_depth)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Loop variable '%s' already declared", for_stmt->variable);
        report_semantic_error(stmt->line, stmt->column, msg);
    }

    // Analyze initializer
    if (for_stmt->initializer) {
        sema_analyze_expr(analyzer, for_stmt->initializer);
        if (for_stmt->initializer->data_type != TYPE_ERROR &&
            !types_compatible(for_stmt->initializer->data_type, for_stmt->var_type)) {
            report_type_error(stmt->line, stmt->column,
                "Loop initializer type mismatch");
        }
    }

    Symbol* loop_var = lookup_symbol(analyzer->symbols, for_stmt->variable);
    if (loop_var) {
        loop_var->is_initialized = true;
    }

    analyze_loop(analyzer, for_stmt->condition, "Loop condition must be boolean", NULL,
                 for_stmt->body, for_stmt->increment);

    validate_scope_end(&analyzer->memory->ownership, analyzer->scope_depth);
    exit_scope(analyzer->symbols, &analyzer->scope_depth);
}

static void analyze_while_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    WhileStmt* while_stmt = &stmt->as.while_stmt;

    if (!while_stmt->condition) {
        report_semantic_error(stmt->line, stmt->column,
            "Missing while condition");
        return;
    }

    analyze_loop(analyzer, while_stmt->condition, "While condition must be boolean", NULL,
                 while_stmt->body, NULL);
}

static void analyze_for_in_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    ForInStmt* fi = &stmt->as.for_in_stmt;

    if (!fi->iterable) {
        report_semantic_error(stmt->line, stmt->column, "for-in: missing iterable expression");
        return;
    }
    sema_analyze_expr(analyzer, fi->iterable);

    /* The loop variable has the element type; ranges and arrays of unknown
     * element type iterate over Int. */
    const TypeInfo* element = sema_array_element_info(analyzer, fi->iterable);
    DataType iter_ty = element ? element->base : sema_range_element_type(fi->iterable);
    fi->var_type = iter_ty;
    free(fi->var_class_name); /* a loop body can be analyzed more than once */
    fi->var_class_name = element && element->type_name ? strdup(element->type_name) : NULL;

    /* Declare loop variable in a new scope */
    enter_scope(analyzer->symbols, &analyzer->scope_depth);
    add_symbol(analyzer->symbols, fi->var_name, SYMBOL_VARIABLE, iter_ty, analyzer->scope_depth);
    {
        Symbol* loop_var = lookup_symbol(analyzer->symbols, fi->var_name);
        if (loop_var) {
            loop_var->is_initialized = true;
            sema_apply_element_to_symbol(analyzer, loop_var, element);
        }
    }

    analyze_loop(analyzer, NULL, NULL, fi->var_name, fi->body, NULL);

    validate_scope_end(&analyzer->memory->ownership, analyzer->scope_depth);
    exit_scope(analyzer->symbols, &analyzer->scope_depth);
}

static void analyze_return_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    ReturnStmt* ret = &stmt->as.return_stmt;

    if (!analyzer->in_function) {
        report_semantic_error(stmt->line, stmt->column,
            "Return statement outside function");
        return;
    }
    if (analyzer->in_finally) {
        report_semantic_error(stmt->line, stmt->column,
            "'return' cannot leave a finally block");
        return;
    }

    if (ret->value) sema_analyze_expr(analyzer, ret->value);
    sema_check_module_moves(analyzer, stmt->line, stmt->column);
    if (!analyzer->memory->lambda_scope)
        sema_require_constructed(analyzer, stmt->line, stmt->column, "when the constructor returns");

    if (ret->value) {

        if (analyzer->current_lambda_return_type && *analyzer->current_lambda_return_type == TYPE_ERROR) {
            *analyzer->current_lambda_return_type = ret->value->data_type;
            analyzer->current_function_return_type = ret->value->data_type;
        }

        if (!sema_check_closure_stays(analyzer, ret->value, "Returning a capturing closure"))
            return;

        /* ── Memory model safety: prevent returning references to local stack-allocated variables ── */
        if (ret->value->data_type == TYPE_SLICE) {
            const char* owner = slice_backing_var_name(analyzer, ret->value);
            if (owner) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Cannot return slice borrowing local variable '%s'", owner);
                report_semantic_error(stmt->line, stmt->column, msg);
            } else {
                report_semantic_error(stmt->line, stmt->column,
                                      "Cannot return borrowed slice");
            }
            return;
        }
        if (ret->value->type == EXPR_VARIABLE) {
            const char* var_name = ret->value->as.variable.name;
            Symbol* sym = lookup_symbol(analyzer->symbols, var_name);
            DataType ret_type = analyzer->current_function_return_type;
            if (sym && sym->kind == SYMBOL_PARAMETER &&
                sym->param_ownership != OWNERSHIP_OWNED &&
                (sym->type == TYPE_CLASS || sym->type == TYPE_STRING ||
                 sym->type == TYPE_STRBUF)) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Cannot return borrowed parameter '%s'", var_name);
                report_semantic_error(stmt->line, stmt->column, msg);
                return;
            }

            if (sym && (ret_type == TYPE_REF || ret_type == TYPE_PTR || ret_type == TYPE_RAWPTR)) {
                bool is_stack = false;
                if (sym->type == TYPE_STRUCT || type_is_primitive(sym->type)) {
                    is_stack = true;
                } else if (escape_can_stack_alloc(&analyzer->memory->escape, var_name)) {
                    is_stack = true;
                }

                if (is_stack) {
                     char msg[256];
                     snprintf(msg, sizeof(msg), "Cannot return reference to local stack-allocated variable '%s'", var_name);
                     report_semantic_error(stmt->line, stmt->column, msg);
                }
            }
        }

        if (ret->value->data_type != TYPE_ERROR &&
            !types_compatible(ret->value->data_type, analyzer->current_function_return_type)) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Return type mismatch (expected %s, got %s)",
                     datatype_to_string(analyzer->current_function_return_type),
                     datatype_to_string(ret->value->data_type));
            report_type_error(stmt->line, stmt->column, msg);
        }
        sema_check_value_type(analyzer, ret->value, analyzer->current_return_type_info);
    } else {
        if (analyzer->current_lambda_return_type && *analyzer->current_lambda_return_type == TYPE_ERROR) {
            *analyzer->current_lambda_return_type = TYPE_VOID;
            analyzer->current_function_return_type = TYPE_VOID;
        }
        if (analyzer->current_function_return_type != TYPE_VOID) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Function must return a value of type %s",
                     datatype_to_string(analyzer->current_function_return_type));
            report_type_error(stmt->line, stmt->column, msg);
        }
    }
}

void sema_analyze_block_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    BlockStmt* block = &stmt->as.block;
    bool is_alloc_scope = block->is_alloc_scope;

    enter_scope(analyzer->symbols, &analyzer->scope_depth);
    drop_planner_enter_scope(&analyzer->memory->drops);
    if (is_alloc_scope) {
        analyzer->alloc_scope_depth++;
    }

    for (int i = 0; i < block->stmt_count; i++) {
        if (block->statements[i]) {
            sema_analyze_stmt(analyzer, block->statements[i]);
        }
    }

    /* Validate ownership at scope exit and plan drops */
    validate_scope_end(&analyzer->memory->ownership, analyzer->scope_depth);
    if (is_alloc_scope) {
        analyzer->alloc_scope_depth--;
    }

    /* AST → MIR boundary: enforce the linear-view invariant before the
     * planner discards the entries of this scope.  Any owning String about
     * to be dropped that still has a live StringView in an outer scope is
     * reported here, with the diagnostic pinned at the closing brace. */
    drop_planner_check_string_drop_invariants(&analyzer->memory->drops, stmt->line);

    drop_planner_exit_scope(&analyzer->memory->drops);
    exit_scope(analyzer->symbols, &analyzer->scope_depth);
}

void sema_analyze_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    if (!stmt) return;

    switch (stmt->type) {
        case STMT_DECLARATION:
            analyze_declaration_stmt(analyzer, stmt);
            break;
        case STMT_ASSIGNMENT:
            analyze_assignment_stmt(analyzer, stmt);
            break;
        case STMT_PRINT:
            analyze_print_stmt(analyzer, stmt);
            break;
        case STMT_IF:
            analyze_if_stmt(analyzer, stmt);
            break;
        case STMT_FOR:
            analyze_for_stmt(analyzer, stmt);
            break;
        case STMT_WHILE:
            analyze_while_stmt(analyzer, stmt);
            break;
        case STMT_FUNCTION: {
            const bool outer = analyzer->in_template;
            analyzer->in_template |= stmt->as.function.type_param_count > 0;
            sema_analyze_function_stmt(analyzer, stmt);
            analyzer->in_template = outer;
            break;
        }
        case STMT_RETURN:
            analyze_return_stmt(analyzer, stmt);
            break;
        case STMT_EXPR:
            if (stmt->as.expr_stmt.expression) {
                sema_analyze_expr(analyzer, stmt->as.expr_stmt.expression);
            }
            break;
        case STMT_BLOCK:
            sema_analyze_block_stmt(analyzer, stmt);
            break;
        case STMT_INCLUDE:
            // Include statements are processed during module resolution
            break;
        case STMT_BREAK:
        case STMT_CONTINUE:
            // Validate we're in a loop context (fixes TODO)
            if (analyzer->loop_depth == 0) {
                const char* stmt_name = (stmt->type == STMT_BREAK) ? "break" : "continue";
                char msg[256];
                snprintf(msg, sizeof(msg), analyzer->in_finally
                         ? "'%s' cannot leave a finally block"
                         : "'%s' statement outside of loop", stmt_name);
                report_semantic_error(stmt->line, stmt->column, msg);
            }
            sema_leave_round(analyzer, stmt->type == STMT_BREAK);
            break;
        case STMT_CLASS: {
            const bool outer = analyzer->in_template;
            analyzer->in_template |= stmt->as.class_stmt.type_param_count > 0;
            sema_analyze_class_stmt(analyzer, stmt);
            analyzer->in_template = outer;
            break;
        }
        case STMT_EXTERN:
            sema_analyze_extern_stmt(analyzer, stmt);
            break;
        case STMT_ENUM:
            sema_analyze_enum_stmt(analyzer, stmt);
            break;
        case STMT_UNION:
            sema_analyze_union_stmt(analyzer, stmt);
            break;
        case STMT_FOR_IN:
            analyze_for_in_stmt(analyzer, stmt);
            break;
        case STMT_MATCH:
            sema_analyze_match_stmt(analyzer, stmt);
            break;
        case STMT_THROW:
            sema_analyze_throw_stmt(analyzer, stmt);
            break;
        case STMT_TRY:
            sema_analyze_try_stmt(analyzer, stmt);
            break;
        case STMT_TRAIT:
            sema_analyze_trait_stmt(analyzer, stmt);
            break;
        case STMT_CONST_DECL:
            // Const declarations use the same layout as regular declarations
            analyze_declaration_stmt(analyzer, stmt);
            break;
        case STMT_IMPL:
            /* The methods of the others are in their types; see sema_attach_impls. */
            if (stmt->as.impl_stmt.body)
                report_semantic_error(stmt->line, stmt->column,
                                      "'impl' is only allowed at the top level of a module");
            break;
    }
}
