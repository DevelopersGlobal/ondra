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

# Lexical errors and supported escape bytes can be checked without invoking clang.
expect_check_error "unknown string escape" 'fn main() {
  print("\u00e9")
}' '2:10: unknown escape.*\\u'
expect_check_error "unknown escape after a known one" 'fn main() { print("a\n\q") }' \
  '1:23: unknown escape.*\\q'

expect_check_error "escaped physical newline" 'fn main() { print("a\
b") }' '1:19: unterminated string'

printf '%s\n' 'fn main() { print("a\nb\tc\rd\"e\\f") }' > "$TMP/escapes.ondra"
./ondrac emit-llvm "$TMP/escapes.ondra" > "$TMP/escapes.ll"
grep -Fq 'c"a\0Ab\09c\0Dd\22e\5Cf\00"' "$TMP/escapes.ll" || fail "supported string escapes changed"
echo "ok: supported string escapes"

expect_output hello.ondra "Hello from Ondra
One language, three profiles: script, app, system"
expect_output fib.ondra "fib(20) = 6765"
expect_output sum_to.ondra "sum_to(1000000) = 500000500000"

./ondrac check examples/fib.ondra | grep -q "profile=app" || fail "check summary"
echo "ok: check summary"

./ondrac emit-llvm examples/fib.ondra | grep -q "define i64 @ondra_fib" \
  || fail "emit-llvm output"
echo "ok: emit-llvm"

if ONDRA_CC=nope ./ondrac build examples/fib.ondra -o "$TMP/fib" >"$TMP/out" 2>&1; then
  fail "a missing clang should stop the build"
fi
grep -q "'nope' not found" "$TMP/out" || fail "missing clang: $(cat "$TMP/out")"
case "$(uname -s)" in
  Darwin) grep -q "xcode-select --install" "$TMP/out" || fail "missing clang on a Mac: $(cat "$TMP/out")" ;;
  Linux) grep -q "sudo apt install clang" "$TMP/out" || fail "missing clang on Linux: $(cat "$TMP/out")" ;;
  *) grep -q "on your PATH" "$TMP/out" || fail "missing clang: $(cat "$TMP/out")" ;;
esac
echo "ok: missing clang"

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

expect_check_error "wrong item type" 'fn main() { let xs = [1, "a"] }' "this list holds int"
expect_check_error "empty list without a type" 'fn main() { let xs = [] }' "needs a type"
expect_check_error "push wrong type" 'fn main() { let xs = [1] push(xs, "a") }' "cannot push str onto list"
expect_check_error "unknown type" 'fn f(x: strng) -> none { return } fn main() { }' "unknown type 'strng'"
expect_check_error "redefining a built-in" 'fn len(x: int) -> int { return x } fn main() { }' "built in"
expect_check_error "min needs ints" 'fn main() { print(min("a", 1)) }' "min() needs int, got str"
expect_check_error "max takes two" 'fn main() { print(max(1)) }' "max() takes exactly 2 arguments"
expect_check_error "abs needs an int" 'fn main() { print(abs(true)) }' "abs() needs int, got bool"
expect_check_error "no_alloc push through a helper" '
fn add(xs: list[int]) -> none { push(xs, 1) }
@no_alloc
fn f(xs: list[int]) -> none { add(xs) }
fn main() { f([1]) }
' "which allocates"
expect_run "list index out of range" '
fn main() {
  let xs = [1, 2]
  print(xs[1])
  print(xs[0 - 1])
}' "2
run.ondra:5: error: list index out of range"

# Lists and strings: a program that shares, replaces and drops values in every
# way the language allows, checked for wrong answers and memory errors.
./ondrac build tests/memory.ondra -o "$TMP/memory" >/dev/null
"$TMP/memory" > "$TMP/out" || fail "memory.ondra did not run"
diff tests/memory.expected "$TMP/out" >&2 || fail "memory.ondra: wrong output"
echo "ok: lists and strings"
./ondrac emit-llvm tests/memory.ondra | sed -E 's/^(define .*[^{])\{$/\1 sanitize_address {/' > "$TMP/asan.ll"
if ${CC:-clang} -Wno-override-module -O1 -fsanitize=address "$TMP/asan.ll" -o "$TMP/asan" 2>/dev/null; then
  "$TMP/asan" > "$TMP/out" 2>&1 || fail "memory error: $(head -20 "$TMP/out")"
  echo "ok: no invalid memory use (address sanitizer)"
fi
if command -v leaks >/dev/null 2>&1; then
  leaks --atExit -- "$TMP/memory" 2>&1 | grep -q " 0 leaks for" || fail "memory.ondra leaks"
  echo "ok: no leaks"
fi

# print() of lists: flat, empty, quoted strings, bool, nested and temporary lists.
cat > "$TMP/print_lists.ondra" <<'EOF'
fn main() -> none {
  let xs = [1, 2, 3]
  print(xs)
  let empty: list[int] = []
  print(empty)
  print(["ana", "bo"])
  print([true, false])
  let nested: list[list[int]] = [[1], []]
  print(nested)
  print(str(42))
  print("plain \"quotes\"")
  print(["say \"hi\"", "back\\slash", "line\nbreak", "tab\there", "cr\rx", ""])
  print([["a"], []])
  let words = ["a", "b"]
  print(words)
  push(words, "c")
  print(words)
  for i in range(2) { print(["x", "y"]) }
  print(["é"])
}
EOF
./ondrac build "$TMP/print_lists.ondra" -o "$TMP/print_lists" >/dev/null
"$TMP/print_lists" > "$TMP/out" || fail "print_lists.ondra did not run"
printf '%s\n' '[1, 2, 3]' '[]' '["ana", "bo"]' '[true, false]' '[[1], []]' '42' \
  'plain "quotes"' \
  '["say \"hi\"", "back\\slash", "line\nbreak", "tab\there", "cr\rx", ""]' \
  '[["a"], []]' '["a", "b"]' '["a", "b", "c"]' '["x", "y"]' '["x", "y"]' '["é"]' > "$TMP/expected"
diff "$TMP/expected" "$TMP/out" >&2 || fail "print_lists.ondra: wrong output"
echo "ok: print lists"
./ondrac emit-llvm "$TMP/print_lists.ondra" | sed -E 's/^(define .*[^{])\{$/\1 sanitize_address {/' > "$TMP/print_asan.ll"
if ${CC:-clang} -Wno-override-module -O1 -fsanitize=address "$TMP/print_asan.ll" -o "$TMP/print_asan" 2>/dev/null; then
  "$TMP/print_asan" > "$TMP/out" 2>&1 || fail "print lists memory error: $(head -20 "$TMP/out")"
  echo "ok: print lists, no invalid memory use (address sanitizer)"
fi

for name in alloc append concat grow join list_new more_room release_str retain_list slot str_new trap add div main_ exit printf; do
  printf 'fn %s(n: int) -> int { return n + 1 }\n' "$name"
done > "$TMP/names.ondra"
echo 'fn main() { let xs = ["a"] push(xs, "b" + slot(add(1))) print(xs[1]) }' >> "$TMP/names.ondra"
[ "$(./ondrac run "$TMP/names.ondra" 2>&1)" = "b3" ] || fail "user names clash with the runtime"
echo "ok: user names never clash with the runtime"

for src in examples/*.ondra; do
  ./ondrac test "$src" >/dev/null 2>&1 || fail "tests in $src"
done
./ondrac test games/hollow/hollow.ondra > "$TMP/out" 2>&1 || fail "hollow: $(cat "$TMP/out")"
echo "ok: tests in examples and games"

echo '@export fn mul(a: int, b: int) -> int { return a * b }' > "$TMP/mul.ondra"
if command -v node >/dev/null 2>&1 && ./ondrac build "$TMP/mul.ondra" --target wasm -o "$TMP/mul.wasm" >"$TMP/web.log" 2>&1; then
  ./ondrac build tests/memory.ondra --target wasm -o "$TMP/memory.wasm" >/dev/null
  node tests/web.mjs "$TMP/memory.wasm" "$TMP/mul.wasm" >/dev/null || fail "browser build"
  echo "ok: browser build matches the native one"
  cat > "$TMP/web_print.ondra" <<'EOF'
@export fn show() -> none {
  print(["é", "say \"hi\"", "a\\b", "x\ty", ""])
  print([[true, false], []])
  print("plain \"é\"")
}
EOF
  ./ondrac build "$TMP/web_print.ondra" --target wasm -o "$TMP/web_print.wasm" >/dev/null
  printf '%s\n' '["é", "say \"hi\"", "a\\b", "x\ty", ""]' '[[true, false], []]' 'plain "é"' > "$TMP/web_print.expected"
  node tests/web_print.mjs "$TMP/web_print.wasm" "$TMP/web_print.expected" || fail "browser build prints lists"
  echo "ok: browser build prints quoted lists and escapes like the native one"
else
  echo "skipped: browser build (needs node and wasm-ld)"
  head -5 "$TMP/web.log" 2>/dev/null || true
fi
if command -v node >/dev/null 2>&1; then
  node tests/web_utf8.mjs || fail "putchar in the browser build"
else
  echo "skipped: putchar UTF-8 check (needs node)"
fi

printf '%s\n' 'fn main() {
  let least = -9223372036854775807 - 1
  print(min(abs(-7), max(2, -3)))
  print(abs(least))
}' > "$TMP/abs.ondra"
if ./ondrac run "$TMP/abs.ondra" > "$TMP/out" 2>&1; then fail "abs of the smallest int must stop"; fi
[ "$(head -1 "$TMP/out")" = "2" ] || fail "min, max and abs: $(cat "$TMP/out")"
grep -q "abs.ondra:4: error: integer overflow" "$TMP/out" || fail "abs overflow: $(cat "$TMP/out")"
echo "ok: min, max and abs"

printf '%s\n' 'fn min(a: int, b: int) -> int { return a }
fn main() { print(min(5, 1)) }' > "$TMP/own_min.ondra"
[ "$(./ondrac run "$TMP/own_min.ondra" 2>&1)" = "5" ] || fail "a function of your own named min takes its place"
echo "ok: a function of your own named min takes its place"

printf '%s\n' 'fn main() {
  let big = 9223372036854775807
  print(min(3, 3))
  print(max(3, 3))
  print(min(-4, 2))
  print(min(2, -4))
  print(max(-4, 2))
  print(max(2, -4))
  print(abs(0))
  print(abs(7))
  print(abs(-7))
  print(abs(big))
}' > "$TMP/values.ondra"
[ "$(./ondrac run "$TMP/values.ondra" 2>&1 | tr '\n' ' ')" = "3 3 -4 -4 2 2 0 7 7 9223372036854775807 " ] \
  || fail "min, max and abs on equal, negative and largest values: $(./ondrac run "$TMP/values.ondra" 2>&1)"
echo "ok: min, max and abs on equal, negative and largest values"

printf '%s\n' 'fn max(a: int, b: int) -> int { return a - b }
fn abs(n: int) -> int { return 42 }
fn min(a: int, b: int) -> int { return a }
fn main() { print(min(5, 1)) print(max(5, 1)) print(abs(-3)) }' > "$TMP/shadow.ondra"
[ "$(./ondrac run "$TMP/shadow.ondra" 2>&1 | tr '\n' ' ')" = "5 4 42 " ] || fail "a function of your own named max or abs takes its place"
echo "ok: a function of your own named max or abs takes its place"

[ "$(./ondrac run examples/hello.ondra | head -1)" = "Hello from Ondra" ] || fail "ondrac run"
echo "ok: ondrac run"

# Every complete program in the guide must compile and print what it says.
awk -v dir="$TMP" '
  /^```ondra$/ { n++; f = dir "/guide" n ".ondra"; next }
  /^```output$/ { f = dir "/guide" n ".want"; next }
  /^```/ { if (f) close(f); f = ""; next }
  f { print > f }' GUIDE.md
for src in "$TMP"/guide*.ondra; do
  want="${src%.ondra}.want"
  [ -f "$want" ] || fail "GUIDE.md: $(basename "$src") has no expected output"
  ./ondrac run "$src" > "$TMP/out" 2>&1 || fail "GUIDE.md: $(cat "$TMP/out")"
  diff "$want" "$TMP/out" >&2 || fail "GUIDE.md: $(basename "$src") prints something else"
  ./ondrac test "$src" >/dev/null || fail "GUIDE.md: tests in $(basename "$src")"
done
echo "ok: every example in GUIDE.md"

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
printf '%s\n' 'test "string ordering" {
  assert "a" < "b"
  assert !("b" < "a")
  assert "a" <= "a"
  assert "a" <= "b"
  assert !("b" <= "a")
  assert "b" > "a"
  assert !("a" > "b")
  assert "a" >= "a"
  assert "b" >= "a"
  assert !("a" >= "b")
  assert !("abc" < "abc")
  assert !("abc" > "abc")
  assert "ab" < "abc"
  assert "ab" <= "abc"
  assert "abc" > "ab"
  assert "abc" >= "ab"
  assert "" < "a"
  assert "" <= ""
  assert !("" < "")
  assert !("" > "")
  assert "" >= ""
  assert "a" > ""
  assert "a" >= ""
}
fn main() {}' > "$TMP/str_cmp.ondra"
./ondrac test "$TMP/str_cmp.ondra" > "$TMP/out" 2>&1 || fail "string ordering: $(cat "$TMP/out")"
echo "ok: string ordering"

expect_check_error "str < int" 'fn main() { print("a" < 1) }' "needs two int or two str operands"
expect_check_error "int >= str" 'fn main() { print(1 >= "a") }' "needs two int or two str operands"
echo "all tests passed"
