# Cross-backend ownership audit

This audit records the ordinary-class ownership path after the shared
runtime repair. Unsupported cells are not successful tests.

## Capability matrix

| Backend | Ordinary class alloc | Retain/release | Cycle reclaim | Notes |
| --- | --- | --- | --- | --- |
| CVM `--execute` | yes | yes | yes, after this phase | MIR release uses `mem_arc_release` |
| Direct native, register allocation | yes | yes | yes | Calls `casprix_native_*` |
| Direct native, spill-all | yes | yes | yes | Same runtime calls |
| Generated C `--emit-c` | yes, ordinary classes | yes | yes when linked to the runtime | Calloc stub removed |
| MIR `--native` | yes, ordinary classes | yes | yes when linked to the runtime | Previously rejected managed allocation |
| Legacy `--legacy-backend` | yes | field/local retain added | yes for class cycles after scanner attach | Not a full rewrite |

## What each backend actually emits

Direct native `MIR_OBJ_ALLOC` calls `casprix_native_obj_alloc`.
`MIR_ARC_RELEASE` calls `casprix_native_arc_release`.
`MIR_MOVE` copies pointer bits. `MIR_BORROW` copies the place address and
does not retain. `MIR_DROP` remains rejected on the direct backend.

Generated C now emits `casprix_native_obj_alloc` with a static offset table.
It no longer emits `cpx_obj_alloc` / `calloc`.

Legacy native now:

- passes `__scan_Class` when a class has managed fields
- attaches `__clear_Class` through `arc_set_cycle_clear`
- retains non-fresh managed stores
- treats managed call results as fresh ownership
- transfers a returned managed local instead of dropping it
- releases ordinary managed locals through `casprix_managed_arc_release`

Ordinary destructor child releases on legacy native now call
`casprix_managed_arc_release` so a surviving scanned child can become a
cycle suspect. Cycle-clear still releases surviving children through
`casprix_cycle_clear_managed_child`.

## Borrow, move, and drop

Compile-time ownership lives in `semantic.c` and `ownership_check.c`.
MIR lowering emits retain/release, not `MIR_DROP`. Production lowering
clears a returned owned local before the return releases.

`MIR_MOVE` is a pointer transfer after lowering has already accounted for
the source. It is not a runtime retain.

`MIR_BORROW` does not keep a class object alive by incrementing the strong
count. Explicit `&Class` parameters still fail the direct-native call
argument check. Method `this` remains the working borrowed-reference path.

`MIR_DROP` is accepted by CVM and historically elaborated as a release in
generated C. Direct native and `--native` still reject it. It is not
enabled merely to widen the opcode list.

## Hidden names and unsupported types

Direct native, generated C, and `--native` reject allocation names that
start with `$` or `_`. Strings, strbufs, slices, closures, and `__array`
remain outside the ordinary-class subset.

## Observed smoke results on the sanitizer Linux build

- CVM cycle, self-cycle, and three-object cycle returned the expected
  values and `live_objects=0`.
- Direct native cycle returned 2 with empty LeakSanitizer stderr.
- Generated C and `--native` cycle both returned 2.
- Legacy cycle returned 2 after scanner, retain, and managed-release
  changes. Legacy fresh returned 7.

These smoke results are not a substitute for the full differential and
sanitizer campaigns.
