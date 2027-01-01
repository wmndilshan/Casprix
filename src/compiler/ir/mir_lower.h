/*
 * Casprix Compiler — AST → MIR Lowering Pass
 *
 * Transforms the high-level typed AST into SSA-form MIR.
 *
 * Strategy:
 *   - Variables become alloca + load/store (mem2reg promotion happens later).
 *   - Control flow (if/while/for/match) → basic blocks + branch instructions.
 *   - Closures → struct init (environment) + function pointer.
 *   - Method calls → virtual dispatch or direct call based on class info.
 *   - Ownership annotations preserved as MIR_BORROW / MIR_MOVE / MIR_DROP.
 *
 * This pass produces "pre-SSA" MIR: variables are in alloca form.
 * A subsequent mem2reg pass will promote to true SSA with phi nodes.
 */

#ifndef MIR_LOWER_H
#define MIR_LOWER_H

#include "mir.h"
#include "compiler/frontend/ast.h"
#include "compiler/sema/symtable.h"

/* ────────────────────────────────────────────────
 * Lowering context — tracks state during AST walk
 * ──────────────────────────────────────────────── */
/* Where break and continue go. It lives in the frame that lowers the loop. */
typedef struct MirLoop {
    MirBlock*       break_bb;
    MirBlock*       continue_bb;
    int             arc_depth;    /* ownership scope outside the loop body */
    struct MirHandler* handler;   /* the try statement around the loop */
    int             temp_base;    /* unnamed values owned outside the loop */
    struct MirLoop* outer;
} MirLoop;

typedef struct MirHandler MirHandler;
typedef struct MirExceptions MirExceptions;

/* What the current function does when an exception passes through it
 * (mir_lower_exceptions.c). */
typedef struct {
    MirHandler* handler;       /* the innermost try statement, or NULL */
    MirBlock*   exit;          /* returns to an unwinding caller; made on demand */
    int         owned_base;    /* the first entry of arc_owned that belongs to it */
    MirValueId* temps;         /* unnamed values the current expression owns */
    int         temp_count;
    int         temp_capacity;
} MirUnwind;

typedef struct {
    MirModule*      module;
    MirBuilder      builder;
    SymbolTable*    symtable;

    /* Where the match expression being lowered puts its value. */
    MirValueId      match_slot;
    MirType*        match_type;

    /* Variable name → alloca MirValueId mapping (per-function) */
    struct {
        const char*  name;
        MirValueId   alloca_id;
        MirValueId   slice_len_id;     /* companion i64 length slot for TYPE_SLICE */
        MirValueId   slice_owner_id;   /* slot owning the array a TYPE_SLICE points
                                        * into; NONE if a local variable owns it */
        MirType*     type;
        bool         has_array_elem_dt;
        DataType     array_elem_dt;    /* element type for packed heap array / slice */
    }*              var_map;
    int             var_map_count;
    int             var_map_capacity;

    /* Owned ARC slots by lexical scope (for DROP / RELEASE elaboration). */
    struct {
        MirValueId   alloca_id;
        int          scope_depth;
        MirBlock*    cleanup;      /* releases it while unwinding; made on demand */
    }*              arc_owned;
    int             arc_owned_count;
    int             arc_owned_capacity;
    int             arc_scope_depth;

    MirLoop*        loop;         /* the innermost loop, NULL outside of one */
    MirUnwind       unwind;
    MirExceptions*  exceptions;   /* NULL if the program never throws */

    /* True while lowering synthetic top-level entry statements. */
    bool            lowering_toplevel;
    const char**    managed_globals;      /* top-level variables that own a value */
    int             managed_global_count;

    /* Error tracking */
    int             error_count;
} MirLowerCtx;

/* ────────────────────────────────────────────────
 * Public API
 * ──────────────────────────────────────────────── */

/* Lower an entire program (array of top-level statements) into a MIR module. */
MirModule* mir_lower_program(Stmt** statements, int stmt_count,
                              SymbolTable* symtable, const char* module_name);

/* Lower a single function into the given module. */
MirFunction* mir_lower_function(MirLowerCtx* ctx, Stmt* func_stmt);

#endif /* MIR_LOWER_H */
