/* Members of objects and classes: lookup, access control, this and super. */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"
#include "compiler/sema/sema_strbuf.h"

bool sema_is_module_alias(const SemanticAnalyzer* analyzer, const char* name) {
    if (!analyzer || !name) return false;
    for (int i = 0; i < analyzer->module_alias_count; i++) {
        if (strcmp(analyzer->module_aliases[i], name) == 0) return true;
    }
    return false;
}

// Check if access to a member is allowed based on access modifier
bool sema_can_access_member(SemanticAnalyzer* analyzer, ClassSymbol* target_class,
                            AccessModifier access, int line, int col, const char* member_name) {
    // Public members are always accessible
    if (access == ACCESS_PUBLIC) {
        return true;
    }

    // If not in a class context, can only access public members
    if (!analyzer->current_class) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                "Cannot access %s member '%s' from outside a class",
                access == ACCESS_PRIVATE ? "private" : "protected", member_name);
        report_semantic_error(line, col, msg);
        return false;
    }

    // Private members can only be accessed from the same class
    if (access == ACCESS_PRIVATE) {
        if (analyzer->current_class != target_class) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                    "Cannot access private member '%s' of class '%s' from class '%s'",
                    member_name, target_class->name, analyzer->current_class->name);
            report_semantic_error(line, col, msg);
            return false;
        }
        return true;
    }

    // Protected members can be accessed from same class or derived classes
    if (access == ACCESS_PROTECTED) {
        if (analyzer->current_class == target_class ||
            is_subclass_of(analyzer->current_class, target_class)) {
            return true;
        }

        char msg[256];
        snprintf(msg, sizeof(msg),
                "Cannot access protected member '%s' of class '%s' from unrelated class '%s'",
                member_name, target_class->name, analyzer->current_class->name);
        report_semantic_error(line, col, msg);
        return false;
    }

    return true;
}

void sema_analyze_this_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    if (!analyzer->current_class) {
        report_semantic_error(expr->line, expr->column,
            "'this' can only be used inside a class method");
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Check if we're in a static method
    if (analyzer->current_method && analyzer->current_method->is_static) {
        report_semantic_error(expr->line, expr->column,
            "'this' cannot be used in static methods");
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Set the class name in the this expression
    expr->as.this_expr.class_name = strdup(analyzer->current_class->name);
    expr->data_type = TYPE_CLASS;
}

static FieldSymbol* find_field_with_owner(ClassSymbol* class_sym, const char* name,
                                          ClassSymbol** owner_out);

static void set_field_type(SemanticAnalyzer* analyzer, Expr* expr, ClassSymbol* cls,
                           const FieldSymbol* field) {
    if (!sema_can_access_member(analyzer, cls, field->access, expr->line, expr->column,
                                field->name)) {
        expr->data_type = TYPE_ERROR;
        return;
    }
    expr->data_type = field->type;
    if (field->type_info &&
        (field->type_info->base == TYPE_FUNC || field->type == TYPE_STATIC_ARRAY ||
         is_array_type(field->type_info))) {
        if (expr->type_info) free_type_info(expr->type_info);
        expr->type_info = clone_type_info(field->type_info);
    }
    if (field->type == TYPE_CLASS && field->class_name) {
        free(expr->class_name);
        expr->class_name = strdup(field->class_name);
    }
}

void sema_analyze_super_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    SuperExpr* super_expr = &expr->as.super_expr;

    // Check if Super is used inside a class
    if (!analyzer->current_class) {
        report_semantic_error(expr->line, expr->column,
            "'Super' can only be used inside a class method");
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Check if we're in a static method
    if (analyzer->current_method && analyzer->current_method->is_static) {
        report_semantic_error(expr->line, expr->column,
            "'Super' cannot be used in static methods");
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Check if current class has a parent
    if (!analyzer->current_class->parent_class ||
        strlen(analyzer->current_class->parent_class) == 0) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Class '%s' has no parent class",
                analyzer->current_class->name);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Look up parent class
    ClassSymbol* parent_class = lookup_class(analyzer->symbols,
                                            analyzer->current_class->parent_class);
    if (!parent_class) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Parent class '%s' not found",
                analyzer->current_class->parent_class);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Resolve member in parent class
    free(super_expr->owner_class);
    super_expr->owner_class = strdup(parent_class->name);
    if (super_expr->is_method_call) {
        // Look for method in parent class
        MethodSymbol* method = find_method(parent_class, super_expr->member_name);
        if (!method) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Method '%s' not found in parent class '%s'",
                    super_expr->member_name, parent_class->name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        if (!method->is_constructor)
            sema_require_constructed(analyzer, expr->line, expr->column,
                                     "when a method of the object is called");
        sema_analyze_method_call(analyzer, expr, parent_class, method, super_expr->arguments,
                                 super_expr->arg_count);
        if (method->is_constructor && !analyzer->memory->lambda_scope)
            sema_parent_constructed(analyzer, parent_class);
    } else {
        // Look for field in parent class
        FieldSymbol* field = find_field(parent_class, super_expr->member_name);
        if (!field) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Field '%s' not found in parent class '%s'",
                    super_expr->member_name, parent_class->name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        set_field_type(analyzer, expr, parent_class, field);
        if (!sema_check_field_read(analyzer, expr, field)) expr->data_type = TYPE_ERROR;
    }
}

void sema_analyze_member_access_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    MemberAccessExpr* member = &expr->as.member;
    ClassSymbol* class_sym = NULL;

    if (!member->object) {
        expr->data_type = TYPE_ERROR;
        return;
    }

    /* The module resolver currently merges imported declarations into one
     * symbol table.  An import alias therefore lowers to a qualified lookup
     * of the imported function while keeping normal object.member semantics
     * unchanged. */
    if (member->object->type == EXPR_VARIABLE &&
        sema_is_module_alias(analyzer, member->object->as.variable.name)) {
        if (!member->is_method_call) {
            report_semantic_error(expr->line, expr->column,
                "Module aliases currently support qualified function calls only");
            expr->data_type = TYPE_ERROR;
            return;
        }

        Symbol* target = lookup_symbol(analyzer->symbols, member->member_name);
        if (!target || target->kind != SYMBOL_FUNCTION) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Function '%s' is not available through module alias",
                     member->member_name ? member->member_name : "<unnamed>");
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        char* function_name = member->member_name;
        Expr* alias_object = member->object;
        Expr** arguments = member->arguments;
        int arg_count = member->arg_count;

        free_expr(alias_object);
        expr->type = EXPR_CALL;
        expr->as.call.callee = create_variable_expr(strdup(function_name),
                                                    expr->line, expr->column);
        expr->as.call.name = strdup(function_name);
        expr->as.call.arguments = arguments;
        expr->as.call.arg_count = arg_count;
        free(function_name);

        sema_analyze_call_expr(analyzer, expr);
        return;
    }

    /* Check for static access BEFORE analyzing the object
       This prevents error messages about undefined variables when the "variable" is actually a class name */

    // Check for static access BEFORE analyzing the object
    // This prevents error messages about undefined variables when the "variable" is actually a class name
    if (member->object->type == EXPR_VARIABLE) {
        VariableExpr* var = &member->object->as.variable;
        const Symbol* named = lookup_symbol(analyzer->symbols, var->name);
        /* A variable hides a class of the same name. */
        ClassSymbol* potential_class = named && (named->kind == SYMBOL_VARIABLE || named->kind == SYMBOL_PARAMETER)
            ? NULL : lookup_class(analyzer->symbols, var->name);

        if (potential_class) {
            // This is static member access: ClassName.staticMember
            // Convert to static access and analyze it
            const MemberAccessExpr old = *member;
            expr->type = EXPR_STATIC_ACCESS;
            expr->as.static_access.class_name = strdup(var->name);
            expr->as.static_access.member_name = old.member_name;
            expr->as.static_access.is_method_call = old.is_method_call;
            expr->as.static_access.arguments = old.arguments;
            expr->as.static_access.arg_count = old.arg_count;
            free_expr(old.object);

            // Analyze as static access
            sema_analyze_static_access_expr(analyzer, expr);
            return;
        }
    }

    // Analyze the object expression (always an rvalue read of the receiver)
    {
        bool saved_lvalue = analyzer->in_lvalue;
        analyzer->in_lvalue = false;
        /* Reaching a field through `this` does not use the object as a whole. */
        if (member->object->type == EXPR_THIS && !analyzer->memory->lambda_scope)
            sema_analyze_this_expr(analyzer, member->object);
        else
            sema_analyze_expr(analyzer, member->object);
        analyzer->in_lvalue = saved_lvalue;
    }

    if (member->object->data_type == TYPE_ERROR) {
        expr->data_type = TYPE_ERROR;
        return;
    }

    if (member->object->data_type == TYPE_STRBUF) {
        for (int i = 0; member->is_method_call && i < member->arg_count; i++)
            sema_analyze_expr(analyzer, member->arguments[i]);
        sema_check_strbuf_method(analyzer, &analyzer->memory->ownership, expr);
        return;
    }

    // Object must be a class type
    if (member->object->data_type != TYPE_CLASS) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Cannot access member of non-class type %s",
                datatype_to_string(member->object->data_type));
        report_type_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Get the class symbol - for 'this', use current class
    if (member->object->type == EXPR_THIS) {
        class_sym = analyzer->current_class;
    } else if (member->object->type != EXPR_VARIABLE) {
        // Any other receiver (obj.field, call(), array[i], new C()) carries its
        // class name from its own analysis.
        if (member->object->class_name) {
            class_sym = lookup_class(analyzer->symbols, member->object->class_name);
        }

        if (!class_sym) {
            report_semantic_error(expr->line, expr->column,
                "Cannot determine class type for member access");
            expr->data_type = TYPE_ERROR;
            return;
        }
    } else if (member->object->type == EXPR_VARIABLE) {
        // Variable access - already analyzed above, just look up the symbol
        VariableExpr* var = &member->object->as.variable;
        Symbol* var_symbol = lookup_symbol(analyzer->symbols, var->name);

        if (!var_symbol) {
            char msg[256];
            snprintf(msg, sizeof(msg), "'%s' is not a variable", var->name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        if (var_symbol->type != TYPE_CLASS) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Cannot access member '%s' on non-class type", member->member_name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        // Get the class info from the symbol
        class_sym = var_symbol->class_info;

        if (!class_sym) {
            // Class info not set - this can happen if the variable wasn't initialized with New
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Cannot determine class type for variable '%s'", var->name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }
    }

    if (!class_sym) {
        report_semantic_error(expr->line, expr->column,
            "Cannot determine class type for member access");
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Check if it's a method call
    if (member->is_method_call) {
        // Look up method
        MethodSymbol* method = find_method(class_sym, member->member_name);
        FieldSymbol* callable = method ? NULL : find_field(class_sym, member->member_name);
        if (callable && callable->type == TYPE_FUNC) {
            /* obj.callback(args) calls the function value held by the field. */
            Expr** arguments = member->arguments;
            int arg_count = member->arg_count;
            Expr* callee = create_member_access_expr(member->object, member->member_name,
                                                     false, NULL, 0, expr->line, expr->column);
            expr->type = EXPR_CALL;
            expr->as.call.callee = callee;
            expr->as.call.name = NULL;
            expr->as.call.arguments = arguments;
            expr->as.call.arg_count = arg_count;
            sema_analyze_call_expr(analyzer, expr);
            return;
        }
        if (!method) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Method '%s' not found in class '%s'",
                    member->member_name, class_sym->name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        sema_analyze_method_call(analyzer, expr, class_sym, method, member->arguments,
                                 member->arg_count);
        if (member->object->type == EXPR_THIS)
            sema_require_constructed(analyzer, expr->line, expr->column,
                                     "when a method of the object is called");
    } else {
        // Field access
        FieldSymbol* field = find_field(class_sym, member->member_name);
        if (!field) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Field '%s' not found in class '%s'",
                    member->member_name, class_sym->name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }
        if (field->is_static) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Field '%s' is static; use '%s.%s' instead of an object",
                     field->name, class_sym->name, field->name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        set_field_type(analyzer, expr, class_sym, field);
        if (member->object->type == EXPR_THIS && !sema_check_field_read(analyzer, expr, field))
            expr->data_type = TYPE_ERROR;
    }
}

void sema_analyze_static_access_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    StaticAccessExpr* static_access = &expr->as.static_access;

    // Look up the class
    ClassSymbol* class_sym = lookup_class(analyzer->symbols, static_access->class_name);
    if (!class_sym) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Unknown class '%s'", static_access->class_name);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    if (class_sym->has_payloads) {
        sema_analyze_variant_access(analyzer, expr, class_sym);
        return;
    }
    if (class_sym->is_enum && !static_access->is_method_call) {
        for (int i = 0; i < class_sym->enum_variant_count; i++) {
            if (strcmp(class_sym->enum_variants[i], static_access->member_name) == 0) {
                char* enum_name = strdup(class_sym->name);
                free(static_access->class_name);
                free(static_access->member_name);
                memset(&expr->as, 0, sizeof(expr->as));
                expr->type = EXPR_LITERAL;
                expr->as.literal.type = TYPE_I64;
                expr->as.literal.value.int_value = i;
                expr->data_type = TYPE_CLASS;
                if (expr->class_name) free(expr->class_name);
                expr->class_name = enum_name;
                return;
            }
        }
        char msg[256];
        snprintf(msg, sizeof(msg), "Variant '%s' not found in enum '%s'",
                 static_access->member_name, class_sym->name);
        report_semantic_error(expr->line, expr->column, msg);
        expr->data_type = TYPE_ERROR;
        return;
    }

    // Check if it's a method call
    if (static_access->is_method_call) {
        // Look up static method
        MethodSymbol* method = find_method(class_sym, static_access->member_name);
        const FieldSymbol* callable = method ? NULL
            : find_field(class_sym, static_access->member_name);
        if (callable && callable->is_static && callable->type == TYPE_FUNC) {
            /* Class.callback(args) calls the function value held by the field. */
            const StaticAccessExpr call = *static_access;
            Expr* callee = create_static_access_expr(call.class_name, call.member_name,
                                                     false, NULL, 0, expr->line, expr->column);
            expr->type = EXPR_CALL;
            expr->as.call.callee = callee;
            expr->as.call.name = NULL;
            expr->as.call.arguments = call.arguments;
            expr->as.call.arg_count = call.arg_count;
            sema_analyze_call_expr(analyzer, expr);
            return;
        }
        if (!method) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Method '%s' not found in class '%s'",
                    static_access->member_name, static_access->class_name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        // Verify it's a static method
        if (!method->is_static) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Cannot call instance method '%s' on class '%s' without an instance",
                    static_access->member_name, static_access->class_name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        sema_analyze_method_call(analyzer, expr, class_sym, method, static_access->arguments,
                                 static_access->arg_count);
    } else {
        // Static field access
        ClassSymbol* owner = NULL;
        FieldSymbol* field = find_field_with_owner(class_sym, static_access->member_name, &owner);
        if (!field) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Field '%s' not found in class '%s'",
                    static_access->member_name, static_access->class_name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        // Verify it's a static field
        if (!field->is_static) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Cannot access instance field '%s' on class '%s' without an instance",
                    static_access->member_name, static_access->class_name);
            report_semantic_error(expr->line, expr->column, msg);
            expr->data_type = TYPE_ERROR;
            return;
        }

        /* A subclass names the same storage as the class that declares the field. */
        if (owner != class_sym) {
            free(static_access->class_name);
            static_access->class_name = strdup(owner->name);
        }
        set_field_type(analyzer, expr, owner, field);
    }
}

static FieldSymbol* find_field_with_owner(ClassSymbol* class_sym, const char* name,
                                          ClassSymbol** owner_out) {
    if (!class_sym || !name) return NULL;

    for (int i = 0; i < class_sym->field_count; i++) {
        if (strcmp(class_sym->fields[i].name, name) == 0) {
            if (owner_out) *owner_out = class_sym;
            return &class_sym->fields[i];
        }
    }

    if (class_sym->parent) {
        return find_field_with_owner(class_sym->parent, name, owner_out);
    }

    return NULL;
}

static ClassSymbol* resolve_member_target_class(SemanticAnalyzer* analyzer, Expr* object) {
    if (!object) return NULL;

    if (object->type == EXPR_THIS) {
        return analyzer->current_class;
    }

    if (object->type == EXPR_MEMBER_ACCESS) {
        if (object->class_name) {
            return lookup_class(analyzer->symbols, object->class_name);
        }
        return NULL;
    }

    if (object->type == EXPR_VARIABLE) {
        VariableExpr* var = &object->as.variable;
        Symbol* symbol = lookup_symbol(analyzer->symbols, var->name);
        if (symbol && symbol->type == TYPE_CLASS) {
            return symbol->class_info;
        }
    }

    return NULL;
}

static bool is_constructor_field_initialization(SemanticAnalyzer* analyzer, Expr* target,
                                                ClassSymbol* owner_class) {
    if (!analyzer->current_method || !analyzer->current_class || !owner_class ||
        !(analyzer->current_method->is_constructor ||
          strcmp(analyzer->current_method->name, FIELD_DEFAULTS_METHOD) == 0)) {
        return false;
    }

    if (target->type != EXPR_MEMBER_ACCESS) {
        return false;
    }

    MemberAccessExpr* member = &target->as.member;
    if (!member->object || member->object->type != EXPR_THIS) {
        return false;
    }

    return analyzer->current_class == owner_class ||
           is_subclass_of(analyzer->current_class, owner_class);
}

void sema_validate_assignment_target_mutability(SemanticAnalyzer* analyzer, Stmt* stmt) {
    Expr* target = stmt->as.assignment.target;
    FieldSymbol* field = NULL;
    ClassSymbol* owner_class = NULL;

    /* A fixed array is part of the object, so writing an element writes the field. */
    if (target->type == EXPR_INDEX && target->as.index.array->data_type == TYPE_STATIC_ARRAY)
        target = target->as.index.array;

    if (target->type == EXPR_MEMBER_ACCESS) {
        MemberAccessExpr* member = &target->as.member;
        ClassSymbol* class_sym = resolve_member_target_class(analyzer, member->object);
        field = find_field_with_owner(class_sym, member->member_name, &owner_class);
    } else if (target->type == EXPR_STATIC_ACCESS) {
        StaticAccessExpr* static_access = &target->as.static_access;
        ClassSymbol* class_sym = lookup_class(analyzer->symbols, static_access->class_name);
        field = find_field_with_owner(class_sym, static_access->member_name, &owner_class);
    }

    if (!field) {
        return;
    }

    if (field->is_const && !is_constructor_field_initialization(analyzer, target, owner_class)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Cannot assign to const field '%s'", field->name);
        report_semantic_error(stmt->line, stmt->column, msg);
        return;
    }

    if (!field->is_mutable &&
        !is_constructor_field_initialization(analyzer, target, owner_class)) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 field->is_static ? "Cannot assign to immutable static field '%s'"
                                  : "Cannot assign to immutable field '%s' outside its constructor",
                 field->name);
        report_semantic_error(stmt->line, stmt->column, msg);
    }
}
