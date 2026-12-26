/*
 * The C library functions a program may declare with `extern func`.
 *
 * Generated C includes the real headers, so for these names the header is the
 * only declaration and the program's own has to agree with it. The direct
 * backend has no headers; the same table keeps it from calling a function with
 * the wrong kind of argument.
 */
#include "mir_extern.h"
#include "mir_lower_internal.h"

#include <stdio.h>
#include <string.h>

/* Result first, then parameters:
 *   v void       i int          u unsigned int    l long long
 *   z size_t     d double       p pointer the caller owns or may write to
 *   s pointer that is only read . any further arguments (last) */
typedef struct {
    const char* name;
    const char* signature;
} CFunction;

static const CFunction c_functions[] = {
    /* stdio.h */
    { "printf", "is." }, { "sprintf", "ips." }, { "snprintf", "ipzs." }, { "puts", "is" },
    { "putchar", "ii" }, { "getchar", "i" }, { "fflush", "ip" }, { "perror", "vs" },
    { "fopen", "pss" }, { "fclose", "ip" }, { "fputs", "isp" }, { "fgets", "ppip" },
    { "fputc", "iip" }, { "fgetc", "ip" }, { "feof", "ip" }, { "ferror", "ip" },
    { "fprintf", "ips." }, { "fread", "zpzzp" }, { "fwrite", "zszzp" }, { "remove", "is" },
    { "rename", "iss" }, { "scanf", "is." }, { "sscanf", "iss." }, { "rewind", "vp" },
    /* string.h */
    { "strlen", "zs" }, { "strcmp", "iss" }, { "strncmp", "issz" }, { "strcpy", "pps" },
    { "strncpy", "ppsz" }, { "strcat", "pps" }, { "strncat", "ppsz" }, { "strchr", "psi" },
    { "strrchr", "psi" }, { "strstr", "pss" }, { "strtok", "pps" }, { "strspn", "zss" },
    { "strcspn", "zss" }, { "strpbrk", "pss" }, { "strerror", "pi" }, { "strcoll", "iss" },
    { "memcpy", "ppsz" }, { "memmove", "ppsz" }, { "memset", "ppiz" }, { "memcmp", "issz" },
    { "memchr", "psiz" },
    /* stdlib.h */
    { "malloc", "pz" }, { "calloc", "pzz" }, { "realloc", "ppz" }, { "free", "vp" },
    { "abs", "ii" }, { "llabs", "ll" }, { "atoi", "is" }, { "atoll", "ls" }, { "atof", "ds" },
    { "strtod", "dsp" }, { "strtoll", "lspi" }, { "getenv", "ps" }, { "system", "is" },
    { "exit", "vi" }, { "abort", "v" }, { "rand", "i" }, { "srand", "vu" },
    /* math.h */
    { "sin", "dd" }, { "cos", "dd" }, { "tan", "dd" }, { "asin", "dd" }, { "acos", "dd" },
    { "atan", "dd" }, { "atan2", "ddd" }, { "sinh", "dd" }, { "cosh", "dd" }, { "tanh", "dd" },
    { "exp", "dd" }, { "log", "dd" }, { "log2", "dd" }, { "log10", "dd" }, { "sqrt", "dd" },
    { "cbrt", "dd" }, { "pow", "ddd" }, { "fmod", "ddd" }, { "hypot", "ddd" },
    { "floor", "dd" }, { "ceil", "dd" }, { "round", "dd" }, { "trunc", "dd" }, { "fabs", "dd" },
    { "fmin", "ddd" }, { "fmax", "ddd" },
};

static const char* c_type_text(char code) {
    switch (code) {
        case 'v': return "nothing";
        case 'i': return "a C int";
        case 'u': return "a C unsigned int";
        case 'l': return "a 64-bit integer";
        case 'z': return "a C size_t";
        case 'd': return "a C double";
        case 's': return "a pointer to read";
        default:  return "a raw pointer";
    }
}

/* Bytes of an integer type, or 0 for anything else. */
static int integer_bytes(DataType type) {
    switch (type) {
        case TYPE_BOOL: case TYPE_I8: case TYPE_U8: return 1;
        case TYPE_I16: case TYPE_U16: return 2;
        case TYPE_I32: case TYPE_U32: case TYPE_CHAR: return 4;
        case TYPE_I64: case TYPE_U64: return 8;
        default: return 0;
    }
}

static bool is_raw_pointer(DataType type) {
    return type == TYPE_RAWPTR || type == TYPE_PTR;
}

/* A smaller integer converts without loss; a larger one would be cut off. */
static bool parameter_agrees(char code, DataType type) {
    int bytes = integer_bytes(type);
    switch (code) {
        case 'i': case 'u': return bytes > 0 && bytes <= 4;
        case 'l': case 'z': return bytes > 0;
        case 'd': return type == TYPE_F64;
        case 's': return is_raw_pointer(type) || type == TYPE_STRING;
        /* A string is a managed, shared object: C must not write or free it. */
        case 'p': return is_raw_pointer(type);
        default:  return false;
    }
}

/* C promotes narrower arguments; Casprix has no type for the promoted ones. */
static bool variadic_agrees(DataType type) {
    return integer_bytes(type) >= 4 || type == TYPE_F64 || type == TYPE_STRING ||
           is_raw_pointer(type);
}

/* Ignoring a result is fine, inventing one is not. A size may be declared as
 * int, which is what Casprix lengths are. */
static bool result_agrees(char code, DataType type) {
    int bytes = integer_bytes(type);
    if (type == TYPE_VOID) return true;
    switch (code) {
        case 'i': case 'u': return bytes == 4;
        case 'l': return bytes == 8;
        case 'z': return bytes == 4 || bytes == 8;
        case 'd': return type == TYPE_F64;
        case 'p': return is_raw_pointer(type);
        default:  return false;
    }
}

static const char* c_signature(const char* name) {
    for (size_t i = 0; name && i < sizeof(c_functions) / sizeof(c_functions[0]); i++)
        if (strcmp(c_functions[i].name, name) == 0) return c_functions[i].signature;
    return NULL;
}

bool mir_is_c_function(const char* name) {
    return c_signature(name) != NULL;
}

bool mir_lower_check_c_function(MirLowerCtx* ctx, const ExternStmt* ext) {
    const char* code = c_signature(ext->name);
    if (!code) return false;

    if (!result_agrees(*code, ext->return_type)) {
        mir_lower_error(ctx, "extern '%s' is declared to return %s, but the C function returns %s",
                        ext->name, datatype_to_string(ext->return_type), c_type_text(*code));
        return true;
    }
    code++;
    for (int i = 0; i < ext->param_count; i++) {
        DataType type = ext->parameters[i].type;
        if (*code == '.' ? variadic_agrees(type) : *code && parameter_agrees(*code, type)) {
            if (*code != '.') code++;
            continue;
        }
        if (!*code)
            mir_lower_error(ctx, "extern '%s' is declared with too many parameters", ext->name);
        else
            mir_lower_error(ctx, "parameter '%s' of extern '%s' is declared as %s, but the C function takes %s",
                            ext->parameters[i].name, ext->name, datatype_to_string(type),
                            *code == '.' ? "int, i64, f64 or a pointer here" : c_type_text(*code));
        return true;
    }
    if (*code && *code != '.')
        mir_lower_error(ctx, "extern '%s' is declared with too few parameters", ext->name);
    return true;
}
