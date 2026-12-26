# Compile Time of `--native`

What `--native` spends its time on, and what two changes to the generated C did.
Before: `8c1989f`. After: the commit that added this page. December 2026, Release
builds of the compiler. The script is
`tests/benchmarks/native_compile_stages.js`.

## Small Programs: Starting GCC

| Stage, program without content | Windows, GCC 12.2 | Linux (WSL), GCC 13 |
| --- | ---: | ---: |
| Reading, checking, MIR and writing C, inside the compiler | about 0.1 ms | about 3 ms |
| Starting and ending `cc1`, the compiler inside GCC | 575 ms | 4 ms |
| C to assembly, with that start | 684 ms | 48 to 103 ms |
| Assembler | 116 ms | 6 ms |
| `--native`, everything | 957 ms | 383 ms |
| The same without the Windows folders in `PATH` | | 147 ms |
| `--legacy-backend`, everything | about 240 ms | 333 ms |

The difference between the backends is almost only the start of `cc1` on this
Windows computer. That start uses about 15 ms of processor time in `cc1` itself,
while Windows Defender uses 1.1 to 1.5 seconds on several cores to look at the
file, every time. On Linux, `--native` is about 70 ms slower than the legacy
backend.

Nothing in Casprix can shorten this without giving up the C compiler. Excluding
the folder of GCC from the scanner would, but that is a decision about the
security of a computer. In WSL, GCC looks for its tools in every Windows folder of
`PATH`; a short `PATH` saves 250 ms.

## Large Programs: What the Generated C Asks of GCC

Median and range of seven runs in milliseconds; three runs for times over 5 s.
Windows, `-O2`.

| Program | Before | After | C bytes before / after |
| --- | ---: | ---: | ---: |
| Empty | 941 (916-1329) | 957 (933-1137) | 2396 / 2004 |
| 1000 objects | 1017 (1004-1127) | 971 (956-1082) | 5650 / 4967 |
| Array literal of 500 | 4052 (3926-4511) | 1058 (1048-1085) | 199162 / 121851 |
| Array literal of 2000 | 31303 (31269-31353) | 1294 (1285-1314) | 790163 / 481890 |
| 12 loops inside each other | 1108 (1090-1113) | 945 (935-953) | 18428 / 15101 |
| 20 loops | 5577 (5556-5613) | 966 (959-980) | 29044 / 23829 |
| 24 loops | 85 s, one run | 1133, one run | |
| 60 loops | not possible | 1310, one run | |

- **Literals.** Each element was a store of its own, and GCC compared every store
  with all the others. Sixteen or more constants for neighbouring elements are one
  table and one `memcpy` now.
- **Loops.** `+`, `-`, `*`, `&`, `|`, `^`, `~` and negation went through a general
  helper function. After inlining it, the range analysis of GCC 12 (`tree VRP`,
  99 % of the time) took about twice as long for each further loop. These
  operations are written as unsigned C arithmetic now, which wraps around in the
  same way. Division, remainder and shifts still use the helpers, because they
  have cases to check.

## Speed and Size of the Programs

The second change also helps GCC to optimize. Median of three runs, the programs of
`compare_backends.js`:

| Program | `-O2` before / after | `-O0` before / after | Bytes at `-O2` |
| --- | ---: | ---: | ---: |
| 30 M loop steps | 506 / 158 ms | 2355 / 817 ms | 59208 / 59163 |
| 30 M calls | 174 / 40 ms | 1063 / 199 ms | 59236 / 60215 |
| 10 M array updates | 420 / 325 ms | 1400 / 855 ms | 104678 / 107039 |
| 500 k objects | 78 / 74 ms | 103 / 85 ms | 101311 / 103627 |

Results and object counts are the same before and after. Programs with objects are
2 KB larger because the runtime gained exceptions and collector statistics.

## Rules That Did Not Change

The MIR verifier and all checks run as before, the optimization level is the same,
and nothing is kept from one compilation to the next.
