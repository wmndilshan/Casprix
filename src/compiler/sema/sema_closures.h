/* Function values: which bindings hold a capturing closure, and where such a
 * closure may go. */
#ifndef SEMA_CLOSURES_H
#define SEMA_CLOSURES_H

#include "compiler/sema/semantic.h"

/* Record what a function-typed binding holds after `value` is stored in it.
 * The legacy backend selects the calling sequence from this record. */
void sema_clear_closure_info(Symbol* symbol);
void sema_bind_function_value(SemanticAnalyzer* analyzer, Symbol* symbol, const Expr* value);

/* True for a lambda with captures and for a variable that holds one. */
bool sema_is_capturing_closure(SemanticAnalyzer* analyzer, Expr* expr);

/* The legacy backend builds closures in the frame of the function that
 * evaluates them, with the addresses of the captured variables. Both checks
 * report an error and return false when such a closure would leave that frame
 * or outlive a captured variable. The MIR backends allocate closures on the
 * managed heap, so for them both always succeed. */
bool sema_check_closure_stays(SemanticAnalyzer* analyzer, Expr* value, const char* action);
bool sema_check_closure_assignment(SemanticAnalyzer* analyzer, const Symbol* target,
                                   Expr* value);

#endif
