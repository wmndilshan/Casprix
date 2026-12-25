/* Managed ARC-backed mutable string buffer for generated code & CVM.
 *
 * Layout: [ArcHeader (ARC_FLAG_ACYCLIC)][CasprixStrBuf { data, length, capacity }]
 *
 * Self-contained module (no dependency on native_class.c) so it can be linked
 * directly into CASPRIX_CVM_EXEC_SOURCES, casprix_managed_rt, and casprix_runtime.
 * The backing character buffer is owned uniquely by the CasprixStrBuf object
 * and freed by its ARC destructor when strong_count reaches zero.
 *
 * strbuf contains no managed object references and is always marked acyclic;
 * it can never participate in reference cycles. Calling to_string() returns a
 * fresh immutable ARC string snapshot (via casprix_native_str_from_cstr).
 */
#ifndef CASPRIX_NATIVE_STRBUF_H
#define CASPRIX_NATIVE_STRBUF_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CasprixStrBuf {
    char*  data;
    size_t length;
    size_t capacity;
} CasprixStrBuf;

/* Allocate an empty ARC-managed strbuf (strong_count = 1). */
CasprixStrBuf* casprix_native_strbuf_new(void);

/* Allocate an ARC-managed strbuf with at least `cap` bytes reserved (plus NUL).
 * Aborts on negative capacity, size overflow, or OOM. */
CasprixStrBuf* casprix_native_strbuf_with_cap(int64_t cap);

/* Allocate an ARC-managed strbuf initialized from a NUL-terminated C string
 * (NULL treated as ""). Aborts on size overflow or OOM. */
CasprixStrBuf* casprix_native_strbuf_from_cstr(const char* s);

/* Append a NUL-terminated C string to sb (safe when s aliases sb->data).
 * No-op if sb or s is NULL. Aborts on overflow or OOM. */
void casprix_native_strbuf_append(CasprixStrBuf* sb, const char* s);

/* Append another strbuf's contents to sb (safe when other == sb).
 * No-op if sb or other is NULL. Aborts on overflow or OOM. */
void casprix_native_strbuf_append_buf(CasprixStrBuf* sb, const CasprixStrBuf* other);

/* Reset length to 0 while retaining allocated capacity. No-op if sb is NULL. */
void casprix_native_strbuf_clear(CasprixStrBuf* sb);

/* Return current byte length (0 if sb is NULL). */
int64_t casprix_native_strbuf_len(const CasprixStrBuf* sb);

/* Return current reserved byte capacity excluding NUL (0 if sb is NULL). */
int64_t casprix_native_strbuf_cap(const CasprixStrBuf* sb);

/* Return a fresh immutable ARC string snapshot of sb's contents.
 * NULL sb yields an empty ARC string. */
char* casprix_native_strbuf_to_string(const CasprixStrBuf* sb);

/* Diagnostic destructor counter for unit tests. */
int  casprix_native_strbuf_destroy_count(void);
void casprix_native_strbuf_reset_destroy_count(void);

#ifdef __cplusplus
}
#endif

#endif /* CASPRIX_NATIVE_STRBUF_H */
