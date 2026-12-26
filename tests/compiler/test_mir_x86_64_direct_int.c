/* Direct MIR x86-64 integer lowering.
 * Value checks link a test-only wrapper that prints the full 64-bit
 * return pattern. That is separate from standalone main executables,
 * which are used for bool exit codes and arithmetic-failure diagnostics.
 * Expected bits are calculated here, then checked against the language
 * boundary literals below. They do not come from another Casprix backend.
 */

#include "compiler/ir/mir.h"
#include "compiler/ir/mir_backend_caps.h"
#include "compiler/ir/mir_opt.h"
#include "compiler/ir/mir_x86_64_direct.h"
#include "mir_direct_cfg_paths.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define make_dir(path) _mkdir(path)
#define NASM_FORMAT "win64"
#define EXE_SUFFIX ".exe"
#else
#include <sys/stat.h>
#include <sys/wait.h>
#define make_dir(path) mkdir((path), 0755)
#define NASM_FORMAT "elf64"
#define EXE_SUFFIX ""
#endif

#ifndef NASM_EXE
#define NASM_EXE "nasm"
#endif
#ifndef CC_EXE
#define CC_EXE "gcc"
#endif
#ifndef CFG_OUT_DIR
#define CFG_OUT_DIR "mir_direct_cfg"
#endif

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } else { \
        passes++; \
    } \
} while (0)

static int passes;
static int failures;
static int value_cells;
static int fail_cells;
static char* read_text(const char* path);

#ifdef _WIN32
static int win_run(const char* exe, char* cmdline) {
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    SECURITY_ATTRIBUTES sa;
    HANDLE ho, he;
    DWORD code = 1;
    DWORD wait;
    char out_path[MAX_PATH];
    char err_path[MAX_PATH];
    char* err_text;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    snprintf(out_path, sizeof(out_path), "%s/win_run_%lu.out", CFG_OUT_DIR, (unsigned long)GetCurrentProcessId());
    snprintf(err_path, sizeof(err_path), "%s/win_run_%lu.err", CFG_OUT_DIR, (unsigned long)GetCurrentProcessId());
    ho = CreateFileA(out_path, GENERIC_WRITE, FILE_SHARE_READ, &sa,
                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    he = CreateFileA(err_path, GENERIC_WRITE, FILE_SHARE_READ, &sa,
                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (ho != INVALID_HANDLE_VALUE && he != INVALID_HANDLE_VALUE) {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = ho;
        si.hStdError = he;
    }
    if (!CreateProcessA(exe, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        DWORD create_error = GetLastError();
        if (ho != INVALID_HANDLE_VALUE) CloseHandle(ho);
        if (he != INVALID_HANDLE_VALUE) CloseHandle(he);
        fprintf(stderr, "win_run CreateProcess failed exe=%s error=%lu cmd=%s\n",
                exe, (unsigned long)create_error, cmdline);
        return -1;
    }
    wait = WaitForSingleObject(pi.hProcess, 30000);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 258);
        WaitForSingleObject(pi.hProcess, 5000);
        fprintf(stderr, "win_run timeout exe=%s cmd=%s\n", exe, cmdline);
    }
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (ho != INVALID_HANDLE_VALUE) CloseHandle(ho);
    if (he != INVALID_HANDLE_VALUE) CloseHandle(he);
    if (code != 0) {
        err_text = read_text(err_path);
        fprintf(stderr, "win_run failed exe=%s rc=%lu wait=%lu cmd=%s stderr=%s\n",
                exe, (unsigned long)code, (unsigned long)wait, cmdline,
                err_text ? err_text : "");
        free(err_text);
    }
    return (int)code;
}

static int run_captured(const char* exe, const char* out_path, const char* err_path) {
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    HANDLE ho, he;
    char cmd[1200];
    DWORD code = 1;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    ho = CreateFileA(out_path, GENERIC_WRITE, FILE_SHARE_READ, &sa,
                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    he = CreateFileA(err_path, GENERIC_WRITE, FILE_SHARE_READ, &sa,
                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (ho == INVALID_HANDLE_VALUE || he == INVALID_HANDLE_VALUE) {
        if (ho != INVALID_HANDLE_VALUE) CloseHandle(ho);
        if (he != INVALID_HANDLE_VALUE) CloseHandle(he);
        return -1;
    }
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = ho;
    si.hStdError = he;
    snprintf(cmd, sizeof(cmd), "\"%s\"", exe);
    if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(ho);
        CloseHandle(he);
        return -1;
    }
    WaitForSingleObject(pi.hProcess, 30000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(ho);
    CloseHandle(he);
    return (int)code;
}
#else
static int command_status(const char* cmd) {
    int rc = system(cmd);
    if (rc < 0) return -1;
    if (WIFSIGNALED(rc)) return 128 + WTERMSIG(rc);
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}
static int run_captured(const char* exe, const char* out_path, const char* err_path) {
    char cmd[1600];
    snprintf(cmd, sizeof(cmd), "\"%s\" > \"%s\" 2> \"%s\"", exe, out_path, err_path);
    return command_status(cmd);
}
#endif

static char* read_text(const char* path) {
    FILE* file = fopen(path, "rb");
    long n;
    char* text;
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return NULL; }
    n = ftell(file);
    if (n < 0) { fclose(file); return NULL; }
    if (fseek(file, 0, SEEK_SET) != 0) { fclose(file); return NULL; }
    text = (char*)malloc((size_t)n + 1u);
    if (!text) { fclose(file); return NULL; }
    if (n > 0 && fread(text, 1, (size_t)n, file) != (size_t)n) {
        free(text);
        fclose(file);
        return NULL;
    }
    text[n] = '\0';
    fclose(file);
    return text;
}

static int assemble(const char* asm_path, const char* obj_path) {
    char cmd[1600];
    snprintf(cmd, sizeof(cmd), "\"%s\" -f %s \"%s\" -o \"%s\"",
             NASM_EXE, NASM_FORMAT, asm_path, obj_path);
#ifdef _WIN32
    return win_run(NASM_EXE, cmd);
#else
    return command_status(cmd);
#endif
}

static int link_objs(const char* obj, const char* extra, const char* exe_path) {
    char cmd[2000];
    /* Match the driver: non-relocatable objects that call the arithmetic
     * failure helper are linked with -no-pie. Default GCC PIE rejects the
     * PC-relative extern calls in that helper. */
    snprintf(cmd, sizeof(cmd), "\"%s\" -no-pie %s\"%s\" -o \"%s\"",
             CC_EXE, extra ? extra : "", obj, exe_path);
#ifdef _WIN32
    return win_run(CC_EXE, cmd);
#else
    return command_status(cmd);
#endif
}

static uint64_t canon(uint64_t bits, unsigned width, int is_signed) {
    uint64_t mask = width == 64 ? UINT64_MAX : ((UINT64_C(1) << width) - 1u);
    bits &= mask;
    if (is_signed && (bits & (UINT64_C(1) << (width - 1)))) {
        if (width < 64) bits |= ~mask;
    }
    return bits;
}

static MirType* type_kind(MirModule* module, int kind) {
    switch (kind & 7) {
        case 0: return mir_type_i8(module);
        case 1: return mir_type_i16(module);
        case 2: return mir_type_i32(module);
        case 3: return mir_type_i64(module);
        case 4: return mir_type_u8(module);
        case 5: return mir_type_u16(module);
        case 6: return mir_type_u32(module);
        default: return mir_type_u64(module);
    }
}

static unsigned kind_width(int kind) {
    static const unsigned w[4] = {8u, 16u, 32u, 64u};
    return w[kind & 3];
}

static int kind_signed(int kind) { return (kind & 7) < 4; }

static void optimize(MirModule* module) {
    MirOptStats stats;
    memset(&stats, 0, sizeof(stats));
    mir_optimize_function(module->func_list, MIR_OPT_STANDARD, &stats);
}

static int rewrite_entry(const char* src, const char* dst) {
    char* text = read_text(src);
    char* global_at;
    char* label_at;
    FILE* out;
    if (!text) return 0;
    global_at = strstr(text, "global main");
    label_at = strstr(text, "\nmain:");
    if (!global_at || !label_at) { free(text); return 0; }
    out = fopen(dst, "wb");
    if (!out) { free(text); return 0; }
    fwrite(text, 1, (size_t)(global_at - text), out);
    fputs("global casprix_result", out);
    fwrite(global_at + 11, 1, (size_t)(label_at - (global_at + 11)), out);
    fputs("\ncasprix_result:", out);
    fputs(label_at + 6, out);
    fclose(out);
    free(text);
    return 1;
}

static int ensure_driver(void) {
    char path[512];
    FILE* file;
    snprintf(path, sizeof(path), "%s/int_observe.c", CFG_OUT_DIR);
    file = fopen(path, "wb");
    if (!file) return 0;
    fputs("#include <stdio.h>\n#include <stdint.h>\n"
          "extern uint64_t casprix_result(void);\n"
          "int main(void) {\n"
          "    unsigned long long v = (unsigned long long)casprix_result();\n"
          "    printf(\"%016llx\\n\", v);\n"
          "    return 0;\n}\n", file);
    fclose(file);
    return 1;
}

static int observe(const char* name, uint64_t* out_bits) {
    char asm_path[512], wrap_path[512], obj_path[512], exe_path[512];
    char driver[512], extra[700], out_path[512], err_path[512];
    char* text;
    int rc;
    snprintf(asm_path, sizeof(asm_path), "%s/%s.asm", CFG_OUT_DIR, name);
    snprintf(wrap_path, sizeof(wrap_path), "%s/%s_obs.asm", CFG_OUT_DIR, name);
    snprintf(obj_path, sizeof(obj_path), "%s/%s_obs.o", CFG_OUT_DIR, name);
    snprintf(exe_path, sizeof(exe_path), "%s/%s_obs%s", CFG_OUT_DIR, name, EXE_SUFFIX);
    snprintf(driver, sizeof(driver), "%s/int_observe.c", CFG_OUT_DIR);
    snprintf(out_path, sizeof(out_path), "%s/%s_obs.out", CFG_OUT_DIR, name);
    snprintf(err_path, sizeof(err_path), "%s/%s_obs.err", CFG_OUT_DIR, name);
    if (!rewrite_entry(asm_path, wrap_path)) return -1;
    rc = assemble(wrap_path, obj_path);
    if (rc != 0) return -2;
    snprintf(extra, sizeof(extra), "\"%s\" ", driver);
    rc = link_objs(obj_path, extra, exe_path);
    if (rc != 0) return -3;
    rc = run_captured(exe_path, out_path, err_path);
    if (rc != 0) return -4;
    text = read_text(out_path);
    if (!text) return -5;
    *out_bits = strtoull(text, NULL, 16);
    free(text);
    return 0;
}

static void check_module(const char* name, MirModule* module, uint64_t expect,
                         const char* needle, int opt) {
    char asm_path[512], c_path[512];
    char* asm_text;
    FILE* diag = tmpfile();
    uint64_t got = 0;
    int seen;
    if (opt) optimize(module);
    snprintf(asm_path, sizeof(asm_path), "%s/%s.asm", CFG_OUT_DIR, name);
    snprintf(c_path, sizeof(c_path), "%s/%s.c", CFG_OUT_DIR, name);
    remove(c_path);
    CHECK(mir_verify_module(module, diag) == 0);
    CHECK(mir_x86_64_direct_emit(module, asm_path, diag));
    asm_text = read_text(asm_path);
    CHECK(asm_text != NULL);
    if (needle) CHECK(asm_text && strstr(asm_text, needle) != NULL);
    CHECK(strstr(asm_text ? asm_text : "", "bits 64") != NULL);
    seen = 0;
    if (asm_text) {
        const char* p = asm_text;
        while ((p = strstr(p, "sub rsp")) != NULL) { seen++; p += 7; }
    }
    CHECK(seen <= 2);
    CHECK(asm_text && strstr(asm_text, "[rbp - 0]") == NULL);
    free(asm_text);
    {
        FILE* probe = fopen(c_path, "rb");
        CHECK(probe == NULL);
        if (probe) fclose(probe);
    }
    {
        int orc = observe(name, &got);
        if (orc != 0 || got != expect) {
            fprintf(stderr, "FAIL %s opt=%d observe=%d got 0x%016llx expected 0x%016llx\n",
                    name, opt, orc, (unsigned long long)got, (unsigned long long)expect);
            failures++;
        } else {
            passes++;
            value_cells++;
        }
    }
    if (diag) fclose(diag);
    mir_module_destroy(module);
}

static MirModule* binary_main(int kind, int64_t a, int64_t b, int op) {
    MirModule* module = mir_module_create("binop");
    MirType* ty = type_kind(module, kind);
    MirFunction* func = mir_module_add_function(module, "main", ty, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBuilder builder;
    MirValueId lhs, rhs, result = 0;
    mir_builder_init(&builder, module, func);
    mir_builder_set_block(&builder, entry);
    lhs = mir_build_const_int(&builder, a, ty);
    rhs = mir_build_const_int(&builder, b, ty);
    switch (op) {
        case 0: result = mir_build_add(&builder, lhs, rhs); break;
        case 1: result = mir_build_sub(&builder, lhs, rhs); break;
        case 2: result = mir_build_mul(&builder, lhs, rhs); break;
        case 3: result = mir_build_div(&builder, lhs, rhs); break;
        case 4: result = mir_build_mod(&builder, lhs, rhs); break;
        case 5: result = mir_build_and(&builder, lhs, rhs); break;
        case 6: result = mir_build_or(&builder, lhs, rhs); break;
        case 7: result = mir_build_xor(&builder, lhs, rhs); break;
        case 8: result = mir_build_shl(&builder, lhs, rhs); break;
        case 9: result = mir_build_shr(&builder, lhs, rhs); break;
        default: result = mir_build_ushr(&builder, lhs, rhs); break;
    }
    mir_build_ret(&builder, result);
    return module;
}

static MirModule* unary_main(int kind, int64_t a, int is_not) {
    MirModule* module = mir_module_create("unary");
    MirType* ty = type_kind(module, kind);
    MirFunction* func = mir_module_add_function(module, "main", ty, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBuilder b;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    mir_build_ret(&b, is_not ? mir_build_not(&b, mir_build_const_int(&b, a, ty))
                             : mir_build_neg(&b, mir_build_const_int(&b, a, ty)));
    return module;
}

static void check_bin(const char* name, int kind, int64_t a, int64_t b, int op,
                      uint64_t expect, const char* needle) {
    char o2[128];
    check_module(name, binary_main(kind, a, b, op), expect, needle, 0);
    snprintf(o2, sizeof(o2), "%s_o2", name);
    check_module(o2, binary_main(kind, a, b, op), expect, NULL, 1);
}

static void check_fail_module(const char* name, MirModule* module, const char* message,
                              const char* needle, int opt) {
    char asm_path[512], obj_path[512], exe_path[512], out_path[512], err_path[512];
    char* asm_text;
    char* out_text;
    char* err_text;
    FILE* diag = tmpfile();
    int rc;
    if (opt) optimize(module);
    snprintf(asm_path, sizeof(asm_path), "%s/%s.asm", CFG_OUT_DIR, name);
    snprintf(obj_path, sizeof(obj_path), "%s/%s.o", CFG_OUT_DIR, name);
    snprintf(exe_path, sizeof(exe_path), "%s/%s%s", CFG_OUT_DIR, name, EXE_SUFFIX);
    snprintf(out_path, sizeof(out_path), "%s/%s.out", CFG_OUT_DIR, name);
    snprintf(err_path, sizeof(err_path), "%s/%s.err", CFG_OUT_DIR, name);
    CHECK(mir_verify_module(module, diag) == 0);
    CHECK(mir_x86_64_direct_emit(module, asm_path, diag));
    asm_text = read_text(asm_path);
    CHECK(asm_text && strstr(asm_text, needle));
    CHECK(asm_text && strstr(asm_text, "call __casprix_arithmetic_failure"));
    CHECK(asm_text && strstr(asm_text, "ud2"));
    CHECK(assemble(asm_path, obj_path) == 0);
    CHECK(link_objs(obj_path, NULL, exe_path) == 0);
    rc = run_captured(exe_path, out_path, err_path);
    out_text = read_text(out_path);
    err_text = read_text(err_path);
    if (rc == 0 || !((out_text && strstr(out_text, message)) ||
                     (err_text && strstr(err_text, message)))) {
        fprintf(stderr, "FAIL %s rc=%d missing '%s'\nstdout:%s\nstderr:%s\n",
                name, rc, message, out_text ? out_text : "", err_text ? err_text : "");
        failures++;
    } else {
        passes++;
        fail_cells++;
    }
    free(asm_text);
    free(out_text);
    free(err_text);
    if (diag) fclose(diag);
    mir_module_destroy(module);
}

static void check_fail(const char* name, int kind, int64_t a, int64_t b, int op,
                       const char* message, const char* needle) {
    char o2[128];
    check_fail_module(name, binary_main(kind, a, b, op), message, needle, 0);
    snprintf(o2, sizeof(o2), "%s_o2", name);
    check_fail_module(o2, binary_main(kind, a, b, op), message, needle, 1);
}

static MirModule* cmp_main(int kind, int64_t a, int64_t b, int which) {
    MirModule* module = mir_module_create("cmp");
    MirType* ty = type_kind(module, kind);
    MirFunction* func = mir_module_add_function(module, "main", mir_type_bool(module), NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBuilder builder;
    MirValueId lhs, rhs, result = 0;
    mir_builder_init(&builder, module, func);
    mir_builder_set_block(&builder, entry);
    lhs = mir_build_const_int(&builder, a, ty);
    rhs = mir_build_const_int(&builder, b, ty);
    switch (which) {
        case 0: result = mir_build_cmp_eq(&builder, lhs, rhs); break;
        case 1: result = mir_build_cmp_ne(&builder, lhs, rhs); break;
        case 2: result = mir_build_cmp_lt(&builder, lhs, rhs); break;
        case 3: result = mir_build_cmp_le(&builder, lhs, rhs); break;
        case 4: result = mir_build_cmp_gt(&builder, lhs, rhs); break;
        default: result = mir_build_cmp_ge(&builder, lhs, rhs); break;
    }
    mir_build_ret(&builder, result);
    return module;
}

static MirModule* conv_main(int src_kind, int64_t a, int dst_kind, int op) {
    MirModule* module = mir_module_create("conv");
    MirType* src = type_kind(module, src_kind);
    MirType* dst = type_kind(module, dst_kind);
    MirFunction* func = mir_module_add_function(module, "main", dst, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBuilder b;
    MirValueId value, result;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    value = mir_build_const_int(&b, a, src);
    if (op == 0) result = mir_build_zext(&b, value, dst);
    else if (op == 1) result = mir_build_sext(&b, value, dst);
    else result = mir_build_trunc(&b, value, dst);
    mir_build_ret(&b, result);
    return module;
}

static MirModule* narrow_loop(void) {
    MirModule* module = mir_module_create("uloop");
    MirType* u8 = mir_type_u8(module);
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", u8, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* header = mir_function_add_block(func, "header");
    MirBlock* body = mir_function_add_block(func, "body");
    MirBlock* exit_bb = mir_function_add_block(func, "exit");
    MirBuilder b;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    MirValueId seed = mir_build_const_int(&b, 250, u8);
    MirValueId zero = mir_build_const_int(&b, 0, i64);
    mir_build_br(&b, header);
    mir_builder_set_block(&b, header);
    MirValueId acc = mir_build_phi(&b, u8);
    MirValueId i = mir_build_phi(&b, i64);
    MirValueId limit = mir_build_const_int(&b, 3, i64);
    MirValueId cond = mir_build_cmp_lt(&b, i, limit);
    mir_build_condbr(&b, cond, body, exit_bb);
    mir_builder_set_block(&b, body);
    MirValueId next = mir_build_add(&b, acc, mir_build_const_int(&b, 100, u8));
    MirValueId next_i = mir_build_add(&b, i, mir_build_const_int(&b, 1, i64));
    mir_build_br(&b, header);
    mir_builder_set_block(&b, exit_bb);
    mir_build_ret(&b, acc);
    mir_phi_add_edge(header->first, entry, seed);
    mir_phi_add_edge(header->first->next, entry, zero);
    mir_phi_add_edge(header->first, body, next);
    mir_phi_add_edge(header->first->next, body, next_i);
    return module;
}

static MirModule* narrow_swap(void) {
    MirModule* module = mir_module_create("iswap");
    MirType* i8 = mir_type_i8(module);
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i8, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* header = mir_function_add_block(func, "header");
    MirBlock* body = mir_function_add_block(func, "body");
    MirBlock* exit_bb = mir_function_add_block(func, "exit");
    MirBuilder b;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    MirValueId sx = mir_build_const_int(&b, -1, i8);
    MirValueId sy = mir_build_const_int(&b, 2, i8);
    MirValueId zero = mir_build_const_int(&b, 0, i64);
    mir_build_br(&b, header);
    mir_builder_set_block(&b, header);
    MirValueId x = mir_build_phi(&b, i8);
    MirValueId y = mir_build_phi(&b, i8);
    MirValueId i = mir_build_phi(&b, i64);
    MirValueId cond = mir_build_cmp_lt(&b, i, mir_build_const_int(&b, 1, i64));
    mir_build_condbr(&b, cond, body, exit_bb);
    mir_builder_set_block(&b, body);
    MirValueId next_i = mir_build_add(&b, i, mir_build_const_int(&b, 1, i64));
    mir_build_br(&b, header);
    mir_builder_set_block(&b, exit_bb);
    mir_build_ret(&b, x);
    mir_phi_add_edge(header->first, entry, sx);
    mir_phi_add_edge(header->first->next, entry, sy);
    mir_phi_add_edge(header->first->next->next, entry, zero);
    mir_phi_add_edge(header->first, body, y);
    mir_phi_add_edge(header->first->next, body, x);
    mir_phi_add_edge(header->first->next->next, body, next_i);
    return module;
}

static MirModule* taken_div(int take) {
    MirModule* module = mir_module_create("taken");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* bad = mir_function_add_block(func, "bad");
    MirBlock* good = mir_function_add_block(func, "good");
    MirBuilder b;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    mir_build_condbr(&b, mir_build_const_bool(&b, take ? true : false), bad, good);
    mir_builder_set_block(&b, bad);
    mir_build_ret(&b, mir_build_div(&b,
        mir_build_const_int(&b, 1, i64), mir_build_const_int(&b, 0, i64)));
    mir_builder_set_block(&b, good);
    mir_build_ret(&b, mir_build_const_int(&b, 7, i64));
    return module;
}

static MirModule* unused_div(void) {
    MirModule* module = mir_module_create("unused");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBuilder b;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    (void)mir_build_div(&b, mir_build_const_int(&b, 1, i64), mir_build_const_int(&b, 0, i64));
    mir_build_ret(&b, mir_build_const_int(&b, 5, i64));
    return module;
}

static MirModule* zero_times_div(void) {
    MirModule* module = mir_module_create("zt");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBuilder b;
    MirValueId q;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    q = mir_build_div(&b, mir_build_const_int(&b, 1, i64), mir_build_const_int(&b, 0, i64));
    mir_build_ret(&b, mir_build_mul(&b, q, mir_build_const_int(&b, 0, i64)));
    return module;
}

static void expect_reject(const char* name, MirModule* module, const char* needle) {
    char path[512];
    char sentinel[] = "sentinel-must-remain";
    FILE* existing;
    FILE* diag = tmpfile();
    char* text;
    char* after;
    snprintf(path, sizeof(path), "%s/%s.asm", CFG_OUT_DIR, name);
    existing = fopen(path, "wb");
    CHECK(existing != NULL);
    if (existing) { fputs(sentinel, existing); fclose(existing); }
    CHECK(!mir_x86_64_direct_emit(module, path, diag));
    text = read_text(path);
    after = NULL;
    if (diag) {
        long n;
        rewind(diag);
        fseek(diag, 0, SEEK_END);
        n = ftell(diag);
        rewind(diag);
        if (n > 0) {
            after = (char*)malloc((size_t)n + 1u);
            if (after) {
                size_t got = fread(after, 1, (size_t)n, diag);
                after[got] = '\0';
            }
        }
    }
    CHECK(text && strcmp(text, sentinel) == 0);
    CHECK(after && strstr(after, needle));
    free(text);
    free(after);
    if (diag) fclose(diag);
    mir_module_destroy(module);
}

static void test_rejections(void) {
    MirModule* module;
    MirFunction* func;
    MirBlock* entry;
    MirBuilder b;
    MirType* i64;
    MirType* f64;

    module = mir_module_create("call");
    i64 = mir_type_i64(module);
    func = mir_module_add_function(module, "main", i64, NULL, 0);
    entry = mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    mir_build_ret(&b, mir_build_call(&b, "nope", NULL, 0, i64));
    expect_reject("rej_call", module, "call");

    module = mir_module_create("load");
    i64 = mir_type_i64(module);
    func = mir_module_add_function(module, "main", i64, NULL, 0);
    entry = mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    mir_build_ret(&b, mir_build_load(&b, mir_build_const_int(&b, 0, i64), i64));
    expect_reject("rej_load", module, "load");

    module = mir_module_create("float");
    f64 = mir_type_f64(module);
    i64 = mir_type_i64(module);
    func = mir_module_add_function(module, "main", i64, NULL, 0);
    entry = mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    mir_build_ret(&b, mir_build_const_float(&b, 1.0, f64));
    expect_reject("rej_float", module, "const.float");

    module = mir_module_create("cast");
    i64 = mir_type_i64(module);
    func = mir_module_add_function(module, "main", mir_type_i32(module), NULL, 0);
    entry = mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    mir_build_ret(&b, mir_build_cast(&b, mir_build_const_int(&b, 1, i64), mir_type_i32(module)));
    expect_reject("rej_cast", module, "cast");

    module = mir_module_create("undef");
    i64 = mir_type_i64(module);
    func = mir_module_add_function(module, "main", i64, NULL, 0);
    entry = mir_function_add_block(func, "entry");
    {
        MirInst* undef = (MirInst*)mir_arena_alloc(module->arena, sizeof(MirInst));
        memset(undef, 0, sizeof(*undef));
        undef->opcode = MIR_UNDEF;
        undef->type = i64;
        undef->result = mir_function_new_value(func, i64);
        mir_block_append(entry, undef);
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        mir_build_ret(&b, undef->result);
    }
    expect_reject("rej_undef", module, "undef");
}

static void prepend_u8_array(MirModule* module, MirFunction* func, int n) {
    MirType* arr;
    MirType* ptr;
    MirInst* inst;
    MirBlock* entry;
    if (!module || !func || n < 1 || !func->entry_block) return;
    entry = func->entry_block;
    arr = mir_type_array(module, mir_type_u8(module), n);
    ptr = mir_type_ptr(module, arr);
    inst = (MirInst*)mir_arena_alloc(module->arena, sizeof(MirInst));
    memset(inst, 0, sizeof(*inst));
    inst->opcode = MIR_ALLOCA;
    inst->type = ptr;
    inst->result = mir_function_new_value(func, ptr);
    inst->as.alloca.alloc_type = arr;
    inst->as.alloca.count = 1;
    inst->next = entry->first;
    if (entry->first) entry->first->prev = inst;
    entry->first = inst;
    if (!entry->last) entry->last = inst;
    entry->inst_count++;
}

static MirModule* div_frame_case(void) {
    return binary_main(3, 20, 4, 3);
}

static int frame_fits_bytes(int n) {
    MirModule* module = div_frame_case();
    MirFunction* func = module->func_list;
    size_t raw = 0;
    size_t frame = 0;
    int ok;
    if (n > 0) prepend_u8_array(module, func, n);
    ok = mir_x86_64_direct_local_end(func, &raw) &&
         mir_x86_64_direct_compute_frame_with_outgoing(
             raw, mir_x86_64_direct_outgoing_bytes(func), &frame);
    mir_module_destroy(module);
    return ok;
}

static void test_frame_reserve(void) {
    int lo = 1;
    int hi = 2 * (int)MIR_X86_64_DIRECT_FRAME_LIMIT;
    int fit = 0;
    MirModule* module;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (frame_fits_bytes(mid)) {
            fit = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    CHECK(fit > 60000);
    module = div_frame_case();
    prepend_u8_array(module, module->func_list, fit);
    check_module("frame_div_ok", module, canon(5, 64, 1), "idiv", 0);

    module = div_frame_case();
    prepend_u8_array(module, module->func_list, fit + 1);
    expect_reject("frame_div_over", module, "guard-page");
}

static void test_lifecycle(void) {
    int i;
    char path[512];
    snprintf(path, sizeof(path), "%s/life_ok.asm", CFG_OUT_DIR);
    for (i = 0; i < 100; i++) {
        MirModule* module = binary_main(0, 127, 1, 0);
        FILE* diag = tmpfile();
        CHECK(mir_x86_64_direct_emit(module, path, diag));
        mir_module_destroy(module);
        if (diag) fclose(diag);
    }
    snprintf(path, sizeof(path), "%s/life_bad.asm", CFG_OUT_DIR);
    for (i = 0; i < 100; i++) {
        MirModule* module = mir_module_create("life");
        MirType* i64 = mir_type_i64(module);
        MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
        MirBlock* entry = mir_function_add_block(func, "entry");
        MirBuilder b;
        FILE* diag = tmpfile();
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        mir_build_ret(&b, mir_build_call(&b, "nope", NULL, 0, i64));
        CHECK(!mir_x86_64_direct_emit(module, path, diag));
        mir_module_destroy(module);
        if (diag) fclose(diag);
    }
}

int main(void) {
    static const int64_t add_a[8] = {127, 32767, 2147483647LL, 9223372036854775807LL,
                                     255, 65535, -1, -1};
    static const uint64_t add_expect_lit[8] = {
        0xffffffffffffff80ull, 0xffffffffffff8000ull, 0xffffffff80000000ull, 0x8000000000000000ull,
        0, 0, 0, 0
    };
    const char* add_name[8] = {"i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64"};
    int kind;
    make_dir(CFG_OUT_DIR);
    CHECK(ensure_driver());

    CHECK(canon((uint64_t)127 + 1, 8, 1) == add_expect_lit[0]);
    CHECK(canon((uint64_t)32767 + 1, 16, 1) == add_expect_lit[1]);
    CHECK(canon(2147483647ull + 1ull, 32, 1) == add_expect_lit[2]);
    CHECK(canon(9223372036854775807ull + 1ull, 64, 1) == add_expect_lit[3]);
    CHECK(canon(255ull + 1ull, 8, 0) == 0);
    CHECK(canon(65535ull + 1ull, 16, 0) == 0);
    CHECK(canon(4294967295ull + 1ull, 32, 0) == 0);
    CHECK(canon(UINT64_MAX + 1ull, 64, 0) == 0);

    for (kind = 0; kind < 8; kind++) {
        char name[64];
        unsigned width = kind_width(kind);
        int sgn = kind_signed(kind);
        uint64_t sum = canon((uint64_t)add_a[kind] + 1ull, width, sgn);
        snprintf(name, sizeof(name), "add_%s", add_name[kind]);
        CHECK(sum == add_expect_lit[kind]);
        check_bin(name, kind, add_a[kind], 1, 0, sum, "\n    add rax");
    }

    check_bin("sub_i8", 0, -128, 1, 1, canon((uint64_t)-128 - 1ull, 8, 1), "\n    sub rax");
    check_bin("sub_u8", 4, 0, 1, 1, 255, "\n    sub rax");
    check_bin("sub_i16", 1, -32768, 1, 1, canon((uint64_t)-32768 - 1ull, 16, 1), "\n    sub rax");
    check_bin("sub_u16", 5, 0, 1, 1, 65535, "\n    sub rax");
    check_bin("sub_i32", 2, (int64_t)(-2147483647LL - 1), 1, 1,
              canon((uint64_t)(int64_t)(-2147483647LL - 1) - 1ull, 32, 1), "\n    sub rax");
    check_bin("sub_i64", 3, (int64_t)(-9223372036854775807LL - 1), 1, 1,
              canon((uint64_t)(int64_t)(-9223372036854775807LL - 1) - 1ull, 64, 1), "\n    sub rax");
    check_bin("mul_i8", 0, 127, 2, 2, canon(127ull * 2ull, 8, 1), "imul");
    check_bin("mul_u8", 4, 200, 2, 2, 144, "imul");
    check_bin("mul_i16", 1, 300, 300, 2, canon(300ull * 300ull, 16, 1), "imul");
    check_bin("mul_u64", 7, -1, 2, 2, canon(UINT64_MAX * 2ull, 64, 0), "imul");
    check_module("neg_i8", unary_main(0, -128, 0), canon(0ull - (uint64_t)-128, 8, 1), "\n    neg rax", 0);
    check_module("neg_i8_o2", unary_main(0, -128, 0), canon(0ull - (uint64_t)-128, 8, 1), NULL, 1);
    check_module("not_u16", unary_main(5, 0, 1), 65535, "\n    not rax", 0);
    check_module("not_u16_o2", unary_main(5, 0, 1), 65535, NULL, 1);
    check_bin("and_i8", 0, -1, 15, 5, 15, "\n    and rax");
    check_bin("or_u8", 4, 0xF0, 0x0F, 6, 0xFF, "\n    or rax");
    check_bin("xor_i32", 2, -1, 0x0F, 7, canon(UINT64_MAX ^ 0x0Full, 32, 1), "xor");

    check_module("cmp_i8_lt", cmp_main(0, -1, 1, 2), 1, "setl", 0);
    check_module("cmp_i8_lt_o2", cmp_main(0, -1, 1, 2), 1, NULL, 1);
    check_module("cmp_u8_gt", cmp_main(4, 255, 1, 4), 1, "seta", 0);
    check_module("cmp_u8_gt_o2", cmp_main(4, 255, 1, 4), 1, NULL, 1);
    check_module("cmp_u8_lt_high", cmp_main(4, 255, 1, 2), 0, "setb", 0);
    check_module("cmp_u8_lt_high_o2", cmp_main(4, 255, 1, 2), 0, NULL, 1);
    check_module("cmp_i16_le", cmp_main(1, -2, -2, 3), 1, "setle", 0);
    check_module("cmp_i16_le_o2", cmp_main(1, -2, -2, 3), 1, NULL, 1);
    check_module("cmp_u32_ge", cmp_main(6, -1, 1, 5), 1, "setae", 0);
    check_module("cmp_u32_ge_o2", cmp_main(6, -1, 1, 5), 1, NULL, 1);
    check_module("cmp_u64_gt", cmp_main(7, -1, 1, 4), 1, "seta", 0);
    check_module("cmp_u64_gt_o2", cmp_main(7, -1, 1, 4), 1, NULL, 1);
    check_module("cmp_eq", cmp_main(0, 3, 3, 0), 1, "sete", 0);
    check_module("cmp_eq_o2", cmp_main(0, 3, 3, 0), 1, NULL, 1);
    check_module("cmp_ne", cmp_main(3, 1, 2, 1), 1, "setne", 0);
    check_module("cmp_ne_o2", cmp_main(3, 1, 2, 1), 1, NULL, 1);

    check_bin("div_i8", 0, -85, 7, 3, canon((uint64_t)(int64_t)(-85 / 7), 8, 1), "idiv");
    check_bin("mod_i8", 0, -85, 7, 4, canon((uint64_t)(int64_t)(-85 % 7), 8, 1), "idiv");
    check_bin("rem_neg", 3, -17, 5, 4, canon((uint64_t)(int64_t)(-17 % 5), 64, 1), "idiv");
    check_bin("rem_negdiv", 3, 17, -5, 4, canon((uint64_t)(int64_t)(17 % -5), 64, 1), "idiv");
    check_bin("rem_both", 3, -17, -5, 4, canon((uint64_t)(int64_t)(-17 % -5), 64, 1), "idiv");
    check_bin("div_u16", 5, 65535, 10, 3, 6553, "\n    div r11\n");
    check_bin("mod_u16", 5, 65535, 10, 4, 5, "\n    div r11\n");
    check_bin("div_u64_high", 7, (int64_t)(UINT64_C(1) << 63), 2, 3,
              UINT64_C(1) << 62, "\n    div r11\n");

    check_bin("shl_i8", 0, 64, 1, 8, canon(64ull << 1, 8, 1), "shl");
    check_bin("sar_i8", 0, -8, 1, 9, canon((uint64_t)(int64_t)(-8 >> 1), 8, 1), "sar");
    check_bin("shr_u8", 4, 128, 1, 10, 64, "shr");
    check_bin("shl_u64", 7, (int64_t)(UINT64_C(1) << 63), 1, 8, 0, "shl");
    check_bin("shr_i64", 3, -8, 1, 9, canon((uint64_t)(int64_t)(-8 >> 1), 64, 1), "sar");

    check_module("sext_i8_i16", conv_main(0, -1, 1, 1), UINT64_MAX, "movsx", 0);
    check_module("sext_i8_i16_o2", conv_main(0, -1, 1, 1), UINT64_MAX, NULL, 1);
    check_module("zext_u8_u16", conv_main(4, 255, 5, 0), 255, "movzx", 0);
    check_module("zext_u8_u16_o2", conv_main(4, 255, 5, 0), 255, NULL, 1);
    check_module("zext_i8_u16", conv_main(0, -1, 5, 0), 255, "movzx", 0);
    check_module("zext_i8_u16_o2", conv_main(0, -1, 5, 0), 255, NULL, 1);
    check_module("trunc_i16_i8", conv_main(1, 0x180, 0, 2), canon(0x80, 8, 1), "movsx", 0);
    check_module("trunc_i16_i8_o2", conv_main(1, 0x180, 0, 2), canon(0x80, 8, 1), NULL, 1);
    check_module("trunc_i32_u8", conv_main(2, -1, 4, 2), 255, "movzx", 0);
    check_module("trunc_i32_u8_o2", conv_main(2, -1, 4, 2), 255, NULL, 1);
    check_module("sext_i16_i64", conv_main(1, -2, 3, 1), canon((uint64_t)-2, 64, 1), "movsx", 0);
    check_module("sext_i16_i64_o2", conv_main(1, -2, 3, 1), canon((uint64_t)-2, 64, 1), NULL, 1);

    {
        uint64_t acc = 250;
        acc = (acc + 100) & 255;
        acc = (acc + 100) & 255;
        acc = (acc + 100) & 255;
        check_module("u8_loop", narrow_loop(), acc, "\n    add rax", 0);
        check_module("u8_loop_o2", narrow_loop(), acc, NULL, 1);
    }
    check_module("i8_swap", narrow_swap(), 2, NULL, 0);
    check_module("i8_swap_o2", narrow_swap(), 2, NULL, 1);
    check_module("untaken_div", taken_div(0), 7, NULL, 0);
    check_module("untaken_div_o2", taken_div(0), 7, NULL, 1);

    check_fail("div0_i8", 0, 1, 0, 3, "Casprix arithmetic failure: division by zero", "idiv");
    check_fail("div0_u64", 7, 1, 0, 3, "Casprix arithmetic failure: division by zero", "\n    div r11\n");
    check_fail("rem0_i64", 3, 10, 0, 4, "Casprix arithmetic failure: remainder by zero", "idiv");
    check_fail("rem0_u8", 4, 10, 0, 4, "Casprix arithmetic failure: remainder by zero", "\n    div r11\n");
    check_fail("ovf_i8", 0, -128, -1, 3, "Casprix arithmetic failure: signed division overflow", "idiv");
    check_fail("ovf_i16", 1, -32768, -1, 3, "Casprix arithmetic failure: signed division overflow", "idiv");
    check_fail("ovf_i32", 2, (int64_t)(-2147483647LL - 1), -1, 3,
               "Casprix arithmetic failure: signed division overflow", "idiv");
    check_fail("ovf_i64", 3, (int64_t)(-9223372036854775807LL - 1), -1, 3,
               "Casprix arithmetic failure: signed division overflow", "idiv");
    check_fail("removf_i8", 0, -128, -1, 4, "Casprix arithmetic failure: signed division overflow", "idiv");
    check_fail("removf_i64", 3, (int64_t)(-9223372036854775807LL - 1), -1, 4,
               "Casprix arithmetic failure: signed division overflow", "idiv");
    check_fail("sh_neg", 3, 1, -1, 8, "Casprix arithmetic failure: invalid shift count", "shl");
    check_fail("sh_w_i8", 0, 1, 8, 8, "Casprix arithmetic failure: invalid shift count", "shl");
    check_fail("sh_w_i64", 3, 1, 64, 9, "Casprix arithmetic failure: invalid shift count", "sar");
    check_fail("sh_big_u8", 4, 1, 200, 10, "Casprix arithmetic failure: invalid shift count", "shr");
    check_fail("sh_big_u64", 7, 1, -1, 10, "Casprix arithmetic failure: invalid shift count", "shr");
    check_fail_module("unused_div", unused_div(), "Casprix arithmetic failure: division by zero", "idiv", 0);
    check_fail_module("unused_div_o2", unused_div(), "Casprix arithmetic failure: division by zero", "idiv", 1);
    check_fail_module("zero_mul_div", zero_times_div(), "Casprix arithmetic failure: division by zero", "idiv", 0);
    check_fail_module("zero_mul_div_o2", zero_times_div(), "Casprix arithmetic failure: division by zero", "idiv", 1);
    check_fail_module("taken_div", taken_div(1), "Casprix arithmetic failure: division by zero", "idiv", 0);
    check_fail_module("taken_div_o2", taken_div(1), "Casprix arithmetic failure: division by zero", "idiv", 1);

    test_rejections();
    test_frame_reserve();
    test_lifecycle();

    printf("direct integer tests: %d passed, %d failed, value_cells %d, fail_cells %d\n",
           passes, failures, value_cells, fail_cells);
    return failures ? 1 : 0;
}
