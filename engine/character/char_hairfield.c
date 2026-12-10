/* Implicit hair masses: lock strokes over a base layer, meshed by dual
 * contouring on a grid of columns.
 *
 * A height field over the skin can't overhang: a lock can't curl under
 * another, and whatever leaves the skin has to be a separate form whose
 * seam with the mass is a crease. Here a mass is the zero set of a field:
 * the caller's base layer (a signed, distance-like function, < 0 inside)
 * united with lock strokes, each a sweep of a full section along a centre
 * line. The section lies between an ellipse and a squircle (a rounded
 * lock, no plank's edges), over and under its centre line to their own
 * depths. The union is smooth (a polynomial smooth minimum): locks meet in
 * grooves softened over a millimetre or two, and a lock that leaves the
 * mass (a tip, a hanging lock, a ringlet, a ponytail's tail) grows out of
 * it with a fillet. Beyond the fillet the field's surface is the stroke's
 * own, the same surface sculpt_lock_mesh sweeps, so the swept lock that
 * carries it on continues it without a seam.
 *
 * The field is meshed by dual contouring (Ju, Losasso, Schaefer and
 * Warren, "Dual Contouring of Hermite Data", 2002) on a grid of columns:
 * each column a point on the skin and the way out of it, its nodes layers
 * along it. One vertex per cell the surface crosses, where the tangent
 * planes of its crossings meet (a groove's crease lies on a vertex, not
 * between two, so it stays crisp at the grid's spacing), and one quad per
 * crossed edge. A column crossed three times is a lock over a gap over
 * the mass: overhangs, ends curled under, locks over locks.
 *
 * Everything runs in fixed orders: node values, crossings and vertices are
 * each a pure function of their index, written by index, so the bytes are
 * the same on any number of workers. */
#include "character_internal.h"

#include <math.h>
#include <stdlib.h>

#include "kly/job.h"

void hf_init(HairField *f) {
    memset(f, 0, sizeof *f);
    f->k_lock = 0.0015f;
    f->k_base = 0.003f;
    f->margin = 0.006f;
}

void hf_free(HairField *f) {
    kly_vec_free(&f->ring);
    kly_vec_free(&f->stroke);
    kly_vec_free(&f->segs);
    kly_vec_free(&f->list);
    kly_free(f->start);
    memset(f, 0, sizeof *f);
}

uint32_t hf_add_stroke(HairField *f, const HfRing *r, uint32_t n, uint32_t tag) {
    HfStroke s = { f->ring.len, n, tag };
    for (uint32_t i = 0; i < n; ++i) {
        HfRing q = r[i];
        q.hw = fmaxf(q.hw, 1e-4f), q.ht = fmaxf(q.ht, 1e-4f), q.hb = fmaxf(q.hb, 1e-4f);
        kly_vec_push(&f->ring, q);
    }
    kly_vec_push(&f->stroke, s);
    return f->stroke.len - 1;
}

static float ring_rmax(const HfRing *r) { return fmaxf(r->hw, fmaxf(r->ht, r->hb)); }

static float seg_dist2(KlyVec3 p, KlyVec3 a, KlyVec3 b, float *t_out) {
    KlyVec3 ab = kly_v3_sub(b, a);
    float l2 = kly_v3_len2(ab), t = l2 > 0 ? cm_saturate(kly_v3_dot(kly_v3_sub(p, a), ab) / l2) : 0.0f;
    *t_out = t;
    return kly_v3_len2(kly_v3_sub(p, kly_v3_add(a, kly_v3_scale(ab, t))));
}

void hf_prepare(HairField *f) {
    kly_vec_clear(&f->segs);
    kly_vec_clear(&f->list);
    kly_free(f->start);
    f->start = NULL;
    for (uint32_t s = 0; s < f->stroke.len; ++s) {
        const HfStroke *st = &f->stroke.data[s];
        if (st->n == 1) kly_vec_push(&f->segs, ((HfSeg){ s, st->first, st->first }));
        for (uint32_t j = 0; j + 1 < st->n; ++j) kly_vec_push(&f->segs, ((HfSeg){ s, st->first + j, st->first + j + 1 }));
    }
    if (!f->segs.len) return;
    float M = f->margin;
    KlyVec3 lo = kly_v3(1e9f, 1e9f, 1e9f), hi = kly_v3(-1e9f, -1e9f, -1e9f);
    for (uint32_t i = 0; i < f->ring.len; ++i) {
        const HfRing *r = &f->ring.data[i];
        float R = ring_rmax(r) + M;
        lo = kly_v3(fminf(lo.x, r->p.x - R), fminf(lo.y, r->p.y - R), fminf(lo.z, r->p.z - R));
        hi = kly_v3(fmaxf(hi.x, r->p.x + R), fmaxf(hi.y, r->p.y + R), fmaxf(hi.z, r->p.z + R));
    }
    float C = 0.015f;
    int n[3];
    for (;;) {
        n[0] = (int)ceilf((hi.x - lo.x) / C), n[1] = (int)ceilf((hi.y - lo.y) / C), n[2] = (int)ceilf((hi.z - lo.z) / C);
        for (int k = 0; k < 3; ++k) n[k] = KLY_MAX(n[k], 1);
        if ((size_t)n[0] * (size_t)n[1] * (size_t)n[2] <= (1u << 20)) break;
        C *= 1.25f;
    }
    f->lo = lo, f->cell = C, f->nx = n[0], f->ny = n[1], f->nz = n[2];
    uint32_t nc = (uint32_t)(n[0] * n[1] * n[2]);
    f->start = kly_calloc(nc + 1, sizeof(uint32_t));
    uint32_t *fill = NULL;
    /* two passes (count, then fill): each cell's segments ascending, so a
     * stroke's segments are consecutive in it and the strokes ascend */
    for (int pass = 0; pass < 2; ++pass) {
        if (pass) {
            for (uint32_t c = 0; c < nc; ++c) f->start[c + 1] += f->start[c];
            kly_vec_resize(&f->list, f->start[nc]);
            fill = kly_calloc(nc, sizeof(uint32_t));
        }
        for (uint32_t si = 0; si < f->segs.len; ++si) {
            const HfSeg *sg = &f->segs.data[si];
            const HfRing *a = &f->ring.data[sg->a], *b = &f->ring.data[sg->b];
            float R = fmaxf(ring_rmax(a), ring_rmax(b)) + M, reach = R + 0.87f * C;
            KlyVec3 l = kly_v3(fminf(a->p.x, b->p.x) - R, fminf(a->p.y, b->p.y) - R, fminf(a->p.z, b->p.z) - R);
            KlyVec3 h = kly_v3(fmaxf(a->p.x, b->p.x) + R, fmaxf(a->p.y, b->p.y) + R, fmaxf(a->p.z, b->p.z) + R);
            int c0[3] = { (int)floorf((l.x - lo.x) / C), (int)floorf((l.y - lo.y) / C), (int)floorf((l.z - lo.z) / C) };
            int c1[3] = { (int)floorf((h.x - lo.x) / C), (int)floorf((h.y - lo.y) / C), (int)floorf((h.z - lo.z) / C) };
            for (int k = 0; k < 3; ++k) c0[k] = KLY_CLAMP(c0[k], 0, n[k] - 1), c1[k] = KLY_CLAMP(c1[k], 0, n[k] - 1);
            for (int z = c0[2]; z <= c1[2]; ++z)
                for (int y = c0[1]; y <= c1[1]; ++y)
                    for (int x = c0[0]; x <= c1[0]; ++x) {
                        KlyVec3 cc = kly_v3(lo.x + ((float)x + 0.5f) * C, lo.y + ((float)y + 0.5f) * C, lo.z + ((float)z + 0.5f) * C);
                        float t;
                        if (seg_dist2(cc, a->p, b->p, &t) > reach * reach) continue;
                        uint32_t c = (uint32_t)((z * n[1] + y) * n[0] + x);
                        if (!pass) f->start[c + 1]++;
                        else f->list.data[f->start[c] + fill[c]++] = si;
                    }
        }
    }
    kly_free(fill);
}

/* The section's norm (between an ellipse's and a squircle's: 1 on the
 * surface, homogeneous of degree 1) at section coordinates (u, v, w), and
 * its gradient. */
static float sec_norm(float u, float v, float w, float *gu, float *gv, float *gw) {
    float u2 = u * u, v2 = v * v, w2 = w * w;
    float l2 = sqrtf(u2 + v2 + w2), l4 = sqrtf(sqrtf(u2 * u2 + v2 * v2 + w2 * w2));
    float a = l2 > 1e-12f ? HF_SEC_A / l2 : 0.0f, b = l4 > 1e-12f ? (1.0f - HF_SEC_A) / (l4 * l4 * l4) : 0.0f;
    *gu = a * u + b * u2 * u, *gv = a * v + b * v2 * v, *gw = a * w + b * w2 * w;
    return HF_SEC_A * l2 + (1.0f - HF_SEC_A) * l4;
}

float hf_section_scale(float c, float s) {
    float gu, gv, gw;
    float L = sec_norm(c, s, 0, &gu, &gv, &gw);
    return L > 1e-9f ? 1.0f / L : 1.0f;
}

/* Smooth minimum of a and b (k: the blend's width) and the share of a in
 * its gradient. */
static float smin_w(float a, float b, float k, float *wa) {
    float h = fmaxf(k - fabsf(a - b), 0.0f) / k;
    float m = fminf(a, b);
    *wa = a < b ? 1.0f - 0.5f * h : 0.5f * h;
    return m - h * h * k * 0.25f;
}

/* One stroke's distance at p from its nearest listed segment (si, t). */
static float stroke_eval(const HairField *f, uint32_t si, float t, KlyVec3 p, KlyVec3 *grad, float *across, float *out) {
    const HfSeg *sg = &f->segs.data[si];
    const HfStroke *st = &f->stroke.data[sg->stroke];
    const HfRing *A = &f->ring.data[sg->a], *B = &f->ring.data[sg->b];
    KlyVec3 q = kly_v3_lerp(A->p, B->p, t);
    KlyVec3 x = kly_v3_lerp(A->x, B->x, t), y = kly_v3_lerp(A->y, B->y, t), T;
    x = kly_v3_len2(x) > 1e-12f ? kly_v3_norm(x) : A->x;
    y = kly_v3_len2(y) > 1e-12f ? kly_v3_norm(y) : A->y;
    float hw = cm_lerp(A->hw, B->hw, t), ht = cm_lerp(A->ht, B->ht, t), hb = cm_lerp(A->hb, B->hb, t);
    KlyVec3 dp = kly_v3_sub(p, q);
    float lx = kly_v3_dot(dp, x), ly = kly_v3_dot(dp, y), wz = 0, cap, wsgn = 0;
    if (sg->a == sg->b) {
        /* a single ring: an ellipsoid, as long as it is wide */
        T = kly_v3_cross(x, y);
        float lz = kly_v3_dot(dp, T);
        wz = fabsf(lz), wsgn = lz < 0 ? -1.0f : 1.0f, cap = hw;
    } else {
        T = kly_v3_norm(kly_v3_sub(B->p, A->p));
        cap = fminf(hw, fmaxf(ht, hb));
        float lz = kly_v3_dot(dp, T);
        /* rounded ends past the first and last rings */
        if (t <= 0.0f && sg->a == st->first && lz < 0) wz = -lz, wsgn = -1.0f;
        else if (t >= 1.0f && sg->b == st->first + st->n - 1 && lz > 0) wz = lz, wsgn = 1.0f;
    }
    float hy = ly >= 0 ? ht : hb;
    float gu, gv, gw;
    float L = sec_norm(lx / hw, ly / hy, wz / cap, &gu, &gv, &gw);
    KlyVec3 g = kly_v3_add(kly_v3_add(kly_v3_scale(x, gu / hw), kly_v3_scale(y, gv / hy)), kly_v3_scale(T, wsgn * gw / cap));
    float gl = kly_v3_len(g);
    float d = gl > 1e-9f ? (L - 1.0f) / gl : -fminf(hw, fminf(ht, hb));
    d = fmaxf(d, -fminf(hw, fminf(ht, hb)));
    /* (never farther than the centre line's distance allows) */
    float R = fmaxf(ring_rmax(A), ring_rmax(B));
    d = fmaxf(d, kly_v3_len(dp) - R);
    if (grad) *grad = gl > 1e-9f ? kly_v3_scale(g, 1.0f / gl) : y;
    if (across) *across = lx / hw;
    if (out) *out = ly / hy;
    return d;
}

static float field(const HairField *f, KlyVec3 p, KlyVec3 *grad, HfHit *hit) {
    float M = f->margin, F = M;
    KlyVec3 G = kly_v3(0, 0, 0);
    HfHit h = { -1, 0, 0, 0, 0, 1 };
    float best = 1e30f;
    if (f->start) {
        int cx = (int)floorf((p.x - f->lo.x) / f->cell), cy = (int)floorf((p.y - f->lo.y) / f->cell),
            cz = (int)floorf((p.z - f->lo.z) / f->cell);
        if (cx >= 0 && cy >= 0 && cz >= 0 && cx < f->nx && cy < f->ny && cz < f->nz) {
            uint32_t c = (uint32_t)((cz * f->ny + cy) * f->nx + cx);
            uint32_t k = f->start[c], e = f->start[c + 1];
            while (k < e) {
                uint32_t s = f->segs.data[f->list.data[k]].stroke;
                float bd = 1e30f, bt = 0;
                uint32_t bs = f->list.data[k];
                for (; k < e && f->segs.data[f->list.data[k]].stroke == s; ++k) {
                    const HfSeg *sg = &f->segs.data[f->list.data[k]];
                    float t, d2 = seg_dist2(p, f->ring.data[sg->a].p, f->ring.data[sg->b].p, &t);
                    if (d2 < bd) bd = d2, bt = t, bs = f->list.data[k];
                }
                KlyVec3 g;
                float across, out;
                float d = stroke_eval(f, bs, bt, p, grad ? &g : NULL, &across, &out);
                if (d >= M) continue;
                if (d < best) {
                    best = d;
                    h.stroke = (int32_t)s, h.ring = f->segs.data[bs].a, h.t = bt, h.across = across, h.out = out;
                }
                float wa;
                F = smin_w(F, d, f->k_lock, &wa);
                if (grad) G = kly_v3_add(kly_v3_scale(G, wa), kly_v3_scale(g, 1.0f - wa));
            }
        }
    }
    float b = f->base ? f->base(f->ctx, p) : M, wb;
    float r = smin_w(b, F, f->k_base, &wb);
    if (grad) {
        KlyVec3 gb = kly_v3(0, 0, 0);
        if (f->base && wb > 0) {
            const float eps = 2e-4f;
            gb = kly_v3((f->base(f->ctx, kly_v3_add(p, kly_v3(eps, 0, 0))) - b) / eps,
                        (f->base(f->ctx, kly_v3_add(p, kly_v3(0, eps, 0))) - b) / eps,
                        (f->base(f->ctx, kly_v3_add(p, kly_v3(0, 0, eps))) - b) / eps);
        }
        *grad = kly_v3_add(kly_v3_scale(gb, wb), kly_v3_scale(G, 1.0f - wb));
    }
    h.base_w = wb;
    if (hit) *hit = h;
    return r;
}

float hf_eval(const HairField *f, KlyVec3 p) { return field(f, p, NULL, NULL); }

float hf_eval_info(const HairField *f, KlyVec3 p, KlyVec3 *grad, HfHit *hit) {
    KlyVec3 g;
    float v = field(f, p, &g, hit);
    if (grad) *grad = g;
    return v;
}

/* ---- dual contouring on columns ---- */

void hf_mesh_free(HfMesh *m) {
    kly_vec_free(&m->p);
    kly_vec_free(&m->n);
    kly_vec_free(&m->cell);
    kly_vec_free(&m->tri);
    for (int l = 0; l < 2; ++l) kly_vec_free(&m->tri_lod[l]);
    memset(m, 0, sizeof *m);
}

typedef struct DcCtx {
    const HairField *f;
    const HfGrid *g;
    float *val;
    /* crossed edges: node and axis; their point and normal */
    const uint32_t *edge;
    KlyVec3 *ep, *en;
    /* vertices: cell (its least node); position, normal */
    const uint32_t *vcell;
    KlyVec3 *vp, *vn;
    const int32_t *eidx;
} DcCtx;

static inline uint32_t node_id(const HfGrid *g, int x, int y, int z) { return (uint32_t)(((y * g->nx + x) * g->nz) + z); }
static inline bool col_ok(const HfGrid *g, int x, int y) {
    return x >= 0 && y >= 0 && x < g->nx && y < g->ny && g->ok[y * g->nx + x];
}
static KlyVec3 node_pos(const HfGrid *g, uint32_t id) {
    int z = (int)(id % (uint32_t)g->nz), c = (int)(id / (uint32_t)g->nz);
    return kly_v3_add(g->s[c], kly_v3_scale(g->d[c], g->z0 + (float)z * g->dz));
}

static void dc_nodes(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    DcCtx *c = ctx;
    const HfGrid *g = c->g;
    for (uint32_t col = begin; col < end; ++col) {
        if (!g->ok[col]) continue;
        int top = KLY_MIN((int)g->ztop[col], g->nz - 1);
        for (int z = 0; z < g->nz; ++z) {
            uint32_t id = col * (uint32_t)g->nz + (uint32_t)z;
            c->val[id] = z <= top ? hf_eval(c->f, node_pos(g, id)) : c->f->margin;
        }
    }
}

static const int AX[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };

static void dc_edges(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    DcCtx *c = ctx;
    const HfGrid *g = c->g;
    for (uint32_t e = begin; e < end; ++e) {
        uint32_t a = c->edge[e] >> 2, ax = c->edge[e] & 3u;
        int z = (int)(a % (uint32_t)g->nz), col = (int)(a / (uint32_t)g->nz), x = col % g->nx, y = col / g->nx;
        uint32_t b = node_id(g, x + AX[ax][0], y + AX[ax][1], z + AX[ax][2]);
        KlyVec3 p0 = node_pos(g, a), p1 = node_pos(g, b), dv = kly_v3_sub(p1, p0);
        float v0 = c->val[a], v1 = c->val[b];
        float t = cm_saturate(v0 / (v0 - v1));
        KlyVec3 p = kly_v3_add(p0, kly_v3_scale(dv, t)), gr;
        /* one Newton step along the edge */
        float fv = hf_eval_info(c->f, p, &gr, NULL), den = kly_v3_dot(gr, dv);
        if (fabsf(den) > 1e-9f) {
            t = cm_saturate(t - fv / den);
            p = kly_v3_add(p0, kly_v3_scale(dv, t));
            hf_eval_info(c->f, p, &gr, NULL);
        }
        if (kly_v3_len2(gr) < 1e-12f) gr = v0 < 0 ? dv : kly_v3_neg(dv);
        c->ep[e] = p, c->en[e] = kly_v3_norm(gr);
    }
}

/* The cell's crossed edges (up to 12), by their indices. */
static int cell_edges(const DcCtx *c, int x, int y, int z, int32_t *out) {
    const HfGrid *g = c->g;
    int n = 0;
    for (int ax = 0; ax < 3; ++ax)
        for (int i = 0; i < 4; ++i) {
            int o1 = i & 1, o2 = i >> 1;
            int ex = x, ey = y, ez = z;
            if (ax == 0) ey += o1, ez += o2;
            else if (ax == 1) ex += o1, ez += o2;
            else ex += o1, ey += o2;
            int32_t k = c->eidx[3 * node_id(g, ex, ey, ez) + (uint32_t)ax];
            if (k >= 0) out[n++] = k;
        }
    return n;
}

static void dc_verts(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    DcCtx *c = ctx;
    const HfGrid *g = c->g;
    for (uint32_t v = begin; v < end; ++v) {
        uint32_t id = c->vcell[v];
        int z = (int)(id % (uint32_t)g->nz), col = (int)(id / (uint32_t)g->nz), x = col % g->nx, y = col / g->nx;
        int32_t es[12];
        int ne = cell_edges(c, x, y, z, es);
        /* the mass point; the planes' least squares about it, pulled a
         * little towards it (well posed on flat and crease cells alike) */
        double m[3] = { 0, 0, 0 };
        KlyVec3 nsum = kly_v3(0, 0, 0);
        for (int k = 0; k < ne; ++k) {
            m[0] += c->ep[es[k]].x, m[1] += c->ep[es[k]].y, m[2] += c->ep[es[k]].z;
            nsum = kly_v3_add(nsum, c->en[es[k]]);
        }
        for (int k = 0; k < 3; ++k) m[k] /= (double)(ne ? ne : 1);
        double A[3][3] = { { 0 } }, bb[3] = { 0, 0, 0 };
        for (int k = 0; k < ne; ++k) {
            KlyVec3 nn = c->en[es[k]], pp = c->ep[es[k]];
            double n3[3] = { nn.x, nn.y, nn.z };
            double r = n3[0] * (pp.x - m[0]) + n3[1] * (pp.y - m[1]) + n3[2] * (pp.z - m[2]);
            for (int i = 0; i < 3; ++i) {
                bb[i] += n3[i] * r;
                for (int j = 0; j < 3; ++j) A[i][j] += n3[i] * n3[j];
            }
        }
        for (int i = 0; i < 3; ++i) A[i][i] += 0.05;
        double det = A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) - A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) +
                     A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
        double s[3] = { 0, 0, 0 };
        if (fabs(det) > 1e-12) {
            for (int k = 0; k < 3; ++k) {
                double M3[3][3];
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j) M3[i][j] = j == k ? bb[i] : A[i][j];
                s[k] = (M3[0][0] * (M3[1][1] * M3[2][2] - M3[1][2] * M3[2][1]) - M3[0][1] * (M3[1][0] * M3[2][2] - M3[1][2] * M3[2][0]) +
                        M3[0][2] * (M3[1][0] * M3[2][1] - M3[1][1] * M3[2][0])) /
                       det;
            }
        }
        KlyVec3 p = kly_v3((float)(m[0] + s[0]), (float)(m[1] + s[1]), (float)(m[2] + s[2]));
        /* kept within its cell (its corners' box, a tenth larger) */
        KlyVec3 lo = kly_v3(1e9f, 1e9f, 1e9f), hi = kly_v3(-1e9f, -1e9f, -1e9f);
        for (int k = 0; k < 8; ++k) {
            KlyVec3 q = node_pos(g, node_id(g, x + (k & 1), y + ((k >> 1) & 1), z + (k >> 2)));
            lo = kly_v3(fminf(lo.x, q.x), fminf(lo.y, q.y), fminf(lo.z, q.z));
            hi = kly_v3(fmaxf(hi.x, q.x), fmaxf(hi.y, q.y), fmaxf(hi.z, q.z));
        }
        KlyVec3 pad = kly_v3_scale(kly_v3_sub(hi, lo), 0.1f);
        lo = kly_v3_sub(lo, pad), hi = kly_v3_add(hi, pad);
        p = kly_v3(cm_clamp(p.x, lo.x, hi.x), cm_clamp(p.y, lo.y, hi.y), cm_clamp(p.z, lo.z, hi.z));
        c->vp[v] = p;
        c->vn[v] = kly_v3_len2(nsum) > 1e-12f ? kly_v3_norm(nsum) : kly_v3(0, 1, 0);
    }
}

static int tri_cmp(const void *a, const void *b) {
    const uint32_t *x = a, *y = b;
    for (int k = 0; k < 3; ++k)
        if (x[k] != y[k]) return x[k] < y[k] ? -1 : 1;
    return 0;
}

typedef struct LodKey {
    uint64_t key;
    uint32_t v;
} LodKey;

static int lodkey_cmp(const void *a, const void *b) {
    const LodKey *x = a, *y = b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    return x->v < y->v ? -1 : x->v > y->v ? 1 : 0;
}

/* Coarser triangles over the same vertices: the vertices clustered by
 * blocks of 2 (level 1) or 4 (level 2) cells a side, each cluster drawn at
 * its member nearest the members' mean (vertex clustering: no cracks, the
 * same vertices). */
static void dc_lod(HfMesh *m, int l) {
    uint32_t nv = m->p.len;
    LodKey *ks = kly_alloc(sizeof(LodKey) * nv);
    uint32_t *rep = kly_alloc(sizeof(uint32_t) * nv);
    {
        int sh = l + 1;
        for (uint32_t v = 0; v < nv; ++v) {
            const uint16_t *c = m->cell.data[v].c;
            ks[v].key = ((uint64_t)(c[2] >> sh) << 42) | ((uint64_t)(c[1] >> sh) << 21) | (uint64_t)(c[0] >> sh);
            ks[v].v = v;
        }
        qsort(ks, nv, sizeof(LodKey), lodkey_cmp);
        for (uint32_t i = 0; i < nv;) {
            uint32_t j = i;
            double sx = 0, sy = 0, sz = 0;
            while (j < nv && ks[j].key == ks[i].key) {
                KlyVec3 p = m->p.data[ks[j].v];
                sx += p.x, sy += p.y, sz += p.z, j++;
            }
            double inv = 1.0 / (double)(j - i);
            KlyVec3 mean = kly_v3((float)(sx * inv), (float)(sy * inv), (float)(sz * inv));
            uint32_t best = ks[i].v;
            float bd = 1e30f;
            for (uint32_t k = i; k < j; ++k) {
                float d = kly_v3_len2(kly_v3_sub(m->p.data[ks[k].v], mean));
                if (d < bd) bd = d, best = ks[k].v;
            }
            for (uint32_t k = i; k < j; ++k) rep[ks[k].v] = best;
            i = j;
        }
        U32Vec *t = &m->tri_lod[l];
        kly_vec_clear(t);
        for (uint32_t i = 0; i + 2 < m->tri.len; i += 3) {
            uint32_t a = rep[m->tri.data[i]], b = rep[m->tri.data[i + 1]], c = rep[m->tri.data[i + 2]];
            if (a == b || b == c || a == c) continue;
            /* (rotated so the least comes first: the same triangle the same
             * way round compares equal) */
            uint32_t r[3] = { a, b, c };
            if (b < a && b < c) r[0] = b, r[1] = c, r[2] = a;
            else if (c < a && c < b) r[0] = c, r[1] = a, r[2] = b;
            for (int k = 0; k < 3; ++k) kly_vec_push(t, r[k]);
        }
        uint32_t nt = t->len / 3;
        qsort(t->data, nt, 3 * sizeof(uint32_t), tri_cmp);
        uint32_t w = 0;
        for (uint32_t i = 0; i < nt; ++i) {
            if (w && !tri_cmp(&t->data[3 * (w - 1)], &t->data[3 * i])) continue;
            memmove(&t->data[3 * w], &t->data[3 * i], 3 * sizeof(uint32_t));
            w++;
        }
        t->len = 3 * w;
    }
    kly_free(rep);
    kly_free(ks);
}

static void dc_lod_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    for (uint32_t l = begin; l < end; ++l) dc_lod(ctx, (int)l);
}

/* (the two levels apart, each on a worker: each writes its own list) */
static void dc_lods(HfMesh *m, KlyJobSystem *jobs) {
    if (!m->p.len) return;
    kly_job_parallel_for(jobs, 2, 1, dc_lod_chunk, m);
}

/* The crossed edges and the cells with a vertex, row by row on the
 * workers: each row's counted, then numbered from the rows' running
 * total, so they are numbered in node order whatever the workers. */
typedef struct ScanJob {
    DcCtx *c;
    int32_t *eidx, *cvert;
    uint32_t *row_n, *row_first; /* per row: its count, the rows' before it */
    uint32_t *edges;             /* (numbering) node << 2 | axis */
    uint32_t *vcell;             /* (numbering) the cells' least nodes */
    bool number;
} ScanJob;

static void scan_edges(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    ScanJob *j = ctx;
    const HfGrid *g = j->c->g;
    const float *val = j->c->val;
    for (uint32_t yy = begin; yy < end; ++yy) {
        int y = (int)yy;
        uint32_t n = j->number ? j->row_first[y] : 0;
        for (int x = 0; x < g->nx; ++x) {
            if (!col_ok(g, x, y)) {
                if (!j->number)
                    for (int z = 0; z < g->nz; ++z)
                        for (int ax = 0; ax < 3; ++ax) j->eidx[3 * node_id(g, x, y, z) + (uint32_t)ax] = -1;
                continue;
            }
            for (int z = 0; z < g->nz; ++z) {
                uint32_t a = node_id(g, x, y, z);
                for (int ax = 0; ax < 3; ++ax) {
                    if (j->number) {
                        if (j->eidx[3 * a + (uint32_t)ax] < 0) continue;
                        j->eidx[3 * a + (uint32_t)ax] = (int32_t)n;
                        j->edges[n++] = a << 2 | (uint32_t)ax;
                        continue;
                    }
                    j->eidx[3 * a + (uint32_t)ax] = -1;
                    int bx = x + AX[ax][0], by = y + AX[ax][1], bz = z + AX[ax][2];
                    if (bz >= g->nz || !col_ok(g, bx, by)) continue;
                    if (KLY_MAX(z, bz) < g->keep_z) continue;
                    uint32_t b = node_id(g, bx, by, bz);
                    if ((val[a] < 0) == (val[b] < 0)) continue;
                    j->eidx[3 * a + (uint32_t)ax] = 0;
                    n++;
                }
            }
        }
        if (!j->number) j->row_n[y] = n;
    }
}

static void scan_cells(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    ScanJob *j = ctx;
    const HfGrid *g = j->c->g;
    for (uint32_t yy = begin; yy < end; ++yy) {
        int y = (int)yy;
        uint32_t n = j->number ? j->row_first[y] : 0;
        for (int x = 0; x < g->nx; ++x)
            for (int z = 0; z < g->nz; ++z) {
                uint32_t id = node_id(g, x, y, z);
                if (j->number) {
                    if (j->cvert[id] < 0) continue;
                    j->cvert[id] = (int32_t)n;
                    j->vcell[n++] = id;
                    continue;
                }
                j->cvert[id] = -1;
                if (x + 1 >= g->nx || y + 1 >= g->ny || z + 1 >= g->nz) continue;
                if (!col_ok(g, x, y) || !col_ok(g, x + 1, y) || !col_ok(g, x, y + 1) || !col_ok(g, x + 1, y + 1)) continue;
                int32_t es[12];
                if (!cell_edges(j->c, x, y, z, es)) continue;
                j->cvert[id] = 0;
                n++;
            }
        if (!j->number) j->row_n[y] = n;
    }
}

/* The rows' running totals (row_first), and the whole count. */
static uint32_t scan_total(ScanJob *j, int ny) {
    uint32_t t = 0;
    for (int y = 0; y < ny; ++y) j->row_first[y] = t, t += j->row_n[y];
    return t;
}

void hf_mesh(const HairField *f, const HfGrid *g, KlyJobSystem *jobs, HfMesh *out) {
    hf_mesh_free(out);
    uint32_t ncol = (uint32_t)(g->nx * g->ny), nn = ncol * (uint32_t)g->nz;
    DcCtx c = { f, g, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
    c.val = kly_alloc(sizeof(float) * nn);
    for (uint32_t i = 0; i < nn; ++i) c.val[i] = f->margin;
    kly_job_parallel_for(jobs, ncol, 16, dc_nodes, &c);
    /* the crossed edges, node by node (an edge is meshed when one of its
     * ends lies at keep_z or above: what lies deeper is under the skin) */
    int32_t *eidx = kly_alloc(sizeof(int32_t) * 3 * nn);
    U32Vec edges = { 0 };
    ScanJob sj = { &c, eidx, NULL, kly_alloc(sizeof(uint32_t) * (size_t)(g->ny ? g->ny : 1)),
                   kly_alloc(sizeof(uint32_t) * (size_t)(g->ny ? g->ny : 1)), NULL, NULL, false };
    kly_job_parallel_for(jobs, (uint32_t)g->ny, 4, scan_edges, &sj);
    kly_vec_resize(&edges, scan_total(&sj, g->ny));
    sj.edges = edges.data, sj.number = true;
    kly_job_parallel_for(jobs, (uint32_t)g->ny, 4, scan_edges, &sj);
    c.eidx = eidx;
    c.edge = edges.data;
    c.ep = kly_alloc(sizeof(KlyVec3) * (edges.len ? edges.len : 1));
    c.en = kly_alloc(sizeof(KlyVec3) * (edges.len ? edges.len : 1));
    kly_job_parallel_for(jobs, edges.len, 32, dc_edges, &c);
    /* a vertex in every cell (its four columns there) with a crossed edge */
    int32_t *cvert = kly_alloc(sizeof(int32_t) * nn);
    U32Vec vcell = { 0 };
    sj.cvert = cvert, sj.number = false;
    kly_job_parallel_for(jobs, (uint32_t)g->ny, 4, scan_cells, &sj);
    kly_vec_resize(&vcell, scan_total(&sj, g->ny));
    sj.vcell = vcell.data, sj.number = true;
    kly_job_parallel_for(jobs, (uint32_t)g->ny, 4, scan_cells, &sj);
    kly_free(sj.row_n);
    kly_free(sj.row_first);
    c.vcell = vcell.data;
    kly_vec_resize(&out->p, vcell.len);
    kly_vec_resize(&out->n, vcell.len);
    kly_vec_resize(&out->cell, vcell.len);
    c.vp = out->p.data, c.vn = out->n.data;
    kly_job_parallel_for(jobs, vcell.len, 32, dc_verts, &c);
    for (uint32_t v = 0; v < vcell.len; ++v) {
        uint32_t id = vcell.data[v];
        int z = (int)(id % (uint32_t)g->nz), col = (int)(id / (uint32_t)g->nz);
        out->cell.data[v] = (HfCell){ { (uint16_t)(col % g->nx), (uint16_t)(col / g->nx), (uint16_t)z } };
    }
    /* a quad for each crossed edge, from the four cells round it, split
     * along its shorter diagonal, facing up the field */
    for (uint32_t e = 0; e < edges.len; ++e) {
        uint32_t a = edges.data[e] >> 2, ax = edges.data[e] & 3u;
        int z = (int)(a % (uint32_t)g->nz), col = (int)(a / (uint32_t)g->nz), x = col % g->nx, y = col / g->nx;
        static const int ring[4][2] = { { -1, -1 }, { 0, -1 }, { 0, 0 }, { -1, 0 } };
        int32_t q[4];
        bool ok = true;
        for (int k = 0; k < 4 && ok; ++k) {
            int cx = x, cy = y, cz = z;
            if (ax == 0) cy += ring[k][0], cz += ring[k][1];
            else if (ax == 1) cz += ring[k][0], cx += ring[k][1];
            else cx += ring[k][0], cy += ring[k][1];
            if (cx < 0 || cy < 0 || cz < 0 || cx >= g->nx || cy >= g->ny || cz >= g->nz) {
                ok = false;
                break;
            }
            q[k] = cvert[node_id(g, cx, cy, cz)];
            ok = q[k] >= 0;
        }
        if (!ok) continue;
        const KlyVec3 *P = out->p.data;
        bool d02 = kly_v3_len2(kly_v3_sub(P[q[0]], P[q[2]])) <= kly_v3_len2(kly_v3_sub(P[q[1]], P[q[3]]));
        uint32_t t[6] = { (uint32_t)q[0], (uint32_t)q[1], (uint32_t)q[2], (uint32_t)q[0], (uint32_t)q[2], (uint32_t)q[3] };
        if (!d02) t[2] = (uint32_t)q[3], t[3] = (uint32_t)q[1], t[4] = (uint32_t)q[2], t[5] = (uint32_t)q[3];
        KlyVec3 nrm = c.en[e];
        for (int k = 0; k < 6; k += 3) {
            KlyVec3 fn = kly_v3_cross(kly_v3_sub(P[t[k + 1]], P[t[k]]), kly_v3_sub(P[t[k + 2]], P[t[k]]));
            if (kly_v3_len2(fn) < 1e-20f) continue;
            bool flip = kly_v3_dot(fn, nrm) < 0;
            kly_vec_push(&out->tri, t[k]);
            kly_vec_push(&out->tri, flip ? t[k + 2] : t[k + 1]);
            kly_vec_push(&out->tri, flip ? t[k + 1] : t[k + 2]);
        }
    }
    dc_lods(out, jobs);
    kly_free(cvert);
    kly_vec_free(&vcell);
    kly_free(c.ep);
    kly_free(c.en);
    kly_vec_free(&edges);
    kly_free(eidx);
    kly_free(c.val);
}
