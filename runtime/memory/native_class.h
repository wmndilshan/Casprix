/* Native class objects for generated code.
 *
 * Payload layout:
 *   offset 0: pointer to an interned CasprixNativeClassInfo
 *   later offsets: 8-byte field slots
 *
 * The ArcHeader stays in front of the payload. Generated code must not
 * read ArcHeader fields or hard-code header offsets. Allocation returns
 * the payload pointer. Strong count starts at 1.
 *
 * Releases of generated programs go through casprix_native_arc_release,
 * which uses mem_arc_release so a surviving object with a scanner is
 * registered as a cycle suspect. Direct arc_release skips that step.
 */
#ifndef CASPRIX_NATIVE_CLASS_H
#define CASPRIX_NATIVE_CLASS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CasprixNativeClassInfo {
    char* name;
    int size;
    int n_managed;
    int* offsets;
    size_t refs;
    struct CasprixNativeClassInfo* next;
} CasprixNativeClassInfo;

/* size is the payload size in bytes. offsets are byte offsets of managed
 * fields. Returns the payload pointer, or aborts on invalid layout or
 * allocation failure. */
void* casprix_native_obj_alloc(int32_t size, int32_t n_managed,
                               const int32_t* offsets, const char* name);

void casprix_native_arc_retain(void* obj);
void casprix_native_arc_release(void* obj);

/* Test and oracle hooks. Not part of the generated-code calling contract. */
int casprix_native_collect_cycles(void);
int casprix_native_live_objects(void);
int casprix_native_destroy_count(void);
void casprix_native_reset_counts(void);

#ifdef __cplusplus
}
#endif

#endif
