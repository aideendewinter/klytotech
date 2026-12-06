/* Stand-in bakes (kly_char_proxy_*): a capsule per bone, each skinned
 * rigidly to it, on the skeleton a bake of this presentation and height
 * gets, from a table of the base's rest joints and bone radii
 * (char_proxy_rest.inc, written by `klyto-charbase --emit-proxy-table`
 * from the base and checked against it by test_character). Needs no base,
 * so a runtime can show (and animate) a character while the base loads. */
#include "character_internal.h"
#include "kly/fs.h"

#include <math.h>
#include <stdio.h>

const CharProxyRest char_proxy_rest = {
#include "char_proxy_rest.inc"
};

struct KlyCharProxy {
    KlyVec(KlyVec3) pos, nrm;
    KlyVec(KlyVec4) tan;
    KlyVec(KlyVec2) uv;
    KlyVec(uint32_t) idx;
    uint16_t (*j)[4];
    float (*w)[4];
    uint32_t cap;
    KlySubmesh sub;
    KlyCharJoint joints[J_COUNT];
    KlyCharMaterial mat;
    KlyCharBake out;
};

KlyCharProxy *kly_char_proxy_create(void) { return KLY_NEW(KlyCharProxy); }

void kly_char_proxy_destroy(KlyCharProxy *p) {
    if (!p) return;
    kly_vec_free(&p->pos);
    kly_vec_free(&p->nrm);
    kly_vec_free(&p->tan);
    kly_vec_free(&p->uv);
    kly_vec_free(&p->idx);
    kly_free(p->j);
    kly_free(p->w);
    kly_free(p);
}

/* ---- the table ---- */

void char_proxy_rest_compute(const CharBase *b, CharProxyRest *out) {
    memset(out, 0, sizeof *out);
    uint32_t nv = b->nv;
    KlyVec3 *P = kly_alloc(sizeof(KlyVec3) * (nv ? nv : 1));
    float *w = kly_calloc(b->ntt + 1, sizeof(float));
    double *acc = kly_alloc(sizeof(double) * J_COUNT);
    uint32_t *cnt = kly_alloc(sizeof(uint32_t) * J_COUNT);
    for (int g = 0; g < 2; ++g) {
        static const float at[MACRO_AXES] = { 0, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
        float f[MACRO_AXES][4];
        for (int a = 0; a < MACRO_AXES; ++a) char_macro_factors(a, a == MACRO_GENDER ? (float)g : at[a], f[a]);
        for (uint32_t t = 0; t < b->ntt; ++t)
            w[t] = b->targets[t].kind == TK_MACRO ? char_macro_weight(&b->targets[t], (const float(*)[4])f) : 0.0f;
        /* the young adult's body and skeleton at this gender */
        for (uint32_t v = 0; v < nv; ++v) {
            KlyVec3 p = b->v0[v];
            for (uint32_t i = b->vt_start[v]; i < b->vt_start[v + 1]; ++i)
                if (w[b->vt_t[i]] != 0.0f) p = kly_v3_add(p, kly_v3_scale(b->vt_d[i], w[b->vt_t[i]]));
            P[v] = p;
        }
        KlyVec3 J[J_COUNT];
        memcpy(J, b->j0, sizeof J);
        for (uint32_t t = 0; t < b->ntt; ++t)
            if (w[t] != 0.0f)
                for (int j = 0; j < J_COUNT; ++j) J[j] = kly_v3_add(J[j], kly_v3_scale(b->targets[t].dj[j], w[t]));
        out->height[g] = char_young_height(b, (float)g);
        for (int j = 0; j < J_COUNT; ++j) {
            out->head[g][j] = J[j];
            out->tail[g][j] = kly_v3_add(J[j], kly_v3_sub(b->jt0[j], b->j0[j]));
            acc[j] = 0, cnt[j] = 0;
        }
        /* each bone's radius: the mean distance of the body vertices it
         * leads (their largest weight) from its segment */
        for (uint32_t v = 0; v < nv; ++v) {
            int j = b->sj[v][0];
            KlyVec3 a = out->head[g][j], ab = kly_v3_sub(out->tail[g][j], a);
            float l2 = kly_v3_len2(ab);
            float t = l2 > 1e-12f ? cm_saturate(kly_v3_dot(kly_v3_sub(P[v], a), ab) / l2) : 0.0f;
            acc[j] += kly_v3_dist(P[v], kly_v3_add(a, kly_v3_scale(ab, t)));
            cnt[j]++;
        }
        for (int j = 0; j < J_COUNT; ++j) out->radius[g][j] = cnt[j] ? (float)(acc[j] / cnt[j]) : 0.0f;
    }
    kly_free(P);
    kly_free(w);
    kly_free(acc);
    kly_free(cnt);
}

void char_proxy_rest_emit(const CharProxyRest *r, KlyStrBuf *out) {
    kly_sb_appendf(out, "/* The stand-ins' rest table (char_proxy.c): generated from the base by\n"
                        " * `klyto-charbase --emit-proxy-table`; do not edit. Per gender corner\n"
                        " * (female, male) of the young adult of average build: the head-top\n"
                        " * height, then per joint (J_* order) its head, tail and capsule radius. */\n");
    kly_sb_appendf(out, ".height = { %.9g, %.9g },\n", (double)r->height[0], (double)r->height[1]);
    static const char *const field[3] = { "head", "tail", "radius" };
    for (int f = 0; f < 3; ++f) {
        kly_sb_appendf(out, ".%s = {\n", field[f]);
        for (int g = 0; g < 2; ++g) {
            kly_sb_appendf(out, "    {\n");
            for (int j = 0; j < J_COUNT; ++j) {
                if (f == 2) {
                    kly_sb_appendf(out, "        %.9g, /* %s */\n", (double)r->radius[g][j], char_joint_names[j]);
                    continue;
                }
                KlyVec3 v = f ? r->tail[g][j] : r->head[g][j];
                kly_sb_appendf(out, "        { %.9g, %.9g, %.9g }, /* %s */\n", (double)v.x, (double)v.y, (double)v.z, char_joint_names[j]);
            }
            kly_sb_appendf(out, "    },\n");
        }
        kly_sb_appendf(out, "},\n");
    }
}

/* ---- the mesh ---- */

static void vert(KlyCharProxy *p, KlyVec3 x, KlyVec3 n) {
    kly_vec_push(&p->pos, x);
    kly_vec_push(&p->nrm, kly_v3_norm(n));
}

/* A ring-and-segment grid (rings x segs vertices) as triangles. */
static void grid(KlyCharProxy *p, uint32_t first, uint32_t rings, uint32_t segs) {
    for (uint32_t r = 0; r + 1 < rings; ++r)
        for (uint32_t s = 0; s < segs; ++s) {
            uint32_t a = first + r * segs + s, b = first + r * segs + (s + 1) % segs;
            uint32_t c = a + segs, d = b + segs;
            kly_vec_push(&p->idx, a);
            kly_vec_push(&p->idx, c);
            kly_vec_push(&p->idx, b);
            kly_vec_push(&p->idx, b);
            kly_vec_push(&p->idx, c);
            kly_vec_push(&p->idx, d);
        }
}

#define SEGS 10u
#define RINGS 8u

/* A capsule from a to b of radius r: a hemisphere at each end, joined. */
static void capsule(KlyCharProxy *p, KlyVec3 a, KlyVec3 b, float r) {
    uint32_t first = p->pos.len;
    KlyVec3 ax = kly_v3_sub(b, a);
    if (kly_v3_len(ax) < 1e-6f) ax = kly_v3(0, 1, 0);
    ax = kly_v3_norm(ax);
    KlyVec3 u = cm_perp(ax), v = kly_v3_cross(u, ax);
    for (uint32_t k = 0; k <= RINGS + 1; ++k) {
        bool top = k > RINGS / 2;
        float t = 3.14159265f * (float)(top ? k - 1 : k) / (float)RINGS;
        KlyVec3 c = top ? b : a;
        for (uint32_t s = 0; s < SEGS; ++s) {
            float ph = 6.2831853f * (float)s / (float)SEGS;
            KlyVec3 rad = kly_v3_add(kly_v3_scale(u, cm_cos(ph)), kly_v3_scale(v, cm_sin(ph)));
            KlyVec3 n = kly_v3_add(kly_v3_scale(ax, -cm_cos(t)), kly_v3_scale(rad, cm_sin(t)));
            vert(p, kly_v3_add(c, kly_v3_scale(n, r)), n);
        }
    }
    grid(p, first, RINGS + 2, SEGS);
}

const KlyCharBake *kly_char_proxy_update(KlyCharProxy *p, const KlyCharacter *c_in, const KlyCharGates *g_in) {
    if (!p || !c_in) return NULL;
    KlyCharGates g = g_in ? *g_in : kly_char_gates_default();
    KlyCharacter c;
    kly_char_init(&c);
    kly_char_copy(&c, c_in);
    kly_char_sanitize(&c, &g);
    const CharProxyRest *rt = &char_proxy_rest;
    float gv = cm_saturate(0.5f + 0.5f * c.shape.presentation);
    float height = rt->height[0] + (rt->height[1] - rt->height[0]) * gv;
    float S = c.shape.height / (height > 0.5f ? height : 1.72f);
    KlyVec3 head[J_COUNT], tail[J_COUNT];
    for (int j = 0; j < J_COUNT; ++j) {
        head[j] = kly_v3_scale(kly_v3_lerp(rt->head[0][j], rt->head[1][j], gv), S);
        tail[j] = kly_v3_scale(kly_v3_lerp(rt->tail[0][j], rt->tail[1][j], gv), S);
    }
    kly_vec_clear(&p->pos);
    kly_vec_clear(&p->nrm);
    kly_vec_clear(&p->idx);
    KlyVec(uint16_t) bone = { 0 };
    for (int j = 0; j < J_COUNT; ++j) {
        float r = (rt->radius[0][j] + (rt->radius[1][j] - rt->radius[0][j]) * gv) * S;
        if (!(r > 1e-4f)) continue;
        /* no capsule above the head top (the head's tail is at it): its
         * upper end drawn back along the bone, the radius kept */
        KlyVec3 a = head[j], b = tail[j];
        bool b_up = b.y >= a.y;
        KlyVec3 lo = b_up ? a : b, hi = b_up ? b : a;
        float top = c.shape.height - r;
        if (hi.y > top) {
            float span = hi.y - lo.y;
            hi = span > 1e-6f ? kly_v3_lerp(lo, hi, cm_saturate((top - lo.y) / span)) : lo;
            if (lo.y > top) r = fmaxf(c.shape.height - lo.y, 1e-3f);
        }
        uint32_t before = p->pos.len;
        capsule(p, b_up ? lo : hi, b_up ? hi : lo, r);
        for (uint32_t v = before; v < p->pos.len; ++v) kly_vec_push(&bone, (uint16_t)j);
    }
    uint32_t nv = p->pos.len;
    kly_vec_resize(&p->uv, nv);
    kly_vec_resize(&p->tan, nv);
    if (p->cap < nv) {
        p->cap = nv;
        p->j = kly_realloc(p->j, sizeof(*p->j) * nv);
        p->w = kly_realloc(p->w, sizeof(*p->w) * nv);
    }
    KlyAabb bounds = kly_aabb_empty();
    for (uint32_t v = 0; v < nv; ++v) {
        p->uv.data[v] = kly_v2(0.5f, 0.5f);
        KlyVec3 t = cm_perp(p->nrm.data[v]);
        p->tan.data[v] = kly_v4(t.x, t.y, t.z, 1);
        p->j[v][0] = bone.data[v], p->j[v][1] = p->j[v][2] = p->j[v][3] = 0;
        p->w[v][0] = 1, p->w[v][1] = p->w[v][2] = p->w[v][3] = 0;
        kly_aabb_expand(&bounds, p->pos.data[v]);
    }
    kly_vec_free(&bone);
    /* the skeleton, as a bake builds it (identity rests) */
    for (int j = 0; j < J_COUNT; ++j) {
        KlyCharJoint *oj = &p->joints[j];
        oj->name = char_joint_names[j];
        oj->parent = char_joint_parent[j];
        KlyVec3 par = oj->parent >= 0 ? head[oj->parent] : kly_v3(0, 0, 0);
        oj->local = (KlyTransform){ kly_v3_sub(head[j], par), kly_quat_identity(), kly_v3(1, 1, 1) };
        oj->inverse_bind = kly_mat4_translate(kly_v3_neg(head[j]));
        oj->position = head[j];
        oj->tail = kly_v3_sub(tail[j], head[j]);
    }
    /* one flat skin-coloured material */
    KlyVec3 skin = char_srgb_to_linear3(kly_char_skin_srgb(c.skin.tone, (KlyCharUndertone)c.skin.undertone, c.skin.undertone_strength));
    p->mat = (KlyCharMaterial){ .name = "skin", .texture = -1, .normal_texture = -1, .orm_texture = -1 };
    p->mat.desc.base_color = kly_v4(skin.x, skin.y, skin.z, 1);
    p->mat.desc.roughness = 0.6f;
    p->mat.desc.wrap = 0.45f;
    p->mat.desc.base_color_texture = KLY_BINDLESS_NONE;
    p->sub = (KlySubmesh){ 0, p->idx.len, 0 };
    KlyCharBake *o = &p->out;
    *o = (KlyCharBake){ 0 };
    o->vertex_count = nv;
    o->positions = p->pos.data;
    o->normals = p->nrm.data;
    o->tangents = p->tan.data;
    o->uvs = p->uv.data;
    o->joints = (const uint16_t(*)[4])p->j;
    o->weights = (const float(*)[4])p->w;
    o->index_count = p->idx.len;
    o->indices = p->idx.data;
    o->submeshes = &p->sub;
    o->submesh_count = 1;
    o->joints_desc = p->joints;
    o->joint_count = J_COUNT;
    o->materials = &p->mat;
    o->material_count = 1;
    o->bounds = bounds;
    kly_char_fini(&c);
    return o;
}
