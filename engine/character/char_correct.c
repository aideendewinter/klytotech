/* Secondary motion on a posed character (kly/char_anim.h): the strand rig
 * simulated as verlet chains against the body's capsules, and the legs
 * kept apart where a pose crosses them.
 *
 * Legs. Each thigh and shin is a round cone between its joints with the
 * radii the bake fitted to the inner side of the leg's skin, each foot two
 * (ankle to toe joint, the toes) with the foot's (KlyCharCollider, kind
 * LEG; the legs just touch at rest). After the pose is evaluated, the
 * deepest overlapping pair (any segment of one leg against any of the
 * other) is resolved by turning each leg half the depth apart about its
 * hip (a thigh) or knee (a shin or foot), everything below it following; a
 * few passes settle several contacts. A foot planted where the pose put it
 * (an ankle near its rest height) stays there: after separating, two-bone
 * IK brings it back with the knee where the separation moved it, and the
 * two alternate (feet that must move apart to clear, crossed ankles, give
 * way on the last pass). Bone rotations, not vertex pushes: the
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
#include "kly/anim_pose.h"
#include "kly/char_anim.h"
#include "kly/serial.h"

#include <string.h>

#include <math.h>

#define SEC_MAX_STRANDS 32
#define SEC_MAX_COLLIDERS 16

typedef struct SecStrand {
    uint32_t first, count; /* bones */
    float radius, stiffness;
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
    float leg_r[2][4][2];  /* side, thigh/shin/foot/toes, end */
    KlyVec3 toe_tip[2];    /* bake space: the toes' far end */
    float ankle_rest_y, scale;
    float press;           /* last step: how hard the legs pressed (0..1) */
    bool reseat;           /* the hair was taken from another bake: move it onto this one's roots */
    bool legs, feet, started;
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
        ss->first = st->first_joint, ss->count = st->joint_count, ss->radius = st->radius, ss->stiffness = st->stiffness;
        for (uint32_t k = 0; k < st->joint_count; ++k) {
            const KlyCharJoint *cj = &b->joints_desc[st->first_joint + k];
            ss->len[k] = kly_v3_len(cj->tail);
        }
        const KlyCharJoint *last = &b->joints_desc[st->first_joint + st->joint_count - 1];
        ss->tail_bake = kly_v3_add(last->position, last->tail);
    }
    bool have[2][4] = { { false } };
    for (uint32_t i = 0; i < b->collider_count; ++i) {
        const KlyCharCollider *c = &b->colliders[i];
        if ((c->kind == KLY_CHAR_COLLIDER_HAIR || c->kind == KLY_CHAR_COLLIDER_ARM) && s->collider_count < SEC_MAX_COLLIDERS &&
            c->joint >= 0 && (uint32_t)c->joint < b->joint_count)
            s->colliders[s->collider_count++] = *c;
        if (c->kind == KLY_CHAR_COLLIDER_LEG) {
            int side = c->joint >= J_UPLEG_R && c->joint <= J_TOE_R ? 1 : c->joint >= J_UPLEG_L && c->joint <= J_TOE_L ? 0 : -1;
            if (side < 0) continue;
            int seg = c->joint - (side ? J_UPLEG_R : J_UPLEG_L);
            s->leg_r[side][seg][0] = c->ra, s->leg_r[side][seg][1] = c->rb;
            if (seg == 3) s->toe_tip[side] = c->b;
            have[side][seg] = true;
        }
    }
    s->legs = have[0][0] && have[0][1] && have[1][0] && have[1][1];
    s->feet = s->legs && have[0][2] && have[0][3] && have[1][2] && have[1][3];
    s->ankle_rest_y = b->joints_desc[J_FOOT_L].position.y;
    s->scale = kly_v3_len(kly_v3_sub(b->joints_desc[J_HEAD].position, b->joints_desc[J_FOOT_L].position));
    return s;
}

void kly_char_secondary_destroy(KlyCharSecondary *s) {
    if (!s) return;
    kly_free(s->ib);
    kly_free(s->parent);
    kly_free(s);
}

float kly_char_secondary_legs_press(const KlyCharSecondary *s) { return s ? s->press : 0.0f; }

void kly_char_secondary_reset(KlyCharSecondary *s) {
    if (s) s->started = false;
}

uint32_t kly_char_secondary_strands(const KlyCharSecondary *s) { return s ? s->strand_count : 0; }

static bool same_strands(const KlyCharSecondary *a, const KlyCharSecondary *b) {
    if (a->strand_count != b->strand_count) return false;
    for (uint32_t i = 0; i < a->strand_count; ++i)
        if (a->strands[i].count != b->strands[i].count || a->strands[i].first != b->strands[i].first) return false;
    return true;
}

static void reseat(KlyVec3 *p, const KlyVec3 *src, const float *len, const float *len0, uint32_t np, float wscale) {
    p[0] = src[0];
    for (uint32_t k = 1; k < np; ++k) {
        KlyVec3 d = kly_v3_sub(src[k], src[k - 1]);
        float l = kly_v3_len(d);
        float want = len0[k - 1] > 0 ? l * len[k - 1] / len0[k - 1] : l;
        KLY_UNUSED(wscale);
        p[k] = kly_v3_add(p[k - 1], l > 1e-9f ? kly_v3_scale(d, want / l) : d);
    }
}

bool kly_char_secondary_take_state(KlyCharSecondary *s, const KlyCharSecondary *from) {
    if (!s || !from || !from->started || !same_strands(s, from)) return false;
    for (uint32_t i = 0; i < s->strand_count; ++i) {
        SecStrand *st = &s->strands[i];
        const SecStrand *fs = &from->strands[i];
        uint32_t np = st->count + 1;
        reseat(st->p, fs->p, st->len, fs->len, np, 1.0f);
        reseat(st->prev, fs->prev, st->len, fs->len, np, 1.0f);
    }
    s->started = true;
    s->reseat = true;
    return true;
}

#define SEC_STATE_VERSION 1u

void kly_char_secondary_save(const KlyCharSecondary *s, KlyBinWriter *w) {
    kly_bin_varu(w, SEC_STATE_VERSION);
    kly_bin_u8(w, s && s->started);
    uint32_t n = s ? s->strand_count : 0;
    kly_bin_varu(w, n);
    for (uint32_t i = 0; i < n; ++i) {
        const SecStrand *st = &s->strands[i];
        kly_bin_varu(w, st->first);
        kly_bin_varu(w, st->count);
        for (uint32_t k = 0; k <= st->count; ++k) {
            const float v[6] = { st->p[k].x, st->p[k].y, st->p[k].z, st->prev[k].x, st->prev[k].y, st->prev[k].z };
            for (int c = 0; c < 6; ++c) kly_bin_f32(w, v[c]);
        }
    }
}

bool kly_char_secondary_load(KlyCharSecondary *s, KlyBinReader *r) {
    if (kly_bin_read_varu(r) != SEC_STATE_VERSION) return false;
    bool started = kly_bin_read_u8(r) != 0;
    uint64_t n = kly_bin_read_varu(r);
    if (r->failed || n > SEC_MAX_STRANDS) return false;
    SecStrand tmp[SEC_MAX_STRANDS];
    for (uint64_t i = 0; i < n; ++i) {
        tmp[i].first = (uint32_t)kly_bin_read_varu(r);
        tmp[i].count = (uint32_t)kly_bin_read_varu(r);
        if (r->failed || tmp[i].count < 1 || tmp[i].count > HAIR_BONES) return false;
        for (uint32_t k = 0; k <= tmp[i].count; ++k) {
            float v[6];
            for (int c = 0; c < 6; ++c) v[c] = kly_bin_read_f32(r);
            tmp[i].p[k] = kly_v3(v[0], v[1], v[2]);
            tmp[i].prev[k] = kly_v3(v[3], v[4], v[5]);
        }
    }
    if (r->failed || !s || n != s->strand_count) return false;
    for (uint32_t i = 0; i < s->strand_count; ++i)
        if (tmp[i].first != s->strands[i].first || tmp[i].count != s->strands[i].count) return false;
    for (uint32_t i = 0; i < s->strand_count; ++i) {
        memcpy(s->strands[i].p, tmp[i].p, sizeof tmp[i].p);
        memcpy(s->strands[i].prev, tmp[i].prev, sizeof tmp[i].prev);
    }
    s->started = started;
    return true;
}

/* ---- helpers ---- */

static KlyVec3 mat_pos(KlyMat4 m) { return kly_v3(m.m[12], m.m[13], m.m[14]); }
static KlyVec3 xform_pt(KlyMat4 m, KlyVec3 p) { return kly_mat4_mul_point(m, p); }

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

/* The leg's segments (thigh, shin, and with feet the foot and toes);
 * returns the count. */
static int leg_segs(const KlyCharSecondary *s, const KlyMat4 *models, int side, LegSeg out[4]) {
    int o = side ? J_LEG_OFFSET : 0;
    KlyVec3 hip = mat_pos(models[J_UPLEG_L + o]), knee = mat_pos(models[J_LEG_L + o]), ankle = mat_pos(models[J_FOOT_L + o]);
    out[0] = (LegSeg){ hip, knee, s->leg_r[side][0][0], s->leg_r[side][0][1], (uint32_t)(J_UPLEG_L + o) };
    out[1] = (LegSeg){ knee, ankle, s->leg_r[side][1][0], s->leg_r[side][1][1], (uint32_t)(J_LEG_L + o) };
    if (!s->feet) return 2;
    uint32_t toe_j = (uint32_t)(J_TOE_L + o);
    KlyVec3 toe = mat_pos(models[toe_j]), tip = xform_pt(kly_mat4_mul(models[toe_j], s->ib[toe_j]), s->toe_tip[side]);
    out[2] = (LegSeg){ ankle, toe, s->leg_r[side][2][0], s->leg_r[side][2][1], (uint32_t)(J_LEG_L + o) };
    out[3] = (LegSeg){ toe, tip, s->leg_r[side][3][0], s->leg_r[side][3][1], (uint32_t)(J_LEG_L + o) };
    return 4;
}

/* Deepest overlap of the two legs' segments (> 0 = overlapping by that
 * much beyond `allow`), with its points and pair. */
static float leg_contact(const KlyCharSecondary *s, const KlyMat4 *models, float allow, int *pair_l, int *pair_r, KlyVec3 *pl,
                         KlyVec3 *pr) {
    LegSeg L[4], R[4];
    int nl = leg_segs(s, models, 0, L);
    leg_segs(s, models, 1, R);
    float worst = -1e9f;
    for (int i = 0; i < nl; ++i)
        for (int k = 0; k < nl; ++k) {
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
        LegSeg L[4], R[4];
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

/* Puts a planted ankle back where the pose had it (two-bone IK from the
 * hip, the knee's bend plane the separated one), the foot keeping its
 * orientation. */
static void replant(const KlyCharSecondary *s, KlyMat4 *models, uint32_t n, int side, KlyVec3 want, KlyQuat foot_rot) {
    int o = side ? J_LEG_OFFSET : 0;
    uint32_t up = (uint32_t)(J_UPLEG_L + o), mid = (uint32_t)(J_LEG_L + o), tip = (uint32_t)(J_FOOT_L + o);
    KlyVec3 root = mat_pos(models[up]), m0 = mat_pos(models[mid]), t0 = mat_pos(models[tip]);
    KlyVec3 m1 = m0, t1 = t0;
    kly_ik_two_bone(root, &m1, &t1, want, NULL, 1.0f);
    turn_subtree(s, models, n, up, about(root, cm_quat_between(kly_v3_norm(kly_v3_sub(m0, root)), kly_v3_norm(kly_v3_sub(m1, root)))));
    KlyVec3 tr = mat_pos(models[tip]);
    turn_subtree(s, models, n, mid, about(m1, cm_quat_between(kly_v3_norm(kly_v3_sub(tr, m1)), kly_v3_norm(kly_v3_sub(t1, m1)))));
    KlyQuat now = kly_quat_norm(kly_quat_from_mat4(models[tip]));
    turn_subtree(s, models, n, tip, about(mat_pos(models[tip]), kly_quat_norm(kly_quat_mul(foot_rot, kly_quat_conj(now)))));
}

static bool separate_planted(KlyCharSecondary *s, KlyMat4 *models, uint32_t n, float allow) {
    KlyVec3 ankle[2];
    KlyQuat foot[2];
    bool planted[2];
    for (int side = 0; side < 2; ++side) {
        uint32_t f = (uint32_t)(J_FOOT_L + (side ? J_LEG_OFFSET : 0));
        ankle[side] = mat_pos(models[f]);
        foot[side] = kly_quat_norm(kly_quat_from_mat4(models[f]));
        /* near its rest height in the model: on the ground */
        planted[side] = ankle[side].y < s->ankle_rest_y + 0.03f * s->scale;
    }
    bool moved = false;
    for (int round = 0; round < 5; ++round) {
        if (!separate_legs(s, models, n, allow)) break;
        moved = true;
        bool back = false;
        for (int side = 0; side < 2; ++side) {
            uint32_t f = (uint32_t)(J_FOOT_L + (side ? J_LEG_OFFSET : 0));
            if (!planted[side] || kly_v3_dist(mat_pos(models[f]), ankle[side]) < 1e-5f) continue;
            replant(s, models, n, side, ankle[side], foot[side]);
            back = true;
        }
        if (!back) break;
    }
    /* feet that must move to clear (crossed ankles) give way at last */
    if (moved) separate_legs(s, models, n, allow);
    return moved;
}

/* ---- hair ---- */

static KlyVec3 xform(KlyMat4 m, KlyVec3 p) { return kly_mat4_mul_point(m, p); }

uint32_t kly_char_secondary_step(KlyCharSecondary *s, KlyMat4 *models, uint32_t bone_count, KlyMat4 world, float dt) {
    if (!s || !models || bone_count < s->joint_count) return 0;
    uint32_t n = s->joint_count, changed = 0;
    float allow = s->desc.leg_allow > 0 ? s->desc.leg_allow : 0.002f;
    s->press = 0;
    if (s->legs && !s->desc.no_legs) {
        float before = leg_contact(s, models, 0, NULL, NULL, NULL, NULL);
        s->press = cm_saturate(before / 0.012f);
        if (separate_planted(s, models, n, allow)) changed |= KLY_CHAR_SECONDARY_LEGS;
    }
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
        prm.stiffness = st->stiffness > 0 ? st->stiffness : s->desc.stiffness > 0 ? s->desc.stiffness : 0.06f;
        if (s->started && s->reseat) {
            /* taken from another bake: the same shape and motion, from this bake's root */
            KlyVec3 dv = kly_v3_sub(tgt[0], st->p[0]);
            for (uint32_t k = 0; k < np; ++k) st->p[k] = kly_v3_add(st->p[k], dv), st->prev[k] = kly_v3_add(st->prev[k], dv);
        }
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
    s->reseat = false;
    return changed;
}
