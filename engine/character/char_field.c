/* The body field from the base mesh itself (CharField).
 *
 * Attachments (hair, beards, garments, locks) used to ask the procedural
 * body's primitives where the skin is. The field answers the same
 * questions from the default rest mesh: the quads split into triangles
 * (0 1 2, 0 2 3, as the renderer splits them), each carrying its face's
 * group (char_field_groups), in a bounding volume hierarchy.
 *
 * - Distance: the exact closest point among the triangles whose group is
 *   in the query's mask (GB bits, as body_sdf's masks select primitives).
 * - Sign: from the angle-weighted pseudonormal of the closest feature
 *   (Baerentzen and Aanaes): the face's normal inside a triangle, the sum
 *   of the two faces' normals on an edge, the angle-weighted sum of the
 *   faces' normals round a vertex. The base mesh is closed, so with every
 *   group in the mask the sign is exact wherever the surface doesn't fold
 *   over itself. Where it does (the template's toes and the nose's base
 *   cross over themselves a little: a corner with a face turned some 80
 *   degrees from its vertex's pseudonormal), the sign is the whole mesh's
 *   winding number's instead (fast winding numbers, Barill et al. 2018:
 *   far nodes by their dipoles), which a crossing doesn't fool.
 * - A mask of some groups selects an open piece of that surface. Where the
 *   closest feature lies on the piece's border (a vertex or edge shared
 *   with a face left out), its pseudonormal is the masked faces' alone: the
 *   piece is closed by extending its border outwards, as each primitive
 *   group of the procedural body was a solid of its own (the head without
 *   the neck is closed across the neck, over its eye sockets and mouth).
 *   So masked queries are meaningful near the masked region (about 10 cm:
 *   past that the nearest masked surface may be one far round the body),
 *   as body_sdf's were.
 * - The gradient (field_grad): the normal at the closest point,
 *   interpolated across its triangle from the vertices' pseudonormals (as
 *   the skin is shaded). The exact distance's gradient (the unit vector
 *   from the closest point) is the facet's normal over most of each facet,
 *   stepping a few degrees from facet to facet (the head's: 8 degrees on
 *   average); what is laid along the field (locks' and strands' normals,
 *   growth over the scalp, push-outs) wants the smooth one, and the
 *   distance's own value stays exact.
 *
 * The hierarchy: median split on the longest axis of the triangles'
 * centroids (ties by the centroid, then the triangle's index), at most
 * four triangles per leaf, children visited nearer first (the left one on
 * a tie). Everything is built and traversed in a fixed order from the
 * mesh alone, so two builds are byte-identical and every query returns
 * the same bits on every machine (the pseudonormals' angles: cm_acos).
 *
 * The rays' hits lie on the facets: the surface the skin renders. No
 * smoothed distance grid is kept: the hair's base layer is a height
 * field over rays to the scalp (char_sculpt.c) and reads no gradient, and
 * the smooth normal above serves what is grown along the skin. */

#include "character_internal.h"

#include <string.h>

#define LEAF_MAX 4
#define STACK_MAX 64

typedef struct FTri {
    KlyVec3 a, b, c;
    KlyVec3 n;     /* unit normal */
    uint32_t g;    /* GB bit of its group */
    uint32_t fold; /* a corner where the surface folds over (its sign: the winding number's) */
} FTri;

typedef struct FInfo {
    KlyVec3 n;        /* face normal */
    KlyVec3 en[3];    /* edge pseudonormals: edge k from corner k to k + 1 */
    uint32_t v[3];    /* welded vertices */
    uint32_t emask[3]; /* the parts (GB) of the faces on either side of edge k */
} FInfo;

/* A node's triangles seen from afar (fast winding numbers, Barill et al.
 * 2018): their area-weighted normal and its centre, and how far round
 * that centre they reach. */
typedef struct FWind {
    KlyVec3 n, c;
    float area, r;
} FWind;

typedef struct FNode {
    KlyVec3 lo, hi;
    uint32_t mask;  /* the parts (GB) of the triangles under it */
    uint32_t first; /* leaf: its first triangle; inner: its left child (right: + 1) */
    uint32_t count; /* leaf: triangles (1 .. LEAF_MAX); inner: 0 */
} FNode;

/* A triangle round a vertex: its group and its share of the vertex's
 * pseudonormal (its angle there times its normal). */
typedef struct VTri {
    KlyVec3 w;
    uint32_t g;
} VTri;

struct CharField {
    uint32_t nt, nv, nn;
    FTri *tri;          /* in leaf order */
    FInfo *info;
    KlyVec3 *vn;        /* vertex pseudonormals */
    uint32_t *vm;       /* the groups (GB) round each vertex */
    uint32_t *vt_start; /* vertex v's triangles: vt[vt_start[v] .. vt_start[v + 1]) */
    VTri *vt;
    FNode *node;
    FWind *wind; /* per node */
};

void char_field_groups(const FaceTag *ftag, uint32_t nf, uint8_t *out) {
    for (uint32_t f = 0; f < nf; ++f) {
        uint16_t fl = ftag[f].flags;
        out[f] = (fl & FL_EYE_SOCKET) ? G_EYE : (fl & (FL_MOUTH_IN | FL_LIP_INNER)) ? G_MOUTH : (fl & FL_NOSTRIL) ? G_NOSE : ftag[f].part;
    }
}

/* ---- build ---- */

typedef struct Build {
    const KlyVec3 *cen;
    uint32_t *idx;
    const FTri *tri;
    FNode *node;
    uint32_t nn;
} Build;

static float axis_of(KlyVec3 v, int a) { return a == 0 ? v.x : a == 1 ? v.y : v.z; }

/* Strict total order of triangles along an axis: the centroid's
 * coordinate, then the centroid (x, y, z), then the index. */
static bool tri_less(const Build *bd, uint32_t i, uint32_t j, int axis) {
    KlyVec3 a = bd->cen[i], b = bd->cen[j];
    float ka = axis_of(a, axis), kb = axis_of(b, axis);
    if (ka != kb) return ka < kb;
    if (a.x != b.x) return a.x < b.x;
    if (a.y != b.y) return a.y < b.y;
    if (a.z != b.z) return a.z < b.z;
    return i < j;
}

static void swap_u32(uint32_t *a, uint32_t *b) {
    uint32_t t = *a;
    *a = *b, *b = t;
}

/* Puts the k-th triangle of idx[lo, hi) in order at k, smaller before it,
 * larger after (quickselect, median-of-three pivot: deterministic as the
 * order is total). */
static void select_kth(const Build *bd, uint32_t lo, uint32_t hi, uint32_t k, int axis) {
    uint32_t *x = bd->idx;
    while (hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2, last = hi - 1;
        if (tri_less(bd, x[mid], x[lo], axis)) swap_u32(&x[mid], &x[lo]);
        if (tri_less(bd, x[last], x[lo], axis)) swap_u32(&x[last], &x[lo]);
        if (tri_less(bd, x[last], x[mid], axis)) swap_u32(&x[last], &x[mid]);
        /* pivot (the median) to the end, Lomuto partition */
        swap_u32(&x[mid], &x[last]);
        uint32_t pv = x[last], s = lo;
        for (uint32_t i = lo; i < last; ++i)
            if (tri_less(bd, x[i], pv, axis)) swap_u32(&x[i], &x[s++]);
        swap_u32(&x[s], &x[last]);
        if (k == s) return;
        if (k < s) hi = s;
        else lo = s + 1;
    }
}

static void build_node(Build *bd, uint32_t ni, uint32_t begin, uint32_t end) {
    FNode *n = &bd->node[ni];
    KlyVec3 lo = kly_v3(1e30f, 1e30f, 1e30f), hi = kly_v3(-1e30f, -1e30f, -1e30f);
    KlyVec3 clo = lo, chi = hi;
    uint32_t mask = 0;
    for (uint32_t i = begin; i < end; ++i) {
        const FTri *t = &bd->tri[bd->idx[i]];
        lo = kly_v3_min(lo, kly_v3_min(t->a, kly_v3_min(t->b, t->c)));
        hi = kly_v3_max(hi, kly_v3_max(t->a, kly_v3_max(t->b, t->c)));
        clo = kly_v3_min(clo, bd->cen[bd->idx[i]]);
        chi = kly_v3_max(chi, bd->cen[bd->idx[i]]);
        mask |= t->g;
    }
    n->lo = lo, n->hi = hi, n->mask = mask;
    if (end - begin <= LEAF_MAX) {
        n->first = begin, n->count = end - begin;
        return;
    }
    KlyVec3 ext = kly_v3_sub(chi, clo);
    int axis = 0;
    if (ext.y > ext.x) axis = 1;
    if (ext.z > axis_of(ext, axis)) axis = 2;
    uint32_t mid = begin + (end - begin) / 2;
    select_kth(bd, begin, end, mid, axis);
    uint32_t l = bd->nn;
    bd->nn += 2;
    n->first = l, n->count = 0;
    build_node(bd, l, begin, mid);
    build_node(bd, l + 1, mid, end);
}

/* Half-edges sorted by (undirected edge, triangle, corner): twins adjacent. */
typedef struct HalfEdge {
    uint64_t key;
    uint32_t t, k;
} HalfEdge;

static bool he_less(const HalfEdge *a, const HalfEdge *b) {
    if (a->key != b->key) return a->key < b->key;
    if (a->t != b->t) return a->t < b->t;
    return a->k < b->k;
}

static void he_sort(HalfEdge *a, uint32_t n) {
    HalfEdge *tmp = kly_alloc(sizeof(HalfEdge) * (n ? n : 1));
    for (uint32_t w = 1; w < n; w *= 2) {
        for (uint32_t lo = 0; lo < n; lo += 2 * w) {
            uint32_t mid = KLY_MIN(lo + w, n), hi = KLY_MIN(lo + 2 * w, n), i = lo, j = mid, o = lo;
            while (i < mid && j < hi) tmp[o++] = he_less(&a[j], &a[i]) ? a[j++] : a[i++];
            while (i < mid) tmp[o++] = a[i++];
            while (j < hi) tmp[o++] = a[j++];
        }
        memcpy(a, tmp, sizeof(HalfEdge) * n);
    }
    kly_free(tmp);
}

static float corner_angle(KlyVec3 p, KlyVec3 a, KlyVec3 b) {
    KlyVec3 u = kly_v3_sub(a, p), w = kly_v3_sub(b, p);
    float lu = kly_v3_len(u), lw = kly_v3_len(w);
    if (lu <= 0 || lw <= 0) return 0.0f;
    return cm_acos(cm_clamp(kly_v3_dot(u, w) / (lu * lw), -1.0f, 1.0f));
}

CharField *char_field_build(const KlyVec3 *v, const uint32_t *quads, uint32_t nf, const uint8_t *group) {
    CharField *f = KLY_NEW(CharField);
    uint32_t nv = 0;
    for (uint32_t i = 0; i < 4 * nf; ++i) nv = KLY_MAX(nv, quads[i] + 1);
    f->nv = nv;
    /* the triangles (degenerate ones dropped: their neighbours cover them) */
    FTri *tri = kly_alloc(sizeof(FTri) * (2 * nf + 1));
    FInfo *info = kly_calloc(2 * nf + 1, sizeof(FInfo));
    uint32_t nt = 0;
    for (uint32_t q = 0; q < nf; ++q) {
        static const int split[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
        for (int s = 0; s < 2; ++s) {
            uint32_t i0 = quads[4 * q + split[s][0]], i1 = quads[4 * q + split[s][1]], i2 = quads[4 * q + split[s][2]];
            KlyVec3 a = v[i0], b = v[i1], c = v[i2];
            KlyVec3 cr = kly_v3_cross(kly_v3_sub(b, a), kly_v3_sub(c, a));
            float l2 = kly_v3_len2(cr);
            if (!(l2 > 1e-18f)) continue;
            tri[nt] = (FTri){ a, b, c, kly_v3_scale(cr, 1.0f / sqrtf(l2)), GB(group[q]), 0 };
            info[nt].n = tri[nt].n;
            info[nt].v[0] = i0, info[nt].v[1] = i1, info[nt].v[2] = i2;
            nt++;
        }
    }
    f->nt = nt;
    /* vertex pseudonormals and the parts round each vertex */
    f->vn = kly_calloc(nv ? nv : 1, sizeof(KlyVec3));
    f->vm = kly_calloc(nv ? nv : 1, sizeof(uint32_t));
    for (uint32_t t = 0; t < nt; ++t) {
        const KlyVec3 P[3] = { tri[t].a, tri[t].b, tri[t].c };
        for (int k = 0; k < 3; ++k) {
            uint32_t vi = info[t].v[k];
            float ang = corner_angle(P[k], P[(k + 1) % 3], P[(k + 2) % 3]);
            f->vn[vi] = kly_v3_add(f->vn[vi], kly_v3_scale(info[t].n, ang));
            f->vm[vi] |= tri[t].g;
        }
    }
    for (uint32_t i = 0; i < nv; ++i) {
        float l = kly_v3_len(f->vn[i]);
        f->vn[i] = l > 0 ? kly_v3_scale(f->vn[i], 1.0f / l) : kly_v3(0, 1, 0);
    }
    /* edge pseudonormals: the face and its twin across the edge (a border
     * edge, with none: the face's own) */
    HalfEdge *he = kly_alloc(sizeof(HalfEdge) * (3 * nt + 1));
    for (uint32_t t = 0; t < nt; ++t)
        for (uint32_t k = 0; k < 3; ++k) {
            uint32_t a = info[t].v[k], b = info[t].v[(k + 1) % 3];
            uint32_t lo = KLY_MIN(a, b), hi = KLY_MAX(a, b);
            he[3 * t + k] = (HalfEdge){ ((uint64_t)lo << 32) | hi, t, k };
        }
    he_sort(he, 3 * nt);
    for (uint32_t i = 0; i < 3 * nt;) {
        uint32_t j = i + 1;
        while (j < 3 * nt && he[j].key == he[i].key) j++;
        /* a manifold edge has two faces; more (or one) sum what there is */
        KlyVec3 s = kly_v3(0, 0, 0);
        uint32_t m = 0;
        for (uint32_t e = i; e < j; ++e) s = kly_v3_add(s, info[he[e].t].n), m |= tri[he[e].t].g;
        float l = kly_v3_len(s);
        for (uint32_t e = i; e < j; ++e) {
            FInfo *fi = &info[he[e].t];
            fi->en[he[e].k] = l > 1e-12f ? kly_v3_scale(s, 1.0f / l) : fi->n;
            fi->emask[he[e].k] = m;
        }
        i = j;
    }
    kly_free(he);
    /* the hierarchy */
    Build bd = { 0 };
    KlyVec3 *cen = kly_alloc(sizeof(KlyVec3) * (nt + 1));
    bd.idx = kly_alloc(sizeof(uint32_t) * (nt + 1));
    for (uint32_t t = 0; t < nt; ++t) {
        cen[t] = kly_v3_scale(kly_v3_add(kly_v3_add(tri[t].a, tri[t].b), tri[t].c), 1.0f / 3.0f);
        bd.idx[t] = t;
    }
    bd.cen = cen, bd.tri = tri;
    bd.node = kly_calloc(2 * nt + 1, sizeof(FNode));
    bd.nn = 1;
    if (nt) build_node(&bd, 0, 0, nt);
    else bd.node[0].lo = bd.node[0].hi = kly_v3(0, 0, 0);
    f->node = bd.node, f->nn = bd.nn;
    /* triangles in leaf order */
    f->tri = kly_alloc(sizeof(FTri) * (nt + 1));
    f->info = kly_alloc(sizeof(FInfo) * (nt + 1));
    for (uint32_t i = 0; i < nt; ++i) f->tri[i] = tri[bd.idx[i]], f->info[i] = info[bd.idx[i]];
    /* each vertex's triangles (in leaf order) */
    f->vt_start = kly_calloc(nv + 1, sizeof(uint32_t));
    f->vt = kly_alloc(sizeof(VTri) * (3 * nt + 1));
    for (uint32_t i = 0; i < nt; ++i)
        for (int k = 0; k < 3; ++k) f->vt_start[f->info[i].v[k] + 1]++;
    for (uint32_t i = 0; i < nv; ++i) f->vt_start[i + 1] += f->vt_start[i];
    uint32_t *fill = kly_calloc(nv + 1, sizeof(uint32_t));
    for (uint32_t i = 0; i < nt; ++i) {
        const KlyVec3 P[3] = { f->tri[i].a, f->tri[i].b, f->tri[i].c };
        for (int k = 0; k < 3; ++k) {
            uint32_t vi = f->info[i].v[k];
            float ang = corner_angle(P[k], P[(k + 1) % 3], P[(k + 2) % 3]);
            f->vt[f->vt_start[vi] + fill[vi]++] = (VTri){ kly_v3_scale(f->info[i].n, ang), f->tri[i].g };
        }
    }
    kly_free(fill);
    /* folds: a corner with a face turned more than about 80 degrees from
     * its vertex's pseudonormal (the template's toes and the nose's base
     * cross over themselves a little there, and the pseudonormal's sign
     * fails near such a crossing) */
    for (uint32_t i = 0; i < nt; ++i)
        for (int k = 0; k < 3; ++k) {
            uint32_t vi = f->info[i].v[k];
            for (uint32_t j = f->vt_start[vi]; j < f->vt_start[vi + 1] && !f->tri[i].fold; ++j) {
                float l = kly_v3_len(f->vt[j].w);
                if (l > 0 && kly_v3_dot(f->vt[j].w, f->vn[vi]) < 0.2f * l) f->tri[i].fold = 1;
            }
        }
    /* the nodes seen from afar, children (later in the array) first */
    f->wind = kly_calloc(f->nn + 1, sizeof(FWind));
    for (uint32_t ni = f->nn; ni-- > 0;) {
        const FNode *n = &f->node[ni];
        FWind *w = &f->wind[ni];
        if (n->count) {
            KlyVec3 sc = kly_v3(0, 0, 0);
            for (uint32_t i = n->first; i < n->first + n->count; ++i) {
                const FTri *t = &f->tri[i];
                float area = 0.5f * kly_v3_len(kly_v3_cross(kly_v3_sub(t->b, t->a), kly_v3_sub(t->c, t->a)));
                w->n = kly_v3_add(w->n, kly_v3_scale(t->n, area));
                sc = kly_v3_add(sc, kly_v3_scale(kly_v3_add(kly_v3_add(t->a, t->b), t->c), area / 3.0f));
                w->area += area;
            }
            w->c = w->area > 0 ? kly_v3_scale(sc, 1.0f / w->area) : f->tri[n->first].a;
            for (uint32_t i = n->first; i < n->first + n->count; ++i) {
                const FTri *t = &f->tri[i];
                w->r = fmaxf(w->r, fmaxf(kly_v3_dist(w->c, t->a), fmaxf(kly_v3_dist(w->c, t->b), kly_v3_dist(w->c, t->c))));
            }
        } else {
            const FWind *l = &f->wind[n->first], *r = &f->wind[n->first + 1];
            w->n = kly_v3_add(l->n, r->n);
            w->area = l->area + r->area;
            w->c = w->area > 0 ? kly_v3_scale(kly_v3_add(kly_v3_scale(l->c, l->area), kly_v3_scale(r->c, r->area)), 1.0f / w->area) : l->c;
            w->r = fmaxf(kly_v3_dist(w->c, l->c) + l->r, kly_v3_dist(w->c, r->c) + r->r);
        }
    }
    kly_free(tri);
    kly_free(info);
    kly_free(cen);
    kly_free(bd.idx);
    return f;
}

void char_field_free(CharField *f) {
    if (!f) return;
    kly_free(f->tri);
    kly_free(f->info);
    kly_free(f->vn);
    kly_free(f->vm);
    kly_free(f->vt_start);
    kly_free(f->vt);
    kly_free(f->node);
    kly_free(f->wind);
    kly_free(f);
}

/* ---- queries ---- */

/* Features of a triangle's closest point. */
enum { FT_FACE, FT_V0, FT_V1, FT_V2, FT_E0, FT_E1, FT_E2 };

typedef struct Hit {
    float d2;
    KlyVec3 c;
    uint32_t t;
    int feat;
} Hit;

/* The closest point of triangle abc to p and its feature (Ericson,
 * Real-Time Collision Detection 5.1.5). */
static KlyVec3 tri_closest(KlyVec3 p, KlyVec3 a, KlyVec3 b, KlyVec3 c, int *feat) {
    KlyVec3 ab = kly_v3_sub(b, a), ac = kly_v3_sub(c, a), ap = kly_v3_sub(p, a);
    float d1 = kly_v3_dot(ab, ap), d2 = kly_v3_dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return *feat = FT_V0, a;
    KlyVec3 bp = kly_v3_sub(p, b);
    float d3 = kly_v3_dot(ab, bp), d4 = kly_v3_dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return *feat = FT_V1, b;
    float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return *feat = FT_E0, kly_v3_add(a, kly_v3_scale(ab, d1 / (d1 - d3)));
    KlyVec3 cp = kly_v3_sub(p, c);
    float d5 = kly_v3_dot(ab, cp), d6 = kly_v3_dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return *feat = FT_V2, c;
    float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return *feat = FT_E2, kly_v3_add(a, kly_v3_scale(ac, d2 / (d2 - d6)));
    float va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0)
        return *feat = FT_E1, kly_v3_add(b, kly_v3_scale(kly_v3_sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));
    float den = 1.0f / (va + vb + vc);
    *feat = FT_FACE;
    return kly_v3_add(a, kly_v3_add(kly_v3_scale(ab, vb * den), kly_v3_scale(ac, vc * den)));
}

static float box_d2(const FNode *n, KlyVec3 p) {
    float dx = fmaxf(fmaxf(n->lo.x - p.x, p.x - n->hi.x), 0.0f);
    float dy = fmaxf(fmaxf(n->lo.y - p.y, p.y - n->hi.y), 0.0f);
    float dz = fmaxf(fmaxf(n->lo.z - p.z, p.z - n->hi.z), 0.0f);
    return dx * dx + dy * dy + dz * dz;
}

/* The closest point among the masked triangles nearer than sqrt(d2max);
 * false when none is. */
static bool closest(const CharField *f, KlyVec3 p, uint32_t mask, float d2max, Hit *h) {
    h->d2 = d2max, h->t = UINT32_MAX, h->feat = FT_FACE, h->c = p;
    if (!f->nt || !(f->node[0].mask & mask)) return false;
    uint32_t stack[STACK_MAX];
    float sd[STACK_MAX];
    int sp = 0;
    stack[sp] = 0, sd[sp++] = box_d2(&f->node[0], p);
    while (sp) {
        --sp;
        if (sd[sp] >= h->d2) continue;
        const FNode *n = &f->node[stack[sp]];
        if (n->count) {
            for (uint32_t i = n->first; i < n->first + n->count; ++i) {
                const FTri *t = &f->tri[i];
                if (!(t->g & mask)) continue;
                /* (its plane no nearer than the best: it isn't either) */
                float pd = kly_v3_dot(kly_v3_sub(p, t->a), t->n);
                if (pd * pd >= h->d2) continue;
                int feat;
                KlyVec3 c = tri_closest(p, t->a, t->b, t->c, &feat);
                float d2 = kly_v3_len2(kly_v3_sub(p, c));
                if (d2 < h->d2) h->d2 = d2, h->c = c, h->t = i, h->feat = feat;
            }
            continue;
        }
        uint32_t l = n->first, r = l + 1;
        float dl = (f->node[l].mask & mask) ? box_d2(&f->node[l], p) : 1e30f;
        float dr = (f->node[r].mask & mask) ? box_d2(&f->node[r], p) : 1e30f;
        KLY_ASSERT(sp + 2 <= STACK_MAX);
        /* the nearer popped first (the left on a tie) */
        if (dl <= dr) {
            if (dr < h->d2) stack[sp] = r, sd[sp++] = dr;
            if (dl < h->d2) stack[sp] = l, sd[sp++] = dl;
        } else {
            if (dl < h->d2) stack[sp] = l, sd[sp++] = dl;
            if (dr < h->d2) stack[sp] = r, sd[sp++] = dr;
        }
    }
    return h->t != UINT32_MAX;
}

/* A vertex's pseudonormal over the masked faces round it. */
static KlyVec3 vertex_normal(const CharField *f, uint32_t vi, uint32_t mask, KlyVec3 fallback) {
    if (!(f->vm[vi] & ~mask)) return f->vn[vi];
    KlyVec3 s = kly_v3(0, 0, 0);
    for (uint32_t i = f->vt_start[vi]; i < f->vt_start[vi + 1]; ++i)
        if (f->vt[i].g & mask) s = kly_v3_add(s, f->vt[i].w);
    float l = kly_v3_len(s);
    return l > 1e-12f ? kly_v3_scale(s, 1.0f / l) : fallback;
}

/* The pseudonormal of a hit's feature over the masked faces (on the
 * masked piece's border: the masked faces' alone). */
static KlyVec3 feature_normal(const CharField *f, const Hit *h, uint32_t mask) {
    const FInfo *fi = &f->info[h->t];
    switch (h->feat) {
    case FT_V0:
    case FT_V1:
    case FT_V2: return vertex_normal(f, fi->v[h->feat - FT_V0], mask, fi->n);
    case FT_E0:
    case FT_E1:
    case FT_E2: return (fi->emask[h->feat - FT_E0] & ~mask) ? fi->n : fi->en[h->feat - FT_E0];
    default: return fi->n;
    }
}

/* The normal at a hit's point interpolated from its triangle's vertices'
 * pseudonormals (as the skin is shaded): continuous across the facets. */
static KlyVec3 smooth_normal(const CharField *f, const Hit *h, uint32_t mask) {
    const FTri *t = &f->tri[h->t];
    const FInfo *fi = &f->info[h->t];
    KlyVec3 e0 = kly_v3_sub(t->b, t->a), e1 = kly_v3_sub(t->c, t->a), e2 = kly_v3_sub(h->c, t->a);
    float d00 = kly_v3_dot(e0, e0), d01 = kly_v3_dot(e0, e1), d11 = kly_v3_dot(e1, e1);
    float d20 = kly_v3_dot(e2, e0), d21 = kly_v3_dot(e2, e1), den = d00 * d11 - d01 * d01;
    float v = 0, w = 0;
    if (den > 0) v = cm_saturate((d11 * d20 - d01 * d21) / den), w = cm_saturate((d00 * d21 - d01 * d20) / den);
    float u = fmaxf(1.0f - v - w, 0.0f);
    KlyVec3 n = kly_v3_add(kly_v3_scale(vertex_normal(f, fi->v[0], mask, fi->n), u),
                           kly_v3_add(kly_v3_scale(vertex_normal(f, fi->v[1], mask, fi->n), v),
                                      kly_v3_scale(vertex_normal(f, fi->v[2], mask, fi->n), w)));
    float l = kly_v3_len(n);
    return l > 1e-6f ? kly_v3_scale(n, 1.0f / l) : fi->n;
}

/* The whole mesh's winding number at p (1 inside, 0 outside): a far node
 * by its dipole, a near triangle by its solid angle (Van Oosterom and
 * Strackee), summed in the hierarchy's order. */
static float winding(const CharField *f, KlyVec3 p) {
    if (!f->nt) return 0.0f;
    uint32_t stack[STACK_MAX];
    int sp = 0;
    stack[sp++] = 0;
    float sum = 0;
    while (sp) {
        const uint32_t ni = stack[--sp];
        const FNode *n = &f->node[ni];
        const FWind *w = &f->wind[ni];
        KlyVec3 d = kly_v3_sub(w->c, p);
        float l = kly_v3_len(d);
        if (l > 2.0f * w->r) {
            sum += kly_v3_dot(d, w->n) / (l * l * l);
            continue;
        }
        if (n->count) {
            for (uint32_t i = n->first; i < n->first + n->count; ++i) {
                const FTri *t = &f->tri[i];
                KlyVec3 a = kly_v3_sub(t->a, p), b = kly_v3_sub(t->b, p), c = kly_v3_sub(t->c, p);
                float la = kly_v3_len(a), lb = kly_v3_len(b), lc = kly_v3_len(c);
                float det = kly_v3_dot(a, kly_v3_cross(b, c));
                float den = la * lb * lc + kly_v3_dot(a, b) * lc + kly_v3_dot(a, c) * lb + kly_v3_dot(b, c) * la;
                sum += 2.0f * cm_atan2(det, den);
            }
            continue;
        }
        KLY_ASSERT(sp + 2 <= STACK_MAX);
        stack[sp++] = n->first + 1;
        stack[sp++] = n->first;
    }
    return sum / (4.0f * KLY_PI);
}

/* Signed distance and outward unit gradient. */
static float query(const CharField *f, KlyVec3 p, uint32_t mask, KlyVec3 *grad) {
    Hit h;
    if (!closest(f, p, mask, 1e30f, &h)) {
        if (grad) *grad = kly_v3(0, 1, 0);
        return 1e9f;
    }
    KlyVec3 n = feature_normal(f, &h, mask);
    KlyVec3 dp = kly_v3_sub(p, h.c);
    float s = kly_v3_dot(dp, n);
    /* (by a fold the whole body's winding number instead) */
    if (f->tri[h.t].fold) s = winding(f, p) > 0.5f ? -1.0f : 1.0f;
    float d = sqrtf(h.d2);
    if (grad) *grad = smooth_normal(f, &h, mask);
    return s < 0 ? -d : d;
}

float field_sdf(const CharField *f, KlyVec3 p, uint32_t mask) { return query(f, p, mask, NULL); }

KlyVec3 field_grad(const CharField *f, KlyVec3 p, uint32_t mask) {
    KlyVec3 g;
    query(f, p, mask, &g);
    return g;
}

float field_sdf_grad(const CharField *f, KlyVec3 p, uint32_t mask, KlyVec3 *grad) { return query(f, p, mask, grad); }

bool field_ray(const CharField *f, KlyVec3 o, KlyVec3 d, uint32_t mask, float tmax, KlyVec3 *out) {
    /* sphere tracing (the distance is exact: no surface is nearer than
     * it), at least half a millimetre a step, then bisection of the step
     * that came out to a micrometre */
    float prev = field_sdf(f, o, mask), prev_t = 0, t = 0;
    while (t < tmax) {
        t = fminf(t + fmaxf(fabsf(prev), 0.0005f), tmax);
        float s = field_sdf(f, kly_v3_add(o, kly_v3_scale(d, t)), mask);
        if (prev < 0 && s >= 0) {
            float lo = prev_t, hi = t;
            for (int it = 0; it < 24 && hi - lo > 1e-6f; ++it) {
                float mid = 0.5f * (lo + hi);
                if (field_sdf(f, kly_v3_add(o, kly_v3_scale(d, mid)), mask) < 0) lo = mid;
                else hi = mid;
            }
            *out = kly_v3_add(o, kly_v3_scale(d, 0.5f * (lo + hi)));
            return true;
        }
        prev = s, prev_t = t;
    }
    *out = kly_v3_add(o, kly_v3_scale(d, tmax));
    return false;
}

bool field_near(const CharField *f, KlyVec3 p, uint32_t mask, float r) {
    Hit h;
    return closest(f, p, mask, r * r, &h);
}

uint32_t char_field_triangles(const CharField *f) { return f ? f->nt : 0; }

uint64_t char_field_hash(const CharField *f) {
    uint64_t h = kly_hash_bytes(f->tri, sizeof(FTri) * f->nt, 0x6669656c64ull);
    h = kly_hash_bytes(f->info, sizeof(FInfo) * f->nt, h);
    h = kly_hash_bytes(f->vn, sizeof(KlyVec3) * f->nv, h);
    h = kly_hash_bytes(f->vm, sizeof(uint32_t) * f->nv, h);
    h = kly_hash_bytes(f->vt_start, sizeof(uint32_t) * (f->nv + 1), h);
    h = kly_hash_bytes(f->vt, sizeof(VTri) * f->vt_start[f->nv], h);
    h = kly_hash_bytes(f->wind, sizeof(FWind) * f->nn, h);
    return kly_hash_bytes(f->node, sizeof(FNode) * f->nn, h);
}
