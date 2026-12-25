#include "native_strbuf.h"

#include "arc.h"
#include "native_string.h"

#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_strbuf_destroys = 0;

static void native_strbuf_abort(const char* message) {
    fprintf(stderr, "NATIVE STRBUF ERROR: %s\n", message);
    abort();
}

static void strbuf_destructor(void* obj) {
    CasprixStrBuf* sb = (CasprixStrBuf*)obj;
    if (!sb) return;
    free(sb->data);
    sb->data = NULL;
    sb->length = 0;
    sb->capacity = 0;
    ATOMIC_INC(&g_strbuf_destroys);
}

static CasprixStrBuf* alloc_strbuf_shell(void) {
    CasprixStrBuf* sb = (CasprixStrBuf*)arc_alloc_full(
        sizeof(CasprixStrBuf), strbuf_destructor, NULL);
    if (!sb) {
        native_strbuf_abort("strbuf allocation failed");
    }
    arc_mark_acyclic(sb);
    sb->data = NULL;
    sb->length = 0;
    sb->capacity = 0;
    return sb;
}

static void strbuf_reserve_exact(CasprixStrBuf* sb, size_t new_cap) {
    char* grown;
    if (new_cap == 0) return;
    if (new_cap > SIZE_MAX - 1u) {
        native_strbuf_abort("strbuf capacity overflow");
    }
    grown = (char*)realloc(sb->data, new_cap + 1u);
    if (!grown) {
        native_strbuf_abort("strbuf backing buffer allocation failed");
    }
    sb->data = grown;
    sb->capacity = new_cap;
    sb->data[sb->length] = '\0';
}

static void strbuf_ensure_add(CasprixStrBuf* sb, size_t add_len) {
    size_t needed;
    size_t new_cap;
    if (add_len == 0) return;
    if (sb->length > SIZE_MAX - add_len) {
        native_strbuf_abort("strbuf length overflow");
    }
    needed = sb->length + add_len;
    if (needed > SIZE_MAX - 1u) {
        native_strbuf_abort("strbuf length overflow");
    }
    if (needed <= sb->capacity) return;

    new_cap = sb->capacity ? sb->capacity : 16u;
    while (new_cap < needed) {
        if (new_cap > (SIZE_MAX - 1u) / 2u) {
            new_cap = needed;
            break;
        }
        new_cap *= 2u;
    }
    strbuf_reserve_exact(sb, new_cap);
}

static void strbuf_append_bytes(CasprixStrBuf* sb, const char* src, size_t add_len) {
    bool aliases = false;
    size_t alias_off = 0;
    if (!sb || !src || add_len == 0) return;
    if (sb->data && src >= sb->data && src <= sb->data + sb->length) {
        aliases = true;
        alias_off = (size_t)(src - sb->data);
    }
    strbuf_ensure_add(sb, add_len);
    if (aliases) {
        memmove(sb->data + sb->length, sb->data + alias_off, add_len);
    } else {
        memcpy(sb->data + sb->length, src, add_len);
    }
    sb->length += add_len;
    sb->data[sb->length] = '\0';
}

CasprixStrBuf* casprix_native_strbuf_new(void) {
    return alloc_strbuf_shell();
}

CasprixStrBuf* casprix_native_strbuf_with_cap(int64_t cap) {
    CasprixStrBuf* sb;
    if (cap < 0) {
        native_strbuf_abort("negative strbuf capacity");
    }
    if ((uint64_t)cap > (uint64_t)(SIZE_MAX - 1u)) {
        native_strbuf_abort("strbuf capacity overflow");
    }
    sb = alloc_strbuf_shell();
    if (cap > 0) {
        strbuf_reserve_exact(sb, (size_t)cap);
    }
    return sb;
}

CasprixStrBuf* casprix_native_strbuf_from_cstr(const char* s) {
    const char* src = s ? s : "";
    size_t len = strlen(src);
    CasprixStrBuf* sb = alloc_strbuf_shell();
    if (len > 0) {
        strbuf_reserve_exact(sb, len);
        memcpy(sb->data, src, len);
        sb->length = len;
        sb->data[len] = '\0';
    }
    return sb;
}

void casprix_native_strbuf_append(CasprixStrBuf* sb, const char* s) {
    if (!sb || !s) return;
    strbuf_append_bytes(sb, s, strlen(s));
}

void casprix_native_strbuf_append_buf(CasprixStrBuf* sb, const CasprixStrBuf* other) {
    if (!sb || !other || !other->data || other->length == 0) return;
    strbuf_append_bytes(sb, other->data, other->length);
}

void casprix_native_strbuf_clear(CasprixStrBuf* sb) {
    if (!sb) return;
    sb->length = 0;
    if (sb->data) {
        sb->data[0] = '\0';
    }
}

int64_t casprix_native_strbuf_len(const CasprixStrBuf* sb) {
    if (!sb) return 0;
    if (sb->length > (size_t)INT64_MAX) return INT64_MAX;
    return (int64_t)sb->length;
}

int64_t casprix_native_strbuf_cap(const CasprixStrBuf* sb) {
    if (!sb) return 0;
    if (sb->capacity > (size_t)INT64_MAX) return INT64_MAX;
    return (int64_t)sb->capacity;
}

char* casprix_native_strbuf_to_string(const CasprixStrBuf* sb) {
    if (!sb || !sb->data || sb->length == 0) {
        return casprix_native_str_from_cstr("");
    }
    return casprix_native_str_from_cstr(sb->data);
}

int casprix_native_strbuf_destroy_count(void) {
    return ATOMIC_LOAD(&g_strbuf_destroys);
}

void casprix_native_strbuf_reset_destroy_count(void) {
    ATOMIC_CAS(&g_strbuf_destroys, ATOMIC_LOAD(&g_strbuf_destroys), 0);
}
