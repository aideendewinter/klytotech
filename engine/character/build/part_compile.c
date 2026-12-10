/* Parts for klyto-charbase (docs/character-formats.md, "Parts"): a part's
 * source, assets/character/parts/<id>/part.kpart (KDL) and the glTF binary
 * it names, compiled against the base into a KCP2 file. Blender writes the
 * sources (tools/blender/parts) from the guide below; the build only reads
 * them.
 *
 * A vertex the glb's _BODY attribute gives a ring loop's body vertex (or,
 * without _BODY, one exactly on it) becomes that body vertex's seam alias.
 * With _BODY (or the glb's points mesh "fit", POSITION and _BODY: body
 * vertices where the source had them, for an addon) the part is first
 * moved and uniformly scaled onto the base by the least-squares fit of
 * those vertices to theirs, so a base moved or scaled as a whole needs no
 * new source; a fit off by more than PC_FIT_MAX anywhere is a changed
 * ring, and fails. Every other vertex, and the ends of the bones and
 * joint overrides, binds to the nearest anchor or body triangle
 * (BIND_TRIANGLE: the offset along its normal, first edge and their
 * cross, as the bake evaluates it); with blend, a vertex farther over the
 * part from its seam binds toward the blend triangle as well, the two
 * mixed (a KCP2 blended binding), and wholly to it beyond. The morph
 * targets' deltas turn into the same frames. Without UVs in the glb, a
 * bound vertex takes the body's UV at its nearest point, so the skin
 * texture runs on across the seam.
 *
 * Deterministic: numbers come from the glb's binary chunk and the KDL's
 * few literals, the search keeps the first nearest triangle in face order,
 * and directories compile in name order. */
#include "character/build/mh_build.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/log.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define PC_ANCHORS 16
#define PC_SEAM_SNAP 0.0005f /* a stale source's seam vertex: aliased with a warning within this */
#define PC_FIT_MAX 0.0005f   /* _BODY: the most a fitted vertex may miss its body vertex by */

typedef struct PcErr {
    char *s;
    size_t n;
} PcErr;

static bool fail(PcErr *e, const char *fmt, const char *a, const char *b) {
    if (e->n) snprintf(e->s, e->n, fmt, a, b);
    return false;
}

/* ---- the glb ---- */

typedef struct Glb {
    MhJson js;
    const uint8_t *bin;
    size_t bin_len;
} Glb;

static uint32_t rd_u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static bool js_u32(const MhJson *j, uint32_t *out) {
    if (!j || j->kind != MJ_NUM) return false;
    int64_t m = j->num.mant;
    for (int32_t e = j->num.exp10; e > 0; --e) {
        if (m > INT64_MAX / 10) return false;
        m *= 10;
    }
    for (int32_t e = j->num.exp10; e < 0; ++e) {
        if (m % 10) return false;
        m /= 10;
    }
    if (m < 0 || m > (int64_t)UINT32_MAX) return false;
    *out = (uint32_t)m;
    return true;
}

static const MhJson *js_at(const MhJson *arr, uint32_t i) { return arr && arr->kind == MJ_ARR && i < arr->n ? &arr->items[i] : NULL; }

static bool glb_open(Glb *g, const uint8_t *d, size_t n) {
    memset(g, 0, sizeof *g);
    if (n < 20 || rd_u32(d) != 0x46546C67u || rd_u32(d + 4) != 2 || rd_u32(d + 8) > n) return false;
    size_t len = rd_u32(d + 8), at = 12;
    bool have_json = false;
    while (at + 8 <= len) {
        size_t cl = rd_u32(d + at), type = rd_u32(d + at + 4);
        if (cl > len - at - 8) return false;
        if (type == 0x4E4F534Au && !have_json) {
            if (!mh_json_parse((const char *)d + at + 8, cl, &g->js)) return false;
            have_json = true;
        } else if (type == 0x004E4942u && !g->bin) {
            g->bin = d + at + 8;
            g->bin_len = cl;
        }
        at += 8 + ((cl + 3) & ~(size_t)3);
    }
    if (!have_json) return false;
    if (g->js.kind != MJ_OBJ) {
        mh_json_free(&g->js);
        return false;
    }
    return true;
}

/* Accessor idx as comps numbers per element (floats as they are,
 * integers converted), kly_alloc'd; its element count in *count. */
static float *glb_accessor(const Glb *g, uint32_t idx, uint32_t comps, uint32_t *count) {
    const MhJson *acc = js_at(mh_json_get(&g->js, "accessors"), idx);
    uint32_t view_i, ctype, n, off = 0;
    const MhJson *type = mh_json_get(acc, "type");
    if (!acc || !js_u32(mh_json_get(acc, "bufferView"), &view_i) || !js_u32(mh_json_get(acc, "componentType"), &ctype) ||
        !js_u32(mh_json_get(acc, "count"), &n) || !type || type->kind != MJ_STR)
        return NULL;
    if (mh_json_get(acc, "byteOffset") && !js_u32(mh_json_get(acc, "byteOffset"), &off)) return NULL;
    uint32_t want = !strcmp(type->str, "SCALAR") ? 1 : !strcmp(type->str, "VEC2") ? 2 : !strcmp(type->str, "VEC3") ? 3 : !strcmp(type->str, "VEC4") ? 4 : 0;
    if (want != comps) return NULL;
    uint32_t csize = ctype == 5126 || ctype == 5125 ? 4 : ctype == 5123 ? 2 : ctype == 5121 ? 1 : 0;
    if (!csize) return NULL;
    const MhJson *view = js_at(mh_json_get(&g->js, "bufferViews"), view_i);
    uint32_t vbuf = 0, voff = 0, vlen, stride = 0;
    if (!view || !js_u32(mh_json_get(view, "byteLength"), &vlen)) return NULL;
    if (mh_json_get(view, "buffer") && (!js_u32(mh_json_get(view, "buffer"), &vbuf) || vbuf != 0)) return NULL;
    if (mh_json_get(view, "byteOffset") && !js_u32(mh_json_get(view, "byteOffset"), &voff)) return NULL;
    if (mh_json_get(view, "byteStride") && !js_u32(mh_json_get(view, "byteStride"), &stride)) return NULL;
    if (!stride) stride = csize * comps;
    if (!g->bin || (uint64_t)voff + vlen > g->bin_len) return NULL;
    if (n && (uint64_t)off + (uint64_t)stride * (n - 1) + csize * comps > vlen) return NULL;
    float *out = kly_alloc(sizeof(float) * comps * (n ? n : 1));
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t k = 0; k < comps; ++k) {
            const uint8_t *p = g->bin + voff + off + (size_t)stride * i + csize * k;
            float v;
            if (ctype == 5126) {
                uint32_t u = rd_u32(p);
                memcpy(&v, &u, 4);
            } else if (ctype == 5125)
                v = (float)rd_u32(p);
            else if (ctype == 5123)
                v = (float)((uint32_t)p[0] | (uint32_t)p[1] << 8);
            else
                v = (float)p[0];
            out[comps * i + k] = v;
        }
    *count = n;
    return out;
}

/* The first primitive of the mesh named name. */
static const MhJson *glb_prim(const Glb *g, const char *name, const MhJson **mesh) {
    const MhJson *meshes = mh_json_get(&g->js, "meshes");
    for (uint32_t i = 0; meshes && meshes->kind == MJ_ARR && i < meshes->n; ++i) {
        const MhJson *m = &meshes->items[i], *nm = mh_json_get(m, "name");
        if (!nm || nm->kind != MJ_STR || strcmp(nm->str, name)) continue;
        if (mesh) *mesh = m;
        return js_at(mh_json_get(m, "primitives"), 0);
    }
    return NULL;
}

/* ---- binding to the body ---- */

typedef struct Body {
    const CharBase *b;
    KlyVec3 *fc;  /* per face: its corners' bounding sphere */
    float *fr;
    uint8_t *use; /* faces a part may bind to */
} Body;

static void body_init(Body *s, const CharBase *b) {
    s->b = b;
    s->fc = kly_alloc(sizeof(KlyVec3) * b->nf);
    s->fr = kly_alloc(sizeof(float) * b->nf);
    s->use = kly_alloc(b->nf);
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        KlyVec3 c = kly_v3_scale(kly_v3_add(kly_v3_add(b->v0[q[0]], b->v0[q[1]]), kly_v3_add(b->v0[q[2]], b->v0[q[3]])), 0.25f);
        float r = 0;
        for (int k = 0; k < 4; ++k) r = fmaxf(r, kly_v3_dist(c, b->v0[q[k]]));
        s->fc[f] = c, s->fr[f] = r * 1.0001f + 1e-6f;
        uint8_t ch = b->f_chart ? b->f_chart[f] : CH_TORSO;
        s->use[f] = ch != CH_INNER && ch < MH_CH_SOCKET_L;
    }
}

static void body_free(Body *s) {
    kly_free(s->fc);
    kly_free(s->fr);
    kly_free(s->use);
}

/* The closest point to p on triangle abc: b's and c's weights. */
static KlyVec3 tri_closest(KlyVec3 p, KlyVec3 a, KlyVec3 b, KlyVec3 c, float *u, float *v) {
    KlyVec3 ab = kly_v3_sub(b, a), ac = kly_v3_sub(c, a), ap = kly_v3_sub(p, a);
    float d1 = kly_v3_dot(ab, ap), d2 = kly_v3_dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return *u = 0, *v = 0, a;
    KlyVec3 bp = kly_v3_sub(p, b);
    float d3 = kly_v3_dot(ab, bp), d4 = kly_v3_dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return *u = 1, *v = 0, b;
    float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        float t = d1 / (d1 - d3);
        return *u = t, *v = 0, kly_v3_add(a, kly_v3_scale(ab, t));
    }
    KlyVec3 cp = kly_v3_sub(p, c);
    float d5 = kly_v3_dot(ab, cp), d6 = kly_v3_dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return *u = 0, *v = 1, c;
    float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        float t = d2 / (d2 - d6);
        return *u = 0, *v = t, kly_v3_add(a, kly_v3_scale(ac, t));
    }
    float va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        float t = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return *u = 1 - t, *v = t, kly_v3_add(b, kly_v3_scale(kly_v3_sub(c, b), t));
    }
    float den = 1.0f / (va + vb + vc);
    *u = vb * den, *v = vc * den;
    return kly_v3_add(a, kly_v3_add(kly_v3_scale(ab, *u), kly_v3_scale(ac, *v)));
}

/* The frame the bake evaluates a triangle binding in (part_bind_eval). */
static void tri_frame(const KlyVec3 *p, const CharBind *bd, KlyVec3 *n, KlyVec3 *t1, KlyVec3 *t2) {
    KlyVec3 pa = p[bd->a], pb = p[bd->b], pc = p[bd->c];
    *n = kly_v3_norm(kly_v3_cross(kly_v3_sub(pb, pa), kly_v3_sub(pc, pa)));
    *t1 = kly_v3_norm(kly_v3_sub(pb, pa));
    *t2 = kly_v3_cross(*n, *t1);
}

static KlyVec3 to_frame(const KlyVec3 *p, const CharBind *bd, KlyVec3 d) {
    KlyVec3 n, t1, t2;
    tri_frame(p, bd, &n, &t1, &t2);
    return kly_v3(kly_v3_dot(d, n), kly_v3_dot(d, t1), kly_v3_dot(d, t2));
}

/* Where a part binds: to the nearest of its anchor triangles (any three
 * body vertices: a large triangle the part follows as one piece), else to
 * the nearest usable body face not marked in skip. */
typedef struct BindTo {
    const Body *body;
    const uint8_t *skip;
    const uint32_t *anchor; /* 3 per anchor */
    uint32_t nanchor;
} BindTo;

/* p bound as to says (the first nearest triangle on a tie); the body's
 * UV at the nearest usable face in *uv (side +1 / -1: of the faces on that
 * side of the mirror plane, x > 0 / x < 0). */
static CharBind bind_nearest_side(const BindTo *to, KlyVec3 p, KlyVec2 *uv, int side) {
    const Body *s = to->body;
    const CharBase *b = s->b;
    const uint8_t *skip = to->skip;
    float best = 1e30f;
    CharBind bd = { .kind = BIND_TRIANGLE };
    KlyVec3 at = p;
    uint32_t rc[3] = { 0, 0, 0 };
    for (uint32_t f = 0; (uv || !to->nanchor) && f < b->nf; ++f) {
        if (!s->use[f] || (skip && skip[f]) || (side && (float)side * s->fc[f].x <= 0) || kly_v3_dist(p, s->fc[f]) - s->fr[f] >= best) continue;
        const uint32_t *q = &b->quads[4 * f];
        for (int t = 0; t < 2; ++t) {
            uint32_t ia = q[0], ib = q[t + 1], ic = q[t + 2];
            float u, v;
            KlyVec3 c = tri_closest(p, b->v0[ia], b->v0[ib], b->v0[ic], &u, &v);
            float d = kly_v3_dist(p, c);
            if (d >= best) continue;
            best = d;
            bd.a = ia, bd.b = ib, bd.c = ic, bd.u = u, bd.v = v;
            at = c;
            rc[0] = b->corner_r[4 * f], rc[1] = b->corner_r[4 * f + t + 1], rc[2] = b->corner_r[4 * f + t + 2];
        }
    }
    if (uv) {
        KlyVec2 a = b->r_uv[rc[0]], bb = b->r_uv[rc[1]], c = b->r_uv[rc[2]];
        float w = 1.0f - bd.u - bd.v;
        *uv = (KlyVec2){ a.x * w + bb.x * bd.u + c.x * bd.v, a.y * w + bb.y * bd.u + c.y * bd.v };
    }
    best = 1e30f;
    for (uint32_t k = 0; k < to->nanchor; ++k) {
        const uint32_t *t = &to->anchor[3 * k];
        float u, v;
        KlyVec3 c = tri_closest(p, b->v0[t[0]], b->v0[t[1]], b->v0[t[2]], &u, &v);
        float d = kly_v3_dist(p, c);
        if (d >= best) continue;
        best = d;
        bd.a = t[0], bd.b = t[1], bd.c = t[2], bd.u = u, bd.v = v;
        at = c;
    }
    bd.off = to_frame(b->v0, &bd, kly_v3_sub(p, at));
    return bd;
}

static CharBind bind_nearest(const BindTo *to, KlyVec3 p, KlyVec2 *uv) { return bind_nearest_side(to, p, uv, 0); }

/* The body's UV at p's nearest point of the usable faces within r of c
 * (side as bind_nearest_side's); false when there are none. */
static bool region_uv(const BindTo *to, KlyVec3 c, float r, KlyVec3 p, int side, KlyVec2 *uv) {
    const Body *s = to->body;
    const CharBase *b = s->b;
    float best = 1e30f;
    bool got = false;
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (!s->use[f] || (to->skip && to->skip[f]) || (side && (float)side * s->fc[f].x <= 0) || kly_v3_dist(c, s->fc[f]) > r) continue;
        if (kly_v3_dist(p, s->fc[f]) - s->fr[f] >= best) continue;
        const uint32_t *q = &b->quads[4 * f];
        for (int t = 0; t < 2; ++t) {
            float u, v;
            KlyVec3 x = tri_closest(p, b->v0[q[0]], b->v0[q[t + 1]], b->v0[q[t + 2]], &u, &v);
            float d = kly_v3_dist(p, x);
            if (d >= best) continue;
            best = d;
            got = true;
            KlyVec2 ua = b->r_uv[b->corner_r[4 * f]], ub = b->r_uv[b->corner_r[4 * f + t + 1]], uc = b->r_uv[b->corner_r[4 * f + t + 2]];
            float w = 1.0f - u - v;
            *uv = (KlyVec2){ ua.x * w + ub.x * u + uc.x * v, ua.y * w + ub.y * u + uc.y * v };
        }
    }
    return got;
}

/* p bound to the triangle of body vertices t at its closest point. */
static CharBind bind_on(const CharBase *b, const uint32_t t[3], KlyVec3 p) {
    CharBind bd = { .kind = BIND_TRIANGLE, .a = t[0], .b = t[1], .c = t[2] };
    KlyVec3 c = tri_closest(p, b->v0[t[0]], b->v0[t[1]], b->v0[t[2]], &bd.u, &bd.v);
    bd.off = to_frame(b->v0, &bd, kly_v3_sub(p, c));
    return bd;
}

/* The UV of body vertex v in the first face round it the part keeps (side
 * +1 / -1: the first such face on that side of the mirror plane, if any). */
static KlyVec2 alias_uv_side(const CharBase *b, const uint8_t *removed, uint32_t v, int side) {
    for (uint32_t k = b->vf_start[v]; side && k < b->vf_start[v + 1]; ++k) {
        uint32_t f = b->vf_list[k];
        float x = 0;
        for (int q = 0; q < 4; ++q) x += b->v0[b->quads[4 * f + q]].x;
        if (removed[f] || (float)side * x <= 0) continue;
        for (int q = 0; q < 4; ++q)
            if (b->quads[4 * f + q] == v) return b->r_uv[b->corner_r[4 * f + q]];
    }
    KlyVec2 uv = { 0, 0 };
    bool got = false;
    for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
        uint32_t f = b->vf_list[k];
        for (int q = 0; q < 4; ++q)
            if (b->quads[4 * f + q] == v && (!got || !removed[f])) {
                uv = b->r_uv[b->corner_r[4 * f + q]];
                if (!removed[f]) return uv;
                got = true;
            }
    }
    return uv;
}

/* Per vertex of a part with copies (the same place: a vertex split at the
 * body's UV seam on the mirror plane): which side of it its triangles lie
 * (+1 / -1 in x), so each copy takes the body's UV on its side; 0 for the
 * rest. NULL when no vertex has a copy. */
static int8_t *twin_sides(const float *pos, uint32_t nv, const float *idx, uint32_t nidx) {
    int8_t *side = NULL;
    for (uint32_t v = 0; v < nv; ++v)
        for (uint32_t w = v + 1; w < nv; ++w)
            if (pos[3 * v] == pos[3 * w] && pos[3 * v + 1] == pos[3 * w + 1] && pos[3 * v + 2] == pos[3 * w + 2]) {
                if (!side) side = kly_calloc(nv, 1);
                side[v] = side[w] = 1;
            }
    if (!side) return NULL;
    float *dx = kly_calloc(nv, sizeof(float));
    for (uint32_t t = 0; t + 2 < nidx; t += 3) {
        uint32_t i[3] = { (uint32_t)idx[t], (uint32_t)idx[t + 1], (uint32_t)idx[t + 2] };
        float cx = (pos[3 * i[0]] + pos[3 * i[1]] + pos[3 * i[2]]) / 3.0f;
        for (int k = 0; k < 3; ++k) dx[i[k]] += cx - pos[3 * i[k]];
    }
    for (uint32_t v = 0; v < nv; ++v) side[v] = (int8_t)(!side[v] ? 0 : dx[v] > 0 ? 1 : dx[v] < 0 ? -1 : 0);
    kly_free(dx);
    return side;
}

/* The body vertex of a removed face that p equals exactly, or UINT32_MAX. */
static uint32_t follow_vertex(const CharBase *b, const uint8_t *removed, KlyVec3 p) {
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (!removed[f]) continue;
        for (int k = 0; k < 4; ++k) {
            KlyVec3 w = b->v0[b->quads[4 * f + k]];
            if (w.x == p.x && w.y == p.y && w.z == p.z) return b->quads[4 * f + k];
        }
    }
    return UINT32_MAX;
}

/* Body vertex v as a triangle binding at the corner of the first removed
 * face round it: itself, with that face's frame. */
static CharBind corner_bind(const CharBase *b, const uint8_t *removed, uint32_t v) {
    for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
        uint32_t f = b->vf_list[k];
        if (!removed[f]) continue;
        const uint32_t *q = &b->quads[4 * f];
        for (int c = 0; c < 4; ++c)
            if (q[c] == v) return (CharBind){ .kind = BIND_TRIANGLE, .a = v, .b = q[(c + 1) % 4], .c = q[(c + 2) % 4] };
    }
    return (CharBind){ .kind = BIND_VERTEX, .a = v };
}

/* ---- the .kpart ---- */

static int joint_find(const char *name) {
    for (int j = 0; j < J_COUNT; ++j)
        if (!strcmp(char_joint_names[j], name)) return j;
    return -1;
}

static const char *kdl_str_arg(const KlyKdlNode *n, uint32_t i) { return kly_kdl_as_str(kly_kdl_get_arg(n, i), NULL); }

typedef struct Src {
    CharPartFile f;
    char mesh[128];
    char joints[CHAR_PART_BONES_MAX + 8][CHAR_PART_BONE_NAME_MAX];
    uint32_t njoints;
    char pnames[KLY_CHAR_PART_PARAMS][32];
    bool bind_kept; /* bind only to the faces the part keeps */
    bool follow;    /* vertices on the removed faces' vertices follow them */
    uint32_t anchor[3 * PC_ANCHORS], nanchor;
    bool blend;     /* a blend triangle: */
    uint32_t blend_tri[3];
    float blend_from, blend_to; /* distances over the part from its seam: the triangle's weight 0 to 1 */
    char author[KLY_CHAR_WEAR_TEXT_MAX], licence[KLY_CHAR_WEAR_TEXT_MAX]; /* the licence node's ("": none) */
} Src;

/* Each part vertex's distance from the seam (body_of set) along the
 * triangles' edges (Dijkstra, the first lowest vertex on a tie;
 * unreached: 1e30); copies (the same place) are joined, so they get the
 * same distance. */
static float *seam_distance(const CharPartFile *f, const uint32_t *body_of, const float *pos) {
    uint32_t nv = f->nv;
    float *d = kly_alloc(sizeof(float) * nv);
    uint8_t *done = kly_calloc(nv, 1);
    uint32_t *start = kly_calloc(nv + 1, sizeof(uint32_t)), *adj = kly_alloc(sizeof(uint32_t) * 6 * f->ntri);
    for (uint32_t i = 0; i < 3 * f->ntri; ++i) start[f->tri[i] + 1] += 2;
    for (uint32_t v = 0; v < nv; ++v) start[v + 1] += start[v];
    uint32_t *fill = kly_calloc(nv, sizeof(uint32_t));
    for (uint32_t t = 0; t < f->ntri; ++t)
        for (int k = 0; k < 3; ++k) {
            uint32_t a = f->tri[3 * t + k], b = f->tri[3 * t + (k + 1) % 3];
            adj[start[a] + fill[a]++] = b;
            adj[start[b] + fill[b]++] = a;
        }
    for (uint32_t v = 0; v < nv; ++v) d[v] = body_of[v] != UINT32_MAX ? 0.0f : 1e30f;
    /* the vertices with copies */
    uint32_t *cp = kly_alloc(sizeof(uint32_t) * (nv ? nv : 1)), ncp = 0;
    for (uint32_t v = 0; v < nv; ++v)
        for (uint32_t w = 0; w < nv; ++w)
            if (w != v && pos[3 * v] == pos[3 * w] && pos[3 * v + 1] == pos[3 * w + 1] && pos[3 * v + 2] == pos[3 * w + 2]) {
                cp[ncp++] = v;
                break;
            }
    for (;;) {
        uint32_t u = UINT32_MAX;
        for (uint32_t v = 0; v < nv; ++v)
            if (!done[v] && d[v] < 1e30f && (u == UINT32_MAX || d[v] < d[u])) u = v;
        if (u == UINT32_MAX) break;
        done[u] = 1;
        for (uint32_t k = start[u]; k < start[u + 1]; ++k) {
            uint32_t w = adj[k];
            float l = d[u] + kly_v3_dist(kly_v3(pos[3 * u], pos[3 * u + 1], pos[3 * u + 2]), kly_v3(pos[3 * w], pos[3 * w + 1], pos[3 * w + 2]));
            if (l < d[w]) d[w] = l;
        }
        for (uint32_t k = 0; k < ncp; ++k) {
            uint32_t w = cp[k];
            if (w != u && pos[3 * u] == pos[3 * w] && pos[3 * u + 1] == pos[3 * w + 1] && pos[3 * u + 2] == pos[3 * w + 2] && d[u] < d[w]) d[w] = d[u];
        }
    }
    kly_free(cp);
    kly_free(done), kly_free(start), kly_free(adj), kly_free(fill);
    return d;
}

static bool read_kpart(const char *path, const char *dir_id, uint32_t nv, Src *s, PcErr *e) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse_file(&doc, path)) {
        char line[160];
        snprintf(line, sizeof line, "line %u: %s", doc.error_line, doc.error);
        kly_kdl_free(&doc);
        return fail(e, "%s: %s", path, line);
    }
    KlyCharPartDesc *d = &s->f.desc;
    bool ok = true, have_part = false;
    const char *why = NULL;
    for (const KlyKdlNode *n = doc.root.first_child; ok && n; n = n->next) {
        const char *a0 = kdl_str_arg(n, 0);
        if (!strcmp(n->name, "kpart")) {
            if (kly_kdl_as_int(kly_kdl_get_arg(n, 0), 0) != 1) why = "kpart: version 1 expected";
        } else if (!strcmp(n->name, "part")) {
            const char *kind = kly_kdl_as_str(kly_kdl_get_prop(n, "kind"), "replace");
            have_part = true;
            if (!a0 || strcmp(a0, dir_id) || !kly_char_id_valid(a0, KLY_CHAR_PART_ID_MAX)) why = "part: its id must be its directory's name";
            else if (strcmp(kind, "replace") && strcmp(kind, "addon")) why = "part: kind is replace or addon";
            else {
                snprintf(d->id, sizeof d->id, "%s", a0);
                snprintf(d->label, sizeof d->label, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "label"), a0));
                d->kind = (uint8_t)(strcmp(kind, "addon") ? KLY_CHAR_PART_REPLACE : KLY_CHAR_PART_ADDON);
                d->mirror = kly_kdl_as_bool(kly_kdl_get_prop(n, "mirror"), false);
                d->material = kly_kdl_as_bool(kly_kdl_get_prop(n, "material"), false);
            }
        } else if (!strcmp(n->name, "mesh")) {
            if (!a0 || strchr(a0, '/') || strchr(a0, '\\')) why = "mesh: a file beside part.kpart";
            else snprintf(s->mesh, sizeof s->mesh, "%s", a0);
        } else if (!strcmp(n->name, "ring")) {
            if (!a0 || char_ring_find(a0) < 0 || d->ring_count >= KLY_CHAR_PART_RINGS_MAX) why = "ring: an unknown ring";
            else snprintf(d->rings[d->ring_count++], sizeof d->rings[0], "%s", a0);
        } else if (!strcmp(n->name, "color")) {
            /* the default colour of the part's own material (sRGB 0..1) */
            float c[3];
            for (uint32_t k = 0; k < 3; ++k) c[k] = (float)kly_kdl_as_float(kly_kdl_get_arg(n, k), -1);
            if (n->arg_count != 3 || !(c[0] >= 0 && c[0] <= 1 && c[1] >= 0 && c[1] <= 1 && c[2] >= 0 && c[2] <= 1))
                why = "color: three numbers from 0 to 1";
            else d->has_color = 1, d->color = kly_v3(c[0], c[1], c[2]);
        } else if (!strcmp(n->name, "conflict")) {
            if (!a0 || !kly_char_id_valid(a0, KLY_CHAR_WEAR_ID_MAX) || d->conflict_count >= KLY_CHAR_PART_CONFLICTS_MAX)
                why = "conflict: an id";
            else snprintf(d->conflicts[d->conflict_count++], sizeof d->conflicts[0], "%s", a0);
        } else if (!strcmp(n->name, "param")) {
            if (!a0 || strlen(a0) >= sizeof s->pnames[0] || d->param_count >= KLY_CHAR_PART_PARAMS) why = "param: a name";
            else {
                KlyCharPartParam *p = &d->params[d->param_count];
                snprintf(p->name, sizeof p->name, "%s", a0);
                snprintf(s->pnames[d->param_count], sizeof s->pnames[0], "%s", a0);
                p->min = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "min"), 0);
                p->max = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "max"), 1);
                p->def = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "default"), p->min);
                if (!(p->min < p->max) || !(p->def >= p->min && p->def <= p->max)) why = "param: min < max, the default within";
                d->param_count++;
            }
        } else if (!strcmp(n->name, "licence") || !strcmp(n->name, "license")) {
            /* the part's licence and author, for a game's credits (not in the file) */
            const char *au = kly_kdl_as_str(kly_kdl_get_prop(n, "author"), "");
            if (!a0 || !a0[0] || strlen(a0) >= sizeof s->licence || strlen(au) >= sizeof s->author)
                why = "licence: a licence name (and author=), each under 128 bytes";
            else snprintf(s->licence, sizeof s->licence, "%s", a0), snprintf(s->author, sizeof s->author, "%s", au);
        } else if (!strcmp(n->name, "follow")) {
            s->follow = kly_kdl_as_bool(kly_kdl_get_arg(n, 0), false);
        } else if (!strcmp(n->name, "bind")) {
            if (!a0 || (strcmp(a0, "any") && strcmp(a0, "kept"))) why = "bind: any or kept";
            else s->bind_kept = !strcmp(a0, "kept");
        } else if (!strcmp(n->name, "anchor")) {
            if (n->arg_count != 3 || s->nanchor >= PC_ANCHORS) why = "anchor: three body vertices";
            for (uint32_t k = 0; k < 3 && !why; ++k) {
                int64_t v = kly_kdl_as_int(kly_kdl_get_arg(n, k), -1);
                if (v < 0 || v >= (int64_t)nv) why = "anchor: three body vertices";
                else s->anchor[3 * s->nanchor + k] = (uint32_t)v;
            }
            if (!why) s->nanchor++;
        } else if (!strcmp(n->name, "blend")) {
            if (n->arg_count != 3 || s->blend || !kly_kdl_get_prop(n, "from") || !kly_kdl_get_prop(n, "to"))
                why = "blend: three body vertices, from and to";
            for (uint32_t k = 0; k < 3 && !why; ++k) {
                int64_t v = kly_kdl_as_int(kly_kdl_get_arg(n, k), -1);
                if (v < 0 || v >= (int64_t)nv) why = "blend: three body vertices, from and to";
                else s->blend_tri[k] = (uint32_t)v;
            }
            s->blend_from = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "from"), 0);
            s->blend_to = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "to"), 0);
            if (!why && !(s->blend_from >= 0 && s->blend_to > s->blend_from + 1e-4f)) why = "blend: 0 <= from < to";
            if (!why) s->blend = true;
        } else if (!strcmp(n->name, "joints")) {
            for (uint32_t i = 0; i < n->arg_count && !why; ++i) {
                const char *j = kdl_str_arg(n, i);
                if (!j || strlen(j) >= CHAR_PART_BONE_NAME_MAX || s->njoints >= KLY_ARRAY_COUNT(s->joints)) why = "joints: names";
                else snprintf(s->joints[s->njoints++], CHAR_PART_BONE_NAME_MAX, "%s", j);
            }
        } else if (!strcmp(n->name, "bone")) {
            const char *par = kly_kdl_as_str(kly_kdl_get_prop(n, "parent"), NULL);
            int64_t chain = kly_kdl_as_int(kly_kdl_get_prop(n, "chain"), CHAR_PART_NO_CHAIN);
            if (!a0 || strlen(a0) >= CHAR_PART_BONE_NAME_MAX || joint_find(a0) >= 0 || s->f.nbone >= CHAR_PART_BONES_MAX || !par)
                why = "bone: a new name and a parent";
            else {
                if (!s->f.bone) s->f.bone = kly_calloc(CHAR_PART_BONES_MAX, sizeof(CharPartBone));
                CharPartBone *bn = &s->f.bone[s->f.nbone];
                snprintf(bn->name, sizeof bn->name, "%s", a0);
                bn->chain = (uint8_t)(chain >= 0 && chain < CHAR_PART_NO_CHAIN ? chain : CHAR_PART_NO_CHAIN);
                bn->parent = joint_find(par);
                for (uint32_t k = 0; bn->parent < 0 && k < s->f.nbone; ++k)
                    if (!strcmp(s->f.bone[k].name, par)) bn->parent = J_COUNT + (int32_t)k;
                if (bn->parent < 0) why = "bone: its parent is a joint or an earlier bone";
                s->f.nbone++;
            }
        } else if (!strcmp(n->name, "override")) {
            int j = a0 ? joint_find(a0) : -1;
            if (j < 0 || s->f.njovr >= CHAR_PART_JOVR_MAX) why = "override: a standard joint";
            else {
                if (!s->f.jovr) s->f.jovr = kly_calloc(CHAR_PART_JOVR_MAX, sizeof(CharPartJovr));
                s->f.jovr[s->f.njovr++].joint = (uint16_t)j;
            }
        } else
            why = "unknown node";
        if (why) {
            char line[200];
            snprintf(line, sizeof line, "line %u: %s: %s", n->line, n->name, why);
            ok = fail(e, "%s: %s", path, line);
        }
    }
    kly_kdl_free(&doc);
    if (ok && (!have_part || !s->mesh[0])) ok = fail(e, "%s: %s", path, "a part node and a mesh node are needed");
    if (ok && s->blend && (s->nanchor || d->kind != KLY_CHAR_PART_REPLACE))
        ok = fail(e, "%s: %s", path, "blend is for a replace part without anchors (near the seam it binds to the body's faces)");
    if (ok && d->kind == KLY_CHAR_PART_REPLACE && !d->ring_count) ok = fail(e, "%s: %s", path, "a replace part names its rings");
    return ok;
}

/* ---- compiling ---- */

/* Each listed ring's loop edge (a, b), as the ring's far face runs it,
 * must be run the same way by exactly one part triangle; every other edge
 * of the part by two, opposite ways (copies of a vertex, the same place,
 * as one: pos). */
static bool check_closed(const CharBase *b, const CharPartFile *f, const uint8_t *removed, const uint32_t *body_of, const float *pos,
                         PcErr *e) {
    uint32_t *first = kly_alloc(sizeof(uint32_t) * (f->nv ? f->nv : 1));
    for (uint32_t v = 0; v < f->nv; ++v) {
        first[v] = v;
        for (uint32_t w = 0; w < v; ++w)
            if (pos[3 * v] == pos[3 * w] && pos[3 * v + 1] == pos[3 * w + 1] && pos[3 * v + 2] == pos[3 * w + 2]) {
                first[v] = w;
                break;
            }
    }
    KlyVec(uint64_t) ed = { 0 };
    for (uint32_t t = 0; t < f->ntri; ++t)
        for (int k = 0; k < 3; ++k) {
            uint32_t x = f->tri[3 * t + k], y = f->tri[3 * t + (k + 1) % 3];
            /* seam vertices by their body vertex, so a ring edge is one key */
            uint64_t kx = body_of[x] != UINT32_MAX ? (uint64_t)body_of[x] | 1ull << 63 : first[x];
            uint64_t ky = body_of[y] != UINT32_MAX ? (uint64_t)body_of[y] | 1ull << 63 : first[y];
            kly_vec_push(&ed, kx);
            kly_vec_push(&ed, ky);
        }
    /* the far faces' edges that the kept faces share: the seam, run as the
     * far faces run them */
    for (uint32_t r = 0; r < f->desc.ring_count; ++r) {
        const CharRing *rg = &b->rings[char_ring_find(f->desc.rings[r])];
        for (uint32_t i = 0; i < rg->far.len; ++i) {
            const uint32_t *q = &b->quads[4 * rg->far.data[i]];
            for (int k = 0; k < 4; ++k) {
                uint32_t x = q[k], y = q[(k + 1) % 4];
                bool kept_side = false;
                for (uint32_t m = b->vf_start[x]; m < b->vf_start[x + 1] && !kept_side; ++m) {
                    uint32_t g = b->vf_list[m];
                    if (removed[g]) continue;
                    for (int c = 0; c < 4; ++c)
                        if (b->quads[4 * g + c] == y && b->quads[4 * g + (c + 1) % 4] == x) kept_side = true;
                }
                if (!kept_side) continue;
                /* the part must run x -> y once: count it as the reverse */
                kly_vec_push(&ed, (uint64_t)y | 1ull << 63);
                kly_vec_push(&ed, (uint64_t)x | 1ull << 63);
            }
        }
    }
    /* each directed edge must meet its reverse exactly once */
    uint32_t n = ed.len / 2, bad = 0;
    uint64_t *key = kly_alloc(sizeof(uint64_t) * 2 * (n ? n : 1));
    for (uint32_t i = 0; i < n; ++i) key[2 * i] = ed.data[2 * i], key[2 * i + 1] = ed.data[2 * i + 1];
    for (uint32_t i = 0; i < n && bad < 1000; ++i) {
        uint32_t fwd = 0, rev = 0;
        for (uint32_t j = 0; j < n; ++j) {
            fwd += key[2 * j] == key[2 * i] && key[2 * j + 1] == key[2 * i + 1];
            rev += key[2 * j] == key[2 * i + 1] && key[2 * j + 1] == key[2 * i];
        }
        bad += fwd != 1 || rev != 1;
    }
    kly_free(key);
    kly_free(first);
    kly_vec_free(&ed);
    if (bad) {
        char c[32];
        snprintf(c, sizeof c, "%u", bad);
        return fail(e, "%s: %s edges are open, doubled or wound against the seam", f->desc.id, c);
    }
    return true;
}

static bool compile_part(const CharBase *b, const Body *body, const char *dir, const char *dir_id, KlyStrBuf *out,
                         PartSourceInfo *info, PcErr *e) {
    Src s;
    memset(&s, 0, sizeof s);
    CharPartFile *f = &s.f;
    KlyStrBuf p = { 0 };
    kly_path_join(&p, dir, "part.kpart");
    bool ok = read_kpart(kly_sb_cstr(&p), dir_id, b->nv, &s, e);
    if (ok && info) {
        snprintf(info->id, sizeof info->id, "%s", f->desc.id);
        snprintf(info->label, sizeof info->label, "%s", f->desc.label);
        snprintf(info->author, sizeof info->author, "%s", s.author);
        snprintf(info->licence, sizeof info->licence, "%s", s.licence);
    }
    f->desc.core_hash = b->hash;
    size_t gn = 0;
    uint8_t *gd = NULL;
    Glb g;
    bool have_glb = false;
    if (ok) {
        kly_sb_clear(&p);
        kly_path_join(&p, dir, s.mesh);
        gd = (uint8_t *)kly_fs_read(kly_sb_cstr(&p), &gn);
        have_glb = gd && glb_open(&g, gd, gn);
        if (!have_glb) ok = fail(e, "%s: %s", kly_sb_cstr(&p), "not a glTF binary");
    }
    int8_t *tside = NULL;
    float *pos = NULL, *uv = NULL, *jn = NULL, *wt = NULL, *idx = NULL, *pts = NULL, *bix = NULL, *fpos = NULL, *fbix = NULL;
    float *tg[KLY_CHAR_PART_PARAMS] = { 0 };
    int tg_param[KLY_CHAR_PART_PARAMS];
    uint32_t nv = 0, nidx = 0, npts = 0, ntg = 0, nfit = 0;
    uint8_t *removed = kly_calloc(b->nf, 1);
    uint32_t *body_of = NULL, *follow_of = NULL;
    const MhJson *own = NULL;
    if (ok) {
        const MhJson *mesh = NULL, *prim = glb_prim(&g, "part", &mesh), *at = mh_json_get(prim, "attributes");
        own = mh_json_get(mh_json_get(mesh, "extras"), "ownFrom");
        uint32_t ai, mode = 4, c2;
        if (mh_json_get(prim, "mode")) js_u32(mh_json_get(prim, "mode"), &mode);
        if (!prim || mode != 4 || !js_u32(mh_json_get(at, "POSITION"), &ai) || !(pos = glb_accessor(&g, ai, 3, &nv)) || !nv)
            ok = fail(e, "%s: %s", dir_id, "the glb has no triangle mesh named \"part\" with positions");
        if (ok && js_u32(mh_json_get(prim, "indices"), &ai) && !(idx = glb_accessor(&g, ai, 1, &nidx)))
            ok = fail(e, "%s: %s", dir_id, "bad indices");
        if (ok && (!idx || nidx % 3 || !nidx)) ok = fail(e, "%s: %s", dir_id, "the mesh needs indexed triangles");
        if (ok && js_u32(mh_json_get(at, "TEXCOORD_0"), &ai) && (!(uv = glb_accessor(&g, ai, 2, &c2)) || c2 != nv))
            ok = fail(e, "%s: %s", dir_id, "bad TEXCOORD_0");
        if (ok && js_u32(mh_json_get(at, "_BODY"), &ai) && (!(bix = glb_accessor(&g, ai, 1, &c2)) || c2 != nv))
            ok = fail(e, "%s: %s", dir_id, "bad _BODY");
        for (uint32_t v = 0; ok && bix && v < nv; ++v)
            if (!(bix[v] >= 0 && bix[v] <= (float)b->nv)) ok = fail(e, "%s: %s", dir_id, "a _BODY index is out of range");
        if (ok && js_u32(mh_json_get(at, "JOINTS_0"), &ai)) {
            if (!(jn = glb_accessor(&g, ai, 4, &c2)) || c2 != nv || !js_u32(mh_json_get(at, "WEIGHTS_0"), &ai) ||
                !(wt = glb_accessor(&g, ai, 4, &c2)) || c2 != nv)
                ok = fail(e, "%s: %s", dir_id, "JOINTS_0 needs WEIGHTS_0, one per vertex");
        }
        /* morph targets: one per parameter, by name */
        const MhJson *targets = mh_json_get(prim, "targets");
        const MhJson *names = mh_json_get(mh_json_get(mesh, "extras"), "targetNames");
        for (uint32_t t = 0; ok && targets && targets->kind == MJ_ARR && t < targets->n; ++t) {
            const MhJson *nm = js_at(names, t);
            int par = -1;
            for (uint32_t k = 0; nm && nm->kind == MJ_STR && k < f->desc.param_count; ++k)
                if (!strcmp(s.pnames[k], nm->str)) par = (int)k;
            for (uint32_t k = 0; k < ntg; ++k)
                if (tg_param[k] == par) par = -1;
            if (par < 0 || ntg >= KLY_CHAR_PART_PARAMS) ok = fail(e, "%s: %s", dir_id, "a morph target isn't named after a parameter (or twice)");
            else if (!js_u32(mh_json_get(&targets->items[t], "POSITION"), &ai) || !(tg[ntg] = glb_accessor(&g, ai, 3, &c2)) || c2 != nv)
                ok = fail(e, "%s: %s", dir_id, "a morph target needs positions");
            else tg_param[ntg++] = par;
        }
        const MhJson *bprim = glb_prim(&g, "bones", NULL);
        uint32_t want_pts = 2 * (f->nbone + f->njovr);
        if (ok && bprim && js_u32(mh_json_get(mh_json_get(bprim, "attributes"), "POSITION"), &ai)) pts = glb_accessor(&g, ai, 3, &npts);
        if (ok && npts != want_pts) ok = fail(e, "%s: %s", dir_id, "the \"bones\" points must be each bone's and override's head and tail");
        /* the "fit" points: body vertices (_BODY) where the source had them */
        const MhJson *fprim = glb_prim(&g, "fit", NULL), *fat = mh_json_get(fprim, "attributes");
        if (ok && fprim &&
            (!js_u32(mh_json_get(fat, "POSITION"), &ai) || !(fpos = glb_accessor(&g, ai, 3, &nfit)) || !js_u32(mh_json_get(fat, "_BODY"), &ai) ||
             !(fbix = glb_accessor(&g, ai, 1, &c2)) || c2 != nfit))
            ok = fail(e, "%s: %s", dir_id, "the \"fit\" points need POSITION and _BODY");
        for (uint32_t i = 0; ok && i < nfit; ++i)
            if (!(fbix[i] >= 1 && fbix[i] <= (float)b->nv) || !(fpos[3 * i] == fpos[3 * i] && fpos[3 * i + 1] == fpos[3 * i + 1] && fpos[3 * i + 2] == fpos[3 * i + 2]))
                ok = fail(e, "%s: %s", dir_id, "a fit point's _BODY is out of range");
    }
    if (ok) {
        for (uint32_t i = 0; i < 3 * nv; ++i)
            if (!(pos[i] == pos[i]) || fabsf(pos[i]) > 10.0f) ok = fail(e, "%s: %s", dir_id, "a position isn't finite");
        for (uint32_t i = 0; ok && i < nidx; ++i)
            if (idx[i] >= (float)nv) ok = fail(e, "%s: %s", dir_id, "an index is out of range");
    }
    /* the removed faces, the seam's vertices */
    if (ok && f->desc.kind == KLY_CHAR_PART_REPLACE)
        for (uint32_t r = 0; r < f->desc.ring_count; ++r) {
            const CharRing *rg = &b->rings[char_ring_find(f->desc.rings[r])];
            if (!rg->loop.len) ok = fail(e, "%s: ring %s isn't in the base", dir_id, f->desc.rings[r]);
            for (uint32_t k = 0; k < rg->far.len; ++k) removed[rg->far.data[k]] = 1;
        }
    /* _BODY: the part fitted onto the base (moved and uniformly scaled)
     * by its vertices that name a body vertex, and the "fit" points */
    double fit_scale = 1.0; /* (the fit's scale: blend's distances are the source's) */
    if (ok && (bix || nfit)) {
        uint32_t m = 0;
        for (uint32_t v = 0; bix && v < nv; ++v) m += bix[v] >= 1;
        float *fq = kly_alloc(sizeof(float) * 3 * (m + nfit + 1));
        uint32_t *fb = kly_alloc(sizeof(uint32_t) * (m + nfit + 1));
        m = 0;
        for (uint32_t v = 0; bix && v < nv; ++v)
            if (bix[v] >= 1) memcpy(&fq[3 * m], &pos[3 * v], 3 * sizeof(float)), fb[m++] = (uint32_t)bix[v] - 1;
        for (uint32_t i = 0; i < nfit; ++i)
            if (fbix[i] >= 1) memcpy(&fq[3 * m], &fpos[3 * i], 3 * sizeof(float)), fb[m++] = (uint32_t)fbix[i] - 1;
        double qm[3] = { 0 }, pm[3] = { 0 }, sqp = 0, sqq = 0;
        for (uint32_t i = 0; i < m; ++i) {
            KlyVec3 w = b->v0[fb[i]];
            qm[0] += fq[3 * i], qm[1] += fq[3 * i + 1], qm[2] += fq[3 * i + 2];
            pm[0] += w.x, pm[1] += w.y, pm[2] += w.z;
        }
        if (m < 3) ok = fail(e, "%s: %s", dir_id, "_BODY names fewer than three body vertices");
        for (int k = 0; ok && k < 3; ++k) qm[k] /= m, pm[k] /= m;
        for (uint32_t i = 0; ok && i < m; ++i) {
            KlyVec3 w = b->v0[fb[i]];
            double dq[3] = { fq[3 * i] - qm[0], fq[3 * i + 1] - qm[1], fq[3 * i + 2] - qm[2] };
            double dp[3] = { w.x - pm[0], w.y - pm[1], w.z - pm[2] };
            for (int k = 0; k < 3; ++k) sqp += dq[k] * dp[k], sqq += dq[k] * dq[k];
        }
        double sc = ok && sqq > 0 ? sqp / sqq : 0;
        fit_scale = sc;
        if (ok && !(sc > 0.5 && sc < 2.0)) ok = fail(e, "%s: %s", dir_id, "_BODY: the part doesn't fit the base (regenerate it with tools/blender/parts)");
        float worst = 0;
        for (uint32_t i = 0; ok && i < m; ++i) {
            KlyVec3 q = kly_v3((float)(pm[0] + sc * (fq[3 * i] - qm[0])), (float)(pm[1] + sc * (fq[3 * i + 1] - qm[1])),
                               (float)(pm[2] + sc * (fq[3 * i + 2] - qm[2])));
            worst = fmaxf(worst, kly_v3_dist(q, b->v0[fb[i]]));
        }
        for (uint32_t i = 0; ok && i < 3 * nv; ++i) pos[i] = (float)(pm[i % 3] + sc * (pos[i] - qm[i % 3]));
        /* (a _BODY vertex lands on its body vertex exactly: within the fit's
         * tolerance it is that vertex) */
        for (uint32_t v = 0; ok && bix && v < nv; ++v)
            if (bix[v] >= 1) memcpy(&pos[3 * v], &b->v0[(uint32_t)bix[v] - 1], 3 * sizeof(float));
        for (uint32_t i = 0; ok && i < 3 * npts; ++i) pts[i] = (float)(pm[i % 3] + sc * (pts[i] - qm[i % 3]));
        for (uint32_t t = 0; ok && t < ntg; ++t)
            for (uint32_t i = 0; i < 3 * nv; ++i) tg[t][i] = (float)(sc * tg[t][i]);
        if (ok && worst > PC_FIT_MAX) {
            char line[96];
            snprintf(line, sizeof line, "%.2f mm", (double)worst * 1e3);
            ok = fail(e, "%s: it is off the base by %s after the fit: the base's shape changed there (regenerate it with tools/blender/parts)",
                      dir_id, line);
        }
        kly_free(fq);
        kly_free(fb);
    }
    /* (with blend, near the seam a vertex binds to the nearest of the faces
     * the part removes, the region it rises from, or with bind "kept" of
     * those it keeps, the body round it) */
    uint8_t *kept = kly_alloc(b->nf);
    for (uint32_t k = 0; k < b->nf; ++k) kept[k] = !removed[k];
    BindTo to = { body, s.bind_kept ? removed : s.blend ? kept : NULL, s.anchor, s.nanchor };
    for (uint32_t k = 0; ok && k < s.nanchor; ++k) {
        const uint32_t *t = &s.anchor[3 * k];
        KlyVec3 cr = kly_v3_cross(kly_v3_sub(b->v0[t[1]], b->v0[t[0]]), kly_v3_sub(b->v0[t[2]], b->v0[t[0]]));
        if (!(kly_v3_len(cr) > 1e-6f)) ok = fail(e, "%s: %s", dir_id, "an anchor triangle is degenerate");
    }
    if (ok && s.blend) {
        const uint32_t *t = s.blend_tri;
        KlyVec3 cr = kly_v3_cross(kly_v3_sub(b->v0[t[1]], b->v0[t[0]]), kly_v3_sub(b->v0[t[2]], b->v0[t[0]]));
        if (!(kly_v3_len(cr) > 1e-6f)) ok = fail(e, "%s: %s", dir_id, "the blend triangle is degenerate");
    }
    if (ok) {
        f->nv = nv;
        f->bind = kly_calloc(nv, sizeof(CharBind));
        f->uv = kly_calloc(nv, sizeof(KlyVec2));
        body_of = kly_alloc(sizeof(uint32_t) * nv);
        follow_of = kly_alloc(sizeof(uint32_t) * nv);
        tside = twin_sides(pos, nv, idx, nidx);
        uint32_t snapped = 0, seams = 0, followed = 0, fv;
        float snap_most = 0;
        for (uint32_t v = 0; v < nv; ++v) {
            KlyVec3 q = kly_v3(pos[3 * v], pos[3 * v + 1], pos[3 * v + 2]);
            body_of[v] = follow_of[v] = UINT32_MAX;
            float near = PC_SEAM_SNAP;
            uint32_t near_v = UINT32_MAX, named = bix && bix[v] >= 1 ? (uint32_t)bix[v] - 1 : UINT32_MAX;
            /* _BODY: by index (a ring loop's vertex, else a followed one) */
            for (uint32_t r = 0; named != UINT32_MAX && f->desc.kind == KLY_CHAR_PART_REPLACE && r < f->desc.ring_count; ++r) {
                const CharRing *rg = &b->rings[char_ring_find(f->desc.rings[r])];
                for (uint32_t k = 0; k < rg->loop.len && body_of[v] == UINT32_MAX; ++k)
                    if (rg->loop.data[k] == named) body_of[v] = named;
            }
            if (named != UINT32_MAX && body_of[v] == UINT32_MAX && !(s.follow && follow_vertex(b, removed, b->v0[named]) == named))
                ok = fail(e, "%s: %s", dir_id, "a _BODY vertex is neither on a ring's loop nor followed on a removed face");
            for (uint32_t r = 0; !bix && f->desc.kind == KLY_CHAR_PART_REPLACE && r < f->desc.ring_count && body_of[v] == UINT32_MAX; ++r) {
                const CharRing *rg = &b->rings[char_ring_find(f->desc.rings[r])];
                for (uint32_t k = 0; k < rg->loop.len; ++k) {
                    KlyVec3 w = b->v0[rg->loop.data[k]];
                    if (w.x == q.x && w.y == q.y && w.z == q.z) {
                        body_of[v] = rg->loop.data[k];
                        break;
                    }
                    float d = kly_v3_dist(w, q);
                    if (d < near) near = d, near_v = rg->loop.data[k];
                }
            }
            if (body_of[v] == UINT32_MAX && near_v != UINT32_MAX) {
                body_of[v] = near_v;
                snapped++;
                snap_most = fmaxf(snap_most, near);
            }
            if (body_of[v] != UINT32_MAX) {
                f->bind[v] = (CharBind){ .kind = BIND_VERTEX, .a = body_of[v] };
                f->uv[v] = alias_uv_side(b, removed, body_of[v], tside ? tside[v] : 0);
                /* (a copy at the body's UV seam counts once) */
                bool again = false;
                for (uint32_t w = 0; tside && tside[v] && w < v && !again; ++w) again = body_of[w] == body_of[v];
                seams += !again;
            } else if (s.follow && (fv = named != UINT32_MAX ? named : bix ? UINT32_MAX : follow_vertex(b, removed, q)) != UINT32_MAX) {
                /* on a vertex of the removed faces: bound to a removed face
                 * round it at that corner, offset zero, so it is the body's
                 * own surface there on every body */
                f->bind[v] = corner_bind(b, removed, fv);
                follow_of[v] = fv;
                f->uv[v] = uv ? (KlyVec2){ uv[2 * v], uv[2 * v + 1] } : alias_uv_side(b, removed, fv, tside ? tside[v] : 0);
                followed++;
            } else {
                KlyVec2 buv;
                f->bind[v] = bind_nearest(&to, q, &buv);
                if (!uv && tside && tside[v]) bind_nearest_side(&to, q, &buv, tside[v]);
                f->uv[v] = uv ? (KlyVec2){ uv[2 * v], uv[2 * v + 1] } : buv;
                if (fabsf(f->bind[v].off.x) > 1.0f || fabsf(f->bind[v].off.y) > 1.0f || fabsf(f->bind[v].off.z) > 1.0f)
                    ok = fail(e, "%s: %s", dir_id, "a vertex is more than a metre from the body");
            }
        }
        if (s.follow && !followed) ok = fail(e, "%s: %s", dir_id, "follow is on but no vertex is on a removed face's vertex");
        if (snapped)
            kly_log_warn("character part %s: %u seam vertices are up to %.3f mm off the base's ring (a stale source: "
                         "regenerate it with tools/blender/parts)",
                         dir_id, snapped, (double)snap_most * 1e3);
        uint32_t loop_n = 0;
        for (uint32_t r = 0; f->desc.kind == KLY_CHAR_PART_REPLACE && r < f->desc.ring_count; ++r)
            loop_n += b->rings[char_ring_find(f->desc.rings[r])].loop.len;
        if (ok && seams != loop_n) ok = fail(e, "%s: %s", dir_id, "the seam vertices must be the rings' loop vertices, each once (or twice, split at the UV seam)");
    }
    if (ok) {
        f->ntri = nidx / 3;
        /* (extras.ownFrom: the triangles from there on in the part's own colour) */
        uint32_t of = 0;
        if (own && (!js_u32(own, &of) || of == 0 || of >= f->ntri)) ok = fail(e, "%s: %s", dir_id, "extras.ownFrom: a triangle index above 0");
        else if (own) f->own_n = f->ntri - of;
        f->tri = kly_alloc(sizeof(uint32_t) * nidx);
        for (uint32_t i = 0; i < nidx; ++i) f->tri[i] = (uint32_t)idx[i];
        if (ok) ok = check_closed(b, f, removed, body_of, pos, e);
    }
    /* blend: by the distance over the part from its seam, from the body's
     * nearest face toward the blend triangle (smoothstep from from to to),
     * wholly on it beyond */
    if (ok && s.blend) {
        float *dist = seam_distance(f, body_of, pos);
        uint32_t blended = 0;
        /* (without UVs of its own, a vertex blending to the triangle takes,
         * as much, the UV of the skin round the triangle: the faces it
         * removes within half again the triangle's reach of its centre, so
         * a part reaching past the body's shape there, a hoof below an
         * ankle, doesn't read the skin it happens to come near) */
        const uint32_t *bt = s.blend_tri;
        KlyVec3 bc = kly_v3_scale(kly_v3_add(kly_v3_add(b->v0[bt[0]], b->v0[bt[1]]), b->v0[bt[2]]), 1.0f / 3.0f);
        float br = 0;
        for (int k = 0; k < 3; ++k) br = fmaxf(br, kly_v3_dist(bc, b->v0[bt[k]]));
        br *= 1.5f;
        for (uint32_t v = 0; v < nv; ++v) {
            if (body_of[v] != UINT32_MAX || follow_of[v] != UINT32_MAX || dist[v] / fit_scale <= s.blend_from) continue;
            float t = (float)(dist[v] / fit_scale - s.blend_from) / (s.blend_to - s.blend_from);
            KlyVec3 q = kly_v3(pos[3 * v], pos[3 * v + 1], pos[3 * v + 2]);
            KlyVec2 ru;
            if (!uv && region_uv(&to, bc, br, q, tside ? tside[v] : 0, &ru)) {
                float w = t >= 1.0f ? 1.0f : t * t * (3.0f - 2.0f * t);
                f->uv[v] = (KlyVec2){ f->uv[v].x + (ru.x - f->uv[v].x) * w, f->uv[v].y + (ru.y - f->uv[v].y) * w };
            }
            if (t >= 1.0f) {
                f->bind[v] = bind_on(b, s.blend_tri, q);
                continue;
            }
            if (!f->blend) f->bind2 = kly_calloc(nv, sizeof(CharBind)), f->blend = kly_calloc(nv, sizeof(float));
            f->bind2[v] = bind_on(b, s.blend_tri, q);
            f->blend[v] = t * t * (3.0f - 2.0f * t);
            if (!(f->blend[v] > 0 && f->blend[v] < 1)) f->blend[v] = 0;
            else blended++;
        }
        kly_free(dist);
        if (!blended) ok = fail(e, "%s: %s", dir_id, "blend is set but no vertex is between its from and to");
    }
    /* the skin: the joints list names JOINTS_0's indices */
    if (ok && jn) {
        int32_t jmap[KLY_ARRAY_COUNT(s.joints)];
        for (uint32_t i = 0; i < s.njoints; ++i) {
            jmap[i] = joint_find(s.joints[i]);
            for (uint32_t k = 0; jmap[i] < 0 && k < f->nbone; ++k)
                if (!strcmp(f->bone[k].name, s.joints[i])) jmap[i] = J_COUNT + (int32_t)k;
            if (jmap[i] < 0) ok = fail(e, "%s: joint %s is neither a standard joint nor a bone", dir_id, s.joints[i]);
        }
        f->skin = kly_calloc(nv, sizeof(CharSkinW));
        for (uint32_t v = 0; ok && v < nv; ++v) {
            /* the four weights, heaviest first (the earlier on a tie), normalised */
            uint32_t ord[4] = { 0, 1, 2, 3 };
            for (int i = 1; i < 4; ++i)
                for (int k = i; k > 0 && wt[4 * v + ord[k]] > wt[4 * v + ord[k - 1]]; --k) {
                    uint32_t t = ord[k];
                    ord[k] = ord[k - 1], ord[k - 1] = t;
                }
            float sum = 0;
            for (int k = 0; k < 4; ++k) sum += fmaxf(wt[4 * v + ord[k]], 0);
            if (!(sum > 0)) {
                ok = fail(e, "%s: %s", dir_id, "a vertex has no skin weight");
                break;
            }
            for (int k = 0; k < 4; ++k) {
                uint32_t ji = (uint32_t)jn[4 * v + ord[k]];
                float w = fmaxf(wt[4 * v + ord[k]], 0) / sum;
                if (w > 0 && ji >= s.njoints) {
                    ok = fail(e, "%s: %s", dir_id, "JOINTS_0 is beyond the joints list");
                    break;
                }
                f->skin[v].j[k] = (uint16_t)(w > 0 ? jmap[ji] : 0);
                f->skin[v].w[k] = w;
            }
            /* (a followed vertex has the body's skin, as a seam alias does,
             * so it stays on the body in every pose) */
            for (int k = 0; follow_of[v] != UINT32_MAX && k < 4; ++k)
                f->skin[v].j[k] = b->sj[follow_of[v]][k], f->skin[v].w[k] = b->sw[follow_of[v]][k];
        }
    }
    /* bones and joint overrides: their ends bound (with blend, to the
     * blend triangle) */
    for (uint32_t i = 0; ok && i < 2 * (f->nbone + f->njovr); ++i) {
        KlyVec3 q = kly_v3(pts[3 * i], pts[3 * i + 1], pts[3 * i + 2]);
        CharBind bd = s.blend ? bind_on(b, s.blend_tri, q) : bind_nearest(&to, q, NULL);
        CharBind *dst = i < 2 * f->nbone ? (i & 1 ? &f->bone[i / 2].tail : &f->bone[i / 2].head)
                                         : (i & 1 ? &f->jovr[i / 2 - f->nbone].tail : &f->jovr[i / 2 - f->nbone].head);
        *dst = bd;
    }
    /* targets, in the parameters' order: the moved vertices' deltas in
     * their frames */
    if (ok && ntg) {
        f->tgt = kly_calloc(ntg, sizeof(CharPartTarget));
        for (uint32_t pi = 0; ok && pi < f->desc.param_count; ++pi)
            for (uint32_t t = 0; ok && t < ntg; ++t) {
                if (tg_param[t] != (int)pi) continue;
                CharPartTarget *o = &f->tgt[f->ntgt++];
                o->param = (uint8_t)pi;
                o->idx = kly_alloc(sizeof(uint32_t) * nv);
                o->d = kly_alloc(sizeof(KlyVec3) * nv);
                for (uint32_t v = 0; v < nv; ++v) {
                    KlyVec3 d = kly_v3(tg[t][3 * v], tg[t][3 * v + 1], tg[t][3 * v + 2]);
                    if (d.x == 0 && d.y == 0 && d.z == 0) continue;
                    if (f->bind[v].kind != BIND_TRIANGLE || (f->blend && f->blend[v] > 0)) {
                        ok = fail(e, "%s: parameter %s moves a seam or blended vertex", dir_id, s.pnames[pi]);
                        break;
                    }
                    o->idx[o->n] = v;
                    o->d[o->n++] = to_frame(b->v0, &f->bind[v], d);
                }
            }
    }
    if (ok) {
        size_t at = out->len;
        char_part_write(f, out);
        const char *why = NULL;
        CharPartFile *back = char_part_load(out->data + at, out->len - at, b->hash, b->nv, &why);
        if (!back) ok = fail(e, "%s: the compiled file doesn't load: %s", dir_id, why ? why : "?");
        char_part_free(back);
    }
    kly_free(pos), kly_free(bix), kly_free(fpos), kly_free(fbix), kly_free(uv), kly_free(jn), kly_free(wt), kly_free(idx), kly_free(pts);
    for (uint32_t t = 0; t < KLY_CHAR_PART_PARAMS; ++t) kly_free(tg[t]);
    kly_free(removed);
    kly_free(kept);
    kly_free(body_of);
    kly_free(tside);
    kly_free(follow_of);
    if (have_glb) mh_json_free(&g.js);
    kly_free(gd);
    kly_sb_free(&p);
    kly_free(f->bind), kly_free(f->bind2), kly_free(f->blend), kly_free(f->uv), kly_free(f->tri), kly_free(f->skin), kly_free(f->bone), kly_free(f->jovr);
    for (uint32_t t = 0; t < f->ntgt; ++t) kly_free(f->tgt[t].idx), kly_free(f->tgt[t].d);
    kly_free(f->tgt);
    return ok;
}

bool part_compile(const CharBase *b, const char *dir, KlyStrBuf *out, char *err, size_t errn) {
    return part_compile_ex(b, dir, out, NULL, err, errn);
}

bool part_compile_ex(const CharBase *b, const char *dir, KlyStrBuf *out, PartSourceInfo *info, char *err, size_t errn) {
    PcErr e = { err, errn };
    if (errn) err[0] = 0;
    if (info) memset(info, 0, sizeof *info);
    /* (a trailing separator names the same folder) */
    char trimmed[1024];
    snprintf(trimmed, sizeof trimmed, "%s", dir);
    for (size_t n = strlen(trimmed); n > 1 && (trimmed[n - 1] == '/' || trimmed[n - 1] == '\\'); --n) trimmed[n - 1] = 0;
    dir = trimmed;
    KlyStr name = kly_path_filename(kly_str(dir));
    char id[KLY_CHAR_PART_ID_MAX];
    snprintf(id, sizeof id, "%.*s", (int)(name.len < sizeof id ? name.len : sizeof id - 1), name.ptr);
    Body body;
    body_init(&body, b);
    bool ok = compile_part(b, &body, dir, id, out, info, &e);
    body_free(&body);
    return ok;
}

int32_t part_compile_dir(const CharBase *b, const char *src, const char *out_dir, char *err, size_t errn) {
    PcErr e = { err, errn };
    if (errn) err[0] = 0;
    KlyPathList names = { 0 };
    if (!kly_fs_list(src, &names)) return 0; /* none */
    Body body;
    body_init(&body, b);
    int32_t count = 0;
    bool ok = kly_fs_mkdirs(out_dir) || fail(&e, "cannot create %s%s", out_dir, "");
    KlyStrBuf dir = { 0 }, path = { 0 }, bytes = { 0 };
    for (uint32_t i = 0; ok && i < names.len; ++i) {
        kly_sb_clear(&dir);
        kly_path_join(&dir, src, names.data[i]);
        if (!kly_fs_is_dir(kly_sb_cstr(&dir))) continue;
        kly_sb_clear(&bytes);
        ok = compile_part(b, &body, kly_sb_cstr(&dir), names.data[i], &bytes, NULL, &e);
        if (!ok) break;
        kly_sb_clear(&path);
        kly_path_join(&path, out_dir, names.data[i]);
        kly_sb_append_c(&path, ".kpb");
        ok = kly_fs_write(kly_sb_cstr(&path), bytes.data, bytes.len) || fail(&e, "cannot write %s%s", kly_sb_cstr(&path), "");
        count++;
    }
    kly_sb_free(&dir), kly_sb_free(&path), kly_sb_free(&bytes);
    kly_fs_list_free(&names);
    body_free(&body);
    return ok ? count : -1;
}

/* ---- the guide ---- */

static void put_f(KlyStrBuf *o, float x) {
    char buf[32];
    snprintf(buf, sizeof buf, "%.9g", (double)x);
    kly_sb_append_c(o, buf);
}

static void put_v3(KlyStrBuf *o, KlyVec3 v) {
    kly_sb_append_char(o, '[');
    put_f(o, v.x), kly_sb_append_char(o, ','), put_f(o, v.y), kly_sb_append_char(o, ','), put_f(o, v.z);
    kly_sb_append_char(o, ']');
}

static void put_u32s(KlyStrBuf *o, const uint32_t *a, uint32_t n) {
    kly_sb_append_char(o, '[');
    for (uint32_t i = 0; i < n; ++i) kly_sb_appendf(o, i ? ",%u" : "%u", a[i]);
    kly_sb_append_char(o, ']');
}

void part_guide_write(const CharBase *b, KlyStrBuf *o) {
    kly_sb_appendf(o, "{\"hash\":\"%016llx\",\"nv\":%u,\"v\":[", (unsigned long long)b->hash, b->nv);
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (v) kly_sb_append_char(o, ',');
        put_f(o, b->v0[v].x), kly_sb_append_char(o, ','), put_f(o, b->v0[v].y), kly_sb_append_char(o, ','), put_f(o, b->v0[v].z);
    }
    kly_sb_append_c(o, "],\n\"quads\":");
    put_u32s(o, b->quads, 4 * b->nf);
    kly_sb_append_c(o, ",\n\"mirror\":");
    put_u32s(o, b->mirror, b->nv);
    kly_sb_append_c(o, ",\n\"rings\":{");
    for (int r = 0; r < RING_COUNT; ++r) {
        kly_sb_appendf(o, "%s\n\"%s\":{\"loop\":", r ? "," : "", char_ring_names[r]);
        put_u32s(o, b->rings[r].loop.data, b->rings[r].loop.len);
        kly_sb_append_c(o, ",\"far\":");
        put_u32s(o, b->rings[r].far.data, b->rings[r].far.len);
        kly_sb_append_char(o, '}');
    }
    kly_sb_append_c(o, "},\n\"joints\":{");
    for (int j = 0; j < J_COUNT; ++j) {
        kly_sb_appendf(o, "%s\n\"%s\":{\"head\":", j ? "," : "", char_joint_names[j]);
        put_v3(o, b->j0[j]);
        kly_sb_append_c(o, ",\"tail\":");
        put_v3(o, b->jt0[j]);
        kly_sb_appendf(o, ",\"parent\":%d}", char_joint_parent[j]);
    }
    kly_sb_append_c(o, "}}\n");
}
