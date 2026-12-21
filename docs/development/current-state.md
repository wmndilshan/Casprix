# Casprix Development Current State & Handover

- **Last updated**: 2026-12-21
- **Branch**: `feat/unified-managed-runtime` (local only; NOT pushed or merged)
- **Base HEAD (recovered)**: `1d7b5344fbd835c2b21bdcc38c172af5eedb1fd6`
- **Remote `origin/main`**: `b8536e45a9828c4c5f2c62436545a5897a3ea5df`
- **Milestone**: Steps 1–5 complete; Step 4.4 exact candidate export runs immediately after this docs commit.

## Completed Commits on `feat/unified-managed-runtime`

1. `1d6b6b8` — `fix(runtime): unify ARC suspect registration and cycle collector edge restoration`
2. `3e5e301` — `feat(backend): connect generated-C, --native, and legacy native to shared class ARC`
3. `89c2fba` — `test(runtime): add CVM cycle reclaim, graph oracle, robustness, and link diagnostics`
4. `5ee55eb` — `docs: record interrupted-work recovery, runtime contract, and audits`
5. `d84b0f0` — `refactor(build): share CVM exec object library and deduplicate test targets`
6. `2b3999b` — `refactor(driver): deduplicate inline runtime source and include setup`
7. `d674230` — `refactor(mir): extract ownership lowering into mir_lower_ownership.c`
8. `fe8339d` — `refactor(backend): extract ABI and frame planning into mir_x86_64_direct_frame.c`
9. Docs commit (this commit) — `docs(architecture): add memory management, compiler overview, and development guide`

## Restructuring Before / After Measurements

| File / Area | Before | After | Benefit |
| --- | ---: | ---: | --- |
| `tests/CMakeLists.txt` | ~1161 lines | 986 lines (+`casprix_cvm_exec_objs`) | Compiled 9 CVM/ARC/GC sources once instead of 9×; removed duplicated lists |
| `src/driver/pipeline.c` | Duplicated 8-source inline runtime arrays & `-I` flags | Single `append_inline_runtime_{sources,includes}` helpers | Single source of truth for inline runtime linkage |
| `src/compiler/ir/mir_lower.c` | 2120 lines (mixed) | 1764 lines + `mir_lower_ownership.c` (94) + `mir_lower_internal.h` (30) | Clean ownership/ARC lowering boundary |
| `src/compiler/ir/mir_x86_64_direct.c` | 1220 lines (mixed) | 897 lines + `mir_x86_64_direct_frame.c` (272) + `mir_x86_64_direct_internal.h` (17) | Clean ABI, layout, and frame-planning boundary |
| `src/compiler/ir/mir_backend_caps.c` | MinGW `%zu`/`%u` format warnings | Zero warnings (`%llu` casts) | Clean Windows compile |
| `runtime/memory/arc.h` | Outdated suspect-registration comment | Accurate low-level vs. `mem_arc_release` contract comment | Prevents misuse |
| `Makefile` `MIR_SOURCES` | Missing 5 files (`caps`, `liveness`, `regalloc`, `direct`, `pipeline`) | Synchronized with `CMakeLists.txt` | Eliminated build-file drift |

## Verification Manifest

| Target / Commit | Platform | Config | Suite | Result | Log / Notes |
| --- | --- | --- | --- | --- | --- |
| `fe8339d` | Windows x64 | `build/dev` Debug (MinGW 12.2, Ninja) | Build all targets | PASS (62/62) | Zero warnings in extracted files |
| `fe8339d` | Windows x64 | `build/dev` Debug | Full regular CTest (`-j 4`) | **105/106 PASS**, 1 Timeout, 6 Disabled | `build/dev/ctest_full_windows.log`; `#84 compiler_mir_native_direct_int` hit 3600s under `-j 4` contention |
| `fe8339d` | Windows x64 | `build/dev` Debug | `compiler_mir_x86_64_direct_int` solo | PASS (172.22s) | 1438 observe checks, 0 `observe=-3` failures |
| `fe8339d` | Windows x64 | `build/dev` Debug | Stability (100/1k/10k) + 5-run bench | PASS | `live_delta=0`, exact destroys (200/2000/20000); see `docs/benchmarks/managed-runtime-performance.md` |
| `fe8339d` | WSL Ubuntu (SysV AMD64) | `build/wsl_unified_san` Debug (`address,undefined`) | Build all targets | PASS (100%) | `build/wsl_unified_san/build.log` (GCC 13.3.0, NASM 2.16.01) |
| `fe8339d` | WSL Ubuntu (SysV AMD64) | `build/wsl_unified_san` Debug (ASan+UBSan+LSan) | 25 focused managed/CVM/JIT/direct-native/oracle tests | **25/25 PASS** (268.20s) | `build/wsl_unified_san/ctest_focused_san.log`; 0 leaks, 0 ASan/UBSan findings |
| Final `HEAD` | Windows x64 | `build/export_unified_candidate` | Exact `git archive` export rebuild & check | PENDING (Step 4.4) | Recorded in final engineering report |

## Preserved Unrelated Untracked Files (NOT committed)
- `docs/research/phase0_architecture_audit/`
- `docs/research/phase1_compiler_correctness/`
- `tests/runtime_local/`
- `fixture_cvm_scalar_semantics`, `fixture_cvm_scalar_semantics.c`
- `tmp_hl.c`, `tmp_mir_native_add.cpx`
- Root stray binaries: `cycle`, `fields`, `fresh`, `ret`, `share` (and ignored `.exe` files)

## Known Remaining Limitations
1. Intermittent historical Windows `observe=-3` linker flake did not reproduce (0 occurrences in all runs); enhanced diagnostics are in place, so root cause remains unresolved.
2. `compiler_mir_native_direct_int` timed out at 3600s when run concurrently with `mem`/`call`/`own` under `-j 4` on Windows; solo rerun was not repeated in this session.
3. Full 106-test WSL sanitizer suite beyond the 25 focused managed/CVM/JIT/direct-native/oracle tests was not rerun in this session.
4. `MIR_DROP`, explicit `&Class` params, managed strings/strbufs/slices/closures, and `$`/`_`-prefixed hidden allocation names remain explicitly unsupported on direct x86-64.
5. Runtime is not fully thread-safe (`g_arc_stats`, cycle suspect buffer, and class metadata intern lists are unsynchronized).
6. Pre-existing `-Wunused-function` warning on `lower_lambda_closure_handle_type` in `mir_lower.c:316` remains untouched.
7. Pre-existing `simd_kernels.asm.o` missing `.note.GNU-stack` linker warning on Linux remains untouched.

## Next Concrete Action
Run exact `git archive HEAD` candidate export verification (`build/export_unified_candidate`) and deliver final engineering report. Do NOT push or merge without explicit user authorization.
