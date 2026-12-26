/* Functions, classes and the other named declarations. */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"
#include "compiler/sema/sema_classes.h"

/* Binds a declared parameter in the current scope with everything calls and
 * member accesses through it need. Returns false for a duplicate name. */
bool sema_declare_parameter(SemanticAnalyzer* analyzer, const Parameter* param) {
    Symbol* symbol;
    if (!param->name) return true;
    if (!add_symbol(analyzer->symbols, param->name, SYMBOL_PARAMETER, param->type,
                    analyzer->scope_depth))
        return false;
    symbol = lookup_symbol(analyzer->symbols, param->name);
    symbol->is_initialized = true;
    symbol->param_ownership = param->ownership;
    if (param->ownership == OWNERSHIP_BORROW) symbol->is_mutable = false;
    if (param->type == TYPE_SLICE) {
        symbol->has_heap_array_elem_type = true;
        symbol->heap_array_elem_type = param->type_info && param->type_info->element_type
            ? param->type_info->element_type->base : TYPE_INT;
    }
    sema_declare_array_element(symbol, param->class_name, param->type_info);
    if (param->type == TYPE_CLASS && param->class_name)
        symbol->class_info = lookup_class(analyzer->symbols, param->class_name);
    if (param->type == TYPE_FUNC && param->type_info)
        sema_apply_fn_signature_to_symbol(symbol, param->type_info);
    return true;
}

/* The platform calls main and takes its result as the exit code. */
static void check_main_signature(const FunctionStmt* func, const Stmt* stmt) {
    const DataType result = func->return_type;
    bool parameters_fit = func->param_count <= 2;
    if (result != TYPE_VOID && result != TYPE_BOOL && result != TYPE_ERROR &&
        !type_is_integer(result))
        report_type_error(stmt->line, stmt->column,
                          "'main' must return an integer, bool or nothing");
    if (func->param_count > 0 && func->parameters[0].type != TYPE_I32) parameters_fit = false;
    if (func->param_count > 1 && !type_is_pointer(func->parameters[1].type)) parameters_fit = false;
    if (!parameters_fit)
        report_type_error(stmt->line, stmt->column,
                          "'main' takes no parameters, or an int count and a rawptr to the arguments");
}

void sema_analyze_function_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    FunctionStmt* func = &stmt->as.function;

    bool unsupported_type = sema_reject_unsupported_integer_type(func->return_type, stmt->line, stmt->column);
    unsupported_type |= sema_reject_unsupported_type_info(func->return_type_info, stmt->line, stmt->column);
    for (int i = 0; i < func->param_count; ++i)
        unsupported_type |= sema_reject_unsupported_integer_type(func->parameters[i].type, stmt->line, stmt->column) ||
                            sema_reject_unsupported_type_info(func->parameters[i].type_info, stmt->line, stmt->column);
    if (unsupported_type) return;

    if (!func->name) {
        report_semantic_error(stmt->line, stmt->column,
            "Function requires a name");
        return;
    }

    // Collect parameter types
    DataType* param_types = NULL;
    if (func->param_count > 0) {
        param_types = ALLOCATE(DataType, func->param_count);
        for (int i = 0; i < func->param_count; i++) {
            param_types[i] = func->parameters[i].type;
        }
    }

    // Add function to symbol table (may already be pre-registered from pass 1)
    Symbol* existing = lookup_symbol(analyzer->symbols, func->name);
    if (existing && existing->kind == SYMBOL_FUNCTION) {
        // Already pre-registered — skip re-registration
        if (param_types) free(param_types);
    } else if (!add_function(analyzer->symbols, func->name, func->return_type,
                      param_types, func->param_count, analyzer->scope_depth)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Function '%s' already declared", func->name);
        report_semantic_error(stmt->line, stmt->column, msg);
        if (param_types) free(param_types);
        return;
    } else {
        if (param_types) free(param_types);
    }

    /* Carry a `-> lambda(...) -> R` return signature onto the symbol so a call
     * of this function yields a result whose arity can be checked. */
    {
        Symbol* fn_sym = lookup_symbol(analyzer->symbols, func->name);
        if (fn_sym && fn_sym->kind == SYMBOL_FUNCTION) {
            sema_record_function_signature(fn_sym, func);
            if (func->param_count > 0 && !fn_sym->param_elem_types) {
                fn_sym->param_elem_types = ALLOCATE(DataType, func->param_count);
                for (int i = 0; i < func->param_count; i++) {
                    DataType et = TYPE_INT;
                    if (func->parameters[i].type == TYPE_SLICE &&
                        func->parameters[i].type_info &&
                        func->parameters[i].type_info->element_type) {
                        et = func->parameters[i].type_info->element_type->base;
                    }
                    fn_sym->param_elem_types[i] = et;
                }
            }
        }
    }

    // Analyze function body in new scope
    enter_scope(analyzer->symbols, &analyzer->scope_depth);

    // Add parameters to symbol table
    for (int i = 0; i < func->param_count; i++) {
        if (!sema_declare_parameter(analyzer, &func->parameters[i])) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Duplicate parameter name '%s'", func->parameters[i].name);
            report_semantic_error(stmt->line, stmt->column, msg);
        }
    }

    // Set function context
    DataType prev_return_type = analyzer->current_function_return_type;
    bool prev_in_function = analyzer->in_function;
    bool prev_in_async = analyzer->in_async_function;

    const TypeInfo* prev_return_info = analyzer->current_return_type_info;

    analyzer->current_function_return_type = func->return_type;
    analyzer->current_return_type_info = func->return_type_info;
    analyzer->in_function = true;
    analyzer->in_async_function = func->is_async;

    /* ── Memory model: enter function scope ── */
    escape_analyzer_reset(&analyzer->memory->escape);
    drop_planner_enter_scope(&analyzer->memory->drops);
    linear_view_log_reset(&analyzer->memory->views);
    ownership_reset_function(&analyzer->memory->ownership);

    /* Register parameters for escape analysis and drop planning */
    for (int i = 0; i < func->param_count; i++) {
        if (!func->parameters[i].name) continue;
        escape_register_var(&analyzer->memory->escape, func->parameters[i].name, true);

        /* Only OWNED class/string/strbuf parameters get callee ARC drop tracking. */
        DropKind dk = DROP_NONE;
        if (func->parameters[i].ownership == OWNERSHIP_OWNED &&
            (func->parameters[i].type == TYPE_CLASS ||
             func->parameters[i].type == TYPE_STRING ||
             func->parameters[i].type == TYPE_STRBUF)) {
            dk = DROP_ARC;
        }
        drop_planner_register(&analyzer->memory->drops, func->parameters[i].name,
                               0, dk, NULL, true);
    }

    if (func->body) {
        sema_analyze_stmt(analyzer, func->body);
    }

    sema_require_return(func->name, func->return_type, func->body, stmt->line, stmt->column);
    if (func->name && strcmp(func->name, "main") == 0) check_main_signature(func, stmt);

    /* ── Memory model: run escape analysis on function body ── */
    escape_analyze_function(&analyzer->memory->escape, stmt);

    for (int i = 0; i < analyzer->memory->escape.count; i++) {
        EscapeInfo* info = &analyzer->memory->escape.entries[i];
        if (info->flags & ESCAPE_CLOSURE) {
            Symbol* sym = lookup_symbol(analyzer->symbols, info->var_name);
            if (sym) {
                sym->is_heap_allocated = true;
            }
        }
    }

    /* Linear Type System: promote `StringView` entries in the escape table
     * from the function-scoped view log (the ownership-checker state is
     * already gone by now — per-scope Symbol entries were freed on scope
     * exit), then run the parent ↔ view fixpoint.  Any view that escapes
     * farther than its parent is reported here, at the function-declaration
     * line — the last sema hook before MIR lowering kicks in. */
    linear_view_promote_from_log(&analyzer->memory->escape, &analyzer->memory->views);
    escape_propagate_view_links(&analyzer->memory->escape, stmt->line);

    /* Enforce parent-survives-view at the function boundary too: any owning
     * String declared in the function body that is about to be dropped must
     * not have a live outer-scope view.  (Block-scope exits already run
     * this check from `analyze_block_stmt`.) */
    drop_planner_check_string_drop_invariants(&analyzer->memory->drops, stmt->line);

    /* ── Memory model: exit function scope (drop planner) ── */
    validate_scope_end(&analyzer->memory->ownership, analyzer->scope_depth);
    drop_planner_exit_scope(&analyzer->memory->drops);

    // Restore context
    analyzer->current_function_return_type = prev_return_type;
    analyzer->current_return_type_info = prev_return_info;
    analyzer->in_function = prev_in_function;
    analyzer->in_async_function = prev_in_async;

    exit_scope(analyzer->symbols, &analyzer->scope_depth);
}

void sema_analyze_class_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    ClassStmt* class_stmt = &stmt->as.class_stmt;

    bool unsupported_type = false;
    for (int i = 0; i < class_stmt->field_count; ++i)
        unsupported_type |= sema_reject_unsupported_integer_type(class_stmt->fields[i].type, stmt->line, stmt->column);
    for (int i = 0; i < class_stmt->method_count; ++i) {
        MethodDecl* method = &class_stmt->methods[i];
        unsupported_type |= sema_reject_unsupported_integer_type(method->return_type, stmt->line, stmt->column);
        for (int j = 0; j < method->param_count; ++j)
            unsupported_type |= sema_reject_unsupported_integer_type(method->parameters[j].type, stmt->line, stmt->column) ||
                                sema_reject_unsupported_type_info(method->parameters[j].type_info, stmt->line, stmt->column);
    }
    if (unsupported_type) return;

    // Class was already registered in pre-pass; just look it up
    ClassSymbol* class_sym = lookup_class(analyzer->symbols, class_stmt->name);
    if (!class_sym && analyzer->scope_depth > 0) {
        /* Not a top-level declaration, so the pre-pass has not seen it. */
        sema_register_class(analyzer, &stmt, 1, 0);
        class_sym = lookup_class(analyzer->symbols, class_stmt->name);
    }
    if (!class_sym || class_sym->decl != stmt) return; /* already reported */
    sema_check_overrides(analyzer->symbols, class_sym, stmt);

    // Analyze default values for fields
    for (int i = 0; i < class_stmt->field_count; i++) {
        FieldDecl* field = &class_stmt->fields[i];
        if (field->is_static && !field->is_mutable && !field->default_value) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Immutable static field '%s' must have an initializer",
                     field->name);
            report_semantic_error(stmt->line, stmt->column, msg);
        }

        if (field->default_value) {
            sema_analyze_expr(analyzer, field->default_value);
            if (!types_compatible(field->default_value->data_type, field->type)) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                        "Field '%s' default value type %s does not match declared type %s",
                        field->name,
                        datatype_to_string(field->default_value->data_type),
                        datatype_to_string(field->type));
                report_type_error(stmt->line, stmt->column, msg);
            }
        }
    }

    // Analyze method bodies (methods were already registered in pre-pass)
    for (int i = 0; i < class_stmt->method_count; i++) {
        MethodDecl* method = &class_stmt->methods[i];

        if (method->is_constructor) {
            if (method->return_type != TYPE_VOID) {
                report_semantic_error(stmt->line, stmt->column,
                    "Constructors initialize an instance implicitly and must return void");
            }
            if (method->is_static) {
                report_semantic_error(stmt->line, stmt->column,
                    "A constructor cannot be static");
            }
            if (method->is_abstract) {
                report_semantic_error(stmt->line, stmt->column,
                    "A constructor cannot be abstract");
            }
        }

        // Analyze method body with class context
        ClassSymbol* prev_class = analyzer->current_class;
        analyzer->current_class = class_sym;

        // Set current method for static validation. find_method() returns the
        // first symbol by name, which is wrong for an overloaded constructor
        // set — pick the MethodSymbol whose arity/param types match this AST
        // declaration so `current_method` reflects the body being analyzed.
        MethodSymbol* method_sym = NULL;
        for (int mi = 0; mi < class_sym->method_count; mi++) {
            MethodSymbol* cand = &class_sym->methods[mi];
            if (strcmp(cand->name, method->name) != 0) continue;
            if (cand->param_count != method->param_count) continue;
            bool same = true;
            for (int pj = 0; pj < cand->param_count; pj++) {
                if (cand->param_types[pj] != method->parameters[pj].type) { same = false; break; }
            }
            if (same) { method_sym = cand; break; }
        }
        if (!method_sym) method_sym = find_method(class_sym, method->name);
        MethodSymbol* prev_method = analyzer->current_method;
        analyzer->current_method = method_sym;

        bool prev_in_function = analyzer->in_function;
        DataType prev_return_type = analyzer->current_function_return_type;

        analyzer->in_function = true;
        analyzer->current_function_return_type = method->return_type;
        const TypeInfo* prev_return_info = analyzer->current_return_type_info;
        analyzer->current_return_type_info = method->return_type_info;

        ownership_reset_function(&analyzer->memory->ownership);

        // Enter scope for method parameters
        enter_scope(analyzer->symbols, &analyzer->scope_depth);

        // Add parameters to scope
        for (int j = 0; j < method->param_count; j++) {
            if (!sema_declare_parameter(analyzer, &method->parameters[j])) {
                char msg[256];
                snprintf(msg, sizeof(msg), "Duplicate parameter '%s' in method '%s'",
                        method->parameters[j].name, method->name);
                report_type_error(stmt->line, stmt->column, msg);
            }
        }

        // Analyze method body
        if (method->body) {
            sema_analyze_stmt(analyzer, method->body);
            if (!method->is_constructor)
                sema_require_return(method->name, method->return_type, method->body,
                                    stmt->line, stmt->column);
        }

        exit_scope(analyzer->symbols, &analyzer->scope_depth);

        // Restore context
        analyzer->in_function = prev_in_function;
        analyzer->current_function_return_type = prev_return_type;
        analyzer->current_return_type_info = prev_return_info;
        analyzer->current_class = prev_class;
        analyzer->current_method = prev_method;
    }

    /* ----------------------------------------------------------------
     * Abstract method enforcement:
     * If this class is NOT abstract, every abstract method in the parent
     * hierarchy must be overridden by a concrete method in this class.
     * ---------------------------------------------------------------- */
    if (!class_sym->is_abstract && class_sym->parent) {
        ClassSymbol* ancestor = class_sym->parent;
        while (ancestor) {
            for (int i = 0; i < ancestor->method_count; i++) {
                MethodSymbol* am = &ancestor->methods[i];
                if (!am->is_abstract) continue;

                MethodSymbol* override = find_method(class_sym, am->name);
                if (!override || override->is_abstract) {
                    char msg[512];
                    snprintf(msg, sizeof(msg),
                        "Class '%s' must implement abstract method '%s' inherited from '%s'",
                        class_sym->name, am->name, ancestor->name);
                    report_type_error(stmt->line, stmt->column, msg);
                }
            }
            ancestor = ancestor->parent;
        }
    }
}

void sema_analyze_extern_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    ExternStmt* ext = &stmt->as.extern_stmt;

    if (!ext->name) {
        report_semantic_error(stmt->line, stmt->column, "Extern function requires a name");
        return;
    }

    // Collect parameter types
    DataType* param_types = NULL;
    if (ext->param_count > 0) {
        param_types = ALLOCATE(DataType, ext->param_count);
        for (int i = 0; i < ext->param_count; i++) {
            param_types[i] = ext->parameters[i].type;
        }
    }

    // Add function to symbol table
    if (!add_extern_function(analyzer->symbols, ext->name, ext->return_type,
                             param_types, ext->param_count, analyzer->scope_depth)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Function '%s' already declared", ext->name);
        report_semantic_error(stmt->line, stmt->column, msg);
    } else {
        // Mark as external function (we might need a flag in Symbol for this if we want to distinguish)
        // For now, just adding it to the symbol table is enough for it to be callable
    }

    if (param_types) free(param_types);
}

/* Pre-register a struct as a named type (pass 1), mirroring preregister_class
 * minus methods/inheritance/traits/generics. Structs share the ClassSymbol
 * namespace via add_class so the rest of the compiler can resolve a struct
 * name as a type (params, `new`, member access) through lookup_class. */
void sema_preregister_struct(SemanticAnalyzer* analyzer, Stmt* stmt) {
    StructStmt* struct_stmt = &stmt->as.struct_stmt;

    if (!add_class(analyzer->symbols, struct_stmt->name, NULL, analyzer->scope_depth)) {
        /* The name is already claimed by another type (class or struct) in
         * this scope. Report here — pass 1 processes declarations in source
         * order, so the first declaration wins and this one is the conflict. */
        char msg[256];
        snprintf(msg, sizeof(msg), "Struct '%s' already declared", struct_stmt->name);
        report_type_error(stmt->line, stmt->column, msg);
        return;
    }

    ClassSymbol* struct_sym = lookup_class(analyzer->symbols, struct_stmt->name);
    if (!struct_sym) return;

    for (int i = 0; i < struct_stmt->field_count; i++) {
        StructField* field = &struct_stmt->fields[i];
        add_field_to_class(struct_sym, field->name, field->type,
                           field->class_name, /*is_static*/ false, ACCESS_PUBLIC,
                           /*is_const*/ false, /*is_mutable*/ true);
    }
}

void sema_analyze_struct_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    StructStmt* struct_stmt = &stmt->as.struct_stmt;
    bool unsupported_type = false;
    for (int i = 0; i < struct_stmt->field_count; ++i)
        unsupported_type |= sema_reject_unsupported_integer_type(struct_stmt->fields[i].type, stmt->line, stmt->column) ||
                            sema_reject_unsupported_type_info(struct_stmt->fields[i].type_info, stmt->line, stmt->column);
    if (unsupported_type) return;

    /* Struct name conflicts (with a class or another struct) are detected and
     * reported during pre-registration; bail out here so we don't validate
     * this struct's fields against the unrelated symbol that owns the name. */
    ClassSymbol* struct_sym = lookup_class(analyzer->symbols, struct_stmt->name);
    if (!struct_sym) {
        if (lookup_symbol(analyzer->symbols, struct_stmt->name)) {
            return; /* name taken by another symbol — already reported in pass 1 */
        }
        if (!add_class(analyzer->symbols, struct_stmt->name, NULL, analyzer->scope_depth)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Struct '%s' already declared", struct_stmt->name);
            report_type_error(stmt->line, stmt->column, msg);
            return;
        }
        struct_sym = lookup_class(analyzer->symbols, struct_stmt->name);
        if (!struct_sym) return;
    }

    for (int i = 0; i < struct_stmt->field_count; i++) {
        StructField* field = &struct_stmt->fields[i];

        /* Duplicate field name within this struct */
        for (int j = 0; j < i; j++) {
            if (strcmp(struct_stmt->fields[j].name, field->name) == 0) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Duplicate field '%s' in struct '%s'",
                         field->name, struct_stmt->name);
                report_semantic_error(stmt->line, stmt->column, msg);
                break;
            }
        }

        /* Field type validation: a named (class/struct) type must resolve */
        if (field->type == TYPE_CLASS && field->class_name) {
            if (!lookup_class(analyzer->symbols, field->class_name)) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Undefined type '%s' for field '%s' in struct '%s'",
                         field->class_name, field->name, struct_stmt->name);
                report_semantic_error(stmt->line, stmt->column, msg);
            }
        }
    }
}

/* Pre-register an enum as a named type (pass 1), mirroring preregister_struct.
 * Enums share the ClassSymbol namespace via add_class so a name collision with
 * a class/struct/enum is caught here regardless of declaration order. Variants
 * (and any data-carrying payloads) are validated in analyze_enum_stmt. */
void sema_preregister_enum(SemanticAnalyzer* analyzer, Stmt* stmt) {
    EnumStmt* enum_stmt = &stmt->as.enum_stmt;

    if (!add_class(analyzer->symbols, enum_stmt->name, NULL, analyzer->scope_depth)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Enum '%s' already declared", enum_stmt->name);
        report_type_error(stmt->line, stmt->column, msg);
        return;
    }

    ClassSymbol* enum_type = lookup_class(analyzer->symbols, enum_stmt->name);
    if (!enum_type) return;
    enum_type->is_enum = true;
    enum_type->enum_variant_count = enum_stmt->variant_count;
    if (enum_stmt->variant_count > 0) {
        enum_type->enum_variants = ALLOCATE(char*, enum_stmt->variant_count);
    }
    for (int i = 0; i < enum_stmt->variant_count; i++) {
        EnumVariant* variant = &enum_stmt->variants[i];
        if (variant->tag_value < 0) variant->tag_value = i;
        enum_type->enum_variants[i] = strdup(variant->name);
        if (!add_symbol(analyzer->symbols, variant->name, SYMBOL_VARIABLE,
                        TYPE_CLASS, analyzer->scope_depth)) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Enum variant '%s' conflicts with another declaration",
                     variant->name);
            report_semantic_error(stmt->line, stmt->column, msg);
            continue;
        }
        Symbol* symbol = lookup_symbol(analyzer->symbols, variant->name);
        symbol->is_initialized = true;
        symbol->is_mutable = false;
        symbol->is_const = true;
        symbol->is_enum_variant = true;
        symbol->const_int_value = variant->tag_value;
        symbol->enum_name = strdup(enum_stmt->name);
        symbol->class_info = enum_type;
    }
}

void sema_analyze_enum_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    EnumStmt* enum_stmt = &stmt->as.enum_stmt;

    /* Name conflicts (with a class/struct/enum) are detected and reported
     * during pre-registration; if the symbol is missing, register it now and
     * report if that fails. */
    if (!lookup_class(analyzer->symbols, enum_stmt->name)) {
        if (lookup_symbol(analyzer->symbols, enum_stmt->name)) {
            return; /* name taken by another symbol — already reported in pass 1 */
        }
        if (!add_class(analyzer->symbols, enum_stmt->name, NULL, analyzer->scope_depth)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Enum '%s' already declared", enum_stmt->name);
            report_type_error(stmt->line, stmt->column, msg);
            return;
        }
    }

    for (int i = 0; i < enum_stmt->variant_count; i++) {
        EnumVariant* variant = &enum_stmt->variants[i];

        /* Duplicate variant name within this enum */
        for (int j = 0; j < i; j++) {
            if (strcmp(enum_stmt->variants[j].name, variant->name) == 0) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Duplicate variant '%s' in enum '%s'",
                         variant->name, enum_stmt->name);
                report_semantic_error(stmt->line, stmt->column, msg);
                break;
            }
        }

        /* Payload type validation: any named (class/struct/enum) payload type
         * must resolve. The parser stores the type name in payload_names[k]
         * for TYPE_CLASS payloads (NULL for primitives). */
        for (int k = 0; k < variant->payload_count; k++) {
            if (variant->payload_types[k] == TYPE_CLASS &&
                variant->payload_names && variant->payload_names[k]) {
                if (!lookup_class(analyzer->symbols, variant->payload_names[k])) {
                    char msg[256];
                    snprintf(msg, sizeof(msg),
                             "Undefined type '%s' in payload of variant '%s' in enum '%s'",
                             variant->payload_names[k], variant->name, enum_stmt->name);
                    report_semantic_error(stmt->line, stmt->column, msg);
                }
            }
        }
    }
}

/* Pre-register a union as a named type (pass 1), mirroring preregister_enum.
 * Unions share the ClassSymbol namespace via add_class so a name collision with
 * a class/struct/enum/union is caught here regardless of declaration order.
 * Member validation happens in analyze_union_stmt. */
void sema_preregister_union(SemanticAnalyzer* analyzer, Stmt* stmt) {
    UnionStmt* union_stmt = &stmt->as.union_stmt;

    if (!add_class(analyzer->symbols, union_stmt->name, NULL, analyzer->scope_depth)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Union '%s' already declared", union_stmt->name);
        report_type_error(stmt->line, stmt->column, msg);
        return;
    }
}

void sema_analyze_union_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    UnionStmt* union_stmt = &stmt->as.union_stmt;

    /* Name conflicts (with a class/struct/enum/union) are detected and reported
     * during pre-registration; if the symbol is missing, register it now and
     * report if that fails. */
    if (!lookup_class(analyzer->symbols, union_stmt->name)) {
        if (lookup_symbol(analyzer->symbols, union_stmt->name)) {
            return; /* name taken by another symbol — already reported in pass 1 */
        }
        if (!add_class(analyzer->symbols, union_stmt->name, NULL, analyzer->scope_depth)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Union '%s' already declared", union_stmt->name);
            report_type_error(stmt->line, stmt->column, msg);
            return;
        }
    }

    for (int i = 0; i < union_stmt->field_count; i++) {
        UnionField* field = &union_stmt->fields[i];

        /* Duplicate member name within this union */
        for (int j = 0; j < i; j++) {
            if (strcmp(union_stmt->fields[j].name, field->name) == 0) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Duplicate member '%s' in union '%s'",
                         field->name, union_stmt->name);
                report_semantic_error(stmt->line, stmt->column, msg);
                break;
            }
        }

        /* Member type validation: the parser resolves member types via
         * parse_type(), which does not retain a class name, so an unresolved
         * named type surfaces as TYPE_ERROR. */
        if (field->type == TYPE_ERROR) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Invalid type for member '%s' in union '%s'",
                     field->name, union_stmt->name);
            report_semantic_error(stmt->line, stmt->column, msg);
        }
    }
}

/* Register a trait's required-method signatures into the trait table. Shared
 * with analyze_trait_stmt so both pass-1 pre-registration and (fallback)
 * pass-2 analysis populate identically. Emits a diagnostic for duplicate
 * method names within the trait. */
static void register_trait_methods(SemanticAnalyzer* analyzer, Stmt* stmt,
                                   TraitSymbol* trait_sym) {
    (void)analyzer;
    TraitStmt* tr = &stmt->as.trait_stmt;

    for (int i = 0; i < tr->method_count; i++) {
        TraitMethodDecl* m = &tr->methods[i];

        bool dup = false;
        for (int j = 0; j < i; j++) {
            if (strcmp(tr->methods[j].name, m->name) == 0) { dup = true; break; }
        }
        if (dup) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Duplicate method '%s' in trait '%s'", m->name, tr->name);
            report_semantic_error(stmt->line, stmt->column, msg);
            continue;
        }

        DataType* pt = NULL;
        if (m->param_count > 0) {
            pt = ALLOCATE(DataType, m->param_count);
            for (int k = 0; k < m->param_count; k++) pt[k] = m->parameters[k].type;
        }
        add_method_to_trait(trait_sym, m->name, m->return_type,
                            m->return_class_name, pt, m->param_count, m->has_default);
        if (pt) free(pt);
    }
}

/* Pre-register a trait as a named type (pass 1). Traits share the same type
 * namespace as class/struct/enum/union via the add_trait name-collision scan,
 * so a conflict with any of them is caught here regardless of declaration
 * order. */
void sema_preregister_trait(SemanticAnalyzer* analyzer, Stmt* stmt) {
    TraitStmt* tr = &stmt->as.trait_stmt;

    if (!add_trait(analyzer->symbols, tr->name, analyzer->scope_depth)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Trait '%s' already declared", tr->name);
        report_type_error(stmt->line, stmt->column, msg);
        return;
    }

    TraitSymbol* trait_sym = lookup_trait(analyzer->symbols, tr->name);
    if (!trait_sym) return;
    register_trait_methods(analyzer, stmt, trait_sym);
}

void sema_analyze_trait_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    TraitStmt* tr = &stmt->as.trait_stmt;

    /* Name conflicts are detected and reported during pre-registration. If the
     * trait is missing here it is either (a) a conflict already reported in
     * pass 1 — the name belongs to another symbol — in which case stay silent,
     * or (b) pass 1 did not run for this statement, in which case register it
     * now. */
    TraitSymbol* trait_sym = lookup_trait(analyzer->symbols, tr->name);
    if (!trait_sym) {
        if (lookup_symbol(analyzer->symbols, tr->name)) {
            return; /* name taken by another symbol — already reported */
        }
        if (!add_trait(analyzer->symbols, tr->name, analyzer->scope_depth)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Trait '%s' already declared", tr->name);
            report_type_error(stmt->line, stmt->column, msg);
            return;
        }
        trait_sym = lookup_trait(analyzer->symbols, tr->name);
        if (!trait_sym) return;
        register_trait_methods(analyzer, stmt, trait_sym);
    }

    for (int i = 0; i < tr->method_count; i++) {
        TraitMethodDecl* m = &tr->methods[i];

        /* Named return type must resolve (parameters carry no class name from
         * the parser, so only the return type is checkable here). */
        if (m->return_type == TYPE_CLASS && m->return_class_name) {
            if (!lookup_class(analyzer->symbols, m->return_class_name)) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Undefined type '%s' in return of trait method '%s' in trait '%s'",
                         m->return_class_name, m->name, tr->name);
                report_semantic_error(stmt->line, stmt->column, msg);
            }
        }

        /* Type-check default bodies (skipped entirely before this pass). A
         * default body is a function body, so establish function context and a
         * fresh scope for it; there is no `self`-type context for traits, so
         * this is best-effort. */
        if (m->has_default && m->default_body) {
            bool prev_in_function = analyzer->in_function;
            DataType prev_return_type = analyzer->current_function_return_type;
            analyzer->in_function = true;
            analyzer->current_function_return_type = m->return_type;

            enter_scope(analyzer->symbols, &analyzer->scope_depth);
            for (int k = 0; k < m->param_count; k++) {
                if (m->parameters[k].name) {
                    add_symbol(analyzer->symbols, m->parameters[k].name,
                               SYMBOL_PARAMETER, m->parameters[k].type,
                               analyzer->scope_depth);
                }
            }
            sema_analyze_stmt(analyzer, m->default_body);
            exit_scope(analyzer->symbols, &analyzer->scope_depth);

            analyzer->in_function = prev_in_function;
            analyzer->current_function_return_type = prev_return_type;
        }
    }
}

void sema_analyze_impl_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    ImplStmt* impl = &stmt->as.impl_stmt;

    /* Target type must exist (class/struct/enum/union all live in the class
     * namespace). */
    if (impl->target_name && !lookup_class(analyzer->symbols, impl->target_name)) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "impl target type '%s' is not defined", impl->target_name);
        report_semantic_error(stmt->line, stmt->column, msg);
    }

    /* Trait-impl compliance checking. */
    if (impl->trait_name) {
        TraitSymbol* trait_sym = lookup_trait(analyzer->symbols, impl->trait_name);
        if (!trait_sym) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Unknown trait '%s' in impl for '%s'",
                     impl->trait_name, impl->target_name ? impl->target_name : "?");
            report_semantic_error(stmt->line, stmt->column, msg);
        } else {
            /* Completeness: every required method must be provided unless it
             * has a default implementation. */
            for (int i = 0; i < trait_sym->method_count; i++) {
                TraitMethodSymbol* req = &trait_sym->methods[i];
                if (req->has_default) continue;

                bool found = false;
                for (int j = 0; j < impl->method_count; j++) {
                    Stmt* ms = impl->methods[j];
                    if (ms && ms->type == STMT_FUNCTION &&
                        ms->as.function.name &&
                        strcmp(ms->as.function.name, req->name) == 0) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    char msg[256];
                    snprintf(msg, sizeof(msg),
                             "impl of trait '%s' for '%s' is missing method '%s'",
                             impl->trait_name,
                             impl->target_name ? impl->target_name : "?", req->name);
                    report_type_error(stmt->line, stmt->column, msg);
                }
            }

            /* Signature compliance for each impl method that matches a trait
             * method by name. Extra methods not in the trait are allowed. */
            for (int j = 0; j < impl->method_count; j++) {
                Stmt* ms = impl->methods[j];
                if (!ms || ms->type != STMT_FUNCTION || !ms->as.function.name) continue;
                FunctionStmt* fn = &ms->as.function;

                TraitMethodSymbol* req = find_trait_method(trait_sym, fn->name);
                if (!req) continue;

                if (fn->param_count != req->param_count) {
                    char msg[256];
                    snprintf(msg, sizeof(msg),
                             "method '%s' in impl of trait '%s' for '%s': expected %d parameter(s), found %d",
                             fn->name, impl->trait_name,
                             impl->target_name ? impl->target_name : "?",
                             req->param_count, fn->param_count);
                    report_type_error(stmt->line, stmt->column, msg);
                } else {
                    for (int k = 0; k < fn->param_count; k++) {
                        DataType have = fn->parameters[k].type;
                        DataType want = req->param_types ? req->param_types[k] : TYPE_VOID;
                        if (!types_compatible(have, want)) {
                            char msg[256];
                            snprintf(msg, sizeof(msg),
                                     "method '%s' in impl of trait '%s' for '%s': parameter %d expected %s, found %s",
                                     fn->name, impl->trait_name,
                                     impl->target_name ? impl->target_name : "?",
                                     k + 1, datatype_to_string(want), datatype_to_string(have));
                            report_type_error(stmt->line, stmt->column, msg);
                        }
                    }
                }

                if (!types_compatible(fn->return_type, req->return_type)) {
                    char msg[256];
                    snprintf(msg, sizeof(msg),
                             "method '%s' in impl of trait '%s' for '%s': return type expected %s, found %s",
                             fn->name, impl->trait_name,
                             impl->target_name ? impl->target_name : "?",
                             datatype_to_string(req->return_type),
                             datatype_to_string(fn->return_type));
                    report_type_error(stmt->line, stmt->column, msg);
                }
            }
        }
    }

    /* Analyze each method body (unchanged behaviour). */
    for (int i = 0; i < impl->method_count; i++) {
        if (impl->methods[i]) {
            sema_analyze_stmt(analyzer, impl->methods[i]);
        }
    }
}
