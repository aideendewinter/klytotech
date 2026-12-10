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

/* The section's corners round the lock: cos and sin of each, scaled onto
 * the section (char_hairfield's rounded section: fuller than an ellipse,
 * no plank's edges; the same surface as the lock's strokes in the mass's
 * field). */
static void lock_section(float *c, float *s) {
    for (int k = 0; k < SCULPT_SIDES; ++k) {
        float th = 6.2831853f * (float)k / (float)SCULPT_SIDES, cc = cm_cos(th), ss = cm_sin(th), r = hf_section_scale(cc, ss);
        c[k] = cc * r, s[k] = ss * r;
    }
}

static uint32_t lock_frames(const SculptLock *l, KlyVec3 *T_out, KlyVec3 *X, KlyVec3 *Y) {
    const int n = l->n;
    uint32_t senses = SCULPT_SENSES_SET;
    KlyVec3 prev_side = kly_v3(0, 0, 0), Tn = kly_v3(0, -1, 0);
    for (int i = 0; i < n; ++i) {
        KlyVec3 T = kly_v3_sub(l->P[i + 1 < n ? i + 1 : i], l->P[i ? i - 1 : 0]);
        T = kly_v3_len2(T) > 1e-14f ? kly_v3_norm(T) : (i ? Tn : kly_v3(0, -1, 0));
        Tn = T;
        if (T_out) T_out[i] = T;
        KlyVec3 up = kly_v3_sub(l->U[i], kly_v3_scale(T, kly_v3_dot(l->U[i], T)));
        up = kly_v3_len2(up) > 1e-12f ? kly_v3_norm(up) : cm_perp(T);
        KlyVec3 side = kly_v3_norm(kly_v3_cross(up, T));
        /* (by the template's senses where it has them: near a quarter
         * turn between rings the rule's choice would flip with the
         * slightest move) */
        bool rev = l->senses & SCULPT_SENSES_SET ? (l->senses >> i) & 1u : i && kly_v3_dot(side, prev_side) < 0;
        if (rev) side = kly_v3_neg(side), up = kly_v3_neg(up), senses |= 1u << i;
        prev_side = side;
        float t = n > 1 ? (float)i / (float)(n - 1) : 0.0f;
        float tw = l->twist * t, ct = cm_cos(tw), st = cm_sin(tw);
        X[i] = kly_v3_add(kly_v3_scale(side, ct), kly_v3_scale(up, st));
        Y[i] = kly_v3_sub(kly_v3_scale(up, ct), kly_v3_scale(side, st));
    }
    return senses;
}

void sculpt_lock_frames(const SculptLock *l, KlyVec3 *T, KlyVec3 *X, KlyVec3 *Y) { lock_frames(l, T, X, Y); }

uint32_t sculpt_lock_senses(const SculptLock *l) {
    KlyVec3 X[SCULPT_PTS], Y[SCULPT_PTS];
    return lock_frames(l, NULL, X, Y);
}

uint32_t sculpt_lock_rings(const SculptLock *l, int first, int last, HfRing *out) {
    KlyVec3 X[SCULPT_PTS], Y[SCULPT_PTS];
    sculpt_lock_frames(l, NULL, X, Y);
    uint32_t n = 0;
    for (int i = KLY_MAX(first, 0); i <= last && i < l->n; ++i)
        out[n++] = (HfRing){ l->P[i], X[i], Y[i], l->hw[i], l->ht[i], l->ht[i] * l->flat };
    return n;
}

/* A lock's vertices' positions (sculpt_lock_verts of them, in
 * sculpt_lock_mesh's order: the rings from sculpt_lock_first, then the
 * two ends) and each ring's direction along it (T, n). The first ring of a
 * lock that joins the mass lies a little inside the mass's surface (the
 * sweep comes out of it where the two surfaces are one). */
static void lock_points(const SculptLock *l, KlyVec3 *out, KlyVec3 *T_out) {
    const int S = SCULPT_SIDES, n = l->n, r0 = sculpt_lock_first(l);
    float cs[SCULPT_SIDES], sn[SCULPT_SIDES];
    lock_section(cs, sn);
    KlyVec3 T[SCULPT_PTS], X[SCULPT_PTS], Y[SCULPT_PTS];
    sculpt_lock_frames(l, T, X, Y);
    if (T_out) memcpy(T_out, T, sizeof(KlyVec3) * (size_t)n);
    for (int i = r0; i < n; ++i) {
        float in = r0 > 0 && i == r0 ? 0.85f : 1.0f;
        for (int k = 0; k < S; ++k) {
            float x = cs[k] * l->hw[i] * in, y = sn[k] * l->ht[i] * (sn[k] < 0 ? l->flat : 1.0f) * in;
            out[(i - r0) * S + k] = kly_v3_add(l->P[i], kly_v3_add(kly_v3_scale(X[i], x), kly_v3_scale(Y[i], y)));
        }
    }
    /* the root closed inside the mass, the tip drawn to a point */
    float tl = n > 1 ? fminf(l->hw[n - 1], l->ht[n - 1]) * 1.5f : 0.0f;
    out[(n - r0) * S] = kly_v3_sub(l->P[r0], kly_v3_scale(T[r0], 0.3f * l->ht[r0]));
    out[(n - r0) * S + 1] = kly_v3_add(l->P[n - 1], kly_v3_scale(T[n - 1], tl));
}

void sculpt_lock_points(const SculptLock *l, KlyVec3 *out) { lock_points(l, out, NULL); }

void sculpt_lock_mesh(CharPart *out, const SculptLock *l) {
    const int S = SCULPT_SIDES, n = l->n, r0 = sculpt_lock_first(l), m = n - r0;
    uint32_t first = out->p.len;
    float phase = 6.2831853f * shash(l->seed, 1);
    KlyVec3 pts[SCULPT_PTS * SCULPT_SIDES + 2], Ts[SCULPT_PTS];
    lock_points(l, pts, Ts);
    float cs[SCULPT_SIDES], sn[SCULPT_SIDES];
    lock_section(cs, sn);
    KlyVec3 T0 = Ts[r0], Tn = Ts[n - 1];
    for (int i = r0; i < n; ++i) {
        KlyVec3 T = Ts[i];
        float t = n > 1 ? (float)i / (float)(n - 1) : 0.0f;
        for (int k = 0; k < S; ++k) {
            float th = 6.2831853f * (float)k / (float)S, s = cm_sin(th);
            KlyVec3 p = pts[(i - r0) * S + k];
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
    uint32_t root = part_vertex(out, pts[m * S], kly_v2(0.5f, 0), 0);
    kly_vec_push(&out->col, kly_v4(l->ao[r0] * 0.6f, 0.3f, cm_saturate(0.5f + 0.5f * l->shift), 1));
    kly_vec_push(&out->dir, T0);
    uint32_t tip = part_vertex(out, pts[m * S + 1], kly_v2(0.5f, 1), 0);
    kly_vec_push(&out->col, kly_v4(l->ao[n - 1], cm_saturate(0.5f + 0.5f * (l->value + 0.1f)), cm_saturate(0.5f + 0.5f * l->shift), 1));
    kly_vec_push(&out->dir, Tn);
    /* winding: outward (checked on the first band of quads) */
    bool flip = false;
    if (m > 1) {
        KlyVec3 a = out->p.data[first], b = out->p.data[first + (uint32_t)S], c = out->p.data[first + (uint32_t)S + 1];
        KlyVec3 fn = kly_v3_cross(kly_v3_sub(b, a), kly_v3_sub(c, a));
        KlyVec3 mid = kly_v3_scale(kly_v3_add(kly_v3_add(a, b), c), 1.0f / 3.0f);
        KlyVec3 ctr = kly_v3_scale(kly_v3_add(l->P[r0], l->P[r0 + 1]), 0.5f);
        flip = kly_v3_dot(fn, kly_v3_sub(mid, ctr)) < 0;
    }
#define TRI_(a_, b_, c_) (flip ? part_tri(out, (a_), (c_), (b_)) : part_tri(out, (a_), (b_), (c_)))
    for (int i = 0; i + 1 < m; ++i)
        for (int k = 0; k < S; ++k) {
            uint32_t a = first + (uint32_t)(i * S + k), b = first + (uint32_t)((i + 1) * S + k);
            uint32_t c = first + (uint32_t)((i + 1) * S + (k + 1) % S), d = first + (uint32_t)(i * S + (k + 1) % S);
            TRI_(a, b, c);
            TRI_(a, c, d);
        }
    for (int k = 0; k < S; ++k) {
        uint32_t a = first + (uint32_t)k, d = first + (uint32_t)((k + 1) % S);
        TRI_(root, a, d);
        uint32_t e = first + (uint32_t)((m - 1) * S + k), f = first + (uint32_t)((m - 1) * S + (k + 1) % S);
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
        for (int i = 0; i + 1 < m;) {
            int j = KLY_MIN(i + step, m - 1);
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
            uint32_t e = first + (uint32_t)((m - 1) * S + k), f = first + (uint32_t)((m - 1) * S + (k + 2) % S);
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
    const CharField *fd;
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
        if (!field_ray(g->fd, g->o, d, GB(G_HEAD), 0.3f, &p)) continue;
        /* over the head's mesh, not the field */
        g->r[i] = kly_v3_dist(p, g->o) + hair_vol_bias_at(g->v, p);
    }
}

static void sg_build(ScalpGrid *g, const HairVol *v, const CharBase *b, KlyJobSystem *jobs) {
    g->fd = v->fd;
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
    int grid;         /* the base layer's columns across the disc */
    int dc_grid;      /* the mesh's columns across it (0: the base's) */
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
        /* (meshed on two thirds of them: the cloud's clumps are broad and
         * its columns spread apart far out from the scalp anyway) */
        sp->dc_grid = 64;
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

static void trace_ridges(const ScalpGrid *g, const HairVol *v, const SculptSpec *sp, const SculptLockVec *designed, RidgeVec *rs) {
    Tracer t = { g, v, sp, { 0 } };
    t.sg.cell = sp->dsep;
    t.sg.n = (int)(0.5f / t.sg.cell) + 1;
    t.sg.lo = kly_v3_sub(v->hc, kly_v3(0.25f, 0.25f, 0.25f));
    size_t cells = (size_t)t.sg.n * (size_t)t.sg.n * (size_t)t.sg.n;
    t.sg.head = kly_alloc(sizeof(int32_t) * cells);
    for (size_t i = 0; i < cells; ++i) t.sg.head[i] = -1;
    /* the cut's designed locks first: no streamline runs where they lie
     * (their points on the scalp, every few millimetres, as lines of
     * their own) */
    for (uint32_t k = 0; designed && k < designed->len; ++k) {
        const SculptLock *L = &designed->data[k];
        for (int i = 0; i < L->n; ++i) {
            KlyVec3 s, d;
            if (!sg_onto(g, L->P[i], &s, &d)) continue;
            sgrid_add(&t.sg, s, -2 - (int32_t)k);
            KlyVec3 T = kly_v3_sub(L->P[i + 1 < L->n ? i + 1 : i], L->P[i ? i - 1 : 0]), x = kly_v3_cross(d, T);
            if (kly_v3_len2(x) < 1e-12f) continue;
            x = kly_v3_norm(x);
            /* (across its width too) */
            for (int sd = -1; sd <= 1; sd += 2) {
                KlyVec3 q, dq;
                if (sg_onto(g, kly_v3_add(s, kly_v3_scale(x, 0.6f * (float)sd * L->hw[i])), &q, &dq)) sgrid_add(&t.sg, q, -2 - (int32_t)k);
            }
        }
    }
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

/* ---- the mass: a field of strokes over a base layer ----
 *
 * The base layer is what lies under the locks: a shell over the scalp as
 * thick as the style's volume there (thinner at the sides, a valley at
 * the parting, tapering to the hairline and diving under the skin past
 * it; coily and curly hair's a cloud, an ellipsoid round the head). It is
 * a height over the scalp per column of the disc grid (the old mass's
 * height field without its locks), so it costs a lookup. The locks are
 * strokes: the ridges (streamlines of the growth field) lying on it, a
 * cloud's clumps, the cut's designed locks (rising off it, curling under,
 * passing over the others) and the first rings of every lock that leaves
 * the mass. */

#define HF_KIND_SHIFT 24
enum { STROKE_RIDGE = 1, STROKE_WHORL, STROKE_BUMP, STROKE_LOCK };

struct SculptBase {
    const ScalpGrid *g;
    int N;
    float span;
    KlyVec3 *s, *d;  /* per column: the scalp point and its ray */
    uint8_t *ok;
    float *R, *H, *E; /* the base's distance along the ray; its height over the scalp; how far inside the hair (< 0 out) */
};

typedef struct MassCtx {
    const ScalpGrid *g;
    const HairVol *v;
    const SculptSpec *sp;
    const Ridge *ridges;
    uint32_t nr;
    const Bump *bumps;
    uint32_t nb;
    struct SculptBase *base;
} MassCtx;

/* How far past the hairline the mass reaches at scalp point s (over the
 * forehead only: a cloud comes round onto it, never down the temples). */
static float ext_at(const MassCtx *m, KlyVec3 s) {
    if (m->sp->ext <= 0) return 0.0f;
    const CharRest *bd = m->v->bd;
    return m->sp->ext * cm_smoothstep(bd->land[L_BROW].y + 0.012f, bd->land[L_BROW].y + 0.03f, s.y) *
           cm_smoothstep(m->v->hc.z + 0.03f, m->v->hc.z + 0.07f, s.z);
}

/* The coverage at scalp point s (e: how far inside the hair): the locks'
 * and the base's share of their height there. */
static float mass_cov(const MassCtx *m, KlyVec3 s, KlyVec3 d, float e) {
    const SculptSpec *sp = m->sp;
    const HairVol *v = m->v;
    if (sp->bumps) {
        float face = cm_smoothstep(v->hc.z - 0.01f, v->hc.z + 0.05f, s.z);
        float T = sp->base;
        KLY_UNUSED(d);
        float xr = cm_saturate(e / fmaxf(cm_lerp(0.18f, 1.1f, face) * T, 0.006f));
        return cm_lerp(sqrtf(1.0f - (1.0f - xr) * (1.0f - xr)), cm_pow(cm_smoothstep(0.0f, 1.0f, xr), 0.8f), face);
    }
    float cov = sqrtf(cm_smoothstep(0.0f, sp->band, e));
    /* short hair tapers close at the back and sides (a cut, not a cap) */
    if (v->style == KLY_CHAR_HAIR_SHORT) cov *= 0.45f + 0.55f * cm_smoothstep(v->hc.y - 0.07f, v->hc.y + 0.02f, s.y);
    return cov;
}

/* The base layer's height over scalp point s (ray d, e inside the hair). */
static float base_height(const MassCtx *m, KlyVec3 s, KlyVec3 d, float e) {
    const SculptSpec *sp = m->sp;
    const HairVol *v = m->v;
    float cov = mass_cov(m, s, d, e), base;
    if (sp->bumps) {
        /* a cloud: its outer surface a round ellipsoid about the head
         * grown by the cloud's thickness (the height along each ray to it),
         * not the skull's shape grown out; taller or wider by the volume's
         * distribution, reaching further forward with the length in front */
        const CharRest *bd = v->bd;
        float T = sp->base, topd = bd->land[L_HEAD_TOP].y - v->hc.y, back = v->hc.z - bd->land[L_HEAD_BACK].z;
        float hw = bd->land[L_EAR_L].x - v->hc.x, frontd = bd->land[L_BROW].z - v->hc.z;
        KlyVec3 C = kly_v3_add(v->hc, kly_v3(0, 0.18f * topd, -0.12f * back));
        KlyVec3 R = kly_v3((hw + 0.004f + 1.0f * T) * (1.0f - 0.06f * v->top), (0.82f * topd + 1.0f * T) * (1.0f + 0.10f * v->top),
                           d.z > 0 ? frontd + 0.12f * back + (0.55f + 0.25f * v->front) * T : 0.88f * back + 1.0f * T);
        KlyVec3 oc = kly_v3_sub(m->g->o, C);
        KlyVec3 ea = kly_v3(d.x / R.x, d.y / R.y, d.z / R.z), eb = kly_v3(oc.x / R.x, oc.y / R.y, oc.z / R.z);
        float A = kly_v3_dot(ea, ea), Bq = kly_v3_dot(ea, eb), Cq = kly_v3_dot(eb, eb) - 1.0f, disc = Bq * Bq - A * Cq;
        base = 0.004f;
        if (disc > 0) base = fmaxf((-Bq + sqrtf(disc)) / A - kly_v3_dist(s, m->g->o), 0.004f);
    } else {
        float top = cm_smoothstep(v->hc.y - 0.01f, v->hc.y + 0.06f, s.y);
        base = sp->base * cm_lerp(sp->side, 1.0f, top);
        if (sp->part_gap > 0) {
            /* the parting: a valley along it on top, the scalp showing
             * (ending in front of the crown, where the locks fan out) */
            float pd = fabsf(s.x - v->part_x), on = top * cm_smoothstep(v->crown.z + 0.015f, v->crown.z + 0.05f, s.z);
            base *= cm_lerp(1.0f, 0.3f + 0.7f * cm_smoothstep(0.4f * sp->part_gap, 3.0f * sp->part_gap, pd), on);
        }
    }
    float H = sp->lift0 + cov * base;
    /* past the hairline it dives under the skin (where the mesh's columns
     * stop meshing it) */
    if (e < 0) H = sp->lift0 - (sp->lift0 + 0.002f) * cm_smoothstep(0.0f, 0.004f, -e);
    return H;
}

static bool base_cell(const struct SculptBase *b, float x, float y, int *ix, int *iy, float *tx, float *ty) {
    float fx = (x + b->span) / (2.0f * b->span) * (float)(b->N - 1), fy = (y + b->span) / (2.0f * b->span) * (float)(b->N - 1);
    *ix = (int)floorf(fx), *iy = (int)floorf(fy);
    if (*ix < 0 || *iy < 0 || *ix >= b->N - 1 || *iy >= b->N - 1) return false;
    *tx = fx - (float)*ix, *ty = fy - (float)*iy;
    int N = b->N, i = *iy * N + *ix;
    return b->ok[i] && b->ok[i + 1] && b->ok[i + N] && b->ok[i + N + 1];
}

static float base_lerp(const struct SculptBase *b, const float *a, int ix, int iy, float tx, float ty) {
    int N = b->N, i = iy * N + ix;
    return cm_lerp(cm_lerp(a[i], a[i + 1], tx), cm_lerp(a[i + N], a[i + N + 1], tx), ty);
}

/* The base layer's field: the distance along the ray past its surface. */
static float base_eval(const void *ctx, KlyVec3 p) {
    const struct SculptBase *b = ctx;
    float x, y, tx, ty;
    int ix, iy;
    sg_param(b->g, p, &x, &y);
    if (!base_cell(b, x, y, &ix, &iy, &tx, &ty)) return 0.02f;
    return kly_v3_dist(p, b->g->o) - base_lerp(b, b->R, ix, iy, tx, ty);
}

/* The base's height over the scalp at scalp point s. */
static float base_h_at(const struct SculptBase *b, KlyVec3 s) {
    float x, y, tx, ty;
    int ix, iy;
    sg_param(b->g, s, &x, &y);
    if (!base_cell(b, x, y, &ix, &iy, &tx, &ty)) return 0.0f;
    return base_lerp(b, b->H, ix, iy, tx, ty);
}

typedef struct BaseJob {
    const MassCtx *m;
    struct SculptBase *b;
} BaseJob;

static void base_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    BaseJob *j = ctx;
    struct SculptBase *b = j->b;
    const MassCtx *m = j->m;
    for (uint32_t i = begin; i < end; ++i) {
        int ix = (int)(i % (uint32_t)b->N), iy = (int)(i / (uint32_t)b->N);
        float x = -b->span + 2.0f * b->span * (float)ix / (float)(b->N - 1), y = -b->span + 2.0f * b->span * (float)iy / (float)(b->N - 1);
        b->ok[i] = sqrtf(x * x + y * y) <= b->span && sg_scalp(b->g, x, y, &b->s[i], &b->d[i]);
        if (!b->ok[i]) {
            b->d[i] = kly_v3(0, 0, 0);
            continue;
        }
        b->E[i] = inside_hair(m->v, b->s[i]) + ext_at(m, b->s[i]);
        b->H[i] = base_height(m, b->s[i], b->d[i], b->E[i]);
    }
}

static struct SculptBase *base_build(const MassCtx *m, KlyJobSystem *jobs) {
    struct SculptBase *b = kly_calloc(1, sizeof *b);
    int N = m->sp->grid;
    b->g = m->g, b->N = N, b->span = m->g->psi;
    size_t n = (size_t)N * (size_t)N;
    b->s = kly_calloc(n, sizeof(KlyVec3)), b->d = kly_calloc(n, sizeof(KlyVec3));
    b->ok = kly_calloc(n, 1);
    b->R = kly_calloc(n, sizeof(float)), b->H = kly_calloc(n, sizeof(float)), b->E = kly_calloc(n, sizeof(float));
    BaseJob j = { m, b };
    kly_job_parallel_for(jobs, (uint32_t)n, 64, base_chunk, &j);
    /* a sculptor's soft passes over it, inside the hair */
    float *hs = kly_alloc(sizeof(float) * n);
    for (int it = 0; it < m->sp->smooth; ++it) {
        memcpy(hs, b->H, sizeof(float) * n);
        for (int iy = 1; iy + 1 < N; ++iy)
            for (int ix = 1; ix + 1 < N; ++ix) {
                int i = iy * N + ix;
                if (!b->ok[i] || b->E[i] <= 0 || !b->ok[i - 1] || !b->ok[i + 1] || !b->ok[i - N] || !b->ok[i + N]) continue;
                b->H[i] = 0.5f * hs[i] + 0.125f * (hs[i - 1] + hs[i + 1] + hs[i - N] + hs[i + N]);
            }
    }
    kly_free(hs);
    for (size_t i = 0; i < n; ++i) b->R[i] = b->ok[i] ? kly_v3_dist(b->s[i], m->g->o) + b->H[i] : 0.0f;
    return b;
}

static void base_free(struct SculptBase *b) {
    if (!b) return;
    kly_free(b->s), kly_free(b->d), kly_free(b->ok), kly_free(b->R), kly_free(b->H), kly_free(b->E);
    kly_free(b);
}

/* ---- the cut's designed locks ---- */

/* A designed lock: rooted at a bearing from the head's centre (x towards
 * the fuller side of the parting), heading off along the scalp (x the
 * same), turning, rising off the mass by `lift` and, with `curl`, rolling
 * over and under itself at its end (radians). */
typedef struct DesignLock {
    float root[3], head[3];
    float len, w, lift, curl, turn;
} DesignLock;

/* The cut's designed layout (the recipe's sliders shape it); its count. */
static int design_layout(const HairVol *v, DesignLock *out) {
    float fr = v->fringe, top = 0.5f + 0.5f * v->top, vol = v->volume, front = 1.0f + 0.25f * v->front;
    switch (v->style) {
    case KLY_CHAR_HAIR_SHORT:
        /* the front: a big lock swept from the parting across the
         * forehead, lifted and rolled under at its end (more with the
         * fringe forward), a second behind it over the top, a short one
         * the other way */
        out[0] = (DesignLock){ { 0.02f, 0.92f, 0.62f }, { 1.0f, 0.0f, 0.5f + 0.7f * fr }, (0.10f + 0.04f * fr) * front, 0.020f,
                               0.004f + 0.010f * top * (0.5f + vol), 0.8f + 2.6f * fr, 0.35f };
        out[1] = (DesignLock){ { 0.10f, 1.0f, 0.30f }, { 1.0f, 0.0f, 0.25f + 0.5f * fr }, 0.12f * front, 0.022f,
                               0.003f + 0.007f * top * (0.5f + vol), 0.5f + 1.4f * fr, 0.25f };
        out[2] = (DesignLock){ { -0.06f, 0.95f, 0.55f }, { -1.0f, 0.0f, 0.35f }, 0.065f, 0.016f, 0.002f + 0.004f * top, 0.6f, -0.2f };
        return 3;
    case KLY_CHAR_HAIR_LONG:
        /* two locks framing the face from the parting, lifted off it
         * (the volume on top) and lying over the side's locks down past
         * the temples */
        out[0] = (DesignLock){ { 0.03f, 1.0f, 0.48f }, { 1.0f, -0.25f, 0.45f + 0.3f * fr }, 0.16f * front, 0.019f,
                               0.005f + 0.009f * top * (0.5f + vol), 0.0f, -0.35f };
        out[1] = (DesignLock){ { -0.04f, 1.0f, 0.46f }, { -1.0f, -0.25f, 0.4f + 0.3f * fr }, 0.13f * front, 0.016f,
                               0.004f + 0.006f * top * (0.5f + vol), 0.0f, 0.35f };
        return 2;
    default: return 0;
    }
}

static KlyVec3 rot_about(KlyVec3 t, KlyVec3 axis, float a) {
    return kly_v3_add(kly_v3_scale(t, cm_cos(a)), kly_v3_scale(kly_v3_cross(axis, t), cm_sin(a)));
}

/* A designed lock's sculpted lock: along the scalp at its height over the
 * base, then (curling) rolling in its own plane down and back under. */
static bool design_lock(const MassCtx *m, const DesignLock *dl, uint32_t seed, SculptLock *L) {
    memset(L, 0, sizeof *L);
    const HairVol *v = m->v;
    const ScalpGrid *g = m->g;
    float sx = v->part >= 0 ? -1.0f : 1.0f; /* the fuller side */
    KlyVec3 rd = kly_v3_norm(kly_v3(dl->root[0] * sx + (v->part_x - v->hc.x) * 8.0f, dl->root[1], dl->root[2]));
    KlyVec3 s, d;
    if (!sg_onto(g, kly_v3_add(g->o, kly_v3_scale(rd, 0.1f)), &s, &d) || inside_hair(v, s) < 0.004f) return false;
    KlyVec3 T = kly_v3(dl->head[0] * sx, dl->head[1], dl->head[2]);
    T = kly_v3_sub(T, kly_v3_scale(d, kly_v3_dot(T, d)));
    if (kly_v3_len2(T) < 1e-10f) return false;
    T = kly_v3_norm(T);
    enum { NP = 24 };
    float step = dl->len / (float)(NP - 1), tc = dl->curl > 0 ? 0.62f : 2.0f;
    KlyVec3 Tc = T, dc = d, Pc = s;
    int n = 0;
    for (int i = 0; i < NP; ++i) {
        float t = (float)i / (float)(NP - 1);
        float hw = dl->w * (0.7f + 0.3f * cm_smoothstep(0.0f, 0.2f, t)) * (1.0f - 0.45f * cm_smoothstep(0.7f, 1.0f, t));
        float ht = 0.42f * hw;
        KlyVec3 P, U;
        if (t <= tc) {
            /* lying along the scalp, rising off the base (and, uncurled,
             * coming back down onto it at its end) */
            float rise = cm_smoothstep(0.0f, 0.3f, t) * (dl->curl > 0 ? 1.0f : 1.0f - cm_smoothstep(0.6f, 1.0f, t));
            float H = base_h_at(m->base, s) + ht * 0.6f + dl->lift * rise;
            P = kly_v3_add(s, kly_v3_scale(d, H)), U = d;
            Tc = T, dc = d, Pc = P;
            /* the next scalp point along the heading, turning */
            KlyVec3 s1, d1;
            if (!sg_onto(g, kly_v3_add(s, kly_v3_scale(T, step)), &s1, &d1)) break;
            KlyVec3 Tn = kly_v3_sub(s1, s);
            Tn = kly_v3_sub(Tn, kly_v3_scale(d1, kly_v3_dot(Tn, d1)));
            if (kly_v3_len2(Tn) < 1e-12f) break;
            T = rot_about(kly_v3_norm(Tn), d1, dl->turn * step / dl->len);
            s = s1, d = d1;
        } else {
            /* rolling over: the direction turns down through the mass's
             * normal and back under (its out-axis turning with it) */
            float a = dl->curl * (t - tc) / (1.0f - tc);
            KlyVec3 dir = kly_v3_sub(kly_v3_scale(Tc, cm_cos(a)), kly_v3_scale(dc, cm_sin(a)));
            Pc = kly_v3_add(Pc, kly_v3_scale(dir, step));
            P = Pc, U = kly_v3_add(kly_v3_scale(dc, cm_cos(a)), kly_v3_scale(Tc, cm_sin(a)));
        }
        L->P[n] = P, L->U[n] = U, L->hw[n] = hw, L->ht[n] = ht;
        L->ao[n] = cm_lerp(0.75f, 1.0f, cm_smoothstep(0.0f, 0.25f, t));
        n++;
    }
    if (n < 4) return false;
    L->n = n;
    L->flat = 0.8f;
    L->seed = seed;
    L->value = (shash(seed, 2) - 0.5f) * 0.18f;
    L->shift = (shash(seed, 3) - 0.5f) * 0.6f;
    L->join = n; /* all of it in the field */
    return true;
}

/* ---- the field and its mesh ---- */

typedef struct LockRef {
    const SculptLock *L;
    int first; /* its first ring in the field's strokes */
} LockRef;

typedef struct FieldBuild {
    const MassCtx *m;
    HairField *f;
    Vec3Vec ring_T; /* per field ring: along the stroke */
    KlyVec(float) ring_s;
    KlyVec(LockRef) locks;
} FieldBuild;

static void add_rings(FieldBuild *fb, const HfRing *r, uint32_t n, uint32_t kind, uint32_t idx, const float *along) {
    if (!n) return;
    hf_add_stroke(fb->f, r, n, kind << HF_KIND_SHIFT | idx);
    for (uint32_t i = 0; i < n; ++i) {
        KlyVec3 T = n > 1 ? kly_v3_sub(r[i + 1 < n ? i + 1 : i].p, r[i ? i - 1 : 0].p) : kly_v3(0, 0, 0);
        kly_vec_push(&fb->ring_T, kly_v3_len2(T) > 1e-14f ? kly_v3_norm(T) : kly_v3(0, 0, 0));
        kly_vec_push(&fb->ring_s, along ? along[i] : 0.0f);
    }
}

/* A lock's rings up to `last` as a stroke. */
static void add_lock(FieldBuild *fb, const SculptLock *L, int last) {
    HfRing r[SCULPT_PTS];
    float along[SCULPT_PTS];
    uint32_t n = sculpt_lock_rings(L, 0, last, r);
    float s = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (i) s += kly_v3_dist(L->P[i], L->P[i - 1]);
        along[i] = s;
    }
    LockRef lr = { L, 0 };
    kly_vec_push(&fb->locks, lr);
    add_rings(fb, r, n, STROKE_LOCK, fb->locks.len - 1, along);
}

static void field_strokes(FieldBuild *fb) {
    const MassCtx *m = fb->m;
    const SculptSpec *sp = m->sp;
    const HairVol *v = m->v;
    const ScalpGrid *g = m->g;
    /* the ridges, lying on the base (every other point of their lines) */
    for (uint32_t k = 0; k < m->nr; ++k) {
        const Ridge *r = &m->ridges[k];
        HfRing rg[RIDGE_PTS];
        float along[RIDGE_PTS];
        uint32_t n = 0;
        for (int i = 0; i < r->n; i += (i + 2 < r->n || i == r->n - 1) ? 2 : r->n - 1 - i) {
            KlyVec3 s = r->P[i], d = kly_v3_norm(kly_v3_sub(s, g->o));
            float e = inside_hair(v, s);
            float cov = mass_cov(m, s, d, e);
            KlyVec3 x = kly_v3_cross(d, r->T[i]);
            x = kly_v3_len2(x) > 1e-12f ? kly_v3_norm(x) : cm_perp(d);
            float ht = fmaxf(cov * r->h[i], 0.0003f);
            rg[n] = (HfRing){ kly_v3_add(s, kly_v3_scale(d, base_h_at(m->base, s))), x, d, r->w[i], ht, fmaxf(ht, 0.002f) };
            along[n++] = r->s[i];
            if (i == r->n - 1) break;
        }
        add_rings(fb, rg, n, STROKE_RIDGE, k, along);
    }
    /* the crown's whorl: a low mound where the locks start round it, not a
     * hole between their roots */
    if (!sp->bumps && !v->ties && !sp->no_whorl) {
        KlyVec3 s, d;
        if (sg_onto(g, v->crown, &s, &d)) {
            float h = 0.7f * sp->hfac * sp->wfac * sp->dsep;
            HfRing r = { kly_v3_add(s, kly_v3_scale(d, base_h_at(m->base, s))), cm_perp(d), d, 0.022f, h, h };
            add_rings(fb, &r, 1, STROKE_WHORL, 0, NULL);
        }
    }
    /* a cloud's clumps (the smaller ones over the big ones) */
    for (uint32_t k = 0; k < m->nb; ++k) {
        const Bump *b = &m->bumps[k];
        KlyVec3 s, d;
        if (!sg_onto(g, kly_v3_add(g->o, kly_v3_scale(b->d, 0.1f)), &s, &d)) continue;
        float e = inside_hair(v, s) + ext_at(m, s);
        float on = cm_smoothstep(0.2f, 0.9f, mass_cov(m, s, d, e));
        if (on <= 0.02f) continue;
        float H = base_h_at(m->base, s);
        if (b->small) {
            /* riding on the big clumps there */
            float rad = kly_v3_dist(s, g->o) + H, top = 0;
            for (uint32_t q = 0; q < m->nb; ++q) {
                const Bump *bb = &m->bumps[q];
                if (bb->small) continue;
                float c = kly_v3_dot(d, bb->d);
                if (c < 0.9f) continue;
                float dist = cm_acos(cm_clamp(c, -1.0f, 1.0f)) * rad;
                if (dist < bb->r) {
                    float x = dist / bb->r;
                    top = fmaxf(top, bb->h * sqrtf(1.0f - x * x));
                }
            }
            H += top * cm_smoothstep(0.2f, 0.9f, mass_cov(m, s, d, e));
        }
        HfRing r = { kly_v3_add(s, kly_v3_scale(d, H)), cm_perp(d), d, b->r, fmaxf(b->h * on, 0.0005f), b->h };
        add_rings(fb, &r, 1, STROKE_BUMP, k, NULL);
    }
}

/* How far up each column the field must be evaluated: over the base and
 * every stroke near it (the margin past both). */
/* The mesh's columns: N across the base's disc (the scalp's rays at
 * their places), and each one's base height. */
typedef struct DcCols {
    int N;
    float span;
    KlyVec3 *s, *d;
    uint8_t *ok;
    float *H;
} DcCols;

typedef struct DcJob {
    const struct SculptBase *b;
    DcCols *c;
} DcJob;

static void dc_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const DcJob *j = ctx;
    const struct SculptBase *b = j->b;
    DcCols *c = j->c;
    int N = c->N;
    for (uint32_t i = begin; i < end; ++i) {
        int ix = (int)(i % (uint32_t)N), iy = (int)(i / (uint32_t)N);
        float x = -b->span + 2.0f * b->span * (float)ix / (float)(N - 1), y = -b->span + 2.0f * b->span * (float)iy / (float)(N - 1);
        float tx, ty;
        int bx, by;
        c->ok[i] = sqrtf(x * x + y * y) <= b->span && base_cell(b, x, y, &bx, &by, &tx, &ty) && sg_scalp(b->g, x, y, &c->s[i], &c->d[i]);
        if (!c->ok[i]) {
            c->d[i] = kly_v3(0, 0, 0);
            continue;
        }
        c->H[i] = base_lerp(b, b->H, bx, by, tx, ty);
    }
}

static void dc_cols(const struct SculptBase *b, int N, KlyJobSystem *jobs, DcCols *c) {
    c->N = N, c->span = b->span;
    size_t n = (size_t)N * (size_t)N;
    if (N == b->N) {
        c->s = b->s, c->d = b->d, c->ok = b->ok, c->H = b->H;
        return;
    }
    c->s = kly_calloc(n, sizeof(KlyVec3)), c->d = kly_calloc(n, sizeof(KlyVec3));
    c->ok = kly_calloc(n, 1), c->H = kly_calloc(n, sizeof(float));
    DcJob j = { b, c };
    kly_job_parallel_for(jobs, (uint32_t)n, 64, dc_chunk, &j);
}

static void dc_cols_free(const struct SculptBase *b, DcCols *c) {
    if (c->s == b->s) return;
    kly_free(c->s), kly_free(c->d), kly_free(c->ok), kly_free(c->H);
}

static void column_tops(const struct SculptBase *b, const DcCols *c, const HairField *f, float z0, float dz, int nz, int16_t *ztop) {
    int N = c->N;
    const ScalpGrid *g = b->g;
    float M = f->margin;
    for (int i = 0; i < N * N; ++i) {
        if (!c->ok[i]) continue;
        ztop[i] = (int16_t)KLY_CLAMP((int)ceilf((c->H[i] + M - z0) / dz) + 1, 1, nz - 1);
    }
    float cellw = 2.0f * c->span / (float)(N - 1);
    for (uint32_t si = 0; si < f->stroke.len; ++si) {
        const HfStroke *st = &f->stroke.data[si];
        for (uint32_t k = 0; k < st->n; ++k) {
            const HfRing *r = &f->ring.data[st->first + k];
            float R = fmaxf(r->hw, fmaxf(r->ht, r->hb)) + M;
            /* (half the way to the next ring: the segment's middle too) */
            if (k + 1 < st->n) R += 0.5f * kly_v3_dist(r->p, f->ring.data[st->first + k + 1].p);
            float x, y;
            sg_param(g, r->p, &x, &y);
            float psi = sqrtf(x * x + y * y), stretch = psi > 1e-3f ? fmaxf(1.0f, psi / cm_sin(fminf(psi, 3.0f))) : 1.0f;
            float a = R / 0.085f * fminf(stretch, 4.0f);
            int x0 = (int)floorf((x - a + c->span) / cellw), x1 = (int)ceilf((x + a + c->span) / cellw);
            int y0 = (int)floorf((y - a + c->span) / cellw), y1 = (int)ceilf((y + a + c->span) / cellw);
            float rr = kly_v3_dist(r->p, g->o);
            for (int iy = KLY_MAX(y0, 0); iy <= KLY_MIN(y1, N - 1); ++iy)
                for (int ix = KLY_MAX(x0, 0); ix <= KLY_MIN(x1, N - 1); ++ix) {
                    int i = iy * N + ix;
                    if (!c->ok[i]) continue;
                    float h = rr - kly_v3_dist(c->s[i], g->o) + R;
                    int z = KLY_CLAMP((int)ceilf((h - z0) / dz) + 1, 1, nz - 1);
                    if (z > ztop[i]) ztop[i] = (int16_t)z;
                }
        }
    }
}

typedef struct AttrJob {
    const MassCtx *m;
    const FieldBuild *fb;
    const HfMesh *mesh;
    KlyVec2 *uv;
    KlyVec4 *col;
    KlyVec3 *dir, *root;
} AttrJob;

/* A mass vertex's shading data: occlusion from the field (open on a lock,
 * dark in its grooves and under what overhangs it), each lock's tone,
 * strokes and highlight shift, the coverage feathered at the hairline. */
static void attr_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    AttrJob *j = ctx;
    const MassCtx *m = j->m;
    const HairField *f = j->fb->f;
    const SculptSpec *sp = m->sp;
    const HairVol *v = m->v;
    for (uint32_t i = begin; i < end; ++i) {
        KlyVec3 p = j->mesh->p.data[i], n = j->mesh->n.data[i];
        HfHit h;
        hf_eval_info(f, p, NULL, &h);
        KlyVec3 s, d;
        if (!sg_onto(m->g, p, &s, &d)) s = p, d = n;
        float e = inside_hair(v, s) + ext_at(m, s);
        /* occlusion: how much of the field closes in along the normal */
        static const float dl[3] = { 0.002f, 0.005f, 0.010f }, wl[3] = { 0.35f, 0.40f, 0.25f };
        float occ = 0;
        for (int k = 0; k < 3; ++k) occ += wl[k] * cm_saturate((dl[k] - hf_eval(f, kly_v3_add(p, kly_v3_scale(n, dl[k])))) / dl[k]);
        float ao = cm_lerp(0.6f, 1.0f, 1.0f - cm_saturate(occ));
        float val = -0.15f, shift = 0, uacross = 0.5f, along = 0;
        KlyVec3 gdir = hair_vol_growth(v, s, d);
        int kind = 0;
        uint32_t idx = 0;
        if (h.stroke >= 0 && h.base_w < 0.5f) {
            uint32_t tag = f->stroke.data[h.stroke].tag;
            kind = (int)(tag >> HF_KIND_SHIFT), idx = tag & ((1u << HF_KIND_SHIFT) - 1u);
        }
        float across = cm_clamp(h.across, -1.0f, 1.0f);
        uint32_t ra = h.ring, rb = ra + 1 < f->ring.len ? ra + 1 : ra;
        if (kind == STROKE_RIDGE || kind == STROKE_LOCK) {
            along = cm_lerp(j->fb->ring_s.data[ra], j->fb->ring_s.data[rb], h.t);
            KlyVec3 T = kly_v3_lerp(j->fb->ring_T.data[ra], j->fb->ring_T.data[rb], h.t);
            if (kly_v3_len2(T) > 1e-10f) gdir = kly_v3_norm(T);
            uacross = 0.5f + 0.5f * across;
        }
        if (kind == STROKE_RIDGE) {
            const Ridge *r = &m->ridges[idx];
            float dome = cm_pow(fmaxf(1.0f - across * across, 0.0f), sp->dome_pow);
            /* each lock its tone, a few strokes along it, its root darker */
            val = r->value + 0.08f * cm_cos(KLY_PI * 1.6f * across + 6.2831853f * shash(r->seed, 7)) -
                  0.25f * (1.0f - cm_smoothstep(0.0f, 0.03f, along)) - 0.10f * (1.0f - dome);
            shift = r->shift * dome; /* (fading into the grooves: no patchwork of bands) */
        } else if (kind == STROKE_LOCK) {
            const SculptLock *L = j->fb->locks.data[idx].L;
            float th = cm_atan2(h.out, across), lt = cm_saturate(along / 0.04f);
            val = L->value + 0.16f * cm_cos(3.0f * th + 6.2831853f * shash(L->seed, 1)) - 0.18f * (1.0f - cm_smoothstep(0.0f, 1.0f, lt)) -
                  (h.out < 0 ? 0.12f * fminf(-h.out, 1.0f) : 0.0f);
            shift = L->shift;
        } else if (kind == STROKE_BUMP) {
            float dome = cm_saturate(h.out);
            uint32_t hk = cm_hash_u32(idx * 0x45d9f3bu + 1u);
            val = (shash(hk, 1) - 0.5f) * 0.18f - 0.16f * (1.0f - dome);
            shift = (shash(hk, 2) - 0.5f) * 0.8f * dome;
            /* (round each clump: its lines rings of coils) */
            uacross = 0.1f + 0.4f * (1.0f - dome);
        }
        if (kly_v3_len2(gdir) < 1e-10f) gdir = hair_vol_growth(v, s, d);
        /* (soft values at the hairline) */
        float cov = cm_smoothstep(0.0f, sp->band, e);
        ao = cm_lerp(0.85f, ao, cov);
        /* coverage: feathered just above the hairline, broken by strands */
        KlyVec3 acr = kly_v3_cross(d, gdir);
        acr = kly_v3_len2(acr) > 1e-12f ? kly_v3_norm(acr) : cm_perp(d);
        float nz = cm_noise3(kly_v3(kly_v3_dot(s, acr) * 260.0f, kly_v3_dot(s, gdir) * 30.0f, 3.5f), v->seed ^ 0x51u);
        float alpha = cm_smoothstep(0.0f, 1.0f, (e - 0.5f * ext_at(m, s)) / 0.004f + 0.15f * nz);
        /* (what stands off the scalp, a designed or a leaving lock, is solid) */
        if (kind == STROKE_LOCK) alpha = fmaxf(alpha, cm_smoothstep(0.004f, 0.012f, kly_v3_dist(p, s)));
        j->uv[i] = kly_v2(uacross, 10.0f * along);
        j->col[i] = kly_v4(cm_saturate(ao), cm_saturate(0.5f + 0.5f * val), cm_saturate(0.5f + 0.5f * shift), alpha);
        j->dir[i] = gdir;
        j->root[i] = s;
    }
}

/* The field's strokes (base, ridges, clumps, designed locks, the free
 * locks' first rings) meshed into out->mass. */
static void build_mass(const MassCtx *m, FieldBuild *fb, KlyJobSystem *jobs, HairSculpt *out) {
    const SculptSpec *sp = m->sp;
    const struct SculptBase *b = m->base;
    HairField *f = fb->f;
    hf_prepare(f);
    int N = b->N;
    float dz = sp->bumps ? 0.0035f : 0.0025f, z0 = -(dz + 0.0005f);
    /* the layers: up to the tallest column's need */
    float hmax = 0;
    for (int i = 0; i < N * N; ++i)
        if (b->ok[i]) hmax = fmaxf(hmax, b->H[i]);
    for (uint32_t i = 0; i < f->ring.len; ++i) {
        float x, y, tx, ty;
        int ix, iy;
        const HfRing *r = &f->ring.data[i];
        sg_param(m->g, r->p, &x, &y);
        if (!base_cell(b, x, y, &ix, &iy, &tx, &ty)) continue;
        float rs = kly_v3_dist(b->s[iy * N + ix], m->g->o);
        hmax = fmaxf(hmax, kly_v3_dist(r->p, m->g->o) - rs + fmaxf(r->hw, fmaxf(r->ht, r->hb)));
    }
    int nz = KLY_CLAMP((int)ceilf((hmax + 2.0f * f->margin - z0) / dz) + 2, 4, 96);
    DcCols dc;
    dc_cols(b, sp->dc_grid ? sp->dc_grid : N, jobs, &dc);
    int16_t *ztop = kly_calloc((size_t)dc.N * dc.N, sizeof(int16_t));
    column_tops(b, &dc, f, z0, dz, nz, ztop);
    HfGrid grid = { dc.N, dc.N, nz, z0, dz, dc.s, dc.d, dc.ok, ztop, 2 };
    HfMesh mesh = { 0 };
    hf_mesh(f, &grid, jobs, &mesh);
    kly_free(ztop);
    dc_cols_free(b, &dc);
    uint32_t nv = mesh.p.len;
    AttrJob aj = { m, fb, &mesh, kly_alloc(sizeof(KlyVec2) * (nv ? nv : 1)), kly_alloc(sizeof(KlyVec4) * (nv ? nv : 1)),
                   kly_alloc(sizeof(KlyVec3) * (nv ? nv : 1)), kly_alloc(sizeof(KlyVec3) * (nv ? nv : 1)) };
    kly_job_parallel_for(jobs, nv, 64, attr_chunk, &aj);
    CharPart *mp = &out->mass;
    uint32_t first = mp->p.len;
    for (uint32_t i = 0; i < nv; ++i) {
        part_vertex(mp, mesh.p.data[i], aj.uv[i], 0);
        kly_vec_push(&mp->col, aj.col[i]);
        kly_vec_push(&mp->dir, aj.dir[i]);
        kly_vec_push(&out->mass_root, aj.root[i]);
    }
    for (uint32_t i = 0; i < mesh.tri.len; ++i) kly_vec_push(&mp->tri, first + mesh.tri.data[i]);
    for (int l = 0; l < 2; ++l)
        for (uint32_t i = 0; i < mesh.tri_lod[l].len; ++i) kly_vec_push(&mp->tri_lod[l], first + mesh.tri_lod[l].data[i]);
    kly_free(aj.uv), kly_free(aj.col), kly_free(aj.dir), kly_free(aj.root);
    hf_mesh_free(&mesh);
}

/* ---- free locks ---- */

/* Where a lock leaving the mass is clear of its base layer: the ring
 * after the first whose section is all outside it (from `lo`, at most
 * `hi`): its rings up to there join the mass's field. */
static int lock_join(const MassCtx *m, const SculptLock *L, int lo, int hi) {
    hi = KLY_MIN(hi, L->n - 2);
    if (hi < 1) return 0;
    for (int i = KLY_MAX(lo, 0); i <= hi; ++i)
        if (base_eval(m->base, L->P[i]) > fmaxf(L->ht[i], 0.5f * L->hw[i]) + 0.001f) return KLY_MIN(KLY_MAX(i + 1, lo), hi);
    return hi;
}


/* A path from p along dir, bending down by gravity and out by lift, kept
 * `clear` outside the body: n points `len` long. */
static void free_path(const CharField *fd, KlyVec3 p, KlyVec3 dir, float len, float clear, float gravity, float lift, uint32_t mask,
                      KlyVec3 *P, KlyVec3 *U, int n) {
    float step = len / (float)(n - 1);
    P[0] = p;
    U[0] = field_grad(fd, p, mask);
    for (int i = 1; i < n; ++i) {
        KlyVec3 out = U[i - 1]; /* the field's gradient at p */
        dir = kly_v3_norm(kly_v3_add(dir, kly_v3_add(kly_v3(0, -gravity, 0), kly_v3_scale(out, lift))));
        KlyVec3 q = kly_v3_add(p, kly_v3_scale(dir, step));
        for (int it = 0; it < 3; ++it) {
            KlyVec3 g;
            float d = field_sdf_grad(fd, q, mask, &g);
            if (d >= clear) break;
            q = kly_v3_add(q, kly_v3_scale(g, clear - d));
        }
        KlyVec3 dq = kly_v3_sub(q, p);
        float l = kly_v3_len(dq);
        if (l > 1e-6f) dir = kly_v3_scale(dq, 1.0f / l), q = kly_v3_add(p, kly_v3_scale(dir, step));
        P[i] = p = q;
        U[i] = field_grad(fd, q, mask);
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
                            float wfac, uint32_t mask, SculptLock *L, int *nin_out) {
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
        float H = fmaxf(base_h_at(m->base, s) + mass_cov(m, s, d, fmaxf(inside_hair(m->v, s), 0.0f)) * r->h[k], 0.003f), ht = hang ? fmaxf(0.5f * H, 0.36f * wfac * r->w[k]) : fmaxf(0.35f * H, 0.0012f);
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
    free_path(m->v->fd, L->P[nin - 1], dir, len, ht_end + clear_extra, gravity, lift, mask, P, U, nfree + 1);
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
    if (nin_out) *nin_out = nin;
    return true;
}

/* Curly hair's ringlets: each a lock wound round an axis that leaves
 * the mass and falls (kept clear of the body), a flattened ribbon facing
 * out of its helix, the helix opening below the root and closing again
 * into a spiral at its tip; their sizes and lengths varied. */
static void make_ringlets(const MassCtx *m, const HairVol *v, SculptLockVec *big, SculptLockVec *small) {
    const CharRest *bd = v->bd;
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
        float atH = base_h_at(m->base, s) + 0.5f * m->sp->bump_r;
        float rnd = shash(hk, 5), rnd2 = shash(hk, 6);
        float L = (0.034f + 0.06f * v->length) * (0.65f + 0.7f * rnd) * (front ? 0.55f + 0.3f * v->front : 1.0f);
        float R = (0.0068f + 0.0050f * v->clump) * (0.7f + 0.6f * rnd2);
        float pitch = R * cm_lerp(3.2f, 2.3f, v->coil);
        float turns = cm_clamp(L / pitch, 1.2f, 3.2f);
        float hw0 = (0.0045f + 0.0025f * v->clump) * (0.85f + 0.3f * rnd2), ht0 = 0.45f * hw0;
        /* the axis: out of the mass and down, clear of the body */
        KlyVec3 root = kly_v3_add(s, kly_v3_scale(d, 0.55f * atH));
        KlyVec3 dir = kly_v3_norm(kly_v3_add(kly_v3_scale(d, front ? 0.5f : 0.7f), kly_v3(0, -1.0f, 0)));
        enum { NA = 9 };
        KlyVec3 AP[NA], AU[NA];
        free_path(v->fd, root, dir, L, R + ht0 + 0.002f, 0.3f, 0.15f, mask, AP, AU, NA);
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
        lk.join = lock_join(m, &lk, 1, n - 3);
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
    part_free(&s->mass);
    kly_vec_free(&s->mass_root);
    kly_vec_free(&s->locks);
    kly_vec_free(&s->tips);
    kly_vec_free(&s->hanging);
    kly_vec_free(&s->designed);
    hf_free(&s->field);
    base_free(s->field_base);
    memset(s, 0, sizeof *s);
}

float hair_sculpt_field(const HairSculpt *s, KlyVec3 p) { return s->field_base ? hf_eval(&s->field, p) : 1.0f; }

/* The base's scalp grid, made the first time it is asked for (v: a
 * volume on it, biased; a bake on another thread asking meanwhile makes
 * the same and keeps whichever was first). */
static const ScalpGrid *scalp_grid(const CharBase *b, const HairVol *v, KlyJobSystem *jobs) {
    CharBase *mb = (CharBase *)(uintptr_t)b;
    ScalpGrid *g = atomic_load(&mb->scalp);
    if (g) return g;
    ScalpGrid *made = kly_alloc(sizeof *made);
    sg_build(made, v, b, jobs);
    made->v = NULL; /* (read while it was built only) */
    ScalpGrid *none = NULL;
    if (!atomic_compare_exchange_strong(&mb->scalp, &none, made)) {
        kly_free(made);
        made = none;
    }
    return made;
}

void char_sculpt_scalp_free(CharBase *b) { kly_free(atomic_exchange(&b->scalp, NULL)); }

/* ---- the base's sculpted hair, shared ---- */

/* What a build reads of the hair (hair_vol_init, the ponytail's guide
 * and tail): the style and the shape parameters, as their bits. */
#define SCULPT_KEY_N 10
static void sculpt_key(const KlyCharHair *h, uint32_t *k) {
    const float f[SCULPT_KEY_N - 1] = { h->length, h->volume, h->coil, h->clump, h->shrinkage, h->part, h->fringe, h->top, h->front };
    k[0] = (uint32_t)h->style;
    for (int i = 0; i < SCULPT_KEY_N - 1; ++i) memcpy(&k[i + 1], &f[i], sizeof(uint32_t));
}

struct SculptShared {
    HairSculpt s;
    uint32_t key[SCULPT_KEY_N];
    _Atomic uint32_t refs; /* the cache's and each holder's */
};

typedef struct SculptCache {
    KlyMutex lock;
    struct SculptShared *e[HAIR_SCULPT_KEPT];
    uint64_t used[HAIR_SCULPT_KEPT], clock;
} SculptCache;

void hair_sculpt_release(struct SculptShared *held) {
    if (!held || atomic_fetch_sub(&held->refs, 1) != 1) return;
    hair_sculpt_free(&held->s);
    kly_free(held);
}

static SculptCache *sculpt_cache(const CharBase *b) {
    CharBase *mb = (CharBase *)(uintptr_t)b;
    SculptCache *c = atomic_load(&mb->sculpts);
    if (c) return c;
    SculptCache *made = KLY_NEW(SculptCache);
    kly_mutex_init(&made->lock);
    SculptCache *none = NULL;
    if (!atomic_compare_exchange_strong(&mb->sculpts, &none, made)) {
        kly_mutex_destroy(&made->lock);
        kly_free(made);
        made = none;
    }
    return made;
}

void char_sculpt_cache_free(CharBase *b) {
    SculptCache *c = atomic_exchange(&b->sculpts, NULL);
    if (!c) return;
    for (int i = 0; i < HAIR_SCULPT_KEPT; ++i) hair_sculpt_release(c->e[i]);
    kly_mutex_destroy(&c->lock);
    kly_free(c);
}

/* The entry with key k, held once more for the caller (NULL: none);
 * under the lock. */
static struct SculptShared *sculpt_find(SculptCache *c, const uint32_t *k) {
    for (int i = 0; i < HAIR_SCULPT_KEPT; ++i)
        if (c->e[i] && !memcmp(c->e[i]->key, k, sizeof c->e[i]->key)) {
            atomic_fetch_add(&c->e[i]->refs, 1);
            c->used[i] = ++c->clock;
            return c->e[i];
        }
    return NULL;
}

#ifndef NDEBUG
static bool sc_vec_same(const void *a, const void *b, uint32_t na, uint32_t nb, size_t sz) { return na == nb && (!na || !memcmp(a, b, sz * na)); }
#define SC_SAME(x, y) sc_vec_same((x).data, (y).data, (x).len, (y).len, sizeof *(x).data)
/* Whether two builds are the same: the mass, its roots, the locks, the
 * fall line, and the field at every mass vertex. */
static bool sculpt_same(const HairSculpt *x, const HairSculpt *y) {
    const CharPart *a = &x->mass, *b = &y->mass;
    bool same = SC_SAME(a->p, b->p) && SC_SAME(a->n, b->n) && SC_SAME(a->uv, b->uv) && SC_SAME(a->tri, b->tri) && SC_SAME(a->col, b->col) &&
                SC_SAME(a->dir, b->dir) && SC_SAME(a->tri_lod[0], b->tri_lod[0]) && SC_SAME(a->tri_lod[1], b->tri_lod[1]) &&
                SC_SAME(a->skin, b->skin) && SC_SAME(x->mass_root, y->mass_root) && SC_SAME(x->locks, y->locks) &&
                SC_SAME(x->tips, y->tips) && SC_SAME(x->hanging, y->hanging) && SC_SAME(x->designed, y->designed) &&
                !memcmp(&x->fall_y, &y->fall_y, sizeof x->fall_y) && (x->field_base != NULL) == (y->field_base != NULL);
    for (uint32_t i = 0; same && i < a->p.len; ++i) {
        float fx = hair_sculpt_field(x, a->p.data[i]), fy = hair_sculpt_field(y, a->p.data[i]);
        same = !memcmp(&fx, &fy, sizeof fx);
    }
    return same;
}
#endif

const HairSculpt *hair_sculpt_get(const CharBase *b, const KlyCharHair *h, KlyJobSystem *jobs, struct SculptShared **held) {
    uint32_t k[SCULPT_KEY_N];
    sculpt_key(h, k);
    SculptCache *c = sculpt_cache(b);
    kly_mutex_lock(&c->lock);
    struct SculptShared *e = sculpt_find(c, k);
    kly_mutex_unlock(&c->lock);
    if (e) {
#ifndef NDEBUG
        /* (a kept one is what building it gives) */
        HairSculpt t = { 0 };
        hair_sculpt_build(b, h, jobs, &t);
        KLY_ASSERT(sculpt_same(&t, &e->s));
        hair_sculpt_free(&t);
#endif
        *held = e;
        return &e->s;
    }
    /* made outside the lock (a bake on another thread making the same
     * meanwhile: whichever is kept first is taken) */
    struct SculptShared *made = KLY_NEW(struct SculptShared);
    hair_sculpt_build(b, h, jobs, &made->s);
    memcpy(made->key, k, sizeof k);
    atomic_store(&made->refs, 1);
    kly_mutex_lock(&c->lock);
    e = sculpt_find(c, k);
    if (!e) {
        /* kept in a free place, else in the least recently used one's */
        int at = 0;
        for (int i = 0; i < HAIR_SCULPT_KEPT; ++i) {
            if (!c->e[i]) {
                at = i;
                break;
            }
            if (c->used[i] < c->used[at]) at = i;
        }
        struct SculptShared *old = c->e[at];
        atomic_fetch_add(&made->refs, 1);
        c->e[at] = made, c->used[at] = ++c->clock;
        kly_mutex_unlock(&c->lock);
        hair_sculpt_release(old);
        *held = made;
        return &made->s;
    }
    kly_mutex_unlock(&c->lock);
    hair_sculpt_release(made);
    *held = e;
    return &e->s;
}

bool hair_sculpt_build(const CharBase *b, const KlyCharHair *h, KlyJobSystem *jobs, HairSculpt *out) {
    const ScalpGrid *g = out->grid_base == b ? out->grid : NULL;
    out->grid = NULL;
    hair_sculpt_free(out);
    HairVol v;
    hair_vol_init(&v, &b->rest0, b->field0, h);
    SculptSpec sp;
    if (!sculpt_spec(&v, &sp)) {
        out->grid = g, out->grid_base = g ? b : NULL;
        return false;
    }
    if (!g) {
        hair_vol_bias(&v, b);
        g = scalp_grid(b, &v, jobs);
    }
    out->grid = g, out->grid_base = b;
    /* the base layer, then the cut's designed locks on it, the ridges round
     * them, a cloud's clumps */
    MassCtx m = { g, &v, &sp, NULL, 0, NULL, 0, NULL };
    m.base = out->field_base = base_build(&m, jobs);
    DesignLock dls[8];
    int nd = design_layout(&v, dls);
    for (int k = 0; k < nd; ++k) {
        SculptLock L;
        if (design_lock(&m, &dls[k], cm_hash_u32(0xd51u + (uint32_t)k * 0x9e3779b9u), &L)) kly_vec_push(&out->designed, L);
    }
    RidgeVec rs = { 0 };
    BumpVec bumps = { 0 };
    if (sp.bumps) make_bumps(g, &v, &sp, &bumps);
    else trace_ridges(g, &v, &sp, &out->designed, &rs);
    m.ridges = rs.data, m.nr = rs.len, m.bumps = bumps.data, m.nb = bumps.len;
    /* the locks that leave the mass */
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
            int nin = 0;
            if (lock_from_ridge(&m, r, true, len, 0.55f, 0.0f, 16, 0.003f + 0.006f * v.volume, 0.95f, body, &L, &nin)) {
                /* (on the head down to where it leaves the scalp: the strand
                 * rig takes it from there) */
                int exit = 0;
                while (exit + 1 < L.n && L.P[exit].y > out->fall_y) exit++;
                L.join = lock_join(&m, &L, KLY_MAX(nin - 1, 1), exit);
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
                in.join = lock_join(&m, &in, KLY_MAX(nin - 1, 1), exit);
                kly_vec_push(&out->hanging, in);
            }
        } else if (r->end == END_EXIT && forehead && sp.fringe_len > 0.012f) {
            /* the fringe: locks over the forehead, their tips crisp */
            float len = sp.fringe_len * (0.75f + 0.5f * rnd);
            bool big = sp.hang;
            int nin = 0;
            if (lock_from_ridge(&m, r, false, len, big ? 0.45f : 0.3f, 0.0f, big ? 10 : 7, 0.0008f, big ? 0.8f : 0.5f, head, &L, &nin)) {
                if (!big) lock_cap_width(&L, 0.0065f);
                L.join = lock_join(&m, &L, nin, L.n - 3);
                kly_vec_push(big ? &out->locks : &out->tips, L);
            }
        } else if (r->end == END_EXIT && sp.tip_len > 0 && !forehead) {
            /* tips past the hairline, lying close on the skin: one down
             * each sideburn, a few at the nape, none over the ears */
            KlyVec3 ear = v.bd->land[end.x > v.hc.x ? L_EAR_L : L_EAR_R];
            bool sideburn = end.z > ear.z - 0.004f && end.y < ear.y + 0.03f;
            bool nape = end.z < v.hc.z - 0.015f && end.y < v.hc.y - 0.02f;
            float len = sp.tip_len * (0.7f + 0.6f * rnd) * (sideburn ? 1.0f : 1.0f - 0.3f * v.front);
            int nin = 0;
            if ((sideburn || (nape && rnd < 0.6f)) &&
                lock_from_ridge(&m, r, false, len, sideburn ? 0.8f : sp.tip_gravity, 0.0f, 6, 0.0004f, sideburn ? 0.32f : 0.30f, head, &L, &nin)) {
                /* (narrow: tips, not flaps) */
                lock_cap_width(&L, 0.0040f);
                L.join = lock_join(&m, &L, nin, L.n - 3);
                kly_vec_push(&out->tips, L);
            }
        } else if (r->end == END_TIP && rnd < sp.lift_prob && r->s[r->n - 1] > 0.04f && end.z < v.hc.z + 0.01f && end.y > v.hc.y) {
            /* a lock's end lifting a little out of the mass: the
             * silhouette breaks */
            float len = 0.008f + 0.008f * shash(r->seed, 12);
            int nin = 0;
            if (lock_from_ridge(&m, r, false, len, 0.1f, sp.tip_lift + 0.15f, 4, 0.001f, 0.45f, head, &L, &nin)) {
                L.join = lock_join(&m, &L, nin, L.n - 3);
                kly_vec_push(&out->tips, L);
            }
        }
    }
    if (sp.ringlets) make_ringlets(&m, &v, &out->locks, &out->tips);
    /* the field: ridges, the whorl, clumps, designed locks, and the first
     * rings of every lock that leaves the mass (a ponytail's tail too) */
    HairField *f = &out->field;
    hf_init(f);
    f->base = base_eval, f->ctx = out->field_base;
    if (sp.bumps) f->k_lock = 0.002f;
    FieldBuild fb = { &m, f, { 0 }, { 0 }, { 0 } };
    field_strokes(&fb);
    for (uint32_t k = 0; k < out->designed.len; ++k) add_lock(&fb, &out->designed.data[k], out->designed.data[k].n - 1);
    const SculptLockVec *lists[3] = { &out->locks, &out->tips, &out->hanging };
    for (int l = 0; l < 3; ++l)
        for (uint32_t k = 0; k < lists[l]->len; ++k)
            if (lists[l]->data[k].join > 0) add_lock(&fb, &lists[l]->data[k], lists[l]->data[k].join);
    SculptLock tail[HAIR_TAIL_LOCKS];
    if (v.style == KLY_CHAR_HAIR_PONYTAIL) {
        KlyVec3 gpts[HAIR_PTS];
        float gs[HAIR_TAIL_LOCKS][SCULPT_PTS];
        if (hair_ponytail_guide(v.bd, v.fd, h, gpts)) {
            hair_tail_shapes(gpts, hair_tail_radius(h), tail, gs);
            for (int k = 0; k < HAIR_TAIL_LOCKS; ++k) add_lock(&fb, &tail[k], tail[k].join);
        }
    }
    build_mass(&m, &fb, jobs, out);
    kly_vec_free(&fb.ring_T);
    kly_vec_free(&fb.ring_s);
    kly_vec_free(&fb.locks);
    if (v.style == KLY_CHAR_HAIR_PUFFS)
        for (int k = 0; k < v.ties; ++k) {
            KlyVec3 n = field_grad(v.fd, v.tie[k], GB(G_HEAD));
            float r = v.tie_r;
            uint32_t t0 = out->mass.tri.len;
            puff_cloud(&out->mass, kly_v3_add(v.tie[k], kly_v3_scale(n, 0.72f * r)), n, r, &v, 0x9ffu + (uint32_t)k);
            for (int l = 0; l < 2; ++l)
                for (uint32_t i = t0; i < out->mass.tri.len; ++i) kly_vec_push(&out->mass.tri_lod[l], out->mass.tri.data[i]);
            while (out->mass_root.len < out->mass.p.len) kly_vec_push(&out->mass_root, v.tie[k]);
        }
    kly_vec_free(&rs);
    kly_vec_free(&bumps);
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
