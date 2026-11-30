/* Stand-in bakes (kly_char_proxy_*): the parametric body model's shape
 * primitives (round cones, ellipsoids, rounded boxes; character_internal.h)
 * tessellated coarsely, each skinned rigidly to its bone, on the same
 * skeleton a bake gets. Needs no base, so a runtime can show (and animate)
 * a character while the base is still being generated. */
#include "character_internal.h"

#include <math.h>
#include <stdio.h>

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

static void prim_mesh(KlyCharProxy *p, const Prim *pr, float S) {
    uint32_t first = p->pos.len;
    if (pr->kind == PRIM_CONE) {
        KlyVec3 a = kly_v3_scale(pr->a, S), b = kly_v3_scale(pr->b, S);
        KlyVec3 ax = kly_v3_sub(b, a);
        if (kly_v3_len(ax) < 1e-6f) ax = kly_v3(0, 1, 0);
        ax = kly_v3_norm(ax);
        KlyVec3 u = cm_perp(ax), v = kly_v3_cross(u, ax);
        /* a hemisphere at each end, joined */
        for (uint32_t k = 0; k <= RINGS + 1; ++k) {
            bool top = k > RINGS / 2;
            float t = 3.14159265f * (float)(top ? k - 1 : k) / (float)RINGS;
            KlyVec3 c = top ? b : a;
            float r = (top ? pr->rb : pr->ra) * S;
            for (uint32_t s = 0; s < SEGS; ++s) {
                float ph = 6.2831853f * (float)s / (float)SEGS;
                KlyVec3 rad = kly_v3_add(kly_v3_scale(u, cm_cos(ph)), kly_v3_scale(v, cm_sin(ph)));
                KlyVec3 n = kly_v3_add(kly_v3_scale(ax, -cm_cos(t)), kly_v3_scale(rad, cm_sin(t)));
                vert(p, kly_v3_add(c, kly_v3_scale(n, r)), n);
            }
        }
        grid(p, first, RINGS + 2, SEGS);
        return;
    }
    /* ellipsoids, and rounded boxes as their rounded ellipsoid */
    KlyVec3 r = pr->r;
    if (pr->kind == PRIM_BOX) r = kly_v3_add(kly_v3_scale(r, 1.12f), kly_v3(pr->ra, pr->ra, pr->ra));
    KlyVec3 c = kly_v3_scale(pr->a, S);
    for (uint32_t k = 0; k <= RINGS; ++k) {
        float t = 3.14159265f * (float)k / (float)RINGS;
        for (uint32_t s = 0; s < SEGS; ++s) {
            float ph = 6.2831853f * (float)s / (float)SEGS;
            KlyVec3 d = kly_v3(cm_sin(t) * cm_cos(ph), -cm_cos(t), cm_sin(t) * cm_sin(ph));
            KlyVec3 q = kly_v3_add(kly_v3_add(kly_v3_scale(pr->ax, d.x * r.x), kly_v3_scale(pr->ay, d.y * r.y)),
                                   kly_v3_scale(pr->az, d.z * r.z));
            KlyVec3 n = kly_v3_add(kly_v3_add(kly_v3_scale(pr->ax, d.x / fmaxf(r.x, 1e-4f)), kly_v3_scale(pr->ay, d.y / fmaxf(r.y, 1e-4f))),
                                   kly_v3_scale(pr->az, d.z / fmaxf(r.z, 1e-4f)));
            vert(p, kly_v3_add(c, kly_v3_scale(q, S)), n);
        }
    }
    grid(p, first, RINGS + 1, SEGS);
}

const KlyCharBake *kly_char_proxy_update(KlyCharProxy *p, const KlyCharacter *c_in, const KlyCharGates *g_in) {
    if (!p || !c_in) return NULL;
    KlyCharGates g = g_in ? *g_in : kly_char_gates_default();
    KlyCharacter c;
    kly_char_init(&c);
    kly_char_copy(&c, c_in);
    kly_char_sanitize(&c, &g);
    float sp[SP_COUNT];
    body_default_params(sp);
    const float *shape = &c.shape.presentation;
    for (int i = 0; i < SP_SHAPE_COUNT; ++i) sp[i] = shape[i];
    if (kly_char_chest_allowed(&c, &g)) {
        sp[SP_chest_size] = c.anatomy.chest_size;
        sp[SP_chest_shape] = c.anatomy.chest_shape;
    }
    CharBody *body = KLY_NEW(CharBody);
    body_eval(sp, body);
    float stature = body->land[L_HEAD_TOP].y;
    float S = (c.shape.height * body_age_scale(c.shape.age)) / (stature > 0.5f ? stature : 1.72f);
    kly_vec_clear(&p->pos);
    kly_vec_clear(&p->nrm);
    kly_vec_clear(&p->idx);
    KlyVec(uint16_t) bone = { 0 };
    for (uint32_t i = 0; i < body->prim_count; ++i) {
        const Prim *pr = &body->prims[i];
        if (pr->op != 0) continue;
        uint32_t before = p->pos.len;
        prim_mesh(p, pr, S);
        uint16_t j = (uint16_t)(pr->bone >= 0 && pr->bone < J_COUNT ? pr->bone : J_HIPS);
        for (uint32_t v = before; v < p->pos.len; ++v) kly_vec_push(&bone, j);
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
        KlyVec3 jw = kly_v3_scale(body->joint[j], S);
        oj->name = char_joint_names[j];
        oj->parent = char_joint_parent[j];
        KlyVec3 par = oj->parent >= 0 ? kly_v3_scale(body->joint[oj->parent], S) : kly_v3(0, 0, 0);
        oj->local = (KlyTransform){ kly_v3_sub(jw, par), kly_quat_identity(), kly_v3(1, 1, 1) };
        oj->inverse_bind = kly_mat4_translate(kly_v3_neg(jw));
        oj->position = jw;
        oj->tail = kly_v3(0, 0, 0);
        for (int ch = j + 1; ch < J_COUNT; ++ch)
            if (char_joint_parent[ch] == j) {
                oj->tail = kly_v3_sub(kly_v3_scale(body->joint[ch], S), jw);
                break;
            }
        if (kly_v3_len2(oj->tail) == 0) oj->tail = kly_v3_scale(kly_v3_sub(body->tail[j], body->joint[j]), S);
    }
    kly_free(body);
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
