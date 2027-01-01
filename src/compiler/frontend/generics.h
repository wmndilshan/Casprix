/*
 * Generic functions, classes and enums.
 *
 * A generic declaration is a template: its source text is kept, and every
 * combination of type arguments that the program uses is parsed from that
 * text again with the parameters standing for the concrete types. The result
 * is an ordinary declaration with a name of its own, so nothing after the
 * parser has to know about type parameters.
 */
#ifndef CASPRIX_GENERICS_H
#define CASPRIX_GENERICS_H

#include "compiler/frontend/ast.h"
#include "compiler/frontend/lexer.h"

typedef struct {
    char* name;
    StmtType kind;       /* STMT_FUNCTION, STMT_CLASS or STMT_ENUM */
    char** params;
    int param_count;
    char* text;          /* what follows the type parameters */
    int line, column;    /* where `text` starts */
    int decl_line, decl_column;
    int file; /* source map id */
} GenericTemplate;

typedef struct {
    char* base;          /* the template it is made from */
    char* name;          /* its own name */
    char* spelling;      /* as in the source, e.g. "Pair<string, i32>" */
    TypeInfo** args;
    int arg_count;
    int line, column;    /* first use */
} GenericInstance;

/* Takes a copy of everything. `text` need not be terminated. */
void generics_add_template(const char* name, StmtType kind, const TypeParam* params,
                           int param_count, const char* text, size_t length,
                           const Token* first, int line, int column);

/* The type parameters of the template whose declaration is being parsed, or
 * NULL. Types that mention them have no instance of their own. */
void generics_set_open_params(const TypeParam* params, int count);

bool generics_is_open_param(const char* name);

/* The name of `base` with these arguments, to be freed by the caller, who
 * keeps `args`. NULL if they mention an open parameter. */
char* generics_request(const char* base, TypeInfo* const* args, int arg_count,
                       int line, int column);

/* The first use of a template, with that many arguments, that mentions an open
 * parameter. It makes no instance, but the number has to be right. */
typedef struct {
    char* base;
    int arg_count;
    int line, column, file;
} GenericOpenUse;
int generics_open_use_count(void);
const GenericOpenUse* generics_open_use(int index);

/* What the identifier stands for in the instance being parsed, or NULL. */
const TypeInfo* generics_bound_type(const Token* token);

/* For the instantiating parser: the requests in order of first use, and the
 * instance whose arguments are currently bound (-1 for none). */
int generics_instance_count(void);
const GenericInstance* generics_instance(int index);
const GenericTemplate* generics_find_template(const char* name);
void generics_bind(int index);

/* Forgets all templates and instances. */
void generics_reset(void);

#endif
