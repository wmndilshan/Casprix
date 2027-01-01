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
step, because a value is a reference.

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

An enum with values is a class with a hidden number, the tag, and each variant is a
hidden subclass with the values as its fields:

| Offset | Content |
| --- | --- |
| 0 | The class pointer every object has |
| 8 | The tag: position of the variant in the declaration, 64 bits |
| 16, 24, ... | The values of this variant, 8 bytes each |

The object is as large as its own variant needs. Its class lists the references
among its own values, so releasing an object or looking for cycles never touches
values of another variant; there is no place where they could be.

- The compiler sets the tag when it makes the object, and nothing can assign it.
  Reading a value is only possible in an arm, after the tag was compared. This
  includes the last arm of a `match` that covers everything: an object that is none
  of the variants stops the program.
- Sizes and offsets are those of class fields, with the same limits
  ([sema_classes.c](../../src/compiler/sema/sema_classes.c)). The MIR verifier
  refuses an object whose references lie outside it, and the direct backend
  checks it again.
- Matching has no MIR instruction of its own. It is checked loads, comparisons,
  branches and a trap, which every pass and backend knows.

Each value of an enum with values is one allocation, also `None`.

## Ownership

Values behave like objects of a class
([memory management](memory-management.md)).

- A variant takes a share of each object put into it, or the object itself with
  `move`. If computing a later value throws or returns, the earlier ones are released.
- A name in a pattern owns a share of its value until the end of the arm. It stays
  valid if the arm gives the matched variable another value, and it cannot be
  assigned.
- `match move e` ends the life of `e`. In `match e` it stays usable.
- `return`, `break`, `continue`, `throw` and `?` in an arm release the names of the
  arm, the matched value if nobody else owns it, and the unfinished parts of the
  expression around the `match`.
- Cycles through enum values are collected like other cycles.
- After a `match`, a variable counts as assigned if every arm that gets there has
  assigned it, and as moved if one of them may have moved it.
