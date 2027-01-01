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
    int group_depth;    // Open ( and [
    int head_depth;     // group_depth of the condition being parsed, or -1
    const char* source; // Keep reference to source for manual extraction if needed
} Parser;

void init_parser(Parser* parser, Lexer* lexer);
Stmt** parse(Parser* parser, int* stmt_count);
void parser_destroy(Parser* parser);

/* True if a generic type `Result` turned up after types of that name had been
 * read with their built-in meaning. Everything has to be parsed again. */
bool parser_result_declared_late(void);

/* Adds the instances of generic declarations that all modules parsed so far
 * use. Call once, after the last module. False if an error was reported. */
bool parse_generic_instances(Stmt*** statements, int* stmt_count);

#endif // PARSER_H
