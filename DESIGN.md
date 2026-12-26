# Ondra design notes

Question: people keep creating programming languages. Can one language
handle everything, behaving accordingly for speed and maintenance?

Answer this prototype explores: yes for computation, no for "best at
everything with zero trade-offs". So instead of one fixed strictness,
Ondra has one core language with three profiles (script/app/system).
Strictness is a dial you turn per function, not a different language
you migrate to.

The aim is to have the easy scripting layer, the maintainable app layer
and the fast system layer in the same language, so a prototype can grow
into a system without a rewrite.

## Compiler architecture

```
.ondra source
  -> lexer            (compiler/ondrac.c)
  -> parser           AST
  -> checker          profiles, capabilities/effects, @no_alloc, types
  -> LLVM IR          emitted as text; inspect with `ondrac emit-llvm`
  -> clang -O2        LLVM optimises and generates native code
  -> executable       no interpreter, no GC, no Python
```

Why LLVM/clang as backend: Rust and Swift do this too. Writing
optimisers and code generators for every CPU is years of work that
does not differentiate the language. Ondra's value is the frontend:
profiles, effects, gradual strictness, verification later.

Why the compiler is written in C today: it builds anywhere with just
clang, including a Mac with Xcode Command Line Tools. It is a
bootstrap. The end goal is self-hosting — rewriting `ondrac` in
Ondra once the language can express it (lists, records, file IO).

Why Python still exists in `reference/`: only as an oracle for
features not yet in the native subset. It is not part of building or
running Ondra programs.

## Feature plan

| Feature | Today | Later |
|---|---|---|
| Declared effects | `@cap(io)`, checked and inferred through every call | `@cap(db.read)`, `@cap(network)`, fakes for tests |
| No garbage collector | Reference counting with inferred borrowing, `@no_alloc` checked | Fewer counts through ownership; arenas |
| LLVM backend, fast | clang -O2 native executables | ThinLTO, SIMD, benchmark suite with honest losses |
| WebAssembly | `--target wasm` with `@export`, run by `web/ondra.js` | Smaller output, server use |
| Verification (model checking) | Not yet | `verify` specs for state machines |
| Property tests | `test` blocks with `assert`, fixed inputs | Random inputs + shrinking |
| Refinement types | Not yet | `type Month = int where 1 <= self && self <= 12` |
| Metaprogramming (`@derive`) | Not yet | Compile-time functions, JSON derive |
| Incremental compilation | Not yet | Reuse checks when only a body changes |
| Native UI library | Not yet | One UI API for macOS/Linux/Windows/web |
| Concurrency (structured, cancellable) | Not yet | Tasks + channels, no shared mutable state |
| Zero unsafe | No unsafe in the subset; checked integer math | Keep it that way; FFI behind capabilities |

What sets Ondra apart (the "suit all" part):

- **Profiles**: script/app/system in one language, same meaning.
  A profile may reject code, never silently change what it does.
- **Gradual strictness**: inferred locals everywhere; typed
  boundaries; add annotations as code matures, no rewrite.
- **Domain notations stay**: SQL/UI layout as typed embedded blocks,
  checked at compile time, instead of pretending one syntax fits all.

## Rules we will not break

1. Same code, same meaning in every profile.
2. Fast code must give the compiler enough information. If something
   would be slow or unsafe in system profile, refuse it with a clear
   error instead of silently slowing down.
3. Small core, libraries for the rest. Every syntax feature must earn
   its place against maintenance cost.
4. Effects are explicit. Code that touches IO, network, disk or a
   database says so in its signature.
5. Honest benchmarks and honest "not yet" lists.

## Roadmap, in order

1. **Runtime + data**: lists, strings and `for` are done (reference
   counted, no leaks). Next: records, pipelines, lambdas. Counting is
   complete today because no value can contain itself; records that refer
   to their own type would break that and need a decision first.
   This unlocks the reference interpreter's features natively.
2. **WebAssembly target**: done. `games/hollow` uses it.
3. **Modules + standard library**: files, JSON, HTTP — all behind
   capabilities. Package manager after that.
4. **Formatter + better errors**: `ondra fmt`, unknown-name and
   argument checks already exist; make errors teach.
5. **Verification**: property tests first, then model checking,
   then refinement types.
6. **Concurrency**: structured tasks/channels with cancellation.
7. **Self-hosting**: rewrite the compiler in Ondra; keep the C
   version as the bootstrap seed.
8. **Native UI library** and incremental compilation, once the
   language is stable enough to deserve them.
