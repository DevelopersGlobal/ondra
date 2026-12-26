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

expect_run() {
  # $1 = name, $2 = source, $3 = expected output (stdout, then stderr)
  printf '%s\n' "$2" > "$TMP/run.ondra"
  ./ondrac build "$TMP/run.ondra" -o "$TMP/run" >/dev/null || fail "$1: did not build"
  actual="$( (cd "$TMP" && ./run) 2>&1 | sed 's/^.*run\.ondra:/run.ondra:/')"
  [ "$actual" = "$3" ] || fail "$1: expected [$3], got [$actual]"
  echo "ok: $1"
}

expect_check_error "capability through a script helper" '
fn deepest() -> none { print("hi") }
fn middle() -> none { deepest() }
@profile(app)
fn main() -> none { middle() }
' "needs @cap(io)"

expect_check_error "no_alloc through helpers, with recursion" '
fn a(n: int) -> str { if n > 0 { return b(n - 1) } return "n=" + n }
fn b(n: int) -> str { return a(n) }
@profile(system)
@no_alloc
fn f(n: int) -> str { return b(n) }
fn main() { print(f(1)) }
' "which allocates"

expect_check_error "break outside a loop" 'fn main() { break }' "only works inside a loop"
expect_check_error "int literal too large" \
  'fn main() { print(9223372036854775808) }' "does not fit"
expect_check_error "missing return on one path" '
fn f(n: int) -> int { if n > 0 { return 1 } }
fn main() { print(f(1)) }
' "every path"
expect_check_error "variable holding none" 'fn main() { let x = print(1) }' "would hold none"

expect_run "division by zero stops" '
fn d(a: int, b: int) -> int { return a / b }
fn main() {
  print(d(7, 2))
  print(d(1, 0))
}' "3
run.ondra:2: error: division by zero"
expect_run "overflow stops" '
fn main() {
  let x = 9223372036854775807
  print(x)
  x += 1
}' "9223372036854775807
run.ondra:5: error: integer overflow"
expect_run "smallest int divided by -1" '
fn main() {
  let x = -9223372036854775807 - 1
  let m = -1
  print(x % m)
  print(x / m)
}' "0
run.ondra:6: error: integer overflow"
expect_run "and/or stop early" '
fn yes(s: str) -> bool { print(s) return true }
fn main() {
  if false && yes("bad") { print("bad") }
  if true || yes("bad") { print("ok") }
  if yes("a") && (false || yes("b")) { print("both") }
}' "ok
a
b
both"
expect_run "for, break, continue" '
fn main() {
  let total = 0
  for i in range(10) {
    if i % 2 == 0 { continue }
    if i > 7 { break }
    for j in range(i, i + 2) { total += j }
    i = 100
  }
  print(total)
  for i in range(5, 5) { print("never") }
}' "36"

printf '%s\n' 'fn double(n: int) -> int { return n * 2 }
test "doubles" { assert double(4) == 8 }
test "is wrong" { assert double(4) == 9 }
test "still runs" { for i in range(5) { assert double(i) == i + i } }
fn main() { print(double(1)) }' > "$TMP/t.ondra"
if ./ondrac test "$TMP/t.ondra" > "$TMP/out" 2>&1; then fail "failing test must fail the run"; fi
grep -q "ok   doubles" "$TMP/out" && grep -q "FAIL is wrong" "$TMP/out" \
  && grep -q "ok   still runs" "$TMP/out" && grep -q "t.ondra:3: error: assertion failed" "$TMP/out" \
  && grep -q "2 passed, 1 failed" "$TMP/out" || fail "test blocks: $(cat "$TMP/out")"
echo "ok: test blocks"

echo "all tests passed"
