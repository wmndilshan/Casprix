/* Types of expressions, function values and array elements. */
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"

bool sema_reject_unsupported_integer_type(DataType type, int line, int column) {
    if (type != TYPE_I128 && type != TYPE_U128) return false;
    char message[96];
    snprintf(message, sizeof(message), "Unsupported integer type '%s' (MIR supports integers through 64 bits)",
             type == TYPE_I128 ? "i128" : "u128");
    report_type_error(line, column, message);
    return true;
}

bool sema_reject_unsupported_type_info(const TypeInfo* info, int line, int column) {
    if (!info) return false;
    bool rejected = sema_reject_unsupported_integer_type(info->base, line, column);
    rejected |= sema_reject_unsupported_type_info(info->element_type, line, column);
    rejected |= sema_reject_unsupported_type_info(info->return_type, line, column);
    for (int i = 0; i < info->param_count; ++i)
        rejected |= sema_reject_unsupported_type_info(info->param_types ? info->param_types[i] : NULL, line, column);
    return rejected;
}

bool sema_report_template(SemanticAnalyzer* analyzer, const char* name, int line, int column) {
    char msg[320];
    if (analyzer->in_template) return false; /* its arguments may be open there */
    snprintf(msg, sizeof(msg), "'%s' is generic; write the type arguments, as in '%s<int>'",
             name, name);
    report_semantic_error(line, column, msg);
    return true;
}

bool sema_check_type_name(SemanticAnalyzer* analyzer, const char* name, int line, int column) {
    const ClassSymbol* cls;
    char msg[256];
    /* Array, StringView and the like are built in and have no class. */
    if (!name || strcmp(name, "Array") == 0 || strncmp(name, "String", 6) == 0) return true;
    cls = lookup_class(analyzer->symbols, name);
    if (cls) return !cls->is_template || !sema_report_template(analyzer, name, line, column);
    if (analyzer->in_template || lookup_trait(analyzer->symbols, name)) return true;
    snprintf(msg, sizeof(msg), "Undefined type '%s'", name);
    report_semantic_error(line, column, msg);
    return false;
}

// Determine the result type of a binary operation between two numeric types
// Uses promotion rules: wider type wins, float > int, signed > unsigned at same width
DataType sema_get_result_type(DataType t1, DataType t2) {
    // String concatenation
    if (t1 == TYPE_STRING && t2 == TYPE_STRING) return TYPE_STRING;

    // If either is a float, result is the wider float
    if (type_is_float(t1) || type_is_float(t2)) {
        if (t1 == TYPE_F64 || t2 == TYPE_F64) return TYPE_F64;
        if (t1 == TYPE_F32 || t2 == TYPE_F32) return TYPE_F32;
        if (t1 == TYPE_F16 || t2 == TYPE_F16) return TYPE_F16;
        if (t1 == TYPE_BF16 || t2 == TYPE_BF16) return TYPE_BF16;
        return TYPE_F64;
    }

    // Both are integers - use the wider type
    if (type_is_integer(t1) && type_is_integer(t2)) {
        // Get the byte sizes
        int s1 = type_size_bytes(t1);
        int s2 = type_size_bytes(t2);
        if (s1 >= s2) return t1;
        return t2;
    }

    return TYPE_ERROR;
}

bool sema_dyn_packable_type(DataType type) {
    return type == TYPE_DYN ||
           type == TYPE_CLASS ||
           type == TYPE_STRING ||
           type == TYPE_PTR ||
           type == TYPE_RAWPTR ||
           type == TYPE_REF ||
           type == TYPE_FUNC;
}

static TypeInfo* build_function_type_info(DataType* param_types, int param_count,
                                          DataType return_type) {
    TypeInfo* info = create_type_info(TYPE_FUNC);
    info->param_count = param_count;
    if (param_count > 0) {
        info->param_types = ALLOCATE(TypeInfo*, param_count);
        for (int i = 0; i < param_count; i++) {
            info->param_types[i] = create_type_info(param_types[i]);
        }
    }
    info->return_type = create_type_info(return_type);
    return info;
}

/* Preserve richer return metadata, including concrete class names and nested
 * callable signatures, instead of reducing every return to a flat DataType. */
static TypeInfo* build_function_type_info_ex(DataType* param_types, int param_count,
                                             DataType return_type,
                                             const TypeInfo* rich_return) {
    TypeInfo* info = build_function_type_info(param_types, param_count, return_type);
    if (rich_return) {
        if (info->return_type) free_type_info(info->return_type);
        info->return_type = clone_type_info((TypeInfo*)rich_return);
    }
    return info;
}

/* Full type of a declared parameter, including class name or signature. */
static TypeInfo* parameter_type_info(const Parameter* param) {
    if (param->type_info) return clone_type_info(param->type_info);
    if (param->class_name) return create_named_type(param->type, param->class_name);
    return create_type_info(param->type);
}

/* The type of a function with these parameters. Takes ownership of
 * `return_type`; the caller owns the result. */
TypeInfo* sema_function_type(const Parameter* params, int param_count, TypeInfo* return_type) {
    TypeInfo* info = create_type_info(TYPE_FUNC);
    info->param_count = param_count;
    if (param_count > 0) {
        info->param_types = ALLOCATE(TypeInfo*, param_count);
        for (int i = 0; i < param_count; i++)
            info->param_types[i] = parameter_type_info(&params[i]);
    }
    info->return_type = return_type;
    return info;
}

/* The signature of a function symbol or function-typed binding. Caller frees. */
TypeInfo* sema_symbol_function_type(const Symbol* symbol) {
    if (symbol->fn_type) return clone_type_info(symbol->fn_type);
    return build_function_type_info_ex(symbol->param_types, symbol->param_count,
                                       symbol->return_type, symbol->return_type_info);
}

/* Give a function-typed binding its signature, so a call through it is checked
 * against the declared parameters and return type. */
void sema_apply_fn_signature_to_symbol(Symbol* symbol, const TypeInfo* fn_info) {
    TypeInfo* copy;
    if (!symbol || !fn_info || fn_info->base != TYPE_FUNC) return;

    copy = clone_type_info(fn_info); /* `fn_info` may belong to `symbol` */
    if (symbol->fn_type) free_type_info(symbol->fn_type);
    symbol->fn_type = copy;
    symbol->return_type_info = copy->return_type;
    symbol->return_type = copy->return_type ? copy->return_type->base : TYPE_VOID;

    free(symbol->param_types);
    symbol->param_types = NULL;
    symbol->param_count = copy->param_count;
    if (copy->param_count > 0) {
        symbol->param_types = ALLOCATE(DataType, copy->param_count);
        for (int i = 0; i < copy->param_count; i++)
            symbol->param_types[i] = copy->param_types && copy->param_types[i]
                ? copy->param_types[i]->base : TYPE_ERROR;
    }
}

/* Records what callers need to know about a declared function. */
void sema_record_function_signature(Symbol* symbol, const FunctionStmt* func) {
    if (!symbol || symbol->kind != SYMBOL_FUNCTION) return;
    if (func->return_type_info) symbol->return_type_info = func->return_type_info;
    if (!symbol->fn_type)
        symbol->fn_type = sema_function_type(
            func->parameters, func->param_count,
            func->return_type_info ? clone_type_info(func->return_type_info)
                                   : create_type_info(func->return_type));
    if (func->param_count > 0 && !symbol->param_ownerships) {
        symbol->param_ownerships = ALLOCATE(OwnershipMode, func->param_count);
        for (int i = 0; i < func->param_count; i++)
            symbol->param_ownerships[i] = func->parameters[i].ownership;
    }
}

/* Function values are called through their static signature, so two function
 * types are interchangeable only when every parameter and the result agree. */
static bool function_types_match(const TypeInfo* from, const TypeInfo* to) {
    if (!from || !to) return true; /* not known statically; checked at the call */
    if (from->base != to->base) return false;
    if (from->base == TYPE_CLASS)
        return !from->type_name || !to->type_name ||
               strcmp(from->type_name, to->type_name) == 0;
    if (from->base != TYPE_FUNC) return true;
    if (from->param_count != to->param_count) return false;
    for (int i = 0; i < from->param_count; i++)
        if (!function_types_match(from->param_types[i], to->param_types[i])) return false;
    return function_types_match(from->return_type, to->return_type);
}

/* Reports a function value whose signature differs from its destination. */
static bool check_function_value(const Expr* value, const TypeInfo* target) {
    if (!value || value->data_type != TYPE_FUNC || !target || target->base != TYPE_FUNC ||
        function_types_match(value->type_info, target))
        return true;
    report_type_error(value->line, value->column,
                      "Function value has a different signature than its destination");
    return false;
}

/* The element type of an array or slice expression, or NULL when nothing says
 * what it holds (a plain `Array`), which means int. Borrowed. */
const TypeInfo* sema_array_element_info(SemanticAnalyzer* analyzer, const Expr* array) {
    if (!array) return NULL;
    if (array->type == EXPR_ARRAY_LITERAL)
        return array->type_info ? array->type_info->element_type : NULL;
    if (array->type == EXPR_INDEX && array->data_type == TYPE_SLICE)
        return sema_array_element_info(analyzer, array->as.index.array);
    if (array->type == EXPR_VARIABLE && array->as.variable.name) {
        Symbol* sym = lookup_symbol(analyzer->symbols, array->as.variable.name);
        if (!sym) return NULL;
        if (sym->type == TYPE_STATIC_ARRAY)
            return sym->array_type_info ? sym->array_type_info->element_type : NULL;
        return sym->heap_elem_info;
    }
    if (array->data_type == TYPE_STATIC_ARRAY)
        return array->type_info ? array->type_info->element_type : NULL;
    return array_type_element(array->type_info);
}

/* The declared type of a fixed array: a variable, a field or a checked literal. */
static const TypeInfo* static_array_type(SemanticAnalyzer* analyzer, const Expr* value) {
    const Symbol* symbol = value->type == EXPR_VARIABLE
        ? lookup_symbol(analyzer->symbols, value->as.variable.name) : NULL;
    return symbol ? symbol->array_type_info : value->type_info;
}

/* Managed arrays are packed, so reading one with another element type would use
 * the wrong stride. */
static bool same_element_type(const TypeInfo* a, const TypeInfo* b) {
    DataType x = a ? a->base : TYPE_INT;
    DataType y = b ? b->base : TYPE_INT;
    if (is_array_type(a) && is_array_type(b))
        return same_element_type(a->element_type, b->element_type);
    if (x != y) return type_int_rank(x) >= 0 && type_int_rank(x) == type_int_rank(y) &&
                       type_is_unsigned(x) == type_is_unsigned(y);
    if (x == TYPE_CLASS)
        return !a->type_name || !b->type_name || strcmp(a->type_name, b->type_name) == 0;
    return x != TYPE_FUNC || function_types_match(a, b);
}

/* An array literal takes the declared element type when only the width of its
 * integers differs, or when it is empty. */
static void adopt_element_type(Expr* value, const TypeInfo* element) {
    ArrayLiteralExpr* literal = &value->as.array_literal;
    if (value->type != EXPR_ARRAY_LITERAL || !element || !value->type_info) return;
    if (literal->element_count > 0 &&
        (!type_is_integer(literal->element_type) || !type_is_integer(element->base)))
        return;
    for (int i = 0; i < literal->element_count; i++)
        if (!types_compatible(literal->elements[i]->data_type, element->base)) return;
    literal->element_type = element->base;
    free_type_info(value->type_info);
    value->type_info = create_parameterized_type(TYPE_ARRAY, clone_type_info(element));
}

static bool is_array_value(const Expr* value) {
    return value->data_type == TYPE_ARRAY ||
           (value->data_type == TYPE_CLASS && value->class_name &&
            strcmp(value->class_name, "Array") == 0);
}

/* Checks what base types alone do not say: the class of an object, the
 * elements of an array and the signature of a function value. Compiled code
 * relies on all three for its memory layout. */
bool sema_check_value_type(SemanticAnalyzer* analyzer, Expr* value, const TypeInfo* target) {
    char msg[256];
    if (!value || value->data_type == TYPE_ERROR || !target) return true;
    if (target->base == TYPE_FUNC) return check_function_value(value, target);

    if (target->base == TYPE_STATIC_ARRAY && value->data_type == TYPE_STATIC_ARRAY) {
        const TypeInfo* from = static_array_type(analyzer, value);
        if (!from || !from->element_type || !target->element_type ||
            (from->static_size == target->static_size &&
             from->element_type->base == target->element_type->base))
            return true;
        snprintf(msg, sizeof(msg), "Expected [%s; %d], got [%s; %d]",
                 datatype_to_string(target->element_type->base), target->static_size,
                 datatype_to_string(from->element_type->base), from->static_size);
        report_type_error(value->line, value->column, msg);
        return false;
    }

    if (is_array_type(target) || (target->base == TYPE_SLICE && value->data_type == TYPE_SLICE)) {
        if (target->base != TYPE_SLICE && !is_array_value(value)) {
            if (value->data_type != TYPE_CLASS || !value->class_name ||
                !lookup_class(analyzer->symbols, value->class_name))
                return true;
            snprintf(msg, sizeof(msg), "Expected an array, got '%s'", value->class_name);
        } else {
            const TypeInfo* from;
            adopt_element_type(value, target->element_type);
            from = sema_array_element_info(analyzer, value);
            if (!analyzer->mir_backend || same_element_type(from, target->element_type))
                return true;
            snprintf(msg, sizeof(msg), "Array element type mismatch (expected %s, got %s)",
                     datatype_to_string(target->element_type ? target->element_type->base : TYPE_INT),
                     datatype_to_string(from ? from->base : TYPE_INT));
        }
        report_type_error(value->line, value->column, msg);
        return false;
    }

    if (target->base == TYPE_CLASS && target->type_name && value->data_type == TYPE_CLASS &&
        value->class_name && strcmp(value->class_name, target->type_name) != 0) {
        ClassSymbol* to = lookup_class(analyzer->symbols, target->type_name);
        /* Traits and generic parameters have their own rules. */
        if (!to ||
            is_subclass_of(lookup_class(analyzer->symbols, value->class_name), to))
            return true;
        snprintf(msg, sizeof(msg), "Expected '%s', got '%s'", target->type_name, value->class_name);
        report_type_error(value->line, value->column, msg);
        return false;
    }
    return true;
}

/* Records on `symbol` what the array or slice `value` holds. */
void sema_bind_array_element(SemanticAnalyzer* analyzer, Symbol* symbol, const Expr* value) {
    const TypeInfo* element = sema_array_element_info(analyzer, value);
    TypeInfo* copy;
    if (!element) return;
    copy = clone_type_info(element); /* `element` may belong to `symbol` itself */
    if (symbol->heap_elem_info) free_type_info(symbol->heap_elem_info);
    symbol->heap_elem_info = copy;
    symbol->has_heap_array_elem_type = true;
    symbol->heap_array_elem_type = element->base;
}

/* Gives a binding or expression of element type its class or signature. */
void sema_apply_element_to_symbol(SemanticAnalyzer* analyzer, Symbol* symbol,
                                  const TypeInfo* element) {
    if (!symbol || !element) return;
    if (element->base == TYPE_CLASS && element->type_name)
        symbol->class_info = lookup_class(analyzer->symbols, element->type_name);
    else if (element->base == TYPE_FUNC)
        sema_apply_fn_signature_to_symbol(symbol, element);
    if (is_array_type(element))
        sema_declare_array_element(symbol, element->type_name, element);
}

/* TypeInfo describing the value of an analyzed expression. Caller frees. */
TypeInfo* sema_expression_type_info(const Expr* expr) {
    if (expr->type_info &&
        (expr->type_info->base == TYPE_FUNC || is_array_type(expr->type_info)))
        return clone_type_info(expr->type_info);
    if (expr->data_type == TYPE_CLASS && expr->class_name)
        return create_named_type(TYPE_CLASS, expr->class_name);
    return create_type_info(expr->data_type);
}

/* A binding declared as an array or slice holds the declared elements, or int. */
void sema_declare_array_element(Symbol* symbol, const char* class_name, const TypeInfo* type) {
    const TypeInfo* element = type && type->base == TYPE_SLICE ? type->element_type
                                                               : array_type_element(type);
    if (!element && symbol->type != TYPE_ARRAY && symbol->type != TYPE_SLICE &&
        !(symbol->type == TYPE_CLASS && class_name && strcmp(class_name, "Array") == 0))
        return;
    if (symbol->heap_elem_info) free_type_info(symbol->heap_elem_info);
    symbol->heap_elem_info = element ? clone_type_info(element) : create_type_info(TYPE_INT);
    symbol->has_heap_array_elem_type = true;
    symbol->heap_array_elem_type = symbol->heap_elem_info->base;
}

/* A method that returns a function value also has to say how to call it. */
void sema_set_function_result_type(Expr* expr, const MethodSymbol* method) {
    if (method->return_type != TYPE_FUNC || !method->fn_type) return;
    if (expr->type_info) free_type_info(expr->type_info);
    expr->type_info = clone_type_info(method->fn_type->return_type);
}

/* An array literal written to a stack array takes the declared type once its
 * length has been checked. */
void sema_coerce_static_array_literal(const TypeInfo* declared, Expr* value) {
    if (value->type != EXPR_ARRAY_LITERAL) return;
    int actual = value->as.array_literal.element_count;
    int expected = declared ? declared->static_size : -1;
    if (expected >= 0 && actual != expected) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Static array length mismatch (expected %d, got %d)",
                 expected, actual);
        report_type_error(value->line, value->column, msg);
    }
    if (declared && declared->element_type && actual > 0) {
        for (int i = 0; i < actual; i++) {
            Expr* elem = value->as.array_literal.elements[i];
            if (elem->data_type != TYPE_ERROR &&
                !types_compatible(elem->data_type, declared->element_type->base))
                report_type_error(elem->line, elem->column,
                                  "Static array element type mismatch");
        }
    }
    value->data_type = TYPE_STATIC_ARRAY;
    if (declared) {
        if (value->type_info) free_type_info(value->type_info);
        value->type_info = clone_type_info(declared);
    }
}

void sema_check_assigned_type(SemanticAnalyzer* analyzer, const Expr* target, Expr* value) {
    TypeInfo* declared = NULL;
    if (target->data_type == TYPE_CLASS && target->class_name && !is_array_value(target)) {
        declared = create_named_type(TYPE_CLASS, target->class_name);
    } else if (is_array_value(target)) {
        const TypeInfo* element = sema_array_element_info(analyzer, target);
        declared = create_parameterized_type(TYPE_ARRAY,
            element ? clone_type_info(element) : create_type_info(TYPE_INT));
    } else if (target->data_type == TYPE_STATIC_ARRAY && static_array_type(analyzer, target)) {
        declared = clone_type_info(static_array_type(analyzer, target));
        sema_coerce_static_array_literal(declared, value);
    } else if (target->data_type == TYPE_FUNC && target->type_info) {
        declared = clone_type_info(target->type_info);
    }
    if (!declared) return;
    sema_check_value_type(analyzer, value, declared);
    free_type_info(declared);
}

/* Numbers, booleans, strings and enum values have a printed form. */
bool sema_is_printable(SemanticAnalyzer* analyzer, const Expr* expr) {
    switch (expr->data_type) {
        case TYPE_CLASS: {
            const ClassSymbol* cls = expr->class_name
                ? lookup_class(analyzer->symbols, expr->class_name) : NULL;
            return cls && cls->is_enum;
        }
        case TYPE_ARRAY:
        case TYPE_STATIC_ARRAY:
        case TYPE_SLICE:
        case TYPE_FUNC:
        case TYPE_VOID:
            return false;
        default:
            return true;
    }
}

/* A range runs over int, or over a bound's type when that is wider. */
DataType sema_range_element_type(const Expr* iterable) {
    DataType bounds[2];
    if (iterable->type != EXPR_BINARY) return TYPE_INT;
    bounds[0] = iterable->as.binary.left->data_type;
    bounds[1] = iterable->as.binary.right->data_type;
    for (int i = 0; i < 2; i++)
        if (type_int_rank(bounds[i]) > type_int_rank(TYPE_INT)) return bounds[i];
    return TYPE_INT;
}
