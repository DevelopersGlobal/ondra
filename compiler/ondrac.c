/*
 * ondrac - the Ondra compiler, v0.5.0 (tiny native subset)
 *
 * Pipeline:  source -> lexer -> parser -> checker -> LLVM IR -> clang -O2
 *            -> native executable
 *
 * The compiler itself is one C file with no dependencies beyond libc.
 * It does not need Python at build time or run time. The Python
 * interpreter in reference/ is only a bootstrap oracle for language
 * features that the native subset does not cover yet (lists, records,
 * pipelines). Long term, this frontend should be rewritten in Ondra
 * itself (self-hosting), the way the Rust and Go compilers are.
 *
 * Native subset today: int/str/bool/none/list[...], functions, let, assignment,
 * if/else, while, for-in-range, break/continue, recursion, print, string
 * concatenation, test blocks with assert, and the profile/capability/
 * @no_alloc checks (followed through every call). Function boundaries must be
 * typed (a native compiler needs that); locals are inferred.
 */

#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE  /* mkdtemp on macOS */

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define ONDRA_VERSION "0.5.0"

/* ------------------------------------------------------------------ util */

static void die(const char *fmt, ...) __attribute__((noreturn));
static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "error: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

static void die_at(int line, int col, const char *fmt, ...) __attribute__((noreturn));
static void die_at(int line, int col, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "error: %d:%d: ", line, col);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) die("out of memory");
    return q;
}

static char *xstrndup(const char *s, size_t n) {
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

static char *xasprintf(const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *buf = xmalloc((size_t)n + 1);
    vsnprintf(buf, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return buf;
}

/* ------------------------------------------------------------------ types */

/* A type is a small number. list[T] types are added on demand after TY_LIST. */
typedef int Type;
enum { TY_UNKNOWN, TY_INT, TY_STR, TY_BOOL, TY_NONE, TY_LIST };
typedef enum { PR_SCRIPT, PR_APP, PR_SYSTEM } Profile;

static Type *list_elems = NULL;  /* element type of list type TY_LIST + i */
static int nlist_types = 0;

static bool is_list(Type t) { return t >= TY_LIST; }
static Type elem_type(Type t) { return list_elems[t - TY_LIST]; }
/* Strings and lists live on the heap and are reference counted. */
static bool is_managed(Type t) { return t == TY_STR || is_list(t); }

static Type list_of(Type elem) {
    for (int i = 0; i < nlist_types; i++)
        if (list_elems[i] == elem) return TY_LIST + i;
    list_elems = xrealloc(list_elems, (size_t)(nlist_types + 1) * sizeof(Type));
    list_elems[nlist_types] = elem;
    return TY_LIST + nlist_types++;
}

static const char *type_name(Type t) {
    if (is_list(t)) return xasprintf("list[%s]", type_name(elem_type(t)));
    switch (t) {
        case TY_INT: return "int";
        case TY_STR: return "str";
        case TY_BOOL: return "bool";
        case TY_NONE: return "none";
        default: return "unknown";
    }
}

static const char *llvm_type(Type t) {
    if (is_list(t)) return "ptr";
    switch (t) {
        case TY_INT: return "i64";
        case TY_STR: return "ptr";
        case TY_BOOL: return "i1";
        default: return "void";
    }
}

static const char *profile_name(Profile p) {
    switch (p) {
        case PR_APP: return "app";
        case PR_SYSTEM: return "system";
        default: return "script";
    }
}

/* ------------------------------------------------------------------ lexer */

typedef enum { TK_EOF, TK_IDENT, TK_INT, TK_STR, TK_SYM, TK_COMMENT } TokenKind;
static bool keep_comments = false;

typedef struct {
    TokenKind kind;
    char *text;
    long long ival;
    int line, col;
} Token;

static Token *tokens = NULL;
static int ntokens = 0, captokens = 0;

static void push_token(TokenKind kind, char *text, long long ival, int line, int col) {
    if (ntokens == captokens) {
        captokens = captokens ? captokens * 2 : 256;
        tokens = xrealloc(tokens, (size_t)captokens * sizeof(Token));
    }
    tokens[ntokens++] = (Token){kind, text, ival, line, col};
}

static const char *MULTI_SYMS[] = {
    "|>", "=>", "->", "==", "!=", "<=", ">=", "+=", "-=", "*=", "/=", "%=", "&&", "||", NULL
};

static void lex(const char *src) {
    int i = 0, line = 1, col = 1;
    int n = (int)strlen(src);
    while (i < n) {
        char ch = src[i];
        if (ch == ' ' || ch == '\t' || ch == '\r') { i++; col++; continue; }
        if (ch == '\n') { i++; line++; col = 1; continue; }
        if (ch == '/' && i + 1 < n && src[i + 1] == '/') {
            int start = i, start_col = col;
            while (i < n && src[i] != '\n') { i++; col++; }
            if (keep_comments)
                push_token(TK_COMMENT, xstrndup(src + start, (size_t)(i - start)),
                           0, line, start_col);
            continue;
        }
        int start_col = col;
        if (isalpha((unsigned char)ch) || ch == '_') {
            int j = i;
            while (j < n && (isalnum((unsigned char)src[j]) || src[j] == '_')) j++;
            push_token(TK_IDENT, xstrndup(src + i, (size_t)(j - i)), 0, line, start_col);
            col += j - i; i = j;
            continue;
        }
        if (isdigit((unsigned char)ch)) {
            int j = i;
            while (j < n && (isdigit((unsigned char)src[j]) || src[j] == '_')) j++;
            char *text = xstrndup(src + i, (size_t)(j - i));
            /* strip underscores for strtoll */
            char *clean = xmalloc(strlen(text) + 1);
            int k = 0;
            for (int m = 0; text[m]; m++) if (text[m] != '_') clean[k++] = text[m];
            clean[k] = '\0';
            errno = 0;
            long long value = strtoll(clean, NULL, 10);
            if (errno == ERANGE)
                die_at(line, start_col, "%s does not fit in a 64-bit int", text);
            push_token(TK_INT, text, value, line, start_col);
            free(clean);
            col += j - i; i = j;
            continue;
        }
        if (ch == '"') {
            int j = i + 1;
            size_t cap = 32, len = 0;
            char *out = xmalloc(cap);
            while (j < n && src[j] != '"') {
                char c = src[j];
                if (c == '\n') die_at(line, start_col, "unterminated string");
                if (c == '\\' && j + 1 < n) {
                    j++;
                    switch (src[j]) {
                        case 'n': c = '\n'; break;
                        case 't': c = '\t'; break;
                        case 'r': c = '\r'; break;
                        case '"': c = '"'; break;
                        case '\\': c = '\\'; break;
                        case '\n': die_at(line, start_col, "unterminated string");
                        default: die_at(line, start_col + j - i - 1, "unknown escape '\\%c'", src[j]);
                    }
                }
                if (len + 1 >= cap) { cap *= 2; out = xrealloc(out, cap); }
                out[len++] = c;
                j++;
            }
            if (j >= n) die_at(line, start_col, "unterminated string");
            out[len] = '\0';
            push_token(TK_STR, out, 0, line, start_col);
            col += (j + 1) - i; i = j + 1;
            continue;
        }
        bool matched = false;
        for (int m = 0; MULTI_SYMS[m]; m++) {
            size_t len = strlen(MULTI_SYMS[m]);
            if (strncmp(src + i, MULTI_SYMS[m], len) == 0) {
                push_token(TK_SYM, xstrdup(MULTI_SYMS[m]), 0, line, start_col);
                i += (int)len; col += (int)len;
                matched = true;
                break;
            }
        }
        if (matched) continue;
        if (strchr("(){}[],:;+-*/%=<>!@.", ch)) {
            push_token(TK_SYM, xstrndup(src + i, 1), 0, line, start_col);
            i++; col++;
            continue;
        }
        die_at(line, col, "unexpected character '%c'", ch);
    }
    push_token(TK_EOF, xstrdup(""), 0, line, col);
}

/* ------------------------------------------------------------------ AST */

typedef enum {
    ND_FN, ND_PARAM, ND_BLOCK, ND_LET, ND_ASSIGN, ND_RETURN, ND_IF, ND_WHILE,
    ND_FOR, ND_BREAK, ND_CONTINUE, ND_ASSERT,
    ND_EXPR, ND_CALL, ND_VAR, ND_INT, ND_STR, ND_BOOL, ND_BINARY, ND_UNARY,
    ND_LIST, ND_INDEX
} NodeKind;

typedef struct Node {
    NodeKind kind;
    int line, col;
    char *name;          /* fn/var/param/call name */
    char *str;           /* string literal */
    long long ival;      /* int/bool literal */
    char op[4];          /* operator */
    Type type;           /* checked type / param type / fn return type */
    Type declared;       /* let annotation */
    Profile profile;     /* fn only */
    bool cap_io;         /* fn only */
    bool no_alloc;       /* fn only */
    bool exported;       /* fn only: callable from the web page (@export) */
    bool is_test;        /* fn only: a test "..." { } block; str = its title */
    int sym;             /* resolved local index / string literal id */
    struct Node *a, *b, *c;  /* children (meaning per kind) */
    struct Node *next;       /* sibling list */
} Node;

static Node *new_node(NodeKind kind, int line, int col) {
    Node *nd = xmalloc(sizeof(Node));
    memset(nd, 0, sizeof(Node));
    nd->kind = kind;
    nd->line = line;
    nd->col = col;
    nd->type = TY_UNKNOWN;
    nd->declared = TY_UNKNOWN;
    nd->profile = PR_SCRIPT;
    nd->sym = -1;
    return nd;
}

static Node *list_append(Node *head, Node *item) {
    if (!head) return item;
    Node *cur = head;
    while (cur->next) cur = cur->next;
    cur->next = item;
    return head;
}

/* ------------------------------------------------------------------ parser */

static int pos = 0;

static Token *cur(void) { return &tokens[pos]; }

static bool at_sym(const char *s) {
    return cur()->kind == TK_SYM && strcmp(cur()->text, s) == 0;
}

static bool at_kw(const char *s) {
    return cur()->kind == TK_IDENT && strcmp(cur()->text, s) == 0;
}

static Token *advance(void) {
    Token *t = cur();
    if (t->kind != TK_EOF) pos++;
    return t;
}

static bool eat_sym(const char *s) {
    if (at_sym(s)) { advance(); return true; }
    return false;
}

static void expect_sym(const char *s) {
    if (!eat_sym(s))
        die_at(cur()->line, cur()->col, "expected '%s', got '%s'", s, cur()->text);
}

static bool is_keyword(const char *s) {
    static const char *kws[] = {
        "fn", "let", "return", "if", "else", "while", "for", "in",
        "true", "false", "none", "and", "or", "not",
        "break", "continue", "assert", NULL
    };
    for (int i = 0; kws[i]; i++) if (strcmp(s, kws[i]) == 0) return true;
    return false;
}

static Token *expect_ident(const char *what) {
    if (cur()->kind != TK_IDENT || is_keyword(cur()->text))
        die_at(cur()->line, cur()->col, "expected %s, got '%s'", what, cur()->text);
    return advance();
}

static Node *parse_expr(void);
static Node *parse_block(void);

static Type parse_type(void) {
    Token *t = cur();
    if (t->kind != TK_IDENT)
        die_at(t->line, t->col, "expected a type, got '%s'", t->text);
    advance();
    if (strcmp(t->text, "list") == 0) {
        expect_sym("[");
        Token *inner = cur();
        Type elem = parse_type();
        if (elem == TY_NONE) die_at(inner->line, inner->col, "a list cannot hold none");
        expect_sym("]");
        return list_of(elem);
    }
    if (strcmp(t->text, "int") == 0) return TY_INT;
    if (strcmp(t->text, "str") == 0) return TY_STR;
    if (strcmp(t->text, "bool") == 0) return TY_BOOL;
    if (strcmp(t->text, "none") == 0) return TY_NONE;
    die_at(t->line, t->col, "unknown type '%s' (int, str, bool, none or list[...])", t->text);
}

/* annotations before a fn: @profile(app) @cap(io) @no_alloc @io */
static void parse_annotations(Node *fn) {
    while (at_sym("@")) {
        advance();
        char *name = xstrdup(expect_ident("an annotation name")->text);
        while (eat_sym(".")) {
            char *part = expect_ident("an annotation name")->text;
            char *joined = xasprintf("%s.%s", name, part);
            free(name);
            name = joined;
        }
        char *args[8];
        int nargs = 0;
        if (eat_sym("(")) {
            while (!at_sym(")")) {
                char *arg = xstrdup(expect_ident("an annotation argument")->text);
                while (eat_sym(".")) {
                    char *part = expect_ident("an annotation argument")->text;
                    char *joined = xasprintf("%s.%s", arg, part);
                    free(arg);
                    arg = joined;
                }
                if (nargs < 8) args[nargs++] = arg;
                if (!eat_sym(",")) break;
            }
            expect_sym(")");
        }
        if (strcmp(name, "profile") == 0) {
            if (nargs != 1)
                die_at(fn->line, fn->col, "@profile needs one argument: script, app or system");
            if (strcmp(args[0], "script") == 0) fn->profile = PR_SCRIPT;
            else if (strcmp(args[0], "app") == 0) fn->profile = PR_APP;
            else if (strcmp(args[0], "system") == 0) fn->profile = PR_SYSTEM;
            else die_at(fn->line, fn->col, "unknown profile '%s' (script, app or system)", args[0]);
        } else if (strcmp(name, "cap") == 0) {
            for (int i = 0; i < nargs; i++)
                if (strcmp(args[i], "io") == 0) fn->cap_io = true;
                else die_at(fn->line, fn->col,
                            "capability '%s' is not in the native subset yet (only io)", args[i]);
        } else if (strcmp(name, "io") == 0) {
            fn->cap_io = true;
        } else if (strcmp(name, "export") == 0) {
            fn->exported = true;
        } else if (strcmp(name, "no_alloc") == 0) {
            fn->no_alloc = true;
        } else {
            die_at(fn->line, fn->col, "unknown annotation '@%s'", name);
        }
        free(name);
    }
}

static Node *parse_fn(void) {
    Token *start = cur();
    Node *fn = new_node(ND_FN, start->line, start->col);
    parse_annotations(fn);
    if (!at_kw("fn"))
        die_at(cur()->line, cur()->col,
               "expected a function definition (top-level statements are not "
               "in the native subset yet; put code in fn main)");
    advance();
    fn->name = xstrdup(expect_ident("a function name")->text);
    expect_sym("(");
    Node *params = NULL;
    while (!at_sym(")")) {
        Token *p = expect_ident("a parameter name");
        Node *param = new_node(ND_PARAM, p->line, p->col);
        param->name = xstrdup(p->text);
        if (eat_sym(":")) param->type = parse_type();
        if (at_sym("="))
            die_at(cur()->line, cur()->col,
                   "default parameter values are not in the native subset yet");
        params = list_append(params, param);
        if (!eat_sym(",")) break;
    }
    expect_sym(")");
    if (eat_sym("->")) fn->type = parse_type();
    fn->a = params;
    fn->b = parse_block();
    return fn;
}

/* test "title" { ... }: compiled only by `ondrac test` */
static Node *parse_test(void) {
    static int ntests = 0;
    Token *start = advance();
    Node *fn = new_node(ND_FN, start->line, start->col);
    fn->is_test = true;
    fn->type = TY_NONE;
    fn->str = advance()->text;
    fn->name = xasprintf("test.%d", ntests++);  /* '.' cannot clash with user names */
    fn->b = parse_block();
    return fn;
}

static Node *parse_statement(void) {
    Token *tok = cur();
    if (at_kw("let")) {
        advance();
        Node *nd = new_node(ND_LET, tok->line, tok->col);
        nd->name = xstrdup(expect_ident("a variable name")->text);
        if (eat_sym(":")) nd->declared = parse_type();
        expect_sym("=");
        nd->a = parse_expr();
        eat_sym(";");
        return nd;
    }
    if (at_kw("return")) {
        advance();
        Node *nd = new_node(ND_RETURN, tok->line, tok->col);
        if (!at_sym("}") && !at_sym(";") && cur()->kind != TK_EOF)
            nd->a = parse_expr();
        eat_sym(";");
        return nd;
    }
    if (at_kw("if")) {
        advance();
        Node *nd = new_node(ND_IF, tok->line, tok->col);
        nd->a = parse_expr();
        nd->b = parse_block();
        if (at_kw("else")) {
            advance();
            if (at_kw("if")) {
                Node *inner = parse_statement();
                Node *wrap = new_node(ND_BLOCK, inner->line, inner->col);
                wrap->a = inner;
                nd->c = wrap;
            } else {
                nd->c = parse_block();
            }
        }
        return nd;
    }
    if (at_kw("while")) {
        advance();
        Node *nd = new_node(ND_WHILE, tok->line, tok->col);
        nd->a = parse_expr();
        nd->b = parse_block();
        return nd;
    }
    if (at_kw("for")) {  /* for i in range(end) / range(start, end) / some_list */
        advance();
        Node *nd = new_node(ND_FOR, tok->line, tok->col);
        nd->name = xstrdup(expect_ident("a loop variable")->text);
        if (!at_kw("in"))
            die_at(cur()->line, cur()->col, "expected 'in', got '%s'", cur()->text);
        advance();
        Token *range = cur();
        if (at_kw("range") && tokens[pos + 1].kind == TK_SYM &&
            strcmp(tokens[pos + 1].text, "(") == 0) {
            advance();
            advance();
            nd->a = parse_expr();
            if (eat_sym(",")) {
                nd->c = parse_expr();
            } else {
                nd->c = nd->a;
                nd->a = new_node(ND_INT, range->line, range->col);
            }
            expect_sym(")");
        } else {
            nd->a = parse_expr();  /* a list: no end expression in nd->c */
        }
        nd->b = parse_block();
        return nd;
    }
    if (at_kw("break") || at_kw("continue")) {
        advance();
        eat_sym(";");
        return new_node(strcmp(tok->text, "break") == 0 ? ND_BREAK : ND_CONTINUE,
                        tok->line, tok->col);
    }
    if (at_kw("assert")) {
        advance();
        Node *nd = new_node(ND_ASSERT, tok->line, tok->col);
        nd->a = parse_expr();
        eat_sym(";");
        return nd;
    }
    Node *expr = parse_expr();
    if (cur()->kind == TK_SYM &&
        (strcmp(cur()->text, "=") == 0 || strcmp(cur()->text, "+=") == 0 ||
         strcmp(cur()->text, "-=") == 0 || strcmp(cur()->text, "*=") == 0 ||
         strcmp(cur()->text, "/=") == 0 || strcmp(cur()->text, "%=") == 0)) {
        Token *op = advance();
        if (expr->kind != ND_VAR && expr->kind != ND_INDEX)
            die_at(expr->line, expr->col, "invalid assignment target");
        Node *nd = new_node(ND_ASSIGN, tok->line, tok->col);
        nd->name = expr->name;
        if (expr->kind == ND_INDEX) nd->b = expr;  /* xs[i] = value */
        snprintf(nd->op, sizeof(nd->op), "%s", op->text);
        nd->a = parse_expr();
        eat_sym(";");
        return nd;
    }
    eat_sym(";");
    Node *nd = new_node(ND_EXPR, tok->line, tok->col);
    nd->a = expr;
    return nd;
}

static Node *parse_block(void) {
    Token *start = cur();
    expect_sym("{");
    Node *block = new_node(ND_BLOCK, start->line, start->col);
    Node *stmts = NULL;
    while (!at_sym("}")) {
        if (cur()->kind == TK_EOF)
            die_at(start->line, start->col, "unterminated block");
        if (eat_sym(";")) continue;
        stmts = list_append(stmts, parse_statement());
    }
    expect_sym("}");
    block->a = stmts;
    return block;
}

static Node *parse_primary(void) {
    Token *tok = cur();
    if (tok->kind == TK_INT) {
        advance();
        Node *nd = new_node(ND_INT, tok->line, tok->col);
        nd->ival = tok->ival;
        return nd;
    }
    if (tok->kind == TK_STR) {
        advance();
        Node *nd = new_node(ND_STR, tok->line, tok->col);
        nd->str = tok->text;
        return nd;
    }
    if (at_kw("true") || at_kw("false")) {
        advance();
        Node *nd = new_node(ND_BOOL, tok->line, tok->col);
        nd->ival = strcmp(tok->text, "true") == 0 ? 1 : 0;
        return nd;
    }
    if (eat_sym("[")) {
        Node *nd = new_node(ND_LIST, tok->line, tok->col);
        while (!at_sym("]")) {
            nd->a = list_append(nd->a, parse_expr());
            if (!eat_sym(",")) break;
        }
        expect_sym("]");
        return nd;
    }
    if (at_sym("{"))
        die_at(tok->line, tok->col,
               "records are not in the native subset yet (see reference/ interpreter)");
    if (eat_sym("(")) {
        Node *expr = parse_expr();
        expect_sym(")");
        return expr;
    }
    if (tok->kind == TK_IDENT && !is_keyword(tok->text)) {
        advance();
        if (eat_sym("(")) {
            Node *call = new_node(ND_CALL, tok->line, tok->col);
            call->name = xstrdup(tok->text);
            Node *args = NULL;
            while (!at_sym(")")) {
                args = list_append(args, parse_expr());
                if (!eat_sym(",")) break;
            }
            expect_sym(")");
            call->a = args;
            return call;
        }
        Node *var = new_node(ND_VAR, tok->line, tok->col);
        var->name = xstrdup(tok->text);
        return var;
    }
    die_at(tok->line, tok->col, "unexpected '%s'", tok->text);
    return NULL;
}

static Node *parse_postfix(void) {
    Node *nd = parse_primary();
    for (;;) {
        Token *tok = cur();
        if (at_sym("."))
            die_at(tok->line, tok->col, "field access is not in the native subset yet");
        if (!eat_sym("[")) return nd;
        Node *index = new_node(ND_INDEX, tok->line, tok->col);
        index->a = nd;
        index->b = parse_expr();
        expect_sym("]");
        nd = index;
    }
}

static Node *parse_unary(void) {
    Token *tok = cur();
    if (at_sym("-") || at_sym("!") || at_kw("not")) {
        advance();
        Node *nd = new_node(ND_UNARY, tok->line, tok->col);
        snprintf(nd->op, sizeof(nd->op), "%s",
                 strcmp(tok->text, "-") == 0 ? "-" : "!");
        nd->a = parse_unary();
        return nd;
    }
    return parse_postfix();
}

static Node *parse_binary_level(Node *(*sub)(void), const char **ops) {
    Node *left = sub();
    for (;;) {
        bool match = false;
        if (cur()->kind == TK_SYM || cur()->kind == TK_IDENT) {
            for (int i = 0; ops[i]; i++)
                if (strcmp(cur()->text, ops[i]) == 0) match = true;
        }
        if (!match) return left;
        Token *op = advance();
        Node *nd = new_node(ND_BINARY, op->line, op->col);
        const char *optext = op->text;
        if (strcmp(optext, "and") == 0) optext = "&&";
        if (strcmp(optext, "or") == 0) optext = "||";
        snprintf(nd->op, sizeof(nd->op), "%s", optext);
        nd->a = left;
        nd->b = sub();
        left = nd;
    }
}

static Node *parse_mul(void) {
    static const char *ops[] = {"*", "/", "%", NULL};
    return parse_binary_level(parse_unary, ops);
}
static Node *parse_add(void) {
    static const char *ops[] = {"+", "-", NULL};
    return parse_binary_level(parse_mul, ops);
}
static Node *parse_cmp(void) {
    static const char *ops[] = {"<", "<=", ">", ">=", NULL};
    return parse_binary_level(parse_add, ops);
}
static Node *parse_eq(void) {
    static const char *ops[] = {"==", "!=", NULL};
    return parse_binary_level(parse_cmp, ops);
}
static Node *parse_and(void) {
    static const char *ops[] = {"&&", "and", NULL};
    return parse_binary_level(parse_eq, ops);
}
static Node *parse_or(void) {
    static const char *ops[] = {"||", "or", NULL};
    return parse_binary_level(parse_and, ops);
}

static Node *parse_expr(void) {
    Node *expr = parse_or();
    if (at_sym("|>"))
        die_at(cur()->line, cur()->col,
               "pipelines are not in the native subset yet (see reference/ interpreter)");
    if (at_sym("=>"))
        die_at(cur()->line, cur()->col,
               "lambdas are not in the native subset yet (see reference/ interpreter)");
    return expr;
}

static Node *parse_program(void) {
    Node *fns = NULL;
    while (cur()->kind != TK_EOF) {
        if (eat_sym(";")) continue;
        bool is_test = at_kw("test") && tokens[pos + 1].kind == TK_STR;
        fns = list_append(fns, is_test ? parse_test() : parse_fn());
    }
    return fns;
}

/* ------------------------------------------------------------------ checker */

typedef struct {
    char *name;
    Type type;
    bool owned;  /* holds a counted reference, released when the function ends */
} Local;

typedef struct {
    Node *fn;
    Local *locals;
    int nlocals, caplocals;
    int *visible;
    int nvisible, capvisible;
    Node **calls;        /* calls to user functions, for the effect pass */
    int ncalls, capcalls;
    bool does_io;        /* directly or through any call */
    bool allocates;      /* directly or through any call */
} FnInfo;

static FnInfo *fninfos = NULL;
static int nfninfos = 0;
static FnInfo *curinfo = NULL;
static int loop_depth = 0;

static FnInfo *find_fn(const char *name) {
    for (int i = 0; i < nfninfos; i++)
        if (strcmp(fninfos[i].fn->name, name) == 0) return &fninfos[i];
    return NULL;
}

static int add_local(const char *name, Type type) {
    if (curinfo->nlocals == curinfo->caplocals) {
        curinfo->caplocals = curinfo->caplocals ? curinfo->caplocals * 2 : 16;
        curinfo->locals = xrealloc(curinfo->locals,
                                   (size_t)curinfo->caplocals * sizeof(Local));
    }
    int sym = curinfo->nlocals++;
    curinfo->locals[sym] = (Local){xstrdup(name), type, is_managed(type)};
    if (curinfo->nvisible == curinfo->capvisible) {
        curinfo->capvisible = curinfo->capvisible ? curinfo->capvisible * 2 : 16;
        curinfo->visible = xrealloc(curinfo->visible,
                                    (size_t)curinfo->capvisible * sizeof(int));
    }
    curinfo->visible[curinfo->nvisible++] = sym;
    return sym;
}

static int lookup_local(const char *name) {
    for (int i = curinfo->nvisible - 1; i >= 0; i--) {
        int sym = curinfo->visible[i];
        if (strcmp(curinfo->locals[sym].name, name) == 0) return sym;
    }
    return -1;
}

static Type check_expr(Node *nd);
static void check_block(Node *block);

static int count_list(Node *head) {
    int n = 0;
    for (Node *c = head; c; c = c->next) n++;
    return n;
}

static bool is_builtin(const char *name) {
    static const char *names[] = {"print", "len", "push", "str", "range", NULL};
    for (int i = 0; names[i]; i++) if (strcmp(name, names[i]) == 0) return true;
    return false;
}

static void need_args(Node *nd, int n) {
    if (count_list(nd->a) != n)
        die_at(nd->line, nd->col, "%s() takes exactly %d argument%s",
               nd->name, n, n == 1 ? "" : "s");
}

static void note_alloc(Node *nd, const char *what) {
    if (curinfo->fn->no_alloc)
        die_at(nd->line, nd->col, "@no_alloc: %s allocates, not allowed in %s()",
               what, curinfo->fn->name);
    curinfo->allocates = true;
}

/* Like check_expr, but the context says which type is wanted. That is what
   gives an empty list its type. The caller still compares the result. */
static Type check_expect(Node *nd, Type want) {
    if (nd->kind != ND_LIST) return check_expr(nd);
    note_alloc(nd, "a list");
    Type elem = is_list(want) ? elem_type(want) : TY_UNKNOWN;
    if (!nd->a && elem == TY_UNKNOWN)
        die_at(nd->line, nd->col,
               "an empty list needs a type, e.g. let xs: list[int] = []");
    for (Node *item = nd->a; item; item = item->next) {
        Type t = check_expect(item, elem);
        if (elem == TY_UNKNOWN) elem = t;
        if (t == TY_NONE) die_at(item->line, item->col, "a list cannot hold none");
        if (t != elem)
            die_at(item->line, item->col, "this list holds %s, but this item is %s",
                   type_name(elem), type_name(t));
    }
    nd->type = list_of(elem);
    return nd->type;
}

static Type check_call(Node *nd) {
    Node *fn = curinfo->fn;
    if (strcmp(nd->name, "len") == 0) {
        need_args(nd, 1);
        Type t = check_expr(nd->a);
        if (!is_managed(t))
            die_at(nd->line, nd->col, "len() needs a list or str, got %s", type_name(t));
        return nd->type = TY_INT;
    }
    if (strcmp(nd->name, "str") == 0) {
        need_args(nd, 1);
        Type t = check_expr(nd->a);
        if (t != TY_INT && t != TY_BOOL && t != TY_STR)
            die_at(nd->line, nd->col, "str() cannot convert %s yet", type_name(t));
        note_alloc(nd, "str()");
        return nd->type = TY_STR;
    }
    if (strcmp(nd->name, "push") == 0) {
        need_args(nd, 2);
        Type list = check_expr(nd->a);
        if (!is_list(list))
            die_at(nd->line, nd->col, "push() needs a list first, got %s", type_name(list));
        Type item = check_expect(nd->a->next, elem_type(list));
        if (item != elem_type(list))
            die_at(nd->a->next->line, nd->a->next->col, "cannot push %s onto %s",
                   type_name(item), type_name(list));
        note_alloc(nd, "push()");
        return nd->type = TY_NONE;
    }
    if (strcmp(nd->name, "range") == 0)
        die_at(nd->line, nd->col, "range() only works in a for loop in the native subset");
    if (strcmp(nd->name, "print") == 0) {
        if (count_list(nd->a) != 1)
            die_at(nd->line, nd->col, "print() takes exactly 1 argument");
        Type arg = check_expr(nd->a);
        if (arg != TY_INT && arg != TY_STR && arg != TY_BOOL)
            die_at(nd->line, nd->col, "print() cannot print %s yet", type_name(arg));
        if (fn->profile != PR_SCRIPT && !fn->cap_io)
            die_at(nd->line, nd->col,
                   "%s() uses print() but does not declare @cap(io)", fn->name);
        curinfo->does_io = true;
        nd->type = TY_NONE;
        return TY_NONE;
    }
    if ((strcmp(nd->name, "min") == 0 || strcmp(nd->name, "max") == 0) && !find_fn(nd->name)) {
        need_args(nd, 2);
        for (Node *arg = nd->a; arg; arg = arg->next) {
            Type t = check_expr(arg);
            if (t != TY_INT)
                die_at(arg->line, arg->col, "%s() needs int, got %s", nd->name, type_name(t));
        }
        return nd->type = TY_INT;
    }
    if (strcmp(nd->name, "abs") == 0 && !find_fn(nd->name)) {
        need_args(nd, 1);
        Type t = check_expr(nd->a);
        if (t != TY_INT)
            die_at(nd->line, nd->col, "abs() needs int, got %s", type_name(t));
        return nd->type = TY_INT;
    }
    FnInfo *callee = find_fn(nd->name);
    if (!callee)
        die_at(nd->line, nd->col, "unknown function '%s'", nd->name);
    if (strcmp(nd->name, "main") == 0)
        die_at(nd->line, nd->col, "main() is the entry point and cannot be called");
    int nargs = count_list(nd->a);
    int nparams = count_list(callee->fn->a);
    if (nargs != nparams)
        die_at(nd->line, nd->col, "%s() takes %d arguments, got %d",
               nd->name, nparams, nargs);
    Node *arg = nd->a;
    Node *param = callee->fn->a;
    while (arg && param) {
        Type at = check_expect(arg, param->type);
        if (at != param->type)
            die_at(arg->line, arg->col,
                   "argument '%s' of %s(): expected %s, got %s",
                   param->name, nd->name, type_name(param->type), type_name(at));
        arg = arg->next;
        param = param->next;
    }
    if (curinfo->ncalls == curinfo->capcalls) {
        curinfo->capcalls = curinfo->capcalls ? curinfo->capcalls * 2 : 8;
        curinfo->calls = xrealloc(curinfo->calls,
                                  (size_t)curinfo->capcalls * sizeof(Node *));
    }
    curinfo->calls[curinfo->ncalls++] = nd;  /* effects: see check_effects() */
    nd->type = callee->fn->type;
    return nd->type;
}

static Type check_expr(Node *nd) {
    switch (nd->kind) {
        case ND_INT: nd->type = TY_INT; return TY_INT;
        case ND_STR: nd->type = TY_STR; return TY_STR;
        case ND_BOOL: nd->type = TY_BOOL; return TY_BOOL;
        case ND_VAR: {
            int sym = lookup_local(nd->name);
            if (sym < 0)
                die_at(nd->line, nd->col, "unknown name '%s'", nd->name);
            nd->sym = sym;
            nd->type = curinfo->locals[sym].type;
            return nd->type;
        }
        case ND_CALL: return check_call(nd);
        case ND_LIST: return check_expect(nd, TY_UNKNOWN);
        case ND_INDEX: {
            Type list = check_expr(nd->a);
            if (!is_list(list))
                die_at(nd->line, nd->col, "only lists can be indexed, got %s", type_name(list));
            Type index = check_expr(nd->b);
            if (index != TY_INT)
                die_at(nd->b->line, nd->b->col, "a list index must be int, got %s",
                       type_name(index));
            return nd->type = elem_type(list);
        }
        case ND_UNARY: {
            Type inner = check_expr(nd->a);
            if (strcmp(nd->op, "-") == 0) {
                if (inner != TY_INT)
                    die_at(nd->line, nd->col, "unary - needs int, got %s", type_name(inner));
                nd->type = TY_INT;
            } else {
                if (inner != TY_BOOL)
                    die_at(nd->line, nd->col, "! needs bool, got %s", type_name(inner));
                nd->type = TY_BOOL;
            }
            return nd->type;
        }
        case ND_BINARY: {
            Type lt = check_expr(nd->a);
            Type rt = check_expr(nd->b);
            const char *op = nd->op;
            if (strcmp(op, "+") == 0) {
                if (lt == TY_INT && rt == TY_INT) { nd->type = TY_INT; return TY_INT; }
                if ((lt == TY_STR && (rt == TY_STR || rt == TY_INT)) ||
                    (lt == TY_INT && rt == TY_STR)) {
                    if (curinfo->fn->no_alloc)
                        die_at(nd->line, nd->col,
                               "@no_alloc: string concatenation allocates, "
                               "not allowed in %s()", curinfo->fn->name);
                    curinfo->allocates = true;
                    nd->type = TY_STR;
                    return TY_STR;
                }
                die_at(nd->line, nd->col, "cannot add %s and %s",
                       type_name(lt), type_name(rt));
            }
            if (strcmp(op, "-") == 0 || strcmp(op, "*") == 0 ||
                strcmp(op, "/") == 0 || strcmp(op, "%") == 0) {
                if (lt != TY_INT || rt != TY_INT)
                    die_at(nd->line, nd->col, "operator %s needs int operands, got %s and %s",
                           op, type_name(lt), type_name(rt));
                nd->type = TY_INT;
                return TY_INT;
            }
            if (strcmp(op, "==") == 0 || strcmp(op, "!=") == 0) {
                if (lt != rt)
                    die_at(nd->line, nd->col, "cannot compare %s with %s",
                           type_name(lt), type_name(rt));
                if (is_list(lt) || lt == TY_NONE)
                    die_at(nd->line, nd->col, "cannot compare %s values yet", type_name(lt));
                nd->type = TY_BOOL;
                return TY_BOOL;
            }
            if (strcmp(op, "<") == 0 || strcmp(op, "<=") == 0 ||
                strcmp(op, ">") == 0 || strcmp(op, ">=") == 0) {
                if ((lt != rt) || (lt != TY_INT && lt != TY_STR))
                    die_at(nd->line, nd->col, "operator %s needs two int or two str operands", op);
                nd->type = TY_BOOL;
                return TY_BOOL;
            }
            if (strcmp(op, "&&") == 0 || strcmp(op, "||") == 0) {
                if (lt != TY_BOOL || rt != TY_BOOL)
                    die_at(nd->line, nd->col, "operator %s needs bool operands", op);
                nd->type = TY_BOOL;
                return TY_BOOL;
            }
            die_at(nd->line, nd->col, "unknown operator '%s'", op);
        }
        default:
            die_at(nd->line, nd->col, "internal: cannot check this expression");
    }
    return TY_UNKNOWN;
}

static void check_stmt(Node *nd) {
    Node *fn = curinfo->fn;
    switch (nd->kind) {
        case ND_LET: {
            Type value = check_expect(nd->a, nd->declared);
            if (nd->declared != TY_UNKNOWN && nd->declared != value)
                die_at(nd->line, nd->col, "variable '%s': declared %s, got %s",
                       nd->name, type_name(nd->declared), type_name(value));
            if (value == TY_NONE)
                die_at(nd->line, nd->col, "variable '%s' would hold none: "
                       "the right side returns nothing", nd->name);
            nd->sym = add_local(nd->name, value);
            nd->type = value;
            break;
        }
        case ND_ASSIGN: {
            Type target;
            if (nd->b) {
                target = check_expr(nd->b);
                nd->name = "a list item";
            } else {
                int sym = lookup_local(nd->name);
                if (sym < 0)
                    die_at(nd->line, nd->col,
                           "cannot assign to undeclared '%s' (use let first)", nd->name);
                nd->sym = sym;
                target = curinfo->locals[sym].type;
                /* a parameter that gets reassigned needs its own reference */
                curinfo->locals[sym].owned = is_managed(target);
            }
            Type value = check_expect(nd->a, target);
            if (strcmp(nd->op, "=") == 0) {
                if (value != target)
                    die_at(nd->line, nd->col, "cannot assign %s to '%s' of type %s",
                           type_name(value), nd->name, type_name(target));
            } else if (strcmp(nd->op, "+=") == 0) {
                bool ok = (target == TY_INT && value == TY_INT) ||
                          (target == TY_STR && (value == TY_STR || value == TY_INT));
                if (!ok)
                    die_at(nd->line, nd->col, "cannot += %s to '%s' of type %s",
                           type_name(value), nd->name, type_name(target));
                if (target == TY_STR && fn->no_alloc)
                    die_at(nd->line, nd->col,
                           "@no_alloc: string concatenation allocates, "
                           "not allowed in %s()", fn->name);
                if (target == TY_STR) curinfo->allocates = true;
            } else {
                if (target != TY_INT || value != TY_INT)
                    die_at(nd->line, nd->col, "operator %s needs int operands", nd->op);
            }
            nd->type = target;
            break;
        }
        case ND_RETURN: {
            if (!nd->a) {
                if (fn->type != TY_NONE)
                    die_at(nd->line, nd->col, "%s() must return %s",
                           fn->name, type_name(fn->type));
            } else {
                Type value = check_expect(nd->a, fn->type);
                if (value != fn->type)
                    die_at(nd->line, nd->col, "%s() must return %s, got %s",
                           fn->name, type_name(fn->type), type_name(value));
            }
            break;
        }
        case ND_IF: {
            Type cond = check_expr(nd->a);
            if (cond != TY_BOOL)
                die_at(nd->line, nd->col, "if condition must be bool, got %s",
                       type_name(cond));
            check_block(nd->b);
            if (nd->c) check_block(nd->c);
            break;
        }
        case ND_WHILE: {
            Type cond = check_expr(nd->a);
            if (cond != TY_BOOL)
                die_at(nd->line, nd->col, "while condition must be bool, got %s",
                       type_name(cond));
            loop_depth++;
            check_block(nd->b);
            loop_depth--;
            break;
        }
        case ND_FOR: {
            if (!nd->c) {
                Type list = check_expr(nd->a);
                if (!is_list(list))
                    die_at(nd->line, nd->col, "for needs a list or range(...), got %s",
                           type_name(list));
                int before = curinfo->nvisible;
                nd->sym = add_local(nd->name, elem_type(list));
                add_local(" counter", TY_INT);
                add_local(" list", list);
                loop_depth++;
                check_block(nd->b);
                loop_depth--;
                curinfo->nvisible = before;
                break;
            }
            Type from = check_expr(nd->a), to = check_expr(nd->c);
            if (from != TY_INT || to != TY_INT)
                die_at(nd->line, nd->col, "range() needs int bounds, got %s and %s",
                       type_name(from), type_name(to));
            int mark = curinfo->nvisible;
            /* sym: loop variable, sym+1: counter, sym+2: end. The last two have
               names no program can spell, so the body cannot disturb the loop. */
            nd->sym = add_local(nd->name, TY_INT);
            add_local(" counter", TY_INT);
            add_local(" end", TY_INT);
            loop_depth++;
            check_block(nd->b);
            loop_depth--;
            curinfo->nvisible = mark;
            break;
        }
        case ND_BREAK:
        case ND_CONTINUE:
            if (!loop_depth)
                die_at(nd->line, nd->col, "%s only works inside a loop",
                       nd->kind == ND_BREAK ? "break" : "continue");
            break;
        case ND_ASSERT: {
            Type cond = check_expr(nd->a);
            if (cond != TY_BOOL)
                die_at(nd->line, nd->col, "assert needs bool, got %s", type_name(cond));
            break;
        }
        case ND_EXPR:
            check_expr(nd->a);
            break;
        default:
            die_at(nd->line, nd->col, "internal: cannot check this statement");
    }
}

static void check_block(Node *block) {
    int mark = curinfo->nvisible;
    for (Node *stmt = block->a; stmt; stmt = stmt->next)
        check_stmt(stmt);
    curinfo->nvisible = mark;
}

/* True when every path through the block ends in a return. */
static bool always_returns(Node *block) {
    Node *last = block ? block->a : NULL;
    if (!last) return false;
    while (last->next) last = last->next;
    if (last->kind == ND_BLOCK) return always_returns(last);
    if (last->kind == ND_IF) return always_returns(last->b) && always_returns(last->c);
    return last->kind == ND_RETURN;
}

/* Effects follow calls: spread them from callee to caller until nothing
   changes, then hold every function to what it promised. Script functions
   promise nothing, but whoever calls them still inherits what they do. */
static void check_effects(void) {
    for (int i = 0; i < nfninfos; i++)
        if (fninfos[i].fn->cap_io) fninfos[i].does_io = true;
    for (bool changed = true; changed;) {
        changed = false;
        for (int i = 0; i < nfninfos; i++) {
            FnInfo *f = &fninfos[i];
            for (int j = 0; j < f->ncalls; j++) {
                FnInfo *callee = find_fn(f->calls[j]->name);
                if (callee->does_io && !f->does_io) f->does_io = changed = true;
                if (callee->allocates && !f->allocates) f->allocates = changed = true;
            }
        }
    }
    for (int i = 0; i < nfninfos; i++) {
        FnInfo *f = &fninfos[i];
        for (int j = 0; j < f->ncalls; j++) {
            Node *call = f->calls[j];
            FnInfo *callee = find_fn(call->name);
            if (f->fn->profile != PR_SCRIPT && callee->does_io && !f->fn->cap_io)
                die_at(call->line, call->col,
                       "%s() calls %s() which needs @cap(io) - declare it here too",
                       f->fn->name, call->name);
            if (f->fn->no_alloc && callee->allocates)
                die_at(call->line, call->col,
                       "@no_alloc: %s() calls %s() which allocates",
                       f->fn->name, call->name);
        }
    }
}

static void check_program(Node *program, bool need_main) {
    nfninfos = count_list(program);
    fninfos = xmalloc(sizeof(FnInfo) * (size_t)(nfninfos ? nfninfos : 1));
    memset(fninfos, 0, sizeof(FnInfo) * (size_t)(nfninfos ? nfninfos : 1));
    int i = 0;
    for (Node *fn = program; fn; fn = fn->next) {
        for (int j = 0; j < i; j++)
            if (strcmp(fninfos[j].fn->name, fn->name) == 0)
                die_at(fn->line, fn->col, "duplicate function '%s'", fn->name);
        if (is_builtin(fn->name))
            die_at(fn->line, fn->col, "'%s' is built in; pick another name", fn->name);
        fninfos[i++].fn = fn;
    }

    bool have_main = false;
    for (i = 0; i < nfninfos; i++) {
        curinfo = &fninfos[i];
        Node *fn = curinfo->fn;
        bool is_main = strcmp(fn->name, "main") == 0;
        if (is_main) {
            have_main = true;
            if (fn->a)
                die_at(fn->line, fn->col, "main() takes no parameters in the native subset");
            if (fn->type == TY_UNKNOWN) fn->type = TY_NONE;
            if (fn->type != TY_NONE)
                die_at(fn->line, fn->col, "main() must return none");
        } else {
            /* A native compiler needs typed function boundaries. Locals
               are still inferred, so script profile stays light inside. */
            for (Node *p = fn->a; p; p = p->next) {
                if (p->type == TY_UNKNOWN)
                    die_at(p->line, p->col,
                           "parameter '%s' of %s() needs a type in the native "
                           "subset (int, str, bool or list[...])", p->name, fn->name);
            }
            if (fn->type == TY_UNKNOWN)
                die_at(fn->line, fn->col,
                       "%s() needs a return type in the native subset "
                       "(-> int, -> str, -> bool or -> none)", fn->name);
        }
        if (fn->profile != PR_SCRIPT) {
            for (Node *p = fn->a; p; p = p->next)
                if (p->type == TY_UNKNOWN)
                    die_at(p->line, p->col, "%s profile: parameter '%s' needs a type",
                           profile_name(fn->profile), p->name);
        }
        for (Node *p = fn->a; p; p = p->next) {
            if (p->type == TY_NONE)
                die_at(p->line, p->col, "parameter '%s' cannot be none", p->name);
            /* borrowed: the caller keeps arguments alive during the call */
            int sym = add_local(p->name, p->type);  /* may move locals */
            curinfo->locals[sym].owned = false;
        }
        check_block(fn->b);
        if (fn->type != TY_NONE) {
            if (!always_returns(fn->b))
                die_at(fn->line, fn->col,
                       "%s() must return a value on every path", fn->name);
        }
    }
    check_effects();
    if (need_main && !have_main)
        die("no fn main() found");
}

/* ------------------------------------------------------------------ codegen */

static FILE *out = NULL;
static int reg_counter = 0;
static int label_counter = 0;
static bool terminated = false;
static const char *source_name = "";
static bool wasm = false;          /* `--target wasm`: build for the browser */
static bool test_mode = false;     /* `ondrac test`: main() runs one test block */
static char *break_label = NULL;   /* targets for the innermost loop */
static char *continue_label = NULL;

static Node **string_literals = NULL;
static int nstrings = 0, capstrings = 0;

static void collect_strings(Node *nd) {
    if (!nd) return;
    if (nd->kind == ND_STR) {
        if (nstrings == capstrings) {
            capstrings = capstrings ? capstrings * 2 : 32;
            string_literals = xrealloc(string_literals,
                                       (size_t)capstrings * sizeof(Node *));
        }
        nd->sym = nstrings;
        string_literals[nstrings++] = nd;
    }
    collect_strings(nd->a);
    collect_strings(nd->b);
    collect_strings(nd->c);
    collect_strings(nd->next);
}

static char *new_reg(void) {
    return xasprintf("%%r%d", reg_counter++);
}

static void emit_bytes(const char *s) {
    size_t len = strlen(s);
    fprintf(out, "[%zu x i8] c\"", len + 1);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 32 && c < 127 && c != '"' && c != '\\')
            fputc(c, out);
        else
            fprintf(out, "\\%02X", c);
    }
    fprintf(out, "\\00\"");
}

/* Naming: user functions are @ondra_name and the runtime is @ondra.name, so
   no function name in a program can collide with the runtime. */

/* A plain C string, for the runtime's own messages and formats. */
static void emit_message(const char *name, const char *s) {
    fprintf(out, "@.%s = private unnamed_addr constant ", name);
    emit_bytes(s);
    fprintf(out, "\n");
}

/* An Ondra str: count (-1 = never freed), length, capacity, then the bytes.
   Programs hold a pointer to the bytes; the header sits just before them. */
static void emit_str_object(const char *name, const char *s) {
    size_t len = strlen(s);
    fprintf(out, "@.%s.obj = private constant {i64, i64, i64, [%zu x i8]} "
                 "{i64 -1, i64 %zu, i64 %zu, ", name, len + 1, len, len);
    emit_bytes(s);
    fprintf(out, "}\n@.%s = private alias i8, getelementptr (i8, ptr @.%s.obj, i64 24)\n",
            name, name);
}

/* ---- reference counting ----
   emit_expr() hands back str and list values owned: one reference that the
   caller must store or release. emit_operand() avoids that work when a value
   is only looked at and something else is sure to keep it alive. */

static void emit_retain(Type t, const char *value) {
    if (is_managed(t))
        fprintf(out, "  call void @ondra.retain_%s(ptr %s)\n", t == TY_STR ? "str" : "list", value);
}

static void emit_release(Type t, const char *value) {
    if (t == TY_STR) fprintf(out, "  call void @ondra.release_str(ptr %s)\n", value);
    else if (is_list(t)) fprintf(out, "  call void @ondra.release_list%d(ptr %s)\n", t - TY_LIST, value);
}

/* Puts an owned value in a local, releasing what the local held before. */
static void emit_store_local(int sym, const char *value) {
    Type t = curinfo->locals[sym].type;
    char *old = NULL;
    if (is_managed(t)) {
        old = new_reg();
        fprintf(out, "  %s = load ptr, ptr %%v%d\n", old, sym);
    }
    fprintf(out, "  store %s %s, ptr %%v%d\n", llvm_type(t), value, sym);
    if (old) emit_release(t, old);
}

static void emit_release_locals(void) {
    for (int i = 0; i < curinfo->nlocals; i++)
        if (curinfo->locals[i].owned) {
            char *reg = new_reg();
            fprintf(out, "  %s = load ptr, ptr %%v%d\n", reg, i);
            emit_release(curinfo->locals[i].type, reg);
        }
}

/* Only user functions can change lists while an expression is running. */
static bool calls_user_fn(Node *nd) {
    if (!nd) return false;
    if (nd->kind == ND_CALL && find_fn(nd->name)) return true;
    if (calls_user_fn(nd->a) || calls_user_fn(nd->b) || calls_user_fn(nd->c)) return true;
    if (nd->kind == ND_CALL || nd->kind == ND_LIST)
        for (Node *arg = nd->a; arg; arg = arg->next)
            if (calls_user_fn(arg)) return true;
    return false;
}

static bool can_borrow(Node *nd) {
    return nd->kind == ND_VAR || nd->kind == ND_STR ||
           (nd->kind == ND_INDEX && can_borrow(nd->a) && !calls_user_fn(nd->b));
}

static char *emit_expr(Node *nd);
static void emit_block(Node *block);
static char *emit_slot(const char *list, const char *index, int line);
static char *emit_str_of(Type t, char *value);

/* A value to look at. *owned says whether the caller must release it.
   `disturbed` means user code may run before the value is used; that code can
   replace list items, but never this function's own variables. */
static char *emit_operand(Node *nd, bool disturbed, bool *owned) {
    *owned = false;
    if (is_managed(nd->type)) {
        if (nd->kind == ND_VAR) {
            char *reg = new_reg();
            fprintf(out, "  %s = load ptr, ptr %%v%d\n", reg, nd->sym);
            return reg;
        }
        if (nd->kind == ND_INDEX && !disturbed && can_borrow(nd)) {
            bool unused;
            char *list = emit_operand(nd->a, false, &unused);
            char *slot = emit_slot(list, emit_expr(nd->b), nd->line);
            char *reg = new_reg();
            fprintf(out, "  %s = load ptr, ptr %s, !tbaa !4\n", reg, slot);
            return reg;
        }
        *owned = nd->kind != ND_STR;
    }
    return emit_expr(nd);
}

static char *emit_slot(const char *list, const char *index, int line) {
    char *slot = new_reg();
    fprintf(out, "  %s = call ptr @ondra.slot(ptr %s, i64 %s, i32 %d)\n",
            slot, list, index, line);
    return slot;
}

/* Appends an owned value to a list. */
static void emit_push(Type elem, const char *list, const char *value) {
    char *slot = new_reg();
    fprintf(out, "  %s = call ptr @ondra.grow(ptr %s)\n", slot, list);
    fprintf(out, "  store %s %s, ptr %s, !tbaa !4\n", llvm_type(elem), value, slot);
}

static char *emit_call(Node *nd) {
    if (strcmp(nd->name, "print") == 0) {
        Node *arg = nd->a;
        bool owned;
        char *value = emit_operand(arg, false, &owned);
        char *reg = new_reg();
        if (arg->type == TY_INT) {
            fprintf(out, "  %s = call i32 (ptr, ...) @printf(ptr @.fmt_int, i64 %s)\n",
                    reg, value);
        } else if (arg->type == TY_STR) {
            fprintf(out, "  %s = call i32 (ptr, ...) @printf(ptr @.fmt_str, ptr %s)\n",
                    reg, value);
        } else {  /* bool */
            char *sel = new_reg();
            fprintf(out, "  %s = select i1 %s, ptr @.true_str, ptr @.false_str\n",
                    sel, value);
            fprintf(out, "  %s = call i32 (ptr, ...) @printf(ptr @.fmt_str, ptr %s)\n",
                    reg, sel);
        }
        if (owned) emit_release(arg->type, value);
        return xstrdup("0");
    }
    if ((strcmp(nd->name, "min") == 0 || strcmp(nd->name, "max") == 0) && !find_fn(nd->name)) {
        char *a = emit_expr(nd->a);
        char *b = emit_expr(nd->a->next);
        char *cmp = new_reg();
        fprintf(out, "  %s = icmp %s i64 %s, %s\n", cmp,
                strcmp(nd->name, "min") == 0 ? "slt" : "sgt", a, b);
        char *reg = new_reg();
        fprintf(out, "  %s = select i1 %s, i64 %s, i64 %s\n", reg, cmp, a, b);
        return reg;
    }
    if (strcmp(nd->name, "abs") == 0 && !find_fn(nd->name)) {
        char *x = emit_expr(nd->a);
        /* The negation stops the program on the smallest int, whose absolute value does not fit. */
        char *neg = new_reg();
        fprintf(out, "  %s = call i64 @ondra.sub(i64 0, i64 %s, i32 %d)\n", neg, x, nd->line);
        char *cmp = new_reg();
        fprintf(out, "  %s = icmp slt i64 %s, 0\n", cmp, x);
        char *reg = new_reg();
        fprintf(out, "  %s = select i1 %s, i64 %s, i64 %s\n", reg, cmp, neg, x);
        return reg;
    }
    if (strcmp(nd->name, "len") == 0) {
        bool owned;
        char *value = emit_operand(nd->a, false, &owned);
        char *reg = new_reg();
        fprintf(out, "  %s = call i64 @ondra.len_%s(ptr %s)\n", reg,
                nd->a->type == TY_STR ? "str" : "list", value);
        if (owned) emit_release(nd->a->type, value);
        return reg;
    }
    if (strcmp(nd->name, "str") == 0)
        return emit_str_of(nd->a->type, emit_expr(nd->a));
    if (strcmp(nd->name, "push") == 0) {
        Node *item = nd->a->next;
        bool owned;
        char *list = emit_operand(nd->a, calls_user_fn(item), &owned);
        emit_push(item->type, list, emit_expr(item));
        if (owned) emit_release(nd->a->type, list);
        return xstrdup("0");
    }
    FnInfo *callee = find_fn(nd->name);
    int nargs = count_list(nd->a);
    char **values = xmalloc(sizeof(char *) * (size_t)(nargs ? nargs : 1));
    bool *owned = xmalloc(sizeof(bool) * (size_t)(nargs ? nargs : 1));
    int i = 0;
    for (Node *arg = nd->a; arg; arg = arg->next, i++)
        values[i] = emit_operand(arg, true, &owned[i]);
    char *reg = NULL;
    if (callee->fn->type != TY_NONE) {
        reg = new_reg();
        fprintf(out, "  %s = ", reg);
    } else {
        fprintf(out, "  ");
    }
    fprintf(out, "call %s @ondra_%s(", llvm_type(callee->fn->type), nd->name);
    i = 0;
    for (Node *param = callee->fn->a; param; param = param->next, i++) {
        if (i) fprintf(out, ", ");
        fprintf(out, "%s %s", llvm_type(param->type), values[i]);
    }
    fprintf(out, ")\n");
    i = 0;
    for (Node *param = callee->fn->a; param; param = param->next, i++)
        if (owned[i]) emit_release(param->type, values[i]);
    return reg ? reg : xstrdup("0");
}

/* && and || only evaluate the right side when it can change the answer. */
static char *emit_logic(Node *nd) {
    bool is_and = strcmp(nd->op, "&&") == 0;
    char *left = emit_expr(nd->a);
    int id = label_counter++;
    fprintf(out, "  br label %%logicl%d\nlogicl%d:\n", id, id);
    if (is_and)
        fprintf(out, "  br i1 %s, label %%logicr%d, label %%logicend%d\n", left, id, id);
    else
        fprintf(out, "  br i1 %s, label %%logicend%d, label %%logicr%d\n", left, id, id);
    fprintf(out, "logicr%d:\n", id);
    char *right = emit_expr(nd->b);
    fprintf(out, "  br label %%logicx%d\nlogicx%d:\n", id, id);
    fprintf(out, "  br label %%logicend%d\nlogicend%d:\n", id, id);
    char *reg = new_reg();
    fprintf(out, "  %s = phi i1 [ %s, %%logicl%d ], [ %s, %%logicx%d ]\n",
            reg, is_and ? "false" : "true", id, right, id);
    return reg;
}

/* Arithmetic goes through helpers that stop the program with a line number
   on overflow or division by zero, instead of giving a wrong answer. */
static char *emit_arith(const char *helper, const char *left, const char *right, int line) {
    char *reg = new_reg();
    fprintf(out, "  %s = call i64 @ondra.%s(i64 %s, i64 %s, i32 %d)\n",
            reg, helper, left, right, line);
    return reg;
}

/* Turns an owned value into an owned str. */
static char *emit_str_of(Type t, char *value) {
    if (t == TY_STR) return value;
    char *reg = new_reg();
    if (t == TY_INT)
        fprintf(out, "  %s = call ptr @ondra.str_int(i64 %s)\n", reg, value);
    else
        fprintf(out, "  %s = select i1 %s, ptr @.true_str, ptr @.false_str\n", reg, value);
    return reg;
}

/* Applies an operator to values that are already computed; releases nothing. */
static char *emit_op(const char *op, Type type, Type lt, char *left,
                     Type rt, char *right, int line) {
    if (type == TY_INT) {
        const char *helper = *op == '+' ? "add" : *op == '-' ? "sub"
                           : *op == '*' ? "mul" : *op == '/' ? "div" : "mod";
        return emit_arith(helper, left, right, line);
    }
    char *reg = new_reg();
    if (type == TY_STR) {
        char *a = emit_str_of(lt, left), *b = emit_str_of(rt, right);
        fprintf(out, "  %s = call ptr @ondra.concat(ptr %s, ptr %s)\n", reg, a, b);
        if (lt != TY_STR) emit_release(TY_STR, a);
        if (rt != TY_STR) emit_release(TY_STR, b);
        return reg;
    }
    if (lt == TY_STR) {
        const char *pred = NULL;
        if (strcmp(op, "==") == 0) {
            pred = "eq";
        } else if (strcmp(op, "!=") == 0) {
            pred = "ne";
        } else if (strcmp(op, "<") == 0) {
            pred = "slt";
        } else if (strcmp(op, "<=") == 0) {
            pred = "sle";
        } else if (strcmp(op, ">") == 0) {
            pred = "sgt";
        } else {
            pred = "sge";
        }
        char *cmp = new_reg();
        fprintf(out, "  %s = call i32 @strcmp(ptr %s, ptr %s)\n", cmp, left, right);
        fprintf(out, "  %s = icmp %s i32 %s, 0\n", reg, pred, cmp);
        return reg;
    }
    const char *pred = NULL;
    if (strcmp(op, "==") == 0) pred = "eq";
    else if (strcmp(op, "!=") == 0) pred = "ne";
    else if (strcmp(op, "<") == 0) pred = "slt";
    else if (strcmp(op, "<=") == 0) pred = "sle";
    else if (strcmp(op, ">") == 0) pred = "sgt";
    else if (strcmp(op, ">=") == 0) pred = "sge";
    if (!pred) die("internal: cannot emit operator '%s'", op);
    fprintf(out, "  %s = icmp %s %s %s, %s\n", reg, pred, llvm_type(lt), left, right);
    return reg;
}

static char *emit_binary(Node *nd) {
    if (strcmp(nd->op, "&&") == 0 || strcmp(nd->op, "||") == 0) return emit_logic(nd);
    bool own_left, own_right;
    char *left = emit_operand(nd->a, calls_user_fn(nd->b), &own_left);
    char *right = emit_operand(nd->b, false, &own_right);
    char *reg = emit_op(nd->op, nd->type, nd->a->type, left, nd->b->type, right, nd->line);
    if (own_left) emit_release(nd->a->type, left);
    if (own_right) emit_release(nd->b->type, right);
    return reg;
}

static char *emit_expr(Node *nd) {
    switch (nd->kind) {
        case ND_INT: return xasprintf("%lld", nd->ival);
        case ND_BOOL: return xstrdup(nd->ival ? "true" : "false");
        case ND_STR: return xasprintf("@.str%d", nd->sym);
        case ND_LIST: {
            char *reg = new_reg();
            fprintf(out, "  %s = call ptr @ondra.list_new(i64 %d)\n", reg, count_list(nd->a));
            for (Node *item = nd->a; item; item = item->next)
                emit_push(item->type, reg, emit_expr(item));
            return reg;
        }
        case ND_INDEX: {
            bool owned;
            char *list = emit_operand(nd->a, calls_user_fn(nd->b), &owned);
            char *slot = emit_slot(list, emit_expr(nd->b), nd->line);
            char *reg = new_reg();
            fprintf(out, "  %s = load %s, ptr %s, !tbaa !4\n", reg, llvm_type(nd->type), slot);
            emit_retain(nd->type, reg);
            if (owned) emit_release(nd->a->type, list);
            return reg;
        }
        case ND_VAR: {
            char *reg = new_reg();
            fprintf(out, "  %s = load %s, ptr %%v%d\n", reg,
                    llvm_type(nd->type), nd->sym);
            emit_retain(nd->type, reg);
            return reg;
        }
        case ND_UNARY: {
            char *value = emit_expr(nd->a);
            if (strcmp(nd->op, "-") == 0) return emit_arith("sub", "0", value, nd->line);
            char *reg = new_reg();
            fprintf(out, "  %s = xor i1 %s, true\n", reg, value);
            return reg;
        }
        case ND_BINARY: return emit_binary(nd);
        case ND_CALL: return emit_call(nd);
        default:
            die_at(nd->line, nd->col, "internal: cannot emit this expression");
            return xstrdup("0");
    }
}

static void emit_loop_body(Node *body, char *on_break, char *on_continue) {
    char *saved_break = break_label, *saved_continue = continue_label;
    break_label = on_break;
    continue_label = on_continue;
    emit_block(body);
    break_label = saved_break;
    continue_label = saved_continue;
}

/* xs[i] = value and xs[i] += value. The value runs first, then the list and
   index are worked out, as in the reference interpreter. */
static void emit_assign_item(Node *nd) {
    Node *item = nd->b;
    bool own_list;
    char *value = emit_expr(nd->a);
    char *list = emit_operand(item->a, calls_user_fn(item->b), &own_list);
    char *slot = emit_slot(list, emit_expr(item->b), item->line), *old = new_reg();
    const char *type = llvm_type(item->type);
    fprintf(out, "  %s = load %s, ptr %s, !tbaa !4\n", old, type, slot);
    if (strcmp(nd->op, "=") != 0) {
        char op[2] = {nd->op[0], 0}, *right = value;
        value = emit_op(op, item->type, item->type, old, nd->a->type, right, nd->line);
        emit_release(nd->a->type, right);
    }
    fprintf(out, "  store %s %s, ptr %s, !tbaa !4\n", type, value, slot);
    emit_release(item->type, old);
    if (own_list) emit_release(item->a->type, list);
}

/* for x in list: like the reference, it sees items pushed during the loop. */
static void emit_for_list(Node *nd) {
    int id = label_counter++, var = nd->sym, counter = var + 1, held = var + 2;
    emit_store_local(held, emit_expr(nd->a));
    fprintf(out, "  store i64 0, ptr %%v%d\n  br label %%forcond%d\nforcond%d:\n",
            counter, id, id);
    char *i = new_reg(), *list = new_reg(), *n = new_reg(), *more = new_reg();
    fprintf(out, "  %s = load i64, ptr %%v%d\n", i, counter);
    fprintf(out, "  %s = load ptr, ptr %%v%d\n", list, held);
    fprintf(out, "  %s = call i64 @ondra.len_list(ptr %s)\n", n, list);
    fprintf(out, "  %s = icmp slt i64 %s, %s\n", more, i, n);
    fprintf(out, "  br i1 %s, label %%forbody%d, label %%forend%d\nforbody%d:\n",
            more, id, id, id);
    char *slot = emit_slot(list, i, nd->line), *item = new_reg();
    Type elem = curinfo->locals[var].type;
    fprintf(out, "  %s = load %s, ptr %s, !tbaa !4\n", item, llvm_type(elem), slot);
    emit_retain(elem, item);
    emit_store_local(var, item);
    terminated = false;
    emit_loop_body(nd->b, xasprintf("forend%d", id), xasprintf("forstep%d", id));
    if (!terminated) fprintf(out, "  br label %%forstep%d\n", id);
    char *next = new_reg();
    fprintf(out, "forstep%d:\n  %s = add nsw i64 %s, 1\n", id, next, i);
    fprintf(out, "  store i64 %s, ptr %%v%d\n  br label %%forcond%d\nforend%d:\n",
            next, counter, id, id);
    emit_store_local(held, "null");
    terminated = false;
}

static void emit_stmt(Node *nd) {
    if (terminated) return;
    Node *fn = curinfo->fn;
    bool is_main = strcmp(fn->name, "main") == 0;
    switch (nd->kind) {
        case ND_LET: {
            emit_store_local(nd->sym, emit_expr(nd->a));
            break;
        }
        case ND_ASSIGN: {
            if (nd->b) {
                emit_assign_item(nd);
                break;
            }
            if (strcmp(nd->op, "=") == 0) {
                emit_store_local(nd->sym, emit_expr(nd->a));
                break;
            }
            /* Read the variable first, as in `x = x + value`. */
            char *now = new_reg(), op[2] = {nd->op[0], 0};
            if (nd->type == TY_STR) {
                /* Append in place when nothing else holds the string. */
                char *right = emit_str_of(nd->a->type, emit_expr(nd->a)), *joined = new_reg();
                fprintf(out, "  %s = load ptr, ptr %%v%d\n", now, nd->sym);
                fprintf(out, "  %s = call ptr @ondra.append(ptr %s, ptr %s)\n", joined, now, right);
                fprintf(out, "  store ptr %s, ptr %%v%d\n", joined, nd->sym);
                emit_release(TY_STR, right);
                break;
            }
            fprintf(out, "  %s = load i64, ptr %%v%d\n", now, nd->sym);
            char *right = emit_expr(nd->a);
            emit_store_local(nd->sym, emit_op(op, TY_INT, TY_INT, now, TY_INT, right, nd->line));
            break;
        }
        case ND_RETURN: {
            if (fn->type == TY_NONE) {
                if (nd->a) emit_expr(nd->a);
                emit_release_locals();
                fprintf(out, is_main ? "  ret i32 0\n" : "  ret void\n");
            } else {
                char *value = emit_expr(nd->a);
                emit_release_locals();
                fprintf(out, "  ret %s %s\n", llvm_type(fn->type), value);
            }
            terminated = true;
            break;
        }
        case ND_IF: {
            int id = label_counter++;
            char *cond = emit_expr(nd->a);
            fprintf(out, "  br i1 %s, label %%then%d, label %%else%d\n",
                    cond, id, id);
            fprintf(out, "then%d:\n", id);
            terminated = false;
            emit_block(nd->b);
            if (!terminated) fprintf(out, "  br label %%endif%d\n", id);
            fprintf(out, "else%d:\n", id);
            terminated = false;
            if (nd->c) emit_block(nd->c);
            if (!terminated) fprintf(out, "  br label %%endif%d\n", id);
            fprintf(out, "endif%d:\n", id);
            terminated = false;
            break;
        }
        case ND_WHILE: {
            int id = label_counter++;
            fprintf(out, "  br label %%whilecond%d\n", id);
            fprintf(out, "whilecond%d:\n", id);
            terminated = false;
            char *cond = emit_expr(nd->a);
            fprintf(out, "  br i1 %s, label %%whilebody%d, label %%whileend%d\n",
                    cond, id, id);
            fprintf(out, "whilebody%d:\n", id);
            terminated = false;
            emit_loop_body(nd->b, xasprintf("whileend%d", id), xasprintf("whilecond%d", id));
            if (!terminated) fprintf(out, "  br label %%whilecond%d\n", id);
            fprintf(out, "whileend%d:\n", id);
            terminated = false;
            break;
        }
        case ND_FOR: {
            if (!nd->c) {
                emit_for_list(nd);
                break;
            }
            int id = label_counter++, var = nd->sym, counter = var + 1, end = var + 2;
            char *from = emit_expr(nd->a);
            char *to = emit_expr(nd->c);
            fprintf(out, "  store i64 %s, ptr %%v%d\n", from, counter);
            fprintf(out, "  store i64 %s, ptr %%v%d\n", to, end);
            fprintf(out, "  br label %%forcond%d\nforcond%d:\n", id, id);
            char *i = new_reg(), *n = new_reg(), *more = new_reg();
            fprintf(out, "  %s = load i64, ptr %%v%d\n", i, counter);
            fprintf(out, "  %s = load i64, ptr %%v%d\n", n, end);
            fprintf(out, "  %s = icmp slt i64 %s, %s\n", more, i, n);
            fprintf(out, "  br i1 %s, label %%forbody%d, label %%forend%d\n", more, id, id);
            fprintf(out, "forbody%d:\n", id);
            fprintf(out, "  store i64 %s, ptr %%v%d\n", i, var);
            terminated = false;
            emit_loop_body(nd->b, xasprintf("forend%d", id), xasprintf("forstep%d", id));
            if (!terminated) fprintf(out, "  br label %%forstep%d\n", id);
            fprintf(out, "forstep%d:\n", id);
            char *next = new_reg();  /* cannot overflow: the counter is below the end */
            fprintf(out, "  %s = add nsw i64 %s, 1\n", next, i);
            fprintf(out, "  store i64 %s, ptr %%v%d\n", next, counter);
            fprintf(out, "  br label %%forcond%d\nforend%d:\n", id, id);
            terminated = false;
            break;
        }
        case ND_BREAK:
        case ND_CONTINUE:
            fprintf(out, "  br label %%%s\n",
                    nd->kind == ND_BREAK ? break_label : continue_label);
            terminated = true;
            break;
        case ND_ASSERT: {
            int id = label_counter++;
            char *ok = emit_expr(nd->a);
            fprintf(out, "  br i1 %s, label %%assertok%d, label %%assertbad%d\n", ok, id, id);
            fprintf(out, "assertbad%d:\n", id);
            fprintf(out, "  call void @ondra.trap(ptr @.trap_assert, i32 %d)\n", nd->line);
            fprintf(out, "  unreachable\nassertok%d:\n", id);
            break;
        }
        case ND_EXPR:
            emit_release(nd->a->type, emit_expr(nd->a));
            break;
        default:
            die_at(nd->line, nd->col, "internal: cannot emit this statement");
    }
}

static void emit_block(Node *block) {
    for (Node *stmt = block->a; stmt; stmt = stmt->next)
        emit_stmt(stmt);
}

static void emit_fn(FnInfo *info) {
    curinfo = info;
    Node *fn = info->fn;
    bool is_main = strcmp(fn->name, "main") == 0;
    reg_counter = 0;
    terminated = false;
    if (is_main) {
        fprintf(out, "define i32 @main() {\nentry:\n");
    } else {
        fprintf(out, "define %s @ondra_%s(", llvm_type(fn->type), fn->name);
        int i = 0;
        for (Node *p = fn->a; p; p = p->next, i++) {
            if (i) fprintf(out, ", ");
            fprintf(out, "%s %%arg%d", llvm_type(p->type), i);
        }
        fprintf(out, ") {\nentry:\n");
    }
    for (int i = 0; i < info->nlocals; i++)
        fprintf(out, "  %%v%d = alloca %s\n", i, llvm_type(info->locals[i].type));
    for (int i = 0; i < info->nlocals; i++)
        if (info->locals[i].owned) fprintf(out, "  store ptr null, ptr %%v%d\n", i);
    int i = 0;
    for (Node *p = fn->a; p; p = p->next, i++) {
        fprintf(out, "  store %s %%arg%d, ptr %%v%d\n", llvm_type(p->type), i, i);
        if (info->locals[i].owned) emit_retain(p->type, xasprintf("%%arg%d", i));
    }
    emit_block(fn->b);
    if (!terminated) {
        if (fn->type == TY_NONE) {
            emit_release_locals();
            fprintf(out, is_main ? "  ret i32 0\n" : "  ret void\n");
        } else {
            fprintf(out, "  unreachable\n");  /* always_returns() proved it */
        }
    }
    fprintf(out, "}\n\n");
}

/* Checked arithmetic. alwaysinline keeps the good path as fast as plain
   instructions plus one never-taken branch. */
static void emit_checked_math(void) {
    fprintf(out,
        "declare i32 @fflush(ptr)\n"
        "declare i32 @dprintf(i32, ptr, ...)\n"
        "declare void @exit(i32) noreturn\n"
        "define internal void @ondra.trap(ptr %%msg, i32 %%line) noreturn cold noinline {\n"
        "  %%a = call i32 @fflush(ptr null)\n"
        "  %%b = call i32 (i32, ptr, ...) @dprintf(i32 2, ptr @.trap_fmt, ptr @.source_name, i32 %%line, ptr %%msg)\n"
        "  call void @exit(i32 1)\n"
        "  unreachable\n"
        "}\n\n");
    static const char *names[] = {"add", "sub", "mul"};
    /* WebAssembly has no 128-bit multiply, which the overflow check needs.
       Two factors that fit in 32 bits cannot overflow; others are checked by
       dividing back. optnone stops LLVM from turning that check back into
       the 128-bit multiply. */
    if (wasm)
        fputs(
            "define internal i64 @ondra.mul(i64 %a, i64 %b, i32 %line) alwaysinline {\n"
            "  %a1 = add i64 %a, 2147483648\n"
            "  %b1 = add i64 %b, 2147483648\n"
            "  %both = or i64 %a1, %b1\n"
            "  %small = icmp ult i64 %both, 4294967296\n"
            "  br i1 %small, label %fast, label %slow\n"
            "fast:\n"
            "  %v = mul nsw i64 %a, %b\n"
            "  ret i64 %v\n"
            "slow:\n"
            "  %w = call i64 @ondra.mul_big(i64 %a, i64 %b, i32 %line)\n"
            "  ret i64 %w\n"
            "}\n\n"
            "define internal i64 @ondra.mul_big(i64 %a, i64 %b, i32 %line) noinline optnone {\n"
            "  %v = mul i64 %a, %b\n"
            "  %zero = icmp eq i64 %a, 0\n"
            "  br i1 %zero, label %ok, label %minus\n"
            "minus:\n" /* smallest int / -1 cannot be divided back */
            "  %m = icmp eq i64 %a, -1\n"
            "  %least = icmp eq i64 %b, -9223372036854775808\n"
            "  %worst = and i1 %m, %least\n"
            "  br i1 %worst, label %bad, label %back\n"
            "back:\n"
            "  %q = sdiv i64 %v, %a\n"
            "  %same = icmp eq i64 %q, %b\n"
            "  br i1 %same, label %ok, label %bad\n"
            "bad:\n"
            "  call void @ondra.trap(ptr @.trap_overflow, i32 %line)\n"
            "  unreachable\n"
            "ok:\n"
            "  ret i64 %v\n"
            "}\n\n", out);
    for (int i = 0; i < (wasm ? 2 : 3); i++)
        fprintf(out,
            "declare {i64, i1} @llvm.s%s.with.overflow.i64(i64, i64)\n"
            "define internal i64 @ondra.%s(i64 %%a, i64 %%b, i32 %%line) alwaysinline {\n"
            "  %%p = call {i64, i1} @llvm.s%s.with.overflow.i64(i64 %%a, i64 %%b)\n"
            "  %%v = extractvalue {i64, i1} %%p, 0\n"
            "  %%o = extractvalue {i64, i1} %%p, 1\n"
            "  br i1 %%o, label %%bad, label %%ok\n"
            "bad:\n"
            "  call void @ondra.trap(ptr @.trap_overflow, i32 %%line)\n"
            "  unreachable\n"
            "ok:\n"
            "  ret i64 %%v\n"
            "}\n\n", names[i], names[i], names[i]);
    /* x / -1 is 0 - x (which may overflow) and x %% -1 is 0; the CPU
       instruction itself is undefined for the smallest int. */
    for (int i = 0; i < 2; i++)
        fprintf(out,
            "define internal i64 @ondra.%s(i64 %%a, i64 %%b, i32 %%line) alwaysinline {\n"
            "  %%z = icmp eq i64 %%b, 0\n"
            "  br i1 %%z, label %%bad, label %%nonzero\n"
            "bad:\n"
            "  call void @ondra.trap(ptr @.trap_div, i32 %%line)\n"
            "  unreachable\n"
            "nonzero:\n"
            "  %%m = icmp eq i64 %%b, -1\n"
            "  br i1 %%m, label %%minus, label %%plain\n"
            "minus:\n"
            "  %%n = %s\n"
            "  ret i64 %%n\n"
            "plain:\n"
            "  %%v = %s i64 %%a, %%b\n"
            "  ret i64 %%v\n"
            "}\n\n", i ? "mod" : "div",
            i ? "add i64 0, 0" : "call i64 @ondra.sub(i64 0, i64 %a, i32 %line)",
            i ? "srem" : "sdiv");
}

/* Strings and lists. Counts are freed the moment the last holder lets go, so
   there is no garbage collector. List types nest to a fixed depth, so a list
   can never contain itself and counting cannot miss anything. */
static void emit_heap_runtime(void) {
    fputs(
        "declare ptr @realloc(ptr, i64)\n"
        "declare void @free(ptr)\n"
        "declare ptr @memcpy(ptr, ptr, i64)\n"
        /* headers and list items never overlap; saying so keeps loops fast */
        "!0 = !{!\"ondra\"}\n"
        "!1 = !{!\"header\", !0}\n"
        "!2 = !{!\"item\", !0}\n"
        "!3 = !{!1, !1, i64 0}\n"
        "!4 = !{!2, !2, i64 0}\n\n"
        "define internal ptr @ondra.alloc(ptr %old, i64 %size) {\n"
        "  %p = call ptr @realloc(ptr %old, i64 %size)\n"
        "  %bad = icmp eq ptr %p, null\n"
        "  br i1 %bad, label %oom, label %ok\n"
        "oom:\n"
        "  call void @ondra.trap(ptr @.trap_memory, i32 0)\n"
        "  unreachable\n"
        "ok:\n"
        "  ret ptr %p\n"
        "}\n\n"
        /* str: header {count, length, capacity} just before the bytes */
        "define internal ptr @ondra.str_new(i64 %len, i64 %cap) {\n"
        "  %size = add i64 %cap, 25\n"
        "  %h = call ptr @ondra.alloc(ptr null, i64 %size)\n"
        "  store i64 1, ptr %h, !tbaa !3\n"
        "  %lp = getelementptr i8, ptr %h, i64 8\n"
        "  store i64 %len, ptr %lp, !tbaa !3\n"
        "  %cp = getelementptr i8, ptr %h, i64 16\n"
        "  store i64 %cap, ptr %cp, !tbaa !3\n"
        "  %s = getelementptr i8, ptr %h, i64 24\n"
        "  %e = getelementptr i8, ptr %s, i64 %len\n"
        "  store i8 0, ptr %e\n"
        "  ret ptr %s\n"
        "}\n\n"
        "define internal void @ondra.retain_str(ptr %s) alwaysinline {\n"
        "  %h = getelementptr i8, ptr %s, i64 -24\n"
        "  %n = load i64, ptr %h, !tbaa !3\n"
        "  %counted = icmp sgt i64 %n, 0\n"
        "  br i1 %counted, label %add, label %done\n"
        "add:\n"
        "  %m = add i64 %n, 1\n"
        "  store i64 %m, ptr %h, !tbaa !3\n"
        "  br label %done\n"
        "done:\n"
        "  ret void\n"
        "}\n\n"
        "define internal void @ondra.release_str(ptr %s) {\n"
        "  %none = icmp eq ptr %s, null\n"
        "  br i1 %none, label %done, label %look\n"
        "look:\n"
        "  %h = getelementptr i8, ptr %s, i64 -24\n"
        "  %n = load i64, ptr %h, !tbaa !3\n"
        "  %counted = icmp sgt i64 %n, 0\n"
        "  br i1 %counted, label %sub, label %done\n"
        "sub:\n"
        "  %last = icmp eq i64 %n, 1\n"
        "  br i1 %last, label %drop, label %keep\n"
        "drop:\n"
        "  call void @free(ptr %h)\n"
        "  ret void\n"
        "keep:\n"
        "  %m = sub i64 %n, 1\n"
        "  store i64 %m, ptr %h, !tbaa !3\n"
        "  br label %done\n"
        "done:\n"
        "  ret void\n"
        "}\n\n"
        "define internal i64 @ondra.str_bytes(ptr %s) alwaysinline {\n"
        "  %p = getelementptr i8, ptr %s, i64 -16\n"
        "  %n = load i64, ptr %p, !tbaa !3\n"
        "  ret i64 %n\n"
        "}\n\n"
        "define internal ptr @ondra.join(ptr %a, i64 %la, ptr %b, i64 %lb, i64 %cap) {\n"
        "  %len = add i64 %la, %lb\n"
        "  %s = call ptr @ondra.str_new(i64 %len, i64 %cap)\n"
        "  %x = call ptr @memcpy(ptr %s, ptr %a, i64 %la)\n"
        "  %t = getelementptr i8, ptr %s, i64 %la\n"
        "  %y = call ptr @memcpy(ptr %t, ptr %b, i64 %lb)\n"
        "  ret ptr %s\n"
        "}\n\n"
        "define internal ptr @ondra.concat(ptr %a, ptr %b) {\n"
        "  %la = call i64 @ondra.str_bytes(ptr %a)\n"
        "  %lb = call i64 @ondra.str_bytes(ptr %b)\n"
        "  %len = add i64 %la, %lb\n"
        "  %s = call ptr @ondra.join(ptr %a, i64 %la, ptr %b, i64 %lb, i64 %len)\n"
        "  ret ptr %s\n"
        "}\n\n"
        /* a is owned and replaced by the result; b is only read */
        "define internal ptr @ondra.append(ptr %a, ptr %b) {\n"
        "  %la = call i64 @ondra.str_bytes(ptr %a)\n"
        "  %lb = call i64 @ondra.str_bytes(ptr %b)\n"
        "  %len = add i64 %la, %lb\n"
        "  %h = getelementptr i8, ptr %a, i64 -24\n"
        "  %n = load i64, ptr %h, !tbaa !3\n"
        "  %cp = getelementptr i8, ptr %a, i64 -8\n"
        "  %cap = load i64, ptr %cp, !tbaa !3\n"
        "  %mine = icmp eq i64 %n, 1\n"
        "  %fits = icmp sle i64 %len, %cap\n"
        "  %inplace = and i1 %mine, %fits\n"
        "  br i1 %inplace, label %fast, label %slow\n"
        "fast:\n"
        "  %t = getelementptr i8, ptr %a, i64 %la\n"
        "  %y = call ptr @memcpy(ptr %t, ptr %b, i64 %lb)\n"
        "  %e = getelementptr i8, ptr %a, i64 %len\n"
        "  store i8 0, ptr %e\n"
        "  %lp = getelementptr i8, ptr %a, i64 -16\n"
        "  store i64 %len, ptr %lp, !tbaa !3\n"
        "  ret ptr %a\n"
        "slow:\n"
        "  %room = mul i64 %len, 2\n"
        "  %s = call ptr @ondra.join(ptr %a, i64 %la, ptr %b, i64 %lb, i64 %room)\n"
        "  call void @ondra.release_str(ptr %a)\n"
        "  ret ptr %s\n"
        "}\n\n"
        "define internal ptr @ondra.str_int(i64 %v) {\n"
        "  %s = call ptr @ondra.str_new(i64 0, i64 24)\n"
        "  %n = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %s, i64 25, ptr @.fmt_num, i64 %v)\n"
        "  %len = sext i32 %n to i64\n"
        "  %lp = getelementptr i8, ptr %s, i64 -16\n"
        "  store i64 %len, ptr %lp, !tbaa !3\n"
        "  ret ptr %s\n"
        "}\n\n"
        /* characters, not bytes: skip UTF-8 continuation bytes */
        "define internal i64 @ondra.len_str(ptr %s) {\n"
        "entry:\n"
        "  %bytes = call i64 @ondra.str_bytes(ptr %s)\n"
        "  br label %loop\n"
        "loop:\n"
        "  %i = phi i64 [0, %entry], [%i2, %body]\n"
        "  %n = phi i64 [0, %entry], [%n2, %body]\n"
        "  %more = icmp slt i64 %i, %bytes\n"
        "  br i1 %more, label %body, label %done\n"
        "body:\n"
        "  %p = getelementptr i8, ptr %s, i64 %i\n"
        "  %c = load i8, ptr %p\n"
        "  %top = and i8 %c, -64\n"
        "  %starts = icmp ne i8 %top, -128\n"
        "  %one = zext i1 %starts to i64\n"
        "  %n2 = add i64 %n, %one\n"
        "  %i2 = add i64 %i, 1\n"
        "  br label %loop\n"
        "done:\n"
        "  ret i64 %n\n"
        "}\n\n"
        /* list: {count, length, capacity, items}; every item takes 8 bytes */
        "define internal ptr @ondra.list_new(i64 %cap) {\n"
        "  %l = call ptr @ondra.alloc(ptr null, i64 32)\n"
        "  store i64 1, ptr %l, !tbaa !3\n"
        "  %lp = getelementptr i8, ptr %l, i64 8\n"
        "  store i64 0, ptr %lp, !tbaa !3\n"
        "  %cp = getelementptr i8, ptr %l, i64 16\n"
        "  store i64 %cap, ptr %cp, !tbaa !3\n"
        "  %dp = getelementptr i8, ptr %l, i64 24\n"
        "  store ptr null, ptr %dp, !tbaa !3\n"
        "  %empty = icmp eq i64 %cap, 0\n"
        "  br i1 %empty, label %done, label %room\n"
        "room:\n"
        "  %size = mul i64 %cap, 8\n"
        "  %d = call ptr @ondra.alloc(ptr null, i64 %size)\n"
        "  store ptr %d, ptr %dp, !tbaa !3\n"
        "  br label %done\n"
        "done:\n"
        "  ret ptr %l\n"
        "}\n\n"
        "define internal void @ondra.retain_list(ptr %l) alwaysinline {\n"
        "  %n = load i64, ptr %l, !tbaa !3\n"
        "  %m = add i64 %n, 1\n"
        "  store i64 %m, ptr %l, !tbaa !3\n"
        "  ret void\n"
        "}\n\n"
        "define internal i64 @ondra.len_list(ptr %l) alwaysinline {\n"
        "  %lp = getelementptr i8, ptr %l, i64 8\n"
        "  %n = load i64, ptr %lp, !tbaa !3\n"
        "  ret i64 %n\n"
        "}\n\n"
        /* unsigned compare: a negative index is out of range too */
        "define internal ptr @ondra.slot(ptr %l, i64 %i, i32 %line) alwaysinline {\n"
        "  %n = call i64 @ondra.len_list(ptr %l)\n"
        "  %ok = icmp ult i64 %i, %n\n"
        "  br i1 %ok, label %good, label %bad\n"
        "bad:\n"
        "  call void @ondra.trap(ptr @.trap_index, i32 %line)\n"
        "  unreachable\n"
        "good:\n"
        "  %dp = getelementptr i8, ptr %l, i64 24\n"
        "  %d = load ptr, ptr %dp, !tbaa !3\n"
        "  %s = getelementptr i64, ptr %d, i64 %i\n"
        "  ret ptr %s\n"
        "}\n\n"
        "define internal void @ondra.more_room(ptr %l) noinline {\n"
        "  %cp = getelementptr i8, ptr %l, i64 16\n"
        "  %cap = load i64, ptr %cp, !tbaa !3\n"
        "  %twice = mul i64 %cap, 2\n"
        "  %small = icmp slt i64 %twice, 4\n"
        "  %new = select i1 %small, i64 4, i64 %twice\n"
        "  %dp = getelementptr i8, ptr %l, i64 24\n"
        "  %d = load ptr, ptr %dp, !tbaa !3\n"
        "  %size = mul i64 %new, 8\n"
        "  %d2 = call ptr @ondra.alloc(ptr %d, i64 %size)\n"
        "  store ptr %d2, ptr %dp, !tbaa !3\n"
        "  store i64 %new, ptr %cp, !tbaa !3\n"
        "  ret void\n"
        "}\n\n"
        /* makes the list one longer and returns the new, unset slot */
        "define internal ptr @ondra.grow(ptr %l) alwaysinline {\n"
        "  %lp = getelementptr i8, ptr %l, i64 8\n"
        "  %n = load i64, ptr %lp, !tbaa !3\n"
        "  %cp = getelementptr i8, ptr %l, i64 16\n"
        "  %cap = load i64, ptr %cp, !tbaa !3\n"
        "  %full = icmp eq i64 %n, %cap\n"
        "  br i1 %full, label %more, label %ok\n"
        "more:\n"
        "  call void @ondra.more_room(ptr %l)\n"
        "  br label %ok\n"
        "ok:\n"
        "  %m = add i64 %n, 1\n"
        "  store i64 %m, ptr %lp, !tbaa !3\n"
        "  %dp = getelementptr i8, ptr %l, i64 24\n"
        "  %d = load ptr, ptr %dp, !tbaa !3\n"
        "  %s = getelementptr i64, ptr %d, i64 %n\n"
        "  ret ptr %s\n"
        "}\n\n", out);
    for (int i = 0; i < nlist_types; i++) {
        fprintf(out,
            "define internal void @ondra.release_list%d(ptr %%l) {\n"
            "  %%none = icmp eq ptr %%l, null\n"
            "  br i1 %%none, label %%done, label %%look\n"
            "look:\n"
            "  %%n = load i64, ptr %%l, !tbaa !3\n"
            "  %%m = sub i64 %%n, 1\n"
            "  store i64 %%m, ptr %%l, !tbaa !3\n"
            "  %%last = icmp eq i64 %%m, 0\n"
            "  br i1 %%last, label %%drop, label %%done\n"
            "drop:\n"
            "  %%dp = getelementptr i8, ptr %%l, i64 24\n"
            "  %%d = load ptr, ptr %%dp, !tbaa !3\n", i);
        if (is_managed(list_elems[i])) {
            fprintf(out,
                "  %%len = call i64 @ondra.len_list(ptr %%l)\n"
                "  br label %%loop\n"
                "loop:\n"
                "  %%i = phi i64 [0, %%drop], [%%i2, %%body]\n"
                "  %%more = icmp slt i64 %%i, %%len\n"
                "  br i1 %%more, label %%body, label %%gone\n"
                "body:\n"
                "  %%s = getelementptr i64, ptr %%d, i64 %%i\n"
                "  %%x = load ptr, ptr %%s, !tbaa !4\n");
            emit_release(list_elems[i], "%x");
            fprintf(out, "  %%i2 = add i64 %%i, 1\n  br label %%loop\ngone:\n");
        }
        fprintf(out,
            "  call void @free(ptr %%d)\n"
            "  call void @free(ptr %%l)\n"
            "  br label %%done\n"
            "done:\n"
            "  ret void\n"
            "}\n\n");
    }
}

/* `ondrac test`: main(argc) runs test number argc - 1, so each test gets a
   fresh process and a failing one cannot hide the rest. */
static void emit_test_main(void) {
    fprintf(out, "define i32 @main(i32 %%argc, ptr %%argv) {\nentry:\n"
                 "  switch i32 %%argc, label %%done [\n");
    int n = 0;
    for (int i = 0; i < nfninfos; i++)
        if (fninfos[i].fn->is_test) { fprintf(out, "    i32 %d, label %%t%d\n", n + 1, n); n++; }
    fprintf(out, "  ]\n");
    n = 0;
    for (int i = 0; i < nfninfos; i++)
        if (fninfos[i].fn->is_test) {
            fprintf(out, "t%d:\n  call void @ondra_%s()\n  br label %%done\n",
                    n, fninfos[i].fn->name);
            n++;
        }
    fprintf(out, "done:\n  ret i32 0\n}\n");
}

static void emit_program(Node *program, FILE *dest) {
    out = dest;
    collect_strings(program);
    fprintf(out, "; generated by ondrac %s - do not edit\n", ONDRA_VERSION);
    if (wasm) fprintf(out, "target triple = \"wasm32-unknown-unknown\"\n");
    else
#if defined(__APPLE__) && defined(__aarch64__)
    fprintf(out, "target triple = \"arm64-apple-darwin\"\n");
#elif defined(__APPLE__)
    fprintf(out, "target triple = \"x86_64-apple-darwin\"\n");
#elif defined(__linux__) && defined(__aarch64__)
    fprintf(out, "target triple = \"aarch64-unknown-linux-gnu\"\n");
#elif defined(__linux__)
    fprintf(out, "target triple = \"x86_64-unknown-linux-gnu\"\n");
#endif
    ;
    fprintf(out, "declare i32 @printf(ptr, ...)\n");
    fprintf(out, "declare i32 @snprintf(ptr, i64, ptr, ...)\n");
    fprintf(out, "declare i32 @strcmp(ptr, ptr)\n\n");
    fprintf(out, "@.fmt_int = private unnamed_addr constant [6 x i8] c\"%%lld\\0A\\00\"\n");
    fprintf(out, "@.fmt_str = private unnamed_addr constant [4 x i8] c\"%%s\\0A\\00\"\n");
    emit_message("fmt_num", "%lld");
    emit_str_object("true_str", "true");
    emit_str_object("false_str", "false");
    for (int i = 0; i < nstrings; i++)
        emit_str_object(xasprintf("str%d", i), string_literals[i]->str);
    emit_message("trap_fmt", "%s:%d: error: %s\n");
    emit_message("trap_overflow", "integer overflow");
    emit_message("trap_div", "division by zero");
    emit_message("trap_index", "list index out of range");
    emit_message("trap_memory", "out of memory");
    emit_message("trap_assert", "assertion failed");
    emit_message("source_name", source_name);
    fprintf(out, "\n");
    emit_checked_math();
    emit_heap_runtime();
    for (int i = 0; i < nfninfos; i++) {
        bool is_main = strcmp(fninfos[i].fn->name, "main") == 0;
        if (test_mode ? !is_main : !fninfos[i].fn->is_test)
            emit_fn(&fninfos[i]);
    }
    if (test_mode) emit_test_main();
}

/* ------------------------------------------------------------------ CLI */

static char *read_file_sized(const char *path, size_t *length) {
    FILE *fh = fopen(path, "rb");
    if (!fh) die("cannot read %s", path);
    fseek(fh, 0, SEEK_END);
    long size = ftell(fh);
    fseek(fh, 0, SEEK_SET);
    char *buf = xmalloc((size_t)size + 1);
    if (size > 0 && fread(buf, 1, (size_t)size, fh) != (size_t)size)
        die("cannot read %s", path);
    buf[size] = '\0';
    fclose(fh);
    if (length) *length = (size_t)size;
    return buf;
}

static char *read_file(const char *path) {
    return read_file_sized(path, NULL);
}

/* Formatting changes only whitespace between lexer tokens. Keep source spelling
   for strings, numbers and comments, and preserve line boundaries so comments
   cannot consume code. Compact blocks and one blank line are part of the style. */
typedef struct {
    char *text;
    size_t len, cap;
} FormatBuffer;

static void format_append(FormatBuffer *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2;
        b->text = xrealloc(b->text, b->cap);
    }
    memcpy(b->text + b->len, s, n);
    b->len += n;
    b->text[b->len] = '\0';
}

static bool format_is(Token *t, const char *s) {
    return t && t->kind == TK_SYM && strcmp(t->text, s) == 0;
}

static bool format_operator(Token *t) {
    return t && t->kind == TK_SYM &&
           (strchr("+-*/%=<>!", t->text[0]) ||
            strcmp(t->text, "&&") == 0 || strcmp(t->text, "||") == 0 ||
            strcmp(t->text, "|>") == 0);
}

static char *format_source(const char *source) {
    FormatBuffer b = {0};
    Token *previous = NULL;
    Token *previous_code = NULL;
    bool previous_unary = false;
    int depth = 0, source_line = 1;
    const char *line_start = source;
    for (int i = 0; i < ntokens && tokens[i].kind != TK_EOF; i++) {
        Token *t = &tokens[i];
        while (source_line < t->line) {
            const char *newline = strchr(line_start, '\n');
            if (!newline) die("internal: missing source line");
            line_start = newline + 1;
            source_line++;
        }
        bool new_line = !previous || previous->line != t->line;
        if (new_line) {
            if (previous) {
                format_append(&b, "\n", 1);
                if (t->line > previous->line + 1) format_append(&b, "\n", 1);
            }
            int indent = depth - (format_is(t, "}") ? 1 : 0);
            for (int j = 0; j < indent; j++) format_append(&b, "  ", 2);
        }
        /* Comments affect layout, but do not change expression context. */
        bool unary = (format_is(t, "-") || format_is(t, "!")) &&
            (!previous_code || format_operator(previous_code) ||
             format_is(previous_code, "(") || format_is(previous_code, "[") ||
             format_is(previous_code, ",") || format_is(previous_code, "{") ||
             (previous_code->kind == TK_IDENT &&
              (strcmp(previous_code->text, "return") == 0 ||
               strcmp(previous_code->text, "if") == 0 ||
               strcmp(previous_code->text, "while") == 0 ||
               strcmp(previous_code->text, "assert") == 0 ||
               strcmp(previous_code->text, "and") == 0 ||
               strcmp(previous_code->text, "or") == 0 ||
               strcmp(previous_code->text, "not") == 0)));
        bool space = previous && !new_line;
        if (space) {
            if (format_is(t, ")") || format_is(t, "]") ||
                format_is(t, ",") || format_is(t, ";") ||
                format_is(t, ":") || format_is(t, ".") ||
                format_is(previous, "(") || format_is(previous, "[") ||
                format_is(previous, "@") || format_is(previous, ".") ||
                previous_unary)
                space = false;
            if (format_is(t, "(") || format_is(t, "[")) {
                space = format_is(previous, ",") || format_operator(previous) ||
                    (previous->kind == TK_IDENT &&
                     (strcmp(previous->text, "return") == 0 ||
                      strcmp(previous->text, "if") == 0 ||
                      strcmp(previous->text, "while") == 0 ||
                      strcmp(previous->text, "assert") == 0 ||
                      strcmp(previous->text, "in") == 0 ||
                      strcmp(previous->text, "and") == 0 ||
                      strcmp(previous->text, "or") == 0 ||
                      strcmp(previous->text, "not") == 0));
                if (previous_unary) space = false;
            }
            if (t->kind == TK_COMMENT) space = true;
        }
        if (space) format_append(&b, " ", 1);
        const char *raw = line_start + t->col - 1;
        size_t length = strlen(t->text);
        if (t->kind == TK_STR) {
            const char *end = raw + 1;
            while (*end && *end != '"') {
                if (*end == '\\' && end[1]) end++;
                end++;
            }
            length = (size_t)(end - raw) + 1;
        }
        format_append(&b, raw, length);
        if (format_is(t, "{")) depth++;
        if (format_is(t, "}")) depth--;
        previous = t;
        if (t->kind != TK_COMMENT) previous_code = t;
        previous_unary = unary;
    }
    if (previous) format_append(&b, "\n", 1);
    if (!b.text) return xstrdup("");
    return b.text;
}

static int format_file(const char *path, bool check_only) {
    /* Read and atomically replace the same resolved file, not a symlink to it. */
    char *resolved = realpath(path, NULL);
    if (!resolved) die("cannot read %s", path);
    size_t source_length;
    char *source = read_file_sized(resolved, &source_length);
    if (memchr(source, '\0', source_length))
        die("embedded NUL byte in %s", path);
    /* Validate syntax before opening the file for writing. The ordinary parser
       sees its usual comment-free stream; the second lex retains comments. */
    lex(source);
    parse_program();
    for (int i = 0; i < ntokens; i++) free(tokens[i].text);
    ntokens = 0;
    keep_comments = true;
    lex(source);
    char *formatted = format_source(source);
    bool changed = strcmp(source, formatted) != 0;
    if (check_only) {
        if (changed) fprintf(stderr, "%s: needs formatting\n", path);
        free(resolved);
        return changed ? 1 : 0;
    }
    if (changed) {
        struct stat original;
        if (stat(resolved, &original) != 0) die("cannot read %s", path);
        const char *slash = strrchr(resolved, '/');
        char *temporary = xasprintf("%.*s/.ondrac-tmp-XXXXXX",
                                    (int)(slash - resolved), resolved);
        int fd = mkstemp(temporary);
        if (fd < 0) die("cannot write %s", path);
        FILE *dest = fdopen(fd, "wb");
        if (!dest) {
            close(fd);
            unlink(temporary);
            die("cannot write %s", path);
        }
        size_t length = strlen(formatted);
        bool failed = fwrite(formatted, 1, length, dest) != length;
        if (fchmod(fd, original.st_mode & 0777) != 0) failed = true;
        if (fclose(dest) != 0) failed = true;
        if (!failed && rename(temporary, resolved) != 0) failed = true;
        if (failed) {
            unlink(temporary);
            die("cannot write %s", path);
        }
        free(temporary);
    }
    free(resolved);
    return 0;
}

static char *shell_quote(const char *s) {
    size_t cap = strlen(s) * 4 + 3;
    char *outbuf = xmalloc(cap);
    char *w = outbuf;
    *w++ = '\'';
    for (const char *p = s; *p; p++) {
        if (*p == '\'') {
            memcpy(w, "'\\''", 4);
            w += 4;
        } else {
            *w++ = *p;
        }
    }
    *w++ = '\'';
    *w = '\0';
    return outbuf;
}

static void usage(void) {
    fprintf(stderr,
        "ondrac %s - the Ondra compiler\n"
        "usage:\n"
        "  ondrac build <file.ondra> [-o <output>] [--emit-llvm <file.ll>]\n"
        "  ondrac build <file.ondra> --target wasm [-o <output.wasm>]\n"
        "  ondrac run <file.ondra>\n"
        "  ondrac check <file.ondra>\n"
        "  ondrac fmt [--check] <file.ondra>\n"
        "  ondrac test <file.ondra>\n"
        "  ondrac emit-llvm <file.ondra> [-o <file.ll>]\n"
        "  ondrac --version\n",
        ONDRA_VERSION);
}

/* Finds wasm-ld, the linker clang does not ship on a Mac. */
static const char *find_wasm_ld(void) {
    const char *chosen = getenv("ONDRA_WASM_LD");
    if (chosen && chosen[0]) return chosen;
    static const char *places[] = {
        "wasm-ld", "/opt/homebrew/opt/lld/bin/wasm-ld", "/opt/homebrew/opt/lld@21/bin/wasm-ld",
        "/opt/homebrew/opt/lld@20/bin/wasm-ld", "/usr/local/opt/lld/bin/wasm-ld",
        "/usr/local/opt/llvm@18/bin/wasm-ld", "/opt/homebrew/opt/llvm@18/bin/wasm-ld",
        "/usr/lib/llvm/bin/wasm-ld", NULL
    };
    for (int i = 0; places[i]; i++)
        if (system(xasprintf("command -v %s >/dev/null 2>&1", places[i])) == 0) return places[i];
    die("building for the web needs wasm-ld. On a Mac: brew install lld. "
        "On Linux: install the lld package. Or set ONDRA_WASM_LD to its path");
}

static bool can_target_wasm(const char *cc) {
    return system(xasprintf("%s --print-targets 2>/dev/null | grep -q wasm32", shell_quote(cc))) == 0;
}

/* The clang in older Xcode versions cannot build for the web; look for another. */
static const char *find_wasm_cc(const char *cc) {
    if (can_target_wasm(cc)) return cc;
    static const char *places[] = {
        "/opt/homebrew/opt/llvm/bin/clang", "/usr/local/opt/llvm/bin/clang",
        "/opt/homebrew/opt/llvm@18/bin/clang", "/usr/local/opt/llvm@18/bin/clang", NULL
    };
    for (int i = 0; places[i]; i++)
        if (can_target_wasm(places[i])) return places[i];
    die("'%s' cannot build for the web. On a Mac, update Xcode's command line tools "
        "or run: brew install llvm. Or set ONDRA_CC to another clang", cc);
}

/* LLVM IR -> .wasm. Only @export functions (and main) are kept. */
static int link_wasm(const char *cc, const char *ir, const char *output) {
    const char *ld = find_wasm_ld();
    cc = find_wasm_cc(cc);
    char *object = xasprintf("%s.o", ir);
    int rc = system(xasprintf("%s --target=wasm32-unknown-unknown -Os -mbulk-memory -Wno-override-module "
                              "-x ir -c %s -o %s", shell_quote(cc), shell_quote(ir),
                              shell_quote(object)));
    if (rc == 0) {
        char *cmd = xasprintf("%s %s -o %s --no-entry --allow-undefined --strip-all",
                              shell_quote(ld), shell_quote(object), shell_quote(output));
        for (int i = 0; i < nfninfos; i++) {
            Node *fn = fninfos[i].fn;
            if (strcmp(fn->name, "main") == 0) cmd = xasprintf("%s --export=main", cmd);
            else if (fn->exported) cmd = xasprintf("%s --export=ondra_%s", cmd, fn->name);
        }
        rc = system(cmd);
    }
    unlink(object);
    return rc;
}

/* Runs each test block in its own process. Returns the exit code. */
static int run_tests(const char *exe) {
    char *cmd = shell_quote(exe);
    int run = 0, failed = 0;
    for (int i = 0; i < nfninfos; i++) {
        if (!fninfos[i].fn->is_test) continue;
        fflush(NULL);
        bool ok = system(cmd) == 0;
        printf("%s %s\n", ok ? "ok  " : "FAIL", fninfos[i].fn->str);
        run++;
        failed += !ok;
        cmd = xasprintf("%s x", cmd);
    }
    printf("%d passed, %d failed\n", run - failed, failed);
    return failed ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--version") == 0) {
        printf("ondrac %s\n", ONDRA_VERSION);
        return 0;
    }
    if (argc < 3) {
        usage();
        return 1;
    }
    const char *command = argv[1];
    if (strcmp(command, "fmt") == 0) {
        if (argc == 3 && strcmp(argv[2], "--check") != 0)
            return format_file(argv[2], false);
        if (argc == 4 && strcmp(argv[2], "--check") == 0)
            return format_file(argv[3], true);
        if (argc == 4 && strcmp(argv[3], "--check") == 0)
            return format_file(argv[2], true);
        usage();
        return 1;
    }
    const char *input = argv[2];
    const char *output = NULL;
    const char *emit_llvm = NULL;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) output = argv[++i];
        else if (strcmp(argv[i], "--emit-llvm") == 0 && i + 1 < argc)
            emit_llvm = argv[++i];
        else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc &&
                 strcmp(argv[i + 1], "wasm") == 0) {
            wasm = true;
            i++;
        }
        else {
            usage();
            return 1;
        }
    }
    bool is_build = strcmp(command, "build") == 0;
    bool is_check = strcmp(command, "check") == 0;
    bool is_emit = strcmp(command, "emit-llvm") == 0;
    test_mode = strcmp(command, "test") == 0;
    bool is_run = strcmp(command, "run") == 0;
    source_name = input;
    if (!is_build && !is_run && !is_check && !is_emit && !test_mode) {
        usage();
        return 1;
    }

    if (wasm && !is_build && !is_emit) die("--target wasm works with build and emit-llvm");

    char *source = read_file(input);
    lex(source);
    Node *program = parse_program();
    check_program(program, (is_build && !wasm) || is_run);

    if (is_check) {
        for (int i = 0; i < nfninfos; i++) {
            Node *fn = fninfos[i].fn;
            if (fn->is_test) continue;
            printf("%s(): profile=%s%s%s\n", fn->name, profile_name(fn->profile),
                   fn->cap_io ? " caps=io" : fninfos[i].does_io ? " caps=io (inferred)" : "",
                   fn->no_alloc ? " no_alloc" : "");
        }
        printf("check ok\n");
        return 0;
    }

    if (is_emit) {
        FILE *dest = stdout;
        if (output) {
            dest = fopen(output, "w");
            if (!dest) die("cannot write %s", output);
        }
        emit_program(program, dest);
        if (output) fclose(dest);
        return 0;
    }

    /* build/run/test: emit LLVM IR, then clang -O2 to a native executable */
    char test_dir[] = "/tmp/ondrarunXXXXXX";
    if (test_mode || is_run) {
        if (!mkdtemp(test_dir)) die("cannot create a temporary folder");
        output = xasprintf("%s/program", test_dir);
    }
    if (!output) {
        const char *base = strrchr(input, '/');
        base = base ? base + 1 : input;
        char *name = xstrdup(base);
        char *dot = strrchr(name, '.');
        if (dot && strcmp(dot, ".ondra") == 0) *dot = '\0';
        output = name[0] ? name : "a.out";
        if (wasm) output = xasprintf("%s.wasm", output);
    }
    const char *cc = getenv("ONDRA_CC");
    if (!cc || !cc[0]) cc = "clang";
    char *check_cc = xasprintf("command -v %s >/dev/null 2>&1", shell_quote(cc));
    if (system(check_cc) != 0) {
#if defined(__APPLE__)
        die("'%s' not found. Ondra uses clang to build programs. "
            "On a Mac, run: xcode-select --install", cc);
#elif defined(__linux__)
        die("'%s' not found. Ondra uses clang to build programs. "
            "On Linux, install clang with your package manager, "
            "for example: sudo apt install clang", cc);
#else
        die("'%s' not found. Ondra uses clang to build programs. "
            "Install clang and make sure it is on your PATH", cc);
#endif
    }

    char *ir_path = NULL;
    bool keep_ir = false;
    if (emit_llvm) {
        ir_path = xstrdup(emit_llvm);
        keep_ir = true;
    } else {
        char tmpl[] = "/tmp/ondracXXXXXX";
        int fd = mkstemp(tmpl);
        if (fd < 0) die("cannot create a temporary file");
        close(fd);
        ir_path = xstrdup(tmpl);
    }
    FILE *ir = fopen(ir_path, "w");
    if (!ir) die("cannot write %s", ir_path);
    emit_program(program, ir);
    fclose(ir);

    char *cmd = xasprintf("%s -O2 -Wno-override-module -x ir %s -o %s",
                          shell_quote(cc), shell_quote(ir_path),
                          shell_quote(output));
    int rc = wasm ? link_wasm(cc, ir_path, output) : system(cmd);
    if (!keep_ir) unlink(ir_path);
    if (test_mode || is_run) {
        int code = 1;
        if (rc == 0 && test_mode) code = run_tests(output);
        else if (rc == 0) code = system(shell_quote(output)) == 0 ? 0 : 1;
        unlink(output);
        rmdir(test_dir);
        if (rc != 0) die("clang failed to build the program");
        return code;
    }
    if (rc != 0) die("clang failed to build %s", output);
    printf("built %s\n", output);
    return 0;
}
