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

## References With a Mark

What storing `Some(object)` and the like as the reference itself changed on top of that.
Measured on 2027-01-02 in the same way (`915695f` and the change on top of it). "Payload"
is the number of objects the program makes with `new`, which have to stay.

| Program | Payload | Objects made | Counting operations | `--native` ms | `--mir-native-direct` ms |
| --- | --- | --- | --- | --- | --- |
| `Option<object>` | 6,000,000 | 12,000,000 → 6,000,000 | 24,000,000 → 18,000,000 | 1668 → 952 | 1791 → 1046 |
| `Result<object, int>` | 4,500,000 | 9,000,000 → 4,500,000 | 18,000,000 → 13,500,000 | 1345 → 833 | 1477 → 914 |
| `Result<int, object>` | 4,500,000 | 9,000,000 → 4,500,000 | 18,000,000 → 13,500,000 | 1252 → 758 | 1356 → 841 |
| `Result<object, object>` | 6,000,000 | 12,000,000 → 6,000,000 | 24,000,000 → 18,000,000 | 1594 → 932 | 1700 → 1060 |
| `?` that passes on an object | 5,000,000 | 20,000,000 → 5,000,000 | 60,000,000 → 35,000,000 | 2802 → 1039 | 3009 → 1192 |
| `Option<Option<object>>` | 3,333,333 | 9,999,999 → 6,666,666 | 16,666,665 → 13,333,332 | 1309 → 946 | 1462 → 1078 |
| Tree of an enum that contains itself | 0 | 873,720, same | 4,368,440, same | 385 → 388 | 425 → 424 |
| Tree of objects with `Option` fields | 3,932,130 | 7,864,260 → 3,932,130 | 31,456,980 → 19,660,590 | 7383 → 2150 | 7513 → 2247 |
| Array whose elements are replaced | 1,500,001 | 6,000,001 → 1,500,001 | 25,500,001 → 21,000,001 | 1717 → 779 | 1830 → 889 |
| Values kept in fields | 6,000,000 | 12,000,000 → 6,000,000 | 24,000,000 → 18,000,000 | 1492 → 839 | 1595 → 953 |
| Cycles of two objects | 1,200,000 | 2,400,000 → 1,200,000 | 2,400,000, same | 709 → 420 | 727 → 446 |
| `Option<int>` only | 0 | 0 | 0 | 530 → 529 | 717 → 715 |
| Objects, no enums | 12,000,000 | 12,000,000, same | 12,000,000, same | 1368 → 1362 | 1455 → 1442 |

Payload includes the arrays. Nothing was left unreclaimed in any run. The tree of objects needed
262,142 objects at once (7,339,976 bytes) and needs 131,071 (4,194,272 bytes).

- What still costs an object is in [What allocates](../architecture/enums.md#in-memory): the outer
  `Some` of `Option<Option<object>>` and recursive enums, for example. They are as fast as before.
- Three graphs of 200,000 objects, each object with two references through enums, take 4843 ms
  instead of 8711 with `--native`, and 5658 instead of 10237 in the interpreter: there is a quarter
  of the objects for the collector to visit.
- On Linux (WSL 2, GCC) the programs that changed save 22 to 58 %, the tree of objects 86 %. The
  others differ by 0 to 3 %, except for "Objects, no enums" with `--native`, 1009 and 848 ms. The
  generated C is the same there, so that difference is noise.
- Interpreter and compile times are within 5 %, also for a source of nothing but 200 enums.
