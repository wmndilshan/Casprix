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
- Largest frame: `MIR_X86_64_DIRECT_FRAME_LIMIT` = 65,520 bytes
  (`src/compiler/ir/mir_x86_64_direct.h`). The prologue touches every page of a
  frame larger than 4 KiB before it moves `rsp`, so that no frame steps over the
  guard page.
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

- `mir_lower_type_is_arc_class`: identifies classes (excluding enums), arrays,
  strings, `strbuf` and function values as ARC-managed slots. Slices are not.
- `mir_lower_expr_transfers_fresh_arc`: true when an expression already yields
  a +1 reference (`new`, literals, managed call results, `move x`).
- `mir_lower_store_arc_owned`: load the old value, retain the new one unless it
  is fresh, store, release the old value.
- `mir_lower_hold`: retains a value that is only lent by a field, an element or
  a variable while a call that could free it runs.
- `lower_return`: a returned local is moved out of its slot before the scope
  releases run, so it is not released.

**Calling convention**, shared by all MIR backends:

| Parameter or result | Who releases |
| --- | --- |
| Owned managed parameter | Callee. The caller retains first unless the value is fresh |
| `&T` / `&mut T`, method receiver, extern argument | Nobody: the reference is lent for the call |
| Slice | Nobody: passed as pointer and `i64` length |
| Managed result | Caller owns it (+1) |

Moves and drops store null in the slot. Scope exits release every owned slot on
every path, and releasing null does nothing, so no path analysis is needed.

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

- Destroying an object can destroy the objects it refers to, and so on. The
  dead objects wait in a list (`next_dead`, in place of `cycle_clear`) and the
  outermost release destroys them, so the depth of a structure does not matter.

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
   paints eligible objects purple and appends to `cc->suspects`. The buffer
   owns a weak reference to every entry, because an object may die by an
   ordinary release while it waits; its header must stay readable until
   `forget_suspect` removes the entry.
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
6. The CVM and compiled programs use the same policy
   (`cycle_gc_program_config`): one suspect is enough while the graph is small.
   Program exit runs a final collection. The policies, their costs and
   `CASPRIX_GC_POLICY` are described in
   [cycle-collection-policy.md](../research/cycle-collection-policy.md).
7. Destructors run by a collection can buffer new suspects. `collect_pass`
   handles the entries present at its start, and `cycle_gc_collect` repeats it
   until the buffer is empty.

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

## Part 4: Managed Data Types Extension (`feat/managed-data-types`)

### 4.1 Explicit Allocation Kinds (`MirAllocKind`)

Defined at file scope in `src/compiler/ir/mir.h`:

- `MIR_ALLOC_CLASS = 0` — ordinary class instance (retains name check via
  `direct_class_name_ok` so `$var` negative tests stay rejected).
- `MIR_ALLOC_ARRAY = 1` — heap dynamic array literal (`[meta* @ 0][int64_t len @ 8][8B elems @ 16...]`).
- `MIR_ALLOC_CLOSURE = 2` — closure environment (see Part 5).
- `MIR_ALLOC_VAR = 3` — heap-promoted captured variable box (reserved; lowering
  never emits it, because captures are by value).

`mir_backend_caps.c:direct_alloc_supported` classifies allocations using
`alloc_kind` rather than brittle `$`/`_`-only name filtering.

### 4.2 Managed Dynamic Arrays

Heap arrays reserve slot 0 (offset 0) for the runtime metadata pointer
(`CvmObjHeader*` on CVM, `CasprixNativeClassInfo*` on native), slot 1
(offset 8) for the 64-bit element count, and store 8-byte elements starting
at slot 2 (offset 16). This resolves the historical CVM `0xC0000005` crash
caused by writing length over the header pointer at offset 0.

Size calculation checks overflow: `count < 0 || count > (INT_MAX / 8) - 2`,
producing `(count + 2) * 8` bytes (16 bytes minimum for `[]`). Managed
element literals currently support up to 64 tracked managed offsets.
`EXPR_ARRAY_LITERAL` is listed in `mir_lower_expr_transfers_fresh_arc`, so
fresh literals are not redundantly retained. Static arrays and slices remain
zero-based (no `+2` bias).

#### Real Trace: Primitive Array Read (`prim_read.cpx`)

```cpx
func main() -> int {
    let a = [10, 20, 30]
    return a[1]
}
```

Prepared MIR (`build/traces_tmp/prim_read.mir`):
```text
define i32 @main() {
  bb0 (entry):
    %v2 = obj.alloc @Array, 40 [array]
    %v3 = const.int i64 1
    %v4 = gep.elem %v2, %v3
    %v5 = const.int i64 3
    store %v4, %v5
    %v6 = const.int i64 2
    %v7 = gep.elem %v2, %v6
    %v8 = const.int i32 10
    store %v7, %v8
    %v9 = const.int i64 3
    %v10 = gep.elem %v2, %v9
    %v11 = const.int i32 20
    store %v10, %v11
    %v12 = const.int i64 4
    %v13 = gep.elem %v2, %v12
    %v14 = const.int i32 30
    store %v13, %v14
    %v16 = const.int i32 1
    %v17 = const.int i32 2
    %v18 = add i32 %v16, %v17
    %v19 = gep.elem %v2, %v18
    %v20 = load i32, %v19
    arc.release %v2
    ret %v20
}
```

CVM observation:
```text
exit=20
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=1 releases=1 collections=2 suspects=0 collected=0
```

#### Real Trace: Managed Element Cycle (`managed_elem_cycle.cpx`)

```cpx
class Node {
    mut next: Node
    mut val: int
}
func main() -> int {
    let a = new Node()
    let b = new Node()
    a.val = 5
    b.val = 9
    a.next = b
    b.next = a
    let arr = [a, b]
    return a.val + b.val
}
```

Generated `.rodata` descriptor (`build/traces_tmp/managed_elem_cycle.asm`):
```nasm
cpx_cls_name_2: db "Array", 0
align 4
cpx_cls_off_2:
    dd 16
    dd 24
```

CVM observation:
```text
exit=14
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=3 releases=5 collections=6 suspects=4 collected=2
```

### 4.3 Managed ARC Strings

Implemented in `runtime/memory/native_string.h` and
`runtime/memory/native_string.c`:

- Layout: `[ArcHeader (ARC_FLAG_ACYCLIC, destructor=NULL, scanner=NULL)][char data[len + 1]]`.
- The payload pointer returned by `arc_alloc_full` is the NUL-terminated
  `char*`, so C string operations work directly without exposing `ArcHeader`.
- API: `casprix_native_str_from_cstr`, `casprix_native_str_concat`,
  `casprix_native_str_len`, `casprix_native_str_eq` (NULL treated as `""`,
  overflow/OOM aborts deterministically).
- `MIR_CONST_STRING` is tracked in `mir_liveness.c:collect_inst`,
  `mir_regalloc.c`, `mir_x86_64_direct_frame.c`, `mir_backend_caps.c`
  (including `direct_ptr_class` returning `2` = heap pointer), and lowered to
  `casprix_native_str_from_cstr` across CVM, direct x86-64 (hex-encoded
  `.rodata` bytes), and generated C.
- In `mir_lower.c:lower_binary`, fresh temporary string operands
  (`mir_lower_expr_transfers_fresh_arc`) are released immediately after
  `casprix_native_str_concat` / `casprix_native_str_eq` returns, preventing
  leaks on direct native and `--native`.
- String `!=` emits `MIR_CMP_EQ(eq, const.bool false)` instead of
  `logic.not`, keeping direct x86-64 lowering simple and uniform.
- On CVM, `cvm_class_dtor` and `cvm_class_cycle_clear` untrack leaf
  children (`!ch->destructor && arc_strong_count(child) <= 1`) from
  `owner_vm->heap_objs` before releasing, and `cvm_state_destroy` defers
  clearing `owner_vm` until after teardown collection and emergency reclaim.

#### Real Trace: String Concatenation & Equality (`str_concat_eq.cpx`)

```text
define i32 @main() {
  bb0 (entry):
    %v2 = const.string "hello "
    %v4 = const.string "world"
    %v8 = call ptr<i8> @casprix_native_str_concat(%v2, %v4)
    arc.retain %v8
    %v12 = const.string "hello world"
    %v13 = call bool @casprix_native_str_eq(%v8, %v12)
    arc.release %v12
    condbr %v13, bb1, bb2
  bb1 (if.then):  ; preds: bb0
    %v16 = call bool @casprix_native_str_eq(%v2, %v4)
    %v17 = const.bool false
    %v18 = cmp.eq bool %v16, %v17
    condbr %v18, bb3, bb4
  ...
```

Generated assembly (`build/traces_tmp/str_concat_eq.asm`):
```nasm
cpx_str_0: db 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x20, 0
cpx_str_1: db 0x77, 0x6f, 0x72, 0x6c, 0x64, 0
cpx_str_2: db 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x20, 0x77, 0x6f, 0x72, 0x6c, 0x64, 0
```

CVM observation:
```text
exit=7
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=4 releases=5 collections=2 suspects=0 collected=0
```

#### Real Trace: Returned String Stored in Class Field (`str_return_and_field.cpx`)

```text
define ptr<i8> @make_greeting() {
  bb0 (entry):
    %v2 = const.string "hi "
    %v3 = const.string "cpx"
    %v4 = call ptr<i8> @casprix_native_str_concat(%v2, %v3)
    arc.release %v2
    arc.release %v3
    %v6 = const.null ptr<i8>
    arc.release %v6
    ret %v4
}
```

CVM observation:
```text
exit=11
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=5 releases=5 collections=2 suspects=0 collected=0
```

### 4.4 Borrowed Non-Owning Slices & Lifetime Safety (`2e96dc4`)

`TYPE_SLICE` was removed from `mir_lower_type_is_arc_class` because slices
are non-owning interior pointers into backing storage; emitting ARC retain
or release directly on a slice pointer is invalid.

Compile-time lifetime enforcement (`src/compiler/sema/sema_{stmts,lambda}.c`,
`src/compiler/sema/ownership_check.c`):

- Binding `let s = a[lo..hi]` records a shared borrow (`add_borrow` +
  `ownership_bind_loan`) against `a`, released automatically in
  `validate_scope_end`.
- Moving (`move a`) or reassigning (`a = ...`) a backing array while a slice
  borrows it is rejected (`"Cannot move 'a' while borrowed"`,
  `"Cannot assign to 'a' while borrowed"`).
- Returning a slice borrowing a local array is rejected
  (`"Cannot return slice borrowing local variable '...'"`).
- Storing a borrowed slice into a class field is rejected
  (`"Cannot store borrowed slice into class field"`), and so is storing one in a
  module variable from inside a function.
- At the MIR verification level, `mir_backend_caps.c:direct_ptr_class`
  classifies `MIR_GET_ELEM_PTR` derived from `MIR_ALLOC_ARRAY` as `3`
  (non-escaping interior pointer).

#### Real Trace: Subrange Slice (`slice_subrange.cpx`)

```cpx
func main() -> int {
    let a = [10, 20, 30, 40]
    let s = a[1..3]
    return s[0] + s[1]
}
```

Prepared MIR (`build/traces_tmp/slice_subrange.mir`):
```text
define i32 @main() {
  bb0 (entry):
    %v2 = obj.alloc @Array, 48 [array len=4 elem=8 managed=0]
    ...
    %v23 = gep.elem %v2, %v22    ; slice s = a[1..3] (biased by +2)
    %v26 = gep.elem %v23, %v25   ; s[0] (zero-based, 8B stride)
    %v27 = load i32, %v26
    %v30 = gep.elem %v23, %v29   ; s[1]
    %v31 = load i32, %v30
    %v32 = add i32 %v27, %v31
    arc.release %v2             ; releases owning array a only — never s
    ret %v32
}
```

CVM observation:
```text
exit=50
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=1 releases=1 collections=2 suspects=0 collected=0
```

### 4.5 Scalable `native_array` Runtime & Checked Bounds (`3ca87d4`)

Implemented in `runtime/memory/native_array.h`,
`runtime/memory/native_array.c`, and `cvm_heap_object_alloc_array` in
`runtime/vm/cvm_engine.c`:

- Payload layout: `[CasprixNativeArrayInfo* @ 0][int64_t length @ 8][elements @ 16...]`.
- Interned descriptor `CasprixNativeArrayInfo` is keyed solely by
  `(elem_size, managed_elems)` — O(1) metadata across arbitrary lengths
  (`0`, `1`, `63`, `64`, `65`, `128`, `1,024`, `10,000`).
- Scanner, cycle-clear, and destructor iterate `0..length-1` using the
  payload length slot, completely removing the historical 64-offset cap.
- Overflow-checked size calculation:
  `(uint64_t)length > (SIZE_MAX - 16u) / (size_t)elem_size` aborts cleanly
  with `NATIVE ARRAY ERROR: array allocation size overflow`.
- Heap-array element reads and writes emit a noncapturing call to
  `casprix_native_array_bounds_check(arr, idx_i64)` before `gep.elem`:
  aborts on native with `NATIVE ARRAY ERROR: index out of bounds (...)` and
  traps cleanly on CVM (`trap_code = 7`).
- Shared `MemoryManager` and destroy counter are reused via
  `casprix_native_mm()` / `casprix_native_record_destroy()`.

#### Real Trace: 70-Element Managed Array (`managed_70_elems.cpx`)

```text
define i32 @main() {
  bb0 (entry):
    %v2 = obj.alloc @Node, 16
    ...
    %v7 = obj.alloc @Array, 576 [array len=70 elem=8 managed=1]
    ...
}
```

Native assembly calls `casprix_native_array_alloc` with zero `.rodata`
offset array. CVM observation:
```text
exit=19
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=2 releases=72 collections=2 suspects=0 collected=0
```

### 4.6 Lightweight Native Runtime Archive (`6a85c8a`)

`CMakeLists.txt` and `Makefile` build `libcasprix_managed_rt.a` (lightweight
runtime archive placed next to `casprix`), and `src/driver/pipeline.c`
discovers it via `GetModuleFileNameA` (Windows) / `/proc/self/exe` (Unix)
when `CASPRIX_RUNTIME_LIB`, Skia, and AI core are not requested. This
eliminates per-link C recompilation (13.8×–43.4× faster end-to-end
compile+link on Windows) and omits unnecessary `-lws2_32 -ladvapi32` flags
while preserving strict `.casprix-sanitizers` metadata verification.

---

## Part 5: Borrows, Drops, `strbuf` and Closures

The traces below are real output of `--mir-native-direct --dump-mir` at `-O0`.
CVM and native runs of each program return the same value and end with
`unreclaimed=0`.

### 5.1 Explicit Borrows, `drop` and `strbuf`

```text
func note(l: &mut Log, sb: strbuf) {
    l.lines = l.lines + 1
    sb.append("x")
}
func main() -> int {
    let l: Log = new Log()
    let sb: strbuf = strbuf_from("ab")
    note(&mut l, sb)
    drop(l)
    if sb.to_string() == "abx" { return 7 }
    return 1
}
```

```text
%v2 = obj.alloc @Log, 16
%v4 = const.string "ab"
%v5 = call ptr<i8> @casprix_native_strbuf_from_cstr(%v4)
arc.release %v4                    ; literal temporary
%v7 = borrow.mut %v2               ; l is lent: no retain
arc.retain %v5                     ; sb is owned by the callee
call void @note(%v7, %v5)
%v10 = const.null ptr<i8>          ; l's slot after the drop
drop %v2                           ; destroys the Log now
...
arc.release %v5
arc.release %v10                   ; releasing null does nothing
ret %v15
```

`note` releases `sb` (`arc.release %v2`) before it returns and never releases
`l`. `drop` and `arc.release` reach the same runtime call,
`casprix_native_arc_release`.

A `strbuf` is an acyclic ARC leaf holding `{ data, length, capacity }`
(`runtime/memory/native_strbuf.h`). Its destructor frees `data`. All owners
share one buffer; `to_string()` returns an independent copy. The compiler side is
`src/compiler/sema/sema_strbuf.c` and `src/compiler/ir/mir_lower_strbuf.c`.

### 5.2 Closures

Every function value is a pointer to a closure object, including plain
functions used as values (through an `__fnref_<name>` thunk):

```text
[metadata* @ 0][code* @ 8][capture 0 @ 16][capture 1 @ 24] ...
```

The code takes the closure object as a hidden first argument and reads the
captures from it. Captures are copies made when the closure is created. Managed
captures are retained then, and listed in the metadata, so the shared scanner and
destructor handle them like class fields. Lowering is in
`src/compiler/ir/mir_lower_closure.c`; capture analysis is in
`src/compiler/middle/closure.c`.

A closure stored in an object that it captures forms a cycle:

```text
class Node {
    mut v: int
    mut cb: lambda(int) -> int
}
func main() -> int {
    let n: Node = new Node()
    n.v = 4
    n.cb = |x: int| => x + n.v
    let f: lambda(int) -> int = n.cb
    return f(3)
}
```

```text
%v6 = obj.alloc @$closure, 24 [closure]
%v7 = const.func fn(ptr<i8>, i32) -> i32 @__lambda_0
%v8 = gep.field %v6, 1
store %v8, %v7
arc.retain %v2                     ; the capture owns n
%v10 = gep.field %v6, 2
store %v10, %v2
%v12 = gep.field %v2, 2
%v13 = load ptr<i8>, %v12
store %v12, %v6                    ; the field takes the fresh closure
arc.release %v13                   ; old field value (null)
...
%v20 = gep.field %v17, 1
%v21 = load fn(ptr<i8>, i32) -> i32, %v20
%v22 = call.indirect %v21(%v17, %v19)
arc.release %v17
arc.release %v2                    ; n becomes a cycle suspect
```

```text
CVM_ARC_STATS live_objects=0 live_bytes=0 allocations=2 releases=3 collections=5 suspects=3 collected=2 unreclaimed=0
NATIVE_ARC_STATS unreclaimed=0 live_bytes=0 allocations=2
```

In the direct x86-64 backend a function constant is `lea rax, [rel __lambda_0]`
and an indirect call loads its target into `rax` before the argument registers.

### 5.3 Module-Level Variables

Top-level statements are lowered into `__casprix_entry`. If the program also
defines `main`, they go into `__casprix_toplevel`, the user's function becomes
`__casprix_user_main`, and a generated `main` calls both in that order. Managed
module-level variables are released after the last statement, or after the
user's `main` returns.

On direct x86-64 a variable is an 8-byte `.bss` slot named
`__casprix_global_<n>`, and `MIR_GLOBAL_ADDR` is `lea rax, [rel ...]`.
Floating-point variables are rejected there.

### 5.4 Classes and Virtual Calls

`MirModule.classes` has one `MirClass` for each class the program creates:
size, offsets of all managed fields including inherited ones, and the method
table. It is the only description of a class in MIR; allocation, the cycle
collector's scanner and dispatch all read it.

A method keeps the slot of the method it overrides. A call becomes a virtual
call only if some subclass overrides the method. Other calls stay direct, and so
do `super.m()` and `new X().m()`, where the implementation is known.

```text
class Square extends Shape { func area() -> int { return this.n * this.n + super.area() } }
func measure(s: Shape) -> int { return s.area() }

define i32 @measure(ptr<i8> %v1 /* s */) {
    %v4 = method.addr %v1, slot 0      ; object's class -> methods[0]
    %v5 = call.indirect %v4(%v1)       ; the receiver is lent
    arc.release %v1                    ; the parameter is owned by the callee
    ret %v5
}
define i32 @Square_area(...) { ... %v11 = call i32 @Shape_area(%v1) ... }   ; super
```

Direct x86-64 (Windows) turns `method.addr` into three loads:

```nasm
    mov rax, rbx               ; object
    mov rax, qword [rax]       ; payload word 0: CasprixNativeClassInfo
    mov rax, qword [rax]       ; .methods
    mov rax, qword [rax + 0]   ; slot 0
    ...
    call rax

__casprix_methods_0:
    dq Square_area
__casprix_class_0:
    dq __casprix_methods_0     ; methods
    dq __casprix_name_0        ; name
    dd 16, 0                   ; size, managed fields
    dq 0                       ; managed offsets
    dq 0, 0                    ; refs (0: part of the program image), next
```

| Backend | Class description | Allocation | Lookup |
| --- | --- | --- | --- |
| CVM | `MirClass*` in `CvmObjHeader.type` | `MIR_OBJ_ALLOC` | `cvm_method_code`; a null receiver traps (6) |
| Direct x86-64 | `__casprix_class_<id>` | `casprix_native_class_new` | three loads |
| Generated C | `cpx_class_<id>` | `casprix_native_class_new` | three loads |
| Legacy | `__vtable_<Class>` | its own allocator | vtable load |

Objects have no table of their own: the class pointer takes the payload word
that held the metadata pointer before, so object size is unchanged.

`sema_classes.c` registers a parent before its subclasses whatever the source
order, and rejects inheritance cycles, unknown parents, methods declared twice
and overrides whose parameters, ownership, result or `static` differ. A method
that runs during construction is dispatched on the final class.

### 5.5 How This Is Tested

- `tests/compiler/check_{explicit_ownership,managed_strbuf,managed_closures,managed_lifetimes,temporaries,module_variables,enums,inheritance}.cmake`:
  fixed programs on CVM, direct, direct spill-all and `--native` at `-O0` and
  `-O2`. Each checks the result and that nothing is left unreclaimed.
- `tests/compiler/managed_graph_oracle.py --fuzz-runtime`: random graphs of all
  managed kinds, with subclass objects, module variables and temporaries,
  replayed on the runtime and compared with a reachability model.
- `tests/compiler/managed_program_fuzz.py`: random whole programs compared with a
  Python model of their result: closures, inheritance, dispatch, `super`, module
  variables and temporaries. With `--invalid`, a copy of each program with one
  mistake must be rejected with the right message.

---

## Part 6: Explicitly Unsupported Managed Features

The compiler rejects these unless the entry says otherwise:

- Mutable captures, capturing a variable that is reassigned after the capture,
  and capturing a borrow, slice, struct or static array.
- Closures that take slice or borrowed parameters.
- Static fields that are slices or fixed arrays. Static initializers run in the
  order of declaration, before the first statement of the program; one that
  reads a later field sees zero.
- Assigning to `super.field`, and methods of `impl Trait for Class` blocks that
  use `this`.
- Returning a slice, from any function. A slice does not own its array, and the
  language has no way to say which argument a returned slice borrows from. A
  caller could not know what to keep alive.
- Direct x86-64 frames larger than 65,520 bytes, and floating point there.
- Class names beginning with `$` or `_` on direct x86-64.
- Owning slice views and dynamic array resizing.
- Resurrection inside destructors. **Not detected.**
- Use of the runtime from several threads. **Not detected.** The collector,
  statistics and metadata interning are unsynchronized.
- The legacy backend, which is the default, **leaks** replaced array elements
  and some fresh temporaries. The MIR backends do not.
- A program that traps in the CVM may leave objects unreclaimed.
- Capturing closures that leave the function that creates them, with the legacy
  backend. The MIR backends run them.

*(Resolved in Phase R: legacy AST backend string concatenation crash
`0xC0000005` fixed in `728c365`; cycle collector Phase 3 suspect UAF,
recursion, and O(N²) scan blowup fixed in `f944e22`; packed 1/2/4/8-byte
primitive heap arrays implemented in `ac2d14d`; symbol-identity borrow
provenance and checked slice range/index bounds implemented in `551297c`.)*

---

## Part 7: Future Optimization Research (Documented Only — Not Implemented)

The current phase prioritizes correctness, explicit contracts, and
maintainability. Candidate future research phases:

1. **Redundant retain/release elimination**: dataflow pairing of local
   `arc.retain` / `arc.release` across non-aliasing blocks (e.g., `alias = c`
   in `str_concat_eq.mir` and immediate null releases after return slot
   clearing).
2. **Immortal / interned string literals**: avoid heap ARC allocation for
   immutable literal constants using a static immortal flag in `ArcHeader`
   (must remain strictly opt-in and preserve `live_objects` invariants).
3. **Escape-driven stack promotion**: lower non-escaping `obj.alloc` of
   classes/arrays (e.g., `prim_read.mir`) to stack frames via the existing
   capture analysis.
4. **Scalar replacement of aggregates (SROA)**: eliminate non-escaping
   single-field wrapper objects and fixed-size literal arrays.
5. **ARC operation coalescing & batching**: fuse adjacent field/element
   releases at scope exit.
6. **Adaptive cycle collector scheduling**: replace threshold=1 observation
   mode with tunable suspect thresholds and generational heuristics.
7. **Runtime metadata optimization & thread safety**: synchronize
   `g_arc_stats`, suspect buffers, and class metadata intern lists (or make
   them per-context/thread-local).
