/* Semantic rules for the built-in mutable string buffer (`strbuf`). */
#ifndef SEMA_STRBUF_H
#define SEMA_STRBUF_H

#include "compiler/sema/ownership_check.h"
#include "compiler/sema/semantic.h"

/* Constructors: strbuf_new(), strbuf_from(string), strbuf_with_cap(int). */
bool sema_is_strbuf_constructor(const char* name);

/* Both functions expect analyzed operands and set expr->data_type, to
 * TYPE_ERROR after a diagnostic. */
void sema_check_strbuf_constructor(SemanticAnalyzer* analyzer, Expr* expr);
void sema_check_strbuf_method(SemanticAnalyzer* analyzer, OwnershipChecker* ownership,
                              Expr* expr);

#endif
