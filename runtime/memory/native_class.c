#include "native_class.h"

#include "arc.h"
#include "cycle_gc.h"
#include "memory.h"

#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static MemoryManager* g_native_mm;
static CasprixNativeClassInfo* g_native_classes;
static int g_native_destroys;

static void native_abort(const char* message) {
    fprintf(stderr, "NATIVE ARC ERROR: %s\n", message);
    abort();
}

/* Opt-in leak report for compiled programs (CASPRIX_NATIVE_ARC_STATS=1). With
 * the value 2 a second line has the work of the collector. */
static void native_report_arc_stats(void) {
    ArcStats stats;
    (void)casprix_native_collect_cycles();
    stats = arc_get_stats();
    fprintf(stderr,
            "NATIVE_ARC_STATS unreclaimed=%llu live_bytes=%llu allocations=%llu\n",
            (unsigned long long)stats.current_objects,
            (unsigned long long)stats.current_bytes,
            (unsigned long long)stats.total_allocations);
    if (g_native_mm && g_native_mm->cycle_collector->config.timed)
        cycle_gc_report(g_native_mm->cycle_collector, "NATIVE_GC_STATS");
}

static MemoryManager* native_mm(void) {
    const char* report;
    CycleGCConfig config;
    if (g_native_mm) return g_native_mm;
    report = getenv("CASPRIX_NATIVE_ARC_STATS");
    config = cycle_gc_program_config();
    config.timed = report && strcmp(report, "2") == 0;
    g_native_mm = mem_init_with_config(config);
    if (!g_native_mm) native_abort("memory manager initialization failed");
    if (report && report[0] && report[0] != '0') (void)atexit(native_report_arc_stats);
    return g_native_mm;
}

static bool layout_valid(int size, const int32_t* offsets, int n_managed) {
    int i;
    int j;
    if (size < (int)sizeof(void*) || n_managed < 0) return false;
    if (n_managed > 0 && !offsets) return false;
    for (i = 0; i < n_managed; i++) {
        int off = offsets[i];
        if (off < (int)sizeof(void*) || off % (int)sizeof(void*) != 0) return false;
        if (off > size || (int)sizeof(void*) > size - off) return false;
        for (j = 0; j < i; j++) {
            if (offsets[j] == off) return false;
        }
    }
    return true;
}

static CasprixNativeClassInfo* class_info_get(const char* name, int size,
                                              const int32_t* offsets, int n_managed) {
    CasprixNativeClassInfo* info;
    const char* canonical = name ? name : "$anon";
    size_t nlen;
    char* copy;

    if (!layout_valid(size, offsets, n_managed)) return NULL;
    for (info = g_native_classes; info; info = info->next) {
        if (strcmp(info->name, canonical) == 0 && info->size == size &&
            info->n_managed == n_managed &&
            (n_managed == 0 ||
             memcmp(info->offsets, offsets, (size_t)n_managed * sizeof(int)) == 0)) {
            if (info->refs == SIZE_MAX) return NULL;
            info->refs++;
            return info;
        }
    }

    info = (CasprixNativeClassInfo*)calloc(1, sizeof(*info));
    if (!info) return NULL;
    nlen = strlen(canonical) + 1;
    copy = (char*)malloc(nlen);
    if (!copy) {
        free(info);
        return NULL;
    }
    memcpy(copy, canonical, nlen);
    info->name = copy;
    info->size = size;
    info->n_managed = n_managed;
    info->refs = 1;
    if (n_managed > 0) {
        int* fields = (int*)malloc((size_t)n_managed * sizeof(int));
        if (!fields) {
            free(copy);
            free(info);
            return NULL;
        }
        for (int i = 0; i < n_managed; i++) fields[i] = offsets[i];
        info->offsets = fields;
    }
    info->next = g_native_classes;
    g_native_classes = info;
    return info;
}

static void class_info_release(CasprixNativeClassInfo* info) {
    CasprixNativeClassInfo** link;
    if (!info || info->refs == 0) return;
    if (--info->refs != 0) return;
    for (link = &g_native_classes; *link; link = &(*link)->next) {
        if (*link == info) {
            *link = info->next;
            free((void*)info->offsets);
            free((void*)info->name);
            free(info);
            return;
        }
    }
}

static CasprixNativeClassInfo* object_info(void* obj) {
    if (!obj) return NULL;
    return *(CasprixNativeClassInfo**)obj;
}

static void native_cycle_clear(void* obj, void (*collect_white_child)(void* child)) {
    CasprixNativeClassInfo* info;
    int i;
    if (!obj) return;
    info = object_info(obj);
    if (!info) return;
    for (i = 0; i < info->n_managed; i++) {
        void** slot = (void**)((char*)obj + info->offsets[i]);
        void* child = arc_object(*slot);
        ArcHeader* header;
        *slot = NULL;
        if (!child) continue;
        header = arc_get_header(child);
        if (!header) continue;
        if (header->color == ARC_COLOR_WHITE) {
            if (collect_white_child) collect_white_child(child);
            continue;
        }
        if (arc_is_deallocating(child) || arc_strong_count(child) <= 0) continue;
        /* Child releases during collection follow the CVM contract:
         * arc_release_survived, not a new suspect registration. */
        (void)arc_release_survived(child);
    }
}

static void native_scan(void* obj, void (*visit)(void* field_ptr)) {
    CasprixNativeClassInfo* info;
    int i;
    if (!obj || !visit) return;
    info = object_info(obj);
    if (!info) return;
    for (i = 0; i < info->n_managed; i++) {
        void* child = arc_object(*(void**)((char*)obj + info->offsets[i]));
        if (child) visit(child);
    }
}

static void native_dtor(void* obj) {
    CasprixNativeClassInfo* info;
    int i;
    bool cycle_finalize;
    if (!obj) return;
    cycle_finalize = arc_is_cycle_finalizing(obj);
    info = object_info(obj);
    *(CasprixNativeClassInfo**)obj = NULL;
    g_native_destroys++;
    if (!info) return;
    for (i = 0; i < info->n_managed; i++) {
        void** slot = (void**)((char*)obj + info->offsets[i]);
        void* child = arc_object(*slot);
        *slot = NULL;
        if (!child) continue;
        if (cycle_finalize) continue;
        /* Surviving scanned children must be eligible cycle suspects.
         * Collector-internal cycle-clear still uses arc_release_survived. */
        mem_arc_release(native_mm(), child);
    }
    class_info_release(info);
}

static void* object_new(const CasprixNativeClassInfo* info) {
    size_t size = (size_t)info->size;
    void* mem;

    if (info->n_managed > 0) {
        mem = arc_alloc_full(size, native_dtor, native_scan);
        if (mem) arc_set_cycle_clear(mem, native_cycle_clear);
    } else {
        mem = arc_alloc_full(size, native_dtor, NULL);
        if (mem) arc_mark_acyclic(mem);
    }
    if (!mem) native_abort("class allocation failed");
    *(const CasprixNativeClassInfo**)mem = info;
    return mem;
}

void* casprix_native_obj_alloc(int32_t size, int32_t n_managed,
                               const int32_t* offsets, const char* name) {
    CasprixNativeClassInfo* info;

    (void)native_mm();
    if (size < 16) size = 16;
    info = class_info_get(name, size, offsets, n_managed);
    if (!info) native_abort("invalid managed class layout");
    return object_new(info);
}

void* casprix_native_class_new(const CasprixNativeClassInfo* type) {
    (void)native_mm();
    if (!type || type->refs != 0 || type->size < 16 || type->n_managed < 0 ||
        (type->n_managed > 0 && !type->offsets))
        native_abort("invalid class descriptor");
    return object_new(type);
}

void casprix_native_arc_retain(void* word) {
    void* obj = arc_object(word);
    if (!obj) return;
    (void)native_mm();
    (void)mem_arc_retain(native_mm(), obj);
}

void casprix_native_arc_release(void* word) {
    void* obj = arc_object(word);
    if (!obj) return;
    mem_arc_release(native_mm(), obj);
}

void casprix_managed_arc_retain(void* obj) {
    casprix_native_arc_retain(obj);
}

void casprix_managed_arc_release(void* obj) {
    casprix_native_arc_release(obj);
}

int casprix_managed_collect_cycles(void) {
    return casprix_native_collect_cycles();
}

void casprix_cycle_clear_managed_child(void* child,
                                       void (*collect_white_child)(void* child)) {
    ArcHeader* header;
    if (!child) return;
    header = arc_get_header(child);
    if (!header) return;
    if (header->color == ARC_COLOR_WHITE) {
        if (collect_white_child) collect_white_child(child);
        return;
    }
    if (arc_is_deallocating(child) || arc_strong_count(child) <= 0) return;
    (void)arc_release_survived(child);
}

int casprix_native_collect_cycles(void) {
    MemoryManager* mm = native_mm();
    if (!mm || !mm->cycle_collector) return 0;
    return cycle_gc_collect(mm->cycle_collector);
}

int casprix_native_live_objects(void) {
    ArcStats stats = arc_get_stats();
    if (stats.current_objects > (size_t)INT32_MAX) return INT32_MAX;
    return (int)stats.current_objects;
}

int casprix_native_destroy_count(void) {
    return g_native_destroys;
}

void casprix_native_reset_counts(void) {
    g_native_destroys = 0;
}

MemoryManager* casprix_native_mm(void) {
    return native_mm();
}

void casprix_native_record_destroy(void) {
    g_native_destroys++;
}
