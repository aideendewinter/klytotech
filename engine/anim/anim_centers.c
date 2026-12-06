/* Rest centres of rotation for centre-of-rotation skinning (Le and Hodgins
 * 2016, "Real-time Skeletal Skinning with Optimized Centers of Rotation");
 * see kly_anim_compute_centers in anim_mesh.h.
 *
 * A blended vertex's centre is the area-weighted mean of the triangle
 * centroids, each triangle weighted by how similar its skin weights (the
 * mean of its corners') are to the vertex's:
 *
 *   s(a, b) = sum over joint pairs j < k of
 *             a_j a_k b_j b_k exp(-(a_j b_k - a_k b_j)^2 / sigma^2)
 *
 * (the paper sums ordered pairs j != k: twice this, which cancels in the
 * ratio). Only a triangle carrying two or more of the vertex's joints can
 * score above zero, so vertices that share a joint set share one candidate
 * list, gathered from per-joint triangle lists.
 *
 * Deterministic: every sum runs in a fixed order (triangles ascending,
 * joints ascending) in double precision with plain IEEE operations (the
 * build disables FMA contraction), and exp is a fixed polynomial (C
 * libraries' exp differ between platforms). No threads. */
#include "anim_internal.h"

#include <math.h>
#include <stdlib.h>

#define CMAX 8u   /* influences per vertex */
#define TMAX 24u  /* joints per triangle (three corners) */

#define C_LN2 0.69314718055994530942
#define C_LOG2E 1.44269504088896340736

/* Below this exponent a pair's term is under 1e-17 of its weight product:
 * skipped (a fixed rule, so still deterministic; a vertex's own triangles
 * always score far higher). */
#define C_EXP_CUT 40
#define C_EXP_STEPS 8 /* table steps per unit */

/* exp(x) for any x <= 0 (the table's entries): range reduction by ln 2, a
 * Taylor polynomial to f^13 (|f| <= ln2 / 2) in Horner form, times an
 * exact power of two built from its bits. */
static double cexp_series(double x) {
    static const double c[14] = { 1.0, 1.0, 1.0 / 2, 1.0 / 6, 1.0 / 24, 1.0 / 120, 1.0 / 720, 1.0 / 5040, 1.0 / 40320,
                                  1.0 / 362880, 1.0 / 3628800, 1.0 / 39916800, 1.0 / 479001600, 1.0 / 6227020800.0 };
    double n = floor(x * C_LOG2E + 0.5);
    double f = x - n * C_LN2;
    double sum = c[13];
    for (int k = 12; k >= 0; --k) sum = sum * f + c[k];
    union { uint64_t u; double d; } two = { (uint64_t)((int64_t)n + 1023) << 52 };
    return sum * two.d;
}

/* exp(x) for -C_EXP_CUT <= x <= 0, the hot path: exp(-i / 8) from the
 * table times a degree-7 Taylor polynomial of the rest (in (-1/8, 0]:
 * relative error under 2e-12). */
static inline double cexp_table(const double *table, double x) {
    double y = -x * (double)C_EXP_STEPS;
    int i = (int)y;
    double r = x + (double)i / (double)C_EXP_STEPS;
    double p = 1.0 / 5040;
    p = p * r + 1.0 / 720;
    p = p * r + 1.0 / 120;
    p = p * r + 1.0 / 24;
    p = p * r + 1.0 / 6;
    p = p * r + 0.5;
    p = p * r + 1.0;
    p = p * r + 1.0;
    return table[i] * p;
}

typedef struct CorVertex {
    uint16_t j[CMAX];
    double w[CMAX];
    uint32_t n;
} CorVertex;

/* Influences of a vertex: positive finite weights, repeated joints merged,
 * sorted by joint, normalised to sum 1. */
static void gather(const KlyVertexSkin *s, const KlyVertexSkin *s2, CorVertex *o) {
    o->n = 0;
    for (uint32_t k = 0; k < CMAX; ++k) {
        const KlyVertexSkin *src = k < 4 ? s : s2;
        if (!src) continue;
        float w = src->weights[k & 3];
        if (!(w > 0.0f) || !isfinite(w)) continue;
        uint16_t j = src->joints[k & 3];
        uint32_t i = 0;
        while (i < o->n && o->j[i] < j) i++;
        if (i < o->n && o->j[i] == j) {
            o->w[i] += (double)w;
            continue;
        }
        for (uint32_t m = o->n; m > i; --m) o->j[m] = o->j[m - 1], o->w[m] = o->w[m - 1];
        o->j[i] = j, o->w[i] = (double)w;
        o->n++;
    }
    double sum = 0.0;
    for (uint32_t i = 0; i < o->n; ++i) sum += o->w[i];
    for (uint32_t i = 0; i < o->n; ++i) o->w[i] /= sum;
}

/* Joint sets in order: fewer joints first, then by joint (lexicographic). */
static int cmp_set(const CorVertex *va, const CorVertex *vb) {
    if (va->n != vb->n) return va->n < vb->n ? -1 : 1;
    for (uint32_t i = 0; i < va->n; ++i)
        if (va->j[i] != vb->j[i]) return va->j[i] < vb->j[i] ? -1 : 1;
    return 0;
}

/* Stable bottom-up merge sort of vertex indices by joint set (equal sets
 * keep ascending vertex order): the same result everywhere. */
static void sort_vertices(uint32_t *order, uint32_t n, const CorVertex *verts) {
    uint32_t *tmp = KLY_NEW_ARRAY(uint32_t, n ? n : 1), *src = order, *dst = tmp;
    for (uint32_t width = 1; width < n; width *= 2) {
        for (uint32_t lo = 0; lo < n; lo += 2 * width) {
            uint32_t mid = lo + width < n ? lo + width : n, hi = lo + 2 * width < n ? lo + 2 * width : n;
            uint32_t i = lo, k = mid, o = lo;
            while (i < mid && k < hi) dst[o++] = cmp_set(&verts[src[k]], &verts[src[i]]) < 0 ? src[k++] : src[i++];
            while (i < mid) dst[o++] = src[i++];
            while (k < hi) dst[o++] = src[k++];
        }
        uint32_t *sw = src;
        src = dst, dst = sw;
    }
    if (src != order) memcpy(order, src, sizeof(uint32_t) * n);
    kly_free(tmp);
}

static int cmp_u32(const void *pa, const void *pb) {
    uint32_t a = *(const uint32_t *)pa, b = *(const uint32_t *)pb;
    return a < b ? -1 : a > b ? 1 : 0;
}

bool kly_anim_compute_centers(const KlyVec3 *positions, uint32_t vertex_count, const uint32_t *indices, uint32_t index_count,
                              const KlyVertexSkin *skin, const KlyVertexSkin *skin2, float sigma, KlyVec3 *out) {
    if (!positions || !out || !vertex_count || (index_count && !indices) || index_count % 3) return false;
    for (uint32_t i = 0; i < index_count; ++i)
        if (indices[i] >= vertex_count) return false;
    for (uint32_t v = 0; v < vertex_count; ++v) out[v] = positions[v];
    if (!skin || !index_count) return true;
    if (!(sigma > 0.0f) || !isfinite(sigma)) sigma = KLY_ANIM_CENTERS_SIGMA;
    double inv_s2 = 1.0 / ((double)sigma * (double)sigma);

    /* 1. vertices' influences */
    CorVertex *cv = KLY_NEW_ARRAY(CorVertex, vertex_count);
    uint32_t joint_count = 1, blended = 0;
    for (uint32_t v = 0; v < vertex_count; ++v) {
        gather(&skin[v], skin2 ? &skin2[v] : NULL, &cv[v]);
        for (uint32_t i = 0; i < cv[v].n; ++i)
            if (cv[v].j[i] + 1u > joint_count) joint_count = cv[v].j[i] + 1u;
        blended += cv[v].n >= 2;
    }
    if (!blended) {
        kly_free(cv);
        return true;
    }

    /* 2. triangles: mean weights (sorted by joint), area, centroid */
    uint32_t tc = index_count / 3;
    uint32_t *toff = KLY_NEW_ARRAY(uint32_t, tc + 1);
    uint16_t *tj = KLY_NEW_ARRAY(uint16_t, (size_t)tc * TMAX);
    double *tw = KLY_NEW_ARRAY(double, (size_t)tc * TMAX);
    double *ta = KLY_NEW_ARRAY(double, (size_t)tc * 4); /* area, centroid xyz */
    uint32_t *jcount = KLY_NEW_ARRAY(uint32_t, joint_count + 1);
    uint32_t tn = 0;
    for (uint32_t t = 0; t < tc; ++t) {
        toff[t] = tn;
        uint32_t base = tn;
        for (int c = 0; c < 3; ++c) {
            const CorVertex *x = &cv[indices[3 * t + (uint32_t)c]];
            for (uint32_t i = 0; i < x->n; ++i) {
                uint32_t k = base;
                while (k < tn && tj[k] < x->j[i]) k++;
                if (k < tn && tj[k] == x->j[i]) {
                    tw[k] += x->w[i];
                    continue;
                }
                for (uint32_t m = tn; m > k; --m) tj[m] = tj[m - 1], tw[m] = tw[m - 1];
                tj[k] = x->j[i], tw[k] = x->w[i];
                tn++;
            }
        }
        for (uint32_t k = base; k < tn; ++k) {
            tw[k] /= 3.0;
            jcount[tj[k]]++;
        }
        KlyVec3 a = positions[indices[3 * t]], b = positions[indices[3 * t + 1]], c = positions[indices[3 * t + 2]];
        double ex = (double)b.x - a.x, ey = (double)b.y - a.y, ez = (double)b.z - a.z;
        double fx = (double)c.x - a.x, fy = (double)c.y - a.y, fz = (double)c.z - a.z;
        double nx = ey * fz - ez * fy, ny = ez * fx - ex * fz, nz = ex * fy - ey * fx;
        ta[4 * t] = 0.5 * sqrt(nx * nx + ny * ny + nz * nz);
        ta[4 * t + 1] = ((double)a.x + b.x + c.x) / 3.0;
        ta[4 * t + 2] = ((double)a.y + b.y + c.y) / 3.0;
        ta[4 * t + 3] = ((double)a.z + b.z + c.z) / 3.0;
    }
    toff[tc] = tn;

    /* 3. per joint: the triangles carrying it, ascending */
    uint32_t *joff = KLY_NEW_ARRAY(uint32_t, joint_count + 1);
    for (uint32_t j = 0, s = 0; j <= joint_count; ++j) {
        joff[j] = s;
        if (j < joint_count) s += jcount[j];
    }
    uint32_t *jtri = KLY_NEW_ARRAY(uint32_t, tn ? tn : 1);
    memset(jcount, 0, sizeof(uint32_t) * (joint_count + 1));
    for (uint32_t t = 0; t < tc; ++t)
        for (uint32_t k = toff[t]; k < toff[t + 1]; ++k) jtri[joff[tj[k]] + jcount[tj[k]]++] = t;

    /* 4. blended vertices grouped by joint set; one candidate list each */
    uint32_t *order = KLY_NEW_ARRAY(uint32_t, blended);
    for (uint32_t v = 0, n = 0; v < vertex_count; ++v)
        if (cv[v].n >= 2) order[n++] = v;
    sort_vertices(order, blended, cv);
    uint32_t *stamp = KLY_NEW_ARRAY(uint32_t, tc);
    uint8_t *hits = KLY_NEW_ARRAY(uint8_t, tc);
    uint32_t *cand = KLY_NEW_ARRAY(uint32_t, tc);
    /* per candidate: its weights on the group's joints, area, centroid */
    double *cb = KLY_NEW_ARRAY(double, (size_t)tc * CMAX), *cac = KLY_NEW_ARRAY(double, (size_t)tc * 4);
    double table[C_EXP_CUT * C_EXP_STEPS + 2];
    for (int i = 0; i < C_EXP_CUT * C_EXP_STEPS + 2; ++i) table[i] = cexp_series(-(double)i / (double)C_EXP_STEPS);
    uint32_t group = 0;
    for (uint32_t g0 = 0; g0 < blended;) {
        const CorVertex *key = &cv[order[g0]];
        uint32_t g1 = g0 + 1;
        while (g1 < blended && cmp_set(&cv[order[g1]], key) == 0) g1++;
        group++;
        uint32_t nc = 0;
        for (uint32_t i = 0; i < key->n; ++i) {
            uint32_t j = key->j[i];
            for (uint32_t k = joff[j]; k < joff[j + 1]; ++k) {
                uint32_t t = jtri[k];
                if (stamp[t] != group) stamp[t] = group, hits[t] = 0;
                if (++hits[t] == 2) cand[nc++] = t;
            }
        }
        qsort(cand, nc, sizeof(uint32_t), cmp_u32);
        uint32_t live = 0;
        for (uint32_t ci = 0; ci < nc; ++ci) {
            uint32_t t = cand[ci];
            if (!(ta[4 * t] > 0.0)) continue; /* degenerate: no area */
            double *b = cb + (size_t)live * CMAX;
            for (uint32_t i = 0, k = toff[t]; i < key->n; ++i) {
                while (k < toff[t + 1] && tj[k] < key->j[i]) k++;
                b[i] = k < toff[t + 1] && tj[k] == key->j[i] ? tw[k] : 0.0;
            }
            for (int c = 0; c < 4; ++c) cac[4 * (size_t)live + (size_t)c] = ta[4 * t + (uint32_t)c];
            live++;
        }
        uint32_t n = key->n;
        for (uint32_t gi = g0; gi < g1; ++gi) {
            uint32_t v = order[gi];
            const double *a = cv[v].w; /* the group's joints, in order */
            double sx = 0.0, sy = 0.0, sz = 0.0, sw = 0.0;
            for (uint32_t ci = 0; ci < live; ++ci) {
                const double *b = cb + (size_t)ci * CMAX;
                double s = 0.0;
                for (uint32_t p = 0; p < n; ++p) {
                    if (b[p] == 0.0) continue;
                    for (uint32_t q = p + 1; q < n; ++q) {
                        if (b[q] == 0.0) continue;
                        double d = a[p] * b[q] - a[q] * b[p];
                        double e = -(d * d) * inv_s2;
                        if (e >= -(double)C_EXP_CUT) s = s + a[p] * a[q] * b[p] * b[q] * cexp_table(table, e);
                    }
                }
                if (!(s > 0.0)) continue;
                const double *ac = cac + 4 * (size_t)ci;
                double wa = s * ac[0];
                sx = sx + wa * ac[1];
                sy = sy + wa * ac[2];
                sz = sz + wa * ac[3];
                sw = sw + wa;
            }
            if (sw > 0.0 && isfinite(sw)) out[v] = kly_v3((float)(sx / sw), (float)(sy / sw), (float)(sz / sw));
        }
        g0 = g1;
    }
    kly_free(cac);
    kly_free(cb);
    kly_free(cand);
    kly_free(hits);
    kly_free(stamp);
    kly_free(order);
    kly_free(jtri);
    kly_free(joff);
    kly_free(jcount);
    kly_free(ta);
    kly_free(tw);
    kly_free(tj);
    kly_free(toff);
    kly_free(cv);
    return true;
}
