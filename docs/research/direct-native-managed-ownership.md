# Direct native managed ownership

This note records the class-object ownership contract used by the direct
x86-64 backend after the integrated memory and register-allocation baseline
`b8536e45a9828c4c5f2c62436545a5897a3ea5df`.

The supported subset is ordinary Casprix classes. Strings, strbufs, slices,
closures, `$var`, `$closure`, `__array`, and `MIR_DROP` stay rejected.

## Compile-time ownership

Compile-time ownership lives in `src/compiler/sema/semantic.c` and
`src/compiler/sema/ownership_check.c`. Those passes diagnose moved values,
invalid borrows, and related source errors before MIR lowering.

MIR ownership lowering lives in `src/compiler/ir/mir_lower.c`.

- Class, string, strbuf, and slice values are ARC slots.
- A fresh `new` expression, some calls, and a move store without a retain.
- Other managed stores retain the new value, store it, then release the old
  value.
- Scope exit and return emit `MIR_ARC_RELEASE` for unmoved owned slots.
- Returning an owned local clears that slot before cleanup, so the
  transferred object is not released by the callee.
- `mir_build_drop` exists, but production lowering emits releases rather
  than `MIR_DROP`.

Direct native lowering treats the remaining ownership opcodes as follows:

| Opcode | Role | Direct native |
| --- | --- | --- |
| `MIR_OBJ_ALLOC` | Runtime allocation | Supported for ordinary class names |
| `MIR_ARC_RETAIN` | Runtime retain | Supported |
| `MIR_ARC_RELEASE` | Runtime release | Supported |
| `MIR_MOVE` | Pointer transfer; lowering already cleared the source slot | Supported as a pointer copy |
| `MIR_BORROW` / `MIR_BORROW_MUT` | Place address, no retain | Supported as a pointer copy |
| `MIR_DROP` | Destructor drop | Rejected |
| `MIR_CONST_NULL` | Null managed reference | Supported |

`MIR_MOVE` is not a retain and not a release. `MIR_BORROW` is not a pointer
copy of an owned value in the ownership sense: it copies the place address
and does not change the strong count. `MIR_DROP` remains a distinct opcode
and is rejected until its destructor semantics are implemented.

## Runtime ARC

`ArcHeader` is defined in `runtime/memory/arc.h` and sits in front of the
payload. `arc_alloc_full_aligned` zeros the payload and starts the strong
count at 1. `arc_retain` and `arc_release` ignore null. Over-release,
retain-after-free, and count overflow abort.

Cycle suspects are registered by `mem_arc_release` in
`runtime/memory/memory.c`. `arc_release` itself does not register suspects.

Generated native code therefore calls:

- `casprix_native_obj_alloc`
- `casprix_native_arc_retain`
- `casprix_native_arc_release`

Those functions live in `runtime/memory/native_class.c`. Releases go through
`mem_arc_release`, so a surviving object with a scanner becomes a cycle
suspect. The process-global native memory manager uses collection threshold
1, so a released cycle is collected without a separate source-level collect
call.

Child releases inside the native destructor and cycle-clear callbacks use
`arc_release_survived`, matching the CVM class callbacks.

### Allocation and release sequence

1. Allocation returns the payload pointer with strong count 1.
2. A non-final release decrements the count. If the object survives and has
   a scanner, `mem_arc_release` registers it as a suspect and may collect.
3. A final release runs the destructor, which releases remaining managed
   children unless the object is being finalized by the cycle collector.
4. Null retain and release are no-ops.
5. Invalid or dead references abort inside the existing ARC runtime.

The native callbacks are backend-independent. They read the interned class
record stored at payload offset 0. They do not consult CVM state.

## Native object representation

CVM stores a heap `CvmObjHeader*` at payload offset 0. That header carries
class metadata and the owning VM. Native code cannot depend on VM state, so
the native payload stores an interned `CasprixNativeClassInfo*` at offset 0.

```text
[ ArcHeader ][ CasprixNativeClassInfo* ][ field 0 ][ field 1 ]...
               ^ payload offset 0         offset 8
```

Class layout already reserves 8 bytes at offset 0 and 8 bytes per field.
Managed field offsets therefore start at 8. Generated assembly adds the
field byte offset. It does not read `ArcHeader` fields and does not hard-code
header offsets.

Objects with managed fields receive the native destructor, scanner, and
cycle-clear callbacks. Objects with no managed fields receive the destructor
and are marked acyclic.

Payload alignment, header alignment, and object size remain those of
`arc_alloc_full`. The native allocator rejects a layout whose managed
offsets are unaligned, overlapping, or outside the payload.

## Source-to-MIR-to-native traces

Fresh allocation:

```text
let b = new Box()
b.n = 7
return b.n
```

Prepared MIR:

```text
%v2 = obj.alloc @Box, 16
%v4 = gep.field %v2, 1
store %v4, 7
%v8 = load i32, %v7
arc.release %v2
ret %v8
```

Windows x64 assembly calls `casprix_native_obj_alloc`, adds 8 for the field,
then calls `casprix_native_arc_release`. The generated text contains no
`ArcHeader` offsets.

Returning an owned local:

```text
func make() -> Box {
    let b = new Box()
    b.n = 11
    return b
}
```

Prepared MIR clears the local by releasing null, then returns the object:

```text
%v2 = obj.alloc @Box, 16
store field, 11
%v7 = const.null ptr<i8>
arc.release %v7
ret %v2
```

The caller later releases the transferred object. Observation after `main`
returns reports one destructor and a live-object delta of 0.

## Cycle collection

Bacon–Rajan trial deletion is the existing collector in
`runtime/memory/cycle_gc.c`.

- A cycle still held by a live local survives collection because that
  local's strong count remains.
- After every external owner is released, collection reclaims the cycle.
- An externally reachable child of a collected cycle stays alive.
- Destructors run once per reclaimed object.

The independent oracle in `tests/runtime/test_native_class.c` walks payload
offset 0 and the recorded managed offsets. Weak references and live-object
counts are checked while the process is still running.

CVM `MIR_ARC_RELEASE` currently calls `arc_release_survived` and does not
register cycle suspects. Direct native uses `mem_arc_release`. Observable
field values can still match while reclamation policy differs. Under
LeakSanitizer, a CVM two-object cycle leaks; the same direct-native program
does not.

## Register allocation

`MIR_OBJ_ALLOC`, `MIR_ARC_RETAIN`, and `MIR_ARC_RELEASE` are treated as
calls. Values live across those operations stay in callee-saved registers
or spill slots. Arguments are staged through frame slots. Windows frames
keep 32-byte shadow space. `CASPRIX_DIRECT_SPILL_ALL=1` forces every live
value into a spill slot so the same programs can be checked with register
allocation effectively disabled.

## Cross-backend capability matrix

| Backend | Class alloc | Retain/release | Cycle metadata | Native execution |
| --- | --- | --- | --- | --- |
| CVM | `arc_alloc_full` plus VM header | `arc_release_survived` | destructor, scanner, cycle-clear | supported |
| Generated C | calloc stub | emitted helpers | none | `--native` rejects managed allocation |
| Legacy native | `arc_alloc_full`, null scanner | `arc_release` | destructor only | simple class program returned 7 |
| Direct native, regalloc on | `casprix_native_obj_alloc` | `mem_arc_release` | destructor, scanner, cycle-clear | supported class subset |
| Direct native, spill-all | same | same | same | same constructed tests passed |

Unsupported backend cases are recorded as rejected cells. They are not
counted as successful differentials.

O0 and O2 source differentials compared direct native with CVM for
observable return values. Generated-C `--emit-c` still writes the calloc
stub. `--native` rejects the same programs.

## Independent lifecycle verification

`tests/compiler/own_observe.c` samples live-object and destroy counts after
the generated function returns. Process exit is not used as reclamation
evidence.

Windows observation after `main` returned:

| Program | Result | Live delta | Destructors |
| --- | --- | --- | --- |
| fresh | 7 | 0 | 1 |
| cycle | 2 | 0 | 2 |
| returned object | 11 | 0 | 1 |
| nested fields | 12 | 0 | 2 |
| constructor | 6 | 0 | 1 |

Sanitizer builds instrument the compiler, runtime, and C observe harness.
Raw emitted assembly is not sanitizer-instrumented. Linking a sanitizer
runtime still requires `-fsanitize=address,undefined` so the instrumented
runtime and harness can run. Direct-native LeakSanitizer probes of fresh,
cycle, returned-object, nested-field, and constructor programs produced
empty stderr and the expected return values.

## Benchmark

A Windows loop that allocated 20,000 leaf `Box` objects, wrote a field, and
read it back measured median wall times of 29.31 ms at O0 and 29.03 ms at
O2 over five runs. The first sample in each series was slower. These are
desktop timings, not a production claim.

## Unsupported types and remaining limitations

The direct backend rejects:

- strings, including string literals
- `$var`, `$closure`, `__array`, and other hidden allocation names
- `MIR_DROP`
- generated-C native execution of managed allocation

`--emit-c` can still write a calloc stub. That stub is not a managed
runtime and is not a successful differential.

Legacy AST assembly, when selected with `--legacy-backend`, allocates with
`arc_alloc_full` and a null scanner, then releases with `arc_release`. That
path does not attach the native scanner or cycle-clear metadata. A simple
class program still compiled and returned 7.

Explicit `&Class` parameters currently fail the direct-native call-argument
type check. Method `this` is the working borrowed-reference path.

CVM cycle-suspect registration still differs from native release.

The ownership branch is not authorized for merge or push.

## Reproduction

```bash
cmake --preset dev
cmake --build --preset dev --target casprix casprix_runtime test_native_class test_mir_x86_64_direct_own
ctest --test-dir build/dev -R "test_native_class|compiler_mir_x86_64_direct_own|compiler_mir_native_direct_own" --output-on-failure
```

Set `CASPRIX_RUNTIME_LIB` to the built `libcasprix_runtime.a` when compiling
direct-native programs outside CTest. Clear `CASPRIX_DIRECT_SPILL_ALL`
before running `test_mir_regalloc`; that variable is only for the
spill-all ownership check.

The independent export used:

```bash
git checkout-index -a -f --prefix=../casprix-verify/managed-candidate/
```

`git archive` is not used because `tests/` is export-ignored.

System V and sanitizer rebuilds used a Linux home-directory build tree so
the artifacts survived WSL restarts. Sanitizer configuration:

```bash
cmake -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Debug -DCASPRIX_SANITIZERS=address,undefined /mnt/d/Nuwan/Casprix
```
