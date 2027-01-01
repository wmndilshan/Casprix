/*
 * Casprix Compiler - Closure capture analysis
 *
 * Walks a lambda body and records every name that is bound outside it. The
 * walk covers every expression and statement kind that can mention a variable;
 * a kind missed here would leave the variable unbound in the lambda, which MIR
 * lowering reports as an error.
 */

#include "compiler/middle/closure.h"
#include <stdlib.h>
#include <string.h>

static int next_lambda_id = 0;

void init_closure_analyzer(void) {
    next_lambda_id = 0;
}

typedef struct {
    SymbolTable* enclosing;
    ClosureMeta* meta;
    const char** locals;   // Names bound inside the lambda, innermost last
    int local_count;
    int local_capacity;
} CaptureWalk;

static void walk_expr(CaptureWalk* w, const Expr* expr);
static void walk_stmt(CaptureWalk* w, const Stmt* stmt);

static void bind_local(CaptureWalk* w, const char* name) {
    if (!name) return;
    if (w->local_count == w->local_capacity) {
        int capacity = w->local_capacity ? w->local_capacity * 2 : 16;
        const char** grown = realloc(w->locals, (size_t)capacity * sizeof(*grown));
        if (!grown) abort();
        w->locals = grown;
        w->local_capacity = capacity;
    }
    w->locals[w->local_count++] = name;
}

static bool is_local(const CaptureWalk* w, const char* name) {
    for (int i = w->local_count - 1; i >= 0; i--)
        if (strcmp(w->locals[i], name) == 0) return true;
    return false;
}

static CapturedVar* find_capture(ClosureMeta* meta, const char* name) {
    for (int i = 0; i < meta->count; i++)
        if (strcmp(meta->variables[i].var_name, name) == 0) return &meta->variables[i];
    return NULL;
}

static void use_name(CaptureWalk* w, const char* name) {
    ClosureMeta* meta = w->meta;
    Symbol* symbol;
    CapturedVar* grown;
    CapturedVar* capture;

    if (!name || is_local(w, name) || find_capture(meta, name)) return;
    symbol = lookup_symbol(w->enclosing, name);
    if (!symbol || (symbol->kind != SYMBOL_VARIABLE && symbol->kind != SYMBOL_PARAMETER))
        return;

    grown = realloc(meta->variables, (size_t)(meta->count + 1) * sizeof(*grown));
    if (!grown) abort();
    meta->variables = grown;
    capture = &meta->variables[meta->count++];
    capture->var_name = strdup(name);
    capture->type = symbol->type;
    capture->class_name = symbol->class_info ? strdup(symbol->class_info->name) : NULL;
    capture->mode = CAPTURE_BY_VALUE;
    capture->is_mutable = false;
}

static void walk_exprs(CaptureWalk* w, Expr* const* exprs, int count) {
    for (int i = 0; i < count; i++) walk_expr(w, exprs[i]);
}

static void walk_lambda(CaptureWalk* w, const LambdaExpr* lambda) {
    int scope = w->local_count;
    for (int i = 0; i < lambda->param_count; i++)
        bind_local(w, lambda->parameters[i].name);
    walk_expr(w, lambda->expr_body);
    walk_stmt(w, lambda->block_body);
    w->local_count = scope;
}

static void walk_expr(CaptureWalk* w, const Expr* expr) {
    if (!expr) return;
    switch (expr->type) {
        case EXPR_VARIABLE:
            use_name(w, expr->as.variable.name);
            break;
        case EXPR_THIS:
        case EXPR_SUPER:
            w->meta->captures_this = true;
            if (expr->type == EXPR_SUPER)
                walk_exprs(w, expr->as.super_expr.arguments, expr->as.super_expr.arg_count);
            break;
        case EXPR_BINARY:
            walk_expr(w, expr->as.binary.left);
            walk_expr(w, expr->as.binary.right);
            break;
        case EXPR_UNARY:
            walk_expr(w, expr->as.unary.operand);
            break;
        case EXPR_CALL:
            walk_expr(w, expr->as.call.callee);
            walk_exprs(w, expr->as.call.arguments, expr->as.call.arg_count);
            break;
        case EXPR_MEMBER_ACCESS:
            walk_expr(w, expr->as.member.object);
            if (expr->as.member.is_method_call)
                walk_exprs(w, expr->as.member.arguments, expr->as.member.arg_count);
            break;
        case EXPR_STATIC_ACCESS:
            if (expr->as.static_access.is_method_call)
                walk_exprs(w, expr->as.static_access.arguments, expr->as.static_access.arg_count);
            break;
        case EXPR_NEW:
            walk_exprs(w, expr->as.new_expr.arguments, expr->as.new_expr.arg_count);
            break;
        case EXPR_INDEX:
            walk_expr(w, expr->as.index.array);
            walk_expr(w, expr->as.index.index);
            break;
        case EXPR_ARRAY_LITERAL:
            walk_exprs(w, expr->as.array_literal.elements, expr->as.array_literal.element_count);
            break;
        case EXPR_LAMBDA:
            walk_lambda(w, &expr->as.lambda);
            break;
        case EXPR_AWAIT:
            walk_expr(w, expr->as.await_expr.expression);
            break;
        case EXPR_MATCH:
            walk_stmt(w, expr->as.match);
            break;
        case EXPR_LITERAL:
        case EXPR_GENERIC_INST:
            break;
    }
}

/* `f(x)` and `object.method(x)` in a pattern are expressions; `Some(x)` and
 * `Option.Some(x)` name a variant. */
static bool names_variant(const CaptureWalk* w, const Expr* pattern) {
    const Expr* name = pattern->type == EXPR_CALL ? pattern->as.call.callee
                                                  : pattern->as.member.object;
    const Symbol* symbol;
    if (!name || name->type != EXPR_VARIABLE) return false;
    symbol = lookup_symbol(w->enclosing, name->as.variable.name);
    return !symbol || (pattern->type == EXPR_MEMBER_ACCESS && symbol->kind == SYMBOL_CLASS);
}

/* Names inside a variant are new bindings; the analysis of the match refuses
 * everything else that would read a variable there. */
static void walk_pattern(CaptureWalk* w, const Expr* pattern) {
    Expr** parts = NULL;
    int count = 0;
    if (!pattern) return;
    if ((pattern->type == EXPR_CALL || pattern->type == EXPR_MEMBER_ACCESS) &&
        !names_variant(w, pattern)) {
        walk_expr(w, pattern);
        return;
    }
    switch (pattern->type) {
        case EXPR_CALL:
            parts = pattern->as.call.arguments;
            count = pattern->as.call.arg_count;
            break;
        case EXPR_MEMBER_ACCESS:
            parts = pattern->as.member.arguments;
            count = pattern->as.member.arg_count;
            break;
        case EXPR_NEW:
            parts = pattern->as.new_expr.arguments;
            count = pattern->as.new_expr.arg_count;
            break;
        default:
            walk_expr(w, pattern);
            return;
    }
    for (int i = 0; i < count; i++) {
        if (parts[i]->type == EXPR_VARIABLE) bind_local(w, parts[i]->as.variable.name);
        else walk_pattern(w, parts[i]);
    }
}

static void walk_assignment(CaptureWalk* w, const AssignmentStmt* assign) {
    const Expr* target = assign->target;
    walk_expr(w, target);
    walk_expr(w, assign->value);
    if (target && target->type == EXPR_VARIABLE && target->as.variable.name &&
        !is_local(w, target->as.variable.name)) {
        CapturedVar* capture = find_capture(w->meta, target->as.variable.name);
        if (capture) {
            capture->is_mutable = true;
            capture->mode = CAPTURE_BY_REFERENCE;
        }
    }
}

static void walk_stmt(CaptureWalk* w, const Stmt* stmt) {
    int scope = w->local_count;
    if (!stmt) return;
    switch (stmt->type) {
        case STMT_DECLARATION:
        case STMT_CONST_DECL:
            walk_expr(w, stmt->as.declaration.initializer);
            bind_local(w, stmt->as.declaration.name);
            return; // The binding stays visible in the enclosing block.
        case STMT_ASSIGNMENT:
            walk_assignment(w, &stmt->as.assignment);
            break;
        case STMT_EXPR:
            walk_expr(w, stmt->as.expr_stmt.expression);
            break;
        case STMT_PRINT:
            walk_expr(w, stmt->as.print.expression);
            break;
        case STMT_RETURN:
            walk_expr(w, stmt->as.return_stmt.value);
            break;
        case STMT_THROW:
            walk_expr(w, stmt->as.throw_stmt.value);
            break;
        case STMT_IF:
            walk_expr(w, stmt->as.if_stmt.condition);
            walk_stmt(w, stmt->as.if_stmt.then_branch);
            w->local_count = scope;
            walk_stmt(w, stmt->as.if_stmt.else_branch);
            break;
        case STMT_WHILE:
            walk_expr(w, stmt->as.while_stmt.condition);
            walk_stmt(w, stmt->as.while_stmt.body);
            break;
        case STMT_FOR:
            walk_expr(w, stmt->as.for_stmt.initializer);
            bind_local(w, stmt->as.for_stmt.variable);
            walk_expr(w, stmt->as.for_stmt.condition);
            walk_stmt(w, stmt->as.for_stmt.increment);
            walk_stmt(w, stmt->as.for_stmt.body);
            break;
        case STMT_FOR_IN:
            walk_expr(w, stmt->as.for_in_stmt.iterable);
            bind_local(w, stmt->as.for_in_stmt.var_name);
            walk_stmt(w, stmt->as.for_in_stmt.body);
            break;
        case STMT_BLOCK:
            for (int i = 0; i < stmt->as.block.stmt_count; i++)
                walk_stmt(w, stmt->as.block.statements[i]);
            break;
        case STMT_MATCH:
            walk_expr(w, stmt->as.match_stmt.subject);
            for (int i = 0; i < stmt->as.match_stmt.arm_count; i++) {
                const MatchArm* arm = &stmt->as.match_stmt.arms[i];
                walk_pattern(w, arm->pattern);
                walk_stmt(w, arm->body);
                w->local_count = scope;
            }
            break;
        case STMT_TRY:
            walk_stmt(w, stmt->as.try_stmt.try_body);
            for (int i = 0; i < stmt->as.try_stmt.catch_count; i++) {
                w->local_count = scope;
                bind_local(w, stmt->as.try_stmt.catches[i].exception_var);
                walk_stmt(w, stmt->as.try_stmt.catches[i].body);
            }
            w->local_count = scope;
            walk_stmt(w, stmt->as.try_stmt.finally_body);
            break;
        // Declarations of other program entities use no enclosing variables.
        case STMT_BREAK:
        case STMT_CONTINUE:
        case STMT_FUNCTION:
        case STMT_INCLUDE:
        case STMT_CLASS:
        case STMT_EXTERN:
        case STMT_ENUM:
        case STMT_UNION:
        case STMT_TRAIT:
        case STMT_IMPL:
            break;
    }
    w->local_count = scope;
}

ClosureMeta* analyze_closure(const LambdaExpr* lambda, SymbolTable* enclosing) {
    CaptureWalk walk = { 0 };
    ClosureMeta* meta = calloc(1, sizeof(ClosureMeta));
    if (!meta) abort();
    meta->lambda_id = next_lambda_id++;
    walk.enclosing = enclosing;
    walk.meta = meta;
    walk_lambda(&walk, lambda);
    free(walk.locals);
    return meta;
}

void free_closure_meta(ClosureMeta* meta) {
    if (!meta) return;
    for (int i = 0; i < meta->count; i++) {
        free(meta->variables[i].var_name);
        free(meta->variables[i].class_name);
    }
    free(meta->variables);
    free(meta);
}
