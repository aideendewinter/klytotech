/* Sculpted stylized hair: the forms a style is made of.
 *
 * Stylized games and films don't build hair from strands or cards but
 * sculpt it: a few big, readable shapes, a mass over the skull made of
 * flowing locks with grooves between them, and locks that leave it
 * tapering to their tips. That is what is grown here from a style's hair
 * volume (HairVol, char_hair.c):
 *
 * - The mass: one continuous surface over the scalp, a height field along
 *   rays from inside the head (a disc of directions, azimuthal
 *   equidistant about a pole tilted back over the crown, so nothing is
 *   degenerate over the hair). Its lock ridges are streamlines of the
 *   style's growth field, evenly spaced as Jobard and Lefer space them
 *   ("Creating Evenly-Spaced Streamlines of Arbitrary Density", 1997):
 *   each line a lock from its root (the parting, the crown, or between
 *   two locks that diverge) to where it leaves the scalp or runs into its
 *   neighbours, which it tapers out under. Each ridge is a rounded dome
 *   across; their union (a smooth maximum) leaves a groove where two meet,
 *   so the mass reads as locks lying side by side, never as shingles. The
 *   mass tapers to the hairline (feathered by coverage) and parts at the
 *   parting. Coily hair's mass is a cloud of rounded clumps instead.
 * - Free locks: sweeps with a flattened, lens-shaped section (width,
 *   thickness and taper along their length) where the ridges leave the
 *   scalp: tips over the forehead, the sideburns and the nape, lifted
 *   ends among the others, and long hair's hanging locks.
 *
 * Every vertex carries the hair shader's data in its colour (occlusion:
 * the grooves and the locks' undersides dark; a painted value: each lock
 * its own tone, a few long strokes along it, the roots darker; the
 * highlight's shift, per lock, so the band across the crown breaks up)
 * and the strands' direction for its tangent. */
#include "character_internal.h"

#include <math.h>

#include "kly/job.h"

static float shash(uint32_t h, uint32_t k) { return cm_hash_f(cm_hash_u32(h * 0x2545f491u + k * 0x9e3779b9u + 7u)); }

/* ---- locks ---- */

/* The section's corners round the lock: cos, sin and the lens's height
 * (a full dome on top, a shallower one under it, fuller than an ellipse:
 * no plank's edges). */
static void lock_section(float *c, float *s, float *fs) {
    for (int k = 0; k < SCULPT_SIDES; ++k) {
        float th = 6.2831853f * (float)k / (float)SCULPT_SIDES;
        c[k] = cm_cos(th), s[k] = cm_sin(th);
        fs[k] = s[k] < 0 ? -cm_pow(-s[k], 0.75f) : cm_pow(s[k], 0.75f);
    }
}

/* A lock's vertices' positions (sculpt_lock_verts of them, in
 * sculpt_lock_mesh's order) and each ring's direction along it (T, n). */
static void lock_points(const SculptLock *l, KlyVec3 *out, KlyVec3 *T_out) {
    const int S = SCULPT_SIDES, n = l->n;
    float cs[SCULPT_SIDES], sn[SCULPT_SIDES], fs[SCULPT_SIDES];
    lock_section(cs, sn, fs);
    KlyVec3 prev_side = kly_v3(0, 0, 0);
    KlyVec3 T0 = kly_v3(0, -1, 0), Tn = T0;
    for (int i = 0; i < n; ++i) {
        KlyVec3 T = kly_v3_sub(l->P[i + 1 < n ? i + 1 : i], l->P[i ? i - 1 : 0]);
        T = kly_v3_len2(T) > 1e-14f ? kly_v3_norm(T) : (i ? Tn : kly_v3(0, -1, 0));
        if (!i) T0 = T;
        Tn = T;
        if (T_out) T_out[i] = T;
        KlyVec3 up = kly_v3_sub(l->U[i], kly_v3_scale(T, kly_v3_dot(l->U[i], T)));
        up = kly_v3_len2(up) > 1e-12f ? kly_v3_norm(up) : cm_perp(T);
        KlyVec3 side = kly_v3_norm(kly_v3_cross(up, T));
        if (i && kly_v3_dot(side, prev_side) < 0) side = kly_v3_neg(side), up = kly_v3_neg(up);
        prev_side = side;
        float t = n > 1 ? (float)i / (float)(n - 1) : 0.0f;
        float tw = l->twist * t, ct = cm_cos(tw), st = cm_sin(tw);
        KlyVec3 sx = kly_v3_add(kly_v3_scale(side, ct), kly_v3_scale(up, st));
        KlyVec3 sy = kly_v3_sub(kly_v3_scale(up, ct), kly_v3_scale(side, st));
        for (int k = 0; k < S; ++k) {
            float x = cs[k] * l->hw[i], y = fs[k] * l->ht[i] * (sn[k] < 0 ? l->flat : 1.0f);
            out[i * S + k] = kly_v3_add(l->P[i], kly_v3_add(kly_v3_scale(sx, x), kly_v3_scale(sy, y)));
        }
    }
    /* the root closed inside the mass, the tip drawn to a point */
    float tl = n > 1 ? fminf(l->hw[n - 1], l->ht[n - 1]) * 1.5f : 0.0f;
    out[n * S] = kly_v3_sub(l->P[0], kly_v3_scale(T0, 0.3f * l->ht[0]));
    out[n * S + 1] = kly_v3_add(l->P[n - 1], kly_v3_scale(Tn, tl));
}

void sculpt_lock_points(const SculptLock *l, KlyVec3 *out) { lock_points(l, out, NULL); }

void sculpt_lock_mesh(CharPart *out, const SculptLock *l) {
    const int S = SCULPT_SIDES, n = l->n;
    uint32_t first = out->p.len;
    float phase = 6.2831853f * shash(l->seed, 1);
    KlyVec3 pts[SCULPT_PTS * SCULPT_SIDES + 2], Ts[SCULPT_PTS];
    lock_points(l, pts, Ts);
    float cs[SCULPT_SIDES], sn[SCULPT_SIDES], fs[SCULPT_SIDES];
    lock_section(cs, sn, fs);
    KlyVec3 T0 = n ? Ts[0] : kly_v3(0, -1, 0), Tn = n ? Ts[n - 1] : T0;
    for (int i = 0; i < n; ++i) {
        KlyVec3 T = Ts[i];
        float t = n > 1 ? (float)i / (float)(n - 1) : 0.0f;
        for (int k = 0; k < S; ++k) {
            float th = 6.2831853f * (float)k / (float)S, s = sn[k];
            KlyVec3 p = pts[i * S + k];
            float u = 1.0f - fabsf(2.0f * (float)k / (float)S - 1.0f);
            part_vertex(out, p, kly_v2(u, t), 0);
            /* a few long strokes along it (three value bands round the
             * section), darker roots and underside, lighter tips */
            float v = l->value + 0.16f * cm_cos(3.0f * th + phase) - 0.18f * (1.0f - cm_smoothstep(0.0f, 0.3f, t)) +
                      0.10f * cm_smoothstep(0.6f, 1.0f, t) - (s < 0 ? 0.12f * -s : 0.0f);
            float ao = l->ao[i] * (s < 0 ? 1.0f + 0.35f * s : 1.0f);
            kly_vec_push(&out->col, kly_v4(cm_saturate(ao), cm_saturate(0.5f + 0.5f * v), cm_saturate(0.5f + 0.5f * l->shift), 1));
            kly_vec_push(&out->dir, T);
        }
    }
    /* the root closed inside the mass, the tip drawn to a point */
    uint32_t root = part_vertex(out, pts[n * S], kly_v2(0.5f, 0), 0);
    kly_vec_push(&out->col, kly_v4(l->ao[0] * 0.6f, 0.3f, cm_saturate(0.5f + 0.5f * l->shift), 1));
    kly_vec_push(&out->dir, T0);
    uint32_t tip = part_vertex(out, pts[n * S + 1], kly_v2(0.5f, 1), 0);
    kly_vec_push(&out->col, kly_v4(l->ao[n - 1], cm_saturate(0.5f + 0.5f * (l->value + 0.1f)), cm_saturate(0.5f + 0.5f * l->shift), 1));
    kly_vec_push(&out->dir, Tn);
    /* winding: outward (checked on the first band of quads) */
    bool flip = false;
    if (n > 1) {
        KlyVec3 a = out->p.data[first], b = out->p.data[first + (uint32_t)S], c = out->p.data[first + (uint32_t)S + 1];
        KlyVec3 fn = kly_v3_cross(kly_v3_sub(b, a), kly_v3_sub(c, a));
        KlyVec3 mid = kly_v3_scale(kly_v3_add(kly_v3_add(a, b), c), 1.0f / 3.0f);
        KlyVec3 ctr = kly_v3_scale(kly_v3_add(l->P[0], l->P[1]), 0.5f);
        flip = kly_v3_dot(fn, kly_v3_sub(mid, ctr)) < 0;
    }
#define TRI_(a_, b_, c_) (flip ? part_tri(out, (a_), (c_), (b_)) : part_tri(out, (a_), (b_), (c_)))
    for (int i = 0; i + 1 < n; ++i)
        for (int k = 0; k < S; ++k) {
            uint32_t a = first + (uint32_t)(i * S + k), b = first + (uint32_t)((i + 1) * S + k);
            uint32_t c = first + (uint32_t)((i + 1) * S + (k + 1) % S), d = first + (uint32_t)(i * S + (k + 1) % S);
            TRI_(a, b, c);
            TRI_(a, c, d);
        }
    for (int k = 0; k < S; ++k) {
        uint32_t a = first + (uint32_t)k, d = first + (uint32_t)((k + 1) % S);
        TRI_(root, a, d);
        uint32_t e = first + (uint32_t)((n - 1) * S + k), f = first + (uint32_t)((n - 1) * S + (k + 1) % S);
        TRI_(e, tip, f);
    }
#undef TRI_
    /* levels of detail over the same vertices: every second side, and
     * every second ring (level 1) or fourth (level 2), the last kept */
    for (int lv = 0; lv < 2; ++lv) {
        U32Vec *t = &out->tri_lod[lv];
        int step = lv ? 4 : 2;
#define LTRI_(a_, b_, c_)                                                                                                                  \
    do {                                                                                                                                   \
        kly_vec_push(t, (a_));                                                                                                             \
        kly_vec_push(t, flip ? (c_) : (b_));                                                                                               \
        kly_vec_push(t, flip ? (b_) : (c_));                                                                                               \
    } while (0)
        for (int i = 0; i + 1 < n;) {
            int j = KLY_MIN(i + step, n - 1);
            for (int k = 0; k < S; k += 2) {
                uint32_t a = first + (uint32_t)(i * S + k), b = first + (uint32_t)(j * S + k);
                uint32_t c = first + (uint32_t)(j * S + (k + 2) % S), d = first + (uint32_t)(i * S + (k + 2) % S);
                LTRI_(a, b, c);
                LTRI_(a, c, d);
            }
            i = j;
        }
        for (int k = 0; k < S; k += 2) {
            uint32_t a = first + (uint32_t)k, d = first + (uint32_t)((k + 2) % S);
            LTRI_(root, a, d);
            uint32_t e = first + (uint32_t)((n - 1) * S + k), f = first + (uint32_t)((n - 1) * S + (k + 2) % S);
            LTRI_(e, tip, f);
        }
#undef LTRI_
    }
}

/* ---- a grid surface's levels of detail ---- */

static bool lod_block_full(const uint8_t *cell, int nx, int x, int y, int size) {
    for (int cy = y; cy < y + size; ++cy)
        for (int cx = x; cx < x + size; ++cx)
            if (!cell[cy * nx + cx]) return false;
    return true;
}

static void lod_quad(CharPart *out, U32Vec *t, uint32_t first, const int32_t *idx, const KlyVec3 *outw, int nx, int x0, int y0, int x1, int y1) {
    int n4[4] = { y0 * nx + x0, y0 * nx + x1, y1 * nx + x1, y1 * nx + x0 };
    uint32_t c[4];
    for (int k = 0; k < 4; ++k) c[k] = first + (uint32_t)idx[n4[k]];
    const KlyVec3 *P = out->p.data;
    bool d02 = kly_v3_len2(kly_v3_sub(P[c[0]], P[c[2]])) <= kly_v3_len2(kly_v3_sub(P[c[1]], P[c[3]]));
    uint32_t tr[6] = { c[0], c[1], c[2], c[0], c[2], c[3] };
    if (!d02) tr[0] = c[0], tr[1] = c[1], tr[2] = c[3], tr[3] = c[1], tr[4] = c[2], tr[5] = c[3];
    for (int k = 0; k < 6; k += 3) {
        KlyVec3 fn = kly_v3_cross(kly_v3_sub(P[tr[k + 1]], P[tr[k]]), kly_v3_sub(P[tr[k + 2]], P[tr[k]]));
        bool flip = kly_v3_dot(fn, outw[n4[0]]) < 0;
        kly_vec_push(t, tr[k]);
        kly_vec_push(t, flip ? tr[k + 2] : tr[k + 1]);
        kly_vec_push(t, flip ? tr[k + 1] : tr[k + 2]);
    }
}

/* Which block each cell is drawn in at a level (the block's size, 0 for
 * a cell not drawn): full aligned blocks of `size` as one, the others
 * split in four down to the cells. */
static void lod_sizes(const uint8_t *cell, int nx, int ny, int x, int y, int size, uint8_t *bs) {
    if (x >= nx - 1 || y >= ny - 1) return;
    if (size == 1) {
        bs[y * nx + x] = cell[y * nx + x] ? 1 : 0;
        return;
    }
    if (x + size <= nx - 1 && y + size <= ny - 1 && lod_block_full(cell, nx, x, y, size)) {
        for (int cy = y; cy < y + size; ++cy)
            for (int cx = x; cx < x + size; ++cx) bs[cy * nx + cx] = (uint8_t)size;
        return;
    }
    int h = size / 2;
    for (int k = 0; k < 4; ++k) lod_sizes(cell, nx, ny, x + (k & 1) * h, y + (k >> 1) * h, h, bs);
}

/* The size of the block cell (x, y) is drawn in (0: none or off the grid). */
static int lod_size_at(const uint8_t *bs, int nx, int ny, int x, int y) {
    if (x < 0 || y < 0 || x >= nx - 1 || y >= ny - 1) return 0;
    return bs[y * nx + x];
}

/* A block drawn whole: one quad, unless a neighbour across one of its
 * sides is drawn finer, whose nodes along that side the block then takes
 * too (a fan from its middle node), so the two meet without a T-junction
 * (a crack). */
static void lod_emit(CharPart *out, U32Vec *t, uint32_t first, const int32_t *idx, const uint8_t *bs, const KlyVec3 *outw, int nx, int ny,
                     int x, int y, int size) {
    /* the perimeter, counter-clockwise in the grid: (x, y) -> (x+s, y) -> (x+s, y+s) -> (x, y+s) */
    int px[64], py[64], np = 0;
    bool extra = false;
    for (int side = 0; side < 4; ++side)
        for (int k = 0; k < size; ++k) {
            int ax, ay, ox, oy; /* the node, the cell outside the step from it */
            if (side == 0) ax = x + k, ay = y, ox = x + k, oy = y - 1;
            else if (side == 1) ax = x + size, ay = y + k, ox = x + size, oy = y + k;
            else if (side == 2) ax = x + size - k, ay = y + size, ox = x + size - k - 1, oy = y + size;
            else ax = x, ay = y + size - k, ox = x - 1, oy = y + size - k - 1;
            bool keep = k == 0;
            if (!keep) {
                /* a corner of the neighbouring block on either side of the node */
                int ox0 = ox, oy0 = oy, ox1 = ox, oy1 = oy;
                if (side == 0) ox0 = ox - 1;
                else if (side == 1) oy0 = oy - 1;
                else if (side == 2) ox0 = ox + 1;
                else oy0 = oy + 1;
                int s0 = lod_size_at(bs, nx, ny, ox0, oy0), s1 = lod_size_at(bs, nx, ny, ox1, oy1);
                int along = side == 0 || side == 2 ? ax : ay;
                keep = (s0 > 0 && s0 < size && along % s0 == 0) || (s1 > 0 && s1 < size && along % s1 == 0);
            }
            if (keep) {
                px[np] = ax, py[np] = ay, np++;
                if (k) extra = true;
            }
        }
    if (!extra) {
        lod_quad(out, t, first, idx, outw, nx, x, y, x + size, y + size);
        return;
    }
    const KlyVec3 *P = out->p.data;
    int mid = (y + size / 2) * nx + (x + size / 2);
    uint32_t c = first + (uint32_t)idx[mid];
    /* (the fan's facing from its first triangle against the block's outward direction) */
    uint32_t a0 = first + (uint32_t)idx[py[0] * nx + px[0]], b0 = first + (uint32_t)idx[py[1] * nx + px[1]];
    KlyVec3 fn = kly_v3_cross(kly_v3_sub(P[a0], P[c]), kly_v3_sub(P[b0], P[c]));
    bool flip = kly_v3_dot(fn, outw[mid]) < 0;
    for (int i = 0; i < np; ++i) {
        int j = (i + 1) % np;
        uint32_t a = first + (uint32_t)idx[py[i] * nx + px[i]], b = first + (uint32_t)idx[py[j] * nx + px[j]];
        kly_vec_push(t, c);
        kly_vec_push(t, flip ? b : a);
        kly_vec_push(t, flip ? a : b);
    }
}

/* A grid surface's coarser triangles (out->tri_lod): its full blocks of
 * cells as single quads (2 by 2 at level 1, 4 by 4 at level 2, the edges'
 * partial blocks finer, down to the cells; a block next to finer ones
 * takes their nodes along its side, so no T-junctions crack the
 * surface), over the same vertices (idx: each node's vertex from
 * `first`, cell: the cells drawn, outw: each node's outward direction). */
void grid_lod_tris(CharPart *out, uint32_t first, const int32_t *idx, const uint8_t *cell, const KlyVec3 *outw, int nx, int ny) {
    uint8_t *bs = kly_calloc((size_t)nx * ny, 1);
    for (int l = 0; l < 2; ++l) {
        int size = l ? 4 : 2;
        memset(bs, 0, (size_t)nx * ny);
        for (int y = 0; y < ny - 1; y += size)
            for (int x = 0; x < nx - 1; x += size) lod_sizes(cell, nx, ny, x, y, size, bs);
        /* each block once, from its first cell */
        for (int y = 0; y < ny - 1; ++y)
            for (int x = 0; x < nx - 1; ++x) {
                int s = bs[y * nx + x];
                if (!s || x % s || y % s) continue;
                if (s == 1) lod_quad(out, &out->tri_lod[l], first, idx, outw, nx, x, y, x + 1, y + 1);
                else lod_emit(out, &out->tri_lod[l], first, idx, bs, outw, nx, ny, x, y, s);
            }
    }
    kly_free(bs);
}

/* ---- the scalp: rays from inside the head over a disc of directions ---- */

#define SG_C 33 /* rays across the disc */

typedef struct ScalpGrid {
    const CharBody *bd;
    const HairVol *v;
    KlyVec3 o, c0, e1, e2; /* the rays' origin; the disc's pole and axes */
    float psi;              /* the disc's radius (radians from the pole) */
    float r[SG_C * SG_C];   /* the scalp's distance along each ray, 0: none */
} ScalpGrid;

static KlyVec3 sg_dir(const ScalpGrid *g, float x, float y) {
    float psi = sqrtf(x * x + y * y);
    if (psi < 1e-6f) return g->c0;
    float s = cm_sin(psi) / psi;
    return kly_v3_norm(kly_v3_add(kly_v3_scale(g->c0, cm_cos(psi)), kly_v3_add(kly_v3_scale(g->e1, x * s), kly_v3_scale(g->e2, y * s))));
}

static void sg_param(const ScalpGrid *g, KlyVec3 p, float *x, float *y) {
    KlyVec3 d = kly_v3_norm(kly_v3_sub(p, g->o));
    float psi = cm_acos(cm_clamp(kly_v3_dot(d, g->c0), -1.0f, 1.0f));
    float a = kly_v3_dot(d, g->e1), b = kly_v3_dot(d, g->e2), l = sqrtf(a * a + b * b);
    if (l < 1e-7f) {
        *x = *y = 0;
        return;
    }
    *x = a / l * psi, *y = b / l * psi;
}

typedef struct RayJob {
    ScalpGrid *g;
} RayJob;

static void ray_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    ScalpGrid *g = ((RayJob *)ctx)->g;
    float span = g->psi * 1.06f;
    for (uint32_t i = begin; i < end; ++i) {
        int cx = (int)(i % SG_C), cy = (int)(i / SG_C);
        float x = -span + 2.0f * span * (float)cx / (float)(SG_C - 1), y = -span + 2.0f * span * (float)cy / (float)(SG_C - 1);
        g->r[i] = 0;
        if (sqrtf(x * x + y * y) > span * 1.42f) continue;
        KlyVec3 d = sg_dir(g, x, y), p;
        if (!hair_fast_ray(g->bd, g->o, d, GB(G_HEAD), 0.3f, &p)) continue;
        /* over the head's mesh, not the field */
        g->r[i] = kly_v3_dist(p, g->o) + hair_vol_bias_at(g->v, p);
    }
}

static void sg_build(ScalpGrid *g, const HairVol *v, const CharBase *b, KlyJobSystem *jobs) {
    g->bd = v->bd;
    g->v = v;
    g->o = kly_v3(v->hc.x, v->hc.y - 0.01f, v->hc.z - 0.01f);
    /* the pole tilted back over the crown: the hair's middle */
    g->c0 = kly_v3_norm(kly_v3(0, 0.87f, -0.50f));
    g->e1 = kly_v3(1, 0, 0);
    g->e2 = kly_v3_norm(kly_v3_cross(g->c0, g->e1));
    g->psi = 1.95f;
    RayJob j = { g };
    kly_job_parallel_for(jobs, SG_C * SG_C, 32, ray_chunk, &j);
    /* never under the head's mesh: each ray at least as far out as the
     * template's head vertices around it (the cap, on the mesh, stays
     * under the mass) */
    float *rm = kly_calloc(SG_C * SG_C, sizeof(float));
    float span = g->psi * 1.06f;
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (b->ftag[f].part != G_HEAD || (b->ftag[f].flags & FL_ANALYTIC)) continue;
        for (int k = 0; k < 4; ++k) {
            KlyVec3 p = b->v0[b->quads[4 * f + k]];
            if (p.y < char_hairline(v->bd, p) - 0.012f) continue; /* the scalp's, not the brow's */
            float x, y;
            sg_param(g, p, &x, &y);
            int cx = (int)floorf((x + span) / (2.0f * span) * (float)(SG_C - 1) + 0.5f);
            int cy = (int)floorf((y + span) / (2.0f * span) * (float)(SG_C - 1) + 0.5f);
            if (cx < 0 || cy < 0 || cx >= SG_C || cy >= SG_C) continue;
            float r = kly_v3_dist(p, g->o);
            if (r > rm[cy * SG_C + cx]) rm[cy * SG_C + cx] = r;
        }
    }
    for (int i = 0; i < SG_C * SG_C; ++i)
        if (g->r[i] > 0 && rm[i] > g->r[i]) g->r[i] = rm[i];
    kly_free(rm);
}

/* The scalp at disc point (x, y): false where no ray found it. */
static bool sg_scalp(const ScalpGrid *g, float x, float y, KlyVec3 *s, KlyVec3 *d) {
    float span = g->psi * 1.06f;
    float fx = (x + span) / (2.0f * span) * (float)(SG_C - 1), fy = (y + span) / (2.0f * span) * (float)(SG_C - 1);
    int ix = (int)floorf(fx), iy = (int)floorf(fy);
    if (ix < 0 || iy < 0 || ix >= SG_C - 1 || iy >= SG_C - 1) return false;
    float tx = fx - (float)ix, ty = fy - (float)iy;
    const float *r = g->r;
    float r00 = r[iy * SG_C + ix], r10 = r[iy * SG_C + ix + 1], r01 = r[(iy + 1) * SG_C + ix], r11 = r[(iy + 1) * SG_C + ix + 1];
    if (!(r00 > 0 && r10 > 0 && r01 > 0 && r11 > 0)) return false;
    float rr = cm_lerp(cm_lerp(r00, r10, tx), cm_lerp(r01, r11, tx), ty);
    *d = sg_dir(g, x, y);
    *s = kly_v3_add(g->o, kly_v3_scale(*d, rr));
    return true;
}

/* p (near the scalp) moved onto it along its ray. */
static bool sg_onto(const ScalpGrid *g, KlyVec3 p, KlyVec3 *s, KlyVec3 *d) {
    float x, y;
    sg_param(g, p, &x, &y);
    return sg_scalp(g, x, y, s, d);
}

/* ---- a style's shapes ---- */

typedef struct SculptSpec {
    float dsep;       /* the ridges' spacing (a lock's width) */
    float wfac, hfac; /* a ridge's half width (of dsep); its height (of its half width) */
    float base;       /* the mass under the ridges on top (metres) */
    float side;       /* ... over the sides and back (of base) */
    float band;       /* the mass's taper above the hairline */
    float part_gap;   /* the parting's valley half width (0: none) */
    float max_len;    /* the longest ridge */
    float tip_len;    /* free tips past the hairline (0: none) */
    float tip_gravity, tip_lift;
    float lift_prob;  /* ridges ending among the others: chance of a lifted end */
    bool hang;        /* the hair leaves the scalp at the fall line and hangs (long) */
    float hang_len;   /* the hanging locks' length */
    bool bumps;       /* coily: a cloud of rounded clumps instead of ridges */
    float bump_r;     /* the clumps' radius */
    float lift0;      /* the mass's least height over the scalp */
    int grid;         /* the mass's vertices across the disc */
    float ext;        /* the mass reaches this far past the hairline (a cloud coming round onto the forehead) */
    float dome_pow;   /* a ridge's section: lower is flatter on top, broader */
    float min_len;    /* the shortest ridge kept */
    bool no_whorl;    /* no mound at the crown (the locks' roots cover it) */
    bool sink;        /* a ridge running under its neighbour sinks into the mass (rather than narrowing) */
    int smooth;       /* the sculptor's soft passes over the mass */
    float fringe_len; /* locks over the forehead (0: none) */
    bool ringlets;    /* curly: helical locks hanging from the mass */
    bool full_root;   /* locks full width from their roots (overlapping at the crown, no gap there) */
} SculptSpec;

static bool sculpt_spec(const HairVol *v, SculptSpec *sp) {
    memset(sp, 0, sizeof *sp);
    float clump = 0.8f + 0.4f * v->clump, vol = v->volume, len = v->length;
    sp->wfac = 0.62f, sp->side = 0.6f, sp->max_len = 0.30f, sp->lift0 = 0.0028f, sp->tip_gravity = 0.25f, sp->grid = 68;
    sp->dome_pow = 0.7f, sp->min_len = 0.03f, sp->smooth = 2;
    switch (v->style) {
    case KLY_CHAR_HAIR_SHORT:
        /* a cut: a few broad locks swept from the parting and the crown,
         * fuller on top, close at the sides and the nape; tips only at the
         * fringe, the sideburns and a few at the nape */
        sp->dsep = 0.052f * clump, sp->wfac = 0.74f, sp->hfac = 0.17f, sp->band = 0.010f;
        sp->base = (0.004f + 0.008f * vol) * (1.0f + 0.3f * v->top), sp->side = 0.5f - 0.2f * v->top;
        sp->part_gap = 0.0025f, sp->tip_len = 0.008f + 0.008f * len, sp->tip_gravity = 0.5f, sp->tip_lift = 0.05f;
        sp->dome_pow = 0.45f, sp->min_len = 0.06f, sp->no_whorl = true, sp->sink = true, sp->smooth = 4, sp->full_root = true;
        sp->fringe_len = (0.008f + 0.034f * v->fringe) * (1.0f + 0.5f * v->front) * (0.7f + 0.6f * len);
        return true;
    case KLY_CHAR_HAIR_LONG:
        sp->dsep = 0.032f * clump, sp->hfac = 0.26f, sp->base = (0.005f + 0.009f * vol) * (1.0f + 0.3f * v->top), sp->band = 0.012f;
        sp->side = 0.9f - 0.2f * v->top;
        sp->part_gap = 0.003f, sp->tip_gravity = 0.6f, sp->tip_lift = 0.05f, sp->sink = true;
        sp->hang = true, sp->hang_len = 0.06f + 0.40f * len;
        sp->fringe_len = v->fringe > 0.45f ? (0.02f + 0.06f * v->fringe) * (1.0f + 0.4f * v->front) : 0.0f;
        return true;
    case KLY_CHAR_HAIR_CURLY:
        /* a rounded mass of big soft clumps close round the head, and
         * ringlets (char_sculpt's helices) hanging from its lower half */
        sp->bumps = true, sp->bump_r = (0.013f + 0.008f * v->clump), sp->ringlets = true;
        sp->base = (0.011f + 0.020f * vol) * (0.8f + 0.4f * len), sp->side = 0.8f, sp->band = 0.02f, sp->grid = 68;
        return true;
    case KLY_CHAR_HAIR_COILY: {
        /* a cloud round the head, its size the length shrunk by the
         * shrinkage; its clumps medium and rounded */
        float size = 0.7f + 0.6f * len * (1.0f - 0.5f * v->shrinkage);
        sp->bumps = true, sp->bump_r = (0.010f + 0.009f * v->clump) * (0.85f + 0.3f * size);
        sp->base = (0.022f + 0.040f * vol) * size, sp->side = 0.78f, sp->band = 0.034f, sp->grid = 96, sp->ext = 0.006f;
        return true;
    }
    case KLY_CHAR_HAIR_PONYTAIL:
    case KLY_CHAR_HAIR_BUN:
    case KLY_CHAR_HAIR_BRAIDS:
    case KLY_CHAR_HAIR_PUFFS:
        /* sleek, pulled to the ties */
        sp->dsep = 0.026f * clump, sp->hfac = 0.20f, sp->base = 0.0018f + 0.0012f * vol, sp->band = 0.008f, sp->side = 0.9f;
        sp->part_gap = v->style == KLY_CHAR_HAIR_BRAIDS ? 0.003f : 0.0f, sp->tip_lift = 0.05f;
        return true;
    default: return false; /* cornrows, box braids, locs, twists, knots: the cap and their own forms */
    }
}

/* ---- ridges: evenly spaced streamlines of the growth field ---- */

#define RIDGE_PTS 96
#define RIDGE_STEP 0.0035f
enum { END_TIP, END_EXIT, END_NEAR };

typedef struct Ridge {
    int n;
    KlyVec3 P[RIDGE_PTS], T[RIDGE_PTS]; /* scalp points (root first); unit direction */
    float s[RIDGE_PTS], w[RIDGE_PTS], h[RIDGE_PTS];
    KlyVec3 lo, hi; /* bounds, grown by the widest */
    float value, shift;
    uint32_t seed;
    uint8_t end;
} Ridge;
typedef KlyVec(Ridge) RidgeVec;

/* A uniform hash grid of the ridges' samples. */
typedef struct SampleGrid {
    KlyVec3 lo;
    float cell;
    int n;
    int32_t *head;
    KlyVec(int32_t) next;
    KlyVec(KlyVec3) p;
    KlyVec(int32_t) line;
} SampleGrid;

static int sgrid_cell(const SampleGrid *g, KlyVec3 p, int *c) {
    c[0] = (int)floorf((p.x - g->lo.x) / g->cell), c[1] = (int)floorf((p.y - g->lo.y) / g->cell),
    c[2] = (int)floorf((p.z - g->lo.z) / g->cell);
    for (int k = 0; k < 3; ++k) c[k] = c[k] < 0 ? 0 : c[k] >= g->n ? g->n - 1 : c[k];
    return (c[2] * g->n + c[1]) * g->n + c[0];
}

static void sgrid_add(SampleGrid *g, KlyVec3 p, int32_t line) {
    int c[3], i = sgrid_cell(g, p, c);
    kly_vec_push(&g->p, p);
    kly_vec_push(&g->line, line);
    kly_vec_push(&g->next, g->head[i]);
    g->head[i] = (int32_t)g->p.len - 1;
}

/* Whether a sample of another line than `own` is within r of p (r < cell). */
static bool sgrid_near(const SampleGrid *g, KlyVec3 p, float r, int32_t own) {
    int c[3];
    sgrid_cell(g, p, c);
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                int x = c[0] + dx, y = c[1] + dy, z = c[2] + dz;
                if (x < 0 || y < 0 || z < 0 || x >= g->n || y >= g->n || z >= g->n) continue;
                for (int32_t k = g->head[(z * g->n + y) * g->n + x]; k >= 0; k = g->next.data[k])
                    if (g->line.data[k] != own && kly_v3_len2(kly_v3_sub(g->p.data[k], p)) < r * r) return true;
            }
    return false;
}

typedef struct Tracer {
    const ScalpGrid *g;
    const HairVol *v;
    const SculptSpec *sp;
    SampleGrid sg;
} Tracer;

/* How far p (on the scalp) is inside where the hair grows (metres, < 0 out). */
static float inside_hair(const HairVol *v, KlyVec3 p) {
    float e = p.y - hair_vol_hairline(v, p);
    for (int s = 0; s < 2; ++s) e = fminf(e, kly_v3_dist(p, v->bd->land[s ? L_EAR_R : L_EAR_L]) - 0.030f);
    return e;
}

static bool field_at(const Tracer *t, KlyVec3 p, KlyVec3 *s, KlyVec3 *g) {
    KlyVec3 d;
    if (!sg_onto(t->g, p, s, &d)) return false;
    *g = hair_vol_growth(t->v, *s, d);
    return true;
}

/* One direction of a streamline from p (sgn -1: upstream): its points
 * (not p), how it ended. */
static int trace(const Tracer *t, KlyVec3 p, float sgn, KlyVec3 *out, int cap, uint8_t *end) {
    KlyVec3 s, g, prev = kly_v3(0, 0, 0);
    int n = 0;
    *end = END_TIP;
    float dtest = 0.5f * t->sp->dsep;
    if (!field_at(t, p, &s, &g)) return 0;
    prev = kly_v3_scale(g, sgn);
    while (n < cap) {
        KlyVec3 g1, s1, g2, s2;
        if (!field_at(t, p, &s1, &g1)) break;
        g1 = kly_v3_scale(g1, sgn);
        if (kly_v3_dot(g1, prev) < 0.3f) break; /* the field turns round: a parting, the crown */
        if (!field_at(t, kly_v3_add(p, kly_v3_scale(g1, 0.5f * RIDGE_STEP)), &s2, &g2)) break;
        g2 = kly_v3_scale(g2, sgn);
        KlyVec3 q, gq;
        if (!field_at(t, kly_v3_add(p, kly_v3_scale(g2, RIDGE_STEP)), &q, &gq)) break;
        if (inside_hair(t->v, q) < 0) {
            *end = END_EXIT;
            break;
        }
        if (t->sp->hang && sgn > 0 && q.y < t->v->hc.y - 0.035f && n > 2) {
            *end = END_EXIT; /* long hair leaves the scalp here */
            out[n++] = q;
            break;
        }
        if (sgrid_near(&t->sg, q, dtest, -1)) {
            *end = END_NEAR; /* runs into another lock (under it) */
            break;
        }
        out[n++] = q;
        prev = g2;
        p = q;
    }
    return n;
}

/* Traces the line through seed and keeps it as a ridge when long enough. */
static bool add_line(Tracer *t, RidgeVec *rs, KlyVec3 seed) {
    KlyVec3 s, g;
    if (!field_at(t, seed, &s, &g) || inside_hair(t->v, s) < 0.002f) return false;
    if (sgrid_near(&t->sg, s, 0.95f * t->sp->dsep, -1)) return false;
    enum { HALF = RIDGE_PTS / 2 + 8 };
    KlyVec3 up[HALF], dn[RIDGE_PTS];
    uint8_t e_up, e_dn;
    int max = (int)(t->sp->max_len / RIDGE_STEP);
    int nu = trace(t, s, -1.0f, up, KLY_MIN(HALF, max / 2), &e_up);
    int nd = trace(t, s, 1.0f, dn, RIDGE_PTS - 1 - nu, &e_dn);
    int n = nu + 1 + nd;
    if ((float)n * RIDGE_STEP < t->sp->min_len) return false;
    Ridge r;
    memset(&r, 0, sizeof r);
    r.n = n;
    for (int i = 0; i < nu; ++i) r.P[i] = up[nu - 1 - i];
    r.P[nu] = s;
    for (int i = 0; i < nd; ++i) r.P[nu + 1 + i] = dn[i];
    r.end = e_dn == END_NEAR ? END_TIP : e_dn;
    r.seed = cm_hash_u32((uint32_t)rs->len * 2654435761u + 0x5eedu);
    r.value = (shash(r.seed, 2) - 0.5f) * 0.16f;
    r.shift = (shash(r.seed, 3) - 0.5f) * 0.6f;
    float L = 0;
    for (int i = 0; i < n; ++i) {
        if (i) L += kly_v3_dist(r.P[i], r.P[i - 1]);
        r.s[i] = L;
        KlyVec3 T = kly_v3_sub(r.P[i + 1 < n ? i + 1 : i], r.P[i ? i - 1 : 0]);
        r.T[i] = kly_v3_len2(T) > 1e-14f ? kly_v3_norm(T) : kly_v3(0, -1, 0);
    }
    float W = t->sp->wfac * t->sp->dsep * (0.88f + 0.24f * shash(r.seed, 4)), H = t->sp->hfac * W;
    /* a lock rising from between two others (its line stopped upstream
     * by them) comes up out of the mass gently */
    bool emerges = e_up == END_NEAR;
    float root = fminf(emerges ? 0.045f : 0.022f, 0.4f * L), tipl = fminf(0.028f, 0.45f * L);
    r.lo = kly_v3(1e9f, 1e9f, 1e9f), r.hi = kly_v3(-1e9f, -1e9f, -1e9f);
    for (int i = 0; i < n; ++i) {
        float tr = t->sp->full_root && !emerges ? 1.0f : cm_smoothstep(0.0f, root, r.s[i]);
        float w = W * ((emerges ? 0.3f : 0.55f) + (emerges ? 0.7f : 0.45f) * tr), h = H * ((emerges ? 0.15f : 0.55f) + (emerges ? 0.85f : 0.45f) * tr);
        if (r.end == END_TIP) {
            float tt = cm_smoothstep(0.0f, tipl, L - r.s[i]);
            /* (sinking: it runs on under its neighbour, no pinched end) */
            if (t->sp->sink) w *= 0.75f + 0.25f * tt, h *= tt;
            else w *= 0.35f + 0.65f * tt, h *= 0.35f + 0.65f * tt;
        }
        r.w[i] = w, r.h[i] = h;
        r.lo = kly_v3(fminf(r.lo.x, r.P[i].x), fminf(r.lo.y, r.P[i].y), fminf(r.lo.z, r.P[i].z));
        r.hi = kly_v3(fmaxf(r.hi.x, r.P[i].x), fmaxf(r.hi.y, r.P[i].y), fmaxf(r.hi.z, r.P[i].z));
    }
    r.lo = kly_v3_sub(r.lo, kly_v3(W, W, W)), r.hi = kly_v3_add(r.hi, kly_v3(W, W, W));
    int32_t id = (int32_t)rs->len;
    for (int i = 0; i < n; ++i) sgrid_add(&t->sg, r.P[i], id);
    kly_vec_push(rs, r);
    return true;
}

static void trace_ridges(const ScalpGrid *g, const HairVol *v, const SculptSpec *sp, RidgeVec *rs) {
    Tracer t = { g, v, sp, { 0 } };
    t.sg.cell = sp->dsep;
    t.sg.n = (int)(0.5f / t.sg.cell) + 1;
    t.sg.lo = kly_v3_sub(v->hc, kly_v3(0.25f, 0.25f, 0.25f));
    size_t cells = (size_t)t.sg.n * (size_t)t.sg.n * (size_t)t.sg.n;
    t.sg.head = kly_alloc(sizeof(int32_t) * cells);
    for (size_t i = 0; i < cells; ++i) t.sg.head[i] = -1;
    /* first seeds: along the parting from the front, the crown, the sides
     * (each tried when its turn comes, in order) */
    KlyVec3 hc = v->hc;
    static const float seeds[][3] = { { 0.15f, 1.0f, 0.55f }, { 0.0f, 1.0f, -0.2f }, { 0.0f, 0.4f, -1.0f }, { 1.0f, 0.5f, 0.1f },
                                      { -1.0f, 0.5f, 0.1f }, { 0.7f, 0.2f, -0.7f }, { -0.7f, 0.2f, -0.7f }, { 0.0f, -0.3f, -1.0f } };
    uint32_t next_line = 0;
    for (size_t k = 0; k < KLY_ARRAY_COUNT(seeds); ++k) {
        KlyVec3 d = kly_v3_norm(kly_v3(seeds[k][0], seeds[k][1], seeds[k][2]));
        if (k == 0) d = kly_v3_norm(kly_v3_add(d, kly_v3((v->part_x - hc.x) * 6.0f, 0, 0)));
        add_line(&t, rs, kly_v3_add(g->o, kly_v3_scale(d, 0.1f)));
        /* Jobard and Lefer: new seeds a spacing to either side of the
         * lines made so far, line by line */
        for (; next_line < rs->len; ++next_line)
            for (int i = 1; i < rs->data[next_line].n; i += 3)
                for (int side = -1; side <= 1; side += 2) {
                    const Ridge *r = &rs->data[next_line];
                    KlyVec3 n = kly_v3_norm(kly_v3_sub(r->P[i], g->o));
                    KlyVec3 perp = kly_v3_norm(kly_v3_cross(n, r->T[i]));
                    KlyVec3 c = kly_v3_add(r->P[i], kly_v3_scale(perp, (float)side * sp->dsep));
                    add_line(&t, rs, c);
                }
    }
    kly_free(t.sg.head);
    kly_vec_free(&t.sg.next);
    kly_vec_free(&t.sg.p);
    kly_vec_free(&t.sg.line);
}

/* ---- coily hair's clumps ---- */

typedef struct Bump {
    KlyVec3 d; /* direction from the scalp grid's origin */
    float r, h;
    bool small; /* the smaller clumps over the big ones (a cauliflower's) */
} Bump;
typedef KlyVec(Bump) BumpVec;

static void make_bumps(const ScalpGrid *g, const HairVol *v, const SculptSpec *sp, BumpVec *out) {
    /* directions on a Fibonacci sphere, jittered, about a clump apart on
     * the cloud's surface */
    float R = sp->bump_r, rout = 0.095f + sp->base;
    uint32_t n = (uint32_t)(4.0f * KLY_PI * rout * rout / (2.0f * R * R));
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t hk = cm_hash_u32(i * 0x9e3779b9u + 0xb0u);
        float y = 1.0f - 2.0f * ((float)i + 0.5f) / (float)n, r = sqrtf(fmaxf(0.0f, 1.0f - y * y)), a = 2.39996323f * (float)i;
        KlyVec3 d = kly_v3(r * cm_cos(a), y, r * cm_sin(a));
        KlyVec3 j = kly_v3((shash(hk, 1) - 0.5f), (shash(hk, 2) - 0.5f), (shash(hk, 3) - 0.5f));
        d = kly_v3_norm(kly_v3_add(d, kly_v3_scale(j, 0.9f * R / rout)));
        KlyVec3 s, dd;
        float x, yy;
        sg_param(g, kly_v3_add(g->o, d), &x, &yy);
        if (!sg_scalp(g, x, yy, &s, &dd) || inside_hair(v, s) < -0.01f) continue;
        Bump b = { d, R * (0.75f + 0.5f * shash(hk, 4)), 0, false };
        b.h = b.r * (0.45f + 0.25f * v->coil) * (0.75f + 0.5f * shash(hk, 5));
        kly_vec_push(out, b);
    }
    /* smaller clumps over them, more of them picked out (fuzzier) */
    float Rs = R * cm_lerp(0.42f, 0.55f, v->coil);
    uint32_t ns = (uint32_t)(4.0f * KLY_PI * rout * rout / (1.6f * Rs * Rs));
    for (uint32_t i = 0; i < ns; ++i) {
        uint32_t hk = cm_hash_u32(i * 0x85ebca6bu + 0xb1u);
        float y = 1.0f - 2.0f * ((float)i + 0.5f) / (float)ns, r = sqrtf(fmaxf(0.0f, 1.0f - y * y)), a = 2.39996323f * (float)i;
        KlyVec3 d = kly_v3(r * cm_cos(a), y, r * cm_sin(a));
        KlyVec3 j = kly_v3((shash(hk, 1) - 0.5f), (shash(hk, 2) - 0.5f), (shash(hk, 3) - 0.5f));
        d = kly_v3_norm(kly_v3_add(d, kly_v3_scale(j, 1.2f * Rs / rout)));
        KlyVec3 s, dd;
        float x, yy;
        sg_param(g, kly_v3_add(g->o, d), &x, &yy);
        if (!sg_scalp(g, x, yy, &s, &dd) || inside_hair(v, s) < -0.01f) continue;
        Bump b = { d, Rs * (0.7f + 0.6f * shash(hk, 4)), 0, true };
        b.h = b.r * 0.55f * (0.6f + 0.8f * shash(hk, 5));
        kly_vec_push(out, b);
    }
}

/* ---- the mass ---- */


typedef struct MassAt {
    float H, dome, side, along; /* height; the top ridge's dome (0..1), side (-1..1), distance from its root */
    int32_t ridge;
    KlyVec3 dir;
} MassAt;

typedef struct MassCtx {
    const ScalpGrid *g;
    const HairVol *v;
    const SculptSpec *sp;
    const Ridge *ridges;
    uint32_t nr;
    const Bump *bumps;
    uint32_t nb;
    /* the bumps by cell of the disc (BUMP_GRID square; each cell's list
     * ascending: the same result as a pass over them all) */
    const uint32_t *bstart, *blist;
} MassCtx;

#define BUMP_GRID 24

static int bump_cell_xy(const ScalpGrid *g, float x, float y, int *cx, int *cy) {
    float span = g->psi * 1.06f;
    *cx = (int)floorf((x + span) / (2.0f * span) * BUMP_GRID), *cy = (int)floorf((y + span) / (2.0f * span) * BUMP_GRID);
    *cx = *cx < 0 ? 0 : *cx >= BUMP_GRID ? BUMP_GRID - 1 : *cx;
    *cy = *cy < 0 ? 0 : *cy >= BUMP_GRID ? BUMP_GRID - 1 : *cy;
    return *cy * BUMP_GRID + *cx;
}

static int bump_cell(const ScalpGrid *g, float x, float y) {
    int cx, cy;
    return bump_cell_xy(g, x, y, &cx, &cy);
}

/* Buckets the bumps by the cells of the disc their reach can touch
 * (conservatively: their angle from the cloud's least radius, the disc's
 * stretch away from its pole). */

static void bump_buckets(const ScalpGrid *g, const Bump *b, uint32_t nb, U32Vec *start, U32Vec *list) {
    enum { NC = BUMP_GRID * BUMP_GRID };
    kly_vec_resize(start, NC + 1);
    memset(start->data, 0, sizeof(uint32_t) * (NC + 1));
    for (int pass = 0; pass < 2; ++pass) {
        uint32_t *fill = NULL;
        if (pass) {
            for (int c = 0; c < NC; ++c) start->data[c + 1] += start->data[c];
            kly_vec_resize(list, start->data[NC]);
            fill = kly_calloc(NC, sizeof(uint32_t));
        }
        for (uint32_t k = 0; k < nb; ++k) {
            float x, y;
            sg_param(g, kly_v3_add(g->o, b[k].d), &x, &y);
            float reach = b[k].r / 0.07f * 2.6f;
            int x0, y0, x1, y1;
            bump_cell_xy(g, x - reach, y - reach, &x0, &y0);
            bump_cell_xy(g, x + reach, y + reach, &x1, &y1);
            for (int cy = y0; cy <= y1; ++cy)
                for (int cx = x0; cx <= x1; ++cx) {
                    int c = cy * BUMP_GRID + cx;
                    if (!pass) start->data[c + 1]++;
                    else list->data[start->data[c] + fill[c]++] = k;
                }
        }
        kly_free(fill);
    }
}

/* The mass over scalp point s (ray d; e: how far inside the hair). */
static MassAt mass_at(const MassCtx *m, KlyVec3 s, KlyVec3 d, float e) {
    const SculptSpec *sp = m->sp;
    const HairVol *v = m->v;
    MassAt o = { 0, 0, 0, 0, -1, kly_v3(0, 0, 0) };
    /* a rounded edge (a quarter ellipse across the band), not a wedge */
    float cov = sqrtf(cm_smoothstep(0.0f, sp->band, e));
    /* short hair tapers close at the back and sides (a cut, not a cap) */
    if (v->style == KLY_CHAR_HAIR_SHORT) cov *= 0.45f + 0.55f * cm_smoothstep(v->hc.y - 0.07f, v->hc.y + 0.02f, s.y);
    float top = cm_smoothstep(v->hc.y - 0.01f, v->hc.y + 0.06f, s.y);
    float base = sp->base * cm_lerp(sp->side, 1.0f, top);
    if (sp->part_gap > 0) {
        /* the parting: a valley along it on top, the scalp showing */
        /* (ending in front of the crown, where the locks fan out: no
         * patch of the valley's floor there) */
        float pd = fabsf(s.x - v->part_x), on = top * cm_smoothstep(v->crown.z + 0.015f, v->crown.z + 0.05f, s.z);
        base *= cm_lerp(1.0f, 0.3f + 0.7f * cm_smoothstep(0.4f * sp->part_gap, 3.0f * sp->part_gap, pd), on);
    }
    float m1 = 0, m2 = 0, small = 0, small_dn = 0;
    if (sp->bumps) {
        /* a cloud: its outer surface a round ellipsoid about the head
         * grown by the cloud's thickness (the height along each ray to it),
         * not the skull's shape grown out; taller or wider by the volume's
         * distribution, reaching further forward with the length in front */
        const CharBody *bd = v->bd;
        float T = sp->base, topd = bd->land[L_HEAD_TOP].y - v->hc.y, back = v->hc.z - bd->land[L_HEAD_BACK].z;
        float hw = bd->land[L_EAR_L].x - v->hc.x, frontd = bd->land[L_BROW].z - v->hc.z;
        KlyVec3 C = kly_v3_add(v->hc, kly_v3(0, 0.18f * topd, -0.12f * back));
        KlyVec3 R = kly_v3((hw + 0.004f + 1.0f * T) * (1.0f - 0.06f * v->top), (0.82f * topd + 1.0f * T) * (1.0f + 0.10f * v->top),
                           d.z > 0 ? frontd + 0.12f * back + (0.55f + 0.25f * v->front) * T : 0.88f * back + 1.0f * T);
        KlyVec3 oc = kly_v3_sub(m->g->o, C);
        KlyVec3 ea = kly_v3(d.x / R.x, d.y / R.y, d.z / R.z), eb = kly_v3(oc.x / R.x, oc.y / R.y, oc.z / R.z);
        float A = kly_v3_dot(ea, ea), Bq = kly_v3_dot(ea, eb), Cq = kly_v3_dot(eb, eb) - 1.0f, disc = Bq * Bq - A * Cq;
        base = 0.004f;
        if (disc > 0) {
            float t = (-Bq + sqrtf(disc)) / A;
            base = fmaxf(t - kly_v3_dist(s, m->g->o), 0.004f);
        }
        /* the edge over the forehead and temples a roll as deep as the
         * cloud is thick there: it rises round from the hairline, framing
         * the face (no brim, no wall); round the sides and the back the
         * cloud keeps its width down to the hairline, its edge rounded
         * over a short band (its underside, as the hair stands out there) */
        float face = cm_smoothstep(v->hc.z - 0.01f, v->hc.z + 0.05f, s.z);
        float xr = cm_saturate(e / fmaxf(cm_lerp(0.18f, 1.1f, face) * base, 0.006f));
        /* (over the face it lifts off the hairline gradually, a soft slope
         * rather than a visor) */
        cov = cm_lerp(sqrtf(1.0f - (1.0f - xr) * (1.0f - xr)), cm_pow(cm_smoothstep(0.0f, 1.0f, xr), 0.8f), face);
        float rad = kly_v3_dist(s, m->g->o) + base;
        float px, py;
        sg_param(m->g, s, &px, &py);
        int cell = bump_cell(m->g, px, py);
        for (uint32_t bi = m->bstart[cell]; bi < m->bstart[cell + 1]; ++bi) {
            uint32_t k = m->blist[bi];
            const Bump *b = &m->bumps[k];
            float c = kly_v3_dot(d, b->d);
            if (c < 0.9f) continue;
            float dist = cm_acos(cm_clamp(c, -1.0f, 1.0f)) * rad;
            if (dist >= b->r) continue;
            float x = dist / b->r, dn = sqrtf(1.0f - x * x), dome = b->h * dn;
            if (b->small) {
                if (dome > small) small = dome, small_dn = dn;
            } else if (dome > m1) m2 = m1, m1 = dome, o.dome = dn, o.ridge = (int32_t)k;
            else if (dome > m2) m2 = dome;
        }
        o.dome = 0.6f * o.dome + 0.4f * small_dn;
        o.dir = hair_vol_growth(v, s, d);
    } else {
        float best_h = 0;
        for (uint32_t k = 0; k < m->nr; ++k) {
            const Ridge *r = &m->ridges[k];
            if (s.x < r->lo.x || s.y < r->lo.y || s.z < r->lo.z || s.x > r->hi.x || s.y > r->hi.y || s.z > r->hi.z) continue;
            float bd = 1e9f, bt = 0;
            int bi = -1;
            for (int i = 0; i + 1 < r->n; ++i) {
                KlyVec3 ab = kly_v3_sub(r->P[i + 1], r->P[i]);
                float l2 = kly_v3_len2(ab), t = l2 > 0 ? cm_saturate(kly_v3_dot(kly_v3_sub(s, r->P[i]), ab) / l2) : 0;
                float dd = kly_v3_len2(kly_v3_sub(s, kly_v3_add(r->P[i], kly_v3_scale(ab, t))));
                if (dd < bd) bd = dd, bi = i, bt = t;
            }
            if (bi < 0) continue;
            float w = cm_lerp(r->w[bi], r->w[bi + 1], bt), h = cm_lerp(r->h[bi], r->h[bi + 1], bt), dist = sqrtf(bd);
            if (dist >= w || h <= 0) continue;
            /* a rounded dome across, fuller than a circle's */
            float x = dist / w, dn = cm_pow(1.0f - x * x, sp->dome_pow), dome = h * dn;
            if (dome > m1) {
                m2 = m1, m1 = dome;
                o.dome = dn, o.ridge = (int32_t)k, best_h = h;
                o.along = cm_lerp(r->s[bi], r->s[bi + 1], bt);
                o.dir = kly_v3_norm(kly_v3_lerp(r->T[bi], r->T[bi + 1], bt));
                KlyVec3 perp = kly_v3_cross(d, o.dir);
                o.side = kly_v3_dot(kly_v3_sub(s, r->P[bi]), perp) > 0 ? x : -x;
            } else if (dome > m2) m2 = dome;
        }
        KLY_UNUSED(best_h);
        /* the crown's whorl: a low mound where the locks start round it,
         * not a hole between their roots */
        KlyVec3 cd = kly_v3_norm(kly_v3_sub(v->crown, m->g->o));
        float ang = cm_acos(cm_clamp(kly_v3_dot(d, cd), -1.0f, 1.0f)) * kly_v3_dist(s, m->g->o), rc = 0.022f;
        if (!v->ties && !sp->no_whorl && ang < rc) {
            float x = ang / rc, dome = 0.7f * sp->hfac * sp->wfac * sp->dsep * cm_pow(1.0f - x * x, 0.7f);
            if (dome > m1) {
                m2 = m1, m1 = dome, o.dome = cm_pow(1.0f - x * x, 0.7f), o.ridge = -1;
                o.dir = kly_v3(0, 0, 0);
            } else if (dome > m2) m2 = dome;
        }
        if (o.ridge < 0) o.dir = hair_vol_growth(v, s, d);
    }
    /* the union of the domes: a smooth maximum (a groove where two meet) */
    float k = fmaxf(0.0012f, 0.35f * m1), hdiff = m1 - m2, smax = m1 + (hdiff < k ? (k - hdiff) * (k - hdiff) / (4.0f * k) : 0.0f);
    /* (a cloud's clumps go on to its edge: a soft, lumpy front) */
    o.H = sp->lift0 + cov * base + (sp->bumps ? cm_smoothstep(0.2f, 0.9f, cov) : cov) * (smax + small);
    return o;
}

/* How far past the hairline the mass reaches at scalp point s (over the
 * forehead only: a cloud comes round onto it, never down the temples). */
static float ext_at(const MassCtx *m, KlyVec3 s) {
    if (m->sp->ext <= 0) return 0.0f;
    const CharBody *bd = m->v->bd;
    return m->sp->ext * cm_smoothstep(bd->land[L_BROW].y + 0.012f, bd->land[L_BROW].y + 0.03f, s.y) *
           cm_smoothstep(m->v->hc.z + 0.03f, m->v->hc.z + 0.07f, s.z);
}

typedef struct MassVert {
    float x, y;  /* disc point */
    KlyVec3 s, d;
    float e;
    bool valid;
    int32_t out; /* output index, -1 none */
} MassVert;

typedef struct MassJob {
    const MassCtx *m;
    MassVert *mv;
    MassAt *at;
} MassJob;

static void mass_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    MassJob *j = ctx;
    for (uint32_t i = begin; i < end; ++i)
        if (j->mv[i].out >= 0) j->at[i] = mass_at(j->m, j->mv[i].s, j->mv[i].d, j->mv[i].e);
}

static void build_mass(const MassCtx *m, KlyJobSystem *jobs, CharPart *out, Vec3Vec *root) {
    const ScalpGrid *g = m->g;
    const HairVol *v = m->v;
    const int N = m->sp->grid;
    MassVert *mv = kly_calloc((size_t)N * N, sizeof(MassVert));
    float span = g->psi;
    for (int iy = 0; iy < N; ++iy)
        for (int ix = 0; ix < N; ++ix) {
            MassVert *q = &mv[iy * N + ix];
            q->x = -span + 2.0f * span * (float)ix / (float)(N - 1), q->y = -span + 2.0f * span * (float)iy / (float)(N - 1);
            q->out = -1;
            q->valid = sqrtf(q->x * q->x + q->y * q->y) <= span && sg_scalp(g, q->x, q->y, &q->s, &q->d);
            q->e = q->valid ? inside_hair(v, q->s) + ext_at(m, q->s) : -1.0f;
        }
    /* cells with every corner found and one inside the hair */
    uint8_t *cell = kly_calloc((size_t)N * N, 1);
    for (int iy = 0; iy + 1 < N; ++iy)
        for (int ix = 0; ix + 1 < N; ++ix) {
            const MassVert *c[4] = { &mv[iy * N + ix], &mv[iy * N + ix + 1], &mv[(iy + 1) * N + ix + 1], &mv[(iy + 1) * N + ix] };
            bool ok = c[0]->valid && c[1]->valid && c[2]->valid && c[3]->valid;
            cell[iy * N + ix] = ok && (c[0]->e > 0 || c[1]->e > 0 || c[2]->e > 0 || c[3]->e > 0);
        }
    /* the corners outside the hair slid onto the hairline (along the
     * grid towards their inside neighbours) */
    MassVert *slid = kly_alloc(sizeof(MassVert) * (size_t)N * N);
    memcpy(slid, mv, sizeof(MassVert) * (size_t)N * N);
    uint32_t nv = 0;
    for (int iy = 0; iy < N; ++iy)
        for (int ix = 0; ix < N; ++ix) {
            bool used = false;
            for (int cy = iy - 1; cy <= iy; ++cy)
                for (int cx = ix - 1; cx <= ix; ++cx)
                    if (cx >= 0 && cy >= 0 && cx < N - 1 && cy < N - 1 && cell[cy * N + cx]) used = true;
            if (!used) continue;
            MassVert *q = &slid[iy * N + ix];
            q->out = (int32_t)nv++;
            if (q->e > 0) continue;
            float sx = 0, sy = 0;
            int cnt = 0;
            for (int pass = 0; pass < 2 && !cnt; ++pass)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        bool diag = dx && dy;
                        if ((pass == 0) == diag || (!dx && !dy)) continue;
                        int x = ix + dx, y = iy + dy;
                        if (x < 0 || y < 0 || x >= N || y >= N) continue;
                        const MassVert *o = &mv[y * N + x];
                        if (!o->valid || o->e <= 0) continue;
                        float t = cm_clamp(q->e / (q->e - o->e), 0.0f, 0.98f);
                        sx += cm_lerp(q->x, o->x, t), sy += cm_lerp(q->y, o->y, t);
                        cnt++;
                    }
            if (cnt) {
                q->x = sx / (float)cnt, q->y = sy / (float)cnt;
                if (sg_scalp(g, q->x, q->y, &q->s, &q->d)) q->e = fmaxf(inside_hair(v, q->s) + ext_at(m, q->s), 0.0f);
            }
        }
    MassAt *at = kly_calloc((size_t)N * N, sizeof(MassAt));
    MassJob j = { m, slid, at };
    kly_job_parallel_for(jobs, (uint32_t)(N * N), 64, mass_chunk, &j);
    /* the height smoothed a little over the grid (the domes' union creases
     * where locks cross at an angle; a sculptor's soft pass over it) */
    float *hs = kly_alloc(sizeof(float) * (size_t)N * N);
    for (int it = 0; it < m->sp->smooth; ++it) {
        for (int i = 0; i < N * N; ++i) hs[i] = at[i].H;
        for (int iy = 1; iy + 1 < N; ++iy)
            for (int ix = 1; ix + 1 < N; ++ix) {
                int i = iy * N + ix;
                if (slid[i].out < 0 || slid[i].e <= 0) continue;
                float sum = 0;
                int cnt = 0;
                static const int dx[4] = { 1, -1, 0, 0 }, dy[4] = { 0, 0, 1, -1 };
                for (int k = 0; k < 4; ++k) {
                    int o = (iy + dy[k]) * N + ix + dx[k];
                    if (slid[o].out >= 0) sum += hs[o], cnt++;
                }
                if (cnt == 4) at[i].H = 0.5f * hs[i] + 0.5f * sum / 4.0f;
            }
    }
    kly_free(hs);
    uint32_t first = out->p.len;
    for (int i = 0; i < N * N; ++i) {
        const MassVert *q = &slid[i];
        if (q->out < 0) continue;
        const MassAt *a = &at[i];
        KlyVec3 p = kly_v3_add(q->s, kly_v3_scale(q->d, a->H));
        /* u across its lock (-1..1), v along it (decimetres): the hair
         * shader paints its fine highlights along the locks from them */
        KLY_UNUSED(span);
        /* (a cloud's: round each clump, its lines rings of coils) */
        float uacross = m->sp->bumps ? 0.1f + 0.4f * (1.0f - a->dome) : a->ridge >= 0 ? 0.5f + 0.5f * a->side : 0.5f;
        part_vertex(out, p, kly_v2(uacross, 10.0f * a->along), 0);
        kly_vec_push(root, q->s);
        /* occlusion: open on a lock's crown, dark in the grooves */
        /* (soft values: tempera-like modelling, not deep crevices) */
        float ao = cm_lerp(m->sp->hfac < 0.25f && !m->sp->bumps ? 0.82f : 0.68f, 1.0f, cm_smoothstep(0.05f, 0.8f, a->dome));
        float cov = cm_smoothstep(0.0f, m->sp->band, q->e);
        ao = cm_lerp(0.85f, ao, cov);
        float val = -0.15f;
        float shift = 0;
        if (a->ridge >= 0 && !m->sp->bumps) {
            const Ridge *r = &m->ridges[a->ridge];
            /* each lock its tone, a few strokes along it, its root darker */
            val = r->value + 0.08f * cm_cos(KLY_PI * 1.6f * a->side + 6.2831853f * shash(r->seed, 7)) -
                  0.25f * (1.0f - cm_smoothstep(0.0f, 0.03f, a->along)) - 0.10f * (1.0f - a->dome);
            shift = r->shift * a->dome; /* (fading into the grooves: no patchwork of bands) */
        } else if (a->ridge >= 0) {
            uint32_t hk = cm_hash_u32((uint32_t)a->ridge * 0x45d9f3bu + 1u);
            val = (shash(hk, 1) - 0.5f) * 0.18f - 0.16f * (1.0f - a->dome);
            shift = (shash(hk, 2) - 0.5f) * 0.8f * a->dome;
        }
        /* coverage: feathered just above the hairline, broken by strands */
        KlyVec3 across = kly_v3_norm(kly_v3_cross(q->d, a->dir));
        float nz = cm_noise3(kly_v3(kly_v3_dot(q->s, across) * 260.0f, kly_v3_dot(q->s, a->dir) * 30.0f, 3.5f), v->seed ^ 0x51u);
        float alpha = cm_smoothstep(0.0f, 1.0f, (q->e - 0.5f * ext_at(m, q->s)) / 0.004f + 0.15f * nz);
        kly_vec_push(&out->col, kly_v4(cm_saturate(ao), cm_saturate(0.5f + 0.5f * val), cm_saturate(0.5f + 0.5f * shift), alpha));
        kly_vec_push(&out->dir, a->dir);
    }
    /* triangles, each cell split along its shorter diagonal, facing out */
    for (int iy = 0; iy + 1 < N; ++iy)
        for (int ix = 0; ix + 1 < N; ++ix) {
            if (!cell[iy * N + ix]) continue;
            uint32_t c[4] = { first + (uint32_t)slid[iy * N + ix].out, first + (uint32_t)slid[iy * N + ix + 1].out,
                              first + (uint32_t)slid[(iy + 1) * N + ix + 1].out, first + (uint32_t)slid[(iy + 1) * N + ix].out };
            KlyVec3 *P = out->p.data;
            bool d02 = kly_v3_len2(kly_v3_sub(P[c[0]], P[c[2]])) <= kly_v3_len2(kly_v3_sub(P[c[1]], P[c[3]]));
            uint32_t t[6] = { c[0], c[1], c[2], c[0], c[2], c[3] };
            if (!d02) t[0] = c[0], t[1] = c[1], t[2] = c[3], t[3] = c[1], t[4] = c[2], t[5] = c[3];
            KlyVec3 fn = kly_v3_cross(kly_v3_sub(P[t[1]], P[t[0]]), kly_v3_sub(P[t[2]], P[t[0]]));
            bool flip = kly_v3_dot(fn, slid[iy * N + ix].d) < 0;
            for (int k = 0; k < 6; k += 3)
                if (flip) part_tri(out, t[k], t[k + 2], t[k + 1]);
                else part_tri(out, t[k], t[k + 1], t[k + 2]);
        }
    {
        int32_t *idx = kly_alloc(sizeof(int32_t) * (size_t)N * N);
        KlyVec3 *outw = kly_alloc(sizeof(KlyVec3) * (size_t)N * N);
        for (int i = 0; i < N * N; ++i) idx[i] = slid[i].out, outw[i] = slid[i].d;
        grid_lod_tris(out, first, idx, cell, outw, N, N);
        kly_free(idx);
        kly_free(outw);
    }
    kly_free(at);
    kly_free(slid);
    kly_free(cell);
    kly_free(mv);
}

/* ---- free locks ---- */

/* A path from p along dir, bending down by gravity and out by lift, kept
 * `clear` outside the body: n points `len` long. */
static void free_path(const CharBody *bd, KlyVec3 p, KlyVec3 dir, float len, float clear, float gravity, float lift, uint32_t mask,
                      KlyVec3 *P, KlyVec3 *U, int n) {
    float step = len / (float)(n - 1);
    P[0] = p;
    U[0] = kly_v3_norm(body_sdf_grad(bd, p, mask));
    for (int i = 1; i < n; ++i) {
        KlyVec3 out = kly_v3_norm(body_sdf_grad(bd, p, mask));
        dir = kly_v3_norm(kly_v3_add(dir, kly_v3_add(kly_v3(0, -gravity, 0), kly_v3_scale(out, lift))));
        KlyVec3 q = kly_v3_add(p, kly_v3_scale(dir, step));
        for (int it = 0; it < 3; ++it) {
            float d = body_sdf(bd, q, mask);
            if (d >= clear) break;
            q = kly_v3_add(q, kly_v3_scale(kly_v3_norm(body_sdf_grad(bd, q, mask)), clear - d));
        }
        KlyVec3 dq = kly_v3_sub(q, p);
        float l = kly_v3_len(dq);
        if (l > 1e-6f) dir = kly_v3_scale(dq, 1.0f / l), q = kly_v3_add(p, kly_v3_scale(dir, step));
        P[i] = p = q;
        U[i] = kly_v3_norm(body_sdf_grad(bd, q, mask));
    }
}

/* A lock no wider than w (its section scaled down whole). */
static void lock_cap_width(SculptLock *L, float w) {
    float mx = 0;
    for (int i = 0; i < L->n; ++i) mx = fmaxf(mx, L->hw[i]);
    if (mx <= w) return;
    for (int i = 0; i < L->n; ++i) L->hw[i] *= w / mx, L->ht[i] *= fminf(1.0f, 1.3f * w / mx);
}

/* A lock continuing a ridge past its end: its last few points in the
 * mass, then free for `len` (n free rings), tapering to a point. */
static bool lock_from_ridge(const MassCtx *m, const Ridge *r, bool hang, float len, float gravity, float lift, int nfree, float clear_extra,
                            float wfac, uint32_t mask, SculptLock *L) {
    memset(L, 0, sizeof *L);
    const ScalpGrid *g = m->g;
    float send = r->s[r->n - 1];
    int k0 = r->n - 1;
    while (k0 > 0 && r->s[k0] > send - (hang ? 0.03f : 0.016f)) k0--;
    int nin = 0;
    float hw_end = 0.004f, ht_end = 0.002f;
    for (int k = k0; k < r->n && nin < 5; k += KLY_MAX(1, (r->n - 1 - k0) / 4)) {
        KlyVec3 s, d;
        if (!sg_onto(g, r->P[k], &s, &d)) continue;
        MassAt a = mass_at(m, s, d, fmaxf(inside_hair(m->v, s), 0.0f));
        float H = fmaxf(a.H, 0.003f), ht = hang ? fmaxf(0.5f * H, 0.36f * wfac * r->w[k]) : fmaxf(0.35f * H, 0.0012f);
        /* (never into the scalp: a hanging lock comes out from under the
         * mass's edge, over it) */
        L->P[nin] = kly_v3_add(s, kly_v3_scale(d, hang ? fmaxf(H - ht, ht + 0.0008f) : H - ht));
        L->U[nin] = d;
        L->hw[nin] = hw_end = fmaxf(wfac * r->w[k], 0.003f);
        L->ht[nin] = ht_end = ht;
        /* rising out of the mass: thinner where it starts inside it */
        float rise = r->n - 1 > k0 ? cm_smoothstep((float)k0, (float)(r->n - 1), (float)k) : 1.0f;
        L->hw[nin] *= 0.45f + 0.55f * rise, L->ht[nin] *= 0.35f + 0.65f * rise;
        L->ao[nin] = 0.55f;
        nin++;
    }
    if (nin < 1 || nfree < 2 || nin + nfree > SCULPT_PTS) return false;
    KlyVec3 P[SCULPT_PTS], U[SCULPT_PTS];
    KlyVec3 dir = r->T[r->n - 1];
    free_path(m->v->bd, L->P[nin - 1], dir, len, ht_end + clear_extra, gravity, lift, mask, P, U, nfree + 1);
    for (int i = 1; i <= nfree; ++i) {
        float t = (float)i / (float)nfree;
        /* short tips taper all along; hanging locks fill out a little
         * below the scalp, then taper to their points over the last third */
        float prof = hang ? (1.0f + 0.22f * cm_sin(KLY_PI * cm_saturate(t / 0.7f))) * cm_pow(1.0f - cm_smoothstep(0.62f, 1.0f, t), 0.8f)
                          : cm_pow(fmaxf(1.0f - cm_pow(t, 1.7f), 0.0f), 0.75f);
        L->P[nin + i - 1] = P[i];
        L->U[nin + i - 1] = U[i];
        L->hw[nin + i - 1] = fmaxf(hw_end * (0.06f + 0.94f * prof), 0.0004f);
        L->ht[nin + i - 1] = fmaxf(ht_end * (0.15f + 0.85f * prof), 0.0003f);
        L->ao[nin + i - 1] = cm_lerp(0.7f, 1.0f, cm_smoothstep(0.0f, 0.4f, t));
    }
    L->n = nin + nfree;
    if (hang) {
        /* the calm rhythm of Botticelli's hair (The Birth of Venus,
         * Primavera): every lock an S along its fall, the phase turning
         * slowly round the head so neighbours flow together, and its tip
         * turning into a gentle spiral */
        KlyVec3 e = L->P[nin - 1], hc = m->v->hc;
        float ph = 2.0f * cm_atan2(e.x - hc.x, -(e.z - hc.z)) + 0.6f * shash(r->seed, 13);
        float spin = shash(r->seed, 14) < 0.5f ? -1.0f : 1.0f;
        for (int i = nin; i < L->n; ++i) {
            float t = (float)(i - nin + 1) / (float)nfree;
            KlyVec3 T = kly_v3_sub(L->P[i + 1 < L->n ? i + 1 : i], L->P[i - 1]);
            KlyVec3 side = kly_v3_cross(L->U[i], T);
            if (kly_v3_len2(side) < 1e-12f) continue;
            side = kly_v3_norm(side);
            KlyVec3 off = kly_v3_scale(side, 0.012f * cm_sin(ph + 5.0f * t) * cm_smoothstep(0.0f, 0.3f, t));
            float sp = cm_smoothstep(0.7f, 1.0f, t);
            if (sp > 0) {
                float th = spin * 4.2f * sp, R = 0.010f * (1.0f - 0.4f * sp);
                off = kly_v3_add(off, kly_v3_add(kly_v3_scale(side, R * (1.0f - cm_cos(th))), kly_v3_scale(L->U[i], R * cm_sin(th) * spin)));
            }
            L->P[i] = kly_v3_add(L->P[i], off);
        }
    }
    L->flat = 0.55f;
    L->value = r->value;
    L->shift = r->shift;
    L->seed = r->seed;
    L->twist = (shash(r->seed, 9) - 0.5f) * 0.8f;
    return true;
}

/* Curly hair's ringlets: each a lock wound round an axis that leaves
 * the mass and falls (kept clear of the body), a flattened ribbon facing
 * out of its helix, the helix opening below the root and closing again
 * into a spiral at its tip; their sizes and lengths varied. */
static void make_ringlets(const MassCtx *m, const HairVol *v, SculptLockVec *big, SculptLockVec *small) {
    const CharBody *bd = v->bd;
    uint32_t mask = GB(G_HEAD) | GB(G_NECK) | GB(G_EAR_L) | GB(G_EAR_R) | GB(G_TORSO) | GB(G_CHEST);
    enum { NC = 90 };
    for (uint32_t i = 0; i < NC; ++i) {
        uint32_t hk = cm_hash_u32(i * 0x9e3779b9u + 0xc0ffu);
        float y = 1.0f - 2.0f * ((float)i + 0.5f) / (float)NC, rr = sqrtf(fmaxf(0.0f, 1.0f - y * y)), a = 2.39996323f * (float)i;
        KlyVec3 dd = kly_v3_norm(kly_v3_add(kly_v3(rr * cm_cos(a), y, rr * cm_sin(a)),
                                            kly_v3_scale(kly_v3(shash(hk, 1) - 0.5f, shash(hk, 2) - 0.5f, shash(hk, 3) - 0.5f), 0.25f)));
        KlyVec3 s, d;
        float x, yy;
        sg_param(m->g, kly_v3_add(m->g->o, dd), &x, &yy);
        if (!sg_scalp(m->g, x, yy, &s, &d)) continue;
        float e = inside_hair(v, s);
        if (e < 0.008f) continue;
        bool front = s.z > v->hc.z + 0.045f && s.y > bd->land[L_BROW].y + 0.005f;
        bool lower = s.y < v->hc.y + 0.055f && !front;
        if (!lower && !(front && v->fringe > 0.3f && shash(hk, 9) < v->fringe)) continue;
        /* (not every place: a ringlet here and there, more low down) */
        if (shash(hk, 4) > (front ? 0.8f : 0.85f)) continue;
        MassAt at = mass_at(m, s, d, e);
        float rnd = shash(hk, 5), rnd2 = shash(hk, 6);
        float L = (0.034f + 0.06f * v->length) * (0.65f + 0.7f * rnd) * (front ? 0.55f + 0.3f * v->front : 1.0f);
        float R = (0.0068f + 0.0050f * v->clump) * (0.7f + 0.6f * rnd2);
        float pitch = R * cm_lerp(3.2f, 2.3f, v->coil);
        float turns = cm_clamp(L / pitch, 1.2f, 3.2f);
        float hw0 = (0.0045f + 0.0025f * v->clump) * (0.85f + 0.3f * rnd2), ht0 = 0.45f * hw0;
        /* the axis: out of the mass and down, clear of the body */
        KlyVec3 root = kly_v3_add(s, kly_v3_scale(d, 0.55f * at.H));
        KlyVec3 dir = kly_v3_norm(kly_v3_add(kly_v3_scale(d, front ? 0.5f : 0.7f), kly_v3(0, -1.0f, 0)));
        enum { NA = 9 };
        KlyVec3 AP[NA], AU[NA];
        free_path(bd, root, dir, L, R + ht0 + 0.002f, 0.3f, 0.15f, mask, AP, AU, NA);
        SculptLock lk;
        memset(&lk, 0, sizeof lk);
        int n = KLY_MIN(SCULPT_PTS, 8 + (int)(turns * 7.0f));
        lk.n = n;
        float th0 = 6.2831853f * shash(hk, 7), spin = shash(hk, 8) < 0.5f ? -1.0f : 1.0f;
        for (int k = 0; k < n; ++k) {
            float t = (float)k / (float)(n - 1);
            float f = t * (float)(NA - 1);
            int j = KLY_MIN((int)f, NA - 2);
            float u = f - (float)j;
            KlyVec3 c = kly_v3_lerp(AP[j], AP[j + 1], u);
            KlyVec3 T = kly_v3_norm(kly_v3_sub(AP[j + 1], AP[j]));
            KlyVec3 up = kly_v3_lerp(AU[j], AU[j + 1], u);
            KlyVec3 e1 = kly_v3_sub(up, kly_v3_scale(T, kly_v3_dot(up, T)));
            e1 = kly_v3_len2(e1) > 1e-10f ? kly_v3_norm(e1) : cm_perp(T);
            KlyVec3 e2 = kly_v3_cross(T, e1);
            float th = th0 + spin * 6.2831853f * turns * t;
            /* opening below the root, closing into the tip's spiral */
            float rad = R * cm_smoothstep(0.0f, 0.18f, t) * (1.0f - 0.5f * cm_smoothstep(0.65f, 1.0f, t));
            KlyVec3 out = kly_v3_add(kly_v3_scale(e1, cm_cos(th)), kly_v3_scale(e2, cm_sin(th)));
            lk.P[k] = kly_v3_add(c, kly_v3_scale(out, rad));
            lk.U[k] = k == 0 ? d : out;
            float prof = (1.0f - 0.75f * cm_smoothstep(0.6f, 1.0f, t)) * (0.7f + 0.3f * cm_smoothstep(0.0f, 0.15f, t));
            lk.hw[k] = hw0 * prof + 0.0003f, lk.ht[k] = ht0 * prof + 0.0002f;
            lk.ao[k] = cm_lerp(0.6f, 1.0f, cm_smoothstep(0.0f, 0.3f, t));
        }
        lk.flat = 0.7f;
        lk.seed = hk;
        lk.value = (shash(hk, 10) - 0.5f) * 0.2f;
        lk.shift = (shash(hk, 11) - 0.5f) * 0.8f;
        kly_vec_push(L > 0.035f ? big : small, lk);
    }
}

/* An afro puff: a cloud of rounded coil clumps (smaller ones over the
 * big ones) round centre c, tied at the scalp below it (n: out of the
 * scalp), appended to the mass. */
static void puff_cloud(CharPart *out, KlyVec3 c, KlyVec3 n, float r, const HairVol *v, uint32_t seed) {
    enum { NR = 22, NS = 36, NB = 40, NSB = 120 };
    KlyVec3 bd[NB + NSB];
    float br[NB + NSB], bh[NB + NSB];
    for (int i = 0; i < NB + NSB; ++i) {
        bool small = i >= NB;
        int k = small ? i - NB : i, cnt = small ? NSB : NB;
        uint32_t hk = cm_hash_u32(seed * 0x9e3779b9u + (uint32_t)i * 0x85ebca6bu);
        float y = 1.0f - 2.0f * ((float)k + 0.5f) / (float)cnt, rr = sqrtf(fmaxf(0.0f, 1.0f - y * y)), a = 2.39996323f * (float)k;
        KlyVec3 d = kly_v3(rr * cm_cos(a), y, rr * cm_sin(a));
        d = kly_v3_norm(kly_v3_add(d, kly_v3_scale(kly_v3(shash(hk, 1) - 0.5f, shash(hk, 2) - 0.5f, shash(hk, 3) - 0.5f), small ? 0.25f : 0.45f)));
        bd[i] = d;
        br[i] = (small ? cm_lerp(0.20f, 0.26f, v->coil) : 0.45f) * (0.75f + 0.5f * shash(hk, 4));
        bh[i] = (small ? 0.07f : 0.16f + 0.06f * v->coil) * (0.7f + 0.6f * shash(hk, 5));
    }
    KlyVec3 ax = cm_perp(n), ay = kly_v3_cross(n, ax);
    uint32_t first = out->p.len;
    for (int ri = 0; ri <= NR; ++ri)
        for (int si = 0; si < NS; ++si) {
            if ((ri == 0 || ri == NR) && si) break;
            float th = KLY_PI * (float)ri / (float)NR, ph = 6.2831853f * (float)si / (float)NS;
            KlyVec3 u = kly_v3_add(kly_v3_scale(n, cm_cos(th)), kly_v3_add(kly_v3_scale(ax, cm_sin(th) * cm_cos(ph)), kly_v3_scale(ay, cm_sin(th) * cm_sin(ph))));
            float m1 = 0, m1n = 0, sm = 0;
            for (int i = 0; i < NB + NSB; ++i) {
                float cc = kly_v3_dot(u, bd[i]);
                if (cc < 0.7f) continue;
                float ang = cm_acos(cm_clamp(cc, -1.0f, 1.0f));
                if (ang >= br[i]) continue;
                float x = ang / br[i], dn = sqrtf(1.0f - x * x);
                if (i < NB) {
                    if (bh[i] * dn > m1) m1 = bh[i] * dn, m1n = dn;
                } else sm = fmaxf(sm, bh[i] * dn);
            }
            float R = r * (0.80f + m1 + sm);
            part_vertex(out, kly_v3_add(c, kly_v3_scale(u, R)), kly_v2((float)si / (float)NS, (float)ri / (float)NR), 0);
            float ao = cm_lerp(0.6f, 1.0f, cm_smoothstep(0.05f, 0.8f, 0.6f * m1n + 0.4f * (sm > 0 ? 1.0f : 0.0f)));
            float val = (cm_noise3(kly_v3_scale(u, 3.0f), seed) * 0.15f) - 0.1f * (1.0f - m1n);
            kly_vec_push(&out->col, kly_v4(ao, cm_saturate(0.5f + 0.5f * val), 0.5f, 1));
            KlyVec3 g = kly_v3_sub(n, kly_v3_scale(u, kly_v3_dot(n, u)));
            kly_vec_push(&out->dir, kly_v3_len2(g) > 1e-8f ? kly_v3_norm(g) : ax);
        }
    /* rings: the pole, NR - 1 rings of NS, the other pole */
    uint32_t top = first, bot = first + 1 + (uint32_t)(NR - 1) * NS;
#define RV_(ri_, si_) (first + 1 + (uint32_t)((ri_) - 1) * NS + (uint32_t)((si_) % NS))
    uint32_t t0 = out->tri.len;
    for (int si = 0; si < NS; ++si) {
        part_tri(out, top, RV_(1, si), RV_(1, si + 1));
        part_tri(out, bot, RV_(NR - 1, si + 1), RV_(NR - 1, si));
        for (int ri = 1; ri + 1 < NR; ++ri) {
            part_tri(out, RV_(ri, si), RV_(ri + 1, si), RV_(ri + 1, si + 1));
            part_tri(out, RV_(ri, si), RV_(ri + 1, si + 1), RV_(ri, si + 1));
        }
    }
#undef RV_
    /* facing out */
    const uint32_t *t = &out->tri.data[t0];
    KlyVec3 *P = out->p.data;
    KlyVec3 fn = kly_v3_cross(kly_v3_sub(P[t[1]], P[t[0]]), kly_v3_sub(P[t[2]], P[t[0]]));
    if (kly_v3_dot(fn, kly_v3_sub(P[t[0]], c)) < 0)
        for (uint32_t i = t0; i + 2 < out->tri.len; i += 3) {
            uint32_t x = out->tri.data[i + 1];
            out->tri.data[i + 1] = out->tri.data[i + 2], out->tri.data[i + 2] = x;
        }
}

void hair_sculpt_free(HairSculpt *s) {
    kly_free(s->grid);
    part_free(&s->mass);
    kly_vec_free(&s->mass_root);
    kly_vec_free(&s->locks);
    kly_vec_free(&s->tips);
    kly_vec_free(&s->hanging);
    memset(s, 0, sizeof *s);
}

bool hair_sculpt_build(const CharBase *b, const KlyCharHair *h, KlyJobSystem *jobs, HairSculpt *out) {
    ScalpGrid *g = out->grid_base == b ? out->grid : NULL;
    if (!g) kly_free(out->grid);
    out->grid = NULL;
    hair_sculpt_free(out);
    HairVol v;
    hair_vol_init(&v, &b->body0, h);
    SculptSpec sp;
    if (!sculpt_spec(&v, &sp)) {
        out->grid = g, out->grid_base = g ? b : NULL;
        return false;
    }
    if (!g) {
        hair_vol_bias(&v, b);
        g = kly_alloc(sizeof *g);
        sg_build(g, &v, b, jobs);
        g->v = NULL; /* (read while it was built only) */
    }
    out->grid = g, out->grid_base = b;
    RidgeVec rs = { 0 };
    BumpVec bumps = { 0 };
    if (sp.bumps) make_bumps(g, &v, &sp, &bumps);
    else trace_ridges(g, &v, &sp, &rs);
    U32Vec bstart = { 0 }, blist = { 0 };
    if (sp.bumps) bump_buckets(g, bumps.data, bumps.len, &bstart, &blist);
    MassCtx m = { g, &v, &sp, rs.data, rs.len, bumps.data, bumps.len, bstart.data, blist.data };
    build_mass(&m, jobs, &out->mass, &out->mass_root);
    if (v.style == KLY_CHAR_HAIR_PUFFS)
        for (int k = 0; k < v.ties; ++k) {
            KlyVec3 n = kly_v3_norm(body_sdf_grad(v.bd, v.tie[k], GB(G_HEAD)));
            float r = v.tie_r;
            uint32_t t0 = out->mass.tri.len;
            puff_cloud(&out->mass, kly_v3_add(v.tie[k], kly_v3_scale(n, 0.72f * r)), n, r, &v, 0x9ffu + (uint32_t)k);
            for (int l = 0; l < 2; ++l)
                for (uint32_t i = t0; i < out->mass.tri.len; ++i) kly_vec_push(&out->mass.tri_lod[l], out->mass.tri.data[i]);
            while (out->mass_root.len < out->mass.p.len) kly_vec_push(&out->mass_root, v.tie[k]);
        }
    out->fall_y = v.hc.y - 0.035f;
    uint32_t head = GB(G_HEAD) | GB(G_NECK) | GB(G_EAR_L) | GB(G_EAR_R) | GB(G_NOSE);
    uint32_t body = head | GB(G_TORSO) | GB(G_CHEST) | GB(G_ARM_L) | GB(G_ARM_R);
    for (uint32_t k = 0; k < rs.len; ++k) {
        const Ridge *r = &rs.data[k];
        SculptLock L;
        float rnd = shash(r->seed, 11);
        KlyVec3 end = r->P[r->n - 1];
        bool forehead = end.z > v.hc.z + 0.04f && end.y > v.bd->land[L_BROW].y;
        if (r->end == END_EXIT && sp.hang && !forehead) {
            /* (the face-framing locks longer or shorter than the back's) */
            float fr = cm_smoothstep(v.hc.z - 0.04f, v.hc.z + 0.05f, end.z);
            float len = sp.hang_len * (0.85f + 0.3f * rnd) * (1.0f + 0.35f * v.front * (2.0f * fr - 1.0f));
            if (lock_from_ridge(&m, r, true, len, 0.55f, 0.0f, 16, 0.003f + 0.006f * v.volume, 0.95f, body, &L)) {
                kly_vec_push(&out->hanging, L);
                /* an inner layer under it, between it and its neighbour,
                 * a little shorter and deeper in tone: no gaps between
                 * the locks */
                SculptLock in = L;
                for (int i = 0; i < in.n; ++i) {
                    KlyVec3 T = kly_v3_norm(kly_v3_sub(L.P[i + 1 < L.n ? i + 1 : i], L.P[i ? i - 1 : 0]));
                    KlyVec3 side = kly_v3_norm(kly_v3_cross(L.U[i], T));
                    float t = (float)i / (float)(in.n - 1);
                    in.P[i] = kly_v3_add(L.P[i], kly_v3_add(kly_v3_scale(L.U[i], -0.55f * L.ht[i] - 0.001f),
                                                            kly_v3_scale(side, 0.5f * sp.dsep * cm_smoothstep(0.0f, 0.3f, t))));
                    in.hw[i] *= 0.95f, in.ht[i] *= 0.9f, in.ao[i] *= 0.8f;
                }
                in.value -= 0.12f;
                in.seed = cm_hash_u32(in.seed + 77u);
                kly_vec_push(&out->hanging, in);
            }
        } else if (r->end == END_EXIT && forehead && sp.fringe_len > 0.012f) {
            /* the fringe: locks over the forehead, their tips crisp */
            float len = sp.fringe_len * (0.75f + 0.5f * rnd);
            bool big = sp.hang;
            if (lock_from_ridge(&m, r, false, len, big ? 0.45f : 0.3f, 0.0f, big ? 10 : 7, 0.0008f, big ? 0.8f : 0.5f, head, &L)) {
                if (!big) lock_cap_width(&L, 0.0065f);
                kly_vec_push(big ? &out->locks : &out->tips, L);
            }
        } else if (r->end == END_EXIT && sp.tip_len > 0 && !forehead) {
            /* tips past the hairline, lying close on the skin: one down
             * each sideburn, a few at the nape, none over the ears */
            KlyVec3 ear = v.bd->land[end.x > v.hc.x ? L_EAR_L : L_EAR_R];
            bool sideburn = end.z > ear.z - 0.004f && end.y < ear.y + 0.03f;
            bool nape = end.z < v.hc.z - 0.015f && end.y < v.hc.y - 0.02f;
            float len = sp.tip_len * (0.7f + 0.6f * rnd) * (sideburn ? 1.0f : 1.0f - 0.3f * v.front);
            if ((sideburn || (nape && rnd < 0.6f)) &&
                lock_from_ridge(&m, r, false, len, sideburn ? 0.8f : sp.tip_gravity, 0.0f, 6, 0.0004f, sideburn ? 0.32f : 0.30f, head, &L)) {
                /* (narrow: tips, not flaps) */
                lock_cap_width(&L, 0.0040f);
                kly_vec_push(&out->tips, L);
            }
        } else if (r->end == END_TIP && rnd < sp.lift_prob && r->s[r->n - 1] > 0.04f && end.z < v.hc.z + 0.01f && end.y > v.hc.y) {
            /* a lock's end lifting a little out of the mass: the
             * silhouette breaks */
            float len = 0.008f + 0.008f * shash(r->seed, 12);
            if (lock_from_ridge(&m, r, false, len, 0.1f, sp.tip_lift + 0.15f, 4, 0.001f, 0.45f, head, &L)) kly_vec_push(&out->tips, L);
        }
    }
    if (sp.ringlets) make_ringlets(&m, &v, &out->locks, &out->tips);
    kly_vec_free(&rs);
    kly_vec_free(&bumps);
    kly_vec_free(&bstart);
    kly_vec_free(&blist);
    return out->mass.p.len > 0;
}

/* ---- braids, twists and locs: their relief ---- */

void hair_tube_relief(CharPart *p, uint32_t first, const KlyVec3 *pts, uint32_t n, int sides, int kind, float period, uint32_t seed,
                      bool col) {
    if (col)
        while (p->col.len < first) kly_vec_push(&p->col, kly_v4(1, 0.5f, 0.5f, 1));
    float along = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (i) along += kly_v3_dist(pts[i], pts[i - 1]);
        float ph = along / fmaxf(period, 1e-4f);
        for (int s = 0; s < sides; ++s) {
            uint32_t v = first + i * (uint32_t)sides + (uint32_t)s;
            if (v >= p->p.len) break;
            float th = 6.2831853f * (float)s / (float)sides, thf = th > KLY_PI ? th - 6.2831853f : th;
            float c, f, ao;
            if (kind == HAIR_RELIEF_BRAID) {
                /* the classic stylized braid: lobes in chevrons, the
                 * strands crossing over the middle in turn */
                c = cm_cos(6.2831853f * ph + 1.7f * fabsf(thf));
                f = 0.84f + 0.20f * c, ao = 0.5f + 0.5f * (0.5f + 0.5f * c);
            } else if (kind == HAIR_RELIEF_TWIST) {
                /* two ropes wound round each other */
                c = cm_cos(2.0f * (6.2831853f * ph + th));
                f = 0.84f + 0.18f * c, ao = 0.55f + 0.45f * (0.5f + 0.5f * c);
            } else {
                /* a loc: rope-like, its thickness irregular along it */
                float nz = cm_noise3(kly_v3(along * 45.0f, cm_cos(th) * 0.8f, cm_sin(th) * 0.8f), seed);
                c = nz;
                f = 1.0f + 0.16f * nz, ao = 0.8f + 0.2f * nz;
            }
            KlyVec3 d = kly_v3_sub(p->p.data[v], pts[i]);
            p->p.data[v] = kly_v3_add(pts[i], kly_v3_scale(d, f));
            if (col) kly_vec_push(&p->col, kly_v4(cm_saturate(ao), cm_saturate(0.5f + 0.18f * c), 0.5f, 1));
        }
    }
    if (col)
        while (p->col.len < p->p.len) kly_vec_push(&p->col, kly_v4(0.7f, 0.5f, 0.5f, 1));
}
