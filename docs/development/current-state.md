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
16. `8ab97a2` — `docs(handover): update current-state with managed data types verification manifest`

### Phase 3 — Hardening, Native Build Optimization & Lifetime Safety
17. `6a85c8a` — `perf(build): add lightweight casprix_managed_rt archive and exe-relative runtime discovery`
18. `3ca87d4` — `feat(runtime): add scalable native_array runtime, remove 64-offset cap, and add bounds checks`
19. `2e96dc4` — `feat(sema): enforce borrowed slice lifetime safety and non-escaping interior pointers`
20. `585e69e` — `test(runtime): expand graph oracle with 128-element native array and multi-component cycles`
21. `24d8b15` — `docs: document native build optimization, scalable arrays, slice lifetime safety, and handover`

### Phase R — Complete Managed Memory Semantics, Typed Storage & Runtime Scalability
22. `728c365` — `fix(legacy): route legacy native strings through ARC native_string runtime`
23. `f944e22` — `perf(gc): use iterative worklists, fix Phase 3 suspect UAF, and add adaptive fruitless backoff`
24. `ac2d14d` — `feat(arrays): add packed typed primitive heap arrays and byte-level layout oracle`
25. `551297c` — `feat(slices): add symbol-identity borrow provenance and checked slice range/index bounds`
26. `fdb3a0b` — `test(build): add runtime packaging and exe-relative archive discovery regression`
27. `d9e1f2f` — `docs: update Phase R architecture, benchmarks, readiness assessment, and handover`
28. `d0dec82` — `fix(mir): include <limits.h> for INT_MAX in mir_builder.c`
29. `84859ff` — `fix(sema): initialize has_heap_array_elem_type and heap_array_elem_type in add_symbol`
30. `e251e5d` — `fix(ast): initialize and clone ArrayLiteralExpr.element_type`
31. `03ad0a1` — `fix(legacy): enforce 16-byte stack alignment around scope drop calls`
32. `2ad5eac` — `fix(legacy): preserve rax return value across string concat/eq calls`
33. This commit — `docs(handover): record WSL ASan/UBSan/LSan 25/25 pass and sanitizer-found fixes`

## Key Verification Evidence

- **Legacy native string crash fix (`728c365`)**:
  - `asmgen.c` routed `TYPE_STRING` literals/concat/eq through `casprix_native_str_*` with 16-byte stack alignment; removed `TYPE_SLICE` from legacy `DROP_ARC`.
  - `compiler_managed_strings` (incl. `legacy_str_concat` returning 11): PASS (53.19s).
- **Cycle collector optimization & Phase 3 UAF fix (`f944e22`)**:
  - Fixed real pre-existing heap-use-after-free in `cycle_gc.c` Phase 3 (`len = 10000 > max_suspects = 4096`).
  - Replaced all 6 recursive walkers with iterative dynamic `CycleWorklist`s; verified 10,000-node deep cycle collected iteratively.
  - Adaptive fruitless backoff eliminated $\Theta(N^2)$ scan blowup: `N=1024` `68,761.7→1,942.7 µs` (35.4×), `N=2048` `321,727.2→3,707.2 µs` (86.8×), `N=10,000` `13,159.3 µs` (`1.32 µs/node`, 17 collections).
  - 9/9 Milestone 2 tests PASS (48.03s).
- **Packed typed primitive heap arrays (`ac2d14d`)**:
  - `test_array_layout_oracle`: PASS (2.73s) — 99 allocations across 9 scalar types × 11 lengths (`0..10000`), `len=10000: i8=10016 B` vs `80016 B` unpacked (**7.99×**), `i16=20016 B`, `i32=40016 B`, `i64=80016 B`.
  - `compiler_managed_arrays` (incl. `packed_i8`, `packed_u8`, `packed_i16`, `packed_i32`, `packed_bool`, 70-elem cycle, 3 OOB aborts/traps): PASS (140.92s).
- **Symbol-identity borrow provenance & checked slice bounds (`551297c`)**:
  - `Symbol* borrow_of_sym` + `ownership_unbind_loan` + `add_borrow_sym` + `var_map` block-exit restoration and `array_elem_dt` propagation.
  - Checked `casprix_native_slice_range_check`, `casprix_native_slice_subrange_check`, and `casprix_native_slice_bounds_check` (native abort + CVM trap code 7).
  - `compiler_slice_lifetime` (7 positive cases × 4 backends × O0/O2 incl. empty, nested, alias, shadowed owner, packed `i8` + 5 compile-time rejections + 4 runtime abort/trap checks): PASS (99.34s).
- **Runtime packaging & independent graph oracle (`fdb3a0b`)**:
  - `compiler_runtime_packaging`: PASS (4.67s) — exe-relative discovery from unrelated CWD, `CASPRIX_RUNTIME_LIB` override, and `.casprix-sanitizers` mismatch rejection.
  - `managed_graph_oracle.py --self-check --seed 20261222 --random-trials 500`: PASS.

- **Windows `build/dev` key suite (`d9e1f2f`)**:
  - 29/29 PASS in **570.60s** (`test_arc_gc`, `test_native_class`, `test_native_string`, `test_native_array`, `test_array_layout_oracle`, `test_managed_graph`, `test_arc_robust`, `MIR_VERIFY_corpus`, `CVM_JIT_tierup`, `CVM_backend_capabilities_*`, `CVM_class_metadata_identity`, `CVM_o0_scalar_semantics`, `compiler_suite`, `compiler_frontend_lifecycle`, `compiler_native_link_failure_integrity`, `compiler_cvm_cycle_reclaim`, `compiler_managed_graph_{oracle,runtime}`, `compiler_mir_x86_64_direct_{call,abi,mem,own}`, `compiler_mir_regalloc`, `compiler_neg_conditional_use_after_move`, `compiler_managed_{arrays,strings}`, `compiler_slice_lifetime`, `compiler_runtime_packaging`).
- **WSL Ubuntu Linux ASan + UBSan + LeakSanitizer (`2ad5eac`, `build/wsl_unified_san`)**:
  - **25/25 PASS** (zero ASan/UBSan/LSan errors or leaks!):
    - Caught & fixed missing `<limits.h>` in `mir_builder.c` (`d0dec82`).
    - Caught & fixed uninitialized `has_heap_array_elem_type` (`0xBE`) in `symtable.c:add_symbol` (`84859ff`) and initialized/cloned `ArrayLiteralExpr.element_type` in `ast.c` (`e251e5d`).
    - Caught & fixed 8-byte stack misalignment in `asmgen.c:emit_scope_drops` (`03ad0a1`).
    - Caught & fixed real heap-UAF / double-release & truthy-pointer bug in `asmgen.c` string concat/eq where `pop rax` clobbered the return value (`2ad5eac`; added `c == "wrong"` negative check).
    - Verified `compiler_managed_arrays` (134.95s), `compiler_slice_lifetime` (93.58s), `compiler_runtime_packaging` (3.85s), `compiler_managed_strings` (45.04s — closes the historical WSL `str_in_cycle` stall!), `compiler_frontend_lifecycle` (1.02s), `test_native_array`, `test_array_layout_oracle`, `test_managed_graph`, and all remaining core runtime/CVM/MIR tests.

## Phase N — Ownership-Aware Optimization Readiness Assessment

Current compiler foundations that are **ready** for future optimization research:
- Explicit `MirAllocKind` (`CLASS` / `ARRAY` / `CLOSURE` / `VAR`), packed element layout metadata, and checked bounds contracts.
- Single shared `MemoryManager`, iterative O(N) Bacon–Rajan cycle collector with Phase 3 UAF fixed, and independent 500-trial graph oracle.
- Fixed-point interprocedural capture summaries in `mir_backend_caps.c` and symbol-identity lexical borrow tracking in `ownership_check.c`.
- Verified Linux System V AMD64 ASan/UBSan/LeakSanitizer baseline (25/25 PASS on `2ad5eac`).

Prerequisites **still missing** before enabling aggressive ARC elision or stack promotion:
1. Alias analysis & SSA-level lifetime ranges across CFG merges/loops (current `ownership_check.c` is lexical; `mir_lower.c` emits paired `arc.retain`/`arc.release`).
2. Formal single-owner proof for non-escaping managed arrays/classes before stack promotion (destructor/cycle-suspect invariants must remain exact).
3. Optional immortal-literal flag for string constants (`ArcHeader`) while preserving `live_objects == 0` contracts.
4. `MIR_DROP`, explicit `&Class` params, `strbuf`, and managed closures remain unimplemented.

## Known Remaining Limitations
1. `strbuf` (lexed/parsed only), closures (`MIR_ALLOC_CLOSURE` / `MIR_ALLOC_VAR`), `MIR_DROP`, explicit `&Class` params, owning slice views, and dynamic array resizing remain unsupported / future work.
2. Historical intermittent Windows `observe=-3` linker flake did not reproduce (0 occurrences); root cause unresolved.
3. Runtime is single-threaded (`g_arc_stats`, suspect buffers, and metadata intern lists are unsynchronized).
4. Two pre-existing unused-function warnings remain in `src/compiler/codegen/asmgen.c` (`closure_call_arg_type`, `emit_closure_call_arg`).

## Reproduction Commands

```powershell
# Windows detached local clone exact candidate verification
git clone --no-checkout . build/export_hardened
git -C build/export_hardened checkout --detach HEAD
cmake -S build/export_hardened -B build/export_hardened/build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/export_hardened/build -j 4
ctest --test-dir build/export_hardened/build --output-on-failure -R "^(test_arc_gc|test_native_class|test_native_string|test_native_array|test_managed_graph|test_arc_robust|compiler_cvm_cycle_reclaim|compiler_managed_graph_oracle|compiler_managed_graph_runtime|CVM_backend_capabilities_computed_goto|CVM_backend_capabilities_switch|CVM_class_metadata_identity|compiler_managed_arrays|compiler_managed_strings|compiler_slice_lifetime|compiler_neg_conditional_use_after_move|compiler_suite)$" -j 1
```

```bash
# WSL sanitizer rebuild & verification once WSL is idle
cd /mnt/d/Nuwan/Casprix
cmake -S . -B build/wsl_unified_san -DCMAKE_BUILD_TYPE=Debug -DCASPRIX_SANITIZERS=address,undefined
cmake --build build/wsl_unified_san -j 4
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
ctest --test-dir build/wsl_unified_san --output-on-failure -R "^(test_arc_gc|test_native_class|test_native_string|test_native_array|test_managed_graph|test_arc_robust|compiler_managed_arrays|compiler_managed_strings|compiler_slice_lifetime|compiler_cvm_cycle_reclaim|compiler_managed_graph_oracle|compiler_managed_graph_runtime|CVM_backend_capabilities_computed_goto|CVM_backend_capabilities_switch|compiler_suite)$" -j 1
```
