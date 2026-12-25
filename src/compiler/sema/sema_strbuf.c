/* Semantic rules for the built-in mutable string buffer (`strbuf`).
 *
 * A strbuf is an ARC-managed object with identity: bindings share it, and only
 * a mutable binding (or a `&mut` borrow) may change its contents. It never
 * exposes interior pointers, so indexing and slicing are rejected and reading
 * goes through to_string(), which takes a snapshot. */
#include "compiler/sema/sema_strbuf.h"

#include "support/error.h"
#include "compiler/sema/type_compat.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    const char* name;
    int param_count;
    DataType param;   /* TYPE_VOID when there is none */
    DataType result;
    bool mutates;
} StrbufOp;

static const StrbufOp constructors[] = {
    { "strbuf_new",      0, TYPE_VOID,   TYPE_STRBUF, false },
    { "strbuf_from",     1, TYPE_STRING, TYPE_STRBUF, false },
    { "strbuf_with_cap", 1, TYPE_I64,    TYPE_STRBUF, false },
};

/* append also accepts another strbuf. */
static const StrbufOp methods[] = {
    { "append",    1, TYPE_STRING, TYPE_VOID,   true  },
    { "clear",     0, TYPE_VOID,   TYPE_VOID,   true  },
    { "len",       0, TYPE_VOID,   TYPE_I64,    false },
    { "cap",       0, TYPE_VOID,   TYPE_I64,    false },
    { "to_string", 0, TYPE_VOID,   TYPE_STRING, false },
};

#define COUNT(table) ((int)(sizeof(table) / sizeof((table)[0])))

static const StrbufOp* find_op(const StrbufOp* table, int count, const char* name) {
    for (int i = 0; name && i < count; i++)
        if (strcmp(table[i].name, name) == 0) return &table[i];
    return NULL;
}

bool sema_is_strbuf_constructor(const char* name) {
    return find_op(constructors, COUNT(constructors), name) != NULL;
}

static bool backend_supports_strbuf(SemanticAnalyzer* analyzer, const Expr* expr) {
    if (analyzer->mir_backend) return true;
    report_semantic_error(expr->line, expr->column,
        "strbuf is not supported by the legacy backend "
        "(use --execute, --mir-native-direct or --native)");
    return false;
}

static bool check_arguments(const StrbufOp* op, const Expr* expr, Expr** args, int count) {
    char msg[256];
    if (count != op->param_count) {
        snprintf(msg, sizeof(msg), "'%s' expects %d argument(s), got %d",
                 op->name, op->param_count, count);
        report_semantic_error(expr->line, expr->column, msg);
        return false;
    }
    for (int i = 0; i < count; i++) {
        DataType got = args[i]->data_type;
        if (got == TYPE_ERROR) return false;
        if (op->mutates && got == TYPE_STRBUF) continue;
        if (!types_compatible(got, op->param)) {
            snprintf(msg, sizeof(msg), "'%s' argument type mismatch (expected %s, got %s)",
                     op->name, datatype_to_string(op->param), datatype_to_string(got));
            report_type_error(args[i]->line, args[i]->column, msg);
            return false;
        }
    }
    return true;
}

static bool check_mutable_receiver(SemanticAnalyzer* analyzer, OwnershipChecker* ownership,
                                   const Expr* object) {
    char msg[256];
    const char* name;
    Symbol* symbol;
    if (object->type != EXPR_VARIABLE) return true;
    name = object->as.variable.name;
    symbol = lookup_symbol(analyzer->symbols, name);
    if (!symbol) return true;
    if (symbol->kind == SYMBOL_PARAMETER ? symbol->param_ownership == OWNERSHIP_BORROW
                                         : !symbol->is_mutable) {
        snprintf(msg, sizeof(msg), "Cannot mutate immutable strbuf '%s'", name);
        report_semantic_error(object->line, object->column, msg);
        return false;
    }
    if (ownership_is_borrowed(ownership, name)) {
        snprintf(msg, sizeof(msg), "Cannot mutate strbuf '%s' while borrowed", name);
        report_semantic_error(object->line, object->column, msg);
        return false;
    }
    return true;
}

void sema_check_strbuf_constructor(SemanticAnalyzer* analyzer, Expr* expr) {
    CallExpr* call = &expr->as.call;
    const StrbufOp* op = find_op(constructors, COUNT(constructors),
                                 call->callee->as.variable.name);
    expr->data_type = TYPE_ERROR;
    if (backend_supports_strbuf(analyzer, expr) &&
        check_arguments(op, expr, call->arguments, call->arg_count))
        expr->data_type = op->result;
}

void sema_check_strbuf_method(SemanticAnalyzer* analyzer, OwnershipChecker* ownership,
                              Expr* expr) {
    MemberAccessExpr* member = &expr->as.member;
    const StrbufOp* op = member->is_method_call
        ? find_op(methods, COUNT(methods), member->member_name) : NULL;
    expr->data_type = TYPE_ERROR;
    if (!op) {
        char msg[256];
        snprintf(msg, sizeof(msg), "strbuf has no member '%s'", member->member_name);
        report_semantic_error(expr->line, expr->column, msg);
        return;
    }
    if (backend_supports_strbuf(analyzer, expr) &&
        check_arguments(op, expr, member->arguments, member->arg_count) &&
        (!op->mutates || check_mutable_receiver(analyzer, ownership, member->object)))
        expr->data_type = op->result;
}
