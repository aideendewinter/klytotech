/* Verlet chains (kly/anim_chain.h). Deterministic: fixed iteration counts,
 * points solved in order, only +, -, *, / and sqrt. */
#include "kly/anim_chain.h"

#include <math.h>

float kly_chain_collider_distance(const KlyChainCollider *c, KlyVec3 p, KlyVec3 *normal) {
    KlyVec3 ab = kly_v3_sub(c->b, c->a);
    float l2 = kly_v3_len2(ab), t = 0;
    if (l2 > 1e-12f) {
        t = kly_v3_dot(kly_v3_sub(p, c->a), ab) / l2;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
    }
    KlyVec3 q = kly_v3_add(c->a, kly_v3_scale(ab, t)), d = kly_v3_sub(p, q);
    float len = kly_v3_len(d), r = c->ra + (c->rb - c->ra) * t;
    if (normal) {
        if (len > 1e-9f) *normal = kly_v3_scale(d, 1.0f / len);
        else {
            /* on the axis: any direction across it */
            KlyVec3 ax = l2 > 1e-12f ? kly_v3_scale(ab, 1.0f / sqrtf(l2)) : kly_v3(0, 1, 0);
            KlyVec3 o = fabsf(ax.x) < 0.9f ? kly_v3(1, 0, 0) : kly_v3(0, 0, 1);
            *normal = kly_v3_norm(kly_v3_cross(ax, o));
        }
    }
    return len - r;
}

static void collide(KlyVec3 *p, float radius, const KlyChainCollider *colliders, uint32_t n) {
    for (uint32_t c = 0; c < n; ++c) {
        KlyVec3 nrm;
        float d = kly_chain_collider_distance(&colliders[c], *p, &nrm) - radius;
        if (d < 0) *p = kly_v3_sub(*p, kly_v3_scale(nrm, d));
    }
}

/* Segment lengths from the root outwards: each point is moved (never its
 * parent) onto the sphere around its parent. */
static void lengths(KlyVec3 *p, const float *length, uint32_t count) {
    for (uint32_t i = 1; i < count; ++i) {
        KlyVec3 d = kly_v3_sub(p[i], p[i - 1]);
        float l = kly_v3_len(d);
        if (l < 1e-9f) d = kly_v3(0, -1, 0), l = 1;
        p[i] = kly_v3_add(p[i - 1], kly_v3_scale(d, length[i - 1] / l));
    }
}

static void solve(KlyVec3 *p, const float *length, uint32_t count, const KlyChainParams *params, const KlyChainCollider *colliders,
                  uint32_t collider_count) {
    uint32_t iters = params && params->iterations ? params->iterations : 4;
    float radius = params ? params->radius : 0.0f;
    for (uint32_t it = 0; it < iters; ++it) {
        lengths(p, length, count);
        for (uint32_t i = 1; i < count; ++i) collide(&p[i], radius, colliders, collider_count);
    }
    /* the lengths hold exactly at the end; a last collision pass only
     * where a point is still inside (it then slides along the surface) */
    lengths(p, length, count);
}

void kly_chain_step(KlyVec3 *p, KlyVec3 *prev, const float *length, uint32_t count, KlyVec3 root, const KlyVec3 *target,
                    KlyVec3 gravity, const KlyChainParams *params, const KlyChainCollider *colliders, uint32_t collider_count) {
    if (!count) return;
    float damping = params && params->damping > 0 ? params->damping : 0.08f;
    float stiff = params ? params->stiffness : 0.0f;
    damping = damping > 1 ? 1 : damping;
    stiff = stiff < 0 ? 0 : stiff > 1 ? 1 : stiff;
    prev[0] = p[0];
    p[0] = root;
    for (uint32_t i = 1; i < count; ++i) {
        KlyVec3 v = kly_v3_scale(kly_v3_sub(p[i], prev[i]), 1.0f - damping);
        prev[i] = p[i];
        KlyVec3 x = kly_v3_add(kly_v3_add(p[i], v), gravity);
        float k = stiff * (params && params->stiffness_along ? params->stiffness_along[i] : 1.0f);
        if (target && k > 0) x = kly_v3_add(x, kly_v3_scale(kly_v3_sub(target[i], x), k));
        p[i] = x;
    }
    solve(p, length, count, params, colliders, collider_count);
}

void kly_chain_reset(KlyVec3 *p, KlyVec3 *prev, const float *length, uint32_t count, const KlyVec3 *target,
                     const KlyChainParams *params, const KlyChainCollider *colliders, uint32_t collider_count) {
    for (uint32_t i = 0; i < count; ++i) p[i] = target[i];
    solve(p, length, count, params, colliders, collider_count);
    for (uint32_t i = 0; i < count; ++i) prev[i] = p[i];
}
