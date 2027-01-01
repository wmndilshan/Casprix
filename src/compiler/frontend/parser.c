#include "compiler/frontend/parser.h"
#include "compiler/frontend/generics.h"
#include "support/error.h"
#include <limits.h>

static void advance(Parser* parser);
static bool check(Parser* parser, CpxTokenType type);
static bool match(Parser* parser, CpxTokenType type);
static void consume(Parser* parser, CpxTokenType type, const char* message);
static void synchronize(Parser* parser);
static void synchronize_block(Parser* parser);
static char* copy_identifier(Token* token);
static bool token_text_equals(Token* token, const char* text);
static Expr* error_expression(int line, int col);
static void report_unsupported_surface(Parser* parser, Token token, const char* message);

// Forward declarations
static Expr* expression(Parser* parser);
static Expr* unary(Parser* parser);
static Expr* primary(Parser* parser);
static Expr* match_expression(Parser* parser);
static Expr* postfix(Parser* parser);
static Expr* postfix_with_expr(Parser* parser, Expr* expr);
static Stmt* statement(Parser* parser);
static Stmt* declaration(Parser* parser);
static Stmt* include_statement(Parser* parser);
static Stmt* extern_declaration(Parser* parser);
static Expr* lambda_expression(Parser* parser);
static Stmt* block_statement(Parser* parser);
static Stmt* implicit_block_statement(Parser* parser, int line, int col);
static Stmt* trait_statement(Parser* parser);

void init_parser(Parser* parser, Lexer* lexer) {
    memset(parser, 0, sizeof(*parser)); /* advance() reads the current token */
    parser->lexer = lexer;
    parser->head_depth = -1;
    // Store source pointer for manual extraction if needed
    parser->source = lexer->start; // lexer->start points to source start
    advance(parser);
}

static void error_at(Parser* parser, Token* token, const char* message) {
    if (parser->panic_mode) return;
    parser->panic_mode = true;
    
    report_error(token->line, token->column, message);
    parser->had_error = true;
}

static void error_at_current(Parser* parser, const char* message) {
    error_at(parser, &parser->current, message);
}

static void advance(Parser* parser) {
    parser->previous = parser->current;
    if (parser->previous.type == TOKEN_LPAREN || parser->previous.type == TOKEN_LBRACKET)
        parser->group_depth++;
    else if (parser->previous.type == TOKEN_RPAREN || parser->previous.type == TOKEN_RBRACKET)
        parser->group_depth--;
    
    for (;;) {
        parser->current = scan_token(parser->lexer);
        if (parser->current.type != TOKEN_ERROR) break;
        
        error_at_current(parser, parser->current.start);
    }
}

static bool check(Parser* parser, CpxTokenType type) {
    return parser->current.type == type;
}

static bool match(Parser* parser, CpxTokenType type) {
    if (!check(parser, type)) return false;
    advance(parser);
    return true;
}

static void consume(Parser* parser, CpxTokenType type, const char* message) {
    if (parser->current.type == type) {
        advance(parser);
        return;
    }

    error_at_current(parser, message);
}

/* Close a generic type-argument or type-parameter list.
 *
 * The lexer greedily tokenizes ">>" as a single TOKEN_RSHIFT (the right-shift
 * operator), but in a nested generic such as `Array<MapEntry<K, V>>` the ">>"
 * is really two separate closing angle brackets. When a generic-close site
 * expects a single '>' and instead finds an RSHIFT, split it in place: consume
 * the logical first '>' and rewrite parser->current into a TOKEN_GREATER that
 * covers the remaining '>' so the enclosing generic level can close normally.
 * ">>>" (RSHIFT followed by GREATER) chains through this the same way.
 *
 * This is scoped to type-list parsing only; the real ">>" operator is handled
 * separately in shift() and never routes through here. */
static void consume_generic_close(Parser* parser, const char* message) {
    if (parser->current.type == TOKEN_GREATER) {
        advance(parser);
        return;
    }

    if (parser->current.type == TOKEN_RSHIFT) {
        /* Rewrite the pending ">>" token into a single ">" starting one column
         * later, without pulling a fresh token from the lexer. previous is set
         * so callers that inspect it after the close still see a '>'. */
        parser->previous = parser->current;
        parser->previous.type = TOKEN_GREATER;
        parser->previous.length = 1;

        parser->current.type = TOKEN_GREATER;
        parser->current.start += 1;
        parser->current.length = 1;
        parser->current.column += 1;
        return;
    }

    error_at_current(parser, message);
}

/* Skip a token that no part of the program will own. */
static void discard(Parser* parser) {
    if (parser->current.type == TOKEN_STRING) {
        free(parser->current.literal.string_value);
        parser->current.literal.string_value = NULL;
    }
    advance(parser);
}

static void synchronize(Parser* parser) {
    parser->panic_mode = false;
    
    // Guarantee progress by advancing at least once
    discard(parser);
    
    while (parser->current.type != TOKEN_EOF) {
        if (parser->previous.type == TOKEN_SEMICOLON) return;
        
        switch (parser->current.type) {
            case TOKEN_FUNC:
            case TOKEN_IF:
            case TOKEN_FOR:
            case TOKEN_WHILE:
            case TOKEN_PRINT:
            case TOKEN_RETURN:
                return;
            default:
                ; // Do nothing
        }
        
        discard(parser);
    }
}

static void synchronize_block(Parser* parser) {
    parser->panic_mode = false;
    
    // Guarantee progress by advancing at least once
    discard(parser);
    
    while (parser->current.type != TOKEN_EOF) {
        if (parser->current.type == TOKEN_RBRACE) return;
        if (parser->previous.type == TOKEN_SEMICOLON) return;
        
        switch (parser->current.type) {
            case TOKEN_FUNC:
            case TOKEN_LET:
            case TOKEN_MUT:
            case TOKEN_CONST:
            case TOKEN_IF:
            case TOKEN_WHILE:
            case TOKEN_FOR:
            case TOKEN_RETURN:
            case TOKEN_PRINT:
            case TOKEN_MATCH:
            case TOKEN_TRY:
            case TOKEN_THROW:
            case TOKEN_CLASS:
            case TOKEN_STRUCT:
            case TOKEN_ENUM_KW:
            case TOKEN_UNION_KW:
            case TOKEN_TRAIT:
            case TOKEN_IMPL:
            case TOKEN_EXTERN:
            case TOKEN_PUBLIC:
            case TOKEN_PRIVATE:
            case TOKEN_PROTECTED:
            case TOKEN_STATIC:
            case TOKEN_ABSTRACT:
                return;
            default:
                break;
        }
        
        discard(parser);
    }
}

static Token peek_next_token(Parser* parser) {
    Lexer peek_lexer;
    Token consumed;

    init_lexer(&peek_lexer, parser->current.start);
    consumed = scan_token(&peek_lexer);
    (void)consumed;
    return scan_token(&peek_lexer);
}

static void parse_dyn_trait_bounds(Parser* parser) {
    consume(parser, TOKEN_LBRACKET, "Expected '[' after 'dyn'");
    do {
        consume(parser, TOKEN_IDENTIFIER, "Expected trait name in dyn trait set");
    } while (match(parser, TOKEN_PLUS));
    consume(parser, TOKEN_RBRACKET, "Expected ']' after dyn trait set");
}

static Expr* error_expression(int line, int col) {
    LiteralExpr literal;
    memset(&literal, 0, sizeof(literal));
    literal.type = TYPE_ERROR;
    return create_literal_expr(literal, line, col);
}

static void report_unsupported_surface(Parser* parser, Token token, const char* message) {
    error_at(parser, &token, message);
    advance(parser);
}

// Check if current token is a type keyword (simple primitive)
static bool is_simple_type_token(CpxTokenType type) {
    switch (type) {
        case TOKEN_INT_TYPE:     case TOKEN_FLOAT_TYPE:
        case TOKEN_STRING_TYPE:  case TOKEN_BOOL_TYPE:
        case TOKEN_VOID_TYPE:    case TOKEN_CHAR_TYPE:
        case TOKEN_STRBUF_TYPE:  case TOKEN_RAWPTR_TYPE:
        case TOKEN_I8_TYPE:      case TOKEN_I16_TYPE:
        case TOKEN_I32_TYPE:     case TOKEN_I64_TYPE:
        case TOKEN_I128_TYPE:    case TOKEN_U8_TYPE:
        case TOKEN_U16_TYPE:     case TOKEN_U32_TYPE:
        case TOKEN_U64_TYPE:     case TOKEN_U128_TYPE:
        case TOKEN_F16_TYPE:     case TOKEN_F32_TYPE:
        case TOKEN_F64_TYPE:     case TOKEN_BF16_TYPE:
            return true;
        default:
            return false;
    }
}

// Map token to DataType for simple types
static DataType token_to_datatype(CpxTokenType type) {
    switch (type) {
        case TOKEN_INT_TYPE:     return TYPE_I32;
        case TOKEN_FLOAT_TYPE:   return TYPE_F64;
        case TOKEN_STRING_TYPE:  return TYPE_STRING;
        case TOKEN_BOOL_TYPE:    return TYPE_BOOL;
        case TOKEN_VOID_TYPE:    return TYPE_VOID;
        case TOKEN_CHAR_TYPE:    return TYPE_CHAR;
        case TOKEN_STRBUF_TYPE:  return TYPE_STRBUF;
        case TOKEN_RAWPTR_TYPE:  return TYPE_RAWPTR;
        case TOKEN_I8_TYPE:      return TYPE_I8;
        case TOKEN_I16_TYPE:     return TYPE_I16;
        case TOKEN_I32_TYPE:     return TYPE_I32;
        case TOKEN_I64_TYPE:     return TYPE_I64;
        case TOKEN_I128_TYPE:    return TYPE_I128;
        case TOKEN_U8_TYPE:      return TYPE_U8;
        case TOKEN_U16_TYPE:     return TYPE_U16;
        case TOKEN_U32_TYPE:     return TYPE_U32;
        case TOKEN_U64_TYPE:     return TYPE_U64;
        case TOKEN_U128_TYPE:    return TYPE_U128;
        case TOKEN_F16_TYPE:     return TYPE_F16;
        case TOKEN_F32_TYPE:     return TYPE_F32;
        case TOKEN_F64_TYPE:     return TYPE_F64;
        case TOKEN_BF16_TYPE:    return TYPE_BF16;
        default:                 return TYPE_ERROR;
    }
}

// Check if current token starts a parameterized type (array<T>, ptr<T>, etc.)
static bool is_parameterized_type_token(CpxTokenType type) {
    switch (type) {
        case TOKEN_ARRAY_TYPE:   case TOKEN_SLICE_TYPE:
        case TOKEN_PTR_TYPE:     case TOKEN_REF_TYPE:
        case TOKEN_TENSOR_TYPE:
            return true;
        default:
            return false;
    }
}

static bool token_text_equals(Token* token, const char* text) {
    size_t len;

    if (!token || !text || !token->start) return false;

    len = strlen(text);
    return token->length == (int)len && memcmp(token->start, text, len) == 0;
}

static bool is_constructor_name(const char* class_name, const char* method_name) {
    if (!class_name || !method_name) return false;
    return strcmp(method_name, class_name) == 0;
}

/* At '<': true for `<types>(`, `<types>.` and `<types> {`, as opposed to a comparison. */
static bool starts_type_arguments(Parser* parser) {
    Lexer ahead;
    int depth = 0;
    init_lexer(&ahead, parser->current.start);
    for (;;) {
        Token token = scan_token(&ahead);
        if (token.type == TOKEN_STRING) free(token.literal.string_value);
        switch (token.type) {
            case TOKEN_LESS: depth++; break;
            case TOKEN_GREATER: depth--; break;
            case TOKEN_RSHIFT: depth -= 2; break;
            case TOKEN_COMMA: case TOKEN_ARROW: case TOKEN_LPAREN: case TOKEN_RPAREN:
            case TOKEN_IDENTIFIER: break;
            default:
                if (!is_simple_type_token(token.type) && !is_parameterized_type_token(token.type))
                    return false;
        }
        if (depth <= 0) {
            /* A call, a static member or a literal of a generic class. */
            CpxTokenType next = scan_token(&ahead).type;
            return depth == 0 && (next == TOKEN_LPAREN || next == TOKEN_DOT || next == TOKEN_LBRACE);
        }
    }
}

static char* parse_type_arguments(Parser* parser, const char* name, int line, int col);

/* The expression for a name that was just read, with the type arguments that
 * may follow it: swap<int>(a, b), Cell<int>.count. Takes over `name`. */
/* After a name: true for `{ field:` and `{ }` on the same line. In front of a
 * block (`if x {`) a literal has to be in parentheses. */
static bool starts_struct_literal(Parser* parser) {
    Lexer ahead;
    Token first;
    if (!check(parser, TOKEN_LBRACE) || parser->current.line != parser->previous.line ||
        parser->group_depth == parser->head_depth)
        return false;
    init_lexer(&ahead, parser->current.start);
    scan_token(&ahead);
    first = scan_token(&ahead);
    if (first.type == TOKEN_STRING) free(first.literal.string_value);
    return first.type == TOKEN_RBRACE ||
           (first.type == TOKEN_IDENTIFIER && scan_token(&ahead).type == TOKEN_COLON);
}

/* Name { field: value, ... } */
static Expr* struct_literal(Parser* parser, char* name, int line, int col) {
    int capacity = 8;
    int count = 0;
    Expr** values = ALLOCATE(Expr*, capacity);
    char** names = ALLOCATE(char*, capacity);
    Expr* expr;

    advance(parser); /* { */
    while (check(parser, TOKEN_IDENTIFIER)) {
        if (count >= capacity) {
            int grown = GROW_CAPACITY(capacity);
            values = GROW_ARRAY(Expr*, values, capacity, grown);
            names = GROW_ARRAY(char*, names, capacity, grown);
            capacity = grown;
        }
        advance(parser);
        names[count] = copy_identifier(&parser->previous);
        consume(parser, TOKEN_COLON, "Expected ':' after field name");
        values[count++] = expression(parser);
        if (!match(parser, TOKEN_COMMA)) break;
    }
    consume(parser, TOKEN_RBRACE, "Expected 'field: value' or '}' in struct literal");
    expr = create_new_expr(name, values, count, line, col);
    expr->as.new_expr.field_names = names;
    return expr;
}

static Expr* parse_name_expression(Parser* parser, char* name, int line, int col) {
    if (check(parser, TOKEN_LESS) && starts_type_arguments(parser)) {
        char* instance = parse_type_arguments(parser, name, line, col);
        free(name);
        name = instance;
    }
    if (starts_struct_literal(parser)) return struct_literal(parser, name, line, col);
    if (parser->self_is_this && strcmp(name, "self") == 0) {
        free(name);
        return create_this_expr(NULL, line, col);
    }
    return create_variable_expr(name, line, col);
}

static Expr** parse_call_arguments(Parser* parser, int* out_count, const char* closing_message) {
    int capacity = 8;
    int count = 0;
    Expr** args = ALLOCATE(Expr*, capacity);

    if (!check(parser, TOKEN_RPAREN)) {
        do {
            if (count >= capacity) {
                capacity = GROW_CAPACITY(capacity);
                args = GROW_ARRAY(Expr*, args, count, capacity);
            }
            args[count++] = expression(parser);
        } while (match(parser, TOKEN_COMMA));
    }

    consume(parser, TOKEN_RPAREN, closing_message);
    *out_count = count;
    return args;
}

typedef enum {
    CLASS_FIELD_BINDING_LEGACY,
    CLASS_FIELD_BINDING_LET,
    CLASS_FIELD_BINDING_MUT,
    CLASS_FIELD_BINDING_CONST
} ClassFieldBindingKind;

static FieldDecl* append_class_field_slot(FieldDecl** fields, int* field_count, int* field_capacity) {
    if (*field_count >= *field_capacity) {
        *field_capacity = GROW_CAPACITY(*field_capacity);
        *fields = GROW_ARRAY(FieldDecl, *fields, *field_count, *field_capacity);
    }

    return &(*fields)[(*field_count)++];
}

static TypeInfo* take_pending_fn_type_info(void);

static void init_class_field_decl(FieldDecl* field, Token* name_token, DataType type,
                                  char* class_name, bool is_static, AccessModifier access,
                                  ClassFieldBindingKind binding_kind) {
    field->name = copy_identifier(name_token);
    field->type = type;
    field->class_name = class_name;
    field->type_info = take_pending_fn_type_info();
    field->default_value = NULL;
    field->is_const = binding_kind == CLASS_FIELD_BINDING_CONST;
    field->is_mutable = binding_kind == CLASS_FIELD_BINDING_MUT ||
                        binding_kind == CLASS_FIELD_BINDING_LEGACY;
    field->is_static = is_static;
    field->access = access;
    field->ownership = OWNERSHIP_OWNED;
}

// Forward declare parse_type_with_class for recursive use
static DataType parse_type_with_class(Parser* parser, char** out_class_name);

/* `Result<T, E>` is the type T with E thrown as an exception, unless the program
 * declares a generic type of that name. */
static bool g_builtin_result_used = false;
static bool g_result_is_declared = false;

static bool names_builtin_result(Parser* parser) {
    Lexer ahead;
    if (!token_text_equals(&parser->current, "Result")) return false;
    init_lexer(&ahead, parser->current.start);
    scan_token(&ahead);
    if (scan_token(&ahead).type != TOKEN_LESS || g_result_is_declared ||
        generics_find_template("Result"))
        return false;
    g_builtin_result_used = true;
    return true;
}

bool parser_result_declared_late(void) {
    if (!g_builtin_result_used || !generics_find_template("Result")) return false;
    g_result_is_declared = true;
    g_builtin_result_used = false;
    generics_reset();
    return true;
}

static DataType parse_result_success_type(Parser* parser) {
    advance(parser); /* Result */
    consume(parser, TOKEN_LESS, "Expected '<' after Result");
    char* success_class = NULL;
    DataType success = parse_type_with_class(parser, &success_class);
    free(success_class);
    consume(parser, TOKEN_COMMA, "Expected ',' between Result success and error types");
    char* error_class = NULL;
    (void)parse_type_with_class(parser, &error_class);
    free(error_class);
    consume_generic_close(parser, "Expected '>' after Result type arguments");
    return success;
}

/* Set whenever the type just parsed was a `lambda(...) -> R` function type, so
 * the caller (parameter/variable-decl parsing) can retain the inner arity for
 * arity checking of calls through that binding. Consumed via
 * take_pending_fn_type_info(); NULL when the last type was not a function type. */
static TypeInfo* g_pending_fn_type_info = NULL;

static void drop_pending_fn_type_info(void) {
    free_type_info(g_pending_fn_type_info);
    g_pending_fn_type_info = NULL;
}

static TypeInfo* take_pending_fn_type_info(void) {
    TypeInfo* ti = g_pending_fn_type_info;
    g_pending_fn_type_info = NULL;
    return ti;
}

/* Build a TypeInfo for a `lambda(P0, P1, ...) -> R` type. The opening `lambda`
 * identifier has already been consumed; parses `( ... )` and an optional
 * `-> R`. Class names and nested signatures are kept, so a call through the
 * type knows what it returns. */
static TypeInfo* parse_signature_type(Parser* parser) {
    char* class_name = NULL;
    DataType base = parse_type_with_class(parser, &class_name);
    TypeInfo* info = take_pending_fn_type_info();
    if (!info) info = create_type_info(base);
    if (class_name && !info->type_name) info->type_name = class_name;
    else free(class_name);
    return info;
}

static TypeInfo* parse_lambda_type_info(Parser* parser) {
    TypeInfo* info = create_type_info(TYPE_FUNC);
    int cap = 4;
    info->param_types = ALLOCATE(TypeInfo*, cap);
    info->param_count = 0;

    if (match(parser, TOKEN_LPAREN)) {
        while (!check(parser, TOKEN_RPAREN) && !check(parser, TOKEN_EOF)) {
            TypeInfo* param = parse_signature_type(parser);
            if (info->param_count >= cap) {
                cap *= 2;
                info->param_types = GROW_ARRAY(TypeInfo*, info->param_types,
                                               info->param_count, cap);
            }
            info->param_types[info->param_count++] = param;
            if (!match(parser, TOKEN_COMMA)) break;
        }
        consume(parser, TOKEN_RPAREN, "Expected ')' after lambda type parameters");
    }

    if (match(parser, TOKEN_ARROW)) {
        info->return_type = parse_signature_type(parser);
    } else {
        info->return_type = create_type_info(TYPE_VOID);
    }
    return info;
}

// Parse a generic type parameter: <T>
// Expects '<' already consumed or about to be consumed
static DataType parse_inner_type_param(Parser* parser, char** out_class_name) {
    consume(parser, TOKEN_LESS, "Expected '<' for type parameter");
    DataType inner = parse_type_with_class(parser, out_class_name);
    consume_generic_close(parser, "Expected '>' after type parameter");
    return inner;
}

/* `<A, B>` after `base`, with the '<' still to come. Returns the name of that
 * instance, to be freed by the caller. */
static char* parse_type_arguments(Parser* parser, const char* base, int line, int column) {
    static bool mentions_open = false; /* the type arguments read so far do, at any depth */
    const bool outer_mentions_open = mentions_open;
    TypeInfo* args[8];
    int count = 0;
    char* name;
    mentions_open = false;
    consume(parser, TOKEN_LESS, "Expected '<' before type arguments");
    do {
        TypeInfo* arg = parse_signature_type(parser);
        if (count < (int)(sizeof(args) / sizeof(args[0]))) {
            args[count++] = arg;
        } else {
            error_at_current(parser, "Too many type arguments");
            free_type_info(arg);
        }
    } while (match(parser, TOKEN_COMMA));
    consume_generic_close(parser, "Expected '>' after generic type arguments");
    /* Box<Box<T>>: the inner arguments have been read, and were open. */
    if (mentions_open && count > 0) args[0]->base = TYPE_ERROR;
    name = generics_request(base, args, count, line, column);
    mentions_open = outer_mentions_open || !name;
    for (int i = 0; i < count; i++) free_type_info(args[i]);
    return name ? name : strdup(base);
}

/* The name of a class, struct, enum or type parameter, with its arguments. */
static DataType parse_named_type(Parser* parser, char** out_class_name) {
    const TypeInfo* bound = generics_bound_type(&parser->current);
    const Token name = parser->current;
    char* base;

    advance(parser);
    if (bound) {
        if (bound->type_name) *out_class_name = strdup(bound->type_name);
        if (bound->element_type || bound->base == TYPE_FUNC)
            g_pending_fn_type_info = clone_type_info(bound);
        return bound->base;
    }
    base = copy_identifier(&parser->previous);
    if (generics_is_open_param(base)) {
        /* Only the instances of the template have a type here. */
        free(base);
        return TYPE_ERROR;
    }
    if (!check(parser, TOKEN_LESS)) {
        *out_class_name = base;
    } else if (strcmp(base, "Array") == 0) {
        /* Array<T> also says what the packed elements are. */
        TypeInfo* element;
        advance(parser);
        element = parse_signature_type(parser);
        consume_generic_close(parser, "Expected '>' after generic type arguments");
        g_pending_fn_type_info = create_named_type(TYPE_CLASS, base);
        g_pending_fn_type_info->element_type = element;
        *out_class_name = base;
    } else {
        *out_class_name = parse_type_arguments(parser, base, name.line, name.column);
        drop_pending_fn_type_info();
        free(base);
    }
    return TYPE_CLASS;
}

static DataType parameterized_type_base(CpxTokenType token) {
    switch (token) {
        case TOKEN_ARRAY_TYPE:  return TYPE_ARRAY;
        case TOKEN_SLICE_TYPE:  return TYPE_SLICE;
        case TOKEN_PTR_TYPE:    return TYPE_PTR;
        case TOKEN_REF_TYPE:    return TYPE_REF;
        case TOKEN_TENSOR_TYPE: return TYPE_TENSOR;
        default:                return TYPE_ERROR;
    }
}

/* After '[': a slice [T] or a stack array [T; N]. */
static DataType parse_bracket_type(Parser* parser) {
    char* class_name = NULL;
    DataType base = parse_type_with_class(parser, &class_name);
    TypeInfo* element = take_pending_fn_type_info();
    if (!element) element = create_type_info(base);
    if (class_name && !element->type_name) element->type_name = class_name;
    else free(class_name);
    if (match(parser, TOKEN_RBRACKET)) {
        g_pending_fn_type_info = create_parameterized_type(TYPE_SLICE, element);
        return TYPE_SLICE;
    }
    consume(parser, TOKEN_SEMICOLON, "Expected ';' or ']' in array type");
    consume(parser, TOKEN_INTEGER, "Expected array size");
    int static_size = (int)parser->previous.literal.int_value;
    consume(parser, TOKEN_RBRACKET, "Expected ']' after array type");
    g_pending_fn_type_info = create_static_array_type(element, static_size);
    return TYPE_STATIC_ARRAY;
}

static DataType parse_type(Parser* parser) {
    drop_pending_fn_type_info();  /* only some branches below set this */
    // Borrow types: &T (immutable borrow), &mut T (mutable borrow)
    if (match(parser, TOKEN_BITAND)) {
        if (match(parser, TOKEN_MUT)) {
            // &mut T — parse inner type but return as reference
            // (ownership tracked separately via Parameter.ownership)
            parse_type(parser);  // consume inner type
            return TYPE_REF;    // uses REF as carrier; ownership = BORROW_MUT
        }
        // &T — immutable borrow
        parse_type(parser);
        return TYPE_REF;        // ownership = BORROW
    }

    // Simple primitive types
    if (is_simple_type_token(parser->current.type)) {
        advance(parser);
        return token_to_datatype(parser->previous.type);
    }

    // Parameterized types: array<T>, slice<T>, ptr<T>, ref<T>, tensor<T>
    if (is_parameterized_type_token(parser->current.type)) {
        CpxTokenType param_token = parser->current.type;
        advance(parser);

        // Parse inner type parameter
        if (check(parser, TOKEN_LESS)) {
            char* inner_class = NULL;
            DataType inner = parse_inner_type_param(parser, &inner_class);
            TypeInfo* inner_info = take_pending_fn_type_info();
            if (!inner_info) inner_info = create_type_info(inner);
            if (inner_class && !inner_info->type_name) inner_info->type_name = inner_class;
            else free(inner_class);
            DataType base = parameterized_type_base(param_token);
            if (base != TYPE_ERROR)
                g_pending_fn_type_info = create_parameterized_type(base, inner_info);
            else
                free_type_info(inner_info);
        }

        return parameterized_type_base(param_token);
    }

    if (match(parser, TOKEN_LBRACKET)) return parse_bracket_type(parser);

    // Check for SIMD vector/matrix types (vec2, vec4, mat3, etc. as identifiers)
    if (check(parser, TOKEN_IDENTIFIER)) {
        const char* name = parser->current.start;
        int len = parser->current.length;

        if (names_builtin_result(parser)) {
            return parse_result_success_type(parser);
        }

        if (token_text_equals(&parser->current, "dyn")) {
            advance(parser);
            if (check(parser, TOKEN_LBRACKET)) {
                parse_dyn_trait_bounds(parser);
            }
            return TYPE_DYN;
        }

        if (token_text_equals(&parser->current, "Int")) {
            advance(parser);
            return TYPE_I32;
        }
        if (token_text_equals(&parser->current, "Float")) {
            advance(parser);
            return TYPE_F64;
        }
        if (token_text_equals(&parser->current, "String")) {
            advance(parser);
            return TYPE_STRING;
        }
        if (token_text_equals(&parser->current, "Bool")) {
            advance(parser);
            return TYPE_BOOL;
        }
        if (token_text_equals(&parser->current, "Void")) {
            advance(parser);
            return TYPE_VOID;
        }
        if (token_text_equals(&parser->current, "lambda")) {
            advance(parser);
            g_pending_fn_type_info = parse_lambda_type_info(parser);
            return TYPE_FUNC;
        }
        if (token_text_equals(&parser->current, "Tuple")) {
            error_at_current(parser, "Tuple types are not implemented");
            advance(parser);
            if (check(parser, TOKEN_LESS)) {
                advance(parser);
                do {
                    char* tuple_arg_class = NULL;
                    parse_type_with_class(parser, &tuple_arg_class);
                    free(tuple_arg_class);
                } while (match(parser, TOKEN_COMMA));
                consume_generic_close(parser, "Expected '>' after tuple type arguments");
            }
            return TYPE_ERROR;
        }

        // vec2, vec3, vec4, vec8, vec16
        if (len >= 4 && len <= 5 && name[0] == 'v' && name[1] == 'e' && name[2] == 'c') {
            advance(parser);
            if (check(parser, TOKEN_LESS)) {
                char* inner_class = NULL;
                DataType inner = parse_inner_type_param(parser, &inner_class);
                if (inner_class) free(inner_class);
                (void)inner;
            }
            return TYPE_VEC;
        }

        // mat2, mat3, mat4
        if (len == 4 && name[0] == 'm' && name[1] == 'a' && name[2] == 't') {
            advance(parser);
            if (check(parser, TOKEN_LESS)) {
                char* inner_class = NULL;
                DataType inner = parse_inner_type_param(parser, &inner_class);
                if (inner_class) free(inner_class);
                (void)inner;
            }
            return TYPE_MAT;
        }

        // Regular class/struct/enum name, optionally with generic arguments.
        char* class_name = NULL;
        DataType named = parse_named_type(parser, &class_name);
        free(class_name);
        return named;
    }

    error_at_current(parser, "Expected type name");
    return TYPE_ERROR;
}

// Parse type and return class name if it's a class/named type
static DataType parse_type_with_class(Parser* parser, char** out_class_name) {
    *out_class_name = NULL;
    drop_pending_fn_type_info();  /* only some branches below set this */

    // Borrow types: &T (immutable borrow), &mut T (mutable borrow)
    if (match(parser, TOKEN_BITAND)) {
        bool is_mut = match(parser, TOKEN_MUT);
        DataType inner = parse_type_with_class(parser, out_class_name);
        (void)inner;
        (void)is_mut;
        // The caller must check if & or &mut was used;
        // for now we mark via ownership on the Parameter struct.
        // Return the inner type — ownership annotation is on the param/decl.
        return inner;
    }

    // Simple primitive types
    if (is_simple_type_token(parser->current.type)) {
        advance(parser);
        return token_to_datatype(parser->previous.type);
    }

    // Parameterized types: array<T>, slice<T>, ptr<T>, ref<T>, tensor<T>
    if (is_parameterized_type_token(parser->current.type)) {
        CpxTokenType param_token = parser->current.type;
        advance(parser);

        if (check(parser, TOKEN_LESS)) {
            char* inner_class = NULL;
            DataType inner = parse_inner_type_param(parser, &inner_class);
            TypeInfo* inner_info = take_pending_fn_type_info();
            if (!inner_info) inner_info = create_type_info(inner);
            if (inner_class && !inner_info->type_name) inner_info->type_name = inner_class;
            else free(inner_class);
            DataType base = parameterized_type_base(param_token);
            if (base != TYPE_ERROR)
                g_pending_fn_type_info = create_parameterized_type(base, inner_info);
            else
                free_type_info(inner_info);
        }

        return parameterized_type_base(param_token);
    }

    if (match(parser, TOKEN_LBRACKET)) return parse_bracket_type(parser);

    // Check for SIMD vector/matrix types as identifiers
    if (check(parser, TOKEN_IDENTIFIER)) {
        const char* name = parser->current.start;
        int len = parser->current.length;

        if (names_builtin_result(parser)) {
            return parse_result_success_type(parser);
        }

        if (token_text_equals(&parser->current, "dyn")) {
            advance(parser);
            if (check(parser, TOKEN_LBRACKET)) {
                parse_dyn_trait_bounds(parser);
            }
            return TYPE_DYN;
        }

        if (token_text_equals(&parser->current, "Int")) {
            advance(parser);
            return TYPE_I32;
        }
        if (token_text_equals(&parser->current, "Float")) {
            advance(parser);
            return TYPE_F64;
        }
        if (token_text_equals(&parser->current, "String")) {
            advance(parser);
            return TYPE_STRING;
        }
        if (token_text_equals(&parser->current, "Bool")) {
            advance(parser);
            return TYPE_BOOL;
        }
        if (token_text_equals(&parser->current, "Void")) {
            advance(parser);
            return TYPE_VOID;
        }
        if (token_text_equals(&parser->current, "lambda")) {
            advance(parser);
            g_pending_fn_type_info = parse_lambda_type_info(parser);
            return TYPE_FUNC;
        }
        if (token_text_equals(&parser->current, "Tuple")) {
            error_at_current(parser, "Tuple types are not implemented");
            advance(parser);
            if (check(parser, TOKEN_LESS)) {
                advance(parser);
                do {
                    char* tuple_arg_class = NULL;
                    parse_type_with_class(parser, &tuple_arg_class);
                    free(tuple_arg_class);
                } while (match(parser, TOKEN_COMMA));
                consume_generic_close(parser, "Expected '>' after tuple type arguments");
            }
            return TYPE_ERROR;
        }

        // vec2, vec3, vec4, vec8, vec16
        if (len >= 4 && len <= 5 && name[0] == 'v' && name[1] == 'e' && name[2] == 'c') {
            advance(parser);
            if (check(parser, TOKEN_LESS)) {
                char* inner_class = NULL;
                DataType inner = parse_inner_type_param(parser, &inner_class);
                if (inner_class) free(inner_class);
                (void)inner;
            }
            return TYPE_VEC;
        }

        // mat2, mat3, mat4
        if (len == 4 && name[0] == 'm' && name[1] == 'a' && name[2] == 't') {
            advance(parser);
            if (check(parser, TOKEN_LESS)) {
                char* inner_class = NULL;
                DataType inner = parse_inner_type_param(parser, &inner_class);
                if (inner_class) free(inner_class);
                (void)inner;
            }
            return TYPE_MAT;
        }

        // Regular class/struct/enum type name, optionally with generic arguments.
        return parse_named_type(parser, out_class_name);
    }

    error_at_current(parser, "Expected type name");
    return TYPE_ERROR;
}

static DataType parse_parameter_type(Parser* parser, char** out_class_name,
                                     OwnershipMode* out_ownership) {
    *out_ownership = OWNERSHIP_OWNED;
    if (match(parser, TOKEN_BITAND)) {
        *out_ownership = match(parser, TOKEN_MUT)
            ? OWNERSHIP_BORROW_MUT : OWNERSHIP_BORROW;
    }
    return parse_type_with_class(parser, out_class_name);
}

static char* copy_identifier(Token* token) {
    char* name = ALLOCATE(char, token->length + 1);
    memcpy(name, token->start, token->length);
    name[token->length] = '\0';
    return name;
}

// Lambda expression parsing: |x: Int, y: Int| => x + y  or  |x: Int| -> Int { ... }
// Parse generic type parameters: <T>, <K, V>, <T: Comparable>
static TypeParam* parse_type_params(Parser* parser, int* out_count) {
    int capacity = 4;
    int count = 0;
    TypeParam* params = ALLOCATE(TypeParam, capacity);

    do {
        if (count >= capacity) {
            capacity = GROW_CAPACITY(capacity);
            params = GROW_ARRAY(TypeParam, params, count, capacity);
        }

        consume(parser, TOKEN_IDENTIFIER, "Expected type parameter name");
        params[count].name = copy_identifier(&parser->previous);
        params[count].constraint = NULL;
        params[count].default_type = TYPE_ERROR;
        params[count].default_class = NULL;

        // Check for constraint: T: Comparable
        if (match(parser, TOKEN_COLON)) {
            consume(parser, TOKEN_IDENTIFIER, "Expected constraint type name");
            params[count].constraint = copy_identifier(&parser->previous);
        }

        if (check(parser, TOKEN_IMPLEMENTS)) {
            error_at_current(parser,
                "'implements' is not supported in generic constraints; use ':' for a single trait bound");
            while (!check(parser, TOKEN_COMMA) &&
                   !check(parser, TOKEN_GREATER) &&
                   !check(parser, TOKEN_EOF)) {
                advance(parser);
            }
        }

        count++;
    } while (match(parser, TOKEN_COMMA));

    consume_generic_close(parser, "Expected '>' after type parameters");

    *out_count = count;
    generics_set_open_params(params, count);
    return params;
}

/* `self: T` as the first parameter of a method names the receiver, which is
 * passed anyway. */
static bool is_receiver(const Parameter* param) {
    return param->name && strcmp(param->name, "self") == 0;
}

static void free_receiver(Parameter* param) {
    free(param->name);
    free(param->class_name);
    if (param->type_info) free_type_info(param->type_info);
}

static char** parse_implements_list(Parser* parser, int* out_count) {
    int capacity = 4;
    int count = 0;
    char** names = ALLOCATE(char*, capacity);

    do {
        if (count >= capacity) {
            capacity = GROW_CAPACITY(capacity);
            names = GROW_ARRAY(char*, names, count, capacity);
        }

        consume(parser, TOKEN_IDENTIFIER, "Expected trait name after 'implements'");
        names[count++] = copy_identifier(&parser->previous);
    } while (match(parser, TOKEN_COMMA));

    *out_count = count;
    return names;
}

static Expr* lambda_expression(Parser* parser) {
    int line = parser->previous.line;  // TOKEN_PIPE was consumed
    int col = parser->previous.column;

    // Check for capture mode prefix: |&| |x| => ..., |move| |x| => ..., |copy| |x| => ...
    ClosureCaptureMode capture_mode = CAPTURE_INFER;
    if (check(parser, TOKEN_BITAND) || check(parser, TOKEN_MOVE) || check(parser, TOKEN_COPY)) {
        if (match(parser, TOKEN_BITAND)) {
            capture_mode = CAPTURE_BORROW;
        } else if (match(parser, TOKEN_MOVE)) {
            capture_mode = CAPTURE_MOVE;
        } else if (match(parser, TOKEN_COPY)) {
            capture_mode = CAPTURE_COPY;
        }
        consume(parser, TOKEN_PIPE, "Expected '|' after capture mode");
        // Now consume the opening pipe for actual parameters
        consume(parser, TOKEN_PIPE, "Expected '|' to begin lambda parameters after capture mode");
    }

    // Parse parameters: |param: Type, param2: Type|
    int param_capacity = 8;
    int param_count = 0;
    Parameter* params = ALLOCATE(Parameter, param_capacity);

    // Handle empty parameter list: || => ... or backward-compatible |:| => ...
    if (match(parser, TOKEN_COLON)) {
        /* No parameters. */
    } else if (!check(parser, TOKEN_PIPE)) {
        do {
            if (param_count >= param_capacity) {
                param_capacity = GROW_CAPACITY(param_capacity);
                params = GROW_ARRAY(Parameter, params, param_count, param_capacity);
            }

            consume(parser, TOKEN_IDENTIFIER, "Expected parameter name");
            params[param_count].name = copy_identifier(&parser->previous);

            consume(parser, TOKEN_COLON, "Expected ':' after parameter name");
            char* param_class_name = NULL;
            params[param_count].type = parse_parameter_type(
                parser, &param_class_name, &params[param_count].ownership);
            params[param_count].class_name = param_class_name;
            /* Retain a `lambda(...) -> R` signature so calls through this
             * parameter can be arity-checked (see semantic.c). */
            params[param_count].type_info = take_pending_fn_type_info();

            param_count++;
        } while (match(parser, TOKEN_COMMA));
    }

    consume(parser, TOKEN_PIPE, "Expected '|' after lambda parameters");

    // Create lambda expression
    Expr* expr = ALLOCATE(Expr, 1);
    memset(expr, 0, sizeof(Expr));
    expr->type = EXPR_LAMBDA;
    expr->line = line;
    expr->column = col;
    expr->data_type = TYPE_FUNC;
    expr->class_name = NULL;

    expr->as.lambda.parameters = params;
    expr->as.lambda.param_count = param_count;
    expr->as.lambda.captured_vars = NULL;
    expr->as.lambda.captured_types = NULL;
    expr->as.lambda.captured_is_mutable = NULL;
    expr->as.lambda.has_mutable_capture = false;
    expr->as.lambda.captured_class_names = NULL;
    expr->as.lambda.captures_this = false;
    expr->as.lambda.reassigned_capture = NULL;
    expr->as.lambda.capture_count = 0;
    expr->as.lambda.capture_mode = capture_mode;
    expr->as.lambda.closure_id = 0;  // Will be assigned during semantic analysis

    // Check for expression form (=>) or block form (-> Type {})
    if (match(parser, TOKEN_FAT_ARROW)) {
        Expr* body_expr = expression(parser);

        if (check(parser, TOKEN_ASSIGN) &&
            body_expr &&
            (body_expr->type == EXPR_VARIABLE ||
             body_expr->type == EXPR_MEMBER_ACCESS ||
             body_expr->type == EXPR_INDEX)) {
            int stmt_capacity = 2;
            Stmt** stmts = ALLOCATE(Stmt*, stmt_capacity);
            Expr* return_expr = clone_expr(body_expr);
            Expr* assign_value;

            advance(parser); /* consume '=' */
            assign_value = expression(parser);

            stmts[0] = create_assignment_stmt(body_expr, assign_value, line, col);
            stmts[1] = create_return_stmt(return_expr, line, col);

            expr->as.lambda.is_expression = false;
            expr->as.lambda.return_type = TYPE_ERROR;
            expr->as.lambda.return_class_name = NULL;
            expr->as.lambda.expr_body = NULL;
            expr->as.lambda.block_body = create_block_stmt(stmts, 2, line, col);
        } else {
            // Expression lambda: |x| => x + 1
            expr->as.lambda.is_expression = true;
            expr->as.lambda.return_type = TYPE_ERROR;  // Will be inferred
            expr->as.lambda.return_class_name = NULL;
            expr->as.lambda.expr_body = body_expr;
            expr->as.lambda.block_body = NULL;
        }
    } else if (match(parser, TOKEN_ARROW)) {
        // Block lambda: |x: Int| -> Int { return x + 1; }
        expr->as.lambda.is_expression = false;

        char* ret_class_name = NULL;
        expr->as.lambda.return_type = parse_type_with_class(parser, &ret_class_name);
        expr->as.lambda.return_class_name = ret_class_name;
        expr->as.lambda.expr_body = NULL;

        consume(parser, TOKEN_LBRACE, "Expected '{' before lambda body");
        expr->as.lambda.block_body = block_statement(parser);
    } else {
        error_at_current(parser, "Expected '=>' or '->' after lambda parameters");
        free_expr(expr);
        return error_expression(line, col);
    }

    return expr;
}

// Expression parsing (precedence climbing)
static bool token_ends_with(const Token* token, const char* suffix) {
    int suffix_len = (int)strlen(suffix);
    return token->length >= suffix_len &&
           memcmp(token->start + token->length - suffix_len,
                  suffix, (size_t)suffix_len) == 0;
}

static DataType integer_literal_type(const Token* token) {
    if (token_ends_with(token, "i8")) return TYPE_I8;
    if (token_ends_with(token, "i16")) return TYPE_I16;
    if (token_ends_with(token, "i32")) return TYPE_I32;
    if (token_ends_with(token, "i64")) return TYPE_I64;
    if (token_ends_with(token, "i128")) return TYPE_I128;
    if (token_ends_with(token, "u8")) return TYPE_U8;
    if (token_ends_with(token, "u16")) return TYPE_U16;
    if (token_ends_with(token, "u32")) return TYPE_U32;
    if (token_ends_with(token, "u64")) return TYPE_U64;
    if (token_ends_with(token, "u128")) return TYPE_U128;
    return token->literal.int_value < INT32_MIN ||
           token->literal.int_value > INT32_MAX ? TYPE_I64 : TYPE_INT;
}

static unsigned integer_type_width(DataType type) {
    switch (type) {
        case TYPE_I8: case TYPE_U8: return 8;
        case TYPE_I16: case TYPE_U16: return 16;
        case TYPE_I32: case TYPE_U32: return 32;
        case TYPE_I64: case TYPE_U64: return 64;
        default: return 0;
    }
}

static uint64_t integer_token_bits(const Token* token) {
    int64_t value = token->literal.int_value;
    return value >= 0 ? (uint64_t)value
                      : UINT64_MAX - (uint64_t)(-(value + 1));
}

static bool integer_token_fits_type(const Token* token, DataType type) {
    unsigned width = integer_type_width(type);
    if (!width) return true; /* i128/u128 are rejected by semantic validation. */
    uint64_t bits = integer_token_bits(token);
    uint64_t limit;
    if (type >= TYPE_I8 && type <= TYPE_I64)
        limit = (UINT64_C(1) << (width - 1)) - 1;
    else
        limit = width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1;
    return bits <= limit;
}

static Expr* primary(Parser* parser) {
    if (match(parser, TOKEN_MATCH)) return match_expression(parser);

    if (match(parser, TOKEN_INTEGER)) {
        LiteralExpr lit;
        lit.type = integer_literal_type(&parser->previous);
        lit.value.int_value = parser->previous.literal.int_value;
        if (!integer_token_fits_type(&parser->previous, lit.type))
            error_at(parser, &parser->previous,
                     "Integer literal is out of range for its declared type");
        return create_literal_expr(lit, parser->previous.line, parser->previous.column);
    }
    
    if (match(parser, TOKEN_FLOAT)) {
        LiteralExpr lit;
        lit.type = token_ends_with(&parser->previous, "f32") ? TYPE_F32 : TYPE_F64;
        lit.value.float_value = parser->previous.literal.float_value;
        return create_literal_expr(lit, parser->previous.line, parser->previous.column);
    }
    
    if (match(parser, TOKEN_STRING)) {
        LiteralExpr lit;
        lit.type = TYPE_STRING;
        lit.value.string_value = parser->previous.literal.string_value;
        return create_literal_expr(lit, parser->previous.line, parser->previous.column);
    }
    
    if (match(parser, TOKEN_TRUE)) {
        LiteralExpr lit;
        lit.type = TYPE_BOOL;
        lit.value.bool_value = true;
        return create_literal_expr(lit, parser->previous.line, parser->previous.column);
    }
    
    if (match(parser, TOKEN_FALSE)) {
        LiteralExpr lit;
        lit.type = TYPE_BOOL;
        lit.value.bool_value = false;
        return create_literal_expr(lit, parser->previous.line, parser->previous.column);
    }

    if (match(parser, TOKEN_THIS)) {
        int line = parser->previous.line;
        int col = parser->previous.column;
        return create_this_expr(NULL, line, col); // class_name will be filled by semantic analyzer
    }
    
    // Super keyword - parent class member access
    if (match(parser, TOKEN_SUPER)) {
        int line = parser->previous.line;
        int col = parser->previous.column;
        
        consume(parser, TOKEN_DOT, "Expected '.' after 'super'");
        consume(parser, TOKEN_IDENTIFIER, "Expected member name after 'super.'");
        Token member = parser->previous;
        
        Expr* expr = ALLOCATE(Expr, 1);
        expr->type = EXPR_SUPER;
        expr->line = line;
        expr->column = col;
        expr->data_type = TYPE_CLASS;
        expr->class_name = NULL;
        expr->type_info = NULL;
        
        expr->as.super_expr.owner_class = NULL;
        // Copy member name
        expr->as.super_expr.member_name = ALLOCATE(char, member.length + 1);
        memcpy(expr->as.super_expr.member_name, member.start, member.length);
        expr->as.super_expr.member_name[member.length] = '\0';
        
        // Check if it's a method call
        if (match(parser, TOKEN_LPAREN)) {
            expr->as.super_expr.is_method_call = true;
            
            // Parse arguments
            int capacity = 4;
            int count = 0;
            Expr** args = ALLOCATE(Expr*, capacity);
            
            if (!check(parser, TOKEN_RPAREN)) {
                do {
                    if (count >= capacity) {
                        capacity = GROW_CAPACITY(capacity);
                        args = GROW_ARRAY(Expr*, args, count, capacity);
                    }
                    args[count++] = expression(parser);
                } while (match(parser, TOKEN_COMMA));
            }
            
            consume(parser, TOKEN_RPAREN, "Expected ')' after arguments");
            
            expr->as.super_expr.arguments = args;
            expr->as.super_expr.arg_count = count;
        } else {
            // Field access
            expr->as.super_expr.is_method_call = false;
            expr->as.super_expr.arguments = NULL;
            expr->as.super_expr.arg_count = 0;
        }
        
        return expr;
    }

    // move expression: move varName — transfers ownership, invalidates source
    if (match(parser, TOKEN_MOVE)) {
        int line = parser->previous.line;
        int col  = parser->previous.column;
        consume(parser, TOKEN_IDENTIFIER, "Expected variable name after 'move'");
        char* var_name = copy_identifier(&parser->previous);

        Expr* expr = ALLOCATE(Expr, 1);
        expr->type           = EXPR_VARIABLE;
        expr->line           = line;
        expr->column         = col;
        expr->data_type      = TYPE_VOID;  /* resolved by semantic pass */
        expr->class_name     = NULL;
        expr->type_info      = NULL;
        expr->as.variable.name    = var_name;
        expr->as.variable.is_move = true;  /* <-- marks this as a move */
        expr->as.variable.is_closure_value = false;
        expr->as.variable.closure_capture_count = 0;
        expr->as.variable.closure_lambda_id = -1;
        expr->as.variable.closure_capture_types = NULL;
        return expr;
    }

    // new expression: new ClassName(args)
    if (match(parser, TOKEN_NEW)) {
        int line = parser->previous.line;
        int col = parser->previous.column;

        consume(parser, TOKEN_IDENTIFIER, "Expected class name after 'new'");
        const TypeInfo* bound = generics_bound_type(&parser->previous);
        char* class_name = bound && bound->base == TYPE_CLASS && bound->type_name
            ? strdup(bound->type_name) : copy_identifier(&parser->previous);

        if (check(parser, TOKEN_LESS)) {
            if (strcmp(class_name, "Array") == 0) {
                advance(parser);
                free_type_info(parse_signature_type(parser));
                consume_generic_close(parser, "Expected '>' after generic type arguments");
            } else {
                char* instance = parse_type_arguments(parser, class_name, line, col);
                free(class_name);
                class_name = instance;
            }
        }

        consume(parser, TOKEN_LPAREN, "Expected '(' after class name");

        // Parse constructor arguments
        int capacity = 8;
        int count = 0;
        Expr** args = ALLOCATE(Expr*, capacity);

        // Handle empty parameter list explicitly
        if (check(parser, TOKEN_RPAREN)) {
            // Empty parameter list
            consume(parser, TOKEN_RPAREN, "Expected ')' after arguments");
            return create_new_expr(class_name, args, 0, line, col);
        }

        // Parse argument list
        do {
            if (count >= capacity) {
                capacity = GROW_CAPACITY(capacity);
                args = GROW_ARRAY(Expr*, args, count, capacity);
            }
            args[count++] = expression(parser);
        } while (match(parser, TOKEN_COMMA));

        consume(parser, TOKEN_RPAREN, "Expected ')' after arguments");
        return create_new_expr(class_name, args, count, line, col);
    }

    if (match(parser, TOKEN_IDENTIFIER)) {
        Token name_token = parser->previous;
        char* name = copy_identifier(&name_token);

        if (strcmp(name, "dyn") == 0) {
            if (check(parser, TOKEN_LBRACKET)) {
                parse_dyn_trait_bounds(parser);
            }
        }

        /* ClassName.member is parsed as member access; the analyzer turns it
         * into EXPR_STATIC_ACCESS. */
        return parse_name_expression(parser, name, name_token.line, name_token.column);
    }
    
    if (match(parser, TOKEN_LPAREN)) {
        Expr* expr = expression(parser);
        while (match(parser, TOKEN_COMMA)) {
            /* Parenthesized comma expressions currently keep the final
             * expression. Release the discarded AST before replacing it. */
            free_expr(expr);
            expr = expression(parser);
        }
        consume(parser, TOKEN_RPAREN, "Expected ')' after expression");
        return expr;
    }

    // Lambda expression: |x: Int| => x + 1
    if (match(parser, TOKEN_PIPE)) {
        return lambda_expression(parser);
    }

    if (match(parser, TOKEN_AWAIT)) {
        Token op = parser->previous;
        Expr* expression = unary(parser);
        return create_await_expr(expression, op.line, op.column);
    }

    // Array literal: [1, 2, 3]
    if (match(parser, TOKEN_LBRACKET)) {
        int line = parser->previous.line;
        int col = parser->previous.column;
        int capacity = 8;
        int count = 0;
        Expr** elements = ALLOCATE(Expr*, capacity);

        if (!check(parser, TOKEN_RBRACKET)) {
            do {
                if (count >= capacity) {
                    capacity = GROW_CAPACITY(capacity);
                    elements = GROW_ARRAY(Expr*, elements, count, capacity);
                }
                elements[count++] = expression(parser);
            } while (match(parser, TOKEN_COMMA));
        }

        consume(parser, TOKEN_RBRACKET, "Expected ']' after array literal elements");
        return create_array_literal_expr(elements, count, line, col);
    }

    error_at_current(parser, "Expected expression");
    return error_expression(parser->current.line, parser->current.column);
}

static Expr* unary(Parser* parser) {
    if (match(parser, TOKEN_BITAND)) {
        Token op = parser->previous;
        bool is_mut = match(parser, TOKEN_MUT);
        Expr* operand = unary(parser);
        Expr* expr = create_unary_expr(op.type, operand, op.line, op.column);
        if (expr) expr->as.unary.is_mut = is_mut;
        return expr;
    }
    if (check(parser, TOKEN_MINUS)) {
        Token op = parser->current;
        advance(parser);
        if (check(parser, TOKEN_INTEGER)) {
            DataType type = integer_literal_type(&parser->current);
            unsigned width = integer_type_width(type);
            if (width && type >= TYPE_I8 && type <= TYPE_I64 &&
                integer_token_bits(&parser->current) == (UINT64_C(1) << (width - 1))) {
                advance(parser);
                LiteralExpr min_literal;
                min_literal.type = type;
                min_literal.value.int_value = width == 64
                    ? INT64_MIN : -(int64_t)(UINT64_C(1) << (width - 1));
                return create_literal_expr(min_literal, op.line, op.column);
            }
        }
        Expr* operand = unary(parser);
        return create_unary_expr(op.type, operand, op.line, op.column);
    }
    if (match(parser, TOKEN_NOT) || match(parser, TOKEN_BITNOT)) {
        Token op = parser->previous;
        Expr* operand = unary(parser);
        return create_unary_expr(op.type, operand, op.line, op.column);
    }

    return postfix(parser);
}

// Postfix expressions (member access with dot operator and array indexing)
static Expr* postfix(Parser* parser) {
    return postfix_with_expr(parser, primary(parser));
}

// Helper for postfix parsing when we already have the base expression
static Expr* postfix_with_expr(Parser* parser, Expr* expr) {
    while (match(parser, TOKEN_DOT) || match(parser, TOKEN_LBRACKET) ||
           match(parser, TOKEN_LPAREN) || match(parser, TOKEN_QUESTION)) {
        if (parser->previous.type == TOKEN_QUESTION) {
            Token op = parser->previous;
            expr = create_unary_expr(op.type, expr, op.line, op.column);
            continue;
        }
        if (parser->previous.type == TOKEN_LPAREN) {
            int line = parser->previous.line;
            int col = parser->previous.column;
            int count = 0;
            Expr** args = parse_call_arguments(parser, &count, "Expected ')' after arguments");
            expr = create_call_expr(expr, args, count, line, col);
            continue;
        }

        if (parser->previous.type == TOKEN_LBRACKET) {
            // Array indexing: arr[index]
            int line = parser->previous.line;
            int col = parser->previous.column;

            Expr* index = expression(parser);
            consume(parser, TOKEN_RBRACKET, "Expected ']' after array index");

            expr = create_index_expr(expr, index, line, col);
            continue;
        }

        // Member access with dot
        int line = parser->previous.line;
        int col = parser->previous.column;

        char* member_name = NULL;
        if (match(parser, TOKEN_IDENTIFIER)) {
            member_name = copy_identifier(&parser->previous);
        } else if (match(parser, TOKEN_PRINT)) {
            member_name = strdup("print");
        } else if (match(parser, TOKEN_UNION_KW)) {
            member_name = strdup("union");
        } else {
            error_at_current(parser, "Expected property or method name after '.'");
            member_name = strdup("");
        }

        // Check if it's a method call (followed by parentheses)
        if (match(parser, TOKEN_LPAREN)) {
            // Method call
            int capacity = 8;
            int count = 0;
            Expr** args = ALLOCATE(Expr*, capacity);

            // Handle empty parameter list explicitly
            if (check(parser, TOKEN_RPAREN)) {
                // Empty parameter list - just consume the closing paren
                consume(parser, TOKEN_RPAREN, "Expected ')' after method arguments");
                expr = create_member_access_expr(expr, member_name, true, args, 0, line, col);
            } else {
                // Parse argument list
                do {
                    if (count >= capacity) {
                        capacity = GROW_CAPACITY(capacity);
                        args = GROW_ARRAY(Expr*, args, count, capacity);
                    }
                    args[count++] = expression(parser);
                } while (match(parser, TOKEN_COMMA));

                consume(parser, TOKEN_RPAREN, "Expected ')' after method arguments");
                expr = create_member_access_expr(expr, member_name, true, args, count, line, col);
            }
        } else {
            // Field access
            expr = create_member_access_expr(expr, member_name, false, NULL, 0, line, col);
        }
    }

    return expr;
}

/* value as type. Binds tighter than `*` and looser than a prefix operator. */
static Expr* cast(Parser* parser) {
    Expr* expr = unary(parser);
    while (match(parser, TOKEN_AS)) {
        Token op = parser->previous;
        char* class_name = NULL;
        DataType type = parse_type_with_class(parser, &class_name);
        free(class_name);
        free_type_info(take_pending_fn_type_info());
        expr = create_unary_expr(op.type, expr, op.line, op.column);
        expr->as.unary.cast_type = type;
    }
    return expr;
}

static Expr* factor(Parser* parser) {
    Expr* expr = cast(parser);

    while (match(parser, TOKEN_STAR) || match(parser, TOKEN_SLASH) || match(parser, TOKEN_PERCENT)) {
        Token op = parser->previous;
        Expr* right = cast(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }

    return expr;
}

static Expr* term(Parser* parser) {
    Expr* expr = factor(parser);
    
    while (match(parser, TOKEN_PLUS) || match(parser, TOKEN_MINUS)) {
        Token op = parser->previous;
        Expr* right = factor(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }
    
    return expr;
}

// Bitwise shift: << >>
static Expr* shift(Parser* parser) {
    Expr* expr = term(parser);
    while (match(parser, TOKEN_LSHIFT) || match(parser, TOKEN_RSHIFT)) {
        Token op = parser->previous;
        Expr* right = term(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }
    return expr;
}

static Expr* comparison(Parser* parser) {
    Expr* expr = shift(parser);
    
    while (match(parser, TOKEN_LESS) || match(parser, TOKEN_LESS_EQUAL) ||
           match(parser, TOKEN_GREATER) || match(parser, TOKEN_GREATER_EQUAL)) {
        Token op = parser->previous;
        Expr* right = shift(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }
    
    return expr;
}

static Expr* equality(Parser* parser) {
    Expr* expr = comparison(parser);
    
    while (match(parser, TOKEN_EQUAL) || match(parser, TOKEN_NOT_EQUAL)) {
        Token op = parser->previous;
        Expr* right = comparison(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }
    
    return expr;
}

// Bitwise AND: &
static Expr* bitwise_and(Parser* parser) {
    Expr* expr = equality(parser);
    while (match(parser, TOKEN_BITAND)) {
        Token op = parser->previous;
        Expr* right = equality(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }
    return expr;
}

// Bitwise XOR: ^
static Expr* bitwise_xor(Parser* parser) {
    Expr* expr = bitwise_and(parser);
    while (match(parser, TOKEN_BITXOR)) {
        Token op = parser->previous;
        Expr* right = bitwise_and(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }
    return expr;
}

// Bitwise OR: | (TOKEN_PIPE in non-lambda context)
static Expr* bitwise_or(Parser* parser) {
    Expr* expr = bitwise_xor(parser);
    // TOKEN_PIPE is used for bitwise OR when not in lambda context
    // Lambda uses TOKEN_PIPE as the opening delimiter only in primary()
    while (check(parser, TOKEN_PIPE)) {
        // Only treat as bitwise OR if not followed by an identifier and ':'
        // (which would indicate a lambda parameter)
        // We use a simple heuristic: peek ahead
        Lexer peek_lexer;
        init_lexer(&peek_lexer, parser->current.start);
        Token pipe_tok = scan_token(&peek_lexer);  // consume |
        Token after_pipe = scan_token(&peek_lexer);
        Token after_id   = scan_token(&peek_lexer);
        bool is_lambda_start = (after_pipe.type == TOKEN_IDENTIFIER &&
                                after_id.type == TOKEN_COLON) ||
                               (after_pipe.type == TOKEN_PIPE);  // || empty lambda
        if (is_lambda_start) break;  // let primary() handle it as lambda
        (void)pipe_tok;
        advance(parser);  // consume TOKEN_PIPE as bitwise OR
        Token op = parser->previous;
        Expr* right = bitwise_xor(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }
    return expr;
}

static Expr* logical_and(Parser* parser) {
    Expr* expr = bitwise_or(parser);
    
    while (match(parser, TOKEN_AND)) {
        Token op = parser->previous;
        Expr* right = bitwise_or(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }
    
    return expr;
}

static Expr* logical_or(Parser* parser) {
    Expr* expr = logical_and(parser);
    
    while (match(parser, TOKEN_OR)) {
        Token op = parser->previous;
        Expr* right = logical_and(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }
    
    return expr;
}

static Expr* expression(Parser* parser) {
    Expr* expr = logical_or(parser);
    if (match(parser, TOKEN_RANGE) || match(parser, TOKEN_RANGE_INCLUSIVE)) {
        Token op = parser->previous;
        Expr* right = logical_or(parser);
        expr = create_binary_expr(expr, op.type, right, op.line, op.column);
    }
    return expr;
}

// Statement parsing
/* An expression that ends where a block starts. */
static Expr* head_expression(Parser* parser) {
    int outer = parser->head_depth;
    Expr* expr;
    parser->head_depth = parser->group_depth;
    expr = expression(parser);
    parser->head_depth = outer;
    return expr;
}

static Stmt* print_statement(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;
    
    consume(parser, TOKEN_LPAREN, "Expected '(' after 'print'");
    Expr* expr = expression(parser);
    consume(parser, TOKEN_RPAREN, "Expected ')' after expression");
    // Semicolons are now optional
    match(parser, TOKEN_SEMICOLON);
    
    return create_print_stmt(expr, line, col);
}

static Stmt* block_statement(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;
    
    int capacity = 8;
    int count = 0;
    Stmt** statements = ALLOCATE(Stmt*, capacity);
    
    while (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)) {
        if (count >= capacity) {
            capacity = GROW_CAPACITY(capacity);
            statements = GROW_ARRAY(Stmt*, statements, count, capacity);
        }
        statements[count++] = declaration(parser);

        if (parser->panic_mode) {
            synchronize_block(parser);
        }
    }
    
    consume(parser, TOKEN_RBRACE, "Expected '}' after block");
    return create_block_stmt(statements, count, line, col);
}

static Stmt* implicit_block_statement(Parser* parser, int line, int col) {
    int capacity = 8;
    int count = 0;
    Stmt** statements = ALLOCATE(Stmt*, capacity);

    while (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)) {
        if (count >= capacity) {
            capacity = GROW_CAPACITY(capacity);
            statements = GROW_ARRAY(Stmt*, statements, count, capacity);
        }
        statements[count++] = declaration(parser);

        if (parser->panic_mode) {
            synchronize_block(parser);
        }
    }

    consume(parser, TOKEN_RBRACE, "Expected '}' after implicit block");
    return create_block_stmt(statements, count, line, col);
}

static Stmt* if_statement(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    Expr* condition = head_expression(parser);
    consume(parser, TOKEN_LBRACE, "Expected '{' after if condition");
    Stmt* then_branch = block_statement(parser);

    Stmt* else_branch = NULL;

    // Handle Elif chains
    if (match(parser, TOKEN_ELIF)) {
        // Treat Elif as nested If statement (else { if { ... } })
        else_branch = if_statement(parser);
    }
    else if (match(parser, TOKEN_ELSE)) {
        /* Accept both the native `elif` spelling and the TypeScript,
         * Swift, and Rust-style `else if` spelling. */
        if (match(parser, TOKEN_IF)) {
            else_branch = if_statement(parser);
        } else {
            consume(parser, TOKEN_LBRACE, "Expected '{' or 'if' after else");
            else_branch = block_statement(parser);
        }
    }

    return create_if_stmt(condition, then_branch, else_branch, line, col);
}

static Stmt* while_statement(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    Expr* condition = head_expression(parser);
    consume(parser, TOKEN_LBRACE, "Expected '{' after while condition");
    Stmt* body = block_statement(parser);

    return create_while_stmt(condition, body, line, col);
}

static Stmt* for_statement(Parser* parser) {
    int line = parser->previous.line;
    int col  = parser->previous.column;

    // Detect for-in style: `for ident in expr {`
    bool is_for_in = false;
    if (check(parser, TOKEN_IDENTIFIER)) {
        Lexer peek_lexer;
        init_lexer(&peek_lexer, parser->current.start);
        scan_token(&peek_lexer);  // consume identifier
        Token in_tok = scan_token(&peek_lexer);
        if (in_tok.type == TOKEN_IN) {
            is_for_in = true;
        }
    }

    if (is_for_in) {
        consume(parser, TOKEN_IDENTIFIER, "Expected variable name");
        char* var_name = copy_identifier(&parser->previous);
        consume(parser, TOKEN_IN, "Expected 'in' after loop variable");
        Expr* iterable = head_expression(parser);
        consume(parser, TOKEN_LBRACE, "Expected '{' before for-in body");
        Stmt* body = block_statement(parser);

        Stmt* stmt = (Stmt*)calloc(1, sizeof(Stmt));
        stmt->type   = STMT_FOR_IN;
        stmt->line   = line;
        stmt->column = col;
        stmt->as.for_in_stmt.var_name  = var_name;
        stmt->as.for_in_stmt.var_type  = TYPE_ERROR; // inferred by semantic
        stmt->as.for_in_stmt.var_class_name = NULL;
        stmt->as.for_in_stmt.iterable  = iterable;
        stmt->as.for_in_stmt.body      = body;
        return stmt;
    }

    // C-style for(init; cond; incr) { body }
    consume(parser, TOKEN_LPAREN, "Expected '(' after 'for'");
    
    consume(parser, TOKEN_IDENTIFIER, "Expected variable name");
    char* var_name = copy_identifier(&parser->previous);
    
    consume(parser, TOKEN_COLON, "Expected ':' after variable name");
    DataType var_type = parse_type(parser);
    
    consume(parser, TOKEN_ASSIGN, "Expected '=' after type");
    Expr* initializer = expression(parser);
    
    consume(parser, TOKEN_SEMICOLON, "Expected ';' after initializer");
    
    Expr* condition = expression(parser);
    consume(parser, TOKEN_SEMICOLON, "Expected ';' after condition");
    
    consume(parser, TOKEN_IDENTIFIER, "Expected variable name");
    int incr_line = parser->previous.line;
    int incr_col  = parser->previous.column;
    char* incr_var_name = copy_identifier(&parser->previous);
    Expr* incr_var = create_variable_expr(incr_var_name, incr_line, incr_col);
    consume(parser, TOKEN_ASSIGN, "Expected '=' in increment");
    Expr* incr_value = expression(parser);
    Stmt* increment  = create_assignment_stmt(incr_var, incr_value, line, col);
    
    consume(parser, TOKEN_RPAREN, "Expected ')' after for clauses");
    consume(parser, TOKEN_LBRACE, "Expected '{' after for header");
    Stmt* body = block_statement(parser);
    
    return create_for_stmt(var_name, var_type, initializer, condition, increment, body, line, col);
}

static Stmt* return_statement(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    Expr* value = NULL;
    if (!check(parser, TOKEN_SEMICOLON) && !check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)) {
        value = expression(parser);
    }

    // Semicolons are optional
    match(parser, TOKEN_SEMICOLON);
    return create_return_stmt(value, line, col);
}

// ============================================================
// throw statement: throw <expr>;
// ============================================================
static Stmt* throw_statement(Parser* parser) {
    int line = parser->previous.line;
    int col  = parser->previous.column;
    Expr* val = expression(parser);
    match(parser, TOKEN_SEMICOLON);
    Stmt* stmt = (Stmt*)calloc(1, sizeof(Stmt));
    stmt->type   = STMT_THROW;
    stmt->line   = line;
    stmt->column = col;
    stmt->as.throw_stmt.value = val;
    return stmt;
}

// ============================================================
// match statement: match <expr> { <pattern> => <stmt>, ... }
// ============================================================
static Stmt* match_statement(Parser* parser) {
    int line = parser->previous.line;
    int col  = parser->previous.column;

    Expr* subject = head_expression(parser);
    int outer_head = parser->head_depth;
    parser->head_depth = -1; /* the arms are in braces of their own */

    consume(parser, TOKEN_LBRACE, "Expected '{' before match arms");

    int capacity = 8;
    int count = 0;
    MatchArm* arms = ALLOCATE(MatchArm, capacity);

    while (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)) {
        if (count >= capacity) {
            capacity = GROW_CAPACITY(capacity);
            arms = GROW_ARRAY(MatchArm, arms, count, capacity);
        }
        MatchArm* arm = &arms[count++];
        memset(arm, 0, sizeof(MatchArm));

        // Wildcard: _ => body
        if (check(parser, TOKEN_IDENTIFIER) && parser->current.length == 1 &&
            *parser->current.start == '_') {
            advance(parser);
            arm->pattern = NULL;  // wildcard
        } else {
            arm->pattern = expression(parser);
        }

        consume(parser, TOKEN_FAT_ARROW, "Expected '=>' after match pattern");

        // Body: either { block } or a single statement
        if (check(parser, TOKEN_LBRACE)) {
            advance(parser);
            arm->body = block_statement(parser);
        } else {
            arm->body = statement(parser);
        }

        match(parser, TOKEN_COMMA);  // optional trailing comma

        if (parser->panic_mode) {
            synchronize_block(parser);
        }
    }

    consume(parser, TOKEN_RBRACE, "Expected '}' after match arms");
    parser->head_depth = outer_head;

    Stmt* stmt = (Stmt*)calloc(1, sizeof(Stmt));
    stmt->type   = STMT_MATCH;
    stmt->line   = line;
    stmt->column = col;
    stmt->as.match_stmt.subject   = subject;
    stmt->as.match_stmt.arms      = arms;
    stmt->as.match_stmt.arm_count = count;
    stmt->as.match_stmt.is_exhaustive = false;
    return stmt;
}

/* An arm that is just an expression gives the match its value. Semantic
 * analysis requires the other arms to leave. */
static void give_value(Stmt* body) {
    if (!body) return;
    if (body->type == STMT_MATCH) {
        for (int i = 0; i < body->as.match_stmt.arm_count; i++)
            give_value(body->as.match_stmt.arms[i].body);
    } else if (body->type == STMT_EXPR) {
        Expr* value = body->as.expr_stmt.expression;
        body->type = STMT_ASSIGNMENT;
        body->as.assignment.target = NULL;
        body->as.assignment.value = value;
    }
}

static Expr* match_expression(Parser* parser) {
    Expr* expr = ALLOCATE(Expr, 1);
    memset(expr, 0, sizeof(*expr));
    expr->type = EXPR_MATCH;
    expr->data_type = TYPE_ERROR;
    expr->line = parser->previous.line;
    expr->column = parser->previous.column;
    expr->as.match = match_statement(parser);
    give_value(expr->as.match);
    return expr;
}

// ============================================================
// try/catch/finally
// ============================================================
static Stmt* try_statement(Parser* parser) {
    int line = parser->previous.line;
    int col  = parser->previous.column;

    consume(parser, TOKEN_LBRACE, "Expected '{' after 'try'");
    Stmt* try_body = block_statement(parser);

    int cap = 4, cnt = 0;
    CatchClause* catches = ALLOCATE(CatchClause, cap);

    while (match(parser, TOKEN_CATCH)) {
        if (cnt >= cap) {
            cap = GROW_CAPACITY(cap);
            catches = GROW_ARRAY(CatchClause, catches, cnt, cap);
        }
        CatchClause* clause = &catches[cnt++];
        memset(clause, 0, sizeof(CatchClause));

        consume(parser, TOKEN_LPAREN, "Expected '(' after 'catch'");
        if (!check(parser, TOKEN_RPAREN)) {
            consume(parser, TOKEN_IDENTIFIER, "Expected exception variable name");
            clause->exception_var = copy_identifier(&parser->previous);

            if (match(parser, TOKEN_COLON)) {
                consume(parser, TOKEN_IDENTIFIER, "Expected exception type name");
                clause->exception_type = copy_identifier(&parser->previous);
            }
        }
        consume(parser, TOKEN_RPAREN, "Expected ')' after catch parameter");
        consume(parser, TOKEN_LBRACE, "Expected '{' after catch clause");
        clause->body = block_statement(parser);
    }

    Stmt* finally_body = NULL;
    if (match(parser, TOKEN_FINALLY)) {
        consume(parser, TOKEN_LBRACE, "Expected '{' after 'finally'");
        finally_body = block_statement(parser);
    }

    Stmt* stmt = (Stmt*)calloc(1, sizeof(Stmt));
    stmt->type   = STMT_TRY;
    stmt->line   = line;
    stmt->column = col;
    stmt->as.try_stmt.try_body     = try_body;
    stmt->as.try_stmt.catches      = catches;
    stmt->as.try_stmt.catch_count  = cnt;
    stmt->as.try_stmt.finally_body = finally_body;
    return stmt;
}

/* True if evaluating the expression twice differs from evaluating it once. */
static bool evaluation_has_effects(const Expr* expr) {
    if (!expr) return false;
    switch (expr->type) {
        case EXPR_LITERAL:
        case EXPR_VARIABLE:
        case EXPR_THIS:
            return false;
        case EXPR_UNARY:
            return evaluation_has_effects(expr->as.unary.operand);
        case EXPR_BINARY:
            return evaluation_has_effects(expr->as.binary.left) ||
                   evaluation_has_effects(expr->as.binary.right);
        case EXPR_INDEX:
            return evaluation_has_effects(expr->as.index.array) ||
                   evaluation_has_effects(expr->as.index.index);
        case EXPR_MEMBER_ACCESS:
            return expr->as.member.is_method_call ||
                   evaluation_has_effects(expr->as.member.object);
        case EXPR_STATIC_ACCESS:
            return expr->as.static_access.is_method_call;
        case EXPR_SUPER:
            return expr->as.super_expr.is_method_call;
        default:
            return true;
    }
}

/* Move `*part` into a new temporary if it has effects, and refer to the
 * temporary instead. Returns the declaration, or NULL. */
static Stmt* evaluate_once(Expr** part, int index, int line, int col) {
    char name[64];
    Stmt* decl;
    if (!*part || !evaluation_has_effects(*part)) return NULL;
    snprintf(name, sizeof(name), "__cpx_once_%d_%d_%d", line, col, index);
    decl = create_declaration_stmt(strdup(name), TYPE_ERROR, *part, line, col);
    decl->as.declaration.is_mutable = true;
    *part = create_variable_expr(strdup(name), line, col);
    return decl;
}

/* The rest of a statement that starts with `expr`: an assignment, a compound
 * assignment, or nothing. */
static Stmt* finish_expression_statement(Parser* parser, Expr* expr) {
    // Check for simple or compound assignment
    CpxTokenType assign_op = parser->current.type;
    if (assign_op == TOKEN_ASSIGN ||
        assign_op == TOKEN_PLUS_ASSIGN  || assign_op == TOKEN_MINUS_ASSIGN ||
        assign_op == TOKEN_STAR_ASSIGN  || assign_op == TOKEN_SLASH_ASSIGN ||
        assign_op == TOKEN_PERCENT_ASSIGN) {

        advance(parser);  // consume the assignment token
        int line = parser->previous.line;
        int col  = parser->previous.column;

        if (expr->type != EXPR_VARIABLE && expr->type != EXPR_MEMBER_ACCESS &&
            expr->type != EXPR_INDEX) {
            error_at_current(parser, "Invalid assignment target");
        }

        Expr* value = expression(parser);
        Stmt* once[2] = { NULL, NULL };

        // Desugar compound assignment: x += y  =>  x = x + y
        if (assign_op != TOKEN_ASSIGN) {
            CpxTokenType bin_op;
            switch (assign_op) {
                case TOKEN_PLUS_ASSIGN:    bin_op = TOKEN_PLUS;    break;
                case TOKEN_MINUS_ASSIGN:   bin_op = TOKEN_MINUS;   break;
                case TOKEN_STAR_ASSIGN:    bin_op = TOKEN_STAR;    break;
                case TOKEN_SLASH_ASSIGN:   bin_op = TOKEN_SLASH;   break;
                case TOKEN_PERCENT_ASSIGN: bin_op = TOKEN_PERCENT; break;
                default: bin_op = TOKEN_PLUS; break;
            }
            /* The target is used twice, so calls in it move to temporaries:
             * f().x += y  =>  { let t = f(); t.x = t.x + y } */
            if (expr->type == EXPR_INDEX) {
                once[0] = evaluate_once(&expr->as.index.array, 0, line, col);
                once[1] = evaluate_once(&expr->as.index.index, 1, line, col);
            } else if (expr->type == EXPR_MEMBER_ACCESS) {
                once[0] = evaluate_once(&expr->as.member.object, 0, line, col);
            }
            // Clone the target expression for the right-hand side
            Expr* lhs_copy = clone_expr(expr);
            value = create_binary_expr(lhs_copy, bin_op, value, line, col);
        }

        match(parser, TOKEN_SEMICOLON);
        Stmt* assignment = create_assignment_stmt(expr, value, line, col);
        if (!once[0] && !once[1]) return assignment;
        Stmt** body = ALLOCATE(Stmt*, 3);
        int count = 0;
        for (int i = 0; i < 2; i++)
            if (once[i]) body[count++] = once[i];
        body[count++] = assignment;
        return create_block_stmt(body, count, line, col);
    }

    // Semicolons are optional
    match(parser, TOKEN_SEMICOLON);
    return create_expr_stmt(expr, expr->line, expr->column);
}

static Stmt* expression_statement(Parser* parser) {
    return finish_expression_statement(parser, expression(parser));
}

static Stmt* statement(Parser* parser) {
    if (match(parser, TOKEN_PRINT)) return print_statement(parser);
    if (match(parser, TOKEN_IF)) return if_statement(parser);
    if (match(parser, TOKEN_WHILE)) return while_statement(parser);
    if (match(parser, TOKEN_FOR)) return for_statement(parser);
    if (match(parser, TOKEN_RETURN)) return return_statement(parser);
    if (match(parser, TOKEN_LBRACE)) return block_statement(parser);
    if (match(parser, TOKEN_MATCH)) return match_statement(parser);
    if (match(parser, TOKEN_TRY)) return try_statement(parser);
    if (match(parser, TOKEN_THROW)) return throw_statement(parser);
    
    // Break statement
    if (match(parser, TOKEN_BREAK)) {
        int line = parser->previous.line;
        int col = parser->previous.column;
        match(parser, TOKEN_SEMICOLON);
        Stmt* stmt = (Stmt*)calloc(1, sizeof(Stmt));
        stmt->type = STMT_BREAK;
        stmt->line = line;
        stmt->column = col;
        return stmt;
    }

    // Continue statement
    if (match(parser, TOKEN_CONTINUE)) {
        int line = parser->previous.line;
        int col = parser->previous.column;
        match(parser, TOKEN_SEMICOLON);
        Stmt* stmt = (Stmt*)calloc(1, sizeof(Stmt));
        stmt->type = STMT_CONTINUE;
        stmt->line = line;
        stmt->column = col;
        return stmt;
    }
    
    return expression_statement(parser);
}

static Stmt* var_declaration(Parser* parser) {
    Token name_token = parser->previous;
    char* name = copy_identifier(&name_token);

    consume(parser, TOKEN_COLON, "Expected ':' after variable name");
    char* class_name = NULL;
    DataType type = parse_type_with_class(parser, &class_name);
    TypeInfo* type_info = take_pending_fn_type_info();

    Expr* initializer = NULL;
    if (match(parser, TOKEN_ASSIGN)) {
        initializer = expression(parser);
    }

    // Semicolons are now optional
    match(parser, TOKEN_SEMICOLON);
    Stmt* stmt = create_declaration_stmt(name, type, initializer, name_token.line, name_token.column);
    stmt->as.declaration.class_name = class_name;  // Set class name if applicable
    stmt->as.declaration.type_info = type_info;
    return stmt;
}

/* Ends a declaration that started with `<T>`: `first` is what followed. */
static void keep_template(Parser* parser, const char* name, StmtType kind,
                          const TypeParam* params, int param_count,
                          const Token* first, int line, int col) {
    const char* end = parser->previous.start + parser->previous.length;
    generics_set_open_params(NULL, 0);
    if (!parser->panic_mode)
        generics_add_template(name, kind, params, param_count, first->start,
                              (size_t)(end - first->start), first, line, col);
}

static Stmt* function_rest(Parser* parser, char* name, int line, int col);

static Stmt* function_declaration(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    consume(parser, TOKEN_IDENTIFIER, "Expected function name");
    char* name = copy_identifier(&parser->previous);

    // Check for generic type parameters: Func swap<T>(a: T, b: T) -> Void
    if (match(parser, TOKEN_LESS)) {
        int type_param_count = 0;
        TypeParam* type_params = parse_type_params(parser, &type_param_count);
        const Token first = parser->current;
        Stmt* stmt = function_rest(parser, name, line, col);
        stmt->as.function.type_params = type_params;
        stmt->as.function.type_param_count = type_param_count;
        keep_template(parser, name, STMT_FUNCTION, type_params, type_param_count, &first, line, col);
        return stmt;
    }
    return function_rest(parser, name, line, col);
}

/* Expression-bodied function:
 *     func add(a: int, b: int) -> int => a + b;
 * Desugar it immediately to the same one-return block used by the
 * normal semantic analysis and lowering paths. */
static Stmt* expression_body(Parser* parser, int line, int col) {
    Expr* result = expression(parser);
    Stmt** statements = ALLOCATE(Stmt*, 1);
    statements[0] = create_return_stmt(result, line, col);
    match(parser, TOKEN_SEMICOLON);
    return create_block_stmt(statements, 1, line, col);
}

/* Everything after the name and the type parameters. */
static Stmt* function_rest(Parser* parser, char* name, int line, int col) {
    consume(parser, TOKEN_LPAREN, "Expected '(' after function name");

    // Parameters
    int param_capacity = 8;
    int param_count = 0;
    Parameter* params = ALLOCATE(Parameter, param_capacity);

    if (!check(parser, TOKEN_RPAREN)) {
        do {
            if (param_count >= param_capacity) {
                param_capacity = GROW_CAPACITY(param_capacity);
                params = GROW_ARRAY(Parameter, params, param_count, param_capacity);
            }

            consume(parser, TOKEN_IDENTIFIER, "Expected parameter name");
            params[param_count].name = copy_identifier(&parser->previous);

            consume(parser, TOKEN_COLON, "Expected ':' after parameter name");
            char* param_class_name = NULL;
            params[param_count].type = parse_parameter_type(
                parser, &param_class_name, &params[param_count].ownership);
            params[param_count].class_name = param_class_name;
            /* Retain a `lambda(...) -> R` signature so calls through this
             * parameter can be arity-checked (see semantic.c). */
            params[param_count].type_info = take_pending_fn_type_info();

            param_count++;
        } while (match(parser, TOKEN_COMMA));
    }

    consume(parser, TOKEN_RPAREN, "Expected ')' after parameters");

    // Return type is optional: func foo() { ... } defaults to void
    DataType return_type = TYPE_VOID;
    TypeInfo* return_type_info = NULL;
    if (match(parser, TOKEN_ARROW)) {
        char* return_class_name = NULL;
        return_type = parse_type_with_class(parser, &return_class_name);
        /* Retain a `-> lambda(...) -> R` signature for arity checking of calls
         * made on this function's result. */
        return_type_info = take_pending_fn_type_info();
        if (return_class_name) {
            if (!return_type_info) return_type_info = create_type_info(return_type);
            free(return_type_info->type_name);
            return_type_info->type_name = return_class_name;
        }
    }

    Stmt* body;
    if (match(parser, TOKEN_LBRACE)) {
        body = block_statement(parser);
    } else if (match(parser, TOKEN_FAT_ARROW)) {
        body = expression_body(parser, line, col);
    } else {
        body = implicit_block_statement(parser, line, col);
    }

    Stmt* stmt = create_function_stmt(name, params, param_count, return_type, body, line, col);
    stmt->as.function.return_type_info = return_type_info;
    stmt->as.function.type_params = NULL;
    stmt->as.function.type_param_count = 0;
    return stmt;
}

/* The initializers of instance fields become a method that assigns them. `new`
 * calls it before the constructor. Returns false if there are none. */
static bool field_defaults_method(FieldDecl* fields, int field_count, MethodDecl* method,
                                  int line, int col) {
    Stmt** body = ALLOCATE(Stmt*, field_count + 1);
    int count = 0;
    for (int i = 0; i < field_count; i++) {
        Expr* value = fields[i].default_value;
        Expr* target;
        if (fields[i].is_static || !value) continue;
        target = create_member_access_expr(create_this_expr(NULL, value->line, value->column),
                                           strdup(fields[i].name), false, NULL, 0,
                                           value->line, value->column);
        body[count++] = create_assignment_stmt(target, value, value->line, value->column);
        fields[i].default_value = NULL;
    }
    if (count == 0) {
        free(body);
        return false;
    }
    memset(method, 0, sizeof(*method));
    method->name = strdup(FIELD_DEFAULTS_METHOD);
    method->parameters = ALLOCATE(Parameter, 1);
    method->return_type = TYPE_VOID;
    method->access = ACCESS_PUBLIC;
    method->body = create_block_stmt(body, count, line, col);
    return true;
}

static Stmt* class_rest(Parser* parser, char* class_name, const char* constructor_name,
                        int line, int col);

static Stmt* class_declaration(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    consume(parser, TOKEN_IDENTIFIER, "Expected a class or struct name");
    char* class_name = copy_identifier(&parser->previous);

    // Check for generic type parameters: Class List<T> or Class Map<K, V>
    if (match(parser, TOKEN_LESS)) {
        int type_param_count = 0;
        TypeParam* type_params = parse_type_params(parser, &type_param_count);
        const Token first = parser->current;
        Stmt* stmt = class_rest(parser, class_name, class_name, line, col);
        stmt->as.class_stmt.type_params = type_params;
        stmt->as.class_stmt.type_param_count = type_param_count;
        keep_template(parser, class_name, STMT_CLASS, type_params, type_param_count, &first, line, col);
        return stmt;
    }
    return class_rest(parser, class_name, class_name, line, col);
}

/* Everything after the name and the type parameters. In an instance of a
 * template, constructors have the name of the template. */
static Stmt* class_rest(Parser* parser, char* class_name, const char* constructor_name,
                        int line, int col) {
    // Check for inheritance
    char* parent_name = NULL;
    if (match(parser, TOKEN_EXTENDS)) {
        consume(parser, TOKEN_IDENTIFIER, "Expected parent class name after 'extends'");
        parent_name = copy_identifier(&parser->previous);
    }

    // Optional trait list: class Point implements Printable, Comparable { ... }
    char** implements = NULL;
    int implements_count = 0;
    if (match(parser, TOKEN_IMPLEMENTS)) {
        implements = parse_implements_list(parser, &implements_count);
    }

    consume(parser, TOKEN_LBRACE, "Expected '{' before class body");

    // Parse fields and methods
    int field_capacity = 8;
    int field_count = 0;
    FieldDecl* fields = ALLOCATE(FieldDecl, field_capacity);

    int method_capacity = 8;
    int method_count = 0;
    MethodDecl* methods = ALLOCATE(MethodDecl, method_capacity);

    while (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)) {
        // Parse member modifiers in any order.
        AccessModifier access = ACCESS_PUBLIC;
        bool saw_access_modifier = false;
        bool is_static = false;
        bool is_abstract_method = false;
        ClassFieldBindingKind binding_kind = CLASS_FIELD_BINDING_LEGACY;
        bool has_binding_keyword = false;

        for (;;) {
            if (match(parser, TOKEN_PUBLIC)) {
                if (saw_access_modifier) {
                    error_at(parser, &parser->previous,
                             "Duplicate access modifier in class member declaration");
                }
                access = ACCESS_PUBLIC;
                saw_access_modifier = true;
                continue;
            }

            if (match(parser, TOKEN_PRIVATE)) {
                if (saw_access_modifier) {
                    error_at(parser, &parser->previous,
                             "Duplicate access modifier in class member declaration");
                }
                access = ACCESS_PRIVATE;
                saw_access_modifier = true;
                continue;
            }

            if (match(parser, TOKEN_PROTECTED)) {
                if (saw_access_modifier) {
                    error_at(parser, &parser->previous,
                             "Duplicate access modifier in class member declaration");
                }
                access = ACCESS_PROTECTED;
                saw_access_modifier = true;
                continue;
            }

            if (match(parser, TOKEN_STATIC)) {
                if (is_static) {
                    error_at(parser, &parser->previous,
                             "Duplicate 'static' in class member declaration");
                }
                is_static = true;
                continue;
            }

            if (match(parser, TOKEN_ABSTRACT)) {
                if (is_abstract_method) {
                    error_at(parser, &parser->previous,
                             "Duplicate 'abstract' in class member declaration");
                }
                is_abstract_method = true;
                continue;
            }

            if (match(parser, TOKEN_LET)) {
                if (has_binding_keyword) {
                    error_at(parser, &parser->previous,
                             "Duplicate field binding keyword in class member declaration");
                }
                binding_kind = CLASS_FIELD_BINDING_LET;
                has_binding_keyword = true;
                continue;
            }

            if (match(parser, TOKEN_MUT)) {
                if (has_binding_keyword) {
                    error_at(parser, &parser->previous,
                             "Duplicate field binding keyword in class member declaration");
                }
                binding_kind = CLASS_FIELD_BINDING_MUT;
                has_binding_keyword = true;
                continue;
            }

            if (match(parser, TOKEN_CONST)) {
                if (has_binding_keyword) {
                    error_at(parser, &parser->previous,
                             "Duplicate field binding keyword in class member declaration");
                }
                binding_kind = CLASS_FIELD_BINDING_CONST;
                has_binding_keyword = true;
                continue;
            }

            break;
        }

        if (check(parser, TOKEN_FUNC)) {
            if (has_binding_keyword) {
                error_at_current(parser,
                    "Use 'func' for methods and 'let', 'mut', or 'const' for fields");
            }
            advance(parser);

            // Method declaration
            // TOKEN_PRINT and TOKEN_UNION_KW are accepted contextually: `print` is a
            // statement keyword and `union` is a top-level declaration keyword,
            // but both are unambiguous as a method name here (a class body after
            // `func` expects a name), and postfix member-access parsing already
            // treats `.print()` / `.union()` as ordinary calls.
            bool rejected_legacy_constructor = false;
            if (match(parser, TOKEN_NEW)) {
                error_at(parser, &parser->previous,
                    "Constructor declarations must use the class name; 'new' is only for allocation expressions");
                rejected_legacy_constructor = true;
            } else if (!match(parser, TOKEN_IDENTIFIER) &&
                       !match(parser, TOKEN_PRINT) &&
                       !match(parser, TOKEN_UNION_KW)) {
                error_at_current(parser, "Expected method name");
                continue;
            }

            if (method_count >= method_capacity) {
                method_capacity = GROW_CAPACITY(method_capacity);
                methods = GROW_ARRAY(MethodDecl, methods, method_count, method_capacity);
            }

            Token method_name_token = parser->previous;

            // Keep parsing after the targeted legacy-syntax diagnostic so one
            // bad constructor does not cascade into unrelated parse errors.
            methods[method_count].name = rejected_legacy_constructor
                ? strdup(class_name)
                : copy_identifier(&method_name_token);

            methods[method_count].is_constructor =
                is_constructor_name(constructor_name, methods[method_count].name);
            if (methods[method_count].is_constructor && class_name != constructor_name) {
                free(methods[method_count].name);
                methods[method_count].name = strdup(class_name);
            }

            consume(parser, TOKEN_LPAREN, "Expected '(' after method name");

            // Parse parameters
            int param_capacity = 8;
            int param_count = 0;
            Parameter* params = ALLOCATE(Parameter, param_capacity);
            bool has_self = false;

            if (!check(parser, TOKEN_RPAREN)) {
                do {
                    if (param_count >= param_capacity) {
                        param_capacity = GROW_CAPACITY(param_capacity);
                        params = GROW_ARRAY(Parameter, params, param_count, param_capacity);
                    }

                    consume(parser, TOKEN_IDENTIFIER, "Expected parameter name");
                    params[param_count].name = copy_identifier(&parser->previous);

                    consume(parser, TOKEN_COLON, "Expected ':' after parameter name");
                    char* param_class_name = NULL;
                    params[param_count].type = parse_parameter_type(
                        parser, &param_class_name, &params[param_count].ownership);
                    params[param_count].class_name = param_class_name;
                    params[param_count].type_info = take_pending_fn_type_info();

                    if (param_count == 0 && !has_self && !is_static &&
                        is_receiver(&params[0])) {
                        if (!param_class_name || (strcmp(param_class_name, class_name) != 0 &&
                                                  strcmp(param_class_name, constructor_name) != 0))
                            error_at(parser, &parser->previous,
                                     "'self' must have the type that the method belongs to");
                        has_self = true;
                        free_receiver(&params[0]);
                        continue;
                    }
                    param_count++;
                } while (match(parser, TOKEN_COMMA));
            }

            consume(parser, TOKEN_RPAREN, "Expected ')' after parameters");

            methods[method_count].return_type = TYPE_VOID;
            methods[method_count].return_class_name = NULL;
            methods[method_count].return_type_info = NULL;
            if (match(parser, TOKEN_ARROW)) {
                char* method_return_class = NULL;
                methods[method_count].return_type = parse_type_with_class(parser, &method_return_class);
                methods[method_count].return_class_name = method_return_class;
                methods[method_count].return_type_info = take_pending_fn_type_info();
            }
            methods[method_count].parameters = params;
            methods[method_count].param_count = param_count;
            methods[method_count].is_static = is_static;
            methods[method_count].access = access;
            methods[method_count].is_abstract = is_abstract_method;

            if (is_abstract_method) {
                /* Abstract methods have no body — just end with semicolon */
                methods[method_count].body = NULL;
                match(parser, TOKEN_SEMICOLON);
            } else {
                const bool outer_self = parser->self_is_this;
                parser->self_is_this = has_self;
                if (match(parser, TOKEN_FAT_ARROW)) {
                    methods[method_count].body = expression_body(
                        parser, method_name_token.line, method_name_token.column);
                } else {
                    consume(parser, TOKEN_LBRACE, "Expected '{' before method body");
                    methods[method_count].body = block_statement(parser);
                }
                parser->self_is_this = outer_self;
            }

            method_count++;
        } else if (has_binding_keyword) {
            if (is_abstract_method) {
                error_at_current(parser, "'abstract' can only be used on methods");
            }

            consume(parser, TOKEN_IDENTIFIER, "Expected field name after field modifiers");
            Token name_token = parser->previous;
            consume(parser, TOKEN_COLON, "Expected ':' after field name");

            FieldDecl* field = append_class_field_slot(&fields, &field_count, &field_capacity);
            char* field_class_name = NULL;
            DataType field_type = parse_type_with_class(parser, &field_class_name);
            init_class_field_decl(field, &name_token, field_type, field_class_name,
                                  is_static, access, binding_kind);

            if (match(parser, TOKEN_ASSIGN)) {
                field->default_value = expression(parser);
            }

            match(parser, TOKEN_SEMICOLON);
        } else if (check(parser, TOKEN_IDENTIFIER) && token_text_equals(&parser->current, "field") &&
                   peek_next_token(parser).type != TOKEN_COLON) {
            if (is_abstract_method) {
                error_at_current(parser, "'abstract' can only be used on methods");
            }
            advance(parser);
            consume(parser, TOKEN_IDENTIFIER, "Expected field name after 'field'");
            Token name_token = parser->previous;

            consume(parser, TOKEN_COLON, "Expected ':' after field name");

            FieldDecl* field = append_class_field_slot(&fields, &field_count, &field_capacity);
            char* field_class_name = NULL;
            DataType field_type = parse_type_with_class(parser, &field_class_name);
            init_class_field_decl(field, &name_token, field_type, field_class_name,
                                  is_static, access, CLASS_FIELD_BINDING_LEGACY);

            if (match(parser, TOKEN_ASSIGN)) {
                field->default_value = expression(parser);
            }

            match(parser, TOKEN_SEMICOLON);
        } else if (match(parser, TOKEN_IDENTIFIER)) {
            if (is_abstract_method) {
                error_at_current(parser, "'abstract' can only be used on methods");
            }
            Token name_token = parser->previous;

            // Field declaration: name: Type;
            if (check(parser, TOKEN_COLON)) {
                consume(parser, TOKEN_COLON, "Expected ':' after field name");

                FieldDecl* field = append_class_field_slot(&fields, &field_count, &field_capacity);
                char* field_class_name = NULL;
                DataType field_type = parse_type_with_class(parser, &field_class_name);
                init_class_field_decl(field, &name_token, field_type, field_class_name,
                                      is_static, access, CLASS_FIELD_BINDING_LEGACY);

                // Optional default value
                if (match(parser, TOKEN_ASSIGN)) {
                    field->default_value = expression(parser);
                }

                // Trailing semicolon is optional, matching the 'field'-keyword
                // and modern 'let'/'mut'/'const' member paths above.
                // Struct fields may be separated by commas.
                if (!match(parser, TOKEN_SEMICOLON)) match(parser, TOKEN_COMMA);
            } else {
                error_at_current(parser, "Expected ':' after field name or 'func' for method");
            }
        } else {
            error_at_current(parser, "Expected field or method declaration in class body");
            advance(parser); // Skip the unexpected token
        }

        if (parser->panic_mode) {
            synchronize_block(parser);
        }
    }

    consume(parser, TOKEN_RBRACE, "Expected '}' after class body");

    if (method_count >= method_capacity)
        methods = GROW_ARRAY(MethodDecl, methods, method_count, method_count + 1);
    if (field_defaults_method(fields, field_count, &methods[method_count], line, col))
        method_count++;

    Stmt* stmt = create_class_stmt(class_name, parent_name, fields, field_count,
                                   methods, method_count, line, col);
    stmt->as.class_stmt.type_params = NULL;
    stmt->as.class_stmt.type_param_count = 0;
    stmt->as.class_stmt.implements = implements;
    stmt->as.class_stmt.implements_count = implements_count;
    return stmt;
}

static Stmt* include_statement(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;
    bool is_import = parser->previous.type == TOKEN_IMPORT;
    
    // The current token should be the string
    if (parser->current.type != TOKEN_STRING) {
        if (parser->current.type == TOKEN_IDENTIFIER) {
            error_at_current(parser,
                "Import paths must be string literals, e.g. import \"module/path\";");
        } else {
            error_at_current(parser,
                "Expected module path string literal after import/include");
        }
        return NULL;
    }
    
    // Extract string - the lexer should have already extracted it correctly
    // Make a deep copy immediately before any token advancement
    char* module_name = NULL;
    
    // Primary method: Use lexer's string_value (already extracted without quotes)
    if (parser->current.literal.string_value) {
        const char* str_val = parser->current.literal.string_value;
        size_t len = strlen(str_val);
        // Only use if length is reasonable and first char is printable ASCII
        if (len > 0 && len < 512 && str_val[0] >= 32 && str_val[0] < 127) {
            module_name = ALLOCATE(char, len + 1);
            if (module_name) {
                strcpy(module_name, str_val);
            }
        }
    }
    
    // Fallback: Extract from token start pointer (points into source)
    if (!module_name && parser->current.start && parser->current.length >= 3) {
        const char* start_ptr = parser->current.start;
        int total_len = parser->current.length;
        
        // Verify it looks like a valid string token
        if (start_ptr && start_ptr[0] == '"' && start_ptr[total_len - 1] == '"') {
            int content_len = total_len - 2;
            if (content_len > 0 && content_len < 512) {
                module_name = ALLOCATE(char, content_len + 1);
                if (module_name) {
                    memcpy(module_name, start_ptr + 1, content_len);
                    module_name[content_len] = '\0';
                }
            }
        }
    }
    
    if (!module_name) {
        error_at_current(parser, "Failed to extract module path from string token");
        return NULL;
    }

    /* Import/include path text is copied into the AST node above; it is not a
     * string literal expression, so ownership of the lexer buffer must end
     * here instead of being transferred to an AST node. */
    free(parser->current.literal.string_value);
    parser->current.literal.string_value = NULL;
    
    advance(parser); // Now consume the string token

    // Keep the full path for module resolution, just remove extension
    // "lib/skia/ui.cpx" -> "lib/skia/ui"
    // "lib/skia/ui.nd"  -> "lib/skia/ui" (backward compat)
    // "lib/skia/ui"     -> "lib/skia/ui" (unchanged)
    char* dot = strrchr(module_name, '.');
    if (dot && (strcmp(dot, ".cpx") == 0 || strcmp(dot, ".nd") == 0)) {
        *dot = '\0';
    }

    // Imports may optionally bind the module to a local alias:
    //     import "math/linear" as ml;
    // Includes retain their legacy path-only syntax.
    char* alias = NULL;
    if (is_import && match(parser, TOKEN_AS)) {
        consume(parser, TOKEN_IDENTIFIER, "Expected alias name after 'as'");
        alias = copy_identifier(&parser->previous);
    }

    // Semicolons are optional
    match(parser, TOKEN_SEMICOLON);
    return create_include_stmt(module_name, alias, is_import, line, col);
}

// Forward declarations for struct/enum/union parsing
static Stmt* enum_declaration(Parser* parser);
static Stmt* union_declaration(Parser* parser);
static Stmt* let_declaration(Parser* parser);
static Stmt* mut_declaration(Parser* parser);
static Stmt* const_declaration(Parser* parser);
static Stmt* impl_declaration(Parser* parser);

static bool starts_type_or_function(CpxTokenType type) {
    return type == TOKEN_FUNC || type == TOKEN_ASYNC || type == TOKEN_CLASS ||
           type == TOKEN_ABSTRACT || type == TOKEN_STRUCT || type == TOKEN_ENUM_KW ||
           type == TOKEN_UNION_KW || type == TOKEN_TRAIT || type == TOKEN_EXTERN;
}

static Stmt* declaration(Parser* parser) {
    if (check(parser, TOKEN_PRIVATE)) {
        report_unsupported_surface(parser, parser->current,
            "'private' is only supported for class members; an importing file sees every declaration");
        parser->panic_mode = false; /* the declaration after it is whole */
    }
    /* Every top-level declaration is public already. */
    if (match(parser, TOKEN_PUBLIC) && !starts_type_or_function(parser->current.type)) {
        error_at_current(parser, "Expected a function or type declaration after 'public'");
        return NULL;
    }

    /* Abstract keyword can precede Class */
    bool is_abstract_class = false;
    if (check(parser, TOKEN_ABSTRACT)) {
        advance(parser);
        is_abstract_class = true;
    }

    bool is_async = false;
    if (match(parser, TOKEN_ASYNC)) {
        is_async = true;
    }

    if (check(parser, TOKEN_IMPLEMENTS)) {
        Token token = parser->current;
        report_unsupported_surface(parser, token,
            "'implements' is only accepted in class declarations; use 'impl Trait for Type' or ':' constraints");
        return NULL;
    }

    if (match(parser, TOKEN_CLASS)) {
        Stmt* s = class_declaration(parser);
        if (s && is_abstract_class)
            s->as.class_stmt.is_abstract = true;
        return s;
    }

    if (is_abstract_class) {
        error_at_current(parser, "'Abstract' can only precede 'Class'");
    }

    if (match(parser, TOKEN_FUNC)) {
        Stmt* s = function_declaration(parser);
        if (s) s->as.function.is_async = is_async;
        return s;
    }

    if (match(parser, TOKEN_INCLUDE) || match(parser, TOKEN_IMPORT)) {
        return include_statement(parser);
    }

    if (match(parser, TOKEN_EXTERN)) {
        return extern_declaration(parser);
    }

    // Struct declaration: struct Name { ... }
    if (match(parser, TOKEN_STRUCT)) {
        return class_declaration(parser);
    }

    // Enum declaration: enum Name { ... }
    if (match(parser, TOKEN_ENUM_KW)) {
        return enum_declaration(parser);
    }

    // Union declaration: union Name { ... }
    if (match(parser, TOKEN_UNION_KW)) {
        return union_declaration(parser);
    }

    // Trait declaration: trait Name { func sig1(); ... }
    if (match(parser, TOKEN_TRAIT)) {
        return trait_statement(parser);
    }

    // Let declaration: let name: type = value  or  let name = value
    if (match(parser, TOKEN_LET)) {
        return let_declaration(parser);
    }

    // Const declaration: const name: type = value  or  const name = value
    if (match(parser, TOKEN_CONST)) {
        return const_declaration(parser);
    }

    // Mutable declaration: mut name: type = value
    if (match(parser, TOKEN_MUT)) {
        return mut_declaration(parser);
    }

    // Impl block: impl TypeName { func ... }  or  impl Trait for TypeName { ... }
    if (match(parser, TOKEN_IMPL)) {
        return impl_declaration(parser);
    }

    if (check(parser, TOKEN_SPAWN)) {
        Token token = parser->current;
        report_unsupported_surface(parser, token,
            "'spawn' blocks are not implemented yet");
        return NULL;
    }

    // Explicit allocation region: alloc { ... }
    if (check(parser, TOKEN_IDENTIFIER) && token_text_equals(&parser->current, "alloc")) {
        Token next = peek_next_token(parser);
        if (next.type == TOKEN_LBRACE) {
            int line = parser->current.line;
            int col = parser->current.column;
            advance(parser); /* consume alloc */
            consume(parser, TOKEN_LBRACE, "Expected '{' after 'alloc'");
            {
                Stmt* stmt = block_statement(parser);
                if (stmt && stmt->type == STMT_BLOCK) {
                    stmt->line = line;
                    stmt->column = col;
                    stmt->as.block.is_alloc_scope = true;
                }
                return stmt;
            }
        }
    }

    // Check for variable declaration (name: Type ...)
    // We only try to consume if we're sure it's a declaration
    if (check(parser, TOKEN_IDENTIFIER)) {
        // We need to peek two tokens ahead to distinguish:
        // - "name: Type" (declaration)
        // - "name <- value" or "name.member" or "name()" (expression statements)

        // Since we can't easily lookahead 2 tokens without consuming,
        // let's just check if the pattern looks like a declaration
        // by advancing and checking for COLON

        Token id_token = parser->current;
        advance(parser); // consume identifier

        if (check(parser, TOKEN_COLON)) {
            // This is a variable declaration - var_declaration expects identifier in previous
            return var_declaration(parser);
        }

        // Check for := (type inference declaration): x := expr
        if (check(parser, TOKEN_INFER_ASSIGN)) {
            advance(parser); // consume :=
            char* name = copy_identifier(&id_token);
            Expr* initializer = expression(parser);
            // Semicolons are optional
            match(parser, TOKEN_SEMICOLON);
            // Create declaration with TYPE_ERROR to signal type inference needed
            Stmt* stmt = create_declaration_stmt(name, TYPE_ERROR, initializer,
                                                 id_token.line, id_token.column);
            stmt->as.declaration.class_name = NULL;
            return stmt;
        }

        // Not a declaration - we consumed the identifier, so we need to handle this
        // as an expression/assignment statement. Parse the rest as expression.
        // Put the identifier into an expression and continue from there.

        char* var_name = copy_identifier(&id_token);
        Expr* expr = parse_name_expression(parser, var_name, id_token.line, id_token.column);

        // Now continue parsing the rest as postfix operations (., [])
        expr = postfix_with_expr(parser, expr);

        return finish_expression_statement(parser, expr);
    }

    return statement(parser);
}

static Stmt* extern_declaration(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    consume(parser, TOKEN_FUNC, "Expected 'func' after 'extern'");
    consume(parser, TOKEN_IDENTIFIER, "Expected function name after 'extern func'");
    char* name = copy_identifier(&parser->previous);

    consume(parser, TOKEN_LPAREN, "Expected '(' after function name");

    // Parameters
    int param_capacity = 8;
    int param_count = 0;
    Parameter* params = ALLOCATE(Parameter, param_capacity);

    if (!check(parser, TOKEN_RPAREN)) {
        do {
            if (param_count >= param_capacity) {
                param_capacity = GROW_CAPACITY(param_capacity);
                params = GROW_ARRAY(Parameter, params, param_count, param_capacity);
            }

            consume(parser, TOKEN_IDENTIFIER, "Expected parameter name");
            params[param_count].name = copy_identifier(&parser->previous);

            consume(parser, TOKEN_COLON, "Expected ':' after parameter name");
            char* param_class_name = NULL;
            params[param_count].type = parse_parameter_type(
                parser, &param_class_name, &params[param_count].ownership);
            params[param_count].class_name = param_class_name;
            /* Retain a `lambda(...) -> R` signature so calls through this
             * parameter can be arity-checked (see semantic.c). */
            params[param_count].type_info = take_pending_fn_type_info();

            param_count++;
        } while (match(parser, TOKEN_COMMA));
    }

    consume(parser, TOKEN_RPAREN, "Expected ')' after parameters");
    consume(parser, TOKEN_ARROW, "Expected '->' after parameters");

    char* ret_class_name = NULL;
    DataType return_type = parse_type_with_class(parser, &ret_class_name);

    // Semicolons are now optional
    match(parser, TOKEN_SEMICOLON);

    return create_extern_stmt(name, params, param_count, return_type, ret_class_name, line, col);
}

// ============================================================
// trait declaration: trait Name { func sig1() -> T; ... }
// ============================================================
static Stmt* trait_statement(Parser* parser) {
    int line = parser->previous.line;
    int col  = parser->previous.column;

    consume(parser, TOKEN_IDENTIFIER, "Expected trait name after 'trait'");
    char* name = copy_identifier(&parser->previous);

    /* Optional generic type params  <T, K: Comparable> */
    TypeParam* type_params = NULL;
    int type_param_count = 0;
    if (check(parser, TOKEN_LESS)) {
        advance(parser);
        type_params = parse_type_params(parser, &type_param_count);
    }

    consume(parser, TOKEN_LBRACE, "Expected '{' after trait name");

    /* Parse method signatures */
    int cap = 8, cnt = 0;
    TraitMethodDecl* methods = ALLOCATE(TraitMethodDecl, cap);

    while (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)) {
        /* Optional 'func' keyword */
        match(parser, TOKEN_FUNC);

        consume(parser, TOKEN_IDENTIFIER, "Expected method name in trait");
        char* mname = copy_identifier(&parser->previous);

        /* Parameters */
        consume(parser, TOKEN_LPAREN, "Expected '(' after method name");
        int pcap = 4, pcnt = 0;
        Parameter* params = ALLOCATE(Parameter, pcap);
        if (!check(parser, TOKEN_RPAREN)) {
            do {
                if (pcnt >= pcap) {
                    pcap = GROW_CAPACITY(pcap);
                    params = GROW_ARRAY(Parameter, params, pcnt, pcap);
                }
                consume(parser, TOKEN_IDENTIFIER, "Expected parameter name");
                params[pcnt].name = copy_identifier(&parser->previous);
                params[pcnt].type = TYPE_VOID;
                params[pcnt].class_name = NULL;
                params[pcnt].type_info = NULL;
                params[pcnt].ownership = OWNERSHIP_OWNED;
                if (match(parser, TOKEN_COLON)) {
                    params[pcnt].type = parse_parameter_type(
                        parser, &params[pcnt].class_name,
                        &params[pcnt].ownership);
                    params[pcnt].type_info = take_pending_fn_type_info();
                }
                if (pcnt == 0 && is_receiver(&params[0])) {
                    free_receiver(&params[0]); /* as in the methods of a class */
                    continue;
                }
                pcnt++;
            } while (match(parser, TOKEN_COMMA));
        }
        consume(parser, TOKEN_RPAREN, "Expected ')' after parameters");

        /* Return type */
        DataType ret = TYPE_VOID;
        char* ret_class = NULL;
        if (match(parser, TOKEN_ARROW)) {
            ret = parse_type_with_class(parser, &ret_class);
        }

        /* Optional default body or just semicolon */
        Stmt* default_body = NULL;
        bool has_default = false;
        if (match(parser, TOKEN_SEMICOLON)) {
            /* abstract method — no body */
        } else if (match(parser, TOKEN_LBRACE)) {
            has_default = true;
            default_body = block_statement(parser);
        } else {
            match(parser, TOKEN_SEMICOLON);  /* tolerate missing semicolons */
        }

        if (cnt >= cap) {
            cap = GROW_CAPACITY(cap);
            methods = GROW_ARRAY(TraitMethodDecl, methods, cnt, cap);
        }
        methods[cnt].name           = mname;
        methods[cnt].parameters     = params;
        methods[cnt].param_count    = pcnt;
        methods[cnt].return_type    = ret;
        methods[cnt].return_class_name = ret_class;
        methods[cnt].has_default    = has_default;
        methods[cnt].default_body   = default_body;
        cnt++;

        if (parser->panic_mode) {
            synchronize_block(parser);
        }
    }

    consume(parser, TOKEN_RBRACE, "Expected '}' after trait body");

    Stmt* stmt = (Stmt*)calloc(1, sizeof(Stmt));
    stmt->type   = STMT_TRAIT;
    stmt->line   = line;
    stmt->column = col;
    stmt->as.trait_stmt.name            = name;
    stmt->as.trait_stmt.methods         = methods;
    stmt->as.trait_stmt.method_count    = cnt;
    stmt->as.trait_stmt.type_params     = type_params;
    stmt->as.trait_stmt.type_param_count = type_param_count;
    generics_set_open_params(NULL, 0);
    stmt->as.trait_stmt.super_traits    = NULL;
    stmt->as.trait_stmt.super_count     = 0;
    return stmt;
}

static Stmt* enum_rest(Parser* parser, char* name, int line, int col);

// Parse enum declaration: enum Name<T> { Variant1, Variant2(type), Variant3(name: type) ... }
static Stmt* enum_declaration(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    consume(parser, TOKEN_IDENTIFIER, "Expected enum name after 'enum'");
    char* name = copy_identifier(&parser->previous);

    if (match(parser, TOKEN_LESS)) {
        int type_param_count = 0;
        TypeParam* type_params = parse_type_params(parser, &type_param_count);
        const Token first = parser->current;
        Stmt* stmt = enum_rest(parser, name, line, col);
        stmt->as.enum_stmt.type_params = type_params;
        stmt->as.enum_stmt.type_param_count = type_param_count;
        keep_template(parser, name, STMT_ENUM, type_params, type_param_count, &first, line, col);
        return stmt;
    }
    return enum_rest(parser, name, line, col);
}

/* One value a variant carries: `type` or `name: type`. */
static void parse_payload_field(Parser* parser, FieldDecl* field, int index) {
    Lexer ahead;
    memset(field, 0, sizeof(*field));
    init_lexer(&ahead, parser->current.start);
    if (check(parser, TOKEN_IDENTIFIER) &&
        (scan_token(&ahead), scan_token(&ahead).type == TOKEN_COLON)) {
        advance(parser);
        field->name = copy_identifier(&parser->previous);
        advance(parser); /* : */
    } else {
        char number[16];
        snprintf(number, sizeof(number), "%d", index);
        field->name = strdup(number);
    }
    if (check(parser, TOKEN_BITAND))
        error_at_current(parser, "An enum variant owns its values; it cannot hold a borrow");
    field->type = parse_type_with_class(parser, &field->class_name);
    field->type_info = take_pending_fn_type_info();
}

/* Everything after the name and the type parameters. */
static Stmt* enum_rest(Parser* parser, char* name, int line, int col) {
    consume(parser, TOKEN_LBRACE, "Expected '{' after enum name");

    int variant_capacity = 8;
    int variant_count = 0;
    EnumVariant* variants = ALLOCATE(EnumVariant, variant_capacity);

    while (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)) {
        if (variant_count >= variant_capacity) {
            variant_capacity = GROW_CAPACITY(variant_capacity);
            variants = GROW_ARRAY(EnumVariant, variants, variant_count, variant_capacity);
        }

        consume(parser, TOKEN_IDENTIFIER, "Expected variant name");
        variants[variant_count].name = copy_identifier(&parser->previous);
        variants[variant_count].payload = NULL;
        variants[variant_count].payload_count = 0;
        variants[variant_count].tag_value = -1;  // auto-assign

        // Check for payload: Variant(type1, type2, ...)
        if (match(parser, TOKEN_LPAREN)) {
            int payload_capacity = 4;
            int payload_count = 0;
            FieldDecl* payload = ALLOCATE(FieldDecl, payload_capacity);

            do {
                if (payload_count >= payload_capacity) {
                    payload_capacity = GROW_CAPACITY(payload_capacity);
                    payload = GROW_ARRAY(FieldDecl, payload, payload_count, payload_capacity);
                }
                parse_payload_field(parser, &payload[payload_count], payload_count);
                payload_count++;
            } while (match(parser, TOKEN_COMMA));

            consume(parser, TOKEN_RPAREN, "Expected ')' after variant payload");

            variants[variant_count].payload = payload;
            variants[variant_count].payload_count = payload_count;
        }

        variant_count++;

        // Allow comma or newline between variants
        match(parser, TOKEN_COMMA);
        match(parser, TOKEN_SEMICOLON);

        if (parser->panic_mode) {
            synchronize_block(parser);
        }
    }

    consume(parser, TOKEN_RBRACE, "Expected '}' after enum body");

    return create_enum_stmt(name, variants, variant_count, line, col);
}

// Parse union declaration: union Name { field: type, ... }
static Stmt* union_declaration(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    consume(parser, TOKEN_IDENTIFIER, "Expected union name after 'union'");
    char* name = copy_identifier(&parser->previous);

    consume(parser, TOKEN_LBRACE, "Expected '{' after union name");

    int field_capacity = 8;
    int field_count = 0;
    UnionField* fields = ALLOCATE(UnionField, field_capacity);

    while (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)) {
        if (field_count >= field_capacity) {
            field_capacity = GROW_CAPACITY(field_capacity);
            fields = GROW_ARRAY(UnionField, fields, field_count, field_capacity);
        }

        consume(parser, TOKEN_IDENTIFIER, "Expected field name");
        fields[field_count].name = copy_identifier(&parser->previous);

        consume(parser, TOKEN_COLON, "Expected ':' after field name");
        fields[field_count].type = parse_type(parser);
        fields[field_count].type_info = NULL;

        field_count++;

        match(parser, TOKEN_COMMA);
        match(parser, TOKEN_SEMICOLON);

        if (parser->panic_mode) {
            synchronize_block(parser);
        }
    }

    consume(parser, TOKEN_RBRACE, "Expected '}' after union body");

    return create_union_stmt(name, fields, field_count, line, col);
}

// Parse let declaration: let name: type = value  or  let name = value (inferred)
static Stmt* const_declaration(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    consume(parser, TOKEN_IDENTIFIER, "Expected constant name after 'const'");
    Token id_token = parser->previous;
    char* name = copy_identifier(&id_token);

    DataType type = TYPE_ERROR;
    char* class_name = NULL;
    TypeInfo* type_info = NULL;

    if (match(parser, TOKEN_COLON)) {
        // Explicit type: const NAME: Type = value
        type = parse_type_with_class(parser, &class_name);
        type_info = take_pending_fn_type_info();
    }

    // const declarations MUST have an initializer
    consume(parser, TOKEN_ASSIGN, "Expected '=' after const declaration (constants require an initializer)");
    Expr* initializer = expression(parser);

    match(parser, TOKEN_SEMICOLON);

    Stmt* stmt = create_declaration_stmt(name, type, initializer, line, col);
    stmt->type = STMT_CONST_DECL;
    stmt->as.declaration.class_name = class_name;
    stmt->as.declaration.type_info = type_info;
    stmt->as.declaration.is_const = true;
    stmt->as.declaration.is_mutable = false;
    return stmt;
}

static Stmt* impl_declaration(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    consume(parser, TOKEN_IDENTIFIER, "Expected type name after 'impl'");
    char* target_name = copy_identifier(&parser->previous);

    // Optional trait implementation: impl Printable for MyType { ... }
    char* trait_name = NULL;
    if (match(parser, TOKEN_FOR)) {
        trait_name = target_name;
        consume(parser, TOKEN_IDENTIFIER, "Expected type name after 'for'");
        target_name = copy_identifier(&parser->previous);
    }

    if (!check(parser, TOKEN_LBRACE)) {
        error_at_current(parser, check(parser, TOKEN_LESS)
            ? "'impl' for a generic class is not supported; declare the methods in the class"
            : "Expected '{' after impl target");
        free(trait_name);
        free(target_name);
        return NULL;
    }

    Stmt* stmt = (Stmt*)calloc(1, sizeof(Stmt));
    stmt->type = STMT_IMPL;
    stmt->line = line;
    stmt->column = col;
    stmt->as.impl_stmt.trait_name = trait_name;
    stmt->as.impl_stmt.body = class_rest(parser, target_name, target_name, line, col);
    if (stmt->as.impl_stmt.body->as.class_stmt.field_count > 0)
        error_at(parser, &parser->previous, "An 'impl' block can only declare methods");
    return stmt;
}

static Stmt* let_declaration(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    consume(parser, TOKEN_IDENTIFIER, "Expected variable name after 'let'");
    Token id_token = parser->previous;
    char* name = copy_identifier(&id_token);

    DataType type = TYPE_ERROR;
    char* class_name = NULL;
    TypeInfo* type_info = NULL;

    if (match(parser, TOKEN_COLON)) {
        // Explicit type: let name: type = value
        type = parse_type_with_class(parser, &class_name);
        type_info = take_pending_fn_type_info();
    }

    Expr* initializer = NULL;
    if (match(parser, TOKEN_ASSIGN)) {
        initializer = expression(parser);
    } else if (type == TYPE_ERROR) {
        error_at_current(parser, "Type inference requires an initializer: let name = value");
    }

    match(parser, TOKEN_SEMICOLON);

    Stmt* stmt = create_declaration_stmt(name, type, initializer, line, col);
    stmt->as.declaration.class_name = class_name;
    stmt->as.declaration.type_info = type_info;
    stmt->as.declaration.is_mutable = false;
    return stmt;
}

static Stmt* mut_declaration(Parser* parser) {
    int line = parser->previous.line;
    int col = parser->previous.column;

    consume(parser, TOKEN_IDENTIFIER, "Expected variable name after 'mut'");
    {
        Token id_token = parser->previous;
        char* name = copy_identifier(&id_token);
        char* class_name = NULL;
        Expr* initializer = NULL;
        DataType type;
        TypeInfo* type_info = NULL;

        consume(parser, TOKEN_COLON, "Expected ':' after mutable variable name");
        type = parse_type_with_class(parser, &class_name);
        type_info = take_pending_fn_type_info();

        if (match(parser, TOKEN_ASSIGN)) {
            initializer = expression(parser);
        }

        match(parser, TOKEN_SEMICOLON);

        {
            Stmt* stmt = create_declaration_stmt(name, type, initializer, line, col);
            stmt->as.declaration.class_name = class_name;
            stmt->as.declaration.type_info = type_info;
            stmt->as.declaration.is_mutable = true;
            return stmt;
        }
    }
}

Stmt** parse(Parser* parser, int* stmt_count) {
    int capacity = 16;
    int count = 0;
    Stmt** statements = ALLOCATE(Stmt*, capacity);
    
    while (!match(parser, TOKEN_EOF)) {
        if (count >= capacity) {
            capacity = GROW_CAPACITY(capacity);
            statements = GROW_ARRAY(Stmt*, statements, count, capacity);
        }
        
        statements[count] = declaration(parser);
        if (statements[count]) statements[count]->file = report_file();
        count++;

        if (parser->panic_mode) {
            synchronize(parser);
        }
    }
    
    drop_pending_fn_type_info();
    *stmt_count = count;
    return statements;
}

/* Parses the text of a template with its parameters bound to one instance. */
static Stmt* parse_instance(const GenericInstance* instance, const GenericTemplate* from) {
    Lexer lexer;
    Parser parser;
    char* name = strdup(instance->name);
    Stmt* stmt;
    init_lexer(&lexer, from->text);
    lexer.line = from->line;
    lexer.column = from->column;
    report_set_file(from->file);
    init_parser(&parser, &lexer);
    if (from->kind == STMT_CLASS) {
        stmt = class_rest(&parser, name, from->name, from->decl_line, from->decl_column);
    } else if (from->kind == STMT_ENUM) {
        stmt = enum_rest(&parser, name, from->decl_line, from->decl_column);
        stmt->as.enum_stmt.template_name = strdup(from->name);
    } else {
        stmt = function_rest(&parser, name, from->decl_line, from->decl_column);
    }
    parser_destroy(&parser);
    if (stmt) stmt->file = from->file;
    report_set_file(0);
    return stmt;
}

bool parse_generic_instances(Stmt*** statements, int* stmt_count) {
    enum { INSTANCE_LIMIT = 1000 };
    Stmt** made = NULL;
    bool ok = true;

    /* An instance can ask for more of them. */
    for (int i = 0; ok && i < generics_instance_count(); i++) {
        const GenericInstance instance = *generics_instance(i);
        const GenericTemplate* from = generics_find_template(instance.base);
        char message[320];
        message[0] = '\0';
        if (!from)
            snprintf(message, sizeof(message), "'%.200s' has no type parameters", instance.base);
        else if (from->param_count != instance.arg_count)
            snprintf(message, sizeof(message), "'%.200s' has %d type parameter(s), but got %d",
                     instance.base, from->param_count, instance.arg_count);
        else if (i >= INSTANCE_LIMIT)
            snprintf(message, sizeof(message), "Too many instances of generic declarations, "
                     "the last one is '%.200s'", instance.spelling);
        if (message[0]) {
            report_error(instance.line, instance.column, message);
            ok = i < INSTANCE_LIMIT;
            made = GROW_ARRAY(Stmt*, made, i, i + 1);
            made[i] = NULL;
            continue;
        }
        generics_bind(i);
        made = GROW_ARRAY(Stmt*, made, i, i + 1);
        made[i] = parse_instance(&instance, from);
        generics_bind(-1);
    }

    for (int i = 0; i < generics_open_use_count(); i++) {
        const GenericOpenUse* use = generics_open_use(i);
        const GenericTemplate* from = generics_find_template(use->base);
        char message[320];
        if (!from || from->param_count == use->arg_count) continue;
        snprintf(message, sizeof(message), "'%.200s' has %d type parameter(s), but got %d",
                 use->base, from->param_count, use->arg_count);
        report_set_file(use->file);
        report_error(use->line, use->column, message);
        report_set_file(0);
    }

    /* The instances are compiled in place of their template. The template stays,
     * because generic code that nothing uses may still name it; if it has no
     * instance, it is checked as far as that is possible without types. */
    if (generics_instance_count() > 0) {
        const int total = ok ? generics_instance_count() : INSTANCE_LIMIT;
        Stmt** merged = ALLOCATE(Stmt*, *stmt_count + total);
        int count = 0;
        for (int s = 0; s < *stmt_count; s++) {
            Stmt* stmt = (*statements)[s];
            const char* name = NULL;
            if (stmt && stmt->type == STMT_FUNCTION && stmt->as.function.type_param_count > 0)
                name = stmt->as.function.name;
            else if (stmt && stmt->type == STMT_CLASS && stmt->as.class_stmt.type_param_count > 0)
                name = stmt->as.class_stmt.name;
            else if (stmt && stmt->type == STMT_ENUM && stmt->as.enum_stmt.type_param_count > 0)
                name = stmt->as.enum_stmt.name;
            for (int i = 0; name && i < total; i++) {
                if (!made[i] || strcmp(generics_instance(i)->base, name) != 0) continue;
                merged[count++] = made[i];
                made[i] = NULL;
                stmt->instantiated = true;
            }
            merged[count++] = stmt;
        }
        for (int i = 0; i < total; i++)
            if (made[i]) free_stmt(made[i]);
        free(*statements);
        *statements = merged;
        *stmt_count = count;
    }
    free(made);
    generics_reset();
    g_result_is_declared = g_builtin_result_used = false;
    return !had_error;
}

void parser_destroy(Parser* parser) {
    if (!parser) return;
    /* The current token has not been transferred into an AST node. The
     * previous string token, when any, is owned by the parsed AST. */
    if (parser->current.type == TOKEN_STRING &&
        parser->current.literal.string_value) {
        free(parser->current.literal.string_value);
        parser->current.literal.string_value = NULL;
    }
    parser->lexer = NULL;
    parser->source = NULL;
}
