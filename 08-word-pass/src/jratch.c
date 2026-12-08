/* Jratch (Jordan's Scratch): a block language you can drag and drop, or
 * write as text. This is the text side: a program is a list of scripts,
 * each a stack of blocks, one block per line:
 *
 *   @ 40 40                          where the script sits in the editor
 *   when run
 *   ask and wait
 *   set seed to answer
 *   repeat until <(length of seed) > 100>
 *     set seed to (join seed seed)
 *   end
 *   say seed
 *
 * Reporters go in round brackets, booleans in angle brackets and lists in
 * square ones. Every block is listed once, in SPECS below; the parser
 * matches a line against their spec text, and the editor draws them from
 * the same list (jratch_specs).
 *
 * Freestanding C: no libc, a bump arena that's never freed, and our own
 * number formatting. The interpreter runs scripts with an explicit stack of
 * frames, so custom blocks can recurse as deep as they like in wasm.
 */
#include <stdint.h>
#include "jratch.h"

typedef int64_t i64;
typedef uint64_t u64;

static void mcopy(void *d, const void *s, unsigned long n) { __builtin_memmove(d, s, n); }
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int seq(const char *a, int an, const char *b, int bn) {
    if (an != bn) return 0;
    for (int i = 0; i < an; i++) if (a[i] != b[i]) return 0;
    return 1;
}

/* ------------------------------------------------------------ output */

typedef struct { char *b; int n, cap; } Buf;
static void *alloc(unsigned long n);
static void bput(Buf *b, const char *s, int n) {
    if (b->n + n > b->cap) {
        int nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->n + n) nc *= 2;
        char *nb = alloc((unsigned long)nc);
        if (b->n) mcopy(nb, b->b, (unsigned long)b->n);
        b->b = nb; b->cap = nc;
    }
    mcopy(b->b + b->n, s, (unsigned long)n); b->n += n;
}
static void bs(Buf *b, const char *s) { bput(b, s, slen(s)); }
static void bflush(Buf *b) { if (b->n) plat_write(b->b, b->n); b->n = 0; }

/* ------------------------------------------------------------ errors */

static char eb[1024];
static int en;
static const char *file_name = "?";
static void ew(const char *s, int n) { while (n-- > 0 && en < (int)sizeof eb - 2) eb[en++] = *s++; }
static void es(const char *s) { ew(s, slen(s)); }
static void ei(i64 v) {
    char t[24]; int n = 0; u64 u = v < 0 ? -(u64)v : (u64)v;
    do t[n++] = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) ew("-", 1);
    while (n) ew(&t[--n], 1);
}
static void err_begin(int line) { en = 0; es(file_name); es(":"); ei(line); es(": "); }
static Buf out;   /* what the program has said: printed before an error */
static _Noreturn void err_end(void) { ew("\n", 1); bflush(&out); plat_write(eb, en); plat_fail(); }
static _Noreturn void die(int line, const char *msg) { err_begin(line); es(msg); err_end(); }

/* ------------------------------------------------------------ memory */

static unsigned char arena[256u << 20] __attribute__((aligned(16)));
static unsigned long used;
static void *alloc(unsigned long n) {
    n = (n + 7) & ~7ul;
    if (n > sizeof arena - used) die(0, "out of memory");
    void *p = arena + used; used += n;
    unsigned char *c = p; for (unsigned long i = 0; i < n; i++) c[i] = 0;
    return p;
}

/* ------------------------------------------------------------ values */

/* A value is a number or a string; as in Scratch, a string that looks like
 * a number works as one. Booleans are the strings "true" and "false". */
typedef struct { const char *s; int len; double n; } V;   /* s == 0: a number */

static V vnum(double n) { V v = { 0, 0, n }; return v; }
static V vstr(const char *s, int len) { V v = { s, len, 0 }; return v; }
static V vbool(int b) { return b ? vstr("true", 4) : vstr("false", 5); }

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int is_dig(char c) { return c >= '0' && c <= '9'; }

/* "12", "-3.5", "1e6": the number, or 0 if it isn't one. */
static int parse_num(const char *s, int n, double *out) {
    int i = 0;
    while (i < n && is_space(s[i])) i++;
    while (n > i && is_space(s[n - 1])) n--;
    int neg = 0;
    if (i < n && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
    double v = 0; int digits = 0;
    while (i < n && is_dig(s[i])) { v = v * 10 + (s[i++] - '0'); digits++; }
    if (i < n && s[i] == '.') {
        i++;
        double scale = 1;
        while (i < n && is_dig(s[i])) { v = v * 10 + (s[i++] - '0'); scale *= 10; digits++; }
        v /= scale;
    }
    if (!digits) return 0;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        int eneg = 0, e = 0, ed = 0;
        if (i < n && (s[i] == '-' || s[i] == '+')) eneg = s[i++] == '-';
        while (i < n && is_dig(s[i]) && e < 400) { e = e * 10 + (s[i++] - '0'); ed++; }
        if (!ed) return 0;
        while (e--) v = eneg ? v / 10 : v * 10;
    }
    if (i != n) return 0;
    *out = neg ? -v : v;
    return 1;
}

static double num(V v) {
    if (!v.s) return v.n;
    double d;
    return parse_num(v.s, v.len, &d) ? d : 0;
}

/* Numbers print as integers when they are one, and otherwise with up to
 * ten decimals: the same in native and wasm, as it's all done here. */
static int fmt_num(double x, char *b) {
    int k = 0;
    if (x != x) { mcopy(b, "NaN", 3); return 3; }
    if (x < 0) { b[k++] = '-'; x = -x; }
    if (x > 1.7e308) { mcopy(b + k, "Infinity", 8); return k + 8; }
    char t[32]; int n = 0;
    if (x >= 1e18) {   /* only integers are this big: d.ddde+N */
        int e = 0;
        while (x >= 1e17) { x /= 10; e++; }
        u64 m = (u64)(x + 0.5);
        do t[n++] = (char)('0' + m % 10); while (m /= 10);
        e += n - 1;
        b[k++] = t[--n];
        while (n > 0 && t[0] == '0') { for (int i = 0; i < n - 1; i++) t[i] = t[i + 1]; n--; }
        if (n) { b[k++] = '.'; while (n) b[k++] = t[--n]; }
        b[k++] = 'e'; b[k++] = '+';
        char et[8]; int m2 = 0;
        do et[m2++] = (char)('0' + e % 10); while (e /= 10);
        while (m2) b[k++] = et[--m2];
        return k;
    }
    u64 ip = (u64)x;
    double frac = x - (double)ip;
    u64 f = (u64)(frac * 1e10 + 0.5);
    if (f >= 10000000000ull) { ip++; f -= 10000000000ull; }
    if (k == 1 && ip == 0 && f == 0) k = 0;   /* -0 */
    do t[n++] = (char)('0' + ip % 10); while (ip /= 10);
    while (n) b[k++] = t[--n];
    if (f) {
        b[k++] = '.';
        char d[10];
        for (int i = 9; i >= 0; i--) { d[i] = (char)('0' + f % 10); f /= 10; }
        int last = 9; while (d[last] == '0') last--;
        for (int i = 0; i <= last; i++) b[k++] = d[i];
    }
    return k;
}

static V str(V v) {
    if (v.s) return v;
    char t[40]; int n = fmt_num(v.n, t);
    char *b = alloc((unsigned long)n);
    mcopy(b, t, (unsigned long)n);
    return vstr(b, n);
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* Does it look like a number (for comparing)? */
static int numeric(V v, double *d) {
    if (!v.s) { *d = v.n; return 1; }
    return parse_num(v.s, v.len, d);
}
/* As in Scratch: numbers compare as numbers, anything else as text, with
 * case ignored. */
static int compare(V a, V b) {
    double x, y;
    if (numeric(a, &x) && numeric(b, &y)) return x < y ? -1 : x > y;
    a = str(a); b = str(b);
    for (int i = 0; i < a.len && i < b.len; i++) {
        char p = lower(a.s[i]), q = lower(b.s[i]);
        if (p != q) return p < q ? -1 : 1;
    }
    return a.len < b.len ? -1 : a.len > b.len;
}
static int truthy(V v) {
    if (!v.s) return v.n != 0 && v.n == v.n;
    if (v.len == 0) return 0;
    if (seq(v.s, v.len, "0", 1)) return 0;
    if (v.len == 5) {
        const char *f = "false"; int i = 0;
        while (i < 5 && lower(v.s[i]) == f[i]) i++;
        if (i == 5) return 0;
    }
    return 1;
}

/* One-letter strings, so `letter` doesn't allocate. */
static char letters1[256];

/* ------------------------------------------------------------ blocks */

enum { SH_HAT, SH_STACK, SH_C, SH_CE, SH_CAP, SH_REP, SH_BOOL };
static const char *shape_names[] = { "hat", "stack", "c", "c-else", "cap", "reporter", "boolean" };

/* Every block: (id, name, shape, category, spec). In a spec, %n is a number
 * slot, %s a text slot, %b a boolean, %v a variable's name and %l a list. */
#define SPECS(X) \
    X(WHEN_RUN, "when_run", SH_HAT, "events", "when run") \
    X(SAY, "say", SH_STACK, "looks", "say %s") \
    X(ASK, "ask", SH_STACK, "sensing", "ask and wait") \
    X(ANSWER, "answer", SH_REP, "sensing", "answer") \
    X(IF, "if", SH_C, "control", "if %b then") \
    X(IFELSE, "if_else", SH_CE, "control", "if %b then") \
    X(REPEAT, "repeat", SH_C, "control", "repeat %n") \
    X(UNTIL, "repeat_until", SH_C, "control", "repeat until %b") \
    X(FOR, "for", SH_C, "control", "for %v from %n to %n") \
    X(FOREVER, "forever", SH_C, "control", "forever") \
    X(STOP, "stop", SH_CAP, "control", "stop this script") \
    X(STOPALL, "stop_all", SH_CAP, "control", "stop all") \
    X(ADD, "add", SH_REP, "operators", "%n + %n") \
    X(SUB, "sub", SH_REP, "operators", "%n - %n") \
    X(MUL, "mul", SH_REP, "operators", "%n * %n") \
    X(DIV, "div", SH_REP, "operators", "%n / %n") \
    X(MOD, "mod", SH_REP, "operators", "%n mod %n") \
    X(ROUND, "round", SH_REP, "operators", "round %n") \
    X(FLOOR, "floor", SH_REP, "operators", "floor of %n") \
    X(CEIL, "ceiling", SH_REP, "operators", "ceiling of %n") \
    X(SQRT, "sqrt", SH_REP, "operators", "sqrt of %n") \
    X(ABS, "abs", SH_REP, "operators", "abs of %n") \
    X(LT, "lt", SH_BOOL, "operators", "%s < %s") \
    X(EQ, "eq", SH_BOOL, "operators", "%s = %s") \
    X(GT, "gt", SH_BOOL, "operators", "%s > %s") \
    X(AND, "and", SH_BOOL, "operators", "%b and %b") \
    X(OR, "or", SH_BOOL, "operators", "%b or %b") \
    X(NOT, "not", SH_BOOL, "operators", "not %b") \
    X(JOIN, "join", SH_REP, "operators", "join %s %s") \
    X(LETTER, "letter", SH_REP, "operators", "letter %n of %s") \
    X(LETTERS, "letters", SH_REP, "operators", "letters %n to %n of %s") \
    X(LENGTH, "length", SH_REP, "operators", "length of %s") \
    X(CONTAINS, "contains", SH_BOOL, "operators", "%s contains %s") \
    X(SET, "set", SH_STACK, "variables", "set %v to %s") \
    X(CHANGE, "change", SH_STACK, "variables", "change %v by %n") \
    X(LADD, "list_add", SH_STACK, "lists", "add %s to %l") \
    X(LDEL, "list_delete", SH_STACK, "lists", "delete %n of %l") \
    X(LDELALL, "list_clear", SH_STACK, "lists", "delete all of %l") \
    X(LINS, "list_insert", SH_STACK, "lists", "insert %s at %n of %l") \
    X(LREP, "list_replace", SH_STACK, "lists", "replace item %n of %l with %s") \
    X(LITEM, "list_item", SH_REP, "lists", "item %n of %l") \
    X(LLEN, "list_length", SH_REP, "lists", "length of %l") \
    X(LHAS, "list_contains", SH_BOOL, "lists", "%l contains %s")

enum {
#define X(id, name, shape, cat, spec) B_##id,
    SPECS(X)
#undef X
    NSPECS
};
typedef struct { const char *name; int shape; const char *cat, *spec; } Spec;
static const Spec specs[NSPECS] = {
#define X(id, name, shape, cat, spec) { name, shape, cat, spec },
    SPECS(X)
#undef X
};

/* A spec, split into its words and slots. */
typedef struct { const char *s; int len; char slot; } Part;   /* slot: 0 for a word, else n s b v l */
typedef struct { Part p[12]; int n; } Pattern;
static Pattern pats[NSPECS];

static void split_spec(const char *s, Pattern *p) {
    p->n = 0;
    for (int i = 0; s[i];) {
        while (s[i] == ' ') i++;
        if (!s[i]) break;
        int j = i;
        while (s[j] && s[j] != ' ') j++;
        Part *q = &p->p[p->n++];
        if (s[i] == '%' && j == i + 2) { q->slot = s[i + 1]; q->s = 0; q->len = 0; }
        else { q->slot = 0; q->s = s + i; q->len = j - i; }
        i = j;
    }
}

/* ------------------------------------------------------------ tokens */

enum { T_WORD, T_NUM, T_STR, T_SYM, T_ROUND, T_BOOL, T_LIST };
typedef struct Tok { int t; const char *s; int len; struct Tok *sub; int nsub; } Tok;

static int line_no;
static int is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }

/* Tokens up to `closer` (0 for the end of the line). A bracket that's
 * attached to what it encloses groups, as in <(a) < (b)>: an attached <
 * opens a boolean and an attached > closes it, while < and > with spaces
 * around them compare. */
static Tok *tokenize(const char **pp, const char *end, char closer, int *ntok) {
    const char *p = *pp;
    Tok tmp[64]; int n = 0;
    for (;;) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r')) p++;
        if (p >= end) {
            if (closer) die(line_no, closer == ')' ? "a ( isn't closed" : closer == '>' ? "a < isn't closed" : "a [ isn't closed");
            break;
        }
        char c = *p;
        if (n == 64) die(line_no, "this line has too much in it: put some of it in a variable");
        Tok *t = &tmp[n];
        t->s = p; t->sub = 0; t->nsub = 0;
        if (c == ')' && closer == ')') { p++; break; }
        if (c == '>' && closer == '>' && p > *pp && p[-1] != ' ' && p[-1] != '\t') { p++; break; }
        if (c == ']') die(line_no, "a ] without a [");
        if (c == ')') die(line_no, "a ) without a (");
        if (c == '(') {
            p++;
            t->t = T_ROUND; t->sub = tokenize(&p, end, ')', &t->nsub);
        } else if (c == '<' && p + 1 < end && p[1] != ' ' && p[1] != '\t' && p[1] != '=') {
            p++;
            t->t = T_BOOL; t->sub = tokenize(&p, end, '>', &t->nsub);
        } else if (c == '[') {
            p++;
            while (p < end && *p == ' ') p++;
            const char *s = p;
            while (p < end && (is_alpha(*p) || is_dig(*p))) p++;
            if (p == s) die(line_no, "a list is written [name]");
            t->t = T_LIST; t->s = s; t->len = (int)(p - s);
            while (p < end && *p == ' ') p++;
            if (p >= end || *p != ']') die(line_no, "a list is written [name]");
            p++;
        } else if (c == '"') {
            p++;
            Buf b = {0};
            while (p < end && *p != '"') {
                if (*p == '\\' && p + 1 < end) {
                    p++;
                    char e = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p;
                    bput(&b, &e, 1);
                } else bput(&b, p, 1);
                p++;
            }
            if (p >= end) die(line_no, "a \" isn't closed");
            p++;
            t->t = T_STR; t->s = b.n ? b.b : ""; t->len = b.n;
        } else if (is_dig(c) || (c == '-' && p + 1 < end && is_dig(p[1])) || (c == '.' && p + 1 < end && is_dig(p[1]))) {
            const char *s = p++;
            while (p < end && (is_dig(*p) || *p == '.' || is_alpha(*p) || ((*p == '-' || *p == '+') && (p[-1] == 'e' || p[-1] == 'E')))) p++;
            double d;
            if (!parse_num(s, (int)(p - s), &d)) die(line_no, "that's not a number");
            t->t = T_NUM; t->len = (int)(p - s);
        } else if (is_alpha(c)) {
            while (p < end && (is_alpha(*p) || is_dig(*p))) p++;
            t->t = T_WORD; t->len = (int)(p - t->s);
        } else if (c == '+' || c == '-' || c == '*' || c == '/' || c == '=' || c == '<' || c == '>' || c == '#' || c == '?') {
            p++;
            t->t = T_SYM; t->len = 1;
        } else die(line_no, "I don't understand this character");
        n++;
    }
    *pp = p;
    Tok *out = alloc(sizeof(Tok) * (unsigned long)(n + 1));
    mcopy(out, tmp, sizeof(Tok) * (unsigned long)n);
    *ntok = n;
    return out;
}

/* ------------------------------------------------------------ the tree */

enum { N_LIT, N_VAR, N_PARAM, N_LISTREF, N_BLOCK, N_CALL, N_DEFINE, N_COMMENT, N_EMPTY };
typedef struct Node Node;
typedef struct { Node **xs; int n; } Block;
struct Node {
    int k, op, line, idx, quoted;
    int sid;                /* a statement's place in the file: the editor numbers its blocks the same way */
    V v;                    /* a literal */
    const char *s; int len; /* a literal's text, or a name */
    Node **args; int nargs;
    Block body, alt;
};

/* Variables and lists, by name. */
typedef struct { const char *s; int len; V val; } Var;
typedef struct { const char *s; int len; V *items; int n, cap; } List;
static Var vars[4096]; static int nvars;
static List lists[1024]; static int nlists;

static int var_index(const char *s, int len) {
    for (int i = 0; i < nvars; i++) if (seq(vars[i].s, vars[i].len, s, len)) return i;
    if (nvars == 4096) die(line_no, "too many variables");
    vars[nvars].s = s; vars[nvars].len = len; vars[nvars].val = vnum(0);
    return nvars++;
}
static int list_index(const char *s, int len) {
    for (int i = 0; i < nlists; i++) if (seq(lists[i].s, lists[i].len, s, len)) return i;
    if (nlists == 1024) die(line_no, "too many lists");
    lists[nlists].s = s; lists[nlists].len = len;
    return nlists++;
}

/* Custom blocks ("define"). Their specs have words and %s slots. */
typedef struct { Pattern pat; const char *spec; int nparams; const char *pname[12]; int plen[12]; Node *define; } Custom;
static Custom customs[256]; static int ncustoms;
static Custom *cur_define;   /* while parsing a define's script: its parameters */

typedef struct { int x, y; Block blocks; } Script;
static Script *scripts; static int nscripts;
static int nsids;

/* ------------------------------------------------------------ parsing */

static Node *mk(int k) { Node *n = alloc(sizeof *n); n->k = k; n->line = line_no; return n; }

static Node *parse_group(Tok *t, int n, int want_bool);

/* One token in a slot. */
static Node *atom(Tok *t, char slot) {
    if (slot == 'v') {
        if (t->t != T_WORD) return 0;
        Node *e = mk(N_VAR); e->s = t->s; e->len = t->len; e->idx = var_index(t->s, t->len);
        return e;
    }
    if (slot == 'l') {
        if (t->t != T_LIST) return 0;
        Node *e = mk(N_LISTREF); e->s = t->s; e->len = t->len; e->idx = list_index(t->s, t->len);
        return e;
    }
    if (slot == 'b' && t->t != T_BOOL) return 0;
    switch (t->t) {
    case T_NUM: {
        Node *e = mk(N_LIT); e->s = t->s; e->len = t->len;
        double d; parse_num(t->s, t->len, &d); e->v = vnum(d);
        return e;
    }
    case T_STR: { Node *e = mk(N_LIT); e->s = t->s; e->len = t->len; e->v = vstr(t->s, t->len); e->quoted = 1; return e; }
    case T_WORD: {
        /* a reporter with no slots (answer), a parameter, or a variable */
        for (int i = 0; i < NSPECS; i++)
            if ((specs[i].shape == SH_REP || specs[i].shape == SH_BOOL) && pats[i].n == 1 && !pats[i].p[0].slot
                && seq(pats[i].p[0].s, pats[i].p[0].len, t->s, t->len)) {
                Node *e = mk(N_BLOCK); e->op = i; return e;
            }
        if (cur_define)
            for (int i = 0; i < cur_define->nparams; i++)
                if (seq(cur_define->pname[i], cur_define->plen[i], t->s, t->len)) {
                    Node *e = mk(N_PARAM); e->s = t->s; e->len = t->len; e->idx = i; return e;
                }
        Node *e = mk(N_VAR); e->s = t->s; e->len = t->len; e->idx = var_index(t->s, t->len);
        return e;
    }
    case T_ROUND: return parse_group(t->sub, t->nsub, 0);
    case T_BOOL: return parse_group(t->sub, t->nsub, 1);
    }
    return 0;
}

/* Match tokens against a pattern: the slots' contents, or 0. */
static int match(Pattern *p, Tok *t, int n, Node **args, int *nargs) {
    if (p->n != n) return 0;
    *nargs = 0;
    for (int i = 0; i < n; i++) {
        Part *q = &p->p[i];
        if (!q->slot) {
            if ((t[i].t != T_WORD && t[i].t != T_SYM) || !seq(q->s, q->len, t[i].s, t[i].len)) return 0;
        } else if (t[i].t == T_SYM) return 0;
        else if (q->slot == 'v' && t[i].t != T_WORD) return 0;
        else if (q->slot == 'l' && t[i].t != T_LIST) return 0;
        else if (q->slot != 'l' && t[i].t == T_LIST) return 0;
        else if (q->slot == 'b' && t[i].t != T_BOOL) return 0;
    }
    for (int i = 0; i < n; i++)
        if (p->p[i].slot) {
            Node *a = atom(&t[i], p->p[i].slot);
            if (!a) return 0;
            args[(*nargs)++] = a;
        }
    return 1;
}

static Node *block_node(int k, int op, Node **args, int nargs) {
    Node *e = mk(k); e->op = op; e->nargs = nargs;
    e->args = alloc(sizeof(Node *) * (unsigned long)(nargs + 1));
    mcopy(e->args, args, sizeof(Node *) * (unsigned long)nargs);
    return e;
}

static _Noreturn void unknown(Tok *t, int n, const char *what) {
    err_begin(line_no); es("I don't know "); es(what);
    if (n) { es(" \""); ew(t[0].s, (int)(t[n - 1].s + t[n - 1].len - t[0].s)); es("\""); }
    err_end();
}

/* The inside of ( ) or < >: one thing, or a reporter block. */
static Node *parse_group(Tok *t, int n, int want_bool) {
    if (n == 0) return mk(N_EMPTY);
    if (n == 1 && t[0].t != T_SYM && t[0].t != T_LIST) return atom(&t[0], 's');
    Node *args[12]; int nargs;
    for (int i = 0; i < NSPECS; i++) {
        if (specs[i].shape != SH_REP && specs[i].shape != SH_BOOL) continue;
        if (match(&pats[i], t, n, args, &nargs)) {
            if (want_bool && specs[i].shape != SH_BOOL) die(line_no, "< > holds a true-or-false block, like <a = b>");
            return block_node(N_BLOCK, i, args, nargs);
        }
    }
    unknown(t, n, want_bool ? "the true-or-false block" : "the reporter block");
}

static Node *parse_stmt(Tok *t, int n) {
    Node *args[12]; int nargs;
    if (n == 1 && (t[0].t == T_ROUND || t[0].t == T_BOOL)) return atom(&t[0], 's');   /* a reporter on its own */
    for (int i = 0; i < NSPECS; i++) {
        int sh = specs[i].shape;
        if (sh == SH_REP || sh == SH_BOOL || i == B_IFELSE) continue;
        if (match(&pats[i], t, n, args, &nargs)) return block_node(N_BLOCK, i, args, nargs);
    }
    for (int i = 0; i < ncustoms; i++)
        if (match(&customs[i].pat, t, n, args, &nargs)) return block_node(N_CALL, i, args, nargs);
    unknown(t, n, "the block");
}

/* `define char at (p)`: its spec is "char at %s", with a parameter p. */
static Custom *parse_define(Tok *t, int n) {
    Buf spec = {0};
    Custom c = {0};
    for (int i = 1; i < n; i++) {
        if (i > 1) bput(&spec, " ", 1);
        if (t[i].t == T_WORD) bput(&spec, t[i].s, t[i].len);
        else if (t[i].t == T_ROUND && t[i].nsub == 1 && t[i].sub[0].t == T_WORD) {
            if (c.nparams == 12) die(line_no, "a block has at most 12 inputs");
            c.pname[c.nparams] = t[i].sub[0].s; c.plen[c.nparams++] = t[i].sub[0].len;
            bput(&spec, "%s", 2);
        } else die(line_no, "define a block with words and (inputs): define char at (p)");
    }
    if (n < 2 || t[1].t != T_WORD) die(line_no, "a block's name starts with a word: define char at (p)");
    bput(&spec, "", 1);
    c.spec = spec.b;
    split_spec(c.spec, &c.pat);
    for (int i = 0; i < ncustoms; i++)
        if (seq(customs[i].spec, slen(customs[i].spec), c.spec, slen(c.spec))) die(line_no, "this block is defined twice");
    if (ncustoms == 256) die(line_no, "too many custom blocks");
    customs[ncustoms] = c;
    return &customs[ncustoms++];
}

typedef struct { Node **a; int n, cap; } Vec;
static void vpush(Vec *v, Node *x) {
    if (v->n == v->cap) {
        int nc = v->cap ? v->cap * 2 : 8;
        Node **na = alloc(sizeof(Node *) * (unsigned long)nc);
        if (v->n) mcopy(na, v->a, sizeof(Node *) * (unsigned long)v->n);
        v->a = na; v->cap = nc;
    }
    v->a[v->n++] = x;
}
static Block block_of(Vec *v) { Block b = { v->a, v->n }; return b; }

static int is_line(const char *s, const char *e, const char *w) {
    int n = slen(w);
    if (e - s < n) return 0;
    for (int i = 0; i < n; i++) if (s[i] != w[i]) return 0;
    return e - s == n || s[n] == ' ' || s[n] == '\t';
}

static void parse(const char *src, int len) {
    for (int i = 0; i < 256; i++) letters1[i] = (char)i;
    for (int i = 0; i < NSPECS; i++) split_spec(specs[i].spec, &pats[i]);
    const char *end = src + len;

    /* First the custom blocks, so a block can be used above its define. */
    line_no = 1;
    for (const char *p = src; p < end; line_no++) {
        const char *e = p; while (e < end && *e != '\n') e++;
        const char *s = p; while (s < e && (*s == ' ' || *s == '\t')) s++;
        const char *te = e; while (te > s && (te[-1] == ' ' || te[-1] == '\r' || te[-1] == '\t')) te--;
        if (is_line(s, te, "define")) {
            const char *q = s;
            int n; Tok *t = tokenize(&q, te, 0, &n);
            parse_define(t, n)->define = 0;
        }
        p = e + 1;
    }

    /* Then the scripts. A C block (repeat, if ...) is open until its end. */
    Script *sv = alloc(sizeof(Script) * 4096); int nsv = 0;
    Script cur = {0}; int have = 0;
    Vec *top = 0, *target = 0;
    Node *owner[64]; Vec *inner[64]; int nopen = 0;
    int ndefine = 0;

    line_no = 1;
    for (const char *p = src; p < end || p == src; line_no++) {
        const char *e = p; while (e < end && *e != '\n') e++;
        const char *s = p; while (s < e && (*s == ' ' || *s == '\t')) s++;
        const char *te = e; while (te > s && (te[-1] == ' ' || te[-1] == '\r' || te[-1] == '\t')) te--;
        p = e + 1;
        if (s == te) { if (p > end) break; continue; }

        if (*s == '@') {   /* a new script, at x y */
            if (nopen) { line_no = owner[nopen - 1]->line; die(line_no, "this block needs an end"); }
            if (have) { cur.blocks = block_of(top); if (nsv == 4096) die(line_no, "too many scripts"); sv[nsv++] = cur; }
            const char *q = s + 1;
            int n; Tok *t = tokenize(&q, te, 0, &n);
            double x, y;
            if (n != 2 || t[0].t != T_NUM || t[1].t != T_NUM) die(line_no, "a script's place is written @ x y");
            parse_num(t[0].s, t[0].len, &x); parse_num(t[1].s, t[1].len, &y);
            cur.x = (int)x; cur.y = (int)y;
            top = target = alloc(sizeof(Vec)); have = 1;
            cur_define = 0;
            continue;
        }
        if (!have) { cur.x = 20; cur.y = 20; top = target = alloc(sizeof(Vec)); have = 1; cur_define = 0; }

        Node *node;
        if (s + 1 < te && s[0] == '/' && s[1] == '/') {
            const char *c = s + 2; if (c < te && *c == ' ') c++;
            node = mk(N_COMMENT); node->s = c; node->len = (int)(te - c);
        } else if (is_line(s, te, "end")) {
            if (te - s != 3) die(line_no, "end is on a line of its own");
            if (!nopen) die(line_no, "an end without a block to end");
            nopen--;
            if (owner[nopen]->op == B_IFELSE) owner[nopen]->alt = block_of(inner[nopen]);
            else owner[nopen]->body = block_of(inner[nopen]);
            target = nopen ? inner[nopen - 1] : top;
            continue;
        } else if (is_line(s, te, "else")) {
            if (te - s != 4) die(line_no, "else is on a line of its own");
            if (!nopen || owner[nopen - 1]->op != B_IF) die(line_no, "an else needs an if");
            owner[nopen - 1]->body = block_of(inner[nopen - 1]);
            owner[nopen - 1]->op = B_IFELSE;
            inner[nopen - 1] = target = alloc(sizeof(Vec));
            continue;
        } else {
            const char *q = s;
            int n; Tok *t = tokenize(&q, te, 0, &n);
            if (n && t[0].t == T_WORD && seq(t[0].s, t[0].len, "define", 6)) {
                if (nopen || target->n) die(line_no, "a define goes at the top of a script");
                Custom *c = &customs[ndefine++];
                node = mk(N_DEFINE); node->idx = (int)(c - customs);
                c->define = node;
                cur_define = c;
            } else node = parse_stmt(t, n);
        }
        if (node->k == N_BLOCK && specs[node->op].shape == SH_HAT && (nopen || target->n))
            die(line_no, "a hat block goes at the top of a script");
        node->sid = nsids++;
        vpush(target, node);
        if (node->k == N_BLOCK && specs[node->op].shape == SH_C) {
            if (nopen == 64) die(line_no, "blocks are nested too deeply");
            owner[nopen] = node;
            inner[nopen] = target = alloc(sizeof(Vec));
            nopen++;
        }
    }
    if (nopen) { line_no = owner[nopen - 1]->line; die(line_no, "this block needs an end"); }
    if (have) { cur.blocks = block_of(top); sv[nsv++] = cur; }
    scripts = sv; nscripts = nsv;
}

/* ------------------------------------------------------------ JSON */

static void jstr(Buf *b, const char *s, int n) {
    bput(b, "\"", 1);
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { bput(b, "\\", 1); bput(b, (char *)&c, 1); }
        else if (c == '\n') bs(b, "\\n");
        else if (c == '\t') bs(b, "\\t");
        else if (c < 32) { char h[7] = "\\u00"; h[4] = "0123456789abcdef"[c >> 4]; h[5] = "0123456789abcdef"[c & 15]; bput(b, h, 6); }
        else bput(b, (char *)&c, 1);
    }
    bput(b, "\"", 1);
}
static void jint(Buf *b, i64 v) { char t[40]; bput(b, t, fmt_num((double)v, t)); }

static void jnode(Buf *b, Node *e);
static void jblock(Buf *b, Block *bl) {
    bs(b, "[");
    for (int i = 0; i < bl->n; i++) { if (i) bs(b, ","); jnode(b, bl->xs[i]); }
    bs(b, "]");
}
static void jnode(Buf *b, Node *e) {
    switch (e->k) {
    case N_LIT: bs(b, "{\"lit\":"); jstr(b, e->s, e->len); bs(b, e->quoted ? ",\"quoted\":true}" : "}"); return;
    case N_VAR: case N_PARAM: bs(b, "{\"var\":"); jstr(b, e->s, e->len); bs(b, "}"); return;
    case N_LISTREF: bs(b, "{\"list\":"); jstr(b, e->s, e->len); bs(b, "}"); return;
    case N_EMPTY: bs(b, "null"); return;
    case N_COMMENT: bs(b, "{\"op\":\"comment\",\"text\":"); jstr(b, e->s, e->len); bs(b, "}"); return;
    case N_DEFINE: {
        Custom *c = &customs[e->idx];
        bs(b, "{\"op\":\"define\",\"spec\":"); jstr(b, c->spec, slen(c->spec));
        bs(b, ",\"params\":[");
        for (int i = 0; i < c->nparams; i++) { if (i) bs(b, ","); jstr(b, c->pname[i], c->plen[i]); }
        bs(b, "]}");
        return;
    }
    case N_BLOCK: case N_CALL:
        if (e->k == N_BLOCK) { bs(b, "{\"op\":"); jstr(b, specs[e->op].name, slen(specs[e->op].name)); }
        else { bs(b, "{\"op\":\"call\",\"spec\":"); jstr(b, customs[e->op].spec, slen(customs[e->op].spec)); }
        bs(b, ",\"args\":[");
        for (int i = 0; i < e->nargs; i++) { if (i) bs(b, ","); jnode(b, e->args[i]); }
        bs(b, "]");
        if (e->k == N_BLOCK && (specs[e->op].shape == SH_C || specs[e->op].shape == SH_CE)) { bs(b, ",\"body\":"); jblock(b, &e->body); }
        if (e->k == N_BLOCK && specs[e->op].shape == SH_CE) { bs(b, ",\"else\":"); jblock(b, &e->alt); }
        bs(b, "}");
        return;
    }
}

static void reset(void);

void jratch_json(const char *name, const char *src, int len) {
    reset();
    file_name = name;
    parse(src, len);
    Buf b = {0};
    bs(&b, "{\"scripts\":[");
    for (int i = 0; i < nscripts; i++) {
        if (i) bs(&b, ",");
        bs(&b, "{\"x\":"); jint(&b, scripts[i].x); bs(&b, ",\"y\":"); jint(&b, scripts[i].y);
        bs(&b, ",\"blocks\":"); jblock(&b, &scripts[i].blocks); bs(&b, "}");
    }
    bs(&b, "]}\n");
    bflush(&b);
}

void jratch_specs(void) {
    Buf b = {0};
    bs(&b, "[");
    for (int i = 0; i < NSPECS; i++) {
        if (i) bs(&b, ",\n");
        bs(&b, "{\"op\":"); jstr(&b, specs[i].name, slen(specs[i].name));
        bs(&b, ",\"shape\":"); jstr(&b, shape_names[specs[i].shape], slen(shape_names[specs[i].shape]));
        bs(&b, ",\"cat\":"); jstr(&b, specs[i].cat, slen(specs[i].cat));
        bs(&b, ",\"spec\":"); jstr(&b, specs[i].spec, slen(specs[i].spec));
        bs(&b, "}");
    }
    bs(&b, "]\n");
    bflush(&b);
}

/* ------------------------------------------------------------ running */

static V *locals;            /* the current custom block's inputs */
static V answer;
static const char *in_p, *in_end;

static V eval(Node *e);

static double vfloor(double x) { return __builtin_floor(x); }

static V eval_block(Node *e) {
    Node **a = e->args;
    switch (e->op) {
    case B_ANSWER: return answer;
    case B_ADD: return vnum(num(eval(a[0])) + num(eval(a[1])));
    case B_SUB: return vnum(num(eval(a[0])) - num(eval(a[1])));
    case B_MUL: return vnum(num(eval(a[0])) * num(eval(a[1])));
    case B_DIV: return vnum(num(eval(a[0])) / num(eval(a[1])));
    case B_MOD: {   /* the sign of the divisor, as in Scratch */
        double x = num(eval(a[0])), y = num(eval(a[1]));
        double r = x - y * vfloor(x / y);
        return vnum(r);
    }
    case B_ROUND: return vnum(vfloor(num(eval(a[0])) + 0.5));
    case B_FLOOR: return vnum(vfloor(num(eval(a[0]))));
    case B_CEIL: return vnum(__builtin_ceil(num(eval(a[0]))));
    case B_SQRT: return vnum(__builtin_sqrt(num(eval(a[0]))));
    case B_ABS: { double x = num(eval(a[0])); return vnum(x < 0 ? -x : x); }
    case B_LT: return vbool(compare(eval(a[0]), eval(a[1])) < 0);
    case B_EQ: return vbool(compare(eval(a[0]), eval(a[1])) == 0);
    case B_GT: return vbool(compare(eval(a[0]), eval(a[1])) > 0);
    case B_AND: return vbool(truthy(eval(a[0])) && truthy(eval(a[1])));
    case B_OR: return vbool(truthy(eval(a[0])) || truthy(eval(a[1])));
    case B_NOT: return vbool(!truthy(eval(a[0])));
    case B_JOIN: {
        V x = str(eval(a[0])), y = str(eval(a[1]));
        if (!x.len) return y;
        if (!y.len) return x;
        char *b = alloc((unsigned long)(x.len + y.len));
        mcopy(b, x.s, (unsigned long)x.len); mcopy(b + x.len, y.s, (unsigned long)y.len);
        return vstr(b, x.len + y.len);
    }
    case B_LETTER: {
        double i = vfloor(num(eval(a[0]))); V s = str(eval(a[1]));
        if (i < 1 || i > s.len) return vstr("", 0);
        return vstr(&letters1[(unsigned char)s.s[(int)i - 1]], 1);
    }
    case B_LETTERS: {
        double i = vfloor(num(eval(a[0]))), j = vfloor(num(eval(a[1]))); V s = str(eval(a[2]));
        if (i < 1) i = 1;
        if (j > s.len) j = s.len;
        if (j < i) return vstr("", 0);
        return vstr(s.s + (int)i - 1, (int)(j - i + 1));
    }
    case B_LENGTH: return vnum(str(eval(a[0])).len);
    case B_CONTAINS: {
        V s = str(eval(a[0])), t = str(eval(a[1]));
        for (int i = 0; i + t.len <= s.len; i++) {
            int j = 0; while (j < t.len && lower(s.s[i + j]) == lower(t.s[j])) j++;
            if (j == t.len) return vbool(1);
        }
        return vbool(0);
    }
    case B_LITEM: {
        double i = vfloor(num(eval(a[0]))); List *l = &lists[a[1]->idx];
        if (i < 1 || i > l->n) return vstr("", 0);
        return l->items[(int)i - 1];
    }
    case B_LLEN: return vnum(lists[a[0]->idx].n);
    case B_LHAS: {
        List *l = &lists[a[0]->idx]; V x = eval(a[1]);
        for (int i = 0; i < l->n; i++) if (compare(l->items[i], x) == 0) return vbool(1);
        return vbool(0);
    }
    }
    die(e->line, "this block doesn't report a value");
}

static V eval(Node *e) {
    switch (e->k) {
    case N_LIT: return e->v;
    case N_VAR: return vars[e->idx].val;
    case N_PARAM: return locals[e->idx];
    case N_EMPTY: return vstr("", 0);
    case N_BLOCK: return eval_block(e);
    }
    die(e->line, "this isn't a value");
}

static void list_grow(List *l) {
    if (l->n < l->cap) return;
    int nc = l->cap ? l->cap * 2 : 16;
    V *ni = alloc(sizeof(V) * (unsigned long)nc);
    if (l->n) mcopy(ni, l->items, sizeof(V) * (unsigned long)l->n);
    l->items = ni; l->cap = nc;
}
/* A list item is kept as it is, except that a string is copied if it
 * points into a buffer that changes (it never does: strings are immutable). */

enum { F_SEQ, F_REPEAT, F_UNTIL, F_FOREVER, F_FOR, F_CALL };
typedef struct { int k; Block *b; int i; Node *n; double count, to, step; V *saved; } Frame;
#define NFRAMES (1 << 18)
static Frame frames[NFRAMES];
static int sp;
static int stop_all;

static void push(int k, Block *b, Node *n) {
    if (sp == NFRAMES) die(n ? n->line : 0, "too many blocks running inside each other (a custom block that never stops calling itself?)");
    Frame *f = &frames[sp++];
    f->k = k; f->b = b; f->i = 0; f->n = n;
}

static void exec(Node *s) {
    Node **a = s->args;
    switch (s->k) {
    case N_COMMENT: case N_DEFINE: case N_LIT: case N_VAR: case N_PARAM: case N_EMPTY: case N_LISTREF: return;
    case N_CALL: {
        Custom *c = &customs[s->op];
        if (!c->define) die(s->line, "this block has no define");
        V *args = alloc(sizeof(V) * (unsigned long)(c->nparams + 1));
        for (int i = 0; i < s->nargs; i++) args[i] = eval(a[i]);
        push(F_CALL, 0, s);
        frames[sp - 1].saved = locals;
        locals = args;
        /* the define's script: the blocks under the define */
        for (int i = 0; i < nscripts; i++)
            if (scripts[i].blocks.n && scripts[i].blocks.xs[0] == c->define) {
                push(F_SEQ, &scripts[i].blocks, s);
                frames[sp - 1].i = 1;
                return;
            }
        return;
    }
    case N_BLOCK: break;
    default: return;
    }
    switch (s->op) {
    case B_WHEN_RUN: return;
    case B_SAY: {
        V v = str(eval(a[0]));
        bput(&out, v.s, v.len); bput(&out, "\n", 1);
        if (out.n > 1 << 16) bflush(&out);
        return;
    }
    case B_ASK: {
        const char *p = in_p;
        while (in_p < in_end && *in_p != '\n') in_p++;
        const char *e = in_p;
        if (e > p && e[-1] == '\r') e--;
        answer = vstr(p, (int)(e - p));
        if (in_p < in_end) in_p++;
        return;
    }
    case B_SET: vars[a[0]->idx].val = eval(a[1]); return;
    case B_CHANGE: { Var *v = &vars[a[0]->idx]; v->val = vnum(num(v->val) + num(eval(a[1]))); return; }
    case B_IF: if (truthy(eval(a[0]))) push(F_SEQ, &s->body, s); return;
    case B_IFELSE: push(F_SEQ, truthy(eval(a[0])) ? &s->body : &s->alt, s); return;
    case B_REPEAT: push(F_REPEAT, &s->body, s); frames[sp - 1].count = vfloor(num(eval(a[0])) + 0.5); return;
    case B_UNTIL: push(F_UNTIL, &s->body, s); return;
    case B_FOREVER: push(F_FOREVER, &s->body, s); return;
    case B_FOR: {
        double from = num(eval(a[1])), to = num(eval(a[2]));
        push(F_FOR, &s->body, s);
        Frame *f = &frames[sp - 1];
        f->count = from; f->to = to; f->step = from <= to ? 1 : -1;
        return;
    }
    case B_STOP:
        /* back out to the custom block that's running, or out of the script */
        while (sp > 0) {
            Frame *f = &frames[--sp];
            if (f->k == F_CALL) { locals = f->saved; return; }
        }
        return;
    case B_STOPALL: stop_all = 1; sp = 0; return;
    case B_LADD: { List *l = &lists[a[1]->idx]; V x = eval(a[0]); list_grow(l); l->items[l->n++] = x; return; }
    case B_LDEL: {
        List *l = &lists[a[1]->idx]; double i = vfloor(num(eval(a[0])));
        if (i < 1 || i > l->n) return;
        for (int j = (int)i - 1; j + 1 < l->n; j++) l->items[j] = l->items[j + 1];
        l->n--;
        return;
    }
    case B_LDELALL: lists[a[0]->idx].n = 0; return;
    case B_LINS: {
        List *l = &lists[a[2]->idx]; V x = eval(a[0]); double i = vfloor(num(eval(a[1])));
        if (i < 1 || i > l->n + 1) return;
        list_grow(l);
        for (int j = l->n; j > (int)i - 1; j--) l->items[j] = l->items[j - 1];
        l->items[(int)i - 1] = x; l->n++;
        return;
    }
    case B_LREP: {
        List *l = &lists[a[1]->idx]; double i = vfloor(num(eval(a[0])));
        V x = eval(a[2]);
        if (i < 1 || i > l->n) return;
        l->items[(int)i - 1] = x;
        return;
    }
    }
    die(s->line, "this block can't go in a stack");
}

/* Running, a block at a time, so the editor can step through a program.
 * jratch_start parses the program; each jratch_step(n) then runs n blocks
 * (not counting comments) and stops before the next one, which it returns
 * (its sid), or -1 once every `when run` script has finished. */
static int next_script;      /* the next script to look at for a `when run` */
static Node *current;        /* the block running, or about to */

void jratch_start(const char *name, const char *src, int len) {
    reset();
    file_name = name;
    const char *in; int inlen;
    plat_input(&in, &inlen);
    in_p = in; in_end = in + inlen;
    answer = vstr("", 0);
    parse(src, len);
}

int jratch_step(int n) {
    while (!stop_all) {
        if (sp == 0) {   /* start the next `when run` script, if there is one */
            while (next_script < nscripts) {
                Block *b = &scripts[next_script++].blocks;
                if (b->n && b->xs[0]->k == N_BLOCK && b->xs[0]->op == B_WHEN_RUN) { locals = 0; push(F_SEQ, b, 0); break; }
            }
            if (sp == 0) break;
        }
        Frame *f = &frames[sp - 1];
        switch (f->k) {
        case F_SEQ: {
            if (f->i >= f->b->n) { sp--; break; }
            Node *s = f->b->xs[f->i];
            if (s->k != N_COMMENT) {
                current = s;
                if (n == 0) { bflush(&out); return s->sid; }
                n--;
            }
            f->i++;
            exec(s);
            break;
        }
        case F_REPEAT:
            if (f->count-- >= 1) push(F_SEQ, f->b, f->n); else sp--;
            break;
        case F_UNTIL:
            current = f->n;
            if (truthy(eval(f->n->args[0]))) sp--; else push(F_SEQ, f->b, f->n);
            break;
        case F_FOREVER:
            push(F_SEQ, f->b, f->n);
            break;
        case F_FOR:
            if (f->step > 0 ? f->count > f->to : f->count < f->to) { sp--; break; }
            vars[f->n->args[0]->idx].val = vnum(f->count);
            f->count += f->step;
            push(F_SEQ, f->b, f->n);
            break;
        case F_CALL:
            locals = f->saved;
            sp--;
            break;
        }
    }
    current = 0;
    bflush(&out);
    return -1;
}

void jratch_run(const char *name, const char *src, int len) {
    jratch_start(name, src, len);
    while (jratch_step(1 << 30) >= 0) {}
}

int jratch_current(void) { return current ? current->sid : -1; }

/* The variables, lists and the running custom block's inputs, as JSON, for
 * the editor to show. Long values are cut short. */
static void jval(Buf *b, V v) {
    v = str(v);
    if (v.len > 300) { Buf t = {0}; bput(&t, v.s, 300); bs(&t, "\xe2\x80\xa6"); jstr(b, t.b, t.n); }
    else jstr(b, v.s, v.len);
}
void jratch_state(void) {
    Buf b = {0};
    bs(&b, "{\"vars\":[");
    for (int i = 0; i < nvars; i++) {
        if (i) bs(&b, ",");
        bs(&b, "["); jstr(&b, vars[i].s, vars[i].len); bs(&b, ","); jval(&b, vars[i].val); bs(&b, "]");
    }
    bs(&b, "],\"lists\":[");
    for (int i = 0; i < nlists; i++) {
        List *l = &lists[i];
        if (i) bs(&b, ",");
        bs(&b, "["); jstr(&b, l->s, l->len); bs(&b, ","); jint(&b, l->n); bs(&b, ",[");
        for (int j = 0; j < l->n && j < 100; j++) { if (j) bs(&b, ","); jval(&b, l->items[j]); }
        bs(&b, "]]");
    }
    bs(&b, "],\"answer\":"); jval(&b, answer);
    bs(&b, ",\"inputs\":[");
    for (int i = sp - 1; i >= 0; i--)
        if (frames[i].k == F_CALL) {
            Custom *c = &customs[frames[i].n->op];
            for (int j = 0; j < c->nparams; j++) {
                if (j) bs(&b, ",");
                bs(&b, "["); jstr(&b, c->pname[j], c->plen[j]); bs(&b, ","); jval(&b, locals[j]); bs(&b, "]");
            }
            break;
        }
    bs(&b, "]}\n");
    bflush(&b);
}

/* The editor calls in many times, so start each time afresh. */
static void reset(void) {
    used = 0; nvars = 0; nlists = 0; ncustoms = 0; nscripts = 0; scripts = 0;
    cur_define = 0; stop_all = 0; sp = 0; locals = 0;
    nsids = 0; next_script = 0; current = 0;
    out = (Buf){0};
    for (int i = 0; i < 1024; i++) lists[i] = (List){0};
}
