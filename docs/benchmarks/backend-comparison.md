# Backend Comparison

Four small programs on the native backends, with the compiler before (`8cb9924`)
and after (`649f3cd`) the work on the MIR backends. Windows 10 x64, MinGW GCC,
Debug build of the compiler, median of three runs after one warm-up. The
programs and the script are in `tests/benchmarks/compare_backends.js`.

Before / after:

| Program | Backend | Compile ms | Bytes | Run ms |
| --- | --- | ---: | ---: | ---: |
| 30 M loop steps | legacy | 249 / 277 | 60367 / 60367 | 647 / 658 |
| | `--native` | 1079 / 1056 | 59228 / 59208 | 568 / 559 |
| | `--native -O0` | 1040 / 1030 | 65598 / 65085 | 2916 / 2787 |
| | direct | 261 / 240 | 59701 / 59701 | 565 / 574 |
| 30 M calls | legacy | 263 / 282 | 60337 / 60337 | 182 / 183 |
| | `--native` | 1113 / 1131 | 59256 / 59236 | 193 / 194 |
| | `--native -O0` | 1129 / 1000 | 65150 / 64601 | 1226 / 1238 |
| | direct | 249 / 258 | 59540 / 59540 | 164 / 145 |
| 10 M array updates | legacy | 264 / 264 | 163835 / 163323 | 491 / 488 |
| | `--native` | 1155 / 1203 | 174084 / 173571 | 597 / 626 |
| | `--native -O0` | 1114 / 1082 | 183536 / 182511 | 1707 / 1781 |
| | direct | 272 / 302 | 174497 / 174497 | 559 / 570 |
| 500 k objects | legacy | 281 / 293 | 163770 / 163258 | 131 / 121 |
| | `--native` | 1221 / 1286 | 162686 / 162173 | 140 / 130 |
| | `--native -O0` | 1165 / 1168 | 169642 / 169641 | 171 / 167 |
| | direct | 270 / 264 | 163130 / 162618 | 141 / 149 |

- Every backend returned the same result, and no program left an object
  allocated.
- Before and after differ by 12 % at most, in both directions. With three runs
  each that is noise, not a gain or a loss.
- `--native` takes about 1.1 s to compile a program, against 0.27 s for the two
  backends that use NASM: it runs the C compiler. This is the price of making
  it the default.
- Array code is about a quarter slower than with the legacy backend, which does
  not check bounds.

Compiling one function with 2500 statements took 35 s before and about 2.2 s
after.

Later changes made the `--native` programs faster: see
[Compile time of `--native`](native-compile-time.md).
