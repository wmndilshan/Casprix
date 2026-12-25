# Casprix Development Current State & Handover

- **Last updated**: 2026-12-25
- **Active branch**: `feat/compiler-correctness-phase-t` (local only, not pushed)
- **Started from**: `main` at `dd2c315`, tree `6111e76a`, identical to the final
  Phase S tree. Phase S history is in `git log` below that commit.

## Phase T Commits

| Commit | Content |
| --- | --- |
| `3e78a03` | Legacy backend: one storage location per variable, one call sequence |
| `6ee8d17` | `strdup` is declared under strict C11 |
| `d5e6f56` | `print` links and prints the same text on every backend |
| `3595095` | Legacy backend refuses closures that leave the frame holding them |
| `42f5324` | Temporaries used as assignment targets and slice bases are released |
| `2bee4cb` | Module variables on direct x86-64; enum values are not objects |
| next | Virtual dispatch, `super` and inheritance on the MIR backends |

## Status

| Area | Status | Evidence |
| --- | --- | --- |
| Legacy module variables | VERIFIED | `compiler_module_variables.*` |
| Temporaries | VERIFIED | `compiler_temporaries.*` |
| Legacy escaping closures | VERIFIED (rejected) | `compiler_managed_closures.*` |
| Native `print` | VERIFIED | `compiler_print.0` |
| Module variables on direct x86-64 | VERIFIED, floats rejected | `compiler_module_variables.*` |
| Virtual dispatch, `super`, inherited fields | VERIFIED on Windows | `compiler_inheritance.*` |
| Returning slices | REJECTED by design | `memory-management.md`, Part 6 |
| `semantic.c` restructuring | IN PROGRESS | `sema_classes.c` is out |
| Fuzzers: inheritance, module variables | OPEN | |
| Sanitizers | `42f5324` only | 159 of 164; the other 5 were leak reports in legacy-backend binaries, which the harness no longer checks |

## Decisions

- Captures are by value. A capture that would need a shared variable is rejected.
- Managed parameters are released by the callee; `&T`, receivers and extern
  arguments are lent. See `docs/architecture/memory-management.md`, section 2.3.
- A form that a backend cannot lower is a compile error. No fallback to another
  backend and no silent zero.
- A call is dispatched only if a subclass overrides the method.
- Leak checks do not cover the legacy backend. It is kept working, not extended.
- The runtime is for one thread.

## Known Defects and Limits

The full list is Part 6 of `docs/architecture/memory-management.md`. The one
that goes wrong without an error: the runtime does not detect use from several
threads.

## Next Action

1. Split `semantic.c` into modules with a private `sema_internal.h`, one commit
   per module.
2. Extend both fuzzers with inheritance, module variables and temporaries.
3. Full suites: Windows, Linux, Linux with sanitizers. Then the exact commit in
   a separate clone.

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
