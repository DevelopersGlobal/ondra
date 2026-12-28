<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="brand/logo-dark.svg">
    <img src="brand/logo.svg" alt="Ondra" width="300">
  </picture>
</p>

<p align="center"><b>One language, three profiles.</b><br>
Starts easy like a script, gets strict when you ask, compiles to a fast native program.</p>

<p align="center">
  <a href="https://developersglobal.got-a.page/ondra/">Website</a> ·
  <a href="https://developersglobal.got-a.page/ondra/play/">Play a game made with it</a> ·
  <a href="GUIDE.md">Learn it in 10 minutes</a> ·
  <a href="examples">Examples</a> ·
  <a href="DESIGN.md">Design and roadmap</a>
</p>

<p align="center">
  <a href="https://github.com/DevelopersGlobal/ondra/actions/workflows/test.yml"><img src="https://github.com/DevelopersGlobal/ondra/actions/workflows/test.yml/badge.svg?branch=main" alt="Test status"></a>
</p>

<p align="center">
  <a href="https://developersglobal.got-a.page/ondra/play/"><img src="docs/play/hollow.gif" alt="Hollow, a game written in Ondra: a glowing ball flies through spinning orange rings" width="560"></a><br>
  <sub>This game is one Ondra file. <a href="https://developersglobal.got-a.page/ondra/play/">Play it in your browser</a>, no install needed.</sub>
</p>

```ondra
fn total(prices: list[int]) -> int {
  let sum = 0
  for p in prices { sum += p }
  return sum
}

test "adds prices" {
  assert total([5, 10]) == 15
}

fn main() {
  print("total: " + total([120, 80, 45]))
}
```

> [!NOTE]
> Ondra is young. It handles numbers, text, lists, functions and tests. It
> cannot read files or use the network yet. Good for learning and experiments,
> not for production.

## Install

You need macOS or Linux with `clang` 15 or newer (on a Mac: `xcode-select --install`;
on Ubuntu 24.04: `sudo apt install clang make`).

```bash
git clone https://github.com/DevelopersGlobal/ondra
cd ondra
make install
ondrac run examples/hello.ondra
```

If `make install` prints a line about `PATH`, run it and open a new terminal.

## What makes it different

**Strictness is a dial, set per function.** The code means the same thing in
every profile; only what you must spell out changes.

| Profile | For | Ondra asks for |
|---|---|---|
| `script` (default) | Quick programs | Types on function inputs and outputs |
| `@profile(app)` | Code you maintain | Also a declaration if it prints: `@cap(io)` |
| `@profile(system)` | Code with tight limits | The same, usually with `@no_alloc`, which forbids allocating memory |

**You can see what code is allowed to do.** Declarations follow calls to any
depth, so nothing can print behind your back:

```ondra
fn helper() -> none { print("surprise") }

@profile(app)
fn tax(price: int) -> int {
  helper()          // error: tax() calls helper() which needs @cap(io)
  return price * 18 / 100
}
```

**Mistakes stop with a line number.** Integer overflow, division by zero and
bad list positions end the program instead of giving a wrong answer.

**No garbage collector.** Text and lists are freed as soon as nothing uses them.

## In the browser

[Hollow](games/hollow/hollow.ondra) is a 3D game in one Ondra file: the
drawing, the music, the rules and its tests. It builds to 45 KB of WebAssembly.

```bash
ondrac build games/hollow/hollow.ondra --target wasm -o hollow.wasm
```

Mark functions with `@export` to call them from a page, and load the file with
[web/ondra.js](web/ondra.js). On a Mac this needs `brew install lld`
(and `brew install llvm` if your Xcode tools are too old; Ondra tells you).

## Speed

| Seconds, lower is better | Ondra | C | Rust | Go | Node.js | Python |
|---|---|---|---|---|---|---|
| `fib`: recursive calls | 1.03 | 0.82 | 0.82 | 0.90 | 2.46 | 53.23 |
| `primes`: loops and division | 0.59 | 0.59 | 0.65 | 0.46 | 0.89 | 44.30 |
| `lists`: sieve, sort, build text | 0.56 | 0.52 | 0.57 | 0.66 | 1.58 | 19.02 |

Best of 5 runs on an Apple silicon Mac (Python: one run). Ondra is in the same
league as C, Rust and Go here, not ahead of them all: `fib` is slower because
every addition is checked for overflow. Three small programs do not rank
languages; run them on your own machine with `python3 bench/run.py`.

## Commands

| Command | What it does |
|---|---|
| `ondrac run file.ondra` | Build and run |
| `ondrac build file.ondra -o app` | Make a standalone program |
| `ondrac build file.ondra --target wasm` | Make a WebAssembly file for the browser |
| `ondrac test file.ondra` | Run `test` blocks, each in its own process |
| `ondrac check file.ondra` | Find mistakes and list what each function does |
| `ondrac fmt file.ondra` | Format source code in place |
| `ondrac fmt --check file.ondra` | Report unformatted source without changing it |
| `ondrac emit-llvm file.ondra` | Show the LLVM code |

Formatting uses two spaces per block level, spaces around binary operators and
after commas and type colons, and tight call parentheses and list brackets.
Existing line breaks and compact blocks are kept; consecutive blank lines become
one. Comments and literal spellings are retained. `fmt --check` prints the file
name and exits nonzero when formatting is needed.

## What works, and what does not

Works: `int`, `str`, `bool`, `list[...]` (nested too), functions, recursion,
`let`, `if`, `while`, `for`, `break`, `continue`, `print`, `len`, `push`,
`str`, `test`, `assert`.

Not yet:

- Records (next), modules, files, networking, decimals
- Removing list items, or reading single characters of a `str`
- Lists are shared when assigned or passed, not copied
- `/` and `%` round toward zero, as in C; the reference interpreter follows
  Python, so results differ for negative numbers

## How it works

```
file.ondra -> lexer -> parser -> checker -> LLVM IR -> clang -O2 -> program
```

The compiler is one C file, `compiler/ondrac.c`, with no dependencies beyond
`clang`. `reference/` holds the first version, a Python interpreter, kept to
check that new features behave as designed.

```
GUIDE.md      beginner guide; its examples run as part of make test
examples/     small programs to read and change
games/        Hollow, the browser game (make game)
web/          loader that runs Ondra programs in a page
tests/        compiler tests, including memory checks
bench/        the speed comparison above
brand/        logo and the Ondra Ring typeface, drawn by brand/build.py
docs/         the website
```

## Help build it

New here? Pick a [good first issue](https://github.com/DevelopersGlobal/ondra/issues?q=is%3Aissue%20is%3Aopen%20label%3A%22good%20first%20issue%22).
Each one shows what happens today and lists what counts as done. For the bigger
ones, labelled [main](https://github.com/DevelopersGlobal/ondra/issues?q=is%3Aissue%20is%3Aopen%20label%3Amain),
please agree on the design in the issue before writing code.

Run `make test` before sending a change.

## License

[MIT](LICENSE)
