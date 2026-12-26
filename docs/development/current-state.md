# Casprix Development Current State & Handover

- **Last updated**: 2026-12-26
- **Active branch**: `feat/mir-default-backend-phase2` (local only, not pushed)
- **Started from**: `main` at `8cb9924`, tree `1beebaef`
- **Default backend**: legacy. `-DCASPRIX_DEFAULT_BACKEND=mir` builds a compiler
  whose default is `--native`.

## Phase T2 Commits on This Branch

| Commit | Content |
| --- | --- |
| `81aa35a` | Interpreter: floating point |
| `db267d7` | Static class fields on every MIR backend |
| `0d19d67` | Closures use module variables instead of copying them |
| `f1202c0` | `async` functions are refused on every backend |
| `148c7c9` | Linking in one file, `native_link.c`; GUI and runtime only when needed |
| `b7036cc` | `mir_lower.c` split: globals, arrays, control flow |
| `1f02bdd` | Same printed text on every backend; repeated functions refused |
| `2e1ea56` | Loop variables change together (wrong results before, see below) |
| `bc8bebf` | Large and deeply nested programs |
| `649f3cd` | One rule for choosing a backend; `CASPRIX_DEFAULT_BACKEND` |
| `b9ddfbd` | Compatibility manifest, audit, and capability table as tests |
| `f365ab4` | A test expects the new message for a repeated function |
| `2515c52` | Measurements of the native backends |
| `d7f4db4` | `make` works again; linking without a runtime archive |
| `0081999` | Tests name the legacy backend where they mean it |
| `d1e583e` | Socket functions build on Linux |
| `2bea667` | Legacy calls to C functions with mixed arguments on Linux; GUI archives only where they work |
| `6447851` | Audit shows error output; Linux described |
| `6ca5611` | More time for the integer semantics test |

Earlier parts of the phase (control flow, C functions, entry points, generics,
expression functions) were merged with pull request 23.

## Wrong Results Fixed

A loop that changes several variables from each other, such as
`(a, b) = (b, a + b)` written with temporaries, could give a wrong result
without an error after optimization. Three places assigned the new values one
after another, or freed a value too early: the interpreter, the generated C
code, and the liveness analysis of the direct backend. Tests:
`loop_*` in `check_control_flow.cmake`, and loop rotations in the program fuzzer.

## Status

| Area | Status | Evidence |
| --- | --- | --- |
| Whole suite, Windows, legacy default | PASSED at `6447851` | 231 of 231, clean checkout; 6 more are disabled |
| Whole suite, Windows, MIR default | PASSED at `6447851` | 231 of 231, clean checkout |
| Whole suite, Linux | PASSED at `6447851` | 231 of 231, from a clone |
| Whole suite, Linux with ASan, LSan and UBSan | PASSED at `6447851` | 231 of 232; the last one, `compiler_native_integer_semantics`, exceeded its time limit and passed alone in 7 minutes. Leaks of legacy programs are not checked |
| Programs of the repository | VERIFIED | `compiler_program_compatibility`; expectations in `tests/compat/manifest.json` |
| Language features per backend | VERIFIED | `compiler_backend_capabilities`; table in `docs/architecture/backend-capabilities.md` |
| Speed and size | No change | `docs/benchmarks/backend-comparison.md` |
| GUI programs | IMPLEMENTED_UNVERIFIED | They link; no test opens a window |
| `async`, `try`/`throw` on MIR | EXPLICITLY_UNSUPPORTED | Reported errors |

## Open Observation

Once, in a sanitizer build on Linux, the audit saw a `--native` program
(`test_ranges_and_slices.cpx`) end with exit code 0 and no output. About 2500
repetitions and five more complete audits did not show it again, and the cause
is unknown. `runtime/print.c` ignores a failed write, which is where to look
first. The audit prints the error output if it happens again.

## Before the Default Changes

`--native` compiles everything the legacy backend compiles correctly, except
`try` and `throw` on Linux. What a
change of default means for users:

1. Compiling takes about 1.1 s for a small program instead of 0.3 s. GCC is
   needed either way: the legacy backend uses it to link. NASM is not needed
   any more.
2. Programs with `try`/`throw` are refused. With the legacy backend they crash
   on Windows but **work on Linux**, so Linux users would lose them unless they
   pass `--legacy-backend`.
3. A closure that captures a variable changed later is refused. The legacy
   backend gives a wrong result.
4. GUI programs (Windows only) have to be opened once by a person.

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

- Methods of `impl Trait for Class` blocks cannot be called, on any backend.
- `lib/math` keeps pointers in 32-bit integers.
- Without a runtime archive beside the compiler, programs that need the full
  runtime (AI functions) do not link. The error names the missing functions.
- The runtime does not detect use from several threads.

## Next Action

1. Decide about the default backend (the change is one line in `CMakeLists.txt`).
2. Phase U, reference counting: `docs/research/arc-optimization-roadmap.md`,
   starting with measurements (U0).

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
