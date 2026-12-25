/* Independent native-class lifecycle oracle.
 * This drives the runtime directly. It does not treat process exit as
 * evidence that an object was reclaimed. Weak references and live-object
 * counts are checked while the process is still running. */

#include "memory/native_class.h"
#include "memory/arc.h"

#include <stdio.h>
#include <stdlib.h>

static int failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

static void store_managed(void* obj, int offset, void* child) {
    void** slot = (void**)((char*)obj + offset);
    void* old = *slot;
    if (child) casprix_native_arc_retain(child);
    *slot = child;
    casprix_native_arc_release(old);
}

/* Documented native payload layout: offset 0 holds the interned class
 * info. Managed field offsets come from that record. This walker is the
 * independent reachability oracle for cycle tests. */
static int reachable_from(void* root, void* target, void** seen, int* n_seen, int cap) {
    CasprixNativeClassInfo* info;
    int i;
    if (!root || !target) return 0;
    if (root == target) return 1;
    for (i = 0; i < *n_seen; i++) {
        if (seen[i] == root) return 0;
    }
    if (*n_seen >= cap) return 0;
    seen[(*n_seen)++] = root;
    info = *(CasprixNativeClassInfo**)root;
    if (!info) return 0;
    for (i = 0; i < info->n_managed; i++) {
        void* child = *(void**)((char*)root + info->offsets[i]);
        if (reachable_from(child, target, seen, n_seen, cap)) return 1;
    }
    return 0;
}

static int reaches(void* root, void* target) {
    void* seen[16];
    int n = 0;
    return reachable_from(root, target, seen, &n, 16);
}

int main(void) {
    int offsets[1] = { 8 };
    int baseline;
    int destroys;
    void* a;
    void* b;
    void* c;
    ArcWeak wa;
    ArcWeak wb;
    ArcWeak wc;

    casprix_native_reset_counts();
    baseline = casprix_native_live_objects();

    a = casprix_native_obj_alloc(16, 0, NULL, "Leaf");
    CHECK(a != NULL);
    CHECK(casprix_native_live_objects() == baseline + 1);
    CHECK(casprix_native_destroy_count() == 0);
    CHECK(arc_strong_count(a) == 1);
    casprix_native_arc_retain(a);
    CHECK(arc_strong_count(a) == 2);
    casprix_native_arc_release(a);
    CHECK(arc_strong_count(a) == 1);
    CHECK(casprix_native_destroy_count() == 0);
    casprix_native_arc_release(NULL);
    casprix_native_arc_retain(NULL);
    wa = arc_weak_create(a);
    casprix_native_arc_release(a);
    CHECK(casprix_native_destroy_count() == 1);
    CHECK(!arc_weak_is_alive(wa));
    CHECK(casprix_native_live_objects() == baseline);
    arc_weak_release(&wa);

    /* A scanned object that survives a non-final release is a cycle
     * suspect. Collection must restore trial counts without inflating
     * the surviving root. */
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    CHECK(a != NULL);
    casprix_native_arc_retain(a);
    CHECK(arc_strong_count(a) == 2);
    casprix_native_arc_release(a);
    CHECK(arc_strong_count(a) == 1);
    CHECK(casprix_native_collect_cycles() == 0);
    CHECK(arc_strong_count(a) == 1);
    CHECK(casprix_native_live_objects() == baseline + 1);
    casprix_native_arc_release(a);
    CHECK(casprix_native_live_objects() == baseline);

    /* Self-cycle: the local is the only external root. */
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    store_managed(a, 8, a);
    CHECK(reaches(a, a));
    wa = arc_weak_create(a);
    casprix_native_arc_release(a);
    CHECK(!arc_weak_is_alive(wa));
    CHECK(casprix_native_live_objects() == baseline);
    arc_weak_release(&wa);

    /* Two-object cycle. One remaining local keeps both objects alive. */
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    store_managed(a, 8, b);
    store_managed(b, 8, a);
    CHECK(reaches(a, b) && reaches(b, a));
    wa = arc_weak_create(a);
    wb = arc_weak_create(b);
    destroys = casprix_native_destroy_count();
    casprix_native_arc_release(a);
    CHECK(arc_weak_is_alive(wa));
    CHECK(arc_weak_is_alive(wb));
    CHECK(reaches(b, a));
    CHECK(casprix_native_destroy_count() == destroys);
    casprix_native_arc_release(b);
    CHECK(!arc_weak_is_alive(wa));
    CHECK(!arc_weak_is_alive(wb));
    CHECK(casprix_native_destroy_count() == destroys + 2);
    CHECK(casprix_native_live_objects() == baseline);
    arc_weak_release(&wa);
    arc_weak_release(&wb);

    /* Three-object cycle. */
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    c = casprix_native_obj_alloc(16, 1, offsets, "Node");
    store_managed(a, 8, b);
    store_managed(b, 8, c);
    store_managed(c, 8, a);
    wa = arc_weak_create(a);
    wb = arc_weak_create(b);
    wc = arc_weak_create(c);
    casprix_native_arc_release(a);
    casprix_native_arc_release(b);
    CHECK(arc_weak_is_alive(wa) && arc_weak_is_alive(wb) && arc_weak_is_alive(wc));
    casprix_native_arc_release(c);
    CHECK(!arc_weak_is_alive(wa));
    CHECK(!arc_weak_is_alive(wb));
    CHECK(!arc_weak_is_alive(wc));
    CHECK(casprix_native_live_objects() == baseline);
    arc_weak_release(&wa);
    arc_weak_release(&wb);
    arc_weak_release(&wc);

    /* Externally reachable cycle: c stays alive after the cycle dies. */
    {
        int two[2] = { 8, 16 };
        a = casprix_native_obj_alloc(24, 2, two, "Pair");
        b = casprix_native_obj_alloc(24, 2, two, "Pair");
        c = casprix_native_obj_alloc(16, 0, NULL, "Leaf");
        store_managed(a, 8, b);
        store_managed(b, 8, a);
        store_managed(b, 16, c);
        CHECK(reaches(b, c));
        wa = arc_weak_create(a);
        wb = arc_weak_create(b);
        wc = arc_weak_create(c);
        casprix_native_arc_release(a);
        casprix_native_arc_release(b);
        CHECK(!arc_weak_is_alive(wa));
        CHECK(!arc_weak_is_alive(wb));
        CHECK(arc_weak_is_alive(wc));
        CHECK(arc_strong_count(c) == 1);
        casprix_native_arc_release(c);
        CHECK(!arc_weak_is_alive(wc));
        CHECK(casprix_native_live_objects() == baseline);
        arc_weak_release(&wa);
        arc_weak_release(&wb);
        arc_weak_release(&wc);
    }

    /* A cycle pointing at a scanned, externally rooted child must restore
     * that child's trial decrement before cycle-clear releases the edge. */
    {
        int two[2] = { 8, 16 };
        a = casprix_native_obj_alloc(24, 2, two, "Pair");
        b = casprix_native_obj_alloc(24, 2, two, "Pair");
        c = casprix_native_obj_alloc(16, 1, offsets, "Node");
        store_managed(a, 8, b);
        store_managed(b, 8, a);
        store_managed(b, 16, c);
        casprix_native_arc_retain(c);
        wa = arc_weak_create(a);
        wb = arc_weak_create(b);
        wc = arc_weak_create(c);
        casprix_native_arc_release(a);
        casprix_native_arc_release(b);
        CHECK(!arc_weak_is_alive(wa));
        CHECK(!arc_weak_is_alive(wb));
        CHECK(arc_weak_is_alive(wc));
        CHECK(arc_strong_count(c) == 2);
        casprix_native_arc_release(c);
        CHECK(arc_strong_count(c) == 1);
        casprix_native_arc_release(c);
        CHECK(!arc_weak_is_alive(wc));
        CHECK(casprix_native_live_objects() == baseline);
        arc_weak_release(&wa);
        arc_weak_release(&wb);
        arc_weak_release(&wc);
    }

    /* Shared child survives until both parents and the extra owner release. */
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    c = casprix_native_obj_alloc(16, 0, NULL, "Leaf");
    store_managed(a, 8, c);
    store_managed(b, 8, c);
    wc = arc_weak_create(c);
    casprix_native_arc_release(a);
    CHECK(arc_weak_is_alive(wc));
    casprix_native_arc_release(b);
    CHECK(arc_weak_is_alive(wc));
    casprix_native_arc_release(c);
    CHECK(!arc_weak_is_alive(wc));
    CHECK(casprix_native_live_objects() == baseline);
    arc_weak_release(&wc);

    /* Two independent cycles reclaimed in one process. */
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    store_managed(a, 8, b);
    store_managed(b, 8, a);
    casprix_native_arc_release(a);
    casprix_native_arc_release(b);
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    store_managed(a, 8, b);
    store_managed(b, 8, a);
    casprix_native_arc_release(a);
    casprix_native_arc_release(b);
    CHECK(casprix_native_live_objects() == baseline);

    /* Shared child remains alive while either parent holds it. */
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    c = casprix_native_obj_alloc(16, 0, NULL, "Leaf");
    store_managed(a, 8, c);
    store_managed(b, 8, c);
    wc = arc_weak_create(c);
    casprix_native_arc_release(c);
    CHECK(arc_weak_is_alive(wc));
    casprix_native_arc_release(a);
    CHECK(arc_weak_is_alive(wc));
    casprix_native_arc_release(b);
    CHECK(!arc_weak_is_alive(wc));
    CHECK(casprix_native_live_objects() == baseline);
    arc_weak_release(&wc);

    /* A cycle that loses its last external root later. */
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    store_managed(a, 8, b);
    store_managed(b, 8, a);
    casprix_native_arc_retain(a);
    casprix_native_arc_release(a);
    casprix_native_arc_release(b);
    wa = arc_weak_create(a);
    CHECK(arc_weak_is_alive(wa));
    casprix_native_arc_release(a);
    CHECK(!arc_weak_is_alive(wa));
    CHECK(casprix_native_live_objects() == baseline);
    arc_weak_release(&wa);

    /* A cycle whose last external root is a parent field must be reclaimed
     * when that parent is destroyed. Destructor child release has to
     * register the surviving scanned child. */
    {
        int box_off[1] = { 8 };
        a = casprix_native_obj_alloc(16, 1, offsets, "Node");
        b = casprix_native_obj_alloc(16, 1, offsets, "Node");
        c = casprix_native_obj_alloc(16, 1, box_off, "Box");
        store_managed(a, 8, b);
        store_managed(b, 8, a);
        store_managed(c, 8, a);
        wa = arc_weak_create(a);
        wb = arc_weak_create(b);
        wc = arc_weak_create(c);
        casprix_native_arc_release(a);
        casprix_native_arc_release(b);
        CHECK(arc_weak_is_alive(wa) && arc_weak_is_alive(wb) && arc_weak_is_alive(wc));
        casprix_native_arc_release(c);
        CHECK(!arc_weak_is_alive(wa));
        CHECK(!arc_weak_is_alive(wb));
        CHECK(!arc_weak_is_alive(wc));
        CHECK(casprix_native_live_objects() == baseline);
        arc_weak_release(&wa);
        arc_weak_release(&wb);
        arc_weak_release(&wc);
    }

    /* Collection with no new candidates must not destroy live objects. */
    a = casprix_native_obj_alloc(16, 0, NULL, "Leaf");
    CHECK(casprix_native_collect_cycles() == 0);
    CHECK(casprix_native_live_objects() == baseline + 1);
    casprix_native_arc_release(a);
    CHECK(casprix_native_live_objects() == baseline);

    /* Repeated allocation and collection. */
    for (int i = 0; i < 1000; i++) {
        a = casprix_native_obj_alloc(16, 1, offsets, "Node");
        b = casprix_native_obj_alloc(16, 1, offsets, "Node");
        store_managed(a, 8, b);
        store_managed(b, 8, a);
        casprix_native_arc_release(a);
        casprix_native_arc_release(b);
    }
    CHECK(casprix_native_live_objects() == baseline);

    if (failures) {
        fprintf(stderr, "native class oracle: %d failure(s)\n", failures);
        return 1;
    }
    printf("native class oracle: ok\n");
    return 0;
}
