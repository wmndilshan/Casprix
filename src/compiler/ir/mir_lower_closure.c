/* Function values.
 *
 * Every value of function type is one ARC-managed closure object:
 *
 *     offset 0      runtime metadata
 *     offset 8      code pointer
 *     offset 16+8i  capture i
 *
 * The code behind it takes the object as a hidden first argument, followed by
 * the source parameters under the ordinary calling convention. Lambdas and
 * named functions used as values look the same to a caller, so a call through
 * a variable, parameter, field or array element needs no case analysis.
 *
 * Captures are by value. Managed captures are owned by the object and listed
 * in its layout, so destruction and cycle collection treat a closure exactly
 * like a class instance. On entry the body loads each capture into a local of
 * its own, which lets it move, drop or return a capture safely. Because the
 * copies are independent, lambdas that assign a captured variable, or whose
 * captured variable is assigned later outside, are rejected. */
#include "mir_lower_internal.h"

#include "compiler/sema/type_compat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CODE_FIELD = 1, FIRST_CAPTURE_FIELD = 2, SLOT_SIZE = 8 };

typedef struct {
    const char* name;
    MirValueId  home;     /* storage in the enclosing function */
    MirType*    type;
    bool        managed;
    bool        has_elem_type;
    DataType    elem_type;
} Capture;

static MirType* object_type(MirLowerCtx* ctx) {
    return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
}

static MirValueId null_object(MirLowerCtx* ctx) {
    return mir_build_const_null(&ctx->builder, object_type(ctx));
}

/* ── Separate function bodies ────────────────────────────────────────── */

/* The enclosing function's lowering state, set aside while another function
 * is lowered. Its variables must not be visible there: their storage belongs
 * to a different frame. */
typedef struct {
    MirLowerCtx saved;
} FunctionScope;

static void enter_function(MirLowerCtx* ctx, MirFunction* func, FunctionScope* scope) {
    scope->saved = *ctx;
    ctx->var_map = NULL;
    ctx->var_map_count = 0;
    ctx->var_map_capacity = 0;
    ctx->arc_owned = NULL;
    ctx->arc_owned_count = 0;
    ctx->arc_owned_capacity = 0;
    ctx->arc_scope_depth = 0;
    ctx->loop = NULL;
    ctx->lowering_toplevel = false;
    (void)mir_lower_begin_unwind(ctx); /* leave_function restores the old state */
    mir_builder_init(&ctx->builder, ctx->module, func);
    mir_builder_set_block(&ctx->builder, mir_function_add_block(func, "entry"));
}

static void leave_function(MirLowerCtx* ctx, FunctionScope* scope) {
    int errors = ctx->error_count;
    mir_lower_end_unwind(ctx, scope->saved.unwind);
    free(ctx->var_map);
    free(ctx->arc_owned);
    *ctx = scope->saved;
    ctx->error_count = errors;
}

/* ── Creating closure objects ────────────────────────────────────────── */

static MirValueId build_object(MirLowerCtx* ctx, const MirFunction* code,
                               const Capture* captures, int count) {
    int size = (FIRST_CAPTURE_FIELD + count) * SLOT_SIZE;
    int* offsets = (int*)mir_arena_alloc(ctx->module->arena,
                                         (size_t)(count + 1) * sizeof(int));
    int managed = 0;
    MirType** params = (MirType**)mir_arena_alloc(ctx->module->arena,
                            (size_t)(code->param_count + 1) * sizeof(MirType*));
    MirType* code_type;
    MirValueId object;

    for (int i = 0; i < count; i++)
        if (captures[i].managed) offsets[managed++] = (FIRST_CAPTURE_FIELD + i) * SLOT_SIZE;
    for (int i = 0; i < code->param_count; i++) params[i] = code->params[i].type;
    code_type = mir_type_func(ctx->module, code->return_type, params, code->param_count);

    object = mir_build_obj_alloc_kind(&ctx->builder, "$closure", size, MIR_ALLOC_CLOSURE,
                                      offsets, managed);
    mir_build_store(&ctx->builder,
        mir_build_get_field_ptr_typed(&ctx->builder, object, CODE_FIELD,
                                      mir_type_ptr(ctx->module, object_type(ctx))),
        mir_build_const_func(&ctx->builder, code->name, code_type));

    for (int i = 0; i < count; i++) {
        MirValueId value = mir_build_load(&ctx->builder, captures[i].home, captures[i].type);
        if (captures[i].managed) mir_build_arc_retain(&ctx->builder, value);
        mir_build_store(&ctx->builder,
            mir_build_get_field_ptr_typed(&ctx->builder, object, FIRST_CAPTURE_FIELD + i,
                                          mir_type_ptr(ctx->module, captures[i].type)),
            value);
    }
    return object;
}

/* Parameter list for closure code: the object, then `count` more slots. */
static MirParam* code_params(MirLowerCtx* ctx, int count) {
    size_t bytes = (size_t)(count + 1) * sizeof(MirParam);
    MirParam* params = (MirParam*)mir_arena_alloc(ctx->module->arena, bytes);
    memset(params, 0, bytes);
    params[0].name = "$closure";
    params[0].type = object_type(ctx);
    params[0].value_id = MIR_VALUE_NONE;
    return params;
}

/* ── Lambdas ─────────────────────────────────────────────────────────── */

/* Finds one captured variable's storage. Globals have none here: the body
 * reaches them directly, so they are not captured (returns false). */
static bool resolve_capture(MirLowerCtx* ctx, const char* name, DataType type,
                            const char* class_name, Capture* out) {
    memset(out, 0, sizeof(*out));
    out->name = name;
    out->home = mir_lower_var_get(ctx, name, &out->type);
    if (out->home == MIR_VALUE_NONE) return false;
    if (!out->type) out->type = mir_lower_named_type(ctx, type, class_name);
    if (out->type->kind == MIR_TYPE_ARRAY || out->type->kind == MIR_TYPE_STRUCT ||
        type == TYPE_SLICE)
        mir_lower_error(ctx, "capturing '%s' (%s) in a closure is not supported", name,
                        datatype_to_string(type));
    out->managed = mir_lower_type_is_arc_class(ctx, type, class_name);
    out->has_elem_type = mir_lower_var_get_elem_type(ctx, name, &out->elem_type);
    return true;
}

static Capture* resolve_captures(MirLowerCtx* ctx, const LambdaExpr* lambda, int* count) {
    Capture* captures = (Capture*)mir_arena_alloc(ctx->module->arena,
                            (size_t)(lambda->capture_count + 1) * sizeof(Capture));
    int n = 0;
    for (int i = 0; i < lambda->capture_count; i++)
        if (resolve_capture(ctx, lambda->captured_vars[i], lambda->captured_types[i],
                            lambda->captured_class_names[i], &captures[n]))
            n++;
    if (lambda->captures_this && resolve_capture(ctx, "this", TYPE_CLASS, NULL, &captures[n]))
        n++;
    *count = n;
    return captures;
}

static void bind_captures(MirLowerCtx* ctx, MirValueId object,
                          const Capture* captures, int count) {
    for (int i = 0; i < count; i++) {
        MirValueId home = mir_build_alloca(&ctx->builder, captures[i].type);
        MirValueId value = mir_build_load(&ctx->builder,
            mir_build_get_field_ptr_typed(&ctx->builder, object, FIRST_CAPTURE_FIELD + i,
                                          mir_type_ptr(ctx->module, captures[i].type)),
            captures[i].type);
        if (captures[i].managed) mir_build_arc_retain(&ctx->builder, value);
        mir_build_store(&ctx->builder, home, value);
        mir_lower_var_set(ctx, captures[i].name, home, captures[i].type);
        if (captures[i].managed) mir_lower_own_slot(ctx, home);
        if (captures[i].has_elem_type)
            mir_lower_var_set_elem_type(ctx, home, captures[i].elem_type);
    }
}

/* A caller sees only base types, so a parameter whose convention depends on
 * more than that cannot be part of a function value. */
static bool parameters_supported(MirLowerCtx* ctx, const char* what,
                                 const Parameter* params, int count) {
    for (int i = 0; i < count; i++)
        if (params[i].type == TYPE_SLICE || params[i].ownership != OWNERSHIP_OWNED) {
            mir_lower_error(ctx, "%s: slice and borrowed parameters ('%s') are not "
                            "supported in function values", what, params[i].name);
            return false;
        }
    return true;
}

MirValueId mir_lower_lambda(MirLowerCtx* ctx, Expr* expr) {
    LambdaExpr* lambda = &expr->as.lambda;
    char name[64];
    int capture_count;
    Capture* captures;
    MirFunction* code;

    if (lambda->has_mutable_capture) {
        mir_lower_error(ctx, "closures with mutable captures are not supported by the "
                        "MIR backends (the legacy backend captures by reference)");
        return null_object(ctx);
    }
    if (lambda->reassigned_capture) {
        mir_lower_error(ctx, "'%s' is assigned after a closure captured it; the closure "
                        "would keep the old value", lambda->reassigned_capture);
        return null_object(ctx);
    }
    if (!parameters_supported(ctx, "lambda", lambda->parameters, lambda->param_count))
        return null_object(ctx);

    captures = resolve_captures(ctx, lambda, &capture_count);
    snprintf(name, sizeof(name), "__lambda_%d", lambda->closure_id);
    code = mir_module_find_function(ctx->module, name);
    if (!code) {
        FunctionScope scope;
        MirType* result = mir_lower_named_type(ctx, lambda->return_type,
                                               lambda->return_class_name);
        int slots = mir_lower_param_slots(lambda->parameters, lambda->param_count);
        MirParam* params = code_params(ctx, slots);
        mir_lower_fill_params(ctx, lambda->parameters, lambda->param_count, params + 1);
        code = mir_module_add_function(ctx->module, name, result, params, slots + 1);

        enter_function(ctx, code, &scope);
        bind_captures(ctx, code->params[0].value_id, captures, capture_count);
        mir_lower_bind_params(ctx, lambda->parameters, lambda->param_count, code, 1);
        if (lambda->is_expression)
            mir_lower_return_value(ctx, lambda->expr_body);
        else
            mir_lower_stmt(ctx, lambda->block_body);
        mir_lower_finish_function(ctx);
        leave_function(ctx, &scope);
    }
    return build_object(ctx, code, captures, capture_count);
}

/* ── Named functions as values ───────────────────────────────────────── */

bool mir_lower_is_function_reference(MirLowerCtx* ctx, const Expr* expr) {
    Symbol* symbol;
    if (expr->type != EXPR_VARIABLE || !expr->as.variable.name || !ctx->symtable ||
        mir_lower_var_get(ctx, expr->as.variable.name, NULL) != MIR_VALUE_NONE)
        return false;
    symbol = lookup_symbol(ctx->symtable, expr->as.variable.name);
    return symbol && symbol->kind == SYMBOL_FUNCTION;
}

static const char* function_param_class(const Symbol* symbol, int index) {
    const TypeInfo* type = symbol->fn_type;
    return type && index < type->param_count && type->param_types[index]
        ? type->param_types[index]->type_name : NULL;
}

/* Wraps a named function in code that accepts and ignores the closure object.
 * Owned arguments pass straight through; an extern callee does not consume
 * them, so the wrapper releases them afterwards. */
MirValueId mir_lower_function_reference(MirLowerCtx* ctx, const Expr* expr) {
    Symbol* symbol = lookup_symbol(ctx->symtable, expr->as.variable.name);
    char* name;
    size_t length = strlen(symbol->name) + sizeof("__fnref_");
    MirFunction* code;

    for (int i = 0; i < symbol->param_count; i++) {
        if (symbol->param_types[i] == TYPE_SLICE ||
            (symbol->param_ownerships && symbol->param_ownerships[i] != OWNERSHIP_OWNED)) {
            mir_lower_error(ctx, "'%s' has slice or borrowed parameters and cannot be used "
                            "as a function value", symbol->name);
            return null_object(ctx);
        }
    }

    name = (char*)mir_arena_alloc(ctx->module->arena, length);
    snprintf(name, length, "__fnref_%s", symbol->name);
    code = mir_module_find_function(ctx->module, name);
    if (!code) {
        FunctionScope scope;
        MirType* result = mir_lower_named_type(ctx, symbol->return_type,
            symbol->return_type_info ? symbol->return_type_info->type_name : NULL);
        int count = symbol->param_count;
        MirParam* params = code_params(ctx, count);
        MirValueId* args = (MirValueId*)mir_arena_alloc(ctx->module->arena,
                                (size_t)(count + 1) * sizeof(MirValueId));
        MirValueId value;
        for (int i = 0; i < count; i++) {
            params[i + 1].name = "arg";
            params[i + 1].type = mir_lower_named_type(ctx, symbol->param_types[i],
                                                      function_param_class(symbol, i));
            params[i + 1].value_id = MIR_VALUE_NONE;
        }
        code = mir_module_add_function(ctx->module, name, result, params, count + 1);

        enter_function(ctx, code, &scope);
        for (int i = 0; i < count; i++) args[i] = code->params[i + 1].value_id;
        value = mir_build_call(&ctx->builder, symbol->name, args, count, result);
        if (!symbol->is_extern) mir_lower_check_call(ctx);
        for (int i = 0; symbol->is_extern && i < count; i++)
            if (mir_lower_type_is_arc_class(ctx, symbol->param_types[i],
                                            function_param_class(symbol, i)))
                mir_build_arc_release(&ctx->builder, args[i]);
        if (result->kind == MIR_TYPE_VOID) mir_build_ret_void(&ctx->builder);
        else mir_build_ret(&ctx->builder, value);
        leave_function(ctx, &scope);
    }
    return build_object(ctx, code, NULL, 0);
}

/* ── Calls ───────────────────────────────────────────────────────────── */

MirValueId mir_lower_closure_call(MirLowerCtx* ctx, Expr* expr) {
    CallExpr* call = &expr->as.call;
    const TypeInfo* type = call->callee->type_info;
    int count = type ? type->param_count : 0;
    DataType* types = (DataType*)mir_arena_alloc(ctx->module->arena,
                                                 (size_t)(count + 1) * sizeof(DataType));
    MirCallSig sig = { types, NULL, count, false };
    MirCallArgs args;
    MirType** params;
    MirType* result = mir_lower_named_type(ctx, expr->data_type, expr->class_name);
    MirType* code_type;
    MirValueId object;
    MirValueId code;
    MirValueId value;
    bool held;
    int mark;

    if (!type || type->base != TYPE_FUNC) {
        mir_lower_error(ctx, "call through a value without a function signature");
        return MIR_VALUE_NONE;
    }
    for (int i = 0; i < count; i++) types[i] = type->param_types[i]->base;

    /* The object must survive its own call. */
    object = mir_lower_expr(ctx, call->callee);
    held = mir_lower_hold(ctx, call->callee, object);
    mark = mir_lower_temp_mark(ctx);
    if (held) mir_lower_temp_push(ctx, object);

    mir_lower_call_args(ctx, call->arguments, call->arg_count, &sig, 1, &args);
    args.args[0] = object;

    params = (MirType**)mir_arena_alloc(ctx->module->arena,
                                        (size_t)(count + 1) * sizeof(MirType*));
    params[0] = object_type(ctx);
    for (int i = 0; i < count; i++)
        params[i + 1] = mir_lower_named_type(ctx, types[i], type->param_types[i]->type_name);
    code_type = mir_type_func(ctx->module, result, params, count + 1);
    code = mir_build_load(&ctx->builder,
        mir_build_checked(&ctx->builder,
            mir_build_get_field_ptr_typed(&ctx->builder, object, CODE_FIELD,
                                          mir_type_ptr(ctx->module, code_type))),
        code_type);
    value = mir_build_call_indirect(&ctx->builder, code, args.args, args.count, result);
    mir_lower_finish_call(ctx, &args);
    mir_lower_temp_pop_to(ctx, mark);
    if (held) mir_build_arc_release(&ctx->builder, object);
    return value;
}
