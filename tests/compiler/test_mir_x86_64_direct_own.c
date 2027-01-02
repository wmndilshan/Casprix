/* Direct-native managed class ownership.
 * Constructed MIR is emitted, linked with the runtime, and observed by a
 * host harness that samples live-object counts after the generated
 * function returns. Process exit is not used as reclamation evidence. */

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
#define CFG_OUT_DIR CFG_OUT_BASE "/own" /* the tests run at the same time */
#ifndef OWN_OBSERVE
#define OWN_OBSERVE "own_observe.c"
#endif
#ifndef RUNTIME_INC
#define RUNTIME_INC "runtime"
#endif
#ifndef SANITIZER_FLAGS
#define SANITIZER_FLAGS ""
#endif

#include "test_process.h"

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
    return run_tool(NASM_EXE, cmd);
}

static const char* runtime_lib(void) {
    const char* env = getenv("CASPRIX_RUNTIME_LIB");
    return (env && env[0]) ? env : NULL;
}

static int link_observe(const char* obj, const char* exe_path) {
    char cmd[4096];
    const char* rt = runtime_lib();
    if (!rt) {
        fprintf(stderr, "FAIL CASPRIX_RUNTIME_LIB is not set\n");
        return -1;
    }
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd),
             "\"%s\" -O0 %s \"%s\" \"%s\" \"%s\" -I \"%s\" -lws2_32 -lpthread -o \"%s\"",
             CC_EXE, SANITIZER_FLAGS, obj, OWN_OBSERVE, rt, RUNTIME_INC, exe_path);
#else
    snprintf(cmd, sizeof(cmd),
             "\"%s\" -O0 -no-pie %s \"%s\" \"%s\" \"%s\" -I \"%s\" -o \"%s\"",
             CC_EXE, SANITIZER_FLAGS, obj, OWN_OBSERVE, rt, RUNTIME_INC, exe_path);
#endif
    return run_tool(CC_EXE, cmd);
}

static int rewrite_symbol(const char* src, const char* dst) {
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
    fputs("global casprix_case", out);
    fwrite(global_at + 11, 1, (size_t)(label_at - (global_at + 11)), out);
    fputs("\ncasprix_case:", out);
    fputs(label_at + 6, out);
    fclose(out);
    free(text);
    return 1;
}

static int emit_module(const char* name, MirModule* module, int opt, const char* needle) {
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
         mir_backend_caps_validate(module, MIR_CAP_MIR_X86_64_DIRECT, diag) &&
         mir_x86_64_direct_emit(module, path, diag);
    text = read_text(path);
    if (!ok || !text || (needle && !strstr(text, needle)) ||
        strstr(text, "ArcHeader") || strstr(text, "strong_count")) {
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

static int expect_reject(const char* name, MirModule* module) {
    FILE* diag = tmpfile();
    int rejected = !mir_backend_caps_validate(module, MIR_CAP_MIR_X86_64_DIRECT, diag);
    if (!rejected) {
        fprintf(stderr, "FAIL %s was accepted\n", name);
        failures++;
    } else {
        passes++;
    }
    if (diag) fclose(diag);
    mir_module_destroy(module);
    return rejected;
}

static int run_case(const char* name, int64_t expect_result, int expect_destroy) {
    char src[512], dst[512], obj[512], exe[512], outp[512], errp[512];
    char* text;
    long long result = 0;
    int leak = 0;
    int destroys = 0;
    int rc;
    snprintf(src, sizeof(src), "%s/%s.asm", CFG_OUT_DIR, name);
    snprintf(dst, sizeof(dst), "%s/%s_obs.asm", CFG_OUT_DIR, name);
    snprintf(obj, sizeof(obj), "%s/%s_obs.o", CFG_OUT_DIR, name);
    snprintf(exe, sizeof(exe), "%s/%s_obs%s", CFG_OUT_DIR, name, EXE_SUFFIX);
    snprintf(outp, sizeof(outp), "%s/%s_obs.out", CFG_OUT_DIR, name);
    snprintf(errp, sizeof(errp), "%s/%s_obs.err", CFG_OUT_DIR, name);
    if (!rewrite_symbol(src, dst) || assemble(dst, obj) != 0 ||
        link_observe(obj, exe) != 0) {
        fprintf(stderr, "FAIL build %s\n", name);
        failures++;
        return 0;
    }
    rc = run_captured(exe, outp, errp);
    text = read_text(outp);
    if (rc != 0 || !text ||
        sscanf(text, "%lld %d %d", &result, &leak, &destroys) != 3 ||
        result != expect_result || leak != 0 ||
        (expect_destroy >= 0 && destroys != expect_destroy)) {
        char* err = read_text(errp);
        fprintf(stderr, "FAIL run %s rc=%d stdout=%s stderr=%s\n",
                name, rc, text ? text : "", err ? err : "");
        free(err);
        failures++;
        free(text);
        return 0;
    }
    passes++;
    free(text);
    return 1;
}

static MirType* class_ptr(MirModule* module) {
    return mir_type_ptr(module, mir_type_i8(module));
}

static MirModule* case_alloc_field(void) {
    MirModule* module = mir_module_create("alloc_field");
    MirType* i32 = mir_type_i32(module);
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId obj, field, value, wide;
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    obj = mir_build_obj_alloc(&b, "Box", 16);
    field = mir_build_get_field_ptr(&b, obj, 1);
    mir_build_store(&b, field, mir_build_const_int(&b, 7, i32));
    value = mir_build_load(&b, field, i32);
    wide = mir_build_sext(&b, value, i64);
    mir_build_arc_release(&b, obj);
    mir_build_ret(&b, wide);
    return module;
}

static MirModule* case_retain_share(void) {
    MirModule* module = mir_module_create("retain_share");
    MirType* i32 = mir_type_i32(module);
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId obj, alias, field, value, wide;
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    obj = mir_build_obj_alloc(&b, "Box", 16);
    field = mir_build_get_field_ptr(&b, obj, 1);
    mir_build_store(&b, field, mir_build_const_int(&b, 4, i32));
    mir_build_arc_retain(&b, obj);
    alias = mir_build_copy(&b, obj);
    mir_build_arc_release(&b, obj);
    field = mir_build_get_field_ptr(&b, alias, 1);
    value = mir_build_load(&b, field, i32);
    wide = mir_build_sext(&b, value, i64);
    mir_build_arc_release(&b, alias);
    mir_build_ret(&b, wide);
    return module;
}

static MirModule* case_null_release(void) {
    MirModule* module = mir_module_create("null_release");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId none;
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    none = mir_build_const_null(&b, class_ptr(module));
    mir_build_arc_retain(&b, none);
    mir_build_arc_release(&b, none);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    return module;
}

static MirModule* case_move_return(void) {
    MirModule* module = mir_module_create("move_return");
    MirType* i32 = mir_type_i32(module);
    MirType* i64 = mir_type_i64(module);
    MirType* ptr = class_ptr(module);
    MirParam param;
    MirFunction* make;
    MirFunction* main_fn;
    MirBuilder b;
    MirValueId obj, field, moved, loaded, wide;
    param.name = "obj";
    param.type = ptr;
    param.value_id = MIR_VALUE_NONE;
    make = mir_module_add_function(module, "take", i64, &param, 1);
    mir_function_add_block(make, "entry");
    mir_builder_init(&b, module, make);
    mir_builder_set_block(&b, make->entry_block);
    field = mir_build_get_field_ptr(&b, make->params[0].value_id, 1);
    loaded = mir_build_load(&b, field, i32);
    wide = mir_build_sext(&b, loaded, i64);
    mir_build_arc_release(&b, make->params[0].value_id);
    mir_build_ret(&b, wide);

    main_fn = mir_module_add_function(module, "main", i64, NULL, 0);
    mir_function_add_block(main_fn, "entry");
    mir_builder_init(&b, module, main_fn);
    mir_builder_set_block(&b, main_fn->entry_block);
    obj = mir_build_obj_alloc(&b, "Box", 16);
    field = mir_build_get_field_ptr(&b, obj, 1);
    mir_build_store(&b, field, mir_build_const_int(&b, 9, i32));
    moved = mir_build_move(&b, obj);
    mir_build_ret(&b, mir_build_call(&b, "take", &moved, 1, i64));
    return module;
}

static MirModule* case_nested_fields(void) {
    MirModule* module = mir_module_create("nested_fields");
    MirType* i32 = mir_type_i32(module);
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId child, parent, field, loaded, wide;
    int managed[1] = { 8 };
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    child = mir_build_obj_alloc(&b, "Box", 16);
    field = mir_build_get_field_ptr(&b, child, 1);
    mir_build_store(&b, field, mir_build_const_int(&b, 11, i32));
    parent = mir_build_obj_alloc_ex(&b, "Node", 16, managed, 1);
    field = mir_build_get_field_ptr(&b, parent, 1);
    mir_build_arc_retain(&b, child);
    mir_build_store(&b, field, child);
    mir_build_arc_release(&b, child);
    field = mir_build_get_field_ptr(&b, parent, 1);
    child = mir_build_load(&b, field, class_ptr(module));
    field = mir_build_get_field_ptr(&b, child, 1);
    loaded = mir_build_load(&b, field, i32);
    wide = mir_build_sext(&b, loaded, i64);
    mir_build_arc_release(&b, parent);
    mir_build_ret(&b, wide);
    return module;
}

static MirModule* case_cycle(void) {
    MirModule* module = mir_module_create("cycle");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId a, c, field;
    int managed[1] = { 8 };
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    a = mir_build_obj_alloc_ex(&b, "Node", 16, managed, 1);
    c = mir_build_obj_alloc_ex(&b, "Node", 16, managed, 1);
    field = mir_build_get_field_ptr(&b, a, 1);
    mir_build_arc_retain(&b, c);
    mir_build_store(&b, field, c);
    field = mir_build_get_field_ptr(&b, c, 1);
    mir_build_arc_retain(&b, a);
    mir_build_store(&b, field, a);
    mir_build_arc_release(&b, a);
    mir_build_arc_release(&b, c);
    mir_build_ret(&b, mir_build_const_int(&b, 2, i64));
    return module;
}

static MirModule* case_pressure(void) {
    MirModule* module = mir_module_create("pressure");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId obj, sum, live[12];
    int i;
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    for (i = 0; i < 12; i++)
        live[i] = mir_build_const_int(&b, i + 1, i64);
    obj = mir_build_obj_alloc(&b, "Box", 16);
    sum = live[0];
    for (i = 1; i < 12; i++)
        sum = mir_build_add(&b, sum, live[i]);
    mir_build_arc_release(&b, obj);
    mir_build_ret(&b, sum);
    return module;
}

static MirModule* case_drop(void) {
    MirModule* module = mir_module_create("drop_exec");
    MirType* i32 = mir_type_i32(module);
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId obj, field, value, wide;
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    obj = mir_build_obj_alloc(&b, "Box", 16);
    field = mir_build_get_field_ptr(&b, obj, 1);
    mir_build_store(&b, field, mir_build_const_int(&b, 13, i32));
    value = mir_build_load(&b, field, i32);
    wide = mir_build_sext(&b, value, i64);
    mir_build_drop(&b, obj);
    mir_build_ret(&b, wide);
    return module;
}

/* An object of 24 bytes, such as Enum.Variant(value), that owns the value at `offset`. */
static MirModule* case_layout(const char* class_name, int offset) {
    MirModule* module = mir_module_create("layout");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId obj;
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    obj = mir_build_obj_alloc_ex(&b, class_name, 24, &offset, 1);
    mir_build_arc_release(&b, obj);
    mir_build_ret(&b, mir_build_const_int(&b, 0, i64));
    return module;
}

/* A number of type `from` that becomes an object pointer. */
static MirModule* case_bitcast(MirTypeKind from) {
    MirModule* module = mir_module_create("bitcast");
    MirType* i64 = mir_type_i64(module);
    MirType* number = from == MIR_TYPE_U64 ? mir_type_u64(module)
        : from == MIR_TYPE_I64 ? i64 : mir_type_i32(module);
    MirType* pointer = mir_type_ptr(module, mir_type_i8(module));
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId value;
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    value = mir_build_bitcast(&b, mir_build_const_int(&b, 3, number), pointer);
    mir_build_arc_release(&b, value); /* does nothing for an odd number */
    mir_build_ret(&b, mir_build_const_int(&b, 5, i64));
    return module;
}

/* A reference that carries a variant is counted like the plain one. */
static MirModule* case_tagged_reference(void) {
    MirModule* module = mir_module_create("tagged");
    MirType* i64 = mir_type_i64(module);
    MirType* u64 = mir_type_u64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId tagged;
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    tagged = mir_build_bitcast(&b, mir_build_or(&b,
        mir_build_bitcast(&b, mir_build_obj_alloc(&b, "Box", 16), u64),
        mir_build_const_int(&b, 2, u64)), mir_type_ptr(module, mir_type_i8(module)));
    mir_build_arc_retain(&b, tagged);
    mir_build_arc_release(&b, tagged);
    mir_build_arc_release(&b, mir_build_borrow(&b, tagged));
    mir_build_ret(&b, mir_build_const_int(&b, 5, i64));
    return module;
}

/* The borrow of a variable is the address of its slot, not a reference. */
static MirModule* case_slot_reference(bool release) {
    MirModule* module = mir_module_create("slot");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBuilder b;
    MirValueId borrow;
    mir_function_add_block(func, "entry");
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, func->entry_block);
    borrow = mir_build_borrow(&b, mir_build_alloca(&b, mir_type_i8(module)));
    if (release) mir_build_arc_release(&b, borrow);
    else (void)mir_build_bitcast(&b, borrow, mir_type_u64(module));
    mir_build_ret(&b, mir_build_const_int(&b, 0, i64));
    return module;
}

static MirModule* case_number_reference(void) {
    return case_bitcast(MIR_TYPE_U64);
}

static void run_named(const char* name, MirModule* (*build)(void),
                      const char* needle, int64_t result, int destroys, int opt) {
    char full[80];
    snprintf(full, sizeof(full), "%s_o%d", name, opt);
    if (emit_module(full, build(), opt, opt ? NULL : needle))
        run_case(full, result, destroys);
}

int main(void) {
    int opt;
    make_dir(CFG_OUT_DIR);
    for (opt = 0; opt <= 2; opt += 2) {
        run_named("alloc_field", case_alloc_field, "casprix_native_obj_alloc", 7, 1, opt);
        run_named("retain_share", case_retain_share, "casprix_native_arc_retain", 4, 1, opt);
        run_named("null_release", case_null_release, "casprix_native_arc_release", 1, 0, opt);
        run_named("move_return", case_move_return, "call take", 9, 1, opt);
        run_named("nested_fields", case_nested_fields, "casprix_native_obj_alloc", 11, 2, opt);
        run_named("cycle", case_cycle, "casprix_native_arc_release", 2, 2, opt);
        run_named("pressure", case_pressure, "casprix_native_obj_alloc", 78, 1, opt);
        run_named("number_reference", case_number_reference, "casprix_native_arc_release", 5, 0, opt);
        run_named("tagged_reference", case_tagged_reference, "casprix_native_arc_release", 5, 1, opt);
        run_named("drop_exec", case_drop, "casprix_native_arc_release", 13, 1, opt);
    }
    CHECK(expect_reject("hidden", case_layout("$var", 16)));
    CHECK(expect_reject("no_enum_name", case_layout(".Some", 16)));
    CHECK(expect_reject("payload_outside", case_layout("Option.Some", 24)));
    CHECK(expect_reject("payload_unaligned", case_layout("Option.Some", 12)));
    CHECK(expect_reject("payload_negative", case_layout("Option.Some", -8)));
    CHECK(expect_reject("release_slot", case_slot_reference(true)));
    CHECK(expect_reject("bitcast_slot", case_slot_reference(false)));
    CHECK(expect_reject("bitcast_i32", case_bitcast(MIR_TYPE_I32)));
    CHECK(expect_reject("bitcast_i64", case_bitcast(MIR_TYPE_I64)));
    {
        MirModule* variant = case_layout("Option.Some", 16);
        CHECK(mir_backend_caps_validate(variant, MIR_CAP_MIR_X86_64_DIRECT, stderr));
        mir_module_destroy(variant);
    }
    printf("direct ownership tests: %d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
