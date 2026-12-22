/* Unit tests for self-contained ARC-backed mutable strbuf runtime. */

#include "memory/arc.h"
#include "memory/native_strbuf.h"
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
    CasprixStrBuf* sb;
    CasprixStrBuf* other;
    char* snap1;
    char* snap2;
    int baseline_destroys;

    casprix_native_strbuf_reset_destroy_count();
    baseline_destroys = casprix_native_strbuf_destroy_count();

    /* Empty buffer */
    sb = casprix_native_strbuf_new();
    CHECK(sb != NULL);
    CHECK(casprix_native_strbuf_len(sb) == 0);
    CHECK(casprix_native_strbuf_cap(sb) == 0);
    CHECK(arc_strong_count(sb) == 1);
    snap1 = casprix_native_strbuf_to_string(sb);
    CHECK(casprix_native_str_eq(snap1, ""));
    arc_release(snap1);
    arc_release(sb);
    CHECK(casprix_native_strbuf_destroy_count() == baseline_destroys + 1);

    /* with_cap and growth past initial capacity */
    sb = casprix_native_strbuf_with_cap(4);
    CHECK(casprix_native_strbuf_len(sb) == 0);
    CHECK(casprix_native_strbuf_cap(sb) >= 4);
    casprix_native_strbuf_append(sb, "ab");
    CHECK(casprix_native_strbuf_len(sb) == 2);
    casprix_native_strbuf_append(sb, "cdefghijklmnopqrstuvwxyz");
    CHECK(casprix_native_strbuf_len(sb) == 26);
    CHECK(casprix_native_strbuf_cap(sb) >= 26);
    snap1 = casprix_native_strbuf_to_string(sb);
    CHECK(casprix_native_str_eq(snap1, "abcdefghijklmnopqrstuvwxyz"));

    /* Snapshot independence after mutation and clear */
    casprix_native_strbuf_append(sb, "!");
    snap2 = casprix_native_strbuf_to_string(sb);
    CHECK(casprix_native_str_eq(snap1, "abcdefghijklmnopqrstuvwxyz"));
    CHECK(casprix_native_str_eq(snap2, "abcdefghijklmnopqrstuvwxyz!"));
    casprix_native_strbuf_clear(sb);
    CHECK(casprix_native_strbuf_len(sb) == 0);
    CHECK(casprix_native_strbuf_cap(sb) >= 26);
    CHECK(casprix_native_str_eq(snap1, "abcdefghijklmnopqrstuvwxyz"));
    arc_release(snap1);
    arc_release(snap2);
    arc_release(sb);

    /* from_cstr, append_buf, and self-append (aliasing across realloc) */
    sb = casprix_native_strbuf_from_cstr("hi");
    other = casprix_native_strbuf_from_cstr("!!");
    casprix_native_strbuf_append_buf(sb, other);
    snap1 = casprix_native_strbuf_to_string(sb);
    CHECK(casprix_native_str_eq(snap1, "hi!!"));
    arc_release(snap1);

    /* Force growth during self-append */
    for (int i = 0; i < 6; i++) {
        casprix_native_strbuf_append_buf(sb, sb);
    }
    CHECK(casprix_native_strbuf_len(sb) == 4 * 64);
    CHECK(sb->data[0] == 'h' && sb->data[1] == 'i' && sb->data[255] == '!');

    /* Self-append via raw interior C pointer (aliases sb->data across realloc) */
    casprix_native_strbuf_append(sb, sb->data);
    CHECK(casprix_native_strbuf_len(sb) == 4 * 128);
    CHECK(sb->data[256] == 'h' && sb->data[511] == '!');

    /* Aliasing retain/release */
    arc_retain(sb);
    CHECK(arc_strong_count(sb) == 2);
    arc_release(sb);
    CHECK(arc_strong_count(sb) == 1);

    /* Null safety */
    casprix_native_strbuf_append(NULL, "x");
    casprix_native_strbuf_append(sb, NULL);
    casprix_native_strbuf_append_buf(NULL, other);
    casprix_native_strbuf_append_buf(sb, NULL);
    casprix_native_strbuf_clear(NULL);
    CHECK(casprix_native_strbuf_len(NULL) == 0);
    CHECK(casprix_native_strbuf_cap(NULL) == 0);
    snap1 = casprix_native_strbuf_to_string(NULL);
    CHECK(casprix_native_str_eq(snap1, ""));
    arc_release(snap1);

    arc_release(other);
    arc_release(sb);
    CHECK(casprix_native_strbuf_destroy_count() == baseline_destroys + 4);

    /* Repeated allocation stability check (100, 1000, 10000) */
    casprix_native_strbuf_reset_destroy_count();
    for (int i = 0; i < 10000; i++) {
        CasprixStrBuf* b = casprix_native_strbuf_with_cap(8);
        casprix_native_strbuf_append(b, "casprix-");
        casprix_native_strbuf_append(b, "strbuf-growth-check");
        char* s = casprix_native_strbuf_to_string(b);
        CHECK(casprix_native_str_eq(s, "casprix-strbuf-growth-check"));
        arc_release(s);
        arc_release(b);
    }
    CHECK(casprix_native_strbuf_destroy_count() == 10000);

    if (failures) {
        fprintf(stderr, "native strbuf test: %d failure(s)\n", failures);
        return 1;
    }
    printf("native strbuf test: ok\n");
    return 0;
}
