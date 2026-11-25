/* Expression blend shapes: the 52 ARKit names, generated on the template
 * face from its landmarks and labels. Eyelids rotate about the eyeball
 * centre (so a closed lid never cuts into the eye), the jaw rotates about
 * its joint with the lower-jaw skin weights, and the rest are smooth
 * displacement fields around the mouth corners, lips, brows, cheeks and
 * nose. Right-side shapes are exact mirrors of the left ones.
 *
 * Teeth and tongue are bake-time parts; the bake moves them with the jaw
 * shapes and tongueOut. */
#include "character_internal.h"

#include <math.h>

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

enum {
    E_BLINK, E_LOOK_DOWN, E_LOOK_IN, E_LOOK_OUT, E_LOOK_UP, E_SQUINT, E_WIDE, /* left; right = +7 */
    E_JAW_FORWARD = 14, E_JAW_LEFT, E_JAW_RIGHT, E_JAW_OPEN, E_MOUTH_CLOSE, E_FUNNEL, E_PUCKER, E_MOUTH_LEFT,
    E_MOUTH_RIGHT, E_SMILE_L, E_SMILE_R, E_FROWN_L, E_FROWN_R, E_DIMPLE_L, E_DIMPLE_R, E_STRETCH_L, E_STRETCH_R,
    E_ROLL_LOWER, E_ROLL_UPPER, E_SHRUG_LOWER, E_SHRUG_UPPER, E_PRESS_L, E_PRESS_R, E_LOWER_DOWN_L, E_LOWER_DOWN_R,
    E_UPPER_UP_L, E_UPPER_UP_R, E_BROW_DOWN_L, E_BROW_DOWN_R, E_BROW_INNER_UP, E_BROW_OUTER_UP_L,
    E_BROW_OUTER_UP_R, E_CHEEK_PUFF, E_CHEEK_SQUINT_L, E_CHEEK_SQUINT_R, E_SNEER_L, E_SNEER_R, E_TONGUE_OUT,
};

typedef struct ExprCtx {
    const CharBase *b;
    const CharBody *bd;
    uint16_t *vflags; /* OR of face flags */
    uint8_t *vhead;   /* vertex belongs to the head part */
    float *jaw;       /* jaw skin weight */
} ExprCtx;

static float gauss(KlyVec3 p, KlyVec3 c, float r) {
    float d2 = kly_v3_len2(kly_v3_sub(p, c)) / (r * r);
    return d2 > 9.0f ? 0.0f : cm_exp(-d2);
}

static KlyVec3 rot_about(KlyVec3 p, KlyVec3 pivot, KlyVec3 axis, float ang) {
    return kly_v3_add(pivot, cm_rotate(kly_v3_sub(p, pivot), axis, ang));
}

/* Eyelid rotation for the left eye: upper and lower lid angles (radians,
 * positive = downwards) and a yaw (positive = outwards). */
static KlyVec3 lid(const ExprCtx *x, uint32_t v, float up_ang, float lo_ang, float yaw) {
    KlyVec3 p = x->b->v0[v], e = x->bd->joint[J_EYE_L];
    float r = x->bd->eye_radius;
    KlyVec3 d = kly_v3_sub(p, e);
    float len = kly_v3_len(d);
    if (len > 2.6f * r || d.z < -0.6f * r) return kly_v3(0, 0, 0);
    float w = cm_smoothstep(2.6f * r, 1.2f * r, len);
    float el = len > 1e-6f ? d.y / len : 0;
    float side = len > 1e-6f ? fabsf(d.x) / len : 0;
    float corner = 1.0f - cm_smoothstep(0.80f, 0.97f, side);
    float u = cm_smoothstep(-0.12f, 0.22f, el) * corner, l = cm_smoothstep(0.12f, -0.22f, el) * corner;
    KlyVec3 q = p;
    if (u > 0 && up_ang != 0) q = rot_about(q, e, kly_v3(1, 0, 0), up_ang * w * u);
    if (l > 0 && lo_ang != 0) q = rot_about(q, e, kly_v3(1, 0, 0), lo_ang * w * l);
    if (yaw != 0) q = rot_about(q, e, kly_v3(0, 1, 0), yaw * w * (u + l) * 0.5f);
    return kly_v3_sub(q, p);
}

static float left_w(KlyVec3 p) { return cm_smoothstep(-0.006f, 0.008f, p.x); }

static KlyVec3 expr_left(const ExprCtx *x, int e, uint32_t v) {
    const CharBody *bd = x->bd;
    KlyVec3 p = x->b->v0[v];
    if (!x->vhead[v]) return kly_v3(0, 0, 0);
    uint16_t fl = x->vflags[v];
    bool lip_u = (fl & FL_LIP_UPPER) != 0, lip_l = (fl & FL_LIP_LOWER) != 0;
    KlyVec3 m = bd->land[L_MOUTH], ml = bd->land[L_MOUTH_L], brow = bd->land[L_BROW], eye = bd->joint[J_EYE_L];
    float jw = x->jaw[v];
    const float D = 1.0f;
    switch (e) {
    case E_BLINK: return lid(x, v, 1.20f, -0.16f, 0);
    case E_LOOK_DOWN: return lid(x, v, 0.22f, 0.12f, 0);
    case E_LOOK_IN: return lid(x, v, 0, 0, -0.10f);
    case E_LOOK_OUT: return lid(x, v, 0, 0, 0.10f);
    case E_LOOK_UP: return lid(x, v, -0.18f, -0.06f, 0);
    case E_SQUINT: {
        KlyVec3 d = lid(x, v, 0.10f, -0.30f, 0);
        return kly_v3_add(d, kly_v3_scale(kly_v3(0, 0.0025f, 0.0008f), gauss(p, kly_v3_add(eye, kly_v3(0.004f, -0.024f, 0.004f)), 0.014f)));
    }
    case E_WIDE: return lid(x, v, -0.28f, 0.06f, 0);
    case E_JAW_FORWARD: return kly_v3(0, 0, 0.006f * jw);
    case E_JAW_LEFT: return kly_v3(0.006f * jw, 0, 0);
    case E_JAW_RIGHT: return kly_v3(-0.006f * jw, 0, 0);
    case E_JAW_OPEN: {
        if (jw <= 0) return kly_v3(0, 0, 0);
        KlyVec3 q = rot_about(p, bd->joint[J_JAW], kly_v3(1, 0, 0), 0.30f * jw);
        return kly_v3_sub(q, p);
    }
    case E_MOUTH_CLOSE: {
        /* lips meet while the jaw is open: lower lip back up, upper lip down */
        float g = gauss(p, m, 0.018f);
        if (lip_l || (jw > 0.5f && g > 0.2f)) {
            KlyVec3 q = rot_about(p, bd->joint[J_JAW], kly_v3(1, 0, 0), -0.24f * jw * g);
            return kly_v3_add(kly_v3_sub(q, p), kly_v3(0, 0, 0));
        }
        if (lip_u) return kly_v3(0, -0.003f * g, 0);
        return kly_v3(0, 0, 0);
    }
    case E_FUNNEL: {
        float g = gauss(p, m, 0.020f) * (lip_u || lip_l ? 1.0f : 0.5f);
        return kly_v3(-(p.x - m.x) * 0.18f * g, (p.y - m.y) * 0.25f * g, 0.006f * g);
    }
    case E_PUCKER: {
        float g = gauss(p, m, 0.022f) * (lip_u || lip_l ? 1.0f : 0.6f);
        return kly_v3(-(p.x - m.x) * 0.38f * g, -(p.y - m.y) * 0.15f * g, 0.008f * g);
    }
    case E_MOUTH_LEFT: return kly_v3_scale(kly_v3(0.008f, 0, -0.001f), gauss(p, m, 0.024f));
    case E_SMILE_L: {
        float g = gauss(p, ml, 0.016f);
        float c = gauss(p, kly_v3_add(ml, kly_v3(0.010f, 0.016f, -0.004f)), 0.018f);
        return kly_v3_add(kly_v3_scale(kly_v3(0.004f, 0.006f, -0.004f), g), kly_v3_scale(kly_v3(0, 0.003f, 0.002f), c));
    }
    case E_FROWN_L: return kly_v3_scale(kly_v3(0.001f, -0.006f, -0.001f), gauss(p, ml, 0.015f));
    case E_DIMPLE_L: return kly_v3_scale(kly_v3(0.002f, 0, -0.004f), gauss(p, ml, 0.012f));
    case E_STRETCH_L: return kly_v3_scale(kly_v3(0.006f, -0.003f, -0.003f), gauss(p, ml, 0.016f));
    case E_ROLL_LOWER: return lip_l && !lip_u ? kly_v3_scale(kly_v3(0, 0.002f, -0.004f), gauss(p, m, 0.03f) * D) : kly_v3(0, 0, 0);
    case E_ROLL_UPPER: return lip_u && !lip_l ? kly_v3_scale(kly_v3(0, -0.002f, -0.004f), gauss(p, m, 0.03f)) : kly_v3(0, 0, 0);
    case E_SHRUG_LOWER: return kly_v3_scale(kly_v3(0, 0.004f, 0.002f), gauss(p, kly_v3_add(m, kly_v3(0, -0.02f, 0)), 0.02f));
    case E_SHRUG_UPPER: return kly_v3_scale(kly_v3(0, 0.003f, 0.001f), gauss(p, kly_v3_add(m, kly_v3(0, 0.008f, 0)), 0.015f));
    case E_PRESS_L: {
        float g = gauss(p, ml, 0.022f) * left_w(p);
        if (lip_u && !lip_l) return kly_v3(0, -0.0015f * g, -0.001f * g);
        if (lip_l && !lip_u) return kly_v3(0, 0.0015f * g, -0.001f * g);
        return kly_v3(0, 0, 0);
    }
    case E_LOWER_DOWN_L: {
        if (!(lip_l || jw > 0.6f)) return kly_v3(0, 0, 0);
        float g = gauss(p, kly_v3_add(m, kly_v3(0.010f, -0.008f, 0)), 0.018f) * left_w(p);
        return kly_v3(0, -0.005f * g, 0.001f * g);
    }
    case E_UPPER_UP_L: {
        if (!lip_u && jw > 0.3f) return kly_v3(0, 0, 0);
        float g = gauss(p, kly_v3_add(m, kly_v3(0.010f, 0.008f, 0)), 0.016f) * left_w(p);
        return kly_v3(0, 0.005f * g, 0.001f * g);
    }
    case E_BROW_DOWN_L:
        return kly_v3_scale(kly_v3(-0.002f, -0.005f, 0.001f), gauss(p, kly_v3(eye.x, brow.y, brow.z - 0.006f), 0.020f));
    case E_BROW_INNER_UP: {
        KlyVec3 c = kly_v3(fabsf(p.x) < 1e-6f ? 0 : (p.x > 0 ? 0.012f : -0.012f), brow.y, brow.z);
        return kly_v3_scale(kly_v3(0, 0.006f, 0), gauss(p, c, 0.016f));
    }
    case E_BROW_OUTER_UP_L:
        return kly_v3_scale(kly_v3(0, 0.006f, 0), gauss(p, kly_v3(eye.x + 0.018f, brow.y, brow.z - 0.012f), 0.016f));
    case E_CHEEK_PUFF: {
        float s = p.x >= 0 ? 1.0f : -1.0f;
        return kly_v3_scale(kly_v3(0.006f * s, 0, 0.004f), gauss(p, kly_v3(0.040f * s, m.y + 0.004f, m.z - 0.026f), 0.024f));
    }
    case E_CHEEK_SQUINT_L: return kly_v3_scale(kly_v3(0, 0.004f, 0.001f), gauss(p, kly_v3_add(eye, kly_v3(0.010f, -0.022f, 0)), 0.018f));
    case E_SNEER_L: {
        KlyVec3 t = bd->land[L_NOSE_TIP];
        return kly_v3_scale(kly_v3(0, 0.003f, 0.001f), gauss(p, kly_v3(0.012f, t.y + 0.008f, t.z - 0.012f), 0.012f));
    }
    case E_TONGUE_OUT: return kly_v3_scale(kly_v3(0, -0.0015f, 0.0005f), lip_l ? gauss(p, m, 0.02f) : 0.0f);
    default: return kly_v3(0, 0, 0);
    }
}

/* Left-sided expression for a right one (-1 = symmetric / no mirror). */
static int mirror_of(int e) {
    if (e >= 7 && e < 14) return e - 7;
    switch (e) {
    case E_JAW_RIGHT: return -2; /* own definition */
    case E_MOUTH_RIGHT: return E_MOUTH_LEFT;
    case E_SMILE_R: return E_SMILE_L;
    case E_FROWN_R: return E_FROWN_L;
    case E_DIMPLE_R: return E_DIMPLE_L;
    case E_STRETCH_R: return E_STRETCH_L;
    case E_PRESS_R: return E_PRESS_L;
    case E_LOWER_DOWN_R: return E_LOWER_DOWN_L;
    case E_UPPER_UP_R: return E_UPPER_UP_L;
    case E_BROW_DOWN_R: return E_BROW_DOWN_L;
    case E_BROW_OUTER_UP_R: return E_BROW_OUTER_UP_L;
    case E_CHEEK_SQUINT_R: return E_CHEEK_SQUINT_L;
    case E_SNEER_R: return E_SNEER_L;
    default: return -1;
    }
}

void base_build_expressions(CharBase *b) {
    ExprCtx x = { b, &b->body0, NULL, NULL, NULL };
    x.vflags = kly_calloc(b->nv, sizeof(uint16_t));
    x.vhead = kly_calloc(b->nv, 1);
    x.jaw = kly_calloc(b->nv, sizeof(float));
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            x.vflags[v] |= b->ftag[f].flags;
            if (b->ftag[f].part == G_HEAD) x.vhead[v] = 1;
        }
    for (uint32_t v = 0; v < b->nv; ++v)
        for (int k = 0; k < 4; ++k)
            if (b->sj[v][k] == J_JAW) x.jaw[v] += b->sw[v][k];
    KlyVec3 *d = kly_alloc(sizeof(KlyVec3) * b->nv), *dl = kly_alloc(sizeof(KlyVec3) * b->nv);
    for (int e = 0; e < KLY_CHAR_EXPRESSION_COUNT; ++e) {
        int src = mirror_of(e);
        if (src >= 0) {
            for (uint32_t v = 0; v < b->nv; ++v) dl[v] = expr_left(&x, src, v);
            for (uint32_t v = 0; v < b->nv; ++v) {
                KlyVec3 s = dl[b->mirror[v]];
                d[v] = kly_v3(-s.x, s.y, s.z);
            }
        } else {
            for (uint32_t v = 0; v < b->nv; ++v) d[v] = expr_left(&x, e, v);
            /* symmetric shapes: exact symmetry */
            bool sym = e == E_JAW_FORWARD || e == E_JAW_OPEN || e == E_MOUTH_CLOSE || e == E_FUNNEL || e == E_PUCKER ||
                       e == E_ROLL_LOWER || e == E_ROLL_UPPER || e == E_SHRUG_LOWER || e == E_SHRUG_UPPER ||
                       e == E_BROW_INNER_UP || e == E_CHEEK_PUFF || e == E_TONGUE_OUT;
            if (sym)
                for (uint32_t v = 0; v < b->nv; ++v) {
                    uint32_t m = b->mirror[v];
                    if (m == v) d[v].x = 0;
                    else if (b->v0[v].x > 0 && b->mirror[m] == v) d[m] = kly_v3(-d[v].x, d[v].y, d[v].z);
                }
        }
        base_add_target(b, char_expression_names[e], -1, 0, TK_EXPRESSION, 1, d, NULL, NULL);
    }
    kly_free(d);
    kly_free(dl);
    kly_free(x.vflags);
    kly_free(x.vhead);
    kly_free(x.jaw);
}
