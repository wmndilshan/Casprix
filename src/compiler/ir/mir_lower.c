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

static void var_map_set(MirLowerCtx* ctx, const char* name,
                        MirValueId alloca_id, MirType* type) {
    /* Append so shadowed inner-block bindings restore outer entries cleanly
     * when lower_block resets ctx->var_map_count. var_map_get searches from
     * the top of the stack. */
    if (ctx->var_map_count >= ctx->var_map_capacity) {
        ctx->var_map_capacity = ctx->var_map_capacity ? ctx->var_map_capacity * 2 : 64;
        ctx->var_map = realloc(ctx->var_map,
                       ctx->var_map_capacity * sizeof(ctx->var_map[0]));
    }
    ctx->var_map[ctx->var_map_count].name = name;
    ctx->var_map[ctx->var_map_count].alloca_id = alloca_id;
    ctx->var_map[ctx->var_map_count].slice_len_id = MIR_VALUE_NONE;
    ctx->var_map[ctx->var_map_count].type = type;
    ctx->var_map[ctx->var_map_count].arc_owned = false;
    ctx->var_map[ctx->var_map_count].has_array_elem_dt = false;
    ctx->var_map[ctx->var_map_count].array_elem_dt = TYPE_VOID;
    ctx->var_map_count++;
}

static bool var_map_get_array_elem_dt(MirLowerCtx* ctx, const char* name,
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

static void var_map_set_array_elem_dt(MirLowerCtx* ctx, MirValueId alloca_id,
                                      DataType elem_dt) {
    for (int i = ctx->var_map_count - 1; i >= 0; i--) {
        if (ctx->var_map[i].alloca_id == alloca_id) {
            ctx->var_map[i].has_array_elem_dt = true;
            ctx->var_map[i].array_elem_dt = elem_dt;
            return;
        }
    }
}

static MirValueId var_map_get_slice_len(MirLowerCtx* ctx, const char* name) {
    for (int i = ctx->var_map_count - 1; i >= 0; i--) {
        if (strcmp(ctx->var_map[i].name, name) == 0) {
            return ctx->var_map[i].slice_len_id;
        }
    }
    return MIR_VALUE_NONE;
}

static void var_map_set_slice_len(MirLowerCtx* ctx, MirValueId alloca_id,
                                  MirValueId slice_len_id) {
    for (int i = ctx->var_map_count - 1; i >= 0; i--) {
        if (ctx->var_map[i].alloca_id == alloca_id) {
            ctx->var_map[i].slice_len_id = slice_len_id;
            return;
        }
    }
}

static MirValueId var_map_get(MirLowerCtx* ctx, const char* name, MirType** out_type) {
    for (int i = ctx->var_map_count - 1; i >= 0; i--) {
        if (strcmp(ctx->var_map[i].name, name) == 0) {
            if (out_type) *out_type = ctx->var_map[i].type;
            return ctx->var_map[i].alloca_id;
        }
    }
    if (out_type) *out_type = NULL;
    return MIR_VALUE_NONE;
}

/* ================================================================
 * Type mapping: AST DataType → MIR MirType
 * ================================================================ */

static MirType* lower_type(MirLowerCtx* ctx, DataType dt) {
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
            ctx->error_count++;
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
        case TYPE_SLICE:  return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
        case TYPE_FUNC:   return mir_type_func(ctx->module, mir_type_void(ctx->module), NULL, 0);
        case TYPE_DYN:    return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
        default:
            ctx->error_count++;
            return mir_type_void(ctx->module);
    }
}

static MirType* lower_type_info(MirLowerCtx* ctx, TypeInfo* info) {
    if (!info) {
        return NULL;
    }

    if (info->base == TYPE_STATIC_ARRAY) {
        MirType* elem;
        if (!info->element_type || info->static_size < 1) {
            ctx->error_count++;
            return mir_type_void(ctx->module);
        }
        elem = lower_type_info(ctx, info->element_type);
        if (!elem) {
            ctx->error_count++;
            return mir_type_void(ctx->module);
        }
        return mir_type_array(ctx->module, elem, info->static_size);
    }

    if (info->base == TYPE_FUNC) {
        MirType* ret_type = info->return_type
            ? lower_type_info(ctx, info->return_type)
            : mir_type_void(ctx->module);
        MirType** params = NULL;
        if (info->param_count > 0) {
            params = (MirType**)mir_arena_alloc(ctx->module->arena,
                                                info->param_count * sizeof(MirType*));
            for (int i = 0; i < info->param_count; i++) {
                params[i] = info->param_types && info->param_types[i]
                    ? lower_type_info(ctx, info->param_types[i])
                    : mir_type_i64(ctx->module);
            }
        }
        return mir_type_func(ctx->module, ret_type, params, info->param_count);
    }

    return lower_type(ctx, info->base);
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

    return lower_type(ctx, expr->data_type);
}

static MirType* lower_symbol_closure_handle_type(MirLowerCtx* ctx, Symbol* symbol);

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

    if (symbol->is_closure_value) {
        return lower_symbol_closure_handle_type(ctx, symbol);
    }

    global_idx = mir_module_find_global(ctx->module, symbol->name);
    if (global_idx >= 0 && ctx->module->globals[global_idx].type) {
        return ctx->module->globals[global_idx].type;
    }

    return lower_type(ctx, symbol->type);
}

static MirType* lower_declaration_storage_type(MirLowerCtx* ctx,
                                               DeclarationStmt* decl,
                                               Symbol* symbol) {
    MirType* var_type = lower_type_info(ctx, decl->type_info);

    if (!var_type && decl->initializer && decl->initializer->type_info) {
        var_type = lower_type_info(ctx, decl->initializer->type_info);
    }

    if (symbol && symbol->is_closure_value) {
        var_type = lower_symbol_closure_handle_type(ctx, symbol);
    }

    if (!var_type && decl->type == TYPE_SLICE && symbol &&
        symbol->has_heap_array_elem_type) {
        DataType et = symbol->heap_array_elem_type;
        if (et == TYPE_BOOL || et == TYPE_I8 || et == TYPE_U8 ||
            et == TYPE_I16 || et == TYPE_U16 || et == TYPE_I32 ||
            et == TYPE_U32 || et == TYPE_I64 || et == TYPE_U64 ||
            et == TYPE_F32 || et == TYPE_F64) {
            var_type = mir_type_ptr(ctx->module, lower_type(ctx, et));
        }
    }

    if (!var_type) {
        var_type = lower_type(ctx, decl->type);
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

static MirType* lower_symbol_function_type(MirLowerCtx* ctx, Symbol* symbol) {
    MirType** params = NULL;
    MirType* ret_type;

    if (!symbol) {
        return mir_type_func(ctx->module, mir_type_void(ctx->module), NULL, 0);
    }

    ret_type = lower_type(ctx, symbol->return_type);
    if (symbol->param_count > 0) {
        params = (MirType**)mir_arena_alloc(ctx->module->arena,
                                            symbol->param_count * sizeof(MirType*));
        for (int i = 0; i < symbol->param_count; i++) {
            params[i] = lower_type(ctx, symbol->param_types[i]);
        }
    }

    return mir_type_func(ctx->module, ret_type, params, symbol->param_count);
}

static MirType* lower_capture_param_type(MirLowerCtx* ctx, DataType type) {
    return mir_type_ptr(ctx->module, lower_type(ctx, type));
}

static MirType* lower_lambda_invoke_type(MirLowerCtx* ctx, LambdaExpr* lam) {
    MirType** params = NULL;
    MirType* ret_type = lower_type(ctx, lam ? lam->return_type : TYPE_VOID);
    int total_params = lam ? (lam->param_count + lam->capture_count) : 0;

    if (total_params > 0) {
        params = (MirType**)mir_arena_alloc(ctx->module->arena,
                                            total_params * sizeof(MirType*));
        for (int i = 0; i < total_params; i++) {
            if (lam && i < lam->capture_count) {
                DataType capture_type = lam->captured_types
                    ? lam->captured_types[i]
                    : TYPE_I64;
                params[i] = lower_capture_param_type(ctx, capture_type);
            } else if (lam) {
                params[i] = lower_type(ctx, lam->parameters[i - lam->capture_count].type);
            }
        }
    }

    return mir_type_func(ctx->module, ret_type, params, total_params);
}

static MirType* lower_symbol_closure_invoke_type(MirLowerCtx* ctx, Symbol* symbol) {
    MirType** params = NULL;
    MirType* ret_type;
    int total_params;

    if (!symbol) {
        return mir_type_func(ctx->module, mir_type_void(ctx->module), NULL, 0);
    }

    ret_type = lower_type(ctx, symbol->return_type);
    total_params = symbol->param_count + symbol->closure_capture_count;
    if (total_params > 0) {
        params = (MirType**)mir_arena_alloc(ctx->module->arena,
                                            total_params * sizeof(MirType*));
        for (int i = 0; i < total_params; i++) {
            if (i < symbol->closure_capture_count) {
                DataType capture_type = symbol->closure_capture_types
                    ? symbol->closure_capture_types[i]
                    : TYPE_I64;
                params[i] = lower_capture_param_type(ctx, capture_type);
            } else {
                params[i] = lower_type(ctx, symbol->param_types[i - symbol->closure_capture_count]);
            }
        }
    }

    return mir_type_func(ctx->module, ret_type, params, total_params);
}

static MirType* lower_symbol_closure_handle_type(MirLowerCtx* ctx, Symbol* symbol) {
    MirType** fields;
    MirType* record_type;
    char closure_name[128];
    int field_count;

    if (!symbol || !symbol->is_closure_value) {
        return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    }

    field_count = symbol->closure_capture_count + 1;
    fields = (MirType**)mir_arena_alloc(ctx->module->arena,
                                        field_count * sizeof(MirType*));
    fields[0] = lower_symbol_closure_invoke_type(ctx, symbol);
    for (int i = 0; i < symbol->closure_capture_count; i++) {
        DataType capture_type = symbol->closure_capture_types
            ? symbol->closure_capture_types[i]
            : TYPE_I64;
        fields[i + 1] = lower_capture_param_type(ctx, capture_type);
    }

    snprintf(closure_name, sizeof(closure_name), "__closure_%d", symbol->closure_lambda_id);
    record_type = mir_type_struct(ctx->module, closure_name, fields, field_count);
    return mir_type_ptr(ctx->module, record_type);
}

/* ================================================================
 * Expression lowering — recursive descent
 * ================================================================ */

static MirValueId lower_expr(MirLowerCtx* ctx, Expr* expr);
static void lower_stmt(MirLowerCtx* ctx, Stmt* stmt);
static MirValueId lower_lambda(MirLowerCtx* ctx, Expr* expr);

static MirValueId lower_literal(MirLowerCtx* ctx, Expr* expr) {
    LiteralExpr* lit = &expr->as.literal;
    switch (lit->type) {
        case TYPE_I32:
        case TYPE_I64:
        case TYPE_I8:
        case TYPE_I16:
            return mir_build_const_int(&ctx->builder, lit->value.int_value,
                                       lower_type(ctx, lit->type));
        case TYPE_U8:
        case TYPE_U16:
        case TYPE_U32:
        case TYPE_U64:
            return mir_build_const_int(&ctx->builder, lit->value.int_value,
                                       lower_type(ctx, lit->type));
        case TYPE_F32:
        case TYPE_F64:
            return mir_build_const_float(&ctx->builder, lit->value.float_value,
                                         lower_type(ctx, lit->type));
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

static MirValueId lower_variable(MirLowerCtx* ctx, Expr* expr) {
    VariableExpr* var = &expr->as.variable;
    MirType* var_type = NULL;
    MirValueId alloca_id = var_map_get(ctx, var->name, &var_type);
    Symbol* symbol = NULL;

    if (alloca_id == MIR_VALUE_NONE) {
        if (ctx->symtable) {
            symbol = lookup_symbol(ctx->symtable, var->name);
            if (symbol && symbol->kind == SYMBOL_FUNCTION) {
                return mir_build_const_func(&ctx->builder, var->name,
                                            lower_symbol_function_type(ctx, symbol));
            }
            if (symbol_is_global_variable(symbol)) {
                MirType* global_type = lower_symbol_storage_type(ctx, symbol);
                MirValueId global_ptr = lower_global_addr(ctx, var->name,
                                                          global_type,
                                                          symbol->is_const);
                return mir_build_load(&ctx->builder, global_ptr,
                                      global_type ? global_type : mir_type_i64(ctx->module));
            }
        }

        /* Global or external — emit as call to getter or raw symbol reference */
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
        mir_lower_arc_owned_mark_moved(ctx, alloca_id);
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

static MirValueId ensure_str_extern_call(MirLowerCtx* ctx, const char* name,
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

static MirValueId lower_binary(MirLowerCtx* ctx, Expr* expr) {
    BinaryExpr* bin = &expr->as.binary;
    MirValueId lhs = lower_expr(ctx, bin->left);
    MirValueId rhs = lower_expr(ctx, bin->right);

    if (bin->left->data_type == TYPE_STRING || bin->right->data_type == TYPE_STRING) {
        MirType* ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
        MirType* ptypes[2] = { ptr_ty, ptr_ty };
        MirValueId args[2] = { lhs, rhs };
        bool lhs_fresh = mir_lower_expr_transfers_fresh_arc(bin->left);
        bool rhs_fresh = mir_lower_expr_transfers_fresh_arc(bin->right);
        if (bin->operator == TOKEN_PLUS ||
            bin->operator == TOKEN_EQUAL ||
            bin->operator == TOKEN_NOT_EQUAL) {
            MirValueId result;
            if (bin->operator == TOKEN_PLUS) {
                result = ensure_str_extern_call(ctx, "casprix_native_str_concat",
                                                ptr_ty, ptypes, 2, args);
            } else {
                result = ensure_str_extern_call(ctx, "casprix_native_str_eq",
                                                mir_type_bool(ctx->module), ptypes, 2, args);
                if (bin->operator == TOKEN_NOT_EQUAL)
                    result = mir_build_cmp_eq(&ctx->builder, result,
                                              mir_build_const_bool(&ctx->builder, false));
            }
            if (lhs_fresh) mir_build_arc_release(&ctx->builder, lhs);
            if (rhs_fresh) mir_build_arc_release(&ctx->builder, rhs);
            return result;
        }
    }

    MirType* lhs_type = mir_function_value_type(ctx->builder.func, lhs);
    MirType* rhs_type = mir_function_value_type(ctx->builder.func, rhs);
    bool is_float = mir_type_is_float(lhs_type) || mir_type_is_float(rhs_type) ||
                    bin->left->data_type == TYPE_F32 || bin->left->data_type == TYPE_F64 ||
                    bin->right->data_type == TYPE_F32 || bin->right->data_type == TYPE_F64;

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
        case TOKEN_AND:       return mir_build_logic_and(&ctx->builder, lhs, rhs);
        case TOKEN_OR:        return mir_build_logic_or(&ctx->builder, lhs, rhs);

        default:
            return mir_build_add(&ctx->builder, lhs, rhs); /* fallback */
    }
}

static MirValueId lower_unary(MirLowerCtx* ctx, Expr* expr) {
    UnaryExpr* un = &expr->as.unary;

    switch (un->operator) {
        case TOKEN_MINUS: {
            MirValueId operand = lower_expr(ctx, un->operand);
            bool is_float = (un->operand->data_type == TYPE_F32 ||
                            un->operand->data_type == TYPE_F64);
            return is_float ? mir_build_fneg(&ctx->builder, operand)
                            : mir_build_neg(&ctx->builder, operand);
        }
        case TOKEN_NOT: {
            MirValueId operand = lower_expr(ctx, un->operand);
            return mir_build_logic_not(&ctx->builder, operand);
        }
        case TOKEN_BITNOT: {
            MirValueId operand = lower_expr(ctx, un->operand);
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
                MirValueId place = var_map_get(ctx, un->operand->as.variable.name,
                                               &var_type);
                if (place != MIR_VALUE_NONE) {
                    return un->is_mut
                        ? mir_build_borrow_mut(&ctx->builder, place)
                        : mir_build_borrow(&ctx->builder, place);
                }
            }
            MirValueId operand = lower_expr(ctx, un->operand);
            return un->is_mut
                ? mir_build_borrow_mut(&ctx->builder, operand)
                : mir_build_borrow(&ctx->builder, operand);
        }
        default: {
            MirValueId operand = lower_expr(ctx, un->operand);
            return operand;
        }
    }
}

static const char* lambda_symbol_name(MirLowerCtx* ctx, LambdaExpr* lam) {
    char lambda_name[128];
    int lambda_id = lam ? lam->closure_id : ctx->lambda_counter++;
    snprintf(lambda_name, sizeof(lambda_name), "__lambda_%d", lambda_id);
    return mir_arena_strdup(ctx->module->arena, lambda_name);
}

static MirValueId lower_captured_addr(MirLowerCtx* ctx, const char* name, DataType type) {
    MirType* var_type = NULL;
    MirValueId alloca_id = var_map_get(ctx, name, &var_type);

    (void)var_type;

    if (alloca_id == MIR_VALUE_NONE) {
        return mir_build_const_null(&ctx->builder, lower_capture_param_type(ctx, type));
    }

    return alloca_id;
}

static MirValueId allocate_var_storage(MirLowerCtx* ctx, const char* name, MirType* var_type) {
    Symbol* symbol = NULL;
    if (ctx->symtable && name) {
        symbol = lookup_symbol(ctx->symtable, name);
    }
    if (symbol && symbol->is_heap_allocated) {
        return mir_build_obj_alloc_kind(&ctx->builder, "$var", 8, MIR_ALLOC_VAR, NULL, 0);
    }
    return mir_build_alloca(&ctx->builder, var_type);
}

static MirValueId build_lambda_closure_handle(MirLowerCtx* ctx, LambdaExpr* lam,
                                              const char* lambda_name) {
    MirValueId closure_record;
    MirValueId fn_ptr;

    if (!lam || lam->capture_count <= 0) {
        return mir_build_const_null(&ctx->builder,
                                    mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    }

    closure_record = mir_build_obj_alloc_kind(&ctx->builder, "$closure",
                                              (1 + lam->capture_count) * 8,
                                              MIR_ALLOC_CLOSURE, NULL, 0);
    fn_ptr = mir_build_const_func(&ctx->builder, lambda_name, lower_lambda_invoke_type(ctx, lam));

    {
        MirValueId slot_ptr = mir_build_get_field_ptr(&ctx->builder, closure_record, 0);
        mir_build_store(&ctx->builder, slot_ptr, fn_ptr);
    }

    for (int i = 0; i < lam->capture_count; i++) {
        DataType capture_type = lam->captured_types ? lam->captured_types[i] : TYPE_I64;
        MirValueId capture_addr = lower_captured_addr(ctx, lam->captured_vars[i], capture_type);
        MirValueId slot_ptr = mir_build_get_field_ptr(&ctx->builder, closure_record, i + 1);
        mir_build_store(&ctx->builder, slot_ptr, capture_addr);
    }

    return closure_record;
}

static MirValueId lower_closure_value_call(MirLowerCtx* ctx, Expr* expr, Symbol* callee_symbol) {
    CallExpr* call = &expr->as.call;
    MirValueId closure_handle;
    MirValueId fn_slot;
    MirValueId fn_ptr;
    MirValueId* args = NULL;
    MirType* ret_type = lower_expr_type(ctx, expr);
    MirType* invoke_type = lower_symbol_closure_invoke_type(ctx, callee_symbol);
    int total_args;

    if (!callee_symbol || !call->callee) {
        return MIR_VALUE_NONE;
    }

    closure_handle = lower_expr(ctx, call->callee);
    fn_slot = mir_build_get_field_ptr(&ctx->builder, closure_handle, 0);
    fn_ptr = mir_build_load(&ctx->builder, fn_slot, invoke_type);

    total_args = call->arg_count + callee_symbol->closure_capture_count;
    if (total_args > 0) {
        args = (MirValueId*)mir_arena_alloc(ctx->module->arena,
                                            total_args * sizeof(MirValueId));
    }

    for (int i = 0; i < callee_symbol->closure_capture_count; i++) {
        DataType capture_type = callee_symbol->closure_capture_types
            ? callee_symbol->closure_capture_types[i]
            : TYPE_I64;
        MirType* capture_ptr_type = lower_capture_param_type(ctx, capture_type);
        MirValueId capture_slot = mir_build_get_field_ptr(&ctx->builder, closure_handle, i + 1);
        args[i] = mir_build_load(&ctx->builder, capture_slot, capture_ptr_type);
    }

    for (int i = 0; i < call->arg_count; i++) {
        args[callee_symbol->closure_capture_count + i] = lower_expr(ctx, call->arguments[i]);
    }

    return mir_build_call_indirect(&ctx->builder, fn_ptr, args, total_args, ret_type);
}

/* Same-signedness integer widening is an implicit language conversion.
 * Canonical MIR has to carry it. Narrowing and signedness changes are
 * left unchanged so the direct backend still rejects them. */
static MirValueId widen_integer_arg(MirLowerCtx* ctx, MirValueId value,
                                    DataType from, DataType to) {
    int from_rank;
    int to_rank;
    if (value == MIR_VALUE_NONE || from == to)
        return value;
    if (type_conversion_kind(from, to) != TYPE_CONV_IMPLICIT)
        return value;
    from_rank = type_int_rank(from);
    to_rank = type_int_rank(to);
    if (from_rank < 0 || to_rank <= from_rank)
        return value;
    if (type_is_unsigned(from))
        return mir_build_zext(&ctx->builder, value, lower_type(ctx, to));
    if (type_is_signed(from) || from == TYPE_CHAR)
        return mir_build_sext(&ctx->builder, value, lower_type(ctx, to));
    return value;
}

static MirValueId lower_call(MirLowerCtx* ctx, Expr* expr) {
    CallExpr* call = &expr->as.call;
    Symbol* direct_symbol = NULL;

    if (call->callee &&
        call->callee->type == EXPR_VARIABLE &&
        call->callee->as.variable.name &&
        strcmp(call->callee->as.variable.name, "drop") == 0) {
        if (call->arg_count == 1 && call->arguments[0] &&
            call->arguments[0]->type == EXPR_VARIABLE &&
            call->arguments[0]->as.variable.name) {
            const char* name = call->arguments[0]->as.variable.name;
            MirType* vt = NULL;
            MirValueId aid = var_map_get(ctx, name, &vt);
            if (aid != MIR_VALUE_NONE) {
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
                return lower_expr(ctx, call->arguments[0]);
            }
        }
        return mir_build_const_null(&ctx->builder,
                                    mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    }

    if (call->callee &&
        call->callee->type == EXPR_LAMBDA &&
        call->callee->as.lambda.capture_count > 0) {
        LambdaExpr* lam = &call->callee->as.lambda;
        int total_args = lam->capture_count + call->arg_count;
        MirValueId* args = NULL;
        MirType* ret_type = lower_expr_type(ctx, expr);
        const char* lambda_name;

        lower_lambda(ctx, call->callee);
        lambda_name = lambda_symbol_name(ctx, lam);

        if (total_args > 0) {
            args = (MirValueId*)mir_arena_alloc(ctx->module->arena,
                    total_args * sizeof(MirValueId));
        }

        for (int i = 0; i < lam->capture_count; i++) {
            DataType capture_type = lam->captured_types
                ? lam->captured_types[i]
                : TYPE_I64;
            args[i] = lower_captured_addr(ctx, lam->captured_vars[i], capture_type);
        }
        for (int i = 0; i < call->arg_count; i++) {
            args[lam->capture_count + i] = lower_expr(ctx, call->arguments[i]);
        }

        return mir_build_call(&ctx->builder, lambda_name, args, total_args, ret_type);
    }

    MirValueId* args = NULL;
    Symbol* direct_lookup = (call->name && ctx->symtable)
        ? lookup_symbol(ctx->symtable, call->name) : NULL;
    int total_mir_args = call->arg_count;
    if (direct_lookup && direct_lookup->kind == SYMBOL_FUNCTION &&
        direct_lookup->param_types && direct_lookup->param_count > 0) {
        int n = call->arg_count < direct_lookup->param_count
            ? call->arg_count : direct_lookup->param_count;
        for (int i = 0; i < n; i++) {
            if (direct_lookup->param_types[i] == TYPE_SLICE) total_mir_args++;
        }
    }
    if (total_mir_args > 0) {
        args = (MirValueId*)mir_arena_alloc(ctx->module->arena,
                total_mir_args * sizeof(MirValueId));
        int out_i = 0;
        for (int i = 0; i < call->arg_count; i++) {
            Expr* arg = call->arguments[i];
            DataType expected_dt = (direct_lookup &&
                                    direct_lookup->kind == SYMBOL_FUNCTION &&
                                    direct_lookup->param_types &&
                                    i < direct_lookup->param_count)
                ? direct_lookup->param_types[i] : TYPE_ERROR;
            OwnershipMode pown = (direct_lookup &&
                                  direct_lookup->kind == SYMBOL_FUNCTION &&
                                  direct_lookup->param_ownerships &&
                                  i < direct_lookup->param_count)
                ? direct_lookup->param_ownerships[i] : OWNERSHIP_OWNED;
            if (expected_dt == TYPE_SLICE) {
                MirValueId slen = MIR_VALUE_NONE;
                MirValueId sptr;
                if (expr_is_slice_range(arg)) {
                    sptr = lower_slice_expr(ctx, arg, &slen);
                } else {
                    sptr = lower_expr(ctx, arg);
                    if (arg && arg->type == EXPR_VARIABLE && arg->as.variable.name) {
                        MirValueId slot = var_map_get_slice_len(ctx, arg->as.variable.name);
                        if (slot != MIR_VALUE_NONE) {
                            slen = mir_build_load(&ctx->builder, slot,
                                                  mir_type_i64(ctx->module));
                        }
                    }
                }
                if (slen == MIR_VALUE_NONE) {
                    slen = mir_build_const_int(&ctx->builder, 0,
                                               mir_type_i64(ctx->module));
                }
                args[out_i++] = sptr;
                args[out_i++] = slen;
            } else if (pown != OWNERSHIP_OWNED && arg &&
                       arg->type == EXPR_UNARY &&
                       arg->as.unary.operator == TOKEN_BITAND &&
                       arg->as.unary.operand &&
                       mir_lower_type_is_arc_class(ctx, arg->as.unary.operand->data_type,
                                                   arg->as.unary.operand->class_name)) {
                /* Borrowed managed parameter receives the object pointer
                 * wrapped in MIR_BORROW / MIR_BORROW_MUT (no retain, no
                 * stack-alloca indirection). */
                MirValueId obj = lower_expr(ctx, arg->as.unary.operand);
                args[out_i++] = arg->as.unary.is_mut
                    ? mir_build_borrow_mut(&ctx->builder, obj)
                    : mir_build_borrow(&ctx->builder, obj);
            } else {
                MirValueId av = lower_expr(ctx, arg);
                if (direct_lookup && direct_lookup->kind == SYMBOL_FUNCTION &&
                    pown == OWNERSHIP_OWNED && arg &&
                    mir_lower_type_is_arc_class(ctx, arg->data_type, arg->class_name) &&
                    !mir_lower_expr_transfers_fresh_arc(arg)) {
                    mir_build_arc_retain(&ctx->builder, av);
                }
                if (direct_lookup && direct_lookup->kind == SYMBOL_FUNCTION &&
                    direct_lookup->param_types && i < direct_lookup->param_count && arg) {
                    av = widen_integer_arg(ctx, av, arg->data_type,
                                           direct_lookup->param_types[i]);
                }
                args[out_i++] = av;
            }
        }
    }

    MirType* ret_type = lower_expr_type(ctx, expr);
    if (call->name && ctx->symtable) {
        direct_symbol = lookup_symbol(ctx->symtable, call->name);
        if (direct_symbol && direct_symbol->kind == SYMBOL_FUNCTION) {
            return mir_build_call(&ctx->builder, call->name, args, total_mir_args, ret_type);
        }
    }

    if (call->callee &&
        call->callee->type == EXPR_VARIABLE &&
        call->callee->as.variable.name &&
        ctx->symtable) {
        Symbol* callee_symbol = lookup_symbol(ctx->symtable, call->callee->as.variable.name);
        if (callee_symbol && callee_symbol->is_closure_value) {
            return lower_closure_value_call(ctx, expr, callee_symbol);
        }
    }

    if (!call->callee) {
        return MIR_VALUE_NONE;
    }

    MirValueId callee = lower_expr(ctx, call->callee);
    return mir_build_call_indirect(&ctx->builder, callee, args, call->arg_count, ret_type);
}

static const char* lower_object_class_name(Expr* object) {
    if (!object) return NULL;
    if (object->class_name) return object->class_name;

    switch (object->type) {
        case EXPR_THIS:
            return object->as.this_expr.class_name;
        case EXPR_NEW:
            return object->as.new_expr.class_name;
        default:
            return NULL;
    }
}

static int lower_field_index(MirLowerCtx* ctx, Expr* object, const char* member_name) {
    const char* class_name = lower_object_class_name(object);
    ClassSymbol* class_sym;
    FieldSymbol* field;

    if (!ctx->symtable || !class_name || !member_name) {
        return 0;
    }

    class_sym = lookup_class(ctx->symtable, class_name);
    if (!class_sym) {
        return 0;
    }

    field = find_field(class_sym, member_name);
    if (!field || field->offset < 0) {
        return 0;
    }

    return field->offset / 8;
}

static MirValueId lower_field_ptr(MirLowerCtx* ctx, Expr* object, const char* member_name) {
    MirValueId obj = lower_expr(ctx, object);
    int field_index = lower_field_index(ctx, object, member_name);
    return mir_build_get_field_ptr(&ctx->builder, obj, field_index);
}

static MirValueId lower_member_access(MirLowerCtx* ctx, Expr* expr) {
    MemberAccessExpr* ma = &expr->as.member;

    if (ma->is_method_call) {
        MirValueId obj = lower_expr(ctx, ma->object);
        /* Method call — use virtual dispatch for class instances */
        MirValueId* args = NULL;
        int total_args = ma->arg_count + 1; /* self + args */
        args = (MirValueId*)mir_arena_alloc(ctx->module->arena,
                total_args * sizeof(MirValueId));
        args[0] = obj;
        for (int i = 0; i < ma->arg_count; i++) {
            args[i + 1] = lower_expr(ctx, ma->arguments[i]);
        }

        /* Generate a mangled name: ClassName_methodName */
        char mangled[256];
        const char* resolved_class = lower_object_class_name(ma->object);
        const char* class_name = resolved_class ? resolved_class : "Object";
        snprintf(mangled, sizeof(mangled), "%s_%s", class_name, ma->member_name);

        MirType* ret_type = lower_type(ctx, expr->data_type);
        return mir_build_call(&ctx->builder, mangled, args, total_args, ret_type);
    } else {
        /* Field access in expression position yields the field value. */
        MirValueId field_ptr = lower_field_ptr(ctx, ma->object, ma->member_name);
        MirType* field_type = lower_type(ctx, expr->data_type);
        return mir_build_load(&ctx->builder, field_ptr, field_type);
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

static bool heap_array_scalar_elem_type(DataType dt) {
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
        if (var_map_get_array_elem_dt(ctx, expr->as.variable.name, out_dt)) {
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
        return expr_heap_array_elem_type(ctx, expr->as.index.array, out_dt);
    }
    return false;
}

static MirType* heap_array_data_ptr_type(MirLowerCtx* ctx, Expr* arr_expr,
                                         DataType fallback_dt) {
    DataType elem_dt = fallback_dt;
    if (expr_heap_array_elem_type(ctx, arr_expr, &elem_dt) &&
        heap_array_scalar_elem_type(elem_dt)) {
        return mir_type_ptr(ctx->module, lower_type(ctx, elem_dt));
    }
    if (heap_array_scalar_elem_type(fallback_dt)) {
        return mir_type_ptr(ctx->module, lower_type(ctx, fallback_dt));
    }
    return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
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

static MirValueId coerce_array_elem_value(MirLowerCtx* ctx, MirValueId val,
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

static bool expr_is_slice_range(Expr* expr) {
    return expr && expr->type == EXPR_INDEX && expr->as.index.index &&
           expr->as.index.index->type == EXPR_BINARY &&
           (expr->as.index.index->as.binary.operator == TOKEN_RANGE ||
            expr->as.index.index->as.binary.operator == TOKEN_RANGE_INCLUSIVE);
}

static MirValueId lower_slice_expr(MirLowerCtx* ctx, Expr* expr,
                                   MirValueId* out_len) {
    IndexExpr* idx = &expr->as.index;
    MirValueId base = lower_expr(ctx, idx->array);
    MirValueId start = lower_expr(ctx, idx->index->as.binary.left);
    MirValueId end = lower_expr(ctx, idx->index->as.binary.right);
    int32_t inclusive = (idx->index->as.binary.operator == TOKEN_RANGE_INCLUSIVE) ? 1 : 0;
    MirValueId slen = MIR_VALUE_NONE;
    MirType* ptr_ty = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
    MirType* i64_ty = mir_type_i64(ctx->module);

    if (idx->array->data_type == TYPE_STATIC_ARRAY &&
        idx->array->type == EXPR_VARIABLE &&
        idx->array->as.variable.name && ctx->symtable) {
        Symbol* sym = lookup_symbol(ctx->symtable, idx->array->as.variable.name);
        if (sym && sym->array_type_info && sym->array_type_info->static_size >= 0) {
            MirValueId plen = mir_build_const_int(&ctx->builder,
                                                  sym->array_type_info->static_size,
                                                  i64_ty);
            slen = emit_slice_range_check_fn(ctx, "casprix_native_slice_subrange_check",
                                             i64_ty, plen, start, end, inclusive);
        }
    } else if (idx->array->data_type == TYPE_SLICE &&
               idx->array->type == EXPR_VARIABLE &&
               idx->array->as.variable.name) {
        MirValueId plen_slot = var_map_get_slice_len(ctx, idx->array->as.variable.name);
        if (plen_slot != MIR_VALUE_NONE) {
            MirValueId plen = mir_build_load(&ctx->builder, plen_slot, i64_ty);
            slen = emit_slice_range_check_fn(ctx, "casprix_native_slice_subrange_check",
                                             i64_ty, plen, start, end, inclusive);
        }
    } else if (index_uses_length_slot(idx->array->data_type)) {
        slen = emit_slice_range_check_fn(ctx, "casprix_native_slice_range_check",
                                         ptr_ty, base, start, end, inclusive);
        MirType* data_ptr_ty = heap_array_data_ptr_type(ctx, idx->array, TYPE_INT);
        base = mir_build_get_field_ptr_typed(&ctx->builder, base, 2, data_ptr_ty);
    }
    if (out_len) *out_len = slen;
    return mir_build_get_elem_ptr(&ctx->builder, base, start);
}

static MirValueId lower_index(MirLowerCtx* ctx, Expr* expr) {
    IndexExpr* idx = &expr->as.index;
    if (expr_is_slice_range(expr)) {
        /* MIR represents slices as a pointer to their first element. The
         * source array owns the backing storage for the expression lifetime. */
        return lower_slice_expr(ctx, expr, NULL);
    }
    MirValueId base = lower_expr(ctx, idx->array);
    MirValueId index = lower_expr(ctx, idx->index);
    MirType* elem_type = lower_type(ctx, expr->data_type);
    if (idx->array->data_type == TYPE_SLICE &&
        idx->array->type == EXPR_VARIABLE &&
        idx->array->as.variable.name) {
        MirValueId slen_slot = var_map_get_slice_len(ctx, idx->array->as.variable.name);
        if (slen_slot != MIR_VALUE_NONE) {
            MirValueId slen = mir_build_load(&ctx->builder, slen_slot, mir_type_i64(ctx->module));
            emit_slice_bounds_check(ctx, index, slen);
        }
    } else if (index_uses_length_slot(idx->array->data_type)) {
        emit_array_bounds_check(ctx, base, index);
        MirType* data_ptr_ty = heap_array_data_ptr_type(ctx, idx->array, expr->data_type);
        base = mir_build_get_field_ptr_typed(&ctx->builder, base, 2, data_ptr_ty);
    }
    MirValueId elem_ptr = mir_build_get_elem_ptr(&ctx->builder, base, index);
    return mir_build_load(&ctx->builder, elem_ptr, elem_type);
}

static MirValueId lower_array_literal(MirLowerCtx* ctx, Expr* expr) {
    ArrayLiteralExpr* array = &expr->as.array_literal;
    int count = array->element_count;
    int managed_count = 0;
    MirType* int_type = mir_type_i64(ctx->module);
    if (count < 0 || count > (INT_MAX / 8) - 2) {
        fprintf(stderr, "error: array literal size overflow (%d elements)\n", count);
        ctx->error_count++;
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
        fprintf(stderr, "error: mixed managed and primitive array literals are not supported\n");
        ctx->error_count++;
        return mir_build_const_null(&ctx->builder,
                                    mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    }
    DataType elem_dt = array->element_type;
    bool is_managed = managed_count > 0;
    int32_t elem_size = is_managed ? 8 : heap_array_elem_size(elem_dt);
    MirType* elem_mir_ty = (!is_managed && heap_array_scalar_elem_type(elem_dt))
        ? lower_type(ctx, elem_dt)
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
        MirValueId val = lower_expr(ctx, elem);
        if (elem && mir_lower_type_is_arc_class(ctx, elem->data_type, elem->class_name) &&
            !mir_lower_expr_transfers_fresh_arc(elem)) {
            mir_build_arc_retain(&ctx->builder, val);
        } else if (!is_managed && heap_array_scalar_elem_type(elem_dt)) {
            val = coerce_array_elem_value(ctx, val, elem_mir_ty);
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

static MirValueId lower_new(MirLowerCtx* ctx, Expr* expr) {
    NewExpr* ne = &expr->as.new_expr;

    /* Use the real instance size from the class layout (8-byte object header
     * + 8 bytes per field, per add_class/add_field_to_class). Falling back to
     * a fixed 64 bytes silently corrupted memory for classes with 8+ fields;
     * keep 64 only as a floor when the class symbol is unavailable. */
    int obj_size = 64;
    if (ctx->symtable) {
        ClassSymbol* cs = lookup_class(ctx->symtable, ne->class_name);
        if (cs && cs->instance_size > 0) {
            obj_size = cs->instance_size < 16 ? 16 : cs->instance_size;
        }
    }

    /* Collect byte offsets of ARC-owned instance fields for destructor/scanner. */
    int managed_offsets[64];
    int managed_count = 0;
    if (ctx->symtable) {
        ClassSymbol* cs = lookup_class(ctx->symtable, ne->class_name);
        if (cs) {
            for (int fi = 0; fi < cs->field_count && managed_count < 64; fi++) {
                FieldSymbol* f = &cs->fields[fi];
                if (f->is_static || f->offset < 0) continue;
                if (mir_lower_type_is_arc_class(ctx, f->type, f->class_name)) {
                    managed_offsets[managed_count++] = f->offset;
                }
            }
        }
    }

    MirValueId obj = mir_build_obj_alloc_ex(&ctx->builder, ne->class_name, obj_size,
                                            managed_offsets, managed_count);
    const char* ctor_method_name = find_constructor_method_name(ctx, ne->class_name);

    /* Call constructor if args present */
    if (ctor_method_name) {
        MirValueId* args = (MirValueId*)mir_arena_alloc(ctx->module->arena,
                            (ne->arg_count + 1) * sizeof(MirValueId));
        args[0] = obj;
        for (int i = 0; i < ne->arg_count; i++) {
            args[i + 1] = lower_expr(ctx, ne->arguments[i]);
        }
        char ctor_name[256];
        if (constructor_count(ctx, ne->class_name) > 1) {
            int ctor_index = ne->ctor_index >= 0 ? ne->ctor_index : 0;
            snprintf(ctor_name, sizeof(ctor_name), "%s_%s__ctor%d",
                     ne->class_name, ctor_method_name, ctor_index);
        } else {
            snprintf(ctor_name, sizeof(ctor_name), "%s_%s", ne->class_name, ctor_method_name);
        }
        mir_build_call(&ctx->builder, ctor_name, args, ne->arg_count + 1,
                       mir_type_void(ctx->module));
    }

    return obj;
}

static MirValueId lower_lambda(MirLowerCtx* ctx, Expr* expr) {
    LambdaExpr* lam = &expr->as.lambda;
    const char* lambda_name = lambda_symbol_name(ctx, lam);

    /* B3 scope: by-reference mutable captures are implemented in the default
     * AST backend only. The MIR closure lowering still snapshots captures by
     * value (and has a separate pre-existing gap for captured globals), so a
     * mutable capture here would silently lose the write or crash. Fail the
     * MIR lowering cleanly instead; `--execute` / `--mir` / `--native` report
     * this rather than miscompiling. Tracked for a follow-up MIR pass. */
    if (lam->has_mutable_capture) {
        fprintf(stderr,
            "error: closures with mutable captures are not supported by the "
            "MIR backend yet (use the default backend)\n");
        ctx->error_count++;
        return mir_build_const_null(&ctx->builder,
                                    mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    }

    /* Create MIR function for the lambda body */
    MirType* ret_type = lower_type(ctx, lam->return_type);
    int total_params = lam->param_count + lam->capture_count;

    MirParam* params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                        total_params * sizeof(MirParam));

    int p = 0;
    for (int i = 0; i < lam->capture_count; i++) {
        params[p].name = lam->captured_vars ? lam->captured_vars[i] : "__capture";
        params[p].type = lower_capture_param_type(ctx,
                                    lam->captured_types ? lam->captured_types[i] : TYPE_I64);
        params[p].value_id = MIR_VALUE_NONE;
        p++;
    }
    for (int i = 0; i < lam->param_count; i++) {
        params[p].name = lam->parameters[i].name;
        params[p].type = lower_type(ctx, lam->parameters[i].type);
        params[p].value_id = MIR_VALUE_NONE;
        p++;
    }

    MirFunction* existing = mir_module_find_function(ctx->module, lambda_name);
    MirFunction* lambda_func = existing ? existing : mir_module_add_function(ctx->module, lambda_name,
                                                        ret_type, params, total_params);
    if (existing) {
        if (lam->capture_count > 0) {
            return build_lambda_closure_handle(ctx, lam, lambda_name);
        }
        return mir_build_const_func(&ctx->builder, lambda_name,
                                    lower_expr_type(ctx, expr));
    }

    /* Lower the lambda body in a separate context */
    MirBuilder saved_builder = ctx->builder;
    int saved_var_count = ctx->var_map_count;
    int saved_loop_depth = ctx->loop_depth;

    MirBlock* entry = mir_function_add_block(lambda_func, "entry");
    mir_builder_init(&ctx->builder, ctx->module, lambda_func);
    mir_builder_set_block(&ctx->builder, entry);

    /* Bind params to var_map */
    for (int i = 0; i < lambda_func->param_count; i++) {
        if (i < lam->capture_count) {
            DataType capture_type = lam->captured_types ? lam->captured_types[i] : TYPE_I64;
            MirType* capture_value_type = lower_type(ctx, capture_type);
            var_map_set(ctx, lambda_func->params[i].name, lambda_func->params[i].value_id, capture_value_type);
        } else {
            MirValueId param_alloca = allocate_var_storage(ctx, lambda_func->params[i].name, lambda_func->params[i].type);
            mir_build_store(&ctx->builder, param_alloca, lambda_func->params[i].value_id);
            var_map_set(ctx, lambda_func->params[i].name, param_alloca, lambda_func->params[i].type);
        }
    }

    /* Lower body */
    if (lam->is_expression && lam->expr_body) {
        MirValueId result = lower_expr(ctx, lam->expr_body);
        mir_build_ret(&ctx->builder, result);
    } else if (lam->block_body) {
        lower_stmt(ctx, lam->block_body);
    }

    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        if (ret_type->kind == MIR_TYPE_VOID) {
            mir_build_ret_void(&ctx->builder);
        } else {
            MirValueId zero = mir_build_const_int(&ctx->builder, 0, ret_type);
            mir_build_ret(&ctx->builder, zero);
        }
    }

    /* Restore context */
    ctx->builder = saved_builder;
    ctx->var_map_count = saved_var_count;
    ctx->loop_depth = saved_loop_depth;

    if (lam->capture_count > 0) {
        return build_lambda_closure_handle(ctx, lam, lambda_name);
    }

    return mir_build_const_func(&ctx->builder, lambda_name,
                                lower_expr_type(ctx, expr));
}

static MirValueId lower_expr(MirLowerCtx* ctx, Expr* expr) {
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
        case EXPR_LAMBDA:        return lower_lambda(ctx, expr);
        case EXPR_ARRAY_LITERAL: return lower_array_literal(ctx, expr);
        case EXPR_THIS: {
            MirType* this_type = NULL;
            MirValueId this_alloca = var_map_get(ctx, "this", &this_type);
            if (this_alloca == MIR_VALUE_NONE) {
                return MIR_VALUE_NONE;
            }
            return mir_build_load(&ctx->builder, this_alloca,
                                  this_type ? this_type : mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
        }
        case EXPR_STATIC_ACCESS: {
            StaticAccessExpr* sa = &expr->as.static_access;
            if (sa->is_method_call) {
                MirValueId* args = NULL;
                if (sa->arg_count > 0) {
                    args = (MirValueId*)mir_arena_alloc(ctx->module->arena,
                            sa->arg_count * sizeof(MirValueId));
                    for (int i = 0; i < sa->arg_count; i++) {
                        args[i] = lower_expr(ctx, sa->arguments[i]);
                    }
                }
                char mangled[256];
                snprintf(mangled, sizeof(mangled), "%s_%s", sa->class_name, sa->member_name);
                return mir_build_call(&ctx->builder, mangled, args, sa->arg_count,
                                     lower_type(ctx, expr->data_type));
            }
            return mir_build_const_int(&ctx->builder, 0, mir_type_i64(ctx->module));
        }
        case EXPR_AWAIT: {
            MirValueId future = lower_expr(ctx, expr->as.await_expr.expression);
            MirBlock* resume_bb = mir_function_add_block(ctx->builder.func, "await.resume");
            MirValueId result = mir_build_suspend(&ctx->builder, resume_bb, future);
            mir_builder_set_block(&ctx->builder, resume_bb);
            return result;
        }
        case EXPR_SUPER:
        case EXPR_GENERIC_INST:
        default:
            return mir_build_const_int(&ctx->builder, 0, mir_type_i64(ctx->module));
    }
}

/* ================================================================
 * Statement lowering
 * ================================================================ */

static void lower_stmt(MirLowerCtx* ctx, Stmt* stmt);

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
        heap_array_scalar_elem_type(init_array_elem_dt)) {
        var_type = mir_type_ptr(ctx->module, lower_type(ctx, init_array_elem_dt));
    }

    if (ctx->lowering_toplevel) {
        MirValueId global_ptr = lower_global_addr(ctx, decl->name, var_type, decl->is_const);
        if (decl->initializer) {
            MirValueId init_val = lower_expr(ctx, decl->initializer);
            mir_build_store(&ctx->builder, global_ptr, init_val);
        }
        return;
    }

    MirValueId alloca_id = allocate_var_storage(ctx, decl->name, var_type);
    var_map_set(ctx, decl->name, alloca_id, var_type);
    if (has_init_array_elem_dt) {
        var_map_set_array_elem_dt(ctx, alloca_id, init_array_elem_dt);
    }

    MirValueId slice_len_slot = MIR_VALUE_NONE;
    if (decl->type == TYPE_SLICE) {
        slice_len_slot = allocate_var_storage(ctx, "slice.len", mir_type_i64(ctx->module));
        var_map_set_slice_len(ctx, alloca_id, slice_len_slot);
    }

    {
        bool arc = mir_lower_type_is_arc_class(ctx, decl->type, decl->class_name);
        if (arc) {
            for (int i = 0; i < ctx->var_map_count; i++) {
                if (ctx->var_map[i].alloca_id == alloca_id)
                    ctx->var_map[i].arc_owned = true;
            }
            mir_lower_arc_owned_push(ctx, alloca_id);
        }

        if (decl->initializer) {
            MirValueId slen_val = MIR_VALUE_NONE;
            MirValueId init_val = (decl->type == TYPE_SLICE && expr_is_slice_range(decl->initializer))
                ? lower_slice_expr(ctx, decl->initializer, &slen_val)
                : lower_expr(ctx, decl->initializer);
            if (arc) {
                bool fresh = mir_lower_expr_transfers_fresh_arc(decl->initializer);
                if (!fresh) mir_build_arc_retain(&ctx->builder, init_val);
                mir_build_store(&ctx->builder, alloca_id, init_val);
            } else {
                mir_build_store(&ctx->builder, alloca_id, init_val);
            }
            if (slice_len_slot != MIR_VALUE_NONE) {
                if (slen_val == MIR_VALUE_NONE &&
                    decl->initializer->type == EXPR_VARIABLE &&
                    decl->initializer->as.variable.name) {
                    MirValueId src_len = var_map_get_slice_len(ctx,
                                                               decl->initializer->as.variable.name);
                    if (src_len != MIR_VALUE_NONE) {
                        slen_val = mir_build_load(&ctx->builder, src_len,
                                                  mir_type_i64(ctx->module));
                    }
                }
                if (slen_val != MIR_VALUE_NONE) {
                    mir_build_store(&ctx->builder, slice_len_slot, slen_val);
                }
            }
        } else if (arc) {
            /* Conditional init: start as null so path-agnostic releases are safe. */
            MirValueId cleared = mir_build_const_null(&ctx->builder,
                mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
            mir_build_store(&ctx->builder, alloca_id, cleared);
        }
    }
}

static void lower_assignment(MirLowerCtx* ctx, Stmt* stmt) {
    AssignmentStmt* assign = &stmt->as.assignment;

    if (assign->target->type == EXPR_VARIABLE) {
        MirType* var_type = NULL;
        MirValueId alloca_id = var_map_get(ctx, assign->target->as.variable.name, &var_type);
        MirValueId slen_slot = var_map_get_slice_len(ctx, assign->target->as.variable.name);
        MirValueId slen_val = MIR_VALUE_NONE;
        MirValueId value = (slen_slot != MIR_VALUE_NONE && expr_is_slice_range(assign->value))
            ? lower_slice_expr(ctx, assign->value, &slen_val)
            : lower_expr(ctx, assign->value);
        if (alloca_id != MIR_VALUE_NONE) {
            bool arc = false;
            for (int i = 0; i < ctx->var_map_count; i++) {
                if (ctx->var_map[i].alloca_id == alloca_id && ctx->var_map[i].arc_owned) {
                    arc = true;
                    break;
                }
            }
            if (arc) {
                mir_lower_store_arc_owned(ctx, alloca_id, value,
                                          mir_lower_expr_transfers_fresh_arc(assign->value));
                /* Reinitialization after move restores destruction obligation. */
                mir_lower_arc_owned_mark_unmoved(ctx, alloca_id);
            } else {
                mir_build_store(&ctx->builder, alloca_id, value);
            }
            if (slen_slot != MIR_VALUE_NONE) {
                if (slen_val == MIR_VALUE_NONE &&
                    assign->value && assign->value->type == EXPR_VARIABLE &&
                    assign->value->as.variable.name) {
                    MirValueId src_len = var_map_get_slice_len(ctx,
                                                               assign->value->as.variable.name);
                    if (src_len != MIR_VALUE_NONE) {
                        slen_val = mir_build_load(&ctx->builder, src_len,
                                                  mir_type_i64(ctx->module));
                    }
                }
                if (slen_val != MIR_VALUE_NONE) {
                    mir_build_store(&ctx->builder, slen_slot, slen_val);
                }
            }
            DataType rhs_elem_dt = TYPE_VOID;
            if (assign->value &&
                expr_heap_array_elem_type(ctx, assign->value, &rhs_elem_dt)) {
                var_map_set_array_elem_dt(ctx, alloca_id, rhs_elem_dt);
            }
        } else if (ctx->symtable) {
            Symbol* symbol = lookup_symbol(ctx->symtable, assign->target->as.variable.name);
            if (symbol_is_global_variable(symbol)) {
                MirType* global_type = lower_symbol_storage_type(ctx, symbol);
                MirValueId global_ptr = lower_global_addr(ctx,
                                                          assign->target->as.variable.name,
                                                          global_type,
                                                          symbol->is_const);
                mir_build_store(&ctx->builder, global_ptr, value);
            }
        }
    } else if (assign->target->type == EXPR_MEMBER_ACCESS) {
        /* Field assignment: obj.field = value.
         * Class-typed fields use ARC store semantics when the field type is
         * a managed class; otherwise this is a plain store. */
        MirValueId field_ptr = lower_field_ptr(ctx,
                                               assign->target->as.member.object,
                                               assign->target->as.member.member_name);
        MirValueId value = lower_expr(ctx, assign->value);
        DataType field_dt = assign->target->data_type;
        const char* field_class = assign->target->class_name;
        if (mir_lower_type_is_arc_class(ctx, field_dt, field_class)) {
            mir_lower_store_arc_owned(ctx, field_ptr, value,
                                      mir_lower_expr_transfers_fresh_arc(assign->value));
        } else {
            mir_build_store(&ctx->builder, field_ptr, value);
        }
    } else if (assign->target->type == EXPR_INDEX) {
        /* Array element assignment: arr[i] = value */
        Expr* arr_expr = assign->target->as.index.array;
        MirValueId base = lower_expr(ctx, arr_expr);
        MirValueId idx = lower_expr(ctx, assign->target->as.index.index);
        DataType elem_dt = assign->target->data_type;
        const char* elem_class = assign->target->class_name;
        if (assign->target->as.index.array->data_type == TYPE_SLICE &&
            assign->target->as.index.array->type == EXPR_VARIABLE &&
            assign->target->as.index.array->as.variable.name) {
            MirValueId slen_slot = var_map_get_slice_len(ctx,
                assign->target->as.index.array->as.variable.name);
            if (slen_slot != MIR_VALUE_NONE) {
                MirValueId slen = mir_build_load(&ctx->builder, slen_slot,
                                                 mir_type_i64(ctx->module));
                emit_slice_bounds_check(ctx, idx, slen);
            }
        } else if (index_uses_length_slot(arr_expr->data_type)) {
            emit_array_bounds_check(ctx, base, idx);
            MirType* data_ptr_ty = heap_array_data_ptr_type(ctx, arr_expr, elem_dt);
            base = mir_build_get_field_ptr_typed(&ctx->builder, base, 2, data_ptr_ty);
        }
        MirValueId elem_ptr = mir_build_get_elem_ptr(&ctx->builder, base, idx);
        MirValueId value = lower_expr(ctx, assign->value);
        if (mir_lower_type_is_arc_class(ctx, elem_dt, elem_class)) {
            mir_lower_store_arc_owned(ctx, elem_ptr, value,
                                      mir_lower_expr_transfers_fresh_arc(assign->value));
        } else {
            DataType resolved_dt = elem_dt;
            if (index_uses_length_slot(arr_expr->data_type) &&
                expr_heap_array_elem_type(ctx, arr_expr, &resolved_dt) &&
                heap_array_scalar_elem_type(resolved_dt)) {
                value = coerce_array_elem_value(ctx, value, lower_type(ctx, resolved_dt));
            }
            mir_build_store(&ctx->builder, elem_ptr, value);
        }
    }
}

static void lower_if(MirLowerCtx* ctx, Stmt* stmt) {
    IfStmt* if_s = &stmt->as.if_stmt;

    MirBlock* then_bb = mir_function_add_block(ctx->builder.func, "if.then");
    MirBlock* else_bb = if_s->else_branch
                        ? mir_function_add_block(ctx->builder.func, "if.else")
                        : NULL;
    MirBlock* merge_bb = mir_function_add_block(ctx->builder.func, "if.merge");

    MirValueId cond = lower_expr(ctx, if_s->condition);
    mir_build_condbr(&ctx->builder, cond, then_bb, else_bb ? else_bb : merge_bb);

    /* Then branch */
    mir_builder_set_block(&ctx->builder, then_bb);
    lower_stmt(ctx, if_s->then_branch);
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_build_br(&ctx->builder, merge_bb);
    }

    /* Else branch */
    if (else_bb) {
        mir_builder_set_block(&ctx->builder, else_bb);
        lower_stmt(ctx, if_s->else_branch);
        if (!mir_block_is_terminated(ctx->builder.current_block)) {
            mir_build_br(&ctx->builder, merge_bb);
        }
    }

    mir_builder_set_block(&ctx->builder, merge_bb);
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
    ctx->loop_depth++;

    mir_build_br(&ctx->builder, cond_bb);

    /* Condition */
    mir_builder_set_block(&ctx->builder, cond_bb);
    MirValueId cond = lower_expr(ctx, w->condition);
    mir_build_condbr(&ctx->builder, cond, body_bb, exit_bb);

    /* Body */
    mir_builder_set_block(&ctx->builder, body_bb);
    lower_stmt(ctx, w->body);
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
        MirType* var_type = lower_type(ctx, f->var_type);
        MirValueId alloca_id = mir_build_alloca(&ctx->builder, var_type);
        var_map_set(ctx, f->variable, alloca_id, var_type);
        if (f->initializer) {
            MirValueId init = lower_expr(ctx, f->initializer);
            mir_build_store(&ctx->builder, alloca_id, init);
        }
    }

    MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "for.cond");
    MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "for.body");
    MirBlock* incr_bb = mir_function_add_block(ctx->builder.func, "for.incr");
    MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "for.exit");

    ctx->loop_stack[ctx->loop_depth].break_bb = exit_bb;
    ctx->loop_stack[ctx->loop_depth].continue_bb = incr_bb;
    ctx->loop_depth++;

    mir_build_br(&ctx->builder, cond_bb);

    /* Condition */
    mir_builder_set_block(&ctx->builder, cond_bb);
    if (f->condition) {
        MirValueId cond = lower_expr(ctx, f->condition);
        mir_build_condbr(&ctx->builder, cond, body_bb, exit_bb);
    } else {
        mir_build_br(&ctx->builder, body_bb); /* infinite loop */
    }

    /* Body */
    mir_builder_set_block(&ctx->builder, body_bb);
    lower_stmt(ctx, f->body);
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_build_br(&ctx->builder, incr_bb);
    }

    /* Increment */
    mir_builder_set_block(&ctx->builder, incr_bb);
    if (f->increment) {
        lower_stmt(ctx, f->increment);
    }
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_build_br(&ctx->builder, cond_bb);
    }

    ctx->loop_depth--;
    mir_builder_set_block(&ctx->builder, exit_bb);
}

static void lower_for_in(MirLowerCtx* ctx, Stmt* stmt) {
    ForInStmt* f = &stmt->as.for_in_stmt;
    if (!f->iterable) return;

    bool is_range = f->iterable->type == EXPR_BINARY &&
        (f->iterable->as.binary.operator == TOKEN_RANGE ||
         f->iterable->as.binary.operator == TOKEN_RANGE_INCLUSIVE);

    if (!is_range) {
        MirType* int_type = mir_type_i64(ctx->module);
        MirValueId array = lower_expr(ctx, f->iterable);
        MirValueId zero = mir_build_const_int(&ctx->builder, 0, int_type);
        MirValueId one = mir_build_const_int(&ctx->builder, 1, int_type);
        MirValueId length_ptr = mir_build_get_elem_ptr(&ctx->builder, array, zero);
        MirValueId length = mir_build_load(&ctx->builder, length_ptr, int_type);
        MirValueId idx_ptr = mir_build_alloca(&ctx->builder, int_type);
        MirValueId var_ptr = mir_build_alloca(&ctx->builder, int_type);
        mir_build_store(&ctx->builder, idx_ptr, zero);
        var_map_set(ctx, f->var_name, var_ptr, int_type);

        MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "foreach.cond");
        MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "foreach.body");
        MirBlock* incr_bb = mir_function_add_block(ctx->builder.func, "foreach.incr");
        MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "foreach.exit");
        ctx->loop_stack[ctx->loop_depth].break_bb = exit_bb;
        ctx->loop_stack[ctx->loop_depth].continue_bb = incr_bb;
        ctx->loop_depth++;
        mir_build_br(&ctx->builder, cond_bb);

        mir_builder_set_block(&ctx->builder, cond_bb);
        MirValueId idx = mir_build_load(&ctx->builder, idx_ptr, int_type);
        mir_build_condbr(&ctx->builder,
                         mir_build_cmp_lt(&ctx->builder, idx, length),
                         body_bb, exit_bb);

        mir_builder_set_block(&ctx->builder, body_bb);
        MirValueId data_idx = mir_build_add(&ctx->builder, idx, one);
        MirValueId elem_ptr = mir_build_get_elem_ptr(&ctx->builder, array, data_idx);
        mir_build_store(&ctx->builder, var_ptr,
                        mir_build_load(&ctx->builder, elem_ptr, int_type));
        lower_stmt(ctx, f->body);
        if (!mir_block_is_terminated(ctx->builder.current_block))
            mir_build_br(&ctx->builder, incr_bb);

        mir_builder_set_block(&ctx->builder, incr_bb);
        idx = mir_build_load(&ctx->builder, idx_ptr, int_type);
        mir_build_store(&ctx->builder, idx_ptr,
                        mir_build_add(&ctx->builder, idx, one));
        mir_build_br(&ctx->builder, cond_bb);

        ctx->loop_depth--;
        mir_builder_set_block(&ctx->builder, exit_bb);
        return;
    }

    BinaryExpr* range = &f->iterable->as.binary;
    MirType* int_type = mir_type_i64(ctx->module);
    MirValueId var_ptr = mir_build_alloca(&ctx->builder, int_type);
    MirValueId end_ptr = mir_build_alloca(&ctx->builder, int_type);
    var_map_set(ctx, f->var_name, var_ptr, int_type);
    mir_build_store(&ctx->builder, var_ptr, lower_expr(ctx, range->left));
    mir_build_store(&ctx->builder, end_ptr, lower_expr(ctx, range->right));

    MirBlock* cond_bb = mir_function_add_block(ctx->builder.func, "range.cond");
    MirBlock* body_bb = mir_function_add_block(ctx->builder.func, "range.body");
    MirBlock* incr_bb = mir_function_add_block(ctx->builder.func, "range.incr");
    MirBlock* exit_bb = mir_function_add_block(ctx->builder.func, "range.exit");

    ctx->loop_stack[ctx->loop_depth].break_bb = exit_bb;
    ctx->loop_stack[ctx->loop_depth].continue_bb = incr_bb;
    ctx->loop_depth++;
    mir_build_br(&ctx->builder, cond_bb);

    mir_builder_set_block(&ctx->builder, cond_bb);
    MirValueId current = mir_build_load(&ctx->builder, var_ptr, int_type);
    MirValueId end = mir_build_load(&ctx->builder, end_ptr, int_type);
    MirValueId cond = range->operator == TOKEN_RANGE_INCLUSIVE
        ? mir_build_cmp_le(&ctx->builder, current, end)
        : mir_build_cmp_lt(&ctx->builder, current, end);
    mir_build_condbr(&ctx->builder, cond, body_bb, exit_bb);

    mir_builder_set_block(&ctx->builder, body_bb);
    lower_stmt(ctx, f->body);
    if (!mir_block_is_terminated(ctx->builder.current_block))
        mir_build_br(&ctx->builder, incr_bb);

    mir_builder_set_block(&ctx->builder, incr_bb);
    current = mir_build_load(&ctx->builder, var_ptr, int_type);
    MirValueId one = mir_build_const_int(&ctx->builder, 1, int_type);
    mir_build_store(&ctx->builder, var_ptr,
                    mir_build_add(&ctx->builder, current, one));
    mir_build_br(&ctx->builder, cond_bb);

    ctx->loop_depth--;
    mir_builder_set_block(&ctx->builder, exit_bb);
}

static void lower_match(MirLowerCtx* ctx, Stmt* stmt) {
    MatchStmt* m = &stmt->as.match_stmt;
    MirValueId subject = lower_expr(ctx, m->subject);
    MirBlock* merge_bb = mir_function_add_block(ctx->builder.func, "match.merge");

    /* Lower each arm as a conditional chain */
    MirBlock* next_test = NULL;
    for (int i = 0; i < m->arm_count; i++) {
        MatchArm* arm = &m->arms[i];
        MirBlock* arm_bb = mir_function_add_block(ctx->builder.func, "match.arm");

        if (arm->pattern == NULL) {
            /* Wildcard — always taken */
            mir_build_br(&ctx->builder, arm_bb);
        } else {
            next_test = (i + 1 < m->arm_count)
                        ? mir_function_add_block(ctx->builder.func, "match.test")
                        : merge_bb;
            if (arm->pattern->type == EXPR_BINARY &&
                (arm->pattern->as.binary.operator == TOKEN_RANGE ||
                 arm->pattern->as.binary.operator == TOKEN_RANGE_INCLUSIVE)) {
                BinaryExpr* range = &arm->pattern->as.binary;
                MirValueId lower = lower_expr(ctx, range->left);
                MirValueId above_lower = mir_build_cmp_ge(&ctx->builder, subject, lower);
                MirBlock* upper_test = mir_function_add_block(
                    ctx->builder.func, "match.range.upper");
                mir_build_condbr(&ctx->builder, above_lower, upper_test, next_test);
                mir_builder_set_block(&ctx->builder, upper_test);
                MirValueId upper = lower_expr(ctx, range->right);
                MirValueId below_upper = range->operator == TOKEN_RANGE_INCLUSIVE
                    ? mir_build_cmp_le(&ctx->builder, subject, upper)
                    : mir_build_cmp_lt(&ctx->builder, subject, upper);
                mir_build_condbr(&ctx->builder, below_upper, arm_bb, next_test);
            } else {
                MirValueId pat_val = lower_expr(ctx, arm->pattern);
                MirValueId cond = mir_build_cmp_eq(&ctx->builder, subject, pat_val);
                mir_build_condbr(&ctx->builder, cond, arm_bb, next_test);
            }
        }

        mir_builder_set_block(&ctx->builder, arm_bb);
        if (arm->body) lower_stmt(ctx, arm->body);
        if (!mir_block_is_terminated(ctx->builder.current_block)) {
            mir_build_br(&ctx->builder, merge_bb);
        }

        if (next_test && next_test != merge_bb) {
            mir_builder_set_block(&ctx->builder, next_test);
        }
    }

    mir_builder_set_block(&ctx->builder, merge_bb);
}

static void lower_return(MirLowerCtx* ctx, Stmt* stmt) {
    ReturnStmt* ret = &stmt->as.return_stmt;
    MirValueId val = MIR_VALUE_NONE;

    if (ret->value) {
        val = lower_expr(ctx, ret->value);
        /* Returning an owned local: clear its slot so subsequent releases
         * do not destroy the transferred object (works for any path). */
        if (ret->value->type == EXPR_VARIABLE) {
            MirType* vt = NULL;
            MirValueId aid = var_map_get(ctx, ret->value->as.variable.name, &vt);
            if (aid != MIR_VALUE_NONE) {
                for (int i = 0; i < ctx->var_map_count; i++) {
                    if (ctx->var_map[i].alloca_id == aid &&
                        ctx->var_map[i].arc_owned) {
                        MirValueId cleared = mir_build_const_null(&ctx->builder,
                            mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
                        mir_build_store(&ctx->builder, aid, cleared);
                        break;
                    }
                }
            }
        }
    }

    mir_lower_emit_arc_releases_from(ctx, 0, MIR_VALUE_NONE);

    if (ret->value) {
        mir_build_ret(&ctx->builder, val);
    } else {
        mir_build_ret_void(&ctx->builder);
    }
}

static void lower_print(MirLowerCtx* ctx, Stmt* stmt) {
    PrintStmt* p = &stmt->as.print;
    MirValueId val = lower_expr(ctx, p->expression);
    MirValueId args[1] = { val };
    const char* print_fn = "nuwan_print_str";
    if (p->expression->data_type == TYPE_INT || p->expression->data_type == TYPE_I8 ||
        p->expression->data_type == TYPE_I16 || p->expression->data_type == TYPE_I32 ||
        p->expression->data_type == TYPE_I64) {
        print_fn = "nuwan_print_int";
    } else if (p->expression->data_type == TYPE_U8 ||
               p->expression->data_type == TYPE_U16 ||
               p->expression->data_type == TYPE_U32 ||
               p->expression->data_type == TYPE_U64) {
        print_fn = "nuwan_print_uint";
    } else if (p->expression->data_type == TYPE_FLOAT || p->expression->data_type == TYPE_F32 || p->expression->data_type == TYPE_F64) {
        print_fn = "nuwan_print_float";
    } else if (p->expression->data_type == TYPE_BOOL) {
        print_fn = "nuwan_print_bool";
    }
    mir_build_call(&ctx->builder, print_fn, args, 1, mir_type_void(ctx->module));
}

static void lower_block(MirLowerCtx* ctx, Stmt* stmt) {
    BlockStmt* block = &stmt->as.block;
    int saved_depth = ctx->arc_scope_depth;
    int saved_var_count = ctx->var_map_count;
    ctx->arc_scope_depth++;

    for (int i = 0; i < block->stmt_count; i++) {
        lower_stmt(ctx, block->statements[i]);
        /* Stop if block was terminated (return/break/continue) */
        if (mir_block_is_terminated(ctx->builder.current_block)) break;
    }

    /* Scope exit: release ARC locals declared in this block. */
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_lower_emit_arc_releases_from(ctx, saved_depth + 1, MIR_VALUE_NONE);
    }
    mir_lower_arc_scope_pop_to(ctx, saved_depth);
    ctx->var_map_count = saved_var_count;
}

static void lower_stmt(MirLowerCtx* ctx, Stmt* stmt) {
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
            lower_return(ctx, stmt);
            break;
        case STMT_BREAK:
            if (ctx->loop_depth > 0) {
                mir_build_br(&ctx->builder, ctx->loop_stack[ctx->loop_depth - 1].break_bb);
            }
            break;
        case STMT_CONTINUE:
            if (ctx->loop_depth > 0) {
                mir_build_br(&ctx->builder, ctx->loop_stack[ctx->loop_depth - 1].continue_bb);
            }
            break;
        case STMT_PRINT:
            lower_print(ctx, stmt);
            break;
        case STMT_EXPR:
            lower_expr(ctx, stmt->as.expr_stmt.expression);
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

    MirType* ret_type = lower_type(ctx, f->return_type);

    int mir_param_count = 0;
    for (int i = 0; i < f->param_count; i++) {
        mir_param_count += (f->parameters[i].type == TYPE_SLICE) ? 2 : 1;
    }

    MirParam* params = NULL;
    if (mir_param_count > 0) {
        params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                  mir_param_count * sizeof(MirParam));
        int mp = 0;
        for (int i = 0; i < f->param_count; i++) {
            if (f->parameters[i].type == TYPE_SLICE) {
                DataType et = TYPE_INT;
                if (f->parameters[i].type_info &&
                    f->parameters[i].type_info->element_type) {
                    et = f->parameters[i].type_info->element_type->base;
                }
                MirType* elem_mir = heap_array_scalar_elem_type(et)
                    ? lower_type(ctx, et) : mir_type_i8(ctx->module);
                char len_name[160];
                snprintf(len_name, sizeof(len_name), "%s__len",
                         f->parameters[i].name ? f->parameters[i].name : "slice");
                params[mp].name = f->parameters[i].name;
                params[mp].type = mir_type_ptr(ctx->module, elem_mir);
                params[mp].value_id = MIR_VALUE_NONE;
                mp++;
                params[mp].name = mir_arena_strdup(ctx->module->arena, len_name);
                params[mp].type = mir_type_i64(ctx->module);
                params[mp].value_id = MIR_VALUE_NONE;
                mp++;
            } else {
                params[mp].name = f->parameters[i].name;
                params[mp].type = lower_type(ctx, f->parameters[i].type);
                params[mp].value_id = MIR_VALUE_NONE;
                mp++;
            }
        }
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

    /* Bind parameters to alloca slots */
    {
        int mp = 0;
        for (int i = 0; i < f->param_count; i++) {
            MirValueId param_alloca = allocate_var_storage(ctx, mir_func->params[mp].name, mir_func->params[mp].type);
            mir_build_store(&ctx->builder, param_alloca, mir_func->params[mp].value_id);
            var_map_set(ctx, mir_func->params[mp].name, param_alloca, mir_func->params[mp].type);

            if (f->parameters[i].type == TYPE_SLICE) {
                DataType et = TYPE_INT;
                if (f->parameters[i].type_info &&
                    f->parameters[i].type_info->element_type) {
                    et = f->parameters[i].type_info->element_type->base;
                }
                MirValueId len_alloca = allocate_var_storage(ctx, mir_func->params[mp + 1].name,
                                                             mir_type_i64(ctx->module));
                mir_build_store(&ctx->builder, len_alloca, mir_func->params[mp + 1].value_id);
                var_map_set_slice_len(ctx, param_alloca, len_alloca);
                var_map_set_array_elem_dt(ctx, param_alloca, et);
                mp += 2;
                continue;
            }

            /* Match native: only OWNED class/string params are dropped by the callee. */
            if (f->parameters[i].ownership == OWNERSHIP_OWNED &&
                mir_lower_type_is_arc_class(ctx, f->parameters[i].type, f->parameters[i].class_name)) {
                for (int vi = 0; vi < ctx->var_map_count; vi++) {
                    if (ctx->var_map[vi].alloca_id == param_alloca)
                        ctx->var_map[vi].arc_owned = true;
                }
                mir_lower_arc_owned_push(ctx, param_alloca);
            }
            mp++;
        }
    }

    /* Lower body */
    if (f->body) {
        lower_stmt(ctx, f->body);
    }

    /* Ensure function is terminated */
    if (!mir_block_is_terminated(ctx->builder.current_block)) {
        mir_lower_emit_arc_releases_from(ctx, 0, MIR_VALUE_NONE);
        if (ret_type->kind == MIR_TYPE_VOID) {
            mir_build_ret_void(&ctx->builder);
        } else {
            /* Return zero as default — semantic analysis should catch this */
            MirValueId zero = mir_build_const_int(&ctx->builder, 0, ret_type);
            mir_build_ret(&ctx->builder, zero);
        }
    }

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

        /* Build param list: self + method params */
        int total_params = m->param_count + 1;
        MirParam* params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                            total_params * sizeof(MirParam));
        params[0].name = "this";
        params[0].type = mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
        params[0].value_id = MIR_VALUE_NONE;
        for (int j = 0; j < m->param_count; j++) {
            params[j + 1].name = m->parameters[j].name;
            params[j + 1].type = lower_type(ctx, m->parameters[j].type);
            params[j + 1].value_id = MIR_VALUE_NONE;
        }

        MirType* ret_type = lower_type(ctx, m->return_type);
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

        for (int j = 0; j < mir_func->param_count; j++) {
            MirValueId pa = mir_build_alloca(&ctx->builder, mir_func->params[j].type);
            mir_build_store(&ctx->builder, pa, mir_func->params[j].value_id);
            var_map_set(ctx, mir_func->params[j].name, pa, mir_func->params[j].type);
            /* `this` is not owned by the method; OWNED params are. */
            if (j > 0 && (j - 1) < m->param_count &&
                m->parameters[j - 1].ownership == OWNERSHIP_OWNED &&
                mir_lower_type_is_arc_class(ctx, m->parameters[j - 1].type,
                                            m->parameters[j - 1].class_name)) {
                for (int vi = 0; vi < ctx->var_map_count; vi++) {
                    if (ctx->var_map[vi].alloca_id == pa)
                        ctx->var_map[vi].arc_owned = true;
                }
                mir_lower_arc_owned_push(ctx, pa);
            }
        }

        if (m->body) lower_stmt(ctx, m->body);
        if (!mir_block_is_terminated(ctx->builder.current_block)) {
            mir_lower_emit_arc_releases_from(ctx, 0, MIR_VALUE_NONE);
            mir_build_ret_void(&ctx->builder);
        }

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
    MirType* ret_type = lower_type(ctx, ext->return_type);

    MirParam* params = NULL;
    if (ext->param_count > 0) {
        params = (MirParam*)mir_arena_alloc(ctx->module->arena,
                  ext->param_count * sizeof(MirParam));
        for (int i = 0; i < ext->param_count; i++) {
            params[i].name = ext->parameters[i].name;
            params[i].type = lower_type(ctx, ext->parameters[i].type);
            params[i].value_id = MIR_VALUE_NONE;
        }
    }

    MirFunction* func = mir_module_add_function(ctx->module, ext->name,
                                                 ret_type, params, ext->param_count);
    func->is_extern = true;
}

MirModule* mir_lower_program(Stmt** statements, int stmt_count,
                              SymbolTable* symtable, const char* module_name) {
    MirModule* module = mir_module_create(module_name);

    MirLowerCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.module = module;
    ctx.symtable = symtable;
    ctx.var_map = NULL;
    ctx.var_map_count = 0;
    ctx.var_map_capacity = 0;
    ctx.loop_depth = 0;
    ctx.lambda_counter = 0;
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
                        fields[j] = lower_type(&ctx, s->fields[j].type);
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
            default:
                break;
        }
    }

    /* Third pass: lower functions, classes, impls */
    for (int i = 0; i < stmt_count; i++) {
        if (!statements[i]) continue;
        switch (statements[i]->type) {
            case STMT_FUNCTION:
                var_map_reset(&ctx);
                mir_lower_function(&ctx, statements[i]);
                break;
            case STMT_CLASS:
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
        bool has_toplevel = false;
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
            MirFunction* entry_func = mir_module_add_function(
                module, "__casprix_entry", void_type, NULL, 0);

            MirBlock* entry_bb = mir_function_add_block(entry_func, "entry");
            mir_builder_init(&ctx.builder, module, entry_func);
            mir_builder_set_block(&ctx.builder, entry_bb);
            ctx.lowering_toplevel = true;

            for (int i = 0; i < stmt_count; i++) {
                if (!statements[i]) continue;
                switch (statements[i]->type) {
                    case STMT_FUNCTION: case STMT_CLASS: case STMT_IMPL:
                    case STMT_EXTERN: case STMT_STRUCT: case STMT_ENUM:
                    case STMT_UNION: case STMT_TRAIT: case STMT_INCLUDE:
                        break;   /* already handled */
                    default:
                        lower_stmt(&ctx, statements[i]);
                        break;
                }
            }

            /* Ensure the entry function is terminated */
            if (!mir_block_is_terminated(ctx.builder.current_block)) {
                mir_lower_emit_arc_releases_from(&ctx, 0, MIR_VALUE_NONE);
                mir_build_ret_void(&ctx.builder);
            }

            ctx.lowering_toplevel = false;
        }
    }

    free(ctx.var_map);
    free(ctx.arc_owned);

    if (ctx.error_count > 0) {
        mir_module_destroy(module);
        return NULL;   /* pipeline reports "MIR lowering failed" and exits 65 */
    }
    return module;
}
