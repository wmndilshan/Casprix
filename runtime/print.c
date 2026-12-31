/* The `print` statement of compiled programs. Kept apart from runtime.c so that
 * the small managed runtime archive can provide it without the rest. */
#include "runtime.h"
#include "io/direct_io.h"
#include "io/fast_format.h"
#include <stdio.h>
#include <string.h>

/* Written at once, after whatever C functions the program called have left in
 * stdio's buffer, so that the output keeps the order of the program. Output
 * that is lost (a full disk, a closed pipe) is reported once: otherwise the
 * program would look as if it had printed nothing and succeeded. */
static void write_out(const char* text, size_t length) {
    static bool reported = false;
    int lost = fflush(stdout) != 0;
    if (cpx_io_write_all_fd(1, text, length) != 0) lost = 1;
    if (lost && !reported) {
        reported = true;
        fprintf(stderr, "casprix: output could not be written\n");
    }
}

void nuwan_print_int(int64_t val) {
    char buf[48];
    CpxFmtBuffer out;
    cpx_fmt_init(&out, buf, sizeof(buf));
    cpx_fmt_append_i64(&out, val);
    cpx_fmt_putc(&out, '\n');
    write_out(buf, out.len);
}

void nuwan_print_uint(uint64_t val) {
    char buf[48];
    CpxFmtBuffer out;
    cpx_fmt_init(&out, buf, sizeof(buf));
    cpx_fmt_append_u64(&out, val);
    cpx_fmt_putc(&out, '\n');
    write_out(buf, out.len);
}

void nuwan_print_float(double val) {
    char buf[CPX_FMT_F64_MAX + 1];
    CpxFmtBuffer out;
    cpx_fmt_init(&out, buf, sizeof(buf));
    cpx_fmt_append_f64_6(&out, val);
    cpx_fmt_putc(&out, '\n');
    write_out(buf, out.len);
}

void nuwan_print_bool(bool val) {
    static const char t[] = "true\n";
    static const char f[] = "false\n";
    const char* s = val ? t : f;
    size_t n = val ? (sizeof(t) - 1) : (sizeof(f) - 1);
    write_out(s, n);
}

void nuwan_print_str(const char* val) {
    if (val) write_out(val, strlen(val));
    write_out("\n", 1);
}

void casprix_native_unhandled_exception(const char* class_name) {
    fflush(stdout);
    fprintf(stderr, "Unhandled exception: %s\n", class_name ? class_name : "?");
    fflush(stderr);
}
