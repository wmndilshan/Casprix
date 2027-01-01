#include "compiler/frontend/generics.h"
#include "support/error.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char* data;
    size_t length, capacity;
} Text;

static struct {
    GenericTemplate* templates;
    int template_count, template_capacity;
    GenericInstance* instances;
    int instance_count, instance_capacity;
    GenericOpenUse* open_uses;
    int open_use_count;
    const TypeParam* open;
    int open_count;
    int bound;
} g = { .bound = -1 };

static void* checked(void* memory) {
    if (!memory) {
        fprintf(stderr, "Out of memory\n");
        exit(74);
    }
    return memory;
}

static char* copy_text(const char* text, size_t length) {
    char* copy = checked(malloc(length + 1));
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

static void append(Text* text, const char* part) {
    size_t length = strlen(part);
    if (text->length + length + 1 > text->capacity) {
        text->capacity = (text->length + length + 1) * 2;
        text->data = checked(realloc(text->data, text->capacity));
    }
    memcpy(text->data + text->length, part, length + 1);
    text->length += length;
}

/* ── Names ───────────────────────────────────────────────────────────── */

static void append_spelling(Text* text, const TypeInfo* type) {
    if (!type) {
        append(text, "void");
    } else if (type->base == TYPE_FUNC) {
        append(text, "lambda(");
        for (int i = 0; i < type->param_count; i++) {
            if (i) append(text, ", ");
            append_spelling(text, type->param_types[i]);
        }
        append(text, ") -> ");
        append_spelling(text, type->return_type);
    } else {
        append(text, type->type_name ? type->type_name : datatype_to_string(type->base));
        if (type->element_type) {
            append(text, "<");
            append_spelling(text, type->element_type);
            append(text, ">");
        }
    }
}

/* An identifier made of the spelling. Different spellings can give the same
 * one, so generics_request also compares spellings. */
static char* symbol_name(const char* spelling, int serial) {
    Text text = { 0 };
    char suffix[24];
    append(&text, "");
    for (const char* p = spelling; *p; p++) {
        char c[2] = { *p, '\0' };
        if (*p == '<' || *p == ',') append(&text, "__");
        else if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                 (*p >= '0' && *p <= '9') || *p == '_') append(&text, c);
        else if (*p == '(') append(&text, "_");
    }
    if (serial > 0) {
        snprintf(suffix, sizeof(suffix), "__%d", serial);
        append(&text, suffix);
    }
    return text.data;
}

/* ── Templates and instances ─────────────────────────────────────────── */

void generics_add_template(const char* name, StmtType kind, const TypeParam* params,
                           int param_count, const char* text, size_t length,
                           const Token* first, int line, int column) {
    GenericTemplate* entry;
    if (generics_find_template(name)) return; /* reported as a duplicate declaration */
    if (g.template_count == g.template_capacity) {
        g.template_capacity = g.template_capacity ? g.template_capacity * 2 : 8;
        g.templates = checked(realloc(g.templates,
                                      (size_t)g.template_capacity * sizeof(*g.templates)));
    }
    entry = &g.templates[g.template_count++];
    entry->name = copy_text(name, strlen(name));
    entry->kind = kind;
    entry->params = checked(malloc((size_t)param_count * sizeof(char*)));
    entry->param_count = param_count;
    for (int i = 0; i < param_count; i++)
        entry->params[i] = copy_text(params[i].name, strlen(params[i].name));
    entry->text = copy_text(text, length);
    entry->line = first->line;
    entry->column = first->column;
    entry->decl_line = line;
    entry->decl_column = column;
    entry->file = report_file();
}

const GenericTemplate* generics_find_template(const char* name) {
    for (int i = 0; i < g.template_count; i++)
        if (strcmp(g.templates[i].name, name) == 0) return &g.templates[i];
    return NULL;
}

void generics_set_open_params(const TypeParam* params, int count) {
    g.open = params;
    g.open_count = count;
}

bool generics_is_open_param(const char* name) {
    for (int i = 0; i < g.open_count; i++)
        if (strcmp(name, g.open[i].name) == 0) return true;
    return false;
}

/* An open parameter parses as the error type. */
static bool mentions_open_param(const TypeInfo* type) {
    if (!type) return false;
    if (type->base == TYPE_ERROR) return true;
    for (int i = 0; i < type->param_count; i++)
        if (mentions_open_param(type->param_types[i])) return true;
    return mentions_open_param(type->element_type) || mentions_open_param(type->return_type);
}

static void note_open_use(const char* base, int arg_count, int line, int column) {
    for (int i = 0; i < g.open_use_count; i++)
        if (g.open_uses[i].arg_count == arg_count && strcmp(g.open_uses[i].base, base) == 0) return;
    g.open_uses = checked(realloc(g.open_uses,
                                  (size_t)(g.open_use_count + 1) * sizeof(*g.open_uses)));
    g.open_uses[g.open_use_count++] = (GenericOpenUse){
        copy_text(base, strlen(base)), arg_count, line, column, report_file() };
}

int generics_open_use_count(void) {
    return g.open_use_count;
}

const GenericOpenUse* generics_open_use(int index) {
    return &g.open_uses[index];
}

char* generics_request(const char* base, TypeInfo* const* args, int arg_count,
                       int line, int column) {
    Text spelling = { 0 };
    GenericInstance* entry;
    char* name;
    int serial = 0;

    for (int i = 0; i < arg_count; i++)
        if (mentions_open_param(args[i])) {
            note_open_use(base, arg_count, line, column);
            return NULL;
        }
    append(&spelling, base);
    append(&spelling, "<");
    for (int i = 0; i < arg_count; i++) {
        if (i) append(&spelling, ", ");
        append_spelling(&spelling, args[i]);
    }
    append(&spelling, ">");
    for (int i = 0; i < g.instance_count; i++) {
        if (strcmp(g.instances[i].spelling, spelling.data) == 0) {
            free(spelling.data);
            return copy_text(g.instances[i].name, strlen(g.instances[i].name));
        }
    }

    name = symbol_name(spelling.data, 0);
    for (int i = 0; i < g.instance_count; i++) {
        if (strcmp(g.instances[i].name, name) != 0) continue;
        free(name);
        name = symbol_name(spelling.data, ++serial);
        i = -1;
    }
    if (g.instance_count == g.instance_capacity) {
        g.instance_capacity = g.instance_capacity ? g.instance_capacity * 2 : 8;
        g.instances = checked(realloc(g.instances,
                                      (size_t)g.instance_capacity * sizeof(*g.instances)));
    }
    entry = &g.instances[g.instance_count++];
    entry->base = copy_text(base, strlen(base));
    entry->name = name;
    entry->spelling = spelling.data;
    entry->args = checked(malloc((size_t)arg_count * sizeof(TypeInfo*)));
    entry->arg_count = arg_count;
    for (int i = 0; i < arg_count; i++) entry->args[i] = clone_type_info(args[i]);
    entry->line = line;
    entry->column = column;
    return copy_text(name, strlen(name));
}

int generics_instance_count(void) {
    return g.instance_count;
}

const GenericInstance* generics_instance(int index) {
    return &g.instances[index];
}

void generics_bind(int index) {
    g.bound = index;
}

const TypeInfo* generics_bound_type(const Token* token) {
    const GenericInstance* instance;
    const GenericTemplate* from;
    if (g.bound < 0 || token->type != TOKEN_IDENTIFIER) return NULL;
    instance = &g.instances[g.bound];
    from = generics_find_template(instance->base);
    for (int i = 0; from && i < from->param_count && i < instance->arg_count; i++)
        if (strlen(from->params[i]) == (size_t)token->length &&
            memcmp(from->params[i], token->start, (size_t)token->length) == 0)
            return instance->args[i];
    return NULL;
}

void generics_reset(void) {
    for (int i = 0; i < g.template_count; i++) {
        GenericTemplate* entry = &g.templates[i];
        for (int p = 0; p < entry->param_count; p++) free(entry->params[p]);
        free(entry->params);
        free(entry->name);
        free(entry->text);
    }
    for (int i = 0; i < g.instance_count; i++) {
        GenericInstance* entry = &g.instances[i];
        for (int a = 0; a < entry->arg_count; a++) free_type_info(entry->args[a]);
        free(entry->args);
        free(entry->base);
        free(entry->name);
        free(entry->spelling);
    }
    for (int i = 0; i < g.open_use_count; i++) free(g.open_uses[i].base);
    free(g.open_uses);
    free(g.templates);
    free(g.instances);
    memset(&g, 0, sizeof(g));
    g.bound = -1;
}
