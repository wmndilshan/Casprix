/* Lambda expressions and what they capture. */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"
#include "compiler/sema/sema_closures.h"
#include "compiler/middle/closure.h"

/* The first value returned by a lambda body, not looking into nested lambdas. */
static const Expr* find_returned_value(const Stmt* stmt) {
    const Expr* found = NULL;
    if (!stmt) return NULL;
    switch (stmt->type) {
        case STMT_RETURN:
            return stmt->as.return_stmt.value;
        case STMT_BLOCK:
            for (int i = 0; !found && i < stmt->as.block.stmt_count; i++)
                found = find_returned_value(stmt->as.block.statements[i]);
            return found;
        case STMT_IF:
            found = find_returned_value(stmt->as.if_stmt.then_branch);
            return found ? found : find_returned_value(stmt->as.if_stmt.else_branch);
        case STMT_WHILE:
            return find_returned_value(stmt->as.while_stmt.body);
        case STMT_FOR:
            return find_returned_value(stmt->as.for_stmt.body);
        case STMT_FOR_IN:
            return find_returned_value(stmt->as.for_in_stmt.body);
        case STMT_MATCH:
            for (int i = 0; !found && i < stmt->as.match_stmt.arm_count; i++)
                found = find_returned_value(stmt->as.match_stmt.arms[i].body);
            return found;
        case STMT_TRY:
            found = find_returned_value(stmt->as.try_stmt.try_body);
            for (int i = 0; !found && i < stmt->as.try_stmt.catch_count; i++)
                found = find_returned_value(stmt->as.try_stmt.catches[i].body);
            return found;
        default:
            return NULL;
    }
}

static void clear_lambda_captures(LambdaExpr* lambda) {
    for (int i = 0; i < lambda->capture_count; i++) {
        free(lambda->captured_vars[i]);
        free(lambda->captured_class_names[i]);
    }
    free(lambda->captured_vars);
    free(lambda->captured_class_names);
    free(lambda->captured_types);
    free(lambda->captured_is_mutable);
    lambda->captured_vars = NULL;
    lambda->captured_class_names = NULL;
    lambda->captured_types = NULL;
    lambda->captured_is_mutable = NULL;
    lambda->capture_count = 0;
    lambda->has_mutable_capture = false;
}

/* A closure may outlive the scope that made it, so it can only capture what it
 * can own: borrowed parameters, references and slices are refused. */
static void check_capture_owned(const Expr* expr, const Symbol* symbol) {
    char msg[256];
    bool borrowed_param = symbol->kind == SYMBOL_PARAMETER &&
                          symbol->param_ownership != OWNERSHIP_OWNED;
    if (!borrowed_param && symbol->type != TYPE_SLICE && symbol->type != TYPE_REF) return;
    snprintf(msg, sizeof(msg), "Cannot capture borrowed value '%s' in a closure",
             symbol->name);
    report_semantic_error(expr->line, expr->column, msg);
}

/* Module variables have one fixed address that every lambda can use, and they
 * outlive every closure. A closure reads and writes the variable itself. */
static void drop_module_captures(SemanticAnalyzer* analyzer, ClosureMeta* meta) {
    int kept = 0;
    for (int i = 0; i < meta->count; i++) {
        CapturedVar* var = &meta->variables[i];
        const Symbol* symbol = lookup_symbol(analyzer->symbols, var->var_name);
        if (symbol && symbol->scope_depth == 0) {
            free(var->var_name);
            free(var->class_name);
        } else {
            meta->variables[kept++] = *var;
        }
    }
    meta->count = kept;
}

static void add_receiver_capture(SemanticAnalyzer* analyzer, LambdaExpr* lambda) {
    int n = lambda->capture_count++;
    lambda->captured_vars = GROW_ARRAY(char*, lambda->captured_vars, n, n + 1);
    lambda->captured_class_names = GROW_ARRAY(char*, lambda->captured_class_names, n, n + 1);
    lambda->captured_types = GROW_ARRAY(DataType, lambda->captured_types, n, n + 1);
    lambda->captured_is_mutable = GROW_ARRAY(bool, lambda->captured_is_mutable, n, n + 1);
    lambda->captured_vars[n] = strdup("this");
    lambda->captured_class_names[n] = analyzer->current_class
        ? strdup(analyzer->current_class->name) : NULL;
    lambda->captured_types[n] = TYPE_CLASS;
    lambda->captured_is_mutable[n] = false;
}

/* Fill in the capture list and tell each captured binding who captured it. */
static void record_lambda_captures(SemanticAnalyzer* analyzer, Expr* expr) {
    LambdaExpr* lambda = &expr->as.lambda;
    ClosureMeta* meta = analyze_closure(lambda, analyzer->symbols);
    drop_module_captures(analyzer, meta);

    clear_lambda_captures(lambda);
    lambda->closure_id = meta->lambda_id;
    lambda->captures_this = meta->captures_this;
    lambda->capture_count = meta->count;
    if (meta->count > 0) {
        lambda->captured_vars = ALLOCATE(char*, meta->count);
        lambda->captured_class_names = ALLOCATE(char*, meta->count);
        lambda->captured_types = ALLOCATE(DataType, meta->count);
        lambda->captured_is_mutable = ALLOCATE(bool, meta->count);
    }
    for (int i = 0; i < meta->count; i++) {
        const CapturedVar* var = &meta->variables[i];
        Symbol* symbol = lookup_symbol(analyzer->symbols, var->var_name);
        lambda->captured_vars[i] = strdup(var->var_name);
        lambda->captured_class_names[i] = var->class_name ? strdup(var->class_name) : NULL;
        lambda->captured_types[i] = var->type;
        lambda->captured_is_mutable[i] = var->is_mutable;
        if (var->is_mutable) lambda->has_mutable_capture = true;

        if (symbol && symbol->scope_depth > 0) {
            struct Expr** grown = realloc(symbol->captured_by,
                (size_t)(symbol->captured_by_count + 1) * sizeof(*grown));
            if (!grown) abort();
            symbol->captured_by = grown;
            symbol->captured_by[symbol->captured_by_count++] = expr;
            if (analyzer->mir_backend) check_capture_owned(expr, symbol);
        }
    }
    /* The legacy backend passes captures as parameters, the receiver too. */
    if (meta->captures_this && !analyzer->mir_backend) add_receiver_capture(analyzer, lambda);
    free_closure_meta(meta);
}

/* A closure holds its own copy of each captured binding. When the binding is
 * assigned afterwards, the copy would silently keep the old value; MIR
 * lowering rejects lambdas marked here. */
void sema_record_reassigned_captures(SemanticAnalyzer* analyzer, const Expr* target) {
    Symbol* symbol;
    if (target->type != EXPR_VARIABLE || !target->as.variable.name) return;
    symbol = lookup_symbol(analyzer->symbols, target->as.variable.name);
    for (int i = 0; symbol && i < symbol->captured_by_count; i++) {
        LambdaExpr* lambda = &symbol->captured_by[i]->as.lambda;
        if (!lambda->reassigned_capture) lambda->reassigned_capture = strdup(symbol->name);
    }
}

void sema_analyze_lambda_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    LambdaExpr* lambda = &expr->as.lambda;
    DataType prev_return_type = analyzer->current_function_return_type;
    const TypeInfo* prev_return_info = analyzer->current_return_type_info;
    DataType* prev_lambda_return_type = analyzer->current_lambda_return_type;
    bool prev_in_function = analyzer->in_function;
    int prev_loop_depth = analyzer->loop_depth;
    bool prev_in_finally = analyzer->in_finally;
    const Expr* result = NULL;
    OwnStateSnapshot outer_moves;
    InitFlagSnap outer_init;
    SemaLoop* outer_loop = analyzer->memory->loop;
    int outer_lambda = analyzer->memory->lambda_scope;

    record_lambda_captures(analyzer, expr);

    analyzer->current_function_return_type = lambda->return_type;
    TypeInfo* return_info = lambda->return_class_name
        ? create_named_type(lambda->return_type, lambda->return_class_name) : NULL;
    analyzer->current_return_type_info = return_info;
    analyzer->current_lambda_return_type = &lambda->return_type;
    analyzer->in_function = true;
    analyzer->loop_depth = 0;
    analyzer->in_finally = false;
    /* The body runs later, or never: what it assigns says nothing about here. */
    own_state_snapshot(&analyzer->memory->ownership, &outer_moves);
    sema_init_flags_capture(analyzer->symbols, &outer_init);
    analyzer->memory->loop = NULL;

    enter_scope(analyzer->symbols, &analyzer->scope_depth);
    analyzer->memory->lambda_scope = analyzer->scope_depth;
    for (int i = 0; i < lambda->param_count; i++) {
        if (!sema_declare_parameter(analyzer, &lambda->parameters[i], expr->line, expr->column)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Duplicate lambda parameter '%s'",
                     lambda->parameters[i].name);
            report_semantic_error(expr->line, expr->column, msg);
        }
    }

    if (lambda->is_expression) {
        sema_analyze_expr(analyzer, lambda->expr_body);
        result = lambda->expr_body;
        sema_check_closure_stays(analyzer, lambda->expr_body, "Returning a capturing closure");
        if (result->data_type == TYPE_SLICE) {
            report_semantic_error(expr->line, expr->column, "Cannot return borrowed slice");
            result = NULL;
        }
        if (lambda->return_type == TYPE_ERROR && result &&
            result->data_type != TYPE_ERROR)
            lambda->return_type = result->data_type;
    } else if (lambda->block_body) {
        sema_analyze_stmt(analyzer, lambda->block_body);
        sema_require_return("lambda", lambda->return_type, lambda->block_body,
                            expr->line, expr->column);
        result = find_returned_value(lambda->block_body);
    }
    exit_scope(analyzer->symbols, &analyzer->scope_depth);

    own_state_restore(&analyzer->memory->ownership, &outer_moves);
    own_state_free(&outer_moves);
    sema_init_flags_restore(&outer_init);
    sema_init_flags_free(&outer_init);
    analyzer->memory->loop = outer_loop;
    analyzer->memory->lambda_scope = outer_lambda;
    analyzer->current_function_return_type = prev_return_type;
    analyzer->current_return_type_info = prev_return_info;
    free_type_info(return_info);
    analyzer->current_lambda_return_type = prev_lambda_return_type;
    analyzer->in_function = prev_in_function;
    analyzer->loop_depth = prev_loop_depth;
    analyzer->in_finally = prev_in_finally;

    /* The declared type names the result's class only when written out; the
     * returned expression knows it, and knows nested signatures too. */
    TypeInfo* result_type;
    if (lambda->return_class_name)
        result_type = create_named_type(lambda->return_type, lambda->return_class_name);
    else if (result && result->data_type == lambda->return_type)
        result_type = sema_expression_type_info(result);
    else
        result_type = create_type_info(lambda->return_type);

    if (expr->type_info) free_type_info(expr->type_info);
    expr->type_info = sema_function_type(lambda->parameters, lambda->param_count, result_type);
    expr->data_type = TYPE_FUNC;
}
