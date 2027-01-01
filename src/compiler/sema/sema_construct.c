/* Which fields a constructor has to give a value, and where the object may be
 * used before it is complete.
 *
 * Most types have an empty value that a field starts with. An enum with
 * payloads has none: a match relies on there being a variant. Every path that
 * ends a constructor normally must therefore have assigned such a field, and
 * until then `this` can neither be read through that field nor handed to code
 * that could do it. A constructor that throws leaves no object behind. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compiler/sema/sema_internal.h"

bool sema_field_has_default(const ClassSymbol* cls, const char* field) {
    if (!cls->decl || !class_own_method(cls, FIELD_DEFAULTS_METHOD)) return false;
    const ClassStmt* decl = &cls->decl->as.class_stmt;
    for (int m = 0; m < decl->method_count; m++) {
        if (strcmp(decl->methods[m].name, FIELD_DEFAULTS_METHOD) != 0) continue;
        const BlockStmt* body = &decl->methods[m].body->as.block;
        for (int s = 0; s < body->stmt_count; s++)
            if (strcmp(body->statements[s]->as.assignment.target->as.member.member_name, field) == 0)
                return true;
    }
    return false;
}

bool sema_field_needs_value(SemanticAnalyzer* analyzer, const FieldSymbol* field) {
    const ClassSymbol* type = field->type == TYPE_CLASS && field->class_name
        ? lookup_class(analyzer->symbols, field->class_name) : NULL;
    return type && type->has_payloads;
}

/* Call in the scope of the parameters: it declares one symbol per field, so
 * that branches, loops and try treat the fields like local variables. */
void sema_construction_begin(SemanticAnalyzer* analyzer, SemaConstruction* construction,
                             const MethodSymbol* method) {
    const bool defaults = method && strcmp(method->name, FIELD_DEFAULTS_METHOD) == 0;
    memset(construction, 0, sizeof(*construction));
    analyzer->memory->construction = NULL;
    if (!method || (!method->is_constructor && !defaults)) return;
    analyzer->memory->construction = construction;
    construction->defaults_only = defaults;
    for (const ClassSymbol* c = analyzer->current_class; c; c = c->parent) {
        for (int f = 0; f < c->field_count; f++) {
            const FieldSymbol* field = &c->fields[f];
            const bool has_default = sema_field_has_default(c, field->name);
            char name[512];
            RequiredField* grown;
            if (field->is_static || !sema_field_needs_value(analyzer, field)) continue;
            /* The initializers of a base class have run already. */
            if (has_default && !(defaults && c == analyzer->current_class)) continue;
            snprintf(name, sizeof(name), "this.%s.%s", c->name, field->name);
            if (!add_symbol(analyzer->symbols, name, SYMBOL_VARIABLE, TYPE_CLASS,
                            analyzer->scope_depth)) continue;
            grown = realloc(construction->fields,
                            (size_t)(construction->count + 1) * sizeof(*grown));
            if (!grown) abort();
            construction->fields = grown;
            grown[construction->count++] = (RequiredField){
                c, field, analyzer->symbols->symbols[analyzer->symbols->count - 1] };
        }
    }
}

void sema_construction_free(SemaConstruction* construction) {
    free(construction->fields);
    memset(construction, 0, sizeof(*construction));
}

void sema_require_constructed(SemanticAnalyzer* analyzer, int line, int column,
                              const char* before) {
    const SemaConstruction* made = analyzer->memory->construction;
    for (int i = 0; made && i < made->count; i++) {
        const RequiredField* f = &made->fields[i];
        char msg[512];
        if (f->state->is_initialized) continue;
        snprintf(msg, sizeof(msg), "Field '%s' of '%s' may have no value %s; an enum has no "
                 "empty value, so assign it on every path%s", f->field->name, f->owner->name,
                 before, f->owner == analyzer->current_class ? "" : " or call the constructor "
                 "of the base class");
        report_semantic_error(line, column, msg);
        f->state->is_initialized = true; /* one report is enough */
    }
}

static RequiredField* find_required(SemanticAnalyzer* analyzer, const FieldSymbol* field) {
    const SemaConstruction* made = analyzer->memory->construction;
    for (int i = 0; made && i < made->count; i++)
        if (made->fields[i].field == field) return &made->fields[i];
    return NULL;
}

static const FieldSymbol* field_of_this(SemanticAnalyzer* analyzer, const Expr* expr) {
    if (!analyzer->memory->construction) return NULL;
    if (expr->type == EXPR_MEMBER_ACCESS && expr->as.member.object &&
        expr->as.member.object->type == EXPR_THIS && !expr->as.member.is_method_call)
        return find_field(analyzer->current_class, expr->as.member.member_name);
    if (expr->type == EXPR_SUPER && !expr->as.super_expr.is_method_call &&
        analyzer->current_class->parent)
        return find_field(analyzer->current_class->parent, expr->as.super_expr.member_name);
    return NULL;
}

bool sema_check_field_read(SemanticAnalyzer* analyzer, const Expr* expr,
                           const FieldSymbol* field) {
    const RequiredField* required = find_required(analyzer, field);
    char msg[256];
    if (!required || required->state->is_initialized || analyzer->in_lvalue) return true;
    snprintf(msg, sizeof(msg), "Use of possibly uninitialized field '%s'", field->name);
    report_semantic_error(expr->line, expr->column, msg);
    return false;
}

void sema_field_written(SemanticAnalyzer* analyzer, const Expr* target) {
    const FieldSymbol* field = field_of_this(analyzer, target);
    RequiredField* required = field ? find_required(analyzer, field) : NULL;
    if (required) required->state->is_initialized = true;
}

void sema_parent_constructed(SemanticAnalyzer* analyzer, ClassSymbol* parent) {
    const SemaConstruction* made = analyzer->memory->construction;
    for (int i = 0; made && i < made->count; i++)
        if (made->fields[i].owner == parent || is_subclass_of(parent, (ClassSymbol*)made->fields[i].owner))
            made->fields[i].state->is_initialized = true;
}
