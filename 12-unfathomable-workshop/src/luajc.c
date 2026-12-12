/* Luaj: see luaj.h.
 *
 * The parser builds a tree, and the code generator writes Core Erlang straight
 * from it. Core Erlang has no assignment and no loops, so:
 *
 *   - Each assignment binds a new variable (`let`), and the generator keeps an
 *     environment from each Lua local to the variable that holds it now.
 *   - Code after an if, a loop or a receive becomes a "join" function. Each
 *     branch ends by calling it, passing the locals that the branch may have
 *     changed. A loop is a recursive function (`letrec`) that calls itself.
 *
 * So every statement is in tail position, and `return` in the middle of a
 * loop is just the value of that branch.
 */
#include <stdint.h>
#include "luaj.h"
#include "builtins.h"

typedef uint64_t u64;

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int meq(const char *a, const char *b, int n) { for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0; return 1; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int is_space(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

/* ------------------------------------------------------------ memory and output */

static unsigned char arena[64u << 20] __attribute__((aligned(16)));
static unsigned long arena_used;
static _Noreturn void die(const char *msg);
static void *alloc(unsigned long n) {
    n = (n + 15) & ~15ul;
    if (n > sizeof arena - arena_used) die("the program is too big");
    void *p = arena + arena_used; arena_used += n;
    for (unsigned long i = 0; i < n; i++) ((char *)p)[i] = 0;
    return p;
}

static char obuf[1 << 16]; static int on;
static void flush(void) { plat_out(obuf, on); on = 0; }
static void out(const char *s, int n) { while (n--) { if (on == (int)sizeof obuf) flush(); obuf[on++] = *s++; } }
static void outs(const char *s) { out(s, slen(s)); }
static void outi(long v) {
    char t[24]; int n = 0; unsigned long u = v < 0 ? 0ul - (unsigned long)v : (unsigned long)v;
    do t[n++] = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) out("-", 1);
    while (n) out(&t[--n], 1);
}

static const char *file_name = "?";
static int cur_line;
static char eb[512]; static int en;
static void es(const char *s, int n) { while (n-- > 0 && en < (int)sizeof eb - 2) eb[en++] = *s++; }
static void ess(const char *s) { es(s, slen(s)); }
static void esi(long v) { char t[24]; int n = 0; do t[n++] = (char)('0' + v % 10); while (v /= 10); while (n) es(&t[--n], 1); }
static void err_begin(int line) { en = 0; ess(file_name); ess(":"); esi(line); ess(": "); }
static _Noreturn void err_end(void) { es("\n", 1); plat_err(eb, en); plat_fail(); }
static _Noreturn void die(const char *msg) { err_begin(cur_line); ess(msg); err_end(); }
static _Noreturn void die_at(int line, const char *a, const char *s, int n, const char *b) { err_begin(line); ess(a); es(s, n); ess(b); err_end(); }

/* ------------------------------------------------------------ tokens */

enum {
    T_EOF, T_NAME, T_INT, T_FLOAT, T_STR,
    T_AND, T_BREAK, T_DO, T_ELSE, T_ELSEIF, T_END, T_FALSE, T_FOR, T_FUNCTION, T_IF, T_IN, T_LOCAL, T_NIL, T_NOT,
    T_OR, T_REPEAT, T_RETURN, T_THEN, T_TRUE, T_UNTIL, T_WHILE, T_RECEIVE, T_WHEN, T_AFTER, T_MATCH,
    T_EQ, T_NE, T_LE, T_GE, T_IDIV, T_CONCAT, T_DOTS, T_ARROW, T_SYM
};
static const char *const keywords[] = {
    "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "if", "in", "local", "nil", "not",
    "or", "repeat", "return", "then", "true", "until", "while", "receive", "when", "after", "match", 0
};

typedef struct { int kind, line; const char *s; int n; int sym; } Tok;
static const char *src, *lp, *lend; static int lline;
static Tok tok, ahead; static int have_ahead;

static Tok lex(void) {
    for (;;) {
        while (lp < lend && is_space(*lp)) if (*lp++ == '\n') lline++;
        if (lp + 1 < lend && lp[0] == '-' && lp[1] == '-') {
            lp += 2;
            if (lp + 1 < lend && lp[0] == '[' && lp[1] == '[') {
                while (lp + 1 < lend && !(lp[0] == ']' && lp[1] == ']')) if (*lp++ == '\n') lline++;
                lp += 2;
            } else while (lp < lend && *lp != '\n') lp++;
            continue;
        }
        if (lp == src && lp + 1 < lend && lp[0] == '#' && lp[1] == '!') { while (lp < lend && *lp != '\n') lp++; continue; }
        break;
    }
    Tok t = { T_EOF, lline, lp, 0, 0 };
    cur_line = lline;
    if (lp >= lend) return t;
    char c = *lp;
    if (is_alpha(c)) {
        while (lp < lend && (is_alpha(*lp) || is_digit(*lp))) lp++;
        t.n = (int)(lp - t.s); t.kind = T_NAME;
        for (int i = 0; keywords[i]; i++) if (slen(keywords[i]) == t.n && meq(keywords[i], t.s, t.n)) t.kind = T_AND + i;
        return t;
    }
    if (is_digit(c) || (c == '.' && lp + 1 < lend && is_digit(lp[1]))) {
        t.kind = T_INT;
        if (c == '0' && lp + 1 < lend && (lp[1] == 'x' || lp[1] == 'X')) {
            lp += 2; while (lp < lend && (is_digit(*lp) || ((*lp | 32) >= 'a' && (*lp | 32) <= 'f'))) lp++;
        } else {
            while (lp < lend && is_digit(*lp)) lp++;
            if (lp < lend && *lp == '.' && !(lp + 1 < lend && lp[1] == '.')) { t.kind = T_FLOAT; lp++; while (lp < lend && is_digit(*lp)) lp++; }
            if (lp < lend && (*lp == 'e' || *lp == 'E')) {
                t.kind = T_FLOAT; lp++;
                if (lp < lend && (*lp == '+' || *lp == '-')) lp++;
                if (lp >= lend || !is_digit(*lp)) die("a number's exponent needs digits");
                while (lp < lend && is_digit(*lp)) lp++;
            }
        }
        t.n = (int)(lp - t.s);
        if (lp < lend && is_alpha(*lp)) die("a number runs into a name here");
        return t;
    }
    if (c == '"' || c == '\'') {
        for (t.s = ++lp; lp < lend && *lp != c; lp++) {
            if (*lp == '\n') die("this string isn't closed on its line");
            if (*lp == '\\') lp++;
        }
        if (lp >= lend) die("this string is never closed");
        t.n = (int)(lp++ - t.s); t.kind = T_STR;
        return t;
    }
    if (c == '[' && lp + 1 < lend && lp[1] == '[') {
        t.s = lp += 2;
        if (lp < lend && *lp == '\n') { t.s = ++lp; lline++; }
        while (lp + 1 < lend && !(lp[0] == ']' && lp[1] == ']')) if (*lp++ == '\n') lline++;
        if (lp + 1 >= lend) die("this [[ string is never closed");
        t.n = (int)(lp - t.s); lp += 2; t.kind = T_STR; t.sym = 1;   /* raw */
        return t;
    }
    static const struct { const char *s; int kind; } ops[] = {
        { "...", T_DOTS }, { "==", T_EQ }, { "~=", T_NE }, { "<=", T_LE }, { ">=", T_GE }, { "//", T_IDIV }, { "..", T_CONCAT }, { 0, 0 }
    };
    for (int i = 0; ops[i].s; i++) {
        int n = slen(ops[i].s);
        if (lend - lp >= n && meq(lp, ops[i].s, n)) { lp += n; t.kind = ops[i].kind; t.n = n; return t; }
    }
    for (const char *p = "+-*/%^#<>=(){}[];:,."; *p; p++)
        if (*p == c) { lp++; t.kind = T_SYM; t.sym = c; t.n = 1; return t; }
    die_at(lline, "unexpected character `", lp, 1, "`");
}
static void next(void) { if (have_ahead) { tok = ahead; have_ahead = 0; } else tok = lex(); }
static Tok peek(void) { if (!have_ahead) { ahead = lex(); have_ahead = 1; } return ahead; }
static int is_sym(int c) { return tok.kind == T_SYM && tok.sym == c; }
static int accept_sym(int c) { if (is_sym(c)) { next(); return 1; } return 0; }
static int accept(int kind) { if (tok.kind == kind) { next(); return 1; } return 0; }
static const char *tok_text(int kind) { return kind >= T_AND && kind <= T_MATCH ? keywords[kind - T_AND] : "?"; }
static _Noreturn void expected(const char *what) {
    err_begin(tok.line); ess("expected "); ess(what);
    if (tok.kind == T_EOF) ess(", but the file ended"); else { ess(" before `"); es(tok.s, tok.n > 30 ? 30 : tok.n); ess("`"); }
    err_end();
}
static void expect(int kind) { if (!accept(kind)) { char t[40] = "`"; int n = 1; const char *k = tok_text(kind); while (*k) t[n++] = *k++; t[n++] = '`'; t[n] = 0; expected(t); } }
static void expect_sym(int c) { if (!accept_sym(c)) { char t[4] = { '`', (char)c, '`', 0 }; expected(t); } }

/* ------------------------------------------------------------ the tree */

enum {
    E_NIL, E_TRUE, E_FALSE, E_INT, E_FLOAT, E_STR, E_ATOM, E_NAME, E_INDEX, E_CALL, E_METHOD, E_FUNC, E_BIN, E_UN,
    E_AND, E_OR, E_TABLE, E_DOTS,
    S_LOCAL, S_ASSIGN, S_EXPR, S_IF, S_WHILE, S_NUMFOR, S_GENFOR, S_REPEAT, S_RETURN, S_BREAK, S_LOCALFN, S_DO,
    S_RECEIVE, S_MATCH,
    P_WILD, P_BIND, P_LIT, P_ARRAY, P_MAP
};
typedef struct Node Node;
typedef struct { Node **v; int n, cap; } List;
struct Node {
    int kind, line, op;
    const char *s; int n;      /* names, literal text */
    Node *a, *b, *c, *d;       /* operands; for a function, d is its body */
    List l1, l2, l3;           /* names, values, blocks, clauses ... */
    int raw, vararg;           /* raw string; function with ... */
};
static void lpush(List *l, Node *x) {
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 4; Node **nv = alloc((unsigned long)nc * sizeof(Node *));
        for (int i = 0; i < l->n; i++) nv[i] = l->v[i];
        l->v = nv; l->cap = nc;
    }
    l->v[l->n++] = x;
}
static Node *node(int kind, int line) { Node *x = alloc(sizeof *x); x->kind = kind; x->line = line; return x; }
static Node *name_node(Tok *t) { Node *x = node(E_NAME, t->line); x->s = t->s; x->n = t->n; return x; }

/* ------------------------------------------------------------ parsing */

static Node *expr(void);
static Node *block(void);
static Node *func_body(int line, int is_method);

static Tok need_name(const char *what) { Tok t = tok; if (t.kind != T_NAME) expected(what); next(); return t; }

static Node *table_cons(void) {
    Node *t = node(E_TABLE, tok.line);
    expect_sym('{');
    while (!is_sym('}')) {
        Node *k = 0;
        if (accept_sym('[')) { k = expr(); expect_sym(']'); expect_sym('='); }
        else if (tok.kind == T_NAME && peek().kind == T_SYM && peek().sym == '=') {
            k = node(E_ATOM, tok.line); k->s = tok.s; k->n = tok.n; next(); next();
        }
        lpush(&t->l1, k); lpush(&t->l2, expr());
        if (!accept_sym(',') && !accept_sym(';')) break;
    }
    expect_sym('}');
    return t;
}

static void args(Node *call) {
    if (tok.kind == T_STR) { Node *s = node(E_STR, tok.line); s->s = tok.s; s->n = tok.n; s->raw = tok.sym; next(); lpush(&call->l2, s); return; }
    if (is_sym('{')) { lpush(&call->l2, table_cons()); return; }
    expect_sym('(');
    if (!is_sym(')')) do lpush(&call->l2, expr()); while (accept_sym(','));
    expect_sym(')');
}

static Node *primary(void) {
    Node *x;
    Tok t = tok;
    if (t.kind == T_NAME) { next(); x = name_node(&t); }
    else if (accept_sym('(')) { x = expr(); expect_sym(')'); }
    else expected("an expression");
    for (;;) {
        int line = tok.line;
        if (accept_sym('.')) { Tok k = need_name("a name after `.`"); Node *i = node(E_INDEX, line); i->a = x; i->b = node(E_ATOM, k.line); i->b->s = k.s; i->b->n = k.n; x = i; }
        else if (accept_sym('[')) { Node *i = node(E_INDEX, line); i->a = x; i->b = expr(); expect_sym(']'); x = i; }
        else if (accept_sym(':')) {
            Tok m = need_name("a name after `:`");
            Node *c = node(E_METHOD, line); c->a = x; c->s = m.s; c->n = m.n; args(c); x = c;
        } else if (is_sym('(') || is_sym('{') || tok.kind == T_STR) {
            Node *c = node(E_CALL, line); c->a = x; args(c); x = c;
        } else return x;
    }
}

static Node *simple(void) {
    Node *x; Tok t = tok;
    switch (t.kind) {
    case T_NIL: next(); return node(E_NIL, t.line);
    case T_TRUE: next(); return node(E_TRUE, t.line);
    case T_FALSE: next(); return node(E_FALSE, t.line);
    case T_INT: case T_FLOAT: next(); x = node(t.kind == T_INT ? E_INT : E_FLOAT, t.line); x->s = t.s; x->n = t.n; return x;
    case T_STR: next(); x = node(E_STR, t.line); x->s = t.s; x->n = t.n; x->raw = t.sym; return x;
    case T_DOTS: next(); return node(E_DOTS, t.line);
    case T_FUNCTION: next(); return func_body(t.line, 0);
    }
    if (is_sym('{')) return table_cons();
    if (is_sym(':') && peek().kind == T_NAME) {
        next(); x = node(E_ATOM, t.line); x->s = tok.s; x->n = tok.n; next(); return x;
    }
    return primary();
}

/* Lua's precedence, lowest first. Right-associative: .. and ^ */
static int binop(int *prec, int *right) {
    *right = 0;
    switch (tok.kind) {
    case T_OR: *prec = 1; return 'o';
    case T_AND: *prec = 2; return 'a';
    case T_EQ: *prec = 3; return '=';
    case T_NE: *prec = 3; return '~';
    case T_LE: *prec = 3; return 'l';
    case T_GE: *prec = 3; return 'g';
    case T_CONCAT: *prec = 4; *right = 1; return '.';
    case T_IDIV: *prec = 6; return '\\';
    case T_SYM:
        switch (tok.sym) {
        case '<': *prec = 3; return '<';
        case '>': *prec = 3; return '>';
        case '+': case '-': *prec = 5; return tok.sym;
        case '*': case '/': case '%': *prec = 6; return tok.sym;
        case '^': *prec = 8; *right = 1; return '^';
        }
    }
    return 0;
}
static Node *subexpr(int limit) {
    Node *x; int line = tok.line;
    if (tok.kind == T_NOT || is_sym('-') || is_sym('#')) {
        int op = tok.kind == T_NOT ? '!' : tok.sym; next();
        x = node(E_UN, line); x->op = op; x->a = subexpr(7);
    } else x = simple();
    for (;;) {
        int prec, right, op = binop(&prec, &right);
        if (!op || prec <= limit) return x;
        line = tok.line; next();
        Node *y = subexpr(right ? prec - 1 : prec);
        Node *b = node(op == 'a' ? E_AND : op == 'o' ? E_OR : E_BIN, line);
        b->op = op; b->a = x; b->b = y; x = b;
    }
}
static Node *expr(void) { return subexpr(0); }

static Node *func_body(int line, int is_method) {
    Node *f = node(E_FUNC, line);
    if (is_method) { Node *self = node(E_NAME, line); self->s = "self"; self->n = 4; lpush(&f->l1, self); }
    expect_sym('(');
    if (!is_sym(')')) do {
        if (accept(T_DOTS)) { f->vararg = 1; break; }
        Tok p = need_name("a parameter name"); lpush(&f->l1, name_node(&p));
    } while (accept_sym(','));
    expect_sym(')');
    f->d = block();
    expect(T_END);
    return f;
}

static Node *pattern(void) {
    Tok t = tok; Node *p;
    if (t.kind == T_NAME && t.n == 1 && t.s[0] == '_') { next(); return node(P_WILD, t.line); }
    if (t.kind == T_NAME) { next(); p = node(P_BIND, t.line); p->s = t.s; p->n = t.n; return p; }
    if (accept_sym('{')) {
        p = node(P_ARRAY, t.line);
        while (!is_sym('}')) {
            if (tok.kind == T_NAME && peek().kind == T_SYM && peek().sym == '=') {
                p->kind = P_MAP;
                Node *k = node(E_ATOM, tok.line); k->s = tok.s; k->n = tok.n; next(); next();
                lpush(&p->l1, k);
            } else if (accept_sym('[')) {
                p->kind = P_MAP; lpush(&p->l1, simple()); expect_sym(']'); expect_sym('=');
            } else lpush(&p->l1, 0);
            lpush(&p->l2, pattern());
            if (!accept_sym(',')) break;
        }
        expect_sym('}');
        if (p->kind == P_MAP) for (int i = 0; i < p->l1.n; i++) if (!p->l1.v[i]) die_at(t.line, "a pattern can't mix `{a, b}` and `{x = a}`", "", 0, "");
        return p;
    }
    p = node(P_LIT, t.line);
    if (is_sym('-') && (peek().kind == T_INT || peek().kind == T_FLOAT)) { next(); p->a = node(E_UN, t.line); p->a->op = '-'; p->a->a = simple(); return p; }
    if (!(t.kind == T_INT || t.kind == T_FLOAT || t.kind == T_STR || t.kind == T_NIL || t.kind == T_TRUE || t.kind == T_FALSE || is_sym(':')))
        expected("a pattern: a name, _, a literal or a { table }");
    p->a = simple();
    return p;
}

static void clauses(Node *s) {
    while (tok.kind == T_WHEN) {
        Node *c = node(S_DO, tok.line); next();
        c->a = pattern();
        if (accept(T_IF)) c->b = expr();
        expect(T_THEN);
        c->d = block();
        lpush(&s->l1, c);
    }
}

static int block_end(void) { return tok.kind == T_EOF || tok.kind == T_END || tok.kind == T_ELSE || tok.kind == T_ELSEIF || tok.kind == T_UNTIL || tok.kind == T_WHEN || tok.kind == T_AFTER; }

static Node *statement(void) {
    Tok t = tok; Node *s;
    switch (t.kind) {
    case T_IF: {
        next(); s = node(S_IF, t.line);
        lpush(&s->l1, expr()); expect(T_THEN); lpush(&s->l2, block());
        while (tok.kind == T_ELSEIF) { next(); lpush(&s->l1, expr()); expect(T_THEN); lpush(&s->l2, block()); }
        if (accept(T_ELSE)) s->d = block();
        expect(T_END); return s;
    }
    case T_WHILE: next(); s = node(S_WHILE, t.line); s->a = expr(); expect(T_DO); s->d = block(); expect(T_END); return s;
    case T_DO: next(); s = node(S_DO, t.line); s->d = block(); expect(T_END); return s;
    case T_REPEAT: next(); s = node(S_REPEAT, t.line); s->d = block(); expect(T_UNTIL); s->a = expr(); return s;
    case T_FOR: {
        next();
        Tok v = need_name("a loop variable");
        if (accept_sym('=')) {
            s = node(S_NUMFOR, t.line); s->s = v.s; s->n = v.n;
            s->a = expr(); expect_sym(','); s->b = expr();
            if (accept_sym(',')) s->c = expr();
        } else {
            s = node(S_GENFOR, t.line); lpush(&s->l1, name_node(&v));
            while (accept_sym(',')) { Tok w = need_name("a loop variable"); lpush(&s->l1, name_node(&w)); }
            if (s->l1.n > 2) die_at(t.line, "a for loop can have one or two variables", "", 0, "");
            expect(T_IN); s->a = expr();
        }
        expect(T_DO); s->d = block(); expect(T_END); return s;
    }
    case T_FUNCTION: {
        next(); Tok n = need_name("a function name");
        if (is_sym('.') || is_sym(':')) die("functions belong to the module: write `function name(...)`, not `a.b` or `a:b`");
        s = node(S_LOCALFN, t.line); s->s = n.s; s->n = n.n; s->op = 1;   /* op 1: not `local` */
        s->a = func_body(t.line, 0); return s;
    }
    case T_LOCAL:
        next();
        if (accept(T_FUNCTION)) { Tok n = need_name("a function name"); s = node(S_LOCALFN, t.line); s->s = n.s; s->n = n.n; s->a = func_body(t.line, 0); return s; }
        s = node(S_LOCAL, t.line);
        do { Tok n = need_name("a local's name"); lpush(&s->l1, name_node(&n)); } while (accept_sym(','));
        if (accept_sym('=')) do lpush(&s->l2, expr()); while (accept_sym(','));
        return s;
    case T_RETURN:
        next(); s = node(S_RETURN, t.line);
        if (!block_end() && !is_sym(';')) do lpush(&s->l2, expr()); while (accept_sym(','));
        accept_sym(';');
        if (!block_end()) die("`return` has to be the last statement in its block");
        return s;
    case T_BREAK: next(); return node(S_BREAK, t.line);
    case T_RECEIVE:
        next(); s = node(S_RECEIVE, t.line); clauses(s);
        if (accept(T_AFTER)) { s->a = expr(); expect(T_THEN); s->d = block(); }
        if (!s->l1.n && !s->a) die_at(t.line, "`receive` needs a `when pattern then` or an `after ms then`", "", 0, "");
        expect(T_END); return s;
    case T_MATCH:
        next(); s = node(S_MATCH, t.line); s->a = expr(); clauses(s);
        if (accept(T_ELSE)) s->d = block();
        if (!s->l1.n) die_at(t.line, "`match` needs at least one `when pattern then`", "", 0, "");
        expect(T_END); return s;
    }
    Node *x = primary();
    if (is_sym('=') || is_sym(',')) {
        s = node(S_ASSIGN, t.line); lpush(&s->l1, x);
        while (accept_sym(',')) lpush(&s->l1, primary());
        expect_sym('=');
        do lpush(&s->l2, expr()); while (accept_sym(','));
        for (int i = 0; i < s->l1.n; i++) if (s->l1.v[i]->kind != E_NAME && s->l1.v[i]->kind != E_INDEX) die_at(t.line, "only a local or a table's field can be assigned to", "", 0, "");
        return s;
    }
    if (x->kind != E_CALL && x->kind != E_METHOD) die_at(t.line, "a statement here has to be a call or an assignment", "", 0, "");
    s = node(S_EXPR, t.line); s->a = x;
    return s;
}

static Node *block(void) {
    Node *b = node(S_DO, tok.line);
    while (!block_end()) {
        if (accept_sym(';')) continue;
        Node *s = statement(); lpush(&b->l1, s);
        if (s->kind == S_RETURN) break;
    }
    return b;
}

/* ------------------------------------------------------------ names */

typedef struct { const char *s; int n, arity, vararg; Node *fn; } ModFn;
static ModFn modfns[1024]; static int nmodfns;
static const char *module; static int module_n;

static ModFn *find_modfn(const char *s, int n, int arity) {
    for (int i = 0; i < nmodfns; i++) {
        ModFn *f = &modfns[i];
        if (f->n == n && meq(f->s, s, n) && (arity < 0 || f->arity == arity || (f->vararg && arity >= f->arity - 1))) return f;
    }
    return 0;
}
static const Builtin *find_builtin(const char *s, int n, int arity) {
    for (int i = 0; builtins[i].name; i++) {
        const Builtin *b = &builtins[i];
        if (slen(b->name) == n && meq(b->name, s, n) && (arity < 0 || b->arity == arity || (b->arity < 0 && arity >= -b->arity - 1))) return b;
    }
    return 0;
}

/* A local: `id` names the Lua variable, `var` the Core variable holding it now. */
enum { L_VAR, L_FUN };
typedef struct Env Env;
struct Env { Env *up; const char *s; int n, id, var, kind, arity, depth; };
static int counter, depth;

static Env *bind(Env *up, const char *s, int n, int id, int kind) {
    Env *e = alloc(sizeof *e);
    int fresh = id ? id : ++counter;
    *e = (Env){ up, s, n, fresh, ++counter, kind, 0, depth };
    return e;
}
static Env *lookup(Env *e, const char *s, int n) { for (; e; e = e->up) if (e->n == n && meq(e->s, s, n)) return e; return 0; }
static Env *by_id(Env *e, int id) { for (; e; e = e->up) if (e->id == id) return e; return 0; }

static void outvar(Env *e) {
    outs("_");
    for (int i = 0; i < e->n; i++) out(&e->s[i], 1);
    outs("@"); outi(e->var);
}
static void outtmp(int v) { outs("_@"); outi(v); }

/* Which outer locals (by id) can this block assign to? */
typedef struct { int *v; int n, cap; } Ids;
static void ids_add(Ids *s, int id) {
    for (int i = 0; i < s->n; i++) if (s->v[i] == id) return;
    if (s->n == s->cap) { int nc = s->cap ? s->cap * 2 : 8; int *nv = alloc((unsigned long)nc * sizeof(int)); for (int i = 0; i < s->n; i++) nv[i] = s->v[i]; s->v = nv; s->cap = nc; }
    s->v[s->n++] = id;
}
typedef struct Scope Scope;
struct Scope { Scope *up; const char *s; int n; };
static int scoped(Scope *sc, const char *s, int n) { for (; sc; sc = sc->up) if (sc->n == n && meq(sc->s, s, n)) return 1; return 0; }
static Scope *declare(Scope *up, const char *s, int n) { Scope *sc = alloc(sizeof *sc); *sc = (Scope){ up, s, n }; return sc; }

static Node *root_of(Node *t) { while (t->kind == E_INDEX) t = t->a; return t->kind == E_NAME ? t : 0; }
static int is_updater(Node *x, Env *env);

static void assigned_in(Node *b, Scope *sc, Env *env, Ids *out);
static void assigned_name(Node *t, Scope *sc, Env *env, Ids *o) {
    Node *r = root_of(t);
    if (!r || scoped(sc, r->s, r->n)) return;
    Env *e = lookup(env, r->s, r->n);
    if (e && e->kind == L_VAR) ids_add(o, e->id);
}
static Scope *declare_pattern(Node *p, Scope *sc) {
    if (p->kind == P_BIND) return declare(sc, p->s, p->n);
    for (int i = 0; i < p->l2.n; i++) sc = declare_pattern(p->l2.v[i], sc);
    return sc;
}
static void assigned_stmt(Node *s, Scope **sc, Env *env, Ids *o) {
    switch (s->kind) {
    case S_LOCAL: for (int i = 0; i < s->l1.n; i++) *sc = declare(*sc, s->l1.v[i]->s, s->l1.v[i]->n); break;
    case S_LOCALFN: *sc = declare(*sc, s->s, s->n); break;
    case S_ASSIGN: for (int i = 0; i < s->l1.n; i++) assigned_name(s->l1.v[i], *sc, env, o); break;
    case S_EXPR: if (is_updater(s->a, env)) assigned_name(s->a->a, *sc, env, o); break;
    case S_IF: for (int i = 0; i < s->l2.n; i++) assigned_in(s->l2.v[i], *sc, env, o); if (s->d) assigned_in(s->d, *sc, env, o); break;
    case S_WHILE: case S_DO: assigned_in(s->d, *sc, env, o); break;
    case S_REPEAT: assigned_in(s->d, *sc, env, o); break;
    case S_NUMFOR: assigned_in(s->d, declare(*sc, s->s, s->n), env, o); break;
    case S_GENFOR: { Scope *in = *sc; for (int i = 0; i < s->l1.n; i++) in = declare(in, s->l1.v[i]->s, s->l1.v[i]->n); assigned_in(s->d, in, env, o); break; }
    case S_RECEIVE: case S_MATCH:
        for (int i = 0; i < s->l1.n; i++) assigned_in(s->l1.v[i]->d, declare_pattern(s->l1.v[i]->a, *sc), env, o);
        if (s->d) assigned_in(s->d, *sc, env, o);
        break;
    }
}
static void assigned_in(Node *b, Scope *sc, Env *env, Ids *o) { for (int i = 0; i < b->l1.n; i++) assigned_stmt(b->l1.v[i], &sc, env, o); }

/* ------------------------------------------------------------ expressions */

static void gen(Node *x, Env *env);

static void gen_list(List *l, int from, Env *env) {
    for (int i = from; i < l->n; i++) { if (i > from) outs(", "); gen(l->v[i], env); }
}
static void call_begin(int line) { outs("( "); (void)line; }
static const char *base_name; static int base_n;
static void call_end(int line) { outs(" -| ["); outi(line); outs(", {'file', \""); out(base_name, base_n); outs("\"}] )"); }
static void rt(const char *f) { outs("call 'luaj':'"); outs(f); outs("'("); }
static void erl(const char *f) { outs("call 'erlang':'"); outs(f); outs("'("); }

static void gen_atom(const char *s, int n) {
    outs("'");
    for (int i = 0; i < n; i++) { if (s[i] == '\'' || s[i] == '\\') outs("\\"); out(&s[i], 1); }
    outs("'");
}
static int unescape(Node *x, char *b) {
    int n = 0;
    if (x->raw) { for (int i = 0; i < x->n; i++) b[n++] = x->s[i]; return n; }
    for (int i = 0; i < x->n; i++) {
        char c = x->s[i];
        if (c == '\\' && i + 1 < x->n) {
            char d = x->s[++i];
            switch (d) {
            case 'n': c = '\n'; break; case 't': c = '\t'; break; case 'r': c = '\r'; break; case '0': c = 0; break;
            case '\\': case '"': case '\'': c = d; break;
            default: die_at(x->line, "unknown escape `\\", &d, 1, "` in a string");
            }
        }
        b[n++] = c;
    }
    return n;
}
static void gen_binary(const char *b, int n) {
    outs("#{");
    for (int i = 0; i < n; i++) { if (i) outs(","); outs("#<"); outi((unsigned char)b[i]); outs(">(8,1,'integer',['unsigned'|['big']])"); }
    outs("}#");
}
static void gen_number(Node *x) {
    if (x->kind == E_INT && x->n > 2 && x->s[1] != 0 && (x->s[1] | 32) == 'x') {
        u64 v = 0;
        for (int i = 2; i < x->n; i++) { int c = x->s[i] | 32; v = v * 16 + (u64)(c <= '9' ? c - '0' : c - 'a' + 10); }
        char t[24]; int n = 0; do t[n++] = (char)('0' + v % 10); while (v /= 10); while (n) out(&t[--n], 1);
        return;
    }
    if (x->kind == E_INT) { out(x->s, x->n); return; }
    /* Core floats look like 1.0e3: a digit on each side of the point */
    int i = 0; const char *s = x->s; int n = x->n;
    if (s[0] == '.') outs("0");
    while (i < n && s[i] != '.' && s[i] != 'e' && s[i] != 'E') out(&s[i++], 1);
    if (i < n && s[i] == '.') { outs("."); i++; if (i == n || !is_digit(s[i])) outs("0"); while (i < n && is_digit(s[i])) out(&s[i++], 1); }
    else outs(".0");
    if (i < n) { outs("e"); i++; out(s + i, n - i); }
}

static int is_bool(Node *x) {
    if (x->kind == E_TRUE || x->kind == E_FALSE) return 1;
    if (x->kind == E_UN && x->op == '!') return 1;
    if (x->kind == E_BIN && (x->op == '=' || x->op == '~' || x->op == '<' || x->op == '>' || x->op == 'l' || x->op == 'g')) return 1;
    if (x->kind == E_AND || x->kind == E_OR) return is_bool(x->a) && is_bool(x->b);
    return 0;
}

/* The receiver of x:f(...) is a value (a method call) unless it's a name that
 * isn't a local: then it's an Erlang module. */
static int is_remote(Node *x, Env *env) { return x->a->kind == E_NAME && !lookup(env, x->a->s, x->a->n); }
static int is_updater(Node *x, Env *env) {
    if (x->kind != E_METHOD || is_remote(x, env) || !root_of(x->a)) return 0;
    if (find_modfn(x->s, x->n, x->l2.n + 1)) return 0;
    const Builtin *b = find_builtin(x->s, x->n, x->l2.n + 1);
    return b && b->updater;
}

static void gen_call_args(const char *s, int n, int arity, List *args, int from, Node *self, Env *env, int fixed, int vararg) {
    /* fixed: how many arguments go in one by one; the rest are packed into a table */
    int k = 0;
    if (self) { gen(self, env); k++; }
    for (int i = from; i < args->n && (!vararg || k < fixed); i++, k++) { if (k) outs(", "); gen(args->v[i], env); }
    if (vararg) {
        if (k) outs(", ");
        outs("~{");
        int pos = 1;
        for (int i = from + (k - (self != 0)); i < args->n; i++, pos++) { if (pos > 1) outs(","); outi(pos); outs("=>"); gen(args->v[i], env); }
        outs("}~");
    }
    (void)s; (void)n; (void)arity;
}

static void gen_named_call(Node *x, const char *s, int n, Node *self, Env *env) {
    int argc = x->l2.n + (self != 0);
    ModFn *m = find_modfn(s, n, argc);
    call_begin(x->line);
    if (m) {
        outs("apply '"); out(s, n); outs("'/"); outi(m->arity); outs("(");
        gen_call_args(s, n, m->arity, &x->l2, 0, self, env, m->vararg ? m->arity - 1 : argc, m->vararg);
    } else {
        const Builtin *b = find_builtin(s, n, argc);
        if (!b) {
            if (find_builtin(s, n, -1) || find_modfn(s, n, -1)) { err_begin(x->line); ess("`"); es(s, n); ess("` doesn't take "); esi(argc); ess(argc == 1 ? " argument" : " arguments"); err_end(); }
            die_at(x->line, self ? "there's no method `" : "unknown function `", s, n, self ? "` (a method is a function of this file, or a built-in)" : "`");
        }
        rt(b->name);
        gen_call_args(s, n, b->arity, &x->l2, 0, self, env, b->arity < 0 ? -b->arity - 1 : argc, b->arity < 0);
    }
    outs(")");
    call_end(x->line);
}

static void gen(Node *x, Env *env) {
    char tmp[1 << 12];
    switch (x->kind) {
    case E_NIL: outs("'nil'"); return;
    case E_TRUE: outs("'true'"); return;
    case E_FALSE: outs("'false'"); return;
    case E_INT: case E_FLOAT: gen_number(x); return;
    case E_ATOM: gen_atom(x->s, x->n); return;
    case E_STR: {
        char *b = x->n < (int)sizeof tmp ? tmp : alloc((unsigned long)x->n);
        gen_binary(b, unescape(x, b)); return;
    }
    case E_DOTS: { Env *e = lookup(env, "...", 3); if (!e) die_at(x->line, "`...` is only inside a function that takes `...`", "", 0, ""); outvar(e); return; }
    case E_NAME: {
        Env *e = lookup(env, x->s, x->n);
        if (e && e->kind == L_VAR) { outvar(e); return; }
        if (e) { outs("'"); out(e->s, e->n); outs("@"); outi(e->id); outs("'/"); outi(e->arity); return; }
        ModFn *m = find_modfn(x->s, x->n, -1);
        if (m) { outs("'"); out(x->s, x->n); outs("'/"); outi(m->arity); return; }
        const Builtin *b = find_builtin(x->s, x->n, -1);
        if (b && b->arity >= 0) { erl("make_fun"); outs("'luaj', '"); outs(b->name); outs("', "); outi(b->arity); outs(")"); return; }
        die_at(x->line, "unknown name `", x->s, x->n, "`");
    }
    case E_INDEX: call_begin(x->line); rt("index"); gen(x->a, env); outs(", "); gen(x->b, env); outs(")"); call_end(x->line); return;
    case E_CALL:
        if (x->a->kind == E_NAME) {
            Env *e = lookup(env, x->a->s, x->a->n);
            if (!e) { gen_named_call(x, x->a->s, x->a->n, 0, env); return; }
            if (e->kind == L_FUN) {
                if (e->arity != x->l2.n) die_at(x->line, "`", x->a->s, x->a->n, "` takes a different number of arguments");
                call_begin(x->line); outs("apply '"); out(e->s, e->n); outs("@"); outi(e->id); outs("'/"); outi(e->arity); outs("(");
                gen_list(&x->l2, 0, env); outs(")"); call_end(x->line); return;
            }
        }
        call_begin(x->line); outs("apply "); gen(x->a, env); outs("("); gen_list(&x->l2, 0, env); outs(")"); call_end(x->line);
        return;
    case E_METHOD:
        if (is_remote(x, env)) {
            call_begin(x->line); outs("call "); gen_atom(x->a->s, x->a->n); outs(":"); gen_atom(x->s, x->n); outs("(");
            gen_list(&x->l2, 0, env); outs(")"); call_end(x->line); return;
        }
        gen_named_call(x, x->s, x->n, x->a, env);
        return;
    case E_FUNC: {
        if (x->vararg) die_at(x->line, "only functions of the module can take `...`", "", 0, "");
        Env *fe = env; depth++;
        outs("fun (");
        for (int i = 0; i < x->l1.n; i++) { if (i) outs(", "); fe = bind(fe, x->l1.v[i]->s, x->l1.v[i]->n, 0, L_VAR); outvar(fe); }
        outs(") ->\n");
        void gen_body(Node *b, Env *env);
        gen_body(x->d, fe);
        depth--;
        return;
    }
    case E_TABLE: {
        outs("~{"); int pos = 1;
        for (int i = 0; i < x->l1.n; i++) {
            if (i) outs(",");
            if (x->l1.v[i]) gen(x->l1.v[i], env); else outi(pos++);
            outs("=>"); gen(x->l2.v[i], env);
        }
        outs("}~"); return;
    }
    case E_UN:
        call_begin(x->line);
        if (x->op == '-') { erl("-"); gen(x->a, env); outs(")"); }
        else if (x->op == '#') { rt("len"); gen(x->a, env); outs(")"); }
        else if (is_bool(x->a)) { erl("not"); gen(x->a, env); outs(")"); }
        else { rt("not"); gen(x->a, env); outs(")"); }
        call_end(x->line); return;
    case E_AND: case E_OR: {
        int t = ++counter;
        outs("let <"); outtmp(t); outs("> = "); gen(x->a, env); outs(" in case "); outtmp(t); outs(" of ");
        if (x->kind == E_AND) { outs("<'false'> when 'true' -> "); outtmp(t); outs(" <'nil'> when 'true' -> "); outtmp(t); outs(" <_> when 'true' -> "); gen(x->b, env); }
        else { outs("<'false'> when 'true' -> "); gen(x->b, env); outs(" <'nil'> when 'true' -> "); gen(x->b, env); outs(" <_> when 'true' -> "); outtmp(t); }
        outs(" end");
        return;
    }
    case E_BIN: {
        const char *f = 0, *r = 0;
        switch (x->op) {
        case '+': f = "+"; break; case '-': f = "-"; break; case '*': f = "*"; break; case '/': f = "/"; break;
        case '=': f = "=="; break; case '~': f = "/="; break; case '<': f = "<"; break; case '>': f = ">"; break;
        case 'l': f = "=<"; break; case 'g': f = ">="; break;
        case '%': r = "mod"; break; case '\\': r = "idiv"; break; case '^': r = "pow"; break; case '.': r = "cat"; break;
        }
        call_begin(x->line);
        if (f) erl(f); else rt(r);
        gen(x->a, env); outs(", "); gen(x->b, env); outs(")");
        call_end(x->line);
        return;
    }
    }
    die_at(x->line, "that can't be used as a value", "", 0, "");
}

/* ------------------------------------------------------------ statements */

/* What to do at the end of a block. */
enum { K_NIL, K_APPLY, K_UNTIL };
typedef struct Kont Kont;
struct Kont {
    int kind;
    int fn, letrec;            /* K_APPLY: a join variable, or a letrec function (`letrec` set) */
    const char *fname; int fn_n;
    Ids ids;                   /* the locals it's passed */
    const char *pre;           /* text of arguments that come first: a loop's counter */
    Node *cond; Kont *loop, *after;   /* K_UNTIL */
};

static void gen_stmts(Node *b, int i, Env *env, Kont *k, Kont *brk);

static void apply_args(Kont *k, Env *env) {
    if (k->pre) outs(k->pre);
    for (int i = 0; i < k->ids.n; i++) {
        if (i || k->pre) outs(", ");
        Env *e = by_id(env, k->ids.v[i]); outvar(e);
    }
}
static void gen_cond(Node *c, Env *env);
static void finish(Kont *k, Env *env) {
    switch (k->kind) {
    case K_NIL: outs("'nil'"); return;
    case K_APPLY:
        outs("apply ");
        if (k->letrec) { outs("'"); out(k->fname, k->fn_n); outs("@"); outi(k->fn); outs("'/"); outi(k->ids.n + (k->pre != 0)); }
        else outtmp(k->fn);
        outs("("); apply_args(k, env); outs(")");
        return;
    case K_UNTIL:
        gen_cond(k->cond, env); finish(k->after, env); outs(" <_> when 'true' -> "); finish(k->loop, env); outs(" end");
        return;
    }
}

/* `case` on Lua's truth (nil and false are false), ending after the true branch. */
static void gen_cond(Node *c, Env *env) {
    outs("case "); gen(c, env);
    if (is_bool(c)) { outs(" of <'true'> when 'true' -> "); return; }
    int t = ++counter;
    outs(" of <"); outtmp(t); outs("> when call 'erlang':'and'(call 'erlang':'=/='("); outtmp(t); outs(", 'false'), call 'erlang':'=/='("); outtmp(t); outs(", 'nil')) -> ");
}

/* Bind fresh variables for the locals in `ids`, as a function's parameters. */
static Env *params(Ids *ids, Env *env) {
    for (int i = 0; i < ids->n; i++) {
        Env *o = by_id(env, ids->v[i]);
        env = bind(env, o->s, o->n, o->id, L_VAR);
        if (i) outs(", ");
        outvar(env);
    }
    return env;
}

/* Code after a structured statement becomes a join function, unless there is
 * none: then the branches go straight to `k`. */
static Kont *join(Node *b, int i, Ids *ids, Env *env, Kont *k, Kont *brk) {
    if (i == b->l1.n) return k;
    Kont *j = alloc(sizeof *j); j->kind = K_APPLY; j->fn = ++counter; j->ids = *ids;
    outs("let <"); outtmp(j->fn); outs("> = fun (");
    Env *je = params(ids, env);
    outs(") ->\n");
    gen_stmts(b, i, je, k, brk);
    outs("\nin ");
    return j;
}
static void assigned_ids(Node *s, Env *env, Ids *o) { Scope *sc = 0; assigned_stmt(s, &sc, env, o); }

static void no_captured_assign(Node *t, Env *env) {
    Node *r = root_of(t);
    if (!r) return;
    Env *e = lookup(env, r->s, r->n);
    if (!e) die_at(t->line, "there's no local `", r->s, r->n, "` (declare it with `local`)");
    if (e->kind != L_VAR) die_at(t->line, "`", r->s, r->n, "` is a function, and can't be assigned to");
    if (e->depth < depth) die_at(t->line, "`", r->s, r->n, "` belongs to an outer function. On the BEAM nothing changes in place, so a function can't change its caller's locals: return the new value instead");
}

static Env *assign(Node *t, const char *vtext, Env *env) {
    /* a.b.c = v rebinds a: a = setindex(a, b, setindex(a.b, c, v)) */
    Node *r = root_of(t);
    Env *e = lookup(env, r->s, r->n);
    Env *ne = bind(env, e->s, e->n, e->id, L_VAR); ne->depth = e->depth;
    outs("let <"); outvar(ne); outs("> = ");
    Node *chain[64]; int n = 0;
    for (Node *p = t; p->kind == E_INDEX; p = p->a) { if (n == 64) die("that's too deep"); chain[n++] = p; }
    for (int i = n - 1; i >= 0; i--) { call_begin(t->line); rt("setindex"); gen(chain[i]->a, env); outs(", "); gen(chain[i]->b, env); outs(", "); }
    outs(vtext);
    for (int i = 0; i < n; i++) { outs(")"); call_end(t->line); }
    outs(" in ");
    return ne;
}

static void gen_pattern(Node *p, Env **env, Node *guards[], int *ng, int alias_for_len) {
    (void)alias_for_len;
    switch (p->kind) {
    case P_WILD: outs("_"); return;
    case P_BIND: {
        Env *prev = lookup(*env, p->s, p->n);
        *env = bind(*env, p->s, p->n, 0, L_VAR);
        if (prev && prev->depth == depth && prev->kind == L_VAR) { /* shadows */ }
        outvar(*env); return;
    }
    case P_LIT: {
        Node *x = p->a;
        if (x->kind == E_UN) { outs("-"); gen_number(x->a); return; }
        gen(x, *env); return;
    }
    case P_ARRAY: case P_MAP: {
        int v = ++counter;
        outtmp(v); outs(" = ~{");
        for (int i = 0; i < p->l2.n; i++) {
            if (i) outs(",");
            if (p->kind == P_ARRAY) outi(i + 1); else gen(p->l1.v[i], *env);
            outs(":=");
            gen_pattern(p->l2.v[i], env, guards, ng, 0);
        }
        outs("}~");
        if (p->kind == P_ARRAY) {
            if (*ng == 64) die("this pattern is too big");
            Node *g = node(E_INT, p->line); g->op = v; g->n = p->l2.n; guards[(*ng)++] = g;
        }
        return;
    }
    }
}
static void gen_guard(Node *x, Env *env);
static void gen_clause(Node *c, Env *env, Kont *k, Kont *brk) {
    Node *guards[64]; int ng = 0;
    outs("<");
    Env *ce = env;
    gen_pattern(c->a, &ce, guards, &ng, 0);
    outs("> when ");
    int parts = ng + (c->b != 0);
    for (int i = 1; i < parts; i++) outs("call 'erlang':'and'(");
    for (int i = 0; i < ng; i++) {
        if (i) outs(", ");
        outs("call 'erlang':'=:='(call 'erlang':'map_size'("); outtmp(guards[i]->op); outs("), "); outi(guards[i]->n); outs(")");
        if (i) outs(")");
    }
    if (c->b) { if (ng) outs(", "); gen_guard(c->b, ce); if (ng) outs(")"); }
    if (!parts) outs("'true'");
    outs(" ->\n");
    gen_stmts(c->d, 0, ce, k, brk);
    outs("\n");
}
/* Guards can only use comparisons, arithmetic and Erlang's type tests. */
static void gen_guard(Node *x, Env *env) {
    switch (x->kind) {
    case E_AND: case E_OR: erl(x->kind == E_AND ? "and" : "or"); gen_guard(x->a, env); outs(", "); gen_guard(x->b, env); outs(")"); return;
    case E_UN: if (x->op == '!') { erl("not"); gen_guard(x->a, env); outs(")"); return; } break;
    case E_BIN: if (x->op == '%' || x->op == '\\' || x->op == '^' || x->op == '.') break;
        { const char *f = 0;
          switch (x->op) { case '+': f = "+"; break; case '-': f = "-"; break; case '*': f = "*"; break; case '/': f = "/"; break;
          case '=': f = "=="; break; case '~': f = "/="; break; case '<': f = "<"; break; case '>': f = ">"; break; case 'l': f = "=<"; break; case 'g': f = ">="; break; }
          erl(f); gen_guard(x->a, env); outs(", "); gen_guard(x->b, env); outs(")"); return; }
    case E_METHOD: if (is_remote(x, env) && x->a->n == 6 && meq(x->a->s, "erlang", 6)) { erl(""); on--; out(x->s, x->n); outs("'("); for (int i = 0; i < x->l2.n; i++) { if (i) outs(", "); gen_guard(x->l2.v[i], env); } outs(")"); return; } break;
    case E_CALL: case E_INDEX: case E_TABLE: case E_FUNC: break;
    default: gen(x, env); return;
    }
    die_at(x->line, "an `if` after a pattern can only compare, do arithmetic, and call erlang:is_integer(x) and the like", "", 0, "");
}

static void gen_stmts(Node *b, int i, Env *env, Kont *k, Kont *brk) {
    if (i == b->l1.n) { finish(k, env); return; }
    Node *s = b->l1.v[i];
    cur_line = s->line;
    switch (s->kind) {
    case S_LOCAL: {
        int nn = s->l1.n, nv = s->l2.n;
        Env *ne = env;
        if (nv == 1 && nn > 1) {          /* local a, b = t: take t[1], t[2] */
            int t = ++counter;
            outs("let <"); outtmp(t); outs("> = "); gen(s->l2.v[0], env); outs(" in ");
            for (int j = 0; j < nn; j++) {
                ne = bind(ne, s->l1.v[j]->s, s->l1.v[j]->n, 0, L_VAR);
                outs("let <"); outvar(ne); outs("> = "); call_begin(s->line); rt("index"); outtmp(t); outs(", "); outi(j + 1); outs(")"); call_end(s->line); outs(" in ");
            }
        } else {
            if (nv > nn) die("there are more values than names");
            Env *vals[64]; if (nn > 64) die("too many names");
            for (int j = 0; j < nn; j++) vals[j] = ne = bind(ne, s->l1.v[j]->s, s->l1.v[j]->n, 0, L_VAR);
            outs("let <");
            for (int j = 0; j < nn; j++) { if (j) outs(","); outvar(vals[j]); }
            outs("> = <");
            for (int j = 0; j < nn; j++) { if (j) outs(","); if (j < nv) gen(s->l2.v[j], env); else outs("'nil'"); }
            outs("> in\n");
        }
        gen_stmts(b, i + 1, ne, k, brk);
        return;
    }
    case S_ASSIGN: {
        int nn = s->l1.n, nv = s->l2.n;
        for (int j = 0; j < nn; j++) no_captured_assign(s->l1.v[j], env);
        int t0 = counter + 1; counter += nn;
        if (nv == 1 && nn > 1) {
            int t = ++counter;
            outs("let <"); outtmp(t); outs("> = "); gen(s->l2.v[0], env); outs(" in ");
            for (int j = 0; j < nn; j++) { outs("let <"); outtmp(t0 + j); outs("> = "); call_begin(s->line); rt("index"); outtmp(t); outs(", "); outi(j + 1); outs(")"); call_end(s->line); outs(" in "); }
        } else {
            if (nv > nn) die("there are more values than targets");
            outs("let <"); for (int j = 0; j < nn; j++) { if (j) outs(","); outtmp(t0 + j); }
            outs("> = <"); for (int j = 0; j < nn; j++) { if (j) outs(","); if (j < nv) gen(s->l2.v[j], env); else outs("'nil'"); }
            outs("> in\n");
        }
        Env *ne = env;
        for (int j = 0; j < nn; j++) {
            char *vt = alloc(24); int m = 0, w = t0 + j; char d[16]; int dn = 0;
            do d[dn++] = (char)('0' + w % 10); while (w /= 10);
            vt[m++] = '_'; vt[m++] = '@'; while (dn) vt[m++] = d[--dn];
            ne = assign(s->l1.v[j], vt, ne);
        }
        gen_stmts(b, i + 1, ne, k, brk);
        return;
    }
    case S_EXPR:
        if (is_updater(s->a, env)) {
            no_captured_assign(s->a->a, env);
            int t = ++counter;
            outs("let <"); outtmp(t); outs("> = "); gen(s->a, env); outs(" in ");
            char *vt = alloc(24); int m = 0, w = t; char d[16]; int dn = 0;
            do d[dn++] = (char)('0' + w % 10); while (w /= 10);
            vt[m++] = '_'; vt[m++] = '@'; while (dn) vt[m++] = d[--dn];
            gen_stmts(b, i + 1, assign(s->a->a, vt, env), k, brk);
            return;
        }
        outs("do "); gen(s->a, env); outs("\n");
        gen_stmts(b, i + 1, env, k, brk);
        return;
    case S_RETURN:
        if (!s->l2.n) outs("'nil'");
        else if (s->l2.n == 1) gen(s->l2.v[0], env);
        else { outs("~{"); for (int j = 0; j < s->l2.n; j++) { if (j) outs(","); outi(j + 1); outs("=>"); gen(s->l2.v[j], env); } outs("}~"); }
        return;
    case S_BREAK:
        if (!brk) die("`break` is only inside a loop");
        finish(brk, env);
        return;
    case S_LOCALFN: {
        Env *fe = bind(env, s->s, s->n, 0, L_FUN); fe->arity = s->a->l1.n;
        if (s->a->vararg) die("only functions of the module can take `...`");
        outs("letrec '"); out(s->s, s->n); outs("@"); outi(fe->id); outs("'/"); outi(fe->arity); outs(" = ");
        gen(s->a, fe);
        outs("\nin ");
        gen_stmts(b, i + 1, fe, k, brk);
        return;
    }
    case S_DO: {
        Ids ids = { 0 }; assigned_ids(s, env, &ids);
        Kont *j = join(b, i + 1, &ids, env, k, brk);
        gen_stmts(s->d, 0, env, j, brk);
        return;
    }
    case S_IF: {
        Ids ids = { 0 }; assigned_ids(s, env, &ids);
        Kont *j = join(b, i + 1, &ids, env, k, brk);
        for (int c = 0; c < s->l1.n; c++) {
            gen_cond(s->l1.v[c], env);
            gen_stmts(s->l2.v[c], 0, env, j, brk);
            outs("\n <_> when 'true' -> ");
        }
        if (s->d) gen_stmts(s->d, 0, env, j, brk); else finish(j, env);
        for (int c = 0; c < s->l1.n; c++) outs(" end");
        return;
    }
    case S_RECEIVE: case S_MATCH: {
        Ids ids = { 0 }; assigned_ids(s, env, &ids);
        Kont *j = join(b, i + 1, &ids, env, k, brk);
        int t = ++counter;
        if (s->kind == S_MATCH) { outs("case "); gen(s->a, env); outs(" of\n"); }
        else outs("receive\n");
        for (int c = 0; c < s->l1.n; c++) gen_clause(s->l1.v[c], env, j, brk);
        if (s->kind == S_MATCH) {
            outs("<"); outtmp(t); outs("> when 'true' ->\n");
            if (s->d) gen_stmts(s->d, 0, env, j, brk);
            else { call_begin(s->line); rt("nomatch"); outtmp(t); outs(")"); call_end(s->line); }
            outs("\nend");
        } else {
            outs("after ");
            if (s->a) { gen(s->a, env); outs(" ->\n"); gen_stmts(s->d, 0, env, j, brk); }
            else outs("'infinity' -> 'true'");
        }
        return;
    }
    case S_WHILE: case S_REPEAT: case S_NUMFOR: case S_GENFOR: {
        Ids ids = { 0 }; assigned_ids(s, env, &ids);
        Kont *after = join(b, i + 1, &ids, env, k, brk);
        Kont *loop = alloc(sizeof *loop);
        loop->kind = K_APPLY; loop->letrec = 1; loop->fn = ++counter; loop->ids = ids;
        loop->fname = s->kind == S_WHILE ? "while" : s->kind == S_REPEAT ? "repeat" : "for"; loop->fn_n = slen(loop->fname);
        int hidden = s->kind == S_NUMFOR || s->kind == S_GENFOR;
        int lim = 0, step = 0, cnt = 0, up = 1, pair = 0;
        if (s->kind == S_NUMFOR) {
            int start = ++counter; lim = ++counter; step = ++counter;
            outs("let <"); outtmp(start); outs(","); outtmp(lim); outs(","); outtmp(step); outs("> = <");
            gen(s->a, env); outs(","); gen(s->b, env); outs(",");
            if (s->c) gen(s->c, env); else outs("1");
            outs("> in\n");
            up = !s->c || s->c->kind == E_INT ? 1 : s->c->kind == E_UN && s->c->op == '-' && s->c->a->kind == E_INT ? -1 : 0;
            loop->pre = 0;
            /* the counter is the loop function's first argument */
            cnt = start;
        }
        if (hidden) loop->pre = "";
        outs("letrec '"); out(loop->fname, loop->fn_n); outs("@"); outi(loop->fn); outs("'/"); outi(ids.n + hidden); outs(" = fun (");
        int cv = 0;
        if (hidden) { cv = ++counter; outtmp(cv); if (ids.n) outs(", "); }
        Env *le = params(&ids, env);
        outs(") ->\n");
        Env *be = le;
        Kont *body_k = loop;
        if (s->kind == S_WHILE) { gen_cond(s->a, le); }
        else if (s->kind == S_NUMFOR) {
            outs("case ");
            if (up) { erl(up > 0 ? "=<" : ">="); outtmp(cv); outs(", "); outtmp(lim); outs(")"); }
            else { rt("forcont"); outtmp(cv); outs(", "); outtmp(lim); outs(", "); outtmp(step); outs(")"); }
            outs(" of <'true'> when 'true' -> ");
            be = bind(le, s->s, s->n, 0, L_VAR);
            outs("let <"); outvar(be); outs("> = "); outtmp(cv); outs(" in ");
            char *pre = alloc(96), d[16]; int m = 0, dn = 0, w;
            const char *a = "call 'erlang':'+'("; while (*a) pre[m++] = *a++;
            pre[m++] = '_'; pre[m++] = '@'; w = cv; do d[dn++] = (char)('0' + w % 10); while (w /= 10); while (dn) pre[m++] = d[--dn];
            pre[m++] = ','; pre[m++] = ' '; pre[m++] = '_'; pre[m++] = '@'; w = step; do d[dn++] = (char)('0' + w % 10); while (w /= 10); while (dn) pre[m++] = d[--dn];
            pre[m++] = ')';
            Kont *nk = alloc(sizeof *nk); *nk = *loop; nk->pre = pre; body_k = nk;
        } else if (s->kind == S_GENFOR) {
            int h = pair = ++counter, tl = ++counter;
            outs("case "); outtmp(cv); outs(" of <["); outtmp(h); outs("|"); outtmp(tl); outs("]> when 'true' -> ");
            if (s->l1.n == 2) {
                Env *ke = bind(le, s->l1.v[0]->s, s->l1.v[0]->n, 0, L_VAR);
                be = bind(ke, s->l1.v[1]->s, s->l1.v[1]->n, 0, L_VAR);
                outs("case "); outtmp(h); outs(" of <{"); outvar(ke); outs(","); outvar(be); outs("}> when 'true' -> ");
            } else {
                be = bind(le, s->l1.v[0]->s, s->l1.v[0]->n, 0, L_VAR);
                outs("let <"); outvar(be); outs("> = "); outtmp(h); outs(" in ");
            }
            char *pre = alloc(24), d[16]; int m = 0, dn = 0, w = tl;
            pre[m++] = '_'; pre[m++] = '@'; do d[dn++] = (char)('0' + w % 10); while (w /= 10); while (dn) pre[m++] = d[--dn];
            Kont *nk = alloc(sizeof *nk); *nk = *loop; nk->pre = pre; body_k = nk;
        }
        if (s->kind == S_REPEAT) {
            Kont *u = alloc(sizeof *u); u->kind = K_UNTIL; u->cond = s->a; u->loop = loop; u->after = after; body_k = u;
        }
        gen_stmts(s->d, 0, be, body_k, after);
        if (s->kind == S_GENFOR && s->l1.n == 2) { outs("\n <_> when 'true' -> "); rt("badpair"); outtmp(pair); outs(") end"); }
        if (s->kind != S_REPEAT) { outs("\n <_> when 'true' -> "); finish(after, le); outs(" end"); }
        outs("\nin apply '"); out(loop->fname, loop->fn_n); outs("@"); outi(loop->fn); outs("'/"); outi(ids.n + hidden); outs("(");
        if (s->kind == S_NUMFOR) { outtmp(cnt); if (ids.n) outs(", "); }
        if (s->kind == S_GENFOR) { rt("iter"); gen(s->a, env); outs(", "); outi(s->l1.n); outs(")"); if (ids.n) outs(", "); }
        for (int j = 0; j < ids.n; j++) { if (j) outs(", "); outvar(by_id(env, ids.v[j])); }
        outs(")");
        return;
    }
    }
    die("internal error: unknown statement");
}

void gen_body(Node *b, Env *env) {
    Kont k = { 0 };
    gen_stmts(b, 0, env, &k, 0);
}

/* ------------------------------------------------------------ the module */

void luaj_compile(const char *name, const char *text, int len) {
    file_name = name;
    int a = 0, e = slen(name);
    for (int i = 0; i < e; i++) if (name[i] == '/') a = i + 1;
    if (e - a > 5 && meq(name + e - 5, ".luaj", 5)) e -= 5;
    module = name + a; module_n = e - a;
    base_name = name + a; base_n = slen(name) - a;
    if (!module_n) die("the file needs a name");
    for (int i = 0; i < module_n; i++) if (!is_alpha(module[i]) && !is_digit(module[i])) die("a Luaj file's name can only have letters, digits and _, because it names the Erlang module");

    src = lp = text; lend = text + len; lline = 1; next();
    Node *top = block();
    if (tok.kind != T_EOF) expected("a statement");

    /* Top-level functions belong to the module; everything else is main(). */
    Node *main_body = node(S_DO, 1);
    for (int i = 0; i < top->l1.n; i++) {
        Node *s = top->l1.v[i];
        if (s->kind == S_LOCALFN) {
            int arity = s->a->l1.n + s->a->vararg;
            if (find_modfn(s->s, s->n, arity) && find_modfn(s->s, s->n, arity)->arity == arity) die_at(s->line, "`", s->s, s->n, "` is defined twice");
            if (nmodfns == 1024) die("too many functions");
            modfns[nmodfns++] = (ModFn){ s->s, s->n, arity, s->a->vararg, s->a };
        } else lpush(&main_body->l1, s);
    }

    outs("module "); gen_atom(module, module_n); outs(" ['main'/0");
    for (int i = 0; i < nmodfns; i++) { outs(", "); gen_atom(modfns[i].s, modfns[i].n); outs("/"); outi(modfns[i].arity); }
    outs("]\n    attributes []\n");
    for (int i = 0; i < nmodfns; i++) {
        ModFn *f = &modfns[i];
        gen_atom(f->s, f->n); outs("/"); outi(f->arity); outs(" =\n    ");
        Env *fe = 0; depth = 1;
        outs("fun (");
        for (int j = 0; j < f->fn->l1.n; j++) { if (j) outs(", "); fe = bind(fe, f->fn->l1.v[j]->s, f->fn->l1.v[j]->n, 0, L_VAR); outvar(fe); }
        if (f->vararg) { if (f->fn->l1.n) outs(", "); fe = bind(fe, "...", 3, 0, L_VAR); outvar(fe); }
        outs(") ->\n");
        cur_line = f->fn->line;
        gen_body(f->fn->d, fe);
        outs("\n");
    }
    if (find_modfn("main", 4, 0)) die("`main` is the top-level code of the file, so a function can't be called that");
    depth = 1;
    outs("'main'/0 =\n    fun () ->\n");
    gen_body(main_body, 0);
    outs("\nend\n");
    flush();
}
