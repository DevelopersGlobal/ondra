# Ondra — one language, three profiles

Ondra is an attempt at one language that suits everything, behaving
accordingly: easy like a scripting language, maintainable like an app
language, fast like a systems language. Same syntax and meaning
everywhere; strictness is a dial you turn per function.

The name **Ondra** comes from “one”: one language for every layer.

- **script** — locals inferred, no ceremony. Prototype quickly.
- **app** — types and capabilities (`@cap(io)`) required and checked.
- **system** — types, capabilities, and `@no_alloc` enforced, compiled
  to native code with no interpreter and no garbage collector (strings
  and lists are reference counted and freed right away).

**New here? Start with [GUIDE.md](GUIDE.md)**: install, first program, and
the whole language in 10 minutes.

The aim is to have the scripting, app and systems layers in the same
language, without a rewrite when a prototype grows up.

## It has its own compiler now

v0.1 was a Python interpreter, only to test the language shape.
v0.2 replaced it with a real compiler, and v0.3 makes its checks
trustworthy:

```
source.ondra -> lexer -> parser -> checker -> LLVM IR -> clang -O2
             -> native executable
```

`compiler/ondrac.c` is one C file, no dependencies beyond libc.
Python is not needed to build the compiler or run Ondra programs.
The old interpreter lives in `reference/` only as a bootstrap oracle
for features the native subset does not cover yet (records, pipelines). Long term, the frontend should be rewritten in Ondra
itself — self-hosting, like Rust and Go.

Ondra uses LLVM as its backend (through clang) instead of
writing a code generator for every CPU from scratch.

## Run it on your Mac

Unzip this folder anywhere, open Terminal inside it, then:

```bash
make install    # puts ondrac in ~/.local/bin, then: ondrac run file.ondra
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
./ondrac test examples/safe_math.ondra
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

Effects follow calls to any depth. A `script` helper needs no
annotations, but if it prints, every `app` or `system` function that
reaches it must still declare `@cap(io)`. `ondrac check` shows what each
function really does, including `caps=io (inferred)`. `@no_alloc` is
followed the same way.

## What works today (native subset)

- `int`, `str`, `bool`, `none`, `list[...]` (nested too); typed function boundaries, inferred locals
- Functions, recursion, `let`, assignment (`=`, `+=`, ...), `if/else`, `while`
- `for i in range(end)` / `range(start, end)`, `break`, `continue`
- `test "name" { assert ... }` blocks, run by `ondrac test`, one process each
- Integer overflow and division by zero stop the program with `file:line`
- Lists: `[1, 2]`, `xs[i]`, `xs[i] = v`, `push`, `len`, `for x in xs`; every
  index is checked. Assigning or passing a list shares it.
- Strings and lists are freed automatically, without a garbage collector
- `ondrac run file.ondra` builds and runs in one step
- `print`, `str`, `len`, string concatenation (`"n=" + n`), comparisons, logic
- Profile checks: app/system require types; capabilities are checked
  through every call, however deep
- `@no_alloc` checks: allocating operations are rejected, including
  inside anything the function calls
- Errors with `line:col` locations
- `build` (native executable), `check`, `emit-llvm`, `--version`

## What does not exist yet (honest list)

- Records, pipelines, lambdas — still only in the `reference/`
  interpreter. Records are the next step.
- No removing list items yet, and no reading single characters of a str.
- No WebAssembly target yet (it is step 2 in DESIGN.md).
- No standard library beyond `print`, no package manager, formatter,
  editor support, async/tasks, FFI, UI library, or verification
  (property tests / model checking) yet.
- `@no_alloc` covers allocating; letting go of the last reference to a
  list can still free memory inside such a function.
- `/` and `%` round toward zero, as in C; the reference interpreter
  follows Python there, so results differ for negative numbers.
- One file per program; no modules yet.

Ondra v0.4 is a tiny
compiler proving the shape: profiles + effects + native code.
See `DESIGN.md` for the roadmap, in order.

## Layout

```
compiler/ondrac.c   the compiler (lexer, parser, checker, LLVM codegen, CLI)
examples/           hello (script), fib (app), sum_to (system),
                    safe_math (tests), lists
GUIDE.md            beginner guide; its examples run as part of make test
tests/run_tests.sh  native build + checker rejection tests
reference/          v0.1 Python interpreter, bootstrap oracle only
DESIGN.md           design notes, roadmap
Makefile            make / make test / make examples / make clean
```
