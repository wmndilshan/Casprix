# Native observe-link reproducibility

Previous Windows runs reported intermittent `observe=-3` failures while
linking constructed ownership executables. One isolated rerun later passed
1438 integer checks. A manual link of a failed case also succeeded.

This phase re-ran the Windows integer observe harness after adding
CreateProcess, timeout, and linker stderr diagnostics. The current run
passed 1438 checks and 0 failures. The historical flake did not reproduce
on that run. It is still not classified as harmless.

## What is already known

- The observe harness assembles a rewritten `casprix_case` object and links
  it with `tests/compiler/own_observe.c` and the runtime library.
- Sanitizer observe links now pass `SANITIZER_FLAGS`.
- Direct native compile on Linux sanitizer builds requires
  `CASPRIX_RUNTIME_LIB`. Without it, the compiler falls back to inline
  runtime sources and can fail if include paths are missing.
- Linux sanitizer native links also depend on a temporary compiler probe
  file under `TMPDIR`. A missing probe source produces exit 74 even when a
  previous executable is still present.

## Required remaining evidence

`observe=-3` means the integer harness `link_objs` call returned nonzero.
It is not itself a linker exit code. The Windows helper previously waited
30 seconds, ignored timeout, and discarded linker stdout/stderr.

The helper now records CreateProcess errors, distinguishes `WAIT_TIMEOUT`,
terminates a hung child, and prints the captured linker stderr when the
child exits nonzero. Timeouts and retries are not a fix by themselves.

No failing observe-link was captured in this phase, so the original
intermittent mechanism remains unresolved. Concurrent process counts,
file-lock traces, and host I/O evidence from a failing run are still
missing.
