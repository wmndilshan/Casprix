# Small Enum Values Without Objects

What storing small variants in the value itself ([enums](../architecture/enums.md#in-memory))
changed. Before, every value of an enum with values was an object of 24 bytes or more.

Measured on 2027-01-01 on Windows 10 x64 with Release builds of both compilers
(`219c235` and the change on top of it), programs at `--opt-level=2`, the two compilers
taking turns, median of five runs after one that does not count. Times are whole
processes. Counts come from the runtime and are exact.

| Program | Objects made | Counting operations | `--native` ms | `--mir-native-direct` ms |
| --- | --- | --- | --- | --- |
| `Option<int>`, made and matched | 20,000,000 → 0 | 20,000,000 → 0 | 2547 → 517 | 2810 → 701 |
| The same, mostly `None` | 20,000,000 → 0 | 20,000,000 → 0 | 2463 → 387 | 2700 → 626 |
| `?` that succeeds, `Result<int, string>` | 15,000,000 → 0 | 15,000,000 → 0 | 1770 → 187 | 1913 → 359 |
| `?` that fails, `Err(string)` | 14,999,999, same | 35,000,000, same | 1908 → 1949 | 2029 → 2120 |
| `Option<Option<int>>` | 16,666,666 → 0 | 16,666,666 → 0 | 2192 → 216 | 2442 → 455 |
| `Option` of an object | 9,000,000 → 6,000,000 | 15,000,000 → 12,000,000 | 1133 → 844 | 1207 → 935 |
| Expression tree, numbers as leaves | 1,529,080 → 873,720 | 7,645,240 → 4,368,440 | 578 → 370 | 605 → 399 |
| Values in fields, arrays and variables | 20,000,000 → 5,000,000 | 20,000,000 → 5,000,000 | 2218 → 598 | 2320 → 695 |
| Cycles through enum fields | 3,600,000 → 2,400,000 | 3,600,000 → 2,400,000 | 803 → 692 | 828 → 704 |
| Array whose elements are replaced | 15,000,000 → 1,500,000 | 42,000,000 → 4,500,000 | 2315 → 375 | 2501 → 615 |
| `Option<i64>`, half of them `None` | 20,000,000 → 10,000,000 | 20,000,000 → 10,000,000 | 2564 → 1594 | 2793 → 1848 |
| `Ok(object)` | 8,000,001, same | 56,000,001, same | 1439 → 1467 | 1525 → 1572 |

Counting operations are retains plus releases. Nothing was left unreclaimed in any run.
The tree needed 38,227 objects at once (1,048,512 bytes) and needs 21,843 (655,296 bytes).

- A variant that is an object costs what it did, and the check for a number on top:
  0 to 4 % in programs that do little else. Programs without enums differ by -1 to 4 %.
- In the interpreter, 1,000,000 `Option<int>` take 373 ms instead of 746, and
  500,000 pairs of `?` 566 ms instead of 834.
- Compile times are within 3 % for classes, loops and generics, and 6 % longer for a
  source of nothing but 200 enums and functions that match them.
