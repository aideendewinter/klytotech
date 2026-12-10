/* The standard skeleton (parents, names, mirror images), the bend
 * correctives' table, the expression names, the atlas's fixed charts and
 * small geometry helpers: the rig's tables, independent of the base's
 * mesh. */
#include "character_internal.h"

#include <string.h>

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
        /* the elbow and the knee also at 112.5 degrees (deep bends: where
         * the limb's halves start to meet, each fitted, char_bake.c) */
        { ELBOW_, 45 * D, 0, 90 * D, 0 }, { ELBOW_, 90 * D, 45 * D, 112.5f * D, 0 }, { ELBOW_, 112.5f * D, 90 * D, 135 * D, 0 },
        { ELBOW_, 135 * D, 112.5f * D, 135 * D, 0 },
        { KNEE_, 45 * D, 0, 90 * D, 0 },  { KNEE_, 90 * D, 45 * D, 112.5f * D, 0 },  { KNEE_, 112.5f * D, 90 * D, 135 * D, 0 },
        { KNEE_, 135 * D, 112.5f * D, 135 * D, 0 },
        { SIDE_, 45 * D, 0, 90 * D, 0 },  { SIDE_, 90 * D, 45 * D, 135 * D, 0 },  { SIDE_, 135 * D, 90 * D, 135 * D, 0 },
        { HIP_, 45 * D, 0, 90 * D, 0 },   { HIP_, 90 * D, 45 * D, 135 * D, 0 },   { HIP_, 135 * D, 90 * D, 135 * D, 0 },
        /* the forward raise fades as the arm goes on overhead (the side
         * raise's correctives take over there); the chest in front of the
         * joint is its tube's other half (each fitted, char_bake.c) */
        { FRONT_, 45 * D, 0, 90 * D, 0, true }, { FRONT_, 90 * D, 45 * D, 90 * D, 2.6f, true },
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

const char *const char_expression_names[KLY_CHAR_EXPRESSION_COUNT] = {
    "eyeBlinkLeft", "eyeLookDownLeft", "eyeLookInLeft", "eyeLookOutLeft", "eyeLookUpLeft", "eyeSquintLeft",
    "eyeWideLeft", "eyeBlinkRight", "eyeLookDownRight", "eyeLookInRight", "eyeLookOutRight", "eyeLookUpRight",
    "eyeSquintRight", "eyeWideRight", "jawForward", "jawLeft", "jawRight", "jawOpen", "mouthClose", "mouthFunnel",
    "mouthPucker", "mouthLeft", "mouthRight", "mouthSmileLeft", "mouthSmileRight", "mouthFrownLeft",
    "mouthFrownRight", "mouthDimpleLeft", "mouthDimpleRight", "mouthStretchLeft", "mouthStretchRight",
    "mouthRollLower", "mouthRollUpper", "mouthShrugLower", "mouthShrugUpper", "mouthPressLeft", "mouthPressRight",
    "mouthLowerDownLeft", "mouthLowerDownRight", "mouthUpperUpLeft", "mouthUpperUpRight", "browDownLeft",
    "browDownRight", "browInnerUp", "browOuterUpLeft", "browOuterUpRight", "cheekPuff", "cheekSquintLeft",
    "cheekSquintRight", "noseSneerLeft", "noseSneerRight", "tongueOut",
};

const char *kly_char_expression_name(uint32_t index) {
    return index < KLY_CHAR_EXPRESSION_COUNT ? char_expression_names[index] : NULL;
}

int32_t kly_char_expression_find(const char *name) {
    if (!name) return -1;
    for (int32_t i = 0; i < KLY_CHAR_EXPRESSION_COUNT; ++i)
        if (strcmp(char_expression_names[i], name) == 0) return i;
    return -1;
}

/* The atlas's fixed rectangles (u0, v0, u1, v1): CH_CAPS holds the
 * prosthesis caps; the others are the procedural base's charts, read by
 * the painters until the repacked atlas replaces them. */
const ChartRect char_chart_rects[CH_COUNT] = {
    [CH_TORSO] = { 0.005f, 0.005f, 0.495f, 0.395f },     [CH_HEAD] = { 0.505f, 0.005f, 0.995f, 0.295f },
    [CH_INNER] = { 0.405f, 0.905f, 0.495f, 0.995f },     [CH_ARM_L] = { 0.405f, 0.405f, 0.515f, 0.795f },
    [CH_ARM_R] = { 0.525f, 0.405f, 0.635f, 0.795f },     [CH_LEG_L] = { 0.005f, 0.405f, 0.195f, 0.995f },
    [CH_LEG_R] = { 0.205f, 0.405f, 0.395f, 0.995f },     [CH_HAND_L_TOP] = { 0.645f, 0.305f, 0.755f, 0.475f },
    [CH_HAND_L_BOT] = { 0.765f, 0.305f, 0.875f, 0.475f }, [CH_HAND_R_TOP] = { 0.645f, 0.485f, 0.755f, 0.655f },
    [CH_HAND_R_BOT] = { 0.765f, 0.485f, 0.875f, 0.655f }, [CH_FOOT_L_TOP] = { 0.885f, 0.305f, 0.995f, 0.655f },
    [CH_FOOT_L_BOT] = { 0, 0, 0, 0 },                     [CH_FOOT_R_TOP] = { 0.645f, 0.665f, 0.875f, 0.835f },
    [CH_FOOT_R_BOT] = { 0, 0, 0, 0 },                     [CH_CAPS] = { 0.885f, 0.665f, 0.995f, 0.835f },
};

void char_vertex_normals(uint32_t nv, const KlyVec3 *p, uint32_t nf, const uint32_t *quads, KlyVec3 *out) {
    memset(out, 0, sizeof(KlyVec3) * nv);
    for (uint32_t f = 0; f < nf; ++f) {
        const uint32_t *q = &quads[4 * f];
        /* quad normal from its diagonals (area weighted) */
        KlyVec3 n = kly_v3_cross(kly_v3_sub(p[q[2]], p[q[0]]), kly_v3_sub(p[q[3]], p[q[1]]));
        for (int k = 0; k < 4; ++k) out[q[k]] = kly_v3_add(out[q[k]], n);
    }
    for (uint32_t v = 0; v < nv; ++v) {
        KlyVec3 n = kly_v3_norm(out[v]);
        out[v] = kly_v3_len2(n) > 0 ? n : kly_v3(0, 1, 0);
    }
}
