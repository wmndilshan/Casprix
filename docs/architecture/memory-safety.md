# Initialization, References and Moves

What the compiler proves about values before a program runs, what the running
program checks, and what neither does. Releasing memory is described in
[memory management](memory-management.md), enums in [enums](enums.md).

| Mistake | Found |
| --- | --- |
| Reading a local variable that may have no value | When compiling |
| A constructor that may leave an enum field without a value | When compiling |
| Using a variable that may have been moved, also in the next round of a loop | When compiling |
| Changing or moving what is borrowed | When compiling |
| Using an empty reference | When running; the program stops |
| Index outside an array | When running; the program stops |
| An enum value that is none of its variants | When running; the program stops |
| A wrong pointer given to or coming from C | Not at all |

A program that stops prints one line on standard error, such as
`Casprix runtime failure: use of an empty reference (null)`, and does not
continue. It is not an exception and cannot be caught. The interpreter prints
`[CVM] use of an empty reference (null) in <function>` and returns 70.

## Values Before the First Use

A local variable has to be assigned on every path that reaches a read. A loop may
run zero times, so what only its body assigns does not count afterwards. This also
holds for `while true`, although that body always runs. An arm of a `match`, a
`catch` and a `finally` are paths like the branches of an `if`.

A field that is not assigned starts with the empty value of its type:

| Type | Empty value |
| --- | --- |
| Numbers, `bool`, enums without values | 0, `false`, the first variant |
| `string`, `strbuf` | Empty text, usable at once |
| Objects, `Array<T>`, function values | No object; using it stops the program |
| Enums with values | There is none |

## Constructors

An enum with values has no empty value, and the compiler does not invent one. In
every class with such a field, one of these must give it a value:

- an initializer, `s: S = S.B`;
- the constructor, on every path on which it ends or returns. A path that throws
  does not count, because then there is no object;
- for a field of a base class, the constructor of that class: `super.P(n)`.

Until all of them have a value, the constructor cannot read such a field, call a
method of the object, pass `this` on, store it or use it in a closure. The errors
are `Field 's' of 'C' may have no value ...` and
`Use of possibly uninitialized field 's'`.

A static field of such a type needs an initializer.

If a constructor throws, the fields it has assigned are released and the others are
skipped.

One way around the check remains. A base class cannot know the fields of its
subclasses. If its constructor calls a method that a subclass overrides, and that
method matches a field the subclass has not assigned yet, the program stops with the
message for an empty reference.

## Empty References

There is no `null` in the language. A reference is empty if it was read from a field
or a static field that nobody assigned. It can be stored, compared and passed on.
Reading or writing one of its fields, calling a method, indexing, slicing, looping
over it, matching it, calling it as a function and throwing it are checked.

The check is part of computing the address of the field (`gep.field.checked` in
MIR). No pass may move or drop it, even if the result is not used.
[mir_null_checks.c](../../src/compiler/ir/mir_null_checks.c) removes it from `-O1`
on where the object was made in the same function or an earlier check on every path
has passed. `this` is never checked inside a method, because the caller did it.

## Moves

`move x` and `drop(x)` end the life of `x` until it is assigned again. A variable
counts as moved if any path to this point has moved it.

```casprix
mut p: P = new P(0)
for i in 0..5 {
    eat(move p)
    p = new P(i)      // without this line: Use of moved value 'p'
}
```

- **Loops.** What one round leaves moved is moved at the start of the next one, and
  in the condition. `continue` leads to the next round and `break` behind the loop,
  each with what was moved up to there. A variable declared in the body, or the
  variable of `for x in a`, is new in each round. The checker goes through a loop twice: the
  first time to find what reaches the next round, the second to report errors. That is
  enough, because whether a variable is moved never depends on another variable.
- **`try`.** A `catch` counts everything as moved that the `try` block moves
  anywhere. A `finally` also sees the moves before a `break` or `continue`.
- **Closures** cannot move a variable of the function around them. They can be
  called twice.
- **Module variables** may be moved, but must have a new value when the function
  returns. The checker does not look at what other functions do in between, nor at a
  function left by `throw`: what was moved is then empty, and using it stops the
  program.

`--safe-mode` checks moves and borrows once more on the MIR.

## Borrows

- `&T` and `&mut T` exist only as parameters and arguments. A borrowed object cannot
  be returned, moved or stored in an object, array or enum. In one call, `&mut p`
  excludes every other use of `p`.
- While a slice variable borrows from an array variable, the array variable cannot be
  assigned, moved or dropped. Slices cannot be returned or stored in objects.
- A slice keeps its array alive. If a slice variable is given another slice inside an
  `if`, the checker follows only the new array, and lets the program assign the old
  one. The slice then still shows the old elements. They are not freed.
- A name in a pattern owns a share of its value, so it stays valid whatever happens to
  the matched variable.

Borrows last until the end of the scope, not until the last use. This is not the
borrow checker of Rust: two variables may refer to the same object and both can
change it. What is guaranteed is that neither sees freed memory.

## Enum Values

The compiler writes the variant into the value, and no statement can change it. A `match`
still compares it in the last arm, so that broken memory stops the program with
`invalid enum value` instead of being read as the wrong variant. Enums without
values are numbers; they come only from variants, or from a C function declared to return
one. An invalid number from C runs the last arm of a `match` that covers everything.

## The Border to C

`extern func`, `rawptr`, `*T` and `unsafe` are outside of all this. The compiler
compares the declarations of well-known C functions with the real ones and can check
nothing else. Strings and objects are lent to C for the duration of the call. C must
not keep or free them, and what it writes is not checked.

## Not Covered

- The legacy backend (`--legacy-backend`) has the checks made when compiling, but none
  for empty references or array indexes. Such programs crash.
- The runtime is for one thread.
