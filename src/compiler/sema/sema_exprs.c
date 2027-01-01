/* Expressions. */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"
#include "compiler/sema/sema_closures.h"

static bool is_payload_enum(SemanticAnalyzer* analyzer, const Expr* expr) {
    const ClassSymbol* cls = expr->data_type == TYPE_CLASS && expr->class_name
        ? lookup_class(analyzer->symbols, expr->class_name) : NULL;
    return cls && cls->has_payloads;
}

static void analyze_binary_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    BinaryExpr* binary = &expr->as.binary;

    if (!binary->left || !binary->right) {
        expr->data_type = TYPE_ERROR;
        return;
    }

    sema_analyze_expr(analyzer, binary->left);
    sema_analyze_expr(analyzer, binary->right);

    DataType left_type = binary->left->data_type;
    DataType right_type = binary->right->data_type;

    if (left_type == TYPE_ERROR || right_type == TYPE_ERROR) {
        expr->data_type = TYPE_ERROR;
        return;
    }
    if (left_type == TYPE_STRBUF || right_type == TYPE_STRBUF) {
        report_type_error(expr->line, expr->column,
            "Operators are not defined on strbuf (use append() or to_string())");
        expr->data_type = TYPE_ERROR;
        return;
    }

    bool mixed_integer_signedness = type_is_integer(left_type) &&
        type_is_integer(right_type) &&
        type_is_unsigned(left_type) != type_is_unsigned(right_type);

    switch (binary->operator) {
        case TOKEN_RANGE:
        case TOKEN_RANGE_INCLUSIVE:
            if (type_is_integer(left_type) && type_is_integer(right_type)) {
                expr->data_type = TYPE_CLASS;
                if (expr->class_name) free(expr->class_name);
                expr->class_name = strdup("Range");
            } else {
                report_type_error(expr->line, expr->column,
                    "Range bounds must be integers");
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_PLUS:
            // String concatenation or numeric addition
            if ((left_type == TYPE_STRING && right_type != TYPE_CLASS) ||
                (right_type == TYPE_STRING && left_type != TYPE_CLASS)) {
                expr->data_type = TYPE_STRING;
            } else if (type_is_numeric(left_type) && type_is_numeric(right_type) &&
                       !mixed_integer_signedness) {
                expr->data_type = sema_get_result_type(left_type, right_type);
            } else {
                report_type_error(expr->line, expr->column,
                    "Cannot add incompatible types");
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_MINUS:
        case TOKEN_STAR:
        case TOKEN_SLASH:
            if (type_is_numeric(left_type) && type_is_numeric(right_type) &&
                !mixed_integer_signedness) {
                expr->data_type = sema_get_result_type(left_type, right_type);
            } else {
                report_type_error(expr->line, expr->column,
                    "Arithmetic operators require numeric types");
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_PERCENT:
            if (type_is_integer(left_type) && type_is_integer(right_type) &&
                !mixed_integer_signedness) {
                expr->data_type = sema_get_result_type(left_type, right_type);
            } else {
                report_type_error(expr->line, expr->column,
                    "Modulo operator requires integer types");
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_LESS:
        case TOKEN_LESS_EQUAL:
        case TOKEN_GREATER:
        case TOKEN_GREATER_EQUAL:
            if (type_is_numeric(left_type) && type_is_numeric(right_type) &&
                !mixed_integer_signedness) {
                expr->data_type = TYPE_BOOL;
            } else {
                report_type_error(expr->line, expr->column,
                    "Comparison operators require numeric types");
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_EQUAL:
        case TOKEN_NOT_EQUAL:
            if (is_payload_enum(analyzer, binary->left) || is_payload_enum(analyzer, binary->right)) {
                report_type_error(expr->line, expr->column,
                    "Enum values with payloads cannot be compared; use match");
                expr->data_type = TYPE_ERROR;
                break;
            }
            /* Equality is symmetric: either direction of implicit convertibility. */
            if (types_compatible(left_type, right_type) ||
                types_compatible(right_type, left_type) ||
                (type_is_numeric(left_type) && type_is_numeric(right_type) &&
                 type_is_unsigned(left_type) == type_is_unsigned(right_type))) {
                expr->data_type = TYPE_BOOL;
            } else {
                report_type_error(expr->line, expr->column,
                    "Cannot compare incompatible types");
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_AND:
        case TOKEN_OR:
            if (left_type == TYPE_BOOL && right_type == TYPE_BOOL) {
                expr->data_type = TYPE_BOOL;
            } else {
                report_type_error(expr->line, expr->column,
                    "Logical operators require boolean operands");
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_BITAND:
        case TOKEN_PIPE:      /* bitwise OR outside lambda context */
        case TOKEN_BITXOR:
        case TOKEN_LSHIFT:
        case TOKEN_RSHIFT:
            if (type_is_integer(left_type) && type_is_integer(right_type)) {
                if (binary->operator == TOKEN_LSHIFT ||
                    binary->operator == TOKEN_RSHIFT) {
                    expr->data_type = left_type;
                } else if (!mixed_integer_signedness) {
                    expr->data_type = sema_get_result_type(left_type, right_type);
                } else {
                    report_type_error(expr->line, expr->column,
                        "Bitwise operands must have matching signedness");
                    expr->data_type = TYPE_ERROR;
                }
            } else {
                report_type_error(expr->line, expr->column,
                    "Bitwise operators require integer operands");
                expr->data_type = TYPE_ERROR;
            }
            break;

        default:
            expr->data_type = TYPE_ERROR;
    }
}

static bool is_cast_type(DataType type) {
    return type_is_primitive(type) && type != TYPE_BOOL && type != TYPE_CHAR &&
           type != TYPE_I128 && type != TYPE_U128 && type != TYPE_F16 && type != TYPE_BF16;
}

static void analyze_unary_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    UnaryExpr* unary = &expr->as.unary;

    if (!unary->operand) {
        expr->data_type = TYPE_ERROR;
        return;
    }

    sema_analyze_expr(analyzer, unary->operand);

    DataType operand_type = unary->operand->data_type;

    if (operand_type == TYPE_ERROR) {
        expr->data_type = TYPE_ERROR;
        return;
    }

    switch (unary->operator) {
        case TOKEN_BITAND:
            /* Borrow expressions: preserve place type for inference, but
             * register shared/mutable loans on the referent (DEF-009). */
            expr->data_type = operand_type;
            if (unary->operand->class_name) {
                if (expr->class_name) free(expr->class_name);
                expr->class_name = strdup(unary->operand->class_name);
            }
            if (unary->operand->type == EXPR_VARIABLE &&
                unary->operand->as.variable.name) {
                const char* place = unary->operand->as.variable.name;
                bool ok = unary->is_mut
                    ? add_mut_borrow(&analyzer->memory->ownership, place, expr->line)
                    : add_borrow(&analyzer->memory->ownership, place, expr->line);
                if (!ok) {
                    expr->data_type = TYPE_ERROR;
                }
            } else if (unary->is_mut) {
                /* &mut of non-place: reject in safe analysis */
                report_semantic_error(expr->line, expr->column,
                    "mutable borrow requires an addressable place (local variable)");
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_QUESTION: {
            ClassSymbol* type = operand_type == TYPE_CLASS && unary->operand->class_name
                ? lookup_class(analyzer->symbols, unary->operand->class_name) : NULL;
            TypeInfo* operand_info = sema_expression_type_info(unary->operand);
            const bool open = sema_is_open_type(analyzer, operand_info);
            free_type_info(operand_info);
            if (open) {
                expr->data_type = TYPE_ERROR;
                break;
            }
            if (type && type->has_payloads) {
                sema_analyze_propagation(analyzer, expr, type);
                break;
            }
            /* Result<T, E> uses the existing exception channel for E, so a
             * successful `expr?` has exactly expr's lowered success type. */
            expr->data_type = operand_type;
            if (unary->operand->class_name) {
                if (expr->class_name) free(expr->class_name);
                expr->class_name = strdup(unary->operand->class_name);
            }
            break;
        }

        case TOKEN_AS:
            expr->data_type = unary->cast_type;
            if (!is_cast_type(operand_type) || !is_cast_type(unary->cast_type)) {
                char msg[192];
                snprintf(msg, sizeof(msg),
                         "Cannot convert %s to %s: 'as' converts between i8..i64, u8..u64, f32 and f64",
                         datatype_to_string(operand_type), datatype_to_string(unary->cast_type));
                report_type_error(expr->line, expr->column, msg);
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_MINUS:
            if (type_is_numeric(operand_type)) {
                expr->data_type = operand_type;
            } else {
                report_type_error(expr->line, expr->column,
                    "Unary minus requires numeric type");
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_NOT:
            if (operand_type == TYPE_BOOL) {
                expr->data_type = TYPE_BOOL;
            } else {
                report_type_error(expr->line, expr->column,
                    "Logical NOT requires boolean type");
                expr->data_type = TYPE_ERROR;
            }
            break;

        case TOKEN_BITNOT:
            if (type_is_integer(operand_type)) {
                expr->data_type = operand_type;
            } else {
                report_type_error(expr->line, expr->column,
                    "Bitwise NOT requires an integer operand");
                expr->data_type = TYPE_ERROR;
            }
            break;

        default:
            expr->data_type = TYPE_ERROR;
    }
}

static void analyze_variable_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    VariableExpr* var = &expr->as.variable;

    if (!var->name) {
        expr->data_type = TYPE_ERROR;
        return;
    }

    Symbol* symbol = lookup_symbol(analyzer->symbols, var->name);
    if (!symbol) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Undefined variable '%s'", var->name);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    if (symbol->is_enum_variant) {
        int64_t tag = symbol->const_int_value;
        char* enum_name = symbol->enum_name ? strdup(symbol->enum_name) : NULL;
        free(var->name);
        memset(&expr->as, 0, sizeof(expr->as));
        expr->type = EXPR_LITERAL;
        expr->as.literal.type = TYPE_I64;
        expr->as.literal.value.int_value = tag;
        expr->data_type = TYPE_CLASS;
        if (expr->class_name) free(expr->class_name);
        expr->class_name = enum_name;
        return;
    }

    /* Verify ownership/borrowing validity. Whole-variable assignment targets
     * are exempt because reassignment reinitializes a moved/dropped binding. */
    if (!(analyzer->in_lvalue && !analyzer->in_index_base) &&
        !check_ownership_valid(&analyzer->memory->ownership, var->name, expr->line)) {
        // Error reported by check_ownership_valid
        expr->data_type = TYPE_ERROR;
        return;
    }

    if (symbol->kind == SYMBOL_FUNCTION) {
        if (symbol->is_template &&
            sema_report_template(analyzer, symbol->name, expr->line, expr->column)) {
            expr->data_type = TYPE_ERROR;
            return;
        }
        expr->data_type = TYPE_FUNC;
        if (expr->type_info) {
            free_type_info(expr->type_info);
        }
        expr->type_info = sema_symbol_function_type(symbol);
        return;
    }

    if (symbol->kind != SYMBOL_VARIABLE && symbol->kind != SYMBOL_PARAMETER) {
        char msg[256];
        snprintf(msg, sizeof(msg), "'%s' is not a variable", var->name);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    /* Parameters are always initialized (passed by caller). Locals must be
     * definitely initialized before use as an rvalue. Assignment targets are
     * exempt — they establish initialization. */
    if (symbol->kind == SYMBOL_VARIABLE && !symbol->is_initialized &&
        !analyzer->in_lvalue &&
        !(analyzer->in_index_base && symbol->type == TYPE_STATIC_ARRAY)) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Use of possibly uninitialized variable '%s'", var->name);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    if (symbol->is_closure_value) {
        var->is_closure_value = true;
        var->closure_capture_count = symbol->closure_capture_count;
        var->closure_lambda_id = symbol->closure_lambda_id;
        if (symbol->closure_capture_types && symbol->closure_capture_count > 0) {
            var->closure_capture_types = ALLOCATE(DataType, symbol->closure_capture_count);
            memcpy(var->closure_capture_types, symbol->closure_capture_types, sizeof(DataType) * symbol->closure_capture_count);
        } else {
            var->closure_capture_types = NULL;
        }
    } else {
        var->is_closure_value = false;
        var->closure_capture_count = 0;
        var->closure_lambda_id = -1;
        var->closure_capture_types = NULL;
    }

    expr->data_type = symbol->type;

    if (symbol->type == TYPE_CLASS && symbol->heap_elem_info && !expr->class_name)
        expr->class_name = strdup("Array");

    if (symbol->type == TYPE_FUNC) {
        if (expr->type_info) {
            free_type_info(expr->type_info);
        }
        expr->type_info = sema_symbol_function_type(symbol);
    }

    // If it's a class type, propagate the class name
    if (symbol->type == TYPE_CLASS && symbol->class_info) {
        /* This expr may be visited more than once (loop-body fixpoint) — free
         * any name from a previous visit before overwriting. */
        if (expr->class_name) free(expr->class_name);
        expr->class_name = strdup(symbol->class_info->name);
    }
}

static void analyze_index_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    IndexExpr* index_expr = &expr->as.index;
    bool saved_base = analyzer->in_index_base;

    analyzer->in_index_base = true;
    sema_analyze_expr(analyzer, index_expr->array);
    analyzer->in_index_base = saved_base;

    if (index_expr->array->data_type == TYPE_STRBUF) {
        report_semantic_error(expr->line, expr->column,
            "Cannot index or slice mutable strbuf (take a snapshot with to_string())");
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Analyze index expression
    sema_analyze_expr(analyzer, index_expr->index);

    if (index_expr->index->type == EXPR_BINARY &&
        (index_expr->index->as.binary.operator == TOKEN_RANGE ||
         index_expr->index->as.binary.operator == TOKEN_RANGE_INCLUSIVE)) {
        const TypeInfo* element = sema_array_element_info(analyzer, index_expr->array);
        expr->data_type = TYPE_SLICE;
        if (element && element->type_name) { /* the class of the elements */
            free(expr->class_name);
            expr->class_name = strdup(element->type_name);
        }
        return;
    }

    // Index must be an integer
    if (index_expr->index->data_type != TYPE_INT && index_expr->index->data_type != TYPE_ERROR) {
        report_type_error(expr->line, expr->column,
                        "Array index must be an integer");
        expr->data_type = TYPE_ERROR;
        return;
    }

    /* Heap arrays use element_type propagated from their literal/declaration
     * (defaulting to int when untyped). Static arrays use their declaration's
     * element type. */
    expr->data_type = TYPE_INT;
    if (index_expr->array->type == EXPR_ARRAY_LITERAL) {
        DataType et = index_expr->array->as.array_literal.element_type;
        if (et != TYPE_ERROR && et != TYPE_VOID) expr->data_type = et;
    } else if ((index_expr->array->data_type == TYPE_CLASS ||
                index_expr->array->data_type == TYPE_ARRAY ||
                index_expr->array->data_type == TYPE_SLICE) &&
               index_expr->array->type == EXPR_VARIABLE &&
               index_expr->array->as.variable.name) {
        Symbol* array_sym = lookup_symbol(analyzer->symbols,
                                           index_expr->array->as.variable.name);
        if (array_sym && array_sym->has_heap_array_elem_type) {
            expr->data_type = array_sym->heap_array_elem_type;
        }
    }
    {
        /* Carry the class name or signature of a managed element. */
        const TypeInfo* element = sema_array_element_info(analyzer, index_expr->array);
        if (element) expr->data_type = element->base;
        if (element && element->base == TYPE_CLASS && element->type_name) {
            free(expr->class_name);
            expr->class_name = strdup(element->type_name);
        }
        if (element && (element->base == TYPE_FUNC || is_array_type(element))) {
            if (expr->type_info) free_type_info(expr->type_info);
            expr->type_info = clone_type_info(element);
        }
    }
    if (index_expr->array->data_type == TYPE_STATIC_ARRAY &&
        index_expr->array->type == EXPR_VARIABLE &&
        index_expr->array->as.variable.name) {
        Symbol* array_sym = lookup_symbol(analyzer->symbols,
                                           index_expr->array->as.variable.name);
        if (array_sym && array_sym->array_type_info &&
            array_sym->array_type_info->element_type)
            expr->data_type = array_sym->array_type_info->element_type->base;
        if (!analyzer->in_lvalue && array_sym &&
            array_sym->kind == SYMBOL_VARIABLE && !array_sym->is_initialized) {
            int n = sema_static_array_track_len(array_sym);
            int64_t k = 0;
            bool written = false;
            if (n > 0 && sema_literal_index(index_expr->index, &k) && k >= 0 && k < n)
                written = sema_static_array_elem_set(array_sym, (int)k);
            if (!written) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Use of possibly uninitialized array element '%s'",
                         index_expr->array->as.variable.name);
                report_semantic_error(expr->line, expr->column, msg);
                expr->data_type = TYPE_ERROR;
            }
        }
    }
}

static void analyze_array_literal_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    ArrayLiteralExpr* array_literal = &expr->as.array_literal;
    DataType element_type = TYPE_I32;  // Default element type
    for (int i = 0; i < array_literal->element_count; i++) {
        sema_analyze_expr(analyzer, array_literal->elements[i]);
        sema_check_closure_stays(analyzer, array_literal->elements[i],
                                 "Storing a capturing closure");
        if (i == 0) {
            element_type = array_literal->elements[i]->data_type;
        } else if (array_literal->elements[i]->data_type != TYPE_ERROR &&
                   element_type != TYPE_ERROR &&
                   !types_compatible(array_literal->elements[i]->data_type, element_type)) {
            report_type_error(array_literal->elements[i]->line, array_literal->elements[i]->column,
                              "Array elements must have compatible types");
        } else if (element_type == TYPE_CLASS) {
            TypeInfo* first = sema_expression_type_info(array_literal->elements[0]);
            (void)sema_check_value_type(analyzer, array_literal->elements[i], first);
            free_type_info(first);
        }
    }
    array_literal->element_type = element_type;
    if (expr->type_info) free_type_info(expr->type_info);
    expr->type_info = create_parameterized_type(TYPE_ARRAY,
        array_literal->element_count > 0 ? sema_expression_type_info(array_literal->elements[0])
                                         : create_type_info(element_type));
    expr->data_type = TYPE_CLASS;
    if (expr->class_name) free(expr->class_name);
    expr->class_name = strdup("Array");
}

static void analyze_generic_inst_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    Symbol* symbol = lookup_symbol(analyzer->symbols, expr->as.generic_inst.base_name);
    if (symbol && symbol->kind == SYMBOL_FUNCTION) {
        expr->data_type = TYPE_FUNC;
        if (expr->type_info) {
            free_type_info(expr->type_info);
        }
        expr->type_info = sema_symbol_function_type(symbol);
    } else {
        expr->data_type = TYPE_CLASS;
        if (expr->class_name) {
            free(expr->class_name);
        }
        expr->class_name = strdup(expr->as.generic_inst.base_name);
    }
}

static void analyze_await_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    if (!analyzer->in_async_function) {
        report_semantic_error(expr->line, expr->column, "'await' expression outside of async function");
        expr->data_type = TYPE_ERROR;
        return;
    }

    sema_analyze_expr(analyzer, expr->as.await_expr.expression);

    // Check if the expression returns a Future
    // For now, we'll be lenient and allow awaiting anything,
    // but ideally we check if expression->data_type == TYPE_FUTURE.

    // If it's a future, the result of await is the element type of the future.
    if (expr->type_info) {
        free_type_info(expr->type_info);
        expr->type_info = NULL;
    }

    if (expr->as.await_expr.expression->data_type == TYPE_FUTURE) {
        if (expr->as.await_expr.expression->type_info && expr->as.await_expr.expression->type_info->element_type) {
            expr->data_type = expr->as.await_expr.expression->type_info->element_type->base;
            expr->type_info = clone_type_info(
                expr->as.await_expr.expression->type_info->element_type);
        } else {
            expr->data_type = TYPE_VOID; // Default for Future<Void>
        }
    } else {
        // If not a future, just pass through (auto-wrap synchronous values?)
        // Many languages allow 'await 5' -> 5.
        expr->data_type = expr->as.await_expr.expression->data_type;
        expr->type_info = clone_type_info(
            expr->as.await_expr.expression->type_info);
    }
}

void sema_analyze_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    if (!expr) {
        return;
    }

    (void)sema_reject_unsupported_integer_type(expr->data_type, expr->line, expr->column);
    (void)sema_reject_unsupported_type_info(expr->type_info, expr->line, expr->column);

    switch (expr->type) {
        case EXPR_BINARY:
            analyze_binary_expr(analyzer, expr);
            break;
        case EXPR_UNARY:
            analyze_unary_expr(analyzer, expr);
            break;
        case EXPR_LITERAL:
            // Type already set during parsing
            break;
        case EXPR_VARIABLE:
            analyze_variable_expr(analyzer, expr);
            /* After reading it, and wherever the value goes. The name of an enum
             * value has become a literal by now. */
            if (expr->type == EXPR_VARIABLE && expr->as.variable.is_move)
                mark_moved(&analyzer->memory->ownership, expr->as.variable.name, expr->line);
            break;
        case EXPR_CALL:
            sema_analyze_call_expr(analyzer, expr);
            break;
        case EXPR_MEMBER_ACCESS:
            sema_analyze_member_access_expr(analyzer, expr);
            break;
        case EXPR_STATIC_ACCESS:
            sema_analyze_static_access_expr(analyzer, expr);
            break;
        case EXPR_THIS:
            sema_analyze_this_expr(analyzer, expr);
            sema_require_constructed(analyzer, expr->line, expr->column,
                                     "when the object is used as a whole");
            break;
        case EXPR_SUPER:
            sema_analyze_super_expr(analyzer, expr);
            break;
        case EXPR_NEW:
            sema_analyze_new_expr(analyzer, expr);
            break;
        case EXPR_INDEX:
            analyze_index_expr(analyzer, expr);
            break;
        case EXPR_LAMBDA:
            sema_analyze_lambda_expr(analyzer, expr);
            break;
        case EXPR_GENERIC_INST:
            analyze_generic_inst_expr(analyzer, expr);
            break;
        case EXPR_AWAIT:
            analyze_await_expr(analyzer, expr);
            break;
        case EXPR_ARRAY_LITERAL:
            analyze_array_literal_expr(analyzer, expr);
            break;
        case EXPR_MATCH:
            sema_analyze_match_expr(analyzer, expr);
            break;
    }
}
