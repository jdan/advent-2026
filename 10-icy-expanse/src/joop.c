/* JOOP: see joop.h and README.md.
 *
 *   source --lexer/parser--> AST --link--> checked classes --emit--> bytecode --run-->
 *
 * The whole program is parsed before any of it is linked, so classes can be
 * declared in any order. Linking lays out fields, builds each class's method
 * table, and checks what an OOP language should check before running anything
 * (missing abstract methods, final, visibility, undefined self calls).
 */
#include "joop.h"
#include "prelude.h"

typedef unsigned long long V;      /* any value */
typedef long long I;
typedef unsigned int u32;
typedef unsigned char u8;
typedef __SIZE_TYPE__ usize;
typedef __UINTPTR_TYPE__ uptr;

void *memset(void *, int, usize);
void *memcpy(void *, const void *, usize);
void *memmove(void *, const void *, usize);

/* ---- values ----
 * ...1  a 63-bit integer      ..100  a symbol      ..000  an object (or nil)
 */
#define NIL   ((V)0)
#define FALSE ((V)2)
#define TRUE  ((V)6)
#define UNDEF ((V)10)              /* a deleted hash key, an unset constant, "a primitive raised" */
#define TRUTHY(v) (((v) & ~(V)2) != 0)
#define BOOL(c) ((c) ? TRUE : FALSE)
#define IS_INT(v) ((v) & 1)
#define INT(i) (((V)(I)(i) << 1) | 1)
#define UNINT(v) ((I)(v) >> 1)
#define SYMV(s) (((V)(s) << 3) | 4)
#define IS_SYM(v) (((v) & 7) == 4)
#define UNSYM(v) ((int)((v) >> 3))
#define IS_OBJ(v) ((v) != 0 && ((v) & 7) == 0)
#define PTR(T, v) ((T *)(uptr)(v))
#define OBJV(p) ((V)(uptr)(p))

typedef struct Class Class;
typedef struct Fn Fn;
typedef struct Method Method;
typedef struct Node Node;
typedef struct Type Type;
typedef struct File File;

enum { K_OBJECT, K_STRING, K_ARRAY, K_HASH, K_BLOCK, K_CELL, K_CLASS, K_BUF, K_RAW };
typedef struct { int cls; u8 kind, mark, sc, pad; } Obj;
typedef struct { Obj h; V f[]; } Inst;
typedef struct { Obj h; int len; u32 hash; char s[]; } Str;
typedef struct { Obj h; int n; int pad; V v[]; } Vec;                     /* K_BUF */
typedef struct { Obj h; int start, len; V buf; } Arr;
typedef struct { Obj h; int n; int x[]; } Raw;
typedef struct { Obj h; int live, used; V entries, index, dflt; } Hash;   /* entries: key, value, hash */
typedef struct { Obj h; V v; } Cell;
typedef struct { Obj h; Class *cls; } ClassObj;
typedef struct { Obj h; Fn *fn; int home, def; u32 home_serial, def_serial; V self, blk; int nup, pad; V up[]; } Block;

/* For code that runs once: inlining it everywhere doubled the build time. */
#define COLD __attribute__((noinline))

/* ---- permanent memory, and errors ---- */

static char out[1 << 16]; static int outn;
static void flush(void) { if (outn) plat_write(out, outn); outn = 0; }
static void write(const char *s, int n) {
    if (n > (int)sizeof out - outn) flush();
    if (n > (int)sizeof out) { plat_write(s, n); return; }
    memcpy(out + outn, s, (usize)n); outn += n;
}
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void puts0(const char *s) { write(s, slen(s)); }
_Noreturn static void quit(void) { flush(); plat_fail(); }

#define PERM (96u << 20)
static char perm[PERM] __attribute__((aligned(16))); static usize permn;
static void *pnew(usize n) {
    n = (n + 15) & ~(usize)15;
    if (n > PERM - permn) { puts0("program too large\n"); quit(); }
    void *p = perm + permn; permn += n; return p;
}
#define NEW(T) ((T *)pnew(sizeof(T)))

typedef struct { char *p; int n, cap; } Buf;
COLD static void bput(Buf *b, const char *s, int n) {
    if (b->n + n + 1 > b->cap) {
        int cap = b->cap ? b->cap * 2 : 256; while (cap < b->n + n + 1) cap *= 2;
        char *q = pnew((usize)cap); memcpy(q, b->p ? b->p : "", (usize)b->n); b->p = q; b->cap = cap;
    }
    memcpy(b->p + b->n, s, (usize)n); b->n += n; b->p[b->n] = 0;
}
COLD static void bstr(Buf *b, const char *s) { bput(b, s, slen(s)); }
COLD static void bchar(Buf *b, char c) { bput(b, &c, 1); }
static int fmt_int(char *o, I v) {             /* o holds at least 24 bytes */
    char t[24]; int k = 0, n = 0; V u = v < 0 ? (V)0 - (V)v : (V)v;
    do t[k++] = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) o[n++] = '-';
    while (k) o[n++] = t[--k];
    return n;
}
COLD static void bint(Buf *b, I v) { char t[24]; bput(b, t, fmt_int(t, v)); }

/* A growable array in permanent memory. */
#define PUSH(arr, n, x) do { \
    if (((n) & ((n) - 1)) == 0) { void *q_ = pnew(sizeof *(arr) * (usize)((n) ? (n) * 2 : 1)); \
        if (n) memcpy(q_, (arr), sizeof *(arr) * (usize)(n)); (arr) = q_; } \
    (arr)[(n)++] = (x); } while (0)

/* ---- symbols ---- */

#define MAXSYM (1 << 15)
static struct { const char *s; int n; } syms[MAXSYM]; static int nsyms;
static int symtab[MAXSYM * 2];
static u32 hash_bytes(const char *s, int n) {
    u32 h = 2166136261u; for (int i = 0; i < n; i++) h = (h ^ (u8)s[i]) * 16777619u;
    return h ^ h >> 15;
}
static int same(const char *a, const char *b, int n) { for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0; return 1; }
COLD static int intern(const char *s, int n) {
    u32 i = hash_bytes(s, n) & (MAXSYM * 2 - 1);
    for (; symtab[i]; i = (i + 1) & (MAXSYM * 2 - 1)) {
        int k = symtab[i]; if (syms[k].n == n && same(syms[k].s, s, n)) return k;
    }
    if (nsyms + 1 >= MAXSYM) { puts0("too many names\n"); quit(); }
    char *p = pnew((usize)n + 1); memcpy(p, s, (usize)n);
    syms[++nsyms].s = p; syms[nsyms].n = n;
    return symtab[i] = nsyms;
}
COLD static int sym(const char *s) { return intern(s, slen(s)); }
#define NAME(id) (syms[id].s)

/* ---- classes, methods, functions ---- */

enum { PUBLIC, PROTECTED, PRIVATE };
static const char *const VIS[] = {"public", "protected", "private"};
enum { M_CODE, M_PRIM, M_GETTER, M_SETTER, M_ABSTRACT };

struct File { const char *name, *src; int len, is_prelude; };
enum { T_CLASS, T_ANY, T_VOID, T_SELF };
struct Type { int sym, special, nullable, nargs; Class *cls; Type **args, *alt; File *file; int line; };
typedef struct { int sym; Type *type; int slot, line; } Field;
typedef struct { int sym, is_const, line; Type *type; V v; Node *init; } Static;
typedef struct { int sym; Fn *fn; int slot, captured; } Var;
typedef struct { Var *var; Type *type; Node *dflt; int field; } Param;

struct Fn {
    Fn *parent; Class *cls; Method *meth;
    int is_block, is_lambda, is_static, try_depth, id;
    File *file; int line;
    Node *body;
    Param *params; int nparams, nreq; Var *rest, *blkparam; Type *ret;
    Var **vars; int nvars;
    Var **ups; int nups;
    int *code, *lines, ncode;
};
struct Method {
    int sym, kind, vis, is_static, is_final, min, max;    /* max -1: any number */
    Class *owner; Fn *fn; int prim, slot; Type *type; int field, line;
};
struct Class {
    int id, sym, super_sym, *iface_syms; Class *super, **ifaces; int nifaces;
    int is_abstract, is_final, is_iface, linked, custom_eq;
    Method **own; int nown;
    Field *fields; int nfields, nslots;
    Static *statics; int nstatics;
    struct { int sym; Method *m; } *vt; int vtcap, vtn;
    Fn *finit, *cinit;                     /* default field values; constants */
    Class **uses; int nuses;               /* classes its code mentions, for diagrams */
    File *file; int line; V obj;
};
#define MAXCLS 512
static Class *classes[MAXCLS]; static int nclasses;
static Class *class_of_sym[MAXSYM];
static u8 isa[MAXCLS][MAXCLS];
static Class *C_Object, *C_Class, *C_NilClass, *C_Boolean, *C_Integer, *C_Symbol, *C_String, *C_Array, *C_Hash, *C_Proc, *C_Exception;

_Noreturn static void die(File *f, int line, const char *a, const char *b, const char *c, const char *d, const char *e) {
    flush();
    if (f) { puts0(f->name); puts0(":"); char t[24]; write(t, fmt_int(t, line)); puts0(": "); }
    const char *p[] = {a, b, c, d, e};
    for (int i = 0; i < 5; i++) if (p[i]) puts0(p[i]);
    puts0("\n"); quit();
}

/* ---- lexer ---- */

enum { T_EOF, T_NL, T_INT, T_STR, T_DSTR, T_ID, T_CONST, T_IVAR, T_CVAR, T_SYM, T_OP, T_KW, T_GVAR };
#define KEYWORDS(X) X(class) X(def) X(end) X(if) X(elsif) X(else) X(unless) X(while) X(until) X(case) X(when) \
    X(then) X(do) X(begin) X(rescue) X(ensure) X(return) X(break) X(next) X(yield) X(super) X(self) X(nil) \
    X(true) X(false) X(and) X(or) X(not)
enum { KW_none,
#define X(k) KW_##k,
KEYWORDS(X)
#undef X
KW_count };
static int kw_of_sym[MAXSYM];

typedef struct {
    File *file; int pos, line, tline;
    int t, start, end, sym, op, spc; I ival;     /* the current token */
    const char *str; int slen;
} Lex;
static Lex L;
#define OP1(a) (a)
#define OP2(a, b) ((a) << 8 | (b))
#define OP3(a, b, c) ((a) << 16 | (b) << 8 | (c))

static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 128; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_alnum(int c) { return is_alpha(c) || is_digit(c); }
static int at(int i) { return i < L.file->len ? (u8)L.file->src[i] : 0; }
#define lexerr(m) die(L.file, L.line, m, 0, 0, 0, 0)

static int escape(int c) { return c == 'n' ? '\n' : c == 't' ? '\t' : c == 'e' ? 27 : c == '0' ? 0 : c; }

COLD static void next(void) {
    int p = L.pos; L.spc = 0;
    for (;;) {
        int c = at(p);
        if (c == ' ' || c == '\t' || c == '\r') { p++; L.spc = 1; }
        else if (c == '\\' && at(p + 1) == '\n') { p += 2; L.line++; L.spc = 1; }
        else if (c == '#') { while (at(p) && at(p) != '\n') p++; }
        else if (c == '\n') {                  /* a line starting with .foo carries on this one */
            int q = p, lines = 0;
            for (;;) {
                if (at(q) == '\n') { q++; lines++; }
                else if (at(q) == ' ' || at(q) == '\t' || at(q) == '\r') q++;
                else if (at(q) == '#') { while (at(q) && at(q) != '\n') q++; }
                else break;
            }
            if ((at(q) == '.' && at(q + 1) != '.') || (at(q) == '&' && at(q + 1) == '.')) { p = q; L.line += lines; continue; }
            break;
        } else break;
    }
    int c = at(p); L.start = p; L.tline = L.line; L.op = 0; L.sym = 0;
    if (!c && p >= L.file->len) { L.t = T_EOF; goto done; }
    if (c == '\n' || c == ';') { if (c == '\n') L.line++; p++; L.t = T_NL; goto done; }
    if (is_digit(c)) {
        V v = 0;
        if (c == '0' && (at(p + 1) == 'x' || at(p + 1) == 'b')) {
            V base = at(p + 1) == 'x' ? 16 : 2;
            for (p += 2;; p++) {
                int d = at(p); d = is_digit(d) ? d - '0' : (d | 32) >= 'a' && (d | 32) <= 'f' ? (d | 32) - 'a' + 10 : 99;
                if ((V)d >= base) break;
                v = v * base + (V)d; if (v >> 62) lexerr("this integer is too big");
            }
        }
        for (; is_digit(at(p)) || (at(p) == '_' && is_digit(at(p + 1))); p++)
            if (at(p) != '_') { v = v * 10 + (V)(at(p) - '0'); if (v >> 62) lexerr("this integer is too big"); }
        L.t = T_INT; L.ival = (I)v; goto done;
    }
    if (is_alpha(c)) {
        int s = p; while (is_alnum(at(p))) p++;
        int upper = c >= 'A' && c <= 'Z';
        if (!upper && (at(p) == '?' || (at(p) == '!' && at(p + 1) != '='))) p++;
        L.sym = intern(L.file->src + s, p - s);
        L.t = upper ? T_CONST : kw_of_sym[L.sym] ? T_KW : T_ID;
        if (L.t == T_KW) L.op = kw_of_sym[L.sym];
        goto done;
    }
    if (c == '@') {
        int two = at(p + 1) == '@', s = p; p += 1 + two;
        if (!is_alpha(at(p))) lexerr("expected a field name after @");
        while (is_alnum(at(p))) p++;
        L.sym = intern(L.file->src + s, p - s); L.t = two ? T_CVAR : T_IVAR; goto done;
    }
    if (c == '$' && at(p + 1) == '0') { p += 2; L.t = T_GVAR; goto done; }
    if (c == ':' && is_alpha(at(p + 1))) {
        int s = ++p; while (is_alnum(at(p))) p++;
        if (at(p) == '?' || at(p) == '!') p++;
        L.sym = intern(L.file->src + s, p - s); L.t = T_SYM; goto done;
    }
    if (c == ':' && at(p + 1) != ':') {        /* operator symbols, :+ */
        static const char *const ops[] = {"<=>", "[]", "<<", ">>", "**", "==", "<=", ">=", "+", "-", "*", "/", "%", "<", ">", "&", "|", "^", 0};
        for (int i = 0; ops[i]; i++) {
            int n = slen(ops[i]);
            if (same(ops[i], L.file->src + p + 1, n)) { p += 1 + n; L.sym = sym(ops[i]); L.t = T_SYM; goto done; }
        }
    }
    if (c == '\'') {
        Buf b = {0}; p++;
        for (; at(p) != '\''; p++) {
            if (p >= L.file->len) lexerr("this string never ends");
            if (at(p) == '\n') L.line++;
            if (at(p) == '\\' && (at(p + 1) == '\'' || at(p + 1) == '\\')) p++;
            bchar(&b, (char)at(p));
        }
        p++; L.t = T_STR; L.str = b.p ? b.p : ""; L.slen = b.n; goto done;
    }
    if (c == '"') {                            /* with #{...} inside, the parser reads it */
        Buf b = {0}; int q = p + 1, line = L.line;
        for (; at(q) != '"'; q++) {
            if (q >= L.file->len) lexerr("this string never ends");
            if (at(q) == '\n') line++;
            if (at(q) == '#' && at(q + 1) == '{') { L.t = T_DSTR; p++; goto done; }
            if (at(q) == '\\') { q++; bchar(&b, (char)escape(at(q))); } else bchar(&b, (char)at(q));
        }
        p = q + 1; L.line = line; L.t = T_STR; L.str = b.p ? b.p : ""; L.slen = b.n; goto done;
    }
    {
        static const char *const ops[] = {"<=>", "===", "**=", "||=", "&&=", "<<=", ">>=", "...", "==", "!=", "<=", ">=", "&&", "||",
            "+=", "-=", "*=", "/=", "%=", "|=", "&=", "^=", "**", "<<", ">>", "..", "::", "->", "=>", "&.", 0};
        L.t = T_OP;
        for (int i = 0; ops[i]; i++) {
            int n = slen(ops[i]);
            if (p + n <= L.file->len && same(ops[i], L.file->src + p, n)) {
                for (int k = 0; k < n; k++) L.op = L.op << 8 | ops[i][k];
                p += n; goto done;
            }
        }
        for (const char *s = "+-*/%<>=!~&|^()[]{}.,:?"; *s; s++) if (*s == c) { L.op = c; p++; goto done; }
        char t[2] = {(char)c, 0}; die(L.file, L.line, "I don't know what to do with '", t, "'", 0, 0);
    }
done:
    L.end = L.pos = p;
}

/* ---- AST ---- */

enum { N_NIL, N_TRUE, N_FALSE, N_SELF, N_INT, N_STR, N_DSTR, N_SYM, N_ARRAY, N_HASH, N_LVAR, N_IVAR, N_CVAR, N_CONST,
    N_SCOPE, N_CALL, N_SUPER, N_YIELD, N_BIN, N_NOT, N_AND, N_OR, N_INDEX, N_ASSIGN, N_MASSIGN, N_SEQ, N_IF, N_WHILE,
    N_CASE, N_BEGIN, N_RETURN, N_BREAK, N_NEXT, N_LAMBDA, N_NOP };
struct Node {
    int k, line, sym, op, flag; I ival;
    Node *a, *b, *c, **xs, **ys; int n, ny;
    Var *var; Fn *fn; const char *str; int slen;
};

static Fn *F;                      /* the function being parsed (later: emitted) */
static Class *CC;                  /* the class being parsed */
static const char *main_name;
static int no_do;                  /* a `do` belongs to an outer construct */
static Fn **fns; static int nfns;
static Fn **mains; static int nmains;

COLD static Node *node(int k) { Node *n = NEW(Node); n->k = k; n->line = L.tline; return n; }
COLD static Node *node1(int k, Node *a) { Node *n = node(k); n->a = a; if (a) n->line = a->line; return n; }
COLD static Node *node2(int k, Node *a, Node *b) { Node *n = node1(k, a); n->b = b; return n; }
COLD static void add(Node *n, Node *x) { PUSH(n->xs, n->n, x); }
static Node *lvar(Var *v) { Node *n = node(N_LVAR); n->var = v; return n; }

COLD static Fn *new_fn(Fn *parent) {
    Fn *f = NEW(Fn); f->parent = parent; f->cls = CC; f->file = L.file; f->line = L.tline;
    if (parent) f->is_static = parent->is_static;
    f->id = nfns; PUSH(fns, nfns, f); return f;
}
COLD static Var *new_var(int s) {
    Var *v = NEW(Var); v->sym = s; v->fn = F; v->slot = F->nvars; PUSH(F->vars, F->nvars, v); return v;
}
static Var *find_var(int s) {
    for (Fn *f = F; f; f = f->is_block ? f->parent : 0)
        for (int i = f->nvars - 1; i >= 0; i--) if (f->vars[i]->sym == s) { if (f != F) f->vars[i]->captured = 1; return f->vars[i]; }
    return 0;
}

/* ---- parser ---- */

static const char *tok_name(void) {
    if (L.t == T_EOF) return "the end of the file";
    if (L.t == T_NL) return "the end of the line";
    Buf b = {0}; bchar(&b, '\''); bput(&b, L.file->src + L.start, L.end - L.start); bchar(&b, '\''); return b.p;
}
_Noreturn static void expected(const char *what) { die(L.file, L.tline, "expected ", what, ", but found ", tok_name(), 0); }
COLD static int is_op(int op) { return L.t == T_OP && L.op == op; }
COLD static int is_kw(int k) { return L.t == T_KW && L.op == k; }
COLD static int take_op(int op) { if (!is_op(op)) return 0; next(); return 1; }
static int take_kw(int k) { if (!is_kw(k)) return 0; next(); return 1; }
static void skip_nl(void) { while (L.t == T_NL) next(); }
COLD static void need_op(int op, const char *what) { if (!take_op(op)) expected(what); }
static void need_kw(int k, const char *what) { if (!take_kw(k)) expected(what); }
COLD static int is_word(const char *s) { return L.t == T_ID && L.sym == sym(s); }

static Node *expr(void);
static Node *statement(void);
static Node *statements(void);
static Node *parse_body(void);
static Node *unary(void);

static Type *parse_type(void) {
    if (L.t != T_CONST) expected("a type");
    Type *t = NEW(Type); t->sym = L.sym; t->file = L.file; t->line = L.tline; next();
    if (t->sym == sym("Any")) t->special = T_ANY;
    if (t->sym == sym("Void")) t->special = T_VOID;
    if (t->sym == sym("Self")) t->special = T_SELF;
    if (is_op('(') && !L.spc) {
        next();
        do PUSH(t->args, t->nargs, parse_type()); while (take_op(','));
        need_op(')', "')' after the type's parameters");
    }
    if (take_op('?')) t->nullable = 1;
    if (take_op('|')) t->alt = parse_type();
    return t;
}

/* (a, b) in block parameters, and a, b = ... */
static Node *block_target(void) {
    if (take_op('(')) {
        Node *m = node(N_MASSIGN);
        do add(m, block_target()); while (take_op(','));
        need_op(')', "')'"); return m;
    }
    if (L.t != T_ID) expected("a parameter name");
    Var *v = new_var(L.sym); next(); return lvar(v);
}

/* The parameters of a def, a block or a lambda, up to (not including) `close`. */
static Node *parse_params(int close) {
    Node *prologue = node(N_SEQ); Fn *f = F;
    skip_nl();
    while (!is_op(close)) {
        int line = L.tline;
        if (take_op('*')) {
            if (f->is_block) die(L.file, line, "blocks can't take *rest parameters", 0, 0, 0, 0);
            if (L.t != T_ID) expected("a parameter name");
            f->rest = new_var(L.sym); next();
            if (take_op(':')) parse_type();
        } else if (take_op('&')) {
            if (L.t != T_ID) expected("a parameter name");
            f->blkparam = new_var(L.sym); next();
        } else {
            if (f->rest || f->blkparam) die(L.file, line, "*rest and &block come after the other parameters", 0, 0, 0, 0);
            Param p = {0};
            if (is_op('(')) {
                p.var = new_var(0);
                Node *m = block_target(); m->b = lvar(p.var); add(prologue, m);
            } else if (L.t == T_IVAR) {            /* def initialize(@grid : Grid) declares, checks and sets it */
                const char *name = NAME(L.sym);
                p.field = L.sym; p.var = new_var(sym(name + 1));
                Node *iv = node(N_IVAR); iv->sym = L.sym; add(prologue, node2(N_ASSIGN, iv, lvar(p.var)));
                next();
            } else if (L.t == T_ID) { p.var = new_var(L.sym); next(); }
            else expected("a parameter name");
            if (take_op(':')) p.type = parse_type();
            if (take_op('=')) p.dflt = expr();
            else if (f->nreq < f->nparams) die(L.file, line, "a required parameter can't follow an optional one", 0, 0, 0, 0);
            else f->nreq++;
            PUSH(f->params, f->nparams, p);
            if (p.field) {
                int known = 0;
                for (int i = 0; i < CC->nfields; i++) if (CC->fields[i].sym == p.field) known = 1;
                if (!known) { Field fl = {p.field, p.type, 0, line}; PUSH(CC->fields, CC->nfields, fl); }
            }
        }
        skip_nl();
        if (!take_op(',')) break;
        skip_nl();
    }
    return prologue->n ? prologue : 0;
}

static Node *with_prologue(Node *pro, Node *body) { if (!pro) return body; add(pro, body); return pro; }

/* { |x| ... } or do |x| ... end */
static Fn *parse_block(void) {
    int brace = is_op('{'), save = no_do; no_do = 0;
    Fn *f = new_fn(F); f->is_block = 1; F = f; next();
    Node *pro = 0;
    if (take_op('|')) { pro = parse_params('|'); need_op('|', "'|' after the block's parameters"); }
    else take_op(OP2('|', '|'));
    f->body = with_prologue(pro, brace ? statements() : parse_body());
    if (brace) need_op('}', "'}' to close the block"); else need_kw(KW_end, "'end' to close the block");
    F = f->parent; no_do = save; return f;
}

static Node *argument(Node *call) {
    if (take_op('&')) {
        if (call->b) die(L.file, L.tline, "only one & argument is allowed", 0, 0, 0, 0);
        call->b = expr(); return 0;
    }
    return expr();
}
static void paren_args(Node *call, int close) {
    int save = no_do; no_do = 0; skip_nl();
    while (!is_op(close)) {
        Node *a = argument(call); if (a) add(call, a);
        skip_nl(); if (!take_op(',')) break;
        skip_nl();
    }
    need_op(close, close == ')' ? "',' or ')' in the arguments" : "',' or ']'"); no_do = save;
}
/* Can the current token start an argument of a call written without parentheses? */
static int starts_arg(void) {
    if (!L.spc) return 0;
    int after = at(L.end), tight = after != ' ' && after != '\n' && after != '=';
    switch (L.t) {
    case T_INT: case T_STR: case T_DSTR: case T_ID: case T_CONST: case T_IVAR: case T_CVAR: case T_SYM: case T_GVAR: return 1;
    case T_KW: return L.op == KW_self || L.op == KW_nil || L.op == KW_true || L.op == KW_false || L.op == KW_not || L.op == KW_yield
                   || L.op == KW_super || L.op == KW_case;
    case T_OP: return L.op == '[' || L.op == '(' || L.op == OP2('-', '>') || L.op == '!' || L.op == '~' || ((L.op == '-' || L.op == '&') && tight);
    }
    return 0;
}
static void call_args(Node *call) {
    if (is_op('(') && !L.spc) { next(); paren_args(call, ')'); call->flag |= 2; }
    else if (starts_arg()) {
        int save = no_do; no_do = 1;
        do { skip_nl(); Node *a = argument(call); if (a) add(call, a); } while (take_op(','));
        no_do = save; call->flag |= 2;
    }
    if (is_op('{') || (is_kw(KW_do) && !no_do)) {
        if (call->b) die(L.file, L.tline, "this call already has a & argument", 0, 0, 0, 0);
        call->fn = parse_block();
    }
}

static Node *string_node(const char *s, int n) { Node *x = node(N_STR); x->str = s; x->slen = n; return x; }

static Node *parse_dstr(void) {
    Node *d = node(N_DSTR); int p = L.start + 1, save = no_do; Buf b = {0}; no_do = 0;
    for (;;) {
        int c = at(p);
        if (p >= L.file->len) lexerr("this string never ends");
        if (c == '"') break;
        if (c == '#' && at(p + 1) == '{') {
            if (b.n) { add(d, string_node(b.p, b.n)); b = (Buf){0}; }
            L.pos = p + 2; next(); add(d, statements());
            if (!is_op('}')) expected("'}' to close the #{");
            p = L.end; continue;
        }
        if (c == '\n') L.line++;
        if (c == '\\') { p++; c = escape(at(p)); }
        bchar(&b, (char)c); p++;
    }
    if (b.n) add(d, string_node(b.p, b.n));
    L.pos = p + 1; no_do = save; next(); return d;
}

static Node *parse_if(int negate) {
    Node *n = node(N_IF); next();
    int save = no_do; no_do = 0; Node *c = expr(); no_do = save;
    n->a = negate ? node1(N_NOT, c) : c;
    take_kw(KW_then); n->b = statements();
    if (is_kw(KW_elsif)) { n->c = parse_if(0); return n; }       /* the inner if takes the `end` */
    if (take_kw(KW_else)) n->c = statements();
    need_kw(KW_end, "'end' to close the 'if'"); return n;
}

static Node *parse_case(void) {
    Node *n = node(N_CASE); next();
    n->a = L.t == T_NL ? 0 : expr(); skip_nl();
    n->var = new_var(0);
    while (is_kw(KW_when)) {
        Node *w = node(N_SEQ); next();
        do { skip_nl(); add(w, expr()); } while (take_op(','));
        take_kw(KW_then); w->b = statements(); add(n, w);
    }
    if (!n->n) expected("'when'");
    if (take_kw(KW_else)) n->b = statements();
    need_kw(KW_end, "'end' to close the 'case'"); return n;
}

/* statements [rescue A, B => e ...]* [else ...], up to `end` */
static Node *parse_body(void) {
    Node *body = statements();
    if (is_kw(KW_ensure)) die(L.file, L.tline, "JOOP has no 'ensure'", 0, 0, 0, 0);
    if (!is_kw(KW_rescue)) return body;
    Node *n = node1(N_BEGIN, body); n->var = new_var(0);
    while (is_kw(KW_rescue)) {
        Node *r = node(N_SEQ); next();
        while (L.t == T_CONST) { add(r, unary()); if (!take_op(',')) break; }
        if (take_op(OP2('=', '>'))) {
            if (L.t != T_ID) expected("a name for the exception");
            r->var = find_var(L.sym); if (!r->var) r->var = new_var(L.sym);
            next();
        }
        take_kw(KW_then); r->b = statements(); add(n, r);
    }
    if (take_kw(KW_else)) n->b = statements();
    return n;
}

static int is_value_end(void) {       /* `return` and friends with nothing after them */
    return L.t == T_NL || L.t == T_EOF || is_op('}') || is_op(')') || is_kw(KW_if) || is_kw(KW_unless) || is_kw(KW_end) || is_kw(KW_else)
        || is_kw(KW_when) || is_kw(KW_elsif);
}

static Node *primary(void) {
    Node *n;
    switch (L.t) {
    case T_INT: n = node(N_INT); n->ival = L.ival; next(); return n;
    case T_STR: n = string_node(L.str, L.slen); next(); return n;
    case T_DSTR: return parse_dstr();
    case T_SYM: n = node(N_SYM); n->sym = L.sym; next(); return n;
    case T_IVAR: n = node(N_IVAR); n->sym = L.sym; next(); return n;
    case T_CVAR: n = node(N_CVAR); n->sym = L.sym; next(); return n;
    case T_CONST: n = node(N_CONST); n->sym = L.sym; next(); return n;
    case T_GVAR: n = string_node(main_name, slen(main_name)); next(); return n;
    case T_ID: {
        if (L.sym == sym("__FILE__")) { n = string_node(L.file->name, slen(L.file->name)); next(); return n; }
        Var *v = find_var(L.sym);
        if (v && at(L.end) != '(') { n = lvar(v); next(); return n; }
        n = node(N_CALL); n->sym = L.sym; next(); call_args(n); return n;
    }
    case T_KW:
        switch (L.op) {
        case KW_nil: n = node(N_NIL); next(); return n;
        case KW_true: n = node(N_TRUE); next(); return n;
        case KW_false: n = node(N_FALSE); next(); return n;
        case KW_self: n = node(N_SELF); next(); return n;
        case KW_if: return parse_if(0);
        case KW_unless: return parse_if(1);
        case KW_case: return parse_case();
        case KW_while: case KW_until: {
            int until = L.op == KW_until; n = node(N_WHILE); next();
            int save = no_do; no_do = 1; Node *c = expr(); no_do = save;
            n->a = until ? node1(N_NOT, c) : c; take_kw(KW_do);
            n->b = statements(); need_kw(KW_end, "'end' to close the loop"); return n;
        }
        case KW_begin: next(); n = parse_body(); need_kw(KW_end, "'end' to close the 'begin'"); return n;
        case KW_yield: n = node(N_YIELD); next(); call_args(n);
            if (n->b || n->fn) die(L.file, n->line, "yield can't take a block", 0, 0, 0, 0);
            return n;
        case KW_super: {
            n = node(N_SUPER); next(); call_args(n);
            if (!(n->flag & 2)) {                      /* bare super passes the method's own arguments on */
                Fn *f = F; while (f->is_block) f = f->parent;
                for (int i = 0; i < f->nparams; i++) {
                    if (F != f) f->params[i].var->captured = 1;
                    add(n, lvar(f->params[i].var));
                }
                if (f->rest) die(L.file, n->line, "a bare 'super' can't pass on *rest: write the arguments", 0, 0, 0, 0);
            }
            return n;
        }
        case KW_return: case KW_break: case KW_next: {
            int k = L.op == KW_return ? N_RETURN : L.op == KW_break ? N_BREAK : N_NEXT;
            n = node(k); next();
            if (!is_value_end()) {
                n->a = expr();
                if (is_op(',')) { Node *arr = node(N_ARRAY); add(arr, n->a); while (take_op(',')) add(arr, expr()); n->a = arr; }
            }
            return n;
        }
        }
        break;
    case T_OP:
        if (L.op == '(') {
            int save = no_do; no_do = 0; next(); n = statements(); need_op(')', "')'"); no_do = save; return n;
        }
        if (L.op == '[') { n = node(N_ARRAY); next(); paren_args(n, ']'); return n; }
        if (L.op == '{') {
            int save = no_do; no_do = 0; n = node(N_HASH); next(); skip_nl();
            while (!is_op('}')) {
                Node *k; Lex was = L;
                if ((L.t == T_ID || L.t == T_KW) && at(L.end) == ':' && at(L.end + 1) != ':') { k = node(N_SYM); k->sym = L.sym; next(); next(); }
                else { L = was; k = expr(); need_op(OP2('=', '>'), "'=>' in the hash"); }
                skip_nl(); add(n, k); add(n, expr()); skip_nl();
                if (!take_op(',')) break;
                skip_nl();
            }
            need_op('}', "',' or '}' in the hash"); no_do = save; return n;
        }
        if (L.op == OP2('-', '>')) {
            n = node(N_LAMBDA); Fn *f = new_fn(F); f->is_block = f->is_lambda = 1; F = f; next();
            Node *pro = 0; int save = no_do; no_do = 0;
            if (take_op('(')) { pro = parse_params(')'); need_op(')', "')'"); }
            int brace = is_op('{'); if (!brace && !is_kw(KW_do)) expected("'{' or 'do' after '->'");
            next(); f->body = with_prologue(pro, brace ? statements() : parse_body());
            if (brace) need_op('}', "'}' to close the lambda"); else need_kw(KW_end, "'end' to close the lambda");
            F = f->parent; n->fn = f; no_do = save; return n;
        }
    }
    expected("an expression");
}

static Node *postfix(Node *n) {
    for (;;) {
        if (is_op('.') || is_op(OP2('&', '.'))) {
            int safe = L.op != '.'; next(); if (L.t == T_NL) next();
            Node *c = node1(N_CALL, n); c->line = L.tline; c->flag = safe;
            if (is_op('(')) c->sym = sym("call");
            else if (L.t == T_ID || L.t == T_KW || L.t == T_CONST) { c->sym = L.sym; next(); }
            else expected("a method name after '.'");
            call_args(c); n = c;
        } else if (is_op('[') && !L.spc) {
            Node *c = node1(N_INDEX, n); next(); paren_args(c, ']'); n = c;
        } else if (is_op(OP2(':', ':'))) {
            next(); if (L.t != T_CONST) expected("a constant after '::'");
            Node *c = node1(N_SCOPE, n); c->sym = L.sym; next(); n = c;
        } else return n;
    }
}

static Node *binary(int op, Node *a, Node *b) { Node *n = node2(N_BIN, a, b); n->op = op; return n; }

static Node *unary(void) {
    int line = L.tline;
    if (is_op('-')) {
        int tight = is_digit(at(L.end)); next();
        if (tight) { L.ival = -L.ival; return postfix(primary()); }
        Node *a = unary();
        if (is_op(OP2('*', '*'))) { next(); a = binary(OP2('*', '*'), a, unary()); }
        Node *n = node1(N_CALL, a); n->sym = sym("-@"); n->line = line; return n;
    }
    if (take_op('!')) return node1(N_NOT, unary());
    if (take_op('~')) { Node *n = node1(N_CALL, unary()); n->sym = sym("~"); return n; }
    Node *n = postfix(primary());
    if (is_op(OP2('*', '*'))) { next(); skip_nl(); n = binary(OP2('*', '*'), n, unary()); }
    return n;
}

static int prec(void) {
    if (L.t != T_OP) return 0;
    switch (L.op) {
    case OP2('.', '.'): case OP3('.', '.', '.'): return 1;
    case OP2('|', '|'): return 2;
    case OP2('&', '&'): return 3;
    case OP3('<', '=', '>'): case OP2('=', '='): case OP2('!', '='): case OP3('=', '=', '='): return 4;
    case '<': case '>': case OP2('<', '='): case OP2('>', '='): return 5;
    case '|': case '^': return 6;
    case '&': return 7;
    case OP2('<', '<'): case OP2('>', '>'): return 8;
    case '+': case '-': return 9;
    case '*': case '/': case '%': return 10;
    }
    return 0;
}
static Node *climb(int min) {
    Node *a = unary();
    for (int p; (p = prec()) >= min && p > 0;) {
        int op = L.op, line = L.tline; next();
        if (p == 1 && (L.t == T_NL || is_op(')') || is_op(']') || is_kw(KW_then))) {    /* an endless range */
            Node *n = binary(op, a, node(N_NIL)); n->line = line; a = n; continue;
        }
        skip_nl();
        Node *b = climb(p + 1), *n;
        if (op == OP2('|', '|')) n = node2(N_OR, a, b);
        else if (op == OP2('&', '&')) n = node2(N_AND, a, b);
        else if (op == OP2('!', '=')) n = node1(N_NOT, binary(OP2('=', '='), a, b));
        else n = binary(op, a, b);
        n->line = line; if (n->k == N_NOT) n->a->line = line;
        a = n;
    }
    return a;
}

/* `x` as something to assign to. A bare unknown name becomes a new local. */
static Node *target(Node *n) {
    if (n->k == N_CALL && !n->a && !n->n && !n->fn && !n->b && !(n->flag & 2)) return lvar(new_var(n->sym));
    if (n->k == N_LVAR || n->k == N_IVAR || n->k == N_CVAR || n->k == N_INDEX || (n->k == N_CALL && n->a && !n->n && !n->fn)) return n;
    die(L.file, n->line, "can't assign to this", 0, 0, 0, 0);
}
/* Evaluate n once, for x[i] += 1: puts it in a hidden local. */
static Node *once(Node *seq, Node *n) {
    if (n->k == N_LVAR || n->k == N_SELF || n->k == N_INT || n->k == N_IVAR || n->k == N_STR || n->k == N_SYM) return n;
    Var *v = new_var(0); add(seq, node2(N_ASSIGN, lvar(v), n)); return lvar(v);
}
static Node *ternary(void) {
    Node *c = climb(1);
    if (!is_op('?')) return c;
    Node *n = node1(N_IF, c); next(); skip_nl(); n->b = ternary(); skip_nl();
    if (L.t == T_SYM) { L.pos = L.start + 1; L.t = T_OP; L.op = ':'; }      /* a ? b :c */
    need_op(':', "':' in the ?: expression"); skip_nl(); n->c = ternary(); return n;
}
static Node *expr(void) {
    if (is_kw(KW_not)) { next(); return node1(N_NOT, expr()); }
    Node *a = ternary();
    if (L.t != T_OP) return a;
    if (L.op == '=') {
        a = target(a); next(); skip_nl(); return node2(N_ASSIGN, a, expr());
    }
    int op = 0;
    switch (L.op) {
    case OP2('+', '='): case OP2('-', '='): case OP2('*', '='): case OP2('/', '='): case OP2('%', '='): case OP2('|', '='):
    case OP2('&', '='): case OP2('^', '='): op = L.op >> 8; break;
    case OP3('*', '*', '='): case OP3('|', '|', '='): case OP3('&', '&', '='): case OP3('<', '<', '='): case OP3('>', '>', '='): op = L.op >> 8; break;
    default: return a;
    }
    next(); skip_nl();
    Node *seq = node(N_SEQ); a = target(a);
    if (a->k == N_INDEX || a->k == N_CALL) {
        Node *t = node1(a->k, once(seq, a->a)); t->sym = a->sym; t->line = a->line;
        for (int i = 0; i < a->n; i++) add(t, once(seq, a->xs[i]));
        a = t;
    }
    Node *b = expr();
    if (op == OP2('|', '|')) b = node2(N_OR, a, node2(N_ASSIGN, a, b));
    else if (op == OP2('&', '&')) b = node2(N_AND, a, node2(N_ASSIGN, a, b));
    else { int line = a->line; b = node2(N_ASSIGN, a, binary(op, a, b)); b->line = line; }
    add(seq, b); return seq->n == 1 ? b : seq;
}

static Node *statement(void) {
    Node *n = expr();
    if (is_op(',') && (n->k == N_LVAR || n->k == N_IVAR || n->k == N_CVAR || n->k == N_INDEX || n->k == N_CALL)) {
        Node *m = node(N_MASSIGN); add(m, target(n));
        while (take_op(',')) add(m, target(postfix(primary())));
        need_op('=', "'=' after the names"); skip_nl();
        m->b = expr();
        if (is_op(',')) { Node *arr = node(N_ARRAY); add(arr, m->b); while (take_op(',')) { skip_nl(); add(arr, expr()); } m->b = arr; }
        n = m;
    }
    for (;;) {
        if (is_kw(KW_if) || is_kw(KW_unless)) {
            int neg = L.op == KW_unless; next(); Node *c = expr(), *i = node1(N_IF, neg ? node1(N_NOT, c) : c); i->b = n; n = i;
        } else if (is_kw(KW_while) || is_kw(KW_until)) {
            int neg = L.op == KW_until; next(); Node *c = expr(), *w = node1(N_WHILE, neg ? node1(N_NOT, c) : c); w->b = n; n = w;
        } else if (is_kw(KW_and) || is_kw(KW_or)) {
            int k = L.op == KW_and ? N_AND : N_OR; next(); skip_nl(); n = node2(k, n, expr());
        } else return n;
    }
}
static int at_close(void) {
    return L.t == T_EOF || is_op('}') || is_op(')') || (L.t == T_KW && (L.op == KW_end || L.op == KW_else || L.op == KW_elsif || L.op == KW_when
        || L.op == KW_rescue || L.op == KW_ensure));
}
static Node *statements(void) {
    Node *s = node(N_SEQ); skip_nl();
    while (!at_close()) {
        add(s, statement());
        if (L.t != T_NL && !at_close()) expected("a new line");
        skip_nl();
    }
    return s->n == 1 ? s->xs[0] : s->n ? s : node(N_NIL);
}

/* ---- declarations ---- */

static Method *add_method(int name, int kind, int vis, int is_static, int line) {
    for (int i = 0; i < CC->nown; i++) if (CC->own[i]->sym == name && CC->own[i]->is_static == is_static)
        die(L.file, line, NAME(CC->sym), " already defines ", NAME(name), 0, 0);
    Method *m = NEW(Method); m->sym = name; m->kind = kind; m->vis = vis; m->is_static = is_static; m->owner = CC; m->line = line;
    PUSH(CC->own, CC->nown, m); return m;
}

static int def_name(void) {
    if (L.t == T_ID || L.t == T_KW || L.t == T_CONST) {
        int s = L.sym;
        if (at(L.end) == '=' && at(L.end + 1) == '(') {            /* def name=(v) */
            Buf b = {0}; bstr(&b, NAME(s)); bchar(&b, '='); s = sym(b.p); next(); next(); return s;
        }
        next(); return s;
    }
    if (is_op('[')) {
        next(); need_op(']', "']'");
        if (is_op('=') && !L.spc) { next(); return sym("[]="); }
        return sym("[]");
    }
    if (L.t == T_OP && L.op != '(') {
        Buf b = {0}; bput(&b, L.file->src + L.start, L.end - L.start); next();
        if ((b.p[0] == '-' || b.p[0] == '+') && b.n == 1 && at(L.start) == '@') { bchar(&b, '@'); next(); }
        return sym(b.p);
    }
    expected("a method name");
}

static void parse_def(int vis, int is_abstract, int is_final, int is_prim) {
    int line = L.tline, is_static = 0; next();
    if (is_kw(KW_self) && at(L.end) == '.') { is_static = 1; next(); next(); }
    Fn *f = new_fn(0); f->is_static = is_static; F = f;
    /* `def -@` : '@' alone isn't a token, so look for it before lexing on */
    if (is_op('-') && at(L.end) == '@') { L.pos = L.end + 1; next(); L.sym = sym("-@"); }
    int name = L.sym && !(L.t == T_ID || L.t == T_KW || L.t == T_CONST) ? L.sym : def_name();
    Method *m = add_method(name, is_abstract ? M_ABSTRACT : is_prim ? M_PRIM : M_CODE, vis, is_static, line);
    m->fn = f; f->meth = m; m->is_final = is_final; f->line = line;
    Node *pro = 0;
    if (is_op('(')) { next(); pro = parse_params(')'); need_op(')', "')' after the parameters"); }
    if (take_op(':')) f->ret = parse_type();
    m->min = f->nreq; m->max = f->rest ? -1 : f->nparams;
    if (is_abstract && is_final) die(L.file, line, "a method can't be both abstract and final", 0, 0, 0, 0);
    if (is_abstract && vis == PRIVATE) die(L.file, line, "a private method can't be abstract: no subclass could be asked for it", 0, 0, 0, 0);
    if (is_abstract && is_static) die(L.file, line, "a static method can't be abstract", 0, 0, 0, 0);
    if (is_abstract || is_prim) {
        if (L.t != T_NL && L.t != T_EOF) expected("the end of the line (an abstract method has no body)");
    } else if (take_op('=')) { skip_nl(); f->body = with_prologue(pro, statement()); }       /* def area = @w * @h */
    else { f->body = with_prologue(pro, parse_body()); need_kw(KW_end, "'end' to close the 'def'"); }
    F = 0;
}

static Node *in_class_fn(Fn **slot, int is_static) {      /* an initial value, run in a function of its own */
    if (!*slot) { *slot = new_fn(0); (*slot)->is_static = is_static; (*slot)->body = node(N_SEQ); }
    F = *slot; Node *e = expr(); F = 0; return e;
}

static void parse_attr(int vis) {
    int r = !is_word("attr_writer"), w = !is_word("attr_reader"); next();
    do {
        if (L.t != T_SYM) expected("a name like :position");
        Buf b = {0}; bchar(&b, '@'); bstr(&b, NAME(L.sym)); int field = sym(b.p);
        if (r) add_method(L.sym, M_GETTER, vis, 0, L.tline)->field = field;
        if (w) {
            b.n = 0; bstr(&b, NAME(L.sym)); bchar(&b, '=');
            Method *m = add_method(sym(b.p), M_SETTER, vis, 0, L.tline); m->field = field; m->min = m->max = 1;
        }
        next();
    } while (take_op(','));
}

static void parse_class(int is_abstract, int is_final, int is_iface) {
    int line = L.tline; next();
    if (L.t != T_CONST) expected("a class name");
    if (class_of_sym[L.sym]) die(L.file, line, "class ", NAME(L.sym), " is already defined (classes can't be reopened)", 0, 0);
    if (nclasses == MAXCLS) die(L.file, line, "too many classes", 0, 0, 0, 0);
    Class *c = NEW(Class); c->sym = L.sym; c->file = L.file; c->line = line;
    c->is_abstract = is_abstract || is_iface; c->is_final = is_final; c->is_iface = is_iface;
    c->id = nclasses; classes[nclasses++] = c; class_of_sym[c->sym] = c; CC = c; next();
    if (take_op('<')) { if (L.t != T_CONST) expected("a superclass"); c->super_sym = L.sym; next(); }
    if (is_word("implements")) {
        next();
        do { if (L.t != T_CONST) expected("an interface"); PUSH(c->iface_syms, c->nifaces, L.sym); next(); } while (take_op(','));
    }
    int section = PUBLIC; skip_nl();
    while (!is_kw(KW_end)) {
        int vis = section, abs = 0, fin = 0, prim = 0, named = 0;
        for (;; next()) {
            if (is_word("public")) vis = PUBLIC, named = 1;
            else if (is_word("protected")) vis = PROTECTED, named = 1;
            else if (is_word("private")) vis = PRIVATE, named = 1;
            else if (is_word("abstract")) abs = 1;
            else if (is_word("final")) fin = 1;
            else if (is_word("primitive") && L.file->is_prelude) prim = 1;
            else break;
        }
        if (L.t == T_NL && named) section = vis;
        else if (is_kw(KW_def)) parse_def(vis, abs, fin, prim);
        else if (is_word("attr_reader") || is_word("attr_writer") || is_word("attr_accessor")) parse_attr(vis);
        else if (L.t == T_IVAR || L.t == T_CVAR || L.t == T_CONST) {
            int t = L.t, s = L.sym, ln = L.tline; Node *lhs = node(t == T_IVAR ? N_IVAR : N_CVAR); lhs->sym = s; next();
            Type *type = take_op(':') ? parse_type() : 0; Node *init = 0;
            if (is_op('=')) { next(); skip_nl(); init = in_class_fn(t == T_IVAR ? &c->finit : &c->cinit, t != T_IVAR); }
            else if (!type) expected("': Type' or '= value'");
            else if (t == T_CONST) expected("'= value'");
            if (t == T_IVAR) {
                if (is_iface) die(L.file, ln, "an interface can't have fields", 0, 0, 0, 0);
                for (int i = 0; i < c->nfields; i++) if (c->fields[i].sym == s) die(L.file, ln, NAME(s), " is already declared", 0, 0, 0);
                Field f = {s, type, 0, ln}; PUSH(c->fields, c->nfields, f);
            } else {
                for (int i = 0; i < c->nstatics; i++) if (c->statics[i].sym == s) die(L.file, ln, NAME(s), " is already declared", 0, 0, 0);
                Static st = {s, t == T_CONST, ln, type, init ? UNDEF : NIL, init}; PUSH(c->statics, c->nstatics, st);
            }
            if (init) { Node *as = node2(N_ASSIGN, lhs, init); as->flag = 1; as->line = ln; add(t == T_IVAR ? c->finit->body : c->cinit->body, as); }
        } else expected(L.t == T_EOF ? "'end' to close the class" : "a method, a field or a constant");
        if (L.t != T_NL && !is_kw(KW_end)) expected("a new line");
        skip_nl();
    }
    next(); CC = 0;
}

static const char *loaded[256]; static int nloaded;
static void parse_file(const char *name, const char *src, int len, int is_prelude);
static void require_relative(void) {
    int line = L.tline; next(); if (L.t != T_STR) expected("a file name");
    Buf b = {0}; int dir = 0; const char *me = L.file->name;
    for (int i = 0; me[i]; i++) if (me[i] == '/') dir = i + 1;
    bput(&b, me, dir); bput(&b, L.str, L.slen);
    if (L.slen < 5 || !same(L.str + L.slen - 5, ".joop", 5)) bstr(&b, ".joop");
    next();
    for (int i = 0; i < nloaded; i++) if (slen(loaded[i]) == b.n && same(loaded[i], b.p, b.n)) return;
    const char *src; int n = plat_read(b.p, b.n, &src);
    if (n < 0) die(L.file, line, "can't read ", b.p, 0, 0, 0);
    Lex was = L; Fn *f = F; parse_file(b.p, src, n, 0); L = was; F = f;
}

static void parse_file(const char *name, const char *src, int len, int is_prelude) {
    if (nloaded == 256) die(0, 0, "too many files", 0, 0, 0, 0);
    loaded[nloaded++] = name;
    File *file = NEW(File); file->name = name; file->src = src; file->len = len; file->is_prelude = is_prelude;
    L = (Lex){.file = file, .line = 1, .tline = 1}; CC = 0; next();
    Fn *f = new_fn(0); f->body = node(N_SEQ); F = f; skip_nl();
    while (L.t != T_EOF) {
        Lex was = L; int abs = 0, fin = 0;
        for (;; next()) if (is_word("abstract")) abs = 1; else if (is_word("final")) fin = 1; else break;
        if (is_kw(KW_class)) parse_class(abs, fin, 0);
        else if (is_word("interface") && !abs && !fin) parse_class(0, 0, 1);
        else if (is_kw(KW_def)) die(L.file, L.tline, "a method has to belong to a class", 0, 0, 0, 0);
        else if (is_word("require_relative")) require_relative();
        else { L = was; F = f; add(f->body, statement()); }
        F = f;
        if (L.t != T_NL && L.t != T_EOF) expected("a new line");
        skip_nl();
    }
    PUSH(mains, nmains, f);
}

/* ---- linking: superclasses, layouts, method tables, and the rules ---- */

COLD static Method *find_method(Class *c, int s) {
    if (!c->vtcap) return 0;
    for (int i = s & (c->vtcap - 1);; i = (i + 1) & (c->vtcap - 1)) {
        if (!c->vt[i].m) return 0;
        if (c->vt[i].sym == s) return c->vt[i].m;
    }
}
static void vt_set(Class *c, int s, Method *m) {
    if (c->vtn * 2 >= c->vtcap) {
        int cap = c->vtcap ? c->vtcap * 2 : 64; void *old = c->vt; int oc = c->vtcap;
        struct { int sym; Method *m; } *o = old;
        c->vt = pnew(sizeof *c->vt * (usize)cap); c->vtcap = cap; c->vtn = 0;
        for (int i = 0; i < oc; i++) if (o[i].m) vt_set(c, o[i].sym, o[i].m);
    }
    int i = s & (c->vtcap - 1);
    for (; c->vt[i].m && c->vt[i].sym != s; i = (i + 1) & (c->vtcap - 1));
    if (!c->vt[i].m) c->vtn++;
    c->vt[i].sym = s; c->vt[i].m = m;
}
static Method *find_static(Class *c, int s) {
    for (; c; c = c->super) for (int i = 0; i < c->nown; i++) if (c->own[i]->is_static && c->own[i]->sym == s) return c->own[i];
    return find_method(C_Class, s);
}
static Field *find_field(Class *c, int s) {
    for (; c; c = c->super) for (int i = 0; i < c->nfields; i++) if (c->fields[i].sym == s) return &c->fields[i];
    return 0;
}
static void link_type(Type *t, Class *c) {
    for (; t; t = t->alt) {
        for (int i = 0; i < t->nargs; i++) link_type(t->args[i], c);
        if (t->special == T_SELF) { t->cls = c; t->special = T_CLASS; }
        if (t->special || t->cls) continue;
        t->cls = class_of_sym[t->sym];
        if (!t->cls) die(t->file, t->line, "there's no class called ", NAME(t->sym), 0, 0, 0);
    }
}
static void check_override(Class *c, Method *m, Method *old) {
    const char *who = NAME(c->sym), *what = NAME(m->sym);
    if (old->is_final) die(c->file, m->line, NAME(old->owner->sym), "#", what, " is final, so it can't be overridden in ", who);
    if (m->sym == sym("initialize")) return;          /* constructors aren't inherited interfaces */
    if (m->vis > old->vis) die(c->file, m->line, who, "#", what, " can't be less visible than the one it overrides, which is ", VIS[old->vis]);
    if (m->min > old->min || (m->max >= 0 && (old->max < 0 || m->max < old->max)))
        die(c->file, m->line, who, "#", what, " must accept the same arguments as the one it overrides, in ", NAME(old->owner->sym));
}
static void link_class(Class *c) {
    if (c->linked == 2) return;
    if (c->linked == 1) die(c->file, c->line, NAME(c->sym), " inherits from itself", 0, 0, 0);
    c->linked = 1;
    if (c != C_Object) {
        c->super = c->super_sym ? class_of_sym[c->super_sym] : C_Object;
        if (!c->super) die(c->file, c->line, "there's no class called ", NAME(c->super_sym), 0, 0, 0);
        if (c->super->is_iface) die(c->file, c->line, NAME(c->super->sym), " is an interface: write 'implements ", NAME(c->super->sym), "'", 0);
        if (c->is_iface && c->super_sym) die(c->file, c->line, "an interface can't have a superclass", 0, 0, 0, 0);
        if (c->super->is_final) die(c->file, c->line, NAME(c->super->sym), " is final, so ", NAME(c->sym), " can't inherit from it", 0);
        link_class(c->super);
        for (int i = 0; i < c->super->vtcap; i++) if (c->super->vt[i].m) vt_set(c, c->super->vt[i].sym, c->super->vt[i].m);
        c->nslots = c->super->nslots;
        memcpy(isa[c->id], isa[c->super->id], MAXCLS);
    }
    isa[c->id][c->id] = 1;
    c->ifaces = pnew(sizeof(Class *) * (usize)(c->nifaces + 1));
    for (int i = 0; i < c->nifaces; i++) {
        Class *f = c->ifaces[i] = class_of_sym[c->iface_syms[i]];
        if (!f || !f->is_iface) die(c->file, c->line, NAME(c->iface_syms[i]), f ? " is a class, not an interface" : " isn't defined", 0, 0, 0);
        link_class(f);
        for (int k = 0; k < MAXCLS; k++) isa[c->id][k] |= isa[f->id][k];
        for (int k = 0; k < f->vtcap; k++) {
            Method *m = f->vt[k].m, *had;
            if (!m || m->owner == C_Object) continue;
            had = find_method(c, m->sym);
            /* An abstract method doesn't hide one the superclass already has. */
            if (!had || had->owner == C_Object || (m->kind != M_ABSTRACT && !(isa[had->owner->id][m->owner->id]))) vt_set(c, m->sym, m);
        }
    }
    for (int i = 0; i < c->nfields; i++) {
        Field *f = &c->fields[i];
        if (c->super && find_field(c->super, f->sym)) die(c->file, f->line, NAME(f->sym), " is already declared in a superclass of ", NAME(c->sym), 0, 0);
        f->slot = c->nslots++; link_type(f->type, c);
    }
    for (int i = 0; i < c->nown; i++) {
        Method *m = c->own[i];
        if (m->kind == M_GETTER || m->kind == M_SETTER) {
            Field *f = find_field(c, m->field);
            if (!f) die(c->file, m->line, NAME(c->sym), " has no field ", NAME(m->field), " (declare it: ", "@name : Type)");
            m->slot = f->slot; m->type = f->type;
        }
        if (m->fn) {
            for (int k = 0; k < m->fn->nparams; k++) link_type(m->fn->params[k].type, c);
            link_type(m->fn->ret, c);
        }
        if (m->kind == M_ABSTRACT && !c->is_abstract)
            die(c->file, m->line, NAME(c->sym), "#", NAME(m->sym), " is abstract, so the class must be too: abstract class ", NAME(c->sym));
        if (m->is_static) continue;
        Method *old = find_method(c, m->sym);
        if (old && old->owner != C_Object) check_override(c, m, old);
        vt_set(c, m->sym, m);
    }
    for (int i = 0; i < c->nstatics; i++) link_type(c->statics[i].type, c);
    if (!c->is_abstract) for (int i = 0; i < c->vtcap; i++) {
        Method *m = c->vt[i].m;
        if (m && m->kind == M_ABSTRACT)
            die(c->file, c->line, NAME(c->sym), " must define ", NAME(m->sym), ", which is abstract in ", NAME(m->owner->sym));
    }
    if (c->super) c->custom_eq = find_method(c, sym("==")) != find_method(C_Object, sym("==")) || find_method(c, sym("hash")) != find_method(C_Object, sym("hash"));
    ClassObj *o = NEW(ClassObj); o->h.kind = K_CLASS; o->h.mark = 1; o->h.cls = C_Class->id; o->cls = c; c->obj = OBJV(o);
    c->linked = 2;
}

/* ---- emitting bytecode ---- */

enum { OP_NIL, OP_TRUE, OP_FALSE, OP_SELF, OP_INT, OP_LIT, OP_LGET, OP_LSET, OP_CGET, OP_CSET, OP_UGET, OP_USET, OP_IGET, OP_ISET,
    OP_SGET, OP_SSET, OP_POP, OP_DUP, OP_JMP, OP_LOOP, OP_JMPF, OP_JMPT, OP_JMPF_KEEP, OP_JMPT_KEEP, OP_JNIL_KEEP, OP_NOT,
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_LT, OP_LE, OP_GT, OP_GE, OP_EQ, OP_AND, OP_OR, OP_XOR, OP_INDEX, OP_SEND, OP_SETINDEX,
    OP_SUPER, OP_YIELD, OP_RET, OP_RETHOME, OP_BREAK, OP_ARRAY, OP_HASH, OP_BLOCK, OP_CONCAT, OP_BOX, OP_ARGGIVEN, OP_BLKARG,
    OP_BLKGIVEN, OP_CHECKP, OP_CHECK, OP_TRY, OP_ENDTRY, OP_RAISE, OP_SPREAD };

enum { S_SELF = 1, S_BLOCK = 2 };
typedef struct { int sym, argc, flags, key; Method *m; Class *lex; } Site;
static Site **sites; static int nsites;
static V *lits; static int nlits;
typedef struct { Type *type; int what, name; } Check;       /* what: 0 parameter, 1 field, 2 result */
static Check *checks; static int nchecks;

static int *cb, *cl; static int cbn, cln, cur_line;
static Class *lex_class;
COLD static void e1(int op) { PUSH(cb, cbn, op); PUSH(cl, cln, cur_line); }
COLD static void e2(int op, int a) { e1(op); e1(a); }
COLD static void e3(int op, int a, int b) { e1(op); e1(a); e1(b); }
COLD static int jump(int op) { e2(op, 0); return cbn - 1; }
static void here(int at_) { cb[at_] = cbn; }
COLD static int site(int s, int argc, int flags) {
    Site *x = NEW(Site); x->sym = s; x->argc = argc; x->flags = flags; x->key = -1; x->lex = lex_class ? lex_class : C_Object;
    PUSH(sites, nsites, x); return nsites - 1;
}
static void send(const char *name, int argc) { e2(OP_SEND, site(sym(name), argc, 0)); }
static V perm_string(const char *s, int n) {
    Str *o = pnew(sizeof(Str) + (usize)n + 1); o->h.cls = C_String->id; o->h.kind = K_STRING; o->h.mark = 1; o->len = n;
    memcpy(o->s, s, (usize)n); return OBJV(o);
}
COLD static int lit(V v) { PUSH(lits, nlits, v); return nlits - 1; }
COLD static int check_id(Type *t, int what, int name) { Check c = {t, what, name}; PUSH(checks, nchecks, c); return nchecks - 1; }
static int checkable(Type *t) { for (; t; t = t->alt) if (t->special) return 0; return 1; }
static void emit_check(Type *t, int what, int name) { if (t && checkable(t)) e2(OP_CHECK, check_id(t, what, name)); }

static int up_index(Fn *f, Var *v) {
    for (int i = 0; i < f->nups; i++) if (f->ups[i] == v) return i;
    PUSH(f->ups, f->nups, v); return f->nups - 1;
}
static void get_var(Var *v) {
    if (v->fn == F) e2(v->captured ? OP_CGET : OP_LGET, v->slot); else e2(OP_UGET, up_index(F, v));
}
static void set_var(Var *v) {
    if (v->fn == F) e2(v->captured ? OP_CSET : OP_LSET, v->slot); else e2(OP_USET, up_index(F, v));
}

#define oops(n, ...) die(F->file, (n)->line, __VA_ARGS__)
static const char *class_name(void) { return lex_class ? NAME(lex_class->sym) : "the top level"; }

static void note_use(Class *c) {
    if (!lex_class || c == lex_class) return;
    for (int i = 0; i < lex_class->nuses; i++) if (lex_class->uses[i] == c) return;
    PUSH(lex_class->uses, lex_class->nuses, c);
}
static Class *static_owner(Class *c, int s, int *idx) {
    for (; c; c = c->super) {
        for (int i = 0; i < c->nstatics; i++) if (c->statics[i].sym == s) { *idx = i; return c; }
        for (int k = 0; k < c->nifaces; k++) { Class *o = static_owner(c->ifaces[k], s, idx); if (o) return o; }
    }
    return 0;
}
static Field *field_of(Node *n) {
    Field *f = lex_class && !F->is_static ? find_field(lex_class, n->sym) : 0;
    if (f) return f;
    if (F->is_static || !lex_class) oops(n, NAME(n->sym), ": only an object has fields, and ", "this code is ", lex_class ? "static" : "outside any class", 0);
    oops(n, NAME(lex_class->sym), " has no field ", NAME(n->sym), " (declare it: @name : Type)", 0);
}

static void emit(Node *n, int want);
static void finish_fn(Fn *f);

typedef struct Loop { struct Loop *up; Fn *fn; int start, tries, *brk, nbrk; } Loop;
static Loop *loop;

static void check_argc(Node *n, Method *m, int argc) {
    if (m->kind == M_PRIM && m->max < 0) return;
    if (argc >= m->min && (m->max < 0 || argc <= m->max)) return;
    Buf b = {0}; bstr(&b, " takes "); bint(&b, m->min);
    if (m->max < 0) bstr(&b, " or more"); else if (m->max != m->min) { bstr(&b, " to "); bint(&b, m->max); }
    bstr(&b, m->max == 1 && m->min == 1 ? " argument, not " : " arguments, not "); bint(&b, argc);
    oops(n, NAME(m->owner->sym), m->is_static ? "." : "#", NAME(m->sym), b.p, 0);
}

static void emit_block(Fn *f) {
    finish_fn(f);
    int up[256]; if (f->nups > 256) die(f->file, f->line, "this block uses too many variables", 0, 0, 0, 0);
    for (int i = 0; i < f->nups; i++) up[i] = f->ups[i]->fn == F ? f->ups[i]->slot << 1 : up_index(F, f->ups[i]) << 1 | 1;
    e2(OP_BLOCK, f->id);
    for (int i = 0; i < f->nups; i++) e1(up[i]);
}
static int emit_args(Node *n) {      /* arguments, then the block if there is one; returns the site's flags */
    for (int i = 0; i < n->n; i++) emit(n->xs[i], 1);
    if (n->fn) { emit_block(n->fn); return S_BLOCK; }
    if (n->b) { emit(n->b, 1); return S_BLOCK; }
    return 0;
}

/* Assign the value of rhs to lhs. */
static void emit_assign(Node *lhs, Node *rhs, int want, int init) {
    switch (lhs->k) {
    case N_LVAR: emit(rhs, 1); if (want) e1(OP_DUP); set_var(lhs->var); return;
    case N_IVAR: {
        Field *f = field_of(lhs); emit(rhs, 1); emit_check(f->type, 1, f->sym);
        if (want) e1(OP_DUP);
        e2(OP_ISET, f->slot); return;
    }
    case N_CVAR: {
        int i; Class *c = static_owner(lex_class, lhs->sym, &i);
        if (!c) oops(lhs, class_name(), " has no ", NAME(lhs->sym), " (declare it: @@name : Type)", 0);
        if (c->statics[i].is_const && !init) oops(lhs, "can't assign to the constant ", NAME(lhs->sym), 0, 0, 0);
        emit(rhs, 1); emit_check(c->statics[i].type, 1, lhs->sym); if (want) e1(OP_DUP); e3(OP_SSET, c->id, i); return;
    }
    case N_INDEX: case N_CALL: {
        Var *t = 0;
        if (want) { t = new_var(0); emit(rhs, 1); e2(OP_LSET, t->slot); }
        if (lhs->k == N_CALL && lhs->a->k == N_SELF) e1(OP_SELF); else emit(lhs->a, 1);
        for (int i = 0; i < lhs->n; i++) emit(lhs->xs[i], 1);
        if (want) e2(OP_LGET, t->slot); else emit(rhs, 1);
        cur_line = lhs->line;
        if (lhs->k == N_INDEX) e2(OP_SETINDEX, site(sym("[]="), lhs->n + 1, lhs->a->k == N_SELF ? S_SELF : 0));
        else { Buf b = {0}; bstr(&b, NAME(lhs->sym)); bchar(&b, '='); e2(OP_SEND, site(sym(b.p), 1, lhs->a->k == N_SELF ? S_SELF : 0)); }
        e1(OP_POP); if (want) e2(OP_LGET, t->slot);
        return;
    }
    case N_MASSIGN: {                  /* spread an array over several targets */
        Var **t = pnew(sizeof(Var *) * (usize)lhs->n);
        for (int i = 0; i < lhs->n; i++) t[i] = new_var(0);
        emit(rhs, 1); if (want) e1(OP_DUP);
        e2(OP_SPREAD, lhs->n);
        for (int i = 0; i < lhs->n; i++) e2(OP_LSET, t[i]->slot);
        for (int i = 0; i < lhs->n; i++) emit_assign(lhs->xs[i], lvar(t[i]), 0, 0);
        return;
    }
    }
}

static int bin_op(int op) {
    switch (op) {
    case '+': return OP_ADD; case '-': return OP_SUB; case '*': return OP_MUL; case '/': return OP_DIV; case '%': return OP_MOD;
    case '<': return OP_LT; case '>': return OP_GT; case OP2('<', '='): return OP_LE; case OP2('>', '='): return OP_GE;
    case OP2('=', '='): return OP_EQ; case '&': return OP_AND; case '|': return OP_OR; case '^': return OP_XOR;
    }
    return OP_SEND;
}

static void emit_call(Node *n) {
    int flags = 0, skip = -1; Method *m = 0; Class *known = 0;
    if (!n->a) {
        if (n->sym == sym("block_given?")) { e1(OP_BLKGIVEN); return; }
        e1(OP_SELF); flags = S_SELF;
        Class *c = lex_class ? lex_class : C_Object;
        m = F->is_static ? find_static(c, n->sym) : find_method(c, n->sym);
        if (!m) oops(n, class_name(), " has no ", n->n || n->flag & 2 ? "method " : "variable or method ", NAME(n->sym), 0);
    } else {
        if (n->a->k == N_SELF) flags = S_SELF;
        emit(n->a, 1);
        if (n->a->k == N_CONST) { int i; if (!static_owner(lex_class, n->a->sym, &i)) known = class_of_sym[n->a->sym]; }
        if (n->a->k == N_SELF && !F->is_static && lex_class) {
            m = find_method(lex_class, n->sym);
            if (!m) oops(n, class_name(), " has no method ", NAME(n->sym), 0, 0);
        }
    }
    if (known) {
        m = find_static(known, n->sym);
        if (!m) oops(n, NAME(known->sym), " has no static method ", NAME(n->sym), 0, 0);
        if (m->is_static && m->vis == PRIVATE && !(lex_class && isa[lex_class->id][m->owner->id]))
            oops(n, NAME(known->sym), ".", NAME(n->sym), " is private", 0);
        if (m->owner == C_Class && n->sym == sym("new")) {
            if (known->is_abstract) oops(n, NAME(known->sym), known->is_iface ? " is an interface" : " is abstract", ", so it can't be instantiated", 0, 0);
            m = find_method(known, sym("initialize"));
            if (m->vis == PRIVATE && !(lex_class && isa[lex_class->id][m->owner->id])) oops(n, NAME(known->sym), "'s constructor is private", 0, 0, 0);
        }
    }
    if (n->flag & 1) skip = jump(OP_JNIL_KEEP);
    flags |= emit_args(n); cur_line = n->line;
    if (m) check_argc(n, m, n->n);
    e2(OP_SEND, site(n->sym, n->n, flags));
    if (skip >= 0) here(skip);
}

static void emit_super(Node *n) {
    Fn *f = F; while (f->is_block) f = f->parent;
    if (!f->meth) oops(n, "'super' only works inside a method", 0, 0, 0, 0);
    Class *c = f->meth->owner; int s = f->meth->sym; Method *m = 0;
    if (c->is_iface) oops(n, "'super' doesn't work in an interface", 0, 0, 0, 0);
    if (f->is_static) m = c->super ? find_static(c->super, s) : 0;
    else {
        for (int i = 0; i < c->nifaces && !m; i++) { m = find_method(c->ifaces[i], s); if (m && (m->kind == M_ABSTRACT || m->owner == C_Object)) m = 0; }
        if (!m && c->super) m = find_method(c->super, s);
    }
    if (!m) oops(n, "no superclass of ", NAME(c->sym), " has a method ", NAME(s), 0);
    if (m->kind == M_ABSTRACT) oops(n, "super calls ", NAME(m->owner->sym), "#", NAME(s), ", which is abstract");
    e1(OP_SELF); int flags = emit_args(n) | S_SELF; cur_line = n->line;
    check_argc(n, m, n->n);
    int id = site(s, n->n, flags); sites[id]->m = m; e2(OP_SUPER, id);
}

static void emit(Node *n, int want) {
    if (!n) { if (want) e1(OP_NIL); return; }
    int line = cur_line; cur_line = n->line;
    switch (n->k) {
    case N_NIL: e1(OP_NIL); break;
    case N_TRUE: e1(OP_TRUE); break;
    case N_FALSE: e1(OP_FALSE); break;
    case N_SELF: e1(OP_SELF); break;
    case N_INT: if (n->ival == (int)n->ival) e2(OP_INT, (int)n->ival); else e2(OP_LIT, lit(INT(n->ival))); break;
    case N_STR: e2(OP_LIT, lit(perm_string(n->str, n->slen))); break;
    case N_SYM: e2(OP_LIT, lit(SYMV(n->sym))); break;
    case N_DSTR:
        for (int i = 0; i < n->n; i++) { emit(n->xs[i], 1); if (n->xs[i]->k != N_STR) send("to_s", 0); }
        e2(OP_CONCAT, n->n); break;
    case N_ARRAY: for (int i = 0; i < n->n; i++) emit(n->xs[i], 1);
        if (n->fn || n->b) oops(n, "an array can't take a block", 0, 0, 0, 0);
        e2(OP_ARRAY, n->n); break;
    case N_HASH:
        e2(OP_HASH, 0);
        for (int i = 0; i < n->n; i += 2) {
            e1(OP_DUP); emit(n->xs[i], 1); emit(n->xs[i + 1], 1); e2(OP_SETINDEX, site(sym("[]="), 2, 0)); e1(OP_POP);
        }
        break;
    case N_LVAR: get_var(n->var); break;
    case N_IVAR: e2(OP_IGET, field_of(n)->slot); break;
    case N_CVAR: case N_CONST: case N_SCOPE: {
        int i; Class *from = lex_class, *c;
        if (n->k == N_SCOPE) {
            from = n->a->k == N_CONST ? class_of_sym[n->a->sym] : 0;
            if (!from) oops(n, "expected a class before ::", NAME(n->sym), 0, 0, 0);
            note_use(from);
        }
        if ((c = static_owner(from, n->sym, &i))) { e3(OP_SGET, c->id, i); break; }
        if (n->k == N_CVAR) oops(n, class_name(), " has no ", NAME(n->sym), " (declare it: @@name : Type)", 0);
        if (n->k == N_SCOPE) oops(n, NAME(from->sym), " has no constant ", NAME(n->sym), 0, 0);
        if (!(c = class_of_sym[n->sym])) oops(n, "there's no class or constant called ", NAME(n->sym), 0, 0, 0);
        note_use(c); e2(OP_LIT, lit(c->obj)); break;
    }
    case N_CALL: emit_call(n); break;
    case N_SUPER: emit_super(n); break;
    case N_YIELD: {
        e1(OP_NIL); emit_args(n); cur_line = n->line; e2(OP_YIELD, site(sym("call"), n->n, S_BLOCK)); break;
    }
    case N_BIN: {
        if (n->op == OP2('.', '.') || n->op == OP3('.', '.', '.')) {
            e2(OP_LIT, lit(class_of_sym[sym("Range")]->obj)); emit(n->a, 1); emit(n->b, 1); e1(n->op == OP2('.', '.') ? OP_FALSE : OP_TRUE);
            send("new", 3); break;
        }
        int flags = n->a->k == N_SELF ? S_SELF : 0;
        emit(n->a, 1); emit(n->b, 1); cur_line = n->line;
        char t[4]; int k = 0;
        for (int sh = 16; sh >= 0; sh -= 8) if (n->op >> sh & 255) t[k++] = (char)(n->op >> sh & 255);
        e2(bin_op(n->op), site(intern(t, k), 1, flags)); break;
    }
    case N_NOT: emit(n->a, 1); e1(OP_NOT); break;
    case N_AND: case N_OR: {
        emit(n->a, 1);
        if (!want) { int j = jump(n->k == N_AND ? OP_JMPF : OP_JMPT); emit(n->b, 0); here(j); cur_line = line; return; }
        int j = jump(n->k == N_AND ? OP_JMPF_KEEP : OP_JMPT_KEEP); emit(n->b, 1); here(j); break;
    }
    case N_INDEX: {
        int flags = n->a->k == N_SELF ? S_SELF : 0;
        emit(n->a, 1); for (int i = 0; i < n->n; i++) emit(n->xs[i], 1);
        cur_line = n->line; e2(n->n == 1 ? OP_INDEX : OP_SEND, site(sym("[]"), n->n, flags)); break;
    }
    case N_ASSIGN: emit_assign(n->a, n->b, want, n->flag); cur_line = line; return;
    case N_MASSIGN: emit_assign(n, n->b, want, 0); cur_line = line; return;
    case N_SEQ:
        for (int i = 0; i < n->n; i++) emit(n->xs[i], want && i == n->n - 1);
        if (want && !n->n) e1(OP_NIL);
        cur_line = line; return;
    case N_IF: {
        Node *c = n->a; int op = OP_JMPF;
        while (c->k == N_NOT) { c = c->a; op = op == OP_JMPF ? OP_JMPT : OP_JMPF; }
        emit(c, 1); int j = jump(op); emit(n->b, want);
        if (want || n->c) { int k = jump(OP_JMP); here(j); emit(n->c, want); here(k); } else here(j);
        cur_line = line; return;
    }
    case N_WHILE: {
        Loop l = {loop, F, cbn, F->try_depth, 0, 0}; loop = &l;
        emit(n->a, 1); int j = jump(OP_JMPF); emit(n->b, 0); e2(OP_LOOP, l.start); here(j);
        for (int i = 0; i < l.nbrk; i++) here(l.brk[i]);
        loop = l.up; if (want) e1(OP_NIL);
        cur_line = line; return;
    }
    case N_CASE: {
        int *ends = 0, nends = 0;
        if (n->a) { emit(n->a, 1); set_var(n->var); }
        for (int i = 0; i < n->n; i++) {
            Node *w = n->xs[i]; int *hits = 0, nhits = 0;
            for (int k = 0; k < w->n; k++) {
                emit(w->xs[k], 1);
                if (n->a) { get_var(n->var); cur_line = w->xs[k]->line; send("===", 1); }
                PUSH(hits, nhits, jump(OP_JMPT));
            }
            int skip = jump(OP_JMP);
            for (int k = 0; k < nhits; k++) here(hits[k]);
            emit(w->b, want); PUSH(ends, nends, jump(OP_JMP)); here(skip);
        }
        emit(n->b, want);
        for (int i = 0; i < nends; i++) here(ends[i]);
        cur_line = line; return;
    }
    case N_BEGIN: {
        int *ends = 0, nends = 0, t = jump(OP_TRY);
        F->try_depth++; emit(n->a, want && !n->b); F->try_depth--; e1(OP_ENDTRY);
        if (n->b) emit(n->b, want);
        PUSH(ends, nends, jump(OP_JMP)); here(t); set_var(n->var);
        int caught_all = 0;
        for (int i = 0; i < n->n; i++) {
            Node *r = n->xs[i]; int *hits = 0, nhits = 0, skip = -1;
            for (int k = 0; k < r->n; k++) { emit(r->xs[k], 1); get_var(n->var); send("===", 1); PUSH(hits, nhits, jump(OP_JMPT)); }
            if (r->n) skip = jump(OP_JMP); else caught_all = 1;
            for (int k = 0; k < nhits; k++) here(hits[k]);
            if (r->var) { get_var(n->var); set_var(r->var); }
            emit(r->b, want); PUSH(ends, nends, jump(OP_JMP));
            if (skip >= 0) here(skip);
        }
        if (!caught_all) { get_var(n->var); e1(OP_RAISE); }
        for (int i = 0; i < nends; i++) here(ends[i]);
        cur_line = line; return;
    }
    case N_RETURN: {
        Fn *home = F; while (home->is_block && !home->is_lambda) home = home->parent;
        emit(n->a, 1);
        if (home->ret) {
            if (home->ret->special == T_VOID) { e1(OP_POP); e1(OP_NIL); }
            else emit_check(home->ret, 2, home->meth ? home->meth->sym : 0);
        }
        e1(home == F ? OP_RET : OP_RETHOME); cur_line = line; return;
    }
    case N_BREAK: case N_NEXT:
        if (loop && loop->fn == F) {
            emit(n->a, 0);
            for (int i = loop->tries; i < F->try_depth; i++) e1(OP_ENDTRY);
            if (n->k == N_NEXT) e2(OP_LOOP, loop->start); else PUSH(loop->brk, loop->nbrk, jump(OP_JMP));
        } else if (F->is_block) { emit(n->a, 1); e1(n->k == N_NEXT || F->is_lambda ? OP_RET : OP_BREAK); }
        else oops(n, n->k == N_BREAK ? "'break'" : "'next'", " only works in a loop or a block", 0, 0, 0);
        cur_line = line; return;
    case N_LAMBDA: emit_block(n->fn); break;
    }
    if (!want) e1(OP_POP);
    cur_line = line;
}

static void finish_fn(Fn *f) {
    int *cb0 = cb, *cl0 = cl, cbn0 = cbn, cln0 = cln, line0 = cur_line; Fn *F0 = F; Class *lex0 = lex_class; Loop *loop0 = loop;
    cb = cl = 0; cbn = cln = 0; cur_line = f->line; F = f; lex_class = f->cls; loop = 0;
    for (int i = 0; i < f->nvars; i++) if (f->vars[i]->captured) e2(OP_BOX, f->vars[i]->slot);
    for (int i = 0; i < f->nparams; i++) {
        Param *p = &f->params[i];
        if (p->dflt) { e2(OP_ARGGIVEN, i); int j = jump(OP_JMPT); emit(p->dflt, 1); set_var(p->var); here(j); }
        if (p->type && checkable(p->type)) {
            int id = check_id(p->type, 0, p->var->sym);
            if (p->var->captured) { get_var(p->var); e2(OP_CHECK, id); e1(OP_POP); } else e3(OP_CHECKP, p->var->slot, id);
        }
    }
    if (f->blkparam) { e1(OP_BLKARG); set_var(f->blkparam); }
    int is_void = f->ret && f->ret->special == T_VOID;
    emit(f->body, !is_void); if (is_void) e1(OP_NIL);
    cur_line = f->line;
    if (f->ret && !is_void) emit_check(f->ret, 2, f->meth ? f->meth->sym : 0);
    e1(OP_RET);
    f->code = cb; f->lines = cl; f->ncode = cbn;
    cb = cb0; cl = cl0; cbn = cbn0; cln = cln0; cur_line = line0; F = F0; lex_class = lex0; loop = loop0;
}

/* ---- the heap: size-class free lists, mark and sweep ----
 * Collection only happens in run(), between instructions, so primitives can
 * hold on to objects in C variables. Permanent objects are born marked. */

#define HEAP (1u << 30)
static char heap[HEAP] __attribute__((aligned(16))); static usize heapn;
static u32 freelist[64];           /* heap offset / 8 + 1 */
static usize live_bytes, next_gc = 64u << 20;
#define SMALL 33                   /* classes 1..32 are multiples of 8 bytes; then powers of two from 512 */
static usize sc_size(int sc) { return sc < SMALL ? (usize)sc * 8 : (usize)512 << (sc - SMALL); }

static void *alloc(Class *c, int kind, usize n) {
    int sc = SMALL;
    if (n <= 256) sc = (int)((n + 7) / 8); else while (sc_size(sc) < n) sc++;
    if (sc < 2) sc = 2;
    usize size = sc_size(sc); Obj *o;
    if (freelist[sc]) { o = (Obj *)(heap + (usize)(freelist[sc] - 1) * 8); freelist[sc] = ((u32 *)o)[2]; }
    else {
        if (size > HEAP - heapn) { puts0("out of memory\n"); quit(); }
        o = (Obj *)(heap + heapn); heapn += size;
    }
    live_bytes += size;
    memset(o, 0, size <= 256 ? size : n);
    o->cls = c ? c->id : 0; o->kind = (u8)kind; o->sc = (u8)sc; o->pad = 1;       /* pad: in use */
    return o;
}

static V stack[1 << 22]; static int sp;
#define MAXSTACK ((1 << 22) - 4096)
enum { FR_CTOR = 1, FR_DISCARD = 2 };
typedef struct { Fn *fn; const int *ip; Block *clo; V self, blk; int bp, argc, flags; u32 serial; } Frame;
#define MAXFRAMES (1 << 19)
static Frame frames[MAXFRAMES]; static int fp = -1; static u32 serial;
typedef struct { int frame, sp, ip; } Handler;
static Handler handlers[1 << 16]; static int hp;
static V exc;

static u32 marks[48u << 20]; static u32 nmarks;
static void mark(V v) {
    if (!IS_OBJ(v)) return;
    Obj *o = PTR(Obj, v); if (o->mark) return;
    o->mark = 1; if (o->kind == K_STRING || o->kind == K_RAW) return;
    if (nmarks == sizeof marks / sizeof *marks) { puts0("out of memory (marking)\n"); quit(); }
    marks[nmarks++] = (u32)(((char *)o - heap) / 8);
}
COLD static void gc(void) {
    for (int i = 0; i < sp; i++) mark(stack[i]);
    for (int i = 0; i <= fp; i++) { mark(frames[i].self); mark(frames[i].blk); if (frames[i].clo) mark(OBJV(frames[i].clo)); }
    for (int i = 0; i < nclasses; i++) for (int k = 0; k < classes[i]->nstatics; k++) mark(classes[i]->statics[k].v);
    mark(exc);
    while (nmarks) {
        Obj *o = (Obj *)(heap + (usize)marks[--nmarks] * 8);
        switch (o->kind) {
        case K_OBJECT: for (int i = 0, n = classes[o->cls]->nslots; i < n; i++) mark(((Inst *)o)->f[i]); break;
        case K_ARRAY: mark(((Arr *)o)->buf); break;
        case K_BUF: for (int i = 0; i < ((Vec *)o)->n; i++) mark(((Vec *)o)->v[i]); break;
        case K_HASH: { Hash *h = (Hash *)o; mark(h->entries); mark(h->index); mark(h->dflt); break; }
        case K_CELL: mark(((Cell *)o)->v); break;
        case K_BLOCK: { Block *b = (Block *)o; mark(b->self); mark(b->blk); for (int i = 0; i < b->nup; i++) mark(b->up[i]); break; }
        }
    }
    memset(freelist, 0, sizeof freelist); live_bytes = 0;
    for (usize p = 0; p < heapn;) {
        Obj *o = (Obj *)(heap + p); usize size = sc_size(o->sc);
        if (o->mark && o->pad) { o->mark = 0; live_bytes += size; }
        else { o->pad = 0; o->mark = 0; ((u32 *)o)[2] = freelist[o->sc]; freelist[o->sc] = (u32)(p / 8) + 1; }
        p += size;
    }
    next_gc = live_bytes * 2;
#ifndef GC_MIN
#define GC_MIN (64u << 20)
#endif
    if (next_gc < GC_MIN) next_gc = GC_MIN;
}

/* ---- making and inspecting objects ---- */

static Class *class_of(V v) {
    if (IS_INT(v)) return C_Integer;
    if (IS_OBJ(v)) return classes[PTR(Obj, v)->cls];
    if (IS_SYM(v)) return C_Symbol;
    return v == NIL ? C_NilClass : C_Boolean;
}
static int kind_of(V v) { return IS_OBJ(v) ? PTR(Obj, v)->kind : -1; }
#define IS_STR(v) (kind_of(v) == K_STRING)
#define IS_ARR(v) (kind_of(v) == K_ARRAY)
#define STR(v) PTR(Str, v)
#define ARR(v) PTR(Arr, v)
#define AT(a, i) (PTR(Vec, (a)->buf)->v[(a)->start + (i)])

static Str *new_str(int n) { Str *s = alloc(C_String, K_STRING, sizeof(Str) + (usize)n + 1); s->len = n; return s; }
COLD static V str(const char *p, int n) {
    static V chars[256];
    if (n == 1) { u8 c = (u8)*p; if (!chars[c]) chars[c] = perm_string(p, 1); return chars[c]; }
    Str *s = new_str(n); memcpy(s->s, p, (usize)n); return OBJV(s);
}
static V str0(const char *p) { return str(p, slen(p)); }
static Vec *new_vec(int n) { Vec *v = alloc(0, K_BUF, sizeof(Vec) + sizeof(V) * (usize)n); v->n = n; return v; }
COLD static Arr *new_arr(int n) { Vec *v = new_vec(n < 2 ? 2 : n); Arr *a = alloc(C_Array, K_ARRAY, sizeof(Arr)); a->buf = OBJV(v); a->len = n; return a; }
static void arr_reserve(Arr *a, int n) {        /* room for n elements */
    Vec *v = PTR(Vec, a->buf); if (a->start + n <= v->n) return;
    Vec *w = new_vec(n * 2); memcpy(w->v, v->v + a->start, sizeof(V) * (usize)a->len); a->buf = OBJV(w); a->start = 0;
}
static void push(Arr *a, V x) { arr_reserve(a, a->len + 1); AT(a, a->len) = x; a->len++; }

static V new_exception(Class *c, V msg) { Inst *e = alloc(c, K_OBJECT, sizeof(Inst) + sizeof(V) * (usize)c->nslots); e->f[0] = msg; return OBJV(e); }
/* Raise from C: the caller returns UNDEF. Pieces are joined to make the message. */
COLD static V raise_(const char *cls, const char *a, const char *b, const char *c, const char *d, const char *e) {
    static char t[4096]; int n = 0; const char *p[] = {a, b, c, d, e};
    for (int i = 0; i < 5; i++) if (p[i]) for (const char *s = p[i]; *s && n < (int)sizeof t; s++) t[n++] = *s;
    exc = new_exception(class_of_sym[sym(cls)], str(t, n)); return UNDEF;
}
COLD static const char *describe(V v) {               /* "nil", "an Integer", "a Robot" */
    static char t[2][300]; static int which; char *o = t[which ^= 1]; int n = 0;
    if (v == NIL) return "nil";
    if (kind_of(v) == K_CLASS) { const char *p = "the class "; while (*p) o[n++] = *p++; }
    const char *c = NAME(kind_of(v) == K_CLASS ? PTR(ClassObj, v)->cls->sym : class_of(v)->sym);
    if (!n) { o[n++] = 'a'; if (*c == 'A' || *c == 'E' || *c == 'I' || *c == 'O') o[n++] = 'n'; o[n++] = ' '; }
    while (*c && n < 299) o[n++] = *c++;
    o[n] = 0; return o;
}
static const char *num0(I v) { static char t[3][24]; static int w; w = (w + 1) % 3; t[w][fmt_int(t[w], v)] = 0; return t[w]; }

static int type_ok(V v, Type *t) {
    int c = class_of(v)->id;
    for (; t; t = t->alt) if (t->special || (v == NIL && t->nullable) || isa[c][t->cls->id]) return 1;
    return 0;
}
COLD static void type_name(Buf *b, Type *t) {
    for (; t; t = t->alt) {
        bstr(b, NAME(t->sym));
        if (t->nargs) { bchar(b, '('); for (int i = 0; i < t->nargs; i++) { if (i) bstr(b, ", "); type_name(b, t->args[i]); } bchar(b, ')'); }
        if (t->nullable) bchar(b, '?');
        if (t->alt) bstr(b, " | ");
    }
}
static V type_error(Check *c, V v) {
    Buf b = {0}; type_name(&b, c->type); const char *got = describe(v);
    if (c->what == 2) return raise_("TypeError", NAME(c->name), " should return ", b.p, ", but it returned ", got);
    return raise_("TypeError", NAME(c->name), " should be ", b.p, ", but it's ", got);
}

/* ---- hashes: insertion-ordered entries, plus an open-addressing index ----
 * Keys whose class defines its own == or hash are compared in JOOP (see Hash
 * in the prelude), since C can't call back into the interpreter. */

static int native_hash(V v, u32 *h) {            /* 0 if it needs a call to the object's own hash */
    if (IS_STR(v)) { Str *s = STR(v); if (!s->hash) s->hash = hash_bytes(s->s, s->len) | 1; *h = s->hash; return 1; }
    if (IS_ARR(v)) {
        u32 x = 17, y; Arr *a = ARR(v);
        for (int i = 0; i < a->len; i++) { if (!native_hash(AT(a, i), &y)) return 0; x = (x ^ y) * 16777619u; x ^= x >> 13; }
        *h = x; return 1;
    }
    if (IS_OBJ(v) && (class_of(v)->custom_eq || kind_of(v) == K_HASH)) return 0;
    V x = v * 0x9E3779B97F4A7C15ull; *h = (u32)(x >> 32) ^ (u32)x >> 7; return 1;
}
static int native_eq(V a, V b) {
    if (a == b) return 1;
    if (IS_STR(a) && IS_STR(b)) return STR(a)->len == STR(b)->len && same(STR(a)->s, STR(b)->s, STR(a)->len);
    if (IS_ARR(a) && IS_ARR(b)) {
        if (ARR(a)->len != ARR(b)->len) return 0;
        for (int i = 0; i < ARR(a)->len; i++) if (!native_eq(AT(ARR(a), i), AT(ARR(b), i))) return 0;
        return 1;
    }
    return 0;
}
#define ENT(h, i, k) (PTR(Vec, (h)->entries)->v[(i) * 3 + (k)])
static void hash_resize(Hash *h) {
    int cap = 8; while (cap < h->live * 2 + 2) cap *= 2;
    Vec *e = new_vec(cap * 3); Raw *x = alloc(0, K_RAW, sizeof(Raw) + sizeof(int) * (usize)cap * 2); x->n = cap * 2;
    int k = 0;
    for (int i = 0; i < h->used; i++) {
        if (ENT(h, i, 0) == UNDEF) continue;
        for (int j = 0; j < 3; j++) e->v[k * 3 + j] = ENT(h, i, j);
        u32 p = (u32)UNINT(ENT(h, i, 2)) & (u32)(x->n - 1); while (x->x[p]) p = (p + 1) & (u32)(x->n - 1);
        x->x[p] = ++k;
    }
    h->entries = OBJV(e); h->index = OBJV(x); h->used = k;
}
static int hash_probe(Hash *h, u32 hv, int after) {          /* the next entry with this hash, after entry `after` */
    if (!h->index) return -1;
    Raw *x = PTR(Raw, h->index); u32 m = (u32)(x->n - 1), p = hv & m; int seen = after < 0;
    for (; x->x[p]; p = (p + 1) & m) {
        int i = x->x[p] - 1;
        if (seen) { if (ENT(h, i, 2) == INT(hv) && ENT(h, i, 0) != UNDEF) return i; }
        else if (i == after) seen = 1;
    }
    return -1;
}
static int hash_find(Hash *h, V k, u32 hv) {
    for (int i = -1; (i = hash_probe(h, hv, i)) >= 0;) if (native_eq(ENT(h, i, 0), k)) return i;
    return -1;
}
static void hash_add(Hash *h, V k, V v, u32 hv) {
    if (!h->index || h->used * 3 == PTR(Vec, h->entries)->n) hash_resize(h);
    Raw *x = PTR(Raw, h->index); u32 m = (u32)(x->n - 1), p = hv & m; while (x->x[p]) p = (p + 1) & m;
    int i = h->used++; x->x[p] = i + 1; h->live++;
    ENT(h, i, 0) = k; ENT(h, i, 1) = v; ENT(h, i, 2) = INT(hv);
}
static Hash *new_hash(void) { return alloc(C_Hash, K_HASH, sizeof(Hash)); }

#include "diagram.c"

/* ---- primitives: `primitive def` in the prelude declares them; this says what they are ---- */

#define PRIMS(X) \
    X(OBJ_EQ, "Object", "==") X(OBJ_SAME, "Object", "equal?") X(OBJ_CLASS, "Object", "class") X(OBJ_HASH, "Object", "hash") \
    X(OBJ_TO_S, "Object", "to_s") X(OBJ_IS_A, "Object", "is_a?") X(OBJ_RESPOND, "Object", "respond_to?") \
    X(OBJ_WRITE, "Object", "write") X(OBJ_RAISE, "Object", "raise") X(OBJ_SEND, "Object", "send") X(OBJ_FIELDS, "Object", "field_values") \
    X(CLS_NEW, "Class", "new") X(CLS_NAME, "Class", "name") X(CLS_SUPER, "Class", "superclass") X(CLS_EQQ, "Class", "===") \
    X(CLS_ABSTRACT, "Class", "abstract?") X(CLS_SUBS, "Class", "subclasses") \
    X(INT_NEG, "Integer", "-@") X(INT_NOT, "Integer", "~") X(INT_POW, "Integer", "**") X(INT_SHL, "Integer", "<<") X(INT_SHR, "Integer", ">>") \
    X(INT_ADD, "Integer", "+") X(INT_SUB, "Integer", "-") X(INT_MUL, "Integer", "*") X(INT_DIV, "Integer", "/") X(INT_MOD, "Integer", "%") \
    X(INT_LT, "Integer", "<") X(INT_LE, "Integer", "<=") X(INT_GT, "Integer", ">") X(INT_GE, "Integer", ">=") X(INT_CMP, "Integer", "<=>") \
    X(INT_AND, "Integer", "&") X(INT_OR, "Integer", "|") X(INT_XOR, "Integer", "^") X(INT_TO_S, "Integer", "to_s") X(INT_CHR, "Integer", "chr") \
    X(SYM_TO_S, "Symbol", "to_s") \
    X(STR_SIZE, "String", "size") X(STR_ADD, "String", "+") X(STR_MUL, "String", "*") X(STR_CMP, "String", "<=>") X(STR_AT, "String", "[]") \
    X(STR_SPLIT, "String", "split") X(STR_CHARS, "String", "chars") X(STR_STRIP, "String", "strip") X(STR_TO_I, "String", "to_i") \
    X(STR_TO_SYM, "String", "to_sym") X(STR_INDEX, "String", "index") X(STR_ORD, "String", "ord") X(STR_UP, "String", "upcase") \
    X(STR_DOWN, "String", "downcase") X(STR_REV, "String", "reverse") X(STR_GSUB, "String", "gsub") X(STR_DIGIT, "String", "digit?") \
    X(ARR_SIZE, "Array", "size") X(ARR_AT, "Array", "[]") X(ARR_SET, "Array", "[]=") X(ARR_PUSH, "Array", "<<") X(ARR_POP, "Array", "pop") \
    X(ARR_SHIFT, "Array", "shift") X(ARR_UNSHIFT, "Array", "unshift") X(ARR_ADD, "Array", "+") X(ARR_JOIN, "Array", "join_strings") \
    X(ARR_REV, "Array", "reverse") X(ARR_DUP, "Array", "dup") X(ARR_EQ, "Array", "native_eq") X(ARR_HASH, "Array", "native_hash") \
    X(ARR_FILL, "Array", "grow") X(ARR_DELETE, "Array", "delete_at") X(ARR_INSERT, "Array", "insert") \
    X(HASH_SIZE, "Hash", "size") X(HASH_FIND, "Hash", "find_entry") X(HASH_PROBE, "Hash", "probe") X(HASH_KEY, "Hash", "key_at") \
    X(HASH_VALUE, "Hash", "value_at") X(HASH_PUT, "Hash", "put_at") X(HASH_ADD, "Hash", "add_entry") X(HASH_DEL, "Hash", "delete_entry") \
    X(HASH_USED, "Hash", "entries_used") X(HASH_DEFAULT, "Hash", "default") X(HASH_SETDEF, "Hash", "default=") \
    X(PROC_CALL, "Proc", "call") X(STDIN_READ, "STDIN", "read") X(DIAG_TEXT, "ClassDiagram", "text") X(DIAG_SVG, "ClassDiagram", "svg")
enum { P_none,
#define X(id, c, s) P_##id,
PRIMS(X)
#undef X
};
static const struct { const char *cls, *name; } prim_names[] = { {0, 0},
#define X(id, c, s) {c, s},
PRIMS(X)
#undef X
};

/* 64-bit overflow checks by hand: __builtin_mul_overflow needs compiler-rt in wasm32. */
static int mul_ovf(I a, I b, I *r) {
    const I MAX = (I)(~(V)0 >> 1), MIN = -MAX - 1;
    if (a > 0 ? (b > 0 ? a > MAX / b : b < MIN / a) : (b > 0 ? a < MIN / b : a != 0 && b < MAX / a)) return 1;
    *r = (I)((V)a * (V)b); return 0;
}
#define FITS(i) ((i) >= -(I)((V)1 << 62) && (i) < (I)((V)1 << 62))
static V overflow(void) { return raise_("RangeError", "integer overflow (JOOP integers have 63 bits)", 0, 0, 0, 0); }
static V int_result(I r) { return FITS(r) ? INT(r) : overflow(); }

static V arith(int p, V x, V y) {
    I a = UNINT(x), b = UNINT(y), r;
    switch (p) {
    case P_INT_ADD: return int_result(a + b);
    case P_INT_SUB: return int_result(a - b);
    case P_INT_MUL: return mul_ovf(a, b, &r) ? overflow() : int_result(r);
    case P_INT_DIV: case P_INT_MOD: {           /* rounds down, as in Ruby */
        if (!b) return raise_("ZeroDivisionError", "divided by 0", 0, 0, 0, 0);
        I q = a / b, m = a % b; if (m && (m < 0) != (b < 0)) { q--; m += b; }
        return p == P_INT_DIV ? int_result(q) : INT(m);
    }
    case P_INT_LT: return BOOL(a < b); case P_INT_LE: return BOOL(a <= b);
    case P_INT_GT: return BOOL(a > b); case P_INT_GE: return BOOL(a >= b);
    case P_INT_CMP: return INT(a < b ? -1 : a > b);
    case P_INT_AND: return INT(a & b); case P_INT_OR: return INT(a | b); case P_INT_XOR: return INT(a ^ b);
    case P_INT_SHL: case P_INT_SHR:
        if (p == P_INT_SHR) b = -b;
        if (b <= 0) return INT(b <= -63 ? (a < 0 ? -1 : 0) : a >> -b);
        if (!a) return INT(0);
        return b > 62 || mul_ovf(a, (I)((V)1 << (b > 61 ? 61 : b)), &r) || b > 61 ? overflow() : int_result(r);
    case P_INT_POW: {
        if (b < 0) return raise_("ArgumentError", "a negative exponent doesn't give an integer", 0, 0, 0, 0);
        I z = 1;
        while (b) { if (b & 1 && mul_ovf(z, a, &z)) return overflow(); b >>= 1; if (b && mul_ovf(a, a, &a)) return overflow(); }
        return int_result(z);
    }
    }
    return NIL;
}

COLD static V need(V v, const char *cls, const char *who) {
    return raise_("TypeError", who, " needs ", cls, ", not ", describe(v));
}
/* Turn (start[, length]) or a range into a slice of something of size n. 0: out of range (nil). -1: raised. */
static int slice(V *a, int argc, int n, I *from, I *len) {
    if (argc == 2) {
        if (!IS_INT(a[1]) || !IS_INT(a[2])) { need(IS_INT(a[1]) ? a[2] : a[1], "an Integer", "[]"); return -1; }
        *from = UNINT(a[1]); *len = UNINT(a[2]);
    } else {
        Inst *r = PTR(Inst, a[1]);
        if (!IS_INT(r->f[0]) || !(IS_INT(r->f[1]) || r->f[1] == NIL)) { need(a[1], "a Range of Integers", "[]"); return -1; }
        I lo = UNINT(r->f[0]), hi = r->f[1] == NIL ? n - 1 : UNINT(r->f[1]);
        if (lo < 0) lo += n;
        if (hi < 0) hi += n;
        if (r->f[1] != NIL && TRUTHY(r->f[2])) hi--;
        *from = lo; *len = hi - lo + 1;
        if (*len < 0) *len = 0;
    }
    if (*from < 0) *from += n;
    if (*from < 0 || *from > n || *len < 0) return 0;
    if (*len > n - *from) *len = n - *from;
    return 1;
}
static Class *C_Range;
static int is_space(int c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }
static int find_str(Str *s, Str *t, int from) {
    for (int i = from; i + t->len <= s->len; i++) if (same(s->s + i, t->s, t->len)) return i;
    return -1;
}

/* a[0] is self. Returns UNDEF after raising. */
static V prim(int p, V *a, int argc) {
    switch (p) {
    case P_OBJ_EQ: return BOOL(native_eq(a[0], a[1]));
    case P_OBJ_SAME: return BOOL(a[0] == a[1]);
    case P_OBJ_CLASS: return class_of(a[0])->obj;
    case P_OBJ_HASH: { u32 h = 0; if (!native_hash(a[0], &h)) h = (u32)(a[0] >> 3) * 2654435761u; return INT(h); }
    case P_OBJ_TO_S: {
        if (a[0] == TRUE || a[0] == FALSE) return str0(a[0] == TRUE ? "true" : "false");
        const char *n = NAME(class_of(a[0])->sym); int k = slen(n); Str *s = new_str(k + 3);
        s->s[0] = '#'; s->s[1] = '<'; memcpy(s->s + 2, n, (usize)k); s->s[k + 2] = '>'; return OBJV(s);
    }
    case P_OBJ_IS_A: if (kind_of(a[1]) != K_CLASS) return need(a[1], "a class", "is_a?");
        return BOOL(isa[class_of(a[0])->id][PTR(ClassObj, a[1])->cls->id]);
    case P_CLS_EQQ: return BOOL(isa[class_of(a[1])->id][PTR(ClassObj, a[0])->cls->id]);
    case P_OBJ_RESPOND: {
        if (!IS_SYM(a[1])) return need(a[1], "a Symbol", "respond_to?");
        Method *m = kind_of(a[0]) == K_CLASS ? find_static(PTR(ClassObj, a[0])->cls, UNSYM(a[1])) : find_method(class_of(a[0]), UNSYM(a[1]));
        return BOOL(m && m->vis == PUBLIC);
    }
    case P_OBJ_WRITE: if (!IS_STR(a[1])) return need(a[1], "a String", "write");
        write(STR(a[1])->s, STR(a[1])->len); return NIL;
    case P_OBJ_FIELDS: {
        Arr *r = new_arr(0); if (kind_of(a[0]) != K_OBJECT) return OBJV(r);
        Class *chain[64]; int n = 0; for (Class *c = class_of(a[0]); c && n < 64; c = c->super) chain[n++] = c;
        while (n--) for (int i = 0; i < chain[n]->nfields; i++) {
            Arr *e = new_arr(2); AT(e, 0) = str0(NAME(chain[n]->fields[i].sym) + 1); AT(e, 1) = PTR(Inst, a[0])->f[chain[n]->fields[i].slot]; push(r, OBJV(e));
        }
        return OBJV(r);
    }
    case P_CLS_NAME: return str0(NAME(PTR(ClassObj, a[0])->cls->sym));
    case P_CLS_SUPER: { Class *c = PTR(ClassObj, a[0])->cls->super; return c ? c->obj : NIL; }
    case P_CLS_ABSTRACT: return BOOL(PTR(ClassObj, a[0])->cls->is_abstract);
    case P_CLS_SUBS: {
        Arr *r = new_arr(0); Class *c = PTR(ClassObj, a[0])->cls;
        for (int i = 0; i < nclasses; i++) if (classes[i]->super == c && !classes[i]->is_iface) push(r, classes[i]->obj);
        return OBJV(r);
    }
    case P_INT_NEG: return int_result(-UNINT(a[0]));
    case P_INT_NOT: return INT(~UNINT(a[0]));
    case P_INT_ADD: case P_INT_SUB: case P_INT_MUL: case P_INT_DIV: case P_INT_MOD: case P_INT_LT: case P_INT_LE: case P_INT_GT:
    case P_INT_GE: case P_INT_AND: case P_INT_OR: case P_INT_XOR: case P_INT_SHL: case P_INT_SHR: case P_INT_POW: case P_INT_CMP:
        if (!IS_INT(a[1])) return need(a[1], "an Integer", prim_names[p].name);
        return arith(p, a[0], a[1]);
    case P_INT_TO_S: {
        I b = argc ? UNINT(a[1]) : 10; if (b == 10) { char t[24]; return str(t, fmt_int(t, UNINT(a[0]))); }
        if (b < 2 || b > 36) return raise_("ArgumentError", "the base must be from 2 to 36", 0, 0, 0, 0);
        char t[70]; int n = 70; I v = UNINT(a[0]); V u = v < 0 ? (V)-v : (V)v;
        do t[--n] = "0123456789abcdefghijklmnopqrstuvwxyz"[u % (V)b]; while (u /= (V)b);
        if (v < 0) t[--n] = '-';
        return str(t + n, 70 - n);
    }
    case P_INT_CHR: { char c = (char)UNINT(a[0]); return str(&c, 1); }
    case P_SYM_TO_S: return str(NAME(UNSYM(a[0])), syms[UNSYM(a[0])].n);

    case P_STR_SIZE: return INT(STR(a[0])->len);
    case P_STR_ADD: {
        if (!IS_STR(a[1])) return need(a[1], "a String", "String#+");
        Str *x = STR(a[0]), *y = STR(a[1]), *s = new_str(x->len + y->len);
        memcpy(s->s, x->s, (usize)x->len); memcpy(s->s + x->len, y->s, (usize)y->len); return OBJV(s);
    }
    case P_STR_MUL: {
        if (!IS_INT(a[1]) || UNINT(a[1]) < 0) return need(a[1], "a count", "String#*");
        Str *x = STR(a[0]); I n = UNINT(a[1]); if (n * x->len > (1 << 28)) return raise_("ArgumentError", "the string is too long", 0, 0, 0, 0);
        Str *s = new_str((int)n * x->len); for (I i = 0; i < n; i++) memcpy(s->s + i * x->len, x->s, (usize)x->len);
        return OBJV(s);
    }
    case P_STR_CMP: {
        if (!IS_STR(a[1])) return need(a[1], "a String", "String#<=>");
        Str *x = STR(a[0]), *y = STR(a[1]); int n = x->len < y->len ? x->len : y->len;
        for (int i = 0; i < n; i++) if (x->s[i] != y->s[i]) return INT((u8)x->s[i] < (u8)y->s[i] ? -1 : 1);
        return INT(x->len < y->len ? -1 : x->len > y->len);
    }
    case P_STR_AT: {
        Str *s = STR(a[0]); I i, n;
        if (argc == 1 && IS_INT(a[1])) { i = UNINT(a[1]); if (i < 0) i += s->len; return i < 0 || i >= s->len ? NIL : str(s->s + i, 1); }
        if (argc == 1 && class_of(a[1]) != C_Range) return need(a[1], "an Integer or a Range", "String#[]");
        int ok = slice(a, argc, s->len, &i, &n); return ok < 0 ? UNDEF : ok ? str(s->s + i, (int)n) : NIL;
    }
    case P_STR_SPLIT: {                        /* no argument: on runs of whitespace */
        Str *s = STR(a[0]); Arr *r = new_arr(0);
        if (!argc) {
            for (int i = 0; i < s->len;) {
                while (i < s->len && is_space(s->s[i])) i++;
                int k = i; while (i < s->len && !is_space(s->s[i])) i++;
                if (i > k) push(r, str(s->s + k, i - k));
            }
            return OBJV(r);
        }
        if (!IS_STR(a[1])) return need(a[1], "a String", "split");
        Str *t = STR(a[1]); if (!t->len) return prim(P_STR_CHARS, a, 0);
        for (int i = 0;;) { int k = find_str(s, t, i); push(r, str(s->s + i, (k < 0 ? s->len : k) - i)); if (k < 0) break; i = k + t->len; }
        while (r->len && STR(AT(r, r->len - 1))->len == 0) r->len--;       /* as Ruby: no empty strings at the end */
        return OBJV(r);
    }
    case P_STR_CHARS: { Str *s = STR(a[0]); Arr *r = new_arr(s->len); for (int i = 0; i < s->len; i++) AT(r, i) = str(s->s + i, 1); return OBJV(r); }
    case P_STR_STRIP: { Str *s = STR(a[0]); int i = 0, j = s->len; while (i < j && is_space(s->s[i])) i++; while (j > i && is_space(s->s[j - 1])) j--; return str(s->s + i, j - i); }
    case P_STR_TO_I: {
        Str *s = STR(a[0]); int i = 0, neg = 0; I v = 0; while (i < s->len && is_space(s->s[i])) i++;
        if (i < s->len && (s->s[i] == '-' || s->s[i] == '+')) neg = s->s[i++] == '-';
        for (; i < s->len && is_digit(s->s[i]); i++) if (mul_ovf(v, 10, &v) || !FITS(v += s->s[i] - '0')) return overflow();
        return INT(neg ? -v : v);
    }
    case P_STR_TO_SYM: return SYMV(intern(STR(a[0])->s, STR(a[0])->len));
    case P_STR_INDEX: {
        if (!IS_STR(a[1])) return need(a[1], "a String", "index");
        int i = find_str(STR(a[0]), STR(a[1]), argc > 1 && UNINT(a[2]) > 0 ? (int)UNINT(a[2]) : 0); return i < 0 ? NIL : INT(i);
    }
    case P_STR_ORD: return STR(a[0])->len ? INT((u8)STR(a[0])->s[0]) : raise_("ArgumentError", "an empty string has no first character", 0, 0, 0, 0);
    case P_STR_UP: case P_STR_DOWN: case P_STR_REV: {
        Str *s = STR(a[0]), *r = new_str(s->len);
        for (int i = 0; i < s->len; i++) {
            char c = s->s[p == P_STR_REV ? s->len - 1 - i : i];
            if (p == P_STR_UP && c >= 'a' && c <= 'z') c = (char)(c - 32);
            if (p == P_STR_DOWN && c >= 'A' && c <= 'Z') c = (char)(c + 32);
            r->s[i] = c;
        }
        return OBJV(r);
    }
    case P_STR_GSUB: {
        if (!IS_STR(a[1]) || !IS_STR(a[2]) || !STR(a[1])->len) return need(IS_STR(a[1]) ? a[2] : a[1], "two Strings", "gsub");
        Str *s = STR(a[0]), *f = STR(a[1]), *t = STR(a[2]); int n = 0;
        for (int i = 0; (i = find_str(s, f, i)) >= 0; i += f->len) n++;
        Str *r = new_str(s->len + n * (t->len - f->len)); char *o = r->s;
        for (int i = 0;;) {
            int k = find_str(s, f, i), e = k < 0 ? s->len : k; memcpy(o, s->s + i, (usize)(e - i)); o += e - i;
            if (k < 0) break;
            memcpy(o, t->s, (usize)t->len); o += t->len; i = k + f->len;
        }
        return OBJV(r);
    }
    case P_STR_DIGIT: { Str *s = STR(a[0]); for (int i = 0; i < s->len; i++) if (!is_digit(s->s[i])) return FALSE; return BOOL(s->len); }

    case P_ARR_SIZE: return INT(ARR(a[0])->len);
    case P_ARR_AT: {
        Arr *x = ARR(a[0]); I i, n;
        if (argc == 1 && IS_INT(a[1])) { i = UNINT(a[1]); if (i < 0) i += x->len; return i < 0 || i >= x->len ? NIL : AT(x, i); }
        if (argc == 1 && class_of(a[1]) != C_Range) return need(a[1], "an Integer or a Range", "Array#[]");
        int ok = slice(a, argc, x->len, &i, &n); if (ok <= 0) return ok ? UNDEF : NIL;
        Arr *r = new_arr((int)n); for (int k = 0; k < n; k++) AT(r, k) = AT(x, i + k);
        return OBJV(r);
    }
    case P_ARR_SET: {
        if (!IS_INT(a[1])) return need(a[1], "an Integer", "Array#[]=");
        Arr *x = ARR(a[0]); I i = UNINT(a[1]); if (i < 0) i += x->len;
        if (i < 0 || i > (1 << 26)) return raise_("IndexError", "index ", num0(UNINT(a[1])), " is out of range", 0, 0);
        if (i >= x->len) { arr_reserve(x, (int)i + 1); while (x->len <= i) { AT(x, x->len) = NIL; x->len++; } }
        AT(x, i) = a[2]; return a[2];
    }
    case P_ARR_PUSH: push(ARR(a[0]), a[1]); return a[0];
    case P_ARR_POP: { Arr *x = ARR(a[0]); if (!x->len) return NIL; x->len--; V v = AT(x, x->len); AT(x, x->len) = NIL; return v; }
    case P_ARR_SHIFT: { Arr *x = ARR(a[0]); if (!x->len) return NIL; V v = AT(x, 0); AT(x, 0) = NIL; x->start++; x->len--; return v; }
    case P_ARR_INSERT: case P_ARR_UNSHIFT: {
        Arr *x = ARR(a[0]); I i = 0; V v = a[1];
        if (p == P_ARR_INSERT) { if (!IS_INT(a[1])) return need(a[1], "an Integer", "insert"); i = UNINT(a[1]); v = a[2]; }
        if (i < 0) i += x->len + 1;
        if (i < 0 || i > x->len) return raise_("IndexError", "index ", num0(i), " is out of range", 0, 0);
        if (i == 0 && x->start) x->start--, x->len++;
        else { push(x, NIL); memmove(&AT(x, i + 1), &AT(x, i), sizeof(V) * (usize)(x->len - 1 - i)); }
        AT(x, i) = v; return a[0];
    }
    case P_ARR_DELETE: {
        Arr *x = ARR(a[0]); I i = IS_INT(a[1]) ? UNINT(a[1]) : -1; if (i < 0) i += x->len;
        if (i < 0 || i >= x->len) return NIL;
        V v = AT(x, i); memmove(&AT(x, i), &AT(x, i + 1), sizeof(V) * (usize)(x->len - 1 - i)); x->len--; return v;
    }
    case P_ARR_ADD: {
        if (!IS_ARR(a[1])) return need(a[1], "an Array", "Array#+");
        Arr *x = ARR(a[0]), *y = ARR(a[1]), *r = new_arr(x->len + y->len);
        for (int i = 0; i < x->len; i++) AT(r, i) = AT(x, i);
        for (int i = 0; i < y->len; i++) AT(r, x->len + i) = AT(y, i);
        return OBJV(r);
    }
    case P_ARR_JOIN: {                         /* every element is already a String */
        Arr *x = ARR(a[0]); Str *sep = STR(a[1]); int n = 0;
        for (int i = 0; i < x->len; i++) n += STR(AT(x, i))->len + (i ? sep->len : 0);
        Str *r = new_str(n); char *o = r->s;
        for (int i = 0; i < x->len; i++) {
            if (i) { memcpy(o, sep->s, (usize)sep->len); o += sep->len; }
            Str *s = STR(AT(x, i)); memcpy(o, s->s, (usize)s->len); o += s->len;
        }
        return OBJV(r);
    }
    case P_ARR_REV: case P_ARR_DUP: {
        Arr *x = ARR(a[0]), *r = new_arr(x->len);
        for (int i = 0; i < x->len; i++) AT(r, i) = AT(x, p == P_ARR_DUP ? i : x->len - 1 - i);
        return OBJV(r);
    }
    case P_ARR_FILL: {                         /* grow(n, v): push v until there are n */
        if (!IS_INT(a[1]) || UNINT(a[1]) < 0 || UNINT(a[1]) > (1 << 26)) return need(a[1], "a size", "Array.new");
        Arr *x = ARR(a[0]); int n = (int)UNINT(a[1]); arr_reserve(x, n); for (; x->len < n; x->len++) AT(x, x->len) = a[2];
        return a[0];
    }
    case P_ARR_EQ: {                           /* nil: ask the elements */
        u32 h, g; if (!IS_ARR(a[1])) return FALSE;
        if (native_hash(a[0], &h) && native_hash(a[1], &g)) return BOOL(h == g && native_eq(a[0], a[1]));
        return NIL;
    }
    case P_ARR_HASH: { u32 h; return native_hash(a[0], &h) ? INT(h) : NIL; }

    case P_HASH_SIZE: return INT(PTR(Hash, a[0])->live);
    case P_HASH_FIND: { u32 h; return native_hash(a[1], &h) ? INT(hash_find(PTR(Hash, a[0]), a[1], h)) : NIL; }
    case P_HASH_PROBE: return INT(hash_probe(PTR(Hash, a[0]), (u32)UNINT(a[1]), (int)UNINT(a[2])));
    case P_HASH_KEY: { V k = ENT(PTR(Hash, a[0]), UNINT(a[1]), 0); return k; }
    case P_HASH_VALUE: return ENT(PTR(Hash, a[0]), UNINT(a[1]), 1);
    case P_HASH_PUT: return ENT(PTR(Hash, a[0]), UNINT(a[1]), 1) = a[2];
    case P_HASH_ADD: hash_add(PTR(Hash, a[0]), a[1], a[2], (u32)UNINT(a[3])); return a[2];
    case P_HASH_DEL: { Hash *h = PTR(Hash, a[0]); I i = UNINT(a[1]); V v = ENT(h, i, 1); ENT(h, i, 0) = UNDEF; ENT(h, i, 1) = NIL; h->live--; return v; }
    case P_HASH_USED: {                        /* the next live entry at or after i, or -1 */
        Hash *h = PTR(Hash, a[0]); I i = UNINT(a[1]); while (i < h->used && ENT(h, i, 0) == UNDEF) i++;
        return INT(i < h->used ? i : -1);
    }
    case P_HASH_DEFAULT: return PTR(Hash, a[0])->dflt;
    case P_HASH_SETDEF: return PTR(Hash, a[0])->dflt = a[1];
    case P_STDIN_READ: {
        static V text; if (text == NIL) { const char *s; int n; plat_input(&s, &n); text = perm_string(s, n); }
        return text;
    }
    case P_DIAG_TEXT: { Buf b = {0}; draw_diagram(&b, 0); return str(b.p, b.n); }
    case P_DIAG_SVG: { Buf b = {0}; draw_diagram(&b, 1); return str(b.p, b.n); }
    }
    return NIL;
}

/* ---- running ---- */

static int line_at(Frame *f) { int i = (int)(f->ip - f->fn->code) - 1; return f->fn->lines[i < 0 ? 0 : i]; }
static void where(Buf *b, Frame *f) {
    bstr(b, f->fn->file->name); bchar(b, ':'); bint(b, line_at(f)); bstr(b, ": ");
}
_Noreturn static void uncaught(void) {
    Buf b = {0}; int top = fp; while (top > 0 && frames[top].fn->file->is_prelude) top--;
    if (fp >= 0) where(&b, &frames[top]);
    V msg = PTR(Inst, exc)->f[0];
    if (IS_STR(msg)) bput(&b, STR(msg)->s, STR(msg)->len);
    bstr(&b, " ("); bstr(&b, NAME(class_of(exc)->sym)); bstr(&b, ")\n");
    int shown = 0;
    for (int i = top; i >= 0; i--) {
        Fn *f = frames[i].fn; if (f->file->is_prelude) continue;
        if (++shown > 12) { bstr(&b, "  ...\n"); break; }
        bstr(&b, "  at "); where(&b, &frames[i]); b.n -= 2; bstr(&b, " in ");
        if (f->is_block) bstr(&b, "a block in ");
        while (f->is_block && f->parent) f = f->parent;
        if (f->meth) { bstr(&b, NAME(f->cls->sym)); bchar(&b, f->is_static ? '.' : '#'); bstr(&b, NAME(f->meth->sym)); }
        else bstr(&b, f->cls ? NAME(f->cls->sym) : "the main program");
        bchar(&b, '\n');
    }
    write(b.p, b.n); quit();
}

/* Find the method for a send and check that the caller may use it. 0 after raising. */
COLD static Method *lookup(V recv, int s, int flags, Class *lex) {
    int is_cls = kind_of(recv) == K_CLASS; Class *c = is_cls ? PTR(ClassObj, recv)->cls : class_of(recv);
    Method *m = is_cls ? find_static(c, s) : find_method(c, s);
    if (!m) {
        if (s == sym("[]") || recv == NIL) raise_("NoMethodError", describe(recv), " has no method ", NAME(s), 0, 0);
        else raise_("NoMethodError", NAME(c->sym), " has no ", is_cls ? "static method " : "method ", NAME(s), 0);
        return 0;
    }
    if (m->vis == PUBLIC || flags & S_SELF) return m;
    if (m->is_static ? isa[lex->id][m->owner->id] : m->vis == PROTECTED && isa[lex->id][m->owner->id]) return m;
    raise_("NoMethodError", NAME(c->sym), m->is_static ? "." : "#", NAME(s), m->vis == PRIVATE ? " is private" : " is protected", 0);
    return 0;
}

static void run(Fn *entry, V self) {
    int base = fp + 1; const int *ip; Frame *f; V v, *S = stack; Site *st; Method *m; int argc, flags; V blk;
    static Site dyn;
    S[sp] = self; frames[++fp] = (Frame){entry, entry->code, 0, self, NIL, sp, 0, 0, ++serial}; f = &frames[fp]; ip = entry->code;
    sp++; for (int i = 0; i < entry->nvars; i++) S[sp++] = NIL;
#define LOCAL(i) S[f->bp + 1 + (i)]
#define THROW goto raised
#define FAST(op, p) case op: { V y = S[sp - 1], x = S[sp - 2]; if (x & y & 1) { v = arith(p, x, y); if (v == UNDEF) THROW; S[--sp - 1] = v; ip++; break; } goto send_op; }
    for (;;) switch (*ip++) {
    case OP_NIL: S[sp++] = NIL; break;
    case OP_TRUE: S[sp++] = TRUE; break;
    case OP_FALSE: S[sp++] = FALSE; break;
    case OP_SELF: S[sp++] = f->self; break;
    case OP_INT: S[sp++] = INT(*ip++); break;
    case OP_LIT: S[sp++] = lits[*ip++]; break;
    case OP_LGET: v = LOCAL(*ip++); S[sp++] = v; break;
    case OP_LSET: v = S[--sp]; LOCAL(*ip++) = v; break;
    case OP_CGET: v = LOCAL(*ip++); S[sp++] = PTR(Cell, v)->v; break;
    case OP_CSET: v = LOCAL(*ip++); PTR(Cell, v)->v = S[--sp]; break;
    case OP_UGET: S[sp++] = PTR(Cell, f->clo->up[*ip++])->v; break;
    case OP_USET: PTR(Cell, f->clo->up[*ip++])->v = S[--sp]; break;
    case OP_IGET: S[sp++] = PTR(Inst, f->self)->f[*ip++]; break;
    case OP_ISET: PTR(Inst, f->self)->f[*ip++] = S[--sp]; break;
    case OP_SGET: {
        Static *s = &classes[ip[0]]->statics[ip[1]]; ip += 2;
        if (s->v == UNDEF) { raise_("NameError", NAME(classes[ip[-2]]->sym), "::", NAME(s->sym), " is used before it's set", 0); THROW; }
        S[sp++] = s->v; break;
    }
    case OP_SSET: classes[ip[0]]->statics[ip[1]].v = S[--sp]; ip += 2; break;
    case OP_POP: sp--; break;
    case OP_DUP: S[sp] = S[sp - 1]; sp++; break;
    case OP_JMP: ip = f->fn->code + *ip; break;
    case OP_LOOP: ip = f->fn->code + *ip; if (live_bytes > next_gc) gc(); break;
    case OP_JMPF: v = S[--sp]; ip = TRUTHY(v) ? ip + 1 : f->fn->code + *ip; break;
    case OP_JMPT: v = S[--sp]; ip = TRUTHY(v) ? f->fn->code + *ip : ip + 1; break;
    case OP_JMPF_KEEP: if (TRUTHY(S[sp - 1])) { sp--; ip++; } else ip = f->fn->code + *ip; break;
    case OP_JMPT_KEEP: if (TRUTHY(S[sp - 1])) ip = f->fn->code + *ip; else { sp--; ip++; } break;
    case OP_JNIL_KEEP: ip = S[sp - 1] == NIL ? f->fn->code + *ip : ip + 1; break;
    case OP_NOT: S[sp - 1] = BOOL(!TRUTHY(S[sp - 1])); break;
    FAST(OP_ADD, P_INT_ADD) FAST(OP_SUB, P_INT_SUB) FAST(OP_MUL, P_INT_MUL) FAST(OP_DIV, P_INT_DIV) FAST(OP_MOD, P_INT_MOD)
    FAST(OP_LT, P_INT_LT) FAST(OP_LE, P_INT_LE) FAST(OP_GT, P_INT_GT) FAST(OP_GE, P_INT_GE)
    FAST(OP_AND, P_INT_AND) FAST(OP_OR, P_INT_OR) FAST(OP_XOR, P_INT_XOR)
    case OP_EQ: {
        V y = S[sp - 1], x = S[sp - 2];
        if (!IS_OBJ(x) || IS_STR(x)) { S[--sp - 1] = BOOL(native_eq(x, y)); ip++; break; }
        goto send_op;
    }
    case OP_INDEX: {
        V k = S[sp - 1], x = S[sp - 2];
        if (IS_ARR(x) && IS_INT(k)) { I i = UNINT(k); Arr *a = ARR(x); if (i < 0) i += a->len; S[--sp - 1] = i < 0 || i >= a->len ? NIL : AT(a, i); ip++; break; }
        if (kind_of(x) == K_HASH) {
            Hash *h = PTR(Hash, x); u32 hv;
            if (native_hash(k, &hv)) { int i = hash_find(h, k, hv); if (i >= 0 || h->dflt == NIL) { S[--sp - 1] = i < 0 ? NIL : ENT(h, i, 1); ip++; break; } }
        }
        goto send_op;
    }
    case OP_SETINDEX: {
        st = sites[*ip];
        if (st->argc == 2) {
            V x = S[sp - 3], k = S[sp - 2]; v = S[sp - 1];
            if (IS_ARR(x) && IS_INT(k) && UNINT(k) >= 0 && UNINT(k) < ARR(x)->len) { AT(ARR(x), UNINT(k)) = v; sp -= 2; ip++; break; }
            if (kind_of(x) == K_HASH) {
                Hash *h = PTR(Hash, x); u32 hv;
                if (native_hash(k, &hv)) { int i = hash_find(h, k, hv); if (i >= 0) ENT(h, i, 1) = v; else hash_add(h, k, v, hv); sp -= 2; ip++; break; }
            }
        }
    }   /* fallthrough */
    case OP_SEND: send_op: {
        st = sites[*ip++]; argc = st->argc; flags = st->flags; blk = flags & S_BLOCK ? S[--sp] : NIL;
        V recv = S[sp - 1 - argc];
        int key = IS_INT(recv) ? C_Integer->id : IS_OBJ(recv) ? PTR(Obj, recv)->kind == K_CLASS ? MAXCLS + PTR(ClassObj, recv)->cls->id
                : PTR(Obj, recv)->cls : class_of(recv)->id;
        if (st->key != key) { if (!(m = lookup(recv, st->sym, flags, st->lex))) THROW; st->m = m; st->key = key; }
        m = st->m; flags = 0; goto invoke;
    }
    case OP_SUPER: st = sites[*ip++]; argc = st->argc; blk = st->flags & S_BLOCK ? S[--sp] : NIL; if (blk == NIL) blk = f->blk; m = st->m; flags = 0; goto invoke;
    invoke: {       /* the receiver and argc arguments are on the stack; blk is the block; flags are for the new frame */
        int r = sp - 1 - argc;
        switch (m->kind) {
        case M_GETTER: if (argc) goto wrong_args; S[r] = PTR(Inst, S[r])->f[m->slot]; break;
        case M_SETTER:
            if (argc != 1) goto wrong_args;
            if (m->type && !type_ok(S[r + 1], m->type)) { Check c = {m->type, 1, m->field}; type_error(&c, S[r + 1]); THROW; }
            v = PTR(Inst, S[r])->f[m->slot] = S[r + 1]; S[r] = v; sp = r + 1; break;
        case M_ABSTRACT: raise_("NotImplementedError", NAME(m->owner->sym), "#", NAME(m->sym), " is abstract", 0); THROW;
        case M_PRIM:
            if (argc < m->min || (m->max >= 0 && argc > m->max)) goto wrong_args;
            switch (m->prim) {
            case P_CLS_NEW: {
                Class *c = PTR(ClassObj, S[r])->cls; Method *init = find_method(c, sym("initialize"));
                if (c->is_abstract) { raise_("NotImplementedError", NAME(c->sym), c->is_iface ? " is an interface" : " is abstract", ", so it can't be instantiated", 0, 0); THROW; }
                if (c == C_Hash) { S[r] = OBJV(new_hash()); sp = r + 1; break; }
                if (init->vis == PRIVATE && !isa[st->lex->id][init->owner->id]) { raise_("NoMethodError", NAME(c->sym), "'s constructor is private", 0, 0, 0); THROW; }
                if (c->file->is_prelude && !c->nslots && c != C_Object) { raise_("NoMethodError", NAME(c->sym), " has no constructor", 0, 0, 0); THROW; }
                S[r] = OBJV(alloc(c, K_OBJECT, sizeof(Inst) + sizeof(V) * (usize)c->nslots));
                m = init; flags = FR_CTOR; goto invoke;
            }
            case P_PROC_CALL: blk = S[r]; flags = 0; goto call_block;
            case P_OBJ_RAISE: {
                V x = S[r + 1];
                if (IS_STR(x)) raise_("RuntimeError", "", 0, 0, 0, 0), PTR(Inst, exc)->f[0] = x;
                else if (kind_of(x) == K_CLASS && isa[PTR(ClassObj, x)->cls->id][C_Exception->id]) exc = new_exception(PTR(ClassObj, x)->cls, argc > 1 ? S[r + 2] : str0(NAME(PTR(ClassObj, x)->cls->sym)));
                else if (isa[class_of(x)->id][C_Exception->id]) exc = x;
                else raise_("TypeError", "raise needs a message or an exception, not ", describe(x), 0, 0, 0);
                THROW;
            }
            case P_OBJ_SEND: {
                V name = S[r + 1]; if (!IS_SYM(name)) { need(name, "a Symbol", "send"); THROW; }
                for (int i = r + 1; i < sp - 1; i++) S[i] = S[i + 1];
                sp--; argc--; if (!(m = lookup(S[r], UNSYM(name), S_SELF, C_Object))) THROW;
                flags = 0; goto invoke;
            }
            default:
                v = prim(m->prim, &S[r], argc); if (v == UNDEF) THROW;
                S[r] = v; sp = r + 1;
            }
            break;
        case M_CODE: {
            Fn *fn = m->fn;
            if (argc < fn->nreq || (argc > fn->nparams && !fn->rest)) goto wrong_args;
            V rest = NIL;
            if (fn->rest) {
                int extra = argc > fn->nparams ? argc - fn->nparams : 0; Arr *a = new_arr(extra);
                for (int i = 0; i < extra; i++) AT(a, i) = S[sp - extra + i];
                sp -= extra; rest = OBJV(a);
            }
            if (fp >= MAXFRAMES - 2 || sp > MAXSTACK) goto too_deep;
            f->ip = ip; int given = sp - r - 1;
            for (int i = given; i < fn->nvars; i++) S[sp++] = NIL;
            f = &frames[++fp]; *f = (Frame){fn, 0, 0, S[r], blk, r, argc, flags, ++serial}; ip = fn->code;
            if (fn->rest) LOCAL(fn->rest->slot) = rest;
            if (flags & FR_CTOR) for (Class *c = class_of(S[r]); c; c = c->super) if (c->finit) {     /* default field values first: the base class's run first */
                f->ip = ip; if (fp >= MAXFRAMES - 2) goto too_deep;
                int b = sp; S[sp++] = f->self; for (int i = 0; i < c->finit->nvars; i++) S[sp++] = NIL;
                V me = f->self; f = &frames[++fp]; *f = (Frame){c->finit, 0, 0, me, NIL, b, 0, FR_DISCARD, ++serial}; ip = c->finit->code;
            }
            if (live_bytes > next_gc) gc();
        }
        }
        break;
    wrong_args: {
            Buf b = {0}; bstr(&b, NAME(m->owner->sym)); bchar(&b, m->is_static ? '.' : '#'); bstr(&b, NAME(m->sym)); bstr(&b, " takes "); bint(&b, m->min);
            if (m->max < 0) bstr(&b, " or more"); else if (m->max != m->min) { bstr(&b, " to "); bint(&b, m->max); }
            raise_("ArgumentError", b.p, " argument(s), not ", num0(argc), 0, 0); THROW;
        }
    }
    case OP_YIELD:
        st = sites[*ip++]; argc = st->argc; blk = f->blk; flags = 0;
        if (blk == NIL) { raise_("LocalJumpError", "yield, but no block was given", 0, 0, 0, 0); THROW; }
    call_block: {
        int r = sp - 1 - argc;
        if (IS_SYM(blk)) {                     /* &:name sends name to the first argument */
            if (!argc) { raise_("ArgumentError", "&:", NAME(UNSYM(blk)), " needs something to send to", 0, 0); THROW; }
            for (int i = r; i < sp - 1; i++) S[i] = S[i + 1];
            sp--; argc--; if (!(m = lookup(S[r], UNSYM(blk), 0, C_Object))) THROW;
            blk = NIL; flags = 0; st = &dyn; dyn.lex = C_Object; goto invoke;
        }
        if (kind_of(blk) != K_BLOCK) { need(blk, "a block", "this call"); THROW; }
        Block *b = PTR(Block, blk); Fn *fn = b->fn; int np = fn->nparams;
        if (fn->is_lambda) {
            if (argc < fn->nreq || argc > np) { raise_("ArgumentError", "this lambda takes ", num0(np), " argument(s), not ", num0(argc), 0); THROW; }
        } else if (np > 1 && argc == 1 && IS_ARR(S[sp - 1])) {
            Arr *a = ARR(S[--sp]); argc = a->len < np ? a->len : np; for (int i = 0; i < argc; i++) S[sp++] = AT(a, i);
        } else if (argc > np) { sp -= argc - np; argc = np; }
        if (fp >= MAXFRAMES - 2 || sp > MAXSTACK) goto too_deep;
        for (int i = argc; i < fn->nvars; i++) S[sp++] = NIL;
        S[r] = blk; f->ip = ip; f = &frames[++fp]; *f = (Frame){fn, 0, b, b->self, b->blk, r, argc, 0, ++serial}; ip = fn->code;
        if (live_bytes > next_gc) gc();
        break;
    }
    case OP_RET: v = S[--sp];
    do_return:
        while (hp && handlers[hp - 1].frame >= fp) hp--;
        sp = f->bp;
        if (f->flags & FR_CTOR) v = f->self;
        if (!(f->flags & FR_DISCARD)) S[sp++] = v;
        if (--fp < base) { sp--; return; }
        f = &frames[fp]; ip = f->ip; break;
    case OP_RETHOME: {                         /* `return` in a block leaves the method the block is in */
        v = S[--sp]; Block *b = f->clo;
        if (b->home > fp || frames[b->home].serial != b->home_serial) { raise_("LocalJumpError", "return from a method that has already finished", 0, 0, 0, 0); THROW; }
        fp = b->home; f = &frames[fp]; goto do_return;
    }
    case OP_BREAK: {                           /* `break` in a block ends the call the block was given to */
        v = S[--sp]; Block *b = f->clo;
        if (b->def >= fp || frames[b->def].serial != b->def_serial) { raise_("LocalJumpError", "break from a call that has already finished", 0, 0, 0, 0); THROW; }
        fp = b->def + 1; f = &frames[fp]; f->flags = 0; goto do_return;
    }
    case OP_ARRAY: { int n = *ip++; Arr *a = new_arr(n); for (int i = 0; i < n; i++) AT(a, i) = S[sp - n + i]; sp -= n; S[sp++] = OBJV(a); break; }
    case OP_HASH: ip++; S[sp++] = OBJV(new_hash()); break;
    case OP_BLOCK: {
        Fn *fn = fns[*ip++]; Block *b = alloc(C_Proc, K_BLOCK, sizeof(Block) + sizeof(V) * (usize)fn->nups);
        b->fn = fn; b->self = f->self; b->blk = f->blk; b->def = fp; b->def_serial = f->serial; b->nup = fn->nups;
        if (f->fn->is_block && !f->fn->is_lambda) { b->home = f->clo->home; b->home_serial = f->clo->home_serial; } else { b->home = fp; b->home_serial = f->serial; }
        for (int i = 0; i < fn->nups; i++) { int u = *ip++; b->up[i] = u & 1 ? f->clo->up[u >> 1] : LOCAL(u >> 1); }
        S[sp++] = OBJV(b); break;
    }
    case OP_CONCAT: {
        int n = *ip++, len = 0;
        for (int i = sp - n; i < sp; i++) { if (!IS_STR(S[i])) { need(S[i], "a String", "to_s inside a string"); THROW; } len += STR(S[i])->len; }
        Str *s = new_str(len); char *o = s->s; for (int i = sp - n; i < sp; i++) { memcpy(o, STR(S[i])->s, (usize)STR(S[i])->len); o += STR(S[i])->len; }
        sp -= n; S[sp++] = OBJV(s); break;
    }
    case OP_BOX: { Cell *c = alloc(0, K_CELL, sizeof(Cell)); c->v = LOCAL(*ip); LOCAL(*ip) = OBJV(c); ip++; break; }
    case OP_ARGGIVEN: S[sp++] = BOOL(f->argc > *ip); ip++; break;
    case OP_BLKARG: S[sp++] = f->blk; break;
    case OP_BLKGIVEN: S[sp++] = BOOL(f->blk != NIL); break;
    case OP_CHECKP: { Check *c = &checks[ip[1]]; v = LOCAL(ip[0]); ip += 2; if (!type_ok(v, c->type)) { type_error(c, v); THROW; } break; }
    case OP_CHECK: { Check *c = &checks[*ip++]; if (!type_ok(S[sp - 1], c->type)) { type_error(c, S[sp - 1]); THROW; } break; }
    case OP_TRY:
        if (hp == sizeof handlers / sizeof *handlers) goto too_deep;
        handlers[hp++] = (Handler){fp, sp, *ip++}; break;
    case OP_ENDTRY: hp--; break;
    case OP_RAISE: exc = S[--sp]; THROW;
    case OP_SPREAD: {                          /* pushed backwards, so the first is popped first */
        int n = *ip++; v = S[--sp]; if (!IS_ARR(v)) { need(v, "an Array", "a, b = ..."); THROW; }
        for (int i = n - 1; i >= 0; i--) S[sp++] = i < ARR(v)->len ? AT(ARR(v), i) : NIL;
        break;
    }
    too_deep: raise_("SystemStackError", "stack level too deep", 0, 0, 0, 0);
    raised:
        f->ip = ip;
        if (!hp || handlers[hp - 1].frame < base) uncaught();
        hp--; fp = handlers[hp].frame; f = &frames[fp]; sp = handlers[hp].sp; ip = f->fn->code + handlers[hp].ip;
        S[sp++] = exc; exc = NIL; break;
    }
}

static Class *builtin(const char *name) { return class_of_sym[sym(name)]; }

void joop_main(const char *name, const char *src, int len, int mode) {
#define X(k) kw_of_sym[sym(#k)] = KW_##k;
    KEYWORDS(X)
#undef X
    main_name = name; if (nclasses == 0) nclasses = 1;
    classes[0] = NEW(Class);                   /* id 0 is for internal objects */
    parse_file("prelude", (const char *)prelude_joop, (int)prelude_joop_len, 1);
    int nprelude = nclasses;
    C_Object = builtin("Object"); C_Class = builtin("Class"); C_NilClass = builtin("NilClass"); C_Boolean = builtin("Boolean");
    C_Integer = builtin("Integer"); C_Symbol = builtin("Symbol"); C_String = builtin("String"); C_Array = builtin("Array");
    C_Hash = builtin("Hash"); C_Proc = builtin("Proc"); C_Exception = builtin("Exception"); C_Range = builtin("Range");
    for (int i = 1; prim_names[i - 1].cls || i == 1; i++) {
        if (i == (int)(sizeof prim_names / sizeof *prim_names)) break;
        Class *c = builtin(prim_names[i].cls); int s = sym(prim_names[i].name);
        for (int k = 0; k < c->nown; k++) if (c->own[k]->sym == s) c->own[k]->prim = i;
    }
    parse_file(name, src, len, 0);
    for (int i = 1; i < nclasses; i++) link_class(classes[i]);
    for (int i = 1; i < nclasses; i++) {
        Class *c = classes[i];
        for (int k = 0; k < c->nown; k++) if (c->own[k]->kind == M_CODE) finish_fn(c->own[k]->fn);
        if (c->finit) finish_fn(c->finit);
        if (c->cinit) finish_fn(c->cinit);
    }
    for (int i = 0; i < nmains; i++) finish_fn(mains[i]);
    if (mode != JOOP_RUN) {
        if (nclasses == nprelude) die(0, 0, name, " declares no classes", 0, 0, 0);
        Buf b = {0}; draw_diagram(&b, mode == JOOP_DIAGRAM_SVG); write(b.p, b.n); flush(); return;
    }
    V self = OBJV(alloc(C_Object, K_OBJECT, sizeof(Inst)));
    for (int i = 1; i < nclasses; i++) if (classes[i]->cinit) run(classes[i]->cinit, classes[i]->obj);
    for (int i = 0; i < nmains; i++) run(mains[i], self);
    flush();
}
