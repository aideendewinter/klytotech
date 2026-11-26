/* Secondary motion on a posed character (kly/char_anim.h): the strand rig
 * simulated as verlet chains against the body's capsules, and the legs
 * kept apart where a pose crosses them.
 *
 * Legs. Each thigh and shin is a round cone between its joints with the
 * radii the bake measured on the inner side of the leg (KlyCharCollider,
 * kind LEG; they just touch at rest). After the pose is evaluated, the
 * deepest overlapping pair (thigh or shin of one leg against thigh or shin
 * of the other) is resolved by turning each leg half the depth apart about
 * its hip (a thigh) or knee (a shin), everything below it following; a few
 * passes settle several contacts. Bone rotations, not vertex pushes: the
 * GPU skins the corrected pose like any other, and the result is a pure
 * function of the pose.
 *
 * Hair. Each guide strand (KlyCharStrand) is a chain of its bones' heads
 * and the last tail, simulated in world space (so it lags the entity's own
 * motion) with gravity, damping and a pull back to its styled shape (the
 * rigid pose riding the head), against the hair capsules moved by their
 * bones; the bones are then turned onto the simulated points.
 *
 * Deterministic: fixed passes, only +, -, *, /, sqrt and the module's own
 * sin/cos. */
#include "character_internal.h"
#include "kly/anim_chain.h"
#include "kly/char_anim.h"

#include <math.h>

#define SEC_MAX_STRANDS 32
#define SEC_MAX_COLLIDERS 16

typedef struct SecStrand {
    uint32_t first, count; /* bones */
    float radius;
    float len[HAIR_BONES];
    KlyVec3 tail_bake;     /* the last bone's tip, bake space */
    KlyVec3 p[HAIR_BONES + 1], prev[HAIR_BONES + 1];
} SecStrand;

struct KlyCharSecondary {
    KlyCharSecondaryDesc desc;
    uint32_t joint_count;
    KlyMat4 *ib;           /* bake space -> joint space at rest, per joint */
    int32_t *parent;
    SecStrand strands[SEC_MAX_STRANDS];
    uint32_t strand_count;
    KlyCharCollider colliders[SEC_MAX_COLLIDERS];
    uint32_t collider_count;
    float leg_r[2][2][2];  /* side, thigh/shin, end */
    bool legs, started;
};

KlyCharSecondary *kly_char_secondary_create(const KlyCharBake *b, KlyCharRest rest, const KlyCharSecondaryDesc *desc) {
    if (!b || b->joint_count < J_COUNT) return NULL;
    KlyCharSecondary *s = KLY_NEW(KlyCharSecondary);
    if (desc) s->desc = *desc;
    s->joint_count = b->joint_count;
    s->ib = kly_alloc(sizeof(KlyMat4) * b->joint_count);
    s->parent = kly_alloc(sizeof(int32_t) * b->joint_count);
    for (uint32_t j = 0; j < b->joint_count; ++j) {
        const KlyCharJoint *cj = &b->joints_desc[j];
        s->parent[j] = cj->parent;
        s->ib[j] = rest == KLY_CHAR_REST_BONE_ALIGNED
                       ? kly_mat4_inverse(kly_mat4_trs(cj->position, kly_char_rest_rotation(b, j, rest), kly_v3(1, 1, 1)))
                       : cj->inverse_bind;
    }
    for (uint32_t i = 0; i < b->strand_count && s->strand_count < SEC_MAX_STRANDS; ++i) {
        const KlyCharStrand *st = &b->strands[i];
        if (st->joint_count < 1 || st->joint_count > HAIR_BONES || st->first_joint + st->joint_count > b->joint_count) continue;
        SecStrand *ss = &s->strands[s->strand_count++];
        ss->first = st->first_joint, ss->count = st->joint_count, ss->radius = st->radius;
        for (uint32_t k = 0; k < st->joint_count; ++k) {
            const KlyCharJoint *cj = &b->joints_desc[st->first_joint + k];
            ss->len[k] = kly_v3_len(cj->tail);
        }
        const KlyCharJoint *last = &b->joints_desc[st->first_joint + st->joint_count - 1];
        ss->tail_bake = kly_v3_add(last->position, last->tail);
    }
    bool have[2][2] = { { false, false }, { false, false } };
    for (uint32_t i = 0; i < b->collider_count; ++i) {
        const KlyCharCollider *c = &b->colliders[i];
        if (c->kind == KLY_CHAR_COLLIDER_HAIR && s->collider_count < SEC_MAX_COLLIDERS && c->joint >= 0 &&
            (uint32_t)c->joint < b->joint_count)
            s->colliders[s->collider_count++] = *c;
        if (c->kind == KLY_CHAR_COLLIDER_LEG) {
            int side = -1, seg = -1;
            if (c->joint == J_UPLEG_L) side = 0, seg = 0;
            else if (c->joint == J_LEG_L) side = 0, seg = 1;
            else if (c->joint == J_UPLEG_R) side = 1, seg = 0;
            else if (c->joint == J_LEG_R) side = 1, seg = 1;
            if (side < 0) continue;
            s->leg_r[side][seg][0] = c->ra, s->leg_r[side][seg][1] = c->rb;
            have[side][seg] = true;
        }
    }
    s->legs = have[0][0] && have[0][1] && have[1][0] && have[1][1];
    return s;
}

void kly_char_secondary_destroy(KlyCharSecondary *s) {
    if (!s) return;
    kly_free(s->ib);
    kly_free(s->parent);
    kly_free(s);
}

void kly_char_secondary_reset(KlyCharSecondary *s) {
    if (s) s->started = false;
}

uint32_t kly_char_secondary_strands(const KlyCharSecondary *s) { return s ? s->strand_count : 0; }

/* ---- helpers ---- */

static KlyVec3 mat_pos(KlyMat4 m) { return kly_v3(m.m[12], m.m[13], m.m[14]); }

/* Rotation of q about a pivot as a matrix applied on the left. */
static KlyMat4 about(KlyVec3 pivot, KlyQuat q) {
    return kly_mat4_mul(kly_mat4_translate(pivot), kly_mat4_mul(kly_mat4_from_quat(q), kly_mat4_translate(kly_v3_neg(pivot))));
}

static bool descends(const KlyCharSecondary *s, uint32_t j, uint32_t ancestor) {
    for (int32_t p = (int32_t)j; p >= 0; p = s->parent[p])
        if ((uint32_t)p == ancestor) return true;
    return false;
}

/* Applies a rotation about a pivot to a bone and everything below it. */
static void turn_subtree(const KlyCharSecondary *s, KlyMat4 *models, uint32_t n, uint32_t bone, KlyMat4 r) {
    for (uint32_t j = bone; j < n; ++j)
        if (descends(s, j, bone)) models[j] = kly_mat4_mul(r, models[j]);
}

/* Closest points of segments p1q1 and p2q2 (Ericson): parameters s, t. */
static void seg_seg(KlyVec3 p1, KlyVec3 q1, KlyVec3 p2, KlyVec3 q2, float *s, float *t) {
    KlyVec3 d1 = kly_v3_sub(q1, p1), d2 = kly_v3_sub(q2, p2), r = kly_v3_sub(p1, p2);
    float a = kly_v3_dot(d1, d1), e = kly_v3_dot(d2, d2), f = kly_v3_dot(d2, r);
    if (a <= 1e-12f && e <= 1e-12f) {
        *s = *t = 0;
        return;
    }
    if (a <= 1e-12f) {
        *s = 0;
        *t = cm_saturate(f / e);
        return;
    }
    float c = kly_v3_dot(d1, r);
    if (e <= 1e-12f) {
        *t = 0;
        *s = cm_saturate(-c / a);
        return;
    }
    float b = kly_v3_dot(d1, d2), den = a * e - b * b;
    *s = den > 1e-12f ? cm_saturate((b * f - c * e) / den) : 0.0f;
    *t = (b * *s + f) / e;
    if (*t < 0) *t = 0, *s = cm_saturate(-c / a);
    else if (*t > 1) *t = 1, *s = cm_saturate((b - c) / a);
}

/* ---- legs ---- */

typedef struct LegSeg {
    KlyVec3 a, b;
    float ra, rb;
    uint32_t bone; /* the bone that turns it: UpLeg (thigh) or Leg (shin) */
} LegSeg;

static void leg_segs(const KlyCharSecondary *s, const KlyMat4 *models, int side, LegSeg out[2]) {
    int o = side ? J_LEG_OFFSET : 0;
    KlyVec3 hip = mat_pos(models[J_UPLEG_L + o]), knee = mat_pos(models[J_LEG_L + o]), ankle = mat_pos(models[J_FOOT_L + o]);
    out[0] = (LegSeg){ hip, knee, s->leg_r[side][0][0], s->leg_r[side][0][1], (uint32_t)(J_UPLEG_L + o) };
    out[1] = (LegSeg){ knee, ankle, s->leg_r[side][1][0], s->leg_r[side][1][1], (uint32_t)(J_LEG_L + o) };
}

/* Deepest overlap of the two legs' segments (> 0 = overlapping by that
 * much beyond `allow`), with its points and pair. */
static float leg_contact(const KlyCharSecondary *s, const KlyMat4 *models, float allow, int *pair_l, int *pair_r, KlyVec3 *pl,
                         KlyVec3 *pr) {
    LegSeg L[2], R[2];
    leg_segs(s, models, 0, L);
    leg_segs(s, models, 1, R);
    float worst = -1e9f;
    for (int i = 0; i < 2; ++i)
        for (int k = 0; k < 2; ++k) {
            /* thigh against thigh starts at the hips, which touch at rest:
             * skip the top of the thighs (the crotch) */
            float sp, tp;
            seg_seg(L[i].a, L[i].b, R[k].a, R[k].b, &sp, &tp);
            KlyVec3 a = kly_v3_lerp(L[i].a, L[i].b, sp), b = kly_v3_lerp(R[k].a, R[k].b, tp);
            float r = cm_lerp(L[i].ra, L[i].rb, sp) + cm_lerp(R[k].ra, R[k].rb, tp);
            float pen = r - kly_v3_dist(a, b) - allow;
            if (pen > worst) {
                worst = pen;
                if (pair_l) *pair_l = i, *pair_r = k, *pl = a, *pr = b;
            }
        }
    return worst;
}

float kly_char_leg_overlap(const KlyCharSecondary *s, const KlyMat4 *models, uint32_t bone_count) {
    if (!s || !s->legs || bone_count < J_COUNT) return 0;
    float pen = leg_contact(s, models, 0, NULL, NULL, NULL, NULL);
    return pen > 0 ? pen : 0;
}

/* Turns a leg so the point p on segment `seg` moves by `dist` along n. */
static void push_leg(const KlyCharSecondary *s, KlyMat4 *models, uint32_t n, const LegSeg *seg, KlyVec3 p, KlyVec3 dir, float dist) {
    KlyVec3 pivot = mat_pos(models[seg->bone]), arm = kly_v3_sub(p, pivot);
    KlyVec3 axis = kly_v3_cross(arm, dir);
    float al = kly_v3_len(axis);
    if (al < 1e-5f) return; /* the push runs along the bone: no turn moves it */
    float ang = dist / al;
    ang = ang > 0.6f ? 0.6f : ang;
    turn_subtree(s, models, n, seg->bone, about(pivot, cm_quat_axis_angle(kly_v3_scale(axis, 1.0f / al), ang)));
}

static bool separate_legs(const KlyCharSecondary *s, KlyMat4 *models, uint32_t n, float allow) {
    bool moved = false;
    for (int it = 0; it < 6; ++it) {
        int i, k;
        KlyVec3 pl, pr;
        float pen = leg_contact(s, models, allow, &i, &k, &pl, &pr);
        if (pen <= 1e-5f) break;
        KlyVec3 d = kly_v3_sub(pl, pr);
        float dl = kly_v3_len(d);
        /* coincident axes: apart along the hips' left-right axis */
        KlyVec3 nrm = dl > 1e-6f ? kly_v3_scale(d, 1.0f / dl)
                                 : kly_v3_norm(kly_v3_sub(mat_pos(models[J_UPLEG_L]), mat_pos(models[J_UPLEG_R])));
        LegSeg L[2], R[2];
        leg_segs(s, models, 0, L);
        leg_segs(s, models, 1, R);
        /* a little more than half each, so passes converge */
        float half = 0.5f * pen + 0.0005f;
        push_leg(s, models, n, &L[i], pl, nrm, half);
        push_leg(s, models, n, &R[k], pr, kly_v3_neg(nrm), half);
        moved = true;
    }
    return moved;
}

/* ---- hair ---- */

static KlyVec3 xform(KlyMat4 m, KlyVec3 p) { return kly_mat4_mul_point(m, p); }

uint32_t kly_char_secondary_step(KlyCharSecondary *s, KlyMat4 *models, uint32_t bone_count, KlyMat4 world, float dt) {
    if (!s || !models || bone_count < s->joint_count) return 0;
    uint32_t n = s->joint_count, changed = 0;
    float allow = s->desc.leg_allow > 0 ? s->desc.leg_allow : 0.002f;
    if (s->legs && !s->desc.no_legs && separate_legs(s, models, n, allow)) changed |= KLY_CHAR_SECONDARY_LEGS;
    if (s->desc.no_hair || !s->strand_count) return changed;
    /* colliders in world space, moved by their bones */
    float wscale = kly_v3_len(kly_v3(world.m[0], world.m[1], world.m[2]));
    KlyChainCollider cc[SEC_MAX_COLLIDERS];
    for (uint32_t c = 0; c < s->collider_count; ++c) {
        const KlyCharCollider *k = &s->colliders[c];
        KlyMat4 m = kly_mat4_mul(world, kly_mat4_mul(models[k->joint], s->ib[k->joint]));
        cc[c] = (KlyChainCollider){ xform(m, k->a), xform(m, k->b), k->ra * wscale, k->rb * wscale };
    }
    float g = s->desc.gravity > 0 ? s->desc.gravity : 9.81f;
    KlyVec3 grav = kly_v3(0, -g * dt * dt, 0);
    KlyChainParams prm = { .damping = s->desc.damping > 0 ? s->desc.damping : 0.12f,
                           .stiffness = s->desc.stiffness > 0 ? s->desc.stiffness : 0.06f, .iterations = 4 };
    KlyMat4 inv_world = kly_mat4_inverse(world);
    for (uint32_t i = 0; i < s->strand_count; ++i) {
        SecStrand *st = &s->strands[i];
        uint32_t np = st->count + 1;
        /* the styled shape riding the head: bone heads and the last tip */
        KlyVec3 tgt[HAIR_BONES + 1];
        float len[HAIR_BONES];
        for (uint32_t k = 0; k < st->count; ++k) {
            tgt[k] = xform(world, mat_pos(models[st->first + k]));
            len[k] = st->len[k] * wscale;
        }
        uint32_t last = st->first + st->count - 1;
        tgt[st->count] = xform(kly_mat4_mul(world, kly_mat4_mul(models[last], s->ib[last])), st->tail_bake);
        prm.radius = st->radius * wscale;
        if (!s->started) kly_chain_reset(st->p, st->prev, len, np, tgt, &prm, cc, s->collider_count);
        else kly_chain_step(st->p, st->prev, len, np, tgt[0], tgt, grav, &prm, cc, s->collider_count);
        /* bones onto the points, root first (children follow their parent) */
        for (uint32_t k = 0; k < st->count; ++k) {
            uint32_t j = st->first + k;
            KlyVec3 head = mat_pos(models[j]);
            KlyVec3 tip = k + 1 < st->count ? mat_pos(models[j + 1]) : xform(kly_mat4_mul(models[j], s->ib[j]), st->tail_bake);
            KlyVec3 want = kly_v3_sub(xform(inv_world, st->p[k + 1]), xform(inv_world, st->p[k]));
            KlyVec3 have = kly_v3_sub(tip, head);
            if (kly_v3_len2(want) < 1e-14f || kly_v3_len2(have) < 1e-14f) continue;
            KlyQuat q = cm_quat_between(kly_v3_norm(have), kly_v3_norm(want));
            if (q.x == 0 && q.y == 0 && q.z == 0) continue;
            turn_subtree(s, models, n, j, about(head, q));
            changed |= KLY_CHAR_SECONDARY_HAIR;
        }
    }
    s->started = true;
    return changed;
}
