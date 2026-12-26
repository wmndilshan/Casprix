/**
 * native_link.c - turns an object file or generated C into an executable
 *
 * Every native backend links here, so they agree on which runtime archives a
 * program gets. A program gets the small managed runtime unless it declares
 * functions of its own choice with `extern` or imports a GUI module.
 */
#include "driver/native_link.h"
#include "driver/cli.h"
#include "driver/io.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <direct.h>
#include <process.h>
#define casprix_getcwd(buf, sz) _getcwd((buf), (int)(sz))
#else
#include <unistd.h>
#include <sys/types.h>
#define casprix_getcwd(buf, sz) getcwd((buf), (sz))
#endif

#include "compiler/ir/mir_extern.h"
#include "support/log.h"
#include "support/debug.h"
#include "support/diagnostic.h"
#include "util/process.h"
#include "util/tools.h"

/* Set by CMake from the build's own configuration. */
#ifndef CASPRIX_EXTERNAL_SANITIZER_FLAGS
#define CASPRIX_EXTERNAL_SANITIZER_FLAGS ""
#endif
#ifndef CASPRIX_SANITIZER_CONFIG
#define CASPRIX_SANITIZER_CONFIG ""
#endif
#ifndef CASPRIX_RUNTIME_ABI
#define CASPRIX_RUNTIME_ABI "unknown"
#endif

typedef struct {
    const char* args[80];
    size_t count;
} DriverArgv;

static bool argv_add(DriverArgv* args, const char* value) {
    if (!args || !value || args->count + 1 >= sizeof(args->args) / sizeof(args->args[0]))
        return false;
    args->args[args->count++] = value;
    args->args[args->count] = NULL;
    return true;
}

static void log_external_command(const DriverArgv* args) {
    if (!g_config.verbose || !args) return;
    fprintf(stderr, "Command:");
    for (size_t i = 0; i < args->count; ++i) fprintf(stderr, " \"%s\"", args->args[i]);
    fputc('\n', stderr);
}

static const char* const k_inline_runtime_sources[] = {
    "runtime/memory/arc.c", "runtime/memory/cycle_gc.c",
    "runtime/memory/ownership.c", "runtime/memory/memory.c",
    "runtime/memory/tlocal_heap.c", "runtime/memory/native_class.c",
    "runtime/memory/native_string.c", "runtime/memory/native_strbuf.c",
    "runtime/memory/native_array.c",
    "runtime/print.c", "runtime/io/direct_io.c", "runtime/io/fast_format.c",
    "runtime/object.c", "src/support/arena.c", "runtime/stdlib/string_ops.c"
};

static const char* const k_inline_ai_sources[] = {
    "runtime/ai/core/tensor.c", "runtime/ai/core/autograd.c",
    "runtime/ai/core/bindings.c"
};

#define INLINE_SOURCE_COUNT                                                    \
    (sizeof(k_inline_runtime_sources) / sizeof(k_inline_runtime_sources[0]) +  \
     sizeof(k_inline_ai_sources) / sizeof(k_inline_ai_sources[0]))

static void append_inline_runtime_includes(DriverArgv* args, const char* root,
                                           bool have_root, char inc_bufs[3][1200]) {
    if (have_root && root && root[0]) {
        snprintf(inc_bufs[0], sizeof(inc_bufs[0]), "-I%s/runtime", root);
        snprintf(inc_bufs[1], sizeof(inc_bufs[1]), "-I%s/runtime/memory", root);
        snprintf(inc_bufs[2], sizeof(inc_bufs[2]), "-I%s/src", root);
        argv_add(args, inc_bufs[0]);
        argv_add(args, inc_bufs[1]);
        argv_add(args, inc_bufs[2]);
    } else {
        argv_add(args, "-Iruntime");
        argv_add(args, "-Iruntime/memory");
        argv_add(args, "-Isrc");
    }
}

static void append_inline_runtime_sources(DriverArgv* args, const char* root,
                                          bool have_root, bool include_ai,
                                          char source_bufs[INLINE_SOURCE_COUNT][1200]) {
    size_t basic_count = sizeof(k_inline_runtime_sources) / sizeof(k_inline_runtime_sources[0]);
    size_t ai_count = include_ai
        ? sizeof(k_inline_ai_sources) / sizeof(k_inline_ai_sources[0])
        : 0;
    for (size_t i = 0; i < basic_count + ai_count; ++i) {
        const char* suffix = i < basic_count
            ? k_inline_runtime_sources[i]
            : k_inline_ai_sources[i - basic_count];
        if (have_root && root && root[0]) {
            snprintf(source_bufs[i], sizeof(source_bufs[i]), "%s/%s", root, suffix);
            argv_add(args, source_bufs[i]);
        } else {
            argv_add(args, suffix);
        }
    }
}

static bool runtime_archive_matches_build(const char* archive_path) {
    if (!archive_path || !*archive_path) return false;
    size_t n = strlen(archive_path);
    static const char suffix[] = ".casprix-sanitizers";
    char* metadata = (char*)malloc(n + sizeof(suffix));
    if (!metadata) return false;
    memcpy(metadata, archive_path, n);
    memcpy(metadata + n, suffix, sizeof(suffix));
    FILE* file = fopen(metadata, "rb");
    free(metadata);
    if (!file) return CASPRIX_SANITIZER_CONFIG[0] == '\0';

    char line[512];
    bool version_ok = false, sanitizers_ok = false, abi_ok = false;
    if (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = '\0';
        version_ok = strcmp(line, "casprix-runtime-v1") == 0;
    }
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "sanitizers=", 11) == 0)
            sanitizers_ok = strcmp(line + 11, CASPRIX_SANITIZER_CONFIG) == 0;
        else if (strncmp(line, "abi=", 4) == 0)
            abi_ok = strcmp(line + 4, CASPRIX_RUNTIME_ABI) == 0;
    }
    fclose(file);
    return version_ok && sanitizers_ok && abi_ok;
}

static bool write_sanitizer_probe(const char* path) {
    FILE* file = fopen(path, "wb");
    if (!file) return false;
    static const char source[] =
        "#if defined(__GNUC__)\n"
        "__attribute__((noinline))\n"
        "#endif\n"
        "static int probe(int value) { return value + 1; }\n"
        "int main(int argc, char **argv) { (void)argv; return probe(argc) == -17; }\n";
    bool ok = fwrite(source, 1, sizeof(source) - 1, file) == sizeof(source) - 1;
    if (fclose(file) != 0) ok = false;
    return ok;
}

static bool external_sanitizer_toolchain_works(const char* compiler) {
    if (!CASPRIX_EXTERNAL_SANITIZER_FLAGS[0]) return true;
    static unsigned long counter = 0;
    char base[1024], source[1080], output[1120], temp_output[1200];
    const char* temp_dir = getenv(
#ifdef _WIN32
        "TEMP"
#else
        "TMPDIR"
#endif
    );
    if (!temp_dir || !*temp_dir) {
#ifdef _WIN32
        temp_dir = ".";
#else
        temp_dir = "/tmp";
#endif
    }
#ifdef _WIN32
    long pid = (long)_getpid();
    const char* separator = "\\";
#else
    long pid = (long)getpid();
    const char* separator = "/";
#endif
    int n = snprintf(base, sizeof(base), "%s%scasprix-sanitizer-probe-%ld-%lu",
                     temp_dir, separator, pid, ++counter);
    if (n < 0 || (size_t)n >= sizeof(base) ||
        snprintf(source, sizeof(source), "%s.c", base) >= (int)sizeof(source) ||
        snprintf(output, sizeof(output), "%s.out", base) >= (int)sizeof(output))
        return false;
    if (!casprix_reserve_sibling_temp(output, temp_output, sizeof(temp_output))) return false;
    if (!write_sanitizer_probe(source)) {
        remove(temp_output);
        return false;
    }

    DriverArgv args = {0};
    argv_add(&args, compiler);
    argv_add(&args, CASPRIX_EXTERNAL_SANITIZER_FLAGS);
    argv_add(&args, "-fno-omit-frame-pointer");
    argv_add(&args, "-g");
    argv_add(&args, source);
    argv_add(&args, "-o");
    argv_add(&args, temp_output);
#ifndef _WIN32
    argv_add(&args, "-no-pie");
#endif
    log_external_command(&args);
    int result = casprix_run_process(args.args, false);
    remove(source);
    remove(temp_output);
    if (result != 0) {
        fprintf(stderr,
            "Casprix sanitizer capability error: external compiler '%s' cannot compile and link '%s'.\n"
            "Requested configuration: %s. Install a matching sanitizer runtime or use a supported external compiler.\n",
            compiler, CASPRIX_SANITIZER_CONFIG, CASPRIX_SANITIZER_CONFIG);
        return false;
    }
    return true;
}

static bool make_final_executable_path(const char* base, char* final_path, size_t size) {
#ifdef _WIN32
    int n = snprintf(final_path, size, "%s.exe", base);
#else
    int n = snprintf(final_path, size, "%s", base);
#endif
    return n >= 0 && (size_t)n < size;
}

/* ============================================================================
 * Libraries
 * ========================================================================== */

static bool file_exists_readable(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f) { fclose(f); return true; }
    return false;
}

/* Walk up from cwd looking for runtime/memory/arc.c (repo root). */
static bool find_source_root_for_runtime(char* out, size_t outsz) {
    const char* env = getenv("CASPRIX_SOURCE_ROOT");
    if (env && *env) {
        char probe[2048];
        snprintf(probe, sizeof(probe), "%s/runtime/memory/arc.c", env);
        if (file_exists_readable(probe)) {
            snprintf(out, outsz, "%s", env);
            return true;
        }
    }

    char cwd[1024];
    if (!casprix_getcwd(cwd, sizeof(cwd))) return false;

    for (int depth = 0; depth < 10; depth++) {
        char probe[2048];
        snprintf(probe, sizeof(probe), "%s/runtime/memory/arc.c", cwd);
        if (file_exists_readable(probe)) {
            snprintf(out, outsz, "%s", cwd);
            return true;
        }
        char* slash = strrchr(cwd, '/');
#ifdef _WIN32
        char* bs = strrchr(cwd, '\\');
        if (bs && (!slash || bs > slash)) slash = bs;
#endif
        if (!slash || slash == cwd) break;
        *slash = '\0';
    }
    return false;
}

static void extract_parent_dir(const char* file_path, char* dir_out, size_t dir_sz) {
    snprintf(dir_out, dir_sz, ".");
    const char* sep = strrchr(file_path, '/');
#ifdef _WIN32
    const char* sep2 = strrchr(file_path, '\\');
    if (sep2 && (!sep || sep2 > sep)) sep = sep2;
#endif
    if (sep && sep > file_path) {
        size_t n = (size_t)(sep - file_path);
        if (n < dir_sz) {
            memcpy(dir_out, file_path, n);
            dir_out[n] = '\0';
        }
    }
}

static bool find_lib_next_to_path(const char* anchor_path, const char* name,
                                  char* out, size_t outsz) {
    char dir[512];
    char probe[1024];

    if (!anchor_path || !*anchor_path || !name || !out || outsz == 0) return false;
    extract_parent_dir(anchor_path, dir, sizeof(dir));
    snprintf(probe, sizeof(probe), "%s/%s", dir, name);
    if (!file_exists_readable(probe)) return false;

    snprintf(out, outsz, "%s", probe);
    return true;
}

static bool find_casprix_exe_dir(char* out, size_t outsz) {
    char exe_buf[1024];
    if (!out || outsz == 0) return false;
#ifdef _WIN32
    DWORD len = GetModuleFileNameA(NULL, exe_buf, (DWORD)sizeof(exe_buf));
    if (len == 0 || len >= (DWORD)sizeof(exe_buf)) return false;
    exe_buf[len] = '\0';
#else
    ssize_t len = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (len <= 0) return false;
    exe_buf[len] = '\0';
#endif
    extract_parent_dir(exe_buf, out, outsz);
    return out[0] != '\0';
}

static bool find_prebuilt_lib_path(const char* name, char* out, size_t outsz) {
    char path[1200];
    char exe_dir[1024];

    if (!name || !out || outsz == 0) return false;
    out[0] = '\0';

    /* Explicit path from CI / tests (see tests/CMakeLists.txt). */
    const char* env = getenv("CASPRIX_RUNTIME_LIB");
    if (env && *env && strcmp(name, "libcasprix_runtime.a") == 0 &&
        file_exists_readable(env)) {
        snprintf(out, outsz, "%s", env);
        return true;
    }

    /* Check beside the running casprix executable first so build trees work
     * without requiring CASPRIX_RUNTIME_LIB in every caller. */
    if (find_casprix_exe_dir(exe_dir, sizeof(exe_dir))) {
        int n = snprintf(path, sizeof(path), "%s/%s", exe_dir, name);
        if (n > 0 && (size_t)n < sizeof(path) && file_exists_readable(path)) {
            snprintf(out, outsz, "%s", path);
            return true;
        }
    }

    static const char* dirs[] = {
        "build",
        "build-gcc",
        "../build",
        "../build-gcc",
        "../../build",
        "../../build-gcc",
        "../../build/Release",
        "../../build/Debug",
        "build/Release",
        "../build/Release",
        ".",
        NULL
    };
    for (int i = 0; dirs[i]; i++) {
        snprintf(path, sizeof(path), "%s/%s", dirs[i], name);
        if (file_exists_readable(path)) {
            snprintf(out, outsz, "%s", path);
            return true;
        }
    }
    return false;
}

static bool find_preferred_runtime_lib(const char* obj_path, const char* exe_path,
                                       bool need_full,
                                       char* out, size_t outsz,
                                       bool* out_is_managed_rt) {
    const char* env = getenv("CASPRIX_RUNTIME_LIB");
    if (out_is_managed_rt) *out_is_managed_rt = false;
    if (!need_full && (!env || !*env)) {
        if ((obj_path && find_lib_next_to_path(obj_path, "libcasprix_managed_rt.a", out, outsz)) ||
            (exe_path && find_lib_next_to_path(exe_path, "libcasprix_managed_rt.a", out, outsz)) ||
            find_prebuilt_lib_path("libcasprix_managed_rt.a", out, outsz)) {
            if (out_is_managed_rt) *out_is_managed_rt = true;
            return true;
        }
    }
    return (obj_path && find_lib_next_to_path(obj_path, "libcasprix_runtime.a", out, outsz)) ||
           (exe_path && find_lib_next_to_path(exe_path, "libcasprix_runtime.a", out, outsz)) ||
           find_prebuilt_lib_path("libcasprix_runtime.a", out, outsz);
}

static bool find_library(const char* input, const char* exe_path, const char* name,
                         char* out, size_t outsz) {
    return find_lib_next_to_path(input, name, out, outsz) ||
           find_lib_next_to_path(exe_path, name, out, outsz) ||
           find_prebuilt_lib_path(name, out, outsz);
}

void native_link_needs_module(NativeLinkNeeds* needs, const char* module_name) {
    /* The Android module runs in a desktop window here; an Android package is
     * made by tools/apk_builder. */
    if (module_name && (strncmp(module_name, "lib/skia/", 9) == 0 ||
                        strncmp(module_name, "lib/android/", 12) == 0))
        needs->gui = true;
}

void native_link_needs_statement(NativeLinkNeeds* needs, const Stmt* stmt) {
    if (stmt && stmt->type == STMT_EXTERN && !mir_is_c_function(stmt->as.extern_stmt.name))
        needs->full_runtime = true;
}

int native_link(const char* input, const char* exe_path, const NativeLinkNeeds* needs) {
    const char* gcc = get_tool_command(TOOL_GCC);
    char runtime[1024] = "", stdlib[1024] = "", gui[1024] = "", gui_c[1024] = "";
    char final_path[1200], temp_path[1300];
    char root[1024] = "", sources[INLINE_SOURCE_COUNT][1200], includes[3][1200];
    const bool need_full = needs->gui || needs->full_runtime;
    bool is_managed_rt = false;
    bool have_runtime = find_preferred_runtime_lib(input, exe_path, need_full,
                                                   runtime, sizeof(runtime), &is_managed_rt);
    bool have_stdlib = find_library(input, exe_path, "libcasprix_stdlib.a",
                                    stdlib, sizeof(stdlib));
    DriverArgv args = {0};
    int result;

    if (needs->gui && (!find_library(input, exe_path, "libskia_gui.a", gui, sizeof(gui)) ||
                       !find_library(input, exe_path, "libskia_c.a", gui_c, sizeof(gui_c)))) {
        fprintf(stderr,
            "Casprix: this program imports a GUI module, but this installation has no GUI "
            "runtime (libskia_gui.a and libskia_c.a were not found).\n");
        return 74;
    }
    if (have_runtime && !runtime_archive_matches_build(runtime)) {
        fprintf(stderr,
            "Casprix runtime compatibility error: '%s' does not match this compiler's sanitizer/target configuration (%s, %s).\n",
            runtime, CASPRIX_SANITIZER_CONFIG, CASPRIX_RUNTIME_ABI);
        return 74;
    }
    if (!external_sanitizer_toolchain_works(gcc)) return 74;
    if (!make_final_executable_path(exe_path, final_path, sizeof(final_path)) ||
        !casprix_reserve_sibling_temp(final_path, temp_path, sizeof(temp_path))) {
        fprintf(stderr, "Casprix: could not reserve a temporary executable beside '%s'.\n", exe_path);
        return 74;
    }

    argv_add(&args, gcc);
    argv_add(&args, g_config.optimize ? "-O2" : "-g");
    if (CASPRIX_EXTERNAL_SANITIZER_FLAGS[0]) {
        argv_add(&args, CASPRIX_EXTERNAL_SANITIZER_FLAGS);
        argv_add(&args, "-fno-omit-frame-pointer");
    }
#ifndef _WIN32
    argv_add(&args, "-no-pie");
#endif
    argv_add(&args, input);
    if (!have_runtime) {
        bool have_root = find_source_root_for_runtime(root, sizeof(root));
        append_inline_runtime_sources(&args, root, have_root, need_full, sources);
        append_inline_runtime_includes(&args, root, have_root, includes);
    }
    argv_add(&args, "-o");
    argv_add(&args, temp_path);
    if (needs->gui) {
        argv_add(&args, gui);
        argv_add(&args, gui_c);
    }
    if (have_runtime) argv_add(&args, runtime);
    if (have_stdlib) argv_add(&args, stdlib);
#ifdef _WIN32
    if (needs->gui) {
        argv_add(&args, "-lgdi32"); argv_add(&args, "-luser32");
        argv_add(&args, "-lole32"); argv_add(&args, "-loleaut32");
        argv_add(&args, "-lmsimg32");
    }
    if (!is_managed_rt) argv_add(&args, "-lws2_32");
    argv_add(&args, "-lpthread");
    if (!is_managed_rt) argv_add(&args, "-ladvapi32");
#else
    argv_add(&args, "-lm");
    argv_add(&args, "-lpthread");
#endif

    perf_start(&g_diag.perf, "Linking", STAGE_LINK);
    if (!g_config.compact_output) debug_phase_start("LINKING");
    log_external_command(&args);
    result = casprix_run_process(args.args, false);
    perf_end(&g_diag.perf);
    if (result != 0) {
        fprintf(stderr,
            "Casprix: native link failed (tool exit %d); no executable was published.\n", result);
        if (needs->full_runtime)
            fprintf(stderr, "Note: a function declared with 'extern' has to be part of the C "
                            "library or of the Casprix runtime.\n");
        remove(temp_path);
        return 74;
    }
    if (!casprix_publish_file(temp_path, final_path)) {
        fprintf(stderr, "Casprix: could not write the executable '%s': %s.\n",
                final_path, errno == EACCES ? "it is in use or protected" : strerror(errno));
        remove(temp_path);
        return 74;
    }
    if (!g_config.compact_output) CPX_INFO("Executable created: %s", final_path);
    if (!g_config.compact_output) debug_phase_end("Linking");
    return 0;
}

int native_assemble(const char* asm_file_path, const char* obj_file_path) {
    DriverArgv args = {0};
    argv_add(&args, get_tool_command(TOOL_NASM));
#ifdef _WIN32
    argv_add(&args, "-f");
    argv_add(&args, "win64");
#else
    argv_add(&args, "-f");
    argv_add(&args, "elf64");
#endif
    argv_add(&args, asm_file_path);
    argv_add(&args, "-o");
    argv_add(&args, obj_file_path);
    perf_start(&g_diag.perf, "Assembly", STAGE_NONE);
    if (!g_config.compact_output) debug_phase_start("ASSEMBLY");
    if (!g_config.compact_output) CPX_INFO("Running NASM assembler...");
    log_external_command(&args);
    int result = casprix_run_process(args.args, false);
    perf_end(&g_diag.perf);
    if (result != 0) {
        if (!g_config.compact_output)
            CPX_ERROR("NASM invocation failed (exit %d)", result);
        remove(obj_file_path);
        if (!g_config.keep_asm_file) remove(asm_file_path);
        return 74;
    }
    if (!g_config.compact_output) CPX_INFO("Object file: %s", obj_file_path);
    if (!g_config.compact_output) debug_phase_end("Assembly");
    return 0;
}
