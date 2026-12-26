/* Runtime driver for the independent graph oracle.
 * Each scenario is executed against the native class runtime. Live and
 * destroyed counts are printed as JSON so the Python oracle can compare
 * them with reachability, not with Bacon-Rajan trial deletion. */

#include "memory/cycle_gc.h"
#include "memory/native_array.h"
#include "memory/native_class.h"
#include "memory/native_strbuf.h"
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

static int run_large_array_cycle(void) {
    int node_off[1] = { 8 };
    enum { N = 128 };
    void* arr;
    char* leaf;
    ArcWeak warr;
    ArcWeak wleaf;
    ArcWeak wnodes[N];
    int all_dead = 1;
    int baseline = casprix_native_live_objects();
    int destroys = casprix_native_destroy_count();
    arr = casprix_native_array_alloc(N, 8, 1);
    leaf = casprix_native_str_from_cstr("large-arr-leaf");
    for (int i = 0; i < N; i++) {
        void* node = casprix_native_obj_alloc(16, 1, node_off, "Node");
        store_managed(node, 8, arr);
        store_managed(arr, 16 + i * 8, node);
        wnodes[i] = arc_weak_create(node);
        casprix_native_arc_release(node);
    }
    /* Replace slot 0 with a string leaf to mix string + class + array. */
    store_managed(arr, 16, leaf);
    warr = arc_weak_create(arr);
    wleaf = arc_weak_create(leaf);
    casprix_native_arc_release(leaf);
    casprix_native_arc_release(arr);
    casprix_native_collect_cycles();
    for (int i = 0; i < N; i++) {
        if (arc_weak_is_alive(wnodes[i])) all_dead = 0;
        arc_weak_release(&wnodes[i]);
    }
    printf("{\"scenario\":\"large_array_cycle\",\"live_count\":%d,"
           "\"destroyed_arr\":%d,\"destroyed_leaf\":%d,\"all_nodes_dead\":%d,"
           "\"array_info_count\":%d}\n",
           casprix_native_live_objects() - baseline,
           arc_weak_is_alive(warr) ? 0 : 1,
           arc_weak_is_alive(wleaf) ? 0 : 1,
           all_dead,
           casprix_native_array_info_count());
    arc_weak_release(&warr);
    arc_weak_release(&wleaf);
    return casprix_native_live_objects() == baseline &&
           casprix_native_destroy_count() == destroys + N + 1 &&
           all_dead && casprix_native_array_info_count() == 0 ? 0 : 1;
}

static int run_multi_component_cycle(void) {
    int node_off[1] = { 8 };
    int baseline = casprix_native_live_objects();
    int destroys = casprix_native_destroy_count();
    void* c1a = casprix_native_obj_alloc(16, 1, node_off, "Node");
    void* c1b = casprix_native_obj_alloc(16, 1, node_off, "Node");
    void* c2a = casprix_native_obj_alloc(16, 1, node_off, "Node");
    void* c2b = casprix_native_obj_alloc(16, 1, node_off, "Node");
    void* root = casprix_native_obj_alloc(16, 1, node_off, "Root");
    ArcWeak wc1a = arc_weak_create(c1a);
    ArcWeak wc1b = arc_weak_create(c1b);
    ArcWeak wc2a = arc_weak_create(c2a);
    ArcWeak wc2b = arc_weak_create(c2b);
    ArcWeak wroot = arc_weak_create(root);
    store_managed(c1a, 8, c1b);
    store_managed(c1b, 8, c1a);
    store_managed(c2a, 8, c2b);
    store_managed(c2b, 8, c2a);
    store_managed(root, 8, c2a);
    casprix_native_arc_release(c1a);
    casprix_native_arc_release(c1b);
    casprix_native_arc_release(c2a);
    casprix_native_arc_release(c2b);
    casprix_native_collect_cycles();
    int mid_live = casprix_native_live_objects() - baseline;
    int mid_ok = !arc_weak_is_alive(wc1a) && !arc_weak_is_alive(wc1b) &&
                 arc_weak_is_alive(wc2a) && arc_weak_is_alive(wc2b) &&
                 arc_weak_is_alive(wroot) && mid_live == 3;
    casprix_native_arc_release(root);
    casprix_native_collect_cycles();
    printf("{\"scenario\":\"multi_component_cycle\",\"mid_live_count\":%d,"
           "\"live_count\":%d,\"destroyed_c1a\":%d,\"destroyed_c1b\":%d,"
           "\"destroyed_c2a\":%d,\"destroyed_c2b\":%d,\"destroyed_root\":%d}\n",
           mid_live,
           casprix_native_live_objects() - baseline,
           arc_weak_is_alive(wc1a) ? 0 : 1,
           arc_weak_is_alive(wc1b) ? 0 : 1,
           arc_weak_is_alive(wc2a) ? 0 : 1,
           arc_weak_is_alive(wc2b) ? 0 : 1,
           arc_weak_is_alive(wroot) ? 0 : 1);
    arc_weak_release(&wc1a);
    arc_weak_release(&wc1b);
    arc_weak_release(&wc2a);
    arc_weak_release(&wc2b);
    arc_weak_release(&wroot);
    return mid_ok && casprix_native_live_objects() == baseline &&
           casprix_native_destroy_count() == destroys + 5 ? 0 : 1;
}

/* ── Oracle replay ───────────────────────────────────────────────────────
 * `replay` reads operations generated by managed_graph_oracle.py from stdin
 * and performs them on real runtime objects, the way compiled code would:
 *
 *   n ID KIND SLOTS   allocate (the reference is owned by one root)
 *   + ID / - ID       add / remove a root
 *   e SRC SLOT DST    store DST (or -1 for null) into a managed slot
 *   g SLOT DST        store DST (or -1 for null) into a module variable
 *   c                 collect, then print the ids that are still alive
 *   t                 end of trial: print what is left and start afresh
 *
 * Knowing which ids are alive takes weak references, and those keep the memory
 * of dead objects readable. `replay_unobserved` holds none, as compiled code
 * does, and prints only how many objects are alive.
 */

enum { REPLAY_MAX_OBJECTS = 256, REPLAY_MAX_SLOTS = 16, REPLAY_GLOBALS = 4 };

typedef struct {
    char    kind;       /* n class, d subclass, a array, f closure, s string, b strbuf */
    int     slots;
    void*   object;
    ArcWeak weak;
} ReplayObject;

/* A subclass object: one inherited managed field, an inherited integer that is
 * not a valid pointer, then the subclass's own managed fields. Its description
 * is static, as in compiled programs, and slot 0 of its method table is an
 * override that knows the exact class. */
static const uint64_t REPLAY_SCALAR = 0x5ca1ab1e5ca1ab1fULL;
typedef int (*ReplayMethod)(const void* self);

static int replay_base_method(const void* self) { (void)self; return -1; }
static int replay_derived_method(const void* self) {
    const CasprixNativeClassInfo* type = *(CasprixNativeClassInfo* const*)self;
    return *(const uint64_t*)((const char*)self + 16) == REPLAY_SCALAR ? type->n_managed : -2;
}

static int replay_slot_offset(char kind, int slot) {
    /* Classes hold fields from 8; arrays and closures hold managed values from 16. */
    if (kind == 'd') return slot == 0 ? 8 : 16 + 8 * slot;
    return (kind == 'n' ? 8 : 16) + 8 * slot;
}

static void* replay_new_derived(int slots) {
    static int offsets[REPLAY_MAX_SLOTS];
    static CasprixNativeClassInfo types[REPLAY_MAX_SLOTS + 1];
    static void (*const methods[2])(void) = {
        (void (*)(void))replay_derived_method, (void (*)(void))replay_base_method
    };
    CasprixNativeClassInfo* type = &types[slots];
    char* object;
    for (int i = 0; i < REPLAY_MAX_SLOTS; i++) offsets[i] = replay_slot_offset('d', i);
    type->methods = methods;
    type->name = "ReplayDerived";
    type->size = 24 + 8 * (slots - 1);
    type->n_managed = slots;
    type->offsets = offsets;
    object = (char*)casprix_native_class_new(type);
    if (object) *(uint64_t*)(object + 16) = REPLAY_SCALAR;
    return object;
}

static void* replay_alloc(char kind, int slots) {
    int offsets[REPLAY_MAX_SLOTS];
    for (int i = 0; i < slots; i++) offsets[i] = replay_slot_offset(kind, i);
    switch (kind) {
        case 'n': return casprix_native_obj_alloc(8 + 8 * slots, slots, offsets, "ReplayNode");
        case 'd': return slots > 0 ? replay_new_derived(slots) : NULL;
        case 'f': return casprix_native_obj_alloc(16 + 8 * slots, slots, offsets, "$closure");
        case 'a': return casprix_native_array_alloc(slots, 8, 1);
        case 's': return casprix_native_str_from_cstr("replayed");
        case 'b': return casprix_native_strbuf_from_cstr("replayed");
        default:  return NULL;
    }
}

/* A live leaf must still have its contents, a subclass object its methods. */
static int replay_content_ok(const ReplayObject* o) {
    if (o->kind == 'd') {
        const CasprixNativeClassInfo* type = *(CasprixNativeClassInfo* const*)o->object;
        return ((ReplayMethod)type->methods[0])(o->object) == o->slots;
    }
    if (o->kind == 's') return strcmp((const char*)o->object, "replayed") == 0;
    if (o->kind == 'b')
        return casprix_native_strbuf_len((const CasprixStrBuf*)o->object) == 8;
    return 1;
}

static int run_replay(int observed) {
    static ReplayObject objects[REPLAY_MAX_OBJECTS];
    void* globals[REPLAY_GLOBALS] = { NULL };
    int count = 0;
    int trial = 0;
    int baseline = casprix_native_live_objects();
    char op[4];
    while (scanf("%3s", op) == 1) {
        int id = 0;
        int slot;
        int dst;
        if (op[0] == 'n') {
            char kind[4];
            int slots;
            ReplayObject* o;
            if (scanf("%d %3s %d", &id, kind, &slots) != 3 || id != count ||
                count >= REPLAY_MAX_OBJECTS || slots < 0 || slots > REPLAY_MAX_SLOTS)
                return 2;
            o = &objects[count++];
            o->kind = kind[0];
            o->slots = slots;
            o->object = replay_alloc(kind[0], slots);
            if (!o->object) return 2;
            if (observed) o->weak = arc_weak_create(o->object);
        } else if (op[0] == '+' || op[0] == '-') {
            if (scanf("%d", &id) != 1 || id < 0 || id >= count) return 2;
            if (op[0] == '+') casprix_native_arc_retain(objects[id].object);
            else casprix_native_arc_release(objects[id].object);
        } else if (op[0] == 'e') {
            if (scanf("%d %d %d", &id, &slot, &dst) != 3 || id < 0 || id >= count ||
                slot < 0 || slot >= objects[id].slots || dst >= count)
                return 2;
            store_managed(objects[id].object, replay_slot_offset(objects[id].kind, slot),
                          dst < 0 ? NULL : objects[dst].object);
        } else if (op[0] == 'g') {
            if (scanf("%d %d", &slot, &dst) != 2 || slot < 0 || slot >= REPLAY_GLOBALS ||
                dst >= count)
                return 2;
            store_managed(globals, 8 * slot, dst < 0 ? NULL : objects[dst].object);
        } else if (op[0] == 'c') {
            casprix_native_collect_cycles();
            printf("c %d", trial);
            if (!observed) printf(" %d", casprix_native_live_objects() - baseline);
            for (int i = 0; observed && i < count; i++) {
                if (!arc_weak_is_alive(objects[i].weak)) continue;
                printf(" %d", i);
                if (!replay_content_ok(&objects[i])) printf("!corrupt");
            }
            printf("\n");
        } else if (op[0] == 't') {
            casprix_native_collect_cycles();
            printf("t %d %d\n", trial++, casprix_native_live_objects() - baseline);
            for (int i = 0; observed && i < count; i++) arc_weak_release(&objects[i].weak);
            count = 0;
        } else {
            return 2;
        }
    }
    return 0;
}

/* A member of a garbage cycle becomes a suspect while the buffer is full. The
 * collection that makes room may free that very object, so it must not be
 * remembered afterwards. */
static int run_suspect_overflow(void) {
    enum { CAPACITY = 4 };
    int offsets[1] = { 8 };
    void* keep[CAPACITY - 1];
    CycleGCConfig config = { 1000, CAPACITY, true, CYCLE_GC_POLICY_BACKOFF, false };
    CycleCollector* cc = cycle_gc_create_with_config(config);
    int baseline = casprix_native_live_objects();
    void* a = casprix_native_obj_alloc(16, 1, offsets, "Node");
    void* b = casprix_native_obj_alloc(16, 1, offsets, "Node");
    int left;
    if (!cc) return 1;
    store_managed(a, 8, b);
    store_managed(b, 8, a);
    for (int i = 0; i < CAPACITY - 1; i++) {
        keep[i] = casprix_native_obj_alloc(16, 1, offsets, "Node");
        cycle_gc_add_suspect(cc, keep[i]);
    }
    (void)arc_release_survived(a);
    cycle_gc_add_suspect(cc, a);
    (void)arc_release_survived(b);
    cycle_gc_add_suspect(cc, b);
    left = cc->suspect_count;
    for (int i = 0; i < left; i++)
        if (cc->suspects[i] == b && casprix_native_live_objects() == baseline + CAPACITY - 1) {
            fprintf(stderr, "suspect_overflow: buffer refers to a freed object\n");
            return 1;
        }
    cycle_gc_collect(cc);
    left = casprix_native_live_objects() - baseline;
    cycle_gc_destroy(cc);
    for (int i = 0; i < CAPACITY - 1; i++) casprix_native_arc_release(keep[i]);
    if (left != CAPACITY - 1) {
        fprintf(stderr, "suspect_overflow: %d objects left, expected %d\n", left, CAPACITY - 1);
        return 1;
    }
    return 0;
}

/* Small rings die beside a long list that is alive and in use. Each collection
 * looks at the whole list, so the work must be paid for by enough suspects,
 * and the rings that wait meanwhile must not outgrow the list. */
static int run_work_policy(void) {
    enum { LIST = 2000, RINGS = 2000 };
    int offsets[1] = { 8 };
    static void* node[LIST];
    CycleGCConfig config = { 1, CYCLE_GC_DEFAULT_MAX_SUSPECTS, true, CYCLE_GC_POLICY_WORK, false };
    CycleCollector* cc = cycle_gc_create_with_config(config);
    const int baseline = casprix_native_live_objects();
    int peak = 0;
    CycleGCStats stats;
    if (!cc) return 1;
    for (int i = 0; i < LIST; i++) {
        node[i] = casprix_native_obj_alloc(16, 1, offsets, "Node");
        if (i > 0) *(void**)((char*)node[i] + 8) = arc_retain(node[i - 1]);
    }
    for (int i = 0; i < RINGS; i++) {
        void* a = casprix_native_obj_alloc(16, 1, offsets, "Node");
        void* b = casprix_native_obj_alloc(16, 1, offsets, "Node");
        *(void**)((char*)a + 8) = arc_retain(b);
        *(void**)((char*)b + 8) = arc_retain(a);
        if (arc_release_survived(b)) cycle_gc_add_suspect(cc, b);
        if (arc_release_survived(a)) cycle_gc_add_suspect(cc, a);
        (void)arc_retain(node[LIST - 1]);
        if (arc_release_survived(node[LIST - 1])) cycle_gc_add_suspect(cc, node[LIST - 1]);
        cycle_gc_collect_if_needed(cc);
        if (casprix_native_live_objects() - baseline > peak)
            peak = casprix_native_live_objects() - baseline;
    }
    cycle_gc_collect(cc);
    stats = cycle_gc_get_stats(cc);
    cycle_gc_destroy(cc);
    if (casprix_native_live_objects() != baseline + LIST || stats.objects_collected != 2 * RINGS) {
        fprintf(stderr, "work_policy: %d objects left\n", casprix_native_live_objects() - baseline);
        return 1;
    }
    if (stats.nodes_visited + stats.edges_traversed > 64 * stats.suspects_buffered || peak > 2 * LIST) {
        fprintf(stderr, "work_policy: %u looked at for %u suspects, %d objects at most\n",
                (unsigned)(stats.nodes_visited + stats.edges_traversed),
                (unsigned)stats.suspects_buffered, peak);
        return 1;
    }
    for (int i = 0; i < LIST; i++) casprix_native_arc_release(node[i]);
    return casprix_native_live_objects() == baseline ? 0 : 1;
}

/* A suspect may die by an ordinary release while it waits in the buffer. The
 * buffer must not touch its memory after that (checked by AddressSanitizer),
 * nor mistake a new object at the same address for it. */
static int run_suspect_dies_buffered(void) {
    int offsets[1] = { 8 };
    CycleGCConfig config = { 1000, 64, true, CYCLE_GC_POLICY_BACKOFF, false };
    CycleCollector* cc = cycle_gc_create_with_config(config);
    int baseline = casprix_native_live_objects();
    void* reused[8];
    int left;
    if (!cc) return 1;
    for (int i = 0; i < 8; i++) {
        void* obj = casprix_native_obj_alloc(16, 1, offsets, "Node");
        cycle_gc_add_suspect(cc, obj);
        (void)arc_release_survived(obj);
    }
    for (int i = 0; i < 8; i++) {
        reused[i] = casprix_native_obj_alloc(16, 1, offsets, "Node");
        for (int k = 0; k < cc->suspect_count; k++)
            if (cc->suspects[k] == reused[i]) {
                fprintf(stderr, "suspect_dies_buffered: freed memory is still buffered\n");
                return 1;
            }
    }
    cycle_gc_collect(cc);
    left = casprix_native_live_objects() - baseline;
    for (int i = 0; i < 8; i++) casprix_native_arc_release(reused[i]);
    cycle_gc_destroy(cc);
    return left == 8 && casprix_native_live_objects() == baseline ? 0 : 1;
}

/* A suspect that looks like garbage until a later suspect turns out to be its
 * live owner must remain eligible: once the owner is gone, it is garbage. */
static int run_rescued_suspect(void) {
    int offsets[1] = { 8 };
    CycleGCConfig config = { 1000, 64, true, CYCLE_GC_POLICY_BACKOFF, false };
    CycleCollector* cc = cycle_gc_create_with_config(config);
    int baseline = casprix_native_live_objects();
    void* owner = casprix_native_obj_alloc(16, 1, offsets, "Node");
    void* loop = casprix_native_obj_alloc(16, 1, offsets, "Node");
    int left;
    if (!cc) return 1;
    store_managed(loop, 8, loop);
    store_managed(owner, 8, loop);
    (void)arc_release_survived(loop);
    cycle_gc_add_suspect(cc, loop);
    cycle_gc_add_suspect(cc, owner);
    cycle_gc_collect(cc);
    if (casprix_native_live_objects() != baseline + 2) return 1;

    /* loop may be gone after this: nothing below touches it. */
    store_managed(owner, 8, NULL);
    casprix_native_collect_cycles();
    left = casprix_native_live_objects() - baseline;
    casprix_native_arc_release(owner);
    cycle_gc_destroy(cc);
    if (left != 1) {
        fprintf(stderr, "rescued_suspect: %d objects left, expected 1\n", left);
        return 1;
    }
    return 0;
}

/* After many fruitless collections the collector waits longer between runs.
 * It must still reclaim garbage by itself, within a bounded amount, and go
 * back to collecting promptly once it finds some. */
static int run_backoff(void) {
    int offsets[1] = { 8 };
    int baseline = casprix_native_live_objects();
    void* live = casprix_native_obj_alloc(16, 1, offsets, "Node");
    int peak = 0;
    int settled;
    for (int i = 0; i < 20000; i++) {
        casprix_native_arc_retain(live);
        casprix_native_arc_release(live);
    }
    for (int i = 0; i < 20000; i++) {
        void* a = casprix_native_obj_alloc(16, 1, offsets, "Node");
        void* b = casprix_native_obj_alloc(16, 1, offsets, "Node");
        int now;
        store_managed(a, 8, b);
        store_managed(b, 8, a);
        casprix_native_arc_release(a);
        casprix_native_arc_release(b);
        now = casprix_native_live_objects() - baseline;
        if (now > peak) peak = now;
    }
    settled = casprix_native_live_objects() - baseline;
    casprix_native_arc_release(live);
    casprix_native_collect_cycles();
    if (peak > 2 * CYCLE_GC_DEFAULT_MAX_SUSPECTS + 3 || settled > 64 ||
        casprix_native_live_objects() != baseline) {
        fprintf(stderr, "backoff: peak=%d settled=%d left=%d\n", peak, settled,
                casprix_native_live_objects() - baseline);
        return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    const char* scenario = argc > 1 ? argv[1] : "all";
    int rc = 0;
    casprix_native_reset_counts();
    if (strcmp(scenario, "replay") == 0) return run_replay(1);
    if (strcmp(scenario, "replay_unobserved") == 0) return run_replay(0);
    if (strcmp(scenario, "suspect_overflow") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_suspect_overflow();
    if (strcmp(scenario, "work_policy") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_work_policy();
    if (strcmp(scenario, "suspect_dies_buffered") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_suspect_dies_buffered();
    if (strcmp(scenario, "rescued_suspect") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_rescued_suspect();
    if (strcmp(scenario, "backoff") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_backoff();
    if (strcmp(scenario, "two_cycle") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_two_cycle();
    if (strcmp(scenario, "rooted_cycle") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_rooted_cycle();
    if (strcmp(scenario, "parent_cycle") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_parent_cycle();
    if (strcmp(scenario, "cross_type_cycle") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_cross_type_cycle();
    if (strcmp(scenario, "large_array_cycle") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_large_array_cycle();
    if (strcmp(scenario, "multi_component_cycle") == 0 || strcmp(scenario, "all") == 0)
        rc |= run_multi_component_cycle();
    return rc;
}
