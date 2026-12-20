# Direct native register allocation

This note records the allocator used by the direct x86-64 backend after the
verified memory baseline `1a70bbe99f67cbe0737393f137a87e4e6551760c`.
The implementation commit is `2946c1b`.

## Why linear scan

The previous direct backend stored every SSA value in an 8-byte stack slot.
That model was correct, but every use reloaded memory and every definition
stored memory. The replacement has to preserve integer semantics, PHI copies,
call ABI, and the 4080-byte frame cap.

A deterministic linear scan over CFG live intervals was chosen because:

- The direct backend already emits one instruction stream per function and
  already lowers PHIs with parallel edge copies. Linear scan fits that shape
  without a second SSA rewrite.
- The allocatable set is small. Windows uses `rbx`, `rsi`, `rdi`, `r12`–`r15`,
  `r8`, and `r9`. System V uses `rbx`, `r12`–`r15`, `r8`, and `r9`.
- `rax` remains the emitter accumulator. `rcx` and `rdx` stay reserved for
  shifts and division. `r10` and `r11` stay emitter temporaries. `rsp` and
  `rbp` are never allocated.
- Values live across a call are restricted to callee-saved registers.
- The scan is deterministic: intervals are sorted by start, then value id.
  Spill selection picks the active register whose interval ends furthest.

Graph coloring was not used. The current functions are small, and a coloring
pass would add interference construction and coalescing without changing the
ABI or lifetime contracts this backend already has to prove.

## Liveness

`mir_liveness_compute` walks the real block list. PHI results are defined in
the successor. PHI operands are uses on the predecessor edge. Live-out unions
each successor live-in, removes that successor's PHI results, and adds the
PHI operands that arrive from the current predecessor. The fixed-point limit
is `n_blocks^2 + 2`. Non-convergence fails closed. An opcode outside the
direct-backend set also fails closed, so a constant payload cannot be mistaken
for an SSA use.

## Allocation and frames

Inclusive intervals expire only when `other.end < current.start`. Overlap is
`a0 <= b1 && b0 <= a1`. Unused parameters and results still receive spill
slots because emission materializes them.

Frame layout, from `rbp` downward:

1. callee-saved saves
2. spill slots
3. PHI temporary slots
4. call-argument marshal slots, when the function has register arguments
5. entry-block allocas

Call marshalling stages each register argument through a frame slot before
writing ABI registers. `r8` and `r9` are both allocatable and argument
registers, so a later argument can still be sitting in a register that an
earlier ABI move would overwrite.

`mir_x86_64_direct_local_end` runs the same allocation and frame plan as
emission, so the 4080-byte guard-page check matches the emitted frame.

## Verifier

`mir_regalloc_verify` rebuilds intervals and rejects a missing location, a
register outside the pool, a caller-saved register live across a call,
overlapping values that share a register or spill slot, and a saved register
that is not callee-saved. Emission runs this check before writing assembly.
