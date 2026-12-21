/* Managed ARC-backed UTF-8/NUL-terminated strings for generated code & CVM.
 *
 * Layout: [ArcHeader (ARC_FLAG_ACYCLIC)][char data[len + 1]]
 * Allocation returns the payload pointer (NUL-terminated char*), so string
 * values interoperate directly with nuwan_print_str, strcmp, and C APIs.
 *
 * Strings contain no managed references and are always marked acyclic;
 * they can never participate in reference cycles. Releasing them via
 * casprix_native_arc_release / mem_arc_release or arc_release frees them
 * immediately when strong_count reaches zero.
 */
#ifndef CASPRIX_NATIVE_STRING_H
#define CASPRIX_NATIVE_STRING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Copy a NUL-terminated C string (NULL treated as "") into a fresh acyclic
 * ARC string (strong_count = 1). Aborts on size overflow or OOM. */
char* casprix_native_str_from_cstr(const char* lit);

/* Allocate a fresh acyclic ARC string holding a + b (NULL treated as "").
 * Aborts on size overflow or OOM. */
char* casprix_native_str_concat(const char* a, const char* b);

/* Return byte length of a NUL-terminated string (0 if NULL). */
int64_t casprix_native_str_len(const char* s);

/* Return true iff both strings have identical bytes (NULL treated as ""). */
bool casprix_native_str_eq(const char* a, const char* b);

#ifdef __cplusplus
}
#endif

#endif /* CASPRIX_NATIVE_STRING_H */
