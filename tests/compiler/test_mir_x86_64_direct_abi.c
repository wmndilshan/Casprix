/* Direct-native ABI completion probes.
 * Expected bits are calculated here. Host C and assembly shims are
 * test-only; the compiler does not emit C for these modules.
 * MirType pointers are not reused after mir_module_destroy.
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
#include <stdbool.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define make_dir(path) _mkdir(path)
#define NASM_FORMAT "win64"
#define EXE_SUFFIX ".exe"
#define HOST_ARG0 "mov rcx,"
#define HOST_STACK_ARG "mov qword [rsp + 32]"
#else
#include <sys/stat.h>
#include <sys/wait.h>
#define make_dir(path) mkdir((path), 0755)
#define NASM_FORMAT "elf64"
#define EXE_SUFFIX ""
#define HOST_ARG0 "mov rdi,"
#define HOST_STACK_ARG "mov qword [rsp + 0]"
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
static const uint64_t MIX = 1315423911ull;

#ifdef _WIN32
static int win_run(const char* exe, char* cmdline) {
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (!CreateProcessA(exe, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return -1;
    WaitForSingleObject(pi.hProcess, 30000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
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

static int write_text(const char* path, const char* text) {
    FILE* file = fopen(path, "wb");
    if (!file) return 0;
    fputs(text, file);
    fclose(file);
    return 1;
}

static int run_tool(const char* exe, char* cmd) {
#ifdef _WIN32
    return win_run(exe, cmd);
#else
    return command_status(cmd);
#endif
}

static int assemble(const char* asm_path, const char* obj_path) {
    char cmd[1600];
    snprintf(cmd, sizeof(cmd), "\"%s\" -f %s \"%s\" -o \"%s\"",
             NASM_EXE, NASM_FORMAT, asm_path, obj_path);
    return run_tool(NASM_EXE, cmd);
}

static int link_line(const char* obj, const char* extras, const char* exe_path) {
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), "\"%s\" -O0 -no-pie %s\"%s\" -o \"%s\"",
             CC_EXE, extras ? extras : "", obj, exe_path);
    return run_tool(CC_EXE, cmd);
}

static int rewrite_symbol(const char* src, const char* dst, const char* symbol) {
    char* text = read_text(src);
    char* global_at;
    char* label_at;
    char global_repl[64];
    char label_repl[64];
    FILE* out;
    if (!text) return 0;
    global_at = strstr(text, "global main");
    label_at = strstr(text, "\nmain:");
    if (!global_at || !label_at) { free(text); return 0; }
    snprintf(global_repl, sizeof(global_repl), "global %s", symbol);
    snprintf(label_repl, sizeof(label_repl), "\n%s:", symbol);
    out = fopen(dst, "wb");
    if (!out) { free(text); return 0; }
    fwrite(text, 1, (size_t)(global_at - text), out);
    fputs(global_repl, out);
    fwrite(global_at + 11, 1, (size_t)(label_at - (global_at + 11)), out);
    fputs(label_repl, out);
    fputs(label_at + 6, out);
    fclose(out);
    free(text);
    return 1;
}

static int frames_aligned(const char* asm_text) {
    const char* p = asm_text;
    int count = 0;
    while ((p = strstr(p, "sub rsp, ")) != NULL) {
        unsigned long n = strtoul(p + 9, NULL, 10);
        if (n == 0 || (n % 16u) != 0) return 0;
        count++;
        p += 9;
    }
    return count > 0;
}

static uint64_t mix_acc(const int64_t* v, int n) {
    int64_t acc = 0;
    int i;
    for (i = 0; i < n; i++) acc = acc * 3 + v[i];
    return (uint64_t)acc;
}

static uint64_t checksum(const uint64_t* v, int n) {
    uint64_t acc = 0;
    int i;
    for (i = 0; i < n; i++) {
        acc *= MIX;
        acc ^= v[i];
    }
    return acc;
}

static int observe_hex(const char* exe, const char* out_path, const char* err_path,
                       uint64_t* bits) {
    char* text;
    int rc = run_captured(exe, out_path, err_path);
    text = read_text(out_path);
    if (rc != 0 || !text) {
        char* err = read_text(err_path);
        fprintf(stderr, "observe rc=%d stdout=%s stderr=%s\n",
                rc, text ? text : "", err ? err : "");
        free(err);
        free(text);
        return -1;
    }
    *bits = strtoull(text, NULL, 16);
    free(text);
    return 0;
}

static MirFunction* add_params(MirModule* module, const char* name, MirType* ret,
                               MirType** types, const char** names, int n) {
    MirParam* params = NULL;
    MirFunction* fn;
    int i;
    if (n > 0) {
        params = (MirParam*)calloc((size_t)n, sizeof(MirParam));
        if (!params) return NULL;
        for (i = 0; i < n; i++) {
            params[i].name = names[i];
            params[i].type = types[i];
        }
    }
    fn = mir_module_add_function(module, name, ret, params, n);
    free(params);
    return fn;
}

static MirFunction* add_same(MirModule* module, const char* name, MirType* type, int n) {
    MirType* types[16];
    const char* names[16] = {
        "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p"
    };
    int i;
    if (n > 16) return NULL;
    for (i = 0; i < n; i++) types[i] = type;
    return add_params(module, name, type, n ? types : NULL, n ? names : NULL, n);
}

static void emit_mix_fn(MirModule* module, const char* name, MirType* type, int n,
                        int64_t zero_result) {
    MirFunction* fn = add_same(module, name, type, n);
    MirBlock* entry = mir_function_add_block(fn, "entry");
    MirBuilder b;
    MirValueId acc;
    MirValueId three;
    int i;
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, entry);
    if (n == 0) {
        mir_build_ret(&b, mir_build_const_int(&b, zero_result, type));
        return;
    }
    acc = mir_build_const_int(&b, 0, type);
    three = mir_build_const_int(&b, 3, type);
    for (i = 0; i < n; i++) {
        acc = mir_build_mul(&b, acc, three);
        acc = mir_build_add(&b, acc, fn->params[i].value_id);
    }
    mir_build_ret(&b, acc);
}

static MirValueId call_consts(MirBuilder* b, const char* name, MirType* type,
                              const int64_t* vals, int n) {
    MirValueId args[16];
    int i;
    for (i = 0; i < n; i++) args[i] = mir_build_const_int(b, vals[i], type);
    return mir_build_call(b, name, n ? args : NULL, n, type);
}

static int emit_asm(const char* name, MirModule* module, int opt, const char* needle) {
    char path[512];
    char* text;
    FILE* diag = tmpfile();
    int ok;
    if (opt) {
        MirOptStats stats;
        memset(&stats, 0, sizeof(stats));
        mir_optimize_module(module, MIR_OPT_STANDARD, &stats);
    }
    snprintf(path, sizeof(path), "%s/%s.asm", CFG_OUT_DIR, name);
    ok = mir_verify_module(module, diag) == 0 &&
         mir_x86_64_direct_emit(module, path, diag);
    text = read_text(path);
    if (!ok || !text || !frames_aligned(text) || !strstr(text, "global main") ||
        !strstr(text, "\nmain:") || (needle && !strstr(text, needle))) {
        fprintf(stderr, "FAIL emit %s ok=%d needle=%s\n", name, ok, needle ? needle : "");
        if (diag) {
            char buf[800];
            size_t n;
            rewind(diag);
            n = fread(buf, 1, sizeof(buf) - 1, diag);
            buf[n] = '\0';
            fprintf(stderr, "%s\n", buf);
        }
        failures++;
        ok = 0;
    } else {
        passes++;
        ok = 1;
    }
    free(text);
    if (diag) fclose(diag);
    mir_module_destroy(module);
    return ok;
}

static int link_observe(const char* name, const char* extras, uint64_t expect,
                        const char* entry_symbol) {
    char src[512], dst[512], obj[512], exe[512], outp[512], errp[512];
    uint64_t got = 0;
    snprintf(src, sizeof(src), "%s/%s.asm", CFG_OUT_DIR, name);
    snprintf(dst, sizeof(dst), "%s/%s_obs.asm", CFG_OUT_DIR, name);
    snprintf(obj, sizeof(obj), "%s/%s_obs.o", CFG_OUT_DIR, name);
    snprintf(exe, sizeof(exe), "%s/%s_obs%s", CFG_OUT_DIR, name, EXE_SUFFIX);
    snprintf(outp, sizeof(outp), "%s/%s_obs.out", CFG_OUT_DIR, name);
    snprintf(errp, sizeof(errp), "%s/%s_obs.err", CFG_OUT_DIR, name);
    if (!rewrite_symbol(src, dst, entry_symbol)) return 0;
    if (assemble(dst, obj) != 0) {
        fprintf(stderr, "FAIL assemble %s\n", name);
        return 0;
    }
    {
        char only[512];
        const char* use = extras;
        if (!use) {
            snprintf(only, sizeof(only), "\"%s/abi_observe.c\" ", CFG_OUT_DIR);
            use = only;
        }
        if (link_line(obj, use, exe) != 0) {
            fprintf(stderr, "FAIL link %s\n", name);
            return 0;
        }
    }
    if (observe_hex(exe, outp, errp, &got) != 0 || got != expect) {
        fprintf(stderr, "FAIL %s got 0x%016llx expected 0x%016llx\n",
                name, (unsigned long long)got, (unsigned long long)expect);
        return 0;
    }
    return 1;
}

static void expect_reject(const char* name, MirModule* module, const char* needle) {
    char path[512];
    char sentinel[] = "sentinel-must-remain";
    FILE* existing;
    FILE* diag = tmpfile();
    char* text;
    char* after = NULL;
    snprintf(path, sizeof(path), "%s/%s.asm", CFG_OUT_DIR, name);
    existing = fopen(path, "wb");
    CHECK(existing != NULL);
    if (existing) { fputs(sentinel, existing); fclose(existing); }
    CHECK(!mir_x86_64_direct_emit(module, path, diag));
    text = read_text(path);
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
    CHECK(after && needle && strstr(after, needle));
    free(text);
    free(after);
    if (diag) fclose(diag);
    mir_module_destroy(module);
}

static MirModule* module_with_main(MirType** i64_out, MirBuilder* b) {
    MirModule* module = mir_module_create("abi");
    MirType* i64 = mir_type_i64(module);
    MirFunction* mainf = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(mainf, "entry");
    mir_builder_init(b, module, mainf);
    mir_builder_set_block(b, entry);
    *i64_out = i64;
    return module;
}

static MirValueId absorb(MirBuilder* b, MirValueId acc, MirValueId value,
                         MirType* i64) {
    MirValueId coef = mir_build_const_int(b, (int64_t)MIX, i64);
    acc = mir_build_mul(b, acc, coef);
    return mir_build_xor(b, acc, value);
}

static void test_oracles(void) {
    int64_t a4[] = {1, 2, 3, 4};
    int64_t a5[] = {1, 2, 3, 4, 5};
    int64_t a6[] = {1, 2, 3, 4, 5, 6};
    int64_t a7[] = {1, 2, 3, 4, 5, 6, 7};
    int64_t a8[] = {1, 2, 3, 4, 5, 6, 7, 8};
    int64_t a10[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    int64_t neg[] = {-5, 3};
    int64_t rep[] = {7, 7, 9};
    int64_t rev[] = {7, 6, 5, 4, 3, 2, 1};
    CHECK(mix_acc(a4, 4) == 58);
    CHECK(mix_acc(a5, 5) == 179);
    CHECK(mix_acc(a6, 6) == 543);
    CHECK(mix_acc(a7, 7) == 1636);
    CHECK(mix_acc(a8, 8) == 4916);
    CHECK(mix_acc(a10, 10) == 44281);
    CHECK(mix_acc(neg, 2) == (uint64_t)(int64_t)-12);
    CHECK(mix_acc(rep, 3) == 93);
    CHECK(mix_acc(rev, 7) == 7108);
    CHECK(((UINT64_C(1) << 63) ^ 6ull) == 9223372036854775814ull);
}

static void test_argument_counts(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    MirType* i8 = mir_type_i8(module);
    MirType* u8 = mir_type_u8(module);
    MirType* i16 = mir_type_i16(module);
    MirType* u16 = mir_type_u16(module);
    MirType* i32 = mir_type_i32(module);
    MirType* u32 = mir_type_u32(module);
    MirType* boolean = mir_type_bool(module);
    uint64_t parts[24];
    int nparts = 0;
    uint64_t expect;
    MirValueId acc;
    MirValueId saved;
    MirValueId repeated;
    MirValueId args[4];
    int64_t seq[10];
    int i;
    const int counts[] = {1, 2, 3, 4, 5, 6, 7, 8, 10};
    char fname[16];

    emit_mix_fn(module, "fold0", i64, 0, 11);
    for (i = 0; i < 9; i++) {
        snprintf(fname, sizeof(fname), "fold%d", counts[i]);
        emit_mix_fn(module, fname, i64, counts[i], 0);
    }
    emit_mix_fn(module, "foldneg", i64, 2, 0);
    emit_mix_fn(module, "foldrep", i64, 3, 0);
    emit_mix_fn(module, "in7", i64, 7, 0);
    {
        MirFunction* nest = add_same(module, "nest7", i64, 7);
        MirBlock* entry = mir_function_add_block(nest, "entry");
        MirBuilder nb;
        MirValueId rev[7];
        mir_builder_init(&nb, module, nest);
        mir_builder_set_block(&nb, entry);
        for (i = 0; i < 7; i++) rev[i] = nest->params[6 - i].value_id;
        mir_build_ret(&nb, mir_build_call(&nb, "in7", rev, 7, i64));
    }
    {
        MirType* types[2] = {i64, i64};
        const char* names[2] = {"a", "b"};
        MirFunction* hi = add_params(module, "foldhi", i64, types, names, 2);
        MirBlock* entry = mir_function_add_block(hi, "entry");
        MirBuilder hb;
        MirValueId shifted;
        mir_builder_init(&hb, module, hi);
        mir_builder_set_block(&hb, entry);
        shifted = mir_build_shl(&hb, hi->params[1].value_id,
                                mir_build_const_int(&hb, 1, i64));
        mir_build_ret(&hb, mir_build_xor(&hb, hi->params[0].value_id, shifted));
    }
    {
        MirType* types[2] = {i8, i8};
        const char* names[2] = {"a", "b"};
        MirFunction* fn = add_params(module, "i8add", i64, types, names, 2);
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_ret(&nb, mir_build_sext(&nb,
            mir_build_add(&nb, fn->params[0].value_id, fn->params[1].value_id), i64));
    }
    {
        MirType* types[2];
        const char* names[2] = {"a", "b"};
        MirType* kinds[5];
        const char* labels[5] = {"u8add", "i16add", "u16add", "i32add", "u32add"};
        int sign[5] = {0, 1, 0, 1, 0};
        kinds[0] = u8; kinds[1] = i16; kinds[2] = u16; kinds[3] = i32; kinds[4] = u32;
        for (i = 0; i < 5; i++) {
            types[0] = types[1] = kinds[i];
            {
                MirFunction* fn = add_params(module, labels[i], i64, types, names, 2);
                MirBlock* entry = mir_function_add_block(fn, "entry");
                MirBuilder nb;
                MirValueId sum;
                mir_builder_init(&nb, module, fn);
                mir_builder_set_block(&nb, entry);
                sum = mir_build_add(&nb, fn->params[0].value_id, fn->params[1].value_id);
                if (sign[i]) mir_build_ret(&nb, mir_build_sext(&nb, sum, i64));
                else mir_build_ret(&nb, mir_build_zext(&nb, sum, i64));
            }
        }
    }
    {
        MirParam param = {"flag", boolean, 0};
        MirFunction* fn = mir_module_add_function(module, "bpick", i64, &param, 1);
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBlock* yes = mir_function_add_block(fn, "yes");
        MirBlock* no = mir_function_add_block(fn, "no");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_condbr(&nb, fn->params[0].value_id, yes, no);
        mir_builder_set_block(&nb, yes);
        mir_build_ret(&nb, mir_build_const_int(&nb, 7, i64));
        mir_builder_set_block(&nb, no);
        mir_build_ret(&nb, mir_build_const_int(&nb, 9, i64));
    }

    acc = mir_build_const_int(&b, 0, i64);
    acc = absorb(&b, acc, call_consts(&b, "fold0", i64, NULL, 0), i64);
    parts[nparts++] = 11;
    for (i = 0; i < 9; i++) {
        int n = counts[i];
        int k;
        for (k = 0; k < n; k++) seq[k] = k + 1;
        snprintf(fname, sizeof(fname), "fold%d", n);
        acc = absorb(&b, acc, call_consts(&b, fname, i64, seq, n), i64);
        parts[nparts++] = mix_acc(seq, n);
    }
    {
        int64_t neg[] = {-5, 3};
        acc = absorb(&b, acc, call_consts(&b, "foldneg", i64, neg, 2), i64);
        parts[nparts++] = mix_acc(neg, 2);
    }
    repeated = mir_build_const_int(&b, 7, i64);
    args[0] = repeated;
    args[1] = repeated;
    args[2] = mir_build_const_int(&b, 9, i64);
    acc = absorb(&b, acc, mir_build_call(&b, "foldrep", args, 3, i64), i64);
    parts[nparts++] = 93;
    {
        MirValueId hargs[2];
        hargs[0] = mir_build_const_int(&b, (int64_t)(UINT64_C(1) << 63), i64);
        hargs[1] = mir_build_const_int(&b, 3, i64);
        acc = absorb(&b, acc, mir_build_call(&b, "foldhi", hargs, 2, i64), i64);
        parts[nparts++] = (UINT64_C(1) << 63) ^ 6ull;
    }
    {
        int64_t up[] = {1, 2, 3, 4, 5, 6, 7};
        acc = absorb(&b, acc, call_consts(&b, "nest7", i64, up, 7), i64);
        parts[nparts++] = 7108;
    }
    {
        int64_t pair[2];
        const char* names[] = {"i8add", "u8add", "i16add", "u16add", "i32add", "u32add"};
        MirType* kinds[] = {i8, u8, i16, u16, i32, u32};
        uint64_t bits[] = {
            0xffffffffffffff80ull, 0, 0xffffffffffff8000ull, 0,
            0xffffffff80000000ull, 0
        };
        int64_t inputs[] = {127, 255, 32767, 65535, 2147483647ll, (int64_t)0xffffffffu};
        for (i = 0; i < 6; i++) {
            MirValueId nargs[2];
            pair[0] = inputs[i];
            pair[1] = 1;
            nargs[0] = mir_build_const_int(&b, pair[0], kinds[i]);
            nargs[1] = mir_build_const_int(&b, pair[1], kinds[i]);
            acc = absorb(&b, acc, mir_build_call(&b, names[i], nargs, 2, i64), i64);
            parts[nparts++] = bits[i];
        }
    }
    args[0] = mir_build_const_bool(&b, true);
    acc = absorb(&b, acc, mir_build_call(&b, "bpick", args, 1, i64), i64);
    parts[nparts++] = 7;
    args[0] = mir_build_const_bool(&b, false);
    acc = absorb(&b, acc, mir_build_call(&b, "bpick", args, 1, i64), i64);
    parts[nparts++] = 9;
    saved = mir_build_const_int(&b, 40, i64);
    {
        int64_t up[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        MirValueId called = call_consts(&b, "fold10", i64, up, 10);
        MirValueId kept = mir_build_add(&b, saved, mir_build_const_int(&b, 2, i64));
        acc = absorb(&b, acc, kept, i64);
        acc = absorb(&b, acc, called, i64);
        parts[nparts++] = 42;
        parts[nparts++] = 44281;
    }
    mir_build_ret(&b, acc);
    expect = checksum(parts, nparts);
    if (!emit_asm("abi_counts", module, 0, HOST_STACK_ARG)) return;
    {
        char* text = read_text(CFG_OUT_DIR "/abi_counts.asm");
        CHECK(text && strstr(text, HOST_ARG0));
        CHECK(text && strstr(text, "call fold4"));
        CHECK(text && strstr(text, "call fold5"));
        CHECK(text && strstr(text, "call fold6"));
        CHECK(text && strstr(text, "call fold7"));
        CHECK(text && strstr(text, "call fold10"));
        CHECK(text && strstr(text, "call nest7"));
        free(text);
    }
    CHECK(link_observe("abi_counts", NULL, expect, "casprix_result"));
}

static int write_host_objects(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/abi_host.c", CFG_OUT_DIR);
    if (!write_text(path,
        "static long long mix_n(const long long* v, int n) {\n"
        "    long long acc = 0; int i;\n"
        "    for (i = 0; i < n; i++) acc = acc * 3 + v[i];\n"
        "    return acc;\n"
        "}\n"
        "long long host_slot = 0;\n"
        "long long host_f0(void) { return 11; }\n"
        "static long long host_leaf4(long long a, long long b, long long c, long long d) {\n"
        "    long long v[4]; v[0]=a; v[1]=b; v[2]=c; v[3]=d; return mix_n(v, 4);\n"
        "}\n"
        "long long host_f4(long long a, long long b, long long c, long long d) {\n"
        "    return host_leaf4(a, b, c, d);\n"
        "}\n"
        "long long host_f5(long long a, long long b, long long c, long long d, long long e) {\n"
        "    long long v[5]; v[0]=a; v[1]=b; v[2]=c; v[3]=d; v[4]=e; return mix_n(v, 5);\n"
        "}\n"
        "long long host_f7(long long a, long long b, long long c, long long d, long long e, long long f, long long g) {\n"
        "    long long v[7]; v[0]=a; v[1]=b; v[2]=c; v[3]=d; v[4]=e; v[5]=f; v[6]=g; return mix_n(v, 7);\n"
        "}\n"
        "long long host_f10(long long a, long long b, long long c, long long d, long long e, long long f, long long g, long long h, long long i, long long j) {\n"
        "    long long v[10]; v[0]=a; v[1]=b; v[2]=c; v[3]=d; v[4]=e; v[5]=f; v[6]=g; v[7]=h; v[8]=i; v[9]=j; return mix_n(v, 10);\n"
        "}\n"
        "long long host_neg(long long a, long long b) { long long v[2]; v[0]=a; v[1]=b; return mix_n(v, 2); }\n"
        "unsigned long long host_hi(unsigned long long a, unsigned long long b) { return a ^ (b << 1); }\n"
        "signed char host_i8(signed char a, signed char b) { return (signed char)(a + b); }\n"
        "unsigned char host_u8(unsigned char a, unsigned char b) { return (unsigned char)(a + b); }\n"
        "short host_i16(short a, short b) { return (short)(a + b); }\n"
        "unsigned short host_u16(unsigned short a, unsigned short b) { return (unsigned short)(a + b); }\n"
        "int host_i32(int a, int b) { return a + b; }\n"
        "unsigned host_u32(unsigned a, unsigned b) { return a + b; }\n"
        "long long host_i64(long long a, long long b) { return a + b; }\n"
        "unsigned long long host_u64(unsigned long long a, unsigned long long b) { return a + b; }\n"
        "long long host_pick(long long flag) { return flag ? 7 : 9; }\n"
        "void host_void(long long x) { host_slot = x; }\n"
        "long long host_take(void) { return host_slot; }\n"
        "long long host_narrow7(long long a, long long b, long long c, long long d, long long e, long long f, signed char g) {\n"
        "    (void)b; (void)c; (void)d; (void)e; (void)f; return a + (long long)g;\n"
        "}\n"
        "void host_clobber(long long x) { volatile long long a = x ^ 0x123456789abcdefLL; (void)a; }\n"))
        return 0;
    snprintf(path, sizeof(path), "%s/abi_observe.c", CFG_OUT_DIR);
    if (!write_text(path,
        "#include <stdio.h>\n#include <stdint.h>\n"
        "extern uint64_t casprix_result(void);\n"
        "int main(void) {\n"
        "    printf(\"%016llx\\n\", (unsigned long long)casprix_result());\n"
        "    return 0;\n}\n"))
        return 0;
    snprintf(path, sizeof(path), "%s/abi_caller.c", CFG_OUT_DIR);
    if (!write_text(path,
        "#include <stdio.h>\n#include <stdint.h>\n"
        "#define FROM_CASPRIX(name) __asm__(#name \".f\")\n"
        "extern long long fold0(void) FROM_CASPRIX(fold0);\n"
        "extern long long fold4(long long,long long,long long,long long) FROM_CASPRIX(fold4);\n"
        "extern long long fold5(long long,long long,long long,long long,long long) FROM_CASPRIX(fold5);\n"
        "extern long long fold7(long long,long long,long long,long long,long long,long long,long long) FROM_CASPRIX(fold7);\n"
        "extern long long fold10(long long,long long,long long,long long,long long,long long,long long,long long,long long,long long) FROM_CASPRIX(fold10);\n"
        "extern long long i8add(long long,long long) FROM_CASPRIX(i8add);\n"
        "extern long long bpick(long long) FROM_CASPRIX(bpick);\n"
        "extern long long gnarrow(long long,long long,long long,long long,long long,long long,long long) FROM_CASPRIX(gnarrow);\n"
        "extern long long gflag(long long) FROM_CASPRIX(gflag);\n"
        "extern void vmark(long long) FROM_CASPRIX(vmark);\n"
        "extern long long host_take(void);\n"
        "int main(void) {\n"
        "    unsigned long long acc = 0;\n"
        "#define MIX(v) acc = acc * 1315423911ull ^ (unsigned long long)(v)\n"
        "    MIX(fold0());\n"
        "    MIX(fold4(1,2,3,4));\n"
        "    MIX(fold5(1,2,3,4,5));\n"
        "    MIX(fold7(1,2,3,4,5,6,7));\n"
        "    MIX(fold10(1,2,3,4,5,6,7,8,9,10));\n"
        "    MIX(i8add(0x100000000000007fLL, 0x2000000000000001LL));\n"
        "    MIX(bpick(3));\n"
        "    MIX(bpick(2));\n"
        "    MIX(gnarrow(5,0,0,0,0,0,0x1111111111111180LL));\n"
        "    MIX(gflag(3));\n"
        "    MIX(gflag(2));\n"
        "    vmark(11);\n"
        "    MIX(host_take());\n"
        "    printf(\"%016llx\\n\", acc);\n"
        "    return 0;\n}\n"))
        return 0;
    snprintf(path, sizeof(path), "%s/abi_align_stub.asm", CFG_OUT_DIR);
    if (!write_text(path,
        "bits 64\nsection .text\nglobal casprix_entry_align\n"
        "casprix_entry_align:\n    mov rax, rsp\n    and rax, 15\n    ret\n"))
        return 0;
#ifdef _WIN32
    if (!write_text(CFG_OUT_DIR "/abi_regs_stub.asm",
        "bits 64\nsection .text\nglobal casprix_check_regs\nextern leaf_add.f\n"
        "casprix_check_regs:\n"
        "    push rbp\n    mov rbp, rsp\n"
        "    push rbx\n    push rsi\n    push rdi\n"
        "    push r12\n    push r13\n    push r14\n    push r15\n"
        "    sub rsp, 40\n"
        "    mov rbx, 0x1111111111111111\n"
        "    mov rsi, 0x2222222222222222\n"
        "    mov rdi, 0x3333333333333333\n"
        "    mov r12, 0x4444444444444444\n"
        "    mov r13, 0x5555555555555555\n"
        "    mov r14, 0x6666666666666666\n"
        "    mov r15, 0x7777777777777777\n"
        "    mov rcx, 20\n    mov rdx, 22\n    call leaf_add.f\n"
        "    mov r10, 0x1111111111111111\n    xor r10, rbx\n"
        "    mov r11, 0x2222222222222222\n    xor r11, rsi\n    or r10, r11\n"
        "    mov r11, 0x3333333333333333\n    xor r11, rdi\n    or r10, r11\n"
        "    mov r11, 0x4444444444444444\n    xor r11, r12\n    or r10, r11\n"
        "    mov r11, 0x5555555555555555\n    xor r11, r13\n    or r10, r11\n"
        "    mov r11, 0x6666666666666666\n    xor r11, r14\n    or r10, r11\n"
        "    mov r11, 0x7777777777777777\n    xor r11, r15\n    or r10, r11\n"
        "    test r10, r10\n    jz .ok\n    mov rax, 0xbad\n"
        ".ok:\n    add rsp, 40\n"
        "    pop r15\n    pop r14\n    pop r13\n    pop r12\n"
        "    pop rdi\n    pop rsi\n    pop rbx\n    pop rbp\n    ret\n"))
        return 0;
#else
    if (!write_text(CFG_OUT_DIR "/abi_regs_stub.asm",
        "bits 64\nsection .text\nglobal casprix_check_regs\nextern leaf_add.f\n"
        "casprix_check_regs:\n"
        "    push rbp\n    mov rbp, rsp\n"
        "    push rbx\n    push r12\n    push r13\n    push r14\n    push r15\n"
        "    sub rsp, 8\n"
        "    mov rbx, 0x1111111111111111\n"
        "    mov r12, 0x4444444444444444\n"
        "    mov r13, 0x5555555555555555\n"
        "    mov r14, 0x6666666666666666\n"
        "    mov r15, 0x7777777777777777\n"
        "    mov rdi, 20\n    mov rsi, 22\n    call leaf_add.f\n"
        "    mov r10, 0x1111111111111111\n    xor r10, rbx\n"
        "    mov r11, 0x4444444444444444\n    xor r11, r12\n    or r10, r11\n"
        "    mov r11, 0x5555555555555555\n    xor r11, r13\n    or r10, r11\n"
        "    mov r11, 0x6666666666666666\n    xor r11, r14\n    or r10, r11\n"
        "    mov r11, 0x7777777777777777\n    xor r11, r15\n    or r10, r11\n"
        "    test r10, r10\n    jz .ok\n    mov rax, 0xbad\n"
        ".ok:\n    add rsp, 8\n"
        "    pop r15\n    pop r14\n    pop r13\n    pop r12\n    pop rbx\n"
        "    pop rbp\n    ret\n"))
        return 0;
#endif
    snprintf(path, sizeof(path), "%s/abi_regs_main.c", CFG_OUT_DIR);
    if (!write_text(path,
        "#include <stdio.h>\nextern unsigned long long casprix_check_regs(void);\n"
        "int main(void){printf(\"%016llx\\n\", casprix_check_regs());return 0;}\n"))
        return 0;
    return 1;
}

static void test_host_interop(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    MirType* i8 = mir_type_i8(module);
    MirType* u8 = mir_type_u8(module);
    MirType* i16 = mir_type_i16(module);
    MirType* u16 = mir_type_u16(module);
    MirType* i32 = mir_type_i32(module);
    MirType* u32 = mir_type_u32(module);
    MirType* boolean = mir_type_bool(module);
    MirType* voidt = mir_type_void(module);
    uint64_t parts[24];
    int nparts = 0;
    MirValueId acc;
    char extras[1200];
    char caller[1200];
    int64_t seq[10];
    int i;

    emit_mix_fn(module, "fold0", i64, 0, 11);
    emit_mix_fn(module, "fold4", i64, 4, 0);
    emit_mix_fn(module, "fold5", i64, 5, 0);
    emit_mix_fn(module, "fold7", i64, 7, 0);
    emit_mix_fn(module, "fold10", i64, 10, 0);
    {
        MirType* types[2] = {i8, i8};
        const char* names[2] = {"a", "b"};
        MirFunction* fn = add_params(module, "i8add", i64, types, names, 2);
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_ret(&nb, mir_build_sext(&nb,
            mir_build_add(&nb, fn->params[0].value_id, fn->params[1].value_id), i64));
    }
    {
        MirParam param = {"flag", boolean, 0};
        MirFunction* fn = mir_module_add_function(module, "bpick", i64, &param, 1);
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBlock* yes = mir_function_add_block(fn, "yes");
        MirBlock* no = mir_function_add_block(fn, "no");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_condbr(&nb, fn->params[0].value_id, yes, no);
        mir_builder_set_block(&nb, yes);
        mir_build_ret(&nb, mir_build_const_int(&nb, 7, i64));
        mir_builder_set_block(&nb, no);
        mir_build_ret(&nb, mir_build_const_int(&nb, 9, i64));
    }
    {
        MirParam param = {"flag", boolean, 0};
        MirFunction* fn = mir_module_add_function(module, "gflag", boolean, &param, 1);
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_ret(&nb, fn->params[0].value_id);
    }
    {
        MirType* types[7] = {i64, i64, i64, i64, i64, i64, i8};
        const char* names[7] = {"a", "b", "c", "d", "e", "f", "g"};
        MirFunction* fn = add_params(module, "gnarrow", i64, types, names, 7);
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_ret(&nb, mir_build_add(&nb, fn->params[0].value_id,
            mir_build_sext(&nb, fn->params[6].value_id, i64)));
    }
    {
        MirParam param = {"x", i64, 0};
        MirFunction* fn = mir_module_add_function(module, "vmark", voidt, &param, 1);
        MirParam store_param = {"x", i64, 0};
        MirFunction* store = mir_module_add_function(module, "host_void", voidt, &store_param, 1);
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBuilder nb;
        store->is_extern = true;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_call(&nb, "host_void", &fn->params[0].value_id, 1, voidt);
        mir_build_ret_void(&nb);
    }
    add_same(module, "host_f0", i64, 0)->is_extern = true;
    add_same(module, "host_f4", i64, 4)->is_extern = true;
    add_same(module, "host_f5", i64, 5)->is_extern = true;
    add_same(module, "host_f7", i64, 7)->is_extern = true;
    add_same(module, "host_f10", i64, 10)->is_extern = true;
    add_same(module, "host_neg", i64, 2)->is_extern = true;
    {
        add_same(module, "host_hi", i64, 2)->is_extern = true;
    }
    {
        MirType* types[2];
        const char* names[2] = {"a", "b"};
        const char* labels[] = {"host_i8", "host_u8", "host_i16", "host_u16", "host_i32", "host_u32"};
        MirType* kinds[] = {i8, u8, i16, u16, i32, u32};
        for (i = 0; i < 6; i++) {
            types[0] = types[1] = kinds[i];
            add_params(module, labels[i], kinds[i], types, names, 2)->is_extern = true;
        }
    }
    add_same(module, "host_i64", i64, 2)->is_extern = true;
    {
        add_same(module, "host_u64", i64, 2)->is_extern = true;
    }
    {
        MirParam param = {"flag", boolean, 0};
        mir_module_add_function(module, "host_pick", i64, &param, 1)->is_extern = true;
    }
    add_same(module, "host_take", i64, 0)->is_extern = true;
    {
        MirType* types[7] = {i64, i64, i64, i64, i64, i64, i8};
        const char* names[7] = {"a", "b", "c", "d", "e", "f", "g"};
        add_params(module, "host_narrow7", i64, types, names, 7)->is_extern = true;
    }

    acc = mir_build_const_int(&b, 0, i64);
    acc = absorb(&b, acc, call_consts(&b, "host_f0", i64, NULL, 0), i64);
    parts[nparts++] = 11;
    for (i = 0; i < 10; i++) seq[i] = i + 1;
    acc = absorb(&b, acc, call_consts(&b, "host_f4", i64, seq, 4), i64);
    parts[nparts++] = 58;
    acc = absorb(&b, acc, call_consts(&b, "host_f5", i64, seq, 5), i64);
    parts[nparts++] = 179;
    acc = absorb(&b, acc, call_consts(&b, "host_f7", i64, seq, 7), i64);
    parts[nparts++] = 1636;
    acc = absorb(&b, acc, call_consts(&b, "host_f10", i64, seq, 10), i64);
    parts[nparts++] = 44281;
    {
        int64_t neg[] = {-5, 3};
        acc = absorb(&b, acc, call_consts(&b, "host_neg", i64, neg, 2), i64);
        parts[nparts++] = (uint64_t)(int64_t)-12;
    }
    {
        MirValueId hargs[2];
        hargs[0] = mir_build_const_int(&b, (int64_t)(UINT64_C(1) << 63), i64);
        hargs[1] = mir_build_const_int(&b, 3, i64);
        acc = absorb(&b, acc, mir_build_call(&b, "host_hi", hargs, 2, i64), i64);
        parts[nparts++] = (UINT64_C(1) << 63) ^ 6ull;
    }
    {
        const char* labels[] = {"host_i8", "host_u8", "host_i16", "host_u16", "host_i32", "host_u32"};
        MirType* kinds[] = {i8, u8, i16, u16, i32, u32};
        int sign[] = {1, 0, 1, 0, 1, 0};
        int64_t inputs[] = {127, 255, 32767, 65535, 2147483647ll, (int64_t)0xffffffffu};
        uint64_t bits[] = {
            0xffffffffffffff80ull, 0, 0xffffffffffff8000ull, 0,
            0xffffffff80000000ull, 0
        };
        for (i = 0; i < 6; i++) {
            MirValueId nargs[2];
            MirValueId raw;
            nargs[0] = mir_build_const_int(&b, inputs[i], kinds[i]);
            nargs[1] = mir_build_const_int(&b, 1, kinds[i]);
            raw = mir_build_call(&b, labels[i], nargs, 2, kinds[i]);
            if (sign[i]) raw = mir_build_sext(&b, raw, i64);
            else raw = mir_build_zext(&b, raw, i64);
            acc = absorb(&b, acc, raw, i64);
            parts[nparts++] = bits[i];
        }
    }
    {
        int64_t pair[] = {-5, 3};
        acc = absorb(&b, acc, call_consts(&b, "host_i64", i64, pair, 2), i64);
        parts[nparts++] = (uint64_t)(int64_t)-2;
        {
            MirValueId uargs[2];
            uargs[0] = mir_build_const_int(&b, (int64_t)(UINT64_C(1) << 63), i64);
            uargs[1] = mir_build_const_int(&b, 1, i64);
            acc = absorb(&b, acc, mir_build_call(&b, "host_u64", uargs, 2, i64), i64);
            parts[nparts++] = (UINT64_C(1) << 63) + 1ull;
        }
    }
    {
        MirValueId flag = mir_build_const_bool(&b, true);
        acc = absorb(&b, acc, mir_build_call(&b, "host_pick", &flag, 1, i64), i64);
        parts[nparts++] = 7;
        flag = mir_build_const_bool(&b, false);
        acc = absorb(&b, acc, mir_build_call(&b, "host_pick", &flag, 1, i64), i64);
        parts[nparts++] = 9;
    }
    {
        MirValueId arg = mir_build_const_int(&b, 11, i64);
        MirValueId n7[7];
        mir_build_call(&b, "host_void", &arg, 1, voidt);
        acc = absorb(&b, acc, call_consts(&b, "host_take", i64, NULL, 0), i64);
        parts[nparts++] = 11;
        n7[0] = mir_build_const_int(&b, 5, i64);
        for (i = 1; i < 6; i++) n7[i] = mir_build_const_int(&b, 0, i64);
        n7[6] = mir_build_const_int(&b, -128, i8);
        acc = absorb(&b, acc, mir_build_call(&b, "host_narrow7", n7, 7, i64), i64);
        parts[nparts++] = (uint64_t)(int64_t)-123;
    }
    mir_build_ret(&b, acc);
    if (!emit_asm("abi_host", module, 0, "extern host_f4")) return;
    snprintf(extras, sizeof(extras), "\"%s/abi_observe.c\" \"%s/abi_host.c\" ",
             CFG_OUT_DIR, CFG_OUT_DIR);
    CHECK(link_observe("abi_host", extras, checksum(parts, nparts), "casprix_result"));

    {
        uint64_t from_parts[16];
        int nf = 0;
        uint64_t from_expect;
        from_parts[nf++] = 11;
        from_parts[nf++] = 58;
        from_parts[nf++] = 179;
        from_parts[nf++] = 1636;
        from_parts[nf++] = 44281;
        from_parts[nf++] = 0xffffffffffffff80ull;
        from_parts[nf++] = 7;
        from_parts[nf++] = 9;
        from_parts[nf++] = (uint64_t)(int64_t)-123;
        from_parts[nf++] = 1;
        from_parts[nf++] = 0;
        from_parts[nf++] = 11;
        from_expect = checksum(from_parts, nf);
        snprintf(caller, sizeof(caller), "\"%s/abi_caller.c\" \"%s/abi_host.c\" ",
                 CFG_OUT_DIR, CFG_OUT_DIR);
        CHECK(link_observe("abi_host", caller, from_expect, "casprix_unused_entry"));
    }
}

static void test_alignment_and_registers(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    MirFunction* probe = add_same(module, "casprix_entry_align", i64, 0);
    char extras[1200];
    char obj[512];
    probe->is_extern = true;
    mir_build_ret(&b, call_consts(&b, "casprix_entry_align", i64, NULL, 0));
    if (!emit_asm("abi_align", module, 0, "call $casprix_entry_align")) return;
    snprintf(obj, sizeof(obj), "%s/abi_align_probe.o", CFG_OUT_DIR);
    CHECK(assemble(CFG_OUT_DIR "/abi_align_stub.asm", obj) == 0);
    snprintf(extras, sizeof(extras), "\"%s/abi_observe.c\" \"%s\" ", CFG_OUT_DIR, obj);
    CHECK(link_observe("abi_align", extras, 8, "casprix_result"));

    module = module_with_main(&i64, &b);
    {
        MirFunction* leaf = add_same(module, "leaf_add", i64, 2);
        MirParam cparam = {"x", i64, 0};
        MirFunction* clobber = mir_module_add_function(module, "host_clobber", mir_type_void(module), &cparam, 1);
        MirBlock* entry = mir_function_add_block(leaf, "entry");
        MirBuilder nb;
        MirValueId sum;
        MirValueId one;
        clobber->is_extern = true;
        mir_builder_init(&nb, module, leaf);
        mir_builder_set_block(&nb, entry);
        sum = mir_build_add(&nb, leaf->params[0].value_id, leaf->params[1].value_id);
        one = sum;
        mir_build_call(&nb, "host_clobber", &one, 1, mir_type_void(module));
        mir_build_ret(&nb, sum);
    }
    mir_build_ret(&b, mir_build_const_int(&b, 0, i64));
    if (!emit_asm("abi_regs", module, 0, "call $host_clobber")) return;
    snprintf(obj, sizeof(obj), "%s/abi_regs_probe.o", CFG_OUT_DIR);
    CHECK(assemble(CFG_OUT_DIR "/abi_regs_stub.asm", obj) == 0);
    {
        char src[512], dst[512], gen[512], exe[512], outp[512], errp[512];
        uint64_t got = 0;
        snprintf(src, sizeof(src), "%s/abi_regs.asm", CFG_OUT_DIR);
        snprintf(dst, sizeof(dst), "%s/abi_regs_obs.asm", CFG_OUT_DIR);
        snprintf(gen, sizeof(gen), "%s/abi_regs_gen.o", CFG_OUT_DIR);
        snprintf(exe, sizeof(exe), "%s/abi_regs_obs%s", CFG_OUT_DIR, EXE_SUFFIX);
        snprintf(outp, sizeof(outp), "%s/abi_regs.out", CFG_OUT_DIR);
        snprintf(errp, sizeof(errp), "%s/abi_regs.err", CFG_OUT_DIR);
        CHECK(rewrite_symbol(src, dst, "casprix_unused_entry"));
        CHECK(assemble(dst, gen) == 0);
        snprintf(extras, sizeof(extras), "\"%s/abi_regs_main.c\" \"%s/abi_host.c\" \"%s\" ",
                 CFG_OUT_DIR, CFG_OUT_DIR, obj);
        CHECK(link_line(gen, extras, exe) == 0);
        CHECK(observe_hex(exe, outp, errp, &got) == 0 && got == 42);
    }
}

static void build_rec(MirModule* module, MirFunction* fn, MirType* type,
                      int64_t limit, int base_is_param, int64_t base_const,
                      int two_calls, int plus_one) {
    MirBlock* entry = mir_function_add_block(fn, "entry");
    MirBlock* base = mir_function_add_block(fn, "base");
    MirBlock* rec = mir_function_add_block(fn, "rec");
    MirBuilder b;
    MirValueId arg;
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, entry);
    mir_build_condbr(&b, mir_build_cmp_le(&b, fn->params[0].value_id,
                                          mir_build_const_int(&b, limit, type)),
                     base, rec);
    mir_builder_set_block(&b, base);
    if (base_is_param) mir_build_ret(&b, fn->params[0].value_id);
    else mir_build_ret(&b, mir_build_const_int(&b, base_const, type));
    mir_builder_set_block(&b, rec);
    arg = mir_build_sub(&b, fn->params[0].value_id, mir_build_const_int(&b, 1, type));
    if (two_calls) {
        MirValueId arg2 = mir_build_sub(&b, fn->params[0].value_id,
                                        mir_build_const_int(&b, 2, type));
        MirValueId left = mir_build_call(&b, fn->name, &arg, 1, type);
        MirValueId right = mir_build_call(&b, fn->name, &arg2, 1, type);
        mir_build_ret(&b, mir_build_add(&b, left, right));
    } else if (plus_one) {
        MirValueId called = mir_build_call(&b, fn->name, &arg, 1, type);
        mir_build_ret(&b, mir_build_add(&b, called, mir_build_const_int(&b, 1, type)));
    } else {
        MirValueId called = mir_build_call(&b, fn->name, &arg, 1, type);
        mir_build_ret(&b, mir_build_mul(&b, fn->params[0].value_id, called));
    }
}

static void check_rec(const char* name, uint64_t expect, const char* needle, int opt,
                      void (*build)(MirModule*, MirType*, MirBuilder*)) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    char label[64];
    build(module, i64, &b);
    snprintf(label, sizeof(label), "%s_o%d", name, opt);
    if (!emit_asm(label, module, opt, opt ? NULL : needle)) return;
    CHECK(link_observe(label, NULL, expect, "casprix_result"));
}

static void build_fact(MirModule* module, MirType* i64, MirBuilder* mainb) {
    MirFunction* fn = add_same(module, "fact", i64, 1);
    MirValueId args[3];
    MirValueId sum;
    build_rec(module, fn, i64, 1, 0, 1, 0, 0);
    args[0] = call_consts(mainb, "fact", i64, (int64_t[]){0}, 1);
    args[1] = call_consts(mainb, "fact", i64, (int64_t[]){1}, 1);
    args[2] = call_consts(mainb, "fact", i64, (int64_t[]){6}, 1);
    sum = mir_build_add(mainb, args[0], args[1]);
    mir_build_ret(mainb, mir_build_add(mainb, sum, args[2]));
}

static void build_fib(MirModule* module, MirType* i64, MirBuilder* mainb) {
    MirFunction* fn = add_same(module, "fib", i64, 1);
    MirValueId args[3];
    MirValueId sum;
    build_rec(module, fn, i64, 1, 1, 0, 1, 0);
    args[0] = call_consts(mainb, "fib", i64, (int64_t[]){0}, 1);
    args[1] = call_consts(mainb, "fib", i64, (int64_t[]){1}, 1);
    args[2] = call_consts(mainb, "fib", i64, (int64_t[]){10}, 1);
    sum = mir_build_add(mainb, args[0], args[1]);
    mir_build_ret(mainb, mir_build_add(mainb, sum, args[2]));
}

static void build_accum(MirModule* module, MirType* i64, MirBuilder* mainb) {
    MirFunction* fn = add_same(module, "accum", i64, 1);
    MirBlock* entry = mir_function_add_block(fn, "entry");
    MirBlock* base = mir_function_add_block(fn, "base");
    MirBlock* rec = mir_function_add_block(fn, "rec");
    MirBuilder b;
    MirValueId arg;
    MirValueId called;
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, entry);
    mir_build_condbr(&b, mir_build_cmp_le(&b, fn->params[0].value_id,
                                          mir_build_const_int(&b, 0, i64)),
                     base, rec);
    mir_builder_set_block(&b, base);
    mir_build_ret(&b, mir_build_const_int(&b, 0, i64));
    mir_builder_set_block(&b, rec);
    arg = mir_build_sub(&b, fn->params[0].value_id, mir_build_const_int(&b, 1, i64));
    called = mir_build_call(&b, "accum", &arg, 1, i64);
    mir_build_ret(&b, mir_build_add(&b, fn->params[0].value_id, called));
    mir_build_ret(mainb, call_consts(mainb, "accum", i64, (int64_t[]){10}, 1));
}

static void build_down(MirModule* module, MirType* i64, MirBuilder* mainb) {
    MirFunction* fn = add_same(module, "down", i64, 1);
    build_rec(module, fn, i64, 0, 0, 0, 0, 1);
    mir_build_ret(mainb, call_consts(mainb, "down", i64, (int64_t[]){8}, 1));
}

static void build_mutual(MirModule* module, MirType* i64, MirBuilder* mainb) {
    MirFunction* ping = add_same(module, "ping", i64, 1);
    MirFunction* pong = add_same(module, "pong", i64, 1);
    MirFunction* pair[2] = {ping, pong};
    const char* other[2] = {"pong", "ping"};
    int i;
    for (i = 0; i < 2; i++) {
        MirBlock* entry = mir_function_add_block(pair[i], "entry");
        MirBlock* base = mir_function_add_block(pair[i], "base");
        MirBlock* rec = mir_function_add_block(pair[i], "rec");
        MirBuilder b;
        MirValueId arg;
        MirValueId called;
        mir_builder_init(&b, module, pair[i]);
        mir_builder_set_block(&b, entry);
        mir_build_condbr(&b, mir_build_cmp_le(&b, pair[i]->params[0].value_id,
                                              mir_build_const_int(&b, 0, i64)),
                         base, rec);
        mir_builder_set_block(&b, base);
        mir_build_ret(&b, mir_build_const_int(&b, 0, i64));
        mir_builder_set_block(&b, rec);
        arg = mir_build_sub(&b, pair[i]->params[0].value_id,
                            mir_build_const_int(&b, 1, i64));
        called = mir_build_call(&b, other[i], &arg, 1, i64);
        mir_build_ret(&b, mir_build_add(&b, called, mir_build_const_int(&b, 1, i64)));
    }
    mir_build_ret(mainb, call_consts(mainb, "ping", i64, (int64_t[]){6}, 1));
}

static void build_rec8(MirModule* module, MirType* i64, MirBuilder* mainb) {
    MirType* i8 = mir_type_i8(module);
    MirParam param = {"n", i8, 0};
    MirFunction* fn = mir_module_add_function(module, "rec8", i8, &param, 1);
    MirValueId args[3];
    MirValueId sum;
    build_rec(module, fn, i8, 0, 0, 0, 0, 1);
    args[0] = mir_build_sext(mainb, call_consts(mainb, "rec8", i8, (int64_t[]){0}, 1), i64);
    args[1] = mir_build_sext(mainb, call_consts(mainb, "rec8", i8, (int64_t[]){1}, 1), i64);
    args[2] = mir_build_sext(mainb, call_consts(mainb, "rec8", i8, (int64_t[]){5}, 1), i64);
    sum = mir_build_add(mainb, args[0], args[1]);
    mir_build_ret(mainb, mir_build_add(mainb, sum, args[2]));
}

static void test_recursion(void) {
    int opt;
    for (opt = 0; opt <= 2; opt += 2) {
        check_rec("fact", 722, "call fact", opt, build_fact);
        check_rec("fib", 56, "call fib", opt, build_fib);
        check_rec("accum", 55, "call accum", opt, build_accum);
        check_rec("down", 8, "call down", opt, build_down);
        check_rec("mutual", 6, "call pong", opt, build_mutual);
        check_rec("rec8", 6, "call rec8", opt, build_rec8);
    }
}

static MirFunction* find_main_fn(MirModule* module) {
    for (MirFunction* func = module ? module->func_list : NULL; func; func = func->next_func) {
        if (func->name && strcmp(func->name, "main") == 0) return func;
    }
    return NULL;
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

static MirModule* abi_frame_zero(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    MirFunction* zero = add_same(module, "zero", mir_type_void(module), 0);
    MirBlock* entry = mir_function_add_block(zero, "entry");
    MirBuilder zb;
    mir_builder_init(&zb, module, zero);
    mir_builder_set_block(&zb, entry);
    mir_build_ret_void(&zb);
    mir_build_call(&b, "zero", NULL, 0, mir_type_void(module));
    mir_build_ret(&b, mir_build_const_int(&b, 7, i64));
    return module;
}

static MirModule* abi_frame_ten(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    int64_t seq[10];
    int i;
    emit_mix_fn(module, "fold10", i64, 10, 0);
    for (i = 0; i < 10; i++) seq[i] = 1;
    mir_build_ret(&b, call_consts(&b, "fold10", i64, seq, 10));
    return module;
}

static MirModule* abi_frame_fail(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    MirFunction* zero = add_same(module, "zero", mir_type_void(module), 0);
    MirBlock* entry = mir_function_add_block(zero, "entry");
    MirBlock* bad;
    MirBlock* ok;
    MirBuilder zb;
    MirFunction* divfn;
    mir_builder_init(&zb, module, zero);
    mir_builder_set_block(&zb, entry);
    mir_build_ret_void(&zb);
    divfn = b.func;
    bad = mir_function_add_block(divfn, "bad");
    ok = mir_function_add_block(divfn, "ok");
    mir_build_condbr(&b, mir_build_const_bool(&b, false), bad, ok);
    mir_builder_set_block(&b, bad);
    mir_build_ret(&b, mir_build_div(&b, mir_build_const_int(&b, 1, i64),
                                    mir_build_const_int(&b, 0, i64)));
    mir_builder_set_block(&b, ok);
    mir_build_call(&b, "zero", NULL, 0, mir_type_void(module));
    mir_build_ret(&b, mir_build_const_int(&b, 7, i64));
    return module;
}

static int frame_fits_bytes(MirModule* (*build)(void), int n) {
    MirModule* module = build();
    MirFunction* func = find_main_fn(module);
    size_t raw = 0;
    size_t frame = 0;
    int ok;
    if (n > 0) prepend_u8_array(module, func, n);
    ok = func && mir_x86_64_direct_local_end(func, &raw) &&
         mir_x86_64_direct_compute_frame_with_outgoing(
             raw, mir_x86_64_direct_outgoing_bytes(func), &frame);
    mir_module_destroy(module);
    return ok;
}

static int largest_fitting_bytes(MirModule* (*build)(void)) {
    int lo = 1;
    int hi = 2 * (int)MIR_X86_64_DIRECT_FRAME_LIMIT;
    int best = 0;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (frame_fits_bytes(build, mid)) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return best;
}

static void test_call_marshal(void) {
    MirModule* module = mir_module_create("marshal");
    MirType* i64 = mir_type_i64(module);
    MirFunction* pack = add_same(module, "pack", i64, 4);
    MirFunction* mainf = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(pack, "entry");
    MirBuilder b;
    MirValueId acc, three, args[4], held[8], sum;
    int i;
    mir_builder_init(&b, module, pack);
    mir_builder_set_block(&b, entry);
    acc = mir_build_const_int(&b, 0, i64);
    three = mir_build_const_int(&b, 10, i64);
    for (i = 0; i < 4; i++) {
        acc = mir_build_mul(&b, acc, three);
        acc = mir_build_add(&b, acc, pack->params[i].value_id);
    }
    mir_build_ret(&b, acc);
    entry = mir_function_add_block(mainf, "entry");
    mir_builder_init(&b, module, mainf);
    mir_builder_set_block(&b, entry);
    args[0] = mir_build_const_int(&b, 11, i64);
    args[1] = mir_build_const_int(&b, 22, i64);
    args[2] = mir_build_const_int(&b, 33, i64);
    args[3] = mir_build_const_int(&b, 44, i64);
    for (i = 0; i < 8; i++)
        held[i] = mir_build_const_int(&b, 100 + i, i64);
    {
        MirValueId rev[4] = { args[3], args[2], args[1], args[0] };
        sum = mir_build_call(&b, "pack", rev, 4, i64);
    }
    for (i = 0; i < 8; i++)
        sum = mir_build_add(&b, sum, held[i]);
    mir_build_ret(&b, sum);
    /* pack folds as acc = acc*10 + arg: 44,33,22,11 -> 47531; plus 100..107. */
    if (emit_asm("abi_marshal", module, 0, "call pack"))
        CHECK(link_observe("abi_marshal", NULL, 48359, "casprix_result"));
}

static void test_frames(void) {
    const MirX86_64DirectAbi* abi = mir_x86_64_direct_host_abi();
    MirBuilder b;
    MirType* i64;
    MirModule* module;
    MirFunction* mainf;
    size_t outgoing;
    int fit;
    int i;

    module = abi_frame_zero();
    mainf = find_main_fn(module);
    outgoing = mir_x86_64_direct_outgoing_bytes(mainf);
    if (abi->shadow_bytes == 32) CHECK(outgoing == 32);
    else CHECK(outgoing == 0);
    mir_module_destroy(module);
    fit = largest_fitting_bytes(abi_frame_zero);
    CHECK(fit > 60000);
    module = abi_frame_zero();
    prepend_u8_array(module, find_main_fn(module), fit);
    printf("frame zero-arg boundary bytes=%d outgoing=%llu\n", fit, (unsigned long long)outgoing);
    if (emit_asm("abi_frame_ok", module, 0, NULL))
        CHECK(link_observe("abi_frame_ok", NULL, 7, "casprix_result"));

    module = abi_frame_zero();
    prepend_u8_array(module, find_main_fn(module), fit + 1);
    expect_reject("abi_frame_over", module, "guard-page");

    module = abi_frame_ten();
    mainf = find_main_fn(module);
    outgoing = mir_x86_64_direct_outgoing_bytes(mainf);
    if (abi->shadow_bytes == 32) CHECK(outgoing == 80);
    else CHECK(outgoing == 32);
    mir_module_destroy(module);
    fit = largest_fitting_bytes(abi_frame_ten);
    CHECK(fit > 60000);
    module = abi_frame_ten();
    prepend_u8_array(module, find_main_fn(module), fit);
    printf("frame ten-arg boundary bytes=%d outgoing=%llu\n", fit, (unsigned long long)outgoing);
    if (emit_asm("abi_frame10_ok", module, 0, HOST_STACK_ARG))
        CHECK(link_observe("abi_frame10_ok", NULL, 29524, "casprix_result"));

    module = abi_frame_ten();
    prepend_u8_array(module, find_main_fn(module), fit + 1);
    expect_reject("abi_frame10_over", module, "guard-page");

    module = abi_frame_fail();
    mainf = find_main_fn(module);
    outgoing = mir_x86_64_direct_outgoing_bytes(mainf);
    CHECK(outgoing == 48);
    mir_module_destroy(module);
    fit = largest_fitting_bytes(abi_frame_fail);
    CHECK(fit > 60000);
    module = abi_frame_fail();
    prepend_u8_array(module, find_main_fn(module), fit);
    printf("frame failure-call boundary bytes=%d outgoing=%llu\n", fit, (unsigned long long)outgoing);
    if (emit_asm("abi_frame_fail_ok", module, 0, NULL))
        CHECK(link_observe("abi_frame_fail_ok", NULL, 7, "casprix_result"));

    {
        MirParam* params = (MirParam*)calloc(8200, sizeof(MirParam));
        MirValueId* args = (MirValueId*)calloc(8200, sizeof(MirValueId));
        MirFunction* ext;
        MirValueId one;
        module = module_with_main(&i64, &b);
        for (i = 0; i < 8200; i++) {
            params[i].name = "a";
            params[i].type = i64;
        }
        ext = mir_module_add_function(module, "huge", i64, params, 8200);
        ext->is_extern = true;
        one = mir_build_const_int(&b, 1, i64);
        for (i = 0; i < 8200; i++) args[i] = one;
        mir_build_ret(&b, mir_build_call(&b, "huge", args, 8200, i64));
        expect_reject("abi_outgoing_over", module, "guard-page");
        free(params);
        free(args);
    }
}

static void test_rejections(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module;
    MirFunction* fn;
    MirParam param;
    MirValueId arg;

    module = module_with_main(&i64, &b);
    mir_build_ret(&b, mir_build_call(&b, "missing", NULL, 0, i64));
    expect_reject("abi_unknown", module, "unresolved");

    module = module_with_main(&i64, &b);
    fn = add_same(module, "add", i64, 2);
    {
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_ret(&nb, mir_build_add(&nb, fn->params[0].value_id, fn->params[1].value_id));
    }
    arg = mir_build_const_int(&b, 1, i64);
    mir_build_ret(&b, mir_build_call(&b, "add", &arg, 1, i64));
    expect_reject("abi_argc", module, "argument count");

    module = module_with_main(&i64, &b);
    fn = add_same(module, "add", i64, 1);
    {
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_ret(&nb, fn->params[0].value_id);
    }
    arg = mir_build_const_int(&b, 1, mir_type_i32(module));
    mir_build_ret(&b, mir_build_call(&b, "add", &arg, 1, i64));
    expect_reject("abi_type", module, "argument type");

    module = module_with_main(&i64, &b);
    fn = add_same(module, "add", i64, 0);
    {
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_ret(&nb, mir_build_const_int(&nb, 1, i64));
    }
    mir_build_ret(&b, mir_build_call(&b, "add", NULL, 0, mir_type_i32(module)));
    expect_reject("abi_result", module, "call result type");

    module = module_with_main(&i64, &b);
    fn = add_same(module, "v", mir_type_void(module), 0);
    {
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_ret_void(&nb);
    }
    mir_build_ret(&b, mir_build_call(&b, "v", NULL, 0, i64));
    expect_reject("abi_void_result", module, "void call");

    module = mir_module_create("float");
    i64 = mir_type_i64(module);
    param.name = "a";
    param.type = mir_type_f64(module);
    param.value_id = 0;
    fn = mir_module_add_function(module, "bad", i64, &param, 1);
    fn->is_extern = true;
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("abi_extern_float", module, "scalar");

    module = module_with_main(&i64, &b);
    arg = mir_build_const_int(&b, 1, i64);
    mir_build_ret(&b, mir_build_call_indirect(&b, arg, NULL, 0, i64));
    expect_reject("abi_indirect", module, "call");

    module = mir_module_create("dup");
    i64 = mir_type_i64(module);
    fn = mir_module_add_function(module, "add", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    fn = mir_module_add_function(module, "add", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("abi_dup", module, "duplicate");

    module = module_with_main(&i64, &b);
    fn = add_same(module, "bad", i64, 2);
    fn->params[1].value_id = fn->params[0].value_id;
    {
        MirBlock* entry = mir_function_add_block(fn, "entry");
        MirBuilder nb;
        mir_builder_init(&nb, module, fn);
        mir_builder_set_block(&nb, entry);
        mir_build_ret(&nb, fn->params[0].value_id);
    }
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("abi_param_id", module, "distinct SSA");

    module = module_with_main(&i64, &b);
    (void)mir_build_obj_alloc(&b, "$var", 16);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("abi_managed", module, "managed object allocation");

    module = module_with_main(&i64, &b);
    param.name = "p";
    param.type = mir_type_ptr(module, mir_type_f64(module));
    param.value_id = 0;
    fn = mir_module_add_function(module, "take", i64, &param, 1);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("abi_ptr_param", module, "scalar or pointer");

    module = mir_module_create("ptrret");
    i64 = mir_type_i64(module);
    fn = mir_module_add_function(module, "main", mir_type_ptr(module, mir_type_f64(module)), NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("abi_ptr_ret", module, "scalar or pointer");
}

static void test_lifecycle(void) {
    int i;
    char ok_path[512];
    char bad_path[512];
    snprintf(ok_path, sizeof(ok_path), "%s/abi_life_ok.asm", CFG_OUT_DIR);
    snprintf(bad_path, sizeof(bad_path), "%s/abi_life_bad.asm", CFG_OUT_DIR);
    for (i = 0; i < 100; i++) {
        MirModule* module = mir_module_create("life");
        MirType* i64 = mir_type_i64(module);
        MirFunction* add = add_same(module, "add", i64, 2);
        MirFunction* mainf = mir_module_add_function(module, "main", i64, NULL, 0);
        MirBlock* entry = mir_function_add_block(add, "entry");
        MirBuilder b;
        MirValueId args[2];
        FILE* diag = tmpfile();
        mir_builder_init(&b, module, add);
        mir_builder_set_block(&b, entry);
        mir_build_ret(&b, mir_build_add(&b, add->params[0].value_id, add->params[1].value_id));
        entry = mir_function_add_block(mainf, "entry");
        mir_builder_init(&b, module, mainf);
        mir_builder_set_block(&b, entry);
        args[0] = mir_build_const_int(&b, 20, i64);
        args[1] = mir_build_const_int(&b, 22, i64);
        mir_build_ret(&b, mir_build_call(&b, "add", args, 2, i64));
        CHECK(mir_x86_64_direct_emit(module, ok_path, diag));
        if (diag) fclose(diag);
        mir_module_destroy(module);
    }
    {
        FILE* existing = fopen(bad_path, "wb");
        CHECK(existing != NULL);
        if (existing) { fputs("sentinel-must-remain", existing); fclose(existing); }
    }
    for (i = 0; i < 100; i++) {
        MirModule* module = mir_module_create("life-bad");
        MirType* i64 = mir_type_i64(module);
        MirType* i32 = mir_type_i32(module);
        MirFunction* add = add_same(module, "add", i64, 1);
        MirFunction* mainf = mir_module_add_function(module, "main", i64, NULL, 0);
        MirBlock* entry = mir_function_add_block(add, "entry");
        MirBuilder b;
        MirValueId arg;
        FILE* diag = tmpfile();
        mir_builder_init(&b, module, add);
        mir_builder_set_block(&b, entry);
        mir_build_ret(&b, add->params[0].value_id);
        entry = mir_function_add_block(mainf, "entry");
        mir_builder_init(&b, module, mainf);
        mir_builder_set_block(&b, entry);
        arg = mir_build_const_int(&b, 1, i32);
        mir_build_ret(&b, mir_build_call(&b, "add", &arg, 1, i64));
        CHECK(!mir_x86_64_direct_emit(module, bad_path, diag));
        if (diag) fclose(diag);
        mir_module_destroy(module);
        i64 = NULL;
        i32 = NULL;
    }
    {
        char* text = read_text(bad_path);
        CHECK(text && strcmp(text, "sentinel-must-remain") == 0);
        free(text);
        text = read_text(ok_path);
        CHECK(text && strstr(text, "global main") && strstr(text, "call add"));
        free(text);
    }
}

int main(void) {
    make_dir(CFG_OUT_DIR);
    test_oracles();
    if (!write_host_objects()) {
        fprintf(stderr, "FAIL unable to write ABI support files\n");
        return 1;
    }
    test_argument_counts();
    test_host_interop();
    test_alignment_and_registers();
    test_recursion();
    test_call_marshal();
    test_frames();
    test_rejections();
    test_lifecycle();
    printf("direct abi tests: %d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
