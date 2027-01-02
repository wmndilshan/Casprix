/* Runtime unit test for scalable ARC-managed dynamic arrays.
 * Verifies:
 *   - Lengths 0, 1, 63, 64, 65, 128, 1024, and 10000 with managed elements
 *   - Cycles through large arrays (> 64 elements) reclaimed with live_delta == 0
 *   - Element replacement and shared references
 *   - O(1) interned array metadata descriptor count
 *   - Bounds-check and overflow aborts when invoked with subtest mode arg
 */

#include "memory/arc.h"
#include "memory/native_array.h"
#include "memory/native_class.h"
#include "memory/native_string.h"

#include <assert.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void store_elem(void* arr, int64_t idx, void* val) {
    void** slot = (void**)((char*)arr + 16 + (size_t)idx * sizeof(void*));
    void* old = *slot;
    if (val) casprix_native_arc_retain(val);
    *slot = val;
    casprix_native_arc_release(old);
}

static void store_field(void* obj, int off, void* val) {
    void** slot = (void**)((char*)obj + off);
    void* old = *slot;
    if (val) casprix_native_arc_retain(val);
    *slot = val;
    casprix_native_arc_release(old);
}

static void test_primitive_lengths(void) {
    static const int64_t lengths[] = { 0, 1, 63, 64, 65, 128, 1024, 10000 };
    int base = casprix_native_live_objects();
    int d0 = casprix_native_destroy_count();
    int n = (int)(sizeof(lengths) / sizeof(lengths[0]));
    void* arrs[8];

    for (int k = 0; k < n; k++) {
        int64_t len = lengths[k];
        arrs[k] = casprix_native_array_alloc(len, 8, 0);
        assert(arrs[k] != NULL);
        assert(*(int64_t*)((char*)arrs[k] + 8) == len);
        for (int64_t i = 0; i < len; i++) {
            casprix_native_array_bounds_check(arrs[k], i);
            ((int64_t*)((char*)arrs[k] + 16))[i] = i * 3 + 1;
        }
        /* All 8 distinct lengths must share 1 interned descriptor. */
        assert(casprix_native_array_info_count() == 1);
    }
    for (int k = 0; k < n; k++) {
        int64_t len = lengths[k];
        for (int64_t i = 0; i < len; i++) {
            assert(((int64_t*)((char*)arrs[k] + 16))[i] == i * 3 + 1);
        }
        casprix_native_arc_release(arrs[k]);
    }
    assert(casprix_native_live_objects() == base);
    assert(casprix_native_destroy_count() == d0 + n);
    assert(casprix_native_array_info_count() == 0);
    printf("PASS primitive lengths (0..10000, O(1) metadata)\n");
}

static void test_managed_lengths_and_cycles(void) {
    static const int64_t lengths[] = { 0, 1, 63, 64, 65, 128, 1024, 10000 };
    int node_off[1] = { 8 };
    int n = (int)(sizeof(lengths) / sizeof(lengths[0]));

    for (int k = 0; k < n; k++) {
        int64_t len = lengths[k];
        int base = casprix_native_live_objects();
        int d0 = casprix_native_destroy_count();
        void* arr = casprix_native_array_alloc(len, 8, 1);
        assert(arr != NULL);
        assert(casprix_native_array_info_count() == 1);

        /* Populate every slot with a Node that points back to arr, creating
         * a length-way cycle through the array (far beyond the old 64-offset cap). */
        for (int64_t i = 0; i < len; i++) {
            void* node = casprix_native_obj_alloc(16, 1, node_off, "Node");
            store_field(node, 8, arr);
            store_elem(arr, i, node);
            casprix_native_arc_release(node);
        }
        /* Replace first slot with a fresh string leaf when non-empty. */
        if (len > 0) {
            char* s = casprix_native_str_from_cstr("leaf");
            store_elem(arr, 0, s);
            casprix_native_arc_release(s);
        }
        casprix_native_arc_release(arr);
        casprix_native_collect_cycles();

        assert(casprix_native_live_objects() == base);
        assert(casprix_native_destroy_count() == d0 + (int)len + 1);
        assert(casprix_native_array_info_count() == 0);
    }
    printf("PASS managed lengths and cycles (0..10000, zero leaks)\n");
}

static void test_shared_refs(void) {
    int node_off[1] = { 8 };
    int base = casprix_native_live_objects();
    int d0 = casprix_native_destroy_count();
    void* shared = casprix_native_obj_alloc(16, 1, node_off, "Node");
    void* arr = casprix_native_array_alloc(80, 8, 1);
    ArcWeak wshared = arc_weak_create(shared);

    for (int64_t i = 0; i < 80; i++) {
        store_elem(arr, i, shared);
    }
    casprix_native_arc_release(shared);
    casprix_native_collect_cycles();
    assert(arc_weak_is_alive(wshared));

    /* Overwrite first 79 slots: shared must remain alive until slot 79 clears. */
    for (int64_t i = 0; i < 79; i++) {
        store_elem(arr, i, NULL);
    }
    assert(arc_weak_is_alive(wshared));

    casprix_native_arc_release(arr);
    casprix_native_collect_cycles();
    assert(!arc_weak_is_alive(wshared));
    arc_weak_release(&wshared);
    assert(casprix_native_live_objects() == base);
    assert(casprix_native_destroy_count() == d0 + 2);
    printf("PASS shared managed refs across 80-slot array\n");
}

static void test_deep_chain_iterative(void) {
    int node_off[1] = { 8 };
    int base = casprix_native_live_objects();
    int d0 = casprix_native_destroy_count();
    enum { DEPTH = 10000 };
    void* tail = casprix_native_obj_alloc(16, 1, node_off, "Node");
    void* prev = tail;
    for (int i = 1; i < DEPTH; i++) {
        void* cur = casprix_native_obj_alloc(16, 1, node_off, "Node");
        store_field(cur, 8, prev);
        casprix_native_arc_release(prev);
        prev = cur;
    }
    /* Close a 10,000-node cycle; recursive collector would risk stack overflow. */
    store_field(tail, 8, prev);
    casprix_native_arc_release(prev);
    casprix_native_collect_cycles();
    assert(casprix_native_live_objects() == base);
    assert(casprix_native_destroy_count() == d0 + DEPTH);
    printf("PASS deep 10,000-node cycle collected iteratively\n");
}

/* Managed places can hold small enum values, which are odd numbers and not
 * addresses (arc_object). They take part in a cycle here. */
static void test_numbers_in_managed_places(void) {
    void* const some = (void*)(uintptr_t)0xffffffff01u;
    void* const none = (void*)(uintptr_t)3;
    const int offsets[2] = { 8, 16 };
    void* arr = casprix_native_array_alloc(3, 8, 1);
    void* node = casprix_native_obj_alloc(24, 2, offsets, "Node");
    const int before = casprix_native_live_objects();
    assert(!arc_object(some) && !arc_object(none) && !arc_object(NULL));
    assert(arc_object(arr) == arr && arc_object(node) == node);
    casprix_native_arc_retain(some);
    casprix_native_arc_release(some);
    store_elem(arr, 0, some);
    store_elem(arr, 1, node);
    store_elem(arr, 2, none);
    store_field(node, 8, none);
    store_field(node, 16, arr);
    store_elem(arr, 0, none); /* number over number */
    casprix_native_arc_release(node);
    (void)casprix_native_collect_cycles();
    assert(casprix_native_live_objects() == before);
    casprix_native_arc_release(arr);
    (void)casprix_native_collect_cycles();
    assert(casprix_native_live_objects() == before - 2);
}

static void* tagged(void* obj, unsigned tag) {
    return (void*)((uintptr_t)obj | tag);
}

/* References that carry a variant count, are scanned and keep their object like plain
 * ones. All of them mean the same object. */
static void test_tagged_references(void) {
    const int offsets[2] = { 8, 16 };
    const int before = casprix_native_live_objects();
    void* node = casprix_native_obj_alloc(24, 2, offsets, "Node");
    void* arr = casprix_native_array_alloc(3, 8, 1);
    ArcWeak weak;
    for (unsigned tag = 2; tag <= ARC_TAG_BITS; tag += 2) {
        assert(arc_object(tagged(node, tag)) == node && !arc_object(tagged(NULL, tag)));
        casprix_native_arc_retain(tagged(node, tag));
        assert(arc_strong_count(node) == (int)(tag / 2 + 1));
        casprix_native_arc_release(tagged(node, tag == 6 ? 2 : tag + 2));
        casprix_native_arc_release(tagged(NULL, tag));
        store_elem(arr, tag / 2 - 1, tagged(node, tag));
        assert(arc_strong_count(node) == (int)(tag / 2 + 1));
    }
    weak = arc_weak_create(node);
    store_field(node, 8, tagged(node, 2)); /* a cycle of one */
    casprix_native_arc_release(node);      /* the variable */
    assert(casprix_native_collect_cycles() == 0);
    assert(arc_strong_count(node) == 4 && arc_weak_is_alive(weak)); /* the array holds it */
    store_field(node, 16, tagged(arr, 4)); /* and one through the array */
    assert(arc_weak_upgrade(weak) == node);
    casprix_native_arc_release(tagged(node, 6));
    casprix_native_arc_release(arr);
    (void)casprix_native_collect_cycles();
    assert(!arc_weak_is_alive(weak) && !arc_weak_upgrade(weak));
    arc_weak_release(&weak);
    assert(casprix_native_live_objects() == before);
}

int main(int argc, char** argv) {
    if (argc > 1) {
        if (strcmp(argv[1], "oob_pos") == 0) {
            void* a = casprix_native_array_alloc(3, 8, 0);
            casprix_native_array_bounds_check(a, 3);
            return 0;
        }
        if (strcmp(argv[1], "oob_neg") == 0) {
            void* a = casprix_native_array_alloc(3, 8, 0);
            casprix_native_array_bounds_check(a, -1);
            return 0;
        }
        if (strcmp(argv[1], "oob_empty") == 0) {
            void* a = casprix_native_array_alloc(0, 8, 0);
            casprix_native_array_bounds_check(a, 0);
            return 0;
        }
        if (strcmp(argv[1], "overflow") == 0) {
            (void)casprix_native_array_alloc(INT64_MAX, 8, 0);
            return 0;
        }
        if (strcmp(argv[1], "not_an_object") == 0) {
            void* a = casprix_native_array_alloc(3, 8, 0);
            signal(SIGABRT, _Exit); /* CTest takes a signal for a failure */
            arc_release((char*)a + 4);
            return 0;
        }
        return 2;
    }
    casprix_native_reset_counts();
    test_primitive_lengths();
    test_managed_lengths_and_cycles();
    test_shared_refs();
    test_deep_chain_iterative();
    test_numbers_in_managed_places();
    test_tagged_references();
    return 0;
}
