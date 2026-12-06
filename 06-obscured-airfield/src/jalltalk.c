/* Jalltalk (Jordan's Smalltalk): everything is an object, every operation is
 * a message send, and the syntax is Standard ML's.
 *
 *   3 + 4            sends #+ to 3 with 4
 *   #at:put: a 1 x   sends #at:put: to a with 1 and x
 *   f x              sends #value: to f (blocks, selectors and classes answer it)
 *   !r, r := x       send #value and #:= to a Ref
 *   x :: xs          sends #:: to x
 *   case l of [] => ... | x :: rest => ...
 *                    asks l #isEmpty, #head and #tail
 *
 * Source is compiled one top-level declaration at a time into bytecode for a
 * stack machine, then run. The machine never recurses in C: calls push frames
 * on an explicit stack, and tail calls reuse the caller's frame.
 *
 * Memory is a bump arena that is never freed. Integers and characters are
 * immediate (tagged), so arithmetic doesn't allocate.
 */
#include <stdint.h>
#include "jalltalk.h"
#include "prelude.h"

typedef int64_t i64;
typedef uint64_t u64;
typedef uint32_t u32;
typedef u64 V;

static void mcopy(void *d, const void *s, unsigned long n) { __builtin_memmove(d, s, n); }
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

/* ------------------------------------------------------------ errors */

static char eb[4096];
static int en;
static const char *cur_file = "?";
static int cur_line;
static void locate(void);

static void ew(const char *s, int n) { while (n-- > 0 && en < (int)sizeof eb - 2) eb[en++] = *s++; }
static void es(const char *s) { ew(s, slen(s)); }
static int fmt_int(i64 v, char *b) {
    char t[24]; int n = 0, k = 0;
    u64 u = v < 0 ? -(u64)v : (u64)v;
    do t[n++] = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) b[k++] = '~';           /* SML writes ~5 */
    while (n) b[k++] = t[--n];
    return k;
}
static void ei(i64 v) { char b[24]; ew(b, fmt_int(v, b)); }
static void err_begin(void) {
    locate(); en = 0;
    es(cur_file); es(":"); ei(cur_line); es(": error: ");
}
static _Noreturn void err_end(void) { ew("\n", 1); plat_write(eb, en); plat_fail(); }
static _Noreturn void die(const char *msg) { err_begin(); es(msg); err_end(); }

/* ------------------------------------------------------------ memory */

static unsigned char arena[512u << 20] __attribute__((aligned(16)));
static unsigned long used;

static void *alloc(unsigned long n) {
    n = (n + 7) & ~7ul;
    if (n > sizeof arena - used) die("out of memory");
    void *p = arena + used;
    used += n;
    return p;
}

/* ------------------------------------------------------------ values */

typedef struct Class Class;
typedef struct Code Code;
typedef struct Sym Sym;
typedef struct Method Method;

/* Every heap object starts with this header. `n` is the number of slots
 * (fields, array elements, captured variables) or the length of a string. */
typedef struct Obj { Class *cls; u32 n; u32 aux; } __attribute__((aligned(8))) Obj;
#define SLOTS(o) ((V *)((Obj *)(o) + 1))

#define IS_INT(v) ((v) & 1)
#define IS_CHR(v) (((v) & 7) == 2)
#define IS_PTR(v) (((v) & 7) == 0)
#define INTV(v)   ((i64)(v) >> 1)
#define MKI(i)    (((u64)(i) << 1) | 1)
#define MKC(c)    (((u64)(c) << 3) | 2)
#define CHRV(v)   ((u32)((v) >> 3))
#define P(v)      ((Obj *)(uintptr_t)(v))
#define VP(p)     ((V)(uintptr_t)(p))

static int fits(i64 r) { return (i64)((u64)r << 1) >> 1 == r; }

static int mul_ovf(i64 a, i64 b, i64 *r) {   /* no __multi3 on wasm32 */
    const i64 MAX = (i64)(~(u64)0 >> 1), MIN = -MAX - 1;
    if (a > 0 ? (b > 0 ? a > MAX / b : b < MIN / a)
              : (b > 0 ? a < MIN / b : a != 0 && b < MAX / a)) return 1;
    *r = (i64)((u64)a * (u64)b);
    return 0;
}

/* Symbols are interned, and are objects too: #size is a Symbol. They carry
 * the global variable of that name and, for operators, the fixity. */
struct Sym {
    Obj h;
    const char *s;
    int len, arity;          /* arity of the selector: colons, or 1 for #+ */
    V global; int bound;
    int infix, rassoc;       /* infix: precedence + 1, or 0 */
    int reserved;
    Sym *next;
};

enum { R_SLOTS, R_STR, R_BLOCK, R_PARTIAL, R_CLASS, R_SYM, R_IMM };   /* representation */
enum { I_NONE, I_USER, I_ARRAY, I_REF };                               /* how `C x` makes one */

struct Class {
    Obj h;
    Sym *name;
    Class *super;
    int rep, inst;
    int nfields, nparams, pbase;   /* params are fields pbase .. pbase+nparams-1 */
    int simple;                    /* no init code needed beyond storing params */
    Sym **fields;
    Code *init;
    Sym **mk; Method **mv; int mcap, mn;
};

struct Method { Code *code; int prim, field; Sym *sel; Class *owner; };

struct Code {
    int *ops, *lines, n, cap;
    V *k; int nk, kcap;
    int nparams, nlocals;
    const char *file; int user;
    Sym *name;
};

typedef struct { Obj h; const char *s; } Str;

static Class *cls_Class, *cls_Object, *cls_Collection, *cls_Int, *cls_Char, *cls_String, *cls_Symbol,
             *cls_Block, *cls_Partial, *cls_Array, *cls_Ref, *cls_Unit, *cls_Boolean, *cls_True,
             *cls_False, *cls_Message;
static V UNITV, TRUEV, FALSEV, nil_v;

static Class *class_of(V v) { return IS_INT(v) ? cls_Int : IS_CHR(v) ? cls_Char : P(v)->cls; }

static Obj *new_obj(Class *k, u32 n) {
    Obj *o = alloc(sizeof(Obj) + n * sizeof(V));
    o->cls = k; o->n = n;
    for (u32 i = 0; i < n; i++) SLOTS(o)[i] = UNITV;
    return o;
}

static V mkstr(const char *s, int n) {
    Str *x = alloc(sizeof *x);
    x->h.cls = cls_String; x->h.n = (u32)n; x->s = s;
    return VP(x);
}
#define STR(v) ((Str *)P(v))

static int is_str(V v) { return IS_PTR(v) && P(v)->cls->rep == R_STR; }
static int is_sym(V v) { return IS_PTR(v) && P(v)->cls->rep == R_SYM; }
static int is_class(V v) { return IS_PTR(v) && P(v)->cls->rep == R_CLASS; }

/* "a Light", "an Int 5" */
static void edesc(V v) {
    Class *k = class_of(v);
    char c = k->name->s[0];
    es(c == 'A' || c == 'E' || c == 'I' || c == 'O' || c == 'U' ? "an " : "a ");
    es(k->name->s);
    if (IS_INT(v)) { es(" "); ei(INTV(v)); }
    if (is_str(v)) { es(" \""); ew(STR(v)->s, STR(v)->h.n > 40 ? 40 : (int)STR(v)->h.n); es("\""); }
    if (is_sym(v)) { es(" #"); es(((Sym *)P(v))->s); }
    if (is_class(v)) { es(" "); es(((Class *)P(v))->name->s); }
}

/* ------------------------------------------------------------ symbols */

static Sym *symtab[4096];

static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_alnum(int c) { return is_alpha(c) || is_digit(c) || c == '\''; }
static int is_symch(int c) {
    for (const char *p = "!%&$+-/:<=>?@\\~^|*"; *p; p++) if (*p == c) return 1;
    return 0;
}

static Sym *intern_n(const char *s, int n) {
    u32 h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
    Sym **b = &symtab[h & 4095];
    for (Sym *y = *b; y; y = y->next) {
        if (y->len != n) continue;
        int i = 0; while (i < n && y->s[i] == s[i]) i++;
        if (i == n) return y;
    }
    Sym *y = alloc(sizeof *y);
    char *c = alloc((unsigned long)n + 1);
    mcopy(c, s, (unsigned long)n); c[n] = 0;
    y->h.cls = cls_Symbol; y->s = c; y->len = n;
    if (n && is_alpha(s[0])) { for (int i = 0; i < n; i++) y->arity += s[i] == ':'; }
    else if (n && is_symch(s[0])) y->arity = 1;
    y->next = *b; *b = y;
    return y;
}
static Sym *intern(const char *s) { return intern_n(s, slen(s)); }

static Sym *S_val, *S_fun, *S_fn, *S_let, *S_in, *S_end, *S_if, *S_then, *S_else, *S_case, *S_of,
           *S_class, *S_method, *S_extend, *S_infix, *S_infixr, *S_andalso, *S_orelse, *S_while,
           *S_do, *S_self, *S_super, *S_true, *S_false, *S_wild, *S_eq, *S_darrow, *S_bar, *S_colon,
           *S_cons, *S_bang, *S_tilde, *S_value_, *S_value, *S_negated, *S_isEmpty, *S_head,
           *S_tail, *S_at_, *S_dnu, *S_mustBool, *S_Nil, *S_Cons, *S_ref, *S_Main, *S_main, *S_import;

/* ------------------------------------------------------------ classes and methods */

static struct { Class *c; Sym *s; Method *m; } mcache[4096];

static void mcache_flush(void) { for (int i = 0; i < 4096; i++) mcache[i].c = 0; }

static u32 phash(const void *p) { return (u32)(((uintptr_t)p >> 3) * 2654435761u); }

static Method *mfind(Class *k, Sym *s) {
    if (!k->mcap) return 0;
    u32 i = phash(s) & (u32)(k->mcap - 1);
    for (; k->mk[i]; i = (i + 1) & (u32)(k->mcap - 1)) if (k->mk[i] == s) return k->mv[i];
    return 0;
}

static void mdefine(Class *k, Sym *s, Method *m) {
    if (2 * (k->mn + 1) > k->mcap) {
        int oc = k->mcap, nc = oc ? oc * 2 : 16;
        Sym **ok = k->mk; Method **ov = k->mv;
        k->mk = alloc(sizeof(Sym *) * (unsigned long)nc); k->mv = alloc(sizeof(Method *) * (unsigned long)nc);
        k->mcap = nc;
        for (int i = 0; i < nc; i++) k->mk[i] = 0;
        for (int i = 0; i < oc; i++) if (ok[i]) {
            u32 j = phash(ok[i]) & (u32)(nc - 1);
            while (k->mk[j]) j = (j + 1) & (u32)(nc - 1);
            k->mk[j] = ok[i]; k->mv[j] = ov[i];
        }
    }
    u32 j = phash(s) & (u32)(k->mcap - 1);
    while (k->mk[j] && k->mk[j] != s) j = (j + 1) & (u32)(k->mcap - 1);
    if (!k->mk[j]) k->mn++;
    k->mk[j] = s; k->mv[j] = m;
    m->sel = s; m->owner = k;
    mcache_flush();
}

static Method *lookup(Class *c, Sym *s) {
    u32 h = (phash(c) ^ (phash(s) >> 7)) & 4095;
    if (mcache[h].c == c && mcache[h].s == s) return mcache[h].m;
    Method *m = 0;
    for (Class *k = c; k && !m; k = k->super) m = mfind(k, s);
    mcache[h].c = c; mcache[h].s = s; mcache[h].m = m;
    return m;
}

static Class *mkclass(Sym *name, Class *super, int rep, int inst) {
    Class *k = alloc(sizeof *k);
    k->h.cls = cls_Class;
    k->name = name; k->super = super; k->rep = rep; k->inst = inst;
    if (super) { k->nfields = super->nfields; k->fields = super->fields; }
    k->simple = 1;
    name->global = VP(k); name->bound = 1;
    return k;
}

static void accessor(Class *k, Sym *s, int i) {
    Method *m = alloc(sizeof *m);
    m->prim = -1; m->field = i;
    mdefine(k, s, m);
}

static int is_kind(V v, Class *k) {
    for (Class *c = class_of(v); c; c = c->super) if (c == k) return 1;
    return 0;
}

/* ------------------------------------------------------------ primitives */

#define PRIMS(X) \
    X(OBJ_IDENT, "Object", "==") X(OBJ_EQ, "Object", "=") X(OBJ_CLASS, "Object", "class") \
    X(OBJ_HASH, "Object", "hash") X(OBJ_ISKIND, "Object", "isKindOf:") \
    X(OBJ_RESPONDS, "Object", "respondsTo:") X(OBJ_PERFORM, "Object", "perform:withArguments:") \
    X(OBJ_DNU, "Object", "doesNotUnderstand:") X(OBJ_MUSTBOOL, "Object", "mustBeBoolean") \
    X(CLS_NAME, "Class", "name") X(CLS_SUPER, "Class", "superclass") X(CLS_VALUE, "Class", "value:") \
    X(INT_ADD, "Int", "+") X(INT_SUB, "Int", "-") X(INT_MUL, "Int", "*") X(INT_DIV, "Int", "div:") \
    X(INT_MOD, "Int", "mod:") X(INT_QUO, "Int", "quot:") X(INT_REM, "Int", "rem:") \
    X(INT_LT, "Int", "<") X(INT_GT, "Int", ">") X(INT_LE, "Int", "<=") X(INT_GE, "Int", ">=") \
    X(INT_EQ, "Int", "=") X(INT_HASH, "Int", "hash") X(INT_STR, "Int", "asString") \
    X(INT_NEG, "Int", "negated") X(INT_CHAR, "Int", "asCharacter") X(INT_RADIX, "Int", "printString:") \
    X(CHR_INT, "Char", "asInteger") X(CHR_EQ, "Char", "=") X(CHR_LT, "Char", "<") \
    X(CHR_HASH, "Char", "hash") X(CHR_STR, "Char", "asString") \
    X(STR_SIZE, "String", "size") X(STR_AT, "String", "at:") X(STR_CAT, "String", "^") \
    X(STR_EQ, "String", "=") X(STR_LT, "String", "<") X(STR_HASH, "String", "hash") \
    X(STR_INT, "String", "asInteger") X(STR_RADIX, "String", "asInteger:") \
    X(STR_COPY, "String", "copyFrom:to:") X(STR_SPLIT, "String", "split:") X(STR_SYM, "String", "asSymbol") \
    X(SYM_STR, "Symbol", "asString") X(SYM_ARGS, "Symbol", "numArgs") X(SYM_VALUE, "Symbol", "value:") \
    X(BLK_VALUE, "Block", "value:") X(BLK_VALUE0, "Block", "value") X(BLK_ARGS, "Block", "numArgs") \
    X(ARR_AT, "Array", "at:") X(ARR_PUT, "Array", "at:put:") X(ARR_SIZE, "Array", "size") \
    X(REF_GET, "Ref", "value") X(REF_SET, "Ref", ":=") \
    X(STR_DISPLAY, "String", "display") X(OBJ_ERROR, "Object", "error:")

enum {
#define X(id, cls, sel) P_##id,
    PRIMS(X)
#undef X
    NPRIMS
};

static const char *input_buf; static int input_len;

static i64 need_int(V v, Sym *sel) {
    if (!IS_INT(v)) { err_begin(); es("Int #"); es(sel->s); es(" expects an Int, got "); edesc(v); err_end(); }
    return INTV(v);
}
static V mkint(i64 r, const char *op) {
    if (!fits(r)) { err_begin(); es("integer overflow in "); es(op); err_end(); }
    return MKI(r);
}
static Str *need_str(V v, Sym *sel) {
    if (!is_str(v)) { err_begin(); es("#"); es(sel->s); es(" expects a String, got "); edesc(v); err_end(); }
    return STR(v);
}
static i64 fdiv(i64 a, i64 b) { i64 q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) q--; return q; }

static V mkcons(V h, V t) {
    V k = S_Cons->global;
    if (!S_Cons->bound || !is_class(k) || ((Class *)P(k))->nfields != 2) die("Cons is not a list class");
    Obj *o = new_obj((Class *)P(k), 2);
    SLOTS(o)[0] = h; SLOTS(o)[1] = t;
    return VP(o);
}

static int arity_of(V h) {
    if (!IS_PTR(h)) return 1;
    Class *k = P(h)->cls;
    switch (k->rep) {
    case R_BLOCK: return ((Code *)P(SLOTS(h)[0]))->nparams;
    case R_PARTIAL: return arity_of(SLOTS(h)[0]) - (int)(P(h)->n - 1);
    case R_SYM: return ((Sym *)P(h))->arity + 1;
    case R_CLASS: { Class *c = (Class *)P(h); return c->nparams ? c->nparams : 1; }
    }
    return 1;
}

static V parse_int(Str *s, int radix, Sym *sel) {
    int i = 0, n = (int)s->h.n, neg = 0;
    while (i < n && (s->s[i] == ' ' || s->s[i] == '\r' || s->s[i] == '\t' || s->s[i] == '\n')) i++;
    while (n > i && (s->s[n-1] == ' ' || s->s[n-1] == '\r' || s->s[n-1] == '\t' || s->s[n-1] == '\n')) n--;
    if (i < n && (s->s[i] == '~' || s->s[i] == '-')) { neg = 1; i++; }
    if (i == n) goto bad;
    i64 v = 0;
    for (; i < n; i++) {
        int c = s->s[i], d = is_digit(c) ? c - '0' : (c >= 'a' && c <= 'z') ? c - 'a' + 10
                          : (c >= 'A' && c <= 'Z') ? c - 'A' + 10 : 99;
        if (d >= radix) goto bad;
        if (mul_ovf(v, radix, &v) || __builtin_add_overflow(v, (i64)d, &v)) die("integer overflow in asInteger");
    }
    return mkint(neg ? -v : v, "asInteger");
bad:
    err_begin(); es("#"); es(sel->s); es(": not a number: "); edesc(VP(s)); err_end();
}

/* Primitives that don't call back into Jalltalk. a[0] is the receiver. */
static V prim(int id, V *a, Sym *sel) {
    V r = a[0], x = a[1];
    switch (id) {
    case P_OBJ_IDENT: case P_OBJ_EQ: return r == x ? TRUEV : FALSEV;
    case P_OBJ_CLASS: return VP(class_of(r));
    case P_OBJ_HASH: return MKI((i64)((uintptr_t)r >> 3));
    case P_OBJ_ISKIND:
        if (!is_class(x)) { err_begin(); es("isKindOf: expects a class, got "); edesc(x); err_end(); }
        return is_kind(r, (Class *)P(x)) ? TRUEV : FALSEV;
    case P_OBJ_RESPONDS:
        if (!is_sym(x)) { err_begin(); es("respondsTo: expects a Symbol, got "); edesc(x); err_end(); }
        return lookup(class_of(r), (Sym *)P(x)) ? TRUEV : FALSEV;
    case P_OBJ_DNU:
        err_begin(); edesc(r); es(" does not understand #");
        es(((Sym *)P(SLOTS(x)[0]))->s); err_end();
    case P_OBJ_MUSTBOOL:
        err_begin(); es("expected a Boolean, got "); edesc(r); err_end();
    case P_CLS_NAME: { Sym *s = ((Class *)P(r))->name; return mkstr(s->s, s->len); }
    case P_CLS_SUPER: { Class *s = ((Class *)P(r))->super; return s ? VP(s) : UNITV; }

    case P_INT_ADD: { i64 v; if (__builtin_add_overflow(INTV(r), need_int(x, sel), &v)) die("integer overflow in +"); return mkint(v, "+"); }
    case P_INT_SUB: { i64 v; if (__builtin_sub_overflow(INTV(r), need_int(x, sel), &v)) die("integer overflow in -"); return mkint(v, "-"); }
    case P_INT_MUL: { i64 v; if (mul_ovf(INTV(r), need_int(x, sel), &v)) die("integer overflow in *"); return mkint(v, "*"); }
    case P_INT_DIV: case P_INT_MOD: case P_INT_QUO: case P_INT_REM: {
        i64 b = need_int(x, sel), q;
        if (b == 0) die("division by zero");
        q = (id == P_INT_DIV || id == P_INT_MOD) ? fdiv(INTV(r), b) : INTV(r) / b;
        return mkint(id == P_INT_DIV || id == P_INT_QUO ? q : INTV(r) - q * b, sel->s);
    }
    case P_INT_LT: return INTV(r) < need_int(x, sel) ? TRUEV : FALSEV;
    case P_INT_GT: return INTV(r) > need_int(x, sel) ? TRUEV : FALSEV;
    case P_INT_LE: return INTV(r) <= need_int(x, sel) ? TRUEV : FALSEV;
    case P_INT_GE: return INTV(r) >= need_int(x, sel) ? TRUEV : FALSEV;
    case P_INT_EQ: return r == x ? TRUEV : FALSEV;
    case P_INT_HASH: return r;
    case P_INT_STR: { char *b = alloc(24); return mkstr(b, fmt_int(INTV(r), b)); }
    case P_INT_NEG: return mkint(-INTV(r), "negated");
    case P_INT_CHAR: return MKC((u32)INTV(r) & 0xff);
    case P_INT_RADIX: {
        i64 b = need_int(x, sel), v = INTV(r);
        if (b < 2 || b > 36) die("printString: radix must be 2 to 36");
        char t[72], *o = alloc(72); int n = 0, k = 0;
        u64 u = v < 0 ? -(u64)v : (u64)v;
        do { int d = (int)(u % (u64)b); t[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); } while (u /= (u64)b);
        if (v < 0) o[k++] = '~';
        while (n) o[k++] = t[--n];
        return mkstr(o, k);
    }

    case P_CHR_INT: return MKI(CHRV(r));
    case P_CHR_EQ: return r == x ? TRUEV : FALSEV;
    case P_CHR_LT:
        if (!IS_CHR(x)) { err_begin(); es("Char #< expects a Char, got "); edesc(x); err_end(); }
        return CHRV(r) < CHRV(x) ? TRUEV : FALSEV;
    case P_CHR_HASH: return MKI(CHRV(r));
    case P_CHR_STR: { char *b = alloc(1); b[0] = (char)CHRV(r); return mkstr(b, 1); }

    case P_STR_SIZE: return MKI(STR(r)->h.n);
    case P_STR_AT: {
        i64 i = need_int(x, sel);
        if (i < 1 || i > STR(r)->h.n) { err_begin(); es("String at: index "); ei(i); es(" out of bounds 1 to "); ei(STR(r)->h.n); err_end(); }
        return MKC((unsigned char)STR(r)->s[i - 1]);
    }
    case P_STR_CAT: {
        Str *b = need_str(x, sel); int n1 = (int)STR(r)->h.n, n2 = (int)b->h.n;
        char *o = alloc((unsigned long)(n1 + n2));
        mcopy(o, STR(r)->s, (unsigned long)n1); mcopy(o + n1, b->s, (unsigned long)n2);
        return mkstr(o, n1 + n2);
    }
    case P_STR_EQ: case P_STR_LT: {
        if (!is_str(x)) { if (id == P_STR_EQ) return FALSEV; need_str(x, sel); }
        Str *p = STR(r), *q = STR(x); u32 i = 0;
        while (i < p->h.n && i < q->h.n && p->s[i] == q->s[i]) i++;
        if (id == P_STR_EQ) return i == p->h.n && i == q->h.n ? TRUEV : FALSEV;
        if (i < p->h.n && i < q->h.n) return (unsigned char)p->s[i] < (unsigned char)q->s[i] ? TRUEV : FALSEV;
        return p->h.n < q->h.n ? TRUEV : FALSEV;
    }
    case P_STR_HASH: {
        u32 h = 2166136261u;
        for (u32 i = 0; i < STR(r)->h.n; i++) h = (h ^ (unsigned char)STR(r)->s[i]) * 16777619u;
        return MKI(h);
    }
    case P_STR_INT: return parse_int(STR(r), 10, sel);
    case P_STR_RADIX: {
        i64 b = need_int(x, sel);
        if (b < 2 || b > 36) die("asInteger: radix must be 2 to 36");
        return parse_int(STR(r), (int)b, sel);
    }
    case P_STR_COPY: {
        i64 i = need_int(x, sel), j = need_int(a[2], sel), n = STR(r)->h.n;
        if (i < 1 || j > n || j < i - 1) { err_begin(); es("copyFrom: "); ei(i); es(" to: "); ei(j); es(" out of bounds for a String of size "); ei(n); err_end(); }
        return mkstr(STR(r)->s + i - 1, (int)(j - i + 1));
    }
    case P_STR_SPLIT: {
        /* The pieces between any of the characters of x, without empty ones. */
        Str *s = STR(r), *seps = need_str(x, sel);
        V head = nil_v; Obj *last = 0;
        u32 i = 0;
        for (;;) {
            u32 j = i;
            for (; j < s->h.n; j++) {
                u32 k = 0; while (k < seps->h.n && seps->s[k] != s->s[j]) k++;
                if (k < seps->h.n) break;
            }
            if (j > i) {
                V c = mkcons(mkstr(s->s + i, (int)(j - i)), nil_v);
                if (last) SLOTS(last)[1] = c; else head = c;
                last = P(c);
            }
            if (j >= s->h.n) break;
            i = j + 1;
        }
        return head;
    }
    case P_STR_SYM: return VP(intern_n(STR(r)->s, (int)STR(r)->h.n));

    case P_SYM_STR: return mkstr(((Sym *)P(r))->s, ((Sym *)P(r))->len);
    case P_SYM_ARGS: case P_BLK_ARGS: return MKI(arity_of(r));

    case P_ARR_AT: case P_ARR_PUT: {
        i64 i = need_int(x, sel);
        if (i < 1 || i > P(r)->n) { err_begin(); es("Array #"); es(sel->s); es(" index "); ei(i); es(" out of bounds 1 to "); ei(P(r)->n); err_end(); }
        if (id == P_ARR_AT) return SLOTS(r)[i - 1];
        SLOTS(r)[i - 1] = a[2];
        return a[2];
    }
    case P_ARR_SIZE: return MKI(P(r)->n);
    case P_REF_GET: return SLOTS(r)[0];
    case P_REF_SET: SLOTS(r)[0] = x; return UNITV;

    case P_STR_DISPLAY: plat_write(STR(r)->s, (int)STR(r)->h.n); return r;
    case P_OBJ_ERROR: { Str *s = need_str(x, sel); err_begin(); ew(s->s, (int)s->h.n); err_end(); }
    }
    die("bad primitive");
}

/* ------------------------------------------------------------ lexer */

enum { T_EOF, T_INT, T_STR, T_CHAR, T_ID, T_OP, T_KW, T_SEL, T_LP, T_RP, T_LB, T_RB, T_COMMA, T_SEMI };

typedef struct { int t, line; i64 i; Sym *sym; V v; } Tok;

static const char *lp, *lend;
static int lline;
static Tok tok;

static _Noreturn void synerr(const char *msg) { cur_line = tok.line; die(msg); }

static void skip_ws(void) {
    for (;;) {
        while (lp < lend && (*lp == ' ' || *lp == '\t' || *lp == '\r' || *lp == '\n')) { if (*lp == '\n') lline++; lp++; }
        if (lp + 1 < lend && lp[0] == '(' && lp[1] == '*') {
            int depth = 0, start = lline;
            do {
                if (lp + 1 >= lend) { cur_line = start; die("unterminated comment"); }
                if (lp[0] == '(' && lp[1] == '*') { depth++; lp += 2; }
                else if (lp[0] == '*' && lp[1] == ')') { depth--; lp += 2; }
                else { if (*lp == '\n') lline++; lp++; }
            } while (depth);
            continue;
        }
        return;
    }
}

static int lex_char(void) {   /* one character of a string, with escapes */
    if (lp >= lend || *lp == '\n') { cur_line = lline; die("unterminated string"); }
    if (*lp != '\\') return (unsigned char)*lp++;
    lp++;
    if (lp >= lend) { cur_line = lline; die("unterminated string"); }
    switch (*lp++) {
    case 'n': return '\n';
    case 't': return '\t';
    case '\\': return '\\';
    case '"': return '"';
    }
    cur_line = lline; die("unknown escape in string");
}

static void lex(void) {
    skip_ws();
    tok.line = lline; tok.sym = 0;
    if (lp >= lend) { tok.t = T_EOF; return; }
    char c = *lp;
    if (is_digit(c) || (c == '~' && lp + 1 < lend && is_digit(lp[1]))) {
        int neg = c == '~'; if (neg) lp++;
        i64 v = 0;
        while (lp < lend && is_digit(*lp)) {
            if (mul_ovf(v, 10, &v) || __builtin_add_overflow(v, (i64)(*lp - '0'), &v) || !fits(v)) synerr("integer literal too large");
            lp++;
        }
        tok.t = T_INT; tok.i = neg ? -v : v; return;
    }
    if (c == '"') {
        lp++;
        const char *s = lp; int n = 0;
        while (lp < lend && *lp != '"') { lex_char(); n++; }
        if (lp >= lend) synerr("unterminated string");
        char *o = alloc((unsigned long)n + 1); lp = s; n = 0;
        while (*lp != '"') o[n++] = (char)lex_char();
        lp++;
        tok.t = T_STR; tok.v = mkstr(o, n); return;
    }
    if (c == '#') {
        lp++;
        if (lp < lend && *lp == '"') {   /* #"a" is a character, as in SML */
            lp++;
            int ch = lex_char();
            if (lp >= lend || *lp != '"') synerr("a character literal is one character: #\"a\"");
            lp++;
            tok.t = T_CHAR; tok.v = MKC((u32)ch); return;
        }
        const char *s = lp;
        if (lp < lend && is_alpha(*lp)) {
            for (;;) {
                while (lp < lend && is_alnum(*lp)) lp++;
                if (lp < lend && *lp == ':' && !(lp + 1 < lend && (lp[1] == ':' || lp[1] == '='))) {
                    lp++;
                    if (lp < lend && is_alpha(*lp)) continue;
                }
                break;
            }
        } else while (lp < lend && is_symch(*lp)) lp++;
        if (lp == s) synerr("expected a selector after #");
        tok.t = T_SEL; tok.sym = intern_n(s, (int)(lp - s)); return;
    }
    if (is_alpha(c)) {
        const char *s = lp;
        while (lp < lend && is_alnum(*lp)) lp++;
        if (lp < lend && *lp == ':' && !(lp + 1 < lend && (lp[1] == ':' || lp[1] == '='))) {
            lp++;
            tok.t = T_KW; tok.sym = intern_n(s, (int)(lp - s)); return;
        }
        tok.t = T_ID; tok.sym = intern_n(s, (int)(lp - s)); return;
    }
    if (is_symch(c)) {
        const char *s = lp;
        while (lp < lend && is_symch(*lp)) lp++;
        tok.t = T_OP; tok.sym = intern_n(s, (int)(lp - s)); return;
    }
    lp++;
    switch (c) {
    case '(': tok.t = T_LP; return;
    case ')': tok.t = T_RP; return;
    case '[': tok.t = T_LB; return;
    case ']': tok.t = T_RB; return;
    case ',': tok.t = T_COMMA; return;
    case ';': tok.t = T_SEMI; return;
    }
    synerr("unexpected character");
}

static int is_word(Sym *s) { return (tok.t == T_ID || tok.t == T_OP) && tok.sym == s; }
static int accept(Sym *s) { if (is_word(s)) { lex(); return 1; } return 0; }
static void expect(Sym *s) {
    if (!accept(s)) { cur_line = tok.line; err_begin(); es("expected "); es(s->s); err_end(); }
}
static int accept_t(int t) { if (tok.t == t) { lex(); return 1; } return 0; }
static void expect_t(int t, const char *what) {
    if (!accept_t(t)) { cur_line = tok.line; err_begin(); es("expected "); es(what); err_end(); }
}
static Sym *expect_id(void) {
    if (tok.t != T_ID || tok.sym->reserved) synerr("expected a name");
    Sym *s = tok.sym; lex(); return s;
}

/* ------------------------------------------------------------ syntax tree */

enum {
    E_INT, E_STR, E_CHAR, E_UNIT, E_TRUE, E_FALSE, E_NIL, E_VAR, E_SEL, E_SELF, E_SUPER,
    E_APP, E_SEND, E_ANDALSO, E_ORELSE, E_IF, E_WHILE, E_FN, E_CASE, E_LET, E_SEQ, E_TUPLE,
    E_LIST, E_DEREF, E_NEG,
    C_CLAUSE, D_VAL, D_FUN,
    P_VAR, P_WILD, P_LIT, P_UNIT, P_NIL, P_CONS, P_TUPLE, P_CON
};

typedef struct Node Node;
struct Node { int k, line, n; i64 i; Sym *sym; V v; Node *a, *b, *c, **xs; Class *cls; };

typedef struct { Node **a; int n, cap; } Vec;
static void vpush(Vec *v, Node *x) {
    if (v->n == v->cap) {
        int nc = v->cap ? v->cap * 2 : 4;
        Node **na = alloc(sizeof(Node *) * (unsigned long)nc);
        if (v->n) mcopy(na, v->a, sizeof(Node *) * (unsigned long)v->n);
        v->a = na; v->cap = nc;
    }
    v->a[v->n++] = x;
}

static Node *mk(int k, int line) { Node *x = alloc(sizeof *x); x->k = k; x->line = line; return x; }

static Node *parse_exp(void);
static Node *parse_dec(void);
static Node *parse_atexp(void);
static Node *parse_pat(void);
static Node *parse_apat(void);

static int starts_atexp(void) {
    switch (tok.t) {
    case T_INT: case T_STR: case T_CHAR: case T_SEL: case T_LP: case T_LB: return 1;
    case T_ID:
        if (tok.sym->reserved) return tok.sym == S_let || tok.sym == S_self || tok.sym == S_super
                                    || tok.sym == S_true || tok.sym == S_false || tok.sym == S_ref;
        return !tok.sym->infix;
    case T_OP: return (tok.sym == S_bang || tok.sym == S_tilde) && !tok.sym->infix;
    }
    return 0;
}

static Node *parse_atexp(void) {
    int line = tok.line;
    Node *e;
    switch (tok.t) {
    case T_INT: e = mk(E_INT, line); e->i = tok.i; lex(); return e;
    case T_STR: e = mk(E_STR, line); e->v = tok.v; lex(); return e;
    case T_CHAR: e = mk(E_CHAR, line); e->v = tok.v; lex(); return e;
    case T_SEL: e = mk(E_SEL, line); e->sym = tok.sym; lex(); return e;
    case T_OP:
        if (accept(S_bang)) { e = mk(E_DEREF, line); e->a = parse_atexp(); return e; }
        if (accept(S_tilde)) { e = mk(E_NEG, line); e->a = parse_atexp(); return e; }
        break;
    case T_ID:
        if (accept(S_self)) return mk(E_SELF, line);
        if (accept(S_super)) return mk(E_SUPER, line);
        if (accept(S_true)) return mk(E_TRUE, line);
        if (accept(S_false)) return mk(E_FALSE, line);
        if (accept(S_ref)) { e = mk(E_STR, line); e->v = VP(cls_Ref); return e; }   /* ref x is Ref x */
        if (accept(S_let)) {
            e = mk(E_LET, line);
            Vec ds = {0}, body = {0};
            while (is_word(S_val) || is_word(S_fun)) {
                vpush(&ds, parse_dec());
                accept_t(T_SEMI);
            }
            expect(S_in);
            vpush(&body, parse_exp());
            while (accept_t(T_SEMI)) vpush(&body, parse_exp());
            expect(S_end);
            e->xs = ds.a; e->n = ds.n;
            if (body.n == 1) e->a = body.a[0];
            else { e->a = mk(E_SEQ, line); e->a->xs = body.a; e->a->n = body.n; }
            return e;
        }
        if (tok.sym->reserved) break;
        e = mk(E_VAR, line); e->sym = tok.sym; lex(); return e;
    case T_LP: {
        lex();
        if (accept_t(T_RP)) return mk(E_UNIT, line);
        Vec xs = {0};
        vpush(&xs, parse_exp());
        if (tok.t == T_COMMA) {
            while (accept_t(T_COMMA)) vpush(&xs, parse_exp());
            expect_t(T_RP, ")");
            e = mk(E_TUPLE, line); e->xs = xs.a; e->n = xs.n; return e;
        }
        if (tok.t == T_SEMI) {
            while (accept_t(T_SEMI)) vpush(&xs, parse_exp());
            expect_t(T_RP, ")");
            e = mk(E_SEQ, line); e->xs = xs.a; e->n = xs.n; return e;
        }
        expect_t(T_RP, ")");
        return xs.a[0];
    }
    case T_LB: {
        lex();
        if (accept_t(T_RB)) return mk(E_NIL, line);
        Vec xs = {0};
        vpush(&xs, parse_exp());
        while (accept_t(T_COMMA)) vpush(&xs, parse_exp());
        expect_t(T_RB, "]");
        e = mk(E_LIST, line); e->xs = xs.a; e->n = xs.n; return e;
    }
    }
    synerr("expected an expression");
}

static Node *parse_app(void) {
    int line = tok.line;
    Node *h = parse_atexp();
    if (!starts_atexp()) return h;
    Vec xs = {0};
    while (starts_atexp()) vpush(&xs, parse_atexp());
    Node *e = mk(E_APP, line);
    e->a = h; e->xs = xs.a; e->n = xs.n;
    return e;
}

/* An operand of an infix operator. SML wants `x := (fn ...)`; we allow `x := fn ...`. */
static Node *parse_operand(void) {
    if (is_word(S_fn) || is_word(S_if) || is_word(S_case) || is_word(S_while)) return parse_exp();
    return parse_app();
}

static Node *parse_inf(int minprec) {
    Node *l = parse_operand();
    while ((tok.t == T_ID || tok.t == T_OP) && tok.sym->infix && tok.sym->infix - 1 >= minprec) {
        Sym *op = tok.sym; int line = tok.line, p = op->infix - 1;
        lex();
        Node *r = parse_inf(op->rassoc ? p : p + 1);
        Node *e = mk(E_SEND, line);
        /* An alphanumeric operator sends a keyword message: `a div b` is #div:. */
        e->sym = op;
        if (is_alpha(op->s[0])) {
            char b[256]; int n = op->len;
            if (n > 250) synerr("operator name too long");
            mcopy(b, op->s, (unsigned long)n); b[n++] = ':';
            e->sym = intern_n(b, n);
        }
        e->a = l; e->b = r;
        l = e;
    }
    return l;
}

static Node *parse_andalso(void) {
    Node *l = parse_inf(0);
    while (is_word(S_andalso)) { int line = tok.line; lex(); Node *e = mk(E_ANDALSO, line); e->a = l; e->b = parse_inf(0); l = e; }
    return l;
}
static Node *parse_orelse(void) {
    Node *l = parse_andalso();
    while (is_word(S_orelse)) { int line = tok.line; lex(); Node *e = mk(E_ORELSE, line); e->a = l; e->b = parse_andalso(); l = e; }
    return l;
}

/* pat => exp | pat => exp ... */
static Node *parse_match(int k, int line) {
    Node *e = mk(k, line);
    Vec cs = {0};
    do {
        Node *c = mk(C_CLAUSE, tok.line);
        c->xs = alloc(sizeof(Node *)); c->xs[0] = parse_pat(); c->n = 1;
        expect(S_darrow);
        c->a = parse_exp();
        vpush(&cs, c);
    } while (accept(S_bar));
    e->xs = cs.a; e->n = cs.n;
    return e;
}

static Node *parse_exp(void) {
    int line = tok.line;
    if (accept(S_fn)) return parse_match(E_FN, line);
    if (accept(S_case)) {
        Node *s = parse_exp();
        expect(S_of);
        Node *e = parse_match(E_CASE, line);
        e->a = s;
        return e;
    }
    if (accept(S_if)) {
        Node *e = mk(E_IF, line);
        e->a = parse_exp(); expect(S_then);
        e->b = parse_exp(); expect(S_else);
        e->c = parse_exp();
        return e;
    }
    if (accept(S_while)) {
        Node *e = mk(E_WHILE, line);
        e->a = parse_exp(); expect(S_do);
        e->b = parse_exp();
        return e;
    }
    return parse_orelse();
}

/* ------------------------------------------------------------ patterns */

static Class *class_named(Sym *s) {
    return s->bound && is_class(s->global) ? (Class *)P(s->global) : 0;
}

static Node *pcon(Class *k, int line) {
    Node *p = mk(P_CON, line);
    p->cls = k; p->n = k->nparams;
    p->xs = alloc(sizeof(Node *) * (unsigned long)(k->nparams + 1));
    for (int i = 0; i < k->nparams; i++) p->xs[i] = parse_apat();
    return p;
}

static Node *parse_apat(void) {
    int line = tok.line;
    Node *p;
    switch (tok.t) {
    case T_INT: p = mk(P_LIT, line); p->v = MKI(tok.i); lex(); return p;
    case T_STR: case T_CHAR: p = mk(P_LIT, line); p->v = tok.v; lex(); return p;
    case T_ID:
        if (accept(S_true)) { p = mk(P_LIT, line); p->v = TRUEV; return p; }
        if (accept(S_false)) { p = mk(P_LIT, line); p->v = FALSEV; return p; }
        if (accept(S_wild)) return mk(P_WILD, line);
        if (tok.sym->reserved) break;
        {
            Class *k = class_named(tok.sym);
            if (k && k->inst == I_USER) {
                if (k->nparams) synerr("a constructor pattern with arguments needs parentheses: (Light id)");
                lex(); return pcon(k, line);
            }
        }
        p = mk(P_VAR, line); p->sym = tok.sym; lex(); return p;
    case T_LP: {
        lex();
        if (accept_t(T_RP)) return mk(P_UNIT, line);
        Vec xs = {0};
        vpush(&xs, parse_pat());
        while (accept_t(T_COMMA)) vpush(&xs, parse_pat());
        expect_t(T_RP, ")");
        if (xs.n == 1) return xs.a[0];
        p = mk(P_TUPLE, line); p->xs = xs.a; p->n = xs.n; return p;
    }
    case T_LB: {
        lex();
        Vec xs = {0};
        if (tok.t != T_RB) {
            vpush(&xs, parse_pat());
            while (accept_t(T_COMMA)) vpush(&xs, parse_pat());
        }
        expect_t(T_RB, "]");
        p = mk(P_NIL, line);
        for (int i = xs.n - 1; i >= 0; i--) { Node *c = mk(P_CONS, line); c->a = xs.a[i]; c->b = p; p = c; }
        return p;
    }
    }
    synerr("expected a pattern");
}

static Node *parse_pat(void) {
    int line = tok.line;
    Node *p;
    Class *k = tok.t == T_ID && !tok.sym->reserved ? class_named(tok.sym) : 0;
    if (k && k->inst == I_USER && k->nparams) { lex(); p = pcon(k, line); }
    else p = parse_apat();
    if (accept(S_cons)) { Node *c = mk(P_CONS, line); c->a = p; c->b = parse_pat(); return c; }
    return p;
}

/* val pat = exp | fun f apat ... = exp | f apat ... = exp */
static Node *parse_dec(void) {
    int line = tok.line;
    if (accept(S_val)) {
        Node *d = mk(D_VAL, line);
        d->a = parse_pat();
        expect(S_eq);
        d->b = parse_exp();
        return d;
    }
    expect(S_fun);
    Node *d = mk(D_FUN, line);
    d->sym = expect_id();
    Vec cs = {0};
    for (;;) {
        Node *c = mk(C_CLAUSE, tok.line);
        Vec ps = {0};
        while (!is_word(S_eq)) vpush(&ps, parse_apat());
        if (!ps.n) synerr("a fun needs at least one parameter: fun f () = ...");
        if (cs.n && ps.n != cs.a[0]->n) synerr("every clause of a fun needs the same number of parameters");
        expect(S_eq);
        c->xs = ps.a; c->n = ps.n; c->a = parse_exp();
        vpush(&cs, c);
        if (!accept(S_bar)) break;
        if (tok.t != T_ID || tok.sym != d->sym) synerr("each clause of a fun starts with its name");
        lex();
    }
    d->xs = cs.a; d->n = cs.n;
    return d;
}

/* ------------------------------------------------------------ compiler */

enum {
    OP_CONST, OP_UNIT, OP_TRUE, OP_FALSE, OP_NIL, OP_LOCAL, OP_SETLOCAL, OP_FREE, OP_SELFCLOS,
    OP_GLOBAL, OP_FIELD, OP_SETFIELD, OP_POP, OP_SWAP, OP_SEND, OP_TSEND, OP_SUPER,
    OP_CALL, OP_TCALL, OP_SUPERINIT, OP_JUMP, OP_JUMPF, OP_JUMPT, OP_CLOSURE, OP_ARRAY, OP_ISKIND,
    OP_RETURN, OP_MATCHFAIL
};

static const char *load_file;
static int load_user;

static Code *newcode(void) {
    Code *c = alloc(sizeof *c);
    c->file = load_file; c->user = load_user;
    return c;
}

static int emit(Code *c, int x) {
    if (c->n == c->cap) {
        int nc = c->cap ? c->cap * 2 : 32;
        int *o = alloc(sizeof(int) * (unsigned long)nc), *l = alloc(sizeof(int) * (unsigned long)nc);
        if (c->n) { mcopy(o, c->ops, sizeof(int) * (unsigned long)c->n); mcopy(l, c->lines, sizeof(int) * (unsigned long)c->n); }
        c->ops = o; c->lines = l; c->cap = nc;
    }
    c->ops[c->n] = x; c->lines[c->n] = cur_line;
    return c->n++;
}
static void emit2(Code *c, int a, int b) { emit(c, a); emit(c, b); }

static int kadd(Code *c, V v) {
    for (int i = 0; i < c->nk; i++) if (c->k[i] == v) return i;
    if (c->nk == c->kcap) {
        int nc = c->kcap ? c->kcap * 2 : 8;
        V *k = alloc(sizeof(V) * (unsigned long)nc);
        if (c->nk) mcopy(k, c->k, sizeof(V) * (unsigned long)c->nk);
        c->k = k; c->kcap = nc;
    }
    c->k[c->nk] = v;
    return c->nk++;
}

/* A function being compiled: its locals, and the variables it captures from
 * enclosing functions. Values are immutable (as in SML), so a closure copies
 * what it captures. Mutable state lives in Refs. */
#define MAXNAMES 256
typedef struct Fn {
    struct Fn *up;
    Code *c;
    Class *cls;              /* inside a class: fields are visible */
    Sym *selfname;           /* a local fun refers to itself by name */
    Sym *names[MAXNAMES]; int slots[MAXNAMES]; int nn, nslots;
    Sym *fs[MAXNAMES]; int fk[MAXNAMES], fi[MAXNAMES]; int nfree;
} Fn;

enum { L_NONE, L_LOCAL, L_FREE, L_SELFCLOS };

static Fn *newfn(Fn *up, Class *cls) {
    Fn *f = alloc(sizeof *f);
    f->up = up; f->cls = cls; f->c = newcode();
    return f;
}
static int newslot(Fn *f) {
    if (f->nslots == 60000) die("too many local variables");
    return f->nslots++;
}
static void bind(Fn *f, Sym *s, int slot) {
    if (f->nn == MAXNAMES) die("too many names in scope");
    f->names[f->nn] = s; f->slots[f->nn++] = slot;
}

static int lookup_var(Fn *f, Sym *s, int *idx) {
    for (int i = f->nn - 1; i >= 0; i--) if (f->names[i] == s) { *idx = f->slots[i]; return L_LOCAL; }
    if (s == f->selfname) return L_SELFCLOS;
    for (int i = 0; i < f->nfree; i++) if (f->fs[i] == s) { *idx = i; return L_FREE; }
    if (!f->up) return L_NONE;
    int j, k = lookup_var(f->up, s, &j);
    if (k == L_NONE) return L_NONE;
    if (f->nfree == MAXNAMES) die("too many captured variables");
    f->fs[f->nfree] = s; f->fk[f->nfree] = k; f->fi[f->nfree] = j;
    *idx = f->nfree++;
    return L_FREE;
}

static void emit_load(Fn *f, int k, int i) {
    if (k == L_LOCAL) emit2(f->c, OP_LOCAL, i);
    else if (k == L_FREE) emit2(f->c, OP_FREE, i);
    else emit(f->c, OP_SELFCLOS);
}

static int field_index(Class *k, Sym *s) {
    if (!k) return -1;
    for (int i = k->nfields - 1; i >= 0; i--) if (k->fields[i] == s) return i;
    return -1;
}

static void cself(Fn *f) {
    int i, k = lookup_var(f, S_self, &i);
    if (!k) die("self is only meaningful inside a class");
    emit_load(f, k, i);
}

static void cvar(Fn *f, Sym *s) {
    int i, k = lookup_var(f, s, &i), fi;
    if (k) emit_load(f, k, i);
    else if ((fi = field_index(f->cls, s)) >= 0) { cself(f); emit2(f->c, OP_FIELD, fi); }
    else emit2(f->c, OP_GLOBAL, kadd(f->c, VP(s)));
}

static void csend(Fn *f, Sym *s, int argc, int tail, int super) {
    Code *c = f->c;
    if (super) {
        if (!f->cls || !f->cls->super) die("super is only meaningful inside a class");
        emit(c, OP_SUPER); emit(c, kadd(c, VP(s))); emit(c, argc); emit(c, kadd(c, VP(f->cls)));
        return;
    }
    emit(c, tail ? OP_TSEND : OP_SEND); emit(c, kadd(c, VP(s))); emit(c, argc);
}

static int jump(Code *c, int op) { emit(c, op); return emit(c, -1); }
static void patch(Code *c, int at) { c->ops[at] = c->n; }

typedef struct { int *a; int n, cap; } Ints;
static void ipush(Ints *v, int x) {
    if (v->n == v->cap) {
        int nc = v->cap ? v->cap * 2 : 8;
        int *na = alloc(sizeof(int) * (unsigned long)nc);
        if (v->n) mcopy(na, v->a, sizeof(int) * (unsigned long)v->n);
        v->a = na; v->cap = nc;
    }
    v->a[v->n++] = x;
}
static void patch_all(Code *c, Ints *v) { for (int i = 0; i < v->n; i++) patch(c, v->a[i]); v->n = 0; }

static void cexp(Fn *f, Node *e, int tail);

/* Match the value in local `slot` against p, binding its variables. Every
 * test is a message: literals are compared with #=, list patterns ask
 * #isEmpty, #head and #tail, tuples ask #at:. */
static void cpat(Fn *f, Node *p, int slot, Ints *fails) {
    Code *c = f->c;
    cur_line = p->line;
    switch (p->k) {
    case P_VAR: bind(f, p->sym, slot); return;
    case P_WILD: return;
    case P_UNIT:
        emit2(c, OP_LOCAL, slot); emit2(c, OP_ISKIND, kadd(c, VP(cls_Unit)));
        ipush(fails, jump(c, OP_JUMPF));
        return;
    case P_LIT:
        emit2(c, OP_LOCAL, slot); emit2(c, OP_CONST, kadd(c, p->v));
        csend(f, S_eq, 1, 0, 0);
        ipush(fails, jump(c, OP_JUMPF));
        return;
    case P_NIL:
        emit2(c, OP_LOCAL, slot); csend(f, S_isEmpty, 0, 0, 0);
        ipush(fails, jump(c, OP_JUMPF));
        return;
    case P_CONS: {
        emit2(c, OP_LOCAL, slot); csend(f, S_isEmpty, 0, 0, 0);
        ipush(fails, jump(c, OP_JUMPT));
        int h = newslot(f), t = newslot(f);
        emit2(c, OP_LOCAL, slot); csend(f, S_head, 0, 0, 0); emit2(c, OP_SETLOCAL, h);
        emit2(c, OP_LOCAL, slot); csend(f, S_tail, 0, 0, 0); emit2(c, OP_SETLOCAL, t);
        cpat(f, p->a, h, fails);
        cpat(f, p->b, t, fails);
        return;
    }
    case P_TUPLE:
        for (int i = 0; i < p->n; i++) {
            int s = newslot(f);
            emit2(c, OP_LOCAL, slot); emit2(c, OP_CONST, kadd(c, MKI(i + 1)));
            csend(f, S_at_, 1, 0, 0); emit2(c, OP_SETLOCAL, s);
            cpat(f, p->xs[i], s, fails);
        }
        return;
    case P_CON:
        emit2(c, OP_LOCAL, slot); emit2(c, OP_ISKIND, kadd(c, VP(p->cls)));
        ipush(fails, jump(c, OP_JUMPF));
        for (int i = 0; i < p->n; i++) {
            int s = newslot(f);
            emit2(c, OP_LOCAL, slot); emit2(c, OP_FIELD, p->cls->pbase + i); emit2(c, OP_SETLOCAL, s);
            cpat(f, p->xs[i], s, fails);
        }
        return;
    }
    die("bad pattern");
}

static void finish(Fn *f) { if (f->c->nlocals < f->nslots) f->c->nlocals = f->nslots; }

/* A function of nparams parameters, from clauses `p1 ... pn => body`. */
static Fn *cfun(Fn *up, Node **cs, int nc, Sym *selfname, Sym *name) {
    Fn *g = newfn(up, up ? up->cls : 0);
    g->selfname = selfname;
    g->c->name = name;
    int np = cs[0]->n;
    g->nslots = np; g->c->nparams = np;
    for (int j = 0; j < nc; j++) {
        Ints fails = {0};
        int save = g->nn;
        for (int i = 0; i < np; i++) cpat(g, cs[j]->xs[i], i, &fails);
        cexp(g, cs[j]->a, 1);
        emit(g->c, OP_RETURN);
        patch_all(g->c, &fails);
        g->nn = save;
    }
    cur_line = cs[nc - 1]->line;
    emit(g->c, OP_MATCHFAIL);
    finish(g);
    return g;
}

static void cclosure(Fn *f, Fn *g) {
    for (int i = 0; i < g->nfree; i++) emit_load(f, g->fk[i], g->fi[i]);
    emit(f->c, OP_CLOSURE); emit(f->c, kadd(f->c, VP(g->c))); emit(f->c, g->nfree);
}

static void cdec(Fn *f, Node *d) {
    Code *c = f->c;
    cur_line = d->line;
    if (d->k == D_VAL) {
        cexp(f, d->b, 0);
        int s = newslot(f);
        emit2(c, OP_SETLOCAL, s);
        Ints fails = {0};
        cpat(f, d->a, s, &fails);
        if (fails.n) {
            int ok = jump(c, OP_JUMP);
            patch_all(c, &fails);
            cur_line = d->line;
            emit(c, OP_MATCHFAIL);
            patch(c, ok);
        }
        return;
    }
    Fn *g = cfun(f, d->xs, d->n, d->sym, d->sym);
    cclosure(f, g);
    int s = newslot(f);
    emit2(c, OP_SETLOCAL, s);
    bind(f, d->sym, s);
}

static void cexp(Fn *f, Node *e, int tail) {
    Code *c = f->c;
    cur_line = e->line;
    switch (e->k) {
    case E_INT: emit2(c, OP_CONST, kadd(c, MKI(e->i))); return;
    case E_STR: case E_CHAR: emit2(c, OP_CONST, kadd(c, e->v)); return;
    case E_UNIT: emit(c, OP_UNIT); return;
    case E_TRUE: emit(c, OP_TRUE); return;
    case E_FALSE: emit(c, OP_FALSE); return;
    case E_NIL: emit(c, OP_NIL); return;
    case E_VAR: cvar(f, e->sym); return;
    case E_SEL: emit2(c, OP_CONST, kadd(c, VP(e->sym))); return;
    case E_SELF: cself(f); return;
    case E_SUPER: die("super can only receive a message: #foo super");
    case E_APP: {
        Node *h = e->a;
        if (h->k == E_SEL && e->n >= h->sym->arity + 1) {
            /* A selector applied to its receiver and arguments is a send. */
            int k = h->sym->arity + 1, sup = e->xs[0]->k == E_SUPER;
            if (sup) cself(f); else cexp(f, e->xs[0], 0);
            for (int i = 1; i < k; i++) cexp(f, e->xs[i], 0);
            cur_line = e->line;
            csend(f, h->sym, k - 1, tail && e->n == k, sup);
            if (e->n > k) {
                for (int i = k; i < e->n; i++) cexp(f, e->xs[i], 0);
                cur_line = e->line;
                emit2(c, tail ? OP_TCALL : OP_CALL, e->n - k);
            }
            return;
        }
        cexp(f, h, 0);
        for (int i = 0; i < e->n; i++) cexp(f, e->xs[i], 0);
        cur_line = e->line;
        emit2(c, tail ? OP_TCALL : OP_CALL, e->n);
        return;
    }
    case E_SEND: {
        int sup = e->a->k == E_SUPER;
        if (sup) cself(f); else cexp(f, e->a, 0);
        cexp(f, e->b, 0);
        cur_line = e->line;
        csend(f, e->sym, 1, tail, sup);
        return;
    }
    case E_DEREF: cexp(f, e->a, 0); cur_line = e->line; csend(f, S_value, 0, tail, 0); return;
    case E_NEG: cexp(f, e->a, 0); cur_line = e->line; csend(f, S_negated, 0, tail, 0); return;
    case E_IF: {
        cexp(f, e->a, 0);
        int j1 = jump(c, OP_JUMPF);
        cexp(f, e->b, tail);
        int j2 = jump(c, OP_JUMP);
        patch(c, j1);
        cexp(f, e->c, tail);
        patch(c, j2);
        return;
    }
    case E_ANDALSO: case E_ORELSE: {
        cexp(f, e->a, 0);
        int j1 = jump(c, e->k == E_ANDALSO ? OP_JUMPF : OP_JUMPT);
        cexp(f, e->b, tail);
        int j2 = jump(c, OP_JUMP);
        patch(c, j1);
        emit(c, e->k == E_ANDALSO ? OP_FALSE : OP_TRUE);
        patch(c, j2);
        return;
    }
    case E_WHILE: {
        int top = c->n;
        cexp(f, e->a, 0);
        int j = jump(c, OP_JUMPF);
        cexp(f, e->b, 0);
        emit(c, OP_POP);
        emit2(c, OP_JUMP, top);
        patch(c, j);
        emit(c, OP_UNIT);
        return;
    }
    case E_FN: cclosure(f, cfun(f, e->xs, e->n, 0, 0)); return;
    case E_CASE: {
        cexp(f, e->a, 0);
        int s = newslot(f);
        emit2(c, OP_SETLOCAL, s);
        Ints ends = {0};
        for (int j = 0; j < e->n; j++) {
            Ints fails = {0};
            int save = f->nn;
            cpat(f, e->xs[j]->xs[0], s, &fails);
            cexp(f, e->xs[j]->a, tail);
            ipush(&ends, jump(c, OP_JUMP));
            patch_all(c, &fails);
            f->nn = save;
        }
        cur_line = e->line;
        emit(c, OP_MATCHFAIL);
        patch_all(c, &ends);
        return;
    }
    case E_LET: {
        int save = f->nn;
        for (int i = 0; i < e->n; i++) cdec(f, e->xs[i]);
        cexp(f, e->a, tail);
        f->nn = save;
        return;
    }
    case E_SEQ:
        for (int i = 0; i < e->n; i++) {
            cexp(f, e->xs[i], tail && i == e->n - 1);
            if (i < e->n - 1) emit(c, OP_POP);
        }
        return;
    case E_TUPLE:
        for (int i = 0; i < e->n; i++) cexp(f, e->xs[i], 0);
        emit2(c, OP_ARRAY, e->n);
        return;
    case E_LIST:
        /* [a, b] is a :: (b :: []): each element is sent #:: */
        emit(c, OP_NIL);
        for (int i = e->n - 1; i >= 0; i--) {
            cexp(f, e->xs[i], 0);
            emit(c, OP_SWAP);
            csend(f, S_cons, 1, 0, 0);
        }
        return;
    }
    die("bad expression");
}

/* ------------------------------------------------------------ the machine */

typedef struct { Code *c; int pc, at, ret, base, extra; V clos; } Frame;

#define STK (1 << 20)
#define NFR (1 << 18)
static V S[STK];
static int sp;
static Frame FR[NFR];
static int fp;
static int vm_on;

static void locate(void) {
    if (!vm_on || !fp) return;
    for (int i = fp - 1; i >= 0; i--) if (FR[i].c->user) {
        cur_file = FR[i].c->file; cur_line = FR[i].c->lines[FR[i].at]; return;
    }
    cur_file = FR[fp - 1].c->file; cur_line = FR[fp - 1].c->lines[FR[fp - 1].at];
}

/* Start running `c`, whose result goes to S[ret]. Its parameters are already
 * on the stack, from S[base]. In tail position (and with nothing waiting for
 * the result) the new frame replaces the caller's. */
static void enter(Code *c, V clos, int ret, int base, int extra, int tail) {
    if (tail && !extra) {
        Frame *cur = &FR[fp - 1];
        int d = ret - cur->ret;
        if (d > 0) {
            mcopy(&S[cur->ret], &S[ret], sizeof(V) * (unsigned long)(sp - ret));
            sp -= d; ret -= d; base -= d;
        }
        cur->c = c; cur->pc = 0; cur->at = 0; cur->ret = ret; cur->base = base; cur->clos = clos;
    } else {
        if (fp == NFR) die("stack overflow (too much recursion)");
        Frame *f = &FR[fp++];
        f->c = c; f->pc = 0; f->at = 0; f->ret = ret; f->base = base; f->extra = extra; f->clos = clos;
    }
    if (base + c->nlocals + 1024 > STK) die("stack overflow (too much recursion)");
    while (sp < base + c->nlocals) S[sp++] = UNITV;
}

static V tmp[256];

/* Calling with more arguments than the callee takes: move the extra ones
 * below the head (and below any extras already waiting), to be applied to
 * the result. Returns the head's new position. */
static int overapply(int hp, int n, int want, int *extra) {
    int m = n - want;
    if (m > 256) die("too many arguments");
    mcopy(tmp, &S[sp - m], sizeof(V) * (unsigned long)m);
    int lo = hp - *extra;
    mcopy(&S[lo + m], &S[lo], sizeof(V) * (unsigned long)(sp - m - lo));
    mcopy(&S[lo], tmp, sizeof(V) * (unsigned long)m);
    *extra += m;
    return hp + m;
}

static void run(Code *top) {
    int fp0 = fp;
    Frame *fr; Code *c; int *ops; int pc;
    Sym *sel = 0; int argc = 0, n = 0, extra = 0, tail = 0, hp = 0;
    Method *m; V recv;

    S[sp++] = UNITV;
    enter(top, 0, sp - 1, sp, 0, 0);
#define LOAD() (fr = &FR[fp - 1], c = fr->c, ops = c->ops, pc = fr->pc)
#define SAVE() (fr->pc = pc)
    LOAD();
    vm_on = 1;

    for (;;) {
        fr->at = pc;
        switch (ops[pc++]) {
        case OP_CONST: S[sp++] = c->k[ops[pc++]]; break;
        case OP_UNIT: S[sp++] = UNITV; break;
        case OP_TRUE: S[sp++] = TRUEV; break;
        case OP_FALSE: S[sp++] = FALSEV; break;
        case OP_NIL:
            if (!nil_v) die("[] is used before the prelude defines Nil");
            S[sp++] = nil_v; break;
        case OP_LOCAL: S[sp++] = S[fr->base + ops[pc++]]; break;
        case OP_SETLOCAL: S[fr->base + ops[pc++]] = S[--sp]; break;
        case OP_FREE: S[sp++] = SLOTS(fr->clos)[1 + ops[pc++]]; break;
        case OP_SELFCLOS: S[sp++] = fr->clos; break;
        case OP_GLOBAL: {
            Sym *s = (Sym *)P(c->k[ops[pc++]]);
            if (!s->bound) { err_begin(); es("unbound variable "); es(s->s); err_end(); }
            S[sp++] = s->global;
            break;
        }
        case OP_FIELD: S[sp - 1] = SLOTS(S[sp - 1])[ops[pc++]]; break;
        case OP_SETFIELD: SLOTS(S[sp - 2])[ops[pc++]] = S[sp - 1]; sp -= 2; break;
        case OP_POP: sp--; break;
        case OP_SWAP: { V t = S[sp - 1]; S[sp - 1] = S[sp - 2]; S[sp - 2] = t; break; }
        case OP_SEND: case OP_TSEND:
            tail = ops[pc - 1] == OP_TSEND;
            sel = (Sym *)P(c->k[ops[pc]]); argc = ops[pc + 1]; pc += 2;
            extra = 0;
            goto send;
        case OP_SUPER: {
            sel = (Sym *)P(c->k[ops[pc]]); argc = ops[pc + 1];
            Class *k = (Class *)P(c->k[ops[pc + 2]]);
            pc += 3;
            extra = 0; tail = 0;
            recv = S[sp - argc - 1];
            m = lookup(k->super, sel);
            if (!m) { err_begin(); es("super of "); es(k->name->s); es(" does not understand #"); es(sel->s); err_end(); }
            goto invoke;
        }
        case OP_CALL: case OP_TCALL:
            tail = ops[pc - 1] == OP_TCALL;
            n = ops[pc++];
            extra = 0;
            goto call;
        case OP_SUPERINIT: {
            Class *k = (Class *)P(c->k[ops[pc]]);
            int a = ops[pc + 1];
            pc += 2;
            SAVE();
            enter(k->init, 0, sp - a - 1, sp - a - 1, 0, 0);
            LOAD();
            break;
        }
        case OP_JUMP: pc = ops[pc]; break;
        case OP_JUMPF: case OP_JUMPT: {
            V v = S[sp - 1];
            if (v == TRUEV || v == FALSEV) {
                sp--;
                if ((v == TRUEV) == (ops[pc - 1] == OP_JUMPT)) pc = ops[pc]; else pc++;
                break;
            }
            /* Not a Boolean: ask it #mustBeBoolean, then test the answer. */
            pc = fr->at;
            sel = S_mustBool; argc = 0; extra = 0; tail = 0;
            goto send;
        }
        case OP_CLOSURE: {
            Code *bc = (Code *)P(c->k[ops[pc]]);
            int nf = ops[pc + 1];
            pc += 2;
            Obj *b = new_obj(cls_Block, (u32)nf + 1);
            SLOTS(b)[0] = VP(bc);
            mcopy(&SLOTS(b)[1], &S[sp - nf], sizeof(V) * (unsigned long)nf);
            sp -= nf;
            S[sp++] = VP(b);
            break;
        }
        case OP_ARRAY: {
            int k = ops[pc++];
            Obj *a = new_obj(cls_Array, (u32)k);
            mcopy(SLOTS(a), &S[sp - k], sizeof(V) * (unsigned long)k);
            sp -= k;
            S[sp++] = VP(a);
            break;
        }
        case OP_ISKIND: S[sp - 1] = is_kind(S[sp - 1], (Class *)P(c->k[ops[pc++]])) ? TRUEV : FALSEV; break;
        case OP_RETURN: {
            V r = S[sp - 1];
            Frame *f = &FR[--fp];
            int ret = f->ret;
            extra = f->extra;
            S[ret] = r;
            sp = ret + 1;
            if (fp == fp0) { sp = ret; vm_on = 0; return; }
            LOAD();
            hp = ret;
            goto deliver;
        }
        case OP_MATCHFAIL: die("no pattern matched");
        default: die("bad opcode");
        }
        continue;

    /* The result is in S[hp]. If arguments are waiting for it, apply it. */
    deliver:
        if (extra) {
            V r = S[hp];
            mcopy(&S[hp - extra + 1], &S[hp - extra], sizeof(V) * (unsigned long)extra);
            S[hp - extra] = r;
            n = extra; extra = 0; tail = 0;
            goto call;
        }
        continue;

    /* Send `sel` to S[sp-argc-1] with the argc arguments above it. */
    send:
        recv = S[sp - argc - 1];
        m = lookup(class_of(recv), sel);
        if (!m) {
            if (sel == S_dnu) { err_begin(); edesc(recv); es(" does not understand #doesNotUnderstand:"); err_end(); }
            Obj *args = new_obj(cls_Array, (u32)argc);
            mcopy(SLOTS(args), &S[sp - argc], sizeof(V) * (unsigned long)argc);
            Obj *msg = new_obj(cls_Message, 2);
            SLOTS(msg)[0] = VP(sel); SLOTS(msg)[1] = VP(args);
            sp -= argc;
            S[sp++] = VP(msg);
            sel = S_dnu; argc = 1;
            goto send;
        }
    invoke:
        if (m->code) {
            int ret = sp - argc - 1;
            SAVE();
            enter(m->code, 0, ret, ret, extra, tail);
            LOAD();
            continue;
        }
        switch (m->prim) {
        case -1:   /* a field reader */
            S[sp - 1] = SLOTS(recv)[m->field];
            hp = sp - 1;
            goto deliver;
        case P_CLS_VALUE: case P_SYM_VALUE: case P_BLK_VALUE:
            n = argc;
            goto call;
        case P_BLK_VALUE0:
            S[sp++] = UNITV;
            n = 1;
            goto call;
        case P_OBJ_PERFORM: {
            V s = S[sp - 2], a = S[sp - 1];
            if (!is_sym(s)) { err_begin(); es("perform: expects a Symbol, got "); edesc(s); err_end(); }
            if (!IS_PTR(a) || P(a)->cls != cls_Array) { err_begin(); es("withArguments: expects an Array, got "); edesc(a); err_end(); }
            sel = (Sym *)P(s);
            argc = (int)P(a)->n;
            if (argc != sel->arity) { err_begin(); es("#"); es(sel->s); es(" takes "); ei(sel->arity); es(" arguments, not "); ei(argc); err_end(); }
            sp -= 2;
            mcopy(&S[sp], SLOTS(a), sizeof(V) * (unsigned long)argc);
            sp += argc;
            goto send;
        }
        default: {
            V r = prim(m->prim, &S[sp - argc - 1], sel);
            sp -= argc;
            S[sp - 1] = r;
            hp = sp - 1;
            goto deliver;
        }
        }

    /* Apply S[sp-n-1] to the n arguments above it. */
    call:
        hp = sp - n - 1;
        {
            V h = S[hp];
            if (IS_PTR(h)) {
                Class *k = P(h)->cls;
                switch (k->rep) {
                case R_BLOCK: {
                    Code *bc = (Code *)P(SLOTS(h)[0]);
                    int want = bc->nparams;
                    if (n < want) goto partial;
                    if (n > want) { hp = overapply(hp, n, want, &extra); tail = 0; }
                    SAVE();
                    enter(bc, h, hp, hp + 1, extra, tail);
                    LOAD();
                    continue;
                }
                case R_PARTIAL: {
                    int pn = (int)P(h)->n - 1;
                    if (sp + pn + 1024 > STK) die("stack overflow");
                    mcopy(&S[hp + 1 + pn], &S[hp + 1], sizeof(V) * (unsigned long)n);
                    mcopy(&S[hp + 1], &SLOTS(h)[1], sizeof(V) * (unsigned long)pn);
                    S[hp] = SLOTS(h)[0];
                    sp += pn; n += pn;
                    goto call;
                }
                case R_SYM: {
                    Sym *s = (Sym *)P(h);
                    int want = s->arity + 1;
                    if (n < want) goto partial;
                    if (n > want) { hp = overapply(hp, n, want, &extra); n = want; tail = 0; }
                    mcopy(&S[hp], &S[hp + 1], sizeof(V) * (unsigned long)n);
                    sp--;
                    sel = s; argc = n - 1;
                    goto send;
                }
                case R_CLASS: {
                    Class *C = (Class *)P(h);
                    int want = C->nparams ? C->nparams : 1;
                    if (n < want) goto partial;
                    if (n > want) { hp = overapply(hp, n, want, &extra); n = want; }
                    if (C->inst == I_USER) {
                        Obj *o = new_obj(C, (u32)C->nfields);
                        if (C->simple) {
                            for (int i = 0; i < C->nparams; i++) SLOTS(o)[C->pbase + i] = S[hp + 1 + i];
                            S[hp] = VP(o); sp = hp + 1;
                            goto deliver;
                        }
                        S[hp] = VP(o);
                        if (!C->nparams) sp--;
                        SAVE();
                        enter(C->init, 0, hp, hp, extra, 0);
                        LOAD();
                        continue;
                    }
                    if (C->inst == I_ARRAY) {
                        V x = S[hp + 1];
                        if (!IS_INT(x) || INTV(x) < 0) { err_begin(); es("Array expects a size, got "); edesc(x); err_end(); }
                        if (INTV(x) > 100000000) die("Array too large");
                        S[hp] = VP(new_obj(cls_Array, (u32)INTV(x)));
                        sp = hp + 1;
                        goto deliver;
                    }
                    if (C->inst == I_REF) {
                        Obj *r = new_obj(cls_Ref, 1);
                        SLOTS(r)[0] = S[hp + 1];
                        S[hp] = VP(r); sp = hp + 1;
                        goto deliver;
                    }
                    err_begin(); es("can't make a new "); es(C->name->s); err_end();
                }
                }
            }
            /* Anything else is a function if it answers #value: */
            if (n > 1) { hp = overapply(hp, n, 1, &extra); n = 1; }
            sel = S_value_; argc = 1;
            if (extra) tail = 0;
            goto send;
        }

    partial: {
            Obj *p = new_obj(cls_Partial, (u32)n + 1);
            mcopy(SLOTS(p), &S[hp], sizeof(V) * (unsigned long)(n + 1));
            S[hp] = VP(p);
            sp = hp + 1;
            goto deliver;
        }
    }
}

/* ------------------------------------------------------------ declarations */

typedef struct { Sym *sel; Sym *ps[32]; int np; Node *body; int line; } MethodSrc;

static void parse_method(MethodSrc *ms) {
    ms->line = tok.line; ms->np = 0;
    if (tok.t == T_KW) {
        char b[512]; int n = 0;
        while (tok.t == T_KW) {
            if (n + tok.sym->len > 500 || ms->np == 32) synerr("selector too long");
            mcopy(b + n, tok.sym->s, (unsigned long)tok.sym->len); n += tok.sym->len;
            lex();
            ms->ps[ms->np++] = expect_id();
        }
        ms->sel = intern_n(b, n);
    } else if (tok.t == T_OP) {
        ms->sel = tok.sym; lex();
        ms->ps[ms->np++] = expect_id();
    } else ms->sel = expect_id();
    expect(S_eq);
    ms->body = parse_exp();
}

static void compile_method(Class *k, MethodSrc *ms) {
    Fn *g = newfn(0, k);
    g->c->name = ms->sel;
    bind(g, S_self, 0);
    for (int i = 0; i < ms->np; i++) bind(g, ms->ps[i], 1 + i);
    g->nslots = 1 + ms->np; g->c->nparams = 1 + ms->np;
    cexp(g, ms->body, 1);
    emit(g->c, OP_RETURN);
    finish(g);
    Method *m = alloc(sizeof *m);
    m->code = g->c;
    mdefine(k, ms->sel, m);
}

static void method_list(Class *k, MethodSrc **out, int *nout, Sym **vn, Node **ve, int *nv) {
    int cap = 16, n = 0;
    MethodSrc *ms = alloc(sizeof(MethodSrc) * (unsigned long)cap);
    while (!accept(S_end)) {
        if (vn && accept(S_val)) {
            if (*nv == 256) synerr("too many vals in a class");
            vn[*nv] = expect_id();
            expect(S_eq);
            ve[(*nv)++] = parse_exp();
        } else if (accept(S_method)) {
            if (n == cap) {
                MethodSrc *nm = alloc(sizeof(MethodSrc) * (unsigned long)cap * 2);
                mcopy(nm, ms, sizeof(MethodSrc) * (unsigned long)n);
                ms = nm; cap *= 2;
            }
            parse_method(&ms[n++]);
        } else {
            cur_line = tok.line; err_begin(); es(vn ? "expected val, method or end in class " : "expected method or end in extend ");
            es(k->name->s); err_end();
        }
    }
    *out = ms; *nout = n;
}

/* class Name p1 ... [: Super a1 ...] = (val x = e | method ... = e)* end */
static void class_decl(void) {
    int line = tok.line;
    Sym *name = expect_id();
    Sym *ps[64]; int np = 0;
    while (tok.t == T_ID && !tok.sym->reserved) {
        if (np == 64) synerr("too many class parameters");
        ps[np++] = tok.sym; lex();
    }
    Class *sup = cls_Object;
    Node *sargs[64]; int nsa = 0;
    if (accept(S_colon)) {
        Sym *sn = expect_id();
        sup = class_named(sn);
        if (!sup) { cur_line = line; err_begin(); es(sn->s); es(" is not a class"); err_end(); }
        if (sup->inst != I_USER) { cur_line = line; err_begin(); es("a class can't inherit from "); es(sn->s); err_end(); }
        while (starts_atexp()) { if (nsa == 64) synerr("too many arguments"); sargs[nsa++] = parse_atexp(); }
    }
    if (nsa != sup->nparams) {
        cur_line = line; err_begin(); es(sup->name->s); es(" takes "); ei(sup->nparams); es(" arguments, not "); ei(nsa); err_end();
    }
    expect(S_eq);
    Class *C = mkclass(name, sup, R_SLOTS, I_USER);
    C->nparams = np; C->pbase = sup->nfields;
    if (name == S_Nil && !load_user) nil_v = VP(new_obj(C, 0));   /* [] */

    Sym *vn[256]; Node *ve[256]; int nv = 0;
    MethodSrc *ms; int nm;
    method_list(C, &ms, &nm, vn, ve, &nv);

    C->nfields = sup->nfields + np + nv;
    C->fields = alloc(sizeof(Sym *) * (unsigned long)(C->nfields + 1));
    for (int i = 0; i < sup->nfields; i++) C->fields[i] = sup->fields[i];
    for (int i = 0; i < np; i++) C->fields[C->pbase + i] = ps[i];
    for (int i = 0; i < nv; i++) C->fields[C->pbase + np + i] = vn[i];
    /* Every field can be read with its name, like an SML record: #id light */
    for (int i = 0; i < np + nv; i++) accessor(C, C->fields[C->pbase + i], C->pbase + i);

    int supinit = sup->init && (nsa || !sup->simple);
    C->simple = !supinit && nv == 0;
    Fn *g = newfn(0, C);
    cur_line = line;
    bind(g, S_self, 0);
    for (int i = 0; i < np; i++) bind(g, ps[i], 1 + i);
    g->nslots = 1 + np; g->c->nparams = 1 + np;
    Code *c = g->c;
    if (supinit) {
        emit2(c, OP_LOCAL, 0);
        for (int i = 0; i < nsa; i++) cexp(g, sargs[i], 0);
        cur_line = line;
        emit(c, OP_SUPERINIT); emit(c, kadd(c, VP(sup))); emit(c, nsa);
        emit(c, OP_POP);
    }
    for (int i = 0; i < np; i++) { emit2(c, OP_LOCAL, 0); emit2(c, OP_LOCAL, 1 + i); emit2(c, OP_SETFIELD, C->pbase + i); }
    for (int i = 0; i < nv; i++) {
        emit2(c, OP_LOCAL, 0);
        cexp(g, ve[i], 0);
        emit2(c, OP_SETFIELD, C->pbase + np + i);
    }
    emit2(c, OP_LOCAL, 0);
    emit(c, OP_RETURN);
    finish(g);
    C->init = c;

    for (int i = 0; i < nm; i++) compile_method(C, &ms[i]);
}

static void extend_decl(void) {
    int line = tok.line;
    Sym *name = expect_id();
    Class *k = class_named(name);
    if (!k) { cur_line = line; err_begin(); es(name->s); es(" is not a class"); err_end(); }
    expect(S_eq);
    MethodSrc *ms; int nm;
    method_list(k, &ms, &nm, 0, 0, 0);
    for (int i = 0; i < nm; i++) compile_method(k, &ms[i]);
}

static void load(const char *file, const char *src, int len, int user);

/* import "part1.jal": load another file's classes. The path is relative to
 * the importing file, and each file is loaded once. */
static Sym *imported[256];
static int nimported;

static void import_decl(void) {
    if (tok.t != T_STR) synerr("expected a file name: import \"part1.jal\"");
    Str *rel = STR(tok.v);
    int dir = slen(load_file);
    while (dir > 0 && load_file[dir - 1] != '/') dir--;
    char *path = alloc((unsigned long)(dir + (int)rel->h.n) + 1);
    mcopy(path, load_file, (unsigned long)dir);
    mcopy(path + dir, rel->s, rel->h.n);
    path[dir + (int)rel->h.n] = 0;
    Sym *key = intern(path);
    int line = tok.line;
    lex();
    accept_t(T_SEMI);
    for (int i = 0; i < nimported; i++) if (imported[i] == key) return;
    if (nimported == 256) synerr("too many imports");
    imported[nimported++] = key;
    const char *src;
    int len = plat_read(path, slen(path), &src);
    if (len < 0) { cur_line = line; err_begin(); es("can't read "); es(path); err_end(); }
    /* Load it, then carry on with this file where we left off. */
    const char *slp = lp, *slend = lend, *sfile = load_file;
    int sline = lline, suser = load_user;
    Tok stok = tok;
    load(key->s, src, len, 1);
    lp = slp; lend = slend; lline = sline; tok = stok;
    load_file = sfile; load_user = suser; cur_file = sfile;
}

static void top_decl(void) {
    if (accept(S_import)) { import_decl(); return; }
    if (accept(S_class)) { class_decl(); accept_t(T_SEMI); return; }
    if (accept(S_extend)) { extend_decl(); accept_t(T_SEMI); return; }
    if (is_word(S_infix) || is_word(S_infixr)) {
        int r = tok.sym == S_infixr;
        lex();
        if (tok.t != T_INT || tok.i < 0 || tok.i > 9) synerr("expected a precedence from 0 to 9");
        int p = (int)tok.i;
        lex();
        do {
            if ((tok.t != T_ID && tok.t != T_OP) || tok.sym->reserved) synerr("expected an operator");
            tok.sym->infix = p + 1; tok.sym->rassoc = r;
            lex();
        } while ((tok.t == T_ID || tok.t == T_OP) && !tok.sym->reserved);
        accept_t(T_SEMI);
        return;
    }
    if (is_word(S_val) || is_word(S_fun))
        synerr("everything is an object: a val or fun belongs in a class, as a field, a method or a let");
    synerr("expected class, extend, infix or import: a program is classes, and Jalltalk sends #main to Main");
}

static void load(const char *file, const char *src, int len, int user) {
    load_file = file; load_user = user;
    cur_file = file;
    lp = src; lend = src + len; lline = 1;
    lex();
    while (tok.t != T_EOF) top_decl();
}

/* ------------------------------------------------------------ bootstrap */

static Class *boot(const char *name, Class *super, int rep, int inst) {
    return mkclass(intern(name), super, rep, inst);
}

static void init(void) {
    cls_Class = boot("Class", 0, R_CLASS, I_NONE);
    cls_Class->h.cls = cls_Class;
    cls_Symbol = boot("Symbol", 0, R_SYM, I_NONE);
    for (int i = 0; i < 4096; i++) for (Sym *y = symtab[i]; y; y = y->next) y->h.cls = cls_Symbol;
    cls_Object = boot("Object", 0, R_SLOTS, I_USER);
    cls_Class->super = cls_Object; cls_Symbol->super = cls_Object;
    cls_Collection = boot("Collection", cls_Object, R_SLOTS, I_USER);
    cls_Int = boot("Int", cls_Object, R_IMM, I_NONE);
    cls_Char = boot("Char", cls_Object, R_IMM, I_NONE);
    cls_String = boot("String", cls_Collection, R_STR, I_NONE);
    cls_Block = boot("Block", cls_Object, R_BLOCK, I_NONE);
    cls_Partial = boot("Partial", cls_Block, R_PARTIAL, I_NONE);
    cls_Array = boot("Array", cls_Collection, R_SLOTS, I_ARRAY);
    cls_Ref = boot("Ref", cls_Object, R_SLOTS, I_REF);
    cls_Unit = boot("Unit", cls_Object, R_SLOTS, I_NONE);
    cls_Boolean = boot("Boolean", cls_Object, R_SLOTS, I_NONE);
    cls_True = boot("True", cls_Boolean, R_SLOTS, I_NONE);
    cls_False = boot("False", cls_Boolean, R_SLOTS, I_NONE);
    cls_Message = boot("Message", cls_Object, R_SLOTS, I_NONE);
    cls_Array->nparams = 1; cls_Ref->nparams = 1;

    UNITV = VP(new_obj(cls_Unit, 0));
    TRUEV = VP(new_obj(cls_True, 0));
    FALSEV = VP(new_obj(cls_False, 0));

    cls_Message->nfields = 2;
    cls_Message->fields = alloc(2 * sizeof(Sym *));
    cls_Message->fields[0] = intern("selector"); cls_Message->fields[1] = intern("arguments");
    accessor(cls_Message, cls_Message->fields[0], 0);
    accessor(cls_Message, cls_Message->fields[1], 1);

    static const struct { const char *cls, *sel; } prims[] = {
#define X(id, cls, sel) { cls, sel },
        PRIMS(X)
#undef X
    };
    for (int i = 0; i < NPRIMS; i++) {
        Method *m = alloc(sizeof *m);
        m->prim = i;
        mdefine(class_named(intern(prims[i].cls)), intern(prims[i].sel), m);
    }

    static const char *reserved[] = {
        "val", "fun", "fn", "let", "in", "end", "if", "then", "else", "case", "of", "class", "method",
        "extend", "infix", "infixr", "andalso", "orelse", "while", "do", "self", "super", "true",
        "false", "ref", "import", "_", "=>", "|", ":", 0
    };
    for (int i = 0; reserved[i]; i++) intern(reserved[i])->reserved = 1;
    S_val = intern("val"); S_fun = intern("fun"); S_fn = intern("fn"); S_let = intern("let");
    S_in = intern("in"); S_end = intern("end"); S_if = intern("if"); S_then = intern("then");
    S_else = intern("else"); S_case = intern("case"); S_of = intern("of"); S_class = intern("class");
    S_method = intern("method"); S_extend = intern("extend"); S_infix = intern("infix");
    S_infixr = intern("infixr"); S_andalso = intern("andalso"); S_orelse = intern("orelse");
    S_while = intern("while"); S_do = intern("do"); S_self = intern("self"); S_super = intern("super");
    S_true = intern("true"); S_false = intern("false"); S_wild = intern("_"); S_eq = intern("=");
    S_darrow = intern("=>"); S_bar = intern("|"); S_colon = intern(":"); S_cons = intern("::");
    S_bang = intern("!"); S_tilde = intern("~"); S_value_ = intern("value:"); S_value = intern("value");
    S_negated = intern("negated"); S_isEmpty = intern("isEmpty"); S_head = intern("head");
    S_tail = intern("tail"); S_at_ = intern("at:"); S_dnu = intern("doesNotUnderstand:");
    S_mustBool = intern("mustBeBoolean"); S_Nil = intern("Nil"); S_Cons = intern("Cons");
    S_ref = intern("ref"); S_Main = intern("Main"); S_main = intern("main"); S_import = intern("import");

    /* SML's fixities, plus == */
    static const struct { const char *op; int prec, r; } fix[] = {
        { "*", 7, 0 }, { "/", 7, 0 }, { "div", 7, 0 }, { "mod", 7, 0 },
        { "+", 6, 0 }, { "-", 6, 0 }, { "^", 6, 0 },
        { "::", 5, 1 }, { "@", 5, 1 },
        { "=", 4, 0 }, { "<>", 4, 0 }, { "<", 4, 0 }, { ">", 4, 0 }, { "<=", 4, 0 }, { ">=", 4, 0 }, { "==", 4, 0 },
        { ":=", 3, 0 }, { "o", 3, 0 },
    };
    for (unsigned i = 0; i < sizeof fix / sizeof fix[0]; i++) {
        Sym *s = intern(fix[i].op);
        s->infix = fix[i].prec + 1; s->rassoc = fix[i].r;
    }
}

void jalltalk_run(const char *name, const char *src, int len) {
    init();
    plat_input(&input_buf, &input_len);
    load("prelude.jal", (const char *)prelude_jal, (int)prelude_jal_len, 0);
    imported[nimported++] = intern(name);
    load(name, src, len, 1);

    /* Make Main with the puzzle input, and send it #main. */
    Class *k = class_named(S_Main);
    cur_line = 1;
    if (!k || k->inst != I_USER) die("a program needs a class Main, which Jalltalk makes and sends #main");
    if (k->nparams > 1) die("Main takes the puzzle input, or nothing: class Main input = ...");
    Code *c = newcode();
    emit2(c, OP_CONST, kadd(c, VP(k)));
    emit2(c, OP_CONST, kadd(c, k->nparams ? mkstr(input_buf, input_len) : UNITV));
    emit2(c, OP_CALL, 1);
    emit(c, OP_SEND); emit(c, kadd(c, VP(S_main))); emit(c, 0);
    emit(c, OP_RETURN);
    c->nlocals = 0;
    run(c);
}
