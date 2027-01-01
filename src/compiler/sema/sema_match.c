/* Match: patterns, the names they bind, and which values they cover. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"

static void match_error(const Expr* at, const char* format, const char* a, const char* b) {
    char msg[512];
    snprintf(msg, sizeof(msg), format, a, b);
    report_semantic_error(at->line, at->column, msg);
}

static ClassSymbol* class_of(SemanticAnalyzer* analyzer, const TypeInfo* type) {
    return type->base == TYPE_CLASS && type->type_name
        ? lookup_class(analyzer->symbols, type->type_name) : NULL;
}

static bool is_range(const Expr* expr) {
    return expr->type == EXPR_BINARY && (expr->as.binary.operator == TOKEN_RANGE ||
                                         expr->as.binary.operator == TOKEN_RANGE_INCLUSIVE);
}

static TypeInfo* field_type(const FieldSymbol* field) {
    if (field->type_info) return clone_type_info(field->type_info);
    if (field->class_name) return create_named_type(field->type, field->class_name);
    return create_type_info(field->type);
}

/* ── Patterns ────────────────────────────────────────────────────────── */

/* In a generic declaration that nothing uses: a type whose arguments are not
 * known. It has no variants; its patterns only say which names they bind. */
bool sema_is_open_type(SemanticAnalyzer* analyzer, const TypeInfo* type) {
    const ClassSymbol* cls = class_of(analyzer, type);
    if (type->base == TYPE_ERROR) return true;
    return analyzer->in_template && type->base == TYPE_CLASS && !is_array_type(type) &&
           (!cls || (cls->has_payloads && cls->field_count == 0));
}

/* `name`, `name(...)`, `Enum.name` or `Enum.name(...)`. */
typedef struct {
    const char* name;
    const char* qualifier; /* the enum, if it is written */
    Expr** parts;
    int part_count;
    bool has_parts;
} VariantPattern;

static bool read_variant(const Expr* pattern, VariantPattern* out) {
    memset(out, 0, sizeof(*out));
    if (pattern->type == EXPR_VARIABLE) {
        out->name = pattern->as.variable.name;
    } else if (pattern->type == EXPR_CALL && pattern->as.call.callee &&
               pattern->as.call.callee->type == EXPR_VARIABLE) {
        out->name = pattern->as.call.callee->as.variable.name;
        out->parts = pattern->as.call.arguments;
        out->part_count = pattern->as.call.arg_count;
        out->has_parts = true;
    } else if (pattern->type == EXPR_MEMBER_ACCESS && pattern->as.member.object &&
               pattern->as.member.object->type == EXPR_VARIABLE) {
        out->name = pattern->as.member.member_name;
        out->qualifier = pattern->as.member.object->as.variable.name;
        out->parts = pattern->as.member.arguments;
        out->part_count = pattern->as.member.arg_count;
        out->has_parts = pattern->as.member.is_method_call;
    }
    return out->name != NULL;
}

/* Releases the nodes that named the variant; its parts live on. */
static void drop_variant_name(Expr* pattern) {
    if (pattern->type == EXPR_VARIABLE) {
        free(pattern->as.variable.name);
    } else if (pattern->type == EXPR_CALL) {
        free_expr(pattern->as.call.callee);
        free(pattern->as.call.name);
    } else {
        free_expr(pattern->as.member.object);
        free(pattern->as.member.member_name);
    }
}

static void bind_name(SemanticAnalyzer* analyzer, Expr* pattern, const TypeInfo* type) {
    const char* name = pattern->as.variable.name;
    Symbol* symbol;
    if (strcmp(name, "_") == 0) return;
    if (!add_symbol(analyzer->symbols, name, SYMBOL_VARIABLE, type->base, analyzer->scope_depth)) {
        match_error(pattern, "'%s' is bound twice in one pattern%s", name, "");
        return;
    }
    symbol = lookup_symbol(analyzer->symbols, name);
    symbol->is_initialized = true;
    symbol->is_mutable = false;
    sema_apply_element_to_symbol(analyzer, symbol, type);
    sema_declare_array_element(symbol, type->type_name, type);

    pattern->data_type = type->base;
    free(pattern->class_name);
    pattern->class_name = type->type_name ? strdup(type->type_name) : NULL;
    free_type_info(pattern->type_info);
    pattern->type_info = clone_type_info(type);
}

static bool is_constant(const Expr* expr) {
    if (expr->type == EXPR_UNARY && expr->as.unary.operator == TOKEN_MINUS)
        return expr->as.unary.operand->type == EXPR_LITERAL;
    if (is_range(expr)) return is_constant(expr->as.binary.left) && is_constant(expr->as.binary.right);
    return expr->type == EXPR_LITERAL;
}

/* A pattern that is compared with a value of `type`. */
static void check_value_pattern(SemanticAnalyzer* analyzer, Expr* pattern, const TypeInfo* type,
                                bool nested) {
    DataType have;
    char msg[320];
    if (nested && pattern->type != EXPR_MEMBER_ACCESS && !is_constant(pattern)) {
        report_semantic_error(pattern->line, pattern->column,
            "Inside a variant, a pattern is a variant, a literal, a range, a name or '_'");
        return;
    }
    sema_analyze_expr(analyzer, pattern);
    have = pattern->data_type;
    if (have == TYPE_ERROR || type->base == TYPE_ERROR) return;
    if (nested && !is_constant(pattern)) {
        report_semantic_error(pattern->line, pattern->column,
                              "A pattern inside a variant cannot read a variable");
        return;
    }
    if (is_range(pattern)) {
        if (type_is_numeric(type->base)) return;
    } else if (have == TYPE_CLASS && type->base == TYPE_CLASS) {
        const ClassSymbol* cls = class_of(analyzer, type);
        if (pattern->class_name && type->type_name &&
            strcmp(pattern->class_name, type->type_name) != 0) {
            report_type_error(pattern->line, pattern->column,
                              "Match pattern belongs to a different enum type");
            return;
        }
        if (!cls || !cls->has_payloads) return;
    } else if ((type_is_numeric(have) && type_is_numeric(type->base)) ||
               types_compatible(have, type->base)) {
        return;
    }
    snprintf(msg, sizeof(msg), "A pattern of type %s cannot match a value of type %s",
             is_range(pattern) ? "Range" : datatype_to_string(have), datatype_to_string(type->base));
    report_type_error(pattern->line, pattern->column, msg);
}

static void check_pattern(SemanticAnalyzer* analyzer, Expr* pattern, const TypeInfo* type,
                          bool nested);

/* Patterns for the values of a variant. */
static void check_parts(SemanticAnalyzer* analyzer, const Expr* pattern,
                        const ClassSymbol* variant) {
    const NewExpr* made = &pattern->as.new_expr;
    if (!sema_check_variant_arity(pattern, variant, made->arg_count)) return;
    for (int i = 0; i < made->arg_count; i++) {
        TypeInfo* type = field_type(&variant->fields[i]);
        check_pattern(analyzer, made->arguments[i], type, true);
        free_type_info(type);
    }
}

static void bind_open_names(SemanticAnalyzer* analyzer, Expr* pattern, const TypeInfo* unknown,
                            bool nested) {
    VariantPattern named;
    if (!read_variant(pattern, &named)) return;
    if (pattern->type == EXPR_VARIABLE && nested) bind_name(analyzer, pattern, unknown);
    for (int i = 0; i < named.part_count; i++)
        bind_open_names(analyzer, named.parts[i], unknown, true);
}

static bool has_variant(const ClassSymbol* cls, const char* name) {
    for (int i = 0; cls && i < cls->enum_variant_count; i++)
        if (strcmp(cls->enum_variants[i], name) == 0) return true;
    return false;
}

static void check_pattern(SemanticAnalyzer* analyzer, Expr* pattern, const TypeInfo* type,
                          bool nested) {
    ClassSymbol* cls = class_of(analyzer, type);
    ClassSymbol* variant;
    VariantPattern named;

    if (pattern->type == EXPR_NEW) { /* seen before, in a loop that is analyzed twice */
        variant = lookup_class(analyzer->symbols, pattern->as.new_expr.class_name);
        if (variant && variant->is_variant && variant->parent == cls) {
            check_parts(analyzer, pattern, variant);
            return;
        }
    }
    if (!read_variant(pattern, &named)) {
        check_value_pattern(analyzer, pattern, type, nested);
        return;
    }
    if (pattern->type == EXPR_VARIABLE && nested && !has_variant(cls, named.name)) {
        bind_name(analyzer, pattern, type);
        return;
    }
    if (cls && cls->is_enum && cls->template_name && !named.has_parts &&
        has_variant(cls, named.name) &&
        (!named.qualifier || strcmp(named.qualifier, cls->template_name) == 0)) {
        /* `On` and `Flag.On` mean the variant of this instance of Flag<T>. */
        char* variant_name = strdup(named.name);
        drop_variant_name(pattern);
        pattern->type = EXPR_MEMBER_ACCESS;
        memset(&pattern->as, 0, sizeof(pattern->as));
        pattern->as.member.object = create_variable_expr(strdup(cls->name), pattern->line,
                                                         pattern->column);
        pattern->as.member.member_name = variant_name;
        sema_analyze_expr(analyzer, pattern);
        return;
    }
    if (!cls || !cls->has_payloads) {
        if (nested && pattern->type == EXPR_VARIABLE) sema_analyze_expr(analyzer, pattern);
        else check_value_pattern(analyzer, pattern, type, nested);
        return;
    }

    if (named.qualifier && strcmp(named.qualifier, cls->name) != 0 &&
        (!cls->template_name || strcmp(named.qualifier, cls->template_name) != 0)) {
        report_type_error(pattern->line, pattern->column,
                          "Match pattern belongs to a different enum type");
        return;
    }
    variant = lookup_variant(analyzer->symbols, cls, named.name);
    if (!variant) {
        match_error(pattern, "'%s' is not a variant of enum '%s'", named.name, cls->name);
        return;
    }
    if (!named.has_parts && variant->field_count > 0) {
        (void)sema_check_variant_arity(pattern, variant, 0);
        return;
    }
    drop_variant_name(pattern);
    sema_make_variant(pattern, variant, named.parts, named.part_count);
    pattern->data_type = TYPE_CLASS;
    free(pattern->class_name);
    pattern->class_name = strdup(cls->name);
    check_parts(analyzer, pattern, variant);
}

/* ── Coverage ────────────────────────────────────────────────────────── */

/* A row of patterns that still have to match, one per column. NULL takes
 * everything. */
typedef const Expr** Row;

static const Expr* plain(const Expr* pattern) {
    return pattern && pattern->type == EXPR_VARIABLE ? NULL : pattern;
}

static bool int_constant(const Expr* expr, int64_t* out) {
    if (expr->type == EXPR_UNARY && expr->as.unary.operator == TOKEN_MINUS &&
        int_constant(expr->as.unary.operand, out)) {
        *out = (int64_t)(0 - (uint64_t)*out);
        return true;
    }
    if (expr->type != EXPR_LITERAL) return false;
    if (expr->as.literal.type == TYPE_BOOL) *out = expr->as.literal.value.bool_value;
    else if (type_is_integer(expr->as.literal.type)) *out = expr->as.literal.value.int_value;
    else return false;
    return true;
}

static bool int_bounds(const Expr* expr, int64_t* low, int64_t* high) {
    if (!is_range(expr)) {
        if (!int_constant(expr, low)) return false;
        *high = *low;
        return true;
    }
    if (!int_constant(expr->as.binary.left, low) || !int_constant(expr->as.binary.right, high))
        return false;
    if (expr->as.binary.operator == TOKEN_RANGE) {
        if (*high == INT64_MIN) return false;
        (*high)--;
    }
    return *low <= *high;
}

/* Does `wide` take every value that `narrow` takes? False if that is unknown. */
static bool covers(const Expr* wide, const Expr* narrow) {
    int64_t a, b, c, d;
    if (int_bounds(wide, &a, &b) && int_bounds(narrow, &c, &d)) return a <= c && d <= b;
    if (wide->type != EXPR_LITERAL || narrow->type != EXPR_LITERAL ||
        wide->as.literal.type != narrow->as.literal.type)
        return false;
    if (wide->as.literal.type == TYPE_STRING)
        return strcmp(wide->as.literal.value.string_value,
                      narrow->as.literal.value.string_value) == 0;
    return type_is_float(wide->as.literal.type) &&
           wide->as.literal.value.float_value == narrow->as.literal.value.float_value;
}

typedef struct {
    DataType    base;
    const char* name;
} ColumnType;

static bool useful(SemanticAnalyzer* analyzer, const Row* rows, int row_count,
                   const ColumnType* types, int columns, const Expr** wanted);

/* Looks only at values whose first column is the variant (with `parts`, NULL
 * for any) or, without one, the constant `value`. NULL stands for a value that
 * no row names. */
static bool useful_for(SemanticAnalyzer* analyzer, const Row* rows, int row_count,
                       const ColumnType* types, int columns, const Expr** wanted,
                       const ClassSymbol* variant, Expr** parts, const Expr* value) {
    int arity = variant ? variant->field_count : 0;
    int width = arity + columns - 1;
    const Expr** cells = ALLOCATE(const Expr*, (size_t)(row_count + 1) * (size_t)(width + 1));
    Row* kept = ALLOCATE(Row, row_count + 1);
    ColumnType* kept_types = ALLOCATE(ColumnType, width + 1);
    int count = 0;
    bool result;

    for (int i = 0; i < arity; i++) {
        kept_types[i].base = variant->fields[i].type;
        kept_types[i].name = variant->fields[i].class_name;
    }
    for (int i = 1; i < columns; i++) kept_types[arity + i - 1] = types[i];
    for (int r = 0; r <= row_count; r++) {
        const Expr** from = r < row_count ? rows[r] : wanted;
        const Expr* head = plain(from[0]);
        const Expr** to = cells + (size_t)count * (size_t)(width + 1);
        Expr** inner = NULL;
        if (r == row_count) {
            inner = parts;
        } else if (head && variant) {
            if (head->type != EXPR_NEW || strcmp(head->as.new_expr.class_name, variant->name) != 0 ||
                head->as.new_expr.arg_count != arity)
                continue;
            inner = head->as.new_expr.arguments;
        } else if (head && (!value || !covers(head, value))) {
            continue;
        }
        for (int i = 0; i < arity; i++) to[i] = inner ? inner[i] : NULL;
        for (int i = 1; i < columns; i++) to[arity + i - 1] = from[i];
        kept[count++] = to;
    }
    count--; /* the last one is `wanted` */
    result = useful(analyzer, kept, count, kept_types, width, kept[count]);
    free(cells);
    free(kept);
    free(kept_types);
    return result;
}

/* Is there a value that `wanted` takes and none of the rows does? */
static bool useful(SemanticAnalyzer* analyzer, const Row* rows, int row_count,
                   const ColumnType* types, int columns, const Expr** wanted) {
    const Expr* head;
    ClassSymbol* cls;
    bool named = false;
    if (columns == 0) return row_count == 0;
    if (row_count == 0) return true;
    head = plain(wanted[0]);
    if (head && head->type == EXPR_NEW)
        return useful_for(analyzer, rows, row_count, types, columns, wanted,
                          lookup_class(analyzer->symbols, head->as.new_expr.class_name),
                          head->as.new_expr.arguments, NULL);
    if (head)
        return useful_for(analyzer, rows, row_count, types, columns, wanted, NULL, NULL, head);

    for (int r = 0; r < row_count; r++) named |= plain(rows[r][0]) != NULL;
    cls = types[0].base == TYPE_CLASS && types[0].name
        ? lookup_class(analyzer->symbols, types[0].name) : NULL;
    if (named && cls && cls->has_payloads) {
        for (int i = 0; i < cls->enum_variant_count; i++)
            if (useful_for(analyzer, rows, row_count, types, columns, wanted,
                           lookup_variant(analyzer->symbols, cls, cls->enum_variants[i]), NULL, NULL))
                return true;
        return false;
    }
    if (named && ((cls && cls->is_enum) || types[0].base == TYPE_BOOL)) {
        int values = cls ? cls->enum_variant_count : 2;
        for (int i = 0; i < values; i++) {
            Expr value;
            memset(&value, 0, sizeof(value));
            value.type = EXPR_LITERAL;
            value.as.literal.type = cls ? TYPE_I64 : TYPE_BOOL;
            if (cls) value.as.literal.value.int_value = i;
            else value.as.literal.value.bool_value = i != 0;
            if (useful_for(analyzer, rows, row_count, types, columns, wanted, NULL, NULL, &value))
                return true;
        }
        return false;
    }
    /* Too many values to name them all. */
    return useful_for(analyzer, rows, row_count, types, columns, wanted, NULL, NULL, NULL);
}

/* Reports arms that never run and values that no arm takes. */
static void check_coverage(SemanticAnalyzer* analyzer, Stmt* stmt) {
    MatchStmt* match = &stmt->as.match_stmt;
    const Expr** cells = ALLOCATE(const Expr*, match->arm_count + 1);
    Row* rows = ALLOCATE(Row, match->arm_count + 1);
    ColumnType type = { match->subject->data_type, match->subject->class_name };
    ClassSymbol* cls = type.base == TYPE_CLASS && type.name
        ? lookup_class(analyzer->symbols, type.name) : NULL;
    const Expr* anything = NULL;
    bool has_wildcard = false;
    int count = 0;

    for (int i = 0; i < match->arm_count; i++) {
        const Expr* pattern = match->arms[i].pattern;
        const Stmt* body = match->arms[i].body;
        if (!has_wildcard && pattern && pattern->type == EXPR_VARIABLE)
            continue; /* compared with the value of the variable, which is not known */
        cells[count] = pattern;
        rows[count] = &cells[count];
        /* A wildcard after every variant is only careful. */
        if (pattern ? !useful(analyzer, rows, count, &type, 1, &pattern) : has_wildcard)
            report_semantic_error(pattern ? pattern->line : body ? body->line : stmt->line,
                                  pattern ? pattern->column : body ? body->column : stmt->column,
                                  "This match arm never runs: earlier arms take all its values");
        if (!pattern) has_wildcard = true;
        count++;
    }
    match->is_exhaustive = has_wildcard || !useful(analyzer, rows, count, &type, 1, &anything);
    if (!match->is_exhaustive && cls && cls->enum_variants) {
        char msg[400];
        const char* missing = NULL;
        int covered = 0;
        for (int i = 0; i < cls->enum_variant_count; i++) {
            Expr value;
            const ClassSymbol* variant = cls->has_payloads
                ? lookup_variant(analyzer->symbols, cls, cls->enum_variants[i]) : NULL;
            memset(&value, 0, sizeof(value));
            value.type = EXPR_LITERAL;
            value.as.literal.type = TYPE_I64;
            value.as.literal.value.int_value = i;
            if (!useful_for(analyzer, rows, count, &type, 1, &anything, variant, NULL,
                            variant ? NULL : &value))
                covered++;
            else if (!missing)
                missing = cls->enum_variants[i];
        }
        snprintf(msg, sizeof(msg), "Non-exhaustive match on enum '%s' (%d of %d variants covered): "
                 "'%s' is missing, or some of its values are", cls->name, covered,
                 cls->enum_variant_count, missing ? missing : "?");
        report_semantic_error(stmt->line, stmt->column, msg);
        match->is_exhaustive = true; /* an error was reported */
    }
    free(cells);
    free(rows);
}

/* ── Statements and expressions ──────────────────────────────────────── */

static void analyze_match(SemanticAnalyzer* analyzer, Stmt* stmt) {
    MatchStmt* match = &stmt->as.match_stmt;
    OwnershipChecker* checker = &analyzer->memory->ownership;
    int errors_before = get_error_count();
    OwnStateSnapshot moves;
    InitFlagSnap init;
    SemaJoin join = { 0 };
    TypeInfo* type = sema_expression_type_info(match->subject);
    const bool open = sema_is_open_type(analyzer, type);
    if (open) {
        free_type_info(type);
        type = create_type_info(TYPE_ERROR);
    }

    /* Every arm starts from the state in front of the match. */
    own_state_snapshot(checker, &moves);
    sema_init_flags_capture(analyzer->symbols, &init);
    for (int i = 0; i < match->arm_count; i++) {
        MatchArm* arm = &match->arms[i];
        own_state_restore(checker, &moves);
        sema_init_flags_restore(&init);
        enter_scope(analyzer->symbols, &analyzer->scope_depth);
        if (arm->pattern && open) bind_open_names(analyzer, arm->pattern, type, false);
        else if (arm->pattern) check_pattern(analyzer, arm->pattern, type, false);
        if (arm->body) sema_analyze_stmt(analyzer, arm->body);
        validate_scope_end(checker, analyzer->scope_depth);
        exit_scope(analyzer->symbols, &analyzer->scope_depth);
        sema_join_add(analyzer, &join, &init, arm->body);
    }
    free_type_info(type);

    if (get_error_count() == errors_before && !open) check_coverage(analyzer, stmt);
    else match->is_exhaustive = true; /* nothing more to say about it */

    own_state_restore(checker, &moves);
    sema_init_flags_restore(&init);
    if (!match->is_exhaustive) sema_join_add(analyzer, &join, &init, NULL); /* no arm ran */
    if (join.reached) {
        own_state_restore(checker, &join.moves);
        sema_init_flags_restore(&join.init);
    }
    sema_join_free(&join);
    own_state_free(&moves);
    sema_init_flags_free(&init);
}

void sema_analyze_match_stmt(SemanticAnalyzer* analyzer, Stmt* stmt) {
    if (!stmt->as.match_stmt.subject) {
        report_semantic_error(stmt->line, stmt->column, "match: missing subject expression");
        return;
    }
    sema_analyze_expr(analyzer, stmt->as.match_stmt.subject);
    analyze_match(analyzer, stmt);
}

/* Reports the arms of a match with a value that neither have one nor leave. */
static void require_values(const Stmt* stmt) {
    for (int i = 0; i < stmt->as.match_stmt.arm_count; i++) {
        Stmt* body = stmt->as.match_stmt.arms[i].body;
        if (!body) continue;
        if (body->type == STMT_MATCH)
            require_values(body);
        else if ((body->type != STMT_ASSIGNMENT || body->as.assignment.target) &&
                 !sema_branch_diverges(body))
            report_semantic_error(body->line, body->column, "This arm has to be an expression, "
                                  "because the match has a value, or leave with return or throw");
    }
}

/* With the subject already analyzed. */
static void analyze_match_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    Expr* outer = analyzer->match_value;
    int errors_before = get_error_count();
    if (!analyzer->mir_backend)
        report_semantic_error(expr->line, expr->column, "A match with a value is not supported "
                              "by the legacy backend; compile with --native");
    expr->data_type = TYPE_ERROR;
    free(expr->class_name);
    expr->class_name = NULL;
    free_type_info(expr->type_info);
    expr->type_info = NULL;

    analyzer->match_value = expr;
    analyze_match(analyzer, expr->as.match);
    analyzer->match_value = outer;
    require_values(expr->as.match);
    if (get_error_count() != errors_before) {
        expr->data_type = TYPE_ERROR;
    } else if (!expr->as.match->as.match_stmt.is_exhaustive) {
        report_semantic_error(expr->line, expr->column,
                              "A match with a value must cover every case; add a '_' arm");
        expr->data_type = TYPE_ERROR;
    } else if (expr->data_type == TYPE_ERROR && !expr->type_info) {
        report_semantic_error(expr->line, expr->column, "No arm of this match has a value");
    }
}

void sema_analyze_match_expr(SemanticAnalyzer* analyzer, Expr* expr) {
    bool lvalue = analyzer->in_lvalue;
    if (!expr->as.match) {
        report_semantic_error(expr->line, expr->column,
                              "The target of this assignment cannot contain a match");
        expr->data_type = TYPE_ERROR;
        return;
    }
    analyzer->in_lvalue = false;
    sema_analyze_expr(analyzer, expr->as.match->as.match_stmt.subject);
    analyze_match_expr(analyzer, expr);
    analyzer->in_lvalue = lvalue;
}

/* The first value decides the type; the others have to convert to it. */
void sema_analyze_match_value(SemanticAnalyzer* analyzer, Stmt* stmt) {
    Expr* match = analyzer->match_value;
    Expr* value = stmt->as.assignment.value;
    char msg[320];
    sema_analyze_expr(analyzer, value);
    if (!match) return;
    if (value->data_type == TYPE_ERROR) {
        /* There is a value, of an unknown type. */
        if (!match->type_info) match->type_info = create_type_info(TYPE_ERROR);
        return;
    }
    switch (value->data_type) {
        case TYPE_VOID: case TYPE_SLICE: case TYPE_STATIC_ARRAY: case TYPE_FUNC: case TYPE_REF:
            snprintf(msg, sizeof(msg), "A match cannot have a value of type %s",
                     datatype_to_string(value->data_type));
            report_type_error(value->line, value->column, msg);
            return;
        default:
            break;
    }
    if (match->data_type == TYPE_ERROR) {
        TypeInfo* type = sema_expression_type_info(value);
        const TypeInfo* element = is_array_type(type) ? sema_array_element_info(analyzer, value) : NULL;
        if (is_array_type(type) && !type->element_type)
            type->element_type = element ? clone_type_info(element) : create_type_info(TYPE_INT);
        match->data_type = value->data_type;
        match->class_name = value->class_name ? strdup(value->class_name) : NULL;
        free_type_info(match->type_info);
        match->type_info = type;
    } else if (!types_compatible(value->data_type, match->data_type)) {
        snprintf(msg, sizeof(msg), "The arms of a match have different types (%s, then %s)",
                 datatype_to_string(match->data_type), datatype_to_string(value->data_type));
        report_type_error(value->line, value->column, msg);
    } else {
        (void)sema_check_value_type(analyzer, value, match->type_info);
    }
}

/* ── operand? ────────────────────────────────────────────────────────── */

/* The two variants of an enum like Result (Ok and Err) or Option (Some and
 * None). */
static bool result_variants(SemanticAnalyzer* analyzer, const ClassSymbol* type,
                            ClassSymbol** success, ClassSymbol** failure) {
    bool is_result;
    if (!type || !type->has_payloads || type->enum_variant_count != 2) return false;
    *success = lookup_variant(analyzer->symbols, type, "Ok");
    is_result = *success != NULL;
    if (!is_result) *success = lookup_variant(analyzer->symbols, type, "Some");
    *failure = lookup_variant(analyzer->symbols, type, is_result ? "Err" : "None");
    return *success && *failure && (*success)->field_count == 1 &&
           (*failure)->field_count == (is_result ? 1 : 0);
}

static Expr* variant_use(const ClassSymbol* type, const ClassSymbol* variant, const char* value,
                         const Expr* at) {
    Expr** parts = value ? ALLOCATE(Expr*, 1) : NULL;
    if (value) parts[0] = create_variable_expr(strdup(value), at->line, at->column);
    return create_member_access_expr(create_variable_expr(strdup(type->name), at->line, at->column),
                                     strdup(type->enum_variants[variant->variant_index]),
                                     value != NULL, parts, value ? 1 : 0, at->line, at->column);
}

/* `operand?` is
 *     match operand { Ok(v) => v, Err(e) => return Result.Err(e) }
 * with the result type of the function, and the same with Some and None. */
void sema_analyze_propagation(SemanticAnalyzer* analyzer, Expr* expr, ClassSymbol* type) {
    const TypeInfo* result = analyzer->current_return_type_info;
    ClassSymbol* target = analyzer->in_function && result ? class_of(analyzer, result) : NULL;
    ClassSymbol *success, *failure, *target_success, *target_failure;
    Expr* operand = expr->as.unary.operand;
    MatchArm* arms;
    Stmt* match;
    char msg[400];

    expr->data_type = TYPE_ERROR;
    if (!result_variants(analyzer, type, &success, &failure)) {
        match_error(expr, "'?' needs an enum with the variants Ok(T) and Err(E), or Some(T) and "
                    "None; '%s' is not one%s", type->name, "");
        return;
    }
    if (!result_variants(analyzer, target, &target_success, &target_failure) ||
        target_failure->field_count != failure->field_count) {
        snprintf(msg, sizeof(msg), "'?' on a '%s' returns from the function when it is '%s', so "
                 "the function has to declare a result type with that variant", type->name,
                 type->enum_variants[failure->variant_index]);
        report_semantic_error(expr->line, expr->column, msg);
        return;
    }
    if (analyzer->in_finally) {
        report_semantic_error(expr->line, expr->column,
                              "'?' cannot leave a finally block");
        return;
    }

    arms = ALLOCATE(MatchArm, 2);
    memset(arms, 0, 2 * sizeof(MatchArm));
    arms[0].pattern = variant_use(type, success, "__value", expr);
    arms[0].body = create_assignment_stmt(NULL, create_variable_expr(strdup("__value"), expr->line,
                                                                     expr->column),
                                          expr->line, expr->column);
    arms[1].pattern = variant_use(type, failure, failure->field_count ? "__error" : NULL, expr);
    arms[1].body = create_return_stmt(variant_use(target, target_failure,
                                                  failure->field_count ? "__error" : NULL, expr),
                                      expr->line, expr->column);
    match = (Stmt*)calloc(1, sizeof(Stmt));
    memset(match, 0, sizeof(*match));
    match->type = STMT_MATCH;
    match->line = expr->line;
    match->column = expr->column;
    match->as.match_stmt.subject = operand;
    match->as.match_stmt.arms = arms;
    match->as.match_stmt.arm_count = 2;
    memset(&expr->as, 0, sizeof(expr->as));
    expr->type = EXPR_MATCH;
    expr->as.match = match;
    analyze_match_expr(analyzer, expr);
}
