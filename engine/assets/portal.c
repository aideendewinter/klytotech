/* Klytotech assets — portal face fitting.
 *
 * A portal face is the set of triangles of one primitive. We take the
 * area-weighted normal (the winding gives the outward side), check that
 * every vertex lies within the tolerance of the plane, then find the
 * minimum-area rectangle bounding the face in that plane. The minimum-area
 * rectangle has a side collinear with a convex hull edge, so trying every
 * hull edge is exact. Work is done in double and in a fixed order, so the
 * result is a pure function of the input. */
#include "assets_internal.h"

#include <math.h>
#include <stdlib.h>

typedef struct P2 {
    double x, y;
} P2;

typedef struct D3 {
    double x, y, z;
} D3;

static D3 d3(KlyVec3 v) { return (D3){ v.x, v.y, v.z }; }
static D3 sub(D3 a, D3 b) { return (D3){ a.x - b.x, a.y - b.y, a.z - b.z }; }
static D3 add(D3 a, D3 b) { return (D3){ a.x + b.x, a.y + b.y, a.z + b.z }; }
static D3 scale(D3 a, double s) { return (D3){ a.x * s, a.y * s, a.z * s }; }
static double dot(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static D3 cross(D3 a, D3 b) {
    return (D3){ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
static D3 normalize(D3 a) {
    double l = sqrt(dot(a, a));
    return l > 0 ? scale(a, 1.0 / l) : a;
}
static KlyVec3 f3(D3 a) { return kly_v3((float)a.x, (float)a.y, (float)a.z); }

static int cmp_p2(const void *pa, const void *pb) {
    const P2 *a = (const P2 *)pa, *b = (const P2 *)pb;
    if (a->x != b->x) return a->x < b->x ? -1 : 1;
    if (a->y != b->y) return a->y < b->y ? -1 : 1;
    return 0;
}

static double cross2(P2 o, P2 a, P2 b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); }

/* Andrew's monotone chain; hull must hold 2n points. Returns hull size
 * (counter-clockwise, no repeated last point). */
static uint32_t convex_hull(P2 *pts, uint32_t n, P2 *hull) {
    qsort(pts, n, sizeof(P2), cmp_p2);
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; ++i) {
        while (k >= 2 && cross2(hull[k - 2], hull[k - 1], pts[i]) <= 0) k--;
        hull[k++] = pts[i];
    }
    for (uint32_t i = n - 1, t = k + 1; i-- > 0;) {
        while (k >= t && cross2(hull[k - 2], hull[k - 1], pts[i]) <= 0) k--;
        hull[k++] = pts[i];
    }
    return k > 1 ? k - 1 : k;
}

bool portal_fit(const KlyVec3 *positions, const uint32_t *indices, uint32_t index_count,
                float tolerance, PortalFit *out) {
    memset(out, 0, sizeof *out);
    uint32_t tri_count = index_count / 3;
    if (!tri_count) return false;

    D3 nsum = { 0, 0, 0 }, csum = { 0, 0, 0 };
    double area2 = 0;
    for (uint32_t t = 0; t < tri_count; ++t) {
        D3 a = d3(positions[indices[t * 3]]), b = d3(positions[indices[t * 3 + 1]]),
           c = d3(positions[indices[t * 3 + 2]]);
        D3 cr = cross(sub(b, a), sub(c, a));
        double w = sqrt(dot(cr, cr));
        nsum = add(nsum, cr);
        csum = add(csum, scale(add(add(a, b), c), w / 3.0));
        area2 += w;
    }
    double nlen = sqrt(dot(nsum, nsum));
    if (area2 <= 1e-20 || nlen <= 1e-12 * area2) return false;
    D3 n = scale(nsum, 1.0 / nlen);
    D3 centroid = scale(csum, 1.0 / area2);
    double d = -dot(n, centroid);

    double max_dev = 0;
    for (uint32_t i = 0; i < index_count; ++i) {
        double dev = fabs(dot(n, d3(positions[indices[i]])) + d);
        if (dev > max_dev) max_dev = dev;
    }

    /* In-plane basis: e1 follows the reference up (+Y, or -Z when the
     * portal is horizontal), e0 = e1 x n so that e0 x e1 = n. */
    D3 ref = fabs(n.y) > 0.9 ? (D3){ 0, 0, -1 } : (D3){ 0, 1, 0 };
    D3 e1 = normalize(sub(ref, scale(n, dot(ref, n))));
    D3 e0 = cross(e1, n);

    P2 *pts = (P2 *)kly_alloc(sizeof(P2) * index_count * 3);
    P2 *hull = pts + index_count;
    for (uint32_t i = 0; i < index_count; ++i) {
        D3 p = sub(d3(positions[indices[i]]), centroid);
        pts[i] = (P2){ dot(p, e0), dot(p, e1) };
    }
    uint32_t h = convex_hull(pts, index_count, hull);
    if (h < 3) {
        kly_free(pts);
        return false;
    }

    double best_area = INFINITY, best[4] = { 0 };
    P2 best_a = { 1, 0 };
    for (uint32_t i = 0; i < h; ++i) {
        P2 p0 = hull[i], p1 = hull[(i + 1) % h];
        double ex = p1.x - p0.x, ey = p1.y - p0.y, el = sqrt(ex * ex + ey * ey);
        if (el <= 0) continue;
        P2 a = { ex / el, ey / el }, b = { -a.y, a.x };
        double minu = INFINITY, maxu = -INFINITY, minv = INFINITY, maxv = -INFINITY;
        for (uint32_t j = 0; j < h; ++j) {
            double u = hull[j].x * a.x + hull[j].y * a.y, v = hull[j].x * b.x + hull[j].y * b.y;
            minu = u < minu ? u : minu;
            maxu = u > maxu ? u : maxu;
            minv = v < minv ? v : minv;
            maxv = v > maxv ? v : maxv;
        }
        double area = (maxu - minu) * (maxv - minv);
        /* Strictly smaller by a relative margin, so float noise between
         * equivalent edges (a rectangle's four sides) keeps the first. */
        if (area < best_area * (1.0 - 1e-9)) {
            best_area = area;
            best_a = a;
            best[0] = minu, best[1] = maxu, best[2] = minv, best[3] = maxv;
        }
    }
    kly_free(pts);

    P2 a = best_a, b = { -a.y, a.x };
    double cu = (best[0] + best[1]) * 0.5, cv = (best[2] + best[3]) * 0.5;
    double ha = (best[1] - best[0]) * 0.5, hb = (best[3] - best[2]) * 0.5;
    D3 A = add(scale(e0, a.x), scale(e1, a.y)), B = add(scale(e0, b.x), scale(e1, b.y));
    D3 center = add(centroid, add(scale(A, cu), scale(B, cv)));

    /* Up = the rectangle axis (either sign) closest to the reference up. */
    D3 cand[4] = { A, scale(A, -1), B, scale(B, -1) };
    uint32_t pick = 0;
    for (uint32_t i = 1; i < 4; ++i)
        if (dot(cand[i], ref) > dot(cand[pick], ref) + 1e-12) pick = i;
    D3 up = cand[pick];
    D3 right = cross(up, n);
    double half_up = pick < 2 ? ha : hb, half_right = pick < 2 ? hb : ha;

    out->planar = max_dev <= tolerance;
    out->max_deviation = (float)max_dev;
    out->normal = f3(n);
    out->d = (float)d;
    out->center = f3(center);
    out->right = f3(right);
    out->up = f3(up);
    out->half_extents[0] = (float)half_right;
    out->half_extents[1] = (float)half_up;
    out->area = (float)(area2 * 0.5);
    return true;
}
