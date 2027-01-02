# Enums and Pattern Matching

What an enum value is, how `match` takes it apart, and who owns what is inside.

```casprix
enum Option<T> { Some(T), None }
enum Result<T, E> { Ok(T), Err(E) }
enum Shape { Dot, Circle(int), Rect(w: int, h: int) }

func area(s: Shape) -> int {
    return match s {
        Dot => 0,
        Circle(r) => 3 * r * r,
        Rect(w, h) => w * h
    }
}

func half(n: int) -> Result<int, string> {
    if n % 2 == 1 { return Result<int, string>.Err("odd") }
    return Result<int, string>.Ok(n / 2)
}

func quarter(n: int) -> Result<int, string> {
    let h = half(n)?
    return half(h)
}
```

| Backend | Enums without values | Enums with values, `match` with a value, `?` on enums |
| --- | --- | --- |
| `--native`, `--emit-c` | yes | yes |
| `--execute`, both dispatch forms | yes | yes |
| direct x86-64, register allocated and spill-all | yes | yes, except with floating point, which it does not have |
| legacy | yes | refused with an error |

## Rules

**Values.** A variant carries any number of values, with or without names:
numbers, `bool`, `char`, strings, string buffers, objects, arrays, function
values, pointers and other enums. Not slices, fixed arrays and borrows, which
would outlive what they point to, nor `i128`, `u128`, `f16` and `bf16`.

**Making one.** `Shape.Rect(2, 3)`, `Shape.Dot`. A generic enum needs its type
arguments: `Option<int>.Some(1)`. They are not inferred. The values are computed
from left to right. An enum value does not change after that; a variable of the
type can be given another one.

**Fields.** `new C()` is an error if `C` has a field of an enum with values, no
initial value for it and no constructor. A constructor has to assign the field on
every path; see [initialization](memory-safety.md#constructors).

**Generic enums.** Each list of arguments makes a type of its own.
`Option<int>` and `Option<f64>` do not mix. In patterns the arguments are left out:
`Some(x)` or `Option.Some(x)`.

**Recursive enums** such as `enum List { Nil, Cons(int, List) }` need no extra
step: a variant that contains its own enum is an object.

**Patterns.**

| Pattern | Takes |
| --- | --- |
| `Rect(w, h)`, `Shape.Rect(w, h)` | The variant, if the patterns inside take its values |
| `Dot`, `Shape.Dot` | The variant without values |
| `name`, inside a variant | Everything, and calls it `name` in this arm. The name of a variant of the value's own enum is that variant |
| `_` | Everything |
| `3`, `-3`, `0.5`, `"text"`, `true` | The equal value |
| `1..5`, `1..=5` | A number in the range, without and with its end |

Outside a variant, a name is compared and not bound: `match n { limit => ... }`.
There are no conditions on arms, no alternatives in one pattern and no patterns
for the fields of structs.

**Order.** The matched expression is computed once. The arms are tried from the
top, and the first that fits runs.

**Coverage.** A `match` on an enum has to cover all values, also those inside
variants: `Some(1)` and `None` do not cover `Option<int>`. An arm that can never
run is an error. Only `_` is allowed after all variants, in case one is added later.
Ranges of numbers are compared one by one with each other, not joined.

**A match with a value.** Where an expression is expected, `match` is one.
Each arm is an expression or leaves with `return`, `throw`, `break` or `continue`.
The arms have to cover every case, for numbers and strings with `_`. The first
arm decides the type. Slices, fixed arrays and function values cannot be the
value of a match. At the start of a statement, `match` is a statement.

**What does not exist.** Enum values with values inside cannot be compared with
`==`, printed or converted; use `match`. Unions are refused.

## The `?` Operator

`x?` needs an enum with exactly the variants `Ok(T)` and `Err(E)`, or `Some(T)`
and `None`, whatever its name. It is short for

```casprix
match x { Ok(v) => v, Err(e) => return Result<U, E>.Err(e) }
```

with the result type of the function. That type must have the same kind of failure,
with the same type of error: there is no conversion between errors. `?` cannot leave
a `finally` block.

The language has no built-in `Option` or `Result`; a program declares them. Without
such a declaration, a signature with `Result<T, E>` keeps its older meaning: the
function returns a `T`, and an `E` is an exception. A generic `Result` declared
anywhere in the program or its modules replaces that meaning everywhere.

## In Memory

An enum without values is an integer.

A value of an enum with values is one machine word. Each variant has one of three forms,
fixed by its declaration and never by the numbers in it, so every function, field and
array agrees on it.

**In the word.** A variant without values, or with few small ones, needs no object:

| Bits | Content |
| --- | --- |
| 0 | 1 |
| 1 to 7 | Position of the variant in the declaration |
| 8 and up | The values, the first one lowest: `bool` 1 bit; `i8`, `u8`, `char` 8; `i16`, `u16` 16; `int`, `i32`, `u32` and enums without values 32; an enum that is always in the word, as many bits as its largest variant |

**A reference with a mark.** A variant whose only value is a string, string buffer, object,
struct, array or function value is that reference. Its address leaves the lowest bits free, and the
variant goes there. An enum has room for three such variants, the first three declared:

| Bits | Content |
| --- | --- |
| 0 | 0 |
| 1 and 2 | 1, 2 or 3: the first, second or third variant of this form |
| 3 and up | The address, or 0 if the reference inside is empty |

**As an object.** Every other variant is an object, and the word is its address:

| Offset | Content |
| --- | --- |
| 0 | The class pointer every object has |
| 8 | The tag: eight times the position of the variant, 64 bits |
| 16, 24, ... | The values of this variant, 8 bytes each |

The word 0 is none of them; it is the empty reference.

| Type | In the word | Reference with a mark | Object |
| --- | --- | --- | --- |
| `Option<int>` | `None` = `0x3`, `Some(5)` = `0x501`, `Some(-1)` = `0xffffffff01` | | never |
| `Option<Node>`, `Option<string>` | `None` = `0x3` | `Some` = address + 2 | never |
| `Result<Node, int>` | `Err` | `Ok` = address + 2 | never |
| `Result<Node, string>` | | `Ok` = address + 2, `Err` = address + 4 | never |
| `Option<Option<int>>` | all values, 40 bits inside 48 | | never |
| `Option<Option<Node>>` | `None` | | `Some` |
| `Option<i64>`, `Option<f64>` | `None` | | `Some` |
| `enum Tree { Leaf(int), Add(Tree, Tree) }` | `Leaf` | | `Add` |
| `Rect(w: int, h: int)` | | | 8 + 64 bits do not fit |

An enum is always in the word if all its variants are. Its values are then numbers for
the rest of the compiler: nothing counts, releases or scans them. Otherwise a variable
can hold any form. Whatever reads such a place, a field or an array element in the runtime, calls
`arc_object` in [arc.h](../../runtime/memory/arc.h) first. It gives the address
without the mark, or nothing for a number.

**What it needs from addresses.** Objects at addresses that divide by 8. The
allocator of objects gives at least the alignment of `max_align_t`, 16 on every supported
platform, and raises a smaller one that is asked for. High bits of an
address are not used. Bit 3 is not used either, although it is free: an address 8 bytes inside an
object must not look like a marked one.

**What allocates.** A variant in the word or with a marked reference never allocates,
wherever the value goes: into a variable, a field, an array, a closure, a call or a result, with
and without optimization. The object inside was made before and stays the same one. Each
value of a variant that is an object is one allocation. These are:

- variants with an `i64`, `u64`, `f32`, `f64` or `rawptr`. An `i64` is never in the word, not
  even a small one: the form does not depend on the number;
- variants with a reference and another value, such as `Cons(int, List)`;
- the fourth variant with a single reference, and those after it;
- variants whose values need more than 56 bits, and all variants without a marked
  reference in an enum of more than 128;
- variants that contain an enum which can refer to objects itself, such as `Some` of
  `Option<Option<string>>` and every recursive enum. The marks of the inner value leave no
  room for others.

`?` allocates only if it returns an `Err` or `Some` that is an object, because it makes
a new value of the function's own result type.

**Checks.**

- The compiler writes the position when it makes the value, and nothing can assign it.
  Reading a value is only possible in an arm, after the variant was compared. This
  includes the last arm of a `match` that covers everything: a value that is none of
  the variants stops the program.
- The forms have different codes: odd, 2 to 6, and multiples of 8. A spoiled tag in an object
  therefore cannot select a variant of another form, which would take the object for a
  number or a payload. A tag that is no multiple of 8 stops the program.
- The functions that count references take the address of an object. They
  stop the program for an address that does not divide by 8, and do not skip it: only
  `arc_object` knows about marks.
- None of this finds every broken word. Memory that C code or `unsafe` overwrote with
  something that looks like a valid value is used as one.
- An object is as large as its own variant needs. Its class lists the references among
  its own values, so releasing it or looking for cycles never touches values of another
  variant; there is no place where they could be.
- Sizes and offsets are those of class fields, with the same limits
  ([sema_classes.c](../../src/compiler/sema/sema_classes.c)). The MIR verifier
  refuses an object whose references lie outside it, and the direct backend
  checks it again.
- Matching has no MIR instruction of its own. It is shifts, checked loads, comparisons,
  branches and a trap, which every pass and backend knows. A number becomes a
  reference, or back, with `bitcast`; the direct backend refuses every other use of it.

**Calls.** A value is passed and returned like an integer or a pointer of 64 bits, on
Windows and System V alike, in a register or on the stack. C code has to treat it as
opaque: none of the forms is an address C could use. In a debugger, an odd number in place of an
address is a variant in the word, and one that ends in 2, 4 or 6 is a marked reference.

The code is in [mir_lower_enums.c](../../src/compiler/ir/mir_lower_enums.c).

## Ownership

A variant in the word has nothing to own; a copy of it is as good as the first. A marked
reference owns a share of the object inside, and a copy of the value is another share of
that object: two values can be different variants with the same object. Variants that are
objects behave like those of a class ([memory management](memory-management.md)). The rules for
programs are the same for all of them, so `move` also ends the life of a variable with a number.

- A variant takes a share of each object put into it, or the object itself with
  `move`. If computing a later value throws or returns, the earlier ones are released.
- A name in a pattern owns a share of its value until the end of the arm. It stays
  valid if the arm gives the matched variable another value, and it cannot be
  assigned.
- `match move e` ends the life of `e`. In `match e` it stays usable.
- `return`, `break`, `continue`, `throw` and `?` in an arm release the names of the
  arm, the matched value if nobody else owns it, and the unfinished parts of the
  expression around the `match`.
- Cycles through enum values are collected like other cycles. A marked reference is an edge
  to the object inside, not a member of the cycle.
- After a `match`, a variable counts as assigned if every arm that gets there has
  assigned it, and as moved if one of them may have moved it.
