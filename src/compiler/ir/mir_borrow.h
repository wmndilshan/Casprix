/* Moves and borrows in MIR, for --safe-mode.
 *
 * It runs on the MIR that lowering made, before mem2reg: there a variable is still a
 * place that can be lent. Semantic analysis has checked the program already, with the
 * same analysis (middle/borrow_flow.h); this finds what lowering does differently.
 *
 * Errors:
 *   - a value is used, or moved again, after it was moved;
 *   - a place is lent exclusively while another borrow of it is still used;
 *   - a place changes or is moved while a borrow of it is still used;
 *   - a borrow is returned or stored in an object. */
#ifndef MIR_BORROW_H
#define MIR_BORROW_H

#include "mir.h"
#include <stdbool.h>

#define MIR_MAX_ERRORS   64

typedef enum {
    MIR_BERR_USE_AFTER_MOVE,
    MIR_BERR_DOUBLE_MOVE,
    MIR_BERR_BORROW_CONFLICT,
    MIR_BERR_MUT_ALIAS,         /* two &mut to the same place */
    MIR_BERR_BORROW_OUTLIVES
} MirBorrowErrorKind;

typedef struct {
    MirBorrowErrorKind kind;
    const char*        message;
    int                line;
    int                col;
    MirValueId         value;
    MirValueId         conflicting; /* the live borrow, or MIR_VALUE_NONE */
} MirBorrowError;

typedef struct {
    MirModule*     module;
    MirBorrowError errors[MIR_MAX_ERRORS]; /* the first ones */
    int            error_count;            /* of all */
} MirBorrowChecker;

void mir_borrow_init(MirBorrowChecker* bc, MirModule* module);
void mir_borrow_destroy(MirBorrowChecker* bc);

/* Both return the number of errors found. */
int mir_borrow_check_function(MirBorrowChecker* bc, MirFunction* func);
int mir_borrow_check_module(MirBorrowChecker* bc, MirModule* module);

void mir_borrow_print_errors(MirBorrowChecker* bc, FILE* out);

#endif /* MIR_BORROW_H */
