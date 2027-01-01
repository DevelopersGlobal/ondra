#!/usr/bin/env python3
"""Ondra v0.1 - a tiny prototype of one language with three profiles.

Profiles (same syntax and meaning, different strictness):
  script  - types optional, capabilities optional (prototype quickly)
  app     - types + capabilities required (maintainable applications)
  system  - types + capabilities required, @no_alloc enforced (fast code)

This is a tree-walking interpreter written in plain Python 3.
No dependencies. It proves the language shape, not performance.
"""

import argparse
import sys

__version__ = "0.1.0"

KEYWORDS = {
    "fn", "let", "return", "if", "else", "while", "for", "in",
    "true", "false", "none", "and", "or", "not",
}
PROFILES = {"script", "app", "system"}
ALLOCATING_BUILTINS = {"filter", "map", "sort_by", "take", "range", "keys", "values"}
EFFECTFUL_BUILTINS = {"print": "io"}


class OndraError(Exception):
    def __init__(self, message, line=None, col=None):
        self.line, self.col = line, col
        where = f"{line}:{col}: " if line else ""
        super().__init__(where + message)


class ReturnSignal(Exception):
    def __init__(self, value):
        self.value = value


class Node:
    def __init__(self, kind, line=1, col=1, **fields):
        self.kind, self.line, self.col = kind, line, col
        self.__dict__.update(fields)

    def __repr__(self):
        return f"<{self.kind} @{self.line}:{self.col}>"


def walk(node):
    """Yield every Node inside node (including in lists/dicts)."""
    if isinstance(node, Node):
        yield node
        for value in vars(node).values():
            yield from walk(value)
    elif isinstance(node, (list, tuple)):
        for item in node:
            yield from walk(item)
    elif isinstance(node, dict):
        for value in node.values():
            yield from walk(value)


# ---------------------------------------------------------------- lexer

class Token:
    def __init__(self, kind, value, line, col):
        self.kind, self.value, self.line, self.col = kind, value, line, col

    def __repr__(self):
        return f"Token({self.kind}, {self.value!r})"


MULTI_SYMBOLS = ["|>", "=>", "->", "==", "!=", "<=", ">=", "+=", "-=", "*=", "/=", "&&", "||"]
SINGLE_SYMBOLS = set("(){}[],:;+-*/%=<>!@.")


def lex(source):
    tokens, i, line, col = [], 0, 1, 1
    n = len(source)
    while i < n:
        ch = source[i]
        if ch in " \t\r":
            i, col = i + 1, col + 1
            continue
        if ch == "\n":
            i, line, col = i + 1, line + 1, 1
            continue
        if source.startswith("//", i):
            while i < n and source[i] != "\n":
                i, col = i + 1, col + 1
            continue
        start_col = col
        if ch.isalpha() or ch == "_":
            j = i
            while j < n and (source[j].isalnum() or source[j] == "_"):
                j += 1
            tokens.append(Token("IDENT", source[i:j], line, start_col))
            col += j - i
            i = j
            continue
        if ch.isdigit():
            j = i
            while j < n and (source[j].isdigit() or source[j] == "_"):
                j += 1
            is_float = False
            if j < n and source[j] == "." and j + 1 < n and source[j + 1].isdigit():
                is_float = True
                j += 1
                while j < n and source[j].isdigit():
                    j += 1
            text = source[i:j].replace("_", "")
            tokens.append(Token("NUMBER", float(text) if is_float else int(text), line, start_col))
            col += j - i
            i = j
            continue
        if ch == '"':
            j, out = i + 1, []
            escapes = {"n": "\n", "t": "\t", "r": "\r", '"': '"', "\\": "\\"}
            while j < n and source[j] != '"':
                if source[j] == "\\" and j + 1 < n:
                    out.append(escapes.get(source[j + 1], source[j + 1]))
                    j += 2
                elif source[j] == "\n":
                    raise OndraError("unterminated string", line, start_col)
                else:
                    out.append(source[j])
                    j += 1
            if j >= n:
                raise OndraError("unterminated string", line, start_col)
            tokens.append(Token("STRING", "".join(out), line, start_col))
            col += (j + 1) - i
            i = j + 1
            continue
        matched = next((s for s in MULTI_SYMBOLS if source.startswith(s, i)), None)
        if matched:
            tokens.append(Token("SYMBOL", matched, line, start_col))
            i, col = i + len(matched), col + len(matched)
            continue
        if ch in SINGLE_SYMBOLS:
            tokens.append(Token("SYMBOL", ch, line, start_col))
            i, col = i + 1, col + 1
            continue
        raise OndraError(f"unexpected character {ch!r}", line, col)
    tokens.append(Token("EOF", None, line, col))
    return tokens


# ---------------------------------------------------------------- parser

class Parser:
    def __init__(self, tokens):
        self.tokens, self.pos = tokens, 0

    @property
    def cur(self):
        return self.tokens[self.pos]

    def peek(self, offset=1):
        idx = min(self.pos + offset, len(self.tokens) - 1)
        return self.tokens[idx]

    def advance(self):
        tok = self.cur
        if tok.kind != "EOF":
            self.pos += 1
        return tok

    def at_symbol(self, sym):
        return self.cur.kind == "SYMBOL" and self.cur.value == sym

    def at_keyword(self, word):
        return self.cur.kind == "IDENT" and self.cur.value == word

    def eat_symbol(self, sym):
        if self.at_symbol(sym):
            self.advance()
            return True
        return False

    def expect_symbol(self, sym):
        if not self.eat_symbol(sym):
            raise OndraError(f"expected {sym!r}, got {self.cur.value!r}", self.cur.line, self.cur.col)

    def expect_ident(self, what="a name"):
        if self.cur.kind != "IDENT" or self.cur.value in KEYWORDS:
            raise OndraError(f"expected {what}, got {self.cur.value!r}", self.cur.line, self.cur.col)
        return self.advance()

    def parse_program(self):
        items = []
        while self.cur.kind != "EOF":
            if self.eat_symbol(";"):
                continue
            items.append(self.parse_item())
        return items

    def parse_annotations(self):
        annotations = []
        while self.at_symbol("@"):
            at = self.advance()
            name = self.expect_ident("an annotation name").value
            while self.eat_symbol("."):
                name += "." + self.expect_ident("an annotation name").value
            args = []
            if self.eat_symbol("("):
                while not self.at_symbol(")"):
                    arg = self.expect_ident("an annotation argument").value
                    while self.eat_symbol("."):
                        arg += "." + self.expect_ident("an annotation argument").value
                    args.append(arg)
                    if not self.eat_symbol(","):
                        break
                self.expect_symbol(")")
            annotations.append({"name": name, "args": args, "line": at.line, "col": at.col})
        return annotations

    def parse_item(self):
        annotations = self.parse_annotations()
        if self.at_keyword("fn"):
            return self.parse_fn(annotations)
        if annotations:
            raise OndraError("annotations must come before a fn", self.cur.line, self.cur.col)
        return self.parse_statement()

    def parse_type(self):
        tok = self.cur
        if tok.kind != "IDENT":
            raise OndraError(f"expected a type, got {tok.value!r}", tok.line, tok.col)
        name = self.advance().value
        if self.eat_symbol("["):
            inner = [self.parse_type()]
            while self.eat_symbol(","):
                inner.append(self.parse_type())
            self.expect_symbol("]")
            return f"{name}[{', '.join(inner)}]"
        return name

    def parse_fn(self, annotations):
        start = self.advance()  # fn
        name = self.expect_ident("a function name").value
        self.expect_symbol("(")
        params = []
        while not self.at_symbol(")"):
            p = self.expect_ident("a parameter name")
            ptype = None
            if self.eat_symbol(":"):
                ptype = self.parse_type()
            default = None
            if self.eat_symbol("="):
                default = self.parse_expr()
            params.append({"name": p.value, "type": ptype, "default": default})
            if not self.eat_symbol(","):
                break
        self.expect_symbol(")")
        return_type = None
        if self.eat_symbol("->"):
            return_type = self.parse_type()
        body = self.parse_block()
        return Node("Fn", start.line, start.col, name=name, params=params,
                    return_type=return_type, body=body, annotations=annotations)

    def parse_block(self):
        start = self.cur
        self.expect_symbol("{")
        stmts = []
        while not self.at_symbol("}"):
            if self.cur.kind == "EOF":
                raise OndraError("unterminated block", start.line, start.col)
            if self.eat_symbol(";"):
                continue
            stmts.append(self.parse_item())
        self.expect_symbol("}")
        return stmts

    def parse_statement(self):
        tok = self.cur
        if self.at_keyword("let"):
            self.advance()
            name = self.expect_ident("a variable name").value
            vtype = None
            if self.eat_symbol(":"):
                vtype = self.parse_type()
            self.expect_symbol("=")
            value = self.parse_expr()
            self.eat_symbol(";")
            return Node("Let", tok.line, tok.col, name=name, vtype=vtype, value=value)
        if self.at_keyword("return"):
            self.advance()
            value = None
            if not self.at_symbol("}") and not self.at_symbol(";") and self.cur.kind != "EOF":
                value = self.parse_expr()
            self.eat_symbol(";")
            return Node("Return", tok.line, tok.col, value=value)
        if self.at_keyword("if"):
            self.advance()
            cond = self.parse_expr()
            then = self.parse_block()
            otherwise = []
            if self.at_keyword("else"):
                self.advance()
                if self.at_keyword("if"):
                    otherwise = [self.parse_statement()]
                else:
                    otherwise = self.parse_block()
            return Node("If", tok.line, tok.col, cond=cond, then=then, otherwise=otherwise)
        if self.at_keyword("while"):
            self.advance()
            cond = self.parse_expr()
            body = self.parse_block()
            return Node("While", tok.line, tok.col, cond=cond, body=body)
        if self.at_keyword("for"):
            self.advance()
            var = self.expect_ident("a loop variable").value
            if not self.at_keyword("in"):
                raise OndraError("expected 'in' in for loop", self.cur.line, self.cur.col)
            self.advance()
            iterable = self.parse_expr()
            body = self.parse_block()
            return Node("For", tok.line, tok.col, var=var, iterable=iterable, body=body)
        expr = self.parse_expr()
        if self.cur.kind == "SYMBOL" and self.cur.value in ("=", "+=", "-=", "*=", "/="):
            op = self.advance().value
            if expr.kind not in ("Var", "Index", "Field"):
                raise OndraError("invalid assignment target", expr.line, expr.col)
            value = self.parse_expr()
            self.eat_symbol(";")
            return Node("Assign", tok.line, tok.col, target=expr, op=op, value=value)
        self.eat_symbol(";")
        return Node("ExprStmt", tok.line, tok.col, value=expr)

    # expressions, lowest to highest precedence
    def parse_expr(self):
        if self._lambda_ahead():
            return self.parse_lambda()
        left = self.parse_or()
        while self.at_symbol("|>"):
            op = self.advance()
            name_tok = self.expect_ident("a function name after |>")
            args = [left]
            if self.eat_symbol("("):
                args += self.parse_args()
            left = Node("Call", op.line, op.col,
                        func=Node("Var", name_tok.line, name_tok.col, name=name_tok.value),
                        args=args)
        return left

    def _lambda_ahead(self):
        if self.cur.kind == "IDENT" and self.peek().value == "=>":
            return True
        if not self.at_symbol("("):
            return False
        i = self.pos + 1
        if self.tokens[i].value == ")":
            return self.tokens[i + 1].value == "=>"
        while True:
            if self.tokens[i].kind != "IDENT":
                return False
            i += 1
            if self.tokens[i].value == ",":
                i += 1
                continue
            if self.tokens[i].value == ")":
                return self.tokens[i + 1].value == "=>"
            return False

    def parse_lambda(self):
        start = self.cur
        params = []
        if self.at_symbol("("):
            self.advance()
            while not self.at_symbol(")"):
                params.append(self.expect_ident("a parameter name").value)
                if not self.eat_symbol(","):
                    break
            self.expect_symbol(")")
        else:
            params.append(self.expect_ident("a parameter name").value)
        self.expect_symbol("=>")
        body = self.parse_expr()
        return Node("Lambda", start.line, start.col, params=params, body=body)

    def parse_or(self):
        left = self.parse_and()
        while self.at_keyword("or") or self.at_symbol("||"):
            op = self.advance()
            left = Node("Binary", op.line, op.col, op="or", left=left, right=self.parse_and())
        return left

    def parse_and(self):
        left = self.parse_equality()
        while self.at_keyword("and") or self.at_symbol("&&"):
            op = self.advance()
            left = Node("Binary", op.line, op.col, op="and", left=left, right=self.parse_equality())
        return left

    def _binary_level(self, sub, ops):
        left = sub()
        while self.cur.kind == "SYMBOL" and self.cur.value in ops:
            op = self.advance()
            left = Node("Binary", op.line, op.col, op=op.value, left=left, right=sub())
        return left

    def parse_equality(self):
        return self._binary_level(self.parse_comparison, ("==", "!="))

    def parse_comparison(self):
        return self._binary_level(self.parse_additive, ("<", "<=", ">", ">="))

    def parse_additive(self):
        return self._binary_level(self.parse_multiplicative, ("+", "-"))

    def parse_multiplicative(self):
        return self._binary_level(self.parse_unary, ("*", "/", "%"))

    def parse_unary(self):
        tok = self.cur
        if self.at_symbol("-") or self.at_symbol("!") or self.at_keyword("not"):
            self.advance()
            op = "not" if tok.value in ("!", "not") else "-"
            return Node("Unary", tok.line, tok.col, op=op, value=self.parse_unary())
        return self.parse_postfix()

    def parse_args(self):
        args = []
        while not self.at_symbol(")"):
            args.append(self.parse_expr())
            if not self.eat_symbol(","):
                break
        self.expect_symbol(")")
        return args

    def parse_postfix(self):
        expr = self.parse_primary()
        while True:
            tok = self.cur
            if self.at_symbol("("):
                self.advance()
                expr = Node("Call", tok.line, tok.col, func=expr, args=self.parse_args())
            elif self.at_symbol("["):
                self.advance()
                index = self.parse_expr()
                self.expect_symbol("]")
                expr = Node("Index", tok.line, tok.col, target=expr, index=index)
            elif self.at_symbol("."):
                self.advance()
                field = self.expect_ident("a field name").value
                expr = Node("Field", tok.line, tok.col, target=expr, field=field)
            else:
                return expr

    def parse_primary(self):
        tok = self.cur
        if tok.kind == "NUMBER":
            self.advance()
            return Node("Literal", tok.line, tok.col, value=tok.value)
        if tok.kind == "STRING":
            self.advance()
            return Node("Literal", tok.line, tok.col, value=tok.value)
        if self.at_keyword("true") or self.at_keyword("false"):
            self.advance()
            return Node("Literal", tok.line, tok.col, value=(tok.value == "true"))
        if self.at_keyword("none"):
            self.advance()
            return Node("Literal", tok.line, tok.col, value=None)
        if tok.kind == "IDENT" and tok.value not in KEYWORDS:
            self.advance()
            return Node("Var", tok.line, tok.col, name=tok.value)
        if self.eat_symbol("("):
            expr = self.parse_expr()
            self.expect_symbol(")")
            return expr
        if self.at_symbol("["):
            self.advance()
            items = []
            while not self.at_symbol("]"):
                items.append(self.parse_expr())
                if not self.eat_symbol(","):
                    break
            self.expect_symbol("]")
            return Node("ListLit", tok.line, tok.col, items=items)
        if self.at_symbol("{"):
            self.advance()
            fields = []
            while not self.at_symbol("}"):
                key_tok = self.cur
                if key_tok.kind == "IDENT":
                    key = self.advance().value
                elif key_tok.kind == "STRING":
                    key = self.advance().value
                else:
                    raise OndraError("expected a field name in record", key_tok.line, key_tok.col)
                self.expect_symbol(":")
                fields.append((key, self.parse_expr()))
                if not self.eat_symbol(","):
                    break
            self.expect_symbol("}")
            return Node("RecordLit", tok.line, tok.col, fields=fields)
        raise OndraError(f"unexpected {tok.value!r}", tok.line, tok.col)


def parse(source):
    return Parser(lex(source)).parse_program()


# ---------------------------------------------------------------- checker

def fn_profile(fn):
    for ann in fn.annotations:
        if ann["name"] == "profile":
            if len(ann["args"]) != 1 or ann["args"][0] not in PROFILES:
                raise OndraError(
                    f"@profile must be one of {sorted(PROFILES)}", ann["line"], ann["col"])
            return ann["args"][0]
    return "script"


def fn_capabilities(fn):
    caps = set()
    for ann in fn.annotations:
        if ann["name"] == "cap":
            caps.update(ann["args"])
        elif ann["name"] not in ("profile", "no_alloc"):
            caps.add(ann["name"])  # e.g. @io, @db.read
    return caps


def fn_no_alloc(fn):
    return any(ann["name"] == "no_alloc" for ann in fn.annotations)


def check_program(items):
    """Profile, capability and @no_alloc checks. Returns summary lines."""
    functions = {}
    for item in items:
        if item.kind == "Fn":
            if item.name in functions:
                raise OndraError(f"duplicate function {item.name!r}", item.line, item.col)
            functions[item.name] = item

    summary = []
    for fn in functions.values():
        profile, caps = fn_profile(fn), fn_capabilities(fn)
        if profile in ("app", "system"):
            for param in fn.params:
                if not param["type"]:
                    raise OndraError(
                        f"{profile} profile: parameter {param['name']!r} of {fn.name}() needs a type",
                        fn.line, fn.col)
            if not fn.return_type:
                raise OndraError(
                    f"{profile} profile: {fn.name}() needs a return type", fn.line, fn.col)

        for node in walk(fn.body):
            if node.kind != "Call" or node.func.kind != "Var":
                continue
            callee = node.func.name
            if fn_no_alloc(fn):
                if callee in ALLOCATING_BUILTINS:
                    raise OndraError(
                        f"@no_alloc: {callee}() allocates, not allowed in {fn.name}()",
                        node.line, node.col)
            if profile != "script":
                needed = EFFECTFUL_BUILTINS.get(callee)
                if needed and needed not in caps:
                    raise OndraError(
                        f"{fn.name}() uses {callee}() but does not declare @cap({needed})",
                        node.line, node.col)
                if callee in functions:
                    missing = fn_capabilities(functions[callee]) - caps
                    if missing:
                        raise OndraError(
                            f"{fn.name}() calls {callee}() which needs "
                            f"@cap({', '.join(sorted(missing))}) - declare it here too",
                            node.line, node.col)
        if fn_no_alloc(fn):
            for node in walk(fn.body):
                if node.kind in ("ListLit", "RecordLit"):
                    raise OndraError(
                        f"@no_alloc: literal in {fn.name}() allocates", node.line, node.col)
        cap_text = f" caps={','.join(sorted(caps))}" if caps else ""
        alloc_text = " no_alloc" if fn_no_alloc(fn) else ""
        summary.append(f"{fn.name}(): profile={profile}{cap_text}{alloc_text}")
    return summary


# ---------------------------------------------------------------- interpreter

class Env:
    def __init__(self, parent=None):
        self.vars, self.parent = {}, parent

    def get(self, name, node):
        env = self
        while env is not None:
            if name in env.vars:
                return env.vars[name]
            env = env.parent
        raise OndraError(f"unknown name {name!r}", node.line, node.col)

    def set_existing(self, name, value, node):
        env = self
        while env is not None:
            if name in env.vars:
                env.vars[name] = value
                return
            env = env.parent
        raise OndraError(f"cannot assign to undeclared {name!r} (use let first)",
                         node.line, node.col)


class OndraFunction:
    def __init__(self, node, closure):
        self.node, self.closure = node, closure
        self.name = node.name


class OndraLambda:
    def __init__(self, params, body, closure):
        self.params, self.body, self.closure = params, body, closure


class _Sentinel:
    def __init__(self, name):
        self.name = name

    def __repr__(self):
        return self.name


ASC, DESC = _Sentinel("asc"), _Sentinel("desc")


def truthy(value):
    return value not in (None, False, 0, 0.0, "", [])


def format_value(value):
    if value is None:
        return "none"
    if value is True:
        return "true"
    if value is False:
        return "false"
    if isinstance(value, str):
        return value
    if isinstance(value, list):
        return "[" + ", ".join(format_value(v) if not isinstance(v, str)
                                else f'"{v}"' for v in value) + "]"
    if isinstance(value, dict):
        inner = ", ".join(
            f"{k}: " + (f'"{v}"' if isinstance(v, str) else format_value(v))
            for k, v in value.items())
        return "{" + inner + "}"
    return str(value)


def type_name(value):
    if value is None:
        return "none"
    if isinstance(value, bool):
        return "bool"
    if isinstance(value, int):
        return "int"
    if isinstance(value, float):
        return "float"
    if isinstance(value, str):
        return "str"
    if isinstance(value, list):
        return "list"
    if isinstance(value, dict):
        return "record"
    return type(value).__name__


def check_type(value, type_str, what, node):
    """Gradual runtime check for annotated values. Custom types = records."""
    if type_str is None or type_str == "any":
        return
    if "[" in type_str:
        base, inner = type_str[:-1].split("[", 1)
        inners = [t.strip() for t in inner.split(",")]
        if base == "list":
            if not isinstance(value, list):
                raise OndraError(f"{what}: expected {type_str}, got {type_name(value)}",
                                 node.line, node.col)
            for item in value:
                check_type(item, inners[0], what, node)
            return
        if base == "Result":
            if not (isinstance(value, dict) and "ok" in value):
                raise OndraError(f"{what}: expected {type_str}, got {type_name(value)}",
                                 node.line, node.col)
            return
        return  # other generic types are not checked in v0.1
    ok = {
        "int": isinstance(value, int) and not isinstance(value, bool),
        "float": (isinstance(value, (int, float)) and not isinstance(value, bool)),
        "str": isinstance(value, str),
        "bool": isinstance(value, bool),
        "list": isinstance(value, list),
        "record": isinstance(value, dict),
        "none": value is None,
        "Bytes": isinstance(value, (bytes, bytearray)) or
                 (isinstance(value, list) and all(isinstance(v, int) for v in value)),
    }.get(type_str)
    if ok is None:  # custom type name, e.g. User
        ok = isinstance(value, dict)
    if not ok:
        raise OndraError(f"{what}: expected {type_str}, got {type_name(value)}",
                         node.line, node.col)


class Interpreter:
    def __init__(self, output=None):
        self.output = output  # list to capture print(), or None for stdout
        self.globals = Env()
        self.globals.vars.update({"asc": ASC, "desc": DESC})
        for name, fn in BUILTINS.items():
            self.globals.vars[name] = ("builtin", name, fn)

    def run(self, items):
        functions = [i for i in items if i.kind == "Fn"]
        for fn in functions:
            self.globals.vars[fn.name] = OndraFunction(fn, self.globals)
        for item in items:
            if item.kind != "Fn":
                self.exec_stmt(item, self.globals)
        main = self.globals.vars.get("main")
        if isinstance(main, OndraFunction):
            self.call(main, [], main.node)

    def exec_block(self, stmts, env):
        for stmt in stmts:
            self.exec_stmt(stmt, env)

    def exec_stmt(self, node, env):
        kind = node.kind
        if kind == "Fn":
            env.vars[node.name] = OndraFunction(node, env)
        elif kind == "Let":
            value = self.eval(node.value, env)
            check_type(value, node.vtype, f"variable {node.name!r}", node)
            env.vars[node.name] = value
        elif kind == "Return":
            raise ReturnSignal(self.eval(node.value, env) if node.value else None)
        elif kind == "If":
            branch = node.then if truthy(self.eval(node.cond, env)) else node.otherwise
            self.exec_block(branch, Env(env))
        elif kind == "While":
            count = 0
            while truthy(self.eval(node.cond, env)):
                self.exec_block(node.body, Env(env))
                count += 1
                if count > 1_000_000:
                    raise OndraError("while loop ran over 1,000,000 times (stopped)",
                                     node.line, node.col)
        elif kind == "For":
            iterable = self.eval(node.iterable, env)
            if not isinstance(iterable, (list, str)):
                raise OndraError(f"for loop needs a list, got {type_name(iterable)}",
                                 node.line, node.col)
            for item in iterable:
                child = Env(env)
                child.vars[node.var] = item
                self.exec_block(node.body, child)
        elif kind == "Assign":
            value = self.eval(node.value, env)
            if node.op != "=":
                current = self.eval(node.target, env)
                value = self.binary(node.op[0], current, value, node)
            self.assign(node.target, value, env)
        elif kind == "ExprStmt":
            self.eval(node.value, env)
        else:
            raise OndraError(f"cannot execute {kind}", node.line, node.col)

    def assign(self, target, value, env):
        if target.kind == "Var":
            env.set_existing(target.name, value, target)
        elif target.kind == "Index":
            container = self.eval(target.target, env)
            index = self.eval(target.index, env)
            try:
                container[index] = value
            except Exception as exc:
                raise OndraError(f"cannot assign index: {exc}", target.line, target.col)
        elif target.kind == "Field":
            container = self.eval(target.target, env)
            if not isinstance(container, dict):
                raise OndraError("field assignment needs a record", target.line, target.col)
            container[target.field] = value

    def binary(self, op, left, right, node):
        try:
            if op == "+":
                if isinstance(left, str) or isinstance(right, str):
                    return format_value(left) + format_value(right)
                return left + right
            if op == "-":
                return left - right
            if op == "*":
                return left * right
            if op == "/":
                return left / right
            if op == "%":
                return left % right
            if op == "==":
                return left == right
            if op == "!=":
                return left != right
            if op == "<":
                return left < right
            if op == "<=":
                return left <= right
            if op == ">":
                return left > right
            if op == ">=":
                return left >= right
        except OndraError:
            raise
        except Exception as exc:
            raise OndraError(
                f"cannot do {type_name(left)} {op} {type_name(right)}: {exc}",
                node.line, node.col)
        raise OndraError(f"unknown operator {op}", node.line, node.col)

    def eval(self, node, env):
        kind = node.kind
        if kind == "Literal":
            return node.value
        if kind == "Var":
            return env.get(node.name, node)
        if kind == "ListLit":
            return [self.eval(item, env) for item in node.items]
        if kind == "RecordLit":
            return {key: self.eval(value, env) for key, value in node.fields}
        if kind == "Lambda":
            return OndraLambda(node.params, node.body, env)
        if kind == "Unary":
            value = self.eval(node.value, env)
            return (not truthy(value)) if node.op == "not" else -value
        if kind == "Binary":
            if node.op == "and":
                left = self.eval(node.left, env)
                return self.eval(node.right, env) if truthy(left) else left
            if node.op == "or":
                left = self.eval(node.left, env)
                return left if truthy(left) else self.eval(node.right, env)
            return self.binary(node.op, self.eval(node.left, env),
                               self.eval(node.right, env), node)
        if kind == "Field":
            target = self.eval(node.target, env)
            if isinstance(target, dict) and node.field in target:
                return target[node.field]
            raise OndraError(f"no field {node.field!r} on {type_name(target)}",
                             node.line, node.col)
        if kind == "Index":
            target = self.eval(node.target, env)
            index = self.eval(node.index, env)
            try:
                return target[index]
            except Exception as exc:
                raise OndraError(f"cannot index: {exc}", node.line, node.col)
        if kind == "Call":
            callee = self.eval(node.func, env)
            args = [self.eval(arg, env) for arg in node.args]
            return self.call(callee, args, node)
        raise OndraError(f"cannot evaluate {kind}", node.line, node.col)

    def call(self, callee, args, node):
        if isinstance(callee, tuple) and callee[0] == "builtin":
            return callee[2](self, args, node)
        if isinstance(callee, OndraLambda):
            if len(args) != len(callee.params):
                raise OndraError(
                    f"lambda takes {len(callee.params)} arguments, got {len(args)}",
                    node.line, node.col)
            env = Env(callee.closure)
            env.vars.update(zip(callee.params, args))
            return self.eval(callee.body, env)
        if isinstance(callee, OndraFunction):
            fn = callee.node
            required = sum(1 for p in fn.params if p["default"] is None)
            if not required <= len(args) <= len(fn.params):
                raise OndraError(
                    f"{fn.name}() takes {required}-{len(fn.params)} arguments, got {len(args)}",
                    node.line, node.col)
            env = Env(callee.closure)
            for i, param in enumerate(fn.params):
                if i < len(args):
                    value = args[i]
                else:
                    value = self.eval(param["default"], callee.closure)
                check_type(value, param["type"],
                           f"argument {param['name']!r} of {fn.name}()", node)
                env.vars[param["name"]] = value
            try:
                self.exec_block(fn.body, env)
                result = None
            except ReturnSignal as ret:
                result = ret.value
            check_type(result, fn.return_type, f"return value of {fn.name}()", node)
            return result
        raise OndraError(f"{type_name(callee)} is not callable", node.line, node.col)


# ---------------------------------------------------------------- builtins

def _need(args, count, name, node):
    if len(args) != count:
        raise OndraError(f"{name}() takes {count} arguments, got {len(args)}",
                         node.line, node.col)


def _builtin_print(interp, args, node):
    text = " ".join(format_value(a) for a in args)
    if interp.output is not None:
        interp.output.append(text)
    else:
        print(text)
    return None


def _builtin_filter(interp, args, node):
    _need(args, 2, "filter", node)
    return [x for x in args[0] if truthy(interp.call(args[1], [x], node))]


def _builtin_map(interp, args, node):
    _need(args, 2, "map", node)
    return [interp.call(args[1], [x], node) for x in args[0]]


def _builtin_sort_by(interp, args, node):
    if len(args) not in (2, 3):
        raise OndraError("sort_by() takes 2 or 3 arguments", node.line, node.col)
    reverse = len(args) == 3 and (args[2] is DESC or args[2] is True)
    return sorted(args[0], key=lambda x: interp.call(args[1], [x], node), reverse=reverse)


def _builtin_assert(interp, args, node):
    if not args or not truthy(args[0]):
        message = format_value(args[1]) if len(args) > 1 else "assertion failed"
        raise OndraError(message, node.line, node.col)
    return None


def _builtin_pop(interp, args, node):
    _need(args, 1, "pop", node)
    if not isinstance(args[0], list):
        raise OndraError("pop() needs a list first", node.line, node.col)
    if not args[0]:
        raise OndraError("list index out of range", node.line, node.col)
    return args[0].pop()


def _builtin_remove(interp, args, node):
    _need(args, 2, "remove", node)
    if not isinstance(args[0], list):
        raise OndraError("remove() needs a list first", node.line, node.col)
    if type(args[1]) is not int:
        raise OndraError("remove() needs an int index", node.line, node.col)
    if not 0 <= args[1] < len(args[0]):
        raise OndraError("list index out of range", node.line, node.col)
    return args[0].pop(args[1])


BUILTINS = {
    "print": _builtin_print,
    "len": lambda i, a, n: (_need(a, 1, "len", n), len(a[0]))[1],
    "filter": _builtin_filter,
    "map": _builtin_map,
    "sort_by": _builtin_sort_by,
    "take": lambda i, a, n: (_need(a, 2, "take", n), list(a[0])[:a[1]])[1],
    "sum": lambda i, a, n: (_need(a, 1, "sum", n), sum(a[0]))[1],
    "min": lambda i, a, n: (_need(a, 1, "min", n), min(a[0]))[1],
    "max": lambda i, a, n: (_need(a, 1, "max", n), max(a[0]))[1],
    "range": lambda i, a, n: list(range(*a)),
    "push": lambda i, a, n: (_need(a, 2, "push", n), a[0].append(a[1]), None)[2],
    "pop": _builtin_pop,
    "remove": _builtin_remove,
    "keys": lambda i, a, n: (_need(a, 1, "keys", n), list(a[0].keys()))[1],
    "values": lambda i, a, n: (_need(a, 1, "values", n), list(a[0].values()))[1],
    "contains": lambda i, a, n: (_need(a, 2, "contains", n), a[1] in a[0])[1],
    "str": lambda i, a, n: (_need(a, 1, "str", n), format_value(a[0]))[1],
    "int": lambda i, a, n: (_need(a, 1, "int", n), int(a[0]))[1],
    "float": lambda i, a, n: (_need(a, 1, "float", n), float(a[0]))[1],
    "abs": lambda i, a, n: (_need(a, 1, "abs", n), abs(a[0]))[1],
    "type_of": lambda i, a, n: (_need(a, 1, "type_of", n), type_name(a[0]))[1],
    "ok": lambda i, a, n: {"ok": True, "value": a[0] if a else None},
    "err": lambda i, a, n: {"ok": False, "error": a[0] if a else None},
    "is_ok": lambda i, a, n: bool(isinstance(a[0], dict) and a[0].get("ok")),
    "unwrap": lambda i, a, n: a[0]["value"] if a[0].get("ok") else (_ for _ in ()).throw(
        OndraError(f"unwrap on err: {format_value(a[0].get('error'))}", n.line, n.col)),
    "assert": _builtin_assert,
}


# ---------------------------------------------------------------- public API + CLI

def check_source(source):
    return check_program(parse(source))


def run_source(source, output=None):
    items = parse(source)
    check_program(items)
    Interpreter(output=output).run(items)
    return output


def main(argv=None):
    parser = argparse.ArgumentParser(prog="ondra", description="Ondra prototype interpreter")
    parser.add_argument("--version", action="version", version=f"ondra {__version__}")
    sub = parser.add_subparsers(dest="command", required=True)
    for command in ("run", "check"):
        p = sub.add_parser(command)
        p.add_argument("file", help="a .ondra file")
    args = parser.parse_args(argv)

    try:
        with open(args.file, encoding="utf-8") as fh:
            source = fh.read()
    except OSError as exc:
        print(f"error: cannot read {args.file}: {exc.strerror}", file=sys.stderr)
        return 1
    try:
        if args.command == "check":
            for line in check_source(source):
                print(line)
            print("check ok")
        else:
            run_source(source)
    except OndraError as exc:
        print(f"error: {args.file}:{exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
