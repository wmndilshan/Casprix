# Casprix Development Current State & Handover

- **Last updated**: 2026-12-22
- **Active branch**: `feat/managed-data-types` (local only; NOT pushed or merged)
- **Pinned checkpoint branch**: `feat/unified-managed-runtime` at `0469593937173a83c5601b6f4629a5b2afffc3ce` (`tree=fc6a8e2c9b8f353fb994a3247fa464d198e31d8c`, local only; NOT pushed or merged)
- **Remote `origin/main`**: `b8536e45a9828c4c5f2c62436545a5897a3ea5df`
- **Base recovered commit**: `1d7b5344fbd835c2b21bdcc38c172af5eedb1fd6`

## Local Commits Above `1d7b534`

### Phase 1 — `feat/unified-managed-runtime` (pinned at `0469593`)
1. `1d6b6b8` — `fix(runtime): unify ARC suspect registration and cycle collector edge restoration`
2. `3e5e301` — `feat(backend): connect generated-C, --native, and legacy native to shared class ARC`
3. `89c2fba` — `test(runtime): add CVM cycle reclaim, graph oracle, robustness, and link diagnostics`
4. `5ee55eb` — `docs: record interrupted-work recovery, runtime contract, and audits`
5. `d84b0f0` — `refactor(build): share CVM exec object library and deduplicate test targets`
6. `2b3999b` — `refactor(driver): deduplicate inline runtime source and include setup`
7. `d674230` — `refactor(mir): extract ownership lowering into mir_lower_ownership.c`
8. `fe8339d` — `refactor(backend): extract ABI and frame planning into mir_x86_64_direct_frame.c`
9. `0469593` — `docs(architecture): add memory management, compiler overview, and development guide`

### Phase 2 — `feat/managed-data-types` (branched from `0469593`)
10. `4932b45` — `docs(audit): record managed data types matrix and shared runtime contract`
11. `2a4e4e3` — `feat(mir): add MirAllocKind, fix CVM array header collision and slice ARC hazard`
12. `583a29e` — `feat(runtime): add managed ARC strings across CVM, direct native, and generated C`
13. `8c88431` — `chore(cleanup): add ELF GNU-stack note to simd_kernels.asm and remove dead closure helper`
14. `185ae3a` — `test(runtime): extend managed graph oracle with cross-type class-array-string cycle`
15. `530fae4` — `docs: document managed arrays, strings, slices, benchmarks, and future optimization research`
16. This commit — `docs(handover): update current-state with managed data types verification manifest`

## Milestone Summary

- **Phase A (`feat/unified-managed-runtime` `0469593`)**:
  - Windows `build/dev` regular CTest (`-j 4`): 105/106 PASS, 6 historically disabled, 1 timeout `#84 compiler_mir_native_direct_int` (3600s; monolithic `libcasprix_runtime.a` link time ~5500s across 61 cases). `#92 compiler_mir_x86_64_direct_int` passed (1438 observe checks, 0 `observe=-3` failures).
  - WSL Ubuntu `build/wsl_unified_san` (ASan+UBSan+LSan): 25/25 focused + 76/78 remaining fast + 2/2 solo reruns (`test_cvm_integer_arithmetic_{computed_goto,switch}`) = **103/103 non-differential PASS**, 0 leaks, 0 ASan/UBSan errors.
  - Detached local clone exact export of `0469593`: **11/11 core CTests PASS** (7.02s).
- **Milestone 1 (`2a4e4e3` — Arrays, `MirAllocKind`, Slice Hazard)**:
  - Fixed historical CVM heap-array crash (`0xC0000005`): layout is now `[meta* @ 0][int64_t len @ 8][8B elems @ 16...]`, overflow-checked size `(count + 2) * 8`, `<= 64` tracked managed offsets, index bias `+2` (static arrays and slices stay `+0`), 8-byte stride on `MIR_GET_ELEM_PTR` for `MIR_ALLOC_ARRAY`.
  - Replaced brittle `$`/`_`-only alloc checks with `MirAllocKind` (`MIR_ALLOC_CLASS`, `MIR_ALLOC_ARRAY`, `MIR_ALLOC_CLOSURE`, `MIR_ALLOC_VAR`).
  - Added `EXPR_ARRAY_LITERAL` to `mir_lower_expr_transfers_fresh_arc` and removed `TYPE_SLICE` from `mir_lower_type_is_arc_class`.
- **Milestone 2 (`583a29e` — Managed ARC Strings)**:
  - Added `runtime/memory/native_string.{h,c}` (`[ArcHeader(ARC_FLAG_ACYCLIC)][char data[len + 1]]`).
  - Wired `MIR_CONST_STRING` through `mir_liveness.c`, `mir_regalloc.c`, `mir_x86_64_direct_frame.c`, `mir_backend_caps.c` (including `direct_ptr_class` returning `2`), `mir_x86_64_direct.c`, `mir_c_backend.c`, `cvm_engine.c`, and `pipeline.c`.
  - Released fresh temporary string operands in `mir_lower.c:lower_binary`; emitted `MIR_CMP_EQ(eq, false)` for string `!=`.
  - Deferred `owner_vm` severing in `cvm_state_destroy` until after teardown collection/reclaim and untracked leaf children (`!ch->destructor && arc_strong_count <= 1`) before release in `cvm_class_dtor` and `cvm_class_cycle_clear`.
- **Milestone 3A (`8c88431` — K1 Cleanups)**:
  - Added ELF-only `%ifidn __OUTPUT_FORMAT__, elf64` / `section .note.GNU-stack noalloc noexec nowrite progbits` to `runtime/math/simd_kernels.asm`.
  - Removed dead static `lower_lambda_closure_handle_type` from `src/compiler/ir/mir_lower.c`.
- **Milestone 3B (`185ae3a` — Phase L Cross-Type Graph Oracle)**:
  - Added `cross_type_cycle` (`Node -> {S1, Arr}`, `Arr -> B`, `B -> {A, S2}`) to `tests/runtime/test_managed_graph.c` and `tests/compiler/managed_graph_oracle.py`.
- **Milestone 3C (Stability & Benchmarks, `docs/benchmarks/managed-runtime-performance.md`)**:
  - Stability 100 / 1,000 / 10,000 iterations all PASS with `live_delta=0` and exact destroy counts (strings 0, array cycle 2N, cross-type 3N).
  - 5-run medians (Windows MinGW GCC 12.2.0 `-O2`): `string_alloc_release` 185.1ns, `string_concat_release` 191.8ns, `array_alloc_release` 427.3ns, `cross_type_cycle_reclaim` 3564.2ns.
- **Milestone 3D (`530fae4` — Docs & Real Traces)**:
  - Updated `docs/architecture/{memory-management,compiler-overview,development-guide}.md` and `docs/benchmarks/managed-runtime-performance.md` with real MIR/asm/CVM traces and Phase Q future optimization research (documented only, not implemented).

## Verification Manifest (`feat/managed-data-types`)

| Target / Commit | Platform | Config | Suite | Result | Log / Notes |
| --- | --- | --- | --- | --- | --- |
| `530fae4` | Windows x64 | `build/dev` Debug (MinGW 12.2, Ninja) | Build all targets | PASS (180/180) | Zero warnings in touched files |
| `530fae4` | Windows x64 | `build/dev` Debug | 22 key runtime/compiler/backend/managed-type CTests (`-j 1`) | **22/22 PASS** (654.52s) | Includes `compiler_managed_arrays` (262.00s, 32/32 cells) & `compiler_managed_strings` (248.45s, 32/32 cells) |
| `530fae4` | WSL Ubuntu (SysV AMD64) | `build/wsl_unified_san` Debug (`address,undefined`) | Build all targets + ELF stack check | PASS (100%) | `build/wsl_unified_san/build_managed_types.log`; **`ZERO_GNU_STACK_WARNINGS`**; `readelf -lW` confirms `GNU_STACK = RW` on `casprix` & `tests/bench_simd` |
| `530fae4` | WSL Ubuntu (SysV AMD64) | `build/wsl_unified_san` Debug (ASan+UBSan+LSan) | 22 key CTests (`-j 1`) | **21/22 PASS**, 1 Timeout (560.61s) | `build/wsl_unified_san/ctest_managed_types_san.log`; 0 ASan/UBSan/LSan errors. `#101 compiler_managed_strings` timed out at 180s on `str_in_cycle direct O0` during host WSL stall (`vmmem` 4.34 GB RSS, `com.docker.build` active) |
| Final `HEAD` | Windows x64 | `build/export_managed_types` detached local clone | 14 core CTests (`-j 1`) | Run immediately after this commit | Use detached clone (`.gitattributes` marks `tests/` `export-ignore`) |

## Preserved Unrelated Untracked Files (NOT committed)
- `docs/research/phase0_architecture_audit/`
- `docs/research/phase1_compiler_correctness/`
- `tests/runtime_local/`
- `fixture_cvm_scalar_semantics`, `fixture_cvm_scalar_semantics.c`
- `tmp_hl.c`, `tmp_mir_native_add.cpx`
- Root stray binaries: `cycle`, `fields`, `fresh`, `ret`, `share`

## Known Remaining Limitations
1. Windows `#84 compiler_mir_native_direct_int` timed out at 3600s on `0469593` due to monolithic `libcasprix_runtime.a` link times (~5500s across 61 cases).
2. WSL `#101 compiler_managed_strings` (`str_in_cycle direct O0`) hit 180s compile timeout during a host-side WSL stall (`vmmem` 4.34 GB, `com.docker.build` active); rerun solo once WSL is idle.
3. Historical intermittent Windows `observe=-3` linker flake did not reproduce (0 occurrences across runs); diagnostics remain in place, root cause unresolved.
4. `strbuf`, closures (`MIR_ALLOC_CLOSURE`), heap-boxed captures (`MIR_ALLOC_VAR`), `MIR_DROP`, explicit `&Class` params, owning slice views, and general runtime bounds checks remain explicitly unsupported / not ready.
5. Managed array literals support up to 64 tracked managed element offsets with fixed 8-byte slots and no dynamic resize.
6. Legacy AST backend string concatenation emits `nuwan_string_concat` (unresolved on minimal runtime links).
7. Runtime is not fully thread-safe (`g_arc_stats`, suspect buffer, and metadata intern lists are unsynchronized).

## Reproduction Commands

```powershell
# Windows detached local clone exact candidate verification
git clone --no-checkout . build/export_managed_types
git -C build/export_managed_types checkout --detach HEAD
cmake -S build/export_managed_types -B build/export_managed_types/build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/export_managed_types/build -j 4
ctest --test-dir build/export_managed_types/build --output-on-failure -R "^(test_arc_gc|test_native_class|test_native_string|test_managed_graph|test_arc_robust|compiler_cvm_cycle_reclaim|compiler_managed_graph_oracle|compiler_managed_graph_runtime|CVM_backend_capabilities_computed_goto|CVM_backend_capabilities_switch|CVM_class_metadata_identity|compiler_managed_arrays|compiler_managed_strings|compiler_suite)$" -j 1
```

```bash
# WSL solo rerun of compiler_managed_strings once WSL is idle
cd /mnt/d/Nuwan/Casprix
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
ctest --test-dir build/wsl_unified_san --output-on-failure -R "^compiler_managed_strings$" -j 1
```

## Next Concrete Action
Run the detached local clone exact candidate export verification on this commit, clean up temporary directories, and await explicit user authorization before pushing or merging either local branch.
