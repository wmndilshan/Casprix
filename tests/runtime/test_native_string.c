/* Unit tests for managed ARC-backed native strings. */

#include "memory/arc.h"
#include "memory/native_class.h"
#include "memory/native_string.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

int main(void) {
    int baseline = casprix_native_live_objects();
    char* empty;
    char* a;
    char* b;
    char* ab;
    char* null_str;

    empty = casprix_native_str_from_cstr("");
    CHECK(empty != NULL);
    CHECK(casprix_native_str_len(empty) == 0);
    CHECK(casprix_native_str_eq(empty, ""));
    CHECK(arc_strong_count(empty) == 1);
    casprix_native_arc_release(empty);
    CHECK(casprix_native_live_objects() == baseline);

    null_str = casprix_native_str_from_cstr(NULL);
    CHECK(null_str != NULL);
    CHECK(casprix_native_str_len(null_str) == 0);
    CHECK(casprix_native_str_eq(null_str, NULL));
    CHECK(casprix_native_str_eq(NULL, ""));
    casprix_native_arc_release(null_str);
    CHECK(casprix_native_live_objects() == baseline);

    a = casprix_native_str_from_cstr("hello ");
    b = casprix_native_str_from_cstr("casprix");
    ab = casprix_native_str_concat(a, b);
    CHECK(casprix_native_str_len(a) == 6);
    CHECK(casprix_native_str_len(b) == 7);
    CHECK(casprix_native_str_len(ab) == 13);
    CHECK(casprix_native_str_eq(ab, "hello casprix"));
    CHECK(!casprix_native_str_eq(a, b));
    CHECK(casprix_native_live_objects() == baseline + 3);

    /* Aliasing / retain / release balance */
    casprix_native_arc_retain(ab);
    CHECK(arc_strong_count(ab) == 2);
    casprix_native_arc_release(ab);
    CHECK(arc_strong_count(ab) == 1);
    CHECK(casprix_native_str_eq(ab, "hello casprix"));

    casprix_native_arc_release(a);
    casprix_native_arc_release(b);
    casprix_native_arc_release(ab);
    CHECK(casprix_native_live_objects() == baseline);

    /* Repeated allocation stability check */
    for (int i = 0; i < 1000; i++) {
        char* s1 = casprix_native_str_from_cstr("foo");
        char* s2 = casprix_native_str_from_cstr("bar");
        char* s3 = casprix_native_str_concat(s1, s2);
        CHECK(casprix_native_str_eq(s3, "foobar"));
        casprix_native_arc_release(s1);
        casprix_native_arc_release(s2);
        casprix_native_arc_release(s3);
    }
    CHECK(casprix_native_live_objects() == baseline);

    if (failures) {
        fprintf(stderr, "native string test: %d failure(s)\n", failures);
        return 1;
    }
    printf("native string test: ok\n");
    return 0;
}
