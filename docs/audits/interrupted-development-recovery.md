# Interrupted Development Recovery

Recovered on branch `feat/unified-managed-runtime` at HEAD `1d7b5344fbd835c2b21bdcc38c172af5eedb1fd6`
(same HEAD as `feat/mir-native-managed-ownership`, five commits ahead of `origin/main` at `b8536e4`).

No active compiler, CMake, CTest, or linker processes belonging to this task were running at takeover
(existing `bash` and `wslservice` processes predated this session from `2026-12-19` with zero active build/test CPU).

## 1. Repository State

- Branch: `feat/unified-managed-runtime` (`1d7b534`)
- Staged diff: empty
- Stashes: none
- Worktrees:
  - `D:/Nuwan/Casprix` — `1d7b534` (`feat/unified-managed-runtime`)
  - `D:/Nuwan/Casprix-baseline-sanitizer` — `4593b81` (detached HEAD, preserved)
  - `D:/Nuwan/Casprix-current-exact` — `f2ca05c` (detached HEAD, preserved)
- `git diff --check`: clean (no whitespace errors)
- Existing build directory: `build/dev` (configured, `build/dev/casprix.exe` present)

## 2. Recovered Uncommitted Changes (15 tracked files, +874 / -77)

### Runtime & VM
- `runtime/memory/cycle_gc.c` (+101/-...): Bacon-Rajan `cycle_scan_black` (avoiding double-increment of surviving suspect root), restoring trial decrements on already-black children, and restoring white-parent-to-survivor edges before `cycle_clear`.
- `runtime/memory/native_class.c` / `runtime/memory/native_class.h`: Native class ARC metadata and lifecycle support additions (to be inspected and finalized in Step 2).
- `runtime/vm/cvm_engine.c`: Shared `MemoryManager` with threshold 1, `cvm_collect_cycles()`, `CASPRIX_CVM_ARC_STATS` reporting, `mem_arc_release` in `cvm_arc_release_managed` and ordinary `cvm_class_dtor` child releases, `arc_mark_acyclic` for leaf classes, and `cvm_collect_cycles()` on VM teardown.

### Compiler & Driver
- `src/compiler/ir/mir_c_backend.c`: Replaced `cpx_obj_alloc`/`calloc` stub with `casprix_native_obj_alloc` and `casprix_native_arc_release`.
- `src/compiler/ir/mir_backend_caps.c`: Updated backend capability checks for ordinary class allocation on generated C / `--native`.
- `src/compiler/codegen/asmgen.c`: Legacy native scanner/cycle-clear attachment, retain on non-fresh managed stores, fresh ownership for calls, return transfer, and `casprix_managed_arc_release`.
- `src/driver/pipeline.c`: Expanded inline runtime source list (from 4/6 to 8 sources including `memory.c`, `tlocal_heap.c`, `native_class.c`, `src/support/arena.c`) and added `-Iruntime`, `-Iruntime/memory`, `-Isrc`.

### Build & Tests
- `CMakeLists.txt` & `Makefile`: Added `cycle_gc.c`, `memory.c`, `ownership.c`, `tlocal_heap.c` to `CASPRIX_CVM_EXEC_SOURCES` / `CVM_EXEC_SOURCES` and `native_class.c` to `RUNTIME_MEMORY`.
- `tests/CMakeLists.txt`: Added `test_managed_graph`, `test_arc_robust`, `compiler_cvm_cycle_reclaim`, `compiler_managed_graph_oracle`, `compiler_managed_graph_runtime`, and repeated runtime source lists across test targets.
- `tests/compiler/check_mir_native_direct_own.cmake`: Expanded ownership checks.
- `tests/compiler/test_mir_x86_64_direct_int.c`: Added Windows `CreateProcess`, timeout, child termination, and linker stderr diagnostics for intermittent `observe=-3`.
- `tests/runtime/test_arc_gc.c`, `tests/runtime/test_native_class.c`: Expanded lifecycle assertions.

## 3. Recovered Untracked Implementation & Documentation Files

### Cursor-created docs
- `docs/audits/cross-backend-ownership-audit.md`
- `docs/audits/cycle-collector-correctness-audit.md`
- `docs/audits/native-observe-link-reproducibility.md`
- `docs/benchmarks/managed-runtime-performance.md`
- `docs/research/casprix-memory-management-architecture.md`
- `docs/research/unified-managed-runtime-contract.md`

### Cursor-created tests
- `tests/compiler/check_cvm_cycle_reclaim.cmake`
- `tests/compiler/managed_graph_oracle.py`
- `tests/runtime/test_arc_robust.c`
- `tests/runtime/test_managed_graph.c`

### Pre-existing / scratch untracked files (preserved untouched, NOT committed)
- `docs/research/phase0_architecture_audit/`
- `docs/research/phase1_compiler_correctness/`
- `tests/runtime_local/`
- `fixture_cvm_scalar_semantics`, `fixture_cvm_scalar_semantics.c`
- `tmp_hl.c`, `tmp_mir_native_add.cpx`
- Root stray binaries: `cycle`, `fields`, `fresh`, `ret`, `share` (plus ignored/existing `.exe` files)

## 4. Completed vs. Partial vs. Missing Work

| Area | Status | Notes |
| --- | --- | --- |
| CVM cycle leak fix (`mem_arc_release`) | Implemented, needs Step 1/4 verification | Reclaims cycles via `cvm_arc_release_managed` + `cvm_class_dtor` + teardown collect |
| Bacon-Rajan cycle GC edge fixes | Implemented, needs Step 2/4 verification | `cycle_scan_black`, already-black child restore, white-parent restore |
| Generated-C calloc stub removal | Implemented, needs verification | Emits `casprix_native_obj_alloc` + static offsets |
| Legacy native class scanner/cycle-clear | Implemented, needs verification | Needs audit of scope & limitations |
| `runtime/memory/arc.h` contract comments | Partial / outdated | Outdated comment noted in architecture doc claiming `arc_release` registers suspects |
| Graph oracle & robust ARC tests | Implemented, needs audit | Inspect negative traces and 100/1000/10000 cycle iterations |
| Codebase restructuring | Not started | Duplicated CMake source lists, `pipeline.c` inline runtime list, large `mir_lower.c` (1851L) and `mir_x86_64_direct.c` (1162L) |
| Architecture & development guides | Not started | Missing `docs/architecture/{memory-management,compiler-overview,development-guide}.md` |
| Windows/WSL full & sanitizer verification | Not run on current tree | Need fresh full runs + exact candidate export verification |
| Intermittent `observe=-3` | Diagnostics added, unresolved | Root cause not yet captured |

## 5. Continuation Order

1. Incremental Windows build and focused smoke CTest in `build/dev`.
2. Inspect and finalize `arc.h`, `native_class.*`, `test_managed_graph.c`, `test_arc_robust.c`, `managed_graph_oracle.py`; commit recovered work cleanly in 4 logical commits.
3. Behavior-preserving restructuring: CMake `OBJECT` library deduplication, `pipeline.c` helper extraction, `mir_lower.c` ownership extraction, `mir_x86_64_direct.c` cohesive extraction.
4. Full Windows regular CTest, WSL System V sanitizer CTest, performance/stability benchmarks, and exact `git archive` candidate export verification.
5. Write `docs/architecture/{memory-management,compiler-overview,development-guide}.md` with 5 real compiler-generated traces and update `docs/development/current-state.md`.
