# Phase U Roadmap: Ownership-Aware ARC Optimization

No pass here is implemented. Steps U0 and U1, the measurements, are. This page
says what the compiler emits today, which operations are redundant, what proves that they are, and in which
order to build the passes.

## 1. Where Reference Counting Comes From

| Emitted by | When | Operation |
| --- | --- | --- |
| `mir_lower_abi.c`, `mir_lower_call_args` | An owned argument that is not a fresh value | retain before the call; the callee releases it |
| `mir_lower_ownership.c`, `mir_lower_emit_arc_releases_from` | Scope exit, `return`, `break`, `continue` | load each managed slot and release it |
| `mir_lower_ownership.c`, store helpers | Assignment to a variable, field or element | retain the new value, load and release the old one |
| `mir_lower.c`, member and index access | A managed field or element of a temporary | retain the result, release the temporary |
| `mir_lower.c`, `for x in` | Each iteration | retain the element, release it at the end |
| `mir_lower_closure.c` | Creating and entering a closure | retain each managed capture |

`mir_pass_arc_elision` (`mir_opt.c`) removes some pairs. It works in one basic
block and stops at any store, call or allocation, so it misses almost every pair
above. `mir_assert_ownership_valid` checks each function after every pass.

A real example, `main` of a program that passes a local object to a function:

```text
%v2 = obj.alloc @Square, 16
...
arc.retain %v2                  ; the callee gets its own reference
%v7 = call i32 @measure(%v2)    ; and releases it
arc.release %v2                 ; the variable dies here
ret %v7
```

`%v2` has no use after the call except its release. The caller could hand over
its reference, and both operations would go.

## 2. The Cost That Matters First

A release that leaves an object alive makes it a cycle suspect, and while the
graph is small it starts a collection at once. So a redundant retain/release pair
on an object with managed fields can cost a graph traversal, not two counter
updates. Removing pairs and collecting less often help the same
programs, and each hides the effect of the other in a benchmark. Measure them
separately.

## 3. Steps, in Order

### U0. Measure

Done. `CASPRIX_NATIVE_ARC_STATS=2` and `CASPRIX_CVM_ARC_STATS=2` print what
happened at run time. `--arc-report` prints what a pass could do about each
retain, looking at one block at a time (`mir_arc_report.c`):

| Class | Meaning | Repository programs | Generated programs |
| --- | --- | ---: | ---: |
| `adjacent` | Released again before anything can notice | 0 | 280 |
| `handover` | Released after its only use, an argument of a call | 177 | 227 |
| `borrow` | Only read until the release, across stores or calls | 0 | 85 |
| `kept` | Used in another way before the release | 17 | 1207 |
| `throwing` | As `handover`, but the block ends with an exception test | 0 | 1454 |
| `crossing` | Released in another block, or by somebody else | 62 | 4880 |
| All retains | | 256 | 8133 |

Measured at `-O2`: the repository programs are `examples` and
`tests/compiler/conformance`, the generated ones 60 files of the program fuzzer
and the exception tests. Two conclusions: U3 alone is worth it for ordinary
programs, and as soon as a program throws, a pass that stays in one block reaches
almost nothing.

Part of `crossing` is only an artifact: `simplify_cfg` does not join a block to
its only predecessor, so inlined bodies and calls whose exception test was
removed leave chains of blocks. Joining them first makes the block-local steps
reach further.

### U1. Collection threshold

Done. The policies and their costs are in
[cycle-collection-policy.md](cycle-collection-policy.md).

### U2. Ownership facts for each function

A backward analysis over the CFG that answers, for each managed value at each
point: who holds a reference (a slot, a parameter, a field, nobody but this
value), and is there a later use. Inputs that already exist: liveness
(`mir_liveness.c`), escape and capture summaries (`direct_cap_lookup` in
`mir_backend_caps.c`), parameter ownership (`MirCallSig`). The capture summaries
belong to the direct backend now. They have to become a MIR analysis first.

### U3. Hand over the last reference

`arc.retain x; call f(x); ...; arc.release x` with no use of `x` after the call
becomes `call f(x)`. The same rule covers storing a dying variable into a field
and returning it.

Needs: the value comes from one definition or slot, the release post-dominates
the call, and nothing between them can observe or clear the slot. A module
variable never qualifies, because any call can read it.

### U4. Remove pairs around borrowed use

Pairs whose object is kept alive by something else for the whole range: the
element variable of `for x in` when the body cannot change the array, a field
read that is only used before the next store, a parameter that is passed on.

Needs: proof that the other holder keeps its reference. A call that may run
arbitrary code ends the range, unless its summary says that it neither stores to
managed fields nor touches module variables. A dispatched call has the summary
of all methods in its slot; `direct_dispatched_arg_retained` shows how to find
them.

### U5. Parameters that need no reference

If every path of a function only reads an owned parameter, make it lent, and drop
the retain in all callers. Only for functions whose callers are all known: not
for `extern`, function values, or methods called through a slot, unless every
method in the slot qualifies.

### U6. Objects on the stack

Only after U2 to U5 are stable. An object qualifies if it does not escape, is not
in a cycle, and has a fixed size. Direct x86-64 frames are limited to 65,520
bytes. The cycle collector must never see such
an object: it would read an `ArcHeader` that is not there. A thrown object always
escapes, and so does everything it refers to.

What has to exist first:

| Prerequisite | Today | Missing |
| --- | --- | --- |
| Capture summary of each function: does a parameter reach a field, a module variable, a closure, the return value or a throw | `direct_cap_lookup`, for the direct backend | The same as a MIR analysis, to a fixed point over recursive calls |
| Contracts for functions without a body | An `extern` parameter is lent | A list of runtime functions that keep an argument |
| Dispatched calls | `direct_dispatched_arg_retained` looks at all methods of a slot | Use in every summary; an unknown receiver captures |
| Closures | Captures are by value and retain | Whether the closure itself escapes; if so, all captures do |
| Module variables and static fields | A store is a MIR instruction | Nothing: every such store is an escape |
| String literals | Each use allocates a new counted string (`casprix_native_str_from_cstr`) | Permanent strings: one static object for each literal, with a flag that retain and release respect. Saves the allocation without any escape analysis |
| Fields as separate values | `mem2reg` handles variables only | Needs that no address of the object is left; this removes the allocation without a stack object |

Replacing an object by its fields is the better first step: it needs no header on
the stack and nothing for the collector to avoid.

## 4. Rules for Every Step

- The number of live references at each call, store and return stays the same as
  seen by other code. `unreclaimed=0` must hold with and without the pass.
- One switch for each pass, off by default until its tests are in.
- The passes work on MIR, so the CVM and both native backends get them together.
  The legacy backend gets none.
- Traps and `throw`: today a program that traps may leave objects behind. A pass
  must not turn that into a use after free.
- The runtime is for one thread. Nothing here may assume more than that, and
  nothing here changes it.
- Order of destruction can change. The language has no user-defined destructors,
  so this is not observable now. If it gets them, U3 to U5 have to be reviewed.

## 5. Exceptions

An exception adds edges to the CFG but no hidden control flow: a call that can
throw is followed by a load of `__casprix.exception_id` and a branch. The normal
edge goes on, the other one enters the cleanup chain
([exceptions.md](../architecture/exceptions.md)). What follows for each step:

- **U2** needs nothing special. The analysis runs over ordinary blocks, and a
  value that is released in a cleanup block is simply used there.
- **U3** has to remove the release on *both* edges. `retain x; call f(x); test`
  has one release of `x` in the normal continuation and one in the cleanup chain.
  The callee takes over the reference also when it throws, because it releases
  its owned parameters while unwinding. If only the normal release were removed,
  the exceptional path would release twice.
- Cleanup blocks are shared. The block that releases `x` may be entered from
  several calls, and only one of them hands `x` over. The usual answer is to
  store null in the slot, as `move` does today: releasing null does nothing. The
  alternative is to split the chain at that block, which costs code.
- **U4** ends every range at a call that can throw, unless the other holder also
  survives the cleanup chain. A local variable does not: it is released there.
- **U5** is safe across exceptions, since a lent parameter is released by the
  caller on both edges anyway.
- The exception in flight is owned by a module variable. A pass must treat it as
  one: any call may take it or replace it.
- Order: the verifier checks ownership along both edges after every pass, so a
  mistake here fails to compile and does not reach a program.

## 6. Safety Net

| Check | Finds |
| --- | --- |
| `managed_program_fuzz.py` | Wrong results and leaks in whole programs with inheritance, dispatch, closures, module variables and temporaries |
| `managed_graph_oracle.py --fuzz-runtime` | Collector errors, independent of the compiler |
| `-O0` against `-O2` in both | Errors that only the optimized program has |
| ASan and LSan on Linux | Use after free that gives the right result by luck |
| `mir_assert_ownership_valid` | A pass that breaks the ownership rules in one function |

Still missing before U3: a mode of the program fuzzer that turns single passes on
and off, so that a failure names the pass.
