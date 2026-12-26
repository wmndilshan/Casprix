/* Direct-native memory: fixed stack objects, typed access, and pointers.
 * Expected values are calculated here. Host C is test-only.
 * MirType pointers are not reused after mir_module_destroy.
 */

#include "compiler/ir/mir.h"
#include "compiler/ir/mir_backend_caps.h"
#include "compiler/ir/mir_inline.h"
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

static int count_text(const char* text, const char* needle) {
    int n = 0;
    const char* p = text;
    size_t len;
    if (!text || !needle) return 0;
    len = strlen(needle);
    while ((p = strstr(p, needle)) != NULL) {
        n++;
        p += len;
    }
    return n;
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

static int emit_asm(const char* name, MirModule* module, int opt, const char* needle,
                    int lea_count) {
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
        !strstr(text, "\nmain:") || (needle && !strstr(text, needle)) ||
        (lea_count >= 0 && count_text(text, "lea rax, [rbp - ") != lea_count)) {
        fprintf(stderr, "FAIL emit %s ok=%d leas=%d needle=%s\n",
                name, ok, text ? count_text(text, "lea rax, [rbp - ") : -1,
                needle ? needle : "");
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

static int link_observe(const char* name, const char* extras, uint64_t expect) {
    char src[512], dst[512], obj[512], exe[512], outp[512], errp[512];
    char* text;
    uint64_t got = 0;
    int rc;
    snprintf(src, sizeof(src), "%s/%s.asm", CFG_OUT_DIR, name);
    snprintf(dst, sizeof(dst), "%s/%s_obs.asm", CFG_OUT_DIR, name);
    snprintf(obj, sizeof(obj), "%s/%s_obs.o", CFG_OUT_DIR, name);
    snprintf(exe, sizeof(exe), "%s/%s_obs%s", CFG_OUT_DIR, name, EXE_SUFFIX);
    snprintf(outp, sizeof(outp), "%s/%s_obs.out", CFG_OUT_DIR, name);
    snprintf(errp, sizeof(errp), "%s/%s_obs.err", CFG_OUT_DIR, name);
    if (!rewrite_symbol(src, dst, "casprix_result")) return 0;
    if (assemble(dst, obj) != 0) {
        fprintf(stderr, "FAIL assemble %s\n", name);
        return 0;
    }
    {
        char only[512];
        const char* use = extras;
        if (!use) {
            snprintf(only, sizeof(only), "\"%s/mem_observe.c\" ", CFG_OUT_DIR);
            use = only;
        }
        if (link_line(obj, use, exe) != 0) {
            fprintf(stderr, "FAIL link %s\n", name);
            return 0;
        }
    }
    rc = run_captured(exe, outp, errp);
    text = read_text(outp);
    if (rc != 0 || !text) {
        char* err = read_text(errp);
        fprintf(stderr, "observe %s rc=%d stdout=%s stderr=%s\n",
                name, rc, text ? text : "", err ? err : "");
        free(err);
        free(text);
        return 0;
    }
    got = strtoull(text, NULL, 16);
    free(text);
    if (got != expect) {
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
    if (!(after && needle && strstr(after, needle))) {
        fprintf(stderr, "FAIL reject %s needle=%s diag=%s\n",
                name, needle ? needle : "", after ? after : "");
        failures++;
    } else {
        passes++;
    }
    free(text);
    free(after);
    if (diag) fclose(diag);
    mir_module_destroy(module);
}

static MirModule* module_with_main(MirType** i64_out, MirBuilder* b) {
    MirModule* module = mir_module_create("mem");
    MirType* i64 = mir_type_i64(module);
    MirFunction* mainf = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(mainf, "entry");
    mir_builder_init(b, module, mainf);
    mir_builder_set_block(b, entry);
    *i64_out = i64;
    return module;
}

static MirValueId widen_to_i64(MirBuilder* b, MirValueId value, MirType* from, MirType* i64) {
    if (from->kind == MIR_TYPE_I64 || from->kind == MIR_TYPE_U64) return value;
    if (mir_type_is_unsigned(from)) return mir_build_zext(b, value, i64);
    return mir_build_sext(b, value, i64);
}

static MirValueId add_loaded(MirBuilder* b, MirValueId acc, MirValueId base, int index,
                             int64_t stored, MirType* elem, MirType* i64, int64_t* expect) {
    MirValueId ptr = mir_build_get_elem_ptr(b, base, mir_build_const_int(b, index, i64));
    MirValueId loaded = mir_build_load(b, ptr, elem);
    int64_t bits = stored;
    if (mir_type_is_unsigned(elem)) {
        if (mir_type_size(elem) == 1) bits = (int64_t)(uint8_t)stored;
        else if (mir_type_size(elem) == 2) bits = (int64_t)(uint16_t)stored;
        else if (mir_type_size(elem) == 4) bits = (int64_t)(uint32_t)stored;
    } else if (mir_type_size(elem) == 1) {
        bits = (int64_t)(int8_t)stored;
    } else if (mir_type_size(elem) == 2) {
        bits = (int64_t)(int16_t)stored;
    } else if (mir_type_size(elem) == 4) {
        bits = (int64_t)(int32_t)stored;
    }
    *expect += bits;
    return mir_build_add(b, acc, widen_to_i64(b, loaded, elem, i64));
}

static void store_elem(MirBuilder* b, MirValueId base, int index, int64_t value,
                       MirType* elem, MirType* i64) {
    MirValueId ptr = mir_build_get_elem_ptr(b, base, mir_build_const_int(b, index, i64));
    mir_build_store(b, ptr, mir_build_const_int(b, value, elem));
}

static MirValueId contrib_array(MirBuilder* b, MirValueId acc, MirType* elem, MirType* i64,
                                const int64_t* values, int n, int64_t* expect) {
    MirType* arr = mir_type_array(b->module, elem, n);
    MirValueId base = mir_build_alloca(b, arr);
    int i;
    for (i = 0; i < n; i++) store_elem(b, base, i, values[i], elem, i64);
    for (i = 0; i < n; i++) acc = add_loaded(b, acc, base, i, values[i], elem, i64, expect);
    return acc;
}

static void build_rec(MirModule* module, MirType* i64) {
    MirParam param;
    MirFunction* fn;
    MirBlock* entry;
    MirBlock* base;
    MirBlock* step;
    MirBuilder b;
    MirValueId slot;
    MirValueId loaded;
    param.name = "n";
    param.type = i64;
    param.value_id = 0;
    fn = mir_module_add_function(module, "rec", i64, &param, 1);
    entry = mir_function_add_block(fn, "entry");
    base = mir_function_add_block(fn, "base");
    step = mir_function_add_block(fn, "step");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, entry);
    slot = mir_build_alloca(&b, i64);
    mir_build_store(&b, slot, fn->params[0].value_id);
    mir_build_condbr(&b, mir_build_cmp_eq(&b, fn->params[0].value_id,
                                          mir_build_const_int(&b, 0, i64)),
                     base, step);
    mir_builder_set_block(&b, base);
    mir_build_ret(&b, mir_build_load(&b, slot, i64));
    mir_builder_set_block(&b, step);
    {
        MirValueId arg = mir_build_sub(&b, fn->params[0].value_id,
                                       mir_build_const_int(&b, 1, i64));
        MirValueId child = mir_build_call(&b, "rec", &arg, 1, i64);
        loaded = mir_build_load(&b, slot, i64);
        mir_build_ret(&b, mir_build_add(&b, loaded, child));
    }
}

static void build_poke(MirModule* module, MirType* i64) {
    MirType* ptr = mir_type_ptr(module, i64);
    MirType* voidt = mir_type_void(module);
    MirParam param;
    MirFunction* fn;
    MirBlock* entry;
    MirBuilder b;
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, "poke", voidt, &param, 1);
    entry = mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, entry);
    mir_build_store(&b, fn->params[0].value_id, mir_build_const_int(&b, 42, i64));
    mir_build_ret_void(&b);
}

static MirModule* build_ops(int64_t* expect_out, int* leas_out) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    MirType* i8 = mir_type_i8(module);
    MirType* u8 = mir_type_u8(module);
    MirType* i16 = mir_type_i16(module);
    MirType* u16 = mir_type_u16(module);
    MirType* i32 = mir_type_i32(module);
    MirType* u32 = mir_type_u32(module);
    MirType* u64 = mir_type_u64(module);
    MirValueId acc = mir_build_const_int(&b, 0, i64);
    int64_t expect = 0;
    int64_t v3[3];
    MirType* fields[3];
    MirType* wide_fields[2];
    MirType* pack;
    MirType* wide;
    MirValueId obj;
    MirValueId loop_obj;
    MirValueId branch_obj;
    MirValueId p0;
    MirValueId p1;
    MirValueId repeat_obj;
    MirValueId poke_obj;
    MirValueId u64_base = 0;
    MirBlock* header;
    MirBlock* body;
    MirBlock* exit_bb;
    MirBlock* taken;
    MirBlock* other;
    MirBlock* join;
    MirBlock* left;
    MirBlock* right;
    MirBlock* fail;
    int leas = 0;

    build_poke(module, i64);
    build_rec(module, i64);
    leas += 1;
    fail = mir_function_add_block(b.func, "fail");

    v3[0] = -1; v3[1] = 2; v3[2] = 3;
    acc = contrib_array(&b, acc, i8, i64, v3, 3, &expect); leas++;
    v3[0] = 255; v3[1] = 5; v3[2] = 6;
    acc = contrib_array(&b, acc, u8, i64, v3, 3, &expect); leas++;
    v3[0] = -2; v3[1] = 8; v3[2] = 9;
    acc = contrib_array(&b, acc, i16, i64, v3, 3, &expect); leas++;
    v3[0] = 65535; v3[1] = 11; v3[2] = 12;
    acc = contrib_array(&b, acc, u16, i64, v3, 3, &expect); leas++;
    v3[0] = -3; v3[1] = 14; v3[2] = 15;
    acc = contrib_array(&b, acc, i32, i64, v3, 3, &expect); leas++;
    v3[0] = 4000000000LL; v3[1] = 17; v3[2] = 18;
    acc = contrib_array(&b, acc, u32, i64, v3, 3, &expect); leas++;
    v3[0] = -4; v3[1] = 20; v3[2] = 21;
    acc = contrib_array(&b, acc, i64, i64, v3, 3, &expect); leas++;
    v3[0] = 22; v3[1] = 23; v3[2] = 24;
    u64_base = mir_build_alloca(&b, mir_type_array(module, u64, 3));
    leas++;
    store_elem(&b, u64_base, 0, v3[0], u64, i64);
    store_elem(&b, u64_base, 1, v3[1], u64, i64);
    store_elem(&b, u64_base, 2, v3[2], u64, i64);

    fields[0] = i8; fields[1] = i32; fields[2] = i16;
    pack = mir_type_struct(module, "pack", fields, 3);
    obj = mir_build_alloca(&b, pack); leas++;
    mir_build_store(&b, mir_build_get_field_ptr(&b, obj, 0), mir_build_const_int(&b, -5, i8));
    mir_build_store(&b, mir_build_get_field_ptr(&b, obj, 1), mir_build_const_int(&b, 100, i32));
    mir_build_store(&b, mir_build_get_field_ptr(&b, obj, 2), mir_build_const_int(&b, 7, i16));
    acc = mir_build_add(&b, acc, widen_to_i64(&b, mir_build_load(&b, mir_build_get_field_ptr(&b, obj, 0), i8), i8, i64));
    acc = mir_build_add(&b, acc, widen_to_i64(&b, mir_build_load(&b, mir_build_get_field_ptr(&b, obj, 1), i32), i32, i64));
    acc = mir_build_add(&b, acc, widen_to_i64(&b, mir_build_load(&b, mir_build_get_field_ptr(&b, obj, 2), i16), i16, i64));
    expect += (int64_t)(int8_t)-5 + 100 + 7;

    wide_fields[0] = i8; wide_fields[1] = i64;
    wide = mir_type_struct(module, "wide", wide_fields, 2);
    obj = mir_build_alloca(&b, wide); leas++;
    mir_build_store(&b, mir_build_get_field_ptr(&b, obj, 0), mir_build_const_int(&b, 1, i8));
    mir_build_store(&b, mir_build_get_field_ptr(&b, obj, 1), mir_build_const_int(&b, 2, i64));
    acc = mir_build_add(&b, acc, widen_to_i64(&b, mir_build_load(&b, mir_build_get_field_ptr(&b, obj, 0), i8), i8, i64));
    acc = mir_build_add(&b, acc, mir_build_load(&b, mir_build_get_field_ptr(&b, obj, 1), i64));
    expect += 1 + 2;

    loop_obj = mir_build_alloca(&b, mir_type_array(module, i64, 1)); leas++;
    branch_obj = mir_build_alloca(&b, mir_type_array(module, i64, 1)); leas++;
    p0 = mir_build_alloca(&b, i64); leas++;
    p1 = mir_build_alloca(&b, i64); leas++;
    repeat_obj = mir_build_alloca(&b, mir_type_array(module, i64, 1)); leas++;
    poke_obj = mir_build_alloca(&b, i64); leas++;
    store_elem(&b, loop_obj, 0, 0, i64, i64);
    {
        MirBlock* entry_bb = b.func->entry_block;
        MirValueId zero = mir_build_const_int(&b, 0, i64);
        MirValueId i;
        MirValueId next_i;
        header = mir_function_add_block(b.func, "loop.header");
        body = mir_function_add_block(b.func, "loop.body");
        exit_bb = mir_function_add_block(b.func, "loop.exit");
        mir_build_br(&b, header);
        mir_builder_set_block(&b, header);
        i = mir_build_phi(&b, i64);
        mir_build_condbr(&b, mir_build_cmp_lt(&b, i, mir_build_const_int(&b, 4, i64)), body, exit_bb);
        mir_builder_set_block(&b, body);
        {
            MirValueId cur = mir_build_load(&b, mir_build_get_elem_ptr(&b, loop_obj, mir_build_const_int(&b, 0, i64)), i64);
            MirValueId next = mir_build_add(&b, cur, mir_build_const_int(&b, 1, i64));
            mir_build_store(&b, mir_build_get_elem_ptr(&b, loop_obj, mir_build_const_int(&b, 0, i64)), next);
            next_i = mir_build_add(&b, i, mir_build_const_int(&b, 1, i64));
            mir_build_br(&b, header);
        }
        mir_phi_add_edge(header->first, entry_bb, zero);
        mir_phi_add_edge(header->first, body, next_i);
        mir_builder_set_block(&b, exit_bb);
        acc = mir_build_add(&b, acc, mir_build_load(&b, mir_build_get_elem_ptr(&b, loop_obj, mir_build_const_int(&b, 0, i64)), i64));
        expect += 4;
    }

    taken = mir_function_add_block(b.func, "br.taken");
    other = mir_function_add_block(b.func, "br.other");
    join = mir_function_add_block(b.func, "br.join");
    mir_build_condbr(&b, mir_build_const_bool(&b, true), taken, other);
    mir_builder_set_block(&b, taken);
    store_elem(&b, branch_obj, 0, 7, i64, i64);
    mir_build_br(&b, join);
    mir_builder_set_block(&b, other);
    store_elem(&b, branch_obj, 0, 9, i64, i64);
    mir_build_br(&b, join);
    mir_builder_set_block(&b, join);
    acc = mir_build_add(&b, acc, mir_build_load(&b, mir_build_get_elem_ptr(&b, branch_obj, mir_build_const_int(&b, 0, i64)), i64));
    expect += 7;

    mir_build_store(&b, p0, mir_build_const_int(&b, 1, i64));
    mir_build_store(&b, p1, mir_build_const_int(&b, 2, i64));
    left = mir_function_add_block(b.func, "phi.left");
    right = mir_function_add_block(b.func, "phi.right");
    join = mir_function_add_block(b.func, "phi.join");
    mir_build_condbr(&b, mir_build_const_bool(&b, false), left, right);
    mir_builder_set_block(&b, left);
    mir_build_br(&b, join);
    mir_builder_set_block(&b, right);
    mir_build_br(&b, join);
    mir_builder_set_block(&b, join);
    {
        MirValueId sel = mir_build_phi(&b, mir_type_ptr(module, i64));
        mir_phi_add_edge(join->first, left, p0);
        mir_phi_add_edge(join->first, right, p1);
        mir_build_store(&b, sel, mir_build_const_int(&b, 9, i64));
        acc = mir_build_add(&b, acc, mir_build_load(&b, p0, i64));
        acc = mir_build_add(&b, acc, mir_build_load(&b, p1, i64));
        expect += 1 + 9;
    }

    store_elem(&b, repeat_obj, 0, 1, i64, i64);
    store_elem(&b, repeat_obj, 0, 4, i64, i64);
    acc = add_loaded(&b, acc, repeat_obj, 0, 4, i64, i64, &expect);

    mir_build_store(&b, poke_obj, mir_build_const_int(&b, 1, i64));
    mir_build_call(&b, "poke", &poke_obj, 1, mir_type_void(module));
    acc = mir_build_add(&b, acc, mir_build_load(&b, poke_obj, i64));
    expect += 42;

    {
        MirValueId arg = mir_build_const_int(&b, 4, i64);
        acc = mir_build_add(&b, acc, mir_build_call(&b, "rec", &arg, 1, i64));
        expect += 10;
    }
    {
        int i;
        int64_t u64s[3] = { 22, 23, 24 };
        for (i = 0; i < 3; i++) {
            MirBlock* next = mir_function_add_block(b.func, "u64.ok");
            MirValueId loaded = mir_build_load(&b, mir_build_get_elem_ptr(&b, u64_base, mir_build_const_int(&b, i, i64)), u64);
            MirValueId ok = mir_build_cmp_eq(&b, loaded, mir_build_const_int(&b, u64s[i], u64));
            mir_build_condbr(&b, ok, next, fail);
            mir_builder_set_block(&b, next);
        }
        acc = mir_build_add(&b, acc, mir_build_const_int(&b, 22 + 23 + 24, i64));
        expect += 22 + 23 + 24;
    }
    mir_build_ret(&b, acc);
    mir_builder_set_block(&b, fail);
    mir_build_ret(&b, mir_build_const_int(&b, 0, i64));
    *expect_out = expect;
    *leas_out = leas;
    return module;
}

static MirModule* build_bool_prog(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    MirType* boolean = mir_type_bool(module);
    MirType* arr = mir_type_array(module, boolean, 3);
    MirValueId base = mir_build_alloca(&b, arr);
    MirBlock* c1 = mir_function_add_block(b.func, "c1");
    MirBlock* c2 = mir_function_add_block(b.func, "c2");
    MirBlock* good = mir_function_add_block(b.func, "good");
    MirBlock* bad = mir_function_add_block(b.func, "bad");
    MirValueId left, mid, right;
    mir_build_store(&b, mir_build_get_elem_ptr(&b, base, mir_build_const_int(&b, 0, i64)),
                    mir_build_const_bool(&b, false));
    mir_build_store(&b, mir_build_get_elem_ptr(&b, base, mir_build_const_int(&b, 1, i64)),
                    mir_build_const_bool(&b, true));
    mir_build_store(&b, mir_build_get_elem_ptr(&b, base, mir_build_const_int(&b, 1, i64)),
                    mir_build_const_bool(&b, false));
    mir_build_store(&b, mir_build_get_elem_ptr(&b, base, mir_build_const_int(&b, 2, i64)),
                    mir_build_const_bool(&b, true));
    left = mir_build_load(&b, mir_build_get_elem_ptr(&b, base, mir_build_const_int(&b, 0, i64)), boolean);
    mid = mir_build_load(&b, mir_build_get_elem_ptr(&b, base, mir_build_const_int(&b, 1, i64)), boolean);
    right = mir_build_load(&b, mir_build_get_elem_ptr(&b, base, mir_build_const_int(&b, 2, i64)), boolean);
    mir_build_condbr(&b, mir_build_cmp_eq(&b, left, mir_build_const_bool(&b, false)), c1, bad);
    mir_builder_set_block(&b, c1);
    mir_build_condbr(&b, mir_build_cmp_eq(&b, mid, mir_build_const_bool(&b, false)), c2, bad);
    mir_builder_set_block(&b, c2);
    mir_build_condbr(&b, mir_build_cmp_eq(&b, right, mir_build_const_bool(&b, true)), good, bad);
    mir_builder_set_block(&b, good);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    mir_builder_set_block(&b, bad);
    mir_build_ret(&b, mir_build_const_int(&b, 0, i64));
    return module;
}

static int write_host_files(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/mem_observe.c", CFG_OUT_DIR);
    if (!write_text(path,
        "#include <stdio.h>\n#include <stdint.h>\n"
        "extern uint64_t casprix_result(void);\n"
        "int main(void) {\n"
        "    printf(\"%016llx\\n\", (unsigned long long)casprix_result());\n"
        "    return 0;\n}\n"))
        return 0;
    snprintf(path, sizeof(path), "%s/mem_host.c", CFG_OUT_DIR);
    if (!write_text(path,
        "#include <stdio.h>\n#include <stdint.h>\n"
        "static unsigned char slot[8];\n"
        "unsigned char* host_slot(void) { return slot; }\n"
        "void host_fill(unsigned char* p) {\n"
        "    int i; for (i = 0; i < 16; i++) p[i] = (unsigned char)(0x41 + i);\n"
        "}\n"
        "extern void paint(unsigned char*) __asm__(\"paint.f\");\n"
        "extern unsigned long long digest(unsigned char*) __asm__(\"digest.f\");\n"
        "extern unsigned char* borrowed(void) __asm__(\"borrowed.f\");\n"
        "extern unsigned long long casprix_result(void);\n"
        "static void dump(const unsigned char* p, int n) {\n"
        "    int i; for (i = 0; i < n; i++) printf(\"%02x\", p[i]);\n"
        "    printf(\"\\n\");\n"
        "}\n"
        "int main(void) {\n"
        "    unsigned char buf[24];\n"
        "    unsigned char src[16];\n"
        "    unsigned char* back;\n"
        "    int i;\n"
        "    for (i = 0; i < 24; i++) buf[i] = 0xA5;\n"
        "    paint(buf);\n"
        "    dump(buf, 24);\n"
        "    for (i = 0; i < 16; i++) src[i] = (unsigned char)(0x30 + i);\n"
        "    dump(src, 16);\n"
        "    printf(\"%016llx\\n\", digest(src));\n"
        "    back = borrowed();\n"
        "    printf(\"%s %02x\\n\", back == slot ? \"PTR_OK\" : \"PTR_BAD\", slot[0]);\n"
        "    printf(\"%016llx\\n\", casprix_result());\n"
        "    return 0;\n}\n"))
        return 0;
    return 1;
}

static MirModule* build_host(uint64_t* sum_out) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    MirType* u8 = mir_type_u8(module);
    MirType* bytes = mir_type_array(module, u8, 16);
    MirType* pbytes = mir_type_ptr(module, bytes);
    MirType* pu8 = mir_type_ptr(module, u8);
    MirType* voidt = mir_type_void(module);
    MirParam param;
    MirFunction* fn;
    MirBlock* entry;
    MirValueId acc;
    uint64_t sum = 0;
    int i;

    param.name = "p";
    param.type = pu8;
    param.value_id = 0;
    fn = mir_module_add_function(module, "paint", voidt, &param, 1);
    entry = mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, entry);
    for (i = 0; i < 16; i++) {
        store_elem(&b, fn->params[0].value_id, i, 0x10 + i, u8, i64);
    }
    mir_build_ret_void(&b);

    fn = mir_module_add_function(module, "digest", i64, &param, 1);
    entry = mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, entry);
    acc = mir_build_const_int(&b, 0, i64);
    for (i = 0; i < 16; i++) {
        acc = add_loaded(&b, acc, fn->params[0].value_id, i, 0x30 + i, u8, i64, (int64_t*)&sum);
    }
    mir_build_ret(&b, acc);

    param.type = pu8;
    fn = mir_module_add_function(module, "borrowed", pu8, NULL, 0);
    entry = mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, entry);
    {
        MirValueId p = mir_build_call(&b, "host_slot", NULL, 0, pu8);
        store_elem(&b, p, 0, 0x5A, u8, i64);
        mir_build_ret(&b, p);
    }

    param.type = pbytes;
    fn = mir_module_add_function(module, "host_fill", voidt, &param, 1);
    fn->is_extern = true;
    /* Test-only contract. Production code does not infer this from the name. */
    fn->noncapturing = true;
    fn = mir_module_add_function(module, "host_slot", pu8, NULL, 0);
    fn->is_extern = true;

    mir_builder_init(&b, module, module->func_list);
    /* main is the first function only if it was added first. Find it. */
    {
        MirFunction* mainf = NULL;
        for (MirFunction* f = module->func_list; f; f = f->next_func)
            if (strcmp(f->name, "main") == 0) mainf = f;
        mir_builder_init(&b, module, mainf);
        mir_builder_set_block(&b, mainf->entry_block);
        {
            MirValueId arr = mir_build_alloca(&b, bytes);
            MirValueId total = mir_build_const_int(&b, 0, i64);
            int64_t part = 0;
            mir_build_call(&b, "host_fill", &arr, 1, voidt);
            for (i = 0; i < 16; i++)
                total = add_loaded(&b, total, arr, i, 0x41 + i, u8, i64, &part);
            mir_build_ret(&b, total);
            *sum_out = (uint64_t)part;
        }
    }
    (void)sum;
    return module;
}

static int observe_host(uint64_t sum) {
    char src[512], dst[512], obj[512], exe[512], outp[512], errp[512];
    char expect[256];
    char* text;
    int i;
    int rc;
    char* p;
    snprintf(src, sizeof(src), "%s/mem_host.asm", CFG_OUT_DIR);
    snprintf(dst, sizeof(dst), "%s/mem_host_obs.asm", CFG_OUT_DIR);
    snprintf(obj, sizeof(obj), "%s/mem_host_obs.o", CFG_OUT_DIR);
    snprintf(exe, sizeof(exe), "%s/mem_host_obs%s", CFG_OUT_DIR, EXE_SUFFIX);
    snprintf(outp, sizeof(outp), "%s/mem_host_obs.out", CFG_OUT_DIR);
    snprintf(errp, sizeof(errp), "%s/mem_host_obs.err", CFG_OUT_DIR);
    if (!rewrite_symbol(src, dst, "casprix_result")) return 0;
    if (assemble(dst, obj) != 0) return 0;
    {
        char extras[512];
        snprintf(extras, sizeof(extras), "\"%s/mem_host.c\" ", CFG_OUT_DIR);
        if (link_line(obj, extras, exe) != 0) return 0;
    }
    rc = run_captured(exe, outp, errp);
    text = read_text(outp);
    if (rc != 0 || !text) {
        free(text);
        return 0;
    }
    for (p = text; *p; p++) {
        if (*p == '\r') memmove(p, p + 1, strlen(p));
    }
    p = expect;
    for (i = 0; i < 16; i++) p += sprintf(p, "%02x", 0x10 + i);
    for (i = 0; i < 8; i++) p += sprintf(p, "%02x", 0xA5);
    p += sprintf(p, "\n");
    for (i = 0; i < 16; i++) p += sprintf(p, "%02x", 0x30 + i);
    {
        uint64_t digest = 0;
        for (i = 0; i < 16; i++) digest += (uint64_t)(0x30 + i);
        sprintf(p, "\n%016llx\nPTR_OK 5a\n%016llx\n",
                (unsigned long long)digest, (unsigned long long)sum);
    }
    if (strcmp(text, expect) != 0) {
        fprintf(stderr, "FAIL host memory\n got:\n%s\n expected:\n%s\n", text, expect);
        free(text);
        return 0;
    }
    free(text);
    return 1;
}

static MirModule* array_main(int n, int with_call) {
    MirBuilder b;
    MirType* i64;
    MirModule* module = module_with_main(&i64, &b);
    if (with_call) {
        MirFunction* zero = mir_module_add_function(module, "zero", mir_type_void(module), NULL, 0);
        MirBlock* entry = mir_function_add_block(zero, "entry");
        MirBuilder zb;
        mir_builder_init(&zb, module, zero);
        mir_builder_set_block(&zb, entry);
        mir_build_ret_void(&zb);
        mir_build_call(&b, "zero", NULL, 0, mir_type_void(module));
    }
    if (n > 0) (void)mir_build_alloca(&b, mir_type_array(module, mir_type_u8(module), n));
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    return module;
}

static int frame_fits(int n, int with_call) {
    MirModule* module = array_main(n, with_call);
    MirFunction* mainf = NULL;
    size_t raw = 0;
    size_t frame = 0;
    int ok;
    for (MirFunction* f = module->func_list; f; f = f->next_func)
        if (strcmp(f->name, "main") == 0) mainf = f;
    ok = mir_x86_64_direct_local_end(mainf, &raw) &&
         mir_x86_64_direct_compute_frame_with_outgoing(
             raw, mir_x86_64_direct_outgoing_bytes(mainf), &frame);
    mir_module_destroy(module);
    return ok;
}

static int largest_object(int with_call) {
    int lo = 1;
    int hi = 2 * (int)MIR_X86_64_DIRECT_FRAME_LIMIT;
    int best = 0;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (frame_fits(mid, with_call)) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return best;
}

static void test_frames(void) {
    int plain = largest_object(0);
    int called = largest_object(1);
    printf("memory frame bytes plain=%d with-call=%d abi=%s\n",
           plain, called, mir_x86_64_direct_host_abi()->name);
    CHECK(plain > 60000 && called > 60000 && called <= plain);
    /* Windows reserves 32-byte shadow for a register-only call.
     * System V reserves nothing for that call, so the object limit matches. */
    if (mir_x86_64_direct_host_abi()->shadow_bytes > 0)
        CHECK(called < plain);
    else
        CHECK(called == plain);
    if (emit_asm("mem_frame_ok", array_main(plain, 0), 0, "lea rax", 1))
        CHECK(link_observe("mem_frame_ok", NULL, 1));
    expect_reject("mem_frame_over", array_main(plain + 1, 0), "guard-page");
    if (emit_asm("mem_frame_call_ok", array_main(called, 1), 0, "call zero", 1))
        CHECK(link_observe("mem_frame_call_ok", NULL, 1));
    expect_reject("mem_frame_call_over", array_main(called + 1, 1), "guard-page");
}

static MirFunction* add_identity(MirModule* module, const char* name, MirType* ptr) {
    MirParam param;
    MirFunction* fn;
    MirBuilder b;
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, name, ptr, &param, 1);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_ret(&b, fn->params[0].value_id);
    return fn;
}

static void test_lifetime(void) {
    MirModule* module;
    MirType* i64;
    MirType* ptr;
    MirBuilder b;
    MirFunction* fn;
    MirBlock* left;
    MirBlock* right;
    MirBlock* join;
    MirValueId obj;
    MirValueId other;
    MirValueId copied;
    MirValueId arg;
    MirParam param;

    module = mir_module_create("copy");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    fn = mir_module_add_function(module, "main", ptr, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, i64);
    copied = mir_build_copy(&b, obj);
    mir_build_ret(&b, copied);
    expect_reject("mem_escape_copy", module, "pointer escapes its frame");

    module = mir_module_create("phi");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    fn = mir_module_add_function(module, "main", ptr, NULL, 0);
    mir_function_add_block(fn, "entry");
    left = mir_function_add_block(fn, "left");
    right = mir_function_add_block(fn, "right");
    join = mir_function_add_block(fn, "join");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, i64);
    other = mir_build_alloca(&b, i64);
    mir_build_condbr(&b, mir_build_const_bool(&b, true), left, right);
    mir_builder_set_block(&b, left);
    mir_build_br(&b, join);
    mir_builder_set_block(&b, right);
    mir_build_br(&b, join);
    mir_builder_set_block(&b, join);
    {
        MirValueId sel = mir_build_phi(&b, ptr);
        mir_phi_add_edge(join->first, left, obj);
        mir_phi_add_edge(join->first, right, other);
        mir_build_ret(&b, sel);
    }
    expect_reject("mem_escape_phi", module, "pointer escapes its frame");

    module = mir_module_create("elem");
    i64 = mir_type_i64(module);
    {
        MirType* arr = mir_type_array(module, i64, 2);
        ptr = mir_type_ptr(module, arr);
        fn = mir_module_add_function(module, "main", ptr, NULL, 0);
        mir_function_add_block(fn, "entry");
        mir_builder_init(&b, module, fn);
        mir_builder_set_block(&b, fn->entry_block);
        obj = mir_build_alloca(&b, arr);
        mir_build_ret(&b, mir_build_get_elem_ptr(&b, obj, mir_build_const_int(&b, 1, i64)));
    }
    expect_reject("mem_escape_elem", module, "pointer escapes its frame");

    module = mir_module_create("field");
    i64 = mir_type_i64(module);
    {
        MirType* fields[1];
        MirType* st;
        fields[0] = i64;
        st = mir_type_struct(module, "Pair", fields, 1);
        fn = mir_module_add_function(module, "main", mir_type_ptr(module, i64), NULL, 0);
        mir_function_add_block(fn, "entry");
        mir_builder_init(&b, module, fn);
        mir_builder_set_block(&b, fn->entry_block);
        obj = mir_build_alloca(&b, st);
        mir_build_ret(&b, mir_build_get_field_ptr(&b, obj, 0));
    }
    expect_reject("mem_escape_field", module, "pointer escapes its frame");

    module = mir_module_create("id");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    add_identity(module, "id", ptr);
    fn = mir_module_add_function(module, "main", ptr, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, i64);
    arg = obj;
    mir_build_ret(&b, mir_build_call(&b, "id", &arg, 1, ptr));
    expect_reject("mem_escape_id", module, "pointer escapes its frame");

    module = mir_module_create("id2");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    add_identity(module, "id", ptr);
    add_identity(module, "id2", ptr);
    fn = mir_module_add_function(module, "main", ptr, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, i64);
    arg = obj;
    arg = mir_build_call(&b, "id", &arg, 1, ptr);
    mir_build_ret(&b, mir_build_call(&b, "id2", &arg, 1, ptr));
    expect_reject("mem_escape_id2", module, "pointer escapes its frame");

    module = mir_module_create("keep");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, "keep", ptr, &param, 1);
    fn->is_extern = true;
    fn = mir_module_add_function(module, "main", ptr, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, i64);
    arg = obj;
    mir_build_ret(&b, mir_build_call(&b, "keep", &arg, 1, ptr));
    expect_reject("mem_escape_extern", module, "call may retain a local address");

    module = mir_module_create("alive");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    add_identity(module, "id", ptr);
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, i64);
    mir_build_store(&b, obj, mir_build_const_int(&b, 7, i64));
    arg = obj;
    arg = mir_build_call(&b, "id", &arg, 1, ptr);
    mir_build_store(&b, arg, mir_build_const_int(&b, 11, i64));
    mir_build_ret(&b, mir_build_load(&b, arg, i64));
    if (emit_asm("mem_alive", module, 0, "call id", -1))
        CHECK(link_observe("mem_alive", NULL, 11));

    module = mir_module_create("paramret");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    add_identity(module, "id", ptr);
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, "main", ptr, &param, 1);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    arg = fn->params[0].value_id;
    mir_build_ret(&b, mir_build_call(&b, "id", &arg, 1, ptr));
    CHECK(emit_asm("mem_param_ret", module, 0, "call id", -1));

    module = mir_module_create("poke");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, "poke", mir_type_void(module), &param, 1);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_store(&b, fn->params[0].value_id, mir_build_const_int(&b, 42, i64));
    mir_build_ret_void(&b);
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, i64);
    arg = obj;
    mir_build_call(&b, "poke", &arg, 1, mir_type_void(module));
    mir_build_ret(&b, mir_build_load(&b, obj, i64));
    if (emit_asm("mem_poke_local", module, 0, "call poke", -1))
        CHECK(link_observe("mem_poke_local", NULL, 42));

    module = mir_module_create("reccall");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    {
        MirParam params[2];
        params[0].name = "n";
        params[0].type = i64;
        params[0].value_id = 0;
        params[1].name = "p";
        params[1].type = ptr;
        params[1].value_id = 0;
        fn = mir_module_add_function(module, "walk", mir_type_void(module), params, 2);
        left = mir_function_add_block(fn, "entry");
        right = mir_function_add_block(fn, "step");
        join = mir_function_add_block(fn, "done");
        mir_builder_init(&b, module, fn);
        mir_builder_set_block(&b, left);
        mir_build_condbr(&b, mir_build_cmp_le(&b, fn->params[0].value_id,
                                              mir_build_const_int(&b, 0, i64)),
                         join, right);
        mir_builder_set_block(&b, right);
        {
            MirValueId args[2];
            args[0] = mir_build_sub(&b, fn->params[0].value_id, mir_build_const_int(&b, 1, i64));
            args[1] = fn->params[1].value_id;
            mir_build_call(&b, "walk", args, 2, mir_type_void(module));
            mir_build_br(&b, join);
        }
        mir_builder_set_block(&b, join);
        mir_build_store(&b, fn->params[1].value_id, mir_build_const_int(&b, 7, i64));
        mir_build_ret_void(&b);
    }
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, i64);
    {
        MirValueId args[2];
        args[0] = mir_build_const_int(&b, 3, i64);
        args[1] = obj;
        mir_build_call(&b, "walk", args, 2, mir_type_void(module));
    }
    mir_build_ret(&b, mir_build_load(&b, obj, i64));
    if (emit_asm("mem_walk", module, 0, "call walk", -1))
        CHECK(link_observe("mem_walk", NULL, 7));

    module = mir_module_create("nhoist");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, "poke", mir_type_void(module), &param, 1);
    fn->is_extern = true;
    fn = mir_module_add_function(module, "use", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, i64);
    arg = obj;
    mir_build_call(&b, "poke", &arg, 1, mir_type_void(module));
    mir_build_ret(&b, mir_build_load(&b, obj, i64));
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_ret(&b, mir_build_call(&b, "use", NULL, 0, i64));
    {
        MirInlineStats inl;
        FILE* diag = tmpfile();
        char path[512];
        char sentinel[] = "sentinel-must-remain";
        memset(&inl, 0, sizeof(inl));
        mir_inline_module(module, 2, &inl);
        CHECK(inl.calls_inlined >= 1);
        snprintf(path, sizeof(path), "%s/mem_nohoist.asm", CFG_OUT_DIR);
        {
            FILE* existing = fopen(path, "wb");
            CHECK(existing != NULL);
            if (existing) { fputs(sentinel, existing); fclose(existing); }
        }
        CHECK(!mir_x86_64_direct_emit(module, path, diag));
        if (diag) fclose(diag);
        {
            char* text = read_text(path);
            CHECK(text && strcmp(text, sentinel) == 0);
            free(text);
        }
        mir_module_destroy(module);
    }

    module = mir_module_create("mix");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, "main", ptr, &param, 1);
    mir_function_add_block(fn, "entry");
    left = mir_function_add_block(fn, "left");
    right = mir_function_add_block(fn, "right");
    join = mir_function_add_block(fn, "join");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, i64);
    mir_build_condbr(&b, mir_build_const_bool(&b, false), left, right);
    mir_builder_set_block(&b, left);
    mir_build_br(&b, join);
    mir_builder_set_block(&b, right);
    mir_build_br(&b, join);
    mir_builder_set_block(&b, join);
    {
        MirValueId sel = mir_build_phi(&b, ptr);
        mir_phi_add_edge(join->first, left, obj);
        mir_phi_add_edge(join->first, right, fn->params[0].value_id);
        mir_build_ret(&b, sel);
    }
    expect_reject("mem_escape_mix", module, "pointer escapes its frame");
}

static void test_rejections(void) {
    MirBuilder b;
    MirType* i64;
    MirModule* module;
    MirFunction* fn;
    MirBlock* other;
    MirParam param;
    MirInst* alloca_inst;

    module = module_with_main(&i64, &b);
    other = mir_function_add_block(b.func, "later");
    mir_build_br(&b, other);
    mir_builder_set_block(&b, other);
    (void)mir_build_alloca(&b, i64);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("mem_dynamic", module, "allocation is not a supported fixed stack object");

    module = module_with_main(&i64, &b);
    (void)mir_build_alloca(&b, mir_type_f64(module));
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("mem_float", module, "allocation is not a supported fixed stack object");

    module = module_with_main(&i64, &b);
    (void)mir_build_alloca(&b, i64);
    for (alloca_inst = b.func->entry_block->first; alloca_inst; alloca_inst = alloca_inst->next) {
        if (alloca_inst->opcode == MIR_ALLOCA) alloca_inst->as.alloca.count = 0;
    }
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("mem_count", module, "allocation is not a supported fixed stack object");

    module = mir_module_create("escape");
    i64 = mir_type_i64(module);
    fn = mir_module_add_function(module, "main", mir_type_ptr(module, i64), NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_ret(&b, mir_build_alloca(&b, i64));
    expect_reject("mem_escape_ret", module, "pointer escapes its frame");

    module = mir_module_create("p2");
    i64 = mir_type_i64(module);
    param.name = "p";
    param.type = mir_type_ptr(module, mir_type_ptr(module, i64));
    param.value_id = 0;
    fn = mir_module_add_function(module, "sink", i64, &param, 1);
    fn->is_extern = true;
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("mem_ptrptr", module, "scalar or pointer");

    module = module_with_main(&i64, &b);
    (void)mir_build_obj_alloc(&b, "$var", 16);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("mem_managed", module, "managed object allocation");
}

static void test_lifecycle(void) {
    int i;
    char ok_path[512];
    char bad_path[512];
    snprintf(ok_path, sizeof(ok_path), "%s/mem_life_ok.asm", CFG_OUT_DIR);
    snprintf(bad_path, sizeof(bad_path), "%s/mem_life_bad.asm", CFG_OUT_DIR);
    for (i = 0; i < 100; i++) {
        MirBuilder b;
        MirType* i64;
        MirModule* module = module_with_main(&i64, &b);
        MirValueId slot = mir_build_alloca(&b, i64);
        FILE* diag = tmpfile();
        mir_build_store(&b, slot, mir_build_const_int(&b, 7, i64));
        mir_build_ret(&b, mir_build_load(&b, slot, i64));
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
        MirType* ptr = mir_type_ptr(module, i64);
        MirFunction* fn = mir_module_add_function(module, "main", ptr, NULL, 0);
        MirBuilder b;
        FILE* diag = tmpfile();
        mir_function_add_block(fn, "entry");
        mir_builder_init(&b, module, fn);
        mir_builder_set_block(&b, fn->entry_block);
        if ((i & 1) == 0) {
            mir_build_ret(&b, mir_build_alloca(&b, i64));
        } else {
            MirValueId arg;
            add_identity(module, "id", ptr);
            arg = mir_build_alloca(&b, i64);
            mir_build_ret(&b, mir_build_call(&b, "id", &arg, 1, ptr));
        }
        CHECK(!mir_x86_64_direct_emit(module, bad_path, diag));
        if (diag) fclose(diag);
        mir_module_destroy(module);
    }
    {
        char* text = read_text(bad_path);
        CHECK(text && strcmp(text, "sentinel-must-remain") == 0);
        free(text);
        text = read_text(ok_path);
        CHECK(text && strstr(text, "lea rax") && strstr(text, "mov qword"));
        free(text);
    }
}

static void test_ops(void) {
    int opt;
    for (opt = 0; opt <= 2; opt += 2) {
        int64_t expect = 0;
        int leas = 0;
        MirModule* module = build_ops(&expect, &leas);
        char name[32];
        snprintf(name, sizeof(name), "mem_ops_o%d", opt);
        if (emit_asm(name, module, opt, opt == 0 ? "mov byte" : "lea rax", opt == 0 ? leas : -1))
            CHECK(link_observe(name, NULL, (uint64_t)expect));
    }
}

static void test_bools(void) {
    int opt;
    for (opt = 0; opt <= 2; opt += 2) {
        char name[32];
        snprintf(name, sizeof(name), "mem_bool_o%d", opt);
        if (emit_asm(name, build_bool_prog(), opt, "mov byte", -1))
            CHECK(link_observe(name, NULL, 1));
    }
}

static void test_host(void) {
    uint64_t sum = 0;
    MirModule* module = build_host(&sum);
    if (emit_asm("mem_host", module, 0, "call $host_fill", -1))
        CHECK(observe_host(sum));
    module = build_host(&sum);
    if (emit_asm("mem_host_o2", module, 2, "call $host_fill", -1))
        CHECK(observe_host(sum));
}

static MirFunction* add_extern_ptr(MirModule* module, const char* name, MirType* ret,
                                  MirType* ptr, bool trusted) {
    MirParam param;
    MirFunction* fn;
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, name, ret, &param, 1);
    fn->is_extern = true;
    fn->noncapturing = trusted;
    return fn;
}

static MirModule* capture_direct(MirType* (*ret_of)(MirModule*)) {
    MirModule* module = mir_module_create("cap");
    MirType* i64 = mir_type_i64(module);
    MirType* ptr = mir_type_ptr(module, i64);
    MirType* ret = ret_of(module);
    MirBuilder b;
    MirFunction* fn;
    MirValueId arg;
    add_extern_ptr(module, "ext", ret, ptr, false);
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    arg = mir_build_alloca(&b, i64);
    mir_build_call(&b, "ext", &arg, 1, ret);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    return module;
}

static MirType* ret_void(MirModule* module) { return mir_type_void(module); }
static MirType* ret_i64(MirModule* module) { return mir_type_i64(module); }
static MirType* ret_ptr(MirModule* module) {
    return mir_type_ptr(module, mir_type_i64(module));
}

static MirModule* capture_wrappers(int depth) {
    MirModule* module = mir_module_create("wrap");
    MirType* i64 = mir_type_i64(module);
    MirType* ptr = mir_type_ptr(module, i64);
    MirType* voidt = mir_type_void(module);
    MirBuilder b;
    MirFunction* fn;
    MirParam param;
    MirValueId arg;
    int i;
    add_extern_ptr(module, "sink", voidt, ptr, false);
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    for (i = 0; i < depth; i++) {
        char name[16];
        char inner[16];
        snprintf(name, sizeof(name), "w%d", i);
        fn = mir_module_add_function(module, name, voidt, &param, 1);
        mir_function_add_block(fn, "entry");
        mir_builder_init(&b, module, fn);
        mir_builder_set_block(&b, fn->entry_block);
        arg = fn->params[0].value_id;
        if (i == 0) {
            mir_build_call(&b, "sink", &arg, 1, voidt);
        } else {
            snprintf(inner, sizeof(inner), "w%d", i - 1);
            mir_build_call(&b, inner, &arg, 1, voidt);
        }
        mir_build_ret_void(&b);
    }
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    arg = mir_build_alloca(&b, i64);
    {
        char outer[16];
        snprintf(outer, sizeof(outer), "w%d", depth - 1);
        mir_build_call(&b, outer, &arg, 1, voidt);
    }
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    return module;
}

static void expect_reject_inlined(const char* name, MirModule* module, const char* needle) {
    MirInlineStats inl;
    memset(&inl, 0, sizeof(inl));
    mir_inline_module(module, 2, &inl);
    expect_reject(name, module, needle);
}

static void test_capture(void) {
    MirModule* module;
    MirType* i64;
    MirType* ptr;
    MirType* voidt;
    MirBuilder b;
    MirFunction* fn;
    MirParam param;
    MirBlock* left;
    MirBlock* right;
    MirBlock* join;
    MirValueId obj;
    MirValueId arg;
    const char* needle = "call may retain a local address";

    expect_reject("cap_void", capture_direct(ret_void), needle);
    expect_reject_inlined("cap_void_o2", capture_direct(ret_void), needle);
    expect_reject("cap_int", capture_direct(ret_i64), needle);
    expect_reject_inlined("cap_int_o2", capture_direct(ret_i64), needle);
    expect_reject("cap_ptr", capture_direct(ret_ptr), needle);
    expect_reject("cap_wrap", capture_wrappers(1), needle);
    expect_reject_inlined("cap_wrap_o2", capture_wrappers(1), needle);
    expect_reject("cap_nest", capture_wrappers(3), needle);
    expect_reject_inlined("cap_nest_o2", capture_wrappers(3), needle);

    module = mir_module_create("reccap");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    voidt = mir_type_void(module);
    add_extern_ptr(module, "sink", voidt, ptr, false);
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, "rec", voidt, &param, 1);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    arg = fn->params[0].value_id;
    mir_build_call(&b, "sink", &arg, 1, voidt);
    mir_build_call(&b, "rec", &arg, 1, voidt);
    mir_build_ret_void(&b);
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    arg = mir_build_alloca(&b, i64);
    mir_build_call(&b, "rec", &arg, 1, voidt);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("cap_rec", module, needle);

    module = mir_module_create("phi");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    voidt = mir_type_void(module);
    add_extern_ptr(module, "sink", voidt, ptr, false);
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    left = mir_function_add_block(fn, "entry");
    right = mir_function_add_block(fn, "right");
    join = mir_function_add_block(fn, "join");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, left);
    obj = mir_build_alloca(&b, i64);
    mir_build_condbr(&b, mir_build_const_bool(&b, true), right, join);
    mir_builder_set_block(&b, right);
    mir_build_br(&b, join);
    mir_builder_set_block(&b, join);
    {
        MirValueId sel = mir_build_phi(&b, ptr);
        mir_phi_add_edge(join->first, left, obj);
        mir_phi_add_edge(join->first, right, obj);
        mir_build_call(&b, "sink", &sel, 1, voidt);
    }
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("cap_phi", module, needle);

    module = mir_module_create("elem");
    i64 = mir_type_i64(module);
    voidt = mir_type_void(module);
    {
        MirType* arr = mir_type_array(module, i64, 2);
        ptr = mir_type_ptr(module, arr);
        add_extern_ptr(module, "sink", voidt, ptr, false);
        fn = mir_module_add_function(module, "main", i64, NULL, 0);
        mir_function_add_block(fn, "entry");
        mir_builder_init(&b, module, fn);
        mir_builder_set_block(&b, fn->entry_block);
        obj = mir_build_alloca(&b, arr);
        arg = mir_build_get_elem_ptr(&b, obj, mir_build_const_int(&b, 1, i64));
        mir_build_call(&b, "sink", &arg, 1, voidt);
        mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    }
    expect_reject("cap_elem", module, needle);

    module = mir_module_create("field");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    voidt = mir_type_void(module);
    add_extern_ptr(module, "sink", voidt, ptr, false);
    {
        MirType* fields[1];
        MirType* st;
        fields[0] = i64;
        st = mir_type_struct(module, "Slot", fields, 1);
        fn = mir_module_add_function(module, "main", i64, NULL, 0);
        mir_function_add_block(fn, "entry");
        mir_builder_init(&b, module, fn);
        mir_builder_set_block(&b, fn->entry_block);
        obj = mir_build_alloca(&b, st);
        arg = mir_build_get_field_ptr(&b, obj, 0);
        mir_build_call(&b, "sink", &arg, 1, voidt);
        mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    }
    expect_reject("cap_field", module, needle);

    module = mir_module_create("store");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    voidt = mir_type_void(module);
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, "stash", voidt, &param, 1);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, ptr);
    mir_build_store(&b, obj, fn->params[0].value_id);
    mir_build_ret_void(&b);
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    arg = mir_build_alloca(&b, i64);
    mir_build_call(&b, "stash", &arg, 1, voidt);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_reject("cap_store", module, needle);
    module = mir_module_create("store");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    voidt = mir_type_void(module);
    param.name = "p";
    param.type = ptr;
    param.value_id = 0;
    fn = mir_module_add_function(module, "stash", voidt, &param, 1);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    obj = mir_build_alloca(&b, ptr);
    mir_build_store(&b, obj, fn->params[0].value_id);
    mir_build_ret_void(&b);
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    arg = mir_build_alloca(&b, i64);
    mir_build_call(&b, "stash", &arg, 1, voidt);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    /* The pointer slot is not a supported fixed object, so O2 leaves the
     * call in place and the capture check still rejects it. */
    expect_reject_inlined("cap_store_o2", module, needle);

    module = mir_module_create("trust");
    i64 = mir_type_i64(module);
    ptr = mir_type_ptr(module, i64);
    voidt = mir_type_void(module);
    add_extern_ptr(module, "helper", voidt, ptr, true);
    fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(fn, "entry");
    mir_builder_init(&b, module, fn);
    mir_builder_set_block(&b, fn->entry_block);
    arg = mir_build_alloca(&b, i64);
    mir_build_store(&b, arg, mir_build_const_int(&b, 5, i64));
    mir_build_call(&b, "helper", &arg, 1, voidt);
    mir_build_ret(&b, mir_build_load(&b, arg, i64));
    CHECK(emit_asm("cap_trust", module, 0, "call $helper", -1));
}

int main(void) {
    make_dir(CFG_OUT_DIR);
    if (!write_host_files()) {
        fprintf(stderr, "FAIL unable to write memory support files\n");
        return 1;
    }
    test_ops();
    test_bools();
    test_host();
    test_frames();
    test_lifetime();
    test_capture();
    test_rejections();
    test_lifecycle();
    printf("direct memory tests: %d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
