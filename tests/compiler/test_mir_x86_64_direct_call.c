/* Direct MIR x86-64 function calls, parameters, and host ABI.
 * Values are observed through a test-only wrapper. Expected bits are the
 * language contract for these constructed modules, not another backend.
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
    char cmd[2400];
    snprintf(cmd, sizeof(cmd), "\"%s\" -no-pie %s\"%s\" -o \"%s\"",
             CC_EXE, extra ? extra : "", obj, exe_path);
#ifdef _WIN32
    return win_run(CC_EXE, cmd);
#else
    return command_status(cmd);
#endif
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

static int ensure_support_files(void) {
    char path[512];
    FILE* file;
    snprintf(path, sizeof(path), "%s/call_observe.c", CFG_OUT_DIR);
    file = fopen(path, "wb");
    if (!file) return 0;
    fputs("#include <stdio.h>\n#include <stdint.h>\n"
          "extern uint64_t casprix_result(void);\n"
          "int main(void) {\n"
          "    unsigned long long v = (unsigned long long)casprix_result();\n"
          "    printf(\"%016llx\\n\", v);\n"
          "    return 0;\n}\n", file);
    fclose(file);
    snprintf(path, sizeof(path), "%s/call_extern_add.c", CFG_OUT_DIR);
    file = fopen(path, "wb");
    if (!file) return 0;
    fputs("long long casprix_direct_add(long long a, long long b) {\n"
          "    return a + b;\n}\n", file);
    fclose(file);
    return 1;
}

static int observe(const char* name, const char* extra_src, uint64_t* out_bits) {
    char asm_path[512], wrap_path[512], obj_path[512], exe_path[512];
    char extra[1100], out_path[512], err_path[512];
    char* text;
    int rc;
    snprintf(asm_path, sizeof(asm_path), "%s/%s.asm", CFG_OUT_DIR, name);
    snprintf(wrap_path, sizeof(wrap_path), "%s/%s_obs.asm", CFG_OUT_DIR, name);
    snprintf(obj_path, sizeof(obj_path), "%s/%s_obs.o", CFG_OUT_DIR, name);
    snprintf(exe_path, sizeof(exe_path), "%s/%s_obs%s", CFG_OUT_DIR, name, EXE_SUFFIX);
    snprintf(out_path, sizeof(out_path), "%s/%s_obs.out", CFG_OUT_DIR, name);
    snprintf(err_path, sizeof(err_path), "%s/%s_obs.err", CFG_OUT_DIR, name);
    if (!rewrite_entry(asm_path, wrap_path)) return -1;
    rc = assemble(wrap_path, obj_path);
    if (rc != 0) return -2;
    snprintf(extra, sizeof(extra), "\"%s/call_observe.c\" %s%s%s",
             CFG_OUT_DIR,
             extra_src ? "\"" : "",
             extra_src ? extra_src : "",
             extra_src ? "\" " : "");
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

static int frames_aligned(const char* asm_text) {
    const char* p = asm_text;
    while ((p = strstr(p, "sub rsp, ")) != NULL) {
        unsigned long n = strtoul(p + 9, NULL, 10);
        if (n == 0 || (n % 16u) != 0) return 0;
        p += 9;
    }
    return 1;
}

static void optimize(MirModule* module) {
    MirOptStats stats;
    memset(&stats, 0, sizeof(stats));
    mir_optimize_module(module, MIR_OPT_STANDARD, &stats);
}

static MirFunction* add_params(MirModule* module, const char* name, MirType* ret,
                               MirType** types, const char** names, int n) {
    MirParam params[8];
    int i;
    if (n > 8) return NULL;
    for (i = 0; i < n; i++) {
        params[i].name = names[i];
        params[i].type = types[i];
        params[i].value_id = 0;
    }
    return mir_module_add_function(module, name, ret, n ? params : NULL, n);
}

static void check_module(const char* name, MirModule* module, uint64_t expect,
                         const char* needle, const char* extra_src, int opt) {
    char asm_path[512];
    char* asm_text;
    FILE* diag = tmpfile();
    uint64_t got = 0;
    int orc;
    if (opt) optimize(module);
    snprintf(asm_path, sizeof(asm_path), "%s/%s.asm", CFG_OUT_DIR, name);
    CHECK(mir_verify_module(module, diag) == 0);
    CHECK(mir_x86_64_direct_emit(module, asm_path, diag));
    asm_text = read_text(asm_path);
    CHECK(asm_text && strstr(asm_text, "global main"));
    CHECK(asm_text && strstr(asm_text, "\nmain:"));
    CHECK(asm_text && frames_aligned(asm_text));
    if (needle) CHECK(asm_text && strstr(asm_text, needle));
    orc = observe(name, extra_src, &got);
    if (orc != 0 || got != expect) {
        fprintf(stderr, "FAIL %s opt=%d observe=%d got 0x%016llx expected 0x%016llx\n",
                name, opt, orc, (unsigned long long)got, (unsigned long long)expect);
        failures++;
    } else {
        passes++;
    }
    free(asm_text);
    if (diag) fclose(diag);
    mir_module_destroy(module);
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
    CHECK(after && strstr(after, needle));
    free(text);
    free(after);
    if (diag) fclose(diag);
    mir_module_destroy(module);
}

static MirModule* module_with_main(const char* name, MirType** i64_out, MirBuilder* b) {
    MirModule* module = mir_module_create(name);
    MirType* i64 = mir_type_i64(module);
    MirFunction* mainf = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(mainf, "entry");
    mir_builder_init(b, module, mainf);
    mir_builder_set_block(b, entry);
    *i64_out = i64;
    return module;
}

static void test_add_and_reuse(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main("add", &i64, &b);
    MirType* types[2] = { i64, i64 };
    const char* names[2] = { "a", "b" };
    MirFunction* add = add_params(module, "add", i64, types, names, 2);
    MirBlock* entry = mir_function_add_block(add, "entry");
    MirBuilder cb;
    MirValueId args[2];
    MirValueId first;
    mir_builder_init(&cb, module, add);
    mir_builder_set_block(&cb, entry);
    mir_build_ret(&cb, mir_build_add(&cb, add->params[0].value_id, add->params[1].value_id));
    args[0] = mir_build_const_int(&b, 20, i64);
    args[1] = mir_build_const_int(&b, 22, i64);
    first = mir_build_call(&b, "add", args, 2, i64);
    args[0] = first;
    args[1] = mir_build_const_int(&b, 0, i64);
    mir_build_ret(&b, mir_build_call(&b, "add", args, 2, i64));
    check_module("call_add", module, 42, HOST_ARG0, NULL, 0);
    module = module_with_main("add", &i64, &b);
    types[0] = types[1] = i64;
    add = add_params(module, "add", i64, types, names, 2);
    entry = mir_function_add_block(add, "entry");
    mir_builder_init(&cb, module, add);
    mir_builder_set_block(&cb, entry);
    mir_build_ret(&cb, mir_build_add(&cb, add->params[0].value_id, add->params[1].value_id));
    args[0] = mir_build_const_int(&b, 21, i64);
    args[1] = args[0];
    mir_build_ret(&b, mir_build_call(&b, "add", args, 2, i64));
    check_module("call_same", module, 42, "call add", NULL, 0);
}

static void test_nested_and_forward(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main("nest", &i64, &b);
    MirType* types[3] = { i64, i64, i64 };
    const char* names[3] = { "a", "b", "c" };
    MirFunction* add3 = add_params(module, "add3", i64, types, names, 3);
    MirFunction* add;
    MirBlock* entry;
    MirBuilder cb;
    MirValueId args[3];
    MirValueId inner[2];
    types[2] = NULL;
    add = add_params(module, "add", i64, types, names, 2);
    entry = mir_function_add_block(add, "entry");
    mir_builder_init(&cb, module, add);
    mir_builder_set_block(&cb, entry);
    mir_build_ret(&cb, mir_build_add(&cb, add->params[0].value_id, add->params[1].value_id));
    entry = mir_function_add_block(add3, "entry");
    mir_builder_init(&cb, module, add3);
    mir_builder_set_block(&cb, entry);
    inner[0] = add3->params[0].value_id;
    inner[1] = add3->params[1].value_id;
    args[0] = mir_build_call(&cb, "add", inner, 2, i64);
    args[1] = add3->params[2].value_id;
    mir_build_ret(&cb, mir_build_call(&cb, "add", args, 2, i64));
    args[0] = mir_build_const_int(&b, 10, i64);
    args[1] = mir_build_const_int(&b, 20, i64);
    args[2] = mir_build_const_int(&b, 12, i64);
    mir_build_ret(&b, mir_build_call(&b, "add3", args, 3, i64));
    check_module("call_nested", module, 42, "call add", NULL, 0);
}

static void test_fact(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main("fact", &i64, &b);
    MirType* types[1] = { i64 };
    const char* names[1] = { "n" };
    MirFunction* fact = add_params(module, "fact", i64, types, names, 1);
    MirBlock* entry = mir_function_add_block(fact, "entry");
    MirBlock* base = mir_function_add_block(fact, "base");
    MirBlock* rec = mir_function_add_block(fact, "rec");
    MirBuilder cb;
    MirValueId arg;
    mir_builder_init(&cb, module, fact);
    mir_builder_set_block(&cb, entry);
    mir_build_condbr(&cb,
                     mir_build_cmp_le(&cb, fact->params[0].value_id,
                                      mir_build_const_int(&cb, 1, i64)),
                     base, rec);
    mir_builder_set_block(&cb, base);
    mir_build_ret(&cb, mir_build_const_int(&cb, 1, i64));
    mir_builder_set_block(&cb, rec);
    arg = mir_build_sub(&cb, fact->params[0].value_id, mir_build_const_int(&cb, 1, i64));
    mir_build_ret(&cb, mir_build_mul(&cb, fact->params[0].value_id,
                                     mir_build_call(&cb, "fact", &arg, 1, i64)));
    arg = mir_build_const_int(&b, 5, i64);
    mir_build_ret(&b, mir_build_call(&b, "fact", &arg, 1, i64));
    check_module("call_fact", module, 120, "call fact", NULL, 0);
    module = module_with_main("fact", &i64, &b);
    types[0] = i64;
    fact = add_params(module, "fact", i64, types, names, 1);
    entry = mir_function_add_block(fact, "entry");
    base = mir_function_add_block(fact, "base");
    rec = mir_function_add_block(fact, "rec");
    mir_builder_init(&cb, module, fact);
    mir_builder_set_block(&cb, entry);
    mir_build_condbr(&cb,
                     mir_build_cmp_le(&cb, fact->params[0].value_id,
                                      mir_build_const_int(&cb, 1, i64)),
                     base, rec);
    mir_builder_set_block(&cb, base);
    mir_build_ret(&cb, mir_build_const_int(&cb, 1, i64));
    mir_builder_set_block(&cb, rec);
    arg = mir_build_sub(&cb, fact->params[0].value_id, mir_build_const_int(&cb, 1, i64));
    mir_build_ret(&cb, mir_build_mul(&cb, fact->params[0].value_id,
                                     mir_build_call(&cb, "fact", &arg, 1, i64)));
    arg = mir_build_const_int(&b, 5, i64);
    mir_build_ret(&b, mir_build_call(&b, "fact", &arg, 1, i64));
    check_module("call_fact_o2", module, 120, NULL, NULL, 1);
}

static void test_eight_args(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main("sum8", &i64, &b);
    MirType* types[8];
    const char* names[8] = { "a", "b", "c", "d", "e", "f", "g", "h" };
    MirFunction* sum;
    MirBlock* entry;
    MirBuilder cb;
    MirValueId acc;
    MirValueId args[8];
    int i;
    for (i = 0; i < 8; i++) types[i] = i64;
    sum = add_params(module, "sum8", i64, types, names, 8);
    entry = mir_function_add_block(sum, "entry");
    mir_builder_init(&cb, module, sum);
    mir_builder_set_block(&cb, entry);
    acc = sum->params[0].value_id;
    for (i = 1; i < 8; i++)
        acc = mir_build_add(&cb, acc, sum->params[i].value_id);
    mir_build_ret(&cb, acc);
    for (i = 0; i < 8; i++) args[i] = mir_build_const_int(&b, i + 1, i64);
    mir_build_ret(&b, mir_build_call(&b, "sum8", args, 8, i64));
    check_module("call_sum8", module, 36, HOST_STACK_ARG, NULL, 0);
}

static MirType* narrow_type(MirModule* module, int kind) {
    switch (kind) {
        case 0: return mir_type_i8(module);
        case 1: return mir_type_u8(module);
        case 2: return mir_type_i16(module);
        case 3: return mir_type_u16(module);
        case 4: return mir_type_i32(module);
        case 5: return mir_type_u32(module);
        default: return mir_type_u64(module);
    }
}

/* The callee compares its parameter with the same constant. A wrong
 * sign or zero extension makes the 64-bit slot differ from the
 * canonical constant, so the comparison result is the spill check. */
static void test_param_eq(int kind, int64_t input, const char* name) {
    MirModule* module = mir_module_create(name);
    MirType* ty = narrow_type(module, kind);
    MirType* i64 = mir_type_i64(module);
    MirParam param = { "a", ty, 0 };
    MirFunction* fn = mir_module_add_function(module, "same", i64, &param, 1);
    MirBlock* entry = mir_function_add_block(fn, "entry");
    MirBlock* yes = mir_function_add_block(fn, "yes");
    MirBlock* no = mir_function_add_block(fn, "no");
    MirFunction* mainf;
    MirBuilder b, cb;
    MirValueId arg;
    mir_builder_init(&cb, module, fn);
    mir_builder_set_block(&cb, entry);
    mir_build_condbr(&cb,
                     mir_build_cmp_eq(&cb, fn->params[0].value_id,
                                      mir_build_const_int(&cb, input, ty)),
                     yes, no);
    mir_builder_set_block(&cb, yes);
    mir_build_ret(&cb, mir_build_const_int(&cb, 1, i64));
    mir_builder_set_block(&cb, no);
    mir_build_ret(&cb, mir_build_const_int(&cb, 0, i64));
    mainf = mir_module_add_function(module, "main", i64, NULL, 0);
    entry = mir_function_add_block(mainf, "entry");
    mir_builder_init(&b, module, mainf);
    mir_builder_set_block(&b, entry);
    arg = mir_build_const_int(&b, input, ty);
    mir_build_ret(&b, mir_build_call(&b, "same", &arg, 1, i64));
    check_module(name, module, 1, NULL, NULL, 0);
}

static void test_inc(int kind, int64_t input, uint64_t expect, const char* name) {
    MirModule* module = mir_module_create(name);
    MirType* ty = narrow_type(module, kind);
    MirType* i64 = mir_type_i64(module);
    MirParam param = { "a", ty, 0 };
    MirFunction* fn = mir_module_add_function(module, "inc", ty, &param, 1);
    MirBlock* entry = mir_function_add_block(fn, "entry");
    MirFunction* mainf;
    MirBuilder b, cb;
    MirValueId arg;
    MirValueId sum;
    int is_signed = kind == 0 || kind == 2 || kind == 4;
    mir_builder_init(&cb, module, fn);
    mir_builder_set_block(&cb, entry);
    mir_build_ret(&cb, mir_build_add(&cb, fn->params[0].value_id,
                                     mir_build_const_int(&cb, 1, ty)));
    mainf = mir_module_add_function(module, "main", i64, NULL, 0);
    entry = mir_function_add_block(mainf, "entry");
    mir_builder_init(&b, module, mainf);
    mir_builder_set_block(&b, entry);
    arg = mir_build_const_int(&b, input, ty);
    sum = mir_build_call(&b, "inc", &arg, 1, ty);
    mir_build_ret(&b, is_signed ? mir_build_sext(&b, sum, i64)
                                : mir_build_zext(&b, sum, i64));
    check_module(name, module, expect, NULL, NULL, 0);
}

static void test_bool_param(void) {
    MirModule* module = mir_module_create("boolp");
    MirType* i64 = mir_type_i64(module);
    MirType* boolean = mir_type_bool(module);
    MirType* types[1] = { boolean };
    const char* names[1] = { "flag" };
    MirFunction* pick = add_params(module, "pick", i64, types, names, 1);
    MirBlock* entry = mir_function_add_block(pick, "entry");
    MirBlock* yes = mir_function_add_block(pick, "yes");
    MirBlock* no = mir_function_add_block(pick, "no");
    MirBuilder b, cb;
    MirFunction* mainf;
    MirValueId arg;
    mir_builder_init(&cb, module, pick);
    mir_builder_set_block(&cb, entry);
    mir_build_condbr(&cb, pick->params[0].value_id, yes, no);
    mir_builder_set_block(&cb, yes);
    mir_build_ret(&cb, mir_build_const_int(&cb, 7, i64));
    mir_builder_set_block(&cb, no);
    mir_build_ret(&cb, mir_build_const_int(&cb, 9, i64));
    mainf = mir_module_add_function(module, "main", i64, NULL, 0);
    entry = mir_function_add_block(mainf, "entry");
    mir_builder_init(&b, module, mainf);
    mir_builder_set_block(&b, entry);
    arg = mir_build_const_bool(&b, true);
    mir_build_ret(&b, mir_build_call(&b, "pick", &arg, 1, i64));
    check_module("call_bool_true", module, 7, NULL, NULL, 0);

    module = mir_module_create("boolp");
    i64 = mir_type_i64(module);
    boolean = mir_type_bool(module);
    types[0] = boolean;
    pick = add_params(module, "pick", i64, types, names, 1);
    entry = mir_function_add_block(pick, "entry");
    yes = mir_function_add_block(pick, "yes");
    no = mir_function_add_block(pick, "no");
    mir_builder_init(&cb, module, pick);
    mir_builder_set_block(&cb, entry);
    mir_build_condbr(&cb, pick->params[0].value_id, yes, no);
    mir_builder_set_block(&cb, yes);
    mir_build_ret(&cb, mir_build_const_int(&cb, 7, i64));
    mir_builder_set_block(&cb, no);
    mir_build_ret(&cb, mir_build_const_int(&cb, 9, i64));
    mainf = mir_module_add_function(module, "main", i64, NULL, 0);
    entry = mir_function_add_block(mainf, "entry");
    mir_builder_init(&b, module, mainf);
    mir_builder_set_block(&b, entry);
    arg = mir_build_const_bool(&b, false);
    mir_build_ret(&b, mir_build_call(&b, "pick", &arg, 1, i64));
    check_module("call_bool_false", module, 9, NULL, NULL, 0);
}

static void test_void_and_extern(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main("void", &i64, &b);
    MirType* types[1] = { i64 };
    const char* names[1] = { "a" };
    MirFunction* sink = add_params(module, "sink", mir_type_void(module), types, names, 1);
    MirBlock* entry = mir_function_add_block(sink, "entry");
    MirBuilder cb;
    MirValueId arg;
    mir_builder_init(&cb, module, sink);
    mir_builder_set_block(&cb, entry);
    mir_build_ret_void(&cb);
    arg = mir_build_const_int(&b, 4, i64);
    (void)mir_build_call(&b, "sink", &arg, 1, mir_type_void(module));
    mir_build_ret(&b, mir_build_const_int(&b, 7, i64));
    check_module("call_void", module, 7, "call sink", NULL, 0);

    module = module_with_main("extern", &i64, &b);
    types[0] = i64;
    {
        MirType* both[2] = { i64, i64 };
        const char* both_names[2] = { "a", "b" };
        MirFunction* ext = add_params(module, "casprix_direct_add", i64, both, both_names, 2);
        MirValueId args[2];
        ext->is_extern = true;
        args[0] = mir_build_const_int(&b, 20, i64);
        args[1] = mir_build_const_int(&b, 22, i64);
        mir_build_ret(&b, mir_build_call(&b, "casprix_direct_add", args, 2, i64));
    }
    {
        char extra[512];
        snprintf(extra, sizeof(extra), "%s/call_extern_add.c", CFG_OUT_DIR);
        check_module("call_extern", module, 42, "extern casprix_direct_add", extra, 0);
    }
}

static void test_rejections(void) {
    MirModule* module;
    MirFunction* func;
    MirBuilder b;
    MirType* i64;
    MirParam param;
    MirValueId arg;

    module = mir_module_create("float");
    i64 = mir_type_i64(module);
    param.name = "a";
    param.type = mir_type_f64(module);
    param.value_id = 0;
    func = mir_module_add_function(module, "bad", i64, &param, 1);
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    func = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("rej_float_param", module, "scalar");

    module = mir_module_create("ptr");
    i64 = mir_type_i64(module);
    param.name = "a";
    /* Pointer-to-i64 is a supported parameter. Pointer-to-f64 is not. */
    param.type = mir_type_ptr(module, mir_type_f64(module));
    param.value_id = 0;
    func = mir_module_add_function(module, "bad", i64, &param, 1);
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    func = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("rej_ptr_param", module, "scalar");

    module = module_with_main("indirect", &i64, &b);
    arg = mir_build_const_int(&b, 1, i64);
    mir_build_ret(&b, mir_build_call_indirect(&b, arg, NULL, 0, i64));
    expect_reject("rej_indirect", module, "call");

    module = mir_module_create("dup");
    i64 = mir_type_i64(module);
    func = mir_module_add_function(module, "add", i64, NULL, 0);
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    func = mir_module_add_function(module, "add", i64, NULL, 0);
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    func = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("rej_dup", module, "duplicate");

    module = mir_module_create("sym");
    i64 = mir_type_i64(module);
    func = mir_module_add_function(module, "__casprix_user", i64, NULL, 0);
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    func = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("rej_symbol", module, "symbol");
}

static void test_inc_widths(void) {
    test_param_eq(0, 127, "call_i8_eq");
    test_param_eq(0, -1, "call_i8_neg");
    test_param_eq(1, 255, "call_u8_eq");
    test_param_eq(2, -2, "call_i16_eq");
    test_param_eq(3, 65535, "call_u16_eq");
    test_param_eq(4, (int64_t)(int32_t)0x80000000, "call_i32_eq");
    test_param_eq(5, (int64_t)(uint32_t)0x80000000u, "call_u32_eq");
    test_param_eq(6, (int64_t)(UINT64_C(1) << 63), "call_u64_eq");
    test_inc(0, 127, 0xffffffffffffff80ull, "call_i8_inc");
    test_inc(1, 255, 0, "call_u8_inc");
    test_inc(4, 2147483647, 0xffffffff80000000ull, "call_i32_inc");
    test_inc(5, (int64_t)0xffffffffu, 0, "call_u32_inc");
}

int main(void) {
    make_dir(CFG_OUT_DIR);
    if (!ensure_support_files()) {
        fprintf(stderr, "FAIL unable to write support files\n");
        return 1;
    }
    test_add_and_reuse();
    test_nested_and_forward();
    test_fact();
    test_eight_args();
    test_inc_widths();
    test_bool_param();
    test_void_and_extern();
    test_rejections();
    printf("direct call tests: %d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
