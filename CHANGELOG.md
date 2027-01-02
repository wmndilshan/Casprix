# Changelog

All notable changes to Casprix are documented here.
Format follows [Keep a Changelog](https://keepachangelog.com/en/1.0.0/).
Versioning follows [Semantic Versioning](https://semver.org/).

---

## [Unreleased]

### Added
- `as` converts between the integer and floating-point types, with the same
  result on every backend: `docs/CASPRIX_SYNTAX_EBNF.md`, 10.1.
- Enum variants with values, generic enums, nested patterns, `match` as an
  expression, and `?` on enums like `Result<T, E>` and `Option<T>`:
  `docs/architecture/enums.md`.
- Struct literals, `Point { x: 1, y: 2 }`; generic structs; fixed arrays as
  fields of structs and classes.
- Added CMake developer, release, and CI presets.
- Added compiler version reporting, install/package metadata, and a version
  regression test.
- Added security, support, community conduct, and formatting policies.

### Changed
- Enum variants without values or with small ones, such as `None`, `Some(5)` and
  `Ok(true)`, are stored in the 64 bits of the value and allocate nothing:
  `docs/architecture/enums.md`, In Memory.
- Variants whose only value is a string, object, array or function value, such as
  `Some(node)`, are the reference to it with a mark and allocate nothing either.
  That holds for the first three of an enum.
- A borrow or slice ends with its last use instead of the end of the scope, and
  borrows of different fields or constant indexes do not exclude each other:
  `docs/architecture/memory-safety.md`, Borrows.
- Some programs that were accepted are errors now: using, assigning or moving a variable while a
  `&mut` borrow of it is still used; returning, storing, capturing or throwing a
  local variable that borrows; assigning an array of which a slice taken on only one path is
  still used; assigning to a variable that borrows a number.
- The runtime stops the program when it is asked to count references to an
  address at which no object can be.

### Fixed
- What is lent to a `&` parameter could be freed during the call if the function replaced
  the field or variable it came from, and a temporary that was lent was never freed.
- A local borrow of a number was an address instead of the number.
- `--safe-mode` took minutes for functions with thousands of borrows.
- `--mir-native-direct` refused `match` on a local borrow of an enum that can refer to
  objects.
- Using a reference that was never assigned crashed the program. It stops with a
  message now, with every backend except the legacy one:
  `docs/architecture/memory-safety.md`.
- A constructor could leave an enum field without a value, which crashed the first
  `match`. Every path has to assign it.
- Moves in loops: a move before `break` or `continue` or in the condition was
  forgotten, and `--safe-mode` refused objects made and moved in each round.
- A closure could move a variable of the function around it, and a module variable
  could stay moved after its function returned. Both are errors.
- An unused generic function that mentions a generic class was refused with
  "Undefined class". Generic names without type arguments and unknown type names in
  signatures were accepted.
- The last arm of a `match` ran for an enum object that is none of its variants.
- Reading an object through a local borrow, `let r = &object`, read the variable's
  own memory instead. Enums without values could not be passed to a `&` parameter.
- The interpreter needed quadratic time to release many objects.
- An index outside a fixed array stops the program. `--native` and
  `--mir-native-direct` read or wrote memory beside the array.
- A `match` arm that can never run, a value of another enum, a method that returns
  an object of the wrong class, an array literal with objects of unrelated classes
  and `"text" + object` were accepted. They are errors now.
- `match` on a string compared addresses instead of text.
- A variable assigned in one arm of a `match` counted as assigned in the others.
- A borrowed slice (`&view`) passed to a function arrived empty.
- `if`, `while` and `match` accept a condition such as `(a) && (b)`.
- `union` was accepted although no program could use one. It is an error now.
- Standalone AI tests now link the AVX2 kernel assembly when AVX2 is enabled.
- CI now performs clean build, test, install, and installed-binary smoke checks
  on Linux and Windows.
- Release-mode test binaries now explicitly retain C assertions, preventing
  `NDEBUG` from silently removing runtime and compiler checks in CI.
- Skia GUI: buttons no longer resize on hover/click. `widget_button` and the
  base box widget set `flex_shrink = 0.0f` so state changes mark paint dirty
  without triggering a layout resize.

### Removed
- Removed task-specific TinyStories tooling, dead archived networking code,
  obsolete AI compatibility wrappers, and placeholder standard-library modules.
- Deleted stale/aspirational documentation and root-level scratch clutter:
  four large design blueprints moved under `docs/design/` with a
  "not implemented" banner; session-debugging notes
  (`runtime/net2/cx_worker_patch.md`, `runtime/skia/BUTTON_RESIZE_FIX.md`)
  removed; `examples/` reduced to a curated set that all compile with the
  current compiler.

### Changed
- `VERSION` is now the canonical machine-readable toolchain version.
- Downloaded Android Skia sources live under the ignored `build-tools/` tree.
- Reworked repository and release documentation around the current pre-stable
  maturity level.
- `docs/CASPRIX_SYNTAX_EBNF.md` and
  `docs/CASPRIX_SYNTAX_CONFORMANCE_MATRIX.md` corrected: `async`/`await` are
  implemented, not planned.
- `README.md` rewritten to describe only current, verified behavior.

---

## [1.0.0] — 2026-03-26

### Added
- Complete Casprix language compiler (lexer → parser → sema → MIR → x86-64)
- Mid-level Intermediate Representation (MIR): typed SSA with CFG, phi nodes, dominator tree
- Optimization passes: mem2reg, DCE, constant propagation, copy propagation, inlining, loop unrolling
- x86-64 NASM code generation with AVX2 auto-vectorization
- Linear-scan register allocator (85–90% register utilization)
- Hybrid memory runtime: ARC, ownership model, memory regions (arena), cycle GC
- Async/await runtime: coroutines, futures, task scheduler, channels
- Skia GUI framework with GDI fallback (works with MinGW, no MSVC required)
- Neural network framework: layers, optimizers, autograd, JIT kernels
- LLM training infrastructure: transformer, tokenizer, checkpoint, AVX2 backward pass
- Package manager (casprix-pkg): registry, resolver, semantic versioning, cache
- Android build support: NDK, APK builder, EGL renderer
- Full rebranding: Nuwan/ND → Casprix/CPX
- Professional CMake build system with modern INTERFACE targets
- GNU Makefile alternative with parallel build support

### Changed
- Language: PascalCase → lowercase keywords; `<-` assignment → `=` / `:=`
- Extension: `.nd` → `.cpx` (`.nd` still accepted for backward compatibility)
- Binary: `nuwanc` → `casprix`
- Compiler structure: `src/core/` → `src/support/`, `semantic/` → `sema/`, `backend/` → `codegen/`
- `pipeline.c`: replaced duplicate cleanup chains with `CompileCtx`/`goto done` pattern
- CMakeLists.txt: INTERFACE library targets for compile options and include paths

### Fixed
- Stack-frame prologue missing at top-level scope in `asmgen.c`
- VTable method index counting (was counting parents only, now counts current class)
- Float parameter passing via XMM registers in function/method calls
- 16-byte call-site stack alignment (Windows x64 ABI)
- Module merged-statement array crash in `free_stmt` (skip per-stmt free)
- `frame_loop.c` inverted window poll check
