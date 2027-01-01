/* Lowering of heap arrays, fixed-size arrays and slices: element addresses,
 * bounds checks, literals, and what keeps a sliced array alive. */
#include "mir_lower_internal.h"

#include <limits.h>
#include <string.h>

/* Heap arrays reserve slot 0 for the backend metadata pointer
 * (CvmObjHeader* / CasprixNativeClassInfo*) and slot 1 for the element
 * count, so source indexes are biased by 2. Static arrays and slices are
 * zero-based. */
bool mir_lower_index_uses_length_slot(DataType dt) {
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

bool mir_lower_expr_heap_array_elem_type(MirLowerCtx* ctx, Expr* expr, DataType* out_dt) {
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
        const TypeInfo* from = expr->as.index.array->type_info;
        if (from && from->base == TYPE_STATIC_ARRAY && from->element_type) {
            *out_dt = from->element_type->base;
            return true;
        }
        if (array_type_element(expr->type_info)) {
            *out_dt = array_type_element(expr->type_info)->base;
            return true;
        }
        return mir_lower_expr_heap_array_elem_type(ctx, expr->as.index.array, out_dt);
    }
    if (array_type_element(expr->type_info)) {
        *out_dt = array_type_element(expr->type_info)->base;
        return true;
    }
    return false;
}

/* The type of a pointer to the elements of an array or slice, or NULL when the
 * element type does not say how far apart they are. */
MirType* mir_lower_elem_ptr_type(MirLowerCtx* ctx, DataType elem_dt, const char* class_name) {
    if (mir_lower_scalar_elem_type(elem_dt))
        return mir_type_ptr(ctx->module, mir_lower_type(ctx, elem_dt));
    if (elem_dt == TYPE_CLASS && mir_lower_enum_type(ctx, class_name))
        return mir_type_ptr(ctx->module, mir_lower_enum_type(ctx, class_name));
    /* Say that managed elements are pointers. The array may come from anywhere,
     * so a backend cannot find the stride by looking for its allocation. */
    if (mir_lower_type_is_arc_class(ctx, elem_dt, NULL))
        return mir_type_ptr(ctx->module, mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
    return NULL;
}

MirType* mir_lower_heap_array_data_ptr_type(MirLowerCtx* ctx, Expr* arr_expr,
                                            DataType fallback_dt, const char* class_name) {
    DataType elem_dt = fallback_dt;
    MirType* type;
    (void)mir_lower_expr_heap_array_elem_type(ctx, arr_expr, &elem_dt);
    type = mir_lower_elem_ptr_type(ctx, elem_dt, class_name);
    if (!type) type = mir_lower_elem_ptr_type(ctx, fallback_dt, class_name);
    return type ? type : mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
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

MirValueId mir_lower_cast_to_i64(MirLowerCtx* ctx, MirValueId val) {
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
    MirValueId s64 = mir_lower_cast_to_i64(ctx, start);
    MirValueId e64 = mir_lower_cast_to_i64(ctx, end);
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
    MirValueId idx64 = mir_lower_cast_to_i64(ctx, index);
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

/* The type of a variable comes from its slot: locals are gone from the symbol
 * table by now. */
MirStaticArray mir_lower_static_array(MirLowerCtx* ctx, Expr* array) {
    MirStaticArray out = { MIR_VALUE_NONE, NULL, MIR_VALUE_NONE, NULL };
    MirType* type = NULL;
    if (array->type == EXPR_VARIABLE) {
        out.ptr = mir_lower_var_get(ctx, array->as.variable.name, &type);
    } else if (array->type == EXPR_MEMBER_ACCESS) {
        type = mir_lower_static_array_type(ctx, array->type_info);
        out.owner = array->as.member.object;
        out.object = mir_lower_expr(ctx, out.owner);
        out.ptr = mir_lower_field_ptr(ctx, out.owner, out.object, array->as.member.member_name,
                                      mir_type_ptr(ctx->module, type));
    }
    if (out.ptr == MIR_VALUE_NONE || !type || type->kind != MIR_TYPE_ARRAY) {
        mir_lower_error(ctx, "a fixed array has to be a local variable or an object field here");
        type = mir_type_array(ctx->module, mir_type_i32(ctx->module), 1);
        out.ptr = mir_build_alloca(&ctx->builder, type);
    }
    out.type = type;
    return out;
}

MirElement mir_lower_element_place(MirLowerCtx* ctx, Expr* array, MirValueId index,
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
    } else if (array->data_type == TYPE_STATIC_ARRAY) {
        const MirInst* last = ctx->builder.current_block->last;
        int64_t known = last && last->result == index && last->opcode == MIR_CONST_INT
            ? last->as.imm_i64 : -1;
        MirStaticArray fixed = mir_lower_static_array(ctx, array);
        base = fixed.ptr;
        place.object = fixed.object;
        place.array = fixed.owner;
        if (known < 0 || known >= fixed.type->as.array.count)
            emit_slice_bounds_check(ctx, index,
                mir_build_const_int(&ctx->builder, fixed.type->as.array.count,
                                    mir_type_i64(ctx->module)));
    } else {
        base = mir_lower_expr(ctx, array);
        if (mir_lower_index_uses_length_slot(array->data_type)) {
            place.object = base;
            place.array = array;
            emit_array_bounds_check(ctx, base, index);
            base = mir_build_get_field_ptr_typed(&ctx->builder, base, 2,
                mir_lower_heap_array_data_ptr_type(ctx, array, elem_dt, class_name));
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
    MirType* data_type = NULL;

    if (idx->array->data_type == TYPE_SLICE) {
        slice = mir_lower_slice_value(ctx, idx->array);
        parent_len = slice.length;
    } else if (idx->array->data_type == TYPE_STATIC_ARRAY) {
        MirStaticArray fixed = mir_lower_static_array(ctx, idx->array);
        slice.data = fixed.ptr;
        slice.object = fixed.object;
        slice.array = fixed.owner;
        data_type = mir_type_ptr(ctx->module, fixed.type->as.array.elem);
        parent_len = mir_build_const_int(&ctx->builder, fixed.type->as.array.count, i64_ty);
    } else {
        slice.data = mir_lower_expr(ctx, idx->array);
        if (mir_lower_index_uses_length_slot(idx->array->data_type)) {
            slice.object = slice.data;
            slice.array = idx->array;
        }
    }

    if (slice.object != MIR_VALUE_NONE && parent_len == MIR_VALUE_NONE) {
        slice.length = emit_slice_range_check_fn(ctx, "casprix_native_slice_range_check",
                                                 ptr_ty, slice.object, start, end, inclusive);
        slice.data = mir_build_get_field_ptr_typed(&ctx->builder, slice.object, 2,
            mir_lower_heap_array_data_ptr_type(ctx, idx->array, TYPE_INT, expr->class_name));
    } else if (parent_len != MIR_VALUE_NONE) {
        slice.length = emit_slice_range_check_fn(ctx, "casprix_native_slice_subrange_check",
                                                 i64_ty, parent_len, start, end, inclusive);
    } else {
        mir_lower_error(ctx, "slice of a sequence with unknown length");
    }
    slice.data = mir_build_get_elem_ptr_typed(&ctx->builder, slice.data, start, data_type);
    return slice;
}

MirValueId mir_lower_index(MirLowerCtx* ctx, Expr* expr) {
    IndexExpr* idx = &expr->as.index;
    if (mir_lower_expr_is_slice_range(expr)) {
        /* Without its length a slice is only a pointer to its first element. */
        return mir_lower_slice_expr(ctx, expr).data;
    }
    /* The index first: a call in it may replace the array being read. */
    MirValueId index = mir_lower_expr(ctx, idx->index);
    MirElement place = mir_lower_element_place(ctx, idx->array, index, expr->data_type,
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

MirValueId mir_lower_array_literal(MirLowerCtx* ctx, Expr* expr) {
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
            ? mir_lower_enum_type(ctx, array->elements[0]->class_name)
            : mir_type_i8(ctx->module);
    MirType* data_ptr_ty = mir_type_ptr(ctx->module, elem_mir_ty);
    /* Offset 0: runtime metadata pointer.
     * Offset 8 (field 1): int64 element count.
     * Offset 16 (field 2): packed element storage (stride = elem_size).
     * Length-driven native_array / CVM scanning removes the 64-offset cap. */
    MirValueId storage = mir_build_array_alloc(&ctx->builder, count, elem_size,
                                               is_managed);
    int mark = mir_lower_temp_mark(ctx);
    mir_lower_temp_push(ctx, storage);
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
            val = mir_lower_coerce(ctx, val, elem_mir_ty);
        }
        mir_build_store(&ctx->builder, ptr, val);
    }
    mir_lower_temp_pop_to(ctx, mark);
    return storage;
}

/* One slot per call, in the entry block: an array declared in a loop is the
 * same storage every time, and the direct backend has frames of fixed size. */
MirValueId mir_lower_static_array_slot(MirLowerCtx* ctx, MirType* type) {
    MirBlock* here = ctx->builder.current_block;
    MirBlock* entry = ctx->builder.func->entry_block;
    MirValueId slot;
    MirInst* inst;
    if (here == entry) return mir_build_alloca(&ctx->builder, type);
    ctx->builder.current_block = entry;
    slot = mir_build_alloca(&ctx->builder, type);
    ctx->builder.current_block = here;
    inst = entry->last;
    if (inst == entry->first) return slot;
    entry->last = inst->prev;
    entry->last->next = NULL;
    inst->prev = NULL;
    inst->next = entry->first;
    entry->first->prev = inst;
    entry->first = inst;
    return slot;
}

void mir_lower_static_array_copy(MirLowerCtx* ctx, MirValueId to, MirValueId from,
                                 const MirType* type) {
    for (int i = 0; i < type->as.array.count; i++) {
        MirValueId at = mir_build_const_int(&ctx->builder, i, mir_type_i64(ctx->module));
        MirValueId v = mir_build_load(&ctx->builder, mir_build_get_elem_ptr(&ctx->builder, from, at),
                                      type->as.array.elem);
        mir_build_store(&ctx->builder, mir_build_get_elem_ptr(&ctx->builder, to, at), v);
    }
}

/* A stack array has no scalar SSA form, so writing one means writing each
 * element. `value` is a literal or another fixed array of the same type. */
void mir_lower_static_array_store(MirLowerCtx* ctx, MirValueId slot,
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
            MirValueId v = mir_lower_coerce(ctx, mir_lower_expr(ctx, elem), elem_ty);
            MirValueId at = mir_build_const_int(&ctx->builder, i, i64_ty);
            mir_build_store(&ctx->builder,
                            mir_build_get_elem_ptr(&ctx->builder, slot, at), v);
        }
        return;
    }
    MirStaticArray source = mir_lower_static_array(ctx, value);
    if (source.type != type) {
        mir_lower_error(ctx, "assignment between fixed arrays of different types");
        return;
    }
    mir_lower_static_array_copy(ctx, slot, source.ptr, type);
    if (source.owner) mir_lower_release_if_fresh(ctx, source.owner, source.object);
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
void mir_lower_slice_declaration(MirLowerCtx* ctx, DeclarationStmt* decl,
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
        (slice.object == MIR_VALUE_NONE ||
         local_variable_owns(ctx, mir_lower_slice_base(decl->initializer))))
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

void mir_lower_slice_assignment(MirLowerCtx* ctx, const char* name, MirValueId data_slot,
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
