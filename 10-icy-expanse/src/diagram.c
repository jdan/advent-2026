/* Class diagrams. Included by joop.c.
 *
 * The layout is layered (Sugiyama's method), in character cells, so the same
 * layout is drawn either with box-drawing characters or as SVG:
 *
 *   1. nodes and edges from the linked classes
 *   2. ranks: superclasses above subclasses, owners above what they refer to
 *   3. order within each rank, to reduce crossings
 *   4. x positions: each node as near its neighbours as the spacing allows
 *   5. edges run in channels between ranks, each horizontal run on its own track
 */

enum { E_INHERIT, E_IMPLEMENT, E_ASSOC, E_DEPEND };
enum { ML_STATIC = 1, ML_ABSTRACT = 2, ML_RULE = 4, ML_CENTER = 8, ML_BOLD = 16 };
typedef struct { const char *s; int flags; } MLine;
typedef struct {
    Class *c;                              /* 0: a bend in a long edge */
    MLine *lines; int nlines, external;
    const char **loops; int nloops, loopw;  /* fields that refer to the class itself */
    int w, h, rank, pos, x, y; int bary, weight;
} DNode;
typedef struct { int up, down, kind, flip, *via, nvia; const char *label; } DEdge;   /* flip: the arrowhead is at the upper end */
typedef struct { int edge, a, b, off_a, off_b, xa, xb, net; } Piece;           /* the part of an edge between two ranks */

static DNode *dn; static int ndn;
static DEdge *de; static int nde;
static Piece *dp; static int ndp;

static int ulen(const char *s) { int n = 0; for (; *s; s++) n += (*s & 0xC0) != 0x80; return n; }

static void sig_type(Buf *b, Type *t) { if (t && t->special != T_VOID) { bstr(b, " : "); type_name(b, t); } }
static const char *signature(Method *m, int brief) {
    Buf b = {0}; Fn *f = m->fn;
    bstr(&b, m->vis == PUBLIC ? "+ " : m->vis == PROTECTED ? "# " : "- "); bstr(&b, NAME(m->sym)); bchar(&b, '(');
    for (int i = 0; i < f->nparams; i++) {
        Param *p = &f->params[i]; if (i) bstr(&b, ", ");
        if (!brief || !p->type) bstr(&b, p->var->sym ? NAME(p->var->sym) : "_");
        if (p->type) { if (!brief) bstr(&b, " : "); type_name(&b, p->type); }
    }
    if (f->rest) { if (f->nparams) bstr(&b, ", "); bchar(&b, '*'); bstr(&b, NAME(f->rest->sym)); }
    bchar(&b, ')'); sig_type(&b, f->ret);
    if (!brief && ulen(b.p) > 48) return signature(m, 1);
    return b.p;
}

static int find_node(Class *c) { for (int i = 0; i < ndn; i++) if (dn[i].c == c) return i; return -1; }
static int add_node(Class *c, int external) {
    int i = find_node(c); if (i >= 0) return i;
    DNode n = {0}; n.c = c; n.external = external; PUSH(dn, ndn, n); return ndn - 1;
}
static void line_(DNode *n, const char *s, int flags) { MLine l = {s, flags}; PUSH(n->lines, n->nlines, l); }

static void fill_node(DNode *n) {
    Class *c = n->c;
    if (c->is_iface) line_(n, "«interface»", ML_CENTER);
    else if (c->is_abstract) line_(n, "«abstract»", ML_CENTER);
    else if (c->is_final && !n->external) line_(n, "«final»", ML_CENTER);
    line_(n, NAME(c->sym), ML_CENTER | ML_BOLD | (c->is_abstract ? ML_ABSTRACT : 0));
    if (!n->external) {
        int rule = 0;
        for (int i = 0; i < c->nstatics; i++) {
            Static *s = &c->statics[i]; Buf b = {0};
            if (!rule++) line_(n, 0, ML_RULE);
            bstr(&b, s->is_const ? "+ " : "# "); bstr(&b, NAME(s->sym) + (s->is_const ? 0 : 2));
            if (s->type) sig_type(&b, s->type);
            else if (s->init && s->init->k == N_INT) { bstr(&b, " = "); bint(&b, s->init->ival); }
            else if (s->init && s->init->k == N_STR && s->init->slen < 20) {
                bstr(&b, " = \""); for (int k = 0; k < s->init->slen; k++) { if (s->init->str[k] == '\n') bstr(&b, "\\n"); else bchar(&b, s->init->str[k]); }
                bchar(&b, '"');
            }
            line_(n, b.p, ML_STATIC);
        }
        for (int i = 0; i < c->nfields; i++) {
            Field *f = &c->fields[i]; Buf b = {0}; int vis = PROTECTED;        /* subclasses can see fields */
            for (int k = 0; k < c->nown; k++) if (c->own[k]->kind == M_GETTER && c->own[k]->field == f->sym) vis = c->own[k]->vis;
            if (!rule++) line_(n, 0, ML_RULE);
            bstr(&b, vis == PUBLIC ? "+ " : vis == PROTECTED ? "# " : "- "); bstr(&b, NAME(f->sym) + 1); sig_type(&b, f->type);
            line_(n, b.p, 0);
        }
        rule = 0;
        for (int i = 0; i < c->nown; i++) {
            Method *m = c->own[i]; if (!m->fn) continue;
            if (!rule++) line_(n, 0, ML_RULE);
            line_(n, signature(m, 0), (m->is_static ? ML_STATIC : 0) | (m->kind == M_ABSTRACT ? ML_ABSTRACT : 0));
        }
    }
    n->h = n->nlines + 2;
    for (int i = 0; i < n->nlines; i++) if (n->lines[i].s && ulen(n->lines[i].s) + 4 > n->w) n->w = ulen(n->lines[i].s) + 4;
}

static int related(int a, int b) {
    for (int i = 0; i < nde; i++) if ((de[i].up == a && de[i].down == b) || (de[i].up == b && de[i].down == a)) return 1;
    return 0;
}
static int reaches(int a, int b) {
    if (a == b) return 1;
    for (int i = 0; i < nde; i++) if (de[i].up == a && reaches(de[i].down, b)) return 1;
    return 0;
}
/* kind: up is the superclass (or the owner of the reference). Turned over if it would make a cycle. */
static void add_edge(int up, int down, int kind, const char *label) {
    DEdge e = {up, down, kind, kind == E_INHERIT || kind == E_IMPLEMENT, 0, 0, label};
    if (reaches(down, up)) { e.up = down; e.down = up; e.flip = !e.flip; }
    PUSH(de, nde, e);
}

static void refer(int from, Type *t, const char *name, int many) {
    for (; t; t = t->alt) {
        for (int i = 0; i < t->nargs; i++) refer(from, t->args[i], name, 1);
        int to = t->cls ? find_node(t->cls) : -1; if (to < 0 || dn[to].external) continue;
        Buf b = {0}; bstr(&b, name); bstr(&b, many ? " *" : t->nullable ? " 0..1" : "");
        if (to == from) { PUSH(dn[from].loops, dn[from].nloops, b.p); if (ulen(b.p) + 6 > dn[from].loopw) dn[from].loopw = ulen(b.p) + 6; }
        else add_edge(from, to, E_ASSOC, b.p);
    }
}
static void depend(int from, Class *c) {
    int to = find_node(c); if (to < 0 || dn[to].external || to == from || related(from, to)) return;
    if (isa[dn[from].c->id][c->id] || isa[c->id][dn[from].c->id]) return;         /* the inheritance arrow says enough */
    for (Class *s = dn[from].c->super; s; s = s->super) {        /* already said by a superclass */
        int k = find_node(s); if (k < 0) continue;
        for (int i = 0; i < nde; i++) if (de[i].kind >= E_ASSOC && ((de[i].up == k && de[i].down == to) || (de[i].up == to && de[i].down == k))) return;
    }
    add_edge(from, to, E_DEPEND, 0);
}
static void depend_type(int from, Type *t) {
    for (; t; t = t->alt) { for (int i = 0; i < t->nargs; i++) depend_type(from, t->args[i]); if (t->cls) depend(from, t->cls); }
}

static void build_graph(void) {
    dn = 0; de = 0; dp = 0; ndn = nde = ndp = 0;
    for (int i = 1; i < nclasses; i++) if (!classes[i]->file->is_prelude) add_node(classes[i], 0);
    int n = ndn;
    for (int i = 0; i < n; i++) {
        Class *c = dn[i].c;
        if (c->super && c->super != C_Object) add_edge(add_node(c->super, c->super->file->is_prelude), i, E_INHERIT, 0);
        for (int k = 0; k < c->nifaces; k++) add_edge(add_node(c->ifaces[k], c->ifaces[k]->file->is_prelude), i, E_IMPLEMENT, 0);
    }
    for (int i = 0; i < ndn; i++) fill_node(&dn[i]);
    for (int i = 0; i < n; i++) for (int k = 0; k < dn[i].c->nfields; k++) refer(i, dn[i].c->fields[k].type, NAME(dn[i].c->fields[k].sym) + 1, 0);
    for (int i = 0; i < n; i++) {
        Class *c = dn[i].c;
        for (int k = 0; k < c->nown; k++) if (c->own[k]->fn) {
            for (int j = 0; j < c->own[k]->fn->nparams; j++) depend_type(i, c->own[k]->fn->params[j].type);
            depend_type(i, c->own[k]->fn->ret);
        }
        for (int k = 0; k < c->nuses; k++) depend(i, c->uses[k]);
    }
}

/* ---- ranks and order ---- */

static int nranks; static int *rank_n, **rank_v;      /* the nodes in each rank, left to right */

static void assign_ranks(void) {
    for (int go = 1; go;) { go = 0; for (int i = 0; i < nde; i++) if (dn[de[i].down].rank <= dn[de[i].up].rank) { dn[de[i].down].rank = dn[de[i].up].rank + 1; go = 1; } }
    for (int go = 1; go;) {                 /* bring nodes with nothing above them down to what's below them */
        go = 0;
        for (int i = 0; i < ndn; i++) {
            int above = 0, low = 1 << 20;
            for (int k = 0; k < nde; k++) { if (de[k].down == i) above = 1; if (de[k].up == i && dn[de[k].down].rank < low) low = dn[de[k].down].rank; }
            if (!above && low < 1 << 20 && dn[i].rank < low - 1) { dn[i].rank = low - 1; go = 1; }
        }
    }
    nranks = 0;
    for (int i = 0; i < ndn; i++) if (dn[i].rank >= nranks) nranks = dn[i].rank + 1;
    for (int i = 0; i < nde; i++) {
        int prev = de[i].up;
        for (int r = dn[prev].rank + 1; r <= dn[de[i].down].rank; r++) {
            int to = de[i].down;
            if (r < dn[to].rank) { DNode v = {0}; v.w = v.h = 1; v.rank = r; PUSH(dn, ndn, v); to = ndn - 1; PUSH(de[i].via, de[i].nvia, to); }
            Piece p = {i, prev, to, 0, 0, 0, 0, 0}; PUSH(dp, ndp, p); prev = to;
        }
    }
    rank_n = pnew(sizeof(int) * (usize)nranks); rank_v = pnew(sizeof(int *) * (usize)nranks);
    for (int i = 0; i < ndn; i++) { int r = dn[i].rank; dn[i].pos = rank_n[r]; PUSH(rank_v[r], rank_n[r], i); }
}
static int crossings(void) {
    int n = 0;
    for (int i = 0; i < ndp; i++) for (int k = i + 1; k < ndp; k++) {
        if (dn[dp[i].a].rank != dn[dp[k].a].rank) continue;
        int a = dn[dp[i].a].pos - dn[dp[k].a].pos, b = dn[dp[i].b].pos - dn[dp[k].b].pos;
        n += (a < 0 && b > 0) || (a > 0 && b < 0);
    }
    return n;
}
static void sort_rank(int r) {              /* by bary, stable */
    int *v = rank_v[r];
    for (int i = 1; i < rank_n[r]; i++) for (int k = i; k && dn[v[k - 1]].bary > dn[v[k]].bary; k--) { int t = v[k]; v[k] = v[k - 1]; v[k - 1] = t; }
    for (int i = 0; i < rank_n[r]; i++) dn[v[i]].pos = i;
}
static void assign_order(void) {
    int best = crossings(); int *keep = pnew(sizeof(int) * (usize)(ndn + 1));
    for (int i = 0; i < ndn; i++) keep[i] = dn[i].pos;
    for (int sweep = 0; sweep < 40 && best; sweep++) {
        int down = !(sweep & 1);
        for (int q = 1; q < nranks; q++) {
            int r = down ? q : nranks - 1 - q;
            for (int i = 0; i < rank_n[r]; i++) {
                int me = rank_v[r][i], sum = 0, n = 0;
                for (int k = 0; k < ndp; k++) {
                    if (down && dp[k].b == me) { sum += dn[dp[k].a].pos * 1000 / rank_n[r - 1]; n++; }
                    if (!down && dp[k].a == me) { sum += dn[dp[k].b].pos * 1000 / rank_n[r + 1]; n++; }
                }
                dn[me].bary = n ? sum / n : dn[me].pos * 1000 / rank_n[r];
            }
            sort_rank(r);
        }
        for (int r = 0; r < nranks; r++) for (int i = 0; i + 1 < rank_n[r]; i++) {          /* swap neighbours when that helps */
            int a = rank_v[r][i], b = rank_v[r][i + 1], was = crossings();
            dn[a].pos = i + 1; dn[b].pos = i;
            if (crossings() < was) { rank_v[r][i] = b; rank_v[r][i + 1] = a; } else { dn[a].pos = i; dn[b].pos = i + 1; }
        }
        int c = crossings(); if (c < best) { best = c; for (int i = 0; i < ndn; i++) keep[i] = dn[i].pos; }
    }
    for (int i = 0; i < ndn; i++) dn[i].bary = keep[i];
    for (int r = 0; r < nranks; r++) sort_rank(r);
}

/* ---- ports: where edges meet boxes ---- */

static int shares(Piece *p, Piece *q) {      /* subclasses' lines join at their superclass */
    return de[p->edge].kind == de[q->edge].kind && de[p->edge].kind <= E_IMPLEMENT && de[p->edge].flip && de[q->edge].flip;
}
COLD static int slot_width(Piece *p, int top) {   /* room for the label at the arrowhead's end */
    DEdge *e = &de[p->edge]; int head = top ? !e->flip : e->flip;
    return head && e->label ? ulen(e->label) + 4 : 4;
}
/* top: the ports on top of node i, for the pieces coming down into it. */
static void place_ports(int i, int top) {
    int v[512], n = 0, total = 0;
    for (int k = 0; k < ndp; k++) {
        if ((top ? dp[k].b : dp[k].a) != i) continue;
        if (!dn[i].c) { dp[k].off_a = top ? dp[k].off_a : 0; if (top) dp[k].off_b = 0; return; }
        int dup = 0; if (!top) for (int j = 0; j < n; j++) if (shares(&dp[v[j]], &dp[k])) dup = 1;
        if (dup || n == 512) continue;
        v[n++] = k;
    }
    if (!n) return;
#define OTHER(k) (top ? dn[dp[k].a].pos : dn[dp[k].b].pos)
    for (int a = 1; a < n; a++) for (int b = a; b && OTHER(v[b - 1]) > OTHER(v[b]); b--) { int t = v[b]; v[b] = v[b - 1]; v[b - 1] = t; }
    for (int k = 0; k < n; k++) total += slot_width(&dp[v[k]], top);
    if (dn[i].w < total + 2) dn[i].w = total + 2;
    int spare = dn[i].w - total, used = 0;
    for (int k = 0; k < n; k++) {
        int w = slot_width(&dp[v[k]], top), x = spare * (k + 1) / (n + 1) + used + (w == 4 ? 2 : 1); used += w;
        if (n == 1) x = w == 4 ? dn[i].w / 2 : x;
        if (top) dp[v[k]].off_b = x;
        else for (int j = 0; j < ndp; j++) if (dp[j].a == i && (j == v[k] || shares(&dp[j], &dp[v[k]]))) dp[j].off_a = x;
    }
}

/* ---- x positions ---- */

#define GAP 4
static int floor_div(int a, int b) { return a / b - (a % b < 0); }
/* Put a rank's nodes as near their wishes (bary, weight) as their order and
 * spacing allow: least squares, by pooling neighbours that collide. */
static void settle(int r) {
    int n = rank_n[r], *v = rank_v[r], at_ = 0;
    int *sum = pnew(sizeof(int) * (usize)n * 4), *w = sum + n, *first = sum + 2 * n, *base = sum + 3 * n, m = 0;
    for (int i = 0; i < n; i++) {
        DNode *d = &dn[v[i]]; base[i] = at_; at_ += d->w + d->loopw + GAP;
        sum[m] = (d->bary - base[i]) * d->weight; w[m] = d->weight; first[m++] = i;
        while (m > 1 && (long long)sum[m - 2] * w[m - 1] > (long long)sum[m - 1] * w[m - 2]) { sum[m - 2] += sum[m - 1]; w[m - 2] += w[m - 1]; m--; }
    }
    for (int k = 0; k < m; k++) for (int i = first[k]; i < (k + 1 < m ? first[k + 1] : n); i++) dn[v[i]].x = floor_div(sum[k] * 2 + w[k], w[k] * 2) + base[i];
}
static void wish(int r, int use_up, int use_down) {
    for (int i = 0; i < rank_n[r]; i++) {
        int me = rank_v[r][i], sum = 0, n = 0;
        for (int k = 0; k < ndp; k++) {
            Piece *p = &dp[k]; int f = de[p->edge].kind <= E_IMPLEMENT ? 3 : 1; if (!dn[p->a].c || !dn[p->b].c) f *= 2;
            if (use_up && p->b == me) { sum += (dn[p->a].x + p->off_a - p->off_b) * f; n += f; }
            if (use_down && p->a == me) { sum += (dn[p->b].x + p->off_b - p->off_a) * f; n += f; }
        }
        dn[me].bary = n ? sum / n : dn[me].x; dn[me].weight = n ? n : 1;
    }
    settle(r);
}
/* Slide the bends of long edges over each other where there's room. */
static int try_x(int i, int x) {
    DNode *n = &dn[i]; int *v = rank_v[n->rank]; if (x == n->x) return 0;
    if (n->pos && x < dn[v[n->pos - 1]].x + dn[v[n->pos - 1]].w + dn[v[n->pos - 1]].loopw + 2) return 0;
    if (n->pos + 1 < rank_n[n->rank] && x + 3 > dn[v[n->pos + 1]].x) return 0;
    n->x = x; return 1;
}
static int kinks(int i) {
    int n = 0;
    for (int k = 0; k < ndp; k++) if (dp[k].a == i || dp[k].b == i) n += dn[dp[k].a].x + dp[k].off_a != dn[dp[k].b].x + dp[k].off_b;
    return n;
}
static void straighten(void) {
    for (int go = 1, round = 0; go && round < 20; round++) {
        go = 0;
        for (int k = 0; k < ndp; k++) {
            Piece *p = &dp[k]; int xa = dn[p->a].x + p->off_a, xb = dn[p->b].x + p->off_b, was, old;
            if (xa == xb) continue;
            if (!dn[p->b].c) { was = kinks(p->b); old = dn[p->b].x; if (try_x(p->b, xa)) { if (kinks(p->b) < was) { go = 1; continue; } dn[p->b].x = old; } }
            if (!dn[p->a].c) { was = kinks(p->a); old = dn[p->a].x; if (try_x(p->a, xb)) { if (kinks(p->a) < was) { go = 1; continue; } dn[p->a].x = old; } }
            /* a run of bends that already line up, moved as one */
            if (!dn[p->a].c || !dn[p->b].c) {
                DEdge *e = &de[p->edge]; int from = !dn[p->b].c ? xa : xb, saved[256], ok = e->nvia <= 256;
                for (int i = 0; i < e->nvia && ok; i++) saved[i] = dn[e->via[i]].x;
                int before = 0, after = 0;
                for (int j = 0; j < ndp; j++) if (dp[j].edge == p->edge) before += dn[dp[j].a].x + dp[j].off_a != dn[dp[j].b].x + dp[j].off_b;
                for (int i = 0; i < e->nvia && ok; i++) if (dn[e->via[i]].x != from && !try_x(e->via[i], from)) { while (i--) dn[e->via[i]].x = saved[i]; ok = 0; }
                if (!ok) continue;
                for (int j = 0; j < ndp; j++) if (dp[j].edge == p->edge) after += dn[dp[j].a].x + dp[j].off_a != dn[dp[j].b].x + dp[j].off_b;
                if (after < before) go = 1; else for (int i = 0; i < e->nvia; i++) dn[e->via[i]].x = saved[i];
            }
        }
    }
}

static int dwidth, dheight;
static void assign_x(void) {
    for (int r = 0; r < nranks; r++) { int x = 0; for (int i = 0; i < rank_n[r]; i++) { DNode *d = &dn[rank_v[r][i]]; d->x = x; x += d->w + d->loopw + GAP; } }
    for (int s = 0; s < 12; s++) {
        for (int r = 1; r < nranks; r++) wish(r, 1, s > 5);
        for (int r = nranks - 2; r >= 0; r--) wish(r, s > 5, 1);
    }
    straighten();
    int low = 1 << 30; dwidth = 0;
    for (int i = 0; i < ndn; i++) if (dn[i].x < low) low = dn[i].x;
    for (int i = 0; i < ndn; i++) { dn[i].x += 1 - low; if (dn[i].x + dn[i].w + dn[i].loopw > dwidth) dwidth = dn[i].x + dn[i].w + dn[i].loopw; }
    dwidth++;
    for (int k = 0; k < ndp; k++) { dp[k].xa = dn[dp[k].a].x + dp[k].off_a; dp[k].xb = dn[dp[k].b].x + dp[k].off_b; }
    /* Straighten small kinks by sliding one end along its box. */
    for (int k = 0; k < ndp; k++) {
        Piece *p = &dp[k]; int d = p->xa - p->xb; if (!d || d > 12 || d < -12) continue;
        for (int end = 0; end < 2; end++) {
            DNode *box = &dn[end ? p->a : p->b]; int from = end ? p->xa : p->xb, to = end ? p->xb : p->xa, ok = box->c != 0;
            int lw = slot_width(p, !end); if (to < box->x + 1 || to + (lw == 4 ? 1 : lw - 1) > box->x + box->w - 1) ok = 0;
            for (int j = 0; j < ndp && ok; j++) {
                if (j == k || (end ? dp[j].a : dp[j].b) != (end ? p->a : p->b)) continue;
                int x = end ? dp[j].xa : dp[j].xb, w = slot_width(&dp[j], !end);
                if (x == from) ok = 0;                                    /* shared: others depend on it */
                else if (x < to ? x + w > to : to + lw > x) ok = 0;
            }
            if (ok) { if (end) p->xa = to; else p->xb = to; break; }
        }
    }
}

/* ---- channels ---- */

typedef struct { int x1, y1, x2, y2, dashed; } Seg;
typedef struct { int x, y, up, kind; const char *label; } Head;
static Seg *segs; static int nsegs;
static Head *heads; static int nheads;
COLD static void seg(int x1, int y1, int x2, int y2, int dashed) { 
    if (x1 == x2 && y1 == y2) return;
    for (int i = 0; i < nsegs; i++) if (segs[i].x1 == x1 && segs[i].y1 == y1 && segs[i].x2 == x2 && segs[i].y2 == y2) return;
    Seg s = {x1, y1, x2, y2, dashed}; PUSH(segs, nsegs, s);
}

typedef struct { int lo, hi, track; } Net;
static void route(void) {
    segs = 0; heads = 0; nsegs = nheads = 0; int y = 0;
    for (int r = 0; r < nranks; r++) {
        int tall = 1; for (int i = 0; i < rank_n[r]; i++) if (dn[rank_v[r][i]].h > tall) tall = dn[rank_v[r][i]].h;
        for (int i = 0; i < rank_n[r]; i++) { dn[rank_v[r][i]].y = y; if (!dn[rank_v[r][i]].c) dn[rank_v[r][i]].h = tall; }
        int bottom = y + tall;             /* the first row below this rank */
        if (r == nranks - 1) { dheight = bottom; break; }
        Net *nets = 0; int nnets = 0, ntracks = 0, any = 0;
        for (int k = 0; k < ndp; k++) {
            Piece *p = &dp[k]; if (dn[p->a].rank != r) continue;
            any = 1; p->net = -1;
            for (int j = 0; j < k; j++) if (dp[j].a == p->a && dp[j].xa == p->xa && dn[p->a].c && shares(p, &dp[j])) p->net = dp[j].net;
            int lo = p->xa < p->xb ? p->xa : p->xb, hi = p->xa + p->xb - lo;
            if (p->net < 0) { Net n = {lo, hi, -1}; PUSH(nets, nnets, n); p->net = nnets - 1; }
            if (lo < nets[p->net].lo) nets[p->net].lo = lo;
            if (hi > nets[p->net].hi) nets[p->net].hi = hi;
        }
        /* A net whose upper end is in the same column as another's lower end has to turn first. */
        for (int left = nnets, force = 0; left;) {
            int did = 0;
            for (int i = 0; i < nnets; i++) {
                if (nets[i].track >= 0) continue;
                int t = 0, blocked = 0;
                for (int a = 0; a < ndp && !blocked; a++) for (int b = 0; b < ndp; b++) {
                    if (dn[dp[a].a].rank != r || dn[dp[b].a].rank != r || dp[b].net != i || dp[a].net == i) continue;
                    int dx = dp[a].xa - dp[b].xb; if (dx) continue;
                    int at_ = nets[dp[a].net].track; if (at_ < 0) { if (!force) { blocked = 1; break; } } else if (t <= at_) t = at_ + 1;
                }
                if (blocked) continue;
                force = 0;
                if (nets[i].lo == nets[i].hi) t = 0;
                else for (int go = 1; go;) {
                    go = 0;
                    for (int j = 0; j < nnets; j++) if (j != i && nets[j].track == t && nets[j].lo != nets[j].hi && nets[j].lo <= nets[i].hi + 1 && nets[i].lo <= nets[j].hi + 1) { t++; go = 1; break; }
                }
                nets[i].track = t; if (nets[i].lo != nets[i].hi && t >= ntracks) ntracks = t + 1;
                left--; did = 1;
            }
            if (!did) force = 1;
        }
        int next_y = bottom + (any ? ntracks + 3 : 1);
        for (int k = 0; k < ndp; k++) {
            Piece *p = &dp[k]; if (dn[p->a].rank != r) continue;
            DEdge *e = &de[p->edge]; int dashed = e->kind == E_IMPLEMENT || e->kind == E_DEPEND;
            int top = dn[p->a].y + dn[p->a].h - (dn[p->a].c != 0), ty = bottom + 1 + nets[p->net].track, end = next_y;
            if (dn[p->a].c && e->flip) { Head h = {p->xa, top + 1, 1, e->kind, e->label}; int had = 0;
                for (int i = 0; i < nheads; i++) had |= heads[i].x == h.x && heads[i].y == h.y;
                if (!had) PUSH(heads, nheads, h);  }
            if (dn[p->b].c && !e->flip) { Head h = {p->xb, next_y - 1, 0, e->kind, e->label}; PUSH(heads, nheads, h); }
            if (p->xa == p->xb) seg(p->xa, top, p->xb, end, dashed);
            else { seg(p->xa, top, p->xa, ty, dashed); seg(p->xa, ty, p->xb, ty, dashed); seg(p->xb, ty, p->xb, end, dashed); }
            if (!dn[p->b].c) { int tb = 1; for (int i = 0; i < rank_n[r + 1]; i++) if (dn[rank_v[r + 1][i]].h > tb) tb = dn[rank_v[r + 1][i]].h; seg(p->xb, end, p->xb, end + tb, dashed); }
        }
        y = next_y;
    }
}

/* ---- drawing with characters ---- */

static void utf8(Buf *b, int c) {
    if (c < 0x80) bchar(b, (char)c);
    else if (c < 0x800) { bchar(b, (char)(0xC0 | c >> 6)); bchar(b, (char)(0x80 | (c & 63))); }
    else { bchar(b, (char)(0xE0 | c >> 12)); bchar(b, (char)(0x80 | (c >> 6 & 63))); bchar(b, (char)(0x80 | (c & 63))); }
}
static int *canvas;                  /* a character, or LINE | N E S W bits | DASH */
#define LINE (1 << 24)
#define DASH 16
COLD static void put(int x, int y, int c) { if (x >= 0 && y >= 0 && x < dwidth && y < dheight) canvas[y * dwidth + x] = c; }
COLD static void bits(int x, int y, int m) {
    if (x < 0 || y < 0 || x >= dwidth || y >= dheight) return;
    int *p = &canvas[y * dwidth + x];
    if (*p & LINE) *p = *p & m & DASH ? *p | m : (*p | m) & ~DASH; else *p = LINE | m;
}
COLD static void stroke(int x1, int y1, int x2, int y2, int d) {
    int dx = x2 > x1 ? 1 : x2 < x1 ? -1 : 0, dy = y2 > y1 ? 1 : y2 < y1 ? -1 : 0, x = x1, y = y1;
    int go = dx > 0 ? 2 : dx < 0 ? 8 : dy > 0 ? 4 : 1, back = go == 2 ? 8 : go == 8 ? 2 : go == 4 ? 1 : 4;
    while (x != x2 || y != y2) { bits(x, y, go | d); x += dx; y += dy; bits(x, y, back | d); }
}
static void text_at(int x, int y, const char *s) {
    while (*s) {
        int c = (u8)*s++;
        if (c >= 0xE0) { c = (c & 15) << 12 | (s[0] & 63) << 6 | (s[1] & 63); s += 2; }
        else if (c >= 0xC0) { c = (c & 31) << 6 | (s[0] & 63); s++; }
        put(x++, y, c);
    }
}
static void draw_text(Buf *b) {
    static const int glyph[] = {' ', 0x2575, 0x2576, 0x2514, 0x2577, 0x2502, 0x250C, 0x251C, 0x2574, 0x2518, 0x2500, 0x2534, 0x2510, 0x2524, 0x252C, 0x253C};
    canvas = pnew(sizeof(int) * (usize)(dwidth * dheight));
    for (int i = 0; i < nsegs; i++) stroke(segs[i].x1, segs[i].y1, segs[i].x2, segs[i].y2, segs[i].dashed ? DASH : 0);
    for (int i = 0; i < ndn; i++) {
        DNode *n = &dn[i]; if (!n->c) continue;
        int x2 = n->x + n->w - 1, y2 = n->y + n->h - 1;
        for (int y = n->y + 1; y < y2; y++) for (int x = n->x + 1; x < x2; x++) put(x, y, ' ');
        /* the border, with a tee where an edge leaves; an arrowhead touches it instead */
        int old_top[4096], old_bot[4096];
        for (int x = n->x; x <= x2 && x - n->x < 4096; x++) { old_top[x - n->x] = canvas[n->y * dwidth + x]; old_bot[x - n->x] = canvas[y2 * dwidth + x]; put(x, n->y, 0); put(x, y2, 0); }
        stroke(n->x, n->y, x2, n->y, 0); stroke(x2, n->y, x2, y2, 0); stroke(x2, y2, n->x, y2, 0); stroke(n->x, y2, n->x, n->y, 0);
        for (int x = n->x; x <= x2 && x - n->x < 4096; x++) {
            if (old_top[x - n->x] & LINE && old_top[x - n->x] & 1) { int head = 0; for (int h = 0; h < nheads; h++) head |= !heads[h].up && heads[h].x == x && heads[h].y == n->y - 1; if (!head) bits(x, n->y, 1); }
            if (old_bot[x - n->x] & LINE && old_bot[x - n->x] & 4) { int head = 0; for (int h = 0; h < nheads; h++) head |= heads[h].up && heads[h].x == x && heads[h].y == y2 + 1; if (!head) bits(x, y2, 4); }
        }
        for (int k = 0; k < n->nlines; k++) {
            MLine *l = &n->lines[k]; int y = n->y + 1 + k;
            if (l->flags & ML_RULE) stroke(n->x, y, x2, y, 0);
            else text_at(l->flags & ML_CENTER ? n->x + (n->w - ulen(l->s)) / 2 : n->x + 2, y, l->s);
        }
        if (n->nloops) {
            int x = x2 + 2;
            bits(x2, n->y + 1, 2); stroke(x2, n->y + 1, x + 1, n->y + 1, 0); stroke(x + 1, n->y + 1, x + 1, n->y + 2, 0); stroke(x + 1, n->y + 2, x2 + 1, n->y + 2, 0);
            put(x2 + 1, n->y + 2, 0x25C4);
            for (int k = 0; k < n->nloops; k++) text_at(x + 3, n->y + 1 + k, n->loops[k]);
        }
    }
    for (int i = 0; i < nheads; i++) {
        Head *h = &heads[i];
        put(h->x, h->y, h->up ? (h->kind <= E_IMPLEMENT ? 0x25B3 : 0x25B2) : h->kind <= E_IMPLEMENT ? 0x25BD : 0x25BC);
        if (h->label) text_at(h->x + 2, h->y, h->label);
    }
    for (int y = 0; y < dheight; y++) {
        int end = dwidth; while (end && (canvas[y * dwidth + end - 1] == 0 || canvas[y * dwidth + end - 1] == ' ')) end--;
        for (int x = 0; x < end; x++) {
            int c = canvas[y * dwidth + x];
            if (c & LINE) c = c & DASH && (c & 15) == 10 ? 0x2504 : c & DASH && (c & 15) == 5 ? 0x2506 : glyph[c & 15];
            utf8(b, c ? c : ' ');
        }
        bchar(b, '\n');
    }
}

/* ---- drawing as SVG ---- */

#define CW 8
#define CH 17
static int px(int x) { return x * CW + CW / 2 + 12; }
static int py(int y) { return y * CH + CH / 2 + 12; }
COLD static void attr(Buf *b, const char *name, int v) { bchar(b, ' '); bstr(b, name); bstr(b, "=\""); bint(b, v); bchar(b, '"'); }
static void svg_text(Buf *b, int x, int y, const char *s, const char *more) {
    bstr(b, "<text"); attr(b, "x", x * CW + 12); attr(b, "y", py(y) + 4); attr(b, "textLength", ulen(s) * CW); bstr(b, more); bchar(b, '>');
    for (; *s; s++) if (*s == '<') bstr(b, "&lt;"); else if (*s == '>') bstr(b, "&gt;"); else if (*s == '&') bstr(b, "&amp;"); else bchar(b, *s);
    bstr(b, "</text>\n");
}
COLD static void point(Buf *b, const char *c, int x, int y) { bstr(b, c); bint(b, x); bchar(b, ' '); bint(b, y); }
static void draw_svg(Buf *b) {
    int w = dwidth * CW + 24, h = dheight * CH + 24;
    bstr(b, "<svg xmlns=\"http://www.w3.org/2000/svg\""); attr(b, "width", w); attr(b, "height", h);
    bstr(b, " viewBox=\"0 0 "); bint(b, w); bchar(b, ' '); bint(b, h);
    bstr(b, "\" font-family=\"ui-monospace, Menlo, Consolas, 'DejaVu Sans Mono', monospace\" font-size=\"13\">\n"
            "<rect width=\"100%\" height=\"100%\" fill=\"#fff\"/>\n<g fill=\"none\" stroke=\"#903\" stroke-width=\"1.2\">\n");
    for (int i = 0; i < nsegs; i++) {
        Seg *s = &segs[i]; point(b, "<path d=\"M", px(s->x1), py(s->y1)); point(b, " L", px(s->x2), py(s->y2));
        bstr(b, s->dashed ? "\" stroke-dasharray=\"6 4\"/>\n" : "\"/>\n");
    }
    for (int i = 0; i < nheads; i++) {
        Head *d = &heads[i]; int x = px(d->x), tip = py(d->y + (d->up ? -1 : 1)), back = d->up ? 1 : -1;
        if (d->kind <= E_IMPLEMENT) { point(b, "<path fill=\"#fff\" d=\"M", x, tip); point(b, " L", x - 7, tip + back * 13); point(b, " L", x + 7, tip + back * 13); bstr(b, " Z\"/>\n"); }
        else { point(b, "<path d=\"M", x - 5, tip + back * 10); point(b, " L", x, tip); point(b, " L", x + 5, tip + back * 10); bstr(b, "\"/>\n"); }
    }
    for (int i = 0; i < ndn; i++) {
        DNode *n = &dn[i]; if (!n->c) continue;
        bstr(b, "<rect"); attr(b, "x", px(n->x)); attr(b, "y", py(n->y)); attr(b, "width", (n->w - 1) * CW); attr(b, "height", (n->h - 1) * CH);
        bstr(b, n->external ? " fill=\"#f4f4f4\" stroke=\"#888\"/>\n" : " fill=\"#ffc\"/>\n");
        for (int k = 0; k < n->nlines; k++) if (n->lines[k].flags & ML_RULE) { point(b, "<path d=\"M", px(n->x), py(n->y + 1 + k)); point(b, " L", px(n->x + n->w - 1), py(n->y + 1 + k)); bstr(b, "\"/>\n"); }
        if (n->nloops) {
            int x = px(n->x + n->w - 1), y = py(n->y + 1), y2 = py(n->y + 2) + 4;
            point(b, "<path d=\"M", x, y); point(b, " L", x + 24, y); point(b, " L", x + 24, y2); point(b, " L", x, y2);
            point(b, " M", x + 10, y2 - 5); point(b, " L", x, y2); point(b, " L", x + 10, y2 + 5); bstr(b, "\"/>\n");
        }
    }
    bstr(b, "</g>\n<g fill=\"#111\" xml:space=\"preserve\">\n");
    for (int i = 0; i < nheads; i++) if (heads[i].label) svg_text(b, heads[i].x + 2, heads[i].y, heads[i].label, " fill=\"#903\"");
    for (int i = 0; i < ndn; i++) {
        DNode *n = &dn[i]; if (!n->c) continue;
        for (int k = 0; k < n->nloops; k++) svg_text(b, n->x + n->w + 4, n->y + 1 + k, n->loops[k], " fill=\"#903\"");
        for (int k = 0; k < n->nlines; k++) {
            MLine *l = &n->lines[k]; if (!l->s) continue;
            Buf m = {0}; bstr(&m, "");
            if (l->flags & ML_BOLD) bstr(&m, " font-weight=\"bold\"");
            if (l->flags & ML_ABSTRACT) bstr(&m, " font-style=\"italic\"");
            if (l->flags & ML_STATIC) bstr(&m, " text-decoration=\"underline\"");
            svg_text(b, l->flags & ML_CENTER ? n->x + (n->w - ulen(l->s)) / 2 : n->x + 2, n->y + 1 + k, l->s, m.p);
        }
    }
    bstr(b, "</g>\n</svg>\n");
}

static void draw_diagram(Buf *b, int svg) {
    build_graph(); assign_ranks(); assign_order();
    for (int i = 0; i < ndn; i++) { place_ports(i, 1); place_ports(i, 0); }
    for (int i = 0; i < ndn; i++) { place_ports(i, 1); place_ports(i, 0); }      /* again, now that the widths are known */
    assign_x(); route();
    if (svg) draw_svg(b); else draw_text(b);
}
