/* The parametric body: joints, landmarks and a field of smooth-union shape
 * primitives (round cones, ellipsoids, rounded boxes), all functions of the
 * shape parameter vector. The template is fitted to this field at the
 * defaults, and every morph target is the template refitted to the field
 * at one parameter's extreme, so all shapes share one topology.
 *
 * Proportions are for a 1.72 m stature with a stylized head (about 6.6
 * heads tall); the bake rescales to the height parameter. Presentation
 * shifts frame proportions, face structure and the usual fat/muscle
 * placement between the bases, and nothing else: chest form, genitals,
 * height and every other parameter stay independent of it. */
#include "character_internal.h"

const int8_t char_joint_parent[J_COUNT] = {
    [J_ROOT] = -1, [J_HIPS] = J_ROOT, [J_SPINE] = J_HIPS, [J_SPINE1] = J_SPINE, [J_SPINE2] = J_SPINE1,
    [J_NECK] = J_SPINE2, [J_HEAD] = J_NECK, [J_JAW] = J_HEAD, [J_EYE_L] = J_HEAD, [J_EYE_R] = J_HEAD,
#define ARM_PARENTS_(S)                                                                                     \
    [J_SHOULDER_##S] = J_SPINE2, [J_ARM_##S] = J_SHOULDER_##S, [J_FOREARM_##S] = J_ARM_##S,                 \
    [J_HAND_##S] = J_FOREARM_##S, [J_THUMB1_##S] = J_HAND_##S, [J_THUMB2_##S] = J_THUMB1_##S,               \
    [J_THUMB3_##S] = J_THUMB2_##S, [J_INDEX1_##S] = J_HAND_##S, [J_INDEX2_##S] = J_INDEX1_##S,              \
    [J_INDEX3_##S] = J_INDEX2_##S, [J_MIDDLE1_##S] = J_HAND_##S, [J_MIDDLE2_##S] = J_MIDDLE1_##S,           \
    [J_MIDDLE3_##S] = J_MIDDLE2_##S, [J_RING1_##S] = J_HAND_##S, [J_RING2_##S] = J_RING1_##S,               \
    [J_RING3_##S] = J_RING2_##S, [J_PINKY1_##S] = J_HAND_##S, [J_PINKY2_##S] = J_PINKY1_##S,                \
    [J_PINKY3_##S] = J_PINKY2_##S,
    ARM_PARENTS_(L) ARM_PARENTS_(R)
#undef ARM_PARENTS_
    [J_UPLEG_L] = J_HIPS, [J_LEG_L] = J_UPLEG_L, [J_FOOT_L] = J_LEG_L, [J_TOE_L] = J_FOOT_L,
    [J_UPLEG_R] = J_HIPS, [J_LEG_R] = J_UPLEG_R, [J_FOOT_R] = J_LEG_R, [J_TOE_R] = J_FOOT_R,
    [J_ARM_TWIST_L] = J_ARM_L, [J_FOREARM_TWIST_L] = J_FOREARM_L, [J_ARM_TWIST_R] = J_ARM_R,
    [J_FOREARM_TWIST_R] = J_FOREARM_R, [J_UPLEG_TWIST_L] = J_UPLEG_L, [J_UPLEG_TWIST_R] = J_UPLEG_R,
    [J_ELBOW_TWIST_L] = J_FOREARM_L, [J_ELBOW_TWIST_R] = J_FOREARM_R,
};

const char *const char_joint_names[J_COUNT] = {
    "Root", "Hips", "Spine", "Spine1", "Spine2", "Neck", "Head", "Jaw", "LeftEye", "RightEye",
#define ARM_NAMES_(S)                                                                                       \
    S "Shoulder", S "Arm", S "ForeArm", S "Hand", S "HandThumb1", S "HandThumb2", S "HandThumb3",           \
        S "HandIndex1", S "HandIndex2", S "HandIndex3", S "HandMiddle1", S "HandMiddle2", S "HandMiddle3",  \
        S "HandRing1", S "HandRing2", S "HandRing3", S "HandPinky1", S "HandPinky2", S "HandPinky3",
    ARM_NAMES_("Left") ARM_NAMES_("Right")
#undef ARM_NAMES_
    "LeftUpLeg", "LeftLeg", "LeftFoot", "LeftToeBase", "RightUpLeg", "RightLeg", "RightFoot", "RightToeBase",
    "LeftArmTwist", "LeftForeArmTwist", "RightArmTwist", "RightForeArmTwist", "LeftUpLegTwist", "RightUpLegTwist",
    "LeftElbowTwist", "RightElbowTwist",
};

int32_t char_joint_mirror(int32_t j) {
    if (j == J_EYE_L) return J_EYE_R;
    if (j == J_EYE_R) return J_EYE_L;
    if (j >= J_SHOULDER_L && j < J_SHOULDER_R) return j + J_SIDE_OFFSET;
    if (j >= J_SHOULDER_R && j < J_UPLEG_L) return j - J_SIDE_OFFSET;
    if (j >= J_UPLEG_L && j < J_UPLEG_R) return j + J_LEG_OFFSET;
    if (j >= J_UPLEG_R && j <= J_TOE_R) return j - J_LEG_OFFSET;
    if (j == J_ARM_TWIST_L || j == J_FOREARM_TWIST_L) return j + 2;
    if (j == J_ARM_TWIST_R || j == J_FOREARM_TWIST_R) return j - 2;
    if (j == J_UPLEG_TWIST_L) return J_UPLEG_TWIST_R;
    if (j == J_UPLEG_TWIST_R) return J_UPLEG_TWIST_L;
    if (j == J_ELBOW_TWIST_L) return J_ELBOW_TWIST_R;
    if (j == J_ELBOW_TWIST_R) return J_ELBOW_TWIST_L;
    return j;
}

bool char_joint_below(int32_t bone, int32_t root) {
    for (int32_t j = bone; j >= 0 && j < J_COUNT; j = char_joint_parent[j])
        if (j == root) return true;
    return false;
}

void char_bend(uint32_t i, CharBend *out) {
    const float D = KLY_DEG2RAD;
    /* root, frame, a, j, e, toward, radius, keep_torso, torso, kind, angle, lo, hi, fade */
#define ELBOW_ J_FOREARM_L, J_ARM_L, J_ARM_L, J_FOREARM_L, J_HAND_L, { 0, 0, 1 }, 0.042f, false, false, CB_TUBE /* the forearm forward */
#define KNEE_ J_LEG_L, J_UPLEG_L, J_UPLEG_L, J_LEG_L, J_FOOT_L, { 0, 0, -1 }, 0.058f, false, false, CB_TUBE  /* the shin back */
#define SIDE_ J_ARM_L, J_SHOULDER_L, -1, J_ARM_L, J_FOREARM_L, { 0, 1, 0 }, 0.060f, true, false, CB_TUBE    /* the arm raised to the side */
#define HIP_ J_UPLEG_L, J_HIPS, -1, J_UPLEG_L, J_LEG_L, { 0, 0, 1 }, 0.090f, false, true, CB_TUBE            /* the thigh forward */
#define FRONT_ J_ARM_L, J_SHOULDER_L, -1, J_ARM_L, J_FOREARM_L, { 0, 0, 1 }, 0.060f, true, false, CB_TUBE   /* the arm raised forward */
#define BACK_ J_ARM_L, J_SHOULDER_L, -1, J_ARM_L, J_FOREARM_L, { 0, 0, -1 }, 0.060f, true, false, CB_TUBE   /* the arm back */
#define OUT_ J_UPLEG_L, J_HIPS, -1, J_UPLEG_L, J_LEG_L, { 1, 0, 0 }, 0.090f, false, true, CB_TUBE            /* the thigh out to the side */
    const CharBend left[CHAR_BEND_SIDE] = {
        { ELBOW_, 45 * D, 0, 90 * D, 0 }, { ELBOW_, 90 * D, 45 * D, 135 * D, 0 }, { ELBOW_, 135 * D, 90 * D, 135 * D, 0 },
        { KNEE_, 45 * D, 0, 90 * D, 0 },  { KNEE_, 90 * D, 45 * D, 135 * D, 0 },  { KNEE_, 135 * D, 90 * D, 135 * D, 0 },
        { SIDE_, 45 * D, 0, 90 * D, 0 },  { SIDE_, 90 * D, 45 * D, 135 * D, 0 },  { SIDE_, 135 * D, 90 * D, 135 * D, 0 },
        { HIP_, 45 * D, 0, 90 * D, 0 },   { HIP_, 90 * D, 45 * D, 135 * D, 0 },   { HIP_, 135 * D, 90 * D, 135 * D, 0 },
        /* the forward raise fades as the arm goes on overhead (the side
         * raise's correctives take over there) */
        { FRONT_, 45 * D, 0, 90 * D, 0 }, { FRONT_, 90 * D, 45 * D, 90 * D, 2.6f },
        /* the armpit (made raised to the side, driven by the elevation) */
        { J_ARM_L, J_SHOULDER_L, -1, J_ARM_L, J_FOREARM_L, { 0, 1, 0 }, 0.060f, true, false, CB_AXILLA, 90 * D, 0, 90 * D, 0 },
        { BACK_, 45 * D, 0, 45 * D, 0 },
        { OUT_, 45 * D, 0, 45 * D, 0 },
        /* the clavicle raised (the shoulder rhythm's overhead rise) */
        { J_SHOULDER_L, J_SPINE2, -1, J_SHOULDER_L, J_ARM_L, { 0, 1, 0 }, 0.075f, false, false, CB_CLAVICLE, 30 * D, 0, 30 * D, 0 },
    };
#undef ELBOW_
#undef KNEE_
#undef SIDE_
#undef HIP_
#undef FRONT_
#undef BACK_
#undef OUT_
    CharBend b = left[i % CHAR_BEND_SIDE];
    if (i >= CHAR_BEND_SIDE) {
        b.root = (int8_t)char_joint_mirror(b.root), b.frame = (int8_t)char_joint_mirror(b.frame);
        b.a = (int8_t)(b.a >= 0 ? char_joint_mirror(b.a) : -1), b.j = (int8_t)char_joint_mirror(b.j);
        b.e = (int8_t)char_joint_mirror(b.e);
        b.toward.x = -b.toward.x;
    }
    *out = b;
}

float char_bend_weight(const CharBend *bd, float ang) {
    if (ang <= bd->angle) return ang <= bd->lo ? 0.0f : (ang - bd->lo) / (bd->angle - bd->lo);
    if (bd->hi > bd->angle) return cm_saturate((bd->hi - ang) / (bd->hi - bd->angle));
    if (bd->fade > bd->angle) return cm_saturate((bd->fade - ang) / (bd->fade - bd->angle));
    return 1.0f;
}

/* The toes (left foot; the big toe first, towards the body's middle): x
 * from the ankle, height, tip (along the foot from the ankle) and radius,
 * at foot size 1 (metres). */
const float char_toe_x[CHAR_TOES] = { -0.013f, 0.006f, 0.020f, 0.031f, 0.041f };
const float char_toe_y[CHAR_TOES] = { 0.0155f, 0.0125f, 0.0115f, 0.0105f, 0.0100f };
const float char_toe_tip[CHAR_TOES] = { 0.197f, 0.193f, 0.184f, 0.174f, 0.162f };
const float char_toe_r[CHAR_TOES] = { 0.0112f, 0.0080f, 0.0074f, 0.0068f, 0.0064f };

KlyVec3 char_bend_hinge(const CharBend *bd, KlyVec3 j, KlyVec3 e) {
    return kly_v3_norm(kly_v3_cross(kly_v3_norm(kly_v3_sub(e, j)), bd->toward));
}

uint32_t kly_char_joint_count(void) { return J_COUNT; }
const char *kly_char_joint_name(uint32_t j) { return j < J_COUNT ? char_joint_names[j] : NULL; }
int32_t kly_char_joint_parent(uint32_t j) { return j < J_COUNT ? char_joint_parent[j] : -1; }
int32_t kly_char_joint_find(const char *name) {
    if (!name) return -1;
    for (int32_t j = 0; j < J_COUNT; ++j)
        if (strcmp(char_joint_names[j], name) == 0) return j;
    return -1;
}

void body_default_params(float *sp) {
    for (int i = 0; i < SP_COUNT; ++i) sp[i] = char_shape_param_default(i);
}

float body_age_scale(float age) {
    if (age >= KLY_CHAR_ADULT_AGE) return 1.0f - 0.03f * cm_saturate((age - 60.0f) / 30.0f);
    /* roughly 0.68 of adult stature at 6, smooth towards 1 at 18 */
    float t = cm_saturate((age - KLY_CHAR_MIN_AGE) / (KLY_CHAR_ADULT_AGE - KLY_CHAR_MIN_AGE));
    return 0.68f + 0.32f * cm_smoothstep(0.0f, 1.0f, t);
}

/* ---- primitive construction ---- */

typedef struct Builder {
    CharBody *b;
} Builder;

static Prim *prim_new(CharBody *b, PrimKind kind, int bone, int group, float k) {
    KLY_CHECK(b->prim_count < BODY_MAX_PRIMS);
    Prim *p = &b->prims[b->prim_count++];
    memset(p, 0, sizeof *p);
    p->kind = (uint8_t)kind;
    p->bone = (int8_t)bone;
    p->group = (uint8_t)group;
    p->k = k;
    p->ax = kly_v3(1, 0, 0);
    p->ay = kly_v3(0, 1, 0);
    p->az = kly_v3(0, 0, 1);
    return p;
}

static void cone(CharBody *b, int bone, int group, KlyVec3 a, KlyVec3 c, float ra, float rb, float k) {
    Prim *p = prim_new(b, PRIM_CONE, bone, group, k);
    p->a = a;
    p->b = c;
    p->ra = ra > 1e-4f ? ra : 1e-4f;
    p->rb = rb > 1e-4f ? rb : 1e-4f;
}

static void ellipsoid_axes(CharBody *b, int bone, int group, KlyVec3 c, KlyVec3 ax, KlyVec3 ay, KlyVec3 az, KlyVec3 r,
                           float k) {
    Prim *p = prim_new(b, PRIM_ELLIPSOID, bone, group, k);
    p->a = c;
    p->ax = ax;
    p->ay = ay;
    p->az = az;
    p->r = kly_v3(r.x > 1e-4f ? r.x : 1e-4f, r.y > 1e-4f ? r.y : 1e-4f, r.z > 1e-4f ? r.z : 1e-4f);
}

static void ellipsoid(CharBody *b, int bone, int group, KlyVec3 c, KlyVec3 r, float k) {
    ellipsoid_axes(b, bone, group, c, kly_v3(1, 0, 0), kly_v3(0, 1, 0), kly_v3(0, 0, 1), r, k);
}

/* Ellipsoid elongated along `along` (its local y axis). */
static void ellipsoid_along(CharBody *b, int bone, int group, KlyVec3 c, KlyVec3 along, KlyVec3 side, KlyVec3 r,
                            float k) {
    KlyVec3 ay = kly_v3_norm(along);
    KlyVec3 az = kly_v3_norm(kly_v3_sub(side, kly_v3_scale(ay, kly_v3_dot(side, ay))));
    KlyVec3 ax = kly_v3_cross(ay, az);
    ellipsoid_axes(b, bone, group, c, ax, ay, az, r, k);
}

static void box(CharBody *b, int bone, int group, KlyVec3 c, KlyVec3 ax, KlyVec3 ay, KlyVec3 az, KlyVec3 half,
                float round, float k) {
    Prim *p = prim_new(b, PRIM_BOX, bone, group, k);
    p->a = c;
    p->ax = ax;
    p->ay = ay;
    p->az = az;
    p->r = half;
    p->ra = round;
}

static KlyVec3 mx(KlyVec3 v) { return kly_v3(-v.x, v.y, v.z); }

static int group_mirror(int g) {
    switch (g) {
    case G_EAR_L: return G_EAR_R;
    case G_EAR_R: return G_EAR_L;
    default:
        if (g >= G_ARM_L && g <= G_PINKY_L) return g + (G_ARM_R - G_ARM_L);
        if (g >= G_ARM_R && g <= G_PINKY_R) return g - (G_ARM_R - G_ARM_L);
        if (g == G_LEG_L || g == G_FOOT_L) return g + 2;
        if (g == G_LEG_R || g == G_FOOT_R) return g - 2;
        return g;
    }
}

/* Appends mirrored copies of prims [first, end). */
static void mirror_prims(CharBody *b, uint32_t first) {
    uint32_t end = b->prim_count;
    for (uint32_t i = first; i < end; ++i) {
        KLY_CHECK(b->prim_count < BODY_MAX_PRIMS);
        Prim p = b->prims[i];
        p.a = mx(p.a);
        p.b = mx(p.b);
        p.ax = mx(p.ax);
        p.ay = mx(p.ay);
        p.az = mx(p.az);
        p.group = (uint8_t)group_mirror(p.group);
        p.bone = (int8_t)char_joint_mirror(p.bone);
        b->prims[b->prim_count++] = p;
    }
}

/* ---- evaluation ---- */

/* Posture chain level of a bone: 1 Spine1, 2 Spine2 and the arms, 3 Neck,
 * 4 head. Bones below Spine1 don't move. */
static int posture_level(int bone) {
    if (bone == J_SPINE1) return 1;
    if (bone == J_SPINE2 || (bone >= J_SHOULDER_L && bone < J_UPLEG_L) || (bone >= J_ARM_TWIST_L && bone <= J_FOREARM_TWIST_R) ||
        bone == J_ELBOW_TWIST_L || bone == J_ELBOW_TWIST_R)
        return 2;
    if (bone == J_NECK) return 3;
    if (bone == J_HEAD || bone == J_JAW || bone == J_EYE_L || bone == J_EYE_R) return 4;
    return 0;
}

typedef struct Posture {
    KlyVec3 pivot[5];
    KlyQuat rot[5];
} Posture;

static KlyVec3 posture_point(const Posture *ps, int level, KlyVec3 p) {
    for (int l = level; l >= 1; --l) p = kly_v3_add(kly_quat_rotate(ps->rot[l], kly_v3_sub(p, ps->pivot[l])), ps->pivot[l]);
    return p;
}
static KlyVec3 posture_dir(const Posture *ps, int level, KlyVec3 d) {
    for (int l = level; l >= 1; --l) d = kly_quat_rotate(ps->rot[l], d);
    return d;
}

#define S2 0.70710678f

void body_eval(const float *sp, CharBody *out) {
    CharBody *b = out;
    memset(b, 0, sizeof *b);
#define P(name) sp[SP_##name]
    float pres = P(presentation), fem = cm_neg(pres), masc = cm_pos(pres);
    float age = P(age);
    float child = cm_saturate((KLY_CHAR_ADULT_AGE - age) / (KLY_CHAR_ADULT_AGE - KLY_CHAR_MIN_AGE));
    float young = cm_saturate((30.0f - age) / 12.0f);
    float old = cm_saturate((age - 30.0f) / 60.0f);
    float frame = P(frame), mm = P(muscle) - 0.3f, fatr = P(fat) - 0.25f;
    float ff = 1.0f + 0.38f * fatr;
    KLY_UNUSED(young);

    /* proportions */
    float legf = 1.0f + 0.07f * P(leg_length) - 0.10f * child;
    float torf = 1.0f + 0.06f * P(torso_length) + 0.02f * child;
    float neckf = 1.0f + 0.25f * P(neck_length) - 0.25f * child;
    float headf = 1.0f + 0.08f * P(head_size) + 0.26f * child;
    float armf = 1.0f + 0.06f * P(arm_length) - 0.05f * child;
    float handf = (1.0f + 0.10f * P(hand_size) + 0.05f * masc - 0.04f * fem) * (1.0f - 0.18f * child);
    float footf = (1.0f + 0.10f * P(foot_size) + 0.04f * masc - 0.03f * fem) * (1.0f - 0.18f * child);
    float hipw = 1.0f + 0.10f * P(hip_width) + 0.08f * fem - 0.07f * masc + 0.05f * frame - 0.06f * child;
    float shw = 1.0f + 0.10f * P(shoulder_width) + 0.13f * masc - 0.08f * fem + 0.06f * frame - 0.10f * child;
    float chestw = 1.0f + 0.08f * P(chest_width) + 0.08f * masc - 0.05f * fem + 0.04f * frame - 0.04f * child;
    float waistw = 1.0f + 0.10f * P(waist_width) - 0.08f * fem + 0.07f * masc + 0.03f * frame + 0.08f * child;

    /* vertical layout */
    float ankle_y = 0.085f;
    float knee_y = ankle_y + 0.415f * legf;
    float hipj_y = knee_y + 0.40f * legf;
    float hips_y = hipj_y + 0.04f;
    float spine_y = hips_y + 0.08f * torf, spine1_y = spine_y + 0.10f * torf, spine2_y = spine1_y + 0.12f * torf;
    float neck_y = spine2_y + 0.19f * torf;
    float headj_y = neck_y + 0.09f * neckf;
    float hs = headf;
    KlyVec3 hc = kly_v3(0, headj_y + 0.10f * hs, 0.015f * hs);
#define HP(x, y, z) kly_v3_add(hc, kly_v3((x) * hs, (y) * hs, (z) * hs))

    /* ---- skeleton (unposed) ---- */
    KlyVec3 *J = b->joint, *T = b->tail;
    J[J_ROOT] = kly_v3(0, 0, 0);
    J[J_HIPS] = kly_v3(0, hips_y, -0.01f);
    J[J_SPINE] = kly_v3(0, spine_y, -0.012f);
    J[J_SPINE1] = kly_v3(0, spine1_y, -0.018f);
    J[J_SPINE2] = kly_v3(0, spine2_y, -0.015f);
    J[J_NECK] = kly_v3(0, neck_y, -0.03f);
    J[J_HEAD] = kly_v3(0, headj_y, -0.002f);
    J[J_JAW] = HP(0, -0.042f, 0.002f);
    float eye_sp = 1.0f + 0.10f * P(eye_spacing);
    float eye_r = 0.0135f * (1.0f + 0.12f * P(eye_size) + 0.10f * child) * hs;
    KlyVec3 eye = HP(0.032f * eye_sp, -0.005f + 0.007f * P(eye_height) + 0.006f * child, 0.068f);
    J[J_EYE_L] = eye;
    J[J_EYE_R] = mx(eye);
    b->eye_radius = eye_r;

    /* arm (left) in A-pose, 45 degrees below horizontal */
    KlyVec3 adir = kly_v3(S2, -S2, 0), pn = kly_v3(-S2, -S2, 0), wax = kly_v3(0, 0, 1);
    KlyVec3 sh = kly_v3(0.172f * shw, neck_y - 0.045f, -0.018f);
    J[J_SHOULDER_L] = kly_v3(0.022f, neck_y - 0.035f, 0.005f);
    J[J_ARM_L] = sh;
    float ua = 0.29f * armf, fa = 0.255f * armf;
    KlyVec3 el = kly_v3_add(kly_v3_add(sh, kly_v3_scale(adir, ua)), kly_v3(0, 0, -0.012f));
    KlyVec3 wr = kly_v3_add(kly_v3_add(el, kly_v3_scale(adir, fa)), kly_v3(0, 0, 0.014f));
    J[J_FOREARM_L] = el;
    J[J_HAND_L] = wr;
    /* hand frame */
    KlyVec3 hax = kly_v3_norm(kly_v3_sub(wr, el));
    KlyVec3 hw = kly_v3_norm(kly_v3_sub(wax, kly_v3_scale(hax, kly_v3_dot(wax, hax))));
    KlyVec3 hpn = kly_v3_norm(kly_v3_cross(hw, hax)); /* palm normal */
    if (kly_v3_dot(hpn, pn) < 0) hpn = kly_v3_neg(hpn);
    KlyVec3 hdo = kly_v3_neg(hpn);
    float hz = handf;
    static const float kn_along[4] = { 0.092f, 0.097f, 0.092f, 0.084f };
    /* knuckles far enough apart (and the fingers splayed a little) that each finger keeps a gap to the next */
    static const float kn_w[4] = { 0.027f, 0.009f, -0.009f, -0.026f };
    static const float splay[4] = { 0.10f, 0.03f, -0.05f, -0.13f };
    static const float lenf[4] = { 0.96f, 1.0f, 0.95f, 0.78f };
    static const float radf[4] = { 1.0f, 1.0f, 0.96f, 0.86f };
    static const float seg[3] = { 0.044f, 0.026f, 0.021f };
    static const float fr[4] = { 0.0090f, 0.0081f, 0.0075f, 0.0070f }; /* a round fingertip, as wide as its joint */
    KlyVec3 fj[4][4]; /* per finger: joints 1..3 and tip */
    for (int f = 0; f < 4; ++f) {
        KlyVec3 k = kly_v3_add(wr, kly_v3_add(kly_v3_scale(hax, kn_along[f] * hz), kly_v3_scale(hw, kn_w[f] * hz)));
        KlyVec3 d = kly_v3_norm(kly_v3_add(kly_v3_add(hax, kly_v3_scale(hw, splay[f])), kly_v3_scale(hpn, 0.06f)));
        fj[f][0] = k;
        for (int s = 0; s < 3; ++s) {
            fj[f][s + 1] = kly_v3_add(fj[f][s], kly_v3_scale(d, seg[s] * lenf[f] * hz));
            d = kly_v3_norm(kly_v3_add(d, kly_v3_scale(hpn, 0.12f)));
        }
        int j1 = J_INDEX1_L + 3 * f;
        for (int s = 0; s < 3; ++s) {
            J[j1 + s] = fj[f][s];
            T[j1 + s] = fj[f][s + 1];
        }
    }
    KlyVec3 tj[4];
    /* the thumb leaves the base of the palm (its metacarpal in the thenar
     * pad) angled forward along the hand and towards the palm, and curls a
     * little towards the fingers: short of the index knuckle, a web
     * between them */
    tj[0] = kly_v3_add(wr, kly_v3_add(kly_v3_add(kly_v3_scale(hax, 0.028f * hz), kly_v3_scale(hw, 0.015f * hz)),
                                      kly_v3_scale(hpn, 0.010f * hz)));
    {
        KlyVec3 d = kly_v3_norm(kly_v3_add(kly_v3_add(kly_v3_scale(hax, 0.85f), kly_v3_scale(hw, 0.45f)),
                                           kly_v3_scale(hpn, 0.08f)));
        static const float tseg[3] = { 0.033f, 0.026f, 0.021f };
        for (int s = 0; s < 3; ++s) {
            tj[s + 1] = kly_v3_add(tj[s], kly_v3_scale(d, tseg[s] * hz));
            d = kly_v3_norm(kly_v3_add(d, kly_v3_add(kly_v3_scale(hpn, 0.08f), kly_v3_scale(hw, -0.06f))));
        }
        for (int s = 0; s < 3; ++s) {
            J[J_THUMB1_L + s] = tj[s];
            T[J_THUMB1_L + s] = tj[s + 1];
        }
    }

    /* leg (left) */
    KlyVec3 hipj = kly_v3(0.088f * hipw, hipj_y, 0.0f);
    KlyVec3 kn = kly_v3(0.087f + 0.02f * (hipw - 1.0f), knee_y, 0.012f);
    KlyVec3 an = kly_v3(0.092f, ankle_y, -0.015f);
    float fs = footf;
    KlyVec3 toe = kly_v3(an.x + 0.008f, 0.026f, an.z + 0.125f * fs);
    KlyVec3 toetip = kly_v3(an.x + 0.010f, 0.020f, an.z + 0.195f * fs);
    KlyVec3 heel = kly_v3(an.x, 0.0f, an.z - 0.075f * fs);
    J[J_UPLEG_L] = hipj;
    J[J_LEG_L] = kn;
    J[J_FOOT_L] = an;
    J[J_TOE_L] = toe;

    /* tails */
    T[J_ROOT] = J[J_HIPS];
    T[J_HIPS] = J[J_SPINE];
    T[J_SPINE] = J[J_SPINE1];
    T[J_SPINE1] = J[J_SPINE2];
    T[J_SPINE2] = J[J_NECK];
    T[J_NECK] = J[J_HEAD];
    T[J_HEAD] = HP(0, 0.10f, -0.004f);
    T[J_JAW] = HP(0, -0.115f, 0.075f);
    T[J_EYE_L] = kly_v3_add(eye, kly_v3(0, 0, eye_r));
    T[J_SHOULDER_L] = sh;
    T[J_ARM_L] = el;
    T[J_FOREARM_L] = wr;
    T[J_HAND_L] = fj[1][0];
    T[J_UPLEG_L] = kn;
    T[J_LEG_L] = an;
    T[J_FOOT_L] = toe;
    T[J_TOE_L] = toetip;
    /* twist bones: along their limb from its joint (each stretches with
     * its limb from the same head, so refits agree), the upper arm's and
     * the thigh's to halfway */
    J[J_ARM_TWIST_L] = sh, T[J_ARM_TWIST_L] = kly_v3_lerp(sh, el, 0.5f);
    J[J_FOREARM_TWIST_L] = el, T[J_FOREARM_TWIST_L] = wr;
    J[J_ELBOW_TWIST_L] = el, T[J_ELBOW_TWIST_L] = kly_v3_lerp(el, wr, 0.5f);
    J[J_UPLEG_TWIST_L] = hipj, T[J_UPLEG_TWIST_L] = kly_v3_lerp(hipj, kn, 0.5f);
    J[J_ARM_TWIST_R] = mx(J[J_ARM_TWIST_L]), T[J_ARM_TWIST_R] = mx(T[J_ARM_TWIST_L]);
    J[J_FOREARM_TWIST_R] = mx(J[J_FOREARM_TWIST_L]), T[J_FOREARM_TWIST_R] = mx(T[J_FOREARM_TWIST_L]);
    J[J_UPLEG_TWIST_R] = mx(J[J_UPLEG_TWIST_L]), T[J_UPLEG_TWIST_R] = mx(T[J_UPLEG_TWIST_L]);
    J[J_ELBOW_TWIST_R] = mx(J[J_ELBOW_TWIST_L]), T[J_ELBOW_TWIST_R] = mx(T[J_ELBOW_TWIST_L]);
    /* right side mirrors the left */
    for (int j = J_SHOULDER_L; j < J_SHOULDER_R; ++j) {
        J[j + J_SIDE_OFFSET] = mx(J[j]);
        T[j + J_SIDE_OFFSET] = mx(T[j]);
    }
    for (int j = J_UPLEG_L; j < J_UPLEG_R; ++j) {
        J[j + J_LEG_OFFSET] = mx(J[j]);
        T[j + J_LEG_OFFSET] = mx(T[j]);
    }
    T[J_EYE_R] = mx(T[J_EYE_L]);

    /* ---- landmarks (unposed) ---- */
    float fl = 1.0f + 0.06f * P(face_length) - 0.10f * child;
    float mw = 1.0f + 0.15f * P(mouth_width) - 0.08f * child;
    float mouth_y = -0.073f * fl + 0.006f * P(mouth_height);
    float chin_y = -0.119f * fl * (1.0f + 0.07f * P(chin_length));
    KlyVec3 *Lm = b->land;
    Lm[L_HEAD_TOP] = T[J_HEAD];
    Lm[L_HEAD_CENTER] = hc;
    Lm[L_HEAD_BACK] = HP(0, 0.0f, -0.098f);
    Lm[L_CHIN] = HP(0, chin_y - 0.004f, 0.078f);
    Lm[L_MOUTH] = HP(0, mouth_y, 0.094f);
    Lm[L_MOUTH_L] = HP(0.0222f * mw, mouth_y + 0.001f, 0.0815f);
    Lm[L_MOUTH_R] = mx(Lm[L_MOUTH_L]);
    float nl = 1.0f + 0.15f * P(nose_length) - 0.25f * child + 0.05f * old;
    Lm[L_NOSE_TIP] = HP(0, -0.0375f * nl + 0.004f * P(nose_tip), 0.114f + 0.006f * (nl - 1.0f) + 0.004f * P(nose_bridge));
    Lm[L_NOSE_BRIDGE] = HP(0, 0.0f, 0.084f + 0.004f * P(nose_bridge));
    float es = 1.0f + 0.15f * P(ear_size) + 0.08f * old;
    Lm[L_EAR_L] = HP(0.074f * (1.0f + 0.04f * P(face_width)), -0.012f, -0.012f);
    Lm[L_EAR_R] = mx(Lm[L_EAR_L]);
    Lm[L_BROW] = HP(0, 0.022f + 0.006f * P(brow_height), 0.088f);
    Lm[L_JAW_L] = HP(0.056f, -0.072f * fl, -0.004f);
    Lm[L_JAW_R] = mx(Lm[L_JAW_L]);
    Lm[L_HEEL_L] = heel;
    Lm[L_HEEL_R] = mx(heel);
    Lm[L_TOETIP_L] = toetip;
    Lm[L_TOETIP_R] = mx(toetip);
    Lm[L_FINGERTIP_L] = fj[1][3];
    Lm[L_FINGERTIP_R] = mx(fj[1][3]);
    Lm[L_PUBIS] = kly_v3(0, hips_y - 0.09f, 0.05f);
    Lm[L_NIPPLE_L] = kly_v3(0.085f * chestw, spine2_y + 0.03f, 0.05f);
    Lm[L_NIPPLE_R] = mx(Lm[L_NIPPLE_L]);

    /* ---- primitives (unposed) ---- */
    uint32_t first;

    /* torso, centre line */
    ellipsoid(b, J_HIPS, G_TORSO, kly_v3(0, hips_y - 0.02f, -0.012f), kly_v3(0.136f * hipw * ff, 0.105f, 0.100f * ff),
              0.04f);
    ellipsoid(b, J_SPINE, G_TORSO, kly_v3(0, spine_y - 0.005f, 0.004f),
              kly_v3(0.130f * waistw * ff, 0.10f * torf, 0.088f * ff), 0.05f);
    ellipsoid(b, J_SPINE1, G_TORSO, kly_v3(0, spine1_y - 0.02f, -0.006f),
              kly_v3(0.128f * waistw * (0.6f + 0.4f * ff), 0.09f * torf, 0.088f * (0.7f + 0.3f * ff)), 0.05f);
    ellipsoid(b, J_SPINE2, G_TORSO, kly_v3(0, spine2_y - 0.01f, -0.008f),
              kly_v3(0.140f * chestw * (0.9f + 0.1f * ff), 0.135f * torf, 0.103f * (0.92f + 0.08f * ff)), 0.05f);
    ellipsoid(b, J_SPINE2, G_TORSO, kly_v3(0, neck_y - 0.075f, -0.022f), kly_v3(0.166f * shw, 0.062f, 0.082f), 0.04f);
    /* belly */
    ellipsoid(b, J_SPINE, G_TORSO, kly_v3(0, spine_y - 0.012f * old, 0.066f),
              kly_v3(0.10f * waistw, 0.095f, 0.004f + 0.06f * cm_pos(fatr + 0.05f) + 0.025f * P(fat_abdomen) + 0.015f * child),
              0.05f);
    first = b->prim_count;
    /* paired torso */
    cone(b, J_SPINE2, G_TORSO, kly_v3(0.0f, neck_y + 0.01f, -0.035f), kly_v3(0.125f * shw, neck_y - 0.045f, -0.03f),
         0.040f * (1.0f + 0.3f * mm + 0.25f * masc), 0.026f * (1.0f + 0.3f * mm + 0.15f * masc), 0.035f);
    ellipsoid(b, J_SPINE2, G_TORSO, kly_v3(0.062f * chestw, spine2_y + 0.038f, 0.066f),
              kly_v3(0.074f, 0.050f, 0.010f + 0.024f * cm_pos(mm + 0.2f) + 0.004f * masc + 0.010f * cm_pos(fatr)), 0.035f);
    ellipsoid(b, J_HIPS, G_TORSO, kly_v3(0.072f * hipw, hips_y - 0.05f, -0.07f),
              kly_v3(0.08f, 0.085f,
                     (0.040f + 0.02f * cm_pos(P(fat_hips) + 0.5f) + 0.016f * fem - 0.010f * masc + 0.01f * mm) * ff),
              0.04f);
    ellipsoid(b, J_HIPS, G_TORSO, kly_v3(0.128f * hipw, hips_y + 0.01f, -0.012f),
              kly_v3(0.014f + 0.03f * cm_pos(P(fat_hips)) + 0.025f * cm_pos(fatr) + 0.020f * fem, 0.07f, 0.07f), 0.05f);
    /* lats */
    ellipsoid(b, J_SPINE2, G_TORSO, kly_v3(0.105f * chestw, spine2_y - 0.02f, -0.045f),
              kly_v3(0.03f + 0.02f * cm_pos(mm), 0.09f, 0.05f), 0.04f);
    mirror_prims(b, first);

    /* chest form (anatomy; absent at size 0 so the template has none) */
    float cs = P(chest_size);
    if (cs > 1e-4f) {
        float shp = P(chest_shape);
        first = b->prim_count;
        KlyVec3 c = kly_v3(0.072f * chestw + 0.008f * cs, spine2_y + 0.022f - 0.018f * cs * cm_pos(shp) - 0.012f * old * cs,
                           0.060f + 0.030f * cs);
        KlyVec3 r = kly_v3(0.050f + 0.022f * cs, 0.045f + 0.020f * cs * (1.0f + 0.4f * cm_pos(shp)),
                           0.010f + 0.055f * cs * (1.0f - 0.25f * cm_pos(shp) + 0.15f * cm_neg(shp)));
        ellipsoid_along(b, J_SPINE2, G_TORSO, c, kly_v3(0.25f, 1.0f, -0.1f * cm_pos(shp)), kly_v3(0, 0, 1),
                        kly_v3(r.x, r.y, r.z), 0.03f + 0.02f * cs);
        mirror_prims(b, first);
    }

    /* neck */
    float nw = 1.0f + 0.12f * P(neck_width) + 0.12f * masc - 0.08f * fem + 0.06f * mm + 0.05f * fatr - 0.08f * child;
    /* (slender, rising long from the shoulders into the head) */
    cone(b, J_NECK, G_NECK, kly_v3(0, neck_y - 0.03f, -0.03f), kly_v3(0, headj_y + 0.025f, -0.006f), 0.050f * nw,
         0.0405f * nw, 0.03f);

    /* head: a long smooth oval after Botticelli (a stylization of every
     * face: each feature's range stays as wide), the skull narrower than
     * deep with a high rounded forehead and the temples gently hollowed,
     * the face's front a lean plane turning softly into its sides under
     * high cheekbones, an elegant jaw and a small round chin */
    float fw = 1.0f + 0.08f * P(face_width) + 0.05f * P(fat_face) + 0.04f * child;
    float jw = 1.0f + 0.12f * P(jaw_width) + 0.10f * masc - 0.07f * fem - 0.06f * child + 0.05f * P(fat_face);
    float cw = 1.0f + 0.25f * P(chin_width) + 0.15f * masc - 0.10f * fem;
    ellipsoid(b, J_HEAD, G_HEAD, HP(0, 0.011f, -0.010f), kly_v3(0.072f * hs * (1.0f + 0.04f * P(face_width)), 0.094f * hs, 0.100f * hs),
              0.03f);
    ellipsoid(b, J_HEAD, G_HEAD, HP(0, -0.056f * fl, 0.030f), kly_v3(0.054f * fw * hs, 0.057f * fl * hs, 0.064f * hs), 0.05f);
    ellipsoid(b, J_HEAD, G_HEAD, HP(0, -0.087f * fl, 0.026f),
              kly_v3(0.045f * jw * hs, 0.035f * hs, 0.057f * hs * (1.0f - 0.08f * child)), 0.03f);
    ellipsoid(b, J_HEAD, G_HEAD, HP(0, chin_y + 0.0050f, 0.0745f), kly_v3(0.0185f * cw * hs, 0.0150f * hs, 0.0155f * hs), 0.022f);
    ellipsoid(b, J_HEAD, G_HEAD, HP(0, 0.022f + 0.006f * P(brow_height), 0.082f),
              kly_v3(0.044f * hs, 0.016f * hs,
                     0.0035f * hs * cm_clamp(1.0f + 0.6f * P(brow_ridge) + 0.8f * masc - 0.4f * fem - 0.6f * child, 0.2f, 3.0f)),
              0.022f);
    /* the temples: a gentle hollow behind the brow's outer end */
    first = b->prim_count;
    ellipsoid(b, J_HEAD, G_HEAD, HP(0.074f, 0.017f, 0.048f), kly_v3(0.011f * hs, 0.024f * hs, 0.022f * hs), 0.024f);
    b->prims[b->prim_count - 1].op = 1;
    mirror_prims(b, first);
    /* eyelids: the orbit is recessed, then the skin around each eyeball
     * hugs a sphere slightly larger than the eye (the mesh's lid rim opens
     * onto it) */
    {
        first = b->prim_count;
        ellipsoid(b, J_HEAD, G_HEAD, kly_v3_add(eye, kly_v3(-0.002f * hs, 0.001f * hs, 0.014f * hs)),
                  kly_v3(1.6f * eye_r, 1.08f * eye_r, 0.85f * eye_r), 0.018f);
        b->prims[b->prim_count - 1].op = 1;
        mirror_prims(b, first);
        float lr = eye_r * CHAR_LID_OUTER;
        ellipsoid(b, J_HEAD, G_HEAD, eye, kly_v3(lr, lr, lr), 0.010f);
        ellipsoid(b, J_HEAD, G_HEAD, mx(eye), kly_v3(lr, lr, lr), 0.010f);
        /* the brow's arch over each eye: a soft shelf the upper lid tucks
         * under, more or less of it with the brow ridge */
        float bf = cm_clamp(1.0f + 0.5f * P(brow_ridge) + 0.35f * masc - 0.15f * fem - 0.4f * child, 0.4f, 2.2f);
        first = b->prim_count;
        ellipsoid(b, J_HEAD, G_HEAD, HP(0.035f * eye_sp, 0.024f + 0.006f * P(brow_height), 0.061f),
                  kly_v3(0.021f * hs, 0.0075f * hs, 0.0095f * hs * bf), 0.018f);
        mirror_prims(b, first);
        /* the upper lid's crease: a groove where the lid's thickness
         * tucks under the orbit's skin, over the lid's middle and fading
         * to the corners; none on a smooth lid (a monolid: the fold's
         * skin comes down onto the lid), deeper on a creased one */
        float crease = cm_clamp(0.55f + 0.45f * P(eyelid), 0.04f, 1.0f) * (1.0f - 0.5f * child);
        first = b->prim_count;
        ellipsoid(b, J_HEAD, G_HEAD, kly_v3_add(eye, kly_v3(0.0005f * hs, 0.84f * eye_r, 0.90f * eye_r)),
                  kly_v3(0.95f * eye_r, 0.10f * eye_r * crease, 0.16f * eye_r * crease), 0.0025f);
        b->prims[b->prim_count - 1].op = 1;
        mirror_prims(b, first);
        /* upper lid fold: fuller (smooth) or receding (creased) */
        float fold = cm_clamp(1.0f - 0.6f * P(eyelid), 0.3f, 1.8f);
        first = b->prim_count;
        ellipsoid(b, J_HEAD, G_HEAD, kly_v3_add(eye, kly_v3(0.002f * hs, 1.18f * eye_r, 0.15f * eye_r)),
                  kly_v3(1.0f * eye_r, 0.30f * eye_r * fold, 0.50f * eye_r), 0.006f);
        mirror_prims(b, first);
    }
    /* nose: a long straight bridge flowing from the brow, a refined tip,
     * small wings tucked into the cheek */
    float nwid = 1.0f + 0.2f * P(nose_width) + 0.05f * masc - 0.1f * child;
    KlyVec3 tip = Lm[L_NOSE_TIP];
    cone(b, J_HEAD, G_NOSE, HP(0, 0.014f, 0.0815f + 0.004f * P(nose_bridge)),
         kly_v3_add(tip, kly_v3(0, 0.005f * hs, -0.0050f * hs)), 0.0046f * hs * nwid, 0.0068f * hs * nwid, 0.014f);
    /* the tip: a soft wedge (narrower than deep, the lobule a little
     * below its point) rather than a ball, so it reads defined in three
     * quarter */
    ellipsoid(b, J_HEAD, G_NOSE, kly_v3_add(tip, kly_v3(0, -0.0005f * hs, -0.0075f * hs)),
              kly_v3(0.0072f * nwid * hs, 0.0076f * hs, 0.0084f * hs), 0.007f);
    first = b->prim_count;
    /* the wings (alae): flatter and further back, tucked into the cheek */
    ellipsoid_along(b, J_HEAD, G_NOSE, kly_v3_add(tip, kly_v3(0.0110f * nwid * hs, -0.0045f * hs, -0.0185f * hs)),
                    kly_v3(0.35f, 0.2f, 1.0f), kly_v3(1, 0, 0), kly_v3(0.0056f * hs, 0.0082f * hs, 0.0054f * hs), 0.006f);
    /* cheeks: high soft cheekbones, the cheek under them lean */
    float chk = 1.0f + 0.4f * P(cheek_fullness) + 0.4f * P(fat_face) + 0.25f * child - 0.2f * old;
    ellipsoid(b, J_HEAD, G_HEAD, HP(0.046f, -0.021f, 0.056f),
              kly_v3_scale(kly_v3(0.015f, 0.010f, 0.014f), (1.0f + 0.3f * P(cheekbones)) * hs), 0.026f);
    ellipsoid(b, J_HEAD, G_HEAD, HP(0.042f, -0.054f * fl, 0.053f),
              kly_v3_scale(kly_v3(0.017f, 0.019f, 0.012f), cm_clamp(chk, 0.3f, 2.5f) * hs), 0.03f);
    /* the philtrum's columns, from under the nose to the cupid's bow */
    ellipsoid(b, J_HEAD, G_HEAD, HP(0.0040f * mw, mouth_y + 0.0135f, 0.0905f), kly_v3(0.0016f * hs, 0.0065f * hs, 0.0030f * hs), 0.004f);
    mirror_prims(b, first);
    /* lips: small, the upper finer than the fuller lower, each a full roll
     * whose tight blend into the skin draws the vermilion's border (the
     * lip line); the mentolabial fold under the lower lip */
    float lu = 1.0f + 0.35f * P(lip_upper) + 0.10f * fem - 0.2f * old, ll = 1.0f + 0.35f * P(lip_lower) + 0.10f * fem - 0.2f * old;
    ellipsoid(b, J_HEAD, G_HEAD, HP(0, mouth_y + 0.0055f, 0.0880f),
              kly_v3(0.0195f * mw * hs, 0.0052f * lu * hs, 0.0080f * lu * hs), 0.0045f);
    ellipsoid(b, J_HEAD, G_HEAD, HP(0, mouth_y - 0.0078f, 0.0868f),
              kly_v3(0.0170f * mw * hs, 0.0076f * ll * hs, 0.0092f * ll * hs), 0.0055f);
    ellipsoid(b, J_HEAD, G_HEAD, HP(0, mouth_y - 0.0180f * cm_clamp(ll, 0.6f, 1.6f), 0.0905f), kly_v3(0.013f * hs, 0.0030f * hs, 0.0050f * hs), 0.006f);
    b->prims[b->prim_count - 1].op = 1;
    /* the line where the lips meet */
    ellipsoid(b, J_HEAD, G_HEAD, kly_v3_add(Lm[L_MOUTH], kly_v3(0, 0, -0.004f * hs)),
              kly_v3(0.95f * (Lm[L_MOUTH_L].x), 0.0013f * hs, 0.0075f * hs), 0.0025f);
    b->prims[b->prim_count - 1].op = 1;
    /* ears */
    first = b->prim_count;
    {
        float ang = 0.22f + 0.30f * P(ear_angle);
        KlyVec3 ec = HP(0.069f * (1.0f + 0.04f * P(face_width)), -0.012f, -0.012f);
        KlyVec3 nx = kly_v3(cm_cos(ang), 0, -cm_sin(ang)); /* ear plane normal: outwards, turned forward */
        KlyVec3 ny = kly_v3(0, 1, 0), nz = kly_v3_cross(nx, ny);
        /* The ear modelled (stylized, read from the side): a flap whose
         * outer face carries the helix (a rolled rim from its root over
         * the concha, up over the top and down the back), the antihelix
         * (a ridge inside it, forking into two crura under the top), the
         * concha (the bowl in front of the antihelix, into the head), the
         * tragus over the bowl's front and the antitragus under it, and
         * the soft lobe below. The flap's back is blended into the skull
         * (rays from inside the head find its outer face). Ear-local
         * places: u forward along the ear, v up, w out of it. */
        float eu = es * hs, ew = hs;
#define EP_(u, v, w) kly_v3_add(ec, kly_v3_add(kly_v3_scale(nz, (u) * eu), kly_v3_add(kly_v3_scale(ny, (v) * eu), kly_v3_scale(nx, (w) * ew))))
        ellipsoid_axes(b, J_HEAD, G_EAR_L, EP_(0, 0, 0.0005f), nx, ny, nz, kly_v3(0.0062f * ew, 0.029f * eu, 0.018f * eu), 0.006f);
        /* the lobe: thicker, rounder, no cartilage's relief */
        ellipsoid_axes(b, J_HEAD, G_EAR_L, EP_(0.0010f, -0.0205f, 0.0012f), nx, ny, nz,
                       kly_v3(0.0050f * ew, 0.0088f * eu, 0.0080f * eu), 0.004f);
        /* the helix: from its root inside the concha forward and up, then
         * round the rim at 86% of the outline to the lobe */
        {
            enum { NH = 9 };
            KlyVec3 hp[NH];
            float hr[NH];
            hp[0] = EP_(0.0035f, -0.0020f, 0.0034f), hr[0] = 0.0015f;
            hp[1] = EP_(0.0110f, 0.0085f, 0.0042f), hr[1] = 0.0021f;
            for (int i = 2; i < NH; ++i) {
                float th = (65.0f + 175.0f * (float)(i - 2) / (float)(NH - 3)) * KLY_DEG2RAD;
                hp[i] = EP_(0.86f * 0.018f * cm_cos(th), 0.86f * 0.029f * cm_sin(th), 0.0040f - 0.0012f * (float)(i - 2) / (float)(NH - 3));
                hr[i] = 0.0024f - 0.0007f * (float)(i - 2) / (float)(NH - 3);
            }
            for (int i = 0; i + 1 < NH; ++i) cone(b, J_HEAD, G_EAR_L, hp[i], hp[i + 1], hr[i] * eu, hr[i + 1] * eu, 0.0015f);
        }
        /* the antihelix: up from over the antitragus, forking under the
         * helix's top: the upper crus up and back, the lower forward
         * over the concha */
        {
            KlyVec3 a0 = EP_(-0.0045f, -0.0125f, 0.0040f), a1 = EP_(-0.0080f, -0.0005f, 0.0046f), a2 = EP_(-0.0050f, 0.0105f, 0.0046f);
            KlyVec3 up = EP_(-0.0015f, 0.0190f, 0.0040f), lo = EP_(0.0065f, 0.0075f, 0.0040f);
            float r0 = 0.0017f * eu, r1 = 0.0013f * eu;
            cone(b, J_HEAD, G_EAR_L, a0, a1, r0, r0, 0.0015f);
            cone(b, J_HEAD, G_EAR_L, a1, a2, r0, r0, 0.0015f);
            cone(b, J_HEAD, G_EAR_L, a2, up, r0, r1, 0.0015f);
            cone(b, J_HEAD, G_EAR_L, a2, lo, r0, 0.8f * r1, 0.0015f);
        }
        /* the concha: a bowl cut into the flap's face in front of the
         * antihelix, under the helix's root */
        ellipsoid_axes(b, J_HEAD, G_EAR_L, EP_(0.0030f, -0.0060f, 0.0080f), nx, ny, nz,
                       kly_v3(0.0056f * ew, 0.0092f * eu, 0.0072f * eu), 0.003f);
        b->prims[b->prim_count - 1].op = 1;
        /* the tragus over the bowl's front, the antitragus under its back */
        ellipsoid_axes(b, J_HEAD, G_EAR_L, EP_(0.0120f, -0.0080f, 0.0030f), nx, ny, nz,
                       kly_v3(0.0030f * ew, 0.0045f * eu, 0.0032f * eu), 0.003f);
        ellipsoid_axes(b, J_HEAD, G_EAR_L, EP_(-0.0020f, -0.0160f, 0.0040f), nx, ny, nz,
                       kly_v3(0.0024f * ew, 0.0030f * eu, 0.0036f * eu), 0.0025f);
#undef EP_
        float pt = P(ear_point);
        if (pt > 1e-4f) {
            KlyVec3 tipp = kly_v3_add(ec, kly_v3_add(kly_v3_scale(ny, (0.020f + 0.035f * pt) * es * hs),
                                                     kly_v3_scale(nz, -(0.006f + 0.022f * pt) * es * hs)));
            cone(b, J_HEAD, G_EAR_L, kly_v3_add(ec, kly_v3_scale(ny, 0.008f * hs)), tipp, 0.010f * hs * pt,
                 0.0025f * hs * pt, 0.006f);
        }
    }
    mirror_prims(b, first);

    /* arm (left) */
    float agf = 1.0f + 0.15f * P(fat_arms) + 0.30f * fatr - 0.08f * child;
    float mus = cm_clamp(1.0f + 0.35f * mm, 0.6f, 1.6f);
    first = b->prim_count;
    float shf = mus * (1.0f - 0.1f * child + 0.08f * masc);
    ellipsoid(b, J_SHOULDER_L, G_ARM_L, kly_v3_add(sh, kly_v3(0.004f, -0.005f, 0)), kly_v3_scale(kly_v3(0.046f, 0.046f, 0.049f), shf),
              0.035f);
    /* the deltoid: a rounded cap over the joint that tapers down the
     * outside of the upper arm into its V (about 40% of the way to the
     * elbow), broad front to back */
    KlyVec3 lat = kly_v3(S2, S2, 0); /* outwards from the arm, in the A-pose's plane */
    ellipsoid_along(b, J_ARM_L, G_ARM_L, kly_v3_add(kly_v3_lerp(sh, el, 0.17f), kly_v3_scale(lat, 0.012f)), adir, lat,
                    kly_v3(0.040f * shf, 0.088f, (0.026f + 0.010f * cm_pos(mm)) * (1.0f - 0.1f * child)), 0.03f);
    /* Each limb is one continuous sweep: its bones' round cones meet at
     * the joint with the same radius and join as a plain union (k 0), which
     * is smooth there; a smooth union of the concentric ends would inflate
     * the joint by up to k/4 per blend. Joint landmarks (the elbow point,
     * the kneecap) are small features offset to their side. */
    float elr = 0.036f * (1.0f + 0.5f * (agf - 1.0f)) * (0.95f + 0.05f * ff);
    cone(b, J_ARM_L, G_ARM_L, sh, el, 0.044f * agf, elr, 0.03f);
    ellipsoid_along(b, J_ARM_L, G_ARM_L, kly_v3_add(kly_v3_lerp(sh, el, 0.48f), kly_v3(0, 0, 0.012f)), adir, kly_v3(0, 0, 1),
                    kly_v3(0.024f + 0.012f * cm_pos(mm), 0.075f, 0.022f + 0.014f * cm_pos(mm + 0.2f)), 0.02f);
    ellipsoid_along(b, J_ARM_L, G_ARM_L, kly_v3_add(kly_v3_lerp(sh, el, 0.42f), kly_v3(0, 0, -0.014f)), adir, kly_v3(0, 0, -1),
                    kly_v3(0.026f, 0.085f, 0.020f + 0.012f * cm_pos(mm + 0.2f) + 0.02f * cm_pos(P(fat_arms)) + 0.015f * cm_pos(fatr)),
                    0.02f);
    cone(b, J_FOREARM_L, G_ARM_L, el, wr, elr, 0.0270f * (0.95f + 0.05f * ff) * (1.0f + 0.05f * masc) * (1.0f + 0.3f * (agf - 1.0f)), 0.0f);
    /* the elbow point (olecranon), at the back */
    ellipsoid(b, J_FOREARM_L, G_ARM_L, kly_v3_add(el, kly_v3(0, 0.002f, -(elr - 0.007f))), kly_v3(0.011f, 0.013f, 0.008f), 0.008f);
    ellipsoid_along(b, J_FOREARM_L, G_ARM_L, kly_v3_add(kly_v3_lerp(el, wr, 0.27f), kly_v3_scale(hdo, 0.008f)), adir, hdo,
                    kly_v3(0.026f * mus, 0.065f, 0.024f * mus), 0.02f);
    /* the flexors: the forearm fuller on its palm side below the elbow,
     * tapering into a narrow wrist */
    ellipsoid_along(b, J_FOREARM_L, G_ARM_L, kly_v3_add(kly_v3_lerp(el, wr, 0.28f), kly_v3_scale(hpn, 0.009f)), adir, hpn,
                    kly_v3(0.022f * mus, 0.054f, 0.018f * mus), 0.015f);
    /* hand */
    box(b, J_HAND_L, G_HAND_L, kly_v3_add(wr, kly_v3_scale(hax, 0.048f * hz)), hax, hw, hdo,
        kly_v3(0.040f * hz, 0.038f * hz, 0.011f * hz), 0.010f * hz, 0.012f);
    ellipsoid_along(b, J_HAND_L, G_HAND_L,
                    kly_v3_add(wr, kly_v3_add(kly_v3_add(kly_v3_scale(hax, 0.030f * hz), kly_v3_scale(hw, 0.022f * hz)),
                                              kly_v3_scale(hpn, 0.008f * hz))),
                    hax, hpn, kly_v3(0.016f * hz, 0.025f * hz, 0.012f * hz), 0.012f);
    for (int f = 0; f < 4; ++f) {
        int g = G_INDEX_L + f, j1 = J_INDEX1_L + 3 * f;
        float r0 = fr[0] * radf[f] * hz;
        cone(b, j1, g, kly_v3_sub(fj[f][0], kly_v3_scale(hax, 0.016f * hz)), fj[f][1], r0, fr[1] * radf[f] * hz, 0.003f);
        cone(b, j1 + 1, g, fj[f][1], fj[f][2], fr[1] * radf[f] * hz, fr[2] * radf[f] * hz, 0.0f);
        cone(b, j1 + 2, g, fj[f][2], fj[f][3], fr[2] * radf[f] * hz, fr[3] * radf[f] * hz, 0.0f);
        /* the fingertip's pad, on its palm side */
        ellipsoid_along(b, j1 + 2, g, kly_v3_add(kly_v3_lerp(fj[f][2], fj[f][3], 0.62f), kly_v3_scale(hpn, 0.0022f * radf[f] * hz)),
                        kly_v3_sub(fj[f][3], fj[f][2]), hpn, kly_v3_scale(kly_v3(0.0066f, 0.0085f, 0.0056f), radf[f] * hz), 0.003f);
    }
    /* (tapering a little faster than it did: a thumb as thick as the
     * index finger's root along its length reads blobby, and its side
     * folds where it leaves the palm) */
    /* (its root blended into the palm more softly than the segments into
     * each other: a sharper crease there crumpled the fitted skin) */
    cone(b, J_THUMB1_L, G_THUMB_L, tj[0], tj[1], 0.0112f * hz, 0.0100f * hz, 0.012f);
    /* the web between the thumb and the index finger: a thin sheet from
     * the thumb's first joint towards the index finger's knuckle, filling
     * the crease there (its skin stretches across it as the thumb moves
     * away, rather than folding in a groove) */
    {
        KlyVec3 wa = tj[1], wb = fj[0][0];
        /* (the hand's: the thumb's own rings, cast from its bones, stay
         * on the thumb) */
        ellipsoid_along(b, J_THUMB1_L, G_HAND_L, kly_v3_add(kly_v3_lerp(wa, wb, 0.38f), kly_v3_scale(hax, -0.004f * hz)),
                        kly_v3_sub(wb, wa), hpn, kly_v3(0.0062f * hz, 0.40f * kly_v3_dist(wa, wb), 0.0042f * hz), 0.008f);
    }
    cone(b, J_THUMB2_L, G_THUMB_L, tj[1], tj[2], 0.0100f * hz, 0.0090f * hz, 0.0f);
    cone(b, J_THUMB3_L, G_THUMB_L, tj[2], tj[3], 0.0092f * hz, 0.0082f * hz, 0.0f);
    /* the thumb's pad, on its palm side */
    ellipsoid_along(b, J_THUMB3_L, G_THUMB_L, kly_v3_add(kly_v3_lerp(tj[2], tj[3], 0.55f), kly_v3_scale(hpn, 0.0028f * hz)),
                    kly_v3_sub(tj[3], tj[2]), hpn, kly_v3(0.0082f * hz, 0.0105f * hz, 0.0068f * hz), 0.004f);

    /* leg (left) */
    float tg = ff * (1.0f + 0.15f * P(fat_thighs)) - 0.06f * child;
    float knr = 0.053f * (0.92f + 0.08f * ff);
    cone(b, J_UPLEG_L, G_LEG_L, kly_v3_add(hipj, kly_v3(0, 0.02f, -0.005f)), kn, 0.086f * tg, knr, 0.03f);
    ellipsoid_along(b, J_UPLEG_L, G_LEG_L, kly_v3_add(kly_v3_lerp(hipj, kn, 0.45f), kly_v3(0.004f, 0, 0.028f)),
                    kly_v3_sub(hipj, kn), kly_v3(0, 0, 1),
                    kly_v3(0.046f + 0.012f * cm_pos(mm), 0.13f, 0.040f + 0.016f * cm_pos(mm + 0.2f)), 0.03f);
    ellipsoid_along(b, J_UPLEG_L, G_LEG_L, kly_v3_add(kly_v3_lerp(hipj, kn, 0.30f), kly_v3(0.028f, 0, -0.005f)),
                    kly_v3_sub(hipj, kn), kly_v3(1, 0, 0),
                    kly_v3(0.05f, 0.12f, 0.012f + 0.024f * fem + 0.025f * cm_pos(P(fat_thighs)) + 0.02f * cm_pos(fatr)), 0.04f);
    ellipsoid_along(b, J_UPLEG_L, G_LEG_L, kly_v3_add(kly_v3_lerp(hipj, kn, 0.35f), kly_v3(-0.03f, 0, 0)),
                    kly_v3_sub(hipj, kn), kly_v3(-1, 0, 0),
                    kly_v3(0.05f, 0.11f, 0.018f + 0.02f * cm_pos(P(fat_thighs)) + 0.02f * cm_pos(fatr)), 0.04f);
    cone(b, J_LEG_L, G_LEG_L, kn, kly_v3_add(an, kly_v3(0, 0.025f, 0)), knr, 0.031f, 0.0f);
    /* the kneecap, in front */
    ellipsoid(b, J_LEG_L, G_LEG_L, kly_v3_add(kn, kly_v3(0, 0.006f, knr - 0.010f)), kly_v3(0.021f, 0.025f, 0.011f), 0.010f);
    ellipsoid_along(b, J_LEG_L, G_LEG_L, kly_v3_add(kly_v3_lerp(kn, an, 0.28f), kly_v3(0.002f, 0, -0.026f)),
                    kly_v3_sub(kn, an), kly_v3(0, 0, -1),
                    kly_v3(0.036f + 0.01f * cm_pos(mm), 0.10f, 0.032f + 0.012f * cm_pos(mm + 0.2f) + 0.01f * cm_pos(fatr)), 0.03f);
    /* foot */
    ellipsoid(b, J_FOOT_L, G_FOOT_L, an, kly_v3(0.032f, 0.036f, 0.034f), 0.02f);
    ellipsoid(b, J_FOOT_L, G_FOOT_L, kly_v3(an.x, 0.038f, an.z - 0.045f * fs), kly_v3(0.034f * fs, 0.037f, 0.036f * fs), 0.02f);
    box(b, J_FOOT_L, G_FOOT_L, kly_v3(an.x + 0.005f, 0.031f, an.z + 0.048f * fs), kly_v3(1, 0, 0), kly_v3(0, 1, 0),
        kly_v3(0, 0, 1), kly_v3(0.034f * fs, 0.027f, 0.070f * fs), 0.020f, 0.03f);
    ellipsoid_along(b, J_FOOT_L, G_FOOT_L, kly_v3(an.x + 0.003f, 0.062f, an.z + 0.035f * fs), kly_v3(0, -0.5f, 1.0f),
                    kly_v3(0, 1, 0), kly_v3(0.030f * fs, 0.055f * fs, 0.020f), 0.02f);
    /* the ball of the foot, then the toes: five rounded cones from it,
     * the big toe broad and long, the others shorter and smaller towards
     * the outside, side by side (they blend where they touch, so the
     * grooves between them read from above and their tips stand apart) */
    box(b, J_TOE_L, G_FOOT_L, kly_v3(an.x + 0.010f, 0.022f, an.z + 0.122f * fs), kly_v3(1, 0, 0), kly_v3(0, 1, 0),
        kly_v3(0, 0, 1), kly_v3(0.036f * fs, 0.017f, 0.022f * fs), 0.015f, 0.035f);
    for (int ti = 0; ti < CHAR_TOES; ++ti) {
        KlyVec3 base = kly_v3(an.x + char_toe_x[ti] * fs, char_toe_y[ti] + 0.003f, an.z + 0.128f * fs);
        KlyVec3 ttip = kly_v3(an.x + char_toe_x[ti] * fs, char_toe_y[ti], an.z + (char_toe_tip[ti] - char_toe_r[ti]) * fs);
        cone(b, J_TOE_L, G_FOOT_L, base, ttip, 1.1f * char_toe_r[ti] * fs, 0.95f * char_toe_r[ti] * fs, 0.006f);
    }
    mirror_prims(b, first); /* arm, hand and leg */

    /* ---- posture ---- */
    Posture ps;
    memset(&ps, 0, sizeof ps);
    float slouch = -P(posture);
    float th[5] = { 0, 0.035f * slouch + 0.05f * old, 0.045f * slouch + 0.06f * old, 0.06f * slouch + 0.07f * old, 0 };
    th[4] = -0.75f * (th[1] + th[2] + th[3]);
    int pv[5] = { 0, J_SPINE1, J_SPINE2, J_NECK, J_HEAD };
    for (int l = 0; l < 5; ++l) {
        ps.pivot[l] = J[pv[l]];
        ps.rot[l] = l ? cm_quat_axis_angle(kly_v3(1, 0, 0), th[l]) : kly_quat_identity();
    }
    for (int j = 0; j < J_COUNT; ++j) {
        int pl = char_joint_parent[j] >= 0 ? posture_level(char_joint_parent[j]) : 0;
        int own = posture_level(j);
        /* pivots are unposed positions: transform tails before joints */
        T[j] = posture_point(&ps, own, T[j]);
        J[j] = posture_point(&ps, pl, J[j]);
    }
    static const int8_t land_bone[L_COUNT] = {
        [L_HEAD_TOP] = J_HEAD, [L_HEAD_CENTER] = J_HEAD, [L_HEAD_BACK] = J_HEAD, [L_CHIN] = J_HEAD,
        [L_MOUTH] = J_HEAD, [L_MOUTH_L] = J_HEAD, [L_MOUTH_R] = J_HEAD, [L_NOSE_TIP] = J_HEAD,
        [L_NOSE_BRIDGE] = J_HEAD, [L_EAR_L] = J_HEAD, [L_EAR_R] = J_HEAD, [L_BROW] = J_HEAD, [L_PUBIS] = J_HIPS,
        [L_NIPPLE_L] = J_SPINE2, [L_NIPPLE_R] = J_SPINE2, [L_HEEL_L] = J_FOOT_L, [L_HEEL_R] = J_FOOT_R,
        [L_TOETIP_L] = J_TOE_L, [L_TOETIP_R] = J_TOE_R, [L_FINGERTIP_L] = J_MIDDLE3_L,
        [L_FINGERTIP_R] = J_MIDDLE3_R, [L_JAW_L] = J_HEAD, [L_JAW_R] = J_HEAD,
    };
    for (int l = 0; l < L_COUNT; ++l) Lm[l] = posture_point(&ps, posture_level(land_bone[l]), Lm[l]);
    for (uint32_t i = 0; i < b->prim_count; ++i) {
        Prim *p = &b->prims[i];
        int lv = posture_level(p->bone);
        if (!lv) continue;
        p->a = posture_point(&ps, lv, p->a);
        p->b = posture_point(&ps, lv, p->b);
        p->ax = posture_dir(&ps, lv, p->ax);
        p->ay = posture_dir(&ps, lv, p->ay);
        p->az = posture_dir(&ps, lv, p->az);
    }

    /* bounds */
    for (uint32_t i = 0; i < b->prim_count; ++i) {
        Prim *p = &b->prims[i];
        switch (p->kind) {
        case PRIM_CONE:
            p->bc = kly_v3_scale(kly_v3_add(p->a, p->b), 0.5f);
            p->br = 0.5f * kly_v3_dist(p->a, p->b) + KLY_MAX(p->ra, p->rb);
            break;
        case PRIM_ELLIPSOID:
            p->bc = p->a;
            p->br = KLY_MAX(p->r.x, KLY_MAX(p->r.y, p->r.z));
            break;
        default:
            p->bc = p->a;
            p->br = kly_v3_len(p->r) + p->ra;
            break;
        }
    }

    /* surface landmarks on the field */
    KlyVec3 o;
    for (int s = 0; s < 2; ++s) {
        KlyVec3 nip = Lm[s ? L_NIPPLE_R : L_NIPPLE_L];
        if (body_ray(b, kly_v3(nip.x, nip.y, -0.02f), kly_v3(0, 0, 1), GB(G_TORSO), 0.4f, &o)) Lm[s ? L_NIPPLE_R : L_NIPPLE_L] = o;
    }
    KlyVec3 pub = Lm[L_PUBIS];
    if (body_ray(b, kly_v3(0, pub.y, -0.03f), kly_v3(0, 0, 1), GB(G_TORSO), 0.4f, &o)) Lm[L_PUBIS] = o;
#undef P
#undef HP
}

bool char_prim_equal(const Prim *a, const Prim *b) {
    return a->kind == b->kind && a->group == b->group && a->bone == b->bone && a->op == b->op && a->k == b->k &&
           !memcmp(&a->a, &b->a, sizeof(KlyVec3)) && !memcmp(&a->b, &b->b, sizeof(KlyVec3)) && a->ra == b->ra &&
           a->rb == b->rb && !memcmp(&a->r, &b->r, sizeof(KlyVec3)) && !memcmp(&a->ax, &b->ax, sizeof(KlyVec3)) &&
           !memcmp(&a->ay, &b->ay, sizeof(KlyVec3)) && !memcmp(&a->az, &b->az, sizeof(KlyVec3));
}

/* ---- the field ---- */

static float sd_cone(KlyVec3 p, KlyVec3 a, KlyVec3 bb, float r1, float r2) {
    /* round cone, Inigo Quilez */
    KlyVec3 ba = kly_v3_sub(bb, a);
    float l2 = kly_v3_dot(ba, ba), rr = r1 - r2, a2 = l2 - rr * rr, il2 = 1.0f / l2;
    KlyVec3 pa = kly_v3_sub(p, a);
    float y = kly_v3_dot(pa, ba), z = y - l2;
    KlyVec3 xv = kly_v3_sub(kly_v3_scale(pa, l2), kly_v3_scale(ba, y));
    float x2 = kly_v3_dot(xv, xv), y2 = y * y * l2, z2 = z * z * l2;
    float k = (rr >= 0 ? 1.0f : -1.0f) * rr * rr * x2;
    if ((z >= 0 ? 1.0f : -1.0f) * a2 * z2 > k) return sqrtf(x2 + z2) * il2 - r2;
    if ((y >= 0 ? 1.0f : -1.0f) * a2 * y2 < k) return sqrtf(x2 + y2) * il2 - r1;
    return (sqrtf(x2 * a2 * il2) + y * rr) * il2 - r1;
}

float char_prim_sdf(const Prim *pr, KlyVec3 p) {
    switch (pr->kind) {
    case PRIM_CONE: return sd_cone(p, pr->a, pr->b, pr->ra, pr->rb);
    case PRIM_ELLIPSOID: {
        KlyVec3 d = kly_v3_sub(p, pr->a);
        KlyVec3 q = kly_v3(kly_v3_dot(d, pr->ax), kly_v3_dot(d, pr->ay), kly_v3_dot(d, pr->az));
        KlyVec3 s = kly_v3(q.x / pr->r.x, q.y / pr->r.y, q.z / pr->r.z);
        KlyVec3 s2 = kly_v3(s.x / pr->r.x, s.y / pr->r.y, s.z / pr->r.z);
        float k0 = kly_v3_len(s), k1 = kly_v3_len(s2);
        if (k1 < 1e-12f) return -KLY_MIN(pr->r.x, KLY_MIN(pr->r.y, pr->r.z));
        return k0 * (k0 - 1.0f) / k1;
    }
    default: {
        KlyVec3 d = kly_v3_sub(p, pr->a);
        KlyVec3 q = kly_v3(fabsf(kly_v3_dot(d, pr->ax)) - pr->r.x + pr->ra, fabsf(kly_v3_dot(d, pr->ay)) - pr->r.y + pr->ra,
                           fabsf(kly_v3_dot(d, pr->az)) - pr->r.z + pr->ra);
        KlyVec3 m = kly_v3_max(q, kly_v3(0, 0, 0));
        return kly_v3_len(m) + KLY_MIN(KLY_MAX(q.x, KLY_MAX(q.y, q.z)), 0.0f) - pr->ra;
    }
    }
}

static float smin(float a, float b, float k) {
    float h = k - fabsf(a - b);
    if (h <= 0) return a < b ? a : b;
    h /= k;
    return (a < b ? a : b) - h * h * k * 0.25f;
}

float body_sdf(const CharBody *b, KlyVec3 p, uint32_t mask) {
    float d = 1e9f;
    for (uint32_t i = 0; i < b->prim_count; ++i) {
        const Prim *pr = &b->prims[i];
        if (!(mask & GB(pr->group))) continue;
        /* a primitive further than the current distance plus its blend
         * radius cannot change a smooth union */
        float lb = kly_v3_dist(p, pr->bc) - pr->br;
        if (pr->op) {
            if (lb > -d + pr->k + 0.005f) continue;
            d = -smin(-d, char_prim_sdf(pr, p), pr->k);
            continue;
        }
        if (lb > d + pr->k + 0.005f) continue;
        d = smin(d, char_prim_sdf(pr, p), pr->k);
    }
    return d;
}

KlyVec3 body_sdf_grad(const CharBody *b, KlyVec3 p, uint32_t mask) {
    const float h = 2e-4f;
    float dx = body_sdf(b, kly_v3(p.x + h, p.y, p.z), mask) - body_sdf(b, kly_v3(p.x - h, p.y, p.z), mask);
    float dy = body_sdf(b, kly_v3(p.x, p.y + h, p.z), mask) - body_sdf(b, kly_v3(p.x, p.y - h, p.z), mask);
    float dz = body_sdf(b, kly_v3(p.x, p.y, p.z + h), mask) - body_sdf(b, kly_v3(p.x, p.y, p.z - h), mask);
    return kly_v3_norm(kly_v3(dx, dy, dz));
}

bool body_ray(const CharBody *b, KlyVec3 o, KlyVec3 d, uint32_t mask, float tmax, KlyVec3 *out) {
    float step = 0.002f, prev_t = 0, prev = body_sdf(b, o, mask);
    for (float t = step; t <= tmax + 1e-6f; t += step) {
        float s = body_sdf(b, kly_v3_add(o, kly_v3_scale(d, t)), mask);
        if (prev < 0 && s >= 0) {
            float lo = prev_t, hi = t;
            for (int it = 0; it < 24; ++it) {
                float mid = 0.5f * (lo + hi);
                if (body_sdf(b, kly_v3_add(o, kly_v3_scale(d, mid)), mask) < 0) lo = mid;
                else hi = mid;
            }
            *out = kly_v3_add(o, kly_v3_scale(d, 0.5f * (lo + hi)));
            return true;
        }
        /* outside and far from the surface: step faster */
        if (s > 0.004f) step = KLY_MIN(s * 0.8f, 0.01f);
        else step = 0.002f;
        prev = s;
        prev_t = t;
    }
    *out = kly_v3_add(o, kly_v3_scale(d, tmax));
    return false;
}
