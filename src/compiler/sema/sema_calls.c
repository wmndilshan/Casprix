/* Calls and object creation: arguments, their ownership, overloads. */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"
#include "compiler/sema/sema_closures.h"
#include "compiler/sema/sema_strbuf.h"

static bool is_borrow_expr(const Expr* e) {
    return e && e->type == EXPR_UNARY && e->as.unary.operator == TOKEN_BITAND;
}

/* The binding that `&x` borrows for the duration of a call, or NULL. */
static const char* temporary_borrow_name(const Expr* arg) {
    if (!is_borrow_expr(arg) || arg->data_type == TYPE_ERROR) return NULL;
    const Expr* place = arg->as.unary.operand;
    return place && place->type == EXPR_VARIABLE ? place->as.variable.name : NULL;
}

/* One rule for functions, methods, constructors and static methods: does the
 * argument supply the ownership the parameter asks for? */
static bool check_argument_ownership(SemanticAnalyzer* analyzer, Expr* arg,
                                     OwnershipMode wanted, DataType param_type,
                                     bool callee_is_extern) {
    Symbol* borrowed = NULL; /* set when the argument is itself a borrowed parameter */
    char msg[256];

    if (arg->type == EXPR_VARIABLE && arg->as.variable.name) {
        Symbol* sym = lookup_symbol(analyzer->symbols, arg->as.variable.name);
        if (sym && sym->kind == SYMBOL_PARAMETER && sym->param_ownership != OWNERSHIP_OWNED)
            borrowed = sym;
    }

    if (wanted == OWNERSHIP_BORROW_MUT) {
        if ((is_borrow_expr(arg) && arg->as.unary.is_mut) ||
            (borrowed && borrowed->param_ownership == OWNERSHIP_BORROW_MUT))
            return true;
        report_semantic_error(arg->line, arg->column,
            "Mutable borrow parameter requires '&mut <place>' or a '&mut' parameter");
        return false;
    }
    if (wanted == OWNERSHIP_BORROW) {
        if (is_borrow_expr(arg) || borrowed) return true;
        report_semantic_error(arg->line, arg->column,
            "Borrowed parameter requires '&<place>' or a borrowed parameter");
        return false;
    }
    if (param_type == TYPE_CLASS || param_type == TYPE_STRING || param_type == TYPE_STRBUF) {
        if (is_borrow_expr(arg)) {
            report_semantic_error(arg->line, arg->column,
                "Cannot pass borrowed reference to owning parameter");
            return false;
        }
        if (borrowed) {
            snprintf(msg, sizeof(msg), "Cannot move or transfer borrowed reference '%s'",
                     arg->as.variable.name);
            report_semantic_error(arg->line, arg->column, msg);
            return false;
        }
    } else if (callee_is_extern && borrowed &&
               (borrowed->type == TYPE_CLASS || borrowed->type == TYPE_STRING ||
                borrowed->type == TYPE_STRBUF)) {
        snprintf(msg, sizeof(msg), "Cannot pass borrowed reference '%s' to extern function",
                 arg->as.variable.name);
        report_semantic_error(arg->line, arg->column, msg);
        return false;
    }
    return true;
}

/* Ownership half of a method, constructor or static-method call. The argument
 * expressions are already analyzed; borrows they opened end with the call. */
static bool check_method_argument_ownership(SemanticAnalyzer* analyzer, Expr** args,
                                            int count, const MethodSymbol* method) {
    bool ok = true;
    for (int i = 0; i < count; i++) {
        if (!args[i] || args[i]->data_type == TYPE_ERROR) continue;
        if (!sema_check_closure_stays(analyzer, args[i],
                                      "Passing a capturing closure as an argument"))
            ok = false;
        if (method->fn_type &&
            !sema_check_value_type(analyzer, args[i], method->fn_type->param_types[i]))
            ok = false;
        if (!check_argument_ownership(analyzer, args[i], method->param_ownerships[i],
                                      method->param_types[i], false))
            ok = false;
    }
    for (int i = 0; i < count; i++) {
        const char* name = temporary_borrow_name(args[i]);
        if (name) release_borrow(&analyzer->memory->ownership, name);
    }
    return ok;
}

void sema_analyze_call_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    CallExpr* call = &expr->as.call;
    Symbol* callee_symbol = NULL;
    bool supported_callable = false;

    if (!call->callee) {
        expr->data_type = TYPE_ERROR;
        return;
    }

    if (call->callee->type == EXPR_VARIABLE &&
        sema_is_strbuf_constructor(call->callee->as.variable.name) &&
        !lookup_symbol(analyzer->symbols, call->callee->as.variable.name)) {
        for (int i = 0; i < call->arg_count; i++)
            sema_analyze_expr(analyzer, call->arguments[i]);
        sema_check_strbuf_constructor(analyzer, expr);
        return;
    }

    if (call->callee->type == EXPR_VARIABLE &&
        call->callee->as.variable.name &&
        strcmp(call->callee->as.variable.name, "drop") == 0) {
        if (call->arg_count != 1 || !call->arguments[0]) {
            report_semantic_error(expr->line, expr->column,
                "drop(...) expects exactly one argument");
            expr->data_type = TYPE_ERROR;
            return;
        }
        Expr* arg = call->arguments[0];
        if (arg->type != EXPR_VARIABLE || !arg->as.variable.name) {
            report_semantic_error(arg->line, arg->column,
                "drop(...) requires an owned variable binding");
            expr->data_type = TYPE_ERROR;
            return;
        }
        const char* name = arg->as.variable.name;
        Symbol* sym = lookup_symbol(analyzer->symbols, name);
        if (!sym) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Undefined variable '%s'", name);
            report_semantic_error(arg->line, arg->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }
        if (sym->kind == SYMBOL_PARAMETER && sym->param_ownership != OWNERSHIP_OWNED) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Cannot drop borrowed parameter '%s'", name);
            report_semantic_error(arg->line, arg->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }
        if (ownership_borrow_target(&analyzer->memory->ownership, name) != NULL) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Cannot drop borrowed reference '%s'", name);
            report_semantic_error(arg->line, arg->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }
        if (ownership_is_borrowed(&analyzer->memory->ownership, name)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Cannot drop '%s' while borrowed", name);
            report_semantic_error(arg->line, arg->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }
        if (sym->type != TYPE_CLASS && sym->type != TYPE_STRING &&
            sym->type != TYPE_STRBUF && sym->type != TYPE_ARRAY &&
            !(sym->type == TYPE_FUNC && analyzer->mir_backend)) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "drop(...) requires a managed value (got %s)",
                     datatype_to_string(sym->type));
            report_type_error(arg->line, arg->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }
        sema_analyze_expr(analyzer, arg);
        if (arg->data_type == TYPE_ERROR) {
            expr->data_type = TYPE_ERROR;
            return;
        }
        mark_moved(&analyzer->memory->ownership, name, expr->line);
        expr->data_type = TYPE_VOID;
        expr->class_name = NULL;
        return;
    }

    if (call->callee->type == EXPR_VARIABLE &&
        call->callee->as.variable.name &&
        strcmp(call->callee->as.variable.name, "dyn") == 0) {
        if (call->arg_count != 1) {
            report_semantic_error(expr->line, expr->column,
                "dyn(...) expects exactly one argument");
            expr->data_type = TYPE_ERROR;
            return;
        }

        sema_analyze_expr(analyzer, call->arguments[0]);
        if (call->arguments[0]->data_type == TYPE_ERROR) {
            expr->data_type = TYPE_ERROR;
            return;
        }

        if (!sema_dyn_packable_type(call->arguments[0]->data_type)) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "dyn(...) currently supports only reference-like values (got %s)",
                     datatype_to_string(call->arguments[0]->data_type));
            report_type_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        expr->data_type = TYPE_DYN;
        expr->class_name = NULL;
        return;
    }

    sema_analyze_expr(analyzer, call->callee);
    if (call->callee->data_type == TYPE_ERROR) {
        expr->data_type = TYPE_ERROR;
        return;
    }

    if (call->callee->data_type != TYPE_FUNC) {
        report_semantic_error(expr->line, expr->column, "Call target is not callable");
        expr->data_type = TYPE_ERROR;
        return;
    }

    if (call->callee->type == EXPR_VARIABLE &&
        call->callee->as.variable.name) {
        callee_symbol = lookup_symbol(analyzer->symbols, call->callee->as.variable.name);
        if (callee_symbol &&
            (callee_symbol->kind == SYMBOL_FUNCTION ||
             ((callee_symbol->kind == SYMBOL_VARIABLE ||
               callee_symbol->kind == SYMBOL_PARAMETER) &&
              callee_symbol->type == TYPE_FUNC))) {
            supported_callable = true;
        }
    }

    if (!supported_callable && call->callee->type == EXPR_LAMBDA) {
        /* Mutable captures are supported: mutated captures are bound by
         * reference in codegen (asmgen.c / mir_lower.c) so the mutation is
         * visible to the enclosing scope. UNCHECKED SAFETY (v1): the borrow
         * checker does not yet reason about a closure aliasing the variables
         * it captures by reference, nor about two such closures aliasing the
         * same variable. The legacy backend refuses to let such a closure
         * leave its frame (sema_closures.c). */
        supported_callable = true;
    }

    /* The MIR backends represent every function value as one managed closure
     * object, so any expression of function type can be called. */
    if (analyzer->mir_backend) supported_callable = true;

    if (!supported_callable && call->name) {
        Symbol* direct_symbol = lookup_symbol(analyzer->symbols, call->name);
        if (direct_symbol && direct_symbol->kind == SYMBOL_FUNCTION) {
            supported_callable = true;
        }
    }

    if (!supported_callable) {
        report_semantic_error(expr->line, expr->column,
            "Callable expressions other than named functions and function-valued bindings are not implemented yet");
        expr->data_type = TYPE_ERROR;
        return;
    }

    TypeInfo* signature = call->callee->type_info;
    if (!signature || signature->base != TYPE_FUNC || !signature->return_type) {
        report_semantic_error(expr->line, expr->column,
            "Callable expression is missing function signature information");
        expr->data_type = TYPE_ERROR;
        return;
    }

    if (call->arg_count != signature->param_count) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Callable expression expects %d argument(s), got %d",
                 signature->param_count, call->arg_count);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    bool has_error = false;
    OwnershipMode* param_owns = (callee_symbol && callee_symbol->kind == SYMBOL_FUNCTION)
        ? callee_symbol->param_ownerships : NULL;
    for (int i = 0; i < call->arg_count; i++) {
        if (!call->arguments[i]) {
            has_error = true;
            continue;
        }

        sema_analyze_expr(analyzer, call->arguments[i]);

        if (call->arguments[i]->data_type == TYPE_ERROR) {
            has_error = true;
            continue;
        }

        DataType expected_type = TYPE_ERROR;
        if (signature->param_types && signature->param_types[i]) {
            expected_type = signature->param_types[i]->base;
        }
        OwnershipMode expected_own = (param_owns && i < callee_symbol->param_count)
            ? param_owns[i] : OWNERSHIP_OWNED;

        if (!check_argument_ownership(analyzer, call->arguments[i], expected_own,
                                      expected_type,
                                      callee_symbol && callee_symbol->is_extern))
            has_error = true;

        if (expected_type != TYPE_ERROR &&
            !types_compatible(call->arguments[i]->data_type, expected_type)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Argument %d type mismatch (expected %s, got %s)",
                     i + 1,
                     datatype_to_string(expected_type),
                     datatype_to_string(call->arguments[i]->data_type));
            report_type_error(call->arguments[i]->line, call->arguments[i]->column, msg);
            has_error = true;
        }

        /* Plain functions and non-capturing lambdas are bare code pointers in
         * the legacy backend; a capturing closure is not. */
        if (signature->param_types &&
            !sema_check_value_type(analyzer, call->arguments[i], signature->param_types[i]))
            has_error = true;
        if (!sema_check_closure_stays(analyzer, call->arguments[i],
                                      "Passing a capturing closure as an argument"))
            has_error = true;
    }
    for (int i = 0; i < call->arg_count; i++) {
        const char* name = temporary_borrow_name(call->arguments[i]);
        if (name) release_borrow(&analyzer->memory->ownership, name);
    }

    if (has_error) {
        expr->data_type = TYPE_ERROR;
    } else {
        expr->data_type = signature->return_type->base;
        if (signature->return_type->type_name &&
            (expr->data_type == TYPE_CLASS || expr->data_type == TYPE_GENERIC)) {
            free(expr->class_name);
            expr->class_name = strdup(signature->return_type->type_name);
        }
        if (expr->type_info) {
            free_type_info(expr->type_info);
        }
        expr->type_info = clone_type_info(signature->return_type);
    }
}

/* A call of `method`, found in `cls`: checks access and arguments, and gives
 * `expr` the type of the result. */
void sema_analyze_method_call(SemanticAnalyzer* analyzer, Expr* expr, ClassSymbol* cls,
                              const MethodSymbol* method, Expr** arguments, int arg_count) {
    char msg[256];
    if (!sema_can_access_member(analyzer, cls, method->access, expr->line, expr->column,
                                method->name)) {
        expr->data_type = TYPE_ERROR;
        return;
    }
    if (arg_count != method->param_count) {
        snprintf(msg, sizeof(msg), "Method '%s' expects %d arguments but got %d",
                 method->name, method->param_count, arg_count);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }
    for (int i = 0; i < arg_count; i++) {
        sema_analyze_expr(analyzer, arguments[i]);
        if (arguments[i]->data_type != TYPE_ERROR &&
            !types_compatible(arguments[i]->data_type, method->param_types[i])) {
            snprintf(msg, sizeof(msg), "Argument %d type mismatch (expected %s, got %s)",
                     i + 1, datatype_to_string(method->param_types[i]),
                     datatype_to_string(arguments[i]->data_type));
            report_type_error(arguments[i]->line, arguments[i]->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }
    }
    if (!check_method_argument_ownership(analyzer, arguments, arg_count, method)) {
        expr->data_type = TYPE_ERROR;
        return;
    }
    expr->data_type = method->return_type;
    sema_set_function_result_type(expr, method);
    if (method->return_type == TYPE_CLASS) {
        free(expr->class_name);
        expr->class_name = strdup(method->return_class_name ? method->return_class_name
                                                            : cls->name);
    }
}

/* Score one candidate constructor against an already-analyzed argument list.
 *   -1  : not a match (wrong arity, or an incompatible argument type)
 *    0  : matches only via numeric/implicit conversions
 *  >0  : number of arguments whose type is an exact match (higher == better)
 * The exact-match count is the tiebreak between same-arity overloads.
 * Phase 1 tightened types_compatible so narrowing is no longer free;
 * exact matches still win over implicit widenings. */
static int score_constructor(MethodSymbol* ctor, Expr** args, int arg_count) {
    if (ctor->param_count != arg_count) return -1;
    int exact = 0;
    for (int i = 0; i < arg_count; i++) {
        DataType at = args[i]->data_type;
        DataType pt = ctor->param_types[i];
        if (at == TYPE_ERROR) { exact++; continue; }  /* don't let a bad arg veto */
        if (!types_compatible(at, pt)) return -1;
        if (at == pt) exact++;
    }
    return exact;
}

void sema_analyze_new_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    NewExpr* new_expr = &expr->as.new_expr;

    // Look up the class
    ClassSymbol* class_sym = lookup_class(analyzer->symbols, new_expr->class_name);
    if (!class_sym) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Undefined class '%s'", new_expr->class_name);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Check if class is abstract
    if (class_sym->is_abstract) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Cannot instantiate abstract class '%s'", new_expr->class_name);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    /* Analyze arguments first — overload resolution needs their types. */
    for (int i = 0; i < new_expr->arg_count; i++) {
        sema_analyze_expr(analyzer, new_expr->arguments[i]);
    }

    /* Collect this class's constructor overloads in declaration order.
     * Constructors are named exactly like the instantiated class and are not
     * inherited from parent classes. */
    int ctor_positions[16];
    int ctor_n = 0;
    for (int i = 0; i < class_sym->method_count && ctor_n < 16; i++) {
        if (class_sym->methods[i].is_constructor) {
            ctor_positions[ctor_n++] = i;
        }
    }

    if (ctor_n == 0) {
        if (new_expr->arg_count == 0) {
            new_expr->ctor_index = -1;
            expr->data_type = TYPE_CLASS;
            if (expr->class_name) free(expr->class_name);
            expr->class_name = strdup(class_sym->name);
            return;
        }
        char msg[256];
        snprintf(msg, sizeof(msg), "Class '%s' has no constructor", new_expr->class_name);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    /* Score every candidate; keep the best, and track ties at the best score. */
    int best_score = -1;
    int best_pos = -1;      /* method_count index */
    int best_ctor_ord = -1; /* ordinal among constructors (0-based) */
    int best_ties = 0;
    for (int c = 0; c < ctor_n; c++) {
        MethodSymbol* cand = &class_sym->methods[ctor_positions[c]];
        int s = score_constructor(cand, new_expr->arguments, new_expr->arg_count);
        if (s < 0) continue;
        if (s > best_score) {
            best_score = s;
            best_pos = ctor_positions[c];
            best_ctor_ord = c;
            best_ties = 1;
        } else if (s == best_score) {
            best_ties++;
        }
    }

    if (best_pos < 0) {
        /* No overload has a compatible signature. */
        char msg[320];
        if (ctor_n == 1) {
            MethodSymbol* only = &class_sym->methods[ctor_positions[0]];
            if (only->param_count != new_expr->arg_count) {
                snprintf(msg, sizeof(msg),
                        "Constructor expects %d argument(s), got %d",
                        only->param_count, new_expr->arg_count);
            } else {
                snprintf(msg, sizeof(msg),
                        "No matching constructor for '%s': argument types do not match",
                        new_expr->class_name);
            }
        } else {
            snprintf(msg, sizeof(msg),
                    "No matching constructor for '%s' with %d argument(s)",
                    new_expr->class_name, new_expr->arg_count);
        }
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    if (best_ties > 1) {
        char msg[320];
        snprintf(msg, sizeof(msg),
                "Ambiguous constructor call for '%s' with %d argument(s): "
                "%d overloads match equally well",
                new_expr->class_name, new_expr->arg_count, best_ties);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    MethodSymbol* constructor = &class_sym->methods[best_pos];

    /* Record the selected overload for codegen. -1 keeps the compact
     * `Class_new` ABI label when the class has a single constructor. */
    new_expr->ctor_index = (ctor_n > 1) ? best_ctor_ord : -1;

    check_method_argument_ownership(analyzer, new_expr->arguments, new_expr->arg_count,
                                    constructor);

    /* Narrowing / lossy-conversion diagnostics on the chosen signature. */
    for (int i = 0; i < new_expr->arg_count; i++) {
        DataType at = new_expr->arguments[i]->data_type;
        if (at != TYPE_ERROR &&
            !types_compatible(at, constructor->param_types[i])) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                    "Type mismatch in argument %d (expected %s, got %s)",
                    i + 1,
                    datatype_to_string(constructor->param_types[i]),
                    datatype_to_string(at));
            report_type_error(expr->line, expr->column, msg);
        }
    }

    expr->data_type = TYPE_CLASS;
    /* May be re-visited by the loop-body fixpoint — free any prior name. */
    if (expr->class_name) free(expr->class_name);
    expr->class_name = strdup(class_sym->name);
}
