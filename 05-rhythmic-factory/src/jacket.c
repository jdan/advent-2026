/* Jacket (Jordan's Racket): a small Lisp whose macros are deliberately
 * powerful and deliberately unsafe.
 *
 *   - Macros are unhygienic (like Common Lisp's defmacro): an expansion can
 *     capture the caller's variables, and `gensym` is there if you want it.
 *   - A macro call is expanded the first time it is evaluated, and the
 *     expansion is written over the call site, so later runs skip the macro.
 *   - Reader macros: (set-reader-macro! #\[ proc) hands the rest of the text
 *     to proc whenever the reader meets "[". The program is read one form at a
 *     time, so a reader macro changes the syntax of everything after it,
 *     including the puzzle input when it is read with `read`.
 *   - `eval`, `read` and `macroexpand-1` are ordinary procedures, and
 *     (read) with no port reads the next form of the running program itself.
 *
 * Freestanding C, no libc, and three host functions (jacket.h). Values live
 * in fixed-size cells that a mark-sweep collector recycles (see gc()); string
 * bytes and table arrays come from a bump arena that is never freed. The evaluator never recurses in C for Jacket calls:
 * it runs on an explicit stack of continuation frames, with proper tail
 * calls. C recursion is used only for reading, printing, quasiquote and
 * hashing, which follow the shape of the data, and for reader macros.
 */
#include "jacket.h"
#include "prelude.h"   /* prelude_jkt[], prelude_jkt_len: src/prelude.jkt */

typedef long long i64;
typedef unsigned long long u64;

/* ------------------------------------------------------------------ memory */

static unsigned char arena[256u << 20];
static unsigned long arena_used;

static void oom(void);
static void *alloc(unsigned long n) {
    n = (n + 7) & ~7ul;
    if (arena_used + n > sizeof arena) oom();
    void *p = arena + arena_used;
    arena_used += n;
    return p;
}

/* a * b, or 1 on overflow. (The overflow builtin on 64 bits, and the
 * usual (a * b) / b check, which LLVM turns back into it, need compiler-rt's
 * __multi3 in wasm32, which a freestanding build lacks.) */
static int mul_ovf(i64 a, i64 b, i64 *r) {
    const i64 MAX = (i64)(~(u64)0 >> 1), MIN = -MAX - 1;
    if (a > 0 ? (b > 0 ? a > MAX / b : b < MIN / a)
              : (b > 0 ? a < MIN / b : a != 0 && b < MAX / a)) return 1;
    *r = (i64)((u64)a * (u64)b);
    return 0;
}

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int eqn(const char *a, int n, const char *b) {
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return b[n] == 0;
}

/* ----------------------------------------------------------------- output */

typedef struct { char *p; int n, cap; } Buf;
static void put(Buf *b, const char *s, int n) {
    if (b->n + n + 1 > b->cap) {
        int cap = b->cap ? b->cap * 2 : 64;
        while (cap < b->n + n + 1) cap *= 2;
        char *q = alloc((unsigned long)cap);
        for (int i = 0; i < b->n; i++) q[i] = b->p[i];
        b->p = q; b->cap = cap;
    }
    for (int i = 0; i < n; i++) b->p[b->n++] = s[i];
    b->p[b->n] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, slen(s)); }
static void putc_(Buf *b, char c) { put(b, &c, 1); }

static void put_int(Buf *b, i64 v, int radix) {
    char tmp[72]; int n = 0;
    u64 u = v < 0 ? (u64)0 - (u64)v : (u64)v;
    do { int d = (int)(u % (u64)radix); tmp[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); u /= (u64)radix; } while (u);
    if (v < 0) tmp[n++] = '-';
    while (n) putc_(b, tmp[--n]);
}

static Buf out;   /* the program's output, flushed at the end (and on error) */
static void flush(void) { if (out.n) plat_write(out.p, out.n); out.n = 0; }

/* ----------------------------------------------------------------- values */

enum { T_NIL, T_TRUE, T_FALSE, T_EOF, T_UNSPEC, T_INT, T_CHAR, T_SYM, T_PAIR, T_STR,
       T_PRIM, T_CLOSURE, T_MACRO, T_PORT, T_TABLE };

typedef struct Obj *V;
struct Obj {
    int t;
    int line;         /* where the reader found this pair (0: unknown) */
    short file;
    unsigned char mark;
    union {
        i64 i;                                                   /* int, char */
        struct { V car, cdr; } p;
        struct { const char *s; int n; } s;                      /* string */
        struct { const char *s; int n; V global; int special; V next; } sym;
        struct { const char *name; int id, min, max; } prim;
        struct { V params, body, env, name; } clo;
        V mac;                                                   /* the expander */
        struct { const char *s; int n, pos, line, file; } port;
        struct { V *keys, *vals; int cap, n; } tab;
    } u;
};

static struct Obj nil_, true_, false_, eof_, unspec_, close_, dot_, chars[256];
#define NIL (&nil_)
#define TRUE (&true_)
#define FALSE (&false_)
#define EOFV (&eof_)
#define UNSPEC (&unspec_)
#define CLOSE (&close_)   /* the reader's ")" */
#define DOT (&dot_)       /* the reader's "." */

/* Cells come from chunks carved out of the arena, and go back on the free
 * list when the collector finds them unreachable. */
#define T_FREE 99
#define CHUNK 65536
static V chunks[4096];
static int nchunks;
static V free_list;
#ifndef GC_MIN
#define GC_MIN (1 << 20)   /* collect after at least this many new cells */
#endif
static long allocated, gc_threshold = GC_MIN;   /* cells allocated since the last gc */
static int gc_wanted;

static V mk(int t) {
    if (!free_list) {
        if (nchunks == 4096) oom();
        V c = alloc(sizeof(struct Obj) * CHUNK);
        chunks[nchunks++] = c;
        for (int i = CHUNK - 1; i >= 0; i--) { c[i].t = T_FREE; c[i].u.p.car = free_list; free_list = &c[i]; }
    }
    V v = free_list;
    free_list = v->u.p.car;
    v->t = t; v->line = 0; v->file = 0; v->mark = 0;
    v->u.p.car = v->u.p.cdr = 0;
    if (++allocated >= gc_threshold) gc_wanted = 1;
    return v;
}
static V cons(V a, V d) { V v = mk(T_PAIR); v->u.p.car = a; v->u.p.cdr = d; return v; }
static V mkint(i64 i) { V v = mk(T_INT); v->u.i = i; return v; }
static V mkstr(const char *s, int n) {
    char *c = alloc((unsigned long)n + 1);
    for (int i = 0; i < n; i++) c[i] = s[i];
    c[n] = 0;
    V v = mk(T_STR); v->u.s.s = c; v->u.s.n = n; return v;
}
static V mkbool(int b) { return b ? TRUE : FALSE; }

#define car(x) ((x)->u.p.car)
#define cdr(x) ((x)->u.p.cdr)
static V list2(V a, V b) { return cons(a, cons(b, NIL)); }
static V list3(V a, V b, V c) { return cons(a, cons(b, cons(c, NIL))); }
static V reverse(V l) { V r = NIL; for (; l->t == T_PAIR; l = cdr(l)) r = cons(car(l), r); return r; }

/* Symbols are interned in a hash table of chains. */
#define NSYMB 4096
static V symtab[NSYMB];
static unsigned hash_bytes(const char *s, int n) {
    unsigned h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
    return h;
}
static V intern(const char *s, int n) {
    unsigned h = hash_bytes(s, n) % NSYMB;
    for (V y = symtab[h]; y; y = y->u.sym.next)
        if (y->u.sym.n == n) {
            int same = 1;
            for (int i = 0; i < n; i++) if (y->u.sym.s[i] != s[i]) { same = 0; break; }
            if (same) return y;
        }
    V y = mk(T_SYM);
    char *c = alloc((unsigned long)n + 1);
    for (int i = 0; i < n; i++) c[i] = s[i];
    c[n] = 0;
    y->u.sym.s = c; y->u.sym.n = n; y->u.sym.next = symtab[h]; symtab[h] = y;
    return y;
}
static V sym(const char *s) { return intern(s, slen(s)); }

/* ----------------------------------------------------------------- errors */

static const char *files[8] = { "prelude.jkt", "program", "input", "string" };
static int cur_line, cur_file;

static void write_value(Buf *b, V x, int display);

/* Error messages: %s (C string), %d (int), %v (a value, written). */
static _Noreturn void die(const char *f, ...) {
    __builtin_va_list ap;
    __builtin_va_start(ap, f);
    Buf b = {0};
    puts_(&b, files[cur_file]);
    if (cur_line) { putc_(&b, ':'); put_int(&b, cur_line, 10); }
    puts_(&b, ": error: ");
    for (; *f; f++) {
        if (*f != '%') { putc_(&b, *f); continue; }
        f++;
        if (*f == 's') puts_(&b, __builtin_va_arg(ap, const char *));
        else if (*f == 'd') put_int(&b, __builtin_va_arg(ap, int), 10);
        else if (*f == 'v') write_value(&b, __builtin_va_arg(ap, V), 0);
    }
    __builtin_va_end(ap);
    putc_(&b, '\n');
    flush();
    plat_write(b.p, b.n);
    plat_fail();
}
static void oom(void) {
    static const char m[] = "error: out of memory\n";
    flush();
    plat_write(m, (int)sizeof m - 1);
    plat_fail();
}

static V check(V x, int t, const char *what) {
    if (x->t != t) die("expected %s, got %v", what, x);
    return x;
}
static i64 num(V x) { return check(x, T_INT, "a number")->u.i; }
static V pair(V x) { return check(x, T_PAIR, "a pair"); }

/* ---------------------------------------------------------------- printer */

static void write_value(Buf *b, V x, int display) {
    switch (x->t) {
    case T_NIL: puts_(b, "()"); return;
    case T_TRUE: puts_(b, "#t"); return;
    case T_FALSE: puts_(b, "#f"); return;
    case T_EOF: puts_(b, "#<eof>"); return;
    case T_UNSPEC: puts_(b, "#<void>"); return;
    case T_INT: put_int(b, x->u.i, 10); return;
    case T_CHAR: {
        char c = (char)x->u.i;
        if (display) { putc_(b, c); return; }
        puts_(b, "#\\");
        if (c == ' ') puts_(b, "space"); else if (c == '\n') puts_(b, "newline");
        else if (c == '\t') puts_(b, "tab"); else putc_(b, c);
        return;
    }
    case T_SYM: put(b, x->u.sym.s, x->u.sym.n); return;
    case T_STR:
        if (display) { put(b, x->u.s.s, x->u.s.n); return; }
        putc_(b, '"');
        for (int i = 0; i < x->u.s.n; i++) {
            char c = x->u.s.s[i];
            if (c == '"' || c == '\\') { putc_(b, '\\'); putc_(b, c); }
            else if (c == '\n') puts_(b, "\\n");
            else putc_(b, c);
        }
        putc_(b, '"');
        return;
    case T_PAIR:
        putc_(b, '(');
        for (;;) {
            write_value(b, car(x), display);
            x = cdr(x);
            if (x->t != T_PAIR) break;
            putc_(b, ' ');
        }
        if (x != NIL) { puts_(b, " . "); write_value(b, x, display); }
        putc_(b, ')');
        return;
    case T_PRIM: puts_(b, "#<procedure "); puts_(b, x->u.prim.name); putc_(b, '>'); return;
    case T_CLOSURE:
        puts_(b, "#<procedure");
        if (x->u.clo.name != NIL) { putc_(b, ' '); write_value(b, x->u.clo.name, 1); }
        putc_(b, '>');
        return;
    case T_MACRO: puts_(b, "#<macro>"); return;
    case T_PORT: puts_(b, "#<port>"); return;
    case T_TABLE: puts_(b, "#<table "); put_int(b, x->u.tab.n, 10); putc_(b, '>'); return;
    }
}

/* ---------------------------------------------------------------- equality */

static int equal(V a, V b) {
    for (;;) {
        if (a == b) return 1;
        if (a->t != b->t) return 0;
        switch (a->t) {
        case T_INT: case T_CHAR: return a->u.i == b->u.i;
        case T_STR:
            if (a->u.s.n != b->u.s.n) return 0;
            for (int i = 0; i < a->u.s.n; i++) if (a->u.s.s[i] != b->u.s.s[i]) return 0;
            return 1;
        case T_PAIR:
            if (!equal(car(a), car(b))) return 0;
            a = cdr(a); b = cdr(b);
            continue;
        default: return 0;
        }
    }
}
static int eqv(V a, V b) { return a == b || ((a->t == T_INT || a->t == T_CHAR) && a->t == b->t && a->u.i == b->u.i); }

static u64 mix(u64 h) { h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33; return h; }
static u64 hash(V x) {
    u64 h = (u64)x->t;
    for (;;) {
        switch (x->t) {
        case T_INT: case T_CHAR: return mix(h * 31 + (u64)x->u.i);
        case T_STR: return mix(h * 31 + hash_bytes(x->u.s.s, x->u.s.n));
        case T_PAIR: h = mix(h * 31 + hash(car(x))); x = cdr(x); continue;
        default: return mix(h * 31 + (u64)(unsigned long)x);
        }
    }
}

/* ------------------------------------------------------------ hash tables */

static V mktable(int cap) {
    V t = mk(T_TABLE);
    t->u.tab.cap = cap;
    t->u.tab.keys = alloc(sizeof(V) * (unsigned long)cap);
    t->u.tab.vals = alloc(sizeof(V) * (unsigned long)cap);
    return t;
}
static int tab_slot(V t, V k) {   /* the key's slot, or the empty slot for it */
    int m = t->u.tab.cap - 1, i = (int)(hash(k) & (u64)m);
    while (t->u.tab.keys[i] && !equal(t->u.tab.keys[i], k)) i = (i + 1) & m;
    return i;
}
static void tab_set(V t, V k, V v) {
    if ((t->u.tab.n + 1) * 10 > t->u.tab.cap * 7) {   /* grow at 70% full */
        V g = mktable(t->u.tab.cap * 2);
        for (int i = 0; i < t->u.tab.cap; i++)
            if (t->u.tab.keys[i]) tab_set(g, t->u.tab.keys[i], t->u.tab.vals[i]);
        t->u.tab = g->u.tab;
    }
    int i = tab_slot(t, k);
    if (!t->u.tab.keys[i]) { t->u.tab.keys[i] = k; t->u.tab.n++; }
    t->u.tab.vals[i] = v;
}
static V tab_get(V t, V k) { int i = tab_slot(t, k); return t->u.tab.keys[i] ? t->u.tab.vals[i] : 0; }

/* ------------------------------------------------------------ special forms */

enum { S_NONE, S_QUOTE, S_QUASI, S_UNQUOTE, S_SPLICE, S_IF, S_DEFINE, S_SET, S_LAMBDA, S_MACRO, S_BEGIN };
static V s_quote, s_quasi, s_unquote, s_splice;

/* --------------------------------------------------------------- primitives */

#define PRIMS(X) \
    X(ADD, "+", 0, -1) X(SUB, "-", 1, -1) X(MUL, "*", 0, -1) X(QUOTIENT, "quotient", 2, 2) \
    X(REMAINDER, "remainder", 2, 2) X(MODULO, "modulo", 2, 2) X(NUMEQ, "=", 1, -1) \
    X(LT, "<", 1, -1) X(GT, ">", 1, -1) X(LE, "<=", 1, -1) X(GE, ">=", 1, -1) \
    X(MIN, "min", 1, -1) X(MAX, "max", 1, -1) X(ABS, "abs", 1, 1) \
    X(CONS, "cons", 2, 2) X(CAR, "car", 1, 1) X(CDR, "cdr", 1, 1) X(CADR, "cadr", 1, 1) \
    X(CDDR, "cddr", 1, 1) X(CAAR, "caar", 1, 1) X(CADDR, "caddr", 1, 1) \
    X(SETCAR, "set-car!", 2, 2) X(SETCDR, "set-cdr!", 2, 2) X(LIST, "list", 0, -1) \
    X(LENGTH, "length", 1, 1) X(APPEND, "append", 0, -1) X(REVERSE, "reverse", 1, 1) \
    X(NULLP, "null?", 1, 1) X(PAIRP, "pair?", 1, 1) X(SYMBOLP, "symbol?", 1, 1) \
    X(STRINGP, "string?", 1, 1) X(CHARP, "char?", 1, 1) X(NUMBERP, "number?", 1, 1) \
    X(PROCEDUREP, "procedure?", 1, 1) X(MACROP, "macro?", 1, 1) X(EOFP, "eof-object?", 1, 1) \
    X(EQ, "eq?", 2, 2) X(EQV, "eqv?", 2, 2) X(EQUAL, "equal?", 2, 2) X(NOT, "not", 1, 1) \
    X(STRLEN, "string-length", 1, 1) X(STRREF, "string-ref", 2, 2) X(SUBSTRING, "substring", 2, 3) \
    X(STRAPPEND, "string-append", 0, -1) X(STR2LIST, "string->list", 1, 1) \
    X(LIST2STR, "list->string", 1, 1) X(STR2SYM, "string->symbol", 1, 1) \
    X(SYM2STR, "symbol->string", 1, 1) X(NUM2STR, "number->string", 1, 2) \
    X(STR2NUM, "string->number", 1, 2) X(CHAR2INT, "char->integer", 1, 1) \
    X(INT2CHAR, "integer->char", 1, 1) \
    X(DISPLAY, "display", 1, 1) X(WRITE, "write", 1, 1) X(NEWLINE, "newline", 0, 0) \
    X(PRINT, "print", 0, -1) X(INPUT, "input", 0, 0) X(OPENSTR, "open-input-string", 1, 1) \
    X(READ, "read", 0, 1) X(READCHAR, "read-char", 1, 1) X(PEEKCHAR, "peek-char", 1, 1) \
    X(EVAL, "eval", 1, 1) X(APPLY, "apply", 1, -1) X(MACROEXPAND1, "macroexpand-1", 1, 1) \
    X(GENSYM, "gensym", 0, 0) X(ERROR, "error", 1, -1) X(SETRM, "set-reader-macro!", 2, 2) \
    X(MKTABLE, "make-table", 0, 0) X(TABREF, "table-ref", 2, 3) X(TABSET, "table-set!", 3, 3) \
    X(TABHAS, "table-has?", 2, 2) X(TABCOUNT, "table-count", 1, 1) X(TABKEYS, "table-keys", 1, 1)

#define X(id, name, min, max) P_##id,
enum { PRIMS(X) NPRIMS };
#undef X
static V prim_obj[NPRIMS];

/* ------------------------------------------------------------------ reader */

static V rmacro[256];   /* reader macros: a procedure, or 0 */
static V input_port, program_port;

static V mkport(const char *s, int n, int file) {
    V p = mk(T_PORT);
    p->u.port.s = s; p->u.port.n = n; p->u.port.line = 1; p->u.port.file = file;
    return p;
}
static int peekc(V p) { return p->u.port.pos < p->u.port.n ? (unsigned char)p->u.port.s[p->u.port.pos] : -1; }
static int getc_(V p) {
    int c = peekc(p);
    if (c >= 0) { p->u.port.pos++; if (c == '\n') p->u.port.line++; }
    return c;
}
static int is_space(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
static int is_delim(int c) {
    return c < 0 || is_space(c) || c == '(' || c == ')' || c == '"' || c == ';' ||
           c == '\'' || c == '`' || c == ',' || rmacro[c];
}

static V run(V x, V env);
static V read_datum(V p);

static V located(V pr, V p, int line) { pr->line = line; pr->file = p->u.port.file; return pr; }

static V read_list(V p, int line) {
    V head = NIL, tail = NIL;
    for (;;) {
        V d = read_datum(p);
        if (d == EOFV) { cur_line = line; cur_file = p->u.port.file; die("unclosed ("); }
        if (d == CLOSE) return head;
        if (d == DOT) {
            if (head == NIL) die("nothing before .");
            V last = read_datum(p);
            if (last == EOFV || last == CLOSE || last == DOT) die("expected a datum after .");
            cdr(tail) = last;
            if (read_datum(p) != CLOSE) die("expected ) after the datum after .");
            return head;
        }
        V c = located(cons(d, NIL), p, line);
        if (head == NIL) head = c; else cdr(tail) = c;
        tail = c;
    }
}

static int parse_int(const char *s, int n, int radix, i64 *out_) {
    int i = 0, neg = 0;
    if (n > 1 && (s[0] == '-' || s[0] == '+')) { neg = s[0] == '-'; i = 1; }
    if (i >= n) return 0;
    i64 v = 0;
    for (; i < n; i++) {
        int c = s[i], d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 :
                          c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
        if (d >= radix) return 0;
        if (mul_ovf(v, (i64)radix, &v) || __builtin_add_overflow(v, (i64)d, &v)) return 0;
    }
    *out_ = neg ? -v : v;
    return 1;
}

/* One datum, or EOFV, or CLOSE / DOT for the list reader. */
static int reading;   /* > 0 while the reader holds half-built data */
static V read_datum1(V p);
static V read_datum(V p) {
    reading++;
    V d = read_datum1(p);
    reading--;
    return d;
}
static V read_datum1(V p) {
    for (;;) {
        int c = peekc(p);
        if (is_space(c)) { getc_(p); continue; }
        if (c == ';') { while (c >= 0 && c != '\n') { getc_(p); c = peekc(p); } continue; }
        break;
    }
    int line = p->u.port.line, c = peekc(p);
    if (c < 0) return EOFV;
    if (rmacro[c]) {   /* a reader macro: (proc port) */
        getc_(p);
        return run(list2(rmacro[c], list2(s_quote, p)), NIL);
    }
    getc_(p);
    switch (c) {
    case '(': return read_list(p, line);
    case ')': return CLOSE;
    case '\'': return located(list2(s_quote, read_datum(p)), p, line);
    case '`': return located(list2(s_quasi, read_datum(p)), p, line);
    case ',':
        if (peekc(p) == '@') { getc_(p); return located(list2(s_splice, read_datum(p)), p, line); }
        return located(list2(s_unquote, read_datum(p)), p, line);
    case '"': {
        Buf b = {0};
        for (;;) {
            int d = getc_(p);
            if (d < 0) { cur_line = line; cur_file = p->u.port.file; die("unclosed string"); }
            if (d == '"') break;
            if (d == '\\') {
                d = getc_(p);
                d = d == 'n' ? '\n' : d == 't' ? '\t' : d;
            }
            putc_(&b, (char)d);
        }
        return mkstr(b.p ? b.p : "", b.n);
    }
    case '#': {
        int d = getc_(p);
        if (d == '\\') {   /* #\a, #\space, #\newline, #\tab */
            int start = p->u.port.pos, ch = getc_(p);
            while (!is_delim(peekc(p))) getc_(p);
            const char *s = p->u.port.s + start; int n = p->u.port.pos - start;
            if (n == 1) return &chars[ch & 255];
            if (eqn(s, n, "space")) return &chars[' '];
            if (eqn(s, n, "newline")) return &chars['\n'];
            if (eqn(s, n, "tab")) return &chars['\t'];
            cur_line = line; cur_file = p->u.port.file;
            die("unknown character #\\%s", mkstr(s, n)->u.s.s);
        }
        if (d == 't') return TRUE;
        if (d == 'f') return FALSE;
        cur_line = line; cur_file = p->u.port.file;
        die("unknown # syntax");
    }
    }
    /* A number or a symbol: everything up to a delimiter. */
    int start = p->u.port.pos - 1;
    while (!is_delim(peekc(p))) getc_(p);
    const char *s = p->u.port.s + start; int n = p->u.port.pos - start;
    if (n == 1 && s[0] == '.') return DOT;
    i64 v;
    if ((s[0] >= '0' && s[0] <= '9') || ((s[0] == '-' || s[0] == '+') && n > 1 && s[1] >= '0' && s[1] <= '9')) {
        if (parse_int(s, n, 10, &v)) return mkint(v);
        cur_line = line; cur_file = p->u.port.file;
        die("bad number %s", mkstr(s, n)->u.s.s);
    }
    return intern(s, n);
}

/* ------------------------------------------------------------ environments */

/* An environment is a list of frames, innermost first; a frame is an
 * association list of (symbol . value). The global frame is the symbols'
 * own `global` slots. */
static V lookup_cell(V s, V env) {
    for (; env != NIL; env = cdr(env))
        for (V b = car(env); b != NIL; b = cdr(b))
            if (car(car(b)) == s) return car(b);
    return 0;
}
static void define(V s, V v, V env) {
    if (v->t == T_CLOSURE && v->u.clo.name == NIL) v->u.clo.name = s;
    if (env == NIL) { s->u.sym.global = v; return; }
    for (V b = car(env); b != NIL; b = cdr(b))
        if (car(car(b)) == s) { cdr(car(b)) = v; return; }
    car(env) = cons(cons(s, v), car(env));
}

static V closure(V params, V body, V env, V name) {
    for (V p = params; p != NIL; p = cdr(p)) {
        if (p->t == T_SYM) break;
        if (p->t != T_PAIR || car(p)->t != T_SYM) die("bad parameter list %v", params);
    }
    V c = mk(T_CLOSURE);
    c->u.clo.params = params; c->u.clo.body = body; c->u.clo.env = env; c->u.clo.name = name;
    return c;
}

static V bind(V f, V args) {
    V params = f->u.clo.params, frame = NIL, a = args;
    for (; params->t == T_PAIR; params = cdr(params), a = cdr(a)) {
        if (a->t != T_PAIR) die("%v: too few arguments in %v", f, args);
        frame = cons(cons(car(params), car(a)), frame);
    }
    if (params->t == T_SYM) frame = cons(cons(params, a), frame);
    else if (a != NIL) die("%v: too many arguments in %v", f, args);
    return cons(frame, f->u.clo.env);
}

/* ------------------------------------------------------------- quasiquote */

/* `x becomes code that builds x: cons, append and quote, with ,e and ,@e
 * spliced in. The code calls the primitives directly (they evaluate to
 * themselves), so rebinding `cons` can't break it. */
static V qq(V x, int depth) {
    if (x->t != T_PAIR) return x->t == T_SYM || x == NIL ? list2(s_quote, x) : x;
    V h = car(x);
    if (h == s_unquote) {
        if (depth == 1) return car(cdr(x));
        return list3(prim_obj[P_LIST], list2(s_quote, s_unquote), qq(car(cdr(x)), depth - 1));
    }
    if (h == s_quasi)
        return list3(prim_obj[P_LIST], list2(s_quote, s_quasi), qq(car(cdr(x)), depth + 1));
    if (h->t == T_PAIR && car(h) == s_splice && depth == 1)
        return list3(prim_obj[P_APPEND], car(cdr(h)), qq(cdr(x), depth));
    return list3(prim_obj[P_CONS], qq(h, depth), qq(cdr(x), depth));
}

/* -------------------------------------------------------------- evaluator */

enum { K_BARRIER, K_IF, K_SEQ, K_DEFINE, K_SET, K_ARGS, K_MACRO };
typedef struct { int k; V a, b, c; } Frame;
#define STACK (1 << 20)
static Frame stack[STACK];
static int sp;

static void push(int k, V a, V b, V c) {
    if (sp == STACK) die("stack overflow: recursion too deep");
    stack[sp].k = k; stack[sp].a = a; stack[sp].b = b; stack[sp].c = c;
    sp++;
}

static V prim(int id, V args);
static int nsym;

static V arg(V l, int n) { while (n--) l = cdr(l); return car(l); }
static void need(V x, int lo, int hi) {   /* a special form with lo..hi parts */
    int n = 0;
    for (V l = x; l->t == T_PAIR; l = cdr(l)) n++;
    if (n < lo || (hi >= 0 && n > hi)) die("bad syntax %v", x);
}

/* Evaluate x in env. Re-entrant: reader macros call it from the reader. */
static int run_depth;
static void gc(V x, V env);

static V run(V x, V env) {
    int base = sp;
    run_depth++;
    V val, fn, args, body;
    push(K_BARRIER, 0, 0, 0);
eval:
    /* The one safe point for the collector: here everything live is on the
     * stack, in x and env, or reachable from the globals. Not inside a
     * nested run (a reader macro, called from C with C locals live). */
    if (gc_wanted && run_depth == 1 && !reading) gc(x, env);
    if (x->t == T_SYM) {
        V c = lookup_cell(x, env);
        if (c) val = cdr(c);
        else if (x->u.sym.global) val = x->u.sym.global;
        else die("unbound variable %v", x);
        goto ret;
    }
    if (x->t != T_PAIR) { val = x; goto ret; }
    if (x->line) { cur_line = x->line; cur_file = x->file; }
    {
        V h = car(x);
        if (h->t == T_SYM) {
            switch (h->u.sym.special) {
            case S_QUOTE: need(x, 2, 2); val = arg(x, 1); goto ret;
            case S_QUASI: need(x, 2, 2); x = qq(arg(x, 1), 1); goto eval;
            case S_UNQUOTE: case S_SPLICE: die("%v outside quasiquote", h);
            case S_IF: need(x, 3, 4); push(K_IF, cdr(cdr(x)), env, 0); x = arg(x, 1); goto eval;
            case S_DEFINE: {
                need(x, 2, -1);
                V target = arg(x, 1);
                if (target->t == T_PAIR) {   /* (define (f . params) body ...) */
                    V name = check(car(target), T_SYM, "a name to define");
                    define(name, closure(cdr(target), cdr(cdr(x)), env, name), env);
                    val = name; goto ret;
                }
                check(target, T_SYM, "a name to define");
                need(x, 3, 3);
                push(K_DEFINE, target, env, 0); x = arg(x, 2); goto eval;
            }
            case S_SET:
                need(x, 3, 3);
                push(K_SET, check(arg(x, 1), T_SYM, "a variable"), env, 0); x = arg(x, 2); goto eval;
            case S_LAMBDA: need(x, 3, -1); val = closure(arg(x, 1), cdr(cdr(x)), env, NIL); goto ret;
            case S_MACRO:
                need(x, 3, -1);
                val = mk(T_MACRO); val->u.mac = closure(arg(x, 1), cdr(cdr(x)), env, NIL); goto ret;
            case S_BEGIN: body = cdr(x); goto seq;
            }
            /* A macro, unless a local variable shadows it: expand, then
             * evaluate the expansion (K_MACRO). */
            V g = h->u.sym.global;
            if (g && g->t == T_MACRO && !lookup_cell(h, env)) {
                push(K_MACRO, x, env, 0);
                fn = g->u.mac; args = cdr(x);
                goto apply;
            }
        }
        push(K_ARGS, cdr(x), NIL, env);
        x = h;
        goto eval;
    }
seq:   /* evaluate body in env; the last form is a tail call */
    if (body == NIL) { val = UNSPEC; goto ret; }
    if (cdr(body) != NIL) push(K_SEQ, cdr(body), env, 0);
    x = car(body);
    goto eval;
ret: {
        Frame *f = &stack[sp - 1];
        switch (f->k) {
        case K_BARRIER: sp--; (void)base; run_depth--; return val;
        case K_IF: {
            V r = f->a; env = f->b; sp--;
            if (val != FALSE) { x = car(r); goto eval; }
            if (cdr(r) != NIL) { x = car(cdr(r)); goto eval; }
            val = UNSPEC; goto ret;
        }
        case K_SEQ: {
            V b = f->a; env = f->b;
            if (cdr(b) == NIL) sp--; else f->a = cdr(b);
            x = car(b);
            goto eval;
        }
        case K_DEFINE: sp--; define(f->a, val, f->b); val = f->a; goto ret;
        case K_SET: {
            sp--;
            V c = lookup_cell(f->a, f->b);
            if (c) cdr(c) = val;
            else if (f->a->u.sym.global) f->a->u.sym.global = val;
            else die("set! of an unbound variable %v", f->a);
            val = UNSPEC; goto ret;
        }
        case K_ARGS:
            f->b = cons(val, f->b);
            if (f->a == NIL) {
                V l = reverse(f->b);
                sp--;
                fn = car(l); args = cdr(l);
                goto apply;
            }
            if (f->a->t != T_PAIR) die("bad call: dotted argument list");
            x = car(f->a); f->a = cdr(f->a); env = f->c;
            goto eval;
        case K_MACRO: {
            /* Write the expansion over the call site, so it is expanded
             * only once. (If the macro is redefined later, sites that have
             * already run keep the old expansion. Unsafe, as promised.) */
            V site = f->a; env = f->b; sp--;
            if (val->t == T_PAIR) {
                car(site) = car(val); cdr(site) = cdr(val);
                x = site;
            } else x = val;
            goto eval;
        }
        }
    }
apply:
    switch (fn->t) {
    case T_CLOSURE:
        env = bind(fn, args);
        body = fn->u.clo.body;
        goto seq;
    case T_PRIM: {
        int n = 0;
        for (V l = args; l != NIL; l = cdr(l)) n++;
        if (n < fn->u.prim.min || (fn->u.prim.max >= 0 && n > fn->u.prim.max))
            die("%s: wrong number of arguments (%d)", fn->u.prim.name, n);
        switch (fn->u.prim.id) {
        case P_EVAL: x = car(args); env = NIL; goto eval;
        case P_APPLY: {   /* (apply f a b '(c d)) */
            fn = car(args);
            V rest = cdr(args), head = NIL;
            if (rest == NIL) { args = NIL; goto apply; }
            for (; cdr(rest) != NIL; rest = cdr(rest)) head = cons(car(rest), head);
            V spread = car(rest);
            for (V l = spread; l->t == T_PAIR; l = cdr(l)) head = cons(car(l), head);
            args = reverse(head);
            goto apply;
        }
        case P_MACROEXPAND1: {
            V form = car(args);
            if (form->t == T_PAIR && car(form)->t == T_SYM) {
                V g = car(form)->u.sym.global;
                if (g && g->t == T_MACRO) { fn = g->u.mac; args = cdr(form); goto apply; }
            }
            val = form; goto ret;
        }
        default:
            val = prim(fn->u.prim.id, args);
            goto ret;
        }
    }
    case T_MACRO: die("a macro can't be called as a procedure: %v", args);
    default: die("not a procedure: %v", fn);
    }
}

/* ------------------------------------------------------------- primitives */

static V port_arg(V x) { return check(x, T_PORT, "a port"); }

static int cmp_chain(V args, int op) {
    for (; cdr(args) != NIL; args = cdr(args)) {
        i64 a = num(car(args)), b = num(car(cdr(args)));
        int ok = op == 0 ? a == b : op == 1 ? a < b : op == 2 ? a > b : op == 3 ? a <= b : a >= b;
        if (!ok) return 0;
    }
    num(car(args));
    return 1;
}

static V append2(V a, V b) {   /* copy a, share b */
    if (a == NIL) return b;
    V head = NIL, tail = NIL;
    for (; a->t == T_PAIR; a = cdr(a)) {
        V c = cons(car(a), NIL);
        if (head == NIL) head = c; else cdr(tail) = c;
        tail = c;
    }
    if (a != NIL) die("append: not a proper list");
    cdr(tail) = b;
    return head;
}

static V prim(int id, V a) {
    V x = a != NIL ? car(a) : 0, y = a != NIL && cdr(a) != NIL ? car(cdr(a)) : 0;
    i64 r;
    switch (id) {
    case P_ADD: r = 0;
        for (; a != NIL; a = cdr(a)) if (__builtin_add_overflow(r, num(car(a)), &r)) die("integer overflow in +");
        return mkint(r);
    case P_MUL: r = 1;
        for (; a != NIL; a = cdr(a)) if (mul_ovf(r, num(car(a)), &r)) die("integer overflow in *");
        return mkint(r);
    case P_SUB:
        if (cdr(a) == NIL) return mkint(-num(x));
        r = num(x);
        for (a = cdr(a); a != NIL; a = cdr(a)) if (__builtin_sub_overflow(r, num(car(a)), &r)) die("integer overflow in -");
        return mkint(r);
    case P_QUOTIENT: case P_REMAINDER: case P_MODULO: {
        i64 p = num(x), q = num(y);
        if (q == 0) die("division by zero");
        if (id == P_QUOTIENT) return mkint(p / q);
        if (id == P_REMAINDER) return mkint(p % q);
        i64 m = p % q;
        return mkint(m != 0 && (m < 0) != (q < 0) ? m + q : m);
    }
    case P_NUMEQ: return mkbool(cmp_chain(a, 0));
    case P_LT: return mkbool(cmp_chain(a, 1));
    case P_GT: return mkbool(cmp_chain(a, 2));
    case P_LE: return mkbool(cmp_chain(a, 3));
    case P_GE: return mkbool(cmp_chain(a, 4));
    case P_MIN: case P_MAX: {
        V best = x; num(x);
        for (a = cdr(a); a != NIL; a = cdr(a))
            if (id == P_MIN ? num(car(a)) < best->u.i : num(car(a)) > best->u.i) best = car(a);
        return best;
    }
    case P_ABS: return num(x) < 0 ? mkint(-x->u.i) : x;
    case P_CONS: return cons(x, y);
    case P_CAR: return car(pair(x));
    case P_CDR: return cdr(pair(x));
    case P_CADR: return car(pair(cdr(pair(x))));
    case P_CDDR: return cdr(pair(cdr(pair(x))));
    case P_CAAR: return car(pair(car(pair(x))));
    case P_CADDR: return car(pair(cdr(pair(cdr(pair(x))))));
    case P_SETCAR: car(pair(x)) = y; return UNSPEC;
    case P_SETCDR: cdr(pair(x)) = y; return UNSPEC;
    case P_LIST: return a;
    case P_LENGTH: { int n = 0; for (; x->t == T_PAIR; x = cdr(x)) n++; if (x != NIL) die("length: not a list"); return mkint(n); }
    case P_APPEND: {
        if (a == NIL) return NIL;
        V rev = reverse(a), res = car(rev);
        for (rev = cdr(rev); rev != NIL; rev = cdr(rev)) res = append2(car(rev), res);
        return res;
    }
    case P_REVERSE: return reverse(x);
    case P_NULLP: return mkbool(x == NIL);
    case P_PAIRP: return mkbool(x->t == T_PAIR);
    case P_SYMBOLP: return mkbool(x->t == T_SYM);
    case P_STRINGP: return mkbool(x->t == T_STR);
    case P_CHARP: return mkbool(x->t == T_CHAR);
    case P_NUMBERP: return mkbool(x->t == T_INT);
    case P_PROCEDUREP: return mkbool(x->t == T_PRIM || x->t == T_CLOSURE);
    case P_MACROP: return mkbool(x->t == T_MACRO);
    case P_EOFP: return mkbool(x == EOFV);
    case P_EQ: return mkbool(x == y || (x->t == T_INT && y->t == T_INT && x->u.i == y->u.i));
    case P_EQV: return mkbool(eqv(x, y));
    case P_EQUAL: return mkbool(equal(x, y));
    case P_NOT: return mkbool(x == FALSE);
    case P_STRLEN: return mkint(check(x, T_STR, "a string")->u.s.n);
    case P_STRREF: {
        i64 i = num(y);
        if (i < 0 || i >= check(x, T_STR, "a string")->u.s.n) die("string-ref: index %v out of range", y);
        return &chars[(unsigned char)x->u.s.s[i]];
    }
    case P_SUBSTRING: {
        int n = check(x, T_STR, "a string")->u.s.n;
        i64 s = num(y), e = cdr(cdr(a)) != NIL ? num(car(cdr(cdr(a)))) : n;
        if (s < 0 || e > n || s > e) die("substring: range out of bounds");
        return mkstr(x->u.s.s + s, (int)(e - s));
    }
    case P_STRAPPEND: {
        Buf b = {0};
        for (; a != NIL; a = cdr(a)) { V s = check(car(a), T_STR, "a string"); put(&b, s->u.s.s, s->u.s.n); }
        return mkstr(b.p ? b.p : "", b.n);
    }
    case P_STR2LIST: {
        V l = NIL;
        for (int i = check(x, T_STR, "a string")->u.s.n - 1; i >= 0; i--) l = cons(&chars[(unsigned char)x->u.s.s[i]], l);
        return l;
    }
    case P_LIST2STR: {
        Buf b = {0};
        for (; x->t == T_PAIR; x = cdr(x)) putc_(&b, (char)check(car(x), T_CHAR, "a character")->u.i);
        return mkstr(b.p ? b.p : "", b.n);
    }
    case P_STR2SYM: return intern(check(x, T_STR, "a string")->u.s.s, x->u.s.n);
    case P_SYM2STR: return mkstr(check(x, T_SYM, "a symbol")->u.sym.s, x->u.sym.n);
    case P_NUM2STR: {
        int radix = y ? (int)num(y) : 10;
        if (radix < 2 || radix > 36) die("number->string: bad radix %v", y);
        Buf b = {0};
        put_int(&b, num(x), radix);
        return mkstr(b.p, b.n);
    }
    case P_STR2NUM: {
        int radix = y ? (int)num(y) : 10;
        if (radix < 2 || radix > 36) die("string->number: bad radix %v", y);
        check(x, T_STR, "a string");
        return parse_int(x->u.s.s, x->u.s.n, radix, &r) ? mkint(r) : FALSE;
    }
    case P_CHAR2INT: return mkint(check(x, T_CHAR, "a character")->u.i);
    case P_INT2CHAR: return &chars[num(x) & 255];
    case P_DISPLAY: write_value(&out, x, 1); return UNSPEC;
    case P_WRITE: write_value(&out, x, 0); return UNSPEC;
    case P_NEWLINE: putc_(&out, '\n'); return UNSPEC;
    case P_PRINT:
        for (; a != NIL; a = cdr(a)) { write_value(&out, car(a), 1); if (cdr(a) != NIL) putc_(&out, ' '); }
        putc_(&out, '\n');
        return UNSPEC;
    case P_INPUT:
        if (!input_port) { const char *s; int n; plat_input(&s, &n); input_port = mkport(s, n, 2); }
        return input_port;
    case P_OPENSTR: check(x, T_STR, "a string"); return mkport(x->u.s.s, x->u.s.n, 3);
    case P_READ: {   /* (read port), or (read): the next form of this program */
        V p = x ? port_arg(x) : program_port;
        int line = cur_line, file = cur_file;
        V d = read_datum(p);
        cur_line = line; cur_file = file;
        if (d == CLOSE) die("read: unexpected )");
        if (d == DOT) die("read: unexpected .");
        return d;
    }
    case P_READCHAR: { int c = getc_(port_arg(x)); return c < 0 ? EOFV : &chars[c]; }
    case P_PEEKCHAR: { int c = peekc(port_arg(x)); return c < 0 ? EOFV : &chars[c]; }
    case P_GENSYM: {   /* an uninterned symbol: no other symbol is eq? to it */
        Buf b = {0};
        puts_(&b, "g");
        put_int(&b, ++nsym, 10);
        V g = mk(T_SYM); g->u.sym.s = b.p; g->u.sym.n = b.n;
        return g;
    }
    case P_ERROR: {
        Buf b = {0};
        write_value(&b, x, 1);
        for (a = cdr(a); a != NIL; a = cdr(a)) { putc_(&b, ' '); write_value(&b, car(a), 0); }
        die("%s", b.p);
    }
    case P_SETRM: {
        int c = (int)check(x, T_CHAR, "a character")->u.i;
        if (y != FALSE && y->t != T_CLOSURE && y->t != T_PRIM) die("set-reader-macro!: not a procedure: %v", y);
        rmacro[c] = y == FALSE ? 0 : y;
        return UNSPEC;
    }
    case P_MKTABLE: return mktable(16);
    case P_TABREF: {
        V v = tab_get(check(x, T_TABLE, "a table"), y);
        if (v) return v;
        if (cdr(cdr(a)) != NIL) return car(cdr(cdr(a)));
        die("table-ref: no key %v", y);
    }
    case P_TABSET: tab_set(check(x, T_TABLE, "a table"), y, car(cdr(cdr(a)))); return UNSPEC;
    case P_TABHAS: return mkbool(tab_get(check(x, T_TABLE, "a table"), y) != 0);
    case P_TABCOUNT: return mkint(check(x, T_TABLE, "a table")->u.tab.n);
    case P_TABKEYS: {
        V l = NIL;
        check(x, T_TABLE, "a table");
        for (int i = x->u.tab.cap - 1; i >= 0; i--) if (x->u.tab.keys[i]) l = cons(x->u.tab.keys[i], l);
        return l;
    }
    }
    die("unknown primitive");
}

/* --------------------------------------------------------------- collector */

static V *mark_stack;
static int mark_sp, mark_cap;

static void mark_push(V v) {
    if (!v || v->mark) return;
    v->mark = 1;
    if (mark_sp == mark_cap) {   /* grow (the old stack is simply left behind) */
        int cap = mark_cap ? mark_cap * 2 : 1 << 16;
        V *ns = alloc(sizeof(V) * (unsigned long)cap);
        for (int i = 0; i < mark_sp; i++) ns[i] = mark_stack[i];
        mark_stack = ns; mark_cap = cap;
    }
    mark_stack[mark_sp++] = v;
}

static void gc(V x, V env) {
    mark_push(x); mark_push(env);
    for (int i = 0; i < sp; i++) { mark_push(stack[i].a); mark_push(stack[i].b); mark_push(stack[i].c); }
    for (int i = 0; i < NSYMB; i++) for (V y = symtab[i]; y; y = y->u.sym.next) mark_push(y);
    for (int i = 0; i < 256; i++) mark_push(rmacro[i]);
    for (int i = 0; i < NPRIMS; i++) mark_push(prim_obj[i]);
    mark_push(input_port); mark_push(program_port);
    while (mark_sp) {
        V v = mark_stack[--mark_sp];
        switch (v->t) {
        case T_PAIR: mark_push(v->u.p.car); mark_push(v->u.p.cdr); break;
        case T_SYM: mark_push(v->u.sym.global); mark_push(v->u.sym.next); break;
        case T_CLOSURE: mark_push(v->u.clo.params); mark_push(v->u.clo.body);
                        mark_push(v->u.clo.env); mark_push(v->u.clo.name); break;
        case T_MACRO: mark_push(v->u.mac); break;
        case T_TABLE:
            for (int i = 0; i < v->u.tab.cap; i++) { mark_push(v->u.tab.keys[i]); mark_push(v->u.tab.vals[i]); }
            break;
        }
    }
    long live = 0;
    for (int c = 0; c < nchunks; c++)
        for (int i = 0; i < CHUNK; i++) {
            V v = &chunks[c][i];
            if (v->mark) { v->mark = 0; live++; }
            else if (v->t != T_FREE) { v->t = T_FREE; v->u.p.car = free_list; free_list = v; }
        }
    /* Static objects (nil, chars, ...) were marked too; unmark them. */
    nil_.mark = true_.mark = false_.mark = eof_.mark = unspec_.mark = close_.mark = dot_.mark = 0;
    for (int i = 0; i < 256; i++) chars[i].mark = 0;
    allocated = 0;
    gc_threshold = live > GC_MIN ? live : GC_MIN;   /* collect again after as many new cells as are live */
    gc_wanted = 0;
}

/* ------------------------------------------------------------------ driver */

static void init(void) {
    nil_.t = T_NIL; true_.t = T_TRUE; false_.t = T_FALSE; eof_.t = T_EOF; unspec_.t = T_UNSPEC;
    close_.t = T_UNSPEC; dot_.t = T_UNSPEC;
    for (int i = 0; i < 256; i++) { chars[i].t = T_CHAR; chars[i].u.i = i; }
    static const struct { const char *name; int id; } specials[] = {
        { "quote", S_QUOTE }, { "quasiquote", S_QUASI }, { "unquote", S_UNQUOTE },
        { "unquote-splicing", S_SPLICE }, { "if", S_IF }, { "define", S_DEFINE }, { "set!", S_SET },
        { "lambda", S_LAMBDA }, { "macro", S_MACRO }, { "begin", S_BEGIN },
    };
    for (unsigned i = 0; i < sizeof specials / sizeof specials[0]; i++) sym(specials[i].name)->u.sym.special = specials[i].id;
    s_quote = sym("quote"); s_quasi = sym("quasiquote"); s_unquote = sym("unquote"); s_splice = sym("unquote-splicing");
    static const struct { const char *name; int min, max; } prims[] = {
#define X(id, name, min, max) { name, min, max },
        PRIMS(X)
#undef X
    };
    for (int i = 0; i < NPRIMS; i++) {
        V p = mk(T_PRIM);
        p->u.prim.name = prims[i].name; p->u.prim.id = i;
        p->u.prim.min = prims[i].min; p->u.prim.max = prims[i].max;
        prim_obj[i] = p;
        sym(prims[i].name)->u.sym.global = p;
    }
}

/* Read and evaluate one form at a time, so that each form can change how
 * the rest of the file is read. */
static void load(V port) {
    V saved = program_port;
    program_port = port;
    for (;;) {
        V d = read_datum(port);
        if (d == EOFV) break;
        if (d == CLOSE) { cur_line = port->u.port.line; cur_file = port->u.port.file; die("unexpected )"); }
        if (d == DOT) { cur_line = port->u.port.line; cur_file = port->u.port.file; die("unexpected ."); }
        run(d, NIL);
    }
    program_port = saved;
}

void jacket_run(const char *name, const char *src, int len) {
    init();
    files[1] = name;
    load(mkport((const char *)prelude_jkt, (int)prelude_jkt_len, 0));
    load(mkport(src, len, 1));
    flush();
}
