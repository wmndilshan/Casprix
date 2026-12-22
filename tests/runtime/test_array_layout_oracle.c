/* Independent byte-level layout oracle for packed primitive heap arrays.
 * Verifies:
 *   - Header size (16B) + exact packed payload size: arc_get_header(arr)->size == 16 + len * elem_size
 *   - Exact 1/2/4/8-byte element stride for bool, i8, u8, i16, u16, i32, u32, i64, u64
 *   - Neighbor-element canary isolation and signed/unsigned boundary bit patterns
 *   - Lengths 0, 1, 2, 7, 8, 63, 64, 65, 128, 1024, 10000
 *   - Measured payload savings for 10,000 i8 elements (10,016 B vs 80,016 B unpacked)
 *   - Zero live-object delta and zero leaked descriptors after release
 */

#include "memory/arc.h"
#include "memory/native_array.h"
#include "memory/native_class.h"

#include <assert.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const int64_t kLengths[] = { 0, 1, 2, 7, 8, 63, 64, 65, 128, 1024, 10000 };
static const int kNumLengths = (int)(sizeof(kLengths) / sizeof(kLengths[0]));

static void check_header(void* arr, int64_t len, int32_t elem_size) {
    ArcHeader* h = arc_get_header(arr);
    size_t expected = 16u + (size_t)len * (size_t)elem_size;
    assert(arr != NULL);
    assert(h != NULL);
    assert(h->size == expected);
    assert(*(const int64_t*)((const char*)arr + 8) == len);
}

static void check_stride_1(const char* name, int64_t len, uint8_t lo, uint8_t hi) {
    void* arr = casprix_native_array_alloc(len, 1, 0);
    uint8_t* data = (uint8_t*)arr + 16;
    check_header(arr, len, 1);
    memset(data, 0xA5, (size_t)len);
    for (int64_t i = 0; i < len; i++) {
        uint8_t v = (i & 1) ? hi : lo;
        if (i == 0 && len > 1) v = lo;
        data[i] = v;
        if (i + 1 < len) assert(data[i + 1] == 0xA5);
    }
    for (int64_t i = 0; i < len; i++) {
        uint8_t expected = (i & 1) ? hi : lo;
        assert(data[i] == expected);
    }
    casprix_native_arc_release(arr);
    (void)name;
}

static void check_stride_2(const char* name, int64_t len, uint16_t lo, uint16_t hi) {
    void* arr = casprix_native_array_alloc(len, 2, 0);
    uint8_t* raw = (uint8_t*)arr + 16;
    check_header(arr, len, 2);
    memset(raw, 0xA5, (size_t)len * 2u);
    for (int64_t i = 0; i < len; i++) {
        uint16_t v = (i & 1) ? hi : lo;
        memcpy(raw + (size_t)i * 2u, &v, 2u);
        if (i + 1 < len) {
            assert(raw[(size_t)(i + 1) * 2u] == 0xA5);
            assert(raw[(size_t)(i + 1) * 2u + 1u] == 0xA5);
        }
    }
    for (int64_t i = 0; i < len; i++) {
        uint16_t expected = (i & 1) ? hi : lo;
        uint16_t got = 0;
        memcpy(&got, raw + (size_t)i * 2u, 2u);
        assert(got == expected);
    }
    casprix_native_arc_release(arr);
    (void)name;
}

static void check_stride_4(const char* name, int64_t len, uint32_t lo, uint32_t hi) {
    void* arr = casprix_native_array_alloc(len, 4, 0);
    uint8_t* raw = (uint8_t*)arr + 16;
    check_header(arr, len, 4);
    memset(raw, 0xA5, (size_t)len * 4u);
    for (int64_t i = 0; i < len; i++) {
        uint32_t v = (i & 1) ? hi : lo;
        memcpy(raw + (size_t)i * 4u, &v, 4u);
        if (i + 1 < len) {
            assert(raw[(size_t)(i + 1) * 4u] == 0xA5);
            assert(raw[(size_t)(i + 1) * 4u + 3u] == 0xA5);
        }
    }
    for (int64_t i = 0; i < len; i++) {
        uint32_t expected = (i & 1) ? hi : lo;
        uint32_t got = 0;
        memcpy(&got, raw + (size_t)i * 4u, 4u);
        assert(got == expected);
    }
    casprix_native_arc_release(arr);
    (void)name;
}

static void check_stride_8(const char* name, int64_t len, uint64_t lo, uint64_t hi) {
    void* arr = casprix_native_array_alloc(len, 8, 0);
    uint8_t* raw = (uint8_t*)arr + 16;
    check_header(arr, len, 8);
    memset(raw, 0xA5, (size_t)len * 8u);
    for (int64_t i = 0; i < len; i++) {
        uint64_t v = (i & 1) ? hi : lo;
        memcpy(raw + (size_t)i * 8u, &v, 8u);
        if (i + 1 < len) {
            assert(raw[(size_t)(i + 1) * 8u] == 0xA5);
            assert(raw[(size_t)(i + 1) * 8u + 7u] == 0xA5);
        }
    }
    for (int64_t i = 0; i < len; i++) {
        uint64_t expected = (i & 1) ? hi : lo;
        uint64_t got = 0;
        memcpy(&got, raw + (size_t)i * 8u, 8u);
        assert(got == expected);
    }
    casprix_native_arc_release(arr);
    (void)name;
}

int main(void) {
    int base = casprix_native_live_objects();
    int d0 = casprix_native_destroy_count();
    int total_allocs = 0;

    for (int k = 0; k < kNumLengths; k++) {
        int64_t len = kLengths[k];
        check_stride_1("bool", len, 0u, 1u);
        check_stride_1("i8", len, (uint8_t)INT8_MIN, (uint8_t)INT8_MAX);
        check_stride_1("u8", len, 0u, UINT8_MAX);
        check_stride_2("i16", len, (uint16_t)INT16_MIN, (uint16_t)INT16_MAX);
        check_stride_2("u16", len, 0u, UINT16_MAX);
        check_stride_4("i32", len, (uint32_t)INT32_MIN, (uint32_t)INT32_MAX);
        check_stride_4("u32", len, 0u, UINT32_MAX);
        check_stride_8("i64", len, (uint64_t)INT64_MIN, (uint64_t)INT64_MAX);
        check_stride_8("u64", len, 0u, UINT64_MAX);
        total_allocs += 9;
    }

    assert(casprix_native_live_objects() == base);
    assert(casprix_native_destroy_count() == d0 + total_allocs);
    assert(casprix_native_array_info_count() == 0);

    /* Explicit 10,000-element payload measurement report */
    {
        void* a_i8 = casprix_native_array_alloc(10000, 1, 0);
        void* a_i16 = casprix_native_array_alloc(10000, 2, 0);
        void* a_i32 = casprix_native_array_alloc(10000, 4, 0);
        void* a_i64 = casprix_native_array_alloc(10000, 8, 0);
        size_t s1 = arc_get_header(a_i8)->size;
        size_t s2 = arc_get_header(a_i16)->size;
        size_t s4 = arc_get_header(a_i32)->size;
        size_t s8 = arc_get_header(a_i64)->size;
        assert(s1 == 10016u);
        assert(s2 == 20016u);
        assert(s4 == 40016u);
        assert(s8 == 80016u);
        printf("PACKED_LAYOUT_ORACLE len=10000: i8=%llu B (vs 80016 B unpacked, %.2fx), i16=%llu B, i32=%llu B, i64=%llu B\n",
               (unsigned long long)s1, (double)s8 / (double)s1,
               (unsigned long long)s2, (unsigned long long)s4,
               (unsigned long long)s8);
        casprix_native_arc_release(a_i8);
        casprix_native_arc_release(a_i16);
        casprix_native_arc_release(a_i32);
        casprix_native_arc_release(a_i64);
    }

    assert(casprix_native_live_objects() == base);
    assert(casprix_native_array_info_count() == 0);
    printf("PASS array layout oracle (%d allocations across 9 scalar types x %d lengths)\n",
           total_allocs, kNumLengths);
    return 0;
}
