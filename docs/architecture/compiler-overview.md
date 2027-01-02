# Casprix Compiler Architecture Overview

This guide describes the actual C11 codebase layout, compilation pipeline,
backend selection, capability contracts, runtime integration, and build
targets.

## 1. Compilation Pipeline

```text
Source (.cpx)
  │
  ├─► Lexer            src/compiler/frontend/lexer.c
  ├─► Parser           src/compiler/frontend/parser.c
  ├─► AST              src/compiler/frontend/ast.c
  ├─► Semantic & Types src/compiler/sema/ (entry: semantic.c)
  ├─► Ownership/Borrow src/compiler/sema/borrow_check.c, ownership_check.c,
  │                    escape_analysis.c, drop_planner.c, linear_view.c
  ├─► Data Layout      src/compiler/layout/data_layout.c
  ├─► Middle-end       src/compiler/middle/{borrow_flow,closure,monomorphize,trait,async}.c
  │
  ├─► [Legacy path]    src/compiler/codegen/{asmgen,optimizer,regalloc}.c
  │
  └─► [MIR path]
        ├─► Lowering      src/compiler/ir/mir_lower.c
        │                 src/compiler/ir/mir_lower_ownership.c (extracted)
        ├─► Core IR       src/compiler/ir/mir.c, mir_builder.c, mir_printer.c
        ├─► Passes        src/compiler/ir/mir_pipeline.c
        │                 mir_mem2reg.c, mir_opt.c, mir_consteval.c,
        │                 mir_inline.c, mir_async.c, mir_borrow.c
        ├─► Capabilities  src/compiler/ir/mir_backend_caps.c
        └─► Backends
              ├─► CVM (--execute)         runtime/vm/cvm_engine.c, jit_bridge.c
              ├─► Direct x86-64           src/compiler/ir/mir_x86_64_direct.c
              │   (--mir-native-direct)   src/compiler/ir/mir_x86_64_direct_frame.c (extracted)
              │                           src/compiler/ir/mir_liveness.c, mir_regalloc.c
              ├─► Generated C (--emit-c)  src/compiler/ir/mir_c_backend.c
              └─► MIR→C→native (--native) mir_c_backend.c + host GCC/MinGW via pipeline.c
```

The driver orchestrating these stages is `src/driver/pipeline.c` (with
`src/driver/cli.c`, `src/driver/io.c`, and `src/main.c`).

## 2. Source-Grounded Directory Map

```text
src/
  main.c                      Driver entry point
  driver/
    cli.c / cli.h             CLI flags and CompileConfig
    io.c / io.h               File I/O helpers
    pipeline.c / pipeline.h   CompileCtx orchestration, linking, runtime source helper
  support/
    arena.c / arena.h         Compiler-internal bump arena (64 KiB blocks, 16B aligned)
    diagnostic.c / error.c / log.c / debug.c
  util/
    tools.c / module.c / process.c
  compiler/
    frontend/                 lexer.c, parser.c, ast.c
    sema/
      semantic.c              Analyzer state and the pass over a whole program
      sema_internal.h         Functions shared by the sema_*.c files, nobody else
      sema_decls.c            Functions, structs, traits, class bodies
      sema_enums.c            Enums and their variants
      sema_match.c            Patterns, coverage, match with a value, `?` on enums
      sema_classes.c          Class registration, parents and overrides
      sema_stmts.c / sema_exprs.c
      sema_calls.c            Calls, object creation, argument ownership
      sema_members.c          Member access, access control, this and super
      sema_lambda.c / sema_closures.c / sema_strbuf.c
      sema_types.c            Types of expressions, function values, elements
      sema_flow.c             Definite initialization, divergence and moves
      borrow_check.c          Borrows: how long they last, conflicts, escapes
      symtable.c, ownership_check.c, escape_analysis.c, drop_planner.c, linear_view.c
    layout/                   data_layout.c
    middle/                   closure.c, monomorphize.c, trait.c, async.c
      borrow_flow.c           Data flow of borrows, for borrow_check.c and mir_borrow.c
    ir/
      integer_semantics.h     Shared wrapping/shift/div/mod semantics
      mir.c / mir.h           SSA MIR representation and types
      mir_builder.c           IR builder helpers
      mir_printer.c           Textual MIR dumper
      mir_lower.c             AST → MIR lowering (expr/stmt/cfg/func/class)
      mir_lower_internal.h    Internal interface between the mir_lower_*.c files
      mir_lower_globals.c     Module variables and static class fields
      mir_lower_arrays.c      Arrays, slices and element access
      mir_lower_control.c     Branches, loops, match
      mir_lower_enums.c       How values of enums with payloads are stored
      mir_lower_abi.c         Parameter, argument and result conventions
      mir_lower_closure.c     Function values, captures, indirect calls
      mir_lower_strbuf.c      strbuf constructors and methods
      mir_lower_ownership.c   Owned ARC slot tracking, move/reinit, releases
      mir_pipeline.c          Pass orchestration (mem2reg, opt, inline, async)
      mir_mem2reg.c           Alloca-to-SSA promotion with phi insertion
      mir_opt.c               MIR optimizations & constant folding
      mir_consteval.c         Compile-time constant evaluation
      mir_inline.c            Function inlining
      mir_borrow.c            MIR-level borrow verification
      mir_backend.c / .h      Backend abstraction table
      mir_backend_caps.c / .h Capability validation per backend profile
      mir_liveness.c / .h     CFG liveness analysis
      mir_regalloc.c / .h     Linear-scan register allocator (spill-all supported)
      mir_x86_64_direct.c     Direct x86-64 NASM emitter
      mir_x86_64_direct_internal.h  Internal ABI/layout/frame interface
      mir_x86_64_direct_frame.c     Win64/SysV ABI, outgoing area, layout & frame plan
      mir_c_backend.c         Generated C11 backend (uses casprix_native_*)
      mir_async.c / mir_regex.c
    codegen/                  Legacy AST-based x86-64 backend (asmgen.c, optimizer.c, regalloc.c)
    opt/                      loop_opt.c, simd.c, inline.c, peephole.c
    lowering/                 Additional lowering utilities

runtime/
  object.c / vtable_opt.c     Legacy/shared object support
  memory/
    arc.c / arc.h             Low-level ARC header, retain/release, weak refs, stats
    memory.c / memory.h       MemoryManager, compiler arena, public mem_arc_release
    cycle_gc.c / cycle_gc.h   Iterative Bacon-Rajan cycle collector (3-subpass Phase 3, policy for when to collect)
    native_class.c / .h       Interned class metadata & casprix_native_* / casprix_managed_* adapters
    native_strbuf.c / .h      ARC-managed growable string buffer
    native_string.c / .h      ARC-managed acyclic NUL-terminated strings (casprix_native_str_*)
    native_array.c / .h       Scalable packed ARC arrays (1/2/4/8B stride) & checked array/slice bounds
    ownership.c / .h          Debug-only runtime borrow checker (CASPERIX_DEBUG_BORROWS)
    tlocal_heap.c / .h        Thread-local slab heap pool
    gc.c / refcount.c / region.c  Legacy/auxiliary memory subsystems
  vm/
    cvm_engine.c / .h         Register-based MIR interpreter (computed-goto & switch)
    jit_bridge.c / .h         Tier-up JIT compiler & trampoline
  io/                         direct_io.c, fast_format.c
  ai/, android/, async/, binding/, concurrent/, file/, gui/, math/, net/,
  skia/, stdlib/, sync/, thread/
```

## 3. Backend Selection and Capability Contracts

What each backend supports, feature by feature, is in
[backend-capabilities.md](backend-capabilities.md).

The command line and the default are handled in `src/driver/cli.c`
(`choose_backend`). Backend selection lives in `src/driver/pipeline.c` (`uses_legacy_ast_codegen`,
`uses_mir_codegen_backend`, `make_mir_backend_config`, `create_mir_backend`).
Linking is in `src/driver/native_link.c`: it adds the full runtime and the GUI
only for programs that need them. Capability validation lives in `src/compiler/ir/mir_backend_caps.c`.

| Backend | Flag | Capability profile | Ordinary classes | Cycles | Unsupported / Rejected |
| --- | --- | --- | --- | --- | --- |
| CVM | `--execute` | `MIR_CAP_CVM` | Yes | Yes (`mem_arc_release`) | Unsupported opcodes, unresolved functions and extern calls trap (exit 70); closures, `strbuf`, heap arrays & managed strings supported |
| Direct x86-64 | `--mir-native-direct` | `MIR_CAP_MIR_X86_64_DIRECT` | Yes (`casprix_native_*`) | Yes | Floats, `$`/`_`-prefixed class names, frames > 65,520 bytes; closures, `strbuf`, borrows, `MIR_DROP`, heap arrays (`MIR_ALLOC_ARRAY`) & managed strings (`MIR_CONST_STRING`) supported |
| Generated C | `--emit-c` | `MIR_CAP_EMIT_C` | Yes (`casprix_native_*`) | Yes when linked to runtime | `$`/`_`-prefixed class names, non-pointer refops; heap arrays & managed strings supported |
| MIR→C→native | `--native` | `MIR_CAP_MIR_C_NATIVE` | Yes (`casprix_native_*`) | Yes | `MIR_SUSPEND`, `$`/`_`-prefixed class names; closures, `strbuf`, borrows, `MIR_DROP`, heap arrays & managed strings supported |
| Legacy native | `--legacy-backend` | N/A (AST codegen) | Yes (scanner + cycle-clear attached) | Yes for ordinary class cycles | Static arrays, `strbuf`, escaping closures; leaks some temporaries |

## 4. Platform ABI Differences

Defined in `src/compiler/ir/mir_x86_64_direct_frame.c` (`DIRECT_HOST_ABI`):

| Property | Windows x64 (`_WIN32`) | System V AMD64 (Linux/WSL) |
| --- | --- | --- |
| ABI name | `win64` | `sysv` |
| Integer/pointer arg registers | `rcx`, `rdx`, `r8`, `r9` (4) | `rdi`, `rsi`, `rdx`, `rcx`, `r8`, `r9` (6) |
| Shadow space | 32 bytes | 0 bytes |
| Incoming stack arg bias from `rbp` | 48 bytes | 16 bytes |
| NASM object format | `win64` | `elf64` |
| Checked failure reserve | 48 bytes | 48 bytes |
| Largest frame (each page probed) | 65,520 bytes | 65,520 bytes |

## 5. Build Targets

Defined in `CMakeLists.txt` and `tests/CMakeLists.txt`:

- `casprix_compiler` (static library): compiler frontend, sema, middle, MIR, codegen, opt, util, driver (excluding `main.c`).
- `casprix_cvm_exec_objs` (`OBJECT` library): shared CVM + I/O + ARC/cycle-GC runtime sources (`cvm_engine.c`, `jit_bridge.c`, `direct_io.c`, `fast_format.c`, `arc.c`, `cycle_gc.c`, `memory.c`, `native_string.c`, `ownership.c`, `tlocal_heap.c`). Compiled once and linked into `casprix`, `test_frontend_lifecycle`, and default-dispatch CVM/JIT tests.
- `casprix_managed_rt` (static library): lightweight 10-member runtime archive (`arc.c`, `cycle_gc.c`, `ownership.c`, `memory.c`, `tlocal_heap.c`, `native_class.c`, `native_string.c`, `native_array.c`, `object.c`, `arena.c`, `string_ops.c` — 11 objects after adding `native_array.c`). Automatically discovered next to the `casprix` executable when `CASPRIX_RUNTIME_LIB`, Skia, and AI core are not requested, eliminating per-link C recompilation and avoiding `-lws2_32 -ladvapi32`.
- `casprix_runtime` (static library): full runtime including `native_class.c`, `native_string.c`, `native_array.c`, `object.c`, `ai/`, `net/`, `stdlib/`, `skia/`.
- `casprix` (executable): `src/main.c` + `casprix_compiler` + `casprix_cvm_exec_objs`.
- Switch-dispatch tests (`test_mir_backend_capabilities_switch`, `test_cvm_integer_arithmetic_switch`) compile `${CASPRIX_CVM_EXEC_SOURCES}` directly with `-DCVM_FORCE_SWITCH=1`.
- Opt-in sanitizer builds use `-DCASPRIX_SANITIZERS=address|undefined|address,undefined` (GCC/Clang; unsupported on MSVC).

Note: `Makefile` mirrors `CMakeLists.txt` for Unix-style builds; `MIR_SOURCES` was synchronized during restructuring to include `mir_backend_caps.c`, `mir_liveness.c`, `mir_regalloc.c`, `mir_x86_64_direct.c`, `mir_x86_64_direct_frame.c`, `mir_lower_ownership.c`, and `mir_pipeline.c`.
