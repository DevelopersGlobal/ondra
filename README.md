# Ondra — one language, three profiles

Ondra is an attempt at one language that suits everything, behaving
accordingly: easy like a scripting language, maintainable like an app
language, fast like a systems language. Same syntax and meaning
everywhere; strictness is a dial you turn per function.

The name **Ondra** comes from “one”: one language for every layer.

- **script** — locals inferred, no ceremony. Prototype quickly.
- **app** — types and capabilities (`@cap(io)`) required and checked.
- **system** — types, capabilities, and `@no_alloc` enforced, compiled
  to native code with no interpreter and no garbage collector.

The aim is to have the scripting, app and systems layers in the same
language, without a rewrite when a prototype grows up.

## It has its own compiler now

v0.1 was a Python interpreter, only to test the language shape.
v0.2 is a real compiler:

```
source.ondra -> lexer -> parser -> checker -> LLVM IR -> clang -O2
             -> native executable
```

`compiler/ondrac.c` is one C file, no dependencies beyond libc.
Python is not needed to build the compiler or run Ondra programs.
The old interpreter lives in `reference/` only as a bootstrap oracle
for features the native subset does not cover yet (lists, records,
pipelines). Long term, the frontend should be rewritten in Ondra
itself — self-hosting, like Rust and Go.

Ondra uses LLVM as its backend (through clang) instead of
writing a code generator for every CPU from scratch.

## Run it on your Mac

Unzip this folder anywhere, open Terminal inside it, then:

```bash
make            # builds ./ondrac (needs clang; see below)
make examples   # builds and runs hello, fib, sum_to
make test       # compiler tests
```

Or step by step:

```bash
./ondrac build examples/fib.ondra -o fib
./fib
./ondrac check examples/fib.ondra
./ondrac emit-llvm examples/fib.ondra
```

If `make` or `clang` is missing, install Apple's command line tools
once:

```bash
xcode-select --install
```

The result (`./fib`) is a normal native Mac executable. It does not
need Python, Ondra, or anything else installed to run.

## The idea in one file

```ondra
@profile(app)
fn fib(n: int) -> int {
  if n < 2 {
    return n
  }
  return fib(n - 1) + fib(n - 2)
}

@profile(app)
@cap(io)
fn main() -> none {
  print("fib(20) = " + fib(20))
}
```

Remove `@cap(io)` and `./ondrac check` refuses it: a function must
declare the effects it uses. This is useful for privacy, security, testing, and
AI-generated code.

## What works today (native subset)

- `int`, `str`, `bool`, `none`; typed function boundaries, inferred locals
- Functions, recursion, `let`, assignment (`=`, `+=`, ...), `if/else`, `while`
- `print`, string concatenation (`"n=" + n`), comparisons, logic
- Profile checks: app/system require types; capabilities are checked
  and must be declared by callers too
- `@no_alloc` checks: allocating operations are rejected in system code
- Errors with `line:col` locations
- `build` (native executable), `check`, `emit-llvm`, `--version`

## What does not exist yet (honest list)

- Lists, records, pipelines, lambdas, `for` — still only in the
  `reference/` interpreter. These need a runtime library and a memory
  model (ownership/arenas, no GC), which is the next big step.
- No WebAssembly target yet (it is step 2 in DESIGN.md).
- No standard library beyond `print`, no package manager, formatter,
  editor support, async/tasks, FFI, UI library, or verification
  (property tests / model checking) yet.
- String concatenation leaks memory for now; `@no_alloc` code avoids it.
- `&&`/`||` evaluate both sides (no short-circuit yet).
- One file per program; no modules yet.

Ondra v0.2 is a tiny
compiler proving the shape: profiles + effects + native code.
See `DESIGN.md` for the roadmap, in order.

## Layout

```
compiler/ondrac.c   the compiler (lexer, parser, checker, LLVM codegen, CLI)
examples/           hello (script), fib (app), sum_to (system)
tests/run_tests.sh  native build + checker rejection tests
reference/          v0.1 Python interpreter, bootstrap oracle only
DESIGN.md           design notes, roadmap
Makefile            make / make test / make examples / make clean
```
