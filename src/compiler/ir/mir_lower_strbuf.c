/* Lowering of strbuf constructors and methods to the managed runtime.
 *
 * Runtime calls borrow every operand: a temporary operand is released right
 * after the call, a named one is untouched. Only constructors and to_string()
 * return a reference, and it is owned by the caller. */
#include "mir_lower_internal.h"

#include "compiler/sema/sema_strbuf.h"

#include <string.h>

static MirValueId strbuf_call(MirLowerCtx* ctx, const char* name, MirType* result,
                              MirValueId* args, int count) {
    MirType* types[2];
    for (int i = 0; i < count; i++)
        types[i] = mir_function_value_type(ctx->builder.func, args[i]);
    return mir_lower_runtime_call(ctx, name, result, types, count, args);
}

bool mir_lower_is_strbuf_constructor(MirLowerCtx* ctx, const Expr* expr) {
    const CallExpr* call = &expr->as.call;
    if (expr->data_type != TYPE_STRBUF || !call->callee ||
        call->callee->type != EXPR_VARIABLE ||
        !sema_is_strbuf_constructor(call->callee->as.variable.name))
        return false;
    /* A user function of the same name wins, as in semantic analysis. */
    return !ctx->symtable || !lookup_symbol(ctx->symtable, call->callee->as.variable.name);
}

MirValueId mir_lower_strbuf_constructor(MirLowerCtx* ctx, Expr* expr) {
    CallExpr* call = &expr->as.call;
    const char* name = call->callee->as.variable.name;
    MirType* ptr = mir_lower_type(ctx, TYPE_STRBUF);
    MirValueId arg;
    MirValueId result;

    if (call->arg_count == 0)
        return strbuf_call(ctx, "casprix_native_strbuf_new", ptr, NULL, 0);
    arg = mir_lower_expr(ctx, call->arguments[0]);
    if (strcmp(name, "strbuf_with_cap") == 0) {
        arg = mir_lower_implicit_convert(ctx, arg, call->arguments[0]->data_type, TYPE_I64);
        return strbuf_call(ctx, "casprix_native_strbuf_with_cap", ptr, &arg, 1);
    }
    result = strbuf_call(ctx, "casprix_native_strbuf_from_cstr", ptr, &arg, 1);
    mir_lower_release_if_fresh(ctx, call->arguments[0], arg);
    return result;
}

MirValueId mir_lower_strbuf_method(MirLowerCtx* ctx, Expr* expr) {
    static const struct { const char* method; const char* symbol; } ops[] = {
        { "clear",     "casprix_native_strbuf_clear" },
        { "len",       "casprix_native_strbuf_len" },
        { "cap",       "casprix_native_strbuf_cap" },
        { "to_string", "casprix_native_strbuf_to_string" },
    };
    MemberAccessExpr* member = &expr->as.member;
    MirType* type = mir_lower_type(ctx, expr->data_type);
    MirValueId args[2];
    MirValueId result = MIR_VALUE_NONE;
    bool held;

    args[0] = mir_lower_expr(ctx, member->object);
    held = mir_lower_hold(ctx, member->object, args[0]);
    if (strcmp(member->member_name, "append") == 0) {
        Expr* source = member->arguments[0];
        int mark = mir_lower_temp_mark(ctx);
        if (held) mir_lower_temp_push(ctx, args[0]);
        args[1] = mir_lower_expr(ctx, source);
        mir_lower_temp_pop_to(ctx, mark);
        result = strbuf_call(ctx, source->data_type == TYPE_STRBUF
                                      ? "casprix_native_strbuf_append_buf"
                                      : "casprix_native_strbuf_append", type, args, 2);
        mir_lower_release_if_fresh(ctx, source, args[1]);
    } else {
        for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
            if (strcmp(ops[i].method, member->member_name) == 0)
                result = strbuf_call(ctx, ops[i].symbol, type, args, 1);
    }
    if (held) mir_build_arc_release(&ctx->builder, args[0]);
    return result;
}
