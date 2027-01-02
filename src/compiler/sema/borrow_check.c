/* Describes a function body to the borrow analysis (middle/borrow_flow.h), and its
 * findings to the programmer. The rules are in docs/architecture/memory-safety.md.
 *
 * Borrowing variables own a share of an object, as all variables do, and a slice keeps its
 * array. What is checked here is not needed to keep memory valid; it keeps the promise that
 * what is lent does not change, and that a callee does not keep what it was lent. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compiler/middle/borrow_flow.h"
#include "compiler/sema/borrow_check.h"
#include "compiler/sema/sema_internal.h"
#include "compiler/sema/sema_strbuf.h"

enum { NOTHING = -1, MAX_PATH = 16 };

typedef enum {
    AT_USE, AT_ASSIGN, AT_NUMBER, AT_CHANGE, AT_APPEND, AT_MOVE, AT_DROP, AT_END, AT_BORROW,
    AT_RETURN, AT_STORE, AT_PASS, AT_CAPTURE, AT_THROW
} Event;

typedef struct {
    Event event;
    int   line;
    int   column;
    char* place; /* as written, or NULL */
} Position;

/* An entry of the hash table. */
typedef struct {
    const char* name;    /* borrowed from the tree, NULL for a free entry */
    int         outside; /* the variable it is where no local one has it, or NOTHING */
    int         local;   /* the innermost one in `names`, or NOTHING */
} Word;

typedef struct {
    int var;
    int word;
    int hidden; /* the one in `names` that this one hides, or NOTHING */
} Name;

/* What `break`, `continue` and `return` leave on their way. */
typedef struct Frame {
    bool  is_loop;
    int   break_to;
    int   continue_to;
    int   names;       /* visible outside the loop's body */
    int   finally;     /* the first block of the finally, or NOTHING */
    int*  exits;       /* where the finally leads to */
    int   exit_count;
    int   exit_capacity;
    struct Frame* outer;
} Frame;

typedef struct {
    BorrowFlow* flow;
    int         block;
    int         handler;  /* where an exception goes, or NOTHING */
    Frame*      frame;
    int         result;   /* the value of the match around, or NOTHING */

    Name*       names;    /* visible ones */
    int         name_count;
    int         name_capacity;
    Word*       words;    /* of everything that is named, fields too */
    int         word_count;
    int         word_capacity; /* a power of two */
    const char** var_names; /* by variable, NULL for values without a name */
    int         var_count;
    int         var_capacity;
    int*        declared; /* every local variable so far */
    int         declared_count;
    int         declared_capacity;
    Position*   positions;
    int         position_count;
    int         position_capacity;
    const Expr** lambdas; /* to check afterwards */
    int         lambda_count;
    int         lambda_capacity;
} Check;

#define APPEND(list, count, capacity) \
    (*((count) < (capacity) ? &(list)[(count)++] \
        : ((capacity) = (capacity) ? (capacity) * 2 : 16, \
           (list) = grow_list((void*)(list), (size_t)(capacity) * sizeof(*(list))), \
           &(list)[(count)++])))

static void* grow_list(void* list, size_t size) {
    list = realloc(list, size);
    if (!list) abort();
    return list;
}

/* ── Names and places ────────────────────────────────────────────────── */

static int new_var(Check* c, const char* name) {
    APPEND(c->var_names, c->var_count, c->var_capacity) = name;
    return borrow_flow_var(c->flow);
}

static int find_word(Check* c, const char* name) {
    uint32_t hash = 2166136261u;
    int at;
    for (const char* p = name; *p; p++) hash = (hash ^ (unsigned char)*p) * 16777619u;
    at = (int)(hash & (uint32_t)(c->word_capacity - 1));
    while (c->words[at].name && strcmp(c->words[at].name, name) != 0)
        at = (at + 1) & (c->word_capacity - 1);
    return at;
}

static int word_of(Check* c, const char* name) {
    int at;
    if (c->word_count * 2 >= c->word_capacity) {
        Word* old = c->words;
        const int count = c->word_capacity;
        c->word_capacity = count ? count * 2 : 64;
        c->words = calloc((size_t)c->word_capacity, sizeof(Word));
        if (!c->words) abort();
        for (int i = 0; i < count; i++) {
            if (!old[i].name) continue;
            at = find_word(c, old[i].name);
            c->words[at] = old[i];
            for (int n = old[i].local; n != NOTHING; n = c->names[n].hidden) c->names[n].word = at;
        }
        free(old);
    }
    at = find_word(c, name);
    if (!c->words[at].name) {
        const Word word = { name, NOTHING, NOTHING };
        c->words[at] = word;
        c->word_count++;
    }
    return at;
}

static int declare(Check* c, const char* name) {
    const int word = word_of(c, name);
    const Name entry = { new_var(c, name), word, c->words[word].local };
    c->words[word].local = c->name_count;
    APPEND(c->names, c->name_count, c->name_capacity) = entry;
    APPEND(c->declared, c->declared_count, c->declared_capacity) = entry.var;
    return entry.var;
}

/* The variable of a local name, or NOTHING. */
static int find_local(Check* c, const char* name) {
    const int word = word_of(c, name); /* may move `words` */
    const int local = c->words[word].local;
    return local == NOTHING ? NOTHING : c->names[local].var;
}

/* Module variables and the like exist without a declaration in the body. */
static int outside(Check* c, const char* name) {
    const int word = word_of(c, name);
    if (c->words[word].outside == NOTHING) c->words[word].outside = new_var(c, name);
    return c->words[word].outside;
}

static int var_of(Check* c, const char* name) {
    const int local = find_local(c, name);
    return local != NOTHING ? local : outside(c, name);
}

/* A variable and fields and elements of it. */
typedef struct {
    int    var;        /* NOTHING: a temporary value, which has no place */
    int    path[MAX_PATH];
    int    length;
    char   text[128];
} Place;

static BorrowPlace flow_place(const Place* place) {
    const BorrowPlace out = { place->var, place->path, place->length };
    return out;
}

static void extend(Place* place, int part, const char* text) {
    const size_t used = strlen(place->text);
    /* A prefix of the way covers more, which is the safe side. */
    if (place->length < MAX_PATH) place->path[place->length++] = part;
    snprintf(place->text + used, sizeof(place->text) - used, "%s", text);
}

static int position(Check* c, Event event, int line, int column, const char* place) {
    const Position at = { event, line, column, place ? strdup(place) : NULL };
    APPEND(c->positions, c->position_count, c->position_capacity) = at;
    return c->position_count - 1;
}

/* ── Emitting ────────────────────────────────────────────────────────── */

/* Inside of `try`, every call can be the last step before the handler. */
static void may_throw(Check* c) {
    int next;
    if (c->handler == NOTHING) return;
    next = borrow_flow_block(c->flow);
    borrow_flow_edge(c->flow, c->block, c->handler);
    borrow_flow_edge(c->flow, c->block, next);
    c->block = next;
}

static void emit_use(Check* c, int var) {
    if (var == NOTHING) return;
    borrow_flow_use(c->flow, c->block, var);
}

static void emit_access(Check* c, AccessKind kind, const Place* place, Event event, int line,
                        int column) {
    if (place->var == NOTHING) return;
    borrow_flow_access(c->flow, c->block, kind, flow_place(place),
                       position(c, event, line, column, place->text));
}

static void emit_end(Check* c, int var) {
    const Place place = { var, { 0 }, 0, "" };
    borrow_flow_access(c->flow, c->block, ACCESS_END, flow_place(&place),
                       position(c, AT_END, 0, 0, c->var_names[var]));
}

static int emit_loan(Check* c, LoanKind kind, const Place* place, const Expr* at) {
    const int holder = new_var(c, NULL);
    borrow_flow_loan(c->flow, c->block, holder, kind, flow_place(place),
                     position(c, AT_BORROW, at->line, at->column, place->text));
    return holder;
}

static void emit_escape(Check* c, int holder, Event event, const Expr* at) {
    if (holder == NOTHING) return;
    borrow_flow_escape(c->flow, c->block, holder,
                       position(c, event, at->line, at->column, c->var_names[holder]));
}

/* `var` gets the value of `holder`, or one that borrows nothing. */
static void emit_value(Check* c, int var, int holder, int line, int column) {
    if (holder == NOTHING) borrow_flow_kill(c->flow, c->block, var);
    else borrow_flow_copy(c->flow, c->block, var, holder, c->var_names[holder] != NULL,
                          position(c, AT_BORROW, line, column, c->var_names[holder]));
}

static void emit_end_of_names(Check* c, int from) {
    for (int i = c->name_count - 1; i >= from; i--) emit_end(c, c->names[i].var);
}

static void end_scope(Check* c, int names) {
    emit_end_of_names(c, names);
    while (c->name_count > names) {
        const Name* gone = &c->names[--c->name_count];
        c->words[gone->word].local = gone->hidden;
    }
}

/* ── Expressions ─────────────────────────────────────────────────────── */

/* The result is the variable that holds the loans of the value, or NOTHING. Whoever
 * does something with the value says so with emit_use and the like. */
static int expression(Check* c, const Expr* expr);
static void statement(Check* c, Stmt* stmt);
static int match(Check* c, const Stmt* stmt, bool has_value);

static bool is_range(const Expr* expr) {
    return expr && expr->type == EXPR_BINARY && (expr->as.binary.operator == TOKEN_RANGE ||
                                                 expr->as.binary.operator == TOKEN_RANGE_INCLUSIVE);
}

static bool is_borrow(const Expr* expr) {
    return expr->type == EXPR_UNARY && expr->as.unary.operator == TOKEN_BITAND;
}

/* Values of these types are references, so a copy is an alias. Others are copied. */
static bool is_reference(const Expr* expr) {
    switch (expr->data_type) {
        case TYPE_CLASS: case TYPE_STRUCT: case TYPE_STRING: case TYPE_STRBUF: case TYPE_ARRAY:
        case TYPE_FUNC: case TYPE_SLICE: case TYPE_REF: case TYPE_DYN:
            return true;
        default:
            return false;
    }
}

/* Evaluates what is inside of a place, but does not read the place itself. */
static Place place_of(Check* c, const Expr* expr) {
    Place place = { NOTHING, { 0 }, 0, "" };
    char text[80];
    int64_t index;
    switch (expr->type) {
        case EXPR_VARIABLE:
            if (!expr->as.variable.name) return place;
            place.var = var_of(c, expr->as.variable.name);
            snprintf(place.text, sizeof(place.text), "%s", expr->as.variable.name);
            return place;
        case EXPR_THIS:
            place.var = outside(c, "this");
            snprintf(place.text, sizeof(place.text), "this");
            return place;
        case EXPR_MEMBER_ACCESS:
            if (expr->as.member.is_method_call || !expr->as.member.object) break;
            place = place_of(c, expr->as.member.object);
            if (place.var == NOTHING) return place;
            snprintf(text, sizeof(text), ".%s", expr->as.member.member_name);
            extend(&place, outside(c, expr->as.member.member_name), text);
            return place;
        case EXPR_SUPER:
            if (expr->as.super_expr.is_method_call) break;
            place.var = outside(c, "this");
            snprintf(place.text, sizeof(place.text), "super.%s", expr->as.super_expr.member_name);
            place.path[place.length++] = outside(c, expr->as.super_expr.member_name);
            return place;
        case EXPR_STATIC_ACCESS:
            if (expr->as.static_access.is_method_call) break;
            place.var = outside(c, expr->as.static_access.class_name);
            snprintf(place.text, sizeof(place.text), "%s.%s", expr->as.static_access.class_name,
                     expr->as.static_access.member_name);
            place.path[place.length++] = outside(c, expr->as.static_access.member_name);
            return place;
        case EXPR_INDEX:
            if (is_range(expr->as.index.index)) break;
            place = place_of(c, expr->as.index.array);
            emit_use(c, expression(c, expr->as.index.index));
            if (place.var == NOTHING) return place;
            if (sema_literal_index(expr->as.index.index, &index) && index >= 0 && index < INT32_MAX - 2)
                extend(&place, borrow_path_index((int)index), "[...]");
            else
                extend(&place, BORROW_PATH_ANY, "[...]");
            return place;
        default:
            break;
    }
    emit_use(c, expression(c, expr));
    return place;
}

/* A field or element: the value is an object of its own, or a number. */
static int read_place(Check* c, const Expr* expr) {
    const Place place = place_of(c, expr);
    if (place.var == NOTHING) return NOTHING;
    emit_access(c, ACCESS_READ, &place, AT_USE, expr->line, expr->column);
    emit_use(c, place.var);
    return NOTHING;
}

static int variable(Check* c, const Expr* expr) {
    const Place place = place_of(c, expr);
    if (place.var == NOTHING) return NOTHING;
    if (expr->as.variable.is_move) {
        emit_access(c, ACCESS_MOVE, &place, AT_MOVE, expr->line, expr->column);
        return is_reference(expr) ? place.var : NOTHING;
    }
    emit_access(c, ACCESS_READ, &place, AT_USE, expr->line, expr->column);
    if (is_reference(expr)) return place.var;
    emit_use(c, place.var);
    return NOTHING;
}

static int borrow(Check* c, const Expr* expr) {
    const Place place = place_of(c, expr->as.unary.operand);
    const LoanKind kind = expr->as.unary.is_mut ? LOAN_MUT : LOAN_SHARED;
    if (place.var == NOTHING) return NOTHING;
    return emit_loan(c, kind, &place, expr);
}

static int slice(Check* c, const Expr* expr) {
    const Expr* array = expr->as.index.array;
    Place place;
    if (array->data_type == TYPE_SLICE) {
        const int holder = expression(c, array);
        emit_use(c, expression(c, expr->as.index.index));
        return holder;
    }
    place = place_of(c, array);
    emit_use(c, expression(c, expr->as.index.index));
    /* The slice keeps the array of a field, whatever the field gets. */
    while (array->type == EXPR_INDEX) array = array->as.index.array;
    if (place.var == NOTHING || array->type != EXPR_VARIABLE) return NOTHING;
    place.length = 0;
    return emit_loan(c, LOAN_VIEW, &place, expr);
}

static void store(Check* c, const Expr* value, Event event) {
    emit_escape(c, expression(c, value), event, value);
}

/* An argument that is only lent is a loan for the time of the call. */
static int argument(Check* c, const Expr* arg, OwnershipMode wanted) {
    int holder;
    if (wanted != OWNERSHIP_OWNED && arg->type == EXPR_VARIABLE && arg->as.variable.name &&
        !arg->as.variable.is_move && arg->data_type != TYPE_SLICE) {
        const Place place = place_of(c, arg);
        return emit_loan(c, wanted == OWNERSHIP_BORROW_MUT ? LOAN_MUT : LOAN_SHARED, &place, arg);
    }
    holder = expression(c, arg);
    if (wanted != OWNERSHIP_OWNED || arg->data_type == TYPE_SLICE) return holder;
    emit_escape(c, holder, AT_PASS, arg);
    return NOTHING;
}

/* `self` holds the receiver. What was lent is in use until the callee returns. */
static void arguments(Check* c, Expr** args, int count, int self) {
    int* lent = malloc(((size_t)count + 1) * sizeof(int));
    if (!lent) abort();
    for (int i = 0; i < count; i++)
        lent[i] = args[i] ? argument(c, args[i], args[i]->lent_as) : NOTHING;
    for (int i = 0; i < count; i++) emit_use(c, lent[i]);
    emit_use(c, self);
    may_throw(c);
    free(lent);
}

static void method_call(Check* c, const Expr* expr) {
    const MemberAccessExpr* call = &expr->as.member;
    const Place place = place_of(c, call->object);
    int self = NOTHING;
    if (call->object->data_type == TYPE_STRBUF) {
        /* The built-in methods copy what they get. */
        for (int i = 0; i < call->arg_count; i++) emit_use(c, expression(c, call->arguments[i]));
        if (place.var != NOTHING && sema_strbuf_method_mutates(call->member_name)) {
            Place content = place;
            extend(&content, BORROW_PATH_ANY, "");
            emit_access(c, ACCESS_WRITE, &content, AT_APPEND, expr->line, expr->column);
            borrow_flow_write_through(c->flow, c->block, place.var,
                                      position(c, AT_APPEND, expr->line, expr->column, place.text));
            return;
        }
    }
    if (place.var != NOTHING) self = emit_loan(c, LOAN_SHARED, &place, call->object);
    arguments(c, call->object->data_type == TYPE_STRBUF ? NULL : call->arguments,
              call->object->data_type == TYPE_STRBUF ? 0 : call->arg_count, self);
}

static void call(Check* c, const Expr* expr) {
    const CallExpr* made = &expr->as.call;
    const char* name = made->callee->type == EXPR_VARIABLE ? made->callee->as.variable.name : NULL;
    if (name && strcmp(name, "drop") == 0 && made->arg_count == 1) {
        const Place place = place_of(c, made->arguments[0]);
        emit_access(c, ACCESS_MOVE, &place, AT_DROP, expr->line, expr->column);
        return;
    }
    if (name && sema_is_strbuf_constructor(name) && find_local(c, name) == NOTHING) {
        for (int i = 0; i < made->arg_count; i++) emit_use(c, expression(c, made->arguments[i]));
        return;
    }
    if (!name || find_local(c, name) != NOTHING) emit_use(c, expression(c, made->callee));
    arguments(c, made->arguments, made->arg_count, NOTHING);
}

static int expression(Check* c, const Expr* expr) {
    if (!expr) return NOTHING;
    switch (expr->type) {
        case EXPR_VARIABLE:
            return variable(c, expr);
        case EXPR_UNARY:
            if (is_borrow(expr)) return borrow(c, expr);
            emit_use(c, expression(c, expr->as.unary.operand));
            return NOTHING;
        case EXPR_BINARY: {
            const CpxTokenType op = expr->as.binary.operator;
            emit_use(c, expression(c, expr->as.binary.left));
            if (op == TOKEN_AND || op == TOKEN_OR) {
                const int before = c->block;
                c->block = borrow_flow_block(c->flow);
                borrow_flow_edge(c->flow, before, c->block);
                emit_use(c, expression(c, expr->as.binary.right));
                {
                    const int after = borrow_flow_block(c->flow);
                    borrow_flow_edge(c->flow, before, after);
                    borrow_flow_edge(c->flow, c->block, after);
                    c->block = after;
                }
                return NOTHING;
            }
            emit_use(c, expression(c, expr->as.binary.right));
            return NOTHING;
        }
        case EXPR_CALL:
            call(c, expr);
            return NOTHING;
        case EXPR_MEMBER_ACCESS:
            if (!expr->as.member.is_method_call) return read_place(c, expr);
            method_call(c, expr);
            return NOTHING;
        case EXPR_STATIC_ACCESS:
            if (!expr->as.static_access.is_method_call) return read_place(c, expr);
            arguments(c, expr->as.static_access.arguments, expr->as.static_access.arg_count, NOTHING);
            return NOTHING;
        case EXPR_SUPER:
            if (!expr->as.super_expr.is_method_call) return read_place(c, expr);
            arguments(c, expr->as.super_expr.arguments, expr->as.super_expr.arg_count, NOTHING);
            return NOTHING;
        case EXPR_THIS:
            return read_place(c, expr);
        case EXPR_NEW:
            arguments(c, expr->as.new_expr.arguments, expr->as.new_expr.arg_count, NOTHING);
            return NOTHING;
        case EXPR_INDEX:
            return is_range(expr->as.index.index) ? slice(c, expr) : read_place(c, expr);
        case EXPR_ARRAY_LITERAL:
            for (int i = 0; i < expr->as.array_literal.element_count; i++)
                store(c, expr->as.array_literal.elements[i], AT_STORE);
            return NOTHING;
        case EXPR_AWAIT:
            emit_use(c, expression(c, expr->as.await_expr.expression));
            may_throw(c);
            return NOTHING;
        case EXPR_LAMBDA:
            for (int i = 0; i < expr->as.lambda.capture_count; i++) {
                const int captured = find_local(c, expr->as.lambda.captured_vars[i]);
                if (captured != NOTHING) emit_escape(c, captured, AT_CAPTURE, expr);
            }
            APPEND(c->lambdas, c->lambda_count, c->lambda_capacity) = expr;
            return NOTHING;
        case EXPR_MATCH:
            return match(c, expr->as.match, is_reference(expr));
        default:
            return NOTHING;
    }
}

/* ── Control flow ────────────────────────────────────────────────────── */

static int next_block(Check* c) {
    const int block = borrow_flow_block(c->flow);
    borrow_flow_edge(c->flow, c->block, block);
    return block;
}

static void declare_pattern(Check* c, const Expr* pattern, bool inside) {
    if (!pattern) return;
    if (pattern->type == EXPR_VARIABLE && inside && strcmp(pattern->as.variable.name, "_") != 0) {
        const int var = declare(c, pattern->as.variable.name);
        borrow_flow_kill(c->flow, c->block, var);
    } else if (pattern->type == EXPR_NEW) {
        for (int i = 0; i < pattern->as.new_expr.arg_count; i++)
            declare_pattern(c, pattern->as.new_expr.arguments[i], true);
    } else if (!inside) {
        emit_use(c, expression(c, pattern));
    }
}

static int match(Check* c, const Stmt* stmt, bool has_value) {
    const MatchStmt* m = &stmt->as.match_stmt;
    const int outer = c->result;
    const int result = has_value ? new_var(c, NULL) : NOTHING;
    const int names = c->name_count;
    int head, after;
    emit_use(c, expression(c, m->subject));
    head = c->block;
    after = borrow_flow_block(c->flow);
    for (int i = 0; i < m->arm_count; i++) {
        c->block = head;
        c->block = next_block(c);
        declare_pattern(c, m->arms[i].pattern, false);
        c->result = result;
        statement(c, m->arms[i].body);
        c->result = outer;
        end_scope(c, names);
        borrow_flow_edge(c->flow, c->block, after);
    }
    if (!m->is_exhaustive) borrow_flow_edge(c->flow, head, after);
    c->block = after;
    return result;
}

static void add_exit(Frame* frame, int to) {
    APPEND(frame->exits, frame->exit_count, frame->exit_capacity) = to;
}

/* Leaves everything up to `until`, through each finally on the way, for `to`. */
static void jump(Check* c, const Frame* until, int to) {
    Frame* last = NULL;
    for (Frame* f = c->frame; f && f != until; f = f->outer) {
        if (f->finally == NOTHING) continue;
        if (last) add_exit(last, f->finally);
        else borrow_flow_edge(c->flow, c->block, f->finally);
        last = f;
    }
    if (to != NOTHING) {
        if (last) add_exit(last, to);
        else borrow_flow_edge(c->flow, c->block, to);
    }
    c->block = borrow_flow_block(c->flow); /* what follows is never reached */
}

static void leave_round(Check* c, bool is_break) {
    const Frame* loop = c->frame;
    while (loop && !loop->is_loop) loop = loop->outer;
    if (!loop) return;
    emit_end_of_names(c, loop->names);
    jump(c, loop, is_break ? loop->break_to : loop->continue_to);
}

/* `fresh` is a variable that gets a new value in every round, or NOTHING. */
static void loop(Check* c, const Expr* condition, int fresh, Stmt* body, Stmt* step) {
    Frame frame = { 0 };
    const int head = next_block(c);
    c->block = head;
    frame.is_loop = true;
    frame.finally = NOTHING;
    frame.break_to = borrow_flow_block(c->flow);
    frame.continue_to = borrow_flow_block(c->flow);
    frame.names = c->name_count;
    frame.outer = c->frame;
    if (condition) emit_use(c, expression(c, condition));
    borrow_flow_edge(c->flow, c->block, frame.break_to);
    c->block = next_block(c);
    if (fresh != NOTHING) { /* the element of the previous round is gone */
        emit_end(c, fresh);
        borrow_flow_kill(c->flow, c->block, fresh);
    }
    c->frame = &frame;
    statement(c, body);
    c->frame = frame.outer;
    borrow_flow_edge(c->flow, c->block, frame.continue_to);
    c->block = frame.continue_to;
    statement(c, step);
    borrow_flow_edge(c->flow, c->block, head);
    c->block = frame.break_to;
}

static void try_statement(Check* c, const TryStmt* t) {
    Frame frame = { 0 };
    const int outer_handler = c->handler;
    const int after = borrow_flow_block(c->flow);
    const int landing = borrow_flow_block(c->flow);
    const int first = c->declared_count;
    int done, uncaught;
    frame.finally = t->finally_body ? borrow_flow_block(c->flow) : NOTHING;
    frame.outer = c->frame;
    done = t->finally_body ? frame.finally : after;
    uncaught = t->finally_body ? frame.finally : outer_handler;
    c->frame = &frame;

    c->handler = landing;
    statement(c, t->try_body);
    borrow_flow_edge(c->flow, c->block, done);

    c->handler = uncaught;
    c->block = landing;
    for (int i = first; i < c->declared_count; i++) emit_end(c, c->declared[i]);
    if (uncaught != NOTHING) borrow_flow_edge(c->flow, landing, uncaught);
    for (int i = 0; i < t->catch_count; i++) {
        const int names = c->name_count;
        c->block = landing;
        c->block = next_block(c);
        if (t->catches[i].exception_var)
            borrow_flow_kill(c->flow, c->block, declare(c, t->catches[i].exception_var));
        statement(c, t->catches[i].body);
        end_scope(c, names);
        borrow_flow_edge(c->flow, c->block, done);
    }

    c->frame = frame.outer;
    c->handler = outer_handler;
    if (t->finally_body) {
        c->block = frame.finally;
        statement(c, t->finally_body);
        borrow_flow_edge(c->flow, c->block, after);
        if (outer_handler != NOTHING) borrow_flow_edge(c->flow, c->block, outer_handler);
        for (int i = 0; i < frame.exit_count; i++)
            borrow_flow_edge(c->flow, c->block, frame.exits[i]);
        free(frame.exits);
    }
    c->block = after;
}

/* ── Statements ──────────────────────────────────────────────────────── */

static void assignment(Check* c, const Stmt* stmt) {
    const Expr* target = stmt->as.assignment.target;
    const Expr* value = stmt->as.assignment.value;
    Place place;
    int holder;
    if (!target) { /* the value of a match arm */
        holder = expression(c, value);
        if (c->result != NOTHING) emit_value(c, c->result, holder, value->line, value->column);
        else emit_use(c, holder);
        return;
    }
    place = place_of(c, target);
    holder = expression(c, value);
    if (target->type == EXPR_VARIABLE) {
        if (find_local(c, target->as.variable.name) != NOTHING) {
            /* A borrow of a number is its value, so this would not reach the number. */
            if (!is_reference(target) && holder == NOTHING)
                emit_escape(c, place.var, AT_NUMBER, target);
            emit_access(c, ACCESS_WRITE, &place, AT_ASSIGN, stmt->line, stmt->column);
            emit_value(c, place.var, holder, stmt->line, stmt->column);
            return;
        }
        /* A module variable is not the function's own. */
        emit_escape(c, holder, AT_STORE, value);
        emit_access(c, ACCESS_WRITE, &place, AT_ASSIGN, stmt->line, stmt->column);
        return;
    }
    emit_escape(c, holder, AT_STORE, value);
    if (place.var == NOTHING) return;
    emit_access(c, ACCESS_WRITE, &place, AT_ASSIGN, stmt->line, stmt->column);
    borrow_flow_write_through(c->flow, c->block, place.var,
                              position(c, AT_CHANGE, stmt->line, stmt->column, place.text));
}

static void statement(Check* c, Stmt* stmt) {
    if (!stmt) return;
    switch (stmt->type) {
        case STMT_DECLARATION:
        case STMT_CONST_DECL: {
            const DeclarationStmt* decl = &stmt->as.declaration;
            const int holder = expression(c, decl->initializer);
            emit_value(c, declare(c, decl->name), holder, stmt->line, stmt->column);
            break;
        }
        case STMT_ASSIGNMENT:
            assignment(c, stmt);
            break;
        case STMT_PRINT:
            emit_use(c, expression(c, stmt->as.print.expression));
            break;
        case STMT_EXPR:
            emit_use(c, expression(c, stmt->as.expr_stmt.expression));
            break;
        case STMT_IF: {
            int head, after;
            emit_use(c, expression(c, stmt->as.if_stmt.condition));
            head = c->block;
            after = borrow_flow_block(c->flow);
            c->block = next_block(c);
            statement(c, stmt->as.if_stmt.then_branch);
            borrow_flow_edge(c->flow, c->block, after);
            c->block = head;
            c->block = next_block(c);
            statement(c, stmt->as.if_stmt.else_branch);
            borrow_flow_edge(c->flow, c->block, after);
            c->block = after;
            break;
        }
        case STMT_WHILE:
            loop(c, stmt->as.while_stmt.condition, NOTHING, stmt->as.while_stmt.body, NULL);
            break;
        case STMT_FOR: {
            const int names = c->name_count;
            emit_use(c, expression(c, stmt->as.for_stmt.initializer));
            borrow_flow_kill(c->flow, c->block, declare(c, stmt->as.for_stmt.variable));
            loop(c, stmt->as.for_stmt.condition, NOTHING, stmt->as.for_stmt.body,
                 stmt->as.for_stmt.increment);
            end_scope(c, names);
            break;
        }
        case STMT_FOR_IN: {
            const int names = c->name_count;
            emit_use(c, expression(c, stmt->as.for_in_stmt.iterable));
            loop(c, NULL, declare(c, stmt->as.for_in_stmt.var_name), stmt->as.for_in_stmt.body, NULL);
            end_scope(c, names);
            break;
        }
        case STMT_BLOCK: {
            const int names = c->name_count;
            for (int i = 0; i < stmt->as.block.stmt_count; i++)
                statement(c, stmt->as.block.statements[i]);
            end_scope(c, names);
            break;
        }
        case STMT_RETURN:
            store(c, stmt->as.return_stmt.value, AT_RETURN);
            jump(c, NULL, NOTHING);
            break;
        case STMT_THROW:
            store(c, stmt->as.throw_stmt.value, AT_THROW);
            may_throw(c);
            jump(c, NULL, NOTHING);
            break;
        case STMT_BREAK:
        case STMT_CONTINUE:
            leave_round(c, stmt->type == STMT_BREAK);
            break;
        case STMT_MATCH:
            emit_use(c, match(c, stmt, false));
            break;
        case STMT_TRY:
            try_statement(c, &stmt->as.try_stmt);
            break;
        default:
            break;
    }
}

/* ── Messages ────────────────────────────────────────────────────────── */

static void report(void* context, const BorrowConflict* conflict) {
    Check* c = (Check*)context;
    const Position* at = &c->positions[conflict->at];
    const Position* loan = &c->positions[conflict->loan_at];
    const char* place = at->place ? at->place : "?";
    const char* holder = conflict->holder >= 0 ? c->var_names[conflict->holder] : NULL;
    const bool is_param = loan->line == 0;
    int line = at->line, column = at->column;
    char msg[400], where[160] = "";

    if (at->event == AT_NUMBER) {
        snprintf(msg, sizeof(msg), "Cannot assign to '%s': it borrows the number '%s', which would "
                 "not change", place, loan->place ? loan->place : "?");
        report_semantic_error(line, column, msg);
        return;
    }
    if (conflict->access == ACCESS_ESCAPE) {
        const char* text = at->event == AT_RETURN ? "Cannot return borrowed value"
            : at->event == AT_STORE   ? "Cannot store borrowed value"
            : at->event == AT_CAPTURE ? "Cannot capture borrowed value"
            : at->event == AT_THROW   ? "Cannot throw borrowed value"
                                      : "Cannot pass to an owning parameter the borrowed value";
        if (is_param) snprintf(where, sizeof(where), "the caller lent it");
        else snprintf(where, sizeof(where), "borrowed from '%s' at line %d", loan->place, loan->line);
        snprintf(msg, sizeof(msg), "%s%s%s%s (%s)", text, at->place ? " '" : "",
                 at->place ? at->place : "", at->place ? "'" : "", where);
        report_semantic_error(line, column, msg);
        return;
    }
    if (conflict->access == ACCESS_THROUGH) {
        snprintf(msg, sizeof(msg), at->event == AT_BORROW
                 ? "Cannot borrow '%s' mutably through an immutable borrow"
                 : "Cannot mutate '%s' through an immutable borrow", place);
        report_semantic_error(line, column, msg);
        return;
    }

    if (is_param) snprintf(where, sizeof(where), "lent by the caller");
    else if (holder) snprintf(where, sizeof(where), "borrowed at line %d, and '%s' is used later",
                              loan->line, holder);
    else snprintf(where, sizeof(where), "borrowed at line %d", loan->line);

    if (at->event == AT_END) {
        /* The end of a scope has no position of its own; the borrow has. */
        snprintf(msg, sizeof(msg), "'%s' does not live long enough: it is borrowed here, and %s%s%s "
                 "is used after the end of its scope", place, holder ? "'" : "",
                 holder ? holder : "the borrow", holder ? "'" : "");
        report_semantic_error(loan->line, loan->column, msg);
        return;
    }
    {
        const char* format = "Cannot use '%s' while mutably borrowed (%s)";
        if (at->event == AT_BORROW)
            format = conflict->borrow == LOAN_MUT
                ? "Cannot borrow '%s' mutably while borrowed (%s)"
                : "Cannot borrow '%s' immutably while mutably borrowed (%s)";
        else if (at->event == AT_MOVE) format = "Cannot move '%s' while borrowed (%s)";
        else if (at->event == AT_DROP) format = "Cannot drop '%s' while borrowed (%s)";
        else if (at->event == AT_APPEND) format = "Cannot mutate strbuf '%s' while borrowed (%s)";
        else if (at->event == AT_ASSIGN) format = "Cannot assign to '%s' while borrowed (%s)";
        snprintf(msg, sizeof(msg), format, place, where);
        report_semantic_error(line, column, msg);
    }
}

/* ── Bodies ──────────────────────────────────────────────────────────── */

/* The caller's variable is not visible here, so its loan can only leave the function. */
static void lend_parameters(Check* c, const Parameter* params, int count) {
    for (int i = 0; i < count; i++) {
        Place lender = { NOTHING, { 0 }, 0, "" };
        int var;
        if (!params[i].name) continue;
        var = declare(c, params[i].name);
        if (params[i].ownership == OWNERSHIP_OWNED) continue;
        lender.var = new_var(c, NULL);
        borrow_flow_loan(c->flow, c->block, var,
                         params[i].ownership == OWNERSHIP_BORROW_MUT ? LOAN_MUT : LOAN_SHARED,
                         flow_place(&lender), position(c, AT_BORROW, 0, 0, params[i].name));
    }
}

/* `value` is what the body of a short lambda returns, or a module variable gets. */
static void check_body(const Parameter* params, int param_count, const Expr* value,
                       Event event, Stmt* body) {
    Check c = { 0 };
    c.flow = borrow_flow_new();
    c.block = borrow_flow_block(c.flow);
    c.handler = NOTHING;
    c.result = NOTHING;
    lend_parameters(&c, params, param_count);
    store(&c, value, event);
    statement(&c, body);
    (void)borrow_flow_solve(c.flow, report, &c);

    borrow_flow_free(c.flow);
    for (int i = 0; i < c.position_count; i++) free(c.positions[i].place);
    free(c.positions);
    free(c.names);
    free(c.words);
    free((void*)c.var_names);
    free(c.declared);
    for (int i = 0; i < c.lambda_count; i++) {
        const LambdaExpr* lambda = &c.lambdas[i]->as.lambda;
        check_body(lambda->parameters, lambda->param_count, lambda->expr_body, AT_RETURN,
                   lambda->block_body);
    }
    free((void*)c.lambdas);
}

void sema_check_borrows(const Parameter* params, int param_count, Stmt* body) {
    check_body(params, param_count, NULL, AT_RETURN, body);
}

void sema_check_module_borrows(const Expr* initializer) {
    check_body(NULL, 0, initializer, AT_STORE, NULL);
}
