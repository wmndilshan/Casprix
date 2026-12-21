# Casprix Memory Management Architecture

This document explains how the actual Casprix compiler and runtime manage
memory on branch `feat/unified-managed-runtime`. It separates
**compiler-internal memory** (arenas used while compiling) from
**compiled-program memory** (registers, stack slots, heap ARC objects,
and cycle collection at runtime). Every excerpt and trace below comes
directly from this repository and compiler binary.

---

## Part 1: Compiler-Internal Memory Management

The compiler itself allocates AST nodes, symbols, types, MIR instructions,
and pass temporaries using:

1. **Bump arenas** (`src/support/arena.h:1-69`, `src/support/arena.c`):
   - `ARENA_BLOCK_SIZE` = `64 * 1024` bytes (64 KiB).
   - `ARENA_ALIGNMENT` = 16 bytes.
   - `Arena` holds a linked list of `ArenaBlock`s and a `generation` counter
     incremented on `arena_reset`.
   - `ArenaScope` supports RAII-style rewind via `arena_scope_begin` /
     `arena_scope_end`.
2. **`MemoryManager`** (`runtime/memory/memory.c:45-107`):
   - Owns both a `compiler_arena` (`arena_create()`) and a `cycle_collector`
     (`cycle_gc_create_with_config(...)`).
   - `mem_arena_alloc`, `mem_arena_calloc`, `mem_arena_strdup`, and
     `mem_arena_reset` delegate to `mm->compiler_arena`.
3. **Standard heap (`malloc`/`calloc`/`realloc`/`free`)**:
   - Used for compiler driver orchestration (`CompileCtx` in
     `src/driver/pipeline.c:60-95`), ownership checker move-state arrays
     (`src/compiler/sema/ownership_check.c:19-62`), and MIR lowering dynamic
     maps (`ctx->var_map`, `ctx->arc_owned`).
   - `compile_ctx_destroy` (`src/driver/pipeline.c:79-95`) performs unified
     teardown across all error and success paths.

Compiler arenas are **not** used for user heap objects in compiled Casprix
programs.

---

## Part 2: Compiled-Program Memory Management

### 2.1 Stack Objects, Registers, and Spill Slots

On the direct x86-64 backend (`src/compiler/ir/mir_x86_64_direct_frame.c`
and `src/compiler/ir/mir_x86_64_direct.c`):

- `mir_regalloc_run` (`src/compiler/ir/mir_regalloc.c`) assigns values to
  callee-saved registers or frame spill slots using CFG liveness
  (`src/compiler/ir/mir_liveness.c`).
- Setting `CASPRIX_DIRECT_SPILL_ALL=1` forces all values into frame spill
  slots.
- Frame layout is planned by `mir_direct_plan_allocated_frame`
  (`src/compiler/ir/mir_x86_64_direct_frame.c:205-256`):
  - Callee-saved register saves at `[rbp - 8]`, `[rbp - 16]`, ...
  - Spill slots below callee-saved saves.
  - Max PHI temporary slots and outgoing call argument marshal slots.
  - Addressable `MIR_ALLOCA` objects below SSA/PHI/marshal slots.
- Guard-page limit: `MIR_X86_64_DIRECT_FRAME_LIMIT` = `4080` bytes
  (`src/compiler/ir/mir_x86_64_direct.h:15`).
- ABI descriptor (`DIRECT_HOST_ABI` in
  `src/compiler/ir/mir_x86_64_direct_frame.c:14-22`):
  - Windows x64 (`win64`): 4 reg args (`rcx`, `rdx`, `r8`, `r9`), 32B shadow
    space, 48B incoming stack bias.
  - System V AMD64 (`sysv`): 6 reg args (`rdi`, `rsi`, `rdx`, `rcx`, `r8`,
    `r9`), 0B shadow space, 16B incoming stack bias.

### 2.2 Compile-Time Ownership & Borrow Checking

- `src/compiler/sema/ownership_check.c` tracks path-sensitive move state in
  `OwnMoveState` (lines 19–80), merging branches by intersection
  (`own_state_merge_intersect`) and verifying active borrows do not conflict
  with moves.
- `src/compiler/sema/escape_analysis.c` handles escape and capture checks.
- Runtime borrow checking (`runtime/memory/ownership.c`) is compiled only
  when `CASPERIX_DEBUG_BORROWS` is defined; release builds compile to no-ops.

### 2.3 MIR Ownership Lowering

Extracted into `src/compiler/ir/mir_lower_ownership.c` (internal interface
`src/compiler/ir/mir_lower_internal.h`):

- `mir_lower_type_is_arc_class`: identifies `TYPE_CLASS` (excluding enums),
  `TYPE_STRING`, `TYPE_STRBUF`, and `TYPE_SLICE` as ARC-managed slots.
- `mir_lower_expr_transfers_fresh_arc`: returns `true` for `EXPR_NEW`,
  managed-returning `EXPR_CALL`, `is_move` variables, and `TOKEN_MOVE` unary
  expressions.
- `mir_lower_store_arc_owned` (lines 94–102):
  1. Loads the old slot value.
  2. Emits `mir_build_arc_retain` if `!value_is_fresh`.
  3. Stores the new value into the slot.
  4. Emits `mir_build_arc_release` on the old value.
- `lower_return` (`src/compiler/ir/mir_lower.c:1633-1666`): when returning
  an owned local variable, stores `const.null ptr<i8>` into its slot before
  calling `mir_lower_emit_arc_releases_from(ctx, 0, MIR_VALUE_NONE)` so the
  transferred object is not released.
- Production lowering emits `MIR_ARC_RETAIN` / `MIR_ARC_RELEASE`, never
  `MIR_DROP`.

### 2.4 Runtime ARC Object Layout

Every ARC-managed heap allocation uses `[ArcHeader][user payload]`:

```c
// runtime/memory/arc.h:97-109
typedef struct ArcHeader {
    void* allocation_base;          // Original allocation base for free()
    void* user_data;                // User-visible payload pointer
    size_t size;                    // Size of user data (excluding header)
    size_t alignment;               // Guaranteed payload alignment
    int32_t strong_count;           // Strong reference count
    int32_t weak_count;             // Weak count (+1 held by strong refs)
    uint32_t flags;                 // ARC_FLAG_* bits
    ArcColor color;                 // Bacon-Rajan color
    arc_destructor_fn destructor;   // Optional destructor
    arc_scan_fn scanner;            // Optional field scanner
    arc_cycle_clear_fn cycle_clear; // Optional white-set edge breaker
} ArcHeader;
```

- Allocation returns `user_data` (the payload pointer). Code generators
  never hard-code `ArcHeader` offsets.
- Payload offset 0 holds backend-specific class metadata:
  - **CVM**: `CvmObjHeader*` pointing to interned `CvmClassInfo`.
  - **Direct native / generated C / `--native`**: `CasprixNativeClassInfo*`
    (`runtime/memory/native_class.h:25-32`).
  - **Legacy native**: vtable pointer (`__vtable_<Class>`).
- **Important thread-safety note**: `strong_count`, `weak_count`, and `flags`
  use atomic operations (`__atomic_*` on GCC/Clang, `_Interlocked*` on MSVC,
  `runtime/memory/arc.c:14-64`). However, global ARC stats (`g_arc_stats`,
  `arc.c:199-208`), the suspect buffer, and class metadata intern lists are
  not locked — the runtime is **not** fully thread-safe.

### 2.5 Public Release Contract vs. Low-Level Primitive

- **Low-level primitive** (`arc_release` / `arc_release_survived` in
  `runtime/memory/arc.h:141-148`, `arc.c`): decrements `strong_count`,
  destroys at zero, and **does NOT register cycle suspects**.
- **Public managed release** (`mem_arc_release` in
  `runtime/memory/memory.c:183-198`):
  ```c
  bool has_scanner = header && header->scanner != NULL;
  bool might_survive = header && arc_strong_count(obj) > 1;
  bool survived = arc_release_survived(obj);

  if (survived && has_scanner && might_survive && mm && mm->cycle_collector) {
      cycle_gc_add_suspect(mm->cycle_collector, obj);
      cycle_gc_collect_if_needed(mm->cycle_collector);
  }
  ```
- **Collector-internal child release** (`native_cycle_clear` in
  `runtime/memory/native_class.c:119-142`, `cvm_class_cycle_clear` in
  `runtime/vm/cvm_engine.c`): uses `arc_release_survived` so surviving
  children are not re-registered while collection is active.
- **Ordinary destructor child release** (`native_dtor`, `cvm_class_dtor`):
  uses `mem_arc_release` because destroying a parent can drop the last
  external edge into a surviving cycle. During cycle finalization
  (`ARC_FLAG_CYCLE_FINALIZE`), destructor child releases are skipped because
  `cycle_clear` already broke those edges.

### 2.6 Cycle Collector (`runtime/memory/cycle_gc.c`)

Synchronous Bacon-Rajan style trial-deletion collector:

1. `cycle_gc_add_suspect`: skips null, acyclic (`ARC_FLAG_ACYCLIC`),
   deallocating, unscanned, already-buffered, and non-positive-count objects;
   paints eligible objects purple and appends to `cc->suspects`.
2. **Mark gray** (`cycle_mark_gray`): trial-decrements children directly.
3. **Scan** (`cycle_scan_live`):
   - A gray object with `strong_count > 0` calls `cycle_scan_black`
     (`cycle_gc.c:74-88`), painting it black **without** incrementing its
     own count (it was never trial-decremented).
   - `cycle_scan_restore` (`cycle_gc.c:52-72`) increments every non-green
     child edge **even if the child is already black**, undoing every trial
     decrement.
   - Otherwise paints the object white and scans children.
4. **Restore white-parent edges** (`cycle_restore_white_graph` /
   `cycle_reset_white_graph`, `cycle_gc.c:113-162`): restores trial
   decrements on edges from white (garbage) parents to surviving non-green
   children **before** `cycle_clear` releases them (preventing double
   decrement).
5. **Collect**: white objects (or `strong_count == 0`) run `cycle_clear`
   then `arc_cycle_collect`.
6. Both CVM and `native_class.c` configure `collection_threshold = 1` so
   cycles are reclaimed promptly on release.

### 2.7 Backend Adapter Matrix

| Backend | Alloc call | Retain call | Release call | Cycle clear |
| --- | --- | --- | --- | --- |
| CVM (`cvm_engine.c`) | `arc_alloc_full` | `arc_retain` | `cvm_arc_release_managed` → `mem_arc_release` | `cvm_class_cycle_clear` |
| Direct x86-64 (`mir_x86_64_direct.c:591-627`) | `casprix_native_obj_alloc` | `casprix_native_arc_retain` | `casprix_native_arc_release` → `mem_arc_release` | `native_cycle_clear` |
| Generated C / `--native` (`mir_c_backend.c`) | `casprix_native_obj_alloc` | `casprix_native_arc_retain` | `casprix_native_arc_release` → `mem_arc_release` | `native_cycle_clear` |
| Legacy native (`asmgen.c`) | `arc_alloc_full` + `arc_set_cycle_clear` | retain emitted | `casprix_managed_arc_release` → `mem_arc_release` | `__clear_<Class>` + `casprix_cycle_clear_managed_child` |

---

## Part 3: Five Real End-to-End Compiler Traces

All five traces below were generated directly by `build/dev/casprix.exe` on
Windows x64 (`win64` ABI) with `--dump-mir --keep-asm --mir-native-direct`
and executed on CVM with `CASPRIX_CVM_ARC_STATS=1`.

### Trace 1: Fresh Leaf Class Allocation (`01_fresh.cpx`)

Source:
```cpx
class Leaf {
    mut x: int
}
func main() -> int {
    let a = new Leaf()
    a.x = 7
    return a.x
}
```

Prepared MIR (`1 alloca(s) promoted`):
```text
define i32 @main() {
  bb0 (entry):
    %v2 = obj.alloc @Leaf, 16
    %v4 = gep.field %v2, 1
    %v5 = const.int i32 7
    store %v4, %v5
    %v7 = gep.field %v2, 1
    %v8 = load i32, %v7
    arc.release %v2
    ret %v8
}
```

Key generated x86-64 assembly:
```nasm
    mov eax, 16
    ...
    lea rax, [rel cpx_cls_name_0]
    ...
    call casprix_native_obj_alloc
    mov rbx, rax
    mov rax, rbx
    add rax, 8
    ...
    mov dword [r10], eax         ; store 7 at offset 8
    ...
    movsxd rax, dword [rax]      ; load 7 into rdi
    ...
    call casprix_native_arc_release
    mov rax, rdi                 ; return 7
```

CVM observation:
```text
exit=7
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=1 releases=1 collections=2 suspects=0 collected=0
```

Leaf class has 0 managed fields, so it is marked `ARC_FLAG_ACYCLIC` and
reclaimed directly on its single final release (`suspects=0`, `collected=0`).

### Trace 2: Two-Object Reference Cycle (`02_cycle.cpx`)

Source:
```cpx
class Node {
    mut next: Node
}
func main() -> int {
    let a = new Node()
    let b = new Node()
    a.next = b
    b.next = a
    return 2
}
```

Prepared MIR (`2 alloca(s) promoted`):
```text
define i32 @main() {
  bb0 (entry):
    %v2 = obj.alloc @Node, 16
    %v4 = obj.alloc @Node, 16
    %v6 = gep.field %v2, 1
    %v8 = load ptr<i8>, %v6
    arc.retain %v4
    store %v6, %v4
    arc.release %v8
    %v10 = gep.field %v4, 1
    %v12 = load ptr<i8>, %v10
    arc.retain %v2
    store %v10, %v2
    arc.release %v12
    %v13 = const.int i32 2
    arc.release %v4
    arc.release %v2
    ret %v13
}
```

Generated `.rodata` descriptor:
```nasm
cpx_cls_name_0: db "Node", 0
align 4
cpx_cls_off_0:
    dd 8
```

CVM observation:
```text
exit=2
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=2 releases=2 collections=4 suspects=2 collected=2
```

Both `a` and `b` survive their local releases at `strong_count == 1`, become
cycle suspects (`suspects=2`), and are reclaimed by the cycle collector
(`collected=2`, `live_objects=0`).

### Trace 3: Returned Owned Class Object (`03_return_owned.cpx`)

Source:
```cpx
class Box {
    mut v: int
}
func make_box() -> Box {
    let b = new Box()
    b.v = 11
    return b
}
func main() -> int {
    let x = make_box()
    return x.v
}
```

Prepared MIR (`2 alloca(s) promoted, 1 call(s) inlined`):
```text
define ptr<i8> @make_box() {
  bb0 (entry):
    %v2 = obj.alloc @Box, 16
    %v4 = gep.field %v2, 1
    %v5 = const.int i32 11
    store %v4, %v5
    %v7 = const.null ptr<i8>
    arc.release %v7
    ret %v2
}
```

In `make_box`, `lower_return` cleared `b`'s slot before emitting scope
releases, so `arc.release %v7` is a null no-op and ownership transfers to
the caller (`main` releases `%v8` after loading `11`).

CVM observation:
```text
exit=11
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=1 releases=1 collections=2 suspects=0 collected=0
```

### Trace 4: Nested Managed Fields Holding a Cycle (`04_nested_cycle.cpx`)

Source:
```cpx
class Node {
    mut next: Node
}
class Holder {
    mut child: Node
}
func main() -> int {
    let h = new Holder()
    if true {
        let a = new Node()
        let b = new Node()
        a.next = b
        b.next = a
        h.child = a
    }
    return 2
}
```

Prepared MIR:
```text
define i32 @main() {
  bb0 (entry):
    %v2 = obj.alloc @Holder, 16
    br bb1
  bb1 (if.then):  ; preds: bb0
    %v5 = obj.alloc @Node, 16
    %v7 = obj.alloc @Node, 16
    ... (a.next = b; b.next = a; h.child = a) ...
    arc.release %v7
    arc.release %v5
    br bb2
  bb2 (if.merge):  ; preds: bb1
    %v22 = const.int i32 2
    arc.release %v2
    ret %v22
}
```

CVM observation:
```text
exit=2
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=3 releases=4 collections=5 suspects=3 collected=2
```

When the inner block exits, `a` and `b` stay alive because `h.child` still
roots `a`. When `main` releases `h`, `h`'s destructor releases `h.child`
via `mem_arc_release`, registering `a` as a suspect and reclaiming the entire
cycle (`collected=2`, `live_objects=0`).

### Trace 5: Constructor and Borrowed `this` Method Call (`05_ctor_method.cpx`)

Source:
```cpx
class Counter {
    public mut value: int
    public func Counter(start: int) -> void {
        this.value = start
    }
    public func read() -> int {
        return this.value
    }
}
func main() -> int {
    let c = new Counter(6)
    return c.read()
}
```

Prepared MIR (`4 alloca(s) promoted, 2 call(s) inlined`):
```text
define i32 @Counter_read(ptr<i8> %v1 /* this */) {
  bb0 (entry):
    %v4 = gep.field %v1, 1
    %v5 = load i32, %v4
    ret %v5
}
define void @Counter_Counter(ptr<i8> %v1 /* this */, i32 %v2 /* start */) {
  bb0 (entry):
    %v6 = gep.field %v1, 1
    store %v6, %v2
    ret void
}
```

Neither `Counter_Counter` nor `Counter_read` retains or releases `this`:
method `this` is a borrowed reference kept alive by the caller (`main` holds
ownership and emits `arc.release %v2` after reading `6`).

CVM observation:
```text
exit=6
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=1 releases=1 collections=2 suspects=0 collected=0
```

---

## Part 4: Explicitly Unsupported Managed Features

- `MIR_DROP` on direct x86-64 and `--native`.
- Explicit `&Class` borrowed parameters on direct x86-64 calls (method `this`
  is supported).
- Managed strings, `strbuf`, slices, closures, and `__array` on direct x86-64.
- Hidden allocation names beginning with `$` or `_`.
- Concurrent / multi-threaded cycle collection.
- Resurrection inside destructors.
