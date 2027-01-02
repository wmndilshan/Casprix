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

/* Enum values share TYPE_CLASS with objects but can be numbers. */
MirType* mir_lower_named_type(MirLowerCtx* ctx, DataType dt, const char* class_name) {
    MirType* number = dt == TYPE_CLASS ? mir_lower_enum_type(ctx, class_name) : NULL;
    return number ? number : mir_lower_type(ctx, dt);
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

MirType* mir_lower_static_array_type(MirLowerCtx* ctx, const TypeInfo* info) {
    return lower_type_info(ctx, (TypeInfo*)info);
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

MirType* mir_lower_declaration_storage_type(MirLowerCtx* ctx,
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
    return mir_lower_global_addr(ctx, name, *type, symbol->is_const);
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
        MirValueId cleared = mir_type_is_integer(load_ty)
            ? mir_build_const_int(&ctx->builder, 0, load_ty)
            : mir_build_const_null(&ctx->builder,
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

/* Implicit numeric conversion at a typed destination. MIR stores, returns and
 * binary operands need exactly matching types. */
MirValueId mir_lower_coerce(MirLowerCtx* ctx, MirValueId val,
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
    if (mir_type_is_float(target_ty) && (sb > 0 || mir_type_is_float(src_ty)))
        return mir_build_cast(&ctx->builder, val, target_ty);
    return val;
}

/* Mixed operands compute and compare at the wider type, a float when either
 * is one. */
void mir_lower_common_type(MirLowerCtx* ctx, MirValueId* lhs, MirValueId* rhs) {
    MirType* a = mir_function_value_type(ctx->builder.func, *lhs);
    MirType* b = mir_function_value_type(ctx->builder.func, *rhs);
    MirType* type;
    if (!a || !b) return;
    if (mir_type_is_float(a) || mir_type_is_float(b))
        type = a->kind != MIR_TYPE_F64 && mir_type_is_float(b) ? b : a;
    else
        type = mir_int_bits(b->kind) > mir_int_bits(a->kind) ? b : a;
    *lhs = mir_lower_coerce(ctx, *lhs, type);
    *rhs = mir_lower_coerce(ctx, *rhs, type);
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
    int mark = mir_lower_temp_mark(ctx);
    if (lhs_held && bin->left->data_type == TYPE_STRING) mir_lower_temp_push(ctx, lhs);
    MirValueId rhs = mir_lower_expr(ctx, bin->right);
    mir_lower_temp_pop_to(ctx, mark);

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

    /* A shift keeps the width of its left operand. */
    if (bin->operator != TOKEN_LSHIFT && bin->operator != TOKEN_RSHIFT)
        mir_lower_common_type(ctx, &lhs, &rhs);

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
        case TOKEN_AS: {
            MirValueId operand = mir_lower_expr(ctx, un->operand);
            MirType* from = mir_function_value_type(ctx->builder.func, operand);
            MirType* to = mir_lower_type(ctx, un->cast_type);
            /* Another signedness of the same width is a truncation of nothing. */
            if (from && from->kind != to->kind && mir_int_bits(from->kind) > 0 &&
                mir_int_bits(from->kind) == mir_int_bits(to->kind))
                return mir_build_trunc(&ctx->builder, operand, to);
            if (mir_type_is_float(from) && mir_type_is_integer(to))
                return mir_build_fptosi(&ctx->builder, operand, to);
            return mir_lower_coerce(ctx, operand, to);
        }
        case TOKEN_BITNOT: {
            MirValueId operand = mir_lower_expr(ctx, un->operand);
            return mir_build_not(&ctx->builder, operand);
        }
        case TOKEN_BITAND: {
            /* A borrowed object is its address and a borrowed enum its number,
             * not the address of the variable. */
            const Expr* target = un->operand;
            const bool is_number = target && target->data_type == TYPE_CLASS &&
                mir_lower_enum_type(ctx, target->class_name);
            const bool is_object = target && mir_lower_type_is_arc_class(
                ctx, target->data_type, target->class_name);
            if (is_number) return mir_lower_expr(ctx, un->operand);
            /* Prefer place-based borrows for locals so MIR_BORROW/_MUT
             * retain storage identity through mem2reg (address-taken
             * allocas are non-promotable). Loading first then borrowing
             * the rvalue loses place identity (Phase 0 DEF-009). */
            if (un->operand && un->operand->type == EXPR_VARIABLE && !is_object &&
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
            mir_lower_finish_call(ctx, &args);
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

MirValueId mir_lower_class_field(MirLowerCtx* ctx, MirValueId object, const FieldSymbol* field,
                                 MirType* ptr_type) {
    return mir_build_get_field_ptr_typed(&ctx->builder, object, field->offset / 8, ptr_type);
}

/* `this` was checked by the caller, and a new object exists. */
static bool never_empty(const Expr* expr) {
    return expr->type == EXPR_THIS || expr->type == EXPR_NEW;
}

void mir_lower_require_object(MirLowerCtx* ctx, const Expr* expr, MirValueId object) {
    if (never_empty(expr)) return;
    (void)mir_build_checked(&ctx->builder,
        mir_build_get_field_ptr_typed(&ctx->builder, object, 0,
            mir_type_ptr(ctx->module, mir_type_i64(ctx->module))));
}

/* Address of `member_name` inside the already lowered `object_value`. */
MirValueId mir_lower_field_ptr(MirLowerCtx* ctx, const Expr* object, MirValueId object_value,
                               const char* member_name, MirType* ptr_type) {
    const char* class_name = lower_object_class_name(object);
    ClassSymbol* cls = ctx->symtable && class_name
        ? lookup_class(ctx->symtable, class_name) : NULL;
    FieldSymbol* field = cls && member_name ? find_field(cls, member_name) : NULL;
    if (!field || field->offset < 0) {
        mir_lower_error(ctx, "cannot locate field '%s' of '%s'",
                        member_name ? member_name : "?", class_name ? class_name : "?");
        return object_value;
    }
    const MirValueId place = mir_lower_class_field(ctx, object_value, field, ptr_type);
    return never_empty(object) ? place : mir_build_checked(&ctx->builder, place);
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
            mir_build_method_addr(&ctx->builder, self,
                                  method->vtable_index + mir_lower_reserved_slots(ctx),
                                  mir_type_func(ctx->module, result, params, args.count)),
            args.args, args.count, result);
    } else {
        value = mir_build_call(&ctx->builder,
            method_symbol(ctx, owner ? owner->name : class_name, name),
            args.args, args.count, result);
    }
    mir_lower_finish_call(ctx, &args);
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
        int mark = mir_lower_temp_mark(ctx);
        if (!class_name) class_name = "Object";
        self = mir_lower_expr(ctx, ma->object);
        mir_lower_require_object(ctx, ma->object, self);
        held = mir_lower_hold(ctx, ma->object, self);
        if (held) mir_lower_temp_push(ctx, self);
        result = lower_method_call(ctx, expr, self, cls, class_name, ma->member_name,
                                   ma->arguments, ma->arg_count, dispatch);
        mir_lower_temp_pop_to(ctx, mark);
        if (held) mir_build_arc_release(&ctx->builder, self);
        return result;
    } else {
        /* Field access in expression position yields the field value. */
        MirValueId object = mir_lower_expr(ctx, ma->object);
        MirValueId field_ptr = mir_lower_field_ptr(ctx, ma->object, object, ma->member_name, NULL);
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
    int reserved;
    if (!cls || cls->instance_size <= 0) return NULL;
    type = mir_module_class(ctx->module, name, &is_new);
    if (!type || !is_new) return type;

    type->size = cls->instance_size < 16 ? 16 : cls->instance_size;
    type->managed_offsets = class_managed_offsets(ctx, name, &type->managed_count);
    if (cls->is_variant || (!cls->parent && !has_subclass(ctx, cls))) return type;
    reserved = mir_lower_reserved_slots(ctx);
    type->method_count = reserved + class_vtable_size(cls);
    type->methods = (const char**)mir_arena_alloc(ctx->module->arena,
        (size_t)(type->method_count + 1) * sizeof(const char*));
    if (reserved) type->methods[0] = mir_lower_class_number_method(ctx, cls);
    for (int slot = reserved; slot < type->method_count; slot++) {
        ClassSymbol* owner = NULL;
        MethodSymbol* method = class_vtable_method(cls, slot - reserved, &owner);
        type->methods[slot] = method && !method->is_abstract
            ? method_symbol(ctx, owner->name, method->name) : NULL;
    }
    return type;
}

/* Fields start as zero. Those with an initializer get it before the constructor
 * runs, base classes first. */
static void lower_field_defaults(MirLowerCtx* ctx, const ClassSymbol* cls, MirValueId obj) {
    MirCallSig sig = method_signature(NULL);
    MirCallArgs args;
    int mark;
    if (!cls) return;
    lower_field_defaults(ctx, cls->parent, obj);
    if (!class_own_method(cls, FIELD_DEFAULTS_METHOD)) return;
    mark = mir_lower_temp_mark(ctx);
    mir_lower_temp_push(ctx, obj);
    mir_lower_call_args(ctx, NULL, 0, &sig, 1, &args);
    args.args[0] = obj;
    mir_build_call(&ctx->builder, method_symbol(ctx, cls->name, FIELD_DEFAULTS_METHOD),
                   args.args, args.count, mir_type_void(ctx->module));
    mir_lower_finish_call(ctx, &args);
    mir_lower_temp_pop_to(ctx, mark);
}

static bool managed_value(MirLowerCtx* ctx, const Expr* expr) {
    return mir_lower_type_is_arc_class(ctx, expr->data_type, expr->class_name);
}

/* A fixed array is written into a temporary first: code that runs for one of
 * its elements must not see half of the new value, or free the target. */
static MirValueId lower_array_temporary(MirLowerCtx* ctx, const TypeInfo* info, Expr* value) {
    MirType* type = mir_lower_static_array_type(ctx, info);
    MirValueId slot = mir_lower_static_array_slot(ctx, type);
    if (type->kind == MIR_TYPE_ARRAY) mir_lower_static_array_store(ctx, slot, type, value);
    return slot;
}

static const MirClass* known_class_type(MirLowerCtx* ctx, const char* name) {
    const MirClass* type = class_type(ctx, name);
    if (!type) mir_lower_error(ctx, "class '%s' has no known layout", name);
    return type;
}

static MirValueId no_object(MirLowerCtx* ctx) {
    return mir_build_const_null(&ctx->builder, mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
}

/* Name { field: value, ... } or Enum.Variant(value, ...). The values are evaluated in the order they are
 * written, before the object exists; then fields that are not named get their
 * initializers, as with `new`. */
static MirValueId lower_struct_literal(MirLowerCtx* ctx, Expr* expr) {
    const NewExpr* literal = &expr->as.new_expr;
    ClassSymbol* cls = lookup_class(ctx->symtable, literal->class_name);
    int count = literal->arg_count;
    MirValueId* values = (MirValueId*)mir_arena_alloc(ctx->module->arena,
                                                      (size_t)(count + 1) * sizeof(MirValueId));
    bool* owned = (bool*)mir_arena_alloc(ctx->module->arena, (size_t)(count + 1) * sizeof(bool));
    int mark = mir_lower_temp_mark(ctx);
    const MirClass* type;
    MirValueId obj;

    for (int i = 0; i < count; i++) {
        Expr* value = literal->arguments[i];
        FieldSymbol* field = find_field(cls, literal->field_names[i]);
        owned[i] = false;
        if (field->type == TYPE_STATIC_ARRAY) {
            values[i] = lower_array_temporary(ctx, field->type_info, value);
            continue;
        }
        values[i] = mir_lower_expr(ctx, value);
        if (!managed_value(ctx, value)) {
            values[i] = mir_lower_coerce(ctx, values[i],
                mir_lower_named_type(ctx, field->type, field->class_name));
            continue;
        }
        /* A later value, or an initializer, may replace what this one was read from. */
        owned[i] = true;
        if (!mir_lower_expr_transfers_fresh_arc(ctx, value))
            mir_build_arc_retain(&ctx->builder, values[i]);
        mir_lower_temp_push(ctx, values[i]);
    }
    if (cls->is_variant) {
        obj = mir_lower_variant_word(ctx, cls, values);
        if (obj != MIR_VALUE_NONE) {
            mir_lower_temp_pop_to(ctx, mark); /* a reference belongs to the value now */
            return obj;
        }
    }
    type = known_class_type(ctx, literal->class_name);
    if (!type) return no_object(ctx);
    obj = mir_build_new(&ctx->builder, type);
    lower_field_defaults(ctx, cls, obj);
    mir_lower_temp_pop_to(ctx, mark);
    if (cls->is_variant)
        mir_build_store(&ctx->builder,
            mir_lower_class_field(ctx, obj, find_field(cls, ENUM_TAG_FIELD), NULL),
            mir_lower_variant_code(ctx, cls));
    for (int i = 0; i < count; i++) {
        FieldSymbol* field = find_field(cls, literal->field_names[i]);
        if (field->type == TYPE_STATIC_ARRAY) {
            MirType* array = mir_lower_static_array_type(ctx, field->type_info);
            MirValueId place = mir_lower_class_field(ctx, obj, field,
                                                     mir_type_ptr(ctx->module, array));
            if (array->kind == MIR_TYPE_ARRAY)
                mir_lower_static_array_copy(ctx, place, values[i], array);
            continue;
        }
        MirValueId place = mir_lower_class_field(ctx, obj, field, NULL);
        if (mir_lower_type_is_arc_class(ctx, field->type, field->class_name))
            mir_lower_store_arc_owned(ctx, place, values[i], owned[i]);
        else
            mir_build_store(&ctx->builder, place, values[i]);
    }
    return obj;
}

static MirValueId lower_new(MirLowerCtx* ctx, Expr* expr) {
    NewExpr* ne = &expr->as.new_expr;

    const MirClass* type;
    MirValueId obj;
    if (ne->field_names) return lower_struct_literal(ctx, expr);
    type = known_class_type(ctx, ne->class_name);
    if (!type) return no_object(ctx);
    obj = mir_build_new(&ctx->builder, type);
    lower_field_defaults(ctx, lookup_class(ctx->symtable, ne->class_name), obj);
    const char* ctor_method_name = find_constructor_method_name(ctx, ne->class_name);

    /* Call constructor if args present */
    if (ctor_method_name) {
        MirCallSig sig = method_signature(find_constructor(ctx, ne));
        MirCallArgs args;
        int mark = mir_lower_temp_mark(ctx);
        mir_lower_temp_push(ctx, obj); /* lent to the constructor */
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
        mir_lower_finish_call(ctx, &args);
        mir_lower_temp_pop_to(ctx, mark);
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
        case EXPR_INDEX:         return mir_lower_index(ctx, expr);
        case EXPR_NEW:           return lower_new(ctx, expr);
        case EXPR_LAMBDA:        return mir_lower_lambda(ctx, expr);
        case EXPR_ARRAY_LITERAL: return mir_lower_array_literal(ctx, expr);
        case EXPR_MATCH:         return mir_lower_match_value(ctx, expr);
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
                mir_lower_finish_call(ctx, &args);
                return value;
            }
            MirType* type;
            MirValueId slot = mir_lower_static_field_slot(ctx, expr, &type);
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

static void lower_declaration(MirLowerCtx* ctx, Stmt* stmt) {
    DeclarationStmt* decl = &stmt->as.declaration;
    Symbol* symbol = NULL;
    MirType* var_type;

    if (ctx->symtable) {
        symbol = lookup_symbol(ctx->symtable, decl->name);
    }

    var_type = mir_lower_declaration_storage_type(ctx, decl, symbol);

    DataType init_array_elem_dt = TYPE_VOID;
    bool has_init_array_elem_dt = decl->initializer &&
        mir_lower_expr_heap_array_elem_type(ctx, decl->initializer, &init_array_elem_dt);
    if (decl->type == TYPE_SLICE && has_init_array_elem_dt) {
        const TypeInfo* element = decl->type_info ? decl->type_info->element_type : NULL;
        MirType* elem_ptr = mir_lower_elem_ptr_type(ctx, init_array_elem_dt,
                                                    element ? element->type_name : NULL);
        if (elem_ptr) var_type = elem_ptr;
    }

    if (ctx->lowering_toplevel && ctx->arc_scope_depth == 0) {
        MirValueId global_ptr = mir_lower_global_addr(ctx, decl->name, var_type, decl->is_const);
        if (decl->type == TYPE_SLICE) {
            mir_lower_error(ctx, "module-level slice variable '%s' is not supported", decl->name);
            return;
        }
        if (decl->initializer) {
            MirValueId init_val = mir_lower_expr(ctx, decl->initializer);
            if (mir_lower_type_is_arc_class(ctx, decl->type, decl->class_name)) {
                mir_lower_store_arc_owned(ctx, global_ptr, init_val,
                    mir_lower_expr_transfers_fresh_arc(ctx, decl->initializer));
                mir_lower_own_global(ctx, decl->name);
                return;
            }
            mir_build_store(&ctx->builder, global_ptr,
                            mir_lower_coerce(ctx, init_val, var_type));
        }
        return;
    }

    MirValueId alloca_id = var_type && var_type->kind == MIR_TYPE_ARRAY
        ? mir_lower_static_array_slot(ctx, var_type) : mir_build_alloca(&ctx->builder, var_type);
    mir_lower_var_set(ctx, decl->name, alloca_id, var_type);
    if (has_init_array_elem_dt) {
        mir_lower_var_set_elem_type(ctx, alloca_id, init_array_elem_dt);
    }

    if (var_type && var_type->kind == MIR_TYPE_ARRAY) {
        if (decl->initializer) {
            mir_lower_static_array_store(ctx, alloca_id, var_type, decl->initializer);
        }
        return;
    }

    if (decl->type == TYPE_SLICE) {
        mir_lower_slice_declaration(ctx, decl, alloca_id);
        return;
    }

    {
        bool arc = mir_lower_type_is_arc_class(ctx, decl->type, decl->class_name);
        if (decl->initializer) {
            MirValueId init_val = mir_lower_expr(ctx, decl->initializer);
            if (arc) {
                bool fresh = mir_lower_expr_transfers_fresh_arc(ctx, decl->initializer);
                if (!fresh) mir_build_arc_retain(&ctx->builder, init_val);
                mir_build_store(&ctx->builder, alloca_id, init_val);
            } else {
                mir_build_store(&ctx->builder, alloca_id,
                                mir_lower_coerce(ctx, init_val, var_type));
            }
        } else if (arc) {
            /* Conditional init: start as null so path-agnostic releases are safe. */
            MirValueId cleared = mir_build_const_null(&ctx->builder,
                mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
            mir_build_store(&ctx->builder, alloca_id, cleared);
        }
        /* Not earlier: until now the slot held nothing that could be released. */
        if (arc) mir_lower_own_slot(ctx, alloca_id);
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

    if (!assign->target) {
        mir_lower_give_match_value(ctx, assign->value);
        return;
    }
    if (assign->target->type == EXPR_VARIABLE) {
        MirType* var_type = NULL;
        MirValueId alloca_id = mir_lower_var_get(ctx, assign->target->as.variable.name, &var_type);
        if (alloca_id != MIR_VALUE_NONE && var_type && var_type->kind == MIR_TYPE_ARRAY) {
            mir_lower_static_array_store(ctx, alloca_id, var_type, assign->value);
            return;
        }
        if (alloca_id != MIR_VALUE_NONE && assign->target->data_type == TYPE_SLICE) {
            mir_lower_slice_assignment(ctx, assign->target->as.variable.name, alloca_id,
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
                                mir_lower_coerce(ctx, value, var_type));
            }
            DataType rhs_elem_dt = TYPE_VOID;
            if (assign->value &&
                mir_lower_expr_heap_array_elem_type(ctx, assign->value, &rhs_elem_dt)) {
                mir_lower_var_set_elem_type(ctx, alloca_id, rhs_elem_dt);
            }
        } else if (ctx->symtable) {
            Symbol* symbol = lookup_symbol(ctx->symtable, assign->target->as.variable.name);
            if (symbol_is_global_variable(symbol)) {
                MirType* global_type = lower_symbol_storage_type(ctx, symbol);
                MirValueId global_ptr = mir_lower_global_addr(ctx,
                                                              assign->target->as.variable.name,
                                                              global_type,
                                                              symbol->is_const);
                if (mir_lower_type_is_arc_class(ctx, symbol->type,
                        symbol->class_info ? symbol->class_info->name : NULL)) {
                    mir_lower_store_arc_owned(ctx, global_ptr, value,
                        mir_lower_expr_transfers_fresh_arc(ctx, assign->value));
                } else {
                    mir_build_store(&ctx->builder, global_ptr,
                                    mir_lower_coerce(ctx, value, global_type));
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
        if (assign->target->data_type == TYPE_STATIC_ARRAY) {
            MirValueId copy = lower_array_temporary(ctx, assign->target->type_info, assign->value);
            MirStaticArray place = mir_lower_static_array(ctx, assign->target);
            mir_lower_static_array_copy(ctx, place.ptr, copy, place.type);
            mir_lower_release_if_fresh(ctx, owner, place.object);
            return;
        }
        MirValueId value = lower_stored_value(ctx, assign->value,
                                              mir_lower_expr_may_call(owner), &value_owned);
        int mark = mir_lower_temp_mark(ctx);
        if (value_owned && managed_value(ctx, assign->value)) mir_lower_temp_push(ctx, value);
        MirValueId object = mir_lower_expr(ctx, owner);
        mir_lower_temp_pop_to(ctx, mark);
        MirValueId field_ptr = mir_lower_field_ptr(ctx, owner, object,
                                                   assign->target->as.member.member_name, NULL);
        DataType field_dt = assign->target->data_type;
        const char* field_class = assign->target->class_name;
        if (mir_lower_type_is_arc_class(ctx, field_dt, field_class)) {
            mir_lower_store_arc_owned(ctx, field_ptr, value, value_owned);
        } else {
            mir_build_store(&ctx->builder, field_ptr,
                            mir_lower_coerce(ctx, value,
                                mir_lower_named_type(ctx, field_dt, field_class)));
        }
        /* An owner that is a temporary dies with the statement. */
        mir_lower_release_if_fresh(ctx, owner, object);
    } else if (assign->target->type == EXPR_INDEX) {
        /* Array element assignment: arr[i] = value */
        Expr* arr_expr = assign->target->as.index.array;
        bool value_owned;
        MirValueId value = lower_stored_value(ctx, assign->value,
                                              mir_lower_expr_may_call(assign->target), &value_owned);
        int mark = mir_lower_temp_mark(ctx);
        if (value_owned && managed_value(ctx, assign->value)) mir_lower_temp_push(ctx, value);
        MirValueId idx = mir_lower_expr(ctx, assign->target->as.index.index);
        DataType elem_dt = assign->target->data_type;
        const char* elem_class = assign->target->class_name;
        MirElement place = mir_lower_element_place(ctx, arr_expr, idx, elem_dt, elem_class);
        MirValueId elem_ptr = place.ptr;
        mir_lower_temp_pop_to(ctx, mark);
        if (mir_lower_type_is_arc_class(ctx, elem_dt, elem_class)) {
            mir_lower_store_arc_owned(ctx, elem_ptr, value, value_owned);
        } else {
            DataType resolved_dt = elem_dt;
            if (mir_lower_index_uses_length_slot(arr_expr->data_type) &&
                mir_lower_expr_heap_array_elem_type(ctx, arr_expr, &resolved_dt) &&
                mir_lower_scalar_elem_type(resolved_dt)) {
                value = mir_lower_coerce(ctx, value, mir_lower_type(ctx, resolved_dt));
            } else {
                value = mir_lower_coerce(ctx, value,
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
        MirValueId slot = mir_lower_static_field_slot(ctx, assign->target, &type);
        if (mir_lower_type_is_arc_class(ctx, assign->target->data_type, assign->target->class_name))
            mir_lower_store_arc_owned(ctx, slot, value,
                                      mir_lower_expr_transfers_fresh_arc(ctx, assign->value));
        else
            mir_build_store(&ctx->builder, slot, mir_lower_coerce(ctx, value, type));
    } else {
        mir_lower_error(ctx, "assignment to this expression is not supported by the MIR backends");
    }
}

void mir_lower_return_value(MirLowerCtx* ctx, Expr* value) {
    MirValueId val = MIR_VALUE_NONE;
    bool managed = false;

    if (value) {
        val = mir_lower_expr(ctx, value);
        /* Managed results leave at +1. An owned local gives up its own
         * reference; anything else that is not already fresh (a field, an
         * element, `this`, a global) must be retained before the scope
         * releases below can drop the last owner. */
        managed = mir_lower_type_is_arc_class(ctx, value->data_type, value->class_name);
        if (managed) {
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

    /* A function without a result has no value here: `=> f()`. */
    mir_lower_leave_function(ctx, val, managed);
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
        param = mir_lower_type(ctx, TYPE_U64);
        val = mir_lower_coerce(ctx, val, param);
    } else if (type_is_integer(dt) || dt == TYPE_CLASS) { /* TYPE_CLASS: an enum value */
        print_fn = "nuwan_print_int";
        val = mir_lower_cast_to_i64(ctx, val);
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
            mir_lower_if(ctx, stmt);
            break;
        case STMT_WHILE:
            mir_lower_while(ctx, stmt);
            break;
        case STMT_FOR:
            mir_lower_for(ctx, stmt);
            break;
        case STMT_FOR_IN:
            mir_lower_for_in(ctx, stmt);
            break;
        case STMT_MATCH:
            mir_lower_match(ctx, stmt);
            break;
        case STMT_RETURN:
            mir_lower_return_value(ctx, stmt->as.return_stmt.value);
            break;
        case STMT_BREAK:
            mir_lower_leave_loop(ctx, false);
            break;
        case STMT_CONTINUE:
            mir_lower_leave_loop(ctx, true);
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
            mir_lower_try(ctx, stmt);
            break;
        case STMT_THROW:
            mir_lower_throw(ctx, stmt);
            break;
        case STMT_INCLUDE:
        case STMT_CLASS:
        case STMT_EXTERN:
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
    MirLoop* saved_loop = ctx->loop;
    MirUnwind saved_unwind = mir_lower_begin_unwind(ctx);
    ctx->loop = NULL;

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
    ctx->loop = saved_loop;
    mir_lower_end_unwind(ctx, saved_unwind);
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
        MirUnwind saved_unwind = mir_lower_begin_unwind(ctx);
        ctx->loop = NULL;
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
        mir_lower_end_unwind(ctx, saved_unwind);
        ctx->arc_owned_count = saved_arc_count;
        ctx->arc_scope_depth = saved_arc_depth;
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
    MirFunction* toplevel = NULL;
    bool has_static_fields = false;

    MirLowerCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.module = module;
    ctx.symtable = symtable;
    ctx.var_map = NULL;
    ctx.var_map_count = 0;
    ctx.var_map_capacity = 0;
    ctx.loop = NULL;
    ctx.lowering_toplevel = false;
    ctx.error_count = 0;

    mir_lower_begin_exceptions(&ctx);

    /* First pass: collect externs */
    for (int i = 0; i < stmt_count; i++) {
        if (!statements[i]) continue;
        switch (statements[i]->type) {
            case STMT_EXTERN:
                lower_extern(&ctx, statements[i]);
                break;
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
                mir_lower_register_global_declaration(&ctx, statements[i]);
                break;
            case STMT_CLASS:
                if (mir_lower_register_static_fields(&ctx, statements[i])) has_static_fields = true;
                break;
            default:
                break;
        }
    }

    /* Third pass: lower functions and classes */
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
                case STMT_EXTERN: case STMT_ENUM:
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
            MirUnwind saved_unwind = mir_lower_begin_unwind(&ctx);
            MirFunction* entry_func = mir_module_add_function(
                module, user_main ? "__casprix_toplevel" : "__casprix_entry",
                void_type, NULL, 0);

            MirBlock* entry_bb = mir_function_add_block(entry_func, "entry");
            mir_builder_init(&ctx.builder, module, entry_func);
            mir_builder_set_block(&ctx.builder, entry_bb);
            ctx.lowering_toplevel = true;

            for (int i = 0; i < stmt_count; i++)
                mir_lower_initialize_static_fields(&ctx, statements[i]);
            for (int i = 0; i < stmt_count; i++) {
                if (!statements[i]) continue;
                switch (statements[i]->type) {
                    case STMT_FUNCTION: case STMT_CLASS: case STMT_IMPL:
                    case STMT_EXTERN: case STMT_ENUM:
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
                if (!user_main) mir_lower_release_globals(&ctx);
                mir_build_ret_void(&ctx.builder);
            }

            ctx.lowering_toplevel = false;
            mir_lower_end_unwind(&ctx, saved_unwind);
            toplevel = entry_func;
        }
    }
    mir_lower_prune_exceptions(&ctx);
    mir_lower_finish_program(&ctx, toplevel, mir_module_find_function(module, "main"));
    mir_lower_free_exceptions(&ctx);

    free(ctx.var_map);
    free(ctx.arc_owned);
    free(ctx.managed_globals);

    if (ctx.error_count > 0) {
        mir_module_destroy(module);
        return NULL;   /* pipeline reports "MIR lowering failed" and exits 65 */
    }
    return module;
}
