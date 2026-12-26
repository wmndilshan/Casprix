#include "compiler/sema/sema_closures.h"
#include "support/error.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define USE_MIR_BACKEND "(use --execute, --mir-native-direct or --native)"

static DataType* copy_types(const DataType* types, int count) {
    DataType* copy;
    if (!types || count <= 0) return NULL;
    copy = ALLOCATE(DataType, count);
    memcpy(copy, types, sizeof(DataType) * (size_t)count);
    return copy;
}

void sema_clear_closure_info(Symbol* symbol) {
    if (!symbol) return;
    symbol->is_closure_value = false;
    symbol->closure_capture_count = 0;
    symbol->closure_lambda_id = -1;
    free(symbol->closure_capture_types);
    symbol->closure_capture_types = NULL;
}

void sema_bind_function_value(SemanticAnalyzer* analyzer, Symbol* symbol, const Expr* value) {
    if (!symbol) return;
    if (value && value->type == EXPR_LAMBDA) {
        const LambdaExpr* lambda = &value->as.lambda;
        sema_clear_closure_info(symbol);
        if (lambda->capture_count <= 0) return;
        symbol->is_closure_value = true;
        symbol->closure_capture_count = lambda->capture_count;
        symbol->closure_lambda_id = lambda->closure_id;
        symbol->closure_capture_types = copy_types(lambda->captured_types,
                                                   lambda->capture_count);
        return;
    }
    if (value && value->type == EXPR_VARIABLE && value->as.variable.name) {
        const Symbol* source = lookup_symbol(analyzer->symbols, value->as.variable.name);
        if (source == symbol) return;
        sema_clear_closure_info(symbol);
        if (!source || !source->is_closure_value) return;
        symbol->is_closure_value = true;
        symbol->closure_capture_count = source->closure_capture_count;
        symbol->closure_lambda_id = source->closure_lambda_id;
        symbol->closure_capture_types = copy_types(source->closure_capture_types,
                                                   source->closure_capture_count);
        return;
    }
    sema_clear_closure_info(symbol);
}

bool sema_is_capturing_closure(SemanticAnalyzer* analyzer, Expr* expr) {
    const Symbol* symbol;
    VariableExpr* var;
    if (!expr) return false;
    if (expr->type == EXPR_LAMBDA) return expr->as.lambda.capture_count > 0;
    if (expr->type != EXPR_VARIABLE || !expr->as.variable.name) return false;

    symbol = lookup_symbol(analyzer->symbols, expr->as.variable.name);
    if (!symbol || !symbol->is_closure_value) return false;
    var = &expr->as.variable;
    var->is_closure_value = true;
    var->closure_capture_count = symbol->closure_capture_count;
    var->closure_lambda_id = symbol->closure_lambda_id;
    if (!var->closure_capture_types)
        var->closure_capture_types = copy_types(symbol->closure_capture_types,
                                                symbol->closure_capture_count);
    return true;
}

bool sema_check_closure_stays(SemanticAnalyzer* analyzer, Expr* value, const char* action) {
    char msg[256];
    if (analyzer->mir_backend || !sema_is_capturing_closure(analyzer, value)) return true;
    snprintf(msg, sizeof(msg), "%s is not supported by the legacy backend " USE_MIR_BACKEND,
             action);
    report_semantic_error(value->line, value->column, msg);
    return false;
}

/* Innermost scope a closure value depends on: that of the variables it
 * captures, or of the binding it is copied from. */
static int closure_scope(SemanticAnalyzer* analyzer, const Expr* value) {
    int depth = 0;
    if (value->type == EXPR_LAMBDA) {
        const LambdaExpr* lambda = &value->as.lambda;
        for (int i = 0; i < lambda->capture_count; i++) {
            const Symbol* symbol = lookup_symbol(analyzer->symbols, lambda->captured_vars[i]);
            int own = symbol ? symbol->scope_depth : 1; /* `this` */
            if (own > depth) depth = own;
        }
    } else if (value->type == EXPR_VARIABLE) {
        const Symbol* symbol = lookup_symbol(analyzer->symbols, value->as.variable.name);
        if (symbol) depth = symbol->scope_depth;
    }
    return depth;
}

bool sema_check_closure_assignment(SemanticAnalyzer* analyzer, const Symbol* target,
                                   Expr* value) {
    char msg[320];
    bool capturing;
    int captures = 0;
    if (analyzer->mir_backend || !target) return true;

    capturing = sema_is_capturing_closure(analyzer, value);
    if (capturing)
        captures = value->type == EXPR_LAMBDA ? value->as.lambda.capture_count
                                              : value->as.variable.closure_capture_count;
    if (capturing && closure_scope(analyzer, value) > target->scope_depth) {
        snprintf(msg, sizeof(msg),
                 "Function variable '%s' would outlive a variable captured by the closure; "
                 "this is not supported by the legacy backend " USE_MIR_BACKEND, target->name);
        report_semantic_error(value->line, value->column, msg);
        return false;
    }
    /* A call through the variable is compiled for one capture count, so every
     * value the variable can hold must have the same one. */
    if (captures != (target->is_closure_value ? target->closure_capture_count : 0)) {
        snprintf(msg, sizeof(msg),
                 "Function variable '%s' cannot switch between closures with different "
                 "numbers of captured variables in the legacy backend " USE_MIR_BACKEND,
                 target->name);
        report_semantic_error(value->line, value->column, msg);
        return false;
    }
    return true;
}
