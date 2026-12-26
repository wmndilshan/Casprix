/*
 * Casprix Compiler — AST → MIR Lowering Implementation
 *
 * Core lowering pass: walks the typed AST and emits pre-SSA MIR.
 * Variables are represented as alloca slots; a subsequent mem2reg pass
 * promotes them to SSA values with phi nodes.
 *
 * Key lowering patterns:
 *   let x: i32 = expr   →  %a = alloca i32; %v = <lower expr>; store %a, %v
 *   x + y               →  %l = load %ax; %r = load %ay; %res = add %l, %r
 *   if c { A } else { B } → condbr %c, bb_then, bb_else; bb_merge
 *   while c { body }    →  bb_cond → condbr → bb_body → br bb_cond; bb_exit
 *   match expr { arms }  → switch + conditional branches
 *   obj.method(args)     →  call.virtual or call @mangled_name
 *   |captures| => expr   →  struct_init env; call.indirect
 */

#include "mir_lower_internal.h"
#include "compiler/sema/type_compat.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <limits.h>

/* ================================================================
 * Internal: variable map (name → alloca value)
 * ================================================================ */

static void var_map_reset(MirLowerCtx* ctx) {
    ctx->var_map_count = 0;
    ctx->arc_owned_count = 0;
    ctx->arc_scope_depth = 0;
}

void mir_lower_var_set(MirLowerCtx* ctx, const char* name,
                        MirValueId alloca_id, MirType* type) {
    /* Append so shadowed inner-block bindings restore outer entries cleanly
     * when lower_block resets ctx->var_map_count. mir_lower_var_get searches from
     * the top of the stack. */
    if (ctx->var_map_count >= ctx->var_map_capacity) {
        ctx->var_map_capacity = ctx->var_map_capacity ? ctx->var_map_capacity * 2 : 64;
        ctx->var_map = realloc(ctx->var_map,
                       ctx->var_map_capacity * sizeof(ctx->var_map[0]));
    }
    ctx->var_map[ctx->var_map_count].name = name;
    ctx->var_map[ctx->var_map_count].alloca_id = alloca_id;
    ctx->var_map[ctx->var_map_count].slice_len_id = MIR_VALUE_NONE;
    ctx->var_map[ctx->var_map_count].slice_owner_id = MIR_VALUE_NONE;
    ctx->var_map[ctx->var_map_count].type = type;
    ctx->var_map[ctx->var_map_count].has_array_elem_dt = false;
    ctx->var_map[ctx->var_map_count].array_elem_dt = TYPE_VOID;
    ctx->var_map_count++;
}

bool mir_lower_var_get_elem_type(MirLowerCtx* ctx, const char* name,
                                      DataType* out_dt) {
    for (int i = ctx->var_map_count - 1; i >= 0; i--) {
        if (strcmp(ctx->var_map[i].name, name) == 0) {
            if (ctx->var_map[i].has_array_elem_dt) {
                if (out_dt) *out_dt = ctx->var_map[i].array_elem_dt;
                return true;
            }
            return false;
        }
    }
    return false;
}

void mir_lower_var_set_elem_type(MirLowerCtx* ctx, MirValueId alloca_id,
                                      DataType elem_dt) {
    for (int i = ctx->var_map_count - 1; i >= 0; i--) {
        if (ctx->var_map[i].alloca_id == alloca_id) {
            ctx->var_map[i].has_array_elem_dt = true;
            ctx->var_map[i].array_elem_dt = elem_dt;
            return;
        }
    }
}

MirValueId mir_lower_var_get_slice_len(MirLowerCtx* ctx, const char* name) {
    for (int i = ctx->var_map_count - 1; i >= 0; i--) {
        if (strcmp(ctx->var_map[i].name, name) == 0) {
            return ctx->var_map[i].slice_len_id;
        }
    }
    return MIR_VALUE_NONE;
}

void mir_lower_var_set_slice_len(MirLowerCtx* ctx, MirValueId alloca_id,
                                  MirValueId slice_len_id) {
    for (int i = ctx->var_map_count - 1; i >= 0; i--) {
        if (ctx->var_map[i].alloca_id == alloca_id) {
            ctx->var_map[i].slice_len_id = slice_len_id;
            return;
        }
    }
}

MirValueId mir_lower_var_get(MirLowerCtx* ctx, const char* name, MirType** out_type) {
    for (int i = ctx->var_map_count - 1; i >= 0; i--) {
        if (strcmp(ctx->var_map[i].name, name) == 0) {
            if (out_type) *out_type = ctx->var_map[i].type;
            return ctx->var_map[i].alloca_id;
        }
    }
    if (out_type) *out_type = NULL;
    return MIR_VALUE_NONE;
}

/* Every fail-closed path reports what it could not lower; the pipeline then
 * rejects the module. */
void mir_lower_error(MirLowerCtx* ctx, const char* format, ...) {
    va_list args;
    ctx->error_count++;
    fprintf(stderr, "error(MIR): ");
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
}

/* ================================================================
 * Type mapping: AST DataType → MIR MirType
 * ================================================================ */

MirType* mir_lower_type(MirLowerCtx* ctx, DataType dt) {
    switch (dt) {
        case TYPE_VOID:   return mir_type_void(ctx->module);
        case TYPE_BOOL:   return mir_type_bool(ctx->module);
        case TYPE_I8:     return mir_type_i8(ctx->module);
        case TYPE_I16:    return mir_type_i16(ctx->module);
        case TYPE_I32:    return mir_type_i32(ctx->module);
        case TYPE_I64:    return mir_type_i64(ctx->module);
        case TYPE_U8:     return mir_type_u8(ctx->module);
        case TYPE_U16:    return mir_type_u16(ctx->module);
        case TYPE_U32:    return mir_type_u32(ctx->module);
        case TYPE_U64:    return mir_type_u64(ctx->module);
        case TYPE_I128:
        case TYPE_U128:
            mir_lower_error(ctx, "128-bit integers are not supported");
            /* Keep construction memory-safe; the module is discarded below. */
            return mir_type_void(ctx->module);
        case TYPE_F32:    return mir_type_f32(ctx->module);
        case TYPE_F64:    return mir_type_f64(ctx->module);
        case TYPE_STRING: return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
        case TYPE_CHAR:   return mir_type_u32(ctx->module);  /* UTF-32 codepoint */
        case TYPE_PTR:
        case TYPE_RAWPTR:
        case TYPE_REF:    return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
        case TYPE_CLASS:
        case TYPE_ARRAY:
        case TYPE_STRBUF:
        case TYPE_FUNC:   /* closure object, see mir_lower_closure.c */
        case TYPE_SLICE:  return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
        case TYPE_DYN:    return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
        default:
            mir_lower_error(ctx, "type '%s' has no MIR representation", datatype_to_string(dt));
            return mir_type_void(ctx->module);
    }
}

/* Enum values share TYPE_CLASS with objects but are plain 64-bit tags. */
MirType* mir_lower_named_type(MirLowerCtx* ctx, DataType dt, const char* class_name) {
    if (dt == TYPE_CLASS && mir_lower_is_enum(ctx, class_name))
        return mir_type_i64(ctx->module);
    return mir_lower_type(ctx, dt);
}

static MirType* lower_type_info(MirLowerCtx* ctx, TypeInfo* info) {
    if (!info) {
        return NULL;
    }

    if (info->base == TYPE_STATIC_ARRAY) {
        MirType* elem;
        if (!info->element_type || info->static_size < 1) {
            mir_lower_error(ctx, "invalid static array type");
            return mir_type_void(ctx->module);
        }
        elem = lower_type_info(ctx, info->element_type);
        if (!elem) {
            mir_lower_error(ctx, "invalid static array type");
            return mir_type_void(ctx->module);
        }
        return mir_type_array(ctx->module, elem, info->static_size);
    }

    return mir_lower_named_type(ctx, info->base, info->type_name);
}

static MirType* lower_expr_type(MirLowerCtx* ctx, Expr* expr) {
    MirType* info_type;

    if (!expr) {
        return mir_type_void(ctx->module);
    }

    info_type = lower_type_info(ctx, expr->type_info);
    if (info_type) {
        return info_type;
    }

    return mir_lower_named_type(ctx, expr->data_type, expr->class_name);
}

static bool symbol_is_global_variable(Symbol* symbol) {
    return symbol &&
           symbol->kind == SYMBOL_VARIABLE &&
           symbol->scope_depth == 0;
}

static MirType* lower_symbol_storage_type(MirLowerCtx* ctx, Symbol* symbol) {
    int global_idx;

    if (!symbol) {
        return NULL;
    }

    global_idx = mir_module_find_global(ctx->module, symbol->name);
    if (global_idx >= 0 && ctx->module->globals[global_idx].type) {
        return ctx->module->globals[global_idx].type;
    }

    return mir_lower_named_type(ctx, symbol->type,
                                symbol->class_info ? symbol->class_info->name : NULL);
}

static MirType* lower_declaration_storage_type(MirLowerCtx* ctx,
                                               DeclarationStmt* decl,
                                               Symbol* symbol) {
    MirType* var_type = lower_type_info(ctx, decl->type_info);

    if (!var_type && decl->initializer && decl->initializer->type_info) {
        var_type = lower_type_info(ctx, decl->initializer->type_info);
    }

    if (!var_type && decl->type == TYPE_SLICE && symbol &&
        symbol->has_heap_array_elem_type) {
        DataType et = symbol->heap_array_elem_type;
        if (et == TYPE_BOOL || et == TYPE_I8 || et == TYPE_U8 ||
            et == TYPE_I16 || et == TYPE_U16 || et == TYPE_I32 ||
            et == TYPE_U32 || et == TYPE_I64 || et == TYPE_U64 ||
            et == TYPE_F32 || et == TYPE_F64) {
            var_type = mir_type_ptr(ctx->module, mir_lower_type(ctx, et));
        }
    }

    if (!var_type) {
        const char* class_name = decl->class_name ? decl->class_name
            : decl->initializer ? decl->initializer->class_name : NULL;
        var_type = mir_lower_named_type(ctx, decl->type, class_name);
    }

    return var_type;
}

static MirValueId lower_global_addr(MirLowerCtx* ctx, const char* name,
                                    MirType* value_type, bool is_const) {
    MirType* storage_type = value_type ? value_type : mir_type_i64(ctx->module);

    if (mir_module_find_global(ctx->module, name) < 0) {
        mir_module_add_global(ctx->module, name, storage_type, is_const);
    }

    return mir_build_global_addr(&ctx->builder, name, storage_type);
}

static void own_global(MirLowerCtx* ctx, const char* name) {
    for (int i = 0; i < ctx->managed_global_count; i++)
        if (strcmp(ctx->managed_globals[i], name) == 0) return;
    ctx->managed_globals = realloc(ctx->managed_globals,
        (size_t)(ctx->managed_global_count + 1) * sizeof(ctx->managed_globals[0]));
    ctx->managed_globals[ctx->managed_global_count++] = name;
}

static void release_globals(MirLowerCtx* ctx) {
    MirType* ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    for (int i = ctx->managed_global_count - 1; i >= 0; i--) {
        MirValueId slot = mir_build_global_addr(&ctx->builder, ctx->managed_globals[i], ptr_ty);
        mir_build_arc_release(&ctx->builder, mir_build_load(&ctx->builder, slot, ptr_ty));
    }
}

static MirValueId coerce_int_width(MirLowerCtx* ctx, MirValueId val, MirType* target);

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
static MirValueId static_field_slot(MirLowerCtx* ctx, const Expr* expr, MirType** type) {
    const StaticAccessExpr* access = &expr->as.static_access;
    *type = mir_lower_named_type(ctx, expr->data_type, expr->class_name);
    return lower_global_addr(ctx,
        static_field_name(ctx, access->class_name, access->member_name), *type, false);
}

/* The class declaration in `stmt`, unless it is a template that is never used. */
static const ClassStmt* concrete_class(const Stmt* stmt) {
    return stmt && stmt->type == STMT_CLASS && stmt->as.class_stmt.type_param_count == 0
        ? &stmt->as.class_stmt : NULL;
}

/* Returns true if the class has static fields. */
static bool register_static_fields(MirLowerCtx* ctx, const Stmt* stmt) {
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
            own_global(ctx, name);
    }
    return found;
}

/* Static fields get their values before the first module statement runs, in
 * the order of their declaration. Until then a field holds zero. */
static void initialize_static_fields(MirLowerCtx* ctx, const Stmt* stmt) {
    const ClassStmt* cls = concrete_class(stmt);
    for (int i = 0; cls && i < cls->field_count; i++) {
        const FieldDecl* field = &cls->fields[i];
        MirType* type;
        MirValueId value;
        MirValueId slot;
        if (!field->is_static || !field->default_value) continue;
        type = mir_lower_named_type(ctx, field->type, field->class_name);
        value = mir_lower_expr(ctx, field->default_value);
        slot = lower_global_addr(ctx, static_field_name(ctx, cls->name, field->name), type, false);
        if (mir_lower_type_is_arc_class(ctx, field->type, field->class_name))
            mir_lower_store_arc_owned(ctx, slot, value,
                mir_lower_expr_transfers_fresh_arc(ctx, field->default_value));
        else
            mir_build_store(&ctx->builder, slot, coerce_int_width(ctx, value, type));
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

/* A program may have both top-level statements and main. The user's function
 * then becomes __casprix_user_main, and main runs the statements first. */
static void wrap_user_main(MirLowerCtx* ctx, MirFunction* user_main) {
    MirModule* module = ctx->module;
    const int count = user_main->param_count;
    MirType* ret = user_main->return_type;
    MirParam* params = NULL;
    MirValueId* args = NULL;
    MirFunction* wrapper;
    MirValueId result;

    user_main->name = mir_arena_strdup(module->arena, "__casprix_user_main");
    /* The program calls its own main, not the wrapper. */
    rename_function_uses(module, "main", user_main->name);
    if (count > 0) {
        params = mir_arena_alloc(module->arena, (size_t)count * sizeof(*params));
        args = mir_arena_alloc(module->arena, (size_t)count * sizeof(*args));
        memcpy(params, user_main->params, (size_t)count * sizeof(*params));
    }
    wrapper = mir_module_add_function(module, "main", ret, params, count);
    for (int i = 0; i < count; i++) args[i] = wrapper->params[i].value_id;
    mir_builder_init(&ctx->builder, module, wrapper);
    mir_builder_set_block(&ctx->builder, mir_function_add_block(wrapper, "entry"));
    mir_build_call(&ctx->builder, "__casprix_toplevel", NULL, 0, mir_type_void(module));
    result = mir_build_call(&ctx->builder, user_main->name, args, count, ret);
    release_globals(ctx);
    if (ret && ret->kind != MIR_TYPE_VOID) mir_build_ret(&ctx->builder, result);
    else mir_build_ret_void(&ctx->builder);
}

static void register_global_declaration(MirLowerCtx* ctx, Stmt* stmt) {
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

    storage_type = lower_declaration_storage_type(ctx, decl, symbol);
    mir_module_add_global(ctx->module, decl->name, storage_type, decl->is_const);
}

/* ================================================================
 * Expression lowering — recursive descent
 * ================================================================ */

static MirValueId lower_literal(MirLowerCtx* ctx, Expr* expr) {
    LiteralExpr* lit = &expr->as.literal;
    switch (lit->type) {
        case TYPE_I32:
        case TYPE_I64:
        case TYPE_I8:
        case TYPE_I16:
            return mir_build_const_int(&ctx->builder, lit->value.int_value,
                                       mir_lower_type(ctx, lit->type));
        case TYPE_U8:
        case TYPE_U16:
        case TYPE_U32:
        case TYPE_U64:
            return mir_build_const_int(&ctx->builder, lit->value.int_value,
                                       mir_lower_type(ctx, lit->type));
        case TYPE_F32:
        case TYPE_F64:
            return mir_build_const_float(&ctx->builder, lit->value.float_value,
                                         mir_lower_type(ctx, lit->type));
        case TYPE_BOOL:
            return mir_build_const_bool(&ctx->builder, lit->value.bool_value);
        case TYPE_STRING:
            return mir_build_const_string(&ctx->builder,
                     lit->value.string_value ? lit->value.string_value : "");
        default:
            return mir_build_const_int(&ctx->builder, lit->value.int_value,
                                       mir_type_i64(ctx->module));
    }
}

/* Address of a local or module-level variable; MIR_VALUE_NONE if neither. */
static MirValueId variable_slot(MirLowerCtx* ctx, const char* name, MirType** type) {
    MirValueId slot = mir_lower_var_get(ctx, name, type);
    Symbol* symbol;
    if (slot != MIR_VALUE_NONE || !ctx->symtable) return slot;
    symbol = lookup_symbol(ctx->symtable, name);
    if (!symbol_is_global_variable(symbol)) return MIR_VALUE_NONE;
    *type = lower_symbol_storage_type(ctx, symbol);
    return lower_global_addr(ctx, name, *type, symbol->is_const);
}

static MirValueId lower_variable(MirLowerCtx* ctx, Expr* expr) {
    VariableExpr* var = &expr->as.variable;
    MirType* var_type = NULL;
    MirValueId alloca_id = variable_slot(ctx, var->name, &var_type);

    if (alloca_id == MIR_VALUE_NONE) {
        Symbol* symbol = ctx->symtable ? lookup_symbol(ctx->symtable, var->name) : NULL;
        if (symbol && symbol->kind == SYMBOL_FUNCTION)
            return mir_lower_function_reference(ctx, expr);
        mir_lower_error(ctx, "'%s' is not reachable from this function", var->name);
        return mir_build_const_int(&ctx->builder, 0, mir_type_i64(ctx->module));
    }

    if (var->is_move) {
        /* Move: transfer ownership and clear the slot so path-agnostic
         * scope releases become null no-ops (safe across branches). */
        MirType* load_ty = var_type ? var_type : mir_type_i64(ctx->module);
        MirValueId loaded = mir_build_load(&ctx->builder, alloca_id, load_ty);
        MirValueId cleared = mir_build_const_null(&ctx->builder,
            mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
        mir_build_store(&ctx->builder, alloca_id, cleared);
        return mir_build_move(&ctx->builder, loaded);
    }

    /* The alloca result is the object's address. Aggregates have no scalar
     * SSA form, so a use of the variable is that address. */
    if (var_type && (var_type->kind == MIR_TYPE_ARRAY ||
                     var_type->kind == MIR_TYPE_STRUCT)) {
        return alloca_id;
    }

    return mir_build_load(&ctx->builder, alloca_id,
                          var_type ? var_type : mir_type_i64(ctx->module));
}

/* Calls a runtime helper that borrows its operands, declaring it on first use. */
MirValueId mir_lower_runtime_call(MirLowerCtx* ctx, const char* name,
                                         MirType* ret_type,
                                         MirType** param_types, int n_params,
                                         MirValueId* args) {
    MirFunction* fn = mir_module_find_function(ctx->module, name);
    if (!fn) {
        MirParam* params = NULL;
        if (n_params > 0) {
            params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                                                (size_t)n_params * sizeof(MirParam));
            for (int i = 0; i < n_params; i++) {
                params[i].name = i == 0 ? "a" : "b";
                params[i].type = param_types[i];
                params[i].value_id = MIR_VALUE_NONE;
            }
        }
        fn = mir_module_add_function(ctx->module, name, ret_type, params, n_params);
        if (fn) {
            fn->is_extern = true;
            fn->noncapturing = true;
        }
    }
    return mir_build_call(&ctx->builder, name, args, n_params, ret_type);
}

static int mir_int_bits(MirTypeKind k) {
    switch (k) {
        case MIR_TYPE_I8:  case MIR_TYPE_U8:  return 8;
        case MIR_TYPE_I16: case MIR_TYPE_U16: return 16;
        case MIR_TYPE_I32: case MIR_TYPE_U32: return 32;
        case MIR_TYPE_I64: case MIR_TYPE_U64: return 64;
        default: return 0;
    }
}

static bool mir_int_unsigned(MirTypeKind k) {
    return k == MIR_TYPE_U8 || k == MIR_TYPE_U16 ||
           k == MIR_TYPE_U32 || k == MIR_TYPE_U64;
}

/* Integer width conversion at a typed destination. MIR stores, returns and
 * binary operands need exactly matching widths. */
static MirValueId coerce_int_width(MirLowerCtx* ctx, MirValueId val,
                                          MirType* target_ty) {
    MirType* src_ty = mir_function_value_type(ctx->builder.func, val);
    if (!src_ty || !target_ty || src_ty->kind == target_ty->kind) return val;
    int sb = mir_int_bits(src_ty->kind);
    int tb = mir_int_bits(target_ty->kind);
    if (sb > 0 && tb > 0) {
        if (tb < sb) return mir_build_trunc(&ctx->builder, val, target_ty);
        if (tb > sb) {
            return mir_int_unsigned(src_ty->kind)
                ? mir_build_zext(&ctx->builder, val, target_ty)
                : mir_build_sext(&ctx->builder, val, target_ty);
        }
    }
    return val;
}

/* The right operand of && and || runs only when the left one does not already
 * decide the result. */
static MirValueId lower_logical(MirLowerCtx* ctx, const BinaryExpr* bin) {
    bool is_and = bin->operator == TOKEN_AND;
    MirType* bool_type = mir_type_bool(ctx->module);
    MirValueId result = mir_build_alloca(&ctx->builder, bool_type);
    MirBlock* right_bb = mir_function_add_block(ctx->builder.func, is_and ? "and.rhs" : "or.rhs");
    MirBlock* end_bb = mir_function_add_block(ctx->builder.func, is_and ? "and.end" : "or.end");
    MirValueId left = mir_lower_expr(ctx, bin->left);

    mir_build_store(&ctx->builder, result, left);
    mir_build_condbr(&ctx->builder, left, is_and ? right_bb : end_bb,
                     is_and ? end_bb : right_bb);
    mir_builder_set_block(&ctx->builder, right_bb);
    mir_build_store(&ctx->builder, result, mir_lower_expr(ctx, bin->right));
    mir_build_br(&ctx->builder, end_bb);
    mir_builder_set_block(&ctx->builder, end_bb);
    return mir_build_load(&ctx->builder, result, bool_type);
}

static MirValueId lower_binary(MirLowerCtx* ctx, Expr* expr) {
    BinaryExpr* bin = &expr->as.binary;
    if (bin->operator == TOKEN_AND || bin->operator == TOKEN_OR) return lower_logical(ctx, bin);
    MirValueId lhs = mir_lower_expr(ctx, bin->left);
    bool lhs_held = mir_lower_expr_may_call(bin->right)
        ? mir_lower_hold(ctx, bin->left, lhs)
        : mir_lower_expr_transfers_fresh_arc(ctx, bin->left);
    MirValueId rhs = mir_lower_expr(ctx, bin->right);

    if (bin->left->data_type == TYPE_STRING || bin->right->data_type == TYPE_STRING) {
        MirType* ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
        MirType* ptypes[2] = { ptr_ty, ptr_ty };
        MirValueId args[2] = { lhs, rhs };
        bool rhs_fresh = mir_lower_expr_transfers_fresh_arc(ctx, bin->right);
        if (bin->operator == TOKEN_PLUS ||
            bin->operator == TOKEN_EQUAL ||
            bin->operator == TOKEN_NOT_EQUAL) {
            MirValueId result;
            if (bin->operator == TOKEN_PLUS) {
                result = mir_lower_runtime_call(ctx, "casprix_native_str_concat",
                                                ptr_ty, ptypes, 2, args);
            } else {
                result = mir_lower_runtime_call(ctx, "casprix_native_str_eq",
                                                mir_type_bool(ctx->module), ptypes, 2, args);
                if (bin->operator == TOKEN_NOT_EQUAL)
                    result = mir_build_cmp_eq(&ctx->builder, result,
                                              mir_build_const_bool(&ctx->builder, false));
            }
            if (lhs_held) mir_build_arc_release(&ctx->builder, lhs);
            if (rhs_fresh) mir_build_arc_release(&ctx->builder, rhs);
            return result;
        }
    }

    MirType* lhs_type = mir_function_value_type(ctx->builder.func, lhs);
    MirType* rhs_type = mir_function_value_type(ctx->builder.func, rhs);
    bool is_float = mir_type_is_float(lhs_type) || mir_type_is_float(rhs_type) ||
                    bin->left->data_type == TYPE_F32 || bin->left->data_type == TYPE_F64 ||
                    bin->right->data_type == TYPE_F32 || bin->right->data_type == TYPE_F64;

    /* Mixed-width integers compute at the wider width. A shift keeps the width
     * of its left operand. */
    if (lhs_type && rhs_type && bin->operator != TOKEN_LSHIFT && bin->operator != TOKEN_RSHIFT) {
        int lhs_bits = mir_int_bits(lhs_type->kind);
        int rhs_bits = mir_int_bits(rhs_type->kind);
        if (lhs_bits > 0 && rhs_bits > lhs_bits) lhs = coerce_int_width(ctx, lhs, rhs_type);
        else if (rhs_bits > 0 && lhs_bits > rhs_bits) rhs = coerce_int_width(ctx, rhs, lhs_type);
    }

    switch (bin->operator) {
        case TOKEN_PLUS:  return is_float ? mir_build_fadd(&ctx->builder, lhs, rhs)
                                          : mir_build_add(&ctx->builder, lhs, rhs);
        case TOKEN_MINUS: return is_float ? mir_build_fsub(&ctx->builder, lhs, rhs)
                                          : mir_build_sub(&ctx->builder, lhs, rhs);
        case TOKEN_STAR:  return is_float ? mir_build_fmul(&ctx->builder, lhs, rhs)
                                          : mir_build_mul(&ctx->builder, lhs, rhs);
        case TOKEN_SLASH: return is_float ? mir_build_fdiv(&ctx->builder, lhs, rhs)
                                          : mir_build_div(&ctx->builder, lhs, rhs);
        case TOKEN_PERCENT: return mir_build_mod(&ctx->builder, lhs, rhs);
        case TOKEN_LSHIFT: return mir_build_shl(&ctx->builder, lhs, rhs);
        case TOKEN_RSHIFT:
            return type_is_unsigned(bin->left->data_type)
                ? mir_build_ushr(&ctx->builder, lhs, rhs)
                : mir_build_shr(&ctx->builder, lhs, rhs);

        case TOKEN_EQUAL:       return mir_build_cmp_eq(&ctx->builder, lhs, rhs);
        case TOKEN_NOT_EQUAL:  return mir_build_cmp_ne(&ctx->builder, lhs, rhs);
        case TOKEN_LESS:        return mir_build_cmp_lt(&ctx->builder, lhs, rhs);
        case TOKEN_LESS_EQUAL:  return mir_build_cmp_le(&ctx->builder, lhs, rhs);
        case TOKEN_GREATER:     return mir_build_cmp_gt(&ctx->builder, lhs, rhs);
        case TOKEN_GREATER_EQUAL: return mir_build_cmp_ge(&ctx->builder, lhs, rhs);

        case TOKEN_BITAND:    return mir_build_and(&ctx->builder, lhs, rhs);
        case TOKEN_PIPE:      return mir_build_or(&ctx->builder, lhs, rhs);
        case TOKEN_BITXOR:    return mir_build_xor(&ctx->builder, lhs, rhs);

        default:
            return mir_build_add(&ctx->builder, lhs, rhs); /* fallback */
    }
}

static MirValueId lower_unary(MirLowerCtx* ctx, Expr* expr) {
    UnaryExpr* un = &expr->as.unary;

    switch (un->operator) {
        case TOKEN_MINUS: {
            MirValueId operand = mir_lower_expr(ctx, un->operand);
            bool is_float = (un->operand->data_type == TYPE_F32 ||
                            un->operand->data_type == TYPE_F64);
            return is_float ? mir_build_fneg(&ctx->builder, operand)
                            : mir_build_neg(&ctx->builder, operand);
        }
        case TOKEN_NOT: {
            MirValueId operand = mir_lower_expr(ctx, un->operand);
            return mir_build_logic_not(&ctx->builder, operand);
        }
        case TOKEN_BITNOT: {
            MirValueId operand = mir_lower_expr(ctx, un->operand);
            return mir_build_not(&ctx->builder, operand);
        }
        case TOKEN_BITAND: {
            /* Prefer place-based borrows for locals so MIR_BORROW/_MUT
             * retain storage identity through mem2reg (address-taken
             * allocas are non-promotable). Loading first then borrowing
             * the rvalue loses place identity (Phase 0 DEF-009). */
            if (un->operand && un->operand->type == EXPR_VARIABLE &&
                !un->operand->as.variable.is_move) {
                MirType* var_type = NULL;
                MirValueId place = mir_lower_var_get(ctx, un->operand->as.variable.name,
                                               &var_type);
                if (place != MIR_VALUE_NONE) {
                    return un->is_mut
                        ? mir_build_borrow_mut(&ctx->builder, place)
                        : mir_build_borrow(&ctx->builder, place);
                }
            }
            MirValueId operand = mir_lower_expr(ctx, un->operand);
            return un->is_mut
                ? mir_build_borrow_mut(&ctx->builder, operand)
                : mir_build_borrow(&ctx->builder, operand);
        }
        default: {
            MirValueId operand = mir_lower_expr(ctx, un->operand);
            return operand;
        }
    }
}

static MirValueId lower_call(MirLowerCtx* ctx, Expr* expr) {
    CallExpr* call = &expr->as.call;

    if (mir_lower_is_strbuf_constructor(ctx, expr))
        return mir_lower_strbuf_constructor(ctx, expr);

    if (call->callee &&
        call->callee->type == EXPR_VARIABLE &&
        call->callee->as.variable.name &&
        strcmp(call->callee->as.variable.name, "drop") == 0) {
        if (call->arg_count == 1 && call->arguments[0] &&
            call->arguments[0]->type == EXPR_VARIABLE &&
            call->arguments[0]->as.variable.name) {
            const char* name = call->arguments[0]->as.variable.name;
            MirType* vt = NULL;
            MirValueId aid = variable_slot(ctx, name, &vt);
            if (aid == MIR_VALUE_NONE) {
                mir_lower_error(ctx, "'%s' is not reachable from this function", name);
            } else {
                MirValueId cur = mir_build_load(&ctx->builder, aid,
                    vt ? vt : mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
                MirValueId nul = mir_build_const_null(&ctx->builder,
                    vt ? vt : mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
                mir_build_store(&ctx->builder, aid, nul);
                mir_build_drop(&ctx->builder, cur);
            }
        }
        return MIR_VALUE_NONE;
    }

    if (call->callee &&
        call->callee->type == EXPR_VARIABLE &&
        call->callee->as.variable.name &&
        strcmp(call->callee->as.variable.name, "dyn") == 0) {
        if (call->arg_count == 1) {
            DataType arg_type = call->arguments[0] ? call->arguments[0]->data_type : TYPE_ERROR;
            if (arg_type == TYPE_DYN ||
                arg_type == TYPE_CLASS ||
                arg_type == TYPE_STRING ||
                arg_type == TYPE_PTR ||
                arg_type == TYPE_RAWPTR ||
                arg_type == TYPE_REF ||
                arg_type == TYPE_FUNC) {
                return mir_lower_expr(ctx, call->arguments[0]);
            }
        }
        return mir_build_const_null(&ctx->builder,
                                    mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    }

    MirType* ret_type = lower_expr_type(ctx, expr);
    MirCallArgs args;
    if (call->name && ctx->symtable &&
        mir_lower_var_get(ctx, call->name, NULL) == MIR_VALUE_NONE) {
        Symbol* direct = lookup_symbol(ctx->symtable, call->name);
        if (direct && direct->kind == SYMBOL_FUNCTION) {
            MirCallSig sig = { direct->param_types, direct->param_ownerships,
                               direct->param_count, direct->is_extern };
            MirValueId result;
            mir_lower_call_args(ctx, call->arguments, call->arg_count, &sig, 0, &args);
            result = mir_build_call(&ctx->builder, call->name, args.args, args.count, ret_type);
            mir_lower_release_temps(ctx, &args);
            return result;
        }
    }

    if (!call->callee) return MIR_VALUE_NONE;
    return mir_lower_closure_call(ctx, expr);
}

static const char* lower_object_class_name(const Expr* object) {
    if (!object) return NULL;
    if (object->class_name) return object->class_name;
    switch (object->type) {
        case EXPR_THIS: return object->as.this_expr.class_name;
        case EXPR_NEW:  return object->as.new_expr.class_name;
        default:        return NULL;
    }
}

/* Address of `member_name` inside the already lowered `object_value`. */
static MirValueId lower_field_ptr(MirLowerCtx* ctx, const Expr* object,
                                  MirValueId object_value, const char* member_name) {
    const char* class_name = lower_object_class_name(object);
    ClassSymbol* cls = ctx->symtable && class_name
        ? lookup_class(ctx->symtable, class_name) : NULL;
    FieldSymbol* field = cls && member_name ? find_field(cls, member_name) : NULL;
    if (!field || field->offset < 0) {
        mir_lower_error(ctx, "cannot locate field '%s' of '%s'",
                        member_name ? member_name : "?", class_name ? class_name : "?");
        return object_value;
    }
    return mir_build_get_field_ptr(&ctx->builder, object_value, field->offset / 8);
}

static MirCallSig method_signature(const MethodSymbol* method) {
    MirCallSig sig = { NULL, NULL, 0, false };
    if (method) {
        sig.types = method->param_types;
        sig.owns = method->param_ownerships;
        sig.count = method->param_count;
    }
    return sig;
}

static bool declares_method(const ClassSymbol* cls, const char* name) {
    for (int i = 0; i < cls->method_count; i++)
        if (strcmp(cls->methods[i].name, name) == 0) return true;
    return false;
}

/* True if an object seen as a `cls` can have its own version of the method. */
static bool is_overridden_below(MirLowerCtx* ctx, ClassSymbol* cls, const char* name) {
    for (int i = 0; i < ctx->symtable->count; i++) {
        const Symbol* symbol = ctx->symtable->symbols[i];
        if (symbol->kind == SYMBOL_CLASS && symbol->class_info &&
            is_subclass_of(symbol->class_info, cls) &&
            declares_method(symbol->class_info, name))
            return true;
    }
    return false;
}

static const char* method_symbol(MirLowerCtx* ctx, const char* class_name, const char* name) {
    size_t length = strlen(class_name) + strlen(name) + 2;
    char* symbol = (char*)mir_arena_alloc(ctx->module->arena, length);
    snprintf(symbol, length, "%s_%s", class_name, name);
    return symbol;
}

/* Calls a method on an object that is already evaluated. The receiver is lent
 * to the method, never transferred. With `dispatch` the object's own class
 * picks the implementation; otherwise it is the one `cls` has. */
static MirValueId lower_method_call(MirLowerCtx* ctx, Expr* expr, MirValueId self,
                                    ClassSymbol* cls, const char* class_name, const char* name,
                                    Expr** arguments, int arg_count, bool dispatch) {
    ClassSymbol* owner = NULL;
    MethodSymbol* method = cls ? find_method_owner(cls, name, &owner) : NULL;
    MirCallSig sig = method_signature(method);
    MirType* result = mir_lower_named_type(ctx, expr->data_type, expr->class_name);
    MirCallArgs args;
    MirValueId value;

    mir_lower_call_args(ctx, arguments, arg_count, &sig, 1, &args);
    args.args[0] = self;
    if (dispatch && method && method->vtable_index >= 0) {
        MirType** params = (MirType**)mir_arena_alloc(ctx->module->arena,
                                                      (size_t)args.count * sizeof(MirType*));
        /* The parameter slots of the declared method; overrides have the same. */
        for (int i = 0; i < args.count; i++)
            params[i] = mir_function_value_type(ctx->builder.func, args.args[i]);
        value = mir_build_call_indirect(&ctx->builder,
            mir_build_method_addr(&ctx->builder, self, method->vtable_index,
                                  mir_type_func(ctx->module, result, params, args.count)),
            args.args, args.count, result);
    } else {
        value = mir_build_call(&ctx->builder,
            method_symbol(ctx, owner ? owner->name : class_name, name),
            args.args, args.count, result);
    }
    mir_lower_release_temps(ctx, &args);
    return value;
}

static MirValueId lower_this(MirLowerCtx* ctx) {
    MirType* type = NULL;
    MirValueId slot = mir_lower_var_get(ctx, "this", &type);
    if (slot == MIR_VALUE_NONE) return MIR_VALUE_NONE;
    return mir_build_load(&ctx->builder, slot,
        type ? type : mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
}

/* `super` is `this` with members looked up from the parent class. The method is
 * fixed: calling back through the object would reach the override again. */
static MirValueId lower_super(MirLowerCtx* ctx, Expr* expr) {
    SuperExpr* super_expr = &expr->as.super_expr;
    ClassSymbol* owner = super_expr->owner_class && ctx->symtable
        ? lookup_class(ctx->symtable, super_expr->owner_class) : NULL;
    MirValueId self = lower_this(ctx);
    FieldSymbol* field;
    if (!owner || self == MIR_VALUE_NONE) {
        mir_lower_error(ctx, "'super.%s' is not reachable from this function",
                        super_expr->member_name);
        return mir_build_const_int(&ctx->builder, 0, mir_type_i64(ctx->module));
    }
    if (super_expr->is_method_call)
        return lower_method_call(ctx, expr, self, owner, owner->name, super_expr->member_name,
                                 super_expr->arguments, super_expr->arg_count, false);
    field = find_field(owner, super_expr->member_name);
    if (!field || field->offset < 0) {
        mir_lower_error(ctx, "cannot locate field '%s' of '%s'", super_expr->member_name,
                        owner->name);
        return self;
    }
    return mir_build_load(&ctx->builder,
        mir_build_get_field_ptr(&ctx->builder, self, field->offset / 8),
        mir_lower_named_type(ctx, expr->data_type, expr->class_name));
}

static MirValueId lower_member_access(MirLowerCtx* ctx, Expr* expr) {
    MemberAccessExpr* ma = &expr->as.member;

    if (ma->object->data_type == TYPE_STRBUF) return mir_lower_strbuf_method(ctx, expr);

    if (ma->is_method_call) {
        const char* class_name = lower_object_class_name(ma->object);
        ClassSymbol* cls = ctx->symtable && class_name
            ? lookup_class(ctx->symtable, class_name) : NULL;
        /* The class of a new object is known; nothing else has to be looked up. */
        bool dispatch = cls && ma->object->type != EXPR_NEW &&
                        is_overridden_below(ctx, cls, ma->member_name);
        MirValueId self;
        MirValueId result;
        bool held;
        if (!class_name) class_name = "Object";
        self = mir_lower_expr(ctx, ma->object);
        held = mir_lower_hold(ctx, ma->object, self);
        result = lower_method_call(ctx, expr, self, cls, class_name, ma->member_name,
                                   ma->arguments, ma->arg_count, dispatch);
        if (held) mir_build_arc_release(&ctx->builder, self);
        return result;
    } else {
        /* Field access in expression position yields the field value. */
        MirValueId object = mir_lower_expr(ctx, ma->object);
        MirValueId field_ptr = lower_field_ptr(ctx, ma->object, object, ma->member_name);
        MirType* field_type = mir_lower_named_type(ctx, expr->data_type, expr->class_name);
        MirValueId value = mir_build_load(&ctx->builder, field_ptr, field_type);
        if (mir_lower_expr_transfers_fresh_arc(ctx, ma->object)) {
            if (mir_lower_type_is_arc_class(ctx, expr->data_type, expr->class_name))
                mir_build_arc_retain(&ctx->builder, value);
            mir_build_arc_release(&ctx->builder, object);
        }
        return value;
    }
}

/* Heap arrays reserve slot 0 for the backend metadata pointer
 * (CvmObjHeader* / CasprixNativeClassInfo*) and slot 1 for the element
 * count, so source indexes are biased by 2. Static arrays and slices are
 * zero-based. */
static bool index_uses_length_slot(DataType dt) {
    return dt != TYPE_SLICE && dt != TYPE_STATIC_ARRAY;
}

static int32_t heap_array_elem_size(DataType dt) {
    switch (dt) {
        case TYPE_BOOL:
        case TYPE_I8:
        case TYPE_U8:
            return 1;
        case TYPE_I16:
        case TYPE_U16:
            return 2;
        case TYPE_I32:
        case TYPE_U32:
        case TYPE_CHAR:
        case TYPE_F32:
            return 4;
        case TYPE_I64:
        case TYPE_U64:
        case TYPE_F64:
        case TYPE_CLASS:
        case TYPE_STRING:
        case TYPE_ARRAY:
        case TYPE_PTR:
        case TYPE_RAWPTR:
        case TYPE_REF:
        case TYPE_DYN:
        default:
            return 8;
    }
}

bool mir_lower_scalar_elem_type(DataType dt) {
    return dt == TYPE_BOOL || dt == TYPE_I8 || dt == TYPE_U8 ||
           dt == TYPE_I16 || dt == TYPE_U16 || dt == TYPE_I32 ||
           dt == TYPE_U32 || dt == TYPE_I64 || dt == TYPE_U64 ||
           dt == TYPE_F32 || dt == TYPE_F64;
}

static bool expr_heap_array_elem_type(MirLowerCtx* ctx, Expr* expr, DataType* out_dt) {
    if (!expr || !out_dt) return false;
    if (expr->type == EXPR_ARRAY_LITERAL) {
        *out_dt = expr->as.array_literal.element_type;
        return true;
    }
    if (expr->type == EXPR_VARIABLE && expr->as.variable.name) {
        if (mir_lower_var_get_elem_type(ctx, expr->as.variable.name, out_dt)) {
            return true;
        }
        if (ctx->symtable) {
            Symbol* sym = lookup_symbol(ctx->symtable, expr->as.variable.name);
            if (sym && sym->has_heap_array_elem_type) {
                *out_dt = sym->heap_array_elem_type;
                return true;
            }
        }
    }
    if (expr->type == EXPR_INDEX && expr->as.index.array) {
        if (array_type_element(expr->type_info)) {
            *out_dt = array_type_element(expr->type_info)->base;
            return true;
        }
        return expr_heap_array_elem_type(ctx, expr->as.index.array, out_dt);
    }
    if (array_type_element(expr->type_info)) {
        *out_dt = array_type_element(expr->type_info)->base;
        return true;
    }
    return false;
}

static MirType* heap_array_data_ptr_type(MirLowerCtx* ctx, Expr* arr_expr,
                                         DataType fallback_dt, const char* class_name) {
    DataType elem_dt = fallback_dt;
    if (expr_heap_array_elem_type(ctx, arr_expr, &elem_dt) &&
        mir_lower_scalar_elem_type(elem_dt)) {
        return mir_type_ptr(ctx->module, mir_lower_type(ctx, elem_dt));
    }
    if (elem_dt == TYPE_CLASS && mir_lower_is_enum(ctx, class_name))
        return mir_type_ptr(ctx->module, mir_type_i64(ctx->module));
    /* Say that managed elements are pointers. The array may come from anywhere,
     * so a backend cannot find the stride by looking for its allocation. */
    if (mir_lower_type_is_arc_class(ctx, elem_dt, NULL))
        return mir_type_ptr(ctx->module, mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    if (mir_lower_scalar_elem_type(fallback_dt)) {
        return mir_type_ptr(ctx->module, mir_lower_type(ctx, fallback_dt));
    }
    return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
}

static void emit_array_bounds_check(MirLowerCtx* ctx, MirValueId base, MirValueId index) {
    MirType* ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    MirType* i64_ty = mir_type_i64(ctx->module);
    MirType* idx_ty = mir_function_value_type(ctx->builder.func, index);
    MirValueId idx64 = index;
    if (idx_ty && idx_ty->kind != MIR_TYPE_I64 && idx_ty->kind != MIR_TYPE_U64) {
        bool is_u = (idx_ty->kind == MIR_TYPE_U8 || idx_ty->kind == MIR_TYPE_U16 ||
                     idx_ty->kind == MIR_TYPE_U32);
        idx64 = is_u ? mir_build_zext(&ctx->builder, index, i64_ty)
                     : mir_build_sext(&ctx->builder, index, i64_ty);
    }
    MirFunction* fn = mir_module_find_function(ctx->module,
                                               "casprix_native_array_bounds_check");
    if (!fn) {
        MirParam* params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                                                      2u * sizeof(MirParam));
        params[0].name = "arr";
        params[0].type = ptr_ty;
        params[0].value_id = MIR_VALUE_NONE;
        params[1].name = "index";
        params[1].type = i64_ty;
        params[1].value_id = MIR_VALUE_NONE;
        fn = mir_module_add_function(ctx->module,
                                     "casprix_native_array_bounds_check",
                                     mir_type_void(ctx->module), params, 2);
        if (fn) {
            fn->is_extern = true;
            fn->noncapturing = true;
        }
    }
    MirValueId args[2] = { base, idx64 };
    (void)mir_build_call(&ctx->builder, "casprix_native_array_bounds_check",
                         args, 2, mir_type_void(ctx->module));
}

static MirValueId cast_to_i64(MirLowerCtx* ctx, MirValueId val) {
    MirType* i64_ty = mir_type_i64(ctx->module);
    MirType* ty = mir_function_value_type(ctx->builder.func, val);
    if (!ty || ty->kind == MIR_TYPE_I64 || ty->kind == MIR_TYPE_U64) return val;
    bool is_u = (ty->kind == MIR_TYPE_U8 || ty->kind == MIR_TYPE_U16 ||
                 ty->kind == MIR_TYPE_U32);
    return is_u ? mir_build_zext(&ctx->builder, val, i64_ty)
                : mir_build_sext(&ctx->builder, val, i64_ty);
}

static MirValueId emit_slice_range_check_fn(MirLowerCtx* ctx, const char* fn_name,
                                            MirType* first_ty, MirValueId first,
                                            MirValueId start, MirValueId end,
                                            int32_t inclusive) {
    MirType* i64_ty = mir_type_i64(ctx->module);
    MirType* i32_ty = mir_type_i32(ctx->module);
    MirValueId s64 = cast_to_i64(ctx, start);
    MirValueId e64 = cast_to_i64(ctx, end);
    MirValueId inc = mir_build_const_int(&ctx->builder, inclusive, i32_ty);
    MirFunction* fn = mir_module_find_function(ctx->module, fn_name);
    if (!fn) {
        MirParam* params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                                                      4u * sizeof(MirParam));
        params[0].name = "base";
        params[0].type = first_ty;
        params[0].value_id = MIR_VALUE_NONE;
        params[1].name = "start";
        params[1].type = i64_ty;
        params[1].value_id = MIR_VALUE_NONE;
        params[2].name = "end";
        params[2].type = i64_ty;
        params[2].value_id = MIR_VALUE_NONE;
        params[3].name = "inclusive";
        params[3].type = i32_ty;
        params[3].value_id = MIR_VALUE_NONE;
        fn = mir_module_add_function(ctx->module, fn_name, i64_ty, params, 4);
        if (fn) {
            fn->is_extern = true;
            fn->noncapturing = true;
        }
    }
    MirValueId args[4] = { first, s64, e64, inc };
    return mir_build_call(&ctx->builder, fn_name, args, 4, i64_ty);
}

static void emit_slice_bounds_check(MirLowerCtx* ctx, MirValueId index,
                                    MirValueId slice_len) {
    MirType* i64_ty = mir_type_i64(ctx->module);
    MirValueId idx64 = cast_to_i64(ctx, index);
    MirFunction* fn = mir_module_find_function(ctx->module,
                                               "casprix_native_slice_bounds_check");
    if (!fn) {
        MirParam* params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                                                      2u * sizeof(MirParam));
        params[0].name = "index";
        params[0].type = i64_ty;
        params[0].value_id = MIR_VALUE_NONE;
        params[1].name = "slice_len";
        params[1].type = i64_ty;
        params[1].value_id = MIR_VALUE_NONE;
        fn = mir_module_add_function(ctx->module,
                                     "casprix_native_slice_bounds_check",
                                     mir_type_void(ctx->module), params, 2);
        if (fn) {
            fn->is_extern = true;
            fn->noncapturing = true;
        }
    }
    MirValueId args[2] = { idx64, slice_len };
    (void)mir_build_call(&ctx->builder, "casprix_native_slice_bounds_check",
                         args, 2, mir_type_void(ctx->module));
}

bool mir_lower_expr_is_slice_range(Expr* expr) {
    return expr && expr->type == EXPR_INDEX && expr->as.index.index &&
           expr->as.index.index->type == EXPR_BINARY &&
           (expr->as.index.index->as.binary.operator == TOKEN_RANGE ||
            expr->as.index.index->as.binary.operator == TOKEN_RANGE_INCLUSIVE);
}

/* Element count of a stack array binding, as an i64 constant. The type comes
 * from the lowered slot: locals are gone from the symbol table by now. */
static MirValueId static_array_length(MirLowerCtx* ctx, const Expr* array) {
    MirType* type = NULL;
    if (array->type != EXPR_VARIABLE || !array->as.variable.name ||
        mir_lower_var_get(ctx, array->as.variable.name, &type) == MIR_VALUE_NONE ||
        !type || type->kind != MIR_TYPE_ARRAY)
        return MIR_VALUE_NONE;
    return mir_build_const_int(&ctx->builder, type->as.array.count,
                               mir_type_i64(ctx->module));
}

/* The address of one element, bounds checked, and the heap array object it is
 * in, if any (see MirSlice). */
typedef struct {
    MirValueId ptr;
    MirValueId object;
    Expr* array;
} MirElement;

static MirElement lower_element_place(MirLowerCtx* ctx, Expr* array, MirValueId index,
                                      DataType elem_dt, const char* class_name) {
    MirElement place = { MIR_VALUE_NONE, MIR_VALUE_NONE, NULL };
    MirValueId base;
    if (array->data_type == TYPE_SLICE) {
        MirSlice slice = mir_lower_slice_value(ctx, array);
        base = slice.data;
        place.object = slice.object;
        place.array = slice.array;
        if (slice.length != MIR_VALUE_NONE)
            emit_slice_bounds_check(ctx, index, slice.length);
        else
            mir_lower_error(ctx, "index into a slice with unknown length");
    } else {
        base = mir_lower_expr(ctx, array);
        if (index_uses_length_slot(array->data_type)) {
            place.object = base;
            place.array = array;
            emit_array_bounds_check(ctx, base, index);
            base = mir_build_get_field_ptr_typed(&ctx->builder, base, 2,
                heap_array_data_ptr_type(ctx, array, elem_dt, class_name));
        }
    }
    place.ptr = mir_build_get_elem_ptr(&ctx->builder, base, index);
    return place;
}

Expr* mir_lower_slice_base(Expr* expr) {
    while (mir_lower_expr_is_slice_range(expr)) expr = expr->as.index.array;
    return expr;
}

static MirValueId slice_owner_slot(MirLowerCtx* ctx, const char* name) {
    for (int i = ctx->var_map_count - 1; i >= 0; i--)
        if (strcmp(ctx->var_map[i].name, name) == 0) return ctx->var_map[i].slice_owner_id;
    return MIR_VALUE_NONE;
}

MirSlice mir_lower_slice_value(MirLowerCtx* ctx, Expr* expr) {
    MirSlice slice = { MIR_VALUE_NONE, MIR_VALUE_NONE, MIR_VALUE_NONE, NULL };
    if (mir_lower_expr_is_slice_range(expr)) return mir_lower_slice_expr(ctx, expr);
    slice.data = mir_lower_expr(ctx, expr);
    if (expr->type == EXPR_VARIABLE && expr->as.variable.name) {
        MirValueId len = mir_lower_var_get_slice_len(ctx, expr->as.variable.name);
        MirValueId owner = slice_owner_slot(ctx, expr->as.variable.name);
        if (len != MIR_VALUE_NONE)
            slice.length = mir_build_load(&ctx->builder, len, mir_type_i64(ctx->module));
        if (owner != MIR_VALUE_NONE) {
            slice.object = mir_build_load(&ctx->builder, owner,
                mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
            slice.array = expr;
        }
    }
    return slice;
}

MirSlice mir_lower_slice_expr(MirLowerCtx* ctx, Expr* expr) {
    IndexExpr* idx = &expr->as.index;
    MirSlice slice = { MIR_VALUE_NONE, MIR_VALUE_NONE, MIR_VALUE_NONE, NULL };
    MirType* ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    MirType* i64_ty = mir_type_i64(ctx->module);
    int32_t inclusive = (idx->index->as.binary.operator == TOKEN_RANGE_INCLUSIVE) ? 1 : 0;
    /* The bounds first: a call in them may replace the array being sliced. */
    MirValueId start = mir_lower_expr(ctx, idx->index->as.binary.left);
    MirValueId end = mir_lower_expr(ctx, idx->index->as.binary.right);
    MirValueId parent_len = MIR_VALUE_NONE;

    if (idx->array->data_type == TYPE_SLICE) {
        slice = mir_lower_slice_value(ctx, idx->array);
        parent_len = slice.length;
    } else {
        slice.data = mir_lower_expr(ctx, idx->array);
        if (idx->array->data_type == TYPE_STATIC_ARRAY) {
            parent_len = static_array_length(ctx, idx->array);
        } else if (index_uses_length_slot(idx->array->data_type)) {
            slice.object = slice.data;
            slice.array = idx->array;
        }
    }

    if (slice.object != MIR_VALUE_NONE && parent_len == MIR_VALUE_NONE) {
        slice.length = emit_slice_range_check_fn(ctx, "casprix_native_slice_range_check",
                                                 ptr_ty, slice.object, start, end, inclusive);
        slice.data = mir_build_get_field_ptr_typed(&ctx->builder, slice.object, 2,
            heap_array_data_ptr_type(ctx, idx->array, TYPE_INT, expr->class_name));
    } else if (parent_len != MIR_VALUE_NONE) {
        slice.length = emit_slice_range_check_fn(ctx, "casprix_native_slice_subrange_check",
                                                 i64_ty, parent_len, start, end, inclusive);
    } else {
        mir_lower_error(ctx, "slice of a sequence with unknown length");
    }
    slice.data = mir_build_get_elem_ptr(&ctx->builder, slice.data, start);
    return slice;
}

static MirValueId lower_index(MirLowerCtx* ctx, Expr* expr) {
    IndexExpr* idx = &expr->as.index;
    if (mir_lower_expr_is_slice_range(expr)) {
        /* Without its length a slice is only a pointer to its first element. */
        return mir_lower_slice_expr(ctx, expr).data;
    }
    /* The index first: a call in it may replace the array being read. */
    MirValueId index = mir_lower_expr(ctx, idx->index);
    MirElement place = lower_element_place(ctx, idx->array, index, expr->data_type,
                                           expr->class_name);
    MirValueId elem = mir_build_load(&ctx->builder, place.ptr,
                                     mir_lower_named_type(ctx, expr->data_type, expr->class_name));
    if (place.array && mir_lower_expr_transfers_fresh_arc(ctx, place.array)) {
        /* The array is a temporary. Keep a managed element alive past it. */
        if (mir_lower_type_is_arc_class(ctx, expr->data_type, expr->class_name))
            mir_build_arc_retain(&ctx->builder, elem);
        mir_lower_release_if_fresh(ctx, place.array, place.object);
    }
    return elem;
}

static MirValueId lower_array_literal(MirLowerCtx* ctx, Expr* expr) {
    ArrayLiteralExpr* array = &expr->as.array_literal;
    int count = array->element_count;
    int managed_count = 0;
    MirType* int_type = mir_type_i64(ctx->module);
    if (count < 0 || count > (INT_MAX / 8) - 2) {
        mir_lower_error(ctx, "array literal size overflow (%d elements)", count);
        return mir_build_const_null(&ctx->builder,
                                    mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    }
    for (int i = 0; i < count; i++) {
        Expr* elem = array->elements[i];
        if (elem && mir_lower_type_is_arc_class(ctx, elem->data_type, elem->class_name)) {
            managed_count++;
        }
    }
    if (managed_count > 0 && managed_count != count) {
        mir_lower_error(ctx, "mixed managed and primitive array literals are not supported");
        return mir_build_const_null(&ctx->builder,
                                    mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    }
    DataType elem_dt = array->element_type;
    bool is_managed = managed_count > 0;
    int32_t elem_size = is_managed ? 8 : heap_array_elem_size(elem_dt);
    MirType* elem_mir_ty = (!is_managed && mir_lower_scalar_elem_type(elem_dt))
        ? mir_lower_type(ctx, elem_dt)
        : (!is_managed && elem_dt == TYPE_CLASS && count > 0)
            ? mir_type_i64(ctx->module) /* enum values */
            : mir_type_i8(ctx->module);
    MirType* data_ptr_ty = mir_type_ptr(ctx->module, elem_mir_ty);
    /* Offset 0: runtime metadata pointer.
     * Offset 8 (field 1): int64 element count.
     * Offset 16 (field 2): packed element storage (stride = elem_size).
     * Length-driven native_array / CVM scanning removes the 64-offset cap. */
    MirValueId storage = mir_build_array_alloc(&ctx->builder, count, elem_size,
                                               is_managed);
    MirValueId length_ptr = mir_build_get_field_ptr(&ctx->builder, storage, 1);
    MirValueId length = mir_build_const_int(&ctx->builder, count, int_type);
    mir_build_store(&ctx->builder, length_ptr, length);
    MirValueId data_ptr = mir_build_get_field_ptr_typed(&ctx->builder, storage, 2, data_ptr_ty);
    for (int i = 0; i < count; i++) {
        Expr* elem = array->elements[i];
        MirValueId index = mir_build_const_int(&ctx->builder, i, int_type);
        MirValueId ptr = mir_build_get_elem_ptr(&ctx->builder, data_ptr, index);
        MirValueId val = mir_lower_expr(ctx, elem);
        if (elem && mir_lower_type_is_arc_class(ctx, elem->data_type, elem->class_name) &&
            !mir_lower_expr_transfers_fresh_arc(ctx, elem)) {
            mir_build_arc_retain(&ctx->builder, val);
        } else if (!is_managed && mir_lower_scalar_elem_type(elem_dt)) {
            val = coerce_int_width(ctx, val, elem_mir_ty);
        }
        mir_build_store(&ctx->builder, ptr, val);
    }
    return storage;
}

static const char* find_constructor_method_name(MirLowerCtx* ctx, const char* class_name) {
    ClassSymbol* class_sym;

    if (!ctx || !ctx->symtable || !class_name) return NULL;

    class_sym = lookup_class(ctx->symtable, class_name);
    if (!class_sym) return NULL;

    for (int i = 0; i < class_sym->method_count; i++) {
        if (class_sym->methods[i].is_constructor &&
            strcmp(class_sym->methods[i].name, class_sym->name) == 0) {
            return class_sym->methods[i].name;
        }
    }

    for (int i = 0; i < class_sym->method_count; i++) {
        if (class_sym->methods[i].is_constructor) {
            return class_sym->methods[i].name;
        }
    }

    return NULL;
}

static int constructor_count(MirLowerCtx* ctx, const char* class_name) {
    ClassSymbol* class_sym;
    int count = 0;

    if (!ctx || !ctx->symtable || !class_name) return 0;
    class_sym = lookup_class(ctx->symtable, class_name);
    if (!class_sym) return 0;
    for (int i = 0; i < class_sym->method_count; i++) {
        if (class_sym->methods[i].is_constructor) count++;
    }
    return count;
}

/* The overload semantic analysis selected for this `new` expression. */
static const MethodSymbol* find_constructor(MirLowerCtx* ctx, const NewExpr* ne) {
    ClassSymbol* cls = ctx->symtable ? lookup_class(ctx->symtable, ne->class_name) : NULL;
    int wanted = ne->ctor_index >= 0 ? ne->ctor_index : 0;
    for (int i = 0; cls && i < cls->method_count; i++)
        if (cls->methods[i].is_constructor && wanted-- == 0) return &cls->methods[i];
    return NULL;
}

/* Byte offsets of every ARC-owned instance field, inherited ones included. */
static int* class_managed_offsets(MirLowerCtx* ctx, const char* class_name, int* count) {
    ClassSymbol* first = ctx->symtable ? lookup_class(ctx->symtable, class_name) : NULL;
    int fields = 0;
    int* offsets;
    *count = 0;
    for (ClassSymbol* c = first; c; c = c->parent) fields += c->field_count;
    offsets = (int*)mir_arena_alloc(ctx->module->arena, (size_t)(fields + 1) * sizeof(int));
    for (ClassSymbol* c = first; c; c = c->parent) {
        for (int i = 0; i < c->field_count; i++) {
            const FieldSymbol* f = &c->fields[i];
            if (!f->is_static && f->offset >= 0 &&
                mir_lower_type_is_arc_class(ctx, f->type, f->class_name))
                offsets[(*count)++] = f->offset;
        }
    }
    return offsets;
}

static bool has_subclass(MirLowerCtx* ctx, ClassSymbol* cls) {
    for (int i = 0; i < ctx->symtable->count; i++) {
        const Symbol* symbol = ctx->symtable->symbols[i];
        if (symbol->kind == SYMBOL_CLASS && symbol->class_info &&
            symbol->class_info->parent == cls)
            return true;
    }
    return false;
}

/* The module's description of a class: object layout and method table. A class
 * outside any hierarchy is only ever called directly and needs no table. */
static const MirClass* class_type(MirLowerCtx* ctx, const char* name) {
    ClassSymbol* cls = ctx->symtable && name ? lookup_class(ctx->symtable, name) : NULL;
    MirClass* type;
    bool is_new;
    if (!cls || cls->instance_size <= 0) return NULL;
    type = mir_module_class(ctx->module, name, &is_new);
    if (!type || !is_new) return type;

    type->size = cls->instance_size < 16 ? 16 : cls->instance_size;
    type->managed_offsets = class_managed_offsets(ctx, name, &type->managed_count);
    if (!cls->parent && !has_subclass(ctx, cls)) return type;
    type->method_count = class_vtable_size(cls);
    type->methods = (const char**)mir_arena_alloc(ctx->module->arena,
        (size_t)(type->method_count + 1) * sizeof(const char*));
    for (int slot = 0; slot < type->method_count; slot++) {
        ClassSymbol* owner = NULL;
        MethodSymbol* method = class_vtable_method(cls, slot, &owner);
        type->methods[slot] = method && !method->is_abstract
            ? method_symbol(ctx, owner->name, method->name) : NULL;
    }
    return type;
}

static MirValueId lower_new(MirLowerCtx* ctx, Expr* expr) {
    NewExpr* ne = &expr->as.new_expr;

    const MirClass* type = class_type(ctx, ne->class_name);
    MirValueId obj;
    if (!type) {
        mir_lower_error(ctx, "class '%s' has no known layout", ne->class_name);
        return mir_build_const_null(&ctx->builder,
                                    mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    }
    obj = mir_build_new(&ctx->builder, type);
    const char* ctor_method_name = find_constructor_method_name(ctx, ne->class_name);

    /* Call constructor if args present */
    if (ctor_method_name) {
        MirCallSig sig = method_signature(find_constructor(ctx, ne));
        MirCallArgs args;
        mir_lower_call_args(ctx, ne->arguments, ne->arg_count, &sig, 1, &args);
        args.args[0] = obj;
        char ctor_name[256];
        if (constructor_count(ctx, ne->class_name) > 1) {
            int ctor_index = ne->ctor_index >= 0 ? ne->ctor_index : 0;
            snprintf(ctor_name, sizeof(ctor_name), "%s_%s__ctor%d",
                     ne->class_name, ctor_method_name, ctor_index);
        } else {
            snprintf(ctor_name, sizeof(ctor_name), "%s_%s", ne->class_name, ctor_method_name);
        }
        mir_build_call(&ctx->builder, ctor_name, args.args, args.count,
                       mir_type_void(ctx->module));
        mir_lower_release_temps(ctx, &args);
    }

    return obj;
}

MirValueId mir_lower_expr(MirLowerCtx* ctx, Expr* expr) {
    if (!expr) return MIR_VALUE_NONE;

    switch (expr->type) {
        case EXPR_LITERAL:       return lower_literal(ctx, expr);
        case EXPR_VARIABLE:      return lower_variable(ctx, expr);
        case EXPR_BINARY:        return lower_binary(ctx, expr);
        case EXPR_UNARY:         return lower_unary(ctx, expr);
        case EXPR_CALL:          return lower_call(ctx, expr);
        case EXPR_MEMBER_ACCESS: return lower_member_access(ctx, expr);
        case EXPR_INDEX:         return lower_index(ctx, expr);
        case EXPR_NEW:           return lower_new(ctx, expr);
        case EXPR_LAMBDA:        return mir_lower_lambda(ctx, expr);
        case EXPR_ARRAY_LITERAL: return lower_array_literal(ctx, expr);
        case EXPR_THIS:  return lower_this(ctx);
        case EXPR_SUPER: return lower_super(ctx, expr);
        case EXPR_STATIC_ACCESS: {
            StaticAccessExpr* sa = &expr->as.static_access;
            if (sa->is_method_call) {
                ClassSymbol* cls = ctx->symtable
                    ? lookup_class(ctx->symtable, sa->class_name) : NULL;
                ClassSymbol* owner = NULL;
                MethodSymbol* method = cls
                    ? find_method_owner(cls, sa->member_name, &owner) : NULL;
                MirCallSig sig = method_signature(method);
                MirCallArgs args;
                mir_lower_call_args(ctx, sa->arguments, sa->arg_count, &sig, 0, &args);
                MirValueId value = mir_build_call(&ctx->builder,
                    method_symbol(ctx, owner ? owner->name : sa->class_name, sa->member_name),
                    args.args, args.count,
                    mir_lower_named_type(ctx, expr->data_type, expr->class_name));
                mir_lower_release_temps(ctx, &args);
                return value;
            }
            MirType* type;
            MirValueId slot = static_field_slot(ctx, expr, &type);
            return mir_build_load(&ctx->builder, slot, type);
        }
        case EXPR_AWAIT: {
            MirValueId future = mir_lower_expr(ctx, expr->as.await_expr.expression);
            MirBlock* resume_bb = mir_function_add_block(ctx->builder.func, "await.resume");
            MirValueId result = mir_build_suspend(&ctx->builder, resume_bb, future);
            mir_builder_set_block(&ctx->builder, resume_bb);
            return result;
        }
        default:
            mir_lower_error(ctx, "this expression is not supported by the MIR backends");
            return mir_build_const_int(&ctx->builder, 0, mir_type_i64(ctx->module));
    }
}

/* ================================================================
 * Statement lowering
 * ================================================================ */

/* A stack array has no scalar SSA form, so writing one means writing each
 * element. `value` is a literal or another stack array of the same length. */
static void lower_static_array_store(MirLowerCtx* ctx, MirValueId slot,
                                     const MirType* type, Expr* value) {
    MirType* i64_ty = mir_type_i64(ctx->module);
    MirType* elem_ty = type->as.array.elem;
    int count = type->as.array.count;

    if (value->type == EXPR_ARRAY_LITERAL && value->as.array_literal.element_count == count) {
        for (int i = 0; i < count; i++) {
            Expr* elem = value->as.array_literal.elements[i];
            if (mir_lower_type_is_arc_class(ctx, elem->data_type, elem->class_name)) {
                mir_lower_error(ctx, "stack arrays of managed values are not supported");
                return;
            }
            MirValueId v = coerce_int_width(ctx, mir_lower_expr(ctx, elem), elem_ty);
            MirValueId at = mir_build_const_int(&ctx->builder, i, i64_ty);
            mir_build_store(&ctx->builder,
                            mir_build_get_elem_ptr(&ctx->builder, slot, at), v);
        }
        return;
    }
    if (value->type == EXPR_VARIABLE) {
        MirType* source_type = NULL;
        MirValueId source = mir_lower_var_get(ctx, value->as.variable.name, &source_type);
        if (source != MIR_VALUE_NONE && source_type == type) {
            for (int i = 0; i < count; i++) {
                MirValueId at = mir_build_const_int(&ctx->builder, i, i64_ty);
                MirValueId v = mir_build_load(&ctx->builder,
                    mir_build_get_elem_ptr(&ctx->builder, source, at), elem_ty);
                mir_build_store(&ctx->builder,
                                mir_build_get_elem_ptr(&ctx->builder, slot, at), v);
            }
            return;
        }
    }
    mir_lower_error(ctx, "unsupported stack array initializer");
}

/* True if the array a slice points into belongs to a local array variable.
 * Semantic analysis then keeps the variable unchanged while the slice lives. */
static bool local_variable_owns(MirLowerCtx* ctx, const Expr* array) {
    return array->type == EXPR_VARIABLE && array->data_type != TYPE_SLICE &&
           !array->as.variable.is_move &&
           mir_lower_var_get(ctx, array->as.variable.name, NULL) != MIR_VALUE_NONE;
}

/* Bind a slice variable. Unless a local variable is known to keep the array
 * alive (a temporary or a field does not), the slice variable owns it too. */
static void lower_slice_declaration(MirLowerCtx* ctx, DeclarationStmt* decl,
                                    MirValueId data_slot) {
    MirType* ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    MirValueId len_slot = mir_build_alloca(&ctx->builder, mir_type_i64(ctx->module));
    MirSlice slice = { MIR_VALUE_NONE, MIR_VALUE_NONE, MIR_VALUE_NONE, NULL };
    MirValueId owner_slot;
    if (decl->initializer) {
        slice = mir_lower_slice_value(ctx, decl->initializer);
        mir_build_store(&ctx->builder, data_slot, slice.data);
        if (slice.length != MIR_VALUE_NONE)
            mir_build_store(&ctx->builder, len_slot, slice.length);
    }
    mir_lower_var_set_slice_len(ctx, data_slot, len_slot);
    if (!decl->is_mutable && decl->initializer &&
        (slice.object == MIR_VALUE_NONE || local_variable_owns(ctx, slice.array)))
        return;

    owner_slot = mir_build_alloca(&ctx->builder, ptr_ty);
    if (slice.object == MIR_VALUE_NONE)
        slice.object = mir_build_const_null(&ctx->builder, ptr_ty);
    else if (!mir_lower_expr_transfers_fresh_arc(ctx, slice.array))
        mir_build_arc_retain(&ctx->builder, slice.object);
    mir_build_store(&ctx->builder, owner_slot, slice.object);
    mir_lower_own_slot(ctx, owner_slot);
    for (int i = ctx->var_map_count - 1; i >= 0; i--) {
        if (ctx->var_map[i].alloca_id == data_slot) {
            ctx->var_map[i].slice_owner_id = owner_slot;
            break;
        }
    }
}

static void lower_slice_assignment(MirLowerCtx* ctx, const char* name, MirValueId data_slot,
                                   Expr* value) {
    MirSlice slice = mir_lower_slice_value(ctx, value);
    MirValueId len_slot = mir_lower_var_get_slice_len(ctx, name);
    MirValueId owner_slot = slice_owner_slot(ctx, name);
    mir_build_store(&ctx->builder, data_slot, slice.data);
    if (slice.length != MIR_VALUE_NONE && len_slot != MIR_VALUE_NONE)
        mir_build_store(&ctx->builder, len_slot, slice.length);
    if (owner_slot != MIR_VALUE_NONE) {
        bool owned = slice.array && mir_lower_expr_transfers_fresh_arc(ctx, slice.array);
        if (slice.object == MIR_VALUE_NONE)
            slice.object = mir_build_const_null(&ctx->builder,
                mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
        mir_lower_store_arc_owned(ctx, owner_slot, slice.object, owned);
    } else if (slice.object != MIR_VALUE_NONE && !local_variable_owns(ctx, slice.array)) {
        mir_lower_error(ctx, "slice parameter '%s' cannot keep this array alive; "
                        "use a new variable", name);
    }
}

static void lower_declaration(MirLowerCtx* ctx, Stmt* stmt) {
    DeclarationStmt* decl = &stmt->as.declaration;
    Symbol* symbol = NULL;
    MirType* var_type;

    if (ctx->symtable) {
        symbol = lookup_symbol(ctx->symtable, decl->name);
    }

    var_type = lower_declaration_storage_type(ctx, decl, symbol);

    DataType init_array_elem_dt = TYPE_VOID;
    bool has_init_array_elem_dt = decl->initializer &&
        expr_heap_array_elem_type(ctx, decl->initializer, &init_array_elem_dt);
    if (decl->type == TYPE_SLICE && has_init_array_elem_dt &&
        mir_lower_scalar_elem_type(init_array_elem_dt)) {
        var_type = mir_type_ptr(ctx->module, mir_lower_type(ctx, init_array_elem_dt));
    }

    if (ctx->lowering_toplevel && ctx->arc_scope_depth == 0) {
        MirValueId global_ptr = lower_global_addr(ctx, decl->name, var_type, decl->is_const);
        if (decl->type == TYPE_SLICE) {
            mir_lower_error(ctx, "module-level slice variable '%s' is not supported", decl->name);
            return;
        }
        if (decl->initializer) {
            MirValueId init_val = mir_lower_expr(ctx, decl->initializer);
            if (mir_lower_type_is_arc_class(ctx, decl->type, decl->class_name)) {
                mir_lower_store_arc_owned(ctx, global_ptr, init_val,
                    mir_lower_expr_transfers_fresh_arc(ctx, decl->initializer));
                own_global(ctx, decl->name);
                return;
            }
            mir_build_store(&ctx->builder, global_ptr,
                            coerce_int_width(ctx, init_val, var_type));
        }
        return;
    }

    MirValueId alloca_id = mir_build_alloca(&ctx->builder, var_type);
    mir_lower_var_set(ctx, decl->name, alloca_id, var_type);
    if (has_init_array_elem_dt) {
        mir_lower_var_set_elem_type(ctx, alloca_id, init_array_elem_dt);
    }

    if (var_type && var_type->kind == MIR_TYPE_ARRAY) {
        if (decl->initializer) {
            lower_static_array_store(ctx, alloca_id, var_type, decl->initializer);
        }
        return;
    }

    if (decl->type == TYPE_SLICE) {
        lower_slice_declaration(ctx, decl, alloca_id);
        return;
    }

    {
        bool arc = mir_lower_type_is_arc_class(ctx, decl->type, decl->class_name);
        if (arc) {
            mir_lower_own_slot(ctx, alloca_id);
        }

        if (decl->initializer) {
            MirValueId init_val = mir_lower_expr(ctx, decl->initializer);
            if (arc) {
                bool fresh = mir_lower_expr_transfers_fresh_arc(ctx, decl->initializer);
                if (!fresh) mir_build_arc_retain(&ctx->builder, init_val);
                mir_build_store(&ctx->builder, alloca_id, init_val);
            } else {
                mir_build_store(&ctx->builder, alloca_id,
                                coerce_int_width(ctx, init_val, var_type));
            }
        } else if (arc) {
            /* Conditional init: start as null so path-agnostic releases are safe. */
            MirValueId cleared = mir_build_const_null(&ctx->builder,
                mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
            mir_build_store(&ctx->builder, alloca_id, cleared);
        }
    }
}

/* Lower the value of a field or element store. It is evaluated before the
 * place it goes to; when evaluating that place may run code, a borrowed value
 * is retained first, because that code could release it. */
static MirValueId lower_stored_value(MirLowerCtx* ctx, Expr* value_expr, bool place_may_call,
                                     bool* owned) {
    MirValueId value = mir_lower_expr(ctx, value_expr);
    *owned = mir_lower_expr_transfers_fresh_arc(ctx, value_expr);
    if (!*owned && place_may_call &&
        mir_lower_type_is_arc_class(ctx, value_expr->data_type, value_expr->class_name)) {
        mir_build_arc_retain(&ctx->builder, value);
        *owned = true;
    }
    return value;
}

static void lower_assignment(MirLowerCtx* ctx, Stmt* stmt) {
    AssignmentStmt* assign = &stmt->as.assignment;

    if (assign->target->type == EXPR_VARIABLE) {
        MirType* var_type = NULL;
        MirValueId alloca_id = mir_lower_var_get(ctx, assign->target->as.variable.name, &var_type);
        if (alloca_id != MIR_VALUE_NONE && var_type && var_type->kind == MIR_TYPE_ARRAY) {
            lower_static_array_store(ctx, alloca_id, var_type, assign->value);
            return;
        }
        if (alloca_id != MIR_VALUE_NONE && assign->target->data_type == TYPE_SLICE) {
            lower_slice_assignment(ctx, assign->target->as.variable.name, alloca_id,
                                   assign->value);
            return;
        }
        MirValueId value = mir_lower_expr(ctx, assign->value);
        if (alloca_id != MIR_VALUE_NONE) {
            if (mir_lower_slot_is_owned(ctx, alloca_id)) {
                mir_lower_store_arc_owned(ctx, alloca_id, value,
                                          mir_lower_expr_transfers_fresh_arc(ctx, assign->value));
            } else {
                mir_build_store(&ctx->builder, alloca_id,
                                coerce_int_width(ctx, value, var_type));
            }
            DataType rhs_elem_dt = TYPE_VOID;
            if (assign->value &&
                expr_heap_array_elem_type(ctx, assign->value, &rhs_elem_dt)) {
                mir_lower_var_set_elem_type(ctx, alloca_id, rhs_elem_dt);
            }
        } else if (ctx->symtable) {
            Symbol* symbol = lookup_symbol(ctx->symtable, assign->target->as.variable.name);
            if (symbol_is_global_variable(symbol)) {
                MirType* global_type = lower_symbol_storage_type(ctx, symbol);
                MirValueId global_ptr = lower_global_addr(ctx,
                                                          assign->target->as.variable.name,
                                                          global_type,
                                                          symbol->is_const);
                if (mir_lower_type_is_arc_class(ctx, symbol->type,
                        symbol->class_info ? symbol->class_info->name : NULL)) {
                    mir_lower_store_arc_owned(ctx, global_ptr, value,
                        mir_lower_expr_transfers_fresh_arc(ctx, assign->value));
                } else {
                    mir_build_store(&ctx->builder, global_ptr,
                                    coerce_int_width(ctx, value, global_type));
                }
            }
        }
    } else if (assign->target->type == EXPR_MEMBER_ACCESS) {
        /* Field assignment: obj.field = value.
         * Class-typed fields use ARC store semantics when the field type is
         * a managed class; otherwise this is a plain store. */
        /* The value first: nothing may run between locating the field and
         * writing it. */
        Expr* owner = assign->target->as.member.object;
        bool value_owned;
        MirValueId value = lower_stored_value(ctx, assign->value,
                                              mir_lower_expr_may_call(owner), &value_owned);
        MirValueId object = mir_lower_expr(ctx, owner);
        MirValueId field_ptr = lower_field_ptr(ctx, owner, object,
                                               assign->target->as.member.member_name);
        DataType field_dt = assign->target->data_type;
        const char* field_class = assign->target->class_name;
        if (mir_lower_type_is_arc_class(ctx, field_dt, field_class)) {
            mir_lower_store_arc_owned(ctx, field_ptr, value, value_owned);
        } else {
            mir_build_store(&ctx->builder, field_ptr,
                            coerce_int_width(ctx, value, mir_lower_named_type(ctx, field_dt, field_class)));
        }
        /* An owner that is a temporary dies with the statement. */
        mir_lower_release_if_fresh(ctx, owner, object);
    } else if (assign->target->type == EXPR_INDEX) {
        /* Array element assignment: arr[i] = value */
        Expr* arr_expr = assign->target->as.index.array;
        bool value_owned;
        MirValueId value = lower_stored_value(ctx, assign->value,
                                              mir_lower_expr_may_call(assign->target), &value_owned);
        MirValueId idx = mir_lower_expr(ctx, assign->target->as.index.index);
        DataType elem_dt = assign->target->data_type;
        const char* elem_class = assign->target->class_name;
        MirElement place = lower_element_place(ctx, arr_expr, idx, elem_dt, elem_class);
        MirValueId elem_ptr = place.ptr;
        if (mir_lower_type_is_arc_class(ctx, elem_dt, elem_class)) {
            mir_lower_store_arc_owned(ctx, elem_ptr, value, value_owned);
        } else {
            DataType resolved_dt = elem_dt;
            if (index_uses_length_slot(arr_expr->data_type) &&
                expr_heap_array_elem_type(ctx, arr_expr, &resolved_dt) &&
                mir_lower_scalar_elem_type(resolved_dt)) {
                value = coerce_int_width(ctx, value, mir_lower_type(ctx, resolved_dt));
            } else {
                value = coerce_int_width(ctx, value,
                                         mir_lower_named_type(ctx, elem_dt, elem_class));
            }
            mir_build_store(&ctx->builder, elem_ptr, value);
        }
        /* An array that is a temporary dies with the statement. */
        mir_lower_release_if_fresh(ctx, place.array, place.object);
    } else if (assign->target->type == EXPR_STATIC_ACCESS &&
               !assign->target->as.static_access.is_method_call) {
        MirType* type;
        MirValueId value = mir_lower_expr(ctx, assign->value);
        MirValueId slot = static_field_slot(ctx, assign->target, &type);
        if (mir_lower_type_is_arc_class(ctx, assign->target->data_type, assign->target->class_name))
            mir_lower_store_arc_owned(ctx, slot, value,
                                      mir_lower_expr_transfers_fresh_arc(ctx, assign->value));
        else
            mir_build_store(&ctx->builder, slot, coerce_int_width(ctx, value, type));
    } else {
        mir_lower_error(ctx, "assignment to this expression is not supported by the MIR backends");
    }
}

/* Continues in `block`, if anything branches to it. Otherwise it is taken back
 * and lowering stays in a finished block, so callers emit nothing more. */
static bool continue_in(MirLowerCtx* ctx, MirBlock* block) {
    if (block->pred_count == 0) {
        mir_function_discard_block(ctx->builder.func, block);
        return false;
    }
    mir_builder_set_block(&ctx->builder, block);
    return true;
}

static void lower_if(MirLowerCtx* ctx, Stmt* stmt) {
    IfStmt* if_s = &stmt->as.if_stmt;

    MirBlock* then_bb = mir_function_add_block(ctx->builder.func, "if.then");
    MirBlock* else_bb = if_s->else_branch
                        ? mir_function_add_block(ctx->builder.func, "if.else")
                        : NULL;
    MirBlock* merge_bb = mir_function_add_block(ctx->builder.func, "if.merge");

    MirValueId cond = mir_lower_expr(ctx, if_s->condition);
    mir_build_condbr(&ctx->builder, cond, then_bb, else_bb ? else_bb : merge_bb);

    /* Then branch */
    mir_builder_set_block(&ctx->builder, then_bb);
    mir_lower_stmt(ctx, if_s->then_branch);
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_build_br(&ctx->builder, merge_bb);
    }

    /* Else branch */
    if (else_bb) {
        mir_builder_set_block(&ctx->builder, else_bb);
        mir_lower_stmt(ctx, if_s->else_branch);
        if (!mir_block_is_terminated(ctx->builder.current_block)) {
            mir_build_br(&ctx->builder, merge_bb);
        }
    }

    (void)continue_in(ctx, merge_bb);
}

static void lower_while(MirLowerCtx* ctx, Stmt* stmt) {
    WhileStmt* w = &stmt->as.while_stmt;

    MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "while.cond");
    MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "while.body");
    MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "while.exit");

    /* Push loop targets */
    assert(ctx->loop_depth < 32);
    ctx->loop_stack[ctx->loop_depth].break_bb = exit_bb;
    ctx->loop_stack[ctx->loop_depth].continue_bb = cond_bb;
    ctx->loop_stack[ctx->loop_depth].arc_depth = ctx->arc_scope_depth;
    ctx->loop_depth++;

    mir_build_br(&ctx->builder, cond_bb);

    /* Condition */
    mir_builder_set_block(&ctx->builder, cond_bb);
    MirValueId cond = mir_lower_expr(ctx, w->condition);
    mir_build_condbr(&ctx->builder, cond, body_bb, exit_bb);

    /* Body */
    mir_builder_set_block(&ctx->builder, body_bb);
    mir_lower_stmt(ctx, w->body);
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_build_br(&ctx->builder, cond_bb);
    }

    ctx->loop_depth--;
    mir_builder_set_block(&ctx->builder, exit_bb);
}

static void lower_for(MirLowerCtx* ctx, Stmt* stmt) {
    ForStmt* f = &stmt->as.for_stmt;

    /* Initializer */
    if (f->variable) {
        MirType* var_type = mir_lower_type(ctx, f->var_type);
        MirValueId alloca_id = mir_build_alloca(&ctx->builder, var_type);
        mir_lower_var_set(ctx, f->variable, alloca_id, var_type);
        if (f->initializer) {
            MirValueId init = mir_lower_expr(ctx, f->initializer);
            mir_build_store(&ctx->builder, alloca_id, init);
        }
    }

    MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "for.cond");
    MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "for.body");
    MirBlock* incr_bb = mir_function_add_block(ctx->builder.func, "for.incr");
    MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "for.exit");

    ctx->loop_stack[ctx->loop_depth].break_bb = exit_bb;
    ctx->loop_stack[ctx->loop_depth].continue_bb = incr_bb;
    ctx->loop_stack[ctx->loop_depth].arc_depth = ctx->arc_scope_depth;
    ctx->loop_depth++;

    mir_build_br(&ctx->builder, cond_bb);

    /* Condition */
    mir_builder_set_block(&ctx->builder, cond_bb);
    if (f->condition) {
        MirValueId cond = mir_lower_expr(ctx, f->condition);
        mir_build_condbr(&ctx->builder, cond, body_bb, exit_bb);
    } else {
        mir_build_br(&ctx->builder, body_bb); /* infinite loop */
    }

    /* Body */
    mir_builder_set_block(&ctx->builder, body_bb);
    mir_lower_stmt(ctx, f->body);
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_build_br(&ctx->builder, incr_bb);
    }

    /* Increment */
    if (continue_in(ctx, incr_bb)) {
        if (f->increment) mir_lower_stmt(ctx, f->increment);
        mir_build_br(&ctx->builder, cond_bb);
    }

    ctx->loop_depth--;
    (void)continue_in(ctx, exit_bb);
}

/* A sequence being iterated: where its elements start and how many it has. */
typedef struct {
    MirValueId data;
    MirValueId length;
} IterSource;

/* Own the array for the whole loop: the body may reassign or drop the binding
 * it came from. */
static void own_iterated_array(MirLowerCtx* ctx, Expr* expr, MirValueId array) {
    MirValueId home = mir_build_alloca(&ctx->builder,
        mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    if (!mir_lower_expr_transfers_fresh_arc(ctx, expr))
        mir_build_arc_retain(&ctx->builder, array);
    mir_build_store(&ctx->builder, home, array);
    mir_lower_own_slot(ctx, home);
}

static IterSource lower_iter_source(MirLowerCtx* ctx, Expr* iterable, DataType elem_dt,
                                    const char* class_name) {
    MirType* i64_ty = mir_type_i64(ctx->module);
    IterSource src = { MIR_VALUE_NONE, MIR_VALUE_NONE };

    if (iterable->data_type == TYPE_SLICE) {
        MirSlice slice = mir_lower_slice_value(ctx, iterable);
        src.data = slice.data;
        src.length = slice.length;
        if (slice.object != MIR_VALUE_NONE)
            own_iterated_array(ctx, slice.array, slice.object);
    } else if (iterable->data_type == TYPE_STATIC_ARRAY) {
        src.length = static_array_length(ctx, iterable);
        src.data = mir_lower_expr(ctx, iterable);
    } else {
        MirValueId array = mir_lower_expr(ctx, iterable);
        own_iterated_array(ctx, iterable, array);
        src.length = mir_build_load(&ctx->builder,
            mir_build_get_field_ptr_typed(&ctx->builder, array, 1,
                                          mir_type_ptr(ctx->module, i64_ty)), i64_ty);
        src.data = mir_build_get_field_ptr_typed(&ctx->builder, array, 2,
            heap_array_data_ptr_type(ctx, iterable, elem_dt, class_name));
    }
    return src;
}

static void lower_for_in_array(MirLowerCtx* ctx, ForInStmt* f) {
    MirType* i64_ty = mir_type_i64(ctx->module);
    MirType* elem_ty = mir_lower_named_type(ctx, f->var_type, f->var_class_name);
    int outer_depth = ctx->arc_scope_depth;
    int outer_vars = ctx->var_map_count;
    MirValueId one = mir_build_const_int(&ctx->builder, 1, i64_ty);

    ctx->arc_scope_depth++; /* scope of the iterated array */
    IterSource src = lower_iter_source(ctx, f->iterable, f->var_type, f->var_class_name);
    if (src.data == MIR_VALUE_NONE || src.length == MIR_VALUE_NONE) {
        mir_lower_error(ctx, "for-in: unsupported iterable expression");
        ctx->arc_scope_depth = outer_depth;
        return;
    }

    MirValueId idx_ptr = mir_build_alloca(&ctx->builder, i64_ty);
    MirValueId var_ptr = mir_build_alloca(&ctx->builder, elem_ty);
    bool managed = mir_lower_type_is_arc_class(ctx, f->var_type, f->var_class_name);
    mir_build_store(&ctx->builder, idx_ptr, mir_build_const_int(&ctx->builder, 0, i64_ty));

    MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "foreach.cond");
    MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "foreach.body");
    MirBlock* incr_bb = mir_function_add_block(ctx->builder.func, "foreach.incr");
    MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "foreach.exit");
    ctx->loop_stack[ctx->loop_depth].break_bb = exit_bb;
    ctx->loop_stack[ctx->loop_depth].continue_bb = incr_bb;
    ctx->loop_stack[ctx->loop_depth].arc_depth = ctx->arc_scope_depth;
    ctx->loop_depth++;
    mir_build_br(&ctx->builder, cond_bb);

    mir_builder_set_block(&ctx->builder, cond_bb);
    MirValueId idx = mir_build_load(&ctx->builder, idx_ptr, i64_ty);
    mir_build_condbr(&ctx->builder, mir_build_cmp_lt(&ctx->builder, idx, src.length),
                     body_bb, exit_bb);

    mir_builder_set_block(&ctx->builder, body_bb);
    ctx->arc_scope_depth++; /* scope of the loop variable */
    MirValueId elem = mir_build_load(&ctx->builder,
        mir_build_get_elem_ptr(&ctx->builder, src.data, idx), elem_ty);
    if (managed) mir_build_arc_retain(&ctx->builder, elem);
    mir_build_store(&ctx->builder, var_ptr, elem);
    mir_lower_var_set(ctx, f->var_name, var_ptr, elem_ty);
    if (managed) mir_lower_own_slot(ctx, var_ptr);
    mir_lower_stmt(ctx, f->body);
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_lower_emit_arc_releases_from(ctx, ctx->arc_scope_depth);
        mir_build_br(&ctx->builder, incr_bb);
    }
    mir_lower_arc_scope_pop_to(ctx, outer_depth + 1);

    if (continue_in(ctx, incr_bb)) {
        idx = mir_build_load(&ctx->builder, idx_ptr, i64_ty);
        mir_build_store(&ctx->builder, idx_ptr, mir_build_add(&ctx->builder, idx, one));
        mir_build_br(&ctx->builder, cond_bb);
    }

    ctx->loop_depth--;
    mir_builder_set_block(&ctx->builder, exit_bb);
    mir_lower_emit_arc_releases_from(ctx, outer_depth + 1);
    mir_lower_arc_scope_pop_to(ctx, outer_depth);
    ctx->var_map_count = outer_vars;
}

static void lower_for_in(MirLowerCtx* ctx, Stmt* stmt) {
    ForInStmt* f = &stmt->as.for_in_stmt;
    if (!f->iterable) return;

    bool is_range = f->iterable->type == EXPR_BINARY &&
        (f->iterable->as.binary.operator == TOKEN_RANGE ||
         f->iterable->as.binary.operator == TOKEN_RANGE_INCLUSIVE);

    if (!is_range) {
        lower_for_in_array(ctx, f);
        return;
    }

    BinaryExpr* range = &f->iterable->as.binary;
    MirType* int_type = mir_type_i64(ctx->module);
    MirType* var_type = mir_lower_type(ctx, f->var_type);
    int outer_vars = ctx->var_map_count;
    /* The counter is 64 bits wide so that an inclusive range can end at the
     * largest value of the loop variable's type. */
    MirValueId counter_ptr = mir_build_alloca(&ctx->builder, int_type);
    MirValueId var_ptr = mir_build_alloca(&ctx->builder, var_type);
    MirValueId end_ptr = mir_build_alloca(&ctx->builder, int_type);
    mir_build_store(&ctx->builder, counter_ptr,
        coerce_int_width(ctx, mir_lower_expr(ctx, range->left), int_type));
    mir_build_store(&ctx->builder, end_ptr,
        coerce_int_width(ctx, mir_lower_expr(ctx, range->right), int_type));

    MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "range.cond");
    MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "range.body");
    MirBlock* incr_bb = mir_function_add_block(ctx->builder.func, "range.incr");
    MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "range.exit");

    ctx->loop_stack[ctx->loop_depth].break_bb = exit_bb;
    ctx->loop_stack[ctx->loop_depth].continue_bb = incr_bb;
    ctx->loop_stack[ctx->loop_depth].arc_depth = ctx->arc_scope_depth;
    ctx->loop_depth++;
    mir_build_br(&ctx->builder, cond_bb);

    mir_builder_set_block(&ctx->builder, cond_bb);
    MirValueId current = mir_build_load(&ctx->builder, counter_ptr, int_type);
    MirValueId end = mir_build_load(&ctx->builder, end_ptr, int_type);
    MirValueId cond = range->operator == TOKEN_RANGE_INCLUSIVE
        ? mir_build_cmp_le(&ctx->builder, current, end)
        : mir_build_cmp_lt(&ctx->builder, current, end);
    mir_build_condbr(&ctx->builder, cond, body_bb, exit_bb);

    mir_builder_set_block(&ctx->builder, body_bb);
    mir_build_store(&ctx->builder, var_ptr, coerce_int_width(ctx, current, var_type));
    mir_lower_var_set(ctx, f->var_name, var_ptr, var_type);
    mir_lower_stmt(ctx, f->body);
    ctx->var_map_count = outer_vars;
    if (!mir_block_is_terminated(ctx->builder.current_block))
        mir_build_br(&ctx->builder, incr_bb);

    if (continue_in(ctx, incr_bb)) {
        current = mir_build_load(&ctx->builder, counter_ptr, int_type);
        MirValueId one = mir_build_const_int(&ctx->builder, 1, int_type);
        mir_build_store(&ctx->builder, counter_ptr,
                        mir_build_add(&ctx->builder, current, one));
        mir_build_br(&ctx->builder, cond_bb);
    }

    ctx->loop_depth--;
    mir_builder_set_block(&ctx->builder, exit_bb);
}

static void lower_match(MirLowerCtx* ctx, Stmt* stmt) {
    MatchStmt* m = &stmt->as.match_stmt;
    MirValueId subject = mir_lower_expr(ctx, m->subject);
    MirBlock* merge_bb = mir_function_add_block(ctx->builder.func, "match.merge");

    /* Lower each arm as a conditional chain */
    MirBlock* next_test = NULL;
    for (int i = 0; i < m->arm_count; i++) {
        MatchArm* arm = &m->arms[i];
        MirBlock* arm_bb = mir_function_add_block(ctx->builder.func, "match.arm");
        /* A wildcard takes what is left. So does the last arm of a match that
         * covers every value. */
        bool takes_rest = !arm->pattern || (m->is_exhaustive && i + 1 == m->arm_count);

        next_test = NULL;
        if (takes_rest) {
            mir_build_br(&ctx->builder, arm_bb);
        } else {
            next_test = (i + 1 < m->arm_count)
                        ? mir_function_add_block(ctx->builder.func, "match.test")
                        : merge_bb;
            if (arm->pattern->type == EXPR_BINARY &&
                (arm->pattern->as.binary.operator == TOKEN_RANGE ||
                 arm->pattern->as.binary.operator == TOKEN_RANGE_INCLUSIVE)) {
                BinaryExpr* range = &arm->pattern->as.binary;
                MirValueId lower = mir_lower_expr(ctx, range->left);
                MirValueId above_lower = mir_build_cmp_ge(&ctx->builder, subject, lower);
                MirBlock* upper_test = mir_function_add_block(
                    ctx->builder.func, "match.range.upper");
                mir_build_condbr(&ctx->builder, above_lower, upper_test, next_test);
                mir_builder_set_block(&ctx->builder, upper_test);
                MirValueId upper = mir_lower_expr(ctx, range->right);
                MirValueId below_upper = range->operator == TOKEN_RANGE_INCLUSIVE
                    ? mir_build_cmp_le(&ctx->builder, subject, upper)
                    : mir_build_cmp_lt(&ctx->builder, subject, upper);
                mir_build_condbr(&ctx->builder, below_upper, arm_bb, next_test);
            } else {
                MirValueId pat_val = mir_lower_expr(ctx, arm->pattern);
                MirValueId cond = mir_build_cmp_eq(&ctx->builder, subject, pat_val);
                mir_build_condbr(&ctx->builder, cond, arm_bb, next_test);
            }
        }

        mir_builder_set_block(&ctx->builder, arm_bb);
        if (arm->body) mir_lower_stmt(ctx, arm->body);
        if (!mir_block_is_terminated(ctx->builder.current_block)) {
            mir_build_br(&ctx->builder, merge_bb);
        }

        if (takes_rest) break;
        if (next_test != merge_bb) mir_builder_set_block(&ctx->builder, next_test);
    }

    (void)continue_in(ctx, merge_bb);
}

void mir_lower_return_value(MirLowerCtx* ctx, Expr* value) {
    MirValueId val = MIR_VALUE_NONE;

    if (value) {
        val = mir_lower_expr(ctx, value);
        /* Managed results leave at +1. An owned local gives up its own
         * reference; anything else that is not already fresh (a field, an
         * element, `this`, a global) must be retained before the scope
         * releases below can drop the last owner. */
        if (mir_lower_type_is_arc_class(ctx, value->data_type, value->class_name)) {
            MirValueId home = value->type == EXPR_VARIABLE
                ? mir_lower_var_get(ctx, value->as.variable.name, NULL)
                : MIR_VALUE_NONE;
            if (home != MIR_VALUE_NONE && mir_lower_slot_is_owned(ctx, home)) {
                mir_build_store(&ctx->builder, home, mir_build_const_null(&ctx->builder,
                    mir_type_ptr(ctx->module, mir_type_i8(ctx->module))));
            } else if (!mir_lower_expr_transfers_fresh_arc(ctx, value)) {
                mir_build_arc_retain(&ctx->builder, val);
            }
        }
    }

    mir_lower_emit_arc_releases_from(ctx, 0);

    if (ctx->builder.func->return_type->kind == MIR_TYPE_VOID) {
        /* `=> f()` where f returns nothing. */
        mir_build_ret_void(&ctx->builder);
    } else if (value) {
        mir_build_ret(&ctx->builder,
                      coerce_int_width(ctx, val, ctx->builder.func->return_type));
    } else {
        mir_build_ret_void(&ctx->builder);
    }
}

void mir_lower_finish_function(MirLowerCtx* ctx) {
    MirType* type = ctx->builder.func->return_type;
    if (mir_block_is_terminated(ctx->builder.current_block)) return;
    mir_lower_emit_arc_releases_from(ctx, 0);
    if (type->kind != MIR_TYPE_VOID)
        /* Semantic analysis rejects this, so the two disagree about a path. */
        mir_lower_error(ctx, "a function can end without returning a value");
    mir_build_ret_void(&ctx->builder);
}

static void lower_print(MirLowerCtx* ctx, Stmt* stmt) {
    Expr* expr = stmt->as.print.expression;
    DataType dt = expr->data_type;
    MirValueId val = mir_lower_expr(ctx, expr);
    MirType* param;
    const char* print_fn;
    if (type_is_float(dt)) {
        print_fn = "nuwan_print_float";
        param = mir_type_f64(ctx->module);
        if (dt == TYPE_F32) val = mir_build_cast(&ctx->builder, val, param);
    } else if (dt == TYPE_BOOL) {
        print_fn = "nuwan_print_bool";
        param = mir_type_bool(ctx->module);
    } else if (dt == TYPE_STRING) {
        print_fn = "nuwan_print_str";
        param = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    } else if (type_is_unsigned(dt)) {
        print_fn = "nuwan_print_uint";
        val = mir_lower_widen_integer(ctx, val, dt, TYPE_U64);
        param = mir_lower_type(ctx, TYPE_U64);
    } else if (type_is_integer(dt) || dt == TYPE_CLASS) { /* TYPE_CLASS: an enum value */
        print_fn = "nuwan_print_int";
        val = cast_to_i64(ctx, val);
        param = mir_type_i64(ctx->module);
    } else {
        mir_lower_error(ctx, "print: unsupported value type");
        return;
    }
    (void)mir_lower_runtime_call(ctx, print_fn, mir_type_void(ctx->module), &param, 1, &val);
    mir_lower_release_if_fresh(ctx, expr, val);
}

static void lower_block(MirLowerCtx* ctx, Stmt* stmt) {
    BlockStmt* block = &stmt->as.block;
    int saved_depth = ctx->arc_scope_depth;
    int saved_var_count = ctx->var_map_count;
    ctx->arc_scope_depth++;

    for (int i = 0; i < block->stmt_count; i++) {
        mir_lower_stmt(ctx, block->statements[i]);
        /* Stop if block was terminated (return/break/continue) */
        if (mir_block_is_terminated(ctx->builder.current_block)) break;
    }

    /* Scope exit: release ARC locals declared in this block. */
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_lower_emit_arc_releases_from(ctx, saved_depth + 1);
    }
    mir_lower_arc_scope_pop_to(ctx, saved_depth);
    ctx->var_map_count = saved_var_count;
}

void mir_lower_stmt(MirLowerCtx* ctx, Stmt* stmt) {
    if (!stmt) return;

    switch (stmt->type) {
        case STMT_DECLARATION:
        case STMT_CONST_DECL:
            lower_declaration(ctx, stmt);
            break;
        case STMT_ASSIGNMENT:
            lower_assignment(ctx, stmt);
            break;
        case STMT_IF:
            lower_if(ctx, stmt);
            break;
        case STMT_WHILE:
            lower_while(ctx, stmt);
            break;
        case STMT_FOR:
            lower_for(ctx, stmt);
            break;
        case STMT_FOR_IN:
            lower_for_in(ctx, stmt);
            break;
        case STMT_MATCH:
            lower_match(ctx, stmt);
            break;
        case STMT_RETURN:
            mir_lower_return_value(ctx, stmt->as.return_stmt.value);
            break;
        case STMT_BREAK:
            if (ctx->loop_depth > 0) {
                mir_lower_emit_arc_releases_from(ctx,
                    ctx->loop_stack[ctx->loop_depth - 1].arc_depth + 1);
                mir_build_br(&ctx->builder, ctx->loop_stack[ctx->loop_depth - 1].break_bb);
            }
            break;
        case STMT_CONTINUE:
            if (ctx->loop_depth > 0) {
                mir_lower_emit_arc_releases_from(ctx,
                    ctx->loop_stack[ctx->loop_depth - 1].arc_depth + 1);
                mir_build_br(&ctx->builder, ctx->loop_stack[ctx->loop_depth - 1].continue_bb);
            }
            break;
        case STMT_PRINT:
            lower_print(ctx, stmt);
            break;
        case STMT_EXPR:
            mir_lower_release_if_fresh(ctx, stmt->as.expr_stmt.expression,
                                       mir_lower_expr(ctx, stmt->as.expr_stmt.expression));
            break;
        case STMT_BLOCK:
            lower_block(ctx, stmt);
            break;
        case STMT_FUNCTION:
            /* Nested function — lower as separate MIR function */
            mir_lower_function(ctx, stmt);
            break;
        case STMT_TRY:
        case STMT_THROW:
            mir_lower_error(ctx, "try and throw are not supported by the MIR backends");
            break;
        case STMT_INCLUDE:
        case STMT_CLASS:
        case STMT_EXTERN:
        case STMT_STRUCT:
        case STMT_ENUM:
        case STMT_UNION:
        case STMT_TRAIT:
        case STMT_IMPL:
            /* Complex constructs — handled individually or deferred */
            break;
    }
}

/* ================================================================
 * Function lowering
 * ================================================================ */

MirFunction* mir_lower_function(MirLowerCtx* ctx, Stmt* func_stmt) {
    FunctionStmt* f = &func_stmt->as.function;

    MirType* ret_type = mir_lower_named_type(ctx, f->return_type,
        f->return_type_info ? f->return_type_info->type_name : NULL);

    int mir_param_count = mir_lower_param_slots(f->parameters, f->param_count);
    MirParam* params = NULL;
    if (mir_param_count > 0) {
        params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                  mir_param_count * sizeof(MirParam));
        mir_lower_fill_params(ctx, f->parameters, f->param_count, params);
    }

    MirFunction* mir_func = mir_module_add_function(ctx->module, f->name,
                                                     ret_type, params, mir_param_count);

    /* Save and set up context */
    MirBuilder saved_builder = ctx->builder;
    int saved_var_count = ctx->var_map_count;
    int saved_loop_depth = ctx->loop_depth;
    ctx->loop_depth = 0;

    MirBlock* entry = mir_function_add_block(mir_func, "entry");
    mir_builder_init(&ctx->builder, ctx->module, mir_func);
    mir_func->is_async = f->is_async;
    mir_builder_set_block(&ctx->builder, entry);

    int saved_arc_count = ctx->arc_owned_count;
    int saved_arc_depth = ctx->arc_scope_depth;
    ctx->arc_scope_depth = 0;

    mir_lower_bind_params(ctx, f->parameters, f->param_count, mir_func, 0);

    /* Lower body */
    if (f->body) {
        mir_lower_stmt(ctx, f->body);
    }

    mir_lower_finish_function(ctx);

    /* Restore context */
    ctx->builder = saved_builder;
    ctx->var_map_count = saved_var_count;
    ctx->loop_depth = saved_loop_depth;
    ctx->arc_owned_count = saved_arc_count;
    ctx->arc_scope_depth = saved_arc_depth;

    return mir_func;
}

/* ================================================================
 * Top-level: lower entire program
 * ================================================================ */

static void lower_class(MirLowerCtx* ctx, Stmt* stmt) {
    ClassStmt* cls = &stmt->as.class_stmt;
    int ctor_count = 0;
    int ctor_ordinal = 0;

    for (int i = 0; i < cls->method_count; i++) {
        if (cls->methods[i].is_constructor) ctor_count++;
    }

    /* Lower each method as a standalone function with mangled name */
    for (int i = 0; i < cls->method_count; i++) {
        MethodDecl* m = &cls->methods[i];
        if (!m->body && !m->is_constructor) continue;

        char mangled[256];
        if (m->is_constructor && ctor_count > 1) {
            snprintf(mangled, sizeof(mangled), "%s_%s__ctor%d",
                     cls->name, m->name, ctor_ordinal);
        } else {
            snprintf(mangled, sizeof(mangled), "%s_%s", cls->name, m->name);
        }
        if (m->is_constructor) ctor_ordinal++;

        /* Instance methods take the receiver as a hidden first parameter. */
        int hidden = m->is_static ? 0 : 1;
        int total_params = hidden + mir_lower_param_slots(m->parameters, m->param_count);
        MirParam* params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                            (size_t)(total_params + 1) * sizeof(MirParam));
        if (hidden) {
            params[0].name = "this";
            params[0].type = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
            params[0].value_id = MIR_VALUE_NONE;
        }
        mir_lower_fill_params(ctx, m->parameters, m->param_count, params + hidden);

        MirType* ret_type = mir_lower_named_type(ctx, m->return_type, m->return_class_name);
        MirFunction* mir_func = mir_module_add_function(ctx->module, mangled,
                                                         ret_type, params, total_params);

        MirBuilder saved = ctx->builder;
        int saved_vars = ctx->var_map_count;
        int saved_arc_count = ctx->arc_owned_count;
        int saved_arc_depth = ctx->arc_scope_depth;
        ctx->loop_depth = 0;
        ctx->arc_scope_depth = 0;

        MirBlock* entry = mir_function_add_block(mir_func, "entry");
        mir_builder_init(&ctx->builder, ctx->module, mir_func);
        mir_builder_set_block(&ctx->builder, entry);

        if (hidden) {
            MirValueId self = mir_build_alloca(&ctx->builder, mir_func->params[0].type);
            mir_build_store(&ctx->builder, self, mir_func->params[0].value_id);
            mir_lower_var_set(ctx, "this", self, mir_func->params[0].type);
        }
        mir_lower_bind_params(ctx, m->parameters, m->param_count, mir_func, hidden);

        if (m->body) mir_lower_stmt(ctx, m->body);
        mir_lower_finish_function(ctx);

        ctx->builder = saved;
        ctx->var_map_count = saved_vars;
        ctx->arc_owned_count = saved_arc_count;
        ctx->arc_scope_depth = saved_arc_depth;
    }
}

static void lower_impl(MirLowerCtx* ctx, Stmt* stmt) {
    ImplStmt* impl = &stmt->as.impl_stmt;

    for (int i = 0; i < impl->method_count; i++) {
        if (impl->methods[i] && impl->methods[i]->type == STMT_FUNCTION) {
            FunctionStmt* m = &impl->methods[i]->as.function;

            char mangled[256];
            snprintf(mangled, sizeof(mangled), "%s_%s", impl->target_name, m->name);

            /* Temporarily rename the function for lowering */
            char* original_name = m->name;
            m->name = mangled;
            mir_lower_function(ctx, impl->methods[i]);
            m->name = original_name;
        }
    }
}

static void lower_extern(MirLowerCtx* ctx, Stmt* stmt) {
    ExternStmt* ext = &stmt->as.extern_stmt;
    MirType* ret_type = mir_lower_named_type(ctx, ext->return_type, ext->class_name);

    MirParam* params = NULL;
    if (ext->param_count > 0) {
        params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                  ext->param_count * sizeof(MirParam));
        for (int i = 0; i < ext->param_count; i++) {
            params[i].name = ext->parameters[i].name;
            params[i].type = mir_lower_named_type(ctx, ext->parameters[i].type,
                                                  ext->parameters[i].class_name);
            params[i].value_id = MIR_VALUE_NONE;
        }
    }

    MirFunction* func = mir_module_add_function(ctx->module, ext->name,
                                                 ret_type, params, ext->param_count);
    func->is_extern = true;
    func->in_c_header = mir_lower_check_c_function(ctx, ext);
}

MirModule* mir_lower_program(Stmt** statements, int stmt_count,
                              SymbolTable* symtable, const char* module_name) {
    MirModule* module = mir_module_create(module_name);
    bool has_static_fields = false;

    MirLowerCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.module = module;
    ctx.symtable = symtable;
    ctx.var_map = NULL;
    ctx.var_map_count = 0;
    ctx.var_map_capacity = 0;
    ctx.loop_depth = 0;
    ctx.lowering_toplevel = false;
    ctx.error_count = 0;

    /* First pass: collect externs and type declarations */
    for (int i = 0; i < stmt_count; i++) {
        if (!statements[i]) continue;
        switch (statements[i]->type) {
            case STMT_EXTERN:
                lower_extern(&ctx, statements[i]);
                break;
            case STMT_STRUCT: {
                /* Register struct as MIR type */
                StructStmt* s = &statements[i]->as.struct_stmt;
                MirType** fields = NULL;
                if (s->field_count > 0) {
                    fields = (MirType**)mir_arena_alloc(module->arena,
                              s->field_count * sizeof(MirType*));
                    for (int j = 0; j < s->field_count; j++) {
                        fields[j] = mir_lower_type(&ctx, s->fields[j].type);
                    }
                }
                mir_type_struct(module, s->name, fields, s->field_count);
                break;
            }
            default:
                break;
        }
    }

    /* Second pass: register top-level globals so functions can reference them. */
    for (int i = 0; i < stmt_count; i++) {
        if (!statements[i]) continue;
        switch (statements[i]->type) {
            case STMT_DECLARATION:
            case STMT_CONST_DECL:
                register_global_declaration(&ctx, statements[i]);
                break;
            case STMT_CLASS:
                if (register_static_fields(&ctx, statements[i])) has_static_fields = true;
                break;
            default:
                break;
        }
    }

    /* Third pass: lower functions, classes, impls */
    for (int i = 0; i < stmt_count; i++) {
        if (!statements[i]) continue;
        switch (statements[i]->type) {
            case STMT_FUNCTION:
                /* A template that is never used; see frontend/generics.h. */
                if (statements[i]->as.function.type_param_count > 0) break;
                var_map_reset(&ctx);
                mir_lower_function(&ctx, statements[i]);
                break;
            case STMT_CLASS:
                if (statements[i]->as.class_stmt.type_param_count > 0) break;
                lower_class(&ctx, statements[i]);
                break;
            case STMT_IMPL:
                lower_impl(&ctx, statements[i]);
                break;
            default:
                break; /* Handled below as top-level code */
        }
    }

    /* Fourth pass: lower top-level statements into a synthetic entry function.
     * This captures let-declarations, print, expression statements, etc.
     * that appear at file scope outside any fn/class/impl.
     * The function is named "__casprix_entry" and has void→void signature.
     * The legacy AST codegen already emits these as _start / main, so this
     * mirrors that behaviour on the MIR path. */
    {
        bool has_toplevel = has_static_fields && mir_module_find_function(module, "main");
        for (int i = 0; i < stmt_count; i++) {
            if (!statements[i]) continue;
            switch (statements[i]->type) {
                case STMT_FUNCTION: case STMT_CLASS: case STMT_IMPL:
                case STMT_EXTERN: case STMT_STRUCT: case STMT_ENUM:
                case STMT_UNION: case STMT_TRAIT: case STMT_INCLUDE:
                    break;
                default:
                    has_toplevel = true;
                    break;
            }
            if (has_toplevel) break;
        }

        if (has_toplevel) {
            var_map_reset(&ctx);

            MirType* void_type = mir_type_void(module);
            MirFunction* user_main = mir_module_find_function(module, "main");
            MirFunction* entry_func = mir_module_add_function(
                module, user_main ? "__casprix_toplevel" : "__casprix_entry",
                void_type, NULL, 0);

            MirBlock* entry_bb = mir_function_add_block(entry_func, "entry");
            mir_builder_init(&ctx.builder, module, entry_func);
            mir_builder_set_block(&ctx.builder, entry_bb);
            ctx.lowering_toplevel = true;

            for (int i = 0; i < stmt_count; i++)
                initialize_static_fields(&ctx, statements[i]);
            for (int i = 0; i < stmt_count; i++) {
                if (!statements[i]) continue;
                switch (statements[i]->type) {
                    case STMT_FUNCTION: case STMT_CLASS: case STMT_IMPL:
                    case STMT_EXTERN: case STMT_STRUCT: case STMT_ENUM:
                    case STMT_UNION: case STMT_TRAIT: case STMT_INCLUDE:
                        break;   /* already handled */
                    default:
                        if (!mir_block_is_terminated(ctx.builder.current_block))
                            mir_lower_stmt(&ctx, statements[i]);
                        break;
                }
            }

            /* Ensure the entry function is terminated */
            if (!mir_block_is_terminated(ctx.builder.current_block)) {
                mir_lower_emit_arc_releases_from(&ctx, 0);
                if (!user_main) release_globals(&ctx);
                mir_build_ret_void(&ctx.builder);
            }

            ctx.lowering_toplevel = false;
            if (user_main) wrap_user_main(&ctx, user_main);
        }
    }

    free(ctx.var_map);
    free(ctx.arc_owned);
    free(ctx.managed_globals);

    if (ctx.error_count > 0) {
        mir_module_destroy(module);
        return NULL;   /* pipeline reports "MIR lowering failed" and exits 65 */
    }
    return module;
}
