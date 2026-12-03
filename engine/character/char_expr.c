/* Expression blend shapes: the 52 ARKit names, built from FACS action
 * units on the template face.
 *
 * Every action unit has a region mask on the template: a smooth bump of
 * compact support over the distance from its centre in the unit's
 * ellipsoidal metric placed from the face's landmarks (exactly zero beyond
 * it): the straight-line distance where the skin between is smooth, the
 * distance along the skin (a geodesic over the template's quad sides and
 * diagonals) where that is much longer, gated by the face labels (lips, lids, sockets, the mouth
 * interior) and the jaw's skin weights, so a shape moves only the region
 * its muscles reach and doesn't reach across a gap the skin goes round
 * (from the lips into the nostrils, over the lid fold onto the brow, from
 * the cheek into the eye's corner). Lip vertices read their units at the
 * seam (straight-line distance, so both lips of a column move alike). Each ARKit shape is then authored as a short
 * list of action units with a displacement per unit (a direction in the
 * face frame, a pull towards a point, or a rotation about a pivot), still
 * computed procedurally from the landmarks, so any base generated with the
 * same topology gets the same shapes. Eyelids rotate about the eyeball
 * centre (a closed lid never cuts into the eye, and the upper lid stops at
 * the lower one), the jaw rotates about its joint with the lower-jaw
 * weights. Right-side shapes are exact mirrors of the left ones and the
 * symmetric shapes are exactly symmetric.
 *
 * Teeth and tongue are bake-time parts; the bake moves them with the jaw
 * shapes and tongueOut. */
#include "character_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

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

/* ---- action units ---- */

/* The FACS action units the ARKit set is made of (left side; the masks of
 * symmetric shapes fold x). */
enum {
    AU1,  /* inner brow raiser (frontalis, medial) */
    AU2,  /* outer brow raiser (frontalis, lateral) */
    AU4,  /* brow lowerer (corrugator, procerus) */
    AU6,  /* cheek raiser (orbicularis oculi, orbital) */
    AU9,  /* nose wrinkler (levator labii alaeque nasi) */
    AU10, /* upper lip raiser */
    AU12, /* lip corner puller (zygomaticus major) */
    AU14, /* dimpler (buccinator) */
    AU15, /* lip corner depressor */
    AU16, /* lower lip depressor */
    AU17, /* chin raiser (mentalis) */
    AU18, /* lip pucker (incisivii) */
    AU20, /* lip stretcher (risorius) */
    AU22, /* lip funneler */
    AU24, /* lip pressor */
    AU28, /* lip suck (roll in) */
    AU33, /* cheek blow */
    AU_PERIORAL, /* the lips and the skin right around them (mouth shifts) */
    AU_COUNT
};

#define LID_BINS 16
#define LID_LO 25
#define LID_LO_MIN (-0.66f)
#define LID_LO_MAX 0.30f
typedef struct ExprCtx {
    const CharBase *b;
    const CharBody *bd;
    uint16_t *vflags; /* OR of face flags */
    uint8_t *vhead;   /* vertex belongs to the head part */
    float *jaw;       /* jaw skin weight */
    float *mask;      /* AU_COUNT per vertex, left side */
    float *mask_sym;  /* AU_COUNT per vertex, folded (both sides) */
    /* the left lower lid's top by x across the eye (LID_BINS bins over
     * [-1.2r, 1.2r]) after the lower lid's own turn by an angle (LID_LO
     * steps over [LID_LO_MIN, LID_LO_MAX]): the highest point (its
     * height over the eye's centre) any of its vertices there turns to,
     * so a closing upper lid stops at it (the lid has a thickness: its
     * outer vertices turn by other weights than its rim's, and any of them
     * may come out highest) */
    float rim_lo[LID_LO][LID_BINS];
    /* the upper lid's lowest elevation by x at rest: a rising lower lid
     * stops short of it (a squint's lower lid where the almond's corners
     * leave the lids close) */
    float rim_up[LID_BINS];
    /* geodesic masks: while probing, the bump a unit asks for is recorded
     * (its centre and radii); while evaluating, a vertex's bump reads its
     * surface distance (geo, per vertex; NULL: straight-line) */
    bool probe;
    KlyVec3 probe_c, probe_r;
    const float *geo;
    /* the lips' vertices (upper only, lower only) and their mesh edges
     * (two vertices each): the seams lip_guard_n keeps apart */
    uint32_t *lip_v[2], lip_nv[2];
    uint32_t *lip_e[2], lip_ne[2];
} ExprCtx;

/* Smooth bump of compact support: 1 at the centre, 0 at and beyond the
 * ellipsoid with radii r (C1, so shapes have no visible edge). */
static float bump(KlyVec3 p, KlyVec3 c, KlyVec3 r) {
    float dx = (p.x - c.x) / r.x, dy = (p.y - c.y) / r.y, dz = (p.z - c.z) / r.z;
    float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 >= 1.0f) return 0.0f;
    float t = 1.0f - d2;
    return t * t;
}

/* An action unit's bump at vertex v: its surface distance when the masks
 * are being made geodesic (the centre and radii recorded first). */
static float au_bump(ExprCtx *x, uint32_t v, KlyVec3 p, KlyVec3 c, KlyVec3 r) {
    if (x->probe) {
        x->probe_c = c, x->probe_r = r;
        return 0.0f;
    }
    if (!x->geo) return bump(p, c, r);
    /* the straight-line distance, unless the way round over the skin is
     * much longer (a gap or a fold between): then the way round, taking
     * over gradually as the way round grows (the mask stays continuous on
     * any base, where a threshold would cut a step into it wherever the
     * ratio crosses it between neighbouring vertices) */
    float dx = (p.x - c.x) / r.x, dy = (p.y - c.y) / r.y, dz = (p.z - c.z) / r.z;
    float e = sqrtf(dx * dx + dy * dy + dz * dz), g = x->geo[v];
    float k = g >= 1e8f ? 1.0f : cm_smoothstep(1.3f * e + 0.06f, 1.7f * e + 0.14f, g);
    float d = k >= 1.0f ? g : e + k * (g - e);
    if (d >= 1.0f) return 0.0f;
    float t = 1.0f - d * d;
    return t * t;
}

static KlyVec3 rot_about(KlyVec3 p, KlyVec3 pivot, KlyVec3 axis, float ang) {
    return kly_v3_add(pivot, cm_rotate(kly_v3_sub(p, pivot), axis, ang));
}

/* Lip labels: upper only, lower only. */
static bool lip_upper(const ExprCtx *x, uint32_t v) {
    return (x->vflags[v] & FL_LIP_UPPER) && !(x->vflags[v] & FL_LIP_LOWER);
}
static bool lip_lower(const ExprCtx *x, uint32_t v) {
    return (x->vflags[v] & FL_LIP_LOWER) && !(x->vflags[v] & FL_LIP_UPPER);
}
static bool lip_any(const ExprCtx *x, uint32_t v) { return (x->vflags[v] & (FL_LIP_UPPER | FL_LIP_LOWER)) != 0; }
static bool lid_or_socket(const ExprCtx *x, uint32_t v) {
    return (x->vflags[v] & (FL_LID_UPPER | FL_LID_LOWER | FL_EYE_SOCKET)) != 0;
}

/* Mask of one action unit at a template position (left side). */
static float au_mask(ExprCtx *x, uint32_t v, KlyVec3 p, int au) {
    const CharBody *bd = x->bd;
    if (!x->vhead[v]) return 0.0f;
    KlyVec3 m = bd->land[L_MOUTH], ml = bd->land[L_MOUTH_L], brow = bd->land[L_BROW], eye = bd->joint[J_EYE_L];
    KlyVec3 tip = bd->land[L_NOSE_TIP], chin = bd->land[L_CHIN];
    float er = bd->eye_radius, mw = ml.x - m.x;
    uint16_t fl = x->vflags[v];
    bool inner = (fl & FL_MOUTH_IN) && !(fl & (FL_LIP_UPPER | FL_LIP_LOWER));
    if ((fl & FL_EYE_SOCKET) || inner) return 0.0f;
    switch (au) {
    case AU1:
        if (lid_or_socket(x, v)) return 0.0f;
        return au_bump(x, v, p, kly_v3(eye.x - 0.55f * 0.032f, brow.y + 0.002f, brow.z - 0.002f), kly_v3(0.020f, 0.024f, 0.022f));
    case AU2:
        if (lid_or_socket(x, v)) return 0.0f;
        return au_bump(x, v, p, kly_v3(eye.x + 0.014f, brow.y + 0.002f, brow.z - 0.014f), kly_v3(0.022f, 0.024f, 0.026f));
    case AU4:
        if (lid_or_socket(x, v)) return 0.0f;
        return au_bump(x, v, p, kly_v3(eye.x - 0.010f, brow.y - 0.004f, brow.z - 0.002f), kly_v3(0.024f, 0.020f, 0.022f));
    case AU6: {
        /* the lower orbit and the cheek under it; the lower lid rides up a little */
        /* the lids themselves only turn about the eye (lid()), so they
         * never sink into it */
        if (fl & (FL_LID_UPPER | FL_LID_LOWER)) return 0.0f;
        return au_bump(x, v, p, kly_v3(eye.x + 0.006f, eye.y - 0.024f, eye.z + 0.002f), kly_v3(0.028f, 0.020f, 0.026f));
    }
    case AU9:
        if (lid_or_socket(x, v)) return 0.0f;
        return au_bump(x, v, p, kly_v3(0.010f, tip.y + 0.016f, tip.z - 0.014f), kly_v3(0.014f, 0.020f, 0.018f));
    case AU10: {
        if (lip_lower(x, v)) return 0.0f;
        return au_bump(x, v, p, kly_v3(m.x + 0.45f * mw, m.y + 0.006f, m.z - 0.002f), kly_v3(0.016f, 0.013f, 0.022f));
    }
    case AU12:
        return au_bump(x, v, p, kly_v3(ml.x + 0.004f, ml.y + 0.004f, ml.z - 0.004f), kly_v3(0.024f, 0.022f, 0.026f));
    case AU14: return au_bump(x, v, p, kly_v3(ml.x + 0.006f, ml.y, ml.z - 0.004f), kly_v3(0.014f, 0.014f, 0.016f));
    case AU15:
        if (lip_upper(x, v)) return 0.0f;
        return au_bump(x, v, p, kly_v3(ml.x + 0.002f, ml.y - 0.010f, ml.z - 0.002f), kly_v3(0.018f, 0.020f, 0.022f));
    case AU16:
        if (lip_upper(x, v)) return 0.0f;
        return au_bump(x, v, p, kly_v3(m.x + 0.45f * mw, m.y - 0.010f, m.z - 0.002f), kly_v3(0.016f, 0.014f, 0.022f));
    case AU17:
        if (lip_upper(x, v)) return 0.0f;
        return au_bump(x, v, p, kly_v3(0.0f, 0.5f * (m.y + chin.y) - 0.004f, chin.z + 0.004f), kly_v3(0.022f, 0.024f, 0.022f));
    case AU18:
    case AU22:
    case AU24:
    case AU28: {
        /* the lips, fading out over the skin around them */
        float r = au == AU18 ? 1.25f : au == AU22 ? 1.15f : 1.0f;
        float w = au_bump(x, v, p, kly_v3(m.x, m.y, m.z - 0.004f), kly_v3((mw + 0.010f) * r, 0.020f * r, 0.026f));
        if (!lip_any(x, v)) w *= au == AU24 || au == AU28 ? 0.0f : 0.45f;
        return w;
    }
    case AU20: return au_bump(x, v, p, kly_v3(ml.x + 0.006f, ml.y - 0.002f, ml.z - 0.006f), kly_v3(0.024f, 0.020f, 0.026f));
    case AU33:
        if (lip_any(x, v)) return 0.0f;
        return au_bump(x, v, p, kly_v3(m.x + 0.040f, m.y + 0.004f, m.z - 0.026f), kly_v3(0.030f, 0.030f, 0.030f));
    case AU_PERIORAL: return au_bump(x, v, p, kly_v3(m.x, m.y, m.z - 0.004f), kly_v3(mw + 0.016f, 0.026f, 0.030f));
    default: KLY_UNUSED(er); return 0.0f;
    }
}

/* Masks of a vertex: left side, and folded onto the left (x -> |x|). */
static float AUL(const ExprCtx *x, uint32_t v, int au) { return x->mask[(size_t)v * AU_COUNT + (size_t)au]; }
static float AUS(const ExprCtx *x, uint32_t v, int au) { return x->mask_sym[(size_t)v * AU_COUNT + (size_t)au]; }

/* Lid weights of a vertex around the left eye: overall falloff w, upper
 * and lower lid shares u, l (by elevation, fading at the corners). */
static bool lid_weights(const ExprCtx *x, KlyVec3 p, float *w, float *u, float *l) {
    KlyVec3 e = x->bd->joint[J_EYE_L];
    float r = x->bd->eye_radius;
    KlyVec3 d = kly_v3_sub(p, e);
    float len = kly_v3_len(d);
    if (len > 2.6f * r || d.z < -0.6f * r) return false;
    *w = cm_smoothstep(2.6f * r, 1.2f * r, len);
    float el = len > 1e-6f ? d.y / len : 0;
    float side = len > 1e-6f ? fabsf(d.x) / len : 0;
    float corner = 1.0f - cm_smoothstep(0.80f, 0.97f, side);
    *u = cm_smoothstep(-0.12f, 0.22f, el) * corner;
    *l = cm_smoothstep(0.12f, -0.22f, el) * corner;
    return true;
}

static float lid_bin_at(const float *t, float dx, float r) {
    float f = (dx / (1.2f * r) * 0.5f + 0.5f) * (float)(LID_BINS - 1);
    f = cm_clamp(f, 0.0f, (float)(LID_BINS - 1));
    int i = (int)f;
    if (i >= LID_BINS - 1) return t[LID_BINS - 1];
    return cm_lerp(t[i], t[i + 1], f - (float)i);
}

/* A lower lid vertex's turn (radians, negative = up) at elevation th
 * and x offset dx: a rise stops a little under the upper lid's rest. */
static float lid_lo_turn(const ExprCtx *x, float dx, float r, float th, float ang) {
    if (ang >= 0) return ang;
    float cap = lid_bin_at(x->rim_up, dx, r) - 0.06f;
    return fmaxf(ang, fminf(0.0f, th - cap));
}

/* The lower lid's top at dx after its turn by lo_ang (linear between the
 * table's steps: the top is convex in the angle, so that errs high). */
static float lid_lo_top(const ExprCtx *x, float dx, float r, float lo_ang) {
    float f = (lo_ang - LID_LO_MIN) / (LID_LO_MAX - LID_LO_MIN) * (float)(LID_LO - 1);
    f = cm_clamp(f, 0.0f, (float)(LID_LO - 1));
    int i = (int)f;
    if (i >= LID_LO - 1) return lid_bin_at(x->rim_lo[LID_LO - 1], dx, r);
    return cm_lerp(lid_bin_at(x->rim_lo[i], dx, r), lid_bin_at(x->rim_lo[i + 1], dx, r), f - (float)i);
}

/* Lid opening for the left eye: upper and lower lid angles (radians,
 * positive = downwards) and a yaw (positive = outwards). Rotations are
 * about the eyeball centre, so lids slide over the eye; a closing upper
 * lid turns at most until its rim meets the lower rim (after the lower
 * lid's own turn), less a small gap, and then by the share `close` of
 * that turn (a partial blink). */
static KlyVec3 lid_ex(const ExprCtx *x, uint32_t v, float up_ang, float lo_ang, float yaw, float close) {
    KlyVec3 p = x->b->v0[v], e = x->bd->joint[J_EYE_L];
    float r = x->bd->eye_radius, w, u, l;
    if (!lid_weights(x, p, &w, &u, &l)) return kly_v3(0, 0, 0);
    KlyVec3 q = p;
    if (u > 0 && up_ang != 0) {
        /* the upper lid folds under the brow: its turn fades out faster than the
         * lower lid's, so a closing lid doesn't drag the brow down */
        float a = up_ang * cm_smoothstep(1.9f * r, 1.2f * r, kly_v3_dist(p, e)) * u;
        if (a > 0) {
            float dx = p.x - e.x;
            /* the lower lid's top (its highest point after its own turn,
             * relative to the eye) less a small gap: the vertex turns down
             * to where it is that high, at its own distance from the turn's
             * axis (the lids have a thickness: an upper lid vertex further
             * out than the lower lid's top turns to a lower angle) */
            float lo_top = lid_lo_top(x, dx, r, lo_ang) + 0.03f * r;
            float py = p.y - e.y, pz = p.z - e.z, rho = sqrtf(py * py + pz * pz);
            float sn = cm_clamp(lo_top / fmaxf(rho, 1e-6f), -1.0f, 1.0f);
            float room = cm_atan2(py, pz) - cm_atan2(sn, sqrtf(1.0f - sn * sn));
            a = fminf(a, fmaxf(room, 0.0f)) * close;
        }
        q = rot_about(q, e, kly_v3(1, 0, 0), a);
    }
    if (l > 0 && lo_ang != 0)
        q = rot_about(q, e, kly_v3(1, 0, 0), lid_lo_turn(x, p.x - e.x, r, cm_atan2(p.y - e.y, p.z - e.z), lo_ang * w * l));
    if (yaw != 0) q = rot_about(q, e, kly_v3(0, 1, 0), yaw * w * (u + l) * 0.5f);
    return kly_v3_sub(q, p);
}
static KlyVec3 lid(const ExprCtx *x, uint32_t v, float up_ang, float lo_ang, float yaw) { return lid_ex(x, v, up_ang, lo_ang, yaw, 1.0f); }

/* Fills the lower rim table from the template's lid vertices: per bin, the
 * highest lower-lid vertex and its lid weight, widened to its neighbours
 * (a closing upper lid must clear all of it). */
static void lid_rims(ExprCtx *x) {
    const CharBase *b = x->b;
    KlyVec3 e = x->bd->joint[J_EYE_L];
    float r = x->bd->eye_radius;
    for (int i = 0; i < LID_BINS; ++i) x->rim_up[i] = 1e9f;
    for (uint32_t v = 0; v < b->nv; ++v) {
        uint16_t fl = x->vflags[v];
        if (!(fl & FL_LID_UPPER) || (fl & FL_LID_LOWER)) continue;
        KlyVec3 d = kly_v3_sub(b->v0[v], e);
        if (b->v0[v].x <= 0 || kly_v3_len(d) > 1.6f * r || d.z < 0) continue;
        int bin = (int)((d.x / (1.2f * r) * 0.5f + 0.5f) * (float)(LID_BINS - 1) + 0.5f);
        if (bin < 0 || bin >= LID_BINS) continue;
        x->rim_up[bin] = fminf(x->rim_up[bin], cm_atan2(d.y, d.z));
    }
    {
        float *t = x->rim_up;
        for (int pass = 0; pass < LID_BINS; ++pass)
            for (int i = 0; i < LID_BINS; ++i) {
                int n = i < LID_BINS / 2 ? i + 1 : i - 1;
                if (t[i] > 1e8f && t[n] < 1e8f) t[i] = t[n];
            }
        for (int i = 0; i < LID_BINS; ++i)
            if (t[i] > 1e8f) t[i] = 0.6f;
        float tl[LID_BINS];
        for (int i = 0; i < LID_BINS; ++i) {
            int a = i ? i - 1 : i, c = i + 1 < LID_BINS ? i + 1 : i;
            tl[i] = fminf(t[a], fminf(t[i], t[c]));
        }
        memcpy(t, tl, sizeof tl);
    }
    for (int k = 0; k < LID_LO; ++k)
        for (int i = 0; i < LID_BINS; ++i) x->rim_lo[k][i] = -1e9f;
    for (uint32_t v = 0; v < b->nv; ++v) {
        uint16_t fl = x->vflags[v];
        if (!(fl & FL_LID_LOWER) || (fl & FL_LID_UPPER)) continue;
        KlyVec3 d = kly_v3_sub(b->v0[v], e);
        if (b->v0[v].x <= 0 || kly_v3_len(d) > 1.6f * r || d.z < 0) continue;
        int bin = (int)((d.x / (1.2f * r) * 0.5f + 0.5f) * (float)(LID_BINS - 1) + 0.5f);
        if (bin < 0 || bin >= LID_BINS) continue;
        float th = cm_atan2(d.y, d.z), w, uu, ll;
        if (!lid_weights(x, b->v0[v], &w, &uu, &ll)) continue;
        for (int k = 0; k < LID_LO; ++k) {
            float lo = LID_LO_MIN + (LID_LO_MAX - LID_LO_MIN) * (float)k / (float)(LID_LO - 1);
            float rho = sqrtf(d.y * d.y + d.z * d.z);
            x->rim_lo[k][bin] = fmaxf(x->rim_lo[k][bin], rho * cm_sin(th - lid_lo_turn(x, d.x, r, th, lo * w * ll)));
        }
    }
    for (int k = 0; k < LID_LO; ++k) {
        float *t = x->rim_lo[k];
        /* empty bins take their neighbours' values (towards the centre) */
        for (int pass = 0; pass < LID_BINS; ++pass)
            for (int i = 0; i < LID_BINS; ++i) {
                int n = i < LID_BINS / 2 ? i + 1 : i - 1;
                if (t[i] < -1e8f && t[n] > -1e8f) t[i] = t[n];
            }
        for (int i = 0; i < LID_BINS; ++i)
            if (t[i] < -1e8f) t[i] = -0.6f * r;
        /* widened to the neighbours (a closing upper lid must clear all of it) */
        float tl[LID_BINS];
        for (int i = 0; i < LID_BINS; ++i) {
            int a = i ? i - 1 : i, c = i + 1 < LID_BINS ? i + 1 : i;
            tl[i] = fmaxf(t[a], fmaxf(t[i], t[c]));
        }
        memcpy(t, tl, sizeof tl);
    }
}

/* ---- geodesic masks ----
 *
 * A unit's distance from its centre over the head's surface in its own
 * metric (coordinates divided by the unit's radii): Dijkstra over the
 * template's quad edges from the vertices near the centre (their
 * straight-line distance), never through the mouth's interior or the eye
 * sockets. On smooth convex skin it is the straight-line distance (the
 * ellipsoid's bump); where the skin folds or a gap opens, it is longer
 * and the mask stops short of what lies across. */
typedef struct GeoHeap {
    uint32_t *v;
    float *d;
    uint32_t n;
} GeoHeap;

static bool geo_less(const GeoHeap *h, uint32_t i, uint32_t j) {
    return h->d[i] < h->d[j] || (h->d[i] == h->d[j] && h->v[i] < h->v[j]);
}

static void geo_push(GeoHeap *h, uint32_t v, float d) {
    uint32_t i = h->n++;
    h->v[i] = v, h->d[i] = d;
    while (i && geo_less(h, i, (i - 1) / 2)) {
        uint32_t p = (i - 1) / 2;
        uint32_t tv = h->v[p];
        float td = h->d[p];
        h->v[p] = h->v[i], h->d[p] = h->d[i], h->v[i] = tv, h->d[i] = td;
        i = p;
    }
}

static void geo_pop(GeoHeap *h, uint32_t *v, float *d) {
    *v = h->v[0], *d = h->d[0];
    h->n--;
    h->v[0] = h->v[h->n], h->d[0] = h->d[h->n];
    uint32_t i = 0;
    for (;;) {
        uint32_t l = 2 * i + 1, r = l + 1, m = i;
        if (l < h->n && geo_less(h, l, m)) m = l;
        if (r < h->n && geo_less(h, r, m)) m = r;
        if (m == i) break;
        uint32_t tv = h->v[m];
        float td = h->d[m];
        h->v[m] = h->v[i], h->d[m] = h->d[i], h->v[i] = tv, h->d[i] = td;
        i = m;
    }
}

/* The head's surface graph: per vertex its quad-edge neighbours (CSR). */
typedef struct GeoGraph {
    uint32_t *start, *adj;
    uint8_t *walk; /* may be crossed */
} GeoGraph;

static void geo_graph(const ExprCtx *x, GeoGraph *g) {
    const CharBase *b = x->b;
    g->start = kly_calloc(b->nv + 1, sizeof(uint32_t));
    g->walk = kly_calloc(b->nv ? b->nv : 1, 1);
    for (uint32_t v = 0; v < b->nv; ++v) g->walk[v] = x->vhead[v] && !(x->vflags[v] & FL_EYE_SOCKET) &&
                                                   !((x->vflags[v] & FL_MOUTH_IN) && !(x->vflags[v] & (FL_LIP_UPPER | FL_LIP_LOWER)));
    /* quad sides and diagonals (closer to the surface distance than sides alone) */
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) g->start[b->quads[4 * f + k] + 1] += 3;
    for (uint32_t v = 0; v < b->nv; ++v) g->start[v + 1] += g->start[v];
    g->adj = kly_alloc(sizeof(uint32_t) * (g->start[b->nv] ? g->start[b->nv] : 1));
    uint32_t *fill = kly_calloc(b->nv ? b->nv : 1, sizeof(uint32_t));
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) {
            uint32_t a = b->quads[4 * f + k], c = b->quads[4 * f + (k + 1) % 4];
            g->adj[g->start[a] + fill[a]++] = c;
            g->adj[g->start[c] + fill[c]++] = a;
            if (k < 2) {
                uint32_t o = b->quads[4 * f + k + 2];
                g->adj[g->start[a] + fill[a]++] = o;
                g->adj[g->start[o] + fill[o]++] = a;
            }
        }
    kly_free(fill);
}

static void geo_graph_free(GeoGraph *g) {
    kly_free(g->start);
    kly_free(g->adj);
    kly_free(g->walk);
}

/* Normalised surface distance from centre c in the metric of radii r. */
static void geo_distance(const ExprCtx *x, const GeoGraph *g, KlyVec3 c, KlyVec3 r, float *d, GeoHeap *h) {
    const CharBase *b = x->b;
    KlyVec3 ir = kly_v3(1.0f / r.x, 1.0f / r.y, 1.0f / r.z);
    h->n = 0;
    /* seeds: the surface nearest the centre (which may lie under the skin),
     * at their straight-line distance */
    float emin = 1e9f;
    for (uint32_t v = 0; v < b->nv; ++v) {
        d[v] = 1e9f;
        if (!g->walk[v]) continue;
        KlyVec3 q = kly_v3_sub(b->v0[v], c);
        d[v] = kly_v3_len(kly_v3(q.x * ir.x, q.y * ir.y, q.z * ir.z));
        emin = fminf(emin, d[v]);
    }
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (d[v] < 1.0f && d[v] <= emin + 0.3f) geo_push(h, v, d[v]);
        else d[v] = 1e9f;
    }
    while (h->n) {
        uint32_t v;
        float dv;
        geo_pop(h, &v, &dv);
        if (dv > d[v] || dv >= 1.0f) continue;
        for (uint32_t k = g->start[v]; k < g->start[v + 1]; ++k) {
            uint32_t u = g->adj[k];
            if (!g->walk[u]) continue;
            KlyVec3 q = kly_v3_sub(b->v0[u], b->v0[v]);
            float nd = dv + kly_v3_len(kly_v3(q.x * ir.x, q.y * ir.y, q.z * ir.z));
            if (nd < d[u]) d[u] = nd, geo_push(h, u, nd);
        }
    }
}

/* Pull of the lips towards (or away from) the mouth centre. */
static KlyVec3 radial(KlyVec3 p, KlyVec3 c, float sx, float sy, float dz) {
    return kly_v3((c.x - p.x) * sx, (c.y - p.y) * sy, dz);
}

/* One shape, left side (symmetric shapes read the folded masks). */
static KlyVec3 expr_left(const ExprCtx *x, int e, uint32_t v) {
    const CharBody *bd = x->bd;
    KlyVec3 p = x->b->v0[v];
    if (!x->vhead[v]) return kly_v3(0, 0, 0);
    KlyVec3 m = bd->land[L_MOUTH], eye = bd->joint[J_EYE_L];
    float jw = x->jaw[v];
    bool lu = lip_upper(x, v), ll = lip_lower(x, v);
    /* left-side shapes fade out across the mid-line */
    float lw = cm_smoothstep(-0.006f, 0.008f, p.x);
    switch (e) {
    /* eyes: AU43 closure, AU5 lid raiser, AU7 lid tightener, gaze (AU61-64) */
    case E_BLINK: return lid(x, v, 1.75f, -0.16f, 0); /* stops at the lower lid */
    case E_LOOK_DOWN: return lid(x, v, 0.16f, 0.16f, 0); /* both lids alike: sums with a blink stay closed, not crossed */
    case E_LOOK_IN: return lid(x, v, 0, 0, -0.10f);
    case E_LOOK_OUT: return lid(x, v, 0, 0, 0.10f);
    case E_LOOK_UP: return lid(x, v, -0.18f, -0.06f, 0);
    case E_SQUINT: { /* AU7 + a touch of AU6 just under the eye */
        float near = cm_smoothstep(2.6f * bd->eye_radius, 2.0f * bd->eye_radius, kly_v3_dist(p, eye));
        return kly_v3_add(lid(x, v, 0.10f, -0.30f, 0), kly_v3_scale(kly_v3(0, 0.0022f, 0.0006f), AUL(x, v, AU6) * near));
    }
    case E_WIDE: return lid(x, v, -0.28f, 0.06f, 0);
    /* jaw: AU26 drop, AU29 thrust, AU30 sideways (lower-jaw weights) */
    case E_JAW_FORWARD: return kly_v3(0, 0, 0.006f * jw);
    case E_JAW_LEFT: return kly_v3(0.006f * jw, 0, 0);
    case E_JAW_RIGHT: return kly_v3(-0.006f * jw, 0, 0);
    case E_JAW_OPEN: {
        if (jw <= 0) return kly_v3(0, 0, 0);
        return kly_v3_sub(rot_about(p, bd->joint[J_JAW], kly_v3(1, 0, 0), 0.30f * jw), p);
    }
    case E_MOUTH_CLOSE: {
        /* lips together while the jaw is open (AU24 against AU26): the lower
         * lip comes back up most of the jaw's turn, the upper lip meets it */
        float w = AUS(x, v, AU24);
        if (ll) return kly_v3_sub(rot_about(p, bd->joint[J_JAW], kly_v3(1, 0, 0), -0.255f * jw * fmaxf(w, 0.55f)), p);
        if (lu) return kly_v3(0, -0.0032f * w, 0.0004f * w);
        return kly_v3(0, 0, 0);
    }
    case E_FUNNEL: { /* AU22: lips flare outwards into a funnel, the opening grows */
        float w = AUS(x, v, AU22);
        KlyVec3 d = radial(p, m, 0.20f, -0.30f, 0.007f);
        return kly_v3_scale(d, w);
    }
    case E_PUCKER: { /* AU18: lips pushed together forward */
        float w = AUS(x, v, AU18);
        KlyVec3 d = radial(p, m, 0.40f, 0.12f, 0.008f);
        return kly_v3_scale(d, w);
    }
    case E_MOUTH_LEFT: return kly_v3_scale(kly_v3(0.008f, 0, -0.0012f), AUS(x, v, AU_PERIORAL));
    case E_SMILE_L: { /* AU12, with AU6 lifting the cheek (below the eye) */
        float below = cm_smoothstep(eye.y - 1.2f * bd->eye_radius, eye.y - 2.0f * bd->eye_radius, p.y);
        return kly_v3_add(kly_v3_scale(kly_v3(0.0050f, 0.0075f, -0.0044f), AUL(x, v, AU12)),
                          kly_v3_scale(kly_v3(0, 0.0026f, 0.0016f), AUL(x, v, AU6) * below));
    }
    case E_FROWN_L: return kly_v3_scale(kly_v3(0.0010f, -0.0058f, -0.0010f), AUL(x, v, AU15));
    case E_DIMPLE_L: return kly_v3_scale(kly_v3(0.0020f, 0.0003f, -0.0040f), AUL(x, v, AU14));
    case E_STRETCH_L: return kly_v3_scale(kly_v3(0.0060f, -0.0028f, -0.0030f), AUL(x, v, AU20));
    case E_ROLL_LOWER: { /* AU28 lower: the lower lip curls in towards the seam */
        float w = AUS(x, v, AU28);
        return ll ? kly_v3(0, (m.y - p.y) * 0.30f * w, -0.0042f * w) : kly_v3(0, 0, 0);
    }
    case E_ROLL_UPPER: {
        float w = AUS(x, v, AU28);
        return lu ? kly_v3(0, (m.y - p.y) * 0.30f * w, -0.0042f * w) : kly_v3(0, 0, 0);
    }
    case E_SHRUG_LOWER: /* AU17: the chin boss pushes the lower lip up and out */
        return kly_v3_scale(kly_v3(0, 0.0034f, 0.0022f), AUS(x, v, AU17));
    case E_SHRUG_UPPER: /* AU10, both sides, small */
        return kly_v3_scale(kly_v3(0, 0.0026f, 0.0010f), AUS(x, v, AU10));
    case E_PRESS_L: { /* AU24, one side: lips flatten against each other */
        float w = AUL(x, v, AU24) * lw;
        /* the lips flatten against each other: thinner, a little back */
        if (lu || ll) return kly_v3(0, (m.y - p.y) * 0.18f * w, -0.0010f * w);
        return kly_v3(0, 0, 0);
    }
    case E_LOWER_DOWN_L: return kly_v3_scale(kly_v3(0, -0.0050f, 0.0010f), AUL(x, v, AU16) * lw);
    case E_UPPER_UP_L: return kly_v3_scale(kly_v3(0, 0.0050f, 0.0010f), AUL(x, v, AU10) * lw);
    case E_BROW_DOWN_L: return kly_v3_scale(kly_v3(-0.0020f, -0.0050f, 0.0010f), AUL(x, v, AU4));
    case E_BROW_INNER_UP: return kly_v3_scale(kly_v3(0, 0.0060f, 0), AUS(x, v, AU1));
    case E_BROW_OUTER_UP_L: return kly_v3_scale(kly_v3(0, 0.0060f, 0), AUL(x, v, AU2));
    case E_CHEEK_PUFF: { /* AU33, both cheeks */
        float s = p.x >= 0 ? 1.0f : -1.0f;
        return kly_v3_scale(kly_v3(0.0060f * s, 0, 0.0040f), AUS(x, v, AU33));
    }
    case E_CHEEK_SQUINT_L: return kly_v3_scale(kly_v3(0, 0.0040f, 0.0010f), AUL(x, v, AU6));
    case E_SNEER_L: return kly_v3_scale(kly_v3(0, 0.0030f, 0.0010f), AUL(x, v, AU9));
    case E_TONGUE_OUT: /* AU19: the lower lip gives way to the tongue */
        return ll ? kly_v3_scale(kly_v3(0, -0.0015f, 0.0005f), AUS(x, v, AU18)) : kly_v3(0, 0, 0);
    default: KLY_UNUSED(eye); return kly_v3(0, 0, 0);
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

static bool symmetric(int e) {
    return e == E_JAW_FORWARD || e == E_JAW_OPEN || e == E_MOUTH_CLOSE || e == E_FUNNEL || e == E_PUCKER ||
           e == E_ROLL_LOWER || e == E_ROLL_UPPER || e == E_SHRUG_LOWER || e == E_SHRUG_UPPER || e == E_BROW_INNER_UP ||
           e == E_CHEEK_PUFF || e == E_TONGUE_OUT;
}

/* ---- lip contact ---- */

/* A lip's vertices per 0.25 mm column of x: the lowest upper-lip (or
 * highest lower-lip) point, missing columns interpolated (the seal's gap
 * along the seam, lip_gaps). */
#define LIP_COLS 400
#define LIP_X0 (-0.05f)
#define LIP_DX 0.00025f

static void lip_envelope(const ExprCtx *x, const KlyVec3 *d, bool upper, float *env) {
    const CharBase *b = x->b;
    for (int i = 0; i < LIP_COLS; ++i) env[i] = upper ? 1e9f : -1e9f;
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (upper ? !lip_upper(x, v) : !lip_lower(x, v)) continue;
        KlyVec3 p = kly_v3_add(b->v0[v], d[v]);
        int c = (int)floorf((p.x - LIP_X0) / LIP_DX);
        if (c < 0 || c >= LIP_COLS) continue;
        env[c] = upper ? fminf(env[c], p.y) : fmaxf(env[c], p.y);
    }
    /* fill the gaps linearly between filled columns */
    int last = -1;
    for (int i = 0; i < LIP_COLS; ++i) {
        bool set = upper ? env[i] < 1e8f : env[i] > -1e8f;
        if (!set) continue;
        if (last >= 0)
            for (int k = last + 1; k < i; ++k) env[k] = cm_lerp(env[last], env[i], (float)(k - last) / (float)(i - last));
        last = i;
    }
}

/* The seam as a continuous curve: per lip, the lower (upper lip) or upper
 * (lower lip) envelope of its mesh edges seen from the front, at any x the
 * lowest (highest) point of the lip's edges spanning it. It moves with the
 * vertices continuously, so a shape that shifts the mouth sideways moves
 * it only as far as it moves the lip (columns of a fixed width gain or
 * lose a vertex as the shift carries it across them, and the guard's
 * correction jumped with it). Two such piecewise linear envelopes are
 * furthest through each other at one of their vertices' x (between those
 * the difference of the upper's minimum and the lower's maximum of lines
 * is convex), so checking every lip vertex against the other lip's
 * envelope finds every crossing. The edges are listed per 0.25 mm column
 * of x for the queries only (an edge in every column it spans: exact). */
typedef struct LipSeam {
    uint32_t start[LIP_COLS + 1];
    uint32_t *col;   /* per column the edges spanning it */
    float (*seg)[4]; /* per edge: its ends' x and y, left end first */
    uint32_t cap;
} LipSeam;

static int lip_col(float px) { return (int)floorf((px - LIP_X0) / LIP_DX); }

static int cmp_u64_asc(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* Each lip's vertices (upper only, lower only, ascending) and the edges of
 * its faces between two of them (each once, ascending). */
static void lip_seams_init(ExprCtx *x) {
    const CharBase *b = x->b;
    for (int k = 0; k < 2; ++k) {
        KlyVec(uint32_t) vs = { 0 };
        KlyVec(uint64_t) keys = { 0 };
        for (uint32_t v = 0; v < b->nv; ++v)
            if (k ? lip_lower(x, v) : lip_upper(x, v)) kly_vec_push(&vs, v);
        for (uint32_t f = 0; f < b->nf; ++f)
            for (int c = 0; c < 4; ++c) {
                uint32_t p = b->quads[4 * f + c], q = b->quads[4 * f + (c + 1) % 4];
                bool in = k ? lip_lower(x, p) && lip_lower(x, q) : lip_upper(x, p) && lip_upper(x, q);
                if (in && p != q) kly_vec_push(&keys, p < q ? (uint64_t)p << 32 | q : (uint64_t)q << 32 | p);
            }
        if (keys.len > 1) qsort(keys.data, keys.len, sizeof(uint64_t), cmp_u64_asc);
        x->lip_e[k] = kly_alloc(sizeof(uint32_t) * 2 * (keys.len ? keys.len : 1));
        x->lip_ne[k] = 0;
        for (uint32_t i = 0; i < keys.len; ++i) {
            if (i && keys.data[i] == keys.data[i - 1]) continue;
            x->lip_e[k][2 * x->lip_ne[k]] = (uint32_t)(keys.data[i] >> 32);
            x->lip_e[k][2 * x->lip_ne[k] + 1] = (uint32_t)keys.data[i];
            x->lip_ne[k]++;
        }
        x->lip_v[k] = vs.data, x->lip_nv[k] = vs.len;
        kly_vec_free(&keys);
    }
}

/* lip k's (0 upper, 1 lower) seam at displacement d */
static void lip_seam_build(const ExprCtx *x, const KlyVec3 *d, int k, LipSeam *s) {
    const KlyVec3 *v0 = x->b->v0;
    const uint32_t *e = x->lip_e[k];
    uint32_t ne = x->lip_ne[k], fill[LIP_COLS];
    if (!s->seg) s->seg = kly_alloc(sizeof(float[4]) * (ne ? ne : 1));
    memset(s->start, 0, sizeof s->start);
    for (uint32_t i = 0; i < ne; ++i) {
        KlyVec3 pa = kly_v3_add(v0[e[2 * i]], d[e[2 * i]]), pb = kly_v3_add(v0[e[2 * i + 1]], d[e[2 * i + 1]]);
        if (pb.x < pa.x) {
            KlyVec3 t = pa;
            pa = pb, pb = t;
        }
        s->seg[i][0] = pa.x, s->seg[i][1] = pa.y, s->seg[i][2] = pb.x, s->seg[i][3] = pb.y;
        int c0 = lip_col(pa.x), c1 = lip_col(pb.x);
        if (c1 < 0 || c0 >= LIP_COLS) continue;
        c0 = c0 < 0 ? 0 : c0, c1 = c1 >= LIP_COLS ? LIP_COLS - 1 : c1;
        for (int c = c0; c <= c1; ++c) s->start[c + 1]++;
    }
    for (int c = 0; c < LIP_COLS; ++c) s->start[c + 1] += s->start[c], fill[c] = s->start[c];
    if (s->cap < s->start[LIP_COLS]) {
        kly_free(s->col);
        s->cap = s->start[LIP_COLS];
        s->col = kly_alloc(sizeof(uint32_t) * s->cap);
    }
    for (uint32_t i = 0; i < ne; ++i) {
        int c0 = lip_col(s->seg[i][0]), c1 = lip_col(s->seg[i][2]);
        if (c1 < 0 || c0 >= LIP_COLS) continue;
        c0 = c0 < 0 ? 0 : c0, c1 = c1 >= LIP_COLS ? LIP_COLS - 1 : c1;
        for (int c = c0; c <= c1; ++c) s->col[fill[c]++] = i;
    }
}

static void lip_seam_free(LipSeam *s) {
    kly_free(s->col);
    kly_free(s->seg);
}

/* The seam's height at px (NAN where no edge of the lip spans px). */
static float lip_seam_at(const LipSeam *s, bool upper, float px) {
    int c = lip_col(px);
    if (c < 0 || c >= LIP_COLS || s->start[c] == s->start[c + 1]) return NAN;
    float best = upper ? INFINITY : -INFINITY;
    bool any = false;
    for (uint32_t j = s->start[c]; j < s->start[c + 1]; ++j) {
        const float *g = s->seg[s->col[j]];
        if (px < g[0] || px > g[2]) continue;
        float y = g[2] > g[0] ? g[1] + (g[3] - g[1]) * ((px - g[0]) / (g[2] - g[0])) : upper ? fminf(g[1], g[3]) : fmaxf(g[1], g[3]);
        best = upper ? fminf(best, y) : fmaxf(best, y);
        any = true;
    }
    return any ? best : NAN;
}

/* A shape may not push one lip through the other: where a lip vertex
 * crosses the other lip's seam, both meet halfway (a few passes, each
 * against the seams at its start; only the crossing vertices move). */
static void lip_guard_n(const ExprCtx *x, KlyVec3 *d, int passes) {
    const CharBase *b = x->b;
    LipSeam seam[2];
    memset(seam, 0, sizeof seam);
    for (int pass = 0; pass < passes; ++pass) {
        lip_seam_build(x, d, 0, &seam[0]);
        lip_seam_build(x, d, 1, &seam[1]);
        bool any = false;
        for (int k = 0; k < 2; ++k)
            for (uint32_t i = 0; i < x->lip_nv[k]; ++i) {
                uint32_t v = x->lip_v[k][i];
                KlyVec3 p = kly_v3_add(b->v0[v], d[v]);
                float other = lip_seam_at(&seam[1 - k], k == 1, p.x);
                if (isnan(other)) continue;
                float over = k == 0 ? other - p.y : p.y - other;
                if (over <= 0) continue;
                d[v].y += k == 0 ? 0.5f * over + 1e-5f : -0.5f * over - 1e-5f;
                any = true;
            }
        if (!any) break;
    }
    lip_seam_free(&seam[0]);
    lip_seam_free(&seam[1]);
}

static void lip_guard(const ExprCtx *x, KlyVec3 *d) { lip_guard_n(x, d, 6); }

static bool lip_shape(int e) { return (e >= E_JAW_FORWARD && e <= E_UPPER_UP_R) || e == E_CHEEK_PUFF || e == E_TONGUE_OUT; }

/* One shape at weight f (f < 0: full) or, with e2 >= 0, the pair e and
 * e2 together at full weight, left side (symmetric shapes read the folded
 * masks). Weighted and combined shapes compose their turns (lids and the
 * jaw turn about their pivots by the summed angle, stopping where a full
 * shape stops) instead of summing chords. */
static KlyVec3 expr_left_at(const ExprCtx *x, int e, int e2, float f, uint32_t v) {
    if (e2 < 0 && f < 0) return expr_left(x, e, v);
    KlyVec3 p = x->b->v0[v];
    if (!x->vhead[v]) return kly_v3(0, 0, 0);
    const CharBody *bd = x->bd;
    if (e2 < 0) {
        switch (e) {
        /* each vertex of the upper lid the same share of its way down to the
         * lower lid (a turn by a share of the full angle would close the
         * almond's opening well before the end) */
        case E_BLINK: return lid_ex(x, v, 1.75f, -0.16f * f, 0, f);
        case E_JAW_OPEN: {
            float jw = x->jaw[v];
            if (jw <= 0) return kly_v3(0, 0, 0);
            return kly_v3_sub(rot_about(p, bd->joint[J_JAW], kly_v3(1, 0, 0), 0.30f * jw * f), p);
        }
        default: return kly_v3_scale(expr_left(x, e, v), f);
        }
    }
    KlyVec3 sa = expr_left(x, e, v), sb = expr_left(x, e2, v);
    static const struct { int e; float up, lo, yaw; } lids[] = {
        { E_SQUINT, 0.10f, -0.30f, 0 }, { E_WIDE, -0.28f, 0.06f, 0 }, { E_LOOK_UP, -0.18f, -0.06f, 0 }, { E_LOOK_DOWN, 0.16f, 0.16f, 0 },
    };
    for (size_t k = 0; e == E_BLINK && k < KLY_ARRAY_COUNT(lids); ++k)
        if (lids[k].e == e2) {
            /* one lid turn by both angles (stopping at the lower lid), and the rest of the other shape (the squint's cheek) */
            KlyVec3 rest = kly_v3_sub(sb, lid(x, v, lids[k].up, lids[k].lo, lids[k].yaw));
            return kly_v3_add(lid(x, v, 1.75f + lids[k].up, -0.16f + lids[k].lo, lids[k].yaw), rest);
        }
    if (e == E_JAW_OPEN && e2 == E_MOUTH_CLOSE) {
        /* the lower lip turns by the jaw's angle less the close's (one rotation) */
        float jw = x->jaw[v], w = AUS(x, v, AU24);
        if (lip_lower(x, v) && jw > 0)
            return kly_v3_sub(rot_about(p, bd->joint[J_JAW], kly_v3(1, 0, 0), 0.30f * jw - 0.255f * jw * fmaxf(w, 0.55f)), p);
        return kly_v3_add(sa, sb);
    }
    if (e == E_JAW_OPEN && e2 == E_FUNNEL) {
        /* the funnel on the opened mouth: about the mouth's centre moved down
         * half the lower lip's way, from where the jaw put the vertex */
        KlyVec3 m = bd->land[L_MOUTH];
        KlyVec3 m1 = kly_v3_lerp(m, rot_about(m, bd->joint[J_JAW], kly_v3(1, 0, 0), 0.30f), 0.5f);
        KlyVec3 p1 = kly_v3_add(p, sa);
        return kly_v3_add(sa, kly_v3_scale(radial(p1, m1, 0.20f, -0.30f, 0.007f), AUS(x, v, AU22)));
    }
    if (e == E_SMILE_L && e2 == E_CHEEK_SQUINT_L) {
        /* the cheek raiser (AU6) of both once: the larger lift of the two per axis */
        KlyVec3 eye = bd->joint[J_EYE_L];
        float below = cm_smoothstep(eye.y - 1.2f * bd->eye_radius, eye.y - 2.0f * bd->eye_radius, p.y);
        KlyVec3 s6 = kly_v3_scale(kly_v3(0, 0.0026f, 0.0016f), AUL(x, v, AU6) * below);
        KlyVec3 c6 = sb;
        KlyVec3 both = kly_v3(fmaxf(s6.x, c6.x), fmaxf(s6.y, c6.y), fmaxf(s6.z, c6.z));
        return kly_v3_add(kly_v3_sub(sa, s6), both);
    }
    return kly_v3_add(sa, sb);
}

/* The full shape of expression e (or pair e, e2; or e at weight f) on
 * every vertex: the left definition mirrored for right shapes, lips kept
 * from crossing, symmetric shapes exactly symmetric. dl is scratch. */
static void expr_full(const ExprCtx *x, int e, int e2, float f, KlyVec3 *d, KlyVec3 *dl) {
    const CharBase *b = x->b;
    int src = mirror_of(e), src2 = e2 >= 0 ? mirror_of(e2) : -1;
    if (src >= 0) {
        for (uint32_t v = 0; v < b->nv; ++v) dl[v] = expr_left_at(x, src, e2 >= 0 ? src2 : -1, f, v);
        if (lip_shape(src)) lip_guard(x, dl);
        for (uint32_t v = 0; v < b->nv; ++v) {
            KlyVec3 s = dl[b->mirror[v]];
            d[v] = kly_v3(-s.x, s.y, s.z);
        }
        return;
    }
    for (uint32_t v = 0; v < b->nv; ++v) d[v] = expr_left_at(x, e, e2, f, v);
    if (lip_shape(e) && ((e != E_MOUTH_CLOSE && e != E_JAW_OPEN) || e2 >= 0)) lip_guard(x, d);
    /* symmetric shapes: exact symmetry (the left half mirrored) */
    if (symmetric(e) && (e2 < 0 || symmetric(e2)))
        for (uint32_t v = 0; v < b->nv; ++v) {
            uint32_t mv = b->mirror[v];
            if (mv == v) d[v].x = 0;
            else if (b->v0[v].x > 0 && b->mirror[mv] == v) d[mv] = kly_v3(-d[v].x, d[v].y, d[v].z);
        }
}

/* ---- combination correctives found by testing every pair ----
 *
 * Shapes are authored one at a time, so a sum of two can push one lip
 * through the other, an upper lid through the lower one, or a lid's
 * vertices into the eyeball (chords of two turns summed lose the lid's
 * distance from the eye's centre). Every pair of lip shapes and every
 * pair of one eye's lid shapes is summed at full and half weights; where
 * the guards (lips meet halfway, lids meet halfway and stay on their
 * sphere about the eye) move the sum, the difference becomes a corrective
 * driven by the pair: at full weight (linear drivers, product weight) and
 * at half (hats peaking at 0.5 on both, less what the full one adds
 * there), so partial pairs interpolate without crossing either. */

/* Lids of the left eye kept apart (upper above lower in each column
 * across the eye, a little gap) and off the eyeball (never nearer its
 * centre than 1.045 radii: a margin the chords between a pair's nodes
 * may use, lid_trouble). */
static void lid_guard(const ExprCtx *x, KlyVec3 *d) {
    const CharBase *b = x->b;
    KlyVec3 e = x->bd->joint[J_EYE_L];
    float r = x->bd->eye_radius;
    enum { NB = 24 };
    for (int pass = 0; pass < 6; ++pass) {
        float lo_max[NB], up_min[NB];
        for (int i = 0; i < NB; ++i) lo_max[i] = -1e9f, up_min[i] = 1e9f;
        for (uint32_t v = 0; v < b->nv; ++v) {
            uint16_t fl = x->vflags[v];
            bool up = (fl & FL_LID_UPPER) && !(fl & FL_LID_LOWER), lo = (fl & FL_LID_LOWER) && !(fl & FL_LID_UPPER);
            if ((!up && !lo) || b->v0[v].x <= 0) continue;
            KlyVec3 p = kly_v3_add(b->v0[v], d[v]), q = kly_v3_sub(p, e);
            if (kly_v3_len(kly_v3_sub(b->v0[v], e)) > 1.6f * r || q.z < 0 || fabsf(q.x) > 0.8f * r) continue;
            int bin = (int)floorf((q.x / r + 0.8f) / 1.6f * NB);
            if (bin < 0 || bin >= NB) continue;
            if (up) up_min[bin] = fminf(up_min[bin], p.y);
            else lo_max[bin] = fmaxf(lo_max[bin], p.y);
        }
        /* each column against its neighbours too (the lids slope across
         * the almond's ends: a vertex and the other lid's nearest one may
         * fall in neighbouring columns) */
        {
            float um[NB], lm[NB];
            for (int i = 0; i < NB; ++i) {
                um[i] = up_min[i], lm[i] = lo_max[i];
                if (i > 0) um[i] = fminf(um[i], up_min[i - 1]), lm[i] = fmaxf(lm[i], lo_max[i - 1]);
                if (i + 1 < NB) um[i] = fminf(um[i], up_min[i + 1]), lm[i] = fmaxf(lm[i], lo_max[i + 1]);
            }
            memcpy(up_min, um, sizeof um);
            memcpy(lo_max, lm, sizeof lm);
        }
        bool any = false;
        const float gap = 0.0001f;
        for (uint32_t v = 0; v < b->nv; ++v) {
            uint16_t fl = x->vflags[v];
            bool up = (fl & FL_LID_UPPER) && !(fl & FL_LID_LOWER), lo = (fl & FL_LID_LOWER) && !(fl & FL_LID_UPPER);
            if ((!up && !lo) || b->v0[v].x <= 0) continue;
            KlyVec3 p0 = b->v0[v], p = kly_v3_add(p0, d[v]), q = kly_v3_sub(p, e);
            float r0 = kly_v3_len(kly_v3_sub(p0, e));
            if (r0 > 1.6f * r || q.z < 0) continue;
            int bin = (int)floorf((q.x / r + 0.8f) / 1.6f * NB);
            if (bin >= 0 && bin < NB && fabsf(q.x) <= 0.8f * r && up_min[bin] < 1e8f && lo_max[bin] > -1e8f) {
                float over = lo_max[bin] + gap - up_min[bin];
                if (over > 0) {
                    if (up && p.y < lo_max[bin] + gap) d[v].y += 0.5f * (lo_max[bin] + gap - p.y), any = true;
                    if (lo && p.y > up_min[bin] - gap) d[v].y -= 0.5f * (p.y - up_min[bin] + gap), any = true;
                }
            }
            /* off the eyeball: never nearer its centre than 1.045 radii (or
             * than at rest, where that was nearer) */
            p = kly_v3_add(p0, d[v]), q = kly_v3_sub(p, e);
            float rl = kly_v3_len(q), keep = fminf(r0, 1.045f * r);
            if (rl < keep - 1e-6f && rl > 1e-6f) {
                d[v] = kly_v3_sub(kly_v3_add(e, kly_v3_scale(q, keep / rl)), p0);
                any = true;
            }
        }
        if (!any) break;
    }
}

static bool lid_shape(int e) { return e >= E_BLINK && e <= E_WIDE + 7; }

/* Whether the left eye's lids cross (by more than 0.1 mm) or a lid vertex
 * comes nearer the eyeball's centre than 1.012 radii (or than at rest,
 * where that was nearer): what lid_guard's margin of 1.045 radii keeps
 * clear of, with room for the chords between the eighths that sag
 * further. */
static bool lid_trouble(const ExprCtx *x, const KlyVec3 *d) {
    const CharBase *b = x->b;
    KlyVec3 e = x->bd->joint[J_EYE_L];
    float r = x->bd->eye_radius;
    enum { NB = 24 };
    float lo_max[NB], up_min[NB];
    for (int i = 0; i < NB; ++i) lo_max[i] = -1e9f, up_min[i] = 1e9f;
    for (uint32_t v = 0; v < b->nv; ++v) {
        uint16_t fl = x->vflags[v];
        bool up = (fl & FL_LID_UPPER) && !(fl & FL_LID_LOWER), lo = (fl & FL_LID_LOWER) && !(fl & FL_LID_UPPER);
        if ((!up && !lo) || b->v0[v].x <= 0) continue;
        KlyVec3 p0 = b->v0[v], p = kly_v3_add(p0, d[v]), q = kly_v3_sub(p, e);
        float r0 = kly_v3_len(kly_v3_sub(p0, e));
        if (r0 > 1.6f * r || q.z < 0) continue;
        if (kly_v3_len(q) < fminf(r0, 1.012f * r)) return true;
        if (fabsf(q.x) > 0.8f * r) continue;
        int bin = (int)floorf((q.x / r + 0.8f) / 1.6f * NB);
        if (bin < 0 || bin >= NB) continue;
        if (up) up_min[bin] = fminf(up_min[bin], p.y);
        else lo_max[bin] = fmaxf(lo_max[bin], p.y);
    }
    for (int i = 0; i < NB; ++i)
        if (up_min[i] < 1e8f && lo_max[i] > -1e8f && lo_max[i] - up_min[i] > 1e-4f) return true;
    return false;
}

/* Shapes of other regions that reach the lids (the brows pull the upper
 * lid, the cheeks and the sneer push the lower one up) or the lips (the
 * cheeks and the sneer lift the upper lip's corners): their pairs with the
 * lid or lip shapes are tested like the pairs within a region. */
static bool lid_reach(int e) { return (e >= E_BROW_DOWN_L && e <= E_BROW_OUTER_UP_R) || (e >= E_CHEEK_SQUINT_L && e <= E_SNEER_R); }
static bool lip_reach(int e) { return e >= E_CHEEK_SQUINT_L && e <= E_SNEER_R; }

/* The opposite side's expression (itself for one without a side). */
static int expr_mirror(int e) {
    char name[64];
    snprintf(name, sizeof name, "%s", char_expression_names[e]);
    char *l = strstr(name, "Left"), *r = strstr(name, "Right");
    if (l) memmove(l + 5, l + 4, strlen(l + 4) + 1), memcpy(l, "Right", 5);
    else if (r) memmove(r + 4, r + 5, strlen(r + 5) + 1), memcpy(r, "Left", 4);
    else return e;
    int32_t m = kly_char_expression_find(name);
    return m >= 0 ? m : e;
}

static void mirror_field(const CharBase *b, const KlyVec3 *in, KlyVec3 *out) {
    for (uint32_t v = 0; v < b->nv; ++v) {
        KlyVec3 s = in[b->mirror[v]];
        out[v] = kly_v3(-s.x, s.y, s.z);
    }
}

static float field_max(const CharBase *b, const KlyVec3 *d) {
    float m = 0;
    for (uint32_t v = 0; v < b->nv; ++v) m = fmaxf(m, kly_v3_len(d[v]));
    return m;
}

static void seal_guard(const ExprCtx *x, KlyVec3 *d, const float *allowed);
static void lip_gaps(const ExprCtx *x, const KlyVec3 *d, float *gap);

/* The guard's correction of fa + fb (lips, or the left eye's lids); with
 * seal (the seam's gap per column it may open to), the lips also brought
 * together where they open wider. */
static void pair_guard(const ExprCtx *x, bool lids, const KlyVec3 *fa, const KlyVec3 *fb, KlyVec3 *sum, KlyVec3 *out, const float *seal) {
    const CharBase *b = x->b;
    for (uint32_t v = 0; v < b->nv; ++v) sum[v] = kly_v3_add(fa[v], fb[v]);
    memcpy(out, sum, sizeof(KlyVec3) * b->nv);
    if (lids) lid_guard(x, out);
    else if (seal) seal_guard(x, out, seal);
    else lip_guard_n(x, out, 32); /* pairs cross further than one shape: more passes to settle */
    for (uint32_t v = 0; v < b->nv; ++v) out[v] = kly_v3_sub(out[v], sum[v]);
}

/* A pair's corrective node as a target: its moves under 0.02 mm dropped
 * (a fiftieth of the crossings it is there to undo; the bake builds a
 * morph entry for each vertex it keeps). */
static CharTarget *add_corrective(CharBase *b, const char *name, KlyVec3 *d) {
    for (uint32_t v = 0; v < b->nv; ++v)
        if (fabsf(d[v].x) < 2e-5f && fabsf(d[v].y) < 2e-5f && fabsf(d[v].z) < 2e-5f) d[v] = kly_v3(0, 0, 0);
    return base_add_target(b, name, -1, 0, TK_CORRECTIVE, 1, d, NULL, NULL);
}

/* A pair's corrective at weights (wa, wb): named with the node ('*' both
 * full: linear drivers, the product weight; '&' both half, '<' a half and
 * c full, '>' a full and c half: hats over the half and full knots, which
 * vanish at the other nodes). With `lattice`, a node of the quarter
 * lattice instead ("a~c@ij", i and j the quarters of wa and wb): hats a
 * quarter wide on both, which vanish at every other lattice point. The
 * bake gives them the template's normal deltas (char_bake.c, pair_small). */
static void add_pair_target(CharBase *b, int a, int c, float wa, float wb, KlyVec3 *d, bool lattice) {
    if (a > c) {
        int t = a;
        a = c, c = t;
        float tw = wa;
        wa = wb, wb = tw;
    }
    bool full = !lattice && wa == 1.0f && wb == 1.0f;
    char name[48];
    if (lattice)
        snprintf(name, sizeof name, "%s~%s@%d%d", char_expression_names[a], char_expression_names[c], (int)(wa * 4.0f + 0.5f),
                 (int)(wb * 4.0f + 0.5f));
    else
        snprintf(name, sizeof name, "%s%c%s", char_expression_names[a], full ? '*' : wa == wb ? '&' : wa < wb ? '<' : '>',
                 char_expression_names[c]);
    CharTarget *t = add_corrective(b, name, d);
    t->drv_n = 2, t->drv[0] = (int8_t)a, t->drv[1] = (int8_t)c;
    for (int k = 0; k < 2 && !full; ++k) {
        float w = k ? wb : wa;
        if (lattice) t->drv_lo[k] = w - 0.25f, t->drv_peak[k] = w, t->drv_hi[k] = w + 0.25f;
        else if (w < 1.0f) t->drv_lo[k] = 0.0f, t->drv_peak[k] = 0.5f, t->drv_hi[k] = 1.0f;
        else t->drv_lo[k] = 0.5f, t->drv_peak[k] = 1.0f, t->drv_hi[k] = 2.0f;
    }
}

/* The quarter lattice's points that are not one of the four main nodes
 * (full, half, half and full): where a pair's interpolated correction is
 * checked against the guard and the residual becomes a lattice node (the
 * four off the half knots for every pair, all of them for the sealed
 * jawOpen and mouthClose). Between the points the shapes and their
 * correctives interpolate bilinearly (the in-betweens and every node's
 * hats are linear between quarters); where that bends away from what the
 * guard wants, pair_refine adds eighths. */
static const float lattice_pts[12][2] = {
    { 0.25f, 0.25f }, { 0.25f, 0.5f }, { 0.25f, 0.75f }, { 0.25f, 1.0f }, { 0.5f, 0.25f }, { 0.5f, 0.75f },
    { 0.75f, 0.25f }, { 0.75f, 0.5f }, { 0.75f, 0.75f }, { 0.75f, 1.0f }, { 1.0f, 0.25f }, { 1.0f, 0.75f },
};

/* The half and full nodes' hats at weight w (node weight n: 0.5 or 1). */
static float node_hat(float n, float w) {
    if (n < 1.0f) return w <= 0.0f || w >= 1.0f ? 0.0f : w < 0.5f ? w / 0.5f : (1.0f - w) / 0.5f;
    return w <= 0.5f ? 0.0f : (w - 0.5f) / 0.5f;
}

static void symmetrize(const CharBase *b, KlyVec3 *d, KlyVec3 *tmp) {
    mirror_field(b, d, tmp);
    for (uint32_t v = 0; v < b->nv; ++v) d[v] = kly_v3_scale(kly_v3_add(d[v], tmp[v]), 0.5f);
    for (uint32_t v = 0; v < b->nv; ++v)
        if (b->mirror[v] == v) d[v].x = 0;
}

static void expr_sum(const CharBase *b, const int8_t *texpr, const int *e, const float *w, int n, KlyVec3 *out);

/* Between the quarter lattice's points: at each point of the eighth
 * lattice off it, the pair as the mesh sums it (the shapes with their
 * in-betweens and the pair's correctives so far) checked against the
 * guard, and where it still corrects, the residual made a node there
 * (hats an eighth wide, zero at every quarter and every other eighth
 * point): nodes only where the interpolation between the quarters bends
 * away from what the guard wants (a lid's chord into the eyeball, the
 * product weight of a combination curving the lower lip's path, a lip
 * crossing that starts between the quarters). Left pairs' residuals are
 * mirrored for the right ones. */
static void pair_refine(ExprCtx *x, CharBase *b, int la, int lc, bool lids, bool self, const float *seal, KlyVec3 *sum, KlyVec3 *res,
                        KlyVec3 *tmp, KlyVec3 *mf) {
    uint32_t nv = b->nv;
    int8_t *texpr = kly_alloc(b->nt ? b->nt : 1);
    for (uint32_t t = 0; t < b->nt; ++t)
        texpr[t] = (int8_t)(b->targets[t].kind == TK_EXPRESSION ? kly_char_expression_find(b->targets[t].name) : -1);
    typedef struct EighthNode {
        int i, j;
        KlyVec3 *d;
    } EighthNode;
    KlyVec(EighthNode) found = { 0 };
    int e[2] = { la, lc };
    for (int i = 1; i <= 8; ++i)
        for (int j = 1; j <= 8; ++j) {
            if (!(i & 1) && !(j & 1)) continue; /* a quarter point */
            if (la == E_JAW_OPEN && lc == E_MOUTH_CLOSE && j > i) continue; /* mouthClose never exceeds jawOpen */
            float w[2] = { 0.125f * (float)i, 0.125f * (float)j };
            expr_sum(b, texpr, e, w, 2, sum);
            if (lids && !lid_trouble(x, sum)) continue; /* the guard keeps a margin the chords may use */
            memcpy(res, sum, sizeof(KlyVec3) * nv);
            if (lids) lid_guard(x, res);
            else if (seal && i == j) seal_guard(x, res, seal);
            else lip_guard_n(x, res, 32);
            for (uint32_t v = 0; v < nv; ++v) res[v] = kly_v3_sub(res[v], sum[v]);
            if (self) symmetrize(b, res, tmp);
            if (field_max(b, res) <= 1e-4f) continue;
            EighthNode nd = { i, j, kly_alloc(sizeof(KlyVec3) * nv) };
            memcpy(nd.d, res, sizeof(KlyVec3) * nv);
            kly_vec_push(&found, nd);
        }
    for (uint32_t k = 0; k < found.len; ++k) {
        const EighthNode *nd = &found.data[k];
        for (int side = 0; side < (self ? 1 : 2); ++side) {
            int a = side ? expr_mirror(la) : la, c = side ? expr_mirror(lc) : lc;
            float wa = 0.125f * (float)nd->i, wb = 0.125f * (float)nd->j;
            if (side) mirror_field(b, nd->d, mf);
            KlyVec3 *d = side ? mf : nd->d;
            if (a > c) {
                int t = a;
                a = c, c = t;
                float tw = wa;
                wa = wb, wb = tw;
            }
            char name[48];
            snprintf(name, sizeof name, "%s^%s@%d%d", char_expression_names[a], char_expression_names[c], (int)(wa * 8.0f + 0.5f),
                     (int)(wb * 8.0f + 0.5f));
            CharTarget *t = add_corrective(b, name, d);
            t->drv_n = 2, t->drv[0] = (int8_t)a, t->drv[1] = (int8_t)c;
            t->drv_lo[0] = wa - 0.125f, t->drv_peak[0] = wa, t->drv_hi[0] = wa + 0.125f;
            t->drv_lo[1] = wb - 0.125f, t->drv_peak[1] = wb, t->drv_hi[1] = wb + 0.125f;
        }
        kly_free(nd->d);
    }
    kly_vec_free(&found);
    kly_free(texpr);
}

/* full, half: per expression its shape at full and half weight (the
 * half as the mesh makes it: the in-betweens' arc where there is one);
 * known: the pairs with combination correctives of their own (their full
 * correction in known_d), which get the half and uneven nodes only. */
static void pair_correctives(ExprCtx *x, CharBase *b, KlyVec3 *const *full, KlyVec3 *const *half, const int (*known)[2],
                             KlyVec3 *const *known_d, size_t nknown) {
    uint32_t nv = b->nv;
    KlyVec3 *qa = kly_alloc(sizeof(KlyVec3) * nv), *qb = kly_alloc(sizeof(KlyVec3) * nv), *dl = kly_alloc(sizeof(KlyVec3) * nv);
    KlyVec3 *res = kly_alloc(sizeof(KlyVec3) * nv);
    KlyVec3 *sum = kly_alloc(sizeof(KlyVec3) * nv), *tmp = kly_alloc(sizeof(KlyVec3) * nv), *mf = kly_alloc(sizeof(KlyVec3) * nv);
    KlyVec3 *node[4];
    for (int k = 0; k < 4; ++k) node[k] = kly_alloc(sizeof(KlyVec3) * nv);
    static const float nw[4][2] = { { 1, 1 }, { 0.5f, 0.5f }, { 0.5f, 1 }, { 1, 0.5f } };
    uint8_t done[KLY_CHAR_EXPRESSION_COUNT][KLY_CHAR_EXPRESSION_COUNT];
    memset(done, 0, sizeof done);
    /* mouthClose at jawOpen's weight seals the lips (ARKit): their pair's
     * nodes on the diagonal leave the seam no wider than at rest */
    float *rest_gap = kly_alloc(sizeof(float) * LIP_COLS);
    memset(res, 0, sizeof(KlyVec3) * nv);
    lip_gaps(x, res, rest_gap);
    for (int a = 0; a < KLY_CHAR_EXPRESSION_COUNT; ++a)
        for (int c = a + 1; c < KLY_CHAR_EXPRESSION_COUNT; ++c) {
            uint32_t nt_pair = b->nt;
            bool lips = (lip_shape(a) && lip_shape(c)) || (lip_shape(a) && lip_reach(c)) || (lip_reach(a) && lip_shape(c));
            bool lids = (lid_shape(a) && lid_shape(c)) || (lid_shape(a) && lid_reach(c)) || (lid_reach(a) && lid_shape(c));
            if ((!lips && !lids) || done[a][c]) continue;
            /* the lids of one eye only (the guard is the left eye's; the right by mirror) */
            if (lids && lid_shape(a) && lid_shape(c) && ((a < 7) != (c < 7))) continue;
            /* mouthClose is defined on an open jaw (ARKit): with jawOpen only */
            if ((a == E_MOUTH_CLOSE || c == E_MOUTH_CLOSE) && a != E_JAW_OPEN && c != E_JAW_OPEN) continue;
            int ma = expr_mirror(a), mc = expr_mirror(c);
            int pa = ma < mc ? ma : mc, pc = ma < mc ? mc : ma;
            done[a][c] = 1, done[pa][pc] = 1;
            bool self = pa == a && pc == c;
            /* compute on the left eye for lid pairs (the right pair is the mirror) */
            bool from_right = lids && (lid_shape(a) ? a : c) >= 7;
            int la = from_right ? ma : a, lc = from_right ? mc : c;
            const KlyVec3 *kd = NULL;
            for (size_t k = 0; k < nknown && !kd; ++k)
                if ((known[k][0] == la && known[k][1] == lc) || (known[k][0] == lc && known[k][1] == la)) kd = known_d[k];
            bool seal = la == E_JAW_OPEN && lc == E_MOUTH_CLOSE;
            /* the full node: the guard's correction (a known pair: its own) */
            if (kd) memcpy(node[0], kd, sizeof(KlyVec3) * nv);
            else pair_guard(x, lids, full[la], full[lc], sum, node[0], NULL);
            /* the others: what the guard wants there less what the full
             * corrective gives (its product weight) */
            for (int k = 1; k < 4; ++k) {
                pair_guard(x, lids, nw[k][0] < 1 ? half[la] : full[la], nw[k][1] < 1 ? half[lc] : full[lc], sum, node[k],
                           seal && nw[k][0] == nw[k][1] ? rest_gap : NULL);
                float pw = nw[k][0] * nw[k][1];
                for (uint32_t v = 0; v < nv; ++v) node[k][v] = kly_v3_sub(node[k][v], kly_v3_scale(node[0][v], pw));
            }
            /* the nodes as they will be made (below the threshold: none) */
            for (int k = kd ? 1 : 0; k < 4; ++k) {
                if (field_max(b, node[k]) <= 1e-4f) memset(node[k], 0, sizeof(KlyVec3) * nv);
                else if (self) symmetrize(b, node[k], tmp);
            }
            /* where the four nodes' interpolation still leaves the guard
             * work at a point of the quarter lattice, a residual there too
             * (hats a quarter wide: zero at every other lattice point) */
            KlyVec3 *quart[12] = { NULL };
            for (int q = 0; q < 12; ++q) {
                float wa = lattice_pts[q][0], wb = lattice_pts[q][1];
                /* the lips' pairs at the four points off both axes' half
                 * knots (with the seams compared as curves, lip_guard_n,
                 * that keeps every pair from crossing between its nodes:
                 * character_expressions_pairs_between_nodes) */
                bool inner = (wa == 0.25f || wa == 0.75f) && (wb == 0.25f || wb == 0.75f);
                if (!seal && !inner) continue;
                expr_full(x, la, -1, wa, qa, dl);
                expr_full(x, lc, -1, wb, qb, dl);
                pair_guard(x, lids, qa, qb, sum, res, seal && wa == wb ? rest_gap : NULL);
                for (int k = 0; k < 4; ++k) {
                    float h = k == 0 ? wa * wb : node_hat(nw[k][0], wa) * node_hat(nw[k][1], wb);
                    if (h == 0) continue;
                    for (uint32_t v = 0; v < nv; ++v) res[v] = kly_v3_sub(res[v], kly_v3_scale(node[k][v], h));
                }
                if (field_max(b, res) <= 1e-4f) continue;
                quart[q] = kly_alloc(sizeof(KlyVec3) * nv);
                memcpy(quart[q], res, sizeof(KlyVec3) * nv);
                if (self) symmetrize(b, quart[q], tmp);
            }
            /* the sealed pair (jawOpen, mouthClose): at full weight what the
             * seal adds to the known combination (a lattice node at the full
             * corner) */
            if (seal && kd) {
                KlyVec3 *corner = kly_calloc(nv, sizeof(KlyVec3));
                for (uint32_t v = 0; v < nv; ++v) qa[v] = kly_v3_add(full[la][v], kd[v]);
                pair_guard(x, false, qa, full[lc], sum, corner, rest_gap);
                symmetrize(b, corner, tmp);
                bool have_corner = field_max(b, corner) > 1e-4f;
                if (have_corner) add_pair_target(b, la, lc, 1.0f, 1.0f, corner, true);
                kly_free(corner);
            }
            for (int q = 0; q < 12; ++q) {
                if (!quart[q]) continue;
                if (self) {
                    add_pair_target(b, la, lc, lattice_pts[q][0], lattice_pts[q][1], quart[q], true);
                } else {
                    add_pair_target(b, la, lc, lattice_pts[q][0], lattice_pts[q][1], quart[q], true);
                    mirror_field(b, quart[q], mf);
                    add_pair_target(b, expr_mirror(la), expr_mirror(lc), lattice_pts[q][0], lattice_pts[q][1], mf, true);
                }
                kly_free(quart[q]);
            }
            for (int k = kd ? 1 : 0; k < 4; ++k) {
                if (field_max(b, node[k]) <= 1e-4f) continue;
                if (self) {
                    symmetrize(b, node[k], tmp);
                    add_pair_target(b, la, lc, nw[k][0], nw[k][1], node[k], false);
                    continue;
                }
                add_pair_target(b, la, lc, nw[k][0], nw[k][1], node[k], false);
                mirror_field(b, node[k], mf);
                add_pair_target(b, expr_mirror(la), expr_mirror(lc), nw[k][0], nw[k][1], mf, false);
            }
            if (b->nt > nt_pair && (lids || seal)) pair_refine(x, b, la, lc, lids, self, seal ? rest_gap : NULL, sum, res, tmp, mf);
        }
    for (int k = 0; k < 4; ++k) kly_free(node[k]);
    kly_free(rest_gap);
    kly_free(sum);
    kly_free(tmp);
    kly_free(mf);
    kly_free(qa);
    kly_free(qb);
    kly_free(dl);
    kly_free(res);
}

/* ---- mouthClose with the other lip shapes ----
 *
 * ARKit's mouthClose seals the lips over an open jaw (it never exceeds
 * jawOpen): at the jaw's weight the lips are together as on a closed
 * mouth. With another lip shape on top (a funnel, a pucker, the rolls,
 * shrugs and presses) the sum of the jaw, the close, that shape and the
 * correctives they already drive can cross the lips or leave the mouth
 * open (the shape's lip moves were authored on a closed jaw, the close's
 * on a bare one). A corrective driven by mouthClose and the shape puts
 * that right on the quarter lattice of their weights, made with the jaw
 * at the close's weight: there the lips are where the guard puts them
 * (not crossed, and no further apart in any column than the shape alone
 * leaves them on a closed jaw, or than at rest). Lattice nodes as for the
 * pairs (hats a quarter wide): exact at every lattice point. */

/* The base's expressions e[0..n) at weights w with every corrective they
 * drive (correctives whose drivers are all among them), as the mesh sums
 * them. */
static void expr_sum(const CharBase *b, const int8_t *texpr, const int *e, const float *w, int n, KlyVec3 *out) {
    memset(out, 0, sizeof(KlyVec3) * b->nv);
    for (uint32_t t = 0; t < b->nt; ++t) {
        const CharTarget *tg = &b->targets[t];
        float wt = 0;
        if (tg->kind == TK_EXPRESSION) {
            for (int k = 0; k < n; ++k) wt += texpr[t] == e[k] ? w[k] : 0.0f;
        } else if (tg->kind == TK_CORRECTIVE && tg->drv_n > 0) {
            wt = 1;
            for (uint32_t k = 0; k < tg->drv_n && wt != 0; ++k) {
                float xw = 0;
                bool in = false;
                for (int q = 0; q < n; ++q)
                    if (tg->drv[k] == e[q]) xw += w[q], in = true;
                if (!in) {
                    wt = 0;
                    break;
                }
                xw = cm_saturate(xw);
                float lo = tg->drv_lo[k], pk = tg->drv_peak[k], hi = tg->drv_hi[k] > 0 ? tg->drv_hi[k] : 1.0f;
                if (pk != 0) xw = xw <= lo || xw >= hi ? 0 : xw < pk ? (xw - lo) / (pk - lo) : (hi - xw) / (hi - pk);
                wt *= xw;
            }
        }
        if (wt == 0) continue;
        for (uint32_t i = 0; i < tg->count; ++i) {
            uint32_t v = b->t_idx.data[tg->first + i];
            out[v] = kly_v3_add(out[v], kly_v3_scale(b->t_d.data[tg->first + i], wt));
        }
    }
}

/* The gap between the lips along the seam, per column of lip_envelope's:
 * the upper lip's lowest point less the lower lip's highest within
 * SEAL_REACH columns either side (2.5 mm: a vertex of the seam, where a
 * column of its own may only see the lip above or below it), NAN outside
 * either lip. */
#define SEAL_REACH 10
static void lip_gaps(const ExprCtx *x, const KlyVec3 *d, float *gap) {
    float *up = kly_alloc(sizeof(float) * LIP_COLS), *lo = kly_alloc(sizeof(float) * LIP_COLS);
    lip_envelope(x, d, true, up);
    lip_envelope(x, d, false, lo);
    for (int c = 0; c < LIP_COLS; ++c) {
        float u = 1e9f, l = -1e9f;
        for (int k = c - SEAL_REACH; k <= c + SEAL_REACH; ++k)
            if (k >= 0 && k < LIP_COLS) u = fminf(u, up[k]), l = fmaxf(l, lo[k]);
        gap[c] = up[c] < 1e8f && lo[c] > -1e8f ? u - l : NAN;
    }
    kly_free(up);
    kly_free(lo);
}

/* The lips brought together where the seam opens wider than allowed (per
 * column; each lip half the excess, every vertex of the column alike),
 * then kept from crossing. */
static void seal_guard(const ExprCtx *x, KlyVec3 *d, const float *allowed) {
    const CharBase *b = x->b;
    float *gap = kly_alloc(sizeof(float) * LIP_COLS);
    for (int pass = 0; pass < 4; ++pass) {
        lip_gaps(x, d, gap);
        bool any = false;
        for (uint32_t v = 0; v < b->nv; ++v) {
            bool u = lip_upper(x, v), l = lip_lower(x, v);
            if (!u && !l) continue;
            KlyVec3 p = kly_v3_add(b->v0[v], d[v]);
            int c = (int)floorf((p.x - LIP_X0) / LIP_DX);
            if (c < 0 || c >= LIP_COLS || isnan(gap[c]) || isnan(allowed[c])) continue;
            float over = gap[c] - allowed[c];
            if (over <= 5e-5f) continue;
            d[v].y += (u ? -0.5f : 0.5f) * over;
            any = true;
        }
        if (!any) break;
    }
    kly_free(gap);
    lip_guard_n(x, d, 32);
}

static void close_correctives(ExprCtx *x, CharBase *b) {
    uint32_t nv = b->nv;
    int8_t *texpr = kly_alloc(b->nt ? b->nt : 1);
    for (uint32_t t = 0; t < b->nt; ++t)
        texpr[t] = (int8_t)(b->targets[t].kind == TK_EXPRESSION ? kly_char_expression_find(b->targets[t].name) : -1);
    /* the shapes whose sum with the sealed jaw needs it (the others stay
     * sealed and uncrossed: character_expressions_mouth_close_with_others) */
    static const int others[] = { E_FUNNEL, E_SMILE_L };
    KlyVec3 *sum = kly_alloc(sizeof(KlyVec3) * nv), *alone = kly_alloc(sizeof(KlyVec3) * nv), *fix = kly_alloc(sizeof(KlyVec3) * nv);
    KlyVec3 *tmp = kly_alloc(sizeof(KlyVec3) * nv), *mf = kly_alloc(sizeof(KlyVec3) * nv);
    float *allowed = kly_alloc(sizeof(float) * LIP_COLS), *g0 = kly_alloc(sizeof(float) * LIP_COLS);
    memset(tmp, 0, sizeof(KlyVec3) * nv);
    lip_gaps(x, tmp, g0); /* at rest */
    /* the nodes are made from the sums before any of them is added (the
     * evaluation reads the base's targets as they are) */
    typedef struct CloseNode {
        int e;
        float wc, wx;
        KlyVec3 *d;
    } CloseNode;
    KlyVec(CloseNode) nodes = { 0 };
    for (size_t k = 0; k < KLY_ARRAY_COUNT(others); ++k) {
        int e = others[k];
        bool self = symmetric(e);
        for (int i = 1; i <= 4; ++i)
            for (int j = 1; j <= 4; ++j) {
                float wc = 0.25f * (float)i, wx = 0.25f * (float)j;
                int ex[3] = { E_JAW_OPEN, E_MOUTH_CLOSE, e };
                float w3[3] = { wc, wc, wx };
                expr_sum(b, texpr, ex + 2, w3 + 2, 1, alone);
                lip_gaps(x, alone, allowed);
                /* (sealed a little closer than the shape alone opens them:
                 * between the lattice's quarters the jaw's turn bows the
                 * seam open further than the nodes' straight blend closes
                 * it) */
                for (int c = 0; c < LIP_COLS; ++c) {
                    if (!isnan(allowed[c])) allowed[c] = fmaxf(0.85f * allowed[c], fminf(allowed[c], 0.0002f));
                    if (!isnan(g0[c]) && (isnan(allowed[c]) || g0[c] > allowed[c])) allowed[c] = g0[c];
                }
                expr_sum(b, texpr, ex, w3, 3, sum);
                memcpy(fix, sum, sizeof(KlyVec3) * nv);
                seal_guard(x, fix, allowed);
                for (uint32_t v = 0; v < nv; ++v) fix[v] = kly_v3_sub(fix[v], sum[v]);
                if (self) symmetrize(b, fix, tmp);
                if (field_max(b, fix) <= 1e-4f) continue;
                CloseNode nd = { e, wc, wx, kly_alloc(sizeof(KlyVec3) * nv) };
                memcpy(nd.d, fix, sizeof(KlyVec3) * nv);
                kly_vec_push(&nodes, nd);
            }
    }
    for (uint32_t i = 0; i < nodes.len; ++i) {
        CloseNode *nd = &nodes.data[i];
        add_pair_target(b, E_MOUTH_CLOSE, nd->e, nd->wc, nd->wx, nd->d, true);
        if (!symmetric(nd->e)) {
            mirror_field(b, nd->d, mf);
            add_pair_target(b, E_MOUTH_CLOSE, expr_mirror(nd->e), nd->wc, nd->wx, mf, true);
        }
        kly_free(nd->d);
    }
    kly_vec_free(&nodes);
    kly_free(texpr);
    kly_free(sum);
    kly_free(alone);
    kly_free(fix);
    kly_free(tmp);
    kly_free(mf);
    kly_free(allowed);
    kly_free(g0);
}

void base_build_expressions(CharBase *b) {
    ExprCtx x;
    memset(&x, 0, sizeof x);
    x.b = b;
    x.bd = &b->body0;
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
    lid_rims(&x);
    lip_seams_init(&x);
    /* the action-unit masks, once per vertex: each unit's surface distance
     * first (its centre and radii probed on a head vertex) */
    x.mask = kly_calloc((size_t)b->nv * AU_COUNT, sizeof(float));
    x.mask_sym = kly_calloc((size_t)b->nv * AU_COUNT, sizeof(float));
    GeoGraph gg;
    geo_graph(&x, &gg);
    GeoHeap heap = { kly_alloc(sizeof(uint32_t) * (gg.start[b->nv] + b->nv + 1)), kly_alloc(sizeof(float) * (gg.start[b->nv] + b->nv + 1)), 0 };
    float *geo = kly_alloc(sizeof(float) * b->nv);
    uint32_t probe_v = 0;
    while (probe_v < b->nv && !(x.vhead[probe_v] && !(x.vflags[probe_v] & FL_EYE_SOCKET) && !lip_any(&x, probe_v) &&
                                 !lid_or_socket(&x, probe_v) && !(x.vflags[probe_v] & FL_MOUTH_IN)))
        probe_v++;
    for (int au = 0; au < AU_COUNT; ++au) {
        x.probe = true;
        au_mask(&x, probe_v, b->v0[probe_v], au);
        x.probe = false;
        geo_distance(&x, &gg, x.probe_c, x.probe_r, geo, &heap);
        for (uint32_t v = 0; v < b->nv; ++v) {
            if (!x.vhead[v]) continue;
            KlyVec3 p = b->v0[v];
            /* lip vertices read the masks at the height of the lip seam
             * (straight-line): both lips of a column move alike, so no
             * shape (or sum of shapes) pushes one through the other */
            bool lip = lip_any(&x, v);
            if (lip) {
                KlyVec3 m = b->body0.land[L_MOUTH], ml = b->body0.land[L_MOUTH_L];
                float t = cm_saturate(fabsf(p.x - m.x) / (ml.x - m.x));
                p.y = cm_lerp(m.y, ml.y, t);
            }
            x.geo = lip ? NULL : geo;
            x.mask[(size_t)v * AU_COUNT + (size_t)au] = au_mask(&x, v, p, au);
            if (lip) x.mask_sym[(size_t)v * AU_COUNT + (size_t)au] = au_mask(&x, v, kly_v3(fabsf(p.x), p.y, p.z), au);
        }
        x.geo = NULL;
    }
    /* folded: a right-side vertex reads its mirror's (exactly symmetric) */
    for (uint32_t v = 0; v < b->nv; ++v) {
        if (!x.vhead[v] || lip_any(&x, v)) continue;
        uint32_t src = b->v0[v].x >= 0 ? v : b->mirror[v];
        for (int au = 0; au < AU_COUNT; ++au) x.mask_sym[(size_t)v * AU_COUNT + (size_t)au] = x.mask[(size_t)src * AU_COUNT + (size_t)au];
    }
    kly_free(geo);
    kly_free(heap.v);
    kly_free(heap.d);
    geo_graph_free(&gg);
    KlyVec3 *d = kly_alloc(sizeof(KlyVec3) * b->nv), *dl = kly_alloc(sizeof(KlyVec3) * b->nv);
    for (int e = 0; e < KLY_CHAR_EXPRESSION_COUNT; ++e) {
        expr_full(&x, e, -1, -1.0f, d, dl);
        base_add_target(b, char_expression_names[e], -1, 0, TK_EXPRESSION, 1, d, NULL, NULL);
    }
    /* correctives: in-betweens of the turning shapes (the arc, not its
     * chord: a half-closed lid stays on the eyeball), combinations of the
     * pairs that don't sum (lids that would cross, lips sealed on an open
     * jaw, a funnel on the open mouth, the cheek raised once) */
    KlyVec3 *da = kly_alloc(sizeof(KlyVec3) * b->nv), *db = kly_alloc(sizeof(KlyVec3) * b->nv);
    static const struct { int e; float at[3]; } inb[] = {
        { E_BLINK, { 0.25f, 0.5f, 0.75f } }, { E_BLINK + 7, { 0.25f, 0.5f, 0.75f } }, { E_JAW_OPEN, { 0.5f, 0, 0 } },
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(inb); ++i) {
        int e = inb[i].e;
        expr_full(&x, e, -1, -1.0f, da, dl);
        int n = inb[i].at[1] > 0 ? 3 : 1;
        for (int k = 0; k < n; ++k) {
            float f = inb[i].at[k], step = n > 1 ? 0.25f : 0.5f;
            expr_full(&x, e, -1, f, d, dl);
            for (uint32_t v = 0; v < b->nv; ++v) d[v] = kly_v3_sub(d[v], kly_v3_scale(da[v], f));
            char name[48];
            snprintf(name, sizeof name, "%s@%.2f", char_expression_names[e], (double)f);
            CharTarget *t = base_add_target(b, name, -1, 0, TK_CORRECTIVE, f, d, NULL, NULL);
            t->drv_n = 1, t->drv[0] = (int8_t)e;
            t->drv_lo[0] = f - step, t->drv_peak[0] = f, t->drv_hi[0] = f + step;
        }
    }
    static const int pairs[][2] = {
        { E_BLINK, E_SQUINT }, { E_BLINK + 7, E_SQUINT + 7 }, { E_BLINK, E_WIDE }, { E_BLINK + 7, E_WIDE + 7 },
        { E_BLINK, E_LOOK_UP }, { E_BLINK + 7, E_LOOK_UP + 7 }, { E_BLINK, E_LOOK_DOWN }, { E_BLINK + 7, E_LOOK_DOWN + 7 },
        { E_JAW_OPEN, E_MOUTH_CLOSE }, { E_JAW_OPEN, E_FUNNEL },
        { E_SMILE_L, E_CHEEK_SQUINT_L }, { E_SMILE_R, E_CHEEK_SQUINT_R },
    };
    KlyVec3 *known_d[KLY_ARRAY_COUNT(pairs)];
    for (size_t i = 0; i < KLY_ARRAY_COUNT(pairs); ++i) {
        int a = pairs[i][0], c = pairs[i][1];
        expr_full(&x, a, -1, -1.0f, da, dl);
        expr_full(&x, c, -1, -1.0f, db, dl);
        expr_full(&x, a, c, -1.0f, d, dl);
        for (uint32_t v = 0; v < b->nv; ++v) d[v] = kly_v3_sub(d[v], kly_v3_add(da[v], db[v]));
        known_d[i] = kly_alloc(sizeof(KlyVec3) * b->nv);
        memcpy(known_d[i], d, sizeof(KlyVec3) * b->nv);
        char name[48];
        snprintf(name, sizeof name, "%s+%s", char_expression_names[a], char_expression_names[c]);
        CharTarget *t = base_add_target(b, name, -1, 0, TK_CORRECTIVE, 1, d, NULL, NULL);
        t->drv_n = 2, t->drv[0] = (int8_t)a, t->drv[1] = (int8_t)c;
    }
    /* every other pair of lip shapes and of one eye's lid shapes */
    KlyVec3 *full[KLY_CHAR_EXPRESSION_COUNT], *half[KLY_CHAR_EXPRESSION_COUNT];
    for (int e = 0; e < KLY_CHAR_EXPRESSION_COUNT; ++e) {
        full[e] = kly_alloc(sizeof(KlyVec3) * b->nv);
        half[e] = kly_alloc(sizeof(KlyVec3) * b->nv);
        expr_full(&x, e, -1, -1.0f, full[e], dl);
        expr_full(&x, e, -1, 0.5f, half[e], dl);
    }
    pair_correctives(&x, b, full, half, pairs, known_d, KLY_ARRAY_COUNT(pairs));
    close_correctives(&x, b);
    for (int e = 0; e < KLY_CHAR_EXPRESSION_COUNT; ++e) kly_free(full[e]), kly_free(half[e]);
    for (size_t i = 0; i < KLY_ARRAY_COUNT(pairs); ++i) kly_free(known_d[i]);
    kly_free(da);
    kly_free(db);
    kly_free(d);
    kly_free(dl);
    kly_free(x.vflags);
    kly_free(x.vhead);
    kly_free(x.jaw);
    kly_free(x.mask);
    kly_free(x.mask_sym);
    for (int k = 0; k < 2; ++k) kly_free(x.lip_v[k]), kly_free(x.lip_e[k]);
}
