# Direct native register allocation audit

Baseline: memory commit `1a70bbe99f67cbe0737393f137a87e4e6551760c` on
`feat/mir-native-regalloc`. ABI merge on `origin/main` is
`3bb2d7a53da02a77261570c6ce99e8bc08847189`. Allocator implementation is
`2946c1b`. Allocator tests are `46aaae2`. Evidence docs are `babe806`.
Nothing was pushed or merged.

## Ownership and heap

The candidate diff touches the direct emitter, allocator sources, CMake
lists, and tests. No runtime, ARC, cycle-collector, or ownership source
changed.

The allocator assigns stack or register homes to SSA values. Compiler-side
`malloc`/`free` in liveness and allocation is bookkeeping for those homes.
It does not allocate Casprix heap objects, emit `MIR_OBJ_ALLOC`,
`MIR_ARC_RETAIN`, `MIR_ARC_RELEASE`, or `MIR_DROP`, or change
definite-initialization, capture, or pointer-provenance checks.

The direct capability set still accepts only the scalar, call, PHI, and
stack-memory opcodes listed in `opcode_supported_mir_x86_64_direct`.
Managed opcodes remain outside that set, so `mir_x86_64_direct_validate`
still rejects them. Stack allocas remain entry-block objects whose
addresses are frame offsets. Heap ownership stays with the existing
runtime. This change does not rewrite heap management.

## Checks that stayed in place

- Integer width, signedness, division, remainder, and shift failure paths
- Call argument count, type, and result checks
- Guard-page rejection at 4080 bytes
- Memory lifetime and layout tests
- Fail-closed liveness and allocation verification

Frame-limit tests that padded unused SSA ids were rewritten to use real
stack objects. Unused ids no longer reserve slots, so the old padding no
longer measured the cap. The rejection itself is unchanged.

## Evidence collected on this candidate

Windows unit tests:

- `test_mir_regalloc`: 31 passed
- CFG: 579 passed
- call: 159 passed
- ABI: 332 passed
- memory: 359 passed
- integer: 1438 passed

Windows source differentials at O0 and O2:

- direct: passed in 388.99 s
- integer: passed in 1968.78 s
- call: passed in 2718.25 s
- memory: passed in 1102.63 s

Windows full regular CTest: 98 passed, 0 failed, 6 historically disabled
tests left disabled.

WSL System V:

- the same unit tests passed, including sanitizer builds of the compiler
  and runtime
- direct, integer, call, and memory differentials passed
- full regular CTest: 98 passed, 0 failed, the same 6 disabled tests
- full sanitizer CTest (`address,undefined` on the compiler and runtime):
  99 passed, 0 failed, the same 6 disabled tests. The extra test is
  `compiler_sanitizer_detection_controls`. Direct, integer, call, and
  memory differentials in that suite passed in 545.19 s, 1817.46 s,
  1496.55 s, and 590.82 s.

Sanitizers instrument the compiler and runtime. Raw emitted assembly is not
sanitizer-instrumented.

## Independent export rebuild

The committed tree `7d8568f42b8225f7fbb3ec110a92f8835f6a63ef` at
`babe80699dab12115e2ca2838ed742ab0270b87d` was exported with
`git checkout-index` to `d:\Nuwan\casprix-verify\regalloc-candidate`.
Key allocator, emitter, test, and CMake files matched the working tree.

Windows rebuild of that export:

- unit tests: regalloc 31, CFG 579, call 159, ABI 332, memory 359,
  integer 1438, all passed
- full regular CTest first run: 96 passed, 2 failed, 6 disabled
- `compiler_native_integer_semantics` failed in 127.25 s with an empty
  generated-C compile diagnostic. The leftover `.c` then compiled with
  gcc in 6.4 s. Isolation rerun passed in 307.02 s.
- `compiler_mir_native_direct_int` hit the 3600 s CTest timeout while
  still producing later cases. Isolation rerun passed in 2151.21 s.
- call and memory differentials in that full run passed in 2049.17 s
  and 1520.12 s.

WSL rebuild of that export:

- full regular CTest: 98 passed, 0 failed, 6 disabled
- full sanitizer CTest: 98 passed, 1 failed, 6 disabled
- `compiler_native_integer_semantics` failed in 76.24 s with an empty
  MIR-native compile diagnostic. The same sanitizer compiler later spent
  289 s wall time on one `--native` compile whose own timer reported
  9.1 s, while the process waited in `p9_client_rpc` on the DrvFS mount.
  Isolation rerun passed in 298.53 s.
- sanitizer direct, integer, call, and memory differentials passed in
  645.31 s, 1950.43 s, 1749.11 s, and 664.69 s.

The first-run export failures match the existing 30 s compile timeout and
3600 s CTest timeout under host I/O delay. Isolation reruns of those exact
tests passed. They are not treated as allocator correctness failures.

## Limitations

- Linear scan is deterministic and checked, but it is not an optimal
  assignment.
- One Windows O0 loop median was slightly slower than the stack-slot
  baseline. Other measured cells were faster. These are desktop timings,
  not a production claim.
- Constructed MIR tests and source differentials do not by themselves make
  the backend production-ready.
- Two Windows export CTest cases and one sanitizer export CTest case
  failed on the first full run under host timeouts, then passed in
  isolation. Full-suite timing on this machine is not stable enough to
  treat a single timeout as a semantic defect.
