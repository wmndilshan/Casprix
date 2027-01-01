#include "native_array.h"

#include "arc.h"
#include "memory.h"
#include "native_class.h"

#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

/* Shared helpers provided by native_class.c (keeps one MemoryManager and
 * one destroy counter without exposing MemoryManager in native_class.h). */
extern MemoryManager* casprix_native_mm(void);
extern void casprix_native_record_destroy(void);

typedef struct CasprixNativeArrayInfo {
    int32_t elem_size;
    int32_t managed_elems;
    size_t refs;
    struct CasprixNativeArrayInfo* next;
} CasprixNativeArrayInfo;

static CasprixNativeArrayInfo* g_native_array_infos;

static void native_array_abort(const char* message) {
    fprintf(stderr, "NATIVE ARRAY ERROR: %s\n", message);
    abort();
}

static CasprixNativeArrayInfo* array_info_get(int32_t elem_size,
                                              int32_t managed_elems) {
    CasprixNativeArrayInfo* info;
    int32_t managed_flag = managed_elems ? 1 : 0;
    for (info = g_native_array_infos; info; info = info->next) {
        if (info->elem_size == elem_size && info->managed_elems == managed_flag) {
            if (info->refs == SIZE_MAX) return NULL;
            info->refs++;
            return info;
        }
    }
    info = (CasprixNativeArrayInfo*)calloc(1, sizeof(*info));
    if (!info) return NULL;
    info->elem_size = elem_size;
    info->managed_elems = managed_flag;
    info->refs = 1;
    info->next = g_native_array_infos;
    g_native_array_infos = info;
    return info;
}

static void array_info_release(CasprixNativeArrayInfo* info) {
    CasprixNativeArrayInfo** link;
    if (!info || info->refs == 0) return;
    if (--info->refs != 0) return;
    for (link = &g_native_array_infos; *link; link = &(*link)->next) {
        if (*link == info) {
            *link = info->next;
            free(info);
            return;
        }
    }
}

static CasprixNativeArrayInfo* array_info_of(const void* obj) {
    if (!obj) return NULL;
    return *(CasprixNativeArrayInfo* const*)obj;
}

static int64_t array_length_of(const void* obj) {
    if (!obj) return 0;
    return *(const int64_t*)((const char*)obj + 8);
}

static void native_array_scan(void* obj, void (*visit)(void* field_ptr)) {
    CasprixNativeArrayInfo* info;
    int64_t len;
    if (!obj || !visit) return;
    info = array_info_of(obj);
    if (!info || !info->managed_elems) return;
    len = array_length_of(obj);
    for (int64_t i = 0; i < len; i++) {
        void* child = *(void**)((char*)obj + 16 + (size_t)i * sizeof(void*));
        if (arc_is_object(child)) visit(child);
    }
}

static void native_array_cycle_clear(void* obj,
                                     void (*collect_white_child)(void* child)) {
    CasprixNativeArrayInfo* info;
    int64_t len;
    if (!obj) return;
    info = array_info_of(obj);
    if (!info || !info->managed_elems) return;
    len = array_length_of(obj);
    for (int64_t i = 0; i < len; i++) {
        void** slot = (void**)((char*)obj + 16 + (size_t)i * sizeof(void*));
        void* child = *slot;
        *slot = NULL;
        if (!arc_is_object(child)) continue;
        casprix_cycle_clear_managed_child(child, collect_white_child);
    }
}

static void native_array_dtor(void* obj) {
    CasprixNativeArrayInfo* info;
    int64_t len;
    bool cycle_finalize;
    if (!obj) return;
    cycle_finalize = arc_is_cycle_finalizing(obj);
    info = array_info_of(obj);
    len = array_length_of(obj);
    *(CasprixNativeArrayInfo**)obj = NULL;
    casprix_native_record_destroy();
    if (!info) return;
    if (info->managed_elems && !cycle_finalize) {
        MemoryManager* mm = casprix_native_mm();
        for (int64_t i = 0; i < len; i++) {
            void** slot = (void**)((char*)obj + 16 + (size_t)i * sizeof(void*));
            void* child = *slot;
            *slot = NULL;
            if (!arc_is_object(child)) continue;
            mem_arc_release(mm, child);
        }
    }
    array_info_release(info);
}

void* casprix_native_array_alloc(int64_t length, int32_t elem_size,
                                 int32_t managed_elems) {
    CasprixNativeArrayInfo* info;
    void* mem;
    size_t total_bytes;

    (void)casprix_native_mm();
    if (length < 0) native_array_abort("negative array length");
    if (elem_size <= 0) native_array_abort("invalid array element size");
    if (managed_elems && elem_size != (int32_t)sizeof(void*)) {
        native_array_abort("managed array element size must equal pointer size");
    }
    if ((uint64_t)length > (SIZE_MAX - 16u) / (size_t)elem_size) {
        native_array_abort("array allocation size overflow");
    }
    total_bytes = 16u + (size_t)length * (size_t)elem_size;

    info = array_info_get(elem_size, managed_elems);
    if (!info) native_array_abort("array descriptor allocation failed");

    if (managed_elems && length > 0) {
        mem = arc_alloc_full(total_bytes, native_array_dtor, native_array_scan);
        if (mem) arc_set_cycle_clear(mem, native_array_cycle_clear);
    } else {
        mem = arc_alloc_full(total_bytes, native_array_dtor, NULL);
        if (mem) arc_mark_acyclic(mem);
    }
    if (!mem) {
        array_info_release(info);
        native_array_abort("array allocation failed");
    }
    *(CasprixNativeArrayInfo**)mem = info;
    *(int64_t*)((char*)mem + 8) = length;
    return mem;
}

void casprix_native_array_bounds_check(const void* arr, int64_t index) {
    int64_t len;
    if (!arr) native_array_abort("null array dereference");
    len = array_length_of(arr);
    if (index < 0 || index >= len) {
        fprintf(stderr,
                "NATIVE ARRAY ERROR: index out of bounds (index=%" PRId64 ", len=%" PRId64 ")\n",
                index, len);
        abort();
    }
}

int64_t casprix_native_slice_subrange_check(int64_t parent_len, int64_t start,
                                            int64_t end, int32_t inclusive) {
    int64_t excl_end;
    if (parent_len < 0) {
        fprintf(stderr, "NATIVE SLICE ERROR: invalid parent length (%" PRId64 ")\n",
                parent_len);
        abort();
    }
    if (inclusive) {
        if (end == INT64_MAX) {
            fprintf(stderr, "NATIVE SLICE ERROR: invalid slice range overflow\n");
            abort();
        }
        excl_end = end + 1;
    } else {
        excl_end = end;
    }
    if (start < 0 || excl_end < start || excl_end > parent_len) {
        fprintf(stderr,
                "NATIVE SLICE ERROR: invalid slice range (start=%" PRId64 ", end=%" PRId64 ", len=%" PRId64 ")\n",
                start, excl_end, parent_len);
        abort();
    }
    return excl_end - start;
}

int64_t casprix_native_slice_range_check(const void* arr, int64_t start,
                                         int64_t end, int32_t inclusive) {
    if (!arr) {
        fprintf(stderr, "NATIVE SLICE ERROR: invalid slice range (null array)\n");
        abort();
    }
    return casprix_native_slice_subrange_check(array_length_of(arr),
                                               start, end, inclusive);
}

void casprix_native_slice_bounds_check(int64_t index, int64_t slice_len) {
    if (index < 0 || index >= slice_len) {
        fprintf(stderr,
                "NATIVE SLICE ERROR: slice index out of bounds (index=%" PRId64 ", len=%" PRId64 ")\n",
                index, slice_len);
        abort();
    }
}

int casprix_native_array_info_count(void) {
    int count = 0;
    for (CasprixNativeArrayInfo* info = g_native_array_infos; info; info = info->next) {
        count++;
    }
    return count;
}
