/**
 * pipeline.c - Compilation pipeline orchestration for the Casprix compiler driver
 *
 * All per-compilation state is held in a CompileCtx structure,
 * allowing a single cleanup point (compile_ctx_destroy) regardless
 * of where in the pipeline an error occurs.
 */
#include "driver/pipeline.h"
#include "driver/cli.h"
#include "driver/io.h"
#include "driver/native_link.h"
#include "compiler/middle/async.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <errno.h>
#include <stdint.h>

#ifdef _WIN32
#define NATIVE_EXE_SUFFIX ".exe"
#else
#define NATIVE_EXE_SUFFIX ""
#endif

#include "casprix/common.h"
#include "support/log.h"
#include "support/error.h"
#include "support/debug.h"
#include "support/diagnostic.h"
#include "compiler/frontend/lexer.h"
#include "compiler/frontend/parser.h"
#include "compiler/sema/semantic.h"
#include "compiler/sema/ownership_check.h"
#include "compiler/codegen/asmgen.h"
#include "compiler/codegen/optimizer.h"
#include "compiler/ir/mir.h"
#include "compiler/ir/mir_pipeline.h"
#include "compiler/ir/mir_backend.h"
#include "compiler/ir/mir_backend_caps.h"
#include "compiler/ir/mir_x86_64_direct.h"
#include "util/tools.h"
#include "util/process.h"
#include "util/module.h"

/* CVM interpreter — for `--execute` (in-process run, no bytecode file). */
#include "../../runtime/vm/cvm_engine.h"
#include "../../runtime/vm/jit_bridge.h"

/* ============================================================================
 * CompileCtx — owns all heap-allocated per-compilation state.
 *
 * A single compile_ctx_destroy() call cleans up everything, eliminating
 * the duplicate free() chains that previously appeared on every error path.
 * ========================================================================== */

typedef struct {
    char*             source;
    Stmt**            statements;
    int               stmt_count;
    SemanticAnalyzer  analyzer;
    bool              analyzer_init;
    ModuleRegistry    module_registry;
    bool              registry_init;
    AsyncContext      async_ctx;
    bool              async_init;
    MirModule*        mir_module;
} CompileCtx;

static NativeLinkNeeds g_link_needs;

static void compile_ctx_init(CompileCtx* ctx) {
    memset(ctx, 0, sizeof(*ctx));
}

static void compile_ctx_destroy(CompileCtx* ctx) {
    if (ctx->mir_module)    { mir_module_destroy(ctx->mir_module);    ctx->mir_module = NULL; }
    if (ctx->analyzer_init) { free_semantic_analyzer(&ctx->analyzer); ctx->analyzer_init = false; }
    if (ctx->async_init)    { free_async(&ctx->async_ctx); ctx->async_init = false; }
    /* Module statement slots are nulled when their nodes move into this
     * combined array. Destroy the registry containers first, then the one
     * authoritative AST root set held here. */
    if (ctx->registry_init) { free_module_registry(&ctx->module_registry); ctx->registry_init = false; }
    if (ctx->statements) {
        for (int i = 0; i < ctx->stmt_count; i++)
            free_stmt(ctx->statements[i]);
    }
    free(ctx->statements); ctx->statements = NULL;
    free(ctx->source);     ctx->source = NULL;
}

/* ============================================================================
 * Internal helpers
 * ========================================================================== */

static bool uses_legacy_ast_codegen(void) {
    if (g_config.output_kind != OUTPUT_NATIVE) return false;
    if (g_config.native_codegen == NATIVE_CODEGEN_MIR_DIRECT) return false;
    if (!g_config.use_mir)                     return true;
    if (g_config.native_codegen == NATIVE_CODEGEN_LEGACY_AST) return true;
    return g_config.allow_legacy_backend_fallback;
}

static bool uses_mir_codegen_backend(void) {
    if (g_config.output_kind != OUTPUT_NATIVE) return true;
    return g_config.native_codegen == NATIVE_CODEGEN_MIR_DIRECT ||
           (g_config.native_codegen == NATIVE_CODEGEN_MIR &&
            !g_config.allow_legacy_backend_fallback);
}

/* The function a program starts with, or NULL for a file of declarations. */
static const char* program_entry_point(MirModule* module) {
    static const char* const names[] = { "main", "__casprix_entry" };
    for (int i = 0; i < 2; i++) {
        const MirFunction* func = mir_module_find_function(module, names[i]);
        if (func && !func->is_extern) return names[i];
    }
    return NULL;
}

static MirBackendConfig make_mir_backend_config(const char* output_path) {
    MirBackendConfig cfg = {
        .target        = MIR_TARGET_X86_64,
        .output_format = MIR_OUTPUT_ASM,
        .opt_level     = g_config.opt_level,
        .debug_info    = g_config.verbose,
        .pic           = false,
        .size_opt      = g_config.size_opt,
        .output_path   = output_path,
        .entry_symbol  = g_config.c_entry_symbol,
    };
    switch (g_config.output_kind) {
        case OUTPUT_VM:
            cfg.target        = MIR_TARGET_VM;
            cfg.output_format = MIR_OUTPUT_BYTECODE;
            break;
        case OUTPUT_JIT:
            cfg.target        = MIR_TARGET_JIT;
            cfg.output_format = MIR_OUTPUT_BYTECODE;
            break;
        case OUTPUT_C:
            cfg.target        = MIR_TARGET_X86_64;
            cfg.output_format = MIR_OUTPUT_C;
            cfg.pic           = true;
            break;
        default:
            break;
    }
    return cfg;
}

static MirBackend* create_mir_backend(const char* output_path) {
    MirBackendConfig cfg = make_mir_backend_config(output_path);
    switch (g_config.output_kind) {
        case OUTPUT_VM:  return mir_backend_create_vm(cfg);
        case OUTPUT_JIT: return mir_backend_create_jit(cfg);
        case OUTPUT_C:   return mir_backend_create_c(cfg);
        default:         return mir_backend_create_x86_64(cfg);
    }
}

/* Forward decls for helpers defined below pipeline_compile. */
/* ============================================================================
 * pipeline_compile
 * ========================================================================== */

int pipeline_compile(const char* source_path, const char* output_file_path) {
    CompileCtx ctx;
    compile_ctx_init(&ctx);
    int result = 0;
    memset(&g_link_needs, 0, sizeof(g_link_needs));

    ctx.source = driver_read_file(source_path);
    if (!ctx.source) {
        result = 66;
        goto done;
    }
    if (source_map_add_file(&g_diag.source_map, source_path,
                            ctx.source, (uint32_t)strlen(ctx.source)) == UINT16_MAX) {
        result = 74;
        goto done;
    }

    g_diag.perf.enabled = true;

    if (!g_config.compact_output) {
        cpx_log_init(g_config.verbose ? CPX_LOG_DEBUG : CPX_LOG_INFO);
        cpx_log_set_timestamp(false);
        cpx_log_set_show_category(true);

        CPX_INFO("Casprix \xF0\x9F\x91\xBB v1.0.0");
        CPX_INFO("Source: %s", source_path);
        if (!g_config.parse_only && !g_config.check_only)
            CPX_INFO("Output: %s", output_file_path);
    }

    /* --- Debug config --- */
    debug_init();
    g_debug_config.dump_tokens  = g_config.dump_tokens  || g_config.dump_all;
    g_debug_config.dump_ast     = g_config.dump_ast     || g_config.dump_all;
    g_debug_config.dump_symbols = g_config.dump_symbols || g_config.dump_all;
    g_debug_config.step_by_step = g_config.step_mode;
    g_debug_config.verbose      = g_config.verbose;

    /* --- Phase 1: Lexical Analysis --- */
    perf_start(&g_diag.perf, "Lexical Analysis", STAGE_LEX);
    if (!g_config.compact_output) debug_phase_start("LEXICAL ANALYSIS");
    if (g_debug_config.dump_tokens) debug_dump_tokens(ctx.source);
    
    /* Token count for compact report */
    {
        Lexer l;
        init_lexer(&l, ctx.source);
        int count = 0;
        Token t;
        do {
            t = scan_token(&l);
            count++;
            if (t.type == TOKEN_STRING) free(t.literal.string_value);
        } while (t.type != TOKEN_EOF);
        perf_set_items(&g_diag.perf, count);
    }

    Lexer lexer;
    init_lexer(&lexer, ctx.source);
    perf_end(&g_diag.perf);
    if (!g_config.compact_output) debug_phase_end("Lexical Analysis");
    debug_step_wait();

    /* --- Phase 2: Parsing --- */
    perf_start(&g_diag.perf, "Syntax Analysis", STAGE_PARSE);
    if (!g_config.compact_output) debug_phase_start("SYNTAX ANALYSIS (PARSING)");
    Parser parser;
    init_parser(&parser, &lexer);
    ctx.statements = parse(&parser, &ctx.stmt_count);
    parser_destroy(&parser);
    if (g_debug_config.dump_ast) {
        debug_dump_ast(ctx.statements, ctx.stmt_count);
    }
    if (had_error) {
        if (!g_config.compact_output) CPX_ERROR("Parsing failed.");
        result = 65; goto done;
    }
    perf_set_items(&g_diag.perf, ctx.stmt_count);
    perf_end(&g_diag.perf);
    if (!g_config.compact_output) {
        CPX_INFO("Parsed %d top-level statement(s)", ctx.stmt_count);
        debug_phase_end("Syntax Analysis");
    }
    debug_step_wait();

    if (g_config.parse_only) { result = 0; goto done; }

    /* --- Phase 3: Module Resolution --- */
    if (!g_config.compact_output) debug_phase_start("MODULE RESOLUTION");
    init_module_registry(&ctx.module_registry);
    module_registry_set_entry_path(&ctx.module_registry, source_path);
    ctx.registry_init = true;
    {
        int modules_loaded = 0;
        CPX_INFO("Analyzing %d statements for modules", ctx.stmt_count);
        for (int i = 0; i < ctx.stmt_count; i++) {
            if (ctx.statements[i]) {
                CPX_DEBUG("Stmt %d: type %d", i, ctx.statements[i]->type);
                if (ctx.statements[i]->type == STMT_INCLUDE) {
                    IncludeStmt* incl = &ctx.statements[i]->as.include;
                    CPX_INFO("Found include/import: %s", incl->module_name);
                    native_link_needs_module(&g_link_needs, incl->module_name);
                    Module* mod = load_module(&ctx.module_registry, incl->module_name, (void*)source_path);
                    if (mod) {
                        modules_loaded++;
                        CPX_INFO("Successfully loaded module: %s", incl->module_name);
                    } else if (!incl->is_import) {
                        CPX_WARN("Module not found: %s", incl->module_name);
                    }
                }
            }
        }
        CPX_INFO("Loaded %d module(s)", modules_loaded);

        for (int i = 0; i < ctx.module_registry.count; i++) {
            native_link_needs_module(&g_link_needs, ctx.module_registry.modules[i].name);
        }

        int total_stmts = ctx.stmt_count;
        for (int i = 0; i < ctx.module_registry.count; i++)
            total_stmts += ctx.module_registry.modules[i].stmt_count;

        Stmt** all_statements = ALLOCATE(Stmt*, total_stmts);
        int idx = 0;
        for (int i = 0; i < ctx.module_registry.count; i++) {
            Module* mod = &ctx.module_registry.modules[i];
            for (int j = 0; j < mod->stmt_count; j++) {
                all_statements[idx++] = mod->statements[j];
                mod->statements[j] = NULL;
            }
        }
        /* Keep import nodes in the merged AST.  The semantic and lowering
         * passes intentionally ignore STMT_INCLUDE, but retaining the nodes
         * preserves import metadata (including aliases) for AST/debug users
         * after module resolution. */
        for (int i = 0; i < ctx.stmt_count; i++)
            if (ctx.statements[i])
                all_statements[idx++] = ctx.statements[i];
        free(ctx.statements);
        ctx.statements = all_statements;
        ctx.stmt_count = idx;
    }
    if (!parse_generic_instances(&ctx.statements, &ctx.stmt_count)) { result = 65; goto done; }
    for (int i = 0; i < ctx.stmt_count; i++)
        native_link_needs_statement(&g_link_needs, ctx.statements[i]);
    if (!g_config.compact_output) debug_phase_end("Module Resolution");
    debug_step_wait();

    /* --- Phase 4: Semantic Analysis --- */
    perf_start(&g_diag.perf, "Semantic Analysis", STAGE_SEMA);
    if (!g_config.compact_output) debug_phase_start("SEMANTIC ANALYSIS");
    init_semantic_analyzer(&ctx.analyzer);
    ctx.analyzer.mir_backend = g_config.check_only || g_config.execute || !uses_legacy_ast_codegen();
    ctx.analyzer_init = true;
    if (!analyze_program(&ctx.analyzer, ctx.statements, ctx.stmt_count) || had_error) {
        if (!g_config.compact_output) CPX_ERROR("Semantic analysis failed.");
        result = 65; goto done;
    }
    perf_end(&g_diag.perf);
    if (!g_config.compact_output) {
        CPX_INFO("Type checking passed \xE2\x80\x94 %d symbol(s)", ctx.analyzer.symbols->count);
        if (g_debug_config.dump_symbols) debug_dump_symbols(ctx.analyzer.symbols);
        debug_phase_end("Semantic Analysis");
    }
    debug_step_wait();

    /* --- Phase 4.5: Ownership (runs inside sema; DEF-003) ---
     * Loan/move checking is performed during analyze_program via
     * g_ownership_ctx. The previous init-only stage is removed. */
    if (!g_config.compact_output) {
        debug_phase_start("OWNERSHIP CHECK");
        if (had_error) {
            CPX_ERROR("Ownership check failed.");
            result = 65; goto done;
        }
        CPX_INFO("Ownership analysis completed during semantic analysis");
        debug_phase_end("Ownership Check");
    } else if (had_error) {
        result = 65; goto done;
    }
    debug_step_wait();

    /* --- Phase 4.7: Async Transformation --- */
    if (!g_config.compact_output) debug_phase_start("ASYNC TRANSFORMATION");
    init_async(&ctx.async_ctx);
    ctx.async_init = true;
    for (int i = 0; i < ctx.stmt_count; i++) {
        if (ctx.statements[i] && ctx.statements[i]->type == STMT_FUNCTION &&
            ctx.statements[i]->as.function.is_async) {
            transform_async_function(&ctx.statements[i]->as.function, &ctx.async_ctx);
        }
    }
    if (!g_config.compact_output) {
        CPX_INFO("Transformed %d async function(s)", ctx.async_ctx.state_machines_generated);
        debug_phase_end("Async Transformation");
    }
    debug_step_wait();

    /* Plain --check-only stops after frontend validation.
     * --safe-mode / --mir with --check-only must still run MIR verify (DEF-010). */
    if (g_config.check_only && !g_config.use_mir && !g_config.safe_mode) {
        result = 0; goto done;
    }

    /* The state machines above are not connected to any backend, and running
     * an async function as an ordinary call would change what it means. */
    for (int i = 0; i < ctx.stmt_count; i++) {
        const Stmt* stmt = ctx.statements[i];
        if (stmt && stmt->type == STMT_FUNCTION && stmt->as.function.is_async) {
            char msg[256];
            snprintf(msg, sizeof(msg), "async function '%s' cannot be compiled: "
                     "no backend implements 'async' and 'await' yet", stmt->as.function.name);
            report_semantic_error(stmt->line, stmt->column, msg);
            result = 65; goto done;
        }
    }

    /* --- Phase 5: canonical MIR preparation (shared across consumers) --- */
    if (g_config.use_mir || g_config.safe_mode) {
        MirPipelineOptions mir_opts;
        MirPipelineResult mir_res;

        g_config.use_mir = true;
        debug_phase_start("MIR PIPELINE");
        perf_start(&g_diag.perf, "MIR Pipeline", STAGE_MIR);

        mir_pipeline_options_init(&mir_opts);
        mir_opts.optimize = g_config.optimize;
        mir_opts.opt_level = g_config.opt_level;
        mir_opts.run_inline = g_config.optimize && g_config.opt_level >= 2;
        mir_opts.safe_mode = g_config.safe_mode;
        mir_opts.dump_mir = g_config.dump_mir || g_config.dump_all;
        mir_opts.module_name = "main";

        mir_res = mir_pipeline_prepare(ctx.statements, ctx.stmt_count,
                                       ctx.analyzer.symbols, &mir_opts);
        if (mir_res.status != MIR_PIPE_OK) {
            const char* why = "internal error";
            if (mir_res.status == MIR_PIPE_ERR_LOWER) why = "lowering failed";
            else if (mir_res.status == MIR_PIPE_ERR_VERIFY) why = "verification failed";
            else if (mir_res.status == MIR_PIPE_ERR_BORROW) why = "borrow check failed";
            printf("\n  [ERROR] MIR pipeline: %s.\n", why);
            result = 65;
            goto done;
        }
        ctx.mir_module = mir_res.module;
        printf("  Prepared MIR: %d function(s), %d alloca(s) promoted, "
               "%d call(s) inlined, %d async transform(s)\n",
               ctx.mir_module->func_count, mir_res.allocas_promoted,
               mir_res.calls_inlined, mir_res.async_transformed);
        perf_end(&g_diag.perf);
        debug_phase_end("MIR Pipeline");
        debug_step_wait();

        /* --check-only with --safe-mode/--mir: validation complete; no codegen. */
        if (g_config.check_only) {
            result = 0;
            goto done;
        }

        /* A program needs a place to start; C, VM and JIT output may be a library. */
        if ((g_config.execute ||
             (g_config.output_kind == OUTPUT_NATIVE && uses_mir_codegen_backend())) &&
            !program_entry_point(ctx.mir_module)) {
            fprintf(stderr,
                "error: '%s' has no entry point: define 'func main() -> int' or add top-level "
                "statements. To check a file of declarations, use --check-only.\n",
                source_path);
            result = 65; goto done;
        }

        /* --- Phase 5.9: in-process CVM execution (--execute) --- */
        if (g_config.execute) {
            debug_phase_start("EXECUTE (CVM)");

            const char* entry = program_entry_point(ctx.mir_module);

            if (!mir_backend_caps_validate(ctx.mir_module, MIR_CAP_CVM, stderr)) {
                printf("\n  [ERROR] --execute: MIR contains ops unsupported by CVM.\n");
                result = 65; goto done;
            }

            if (!g_config.compact_output)
                CPX_INFO("Executing '%s' via CVM (JIT tier-up enabled)...", entry);

            CvmJitBridge* jit = cjb_create();
            CvmState* vm = cvm_state_create(ctx.mir_module, jit);
            if (!vm) {
                printf("\n  [ERROR] --execute: could not create CVM state.\n");
                if (jit) cjb_destroy(jit);
                result = 74; goto done;
            }

            int64_t rc = cvm_run(vm, entry, /*args=*/NULL, /*n_args=*/0);
            int trap = vm->trap_code;
            if (g_config.verbose) {
                cvm_print_stats(vm, stdout);
                if (jit) cjb_print_stats(jit, stdout);
            }
            cvm_state_destroy(vm);
            if (jit) cjb_destroy(jit);

            debug_phase_end("Execute (CVM)");

            if (trap != 0) {
                printf("\n  [ERROR] --execute: program trapped (code %d).\n", trap);
                result = 70; goto done;
            }

            result = (int)(rc & 0xFF);
            goto done;
        }
    }

    /* --- Phase 6: AST-level optimization (legacy path) --- */
    if (g_config.optimize && uses_legacy_ast_codegen()) {
        debug_phase_start("OPTIMIZATION (AST)");
        OptimizerContext opt_ctx;
        init_optimizer(&opt_ctx);
        optimize_program(ctx.statements, ctx.stmt_count, &opt_ctx);
        CPX_INFO("Folded %d constants, eliminated %d dead code",
               opt_ctx.constants_folded, opt_ctx.dead_code_eliminated);
        debug_phase_end("AST Optimization");
        debug_step_wait();
    }

    /* --- Phase 7: Code generation --- */
    if (g_config.use_mir && uses_mir_codegen_backend()) {
        MirCapabilityProfile cap;
        char c_path[1024];
        char exe_path[1024];
        const char* emit_path = output_file_path;
        bool mir_c_native = (g_config.output_kind == OUTPUT_NATIVE &&
                             g_config.native_codegen == NATIVE_CODEGEN_MIR &&
                             !g_config.allow_legacy_backend_fallback);
        bool mir_x86_direct = (g_config.output_kind == OUTPUT_NATIVE &&
                               g_config.native_codegen == NATIVE_CODEGEN_MIR_DIRECT);

        debug_phase_start("CODE GENERATION (MIR Backend)");
        if (!ctx.mir_module) {
            printf("\n  [ERROR] MIR required but no MIR module produced.\n");
            result = 65; goto done;
        }

        /* Capability gate before emission — never silently omit ops. */
        if (mir_c_native)
            cap = MIR_CAP_MIR_C_NATIVE;
        else if (mir_x86_direct)
            cap = MIR_CAP_MIR_X86_64_DIRECT;
        else if (g_config.output_kind == OUTPUT_C)
            cap = MIR_CAP_EMIT_C;
        else if (g_config.output_kind == OUTPUT_VM)
            cap = MIR_CAP_VM_BYTECODE;
        else if (g_config.output_kind == OUTPUT_JIT)
            cap = MIR_CAP_JIT_PACKAGE;
        else
            cap = MIR_CAP_MIR_X86_ASM;

        if (!mir_backend_caps_validate(ctx.mir_module, cap, stderr)) {
            printf("\n  [ERROR] Selected backend '%s' cannot lower this MIR module.\n",
                   mir_capability_profile_name(cap));
            if (mir_c_native) {
                printf("  Hint: use default native (legacy AST) or --execute (CVM).\n");
            }
            result = 65; goto done;
        }

        /* Transitional MIR-native: MIR → C → host C compiler → executable.
         * This is not direct MIR→assembly; see CLI help for --native/--aot. */
        if (mir_c_native) {
            size_t n = strlen(output_file_path);
            if (n + 8 >= sizeof(c_path)) {
                printf("\n  [ERROR] Output path too long for MIR→C staging.\n");
                result = 74; goto done;
            }
            snprintf(c_path, sizeof(c_path), "%s", output_file_path);
            /* Prefer replacing .asm with .c; otherwise append .c. */
            if (n > 4 && strcmp(c_path + n - 4, ".asm") == 0)
                memcpy(c_path + n - 4, ".c", 3);
            else
                snprintf(c_path, sizeof(c_path), "%s.c", output_file_path);

            /* Derive executable base (without .exe); GCC adds .exe on Windows. */
            snprintf(exe_path, sizeof(exe_path), "%s", output_file_path);
            n = strlen(exe_path);
            if (n > 4 && strcmp(exe_path + n - 4, ".asm") == 0)
                exe_path[n - 4] = '\0';

            printf("  Generating MIR→C→native (%s)...\n", driver_selected_output_name());
            {
                MirBackendConfig cfg = make_mir_backend_config(c_path);
                cfg.output_format = MIR_OUTPUT_C;
                cfg.pic = true;
                MirBackend* backend = mir_backend_create_c(cfg);
                bool ok = backend && mir_backend_emit_module(backend, ctx.mir_module);
                if (backend) backend->destroy(backend);
                if (!ok) {
                    printf("\n  [ERROR] MIR→C emission failed.\n");
                    result = 74; goto done;
                }
            }

            result = native_link(c_path, exe_path, &g_link_needs);
            if (!g_config.keep_asm_file) remove(c_path);
            if (result != 0) goto done;
            g_config.codegen_produced_final_artifact = true;
            printf("  Output: %s%s (via MIR→C→host-cc)\n", exe_path, NATIVE_EXE_SUFFIX);
            debug_phase_end("Code Generation (MIR Backend)");
            result = 0; goto done;
        }

        if (mir_x86_direct) {
            printf("  Generating %s...\n", driver_selected_output_name());
            if (!mir_x86_64_direct_emit(ctx.mir_module, emit_path, stderr)) {
                printf("\n  [ERROR] Direct MIR x86-64 assembly emission failed.\n");
                result = 74; goto done;
            }
            printf("  Output: %s\n", emit_path);
            /* main.c now runs the common NASM and transactional linker path. */
            debug_phase_end("Code Generation (MIR Backend)");
            result = 0; goto done;
        }

        printf("  Generating %s...\n", driver_selected_output_name());
        {
            MirBackend* backend = create_mir_backend(emit_path);
            bool ok = backend && mir_backend_emit_module(backend, ctx.mir_module);
            if (!ok) {
                printf("\n  [ERROR] Backend code generation failed.\n");
                if (backend) backend->destroy(backend);
                result = 74; goto done;
            }
            printf("  Output: %s\n", emit_path);
            backend->destroy(backend);
        }
        /* Non-native MIR artifacts are final; native MIR x86 asm would still
         * need assemble/link, but that path is not selected for --native. */
        if (g_config.output_kind != OUTPUT_NATIVE)
            g_config.codegen_produced_final_artifact = true;
        debug_phase_end("Code Generation (MIR Backend)");
        result = 0; goto done;
    }

    /* Legacy AST → x86-64 code generation (default native path). */
    if (g_config.use_mir && g_config.output_kind == OUTPUT_NATIVE &&
        g_config.native_codegen == NATIVE_CODEGEN_MIR &&
        g_config.allow_legacy_backend_fallback) {
        printf("  Falling back to legacy AST codegen (--legacy-backend).\n");
    }

    perf_start(&g_diag.perf, "Code Generation", STAGE_CODEGEN);
    if (!g_config.compact_output) debug_phase_start("CODE GENERATION");
    if (!g_config.compact_output) CPX_INFO("Generating x86-64 assembly...");
    {
        FILE* output = fopen(output_file_path, "w");
        if (!output) {
            printf("\n  [ERROR] Could not create output file: %s\n", output_file_path);
            result = 74; goto done;
        }
        AssemblyGenerator asm_gen;
        int legacy_errors;
        int legacy_strings;
        init_asm_generator(&asm_gen, output, NULL);
        generate_assembly(&asm_gen, ctx.statements, ctx.stmt_count, ctx.analyzer.symbols);
        legacy_errors = asm_gen.error_count;
        legacy_strings = asm_gen.string_size;
        free_asm_generator(&asm_gen);
        fclose(output);
        if (legacy_errors > 0) {
            result = 74;
            goto done;
        }
        if (!g_config.compact_output) CPX_INFO("Assembly: %s (%d strings)", output_file_path, legacy_strings);
    }
    perf_end(&g_diag.perf);
    if (!g_config.compact_output) debug_phase_end("Code Generation");

done:
    compile_ctx_destroy(&ctx);
    return result;
}

int pipeline_assemble(const char* asm_file_path, const char* obj_file_path) {
    return native_assemble(asm_file_path, obj_file_path);
}

int pipeline_link(const char* obj_file_path, const char* asm_file_path,
                  const char* exe_path) {
    int result = native_link(obj_file_path, exe_path, &g_link_needs);
    remove(obj_file_path);
    if (!g_config.keep_asm_file && asm_file_path) remove(asm_file_path);
    return result;
}
