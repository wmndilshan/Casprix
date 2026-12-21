# Managed Data Types Architecture Audit & Shared Runtime Contract

Audit performed on `feat/unified-managed-runtime` at `0469593937173a83c5601b6f4629a5b2afffc3ce`
(`tree=fc6a8e2c9b8f353fb994a3247fa464d198e31d8c`).

## 1. Phase B — 15-Point Representation & Ownership Matrix

| # | Property | Ordinary Class | String (`TYPE_STRING`) | Strbuf (`TYPE_STRBUF`) | Heap Array (`__array`) | Slice (`TYPE_SLICE`) | Closure (`$closure`) / `$var` |
| - | --- | --- | --- | --- | --- | --- | --- |
| 1 | Payload representation | `[meta* @ 0][8B field slots...]` | Literal: static `const char*`. `mem_alloc_string`: `[len][cap][char data[]]` | No runtime struct exists | `[len @ 0][8B elems...]` (**collides with meta* @ 0!**) | Bare interior `ptr` to first element (no len/owner) | `[fn_ptr @ 0][capture_ptrs...]` (**collides with meta* @ 0!**) |
| 2 | Header representation | `[ArcHeader][payload]` | Literal: **none**; `nuwan_string_concat`: **none** (`malloc`); `mem_alloc_string`: `[ArcHeader]` | None | `[ArcHeader]` via `MIR_OBJ_ALLOC("__array", ...)` | None (interior pointer) | `[ArcHeader]` via `MIR_OBJ_ALLOC("$closure"/"$var", ...)` |
| 3 | Allocation contract | `casprix_native_obj_alloc` / `cvm_heap_object_alloc_ex` | `MIR_CONST_STRING` (static), `nuwan_string_concat` (`malloc`), `mem_alloc_string` (unused by MIR) | None | `MIR_OBJ_ALLOC("__array", (n+1)*8)` (no overflow check) | Derived via `MIR_GET_ELEM_PTR` | `MIR_OBJ_ALLOC("$closure", (1+k)*8)` / `("$var", 8)` |
| 4 | Initial ownership state | Owned (`strong_count=1`) | Static literal (immortal, not ARC) vs. `malloc` (leaked) — **mismatch with `mir_lower_ownership.c`!** | Unimplemented | Owned (`strong_count=1`) | Borrowed interior pointer (**mismatch with `mir_lower_ownership.c`!**) | Owned (`strong_count=1`) if allocated |
| 5 | Copy semantics | Retain on non-fresh store | Pointer copy (unsafe retain if treated as ARC) | Unimplemented | Pointer copy | Pointer copy (no retain needed if borrowed) | Pointer copy |
| 6 | Move semantics | Transfer + null source slot | Same as class in `mir_lower_ownership.c` (unsafe on literals) | Unimplemented | Same | Same (unsafe on interior ptr) | Same |
| 7 | Borrow semantics | Method `this` works; explicit `&Class` rejected on direct native | Pointer pass | Unimplemented | Pointer pass | Inherently borrowed view | Not supported |
| 8 | Assignment semantics | Retain new (if non-fresh), store, release old | Treated as ARC-owned by `mir_lower_type_is_arc_class` → **UB on static literal!** | Unimplemented | Treated as plain/ARC depending on decl | Treated as ARC-owned → **UB on interior ptr!** | No retain/release on captures |
| 9 | Destructor behavior | `native_dtor` / `cvm_class_dtor` (uses `mem_arc_release`) | `string_destructor` is a no-op (for `mem_alloc_string`) | None | `cvm_class_dtor` crashes (reads `element_count` as `CvmObjHeader*`) | None (cannot release interior ptr) | `cvm_class_dtor` crashes (reads `fn_ptr` as `CvmObjHeader*`) |
| 10 | Contains managed refs? | Yes (recorded in `managed_offsets`) | No (leaf bytes) | No (leaf buffer) | Only if element type is managed (not tracked today!) | Views backing storage | Yes if capturing managed refs (not tracked today!) |
| 11 | Requires scanning? | Yes if `n_managed > 0` | No (`ARC_FLAG_ACYCLIC`) | No | Yes iff managed elements | No | Yes iff capturing managed refs |
| 12 | Can participate in cycles? | Yes | No | No | Yes iff managed elements | No | Yes iff capturing managed refs |
| 13 | Backend support | CVM, Direct, Emit-C, `--native`, Legacy | Legacy (`nuwan_string_concat` leaks); CVM `MIR_CONST_STRING` (broken with ARC lowering); Direct rejects | Lexed/parsed only; **0 lowering/runtime** | CVM **crashes**; Direct/Emit-C/`--native` reject (`__` prefix) | Lowered to interior ptr; Direct rejects | Mutable captures rejected by MIR; Direct/Emit-C/`--native` reject (`$` prefix) |
| 14 | Existing tests | Comprehensive (`direct_own`, `test_native_class`, `cvm_cycle_reclaim`) | Legacy print/cmp only | None | None passing on CVM/Direct | None | Legacy `test_capturing_lambda_direct_call` only |
| 15 | Key missing functionality | Explicit `&Class` params, `MIR_DROP` on direct | Safe ARC string wrapper/literal contract, `TOKEN_PLUS` concat in MIR, len/eq/index runtime | Full type + runtime + lowering | Non-colliding layout (`[meta* @ 0][len @ 8][elems @ 16]`), overflow check, managed-elem scanner/cycle-clear | Fix `mir_lower_type_is_arc_class` bug (stop emitting `arc.release` on borrowed slices), bounds/fat-slice design | Non-colliding layout, capture ownership/scanning, closure-to-object cycles |

## 2. Root Causes Identified

1. **Historical CVM heap-array-literal crash**:
   - `src/compiler/ir/mir_lower.c:878` emits `MIR_OBJ_ALLOC("__array", (n+1)*8)` and writes `element_count` at slot 0 (`gep.elem %storage, 0`), overwriting `*(CvmObjHeader**)mem`.
   - `cvm_class_dtor` / `cvm_class_scan` later dereferences `(CvmObjHeader*)element_count` → crash.
2. **String literal / ARC mismatch**:
   - `mir_lower.c:395` emits raw static `const char*` via `MIR_CONST_STRING`.
   - `mir_lower_ownership.c` (`mir_lower_type_is_arc_class`) returns `true` for `TYPE_STRING`, so storing/cleaning up a string local emits `arc.retain` / `arc.release` on static `.rodata` memory (no `ArcHeader`!).
   - `lower_binary` (`mir_lower.c:466`) emits integer `MIR_ADD` for `TOKEN_PLUS` without checking `TYPE_STRING`.
3. **Slice interior-pointer / ARC mismatch**:
   - `mir_lower.c:849-862` represents `TYPE_SLICE` as a bare non-owning interior pointer (`gep.elem base, start`).
   - `mir_lower_type_is_arc_class` returns `true` for `TYPE_SLICE`, so owning-slot cleanup would emit `arc.release` on an interior pointer.
4. **Closure payload collision**:
   - `mir_lower.c:587` emits `MIR_OBJ_ALLOC("$closure", (1+k)*8)` and writes `fn_ptr` at offset 0, colliding with `CvmObjHeader*` / `CasprixNativeClassInfo*`.
   - `mir_lower.c:572` emits `MIR_OBJ_ALLOC("$var", 8)` (below the 16-byte minimum object size).
5. **Why `$`/`_`-prefixed names are rejected in `mir_backend_caps.c`**:
   - Those prefixes identify `$var`, `$closure`, and `__array` — all three of which currently violate the `[meta* @ 0]` payload contract. The restriction must remain until each allocation kind has a verified, non-colliding runtime contract.

## 3. Phase C — Shared Managed Runtime Design

Keep one low-level ARC layer (`runtime/memory/arc.{h,c}`) and one collector-aware release contract (`mem_arc_release` in `runtime/memory/memory.c`). Do **not** force strings or slices into class descriptor tables:

- **Classes** (existing): `[ArcHeader][CasprixNativeClassInfo* @ 0][8B field slots...]`. Managed fields tracked via `managed_offsets`.
- **Managed Strings** (`CasprixNativeString`):
  - `[ArcHeader (ARC_FLAG_ACYCLIC)][size_t length][size_t capacity][char data[]]` (leaf, no scanner, never cycles).
  - Helpers: `casprix_native_str_from_cstr(const char*)`, `casprix_native_str_concat(const char*, const char*)` (or taking managed string objects), `casprix_native_str_len`, `casprix_native_str_eq`, `casprix_native_str_cstr`.
  - Release goes through `mem_arc_release` (or `arc_release` safely since leaf strings are acyclic).
- **Managed Arrays**:
  - Layout with non-colliding header slot: `[ArcHeader][meta* @ 0][int64_t length @ 8][elements @ 16...]`.
  - Primitive arrays: `ARC_FLAG_ACYCLIC`, no scanner.
  - Managed-element arrays: scanner + cycle-clear iterating `0..length-1` at offset `16 + i * 8`.
  - Overflow-checked size calculation (`16 + count * elem_size`).
- **Strbuf**: Not implemented in frontend/lowering/runtime beyond lexer/parser token; keep fail-closed until designed cleanly.
- **Slices**: Non-owning views must **not** be treated as ARC-owned by `mir_lower_type_is_arc_class`. Document lifetime limit until fat/owning slices exist.
- **Closures**: Reserve offset 0 for metadata pointer (`[meta* @ 0][fn_ptr @ 8][captures @ 16...]`) with capture scanner/cycle-clear when capturing managed refs. Keep mutable captures fail-closed on MIR until boxed `$var` has full lifecycle support.
