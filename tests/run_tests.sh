#!/bin/sh
# Ondra compiler tests: build the examples to native executables,
# run them, and check that the checker rejects bad programs.
set -eu
cd "$(dirname "$0")/.."

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

fail() {
  echo "FAIL: $1" >&2
  exit 1
}

expect_output() {
  # $1 = example file, $2 = expected output
  ./ondrac build "examples/$1" -o "$TMP/app" >/dev/null
  actual="$("$TMP/app")"
  [ "$actual" = "$2" ] || fail "$1: expected [$2], got [$actual]"
  echo "ok: $1 -> native executable"
}

expect_check_error() {
  # $1 = name, $2 = source, $3 = expected error substring
  printf '%s\n' "$2" > "$TMP/bad.ondra"
  if ./ondrac check "$TMP/bad.ondra" >"$TMP/out" 2>&1; then
    fail "$1: check should have failed"
  fi
  grep -q "$3" "$TMP/out" || fail "$1: expected error containing [$3], got: $(cat "$TMP/out")"
  echo "ok: $1 rejected"
}

expect_output hello.ondra "Hello from Ondra
One language, three profiles: script, app, system"
expect_output fib.ondra "fib(20) = 6765"
expect_output sum_to.ondra "sum_to(1000000) = 500000500000"

./ondrac check examples/fib.ondra | grep -q "profile=app" || fail "check summary"
echo "ok: check summary"

./ondrac emit-llvm examples/fib.ondra | grep -q "define i64 @ondra_fib" \
  || fail "emit-llvm output"
echo "ok: emit-llvm"

expect_check_error "missing capability" '
@profile(app)
fn main() -> none { print("hi") }
' "@cap(io)"

expect_check_error "no_alloc string concat" '
@profile(system)
@no_alloc
fn f(n: int) -> str { return "n=" + n }
fn main() { print(f(1)) }
' "@no_alloc"

expect_check_error "untyped function boundary" '
fn double(n) -> int { return n * 2 }
fn main() { print(double(21)) }
' "needs a type"

expect_check_error "type mismatch" '
@profile(app)
fn double(n: int) -> int { return n * 2 }
fn main() { print(double("x")) }
' "expected int, got str"

expect_check_error "unknown name" '
fn main() { print(missing) }
' "unknown name"

echo "all tests passed"
