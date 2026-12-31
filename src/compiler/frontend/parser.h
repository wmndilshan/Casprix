#ifndef PARSER_H
#define PARSER_H

#include "casprix/common.h"
#include "compiler/frontend/lexer.h"
#include "compiler/frontend/ast.h"

typedef struct {
    Lexer* lexer;
    Token current;
    Token previous;
    bool had_error;
    bool panic_mode;
    bool self_is_this;  // In a method that declares its receiver as `self`
    const char* source; // Keep reference to source for manual extraction if needed
} Parser;

void init_parser(Parser* parser, Lexer* lexer);
Stmt** parse(Parser* parser, int* stmt_count);
void parser_destroy(Parser* parser);

/* Adds the instances of generic declarations that all modules parsed so far
 * use. Call once, after the last module. False if an error was reported. */
bool parse_generic_instances(Stmt*** statements, int* stmt_count);

#endif // PARSER_H
