# Casprix Compiler Development Guide

Practical guide for extending and verifying the Casprix compiler and runtime.

## 1. Where to Make Changes

| Task | Primary files | Also update |
| --- | --- | --- |
| New syntax / AST node | `src/compiler/frontend/{lexer,parser,ast}.c` | `sema_{exprs,stmts}.c`, `mir_lower.c`, `asmgen.c` (if legacy supported) |
| New semantic / type check | `src/compiler/sema/sema_*.c`, `symtable.c` | `tests/compiler/` fixture |
| Ownership or borrow rule | `src/compiler/sema/{borrow_check,ownership_check}.c`, `middle/borrow_flow.c`, `mir_borrow.c` | `tests/compiler/` ownership tests |
| Escape / capture rule | `src/compiler/sema/escape_analysis.c` | `mir_backend_caps.c` if affecting direct native |
| New MIR opcode | `src/compiler/ir/mir.h`, `mir.c`, `mir_builder.c`, `mir_printer.c` | `mir_backend_caps.c`, `cvm_engine.c`, `mir_c_backend.c`, `mir_x86_64_direct.c` |
| MIR ownership / ARC lowering | `src/compiler/ir/mir_lower_ownership.c`, `mir_lower_internal.h` | `mir_lower.c` call sites, `tests/compiler/check_mir_native_direct_own.cmake` |
| Argument / result convention | `src/compiler/ir/mir_lower_abi.c` | `tests/compiler/check_{managed_lifetimes,explicit_ownership}.cmake` |
| Closures and captures | `src/compiler/middle/closure.c`, `src/compiler/ir/mir_lower_closure.c` | `tests/compiler/check_managed_closures.cmake` |
| `strbuf` | `src/compiler/sema/sema_strbuf.c`, `src/compiler/ir/mir_lower_strbuf.c`, `runtime/memory/native_strbuf.c` | `tests/compiler/check_managed_strbuf.cmake` |
| MIR optimization pass | `src/compiler/ir/mir_opt.c`, `mir_mem2reg.c`, `mir_inline.c` | `mir_pipeline.c`, `MIR_VERIFY_corpus` |
| Direct x86-64 ABI / frame / layout | `src/compiler/ir/mir_x86_64_direct_frame.c`, `mir_x86_64_direct_internal.h` | `mir_backend_caps.c`, `test_mir_x86_64_direct_{abi,mem}.c` |
| Direct x86-64 instruction lowering | `src/compiler/ir/mir_x86_64_direct.c` | `mir_backend_caps.c`, `mir_regalloc.c` if register clobbers change |
| Shared runtime ARC primitive | `runtime/memory/arc.h`, `runtime/memory/arc.c` | `tests/runtime/test_arc_gc.c`, `test_arc_robust.c` |
| Managed release / cycle suspect | `runtime/memory/memory.c`, `runtime/memory/cycle_gc.c` | `tests/runtime/test_native_class.c`, `test_managed_graph.c` |
| Class metadata & native adapters | `runtime/memory/native_class.h`, `runtime/memory/native_class.c` | `src/driver/pipeline.c` (only if adding a new `.c` file) |
| Managed ARC strings | `runtime/memory/native_string.h`, `runtime/memory/native_string.c` | `tests/runtime/test_native_string.c`, `tests/compiler/check_managed_strings.cmake` |
| Scalable packed ARC arrays & bounds | `runtime/memory/native_array.h`, `runtime/memory/native_array.c` | `tests/runtime/test_native_array.c`, `test_array_layout_oracle.c`, `tests/compiler/check_managed_arrays.cmake` |
| Borrowed slice provenance & bounds | `src/compiler/sema/{sema_stmts,sema_lambda,ownership_check}.c`, `mir_lower.c`, `mir_backend_caps.c` | `tests/compiler/check_slice_lifetime.cmake` |
| Runtime archive packaging & discovery | `src/driver/pipeline.c`, `CMakeLists.txt` | `tests/compiler/check_runtime_packaging.cmake` |
| Allocation-kind classification (`MirAllocKind`) | `src/compiler/ir/mir.h`, `mir_builder.c`, `mir_backend_caps.c` | `tests/compiler/check_managed_arrays.cmake` |
| Inline runtime source list (no prebuilt `.a`) | `src/driver/pipeline.c` (`k_inline_runtime_sources`) | `CMakeLists.txt`, `Makefile` |

## 2. Adding a New Compiler Source File

1. Add the `.c` file to the appropriate list in `CMakeLists.txt` (e.g., `MIR_SOURCES`).
2. Mirror the addition in `Makefile`.
3. If standalone MIR/CVM tests link that subsystem directly, add it to `_CASPRIX_MIR_CORE_TEST_SOURCES` or `_CASPRIX_MIR_DIRECT_TEST_SOURCES` in `tests/CMakeLists.txt`.
4. Reconfigure CMake (`cmake -B build/dev -S .`).

## 3. Running Focused Tests

Configure and build (Windows MinGW + Ninja):

```powershell
cmake -B build/dev -S .
cmake --build build/dev --parallel
```

Run focused CTest subsets:

```powershell
# Runtime ARC, cycle collector, and independent graph oracle
ctest --test-dir build/dev --output-on-failure -R "arc_gc|native_class|native_string|native_array|managed_graph|arc_robust"

# Every managed type on every backend, plus the graph and program fuzzers
ctest --test-dir build/dev -j 6 --output-on-failure -L managed

# Only the fuzzers. -DCASPRIX_FUZZ_TIER=smoke (seconds), regular (minutes, the
# default) or extended (hours) sets how much they do.
ctest --test-dir build/dev -j 4 --output-on-failure -L fuzz

# Any number of random programs; failing sources stay in the output directory
py tests/compiler/managed_program_fuzz.py build/dev/casprix.exe --seed 1000 --programs 200 --modes cvm --invalid

# CVM capabilities, integer semantics, JIT tier-up, and frontend lifecycle
ctest --test-dir build/dev --output-on-failure -R "CVM_|JIT_|compiler_frontend_lifecycle|MIR_VERIFY_corpus"

# Direct x86-64 integer observe harness
ctest --test-dir build/dev --output-on-failure -R "compiler_mir_x86_64_direct_int"
```

Useful environment variables:

- `CASPRIX_CVM_ARC_STATS=1`: prints `CVM_ARC_STATS live_objects=...` on VM teardown.
- `CASPRIX_NATIVE_ARC_STATS=1`: native programs print `NATIVE_ARC_STATS unreclaimed=...` at exit.
- `CASPRIX_DIRECT_SPILL_ALL=1`: forces direct x86-64 spill-all reference mode.
- `CASPRIX_RUNTIME_LIB=<path>`: explicitly selects `libcasprix_runtime.a` for native linking.

## 4. Full Regular and Sanitizer Verification

Windows x64 regular suite:

```powershell
ctest --test-dir build/dev --output-on-failure -j 4
```

Linux / WSL System V AMD64 sanitizer suite (ASan + UBSan + LSan):

```bash
cmake -S . -B build/wsl_unified_san -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCASPRIX_SANITIZERS=address,undefined
cmake --build build/wsl_unified_san --parallel
ctest --test-dir build/wsl_unified_san --output-on-failure -j 4
```

Run Windows and WSL builds sequentially rather than simultaneously to avoid host filesystem I/O contention.

## 5. Exact Candidate Export Verification

Before declaring a milestone reproducible, export the exact committed tree
using an isolated detached local clone (do **not** use `git archive`, because
`.gitattributes` marks `tests/` as `export-ignore`):

```powershell
git clone --no-checkout . build/export_candidate
git -C build/export_candidate checkout --detach HEAD
cmake -S build/export_candidate -B build/export_candidate/build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/export_candidate/build --parallel
ctest --test-dir build/export_candidate/build --output-on-failure -R "arc_gc|native_class|native_string|managed_graph|arc_robust|cvm_cycle_reclaim|managed_arrays|managed_strings|CVM_|MIR_VERIFY_corpus"
```

Always record `git rev-parse HEAD` and `git rev-parse "HEAD^{tree}"`.

## 6. Inspecting Compiler Output

```powershell
# Inspect MIR and generated direct x86-64 assembly
.\build\dev\casprix.exe --dump-mir --keep-asm --mir-native-direct -o build\tmp\prog prog.cpx

# Run on CVM with ARC lifecycle statistics
$env:CASPRIX_CVM_ARC_STATS="1"
.\build\dev\casprix.exe --execute prog.cpx
```

## 7. Git and Refactoring Discipline

- Keep behavior-preserving refactorings in separate commits from semantic or runtime bug fixes.
- Add or run focused characterization tests after every extracted module.
- Never commit stray test binaries, scratch files, or generated `build/` artifacts.
- Check `git diff --check` before committing.
