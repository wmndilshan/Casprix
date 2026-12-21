# Direct native managed ownership audit

Baseline: integrated `origin/main` at
`b8536e45a9828c4c5f2c62436545a5897a3ea5df`, tree
`5bcd94e63edfe14013947ea7a60a1da92e174911`. That merge contains
`47794ad`, `1a70bbe`, and `cca140c`. The managed-ownership work is on
`feat/mir-native-managed-ownership` and has not been pushed or merged.

## Source findings rechecked

- Compile-time ownership analysis is still in `semantic.c` and
  `ownership_check.c`.
- MIR ownership lowering is still in `mir_lower.c`.
- Fresh allocations and moves store without retain. Other managed stores
  retain, store, then release the old value.
- Returning an owned local clears the slot before cleanup.
- Production lowering emits `MIR_ARC_RELEASE`, not `MIR_DROP`.
- `arc_release` ignores null and does not register cycle suspects.
- `mem_arc_release` registers a surviving scanned object as a suspect.
- CVM class allocation attaches destructor, scanner, and cycle-clear
  callbacks, then stores a VM header pointer at payload offset 0.
- CVM release uses `arc_release_survived` and does not register suspects.
- Generated C still uses a calloc stub. `--native` rejects managed
  allocation.
- Legacy AST assembly, when requested, calls `arc_alloc_full` with a null
  scanner and `arc_release`. A simple class program compiled and returned 7.

## Native contract

Generated native code calls `casprix_native_obj_alloc`,
`casprix_native_arc_retain`, and `casprix_native_arc_release`. Releases go
through `mem_arc_release`. The payload stores an interned class-info
pointer at offset 0. Generated assembly does not hard-code `ArcHeader`
offsets.

`MIR_MOVE` copies pointer bits after lowering has cleared a moved slot.
`MIR_BORROW` copies the place address and does not retain. `MIR_DROP`
remains rejected.

## Windows evidence

- `test_native_class`: passed, including self-cycles, two-object cycles,
  three-object cycles, externally reachable children, shared children,
  and repeated collection. Weak references were checked while the process
  was still running.
- Constructed ownership tests: 32 passed with register allocation, and 32
  passed with `CASPRIX_DIRECT_SPILL_ALL=1`.
- Source differentials: 56 valid direct/CVM cells at O0 and O2, 58
  generated-C or `--native` cells recorded as unsupported.
- Source lifecycle observation after `main` returned: fresh 7/0/1,
  cycle 2/0/2, returned object 11/0/1, nested fields 12/0/2,
  constructor 6/0/1. The middle number is the live-object delta.
- Previous unit regressions: regalloc 31, CFG 579, ABI 332, call 159,
  memory 359, integer 1438.

## WSL System V evidence

The regular build lived in `/home/nuwan/casprix-managed-build` after WSL
restarts wiped `/tmp`.

- `test_native_class`: passed
- `test_arc_gc`: 36 passed
- Constructed ownership: 32 passed, spill-all 32 passed
- Source differentials: 56 valid cells, 58 rejected cells
- Previous unit regressions: regalloc 31, CFG 571, ABI 332, call 159,
  memory 359, integer 1438

CFG reports 571 cases on System V and 579 on Windows. That difference
matches the earlier backend audits.

## Sanitizer evidence

The sanitizer build used `address,undefined` on the compiler and runtime.
Sanitizers instrument those C components and the C observe harness. Raw
emitted assembly is not sanitizer-instrumented.

- `test_native_class`, `test_arc_gc`, constructed ownership, spill-all
  ownership, and the previous unit regressions all passed under
  sanitizers.
- Direct-native LeakSanitizer probes of fresh, cycle, returned-object,
  nested-field, and constructor programs produced empty stderr.
- CVM `--execute` of the two-object cycle program returned 2 and leaked
  254 bytes. CVM release still skips suspect registration. That leak is a
  CVM limitation, not a direct-native reclamation result.

The first sanitizer constructed-ownership run failed to link because the
instrumented runtime requires `-fsanitize=address,undefined` at the final
link. The test harness now passes those flags when the compiler was built
with sanitizers.

## Independent export rebuild

Export evidence is recorded after the committed candidate is rebuilt.

## Limitations

- Strings, strbufs, slices, closures, and hidden allocation names remain
  unsupported on the direct backend.
- `MIR_DROP` remains unsupported.
- Explicit `&Class` borrows remain unsupported on direct native.
- CVM cycle-suspect registration still differs from native release.
- Generated C calloc stubs are not a managed runtime.
- Legacy native allocation still passes a null scanner.
- Raw emitted assembly is not sanitizer-instrumented.
- The ownership branch is not authorized for merge.
