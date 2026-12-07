/* miniJanren (Jordan's miniKanren): logic programming in TI-BASIC.
 *
 *   :Rel LOC(N,X,Y)            a relation; each line of its body is a goal
 *   :LINE(S)                   S is a line of the puzzle input
 *   :Conde                     one of these blocks of goals holds
 *   :S=N+" is at "+A+","+B     unify: this is a pattern match on S
 *   :Or
 *   ...
 *   :End
 *   :End
 *   :Run 1,X,Y                 the first answer for X and Y
 *   :LOC("SHOVEL",X,Y)
 *   :End
 *   :Disp X,Y
 *
 * `=` in a goal is a constraint, not an assignment. Plain terms unify.
 * Arithmetic is solved for whichever variable is unknown (2X=P+Q gives
 * whichever of X, P, Q is missing), and a string equation with unknown
 * pieces is matched against a known string, trying each way to split it.
 * A constraint that can't be decided yet waits until its variables are
 * bound, so the order of goals doesn't matter.
 *
 * The search is depth first, with backtracking through a stack of choice
 * points and a trail of bindings, as in Prolog's WAM. Everything a branch
 * allocates is freed when the search backtracks out of it, so there is no
 * garbage collector. The search never recurses in C.
 *
 * Outside Rel and Run it's TI-BASIC: Disp, If/Then/Else, For(, While, →.
 */
#include <stdint.h>
#include "janren.h"

typedef int64_t i64;
typedef uint64_t u64;
typedef uint32_t u32;
typedef u64 V;

static void mcopy(void *d, const void *s, unsigned long n) { __builtin_memmove(d, s, n); }
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

/* ------------------------------------------------------------ errors */

/* Errors are written as a TI-83 would: ERR:SYNTAX, ERR:DATA TYPE ... */
static char eb[2048];
static int en;
static const char *file_name = "?";
static const char *parse_file;
static int cur_line;

static void ew(const char *s, int n) { while (n-- > 0 && en < (int)sizeof eb - 2) eb[en++] = *s++; }
static void es(const char *s) { ew(s, slen(s)); }
static int fmt_i64(i64 v, char *b) {
    char t[24]; int n = 0, k = 0;
    u64 u = v < 0 ? -(u64)v : (u64)v;
    do t[n++] = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) b[k++] = '-';
    while (n) b[k++] = t[--n];
    return k;
}
static void ei(i64 v) { char b[24]; ew(b, fmt_i64(v, b)); }
static void err_begin(const char *kind) { en = 0; es(file_name); es(":"); ei(cur_line); es(": ERR:"); es(kind); }
static _Noreturn void err_end(void) { ew("\n", 1); plat_write(eb, en); plat_fail(); }
static _Noreturn void die(const char *kind, const char *msg) {
    err_begin(kind);
    if (msg) { es(" ("); es(msg); es(")"); }
    err_end();
}

/* ------------------------------------------------------------ memory */

/* Two arenas: `perm` for the program and anything that outlives a search
 * (answers), and `heap` for the search, which is reset on backtracking. */
static unsigned char perm_mem[192u << 20] __attribute__((aligned(16)));
static unsigned char heap_mem[320u << 20] __attribute__((aligned(16)));
static unsigned long perm_used, heap_used;
static int searching;

static void *palloc(unsigned long n) {
    n = (n + 7) & ~7ul;
    if (n > sizeof perm_mem - perm_used) die("MEMORY", "out of memory");
    void *p = perm_mem + perm_used; perm_used += n;
    unsigned char *c = p; for (unsigned long i = 0; i < n; i++) c[i] = 0;
    return p;
}
static void *halloc(unsigned long n) {
    n = (n + 7) & ~7ul;
    if (n > sizeof heap_mem - heap_used) die("MEMORY", "the search ran out of memory");
    void *p = heap_mem + heap_used; heap_used += n;
    unsigned char *c = p; for (unsigned long i = 0; i < n; i++) c[i] = 0;
    return p;
}
static void *talloc(unsigned long n) { return searching ? halloc(n) : palloc(n); }

/* ------------------------------------------------------------ values */

/* Integers are immediate (low bit set). Everything else is a pointer to an
 * object starting with Hdr: fractions, strings, lists, logic variables, and
 * expressions over variables that aren't known yet. */
enum { K_RAT = 1, K_STR, K_LIST, K_VAR, K_OP, K_LIN, K_UNBOUND };
typedef struct { u32 k, n; } Hdr;
typedef struct { Hdr h; i64 num, den; } Rat;
typedef struct { Hdr h; const char *s; } Str;
typedef struct { Hdr h; V a[]; } List;
typedef struct { Hdr h; V val, watch; } Var;  /* val == 0: unbound. watch: the constraints waiting on it */
typedef struct { Hdr h; u32 op, pad; V a[]; } Op;

#define IS_INT(v) ((v) & 1)
#define INTV(v)   ((i64)(v) >> 1)
#define MKI(i)    (((u64)(i) << 1) | 1)
#define H(v)      ((Hdr *)(uintptr_t)(v))
#define VP(p)     ((V)(uintptr_t)(p))
#define KIND(v)   (IS_INT(v) ? 0 : H(v)->k)

static int fits(i64 r) { return (i64)((u64)r << 1) >> 1 == r; }

static int mul_ovf(i64 a, i64 b, i64 *r) {   /* no __multi3 on wasm32 */
    const i64 MAX = (i64)(~(u64)0 >> 1), MIN = -MAX - 1;
    if (a > 0 ? (b > 0 ? a > MAX / b : b < MIN / a)
              : (b > 0 ? a < MIN / b : a != 0 && b < MAX / a)) return 1;
    *r = (i64)((u64)a * (u64)b);
    return 0;
}

static V UNBOUND;

static i64 gcd(i64 a, i64 b) { if (a < 0) a = -a; if (b < 0) b = -b; while (b) { i64 t = a % b; a = b; b = t; } return a; }

static V mkq(i64 n, i64 d) {
    if (d == 0) die("DIVIDE BY 0", 0);
    if (d < 0) { if (n == INT64_MIN || d == INT64_MIN) die("OVERFLOW", 0); n = -n; d = -d; }
    i64 g = gcd(n, d); if (g > 1) { n /= g; d /= g; }
    if (d == 1 && fits(n)) return MKI(n);
    Rat *r = talloc(sizeof *r);
    r->h.k = K_RAT; r->num = n; r->den = d;
    return VP(r);
}
static int is_num(V v) { return IS_INT(v) || KIND(v) == K_RAT; }
static void getq(V v, i64 *n, i64 *d) {
    if (IS_INT(v)) { *n = INTV(v); *d = 1; }
    else { *n = ((Rat *)H(v))->num; *d = ((Rat *)H(v))->den; }
}
static V qadd(V a, V b, int sub) {
    i64 an, ad, bn, bd, x, y, z;
    getq(a, &an, &ad); getq(b, &bn, &bd);
    if (sub) { if (bn == INT64_MIN) die("OVERFLOW", 0); bn = -bn; }
    /* Over the least common denominator, to keep the numbers small. */
    i64 g = gcd(ad, bd);
    if (mul_ovf(an, bd / g, &x) || mul_ovf(bn, ad / g, &y) || __builtin_add_overflow(x, y, &x) || mul_ovf(ad / g, bd, &z)) die("OVERFLOW", 0);
    return mkq(x, z);
}
static V qmul(V a, V b) {
    i64 an, ad, bn, bd, x, z;
    getq(a, &an, &ad); getq(b, &bn, &bd);
    i64 g1 = gcd(an, bd), g2 = gcd(bn, ad);
    if (g1 > 1) { an /= g1; bd /= g1; }
    if (g2 > 1) { bn /= g2; ad /= g2; }
    if (mul_ovf(an, bn, &x) || mul_ovf(ad, bd, &z)) die("OVERFLOW", 0);
    return mkq(x, z);
}
static V qdiv(V a, V b) {
    i64 bn, bd; getq(b, &bn, &bd);
    if (bn == 0) die("DIVIDE BY 0", 0);
    return qmul(a, mkq(bd, bn));
}
static int qcmp(V a, V b) {
    V d = qadd(a, b, 1); i64 n, dd; getq(d, &n, &dd);
    return n < 0 ? -1 : n > 0;
}
static int qzero(V a) { return IS_INT(a) && INTV(a) == 0; }

static V mkstr(const char *s, int n) {
    Str *x = talloc(sizeof *x);
    x->h.k = K_STR; x->h.n = (u32)n; x->s = s;
    return VP(x);
}
#define STR(v) ((Str *)H(v))

static V mklist(int n) {
    List *l = talloc(sizeof(List) + sizeof(V) * (unsigned long)n);
    l->h.k = K_LIST; l->h.n = (u32)n;
    return VP(l);
}
#define LIST(v) ((List *)H(v))

static V fresh(void) { Var *x = halloc(sizeof *x); x->h.k = K_VAR; return VP(x); }

/* ------------------------------------------------------------ bindings */

/* A variable can be bound to a value, another variable, or a linear
 * expression c1*X1 + c2*X2 + ... + k in variables that were unknown at the
 * time. That last is how the arithmetic solver eliminates a variable: it's
 * Gaussian elimination by substitution, and backtracking undoes it like
 * any other binding. */
typedef struct { Hdr h; V k; V t[]; } LinE;   /* h.n terms: t[2i] var, t[2i+1] coefficient */
#define LINEXP(v) ((LinE *)H(v))

/* Every change the search makes goes on the trail, with what it was
 * before: bindings, and the lists of constraints waiting on variables. */
typedef struct { V *slot; V old; } Trail;
#define NTRAIL (1 << 23)
static Trail trail[NTRAIL];
static u32 ntrail;

static void set_slot(V *slot, V t) {
    if (ntrail == NTRAIL) die("MEMORY", "too many bindings");
    trail[ntrail].slot = slot; trail[ntrail].old = *slot; ntrail++;
    *slot = t;
}
static void set_var(Var *x, V t) { set_slot(&x->val, t); }
static void wake_var(Var *x);
/* Binding a variable wakes the constraints that were waiting on it. */
static void bind(V var, V t) { set_var((Var *)H(var), t); wake_var((Var *)H(var)); }
static void undo(u32 mark) { while (ntrail > mark) { ntrail--; *trail[ntrail].slot = trail[ntrail].old; } }

/* Summing up a linear expression: coefficients by variable, and a constant. */
typedef struct { Var *key; u32 stamp; int idx; } Slot;
#define ACC_SLOTS (1 << 16)
#define ACC_TERMS (1 << 15)
typedef struct { Slot tab[ACC_SLOTS]; V var[ACC_TERMS], coef[ACC_TERMS]; int n; V k; u32 stamp; } Acc;
static Acc acc_post, acc_norm;

static void acc_reset(Acc *a) { a->n = 0; a->k = MKI(0); a->stamp++; }
static void acc_term(Acc *a, V var, V c) {
    Var *x = (Var *)H(var);
    for (u32 i = ((u32)((uintptr_t)x >> 3) * 2654435761u) >> 16;; i = (i + 1) & (ACC_SLOTS - 1)) {
        Slot *s = &a->tab[i];
        if (s->stamp != a->stamp) {
            if (a->n == ACC_TERMS) die("MEMORY", "an equation has too many unknowns");
            s->stamp = a->stamp; s->key = x; s->idx = a->n;
            a->var[a->n] = var; a->coef[a->n++] = c;
            return;
        }
        if (s->key == x) { a->coef[s->idx] = qadd(a->coef[s->idx], c, 0); return; }
    }
}
/* The sum as a value: a number, if no unknowns are left in it. */
static V acc_make(Acc *a) {
    int n = 0;
    for (int i = 0; i < a->n; i++) if (!qzero(a->coef[i])) n++;
    if (!n) return a->k;
    LinE *e = talloc(sizeof(LinE) + sizeof(V) * 2 * (unsigned long)n);
    e->h.k = K_LIN; e->h.n = (u32)n; e->k = a->k;
    for (int i = 0, j = 0; i < a->n; i++)
        if (!qzero(a->coef[i])) { e->t[2 * j] = a->var[i]; e->t[2 * j + 1] = a->coef[i]; j++; }
    return VP(e);
}

/* Follow a variable's bindings, stopping at one bound to an expression. */
static V chase(V v) {
    while (KIND(v) == K_VAR) {
        V t = ((Var *)H(v))->val;
        if (!t || KIND(t) == K_LIN) return v;
        v = t;
    }
    return v;
}
static int lin_fresh(LinE *e) {   /* all its variables are still unknown */
    for (u32 i = 0; i < e->h.n; i++) if (((Var *)H(e->t[2 * i]))->val) return 0;
    return 1;
}
static _Noreturn void type_err(const char *what, V v);

/* Bring a variable's expression up to date: variables in it that have since
 * been solved are substituted, innermost first. With an explicit stack, as
 * a chain of substitutions can be long. */
static Var *nstack[1 << 16];
static void norm_var(Var *x) {
    int sp = 0;
    nstack[sp++] = x;
    while (sp) {
        Var *u = nstack[sp - 1];
        if (!u->val || KIND(u->val) != K_LIN || lin_fresh(LINEXP(u->val))) { sp--; continue; }
        LinE *e = LINEXP(u->val);
        int pushed = 0;
        for (u32 i = 0; i < e->h.n; i++) {
            V w = chase(e->t[2 * i]);
            if (KIND(w) == K_VAR && ((Var *)H(w))->val && !lin_fresh(LINEXP(((Var *)H(w))->val))) {
                if (sp == (int)(sizeof nstack / sizeof nstack[0])) die("MEMORY", "the equations are nested too deeply");
                nstack[sp++] = (Var *)H(w); pushed = 1;
            }
        }
        if (pushed) continue;
        Acc *a = &acc_norm;
        acc_reset(a); a->k = e->k;
        for (u32 i = 0; i < e->h.n; i++) {
            V w = chase(e->t[2 * i]), c = e->t[2 * i + 1];
            if (KIND(w) == K_VAR && !((Var *)H(w))->val) acc_term(a, w, c);
            else if (KIND(w) == K_VAR) {
                LinE *m = LINEXP(((Var *)H(w))->val);
                a->k = qadd(a->k, qmul(c, m->k), 0);
                for (u32 j = 0; j < m->h.n; j++) acc_term(a, m->t[2 * j], qmul(c, m->t[2 * j + 1]));
            } else if (is_num(w)) a->k = qadd(a->k, qmul(c, w), 0);
            else type_err("arithmetic is on numbers", w);
        }
        set_var(u, acc_make(a));
        sp--;
    }
}

/* A value, as far as it's known: never a bound variable, and an expression
 * only if it still has unknowns. */
static V walk(V v) {
    while (KIND(v) == K_VAR) {
        Var *x = (Var *)H(v);
        if (!x->val) return v;
        if (KIND(x->val) == K_LIN) {
            if (!lin_fresh(LINEXP(x->val))) norm_var(x);
            return x->val;
        }
        v = x->val;
    }
    return v;
}
/* The same, for an expression that isn't a variable's. */
static V norm_lin(V e) {
    if (lin_fresh(LINEXP(e))) return e;
    Var *t = halloc(sizeof *t); t->h.k = K_VAR; t->val = e;
    norm_var(t);
    return t->val;
}

/* ------------------------------------------------------------ printing */

typedef struct { char *b; int n, cap; } Buf;
static void bput(Buf *b, const char *s, int n) {
    if (b->n + n > b->cap) {
        int nc = b->cap ? b->cap * 2 : 64;
        while (nc < b->n + n) nc *= 2;
        char *nb = talloc((unsigned long)nc);
        if (b->n) mcopy(nb, b->b, (unsigned long)b->n);
        b->b = nb; b->cap = nc;
    }
    mcopy(b->b + b->n, s, (unsigned long)n); b->n += n;
}
static void bshow(Buf *b, V v) {
    v = walk(v);
    char t[48]; i64 n, d;
    switch (KIND(v)) {
    case 0: case K_RAT:
        getq(v, &n, &d);
        bput(b, t, fmt_i64(n, t));
        if (d != 1) { bput(b, "/", 1); bput(b, t, fmt_i64(d, t)); }
        return;
    case K_STR: bput(b, STR(v)->s, (int)STR(v)->h.n); return;
    case K_LIST:
        bput(b, "{", 1);
        for (u32 i = 0; i < LIST(v)->h.n; i++) { if (i) bput(b, " ", 1); bshow(b, LIST(v)->a[i]); }
        bput(b, "}", 1);
        return;
    default: bput(b, "_", 1); return;
    }
}
static V show(V v) { Buf b = {0}; bshow(&b, v); return mkstr(b.b, b.n); }

/* ------------------------------------------------------------ names */

typedef struct Rel Rel;
typedef struct Name { const char *s; int len; V global; int has; Rel *rel; int tabled; struct Name *next; } Name;
static Name *names[1024];

static Name *intern(const char *s, int n) {
    u32 h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
    Name **b = &names[h & 1023];
    for (Name *x = *b; x; x = x->next) {
        if (x->len != n) continue;
        int i = 0; while (i < n && x->s[i] == s[i]) i++;
        if (i == n) return x;
    }
    Name *x = palloc(sizeof *x);
    char *c = palloc((unsigned long)n + 1); mcopy(c, s, (unsigned long)n);
    x->s = c; x->len = n; x->next = *b; *b = x;
    return x;
}

/* ------------------------------------------------------------ lexer */

enum { T_EOF, T_EOL, T_NUM, T_STR, T_NAME, T_CMD, T_FN, T_WORD, T_SYM };
/* Symbols, with the ASCII spellings of the calculator's characters. */
enum { Y_LP = 1, Y_RP, Y_LB, Y_RB, Y_COMMA, Y_PLUS, Y_MINUS, Y_NEG, Y_MUL, Y_DIV, Y_POW,
       Y_EQ, Y_NE, Y_LT, Y_GT, Y_LE, Y_GE, Y_STORE, Y_AND, Y_OR, Y_XOR };
enum { C_DISP = 1, C_IF, C_THEN, C_ELSE, C_END, C_FOR, C_WHILE, C_REPEAT, C_REL, C_RUN, C_CONDE,
       C_ORB, C_FAIL, C_STOP, C_CLRHOME, C_ANS, C_PAUSE, C_TABLE, C_PRGM };
enum { F_SUB = 1, F_LENGTH, F_INSTRING, F_EXPR, F_TOSTRING, F_INT, F_ABS, F_DIM, F_NOT };

typedef struct { int t, line, id; V v; Name *name; } Tok;

static const char *lp, *lend;
static int lline;
static Tok tok, peek;
static int has_peek;

static _Noreturn void synerr(const char *msg) { cur_line = tok.line; file_name = parse_file; die("SYNTAX", msg); }

static int is_up(int c) { return c >= 'A' && c <= 'Z'; }
static int is_lo(int c) { return c >= 'a' && c <= 'z'; }
static int is_dig(int c) { return c >= '0' && c <= '9'; }
static int match(const char *s) {
    int n = slen(s);
    if (lend - lp < n) return 0;
    for (int i = 0; i < n; i++) if (lp[i] != s[i]) return 0;
    lp += n; return 1;
}

static void lex1(Tok *t) {
    for (;;) {
        while (lp < lend && (*lp == ' ' || *lp == '\t' || *lp == '\r')) lp++;
        /* `//` to the end of the line is a comment (not on a TI-83, sorry) */
        if (lp + 1 < lend && lp[0] == '/' && lp[1] == '/') { while (lp < lend && *lp != '\n') lp++; continue; }
        break;
    }
    t->line = lline; t->name = 0; t->id = 0;
    if (lp >= lend) { t->t = T_EOF; return; }
    char c = *lp;
    if (c == '\n' || c == ':') { if (c == '\n') lline++; lp++; t->t = T_EOL; return; }
    if (is_dig(c) || (c == '.' && lp + 1 < lend && is_dig(lp[1]))) {
        i64 n = 0, d = 1;
        while (lp < lend && is_dig(*lp)) {
            if (mul_ovf(n, 10, &n) || __builtin_add_overflow(n, (i64)(*lp - '0'), &n)) die("OVERFLOW", "number too large");
            lp++;
        }
        if (lp < lend && *lp == '.') {
            lp++;
            while (lp < lend && is_dig(*lp)) {
                if (mul_ovf(n, 10, &n) || __builtin_add_overflow(n, (i64)(*lp - '0'), &n) || mul_ovf(d, 10, &d)) die("OVERFLOW", "number too long");
                lp++;
            }
        }
        t->t = T_NUM; t->v = mkq(n, d); return;
    }
    if (c == '"') {
        /* As on the calculator, a string can be left unclosed at the end of a line. */
        lp++;
        const char *s = lp;
        while (lp < lend && *lp != '"' && *lp != '\n') lp++;
        t->t = T_STR; t->v = mkstr(s, (int)(lp - s));
        if (lp < lend && *lp == '"') lp++;
        return;
    }
    if (is_up(c) || is_lo(c)) {
        const char *s = lp;
        while (lp < lend && (is_up(*lp) || is_lo(*lp) || is_dig(*lp))) lp++;
        int n = (int)(lp - s), upper = 1;
        /* prgmLOC: another program */
        if (n > 4 && s[0] == 'p' && s[1] == 'r' && s[2] == 'g' && s[3] == 'm') {
            for (int i = 4; i < n; i++) if (is_lo(s[i])) synerr("a program name is capital letters: prgmLOC");
            if (n - 4 > 8) synerr("a program name is at most 8 letters, as on a TI-83");
            t->t = T_CMD; t->id = C_PRGM; t->name = intern(s + 4, n - 4); return;
        }
        for (int i = 0; i < n; i++) if (is_lo(s[i])) upper = 0;
        if (upper) {
            if (n > 8) synerr("a name is at most 8 capital letters and digits, as on a TI-83");
            t->t = T_NAME; t->name = intern(s, n); return;
        }
        static const struct { const char *w; int t, id; } words[] = {
            { "Disp", T_CMD, C_DISP }, { "If", T_CMD, C_IF }, { "Then", T_CMD, C_THEN },
            { "Else", T_CMD, C_ELSE }, { "End", T_CMD, C_END }, { "For", T_CMD, C_FOR },
            { "While", T_CMD, C_WHILE }, { "Repeat", T_CMD, C_REPEAT }, { "Rel", T_CMD, C_REL },
            { "Run", T_CMD, C_RUN }, { "Conde", T_CMD, C_CONDE }, { "Or", T_CMD, C_ORB },
            { "Fail", T_CMD, C_FAIL }, { "Stop", T_CMD, C_STOP }, { "ClrHome", T_CMD, C_CLRHOME },
            { "Ans", T_CMD, C_ANS }, { "Pause", T_CMD, C_PAUSE }, { "Table", T_CMD, C_TABLE },
            { "sub", T_FN, F_SUB }, { "length", T_FN, F_LENGTH }, { "inString", T_FN, F_INSTRING },
            { "expr", T_FN, F_EXPR }, { "toString", T_FN, F_TOSTRING }, { "int", T_FN, F_INT },
            { "abs", T_FN, F_ABS }, { "dim", T_FN, F_DIM }, { "not", T_FN, F_NOT },
            { "and", T_SYM, Y_AND }, { "or", T_SYM, Y_OR }, { "xor", T_SYM, Y_XOR },
        };
        for (unsigned i = 0; i < sizeof words / sizeof words[0]; i++) {
            const char *w = words[i].w; int wn = slen(w);
            if (wn != n) continue;
            int j = 0; while (j < n && w[j] == s[j]) j++;
            if (j < n) continue;
            t->t = words[i].t; t->id = words[i].id;
            if (t->t == T_FN) {
                if (lp >= lend || *lp != '(') { cur_line = lline; die("SYNTAX", "a function is written with its parenthesis: sub("); }
                lp++;
            }
            if (t->t == T_CMD && t->id == C_FOR) {
                if (lp >= lend || *lp != '(') { cur_line = lline; die("SYNTAX", "For( needs its parenthesis"); }
                lp++;
            }
            return;
        }
        cur_line = lline; err_begin("SYNTAX"); es(" (unknown word "); ew(s, n); es(")"); err_end();
    }
    t->t = T_SYM;
    /* The calculator's characters, in UTF-8, and ASCII spellings. */
    if (match("\xe2\x86\x92") || match("->")) { t->id = Y_STORE; return; }
    if (match("\xe2\x89\xa0") || match("!=") || match("<>")) { t->id = Y_NE; return; }
    if (match("\xe2\x89\xa4") || match("<=")) { t->id = Y_LE; return; }
    if (match("\xe2\x89\xa5") || match(">=")) { t->id = Y_GE; return; }
    if (match("\xe2\x81\xbb")) { t->id = Y_NEG; return; }
    lp++;
    switch (c) {
    case '(': t->id = Y_LP; return;
    case ')': t->id = Y_RP; return;
    case '{': t->id = Y_LB; return;
    case '}': t->id = Y_RB; return;
    case ',': t->id = Y_COMMA; return;
    case '+': t->id = Y_PLUS; return;
    case '-': t->id = Y_MINUS; return;
    case '*': t->id = Y_MUL; return;
    case '/': t->id = Y_DIV; return;
    case '^': t->id = Y_POW; return;
    case '=': t->id = Y_EQ; return;
    case '<': t->id = Y_LT; return;
    case '>': t->id = Y_GT; return;
    }
    cur_line = lline; die("SYNTAX", "unexpected character");
}

static void lex(void) {
    if (has_peek) { tok = peek; has_peek = 0; return; }
    lex1(&tok);
}
static Tok *peek_tok(void) { if (!has_peek) { lex1(&peek); has_peek = 1; } return &peek; }

static int is_sym(int id) { return tok.t == T_SYM && tok.id == id; }
static int is_cmd(int id) { return tok.t == T_CMD && tok.id == id; }
static int accept_sym(int id) { if (is_sym(id)) { lex(); return 1; } return 0; }
static int at_eol(void) { return tok.t == T_EOL || tok.t == T_EOF; }
/* A closing ) or } may be left off at the end of a line, as on the calculator. */
static void close_sym(int id) { if (!accept_sym(id) && !at_eol()) synerr(id == Y_RP ? "expected )" : "expected }"); }
static void end_stmt(void) {
    if (tok.t == T_EOL) { lex(); return; }
    if (tok.t != T_EOF) synerr("expected the end of the line");
}

/* ------------------------------------------------------------ syntax tree */

enum {
    N_CONST, N_VAR, N_LOCAL, N_ANS, N_LIST, N_BIN, N_NEG, N_FN, N_CALL,
    S_EXPR, S_STORE, S_DISP, S_IF, S_FOR, S_WHILE, S_REPEAT, S_RUN, S_STOP, S_NOP, S_BLOCK,
    G_REL, G_CALL, G_CONDE, G_FAIL, G_FOR
};

typedef struct Node Node;
typedef struct { Node **xs; int n; } Block;
struct Node {
    const char *file;
    int k, line, op, n, idx;
    V v;
    Name *name;
    Node *a, *b, *c, *d, **xs;
    Block body, alt;
    Block *branches;
    Name **outs; int nouts;
    struct Scope *scope;
};

/* The variables of a Rel or Run body. */
typedef struct Scope { Name *names[256]; int n, nparams; } Scope;

struct Rel { Name *name; int nparams; Scope *scope; Block body; int line; };

static Scope *scope;   /* non-null while parsing goals */

static Node *mk(int k) { Node *x = palloc(sizeof *x); x->k = k; x->line = tok.line; x->file = parse_file; return x; }

static int local_index(Name *nm) {
    for (int i = 0; i < scope->n; i++) if (scope->names[i] == nm) return i;
    if (scope->n == 256) synerr("too many variables in one Rel or Run");
    scope->names[scope->n] = nm;
    return scope->n++;
}

typedef struct { Node **a; int n, cap; } Vec;
static void vpush(Vec *v, Node *x) {
    if (v->n == v->cap) {
        int nc = v->cap ? v->cap * 2 : 4;
        Node **na = palloc(sizeof(Node *) * (unsigned long)nc);
        if (v->n) mcopy(na, v->a, sizeof(Node *) * (unsigned long)v->n);
        v->a = na; v->cap = nc;
    }
    v->a[v->n++] = x;
}

static Node *parse_expr(void);

static Node *parse_args(Node *e) {   /* after the opening parenthesis */
    Vec xs = {0};
    if (!is_sym(Y_RP) && !at_eol()) {
        vpush(&xs, parse_expr());
        while (accept_sym(Y_COMMA)) vpush(&xs, parse_expr());
    }
    close_sym(Y_RP);
    e->xs = xs.a; e->n = xs.n;
    return e;
}

static Node *parse_atom(void) {
    Node *e;
    switch (tok.t) {
    case T_NUM: case T_STR: e = mk(N_CONST); e->v = tok.v; lex(); return e;
    case T_NAME: {
        Name *nm = tok.name;
        Tok *p = peek_tok();
        if (p->t == T_SYM && p->id == Y_LP) {   /* NAME( : a relation call (or list index outside goals) */
            e = mk(N_CALL); e->name = nm; lex(); lex();
            return parse_args(e);
        }
        if (scope) { e = mk(N_LOCAL); e->name = nm; e->idx = local_index(nm); }
        else { e = mk(N_VAR); e->name = nm; }
        lex();
        return e;
    }
    case T_FN: e = mk(N_FN); e->op = tok.id; lex(); return parse_args(e);
    case T_CMD:
        if (tok.id == C_ANS) { e = mk(N_ANS); lex(); return e; }
        break;
    case T_SYM:
        if (accept_sym(Y_LP)) { e = parse_expr(); close_sym(Y_RP); return e; }
        if (accept_sym(Y_LB)) {
            e = mk(N_LIST);
            Vec xs = {0};
            if (!is_sym(Y_RB) && !at_eol()) {
                vpush(&xs, parse_expr());
                while (accept_sym(Y_COMMA)) vpush(&xs, parse_expr());
            }
            close_sym(Y_RB);
            e->xs = xs.a; e->n = xs.n;
            return e;
        }
        break;
    }
    synerr("expected a value");
}

static Node *bin(int op, Node *a, Node *b, int line) {
    Node *e = mk(N_BIN); e->op = op; e->a = a; e->b = b; e->line = line; return e;
}

static Node *parse_pow(void) {
    Node *e = parse_atom();
    while (is_sym(Y_POW)) { int line = tok.line; lex(); e = bin(Y_POW, e, parse_atom(), line); }
    return e;
}
static Node *parse_unary(void) {
    if (is_sym(Y_MINUS) || is_sym(Y_NEG)) {
        int line = tok.line; lex();
        Node *e = mk(N_NEG); e->line = line; e->a = parse_unary(); return e;
    }
    return parse_pow();
}
static int starts_implicit(void) {   /* 2X, 2(A+B), 3sub(...) */
    return tok.t == T_NAME || tok.t == T_FN || is_sym(Y_LP) || (tok.t == T_CMD && tok.id == C_ANS);
}
static Node *parse_mul(void) {
    Node *e = parse_unary();
    for (;;) {
        int line = tok.line;
        if (is_sym(Y_MUL) || is_sym(Y_DIV)) { int op = tok.id; lex(); e = bin(op, e, parse_unary(), line); }
        else if (starts_implicit()) e = bin(Y_MUL, e, parse_unary(), line);
        else return e;
    }
}
static Node *parse_add(void) {
    Node *e = parse_mul();
    while (is_sym(Y_PLUS) || is_sym(Y_MINUS)) { int op = tok.id, line = tok.line; lex(); e = bin(op, e, parse_mul(), line); }
    return e;
}
static int is_relop(void) {
    return tok.t == T_SYM && (tok.id == Y_EQ || tok.id == Y_NE || tok.id == Y_LT || tok.id == Y_GT || tok.id == Y_LE || tok.id == Y_GE);
}
static Node *parse_rel(void) {
    Node *e = parse_add();
    while (is_relop()) { int op = tok.id, line = tok.line; lex(); e = bin(op, e, parse_add(), line); }
    return e;
}
static Node *parse_and(void) {
    Node *e = parse_rel();
    while (is_sym(Y_AND)) { int line = tok.line; lex(); e = bin(Y_AND, e, parse_rel(), line); }
    return e;
}
static Node *parse_expr(void) {
    Node *e = parse_and();
    while (is_sym(Y_OR) || is_sym(Y_XOR)) { int op = tok.id, line = tok.line; lex(); e = bin(op, e, parse_and(), line); }
    return e;
}

/* ------------------------------------------------------------ statements */

static Block parse_block(int goals, int *ended);

static Block block_of(Vec *v) { Block b; b.xs = v->a; b.n = v->n; return b; }

/* prgmLOC runs LOC.jan, from the same directory. It's read when the program
 * is parsed, so the relations it defines can be used anywhere. */
static Name *loaded[64];
static int nloaded;
static void load_prgm(Node *s) {
    Name *nm = s->name;
    for (int i = 0; i < nloaded; i++) if (loaded[i] == nm) { cur_line = s->line; die("SYNTAX", "a program runs itself, directly or not"); }
    int dir = slen(parse_file);
    while (dir > 0 && parse_file[dir - 1] != '/') dir--;
    char *path = palloc((unsigned long)(dir + nm->len + 5));
    mcopy(path, parse_file, (unsigned long)dir);
    mcopy(path + dir, nm->s, (unsigned long)nm->len);
    mcopy(path + dir + nm->len, ".jan", 5);
    const char *src;
    int len = plat_read(path, slen(path), &src);
    if (len < 0) { cur_line = s->line; file_name = parse_file; err_begin("UNDEFINED"); es(" (no program "); es(path); es(")"); err_end(); }
    if (nloaded == 64) die("MEMORY", "programs nested too deeply");
    loaded[nloaded++] = nm;
    const char *slp = lp, *slend = lend, *sfile = parse_file;
    int sline = lline, shas = has_peek;
    Tok stok = tok, speek = peek;
    lp = src; lend = src + len; lline = 1; has_peek = 0; parse_file = path;
    lex();
    int ended;
    s->body = parse_block(0, &ended);
    if (ended) { cur_line = tok.line; die("SYNTAX", ended == C_END ? "an End without a block" : "Else without If-Then"); }
    nloaded--;
    lp = slp; lend = slend; lline = sline; has_peek = shas; tok = stok; peek = speek; parse_file = sfile;
}

static void expect_end(int ended, const char *what) {
    if (ended != C_END) { err_begin("SYNTAX"); es(" ("); es(what); es(" needs an End)"); err_end(); }
}

static Node *parse_goal(void) {
    Node *g;
    if (is_cmd(C_CONDE)) {
        g = mk(G_CONDE); lex(); end_stmt();
        int line = g->line, ended, cap = 4;
        g->branches = palloc(sizeof(Block) * (unsigned long)cap);
        do {
            if (g->n == cap) {
                Block *nb = palloc(sizeof(Block) * (unsigned long)cap * 2);
                mcopy(nb, g->branches, sizeof(Block) * (unsigned long)g->n);
                g->branches = nb; cap *= 2;
            }
            g->branches[g->n++] = parse_block(1, &ended);
        } while (ended == C_ORB);
        cur_line = line; expect_end(ended, "Conde");
        return g;
    }
    if (is_cmd(C_FAIL)) { g = mk(G_FAIL); lex(); end_stmt(); return g; }
    if (is_cmd(C_FOR)) {
        /* For(I,1,N): the goals hold for each I */
        g = mk(G_FOR); lex();
        int line = g->line, ended;
        if (tok.t != T_NAME) synerr("For( needs a variable: For(I,1,10)");
        g->idx = local_index(tok.name); lex();
        if (!accept_sym(Y_COMMA)) synerr("expected ,");
        g->a = parse_expr();
        if (!accept_sym(Y_COMMA)) synerr("expected ,");
        g->b = parse_expr();
        if (accept_sym(Y_COMMA)) g->c = parse_expr();
        close_sym(Y_RP);
        end_stmt();
        g->scope = scope;
        g->body = parse_block(1, &ended);
        cur_line = line; expect_end(ended, "For(");
        return g;
    }
    Node *e = parse_expr();
    /* A line that's only a string is a comment, in goals as anywhere. */
    if (e->k == N_CONST && KIND(e->v) == K_STR) { end_stmt(); return 0; }
    if (e->k == N_CALL) { e->k = G_CALL; g = e; }
    else if (e->k == N_BIN && (e->op == Y_EQ || e->op == Y_NE || e->op == Y_LT || e->op == Y_GT || e->op == Y_LE || e->op == Y_GE)) {
        g = e; g->k = G_REL;
    } else synerr("a goal is a relation, like LOC(N,X,Y), or a constraint, like X=Y+1");
    end_stmt();
    return g;
}

static void load_prgm(Node *s);

static Node *parse_stmt(void) {
    Node *s;
    int line = tok.line;
    if (tok.t == T_CMD) switch (tok.id) {
    case C_DISP: {
        s = mk(S_DISP); lex();
        Vec xs = {0};
        if (!at_eol()) { vpush(&xs, parse_expr()); while (accept_sym(Y_COMMA)) vpush(&xs, parse_expr()); }
        s->xs = xs.a; s->n = xs.n;
        end_stmt(); return s;
    }
    case C_IF: {
        s = mk(S_IF); lex();
        s->a = parse_expr();
        end_stmt();
        if (is_cmd(C_THEN)) {
            lex(); end_stmt();
            int ended;
            s->body = parse_block(0, &ended);
            if (ended == C_ELSE) s->alt = parse_block(0, &ended);
            cur_line = line; expect_end(ended, "If-Then");
        } else {
            Vec one = {0};
            vpush(&one, parse_stmt());
            s->body = block_of(&one);
        }
        return s;
    }
    case C_FOR: {
        s = mk(S_FOR); lex();
        if (tok.t != T_NAME) synerr("For( needs a variable: For(I,1,10)");
        s->name = tok.name; lex();
        if (!accept_sym(Y_COMMA)) synerr("expected ,");
        s->a = parse_expr();
        if (!accept_sym(Y_COMMA)) synerr("expected ,");
        s->b = parse_expr();
        if (accept_sym(Y_COMMA)) s->c = parse_expr();
        close_sym(Y_RP);
        end_stmt();
        int ended;
        s->body = parse_block(0, &ended);
        cur_line = line; expect_end(ended, "For(");
        return s;
    }
    case C_WHILE: case C_REPEAT: {
        s = mk(tok.id == C_WHILE ? S_WHILE : S_REPEAT); lex();
        s->a = parse_expr();
        end_stmt();
        int ended;
        s->body = parse_block(0, &ended);
        cur_line = line; expect_end(ended, s->k == S_WHILE ? "While" : "Repeat");
        return s;
    }
    case C_RUN: {
        /* Run n,X,Y: goals, End. X and Y get the answers. */
        s = mk(S_RUN); lex();
        s->a = parse_expr();
        Scope *sc = palloc(sizeof *sc);
        Name *outs[64]; int no = 0;
        while (accept_sym(Y_COMMA)) {
            if (tok.t != T_NAME) synerr("Run n,X,Y: the answers go in variables");
            if (no == 64) synerr("too many answer variables");
            outs[no++] = tok.name; lex();
        }
        end_stmt();
        s->outs = palloc(sizeof(Name *) * (unsigned long)(no + 1));
        mcopy(s->outs, outs, sizeof(Name *) * (unsigned long)no);
        s->nouts = no;
        Scope *saved = scope; scope = sc;
        for (int i = 0; i < no; i++) local_index(outs[i]);
        int ended;
        s->body = parse_block(1, &ended);
        scope = saved;
        s->scope = sc;
        cur_line = line; expect_end(ended, "Run");
        return s;
    }
    case C_REL: {
        lex();
        if (tok.t != T_NAME) synerr("Rel NAME(A,B): a relation needs a name");
        Name *nm = tok.name; lex();
        if (!accept_sym(Y_LP)) synerr("Rel NAME(A,B): expected (");
        Rel *r = palloc(sizeof *r);
        r->name = nm; r->scope = palloc(sizeof(Scope)); r->line = line;
        Scope *saved = scope; scope = r->scope;
        if (!is_sym(Y_RP)) {
            do {
                if (tok.t != T_NAME) synerr("a relation's parameters are names");
                for (int i = 0; i < scope->n; i++) if (scope->names[i] == tok.name) synerr("a parameter is named twice");
                local_index(tok.name); lex();
            } while (accept_sym(Y_COMMA));
        }
        close_sym(Y_RP);
        end_stmt();
        r->nparams = scope->n; scope->nparams = scope->n;
        int ended;
        r->body = parse_block(1, &ended);
        scope = saved;
        cur_line = line; expect_end(ended, "Rel");
        if (nm->rel) die("SYNTAX", "a relation is defined twice");
        nm->rel = r;
        return mk(S_NOP);
    }
    case C_TABLE:
        /* Table LOC: remember LOC's first answer for each set of known arguments. */
        lex();
        do {
            if (tok.t != T_NAME) synerr("Table names relations: Table LOC");
            tok.name->tabled = 1; lex();
        } while (accept_sym(Y_COMMA));
        end_stmt();
        return mk(S_NOP);
    case C_PRGM: s = mk(S_BLOCK); s->name = tok.name; lex(); end_stmt(); load_prgm(s); return s;
    case C_STOP: s = mk(S_STOP); lex(); end_stmt(); return s;
    case C_CLRHOME: case C_PAUSE: s = mk(S_NOP); lex(); end_stmt(); return s;
    }
    if (tok.t == T_CMD && tok.id != C_ANS) synerr("this command doesn't belong here");
    Node *e = parse_expr();
    if (accept_sym(Y_STORE)) {
        if (tok.t != T_NAME) synerr("→ stores into a variable");
        s = mk(S_STORE); s->a = e; s->name = tok.name; lex();
    } else { s = mk(S_EXPR); s->a = e; }
    s->line = line;
    end_stmt();
    return s;
}

/* Statements up to End, Else or Or. */
static Block parse_block(int goals, int *ended) {
    Vec xs = {0};
    for (;;) {
        while (tok.t == T_EOL) lex();
        if (tok.t == T_EOF) { *ended = 0; break; }
        if (tok.t == T_CMD && (tok.id == C_END || tok.id == C_ELSE || tok.id == C_ORB)) {
            *ended = tok.id;
            if (goals && tok.id == C_ELSE) synerr("in a Rel or Run, alternatives are written Conde ... Or ... End");
            if (!goals && tok.id == C_ORB) synerr("Or separates the alternatives of a Conde");
            lex(); end_stmt();
            break;
        }
        if (goals && is_cmd(C_REL)) synerr("a Rel can't be inside another block");
        Node *x = goals ? parse_goal() : parse_stmt();
        if (x) vpush(&xs, x);
    }
    return block_of(&xs);
}

/* ------------------------------------------------------------ terms */

/* Operators in terms: the Y_ arithmetic symbols, and functions (100 + F_). */
#define OP_FN(f) (100 + (f))

static V mkop(int op, int n, V *a) {
    Op *o = halloc(sizeof(Op) + sizeof(V) * (unsigned long)n);
    o->h.k = K_OP; o->h.n = (u32)n; o->op = (u32)op;
    mcopy(o->a, a, sizeof(V) * (unsigned long)n);
    return VP(o);
}
#define OP(v) ((Op *)H(v))

static int ground(V v) {
    v = walk(v);
    switch (KIND(v)) {
    case K_VAR: case K_OP: case K_LIN: return 0;
    case K_LIST:
        for (u32 i = 0; i < LIST(v)->h.n; i++) if (!ground(LIST(v)->a[i])) return 0;
        return 1;
    }
    return 1;
}

static int has_op(V v) {
    v = walk(v);
    if (KIND(v) == K_OP || KIND(v) == K_LIN) return 1;
    if (KIND(v) == K_LIST) for (u32 i = 0; i < LIST(v)->h.n; i++) if (has_op(LIST(v)->a[i])) return 1;
    return 0;
}

static const char *kind_name(V v) {
    switch (KIND(walk(v))) {
    case 0: case K_RAT: return "a number";
    case K_STR: return "a string";
    case K_LIST: return "a list";
    }
    return "unknown";
}
static _Noreturn void type_err(const char *what, V v) {
    err_begin("DATA TYPE"); es(" ("); es(what); es(", not "); es(kind_name(v)); es(")"); err_end();
}
static V need_num(V v, const char *what) { v = walk(v); if (!is_num(v)) type_err(what, v); return v; }
static Str *need_str(V v, const char *what) { v = walk(v); if (KIND(v) != K_STR) type_err(what, v); return STR(v); }
static i64 need_int(V v, const char *what) {
    v = need_num(v, what);
    if (!IS_INT(v)) { err_begin("DOMAIN"); es(" ("); es(what); es(" must be a whole number)"); err_end(); }
    return INTV(v);
}

/* A string that is a number ("17", "+17", "-161", "1.5") as a number, or 0. */
static V parse_num(Str *s) {
    int i = 0, n = (int)s->h.n, neg = 0;
    while (i < n && (s->s[i] == ' ')) i++;
    while (n > i && (s->s[n - 1] == ' ' || s->s[n - 1] == '\r')) n--;
    if (i < n && (s->s[i] == '-' || s->s[i] == '+')) { neg = s->s[i] == '-'; i++; }
    else if (i + 2 < n && (unsigned char)s->s[i] == 0xe2 && (unsigned char)s->s[i+1] == 0x81 && (unsigned char)s->s[i+2] == 0xbb) { neg = 1; i += 3; }
    if (i == n) return 0;
    i64 v = 0, d = 1; int dot = 0, digits = 0;
    for (; i < n; i++) {
        if (s->s[i] == '.' && !dot) { dot = 1; continue; }
        if (!is_dig(s->s[i])) return 0;
        digits++;
        if (mul_ovf(v, 10, &v) || __builtin_add_overflow(v, (i64)(s->s[i] - '0'), &v)) die("OVERFLOW", "number too large");
        if (dot && mul_ovf(d, 10, &d)) die("OVERFLOW", "number too long");
    }
    if (!digits) return 0;
    return mkq(neg ? -v : v, d);
}

static int equal(V a, V b);
static V get_var(Name *nm);

/* expr("NAME"): outside, the variable NAME, as on the calculator. In a Run,
 * a logic variable made for that name the first time it's asked for, and
 * shared by everything in the Run. These are kept apart from the names
 * written in the program. */
typedef struct Dyn { Str *name; V var; struct Dyn *next; } Dyn;
static Dyn *dyn;
static int is_name(Str *s) {
    if (!s->h.n || !is_up(s->s[0])) return 0;
    for (u32 i = 1; i < s->h.n; i++) if (!is_up(s->s[i]) && !is_dig(s->s[i])) return 0;
    return 1;
}
static V dyn_var(Str *s) {
    for (Dyn *d = dyn; d; d = d->next) {
        if (d->name->h.n != s->h.n) continue;
        u32 i = 0; while (i < s->h.n && d->name->s[i] == s->s[i]) i++;
        if (i == s->h.n) return d->var;
    }
    Dyn *d = halloc(sizeof *d);
    d->name = s; d->var = fresh(); d->next = dyn; dyn = d;
    return d->var;
}

/* Apply an operator to values that are all known. */
static V apply(int op, int n, V *a) {
    for (int i = 0; i < n; i++) a[i] = walk(a[i]);
    switch (op) {
    case Y_PLUS:
        if (KIND(a[0]) == K_STR || KIND(a[1]) == K_STR) {
            Str *x = need_str(a[0], "+ joins two strings"), *y = need_str(a[1], "+ joins two strings");
            char *b = talloc(x->h.n + y->h.n + 1);
            mcopy(b, x->s, x->h.n); mcopy(b + x->h.n, y->s, y->h.n);
            return mkstr(b, (int)(x->h.n + y->h.n));
        }
        return qadd(need_num(a[0], "+ adds numbers"), need_num(a[1], "+ adds numbers"), 0);
    case Y_MINUS: return qadd(need_num(a[0], "- subtracts numbers"), need_num(a[1], "- subtracts numbers"), 1);
    case Y_MUL: return qmul(need_num(a[0], "* multiplies numbers"), need_num(a[1], "* multiplies numbers"));
    case Y_DIV: return qdiv(need_num(a[0], "/ divides numbers"), need_num(a[1], "/ divides numbers"));
    case Y_NEG: return qadd(MKI(0), need_num(a[0], "- negates a number"), 1);
    case Y_POW: {
        V b = need_num(a[0], "^ raises a number"); i64 e = need_int(a[1], "an exponent");
        V r = MKI(1);
        if (e < 0) { b = qdiv(MKI(1), b); e = -e; }
        while (e--) r = qmul(r, b);
        return r;
    }
    case Y_EQ: return MKI(equal(a[0], a[1]));
    case Y_NE: return MKI(!equal(a[0], a[1]));
    case Y_LT: return MKI(qcmp(need_num(a[0], "< compares numbers"), need_num(a[1], "< compares numbers")) < 0);
    case Y_GT: return MKI(qcmp(need_num(a[0], "> compares numbers"), need_num(a[1], "> compares numbers")) > 0);
    case Y_LE: return MKI(qcmp(need_num(a[0], "≤ compares numbers"), need_num(a[1], "≤ compares numbers")) <= 0);
    case Y_GE: return MKI(qcmp(need_num(a[0], "≥ compares numbers"), need_num(a[1], "≥ compares numbers")) >= 0);
    case Y_AND: return MKI(!qzero(need_num(a[0], "and"))  && !qzero(need_num(a[1], "and")));
    case Y_OR: return MKI(!qzero(need_num(a[0], "or")) || !qzero(need_num(a[1], "or")));
    case Y_XOR: return MKI(!qzero(need_num(a[0], "xor")) != !qzero(need_num(a[1], "xor")));
    case OP_FN(F_NOT): return MKI(qzero(need_num(a[0], "not(")));
    case OP_FN(F_ABS): { V x = need_num(a[0], "abs("); return qcmp(x, MKI(0)) < 0 ? qadd(MKI(0), x, 1) : x; }
    case OP_FN(F_INT): {
        i64 nn, d; getq(need_num(a[0], "int("), &nn, &d);
        i64 q = nn / d; if (nn % d && nn < 0) q--;
        return mkq(q, 1);
    }
    case OP_FN(F_LENGTH): return MKI(need_str(a[0], "length(")->h.n);
    case OP_FN(F_DIM):
        if (KIND(a[0]) != K_LIST) type_err("dim( measures a list", a[0]);
        return MKI(LIST(a[0])->h.n);
    case OP_FN(F_SUB): {
        Str *s = need_str(a[0], "sub(");
        i64 i = need_int(a[1], "sub('s start"), k = need_int(a[2], "sub('s length");
        if (i < 1 || k < 0 || i - 1 + k > s->h.n) die("INVALID DIM", "sub( goes past the end of the string");
        return mkstr(s->s + i - 1, (int)k);
    }
    case OP_FN(F_INSTRING): {
        Str *s = need_str(a[0], "inString("), t = *need_str(a[1], "inString(");
        i64 from = n > 2 ? need_int(a[2], "inString('s start") : 1;
        for (i64 i = from < 1 ? 0 : from - 1; i + t.h.n <= s->h.n; i++) {
            u32 j = 0; while (j < t.h.n && s->s[i + j] == t.s[j]) j++;
            if (j == t.h.n) return MKI(i + 1);
        }
        return MKI(0);
    }
    case OP_FN(F_EXPR): {
        V r = parse_num(need_str(a[0], "expr("));
        if (!r && is_name(STR(a[0]))) return searching ? dyn_var(STR(a[0])) : get_var(intern(STR(a[0])->s, (int)STR(a[0])->h.n));
        if (!r) { err_begin("SYNTAX"); es(" (expr( of \""); ew(STR(a[0])->s, (int)STR(a[0])->h.n); es("\")"); err_end(); }
        return r;
    }
    case OP_FN(F_TOSTRING): return show(a[0]);
    }
    die("SYNTAX", "bad operator");
}

static int fn_arity(int f, int n) {
    switch (f) {
    case F_SUB: return n == 3;
    case F_INSTRING: return n == 2 || n == 3;
    }
    return n == 1;
}

/* Evaluate what can be evaluated: an operator whose arguments are known is
 * applied, and one that's waiting on a variable stays an Op. */
static V simp(V v) {
    v = walk(v);
    if (KIND(v) == K_LIST) {
        if (!has_op(v)) return v;
        V l = mklist((int)LIST(v)->h.n);
        for (u32 i = 0; i < LIST(v)->h.n; i++) {
            V x = LIST(v)->a[i];
            LIST(l)->a[i] = KIND(walk(x)) == K_LIN ? x : simp(x);
        }
        return l;
    }
    if (KIND(v) == K_LIN) return norm_lin(v);
    if (KIND(v) != K_OP) return v;
    Op *o = OP(v);
    V a[3]; int all = 1;
    for (u32 i = 0; i < o->h.n; i++) { a[i] = simp(o->a[i]); if (!ground(a[i])) all = 0; }
    if (all) return apply((int)o->op, (int)o->h.n, a);
    return mkop((int)o->op, (int)o->h.n, a);
}

/* ------------------------------------------------------------ the search */

/* A waiting constraint. `done` is set when it's woken: posting it again
 * either decides it or makes a new one. */
typedef struct Cons { int op, line; const char *file; V l, r, done; struct Cons *next; } Cons;
typedef struct Watch { struct Cons *c; struct Watch *next; } Watch;

/* The continuation: the goals still to do. A frame is the rest of a block,
 * a constraint to (re)try, or a string pattern to branch on. */
typedef struct Frame {
    Block *blk; int idx;
    V *env;
    Cons *cons;
    struct Glob *glob;
    struct Tab *tab;     /* or: a tabled call has found its answer */
    struct Frame *next;
} Frame;

/* The answers of tabled relations, by relation and the call's arguments
 * (with _ for unknowns). They live in perm, so backtracking keeps them. */
typedef struct Tab { Name *rel; V key; V *args; int n; V *answer; struct Tab *next; } Tab;
static Tab *tabs[4096];

enum { CP_CONDE, CP_LINE, CP_GLOB };
typedef struct {
    int kind, alt, nalt, line;
    Frame *k;
    V *env;
    Node *g;
    V target;
    struct Glob *glob;
    u32 trail; unsigned long heap;
    Cons *store;
    Dyn *dyn;
} Choice;

#define NCP (1 << 18)
static Choice CP[NCP];
static int ncp;
static Frame *K;
static Cons *store;

static V *lines; static int nlines;
static Name *LINE;


static Frame *frame(Block *b, int idx, V *env, Frame *next) {
    Frame *f = halloc(sizeof *f);
    f->blk = b; f->idx = idx; f->env = env; f->next = next;
    return f;
}

static Choice *push_choice(int kind) {
    if (ncp == NCP) die("MEMORY", "too many choices pending");
    Choice *c = &CP[ncp++];
    c->kind = kind; c->alt = 1; c->k = K; c->store = store; c->dyn = dyn; c->trail = ntrail; c->heap = heap_used;
    c->line = cur_line;
    return c;
}

static int post(int op, V l, V r);

static int unify(V a, V b) {
    a = walk(a); b = walk(b);
    if (a == b) return 1;
    if (KIND(a) == K_OP || KIND(b) == K_OP || KIND(a) == K_LIN || KIND(b) == K_LIN) return post(Y_EQ, a, b);
    if (KIND(a) == K_VAR) { bind(a, b); return 1; }
    if (KIND(b) == K_VAR) { bind(b, a); return 1; }
    if (KIND(a) == K_LIST && KIND(b) == K_LIST) {
        if (LIST(a)->h.n != LIST(b)->h.n) return 0;
        for (u32 i = 0; i < LIST(a)->h.n; i++) if (!unify(LIST(a)->a[i], LIST(b)->a[i])) return 0;
        return 1;
    }
    return equal(a, b);
}

static int equal(V a, V b) {   /* known values */
    a = walk(a); b = walk(b);
    if (a == b) return 1;
    if (is_num(a) && is_num(b)) return qcmp(a, b) == 0;
    if (KIND(a) == K_STR && KIND(b) == K_STR) {
        if (STR(a)->h.n != STR(b)->h.n) return 0;
        for (u32 i = 0; i < STR(a)->h.n; i++) if (STR(a)->s[i] != STR(b)->s[i]) return 0;
        return 1;
    }
    if (KIND(a) == K_LIST && KIND(b) == K_LIST) {
        if (LIST(a)->h.n != LIST(b)->h.n) return 0;
        for (u32 i = 0; i < LIST(a)->h.n; i++) if (!equal(LIST(a)->a[i], LIST(b)->a[i])) return 0;
        return 1;
    }
    return 0;
}

/* The constraint waits on each of the unknowns in it. */
static void watch(V t, Cons *c) {
    t = walk(t);
    switch (KIND(t)) {
    case K_VAR: {
        Var *x = (Var *)H(t);
        Watch *w = halloc(sizeof *w);
        w->c = c; w->next = (Watch *)(uintptr_t)x->watch;
        set_slot(&x->watch, VP(w));
        return;
    }
    case K_LIN:
        for (u32 i = 0; i < LINEXP(t)->h.n; i++) watch(LINEXP(t)->t[2 * i], c);
        return;
    case K_OP:
        for (u32 i = 0; i < OP(t)->h.n; i++) watch(OP(t)->a[i], c);
        return;
    case K_LIST:
        for (u32 i = 0; i < LIST(t)->h.n; i++) watch(LIST(t)->a[i], c);
        return;
    }
}
static int suspend(int op, V l, V r) {
    Cons *c = halloc(sizeof *c);
    c->op = op; c->l = l; c->r = r; c->line = cur_line; c->file = file_name; c->next = store;
    store = c;
    watch(l, c); watch(r, c);
    return 1;
}
static void wake_var(Var *x) {
    for (Watch *w = (Watch *)(uintptr_t)x->watch; w; w = w->next) {
        if (w->c->done) continue;
        set_slot(&w->c->done, MKI(1));
        Frame *f = halloc(sizeof *f);
        f->cons = w->c; f->next = K;
        K = f;
    }
}

/* --- linear arithmetic: sum of coef * var, plus a constant */

/* Add scale * t to the sum, or answer 0 if t isn't linear. */
static int lin(V t, V scale, Acc *L) {
    t = walk(t);
    if (KIND(t) == K_LIN) t = norm_lin(t);
    if (is_num(t)) { L->k = qadd(L->k, qmul(scale, t), 0); return 1; }
    if (KIND(t) == K_VAR) { acc_term(L, t, scale); return 1; }
    if (KIND(t) == K_LIN) {
        LinE *e = LINEXP(t);
        L->k = qadd(L->k, qmul(scale, e->k), 0);
        for (u32 i = 0; i < e->h.n; i++) acc_term(L, e->t[2 * i], qmul(scale, e->t[2 * i + 1]));
        return 1;
    }
    if (KIND(t) != K_OP) return 0;
    Op *o = OP(t);
    switch (o->op) {
    case Y_PLUS: return lin(o->a[0], scale, L) && lin(o->a[1], scale, L);
    case Y_MINUS: return lin(o->a[0], scale, L) && lin(o->a[1], qadd(MKI(0), scale, 1), L);
    case Y_NEG: return lin(o->a[0], qadd(MKI(0), scale, 1), L);
    case Y_MUL: {
        V x = walk(o->a[0]), y = walk(o->a[1]);
        if (is_num(x)) return lin(y, qmul(scale, x), L);
        if (is_num(y)) return lin(x, qmul(scale, y), L);
        return 0;
    }
    case Y_DIV: {
        V y = walk(o->a[1]);
        if (is_num(y)) { if (qzero(y)) die("DIVIDE BY 0", 0); return lin(o->a[0], qdiv(scale, y), L); }
        return 0;
    }
    }
    return 0;
}

/* --- string patterns: a + b + ... = "known" */

typedef struct Glob { int npieces, nsol; V *pieces; int *sol; V target; } Glob;   /* sol: start, length per piece */

static int is_stringy(V t) {   /* a + chain with a known string in it */
    t = walk(t);
    if (KIND(t) == K_STR) return 1;
    if (KIND(t) == K_OP && OP(t)->op == Y_PLUS) return is_stringy(OP(t)->a[0]) || is_stringy(OP(t)->a[1]);
    return 0;
}
static void flatten(V t, V *out, int *n) {
    t = walk(t);
    if (KIND(t) == K_OP && OP(t)->op == Y_PLUS) { flatten(OP(t)->a[0], out, n); flatten(OP(t)->a[1], out, n); return; }
    if (*n == 64) die("SYNTAX", "a string pattern has at most 64 pieces");
    out[(*n)++] = t;
}

/* Every way to split target among the pieces, the known pieces matching
 * exactly. Depth-first over the pieces, with an explicit stack. */
static Glob *glob_match(V *pieces, int np, Str *t) {
    Glob *g = halloc(sizeof *g);
    g->npieces = np; g->pieces = halloc(sizeof(V) * (unsigned long)np);
    mcopy(g->pieces, pieces, sizeof(V) * (unsigned long)np);
    int cap = 4;
    g->sol = halloc(sizeof(int) * 2 * (unsigned long)np * (unsigned long)cap);
    int pos[65], len[65];
    int i = 0; pos[0] = 0; len[0] = -1;
    while (i >= 0) {
        if (i == np) {
            if (pos[np] == (int)t->h.n) {
                if (g->nsol == cap) {
                    int *ns = halloc(sizeof(int) * 2 * (unsigned long)np * (unsigned long)cap * 2);
                    mcopy(ns, g->sol, sizeof(int) * 2 * (unsigned long)np * (unsigned long)cap);
                    g->sol = ns; cap *= 2;
                }
                for (int j = 0; j < np; j++) { g->sol[g->nsol * 2 * np + 2 * j] = pos[j]; g->sol[g->nsol * 2 * np + 2 * j + 1] = len[j]; }
                g->nsol++;
                if (g->nsol > 1000000) die("MEMORY", "a string pattern matches too many ways");
            }
            i--;
            continue;
        }
        V p = walk(pieces[i]);
        int rest = (int)t->h.n - pos[i];
        if (KIND(p) == K_STR) {
            if (len[i] >= 0) { i--; continue; }   /* a known piece matches one way */
            len[i] = (int)STR(p)->h.n;
            int ok = len[i] <= rest;
            for (int j = 0; ok && j < len[i]; j++) ok = t->s[pos[i] + j] == STR(p)->s[j];
            if (!ok) { i--; continue; }
        } else {
            if (++len[i] > rest) { i--; continue; }
        }
        pos[i + 1] = pos[i] + len[i];
        i++;
        if (i < np) len[i] = -1;
    }
    g->target = VP(t);
    return g;
}

/* Take the k-th way to split the string: each unknown piece equals its
 * part, as constraints for the search to post next. */
static void glob_apply(Glob *g, int k) {
    Str *t = STR(g->target);
    for (int j = g->npieces - 1; j >= 0; j--) {
        V p = walk(g->pieces[j]);
        if (KIND(p) == K_STR) continue;
        int at = g->sol[k * 2 * g->npieces + 2 * j], n = g->sol[k * 2 * g->npieces + 2 * j + 1];
        Cons *c = halloc(sizeof *c);
        c->op = Y_EQ; c->l = p; c->r = mkstr(t->s + at, n); c->line = cur_line; c->file = file_name;
        Frame *f = halloc(sizeof *f);
        f->cons = c; f->next = K;
        K = f;
    }
}

/* Post the constraint `l op r`: decide it, bind what it determines, branch
 * on string patterns, or wait. 0 means it fails. */
static int post(int op, V l, V r) {
    l = simp(l); r = simp(r);
    if (op != Y_EQ) {
        if (ground(l) && ground(r)) { V a[2] = { l, r }; return !qzero(apply(op, 2, a)); }
        return suspend(op, l, r);
    }
    if (!has_op(l) && !has_op(r)) return unify(l, r);
    if (KIND(l) == K_LIST || KIND(r) == K_LIST) {
        if (KIND(l) == K_VAR || KIND(r) == K_VAR) {
            V v = KIND(l) == K_VAR ? l : r, t = KIND(l) == K_VAR ? r : l;
            bind(v, t); return 1;
        }
        if (KIND(l) != K_LIST || KIND(r) != K_LIST) return suspend(op, l, r);
        return unify(l, r);
    }
    /* A string pattern against a known string. */
    if (is_stringy(l) || is_stringy(r)) {
        V pat = KIND(l) == K_STR ? r : l, target = KIND(l) == K_STR ? l : r;
        if (KIND(target) != K_STR) return suspend(op, l, r);
        V pieces[64]; int np = 0;
        flatten(pat, pieces, &np);
        Glob *g = glob_match(pieces, np, STR(target));
        if (g->nsol == 0) return 0;
        if (g->nsol == 1) { glob_apply(g, 0); return 1; }
        /* Several ways: branch on them as the search's next step, so that a
         * choice point is only ever made between goals. */
        Frame *f = halloc(sizeof *f);
        f->glob = g; f->next = K;
        K = f;
        return 1;
    }
    /* expr( and toString( run backwards. */
    for (int side = 0; side < 2; side++) {
        V f = side ? r : l, o = side ? l : r;
        if (KIND(f) != K_OP || !ground(o)) continue;
        if (OP(f)->op == OP_FN(F_EXPR) && is_num(walk(o))) return post(Y_EQ, OP(f)->a[0], show(o));
        if (OP(f)->op == OP_FN(F_TOSTRING) && KIND(walk(o)) == K_STR) {
            V n = parse_num(STR(walk(o)));
            return n && post(Y_EQ, OP(f)->a[0], n);
        }
    }
    /* Linear arithmetic: l - r = 0. With one unknown, solve for it. With
     * more, wait: other goals may well pin them down, and solving now would
     * build expressions whose coefficients grow quickly. If the search runs
     * out of goals with equations still waiting, `eliminate` takes one. */
    Acc *L = &acc_post;
    acc_reset(L);
    if (lin(l, MKI(1), L) && lin(r, MKI(-1), L)) {
        int pivot = -1, nz = 0;
        for (int i = 0; i < L->n; i++) if (!qzero(L->coef[i])) { pivot = i; nz++; }
        if (pivot < 0) return qzero(L->k);
        if (nz > 1) return suspend(op, l, r);
        bind(L->var[pivot], qdiv(qadd(MKI(0), L->k, 1), L->coef[pivot]));
        return 1;
    }
    return suspend(op, l, r);
}

/* When there's nothing left to do but waiting equations, solve the one with
 * the fewest unknowns for one of them, which is then an expression in the
 * others: Gaussian elimination, one step at a time. Its unknown is bound,
 * so the waiting equations all get another look. 0 if there's none. */
static int eliminate(void) {
    Cons *best = 0; int fewest = 0;
    for (Cons *c = store; c; c = c->next) {
        if (c->op != Y_EQ || c->done) continue;
        Acc *L = &acc_post;
        acc_reset(L);
        if (!lin(c->l, MKI(1), L) || !lin(c->r, MKI(-1), L)) continue;
        int nz = 0;
        for (int i = 0; i < L->n; i++) if (!qzero(L->coef[i])) nz++;
        if (nz > 1 && (!best || nz < fewest)) { best = c; fewest = nz; }
    }
    if (!best) return 0;
    Acc *L = &acc_post;
    acc_reset(L);
    lin(best->l, MKI(1), L); lin(best->r, MKI(-1), L);
    int pivot = -1;
    for (int i = 0; i < L->n; i++) if (!qzero(L->coef[i])) pivot = i;
    V x = L->var[pivot], m = qdiv(MKI(-1), L->coef[pivot]);
    L->coef[pivot] = MKI(0);
    for (int i = 0; i < L->n; i++) L->coef[i] = qmul(L->coef[i], m);
    L->k = qmul(L->k, m);
    cur_line = best->line; file_name = best->file;
    bind(x, acc_make(L));
    return 1;
}


static V term(Node *e, V *env);
static V reify(V v);

static V term_op(int op, int n, Node **xs, V *env) {
    V a[3];
    for (int i = 0; i < n; i++) a[i] = term(xs[i], env);
    return simp(mkop(op, n, a));
}

static V glob_ans;

static V term(Node *e, V *env) {
    cur_line = e->line; file_name = e->file;
    switch (e->k) {
    case N_CONST: return e->v;
    case N_LOCAL: return env[e->idx];
    case N_ANS: return glob_ans;
    case N_LIST: {
        V l = mklist(e->n);
        for (int i = 0; i < e->n; i++) LIST(l)->a[i] = term(e->xs[i], env);
        return l;
    }
    case N_BIN: {
        if (e->op == Y_EQ || e->op == Y_NE || e->op == Y_LT || e->op == Y_GT || e->op == Y_LE || e->op == Y_GE || e->op == Y_AND || e->op == Y_OR || e->op == Y_XOR)
            die("SYNTAX", "a comparison is a goal on its own line, not a value");
        Node *xs[2] = { e->a, e->b };
        return term_op(e->op, 2, xs, env);
    }
    case N_NEG: return term_op(Y_NEG, 1, &e->a, env);
    case N_FN:
        if (!fn_arity(e->op, e->n)) die("ARGUMENT", "wrong number of arguments");
        return term_op(OP_FN(e->op), e->n, e->xs, env);
    case N_CALL: {
        if (!e->name->rel && e->name->has) {   /* L(I): an element of a list from outside */
            V l = e->name->global;
            if (e->n != 1) die("ARGUMENT", "a list is indexed with one number: L(2)");
            V ix = simp(term(e->xs[0], env));
            cur_line = e->line;
            if (!ground(ix)) die("DOMAIN", "a list's index has to be known");
            i64 i = need_int(ix, "an index");
            if (KIND(l) != K_LIST) type_err("only a list is indexed", l);
            if (i < 1 || i > LIST(l)->h.n) die("INVALID DIM", "index out of range");
            return LIST(l)->a[i - 1];
        }
        err_begin("SYNTAX"); es(" ("); es(e->name->s); es("( is a relation, so it's a goal on its own line)"); err_end();
    }
    }
    die("SYNTAX", "bad term");
}

static int call(Node *g, V *env) {
    Name *nm = g->name;
    if (nm == LINE) {
        if (g->n != 1) die("ARGUMENT", "LINE(S) takes one argument");
        V t = term(g->xs[0], env);
        if (!nlines) return 0;
        if (nlines > 1) { Choice *c = push_choice(CP_LINE); c->target = t; c->nalt = nlines; }
        return unify(t, lines[0]);
    }
    Rel *r = nm->rel;
    if (!r) { err_begin("UNDEFINED"); es(" (no relation "); es(nm->s); es(")"); err_end(); }
    if (g->n != r->nparams) {
        err_begin("ARGUMENT"); es(" ("); es(nm->s); es(" takes "); ei(r->nparams); es(" arguments, not "); ei(g->n); es(")"); err_end();
    }
    V *ne = halloc(sizeof(V) * (unsigned long)(r->scope->n + 1));
    for (int i = 0; i < g->n; i++) {
        V t = term(g->xs[i], env);
        if (has_op(t)) { V v = fresh(); if (!post(Y_EQ, v, t)) return 0; t = v; }
        ne[i] = t;
    }
    for (int i = g->n; i < r->scope->n; i++) ne[i] = fresh();
    if (nm->tabled) {
        Buf b = {0};
        for (int i = 0; i < g->n; i++) { if (i) bput(&b, ",", 1); bshow(&b, ne[i]); }
        u32 h = 2166136261u;
        for (int i = 0; i < b.n; i++) h = (h ^ (unsigned char)b.b[i]) * 16777619u;
        h ^= (u32)(uintptr_t)nm;
        V key = mkstr(b.b, b.n);
        for (Tab *t = tabs[h & 4095]; t; t = t->next)
            if (t->rel == nm && equal(t->key, key)) {
                if (!t->answer) break;   /* still being worked out: search again */
                for (int i = 0; i < g->n; i++) if (!unify(ne[i], t->answer[i])) return 0;
                return 1;
            }
        int was = searching; searching = 0;
        Tab *t = palloc(sizeof *t);
        t->rel = nm; t->key = reify(key); t->n = g->n;
        t->next = tabs[h & 4095]; tabs[h & 4095] = t;
        searching = was;
        Frame *f = halloc(sizeof *f);
        f->tab = t; f->env = ne; f->next = K;
        K = f;
    }
    K = frame(&r->body, 0, ne, K);
    return 1;
}


/* Back up to the newest choice with an alternative left, and take it. */
static int backtrack(int base) {
    for (;;) {
        if (ncp == base) return 0;
        Choice *c = &CP[ncp - 1];
        undo(c->trail); heap_used = c->heap; store = c->store; dyn = c->dyn; K = c->k; cur_line = c->line;
        int i = c->alt++, kind = c->kind;
        Choice saved = *c;
        if (c->alt >= c->nalt) ncp--;
        switch (kind) {
        case CP_CONDE: K = frame(&saved.g->branches[i], 0, saved.env, K); return 1;
        case CP_LINE: if (unify(saved.target, lines[i])) return 1; break;
        case CP_GLOB: glob_apply(saved.glob, i); return 1;
        }
    }
}

/* Run until the goals are all met (1), or every choice has failed (0). */
static int solve(int base) {
    for (;;) {
        if (!K) {
            if (!eliminate()) return 1;
            continue;
        }
        Frame *f = K;
        if (f->tab) {
            K = f->next;
            if (!f->tab->answer) {
                searching = 0;
                V *a = palloc(sizeof(V) * (unsigned long)(f->tab->n + 1));
                for (int i = 0; i < f->tab->n; i++) a[i] = reify(f->env[i]);
                f->tab->answer = a;
                searching = 1;
            }
            continue;
        }
        if (f->glob) {
            K = f->next;
            Choice *c = push_choice(CP_GLOB); c->glob = f->glob; c->nalt = f->glob->nsol;
            glob_apply(f->glob, 0);
            continue;
        }
        if (f->cons) {
            K = f->next;
            cur_line = f->cons->line; file_name = f->cons->file;
            if (!post(f->cons->op, f->cons->l, f->cons->r)) goto fail;
            continue;
        }
        if (f->idx >= f->blk->n) { K = f->next; continue; }
        Node *g = f->blk->xs[f->idx];
        K = f->idx + 1 < f->blk->n ? frame(f->blk, f->idx + 1, f->env, f->next) : f->next;
        cur_line = g->line; file_name = g->file;
        switch (g->k) {
        case G_REL:
            if (!post(g->op, term(g->a, f->env), term(g->b, f->env))) goto fail;
            break;
        case G_CALL:
            if (!call(g, f->env)) goto fail;
            break;
        case G_CONDE: {
            if (g->n > 1) { Choice *c = push_choice(CP_CONDE); c->g = g; c->env = f->env; c->nalt = g->n; }
            K = frame(&g->branches[0], 0, f->env, K);
            break;
        }
        case G_FAIL: goto fail;
        case G_FOR: {
            V from = simp(term(g->a, f->env)), to = simp(term(g->b, f->env));
            V step = g->c ? simp(term(g->c, f->env)) : MKI(1);
            cur_line = g->line;
            if (!ground(from) || !ground(to) || !ground(step)) die("DOMAIN", "a For('s range has to be known");
            from = need_num(from, "For('s start"); to = need_num(to, "For('s end"); step = need_num(step, "For('s step");
            if (qzero(step)) die("DOMAIN", "For( with a step of 0");
            int up = qcmp(step, MKI(0)) > 0;
            i64 n = 0;
            for (V i = from; up ? qcmp(i, to) <= 0 : qcmp(i, to) >= 0; i = qadd(i, step, 0))
                if (++n > 10000000) die("MEMORY", "For( has too many steps");
            /* One copy of the goals for each I, first I first. */
            int nv = g->scope->n;
            for (i64 j = n - 1; j >= 0; j--) {
                V *ne = halloc(sizeof(V) * (unsigned long)(nv + 1));
                mcopy(ne, f->env, sizeof(V) * (unsigned long)nv);
                ne[g->idx] = qadd(from, qmul(step, MKI(j)), 0);
                K = frame(&g->body, 0, ne, K);
            }
            break;
        }
        }
        continue;
    fail:
        if (!backtrack(base)) return 0;
    }
}

/* Copy an answer out of the search heap. */
static V reify(V v) {
    v = walk(v);
    switch (KIND(v)) {
    case 0: return v;
    case K_RAT: { i64 n, d; getq(v, &n, &d); return mkq(n, d); }
    case K_STR: {
        char *b = palloc(STR(v)->h.n + 1);
        mcopy(b, STR(v)->s, STR(v)->h.n);
        return mkstr(b, (int)STR(v)->h.n);
    }
    case K_LIST: {
        V l = mklist((int)LIST(v)->h.n);
        for (u32 i = 0; i < LIST(v)->h.n; i++) LIST(l)->a[i] = reify(LIST(v)->a[i]);
        return l;
    }
    }
    return UNBOUND;   /* a variable, or an expression with unknowns */
}

/* ------------------------------------------------------------ TI-BASIC */

static V eval(Node *e);

static V get_var(Name *nm) {
    if (!nm->has) { err_begin("UNDEFINED"); es(" ("); es(nm->s); es(" has no value)"); err_end(); }
    return nm->global;
}

static V eval(Node *e) {
    cur_line = e->line; file_name = e->file;
    switch (e->k) {
    case N_CONST: return e->v;
    case N_VAR: return get_var(e->name);
    case N_ANS: return glob_ans;
    case N_LIST: {
        V l = mklist(e->n);
        for (int i = 0; i < e->n; i++) LIST(l)->a[i] = eval(e->xs[i]);
        return l;
    }
    case N_BIN: {
        V a[2]; a[0] = eval(e->a); a[1] = eval(e->b);
        cur_line = e->line;
        return apply(e->op, 2, a);
    }
    case N_NEG: { V a[1]; a[0] = eval(e->a); cur_line = e->line; return apply(Y_NEG, 1, a); }
    case N_FN: {
        if (!fn_arity(e->op, e->n)) die("ARGUMENT", "wrong number of arguments");
        V a[3];
        for (int i = 0; i < e->n; i++) a[i] = eval(e->xs[i]);
        cur_line = e->line;
        return apply(OP_FN(e->op), e->n, a);
    }
    case N_CALL: {   /* L(2): an element of a list */
        if (e->name->rel) { err_begin("SYNTAX"); es(" ("); es(e->name->s); es(" is a relation: ask it with Run)"); err_end(); }
        if (e->n != 1) die("ARGUMENT", "a list is indexed with one number: L(2)");
        V l = get_var(e->name);
        i64 i = need_int(eval(e->xs[0]), "an index");
        if (KIND(l) != K_LIST) type_err("only a list is indexed", l);
        if (i < 1 || i > LIST(l)->h.n) die("INVALID DIM", "index out of range");
        return LIST(l)->a[i - 1];
    }
    }
    die("SYNTAX", "bad expression");
}

static int truthy(V v) { return !qzero(need_num(v, "a condition is a number")); }

static int stopped;

static void exec_block(Block *b);

static void run_query(Node *s) {
    i64 want = need_int(eval(s->a), "Run's count of answers");
    if (want < 1) die("DOMAIN", "Run needs to ask for at least one answer");
    Scope *sc = s->scope;
    unsigned long heap0 = heap_used; u32 trail0 = ntrail; int base = ncp;
    searching = 1;
    V *env = halloc(sizeof(V) * (unsigned long)(sc->n + 1));
    /* A name that already has a value outside is that value; the rest are fresh. */
    for (int i = 0; i < sc->n; i++) env[i] = i >= s->nouts && sc->names[i]->has ? sc->names[i]->global : fresh();
    K = frame(&s->body, 0, env, 0);
    store = 0; dyn = 0;
    V *outs[64];
    searching = 0;
    for (int j = 0; j < s->nouts; j++) outs[j] = palloc(sizeof(V) * (unsigned long)(want < 1024 ? want : 1024));
    int cap = want < 1024 ? (int)want : 1024;
    searching = 1;
    i64 count = 0;
    while (count < want && solve(base)) {
        searching = 0;
        if (count == cap) {
            for (int j = 0; j < s->nouts; j++) {
                V *no = palloc(sizeof(V) * (unsigned long)cap * 2);
                mcopy(no, outs[j], sizeof(V) * (unsigned long)cap);
                outs[j] = no;
            }
            cap *= 2;
        }
        for (int j = 0; j < s->nouts; j++) outs[j][count] = reify(env[j]);
        searching = 1;
        count++;
        if (count < want && !backtrack(base)) break;
    }
    undo(trail0); ncp = base; heap_used = heap0; K = 0; store = 0; dyn = 0;
    searching = 0;
    /* Run 1: the answer. Run n: a list of them. */
    for (int j = 0; j < s->nouts; j++) {
        Name *nm = s->outs[j];
        if (want == 1) { if (count) { nm->global = outs[j][0]; nm->has = 1; } }
        else {
            V l = mklist((int)count);
            for (i64 i = 0; i < count; i++) LIST(l)->a[i] = outs[j][i];
            nm->global = l; nm->has = 1;
        }
    }
    glob_ans = MKI(count);
}

static void exec(Node *s) {
    cur_line = s->line; file_name = s->file;
    switch (s->k) {
    case S_NOP: return;
    case S_EXPR: glob_ans = eval(s->a); return;
    case S_STORE: { V v = eval(s->a); s->name->global = v; s->name->has = 1; glob_ans = v; return; }
    case S_DISP:
        for (int i = 0; i < s->n; i++) {
            V v = eval(s->xs[i]);
            Buf b = {0}; bshow(&b, v); bput(&b, "\n", 1);
            plat_write(b.b, b.n);
        }
        return;
    case S_IF:
        if (truthy(eval(s->a))) exec_block(&s->body); else exec_block(&s->alt);
        return;
    case S_FOR: {
        V from = need_num(eval(s->a), "For('s start"), to = need_num(eval(s->b), "For('s end");
        V step = s->c ? need_num(eval(s->c), "For('s step") : MKI(1);
        if (qzero(step)) die("DOMAIN", "For( with a step of 0");
        int up = qcmp(step, MKI(0)) > 0;
        s->name->global = from; s->name->has = 1;
        while (!stopped) {
            V i = need_num(s->name->global, "For('s variable");
            if (up ? qcmp(i, to) > 0 : qcmp(i, to) < 0) break;
            exec_block(&s->body);
            s->name->global = qadd(need_num(s->name->global, "For('s variable"), step, 0);
        }
        return;
    }
    case S_WHILE:
        while (!stopped && truthy(eval(s->a))) exec_block(&s->body);
        return;
    case S_REPEAT:
        do exec_block(&s->body); while (!stopped && !truthy(eval(s->a)));
        return;
    case S_RUN: run_query(s); return;
    case S_STOP: stopped = 1; return;
    case S_BLOCK: exec_block(&s->body); return;
    }
}

static void exec_block(Block *b) {
    for (int i = 0; i < b->n && !stopped; i++) exec(b->xs[i]);
}

void janren_run(const char *name, const char *src, int len) {
    file_name = name;
    Hdr *u = palloc(sizeof *u); u->k = K_UNBOUND; UNBOUND = VP(u);
    glob_ans = MKI(0);
    LINE = intern("LINE", 4);

    /* The puzzle input, one string per line. */
    const char *in; int inlen;
    plat_input(&in, &inlen);
    int cap = 1024;
    lines = palloc(sizeof(V) * (unsigned long)cap);
    for (int i = 0; i < inlen;) {
        int j = i;
        while (j < inlen && in[j] != '\n') j++;
        int e = j; if (e > i && in[e - 1] == '\r') e--;
        if (e > i) {
            if (nlines == cap) {
                V *nl = palloc(sizeof(V) * (unsigned long)cap * 2);
                mcopy(nl, lines, sizeof(V) * (unsigned long)cap);
                lines = nl; cap *= 2;
            }
            lines[nlines++] = mkstr(in + i, e - i);
        }
        i = j + 1;
    }

    lp = src; lend = src + len; lline = 1; parse_file = name;
    lex();
    int ended;
    Block prog = parse_block(0, &ended);
    if (ended) { cur_line = tok.line; die("SYNTAX", ended == C_END ? "an End without a block" : "Else without If-Then"); }
    exec_block(&prog);
}
