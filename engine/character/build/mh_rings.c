/* The rings on the MakeHuman base (KCB2's RING chunk), and the topology
 * helpers the rings and the face tags share: vertex -> faces, mirror
 * faces, edge loops and the two sides of a closed loop.
 *
 * The rings themselves are frozen in mh_rings.inc (left side and
 * mid-plane, base.obj's vertex numbers; tools/blender/charbase/mh_tags.py
 * found them); here each is mapped onto the base, checked to be a closed,
 * simple loop of quad edges running with its far side on its left, given
 * its far side (the smaller side it splits the body into), and mirrored
 * onto the right. */
#include "mh_build.h"

#include <stdio.h>
#include <string.h>

typedef struct RingDef {
    const char *name;
    uint32_t n;
    const uint32_t *v;
} RingDef;

static const RingDef g_rings[] = {
#define MHR(name, ...) { name, sizeof((const uint32_t[]){ __VA_ARGS__ }) / sizeof(uint32_t), (const uint32_t[]){ __VA_ARGS__ } },
#include "mh_rings.inc"
#undef MHR
};

#define FAIL(...)                                    \
    do {                                             \
        if (err && errn) snprintf(err, errn, __VA_ARGS__); \
        return false;                                \
    } while (0)

/* ---- topology ---- */

static bool face_has(const uint32_t *q, uint32_t v) { return q[0] == v || q[1] == v || q[2] == v || q[3] == v; }

bool mh_topo_init(MhTopo *t, const CharBase *b) {
    memset(t, 0, sizeof *t);
    t->b = b;
    t->vs = kly_calloc(b->nv + 1, sizeof(uint32_t));
    t->vl = kly_alloc(sizeof(uint32_t) * 4 * b->nf);
    uint32_t *fill = kly_calloc(b->nv, sizeof(uint32_t));
    for (uint32_t i = 0; i < 4 * b->nf; ++i) t->vs[b->quads[i] + 1]++;
    for (uint32_t v = 0; v < b->nv; ++v) t->vs[v + 1] += t->vs[v];
    for (uint32_t i = 0; i < 4 * b->nf; ++i) t->vl[t->vs[b->quads[i]] + fill[b->quads[i]]++] = i / 4;
    kly_free(fill);
    t->pos = kly_alloc(sizeof(int32_t) * b->nv);
    for (uint32_t v = 0; v < b->nv; ++v) t->pos[v] = -1;
    t->stack = kly_alloc(sizeof(uint32_t) * b->nf);
    t->fmir = kly_alloc(sizeof(uint32_t) * b->nf);
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        uint32_t m[4] = { b->mirror[q[0]], b->mirror[q[1]], b->mirror[q[2]], b->mirror[q[3]] };
        t->fmir[f] = UINT32_MAX;
        for (uint32_t i = t->vs[m[0]]; i < t->vs[m[0] + 1]; ++i) {
            const uint32_t *g = &b->quads[4 * t->vl[i]];
            if (face_has(g, m[1]) && face_has(g, m[2]) && face_has(g, m[3])) t->fmir[f] = t->vl[i];
        }
        if (t->fmir[f] == UINT32_MAX) return false;
    }
    return true;
}

void mh_topo_free(MhTopo *t) {
    kly_free(t->vs);
    kly_free(t->vl);
    kly_free(t->fmir);
    kly_free(t->pos);
    kly_free(t->stack);
    memset(t, 0, sizeof *t);
}

/* Whether a, b is an edge of quad q (either way round). */
static bool quad_edge(const uint32_t *q, uint32_t a, uint32_t b) {
    for (int k = 0; k < 4; ++k)
        if (q[k] == a && (q[(k + 1) & 3] == b || q[(k + 3) & 3] == b)) return true;
    return false;
}

uint32_t mh_topo_across(const MhTopo *t, uint32_t f, uint32_t a, uint32_t b) {
    for (uint32_t i = t->vs[a]; i < t->vs[a + 1]; ++i)
        if (t->vl[i] != f && quad_edge(&t->b->quads[4 * t->vl[i]], a, b)) return t->vl[i];
    return UINT32_MAX;
}

bool mh_topo_walk(const MhTopo *t, uint32_t a, uint32_t b, uint32_t n, U32Vec *out) {
    const CharBase *B = t->b;
    kly_vec_clear(out);
    if (a >= B->nv || b >= B->nv) return false;
    kly_vec_push(out, a);
    uint32_t prev = a, cur = b;
    while (cur != a) {
        kly_vec_push(out, cur);
        if (out->len > n || t->vs[cur + 1] - t->vs[cur] != 4) return false;
        /* the neighbour of cur that shares no face with prev */
        uint32_t nb[8], nn = 0, next = UINT32_MAX, found = 0;
        for (uint32_t i = t->vs[cur]; i < t->vs[cur + 1]; ++i) {
            const uint32_t *q = &B->quads[4 * t->vl[i]];
            for (int k = 0; k < 4; ++k)
                for (int s = 1; q[k] == cur && s <= 3; s += 2) {
                    uint32_t c = q[(k + s) & 3], j = 0;
                    while (j < nn && nb[j] != c) j++;
                    if (j == nn && nn < 8) nb[nn++] = c;
                }
        }
        for (uint32_t j = 0; j < nn; ++j) {
            bool near = false;
            for (uint32_t i = t->vs[cur]; i < t->vs[cur + 1]; ++i) {
                const uint32_t *g = &B->quads[4 * t->vl[i]];
                if (face_has(g, prev) && face_has(g, nb[j])) near = true;
            }
            if (!near) next = nb[j], found++;
        }
        if (found != 1) return false;
        prev = cur, cur = next;
    }
    return out->len == n;
}

/* Floods the faces reachable from f without crossing the loop (pos marks
 * its vertices) with mark m; the count. */
static uint32_t flood(const MhTopo *t, uint32_t f, uint8_t m, uint8_t *mark, uint32_t n) {
    const CharBase *b = t->b;
    uint32_t sp = 0, count = 0;
    mark[f] = m;
    t->stack[sp++] = f;
    while (sp) {
        uint32_t g = t->stack[--sp];
        count++;
        const uint32_t *q = &b->quads[4 * g];
        for (int k = 0; k < 4; ++k) {
            uint32_t u = q[k], v = q[(k + 1) & 3];
            int32_t pu = t->pos[u], pv = t->pos[v];
            if (pu >= 0 && pv >= 0) {
                uint32_t d = (uint32_t)(pu > pv ? pu - pv : pv - pu);
                if (d == 1 || d == n - 1) continue;
            }
            uint32_t h = mh_topo_across(t, g, u, v);
            if (h != UINT32_MAX && !mark[h]) {
                mark[h] = m;
                t->stack[sp++] = h;
            }
        }
    }
    return count;
}

bool mh_topo_inside(const MhTopo *t, const uint32_t *loop, uint32_t n, uint8_t *in) {
    const CharBase *b = t->b;
    memset(in, 0, b->nf);
    bool ok = n >= 3;
    uint32_t set = 0;
    for (; ok && set < n; ++set) {
        ok = loop[set] < b->nv && t->pos[loop[set]] < 0;
        if (ok) t->pos[loop[set]] = (int32_t)set;
    }
    uint32_t f0 = UINT32_MAX, f1 = UINT32_MAX;
    for (uint32_t i = 0; ok && i < n; ++i) ok = mh_topo_across(t, UINT32_MAX, loop[i], loop[(i + 1) % n]) != UINT32_MAX;
    if (ok) {
        f0 = mh_topo_across(t, UINT32_MAX, loop[0], loop[1]);
        f1 = mh_topo_across(t, f0, loop[0], loop[1]);
        ok = f1 != UINT32_MAX;
    }
    uint32_t c0 = 0, c1 = 0;
    if (ok) {
        c0 = flood(t, f0, 1, in, n);
        ok = in[f1] == 0;
    }
    if (ok) {
        c1 = flood(t, f1, 2, in, n);
        ok = c0 + c1 == b->nf;
    }
    for (uint32_t i = 0; i < set; ++i) t->pos[loop[i]] = -1;
    uint8_t keep = c0 <= c1 ? 1 : 2;
    for (uint32_t f = 0; f < b->nf; ++f) in[f] = ok && in[f] == keep;
    return ok;
}

/* ---- rings ---- */

/* Whether the far side's face on the loop's first edge holds it in its
 * own order (loop[0] then loop[1]). */
static bool runs_left(const MhTopo *t, const uint32_t *loop, const uint8_t *far) {
    uint32_t f = mh_topo_across(t, UINT32_MAX, loop[0], loop[1]);
    if (f == UINT32_MAX) return false;
    if (!far[f]) f = mh_topo_across(t, f, loop[0], loop[1]);
    if (f == UINT32_MAX || !far[f]) return false;
    const uint32_t *q = &t->b->quads[4 * f];
    for (int k = 0; k < 4; ++k)
        if (q[k] == loop[0]) return q[(k + 1) & 3] == loop[1];
    return false;
}

static void set_far(CharRing *g, const uint8_t *far, uint32_t nf) {
    kly_vec_clear(&g->far);
    for (uint32_t f = 0; f < nf; ++f)
        if (far[f]) kly_vec_push(&g->far, f);
}

bool mh_rings_build(CharBase *b, const int32_t *map, uint32_t no, uint64_t *hash, char *err, size_t errn) {
    MhTopo t;
    if (!mh_topo_init(&t, b)) {
        mh_topo_free(&t);
        FAIL("the body has a face without a mirror face");
    }
    uint8_t *far = kly_alloc(b->nf);
    bool ok = true;
    for (size_t i = 0; ok && i < sizeof g_rings / sizeof g_rings[0]; ++i) {
        const RingDef *d = &g_rings[i];
        int id = char_ring_find(d->name), mr = id >= 0 ? char_ring_mirror(id) : -1;
        *hash = kly_hash_bytes(d->name, strlen(d->name), *hash);
        *hash = kly_hash_bytes(d->v, sizeof(uint32_t) * d->n, *hash);
        if (id < 0 || b->rings[id].loop.len || mr < id) {
            if (err && errn) snprintf(err, errn, "mh_rings.inc: ring %s unknown, repeated or right-sided", d->name);
            ok = false;
            break;
        }
        CharRing *g = &b->rings[id];
        for (uint32_t k = 0; ok && k < d->n; ++k) {
            ok = d->v[k] < no && map[d->v[k]] >= 0 && (uint32_t)map[d->v[k]] < b->nv;
            if (ok) kly_vec_push(&g->loop, (uint32_t)map[d->v[k]]);
        }
        ok = ok && mh_topo_inside(&t, g->loop.data, g->loop.len, far) && runs_left(&t, g->loop.data, far);
        if (!ok) {
            if (err && errn) snprintf(err, errn, "mh_rings.inc: ring %s is not a closed, simple quad edge loop running with its far side on its left", d->name);
            break;
        }
        set_far(g, far, b->nf);
        if (mr == id) continue;
        /* the right side: the mirror, run backwards (from the same vertex) */
        CharRing *h = &b->rings[mr];
        uint32_t n = g->loop.len;
        for (uint32_t k = 0; k < n; ++k) kly_vec_push(&h->loop, b->mirror[g->loop.data[(n - k) % n]]);
        ok = mh_topo_inside(&t, h->loop.data, n, far) && runs_left(&t, h->loop.data, far);
        for (uint32_t k = 0; ok && k < g->far.len; ++k) ok = far[t.fmir[g->far.data[k]]];
        set_far(h, far, b->nf);
        ok = ok && g->far.len == h->far.len;
        if (!ok && err && errn) snprintf(err, errn, "mh_rings.inc: ring %s's mirror is not its mirror", d->name);
    }
    for (int r = 0; ok && r < RING_COUNT; ++r)
        if (!b->rings[r].loop.len) {
            if (err && errn) snprintf(err, errn, "mh_rings.inc: no ring %s", char_ring_names[r]);
            ok = false;
        }
    for (int c = 0; ok && c < CUT_COUNT; ++c) {
        kly_vec_clear(&b->loops[c]);
        for (uint32_t k = 0; k < b->rings[c].loop.len; ++k) kly_vec_push(&b->loops[c], b->rings[c].loop.data[k]);
        b->cut_band[c] = (uint8_t)(1 + c % 3);
    }
    kly_free(far);
    mh_topo_free(&t);
    return ok;
}
