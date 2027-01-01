#ifndef SEMANTIC_H
#define SEMANTIC_H

#include "casprix/common.h"
#include "compiler/frontend/ast.h"
#include "compiler/sema/symtable.h"

typedef struct {
    SymbolTable* symbols;
    int scope_depth;
    DataType current_function_return_type;
    const TypeInfo* current_return_type_info; // Declared full return type, may be NULL
    DataType* current_lambda_return_type;  // Pointer to active lambda's return_type for inference
    bool in_function;
    bool in_async_function;
    ClassSymbol* current_class;  // NULL when not in a class method
    MethodSymbol* current_method;  // NULL when not in a method
    int loop_depth;  // Track loop nesting for break/continue validation
    bool in_template; // In a generic function or class that nothing uses; its types are open
    Expr* match_value; // The innermost EXPR_MATCH whose arms are being analyzed
    bool in_finally; // Inside a finally block of the current function
    int alloc_scope_depth;  // Track nested alloc { ... } regions
    char** module_aliases;  // Import aliases available for qualified calls
    int module_alias_count;
    bool in_lvalue;  // True while analysing an assignment target
    bool mir_backend; /* False when compiling for the legacy AST backend */
    bool in_index_base; /* True while analysing the array of an index expression */
    struct SemaMemory* memory; /* Private to semantic analysis (sema_internal.h) */
} SemanticAnalyzer;

void init_semantic_analyzer(SemanticAnalyzer* analyzer);
void free_semantic_analyzer(SemanticAnalyzer* analyzer);

bool analyze_program(SemanticAnalyzer* analyzer, Stmt** statements, int count);

#endif // SEMANTIC_H
