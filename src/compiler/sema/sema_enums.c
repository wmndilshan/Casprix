/* Enum declarations and values.
 *
 * An enum whose variants carry nothing is an integer. As soon as one variant
 * has a payload, the enum is a class with a tag, and every variant a subclass
 * "Enum.Variant" that adds its values as fields. A value is an object of the
 * subclass, so layout, reference counting and cycle collection are those of
 * classes: an object has room for, and owns, exactly the values of its own
 * variant. Nothing can assign the tag or a payload after creation. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"

static void enum_error(const Stmt* stmt, const char* format, const char* a, const char* b) {
    char msg[512];
    snprintf(msg, sizeof(msg), format, a, b);
    report_semantic_error(stmt->line, stmt->column, msg);
}

ClassSymbol* sema_variant_class(SemanticAnalyzer* analyzer, const ClassSymbol* type,
                                const char* variant) {
    size_t length = strlen(type->name) + strlen(variant) + 2;
    char* name = ALLOCATE(char, length);
    ClassSymbol* cls;
    snprintf(name, length, "%s.%s", type->name, variant);
    cls = lookup_class(analyzer->symbols, name);
    free(name);
    return cls;
}

/* The class "Enum.Variant". */
static void register_variant(SemanticAnalyzer* analyzer, const ClassSymbol* type,
                             const EnumVariant* variant, int index) {
    size_t length = strlen(type->name) + strlen(variant->name) + 2;
    char* name = ALLOCATE(char, length);
    snprintf(name, length, "%s.%s", type->name, variant->name);
    if (add_class(analyzer->symbols, name, type->name, analyzer->scope_depth)) {
        ClassSymbol* cls = lookup_class(analyzer->symbols, name);
        cls->is_variant = true;
        cls->variant_index = index;
        for (int i = 0; i < variant->payload_count; i++) {
            const FieldDecl* field = &variant->payload[i];
            if (add_field_to_class(cls, field->name, field->type, field->class_name, false,
                                   ACCESS_PUBLIC, false, false))
                cls->fields[cls->field_count - 1].type_info = field->type_info;
        }
    }
    free(name);
}

/* The short name of a variant of a plain enum is a constant of the module. */
static void register_constant(SemanticAnalyzer* analyzer, ClassSymbol* type,
                              const EnumVariant* variant, const Stmt* stmt) {
    Symbol* symbol;
    if (!add_symbol(analyzer->symbols, variant->name, SYMBOL_VARIABLE, TYPE_CLASS,
                    analyzer->scope_depth)) {
        enum_error(stmt, "Enum variant '%s' conflicts with another declaration%s",
                   variant->name, "");
        return;
    }
    symbol = lookup_symbol(analyzer->symbols, variant->name);
    symbol->is_initialized = true;
    symbol->is_mutable = false;
    symbol->is_const = true;
    symbol->is_enum_variant = true;
    symbol->const_int_value = variant->tag_value;
    symbol->enum_name = strdup(type->name);
    symbol->class_info = type;
}

/* Pass 1. Enums share the namespace of classes, so a collision is found here
 * whatever the order of the declarations. */
void sema_preregister_enum(SemanticAnalyzer* analyzer, Stmt* stmt) {
    EnumStmt* decl = &stmt->as.enum_stmt;
    bool has_payloads = false;
    ClassSymbol* type;

    if (!add_class(analyzer->symbols, decl->name, NULL, analyzer->scope_depth)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Enum '%s' already declared", decl->name);
        report_type_error(stmt->line, stmt->column, msg);
        return;
    }
    type = lookup_class(analyzer->symbols, decl->name);
    for (int i = 0; i < decl->variant_count; i++) {
        if (decl->variants[i].tag_value < 0) decl->variants[i].tag_value = i;
        if (decl->variants[i].payload_count > 0) has_payloads = true;
    }
    type->has_payloads = has_payloads;
    type->is_enum = !has_payloads;
    type->is_template = decl->type_param_count > 0;
    type->template_name = decl->template_name;
    type->enum_variant_count = decl->variant_count;
    if (decl->variant_count > 0) type->enum_variants = ALLOCATE(char*, decl->variant_count);
    for (int i = 0; i < decl->variant_count; i++)
        type->enum_variants[i] = strdup(decl->variants[i].name);
    if (decl->type_param_count > 0) return; /* a template has no values */

    if (has_payloads)
        add_field_to_class(type, ENUM_TAG_FIELD, TYPE_I64, NULL, false, ACCESS_PUBLIC, true, false);
    for (int i = 0; i < decl->variant_count; i++) {
        if (has_payloads) register_variant(analyzer, type, &decl->variants[i], i);
        /* Instances of one template would all claim the same names. */
        else if (!decl->template_name)
            register_constant(analyzer, type, &decl->variants[i], stmt);
    }
}

static bool can_be_payload(DataType type) {
    switch (type) {
        case TYPE_BOOL: case TYPE_CHAR: case TYPE_STRING: case TYPE_STRBUF:
        case TYPE_CLASS: case TYPE_ARRAY: case TYPE_FUNC: case TYPE_PTR: case TYPE_RAWPTR:
        case TYPE_F32: case TYPE_F64:
            return true;
        default:
            return type_is_integer(type);
    }
}

static void check_payload(SemanticAnalyzer* analyzer, const Stmt* stmt,
                          const EnumVariant* variant) {
    char where[300];
    snprintf(where, sizeof(where), "variant '%s' in enum '%s'", variant->name,
             stmt->as.enum_stmt.name);
    for (int i = 0; i < variant->payload_count; i++) {
        const FieldDecl* field = &variant->payload[i];
        for (int j = 0; j < i; j++)
            if (strcmp(variant->payload[j].name, field->name) == 0)
                enum_error(stmt, "Duplicate name '%s' in payload of %s", field->name, where);
        if (sema_reject_unsupported_integer_type(field->type, stmt->line, stmt->column) ||
            sema_reject_unsupported_type_info(field->type_info, stmt->line, stmt->column))
            continue;
        if (!can_be_payload(field->type))
            enum_error(stmt, "A value of type %s cannot be in the payload of %s",
                       datatype_to_string(field->type), where);
        else if (field->type == TYPE_CLASS && field->class_name &&
                 strcmp(field->class_name, "Array") != 0 &&
                 !lookup_class(analyzer->symbols, field->class_name))
            enum_error(stmt, "Undefined type '%s' in payload of %s", field->class_name, where);
    }
}

void sema_analyze_enum_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    const EnumStmt* decl = &stmt->as.enum_stmt;
    for (int i = 0; i < decl->variant_count; i++) {
        for (int j = 0; j < i; j++) {
            if (strcmp(decl->variants[j].name, decl->variants[i].name) != 0) continue;
            enum_error(stmt, "Duplicate variant '%s' in enum '%s'", decl->variants[i].name,
                       decl->name);
            break;
        }
        if (decl->type_param_count == 0) check_payload(analyzer, stmt, &decl->variants[i]);
    }
}

/* Turns `expr`, in whichever way it names the variant, into the object
 * creation that makes one. Takes over `arguments`. */
void sema_make_variant(Expr* expr, const ClassSymbol* variant, Expr** arguments, int arg_count) {
    char** names = ALLOCATE(char*, arg_count + 1);
    for (int i = 0; i < arg_count; i++)
        names[i] = strdup(i < variant->field_count ? variant->fields[i].name : "");
    memset(&expr->as, 0, sizeof(expr->as));
    expr->type = EXPR_NEW;
    expr->as.new_expr.class_name = strdup(variant->name);
    expr->as.new_expr.arguments = arguments;
    expr->as.new_expr.arg_count = arg_count;
    expr->as.new_expr.ctor_index = -1;
    expr->as.new_expr.field_names = names;
}

bool sema_check_variant_arity(const Expr* expr, const ClassSymbol* variant, int arg_count) {
    char msg[320];
    if (arg_count == variant->field_count) return true;
    snprintf(msg, sizeof(msg), "'%s' takes %d value(s), got %d", variant->name,
             variant->field_count, arg_count);
    report_semantic_error(expr->line, expr->column, msg);
    return false;
}

/* Enum.Variant(values) for an enum with payloads. */
void sema_analyze_variant_access(SemanticAnalyzer* analyzer, Expr* expr, ClassSymbol* type) {
    StaticAccessExpr access = expr->as.static_access;
    ClassSymbol* variant = sema_variant_class(analyzer, type, access.member_name);
    char msg[320];
    if (!variant) {
        bool is_template = type->field_count == 0; /* no tag */
        if (is_template && analyzer->in_template) {
            expr->data_type = TYPE_ERROR;
            return;
        }
        snprintf(msg, sizeof(msg), is_template
                 ? "'%s' is generic; write the type arguments, as in '%s<int>.%s'"
                 : "'%s': enum '%s' has no variant '%s'",
                 is_template ? type->name : access.member_name, type->name, access.member_name);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }
    if (!access.is_method_call && variant->field_count > 0) {
        (void)sema_check_variant_arity(expr, variant, 0);
        expr->data_type = TYPE_ERROR;
        return;
    }
    free(access.class_name);
    free(access.member_name);
    sema_make_variant(expr, variant, access.arguments, access.arg_count);
    sema_analyze_new_expr(analyzer, expr);
}
