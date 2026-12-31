/* Classes: registering their declarations before any body is analyzed, and
 * the rules a subclass has to follow. */
#ifndef SEMA_CLASSES_H
#define SEMA_CLASSES_H

#include "compiler/sema/semantic.h"

/* Makes the class declared by statements[index] known, with its fields and
 * method signatures. A parent that is declared later in the program is
 * registered first: a subclass copies its field layout and method slots. */
void sema_register_class(SemanticAnalyzer* analyzer, Stmt** statements, int count, int index);

/* An override is called through the declaration it replaces, so it has to
 * accept the same arguments under the same ownership and return a value the
 * caller can use. Reports every method that does not. */
void sema_check_overrides(SymbolTable* symbols, ClassSymbol* class_sym, const Stmt* stmt);

/* Moves the methods and the trait of each impl block into its class. */
void sema_attach_impls(Stmt** statements, int count);

/* The class must have the methods of the traits that it implements. */
void sema_check_traits(SymbolTable* symbols, ClassSymbol* class_sym, const Stmt* stmt);

#endif
