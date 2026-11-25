/* Shape morph targets: the template refitted to the body field at each
 * parameter's range ends. A target stores sparse vertex deltas plus joint,
 * landmark and eyeball deltas, so the bake moves the skeleton with the
 * surface. Weights are piecewise linear around each parameter's default:
 * "<id>+" covers default..max and "<id>-" covers min..default.
 *
 * Age has three targets: "age-" (30 -> 18), "age+" (30 -> 90) and
 * "age_child" (18 -> 6, used only below the adult range). Height is not a
 * target: the bake scales the whole body to the requested stature.
 *
 * Anatomy targets (chest form, chest shape, chest detail, vulva form) go to
 * a separate set, saved in the separate anatomy file. */
#include "character_internal.h"

#include <math.h>
#include <stdio.h>

CharTarget *base_add_target(CharBase *b, const char *name, int param, int side, int kind, float at, const KlyVec3 *delta,
                            const CharBody *from, const CharBody *to) {
    uint32_t total = b->nt + b->nt_anatomy;
    b->targets = kly_realloc(b->targets, sizeof(CharTarget) * (total + 1));
    CharTarget *t = &b->targets[total];
    memset(t, 0, sizeof *t);
    snprintf(t->name, sizeof t->name, "%s", name);
    t->param = (int16_t)param;
    t->side = (int8_t)side;
    t->kind = (uint8_t)kind;
    t->at = at;
    t->first = b->t_idx.len;
    for (uint32_t v = 0; v < b->nv; ++v) {
        KlyVec3 d = delta[v];
        if (fabsf(d.x) < 1e-6f && fabsf(d.y) < 1e-6f && fabsf(d.z) < 1e-6f) continue;
        kly_vec_push(&b->t_idx, v);
        kly_vec_push(&b->t_d, d);
    }
    t->count = b->t_idx.len - t->first;
    if (from && to) {
        for (int j = 0; j < J_COUNT; ++j) t->dj[j] = kly_v3_sub(to->joint[j], from->joint[j]);
        for (int l = 0; l < L_COUNT; ++l) t->dl[l] = kly_v3_sub(to->land[l], from->land[l]);
        t->deye = to->eye_radius - from->eye_radius;
    }
    bool anatomy = kind >= TK_ANATOMY_CHEST;
    if (anatomy) b->nt_anatomy++;
    else {
        KLY_CHECK(b->nt_anatomy == 0); /* core targets first */
        b->nt++;
    }
    return t;
}

/* Exact mirror symmetry of a delta field (the field is symmetric; this
 * removes rounding differences between the sides). */
static void symmetrize_delta(const CharBase *b, KlyVec3 *d) {
    for (uint32_t v = 0; v < b->nv; ++v) {
        uint32_t m = b->mirror[v];
        if (m == v) d[v].x = 0;
        else if (b->v0[v].x > 0 && b->mirror[m] == v) d[m] = kly_v3(-d[v].x, d[v].y, d[v].z);
    }
}

/* The chest landmarks of a body, for char_smooth_near. */
static void chest_centres(const CharBody *bd, KlyVec3 *c) {
    c[0] = bd->land[L_NIPPLE_L];
    c[1] = bd->land[L_NIPPLE_R];
}

static void fit_target_ex(CharBase *b, const float *sp, const KlyVec3 *ref, const KlyVec3 *ref_of, const CharBody *body_of,
                          const char *name, int param, int side, int kind, float at, KlyVec3 *tmp, KlyVec3 *delta,
                          bool smooth_chest) {
    CharBody to;
    body_eval(sp, &to);
    base_fit_ex(b, &to, ref, tmp);
    if (smooth_chest) {
        KlyVec3 c[2];
        chest_centres(&to, c);
        char_smooth_near(b, tmp, c, 2, 0.09f, 10, 0, -0.2f);
    }
    for (uint32_t v = 0; v < b->nv; ++v) delta[v] = kly_v3_sub(tmp[v], ref_of[v]);
    symmetrize_delta(b, delta);
    base_add_target(b, name, param, side, kind, at, delta, body_of, &to);
}

static void fit_target(CharBase *b, const float *sp, const KlyVec3 *ref, const KlyVec3 *ref_of, const CharBody *body_of,
                       const char *name, int param, int side, int kind, float at, KlyVec3 *tmp, KlyVec3 *delta) {
    fit_target_ex(b, sp, ref, ref_of, body_of, name, param, side, kind, at, tmp, delta, false);
}

void base_build_targets(CharBase *b) {
    KlyVec3 *ref = kly_alloc(sizeof(KlyVec3) * b->nv), *tmp = kly_alloc(sizeof(KlyVec3) * b->nv);
    KlyVec3 *delta = kly_alloc(sizeof(KlyVec3) * b->nv);
    base_fit(b, &b->body0, ref);
    float sp[SP_COUNT], def[SP_COUNT];
    body_default_params(def);
    char name[48];
    for (int p = 0; p < SP_SHAPE_COUNT; ++p) {
        if (p == SP_height) continue;
        float lo, hi;
        char_shape_param_range(p, &lo, &hi);
        if (p == SP_age) {
            memcpy(sp, def, sizeof sp);
            sp[p] = KLY_CHAR_ADULT_AGE;
            fit_target(b, sp, ref, ref, &b->body0, "age-", p, -1, TK_SHAPE, KLY_CHAR_ADULT_AGE, tmp, delta);
            sp[p] = KLY_CHAR_MAX_AGE;
            fit_target(b, sp, ref, ref, &b->body0, "age+", p, 1, TK_SHAPE, KLY_CHAR_MAX_AGE, tmp, delta);
            /* child relative to the adult minimum */
            CharBody adult;
            sp[p] = KLY_CHAR_ADULT_AGE;
            body_eval(sp, &adult);
            KlyVec3 *adult_v = kly_alloc(sizeof(KlyVec3) * b->nv);
            base_fit_ex(b, &adult, ref, adult_v);
            sp[p] = KLY_CHAR_MIN_AGE;
            fit_target(b, sp, ref, adult_v, &adult, "age_child", p, -1, TK_AGE_CHILD, KLY_CHAR_MIN_AGE, tmp, delta);
            kly_free(adult_v);
            continue;
        }
        if (hi > def[p]) {
            memcpy(sp, def, sizeof sp);
            sp[p] = hi;
            snprintf(name, sizeof name, "%s+", char_shape_param_id(p));
            fit_target(b, sp, ref, ref, &b->body0, name, p, 1, TK_SHAPE, hi, tmp, delta);
        }
        if (lo < def[p]) {
            memcpy(sp, def, sizeof sp);
            sp[p] = lo;
            snprintf(name, sizeof name, "%s-", char_shape_param_id(p));
            fit_target(b, sp, ref, ref, &b->body0, name, p, -1, TK_SHAPE, lo, tmp, delta);
        }
    }
    kly_free(delta);
    kly_free(tmp);
    kly_free(ref);
}

void base_build_anatomy_targets(CharBase *b) {
    KlyVec3 *ref = kly_alloc(sizeof(KlyVec3) * b->nv), *tmp = kly_alloc(sizeof(KlyVec3) * b->nv);
    KlyVec3 *delta = kly_alloc(sizeof(KlyVec3) * b->nv);
    base_fit(b, &b->body0, ref);
    float sp[SP_COUNT], def[SP_COUNT];
    body_default_params(def);
    {
        /* chest form at full size, its shape at full size, detail, vulva form */
        memcpy(sp, def, sizeof sp);
        sp[SP_chest_size] = 1;
        CharBody full;
        body_eval(sp, &full);
        KlyVec3 *full_v = kly_alloc(sizeof(KlyVec3) * b->nv);
        base_fit_ex(b, &full, ref, full_v);
        KlyVec3 centres[2];
        chest_centres(&full, centres);
        char_smooth_near(b, full_v, centres, 2, 0.09f, 10, 0, -0.2f);
        for (uint32_t v = 0; v < b->nv; ++v) delta[v] = kly_v3_sub(full_v[v], ref[v]);
        symmetrize_delta(b, delta);
        base_add_target(b, "chest_size+", SP_chest_size, 1, TK_ANATOMY_CHEST, 1, delta, &b->body0, &full);
        sp[SP_chest_shape] = 1;
        fit_target_ex(b, sp, ref, full_v, &full, "chest_shape+", SP_chest_shape, 1, TK_ANATOMY_SHAPE, 1, tmp, delta, true);
        sp[SP_chest_shape] = -1;
        fit_target_ex(b, sp, ref, full_v, &full, "chest_shape-", SP_chest_shape, -1, TK_ANATOMY_SHAPE, -1, tmp, delta, true);
        kly_free(full_v);
        /* stylized surface detail: small soft forms, no explicit modelling */
        for (int kind = TK_ANATOMY_DETAIL; kind <= TK_ANATOMY_VULVA; ++kind) {
            CharBody d = b->body0;
            if (kind == TK_ANATOMY_DETAIL) {
                for (int s = 0; s < 2; ++s) {
                    KlyVec3 c = b->body0.land[s ? L_NIPPLE_R : L_NIPPLE_L];
                    KLY_CHECK(d.prim_count < BODY_MAX_PRIMS);
                    Prim *pr = &d.prims[d.prim_count++];
                    memset(pr, 0, sizeof *pr);
                    pr->kind = PRIM_ELLIPSOID, pr->group = G_TORSO, pr->bone = J_SPINE2, pr->k = 0.006f;
                    pr->a = kly_v3_add(c, kly_v3(0, 0, -0.0015f));
                    pr->ax = kly_v3(1, 0, 0), pr->ay = kly_v3(0, 1, 0), pr->az = kly_v3(0, 0, 1);
                    pr->r = kly_v3(0.0048f, 0.0048f, 0.0032f);
                    pr->bc = pr->a, pr->br = 0.0048f;
                }
            } else {
                KlyVec3 c = b->body0.land[L_PUBIS];
                KLY_CHECK(d.prim_count < BODY_MAX_PRIMS);
                Prim *pr = &d.prims[d.prim_count++];
                memset(pr, 0, sizeof *pr);
                pr->kind = PRIM_ELLIPSOID, pr->group = G_TORSO, pr->bone = J_HIPS, pr->k = 0.02f;
                pr->a = kly_v3_add(c, kly_v3(0, -0.012f, -0.008f));
                pr->ax = kly_v3(1, 0, 0), pr->ay = kly_v3(0, 1, 0), pr->az = kly_v3(0, 0, 1);
                pr->r = kly_v3(0.030f, 0.028f, 0.011f);
                pr->bc = pr->a, pr->br = 0.030f;
            }
            base_fit_ex(b, &d, ref, tmp);
            for (uint32_t v = 0; v < b->nv; ++v) delta[v] = kly_v3_sub(tmp[v], ref[v]);
            symmetrize_delta(b, delta);
            base_add_target(b, kind == TK_ANATOMY_DETAIL ? "chest_detail" : "vulva_form", -1, 0, kind, 1, delta, &b->body0, &d);
        }
        b->has_anatomy = true;
    }
    kly_free(delta);
    kly_free(tmp);
    kly_free(ref);
}
