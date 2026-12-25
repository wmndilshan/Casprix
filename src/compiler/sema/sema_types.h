/* Building structured types from declarations. */
#ifndef SEMA_TYPES_H
#define SEMA_TYPES_H

#include "compiler/sema/semantic.h"

/* The type of a function with these parameters. Takes ownership of
 * `return_type`; the caller owns the result. */
TypeInfo* sema_function_type(const Parameter* params, int param_count, TypeInfo* return_type);

#endif
