/*
 * Casprix Compiler - Closure capture analysis
 */

#ifndef CLOSURE_H
#define CLOSURE_H

#include "compiler/frontend/ast.h"
#include "compiler/sema/symtable.h"
#include <stdbool.h>

// Capture mode
typedef enum {
    CAPTURE_BY_VALUE,     // Copy the value
    CAPTURE_BY_REFERENCE  // The body assigns the variable (legacy backend only)
} CaptureMode;

// Captured variable information
typedef struct {
    char* var_name;
    DataType type;
    char* class_name;      // For TYPE_CLASS
    CaptureMode mode;
    bool is_mutable;       // Assigned inside the lambda, directly or nested
} CapturedVar;

// Everything a lambda uses from the scopes around it
typedef struct {
    int lambda_id;         // Unique ID
    CapturedVar* variables;
    int count;
    bool captures_this;    // Uses the receiver of the enclosing method
} ClosureMeta;

// Restart lambda numbering for a new program
void init_closure_analyzer(void);

// Collect the free variables of a lambda. `enclosing` holds the bindings
// visible where the lambda is written. Includes what nested lambdas need.
ClosureMeta* analyze_closure(const LambdaExpr* lambda, SymbolTable* enclosing);

void free_closure_meta(ClosureMeta* meta);

#endif // CLOSURE_H
