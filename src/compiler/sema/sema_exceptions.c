/* The rules of throw, try, catch and finally.
 *
 *   - Only class instances are thrown. `catch (e: C)` takes C and its
 *     subclasses, `catch ()` takes everything, and the first clause that
 *     matches wins.
 *   - Any statement of a try block may be the one that throws. A clause can
 *     therefore only rely on what was initialized before the block, and must
 *     expect every move in the block to have happened.
 *   - finally runs however the statement is left, so return, break and
 *     continue cannot leave the finally block itself.
 *
 * docs/architecture/exceptions.md describes the feature as a whole. */
#include <stdio.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"

/* The state in which the paths that end normally meet. */
typedef struct {
    bool             reached;
    OwnStateSnapshot moves;   /* moved on any of them */
    InitFlagSnap     init;    /* initialized on all of them */
} JoinState;

/* Adds the current state to the join, unless `body` never ends normally. */
static void join_add(SemanticAnalyzer* analyzer, JoinState* join, const InitFlagSnap* before,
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

/* The legacy backend cannot unwind: it does not know what a frame owns. */
static bool backend_unwinds(const SemanticAnalyzer* analyzer, const Stmt* stmt) {
    if (analyzer->mir_backend) return true;
    report_semantic_error(stmt->line, stmt->column,
        "try and throw are not supported by the legacy backend; compile with --native");
    return false;
}

void sema_analyze_throw_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    Expr* value = stmt->as.throw_stmt.value;
    ClassSymbol* cls;
    if (!backend_unwinds(analyzer, stmt)) return;
    analyzer->symbols->uses_exceptions = true;
    if (!value) {
        report_semantic_error(stmt->line, stmt->column, "throw: missing value expression");
        return;
    }
    sema_analyze_expr(analyzer, value);
    if (value->data_type == TYPE_ERROR) return; /* already reported */
    cls = value->data_type == TYPE_CLASS && value->class_name
        ? lookup_class(analyzer->symbols, value->class_name) : NULL;
    if (!cls || cls->is_enum || !cls->decl) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Only an object of a class can be thrown, not %s",
                 value->class_name ? value->class_name : datatype_to_string(value->data_type));
        report_type_error(stmt->line, stmt->column, msg);
        return;
    }
    if (value->type == EXPR_VARIABLE) {
        const Symbol* symbol = lookup_symbol(analyzer->symbols, value->as.variable.name);
        if (symbol && symbol->kind == SYMBOL_PARAMETER &&
            symbol->param_ownership != OWNERSHIP_OWNED) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Cannot throw borrowed parameter '%s'", symbol->name);
            report_semantic_error(stmt->line, stmt->column, msg);
        }
    }
}

/* The class a clause catches, NULL for `catch ()` or after an error. */
static ClassSymbol* caught_class(SemanticAnalyzer* analyzer, const CatchClause* clause,
                                 int line, int column) {
    char msg[256];
    ClassSymbol* cls;
    if (!clause->exception_var) return NULL;
    if (!clause->exception_type) {
        snprintf(msg, sizeof(msg), "catch (%s) needs a type: write 'catch (%s: SomeClass)', "
                 "or 'catch ()' to catch everything", clause->exception_var,
                 clause->exception_var);
        report_semantic_error(line, column, msg);
        return NULL;
    }
    cls = lookup_class(analyzer->symbols, clause->exception_type);
    if (cls && !cls->is_enum && cls->decl) return cls;
    snprintf(msg, sizeof(msg), "catch: '%s' is not a class", clause->exception_type);
    report_semantic_error(line, column, msg);
    return NULL;
}

/* A clause after one that takes the same objects would never run. */
static void check_clause_reachable(SemanticAnalyzer* analyzer, const TryStmt* try_stmt, int index,
                                   ClassSymbol* cls, int line, int column) {
    for (int i = 0; i < index; i++) {
        const CatchClause* earlier = &try_stmt->catches[i];
        ClassSymbol* taken = earlier->exception_type
            ? lookup_class(analyzer->symbols, earlier->exception_type) : NULL;
        if (earlier->exception_var && (!taken || !cls)) continue;
        if (earlier->exception_var && cls != taken && !is_subclass_of(cls, taken)) continue;
        report_semantic_error(line, column,
            "This catch clause never runs: an earlier one takes the same exceptions");
        return;
    }
}

static void analyze_catch(SemanticAnalyzer* analyzer, const TryStmt* try_stmt, int index,
                          const Stmt* stmt) {
    CatchClause* clause = &try_stmt->catches[index];
    int line = clause->body ? clause->body->line : stmt->line;
    int column = clause->body ? clause->body->column : stmt->column;
    ClassSymbol* cls = caught_class(analyzer, clause, line, column);

    check_clause_reachable(analyzer, try_stmt, index, cls, line, column);
    enter_scope(analyzer->symbols, &analyzer->scope_depth);
    if (clause->exception_var &&
        add_symbol(analyzer->symbols, clause->exception_var, SYMBOL_VARIABLE, TYPE_CLASS,
                   analyzer->scope_depth)) {
        Symbol* symbol = lookup_symbol(analyzer->symbols, clause->exception_var);
        symbol->is_initialized = true;
        symbol->class_info = cls;
    }
    if (clause->body) sema_analyze_stmt(analyzer, clause->body);
    validate_scope_end(&analyzer->memory->ownership, analyzer->scope_depth);
    exit_scope(analyzer->symbols, &analyzer->scope_depth);
}

/* `possible` holds every move that may have happened when finally starts, and
 * `join` what is true when nothing was thrown. After the block, the second
 * one counts, together with what the block itself did. */
static void analyze_finally(SemanticAnalyzer* analyzer, Stmt* body, JoinState* join,
                            const InitFlagSnap* before, const OwnMoveState* possible) {
    OwnershipChecker* checker = &analyzer->memory->ownership;
    OwnMoveLog log;
    bool outer_finally = analyzer->in_finally;
    int outer_loops = analyzer->loop_depth;

    own_state_restore(checker, possible);
    sema_init_flags_restore(before);
    analyzer->in_finally = true;
    analyzer->loop_depth = 0;
    own_log_begin(checker, &log);
    sema_analyze_stmt(analyzer, body);
    own_log_end(checker, &log);
    analyzer->in_finally = outer_finally;
    analyzer->loop_depth = outer_loops;

    if (join->reached) {
        OwnStateSnapshot after;
        own_state_snapshot(checker, &after);
        own_state_merge_union(&log.moves, &join->moves);
        own_state_merge_intersect(&after, &log.moves);
        own_state_restore(checker, &after);
        own_state_free(&after);
        sema_init_flags_add(&join->init);
    }
    own_state_free(&log.moves);
}

void sema_analyze_try_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    TryStmt* t = &stmt->as.try_stmt;
    OwnershipChecker* checker = &analyzer->memory->ownership;
    OwnStateSnapshot thrown;     /* moves that may precede a catch clause */
    OwnStateSnapshot possible;   /* moves that may precede finally */
    InitFlagSnap before;
    OwnMoveLog log;
    JoinState join = { false, { NULL, 0, 0 }, { NULL, NULL, NULL, NULL, NULL, 0 } };

    if (!backend_unwinds(analyzer, stmt)) return;
    if (t->catch_count == 0 && !t->finally_body)
        report_semantic_error(stmt->line, stmt->column, "try needs a catch or finally block");

    own_state_snapshot(checker, &thrown);
    sema_init_flags_capture(analyzer->symbols, &before);

    own_log_begin(checker, &log);
    if (t->try_body) sema_analyze_stmt(analyzer, t->try_body);
    own_log_end(checker, &log);
    join_add(analyzer, &join, &before, t->try_body);
    own_state_merge_union(&thrown, &log.moves);
    own_state_free(&log.moves);

    own_state_copy(&possible, &thrown);
    for (int i = 0; i < t->catch_count; i++) {
        own_state_restore(checker, &thrown);
        sema_init_flags_restore(&before);
        own_log_begin(checker, &log);
        analyze_catch(analyzer, t, i, stmt);
        own_log_end(checker, &log);
        join_add(analyzer, &join, &before, t->catches[i].body);
        own_state_merge_union(&possible, &log.moves);
        own_state_free(&log.moves);
    }

    if (t->finally_body) {
        analyze_finally(analyzer, t->finally_body, &join, &before, &possible);
    } else if (join.reached) {
        own_state_restore(checker, &join.moves);
        sema_init_flags_restore(&join.init);
    }

    own_state_free(&thrown);
    own_state_free(&possible);
    own_state_free(&join.moves);
    sema_init_flags_free(&join.init);
    sema_init_flags_free(&before);
}
