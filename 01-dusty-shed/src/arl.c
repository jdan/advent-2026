/* アレイラング (ARRAYLANG) — a tiny APL/K-flavoured array language.
 *
 * Every value is a flat vector of 64-bit integers (a scalar is a vector of
 * length one marked as a scalar). Expressions evaluate right to left with no
 * operator precedence. Primitives are katakana, variable names are hiragana.
 *
 * Freestanding C: no libc. Memory comes from a bump arena that is never freed;
 * a program runs once and exits.
 */
#include "arl.h"

typedef long long i64;
typedef unsigned long long u64;

/* ---------------------------------------------------------------- memory */

#define HEAP_SIZE (32u << 20)
static unsigned char heap[HEAP_SIZE];
static unsigned long hp;

static int cur_line = 1;
static void out(const char *s, int n) { plat_write(s, n); }
static void outs(const char *s) { int n = 0; while (s[n]) n++; out(s, n); }
static void outi(i64 v) {
    char buf[24]; int i = 24; u64 u = v < 0 ? -(u64)v : (u64)v;
    do { buf[--i] = '0' + u % 10; u /= 10; } while (u);
    if (v < 0) buf[--i] = '-';
    out(buf + i, 24 - i);
}

_Noreturn static void die(const char *msg) {
    outs("エラー (line "); outi(cur_line); outs("): "); outs(msg); outs("\n");
    plat_fail();
}

static void *alloc(unsigned long n) {
    n = (n + 7) & ~7ul;
    if (hp + n > HEAP_SIZE) die("out of memory");
    void *p = heap + hp; hp += n; return p;
}

/* ---------------------------------------------------------------- values */

typedef struct { i64 *d; int n; int scalar; } V;

static V mkv(int n) { V v; v.d = alloc(sizeof(i64) * (n ? n : 1)); v.n = n; v.scalar = 0; return v; }
static V mks(i64 x) { V v = mkv(1); v.d[0] = x; v.scalar = 1; return v; }

/* ------------------------------------------------------------- codepoints */

enum {
    K_ASSIGN = 0x30CF, /* ハ  name ハ expr      */
    K_READ   = 0x30E8, /* ヨ  read stdin        */
    K_REDUCE = 0x30FC, /* ー  reduce adverb     */
    K_SCAN   = 0x30FD, /* ヽ  scan adverb       */
    K_NOTE   = 0x203B, /* ※  comment           */
    K_MAX    = 0x30DE, /* マ */
    K_MIN    = 0x30DF, /* ミ */
    K_IOTA   = 0x30CA, /* ナ */
    K_REV    = 0x30EA, /* リ */
    K_COUNT  = 0x30AB, /* カ */
    K_UNIQ   = 0x30E6, /* ユ */
    K_UP     = 0x30A2, /* ア */
    K_DOWN   = 0x30C0, /* ダ */
    K_TAKE   = 0x30C8, /* ト */
    K_DROP   = 0x30C9, /* ド */
    K_INDEX  = 0x30A4, /* イ */
    K_SORT   = 0x30BD, /* ソ */
};

static int is_verb(int c) {
    switch (c) {
    case '+': case '-': case '*': case '%': case '=': case '<': case '>':
    case K_MAX: case K_MIN: case K_IOTA: case K_REV: case K_COUNT: case K_UNIQ:
    case K_UP: case K_DOWN: case K_TAKE: case K_DROP: case K_INDEX: case K_SORT:
        return 1;
    }
    return 0;
}
static int is_hiragana(int c) { return c >= 0x3041 && c <= 0x309F; }

/* ------------------------------------------------------------------ lexer */

enum { T_END, T_NL, T_NUM, T_NAME, T_VERB, T_ADV, T_ASSIGN, T_READ, T_LP, T_RP };

typedef struct {
    const unsigned char *s; int n, pos, line;
    int t;            /* current token type */
    int cp;           /* verb/adverb codepoint */
    i64 num;
    int ns, nl;       /* name start/len (bytes into s) */
} Lexer;

static Lexer L;

static int decode(int *len) {
    const unsigned char *p = L.s + L.pos; int rem = L.n - L.pos;
    if (p[0] < 0x80) { *len = 1; return p[0]; }
    if ((p[0] & 0xE0) == 0xC0 && rem >= 2) { *len = 2; return ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); }
    if ((p[0] & 0xF0) == 0xE0 && rem >= 3) { *len = 3; return ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); }
    if ((p[0] & 0xF8) == 0xF0 && rem >= 4) { *len = 4; return ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); }
    die("invalid UTF-8");
}

static int digit(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 0xFF10 && c <= 0xFF19) return c - 0xFF10; /* fullwidth ０-９ */
    return -1;
}

static void next(void) {
    int len, c;
    for (;;) {
        if (L.pos >= L.n) { L.t = T_END; cur_line = L.line; return; }
        c = decode(&len);
        if (c == ' ' || c == '\t' || c == '\r' || c == 0x3000 /* 　 */) { L.pos += len; continue; }
        if (c == K_NOTE) { while (L.pos < L.n && L.s[L.pos] != '\n') L.pos++; continue; }
        break;
    }
    cur_line = L.line;
    if (c == '\n') { L.pos++; L.line++; L.t = T_NL; return; }
    int neg = 0;
    if (c == 0xAF /* ¯ */) {
        L.pos += len; neg = 1;
        if (L.pos >= L.n || digit(decode(&len)) < 0) die("¯ must be followed by a number");
        c = decode(&len);
    }
    if (digit(c) >= 0) {
        i64 v = 0;
        while (L.pos < L.n && digit(c = decode(&len)) >= 0) { v = v * 10 + digit(c); L.pos += len; }
        L.t = T_NUM; L.num = neg ? -v : v; return;
    }
    if (is_hiragana(c)) {
        L.ns = L.pos;
        while (L.pos < L.n && is_hiragana(decode(&len))) L.pos += len;
        L.nl = L.pos - L.ns; L.t = T_NAME; return;
    }
    L.pos += len;
    if (c >= 0xFF01 && c <= 0xFF5E) c -= 0xFEE0;  /* fullwidth ＋－（） etc. -> ASCII */
    if (c == 0xD7) c = '*';               /* × */
    if (c == 0xF7) c = '%';               /* ÷ */
    if (c == '(') { L.t = T_LP; return; }
    if (c == ')') { L.t = T_RP; return; }
    if (c == K_ASSIGN) { L.t = T_ASSIGN; return; }
    if (c == K_READ) { L.t = T_READ; return; }
    if (c == K_REDUCE || c == K_SCAN) { L.t = T_ADV; L.cp = c; return; }
    if (is_verb(c)) { L.t = T_VERB; L.cp = c; return; }
    die("unknown character");
}

/* -------------------------------------------------------------- variables */

typedef struct Var { const unsigned char *name; int len; V val; struct Var *next; } Var;
static Var *vars;

static Var *find(int ns, int nl) {
    for (Var *v = vars; v; v = v->next)
        if (v->len == nl) {
            int i = 0; while (i < nl && v->name[i] == L.s[ns + i]) i++;
            if (i == nl) return v;
        }
    return 0;
}

/* ---------------------------------------------------------------- helpers */

/* Open-addressing hash from i64 -> slot index, used by ユ and カ. */
typedef struct { i64 *keys; int *vals; int cap; } Map;
static Map map_new(int n) {
    Map m; m.cap = 16; while (m.cap < n * 2) m.cap <<= 1;
    m.keys = alloc(sizeof(i64) * m.cap); m.vals = alloc(sizeof(int) * m.cap);
    for (int i = 0; i < m.cap; i++) m.vals[i] = -1;
    return m;
}
static int *map_slot(Map *m, i64 k) {
    u64 h = (u64)k * 0x9E3779B97F4A7C15ull;
    for (unsigned i = (unsigned)(h >> 32) & (m->cap - 1);; i = (i + 1) & (m->cap - 1))
        if (m->vals[i] < 0 || m->keys[i] == k) { m->keys[i] = k; return &m->vals[i]; }
}

/* Stable merge sort of indices by value. dir = 1 ascending, -1 descending. */
static V grade(V x, int dir) {
    int n = x.n; V r = mkv(n), t = mkv(n);
    for (int i = 0; i < n; i++) r.d[i] = i;
    for (int w = 1; w < n; w *= 2) {
        for (int lo = 0; lo < n; lo += 2 * w) {
            int mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            int a = lo, b = mid, k = lo;
            while (a < mid && b < hi) {
                i64 va = x.d[r.d[a]], vb = x.d[r.d[b]];
                t.d[k++] = (dir > 0 ? vb < va : vb > va) ? r.d[b++] : r.d[a++];
            }
            while (a < mid) t.d[k++] = r.d[a++];
            while (b < hi) t.d[k++] = r.d[b++];
        }
        V s = r; r = t; t = s;
    }
    return r;
}

static int pervasive(int c) {
    return c == '+' || c == '-' || c == '*' || c == '%' || c == '=' || c == '<' || c == '>' || c == K_MAX || c == K_MIN;
}

static i64 scalar2(int c, i64 a, i64 b) {
    switch (c) {
    case '+': return a + b;
    case '-': return a - b;
    case '*': return a * b;
    case '%': {
        if (b == 0) die("division by zero");
        i64 q = a / b; if (a % b != 0 && ((a < 0) != (b < 0))) q--; return q;
    }
    case '=': return a == b;
    case '<': return a < b;
    case '>': return a > b;
    case K_MAX: return a > b ? a : b;
    case K_MIN: return a < b ? a : b;
    }
    die("not a scalar verb");
}

static i64 as_int(V x, const char *what) {
    if (x.n != 1) die(what);
    return x.d[0];
}

/* ------------------------------------------------------------- primitives */

static V apply1(int c, V x) {
    V r;
    switch (c) {
    case '-':
        r = mkv(x.n); r.scalar = x.scalar;
        for (int i = 0; i < x.n; i++) r.d[i] = -x.d[i];
        return r;
    case K_IOTA: {
        i64 n = as_int(x, "ナ needs a single number");
        if (n < 0 || n > (1 << 28)) die("ナ: bad length");
        r = mkv((int)n); for (int i = 0; i < n; i++) r.d[i] = i; return r;
    }
    case K_REV:
        r = mkv(x.n); r.scalar = x.scalar;
        for (int i = 0; i < x.n; i++) r.d[i] = x.d[x.n - 1 - i];
        return r;
    case K_COUNT: return mks(x.n);
    case K_UNIQ: {
        Map m = map_new(x.n); r = mkv(x.n); int k = 0;
        for (int i = 0; i < x.n; i++) { int *s = map_slot(&m, x.d[i]); if (*s < 0) { *s = k; r.d[k++] = x.d[i]; } }
        r.n = k; return r;
    }
    case K_UP: return grade(x, 1);
    case K_DOWN: return grade(x, -1);
    case K_SORT: {
        V g = grade(x, 1); r = mkv(x.n);
        for (int i = 0; i < x.n; i++) r.d[i] = x.d[g.d[i]];
        return r;
    }
    case K_TAKE:
        if (x.n == 0) die("ト: empty");
        return mks(x.d[0]);
    }
    die("verb has no one-argument form");
}

static V apply2(int c, V x, V y) {
    V r;
    if (pervasive(c)) {
        if (x.n != y.n && x.n != 1 && y.n != 1) die("length mismatch");
        int n = x.n == 1 ? y.n : x.n;
        r = mkv(n); r.scalar = x.scalar && y.scalar;
        for (int i = 0; i < n; i++)
            r.d[i] = scalar2(c, x.d[x.n == 1 ? 0 : i], y.d[y.n == 1 ? 0 : i]);
        return r;
    }
    switch (c) {
    case K_COUNT: { /* x カ y : how many times each x occurs in y */
        Map m = map_new(y.n); int *cnt = alloc(sizeof(int) * (y.n + 1)); int k = 0;
        for (int i = 0; i < y.n; i++) { int *s = map_slot(&m, y.d[i]); if (*s < 0) { *s = k; cnt[k++] = 0; } cnt[*s]++; }
        r = mkv(x.n); r.scalar = x.scalar;
        for (int i = 0; i < x.n; i++) { int s = *map_slot(&m, x.d[i]); r.d[i] = s < 0 ? 0 : cnt[s]; }
        return r;
    }
    case K_TAKE: case K_DROP: {
        i64 n = as_int(x, "ト/ド need a single number on the left");
        i64 a = n < 0 ? -n : n; if (a > y.n) a = y.n;
        int keep = c == K_TAKE ? (int)a : y.n - (int)a;
        int start = (c == K_TAKE) == (n >= 0) ? 0 : y.n - keep;
        r = mkv(keep);
        for (int i = 0; i < keep; i++) r.d[i] = y.d[start + i];
        return r;
    }
    case K_INDEX: /* x イ i : elements of x at indices i */
        r = mkv(y.n); r.scalar = y.scalar;
        for (int i = 0; i < y.n; i++) {
            i64 j = y.d[i]; if (j < 0) j += x.n;
            if (j < 0 || j >= x.n) die("イ: index out of range");
            r.d[i] = x.d[j];
        }
        return r;
    }
    die("verb has no two-argument form");
}

static V adverb(int adv, int c, V x) {
    if (!pervasive(c)) die("ー and ヽ only work with arithmetic/comparison verbs");
    if (adv == K_REDUCE) {
        if (x.n == 0) {
            if (c == '+') return mks(0);
            if (c == '*') return mks(1);
            die("ー: empty reduce");
        }
        i64 a = x.d[0];
        for (int i = 1; i < x.n; i++) a = scalar2(c, a, x.d[i]);
        return mks(a);
    }
    V r = mkv(x.n);
    for (int i = 0; i < x.n; i++) r.d[i] = i ? scalar2(c, r.d[i - 1], x.d[i]) : x.d[0];
    return r;
}

/* ------------------------------------------------------------------ input */

static int have_input; static V input;

static V read_input(void) {
    if (have_input) return input;
    const char *s; int n; plat_input(&s, &n);
    int cap = 16, k = 0; i64 *d = alloc(sizeof(i64) * cap);
    for (int i = 0; i < n;) {
        int neg = 0;
        while (i < n && !(s[i] >= '0' && s[i] <= '9')) { neg = s[i] == '-'; i++; }
        if (i >= n) break;
        i64 v = 0; while (i < n && s[i] >= '0' && s[i] <= '9') v = v * 10 + (s[i++] - '0');
        if (k == cap) { i64 *nd = alloc(sizeof(i64) * cap * 2); for (int j = 0; j < k; j++) nd[j] = d[j]; d = nd; cap *= 2; }
        d[k++] = neg ? -v : v;
    }
    input.d = d; input.n = k; input.scalar = 0; have_input = 1;
    return input;
}

/* ----------------------------------------------------------------- parser
 *
 *   expr := verb [adv] expr          monadic
 *         | name ハ expr              assignment
 *         | noun [verb expr]         dyadic
 *   noun := num+ | name | ヨ | ( expr )
 *
 * Evaluation happens during parsing. Because the right operand is parsed
 * (and therefore evaluated) after the left noun, side effects run left to
 * right, but the result is exactly right-to-left APL semantics.
 */

static V expr(void);

static V noun(void) {
    V v;
    switch (L.t) {
    case T_NUM: {
        int cap = 8, n = 0; i64 *d = alloc(sizeof(i64) * cap);
        while (L.t == T_NUM) {
            if (n == cap) { i64 *nd = alloc(sizeof(i64) * cap * 2); for (int j = 0; j < n; j++) nd[j] = d[j]; d = nd; cap *= 2; }
            d[n++] = L.num; next();
        }
        v.d = d; v.n = n; v.scalar = n == 1; return v;
    }
    case T_NAME: {
        Var *var = find(L.ns, L.nl);
        if (!var) die("undefined name");
        next(); return var->val;
    }
    case T_READ: next(); return read_input();
    case T_LP:
        next(); v = expr();
        if (L.t != T_RP) die("expected )");
        next(); return v;
    }
    die("expected a value");
}

static V expr(void) {
    if (L.t == T_VERB) {
        int c = L.cp; next();
        if (L.t == T_ADV) { int a = L.cp; next(); return adverb(a, c, expr()); }
        return apply1(c, expr());
    }
    if (L.t == T_NAME) {
        Lexer save = L; int ns = L.ns, nl = L.nl; next();
        if (L.t == T_ASSIGN) {
            next(); V v = expr();
            Var *var = find(ns, nl);
            if (!var) { var = alloc(sizeof(Var)); var->name = L.s + ns; var->len = nl; var->next = vars; vars = var; }
            var->val = v; return v;
        }
        L = save;
    }
    V x = noun();
    if (L.t == T_VERB) {
        int c = L.cp; next();
        if (L.t == T_ADV) die("adverbs take only a right argument");
        return apply2(c, x, expr());
    }
    if (L.t == T_NUM || L.t == T_NAME || L.t == T_READ || L.t == T_LP)
        die("two values next to each other (missing a verb?)");
    return x;
}

static void print(V v) {
    for (int i = 0; i < v.n; i++) { if (i) out(" ", 1); outi(v.d[i]); }
    out("\n", 1);
}

void arl_run(const char *src, int len) {
    L.s = (const unsigned char *)src; L.n = len; L.pos = 0; L.line = 1;
    next();
    while (L.t != T_END) {
        if (L.t == T_NL) { next(); continue; }
        int silent = 0;
        if (L.t == T_NAME) { Lexer save = L; next(); silent = L.t == T_ASSIGN; L = save; }
        V v = expr();
        if (L.t != T_NL && L.t != T_END) die(L.t == T_RP ? "unmatched )" : "unexpected token");
        if (!silent) print(v);
    }
}
