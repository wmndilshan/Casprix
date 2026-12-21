#include "native_string.h"

#include "arc.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void native_str_abort(const char* message) {
    fprintf(stderr, "NATIVE STRING ERROR: %s\n", message);
    abort();
}

static char* alloc_string_bytes(size_t len) {
    char* mem;
    if (len > SIZE_MAX - 1u) {
        native_str_abort("string length overflow");
    }
    mem = (char*)arc_alloc_full(len + 1u, NULL, NULL);
    if (!mem) {
        native_str_abort("string allocation failed");
    }
    arc_mark_acyclic(mem);
    mem[len] = '\0';
    return mem;
}

char* casprix_native_str_from_cstr(const char* lit) {
    const char* src = lit ? lit : "";
    size_t len = strlen(src);
    char* dst = alloc_string_bytes(len);
    if (len > 0) {
        memcpy(dst, src, len);
    }
    dst[len] = '\0';
    return dst;
}

char* casprix_native_str_concat(const char* a, const char* b) {
    const char* sa = a ? a : "";
    const char* sb = b ? b : "";
    size_t la = strlen(sa);
    size_t lb = strlen(sb);
    char* dst;
    if (la > SIZE_MAX - lb || la + lb > SIZE_MAX - 1u) {
        native_str_abort("string concatenation length overflow");
    }
    dst = alloc_string_bytes(la + lb);
    if (la > 0) memcpy(dst, sa, la);
    if (lb > 0) memcpy(dst + la, sb, lb);
    dst[la + lb] = '\0';
    return dst;
}

int64_t casprix_native_str_len(const char* s) {
    size_t len = s ? strlen(s) : 0;
    if (len > (size_t)INT64_MAX) return INT64_MAX;
    return (int64_t)len;
}

bool casprix_native_str_eq(const char* a, const char* b) {
    const char* sa = a ? a : "";
    const char* sb = b ? b : "";
    return strcmp(sa, sb) == 0;
}
