# Learn Ondra in 10 minutes

Ondra is a small language that turns your code into a fast native program.
You need no experience with compilers to follow this guide.

> Ondra is young. It can already handle numbers, text, lists, functions and
> tests, but it cannot read files or use the network yet. Use it to learn and
> experiment, not for important work.

## 1. Install

You need a Mac or Linux computer with `clang`. On a Mac, this installs it:

```bash
xcode-select --install
```

On Ubuntu 24.04 or newer:

```bash
sudo apt install clang make
```

Then, inside the Ondra folder:

```bash
make install
```

If it prints a line about `PATH`, run that command and open a new terminal.
Check that it worked:

```bash
ondrac --version
```

## 2. Your first program

Make a file called `hello.ondra`:

```ondra
fn main() {
  print("Hello, world")
}
```

Run it:

```bash
ondrac run hello.ondra
```

```output
Hello, world
```

Every program starts at `main`.

## 3. Values and variables

`let` makes a variable. Ondra works out the type by itself.

```ondra
fn main() {
  let name = "Asha"
  let age = 29
  age += 1
  let adult = age >= 18
  print(name + " is " + age)
  print(adult)
}
```

```output
Asha is 30
true
```

There are three basic types: `int` (whole numbers), `str` (text) and `bool`
(`true` or `false`). Text after `//` is a comment.

## 4. Decisions and loops

```ondra
fn main() {
  for i in range(1, 6) {
    if i % 2 == 0 {
      print(i + " is even")
    } else {
      print(i + " is odd")
    }
  }
}
```

```output
1 is odd
2 is even
3 is odd
4 is even
5 is odd
```

`range(1, 6)` stops before 6. `while`, `break` and `continue` also work.

## 5. Functions

Say what goes in and what comes out:

```ondra
fn area(width: int, height: int) -> int {
  return width * height
}

fn main() {
  print(area(3, 4))
}
```

```output
12
```

Use `-> none` for a function that returns nothing.

`min`, `max` and `abs` work on `int`s. They are built in, but a function of
your own with one of these names takes their place:

```ondra
fn main() {
  print(min(3, 7))
  print(max(3, 7))
  print(abs(-5))
}
```

```output
3
7
5
```

`abs` of the smallest `int` does not fit in an `int`, so the program stops
with `integer overflow`, as other overflows do.

## 6. Lists

```ondra
fn main() {
  let fruits = ["apple", "mango"]
  push(fruits, "fig")
  fruits[0] = "banana"
  for f in fruits { print(f) }
  print("count: " + len(fruits))

  let empty: list[int] = []
  print(len(empty))
}
```

```output
banana
mango
fig
count: 3
0
```

Positions start at 0. An empty list needs its type written out. If you give
a list to a function, or to another variable, both see the same list.

`pop(xs)` removes and returns the last item. `remove(xs, i)` removes and
returns the item at zero-based position `i`, shifting later items left.
Both operations change the shared list without allocating new list storage.
An empty list or an out-of-range position stops at the call's source line.

```ondra
fn main() {
  let xs = ["a", "b", "c"]
  print(remove(xs, 1))
  print(pop(xs))
  print(xs[0])
  print(len(xs))
}
```

```output
b
c
a
1
```

## 7. Test your code

Put tests next to your functions:

```ondra
fn double(n: int) -> int { return n * 2 }

test "doubles numbers" {
  assert double(4) == 8
}

fn main() { print(double(21)) }
```

```output
42
```

```bash
ondrac test myfile.ondra
```

## 8. Decide what code is allowed to do

This is what makes Ondra different. Mark a function `@profile(app)` and it
must say if it prints, even when the printing happens in a function it calls:

```ondra
fn log(message: str) -> none { print("log: " + message) }

@profile(app)
fn tax(price: int) -> int {
  return price * 18 / 100
}

@profile(app)
@cap(io)
fn main() -> none {
  log("tax is " + tax(500))
}
```

```output
log: tax is 90
```

If someone adds `log(...)` inside `tax`, Ondra refuses to build it, because
`tax` never asked for `@cap(io)`. That makes code from other people, or from
an AI, easier to trust. To see what every function does:

```bash
ondrac check myfile.ondra
```

## 9. When something goes wrong

Mistakes are caught before the program runs, with the line and column:

```text
error: 2:9: this list holds int, but this item is str
```

Problems that only show up while running stop the program and name the line,
instead of continuing with a wrong answer:

```text
myfile.ondra:5: error: list index out of range
```

## Commands

| Command | What it does |
|---|---|
| `ondrac run file.ondra` | Run a program |
| `ondrac build file.ondra -o app` | Make a program you can share and run without Ondra |
| `ondrac test file.ondra` | Run its tests |
| `ondrac check file.ondra` | Look for mistakes without running |

A built program runs on computers of the same kind: one built on an Apple
silicon Mac runs on other Apple silicon Macs.

More to read: the programs in `examples/`.
