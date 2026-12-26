# When to Collect Cycles

The collector finds garbage by looking at everything a suspect can reach. How
often that happens decides what it costs. This page compares the policy of
compiled programs and the interpreter, `work`, with others and says what a policy
may and may not change. Until December 2026 the policy was `backoff`.

## Policies

An object becomes a suspect when a release leaves it alive and it has managed
fields. It is not added twice while it waits.

| `CASPRIX_GC_POLICY` | A collection starts |
| --- | --- |
| `backoff` | At the first suspect. After four collections in a row that freed nothing, the number doubles each time, up to 4096. One that frees something sets it back to 1 |
| `fixed:N` | At N suspects |
| `work` | As `backoff`, but not before one suspect for every 16 objects and references that the last collection looked at (at most 65,536), unless the live bytes have grown by half since then |

Every policy also collects at the end of the program.

## What It Costs

`node tests/benchmarks/collector_policies.js <casprix>` prints the full table.
The counts are the same on every machine. Objects and references looked at:

| Workload | `backoff` | `fixed:256` | `work` |
| --- | ---: | ---: | ---: |
| 100,000 rings of two objects | 2,600,000 | 1,600,000 | 2,600,000 |
| 20 walks along a list of 5000 | 614,000 | 4,571,360 | 626,455 |
| Rings beside a list of 3000 that is in use | 12,117,563 | 376,870 | 170,352 |
| 10 rings of 10,000 objects | 3,051,106 | 12,599,450 | 2,015,020 |
| 200 rings of 200 objects | 1,770,843 | 386,275 | 937,858 |
| Objects without managed fields | 0 | 0 | 0 |
| 200,000 reads from an array of 8 objects | 36 | 0 | 36 |
| 100,000 closures over one object | 212 | not measured | 212 |

The third row is the case that matters: a program with a large data structure
that also makes small cyclic garbage. Each ring that is freed resets `backoff`
to 1, so the whole list is looked at again soon after.

| Length of the list, and number of rings | `backoff` | `work` |
| ---: | ---: | ---: |
| 1500 | 3,041,552 | 85,344 |
| 3000 | 12,117,563 | 170,352 |
| 6000 | 48,306,490 | 334,577 |

With `backoff` the work grows with the square of the size, with `work` in
proportion to it. Always collecting at the first suspect (`fixed:1`) is worse
again: 1,050,379,962 for the 20 walks, and more than 5 seconds for the rings of
10,000.

A fixed number is good for one size of graph and bad for others: 256 is best for
many small rings and four to seven times worse for large graphs that are alive.

## Memory

A policy that waits keeps garbage longer. The number of suspects does not bound
it, because one suspect can hold a graph of any size. That is why `work` also
looks at the bytes: between two suspects, live memory cannot pass one and a half
times what the last collection left without starting the next one. Most objects
alive at once:

| Workload | `backoff` | `fixed:4096` | `work` |
| --- | ---: | ---: | ---: |
| 200 rings of 200 objects | 385 | 4098 | 302 |
| Rings beside a list of 3000 | 4098 | 5730 | 3898 |
| 10 rings of 10,000 objects | 13,736 | 13,722 | 14,486 |

## What a Policy Must Not Change

- The result of a program. It has no way to observe a collection: there are no
  destructors to write and no weak references in the language.
- `unreclaimed=0` at the end. The last collection is not subject to the policy.
- The moment for a small graph. With fewer than 16 objects and references in
  reach, `work` acts like `backoff`, so a test of a small cycle sees the same.
- An object that no suspect reaches is never freed by a collection. A policy only
  chooses the time, never the roots.
- Collections start in a release. An allocation or a safe point would need every
  live reference to be counted at that moment, and temporaries of the generated
  code are not.

## Not Done

- No generations and no concurrent collection. Nothing measured asks for them.
- The time of one collection is not bounded. A program that needs short pauses
  would need a collector that can stop and go on.
