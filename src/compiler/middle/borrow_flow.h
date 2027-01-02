/* Which loans are live where: the part of borrow checking that does not depend
 * on how a program is represented. Semantic analysis describes a syntax tree with
 * it (borrow_check.c), and the MIR verifier a MIR function (mir_borrow.c).
 *
 * A program is a graph of blocks with operations on variables. A loan is made by
 * borrow_flow_loan and held by a variable; copies of the variable hold it too. It is
 * live as long as some variable that holds it can still be used on some path. Only
 * then an access to the lent place is a conflict. */
#ifndef BORROW_FLOW_H
#define BORROW_FLOW_H

#include <stdbool.h>

typedef enum {
    LOAN_SHARED, /* &x: the place does not change */
    LOAN_MUT,    /* &mut x: nobody else uses the place */
    LOAN_VIEW    /* a slice: the variable keeps its array, the elements may change */
} LoanKind;

typedef enum {
    ACCESS_READ,
    ACCESS_WRITE,
    ACCESS_MOVE,
    ACCESS_END, /* the variable goes out of scope */
    /* What the analysis finds out about holders rather than places. */
    ACCESS_BORROW,  /* a new loan, of kind `borrow` */
    ACCESS_ESCAPE,  /* the value goes where a borrow cannot follow */
    ACCESS_THROUGH  /* a write through the holder of a shared loan */
} AccessKind;

/* A variable and the way from it to what is meant: fields, as numbers the caller
 * chooses, and elements, as borrow_path_index or BORROW_PATH_ANY. */
#define BORROW_PATH_ANY (-1)
#define borrow_path_index(n) (-2 - (n))

typedef struct {
    int        var;
    const int* path;
    int        length;
} BorrowPlace;

/* Positions are the caller's numbers, for its messages. */
typedef struct {
    AccessKind access;
    LoanKind   borrow;  /* of the new loan, for ACCESS_BORROW */
    LoanKind   loan;    /* the live one */
    int        at;
    int        loan_at;
    int        place_var;
    int        loan_var; /* the variable that the live loan is of */
    int        holder;
} BorrowConflict;

typedef struct BorrowFlow BorrowFlow;

BorrowFlow* borrow_flow_new(void);
void borrow_flow_free(BorrowFlow* flow);

int  borrow_flow_var(BorrowFlow* flow);
/* The first block is where the program starts. */
int  borrow_flow_block(BorrowFlow* flow);
void borrow_flow_edge(BorrowFlow* flow, int from, int to);

/* Operations go to the end of `block`. */
void borrow_flow_use(BorrowFlow* flow, int block, int var);
void borrow_flow_kill(BorrowFlow* flow, int block, int var);
/* With `reborrow`, a copy of an exclusive borrow is a loan of the copied variable. */
void borrow_flow_copy(BorrowFlow* flow, int block, int to, int from, bool reborrow, int at);
/* What is only readable cannot be lent exclusively: that is ACCESS_THROUGH. */
void borrow_flow_loan(BorrowFlow* flow, int block, int to, LoanKind kind, BorrowPlace place, int at);
void borrow_flow_access(BorrowFlow* flow, int block, AccessKind kind, BorrowPlace place, int at);
void borrow_flow_escape(BorrowFlow* flow, int block, int var, int at);
void borrow_flow_write_through(BorrowFlow* flow, int block, int var, int at);

/* Reports at most one conflict for each operation, in the order of the blocks. */
typedef void (*BorrowReport)(void* context, const BorrowConflict* conflict);
int borrow_flow_solve(BorrowFlow* flow, BorrowReport report, void* context);

#endif
