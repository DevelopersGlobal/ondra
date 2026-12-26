/*
 * ondrac - the Ondra compiler, v0.3.0 (tiny native subset)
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
 * Native subset today: int/str/bool/none, functions, let, assignment,
 * if/else, while, for-in-range, break/continue, recursion, print, string
 * concatenation, test blocks with assert, and the profile/capability/
 * @no_alloc checks (followed through every call). Function boundaries must be
 * typed (a native compiler needs that); locals are inferred.
 */

#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE  /* mkdtemp on macOS */

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ONDRA_VERSION "0.3.0"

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

typedef enum { TY_UNKNOWN, TY_INT, TY_STR, TY_BOOL, TY_NONE } Type;
typedef enum { PR_SCRIPT, PR_APP, PR_SYSTEM } Profile;

static const char *type_name(Type t) {
    switch (t) {
        case TY_INT: return "int";
        case TY_STR: return "str";
        case TY_BOOL: return "bool";
        case TY_NONE: return "none";
        default: return "unknown";
    }
}

static const char *llvm_type(Type t) {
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

typedef enum { TK_EOF, TK_IDENT, TK_INT, TK_STR, TK_SYM } TokenKind;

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
            while (i < n && src[i] != '\n') { i++; col++; }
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
                        default: c = src[j]; break;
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
    ND_EXPR, ND_CALL, ND_VAR, ND_INT, ND_STR, ND_BOOL, ND_BINARY, ND_UNARY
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
    if (eat_sym("[")) {  /* list[int] etc: not in the native subset yet */
        int depth = 1;
        while (depth > 0 && cur()->kind != TK_EOF) {
            if (at_sym("[")) depth++;
            else if (at_sym("]")) depth--;
            advance();
        }
        return TY_UNKNOWN;
    }
    if (strcmp(t->text, "int") == 0) return TY_INT;
    if (strcmp(t->text, "str") == 0) return TY_STR;
    if (strcmp(t->text, "bool") == 0) return TY_BOOL;
    if (strcmp(t->text, "none") == 0) return TY_NONE;
    return TY_UNKNOWN;  /* custom/record types: not in the native subset yet */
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
    if (at_kw("for")) {  /* for i in range(end) / range(start, end) */
        advance();
        Node *nd = new_node(ND_FOR, tok->line, tok->col);
        nd->name = xstrdup(expect_ident("a loop variable")->text);
        if (!at_kw("in"))
            die_at(cur()->line, cur()->col, "expected 'in', got '%s'", cur()->text);
        advance();
        Token *range = cur();
        if (!at_kw("range"))
            die_at(range->line, range->col,
                   "for loops only work over range(...) in the native subset");
        advance();
        expect_sym("(");
        nd->a = parse_expr();
        if (eat_sym(",")) {
            nd->c = parse_expr();
        } else {
            nd->c = nd->a;
            nd->a = new_node(ND_INT, range->line, range->col);
        }
        expect_sym(")");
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
        if (expr->kind != ND_VAR)
            die_at(expr->line, expr->col, "invalid assignment target");
        Node *nd = new_node(ND_ASSIGN, tok->line, tok->col);
        nd->name = expr->name;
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
    if (at_sym("[")) 
        die_at(tok->line, tok->col,
               "lists are not in the native subset yet (see reference/ interpreter)");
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
        if (at_sym(".") || at_sym("["))
            die_at(cur()->line, cur()->col,
                   "field/index access is not in the native subset yet");
        Node *var = new_node(ND_VAR, tok->line, tok->col);
        var->name = xstrdup(tok->text);
        return var;
    }
    die_at(tok->line, tok->col, "unexpected '%s'", tok->text);
    return NULL;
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
    return parse_primary();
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
    curinfo->locals[sym] = (Local){xstrdup(name), type};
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

static Type check_call(Node *nd) {
    Node *fn = curinfo->fn;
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
        Type at = check_expr(arg);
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
                nd->type = TY_BOOL;
                return TY_BOOL;
            }
            if (strcmp(op, "<") == 0 || strcmp(op, "<=") == 0 ||
                strcmp(op, ">") == 0 || strcmp(op, ">=") == 0) {
                if (lt != TY_INT || rt != TY_INT)
                    die_at(nd->line, nd->col, "operator %s needs int operands", op);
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
            Type value = check_expr(nd->a);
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
            int sym = lookup_local(nd->name);
            if (sym < 0)
                die_at(nd->line, nd->col,
                       "cannot assign to undeclared '%s' (use let first)", nd->name);
            nd->sym = sym;
            Type target = curinfo->locals[sym].type;
            Type value = check_expr(nd->a);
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
                Type value = check_expr(nd->a);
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
                           "subset (int, str or bool)", p->name, fn->name);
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
        for (Node *p = fn->a; p; p = p->next)
            add_local(p->name, p->type);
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

static void emit_message(const char *name, const char *s) {
    size_t len = strlen(s);
    fprintf(out, "@.%s = private unnamed_addr constant [%zu x i8] c\"",
            name, len + 1);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 32 && c < 127 && c != '"' && c != '\\')
            fputc(c, out);
        else
            fprintf(out, "\\%02X", c);
    }
    fprintf(out, "\\00\"\n");
}

static void emit_string_global(int id, const char *s) {
    char *name = xasprintf("str%d", id);
    emit_message(name, s);
    free(name);
}

static char *emit_expr(Node *nd);
static void emit_block(Node *block);

static char *emit_call(Node *nd) {
    if (strcmp(nd->name, "print") == 0) {
        Node *arg = nd->a;
        char *value = emit_expr(arg);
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
        return xstrdup("0");
    }
    FnInfo *callee = find_fn(nd->name);
    int nargs = count_list(nd->a);
    char **values = xmalloc(sizeof(char *) * (size_t)(nargs ? nargs : 1));
    int i = 0;
    for (Node *arg = nd->a; arg; arg = arg->next)
        values[i++] = emit_expr(arg);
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
    fprintf(out, "  %s = call i64 @ondra_%s(i64 %s, i64 %s, i32 %d)\n",
            reg, helper, left, right, line);
    return reg;
}

static char *emit_binary(Node *nd) {
    if (strcmp(nd->op, "&&") == 0 || strcmp(nd->op, "||") == 0) return emit_logic(nd);
    char *left = emit_expr(nd->a);
    char *right = emit_expr(nd->b);
    const char *op = nd->op;
    if (nd->type == TY_INT) {
        const char *helper = *op == '+' ? "add" : *op == '-' ? "sub"
                           : *op == '*' ? "mul" : *op == '/' ? "div" : "mod";
        return emit_arith(helper, left, right, nd->line);
    }
    char *reg = new_reg();
    if (strcmp(op, "+") == 0 && nd->type == TY_STR) {
        const char *helper = "ondra_concat";
        if (nd->a->type == TY_STR && nd->b->type == TY_INT) helper = "ondra_concat_int";
        else if (nd->a->type == TY_INT && nd->b->type == TY_STR) helper = "ondra_concat_int_str";
        fprintf(out, "  %s = call ptr @%s(%s %s, %s %s)\n", reg, helper,
                llvm_type(nd->a->type), left, llvm_type(nd->b->type), right);
        return reg;
    }
    if ((strcmp(op, "==") == 0 || strcmp(op, "!=") == 0) && nd->a->type == TY_STR) {
        char *cmp = new_reg();
        fprintf(out, "  %s = call i32 @strcmp(ptr %s, ptr %s)\n", cmp, left, right);
        fprintf(out, "  %s = icmp %s i32 %s, 0\n", reg,
                strcmp(op, "==") == 0 ? "eq" : "ne", cmp);
        return reg;
    }
    const char *pred = NULL;
    if (strcmp(op, "==") == 0) pred = "eq";
    else if (strcmp(op, "!=") == 0) pred = "ne";
    else if (strcmp(op, "<") == 0) pred = "slt";
    else if (strcmp(op, "<=") == 0) pred = "sle";
    else if (strcmp(op, ">") == 0) pred = "sgt";
    else if (strcmp(op, ">=") == 0) pred = "sge";
    if (pred) {
        fprintf(out, "  %s = icmp %s %s %s, %s\n", reg, pred,
                llvm_type(nd->a->type), left, right);
        return reg;
    }
    die_at(nd->line, nd->col, "internal: cannot emit operator '%s'", op);
    return reg;
}

static char *emit_expr(Node *nd) {
    switch (nd->kind) {
        case ND_INT: return xasprintf("%lld", nd->ival);
        case ND_BOOL: return xstrdup(nd->ival ? "true" : "false");
        case ND_STR: return xasprintf("@.str%d", nd->sym);
        case ND_VAR: {
            char *reg = new_reg();
            fprintf(out, "  %s = load %s, ptr %%v%d\n", reg,
                    llvm_type(nd->type), nd->sym);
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

static void emit_stmt(Node *nd) {
    if (terminated) return;
    Node *fn = curinfo->fn;
    bool is_main = strcmp(fn->name, "main") == 0;
    switch (nd->kind) {
        case ND_LET: {
            char *value = emit_expr(nd->a);
            fprintf(out, "  store %s %s, ptr %%v%d\n",
                    llvm_type(nd->type), value, nd->sym);
            break;
        }
        case ND_ASSIGN: {
            char *value;
            if (strcmp(nd->op, "=") == 0) {
                value = emit_expr(nd->a);
            } else {
                Node var = *nd;
                var.kind = ND_VAR;
                var.type = nd->type;
                Node bin;
                memset(&bin, 0, sizeof(bin));
                bin.kind = ND_BINARY;
                bin.line = nd->line;
                bin.col = nd->col;
                bin.a = &var;
                bin.b = nd->a;
                bin.type = nd->type;
                snprintf(bin.op, sizeof(bin.op), "%c", nd->op[0]);
                value = emit_binary(&bin);
            }
            fprintf(out, "  store %s %s, ptr %%v%d\n",
                    llvm_type(nd->type), value, nd->sym);
            break;
        }
        case ND_RETURN: {
            if (is_main) {
                fprintf(out, "  ret i32 0\n");
            } else if (fn->type == TY_NONE) {
                fprintf(out, "  ret void\n");
            } else {
                char *value = emit_expr(nd->a);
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
            fprintf(out, "  call void @ondra_trap(ptr @.trap_assert, i32 %d)\n", nd->line);
            fprintf(out, "  unreachable\nassertok%d:\n", id);
            break;
        }
        case ND_EXPR:
            emit_expr(nd->a);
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
    int i = 0;
    for (Node *p = fn->a; p; p = p->next, i++)
        fprintf(out, "  store %s %%arg%d, ptr %%v%d\n", llvm_type(p->type), i, i);
    emit_block(fn->b);
    if (!terminated) {
        if (is_main) fprintf(out, "  ret i32 0\n");
        else if (fn->type == TY_NONE) fprintf(out, "  ret void\n");
        else if (fn->type == TY_INT) fprintf(out, "  ret i64 0\n");
        else if (fn->type == TY_BOOL) fprintf(out, "  ret i1 false\n");
        else fprintf(out, "  ret ptr @.empty_str\n");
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
        "define internal void @ondra_trap(ptr %%msg, i32 %%line) noreturn cold noinline {\n"
        "  %%a = call i32 @fflush(ptr null)\n"
        "  %%b = call i32 (i32, ptr, ...) @dprintf(i32 2, ptr @.trap_fmt, ptr @.source_name, i32 %%line, ptr %%msg)\n"
        "  call void @exit(i32 1)\n"
        "  unreachable\n"
        "}\n\n");
    static const char *names[] = {"add", "sub", "mul"};
    for (int i = 0; i < 3; i++)
        fprintf(out,
            "declare {i64, i1} @llvm.s%s.with.overflow.i64(i64, i64)\n"
            "define internal i64 @ondra_%s(i64 %%a, i64 %%b, i32 %%line) alwaysinline {\n"
            "  %%p = call {i64, i1} @llvm.s%s.with.overflow.i64(i64 %%a, i64 %%b)\n"
            "  %%v = extractvalue {i64, i1} %%p, 0\n"
            "  %%o = extractvalue {i64, i1} %%p, 1\n"
            "  br i1 %%o, label %%bad, label %%ok\n"
            "bad:\n"
            "  call void @ondra_trap(ptr @.trap_overflow, i32 %%line)\n"
            "  unreachable\n"
            "ok:\n"
            "  ret i64 %%v\n"
            "}\n\n", names[i], names[i], names[i]);
    /* x / -1 is 0 - x (which may overflow) and x %% -1 is 0; the CPU
       instruction itself is undefined for the smallest int. */
    for (int i = 0; i < 2; i++)
        fprintf(out,
            "define internal i64 @ondra_%s(i64 %%a, i64 %%b, i32 %%line) alwaysinline {\n"
            "  %%z = icmp eq i64 %%b, 0\n"
            "  br i1 %%z, label %%bad, label %%nonzero\n"
            "bad:\n"
            "  call void @ondra_trap(ptr @.trap_div, i32 %%line)\n"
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
            i ? "add i64 0, 0" : "call i64 @ondra_sub(i64 0, i64 %a, i32 %line)",
            i ? "srem" : "sdiv");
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
#if defined(__APPLE__) && defined(__aarch64__)
    fprintf(out, "target triple = \"arm64-apple-darwin\"\n");
#elif defined(__APPLE__)
    fprintf(out, "target triple = \"x86_64-apple-darwin\"\n");
#elif defined(__linux__) && defined(__aarch64__)
    fprintf(out, "target triple = \"aarch64-unknown-linux-gnu\"\n");
#elif defined(__linux__)
    fprintf(out, "target triple = \"x86_64-unknown-linux-gnu\"\n");
#endif
    fprintf(out, "declare i32 @printf(ptr, ...)\n");
    fprintf(out, "declare ptr @malloc(i64)\n");
    fprintf(out, "declare i64 @strlen(ptr)\n");
    fprintf(out, "declare i32 @snprintf(ptr, i64, ptr, ...)\n");
    fprintf(out, "declare i32 @strcmp(ptr, ptr)\n\n");
    fprintf(out, "@.fmt_int = private unnamed_addr constant [6 x i8] c\"%%lld\\0A\\00\"\n");
    fprintf(out, "@.fmt_str = private unnamed_addr constant [4 x i8] c\"%%s\\0A\\00\"\n");
    fprintf(out, "@.fmt_ss = private unnamed_addr constant [5 x i8] c\"%%s%%s\\00\"\n");
    fprintf(out, "@.fmt_si = private unnamed_addr constant [7 x i8] c\"%%s%%lld\\00\"\n");
    fprintf(out, "@.fmt_is = private unnamed_addr constant [7 x i8] c\"%%lld%%s\\00\"\n");
    fprintf(out, "@.true_str = private unnamed_addr constant [5 x i8] c\"true\\00\"\n");
    fprintf(out, "@.false_str = private unnamed_addr constant [6 x i8] c\"false\\00\"\n");
    fprintf(out, "@.empty_str = private unnamed_addr constant [1 x i8] c\"\\00\"\n");
    for (int i = 0; i < nstrings; i++)
        emit_string_global(i, string_literals[i]->str);
    emit_message("trap_fmt", "%s:%d: error: %s\n");
    emit_message("trap_overflow", "integer overflow");
    emit_message("trap_div", "division by zero");
    emit_message("trap_assert", "assertion failed");
    emit_message("source_name", source_name);
    fprintf(out, "\n");
    emit_checked_math();
    /* runtime helpers (string concatenation; leaks for now, see DESIGN.md) */
    fprintf(out,
        "define ptr @ondra_concat(ptr %%a, ptr %%b) {\n"
        "entry:\n"
        "  %%la = call i64 @strlen(ptr %%a)\n"
        "  %%lb = call i64 @strlen(ptr %%b)\n"
        "  %%tmp = add i64 %%la, %%lb\n"
        "  %%size = add i64 %%tmp, 1\n"
        "  %%buf = call ptr @malloc(i64 %%size)\n"
        "  %%ignored = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %%buf, i64 %%size, ptr @.fmt_ss, ptr %%a, ptr %%b)\n"
        "  ret ptr %%buf\n"
        "}\n\n"
        "define ptr @ondra_concat_int(ptr %%a, i64 %%b) {\n"
        "entry:\n"
        "  %%la = call i64 @strlen(ptr %%a)\n"
        "  %%size = add i64 %%la, 32\n"
        "  %%buf = call ptr @malloc(i64 %%size)\n"
        "  %%ignored = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %%buf, i64 %%size, ptr @.fmt_si, ptr %%a, i64 %%b)\n"
        "  ret ptr %%buf\n"
        "}\n\n"
        "define ptr @ondra_concat_int_str(i64 %%a, ptr %%b) {\n"
        "entry:\n"
        "  %%lb = call i64 @strlen(ptr %%b)\n"
        "  %%size = add i64 %%lb, 32\n"
        "  %%buf = call ptr @malloc(i64 %%size)\n"
        "  %%ignored = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %%buf, i64 %%size, ptr @.fmt_is, i64 %%a, ptr %%b)\n"
        "  ret ptr %%buf\n"
        "}\n\n");
    for (int i = 0; i < nfninfos; i++) {
        bool is_main = strcmp(fninfos[i].fn->name, "main") == 0;
        if (test_mode ? !is_main : !fninfos[i].fn->is_test)
            emit_fn(&fninfos[i]);
    }
    if (test_mode) emit_test_main();
}

/* ------------------------------------------------------------------ CLI */

static char *read_file(const char *path) {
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
    return buf;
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
        "  ondrac check <file.ondra>\n"
        "  ondrac test <file.ondra>\n"
        "  ondrac emit-llvm <file.ondra> [-o <file.ll>]\n"
        "  ondrac --version\n",
        ONDRA_VERSION);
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
    const char *input = argv[2];
    const char *output = NULL;
    const char *emit_llvm = NULL;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) output = argv[++i];
        else if (strcmp(argv[i], "--emit-llvm") == 0 && i + 1 < argc)
            emit_llvm = argv[++i];
        else {
            usage();
            return 1;
        }
    }
    bool is_build = strcmp(command, "build") == 0;
    bool is_check = strcmp(command, "check") == 0;
    bool is_emit = strcmp(command, "emit-llvm") == 0;
    test_mode = strcmp(command, "test") == 0;
    source_name = input;
    if (!is_build && !is_check && !is_emit && !test_mode) {
        usage();
        return 1;
    }

    char *source = read_file(input);
    lex(source);
    Node *program = parse_program();
    check_program(program, is_build);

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

    /* build/test: emit LLVM IR, then clang -O2 to a native executable */
    char test_dir[] = "/tmp/ondratestXXXXXX";
    if (test_mode) {
        if (!mkdtemp(test_dir)) die("cannot create a temporary folder");
        output = xasprintf("%s/tests", test_dir);
    }
    if (!output) {
        const char *base = strrchr(input, '/');
        base = base ? base + 1 : input;
        char *name = xstrdup(base);
        char *dot = strrchr(name, '.');
        if (dot && strcmp(dot, ".ondra") == 0) *dot = '\0';
        output = name[0] ? name : "a.out";
    }
    const char *cc = getenv("ONDRA_CC");
    if (!cc || !cc[0]) cc = "clang";
    char *check_cc = xasprintf("command -v %s >/dev/null 2>&1", shell_quote(cc));
    if (system(check_cc) != 0)
        die("'%s' not found. Ondra uses clang to build programs. "
            "On a Mac, run: xcode-select --install", cc);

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
    int rc = system(cmd);
    if (!keep_ir) unlink(ir_path);
    if (test_mode) {
        int code = rc == 0 ? run_tests(output) : 1;
        unlink(output);
        rmdir(test_dir);
        if (rc != 0) die("clang failed to build the tests");
        return code;
    }
    if (rc != 0) die("clang failed to build %s", output);
    printf("built %s\n", output);
    return 0;
}
