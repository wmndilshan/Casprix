// Casprix Runtime - Cycle Collector Implementation
// Bacon-Rajan synchronous cycle collection with iterative worklists and
// adaptive fruitless-collection backoff (preserves immediate threshold=1
// reclaim on small cycles while eliminating quadratic scans during large
// cyclic graph construction).

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L /* clock_gettime */
#endif

#include "cycle_gc.h"
#include "arc.h"
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

typedef struct {
    void** items;
    size_t count;
    size_t cap;
} CycleWorklist;

static CycleWorklist g_wl;
static CycleWorklist g_to_free;
static CycleGCStats* g_active_stats;

static bool wl_push_to(CycleWorklist* wl, void* obj) {
    if (!obj) return true;
    if (wl->count >= wl->cap) {
        size_t new_cap = wl->cap ? wl->cap * 2u : 256u;
        void** grown = (void**)realloc(wl->items, new_cap * sizeof(void*));
        if (!grown) return false;
        wl->items = grown;
        wl->cap = new_cap;
    }
    wl->items[wl->count++] = obj;
    return true;
}

static bool wl_push(void* obj) {
    return wl_push_to(&g_wl, obj);
}

static void wl_clear(void) {
    g_wl.count = 0;
}

// --- Iterative traversal visitors ---

static void cycle_visit_decrement(void* field_ptr) {
    if (g_active_stats) g_active_stats->edges_traversed++;
    if (!field_ptr || arc_is_deallocating(field_ptr)) return;
    ArcHeader* header = arc_get_header(field_ptr);
    if (!header || header->color == ARC_COLOR_GREEN) return;
    if (header->strong_count > 0) header->strong_count--;
    if (header->color != ARC_COLOR_GRAY) (void)wl_push(field_ptr);
}

static void cycle_visit_restore(void* field_ptr) {
    if (g_active_stats) g_active_stats->edges_traversed++;
    if (!field_ptr || arc_is_deallocating(field_ptr)) return;
    ArcHeader* header = arc_get_header(field_ptr);
    if (!header || header->color == ARC_COLOR_GREEN) return;
    /* Trial deletion decremented this edge. Restore the count even when the
     * child is already black: another surviving parent may have blackened it
     * before this incoming edge was restored. */
    header->strong_count++;
    if (header->color != ARC_COLOR_BLACK) (void)wl_push(field_ptr);
}

static void cycle_scan_black_iter(void* root) {
    /* Caller uses a separate local stack or ensures scan_live does not share g_wl
     * mid-iteration; cycle_scan_live_iter runs scan_black on its own worklist. */
    size_t saved_count = g_wl.count;
    if (!wl_push(root)) return;
    while (g_wl.count > saved_count) {
        void* obj = g_wl.items[--g_wl.count];
        ArcHeader* header;
        if (!obj || arc_is_deallocating(obj)) continue;
        header = arc_get_header(obj);
        if (!header || header->color == ARC_COLOR_BLACK ||
            header->color == ARC_COLOR_GREEN) continue;
        header->color = ARC_COLOR_BLACK;
        if (g_active_stats) g_active_stats->nodes_visited++;
        if (header->scanner) header->scanner(obj, cycle_visit_restore);
    }
}

static void cycle_visit_live_push(void* field_ptr) {
    if (g_active_stats) g_active_stats->edges_traversed++;
    if (!field_ptr || arc_is_deallocating(field_ptr)) return;
    ArcHeader* header = arc_get_header(field_ptr);
    if (!header || header->color != ARC_COLOR_GRAY) return;
    (void)wl_push(field_ptr);
}

static void cycle_scan_live_iter(void* root) {
    wl_clear();
    if (!wl_push(root)) return;
    while (g_wl.count > 0) {
        void* obj = g_wl.items[--g_wl.count];
        ArcHeader* header;
        if (!obj || arc_is_deallocating(obj)) continue;
        header = arc_get_header(obj);
        if (!header || header->color != ARC_COLOR_GRAY) continue;
        if (header->strong_count > 0) {
            cycle_scan_black_iter(obj);
            continue;
        }
        header->color = ARC_COLOR_WHITE;
        if (g_active_stats) g_active_stats->nodes_visited++;
        if (header->scanner) header->scanner(obj, cycle_visit_live_push);
    }
}

/* Trial deletion decremented every non-green child, including edges from
 * objects that later proved garbage. Restore white-parent edges to survivors
 * before cycle-clear releases those surviving children. */
static void cycle_restore_white_child(void* field_ptr) {
    ArcHeader* header;
    if (g_active_stats) g_active_stats->edges_traversed++;
    if (!field_ptr || arc_is_deallocating(field_ptr)) return;
    header = arc_get_header(field_ptr);
    if (!header) return;
    if (header->color == ARC_COLOR_WHITE || header->color == ARC_COLOR_GRAY ||
        header->color == ARC_COLOR_GREEN) return;
    header->strong_count++;
}

static void cycle_visit_white_push(void* field_ptr) {
    if (!field_ptr || arc_is_deallocating(field_ptr)) return;
    ArcHeader* header = arc_get_header(field_ptr);
    if (header && header->color == ARC_COLOR_WHITE) (void)wl_push(field_ptr);
}

static void cycle_restore_white_graph_iter(void* root) {
    wl_clear();
    if (!wl_push(root)) return;
    while (g_wl.count > 0) {
        void* obj = g_wl.items[--g_wl.count];
        ArcHeader* header;
        if (!obj || arc_is_deallocating(obj)) continue;
        header = arc_get_header(obj);
        if (!header || header->color != ARC_COLOR_WHITE) continue;
        header->color = ARC_COLOR_GRAY;
        if (g_active_stats) g_active_stats->nodes_visited++;
        if (header->scanner) {
            header->scanner(obj, cycle_restore_white_child);
            header->scanner(obj, cycle_visit_white_push);
        }
    }
}

static void cycle_visit_gray_push(void* field_ptr) {
    if (!field_ptr || arc_is_deallocating(field_ptr)) return;
    ArcHeader* header = arc_get_header(field_ptr);
    if (header && header->color == ARC_COLOR_GRAY) (void)wl_push(field_ptr);
}

static void cycle_reset_white_graph_iter(void* root) {
    wl_clear();
    if (!wl_push(root)) return;
    while (g_wl.count > 0) {
        void* obj = g_wl.items[--g_wl.count];
        ArcHeader* header;
        if (!obj || arc_is_deallocating(obj)) continue;
        header = arc_get_header(obj);
        if (!header || header->color != ARC_COLOR_GRAY) continue;
        header->color = ARC_COLOR_WHITE;
        if (header->scanner) header->scanner(obj, cycle_visit_gray_push);
    }
}

static void cycle_collect_white_push(void* field_ptr) {
    if (g_active_stats) g_active_stats->edges_traversed++;
    if (!field_ptr || arc_is_deallocating(field_ptr)) return;
    ArcHeader* header = arc_get_header(field_ptr);
    if (header && header->color == ARC_COLOR_WHITE) {
        header->color = ARC_COLOR_GRAY;
        (void)wl_push(field_ptr);
    }
}

static void cycle_gather_white_iter(void* root) {
    wl_clear();
    ArcHeader* rh = arc_get_header(root);
    if (!rh || arc_is_deallocating(root)) return;
    rh->color = ARC_COLOR_GRAY;
    if (!wl_push(root)) return;
    while (g_wl.count > 0) {
        void* obj = g_wl.items[--g_wl.count];
        ArcHeader* header;
        if (!obj) continue;
        header = arc_get_header(obj);
        if (!header || arc_is_deallocating(obj)) continue;
        if (!wl_push_to(&g_to_free, obj)) continue;
        if (g_active_stats) g_active_stats->nodes_visited++;
        if (header->scanner) header->scanner(obj, cycle_collect_white_push);
    }
}

// --- Lifecycle ---

CycleCollector* cycle_gc_create(void) {
    CycleGCConfig config = {
        .collection_threshold = CYCLE_GC_DEFAULT_THRESHOLD,
        .max_suspects = CYCLE_GC_DEFAULT_MAX_SUSPECTS,
        .enabled = true
    };
    return cycle_gc_create_with_config(config);
}

CycleCollector* cycle_gc_create_with_config(CycleGCConfig config) {
    CycleCollector* cc = (CycleCollector*)malloc(sizeof(CycleCollector));
    if (!cc) return NULL;

    cc->suspect_capacity = config.max_suspects > 0 ? config.max_suspects : CYCLE_GC_DEFAULT_MAX_SUSPECTS;
    cc->suspects = (void**)malloc(sizeof(void*) * (size_t)cc->suspect_capacity);
    if (!cc->suspects) {
        free(cc);
        return NULL;
    }

    cc->suspect_count = 0;
    cc->config = config;
    cc->effective_threshold = config.collection_threshold > 0 ? config.collection_threshold : 1;
    cc->fruitless_streak = 0;
    cc->bytes_after_last = 0;
    memset(&cc->stats, 0, sizeof(CycleGCStats));
    cc->collecting = false;

    return cc;
}

CycleGCConfig cycle_gc_program_config(void) {
    CycleGCConfig config = {
        .collection_threshold = 1,
        .max_suspects = CYCLE_GC_DEFAULT_MAX_SUSPECTS,
        .enabled = true,
        .policy = CYCLE_GC_POLICY_BACKOFF
    };
    const char* policy = getenv("CASPRIX_GC_POLICY");
    if (!policy || !policy[0] || strcmp(policy, "backoff") == 0) return config;
    if (strcmp(policy, "work") == 0) {
        config.policy = CYCLE_GC_POLICY_WORK;
    } else if (strncmp(policy, "fixed:", 6) == 0) {
        char* end;
        long n = strtol(policy + 6, &end, 10);
        if (*end == '\0' && n >= 1 && n <= INT_MAX / 4) {
            config.policy = CYCLE_GC_POLICY_FIXED;
            config.collection_threshold = (int)n;
            if (n > config.max_suspects) config.max_suspects = (int)n;
        }
    }
    return config;
}

/* Drop entry i. The buffer owns a weak reference to every suspect, because an
 * object may die by an ordinary release while it waits here; its header must
 * stay readable until the entry is gone. */
static void forget_suspect(CycleCollector* cc, int i) {
    ArcWeak held = { arc_get_header(cc->suspects[i]) };
    cc->suspects[i] = NULL;
    if (!held.header) return;
    held.header->flags &= ~ARC_FLAG_BUFFERED;
    arc_weak_release(&held);
}

void cycle_gc_destroy(CycleCollector* cc) {
    if (!cc) return;
    for (int i = 0; i < cc->suspect_count; i++) forget_suspect(cc, i);
    free(cc->suspects);
    free(cc);
}

// --- Suspect management ---

void cycle_gc_add_suspect(CycleCollector* cc, void* obj) {
    if (!cc || !obj || !cc->config.enabled) return;

    ArcHeader* header = arc_get_header(obj);
    if (!header) return;

    if (header->flags & ARC_FLAG_ACYCLIC) return;
    if (arc_is_deallocating(obj)) return;
    if (header->strong_count <= 0) return;
    if (!header->scanner) return;
    if (header->flags & ARC_FLAG_BUFFERED) return;

    if (cc->suspect_count >= cc->suspect_capacity) {
        int new_cap = cc->suspect_capacity * 2;
        void** new_buf = (void**)realloc(cc->suspects, sizeof(void*) * (size_t)new_cap);
        if (!new_buf) return;
        cc->suspects = new_buf;
        cc->suspect_capacity = new_cap;
    }

    header->color = ARC_COLOR_PURPLE;
    header->flags |= ARC_FLAG_BUFFERED;
    (void)arc_weak_create(obj); /* released by forget_suspect */
    cc->suspects[cc->suspect_count++] = obj;
    cc->stats.suspects_buffered++;
    if ((size_t)cc->suspect_count > cc->stats.peak_suspects)
        cc->stats.peak_suspects = (size_t)cc->suspect_count;

    /* Collect only once obj is in the buffer. The collection may free obj, and
     * then the buffer must not keep a pointer to it. */
    if (cc->config.max_suspects > 0 && cc->suspect_count > cc->config.max_suspects &&
        cc->suspect_count >= cc->effective_threshold)
        cycle_gc_collect(cc);
}

// --- Collection ---

int cycle_gc_collect_if_needed(CycleCollector* cc) {
    if (!cc || !cc->config.enabled) return 0;
    if (cc->suspect_count < cc->effective_threshold) {
        /* One suspect can hold any amount of garbage, so the number of suspects
         * alone does not bound the memory. */
        if (cc->config.policy != CYCLE_GC_POLICY_WORK || cc->suspect_count == 0 ||
            arc_live_bytes() < cc->bytes_after_last + cc->bytes_after_last / 2)
            return 0;
    }
    return cycle_gc_collect(cc);
}

/* One trial-deletion pass over the suspects buffered so far. Finalizing garbage
 * runs destructors, whose releases can buffer new suspects behind them; those
 * stay for the next pass. */
static int collect_pass(CycleCollector* cc) {
    const int count = cc->suspect_count;
    int total_collected = 0;

    // Phase 1: Mark roots (trial deletion)
    for (int i = 0; i < count; i++) {
        void* obj = cc->suspects[i];
        ArcHeader* header;
        if (!obj) continue;
        header = arc_get_header(obj);
        if (!header) continue;

        if (!arc_is_deallocating(obj) &&
            header->color == ARC_COLOR_PURPLE && header->strong_count > 0) {
            header->color = ARC_COLOR_GRAY;
            cc->stats.nodes_visited++;
            wl_clear();
            if (header->scanner) {
                header->scanner(obj, cycle_visit_decrement);
                /* Drain descendants iteratively without re-calling scanner on root. */
                while (g_wl.count > 0) {
                    void* child = g_wl.items[--g_wl.count];
                    ArcHeader* ch;
                    if (!child || arc_is_deallocating(child)) continue;
                    ch = arc_get_header(child);
                    if (!ch || ch->color == ARC_COLOR_GRAY || ch->color == ARC_COLOR_GREEN)
                        continue;
                    ch->color = ARC_COLOR_GRAY;
                    cc->stats.nodes_visited++;
                    if (ch->scanner) ch->scanner(child, cycle_visit_decrement);
                }
            }
        } else {
            forget_suspect(cc, i);
        }
    }

    // Phase 2: Scan - check which objects survived trial deletion
    for (int i = 0; i < count; i++) {
        void* obj = cc->suspects[i];
        ArcHeader* header;
        if (!obj) continue;
        header = arc_get_header(obj);
        if (!header) continue;

        cycle_scan_live_iter(obj);
        if (header->color == ARC_COLOR_BLACK) forget_suspect(cc, i);
    }

    // Restore trial decrements from garbage parents to surviving children
    for (int i = 0; i < count; i++) {
        void* obj = cc->suspects[i];
        if (!obj) continue;
        cycle_restore_white_graph_iter(obj);
    }
    for (int i = 0; i < count; i++) {
        void* obj = cc->suspects[i];
        if (!obj) continue;
        cycle_reset_white_graph_iter(obj);
    }

    // Phase 3: Collect white (garbage) objects without reading freed suspects.
    //   3a: Gather every unique white object into g_to_free (no frees yet)
    //       and drop the suspects that turned out to be alive.
    //   3b: Restore ARC_COLOR_WHITE across g_to_free and run cycle_clear so
    //       white-to-white edges are nulled and surviving children are released.
    //   3c: Mark ARC_COLOR_BLACK and call arc_cycle_collect on each white node.
    g_to_free.count = 0;
    for (int i = 0; i < count; i++) {
        void* obj = cc->suspects[i];
        ArcHeader* header;
        if (!obj) continue;
        header = arc_get_header(obj);
        if (!header || arc_is_deallocating(obj)) continue;

        if (header->color == ARC_COLOR_WHITE ||
            (header->strong_count == 0 && header->color != ARC_COLOR_GRAY)) {
            cc->stats.cycles_found++;
            cc->stats.bytes_collected += header->size;
            cycle_gather_white_iter(obj);
        } else if (header->color == ARC_COLOR_BLACK) {
            /* White after its own scan, then rescued by a later suspect that
             * is alive. Forget it now: a release below may have to buffer it
             * again. */
            forget_suspect(cc, i);
        }
    }
    for (size_t i = 0; i < g_to_free.count; i++) {
        ArcHeader* header = arc_get_header(g_to_free.items[i]);
        if (header) header->color = ARC_COLOR_WHITE;
    }
    for (size_t i = 0; i < g_to_free.count; i++) {
        void* obj = g_to_free.items[i];
        ArcHeader* header = arc_get_header(obj);
        if (!header || arc_is_deallocating(obj)) continue;
        if (header->cycle_clear) {
            header->cycle_clear(obj, NULL);
        }
    }
    for (size_t i = 0; i < g_to_free.count; i++) {
        void* obj = g_to_free.items[i];
        ArcHeader* header = arc_get_header(obj);
        if (!header || arc_is_deallocating(obj)) continue;
        header->color = ARC_COLOR_BLACK;
        if (arc_cycle_collect(obj)) {
            total_collected++;
            cc->stats.objects_collected++;
        }
    }
    g_to_free.count = 0;

    for (int i = 0; i < count; i++)
        if (cc->suspects[i]) forget_suspect(cc, i);
    cc->suspect_count -= count;
    memmove(cc->suspects, cc->suspects + count, (size_t)cc->suspect_count * sizeof(void*));
    return total_collected;
}

static double seconds_now(void) {
#ifdef _WIN32
    LARGE_INTEGER now, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)frequency.QuadPart;
#else
    struct timespec now;
    return clock_gettime(CLOCK_MONOTONIC, &now) == 0
        ? (double)now.tv_sec + (double)now.tv_nsec * 1e-9 : 0.0;
#endif
}

/* Suspects that pay for one look at a graph of this size. A graph of a few
 * objects is looked at after every suspect. */
static int threshold_for_work(size_t visited) {
    const size_t suspects = visited / CYCLE_GC_WORK_PER_SUSPECT;
    if (suspects < 1) return 1;
    return suspects > CYCLE_GC_MAX_WORK_THRESHOLD ? CYCLE_GC_MAX_WORK_THRESHOLD : (int)suspects;
}

int cycle_gc_collect(CycleCollector* cc) {
    int total_collected = 0;
    size_t work_before;
    double started = 0.0;
    if (!cc || cc->collecting) return 0;
    if (cc->config.timed) started = seconds_now();
    cc->collecting = true;
    cc->stats.collections_run++;
    work_before = cc->stats.nodes_visited + cc->stats.edges_traversed;
    g_active_stats = &cc->stats;

    /* New suspects only appear when a pass destroys something, so this ends. */
    do {
        total_collected += collect_pass(cc);
    } while (cc->suspect_count > 0);

    if (total_collected == 0) cc->stats.fruitless_runs++;
    if (cc->config.policy == CYCLE_GC_POLICY_FIXED) {
        /* The threshold stays as configured. */
    } else if (total_collected > 0) {
        cc->fruitless_streak = 0;
        cc->effective_threshold = cc->config.collection_threshold > 0
            ? cc->config.collection_threshold : 1;
    } else {
        cc->fruitless_streak++;
        if (cc->fruitless_streak >= 4 && cc->effective_threshold < cc->suspect_capacity) {
            int next = cc->effective_threshold * 2;
            cc->effective_threshold = next > cc->suspect_capacity ? cc->suspect_capacity : next;
        }
    }
    if (cc->config.policy == CYCLE_GC_POLICY_WORK) {
        const int earned = threshold_for_work(
            cc->stats.nodes_visited + cc->stats.edges_traversed - work_before);
        if (cc->effective_threshold < earned) cc->effective_threshold = earned;
    }

    cc->bytes_after_last = arc_live_bytes();
    g_active_stats = NULL;
    cc->collecting = false;
    if (cc->config.timed) cc->stats.seconds += seconds_now() - started;
    return total_collected;
}

// --- Configuration ---

void cycle_gc_set_threshold(CycleCollector* cc, int threshold) {
    if (!cc) return;
    cc->config.collection_threshold = threshold;
    cc->effective_threshold = threshold > 0 ? threshold : 1;
    cc->fruitless_streak = 0;
}

void cycle_gc_set_enabled(CycleCollector* cc, bool enabled) {
    if (!cc) return;
    cc->config.enabled = enabled;
}

// --- Statistics ---

CycleGCStats cycle_gc_get_stats(CycleCollector* cc) {
    CycleGCStats empty = {0};
    if (!cc) return empty;
    return cc->stats;
}

void cycle_gc_report(CycleCollector* cc, const char* tag) {
    const CycleGCStats gc = cycle_gc_get_stats(cc);
    const ArcStats arc = arc_get_stats();
    fprintf(stderr,
            "%s allocations=%llu retains=%llu releases=%llu suspects=%llu "
            "peak_suspects=%llu collections=%llu fruitless=%llu reclaimed=%llu "
            "nodes=%llu edges=%llu peak_objects=%llu peak_bytes=%llu gc_ms=%.3f\n",
            tag, (unsigned long long)arc.total_allocations,
            (unsigned long long)arc.total_retains, (unsigned long long)arc.total_releases,
            (unsigned long long)gc.suspects_buffered, (unsigned long long)gc.peak_suspects,
            (unsigned long long)gc.collections_run, (unsigned long long)gc.fruitless_runs,
            (unsigned long long)gc.objects_collected, (unsigned long long)gc.nodes_visited,
            (unsigned long long)gc.edges_traversed, (unsigned long long)arc.peak_objects,
            (unsigned long long)arc.peak_bytes, gc.seconds * 1000.0);
}

void cycle_gc_print_stats(CycleCollector* cc) {
    if (!cc) return;
    printf("=== Cycle Collector Statistics ===\n");
    printf("Collections run:     %llu\n", (unsigned long long)cc->stats.collections_run);
    printf("Suspects buffered:   %llu\n", (unsigned long long)cc->stats.suspects_buffered);
    printf("Cycles found:        %llu\n", (unsigned long long)cc->stats.cycles_found);
    printf("Objects collected:   %llu\n", (unsigned long long)cc->stats.objects_collected);
    printf("Nodes visited:       %llu\n", (unsigned long long)cc->stats.nodes_visited);
    printf("Edges traversed:     %llu\n", (unsigned long long)cc->stats.edges_traversed);
    printf("Current suspects:    %d\n", cc->suspect_count);
    printf("Buffer capacity:     %d\n", cc->suspect_capacity);
    printf("Effective threshold: %d\n", cc->effective_threshold);
    printf("==================================\n");
}
