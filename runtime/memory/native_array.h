/* Scalable ARC-managed dynamic arrays for generated code.
 *
 * Payload layout:
 *   offset 0:  pointer to interned CasprixNativeArrayInfo (keyed by elem_size, managed_elems)
 *   offset 8:  int64_t element length
 *   offset 16: contiguous elements (stride = elem_size)
 *
 * Because the scanner, cycle-clear, and destructor iterate 0..length-1 using
 * the payload length, there is no fixed 64-offset metadata cap and descriptor
 * count is O(1) across arbitrary array lengths.
 */
#ifndef CASPRIX_NATIVE_ARRAY_H
#define CASPRIX_NATIVE_ARRAY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void* casprix_native_array_alloc(int64_t length, int32_t elem_size,
                                 int32_t managed_elems);

void casprix_native_array_bounds_check(const void* arr, int64_t index);

/* Test / observability hook: number of live interned array descriptors. */
int casprix_native_array_info_count(void);

#ifdef __cplusplus
}
#endif

#endif
