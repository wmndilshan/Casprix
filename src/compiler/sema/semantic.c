#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"
#include "compiler/sema/sema_classes.h"
#include "compiler/middle/closure.h"

void init_semantic_analyzer(SemanticAnalyzer* analyzer) {
    analyzer->symbols = ALLOCATE(SymbolTable, 1);
    init_symbol_table(analyzer->symbols);
    analyzer->scope_depth = 0;
    analyzer->current_function_return_type = TYPE_VOID;
    analyzer->current_return_type_info = NULL;
    analyzer->current_lambda_return_type = NULL;
    analyzer->in_function = false;
    analyzer->in_async_function = false;
    analyzer->current_class = NULL;
    analyzer->current_method = NULL;
    analyzer->loop_depth = 0;  // Initialize loop depth tracking
    analyzer->in_finally = false;
    analyzer->match_value = NULL;
    analyzer->in_template = false;
    analyzer->alloc_scope_depth = 0;
    analyzer->module_aliases = NULL;
    analyzer->module_alias_count = 0;
    analyzer->in_lvalue = false;
    analyzer->in_index_base = false;
    analyzer->mir_backend = true;
    init_closure_analyzer();

    analyzer->memory = ALLOCATE(struct SemaMemory, 1);
    memset(analyzer->memory, 0, sizeof(*analyzer->memory));
    escape_analyzer_init(&analyzer->memory->escape);
    drop_planner_init(&analyzer->memory->drops);
    ownership_checker_init(&analyzer->memory->ownership, analyzer);
}

void free_semantic_analyzer(SemanticAnalyzer* analyzer) {
    if (analyzer->module_aliases) {
        for (int i = 0; i < analyzer->module_alias_count; i++) {
            free(analyzer->module_aliases[i]);
        }
        free(analyzer->module_aliases);
        analyzer->module_aliases = NULL;
        analyzer->module_alias_count = 0;
    }
    if (analyzer->symbols) {
        free_symbol_table(analyzer->symbols);
        free(analyzer->symbols);
        analyzer->symbols = NULL;
    }
    if (analyzer->memory) {
        ownership_checker_destroy(&analyzer->memory->ownership);
        linear_view_log_reset(&analyzer->memory->views);
        escape_analyzer_destroy(&analyzer->memory->escape);
        drop_planner_destroy(&analyzer->memory->drops);
        free(analyzer->memory);
        analyzer->memory = NULL;
    }
}

/* The name of statements[index] is taken. Two functions with one name would
 * both be compiled, and calls would reach either of them. */
static void report_repeated_function(Stmt** statements, int index) {
    const char* name = statements[index]->as.function.name;
    for (int i = 0; i < index; i++) {
        if (!statements[i] || statements[i]->type != STMT_FUNCTION ||
            strcmp(statements[i]->as.function.name, name) != 0) continue;
        char msg[256];
        snprintf(msg, sizeof(msg), "Function '%s' already declared", name);
        report_semantic_error(statements[index]->line, statements[index]->column, msg);
        return;
    }
}

bool analyze_program(SemanticAnalyzer* analyzer, Stmt** statements, int count) {
    if (!analyzer || !statements) {
        return false;
    }

    sema_attach_impls(statements, count);

    /* Pass 1: Pre-register all declarations (extern functions, classes,
       top-level functions) so that forward references resolve correctly
       across imported modules. */
    for (int i = 0; i < count; i++) {
        if (!statements[i]) continue;
        report_set_file(statements[i]->file);
        if (statements[i]->type == STMT_INCLUDE &&
            statements[i]->as.include.is_import &&
            statements[i]->as.include.alias) {
            const char* alias = statements[i]->as.include.alias;
            if (sema_is_module_alias(analyzer, alias)) {
                char msg[256];
                snprintf(msg, sizeof(msg), "Duplicate module alias '%s'", alias);
                report_semantic_error(statements[i]->line, statements[i]->column, msg);
            } else {
                analyzer->module_aliases = GROW_ARRAY(char*,
                    analyzer->module_aliases,
                    analyzer->module_alias_count,
                    analyzer->module_alias_count + 1);
                analyzer->module_aliases[analyzer->module_alias_count++] = strdup(alias);
            }
        }
        switch (statements[i]->type) {
            case STMT_EXTERN:
                sema_analyze_extern_stmt(analyzer, statements[i]);
                break;
            case STMT_CLASS:
                sema_register_class(analyzer, statements, count, i);
                break;
            case STMT_ENUM:
                sema_preregister_enum(analyzer, statements[i]);
                break;
            case STMT_UNION:
                sema_preregister_union(analyzer, statements[i]);
                break;
            case STMT_TRAIT:
                sema_preregister_trait(analyzer, statements[i]);
                break;
            case STMT_FUNCTION: {
                /* Pre-register function signature (without body analysis) */
                FunctionStmt* func = &statements[i]->as.function;
                DataType* param_types = NULL;
                if (func->param_count > 0) {
                    param_types = ALLOCATE(DataType, func->param_count);
                    for (int j = 0; j < func->param_count; j++) {
                        param_types[j] = func->parameters[j].type;
                    }
                }
                if (!add_function(analyzer->symbols, func->name, func->return_type,
                                  param_types, func->param_count, analyzer->scope_depth))
                    report_repeated_function(statements, i);
                Symbol* function_symbol = lookup_symbol(analyzer->symbols, func->name);
                sema_record_function_signature(function_symbol, func);
                if (function_symbol) function_symbol->is_template = func->type_param_count > 0;
                if (param_types) free(param_types);
                break;
            }
            default:
                break;
        }
    }

    /* Pass 2: Full analysis of all statements (class bodies, function bodies,
       expressions, etc.).  Externs/classes already registered above will be
       skipped or handled gracefully by the individual analyzers. */
    for (int i = 0; i < count; i++) {
        if (statements[i]) {
            /* Skip externs — already fully handled in pass 1 */
            if (statements[i]->type == STMT_EXTERN || statements[i]->instantiated) continue;
            report_set_file(statements[i]->file);
            sema_analyze_stmt(analyzer, statements[i]);
        }
    }

    report_set_file(0);
    return !had_error;
}
