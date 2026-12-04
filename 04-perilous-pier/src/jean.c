/* Jean (Jordan's Lean): compiles a LaTeX paper to a Lean 4 file.
 *
 * Freestanding C: no libc. Memory comes from a bump arena that is never freed,
 * and the only contact with the outside world is through jean.h.
 *
 * jeanc reads only a few parts of the paper and ignores the prose:
 *
 *   \JeanRelation{\r}{..}, \JeanFunction{\f}{..}   notation that names Lean defs
 *   \newcommand{\x}{body}                         expanded inside maths
 *   definition environments                       maths with \defeq or \defiff
 *   lemma, theorem, corollary                     one display: the statement,
 *     followed by a proof environment            whose step macros are tactics
 *   fact environments                             results from the Jean prelude
 *   \Verify{e}                                    a checked equation
 *   the answer environment                        evaluated on the input
 *   \JeanCite{part1}                              another paper, imported
 *   \Apply{lem:x}{i = j}                          the lemma, with i := j
 *
 * Each paper is a Lean module: part2.tex becomes Part2.lean, namespace Part2,
 * importing the prelude (Jean) and every paper it cites. A cited paper's
 * notation and labels are read from its source, through plat_read.
 *
 * Maths is parsed by recursive descent straight into Lean source text. Every
 * compound expression is parenthesised, so precedence never has to be
 * reconstructed on the Lean side.
 */
#include <stdarg.h>
#include "jean.h"
#include "prelude.h"   /* prelude_lean[], prelude_lean_len: src/prelude.lean */

/* ------------------------------------------------------------------ memory */

static char arena[64u << 20];
static unsigned long arena_used;

static _Noreturn void die(int pos, const char *fmt, ...);

static void *alloc(int n) {
    unsigned long a = (arena_used + 7) & ~7ul;
    if (a + (unsigned long)n > sizeof arena) die(-1, "out of memory");
    arena_used = a + (unsigned long)n;
    return arena + a;
}

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void copy(char *d, const char *s, int n) { for (int i = 0; i < n; i++) d[i] = s[i]; }
static int eqn(const char *a, int n, const char *b) {   /* a[0..n) == the C string b? */
    int i = 0;
    for (; i < n; i++) if (a[i] != b[i]) return 0;
    return b[i] == 0;
}

/* A growable string. */
typedef struct { char *p; int n, cap; } Buf;

static void put(Buf *b, const char *s, int n) {
    if (b->n + n + 1 > b->cap) {
        int cap = b->cap ? b->cap : 256;
        while (b->n + n + 1 > cap) cap *= 2;
        char *p = alloc(cap);
        if (b->n) copy(p, b->p, b->n);
        b->p = p; b->cap = cap;
    }
    copy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, slen(s)); }
static void putc_(Buf *b, char c) { put(b, &c, 1); }
static void putint(Buf *b, int v) {
    char t[16]; int n = 0;
    if (v < 0) { putc_(b, '-'); v = -v; }
    do t[n++] = (char)('0' + v % 10); while (v /= 10);
    while (n) putc_(b, t[--n]);
}

/* printf into a Buf: %s, %d, %c, and %S for a (pointer, length) pair. */
static void vbprintf(Buf *b, const char *f, va_list ap) {
    for (; *f; f++) {
        if (*f != '%') { putc_(b, *f); continue; }
        switch (*++f) {
        case 's': puts_(b, va_arg(ap, const char *)); break;
        case 'd': putint(b, va_arg(ap, int)); break;
        case 'c': putc_(b, (char)va_arg(ap, int)); break;
        case 'S': { const char *s = va_arg(ap, const char *); put(b, s, va_arg(ap, int)); break; }
        default: putc_(b, *f);
        }
    }
}
static char *fmt(const char *f, ...) {
    Buf b = {0};
    va_list ap; va_start(ap, f); vbprintf(&b, f, ap); va_end(ap);
    if (!b.p) puts_(&b, "");
    return b.p;
}

/* ------------------------------------------------------------------ source */

static const char *file;       /* for error messages */
static char *src;              /* the paper, with comments blanked out */
static int srclen;

static int line_of(int pos) {
    int line = 1;
    for (int i = 0; i < pos && i < srclen; i++) if (src[i] == '\n') line++;
    return line;
}

static _Noreturn void die(int pos, const char *f, ...) {
    Buf b = {0};
    if (pos >= 0) { puts_(&b, file); putc_(&b, ':'); putint(&b, line_of(pos)); puts_(&b, ": "); }
    else { puts_(&b, file); puts_(&b, ": "); }
    va_list ap; va_start(ap, f); vbprintf(&b, f, ap); va_end(ap);
    putc_(&b, '\n');
    plat_err(b.p, b.n);
    plat_fail();
}

static int is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static int skip_space(int p, int end) { while (p < end && is_space(src[p])) p++; return p; }

/* A control sequence at p (src[p] == '\\'): its name is [*ns, *ns + *nn). */
static int read_cs(int p, int *ns, int *nn) {
    int q = p + 1;
    if (q < srclen && is_letter(src[q])) { while (q < srclen && is_letter(src[q])) q++; }
    else if (q < srclen) q++;
    *ns = p + 1; *nn = q - (p + 1);
    return q;
}

/* A {group} starting at p (after spaces). Its contents are [*a, *b). */
static int read_group(int p, int end, int *a, int *b) {
    p = skip_space(p, end);
    if (p >= end || src[p] != '{') die(p, "expected {");
    int depth = 0, q = p;
    for (; q < end; q++) {
        if (src[q] == '\\') { q++; continue; }
        if (src[q] == '{') depth++;
        else if (src[q] == '}' && --depth == 0) break;
    }
    if (q >= end) die(p, "unclosed {");
    *a = p + 1; *b = q;
    return q + 1;
}

/* Skip an optional [argument]. */
static int skip_opt(int p, int end) {
    int q = skip_space(p, end);
    if (q >= end || src[q] != '[') return p;
    int depth = 0;
    for (; q < end; q++) {
        if (src[q] == '\\') { q++; continue; }
        if (src[q] == '{') depth++;
        else if (src[q] == '}') depth--;
        else if (src[q] == ']' && depth == 0) return q + 1;
    }
    die(p, "unclosed [");
}

/* The name of a group that is a single control sequence, e.g. {\cost}. */
static int group_cs(int p, int end, int *ns, int *nn) {
    int a, b;
    p = skip_space(p, end);
    if (p < end && src[p] == '\\') return read_cs(p, ns, nn);
    p = read_group(p, end, &a, &b);
    a = skip_space(a, b);
    if (a >= b || src[a] != '\\') die(a, "expected a command name, like {\\cost}");
    int q = read_cs(a, ns, nn);
    if (skip_space(q, b) != b) die(q, "expected only a command name");
    return p;
}

/* ----------------------------------------------------------------- symbols */

enum { SYM_MACRO, SYM_REL, SYM_FUN };
typedef struct { const char *name; int len; int kind; int a, b; const char *src; int cited; } Sym;   /* a, b: macro body in src */
static Sym syms[512];
static int nsyms;

static Sym *lookup(const char *name, int len) {
    for (int i = 0; i < nsyms; i++)
        if (syms[i].len == len) {
            int j = 0;
            while (j < len && syms[i].name[j] == name[j]) j++;
            if (j == len) return &syms[i];
        }
    return 0;
}

static int citing;   /* reading a cited paper? */

static void define(int pos, int ns, int nn, int kind, int a, int b) {
    Sym *old = lookup(src + ns, nn);
    if (old && old->cited && !citing && old->kind == kind && kind != SYM_MACRO) return;   /* restated notation */
    if (old && old->cited && kind == SYM_MACRO) { old->a = a; old->b = b; old->src = src; old->cited = citing; return; }
    if (old) die(pos, "\\%S is defined twice", src + ns, nn);
    if (nsyms == 512) die(pos, "too many definitions");
    syms[nsyms++] = (Sym){ src + ns, nn, kind, a, b, src, citing };
}

/* Labels: what each \label names in Lean, for \Follows. */
typedef struct { const char *label; char *names; int pos; int thm; } Label;   /* thm: names one theorem */
static Label labels[512];
static int nlabels;

static char *module;       /* this paper's Lean module and namespace: Part1 */
static const char *label_prefix = "";   /* "part1:" while reading a cited paper */

static Label *find_label(const char *s, int n) {
    for (int i = 0; i < nlabels; i++) if (eqn(s, n, labels[i].label)) return &labels[i];
    return 0;
}
/* A reference in the paper being read: inside a cited paper, its own labels
 * carry its prefix. */
static Label *find_ref(const char *s, int n) {
    if (!*label_prefix) return find_label(s, n);
    char *full = fmt("%s%S", label_prefix, s, n);
    return find_label(full, slen(full));
}

/* ----------------------------------------------------------------- output */

static Buf imports;        /* import lines for the cited papers */
static Buf cites;          /* their file names, for the driver: " part1" */
static Buf opens;          /* and their namespaces */
static Buf body;           /* the paper's Lean, inside its namespace */
static Buf theorems;       /* names for the external checkers */
static Buf answer;         /* the #eval */

static char *ident(const char *s, int n) { return fmt("«%S»", s, n); }

/* ------------------------------------------------------------ maths tokens */

enum { T_EOF, T_CS, T_CH, T_NUM };
typedef struct { int kind; const char *s; int n; int pos; } Tok;
static Tok toks[1 << 16];
static int ntoks, tp;
static int layout_ok;      /* skip & and \\ (line breaks in a display)? */
static int mid_is_sep;     /* inside < e \mid k < n >, where \mid is a separator */

static int is_spacing(const char *s, int n) {
    static const char *skip[] = { ",", ";", ":", "!", " ", "left", "right", "big", "Big", "bigg",
        "Bigg", "bigl", "bigr", "Bigl", "Bigr", "displaystyle", "nonumber", "notag", "allowbreak", 0 };
    for (int i = 0; skip[i]; i++) if (eqn(s, n, skip[i])) return 1;
    return 0;
}

static void push_tok(int kind, const char *s, int n, int pos) {
    if (ntoks >= (int)(sizeof toks / sizeof *toks) - 1) die(pos, "formula too long");
    toks[ntoks++] = (Tok){ kind, s, n, pos };
}

/* Tokenise src[a, b), expanding \newcommand macros. */
static void tokenize(int a, int b, int depth, int at) {
    if (depth > 32) die(at, "macros expand too deeply");
    int p = a;
    while (p < b) {
        char c = src[p];
        if (is_space(c) || c == '~') { p++; continue; }
        if (c == '\\') {
            int ns, nn, q = read_cs(p, &ns, &nn);
            if (q > b) q = b, nn = b - ns;
            if (is_spacing(src + ns, nn)) { p = q; continue; }
            Sym *m = lookup(src + ns, nn);
            if (m && m->kind == SYM_MACRO) {
                char *saved = src; src = (char *)m->src;
                tokenize(m->a, m->b, depth + 1, depth ? at : p);
                src = saved; p = q; continue;
            }
            push_tok(T_CS, src + ns, nn, depth ? at : p);
            p = q;
            continue;
        }
        if (is_digit(c)) {
            int q = p;
            while (q < b && is_digit(src[q])) q++;
            push_tok(T_NUM, src + p, q - p, depth ? at : p);
            p = q;
            continue;
        }
        push_tok(T_CH, src + p, 1, depth ? at : p);
        p++;
    }
}

static void start_math(int a, int b) {
    ntoks = 0; tp = 0; layout_ok = 1;
    tokenize(a, b, 0, a);
    push_tok(T_EOF, "", 0, b);
}

static int is_cs(Tok *t, const char *name) { return t->kind == T_CS && eqn(t->s, t->n, name); }
static int is_ch(Tok *t, char c) { return t->kind == T_CH && t->s[0] == c; }

/* Line breaks and alignment in a long display: & and \\ outside cases, and
 * \begin{aligned} ... \end{aligned}. */
static int is_env_tok(int i, const char *which, const char *env) {
    if (!is_cs(&toks[i], which) || !is_ch(&toks[i + 1], '{')) return 0;
    int n = slen(env);
    for (int k = 0; k < n; k++) if (!is_ch(&toks[i + 2 + k], env[k])) return 0;
    return is_ch(&toks[i + 2 + n], '}') ? 3 + n : 0;
}
static Tok *peek(void) {
    for (;;) {
        if (!layout_ok) break;
        Tok *t = &toks[tp];
        int n;
        if (is_ch(t, '&') || is_cs(t, "\\")) {   /* and indentation after it */
            tp++;
            while (is_cs(&toks[tp], "quad") || is_cs(&toks[tp], "qquad")) tp++;
            continue;
        }
        if ((n = is_env_tok(tp, "begin", "aligned")) || (n = is_env_tok(tp, "end", "aligned")) ||
            (n = is_env_tok(tp, "begin", "gathered")) || (n = is_env_tok(tp, "end", "gathered"))) { tp += n; continue; }
        break;
    }
    return &toks[tp];
}
static Tok *next(void) { Tok *t = peek(); if (t->kind != T_EOF) tp++; return t; }

static const char *show(Tok *t) {
    if (t->kind == T_EOF) return "the end of the formula";
    if (t->kind == T_CS) return fmt("\\%S", t->s, t->n);
    return fmt("'%S'", t->s, t->n);
}
static void expect_ch(char c) {
    Tok *t = next();
    if (!is_ch(t, c)) die(t->pos, "expected '%c' but found %s", c, show(t));
}
static void expect_cs(const char *name) {
    Tok *t = next();
    if (!is_cs(t, name)) die(t->pos, "expected \\%s but found %s", name, show(t));
}

/* ------------------------------------------------------------------ maths */

static char *parse_expr(void);
static char *parse_add(void);
static char *parse_mul(void);
static char *parse_post(void);

/* A variable: a letter, possibly with primes, or a Greek letter. */
static const char *greek[] = { "alpha", "α", "beta", "β", "gamma", "γ", "delta", "δ", "epsilon", "ε",
    "lambda", "λ", "mu", "μ", "pi", "π", "rho", "ρ", "sigma", "σ", "tau", "τ", "phi", "φ", "omega", "ω", 0 };

static int at_var(void) {
    Tok *t = peek();
    if (t->kind == T_CH && is_letter(t->s[0])) return 1;
    if (t->kind == T_CS) for (int i = 0; greek[i]; i += 2) if (eqn(t->s, t->n, greek[i])) return 1;
    return 0;
}
static char *parse_var(void) {
    Tok *t = next();
    Buf b = {0};
    if (t->kind == T_CH && is_letter(t->s[0])) putc_(&b, t->s[0]);
    else if (t->kind == T_CS) {
        for (int i = 0; greek[i]; i += 2) if (eqn(t->s, t->n, greek[i])) { puts_(&b, greek[i + 1]); break; }
        if (!b.n) die(t->pos, "expected a variable but found %s", show(t));
    } else die(t->pos, "expected a variable but found %s", show(t));
    while (is_ch(&toks[tp], '\'')) { tp++; putc_(&b, '\''); }
    return fmt("«%s»", b.p);
}

/* A type: \N, \Sigma (characters), or T^* (lists of T). */
static char *parse_type(void) {
    Tok *t = next();
    char *ty;
    if (is_cs(t, "N")) ty = "Nat";
    else if (is_cs(t, "Sigma")) ty = "Char";
    else die(t->pos, "expected a type (\\N or \\Sigma) but found %s", show(t));
    while (is_ch(peek(), '^')) {
        next();
        if (is_ch(peek(), '{')) { next(); expect_ch('*'); expect_ch('}'); }
        else expect_ch('*');
        ty = fmt("(Array %s)", ty);
    }
    return ty;
}

/* The raw characters of a {group} of maths tokens, e.g. \texttt{rgb}. */
static char *raw_group(void) {
    expect_ch('{');
    Buf b = {0};
    int depth = 0;
    for (;;) {
        Tok *t = &toks[tp];
        if (t->kind == T_EOF) die(t->pos, "unclosed {");
        tp++;
        if (is_ch(t, '{')) depth++;
        if (is_ch(t, '}') && depth-- == 0) break;
        if (t->kind == T_CS) {   /* \_ \# \{ ... stand for the character itself */
            if (t->n == 1) putc_(&b, t->s[0]);
            else if (eqn(t->s, t->n, "textbackslash")) putc_(&b, '\\');
            else die(t->pos, "unexpected \\%S in text", t->s, t->n);
        } else put(&b, t->s, t->n);
    }
    if (!b.p) puts_(&b, "");
    return b.p;
}

static char *lean_char(char c) {
    if (c == '\'' || c == '\\') return fmt("'\\%c'", c);
    return fmt("'%c'", c);
}
static char *lean_string(const char *s, int n) {
    Buf b = {0};
    putc_(&b, '"');
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (c == '"' || c == '\\') { putc_(&b, '\\'); putc_(&b, c); }
        else if (c == '\n') puts_(&b, "\\n");
        else if (c == '\t') puts_(&b, "\\t");
        else if (c == '\r') continue;
        else putc_(&b, c);
    }
    putc_(&b, '"');
    return b.p;
}

/* \forall x, y \in T.  \forall i < n.  \exists w \in T.  ... then the body. */
static char *parse_quant(int forall) {
    char *vars[16]; int nv = 0;
    do {
        if (nv == 16) die(peek()->pos, "too many variables");
        vars[nv++] = parse_var();
    } while (is_ch(peek(), ',') && (next(), 1));
    Tok *t = peek();
    char *type = 0, *rel = 0, *bound = 0;
    if (is_cs(t, "in")) { next(); type = parse_type(); }
    else if (is_ch(t, '<')) { next(); rel = "<"; bound = parse_add(); }
    else if (is_ch(t, '>')) { next(); rel = ">"; bound = parse_add(); }
    else if (is_cs(t, "le") || is_cs(t, "leq")) { next(); rel = "≤"; bound = parse_add(); }
    else if (is_cs(t, "ge") || is_cs(t, "geq")) { next(); rel = "≥"; bound = parse_add(); }
    expect_ch('.');
    char *e = parse_expr();
    for (int i = nv - 1; i >= 0; i--) {
        if (type) e = fmt("(%s %s : %s, %s)", forall ? "∀" : "∃", vars[i], type, e);
        else if (rel) e = forall ? fmt("(∀ %s, %s %s %s → %s)", vars[i], vars[i], rel, bound, e)
                                 : fmt("(∃ %s, %s %s %s ∧ %s)", vars[i], vars[i], rel, bound, e);
        else e = fmt("(%s %s, %s)", forall ? "∀" : "∃", vars[i], e);
    }
    return e;
}

/* \min\{ x \in [a, b] \mid P \}, \min\{ x < n \mid P \}: the Jean prelude's
 * bounded minimum, Jean.least lo hi P = the least x in [lo, hi) with P x. */
static char *parse_min(void) {
    expect_cs("{");
    char *v = parse_var();
    char *lo, *hi;
    Tok *t = next();
    if (is_cs(t, "in")) {
        expect_ch('[');
        lo = parse_add();
        expect_ch(',');
        hi = fmt("(%s + 1)", parse_add());
        expect_ch(']');
    } else if (is_ch(t, '<')) { lo = "0"; hi = parse_add(); }
    else if (is_cs(t, "le") || is_cs(t, "leq")) { lo = "0"; hi = fmt("(%s + 1)", parse_add()); }
    else die(t->pos, "expected \\in [a, b] or < n after the variable of \\min");
    expect_cs("mid");
    char *p = parse_expr();
    expect_cs("}");
    return fmt("(Jean.least %s %s (fun %s => %s))", lo, hi, v, p);
}

/* \begin{cases} v & \text{if } c \\ ... \\ w & \text{otherwise} \end{cases} */
static char *parse_cases(void) {
    char *vals[16], *conds[16]; int n = 0, otherwise = 0;
    int saved = layout_ok;
    layout_ok = 0;
    while (!otherwise) {
        if (n == 16) die(peek()->pos, "too many cases");
        vals[n] = parse_expr();      /* layout_ok is 0: & and \\ end the row's parts */
        expect_ch('&');
        expect_cs("text");
        char *word = raw_group();
        if (eqn(word, slen(word), "if") || eqn(word, slen(word), "if ")) {
            conds[n] = parse_expr();
        } else if (eqn(word, slen(word), "otherwise")) { conds[n] = 0; otherwise = 1; }
        else die(toks[tp - 1].pos, "a case must say \\text{if } or \\text{otherwise}");
        n++;
        while (is_ch(&toks[tp], ',') || is_ch(&toks[tp], '.')) tp++;
        if (is_cs(&toks[tp], "\\")) tp++;
        else if (!otherwise) die(toks[tp].pos, "expected \\\\ and another case");
    }
    if (!is_env_tok(tp, "end", "cases")) die(toks[tp].pos, "expected \\end{cases} after \\text{otherwise}");
    tp += is_env_tok(tp, "end", "cases");
    layout_ok = saved;
    char *e = vals[n - 1];
    for (int i = n - 2; i >= 0; i--) e = fmt("(if %s then %s else %s)", conds[i], vals[i], e);
    return e;
}

static char *parse_atom(void) {
    Tok *t = peek();
    if (t->kind == T_NUM) { next(); return fmt("%S", t->s, t->n); }
    if (at_var()) return parse_var();
    if (is_ch(t, '(')) {
        next();
        char *e = parse_expr();
        expect_ch(')');
        return e;
    }
    if (is_ch(t, '|')) {
        next();
        char *e = parse_expr();
        expect_ch('|');
        return fmt("(Array.size %s)", e);
    }
    if (t->kind != T_CS) die(t->pos, "unexpected %s", show(t));
    next();
    if (is_cs(t, "forall")) return parse_quant(1);
    if (is_cs(t, "exists")) return parse_quant(0);
    if (is_cs(t, "min")) return parse_min();
    if (is_cs(t, "Input")) return "(Jean.lines jeanInput)";
    if (is_cs(t, "texttt")) {
        char *s = raw_group();
        int n = slen(s);
        return n == 1 ? lean_char(s[0]) : fmt("(Jean.str %s)", lean_string(s, n));
    }
    if (is_cs(t, "sum")) {
        expect_ch('_');
        expect_ch('{');
        char *v = parse_var();
        expect_cs("in");
        char *set = parse_expr();
        expect_ch('}');
        char *e = parse_mul();
        return fmt("(List.sum (List.map (fun %s => %s) %s))", v, e, set);
    }
    if (is_cs(t, "Concat")) {       /* \Concat_{x \in S} e: arrays one after another */
        expect_ch('_');
        expect_ch('{');
        char *v = parse_var();
        expect_cs("in");
        char *set = parse_expr();
        expect_ch('}');
        char *e = parse_post();
        return fmt("(Jean.concat (List.map (fun %s => %s) %s))", v, e, set);
    }
    if (is_cs(t, "lfloor")) {       /* \lfloor a / b \rfloor */
        char *num = parse_add();
        expect_ch('/');
        char *den = parse_add();
        expect_cs("rfloor");
        return fmt("(%s / %s)", num, den);
    }
    if (is_cs(t, "langle")) {
        int saved = mid_is_sep;
        mid_is_sep = 1;              /* here \mid separates, rather than meaning "divides" */
        char *e = parse_expr();
        mid_is_sep = saved;
        expect_cs("mid");
        char *v = parse_var();
        expect_ch('<');
        char *n = parse_add();
        expect_cs("rangle");
        return fmt("(Jean.tabulate %s (fun %s => %s))", n, v, e);
    }
    if (is_cs(t, "begin")) {
        tp--;
        if (is_env_tok(tp, "begin", "cases")) { tp += is_env_tok(tp, "begin", "cases"); return parse_cases(); }
        die(t->pos, "only \\begin{cases} and \\begin{aligned} can appear in a formula");
    }
    Sym *s = lookup(t->s, t->n);
    if (s && s->kind == SYM_FUN) {
        expect_ch('(');
        Buf b = {0};
        puts_(&b, "(");
        puts_(&b, ident(s->name, s->len));
        if (!is_ch(peek(), ')')) {
            do { putc_(&b, ' '); puts_(&b, parse_expr()); } while (is_ch(peek(), ',') && (next(), 1));
        }
        expect_ch(')');
        puts_(&b, ")");
        return b.p;
    }
    if (s && s->kind == SYM_REL) die(t->pos, "\\%S is a relation: write it between two things, like a \\%S b", t->s, t->n, t->s, t->n);
    die(t->pos, "unknown notation \\%S (declare it with \\JeanFunction, \\JeanRelation or \\newcommand)", t->s, t->n);
}

/* s_i, s_{e}: the character at a position. */
static char *parse_post(void) {
    char *a = parse_atom();
    while (is_ch(&toks[tp], '_')) {
        tp++;
        char *i;
        if (is_ch(peek(), '{')) { next(); i = parse_expr(); expect_ch('}'); }
        else if (peek()->kind == T_NUM) { Tok *t = next(); i = fmt("%S", t->s, t->n); }
        else i = parse_var();
        a = fmt("(Jean.nth %s %s)", a, i);
    }
    return a;
}

static char *parse_mul(void) {
    char *l = parse_post();
    for (;;) {
        Tok *t = peek();
        if (is_cs(t, "cdot") || is_cs(t, "times")) { next(); l = fmt("(%s * %s)", l, parse_post()); }
        else if (is_cs(t, "bmod")) { next(); l = fmt("(%s %% %s)", l, parse_post()); }
        else return l;
    }
}

static char *parse_add(void) {
    char *l = parse_mul();
    for (;;) {
        Tok *t = peek();
        if (is_ch(t, '+')) { next(); l = fmt("(%s + %s)", l, parse_mul()); }
        else if (is_ch(t, '-')) { next(); l = fmt("(%s - %s)", l, parse_mul()); }
        else if (is_cs(t, "cat")) { next(); l = fmt("(%s ++ %s)", l, parse_mul()); }
        else return l;
    }
}

/* Relations, which may chain: a < b \le c means a < b and b \le c. */
static int is_rel(Tok *t) {
    if (is_ch(t, '=') || is_ch(t, '<') || is_ch(t, '>')) return 1;
    if (mid_is_sep && is_cs(t, "mid")) return 0;
    static const char *rels[] = { "ne", "neq", "le", "leq", "ge", "geq", "equiv", "mid", "in", "notin", 0 };
    if (t->kind == T_CS) {
        for (int i = 0; rels[i]; i++) if (eqn(t->s, t->n, rels[i])) return 1;
        Sym *s = lookup(t->s, t->n);
        if (s && s->kind == SYM_REL) return 1;
    }
    return 0;
}

static char *parse_rel(void) {
    char *l = parse_add(), *all = 0;
    while (is_rel(peek())) {
        Tok *t = next();
        char *r = parse_add(), *c;
        if (is_ch(t, '=')) c = fmt("(%s = %s)", l, r);
        else if (is_ch(t, '<')) c = fmt("(%s < %s)", l, r);
        else if (is_ch(t, '>')) c = fmt("(%s > %s)", l, r);
        else if (is_cs(t, "ne") || is_cs(t, "neq")) c = fmt("(%s ≠ %s)", l, r);
        else if (is_cs(t, "le") || is_cs(t, "leq")) c = fmt("(%s ≤ %s)", l, r);
        else if (is_cs(t, "ge") || is_cs(t, "geq")) c = fmt("(%s ≥ %s)", l, r);
        else if (is_cs(t, "mid")) c = fmt("(%s %% %s = 0)", r, l);
        else if (is_cs(t, "in")) c = fmt("(%s ∈ %s)", l, r);
        else if (is_cs(t, "notin")) c = fmt("(%s ∉ %s)", l, r);
        else if (is_cs(t, "equiv")) {
            expect_cs("pmod");
            char *m;
            if (is_ch(peek(), '{')) { next(); m = parse_expr(); expect_ch('}'); }
            else m = parse_atom();
            c = fmt("(%s %% %s = %s %% %s)", l, m, r, m);
        } else {
            Sym *s = lookup(t->s, t->n);
            c = fmt("(%s %s %s)", ident(s->name, s->len), l, r);
        }
        all = all ? fmt("(%s ∧ %s)", all, c) : c;
        l = r;
    }
    return all ? all : l;
}

static char *parse_not(void) {
    Tok *t = peek();
    if (is_cs(t, "lnot") || is_cs(t, "neg")) { next(); return fmt("(¬ %s)", parse_not()); }
    return parse_rel();
}
static char *parse_and(void) {
    char *l = parse_not();
    while (is_cs(peek(), "land") || is_cs(peek(), "wedge")) { next(); l = fmt("(%s ∧ %s)", l, parse_not()); }
    return l;
}
static char *parse_or(void) {
    char *l = parse_and();
    while (is_cs(peek(), "lor") || is_cs(peek(), "vee")) { next(); l = fmt("(%s ∨ %s)", l, parse_and()); }
    return l;
}
static char *parse_imp(void) {
    char *l = parse_or();
    Tok *t = peek();
    if (is_cs(t, "implies") || is_cs(t, "Rightarrow") || is_cs(t, "Longrightarrow")) {
        next();
        return fmt("(%s → %s)", l, parse_imp());
    }
    return l;
}
static char *parse_expr(void) {
    char *l = parse_imp();
    Tok *t = peek();
    if (is_cs(t, "iff") || is_cs(t, "Leftrightarrow") || is_cs(t, "Longleftrightarrow")) {
        next();
        return fmt("(%s ↔ %s)", l, parse_imp());
    }
    return l;
}

/* Allow a final full stop or comma, then require the end. */
static void end_math(void) {
    while (is_ch(peek(), '.') || is_ch(peek(), ',')) next();
    Tok *t = peek();
    if (t->kind != T_EOF) die(t->pos, "unexpected %s", show(t));
}

/* ----------------------------------------------------------- maths chunks */

/* Find the maths in src[a, b): $...$, \(...\) and \[...\]. */
typedef struct { int a, b, display; } Chunk;
static int find_math(int a, int b, Chunk *out, int max) {
    int n = 0;
    for (int p = a; p < b; p++) {
        int s, e, disp;
        if (src[p] == '\\' && p + 1 < b && (src[p + 1] == '[' || src[p + 1] == '(')) {
            char close = src[p + 1] == '[' ? ']' : ')';
            disp = close == ']';
            s = p + 2;
            for (e = s; e + 1 < b && !(src[e] == '\\' && src[e + 1] == close); e++) if (src[e] == '\\') e++;
            if (e + 1 >= b) die(p, "unclosed \\%c", src[p + 1]);
            p = e + 1;
        } else if (src[p] == '\\') { p++; continue; }
        else if (src[p] == '$') {
            disp = 0;
            s = p + 1;
            for (e = s; e < b && src[e] != '$'; e++) if (src[e] == '\\') e++;
            if (e >= b) die(p, "unclosed $");
            p = e;
        } else continue;
        if (n == max) die(s, "too many formulas here");
        out[n++] = (Chunk){ s, e, disp };
    }
    return n;
}

/* The \label{...} in src[a, b), if any. */
static int find_label_in(int a, int b, int *la, int *lb) {
    for (int p = a; p < b; p++) {
        if (src[p] != '\\') continue;
        int ns, nn, q = read_cs(p, &ns, &nn);
        if (eqn(src + ns, nn, "label")) { read_group(q, b, la, lb); return 1; }
        p = q - 1;
    }
    return 0;
}

/* Lean name for a theorem label: lem:first-min -> first_min. */
static char *label_name(int la, int lb) {
    int c = la;
    while (c < lb && src[c] != ':') c++;
    if (c == lb) die(la, "labels look like lem:name or thm:name");
    Buf b = {0};
    for (int p = c + 1; p < lb; p++) {
        char ch = src[p];
        if (ch == '-') ch = '_';
        if (!is_letter(ch) && !is_digit(ch) && ch != '_') die(p, "a label name can only use letters, digits and -");
        putc_(&b, ch);
    }
    if (!b.n || !is_letter(b.p[0])) die(la, "a label name must start with a letter");
    return b.p;
}

static Label *new_label(int la, int lb, char *names, int thm) {
    char *label = fmt("%s%S", label_prefix, src + la, lb - la);
    if (find_label(label, slen(label))) die(la, "the label %s is used twice", label);
    if (nlabels == 512) die(la, "too many labels");
    labels[nlabels] = (Label){ label, names, la, thm };
    return &labels[nlabels++];
}

static void line_comment(int pos) {
    puts_(&body, fmt("\n-- %s:%d\n", file, line_of(pos)));
}

/* ---------------------------------------------------------- definitions */

static void definition(int a, int b) {
    Chunk ch[32];
    int n = find_math(a, b, ch, 32), defined = 0;
    Buf names = {0};
    for (int i = 0; i < n; i++) {
        start_math(ch[i].a, ch[i].b);
        int has = 0;
        for (int k = 0; k < ntoks; k++) if (is_cs(&toks[k], "defeq") || is_cs(&toks[k], "defiff")) has = 1;
        if (!has) continue;
        /* The left-hand side: \f(x, y) or x \r y. */
        Tok *t = peek();
        Sym *s = t->kind == T_CS ? lookup(t->s, t->n) : 0;
        char *params[16]; int np = 0;
        if (s && s->kind == SYM_FUN) {
            next();
            expect_ch('(');
            if (!is_ch(peek(), ')'))
                do { if (np == 16) die(peek()->pos, "too many parameters"); params[np++] = parse_var(); }
                while (is_ch(peek(), ',') && (next(), 1));
            expect_ch(')');
        } else if (at_var()) {
            params[np++] = parse_var();
            Tok *r = next();
            s = r->kind == T_CS ? lookup(r->s, r->n) : 0;
            if (!s || s->kind != SYM_REL) die(r->pos, "expected a relation declared with \\JeanRelation, like a \\compat b");
            params[np++] = parse_var();
        } else die(t->pos, "a definition starts with \\name(x, ...) or x \\relation y");
        Tok *op = next();
        int prop;
        if (is_cs(op, "defiff")) prop = 1;
        else if (is_cs(op, "defeq")) prop = 0;
        else die(op->pos, "expected \\defeq or \\defiff but found %s", show(op));
        if (s->kind == SYM_REL && !prop) die(op->pos, "define a relation with \\defiff");
        char *rhs = parse_expr();
        /* The types: \qquad (x, y \in T, z \in U). */
        char *types[16] = {0};
        if (is_cs(peek(), "quad") || is_cs(peek(), "qquad")) {
            next();
            expect_ch('(');
            for (;;) {
                char *vs[16]; int nv = 0;
                do { if (nv == 16) die(peek()->pos, "too many variables"); vs[nv++] = parse_var(); }
                while (is_ch(peek(), ',') && (next(), 1));
                expect_cs("in");
                char *ty = parse_type();
                for (int k = 0; k < nv; k++) {
                    int found = 0;
                    for (int j = 0; j < np; j++)
                        if (eqn(params[j], slen(params[j]), vs[k])) types[j] = ty, found = 1;
                    if (!found) die(toks[tp - 1].pos, "%s is not a parameter of \\%S", vs[k], s->name, s->len);
                }
                if (is_ch(peek(), ',') || is_ch(peek(), ';')) { next(); continue; }
                expect_ch(')');
                break;
            }
        }
        end_math();
        Buf sig = {0}, args = {0};
        for (int j = 0; j < np; j++) {
            if (!types[j]) die(ch[i].a, "give the type of %s, like \\qquad (%s \\in \\N)", params[j], params[j]);
            puts_(&sig, fmt(" (%s : %s)", params[j], types[j]));
            puts_(&args, fmt(" %s", params[j]));
        }
        char *name = ident(s->name, s->len);
        line_comment(ch[i].a);
        char *qualified = fmt("%s.%s", module, name);
        if (prop) {
            puts_(&body, fmt("def %s%s : Prop :=\n  %s\n", name, sig.p ? sig.p : "", rhs));
            puts_(&body, fmt("instance%s : Decidable (%s%s) := by unfold %s; infer_instance\n",
                             sig.p ? sig.p : "", name, args.p ? args.p : "", name));
        } else
            puts_(&body, fmt("def %s%s :=\n  %s\n", name, sig.p ? sig.p : "", rhs));
        if (names.n) puts_(&names, ", ");
        puts_(&names, qualified);
        defined++;
    }
    if (!defined) die(a, "this definition has no formula with \\defeq or \\defiff");
    int la, lb;
    if (find_label_in(a, b, &la, &lb)) new_label(la, lb, names.p, 0);
}

/* Facts are proved in the Jean prelude. */
static void fact(int a, int b) {
    int la, lb;
    if (!find_label_in(a, b, &la, &lb)) die(a, "a fact needs a \\label, like \\label{fact:min}");
    char *name = label_name(la, lb);
    if (eqn(name, slen(name), "min"))
        new_label(la, lb, "Jean.least_le, Jean.least_min, Jean.least_found", 0);
    else if (eqn(name, slen(name), "min_congr"))
        new_label(la, lb, "Jean.least_congr", 0);
    else if (eqn(name, slen(name), "div"))
        new_label(la, lb, "Jean.mod_add_div, Jean.div_le_self, Jean.mul_le_mul_left', Jean.add_mul_mod", 0);
    else die(la, "the Jean prelude has no fact called %s (it has: min, min-congr, div)", name);
}

/* ---------------------------------------------------------------- proofs */

static Buf proof;
static int item_pending, steps;

static void step(int pos, int level, const char *tac) {
    int indent = 2 + 2 * level;
    for (int i = 0; i < indent - (item_pending ? 2 : 0); i++) putc_(&proof, ' ');
    if (item_pending) puts_(&proof, "· ");
    puts_(&proof, tac);
    puts_(&proof, fmt("  -- %s:%d\n", file, line_of(pos)));
    item_pending = 0;
    steps++;
}

/* Lean names for a list of labels, e.g. {def:period, lem:first-min}. */
static char *follows(int a, int b) {
    Buf names = {0};
    int p = a;
    while (p < b) {
        p = skip_space(p, b);
        int q = p;
        while (q < b && src[q] != ',') q++;
        int e = q;
        while (e > p && is_space(src[e - 1])) e--;
        if (e > p) {
            Label *l = find_ref(src + p, e - p);
            if (!l) die(p, "no \\label{%S} before this proof", src + p, e - p);
            if (names.n) puts_(&names, ", ");
            puts_(&names, l->names);
        }
        p = q + 1;
    }
    return names.n ? fmt("grind [%s]", names.p) : "grind";
}

static char *math_arg(int a, int b) {   /* a group's contents, as one expression */
    start_math(a, b);
    char *e = parse_expr();
    end_math();
    return e;
}

static void proof_steps(int a, int b) {
    proof = (Buf){0};
    item_pending = 0; steps = 0;
    int depth = 0, level = 0, item_pos = 0;
    for (int p = a; p < b; p++) {
        if (src[p] == '$') {   /* skip inline maths in the prose */
            for (p++; p < b && src[p] != '$'; p++) if (src[p] == '\\') p++;
            continue;
        }
        if (src[p] != '\\') continue;
        int ns, nn, q = read_cs(p, &ns, &nn), ga, gb, gc, gd;
        const char *cs = src + ns;
        if (eqn(cs, nn, "Let")) {
            q = read_group(q, b, &ga, &gb);
            start_math(ga, gb);
            Buf v = {0};
            puts_(&v, "intro");
            do { putc_(&v, ' '); puts_(&v, parse_var()); } while (is_ch(peek(), ',') && (next(), 1));
            end_math();
            step(p, level, v.p);
        } else if (eqn(cs, nn, "Assume")) {
            q = read_group(q, b, &ga, &gb);
            step(p, level, fmt("intro (_ : %s)", math_arg(ga, gb)));
        } else if (eqn(cs, nn, "Take")) {
            q = read_group(q, b, &ga, &gb);
            q = read_group(q, b, &gc, &gd);
            step(p, level, fmt("refine ⟨%s, ?_⟩", math_arg(gc, gd)));
        } else if (eqn(cs, nn, "Split")) {
            step(p, level, "constructor");
        } else if (eqn(cs, nn, "Follows")) {
            q = read_group(q, b, &ga, &gb);
            step(p, level, follows(ga, gb));
        } else if (eqn(cs, nn, "Minimality")) {
            q = read_group(q, b, &ga, &gb);
            start_math(ga, gb);
            char *v = parse_var();
            end_math();
            step(p, level, fmt("have := Jean.least_min_at %s (by assumption)", v));
        } else if (eqn(cs, nn, "Apply")) {
            q = read_group(q, b, &ga, &gb);
            q = read_group(q, b, &gc, &gd);
            Label *l = find_ref(src + ga, gb - ga);
            if (!l) die(ga, "no \\label{%S} before this proof", src + ga, gb - ga);
            if (!l->thm) die(ga, "\\Apply needs a lemma or theorem, not %S", src + ga, gb - ga);
            Buf v = {0};
            puts_(&v, fmt("have := %s", l->names));
            start_math(gc, gd);
            do {   /* x = e: the lemma's variable x at e; the others stay quantified */
                char *x = parse_var();
                expect_ch('=');
                puts_(&v, fmt(" (%s := %s)", x, parse_expr()));
            } while (is_ch(peek(), ',') && (next(), 1));
            end_math();
            step(p, level, v.p);
        } else if (eqn(cs, nn, "Compute")) {
            step(p, level, "decide");
        } else if (eqn(cs, nn, "Lean")) {
            q = read_group(q, b, &ga, &gb);
            step(p, level, fmt("%S", src + ga, gb - ga));
        } else if (eqn(cs, nn, "item")) {
            if (!depth) die(p, "\\item outside a list");
            if (item_pending) die(item_pos, "this \\item has no proof steps");
            q = skip_opt(q, b);
            level = depth;
            item_pending = 1; item_pos = p;
        } else if (eqn(cs, nn, "begin") || eqn(cs, nn, "end")) {
            int begin = eqn(cs, nn, "begin");
            q = read_group(q, b, &ga, &gb);
            if (eqn(src + ga, gb - ga, "enumerate") || eqn(src + ga, gb - ga, "itemize")) {
                if (begin) depth++;
                else {
                    if (item_pending) die(item_pos, "this \\item has no proof steps");
                    depth--; level = depth;
                }
            }
        }
        p = q - 1;
    }
    if (!steps) die(a, "this proof has no steps (\\Follows{...}, \\Let{...}, ...)");
}

/* ------------------------------------------------------- theorems, answer */

static int pending_thm = -1;   /* a theorem waiting for its proof */
static char *pending_name, *pending_stmt;
static int pending_pos;

static void theorem(int a, int b) {
    if (pending_thm >= 0) die(pending_pos, "this result has no proof");
    Chunk ch[32];
    int n = find_math(a, b, ch, 32), d = -1;
    for (int i = 0; i < n; i++) if (ch[i].display) {
        if (d >= 0) die(ch[i].a, "a result can only have one displayed formula: its statement");
        d = i;
    }
    if (d < 0) die(a, "state the result in a displayed formula, \\[ ... \\]");
    int la, lb;
    if (!find_label_in(a, b, &la, &lb)) die(a, "this result needs a \\label, like \\label{lem:name}");
    pending_name = label_name(la, lb);
    pending_stmt = math_arg(ch[d].a, ch[d].b);
    pending_pos = a;
    pending_thm = 1;
    new_label(la, lb, fmt("%s.«%s»", module, pending_name), 1);
}

static void proof_env(int a, int b) {
    if (pending_thm < 0) die(a, "a proof must follow a lemma, theorem or corollary");
    proof_steps(a, b);
    line_comment(pending_pos);
    puts_(&body, fmt("theorem «%s» :\n    %s := by\n%s", pending_name, pending_stmt, proof.p));
    puts_(&theorems, fmt(" %s.%s", module, pending_name));
    pending_thm = -1;
}

static int nverify;
static void verify(int a, int b) {
    char *e = math_arg(a, b);
    char *name = fmt("verify_%d", ++nverify);
    line_comment(a);
    puts_(&body, fmt("theorem «%s» : %s := by decide\n", name, e));
    puts_(&theorems, fmt(" %s.%s", module, name));
}

static void answer_env(int a, int b) {
    if (answer.n) die(a, "only one answer, please");
    Chunk ch[32];
    int n = find_math(a, b, ch, 32), d = -1;
    for (int i = 0; i < n; i++) if (ch[i].display) {
        if (d >= 0) die(ch[i].a, "the answer can only have one displayed formula");
        d = i;
    }
    if (d < 0) die(a, "give the answer as a displayed formula, \\[ ... \\]");
    char *e = math_arg(ch[d].a, ch[d].b);
    puts_(&answer, fmt("\n-- %s:%d\n#eval %s\n", file, line_of(ch[d].a), e));
}

/* ------------------------------------------------------------------ driver */

/* The \end{env} that closes the \begin{env} whose name is src[na, nb). */
static int find_end(int p, int na, int nb, int *content_end) {
    int depth = 1;
    for (; p < srclen; p++) {
        if (src[p] != '\\') continue;
        int ns, nn, q = read_cs(p, &ns, &nn), ga, gb;
        int begin = eqn(src + ns, nn, "begin");
        if (begin || eqn(src + ns, nn, "end")) {
            q = read_group(q, srclen, &ga, &gb);
            if (gb - ga == nb - na) {
                int same = 1;
                for (int k = 0; k < nb - na; k++) if (src[ga + k] != src[na + k]) same = 0;
                if (same && (begin ? ++depth : --depth) == 0) { *content_end = p; return q; }
            }
        }
        p = q - 1;
    }
    die(na, "\\begin{%S} is never closed", src + na, nb - na);
}

/* Load a paper: blank out comments, keeping offsets (and so line numbers). */
static void load(const char *name, const char *tex, int texlen) {
    file = name;
    src = alloc(texlen + 1);
    srclen = texlen;
    for (int i = 0; i < texlen; i++) {
        if (tex[i] == '\\' && i + 1 < texlen) { src[i] = tex[i]; src[i + 1] = tex[i + 1]; i++; }
        else if (tex[i] == '%') { while (i < texlen && tex[i] != '\n') src[i++] = ' '; if (i < texlen) src[i] = '\n'; }
        else src[i] = tex[i];
    }
    src[texlen] = 0;
}

/* The Lean module for a paper: part2.tex -> Part2. */
static char *module_of(const char *name, int n) {
    int a = 0;
    for (int i = 0; i < n; i++) if (name[i] == '/') a = i + 1;
    int b = n;
    if (b - a > 4 && eqn(name + b - 4, 4, ".tex")) b -= 4;
    Buf m = {0};
    for (int i = a; i < b; i++) {
        char c = name[i];
        if (!is_letter(c) && !is_digit(c) && c != '_') c = '_';
        if (i == a && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        putc_(&m, c);
    }
    if (!m.n || !is_letter(m.p[0])) die(-1, "a paper's file name must start with a letter");
    return m.p;
}

static void notation(void) {
    for (int p = 0; p < srclen; p++) {
        if (src[p] != '\\') continue;
        int ns, nn, q = read_cs(p, &ns, &nn), cs = ns, cn = nn, ga, gb;
        if (eqn(src + cs, cn, "newcommand")) {
            q = group_cs(q, srclen, &ns, &nn);
            int r = skip_space(q, srclen);
            if (r < srclen && src[r] == '[') { p = q - 1; continue; }   /* takes arguments: not for maths */
            q = read_group(q, srclen, &ga, &gb);
            define(p, ns, nn, SYM_MACRO, ga, gb);
        } else if (eqn(src + cs, cn, "JeanRelation") || eqn(src + cs, cn, "JeanFunction")) {
            q = group_cs(q, srclen, &ns, &nn);
            q = read_group(q, srclen, &ga, &gb);
            define(p, ns, nn, eqn(src + cs, cn, "JeanRelation") ? SYM_REL : SYM_FUN, 0, 0);
        }
        p = q - 1;
    }
}

static void document(int library) {
    for (int p = 0; p < srclen; p++) {
        if (src[p] != '\\') continue;
        int ns, nn, q = read_cs(p, &ns, &nn), ga, gb;
        if (eqn(src + ns, nn, "begin")) {
            q = read_group(q, srclen, &ga, &gb);
            const char *env = src + ga; int en = gb - ga;
            int kind = eqn(env, en, "definition") ? 1 :
                       (eqn(env, en, "lemma") || eqn(env, en, "theorem") || eqn(env, en, "corollary") ||
                        eqn(env, en, "proposition")) ? 2 :
                       eqn(env, en, "proof") ? 3 : eqn(env, en, "fact") ? 4 : eqn(env, en, "answer") ? 5 : 0;
            if (kind) {
                int a = skip_opt(q, srclen), b;
                q = find_end(a, ga, gb, &b);
                if (kind == 1) definition(a, b);
                else if (kind == 2) theorem(a, b);
                else if (kind == 3) proof_env(a, b);
                else if (kind == 4) fact(a, b);
                else if (!library) answer_env(a, b);
            }
        } else if (eqn(src + ns, nn, "Verify")) {
            q = read_group(q, srclen, &ga, &gb);
            verify(ga, gb);
        }
        p = q - 1;
    }
    if (pending_thm >= 0) die(pending_pos, "this result has no proof");
}

static void cite_papers(int depth);

/* \JeanCite{part1}: read part1.tex for its notation and labels (as part1:...),
 * and import its module. Its Lean output is thrown away: the cited paper is
 * built, and checked, on its own. */
static void cite(int pos, const char *key, int n, int depth) {
    if (depth > 8) die(pos, "papers cite each other too deeply");
    char *path = fmt("%S.tex", key, n);
    const char *text;
    int len = plat_read(path, slen(path), &text);
    if (len < 0) die(pos, "can't read %s, cited here", path);
    const char *s_file = file; char *s_src = src; int s_len = srclen;
    char *s_module = module; const char *s_prefix = label_prefix; int s_citing = citing;
    Buf s_body = body, s_thms = theorems, s_imports = imports, s_opens = opens, s_cites = cites;
    int s_verify = nverify;
    body = theorems = imports = opens = cites = (Buf){0};
    nverify = 0;
    module = module_of(path, slen(path));
    label_prefix = fmt("%S:", key, n);
    citing = 1;
    load(path, text, len);
    cite_papers(depth + 1);
    notation();
    document(1);
    char *cited = module;
    file = s_file; src = s_src; srclen = s_len;
    module = s_module; label_prefix = s_prefix; citing = s_citing;
    body = s_body; theorems = s_thms; imports = s_imports; opens = s_opens; cites = s_cites;
    nverify = s_verify;
    puts_(&imports, fmt("import %s\n", cited));
    puts_(&opens, fmt(" %s", cited));
    puts_(&cites, fmt(" %S", key, n));
}

static void cite_papers(int depth) {
    for (int p = 0; p < srclen; p++) {
        if (src[p] != '\\') continue;
        int ns, nn, q = read_cs(p, &ns, &nn), ga, gb;
        if (eqn(src + ns, nn, "JeanCite")) {
            q = read_group(q, srclen, &ga, &gb);
            cite(p, src + ga, gb - ga, depth);
        }
        p = q - 1;
    }
}

void jean_compile(const char *name, const char *tex, int texlen, const char *input, int inlen, int library) {
    module = module_of(name, slen(name));
    load(name, tex, texlen);
    cite_papers(0);
    notation();
    document(library);

    Buf out = {0};
    puts_(&out, fmt("-- Generated by jeanc from %s: edit the paper, not this file.\n", file));
    puts_(&out, fmt("-- jean-theorems:%s\n", theorems.p ? theorems.p : ""));
    puts_(&out, fmt("-- jean-cites:%s\n", cites.p ? cites.p : ""));
    puts_(&out, "import Jean\n");
    if (imports.p) puts_(&out, imports.p);
    puts_(&out, fmt("\nnamespace %s\nopen Jean%s\n", module, opens.p ? opens.p : ""));
    if (body.p) puts_(&out, body.p);
    if (answer.p && !library) {
        puts_(&out, "\n-- The puzzle input.\ndef jeanInput : String := ");
        puts_(&out, lean_string(input, inlen));
        puts_(&out, "\n");
        puts_(&out, answer.p);
    }
    puts_(&out, fmt("\nend %s\n", module));
    plat_out(out.p, out.n);
}

void jean_prelude(void) {
    plat_out((const char *)prelude_lean, (int)prelude_lean_len);
}
