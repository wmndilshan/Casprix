/* Runtime driver for the independent graph oracle.
 * Each scenario is executed against the native class runtime. Live and
 * destroyed counts are printed as JSON so the Python oracle can compare
 * them with reachability, not with Bacon-Rajan trial deletion. */

#include "memory/native_class.h"
#include "memory/native_string.h"
#include "memory/arc.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void store_managed(void* obj, int offset, void* child) {
    void** slot = (void**)((char*)obj + offset);
    void* old = *slot;
    if (child) casprix_native_arc_retain(child);
    *slot = child;
    casprix_native_arc_release(old);
}

static int run_two_cycle(void) {
    int offsets[1] = { 8 };
    void* a;
    void* b;
    ArcWeak wa;
    ArcWeak wb;
    int baseline = casprix_native_live_objects();
    int destroys = casprix_native_destroy_count();
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    store_managed(a, 8, b);
    store_managed(b, 8, a);
    wa = arc_weak_create(a);
    wb = arc_weak_create(b);
    casprix_native_arc_release(a);
    casprix_native_arc_release(b);
    casprix_native_collect_cycles();
    printf("{\"scenario\":\"two_cycle\",\"live_count\":%d,\"destroyed_a\":%d,\"destroyed_b\":%d}\n",
           casprix_native_live_objects() - baseline,
           arc_weak_is_alive(wa) ? 0 : 1,
           arc_weak_is_alive(wb) ? 0 : 1);
    arc_weak_release(&wa);
    arc_weak_release(&wb);
    return casprix_native_live_objects() == baseline &&
           casprix_native_destroy_count() == destroys + 2 ? 0 : 1;
}

static int run_rooted_cycle(void) {
    int offsets[1] = { 8 };
    void* a;
    void* b;
    ArcWeak wa;
    ArcWeak wb;
    int baseline = casprix_native_live_objects();
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    store_managed(a, 8, b);
    store_managed(b, 8, a);
    wa = arc_weak_create(a);
    wb = arc_weak_create(b);
    casprix_native_arc_release(b);
    casprix_native_collect_cycles();
    printf("{\"scenario\":\"rooted_cycle\",\"live_count\":%d,\"a_alive\":%d,\"b_alive\":%d}\n",
           casprix_native_live_objects() - baseline,
           arc_weak_is_alive(wa), arc_weak_is_alive(wb));
    casprix_native_arc_release(a);
    arc_weak_release(&wa);
    arc_weak_release(&wb);
    return casprix_native_live_objects() == baseline ? 0 : 1;
}

static int run_parent_cycle(void) {
    int offsets[1] = { 8 };
    void* a;
    void* b;
    void* box;
    ArcWeak wa;
    ArcWeak wb;
    ArcWeak wbox;
    int baseline = casprix_native_live_objects();
    box = casprix_native_obj_alloc(16, 1, offsets, "Box");
    a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    store_managed(a, 8, b);
    store_managed(b, 8, a);
    store_managed(box, 8, a);
    wa = arc_weak_create(a);
    wb = arc_weak_create(b);
    wbox = arc_weak_create(box);
    casprix_native_arc_release(a);
    casprix_native_arc_release(b);
    casprix_native_collect_cycles();
    if (!arc_weak_is_alive(wa) || !arc_weak_is_alive(wb) || !arc_weak_is_alive(wbox)) {
        printf("{\"scenario\":\"parent_cycle\",\"live_count\":-1}\n");
        return 1;
    }
    casprix_native_arc_release(box);
    casprix_native_collect_cycles();
    printf("{\"scenario\":\"parent_cycle\",\"live_count\":%d,\"destroyed_a\":%d,\"destroyed_b\":%d,\"destroyed_box\":%d}\n",
           casprix_native_live_objects() - baseline,
           arc_weak_is_alive(wa) ? 0 : 1,
           arc_weak_is_alive(wb) ? 0 : 1,
           arc_weak_is_alive(wbox) ? 0 : 1);
    arc_weak_release(&wa);
    arc_weak_release(&wb);
    arc_weak_release(&wbox);
    return casprix_native_live_objects() == baseline ? 0 : 1;
}

static int run_cross_type_cycle(void) {
    int node_offsets[2] = { 8, 16 };
    int arr_offsets[1] = { 16 };
    void* a;
    void* b;
    void* arr;
    char* s1;
    char* s2;
    ArcWeak wa;
    ArcWeak wb;
    ArcWeak warr;
    ArcWeak ws1;
    ArcWeak ws2;
    int baseline = casprix_native_live_objects();
    int destroys = casprix_native_destroy_count();
    a = casprix_native_obj_alloc(24, 2, node_offsets, "Node");
    b = casprix_native_obj_alloc(24, 2, node_offsets, "Node");
    arr = casprix_native_obj_alloc(24, 1, arr_offsets, "Array");
    s1 = casprix_native_str_from_cstr("alpha");
    s2 = casprix_native_str_from_cstr("beta");
    *(int64_t*)((char*)arr + 8) = 1;
    /* A -> (S1, Arr), Arr -> B, B -> (A, S2) */
    store_managed(a, 8, s1);
    store_managed(a, 16, arr);
    store_managed(arr, 16, b);
    store_managed(b, 8, a);
    store_managed(b, 16, s2);
    wa = arc_weak_create(a);
    wb = arc_weak_create(b);
    warr = arc_weak_create(arr);
    ws1 = arc_weak_create(s1);
    ws2 = arc_weak_create(s2);
    casprix_native_arc_release(a);
    casprix_native_arc_release(b);
    casprix_native_arc_release(arr);
    casprix_native_arc_release(s1);
    casprix_native_arc_release(s2);
    casprix_native_collect_cycles();
    printf("{\"scenario\":\"cross_type_cycle\",\"live_count\":%d,"
           "\"destroyed_a\":%d,\"destroyed_b\":%d,\"destroyed_arr\":%d,"
           "\"destroyed_s1\":%d,\"destroyed_s2\":%d}\n",
           casprix_native_live_objects() - baseline,
           arc_weak_is_alive(wa) ? 0 : 1,
           arc_weak_is_alive(wb) ? 0 : 1,
           arc_weak_is_alive(warr) ? 0 : 1,
           arc_weak_is_alive(ws1) ? 0 : 1,
           arc_weak_is_alive(ws2) ? 0 : 1);
    arc_weak_release(&wa);
    arc_weak_release(&wb);
    arc_weak_release(&warr);
    arc_weak_release(&ws1);
    arc_weak_release(&ws2);
    /* A, B, and Arr run class destructors; S1 and S2 are acyclic leaf strings. */
    return casprix_native_live_objects() == baseline &&
           casprix_native_destroy_count() == destroys + 3 ? 0 : 1;
}

int main(int argc, char** argv) {
    const char* scenario = argc > 1 ? argv[1] : "all";
    int rc = 0;
    casprix_native_reset_counts();
    if (strcmp(scenario, "two_cycle") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_two_cycle();
    if (strcmp(scenario, "rooted_cycle") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_rooted_cycle();
    if (strcmp(scenario, "parent_cycle") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_parent_cycle();
    if (strcmp(scenario, "cross_type_cycle") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_cross_type_cycle();
    return rc;
}
