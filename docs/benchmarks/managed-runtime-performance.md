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

## Managed Data Types Benchmarks & Stability (`feat/managed-data-types`)

Measured with `build/bench_tmp/bench_managed_types.c` (uncommitted) compiled
with `gcc -std=c11 -O2` and linked against `build/dev/libcasprix_runtime.a` on
Windows x64 (MinGW GCC 12.2.0). One warmup run was discarded; 5 measured runs
used 10,000 iterations for string/array allocation and 2,000 iterations for
cross-type cycle reclaim.

| Metric | Median | Min | Max |
| --- | ---: | ---: | ---: |
| String alloc + release (`from_cstr`) | 185.1 ns | 172.7 ns | 280.5 ns |
| String concat + release | 191.8 ns | 186.4 ns | 201.1 ns |
| Array alloc + release (24B, 1 managed slot) | 427.3 ns | 408.6 ns | 488.5 ns |
| Cross-type cycle reclaim (2 classes + array + 2 strings) | 3564.2 ns | 3368.1 ns | 3903.1 ns |

Long-running stability checks (observed before process exit):

| Workload | Iterations | Live delta | Destructors | Expected | Result |
| --- | ---: | ---: | ---: | ---: | --- |
| Strings (`from_cstr` + `concat` + release) | 100 | 0 | 0 | 0 | PASS |
| Array + class cycle | 100 | 0 | 200 | 200 | PASS |
| Cross-type (`Node` + `Array` + `Node` + 2 strings) | 100 | 0 | 300 | 300 | PASS |
| Strings (`from_cstr` + `concat` + release) | 1,000 | 0 | 0 | 0 | PASS |
| Array + class cycle | 1,000 | 0 | 2,000 | 2,000 | PASS |
| Cross-type (`Node` + `Array` + `Node` + 2 strings) | 1,000 | 0 | 3,000 | 3,000 | PASS |
| Strings (`from_cstr` + `concat` + release) | 10,000 | 0 | 0 | 0 | PASS |
| Array + class cycle | 10,000 | 0 | 20,000 | 20,000 | PASS |
| Cross-type (`Node` + `Array` + `Node` + 2 strings) | 10,000 | 0 | 30,000 | 30,000 | PASS |

Strings carry `ARC_FLAG_ACYCLIC` and `destructor = NULL`, so destructor count
is 0 while `live_delta = 0` confirms every allocation was reclaimed.

## Native Build & Linking Optimization (`6a85c8a`)

Root cause diagnosed on Windows x64 (MinGW GCC 12.2.0, Ninja Debug):
`find_prebuilt_lib_path()` did not search beside the running `casprix`
executable, so callers without `CASPRIX_RUNTIME_LIB` recompiled all 9 runtime
`.c` sources on every link. Link map (`build/bench_link/before_full.map`)
confirmed `managed_class` pulls only 6 of 80 members from
`libcasprix_runtime.a`.

| Archive | Byte Size | Members |
| --- | ---: | ---: |
| `libcasprix_runtime.a` (before / full) | 1,435,696 B | 80 |
| `libcasprix_managed_rt.a` (after / lightweight) | **146,452 B** | **10** (9.8× smaller) |

End-to-end `--mir-native-direct -O0` compile+link measurements:

| Workload | Before (`no_env`, inline `.c`) | Before (`with_full_rt`) | After (`auto_managed_rt`) | Speedup vs `no_env` | Exe Size (before → after) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `scalar` (cold 1st run) | 179,236 ms | 1,280 ms | 5,819 ms | 30.8× | 165,736 B → **58,289 B** |
| `int_arith` | 12,686 ms | 657 ms | **292 ms** | **43.4×** | 165,736 B → **58,289 B** |
| `func_call` | 9,491 ms | 801 ms | **688 ms** | **13.8×** | 165,754 B → **58,307 B** |
| `managed_class` | 9,677 ms | 3,260 ms | **278 ms** | **34.8×** | 166,349 B → **152,801 B** |
| `managed_str_arr` | 11,781 ms | 429 ms | **319 ms** | **36.9×** | 166,971 B → **158,285 B** |

Test-suite impact on Windows `build/dev`:
- `#85 compiler_mir_native_direct_int`: previously timed out at **3600s** → now **PASSED in 982.72s**
- `compiler_managed_strings` (32/32 cells): **248.45s → 61.75s** (4.0× faster)
- `compiler_managed_arrays` (40/40 cells, incl. 70-elem array & OOB tests): **262.00s → 55.58s** (4.7× faster)

## Scalable `native_array` Benchmarks & Stability (`3ca87d4`)

Measured with `gcc -std=c11 -O2` linked against `build/dev/libcasprix_managed_rt.a`:

| Workload | Iterations | Live delta | Destructors | Live `array_info` | Result |
| --- | ---: | ---: | ---: | ---: | --- |
| `native_array_70_cycle` | 100 | 0 | 200 | 0 | PASS |
| `native_array_70_cycle` | 1,000 | 0 | 2,000 | 0 | PASS |
| `native_array_70_cycle` | 10,000 | 0 | 20,000 | 0 | PASS |

| Metric | Iterations | Min | Median | Max |
| --- | ---: | ---: | ---: | ---: |
| `native_array_cycle` (len=128) | 100 | 1,090.0 µs | **1,167.6 µs** | 1,439.8 µs |
| `native_array_cycle` (len=1024) | 20 | 67,040.6 µs | **70,024.7 µs** | 98,796.2 µs |

## Cycle Collector Scalability Fix (`f944e22`)

Root cause diagnosed by profiling `native_array` cyclic construction:
`native_class.c` initializes `collection_threshold = 1`, which triggered
`N + 2` full Bacon–Rajan trial-deletion scans while constructing an `N`-element
cyclic array (each doubling of `N` quadrupled construction time). In
addition, all 6 traversal walkers used unbounded C recursion, and Phase 3
read `cc->suspects[i]` after earlier white-component traversal had already
freed peer suspects (a real heap-use-after-free bug exposed at `len = 10000`
above `max_suspects = 4096`).

Changes in `f944e22`:
- Replaced all 6 recursive walkers with iterative dynamic `CycleWorklist`s.
- Fixed Phase 3 with a 3-subpass design (`3a` gathers unique white nodes into
  `g_to_free` and clears `cc->suspects` with zero frees; `3b` restores
  `ARC_COLOR_WHITE` and runs `cycle_clear(obj, NULL)` with zero frees; `3c`
  marks `ARC_COLOR_BLACK` and calls `arc_cycle_collect`).
- Added adaptive fruitless backoff (`fruitless_streak >= 4` doubles
  `effective_threshold` up to `suspect_capacity`; reclaiming `> 0` objects
  resets `effective_threshold` to `config.collection_threshold`).

Measured on Windows x64 (`gcc -O2` against `build/dev/libcasprix_managed_rt.a`):

| `N` | BEFORE Total (µs) | BEFORE µs/node | BEFORE Collections | AFTER Build (µs) | AFTER Collect (µs) | AFTER Total (µs) | AFTER µs/node | AFTER Collections | Speedup |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 16 | 32.6 | 2.04 | 18 | 18.0 | 18.9 | 46.7 | 2.92 | 7 | 0.7× |
| 32 | 150.3 | 4.70 | 34 | 44.0 | 29.0 | 70.6 | 2.21 | 8 | 2.1× |
| 64 | 394.4 | 6.16 | 66 | 83.4 | 78.1 | 146.8 | 2.29 | 9 | 2.7× |
| 128 | 1,385.0 | 10.82 | 130 | 99.4 | 98.1 | 197.5 | 1.54 | 10 | 7.0× |
| 256 | 4,414.5 | 17.24 | 258 | 195.8 | 246.4 | 428.4 | 1.67 | 11 | 10.3× |
| 512 | 16,768.8 | 32.75 | 514 | 434.5 | 500.7 | 942.1 | 1.84 | 12 | 17.8× |
| 1,024 | 68,761.7 | 67.15 | 1,026 | 812.8 | 1,090.7 | **1,942.7** | **1.90** | **13** | **35.4×** |
| 2,048 | 321,727.2 | 157.09 | 2,050 | 1,709.6 | 1,997.6 | **3,707.2** | **1.81** | **14** | **86.8×** |
| 4,096 | (O(N²)) | — | — | 2,526.9 | 2,435.9 | **4,962.8** | **1.21** | **15** | — |
| 10,000 | (O(N²) + UAF) | — | — | 7,002.2 | 6,157.1 | **13,159.3** | **1.32** | **17** | — |

Every `N` reclaimed `N + 1` objects (`collected == suspects`).

## Packed Primitive Heap Array Payload (`ac2d14d`)

Measured by `tests/runtime/test_array_layout_oracle.c` via `arc_get_header(arr)->size`
(16-byte header `[metadata_ptr @ 0][int64_t length @ 8]` + packed elements at `@ 16`):

| Element Type | Stride | `len = 10,000` Payload Bytes | Unpacked (8B slot) Bytes | Savings |
| --- | ---: | ---: | ---: | ---: |
| `bool` / `i8` / `u8` | 1 B | **10,016 B** | 80,016 B | **7.99×** |
| `i16` / `u16` | 2 B | **20,016 B** | 80,016 B | 4.00× |
| `i32` / `u32` | 4 B | **40,016 B** | 80,016 B | 2.00× |
| `i64` / `u64` / managed | 8 B | 80,016 B | 80,016 B | 1.00× |

Note: bytes above exclude `ArcHeader` and CRT `malloc` allocator overhead.

## `strbuf`, Closures and the Buffered-Suspect Fix (`2f3b33f`)

Windows x64, MinGW GCC 12.2.0, `gcc -O2`, runtime sources of `8e26745` (before)
and of the current tree (after) with the same driver. Each cell is the range of
the medians of two runs with 11 samples each. The machine was not fully idle.

| Operation | Before | After |
| --- | ---: | ---: |
| Closure without managed captures: create and release | 466–481 ns | 432–463 ns |
| `strbuf`: create and release | 185–207 ns | 186–227 ns |
| `strbuf`: append 8 bytes, growing | 22–24 ns | 24–25 ns |
| Class and closure cycle: create and reclaim | 1,466–1,757 ns | 1,421–1,673 ns |
| Class, closure and `strbuf` cycle: create and reclaim | 1,900–2,033 ns | 1,819–1,931 ns |
| Retain and non-final release of a scanned object | 40–43 ns | 35–43 ns |

The ranges overlap, so the fix has no measurable cost. Every run ended with no
live objects. An ARC header takes 72 bytes; a `strbuf` adds 24 bytes and its
character buffer, a closure 16 bytes and 8 per capture.

Compile time of three small programs (Debug compiler, median of 7 runs):

| Mode | Time |
| --- | ---: |
| `--check-only` | 46–79 ms |
| `--execute`, including the run | 50–68 ms |
| `--mir-native-direct --opt-level=2`, linked | 386–462 ms |
| `--native --opt-level=2`, linked | 1,556–1,743 ms |

No optimization was made in this phase, and no speedup is claimed.
