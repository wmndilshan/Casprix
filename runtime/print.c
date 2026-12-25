/* The `print` statement of compiled programs. Kept apart from runtime.c so that
 * the small managed runtime archive can provide it without the rest. */
#include "runtime.h"
#include "io/direct_io.h"
#include "io/fast_format.h"
#include <string.h>

void nuwan_print_int(int64_t val) {
    char buf[48];
    CpxFmtBuffer out;
    cpx_fmt_init(&out, buf, sizeof(buf));
    cpx_fmt_append_i64(&out, val);
    cpx_fmt_putc(&out, '\n');
    (void)cpx_io_write_all_fd(1, buf, out.len);
}

void nuwan_print_uint(uint64_t val) {
    char buf[48];
    CpxFmtBuffer out;
    cpx_fmt_init(&out, buf, sizeof(buf));
    cpx_fmt_append_u64(&out, val);
    cpx_fmt_putc(&out, '\n');
    (void)cpx_io_write_all_fd(1, buf, out.len);
}

void nuwan_print_float(double val) {
    char buf[64];
    CpxFmtBuffer out;
    cpx_fmt_init(&out, buf, sizeof(buf));
    cpx_fmt_append_f64_6(&out, val);
    cpx_fmt_putc(&out, '\n');
    (void)cpx_io_write_all_fd(1, buf, out.len);
}

void nuwan_print_bool(bool val) {
    static const char t[] = "true\n";
    static const char f[] = "false\n";
    const char* s = val ? t : f;
    size_t n = val ? (sizeof(t) - 1) : (sizeof(f) - 1);
    (void)cpx_io_write_all_fd(1, s, n);
}

void nuwan_print_str(const char* val) {
    if (val) (void)cpx_io_write_all_fd(1, val, strlen(val));
    (void)cpx_io_write_all_fd(1, "\n", 1);
}
