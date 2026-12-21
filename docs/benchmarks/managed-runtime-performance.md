# Managed runtime performance

Corrective lifecycle changes in this phase reuse the existing ARC and
cycle collector. They do not add retain/release elimination or escape-driven
stack promotion.

Measurements below are from the regular WSL Debug runtime build on this
host. The benchmark driver is a test-only C program linked against
`libcasprix_runtime.a`. One warmup run was discarded. Five measured runs
used 200,000 leaf allocations.

| Metric | Median | Min | Max |
| --- | ---: | ---: | ---: |
| Leaf allocation | 161.3 ns | 155.6 ns | 164.8 ns |
| Retain | 43.7 ns | 42.5 ns | 45.3 ns |
| Retain-balanced release pair | 137.9 ns | 124.4 ns | 140.1 ns |
| Two-object cycle create and reclaim | 1276.2 ns | 1259.9 ns | 1336.5 ns |

Every measured cycle run ended with `live_objects=0`.

A separate stability driver reclaimed 100, 1,000, and 10,000 two-object
cycles. After each workload the live-object count was 0 and the destructor
count was exactly twice the iteration count.

These numbers are after the shared-runtime repair. A same-host baseline
from before the CVM and destructor-release changes was not retained, so
this phase does not claim a speedup or regression against the previous
candidate.

The functional change that can affect cycle latency is the CVM and native
class threshold of 1. Small programs collect immediately after a surviving
scanned release. That is a correctness choice for lifecycle observation,
not an optimization.
