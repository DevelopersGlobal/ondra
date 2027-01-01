import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from ondra import OndraError, check_source, run_source


def run(source):
    out = []
    run_source(source, output=out)
    return out


class TestOndra(unittest.TestCase):
    def test_hello_script_profile(self):
        out = run('fn main() { print("hi " + str(1 + 2)) }')
        self.assertEqual(out, ["hi 3"])

    def test_pipeline_filter_sort_take(self):
        out = run("""
            @profile(app)
            fn top(users: list[User], limit: int = 10) -> list[User] {
              return users
                |> filter(u => u.active)
                |> sort_by(u => u.score, desc)
                |> take(limit)
            }
            @profile(app)
            @cap(io)
            fn main() -> none {
              let users = [
                {name: "A", active: true, score: 1},
                {name: "B", active: false, score: 9},
                {name: "C", active: true, score: 5}
              ]
              print(top(users, 1)[0].name)
            }
        """)
        self.assertEqual(out, ["C"])

    def test_app_profile_requires_types(self):
        with self.assertRaises(OndraError):
            check_source("@profile(app) fn f(x) -> int { return x }")

    def test_capability_required_for_print_in_app(self):
        with self.assertRaises(OndraError):
            check_source("""
                @profile(app)
                fn main() -> none { print("hi") }
            """)

    def test_no_alloc_rejects_list_literal(self):
        with self.assertRaises(OndraError):
            check_source("""
                @profile(system)
                @no_alloc
                fn f(n: int) -> int { let xs = [1, 2] return n }
            """)

    def test_no_alloc_rejects_allocating_builtin(self):
        with self.assertRaises(OndraError):
            check_source("""
                @profile(system)
                @no_alloc
                fn f(xs: list[int]) -> list[int] { return take(xs, 1) }
            """)

    def test_gradual_type_check_at_runtime(self):
        with self.assertRaises(OndraError):
            run("""
                @profile(app)
                fn double(n: int) -> int { return n * 2 }
                fn main() { print(double("x")) }
            """)

    def test_result_ok_err(self):
        out = run("""
            fn main() {
              let r = ok(41)
              print(is_ok(r))
              print(unwrap(r) + 1)
            }
        """)
        self.assertEqual(out, ["true", "42"])

    def test_loops_and_assignment(self):
        out = run("""
            fn main() {
              let total = 0
              for n in range(5) { total += n }
              print(total)
            }
        """)
        self.assertEqual(out, ["10"])

    def test_pop_and_remove(self):
        out = run("""
            fn main() {
              let xs = [1, 2, 3]
              let alias = xs
              print(remove(xs, 1))
              print(pop(alias))
              print(xs[0])
              print(len(xs))
              let strings = ["a", "b"]
              print(pop(strings))
              let flags = [true, false]
              print(remove(flags, 0))
              let nested = [[10], [20]]
              let removed = pop(nested)
              print(removed[0])
              print(nested[0][0])
            }
        """)
        self.assertEqual(out, ["2", "3", "1", "1", "b", "true", "20", "10"])

    def test_pop_and_remove_errors(self):
        for expression in ("pop(xs)", "remove(xs, 0)", "remove([1], -1)",
                           "remove([1], 1)", "remove([1], true)", "pop(1)",
                           "remove(1, 0)", "pop([1], 0)", "remove([1])"):
            with self.subTest(expression=expression):
                with self.assertRaises(OndraError):
                    run(f"fn main() {{ let xs: list[int] = [] {expression} }}")

    def test_examples_check_clean(self):
        examples = os.path.join(os.path.dirname(__file__), "..", "examples")
        for name in sorted(os.listdir(examples)):
            with open(os.path.join(examples, name), encoding="utf-8") as fh:
                summary = check_source(fh.read())
            self.assertTrue(summary, name)


if __name__ == "__main__":
    unittest.main()
