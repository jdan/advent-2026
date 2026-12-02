/* NINELIVES — a concatenative language with exactly nine stack slots.
 *
 * The "stack" is nine registers, ① (top) through ⑨ (bottom). They always
 * exist and start at 0. Pushing shifts every value down one slot, and
 * whatever was in ⑨ falls off: the cat loses a life. Popping shifts every
 * value up and refills ⑨ with 0, so there is no such thing as underflow.
 *
 * The source is compiled in one pass to a flat array of ops, then run.
 * Freestanding C: no libc.
 */
#include "nl.h"

typedef long long i64;
typedef unsigned long long u64;

/* ---------------------------------------------------------------- output */

static int cur_line = 1;
static void out(const char *s, int n) { plat_write(s, n); }
static void outs(const char *s) { int n = 0; while (s[n]) n++; out(s, n); }
static void outi(i64 v) {
    char buf[24]; int i = 24; u64 u = v < 0 ? -(u64)v : (u64)v;
    do { buf[--i] = '0' + u % 10; u /= 10; } while (u);
    if (v < 0) buf[--i] = '-';
    out(buf + i, 24 - i);
}

_Noreturn static void die2(const char *msg, const char *word, int wlen) {
    outs("hiss! (line "); outi(cur_line); outs("): "); outs(msg);
    if (word) { outs(": "); out(word, wlen); }
    outs("\n");
    plat_fail();
}
_Noreturn static void die(const char *msg) { die2(msg, 0, 0); }

/* ---------------------------------------------------------------- values */

enum { V_INT, V_STR, V_QUOTE };
typedef struct { int t; i64 v; } Val;

#define LIVES 9
static Val S[LIVES];

static void push(Val x) {
    for (int i = LIVES - 1; i > 0; i--) S[i] = S[i - 1];
    S[0] = x;
}
static void pushi(i64 v) { Val x = { V_INT, v }; push(x); }
static Val pop(void) {
    Val x = S[0];
    for (int i = 0; i < LIVES - 1; i++) S[i] = S[i + 1];
    S[LIVES - 1].t = V_INT; S[LIVES - 1].v = 0;
    return x;
}
static i64 popi(void) { Val x = pop(); if (x.t != V_INT) die("expected a number"); return x.v; }
static int popq(void) { Val x = pop(); if (x.t != V_QUOTE) die("expected a [quotation]"); return (int)x.v; }
static int pops(void) { Val x = pop(); if (x.t != V_STR) die("expected a \"string\""); return (int)x.v; }

/* ------------------------------------------------------------- primitives */

#define PRIMS(X) \
    X(DUP, "dup") X(DROP, "drop") X(SWAP, "swap") X(OVER, "over") X(ROT, "rot") \
    X(NIP, "nip") X(ADD, "+") X(SUB, "-") X(MUL, "*") X(DIV, "/") X(MOD, "mod") \
    X(EQ, "=") X(LT, "<") X(GT, ">") X(NOT, "not") X(CALL, "call") X(IF, "if") \
    X(LOOP, "loop") X(TIMES, "times") X(GETC, "getc") X(FIND, "find") \
    X(PRINT, ".") X(SHOW, ".s") X(EMIT, "emit")

#define X_ENUM(id, name) P_##id,
enum { PRIMS(X_ENUM) P_COUNT };
#define X_NAME(id, name) name,
static const char *prim_names[] = { PRIMS(X_NAME) };

/* ------------------------------------------------------------------ code */

enum { OP_INT, OP_STR, OP_QUOTE, OP_PRIM, OP_WORD, OP_JMP, OP_END };
typedef struct { int op, line; i64 arg; } Op;

#define MAX_OPS (1 << 16)
static Op code[MAX_OPS];
static int ncode;

static int emit_op(int op, i64 arg) {
    if (ncode == MAX_OPS) die("program too long");
    code[ncode].op = op; code[ncode].arg = arg; code[ncode].line = cur_line;
    return ncode++;
}

/* Symbols (user-defined words) and string literals both point into the source. */
typedef struct { const char *s; int n; } Str;
#define MAX_SYMS 4096
static Str syms[MAX_SYMS], strs[MAX_SYMS];
static int defs[MAX_SYMS], nsyms, nstrs;

static int str_eq(const char *a, int n, const char *b) {
    int i = 0; while (i < n && b[i] && a[i] == b[i]) i++;
    return i == n && !b[i];
}
static int intern(const char *s, int n) {
    for (int i = 0; i < nsyms; i++)
        if (syms[i].n == n) { int j = 0; while (j < n && syms[i].s[j] == s[j]) j++; if (j == n) return i; }
    if (nsyms == MAX_SYMS) die("too many words");
    syms[nsyms].s = s; syms[nsyms].n = n; defs[nsyms] = -1;
    return nsyms++;
}

/* --------------------------------------------------------------- compiler */

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static void compile(const char *s, int n) {
    int open[256], nopen = 0;  /* ops waiting for their jump target: [ and : */
    int in_def = 0;
    int i = 0;
    for (;;) {
        while (i < n && (is_space(s[i]) || s[i] == '#')) {
            if (s[i] == '#') while (i < n && s[i] != '\n') i++;
            else { if (s[i] == '\n') cur_line++; i++; }
        }
        if (i >= n) break;
        if (s[i] == '"') {
            int start = ++i;
            while (i < n && s[i] != '"') { if (s[i] == '\n') cur_line++; i++; }
            if (i >= n) die("unterminated string");
            if (nstrs == MAX_SYMS) die("too many strings");
            strs[nstrs].s = s + start; strs[nstrs].n = i - start;
            emit_op(OP_STR, nstrs++); i++;
            continue;
        }
        int start = i;
        while (i < n && !is_space(s[i])) i++;
        const char *w = s + start; int wn = i - start;

        if (wn == 1 && w[0] == '[') {
            if (nopen == 256) die("quotations nested too deeply");
            open[nopen++] = emit_op(OP_QUOTE, 0);
        } else if (wn == 1 && w[0] == ']') {
            if (!nopen || code[open[nopen - 1]].op != OP_QUOTE) die("] without [");
            emit_op(OP_END, 0);
            code[open[--nopen]].arg = ncode;
        } else if (wn == 1 && w[0] == ':') {
            if (in_def || nopen) die(": must be at the top level");
            while (i < n && is_space(s[i])) { if (s[i] == '\n') cur_line++; i++; }
            int ns = i; while (i < n && !is_space(s[i])) i++;
            if (ns == i) die("expected a name after :");
            int sym = intern(s + ns, i - ns);
            open[nopen++] = emit_op(OP_JMP, 0);  /* main program skips the body */
            defs[sym] = ncode;
            in_def = 1;
        } else if (wn == 1 && w[0] == ';') {
            if (!in_def || nopen != 1) die("; without :");
            emit_op(OP_END, 0);
            code[open[--nopen]].arg = ncode;
            in_def = 0;
        } else if (wn >= 2 && w[0] == '\'') {
            if (wn != 2) die2("a character literal is one character", w, wn);
            emit_op(OP_INT, (unsigned char)w[1]);
        } else {
            int k = w[0] == '-' && wn > 1 ? 1 : 0, digits = k < wn;
            for (int j = k; j < wn; j++) if (w[j] < '0' || w[j] > '9') digits = 0;
            if (digits) {
                i64 v = 0; for (int j = k; j < wn; j++) v = v * 10 + (w[j] - '0');
                emit_op(OP_INT, k ? -v : v);
                continue;
            }
            int p = 0; while (p < P_COUNT && !str_eq(w, wn, prim_names[p])) p++;
            if (p < P_COUNT) emit_op(OP_PRIM, p);
            else emit_op(OP_WORD, intern(w, wn));
        }
    }
    if (nopen) { cur_line = code[open[nopen - 1]].line; die(code[open[nopen - 1]].op == OP_JMP ? "missing ; for this :" : "missing ] for this ["); }
    emit_op(OP_END, 0);
}

/* ------------------------------------------------------------------ input */

static const char *in_s; static int in_n, in_pos, in_loaded;
static i64 getc_input(void) {
    if (!in_loaded) { plat_input(&in_s, &in_n); in_loaded = 1; }
    return in_pos < in_n ? (unsigned char)in_s[in_pos++] : -1;
}

/* ---------------------------------------------------------------- runtime
 *
 * The interpreter never recurses in C. Calls into words and quotations push
 * a frame onto an explicit return stack, so deep NINELIVES recursion behaves
 * the same natively and in wasm (where the host's call stack is small).
 * Frames for `loop` and `times` remember how to re-enter their body when it
 * finishes.
 */

enum { F_RET, F_LOOP, F_TIMES };
typedef struct { int pc, kind, body; i64 left; } Frame;

#define MAX_FRAMES 100000
static Frame rs[MAX_FRAMES];
static int nrs;

static void print_val(Val x) {
    if (x.t == V_INT) outi(x.v);
    else if (x.t == V_STR) out(strs[x.v].s, strs[x.v].n);
    else outs("[...]");
}

/* Push a frame that resumes at `ret`, and return the new pc. */
static int enter(int ret, int target, int kind, i64 left) {
    if (nrs == MAX_FRAMES) die("recursed too deeply");
    rs[nrs].pc = ret; rs[nrs].kind = kind; rs[nrs].body = target; rs[nrs].left = left;
    nrs++;
    return target;
}

/* Run a primitive. Returns the next pc (control-flow primitives jump). */
static int prim(int p, int pc) {
    i64 a, b; Val x, y, z;
    switch (p) {
    case P_DUP:  x = S[0]; push(x); break;
    case P_DROP: pop(); break;
    case P_SWAP: x = pop(); y = pop(); push(x); push(y); break;
    case P_OVER: x = S[1]; push(x); break;
    case P_ROT:  z = pop(); y = pop(); x = pop(); push(y); push(z); push(x); break; /* a b c -- b c a */
    case P_NIP:  x = pop(); pop(); push(x); break;
    case P_ADD: b = popi(); a = popi(); pushi(a + b); break;
    case P_SUB: b = popi(); a = popi(); pushi(a - b); break;
    case P_MUL: b = popi(); a = popi(); pushi(a * b); break;
    case P_DIV: case P_MOD: {
        b = popi(); a = popi();
        if (b == 0) die("division by zero");
        i64 q = a / b, r = a % b;
        if (r != 0 && ((r < 0) != (b < 0))) { q--; r += b; }  /* floor */
        pushi(p == P_DIV ? q : r); break;
    }
    case P_EQ: b = popi(); a = popi(); pushi(a == b); break;
    case P_LT: b = popi(); a = popi(); pushi(a < b); break;
    case P_GT: b = popi(); a = popi(); pushi(a > b); break;
    case P_NOT: pushi(!popi()); break;
    case P_CALL: return enter(pc, popq(), F_RET, 0);
    case P_IF: {  /* flag [then] [else] -- */
        int e = popq(), t = popq(); a = popi();
        return enter(pc, a ? t : e, F_RET, 0);
    }
    case P_LOOP:  /* [body] -- ; runs body, pops a flag, repeats while nonzero */
        return enter(pc, popq(), F_LOOP, 0);
    case P_TIMES: {  /* n [body] -- */
        int q = popq(); a = popi();
        return a > 0 ? enter(pc, q, F_TIMES, a - 1) : pc;
    }
    case P_GETC: pushi(getc_input()); break;
    case P_FIND: {  /* char "string" -- index (or -1) */
        int s = pops(); a = popi(); i64 r = -1;
        for (int k = 0; k < strs[s].n; k++) if ((unsigned char)strs[s].s[k] == a) { r = k; break; }
        pushi(r); break;
    }
    case P_PRINT: print_val(pop()); out("\n", 1); break;
    case P_SHOW:
        for (int k = 0; k < LIVES; k++) { if (k) out(" ", 1); print_val(S[k]); }
        out("\n", 1); break;
    case P_EMIT: { char c = (char)popi(); out(&c, 1); break; }
    }
    return pc;
}

static void exec(void) {
    int pc = 0;
    for (;;) {
        Op *o = &code[pc++];
        cur_line = o->line;
        switch (o->op) {
        case OP_INT: pushi(o->arg); break;
        case OP_STR: { Val x = { V_STR, o->arg }; push(x); break; }
        case OP_QUOTE: { Val x = { V_QUOTE, pc }; push(x); pc = (int)o->arg; break; }
        case OP_PRIM: pc = prim((int)o->arg, pc); break;
        case OP_WORD: {
            int d = defs[o->arg];
            if (d < 0) die2("unknown word", syms[o->arg].s, syms[o->arg].n);
            pc = enter(pc, d, F_RET, 0); break;
        }
        case OP_JMP: pc = (int)o->arg; break;
        case OP_END: {
            if (!nrs) return;  /* end of the main program */
            Frame *f = &rs[nrs - 1];
            if (f->kind == F_LOOP && popi()) { pc = f->body; break; }
            if (f->kind == F_TIMES && f->left > 0) { f->left--; pc = f->body; break; }
            pc = f->pc; nrs--;
            break;
        }
        }
    }
}

void nl_run(const char *src, int len) {
    compile(src, len);
    exec();
}
