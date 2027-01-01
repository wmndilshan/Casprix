/* What holds on every path: definite initialization, divergence and moves. */
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"

int sema_static_array_track_len(const Symbol* symbol) {
    if (!symbol || symbol->type != TYPE_STATIC_ARRAY) return 0;
    if (symbol->array_len < 1 || symbol->array_len > STATIC_ARRAY_TRACK_MAX) return 0;
    return symbol->array_len;
}

static int static_array_extra_bytes(const Symbol* symbol) {
    int n = sema_static_array_track_len(symbol);
    if (n <= 64) return 0;
    return (n - 64 + 7) / 8;
}

static uint64_t static_array_full_mask(int n) {
    if (n <= 0) return 0;
    if (n >= 64) return ~(uint64_t)0;
    return ((uint64_t)1 << n) - (uint64_t)1;
}

bool sema_static_array_elem_set(const Symbol* symbol, int index) {
    if (!symbol || index < 0 || index >= sema_static_array_track_len(symbol)) return false;
    if (index < 64)
        return (symbol->elem_init & ((uint64_t)1 << index)) != 0;
    if (!symbol->elem_extra) return false;
    int bit = index - 64;
    return (symbol->elem_extra[bit / 8] & (uint8_t)(1u << (bit % 8))) != 0;
}

void sema_static_array_mark_elem(Symbol* symbol, int index) {
    if (!symbol || index < 0 || index >= sema_static_array_track_len(symbol)) return;
    if (index < 64) {
        symbol->elem_init |= (uint64_t)1 << index;
        return;
    }
    if (!symbol->elem_extra) return;
    int bit = index - 64;
    symbol->elem_extra[bit / 8] |= (uint8_t)(1u << (bit % 8));
}

void sema_static_array_fill_elems(Symbol* symbol) {
    int n = sema_static_array_track_len(symbol);
    int bytes;
    int rem;
    if (n <= 0) return;
    symbol->elem_init = static_array_full_mask(n);
    bytes = static_array_extra_bytes(symbol);
    if (bytes <= 0 || !symbol->elem_extra) return;
    memset(symbol->elem_extra, 0xff, (size_t)bytes);
    rem = (n - 64) % 8;
    if (rem)
        symbol->elem_extra[bytes - 1] = (uint8_t)((1u << rem) - 1u);
}

bool sema_static_array_elems_complete(const Symbol* symbol) {
    int n = sema_static_array_track_len(symbol);
    if (n <= 0) return false;
    if ((symbol->elem_init & static_array_full_mask(n)) != static_array_full_mask(n))
        return false;
    for (int index = 64; index < n; index++) {
        if (!sema_static_array_elem_set(symbol, index)) return false;
    }
    return true;
}

bool sema_literal_index(const Expr* index, int64_t* out) {
    if (!index || index->type != EXPR_LITERAL || !out) return false;
    if (index->as.literal.type == TYPE_F32 || index->as.literal.type == TYPE_F64 ||
        index->as.literal.type == TYPE_BOOL || index->as.literal.type == TYPE_STRING ||
        index->as.literal.type == TYPE_CHAR)
        return false;
    *out = index->as.literal.value.int_value;
    return true;
}

void sema_init_flags_capture(SymbolTable* table, InitFlagSnap* snap) {
    snap->count = 0;
    snap->syms = NULL;
    snap->flags = NULL;
    snap->bits = NULL;
    snap->extra = NULL;
    snap->extra_n = NULL;
    if (!table || table->count <= 0) return;
    snap->syms = (Symbol**)malloc((size_t)table->count * sizeof(Symbol*));
    snap->flags = (bool*)malloc((size_t)table->count * sizeof(bool));
    snap->bits = (uint64_t*)malloc((size_t)table->count * sizeof(uint64_t));
    snap->extra = (uint8_t**)calloc((size_t)table->count, sizeof(uint8_t*));
    snap->extra_n = (int*)calloc((size_t)table->count, sizeof(int));
    if (!snap->syms || !snap->flags || !snap->bits || !snap->extra || !snap->extra_n) {
        free(snap->syms);
        free(snap->flags);
        free(snap->bits);
        free(snap->extra);
        free(snap->extra_n);
        snap->syms = NULL;
        snap->flags = NULL;
        snap->bits = NULL;
        snap->extra = NULL;
        snap->extra_n = NULL;
        return;
    }
    snap->count = table->count;
    for (int i = 0; i < table->count; i++) {
        Symbol* sym = table->symbols[i];
        int bytes = static_array_extra_bytes(sym);
        snap->syms[i] = sym;
        snap->flags[i] = sym->is_initialized;
        snap->bits[i] = sym->elem_init;
        snap->extra_n[i] = bytes;
        if (bytes > 0 && sym->elem_extra) {
            snap->extra[i] = (uint8_t*)malloc((size_t)bytes);
            if (!snap->extra[i]) {
                snap->extra_n[i] = 0;
                continue;
            }
            memcpy(snap->extra[i], sym->elem_extra, (size_t)bytes);
        }
    }
}

static void init_extra_restore_one(Symbol* sym, const uint8_t* bytes, int n) {
    int have = static_array_extra_bytes(sym);
    if (!sym || !sym->elem_extra || have <= 0 || !bytes || n <= 0) return;
    if (n > have) n = have;
    memcpy(sym->elem_extra, bytes, (size_t)n);
}

void sema_init_flags_restore(const InitFlagSnap* snap) {
    if (!snap) return;
    for (int i = 0; i < snap->count; i++) {
        if (!snap->syms[i]) continue;
        snap->syms[i]->is_initialized = snap->flags[i];
        snap->syms[i]->elem_init = snap->bits ? snap->bits[i] : 0;
        if (snap->extra && snap->extra_n)
            init_extra_restore_one(snap->syms[i], snap->extra[i], snap->extra_n[i]);
    }
}

void sema_init_flags_add(const InitFlagSnap* snap) {
    for (int i = 0; i < snap->count; i++) {
        Symbol* sym = snap->syms[i];
        if (!sym) continue;
        sym->is_initialized |= snap->flags[i];
        sym->elem_init |= snap->bits[i];
        if (!snap->extra[i] || !sym->elem_extra) continue;
        for (int b = 0; b < snap->extra_n[i]; b++) sym->elem_extra[b] |= snap->extra[i][b];
    }
}

/* `at` is the place of the symbol in the snapshot before the branch. A later
 * snapshot lists the same symbols, so it is almost always there too. */
static bool init_flags_lookup(const InitFlagSnap* snap, Symbol* sym, int at) {
    if (!snap || !sym) return false;
    if (at < snap->count && snap->syms[at] == sym) return snap->flags[at];
    for (int i = 0; i < snap->count; i++) {
        if (snap->syms[i] == sym) return snap->flags[i];
    }
    return false;
}

static uint64_t init_bits_lookup(const InitFlagSnap* snap, Symbol* sym, int at) {
    if (!snap || !sym || !snap->bits) return 0;
    if (at < snap->count && snap->syms[at] == sym) return snap->bits[at];
    for (int i = 0; i < snap->count; i++) {
        if (snap->syms[i] == sym) return snap->bits[i];
    }
    return 0;
}

void sema_init_flags_merge(const InitFlagSnap* pre,
                           const InitFlagSnap* then_s,
                           const InitFlagSnap* else_s,
                           bool has_else) {
    /* Walk the pre-split symbol set; locals declared inside a branch are
     * already out of scope when the join is reached. */
    for (int i = 0; i < pre->count; i++) {
        Symbol* sym = pre->syms[i];
        if (!sym) continue;
        if (pre->flags[i]) {
            sym->is_initialized = true;
            sym->elem_init = pre->bits ? pre->bits[i] : sym->elem_init;
            if (pre->extra && pre->extra_n)
                init_extra_restore_one(sym, pre->extra[i], pre->extra_n[i]);
            continue;
        }
        bool t = init_flags_lookup(then_s, sym, i);
        if (!has_else) {
            /* A write on only one side of a conditional is not definite. */
            sym->is_initialized = false;
            sym->elem_init = pre->bits ? pre->bits[i] : 0;
            if (pre->extra && pre->extra_n)
                init_extra_restore_one(sym, pre->extra[i], pre->extra_n[i]);
        } else {
            bool e = init_flags_lookup(else_s, sym, i);
            int bytes = static_array_extra_bytes(sym);
            sym->elem_init = init_bits_lookup(then_s, sym, i) & init_bits_lookup(else_s, sym, i);
            if (bytes > 0 && sym->elem_extra && then_s && else_s &&
                then_s->extra && else_s->extra) {
                const uint8_t* tb = NULL;
                const uint8_t* eb = NULL;
                for (int j = 0; j < then_s->count; j++) {
                    if (then_s->syms[j] == sym) tb = then_s->extra[j];
                }
                for (int j = 0; j < else_s->count; j++) {
                    if (else_s->syms[j] == sym) eb = else_s->extra[j];
                }
                if (tb && eb) {
                    for (int b = 0; b < bytes; b++)
                        sym->elem_extra[b] = (uint8_t)(tb[b] & eb[b]);
                } else {
                    memset(sym->elem_extra, 0, (size_t)bytes);
                }
            }
            sym->is_initialized = sema_static_array_track_len(sym) > 0
                ? sema_static_array_elems_complete(sym)
                : (t && e);
        }
    }
}

void sema_init_flags_free(InitFlagSnap* snap) {
    if (!snap) return;
    if (snap->extra) {
        for (int i = 0; i < snap->count; i++) free(snap->extra[i]);
    }
    free(snap->syms);
    free(snap->flags);
    free(snap->bits);
    free(snap->extra);
    free(snap->extra_n);
    snap->syms = NULL;
    snap->flags = NULL;
    snap->bits = NULL;
    snap->extra = NULL;
    snap->extra_n = NULL;
    snap->count = 0;
}

/* Conservative "does control flow definitely leave this statement without
 * falling through to the following statement?" — used so a branch that always
 * returns/throws/breaks/continues does not dilute a move-state merge at a join
 * point it cannot actually reach. Recurses through blocks (last stmt), if/else
 * (both sides), and match (all arms) so nested divergence is detected. */
bool sema_branch_diverges(Stmt* s) {
    if (!s) return false;
    switch (s->type) {
        case STMT_RETURN:
        case STMT_THROW:
        case STMT_BREAK:
        case STMT_CONTINUE:
            return true;
        case STMT_BLOCK: {
            BlockStmt* b = &s->as.block;
            for (int i = 0; i < b->stmt_count; i++) {
                if (b->statements[i] && sema_branch_diverges(b->statements[i])) return true;
            }
            return false;
        }
        case STMT_IF: {
            IfStmt* f = &s->as.if_stmt;
            /* Diverges only if BOTH sides diverge (and there is an else). */
            return f->else_branch &&
                   sema_branch_diverges(f->then_branch) &&
                   sema_branch_diverges(f->else_branch);
        }
        case STMT_MATCH: {
            MatchStmt* m = &s->as.match_stmt;
            if (m->arm_count == 0 || !m->is_exhaustive) return false;
            for (int i = 0; i < m->arm_count; i++) {
                if (!sema_branch_diverges(m->arms[i].body)) return false;
            }
            return true;
        }
        case STMT_TRY: {
            TryStmt* t = &s->as.try_stmt;
            if (sema_branch_diverges(t->finally_body)) return true;
            for (int i = 0; i < t->catch_count; i++)
                if (!sema_branch_diverges(t->catches[i].body)) return false;
            return sema_branch_diverges(t->try_body);
        }
        default:
            return false;
    }
}

void sema_join_add(SemanticAnalyzer* analyzer, SemaJoin* join, const InitFlagSnap* before,
                   Stmt* body) {
    OwnershipChecker* checker = &analyzer->memory->ownership;
    InitFlagSnap now;
    if (sema_branch_diverges(body)) return;
    if (!join->reached) {
        own_state_snapshot(checker, &join->moves);
        sema_init_flags_capture(analyzer->symbols, &join->init);
        join->reached = true;
        return;
    }
    own_state_merge_union(&join->moves, &checker->move_state);
    sema_init_flags_capture(analyzer->symbols, &now);
    sema_init_flags_merge(before, &join->init, &now, true);
    sema_init_flags_free(&now);
    sema_init_flags_free(&join->init);
    sema_init_flags_capture(analyzer->symbols, &join->init);
}

void sema_join_free(SemaJoin* join) {
    own_state_free(&join->moves);
    sema_init_flags_free(&join->init);
}

/* A body with a result must not have a path that reaches its end. */
void sema_require_return(const char* name, DataType return_type, Stmt* body,
                         int line, int column) {
    char msg[256];
    if (return_type == TYPE_VOID || return_type == TYPE_ERROR || !body ||
        sema_branch_diverges(body))
        return;
    snprintf(msg, sizeof(msg), "Function '%s' may complete without returning %s",
             name, datatype_to_string(return_type));
    report_type_error(line, column, msg);
}

static bool any_has_move(Expr** exprs, int count) {
    for (int i = 0; i < count; i++)
        if (sema_expr_has_move(exprs[i])) return true;
    return false;
}

bool sema_expr_has_move(Expr* e) {
    if (!e) return false;
    if (e->type == EXPR_VARIABLE && e->as.variable.is_move) return true;
    switch (e->type) {
        case EXPR_BINARY:
            return sema_expr_has_move(e->as.binary.left) || sema_expr_has_move(e->as.binary.right);
        case EXPR_UNARY:  return sema_expr_has_move(e->as.unary.operand);
        case EXPR_CALL:
            return (e->as.call.callee && e->as.call.callee->type == EXPR_VARIABLE &&
                    strcmp(e->as.call.callee->as.variable.name, "drop") == 0) ||
                   sema_expr_has_move(e->as.call.callee) ||
                   any_has_move(e->as.call.arguments, e->as.call.arg_count);
        case EXPR_NEW:
            return any_has_move(e->as.new_expr.arguments, e->as.new_expr.arg_count);
        case EXPR_SUPER:
            return any_has_move(e->as.super_expr.arguments, e->as.super_expr.arg_count);
        case EXPR_STATIC_ACCESS:
            return any_has_move(e->as.static_access.arguments, e->as.static_access.arg_count);
        case EXPR_MEMBER_ACCESS:
            return sema_expr_has_move(e->as.member.object) ||
                   any_has_move(e->as.member.arguments, e->as.member.arg_count);
        case EXPR_INDEX:
            return sema_expr_has_move(e->as.index.array) || sema_expr_has_move(e->as.index.index);
        case EXPR_AWAIT: return sema_expr_has_move(e->as.await_expr.expression);
        case EXPR_ARRAY_LITERAL:
            return any_has_move(e->as.array_literal.elements,
                                e->as.array_literal.element_count);
        case EXPR_MATCH: return sema_stmt_has_move(e->as.match);
        default: return false;
    }
}

/* True if `s` contains a `move x` expression anywhere in its subtree that
 * could move an outer variable across a loop back-edge. Cheap AST pre-scan so
 * loops with no moves skip the extra fixpoint pass entirely. */
bool sema_stmt_has_move(Stmt* s) {
    if (!s) return false;
    switch (s->type) {
        case STMT_DECLARATION:
        case STMT_CONST_DECL:   return sema_expr_has_move(s->as.declaration.initializer);
        case STMT_ASSIGNMENT:   return sema_expr_has_move(s->as.assignment.target) ||
                                       sema_expr_has_move(s->as.assignment.value);
        case STMT_PRINT:        return sema_expr_has_move(s->as.print.expression);
        case STMT_EXPR:         return sema_expr_has_move(s->as.expr_stmt.expression);
        case STMT_RETURN:       return sema_expr_has_move(s->as.return_stmt.value);
        case STMT_THROW:        return sema_expr_has_move(s->as.throw_stmt.value);
        case STMT_IF:
            return sema_expr_has_move(s->as.if_stmt.condition) ||
                   sema_stmt_has_move(s->as.if_stmt.then_branch) ||
                   sema_stmt_has_move(s->as.if_stmt.else_branch);
        case STMT_WHILE:
            return sema_expr_has_move(s->as.while_stmt.condition) ||
                   sema_stmt_has_move(s->as.while_stmt.body);
        case STMT_FOR:
            return sema_expr_has_move(s->as.for_stmt.initializer) ||
                   sema_expr_has_move(s->as.for_stmt.condition) ||
                   sema_stmt_has_move(s->as.for_stmt.increment) ||
                   sema_stmt_has_move(s->as.for_stmt.body);
        case STMT_FOR_IN:
            return sema_expr_has_move(s->as.for_in_stmt.iterable) ||
                   sema_stmt_has_move(s->as.for_in_stmt.body);
        case STMT_BLOCK:
            for (int i = 0; i < s->as.block.stmt_count; i++)
                if (sema_stmt_has_move(s->as.block.statements[i])) return true;
            return false;
        case STMT_MATCH:
            if (sema_expr_has_move(s->as.match_stmt.subject)) return true;
            for (int i = 0; i < s->as.match_stmt.arm_count; i++)
                if (sema_stmt_has_move(s->as.match_stmt.arms[i].body)) return true;
            return false;
        case STMT_TRY:
            for (int i = 0; i < s->as.try_stmt.catch_count; i++)
                if (sema_stmt_has_move(s->as.try_stmt.catches[i].body)) return true;
            return sema_stmt_has_move(s->as.try_stmt.try_body) ||
                   sema_stmt_has_move(s->as.try_stmt.finally_body);
        default: return false;
    }
}

void sema_leave_round(SemanticAnalyzer* analyzer, bool is_break) {
    SemaLoop* loop = analyzer->memory->loop;
    const OwnMoveState* now = &analyzer->memory->ownership.move_state;
    OwnStateSnapshot* out;
    if (!loop) return;
    if (is_break) loop->break_count++;
    else loop->continue_count++;
    out = is_break ? &loop->breaks : &loop->continues;
    own_state_merge_union(out, now);
    /* The variables of the body end here. */
    for (int i = out->count - 1; i >= 0; i--)
        if (out->entries[i].scope_depth > loop->scope_depth)
            out->entries[i] = out->entries[--out->count];
}

void sema_check_module_moves(SemanticAnalyzer* analyzer, int line, int column) {
    const OwnMoveState* now = &analyzer->memory->ownership.move_state;
    if (analyzer->memory->in_main || analyzer->memory->lambda_scope) return;
    for (int i = 0; i < now->count; i++) {
        char msg[256];
        if (!now->entries[i].moved || now->entries[i].scope_depth != 0) continue;
        snprintf(msg, sizeof(msg), "Module variable '%s' is still moved when the function ends "
                 "(moved at line %d); give it a new value first",
                 ((const Symbol*)now->entries[i].sym)->name, now->entries[i].move_line);
        report_semantic_error(line, column, msg);
    }
}
