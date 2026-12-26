/* Lowering of module variables and static class fields: their storage, their
 * initial values, and the release of what they hold when the program ends. */
#include "mir_lower_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

MirValueId mir_lower_global_addr(MirLowerCtx* ctx, const char* name,
                                 MirType* value_type, bool is_const) {
    MirType* storage_type = value_type ? value_type : mir_type_i64(ctx->module);

    if (mir_module_find_global(ctx->module, name) < 0) {
        mir_module_add_global(ctx->module, name, storage_type, is_const);
    }

    return mir_build_global_addr(&ctx->builder, name, storage_type);
}

void mir_lower_own_global(MirLowerCtx* ctx, const char* name) {
    for (int i = 0; i < ctx->managed_global_count; i++)
        if (strcmp(ctx->managed_globals[i], name) == 0) return;
    ctx->managed_globals = realloc(ctx->managed_globals,
        (size_t)(ctx->managed_global_count + 1) * sizeof(ctx->managed_globals[0]));
    ctx->managed_globals[ctx->managed_global_count++] = name;
}

void mir_lower_release_globals(MirLowerCtx* ctx) {
    MirType* ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    for (int i = ctx->managed_global_count - 1; i >= 0; i--) {
        MirValueId slot = mir_build_global_addr(&ctx->builder, ctx->managed_globals[i], ptr_ty);
        mir_build_arc_release(&ctx->builder, mir_build_load(&ctx->builder, slot, ptr_ty));
    }
}

/* A static field is a module variable. The dot keeps its name apart from
 * every variable of the program. */
static const char* static_field_name(MirLowerCtx* ctx, const char* class_name,
                                     const char* field_name) {
    size_t length = strlen(class_name) + strlen(field_name) + 2;
    char* name = (char*)mir_arena_alloc(ctx->module->arena, length);
    snprintf(name, length, "%s.%s", class_name, field_name);
    return name;
}

/* Address of the field named by a non-call EXPR_STATIC_ACCESS. The analyzer has
 * already replaced the class by the one that declares the field. */
MirValueId mir_lower_static_field_slot(MirLowerCtx* ctx, const Expr* expr, MirType** type) {
    const StaticAccessExpr* access = &expr->as.static_access;
    *type = mir_lower_named_type(ctx, expr->data_type, expr->class_name);
    return mir_lower_global_addr(ctx,
        static_field_name(ctx, access->class_name, access->member_name), *type, false);
}

/* The class declaration in `stmt`, unless it is a template that is never used. */
static const ClassStmt* concrete_class(const Stmt* stmt) {
    return stmt && stmt->type == STMT_CLASS && stmt->as.class_stmt.type_param_count == 0
        ? &stmt->as.class_stmt : NULL;
}

/* Returns true if the class has static fields. */
bool mir_lower_register_static_fields(MirLowerCtx* ctx, const Stmt* stmt) {
    const ClassStmt* cls = concrete_class(stmt);
    bool found = false;
    for (int i = 0; cls && i < cls->field_count; i++) {
        const FieldDecl* field = &cls->fields[i];
        const char* name;
        if (!field->is_static) continue;
        found = true;
        if (field->type == TYPE_SLICE || field->type == TYPE_STATIC_ARRAY) {
            mir_lower_error(ctx, "static field '%s.%s' cannot be a %s", cls->name, field->name,
                            field->type == TYPE_SLICE ? "slice" : "fixed-size array");
            continue;
        }
        name = static_field_name(ctx, cls->name, field->name);
        mir_module_add_global(ctx->module, name,
            mir_lower_named_type(ctx, field->type, field->class_name), false);
        if (mir_lower_type_is_arc_class(ctx, field->type, field->class_name))
            mir_lower_own_global(ctx, name);
    }
    return found;
}

/* Static fields get their values before the first module statement runs, in
 * the order of their declaration. Until then a field holds zero. */
void mir_lower_initialize_static_fields(MirLowerCtx* ctx, const Stmt* stmt) {
    const ClassStmt* cls = concrete_class(stmt);
    for (int i = 0; cls && i < cls->field_count; i++) {
        const FieldDecl* field = &cls->fields[i];
        MirType* type;
        MirValueId value;
        MirValueId slot;
        if (!field->is_static || !field->default_value) continue;
        type = mir_lower_named_type(ctx, field->type, field->class_name);
        value = mir_lower_expr(ctx, field->default_value);
        slot = mir_lower_global_addr(ctx, static_field_name(ctx, cls->name, field->name),
                                     type, false);
        if (mir_lower_type_is_arc_class(ctx, field->type, field->class_name))
            mir_lower_store_arc_owned(ctx, slot, value,
                mir_lower_expr_transfers_fresh_arc(ctx, field->default_value));
        else
            mir_build_store(&ctx->builder, slot, mir_lower_coerce_int_width(ctx, value, type));
    }
}

/* Makes every use of a function name in the module mean another one. */
static void rename_function_uses(MirModule* module, const char* from, const char* to) {
    for (MirFunction* func = module->func_list; func; func = func->next_func)
        for (MirBlock* block = func->block_list; block; block = block->next_block)
            for (MirInst* inst = block->first; inst; inst = inst->next) {
                if (inst->opcode == MIR_CALL && inst->as.call.func_name &&
                    strcmp(inst->as.call.func_name, from) == 0)
                    inst->as.call.func_name = to;
                else if (inst->opcode == MIR_CONST_FUNC && inst->as.imm_string &&
                         strcmp(inst->as.imm_string, from) == 0)
                    inst->as.imm_string = to;
            }
}

/* Goes to `unhandled_bb` if `callee`, which was just called, threw. */
static void check_unhandled(MirLowerCtx* ctx, const MirFunction* callee,
                            MirBlock* unhandled_bb) {
    MirBlock* next_bb;
    if (!mir_lower_function_throws(ctx, callee)) return;
    next_bb = mir_function_add_block(ctx->builder.func, "start.next");
    mir_build_condbr(&ctx->builder, mir_lower_exception_pending(ctx), unhandled_bb, next_bb);
    mir_builder_set_block(&ctx->builder, next_bb);
}

/* A program may have both top-level statements and main. The user's function
 * then becomes __casprix_user_main, and main runs the statements first. An
 * exception that reaches either end is reported there, and the exit code is 1. */
void mir_lower_finish_program(MirLowerCtx* ctx, MirFunction* toplevel, MirFunction* user_main) {
    MirModule* module = ctx->module;
    bool throws = mir_lower_function_throws(ctx, toplevel) ||
                  mir_lower_function_throws(ctx, user_main);
    const int count = user_main ? user_main->param_count : 0;
    MirType* ret = user_main ? user_main->return_type : mir_type_void(module);
    MirParam* params = NULL;
    MirValueId* args = NULL;
    MirFunction* wrapper;
    MirBlock* unhandled_bb = NULL;
    MirValueId result = MIR_VALUE_NONE;

    if (!throws && (!toplevel || !user_main)) return;
    if (toplevel) toplevel->name = mir_arena_strdup(module->arena, "__casprix_toplevel");
    if (user_main) {
        user_main->name = mir_arena_strdup(module->arena, "__casprix_user_main");
        /* The program calls its own main, not the wrapper. */
        rename_function_uses(module, "main", user_main->name);
    }
    if (throws && ret->kind == MIR_TYPE_VOID) ret = mir_type_i32(module);
    if (count > 0) {
        params = mir_arena_alloc(module->arena, (size_t)count * sizeof(*params));
        args = mir_arena_alloc(module->arena, (size_t)count * sizeof(*args));
        memcpy(params, user_main->params, (size_t)count * sizeof(*params));
    }
    wrapper = mir_module_add_function(module, "main", ret, params, count);
    for (int i = 0; i < count; i++) args[i] = wrapper->params[i].value_id;
    mir_builder_init(&ctx->builder, module, wrapper);
    mir_builder_set_block(&ctx->builder, mir_function_add_block(wrapper, "entry"));
    if (throws) unhandled_bb = mir_function_add_block(wrapper, "start.unhandled");
    if (toplevel) {
        mir_build_call(&ctx->builder, toplevel->name, NULL, 0, mir_type_void(module));
        check_unhandled(ctx, toplevel, unhandled_bb);
    }
    if (user_main) {
        result = mir_build_call(&ctx->builder, user_main->name, args, count,
                                user_main->return_type);
        check_unhandled(ctx, user_main, unhandled_bb);
        mir_lower_release_globals(ctx); /* without a main, the statements end with this */
    }
    if (ret->kind == MIR_TYPE_VOID) mir_build_ret_void(&ctx->builder);
    else if (result != MIR_VALUE_NONE && user_main->return_type->kind != MIR_TYPE_VOID)
        mir_build_ret(&ctx->builder, result);
    else mir_build_ret(&ctx->builder, mir_build_const_int(&ctx->builder, 0, ret));

    if (!throws) return;
    mir_builder_set_block(&ctx->builder, unhandled_bb);
    mir_lower_report_unhandled(ctx);
    mir_lower_release_globals(ctx);
    mir_build_ret(&ctx->builder, mir_build_const_int(&ctx->builder, 1, ret));
}

void mir_lower_register_global_declaration(MirLowerCtx* ctx, Stmt* stmt) {
    DeclarationStmt* decl;
    Symbol* symbol = NULL;
    MirType* storage_type;

    if (!stmt || (stmt->type != STMT_DECLARATION && stmt->type != STMT_CONST_DECL)) {
        return;
    }

    decl = &stmt->as.declaration;
    if (!decl->name) {
        return;
    }

    if (ctx->symtable) {
        symbol = lookup_symbol(ctx->symtable, decl->name);
    }

    storage_type = mir_lower_declaration_storage_type(ctx, decl, symbol);
    mir_module_add_global(ctx->module, decl->name, storage_type, decl->is_const);
}
