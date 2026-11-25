/* Polygon meshes for the template cage and Catmull-Clark subdivision.
 *
 * The cage may contain any polygons; one level of Catmull-Clark turns it
 * into quads only, so the template (two levels) is all quads with smooth
 * edge loops wherever the cage had rings. Vertex order after a level is
 * old vertices, then edge points in first-use order, then face points:
 * a pure function of the input, so generation stays byte-deterministic. */
#include "character_internal.h"

void poly_init(PolyMesh *m) {
    memset(m, 0, sizeof *m);
    kly_vec_push(&m->fstart, 0u);
}

void poly_free(PolyMesh *m) {
    kly_vec_free(&m->pos);
    kly_vec_free(&m->fstart);
    kly_vec_free(&m->fidx);
    kly_vec_free(&m->ftag);
    kly_vec_free(&m->vfixed);
}

uint32_t poly_vertex(PolyMesh *m, KlyVec3 p, bool fixed) {
    kly_vec_push(&m->pos, p);
    kly_vec_push(&m->vfixed, (uint8_t)(fixed ? 1 : 0));
    return m->pos.len - 1;
}

uint32_t poly_face(PolyMesh *m, const uint32_t *idx, uint32_t n, FaceTag tag) {
    KLY_CHECK(n >= 3);
    for (uint32_t i = 0; i < n; ++i) {
        KLY_CHECK(idx[i] < m->pos.len);
        kly_vec_push(&m->fidx, idx[i]);
    }
    kly_vec_push(&m->fstart, m->fidx.len);
    kly_vec_push(&m->ftag, tag);
    return m->ftag.len - 1;
}

static uint64_t edge_key(uint32_t a, uint32_t b) { return ((uint64_t)a << 32) | b; }

bool poly_is_closed_manifold(const PolyMesh *m, uint32_t *bad_edges) {
    KlyMap directed = { 0 };
    uint32_t bad = 0;
    uint32_t nf = poly_face_count(m);
    for (uint32_t f = 0; f < nf; ++f) {
        uint32_t s = m->fstart.data[f], e = m->fstart.data[f + 1];
        for (uint32_t i = s; i < e; ++i) {
            uint32_t a = m->fidx.data[i], b = m->fidx.data[i + 1 < e ? i + 1 : s];
            if (a == b) bad++;
            if (!kly_map_set(&directed, edge_key(a, b), f)) bad++; /* same direction twice */
        }
    }
    for (uint32_t i = 0; i < directed.count; ++i) {
        uint64_t k = directed.keys[i];
        uint32_t a = (uint32_t)(k >> 32), b = (uint32_t)k;
        if (!kly_map_has(&directed, edge_key(b, a))) bad++;
    }
    /* every vertex is used */
    uint8_t *used = kly_calloc(m->pos.len ? m->pos.len : 1, 1);
    for (uint32_t i = 0; i < m->fidx.len; ++i) used[m->fidx.data[i]] = 1;
    for (uint32_t v = 0; v < m->pos.len; ++v)
        if (!used[v]) bad++;
    kly_free(used);
    kly_map_free(&directed);
    if (bad_edges) *bad_edges = bad;
    return bad == 0;
}

typedef struct Edge {
    uint32_t a, b;
    uint32_t f0, f1;
} Edge;

void poly_subdivide(const PolyMesh *in, PolyMesh *out, U32Vec *loops, uint32_t loop_count) {
    uint32_t nv = in->pos.len, nf = poly_face_count(in);
    KlyMap emap = { 0 };
    KlyVec(Edge) edges = { 0 };
    /* face edge index per corner */
    uint32_t *fe = kly_alloc(sizeof(uint32_t) * (in->fidx.len ? in->fidx.len : 1));
    for (uint32_t f = 0; f < nf; ++f) {
        uint32_t s = in->fstart.data[f], e = in->fstart.data[f + 1];
        for (uint32_t i = s; i < e; ++i) {
            uint32_t a = in->fidx.data[i], b = in->fidx.data[i + 1 < e ? i + 1 : s];
            uint64_t key = a < b ? edge_key(a, b) : edge_key(b, a);
            uint64_t *slot = kly_map_get_ptr(&emap, key);
            if (slot) {
                edges.data[*slot].f1 = f;
                fe[i] = (uint32_t)*slot;
            } else {
                kly_map_set(&emap, key, edges.len);
                fe[i] = edges.len;
                kly_vec_push(&edges, (Edge){ a < b ? a : b, a < b ? b : a, f, UINT32_MAX });
            }
        }
    }
    uint32_t ne = edges.len;
    KlyVec3 *fp = kly_alloc(sizeof(KlyVec3) * (nf ? nf : 1));
    for (uint32_t f = 0; f < nf; ++f) {
        uint32_t s = in->fstart.data[f], e = in->fstart.data[f + 1];
        KlyVec3 c = kly_v3(0, 0, 0);
        for (uint32_t i = s; i < e; ++i) c = kly_v3_add(c, in->pos.data[in->fidx.data[i]]);
        fp[f] = kly_v3_scale(c, 1.0f / (float)(e - s));
    }
    KlyVec3 *ep = kly_alloc(sizeof(KlyVec3) * (ne ? ne : 1));
    for (uint32_t i = 0; i < ne; ++i) {
        Edge *ed = &edges.data[i];
        KlyVec3 mid = kly_v3_add(in->pos.data[ed->a], in->pos.data[ed->b]);
        if (ed->f1 == UINT32_MAX) ep[i] = kly_v3_scale(mid, 0.5f);
        else ep[i] = kly_v3_scale(kly_v3_add(mid, kly_v3_add(fp[ed->f0], fp[ed->f1])), 0.25f);
    }
    /* vertex points: (F + 2R + (n - 3) P) / n */
    KlyVec3 *fsum = kly_calloc(nv ? nv : 1, sizeof(KlyVec3)), *rsum = kly_calloc(nv ? nv : 1, sizeof(KlyVec3));
    uint32_t *fcount = kly_calloc(nv ? nv : 1, sizeof(uint32_t)), *ecount = kly_calloc(nv ? nv : 1, sizeof(uint32_t));
    for (uint32_t f = 0; f < nf; ++f)
        for (uint32_t i = in->fstart.data[f]; i < in->fstart.data[f + 1]; ++i) {
            uint32_t v = in->fidx.data[i];
            fsum[v] = kly_v3_add(fsum[v], fp[f]);
            fcount[v]++;
        }
    for (uint32_t i = 0; i < ne; ++i) {
        KlyVec3 mid = kly_v3_scale(kly_v3_add(in->pos.data[edges.data[i].a], in->pos.data[edges.data[i].b]), 0.5f);
        rsum[edges.data[i].a] = kly_v3_add(rsum[edges.data[i].a], mid);
        rsum[edges.data[i].b] = kly_v3_add(rsum[edges.data[i].b], mid);
        ecount[edges.data[i].a]++;
        ecount[edges.data[i].b]++;
    }
    poly_init(out);
    kly_vec_reserve(&out->pos, nv + ne + nf);
    for (uint32_t v = 0; v < nv; ++v) {
        KlyVec3 p = in->pos.data[v];
        uint32_t n = ecount[v];
        KlyVec3 q = p;
        if (n >= 3 && fcount[v] == n) {
            KlyVec3 F = kly_v3_scale(fsum[v], 1.0f / (float)fcount[v]), R = kly_v3_scale(rsum[v], 1.0f / (float)n);
            q = kly_v3_scale(kly_v3_add(kly_v3_add(F, kly_v3_scale(R, 2.0f)), kly_v3_scale(p, (float)n - 3.0f)),
                             1.0f / (float)n);
        }
        poly_vertex(out, q, in->vfixed.data[v] != 0);
    }
    for (uint32_t i = 0; i < ne; ++i)
        poly_vertex(out, ep[i], in->vfixed.data[edges.data[i].a] && in->vfixed.data[edges.data[i].b]);
    for (uint32_t f = 0; f < nf; ++f) {
        bool fixed = true;
        for (uint32_t i = in->fstart.data[f]; i < in->fstart.data[f + 1]; ++i)
            fixed = fixed && in->vfixed.data[in->fidx.data[i]];
        poly_vertex(out, fp[f], fixed);
    }
    for (uint32_t f = 0; f < nf; ++f) {
        uint32_t s = in->fstart.data[f], e = in->fstart.data[f + 1], n = e - s;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t ci = s + i, cp = s + (i + n - 1) % n;
            uint32_t q[4] = { in->fidx.data[ci], nv + fe[ci], nv + ne + f, nv + fe[cp] };
            poly_face(out, q, 4, in->ftag.data[f]);
        }
    }
    for (uint32_t l = 0; l < loop_count; ++l) {
        U32Vec *lp = &loops[l];
        uint32_t n = lp->len;
        if (n < 2) continue;
        U32Vec nl = { 0 };
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t a = lp->data[i], b = lp->data[(i + 1) % n];
            kly_vec_push(&nl, a);
            uint64_t idx;
            if (kly_map_get(&emap, a < b ? edge_key(a, b) : edge_key(b, a), &idx)) kly_vec_push(&nl, nv + (uint32_t)idx);
        }
        kly_vec_free(lp);
        *lp = nl;
    }
    kly_free(fsum);
    kly_free(rsum);
    kly_free(fcount);
    kly_free(ecount);
    kly_free(ep);
    kly_free(fp);
    kly_free(fe);
    kly_vec_free(&edges);
    kly_map_free(&emap);
}

void char_vertex_normals(uint32_t nv, const KlyVec3 *p, uint32_t nf, const uint32_t *quads, KlyVec3 *out) {
    memset(out, 0, sizeof(KlyVec3) * nv);
    for (uint32_t f = 0; f < nf; ++f) {
        const uint32_t *q = &quads[4 * f];
        /* quad normal from its diagonals (area weighted) */
        KlyVec3 n = kly_v3_cross(kly_v3_sub(p[q[2]], p[q[0]]), kly_v3_sub(p[q[3]], p[q[1]]));
        for (int k = 0; k < 4; ++k) out[q[k]] = kly_v3_add(out[q[k]], n);
    }
    for (uint32_t v = 0; v < nv; ++v) {
        KlyVec3 n = kly_v3_norm(out[v]);
        out[v] = kly_v3_len2(n) > 0 ? n : kly_v3(0, 1, 0);
    }
}
