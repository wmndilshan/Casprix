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
21. This commit — `docs: document native build optimization, scalable arrays, slice lifetime safety, and handover`

## Key Verification Evidence

- **Native link optimization (`6a85c8a`)**:
  - `libcasprix_managed_rt.a`: 146,452 bytes (10 members before `native_array.c`, 11 after) vs `libcasprix_runtime.a`: 1,435,696 bytes (80 members).
  - Windows end-to-end `--mir-native-direct -O0` speedups vs `no_env` inline `.c`: `int_arith` 12,686→292 ms (43.4×), `func_call` 9,491→688 ms (13.8×), `managed_class` 9,677→278 ms (34.8×), `managed_str_arr` 11,781→319 ms (36.9×).
  - **`#85 compiler_mir_native_direct_int`: PASSED in 982.72s** (closed the historical 3600s Windows timeout!).
  - `compiler_native_link_failure_integrity`: PASS (2.05s).
- **Scalable `native_array` & bounds checks (`3ca87d4`)**:
  - `test_native_array`: PASS (7.85s) — lengths 0, 1, 63, 64, 65, 128, 1,024, 10,000 managed elements + cycles + O(1) metadata + shared refs.
  - 4 subprocess abort checks (`oob_pos`, `oob_neg`, `oob_empty`, `overflow`): all aborted cleanly with `NATIVE ARRAY ERROR:`.
  - `compiler_managed_arrays` (40/40 cells incl. 70-element managed array cycle & 3 OOB negative tests): PASS in **55.58s** (down from 262.00s).
  - `compiler_managed_strings` (32/32 cells): PASS in **61.75s** (down from 248.45s).
  - 70-element stability (`100` / `1,000` / `10,000`): all PASS, `live_delta=0`, `destroys=2N`, `infos=0`.
- **Borrowed slice lifetime safety (`2e96dc4`)**:
  - `compiler_slice_lifetime`: PASS (23.01s) — 16/16 positive cross-backend cells + 4 negative compile-time rejections (return local slice, move while sliced, reassign while sliced, store slice in class field).
- **Expanded graph oracle (`585e69e`)**:
  - `test_managed_graph` (0.96s), `compiler_managed_graph_oracle` (16.10s), `compiler_managed_graph_runtime` (2.11s): 3/3 PASS (incl. `large_array_cycle` 128 elements & `multi_component_cycle`).
  - 200-trial deterministic randomized self-check (`--seed 20261222 --random-trials 200`): PASS.
- **WSL Ubuntu status**:
  - Previous run (`530fae4`, `build/wsl_unified_san`): `ZERO_GNU_STACK_WARNINGS`, `GNU_STACK = RW`, 21/22 PASS, 0 ASan/UBSan/LSan errors (`#101 compiler_managed_strings` timed out on `str_in_cycle direct O0` during host WSL stall).
  - Bounded WSL probe during this session (`wsl -d Ubuntu --exec echo WSL_ALIVE`) timed out (>15s); did not disrupt unrelated Docker/`vmmem` processes.
- **Final Windows key suite & detached local clone export**: run immediately after this docs commit.

## Preserved Unrelated Untracked Files (NOT committed)
- `docs/research/phase0_architecture_audit/`
- `docs/research/phase1_compiler_correctness/`
- `tests/runtime_local/`
- `fixture_cvm_scalar_semantics`, `fixture_cvm_scalar_semantics.c`
- `tmp_hl.c`, `tmp_mir_native_add.cpx`
- Root stray binaries: `cycle`, `fields`, `fresh`, `ret`, `share`

## Known Remaining Limitations
1. WSL remains stalled on host (Docker/`vmmem`); re-run WSL sanitizer build & suite once WSL is idle.
2. Legacy AST backend string concatenation now links cleanly (`nuwan_string_concat` in `libcasprix_managed_rt.a`) but crashes at runtime (`0xC0000005` — separate `asmgen.c` calling-convention bug).
3. `strbuf` (lexed/parsed only), closures (`MIR_ALLOC_CLOSURE` / `MIR_ALLOC_VAR`), `MIR_DROP`, explicit `&Class` params, owning slice views, slice length bounds checks, dynamic array resizing, and packed narrow primitive heap arrays remain unsupported / future work.
4. Historical intermittent Windows `observe=-3` linker flake did not reproduce (0 occurrences); root cause unresolved.
5. Runtime is single-threaded (`g_arc_stats`, suspect buffers, and metadata intern lists are unsynchronized).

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
