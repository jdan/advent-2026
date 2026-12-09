/* Jot: an array language in the APL family, which you can write in APL's
 * glyphs or in English.
 *
 *   board ← ⍞                    board is input
 *   +/ , board = '#'             sum ravel board equal '#'
 *
 * Every glyph has English names (aliases), which the lexer turns back into
 * the glyph, so the two spellings are one language. `jot --terse` goes the
 * other way: glyphs, one-letter names, no comments.
 *
 * Arrays are flat (no nesting) and hold either numbers (doubles) or
 * characters, in any rank. Functions take one or two arrays; operators
 * take functions (or arrays) and make functions. Evaluation is APL's:
 * right to left, no precedence. Index origin is 0.
 *
 * Freestanding C: no libc. Memory is a static heap with free lists, and
 * arrays are reference counted (a fixpoint over a big grid makes a lot of
 * garbage). Dfns may not call themselves: each call is a C call, and the
 * wasm stack is small.
 */
#include <stdint.h>
#include "jot.h"

typedef int64_t i64;
typedef uint64_t u64;
typedef uint32_t u32;

static void mcopy(void *d, const void *s, unsigned long n) { __builtin_memmove(d, s, n); }
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int seq(const char *a, int an, const char *b, int bn) {
    if (an != bn) return 0;
    for (int i = 0; i < an; i++) if (a[i] != b[i]) return 0;
    return 1;
}

/* ------------------------------------------------------------ memory */

/* Blocks of 2^k bytes, with a 16-byte header holding k, and a free list
 * for each size. */
static unsigned char heap[1024u << 20] __attribute__((aligned(16)));
static unsigned long heap_used;
static void *free_list[64];
static _Noreturn void die(const char *msg);

static void *zalloc(unsigned long n) {
    int k = 5;
    while ((1ul << k) < n + 16) k++;
    unsigned char *p;
    if (free_list[k]) { p = free_list[k]; free_list[k] = *(void **)p; }
    else {
        if (heap_used + (1ul << k) > sizeof heap) die("out of memory (Jot has 1 GB)");
        p = heap + heap_used; heap_used += 1ul << k;
    }
    *(int *)p = k;
    return p + 16;
}
static void *zcalloc(unsigned long n) { unsigned char *p = zalloc(n); for (unsigned long i = 0; i < n; i++) p[i] = 0; return p; }
static void zfree(void *q) {
    unsigned char *p = (unsigned char *)q - 16;
    int k = *(int *)p;
    *(void **)p = free_list[k]; free_list[k] = p;
}

/* ------------------------------------------------------------ output and errors */

typedef struct { char *b; int n, cap; } Buf;
static void bput(Buf *b, const char *s, int n) {
    if (b->n + n > b->cap) {
        int nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->n + n) nc *= 2;
        char *nb = zalloc((unsigned long)nc);
        if (b->n) mcopy(nb, b->b, (unsigned long)b->n);
        if (b->b) zfree(b->b);
        b->b = nb; b->cap = nc;
    }
    mcopy(b->b + b->n, s, (unsigned long)n); b->n += n;
}
static void bs(Buf *b, const char *s) { bput(b, s, slen(s)); }
static void bflush(Buf *b) { if (b->n) plat_write(b->b, b->n); b->n = 0; }
static void butf8(Buf *b, u32 c) {
    char t[4]; int n;
    if (c < 0x80) { t[0] = (char)c; n = 1; }
    else if (c < 0x800) { t[0] = (char)(0xC0 | c >> 6); t[1] = (char)(0x80 | (c & 63)); n = 2; }
    else if (c < 0x10000) { t[0] = (char)(0xE0 | c >> 12); t[1] = (char)(0x80 | ((c >> 6) & 63)); t[2] = (char)(0x80 | (c & 63)); n = 3; }
    else { t[0] = (char)(0xF0 | c >> 18); t[1] = (char)(0x80 | ((c >> 12) & 63)); t[2] = (char)(0x80 | ((c >> 6) & 63)); t[3] = (char)(0x80 | (c & 63)); n = 4; }
    bput(b, t, n);
}

static Buf out;                 /* what the program prints */
static const char *file_name = "?";
static int cur_line;
static char eb[1024]; static int en;
static void ew(const char *s, int n) { while (n-- > 0 && en < (int)sizeof eb - 2) eb[en++] = *s++; }
static void es(const char *s) { ew(s, slen(s)); }
static void ei(i64 v) {
    char t[24]; int n = 0; u64 u = v < 0 ? (u64)-v : (u64)v;
    do t[n++] = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) es("-");
    while (n) ew(&t[--n], 1);
}
static void err_begin(void) { en = 0; es(file_name); es(":"); ei(cur_line); es(": "); }
static _Noreturn void err_end(void) { ew("\n", 1); bflush(&out); plat_write(eb, en); plat_fail(); }
static _Noreturn void die(const char *msg) { err_begin(); es(msg); err_end(); }

/* ------------------------------------------------------------ numbers */

static double vfloor(double x) { return __builtin_floor(x); }
static int is_int(double x) { return x == vfloor(x) && x > -9.2e18 && x < 9.2e18; }
static const double p10[] = { 1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12,
    1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22 };

static const double LN2 = 0.69314718055994530942;
static double vexp(double x) {
    if (x != x) return x;
    if (x > 709.8) return 1.0 / 0.0;
    if (x < -745.2) return 0;
    double k = vfloor(x / LN2 + 0.5), r = x - k * LN2;
    double term = 1, sum = 1;
    for (int i = 1; i < 30; i++) { term *= r / i; sum += term; if (term < 1e-17 * sum && term > -1e-17 * sum) break; }
    /* times 2^k, in steps that stay in range */
    while (k > 1000) { sum *= 1.0715086071862673e301; k -= 1000; }
    while (k < -1000) { sum *= 9.332636185032189e-302; k += 1000; }
    union { double d; u64 u; } s; s.u = (u64)((i64)k + 1023) << 52;
    return sum * s.d;
}
static double vlog(double x) {
    if (x < 0 || x != x) return 0.0 / 0.0;
    if (x == 0) return -1.0 / 0.0;
    if (x == 1.0 / 0.0) return x;
    union { double d; u64 u; } v; v.d = x;
    int e = (int)((v.u >> 52) & 0x7ff);
    if (e == 0) return vlog(x * 4503599627370496.0) - 52 * LN2;   /* subnormal */
    e -= 1023;
    v.u = (v.u & ~(0x7ffull << 52)) | (1023ull << 52);   /* in [1, 2) */
    double m = v.d;
    if (m > 1.4142135623730951) { m /= 2; e++; }
    double s = (m - 1) / (m + 1), s2 = s * s, term = s, sum = 0;
    for (int i = 1; i < 60; i += 2) { sum += term / i; term *= s2; }
    return 2 * sum + e * LN2;
}
static double vpow(double x, double y) {
    if (is_int(y) && y < 2147483648.0 && y > -2147483648.0) {
        i64 n = (i64)y; int neg = n < 0; if (neg) n = -n;
        double r = 1, b = x;
        while (n) { if (n & 1) r *= b; b *= b; n >>= 1; }
        return neg ? 1 / r : r;
    }
    if (y == 0.5) return __builtin_sqrt(x);
    if (x < 0) die("a negative number to a fractional power");
    if (x == 0) return y > 0 ? 0 : 1.0 / 0.0;
    return vexp(y * vlog(x));
}

/* Numbers as APL writes them: ¯ for minus, up to 10 significant digits. */
static int fmt_num(double x, char *b) {
    int k = 0;
    if (x != x) { mcopy(b, "NaN", 3); return 3; }
    if (x < 0) { mcopy(b, "\xc2\xaf", 2); k = 2; x = -x; }
    if (x == 1.0 / 0.0) { mcopy(b + k, "\xe2\x88\x9e", 3); return k + 3; }
    if (x == vfloor(x) && x < 1e16) {
        u64 u = (u64)x; char t[24]; int n = 0;
        do t[n++] = (char)('0' + u % 10); while (u /= 10);
        while (n) b[k++] = t[--n];
        return k;
    }
    int e = 0;   /* x = m × 10^e, 1 ≤ m < 10 */
    double m = x;
    while (m >= 10) { m /= 10; e++; }
    while (m < 1) { m *= 10; e--; }
    if (e >= -6 && e < 16) {
        int dec = 9 - e; if (dec > 15) dec = 15; if (dec < 0) dec = 0;
        double scaled = vfloor(x * p10[dec] + 0.5);
        u64 u = (u64)scaled; char t[40]; int n = 0;
        for (int i = 0; i < dec; i++) { t[n++] = (char)('0' + u % 10); u /= 10; }
        int lead = n;
        do t[n++] = (char)('0' + u % 10); while (u /= 10);
        int z = 0; while (z < lead && t[z] == '0') z++;   /* trailing zeros of the fraction */
        for (int i = n - 1; i >= lead; i--) b[k++] = t[i];
        if (z < lead) { b[k++] = '.'; for (int i = lead - 1; i >= z; i--) b[k++] = t[i]; }
        return k;
    }
    u64 u = (u64)vfloor(m * 1e9 + 0.5);
    if (u >= 10000000000ull) { u /= 10; e++; }
    char t[24]; int n = 0;
    do t[n++] = (char)('0' + u % 10); while (u /= 10);
    b[k++] = t[--n];
    int z = 0; while (z < n && t[z] == '0') z++;
    if (z < n) { b[k++] = '.'; for (int i = n - 1; i >= z; i--) b[k++] = t[i]; }
    b[k++] = 'E';
    if (e < 0) { mcopy(b + k, "\xc2\xaf", 2); k += 2; e = -e; }
    char q[8]; n = 0; do q[n++] = (char)('0' + e % 10); while (e /= 10);
    while (n) b[k++] = q[--n];
    return k;
}

/* ------------------------------------------------------------ arrays */

#define MAXR 8
typedef struct Arr {
    int rc, chr, rank, pad;
    i64 n;
    i64 shape[MAXR];
    double *d;          /* the elements, in row-major order; characters as code points */
} Arr;

static Arr *anew(int chr, int rank, const i64 *shape) {
    if (rank > MAXR) die("too many axes");
    i64 n = 1;
    for (int k = 0; k < rank; k++) { if (shape[k] < 0) die("a negative length"); n *= shape[k]; }
    if (n > (i64)1 << 32) die("that array is too big");
    Arr *a = zalloc(sizeof(Arr) + (unsigned long)n * sizeof(double));
    a->rc = 1; a->chr = chr; a->rank = rank; a->n = n;
    for (int k = 0; k < rank; k++) a->shape[k] = shape[k];
    a->d = (double *)(a + 1);
    return a;
}
static Arr *ascalar(double x) { Arr *a = anew(0, 0, 0); a->d[0] = x; return a; }
static Arr *avec(int chr, i64 n) { return anew(chr, 1, &n); }
static Arr *inc(Arr *a) { a->rc++; return a; }
static void dec(Arr *a) { if (a && --a->rc == 0) zfree(a); }
static Arr *acopy(Arr *a) {
    Arr *b = anew(a->chr, a->rank, a->shape);
    mcopy(b->d, a->d, (unsigned long)a->n * sizeof(double));
    return b;
}
static Arr *areshape(Arr *a, int rank, const i64 *shape) {   /* same elements, new shape */
    Arr *b = anew(a->chr, rank, shape);
    if (b->n != a->n) die("internal: reshape");
    mcopy(b->d, a->d, (unsigned long)a->n * sizeof(double));
    return b;
}
static double fillof(Arr *a) { return a->chr ? ' ' : 0; }
static i64 alen(Arr *a) { return a->rank ? a->shape[0] : 1; }   /* ≢ */
static i64 lastlen(Arr *a) { return a->rank ? a->shape[a->rank - 1] : 1; }

static double sval(Arr *a, const char *what) {
    if (a->n != 1) { err_begin(); es(what); es(" should be a single number"); err_end(); }
    if (a->chr) { err_begin(); es(what); es(" should be a number, not a character"); err_end(); }
    return a->d[0];
}
static i64 ival(Arr *a, const char *what) {
    double x = sval(a, what);
    if (!is_int(x)) { err_begin(); es(what); es(" should be a whole number"); err_end(); }
    return (i64)x;
}
static void need_nums(Arr *a) { if (a->chr && a->n) die("that needs numbers, not characters"); }
static i64 toint(double x) { if (!is_int(x)) die("that needs whole numbers"); return (i64)x; }

/* ------------------------------------------------------------ glyphs */

enum {
    G_OUTER = 1,     /* ∘. (a glyph of its own: ∘ then .) */
    G_PLUS = '+', G_MINUS = '-', G_TIMES = 0xD7, G_DIV = 0xF7, G_STILE = '|', G_FLOOR = 0x230A, G_CEIL = 0x2308,
    G_STAR = '*', G_LOG = 0x235F, G_BANG = '!', G_CIRC = 0x25CB, G_TILDE = '~', G_AND = 0x2227, G_OR = 0x2228,
    G_NAND = 0x2372, G_NOR = 0x2371, G_LT = '<', G_LE = 0x2264, G_EQ = '=', G_GE = 0x2265, G_GT = '>', G_NE = 0x2260,
    G_RHO = 0x2374, G_COMMA = ',', G_TABLE = 0x236A, G_IOTA = 0x2373, G_WHERE = 0x2378, G_TAKE = 0x2191,
    G_DROP = 0x2193, G_ROT = 0x233D, G_ROT1 = 0x2296, G_TRANS = 0x2349, G_EPS = 0x220A, G_GUP = 0x234B,
    G_GDN = 0x2352, G_MATCH = 0x2261, G_NMATCH = 0x2262, G_PICK = 0x2283, G_LEFT = 0x22A3, G_RIGHT = 0x22A2,
    G_SQUAD = 0x2337, G_DECODE = 0x22A5, G_ENCODE = 0x22A4, G_DOMINO = 0x2339, G_UNION = 0x222A,
    G_INTER = 0x2229, G_NUP = 0x2350, G_NDOWN = 0x2357, G_NLEFT = 0x2347, G_NRIGHT = 0x2348, G_FMT = 0x2355,
    G_SLASH = '/', G_SLASH1 = 0x233F, G_BSLASH = '\\', G_BSLASH1 = 0x2340,
    G_EACH = 0xA8, G_SWAP = 0x2368, G_DOT = '.', G_POWER = 0x2363, G_JOT = 0x2218,
    G_INPUT = 0x235E, G_ZILDE = 0x236C,
};
enum { R_FN = 1, R_FNOP, R_MOP, R_DOP, R_NIL };   /* what a glyph is */

static int role(u32 g) {
    switch (g) {
    case G_SLASH: case G_SLASH1: case G_BSLASH: case G_BSLASH1: return R_FNOP;
    case G_EACH: case G_SWAP: return R_MOP;
    case G_DOT: case G_POWER: case G_JOT: case G_OUTER: return R_DOP;
    case G_INPUT: case G_ZILDE: return R_NIL;
    case G_PLUS: case G_MINUS: case G_TIMES: case G_DIV: case G_STILE: case G_FLOOR: case G_CEIL: case G_STAR:
    case G_LOG: case G_BANG: case G_CIRC: case G_TILDE: case G_AND: case G_OR: case G_NAND: case G_NOR:
    case G_LT: case G_LE: case G_EQ: case G_GE: case G_GT: case G_NE: case G_RHO: case G_COMMA: case G_TABLE:
    case G_IOTA: case G_WHERE: case G_TAKE: case G_DROP: case G_ROT: case G_ROT1: case G_TRANS: case G_EPS:
    case G_GUP: case G_GDN: case G_MATCH: case G_NMATCH: case G_PICK: case G_LEFT: case G_RIGHT: case G_SQUAD:
    case G_DECODE: case G_ENCODE: case G_DOMINO: case G_UNION: case G_INTER: case G_NUP: case G_NDOWN:
    case G_NLEFT: case G_NRIGHT: case G_FMT:
        return R_FN;
    }
    return 0;
}

/* The English names. Each one stands for the glyphs on its right; most
 * glyphs have a name for each of their two meanings (shape and reshape
 * are both ⍴), and either works in either place. */
static const char *aliases[][2] = {
    { "plus", "+" }, { "conjugate", "+" }, { "minus", "-" }, { "negate", "-" }, { "times", "\xc3\x97" },
    { "sign", "\xc3\x97" }, { "divide", "\xc3\xb7" }, { "reciprocal", "\xc3\xb7" }, { "abs", "|" },
    { "residue", "|" }, { "floor", "\xe2\x8c\x8a" }, { "min", "\xe2\x8c\x8a" }, { "ceiling", "\xe2\x8c\x88" },
    { "max", "\xe2\x8c\x88" }, { "exp", "*" }, { "pow", "*" }, { "ln", "\xe2\x8d\x9f" }, { "log", "\xe2\x8d\x9f" },
    { "factorial", "!" }, { "choose", "!" }, { "pi_times", "\xe2\x97\x8b" }, { "not", "~" }, { "without", "~" },
    { "and", "\xe2\x88\xa7" }, { "or", "\xe2\x88\xa8" }, { "nand", "\xe2\x8d\xb2" }, { "nor", "\xe2\x8d\xb1" },
    { "less", "<" }, { "less_eq", "\xe2\x89\xa4" }, { "equal", "=" }, { "greater_eq", "\xe2\x89\xa5" },
    { "greater", ">" }, { "not_equal", "\xe2\x89\xa0" },
    { "shape", "\xe2\x8d\xb4" }, { "reshape", "\xe2\x8d\xb4" }, { "ravel", "," }, { "join", "," },
    { "table", "\xe2\x8d\xaa" }, { "stack", "\xe2\x8d\xaa" }, { "range", "\xe2\x8d\xb3" }, { "index_of", "\xe2\x8d\xb3" },
    { "where", "\xe2\x8d\xb8" }, { "take", "\xe2\x86\x91" }, { "drop", "\xe2\x86\x93" }, { "reverse", "\xe2\x8c\xbd" },
    { "rotate", "\xe2\x8c\xbd" }, { "reverse_first", "\xe2\x8a\x96" }, { "rotate_first", "\xe2\x8a\x96" },
    { "transpose", "\xe2\x8d\x89" }, { "member", "\xe2\x88\x8a" }, { "enlist", "\xe2\x88\x8a" },
    { "grade_up", "\xe2\x8d\x8b" }, { "grade_down", "\xe2\x8d\x92" }, { "match", "\xe2\x89\xa1" },
    { "depth", "\xe2\x89\xa1" }, { "tally", "\xe2\x89\xa2" }, { "mismatch", "\xe2\x89\xa2" },
    { "first", "\xe2\x8a\x83" }, { "pick", "\xe2\x8a\x83" }, { "left", "\xe2\x8a\xa3" }, { "right", "\xe2\x8a\xa2" },
    { "at", "\xe2\x8c\xb7" }, { "decode", "\xe2\x8a\xa5" }, { "encode", "\xe2\x8a\xa4" },
    { "matrix_inverse", "\xe2\x8c\xb9" }, { "matrix_divide", "\xe2\x8c\xb9" }, { "unique", "\xe2\x88\xaa" },
    { "union", "\xe2\x88\xaa" }, { "intersect", "\xe2\x88\xa9" },
    { "neighbor_up", "\xe2\x8d\x90" }, { "neighbor_down", "\xe2\x8d\x97" }, { "neighbor_left", "\xe2\x8d\x87" },
    { "neighbor_right", "\xe2\x8d\x88" }, { "format", "\xe2\x8d\x95" },
    { "replicate", "/" }, { "compress", "/" }, { "replicate_first", "\xe2\x8c\xbf" }, { "expand", "\\" },
    { "reduce", "/" }, { "reduce_first", "\xe2\x8c\xbf" }, { "scan", "\\" }, { "scan_first", "\xe2\x8d\x80" },
    { "each", "\xc2\xa8" }, { "swap", "\xe2\x8d\xa8" }, { "selfie", "\xe2\x8d\xa8" }, { "dot", "." },
    { "power", "\xe2\x8d\xa3" }, { "fixpoint", "\xe2\x8d\xa3\xe2\x89\xa1" }, { "compose", "\xe2\x88\x98" },
    { "outer", "\xe2\x88\x98." },
    { "sum", "+/" }, { "product", "\xc3\x97/" }, { "any", "\xe2\x88\xa8/" }, { "all", "\xe2\x88\xa7/" },
    { "maximum", "\xe2\x8c\x88/" }, { "minimum", "\xe2\x8c\x8a/" },
    { "input", "\xe2\x8d\x9e" }, { "empty", "\xe2\x8d\xac" },
    { "is", "\xe2\x86\x90" }, { "alpha", "\xe2\x8d\xba" }, { "omega", "\xe2\x8d\xb5" }, { "show", "\xe2\x8e\x95\xe2\x86\x90" },
};
#define NALIASES ((int)(sizeof aliases / sizeof aliases[0]))
static int alias_of(const char *s, int n) {
    for (int i = 0; i < NALIASES; i++) if (seq(aliases[i][0], slen(aliases[i][0]), s, n)) return i;
    return -1;
}

/* ------------------------------------------------------------ tokens */

enum { T_NUM, T_STR, T_NAME, T_GLYPH, T_ALPHA, T_OMEGA, T_QUAD, T_ASSIGN, T_LPAR, T_RPAR, T_LBRACE, T_RBRACE,
       T_LBRACK, T_RBRACK, T_SEMI, T_DIAMOND, T_NEWLINE, T_COLON };
typedef struct {
    int t, line;
    double num;
    u32 glyph;
    int sym;                 /* a name */
    u32 *cps; int ncp;       /* a string's characters */
    const char *s; int len;  /* the text, for --terse */
    int match;               /* the other bracket */
    int active;              /* a dfn's {: running, so it can't be called again */
} Tok;
static Tok *toks; static int ntoks, captoks;

/* Names, interned. ⍺ and ⍵ are 0 and 1. */
typedef struct { const char *s; int len; } Sym;
static Sym syms[8192]; static int nsyms;
static int intern(const char *s, int n) {
    for (int i = 0; i < nsyms; i++) if (seq(syms[i].s, syms[i].len, s, n)) return i;
    if (nsyms == 8192) die("too many names");
    syms[nsyms].s = s; syms[nsyms].len = n;
    return nsyms++;
}

static Tok *tpush(int t, const char *s, int len) {
    if (ntoks == captoks) {
        int nc = captoks ? captoks * 2 : 1024;
        Tok *nt = zalloc(sizeof(Tok) * (unsigned long)nc);
        if (ntoks) mcopy(nt, toks, sizeof(Tok) * (unsigned long)ntoks);
        toks = nt; captoks = nc;
    }
    Tok *t0 = &toks[ntoks++];
    *t0 = (Tok){0};
    t0->t = t; t0->line = cur_line; t0->s = s; t0->len = len; t0->match = -1;
    return t0;
}

static u32 utf8(const char **pp, const char *end) {
    const unsigned char *p = (const unsigned char *)*pp;
    u32 c = *p++; int more = 0;
    if (c >= 0xF0) { c &= 7; more = 3; } else if (c >= 0xE0) { c &= 15; more = 2; } else if (c >= 0xC0) { c &= 31; more = 1; }
    while (more-- && (const char *)p < end && (*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 63);
    *pp = (const char *)p;
    return c;
}
static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }

static void lex(const char *src, const char *end, int depth);

static const char *lex_number(const char *p, const char *end) {
    const char *s = p;
    int neg = 0;
    if ((unsigned char)p[0] == 0xC2 && (unsigned char)p[1] == 0xAF) { neg = 1; p += 2; }
    double v = 0; int any = 0;
    while (p < end && is_digit(*p)) { v = v * 10 + (*p++ - '0'); any = 1; }
    if (p + 1 < end && *p == '.' && is_digit(p[1])) {
        p++; double f = 0; int nd = 0;
        while (p < end && is_digit(*p)) { if (nd < 22) { f = f * 10 + (*p - '0'); nd++; } p++; any = 1; }
        v += f / p10[nd];
    }
    if (!any) die("¯ goes right before a number");
    if (p < end && (*p == 'e' || *p == 'E') && p + 1 < end && (is_digit(p[1]) || ((unsigned char)p[1] == 0xC2 && p + 2 < end && (unsigned char)p[2] == 0xAF))) {
        p++; int eneg = 0;
        if ((unsigned char)*p == 0xC2) { eneg = 1; p += 2; }
        int ex = 0; while (p < end && is_digit(*p)) ex = ex * 10 + (*p++ - '0');
        v = eneg ? v / vpow(10, ex) : v * vpow(10, ex);
    }
    Tok *t = tpush(T_NUM, s, (int)(p - s));
    t->num = neg ? -v : v;
    return p;
}

static void lex(const char *p, const char *end, int depth) {
    while (p < end) {
        const char *s = p;
        unsigned char c = (unsigned char)*p;
        if (c == '\n') { tpush(T_NEWLINE, p, 1); p++; if (!depth) cur_line++; continue; }
        if (c == ' ' || c == '\t' || c == '\r') { p++; continue; }
        if (is_digit(c) || (c == 0xC2 && p + 1 < end && (unsigned char)p[1] == 0xAF) || (c == '.' && p + 1 < end && is_digit(p[1]))) {
            p = lex_number(p, end); continue;
        }
        if (c == '\'') {
            p++;
            const char *q = p; while (q < end && *q != '\n') q++;
            u32 *cps = zalloc(sizeof(u32) * (unsigned long)(q - p + 1)); int n = 0;
            for (;;) {
                if (p >= end || *p == '\n') die("a string needs its closing '");
                if (*p == '\'') { if (p + 1 < end && p[1] == '\'') { cps[n++] = '\''; p += 2; continue; } p++; break; }
                cps[n++] = utf8(&p, end);
            }
            Tok *t = tpush(T_STR, s, (int)(p - s)); t->cps = cps; t->ncp = n;
            continue;
        }
        if (is_alpha(c)) {
            while (p < end && (is_alpha(*p) || is_digit(*p))) p++;
            int a = alias_of(s, (int)(p - s));
            if (a >= 0) lex(aliases[a][1], aliases[a][1] + slen(aliases[a][1]), depth + 1);
            else { Tok *t = tpush(T_NAME, s, (int)(p - s)); t->sym = intern(s, (int)(p - s)); }
            continue;
        }
        u32 g = utf8(&p, end);
        int len = (int)(p - s);
        switch (g) {
        case 0x235D: while (p < end && *p != '\n') p++; continue;   /* ⍝ */
        case 0x237A: tpush(T_ALPHA, s, len)->sym = 0; continue;
        case 0x2375: tpush(T_OMEGA, s, len)->sym = 1; continue;
        case 0x2395: tpush(T_QUAD, s, len); continue;
        case 0x2190: tpush(T_ASSIGN, s, len); continue;
        case 0x22C4: tpush(T_DIAMOND, s, len); continue;
        case ':': tpush(T_COLON, s, len); continue;
        case '(': tpush(T_LPAR, s, len); continue;
        case ')': tpush(T_RPAR, s, len); continue;
        case '{': tpush(T_LBRACE, s, len); continue;
        case '}': tpush(T_RBRACE, s, len); continue;
        case '[': tpush(T_LBRACK, s, len); continue;
        case ']': tpush(T_RBRACK, s, len); continue;
        case ';': tpush(T_SEMI, s, len); continue;
        }
        if (g == G_JOT && p < end && *p == '.' && !(p + 1 < end && is_digit(p[1]))) { p++; tpush(T_GLYPH, s, (int)(p - s))->glyph = G_OUTER; continue; }
        if (!role(g)) {
            err_begin(); es("Jot doesn't know the character "); ew(s, len);
            if (is_alpha(c) || c >= 0x80) es(" (is it a typo?)");
            err_end();
        }
        tpush(T_GLYPH, s, len)->glyph = g;
    }
}

/* Match up the brackets. */
static void match_brackets(void) {
    int *stack = zalloc(sizeof(int) * (unsigned long)(ntoks + 1)); int sp = 0;
    for (int i = 0; i < ntoks; i++) {
        int t = toks[i].t;
        if (t == T_LPAR || t == T_LBRACE || t == T_LBRACK) stack[sp++] = i;
        else if (t == T_RPAR || t == T_RBRACE || t == T_RBRACK) {
            cur_line = toks[i].line;
            int want = t == T_RPAR ? T_LPAR : t == T_RBRACE ? T_LBRACE : T_LBRACK;
            if (!sp || toks[stack[sp - 1]].t != want) { err_begin(); es("this "); ew(toks[i].s, toks[i].len); es(" doesn't close anything"); err_end(); }
            int o = stack[--sp];
            toks[o].match = i; toks[i].match = o;
        }
    }
    if (sp) { cur_line = toks[stack[sp - 1]].line; err_begin(); es("this "); ew(toks[stack[sp - 1]].s, toks[stack[sp - 1]].len); es(" is never closed"); err_end(); }
    zfree(stack);
}

/* ------------------------------------------------------------ values, functions, scopes */

enum { V_NONE, V_ARR, V_FN };
typedef struct Fn Fn;
typedef struct Env Env;
typedef struct { int k; Arr *a; Fn *f; } Val;
enum { FN_PRIM, FN_DFN, FN_OP, FN_FORK, FN_ATOP };
struct Fn {
    int rc, kind;
    u32 glyph;           /* a primitive, or an operator */
    Val l, r;            /* an operator's operands; a fork's left and middle tines */
    Val c;               /* a fork's or atop's right tine */
    Env *env; int body;  /* a dfn: where it was made, and its { */
};
struct Env { int rc; Env *parent; int n, cap; int *syms; Val *vals; };

static Fn *finc(Fn *f) { f->rc++; return f; }
static void envdec(Env *e);
static void vdec(Val v);
static void fdec(Fn *f) {
    if (!f || --f->rc) return;
    vdec(f->l); vdec(f->r); vdec(f->c);
    if (f->env) envdec(f->env);
    zfree(f);
}
static Val vinc(Val v) { if (v.k == V_ARR) inc(v.a); else if (v.k == V_FN) finc(v.f); return v; }
static void vdec(Val v) { if (v.k == V_ARR) dec(v.a); else if (v.k == V_FN) fdec(v.f); }
static Val varr(Arr *a) { Val v = { V_ARR, a, 0 }; return v; }
static Val vfn(Fn *f) { Val v = { V_FN, 0, f }; return v; }
static Val none = { V_NONE, 0, 0 };
static Fn *fnew(int kind) { Fn *f = zalloc(sizeof(Fn)); *f = (Fn){0}; f->rc = 1; f->kind = kind; return f; }
static Fn *fprim(u32 g) { Fn *f = fnew(FN_PRIM); f->glyph = g; return f; }

static Env *global;
static Env *envnew(Env *parent) {
    Env *e = zalloc(sizeof(Env)); *e = (Env){0};
    e->rc = 1; e->parent = parent; if (parent) parent->rc++;
    return e;
}
static void envdec(Env *e) {
    if (!e || --e->rc) return;
    for (int i = 0; i < e->n; i++) vdec(e->vals[i]);
    if (e->syms) { zfree(e->syms); zfree(e->vals); }
    envdec(e->parent);
    zfree(e);
}
static Val *lookup(Env *e, int sym) {
    for (; e; e = e->parent) for (int i = 0; i < e->n; i++) if (e->syms[i] == sym) return &e->vals[i];
    return 0;
}
static void bind(Env *e, int sym, Val v) {   /* takes the reference */
    for (int i = 0; i < e->n; i++) if (e->syms[i] == sym) { vdec(e->vals[i]); e->vals[i] = v; return; }
    if (e->n == e->cap) {
        int nc = e->cap ? e->cap * 2 : 8;
        int *ns = zalloc(sizeof(int) * (unsigned long)nc); Val *nv = zalloc(sizeof(Val) * (unsigned long)nc);
        if (e->n) { mcopy(ns, e->syms, sizeof(int) * (unsigned long)e->n); mcopy(nv, e->vals, sizeof(Val) * (unsigned long)e->n); zfree(e->syms); zfree(e->vals); }
        e->syms = ns; e->vals = nv; e->cap = nc;
    }
    e->syms[e->n] = sym; e->vals[e->n] = v; e->n++;
}

/* ------------------------------------------------------------ scalar functions */

static double gcd(double a, double b) {
    if (!is_int(a) || !is_int(b)) die("∨ and ∧ need booleans or whole numbers");
    if (a < 0) a = -a;
    if (b < 0) b = -b;
    while (b) { double t = a - b * vfloor(a / b); a = b; b = t; }
    return a;
}
static double residue(double a, double b) {
    if (a == 0) return b;
    double r = b - a * vfloor(b / a);
    if (a > 0 ? (r < 0 || r >= a) : (r > 0 || r <= a)) r = 0;
    return r;
}
static double fact(double n) {
    if (!is_int(n) || n < 0) die("! needs whole numbers that aren't negative");
    double r = 1; for (double i = 2; i <= n && r < 1e308; i++) r *= i;
    return r;
}
static double binom(double k, double n) {   /* k ! n: n choose k */
    if (!is_int(k) || !is_int(n)) die("! needs whole numbers");
    if (k < 0 || k > n) return 0;
    if (k > n - k) k = n - k;
    double r = 1; for (double i = 1; i <= k; i++) r = r * (n - k + i) / i;
    return vfloor(r + 0.5);
}

static int is_scalar_fn(u32 g) {
    switch (g) {
    case G_PLUS: case G_MINUS: case G_TIMES: case G_DIV: case G_STILE: case G_FLOOR: case G_CEIL: case G_STAR:
    case G_LOG: case G_BANG: case G_CIRC: case G_TILDE: case G_AND: case G_OR: case G_NAND: case G_NOR:
    case G_LT: case G_LE: case G_EQ: case G_GE: case G_GT: case G_NE: return 1;
    }
    return 0;
}
static int is_compare(u32 g) { return g == G_EQ || g == G_NE; }

static double sc1(u32 g, double x) {
    switch (g) {
    case G_PLUS: return x;
    case G_MINUS: return -x;
    case G_TIMES: return x > 0 ? 1 : x < 0 ? -1 : 0;
    case G_DIV: if (x == 0) die("÷ of 0"); return 1 / x;
    case G_STILE: return x < 0 ? -x : x;
    case G_FLOOR: return vfloor(x);
    case G_CEIL: return -vfloor(-x);
    case G_STAR: return vexp(x);
    case G_LOG: if (x <= 0) die("⍟ of a number that isn't positive"); return vlog(x);
    case G_BANG: return fact(x);
    case G_CIRC: return 3.14159265358979323846 * x;
    case G_TILDE: if (x != 0 && x != 1) die("~ needs booleans (0s and 1s)"); return 1 - x;
    }
    die("that glyph has no one-argument meaning");
}
static double sc2(u32 g, double a, double b) {
    switch (g) {
    case G_PLUS: return a + b;
    case G_MINUS: return a - b;
    case G_TIMES: return a * b;
    case G_DIV: if (b == 0) { if (a == 0) return 1; die("÷ by 0"); } return a / b;
    case G_STILE: return residue(a, b);
    case G_FLOOR: return a < b ? a : b;
    case G_CEIL: return a > b ? a : b;
    case G_STAR: return vpow(a, b);
    case G_LOG: if (a <= 0 || b <= 0) die("⍟ of a number that isn't positive"); return vlog(b) / vlog(a);
    case G_BANG: return binom(a, b);
    case G_CIRC: die("Jot's ○ is only π times (no trigonometry)");
    case G_TILDE: die("~ with two arguments is 'without', for vectors");
    case G_AND: if ((a == 0 || a == 1) && (b == 0 || b == 1)) return a && b; { double g0 = gcd(a, b); return g0 ? a * b / g0 : 0; }
    case G_OR: if ((a == 0 || a == 1) && (b == 0 || b == 1)) return a || b; return gcd(a, b);
    case G_NAND: if ((a != 0 && a != 1) || (b != 0 && b != 1)) die("⍲ needs booleans"); return !(a && b);
    case G_NOR: if ((a != 0 && a != 1) || (b != 0 && b != 1)) die("⍱ needs booleans"); return !(a || b);
    case G_LT: return a < b;
    case G_LE: return a <= b;
    case G_EQ: return a == b;
    case G_GE: return a >= b;
    case G_GT: return a > b;
    case G_NE: return a != b;
    }
    die("internal: sc2");
}

/* An element-wise function of one array. */
static Arr *scalar1(u32 g, Arr *x) {
    if (x->chr && x->n) die("that needs numbers, not characters");
    Arr *r = anew(0, x->rank, x->shape);
    for (i64 i = 0; i < x->n; i++) r->d[i] = sc1(g, x->d[i]);
    return r;
}
/* An element-wise function of two: the same shape, or one of them a single element. */
static Arr *scalar2(u32 g, Arr *a, Arr *b) {
    if (((a->chr && a->n) || (b->chr && b->n)) && !is_compare(g)) {
        if (g == G_LT || g == G_LE || g == G_GE || g == G_GT) {
            if (!(a->chr || !a->n) || !(b->chr || !b->n)) die("compare characters with characters");
        } else die("that needs numbers, not characters");
    }
    int mixed = (a->chr != b->chr) && a->n && b->n;
    Arr *big = a, *r;
    if (a->n == 1 && a->rank <= b->rank) big = b;
    else if (b->n == 1 && b->rank <= a->rank) big = a;
    else {
        if (a->rank != b->rank) die("the two sides have different ranks");
        for (int k = 0; k < a->rank; k++) if (a->shape[k] != b->shape[k]) die("the two sides have different shapes");
    }
    r = anew(0, big->rank, big->shape);
    i64 n = r->n;
    double *x = a->d, *y = b->d, *z = r->d;
    if (mixed) { double v = g == G_NE; for (i64 i = 0; i < n; i++) z[i] = v; return r; }
    int sa = a->n == 1, sb = b->n == 1;
    switch (g) {   /* the common ones, without a call per element */
    case G_PLUS: for (i64 i = 0; i < n; i++) z[i] = x[sa ? 0 : i] + y[sb ? 0 : i]; return r;
    case G_TIMES: for (i64 i = 0; i < n; i++) z[i] = x[sa ? 0 : i] * y[sb ? 0 : i]; return r;
    case G_EQ: for (i64 i = 0; i < n; i++) z[i] = x[sa ? 0 : i] == y[sb ? 0 : i]; return r;
    }
    for (i64 i = 0; i < n; i++) z[i] = sc2(g, x[sa ? 0 : i], y[sb ? 0 : i]);
    return r;
}

/* ------------------------------------------------------------ structural helpers */

static void strides(Arr *a, i64 *st) {
    i64 s = 1;
    for (int k = a->rank - 1; k >= 0; k--) { st[k] = s; s *= a->shape[k]; }
}
/* Build an array of `shape` whose element at index c takes x's element at
 * map[k][c[k]] on axis perm[k] (or the fill where a map says -1). This is
 * take, drop, rotate, reverse, transpose, the neighbor glyphs and indexing. */
static Arr *remap(Arr *x, int rank, const i64 *shape, i64 **map, const int *perm, double fill) {
    Arr *r = anew(x->chr, rank, shape);
    if (!r->n) return r;
    i64 st[MAXR], c[MAXR] = {0};
    strides(x, st);
    for (i64 i = 0; i < r->n; i++) {
        i64 off = 0; int out = 0;
        for (int k = 0; k < rank; k++) {
            i64 m = map[k][c[k]];
            if (m < 0) { out = 1; break; }
            off += m * st[perm[k]];
        }
        r->d[i] = out ? fill : x->d[off];
        for (int k = rank - 1; k >= 0; k--) { if (++c[k] < shape[k]) break; c[k] = 0; }
    }
    return r;
}
static i64 *iota_map(i64 n) { i64 *m = zalloc(sizeof(i64) * (unsigned long)(n + 1)); for (i64 i = 0; i < n; i++) m[i] = i; return m; }
static void free_maps(i64 **map, int rank) { for (int k = 0; k < rank; k++) zfree(map[k]); }
static void ident_perm(int *perm, int rank) { for (int k = 0; k < rank; k++) perm[k] = k; }

/* Treat a scalar as a 1-element vector. */
static Arr *as_vec(Arr *a) { if (a->rank) return inc(a); i64 one = 1; return areshape(a, 1, &one); }

/* x's major cells (the first axis): count, and size of each. */
static i64 cell_size(Arr *a) { return a->rank ? (a->shape[0] ? a->n / a->shape[0] : 0) : 1; }

/* ------------------------------------------------------------ hashing, for ⍳ ∊ ∪ ∩ ~ */

typedef struct { i64 cap; double *keys; i64 *vals; } Hash;
static u64 hbits(double x) { if (x == 0) x = 0; union { double d; u64 u; } v; v.d = x; u64 h = v.u * 0x9E3779B97F4A7C15ull; return h ^ (h >> 29); }
static void hinit(Hash *h, i64 n) {
    h->cap = 16; while (h->cap < n * 2) h->cap *= 2;
    h->keys = zalloc(sizeof(double) * (unsigned long)h->cap); h->vals = zalloc(sizeof(i64) * (unsigned long)h->cap);
    for (i64 i = 0; i < h->cap; i++) h->vals[i] = -1;
}
static i64 *hslot(Hash *h, double x) {
    i64 i = (i64)(hbits(x) & (u64)(h->cap - 1));
    while (h->vals[i] >= 0 && h->keys[i] != x) i = (i + 1) & (h->cap - 1);
    h->keys[i] = x;
    return &h->vals[i];
}
static i64 hget(Hash *h, double x) {
    i64 i = (i64)(hbits(x) & (u64)(h->cap - 1));
    while (h->vals[i] >= 0) { if (h->keys[i] == x) return h->vals[i]; i = (i + 1) & (h->cap - 1); }
    return -1;
}
static void hfree(Hash *h) { zfree(h->keys); zfree(h->vals); }
/* A table of a vector's elements, each to where it first is. */
static void hbuild(Hash *h, Arr *v) {
    hinit(h, v->n);
    for (i64 i = 0; i < v->n; i++) { i64 *s = hslot(h, v->d[i]); if (*s < 0) *s = i; }
}

/* ------------------------------------------------------------ the primitives */

static Arr *prim(u32 g, Arr *l, Arr *r);

static Arr *reshape(Arr *l, Arr *r) {
    need_nums(l);
    if (l->rank > 1) die("⍴'s left side is a vector of lengths");
    i64 shape[MAXR]; int rank = (int)l->n;
    if (rank > MAXR) die("too many axes");
    for (int k = 0; k < rank; k++) { shape[k] = toint(l->d[k]); if (shape[k] < 0) die("a negative length"); }
    Arr *a = anew(r->chr, rank, shape);
    for (i64 i = 0; i < a->n; i++) a->d[i] = r->n ? r->d[i % r->n] : fillof(r);
    return a;
}

/* Join along an axis (0, or the last). The one with lower rank gets that axis, of length 1. */
static Arr *catenate(Arr *a, Arr *b, int first) {
    if (a->n && b->n && a->chr != b->chr) die("can't join characters and numbers (arrays here hold one or the other)");
    int chr = a->n ? a->chr : b->chr;
    if (!a->rank && !b->rank) { Arr *r = avec(chr, 2); r->d[0] = a->d[0]; r->d[1] = b->d[0]; return r; }
    int rank = a->rank > b->rank ? a->rank : b->rank;
    i64 sa[MAXR], sb[MAXR];
    int ax = first ? 0 : rank - 1;
    /* each side's shape, at full rank */
    for (int s = 0; s < 2; s++) {
        Arr *x = s ? b : a, *o = s ? a : b; i64 *sh = s ? sb : sa;
        if (x->rank == rank) for (int k = 0; k < rank; k++) sh[k] = x->shape[k];
        else if (x->rank == rank - 1 || x->rank == 0) {
            for (int k = 0, j = 0; k < rank; k++) {
                if (k == ax) sh[k] = 1;
                else sh[k] = x->rank ? x->shape[j++] : o->shape[k];
            }
        } else die("the two sides' ranks are too different to join");
    }
    for (int k = 0; k < rank; k++) if (k != ax && sa[k] != sb[k]) die("the two sides don't fit together");
    i64 shape[MAXR]; for (int k = 0; k < rank; k++) shape[k] = sa[k];
    shape[ax] = sa[ax] + sb[ax];
    Arr *r = anew(chr, rank, shape);
    i64 outer = 1, inner = 1;
    for (int k = 0; k < ax; k++) outer *= shape[k];
    for (int k = ax + 1; k < rank; k++) inner *= shape[k];
    i64 na = sa[ax] * inner, nb = sb[ax] * inner, o = 0;
    for (i64 i = 0; i < outer; i++) {
        for (i64 j = 0; j < na; j++) r->d[o++] = a->n == 1 && a->rank < rank ? a->d[0] : a->d[i * na + j];
        for (i64 j = 0; j < nb; j++) r->d[o++] = b->n == 1 && b->rank < rank ? b->d[0] : b->d[i * nb + j];
    }
    return r;
}

/* Take (drop = 0) or drop, on the leading axes. */
static Arr *takedrop(Arr *l, Arr *r, int drop) {
    need_nums(l);
    if (l->rank > 1) die("↑ and ↓ take a vector of counts");
    Arr *x = r->rank ? inc(r) : as_vec(r);
    if (l->n > x->rank) die("more counts than the array has axes");
    i64 shape[MAXR]; i64 *map[MAXR]; int perm[MAXR];
    for (int k = 0; k < x->rank; k++) {
        i64 s = x->shape[k], t = k < l->n ? toint(l->d[k]) : (drop ? 0 : s), len;
        if (drop) {
            len = s - (t < 0 ? -t : t); if (len < 0) len = 0;
            map[k] = iota_map(len);
            for (i64 c = 0; c < len; c++) map[k][c] = t >= 0 ? c + t : c;
        } else {
            len = t < 0 ? -t : t;
            map[k] = iota_map(len);
            for (i64 c = 0; c < len; c++) { i64 src = t >= 0 ? c : c + s - len; map[k][c] = src >= 0 && src < s ? src : -1; }
        }
        shape[k] = len;
    }
    ident_perm(perm, x->rank);
    Arr *res = remap(x, x->rank, shape, map, perm, fillof(x));
    free_maps(map, x->rank);
    dec(x);
    return res;
}

/* The neighbor glyphs: each cell gets the one next to it (⍐: the one
 * above), or the fill past the edge. Rows are the first axis, columns the
 * second (or the only one, for ⍇ ⍈ on a vector). */
static Arr *neighbor(u32 g, Arr *fill, Arr *x) {
    double f = fill ? sval(fill, "the fill") : fillof(x);
    int ax = (g == G_NUP || g == G_NDOWN) ? 0 : (x->rank >= 2 ? 1 : 0);
    if (x->rank < 1 || ((g == G_NUP || g == G_NDOWN) && x->rank < 2)) die("⍐ and ⍗ need a matrix (rows and columns)");
    int dir = (g == G_NUP || g == G_NLEFT) ? -1 : 1;
    i64 *map[MAXR]; int perm[MAXR];
    for (int k = 0; k < x->rank; k++) {
        map[k] = iota_map(x->shape[k]);
        if (k == ax) for (i64 c = 0; c < x->shape[k]; c++) { i64 s = c + dir; map[k][c] = s >= 0 && s < x->shape[k] ? s : -1; }
    }
    ident_perm(perm, x->rank);
    Arr *r = remap(x, x->rank, x->shape, map, perm, f);
    free_maps(map, x->rank);
    return r;
}

static Arr *rotate(Arr *l, Arr *x, int first) {
    if (!x->rank) return inc(x);
    int ax = first ? 0 : x->rank - 1;
    i64 s = x->shape[ax];
    i64 *map[MAXR]; int perm[MAXR];
    i64 n = l ? toint(sval(l, "the rotation")) : 0;
    for (int k = 0; k < x->rank; k++) {
        map[k] = iota_map(x->shape[k]);
        if (k == ax) for (i64 c = 0; c < s; c++) {
            if (l) { i64 m = (c + n) % s; if (m < 0) m += s; map[k][c] = m; }
            else map[k][c] = s - 1 - c;
        }
    }
    ident_perm(perm, x->rank);
    Arr *r = remap(x, x->rank, x->shape, map, perm, 0);
    free_maps(map, x->rank);
    return r;
}

static Arr *transpose(Arr *x) {
    i64 shape[MAXR]; i64 *map[MAXR]; int perm[MAXR];
    for (int k = 0; k < x->rank; k++) { perm[k] = x->rank - 1 - k; shape[k] = x->shape[perm[k]]; map[k] = iota_map(shape[k]); }
    Arr *r = remap(x, x->rank, shape, map, perm, 0);
    free_maps(map, x->rank);
    return r;
}

/* x[i;j;…], where a missing index means the whole axis. */
static Arr *index_arr(Arr *x, Arr **idx, int nidx) {
    if (nidx != x->rank) {
        err_begin(); es("this array has "); ei(x->rank); es(x->rank == 1 ? " axis" : " axes"); es(", so it needs that many indices"); err_end();
    }
    i64 *map[MAXR]; int perm[MAXR]; i64 flat[MAXR];
    int rshape_n = 0; i64 rshape[MAXR];
    for (int k = 0; k < nidx; k++) {
        if (!idx[k]) {
            flat[k] = x->shape[k]; map[k] = iota_map(flat[k]);
            if (rshape_n == MAXR) die("too many axes");
            rshape[rshape_n++] = x->shape[k];
            continue;
        }
        Arr *ix = idx[k];
        need_nums(ix);
        flat[k] = ix->n; map[k] = iota_map(ix->n);
        for (i64 c = 0; c < ix->n; c++) {
            i64 v = toint(ix->d[c]);
            if (v < 0 || v >= x->shape[k]) { err_begin(); es("index "); ei(v); es(" is out of range (that axis has length "); ei(x->shape[k]); es(")"); err_end(); }
            map[k][c] = v;
        }
        for (int j = 0; j < ix->rank; j++) { if (rshape_n == MAXR) die("too many axes"); rshape[rshape_n++] = ix->shape[j]; }
    }
    ident_perm(perm, nidx);
    Arr *flatr = remap(x, nidx, flat, map, perm, 0);
    free_maps(map, nidx);
    Arr *r = areshape(flatr, rshape_n, rshape);
    dec(flatr);
    return r;
}
/* x[i;j;…] ← v, in place (x is a fresh copy, or only held by the variable). */
static void index_set(Arr *x, Arr **idx, int nidx, Arr *v) {
    if (nidx != x->rank) die("as many indices as the array has axes");
    if (v->n && x->n && v->chr != x->chr) die("can't put characters in an array of numbers, or the other way round");
    i64 *map[MAXR], len[MAXR], total = 1, st[MAXR], c[MAXR] = {0};
    for (int k = 0; k < nidx; k++) {
        if (!idx[k]) { len[k] = x->shape[k]; map[k] = iota_map(len[k]); }
        else {
            len[k] = idx[k]->n; map[k] = iota_map(len[k]);
            for (i64 j = 0; j < len[k]; j++) {
                i64 m = toint(idx[k]->d[j]);
                if (m < 0 || m >= x->shape[k]) die("index out of range");
                map[k][j] = m;
            }
        }
        total *= len[k];
    }
    if (v->n != 1 && v->n != total) die("the values don't fit the indices");
    strides(x, st);
    for (i64 i = 0; i < total; i++) {
        i64 off = 0;
        for (int k = 0; k < nidx; k++) off += map[k][c[k]] * st[k];
        x->d[off] = v->d[v->n == 1 ? 0 : i];
        for (int k = nidx - 1; k >= 0; k--) { if (++c[k] < len[k]) break; c[k] = 0; }
    }
    free_maps(map, nidx);
}

/* l / r: copy each item along the last (or first) axis l times. */
static Arr *replicate(Arr *l, Arr *r, int first) {
    need_nums(l);
    Arr *x = as_vec(r);
    int ax = first ? 0 : x->rank - 1;
    i64 s = x->shape[ax];
    if (l->n != 1 && l->n != s) die("the left side of / needs one count for each item");
    i64 total = 0;
    for (i64 i = 0; i < s; i++) { i64 c = toint(l->d[l->n == 1 ? 0 : i]); if (c < 0) die("a negative count"); total += c; }
    i64 shape[MAXR]; i64 *map[MAXR]; int perm[MAXR];
    for (int k = 0; k < x->rank; k++) {
        if (k == ax) {
            shape[k] = total; map[k] = iota_map(total); i64 o = 0;
            for (i64 i = 0; i < s; i++) { i64 c = (i64)l->d[l->n == 1 ? 0 : i]; while (c--) map[k][o++] = i; }
        } else { shape[k] = x->shape[k]; map[k] = iota_map(shape[k]); }
    }
    ident_perm(perm, x->rank);
    Arr *res = remap(x, x->rank, shape, map, perm, 0);
    free_maps(map, x->rank);
    dec(x);
    return res;
}
/* l \ r: r's items where l has 1s, and the fill where it has 0s. */
static Arr *expand(Arr *l, Arr *r) {
    need_nums(l);
    Arr *x = as_vec(r);
    int ax = x->rank - 1;
    i64 ones = 0;
    for (i64 i = 0; i < l->n; i++) { if (l->d[i] != 0 && l->d[i] != 1) die("\\ (expand) takes 0s and 1s"); ones += l->d[i] == 1; }
    if (ones != x->shape[ax]) die("expand needs as many 1s as there are items");
    i64 shape[MAXR]; i64 *map[MAXR]; int perm[MAXR];
    for (int k = 0; k < x->rank; k++) {
        if (k == ax) { shape[k] = l->n; map[k] = iota_map(l->n); i64 o = 0; for (i64 i = 0; i < l->n; i++) map[k][i] = l->d[i] == 1 ? o++ : -1; }
        else { shape[k] = x->shape[k]; map[k] = iota_map(shape[k]); }
    }
    ident_perm(perm, x->rank);
    Arr *res = remap(x, x->rank, shape, map, perm, fillof(x));
    free_maps(map, x->rank);
    dec(x);
    return res;
}

/* Compare major cells i and j of a and b, for sorting. */
static int cmp_cells(Arr *a, i64 i, Arr *b, i64 j, i64 cs) {
    for (i64 k = 0; k < cs; k++) {
        double x = a->d[i * cs + k], y = b->d[j * cs + k];
        if (x < y) return -1;
        if (x > y) return 1;
    }
    return 0;
}
static Arr *grade(Arr *x, int down) {
    if (!x->rank) die("⍋ and ⍒ grade a vector, or a matrix's rows");
    i64 n = x->shape[0], cs = cell_size(x);
    i64 *ix = zalloc(sizeof(i64) * (unsigned long)(n + 1)), *tmp = zalloc(sizeof(i64) * (unsigned long)(n + 1));
    for (i64 i = 0; i < n; i++) ix[i] = i;
    for (i64 w = 1; w < n; w *= 2)   /* a stable merge sort */
        for (i64 lo = 0; lo < n; lo += 2 * w) {
            i64 mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n, a = lo, b = mid, o = lo;
            while (a < mid || b < hi) {
                int takea;
                if (a >= mid) takea = 0; else if (b >= hi) takea = 1;
                else { int c = cmp_cells(x, ix[a], x, ix[b], cs); takea = down ? c >= 0 : c <= 0; }
                tmp[o++] = takea ? ix[a++] : ix[b++];
            }
            for (i64 i = lo; i < hi; i++) ix[i] = tmp[i];
        }
    Arr *r = avec(0, n);
    for (i64 i = 0; i < n; i++) r->d[i] = (double)ix[i];
    zfree(ix); zfree(tmp);
    return r;
}

static int matches(Arr *a, Arr *b) {
    if (a->rank != b->rank) return 0;
    for (int k = 0; k < a->rank; k++) if (a->shape[k] != b->shape[k]) return 0;
    if (a->n && a->chr != b->chr) return 0;
    for (i64 i = 0; i < a->n; i++) if (a->d[i] != b->d[i]) return 0;
    return 1;
}

/* Matrix inverse, or l ⌹ r: solve r x = l. Gauss-Jordan with partial pivoting. */
static Arr *domino(Arr *l, Arr *r) {
    need_nums(r);
    i64 msh[2] = { r->rank == 1 ? r->n : 1, 1 };
    Arr *m = r->rank == 2 ? inc(r) : areshape(r, 2, msh);
    i64 n = m->shape[0];
    if (m->shape[1] != n) { dec(m); die("⌹ needs a square matrix"); }
    i64 cols;
    Arr *rhs;
    if (l) {
        need_nums(l);
        if (alen(l) != n) die("the two sides of ⌹ need the same number of rows");
        i64 sh[2] = { n, 1 };
        rhs = l->rank == 2 ? inc(l) : areshape(l, 2, sh);
    } else {
        i64 sh[2] = { n, n };
        rhs = anew(0, 2, sh);
        for (i64 i = 0; i < n * n; i++) rhs->d[i] = i / n == i % n;
    }
    cols = rhs->shape[1];
    i64 w = n + cols;
    double *t = zalloc(sizeof(double) * (unsigned long)(n * w + 1));
    for (i64 i = 0; i < n; i++) {
        for (i64 j = 0; j < n; j++) t[i * w + j] = m->d[i * n + j];
        for (i64 j = 0; j < cols; j++) t[i * w + n + j] = rhs->d[i * cols + j];
    }
    for (i64 c = 0; c < n; c++) {
        i64 p = c; double best = 0;
        for (i64 i = c; i < n; i++) { double v = t[i * w + c]; if (v < 0) v = -v; if (v > best) { best = v; p = i; } }
        if (best < 1e-12) { zfree(t); die("that matrix has no inverse"); }
        if (p != c) for (i64 j = 0; j < w; j++) { double x = t[c * w + j]; t[c * w + j] = t[p * w + j]; t[p * w + j] = x; }
        double piv = t[c * w + c];
        for (i64 j = 0; j < w; j++) t[c * w + j] /= piv;
        for (i64 i = 0; i < n; i++) if (i != c && t[i * w + c] != 0) {
            double f = t[i * w + c];
            for (i64 j = 0; j < w; j++) t[i * w + j] -= f * t[c * w + j];
        }
    }
    Arr *res;
    if (l && l->rank < 2) { res = avec(0, n); for (i64 i = 0; i < n; i++) res->d[i] = t[i * w + n]; }
    else { i64 sh[2] = { n, cols }; res = anew(0, 2, sh); for (i64 i = 0; i < n; i++) for (i64 j = 0; j < cols; j++) res->d[i * cols + j] = t[i * w + n + j]; }
    zfree(t); dec(m); dec(rhs);
    return res;
}

/* An array as text: what printing shows, and ⍕. */
static Arr *format(Arr *x) {
    if (x->chr) return inc(x);
    i64 rows = 1, cols = lastlen(x);
    for (int k = 0; k + 1 < x->rank; k++) rows *= x->shape[k];
    char (*cells)[40] = zalloc(40 * (unsigned long)(x->n + 1));
    int *len = zalloc(sizeof(int) * (unsigned long)(x->n + 1));
    int *width = zcalloc(sizeof(int) * (unsigned long)(cols + 1));
    for (i64 i = 0; i < x->n; i++) {
        len[i] = fmt_num(x->d[i], cells[i]);
        int chars = 0; for (int j = 0; j < len[i]; j++) chars += ((unsigned char)cells[i][j] & 0xC0) != 0x80;
        i64 c = i % (cols ? cols : 1);
        if (chars > width[c]) width[c] = chars;
    }
    i64 plane = x->rank >= 3 ? x->shape[x->rank - 2] : rows;
    i64 linew = 0;
    for (i64 c = 0; c < cols; c++) linew += width[c] + (c ? 1 : 0);
    /* lines of text, as code points */
    i64 nlines = rows + (x->rank >= 3 && plane ? rows / plane - 1 : 0);
    i64 shape[2] = { nlines, linew };
    Arr *r;
    if (x->rank <= 1) { shape[0] = linew; r = anew(1, 1, shape); }
    else r = anew(1, 2, shape);
    for (i64 i = 0; i < r->n; i++) r->d[i] = ' ';
    i64 line = 0;
    for (i64 row = 0; row < rows; row++) {
        if (x->rank >= 3 && row && plane && row % plane == 0) line++;
        i64 col = 0;
        for (i64 c = 0; c < cols; c++) {
            i64 i = row * cols + c;
            int chars = 0; for (int j = 0; j < len[i]; j++) chars += ((unsigned char)cells[i][j] & 0xC0) != 0x80;
            i64 at = col + (x->rank <= 1 ? 0 : width[c] - chars);   /* numbers line up on the right in a matrix */
            const char *p = cells[i], *e = cells[i] + len[i];
            while (p < e) r->d[line * linew + at++] = utf8(&p, e);
            col += (x->rank <= 1 ? chars : width[c]) + 1;
        }
        line++;
    }
    if (x->rank <= 1) {   /* a vector: single spaces, so its real width */
        i64 w = 0; for (i64 i = 0; i < x->n; i++) { int chars = 0; for (int j = 0; j < len[i]; j++) chars += ((unsigned char)cells[i][j] & 0xC0) != 0x80; w += chars + (i ? 1 : 0); }
        r->shape[0] = w; r->n = w;
    }
    zfree(cells); zfree(len); zfree(width);
    return r;
}

static void print(Arr *x) {
    Arr *t = format(x);
    i64 w = lastlen(t), lines = t->rank <= 1 ? 1 : t->n / (w ? w : 1);
    if (t->rank >= 2) lines = t->shape[0];
    for (i64 i = 0; i < lines; i++) {
        i64 e = w;
        while (e > 0 && t->d[i * w + e - 1] == ' ' && !x->chr) e--;
        for (i64 j = 0; j < e; j++) butf8(&out, (u32)t->d[i * w + j]);
        bs(&out, "\n");
    }
    if (out.n > 1 << 16) bflush(&out);
    dec(t);
}

static Arr *input_arr;
static Arr *read_input(void) {
    if (input_arr) return inc(input_arr);
    const char *in; int len;
    plat_input(&in, &len);
    const char *end = in + len;
    /* lines, without a last empty one */
    i64 lines = 0, width = 0;
    for (const char *p = in; p < end;) {
        i64 w = 0; while (p < end && *p != '\n') { if (*p != '\r') utf8(&p, end), w++; else p++; }
        if (p < end) p++;
        lines++; if (w > width) width = w;
    }
    i64 shape[2] = { lines, width };
    Arr *a = anew(1, 2, shape);
    i64 i = 0;
    for (const char *p = in; p < end;) {
        i64 w = 0;
        while (p < end && *p != '\n') { if (*p == '\r') { p++; continue; } a->d[i * width + w++] = utf8(&p, end); }
        while (w < width) a->d[i * width + w++] = ' ';
        if (p < end) p++;
        i++;
    }
    input_arr = a;
    return inc(a);
}

static Arr *prim(u32 g, Arr *l, Arr *r) {
    if (is_scalar_fn(g)) return l ? scalar2(g, l, r) : scalar1(g, r);
    switch (g) {
    case G_RHO:
        if (!l) { Arr *s = avec(0, r->rank); for (int k = 0; k < r->rank; k++) s->d[k] = (double)r->shape[k]; return s; }
        return reshape(l, r);
    case G_COMMA:
        if (!l) { i64 n = r->n; return areshape(r, 1, &n); }
        return catenate(l, r, 0);
    case G_TABLE:
        if (!l) { i64 sh[2] = { alen(r), cell_size(r) }; if (!r->rank) sh[0] = 1; return areshape(r, 2, sh); }
        return catenate(l, r, 1);
    case G_IOTA:
        if (!l) {
            i64 n = toint(sval(r, "⍳'s argument"));
            if (n < 0) die("⍳ of a negative number");
            Arr *a = avec(0, n); for (i64 i = 0; i < n; i++) a->d[i] = (double)i; return a;
        } else {
            if (l->rank > 1) die("⍳ looks things up in a vector");
            Arr *res = anew(0, r->rank, r->shape);
            if (l->n && r->n && l->chr != r->chr) { for (i64 i = 0; i < r->n; i++) res->d[i] = (double)l->n; return res; }
            Hash h; hbuild(&h, l);
            for (i64 i = 0; i < r->n; i++) { i64 v = hget(&h, r->d[i]); res->d[i] = v < 0 ? (double)l->n : (double)v; }
            hfree(&h);
            return res;
        }
    case G_WHERE: {
        if (l) die("⍸ takes one argument");
        need_nums(r);
        i64 count = 0;
        for (i64 i = 0; i < r->n; i++) { i64 c = toint(r->d[i]); if (c < 0) die("⍸ of a negative number"); count += c; }
        if (r->rank <= 1) {
            Arr *a = avec(0, count); i64 o = 0;
            for (i64 i = 0; i < r->n; i++) for (i64 c = (i64)r->d[i]; c > 0; c--) a->d[o++] = (double)i;
            return a;
        }
        i64 sh[2] = { count, r->rank }, st[MAXR]; Arr *a = anew(0, 2, sh); i64 o = 0;
        strides(r, st);
        for (i64 i = 0; i < r->n; i++) for (i64 c = (i64)r->d[i]; c > 0; c--) {
            i64 rem = i;
            for (int k = 0; k < r->rank; k++) { a->d[o++] = (double)(rem / st[k]); rem %= st[k]; }
        }
        return a;
    }
    case G_TAKE: case G_PICK:
        if (!l) { Arr *a = ascalar(r->n ? r->d[0] : fillof(r)); a->chr = r->chr; return a; }
        if (g == G_TAKE) return takedrop(l, r, 0);
        {   /* i ⊃ x: the element at index i (one number for each axis) */
            need_nums(l);
            Arr *x = as_vec(r);
            if (l->n != x->rank) { dec(x); die("⊃ needs one index for each axis"); }
            i64 st[MAXR], off = 0; strides(x, st);
            for (int k = 0; k < x->rank; k++) {
                i64 v = toint(l->d[k]);
                if (v < 0 || v >= x->shape[k]) { dec(x); die("⊃'s index is out of range"); }
                off += v * st[k];
            }
            Arr *a = ascalar(x->d[off]); a->chr = x->chr; dec(x); return a;
        }
    case G_DROP:
        if (!l) die("↓ needs a count on its left");
        return takedrop(l, r, 1);
    case G_ROT: return rotate(l, r, 0);
    case G_ROT1: return rotate(l, r, 1);
    case G_TRANS:
        if (l) die("Jot's ⍉ only reverses the axes (no left side)");
        return transpose(r);
    case G_EPS:
        if (!l) { i64 n = r->n; return areshape(r, 1, &n); }
        {
            Arr *res = anew(0, l->rank, l->shape);
            if (l->n && r->n && l->chr != r->chr) { for (i64 i = 0; i < l->n; i++) res->d[i] = 0; return res; }
            Hash h; hbuild(&h, r);
            for (i64 i = 0; i < l->n; i++) res->d[i] = hget(&h, l->d[i]) >= 0;
            hfree(&h);
            return res;
        }
    case G_GUP: case G_GDN:
        if (l) die("⍋ and ⍒ take one argument");
        return grade(r, g == G_GDN);
    case G_MATCH:
        if (!l) return ascalar(r->rank ? 1 : 0);
        return ascalar(matches(l, r));
    case G_NMATCH:
        if (!l) return ascalar((double)alen(r));
        return ascalar(!matches(l, r));
    case G_LEFT: return inc(l ? l : r);
    case G_RIGHT: return inc(r);
    case G_SQUAD: {
        if (!l) die("⌷ needs indices on its left");
        need_nums(l);
        Arr *idx[MAXR] = {0}; int n = (int)l->n;
        if (n > r->rank) die("more indices than axes");
        for (int k = 0; k < n; k++) idx[k] = ascalar(l->d[k]);
        Arr *res = index_arr(r, idx, r->rank);
        for (int k = 0; k < n; k++) dec(idx[k]);
        return res;
    }
    case G_DECODE: {
        if (!l) die("⊥ needs a base on its left");
        need_nums(l); need_nums(r);
        Arr *v = as_vec(r);
        if (v->rank != 1) { dec(v); die("Jot's ⊥ decodes a vector"); }
        double acc = 0;
        for (i64 i = 0; i < v->n; i++) { double base = l->d[l->n == 1 ? 0 : i]; if (l->n != 1 && l->n != v->n) die("⊥ needs a base for each digit"); acc = acc * base + v->d[i]; }
        dec(v);
        return ascalar(acc);
    }
    case G_ENCODE: {
        if (!l) die("⊤ needs bases on its left");
        need_nums(l); need_nums(r);
        if (l->rank > 1 || r->rank > 1) die("Jot's ⊤ takes a vector of bases and a number or vector");
        i64 sh[2] = { l->n, r->n };
        Arr *res = r->rank ? anew(0, 2, sh) : avec(0, l->n);
        for (i64 j = 0; j < r->n; j++) {
            double x = r->d[j];
            for (i64 i = l->n - 1; i >= 0; i--) {
                double b = l->d[i];
                double digit = b ? residue(b, x) : x;
                res->d[i * r->n + j] = digit;
                x = b ? (x - digit) / b : 0;
            }
        }
        return res;
    }
    case G_DOMINO: return domino(l, r);
    case G_UNION: case G_INTER: {
        if (!l && g == G_INTER) die("∩ takes two arguments");
        Arr *a = l ? as_vec(l) : 0, *b = as_vec(r);
        if (b->rank != 1 || (a && a->rank != 1)) die("∪ and ∩ work on vectors");
        Hash h; hinit(&h, (a ? a->n : 0) + b->n + 1);
        Arr *res = avec(a ? (a->n ? a->chr : b->chr) : b->chr, (a ? a->n : 0) + b->n);
        i64 o = 0;
        if (g == G_UNION) {
            if (a) { for (i64 i = 0; i < a->n; i++) { res->d[o++] = a->d[i]; *hslot(&h, a->d[i]) = 1; } }
            for (i64 i = 0; i < b->n; i++) {
                if (a && a->n && b->chr != a->chr) die("can't join characters and numbers");
                i64 *s = hslot(&h, b->d[i]);
                if (*s < 0) { *s = 1; res->d[o++] = b->d[i]; }
            }
        } else {
            if (!(a->n && b->n && a->chr != b->chr)) {
                for (i64 i = 0; i < b->n; i++) *hslot(&h, b->d[i]) = 1;
                for (i64 i = 0; i < a->n; i++) if (hget(&h, a->d[i]) >= 0) res->d[o++] = a->d[i];
            }
        }
        hfree(&h);
        res->shape[0] = o; res->n = o;
        if (a) dec(a);
        dec(b);
        return res;
    }
    case G_NUP: case G_NDOWN: case G_NLEFT: case G_NRIGHT: return neighbor(g, l, r);
    case G_FMT:
        if (l) die("Jot's ⍕ takes one argument");
        return format(r);
    case G_SLASH: case G_SLASH1:
        if (!l) die("/ needs counts (or a function) on its left");
        return replicate(l, r, g == G_SLASH1);
    case G_BSLASH:
        if (!l) die("\\ needs 0s and 1s (or a function) on its left");
        return expand(l, r);
    case G_BSLASH1: die("⍀ is only scan (it needs a function on its left)");
    }
    die("internal: unknown primitive");
}

/* A vector without some elements: l ~ r. (~ is element-wise not, otherwise.) */
static Arr *without(Arr *l, Arr *r) {
    Arr *a = as_vec(l);
    if (a->rank != 1) die("~ (without) works on vectors");
    Arr *res = avec(a->chr, a->n);
    i64 o = 0;
    if (r->n && a->n && r->chr != a->chr) { for (i64 i = 0; i < a->n; i++) res->d[o++] = a->d[i]; }
    else {
        Hash h; hbuild(&h, r);
        for (i64 i = 0; i < a->n; i++) if (hget(&h, a->d[i]) < 0) res->d[o++] = a->d[i];
        hfree(&h);
    }
    res->shape[0] = o; res->n = o;
    dec(a);
    return res;
}

/* ------------------------------------------------------------ applying functions */

static Arr *call(Fn *f, Arr *l, Arr *r);

static int prim_scalar(Fn *f) { return f->kind == FN_PRIM && is_scalar_fn(f->glyph) ? (int)f->glyph : 0; }

/* f applied to single elements, as scalars. */
static double call_elems(Fn *f, double x, int xc, double y, int yc, int dyadic, int *rchr) {
    int g = prim_scalar(f);
    if (g && !xc && !yc) { *rchr = 0; return dyadic ? sc2((u32)g, x, y) : sc1((u32)g, y); }
    Arr *a = dyadic ? ascalar(x) : 0, *b = ascalar(y);
    if (a) a->chr = xc;
    b->chr = yc;
    Arr *res = call(f, a, b);
    if (a) dec(a);
    dec(b);
    if (res->n != 1) { dec(res); die("Jot's arrays aren't nested, so this function has to give a single value for each element"); }
    double v = res->d[0]; *rchr = res->chr; dec(res);
    return v;
}

/* f/ or f⌿ along an axis, and f\ f⍀ */
static Arr *reduce(Fn *f, Arr *x, int first, int scan) {
    if (!x->rank) return inc(x);
    int ax = first ? 0 : x->rank - 1;
    i64 n = x->shape[ax], outer = 1, inner = 1;
    for (int k = 0; k < ax; k++) outer *= x->shape[k];
    for (int k = ax + 1; k < x->rank; k++) inner *= x->shape[k];
    i64 shape[MAXR]; int rank = 0;
    for (int k = 0; k < x->rank; k++) if (scan || k != ax) shape[rank++] = x->shape[k];
    Arr *r = anew(0, rank, shape);
    int g = prim_scalar(f), chr = 0;
    if (!n && !scan) {
        double id;
        switch (g) {
        case G_PLUS: case G_MINUS: case G_OR: case G_NE: case G_LT: case G_GT: case G_STILE: id = 0; break;
        case G_TIMES: case G_DIV: case G_AND: case G_EQ: case G_LE: case G_GE: case G_STAR: case G_BANG: id = 1; break;
        case G_CEIL: id = -1.0 / 0.0; break;
        case G_FLOOR: id = 1.0 / 0.0; break;
        default: dec(r); die("reducing an empty array needs a function with an identity, like + or ×");
        }
        for (i64 i = 0; i < r->n; i++) r->d[i] = id;
        return r;
    }
    for (i64 o = 0; o < outer; o++)
        for (i64 in = 0; in < inner; in++) {
            double *src = x->d + o * n * inner + in;
            if (scan) {   /* each prefix, reduced from the right */
                double *dst = r->d + o * n * inner + in;
                if (g == G_PLUS && !x->chr) { double acc = 0; for (i64 i = 0; i < n; i++) { acc += src[i * inner]; dst[i * inner] = acc; } continue; }
                for (i64 i = 0; i < n; i++) {
                    double acc = src[i * inner]; int ac = x->chr;
                    for (i64 j = i - 1; j >= 0; j--) acc = call_elems(f, src[j * inner], x->chr, acc, ac, 1, &ac);
                    dst[i * inner] = acc; chr = ac;
                }
            } else {
                double acc = src[(n - 1) * inner]; int ac = x->chr;
                if (g && !x->chr) for (i64 i = n - 2; i >= 0; i--) acc = sc2((u32)g, src[i * inner], acc);
                else for (i64 i = n - 2; i >= 0; i--) acc = call_elems(f, src[i * inner], x->chr, acc, ac, 1, &ac);
                r->d[o * inner + in] = acc; chr = ac;
            }
        }
    r->chr = chr && r->n;
    return r;
}

static Arr *each(Fn *f, Arr *l, Arr *r) {
    if (l && !(l->n == 1 || r->n == 1)) {
        if (l->rank != r->rank) die("¨'s two sides have different ranks");
        for (int k = 0; k < l->rank; k++) if (l->shape[k] != r->shape[k]) die("¨'s two sides have different shapes");
    }
    Arr *big = l && r->n == 1 && l->n != 1 ? l : r;
    Arr *res = anew(0, big->rank, big->shape);
    int chr = 0;
    for (i64 i = 0; i < res->n; i++)
        res->d[i] = call_elems(f, l ? l->d[l->n == 1 ? 0 : i] : 0, l ? l->chr : 0, r->d[r->n == 1 ? 0 : i], r->chr, l != 0, &chr);
    res->chr = chr && res->n;
    return res;
}

static Arr *outer(Fn *f, Arr *l, Arr *r) {
    if (!l) die("∘. needs two arguments");
    if (l->rank + r->rank > MAXR) die("too many axes");
    i64 shape[MAXR]; int rank = 0;
    for (int k = 0; k < l->rank; k++) shape[rank++] = l->shape[k];
    for (int k = 0; k < r->rank; k++) shape[rank++] = r->shape[k];
    Arr *res = anew(0, rank, shape);
    int g = prim_scalar(f), chr = 0;
    i64 o = 0;
    if (g && (!l->chr && !r->chr)) {
        for (i64 i = 0; i < l->n; i++) {
            double x = l->d[i];
            for (i64 j = 0; j < r->n; j++) res->d[o++] = sc2((u32)g, x, r->d[j]);
        }
        return res;
    }
    if (g == G_EQ || g == G_NE) {
        for (i64 i = 0; i < l->n; i++) for (i64 j = 0; j < r->n; j++)
            res->d[o++] = (l->chr == r->chr && l->d[i] == r->d[j]) == (g == G_EQ);
        return res;
    }
    for (i64 i = 0; i < l->n; i++) for (i64 j = 0; j < r->n; j++)
        res->d[o++] = call_elems(f, l->d[i], l->chr, r->d[j], r->chr, 1, &chr);
    res->chr = chr && res->n;
    return res;
}

/* l f.g r: like matrix multiplication (+.×), along l's last axis and r's first. */
static Arr *inner(Fn *f, Fn *gf, Arr *l, Arr *r) {
    if (!l) die("f.g needs two arguments");
    i64 n = l->rank ? l->shape[l->rank - 1] : (r->rank ? r->shape[0] : 1);
    if (l->rank && r->rank && r->shape[0] != n) die("the two sides of f.g don't fit together (the last axis on the left and first on the right)");
    i64 shape[MAXR]; int rank = 0;
    for (int k = 0; k + 1 < l->rank; k++) shape[rank++] = l->shape[k];
    for (int k = 1; k < r->rank; k++) shape[rank++] = r->shape[k];
    Arr *res = anew(0, rank, shape);
    i64 A = l->rank ? l->n / (n ? n : 1) : 1, B = r->rank ? r->n / (n ? n : 1) : 1;
    if (!n) die("f.g along an empty axis");
    int fg = prim_scalar(f), gg = prim_scalar(gf), chr = 0;
    for (i64 a = 0; a < A; a++)
        for (i64 b = 0; b < B; b++) {
            double acc = 0; int ac = 0;
            for (i64 k = n - 1; k >= 0; k--) {
                double x = l->rank ? l->d[a * n + k] : l->d[0];
                double y = r->rank ? r->d[k * B + b] : r->d[0];
                double v; int vc;
                if (gg && !l->chr && !r->chr) { v = sc2((u32)gg, x, y); vc = 0; }
                else v = call_elems(gf, x, l->chr, y, r->chr, 1, &vc);
                if (k == n - 1) { acc = v; ac = vc; }
                else if (fg && !vc && !ac) acc = sc2((u32)fg, v, acc);
                else acc = call_elems(f, v, vc, acc, ac, 1, &ac);
            }
            res->d[a * B + b] = acc; chr = ac;
        }
    res->chr = chr && res->n;
    return res;
}

static int truthy(Arr *a, const char *what) {
    double v = sval(a, what);
    if (v != 0 && v != 1) { err_begin(); es(what); es(" should be 0 or 1"); err_end(); }
    return v == 1;
}

static Arr *apply_val(Val v, Arr *l, Arr *r) {   /* an operand: a function, or an array that is its own value */
    if (v.k == V_FN) return call(v.f, l, r);
    return inc(v.a);
}

static Arr *call_op(Fn *f, Arr *l, Arr *r) {
    Val a = f->l, b = f->r;
    switch (f->glyph) {
    case G_SLASH: case G_SLASH1: case G_BSLASH: case G_BSLASH1:
        if (l) die("Jot's reduce and scan take one argument");
        return reduce(a.f, r, f->glyph == G_SLASH1 || f->glyph == G_BSLASH1, f->glyph == G_BSLASH || f->glyph == G_BSLASH1);
    case G_EACH: return each(a.f, l, r);
    case G_SWAP: return call(a.f, r, l ? l : r);
    case G_OUTER: return outer(b.f, l, r);
    case G_DOT:
        if (a.k != V_FN || b.k != V_FN) die("f.g needs functions on both sides");
        return inner(a.f, b.f, l, r);
    case G_JOT:
        if (a.k == V_FN && b.k == V_FN) {   /* f∘g */
            Arr *t = call(b.f, 0, r); Arr *res = call(a.f, l, t); dec(t); return res;
        }
        if (l) die("a function bound to an array (like 2∘×) takes one argument");
        if (a.k == V_ARR) return call(b.f, a.a, r);   /* A∘f */
        return call(a.f, r, b.a);                       /* f∘A */
    case G_POWER: {
        if (a.k != V_FN) die("⍣ needs a function on its left");
        Arr *x = inc(r);
        if (b.k == V_ARR) {
            i64 n = ival(b.a, "⍣'s count");
            if (n < 0) die("⍣ can't go backwards");
            for (i64 i = 0; i < n; i++) { Arr *y = call(a.f, l, x); dec(x); x = y; }
            return x;
        }
        for (;;) {   /* until (new g old) */
            Arr *y = call(a.f, l, x);
            Arr *t = call(b.f, y, x);
            int done = truthy(t, "⍣'s test");
            dec(t); dec(x); x = y;
            if (done) return x;
        }
    }
    }
    die("internal: unknown operator");
}

static Arr *call_dfn(Fn *f, Arr *l, Arr *r);

static Arr *call(Fn *f, Arr *l, Arr *r) {
    switch (f->kind) {
    case FN_PRIM:
        if (f->glyph == G_TILDE && l) return without(l, r);
        return prim(f->glyph, l, r);
    case FN_DFN: return call_dfn(f, l, r);
    case FN_OP: return call_op(f, l, r);
    case FN_FORK: {
        Arr *x = call(f->c.f, l, r);
        Arr *y = apply_val(f->l, l, r);
        Arr *res = call(f->r.f, y, x);
        dec(x); dec(y);
        return res;
    }
    case FN_ATOP: {
        Arr *x = call(f->c.f, l, r);
        Arr *res = call(f->r.f, 0, x);
        dec(x);
        return res;
    }
    }
    die("internal: call");
}

/* ------------------------------------------------------------ evaluating */

static Val expr(Env *env, int i, int j);

static Val lookup_tok(Env *env, Tok *t) {
    Val *v = lookup(env, t->sym);
    if (!v) {
        err_begin();
        if (t->t == T_ALPHA) es("⍺ (alpha) has no value: this function was called with one argument");
        else if (t->t == T_OMEGA) es("⍵ (omega) is only inside { }");
        else { es("nothing is called "); ew(t->s, t->len); }
        err_end();
    }
    return vinc(*v);
}

/* The index expressions between [ and ], split by ; (an empty one means all). */
static int index_list(Env *env, int open, Arr **idx) {
    int close = toks[open].match, n = 0, s = open + 1;
    for (int p = open + 1; p <= close; p++) {
        Tok *t = &toks[p];
        if (p == close || t->t == T_SEMI) {
            if (n == MAXR) die("too many indices");
            int empty = 1;
            for (int q = s; q < p; q++) if (toks[q].t != T_NEWLINE) empty = 0;
            if (empty) idx[n++] = 0;
            else {
                Val v = expr(env, s, p);
                if (v.k != V_ARR) die("an index should be an array");
                idx[n++] = v.a;
            }
            s = p + 1;
        } else if (t->match >= 0 && t->match > p) p = t->match;
    }
    return n;
}

/* One operand for an operator (the right one: ⍣≡, f.g, ∘.f): a single token or group. */
static Val operand(Env *env, int *pp, int j) {
    int p = *pp;
    if (p >= j) die("this operator needs something on its right");
    Tok *t = &toks[p];
    Val v;
    switch (t->t) {
    case T_NUM: v = varr(ascalar(t->num)); *pp = p + 1; return v;
    case T_NAME: case T_ALPHA: case T_OMEGA: v = lookup_tok(env, t); *pp = p + 1; return v;
    case T_LPAR: v = expr(env, p + 1, t->match); *pp = t->match + 1; return v;
    case T_LBRACE: {
        Fn *f = fnew(FN_DFN); f->env = env; env->rc++; f->body = p;
        *pp = t->match + 1; return vfn(f);
    }
    case T_GLYPH:
        if (role(t->glyph) == R_FN || role(t->glyph) == R_FNOP) { *pp = p + 1; return vfn(fprim(t->glyph)); }
    }
    die("this operator needs a function or array on its right");
}

static Fn *derive(u32 g, Val l, Val r) { Fn *f = fnew(FN_OP); f->glyph = g; f->l = l; f->r = r; return f; }

static int shy;   /* the last expression was an assignment: don't print it */

/* Evaluate tokens [i, j): build the items (arrays and functions, with
 * operators applied as they come), then apply the functions right to left. */
static Val expr(Env *env, int i, int j) {
    int cap = j - i + 2, n = 0;
    Val *it = zalloc(sizeof(Val) * (unsigned long)cap);
    char *lit = zcalloc((unsigned long)cap);   /* the item is a run of number literals */
    int p = i;
    shy = 0;
    while (p < j) {
        Tok *t = &toks[p];
        cur_line = t->line;
        switch (t->t) {
        case T_NEWLINE: p++; continue;
        case T_NUM: {
            int q = p; while (q < j && toks[q].t == T_NUM) q++;
            Arr *a = q - p == 1 ? ascalar(t->num) : avec(0, q - p);
            if (q - p > 1) for (int k = p; k < q; k++) a->d[k - p] = toks[k].num;
            lit[n] = 1; it[n++] = varr(a); p = q; continue;
        }
        case T_STR: {
            Arr *a = t->ncp == 1 ? ascalar(t->cps[0]) : avec(1, t->ncp);
            a->chr = 1;
            for (int k = 0; k < t->ncp; k++) a->d[k] = t->cps[k];
            it[n++] = varr(a); p++; continue;
        }
        case T_QUAD:
            if (p + 1 < j && toks[p + 1].t == T_ASSIGN) {   /* ⎕ ← x prints x */
                Val v = expr(env, p + 2, j);
                if (v.k != V_ARR) die("⎕← prints arrays");
                print(v.a);
                it[n++] = v; p = j; shy = 1; continue;
            }
            die("⎕ is only for printing, as ⎕←");
        case T_NAME: case T_ALPHA: case T_OMEGA: {
            if (p + 1 < j && toks[p + 1].t == T_ASSIGN) {
                if (t->t == T_OMEGA) die("⍵ can't be assigned");
                Val v = expr(env, p + 2, j);
                bind(env, t->sym, vinc(v));
                it[n++] = v; p = j; shy = 1; continue;
            }
            if (p + 1 < j && toks[p + 1].t == T_LBRACK && toks[p + 1].match + 1 < j && toks[toks[p + 1].match + 1].t == T_ASSIGN) {
                int close = toks[p + 1].match;   /* name[i] ← v */
                Val v = expr(env, close + 2, j);
                if (v.k != V_ARR) die("only arrays go in an array");
                Arr *idx[MAXR]; int ni = index_list(env, p + 1, idx);
                Val *slot = 0;
                for (int k = 0; k < env->n; k++) if (env->syms[k] == t->sym) slot = &env->vals[k];
                if (!slot) {   /* make a local copy of an outer variable */
                    Val outerv = lookup_tok(env, t);
                    bind(env, t->sym, outerv);
                    for (int k = 0; k < env->n; k++) if (env->syms[k] == t->sym) slot = &env->vals[k];
                }
                if (slot->k != V_ARR) die("only arrays can be indexed");
                if (slot->a->rc > 1) { Arr *c = acopy(slot->a); dec(slot->a); slot->a = c; }
                cur_line = t->line;
                index_set(slot->a, idx, ni, v.a);
                for (int k = 0; k < ni; k++) if (idx[k]) dec(idx[k]);
                it[n++] = v; p = j; shy = 1; continue;
            }
            it[n++] = lookup_tok(env, t); p++; continue;
        }
        case T_LPAR: {
            if (t->match == p + 1) die("() is empty");
            it[n++] = expr(env, p + 1, t->match); shy = 0;
            p = t->match + 1; continue;
        }
        case T_LBRACE: {
            Fn *f = fnew(FN_DFN); f->env = env; env->rc++; f->body = p;
            it[n++] = vfn(f); p = t->match + 1; continue;
        }
        case T_LBRACK: {
            if (!n || it[n - 1].k != V_ARR) die("[ ] indexes an array, so it goes right after one");
            Arr *idx[MAXR]; int ni = index_list(env, p, idx);
            cur_line = t->line;
            Arr *res = index_arr(it[n - 1].a, idx, ni);
            for (int k = 0; k < ni; k++) if (idx[k]) dec(idx[k]);
            vdec(it[n - 1]); it[n - 1] = varr(res);
            p = t->match + 1; continue;
        }
        case T_GLYPH: {
            u32 g = t->glyph; int ro = role(g);
            if (ro == R_NIL) { it[n++] = varr(g == G_INPUT ? read_input() : avec(0, 0)); p++; continue; }
            if (ro == R_FNOP && n && it[n - 1].k == V_FN) ro = R_MOP;
            if (ro == R_FNOP) ro = R_FN;
            if (ro == R_FN) { it[n++] = vfn(fprim(g)); p++; continue; }
            if (ro == R_MOP) {
                if (!n || it[n - 1].k != V_FN) { err_begin(); ew(t->s, t->len); es(" needs a function on its left"); err_end(); }
                it[n - 1] = vfn(derive(g, it[n - 1], none)); p++; continue;
            }
            /* a dyadic operator: its left operand is the last item, its right one comes next */
            p++;
            if (g == G_OUTER) { Val r = operand(env, &p, j); if (r.k != V_FN) die("∘. needs a function on its right"); it[n++] = vfn(derive(g, none, r)); continue; }
            if (!n) { err_begin(); ew(t->s, t->len); es(" needs something on its left"); err_end(); }
            Val r = operand(env, &p, j);
            it[n - 1] = vfn(derive(g, it[n - 1], r));
            continue;
        }
        case T_ASSIGN: die("← needs a name on its left");
        case T_COLON: die("a guard (cond : result) goes in a { } function");
        default: { err_begin(); es("didn't expect "); ew(t->s, t->len); es(" here"); err_end(); }
        }
    }
    if (!n) die("an empty expression");
    /* Stranding: single values (and runs of numbers) side by side are a vector, as in 1 2 x 3. */
    int m = 0;
    for (int k = 0; k < n;) {
        int e = k;
        while (e < n && it[e].k == V_ARR) e++;
        if (e - k > 1) {
            i64 len = 0; int chr = -1;
            for (int q = k; q < e; q++) {
                Arr *a = it[q].a;
                if (a->rank && !lit[q]) die("two arrays side by side need a function between them (Jot has no nested arrays, so only single values can stand side by side)");
                if (chr >= 0 && a->chr != chr) die("can't put characters and numbers in one vector");
                chr = a->chr; len += a->n;
            }
            Arr *v = avec(chr, len); i64 o = 0;
            for (int q = k; q < e; q++) { for (i64 x = 0; x < it[q].a->n; x++) v->d[o++] = it[q].a->d[x]; vdec(it[q]); }
            it[m++] = varr(v); k = e;
        } else if (e > k) it[m++] = it[k++];
        else it[m++] = it[k++];
    }
    n = m;
    zfree(lit);
    Val res;
    if (it[n - 1].k == V_ARR) {   /* … A f B: apply right to left */
        Val acc = it[n - 1];
        int k = n - 2;
        while (k >= 0) {
            if (it[k].k != V_FN) die("internal: two arrays side by side");
            Fn *f = it[k].f;
            Arr *rr;
            if (k >= 1 && it[k - 1].k == V_ARR) { rr = call(f, it[k - 1].a, acc.a); vdec(it[k - 1]); vdec(it[k]); k -= 2; }
            else { rr = call(f, 0, acc.a); vdec(it[k]); k -= 1; }
            vdec(acc); acc = varr(rr);
            shy = 0;
        }
        res = acc;
    } else {   /* a train: (f g h) is a fork, (g h) an atop */
        Val fn = it[n - 1];
        int k = n - 1;
        while (k >= 2) {
            if (it[k - 1].k != V_FN) die("the middle of a train has to be a function");
            Fn *f = fnew(FN_FORK); f->l = it[k - 2]; f->r = it[k - 1]; f->c = fn;
            fn = vfn(f); k -= 2;
        }
        if (k == 1) {
            if (it[0].k != V_FN) die("a train can't start with an array here");
            Fn *f = fnew(FN_ATOP); f->r = it[0]; f->c = fn; fn = vfn(f);
        }
        res = fn;
    }
    zfree(it);
    return res;
}

/* Statements, separated by ⋄ or new lines (not inside brackets): call each(start, end). */
static int next_stmt(int p, int j) {   /* the end of the statement starting at p */
    while (p < j && toks[p].t != T_DIAMOND && toks[p].t != T_NEWLINE) {
        if (toks[p].match > p) p = toks[p].match;
        p++;
    }
    return p;
}
static int find_colon(int s, int e) {
    for (int p = s; p < e; p++) {
        if (toks[p].t == T_COLON) return p;
        if (toks[p].match > p) p = toks[p].match;
    }
    return -1;
}

static Arr *call_dfn(Fn *f, Arr *l, Arr *r) {
    Tok *open = &toks[f->body];
    int saved_line = cur_line;
    if (open->active) { cur_line = open->line; die("this { } function calls itself, which Jot doesn't allow (wasm's stack is small): try ⍣, / or ¨"); }
    open->active = 1;
    Env *e = envnew(f->env);
    bind(e, 1, varr(inc(r)));
    if (l) bind(e, 0, varr(inc(l)));
    int j = open->match;
    Val result = none;
    for (int s = f->body + 1; s < j;) {
        int t = next_stmt(s, j);
        if (t > s) {
            int c = find_colon(s, t);
            if (c >= 0) {
                cur_line = toks[s].line;
                if (c == s) die("a guard needs a condition before its :");
                Val cond = expr(e, s, c);
                if (cond.k != V_ARR) die("a guard's condition should be 0 or 1");
                int yes = truthy(cond.a, "a guard's condition");
                vdec(cond);
                if (yes) { result = expr(e, c + 1, t); break; }
            } else if (toks[s].t == T_ALPHA && s + 1 < t && toks[s + 1].t == T_ASSIGN) {
                if (!l) { Val v = expr(e, s + 2, t); bind(e, 0, v); }   /* ⍺'s default */
            } else {
                Val v = expr(e, s, t);
                if (!shy) { vdec(result); result = v; break; }
                vdec(result); result = v;
            }
        }
        s = t + 1;
    }
    open->active = 0;
    envdec(e);
    cur_line = saved_line;
    if (result.k == V_NONE) { cur_line = open->line; die("this { } function ended without a result"); }
    if (result.k != V_ARR) { cur_line = open->line; die("a { } function has to give an array"); }
    return result.a;
}

/* ------------------------------------------------------------ the program */

static void reset(void) {
    heap_used = 0;
    for (int k = 0; k < 64; k++) free_list[k] = 0;
    toks = 0; ntoks = captoks = 0; nsyms = 0; input_arr = 0; out = (Buf){0};
    cur_line = 1;
    intern("\xe2\x8d\xba", 3); intern("\xe2\x8d\xb5", 3);
}

static void load(const char *name, const char *src, int len) {
    reset();
    file_name = name;
    lex(src, src + len, 0);
    match_brackets();
}

void jot_run(const char *name, const char *src, int len) {
    load(name, src, len);
    global = envnew(0);
    for (int s = 0; s < ntoks;) {
        int t = next_stmt(s, ntoks);
        int blank = 1; for (int q = s; q < t; q++) if (toks[q].t != T_NEWLINE) blank = 0;
        if (!blank) {
            cur_line = toks[s].line;
            Val v = expr(global, s, t);
            if (v.k == V_ARR && !shy) print(v.a);
            vdec(v);
        }
        s = t + 1;
    }
    bflush(&out);
}

/* The same program in glyphs, with one-letter names, no comments and no
 * spaces it doesn't need. A { } over several lines goes on one, with ⋄. */
void jot_terse(const char *name, const char *src, int len) {
    load(name, src, len);
    int *shortname = zalloc(sizeof(int) * (unsigned long)(nsyms + 1));
    for (int i = 0; i < nsyms; i++) shortname[i] = -1;
    int next = 0;
    Buf b = {0};
    int braces = 0, parens = 0, prev = -1;   /* prev: the last token written */
    int pending = 0;                         /* 1: a new line, 2: ⋄ */
    for (int i = 0; i < ntoks; i++) {
        Tok *t = &toks[i];
        if (t->t == T_NEWLINE || t->t == T_DIAMOND) {
            if (parens) continue;
            if (prev >= 0 && toks[prev].t != T_LBRACE) pending = braces ? 2 : 1;
            continue;
        }
        if (pending && prev >= 0) {
            if (pending == 2 && t->t != T_RBRACE) bs(&b, "\xe2\x8b\x84");
            if (pending == 1) bs(&b, "\n");
        }
        int wordy = t->t == T_NAME || t->t == T_NUM;
        if (!pending && prev >= 0 && wordy && (toks[prev].t == T_NAME || toks[prev].t == T_NUM)) bs(&b, " ");
        pending = 0;
        if (t->t == T_NAME) {
            if (shortname[t->sym] < 0) {
                for (;;) {   /* a, b, … z, aa, ab, …, skipping any that are English names */
                    char nm[8]; int k = 0, v = next++;
                    char rev[8]; int m = 0;
                    do { rev[m++] = (char)('a' + v % 26); v = v / 26 - 1; } while (v >= 0);
                    while (m) nm[k++] = rev[--m];
                    if (alias_of(nm, k) < 0) { shortname[t->sym] = next - 1; break; }
                }
            }
            char nm[8]; int k = 0, v = shortname[t->sym]; char rev[8]; int m = 0;
            do { rev[m++] = (char)('a' + v % 26); v = v / 26 - 1; } while (v >= 0);
            while (m) nm[k++] = rev[--m];
            bput(&b, nm, k);
        } else bput(&b, t->s, t->len);
        if (t->t == T_LBRACE) braces++;
        if (t->t == T_RBRACE) braces--;
        if (t->t == T_LPAR || t->t == T_LBRACK) parens++;
        if (t->t == T_RPAR || t->t == T_RBRACK) parens--;
        prev = i;
    }
    if (prev >= 0) bs(&b, "\n");
    bflush(&b);
}
