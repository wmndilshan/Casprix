# Casprix Development Current State & Handover

- **Last updated**: 2026-12-26
- **Active branch**: `feat/mir-default-release-readiness` (local only, not pushed)
- **Started from**: `main` at `8c1989f`, which contains Phase T2 (pull request 24)
- **Default backend**: `--native`. `-DCASPRIX_DEFAULT_BACKEND=legacy` builds a
  compiler with the old default.

## Phase T3 Commits on This Branch

| Commit | Content |
| --- | --- |
| `9d91545` | `try`, `throw` and `finally` on every MIR backend; the legacy backend refuses them |
| `e4e2b3b` | Releasing a long chain of objects does not overflow the stack |
| `a8731d3` | Direct backend: frames of up to 64 KiB, with stack probes |
| `38b97a5` | GUI: cards keep their size when a page is laid out again |
| `9c9e903` | `--c-entry` with a `main` or throwing statements; lost output is reported |
| `1e9344f` | The audit keeps the evidence of a wrong result |
| `38b1a62` | Collector statistics and selectable policies |
| `d3bcd3b` | What each collection policy costs |
| `f3ca9b4` | `--arc-report` counts the retains that a pass could remove |
| `c91feff` | Constants for neighbouring array elements become one table |
| `f6601a3` | A message says why an executable could not be written |
| `526c0db` | The collector waits in proportion to the last collection |
| `fd91dc0` | Integer arithmetic is plain C where nothing has to be checked |
| `b2252b5` | GUI programs were run with the native backend. **The tested commit** |
| `81af7e8` | What escape analysis needs. Documentation only |
| `388cb7d` | The audit no longer takes a program that was cut off for a success |

The switch of the default is the last commit, alone on the local branch
`feat/mir-default-switch`.

## Wrong Results Fixed

- `try`/`throw` with the legacy backend crashed on Windows. It is refused now, and
  works with every other backend: `docs/architecture/exceptions.md`.
- A linked list of about 10000 objects overflowed the stack when it was released,
  on every backend. Tests: `long_list`, `long_list_thrown`.
- The GUI demo lost its header and tabs after the first click, with every
  backend. Test: `skia_layout_stability`.

## Status

Tested commit: `b2252b5`, tree `6609b2a2`, from clean checkouts. The commits after
it change documentation and the scripts in `tests/compat`, not the compiler or the
runtime. The three tests that use those scripts ran again with `388cb7d`, on
Windows and Linux, and passed. Every configuration has six more tests that are
disabled: programs for the GUI without a window to open.

| Area | Status | Evidence |
| --- | --- | --- |
| Whole suite, Windows, legacy default | PASSED | 243 of 243 |
| Whole suite, Windows, MIR default | PASSED | 243 of 243 |
| Interpreter with switch dispatch, Windows | PASSED | 113 of 113 tests with the label `cvm` or `vm` |
| Whole suite, Linux, legacy default | PASSED | 243 of 243 |
| Whole suite, Linux, MIR default | PASSED | 242 of 243 at first; the audit stopped a program that aborted, while WSL saved its crash dump. Passed with `388cb7d` |
| Whole suite, Linux, MIR default, ASan, LSan and UBSan | PASSED | 244 of 244. Leaks of legacy programs are not checked |
| Direct backend against spill-all | PASSED | Part of every run above: the harness, `compiler_managed_program_fuzz_*` |
| Programs of the repository | VERIFIED | `compiler_program_compatibility`; expectations in `tests/compat/manifest.json` |
| Exceptions | VERIFIED | `compiler_exceptions`, the program fuzzer; contract in `docs/architecture/exceptions.md` |
| GUI programs | VERIFIED by hand | The demo with `--native`: opened, typed into, three tabs, closed with exit code 0. The five test programs with a window open and close. No automatic test opens a window |
| Speed of programs and of compiling | IMPROVED | `docs/benchmarks/native-compile-time.md` |
| Collection policy | MEASURED, default changed | `docs/research/cycle-collection-policy.md` |
| `async` | EXPLICITLY_UNSUPPORTED | On every backend |

First runs that failed during the phase, all explained: program fuzzing of the
direct backend (frames over 4080 bytes, now supported); `compiler_exceptions` once
(four suspended processes from a test run that had been killed kept files open);
two new cases of `compiler_large_programs` (the legacy backend has no static
arrays; with spill-all the frame of 2500 branches is too large);
`compiler_program_compatibility` under load (the empty output below on Windows, and
on Linux an abort that took longer than 10 seconds because WSL saves a crash dump).

## The Empty Output: Explained

During Phase T2 the audit once saw a `--native` program
(`test_ranges_and_slices.cpx`, sanitizer build on Linux) end with exit code 0 and
no output. The cause found is in the audit, not in the compiler:

- `execFile` of Node closes the pipes when its time limit passes. If the program
  has already ended with 0, because the computer was busy, the result is a success
  with empty output.
- It happened again on Windows under load, three times in one run: legacy and
  native programs, 15 to 18 seconds with a limit of 10. All 20 repeats of the same
  executables were right.
- A program of three lines shows the same on Windows and Linux.
- `tests/compat/run_program.js` replaces it, with the test `compat_run_program`.

The first case left no evidence, not even its duration, so that it had this cause
is likely and not proven. 96,700 runs of that program on Linux in this phase were
right (33,850 of them with sanitizers).

## Default Backend

The default is `--native` since the last commit. The conditions for changing it:

| Condition | State |
| --- | --- |
| Programs of the repository run correctly | Yes |
| Exceptions on Linux | Yes, on every MIR backend |
| GUI on Windows | Yes, checked by hand |
| Whole suites with the MIR default, Windows and Linux | Yes |
| Sanitizers with the MIR default | Yes, no findings |
| The empty output | Reproduced and fixed: a fault of the audit |
| No silent change of backend | Yes, `compiler_backend_selection` |
| Runtime archives | Yes, `compiler_runtime_packaging`, `compiler_native_libraries` |
| Managed memory | Yes: `unreclaimed=0` in every managed test and both fuzzers |
| Compile time | Measured; the remaining cost is below |

What users notice when it changes:

1. Compiling a small program on Windows takes about 1 s instead of 0.25 s, almost
   all of it the virus scanner looking at GCC. On Linux it is 0.38 s against
   0.33 s.
2. The four benchmark programs run 1.1 to 4 times faster on Windows, and array
   accesses are checked.
3. `try`, `throw`, static arrays and other features work without an option.
4. A closure that captures a variable changed later is refused. The legacy
   backend gives a wrong result.
5. NASM is not needed any more; GCC still is.

`--legacy-backend` selects the old backend as before, and
`-DCASPRIX_DEFAULT_BACKEND=legacy` builds a compiler with the old default.

## Decisions

- Captures are by value. A capture that would need a shared variable is rejected.
  Module variables are not captured, they are used directly.
- Managed parameters are released by the callee; `&T`, receivers and extern
  arguments are lent. See `docs/architecture/memory-management.md`, section 2.3.
- A form that a backend cannot lower is a compile error. No fallback to another
  backend and no silent zero.
- Two different backend options are a usage error.
- `--check-only` without a backend option checks the language only.
- Leak checks do not cover the legacy backend. It is kept working, not extended.
- The runtime is for one thread.

## Known Defects and Limits

Part 6 of `docs/architecture/memory-management.md` and the tables of
`docs/architecture/backend-capabilities.md`. Not listed there:

- `lib/math` keeps pointers in 32-bit integers.
- Without a runtime archive beside the compiler, programs that need the full
  runtime (AI functions) do not link. The error names the missing functions.
- The runtime does not detect use from several threads.

## Phase U, First Part

On the branch `feat/arc-ownership-optimization`. The plan and the numbers are in
`docs/research/arc-optimization-roadmap.md`.

| Commit | Content |
| --- | --- |
| `e8c407a` | The last reference of a variable goes to the function it is passed to |
| `b41b663` | Direct backend: a value live into a block survives a call at its start |
| `452477f` | The release that tells the collector about a cycle stays |

The last two fix what the first whole test run of `e8c407a` found: a cycle that was
never collected, and a wrong sum over a slice with `--mir-native-direct` on Linux.
The register fault is older than the phase; joined blocks made it easy to reach.

Tested: `452477f` merged with `main` at `7872ce9`, whole suites. Windows 246 of 248,
Linux with sanitizers 248 of 249. The computer was several times slower than usual
in that run, and three tests failed. Each passed when it was run again alone:

| Test | First run |
| --- | --- |
| `compiler_program_compatibility`, Windows | Three compilations over the time limit |
| `compiler_mir_x86_64_direct_abi`, Windows | One link step failed; the cause was not recorded |
| `compiler_native_integer_semantics`, Linux | A C compilation failed without a message; a second run hit the limit of 30 s in another step |

Next: cleanup blocks shared by several calls, then step U2.

## Language Completeness

On the branch `feat/language-completeness`, started from `main` at `5ad1880`:
conversions with `as`, struct literals, generic structs, fixed arrays in objects
and bounds checks of fixed arrays. The rules are in `docs/CASPRIX_SYNTAX_EBNF.md`,
sections 10.1 to 10.3; the backends in `docs/architecture/backend-capabilities.md`.
Tests: `compiler_conversions`, `compiler_cast_matrix`, `compiler_struct_literals`,
`compiler_fixed_arrays`.

Unions are refused. Before they can work, the language has to say what reading a
member means that was not written last, and who releases a managed member that is
overwritten. Enum variants with values cover most uses and need neither answer.

## Enums With Values

On the branch `feat/algebraic-data-types`, started from `main` at `5ad1880` with the
changes of the previous section, which `main` did not contain. Rules, layout and
ownership: `docs/architecture/enums.md`. Tests: `compiler_payload_enums`,
`compiler_enum_errors`.

Not done, each a decision about the language: conditions on arms, alternatives in a
pattern, patterns for fields of structs, inference of type arguments, `==` and
`print` for enum values, conversion between error types in `?`.

## Files Left Alone

These files in the working tree are not part of the project and were not made in
this phase. They are not committed and not ignored; the owner decides:

- `cycle`, `fields`, `fresh`, `ret`, `share`, `fixture_cvm_scalar_semantics`: Linux
  executables of old tests. Nothing refers to them; they can be built again.
- `fixture_cvm_scalar_semantics.c`, `tmp_hl.c`: C code an old compiler generated.
- `tmp_mir_native_add.cpx`: an example of five lines.
- `tests/runtime_local/` (15 MB), `docs/research/phase0_architecture_audit/`,
  `docs/research/phase1_compiler_correctness/`: results and reports of earlier phases.

## Next Action

1. Owner: review and merge `feat/mir-default-release-readiness`, then decide about this
   branch, `feat/mir-default-switch`.
2. Owner: decide about the files above.
3. Phase U: join chains of blocks in `simplify_cfg`, then steps U2 and U3 of
   `docs/research/arc-optimization-roadmap.md`.

Work trees `build/scratch/base` and build directories `build/fin_*` belong to the
tests above and can be removed.

## Reproduction Commands

```powershell
cmake -S . -B build/dev -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/dev -j 5
ctest --test-dir build/dev -j 5 --output-on-failure          # everything
ctest --test-dir build/dev -R compat --output-on-failure     # repository programs
node tests/benchmarks/compare_backends.js build/dev/casprix.exe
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
free space on the temporary drive.
