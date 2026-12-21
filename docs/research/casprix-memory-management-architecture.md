# Casprix memory management architecture

This document is grounded in the current source. It separates implemented
behavior from unsupported behavior.

## 1. Compiler-internal allocation

Compiler arenas are created by `arena_create` in `src/support/arena.c`.
`MemoryManager` also owns a compiler arena (`runtime/memory/memory.c`,
`mem_init_with_config`). MIR and AST nodes use the compiler arena, not the
managed heap.

## 2. Semantic ownership

`src/compiler/sema/semantic.c` and `src/compiler/sema/ownership_check.c`
track moves and borrows at compile time. A moved class local cannot be used
again. Mutable borrows require an addressable place.

## 3. Move semantics

A source-level `move` marks the origin moved. MIR lowering treats a moved
variable as a fresh ownership transfer: the destination store does not
retain, and the source is not released again at scope exit.

## 4. Borrow checking

`ownership_check.c` records borrows and rejects moves while borrows are
active. Runtime borrow checking in `runtime/memory/ownership.c` is compiled
only when `CASPERIX_DEBUG_BORROWS` is defined. Release builds use no-op
macros.

## 5. Escape and capture

Escape analysis lives in `src/compiler/sema/escape_analysis.c`. Closure
capture of class values is outside the direct-native ordinary-class subset.

## 6. Definite initialization

Semantic analysis validates scope end. MIR lowering emits releases only for
owned slots that were not moved.

## 7. MIR ownership lowering

`src/compiler/ir/mir_lower.c`:

- fresh `new` stores do not retain
- other managed stores retain, then release the previous value
- scope exit and return emit `MIR_ARC_RELEASE`
- returning an owned local clears the slot first
- production lowering does not emit `MIR_DROP`

## 8. Stack objects

Direct native promotes eligible allocas. Class values remain heap objects.
The direct frame cap is 4080 bytes.

## 9. Register allocation and spill storage

Direct native uses linear-scan allocation over CFG liveness. Scratch
registers are excluded. `CASPRIX_DIRECT_SPILL_ALL=1` forces spill-all.
Managed retain/release are treated as calls, so values live across them
must be callee-saved or spilled.

## 10. Managed heap representation

Every ARC object is `[ArcHeader][payload]`. Allocation returns the payload
pointer. Code generation must not hard-code header offsets.

CVM stores a heap `CvmObjHeader*` at payload offset 0.
Direct native and generated C store an interned `CasprixNativeClassInfo*`
at payload offset 0.
Legacy native stores a vtable pointer at payload offset 0.

These payload-zero conventions are backend-specific. The shared contract is
the ARC header in front of the payload, not a single payload layout.

## 11. ARC header

`runtime/memory/arc.h` defines `ArcHeader`: allocation base, payload
pointer, size, alignment, strong count, weak count, flags, color,
destructor, scanner, and cycle-clear callback.

## 12. Reference-count transitions

`arc_retain` increments. `arc_release_impl` decrements and destroys at
zero. Over-release and overflow abort. Null retain/release are ignored.

## 13. Class metadata

CVM interns `CvmClassInfo` by name, size, and managed offsets, and
releases the record when the last object of that layout is destroyed.
Native class metadata is interned the same way in
`runtime/memory/native_class.c`. Metadata is process-lifetime only while
objects of that layout remain live.

## 14. Destructor execution

A final release or cycle finalization runs the destructor, then frees the
allocation. Cycle finalization sets `ARC_FLAG_CYCLE_FINALIZE` so the
destructor does not release children already handled by cycle-clear.

## 15. Cycle suspect registration

Only `mem_arc_release` registers suspects. `arc_release` does not, despite
an outdated comment on the public header.

## 16. Collector

See `docs/audits/cycle-collector-correctness-audit.md`.
`cycle_gc_collect` trial-decrements children, scans survivors, restores
trial counts, then finalizes white objects. A surviving suspect root is
painted black without incrementing its own count. Edges from garbage
parents to surviving children are restored before cycle-clear releases
those children.

## 17. Backend integration

- CVM `--execute` interprets MIR and now releases through `mem_arc_release`.
- Direct native emits calls to the native class runtime.
- Generated C and `--native` use the same native class runtime.
- Legacy native generates scanner and cycle-clear stubs and uses the
  managed-release adapter.

## 18. Current limitations

- `MIR_DROP` is not a direct-native opcode.
- Explicit `&Class` borrows remain unsupported on direct native.
- Strings, strbufs, slices, closures, and hidden allocation names remain
  rejected on the ordinary-class backends.
- The collector is single-threaded.
- Atomic counts are not evidence of full runtime thread safety.
- Emitted assembly is not sanitizer-instrumented.

## Traced programs

All traces below are compiler dumps from the sanitizer Linux build at `-O0`.
`--dump-mir` prints prepared MIR. Direct assembly is from
`--mir-native-direct --keep-asm`. CVM stats are sampled after VM teardown
and before process exit.

### Fresh object

Source: allocate `Box`, store 7, return the field.

Prepared MIR:

```
%v2 = obj.alloc @Box, 16
%v4 = gep.field %v2, 1
%v5 = const.int i32 7
store %v4, %v5
%v7 = gep.field %v2, 1
%v8 = load i32, %v7
arc.release %v2
ret %v8
```

Direct assembly calls `casprix_native_obj_alloc` then
`casprix_native_arc_release`. CVM reports
`allocations=1 releases=1 live_objects=0`.

### Shared ownership

Prepared MIR:

```
%v2 = obj.alloc @Box, 16
arc.retain %v2
%v10 = load i32, %v9
arc.release %v2
arc.release %v2
ret %v10
```

The second local is not a fresh allocation, so lowering retains. CVM
reports `allocations=1 releases=2 live_objects=0`.

### Returned object

Prepared MIR:

```
define ptr<i8> @make() {
  %v2 = obj.alloc @Box, 16
  store field 11
  %v7 = const.null ptr<i8>
  arc.release %v7
  ret %v2
}
define i32 @main() {
  %v2 = call ptr<i8> @make()
  %v5 = load i32, field
  arc.release %v2
  ret %v5
}
```

`make` transfers the owned object. `main` releases it after reading the
field. CVM reports `allocations=1 releases=1 live_objects=0`.

### Nested fields

Prepared MIR retains `inner`, stores it into `outer.child`, and releases
the previous null field. Both locals are released at scope exit. CVM
reports `allocations=2 releases=3 live_objects=0`.

### Two-object cycle

Prepared MIR:

```
%v2 = obj.alloc @Node, 16
%v4 = obj.alloc @Node, 16
arc.retain %v4
store a.next = b
arc.release old
arc.retain %v2
store b.next = a
arc.release old
arc.release %v4
arc.release %v2
ret 2
```

Direct assembly issues two allocations, two retains, and four releases.
CVM reports `allocations=2 suspects=2 collected=2 live_objects=0`.

A nested variant keeps the cycle alive only through `box.child`. After
the inner locals are released, destroying `box` now registers the
surviving child and collects the cycle.

## Implemented, intended, unsupported

Implemented: ordinary class allocation, retain/release, destructor,
scanner, cycle-clear, and cycle reclamation on CVM, direct native,
generated C, `--native`, and legacy native for class-typed fields.

Intended but not claimed complete: strings, slices, closures, explicit
class borrows, and `MIR_DROP` on every backend.

Unsupported cells must stay rejected. Matching exit codes are not
lifecycle proof.
