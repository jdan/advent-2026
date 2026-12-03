/* treesc — the TreeScript compiler.
 *
 * TreeScript is a small Lua-flavoured language whose programs are Game Boy
 * Advance cartridges. This file is the whole toolchain: it parses TreeScript,
 * generates ARM Thumb machine code directly (no assembler, no linker), and
 * writes a .gba ROM containing the code, its string data, and the puzzle
 * input.
 *
 * Pipeline:  source -> tokens -> AST -> Thumb code + data -> ROM image
 *
 * Runtime model
 *   - Every value is a 32-bit integer. Strings and arrays are pointers to
 *     [length][element size][elements...], element size 1 (bytes) or 4.
 *   - r0 holds the result of every expression; r1-r3 are scratch. Temporaries
 *     are pushed on the stack. r6 always points at the globals (IWRAM).
 *   - Function arguments are pushed by the caller, left to right. A function's
 *     locals live in a fixed frame below its saved lr. The compiler tracks how
 *     many temporaries are pushed at every point, so locals and arguments are
 *     addressed directly off sp.
 *   - Top-level locals are stored as globals, so functions can see them.
 *   - All jumps are emitted as Thumb BL (±4 MB). That clobbers lr, which every
 *     function saves in its prologue anyway, and avoids branch-range fixups.
 *
 * Freestanding C: no libc.
 */
#include "ts.h"
#include "prelude.h"   /* build/prelude.h, generated from src/prelude.tree */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;

/* ---------------------------------------------------------------- memory */

#define HEAP_SIZE (64u << 20)
static u8 heap[HEAP_SIZE];
static u32 hp;

static void fail_msg(const char *msg);
static void *alloc(u32 n) {
    n = (n + 7) & ~7u;
    if (hp + n > HEAP_SIZE) fail_msg("out of memory");
    void *p = heap + hp; hp += n;
    for (u32 i = 0; i < n; i++) ((u8 *)p)[i] = 0;
    return p;
}

/* A growable array of pointers. */
typedef struct { void **v; int n, cap; } Vec;
static void vpush(Vec *a, void *x) {
    if (a->n == a->cap) {
        int cap = a->cap ? a->cap * 2 : 8;
        void **v = alloc(sizeof(void *) * cap);
        for (int i = 0; i < a->n; i++) v[i] = a->v[i];
        a->v = v; a->cap = cap;
    }
    a->v[a->n++] = x;
}

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int seq(const char *a, int an, const char *b) { return an == slen(b) && !__builtin_memcmp(a, b, an); }

/* ---------------------------------------------------------------- errors */

static const char *cur_file = "?";
static int cur_line;

static void err_s(const char *s) { plat_err(s, slen(s)); }
static void err_n(const char *s, int n) { plat_err(s, n); }
static void err_i(int v) {
    char b[12]; int i = 12; unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    do { b[--i] = '0' + u % 10; u /= 10; } while (u);
    if (v < 0) b[--i] = '-';
    plat_err(b + i, 12 - i);
}
static void fail_msg(const char *msg) { err_s("treesc: "); err_s(msg); err_s("\n"); plat_fail(); }
_Noreturn static void die_at(int line, const char *msg, const char *word, int wn) {
    err_s(cur_file); err_s(":"); err_i(line); err_s(": "); err_s(msg);
    if (word) { err_s(" '"); err_n(word, wn); err_s("'"); }
    err_s("\n");
    plat_fail();
}
_Noreturn static void die(const char *msg) { die_at(cur_line, msg, 0, 0); }

/* ----------------------------------------------------------------- lexer */

enum {
    T_EOF, T_NAME, T_NUM, T_STR,
    /* keywords */
    T_AND, T_BREAK, T_DO, T_ELSE, T_ELSEIF, T_END, T_FALSE, T_FOR, T_FUNCTION,
    T_IF, T_LOCAL, T_NIL, T_NOT, T_OR, T_REPEAT, T_RETURN, T_THEN, T_TRUE,
    T_UNTIL, T_WHILE,
    /* operators */
    T_PLUS, T_MINUS, T_STAR, T_SLASH, T_IDIV, T_MOD, T_EQ, T_NE, T_LT, T_LE,
    T_GT, T_GE, T_ASSIGN, T_LP, T_RP, T_LB, T_RB, T_LC, T_RC, T_COMMA, T_SEMI,
    T_HASH, T_AMP, T_PIPE, T_TILDE, T_SHL, T_SHR,
};
static const char *keywords[] = {
    "and", "break", "do", "else", "elseif", "end", "false", "for", "function",
    "if", "local", "nil", "not", "or", "repeat", "return", "then", "true",
    "until", "while",
};

typedef struct { int t, line; int num; const char *s; int n; } Tok;

static Tok *toks; static int ntoks, tcap;

static void add_tok(int t, int line, int num, const char *s, int n) {
    if (ntoks == tcap) {
        int cap = tcap ? tcap * 2 : 1024; Tok *nt = alloc(sizeof(Tok) * cap);
        for (int i = 0; i < ntoks; i++) nt[i] = toks[i];
        toks = nt; tcap = cap;
    }
    Tok *k = &toks[ntoks++]; k->t = t; k->line = line; k->num = num; k->s = s; k->n = n;
}

static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }

static int escape(const char *s, int n, int *i, int line) {
    if (*i >= n) die_at(line, "unfinished escape", 0, 0);
    char c = s[(*i)++];
    switch (c) {
    case 'n': return '\n'; case 't': return '\t'; case 'r': return '\r'; case '0': return 0;
    case '\\': return '\\'; case '\'': return '\''; case '"': return '"';
    }
    die_at(line, "unknown escape", s + *i - 2, 2);
}

static void lex(const char *s, int n) {
    int i = 0, line = 1;
    toks = 0; ntoks = 0; tcap = 0;   /* fresh array: the AST keeps pointers to tokens */
    while (i < n) {
        char c = s[i];
        if (c == '\n') { line++; i++; continue; }
        if (c == ' ' || c == '\t' || c == '\r') { i++; continue; }
        if (c == '-' && i + 1 < n && s[i + 1] == '-') {
            if (i + 3 < n && s[i + 2] == '[' && s[i + 3] == '[') {  /* --[[ block ]] */
                i += 4;
                while (i + 1 < n && !(s[i] == ']' && s[i + 1] == ']')) { if (s[i] == '\n') line++; i++; }
                if (i + 1 >= n) die_at(line, "unfinished --[[ comment", 0, 0);
                i += 2;
            } else {
                while (i < n && s[i] != '\n') i++;
            }
            continue;
        }
        if (is_alpha(c)) {
            int st = i; while (i < n && (is_alpha(s[i]) || is_digit(s[i]))) i++;
            int t = T_NAME;
            for (int k = 0; k < (int)(sizeof keywords / sizeof *keywords); k++)
                if (seq(s + st, i - st, keywords[k])) t = T_AND + k;
            add_tok(t, line, 0, s + st, i - st);
            continue;
        }
        if (is_digit(c)) {
            int st = i; unsigned v = 0;
            if (c == '0' && i + 1 < n && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
                i += 2;
                int any = 0;
                for (;; i++) {
                    int d = i < n ? s[i] : 0;
                    if (is_digit(d)) d -= '0';
                    else if (d >= 'a' && d <= 'f') d -= 'a' - 10;
                    else if (d >= 'A' && d <= 'F') d -= 'A' - 10;
                    else break;
                    v = v * 16 + d; any = 1;
                }
                if (!any) die_at(line, "bad hex number", s + st, i - st);
            } else {
                while (i < n && is_digit(s[i])) v = v * 10 + (s[i++] - '0');
            }
            if (i < n && is_alpha(s[i])) die_at(line, "bad number", s + st, i + 1 - st);
            add_tok(T_NUM, line, (int)v, s + st, i - st);
            continue;
        }
        if (c == '\'') {  /* 'c' is a character code */
            i++;
            if (i >= n) die_at(line, "unfinished character literal", 0, 0);
            int v = (u8)s[i++];
            if (v == '\\') v = escape(s, n, &i, line);
            if (i >= n || s[i] != '\'') die_at(line, "a character literal holds one character, like '#'", 0, 0);
            i++;
            add_tok(T_NUM, line, v, 0, 0);
            continue;
        }
        if (c == '"') {
            i++;
            char *buf = alloc(n - i + 1); int k = 0;
            while (i < n && s[i] != '"') {
                if (s[i] == '\n') die_at(line, "unfinished string", 0, 0);
                if (s[i] == '\\') { i++; buf[k++] = (char)escape(s, n, &i, line); }
                else buf[k++] = s[i++];
            }
            if (i >= n) die_at(line, "unfinished string", 0, 0);
            i++;
            add_tok(T_STR, line, 0, buf, k);
            continue;
        }
        int t = -1, w = 1;
        char d = i + 1 < n ? s[i + 1] : 0;
        switch (c) {
        case '+': t = T_PLUS; break;
        case '-': t = T_MINUS; break;
        case '*': t = T_STAR; break;
        case '/': if (d == '/') { t = T_IDIV; w = 2; } else t = T_SLASH; break;
        case '%': t = T_MOD; break;
        case '=': if (d == '=') { t = T_EQ; w = 2; } else t = T_ASSIGN; break;
        case '~': if (d == '=') { t = T_NE; w = 2; } else t = T_TILDE; break;
        case '!': if (d == '=') { t = T_NE; w = 2; } break;
        case '<': if (d == '=') { t = T_LE; w = 2; } else if (d == '<') { t = T_SHL; w = 2; } else t = T_LT; break;
        case '>': if (d == '=') { t = T_GE; w = 2; } else if (d == '>') { t = T_SHR; w = 2; } else t = T_GT; break;
        case '(': t = T_LP; break;
        case ')': t = T_RP; break;
        case '[': t = T_LB; break;
        case ']': t = T_RB; break;
        case '{': t = T_LC; break;
        case '}': t = T_RC; break;
        case ',': t = T_COMMA; break;
        case ';': t = T_SEMI; break;
        case '#': t = T_HASH; break;
        case '&': t = T_AMP; break;
        case '|': t = T_PIPE; break;
        }
        if (t < 0) die_at(line, "unexpected character", s + i, 1);
        add_tok(t, line, 0, s + i, w);
        i += w;
    }
    add_tok(T_EOF, line, 0, "end of file", 11);
}

/* ------------------------------------------------------------------- AST */

enum {
    E_NUM, E_STR, E_NAME, E_INDEX, E_CALL, E_BIN, E_UN, E_AND, E_OR, E_TABLE,
};
enum {
    S_LOCAL, S_ASSIGN, S_CALL, S_IF, S_WHILE, S_REPEAT, S_FOR, S_BREAK,
    S_RETURN, S_FUNC, S_DO,
};

typedef struct Node Node;
struct Node {
    int kind, line, op, num;
    const char *s; int n;   /* names and strings */
    Node *a, *b, *c, *d;    /* children: operands, condition, bodies */
    Vec list, list2;        /* args, items, names, targets, values, statements */
};

static Node *node(int kind, int line) { Node *x = alloc(sizeof(Node)); x->kind = kind; x->line = line; return x; }

/* ---------------------------------------------------------------- parser */

static int tp;
static Tok *peek(void) { return &toks[tp]; }
static Tok *advance(void) { return &toks[tp++]; }
static int accept(int t) { if (toks[tp].t == t) { tp++; return 1; } return 0; }
static Tok *expect(int t, const char *what) {
    if (toks[tp].t != t) {
        Tok *k = &toks[tp];
        err_s(cur_file); err_s(":"); err_i(k->line); err_s(": expected "); err_s(what);
        err_s(" but found '"); err_n(k->s ? k->s : "?", k->s ? k->n : 1); err_s("'\n");
        plat_fail();
    }
    return &toks[tp++];
}

static Node *expr(void);
static Node *block(void);

static Node *call_args(Node *call) {
    expect(T_LP, "(");
    if (!accept(T_RP)) {
        do vpush(&call->list, expr()); while (accept(T_COMMA));
        expect(T_RP, ")");
    }
    return call;
}

/* name, name(args), followed by any number of [index] and (only after a
 * name) a call. */
static Node *suffixed(void) {
    Tok *k = peek(); Node *x;
    if (k->t == T_NAME) {
        advance();
        if (peek()->t == T_LP) { x = node(E_CALL, k->line); x->s = k->s; x->n = k->n; call_args(x); }
        else { x = node(E_NAME, k->line); x->s = k->s; x->n = k->n; }
    } else if (accept(T_LP)) {
        x = expr(); expect(T_RP, ")");
    } else {
        die_at(k->line, "expected an expression", k->s, k->n);
    }
    while (peek()->t == T_LB) {
        Tok *b = advance();
        Node *ix = node(E_INDEX, b->line); ix->a = x; ix->b = expr();
        expect(T_RB, "]");
        x = ix;
    }
    return x;
}

static Node *primary(void) {
    Tok *k = peek();
    switch (k->t) {
    case T_NUM: advance(); { Node *x = node(E_NUM, k->line); x->num = k->num; return x; }
    case T_TRUE: advance(); { Node *x = node(E_NUM, k->line); x->num = 1; return x; }
    case T_FALSE: case T_NIL: advance(); return node(E_NUM, k->line);
    case T_STR: advance(); { Node *x = node(E_STR, k->line); x->s = k->s; x->n = k->n; return x; }
    case T_LC: {
        advance();
        Node *x = node(E_TABLE, k->line);
        if (!accept(T_RC)) {
            do { if (peek()->t == T_RC) break; vpush(&x->list, expr()); } while (accept(T_COMMA) || accept(T_SEMI));
            expect(T_RC, "}");
        }
        return x;
    }
    case T_SLASH: die_at(k->line, "TreeScript only has integers: use // for division", 0, 0);
    }
    return suffixed();
}

/* Binary operator precedence, as in Lua (higher binds tighter). */
static int binprec(int t) {
    switch (t) {
    case T_OR: return 1;
    case T_AND: return 2;
    case T_LT: case T_GT: case T_LE: case T_GE: case T_NE: case T_EQ: return 3;
    case T_PIPE: return 4;
    case T_TILDE: return 5;
    case T_AMP: return 6;
    case T_SHL: case T_SHR: return 7;
    case T_PLUS: case T_MINUS: return 9;
    case T_STAR: case T_IDIV: case T_MOD: case T_SLASH: return 10;
    }
    return 0;
}
#define UNARY_PREC 12

static Node *subexpr(int limit) {
    Node *x;
    Tok *k = peek();
    if (k->t == T_NOT || k->t == T_MINUS || k->t == T_HASH || k->t == T_TILDE) {
        advance();
        Node *e = subexpr(UNARY_PREC);
        if (k->t == T_MINUS && e->kind == E_NUM) { e->num = -e->num; x = e; }
        else { x = node(E_UN, k->line); x->op = k->t; x->a = e; }
    } else {
        x = primary();
    }
    for (;;) {
        Tok *o = peek(); int p = binprec(o->t);
        if (!p || p <= limit) break;
        if (o->t == T_SLASH) die_at(o->line, "TreeScript only has integers: use // for division", 0, 0);
        advance();
        Node *r = subexpr(p);
        Node *b = node(o->t == T_AND ? E_AND : o->t == T_OR ? E_OR : E_BIN, o->line);
        b->op = o->t; b->a = x; b->b = r;
        x = b;
    }
    return x;
}
static Node *expr(void) { return subexpr(0); }

static int block_end(int t) { return t == T_END || t == T_ELSE || t == T_ELSEIF || t == T_UNTIL || t == T_EOF; }

static Node *funcbody(Node *f) {
    expect(T_LP, "(");
    if (!accept(T_RP)) {
        do { Tok *p = expect(T_NAME, "a parameter name"); vpush(&f->list, p); } while (accept(T_COMMA));
        expect(T_RP, ")");
    }
    f->a = block();
    expect(T_END, "end");
    return f;
}

static int block_depth;  /* 1 while parsing the main chunk's own statements */

static Node *statement(void) {
    Tok *k = peek();
    switch (k->t) {
    case T_LOCAL: {
        advance();
        if (accept(T_FUNCTION)) goto function;
        Node *x = node(S_LOCAL, k->line);
        do vpush(&x->list, expect(T_NAME, "a name")); while (accept(T_COMMA));
        if (accept(T_ASSIGN)) do vpush(&x->list2, expr()); while (accept(T_COMMA));
        return x;
    }
    case T_FUNCTION: {
        advance();
    function:;
        if (block_depth != 1) die_at(k->line, "functions can only be defined at the top level", 0, 0);
        Tok *name = expect(T_NAME, "a function name");
        Node *f = node(S_FUNC, k->line); f->s = name->s; f->n = name->n;
        funcbody(f);
        return f;
    }
    case T_IF: {
        advance();
        Node *x = node(S_IF, k->line);
        do {
            vpush(&x->list, expr());
            expect(T_THEN, "then");
            vpush(&x->list2, block());
        } while (accept(T_ELSEIF));
        if (accept(T_ELSE)) x->a = block();
        expect(T_END, "end");
        return x;
    }
    case T_WHILE: {
        advance();
        Node *x = node(S_WHILE, k->line);
        x->a = expr(); expect(T_DO, "do");
        x->b = block(); expect(T_END, "end");
        return x;
    }
    case T_REPEAT: {
        advance();
        Node *x = node(S_REPEAT, k->line);
        x->b = block(); expect(T_UNTIL, "until");
        x->a = expr();
        return x;
    }
    case T_FOR: {
        advance();
        Node *x = node(S_FOR, k->line);
        Tok *v = expect(T_NAME, "a loop variable"); x->s = v->s; x->n = v->n;
        expect(T_ASSIGN, "=");
        x->a = expr(); expect(T_COMMA, ",");
        x->b = expr();
        x->num = 1;
        if (accept(T_COMMA)) {
            Node *st = expr();
            if (st->kind != E_NUM || st->num == 0) die_at(st->line, "a for loop's step must be a nonzero number like 2 or -1", 0, 0);
            x->num = st->num;
        }
        expect(T_DO, "do");
        x->c = block(); expect(T_END, "end");
        return x;
    }
    case T_DO: {
        advance();
        Node *x = node(S_DO, k->line);
        x->a = block(); expect(T_END, "end");
        return x;
    }
    case T_BREAK: advance(); return node(S_BREAK, k->line);
    case T_RETURN: {
        advance();
        Node *x = node(S_RETURN, k->line);
        if (!block_end(peek()->t) && peek()->t != T_SEMI) x->a = expr();
        return x;
    }
    }
    /* assignment or call */
    Node *first = suffixed();
    if (peek()->t == T_ASSIGN || peek()->t == T_COMMA) {
        Node *x = node(S_ASSIGN, k->line);
        vpush(&x->list, first);
        while (accept(T_COMMA)) vpush(&x->list, suffixed());
        expect(T_ASSIGN, "=");
        do vpush(&x->list2, expr()); while (accept(T_COMMA));
        for (int i = 0; i < x->list.n; i++) {
            Node *t = x->list.v[i];
            if (t->kind != E_NAME && t->kind != E_INDEX) die_at(t->line, "can't assign to this", 0, 0);
        }
        return x;
    }
    if (first->kind != E_CALL) die_at(k->line, "expected a statement (an assignment or a function call)", k->s, k->n);
    Node *x = node(S_CALL, k->line); x->a = first;
    return x;
}

static Node *block(void) {
    Node *b = node(S_DO, peek()->line);
    block_depth++;
    while (!block_end(peek()->t)) {
        if (accept(T_SEMI)) continue;
        vpush(&b->list, statement());
    }
    block_depth--;
    return b;
}

/* ---------------------------------------------------------------- codegen */

#define ROM_BASE   0x08000000u
#define CODE_START 0xCCu            /* after the 192-byte header + ARM->Thumb stub */
#define IWRAM      0x03000000u      /* the code (if it fits) and globals live here */
#define IWRAM_CODE_MAX 0x6000u     /* leave the rest of IWRAM for globals and the stack */
#define STACK_TOP  0x03007F00u

static u16 *code; static int ncode, code_cap;

static void emit(u16 h) {
    if (ncode == code_cap) {
        int cap = code_cap ? code_cap * 2 : 1 << 14; u16 *nc = alloc(sizeof(u16) * cap);
        for (int i = 0; i < ncode; i++) nc[i] = code[i];
        code = nc; code_cap = cap;
    }
    code[ncode++] = h;
}
static u32 addr_of(int pos) { return ROM_BASE + CODE_START + 2u * pos; }

/* Labels and BL fixups. */
static int *labels; static int nlabels, label_cap;
static int new_label(void) {
    if (nlabels == label_cap) {
        int cap = label_cap ? label_cap * 2 : 1024; int *nl = alloc(sizeof(int) * cap);
        for (int i = 0; i < nlabels; i++) nl[i] = labels[i];
        labels = nl; label_cap = cap;
    }
    labels[nlabels] = -1;
    return nlabels++;
}
static void place(int l) { labels[l] = ncode; }

typedef struct { int pos, label; } Fix;
static Vec fixes;
static void emit_bl_label(int l) {
    Fix *f = alloc(sizeof(Fix)); f->pos = ncode; f->label = l; vpush(&fixes, f);
    emit(0xF000); emit(0xF800);
}
static void patch_bl(int pos, int target) {
    int off = (int)(addr_of(target) - (addr_of(pos) + 4));
    code[pos] = 0xF000 | ((off >> 12) & 0x7FF);
    code[pos + 1] = 0xF800 | ((off >> 1) & 0x7FF);
}

/* 32-bit literals that point into the data section, resolved at the end. */
enum { LIT_DATA, LIT_GLOBALS, LIT_GLOBAL_BASE, LIT_BLOCK_SRC, LIT_BLOCK_WORDS, LIT_ENTRY };
typedef struct { int pos, kind, item; } Lit;
static Vec lits;

static void emit_word_load(int rd, u32 value, int fixkind, int item) {
    int pos;
    if ((addr_of(ncode) & 3) == 0) {
        emit(0x4800 | rd << 8 | 0);   /* ldr rd, [pc, #0] */
        emit(0xE001);                 /* b over the word */
        pos = ncode;
    } else {
        emit(0x4800 | rd << 8 | 1);   /* ldr rd, [pc, #4] */
        emit(0xE002);                 /* b over pad + word */
        emit(0x46C0);                 /* nop (padding) */
        pos = ncode;
    }
    emit(value & 0xFFFF); emit(value >> 16);
    if (fixkind >= 0) { Lit *l = alloc(sizeof(Lit)); l->pos = pos; l->kind = fixkind; l->item = item; vpush(&lits, l); }
}

static void emit_const(int rd, int v) {
    if (v >= 0 && v <= 255) emit(0x2000 | rd << 8 | v);                          /* movs rd, #v */
    else if (v < 0 && v >= -255) { emit(0x2000 | rd << 8 | -v); emit(0x4240 | rd << 3 | rd); } /* negs */
    else emit_word_load(rd, (u32)v, -1, 0);
}

/* Conditional jump to a label: b<!cond> over a BL. */
enum { C_EQ = 0, C_NE = 1, C_CS = 2, C_CC = 3, C_GE = 10, C_LT = 11, C_GT = 12, C_LE = 13 };
/* Backward jumps (loop back-edges) know their target, so they use the short
 * Thumb branches when in range. */
static int back_off(int l, int bits) {   /* halfword offset, or 0 if unusable */
    if (labels[l] < 0) return 0;
    int off = (int)(addr_of(labels[l]) - (addr_of(ncode) + 4)) >> 1;
    return off < 0 && off >= -(1 << (bits - 1)) ? off : 0;
}
static void emit_jcond(int cond, int l) {
    int off = back_off(l, 8);
    if (off) { emit(0xD000 | cond << 8 | (off & 0xFF)); return; }
    emit(0xD000 | (cond ^ 1) << 8 | 1); emit_bl_label(l);
}
static void emit_jump(int l) {
    int off = back_off(l, 11);
    if (off) { emit(0xE000 | (off & 0x7FF)); return; }
    emit_bl_label(l);
}

/* ------------------------------------------------------------ data items */

typedef struct { const char *s; int n; u32 offset; } Data;
static Vec data;
static int data_item(const char *s, int n) {
    for (int i = 0; i < data.n; i++) {
        Data *d = data.v[i];
        if (d->n == n && !__builtin_memcmp(d->s, s, n)) return i;
    }
    Data *d = alloc(sizeof(Data)); d->s = s; d->n = n; vpush(&data, d);
    return data.n - 1;
}
static int input_item;

/* -------------------------------------------------------------- options */

typedef struct { const char *s; int n, value; } Define;
static Define defines[64]; static int ndefines;
void ts_define(const char *name, int len, int value) {
    if (ndefines == 64) fail_msg("too many -D options");
    char *s = alloc(len); for (int i = 0; i < len; i++) s[i] = name[i];
    defines[ndefines].s = s; defines[ndefines].n = len; defines[ndefines].value = value;
    ndefines++;
}

/* ------------------------------------------------------------- functions */

typedef struct { const char *s; int n; int label, nparams, line, defined; const char *file; } Func;
static Vec funcs;
static Func *find_func(const char *s, int n) {
    for (int i = 0; i < funcs.n; i++) { Func *f = funcs.v[i]; if (f->n == n && !__builtin_memcmp(f->s, s, n)) return f; }
    return 0;
}
static Func *get_func(const char *s, int n) {
    Func *f = find_func(s, n);
    if (!f) { f = alloc(sizeof(Func)); f->s = s; f->n = n; f->label = new_label(); f->nparams = -1; vpush(&funcs, f); }
    return f;
}

/* --------------------------------------------------------------- scopes */

enum { V_LOCAL, V_GLOBAL };
typedef struct { const char *s; int n; int kind, index; } Var;
static Var *scope; static int nscope, scope_cap;
static Var *globals_list; static int nglobals, globals_cap;

static int in_main;       /* compiling the main chunk: locals become globals */
static int depth;         /* words pushed since the frame was set up */
static int nslots;        /* frame slots allocated so far in this function */
static int frame_words;   /* total frame slots for this function */
static int nparams;
static int ret_label;
static int loop_ends[256], nloops;

static void scope_push(Var v) {
    if (nscope == scope_cap) {
        int cap = scope_cap ? scope_cap * 2 : 256; Var *ns = alloc(sizeof(Var) * cap);
        for (int i = 0; i < nscope; i++) ns[i] = scope[i];
        scope = ns; scope_cap = cap;
    }
    scope[nscope++] = v;
}

static int new_global(const char *s, int n) {
    if (nglobals == globals_cap) {
        int cap = globals_cap ? globals_cap * 2 : 256; Var *ng = alloc(sizeof(Var) * cap);
        for (int i = 0; i < nglobals; i++) ng[i] = globals_list[i];
        globals_list = ng; globals_cap = cap;
    }
    Var v; v.s = s; v.n = n; v.kind = V_GLOBAL; v.index = nglobals;
    globals_list[nglobals] = v;
    return nglobals++;
}
static Var *find_global(const char *s, int n) {
    for (int i = 0; i < nglobals; i++)
        if (globals_list[i].s && globals_list[i].n == n && !__builtin_memcmp(globals_list[i].s, s, n)) return &globals_list[i];
    return 0;
}

static Var lookup(const char *s, int n, int line) {
    for (int i = nscope - 1; i >= 0; i--)
        if (scope[i].n == n && !__builtin_memcmp(scope[i].s, s, n)) return scope[i];
    Var *g = find_global(s, n);
    if (g) return *g;
    die_at(line, "unknown variable", s, n);
}

/* Declare a local (in main: a fresh static slot that only this scope sees). */
static Var declare(const char *s, int n) {
    Var v; v.s = s; v.n = n;
    if (in_main) {
        v.kind = V_GLOBAL; v.index = new_global(0, 0);  /* anonymous: not visible as a global */
    } else {
        if (nslots >= frame_words) die("internal: frame too small");
        v.kind = V_LOCAL; v.index = nslots++;
    }
    scope_push(v);
    return v;
}

/* Load / store a variable to/from register rd (r3 is used as scratch). */
static void sp_access(int store, int rd, int word) {
    if (word > 255) die("too many local variables and temporaries in one function");
    emit((store ? 0x9000 : 0x9800) | rd << 8 | word);
}
static void var_access(int store, int rd, Var v) {
    if (v.kind == V_LOCAL) {
        int word = v.index < frame_words ? depth + v.index
                 : depth + frame_words + 1 + (nparams - 1 - (v.index - frame_words));  /* parameter */
        sp_access(store, rd, word);
    } else if (v.index < 32) {
        emit((store ? 0x6000 : 0x6800) | v.index << 6 | 6 << 3 | rd);       /* ldr/str rd, [r6, #4i] */
    } else {
        emit_const(3, v.index * 4);
        emit((store ? 0x5000 : 0x5800) | 3 << 6 | 6 << 3 | rd);             /* ldr/str rd, [r6, r3] */
    }
}

static void push_r0(void) { emit(0xB401); depth++; }
static void pop_to(int r) { emit(0xBC00 | 1 << r); depth--; }

/* Count the frame slots a function body needs (one per local, two per for). */
static int count_slots(Node *x) {
    if (!x) return 0;
    int n = 0;
    switch (x->kind) {
    case S_LOCAL: n = x->list.n; break;
    case S_FOR: n = 2 + count_slots(x->c); break;
    case S_IF:
        for (int i = 0; i < x->list2.n; i++) n += count_slots(x->list2.v[i]);
        n += count_slots(x->a); break;
    case S_WHILE: case S_REPEAT: n = count_slots(x->b); break;
    case S_DO: for (int i = 0; i < x->list.n; i++) n += count_slots(x->list.v[i]); if (x->a) n += count_slots(x->a); break;
    }
    return n;
}

/* ------------------------------------------------------------ expressions */

static void gen(Node *x);
static void gen_cond(Node *x, int label, int jump_if);

static void call_func(const char *s, int n, int nargs, int line) {
    Func *f = get_func(s, n);
    if (!f->line) { f->line = line; f->file = cur_file; }
    emit_bl_label(f->label);
    if (nargs) { emit(0xB000 | nargs); depth -= nargs; }   /* add sp, #4n */
}

/* Call a one-argument helper with r0 as its argument. */
static void call1(const char *name, int line) { push_r0(); call_func(name, slen(name), 1, line); }

static int cmp_cond(int op) {
    switch (op) {
    case T_EQ: return C_EQ; case T_NE: return C_NE; case T_LT: return C_LT;
    case T_LE: return C_LE; case T_GT: return C_GT; case T_GE: return C_GE;
    }
    return -1;
}

/* Evaluate a then b; leave a in r0 and b in r1. */
static void gen_pair(Node *a, Node *b) {
    gen(a);
    if (b->kind == E_NUM && b->num >= 0 && b->num <= 255) { emit(0x2100 | b->num); return; }  /* movs r1, #k */
    push_r0(); gen(b); emit(0x1C01); pop_to(0);   /* mov r1, r0; pop {r0} */
}

/* Inline bounds-checked a[i]: r0 = array, r1 = 1-based index. store: r2 = value. */
static void emit_index(int store, int line) {
    emit(0x3901);                                   /* subs r1, #1 */
    emit(0x6803);                                   /* ldr r3, [r0, #0]  (length) */
    emit(0x4299);                                   /* cmp r1, r3 */
    int bcc = ncode; emit(0xD300);                  /* bcc ok (unsigned: also catches i < 1) */
    emit_const(0, line); emit(0xB401);              /* push line */
    Func *f = get_func("__index_error", 13); emit_bl_label(f->label);
    code[bcc] = 0xD300 | (((ncode - bcc - 2)) & 0xFF);
    emit(0x6843);                                   /* ldr r3, [r0, #4]  (element size) */
    emit(0x3008);                                   /* adds r0, #8 */
    emit(0x2B01);                                   /* cmp r3, #1 */
    emit(0xD101);                                   /* bne words */
    emit(store ? 0x5442 : 0x5C40);                  /* strb r2,[r0,r1] / ldrb r0,[r0,r1] */
    emit(0xE001);                                   /* b done */
    emit(0x0089);                                   /* words: lsls r1, r1, #2 */
    emit(store ? 0x5042 : 0x5840);                  /* str r2,[r0,r1] / ldr r0,[r0,r1] */
}

static void gen_call(Node *x) {
    int n = x->list.n;
    #define ARGS(k) if (n != k) die_at(x->line, "wrong number of arguments to", x->s, x->n)
    if (seq(x->s, x->n, "print")) {
        for (int i = 0; i < n; i++) {
            Node *a = x->list.v[i];
            if (i) { emit_const(0, ' '); call1("__putc", x->line); }
            gen(a);
            call1(a->kind == E_STR ? "__puts" : "__putn", x->line);
        }
        emit_const(0, '\n'); call1("__putc", x->line);
        emit_const(0, 0);
        return;
    }
    static const char *peeks[] = { "peek8", "peek16", "peek32" };
    static const u16 ld[] = { 0x7800, 0x8800, 0x6800 }, st[] = { 0x7001, 0x8001, 0x6001 };
    for (int k = 0; k < 3; k++)
        if (seq(x->s, x->n, peeks[k])) { ARGS(1); gen(x->list.v[0]); emit(ld[k]); return; }
    if (seq(x->s, x->n, "option")) {  /* compile-time constant from -D name=value */
        ARGS(1);
        Node *a = x->list.v[0];
        if (a->kind != E_STR) die_at(x->line, "option needs a string literal, like option(\"autoplay\")", 0, 0);
        int v = 0;
        for (int i = 0; i < ndefines; i++)
            if (defines[i].n == a->n && !__builtin_memcmp(defines[i].s, a->s, a->n)) v = defines[i].value;
        emit_const(0, v);
        return;
    }
    static const char *pokes[] = { "poke8", "poke16", "poke32" };
    for (int k = 0; k < 3; k++)
        if (seq(x->s, x->n, pokes[k])) { ARGS(2); gen_pair(x->list.v[0], x->list.v[1]); emit(st[k]); emit_const(0, 0); return; }
    /* A user function: push the arguments left to right, then call.
     * Argument counts are checked once every function is known. */
    for (int i = 0; i < n; i++) { gen(x->list.v[i]); push_r0(); }
    call_func(x->s, x->n, n, x->line);
}

static int is_builtin(const char *s, int n) {
    static const char *names[] = { "print", "peek8", "peek16", "peek32", "poke8", "poke16", "poke32", "option" };
    for (int i = 0; i < 8; i++) if (seq(s, n, names[i])) return 1;
    return 0;
}

static Vec call_sites;  /* for checking argument counts after parsing */
typedef struct { const char *s; int n, nargs, line; const char *file; } Site;

static void gen(Node *x) {
    cur_line = x->line;
    switch (x->kind) {
    case E_NUM: emit_const(0, x->num); return;
    case E_STR: emit_word_load(0, 0, LIT_DATA, data_item(x->s, x->n)); return;
    case E_NAME:
        if (seq(x->s, x->n, "input")) { emit_word_load(0, 0, LIT_DATA, input_item); return; }
        var_access(0, 0, lookup(x->s, x->n, x->line));
        return;
    case E_INDEX: gen_pair(x->a, x->b); emit_index(0, x->line); return;
    case E_CALL: {
        Site *s = alloc(sizeof(Site)); s->s = x->s; s->n = x->n; s->nargs = x->list.n; s->line = x->line; s->file = cur_file;
        vpush(&call_sites, s);
        gen_call(x); return;
    }
    case E_TABLE: {
        int n = x->list.n;
        emit_const(0, n); call1("array", x->line);
        push_r0();
        for (int i = 0; i < n; i++) {
            gen(x->list.v[i]);
            emit(0x1C02);                           /* mov r2, r0 */
            sp_access(0, 1, 0);                     /* ldr r1, [sp]  (the array) */
            if (2 + i < 32) emit(0x6000 | (2 + i) << 6 | 1 << 3 | 2);  /* str r2, [r1, #8+4i] */
            else { emit_const(3, 8 + 4 * i); emit(0x5000 | 3 << 6 | 1 << 3 | 2); }
        }
        pop_to(0);
        return;
    }
    case E_UN:
        gen(x->a);
        switch (x->op) {
        case T_MINUS: emit(0x4240); return;              /* negs r0, r0 */
        case T_TILDE: emit(0x43C0); return;              /* mvns r0, r0 */
        case T_HASH: emit(0x6800); return;               /* ldr r0, [r0]  (length) */
        case T_NOT:
            emit(0x2800);                                /* cmp r0, #0 */
            emit(0xD001); emit(0x2000); emit(0xE000); emit(0x2001);  /* r0 = (r0 == 0) */
            return;
        }
        return;
    case E_AND: case E_OR: {
        int end = new_label();
        gen(x->a);
        emit(0x2800);                                    /* cmp r0, #0 */
        emit_jcond(x->kind == E_AND ? C_EQ : C_NE, end); /* short-circuit with r0 as the result */
        gen(x->b);
        place(end);
        return;
    }
    case E_BIN: {
        int c = cmp_cond(x->op);
        if (x->op == T_IDIV || x->op == T_MOD) {
            gen(x->a); push_r0(); gen(x->b); push_r0();
            call_func(x->op == T_IDIV ? "__div" : "__mod", 5, 2, x->line);
            return;
        }
        gen_pair(x->a, x->b);
        if (c >= 0) {
            emit(0x4288);                                /* cmp r0, r1 */
            emit(0xD000 | c << 8 | 1); emit(0x2000); emit(0xE000); emit(0x2001);
            return;
        }
        switch (x->op) {
        case T_PLUS:  emit(0x1840); return;              /* adds r0, r0, r1 */
        case T_MINUS: emit(0x1A40); return;              /* subs r0, r0, r1 */
        case T_STAR:  emit(0x4348); return;              /* muls r0, r1 */
        case T_AMP:   emit(0x4008); return;              /* ands r0, r1 */
        case T_PIPE:  emit(0x4308); return;              /* orrs r0, r1 */
        case T_TILDE: emit(0x4048); return;              /* eors r0, r1 */
        case T_SHL:   emit(0x4088); return;              /* lsls r0, r1 */
        case T_SHR:   emit(0x40C8); return;              /* lsrs r0, r1 */
        }
        die("internal: unknown operator");
    }
    }
}

/* Jump to `label` if x is truthy (jump_if = 1) or falsy (jump_if = 0).
 * Comparisons and and/or/not compile straight to branches. */
static void gen_cond(Node *x, int label, int jump_if) {
    cur_line = x->line;
    if (x->kind == E_BIN && cmp_cond(x->op) >= 0) {
        gen_pair(x->a, x->b);
        emit(0x4288);                                    /* cmp r0, r1 */
        int c = cmp_cond(x->op);
        emit_jcond(jump_if ? c : c ^ 1, label);
        return;
    }
    if (x->kind == E_UN && x->op == T_NOT) { gen_cond(x->a, label, !jump_if); return; }
    if (x->kind == E_AND || x->kind == E_OR) {
        int is_and = x->kind == E_AND;
        if (is_and != jump_if) {        /* and/jump-if-false, or/jump-if-true: either side decides */
            gen_cond(x->a, label, jump_if);
            gen_cond(x->b, label, jump_if);
        } else {
            int skip = new_label();
            gen_cond(x->a, skip, !jump_if);
            gen_cond(x->b, label, jump_if);
            place(skip);
        }
        return;
    }
    gen(x);
    emit(0x2800);                                        /* cmp r0, #0 */
    emit_jcond(jump_if ? C_NE : C_EQ, label);
}

/* ------------------------------------------------------------- statements */

static void stmt(Node *x);
static void gen_function(Node *f);
static void gen_block(Node *b) {
    int mark = nscope;
    for (int i = 0; i < b->list.n; i++) stmt(b->list.v[i]);
    nscope = mark;
}

static void store_target(Node *t) {  /* value is in r0 */
    if (t->kind == E_NAME) {
        if (seq(t->s, t->n, "input")) die_at(t->line, "can't assign to input", 0, 0);
        Var v;
        int found = 0;
        for (int i = nscope - 1; i >= 0; i--)
            if (scope[i].n == t->n && !__builtin_memcmp(scope[i].s, t->s, t->n)) { v = scope[i]; found = 1; break; }
        if (!found) {
            Var *g = find_global(t->s, t->n);
            if (!g) { new_global(t->s, t->n); g = find_global(t->s, t->n); }
            v = *g;
        }
        var_access(1, 0, v);
        return;
    }
    /* a[i] = r0 */
    push_r0();
    gen_pair(t->a, t->b);
    pop_to(2);
    emit_index(1, t->line);
}

static void stmt(Node *x) {
    cur_line = x->line;
    switch (x->kind) {
    case S_LOCAL: {
        int nn = x->list.n, ne = x->list2.n;
        if (ne > nn) die("more values than names in local");
        if (nn == 1) {
            if (ne) gen(x->list2.v[0]); else emit_const(0, 0);
            Tok *k = x->list.v[0];
            Var v = declare(k->s, k->n); var_access(1, 0, v);
            return;
        }
        for (int i = 0; i < nn; i++) { if (i < ne) gen(x->list2.v[i]); else emit_const(0, 0); push_r0(); }
        Var vs[64];
        if (nn > 64) die("too many names in one local");
        for (int i = 0; i < nn; i++) { Tok *k = x->list.v[i]; vs[i] = declare(k->s, k->n); }
        for (int i = nn - 1; i >= 0; i--) { pop_to(0); var_access(1, 0, vs[i]); }
        return;
    }
    case S_ASSIGN: {
        int nt = x->list.n, ne = x->list2.n;
        if (nt != ne) die("the number of targets and values in an assignment must match");
        if (nt == 1) { gen(x->list2.v[0]); store_target(x->list.v[0]); return; }
        for (int i = 0; i < ne; i++) { gen(x->list2.v[i]); push_r0(); }
        for (int i = nt - 1; i >= 0; i--) { pop_to(0); store_target(x->list.v[i]); }
        return;
    }
    case S_CALL: gen(x->a); return;
    case S_IF: {
        int end = new_label();
        for (int i = 0; i < x->list.n; i++) {
            int next = new_label();
            gen_cond(x->list.v[i], next, 0);
            gen_block(x->list2.v[i]);
            if (i + 1 < x->list.n || x->a) emit_jump(end);
            place(next);
        }
        if (x->a) gen_block(x->a);
        place(end);
        return;
    }
    case S_WHILE: {
        int top = new_label(), end = new_label();
        place(top);
        gen_cond(x->a, end, 0);
        if (nloops == 256) die("loops nested too deeply");
        loop_ends[nloops++] = end;
        gen_block(x->b);
        nloops--;
        emit_jump(top);
        place(end);
        return;
    }
    case S_REPEAT: {
        int top = new_label(), end = new_label();
        place(top);
        loop_ends[nloops++] = end;
        int mark = nscope;
        for (int i = 0; i < x->b->list.n; i++) stmt(x->b->list.v[i]);
        gen_cond(x->a, top, 0);   /* the condition can see the body's locals */
        nscope = mark;
        nloops--;
        place(end);
        return;
    }
    case S_FOR: {
        int mark = nscope;
        gen(x->a);
        Var limit; limit.s = ""; limit.n = 0;
        Var iv;
        /* evaluate the limit before the loop variable is in scope */
        push_r0(); gen(x->b);
        limit = declare("", 0); var_access(1, 0, limit);
        pop_to(0);
        iv = declare(x->s, x->n); var_access(1, 0, iv);
        int top = new_label(), end = new_label();
        place(top);
        var_access(0, 0, iv); var_access(0, 1, limit);
        emit(0x4288);                                        /* cmp r0, r1 */
        emit_jcond(x->num > 0 ? C_GT : C_LT, end);
        loop_ends[nloops++] = end;
        gen_block(x->c);
        nloops--;
        var_access(0, 0, iv);
        if (x->num > 0 && x->num < 256) emit(0x3000 | x->num);          /* adds r0, #k */
        else if (x->num < 0 && x->num > -256) emit(0x3800 | -x->num);   /* subs r0, #k */
        else { emit_const(1, x->num); emit(0x1840); }
        var_access(1, 0, iv);
        emit_jump(top);
        place(end);
        nscope = mark;
        return;
    }
    case S_BREAK:
        if (!nloops) die("break outside a loop");
        emit_jump(loop_ends[nloops - 1]);
        return;
    case S_RETURN:
        if (x->a) gen(x->a); else emit_const(0, 0);
        if (!x->num) emit_jump(ret_label);   /* num = 1: last statement, falls through */
        return;
    case S_DO: gen_block(x->a ? x->a : x); return;
    case S_FUNC: {
        /* Compiled right here, so it sees the top-level locals declared above
         * it. The main chunk jumps over the body. */
        int after = new_label();
        emit_jump(after);
        int sd = depth, sn = nslots, sf = frame_words, sp = nparams, sr = ret_label, sl = nloops, sm = in_main;
        gen_function(x);
        depth = sd; nslots = sn; frame_words = sf; nparams = sp; ret_label = sr; nloops = sl; in_main = sm;
        place(after);
        return;
    }
    }
}

/* Compile one function: params are frame slots above the saved lr. */
static void gen_function(Node *f) {
    Func *fn = get_func(f->s, f->n);
    if (fn->defined) die_at(f->line, "function defined twice:", f->s, f->n);
    fn->defined = 1; fn->nparams = f->list.n;
    place(fn->label);
    in_main = 0; depth = 0; nslots = 0; nloops = 0;
    frame_words = count_slots(f->a);
    nparams = f->list.n;
    if (frame_words > 127) die_at(f->line, "too many local variables in", f->s, f->n);
    int mark = nscope;
    for (int i = 0; i < nparams; i++) {
        Tok *p = f->list.v[i]; Var v; v.s = p->s; v.n = p->n; v.kind = V_LOCAL; v.index = frame_words + i;
        scope_push(v);
    }
    ret_label = new_label();
    emit(0xB500);                                   /* push {lr} */
    if (frame_words) emit(0xB080 | frame_words);    /* sub sp, #4L */
    Node *last = f->a->list.n ? f->a->list.v[f->a->list.n - 1] : 0;
    int ends_in_return = last && last->kind == S_RETURN;
    if (ends_in_return) last->num = 1;
    gen_block(f->a);
    if (!ends_in_return) emit_const(0, 0);          /* falling off the end returns 0 */
    place(ret_label);
    if (frame_words) emit(0xB000 | frame_words);    /* add sp, #4L */
    emit(0xBD00);                                   /* pop {pc} */
    nscope = mark;
}

/* Before compiling, create a global for every name that is ever assigned, so
 * a function can use a global that's only assigned further down the file. */
static void collect_globals(Node *x) {
    if (!x) return;
    if (x->kind == S_ASSIGN)
        for (int i = 0; i < x->list.n; i++) {
            Node *t = x->list.v[i];
            if (t->kind == E_NAME && !find_global(t->s, t->n)) new_global(t->s, t->n);
        }
    if (x->kind == S_DO) for (int i = 0; i < x->list.n; i++) collect_globals(x->list.v[i]);
    if (x->kind == S_IF) for (int i = 0; i < x->list2.n; i++) collect_globals(x->list2.v[i]);
    if (x->kind == S_DO || x->kind == S_IF || x->kind == S_FUNC) collect_globals(x->a);
    if (x->kind == S_WHILE || x->kind == S_REPEAT) collect_globals(x->b);
    if (x->kind == S_FOR) collect_globals(x->c);
}

/* --------------------------------------------------------------- program */

typedef struct { Node *chunk; const char *file; } Unit;

static Node *parse(const char *file, const char *s, int n) {
    cur_file = file;
    lex(s, n);
    tp = 0; block_depth = 0;
    Node *b = block();
    if (peek()->t != T_EOF) die_at(peek()->line, "unexpected", peek()->s, peek()->n);
    return b;
}

/* ROM bytes */
static u8 *rom; static u32 rom_n, rom_cap;
static void rom_put(const void *p, u32 n) {
    if (rom_n + n > rom_cap) {
        u32 cap = rom_cap ? rom_cap : 1 << 16; while (cap < rom_n + n) cap *= 2;
        u8 *nr = alloc(cap); for (u32 i = 0; i < rom_n; i++) nr[i] = rom[i];
        rom = nr; rom_cap = cap;
    }
    for (u32 i = 0; i < n; i++) rom[rom_n + i] = ((const u8 *)p)[i];
    rom_n += n;
}
static void rom_u32(u32 v) { u8 b[4] = { v, v >> 8, v >> 16, v >> 24 }; rom_put(b, 4); }
static void rom_align(void) { u8 z = 0; while (rom_n & 3) rom_put(&z, 1); }

void ts_compile(const char *name, const char *src, int srclen, const char *input, int inlen) {
    input_item = data_item(input, inlen);
    ((Data *)data.v[input_item])->s = input;

    Node *units[2];
    const char *files[2] = { "prelude.tree", name };
    units[0] = parse(files[0], (const char *)prelude_tree, (int)prelude_tree_len);
    units[1] = parse(files[1], src, srclen);
    collect_globals(units[0]); collect_globals(units[1]);

    /* Boot (runs from ROM): set up the stack, speed up cartridge access,
     * then copy the program into IWRAM, where Thumb code runs several times
     * faster, and jump to it. Everything after `block` is position-independent
     * (relative BLs, PC-relative literals, absolute addresses only for data),
     * so it runs unchanged from either place. If it doesn't fit, it runs from
     * ROM: the copy count is 0 and the entry point is the ROM address. */
    emit_word_load(0, STACK_TOP, -1, 0);
    emit(0x4685);                                   /* mov sp, r0 */
    emit_word_load(0, 0x04000204, -1, 0);           /* WAITCNT */
    emit_word_load(1, 0x4317, -1, 0);               /* ROM 3/1 wait states + prefetch */
    emit(0x8001);                                   /* strh r1, [r0] */
    emit_word_load(1, 0, LIT_BLOCK_SRC, 0);
    emit_word_load(2, IWRAM, -1, 0);
    emit_word_load(3, 0, LIT_BLOCK_WORDS, 0);
    emit(0x2B00); emit(0xD005); emit(0x6808); emit(0x6010);      /* copy loop: cmp r3,#0; beq; ldr; str */
    emit(0x3104); emit(0x3204); emit(0x3B01); emit(0xE7F7);      /* adds r1,#4; adds r2,#4; subs r3,#1; b */
    emit_word_load(0, 0, LIT_ENTRY, 0);
    emit(0x4700);                                   /* bx r0 */
    while (addr_of(ncode) & 3) emit(0x46C0);        /* nop: the block starts word-aligned */
    int block = ncode;

    /* Entry: point r6 at the globals, zero them, run main, report, halt. */
    emit_word_load(6, 0, LIT_GLOBAL_BASE, 0);       /* r6 = globals */
    emit_word_load(1, 0, LIT_GLOBALS, 0);           /* r1 = number of globals */
    emit(0x2000);                                   /* movs r0, #0 */
    emit(0x1C32);                                   /* mov r2, r6 */
    emit(0x2900); emit(0xD003); emit(0x6010); emit(0x3204); emit(0x3901); emit(0xE7F9);  /* zero loop */
    Func *mainf = get_func("__main", 6);
    emit_bl_label(mainf->label);
    Func *done = get_func("__done", 6);             /* prelude: report that we finished */
    emit_bl_label(done->label);
    emit(0xE7FE);                                   /* b .  (halt) */

    /* Main chunk: prelude statements, then the program's, as one function. */
    place(mainf->label); mainf->defined = 1; mainf->nparams = 0;
    in_main = 1; depth = 0; frame_words = 0; nslots = 0; nparams = 0; nloops = 0;
    ret_label = new_label();
    emit(0xB500);                                   /* push {lr} */
    for (int u = 0; u < 2; u++) {
        cur_file = files[u];
        int mark = nscope;
        for (int i = 0; i < units[u]->list.n; i++) stmt(units[u]->list.v[i]);
        nscope = mark;
    }
    place(ret_label);
    emit(0xBD00);                                   /* pop {pc} */

    /* Every call must name a defined function with the right arity. */
    for (int i = 0; i < call_sites.n; i++) {
        Site *s = call_sites.v[i];
        if (is_builtin(s->s, s->n)) continue;
        Func *f = find_func(s->s, s->n);
        if (!f || !f->defined) { cur_file = s->file; die_at(s->line, "unknown function", s->s, s->n); }
        if (f->nparams != s->nargs) { cur_file = s->file; die_at(s->line, "wrong number of arguments to", s->s, s->n); }
    }
    for (int i = 0; i < funcs.n; i++) {
        Func *f = funcs.v[i];
        if (!f->defined) { cur_file = f->file ? f->file : "prelude.tree"; die_at(f->line, "unknown function", f->s, f->n); }
    }

    for (int i = 0; i < fixes.n; i++) {
        Fix *f = fixes.v[i];
        patch_bl(f->pos, labels[f->label]);
    }

    /* Lay out: header, stub, code, then data items (each [len][1][bytes]). */
    u32 code_end = CODE_START + 2u * ncode;
    u32 off = (code_end + 3) & ~3u;
    for (int i = 0; i < data.n; i++) {
        Data *d = data.v[i];
        d->offset = off;
        off += 8 + ((d->n + 3) & ~3u);
    }
    u32 block_bytes = (2u * (ncode - block) + 3) & ~3u;
    int in_iwram = block_bytes <= IWRAM_CODE_MAX;
    u32 globals_base = in_iwram ? IWRAM + block_bytes : IWRAM;
    for (int i = 0; i < lits.n; i++) {
        Lit *l = lits.v[i];
        u32 v = 0;
        switch (l->kind) {
        case LIT_DATA: v = ROM_BASE + ((Data *)data.v[l->item])->offset; break;
        case LIT_GLOBALS: v = (u32)nglobals; break;
        case LIT_GLOBAL_BASE: v = globals_base; break;
        case LIT_BLOCK_SRC: v = addr_of(block); break;
        case LIT_BLOCK_WORDS: v = in_iwram ? block_bytes / 4 : 0; break;
        case LIT_ENTRY: v = (in_iwram ? IWRAM : addr_of(block)) | 1; break;
        }
        code[l->pos] = v & 0xFFFF; code[l->pos + 1] = v >> 16;
    }
    if (globals_base + 4u * nglobals > STACK_TOP - 0x1000) fail_msg("too many globals");

    /* Header */
    u8 hdr[192] = { 0 };
    u32 b = 0xEA000000u | ((0xC0 - 8) >> 2);        /* ARM: b 0xC0 */
    hdr[0] = b; hdr[1] = b >> 8; hdr[2] = b >> 16; hdr[3] = b >> 24;
    /* 0x04-0x9F: Nintendo logo. Left zero; see README for real hardware. */
    const char *title = "TREESCRIPT";
    for (int i = 0; title[i]; i++) hdr[0xA0 + i] = title[i];
    hdr[0xAC] = 'C'; hdr[0xAD] = 'T'; hdr[0xAE] = 'S'; hdr[0xAF] = 'E';   /* game code */
    hdr[0xB0] = '0'; hdr[0xB1] = '0';                                     /* maker */
    hdr[0xB2] = 0x96;                                                     /* fixed */
    u8 sum = 0; for (int i = 0xA0; i <= 0xBC; i++) sum += hdr[i];
    hdr[0xBD] = (u8)(-(sum + 0x19));                                      /* complement check */
    rom_put(hdr, 192);
    /* Jump to the Thumb code by its absolute cartridge address. (A purely
     * PC-relative start makes mGBA guess that a small ROM is a multiboot image
     * and run it from EWRAM, where the heap lives.) */
    rom_u32(0xE59F0000);                            /* ARM: ldr r0, [pc]   (the word at 0xC8) */
    rom_u32(0xE12FFF10);                            /* ARM: bx r0 */
    rom_u32(ROM_BASE + CODE_START + 1);             /* Thumb code at 0xCC (bit 0 = Thumb) */
    for (int i = 0; i < ncode; i++) { u8 h[2] = { code[i], code[i] >> 8 }; rom_put(h, 2); }
    rom_align();
    for (int i = 0; i < data.n; i++) {
        Data *d = data.v[i];
        rom_u32(d->n); rom_u32(1);
        rom_put(d->s, d->n);
        rom_align();
    }
    plat_rom((const char *)rom, rom_n);
}
