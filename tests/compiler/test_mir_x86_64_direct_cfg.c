/* Direct MIR x86-64 CFG, PHI, and parallel-copy execution tests.
 * These modules are built by hand so cycles survive any optimizer. */

#include "compiler/ir/mir.h"
#include "compiler/ir/mir_backend_caps.h"
#include "compiler/ir/mir_mem2reg.h"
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
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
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
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}
#else
static int command_status(const char* cmd) {
    int rc = system(cmd);
    if (rc < 0) return -1;
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}
#endif

static char* capture(FILE* diag) {
    char* text;
    long n;
    if (!diag) return NULL;
    if (fseek(diag, 0, SEEK_END) != 0) return NULL;
    n = ftell(diag);
    if (n < 0) return NULL;
    if (fseek(diag, 0, SEEK_SET) != 0) return NULL;
    text = (char*)malloc((size_t)n + 1u);
    if (!text) return NULL;
    if (n > 0 && fread(text, 1, (size_t)n, diag) != (size_t)n) {
        free(text);
        return NULL;
    }
    text[n] = '\0';
    return text;
}

static int execute_module(const char* name, MirModule* module, int expected) {
    char asm_path[512], obj_path[512], exe_path[512], cmd[1600];
    FILE* diag = tmpfile();
    int rc;
    CHECK(mir_verify_module(module, diag) == 0);
    if (diag) rewind(diag);
    snprintf(asm_path, sizeof(asm_path), "%s/%s.asm", CFG_OUT_DIR, name);
    snprintf(obj_path, sizeof(obj_path), "%s/%s.o", CFG_OUT_DIR, name);
    snprintf(exe_path, sizeof(exe_path), "%s/%s%s", CFG_OUT_DIR, name, EXE_SUFFIX);
    if (!mir_x86_64_direct_emit(module, asm_path, diag)) {
        char* text = capture(diag);
        fprintf(stderr, "FAIL emit %s\n%s\n", name, text ? text : "");
        free(text);
        failures++;
        if (diag) fclose(diag);
        return -1;
    }
    passes++;
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "\"%s\" -f %s \"%s\" -o \"%s\"",
             NASM_EXE, NASM_FORMAT, asm_path, obj_path);
    rc = win_run(NASM_EXE, cmd);
#else
    snprintf(cmd, sizeof(cmd), "\"%s\" -f %s \"%s\" -o \"%s\"",
             NASM_EXE, NASM_FORMAT, asm_path, obj_path);
    rc = command_status(cmd);
#endif
    CHECK(rc == 0);
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\" -o \"%s\"", CC_EXE, obj_path, exe_path);
    rc = win_run(CC_EXE, cmd);
#else
    snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\" -o \"%s\"", CC_EXE, obj_path, exe_path);
    rc = command_status(cmd);
#endif
    CHECK(rc == 0);
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "\"%s\"", exe_path);
    rc = win_run(exe_path, cmd);
#else
    snprintf(cmd, sizeof(cmd), "\"%s\"", exe_path);
    rc = command_status(cmd);
#endif
    if (rc != expected) {
        fprintf(stderr, "FAIL %s returned %d, expected %d\n", name, rc, expected);
        failures++;
    } else {
        passes++;
    }
    if (diag) fclose(diag);
    return rc;
}

static MirInst* nth_phi(MirBlock* block, int index) {
    MirInst* inst = block->first;
    for (int i = 0; i < index && inst; i++) inst = inst->next;
    return inst;
}

static MirModule* branch_return(bool take_early) {
    MirModule* module = mir_module_create("branch_return");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* early = mir_function_add_block(func, "early");
    MirBlock* late = mir_function_add_block(func, "late");
    MirBuilder b;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    MirValueId cond = mir_build_const_bool(&b, take_early);
    mir_build_condbr(&b, cond, early, late);
    mir_builder_set_block(&b, early);
    mir_build_ret(&b, mir_build_const_int(&b, 7, i64));
    mir_builder_set_block(&b, late);
    mir_build_ret(&b, mir_build_const_int(&b, 9, i64));
    return module;
}

static MirModule* critical_edge(bool take_left) {
    MirModule* module = mir_module_create("critical");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* left = mir_function_add_block(func, "left");
    MirBlock* merge = mir_function_add_block(func, "merge");
    MirBuilder b;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    MirValueId cond = mir_build_const_bool(&b, take_left);
    MirValueId ten = mir_build_const_int(&b, 10, i64);
    mir_build_condbr(&b, cond, left, merge);
    mir_builder_set_block(&b, left);
    MirValueId twenty = mir_build_const_int(&b, 20, i64);
    mir_build_br(&b, merge);
    mir_builder_set_block(&b, merge);
    MirValueId result = mir_build_phi(&b, i64);
    mir_build_ret(&b, result);
    mir_phi_add_edge(merge->first, entry, ten);
    mir_phi_add_edge(merge->first, left, twenty);
    CHECK(entry->succ_count == 2);
    CHECK(merge->pred_count == 2);
    return module;
}

static MirModule* three_predecessors(void) {
    MirModule* module = mir_module_create("three_pred");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* mid = mir_function_add_block(func, "mid");
    MirBlock* path_a = mir_function_add_block(func, "a");
    MirBlock* path_b = mir_function_add_block(func, "b");
    MirBlock* path_c = mir_function_add_block(func, "c");
    MirBlock* merge = mir_function_add_block(func, "merge");
    MirBuilder b;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    MirValueId no = mir_build_const_bool(&b, false);
    mir_build_condbr(&b, no, path_a, mid);
    mir_builder_set_block(&b, mid);
    MirValueId no2 = mir_build_const_bool(&b, false);
    mir_build_condbr(&b, no2, path_b, path_c);
    mir_builder_set_block(&b, path_a);
    MirValueId a = mir_build_const_int(&b, 10, i64);
    mir_build_br(&b, merge);
    mir_builder_set_block(&b, path_b);
    MirValueId bv = mir_build_const_int(&b, 20, i64);
    mir_build_br(&b, merge);
    mir_builder_set_block(&b, path_c);
    MirValueId c = mir_build_const_int(&b, 30, i64);
    mir_build_br(&b, merge);
    mir_builder_set_block(&b, merge);
    mir_build_phi(&b, i64);
    mir_build_ret(&b, merge->first->result);
    mir_phi_add_edge(merge->first, path_a, a);
    mir_phi_add_edge(merge->first, path_b, bv);
    mir_phi_add_edge(merge->first, path_c, c);
    CHECK(merge->pred_count == 3);
    return module;
}

/* One trip around a header. Back-edge copies are the interesting ones.
 * kind 0: swap x<-y, y<-x, return x (22).
 * kind 1: three-cycle x<-z, y<-x, z<-y, return x (33).
 * kind 2: self-copy x<-x, return x (7).
 * kind 3: chain x<-y, y<-7, return x (2).
 * kind 4: repeated source, both phis read the same new value, return x+y (10).
 * kind 5: counter to 10, return i.
 * kind 6: zero-trip counter, return i (0).
 * kind 7: accumulator 0..9, return sum (45). */
static MirModule* loop_case(int kind) {
    MirModule* module = mir_module_create("loop");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* header = mir_function_add_block(func, "header");
    MirBlock* body = mir_function_add_block(func, "body");
    MirBlock* exit_bb = mir_function_add_block(func, "exit");
    MirBuilder b;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    MirValueId seed_a = mir_build_const_int(&b, kind == 2 ? 7 : 11, i64);
    MirValueId seed_b = mir_build_const_int(&b, kind == 3 ? 2 : 22, i64);
    MirValueId seed_c = mir_build_const_int(&b, 33, i64);
    MirValueId zero = mir_build_const_int(&b, 0, i64);
    mir_build_br(&b, header);

    mir_builder_set_block(&b, header);
    MirValueId x = mir_build_phi(&b, i64);
    MirValueId y = mir_build_phi(&b, i64);
    MirValueId z = mir_build_phi(&b, i64);
    MirValueId i = mir_build_phi(&b, i64);
    MirValueId limit = mir_build_const_int(&b, (kind == 6) ? 0 : (kind == 5 || kind == 7) ? 10 : 1, i64);
    MirValueId cond = mir_build_cmp_lt(&b, i, limit);
    mir_build_condbr(&b, cond, body, exit_bb);

    mir_builder_set_block(&b, body);
    MirValueId next_i = mir_build_add(&b, i, mir_build_const_int(&b, 1, i64));
    MirValueId chain = mir_build_const_int(&b, 7, i64);
    MirValueId repeated = mir_build_const_int(&b, 5, i64);
    MirValueId sum_next = mir_build_add(&b, x, i);
    mir_build_br(&b, header);

    mir_builder_set_block(&b, exit_bb);
    if (kind == 4) {
        MirValueId sum = mir_build_add(&b, x, y);
        mir_build_ret(&b, sum);
    } else if (kind == 5 || kind == 6) {
        mir_build_ret(&b, i);
    } else if (kind == 7) {
        mir_build_ret(&b, x);
    } else {
        mir_build_ret(&b, x);
    }

    MirInst* px = nth_phi(header, 0);
    MirInst* py = nth_phi(header, 1);
    MirInst* pz = nth_phi(header, 2);
    MirInst* pi = nth_phi(header, 3);
    mir_phi_add_edge(px, entry, kind == 7 ? zero : seed_a);
    mir_phi_add_edge(py, entry, kind == 4 ? zero : seed_b);
    mir_phi_add_edge(pz, entry, seed_c);
    mir_phi_add_edge(pi, entry, zero);
    if (kind == 0) {
        mir_phi_add_edge(px, body, y);
        mir_phi_add_edge(py, body, x);
        mir_phi_add_edge(pz, body, z);
        mir_phi_add_edge(pi, body, next_i);
    } else if (kind == 1) {
        mir_phi_add_edge(px, body, z);
        mir_phi_add_edge(py, body, x);
        mir_phi_add_edge(pz, body, y);
        mir_phi_add_edge(pi, body, next_i);
    } else if (kind == 2) {
        mir_phi_add_edge(px, body, x);
        mir_phi_add_edge(py, body, y);
        mir_phi_add_edge(pz, body, z);
        mir_phi_add_edge(pi, body, next_i);
    } else if (kind == 3) {
        mir_phi_add_edge(px, body, y);
        mir_phi_add_edge(py, body, chain);
        mir_phi_add_edge(pz, body, z);
        mir_phi_add_edge(pi, body, next_i);
    } else if (kind == 4) {
        mir_phi_add_edge(px, body, repeated);
        mir_phi_add_edge(py, body, repeated);
        mir_phi_add_edge(pz, body, z);
        mir_phi_add_edge(pi, body, next_i);
    } else if (kind == 7) {
        mir_phi_add_edge(px, body, sum_next);
        mir_phi_add_edge(py, body, y);
        mir_phi_add_edge(pz, body, z);
        mir_phi_add_edge(pi, body, next_i);
    } else {
        mir_phi_add_edge(px, body, i);
        mir_phi_add_edge(py, body, y);
        mir_phi_add_edge(pz, body, z);
        mir_phi_add_edge(pi, body, next_i);
    }
    (void)seed_a;
    return module;
}

static void check_single_frame(const char* name) {
    char path[512];
    FILE* f;
    char buf[65536];
    size_t n;
    int frames = 0;
    snprintf(path, sizeof(path), "%s/%s.asm", CFG_OUT_DIR, name);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f) return;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    for (char* p = buf; (p = strstr(p, "sub rsp")) != NULL; p += 7) frames++;
    CHECK(frames == 1);
    CHECK(strstr(buf, "Lmain_e_") != NULL);
}

static MirInst* raw_inst(MirModule* module, MirOpcode op, MirType* type) {
    MirInst* inst = (MirInst*)mir_arena_alloc(module->arena, sizeof(MirInst));
    memset(inst, 0, sizeof(*inst));
    inst->opcode = op;
    inst->type = type;
    inst->result = MIR_VALUE_NONE;
    return inst;
}

static void expect_rejection(const char* name, MirModule* module,
                             bool canonical, const char* needle) {
    FILE* verify_diag = tmpfile();
    FILE* cap_diag = tmpfile();
    char path[512];
    char sentinel[] = "sentinel-must-remain";
    FILE* existing;
    char* verify_text;
    char* cap_text;
    int verify_errors;
    snprintf(path, sizeof(path), "%s/%s.asm", CFG_OUT_DIR, name);
    existing = fopen(path, "wb");
    CHECK(existing != NULL);
    if (existing) {
        fputs(sentinel, existing);
        fclose(existing);
    }
    verify_errors = mir_verify_module(module, verify_diag);
    verify_text = capture(verify_diag);
    if (canonical) {
        CHECK(verify_errors != 0);
        CHECK(verify_text && strstr(verify_text, "MIR_VERIFY"));
    } else {
        CHECK(verify_errors == 0);
    }
    CHECK(!mir_x86_64_direct_emit(module, path, cap_diag));
    cap_text = capture(cap_diag);
    CHECK(cap_text && strstr(cap_text, "MIR_CAPABILITY"));
    if (needle && !(cap_text && strstr(cap_text, needle))) {
        fprintf(stderr, "FAIL %s diagnostic missing '%s':\n%s\n",
                name, needle, cap_text ? cap_text : "(none)");
        failures++;
    } else if (needle) {
        passes++;
    }
    existing = fopen(path, "rb");
    CHECK(existing != NULL);
    if (existing) {
        char got[64] = {0};
        size_t n = fread(got, 1, sizeof(got) - 1, existing);
        got[n] = '\0';
        fclose(existing);
        CHECK(strcmp(got, sentinel) == 0);
    }
    free(verify_text);
    free(cap_text);
    if (verify_diag) fclose(verify_diag);
    if (cap_diag) fclose(cap_diag);
    mir_module_destroy(module);
}

static MirModule* main_shell(const char* name, MirFunction** func_out, MirBlock** entry_out) {
    MirModule* module = mir_module_create(name);
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    *func_out = func;
    *entry_out = entry;
    return module;
}

static void test_rejections(void) {
    MirFunction* func;
    MirBlock* entry;
    MirBuilder b;
    MirModule* module;
    MirType* i64;
    MirValueId value;

    module = main_shell("bad_target", &func, &entry);
    {
        MirFunction* orphan = (MirFunction*)mir_arena_alloc(module->arena, sizeof(MirFunction));
        MirBlock* ghost;
        memset(orphan, 0, sizeof(*orphan));
        orphan->parent = module;
        orphan->name = "orphan";
        ghost = mir_function_add_block(orphan, "ghost");
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        mir_build_br(&b, ghost);
    }
    expect_rejection("bad_target", module, false, "invalid block");

    module = main_shell("bad_phi_pred", &func, &entry);
    i64 = mir_type_i64(module);
    {
        MirBlock* other = mir_function_add_block(func, "other");
        MirBlock* merge = mir_function_add_block(func, "merge");
        MirFunction* orphan = (MirFunction*)mir_arena_alloc(module->arena, sizeof(MirFunction));
        MirBlock* ghost;
        memset(orphan, 0, sizeof(*orphan));
        orphan->parent = module;
        ghost = mir_function_add_block(orphan, "ghost");
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        value = mir_build_const_int(&b, 1, i64);
        mir_build_condbr(&b, mir_build_const_bool(&b, false), other, merge);
        mir_builder_set_block(&b, other);
        MirValueId two = mir_build_const_int(&b, 2, i64);
        mir_build_br(&b, merge);
        mir_builder_set_block(&b, merge);
        mir_build_phi(&b, i64);
        mir_build_ret(&b, merge->first->result);
        mir_phi_add_edge(merge->first, entry, value);
        mir_phi_add_edge(merge->first, ghost, two);
    }
    expect_rejection("bad_phi_pred", module, false, "phi incoming");

    module = main_shell("phi_type", &func, &entry);
    i64 = mir_type_i64(module);
    {
        MirBlock* left = mir_function_add_block(func, "left");
        MirBlock* right = mir_function_add_block(func, "right");
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        MirValueId cond = mir_build_const_bool(&b, true);
        MirValueId one = mir_build_const_int(&b, 1, i64);
        mir_build_condbr(&b, cond, left, right);
        mir_builder_set_block(&b, left);
        MirValueId flag = mir_build_const_bool(&b, true);
        mir_build_br(&b, right);
        mir_builder_set_block(&b, right);
        mir_build_phi(&b, i64);
        mir_build_ret(&b, right->first->result);
        mir_phi_add_edge(right->first, entry, one);
        mir_phi_add_edge(right->first, left, flag);
    }
    expect_rejection("phi_type", module, false, "type mismatch");

    module = main_shell("missing_phi", &func, &entry);
    i64 = mir_type_i64(module);
    {
        MirBlock* other = mir_function_add_block(func, "other");
        MirBlock* merge = mir_function_add_block(func, "merge");
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        value = mir_build_const_int(&b, 1, i64);
        mir_build_br(&b, merge);
        mir_builder_set_block(&b, other);
        mir_build_const_int(&b, 2, i64);
        mir_build_br(&b, merge);
        mir_builder_set_block(&b, merge);
        mir_build_phi(&b, i64);
        mir_build_ret(&b, merge->first->result);
        mir_phi_add_edge(merge->first, entry, value);
    }
    expect_rejection("missing_phi", module, true, "predecessor count");

    module = main_shell("undef_use", &func, &entry);
    i64 = mir_type_i64(module);
    {
        MirValueId hole = mir_function_new_value(func, i64);
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        mir_build_ret(&b, hole);
    }
    expect_rejection("undef_use", module, false, "undefined SSA");

    module = main_shell("switch_term", &func, &entry);
    {
        MirInst* inst = raw_inst(module, MIR_SWITCH, mir_type_void(module));
        mir_block_append(entry, inst);
    }
    expect_rejection("switch_term", module, false, "switch");

    module = main_shell("call_reject", &func, &entry);
    i64 = mir_type_i64(module);
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    value = mir_build_call(&b, "other", NULL, 0, i64);
    mir_build_ret(&b, value);
    expect_rejection("call_reject", module, false, "call");

    module = main_shell("managed_reject", &func, &entry);
    i64 = mir_type_i64(module);
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    (void)mir_build_obj_alloc(&b, "$var", 16);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    expect_rejection("managed_reject", module, false, "managed object allocation");

    module = main_shell("unknown_op", &func, &entry);
    {
        MirInst* inst = raw_inst(module, (MirOpcode)250, mir_type_void(module));
        mir_block_append(entry, inst);
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        mir_build_ret(&b, mir_build_const_int(&b, 1, mir_type_i64(module)));
    }
    expect_rejection("unknown_op", module, true, NULL);

    module = main_shell("live_undef", &func, &entry);
    i64 = mir_type_i64(module);
    {
        MirInst* undef = raw_inst(module, MIR_UNDEF, i64);
        undef->result = mir_function_new_value(func, i64);
        mir_block_append(entry, undef);
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        mir_build_ret(&b, undef->result);
    }
    expect_rejection("live_undef", module, false, "undef");
}

static bool block_in(MirFunction* func, MirBlock* target) {
    for (MirBlock* block = func->block_list; block; block = block->next_block)
        if (block == target) return true;
    return false;
}

static MirBlock* find_label(MirFunction* func, const char* label) {
    for (MirBlock* block = func->block_list; block; block = block->next_block)
        if (block->label && strcmp(block->label, label) == 0) return block;
    return NULL;
}

static void check_cfg_closed(MirFunction* func) {
    int count = 0;
    CHECK(func->entry_block == func->block_list);
    CHECK(func->entry_block->pred_count == 0);
    for (MirBlock* block = func->block_list; block; block = block->next_block) {
        CHECK(block->id == (uint32_t)count);
        CHECK(block->parent == func);
        count++;
        for (int i = 0; i < block->succ_count; i++)
            CHECK(block->successors[i] && block_in(func, block->successors[i]));
        for (int i = 0; i < block->pred_count; i++)
            CHECK(block->predecessors[i] && block_in(func, block->predecessors[i]));
        for (MirInst* phi = block->first; phi && phi->opcode == MIR_PHI; phi = phi->next)
            CHECK(phi->as.phi.n_edges == block->pred_count);
    }
    CHECK(count == func->block_count);
}

#ifndef _WIN32
static void optimizer_timeout(int sig) {
    (void)sig;
    fprintf(stderr, "FAIL optimizer did not finish within 2 seconds\n");
    _exit(124);
}
#endif

static void optimize_bounded(MirFunction* func) {
    MirOptStats stats;
#ifndef _WIN32
    signal(SIGALRM, optimizer_timeout);
    alarm(2);
#endif
    memset(&stats, 0, sizeof(stats));
    mir_optimize_function(func, MIR_OPT_STANDARD, &stats);
    memset(&stats, 0, sizeof(stats));
    mir_optimize_function(func, MIR_OPT_STANDARD, &stats);
#ifndef _WIN32
    alarm(0);
#endif
    CHECK(mir_validate_function(func));
    CHECK(mir_verify_module(func->parent, stderr) == 0);
    CHECK(func->entry_block->idom == func->entry_block);
    for (MirBlock* block = func->block_list; block; block = block->next_block) {
        CHECK(block->idom != NULL);
        CHECK(block_in(func, block->idom));
    }
    check_cfg_closed(func);
}

static void check_slot_bounds(const char* name, MirFunction* func) {
    char path[512];
    FILE* file;
    char buf[262144];
    size_t n;
    char* cursor;
    unsigned long long frame = 0;
    int max_phis = 0;
    uint32_t temp_base = func->next_value_id;
    snprintf(path, sizeof(path), "%s/%s.asm", CFG_OUT_DIR, name);
    file = fopen(path, "rb");
    CHECK(file != NULL);
    if (!file) return;
    n = fread(buf, 1, sizeof(buf) - 1, file);
    buf[n] = '\0';
    fclose(file);
    CHECK(strstr(buf, "[rbp - 0]") == NULL);
    cursor = strstr(buf, "sub rsp, ");
    CHECK(cursor != NULL);
    if (!cursor) return;
    frame = strtoull(cursor + 9, NULL, 10);
    CHECK(frame > 0);
    CHECK(frame <= MIR_X86_64_DIRECT_FRAME_LIMIT);
    CHECK(frame % 16u == 0);
    for (MirBlock* block = func->block_list; block; block = block->next_block) {
        int phis = 0;
        for (MirInst* inst = block->first; inst && inst->opcode == MIR_PHI; inst = inst->next)
            phis++;
        if (phis > max_phis) max_phis = phis;
    }
    for (cursor = buf; (cursor = strstr(cursor, "[rbp - ")) != NULL; cursor += 7) {
        unsigned long long offset = strtoull(cursor + 7, NULL, 10);
        CHECK(offset > 0);
        CHECK(offset <= frame);
    }
    (void)temp_base;
    (void)max_phis;
}

static void expect_emit_rejected(const char* name, MirModule* module, const char* needle) {
    FILE* diag = tmpfile();
    char path[512];
    char sentinel[] = "sentinel-must-remain";
    FILE* existing;
    char* text;
    snprintf(path, sizeof(path), "%s/%s.asm", CFG_OUT_DIR, name);
    existing = fopen(path, "wb");
    CHECK(existing != NULL);
    if (existing) {
        fputs(sentinel, existing);
        fclose(existing);
    }
    CHECK(!mir_x86_64_direct_emit(module, path, diag));
    text = capture(diag);
    CHECK(text && strstr(text, needle));
    if (!(text && strstr(text, needle)))
        fprintf(stderr, "FAIL %s diagnostic:\n%s\n", name, text ? text : "(none)");
    existing = fopen(path, "rb");
    CHECK(existing != NULL);
    if (existing) {
        char got[64] = {0};
        size_t n = fread(got, 1, sizeof(got) - 1, existing);
        got[n] = '\0';
        fclose(existing);
        CHECK(strcmp(got, sentinel) == 0);
    }
    free(text);
    if (diag) fclose(diag);
    mir_module_destroy(module);
}

static MirModule* dead_backedge(void) {
    MirModule* module = mir_module_create("dead_backedge");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* header = mir_function_add_block(func, "header");
    MirBlock* body = mir_function_add_block(func, "body");
    MirBlock* exit_bb = mir_function_add_block(func, "exit");
    MirBuilder builder;
    mir_builder_init(&builder, module, func);
    mir_builder_set_block(&builder, entry);
    MirValueId seed = mir_build_const_int(&builder, 11, i64);
    mir_build_br(&builder, header);
    mir_builder_set_block(&builder, header);
    MirValueId value = mir_build_phi(&builder, i64);
    mir_build_condbr(&builder, mir_build_const_bool(&builder, false), body, exit_bb);
    mir_builder_set_block(&builder, body);
    MirValueId poisoned = mir_build_const_int(&builder, 99, i64);
    mir_build_br(&builder, header);
    mir_builder_set_block(&builder, exit_bb);
    mir_build_ret(&builder, value);
    mir_phi_add_edge(header->first, entry, seed);
    mir_phi_add_edge(header->first, body, poisoned);
    return module;
}

static MirModule* nested_dead(void) {
    MirModule* module = mir_module_create("nested_dead");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* dead_left = mir_function_add_block(func, "dead_left");
    MirBlock* mid = mir_function_add_block(func, "mid");
    MirBlock* dead_right = mir_function_add_block(func, "dead_right");
    MirBlock* done = mir_function_add_block(func, "done");
    MirBuilder builder;
    mir_builder_init(&builder, module, func);
    mir_builder_set_block(&builder, entry);
    mir_build_condbr(&builder, mir_build_const_bool(&builder, true), mid, dead_left);
    mir_builder_set_block(&builder, dead_left);
    mir_build_ret(&builder, mir_build_const_int(&builder, 1, i64));
    mir_builder_set_block(&builder, mid);
    mir_build_condbr(&builder, mir_build_const_bool(&builder, false), dead_right, done);
    mir_builder_set_block(&builder, dead_right);
    mir_build_ret(&builder, mir_build_const_int(&builder, 2, i64));
    mir_builder_set_block(&builder, done);
    mir_build_ret(&builder, mir_build_const_int(&builder, 5, i64));
    return module;
}

static void test_cfg_structure(void) {
    MirModule* module = critical_edge(false);
    MirFunction* func = module->func_list;
    int before = func->block_count;
    CHECK(mir_verify_module(module, stderr) == 0);
    optimize_bounded(func);
    CHECK(func->block_count < before);
    CHECK(find_label(func, "left") == NULL);
    {
        MirBlock* merge = find_label(func, "merge");
        /* A single remaining predecessor folds the phi to that value. */
        if (merge && merge->first && merge->first->opcode == MIR_PHI) {
            CHECK(merge->pred_count == 1);
            CHECK(merge->first->as.phi.n_edges == 1);
            CHECK(merge->first->as.phi.edges[0].block == func->entry_block);
        } else {
            CHECK(merge == NULL || merge->pred_count <= 1);
        }
    }
    execute_module("folded_critical", module, 10);
    mir_module_destroy(module);

    module = dead_backedge();
    func = module->func_list;
    CHECK(mir_verify_module(module, stderr) == 0);
    optimize_bounded(func);
    CHECK(find_label(func, "body") == NULL);
    {
        MirBlock* header = find_label(func, "header");
        if (header && header->first && header->first->opcode == MIR_PHI) {
            CHECK(header->pred_count == 1);
            CHECK(header->first->as.phi.n_edges == 1);
            CHECK(header->first->as.phi.edges[0].block == func->entry_block);
        } else {
            CHECK(header == NULL || header->pred_count <= 1);
        }
    }
    execute_module("dead_backedge", module, 11);
    mir_module_destroy(module);

    module = nested_dead();
    func = module->func_list;
    before = func->block_count;
    CHECK(mir_verify_module(module, stderr) == 0);
    optimize_bounded(func);
    CHECK(func->block_count < before);
    CHECK(find_label(func, "dead_left") == NULL);
    CHECK(find_label(func, "dead_right") == NULL);
    execute_module("nested_dead", module, 5);
    mir_module_destroy(module);
}

static void pad_values(MirFunction* func, MirType* type, uint32_t next_id) {
    while (func->next_value_id < next_id)
        mir_function_new_value(func, type);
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

static MirModule* loop_limit_case(void) {
    return loop_case(2);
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

static void test_frame_and_slots(void) {
    MirModule* module;
    MirFunction* func;
    MirBlock* entry;
    MirType* i64;
    MirBuilder builder;
    MirValueId hole;

    module = loop_case(0);
    func = module->func_list;
    execute_module("swap_slots", module, 22);
    check_slot_bounds("swap_slots", func);
    mir_module_destroy(module);

    module = main_shell("sparse_slots", &func, &entry);
    i64 = mir_type_i64(module);
    mir_builder_init(&builder, module, func);
    mir_builder_set_block(&builder, entry);
    mir_build_ret(&builder, mir_build_const_int(&builder, 7, i64));
    pad_values(func, i64, 40);
    CHECK(func->next_value_id == 40);
    execute_module("sparse_slots", module, 7);
    check_slot_bounds("sparse_slots", func);
    mir_module_destroy(module);

    {
        int fit = largest_fitting_bytes(loop_limit_case);
        CHECK(fit > 60000);
        module = loop_limit_case();
        func = find_main_fn(module);
        prepend_u8_array(module, func, fit);
        execute_module("frame_limit_ok", module, 7);
        check_slot_bounds("frame_limit_ok", func);
        mir_module_destroy(module);

        module = loop_limit_case();
        func = find_main_fn(module);
        prepend_u8_array(module, func, fit + 1);
        expect_emit_rejected("frame_limit_over", module, "guard-page");
    }

    module = main_shell("value_zero", &func, &entry);
    i64 = mir_type_i64(module);
    mir_builder_init(&builder, module, func);
    mir_builder_set_block(&builder, entry);
    mir_build_ret(&builder, mir_build_const_int(&builder, 1, i64));
    entry->first->result = MIR_VALUE_NONE;
    expect_emit_rejected("value_zero", module, "no result");

    module = main_shell("sparse_oob", &func, &entry);
    i64 = mir_type_i64(module);
    mir_builder_init(&builder, module, func);
    mir_builder_set_block(&builder, entry);
    hole = mir_build_const_int(&builder, 4, i64);
    mir_build_ret(&builder, hole);
    entry->first->result = func->next_value_id;
    expect_emit_rejected("sparse_oob", module, "SSA");
}

static void test_mem2reg_rejected_alloca(void) {
    MirModule* module = mir_module_create("m2r_escape");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", mir_type_void(module), NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBuilder builder;
    MirValueId args[1];
    mir_builder_init(&builder, module, func);
    mir_builder_set_block(&builder, entry);
    args[0] = mir_build_alloca(&builder, i64);
    mir_build_store(&builder, args[0], mir_build_const_int(&builder, 1, i64));
    (void)mir_build_call(&builder, "escape", args, 1, i64);
    mir_build_ret_void(&builder);
    mir_mem2reg(func, NULL);
    mir_module_destroy(module);
    passes++;
}

static void test_lifecycle(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/lifecycle.asm", CFG_OUT_DIR);
    for (int i = 0; i < 100; i++) {
        MirModule* module = mir_module_create("life");
        MirType* i64 = mir_type_i64(module);
        MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
        MirBlock* entry = mir_function_add_block(func, "entry");
        MirBuilder b;
        FILE* diag = tmpfile();
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        mir_build_ret(&b, mir_build_const_int(&b, 42, i64));
        CHECK(mir_x86_64_direct_emit(module, path, diag));
        mir_module_destroy(module);
        if (diag) fclose(diag);

        module = mir_module_create("life_bad");
        i64 = mir_type_i64(module);
        func = mir_module_add_function(module, "main", i64, NULL, 0);
        entry = mir_function_add_block(func, "entry");
        diag = tmpfile();
        mir_builder_init(&b, module, func);
        mir_builder_set_block(&b, entry);
        mir_build_ret(&b, mir_build_call(&b, "nope", NULL, 0, i64));
        CHECK(!mir_x86_64_direct_emit(module, path, diag));
        mir_module_destroy(module);
        if (diag) fclose(diag);
    }
}

int main(void) {
    MirModule* module;
    make_dir(CFG_OUT_DIR);

    module = branch_return(true);
    execute_module("early", module, 7);
    mir_module_destroy(module);
    module = branch_return(false);
    execute_module("late", module, 9);
    mir_module_destroy(module);

    module = critical_edge(false);
    execute_module("critical_keep", module, 10);
    check_single_frame("critical_keep");
    mir_module_destroy(module);
    module = critical_edge(true);
    execute_module("critical_take", module, 20);
    mir_module_destroy(module);

    module = three_predecessors();
    execute_module("three_pred", module, 30);
    mir_module_destroy(module);

    module = loop_case(0);
    execute_module("swap", module, 22);
    check_single_frame("swap");
    mir_module_destroy(module);
    module = loop_case(1);
    execute_module("cycle3", module, 33);
    mir_module_destroy(module);
    module = loop_case(2);
    execute_module("self_copy", module, 7);
    mir_module_destroy(module);
    module = loop_case(3);
    execute_module("chain", module, 2);
    mir_module_destroy(module);
    module = loop_case(4);
    execute_module("repeated", module, 10);
    mir_module_destroy(module);
    module = loop_case(5);
    execute_module("count10", module, 10);
    check_single_frame("count10");
    mir_module_destroy(module);
    module = loop_case(6);
    execute_module("count0", module, 0);
    mir_module_destroy(module);
    module = loop_case(7);
    execute_module("accum", module, 45);
    mir_module_destroy(module);

    test_rejections();
    test_cfg_structure();
    test_frame_and_slots();
    test_mem2reg_rejected_alloca();
    test_lifecycle();

    printf("direct cfg tests: %d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
