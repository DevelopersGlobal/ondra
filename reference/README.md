# Reference interpreter (bootstrap only)

`ondra.py` is the v0.1 Python interpreter. It is **not** how Ondra
programs run any more — the real compiler is `../compiler/ondrac.c`,
which produces native executables with no Python involved.

This folder stays only as a bootstrap oracle: it already implements
language features the native subset does not cover yet (lists,
records, pipelines, lambdas, `filter`/`sort_by`/`take`), so we can
test language design ideas quickly before teaching the compiler.

```bash
python3 ondra.py run examples/top_users.ondra
python3 -m unittest discover -s tests -v
```

As each feature lands in the native compiler, it should be deleted
from here. The end goal is a self-hosted compiler written in Ondra.
