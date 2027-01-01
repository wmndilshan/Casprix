/* Lowering of throw, try, catch and finally.
 *
 * An exception is an ordinary object on its way to a handler. While it travels
 * it lives in two hidden module variables:
 *
 *     __casprix.exception      the object, owned by the variable
 *     __casprix.exception_id   the number of its class, 0 if there is none
 *
 * A function that throws, or calls one that does and has no handler, releases
 * what it owns and returns a zero of its result type. The caller tests the
 * number right after the call and unwinds in turn. All of it is visible as
 * branches, so every backend, the verifier and the optimizer handle
 * exceptions without knowing about them, and no frame is ever skipped.
 *
 * What an unwinding function must release is known at each call:
 *
 *   - the owned variables in scope (ctx->arc_owned). The blocks that release
 *     them are shared: the one for a variable continues with the one for the
 *     variable declared before it.
 *   - the unnamed values that the expression being evaluated owns
 *     (ctx->unwind.temps), such as arguments evaluated earlier.
 *
 * Classes are numbered so that a class and its subclasses form a range; a
 * catch clause is a range test. The number of an object whose exact class is
 * unknown comes from a hidden method in slot 0 of every method table.
 *
 * Programs without a throw statement get none of this. In the others, tests
 * after calls that turn out not to throw are taken out again at the end. */
#include "mir_lower_internal.h"

#include "mir_opt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXCEPTION_OBJECT "__casprix.exception"
#define EXCEPTION_ID     "__casprix.exception_id"

/* How a try statement with a finally block was left. */
enum { LEFT_NORMALLY, LEFT_BY_THROW, LEFT_BY_RETURN, LEFT_BY_BREAK, LEFT_BY_CONTINUE,
       EXIT_KINDS };

/* The part of a try statement that is being lowered. It lives in the frame
 * that lowers the statement. */
struct MirHandler {
    MirBlock*   landing;       /* where exceptions arrive */
    int         owned_base;    /* variables declared outside the statement */
    int         arc_depth;
    int         temp_base;     /* unnamed values owned outside the statement */
    MirHandler* outer;

    /* Only with a finally block. Every way out goes through it. */
    MirBlock*   finally_bb;    /* NULL for a handler with catch clauses */
    MirValueId  exit_kind;     /* slot */
    MirValueId  result;        /* slot of the value being returned */
    bool        result_managed;
    bool        left_by[EXIT_KINDS];
};

/* One test after a call. It ends `block`. */
typedef struct {
    MirFunction* func;
    MirInst*     call;
    MirBlock*    block;
    MirBlock*    next;       /* where it continues without an exception */
} CallTest;

/* A function that some path leaves with an exception. */
typedef struct {
    MirFunction* func;
    MirBlock*    exit;
    bool         throws;
} ThrowingFunction;

typedef struct {
    const ClassSymbol* cls;
    int                last;   /* highest number of a subclass */
} ClassNumber;

struct MirExceptions {
    ClassNumber*      classes;     /* classes[id - 1] */
    int               class_count;
    CallTest*         tests;
    int               test_count;
    int               test_capacity;
    ThrowingFunction* functions;
    int               function_count;
    int               function_capacity;
};

static MirType* object_type(MirLowerCtx* ctx) {
    return mir_type_ptr(ctx->module, mir_type_i8(ctx->module));
}

/* Grows `*items` to hold one more. */
static void reserve(void* items, int count, int* capacity, size_t size) {
    void** array = (void**)items;
    if (count < *capacity) return;
    *capacity = *capacity ? *capacity * 2 : 32;
    *array = realloc(*array, (size_t)*capacity * size);
    if (!*array) abort();
}

/* ── Class numbers ───────────────────────────────────────────────────── */

static void number_class(MirLowerCtx* ctx, const ClassSymbol* cls) {
    MirExceptions* all = ctx->exceptions;
    int index = all->class_count++;
    all->classes[index].cls = cls;
    for (int i = 0; i < ctx->symtable->count; i++) {
        const Symbol* symbol = ctx->symtable->symbols[i];
        if (symbol->kind == SYMBOL_CLASS && symbol->class_info &&
            symbol->class_info->parent == cls)
            number_class(ctx, symbol->class_info);
    }
    all->classes[index].last = all->class_count;
}

static int class_number(MirLowerCtx* ctx, const ClassSymbol* cls) {
    for (int i = 0; i < ctx->exceptions->class_count; i++)
        if (ctx->exceptions->classes[i].cls == cls) return i + 1;
    mir_lower_error(ctx, "class '%s' cannot be thrown or caught", cls ? cls->name : "?");
    return 1;
}

void mir_lower_begin_exceptions(MirLowerCtx* ctx) {
    MirExceptions* all;
    if (!ctx->symtable || !ctx->symtable->uses_exceptions) return;
    all = (MirExceptions*)calloc(1, sizeof(*all));
    if (!all) abort();
    all->classes = (ClassNumber*)calloc((size_t)ctx->symtable->count + 1, sizeof(ClassNumber));
    if (!all->classes) abort();
    ctx->exceptions = all;
    for (int i = 0; i < ctx->symtable->count; i++) {
        const Symbol* symbol = ctx->symtable->symbols[i];
        if (symbol->kind == SYMBOL_CLASS && symbol->class_info && !symbol->class_info->parent &&
            !symbol->class_info->enum_variants)
            number_class(ctx, symbol->class_info);
    }
    mir_module_add_global(ctx->module, EXCEPTION_OBJECT, object_type(ctx), false);
    mir_module_add_global(ctx->module, EXCEPTION_ID, mir_type_i64(ctx->module), false);
}

void mir_lower_free_exceptions(MirLowerCtx* ctx) {
    if (!ctx->exceptions) return;
    free(ctx->exceptions->classes);
    free(ctx->exceptions->tests);
    free(ctx->exceptions->functions);
    free(ctx->exceptions);
    ctx->exceptions = NULL;
}

int mir_lower_reserved_slots(const MirLowerCtx* ctx) {
    return ctx->exceptions ? 1 : 0;
}

/* The hidden method that returns the number of the class. */
const char* mir_lower_class_number_method(MirLowerCtx* ctx, const ClassSymbol* cls) {
    MirBuilder saved = ctx->builder;
    MirParam* self = (MirParam*)mir_arena_alloc(ctx->module->arena, sizeof(MirParam));
    size_t length = strlen(cls->name) + sizeof("__casprix_class_id_");
    char* name = (char*)mir_arena_alloc(ctx->module->arena, length);
    MirFunction* func;
    snprintf(name, length, "__casprix_class_id_%s", cls->name);
    memset(self, 0, sizeof(*self));
    self->name = "this";
    self->type = object_type(ctx);
    func = mir_module_add_function(ctx->module, name, mir_type_i64(ctx->module), self, 1);
    mir_builder_init(&ctx->builder, ctx->module, func);
    mir_builder_set_block(&ctx->builder, mir_function_add_block(func, "entry"));
    mir_build_ret(&ctx->builder, mir_build_const_int(&ctx->builder, class_number(ctx, cls),
                                                     mir_type_i64(ctx->module)));
    ctx->builder = saved;
    return func->name;
}

/* The number of the class of `object`, which `expr` evaluated to. */
static MirValueId number_of(MirLowerCtx* ctx, const Expr* expr, MirValueId object) {
    MirType* i64_ty = mir_type_i64(ctx->module);
    const ClassSymbol* cls = expr->class_name
        ? lookup_class(ctx->symtable, expr->class_name) : NULL;
    int id = class_number(ctx, cls);
    MirType** params;
    if (expr->type == EXPR_NEW || ctx->exceptions->classes[id - 1].last == id)
        return mir_build_const_int(&ctx->builder, id, i64_ty);
    params = (MirType**)mir_arena_alloc(ctx->module->arena, sizeof(MirType*));
    params[0] = object_type(ctx);
    return mir_build_call_indirect(&ctx->builder,
        mir_build_method_addr(&ctx->builder, object, 0,
                              mir_type_func(ctx->module, i64_ty, params, 1)),
        &object, 1, i64_ty);
}

/* ── The exception in flight ─────────────────────────────────────────── */

static MirValueId object_slot(MirLowerCtx* ctx) {
    return mir_build_global_addr(&ctx->builder, EXCEPTION_OBJECT, object_type(ctx));
}

static MirValueId id_slot(MirLowerCtx* ctx) {
    return mir_build_global_addr(&ctx->builder, EXCEPTION_ID, mir_type_i64(ctx->module));
}

static MirValueId load_id(MirLowerCtx* ctx) {
    return mir_build_load(&ctx->builder, id_slot(ctx), mir_type_i64(ctx->module));
}

MirValueId mir_lower_exception_pending(MirLowerCtx* ctx) {
    return mir_build_cmp_ne(&ctx->builder, load_id(ctx),
        mir_build_const_int(&ctx->builder, 0, mir_type_i64(ctx->module)));
}

static void store_int(MirLowerCtx* ctx, MirValueId slot, int64_t value) {
    mir_build_store(&ctx->builder, slot,
                    mir_build_const_int(&ctx->builder, value, mir_type_i64(ctx->module)));
}

static void store_null(MirLowerCtx* ctx, MirValueId slot) {
    mir_build_store(&ctx->builder, slot, mir_build_const_null(&ctx->builder, object_type(ctx)));
}

/* Takes the object out of the module variables; the caller owns it now. */
static MirValueId take_exception(MirLowerCtx* ctx) {
    MirValueId slot = object_slot(ctx);
    MirValueId object = mir_build_load(&ctx->builder, slot, object_type(ctx));
    store_null(ctx, slot);
    store_int(ctx, id_slot(ctx), 0);
    return object;
}

/* ── Unwinding ───────────────────────────────────────────────────────── */

MirUnwind mir_lower_begin_unwind(MirLowerCtx* ctx) {
    MirUnwind outer = ctx->unwind;
    memset(&ctx->unwind, 0, sizeof(ctx->unwind));
    ctx->unwind.owned_base = ctx->arc_owned_count;
    return outer;
}

void mir_lower_end_unwind(MirLowerCtx* ctx, MirUnwind outer) {
    free(ctx->unwind.temps);
    ctx->unwind = outer;
}

void mir_lower_temp_push(MirLowerCtx* ctx, MirValueId value) {
    MirUnwind* unwind = &ctx->unwind;
    if (value == MIR_VALUE_NONE) return;
    reserve(&unwind->temps, unwind->temp_count, &unwind->temp_capacity, sizeof(MirValueId));
    unwind->temps[unwind->temp_count++] = value;
}

int mir_lower_temp_mark(const MirLowerCtx* ctx) {
    return ctx->unwind.temp_count;
}

void mir_lower_temp_pop_to(MirLowerCtx* ctx, int mark) {
    ctx->unwind.temp_count = mark;
}

static MirValueId zero_of(MirLowerCtx* ctx, MirType* type) {
    MirBuilder* b = &ctx->builder;
    if (mir_type_is_float(type)) return mir_build_const_float(b, 0.0, type);
    if (type->kind == MIR_TYPE_BOOL) return mir_build_const_bool(b, false);
    if (type->kind == MIR_TYPE_PTR) return mir_build_const_null(b, type);
    return mir_build_const_int(b, 0, type);
}

/* The block in which the current function returns to an unwinding caller. */
static MirBlock* function_exit(MirLowerCtx* ctx) {
    MirExceptions* all = ctx->exceptions;
    MirFunction* func = ctx->builder.func;
    MirType* type = func->return_type;
    MirBlock* here = ctx->builder.current_block;
    ThrowingFunction* entry;
    if (ctx->unwind.exit) return ctx->unwind.exit;

    ctx->unwind.exit = mir_function_add_block(func, "throw.exit");
    mir_builder_set_block(&ctx->builder, ctx->unwind.exit);
    if (type->kind == MIR_TYPE_VOID) mir_build_ret_void(&ctx->builder);
    else mir_build_ret(&ctx->builder, zero_of(ctx, type));
    mir_builder_set_block(&ctx->builder, here);

    reserve(&all->functions, all->function_count, &all->function_capacity,
            sizeof(ThrowingFunction));
    entry = &all->functions[all->function_count++];
    entry->func = func;
    entry->exit = ctx->unwind.exit;
    entry->throws = false;
    return ctx->unwind.exit;
}

/* The block that releases the first `count` owned variables, as far as they
 * are declared inside the current handler, and then goes to that handler. */
static MirBlock* unwind_target(MirLowerCtx* ctx, int count) {
    const MirHandler* handler = ctx->unwind.handler;
    MirBlock* here = ctx->builder.current_block;
    MirBlock* block;
    MirBlock* next;
    if (count <= (handler ? handler->owned_base : ctx->unwind.owned_base))
        return handler ? handler->landing : function_exit(ctx);
    if (ctx->arc_owned[count - 1].cleanup) return ctx->arc_owned[count - 1].cleanup;

    next = unwind_target(ctx, count - 1);
    block = mir_function_add_block(ctx->builder.func, "unwind");
    mir_builder_set_block(&ctx->builder, block);
    mir_build_arc_release(&ctx->builder,
        mir_build_load(&ctx->builder, ctx->arc_owned[count - 1].alloca_id, object_type(ctx)));
    mir_build_br(&ctx->builder, next);
    mir_builder_set_block(&ctx->builder, here);
    ctx->arc_owned[count - 1].cleanup = block;
    return block;
}

/* A way out of a match expression can leave other values behind that the
 * expression around it has already evaluated. */
static void release_temps(MirLowerCtx* ctx, int base) {
    for (int i = ctx->unwind.temp_count - 1; i >= base; i--)
        mir_build_arc_release(&ctx->builder, ctx->unwind.temps[i]);
}

static int handler_temp_base(const MirLowerCtx* ctx) {
    return ctx->unwind.handler ? ctx->unwind.handler->temp_base : 0;
}

/* Continues with the exception in flight at the handler around this point. */
static void unwind(MirLowerCtx* ctx) {
    release_temps(ctx, handler_temp_base(ctx));
    mir_build_br(&ctx->builder, unwind_target(ctx, ctx->arc_owned_count));
}

void mir_lower_check_call(MirLowerCtx* ctx) {
    MirExceptions* all = ctx->exceptions;
    MirBuilder* b = &ctx->builder;
    MirBlock* unwind_bb;
    CallTest* test;
    MirValueId thrown;
    if (!all) return;

    reserve(&all->tests, all->test_count, &all->test_capacity, sizeof(CallTest));
    test = &all->tests[all->test_count++];
    test->func = b->func;
    test->block = b->current_block;
    test->call = b->current_block->last;
    thrown = mir_lower_exception_pending(ctx);
    test->next = mir_function_add_block(b->func, "call.done");
    if (ctx->unwind.temp_count > handler_temp_base(ctx)) {
        unwind_bb = mir_function_add_block(b->func, "call.unwind");
        mir_build_condbr(b, thrown, unwind_bb, test->next);
        mir_builder_set_block(b, unwind_bb);
        unwind(ctx);
    } else {
        unwind_bb = unwind_target(ctx, ctx->arc_owned_count);
        mir_build_condbr(b, thrown, unwind_bb, test->next);
    }
    mir_builder_set_block(b, test->next);
}

/* ── Statements ──────────────────────────────────────────────────────── */

void mir_lower_throw(MirLowerCtx* ctx, Stmt* stmt) {
    Expr* expr = stmt->as.throw_stmt.value;
    MirValueId object;
    MirValueId id;
    if (!ctx->exceptions) {
        mir_lower_error(ctx, "throw without the classes of the program");
        return;
    }
    object = mir_lower_expr(ctx, expr);
    mir_lower_require_object(ctx, expr, object);
    if (!mir_lower_expr_transfers_fresh_arc(ctx, expr))
        mir_build_arc_retain(&ctx->builder, object);
    id = number_of(ctx, expr, object);
    mir_build_store(&ctx->builder, object_slot(ctx), object);
    mir_build_store(&ctx->builder, id_slot(ctx), id);
    unwind(ctx);
}

static void enter_handler(MirLowerCtx* ctx, MirHandler* handler, const char* name) {
    memset(handler, 0, sizeof(*handler));
    handler->landing = mir_function_add_block(ctx->builder.func, name);
    handler->owned_base = ctx->arc_owned_count;
    handler->arc_depth = ctx->arc_scope_depth;
    handler->temp_base = ctx->unwind.temp_count;
    handler->outer = ctx->unwind.handler;
    ctx->unwind.handler = handler;
}

/* Ends the protected part. False if no exception can arrive. */
static bool leave_handler(MirLowerCtx* ctx, const MirHandler* handler) {
    ctx->unwind.handler = handler->outer;
    if (handler->landing->pred_count > 0) return true;
    mir_function_discard_block(ctx->builder.func, handler->landing);
    return false;
}

static void branch_unless_terminated(MirLowerCtx* ctx, MirBlock* target) {
    if (!mir_block_is_terminated(ctx->builder.current_block))
        mir_build_br(&ctx->builder, target);
}

/* The body of a clause, with the object as an owned local variable. */
static void lower_catch_body(MirLowerCtx* ctx, const CatchClause* clause) {
    int outer_depth = ctx->arc_scope_depth;
    int outer_vars = ctx->var_map_count;
    ctx->arc_scope_depth++;
    if (clause->exception_var) {
        MirValueId home = mir_build_alloca(&ctx->builder, object_type(ctx));
        mir_build_store(&ctx->builder, home, take_exception(ctx));
        mir_lower_var_set(ctx, clause->exception_var, home, object_type(ctx));
        mir_lower_own_slot(ctx, home);
    } else {
        mir_build_arc_release(&ctx->builder, take_exception(ctx));
    }
    mir_lower_stmt(ctx, clause->body);
    if (!mir_block_is_terminated(ctx->builder.current_block))
        mir_lower_emit_arc_releases_from(ctx, outer_depth + 1);
    mir_lower_arc_scope_pop_to(ctx, outer_depth);
    ctx->var_map_count = outer_vars;
}

/* Tests the clauses in order, starting in the landing block. */
static void lower_catch_clauses(MirLowerCtx* ctx, const TryStmt* t, MirBlock* end_bb) {
    MirBuilder* b = &ctx->builder;
    MirType* i64_ty = mir_type_i64(ctx->module);
    MirValueId id = load_id(ctx);
    for (int i = 0; i < t->catch_count; i++) {
        const CatchClause* clause = &t->catches[i];
        MirBlock* body_bb;
        MirBlock* next_bb;
        if (!clause->exception_type) {
            lower_catch_body(ctx, clause);
            branch_unless_terminated(ctx, end_bb);
            return;
        }
        int first = class_number(ctx, lookup_class(ctx->symtable, clause->exception_type));
        int last = ctx->exceptions->classes[first - 1].last;
        body_bb = mir_function_add_block(b->func, "catch.body");
        next_bb = mir_function_add_block(b->func, "catch.next");
        if (first == last) {
            mir_build_condbr(b, mir_build_cmp_eq(b, id, mir_build_const_int(b, first, i64_ty)),
                             body_bb, next_bb);
        } else {
            MirBlock* upper_bb = mir_function_add_block(b->func, "catch.upper");
            mir_build_condbr(b, mir_build_cmp_ge(b, id, mir_build_const_int(b, first, i64_ty)),
                             upper_bb, next_bb);
            mir_builder_set_block(b, upper_bb);
            mir_build_condbr(b, mir_build_cmp_le(b, id, mir_build_const_int(b, last, i64_ty)),
                             body_bb, next_bb);
        }
        mir_builder_set_block(b, body_bb);
        lower_catch_body(ctx, clause);
        branch_unless_terminated(ctx, end_bb);
        mir_builder_set_block(b, next_bb);
    }
    unwind(ctx);
}

static void lower_protected(MirLowerCtx* ctx, const TryStmt* t) {
    MirHandler handler;
    MirBlock* end_bb;
    if (t->catch_count == 0) {
        mir_lower_stmt(ctx, t->try_body);
        return;
    }
    end_bb = mir_function_add_block(ctx->builder.func, "try.end");
    enter_handler(ctx, &handler, "catch");
    mir_lower_stmt(ctx, t->try_body);
    branch_unless_terminated(ctx, end_bb);
    if (leave_handler(ctx, &handler)) {
        mir_builder_set_block(&ctx->builder, handler.landing);
        lower_catch_clauses(ctx, t, end_bb);
    }
    (void)mir_lower_continue_in(ctx, end_bb);
}

/* Goes to the finally block of `handler`, which continues with `kind`. */
static void leave_through(MirLowerCtx* ctx, MirHandler* handler, int kind) {
    if (mir_block_is_terminated(ctx->builder.current_block)) return;
    mir_lower_emit_arc_releases_from(ctx, handler->arc_depth + 1);
    store_int(ctx, handler->exit_kind, kind);
    handler->left_by[kind] = true;
    mir_build_br(&ctx->builder, handler->finally_bb);
}

/* The innermost finally block between here and `until`. */
static MirHandler* pending_finally(MirLowerCtx* ctx, const MirHandler* until) {
    for (MirHandler* h = ctx->unwind.handler; h != until; h = h->outer)
        if (h->finally_bb) return h;
    return NULL;
}

/* Continues with one way of leaving after the finally block has run. */
static void resume_exit(MirLowerCtx* ctx, const MirHandler* handler, int kind,
                        MirValueId object, MirValueId id) {
    MirBuilder* b = &ctx->builder;
    if (kind == LEFT_BY_THROW) {
        mir_build_store(b, object_slot(ctx), mir_build_load(b, object, object_type(ctx)));
        mir_build_store(b, id_slot(ctx), mir_build_load(b, id, mir_type_i64(ctx->module)));
        unwind(ctx);
    } else if (kind == LEFT_BY_RETURN) {
        mir_lower_leave_function(ctx, handler->result == MIR_VALUE_NONE ? MIR_VALUE_NONE
            : mir_build_load(b, handler->result, b->func->return_type),
            handler->result_managed);
    } else {
        mir_lower_leave_loop(ctx, kind == LEFT_BY_CONTINUE);
    }
}

/* The finally block exists once. It owns what the ways out carry across it: an
 * exception it throws itself replaces both. */
static void lower_finally(MirLowerCtx* ctx, const TryStmt* t) {
    MirBuilder* b = &ctx->builder;
    MirType* i64_ty = mir_type_i64(ctx->module);
    MirHandler handler;
    MirValueId object = mir_build_alloca(b, object_type(ctx));
    MirValueId id = mir_build_alloca(b, i64_ty);
    int outer_depth = ctx->arc_scope_depth;
    int ways = 0;
    MirBlock* end_bb;
    MirValueId kind;

    enter_handler(ctx, &handler, "finally.throw");
    handler.finally_bb = mir_function_add_block(b->func, "finally");
    handler.exit_kind = mir_build_alloca(b, i64_ty);
    store_null(ctx, object);
    store_int(ctx, id, 0);
    if (b->func->return_type->kind != MIR_TYPE_VOID) {
        handler.result = mir_build_alloca(b, b->func->return_type);
        mir_build_store(b, handler.result, zero_of(ctx, b->func->return_type));
    }

    lower_protected(ctx, t);
    leave_through(ctx, &handler, LEFT_NORMALLY);
    if (leave_handler(ctx, &handler)) {
        mir_builder_set_block(b, handler.landing);
        mir_build_store(b, id, load_id(ctx));
        mir_build_store(b, object, take_exception(ctx));
        leave_through(ctx, &handler, LEFT_BY_THROW);
    }
    if (!mir_lower_continue_in(ctx, handler.finally_bb)) return;

    ctx->arc_scope_depth++;
    if (handler.left_by[LEFT_BY_THROW]) mir_lower_own_slot(ctx, object);
    if (handler.result_managed) mir_lower_own_slot(ctx, handler.result);
    mir_lower_stmt(ctx, t->finally_body);
    mir_lower_arc_scope_pop_to(ctx, outer_depth);
    if (mir_block_is_terminated(b->current_block)) return;

    for (int k = 0; k < EXIT_KINDS; k++) ways += handler.left_by[k];
    end_bb = mir_function_add_block(b->func, "finally.end");
    kind = mir_build_load(b, handler.exit_kind, i64_ty);
    for (int k = EXIT_KINDS - 1; k >= 0; k--) {
        MirBlock* resume_bb;
        MirBlock* next_bb;
        if (!handler.left_by[k]) continue;
        if (--ways == 0) { /* the only one left needs no test */
            if (k == LEFT_NORMALLY) mir_build_br(b, end_bb);
            else resume_exit(ctx, &handler, k, object, id);
            break;
        }
        resume_bb = mir_function_add_block(b->func, "finally.resume");
        next_bb = mir_function_add_block(b->func, "finally.next");
        mir_build_condbr(b, mir_build_cmp_eq(b, kind, mir_build_const_int(b, k, i64_ty)),
                         resume_bb, next_bb);
        mir_builder_set_block(b, resume_bb);
        resume_exit(ctx, &handler, k, object, id);
        mir_builder_set_block(b, next_bb);
    }
    (void)mir_lower_continue_in(ctx, end_bb);
}

void mir_lower_try(MirLowerCtx* ctx, Stmt* stmt) {
    const TryStmt* t = &stmt->as.try_stmt;
    if (t->finally_body) lower_finally(ctx, t);
    else lower_protected(ctx, t);
}

/* ── Leaving a function or a loop ────────────────────────────────────── */

void mir_lower_leave_function(MirLowerCtx* ctx, MirValueId value, bool managed) {
    MirHandler* handler = pending_finally(ctx, NULL);
    MirType* type = ctx->builder.func->return_type;
    if (value != MIR_VALUE_NONE && type->kind != MIR_TYPE_VOID)
        value = mir_lower_coerce(ctx, value, type);
    if (handler) {
        if (value != MIR_VALUE_NONE && handler->result != MIR_VALUE_NONE) {
            mir_build_store(&ctx->builder, handler->result, value);
            handler->result_managed |= managed;
        }
        release_temps(ctx, handler->temp_base);
        leave_through(ctx, handler, LEFT_BY_RETURN);
        return;
    }
    release_temps(ctx, 0);
    mir_lower_emit_arc_releases_from(ctx, 0);
    if (type->kind == MIR_TYPE_VOID || value == MIR_VALUE_NONE)
        mir_build_ret_void(&ctx->builder);
    else
        mir_build_ret(&ctx->builder, value);
}

void mir_lower_leave_loop(MirLowerCtx* ctx, bool next_round) {
    MirLoop* loop = ctx->loop;
    MirHandler* handler;
    if (!loop) return;
    handler = pending_finally(ctx, loop->handler);
    release_temps(ctx, handler ? handler->temp_base : loop->temp_base);
    if (handler) {
        leave_through(ctx, handler, next_round ? LEFT_BY_CONTINUE : LEFT_BY_BREAK);
        return;
    }
    mir_lower_emit_arc_releases_from(ctx, loop->arc_depth + 1);
    mir_build_br(&ctx->builder, next_round ? loop->continue_bb : loop->break_bb);
}

/* ── After lowering: which calls really can throw ────────────────────── */

static ThrowingFunction* find_throwing(const MirExceptions* all, const MirFunction* func) {
    for (int i = 0; i < all->function_count; i++)
        if (all->functions[i].func == func) return &all->functions[i];
    return NULL;
}

bool mir_lower_function_throws(MirLowerCtx* ctx, const MirFunction* func) {
    const ThrowingFunction* entry = ctx->exceptions && func
        ? find_throwing(ctx->exceptions, func) : NULL;
    return entry && entry->throws;
}

static bool call_throws(MirLowerCtx* ctx, const MirInst* call, bool any) {
    if (call->opcode != MIR_CALL) return any; /* it may reach any function */
    return mir_lower_function_throws(ctx,
        mir_module_find_function(ctx->module, call->as.call.func_name));
}

/* Can `entry->exit` be reached? Tests after calls that cannot throw, as far as
 * known, only continue normally. `skip[block id]` marks them. */
static bool reaches_exit(const ThrowingFunction* entry, const bool* skip, MirBlock** queue,
                         bool* seen) {
    int head = 0;
    int tail = 0;
    memset(seen, 0, (size_t)entry->func->block_count * sizeof(bool));
    queue[tail++] = entry->func->entry_block;
    seen[entry->func->entry_block->id] = true;
    while (head < tail) {
        const MirBlock* block = queue[head++];
        if (block == entry->exit) return true;
        for (int i = 0; i < block->succ_count; i++) {
            MirBlock* next = block->successors[i];
            if (seen[next->id] || (skip[block->id] && i == 0)) continue;
            seen[next->id] = true;
            queue[tail++] = next;
        }
    }
    return false;
}

/* The test becomes a plain branch. */
static void remove_test(CallTest* test) {
    MirBlock* block = test->block;
    MirBuilder b;
    for (MirInst* inst = test->call->next; inst; inst = inst->next) block->inst_count--;
    test->call->next = NULL;
    block->last = test->call;
    for (int i = 0; i < block->succ_count; i++)
        mir_block_remove_pred(block->successors[i], block);
    block->succ_count = 0;
    mir_builder_init(&b, test->func->parent, test->func);
    mir_builder_set_block(&b, block);
    mir_build_br(&b, test->next);
}

void mir_lower_prune_exceptions(MirLowerCtx* ctx) {
    MirExceptions* all = ctx->exceptions;
    bool any = false;
    bool changed = true;
    if (!all) return;

    /* Starts from "nothing throws" and adds functions until none is left. */
    while (changed) {
        changed = false;
        for (int i = 0; i < all->function_count; i++) {
            ThrowingFunction* entry = &all->functions[i];
            size_t blocks = (size_t)entry->func->block_count;
            bool* skip;
            bool* seen;
            MirBlock** queue;
            if (entry->throws) continue;
            skip = (bool*)calloc(blocks, sizeof(bool));
            seen = (bool*)calloc(blocks, sizeof(bool));
            queue = (MirBlock**)calloc(blocks, sizeof(MirBlock*));
            if (!skip || !seen || !queue) abort();
            for (int t = 0; t < all->test_count; t++)
                if (all->tests[t].func == entry->func &&
                    !call_throws(ctx, all->tests[t].call, any))
                    skip[all->tests[t].block->id] = true;
            entry->throws = reaches_exit(entry, skip, queue, seen);
            free(skip);
            free(seen);
            free(queue);
            if (entry->throws) any = changed = true;
        }
    }
    for (int i = 0; i < all->test_count; i++)
        if (!call_throws(ctx, all->tests[i].call, any)) remove_test(&all->tests[i]);
    for (MirFunction* f = ctx->module->func_list; f; f = f->next_func)
        mir_remove_unreachable_blocks(f);
}

/* ── The end of the program ──────────────────────────────────────────── */

void mir_lower_report_unhandled(MirLowerCtx* ctx) {
    MirExceptions* all = ctx->exceptions;
    MirBuilder* b = &ctx->builder;
    MirType* i64_ty = mir_type_i64(ctx->module);
    MirType* text = object_type(ctx);
    MirBlock* end_bb = mir_function_add_block(b->func, "unhandled.end");
    MirValueId id = load_id(ctx);
    for (int i = 0; i < all->class_count; i++) {
        MirBlock* report_bb;
        MirBlock* next_bb;
        MirValueId name;
        /* Only classes with objects can have been thrown. */
        if (!mir_module_has_class(ctx->module, all->classes[i].cls->name)) continue;
        report_bb = mir_function_add_block(b->func, "unhandled.report");
        next_bb = mir_function_add_block(b->func, "unhandled.next");
        mir_build_condbr(b, mir_build_cmp_eq(b, id, mir_build_const_int(b, i + 1, i64_ty)),
                         report_bb, next_bb);
        mir_builder_set_block(b, report_bb);
        name = mir_build_const_string(b, all->classes[i].cls->name);
        (void)mir_lower_runtime_call(ctx, "casprix_native_unhandled_exception",
                                     mir_type_void(ctx->module), &text, 1, &name);
        mir_build_arc_release(b, name);
        mir_build_br(b, end_bb);
        mir_builder_set_block(b, next_bb);
    }
    mir_build_br(b, end_bb);
    mir_builder_set_block(b, end_bb);
    mir_build_arc_release(b, take_exception(ctx));
}
