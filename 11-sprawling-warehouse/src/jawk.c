/* Jawk: see jawk.h.
 *
 * A program is compiled in three steps: `scan` finds every definition (so
 * order doesn't matter), `compile_all` turns bodies into instructions, and the
 * checker walks those instructions with an imaginary stack to see that every
 * word and rule does what its stack effect says. Then `run_rules` runs awk's
 * loop, and `run` executes instructions on explicit stacks, never recursing in
 * C for a Jawk call.
 */
#include <stdint.h>
#include "jawk.h"
#include "prelude.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t i64;

static void mcopy(void *d, const void *s, unsigned long n) { __builtin_memcpy(d, s, n); }
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int meq(const char *a, const char *b, int n) { for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0; return 1; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_space(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static int is_wordc(int c) { return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }

static _Noreturn void die(const char *msg);

/* ------------------------------------------------------------ memory */

static u8 heap[1024u << 20] __attribute__((aligned(16)));
static unsigned long heap_used;
static void *free_list[40];
static unsigned long live_bytes, next_gc;

#define GC_MIN (32ul << 20)

static void *bump(unsigned long n) {
    n = (n + 15) & ~15ul;
    if (n > sizeof heap - heap_used) die("out of memory (Jawk has 1 GB)");
    void *p = heap + heap_used; heap_used += n;
    return p;
}
/* Blocks come in powers of two, with the size class in a 16-byte header. */
static void *zalloc(unsigned long n) {
    int k = 5;
    if (n > sizeof heap / 2) die("out of memory (Jawk has 1 GB)");
    while ((1ul << k) < n + 16) k++;
    u8 *p = free_list[k];
    if (p) free_list[k] = *(void **)p; else p = bump(1ul << k);
    *(int *)p = k; live_bytes += 1ul << k;
    return p + 16;
}
static void zfree(void *q) {
    u8 *p = (u8 *)q - 16; int k = *(int *)p;
    live_bytes -= 1ul << k;
    *(void **)p = free_list[k]; free_list[k] = p;
}

/* ------------------------------------------------------------ values */

enum { NIL, NUM, STR, ARR, MAP, RE, QUOT, COMPOSE, CURRY, ENV };

typedef struct Obj Obj;
typedef struct { int tag; union { double n; Obj *o; }; } Val;

struct Obj {
    Obj *next, *gray;
    u8 type, mark;
    int n, cap;      /* length; for ARR and MAP, also what's allocated */
    void *p, *q;     /* STR: bytes. ARR: Vals. MAP: entries, index. QUOT: Code, env. ENV: Vals, parent */
};
typedef struct { Val k, v; Obj *text; u32 h; int live; } Entry;

static Obj *objects;
static Obj *onew(int type, int n, unsigned long extra) {
    Obj *o = zalloc(sizeof(Obj) + extra);
    o->next = objects; objects = o; o->gray = 0;
    o->type = (u8)type; o->mark = 0; o->n = n; o->cap = 0; o->p = o + 1; o->q = 0;
    return o;
}
static Val vo(Obj *o) { Val v; v.tag = o->type; v.o = o; return v; }
static Val vn(double n) { Val v; v.tag = NUM; v.n = n; return v; }
static const Val nil;
static Obj *snew(const char *s, int n) { Obj *o = onew(STR, n, (unsigned long)n); if (s) mcopy(o->p, s, (unsigned long)n); return o; }
static Val vs(const char *s, int n) { return vo(snew(s, n)); }
static Obj *anew(int cap) {
    Obj *o = onew(ARR, 0, 0);
    o->cap = cap; o->p = cap ? zalloc((unsigned long)cap * sizeof(Val)) : 0;
    return o;
}
static void apush(Obj *a, Val v) {
    if (a->n == a->cap) {
        int nc = a->cap ? a->cap * 2 : 3;
        Val *nb = zalloc((unsigned long)nc * sizeof(Val));
        if (a->n) mcopy(nb, a->p, (unsigned long)a->n * sizeof(Val));
        if (a->p) zfree(a->p);
        a->p = nb; a->cap = nc;
    }
    ((Val *)a->p)[a->n++] = v;
}
#define VALS(o) ((Val *)(o)->p)
#define CHARS(o) ((const char *)(o)->p)

/* ------------------------------------------------------------ output and errors */

typedef struct { char *b; int n, cap; } Buf;
static void bput(Buf *b, const char *s, int n) {
    if (b->n + n > b->cap) {
        int nc = b->cap ? b->cap : 256;
        while (nc < b->n + n) nc *= 2;
        char *nb = zalloc((unsigned long)nc);
        if (b->n) mcopy(nb, b->b, (unsigned long)b->n);
        if (b->b) zfree(b->b);
        b->b = nb; b->cap = nc;
    }
    mcopy(b->b + b->n, s, (unsigned long)n); b->n += n;
}
static void bs(Buf *b, const char *s) { bput(b, s, slen(s)); }
static void bc(Buf *b, char c) { bput(b, &c, 1); }

static char outb[1 << 16]; static int outn;
static void flush(void) { if (outn) plat_write(outb, outn); outn = 0; }
static void out(const char *s, int n) {
    if (n > (int)sizeof outb - outn) flush();
    if (n > (int)sizeof outb) { plat_write(s, n); return; }
    mcopy(outb + outn, s, (unsigned long)n); outn += n;
}
static void outs(const char *s) { out(s, slen(s)); }
static int put_int(char *b, i64 v) {
    char t[24]; int n = 0, k = 0; u64 u = v < 0 ? 0 - (u64)v : (u64)v;
    do t[n++] = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) b[k++] = '-';
    while (n) b[k++] = t[--n];
    return k;
}
static void outi(i64 v) { char t[24]; out(t, put_int(t, v)); }

static const char *file_name = "?";
static int cur_line;         /* negative inside the prelude */
static int running;
static double NR;
static int user_line(void);

static void err_begin(void) {
    int l = running ? user_line() : cur_line;
    if (l < 0) { outs("prelude"); l = -l; } else outs(file_name);
    outs(" line "); outi(l); outs(": ");
}
static _Noreturn void err_end(void) {
    if (running && NR > 0) { outs("\n  (reading line "); outi((i64)NR); outs(" of the input)"); }
    outs("\n"); flush(); plat_fail();
}
static _Noreturn void die(const char *msg) { err_begin(); outs(msg); err_end(); }
static _Noreturn void die3(const char *a, const char *s, int n, const char *b) { err_begin(); outs(a); out(s, n); outs(b); err_end(); }

/* ------------------------------------------------------------ numbers */

#define EXACT 9007199254740992.0    /* 2^53 */
static double vfloor(double x) { return __builtin_floor(x); }
static int is_int(double x) { return x == vfloor(x) && x > -EXACT && x < EXACT; }

static double vexp(double x) {
    const double LN2 = 0.69314718055994530942;
    if (x > 709.7) return 1.0 / 0.0;
    if (x < -745) return 0;
    double k = vfloor(x / LN2 + 0.5), r = x - k * LN2, term = 1, sum = 1;
    for (int i = 1; i < 24; i++) sum += term *= r / i;
    for (; k > 0; k--) sum *= 2;
    for (; k < 0; k++) sum /= 2;
    return sum;
}
static double vlog(double x) {     /* x > 0 */
    int e = 0;
    while (x > 1.5) { x /= 2; e++; }
    while (x < 0.75) { x *= 2; e--; }
    double s = (x - 1) / (x + 1), s2 = s * s, term = s, sum = 0;
    for (int i = 1; i < 60; i += 2) { sum += term / i; term *= s2; }
    return 2 * sum + e * 0.69314718055994530942;
}
static double vpow(double x, double y) {
    if (is_int(y) && y < 2e9 && y > -2e9) {
        i64 n = (i64)y; int neg = n < 0; if (neg) n = -n;
        double r = 1, b = x;
        while (n) { if (n & 1) r *= b; b *= b; n >>= 1; }
        return neg ? 1 / r : r;
    }
    if (y == 0.5 && x >= 0) return __builtin_sqrt(x);
    if (x < 0) die("a negative number to a fractional power");
    if (x == 0) return y > 0 ? 0 : 1.0 / 0.0;
    return vexp(y * vlog(x));
}

/* Digits of x >= 0 with `dec` decimals. */
static int put_fixed(char *b, double x, int dec) {
    if (dec > 15) dec = 15;
    double ip = vfloor(x), f = x - ip, p = vpow(10, dec);
    f = vfloor(f * p + 0.5);
    if (f >= p) { f -= p; ip += 1; }
    if (ip >= 9.2e18) die("that number is too big to print with decimals");
    int k = put_int(b, (i64)ip);
    if (dec) {
        b[k] = '.'; u64 u = (u64)f;
        for (int i = dec; i > 0; i--) { b[k + i] = (char)('0' + u % 10); u /= 10; }
        k += dec + 1;
    }
    return k;
}
/* Whole numbers in full; others to ten significant digits. */
static int fmt_num(double x, char *b) {
    int k = 0;
    if (x != x) { mcopy(b, "nan", 3); return 3; }
    if (x < 0) { b[k++] = '-'; x = -x; }
    if (x == 1.0 / 0.0) { mcopy(b + k, "inf", 3); return k + 3; }
    if (x == 0) { b[0] = '0'; return 1; }
    if (is_int(x)) return k + put_int(b + k, (i64)x);
    int e = 0; double m = x;
    while (m >= 10) { m /= 10; e++; }
    while (m < 1) { m *= 10; e--; }
    int plain = e >= -5 && e < 16;
    int dec = plain ? (e > 9 ? 0 : 9 - e) : 9;
    k += put_fixed(b + k, plain ? x : m, dec);
    if (dec) { while (b[k - 1] == '0') k--; if (b[k - 1] == '.') k--; }
    if (!plain) { b[k++] = 'e'; b[k++] = e < 0 ? '-' : '+'; k += put_int(b + k, e < 0 ? -e : e); }
    return k;
}

/* Does this text look like a number? Spaces around it are fine, as in awk. */
static int parse_num(const char *s, int n, double *v) {
    int i = 0, neg = 0, digits = 0;
    while (i < n && is_space(s[i])) i++;
    while (n > i && is_space(s[n - 1])) n--;
    if (i < n && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
    double x = 0;
    for (; i < n && is_digit(s[i]); i++, digits++) x = x * 10 + (s[i] - '0');
    if (i < n && s[i] == '.') {
        double f = 0, p = 1;
        for (i++; i < n && is_digit(s[i]); i++, digits++) if (p < 1e17) { f = f * 10 + (s[i] - '0'); p *= 10; }
        x += f / p;
    }
    if (!digits) return 0;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        int en = 0, ex = 0, d = 0;
        if (++i < n && (s[i] == '-' || s[i] == '+')) en = s[i++] == '-';
        for (; i < n && is_digit(s[i]); i++, d++) if (ex < 1000) ex = ex * 10 + (s[i] - '0');
        if (!d) return 0;
        x = en ? x / vpow(10, ex) : x * vpow(10, ex);
    }
    if (i != n) return 0;
    *v = neg ? -x : x;
    return 1;
}

/* ------------------------------------------------------------ regular expressions
 * Compiled to a small program and run by backtracking. A bit per (instruction,
 * position) stops it from trying anything twice, so there are no slow patterns. */

enum { R_CHAR, R_ANY, R_SET, R_SPLIT, R_JMP, R_SAVE, R_BOL, R_EOL, R_WORDB, R_NWORDB, R_MATCH };
typedef struct { int op, x, y; } RIns;
#define MAXCAP 20
typedef struct {
    RIns *in; int n, cap;
    u32 (*sets)[8]; int nsets, capsets;
    int ncap; u8 isnum[MAXCAP];
    int icase;
    const char *src; int srclen;
} Regex;

typedef struct { const char *p, *e; Regex *r; } RP;

static void rroom(Regex *r, int k) {
    if (r->n + k <= r->cap) return;
    int nc = r->cap ? r->cap : 32; while (nc < r->n + k) nc *= 2;
    RIns *nb = bump((unsigned long)nc * sizeof(RIns));
    if (r->n) mcopy(nb, r->in, (unsigned long)r->n * sizeof(RIns));
    r->in = nb; r->cap = nc;
}
static void remit(Regex *r, int op, int x, int y) { rroom(r, 1); r->in[r->n++] = (RIns){ op, x, y }; }
static void rinsert(Regex *r, int at, int op, int x, int y) {
    rroom(r, 1);
    for (int i = r->n++; i > at; i--) r->in[i] = r->in[i - 1];
    r->in[at] = (RIns){ op, x, y };
}
static int newset(Regex *r) {
    if (r->nsets == r->capsets) {
        int nc = r->capsets ? r->capsets * 2 : 8;
        u32 (*nb)[8] = bump((unsigned long)nc * 32);
        if (r->nsets) mcopy(nb, r->sets, (unsigned long)r->nsets * 32);
        r->sets = nb; r->capsets = nc;
    }
    for (int i = 0; i < 8; i++) r->sets[r->nsets][i] = 0;
    return r->nsets++;
}
static void setadd(u32 *s, int c) { s[c >> 5] |= 1u << (c & 31); }
static int sethas(const u32 *s, int c) { return s[c >> 5] >> (c & 31) & 1; }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

/* \d \w \s and their opposites */
static int rclass(u32 *s, int c) {
    int k = lower(c);
    if (k != 'd' && k != 'w' && k != 's') return 0;
    for (int i = 0; i < 256; i++) {
        int in = k == 'd' ? is_digit(i) : k == 'w' ? is_wordc(i) : is_space(i);
        if (in == (c == k)) setadd(s, i);
    }
    return 1;
}
static int resc(int c) { return c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c; }

static void ralt(RP *p);
static void rtext(RP *p, const char *s) { RP q = { s, s + slen(s), p->r }; ralt(&q); }
static int starts(RP *p, const char *s) { int n = slen(s); return p->e - p->p >= n && meq(p->p, s, n); }

static void rset(RP *p) {
    Regex *r = p->r; int id = newset(r), neg = 0, first = 1;
    if (p->p < p->e && *p->p == '^') { neg = 1; p->p++; }
    for (;; first = 0) {
        if (p->p >= p->e) die("this pattern has a [ without a ]");
        if (starts(p, "[:")) {
            static const char *names[] = { "[:digit:]", "[:space:]", "[:alpha:]", "[:alnum:]", "[:upper:]", "[:lower:]", "[:punct:]" };
            int k = 0; while (k < 7 && !starts(p, names[k])) k++;
            if (k == 7) die("unknown [:class:] in this pattern");
            p->p += slen(names[k]);
            for (int i = 0; i < 128; i++) {
                int up = i >= 'A' && i <= 'Z', lo = i >= 'a' && i <= 'z', d = is_digit(i);
                if (k == 0 ? d : k == 1 ? is_space(i) : k == 2 ? up || lo : k == 3 ? up || lo || d : k == 4 ? up : k == 5 ? lo
                    : i > 32 && i < 127 && !up && !lo && !d) setadd(r->sets[id], i);
            }
            continue;
        }
        int c = (u8)*p->p++;
        if (c == ']' && !first) break;
        if (c == '\\' && p->p < p->e) { c = (u8)*p->p++; if (rclass(r->sets[id], c)) continue; c = resc(c); }
        int hi = c;
        if (p->e - p->p >= 2 && p->p[0] == '-' && p->p[1] != ']') {
            p->p++; hi = (u8)*p->p++;
            if (hi == '\\' && p->p < p->e) hi = resc((u8)*p->p++);
            if (hi < c) die("a range in this pattern's [ ] is backwards");
        }
        for (; c <= hi; c++) {
            setadd(r->sets[id], c);
            if (r->icase) { setadd(r->sets[id], lower(c)); setadd(r->sets[id], upper(c)); }
        }
    }
    if (neg) for (int i = 0; i < 8; i++) r->sets[id][i] = ~r->sets[id][i];
    remit(r, R_SET, id, 0);
}

static void ratom(RP *p) {
    Regex *r = p->r;
    int c = (u8)*p->p++;
    if (c == '(') {
        int k = -1;
        if (starts(p, "?:")) p->p += 2;
        else if (starts(p, "?")) die("(?: ) is the only special group; name captures in the rule's stack effect");
        else {
            k = r->ncap++;
            if (k >= MAXCAP - 1) die("too many groups in this pattern");
            remit(r, R_SAVE, 2 * k + 2, 0);
        }
        ralt(p);
        if (p->p >= p->e) die("this pattern has a ( without a )");
        p->p++;
        if (k >= 0) remit(r, R_SAVE, 2 * k + 3, 0);
    } else if (c == '{') {
        int k = r->ncap;
        if (starts(p, "int}")) { p->p += 4; rtext(p, "(-?\\d+)"); r->isnum[k] = 1; }
        else if (starts(p, "num}")) { p->p += 4; rtext(p, "(-?\\d+(?:\\.\\d+)?)"); r->isnum[k] = 1; }
        else if (starts(p, "word}")) { p->p += 5; rtext(p, "(\\S+)"); }
        else die("in a pattern, { starts {int}, {num}, {word} or a count such as {2,3}. Write \\{ for a brace");
    } else if (c == '[') rset(p);
    else if (c == '.') remit(r, R_ANY, 0, 0);
    else if (c == '^') remit(r, R_BOL, 0, 0);
    else if (c == '$') remit(r, R_EOL, 0, 0);
    else if (c == '*' || c == '+' || c == '?') die("this pattern has a *, + or ? with nothing to repeat");
    else {
        if (c == '\\') {
            if (p->p >= p->e) die("this pattern ends in a \\");
            c = (u8)*p->p++;
            if (c == 'b') { remit(r, R_WORDB, 0, 0); return; }
            if (c == 'B') { remit(r, R_NWORDB, 0, 0); return; }
            u32 t[8] = { 0 };
            if (rclass(t, c)) { int id = newset(r); mcopy(r->sets[id], t, 32); remit(r, R_SET, id, 0); return; }
            c = resc(c);
        }
        remit(r, R_CHAR, r->icase ? lower(c) : c, 0);
    }
}

static void rcopy(Regex *r, const RIns *frag, int n) { for (int i = 0; i < n; i++) remit(r, frag[i].op, frag[i].x, frag[i].y); }
static void rsplit(Regex *r, int at, int enter, int skip, int lazy) { rinsert(r, at, R_SPLIT, lazy ? skip : enter, lazy ? enter : skip); }

static void rrepeat(RP *p) {
    Regex *r = p->r; int a = r->n;
    ratom(p);
    while (p->p < p->e) {
        int c = *p->p, lo, hi = -1;
        if (c == '*') lo = 0;
        else if (c == '+') lo = 1;
        else if (c == '?') { lo = 0; hi = 1; }
        else if (c == '{' && p->e - p->p > 1 && is_digit(p->p[1])) {
            const char *q = p->p + 1;
            for (lo = 0; q < p->e && is_digit(*q); q++) if (lo < 10000) lo = lo * 10 + (*q - '0');
            if (q < p->e && *q == ',') {
                if (++q < p->e && is_digit(*q)) for (hi = 0; q < p->e && is_digit(*q); q++) if (hi < 10000) hi = hi * 10 + (*q - '0');
            } else hi = lo;
            if (q >= p->e || *q != '}' || (hi >= 0 && hi < lo) || lo > 1000 || hi > 1000) die("a { } count in this pattern is wrong");
            p->p = q;
        } else break;
        p->p++;
        int lazy = p->p < p->e && *p->p == '?'; if (lazy) p->p++;
        int n = r->n - a;
        if (c == '*') { rsplit(r, a, 1, n + 2, lazy); remit(r, R_JMP, -(n + 1), 0); continue; }
        if (c == '+') { remit(r, R_SPLIT, lazy ? 1 : -n, lazy ? -n : 1); continue; }
        if (c == '?') { rsplit(r, a, 1, n + 1, lazy); continue; }
        RIns *frag = bump((unsigned long)n * sizeof(RIns) + 1); mcopy(frag, r->in + a, (unsigned long)n * sizeof(RIns));
        r->n = a;
        for (int i = 0; i < lo; i++) rcopy(r, frag, n);
        if (hi < 0) { int s = r->n; rcopy(r, frag, n); rsplit(r, s, 1, n + 2, lazy); remit(r, R_JMP, -(n + 1), 0); }
        else for (int i = lo; i < hi; i++) { int s = r->n; rcopy(r, frag, n); rsplit(r, s, 1, (hi - i) * (n + 1), lazy); }
        if (r->n > 100000) die("this pattern is too big");
    }
}
static void ralt(RP *p) {
    Regex *r = p->r; int a = r->n;
    while (p->p < p->e && *p->p != '|' && *p->p != ')') rrepeat(p);
    if (p->p < p->e && *p->p == '|') {
        p->p++;
        rinsert(r, a, R_SPLIT, 1, r->n - a + 2);
        int j = r->n; remit(r, R_JMP, 0, 0);
        ralt(p);
        r->in[j].x = r->n - j;
    }
}
static Regex *re_compile(const char *s, int n, int icase) {
    Regex *r = bump(sizeof *r);
    *r = (Regex){ .src = s, .srclen = n, .icase = icase };
    RP p = { s, s + n, r };
    ralt(&p);
    if (p.p < p.e) die("this pattern has a ) without a (");
    remit(r, R_MATCH, 0, 0);
    return r;
}

typedef struct { int pc, pos; } Job;
static Job jobs[1 << 20];
static u32 seen[1 << 21];
static int at_wordb(const char *s, int n, int i) { return (i > 0 && is_wordc((u8)s[i - 1])) != (i < n && is_wordc((u8)s[i])); }

/* Find the first match at or after `from`. cap[0], cap[1] are its ends, then
 * each group's (-1 if the group wasn't used). */
static int re_exec(const Regex *r, const char *s, int n, int from, int *cap) {
    i64 bits = (i64)r->n * (n + 1);
    if (bits > (i64)sizeof seen * 8) die("that text is too long for this pattern");
    for (i64 i = 0; i <= (bits - 1) >> 5; i++) seen[i] = 0;
    int slots = 2 * r->ncap + 2;
    for (int st = from; st <= n; st++) {
        int nj = 0;
        for (int i = 0; i < slots; i++) cap[i] = -1;
        jobs[nj++] = (Job){ 0, st };
        while (nj) {
            Job j = jobs[--nj];
            if (j.pc < 0) { cap[-j.pc] = j.pos; continue; }
            int pc = j.pc, i = j.pos;
            for (;;) {
                i64 b = (i64)pc * (n + 1) + i;
                if (seen[b >> 5] >> (b & 31) & 1) break;
                seen[b >> 5] |= 1u << (b & 31);
                const RIns *in = &r->in[pc];
                int ok = 1;
                switch (in->op) {
                case R_CHAR: ok = i < n && (r->icase ? lower((u8)s[i]) : (u8)s[i]) == in->x; i++; pc++; break;
                case R_ANY: ok = i < n; i++; pc++; break;
                case R_SET: ok = i < n && sethas(r->sets[in->x], (u8)s[i]); i++; pc++; break;
                case R_SPLIT:
                    if (nj + 2 > (int)(sizeof jobs / sizeof *jobs)) die("that text is too long for this pattern");
                    jobs[nj++] = (Job){ pc + in->y, i }; pc += in->x; break;
                case R_JMP: pc += in->x; break;
                case R_SAVE:
                    if (nj + 2 > (int)(sizeof jobs / sizeof *jobs)) die("that text is too long for this pattern");
                    jobs[nj++] = (Job){ -in->x, cap[in->x] }; cap[in->x] = i; pc++; break;
                case R_BOL: ok = i == 0; pc++; break;
                case R_EOL: ok = i == n; pc++; break;
                case R_WORDB: ok = at_wordb(s, n, i); pc++; break;
                case R_NWORDB: ok = !at_wordb(s, n, i); pc++; break;
                case R_MATCH: cap[0] = st; cap[1] = i; return 1;
                }
                if (!ok) break;
            }
        }
        if (r->in[0].op == R_BOL) break;
    }
    return 0;
}

/* ------------------------------------------------------------ text, truth, comparison */

static void repr(Buf *b, Val v, int depth) {
    char t[64];
    switch (v.tag) {
    case NUM: bput(b, t, fmt_num(v.n, t)); break;
    case STR:
        if (!depth) { bput(b, CHARS(v.o), v.o->n); break; }
        bc(b, '"');
        for (int i = 0; i < v.o->n; i++) {
            char c = CHARS(v.o)[i];
            if (c == '\n') bs(b, "\\n"); else if (c == '\t') bs(b, "\\t");
            else { if (c == '"' || c == '\\') bc(b, '\\'); bc(b, c); }
        }
        bc(b, '"'); break;
    case NIL: if (depth) bs(b, "\"\""); break;
    case ARR:
        if (depth > 100) { bs(b, "..."); break; }
        bs(b, "{ ");
        for (int i = 0; i < v.o->n; i++) { repr(b, VALS(v.o)[i], depth + 1); bc(b, ' '); }
        bc(b, '}'); break;
    case MAP:
        if (depth > 100) { bs(b, "..."); break; }
        bs(b, "H{ ");
        for (int i = 0; i < v.o->cap; i++) {
            Entry *e = (Entry *)v.o->p + i; if (!e->live) continue;
            repr(b, e->k, depth + 1); bc(b, ' '); repr(b, e->v, depth + 1); bc(b, ' ');
        }
        bc(b, '}'); break;
    case RE: { Regex *r = v.o->p; bc(b, '/'); bput(b, r->src, r->srclen); bc(b, '/'); if (r->icase) bc(b, 'i'); break; }
    default: bs(b, "[ ... ]");
    }
}
static Obj *tostr(Val v) {
    if (v.tag == STR) return v.o;
    if (v.tag == NUM) { char t[64]; int n = fmt_num(v.n, t); return snew(t, n); }
    Buf b = { 0 }; repr(&b, v, 0);
    Obj *o = snew(b.b, b.n);
    if (b.b) zfree(b.b);
    return o;
}
static int numeric(Val v, double *d) {
    if (v.tag == NUM) { *d = v.n; return 1; }
    if (v.tag == NIL) { *d = 0; return 1; }
    return v.tag == STR && parse_num(CHARS(v.o), v.o->n, d);
}
static int truthy(Val v) {
    double d;
    switch (v.tag) {
    case NIL: return 0;
    case NUM: return v.n != 0;
    case STR: return v.o->n > 0 && !(parse_num(CHARS(v.o), v.o->n, &d) && d == 0);
    case ARR: case MAP: return v.o->n > 0;
    default: return 1;
    }
}
static int cmp_bytes(Obj *a, Obj *b) {
    const u8 *p = a->p, *q = b->p;
    for (int i = 0; i < a->n && i < b->n; i++) if (p[i] != q[i]) return p[i] < q[i] ? -1 : 1;
    return (a->n > b->n) - (a->n < b->n);
}
/* Numbers (or text that looks like them) by value, arrays item by item, and
 * anything else as text. */
static int compare(Val a, Val b, int depth) {
    if (a.tag == NUM && b.tag == NUM) return (a.n > b.n) - (a.n < b.n);
    if (a.tag > RE || b.tag > RE) die("quotations can't be compared");
    if (a.tag == ARR && b.tag == ARR) {
        if (depth > 1000) die("those arrays are nested too deeply to compare");
        for (int i = 0; i < a.o->n && i < b.o->n; i++) {
            int c = compare(VALS(a.o)[i], VALS(b.o)[i], depth + 1);
            if (c) return c;
        }
        return (a.o->n > b.o->n) - (a.o->n < b.o->n);
    }
    double x, y;
    if (numeric(a, &x) && numeric(b, &y)) return (x > y) - (x < y);
    return cmp_bytes(tostr(a), tostr(b));
}

static const char *kind_of(Val v) {
    static const char *k[] = { "an unset variable", "a number", "text", "an array", "a map", "a pattern", "a quotation", "a quotation", "a quotation", "" };
    return k[v.tag];
}
static _Noreturn void wrong(const char *word, const char *want, Val v) {
    err_begin(); outs("`"); outs(word); outs("` needs "); outs(want); outs(", but got "); outs(kind_of(v));
    if (v.tag == STR || v.tag == NUM) {
        Obj *o = tostr(v); outs(" ("); if (v.tag == STR) outs("\"");
        out(CHARS(o), o->n < 40 ? o->n : 40); if (o->n > 40) outs("...");
        if (v.tag == STR) outs("\""); outs(")");
    }
    err_end();
}

/* ------------------------------------------------------------ maps: in insertion order, keyed by text */

static u32 hash(Obj *s) { u32 h = 2166136261u; for (int i = 0; i < s->n; i++) h = (h ^ (u8)CHARS(s)[i]) * 16777619u; return h ^ h >> 15; }
typedef struct { int size; int at[]; } Index;

static Obj *mnew(void) { Obj *m = onew(MAP, 0, 0); m->p = 0; return m; }   /* n live entries; cap entries used */
static Entry *mfind(Obj *m, Obj *k, u32 h) {
    Index *ix = m->q; if (!ix) return 0;
    for (u32 i = h;; i++) {
        int e = ix->at[i & (u32)(ix->size - 1)]; if (!e) return 0;
        Entry *x = (Entry *)m->p + e - 1;
        if (x->live && x->h == h && x->text->n == k->n && meq(CHARS(x->text), CHARS(k), k->n)) return x;
    }
}
static void mgrow(Obj *m) {
    int size = 8; while (size < m->n * 4) size *= 2;
    Index *ix = zalloc(sizeof(Index) + (unsigned long)size * sizeof(int));
    Entry *es = zalloc((unsigned long)size / 2 * sizeof(Entry));
    ix->size = size; for (int i = 0; i < size; i++) ix->at[i] = 0;
    int n = 0;
    for (int i = 0; i < m->cap; i++) {
        Entry *e = (Entry *)m->p + i; if (!e->live) continue;
        es[n++] = *e;
        u32 j = e->h; while (ix->at[j & (u32)(size - 1)]) j++;
        ix->at[j & (u32)(size - 1)] = n;
    }
    if (m->p) zfree(m->p);
    if (m->q) zfree(m->q);
    m->p = es; m->q = ix; m->cap = n;
}
static Val mget(Obj *m, Val k) { Obj *t = tostr(k); Entry *e = mfind(m, t, hash(t)); return e ? e->v : nil; }
static Entry *mslot(Obj *m, Val k) {
    Obj *t = tostr(k); u32 h = hash(t);
    Entry *e = mfind(m, t, h); if (e) return e;
    if (!m->q || m->cap >= ((Index *)m->q)->size / 2) mgrow(m);
    Index *ix = m->q; e = (Entry *)m->p + m->cap++; m->n++;
    *e = (Entry){ k, nil, t, h, 1 };
    while (ix->at[h & (u32)(ix->size - 1)]) h++;
    ix->at[h & (u32)(ix->size - 1)] = m->cap;
    return e;
}

/* ------------------------------------------------------------ the program */

typedef struct Effect Effect;
typedef struct { int name; Effect *q; } Item;          /* q: the effect of a quotation */
#define MAXITEMS 12
struct Effect { int nin, nout, rin, rout, never; Item in[MAXITEMS], out[MAXITEMS]; };

typedef struct Code Code;
typedef struct { int kind; void *p; } AV;              /* what the checker knows about a value */
enum { A_ANY, A_CODE, A_PARAM };

enum { O_PUSH, O_QUOT, O_PRIM, O_WORD, O_GET, O_SET, O_LGET, O_LSET, O_FIELD, O_SETFIELD, O_CALLEFF, O_MARK, O_ARR, O_MAP, O_RET };
typedef struct { int op, a, b, line; } Ins;
#define MAXLOCALS 32
struct Code {
    Ins *in; int n, cap;
    Code *parent;
    int nlocals, local[MAXLOCALS];
    u8 reset[MAXLOCALS];                               /* assigned to with x! */
    AV known[MAXLOCALS];
};
typedef struct { int name, line, prim; Effect *eff; Code *code; } Word;

enum { D_WORD, D_BEGIN, D_END, D_EACH, D_MATCH, D_WHEN, D_ELSE };
typedef struct { int kind, locals, line; Word *word; Effect *eff; Regex *re; Code *guard, *code; } Def;

typedef struct { const char *s; int n; int word, var; } Name;   /* word, var: index + 1 */
static Name names[1 << 14]; static int nnames;
static int name_ix[1 << 15];
static Word words[4096]; static int nwords;
static Def defs[4096]; static int ndefs;
static Val vars[1024]; static int nvars;
static Val *consts; static int nconsts, capconsts;
static Code **codes; static int ncodes, capcodes;

static int intern(const char *s, int n) {
    u32 h = 2166136261u; for (int i = 0; i < n; i++) h = (h ^ (u8)s[i]) * 16777619u;
    for (;; h++) {
        int *p = &name_ix[h & ((1 << 15) - 1)];
        if (!*p) {
            if (nnames + 1 == 1 << 14) die("too many different names");
            names[++nnames] = (Name){ s, n, 0, 0 }; return *p = nnames;
        }
        if (names[*p].n == n && meq(names[*p].s, s, n)) return *p;
    }
}
static int iname(const char *s) { return intern(s, slen(s)); }
static void outname(int id) { out(names[id].s, names[id].n); }

#define PRIMS(X) \
    X(CALL,"call") X(IF,"if") X(DIP,"dip") X(EACH,"each") X(MAPQ,"map") X(FILTER,"filter") X(TIMES,"times") X(WHILE,"while") \
    X(NEXT,"next") X(EXIT,"exit") X(LASTCONTROL,"") \
    X(DUP,"dup") X(DROP,"drop") X(SWAP,"swap") X(OVER,"over") X(NIP,"nip") X(TUCK,"tuck") X(ROT,"rot") X(UNROT,"-rot") X(PICK,"pick") \
    X(DUP2,"2dup") X(DROP2,"2drop") X(COMPOSEQ,"compose") X(CURRYQ,"curry") X(DIE,"die") \
    X(ADD,"+") X(SUB,"-") X(MUL,"*") X(DIV,"/") X(MOD,"mod") X(POW,"^") X(MIN,"min") X(MAX,"max") X(NEG,"neg") X(ABS,"abs") \
    X(FLOOR,"floor") X(INT,"int") X(SQRT,"sqrt") X(TONUM,">num") \
    X(EQ,"=") X(NE,"!=") X(LT,"<") X(GT,">") X(LE,"<=") X(GE,">=") X(AND,"and") X(OR,"or") X(NOT,"not") \
    X(MATCHP,"match?") X(MATCH,"match") X(MATCHES,"matches") X(SUBRE,"sub") X(GSUB,"gsub") X(SPLIT,"split") X(JOIN,"join") X(INTS,"ints") \
    X(UPPER,"upper") X(LOWER,"lower") X(TRIM,"trim") X(TOSTR,">str") X(SPRINTF,"sprintf") \
    X(LENGTH,"length") X(APPEND,"append") X(REVERSE,"reverse") X(SLICE,"slice") X(INDEX,"index") X(PUSH,"push") X(POP,"pop") \
    X(FIRST,"first") X(LAST,"last") X(FIRST2,"first2") X(SORT,"sort") X(IOTA,"iota") X(CLONE,"clone") \
    X(AT,"at") X(SETAT,"set-at") X(ADDAT,"add-at") X(DELETEAT,"delete-at") X(KEYP,"key?") X(KEYS,"keys") X(VALUES,"values") X(PAIRS,"pairs") \
    X(FIELD,"$") X(NRW,"NR") X(NFW,"NF") X(DOT,".") X(PRINT,"print") X(WRITE,"write") X(PRINTF,"printf") X(DOTS,".s")
enum {
#define X(id, name) P_##id,
    PRIMS(X)
#undef X
    NPRIMS
};
static const char *const prim_names[] = {
#define X(id, name) name,
    PRIMS(X)
#undef X
};

/* ------------------------------------------------------------ reading tokens */

enum { T_EOF, T_WORD, T_STR, T_RE };
typedef struct { int kind, line, name; const char *s; int n; int icase; } Tok;
static const char *lp, *lend; static int lline, lsign;

static int tis(Tok *t, const char *s) { return t->kind == T_WORD && t->n == slen(s) && meq(t->s, s, t->n); }

static Tok next_tok(int want_re) {
    for (;;) {
        while (lp < lend && is_space(*lp)) if (*lp++ == '\n') lline++;
        if (lp < lend && *lp == '!' && (lp + 1 == lend || is_space(lp[1]))) { while (lp < lend && *lp != '\n') lp++; continue; }
        if (lp + 1 < lend && lline == 1 && lp[0] == '#' && lp[1] == '!') { while (lp < lend && *lp != '\n') lp++; continue; }
        break;
    }
    Tok t = { T_EOF, lline * lsign, 0, lp, 0, 0 };
    cur_line = t.line;
    if (lp == lend) return t;
    if (*lp == '"') {
        for (t.s = ++lp; lp < lend && *lp != '"'; lp++) { if (*lp == '\n') lline++; if (*lp == '\\' && lp + 1 < lend) lp++; }
        if (lp >= lend) die("this \" is never closed");
        t.kind = T_STR; t.n = (int)(lp++ - t.s);
    } else if (*lp == '/' && (want_re || (lp + 1 < lend && !is_space(lp[1])))) {
        for (t.s = ++lp; lp < lend && *lp != '/' && *lp != '\n'; lp++) if (*lp == '\\' && lp + 1 < lend) lp++;
        if (lp >= lend || *lp != '/') die("this pattern is never closed with a /");
        t.kind = T_RE; t.n = (int)(lp++ - t.s);
        if (lp < lend && *lp == 'i') { t.icase = 1; lp++; }
    } else {
        while (lp < lend && !is_space(*lp)) lp++;
        t.kind = T_WORD; t.n = (int)(lp - t.s); t.name = intern(t.s, t.n);
        return t;
    }
    if (lp < lend && !is_space(*lp)) die("there has to be a space after that");
    return t;
}
static Tok peek_tok(void) { const char *p = lp; int l = lline; Tok t = next_tok(0); lp = p; lline = l; return t; }

static Val str_const(Tok *t) {
    char *b = bump((unsigned long)t->n + 1); int n = 0;
    for (int i = 0; i < t->n; i++) {
        char c = t->s[i];
        if (c == '\\' && i + 1 < t->n) {
            char d = t->s[++i];
            if (d == 'n') c = '\n'; else if (d == 't') c = '\t'; else if (d == 'r') c = '\r';
            else if (d == '"' || d == '\\') c = d;
            else { b[n++] = '\\'; c = d; }
        }
        b[n++] = c;
    }
    return vs(b, n);
}

static Effect *read_effect(void) {      /* after the ( */
    Effect *e = bump(sizeof *e); *e = (Effect){ 0 };
    int right = 0;
    for (;;) {
        Tok t = next_tok(0);
        if (t.kind != T_WORD) die("a stack effect looks like ( a b -- c )");
        if (tis(&t, ")")) { if (!right) die("a stack effect needs a -- between what it takes and what it leaves"); return e; }
        if (tis(&t, "--")) { if (right) die("this stack effect has two --"); right = 1; continue; }
        if (right && tis(&t, "*")) { e->never = 1; continue; }
        if (t.n > 2 && meq(t.s, "..", 2)) { *(right ? &e->rout : &e->rin) = t.name; continue; }
        int *n = right ? &e->nout : &e->nin;
        if (*n == MAXITEMS) die("that's too many values for one stack effect");
        Item *it = (right ? e->out : e->in) + (*n)++;
        it->name = t.name; it->q = 0;
        if (t.n > 1 && t.s[t.n - 1] == ':') {
            it->name = intern(t.s, t.n - 1);
            t = next_tok(0);
            if (!tis(&t, "(")) die("`name:` in a stack effect is followed by a quotation's ( effect )");
            it->q = read_effect();
        }
    }
}
static Effect *effect_if_any(void) { Tok t = peek_tok(); if (!tis(&t, "(")) return 0; next_tok(0); return read_effect(); }

/* ------------------------------------------------------------ first pass: find the definitions */

static const struct { const char *s; int kind, locals; } forms[] = {
    { ":", D_WORD, 0 }, { "::", D_WORD, 1 }, { "BEGIN:", D_BEGIN, 0 }, { "END:", D_END, 0 }, { "EACH:", D_EACH, 0 },
    { "ELSE:", D_ELSE, 0 }, { "MATCH:", D_MATCH, 0 }, { "MATCH::", D_MATCH, 1 }, { "WHEN:", D_WHEN, 0 }, { 0, 0, 0 }
};
static const struct { const char *s; int tag; } decls[] = { { "VAR:", NIL }, { "LIST:", ARR }, { "MAP:", MAP }, { 0, 0 } };

static int decl_of(Tok *t) { for (int i = 0; decls[i].s; i++) if (tis(t, decls[i].s)) return i; return -1; }
static int form_of(Tok *t) { for (int i = 0; forms[i].s; i++) if (tis(t, forms[i].s)) return i; return -1; }

static void add_var(int name, int tag) {
    if (names[name].var) die3("`", names[name].s, names[name].n, "` is already a variable");
    if (nvars == 1024) die("too many variables");
    vars[nvars++] = tag == ARR ? vo(anew(0)) : tag == MAP ? vo(mnew()) : nil;
    names[name].var = nvars;
}
static Tok need_name(void) {
    Tok t = next_tok(0); double d;
    if (t.kind != T_WORD || parse_num(t.s, t.n, &d)) die("a name should come next");
    return t;
}
static Word *add_word(Tok *t, int first) {
    Name *nm = &names[t->name];
    if (nm->word > first) die3("`", t->s, t->n, "` is defined twice");
    if (nm->var) die3("`", t->s, t->n, "` is already a variable");
    if (nwords == 4096) die("too many words");
    Word *w = &words[nwords++]; *w = (Word){ t->name, t->line, -1, 0, 0 };
    nm->word = nwords;
    return w;
}

static void scan(const char *src, int len, int sign) {
    lp = src; lend = src + len; lline = 1; lsign = sign;
    int first = nwords;
    for (;;) {
        Tok t = next_tok(0); int f, d;
        if (t.kind == T_EOF) return;
        if (sign < 0 && tis(&t, "PRIM:")) {
            t = next_tok(0); Word *w = add_word(&t, first);
            for (int i = 0; i < NPRIMS; i++) if (tis(&t, prim_names[i])) w->prim = i;
            if (w->prim < 0) die("unknown PRIM:");
            next_tok(0); w->eff = read_effect();
        } else if ((d = decl_of(&t)) >= 0) {
            t = need_name();
            if (names[t.name].word > first) die3("`", t.s, t.n, "` is already a word");
            add_var(t.name, decls[d].tag);
        } else if ((f = form_of(&t)) >= 0) {
            if (forms[f].kind == D_WORD) {
                t = need_name(); Word *w = add_word(&t, first);
                Tok p = next_tok(0);
                if (!tis(&p, "(")) die3("`", t.s, t.n, "` needs a stack effect after its name, such as ( a b -- c )");
                w->eff = read_effect();
            }
            do { t = next_tok(tis(&t, "MATCH:") || tis(&t, "MATCH::")); if (t.kind == T_EOF) die("the last definition has no ;"); } while (!tis(&t, ";"));
        } else {
            err_begin(); outs("everything in a Jawk program is in a definition or a rule, so `"); out(t.s, t.n);
            outs("` can't be out here (did you want BEGIN: ... ; around it?)"); err_end();
        }
    }
}

/* ------------------------------------------------------------ second pass: compile */

static int emit(Code *c, int op, int a, int b, int line) {
    if (c->n == c->cap) {
        int nc = c->cap ? c->cap * 2 : 8;
        Ins *nb = bump((unsigned long)nc * sizeof(Ins));
        if (c->n) mcopy(nb, c->in, (unsigned long)c->n * sizeof(Ins));
        c->in = nb; c->cap = nc;
    }
    c->in[c->n] = (Ins){ op, a, b, line };
    return c->n++;
}
static int add_const(Val v) {
    if (nconsts == capconsts) {
        int nc = capconsts ? capconsts * 2 : 64; Val *nb = bump((unsigned long)nc * sizeof(Val));
        if (nconsts) mcopy(nb, consts, (unsigned long)nconsts * sizeof(Val));
        consts = nb; capconsts = nc;
    }
    consts[nconsts] = v; return nconsts++;
}
static Code *new_code(Code *parent, int *id) {
    if (ncodes == capcodes) {
        int nc = capcodes ? capcodes * 2 : 256; Code **nb = bump((unsigned long)nc * sizeof(Code *));
        if (ncodes) mcopy(nb, codes, (unsigned long)ncodes * sizeof(Code *));
        codes = nb; capcodes = nc;
    }
    Code *c = bump(sizeof *c); *c = (Code){ .parent = parent };
    *id = ncodes; codes[ncodes++] = c;
    return c;
}
static Code *find_local(Code *c, int name, int *slot) {
    for (; c; c = c->parent)
        for (int i = c->nlocals - 1; i >= 0; i--) if (c->local[i] == name) { *slot = i; return c; }
    return 0;
}
static void bind_local(Code *c, int name, int line) {
    if (c->nlocals == MAXLOCALS) die("too many locals here");
    c->local[c->nlocals] = name;
    emit(c, O_LSET, c->nlocals++, 0, line);
}

/* Whether a scope has locals isn't known until it ends, so each use of a local
 * remembers its scopes, and `hops` fills in how many environments apart they are. */
typedef struct { Code *user, *owner; int at; } Use;
static Use uses[1 << 14]; static int nuses;
static void use_local(Code *c, int op, Code *owner, int slot, int line) {
    if (nuses == 1 << 14) die("too many uses of locals in one definition");
    uses[nuses++] = (Use){ c, owner, emit(c, op, slot, 0, line) };
}
static void hops(void) {
    for (int i = 0; i < nuses; i++) {
        int h = 0; for (Code *c = uses[i].user; c != uses[i].owner; c = c->parent) h += c->nlocals > 0;
        uses[i].user->in[uses[i].at].b = h;
    }
    nuses = 0;
}

static _Noreturn void unknown(Tok *t) {
    int bang = t->n > 1 && t->s[t->n - 1] == '!';
    if (bang) die3("there's no variable `", t->s, t->n - 1, "` to set (declare it with VAR:)");
    die3("unknown word `", t->s, t->n, "`");
}

static void compile(Code *c, const char *close, int open_line) {
    for (;;) {
        Tok t = next_tok(0); int slot, id; double d; Code *owner;
        if (t.kind == T_EOF || (tis(&t, ";") && close[0] != ';')) { cur_line = open_line; die3("this is never closed with a ", close, slen(close), ""); }
        if (tis(&t, close)) return;
        if (t.kind == T_STR) { emit(c, O_PUSH, add_const(str_const(&t)), 0, t.line); continue; }
        if (t.kind == T_RE) { Obj *o = onew(RE, 0, 0); o->p = re_compile(t.s, t.n, t.icase); emit(c, O_PUSH, add_const(vo(o)), 0, t.line); continue; }
        if (tis(&t, "[") || tis(&t, "[|")) {
            Code *q = new_code(c, &id);
            if (t.n == 2) {
                int ids[MAXLOCALS], n = 0; Tok a;
                while (a = next_tok(0), !tis(&a, "|")) { if (a.kind != T_WORD || n == MAXLOCALS) die("[| is followed by names and a |"); ids[n++] = a.name; }
                while (n) bind_local(q, ids[--n], t.line);
            }
            compile(q, "]", t.line); emit(q, O_RET, 0, 0, t.line);
            emit(c, O_QUOT, id, 0, t.line);
            continue;
        }
        if (tis(&t, "{") || tis(&t, "H{")) {
            emit(c, O_MARK, 0, 0, t.line); compile(c, "}", t.line); emit(c, t.n == 1 ? O_ARR : O_MAP, 0, 0, t.line);
            continue;
        }
        if (tis(&t, ":>")) { Tok a = need_name(); bind_local(c, a.name, t.line); continue; }
        if (tis(&t, "call(")) {
            Effect *e = read_effect();
            emit(c, O_CALLEFF, e->nin, e->nout, t.line); continue;
        }
        if ((owner = find_local(c, t.name, &slot))) { use_local(c, O_LGET, owner, slot, t.line); continue; }
        if (names[t.name].var) { emit(c, O_GET, names[t.name].var - 1, 0, t.line); continue; }
        if (names[t.name].word) {
            Word *w = &words[names[t.name].word - 1];
            if (w->prim >= 0) emit(c, O_PRIM, w->prim, names[t.name].word - 1, t.line); else emit(c, O_WORD, names[t.name].word - 1, 0, t.line);
            continue;
        }
        if (t.n > 1 && t.s[t.n - 1] == '!') {
            int nm = intern(t.s, t.n - 1);
            if ((owner = find_local(c, nm, &slot))) { owner->reset[slot] = 1; use_local(c, O_LSET, owner, slot, t.line); continue; }
            if (names[nm].var) { emit(c, O_SET, names[nm].var - 1, 0, t.line); continue; }
        }
        if (t.s[0] == '$' && t.n > 1 && is_digit(t.s[1])) {
            int i = 1, v = 0; for (; i < t.n && is_digit(t.s[i]) && v < 100000; i++) v = v * 10 + (t.s[i] - '0');
            if (i == t.n) { emit(c, O_FIELD, v, 0, t.line); continue; }
            if (i == t.n - 1 && t.s[i] == '!') { emit(c, O_SETFIELD, v, 0, t.line); continue; }
        }
        if (parse_num(t.s, t.n, &d)) {
            if (d == vfloor(d) && !is_int(d)) die3("", t.s, t.n, " is too big to be exact (whole numbers go up to 9007199254740991)");
            emit(c, O_PUSH, add_const(vn(d)), 0, t.line); continue;
        }
        if (tis(&t, "]") || tis(&t, "}")) die3("there's nothing for this ", t.s, 1, " to close");
        if (form_of(&t) >= 0 || decl_of(&t) >= 0) { cur_line = open_line; die("this definition has no ;"); }
        unknown(&t);
    }
}

static void compile_all(const char *src, int len, int sign) {
    lp = src; lend = src + len; lline = 1; lsign = sign;
    for (;;) {
        Tok t = next_tok(0); int f, id;
        if (t.kind == T_EOF) return;
        if (sign < 0 && tis(&t, "PRIM:")) { next_tok(0); next_tok(0); read_effect(); continue; }
        if (decl_of(&t) >= 0) { next_tok(0); continue; }
        f = form_of(&t);
        if (ndefs == 4096) die("too many definitions");
        Def *def = &defs[ndefs++]; *def = (Def){ .kind = forms[f].kind, .line = t.line };
        if (def->kind == D_WORD) { Tok n = next_tok(0); def->word = &words[names[n.name].word - 1]; }
        if (def->kind == D_MATCH) {
            Tok n = next_tok(1); if (n.kind != T_RE) die("MATCH: is followed by a /pattern/");
            def->re = re_compile(n.s, n.n, n.icase);
        }
        if (def->kind == D_WHEN) {
            Tok n = next_tok(0); if (!tis(&n, "[")) die("WHEN: is followed by a [ test ]");
            def->guard = new_code(0, &id); compile(def->guard, "]", n.line); emit(def->guard, O_RET, 0, 0, n.line); hops();
        }
        Effect *e = effect_if_any();
        def->eff = e;
        Tok p = peek_tok();
        if (!e && tis(&p, ";") && (def->kind == D_EACH || def->kind == D_MATCH || def->kind == D_WHEN)) { next_tok(0); continue; }  /* awk's default: print the line */
        int ncap = def->re ? def->re->ncap : 0;
        if (!e) {
            if (ncap >= MAXITEMS) die("that's too many values for one stack effect");
            e = def->eff = bump(sizeof *e); *e = (Effect){ .nin = ncap };
        }
        if (def->kind != D_WORD) {
            cur_line = def->line;
            if (e->nin != ncap) {
                err_begin(); outs("this rule takes "); outi(e->nin); outs(" value"); if (e->nin != 1) outs("s");
                outs(", but "); if (def->re) { outs("its pattern captures "); outi(ncap); } else outs("there's nothing to give it"); err_end();
            }
            if (e->nout) die("a rule can't leave anything on the stack");
        }
        Code *c = def->code = new_code(0, &id);
        if (forms[f].locals) for (int i = e->nin - 1; i >= 0; i--) bind_local(c, e->in[i].name, def->line);
        compile(c, ";", def->line); emit(c, O_RET, 0, 0, cur_line); hops();
        if (def->word) def->word->code = c;
    }
}

/* ------------------------------------------------------------ third pass: check stack effects
 * Runs each definition on an imaginary stack. Quotations are run where they're
 * used, on what would be there. */

typedef struct Cell Cell;
struct Cell { AV v; Cell *below; int depth; };
static Cell dead_cell;
#define DEAD (&dead_cell)           /* after exit, die, ... */
static int nest;

static int depth(Cell *s) { return s ? s->depth : 0; }
static Cell *cpush(Cell *s, AV v) { Cell *c = bump(sizeof *c); *c = (Cell){ v, s, depth(s) + 1 }; return c; }
static const AV any;

static void values(int n) { outi(n); outs(n == 1 ? " value" : " values"); }
static void need_depth(Cell *s, int n, const char *word, int wn) {
    if (depth(s) >= n) return;
    err_begin(); outs("`"); out(word, wn); outs("` needs "); values(n); outs(", but there "); outs(depth(s) == 1 ? "is" : "are"); outs(" only "); outi(depth(s)); outs(" here"); err_end();
}

static Cell *check_code(Code *c, Cell *s);
static Cell *check_effect(Effect *e, Cell *s, int name);

static Cell *check_quot(AV q, Cell *s, int word, int param) {
    if (q.kind == A_CODE) return check_code(q.p, s);
    if (q.kind == A_PARAM) return check_effect(q.p, s, param);
    err_begin(); outs("`"); outname(word);
    outs("` needs a quotation that's known before the program runs. Use call( a -- b ), with the quotation's effect, for one that isn't"); err_end();
}

/* Two paths that meet: forget whatever differs. */
static Cell *join_paths(Cell *a, Cell *b) {
    if (a == b) return a;
    Cell *below = join_paths(a->below, b->below);
    return cpush(below, a->v.kind == b->v.kind && a->v.p == b->v.p ? a->v : any);
}

static Cell *check_effect(Effect *e, Cell *s, int word) {
    if (s == DEAD) return s;
    need_depth(s, e->nin, names[word].s, names[word].n);
    AV v[MAXITEMS]; struct { int name; Cell *s; } row[MAXITEMS + 1]; int nrows = 1;
    for (int i = e->nin - 1; i >= 0; i--) { v[i] = s->v; s = s->below; }
    row[0].name = e->rin; row[0].s = s;
    Cell *cur = s;
    for (int i = 0; i < e->nin; i++) {
        Effect *q = e->in[i].q; if (!q) continue;
        Cell *t = cur; int line = cur_line;
        for (int k = 0; k < nrows; k++) if (row[k].name == q->rin) t = row[k].s;
        if (t == DEAD) continue;
        for (int k = 0; k < q->nin; k++) {
            AV x = any;
            for (int m = 0; m < e->nin; m++) if (e->in[m].name == q->in[k].name) x = v[m];
            t = cpush(t, x);
        }
        t = check_quot(v[i], t, word, e->in[i].name);
        cur_line = line;
        if (t == DEAD) { cur = t; continue; }
        int k = 0; while (k < nrows && row[k].name != q->rout) k++;
        int want = k < nrows ? depth(row[k].s) + q->nout : q->nout;
        if (k < nrows ? depth(t) != want : depth(t) < want) {
            err_begin(); outs("the `"); outname(e->in[i].name); outs("` quotation of `"); outname(word); outs("` should leave ");
            int d = depth(t) - want; outi(d < 0 ? -d : d); outs(d < 0 ? " more" : " fewer"); outs(d == 1 || d == -1 ? " value" : " values"); err_end();
        }
        for (int m = 0; m < q->nout; m++) t = t->below;
        if (k < nrows) row[k].s = join_paths(row[k].s, t);
        else { row[nrows].name = q->rout; row[nrows++].s = t; }
        cur = row[k].s;
    }
    if (e->never) return DEAD;
    for (int k = 0; k < nrows; k++) if (row[k].name == e->rout) cur = row[k].s;
    if (cur == DEAD) return cur;
    for (int i = 0; i < e->nout; i++) {
        AV x = any;
        for (int m = 0; m < e->nin; m++) if (e->in[m].name == e->out[i].name) x = v[m];
        cur = cpush(cur, x);
    }
    return cur;
}

static Cell *check_code(Code *c, Cell *s) {
    Cell *marks[64]; int nm = 0;
    if (++nest > 200) die("these quotations are nested too deeply to check");
    for (Ins *in = c->in; in->op != O_RET && s != DEAD; in++) {
        cur_line = in->line;
        Code *o = c;
        if (in->op == O_LGET || in->op == O_LSET) {
            if (!o->nlocals) while (!o->nlocals) o = o->parent;
            for (int h = in->b; h > 0; h--) do o = o->parent; while (!o->nlocals);
        }
        switch (in->op) {
        case O_PUSH: case O_GET: case O_FIELD: s = cpush(s, any); break;
        case O_QUOT: s = cpush(s, (AV){ A_CODE, codes[in->a] }); break;
        case O_PRIM: s = check_effect(words[in->b].eff, s, words[in->b].name); break;
        case O_WORD: s = check_effect(words[in->a].eff, s, words[in->a].name); break;
        case O_LGET: s = cpush(s, o->known[in->a]); break;
        case O_SET: case O_SETFIELD: need_depth(s, 1, "setting a variable", 18); s = s->below; break;
        case O_LSET:
            need_depth(s, 1, ":>", 2);
            o->known[in->a] = o->reset[in->a] ? any : s->v; s = s->below; break;
        case O_CALLEFF:
            need_depth(s, in->a + 1, "call(", 5);
            for (int i = 0; i <= in->a; i++) s = s->below;
            for (int i = 0; i < in->b; i++) s = cpush(s, any);
            break;
        case O_MARK: if (nm == 64) die("these { } are nested too deeply"); marks[nm++] = s; break;
        case O_ARR: case O_MAP: {
            Cell *m = marks[--nm];
            if (depth(s) < depth(m)) die("what's between { and } uses up values from before the {");
            s = cpush(m, any); break;
        }
        }
    }
    nest--;
    return s;
}

static void check_def(Def *d) {
    cur_line = d->line;
    if (d->guard) { Cell *s = check_code(d->guard, 0); cur_line = d->line; if (s != DEAD && depth(s) != 1) die("the test after WHEN: should leave one value"); }
    if (!d->code) return;
    Cell *s = 0; Effect *e = d->eff;
    for (int i = 0; i < e->nin; i++) s = cpush(s, e->in[i].q ? (AV){ A_PARAM, e->in[i].q } : any);
    s = check_code(d->code, s);
    if (s == DEAD) return;
    cur_line = d->line;
    if (e->never) die("this says ( -- * ), that it never comes back, but it can");
    if (depth(s) == e->nout) return;
    err_begin(); if (d->word) { outs("`"); outname(d->word->name); outs("`"); } else outs("this rule");
    outs(" should leave "); values(e->nout); outs(", but it leaves "); outi(depth(s)); err_end();
}

/* ------------------------------------------------------------ running */

enum { F_CODE, F_DIP, F_CALL, F_EACH, F_MAP, F_FILTER, F_TIMES, F_PRED, F_BODY, F_CHECK };
typedef struct { int kind, i, sp; const Ins *ip; Obj *env; Val q, s, out; } Frame;

#define MAXSTACK (1 << 20)
#define MAXFRAMES (1 << 20)
static Val stack[MAXSTACK]; static int sp;
static Frame frames[MAXFRAMES]; static int fp;
static int marks[4096], nmarks;

static Val line_text; static Obj *fields;       /* $0, and $1... ($0 is split when a field is wanted) */
static int FS, RS, OFS;
static Val NF_split(void);

/* The line to blame: this one, or the one that called into the prelude. */
static int last_line;
static int user_line(void) {
    if (cur_line > 0) return cur_line;
    for (int i = fp; i > 0; i--) if (frames[i].kind == F_CODE && frames[i].ip[-1].line > 0) return frames[i].ip[-1].line;
    return last_line ? last_line : cur_line;
}

static Obj *grays;
static void gray(Obj *o) { if (o && !o->mark) { o->mark = 1; o->gray = grays; grays = o; } }
static void grayv(Val v) { if (v.tag >= STR) gray(v.o); }
__attribute__((noinline)) static void gc(void) {
    for (int i = 0; i < sp; i++) grayv(stack[i]);
    for (int i = 1; i <= fp; i++) { Frame *f = &frames[i]; gray(f->env); grayv(f->q); grayv(f->s); grayv(f->out); }
    for (int i = 0; i < nvars; i++) grayv(vars[i]);
    for (int i = 0; i < nconsts; i++) grayv(consts[i]);
    grayv(line_text); gray(fields);
    while (grays) {
        Obj *o = grays; grays = o->gray;
        if (o->type == ARR || o->type == ENV || o->type == COMPOSE || o->type == CURRY) for (int i = 0; i < o->n; i++) grayv(VALS(o)[i]);
        if (o->type == ENV || o->type == QUOT) gray(o->q);
        if (o->type == MAP) for (int i = 0; i < o->cap; i++) { Entry *e = (Entry *)o->p + i; if (e->live) { grayv(e->k); grayv(e->v); gray(e->text); } }
    }
    for (Obj **p = &objects; *p;) {
        Obj *o = *p;
        if (o->mark) { o->mark = 0; p = &o->next; continue; }
        *p = o->next;
        if ((o->type == ARR || o->type == MAP) && o->p) zfree(o->p);
        if (o->type == MAP && o->q) zfree(o->q);
        zfree(o);
    }
#ifndef GC_STRESS      /* with it, collect every time it's allowed */
    next_gc = live_bytes + (live_bytes > GC_MIN ? live_bytes : GC_MIN);
#endif
}

static void push(Val v) { if (sp == MAXSTACK) die("the stack is full"); stack[sp++] = v; }
static Val pop(void) { if (!sp) die("the stack is empty: a quotation run by call( took more than its effect says"); return stack[--sp]; }

static double num(Val v, const char *word) {
    double d;
    if (!numeric(v, &d)) wrong(word, "a number", v);
    if (v.tag == STR && d == vfloor(d) && !is_int(d) && d < 1e300 && d > -1e300) die3("", CHARS(v.o), v.o->n, " is too big to be exact (whole numbers go up to 9007199254740991)");
    return d;
}
static int whole(Val v, const char *word) {
    double d = num(v, word);
    if (d != vfloor(d) || d > 2e9 || d < -2e9) wrong(word, "a whole number", v);
    return (int)d;
}
static Obj *text(Val v, const char *word) {
    if (v.tag > STR) wrong(word, "text", v);
    return tostr(v);
}
static Obj *array(Val v, const char *word) { if (v.tag != ARR) wrong(word, "an array", v); return v.o; }
static Obj *map(Val v, const char *word) { if (v.tag != MAP) wrong(word, "a map", v); return v.o; }
static Obj *chars(Obj *s) { Obj *a = anew(s->n); for (int i = 0; i < s->n; i++) apush(a, vs(CHARS(s) + i, 1)); return a; }
static Obj *map_list(Obj *m, int what) {
    Obj *a = anew(m->n);
    for (int i = 0; i < m->cap; i++) {
        Entry e = ((Entry *)m->p)[i]; if (!e.live) continue;
        if (what == P_PAIRS) { Obj *p = anew(3); apush(p, e.k); apush(p, e.v); apush(a, vo(p)); }
        else apush(a, what == P_KEYS ? e.k : e.v);
    }
    return a;
}
/* What each, map and filter go through. */
static Obj *items(Val v, const char *word) {
    if (v.tag == ARR) return v.o;
    if (v.tag == MAP) return map_list(v.o, P_PAIRS);
    if (v.tag == STR) return chars(v.o);
    if (v.tag == NIL) return anew(0);
    wrong(word, "an array, a map or text", v);
}

/* ---- fields */

static Obj *split(Obj *s, Val sep) {
    Obj *a = anew(0); const char *p = CHARS(s); int n = s->n, from = 0;
    if (sep.tag == RE) {
        int cap[2 * MAXCAP], at = 0;
        if (!n) return a;
        while (at <= n && re_exec(sep.o->p, p, n, at, cap)) {
            if (cap[1] == cap[0]) { at = cap[1] + 1; continue; }
            apush(a, vs(p + from, cap[0] - from)); from = at = cap[1];
        }
        apush(a, vs(p + from, n - from)); return a;
    }
    Obj *d = text(sep, "split"); const char *q = CHARS(d);
    if (!d->n) return chars(s);
    if (d->n == 1 && *q == ' ') {
        for (int i = 0; i < n;) {
            while (i < n && is_space(p[i])) i++;
            int st = i; while (i < n && !is_space(p[i])) i++;
            if (i > st) apush(a, vs(p + st, i - st));
        }
        return a;
    }
    if (!n) return a;
    for (int i = 0; i + d->n <= n;) {
        if (meq(p + i, q, d->n)) { apush(a, vs(p + from, i - from)); from = i += d->n; } else i++;
    }
    apush(a, vs(p + from, n - from));
    return a;
}
static Obj *get_fields(void) { if (!fields) fields = split(tostr(line_text), vars[FS]); return fields; }
static Val NF_split(void) { return vn(get_fields()->n); }
static Val field(int i) {
    if (i < 0) die("fields are numbered from 0");
    if (!i) return line_text;
    Obj *f = get_fields(); return i <= f->n ? VALS(f)[i - 1] : nil;
}
static Obj *joined(Obj *a, Obj *sep) {
    Buf b = { 0 };
    for (int i = 0; i < a->n; i++) { if (i) bput(&b, CHARS(sep), sep->n); Obj *s = tostr(VALS(a)[i]); bput(&b, CHARS(s), s->n); }
    Obj *o = snew(b.b, b.n); if (b.b) zfree(b.b);
    return o;
}
static void set_field(int i, Val v) {
    if (!i) { line_text = vo(tostr(v)); fields = 0; return; }
    if (i > 100000) die("there can't be that many fields");
    Obj *f = get_fields();
    while (f->n < i) apush(f, nil);
    VALS(f)[i - 1] = v;
    line_text = vo(joined(f, tostr(vars[OFS])));
}

/* ---- primitives */

static Regex *regex(Val v, const char *word) { if (v.tag != RE) wrong(word, "a /pattern/", v); return v.o->p; }
static Val capture(Regex *r, const char *s, const int *cap, int k) {
    int a = cap[2 * k + 2], b = cap[2 * k + 3]; double d;
    if (a < 0 || b < 0) return nil;
    if (r->isnum[k] && parse_num(s + a, b - a, &d)) return is_int(d) || d != vfloor(d) ? vn(d) : vs(s + a, b - a);
    return vs(s + a, b - a);
}
static Val substitute(Obj *s, Regex *r, Obj *to, int all) {
    Buf b = { 0 }; const char *p = CHARS(s); int from = 0, at = 0, cap[2 * MAXCAP];
    while (at <= s->n && re_exec(r, p, s->n, at, cap)) {
        bput(&b, p + from, cap[0] - from);
        for (int i = 0; i < to->n; i++) {
            char c = CHARS(to)[i];
            if (c == '\\' && i + 1 < to->n && is_digit(CHARS(to)[i + 1])) {
                int k = CHARS(to)[++i] - '0';
                if (k > r->ncap) die("the replacement uses a group that the pattern doesn't have");
                if (cap[2 * k] >= 0) bput(&b, p + cap[2 * k], cap[2 * k + 1] - cap[2 * k]);
            } else bc(&b, c);
        }
        from = cap[1];
        if (cap[1] == cap[0]) { if (from < s->n) bc(&b, p[from]); from++; }
        at = from;
        if (!all) break;
    }
    if (from < s->n) bput(&b, p + from, s->n - from);
    Val v = vs(b.b, b.n); if (b.b) zfree(b.b);
    return v;
}
static Val format(Obj *args, Obj *f) {
    Buf b = { 0 }; int k = 0;
    for (int i = 0; i < f->n; i++) {
        char c = CHARS(f)[i];
        if (c != '%') { bc(&b, c); continue; }
        int left = 0, zero = 0, plus = 0, width = 0, prec = -1;
        for (i++; i < f->n; i++) { c = CHARS(f)[i]; if (c == '-') left = 1; else if (c == '0') zero = 1; else if (c == '+') plus = 1; else break; }
        for (; i < f->n && is_digit(CHARS(f)[i]); i++) if (width < 10000) width = width * 10 + (CHARS(f)[i] - '0');
        if (i < f->n && CHARS(f)[i] == '.') for (i++, prec = 0; i < f->n && is_digit(CHARS(f)[i]); i++) if (prec < 10000) prec = prec * 10 + (CHARS(f)[i] - '0');
        if (i >= f->n) die("this format ends in the middle of a %");
        c = CHARS(f)[i];
        if (c == '%') { bc(&b, '%'); continue; }
        if (c != 's' && c != 'd' && c != 'f' && c != 'x' && c != 'c') die("a format can use %s, %d, %f, %x, %c and %%");
        if (k >= args->n) die("this format needs more values than the array has");
        Val v = VALS(args)[k++]; char t[64]; const char *s = t; int n = 0, neg = 0;
        if (c == 's' || c == 'c') { Obj *o = tostr(v); s = CHARS(o); n = o->n; if (c == 'c' && n > 1) n = 1; if (prec >= 0 && n > prec) n = prec; zero = 0; }
        else {
            double d = num(v, "printf"); neg = d < 0; if (neg) d = -d;
            if (c == 'f') n = put_fixed(t, d, prec < 0 ? 6 : prec);
            else {
                d = vfloor(d); if (!is_int(d)) die("that number is too big to print with %d or %x");
                if (c == 'd') n = put_int(t, (i64)d);
                else { u64 u = (u64)d; char r[20]; int m = 0; do r[m++] = "0123456789abcdef"[u & 15]; while (u >>= 4); while (m) t[n++] = r[--m]; }
            }
        }
        int sign = (c == 'd' || c == 'f' || c == 'x') && (neg || plus), pad = width - n - sign;
        if (!left && !zero) while (pad-- > 0) bc(&b, ' ');
        if (sign) bc(&b, neg ? '-' : '+');
        if (!left && zero) while (pad-- > 0) bc(&b, '0');
        bput(&b, s, n);
        if (left) while (pad-- > 0) bc(&b, ' ');
    }
    if (k < args->n) die("this format uses fewer values than the array has");
    Val v = vs(b.b, b.n); if (b.b) zfree(b.b);
    return v;
}
static Val sorted(Obj *a) {
    int n = a->n; Obj *r = anew(n); r->n = n;
    if (!n) return vo(r);
    Val *src = VALS(r), *tmp = zalloc((unsigned long)n * sizeof(Val)), *from = src, *to = tmp;
    mcopy(src, a->p, (unsigned long)n * sizeof(Val));
    for (int w = 1; w < n; w = w > n / 2 ? n : w * 2) {
        for (int lo = 0; lo < n; lo += 2 * w) {
            int mid = n - lo < w ? n : lo + w, hi = n - lo < 2 * w ? n : lo + 2 * w, i = lo, j = mid, k = lo;
            if (mid >= hi || compare(from[mid - 1], from[mid], 0) <= 0) { mcopy(to + lo, from + lo, (unsigned long)(hi - lo) * sizeof(Val)); continue; }
            while (i < mid && j < hi) to[k++] = compare(from[i], from[j], 0) <= 0 ? from[i++] : from[j++];
            while (i < mid) to[k++] = from[i++];
            while (j < hi) to[k++] = from[j++];
        }
        Val *t = from; from = to; to = t;
    }
    if (from != src) mcopy(src, from, (unsigned long)n * sizeof(Val));
    zfree(tmp);
    return vo(r);
}
/* Whole numbers stay exact, or the program stops. */
static Val exact(double a, double b, double r) {
    if (!is_int(r) && is_int(a) && is_int(b)) die("that result is too big to be exact (whole numbers go up to 9007199254740991)");
    return vn(r);
}
static double vmod(double a, double b) {
    if (b == 0) die("mod by zero");
    double r = __builtin_fabs(a), m = __builtin_fabs(b);
    if (is_int(a) && is_int(b)) r = (double)((i64)r % (i64)m); else r -= m * vfloor(r / m);
    if (r != 0 && (a < 0) != (b < 0)) r = m - r;
    return b < 0 ? -r : r;
}
static int find(Val x, Val seq) {
    if (seq.tag == ARR) { for (int i = 0; i < seq.o->n; i++) if (!compare(x, VALS(seq.o)[i], 0)) return i; return -1; }
    Obj *s = text(seq, "index"), *t = text(x, "index");
    for (int i = 0; i + t->n <= s->n; i++) if (meq(CHARS(s) + i, CHARS(t), t->n)) return i;
    return -1;
}
static Val *elem(Obj *a, Val k, const char *word) {
    int i = whole(k, word);
    if (i < 0 || i >= a->n) { err_begin(); outs("position "); outi(i); outs(" is outside the array, which has "); values(a->n); err_end(); }
    return &VALS(a)[i];
}
static Val lookup(Val k, Val m, const char *word) {
    if (m.tag == ARR) return *elem(m.o, k, word);
    return mget(map(m, word), k);
}
static void store(Val v, Val k, Val m, const char *word) {
    if (m.tag == ARR) *elem(m.o, k, word) = v; else mslot(map(m, word), k)->v = v;
}

static void need(int n) { if (sp < n) pop(), die("the stack is empty: a quotation run by call( took more than its effect says"); }

static void prim(int p) {
    Val a, b, c; double x, y; Obj *o, *s; Regex *r; int cap[2 * MAXCAP];
    const char *w = prim_names[p];
#define ARITH(e) b = pop(); a = pop(); x = num(a, w); y = num(b, w); push(e); break
#define TEST(e) b = pop(); a = pop(); push(vn(e)); break
#define MATHS(e) a = pop(); x = num(a, w); push(vn(e)); break
    switch (p) {
    case P_DUP: a = pop(); push(a); push(a); break;
    case P_DROP: pop(); break;
    case P_SWAP: b = pop(); a = pop(); push(b); push(a); break;
    case P_OVER: need(2); push(stack[sp - 2]); break;
    case P_NIP: b = pop(); pop(); push(b); break;
    case P_TUCK: b = pop(); a = pop(); push(b); push(a); push(b); break;
    case P_ROT: c = pop(); b = pop(); a = pop(); push(b); push(c); push(a); break;
    case P_UNROT: c = pop(); b = pop(); a = pop(); push(c); push(a); push(b); break;
    case P_PICK: need(3); push(stack[sp - 3]); break;
    case P_DUP2: need(2); push(stack[sp - 2]); push(stack[sp - 2]); break;
    case P_DROP2: pop(); pop(); break;
    case P_COMPOSEQ: case P_CURRYQ:
        b = pop(); a = pop();
        if (b.tag < QUOT) wrong(w, "a quotation", b);
        if (p == P_COMPOSEQ && a.tag < QUOT) wrong(w, "a quotation", a);
        o = onew(p == P_COMPOSEQ ? COMPOSE : CURRY, 2, 2 * sizeof(Val)); VALS(o)[0] = a; VALS(o)[1] = b; push(vo(o)); break;
    case P_DIE: o = tostr(pop()); out(CHARS(o), o->n); outs("\n"); flush(); plat_fail();

    case P_ADD: ARITH(exact(x, y, x + y));
    case P_SUB: ARITH(exact(x, y, x - y));
    case P_MUL: ARITH(exact(x, y, x * y));
    case P_DIV: b = pop(); a = pop(); x = num(a, w); y = num(b, w); if (y == 0) die("division by zero"); push(vn(x / y)); break;
    case P_MOD: ARITH(vn(vmod(x, y)));
    case P_POW: ARITH(y >= 0 ? exact(x, y, vpow(x, y)) : vn(vpow(x, y)));
    case P_MIN: b = pop(); a = pop(); push(compare(b, a, 0) < 0 ? b : a); break;
    case P_MAX: b = pop(); a = pop(); push(compare(b, a, 0) > 0 ? b : a); break;
    case P_NEG: MATHS(0 - x);
    case P_ABS: MATHS(x < 0 ? -x : x);
    case P_FLOOR: MATHS(vfloor(x));
    case P_INT: MATHS(x < 0 ? -vfloor(-x) : vfloor(x));
    case P_SQRT: MATHS(x < 0 ? (die("the square root of a negative number"), 0) : __builtin_sqrt(x));
    case P_TONUM: MATHS(x);

    case P_EQ: TEST(compare(a, b, 0) == 0);
    case P_NE: TEST(compare(a, b, 0) != 0);
    case P_LT: TEST(compare(a, b, 0) < 0);
    case P_GT: TEST(compare(a, b, 0) > 0);
    case P_LE: TEST(compare(a, b, 0) <= 0);
    case P_GE: TEST(compare(a, b, 0) >= 0);
    case P_AND: TEST(truthy(a) && truthy(b));
    case P_OR: TEST(truthy(a) || truthy(b));
    case P_NOT: push(vn(!truthy(pop()))); break;

    case P_MATCHP: r = regex(pop(), w); s = text(pop(), w); push(vn(re_exec(r, CHARS(s), s->n, 0, cap))); break;
    case P_MATCH: case P_MATCHES:
        r = regex(pop(), w); s = text(pop(), w); o = anew(0);
        for (int at = 0; at <= s->n && re_exec(r, CHARS(s), s->n, at, cap); at = cap[1] + (cap[1] == cap[0])) {
            Obj *m = p == P_MATCH ? o : anew(r->ncap);
            if (p == P_MATCH || !r->ncap) apush(m, vs(CHARS(s) + cap[0], cap[1] - cap[0]));
            for (int k = 0; k < r->ncap; k++) apush(m, capture(r, CHARS(s), cap, k));
            if (p == P_MATCH) break;
            apush(o, m->n == 1 ? VALS(m)[0] : vo(m));
        }
        push(vo(o)); break;
    case P_SUBRE: case P_GSUB: o = text(pop(), w); r = regex(pop(), w); s = text(pop(), w); push(substitute(s, r, o, p == P_GSUB)); break;
    case P_SPLIT: b = pop(); s = text(pop(), w); push(vo(split(s, b))); break;
    case P_JOIN: s = text(pop(), w); o = array(pop(), w); push(vo(joined(o, s))); break;
    case P_INTS:
        s = text(pop(), w); o = anew(0);
        for (int i = 0; i < s->n;) {
            const char *q = CHARS(s);
            int st = i; if (q[i] == '-' && (i == 0 || !is_digit(q[i - 1]))) i++;
            if (i < s->n && is_digit(q[i])) { while (i < s->n && is_digit(q[i])) i++; a = vs(q + st, i - st); apush(o, vn(num(a, w))); }
            else i = st + 1;
        }
        push(vo(o)); break;
    case P_UPPER: case P_LOWER:
        s = text(pop(), w); o = snew(CHARS(s), s->n);
        for (int i = 0; i < o->n; i++) ((char *)o->p)[i] = (char)(p == P_UPPER ? upper(CHARS(s)[i]) : lower(CHARS(s)[i]));
        push(vo(o)); break;
    case P_TRIM: {
        s = text(pop(), w); int i = 0, n = s->n;
        while (i < n && is_space(CHARS(s)[i])) i++;
        while (n > i && is_space(CHARS(s)[n - 1])) n--;
        push(vs(CHARS(s) + i, n - i)); break;
    }
    case P_TOSTR: push(vo(tostr(pop()))); break;
    case P_SPRINTF: case P_PRINTF:
        s = text(pop(), w); a = format(array(pop(), w), s);
        if (p == P_SPRINTF) push(a); else out(CHARS(a.o), a.o->n);
        break;

    case P_LENGTH: a = pop(); push(vn(a.tag == ARR || a.tag == MAP ? a.o->n : text(a, w)->n)); break;
    case P_APPEND:
        b = pop(); a = pop();
        if (a.tag == ARR || b.tag == ARR) {
            Obj *l = array(a, w), *m = array(b, w); o = anew(l->n + m->n); o->n = l->n + m->n;
            if (l->n) mcopy(o->p, l->p, (unsigned long)l->n * sizeof(Val));
            if (m->n) mcopy(VALS(o) + l->n, m->p, (unsigned long)m->n * sizeof(Val));
        } else {
            Obj *l = text(a, w), *m = text(b, w); o = snew(0, l->n + m->n);
            mcopy(o->p, l->p, (unsigned long)l->n); mcopy((char *)o->p + l->n, m->p, (unsigned long)m->n);
        }
        push(vo(o)); break;
    case P_REVERSE:
        a = pop();
        if (a.tag == ARR) { o = anew(a.o->n); for (int i = a.o->n; i--;) apush(o, VALS(a.o)[i]); }
        else { s = text(a, w); o = snew(0, s->n); for (int i = 0; i < s->n; i++) ((char *)o->p)[i] = CHARS(s)[s->n - 1 - i]; }
        push(vo(o)); break;
    case P_SLICE: {
        int to = whole(pop(), w), from = whole(pop(), w); a = pop(); s = a.tag == ARR ? a.o : text(a, w);
        if (from < 0) from = 0;
        if (to > s->n) to = s->n;
        if (to < from) to = from;
        if (a.tag == ARR) { o = anew(to - from); for (int i = from; i < to; i++) apush(o, VALS(s)[i]); push(vo(o)); }
        else push(from < s->n ? vs(CHARS(s) + from, to - from) : vs("", 0));
        break;
    }
    case P_INDEX: b = pop(); a = pop(); push(vn(find(a, b))); break;
    case P_PUSH: o = array(pop(), w); apush(o, pop()); break;
    case P_POP: case P_FIRST: case P_LAST:
        o = array(pop(), w); if (!o->n) die3("`", w, slen(w), "` needs an array with something in it");
        push(VALS(o)[p == P_FIRST ? 0 : o->n - 1]); if (p == P_POP) o->n--;
        break;
    case P_FIRST2: o = array(pop(), w); if (o->n < 2) die("`first2` needs an array of at least two values"); push(VALS(o)[0]); push(VALS(o)[1]); break;
    case P_SORT: push(sorted(items(pop(), w))); break;
    case P_IOTA: { int n = whole(pop(), w); o = anew(n > 0 ? n : 0); for (int i = 0; i < n; i++) apush(o, vn(i)); push(vo(o)); break; }
    case P_CLONE:
        a = pop();
        if (a.tag == ARR) { o = anew(a.o->n); for (int i = 0; i < a.o->n; i++) apush(o, VALS(a.o)[i]); a = vo(o); }
        else if (a.tag == MAP) { o = mnew(); for (int i = 0; i < a.o->cap; i++) { Entry *e = (Entry *)a.o->p + i; if (e->live) mslot(o, e->k)->v = e->v; } a = vo(o); }
        push(a); break;

    case P_AT: b = pop(); a = pop(); push(lookup(a, b, w)); break;
    case P_SETAT: c = pop(); b = pop(); a = pop(); store(a, b, c, w); break;
    case P_ADDAT: c = pop(); b = pop(); a = pop(); x = num(lookup(b, c, w), w); y = num(a, w); store(exact(x, y, x + y), b, c, w); break;
    case P_DELETEAT: { o = map(pop(), w); s = tostr(pop()); Entry *e = mfind(o, s, hash(s)); if (e) { e->live = 0; o->n--; } break; }
    case P_KEYP: o = map(pop(), w); s = tostr(pop()); push(vn(mfind(o, s, hash(s)) != 0)); break;
    case P_KEYS: case P_VALUES: case P_PAIRS: push(vo(map_list(map(pop(), w), p))); break;

    case P_FIELD: push(field(whole(pop(), w))); break;
    case P_NRW: push(vn(NR)); break;
    case P_NFW: push(NF_split()); break;
    case P_PRINT: a = pop(); s = a.tag == ARR ? joined(a.o, tostr(vars[OFS])) : tostr(a); out(CHARS(s), s->n); outs("\n"); break;
    case P_WRITE: s = tostr(pop()); out(CHARS(s), s->n); break;
    case P_DOT: s = tostr(pop()); out(CHARS(s), s->n); outs("\n"); break;
    case P_DOTS: { Buf t = { 0 }; for (int i = 0; i < sp; i++) { repr(&t, stack[i], 1); bc(&t, ' '); } if (t.n) out(t.b, t.n); outs("\n"); if (t.b) zfree(t.b); break; }
    }
}

enum { DONE, NEXT_LINE, EXIT };

/* Run `start` to the end. Loops are frames that call their quotation again when
 * it returns. The last call in a body reuses its frame. */
static int run(Code *start) {
    Code *code; Obj *env; Val q; Frame *f; const Ins *in;
    fp = 0; code = start; env = 0;
#define FRAME(k) (++fp == MAXFRAMES ? die("too many calls inside calls: is something recursing forever?") : (void)0, f = &frames[fp], *f = (Frame){ .kind = (k) })
#define SAFEPOINT() if (live_bytes > next_gc) gc()
enter:
    FRAME(F_CODE); f->ip = code->in; f->env = env;
    SAFEPOINT();
    if (code->nlocals) {
        Obj *e = onew(ENV, code->nlocals, (unsigned long)code->nlocals * sizeof(Val));
        for (int i = 0; i < e->n; i++) VALS(e)[i] = nil;
        e->q = env; f->env = e;
    }
loop:
    for (;;) {
        in = f->ip++; cur_line = in->line; if (cur_line > 0) last_line = cur_line;
        switch (in->op) {
        case O_PUSH: push(consts[in->a]); break;
        case O_QUOT: { Obj *o = onew(QUOT, 0, 0); o->p = codes[in->a]; o->q = f->env; push(vo(o)); break; }
        case O_GET: push(vars[in->a]); break;
        case O_SET: vars[in->a] = pop(); break;
        case O_LGET: { Obj *e = f->env; for (int h = in->b; h; h--) e = e->q; push(VALS(e)[in->a]); break; }
        case O_LSET: { Obj *e = f->env; for (int h = in->b; h; h--) e = e->q; VALS(e)[in->a] = pop(); break; }
        case O_FIELD: push(field(in->a)); break;
        case O_SETFIELD: set_field(in->a, pop()); break;
        case O_MARK: if (nmarks == 4096) die("these { } are nested too deeply"); marks[nmarks++] = sp; break;
        case O_ARR: case O_MAP: {
            int m = marks[--nmarks], n = sp - m; if (n < 0) die("what's between { and } used up values from before the {");
            Obj *o;
            if (in->op == O_ARR) { o = anew(n); o->n = n; if (n) mcopy(o->p, stack + m, (unsigned long)n * sizeof(Val)); }
            else { if (n & 1) die("H{ } needs a value for each key"); o = mnew(); for (int i = m; i < sp; i += 2) mslot(o, stack[i])->v = stack[i + 1]; }
            sp = m; push(vo(o)); break;
        }
        case O_WORD: code = words[in->a].code; env = 0; if (f->ip->op == O_RET) fp--; goto enter;
        case O_CALLEFF: q = pop(); need(in->a); FRAME(F_CHECK); f->sp = sp - in->a + in->b; goto callq;
        case O_RET: fp--; goto resume;
        case O_PRIM:
            if (in->a > P_LASTCONTROL) { prim(in->a); break; }
            if (f->ip->op == O_RET) fp--;
            switch (in->a) {
            case P_CALL: q = pop(); goto callq;
            case P_IF: { Val e = pop(), t = pop(); q = truthy(pop()) ? t : e; goto callq; }
            case P_DIP: { q = pop(); Val x = pop(); FRAME(F_DIP); f->q = x; goto callq; }
            case P_EACH: case P_MAPQ: case P_FILTER: {
                q = pop(); Val s = vo(items(pop(), prim_names[in->a]));
                int k = in->a == P_EACH ? F_EACH : in->a == P_MAPQ ? F_MAP : F_FILTER;
                Val o = k == F_EACH ? nil : vo(anew(k == F_MAP ? s.o->n : 0));
                FRAME(k); f->q = q; f->s = s; f->out = o; f->i = -1; goto resume;
            }
            case P_TIMES: { q = pop(); int n = whole(pop(), "times"); FRAME(F_TIMES); f->q = q; f->i = n; goto resume; }
            case P_WHILE: { Val b = pop(), p = pop(); FRAME(F_BODY); f->q = p; f->s = b; goto resume; }
            case P_NEXT: return NEXT_LINE;
            case P_EXIT: return EXIT;
            }
        }
    }
callq:
    for (;;) {
        if (q.tag == QUOT) { code = q.o->p; env = q.o->q; goto enter; }
        if (q.tag == COMPOSE) { FRAME(F_CALL); f->q = VALS(q.o)[1]; q = VALS(q.o)[0]; }
        else if (q.tag == CURRY) { push(VALS(q.o)[0]); q = VALS(q.o)[1]; }
        else wrong("call", "a quotation", q);
    }
resume:
    if (!fp) return DONE;
    f = &frames[fp];
    switch (f->kind) {
    case F_CODE: break;
    case F_DIP: push(f->q); fp--; goto resume;
    case F_CALL: q = f->q; fp--; goto callq;
    case F_CHECK:
        if (sp != f->sp) { int d = sp - f->sp; fp--; err_begin(); outs("the quotation run by call( left "); outi(d < 0 ? -d : d); outs(d < 0 ? " fewer" : " more"); outs(d == 1 || d == -1 ? " value" : " values"); outs(" than its effect says"); err_end(); }
        fp--; goto resume;
    case F_EACH: case F_MAP: case F_FILTER:
        if (f->i >= 0) {
            if (f->kind == F_MAP) apush(f->out.o, pop());
            if (f->kind == F_FILTER && truthy(pop())) apush(f->out.o, VALS(f->s.o)[f->i]);
        }
        if (++f->i < f->s.o->n) { push(VALS(f->s.o)[f->i]); q = f->q; goto callq; }
        if (f->kind != F_EACH) push(f->out);
        fp--; goto resume;
    case F_TIMES: if (f->i-- > 0) { q = f->q; goto callq; } fp--; goto resume;
    case F_BODY: f->kind = F_PRED; q = f->q; goto callq;
    case F_PRED: if (truthy(pop())) { f->kind = F_BODY; q = f->s; goto callq; } fp--; goto resume;
    }
    goto loop;
}

/* ------------------------------------------------------------ awk's loop */

static int run_rule(Code *c) { sp = 0; nmarks = 0; return run(c); }
static int run_kind(int kind) {
    for (int i = 0; i < ndefs; i++) if (defs[i].kind == kind && run_rule(defs[i].code) == EXIT) return 1;
    return 0;
}

static int run_line(void) {
    int matched = 0;
    for (int i = 0; i < ndefs; i++) {
        Def *d = &defs[i]; int cap[2 * MAXCAP], r = DONE;
        if (d->kind < D_EACH) continue;
        cur_line = d->line; sp = 0; nmarks = 0;
        if (d->kind == D_ELSE) continue;
        if (d->kind == D_WHEN) { r = run(d->guard); if (r == DONE && !truthy(pop())) continue; }
        Obj *s = 0;
        if (d->kind == D_MATCH) { s = tostr(line_text); if (!re_exec(d->re, CHARS(s), s->n, 0, cap)) continue; }
        if (d->kind != D_EACH) matched = 1;
        if (r == DONE) {
            if (!d->code) { s = tostr(line_text); out(CHARS(s), s->n); outs("\n"); continue; }
            if (d->re) for (int k = 0; k < d->re->ncap; k++) push(capture(d->re, CHARS(s), cap, k));
            r = run(d->code);
        }
        if (r == NEXT_LINE) return 0;
        if (r == EXIT) return 1;
    }
    if (!matched) for (int i = 0; i < ndefs; i++) if (defs[i].kind == D_ELSE) { int r = run_rule(defs[i].code); if (r == NEXT_LINE) return 0; if (r == EXIT) return 1; }
    return 0;
}

static void run_lines(void) {
    const char *in; int n; plat_input(&in, &n);
    for (int at = 0; at < n;) {
        Obj *rs = tostr(vars[RS]); const char *sep = CHARS(rs); int k = rs->n, end, next;
        if (!k) {                               /* RS "": blank lines separate records */
            while (at < n && in[at] == '\n') at++;
            if (at == n) break;
            for (end = at; end < n && !(in[end] == '\n' && (end + 1 == n || in[end + 1] == '\n')); end++);
            next = end;
        } else {
            for (end = at; end < n && !(end + k <= n && meq(in + end, sep, k)); end++);
            next = end + k;
        }
        line_text = vs(in + at, end - at); fields = 0; NR++;
        if (run_line()) return;
        at = next;
    }
}

static void settings(const char *s, int n) {
    for (int i = 0; i < n;) {
        int eq = i, end; while (eq < n && s[eq] != '=' && s[eq] != '\n') eq++;
        for (end = eq; end < n && s[end] != '\n'; end++);
        int nm = intern(s + i, eq - i);
        if (eq == n || s[eq] != '=') { outs("-v needs name=value\n"); flush(); plat_fail(); }
        if (!names[nm].var) { outs(file_name); outs(": -v sets `"); outname(nm); outs("`, but the program has no VAR: with that name\n"); flush(); plat_fail(); }
        Tok t = { .s = s + eq + 1, .n = end - eq - 1 };
        vars[names[nm].var - 1] = str_const(&t);
        i = end + 1;
    }
}

void jawk_run(const char *name, const char *src, int len, const char *sets, int setslen) {
    file_name = name;
#ifndef GC_STRESS
    next_gc = GC_MIN;
#endif

    add_var(iname("FS"), NIL); FS = 0; vars[FS] = vs(" ", 1);
    add_var(iname("RS"), NIL); RS = 1; vars[RS] = vs("\n", 1);
    add_var(iname("OFS"), NIL); OFS = 2; vars[OFS] = vs(" ", 1);
    scan((const char *)prelude_jawk, (int)prelude_jawk_len, -1);
    compile_all((const char *)prelude_jawk, (int)prelude_jawk_len, -1);
    scan(src, len, 1);
    compile_all(src, len, 1);
    for (int i = 0; i < ndefs; i++) check_def(&defs[i]);
    settings(sets, setslen);

    running = 1;
    int stop = run_kind(D_BEGIN), wants_input = 0;
    for (int i = 0; i < ndefs; i++) wants_input |= defs[i].kind >= D_END;
    if (wants_input && !stop) run_lines();
    run_kind(D_END);
    flush();
}
