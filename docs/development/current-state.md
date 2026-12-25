# Casprix Development Current State & Handover

- **Last updated**: 2026-12-25
- **Active branch**: `feat/complete-managed-ownership` (not merged; `origin` has it up to `640aca8`)
- **Verified commit**: `640aca8` (tree `fe02edc`); later commits change documentation only
- **Pushed base**: `8e26745`

## Commits of Phase S (above `8e26745`)

| Commit | Content |
| --- | --- |
| `e5ee6ea` | Cycle collector: lost suspects, dangling suspect when the buffer is full |
| `2f3b33f` | Cycle collector: weak references for buffered suspects, suspects added during a collection |
| `581d999` | Legacy backend: `&&` and `\|\|` short-circuit |
| `c3593ba` | Borrows, strbuf and closures on every MIR backend; type checks; CVM fixes |
| `9d3c136` | Shared test harness, closure and lifetime tests, two fuzzers |
| `9dc5b79` | Architecture documentation |
| `9993d96` | Compiler memory leaks |
| `ddc1a3e` | Module-level variables: run before `main`, released at exit; CVM extern trap |
| `1586de9` | Test fix (`rescued_suspect`) |
| `ee573b8` | Scope depth of `for-in` and `catch` variables |
| `640aca8` | Moving or dropping a module-level variable clears it |

`8e26745` did not compile. History before it is in `git log`.

## Recovery Matrix

| Area | Status | Evidence |
| --- | --- | --- |
| Baseline verification | VERIFIED | Full suite, see below |
| Explicit class borrowing | VERIFIED | `compiler_explicit_ownership.*` |
| Move semantics | VERIFIED | `compiler_explicit_ownership.*`, program fuzzer |
| Drop semantics | VERIFIED | `compiler_explicit_ownership.*`, program fuzzer |
| Slice ABI | VERIFIED | `compiler_slice_lifetime.*` |
| Strbuf | VERIFIED | `compiler_managed_strbuf.*`, `test_native_strbuf` |
| Noncapturing closures | VERIFIED | `compiler_managed_closures.*` |
| Scalar captures | VERIFIED | `compiler_managed_closures.*` |
| Managed captures | VERIFIED | `compiler_managed_closures.*` |
| Escaping closures | VERIFIED | `compiler_managed_closures.*` (fields, arrays, parameters, results) |
| Closure cycle collection | VERIFIED | `compiler_managed_closures.*`, graph fuzzer |
| Cross-type lifecycle tests | VERIFIED | `compiler_managed_graph_fuzz_*`, `compiler_managed_program_fuzz_*` |
| Codebase restructuring | PARTIALLY_IMPLEMENTED | `mir_lower.c` split into ABI, closure and strbuf files; `semantic.c` still has about 5,000 lines |
| Final verification | VERIFIED | See below |

## Verification of `640aca8`

| Platform | Build | Result |
| --- | --- | --- |
| Windows x64, MinGW GCC 12.2, Debug | Detached clone `build/export_phase_s` | 153 of 153 enabled tests pass, 1,381 s with 5 jobs |
| WSL Ubuntu x64, GCC, Debug | Copy of the same sources | 153 of 153 enabled tests pass, 223 s with 7 jobs |
| WSL Ubuntu x64, GCC, Debug, ASan + UBSan + LSan | Copy of the same sources | 154 of 154 enabled tests pass, 1,532 s with 5 jobs |

Six tests that need the Skia GUI are disabled everywhere. Logs:
`build/export_phase_s.test.log` and, inside WSL,
`/var/tmp/casprix_san2/run2.txt`.

Sanitizers found these defects during the phase, all fixed: compiler leaks in
147 test programs, a use after free in the `for-in` analysis, unreleased and
twice-released module-level variables, and a null dereference in the CVM.

## Decisions

- Captures are by value. A capture that would need a shared variable is rejected.
- Managed parameters are released by the callee; `&T`, receivers and extern
  arguments are lent. See `docs/architecture/memory-management.md`, section 2.3.
- A form that a MIR backend cannot lower is a compile error. No fallback to
  another backend.

## Known Defects and Limits

The full list is Part 6 of `docs/architecture/memory-management.md`. The ones
that give a wrong result without an error:

1. Legacy backend (the default): module-level variables read as zero inside
   functions when the program also has `main`.
2. `make()[0] = x` leaks the temporary array.
3. Returning capturing closures with the legacy backend is not checked.
4. The runtime is not thread-safe and does not detect use from several threads.

## Next Action

1. Fix item 1 above in `src/compiler/codegen/asmgen.c`: top-level declarations
   are given stack slots in `main`, but functions read `__var_<name>`.
2. Virtual dispatch on the MIR backends (`method_owner` in `mir_lower.c`
   rejects it now).
3. Then the optimization roadmap in Part 7 of the memory document. The two
   fuzzers and the `unreclaimed=0` check are the safety net it needs.

## Reproduction Commands

```powershell
cmake -S . -B build/dev -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/dev -j 5
ctest --test-dir build/dev -j 5 --output-on-failure          # everything
ctest --test-dir build/dev -j 6 --output-on-failure -L managed
```

```bash
# Linux, from a checkout on a native filesystem
cmake -S . -B build/san -DCMAKE_BUILD_TYPE=Debug -DCASPRIX_SANITIZERS=address,undefined
cmake --build build/san -j 5
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
ctest --test-dir build/san -j 5 --output-on-failure
```

Do not rebuild while a test run uses the same build directory. Native tests need
free space on the temporary drive: a nearly full one coincided with an
unexplained C compiler failure in `compiler_native_integer_semantics`, which
passed when repeated.
