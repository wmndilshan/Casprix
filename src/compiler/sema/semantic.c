#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"
#include "compiler/sema/sema_classes.h"
#include "compiler/sema/sema_closures.h"
#include "compiler/middle/closure.h"

void init_semantic_analyzer(SemanticAnalyzer* analyzer) {
    analyzer->symbols = ALLOCATE(SymbolTable, 1);
    init_symbol_table(analyzer->symbols);
    analyzer->scope_depth = 0;
    analyzer->current_function_return_type = TYPE_VOID;
    analyzer->current_return_type_info = NULL;
    analyzer->current_lambda_return_type = NULL;
    analyzer->in_function = false;
    analyzer->in_async_function = false;
    analyzer->current_class = NULL;
    analyzer->current_method = NULL;
    analyzer->loop_depth = 0;  // Initialize loop depth tracking
    analyzer->alloc_scope_depth = 0;
    analyzer->module_aliases = NULL;
    analyzer->module_alias_count = 0;
    analyzer->in_lvalue = false;
    analyzer->in_index_base = false;
    analyzer->mir_backend = true;
    init_closure_analyzer();

    analyzer->memory = ALLOCATE(struct SemaMemory, 1);
    memset(analyzer->memory, 0, sizeof(*analyzer->memory));
    escape_analyzer_init(&analyzer->memory->escape);
    drop_planner_init(&analyzer->memory->drops);
    ownership_checker_init(&analyzer->memory->ownership, analyzer);
}

void free_semantic_analyzer(SemanticAnalyzer* analyzer) {
    if (analyzer->module_aliases) {
        for (int i = 0; i < analyzer->module_alias_count; i++) {
            free(analyzer->module_aliases[i]);
        }
        free(analyzer->module_aliases);
        analyzer->module_aliases = NULL;
        analyzer->module_alias_count = 0;
    }
    if (analyzer->symbols) {
        free_symbol_table(analyzer->symbols);
        free(analyzer->symbols);
        analyzer->symbols = NULL;
    }
    if (analyzer->memory) {
        ownership_checker_destroy(&analyzer->memory->ownership);
        linear_view_log_reset(&analyzer->memory->views);
        free(analyzer->memory);
        analyzer->memory = NULL;
    }
}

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

        // If this is a move expression, mark the source variable as moved
        if (is_move_expr(decl->initializer)) {
            mark_moved(&analyzer->memory->ownership, decl->initializer->as.variable.name, stmt->line);
        }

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
            !types_compatible(decl->initializer->data_type, decl->type)) {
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
        report_semantic_error(stmt->line, stmt->column,
            "Invalid assignment");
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
    if (assign->target->type == EXPR_VARIABLE &&
        assign->target->data_type == TYPE_STATIC_ARRAY) {
        Symbol* array = lookup_symbol(analyzer->symbols, assign->target->as.variable.name);
        sema_coerce_static_array_literal(array ? array->array_type_info : NULL, assign->value);
    }

    // If this is a move expression, mark the source variable as moved
    if (is_move_expr(assign->value)) {
        mark_moved(&analyzer->memory->ownership, assign->value->as.variable.name, stmt->line);
    }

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

    if (assign->target->type == EXPR_MEMBER_ACCESS &&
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

/* Analyse a loop body with a fixpoint so cross-iteration moves are caught.
 * The move-set lattice is monotone (a variable never becomes un-moved within
 * the analysis), so one priming pass captures every body-carried move into the
 * loop-head state; a second (final) pass from that widened head then reports a
 * cross-iteration reuse exactly once, alongside any genuine single-iteration
 * error. Loops whose body contains no `move` skip straight to a single
 * ordinary pass.
 *
 * The loop may execute zero times, so the exit state is union(entry, body). */
static void analyze_loop_body_fixpoint(SemanticAnalyzer* analyzer, Stmt* body) {
    if (!body) return;

    bool prev_suppress = analyzer->memory->ownership.suppress_diagnostics;

    if (!sema_stmt_has_move(body)) {
        sema_analyze_stmt(analyzer, body);
        return;
    }

    OwnStateSnapshot entry;
    own_state_snapshot(&analyzer->memory->ownership, &entry);

    /* Priming pass — silent; widen the loop head with body-carried moves. */
    analyzer->memory->ownership.suppress_diagnostics = true;
    sema_analyze_stmt(analyzer, body);
    analyzer->memory->ownership.suppress_diagnostics = prev_suppress;

    OwnStateSnapshot after_prime;
    own_state_snapshot(&analyzer->memory->ownership, &after_prime);

    OwnStateSnapshot head;
    own_state_copy(&head, &entry);
    own_state_merge_union(&head, &after_prime);
    own_state_free(&after_prime);

    /* Final pass — diagnostics enabled, from the widened head state. */
    own_state_restore(&analyzer->memory->ownership, &head);
    sema_analyze_stmt(analyzer, body);

    OwnStateSnapshot after_final;
    own_state_snapshot(&analyzer->memory->ownership, &after_final);

    /* Exit state: union(entry, post-body) — the body may not run at all. */
    OwnStateSnapshot exit_s;
    own_state_copy(&exit_s, &entry);
    own_state_merge_union(&exit_s, &after_final);
    own_state_restore(&analyzer->memory->ownership, &exit_s);

    own_state_free(&after_final);
    own_state_free(&exit_s);
    own_state_free(&head);
    own_state_free(&entry);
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
    
    // Analyze condition
    if (for_stmt->condition) {
        sema_analyze_expr(analyzer, for_stmt->condition);
        if (for_stmt->condition->data_type != TYPE_ERROR &&
            for_stmt->condition->data_type != TYPE_BOOL) {
            report_type_error(for_stmt->condition->line, for_stmt->condition->column,
                "Loop condition must be boolean");
        }
    }
    
    /* A for-loop may execute zero times. Writes that exist only in the
     * increment or body do not initialize storage after the loop. */
    InitFlagSnap loop_entry;
    sema_init_flags_capture(analyzer->symbols, &loop_entry);

    // Analyze increment
    if (for_stmt->increment) {
        sema_analyze_stmt(analyzer, for_stmt->increment);
    }
    
    // Enter loop - increment loop_depth for break/continue validation
    analyzer->loop_depth++;
    
    // Analyze body (fixpoint for cross-iteration move detection)
    if (for_stmt->body) {
        analyze_loop_body_fixpoint(analyzer, for_stmt->body);
    }

    // Exit loop
    analyzer->loop_depth--;
    sema_init_flags_restore(&loop_entry);
    sema_init_flags_free(&loop_entry);

    exit_scope(analyzer->symbols, &analyzer->scope_depth);
}

static void analyze_while_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    WhileStmt* while_stmt = &stmt->as.while_stmt;
    
    if (!while_stmt->condition) {
        report_semantic_error(stmt->line, stmt->column,
            "Missing while condition");
        return;
    }
    
    sema_analyze_expr(analyzer, while_stmt->condition);
    
    if (while_stmt->condition->data_type != TYPE_ERROR &&
        while_stmt->condition->data_type != TYPE_BOOL) {
        report_type_error(while_stmt->condition->line, while_stmt->condition->column,
            "While condition must be boolean");
    }
    
    /* A while-loop may execute zero times. Restore the entry initialization
     * state so a write that occurs only in the body is not definite. */
    InitFlagSnap loop_entry;
    sema_init_flags_capture(analyzer->symbols, &loop_entry);

    // Enter loop - increment loop_depth for break/continue validation
    analyzer->loop_depth++;
    
    if (while_stmt->body) {
        analyze_loop_body_fixpoint(analyzer, while_stmt->body);
    }

    // Exit loop
    analyzer->loop_depth--;
    sema_init_flags_restore(&loop_entry);
    sema_init_flags_free(&loop_entry);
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

    InitFlagSnap loop_entry;
    sema_init_flags_capture(analyzer->symbols, &loop_entry);
    analyzer->loop_depth++;
    if (fi->body) analyze_loop_body_fixpoint(analyzer, fi->body);
    analyzer->loop_depth--;
    sema_init_flags_restore(&loop_entry);
    sema_init_flags_free(&loop_entry);

    exit_scope(analyzer->symbols, &analyzer->scope_depth);
}

/* ─── match expression ─── */
static void analyze_match_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    MatchStmt* ms = &stmt->as.match_stmt;
    if (!ms->subject) {
        report_semantic_error(stmt->line, stmt->column, "match: missing subject expression");
        return;
    }
    sema_analyze_expr(analyzer, ms->subject);

    /* Path-sensitive move merge across arms: each arm starts from the same
     * pre-match snapshot; after the match a variable is treated as moved if
     * any reachable arm (or fall-through) may have moved it. */
    OwnStateSnapshot pre;
    own_state_snapshot(&analyzer->memory->ownership, &pre);

    OwnStateSnapshot acc;       /* accumulated union of reachable arms */
    own_state_copy(&acc, &pre);

    bool has_wildcard = false;
    for (int i = 0; i < ms->arm_count; i++) {
        if (ms->arms[i].pattern)  /* NULL == wildcard _  */
            sema_analyze_expr(analyzer, ms->arms[i].pattern);
        else
            has_wildcard = true;

        if (ms->arms[i].pattern && ms->subject->class_name &&
            ms->arms[i].pattern->class_name &&
            strcmp(ms->subject->class_name, ms->arms[i].pattern->class_name) != 0) {
            report_type_error(ms->arms[i].pattern->line,
                              ms->arms[i].pattern->column,
                              "Match pattern belongs to a different enum type");
        }

        own_state_restore(&analyzer->memory->ownership, &pre);
        if (ms->arms[i].body)
            sema_analyze_stmt(analyzer, ms->arms[i].body);

        if (!sema_branch_diverges(ms->arms[i].body)) {
            OwnStateSnapshot arm_s;
            own_state_snapshot(&analyzer->memory->ownership, &arm_s);
            own_state_merge_union(&acc, &arm_s);
            own_state_free(&arm_s);
        }
    }

    own_state_restore(&analyzer->memory->ownership, &acc);
    own_state_free(&acc);
    own_state_free(&pre);

    if (!has_wildcard && ms->subject->class_name) {
        ClassSymbol* enum_type = lookup_class(analyzer->symbols,
                                              ms->subject->class_name);
        if (enum_type && enum_type->is_enum) {
            int covered = 0;
            for (int v = 0; v < enum_type->enum_variant_count; v++) {
                for (int i = 0; i < ms->arm_count; i++) {
                    if (ms->arms[i].variant_name &&
                        strcmp(ms->arms[i].variant_name,
                               enum_type->enum_variants[v]) == 0) {
                        covered++;
                        break;
                    }
                }
            }
            if (covered < enum_type->enum_variant_count) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Non-exhaustive match on enum '%s' (%d of %d variants covered)",
                         enum_type->name, covered, enum_type->enum_variant_count);
                report_semantic_error(stmt->line, stmt->column, msg);
            }
        }
    }
}

/* ─── throw statement ─── */
static void analyze_throw_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    ThrowStmt* th = &stmt->as.throw_stmt;
    if (!th->value) {
        report_semantic_error(stmt->line, stmt->column, "throw: missing value expression");
        return;
    }
    sema_analyze_expr(analyzer, th->value);
    if (th->value->data_type == TYPE_VOID) {
        report_type_error(stmt->line, stmt->column, "thrown value cannot be void");
    }
}

/* ─── try / catch / finally ─── */
static void analyze_try_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    TryStmt* t = &stmt->as.try_stmt;

    if (t->try_body) sema_analyze_stmt(analyzer, t->try_body);

    for (int i = 0; i < t->catch_count; i++) {
        enter_scope(analyzer->symbols, &analyzer->scope_depth);
        /* Bind exception variable if named  */
        if (t->catches[i].exception_var) {
            add_symbol(analyzer->symbols,
                       t->catches[i].exception_var,
                       SYMBOL_VARIABLE, TYPE_I64, analyzer->scope_depth);
        }
        if (t->catches[i].body) sema_analyze_stmt(analyzer, t->catches[i].body);
        exit_scope(analyzer->symbols, &analyzer->scope_depth);
    }

    if (t->finally_body) sema_analyze_stmt(analyzer, t->finally_body);
}

static void analyze_return_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    ReturnStmt* ret = &stmt->as.return_stmt;
    
    if (!analyzer->in_function) {
        report_semantic_error(stmt->line, stmt->column,
            "Return statement outside function");
        return;
    }
    
    if (ret->value) {
        sema_analyze_expr(analyzer, ret->value);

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
        case STMT_FUNCTION:
            sema_analyze_function_stmt(analyzer, stmt);
            break;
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
                snprintf(msg, sizeof(msg), "'%s' statement outside of loop", stmt_name);
                report_semantic_error(stmt->line, stmt->column, msg);
            }
            break;
        case STMT_CLASS:
            sema_analyze_class_stmt(analyzer, stmt);
            break;
        case STMT_EXTERN:
            sema_analyze_extern_stmt(analyzer, stmt);
            break;
        case STMT_STRUCT:
            sema_analyze_struct_stmt(analyzer, stmt);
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
            analyze_match_stmt(analyzer, stmt);
            break;
        case STMT_THROW:
            analyze_throw_stmt(analyzer, stmt);
            break;
        case STMT_TRY:
            analyze_try_stmt(analyzer, stmt);
            break;
        case STMT_TRAIT:
            sema_analyze_trait_stmt(analyzer, stmt);
            break;
        case STMT_CONST_DECL:
            // Const declarations use the same layout as regular declarations
            analyze_declaration_stmt(analyzer, stmt);
            break;
        case STMT_IMPL:
            sema_analyze_impl_stmt(analyzer, stmt);
            break;
    }
}

bool analyze_program(SemanticAnalyzer* analyzer, Stmt** statements, int count) {
    if (!analyzer || !statements) {
        return false;
    }

    /* Pass 1: Pre-register all declarations (extern functions, classes,
       top-level functions) so that forward references resolve correctly
       across imported modules. */
    for (int i = 0; i < count; i++) {
        if (!statements[i]) continue;
        if (statements[i]->type == STMT_INCLUDE &&
            statements[i]->as.include.is_import &&
            statements[i]->as.include.alias) {
            const char* alias = statements[i]->as.include.alias;
            if (sema_is_module_alias(analyzer, alias)) {
                char msg[256];
                snprintf(msg, sizeof(msg), "Duplicate module alias '%s'", alias);
                report_semantic_error(statements[i]->line, statements[i]->column, msg);
            } else {
                analyzer->module_aliases = GROW_ARRAY(char*,
                    analyzer->module_aliases,
                    analyzer->module_alias_count,
                    analyzer->module_alias_count + 1);
                analyzer->module_aliases[analyzer->module_alias_count++] = strdup(alias);
            }
        }
        switch (statements[i]->type) {
            case STMT_EXTERN:
                sema_analyze_extern_stmt(analyzer, statements[i]);
                break;
            case STMT_CLASS:
                sema_register_class(analyzer, statements, count, i);
                break;
            case STMT_STRUCT:
                sema_preregister_struct(analyzer, statements[i]);
                break;
            case STMT_ENUM:
                sema_preregister_enum(analyzer, statements[i]);
                break;
            case STMT_UNION:
                sema_preregister_union(analyzer, statements[i]);
                break;
            case STMT_TRAIT:
                sema_preregister_trait(analyzer, statements[i]);
                break;
            case STMT_FUNCTION: {
                /* Pre-register function signature (without body analysis) */
                FunctionStmt* func = &statements[i]->as.function;
                DataType* param_types = NULL;
                if (func->param_count > 0) {
                    param_types = ALLOCATE(DataType, func->param_count);
                    for (int j = 0; j < func->param_count; j++) {
                        param_types[j] = func->parameters[j].type;
                    }
                }
                add_function(analyzer->symbols, func->name, func->return_type,
                             param_types, func->param_count, analyzer->scope_depth);
                Symbol* function_symbol = lookup_symbol(analyzer->symbols, func->name);
                sema_record_function_signature(function_symbol, func);
                if (param_types) free(param_types);
                break;
            }
            default:
                break;
        }
    }

    /* Pass 2: Full analysis of all statements (class bodies, function bodies,
       expressions, etc.).  Externs/classes already registered above will be
       skipped or handled gracefully by the individual analyzers. */
    for (int i = 0; i < count; i++) {
        if (statements[i]) {
            /* Skip externs — already fully handled in pass 1 */
            if (statements[i]->type == STMT_EXTERN) continue;
            sema_analyze_stmt(analyzer, statements[i]);
        }
    }

    return !had_error;
}
