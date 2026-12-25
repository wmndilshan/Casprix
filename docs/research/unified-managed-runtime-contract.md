# Unified managed-object lifecycle contract

This note records the source contract used by CVM, direct native, generated C,
and legacy native after the CVM cycle-leak repair. It describes implemented
behavior in the current tree.

## Layers

1. Low-level ARC primitives live in `runtime/memory/arc.c`.
   - `arc_alloc_full` / `arc_alloc_full_aligned` allocate `[ArcHeader][payload]`.
   - Strong count starts at 1.
   - `arc_retain` and `arc_release` ignore null.
   - `arc_release_survived` decrements and reports whether the object survived.
   - These primitives do not register cycle suspects.

2. Public managed release is `mem_arc_release` in `runtime/memory/memory.c`.
   - Null is ignored.
   - The object is released with `arc_release_survived`.
   - If the object survived, has a scanner, and the pre-release count was
     greater than 1, it is registered with `cycle_gc_add_suspect`.
   - Collection then runs if the suspect threshold is reached.

3. Collector-internal child releases use `arc_release_survived`.
   - CVM: `cvm_class_cycle_clear`.
   - Native class runtime: `native_cycle_clear`.
   - These paths must not re-register objects that the collector is already
     processing.
   - Ordinary destructor child releases use `mem_arc_release`. A surviving
     scanned child can be the last external edge into a cycle. Cycle
     finalization skips destructor child releases because cycle-clear already
     broke those edges.

4. Backend adapters:
   - Direct native and generated C call `casprix_native_obj_alloc`,
     `casprix_native_arc_retain`, and `casprix_native_arc_release`.
   - Legacy native calls `arc_alloc_full` plus generated scanner/cycle-clear
     stubs, and releases ordinary locals through `casprix_managed_arc_release`.
   - CVM allocates with `arc_alloc_full` and releases MIR ownership through
     `cvm_arc_release_managed`, which now calls `mem_arc_release`.

## Release cases

| Case | Required behavior |
| --- | --- |
| Null | No-op |
| Non-final release of a scanned object | Decrement; register suspect |
| Final release | Destroy; do not register |
| Unscanned / acyclic object | Decrement or destroy; never a suspect. CVM and native leaves are marked acyclic at allocation. |
| Object already deallocating | Over-release aborts unless the header is finalized |
| Collector reentrancy | `cycle_gc_collect` returns 0 if already collecting |
| Nested destructor releases | Ordinary destruction uses `mem_arc_release`; cycle-clear uses `arc_release_survived` |
| Count overflow / underflow | Abort through the ARC count-error path |
| Allocation failure | CVM returns null and traps; native class allocation aborts |
| Runtime shutdown | CVM collects at VM destroy; native collection is threshold-driven |

## Why CVM previously leaked

The two-object fixture:

```
class Node { mut next: Node }
func main() -> int {
    let a = new Node()
    let b = new Node()
    a.next = b
    b.next = a
    return 2
}
```

Prepared MIR retains each field store and releases both locals. After those
releases both objects still have strong count 1 and point at each other.
CVM previously executed `MIR_ARC_RELEASE` through `arc_release_survived`, so
the survivors were never registered. Direct native already called
`casprix_native_arc_release` -> `mem_arc_release`.

The same fixture now reports `CVM_ARC_STATS live_objects=0` and no
LeakSanitizer finding. The program still returns 2; the return value alone is
not the reclamation evidence.

## Thresholds

The default collector threshold is 100 (`CYCLE_GC_DEFAULT_THRESHOLD`).
CVM and the native class runtime both create a process-lifetime
`MemoryManager` with threshold 1 so a small program collects as soon as a
surviving scanned object is released. CVM also forces collection at
`cvm_state_destroy`.
