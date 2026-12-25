# Cycle collector correctness audit

The collector in `runtime/memory/cycle_gc.c` is a Bacon-Rajan style
synchronous trial-deletion collector. This audit records the implemented
algorithm and the deviations visible in source.

## Implemented algorithm

1. `cycle_gc_add_suspect` ignores null, acyclic, deallocating, unscanned,
   already-buffered, and non-positive-count objects. Eligible objects are
   marked purple and appended to the suspect buffer.
2. `cycle_gc_collect` refuses re-entry while `collecting` is true.
3. Mark: each purple suspect with a positive count is painted gray and its
   scanner trial-decrements children.
4. Scan: a gray object with remaining count is painted black and its
   children are restored; otherwise it is painted white and children are
   scanned. The surviving root is not incremented: trial deletion never
   decremented that root. Child restoration does increment each child,
   undoing the trial decrement.
5. After scan, edges from white parents to surviving non-green children
   are restored. Those parents are then painted white again.
6. Collect: white objects, or objects whose count is already zero, are
   finalized through `cycle_clear` when present, then `arc_cycle_collect`.
   Cycle-clear collects white children and releases surviving children
   whose count is still positive.
7. The suspect buffer is cleared after collection.

## Source deviations from a textbook Bacon-Rajan collector

- Trial decrements mutate `strong_count` directly. They do not go through
  `arc_release`.
- Restore also mutates `strong_count` directly.
- An earlier implementation restored a surviving root by calling the child
  visitor on that root. That incremented a count trial deletion had never
  decremented. After CVM and native releases began registering suspects,
  a still-owned scanned object could keep an inflated strong count after
  collection. Scan now paints the surviving root black and restores only
  its children.
- Child restoration must increment an already-black child. Trial deletion
  decremented every scanned edge, including an edge into an object that
  another surviving parent already restored. Skipping that increment left
  a cycle member under-counted after collection.
- ScanBlack restores edges only from surviving parents. Casprix cycle-clear
  then releases surviving children of garbage objects. Those white-parent
  edges must be restored after scan and before cycle-clear; otherwise a
  scanned external child is decremented twice. Green acyclic children are
  not trial-decremented, so they are not restored and are released once by
  cycle-clear.
- Collection is synchronous and threshold-triggered. There is no concurrent
  mutator protocol.
- `cycle_gc_collect` treats `strong_count == 0` as collectible even if the
  color is not white.
- If the suspect buffer cannot grow, a new suspect is dropped.
- Green/acyclic objects are skipped by trial deletion.
- Candidate restoration happens only for objects still reachable from the
  suspect set after trial deletion. External roots are represented only by
  leftover strong counts.

Reference-count zero and graph unreachability are not the same event. A
cycle can keep every member at count 1 after the last external root is
released. That is why suspect registration exists.

## Evidence from this phase

Runtime oracle `tests/runtime/test_native_class.c` covers leaf objects,
self-cycles, two- and three-object cycles, shared children, a cycle that
loses its last root later, repeated collection, and a no-candidate
collection.

CVM now reclaims self, two-object, and three-object cycles and reports
`live_objects=0` after VM teardown.

A nested fixture keeps a two-object cycle alive only through `box.child`.
After the inner locals are released, collection correctly leaves the rooted
cycle alive. Destroying `box` previously released the child without suspect
registration and left two live objects. Ordinary destructor releases now
use `mem_arc_release`, so that cycle is collected.

The independent graph oracle in `tests/compiler/managed_graph_oracle.py`
computes reachability from roots and edges. It does not reproduce trial
deletion. Its self-check covers an unreachable two-cycle, a rooted cycle,
an externally reachable child, and detection of leftover objects or double
destruction.

## Remaining limitations

- The collector is not a concurrent collector.
- Resurrection during destruction is unsupported.
- Strings, slices, and closures remain outside the ordinary-class subset
  on the direct backend.
- A dropped suspect after allocation failure of buffer growth is a leak of
  collection opportunity, not a silent free.
