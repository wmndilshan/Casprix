# Backend Capabilities

What each backend compiles, and how that is known. Every cell of the first
table is produced by a program that runs in the test suite
(`compiler_backend_capabilities`), so a change in either direction fails a test.

## The Backends

| Column | Option | Path |
| --- | --- | --- |
| `--native` | `--native`, `--aot` | MIR, generated C, host C compiler |
| direct | `--mir-native-direct` | MIR, register allocation, NASM |
| direct, no registers | the same with `CASPRIX_DIRECT_SPILL_ALL=1` | for testing the allocator |
| `--execute` | `--execute` | MIR, bytecode interpreter with computed goto |
| `--execute`, switch | `--execute` | the interpreter for compilers without computed goto |
| legacy | `--legacy-backend` | syntax tree, NASM; no MIR |

`--emit-c` writes the C code that `--native` compiles. `--vm` writes bytecode.
`--jit` refuses every program.

## Language Features

*yes*: the right result, and on the MIR backends nothing left allocated.
*refused*: a reported compile error, or a trap for C functions in the
interpreter. **Bold**: a defect of the legacy backend that gives no useful error.

| Feature | `--native` | direct | direct, no registers | `--execute` | `--execute`, switch | legacy |
| --- | --- | --- | --- | --- | --- | --- |
| Integers of every width | yes | yes | yes | yes | yes | yes |
| Floating point | yes | refused | refused | yes | yes | yes |
| Integer conversions with as | yes | yes | yes | yes | yes | yes |
| Floating-point conversions with as | yes | refused | refused | yes | yes | refused |
| Loops, break, continue | yes | yes | yes | yes | yes | yes |
| Recursion | yes | yes | yes | yes | yes | yes |
| Match with returning arms | yes | yes | yes | yes | yes | yes |
| Enums | yes | yes | yes | yes | yes | yes |
| Enums with values | yes | yes | yes | yes | yes | refused |
| Generic enums and ? | yes | yes | yes | yes | yes | refused |
| Match with a value | yes | yes | yes | yes | yes | refused |
| Structs | yes | yes | yes | yes | yes | yes |
| Struct literals | yes | yes | yes | yes | yes | refused |
| Unions | refused | refused | refused | refused | refused | refused |
| Methods in impl blocks | yes | yes | yes | yes | yes | yes |
| Field initializers | yes | yes | yes | yes | yes | yes |
| Classes | yes | yes | yes | yes | yes | yes |
| Reference cycles | yes | yes | yes | yes | yes | yes |
| Virtual dispatch and super | yes | yes | yes | yes | yes | yes |
| Static class fields | yes | yes | yes | yes | yes | yes |
| Module variables | yes | yes | yes | yes | yes | yes |
| Generic functions and classes | yes | yes | yes | yes | yes | yes |
| Arrays of scalars | yes | yes | yes | yes | yes | yes |
| Arrays of objects | yes | yes | yes | yes | yes | yes |
| Fixed arrays | yes | yes | yes | yes | yes | refused |
| Fixed arrays in objects | yes | yes | yes | yes | yes | refused |
| Borrowed slices | yes | yes | yes | yes | yes | yes |
| Array bounds checks | yes | yes | yes | yes | yes | **not checked** |
| Fixed array bounds checks | yes | yes | yes | yes | yes | refused |
| Empty reference checks | yes | yes | yes | yes | yes | **not checked** |
| Division by zero stops | yes | yes | yes | yes | yes | yes |
| Strings | yes | yes | yes | yes | yes | yes |
| String buffers | yes | yes | yes | yes | yes | refused |
| print | yes | yes | yes | yes | yes | yes |
| Function values | yes | yes | yes | yes | yes | yes |
| Closures that outlive their function | yes | yes | yes | yes | yes | refused |
| Capture of a variable changed later | refused | refused | refused | refused | refused | **wrong result** |
| C functions | yes | yes | yes | refused | refused | yes |
| try and throw | yes | yes | yes | yes | yes | refused |
| async and await | refused | refused | refused | refused | refused | refused |

The table is the same on Windows and Linux.

To make the table again, from the repository root:

```bash
node tests/compat/capabilities.js --compiler build/dev/casprix --markdown \
    --switch-compiler build/switch/casprix   # built with -DCMAKE_C_FLAGS=-DCVM_FORCE_SWITCH=1
```

## Size Limits

| Limit | Where |
| --- | --- |
| Frames up to 65,520 bytes | direct x86-64 |
| 32 loops inside each other | legacy |
| 512 active calls | `--execute` |

These are reported errors. `compiler_large_programs` compiles
functions with thousands of statements, deep nesting and many parameters.

## Classification

| Backend | Class | Reason |
| --- | --- | --- |
| `--native` | VERIFIED | Every program of the repository that is valid runs with the expected result |
| `--execute`, both forms | VERIFIED_WITH_LIMITATIONS | Cannot call C functions |
| direct, both forms | VERIFIED_WITH_LIMITATIONS | No floating point; frames up to 65,520 bytes |
| `--emit-c` | VERIFIED through `--native` | The same generated code |
| legacy | FAILING for bounds and empty reference checks | Kept working for what it does, not extended; leaks some temporaries |
| GUI programs | VERIFIED by hand | Windows only. The demo in `examples/gui` was opened, typed into and clicked through with `--native` in December 2026, and looks the same with the legacy backend. The tests only link GUI programs and check the layout without a window. A page taller than the window squeezes the header. Elsewhere the driver reports that there is no GUI runtime |
| `--jit` | EXPLICITLY_UNSUPPORTED | Reports that it cannot lower the program |
| `async`, `await` | EXPLICITLY_UNSUPPORTED | Checked by the front end; no backend implements them |
| `try`, `throw` | VERIFIED on MIR, EXPLICITLY_UNSUPPORTED on legacy | [Exceptions](exceptions.md). The legacy code for them overwrote its own stack frame and was removed |

## Whole Programs

`tests/compat/audit.js` compiles and runs every `.cpx` file of the repository
with four backends and compares the outcome with `tests/compat/manifest.json`.
The manifest was written from the sources, not from the output of a backend. It
also lists the files that are not programs, that must be rejected, or that were
written for an older language. The test is `compiler_program_compatibility`.

## Choosing a Backend

- Without an option, the build setting `CASPRIX_DEFAULT_BACKEND` decides:
  `mir` (the default), which means `--native`, or `legacy`.
- An option always wins over the setting. Two different backend options are a
  usage error (exit 64), and so is `--execute` with a native backend.
- A backend that cannot compile a program reports an error (exit 65). No other
  backend is tried.
- `--check-only` without a backend option checks the language only, and does not
  depend on the default. With one, it also asks that backend's lowering.

`compiler_backend_selection` tests these rules.

### If a Program Relied on the Old Default

Until December 2026 the default was the legacy backend.

- `--legacy-backend` selects it as before. `-DCASPRIX_DEFAULT_BACKEND=legacy`
  builds a compiler with the old default. An existing build directory keeps the
  value in its cache.
- Compiling a small program on Windows takes about 1 s instead of 0.25 s; see
  [Compile time of `--native`](../benchmarks/native-compile-time.md).
- An index outside an array stops the program. The legacy backend did not check.
- A closure that captures a variable which changes later is refused. The legacy
  backend gave a wrong result.
- `try` and `throw`, static arrays and other features work without an option.
