/* Expression correctives of the MakeHuman base: what keeps the lips and
 * the lids from passing through each other.
 *
 * The face units (mh_face_units.c) were authored one at a time, and some
 * already push one lip through the other on their own (the rolls, the
 * lower shrug, a funnel or pucker at full weight) or the upper lid through
 * the lower one (a full blink); sums of two do more. Here every such shape
 * and every pair the face combines (the lip shapes with each other and
 * with the cheeks and the sneer; one eye's lid shapes with each other and
 * with the brows, cheeks and sneer; mouthClose with jawOpen, and with each
 * other lip shape over the jaw it closes) is summed as the mesh sums it,
 * on a lattice of weights, and a guard puts it right:
 *
 *   lips   where a lip vertex is past the other lip's seam (the seams as
 *          continuous curves seen from the front: per lip the envelope of
 *          its edges), both meet halfway, a hair apart; mouthClose at the
 *          jaw's weight also brings the lips together where the seam is
 *          wider than the other shape leaves it on a closed jaw;
 *   lids   the left eye's upper lid kept above the lower one in each
 *          column across the eye, and no lid vertex nearer the eyeball's
 *          centre than it was at rest (or than the nearest at rest, with a
 *          margin);
 *
 * and the difference becomes a TK_CORRECTIVE driven by the shape (one
 * driver) or the pair (two): a node at each lattice point where the guard
 * moved anything, with hats a quarter wide on each driver (zero at every
 * other quarter point, so each node is exactly the guard's correction
 * there and they interpolate between), then nodes an eighth wide where
 * that interpolation still leaves the guard work. A lip correction fades
 * out over two rings of its lip and the skin beyond it; a lid's over the
 * skin. Right-side shapes and pairs get the mirror of the left's.
 *
 * Pair nodes are named "a~c@ij" (quarters) and "a^c@ij" (eighths), which
 * the bake gives the base's own normal deltas (char_bake.c pair_small);
 * a shape's own are "a@0.50". Deterministic: fixed loops and float steps,
 * no libm transcendental. */
#include "mh_build.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NEXPR KLY_CHAR_EXPRESSION_COUNT
#define THRESHOLD 1e-4f   /* a node only where the guard moves something more than this (m) */
#define DROP 1e-5f        /* a node's moves below this are dropped */
#define LIP_GAP 3e-5f     /* how far apart the guard leaves the lips */
#define E_JAW_OPEN 17
#define E_MOUTH_CLOSE 18
#ifndef CLOSE_LEVELS
#define CLOSE_LEVELS 2
#endif

/* ---- expression sets (char_expression_names order) ---- */

static bool lid_shape(int e) { return e <= 6; } /* the left eye's (the right's by mirror) */
static bool lip_shape(int e) { return (e >= 14 && e <= 40) || e == 46 || e == 51; }
static bool lid_reach(int e) { return (e >= 41 && e <= 45) || (e >= 47 && e <= 50); }
static bool lip_reach(int e) { return e >= 47 && e <= 50; }

static int expr_mirror(int e) {
    char name[64];
    snprintf(name, sizeof name, "%s", char_expression_names[e]);
    char *l = strstr(name, "Left"), *r = strstr(name, "Right");
    if (l) memmove(l + 5, l + 4, strlen(l + 4) + 1), memcpy(l, "Right", 5);
    else if (r) memmove(r + 4, r + 5, strlen(r + 5) + 1), memcpy(r, "Left", 4);
    else return e;
    int32_t m = kly_char_expression_find(name);
    return m >= 0 ? m : e;
}

/* ---- the context ---- */

#define LIP_COLS 400
#define LIP_X0 (-0.05f)
#define LIP_DX 0.00025f

typedef struct LipSeam {
    uint32_t start[LIP_COLS + 1];
    uint32_t *col;
    float (*seg)[4];
    uint32_t cap;
} LipSeam;

typedef struct Node {
    int8_t drv[2];
    uint8_t n;
    float w[2], step;
    uint32_t first, count; /* in X.nidx / X.nd */
} Node;

typedef struct X {
    CharBase *b;
    uint32_t nv;
    uint16_t *fl;
    uint8_t *grp;            /* 1 upper lip, 2 lower lip, 3 upper lid, 4 lower lid (exclusive; lids: left eye only) */
    U32Vec lipv[2], lids;
    float lip_half;          /* the guard moves lip vertices this near the middle (x at rest) */
    uint32_t *lipe[2], nlipe[2];
    KlyVec3 eye;
    float er, keep_min;
    int32_t texpr[NEXPR];
    U32Vec reg;              /* the guarded vertices, two rings round them and their mirrors (ascending): every sum and node lives there */
    U32Vec eidx[NEXPR];      /* each expression's deltas there */
    KlyVec(KlyVec3) ed[NEXPR];
    KlyVec(Node) nodes;
    U32Vec nidx;
    KlyVec(KlyVec3) nd;
    U32Vec key[NEXPR][NEXPR]; /* nodes by drivers (single: [e][e]) */
    uint32_t *adj_start, *adj;
    KlyVec3 *sum, *res, *tmp, *mf;
    uint8_t *mark;
    LipSeam seam[2];
} X;


/* ---- sums as the mesh makes them ---- */

static float hat(float xw, float lo, float pk, float hi) {
    xw = xw < 0 ? 0 : xw > 1 ? 1 : xw;
    if (pk == 0) return xw;
    return xw <= lo || xw >= hi ? 0 : xw < pk ? (xw - lo) / (pk - lo) : (hi - xw) / (hi - pk);
}

static void add_node_list(const X *x, const U32Vec *l, const int *e, const float *w, int n, KlyVec3 *out) {
    for (uint32_t i = 0; i < l->len; ++i) {
        const Node *nd = &x->nodes.data[l->data[i]];
        float wt = 1;
        for (uint32_t k = 0; k < nd->n && wt != 0; ++k) {
            float xw = 0;
            for (int q = 0; q < n; ++q) xw += nd->drv[k] == e[q] ? w[q] : 0.0f;
            wt *= hat(xw, nd->w[k] - nd->step, nd->w[k], nd->w[k] + nd->step);
        }
        if (wt == 0) continue;
        for (uint32_t k = 0; k < nd->count; ++k) {
            uint32_t v = x->nidx.data[nd->first + k];
            out[v] = kly_v3_add(out[v], kly_v3_scale(x->nd.data[nd->first + k], wt));
        }
    }
}

/* The expressions e[0..n) at weights w with every corrective among them. */
static void eval(const X *x, const int *e, const float *w, int n, KlyVec3 *out) {
    for (uint32_t i = 0; i < x->reg.len; ++i) out[x->reg.data[i]] = kly_v3(0, 0, 0);
    for (int k = 0; k < n; ++k)
        for (uint32_t i = 0; i < x->eidx[e[k]].len; ++i) {
            uint32_t v = x->eidx[e[k]].data[i];
            out[v] = kly_v3_add(out[v], kly_v3_scale(x->ed[e[k]].data[i], w[k]));
        }
    for (int k = 0; k < n; ++k) add_node_list(x, &x->key[e[k]][e[k]], e, w, n, out);
    for (int k = 0; k < n; ++k)
        for (int q = k + 1; q < n; ++q) {
            int a = e[k] < e[q] ? e[k] : e[q], c = e[k] < e[q] ? e[q] : e[k];
            add_node_list(x, &x->key[a][c], e, w, n, out);
        }
}

/* ---- the lips ---- */

static int lip_col(float px) { return (int)floorf((px - LIP_X0) / LIP_DX); }

static int cmp_u64(const void *a, const void *b) {
    uint64_t p = *(const uint64_t *)a, q = *(const uint64_t *)b;
    return p < q ? -1 : p > q;
}

static void lip_seam_build(const X *x, const KlyVec3 *d, int k, LipSeam *s) {
    const KlyVec3 *v0 = x->b->v0;
    const uint32_t *e = x->lipe[k];
    uint32_t ne = x->nlipe[k], fill[LIP_COLS];
    if (!s->seg) s->seg = kly_alloc(sizeof(float[4]) * (ne ? ne : 1));
    memset(s->start, 0, sizeof s->start);
    for (uint32_t i = 0; i < ne; ++i) {
        KlyVec3 pa = kly_v3_add(v0[e[2 * i]], d[e[2 * i]]), pb = kly_v3_add(v0[e[2 * i + 1]], d[e[2 * i + 1]]);
        if (pb.x < pa.x) {
            KlyVec3 t = pa;
            pa = pb, pb = t;
        }
        s->seg[i][0] = pa.x, s->seg[i][1] = pa.y, s->seg[i][2] = pb.x, s->seg[i][3] = pb.y;
        int c0 = lip_col(pa.x), c1 = lip_col(pb.x);
        if (c1 < 0 || c0 >= LIP_COLS) continue;
        c0 = c0 < 0 ? 0 : c0, c1 = c1 >= LIP_COLS ? LIP_COLS - 1 : c1;
        for (int c = c0; c <= c1; ++c) s->start[c + 1]++;
    }
    for (int c = 0; c < LIP_COLS; ++c) s->start[c + 1] += s->start[c], fill[c] = s->start[c];
    if (s->cap < s->start[LIP_COLS]) {
        kly_free(s->col);
        s->cap = s->start[LIP_COLS];
        s->col = kly_alloc(sizeof(uint32_t) * s->cap);
    }
    for (uint32_t i = 0; i < ne; ++i) {
        int c0 = lip_col(s->seg[i][0]), c1 = lip_col(s->seg[i][2]);
        if (c1 < 0 || c0 >= LIP_COLS) continue;
        c0 = c0 < 0 ? 0 : c0, c1 = c1 >= LIP_COLS ? LIP_COLS - 1 : c1;
        for (int c = c0; c <= c1; ++c) s->col[fill[c]++] = i;
    }
}

/* The seam's height at px (NAN where no edge of the lip spans px). */
static float lip_seam_at(const LipSeam *s, bool upper, float px) {
    int c = lip_col(px);
    if (c < 0 || c >= LIP_COLS || s->start[c] == s->start[c + 1]) return NAN;
    float best = upper ? INFINITY : -INFINITY;
    bool any = false;
    for (uint32_t j = s->start[c]; j < s->start[c + 1]; ++j) {
        const float *g = s->seg[s->col[j]];
        if (px < g[0] || px > g[2]) continue;
        float y = g[2] > g[0] ? g[1] + (g[3] - g[1]) * ((px - g[0]) / (g[2] - g[0])) : upper ? fminf(g[1], g[3]) : fmaxf(g[1], g[3]);
        best = upper ? fminf(best, y) : fmaxf(best, y);
        any = true;
    }
    return any ? best : NAN;
}

/* Where a lip vertex is past the other lip's seam (less LIP_GAP), both meet
 * halfway; a few passes, each against the seams at its start. */
static void lip_guard(X *x, KlyVec3 *d, int passes) {
    const CharBase *b = x->b;
    for (int pass = 0; pass < passes; ++pass) {
        lip_seam_build(x, d, 0, &x->seam[0]);
        lip_seam_build(x, d, 1, &x->seam[1]);
        bool any = false;
        for (int k = 0; k < 2; ++k)
            for (uint32_t i = 0; i < x->lipv[k].len; ++i) {
                uint32_t v = x->lipv[k].data[i];
                if (fabsf(b->v0[v].x) > x->lip_half) continue; /* the corners, where the lips meet */
                KlyVec3 p = kly_v3_add(b->v0[v], d[v]);
                float other = lip_seam_at(&x->seam[1 - k], k == 1, p.x);
                if (isnan(other)) continue;
                float over = k == 0 ? other + LIP_GAP - p.y : p.y - (other - LIP_GAP);
                if (over <= 1e-6f) continue;
                d[v].y += k == 0 ? 0.5f * over : -0.5f * over;
                any = true;
            }
        if (!any) break;
    }
}

/* The gap between the lips per column: the upper seam less the lower one
 * at the column's middle (NAN where either has no edge). Both seams are
 * continuous curves, so a column needs no vertex of its own. */
static void lip_gaps(X *x, const KlyVec3 *d, float *gap) {
    lip_seam_build(x, d, 0, &x->seam[0]);
    lip_seam_build(x, d, 1, &x->seam[1]);
    for (int c = 0; c < LIP_COLS; ++c) {
        float px = LIP_X0 + ((float)c + 0.5f) * LIP_DX;
        float u = lip_seam_at(&x->seam[0], true, px), l = lip_seam_at(&x->seam[1], false, px);
        gap[c] = isnan(u) || isnan(l) ? NAN : u - l;
    }
}

/* allowed at px, linear between the columns' middles (NAN outside) */
static float gap_at(const float *g, float px) {
    float t = (px - LIP_X0) / LIP_DX - 0.5f;
    int c = (int)floorf(t);
    if (c < 0 || c + 1 >= LIP_COLS || isnan(g[c]) || isnan(g[c + 1])) return c >= 0 && c < LIP_COLS ? g[c] : NAN;
    float f = t - (float)c;
    return g[c] + (g[c + 1] - g[c]) * f;
}

/* The lips brought together where the seam is wider than allowed: each
 * lip vertex half the excess at its own x (so the seam between two
 * vertices closes with them), a few passes, then kept apart. */
static void seal_guard(X *x, KlyVec3 *d, const float *allowed) {
    const CharBase *b = x->b;
    for (int pass = 0; pass < 8; ++pass) {
        lip_seam_build(x, d, 0, &x->seam[0]);
        lip_seam_build(x, d, 1, &x->seam[1]);
        bool any = false;
        for (int k = 0; k < 2; ++k)
            for (uint32_t i = 0; i < x->lipv[k].len; ++i) {
                uint32_t v = x->lipv[k].data[i];
                KlyVec3 p = kly_v3_add(b->v0[v], d[v]);
                float u = lip_seam_at(&x->seam[0], true, p.x), l = lip_seam_at(&x->seam[1], false, p.x), al = gap_at(allowed, p.x);
                if (isnan(u) || isnan(l) || isnan(al)) continue;
                float over = (u - l) - al;
                if (over <= 2e-5f) continue;
                d[v].y += (k == 0 ? -0.5f : 0.5f) * over;
                any = true;
            }
        if (!any) break;
    }
    lip_guard(x, d, 32);
}

/* ---- the lids (left eye) ---- */

static void lid_guard(X *x, KlyVec3 *d) {
    const CharBase *b = x->b;
    KlyVec3 e = x->eye;
    float r = x->er;
    enum { NB = 24 };
    for (int pass = 0; pass < 6; ++pass) {
        float lo_max[NB], up_min[NB], um[NB], lm[NB];
        for (int i = 0; i < NB; ++i) lo_max[i] = -1e9f, up_min[i] = 1e9f;
        for (uint32_t i = 0; i < x->lids.len; ++i) {
            uint32_t v = x->lids.data[i];
            bool up = x->grp[v] == 3;
            KlyVec3 p = kly_v3_add(b->v0[v], d[v]), q = kly_v3_sub(p, e);
            if (kly_v3_len(kly_v3_sub(b->v0[v], e)) > 1.6f * r || q.z < 0 || fabsf(q.x) > 0.8f * r) continue;
            int bin = (int)floorf((q.x / r + 0.8f) / 1.6f * NB);
            if (bin < 0 || bin >= NB) continue;
            if (up) up_min[bin] = fminf(up_min[bin], p.y);
            else lo_max[bin] = fmaxf(lo_max[bin], p.y);
        }
        /* each column against its neighbours too (the lids slope across
         * the almond's ends) */
        for (int i = 0; i < NB; ++i) {
            um[i] = up_min[i], lm[i] = lo_max[i];
            if (i > 0) um[i] = fminf(um[i], up_min[i - 1]), lm[i] = fmaxf(lm[i], lo_max[i - 1]);
            if (i + 1 < NB) um[i] = fminf(um[i], up_min[i + 1]), lm[i] = fmaxf(lm[i], lo_max[i + 1]);
        }
        bool any = false;
        const float gap = 1e-4f;
        for (uint32_t i = 0; i < x->lids.len; ++i) {
            uint32_t v = x->lids.data[i];
            bool up = x->grp[v] == 3;
            KlyVec3 p0 = b->v0[v], p = kly_v3_add(p0, d[v]), q = kly_v3_sub(p, e);
            float r0 = kly_v3_len(kly_v3_sub(p0, e));
            if (r0 > 1.6f * r || q.z < 0) continue;
            int bin = (int)floorf((q.x / r + 0.8f) / 1.6f * NB);
            if (bin >= 0 && bin < NB && fabsf(q.x) <= 0.8f * r && um[bin] < 1e8f && lm[bin] > -1e8f && lm[bin] + gap - um[bin] > 0) {
                if (up && p.y < lm[bin] + gap) d[v].y += 0.5f * (lm[bin] + gap - p.y), any = true;
                if (!up && p.y > um[bin] - gap) d[v].y -= 0.5f * (p.y - um[bin] + gap), any = true;
            }
            /* off the eyeball: never nearer its centre than at rest (or
             * than the nearest lid vertex at rest, with a margin) */
            p = kly_v3_add(p0, d[v]), q = kly_v3_sub(p, e);
            float rl = kly_v3_len(q), keep = fminf(r0, x->keep_min);
            if (rl < keep - 1e-6f && rl > 1e-6f) {
                /* (past keep by more than a node's threshold: a move this
                 * guard wants is never too small to make a node) */
                keep += 1.2f * THRESHOLD;
                d[v] = kly_v3_sub(kly_v3_add(e, kly_v3_scale(q, keep / rl)), p0);
                any = true;
            }
        }
        if (!any) break;
    }
}

/* ---- corrections ---- */

static float field_max(const X *x, const KlyVec3 *d) {
    float m = 0;
    for (uint32_t i = 0; i < x->reg.len; ++i) {
        KlyVec3 a = d[x->reg.data[i]];
        m = fmaxf(m, fmaxf(fabsf(a.x), fmaxf(fabsf(a.y), fabsf(a.z))));
    }
    return m;
}

static void mirror_field(const X *x, const KlyVec3 *in, KlyVec3 *out) {
    for (uint32_t i = 0; i < x->reg.len; ++i) {
        uint32_t v = x->reg.data[i];
        KlyVec3 s = in[x->b->mirror[v]];
        out[v] = kly_v3(-s.x, s.y, s.z);
    }
}

static void symmetrize(X *x, KlyVec3 *d) {
    mirror_field(x, d, x->mf);
    for (uint32_t i = 0; i < x->reg.len; ++i) {
        uint32_t v = x->reg.data[i];
        d[v] = kly_v3_scale(kly_v3_add(d[v], x->mf[v]), 0.5f);
        if (x->b->mirror[v] == v) d[v].x = 0;
    }
}

/* The correction faded over two rings (half, then a quarter of the
 * move next to it): a lip's into its own lip and the skin, a lid's or a
 * seal's (which moves the lips towards each other) into the skin only;
 * never into the other lip, a lid or a corner where both meet. */
enum { F_LIPS, F_LIDS, F_SEAL };

static void falloff(X *x, KlyVec3 *d, int mode) {
    uint8_t *m = x->mark;
    const U32Vec *r = &x->reg;
    for (uint32_t i = 0; i < r->len; ++i) m[r->data[i]] = kly_v3_len2(d[r->data[i]]) > 0 ? 1 : 0;
    for (int ring = 0; ring < 2; ++ring) {
        for (uint32_t i = 0; i < r->len; ++i) x->tmp[r->data[i]] = d[r->data[i]];
        for (uint32_t i = 0; i < r->len; ++i) {
            uint32_t v = r->data[i];
            if (m[v]) continue;
            uint8_t g = x->grp[v];
            bool skin = g == 0 && !(x->fl[v] & (FL_LID_UPPER | FL_LID_LOWER | FL_LIP_UPPER | FL_LIP_LOWER));
            if (!skin && (mode != F_LIPS || g == 0 || g >= 3)) continue;
            float best = 0;
            KlyVec3 pick = kly_v3(0, 0, 0);
            for (uint32_t k = x->adj_start[v]; k < x->adj_start[v + 1]; ++k) {
                uint32_t u = x->adj[k];
                if (m[u] != (uint8_t)(ring + 1)) continue;
                if (!skin && x->grp[u] != g) continue; /* a lip vertex from its own lip only */
                float l = kly_v3_len2(d[u]);
                if (l > best) best = l, pick = d[u];
            }
            if (best > 0) x->tmp[v] = kly_v3_scale(pick, 0.5f);
        }
        for (uint32_t i = 0; i < r->len; ++i) {
            uint32_t v = r->data[i];
            if (!m[v] && kly_v3_len2(x->tmp[v]) > 0) m[v] = (uint8_t)(ring + 2);
            d[v] = x->tmp[v];
        }
    }
}

static void push_node(X *x, int a, int c, float wa, float wc, float step, const KlyVec3 *d) {
    if (c >= 0 && a > c) {
        int t = a;
        a = c, c = t;
        float tw = wa;
        wa = wc, wc = tw;
    }
    Node nd = { { (int8_t)a, (int8_t)(c < 0 ? 0 : c) }, (uint8_t)(c < 0 ? 1 : 2), { wa, wc }, step, x->nidx.len, 0 };
    for (uint32_t i = 0; i < x->reg.len; ++i) {
        uint32_t v = x->reg.data[i];
        if (fabsf(d[v].x) >= DROP || fabsf(d[v].y) >= DROP || fabsf(d[v].z) >= DROP) {
            kly_vec_push(&x->nidx, v);
            kly_vec_push(&x->nd, d[v]);
        }
    }
    nd.count = x->nidx.len - nd.first;
    if (!nd.count) return;
    kly_vec_push(&x->key[a][c < 0 ? a : c], x->nodes.len);
    kly_vec_push(&x->nodes, nd);
}

/* A node from the guard's correction res of the computed drivers (a, c)
 * and the mirror's for the mirrored drivers. A shape or pair that is its
 * own mirror is made symmetric; a pair whose mirror swaps its drivers
 * (mouthLeft with mouthRight) is computed at every point and kept as is. */
static void add_node(X *x, int a, int c, float wa, float wc, float step, int mode) {
    KlyVec3 *res = x->res;
    int ma = expr_mirror(a), mc = c >= 0 ? expr_mirror(c) : -1;
    bool self = ma == a && (c < 0 || mc == c), swapped = c >= 0 && ma == c && mc == a;
    falloff(x, res, mode);
    if (self) symmetrize(x, res);
    if (field_max(x, res) <= THRESHOLD) return;
    push_node(x, a, c, wa, wc, step, res);
    if (self || swapped) return;
    mirror_field(x, res, x->mf);
    push_node(x, ma, mc, wa, wc, step, x->mf);
}

/* The guard's correction of the drivers' sum at weights w. seal: the
 * allowed gaps (jawOpen and mouthClose at one weight). */
static void correction(X *x, const int *e, const float *w, int n, bool lids, const float *seal) {
    eval(x, e, w, n, x->sum);
    for (uint32_t i = 0; i < x->reg.len; ++i) x->res[x->reg.data[i]] = x->sum[x->reg.data[i]];
    if (lids) lid_guard(x, x->res);
    else if (seal) seal_guard(x, x->res, seal);
    else lip_guard(x, x->res, 32);
    for (uint32_t i = 0; i < x->reg.len; ++i) {
        uint32_t v = x->reg.data[i];
        x->res[v] = kly_v3_sub(x->res[v], x->sum[v]);
    }
}

/* ---- the passes ----
 * The weights in eighths (1..8): a point's level is 0 on the half lattice,
 * 1 on the quarter one, 2 otherwise; a node's hats are as wide as its
 * level's spacing, so each is zero at every other point of its level and
 * the coarser ones, and the finer levels only add what the coarser
 * nodes' interpolation leaves. */
static int lvl1(int i) { return i % 4 == 0 ? 0 : i % 2 == 0 ? 1 : 2; }
static int lvl2(int i, int j) { return lvl1(i) > lvl1(j) ? lvl1(i) : lvl1(j); }
static float lvl_step(int l) { return l == 0 ? 0.5f : l == 1 ? 0.25f : 0.125f; }

static void singles(X *x) {
    for (int e = 0; e < NEXPR; ++e) {
        bool lids = lid_shape(e);
        if (!lids && !lip_shape(e)) continue;
        if (e == E_MOUTH_CLOSE || expr_mirror(e) < e) continue; /* (mouthClose: only over the jaw) */
        for (int level = 0; level < 3; ++level)
            for (int k = 1; k <= 8; ++k) {
                if (lvl1(k) != level) continue;
                float w = 0.125f * (float)k;
                correction(x, &e, &w, 1, lids, NULL);
                add_node(x, e, -1, w, 0, lvl_step(level), lids ? F_LIDS : F_LIPS);
            }
    }
}

static void pairs(X *x, const float *rest_gap) {
    uint8_t done[NEXPR][NEXPR];
    memset(done, 0, sizeof done);
    for (int a = 0; a < NEXPR; ++a)
        for (int c = a + 1; c < NEXPR; ++c) {
            bool lids = lid_shape(a) && (lid_shape(c) || lid_reach(c));
            bool lips = lip_shape(a) && (lip_shape(c) || lip_reach(c));
            if (!lids && !lips) continue;
            if ((a == E_MOUTH_CLOSE || c == E_MOUTH_CLOSE) && a != E_JAW_OPEN) continue;
            int ma = expr_mirror(a), mc = expr_mirror(c);
            int pa = ma < mc ? ma : mc, pc = ma < mc ? mc : ma;
            if (done[a][c]) continue;
            done[a][c] = done[pa][pc] = 1;
            bool seal = a == E_JAW_OPEN && c == E_MOUTH_CLOSE;
            int e[2] = { a, c };
            for (int level = 0; level < 3; ++level)
                for (int i = 1; i <= 8; ++i)
                    for (int j = 1; j <= 8; ++j) {
                        if (lvl2(i, j) != level) continue;
                        if (seal && j > i) continue; /* mouthClose never exceeds jawOpen */
                        float w[2] = { 0.125f * (float)i, 0.125f * (float)j };
                        correction(x, e, w, 2, lids, seal && i == j ? rest_gap : NULL);
                        add_node(x, a, c, w[0], w[1], lvl_step(level), lids ? F_LIDS : seal && i == j ? F_SEAL : F_LIPS);
                    }
        }
}

/* mouthClose with the other lip shapes over the jaw at the close's weight:
 * not crossed, and sealed no wider than the shape alone leaves the lips
 * on a closed jaw (or than at rest). */
static void close_with_others(X *x, const float *rest_gap) {
    static const int others[] = { 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 46 };
    float allowed[LIP_COLS];
    for (size_t k = 0; k < sizeof others / sizeof others[0]; ++k) {
        int o = others[k];
        if (expr_mirror(o) < o) continue;
        for (int level = 0; level < CLOSE_LEVELS; ++level)
            for (int i = 1; i <= 8; ++i)
                for (int j = 1; j <= 8; ++j) {
                    if (lvl2(i, j) != level) continue;
                    float wc = 0.125f * (float)i, wx = 0.125f * (float)j;
                    eval(x, &o, &wx, 1, x->sum);
                    lip_gaps(x, x->sum, allowed);
                    for (int c = 0; c < LIP_COLS; ++c) {
                        if (!isnan(allowed[c])) allowed[c] = fmaxf(0.85f * allowed[c], fminf(allowed[c], 0.0002f));
                        if (!isnan(rest_gap[c]) && (isnan(allowed[c]) || rest_gap[c] > allowed[c])) allowed[c] = rest_gap[c];
                    }
                    int e[3] = { E_JAW_OPEN, E_MOUTH_CLOSE, o };
                    float w[3] = { wc, wc, wx };
                    correction(x, e, w, 3, false, allowed);
                    add_node(x, E_MOUTH_CLOSE, o, wc, wx, lvl_step(level), F_SEAL);
                }
    }
}

/* ---- setup and output ---- */

static void setup(X *x, CharBase *b) {
    uint32_t nv = x->nv = b->nv;
    x->b = b;
    x->fl = kly_calloc(nv, sizeof(uint16_t));
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) x->fl[b->quads[4 * f + k]] |= b->ftag[f].flags;
    x->grp = kly_calloc(nv, 1);
    x->eye = b->j0[J_EYE_L];
    x->er = b->eye_r0;
    float closest = 1e9f;
    for (uint32_t v = 0; v < nv; ++v) {
        uint16_t f = x->fl[v];
        bool lu = (f & FL_LIP_UPPER) && !(f & FL_LIP_LOWER), ll = (f & FL_LIP_LOWER) && !(f & FL_LIP_UPPER);
        bool du = (f & FL_LID_UPPER) && !(f & FL_LID_LOWER), dl = (f & FL_LID_LOWER) && !(f & FL_LID_UPPER);
        if (lu || ll) {
            x->grp[v] = lu ? 1 : 2;
            kly_vec_push(&x->lipv[lu ? 0 : 1], v);
        } else if ((du || dl) && b->v0[v].x > 0) {
            x->grp[v] = du ? 3 : 4;
            kly_vec_push(&x->lids, v);
            KlyVec3 q = kly_v3_sub(b->v0[v], x->eye);
            if (kly_v3_len(q) <= 1.6f * x->er && q.z >= 0) closest = fminf(closest, kly_v3_len(q));
        }
    }
    x->lip_half = 0.85f * (b->l0[L_MOUTH_L].x - b->l0[L_MOUTH].x);
    x->keep_min = closest < 1e8f ? closest + 0.015f * x->er : 1e9f;
    for (int k = 0; k < 2; ++k) {
        KlyVec(uint64_t) keys = { 0 };
        for (uint32_t f = 0; f < b->nf; ++f)
            for (int c = 0; c < 4; ++c) {
                uint32_t p = b->quads[4 * f + c], q = b->quads[4 * f + (c + 1) % 4];
                if (p != q && x->grp[p] == k + 1 && x->grp[q] == k + 1) kly_vec_push(&keys, p < q ? (uint64_t)p << 32 | q : (uint64_t)q << 32 | p);
            }
        if (keys.len > 1) qsort(keys.data, keys.len, sizeof(uint64_t), cmp_u64);
        x->lipe[k] = kly_alloc(sizeof(uint32_t) * 2 * (keys.len ? keys.len : 1));
        for (uint32_t i = 0; i < keys.len; ++i) {
            if (i && keys.data[i] == keys.data[i - 1]) continue;
            x->lipe[k][2 * x->nlipe[k]] = (uint32_t)(keys.data[i] >> 32);
            x->lipe[k][2 * x->nlipe[k] + 1] = (uint32_t)keys.data[i];
            x->nlipe[k]++;
        }
        kly_vec_free(&keys);
    }
    /* vertex neighbours (quad edges, both ways, duplicates kept) */
    x->adj_start = kly_calloc(nv + 1, sizeof(uint32_t));
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int c = 0; c < 4; ++c) x->adj_start[b->quads[4 * f + c] + 1] += 2;
    for (uint32_t v = 0; v < nv; ++v) x->adj_start[v + 1] += x->adj_start[v];
    x->adj = kly_alloc(sizeof(uint32_t) * (x->adj_start[nv] ? x->adj_start[nv] : 1));
    uint32_t *fill = kly_calloc(nv, sizeof(uint32_t));
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int c = 0; c < 4; ++c) {
            uint32_t v = b->quads[4 * f + c];
            x->adj[x->adj_start[v] + fill[v]++] = b->quads[4 * f + (c + 1) % 4];
            x->adj[x->adj_start[v] + fill[v]++] = b->quads[4 * f + (c + 3) % 4];
        }
    kly_free(fill);
    x->sum = kly_calloc(nv, sizeof(KlyVec3));
    x->res = kly_calloc(nv, sizeof(KlyVec3));
    x->tmp = kly_calloc(nv, sizeof(KlyVec3));
    x->mf = kly_calloc(nv, sizeof(KlyVec3));
    x->mark = kly_calloc(nv, 1);
    /* the region: the guarded vertices, two rings, the mirrors */
    uint8_t *in = kly_calloc(nv, 1);
    for (uint32_t v = 0; v < nv; ++v) in[v] = x->grp[v] != 0;
    for (int ring = 0; ring < 2; ++ring) {
        for (uint32_t v = 0; v < nv; ++v)
            if (in[v] == 1)
                for (uint32_t k = x->adj_start[v]; k < x->adj_start[v + 1]; ++k)
                    if (!in[x->adj[k]]) in[x->adj[k]] = 2;
        for (uint32_t v = 0; v < nv; ++v) in[v] = in[v] ? 1 : 0;
    }
    for (uint32_t v = 0; v < nv; ++v)
        if (in[v]) in[b->mirror[v]] = 1;
    for (uint32_t v = 0; v < nv; ++v)
        if (in[v]) kly_vec_push(&x->reg, v);
    for (int e = 0; e < NEXPR; ++e) {
        const CharTarget *t = &b->targets[x->texpr[e]];
        for (uint32_t i = 0; i < t->count; ++i) {
            uint32_t v = b->t_idx.data[t->first + i];
            if (v < nv && in[v]) {
                kly_vec_push(&x->eidx[e], v);
                kly_vec_push(&x->ed[e], b->t_d.data[t->first + i]);
            }
        }
    }
    kly_free(in);
}

static void teardown(X *x) {
    kly_free(x->fl);
    kly_free(x->grp);
    for (int k = 0; k < 2; ++k) {
        kly_vec_free(&x->lipv[k]);
        kly_free(x->lipe[k]);
        kly_free(x->seam[k].col);
        kly_free(x->seam[k].seg);
    }
    kly_vec_free(&x->lids);
    kly_vec_free(&x->reg);
    for (int e = 0; e < NEXPR; ++e) kly_vec_free(&x->eidx[e]), kly_vec_free(&x->ed[e]);
    for (int a = 0; a < NEXPR; ++a)
        for (int c = 0; c < NEXPR; ++c) kly_vec_free(&x->key[a][c]);
    kly_vec_free(&x->nodes);
    kly_vec_free(&x->nidx);
    kly_vec_free(&x->nd);
    kly_free(x->adj_start);
    kly_free(x->adj);
    kly_free(x->sum);
    kly_free(x->res);
    kly_free(x->tmp);
    kly_free(x->mf);
    kly_free(x->mark);
}

/* The nodes as core targets (after the others: no anatomy or young
 * targets yet). */
static void emit_nodes(X *x) {
    CharBase *b = x->b;
    uint32_t n = x->nodes.len;
    b->targets = kly_realloc(b->targets, sizeof(CharTarget) * (b->nt + n));
    for (uint32_t i = 0; i < n; ++i) {
        const Node *nd = &x->nodes.data[i];
        CharTarget *t = &b->targets[b->nt++];
        memset(t, 0, sizeof *t);
        const char *na = char_expression_names[nd->drv[0]];
        if (nd->n == 1) snprintf(t->name, sizeof t->name, "%s@%.3f", na, (double)nd->w[0]);
        else
            snprintf(t->name, sizeof t->name, "%s%c%s@%d%d", na, nd->step < 0.25f ? '^' : '~', char_expression_names[nd->drv[1]],
                     (int)(nd->w[0] * 8.0f + 0.5f), (int)(nd->w[1] * 8.0f + 0.5f));
        t->param = -1;
        t->kind = TK_CORRECTIVE;
        t->at = 1.0f;
        for (int a = 0; a < MACRO_AXES; ++a) t->macro[a] = MACRO_ANY;
        t->drv_n = nd->n;
        for (uint32_t k = 0; k < nd->n; ++k) {
            t->drv[k] = nd->drv[k];
            t->drv_lo[k] = nd->w[k] - nd->step, t->drv_peak[k] = nd->w[k], t->drv_hi[k] = nd->w[k] + nd->step;
        }
        t->first = b->t_idx.len;
        for (uint32_t k = 0; k < nd->count; ++k) {
            kly_vec_push(&b->t_idx, x->nidx.data[nd->first + k]);
            kly_vec_push(&b->t_d, x->nd.data[nd->first + k]);
        }
        t->count = t->nb = nd->count;
    }
}

uint32_t mh_expr_correctives(CharBase *b) {
    if (!b || b->nt_anatomy || b->nt_young || !b->mirror) return 0;
    X *x = kly_calloc(1, sizeof(X));
    for (int e = 0; e < NEXPR; ++e) x->texpr[e] = -1;
    for (uint32_t t = 0; t < b->nt; ++t)
        if (b->targets[t].kind == TK_EXPRESSION) {
            int32_t e = kly_char_expression_find(b->targets[t].name);
            if (e >= 0 && x->texpr[e] < 0) x->texpr[e] = (int32_t)t;
        }
    uint32_t made = 0;
    bool all = true;
    for (int e = 0; e < NEXPR; ++e) all = all && x->texpr[e] >= 0;
    if (all) {
        setup(x, b);
        float rest_gap[LIP_COLS];
        lip_gaps(x, x->sum, rest_gap);
        singles(x);
        pairs(x, rest_gap);
        close_with_others(x, rest_gap);
        emit_nodes(x);
        made = x->nodes.len;
        teardown(x);
    }
    kly_free(x);
    return made;
}
