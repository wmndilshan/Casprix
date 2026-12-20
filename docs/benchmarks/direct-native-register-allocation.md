# Direct native register allocation benchmarks

Baseline compiler: exported tree of `1a70bbe99f67cbe0737393f137a87e4e6551760c`.
Candidate compiler: the allocator tree after `2946c1b` and `46aaae2` on
`feat/mir-native-regalloc`.
Host: Windows x64. Each cell is the median of 11 runs of the generated
executable. Times are milliseconds.

| Workload | Level | Baseline | Candidate |
| --- | --- | ---: | ---: |
| loop_sum | O0 | 31.124 | 33.334 |
| loop_sum | O2 | 32.147 | 21.693 |
| call_step | O0 | 24.432 | 17.140 |
| call_step | O2 | 22.682 | 18.732 |
| array_scan | O0 | 32.614 | 28.443 |
| array_scan | O2 | 28.496 | 20.688 |

`loop_sum` adds 0 through 2999999. `call_step` calls a one-line increment
800000 times; O2 inlines that call on both compilers. `array_scan` writes
eight initialized elements and reads them 200000 times.

The O0 loop cell was slightly slower on the candidate in this run. The other
cells were faster. These medians compare the two direct backends on this
machine. They are not a throughput guarantee.
