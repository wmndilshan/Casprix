# Exceptions

What `throw`, `try`, `catch` and `finally` do, and how the compiler implements
them.

| Backend | Support |
| --- | --- |
| `--native`, `--emit-c` | yes |
| `--execute`, both dispatch forms | yes |
| direct x86-64, register allocated and spill-all | yes, within its general limits: no floating point, frames up to 65,520 bytes |
| legacy | refused with an error |

```casprix
class ParseError {
    mut line: int
    func ParseError(line: int) { this.line = line }
}

func parse(text: string) -> int {
    if text == "" { throw new ParseError(1) }
    return 7
}

func main() -> int {
    try {
        return parse("")
    } catch (e: ParseError) {
        print(e.line)
    } finally {
        print("done")
    }
    return 0
}
```

## Rules

**Throwing.** Only an object of a class can be thrown. Numbers, strings, enum
values and borrowed parameters are errors at compile time. `throw e` with a
caught exception throws the same object again and keeps its exact class.

**Catching.**

- `catch (e: C)` takes objects of `C` and of its subclasses. `e` is an ordinary
  owned local variable that cannot be reassigned.
- `catch ()` takes everything. `catch (e)` without a type is an error.
- Clauses are tried in order, and the first match runs. A clause that can never
  run, because an earlier one takes the same objects, is an error.
- If no clause matches, the exception goes on outwards.

**`?`.** On an enum like `Result` or `Option`, `?` is an early `return`, not an
exception: see [Enums](enums.md). `finally` blocks run for it.

**finally.** The block runs however the statement is left: at its normal end,
by an exception, or by `return`, `break` or `continue`. The value of a `return`
is computed before the block runs. An exception that the block itself throws
replaces the exception or the result that was on its way. `return`, `break` and
`continue` cannot leave the block; that is an error.

**Ownership.** An exception releases what a normal exit would release, exactly
once: local variables of all scopes that are left, owned parameters, arguments
and other unnamed values of the expression being evaluated, and the arrays that
loops iterate over. Borrowed values are not released, and neither is a variable
that was moved or dropped before. The exception owns its object, and the clause
that catches it takes it over.

**Constructors.** If a constructor throws, `new` yields nothing. The object and
the fields it has set so far are released.

**Definite assignment and moves.** Any statement of a `try` block may be the one
that throws. A clause can use only variables that were assigned before the
`try`, and it must not use a variable that the block may have moved, even if the
block assigns it again later. The same holds inside `finally`.

**Unhandled exceptions.** If nothing catches the exception, the program releases
everything, prints `Unhandled exception: ClassName` on the error stream and ends
with exit code 1. This holds for `main`, for module statements and for the
initial values of static fields.

**C functions.** They cannot throw, and an exception never crosses a C frame:
Casprix has no way to pass a function to C.

**Not exceptions.** An index out of range, division by zero and similar errors
stop the program. They cannot be caught.

## Implementation

An exception in flight is kept in two hidden module variables, the object and
the number of its class. A function that throws and has no handler releases what
it owns and returns; its caller tests the number right after the call and does
the same or enters a handler. The lowering to MIR writes all of this as ordinary
branches ([mir_lower_exceptions.c](../../src/compiler/ir/mir_lower_exceptions.c));
no MIR instruction and no backend knows about exceptions.

Considered and not used:

| Alternative | Why not |
| --- | --- |
| `setjmp` and `longjmp` | Skips the frames in between, and with them every release. The legacy backend worked this way: it also reserved 8 bytes for a buffer of more than 200, ran every clause in sequence, and left a dangling handler after `return` |
| Unwind tables of the platform | Different on Windows and Linux, unavailable to the interpreter, and hidden from the verifier and the optimizer |
| A status in every result | Changes the signature of all functions, also in programs that never throw |

Details:

- **Class test.** Classes are numbered so that a class and its subclasses form a
  range. If the exact class of a thrown object is unknown, a hidden method in
  slot 0 of the method table returns the number.
- **Shared cleanup.** Each owned variable has one block that releases it while
  unwinding and continues with the variable declared before it. The code grows
  with the number of calls plus the number of variables, not with their product.
- **finally once.** The block is generated once. A slot records how the
  statement was left, and the code after the block continues from there.
- **Cost.** A program without `throw` gets the same code as before. In other
  programs, a call that may throw is followed by one load and one branch. Which
  functions can throw is computed over the whole program, and the tests after
  all other calls are removed. A call through a function value or a method table
  counts as throwing if anything in the program can throw.

## Tests

`compiler_exceptions` runs every rule above on all MIR backends at `-O0` and
`-O2` and checks exit code, output and that nothing is left allocated.
`compiler_managed_program_fuzz` generates programs that throw at random points.
