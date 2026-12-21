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

## Post-Restructuring Windows x64 Verification (Current Tree)

Measured with a standalone test-only C driver (`build/bench_tmp/bench_managed.c`,
uncommitted) compiled with `gcc -O2` and linked against
`build/dev/libcasprix_runtime.a` on Windows x64 (MinGW GCC 12.2.0).
One warmup run was discarded; 5 measured runs used 200,000 leaf operations
and 10,000 two-object cycles.

| Metric | Median | Min | Max |
| --- | ---: | ---: | ---: |
| Leaf alloc + release | 353.2 ns | 341.2 ns | 494.8 ns |
| Retain | 34.9 ns | 33.1 ns | 43.7 ns |
| Release (non-final) | 34.7 ns | 32.0 ns | 46.5 ns |
| Two-object cycle create + reclaim | 1548.8 ns | 1485.6 ns | 1672.4 ns |

Long-running stability checks (same binary, observed before exit):

| Iterations | Live delta | Destructors | Expected | Result |
| ---: | ---: | ---: | ---: | --- |
| 100 | 0 | 200 | 200 | PASS |
| 1,000 | 0 | 2,000 | 2,000 | PASS |
| 10,000 | 0 | 20,000 | 20,000 | PASS |
