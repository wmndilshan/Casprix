/* Conflicts between borrows and other uses of the same variable. */
#ifndef BORROW_CHECK_H
#define BORROW_CHECK_H

#include "compiler/frontend/ast.h"

/* Checks a body whose expressions have been analyzed without errors. */
void sema_check_borrows(const Parameter* params, int param_count, Stmt* body);

void sema_check_module_borrows(const Expr* initializer);

#endif
