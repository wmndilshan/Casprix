# Direct native register allocation audit

Baseline: memory commit `1a70bbe99f67cbe0737393f137a87e4e6551760c` on
`feat/mir-native-regalloc`. ABI merge on `origin/main` is
`3bb2d7a53da02a77261570c6ce99e8bc08847189`. Allocator implementation is
`2946c1b`. Allocator tests are `46aaae2`. Nothing was pushed or merged.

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

## Limitations

- Linear scan is deterministic and checked, but it is not an optimal
  assignment.
- One Windows O0 loop median was slightly slower than the stack-slot
  baseline. Other measured cells were faster. These are desktop timings,
  not a production claim.
- Constructed MIR tests and source differentials do not by themselves make
  the backend production-ready.
