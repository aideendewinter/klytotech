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
 * and the last tail (a part's chain, a tail, is one too), simulated in world space (so it lags the entity's own
 * motion) with gravity, damping and a pull back to its styled shape (the
 * rigid pose riding the head), against the hair capsules moved by their
 * bones; the bones are then turned onto the simulated points.
 *
 * Live shapes. A live shape morph moves the mesh, never the bones, so the
 * bake gives each live target the change it makes to the strand rig's rest
 * and to every collider (KlyCharMorph.joint_deltas, collider_deltas); the
 * styled shape, the segment lengths, the hair and arm capsules and the
 * legs' cones are the bake's plus those deltas times the live weights
 * (set_morph_weights), and each bone's rest segment includes them (the
 * mesh's strand vertices carry the same deltas as morphs), so the hair
 * follows a fuller body as a re-bake would.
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
/* bones of one strand: a hair guide's, or a part's chain (a tail) */
#define SEC_BONES (HAIR_BONES > CHAR_PART_CHAIN_BONES ? HAIR_BONES : CHAR_PART_CHAIN_BONES)
#define SEC_MAX_COLLIDERS 16
#define SEC_MAX_BAKE_COLLIDERS 32

typedef struct SecStrand {
    uint32_t first, count; /* bones */
    float radius, stiffness;
    bool part; /* a part's chain: simulated with the hair off too */
    float len[SEC_BONES];
    /* the styled shape: bone heads and the last tip (q[count]), and the
     * bones' tails, bake space; the bake's and blended with live shapes */
    KlyVec3 q0[SEC_BONES + 1], t0[SEC_BONES], q[SEC_BONES + 1], t[SEC_BONES];
    /* the styled shape the strand is pulled to: q pushed out of the
     * blended hair colliders (q itself at the bake's weights) */
    KlyVec3 qp[SEC_BONES + 1];
    KlyVec3 p[SEC_BONES + 1], prev[SEC_BONES + 1];
} SecStrand;

/* A live shape morph that moves the strand rig or the colliders. */
typedef struct SecShape {
    uint32_t morph; /* in the bake's morphs */
    float w;
    KlyVec3 *dq, *dt;   /* per strand: count + 1 head/tip deltas, count tail deltas (NULL: none) */
    KlyCharCollider *dc; /* per bake collider (NULL: none) */
} SecShape;

#define HAIR_WIND 0.4f /* m/s2 of pull per m/s of wind */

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
    float press_region[KLY_CHAR_LEGS_PRESS_COUNT]; /* last step: per side and region of the leg */
    /* twist bones and the bend correctives: bind-space joint positions,
     * the twist bones' bind matrices, each bend's hinge and rest direction */
    KlyVec3 bpos[J_COUNT];
    KlyMat4 tw_bind[J_COUNT - J_TWIST_FIRST];
    KlyVec3 bend_h[CHAR_BEND_COUNT], bend_d[CHAR_BEND_COUNT];
    float bend[CHAR_BEND_COUNT]; /* last step's bend weights */
    /* the animated ankles' world positions last step (planted feet are
     * low and slow), with whether they are known */
    KlyVec3 ankle_prev[2];
    bool ankle_known;
    KlyVec3 wind;          /* kly_char_secondary_set_wind: m/s the hair is blown by */
    bool reseat;           /* the hair was taken from another bake: move it onto this one's roots */
    bool legs, feet, started;
    /* the bake's colliders and the live shapes that move them or the rig */
    KlyCharCollider col0[SEC_MAX_BAKE_COLLIDERS];
    uint32_t col0_count;
    SecShape *shapes;
    uint32_t shape_count, morph_count;
};

/* Hair and arm colliders, and the legs' radii, from the colliders. */
static void use_colliders(KlyCharSecondary *s, const KlyCharCollider *cols, uint32_t n) {
    bool have[2][4] = { { false } };
    s->collider_count = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const KlyCharCollider *c = &cols[i];
        if ((c->kind == KLY_CHAR_COLLIDER_HAIR || c->kind == KLY_CHAR_COLLIDER_ARM) && s->collider_count < SEC_MAX_COLLIDERS &&
            c->joint >= 0 && (uint32_t)c->joint < s->joint_count)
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
}

/* The styled shape, segment lengths and colliders at the current live
 * weights: the bake's plus each shape's deltas times its weight, summed in
 * shape order (the bake's when every weight is 0). */
static void blend(KlyCharSecondary *s) {
    for (uint32_t i = 0; i < s->strand_count; ++i) {
        SecStrand *st = &s->strands[i];
        memcpy(st->q, st->q0, sizeof st->q);
        memcpy(st->t, st->t0, sizeof st->t);
    }
    KlyCharCollider cols[SEC_MAX_BAKE_COLLIDERS];
    memcpy(cols, s->col0, sizeof(KlyCharCollider) * s->col0_count);
    for (uint32_t m = 0; m < s->shape_count; ++m) {
        const SecShape *sh = &s->shapes[m];
        if (sh->w == 0) continue;
        uint32_t at = 0;
        for (uint32_t i = 0; sh->dq && i < s->strand_count; ++i) {
            SecStrand *st = &s->strands[i];
            for (uint32_t k = 0; k <= st->count; ++k) st->q[k] = kly_v3_add(st->q[k], kly_v3_scale(sh->dq[at + k], sh->w));
            for (uint32_t k = 0; k < st->count; ++k) st->t[k] = kly_v3_add(st->t[k], kly_v3_scale(sh->dt[at + k], sh->w));
            at += st->count + 1;
        }
        for (uint32_t c = 0; sh->dc && c < s->col0_count; ++c) {
            const KlyCharCollider *d = &sh->dc[c];
            cols[c].a = kly_v3_add(cols[c].a, kly_v3_scale(d->a, sh->w));
            cols[c].b = kly_v3_add(cols[c].b, kly_v3_scale(d->b, sh->w));
            cols[c].ra += d->ra * sh->w;
            cols[c].rb += d->rb * sh->w;
        }
    }
    for (uint32_t i = 0; i < s->strand_count; ++i) {
        SecStrand *st = &s->strands[i];
        for (uint32_t k = 0; k < st->count; ++k) st->len[k] = kly_v3_len(st->t[k]);
    }
    use_colliders(s, cols, s->col0_count);
    /* Each shape's deltas are its own push of the strand off the colliders
     * it grows; summed, two shapes growing the same capsule (or a shape
     * whose push starts part way) leave the styled shape inside the blended
     * capsule, where a re-bake pushes it out. So with live shapes the
     * styled shape is pushed out of the blended hair colliders again, the
     * way a bake pushes the guides (verlet passes keeping the lengths, the
     * strand's radius): the bones turn from the blended rest onto it, and
     * the cards (blended like the rest) follow. At the bake's weights the
     * bake's own shape. */
    bool any = false;
    for (uint32_t m = 0; m < s->shape_count; ++m) any = any || s->shapes[m].w != 0;
    KlyChainCollider cc[SEC_MAX_BAKE_COLLIDERS];
    uint32_t ncc = 0;
    for (uint32_t c = 0; any && c < s->col0_count && ncc < 16; ++c)
        if (cols[c].kind == KLY_CHAR_COLLIDER_HAIR) cc[ncc++] = (KlyChainCollider){ cols[c].a, cols[c].b, cols[c].ra, cols[c].rb };
    for (uint32_t i = 0; i < s->strand_count; ++i) {
        SecStrand *st = &s->strands[i];
        memcpy(st->qp, st->q, sizeof st->qp);
        if (!any || !ncc) continue;
        KlyVec3 prev[SEC_BONES + 1];
        KlyChainParams prm = { .radius = st->radius, .iterations = 6 };
        kly_chain_reset(st->qp, prev, st->len, st->count + 1, st->q, &prm, cc, ncc);
    }
}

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
    uint32_t npts = 0;
    for (uint32_t i = 0; i < b->strand_count && s->strand_count < SEC_MAX_STRANDS; ++i) {
        const KlyCharStrand *st = &b->strands[i];
        if (st->joint_count < 1 || st->joint_count > SEC_BONES || st->first_joint + st->joint_count > b->joint_count) continue;
        SecStrand *ss = &s->strands[s->strand_count++];
        ss->first = st->first_joint, ss->count = st->joint_count, ss->radius = st->radius, ss->stiffness = st->stiffness;
        ss->part = st->part;
        for (uint32_t k = 0; k < st->joint_count; ++k) {
            const KlyCharJoint *cj = &b->joints_desc[st->first_joint + k];
            ss->q0[k] = cj->position;
            ss->t0[k] = cj->tail;
        }
        const KlyCharJoint *last = &b->joints_desc[st->first_joint + st->joint_count - 1];
        ss->q0[st->joint_count] = kly_v3_add(last->position, last->tail);
        npts += st->joint_count + 1;
    }
    s->col0_count = b->collider_count < SEC_MAX_BAKE_COLLIDERS ? b->collider_count : SEC_MAX_BAKE_COLLIDERS;
    memcpy(s->col0, b->colliders, sizeof(KlyCharCollider) * s->col0_count);
    /* the live shapes that move the rig or the colliders, at the bake's weights */
    s->morph_count = b->morph_count;
    for (uint32_t m = 0; m < b->morph_count; ++m) s->shape_count += b->morphs[m].joint_deltas || b->morphs[m].collider_deltas;
    if (s->shape_count) {
        s->shapes = kly_alloc(sizeof(SecShape) * s->shape_count);
        uint32_t n = 0;
        for (uint32_t m = 0; m < b->morph_count; ++m) {
            const KlyCharMorph *mo = &b->morphs[m];
            if (!mo->joint_deltas && !mo->collider_deltas) continue;
            SecShape *sh = &s->shapes[n++];
            memset(sh, 0, sizeof *sh);
            sh->morph = m;
            sh->w = mo->weight;
            if (mo->joint_deltas && npts) {
                sh->dq = kly_alloc(sizeof(KlyVec3) * 2 * npts);
                sh->dt = sh->dq + npts;
                uint32_t at = 0;
                for (uint32_t i = 0; i < s->strand_count; ++i) {
                    const SecStrand *st = &s->strands[i];
                    for (uint32_t k = 0; k < st->count; ++k) {
                        sh->dq[at + k] = mo->joint_deltas[st->first + k];
                        sh->dt[at + k] = mo->tail_deltas[st->first + k];
                    }
                    uint32_t last = st->first + st->count - 1;
                    sh->dq[at + st->count] = kly_v3_add(mo->joint_deltas[last], mo->tail_deltas[last]);
                    sh->dt[at + st->count] = kly_v3(0, 0, 0);
                    at += st->count + 1;
                }
            }
            if (mo->collider_deltas && s->col0_count) {
                sh->dc = kly_alloc(sizeof(KlyCharCollider) * s->col0_count);
                memcpy(sh->dc, mo->collider_deltas, sizeof(KlyCharCollider) * s->col0_count);
            }
        }
    }
    blend(s);
    for (int j = 0; j < J_COUNT; ++j) s->bpos[j] = b->joints_desc[j].position;
    for (int j = J_TWIST_FIRST; j < J_COUNT; ++j) s->tw_bind[j - J_TWIST_FIRST] = kly_mat4_inverse(s->ib[j]);
    for (uint32_t c = 0; c < CHAR_BEND_COUNT; ++c) {
        CharBend bd;
        char_bend(c, &bd);
        s->bend_h[c] = char_bend_hinge(&bd, s->bpos[bd.j], s->bpos[bd.e]);
        s->bend_d[c] = kly_v3_norm(kly_v3_sub(s->bpos[bd.e], s->bpos[bd.j]));
    }
    s->ankle_rest_y = b->joints_desc[J_FOOT_L].position.y;
    s->scale = kly_v3_len(kly_v3_sub(b->joints_desc[J_HEAD].position, b->joints_desc[J_FOOT_L].position));
    return s;
}

bool kly_char_secondary_set_morph_weights(KlyCharSecondary *s, const float *weights, uint32_t count) {
    if (!s || !weights) return false;
    bool changed = false;
    for (uint32_t m = 0; m < s->shape_count; ++m) {
        SecShape *sh = &s->shapes[m];
        if (sh->morph >= count || sh->w == weights[sh->morph]) continue;
        sh->w = weights[sh->morph];
        changed = true;
    }
    if (changed) blend(s);
    return changed;
}

void kly_char_secondary_destroy(KlyCharSecondary *s) {
    if (!s) return;
    for (uint32_t m = 0; m < s->shape_count; ++m) {
        kly_free(s->shapes[m].dq);
        kly_free(s->shapes[m].dc);
    }
    kly_free(s->shapes);
    kly_free(s->ib);
    kly_free(s->parent);
    kly_free(s);
}

float kly_char_secondary_legs_press(const KlyCharSecondary *s) { return s ? s->press : 0.0f; }

void kly_char_secondary_reset(KlyCharSecondary *s) {
    if (s) s->started = false, s->ankle_known = false;
}

uint32_t kly_char_secondary_press_weights(const KlyCharSecondary *s, float *out, uint32_t cap) {
    uint32_t n = cap < KLY_CHAR_LEGS_PRESS_COUNT ? cap : KLY_CHAR_LEGS_PRESS_COUNT;
    for (uint32_t i = 0; out && i < n; ++i) out[i] = s ? s->press_region[i] : 0.0f;
    return n;
}

uint32_t kly_char_secondary_bend_weights(const KlyCharSecondary *s, float *out, uint32_t cap) {
    uint32_t n = cap < KLY_CHAR_JOINT_BEND_COUNT ? cap : KLY_CHAR_JOINT_BEND_COUNT;
    for (uint32_t i = 0; out && i < n; ++i) out[i] = s ? s->bend[i] : 0.0f;
    return n;
}

const char *kly_char_joint_bend_name(uint32_t i) {
#define BEND_NAMES_(S)                                                                                                             \
    "jointBend." S ".elbow45", "jointBend." S ".elbow90", "jointBend." S ".elbow112", "jointBend." S ".elbow135",                \
        "jointBend." S ".knee45", "jointBend." S ".knee90", "jointBend." S ".knee112", "jointBend." S ".knee135",                \
        "jointBend." S ".shoulder45", "jointBend." S ".shoulder90",                                                                \
        "jointBend." S ".shoulder135", "jointBend." S ".hip45", "jointBend." S ".hip90", "jointBend." S ".hip135",                \
        "jointBend." S ".shoulderFront45", "jointBend." S ".shoulderFront90", "jointBend." S ".axilla", "jointBend." S ".shoulderBack45", \
        "jointBend." S ".hipOut45", "jointBend." S ".clavicle"
    static const char *const names[KLY_CHAR_JOINT_BEND_COUNT] = { BEND_NAMES_("L"), BEND_NAMES_("R") };
#undef BEND_NAMES_
    _Static_assert(KLY_CHAR_JOINT_BEND_COUNT == CHAR_BEND_COUNT, "one name per bend corrective");
    return i < KLY_CHAR_JOINT_BEND_COUNT ? names[i] : NULL;
}

const char *kly_char_legs_press_name(uint32_t i) {
    static const char *const names[KLY_CHAR_LEGS_PRESS_COUNT] = { "legsPress.L.thigh", "legsPress.L.knee", "legsPress.L.shin",
                                                                  "legsPress.R.thigh", "legsPress.R.knee", "legsPress.R.shin" };
    return i < KLY_CHAR_LEGS_PRESS_COUNT ? names[i] : NULL;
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
    s->ankle_known = from->ankle_known;
    memcpy(s->ankle_prev, from->ankle_prev, sizeof s->ankle_prev);
    return true;
}

/* 2: the ankles' last positions after the strands (1 has none) */
#define SEC_STATE_VERSION 2u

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
    kly_bin_u8(w, s && s->ankle_known);
    for (int k = 0; k < 2; ++k) {
        KlyVec3 a = s ? s->ankle_prev[k] : kly_v3(0, 0, 0);
        kly_bin_f32(w, a.x), kly_bin_f32(w, a.y), kly_bin_f32(w, a.z);
    }
}

bool kly_char_secondary_load(KlyCharSecondary *s, KlyBinReader *r) {
    uint64_t version = kly_bin_read_varu(r);
    if (version < 1 || version > SEC_STATE_VERSION) return false;
    bool started = kly_bin_read_u8(r) != 0;
    uint64_t n = kly_bin_read_varu(r);
    if (r->failed || n > SEC_MAX_STRANDS) return false;
    SecStrand tmp[SEC_MAX_STRANDS];
    for (uint64_t i = 0; i < n; ++i) {
        tmp[i].first = (uint32_t)kly_bin_read_varu(r);
        tmp[i].count = (uint32_t)kly_bin_read_varu(r);
        if (r->failed || tmp[i].count < 1 || tmp[i].count > SEC_BONES) return false;
        for (uint32_t k = 0; k <= tmp[i].count; ++k) {
            float v[6];
            for (int c = 0; c < 6; ++c) v[c] = kly_bin_read_f32(r);
            tmp[i].p[k] = kly_v3(v[0], v[1], v[2]);
            tmp[i].prev[k] = kly_v3(v[3], v[4], v[5]);
        }
    }
    bool known = false;
    KlyVec3 ankle[2] = { { 0, 0, 0 }, { 0, 0, 0 } };
    if (version >= 2) {
        known = kly_bin_read_u8(r) != 0;
        for (int k = 0; k < 2; ++k) {
            float x = kly_bin_read_f32(r), y = kly_bin_read_f32(r), z = kly_bin_read_f32(r);
            ankle[k] = kly_v3(x, y, z);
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
    s->ankle_known = known;
    memcpy(s->ankle_prev, ankle, sizeof ankle);
    return true;
}

/* ---- helpers ---- */

static KlyVec3 mat_pos(KlyMat4 m) { return kly_v3(m.m[12], m.m[13], m.m[14]); }

/* ---- contact IK at play time (KlyCharContacts) ---- */

KLY_COMPONENT_IMPL(KlyCharContacts, KLY_CHAR_CONTACTS_FIELDS)

KlyId kly_char_contacts_register(KlyEcs *ecs) {
    KlyId id = kly_component_lookup(ecs, "KlyCharContacts");
    if (!id) id = kly_register(ecs, KlyCharContacts);
    else KlyCharContacts__kly_type = (KlyTypeId)id;
    return id;
}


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

/* Turns a leg about its hip-to-ankle axis (the knee swings, the ankle
 * stays), the foot keeping its orientation. */
static void swivel_leg(const KlyCharSecondary *s, KlyMat4 *models, uint32_t n, int side, float angle) {
    int o = side ? J_LEG_OFFSET : 0;
    uint32_t up = (uint32_t)(J_UPLEG_L + o), tip = (uint32_t)(J_FOOT_L + o);
    KlyVec3 hip = mat_pos(models[up]), axis = kly_v3_sub(mat_pos(models[tip]), hip);
    float al = kly_v3_len(axis);
    if (al < 1e-6f) return;
    KlyQuat foot = kly_quat_norm(kly_quat_from_mat4(models[tip]));
    turn_subtree(s, models, n, up, about(hip, cm_quat_axis_angle(kly_v3_scale(axis, 1.0f / al), angle)));
    KlyQuat now = kly_quat_norm(kly_quat_from_mat4(models[tip]));
    turn_subtree(s, models, n, tip, about(mat_pos(models[tip]), kly_quat_norm(kly_quat_mul(foot, kly_quat_conj(now)))));
}

static void swivel_both(const KlyCharSecondary *s, KlyMat4 *models, uint32_t n, float angle) {
    swivel_leg(s, models, n, 0, angle);
    swivel_leg(s, models, n, 1, angle);
}

/* Crossed shins over planted feet: both knees swing about their legs'
 * hip-to-ankle axes in the same sense (one shin passes in front of the
 * other) by the least angle that clears them, the ankles and feet where
 * they were (two-bone IK's free parameter). Returns whether that cleared
 * the legs; otherwise the pose is left as it was. */
static bool swivel_apart(const KlyCharSecondary *s, KlyMat4 *models, uint32_t n, float allow, KlyMat4 *keep) {
    float pen0 = leg_contact(s, models, allow, NULL, NULL, NULL, NULL);
    if (pen0 <= 1e-5f) return true;
    memcpy(keep, models, sizeof(KlyMat4) * n);
    float best_sign = 0, best_pen = pen0;
    for (int sg = -1; sg <= 1; sg += 2) {
        swivel_both(s, models, n, 0.15f * (float)sg);
        float pen = leg_contact(s, models, allow, NULL, NULL, NULL, NULL);
        memcpy(models, keep, sizeof(KlyMat4) * n);
        if (pen < best_pen) best_pen = pen, best_sign = (float)sg;
    }
    if (best_sign == 0) return false;
    /* the least angle (up to 0.9 rad) that clears: bisection */
    float lo = 0, hi = 0.9f;
    swivel_both(s, models, n, hi * best_sign);
    bool clears = leg_contact(s, models, allow, NULL, NULL, NULL, NULL) <= 1e-5f;
    memcpy(models, keep, sizeof(KlyMat4) * n);
    if (!clears) return false;
    for (int it = 0; it < 12; ++it) {
        float mid = 0.5f * (lo + hi);
        swivel_both(s, models, n, mid * best_sign);
        bool ok = leg_contact(s, models, allow, NULL, NULL, NULL, NULL) <= 1e-5f;
        memcpy(models, keep, sizeof(KlyMat4) * n);
        if (ok) hi = mid;
        else lo = mid;
    }
    swivel_both(s, models, n, hi * best_sign);
    return true;
}

/* Planted feet: an ankle low in the model (within 4% of the body's height
 * of its rest height) and slow in the world (under 15% of the body's
 * height per second since the last step; the height alone on a first
 * step or after a cut, kly_char_secondary_reset). */
static void planted_feet(KlyCharSecondary *s, const KlyMat4 *models, KlyMat4 world, float dt, bool planted[2]) {
    float wscale = kly_v3_len(kly_v3(world.m[0], world.m[1], world.m[2]));
    for (int side = 0; side < 2; ++side) {
        uint32_t f = (uint32_t)(J_FOOT_L + (side ? J_LEG_OFFSET : 0));
        KlyVec3 at = mat_pos(models[f]), wa = kly_mat4_mul_point(world, at);
        bool low = at.y < s->ankle_rest_y + 0.04f * s->scale;
        bool slow = true;
        if (s->ankle_known && dt > 0) slow = kly_v3_dist(wa, s->ankle_prev[side]) / dt < 0.15f * s->scale * (wscale > 0 ? wscale : 1.0f);
        planted[side] = low && slow;
        s->ankle_prev[side] = wa;
    }
    s->ankle_known = true;
}

static bool separate_planted(KlyCharSecondary *s, KlyMat4 *models, uint32_t n, float allow, const bool planted[2]) {
    KlyVec3 ankle[2];
    KlyQuat foot[2];
    for (int side = 0; side < 2; ++side) {
        uint32_t f = (uint32_t)(J_FOOT_L + (side ? J_LEG_OFFSET : 0));
        ankle[side] = mat_pos(models[f]);
        foot[side] = kly_quat_norm(kly_quat_from_mat4(models[f]));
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
    /* still crossed with both feet planted (crossed ankles): the knees
     * swing past each other over the planted feet; feet that can't stay
     * (foot on foot) give way at last */
    if (moved && planted[0] && planted[1] && leg_contact(s, models, allow, NULL, NULL, NULL, NULL) > 1e-5f) {
        KlyMat4 *keep = kly_alloc(sizeof(KlyMat4) * n);
        swivel_apart(s, models, n, allow, keep);
        kly_free(keep);
    }
    if (moved) separate_legs(s, models, n, allow);
    return moved;
}

/* Where along a leg a contact is (0 the hip, 1 the knee, 2 the ankle;
 * the foot counts as the ankle) and how much each region (thigh, knee,
 * shin) takes of it: hats over 0.45, 1 and 1.55 that sum to one. */
static void press_regions(float at, float w[3]) {
    float t = cm_saturate((at - 0.45f) / 0.55f), k = cm_saturate((at - 1.0f) / 0.55f);
    w[0] = 1.0f - t;
    w[1] = at <= 1.0f ? t : 1.0f - k;
    w[2] = k;
}

/* Every overlapping pair of the posed legs drives the pressed corrective
 * where it is on each leg (each region 0..1: the overlap over 12 mm). */
static void press_weights(KlyCharSecondary *s, const KlyMat4 *models) {
    LegSeg L[4], R[4];
    int nl = leg_segs(s, models, 0, L);
    leg_segs(s, models, 1, R);
    memset(s->press_region, 0, sizeof s->press_region);
    for (int i = 0; i < nl; ++i)
        for (int k = 0; k < nl; ++k) {
            float sp, tp;
            seg_seg(L[i].a, L[i].b, R[k].a, R[k].b, &sp, &tp);
            KlyVec3 a = kly_v3_lerp(L[i].a, L[i].b, sp), b = kly_v3_lerp(R[k].a, R[k].b, tp);
            float pen = cm_lerp(L[i].ra, L[i].rb, sp) + cm_lerp(R[k].ra, R[k].rb, tp) - kly_v3_dist(a, b);
            if (pen <= 0) continue;
            float w = cm_saturate(pen / 0.012f), rl[3], rr[3];
            press_regions(i == 0 ? sp : i == 1 ? 1.0f + sp : 2.0f, rl);
            press_regions(k == 0 ? tp : k == 1 ? 1.0f + tp : 2.0f, rr);
            for (int r = 0; r < 3; ++r) {
                s->press_region[r] = fmaxf(s->press_region[r], w * rl[r]);
                s->press_region[3 + r] = fmaxf(s->press_region[3 + r], w * rr[r]);
            }
        }
}

/* ---- twist and bends ---- */

/* The rotation a bone gives the skin (bind space to model space). */
static KlyQuat skin_rot(const KlyCharSecondary *s, const KlyMat4 *models, int j) {
    return kly_quat_norm(kly_quat_from_mat4(kly_mat4_mul(models[j], s->ib[j])));
}

/* The twist of q about the unit axis a (q = swing * twist). */
static KlyQuat twist_about(KlyQuat q, KlyVec3 a) {
    float d = q.x * a.x + q.y * a.y + q.z * a.z;
    KlyQuat t = { a.x * d, a.y * d, a.z * d, q.w };
    float l = sqrtf(t.x * t.x + t.y * t.y + t.z * t.z + t.w * t.w);
    if (l < 1e-8f) return kly_quat_identity();
    return (KlyQuat){ t.x / l, t.y / l, t.z / l, t.w / l };
}

/* Each twist bone onto its limb's twist (kly/char_anim.h): the forearm's
 * wrist end takes the hand's twist about the forearm; its elbow end, the
 * upper arm's and the thigh's undo their bone's twist against the upper
 * arm, the shoulder or the hips, each about the limb's axis through its
 * joint. */
static uint32_t drive_twists(const KlyCharSecondary *s, KlyMat4 *models) {
    /* twist bone, limb bone, the bone it twists against, the limb's far
     * joint, whether it takes that bone's twist (else it undoes its own) */
    static const int8_t tw[8][5] = {
        { J_FOREARM_TWIST_L, J_FOREARM_L, J_HAND_L, J_HAND_L, 1 }, { J_ARM_TWIST_L, J_ARM_L, J_SHOULDER_L, J_FOREARM_L, 0 },
        { J_UPLEG_TWIST_L, J_UPLEG_L, J_HIPS, J_LEG_L, 0 },        { J_FOREARM_TWIST_R, J_FOREARM_R, J_HAND_R, J_HAND_R, 1 },
        { J_ARM_TWIST_R, J_ARM_R, J_SHOULDER_R, J_FOREARM_R, 0 },  { J_UPLEG_TWIST_R, J_UPLEG_R, J_HIPS, J_LEG_R, 0 },
        { J_ELBOW_TWIST_L, J_FOREARM_L, J_ARM_L, J_HAND_L, 0 },    { J_ELBOW_TWIST_R, J_FOREARM_R, J_ARM_R, J_HAND_R, 0 },
    };
    uint32_t changed = 0;
    for (int i = 0; i < 8; ++i) {
        int t = tw[i][0], limb = tw[i][1], ref = tw[i][2], far = tw[i][3];
        bool take = tw[i][4] != 0;
        KlyQuat ql = skin_rot(s, models, limb), qr = skin_rot(s, models, ref);
        KlyQuat rel = take ? kly_quat_mul(kly_quat_conj(ql), qr) : kly_quat_mul(kly_quat_conj(qr), ql);
        KlyQuat q = twist_about(rel, kly_v3_norm(kly_v3_sub(s->bpos[far], s->bpos[limb])));
        if (q.w < 0) q = (KlyQuat){ -q.x, -q.y, -q.z, -q.w };
        if (!take) q = kly_quat_conj(q);
        KlyVec3 pv = s->bpos[limb];
        KlyMat4 m = kly_mat4_mul(kly_mat4_translate(pv), kly_mat4_mul(kly_mat4_from_quat(q), kly_mat4_translate(kly_v3_neg(pv))));
        KlyMat4 out = kly_mat4_mul(kly_mat4_mul(kly_mat4_mul(models[limb], s->ib[limb]), m), s->tw_bind[t - J_TWIST_FIRST]);
        if (memcmp(&out, &models[t], sizeof out) != 0) changed = KLY_CHAR_SECONDARY_TWIST;
        models[t] = out;
    }
    return changed;
}

/* The shoulder girdle follows the arm (the scapulohumeral rhythm): the
 * arm's elevation e in its spine's frame (0 hanging, pi overhead) raises
 * the clavicle by char_shoulder_rise(e), less what the pose already raised
 * it, and an arm reaching forward turns it forward too; the arm keeps its
 * direction, carried (with everything below it) by the clavicle's turn of
 * its joint. A function of the pose. */
float char_shoulder_rise(float e) {
    /* nothing up to the rest pose's 45 degrees, then a soft knee into a
     * third of the further elevation */
    const float e0 = 0.25f * KLY_PI, w = 0.5236f, k = 0.27f;
    float x = e - e0;
    if (x <= 0) return 0;
    return k * (x < w ? x * x / (2.0f * w) : x - 0.5f * w);
}

static uint32_t shoulder_rhythm(const KlyCharSecondary *s, KlyMat4 *models, uint32_t n) {
    uint32_t changed = 0;
    KlyQuat qp = skin_rot(s, models, J_SPINE2), qpi = kly_quat_conj(qp);
    for (int side = 0; side < 2; ++side) {
        int o = side ? J_SIDE_OFFSET : 0, sh = J_SHOULDER_L + o, arm = J_ARM_L + o, fore = J_FOREARM_L + o;
        KlyVec3 d0 = kly_v3_norm(kly_v3_sub(s->bpos[fore], s->bpos[arm])), c0 = kly_v3_norm(kly_v3_sub(s->bpos[arm], s->bpos[sh]));
        KlyVec3 d = kly_quat_rotate(qpi, kly_quat_rotate(skin_rot(s, models, arm), d0));
        KlyVec3 c = kly_quat_rotate(qpi, kly_quat_rotate(skin_rot(s, models, sh), c0));
        /* the elevation over the bind pose's (45 degrees, give or take
         * the posture), from 45 */
        float e = cm_acos(cm_clamp(-d.y, -1.0f, 1.0f)) - cm_acos(cm_clamp(-d0.y, -1.0f, 1.0f)) + 0.25f * KLY_PI;
        /* the clavicle's own elevation in the pose, above its rest's */
        float hc = sqrtf(c.x * c.x + c.z * c.z), hc0 = sqrtf(c0.x * c0.x + c0.z * c0.z);
        float have = cm_atan2(c.y, hc) - cm_atan2(c0.y, hc0);
        float up = char_shoulder_rise(e) - cm_pos(have);
        float fwd = 0.22f * cm_pos(d.z - d0.z) * cm_smoothstep(0.25f * KLY_PI, 0.6f * KLY_PI, e);
        /* (the ramp starts smoothly at the rest pose: a turn of a hundred
         * thousandth of a radian is none) */
        if (up <= 1e-5f && fwd <= 1e-5f) continue;
        KlyVec3 ae = kly_v3_cross(c, kly_v3(0, 1, 0)), ap = kly_v3_cross(c, kly_v3(0, 0, 1));
        float le = kly_v3_len(ae), lp = kly_v3_len(ap);
        KlyQuat q = kly_quat_identity();
        if (up > 0 && le > 1e-5f) q = cm_quat_axis_angle(kly_v3_scale(ae, 1.0f / le), up);
        if (fwd > 0 && lp > 1e-5f) q = kly_quat_mul(cm_quat_axis_angle(kly_v3_scale(ap, 1.0f / lp), fwd), q);
        /* into the model frame (the spine's turn) */
        KlyQuat qm = kly_quat_norm(kly_quat_mul(qp, kly_quat_mul(q, qpi)));
        KlyVec3 pivot = mat_pos(models[sh]), pa = mat_pos(models[arm]);
        models[sh] = kly_mat4_mul(about(pivot, qm), models[sh]);
        KlyVec3 delta = kly_v3_sub(kly_v3_add(pivot, kly_quat_rotate(qm, kly_v3_sub(pa, pivot))), pa);
        KlyMat4 t = kly_mat4_translate(delta);
        for (uint32_t j = (uint32_t)arm; j < n; ++j)
            if (descends(s, j, (uint32_t)arm)) models[j] = kly_mat4_mul(t, models[j]);
        changed = KLY_CHAR_SECONDARY_SHOULDERS;
    }
    return changed;
}

/* Each bend corrective's weight: the swing of its bone against the one
 * above (the bone's rest direction turned by the pose; its twist about
 * itself left out), by its angle, signed by the side of the corrective's
 * plane it turns to, placed among its direction's samples
 * (char_bend_weight), and scaled by the square of the cosine between the
 * swing's axis and the corrective's hinge: whole for a bend in its plane,
 * none for one across it (the arm raised forward drives no side raise),
 * a share for a bend between two planes (the hinges of the arm's
 * directions are at right angles: a diagonal raise is shared between the
 * side's and the front's correctives, their shares adding up to one).
 * Continuous: the axis is only undefined with no swing (no weight) or the
 * bone turned right round. */
float char_bend_swing_weight(const CharBend *bd, KlyVec3 h, KlyVec3 d0, KlyVec3 d1) {
    KlyVec3 x = kly_v3_cross(d0, d1);
    float l2 = kly_v3_dot(x, x);
    if (!(l2 > 1e-12f)) return kly_v3_dot(d0, d1) > 0 ? char_bend_weight(bd, 0.0f) : 0.0f;
    float l = sqrtf(l2), ch = kly_v3_dot(x, h) / l;
    float ang = cm_atan2(l, kly_v3_dot(d0, d1));
    return char_bend_weight(bd, ch < 0 ? -ang : ang) * ch * ch;
}
float char_axilla_weight(float e) {
    /* none at the rest pose's 45 degrees, full from 105 (the arm out to
     * the side at 90 has most of it) */
    return cm_smoothstep(0.25f * KLY_PI, 0.5833f * KLY_PI, e);
}

/* The arm's elevation (0 hanging, pi overhead) in its spine's frame, as
 * the shoulder rhythm measures it. */
static float arm_elevation(const KlyCharSecondary *s, const KlyMat4 *models, int side) {
    int o = side ? J_SIDE_OFFSET : 0, arm = J_ARM_L + o, fore = J_FOREARM_L + o;
    KlyQuat qpi = kly_quat_conj(skin_rot(s, models, J_SPINE2));
    KlyVec3 d0 = kly_v3_norm(kly_v3_sub(s->bpos[fore], s->bpos[arm]));
    KlyVec3 d = kly_quat_rotate(qpi, kly_quat_rotate(skin_rot(s, models, arm), d0));
    return cm_acos(cm_clamp(-d.y, -1.0f, 1.0f)) - cm_acos(cm_clamp(-d0.y, -1.0f, 1.0f)) + 0.25f * KLY_PI;
}

static void bend_weights(KlyCharSecondary *s, const KlyMat4 *models) {
    for (uint32_t c = 0; c < CHAR_BEND_COUNT; ++c) {
        CharBend bd;
        char_bend(c, &bd);
        if (bd.kind == CB_AXILLA) {
            s->bend[c] = char_axilla_weight(arm_elevation(s, models, c >= CHAR_BEND_SIDE));
            continue;
        }
        KlyQuat rel = kly_quat_mul(kly_quat_conj(skin_rot(s, models, bd.frame)), skin_rot(s, models, bd.root));
        KlyVec3 h = s->bend_h[c], d0 = s->bend_d[c], d1 = kly_quat_rotate(rel, d0);
        if (bd.kind != CB_TUBE) {
            /* (the clavicle: its rise, the rhythm's, in the plane) */
            d1 = kly_v3_sub(d1, kly_v3_scale(h, kly_v3_dot(h, d1)));
            s->bend[c] = char_bend_weight(&bd, cm_atan2(kly_v3_dot(kly_v3_cross(d0, d1), h), kly_v3_dot(d0, d1)));
            continue;
        }
        s->bend[c] = char_bend_swing_weight(&bd, h, d0, d1);
    }
}

/* ---- hair ---- */

static KlyVec3 xform(KlyMat4 m, KlyVec3 p) { return kly_mat4_mul_point(m, p); }

/* One tick: the shoulder rhythm first (a function of the pose's arms),
 * then the contact IK (so a held hand is held where the risen shoulder
 * reaches from, and stays put), the legs, the twists, the bends' weights
 * and the hair. */
static uint32_t secondary_step(KlyCharSecondary *s, KlyCharContacts *contacts, KlyMat4 *models, uint32_t bone_count, KlyMat4 world,
                               float dt) {
    if (!s || !models || bone_count < s->joint_count) return 0;
    uint32_t n = s->joint_count, changed = 0;
    float allow = s->desc.leg_allow > 0 ? s->desc.leg_allow : 0.002f;
    s->press = 0;
    memset(s->press_region, 0, sizeof s->press_region);
    if (!s->desc.no_shoulders) changed |= shoulder_rhythm(s, models, n);
    if (contacts) changed |= kly_char_secondary_contacts(s, contacts, models, n, world);
    if (s->legs && !s->desc.no_legs) {
        bool planted[2];
        planted_feet(s, models, world, dt, planted);
        float before = leg_contact(s, models, 0, NULL, NULL, NULL, NULL);
        s->press = cm_saturate(before / 0.012f);
        if (s->press > 0) press_weights(s, models);
        if (separate_planted(s, models, n, allow, planted)) changed |= KLY_CHAR_SECONDARY_LEGS;
    }
    changed |= drive_twists(s, models);
    bend_weights(s, models);
    /* the strands: the hair's unless it is off, the parts' chains always */
    bool any_strand = false;
    for (uint32_t i = 0; i < s->strand_count; ++i) any_strand = any_strand || !s->desc.no_hair || s->strands[i].part;
    if (!any_strand) return changed;
    /* colliders in world space, moved by their bones */
    float wscale = kly_v3_len(kly_v3(world.m[0], world.m[1], world.m[2]));
    KlyChainCollider cc[SEC_MAX_COLLIDERS];
    for (uint32_t c = 0; c < s->collider_count; ++c) {
        const KlyCharCollider *k = &s->colliders[c];
        KlyMat4 m = kly_mat4_mul(world, kly_mat4_mul(models[k->joint], s->ib[k->joint]));
        cc[c] = (KlyChainCollider){ xform(m, k->a), xform(m, k->b), k->ra * wscale, k->rb * wscale };
    }
    float g = s->desc.gravity > 0 ? s->desc.gravity : 9.81f;
    /* the wind pulls the hair along it (drag on thin strands, a fraction
     * of gravity in a stiff breeze) */
    KlyVec3 grav = kly_v3(s->wind.x * HAIR_WIND * dt * dt, -g * dt * dt, s->wind.z * HAIR_WIND * dt * dt);
    KlyChainParams prm = { .damping = s->desc.damping > 0 ? s->desc.damping : 0.12f,
                           .stiffness = s->desc.stiffness > 0 ? s->desc.stiffness : 0.06f, .iterations = 4 };
    KlyMat4 inv_world = kly_mat4_inverse(world);
    for (uint32_t i = 0; i < s->strand_count; ++i) {
        SecStrand *st = &s->strands[i];
        if (s->desc.no_hair && !st->part) continue;
        uint32_t np = st->count + 1;
        /* the styled shape riding the head: each bone's skinning matrix on
         * its rest head (the last bone's on the tip), the rest blended with
         * the live shapes like the mesh */
        KlyMat4 skin[SEC_BONES], orig[SEC_BONES];
        KlyVec3 tgt[SEC_BONES + 1];
        float len[SEC_BONES];
        for (uint32_t k = 0; k < st->count; ++k) {
            uint32_t j = st->first + k;
            orig[k] = models[j];
            skin[k] = kly_mat4_mul(models[j], s->ib[j]);
            tgt[k] = xform(world, xform(skin[k], st->qp[k]));
            len[k] = st->len[k] * wscale;
        }
        tgt[st->count] = xform(world, xform(skin[st->count - 1], st->qp[st->count]));
        prm.radius = st->radius * wscale;
        prm.stiffness = st->stiffness > 0 ? st->stiffness : s->desc.stiffness > 0 ? s->desc.stiffness : 0.06f;
        /* hanging hair (the styles without a spring of their own: long
         * hair, locs, braids, twists): its style is the shape it hangs in
         * at rest, gravity already in it. The pull back to the style
         * holds it against the rest's gravity carried with the head (an
         * upright head: the style alone), and the roots more than the
         * tips; only the turn of gravity from there moves it. The head
         * upside down, it falls past the head (a pull as strong at the
         * tips against all of gravity would hold the style: gravity moves
         * a point only g dt^2 / stiffness, some 4.5 cm, from it). */
        static const float hang[HAIR_BONES + 1] = { 1.0f, 0.5f, 0.25f, 0.1f, 0.1f };
        KlyVec3 gs = grav;
        if (!(st->stiffness > 0)) {
            prm.stiffness_along = hang;
            KlyMat4 hm = kly_mat4_mul(world, skin[0]);
            KlyVec3 rest_down = kly_v3_sub(xform(hm, kly_v3(0, -1, 0)), xform(hm, kly_v3(0, 0, 0)));
            float rl = kly_v3_len(rest_down);
            if (rl > 1e-9f) gs = kly_v3_sub(grav, kly_v3_scale(rest_down, g * dt * dt / rl));
        } else prm.stiffness_along = NULL;
        if (s->started && s->reseat) {
            /* taken from another bake: the same shape and motion, from this bake's root */
            KlyVec3 dv = kly_v3_sub(tgt[0], st->p[0]);
            for (uint32_t k = 0; k < np; ++k) st->p[k] = kly_v3_add(st->p[k], dv), st->prev[k] = kly_v3_add(st->prev[k], dv);
        }
        if (!s->started) kly_chain_reset(st->p, st->prev, len, np, tgt, &prm, cc, s->collider_count);
        else kly_chain_step(st->p, st->prev, len, np, tgt[0], tgt, gs, &prm, cc, s->collider_count);
        /* bones onto the points, root first: each bone's rest segment (its
         * head and the next one's, live shapes blended in, which the mesh's
         * strand vertices are deformed with) turned onto the simulated
         * segment, its head where the bone before puts it */
        KlyVec3 head = xform(skin[0], st->q[0]);
        for (uint32_t k = 0; k < st->count; ++k) {
            uint32_t j = st->first + k;
            KlyVec3 h0 = xform(skin[k], st->q[k]), t0 = xform(skin[k], st->q[k + 1]);
            KlyVec3 want = kly_v3_sub(xform(inv_world, st->p[k + 1]), xform(inv_world, st->p[k]));
            KlyVec3 have = kly_v3_sub(t0, h0);
            KlyQuat q = kly_quat_identity();
            if (kly_v3_len2(want) >= 1e-14f && kly_v3_len2(have) >= 1e-14f) q = cm_quat_between(kly_v3_norm(have), kly_v3_norm(want));
            KlyMat4 m = kly_mat4_mul(kly_mat4_translate(head), kly_mat4_mul(kly_mat4_from_quat(q), kly_mat4_translate(kly_v3_neg(h0))));
            models[j] = kly_mat4_mul(m, orig[k]);
            head = xform(m, t0);
            if (memcmp(&models[j], &orig[k], sizeof(KlyMat4)) != 0) changed |= KLY_CHAR_SECONDARY_HAIR;
        }
    }
    s->started = true;
    s->reseat = false;
    return changed;
}

uint32_t kly_char_secondary_step(KlyCharSecondary *s, KlyMat4 *models, uint32_t bone_count, KlyMat4 world, float dt) {
    return secondary_step(s, NULL, models, bone_count, world, dt);
}

uint32_t kly_char_secondary_step_contacts(KlyCharSecondary *s, KlyCharContacts *c, KlyMat4 *models, uint32_t bone_count, KlyMat4 world,
                                          float dt) {
    return secondary_step(s, c, models, bone_count, world, dt);
}

uint32_t kly_char_secondary_contacts(const KlyCharSecondary *s, KlyCharContacts *c, KlyMat4 *models, uint32_t n, KlyMat4 world) {
    if (!s || !c || n < J_COUNT || n > s->joint_count) return 0;
    static const int up[4] = { J_UPLEG_L, J_UPLEG_L + J_LEG_OFFSET, J_ARM_L, J_ARM_L + J_SIDE_OFFSET };
    static const int mid[4] = { J_LEG_L, J_LEG_L + J_LEG_OFFSET, J_FOREARM_L, J_FOREARM_L + J_SIDE_OFFSET };
    static const int tip[4] = { J_FOOT_L, J_FOOT_L + J_LEG_OFFSET, J_HAND_L, J_HAND_L + J_SIDE_OFFSET };
    float w[4] = { c->left_foot, c->right_foot, c->left_hand, c->right_hand };
    KlyVec3 *held[4] = { &c->held_left_foot, &c->held_right_foot, &c->held_left_hand, &c->held_right_hand };
    uint32_t moved = 0;
    KlyMat4 inv_world = kly_mat4_inverse(world);
    for (int l = 0; l < 4; ++l) {
        uint32_t bit = 1u << l;
        if (!(w[l] > 0)) {
            c->holding &= ~bit;
            continue;
        }
        uint32_t u = (uint32_t)up[l], m = (uint32_t)mid[l], t = (uint32_t)tip[l];
        KlyVec3 root = mat_pos(models[u]), m0 = mat_pos(models[m]), t0 = mat_pos(models[t]);
        /* the weight rose from 0: hold where the tip is now */
        if (!(c->holding & bit)) {
            *held[l] = kly_mat4_mul_point(world, t0);
            c->holding |= bit;
        }
        KlyVec3 want = kly_v3_lerp(t0, kly_mat4_mul_point(inv_world, *held[l]), w[l] < 1 ? w[l] : 1.0f);
        if (kly_v3_dist(want, t0) < 1e-7f) continue;
        /* two-bone IK, as replant: the bend plane kept, the tip's
         * orientation too, whatever hangs below riding along */
        KlyQuat tip_rot = kly_quat_norm(kly_quat_from_mat4(models[t]));
        KlyVec3 m1 = m0, t1 = t0;
        kly_ik_two_bone(root, &m1, &t1, want, NULL, 1.0f);
        turn_subtree(s, models, n, u, about(root, cm_quat_between(kly_v3_norm(kly_v3_sub(m0, root)), kly_v3_norm(kly_v3_sub(m1, root)))));
        KlyVec3 tr = mat_pos(models[t]);
        turn_subtree(s, models, n, m, about(m1, cm_quat_between(kly_v3_norm(kly_v3_sub(tr, m1)), kly_v3_norm(kly_v3_sub(t1, m1)))));
        KlyQuat now = kly_quat_norm(kly_quat_from_mat4(models[t]));
        turn_subtree(s, models, n, t, about(mat_pos(models[t]), kly_quat_norm(kly_quat_mul(tip_rot, kly_quat_conj(now)))));
        moved = KLY_CHAR_SECONDARY_CONTACTS;
    }
    return moved;
}

void kly_char_secondary_set_wind(KlyCharSecondary *s, KlyVec3 wind) {
    if (s) s->wind = wind;
}
