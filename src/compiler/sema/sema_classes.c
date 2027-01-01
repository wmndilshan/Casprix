#include "compiler/sema/sema_classes.h"
#include "compiler/sema/sema_internal.h"
#include "support/error.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void class_error(const Stmt* stmt, const char* format, ...) {
    char msg[512];
    va_list args;
    va_start(args, format);
    vsnprintf(msg, sizeof(msg), format, args);
    va_end(args);
    report_type_error(stmt->line, stmt->column, msg);
}

/* ── Registration ────────────────────────────────────────────────────── */

static void register_method(ClassSymbol* class_sym, const MethodDecl* method, const Stmt* stmt) {
    DataType* types = NULL;
    OwnershipMode* ownerships = NULL;
    MethodSymbol* added;
    TypeInfo* result;
    bool ok;

    if (method->param_count > 0) {
        types = ALLOCATE(DataType, method->param_count);
        ownerships = ALLOCATE(OwnershipMode, method->param_count);
        for (int i = 0; i < method->param_count; i++) {
            types[i] = method->parameters[i].type;
            ownerships[i] = method->parameters[i].ownership;
        }
    }
    ok = add_method_to_class(class_sym, method->name, method->return_type, types, ownerships,
                             method->param_count, method->is_constructor, method->is_static,
                             method->access);
    free(types);
    free(ownerships);
    if (!ok) {
        class_error(stmt, "Method '%s' is declared twice in class '%s'", method->name,
                    class_sym->name);
        return;
    }

    added = &class_sym->methods[class_sym->method_count - 1];
    result = method->return_type_info ? clone_type_info(method->return_type_info)
        : method->return_class_name ? create_named_type(method->return_type,
                                                        method->return_class_name)
        : create_type_info(method->return_type);
    added->fn_type = sema_function_type(method->parameters, method->param_count, result);
    if (method->return_type == TYPE_CLASS && method->return_class_name)
        added->return_class_name = strdup(method->return_class_name);
    if (method->is_abstract) {
        added->is_abstract = true;
        class_sym->is_abstract = true; /* a class with an abstract method is abstract */
    }
}

/* The classes being registered, innermost first. */
typedef struct Pending {
    const Stmt* stmt;
    const struct Pending* outer;
} Pending;

static void register_class(SemanticAnalyzer* analyzer, Stmt** statements, int count,
                           Stmt* stmt, const Pending* outer) {
    ClassStmt* decl = &stmt->as.class_stmt;
    ClassSymbol* known = lookup_class(analyzer->symbols, decl->name);
    Pending self = { stmt, outer };
    ClassSymbol* class_sym;

    if (known && known->decl == stmt) return; /* registered for a subclass */

    if (decl->parent_name && !lookup_class(analyzer->symbols, decl->parent_name)) {
        Stmt* parent = NULL;
        for (int i = 0; i < count && !parent; i++)
            if (statements[i] && statements[i]->type == STMT_CLASS &&
                strcmp(statements[i]->as.class_stmt.name, decl->parent_name) == 0)
                parent = statements[i];
        for (const Pending* p = &self; p; p = p->outer) {
            if (p->stmt == parent) {
                class_error(stmt, "Class '%s' extends itself", decl->name);
                return;
            }
        }
        if (!parent) {
            class_error(stmt, "Class '%s' extends unknown class '%s'", decl->name,
                        decl->parent_name);
            return;
        }
        register_class(analyzer, statements, count, parent, &self);
        if (!lookup_class(analyzer->symbols, decl->parent_name)) return; /* reported */
    }

    if (decl->parent_name && lookup_class(analyzer->symbols, decl->parent_name)->enum_variants) {
        class_error(stmt, "Class '%s' extends the enum '%s'", decl->name, decl->parent_name);
        return;
    }

    /* The first declaration of a type name wins. */
    if (!add_class(analyzer->symbols, decl->name, decl->parent_name, analyzer->scope_depth)) {
        if (known) class_error(stmt, "Class '%s' already declared", decl->name);
        return;
    }
    class_sym = lookup_class(analyzer->symbols, decl->name);
    if (!class_sym) return;
    class_sym->decl = stmt;
    class_sym->is_template = decl->type_param_count > 0;
    if (decl->is_abstract) class_sym->is_abstract = true;

    for (int i = 0; i < decl->field_count; i++) {
        const FieldDecl* field = &decl->fields[i];
        FieldSymbol* added;
        if (!add_field_to_class(class_sym, field->name, field->type, field->class_name,
                                field->is_static, field->access, field->is_const,
                                field->is_mutable)) {
            class_error(stmt, "Class '%s' already has a field '%s'", decl->name, field->name);
            continue;
        }
        added = find_field(class_sym, field->name);
        if (!added) continue;
        added->type_info = field->type_info;
        if (field->type == TYPE_STATIC_ARRAY && field->type_info && !field->is_static) {
            /* Stored in the object, which has room for 8 bytes by now. */
            enum { OBJECT_LIMIT = 1 << 30 };
            const TypeInfo* element = field->type_info->element_type;
            int64_t bytes;
            if (!element || !(type_is_numeric(element->base) || element->base == TYPE_BOOL)) {
                class_error(stmt, "Fixed array field '%s' of '%s' needs numeric or bool elements; "
                            "use Array<T> for others", field->name, decl->name);
                continue;
            }
            bytes = ((int64_t)type_size_bytes(element->base) * field->type_info->static_size + 7) / 8 * 8;
            if (bytes > OBJECT_LIMIT - class_sym->instance_size)
                class_error(stmt, "Field '%s' makes '%s' too large", field->name, decl->name);
            else if (bytes > 8)
                class_sym->instance_size += (int)bytes - 8;
        }
    }
    for (int i = 0; i < decl->method_count; i++)
        register_method(class_sym, &decl->methods[i], stmt);
}

void sema_register_class(SemanticAnalyzer* analyzer, Stmt** statements, int count, int index) {
    register_class(analyzer, statements, count, statements[index], NULL);
}

/* ── Impl blocks and traits ──────────────────────────────────────────── */

static ClassStmt* find_class_decl(Stmt** statements, int count, const char* name) {
    for (int i = 0; i < count; i++)
        if (statements[i] && statements[i]->type == STMT_CLASS &&
            strcmp(statements[i]->as.class_stmt.name, name) == 0)
            return &statements[i]->as.class_stmt;
    return NULL;
}

void sema_attach_impls(Stmt** statements, int count) {
    for (int i = 0; i < count; i++) {
        ImplStmt* impl;
        ClassStmt* from;
        ClassStmt* to;
        if (!statements[i] || statements[i]->type != STMT_IMPL) continue;
        impl = &statements[i]->as.impl_stmt;
        if (!impl->body) continue;
        report_set_file(statements[i]->file);
        from = &impl->body->as.class_stmt;
        to = find_class_decl(statements, count, from->name);
        if (!to || to->type_param_count > 0) {
            class_error(statements[i], to ? "'impl' for the generic class '%s' is not supported"
                                          : "'%s' in 'impl' is not a class or struct", from->name);
        } else {
            to->methods = GROW_ARRAY(MethodDecl, to->methods, to->method_count,
                                     to->method_count + from->method_count + 1);
            memcpy(to->methods + to->method_count, from->methods,
                   (size_t)from->method_count * sizeof(MethodDecl));
            to->method_count += from->method_count;
            from->method_count = 0;
            if (impl->trait_name) {
                to->implements = GROW_ARRAY(char*, to->implements, to->implements_count,
                                            to->implements_count + 1);
                to->implements[to->implements_count++] = impl->trait_name;
                impl->trait_name = NULL;
            }
        }
        free_stmt(impl->body);
        impl->body = NULL;
    }
}

static void check_trait(ClassSymbol* class_sym, TraitSymbol* trait, const Stmt* stmt) {
    for (int i = 0; i < trait->method_count; i++) {
        const TraitMethodSymbol* wanted = &trait->methods[i];
        const MethodSymbol* method = find_method(class_sym, wanted->name);
        if (!method) {
            if (!wanted->has_default)
                class_error(stmt, "'%s' does not have the method '%s' of the trait '%s'",
                            class_sym->name, wanted->name, trait->name);
            continue;
        }
        if (method->param_count != wanted->param_count) {
            class_error(stmt, "'%s.%s' has %d parameters, but %d in the trait '%s'",
                        class_sym->name, method->name, method->param_count,
                        wanted->param_count, trait->name);
            continue;
        }
        for (int p = 0; p < method->param_count; p++)
            if (!types_compatible(method->param_types[p], wanted->param_types[p]))
                class_error(stmt, "Parameter %d of '%s.%s' must be %s as in the trait '%s'",
                            p + 1, class_sym->name, method->name,
                            datatype_to_string(wanted->param_types[p]), trait->name);
        if (!types_compatible(method->return_type, wanted->return_type))
            class_error(stmt, "'%s.%s' must return %s as in the trait '%s'", class_sym->name,
                        method->name, datatype_to_string(wanted->return_type), trait->name);
    }
}

void sema_check_traits(SymbolTable* symbols, ClassSymbol* class_sym, const Stmt* stmt) {
    const ClassStmt* decl = &stmt->as.class_stmt;
    for (int i = 0; i < decl->implements_count; i++) {
        TraitSymbol* trait = lookup_trait(symbols, decl->implements[i]);
        if (trait) check_trait(class_sym, trait, stmt);
        else class_error(stmt, "Unknown trait '%s' of '%s'", decl->implements[i], decl->name);
    }
}

/* ── Overrides ───────────────────────────────────────────────────────── */

static bool same_name(const char* a, const char* b) {
    return a == b || (a && b && strcmp(a, b) == 0);
}

static bool same_type(const TypeInfo* a, const TypeInfo* b) {
    if (!a || !b) return a == b;
    if (a->base != b->base || a->static_size != b->static_size ||
        a->param_count != b->param_count || !same_name(a->type_name, b->type_name) ||
        !same_type(a->element_type, b->element_type) ||
        !same_type(a->return_type, b->return_type))
        return false;
    for (int i = 0; i < a->param_count; i++)
        if (!same_type(a->param_types[i], b->param_types[i])) return false;
    return true;
}

static bool inherits_from(const ClassSymbol* cls, const char* ancestor) {
    for (; cls; cls = cls->parent)
        if (strcmp(cls->name, ancestor) == 0) return true;
    return false;
}

/* The returned object may be more specific than the base method promises. */
static bool result_fits(SymbolTable* symbols, const TypeInfo* from, const TypeInfo* to) {
    if (same_type(from, to)) return true;
    if (!from || !to || from->base != TYPE_CLASS || to->base != TYPE_CLASS ||
        !from->type_name || !to->type_name || from->element_type || to->element_type)
        return false;
    return inherits_from(lookup_class(symbols, from->type_name), to->type_name);
}

void sema_check_overrides(SymbolTable* symbols, ClassSymbol* class_sym, const Stmt* stmt) {
    if (!class_sym->parent) return;
    for (int i = 0; i < class_sym->method_count; i++) {
        const MethodSymbol* method = &class_sym->methods[i];
        ClassSymbol* owner = NULL;
        const MethodSymbol* base = find_method_owner(class_sym->parent, method->name, &owner);
        if (!base || method->is_constructor || base->is_constructor) continue;

        if (method->is_static != base->is_static) {
            class_error(stmt, "'%s.%s' cannot replace '%s.%s': one of them is static",
                        class_sym->name, method->name, owner->name, base->name);
            continue;
        }
        if (method->param_count != base->param_count) {
            class_error(stmt, "'%s.%s' overrides '%s.%s' with %d parameters instead of %d",
                        class_sym->name, method->name, owner->name, base->name,
                        method->param_count, base->param_count);
            continue;
        }
        for (int p = 0; p < method->param_count; p++) {
            if (method->param_ownerships[p] != base->param_ownerships[p])
                class_error(stmt, "Parameter %d of '%s.%s' must have the same ownership as in "
                            "'%s.%s'", p + 1, class_sym->name, method->name, owner->name,
                            base->name);
            else if (!same_type(method->fn_type->param_types[p], base->fn_type->param_types[p]))
                class_error(stmt, "Parameter %d of '%s.%s' must have the same type as in '%s.%s'",
                            p + 1, class_sym->name, method->name, owner->name, base->name);
        }
        if (!result_fits(symbols, method->fn_type->return_type, base->fn_type->return_type))
            class_error(stmt, "'%s.%s' must return the same type as '%s.%s'",
                        class_sym->name, method->name, owner->name, base->name);
    }
}
