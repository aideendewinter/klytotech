/* Skin and eye textures.
 *
 * The template is rasterised into UV space once per texture size (a
 * G-buffer of template positions and face labels), so every feature is a
 * function of the position on the body, never of UV layout: noise is
 * continuous across seams and features land where they should whatever
 * the body's shape. Colours are made in CIELAB from the skin tone and
 * mixed in linear light, then encoded with a lookup table.
 *
 * The look is stylized and painterly: soft value dabs, warmer cheeks,
 * nose, ears, knuckles, elbows and knees, cooler under the eyes, creases
 * darker and richer rather than greyer (shifts in L*a*b* from the tone
 * itself, so the deepest and the lightest tones keep their colour). The
 * normal map carries stylized relief at low strength (pores on the face,
 * creases at the knuckles, elbows and knees, lip lines, nails, the lid
 * fold, raised scars) and the ORM map an oilier T-zone, lips and lid
 * margins (the wetline).
 *
 * Layers: tone, lips, palms and soles, nails, blush, freckles, vitiligo,
 * birthmarks, scars, stretch marks, body hair by region, eyebrows, scalp
 * and stubble; areolae and a soft crease only when nudity is allowed. */
#include "character_internal.h"
#include "kly/rng.h"

#include <math.h>

/* ---- G-buffer ---- */

CharTexel *skin_gbuffer(const CharBase *b, uint32_t size) {
    CharTexel *g = kly_calloc((size_t)size * size, sizeof(CharTexel));
    float fs = (float)size;
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *cr = &b->corner_r[4 * f];
        static const int tris[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
        for (int t = 0; t < 2; ++t) {
            KlyVec2 uv[3];
            KlyVec3 p[3];
            for (int k = 0; k < 3; ++k) {
                uint32_t r = cr[tris[t][k]];
                uv[k] = kly_v2(b->r_uv[r].x * fs, b->r_uv[r].y * fs);
                p[k] = b->v0[b->r_geo[r]];
            }
            float x0 = fminf(uv[0].x, fminf(uv[1].x, uv[2].x)), x1 = fmaxf(uv[0].x, fmaxf(uv[1].x, uv[2].x));
            float y0 = fminf(uv[0].y, fminf(uv[1].y, uv[2].y)), y1 = fmaxf(uv[0].y, fmaxf(uv[1].y, uv[2].y));
            int ix0 = (int)floorf(x0), ix1 = (int)ceilf(x1), iy0 = (int)floorf(y0), iy1 = (int)ceilf(y1);
            float den = (uv[1].y - uv[2].y) * (uv[0].x - uv[2].x) + (uv[2].x - uv[1].x) * (uv[0].y - uv[2].y);
            if (fabsf(den) < 1e-12f) continue;
            for (int y = iy0 < 0 ? 0 : iy0; y <= iy1 && y < (int)size; ++y)
                for (int x = ix0 < 0 ? 0 : ix0; x <= ix1 && x < (int)size; ++x) {
                    float px = (float)x + 0.5f, py = (float)y + 0.5f;
                    float w0 = ((uv[1].y - uv[2].y) * (px - uv[2].x) + (uv[2].x - uv[1].x) * (py - uv[2].y)) / den;
                    float w1 = ((uv[2].y - uv[0].y) * (px - uv[2].x) + (uv[0].x - uv[2].x) * (py - uv[2].y)) / den;
                    float w2 = 1.0f - w0 - w1;
                    if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
                    CharTexel *tx = &g[(size_t)y * size + (size_t)x];
                    tx->p = kly_v3_add(kly_v3_add(kly_v3_scale(p[0], w0), kly_v3_scale(p[1], w1)), kly_v3_scale(p[2], w2));
                    tx->part = b->ftag[f].part;
                    tx->chart = b->f_chart[f];
                    tx->flags = b->ftag[f].flags;
                    tx->set = true;
                }
        }
    }
    return g;
}

/* ---- colour helpers ---- */

static KlyVec3 lab_lin(KlyVec3 lab) { return char_srgb_to_linear3(kly_char_lab_to_srgb(lab)); }
static KlyVec3 mixc(KlyVec3 a, KlyVec3 b, float t) { return kly_v3_lerp(a, b, cm_saturate(t)); }
static float gauss(float d2, float r) { return cm_exp(-d2 / (r * r)); }

/* ---- skin ---- */

typedef struct SkinCtx {
    const CharBase *b;
    const CharRest *bd;
    const KlyCharacter *c;
    const CharTexel *g;
    uint32_t size;
    bool nudity, chest, worn_hair;
    uint32_t seed;
    float deep;
    KlyVec3 base, lip, palm, nail, blush, freckle, vitiligo, cafe, wine, mole, scar, stretch, hair, areola, inner, socket;
    /* painterly shifts of the tone (linear colour minus base): flushed,
     * cool, lighter and deeper dabs, creases, the wetline */
    KlyVec3 d_warm, d_cool, d_light, d_dark, crease, wet;
    KlyVec3 marks[8];
    float mark_r[8];
    int mark_kind[8], nmarks;
    KlyVec3 scar_a[8], scar_b[8];
    float scar_w[8];
    int nscars;
    PaintCoarse coarse; /* the dabs and the broad variation */
    /* how a hand texel is told the back from the palm: 0 by its chart
     * (KCB1's atlas: separate back and palm charts), 1 by the faces'
     * FL_PALM tags, 2 by the side of the hand's plane (a KCB2 base without
     * palm tags: MakeHuman's hand is one chart) */
    int top_mode;
} SkinCtx;

static void skin_coarse(const void *ctxp, KlyVec3 p, float *out) {
    const SkinCtx *s = ctxp;
    out[0] = paint_dabs(kly_v3_scale(p, 26.0f), s->seed ^ 0xd4bu, 4);
    out[1] = cm_fbm3(kly_v3_scale(p, 6.0f), s->seed ^ 0xb40u, 2);
}

static float seg_d(KlyVec3 p, KlyVec3 a, KlyVec3 b) {
    KlyVec3 ab = kly_v3_sub(b, a);
    float t = cm_saturate(kly_v3_dot(kly_v3_sub(p, a), ab) / fmaxf(kly_v3_len2(ab), 1e-12f));
    return kly_v3_dist(p, kly_v3_add(a, kly_v3_scale(ab, t)));
}

static float hairline_y(const CharRest *bd, KlyVec3 p) { return char_hairline(bd, p); }

/* Lines across a bone at a joint: a sum of narrow grooves at the given
 * offsets along the axis (metres), within `reach` of the axis and on the
 * side `side` faces (dot > lo). The width never drops under a texel and a
 * bit, so the grooves don't alias; their depth scales with it. */
static float creases(KlyVec3 p, KlyVec3 j, KlyVec3 axis, KlyVec3 side, float lo, const float *at, int n, float width, float reach,
                     float tx) {
    KlyVec3 d = kly_v3_sub(p, j);
    float along = kly_v3_dot(d, axis);
    KlyVec3 radial = kly_v3_sub(d, kly_v3_scale(axis, along));
    float r = kly_v3_len(radial);
    if (r > reach) return 0;
    float facing = r > 1e-6f ? kly_v3_dot(radial, side) / r : 0;
    float m = cm_smoothstep(lo, lo + 0.35f, facing);
    if (m <= 0) return 0;
    float w = fmaxf(width, 1.3f * tx), k = width / w, s = 0;
    for (int i = 0; i < n; ++i) {
        float t = (along - at[i]) / w;
        s += cm_exp(-t * t);
    }
    return s * m * k;
}

/* A soft groove of width w at signed distance d, never narrower than a
 * texel and a bit (its depth scales down instead). */
static float line_soft(float d, float w, float tx) {
    float we = fmaxf(w, 1.3f * tx);
    return cm_exp(-(d / we) * (d / we)) * (w / we);
}

/* How much a hand texel is on the palm (0 the back, 1 the palm): by the
 * side of the hand's mid-plane it is on, softly (the split between them
 * zigzags round the thumb's root), a finger by its own bones. */
static float hand_palm(const CharRest *bd, const CharTexel *t, KlyVec3 p, bool finger) {
    int so = p.x >= 0 ? 0 : J_SIDE_OFFSET;
    KlyVec3 wr = bd->joint[J_HAND_L + so], hax = kly_v3_norm(kly_v3_sub(wr, bd->joint[J_FOREARM_L + so]));
    KlyVec3 hw = kly_v3_norm(kly_v3_sub(kly_v3(0, 0, 1), kly_v3_scale(hax, hax.z)));
    KlyVec3 hpn = kly_v3_norm(kly_v3_cross(hw, hax));
    if (kly_v3_dot(hpn, kly_v3(p.x >= 0 ? -1.0f : 1.0f, -1.0f, 0)) < 0) hpn = kly_v3_neg(hpn);
    KlyVec3 at = wr;
    float own = 1; /* how far the texel goes by its finger's bones rather than the hand's plane */
    if (finger) { /* a finger: about its own bones (they curl towards the palm) */
        int f = t->part - (p.x >= 0 ? G_THUMB_L : G_THUMB_R);
        int j1 = (f == 0 ? J_THUMB1_L : J_INDEX1_L + 3 * (f - 1)) + so;
        float best = 1e9f;
        for (int k = 0; k < 3; ++k) {
            KlyVec3 a = bd->joint[j1 + k], b2 = bd->tail[j1 + k], ab = kly_v3_sub(b2, a);
            float u = cm_saturate(kly_v3_dot(kly_v3_sub(p, a), ab) / fmaxf(kly_v3_len2(ab), 1e-10f));
            KlyVec3 q = kly_v3_add(a, kly_v3_scale(ab, u));
            float d = kly_v3_dist(p, q);
            if (d < best) best = d, at = q;
        }
        /* the thumb grows from the hand's whole outer side: its root
         * is the hand's, palm and back by the hand's plane, going over
         * to the thumb's own from its knuckle out */
        if (f == 0) {
            KlyVec3 t1 = bd->joint[j1], ta = kly_v3_sub(bd->joint[j1 + 1], t1);
            own = cm_smoothstep(0.7f, 1.2f, kly_v3_dot(kly_v3_sub(p, t1), ta) / fmaxf(kly_v3_len2(ta), 1e-10f));
        }
    }
    float side = cm_lerp(kly_v3_dot(kly_v3_sub(p, wr), hpn), kly_v3_dot(kly_v3_sub(p, at), hpn), own);
    return cm_smoothstep(-0.003f, 0.004f, side);
}

static bool skin_paint(const void *ctxp, uint32_t x, uint32_t y, PaintTexel *out) {
    const SkinCtx *s = ctxp;
    const CharTexel *t = &s->g[(size_t)y * s->size + x];
    if (!t->set) return false;
    const CharRest *bd = s->bd;
    const KlyCharacter *c = s->c;
    KlyVec3 p = t->p, col = s->base;
    float tx = paint_texel_size(s->g, s->size, x, y);
    float h = 0, rough = 0.6f, ao = 1.0f, cr = 0; /* cr: crease amount (colour) */
    if (t->flags & FL_EYE_SOCKET) {
        out->col = s->socket, out->rough = 0.35f;
        return true;
    }
    if (t->flags & FL_MOUTH_IN) {
        out->col = s->inner, out->rough = 0.25f, out->ao = 0.6f;
        return true;
    }
    if (t->flags & FL_NOSTRIL) {
        /* inside a nostril: the skin's colour deepening into shadow */
        out->col = kly_v3_scale(kly_v3_lerp(s->base, s->inner, 0.5f), 0.45f), out->rough = 0.5f, out->ao = 0.35f;
        return true;
    }
    bool head = t->part == G_HEAD || t->part == G_NOSE, ear = t->part == G_EAR_L || t->part == G_EAR_R;
    bool torso = t->part == G_TORSO;
    bool arm = t->part == G_ARM_L || t->part == G_ARM_R, leg = t->part == G_LEG_L || t->part == G_LEG_R;
    bool hand = (t->part >= G_HAND_L && t->part <= G_PINKY_L) || (t->part >= G_HAND_R && t->part <= G_PINKY_R);
    bool finger = hand && t->part != G_HAND_L && t->part != G_HAND_R;
    float palm = hand ? hand_palm(bd, t, p, finger) : 0.0f;
    bool top = hand && (s->top_mode == 0   ? t->chart == CH_HAND_L_TOP || t->chart == CH_HAND_R_TOP
                        : s->top_mode == 1 ? !(t->flags & FL_PALM)
                                           : palm < 0.5f);
    bool foot = t->part == G_FOOT_L || t->part == G_FOOT_R;
    KlyVec3 m = bd->land[L_MOUTH];
    float ax = fabsf(p.x);
    KlyVec3 pl = kly_v3(ax, p.y, p.z); /* the left side's place (symmetric features) */
    int so = p.x >= 0 ? 0 : J_SIDE_OFFSET, lo = p.x >= 0 ? 0 : J_LEG_OFFSET;

    /* ---- painterly variation and warm and cool zones (weights of the
     * shifts, applied as a ratio after the colour layers) ---- */
    float wwarm = 0, wcool = 0;
    float fields[PAINT_COARSE_VALUES];
    /* (on the hands' charts, near their edges, the fields are evaluated
     * here: the back's and the palm's charts meet along the thumb and the
     * hand's sides, and each chart's interpolation alone would leave a
     * step in value where they meet) */
    if (!paint_coarse_sample_ex(&s->coarse, x, y, t->chart, hand, fields)) skin_coarse(s, p, fields);
    float dab = fields[0], broad = fields[1];
    float wlight = cm_pos(dab) * 0.8f + cm_pos(broad) * 0.45f, wdark = cm_neg(dab) * 0.8f + cm_neg(broad) * 0.45f;
    wwarm += 0.3f * broad * (0.5f - 0.5f * dab); /* the broad variation leans warm where the dabs are deeper */
    if (head || ear) {
        KlyVec3 cheek = kly_v3_add(bd->joint[J_EYE_L], kly_v3(0.012f, -0.032f, 0.0f));
        /* a painted flush (pink across the cheeks, the nose and the lips,
         * as tempera painters laid it): soft-edged, broad */
        wwarm += 0.75f * gauss(kly_v3_len2(kly_v3_sub(pl, cheek)), 0.024f);
        wwarm += 0.75f * gauss(kly_v3_len2(kly_v3_sub(p, bd->land[L_NOSE_TIP])), 0.015f);
        wwarm += 0.35f * gauss(kly_v3_len2(kly_v3_sub(p, bd->land[L_MOUTH])), 0.016f);
        wwarm += 0.25f * gauss(kly_v3_len2(kly_v3_sub(p, bd->land[L_CHIN])), 0.02f);
        if (ear) wwarm += 0.6f;
        KlyVec3 under = kly_v3_add(bd->joint[J_EYE_L], kly_v3(0.002f, -0.015f, 0.008f));
        wcool += 0.45f * gauss(kly_v3_len2(kly_v3_sub(pl, under)), 0.011f);
        KlyVec3 temple = kly_v3_add(bd->joint[J_EYE_L], kly_v3(0.035f, 0.012f, -0.02f));
        wcool += 0.2f * gauss(kly_v3_len2(kly_v3_sub(pl, temple)), 0.02f);
    }
    if (hand) {
        for (int f = 0; f < 5; ++f) {
            int j1 = (f == 0 ? J_THUMB1_L : J_INDEX1_L + 3 * (f - 1)) + so;
            for (int k = 0; k < 3; ++k) wwarm += 0.4f * gauss(kly_v3_len2(kly_v3_sub(p, bd->joint[j1 + k])), 0.009f);
            wwarm += 0.45f * gauss(kly_v3_len2(kly_v3_sub(p, bd->tail[j1 + 2])), 0.012f);
        }
        wwarm += 0.1f;
    }
    if (arm) {
        KlyVec3 el = kly_v3_add(bd->joint[J_FOREARM_L + so], kly_v3(0, 0, -0.03f));
        wwarm += 0.45f * gauss(kly_v3_len2(kly_v3_sub(p, el)), 0.035f);
    }
    if (leg) {
        KlyVec3 kn = kly_v3_add(bd->joint[J_LEG_L + lo], kly_v3(0, 0, 0.04f));
        wwarm += 0.45f * gauss(kly_v3_len2(kly_v3_sub(p, kn)), 0.05f);
    }
    if (foot) wwarm += 0.3f;

    /* ---- colour layers ---- */
    /* vitiligo first: depigmentation lightens everything over it */
    if (c->skin.vitiligo > 0) {
        float bias = 0;
        if (head) bias += 0.12f * cm_saturate(1.0f - kly_v3_dist(pl, bd->joint[J_EYE_L]) / 0.05f);
        if (hand) bias += 0.10f;
        float v = 0.5f + 0.5f * cm_fbm3(kly_v3_scale(p, 5.5f), s->seed ^ 0x71u, 4) + bias;
        float th = 1.0f - 0.62f * c->skin.vitiligo;
        float k = cm_smoothstep(th, th + 0.035f, v);
        col = mixc(col, s->vitiligo, k);
    }
    /* palms and soles are lighter at every tone; nails pinker */
    if (hand) {
        col = mixc(col, s->palm, 0.75f * palm);
        rough = cm_lerp(rough, 0.62f, palm);
    }
    if (foot && (p.y < 0.012f || (t->flags & FL_SOLE))) col = mixc(col, s->palm, 0.7f), rough = 0.66f;
    if (finger && top) {
        for (int f = 0; f < 5; ++f) {
            int j = (f == 0 ? J_THUMB3_L : J_INDEX3_L + 3 * (f - 1)) + so;
            KlyVec3 tip = bd->tail[j], axis = kly_v3_norm(kly_v3_sub(tip, bd->joint[j]));
            /* the plate: from the tip back along the last segment */
            KlyVec3 nc = kly_v3_sub(tip, kly_v3_scale(axis, 0.0065f));
            KlyVec3 d = kly_v3_sub(p, nc);
            float along = kly_v3_dot(d, axis), across = kly_v3_len(kly_v3_sub(d, kly_v3_scale(axis, along)));
            float e = (along / 0.0068f) * (along / 0.0068f) + (across / 0.0062f) * (across / 0.0062f);
            if (e < 1.6f) {
                float plate = cm_smoothstep(1.0f, 0.75f, e);
                col = mixc(col, s->nail, 0.8f * plate);
                /* the free edge whiter, the cuticle a soft groove */
                col = mixc(col, kly_v3_add(s->nail, kly_v3(0.08f, 0.07f, 0.06f)), plate * cm_smoothstep(0.002f, 0.006f, along) * 0.5f);
                float cut = cm_exp(-((along + 0.0060f) / 0.0012f) * ((along + 0.0060f) / 0.0012f)) * cm_smoothstep(1.4f, 0.6f, e);
                h += 0.00012f * plate - 0.00008f * cut;
                rough = cm_lerp(rough, 0.25f, plate);
                cr += 0.4f * cut;
            }
        }
    }
    if (foot && p.y > 0.003f) {
        /* toes (modelled, char_toe_*): the grooves between them darkened
         * a little, nails on top towards each tip */
        KlyVec3 an = bd->joint[J_FOOT_L + lo];
        float fsz = (bd->land[lo ? L_TOETIP_R : L_TOETIP_L].z - an.z) / 0.195f;
        float in = p.x >= 0 ? 1.0f : -1.0f; /* +x is outward on the left foot */
        float lat = (p.x - an.x) * in / fsz, fwd = (p.z - an.z) / fsz;
        if (fwd > 0.115f) {
            for (int k = 0; k + 1 < CHAR_TOES; ++k) {
                float gx = 0.5f * (char_toe_x[k] + char_toe_x[k + 1]);
                float tipz = fminf(char_toe_tip[k], char_toe_tip[k + 1]) - 0.004f;
                float along = cm_smoothstep(0.122f, 0.132f, fwd) * cm_smoothstep(tipz, tipz - 0.010f, fwd);
                float g = line_soft(lat - gx, 0.0012f, tx / fsz) * along;
                cr += 0.30f * g;
                ao -= 0.25f * g;
            }
            for (int k = 0; k < CHAR_TOES; ++k) {
                float r = char_toe_r[k];
                float nz = (fwd - (char_toe_tip[k] - 0.0085f - 0.002f * (k == 0))) / (0.0055f + 0.002f * (k == 0)), nx = (lat - char_toe_x[k]) / (r * 0.72f);
                float e = nx * nx + nz * nz;
                if (e < 1.5f && p.y > char_toe_y[k]) {
                    float plate = cm_smoothstep(1.0f, 0.7f, e);
                    col = mixc(col, s->nail, 0.7f * plate);
                    h += 0.00008f * plate;
                    rough = cm_lerp(rough, 0.3f, plate);
                }
            }
        }
    }
    if (head) {
        /* lips: the vermilion the template's lip faces carry, its border
         * (the lip line) a clean edge as the painters drew it, a little
         * darker at the seam, glossier */
        float hw = bd->land[L_MOUTH_L].x;
        float dy = p.y - m.y, ry = dy > 0 ? 0.0088f : 0.0098f;
        float e = (p.x / hw) * (p.x / hw) + (dy / ry) * (dy / ry);
        if (t->flags & FL_VERMILION) {
            float k = 1.0f;
            col = mixc(col, s->lip, k);
            rough = cm_lerp(rough, 0.33f, k);
            /* fine vertical lines, fanning to the corners */
            float u = p.x / (1.0f + 0.6f * fabsf(dy) / ry) * 1400.0f;
            float line = cm_pos(cm_cos(u * 2.0f * KLY_PI * 0.5f));
            line = line * line * line * line;
            float wob = 0.6f + 0.4f * cm_noise3(kly_v3_scale(p, 900.0f), s->seed ^ 0x11u);
            h -= 0.00002f * k * line * wob * cm_smoothstep(0.0012f, 0.0006f, tx);
            /* the upper lip a value darker than the lower (it faces down,
             * away from the light), and a soft drawn edge round both */
            if (dy > 0) col = mixc(col, kly_v3_scale(s->lip, 0.82f), 0.5f * k);
            cr += 0.35f * k * gauss((e - 1.0f) * (e - 1.0f), 0.12f) * (dy > 0 ? 1.0f : 0.5f);
            /* a soft highlight along the lower lip's middle (painted) */
            if (dy < 0) col = mixc(col, kly_v3_scale(s->lip, 1.25f), 0.25f * k * gauss((dy + 0.5f * ry) * (dy + 0.5f * ry), 0.3f * ry));
        }
        /* readability at a distance: a soft lash line along the upper lid
         * margin and a darker line between the lips */
        if (t->flags & FL_LID_UPPER)
            for (int sd = 0; sd < 2; ++sd) {
                KlyVec3 ec = bd->joint[sd ? J_EYE_R : J_EYE_L];
                float d = kly_v3_dist(p, ec) / bd->eye_radius;
                if (d < 1.3f && p.y > ec.y - 0.3f * bd->eye_radius) {
                    /* the lashes: dark on the margin (the lid's thickness,
                     * whatever the hair's colour), a soft line along its
                     * edge on the lid */
                    float k = cm_smoothstep(1.30f, 1.17f, d), margin = cm_smoothstep(1.19f, 1.08f, d);
                    KlyVec3 lash = kly_v3_scale(s->hair, 0.3f);
                    lash = kly_v3(fminf(lash.x, 0.035f), fminf(lash.y, 0.025f), fminf(lash.z, 0.02f));
                    col = mixc(col, lash, 0.55f * k + 0.4f * margin);
                    rough = cm_lerp(rough, 0.6f, margin);
                    ao -= 0.35f * margin;
                }
            }
        /* the wetline: the lower lid's inner margin, pink and wet */
        if (t->flags & FL_LID_LOWER)
            for (int sd = 0; sd < 2; ++sd) {
                KlyVec3 ec = bd->joint[sd ? J_EYE_R : J_EYE_L];
                float d = kly_v3_dist(p, ec) / bd->eye_radius;
                if (d < 1.3f && p.y < ec.y) {
                    float k = cm_smoothstep(1.22f, 1.08f, d);
                    col = mixc(col, s->wet, 0.6f * k);
                    rough = cm_lerp(rough, 0.3f, k);
                    /* the lid's thickness turned up to the light: a value
                     * deeper, so the lower lid reads soft, not a pale rim */
                    ao -= 0.18f * cm_smoothstep(1.32f, 1.12f, d);
                }
            }
        /* the upper lid's crease: a soft line where the lid tucks under
         * the orbit (the field's groove, char_body.c), arching down to the
         * corners; as deep as the lid's crease (none on a smooth lid) */
        float crease = cm_clamp(0.55f + 0.45f * c->shape.eyelid, 0.0f, 1.0f);
        for (int sd = 0; sd < 2 && crease > 0; ++sd) {
            KlyVec3 ec = bd->joint[sd ? J_EYE_R : J_EYE_L];
            KlyVec3 d = kly_v3_sub(p, ec);
            float er = bd->eye_radius;
            if (d.y < 0.2f * er || d.z < -0.2f * er) continue;
            float ax2 = (d.x / er) * (d.x / er);
            float r = (d.y / er) - (0.84f - 0.30f * ax2);
            float w = fmaxf(0.07f, 1.3f * tx / er);
            float fold = crease * cm_exp(-(r / w) * (r / w)) * cm_smoothstep(1.15f, 0.55f, fabsf(d.x) / er);
            h -= 0.00010f * fold * (0.12f / w);
            cr += 0.8f * fold; /* drawn: the lid's contour line */
            ao -= 0.08f * fold;
        }
        if (p.z > m.z - 0.012f && fabsf(dy) < 0.0016f && e < 0.9f) {
            float k = cm_smoothstep(0.0016f, 0.0004f, fabsf(dy)) * cm_smoothstep(0.9f, 0.5f, e);
            col = mixc(col, kly_v3_scale(s->lip, 0.45f), 0.6f * k);
            ao -= 0.3f * k;
        }
        /* the mouth's corners: small soft hollows, a calm closed mouth */
        cr += 0.45f * gauss(kly_v3_len2(kly_v3_sub(pl, bd->land[L_MOUTH_L])), 0.0028f);
        /* the nose's wings: their crease into the cheek drawn as a line */
        {
            KlyVec3 tp = bd->land[L_NOSE_TIP];
            float hs = bd->eye_radius / 0.0135f;
            KlyVec3 al = kly_v3_add(kly_v3(fabsf(tp.x), tp.y, tp.z), kly_v3(0.0130f * hs, -0.0045f * hs, -0.0175f * hs));
            KlyVec3 dd = kly_v3_sub(pl, al);
            float rr = sqrtf(dd.x * dd.x + dd.y * dd.y) / (0.0072f * hs);
            float wg = fmaxf(0.16f, 1.3f * tx / (0.0072f * hs));
            if (dd.z > -0.006f * hs && dd.x > -0.002f * hs)
                cr += 0.4f * cm_exp(-((rr - 1.0f) / wg) * ((rr - 1.0f) / wg)) * cm_smoothstep(0.004f * hs, -0.001f * hs, dd.y);
        }
        /* an oilier T-zone, nose most */
        KlyVec3 tip = bd->land[L_NOSE_TIP], brow = bd->land[L_BROW];
        float tz = fmaxf(gauss(kly_v3_len2(kly_v3_sub(p, tip)), 0.02f), 0.7f * gauss(p.x * p.x, 0.022f) * cm_smoothstep(tip.y, brow.y + 0.01f, p.y) *
                                                                       cm_smoothstep(brow.y + 0.07f, brow.y + 0.02f, p.y));
        if (p.z > bd->land[L_HEAD_CENTER].z) rough = cm_lerp(rough, 0.48f, tz);
        /* pores on the face, more on the nose and cheeks; band-limited by
         * the texel size */
        float pf = cm_smoothstep(0.0024f, 0.0012f, tx);
        if (pf > 0 && p.z > bd->land[L_EAR_L].z && p.y < hairline_y(bd, p)) {
            uint32_t ph;
            float cell = cm_cells3(kly_v3_scale(p, 520.0f), s->seed ^ 0x90e5u, &ph);
            float pore = cm_smoothstep(0.42f, 0.12f, cell) * (0.5f + 0.5f * cm_hash_f(ph));
            float where = 0.45f + 0.55f * fmaxf(tz, gauss(kly_v3_len2(kly_v3_sub(pl, kly_v3_add(bd->joint[J_EYE_L], kly_v3(0.012f, -0.032f, 0.0f)))), 0.03f));
            h -= 0.000022f * pore * where * pf;
        }
        /* blush on the cheeks */
        if (c->skin.blush > 0) {
            KlyVec3 ck = kly_v3_add(bd->joint[J_EYE_L], kly_v3(0.010f, -0.030f, -0.004f));
            float g = cm_exp(-kly_v3_len2(kly_v3_sub(pl, ck)) / (0.018f * 0.018f));
            col = mixc(col, s->blush, 0.55f * c->skin.blush * g);
        }
    }
    if (ear) {
        /* inside the ear: shaded */
        KlyVec3 el = bd->land[p.x >= 0 ? L_EAR_L : L_EAR_R];
        float inner = cm_smoothstep(0.004f, -0.002f, ax - fabsf(el.x)) * gauss(kly_v3_len2(kly_v3_sub(p, el)), 0.02f);
        ao -= 0.35f * inner;
        cr += 0.3f * inner;
    }
    /* knuckles, elbows and knees: creases across the joint */
    if (hand) {
        for (int f = 0; f < 5; ++f) {
            int j1 = (f == 0 ? J_THUMB1_L : J_INDEX1_L + 3 * (f - 1)) + so;
            for (int k = f == 0 ? 2 : 0; k < 3; ++k) { /* the thumb: its last joint only (the root is the web) */
                int j = j1 + k;
                /* only on its own finger (the knuckles: the back of the hand too) */
                int fpart = (p.x >= 0 ? G_THUMB_L : G_THUMB_R) + f;
                if (t->part != fpart && !(k == 0 && (t->part == G_HAND_L || t->part == G_HAND_R))) continue;
                KlyVec3 axis = kly_v3_norm(kly_v3_sub(bd->tail[j], bd->joint[j]));
                KlyVec3 jt = bd->joint[j];
                if (top) {
                    static const float pip[3] = { -0.0016f, 0.0f, 0.0016f }, dip[2] = { -0.0008f, 0.0008f };
                    const float *at = k == 1 ? pip : dip;
                    int n = k == 1 ? 3 : 2;
                    float w = creases(p, jt, axis, kly_v3(0, 1, 0), -2.0f, at, n, 0.00045f, 0.014f, tx);
                    if (k == 0) w *= 0.5f;
                    h -= 0.00007f * w;
                    cr += 0.35f * cm_saturate(w);
                } else {
                    static const float one[1] = { 0.0f };
                    float w = creases(p, jt, axis, kly_v3(0, 1, 0), -2.0f, one, 1, 0.0006f, 0.014f, tx);
                    h -= 0.00012f * w;
                    cr += 0.5f * cm_saturate(w);
                    ao -= 0.25f * cm_saturate(w);
                }
            }
        }
    }
    if (arm) {
        static const float el[4] = { -0.010f, -0.003f, 0.004f, 0.011f };
        KlyVec3 j = bd->joint[J_FOREARM_L + so];
        KlyVec3 axis = kly_v3_norm(kly_v3_sub(bd->joint[J_HAND_L + so], bd->joint[J_ARM_L + so]));
        float w = creases(p, j, axis, kly_v3(0, 0, -1), 0.2f, el, 4, 0.0012f, 0.06f, tx);
        h -= 0.00009f * w;
        cr += 0.25f * cm_saturate(w);
        float inner = creases(p, j, axis, kly_v3(0, 0, 1), 0.3f, el + 1, 2, 0.0015f, 0.06f, tx);
        h -= 0.00008f * inner;
        cr += 0.2f * cm_saturate(inner);
    }
    if (leg) {
        static const float kn[3] = { -0.016f, -0.008f, 0.012f };
        KlyVec3 j = bd->joint[J_LEG_L + lo];
        KlyVec3 axis = kly_v3_norm(kly_v3_sub(bd->joint[J_FOOT_L + lo], bd->joint[J_UPLEG_L + lo]));
        float w = creases(p, j, axis, kly_v3(0, 0, 1), 0.3f, kn, 3, 0.0016f, 0.09f, tx);
        h -= 0.00008f * w;
        cr += 0.2f * cm_saturate(w);
        float back = creases(p, j, axis, kly_v3(0, 0, -1), 0.4f, kn + 1, 1, 0.002f, 0.09f, tx);
        h -= 0.0001f * back;
        cr += 0.3f * cm_saturate(back);
        rough = cm_lerp(rough, 0.68f, gauss(kly_v3_len2(kly_v3_sub(p, kly_v3_add(j, kly_v3(0, 0, 0.04f)))), 0.05f));
    }
    if (arm) rough = cm_lerp(rough, 0.68f, gauss(kly_v3_len2(kly_v3_sub(p, kly_v3_add(bd->joint[J_FOREARM_L + so], kly_v3(0, 0, -0.03f)))), 0.035f));
    /* fine grain on the body (where texels are small enough) */
    {
        float gk = cm_smoothstep(0.0025f, 0.0012f, tx);
        if (gk > 0 && !head) h += 0.000012f * gk * cm_fbm3(kly_v3_scale(p, 320.0f), s->seed ^ 0x6a1u, 2);
    }
    /* freckles: sun-exposed face, shoulders and arms */
    if (c->skin.freckles > 0) {
        float region = 0;
        if (head) region = cm_saturate(1.0f - kly_v3_dist(kly_v3(ax * 0.6f, p.y, p.z), bd->land[L_NOSE_BRIDGE]) / 0.06f);
        if (torso && p.y > bd->joint[J_SPINE2].y) region = 0.7f;
        if (arm) region = 0.6f;
        if (region > 0) {
            uint32_t hh;
            KlyVec3 q = kly_v3_add(kly_v3_scale(p, 240.0f), kly_v3_scale(kly_v3(cm_noise3(kly_v3_scale(p, 80.0f), s->seed ^ 0xf3u),
                                                                                     cm_noise3(kly_v3_scale(p, 80.0f), s->seed ^ 0xf4u), 0),
                                                                             0.35f));
            float d = cm_cells3(q, s->seed ^ 0xf1u, &hh);
            float size = 0.12f + 0.22f * cm_hash_f(hh);
            bool on = cm_hash_f(cm_hash_u32(hh)) < c->skin.freckles * region;
            if (on) col = mixc(col, s->freckle, cm_smoothstep(size, size * 0.45f, d) * (0.5f + 0.4f * cm_hash_f(hh ^ 77u)));
        }
    }
    /* birthmarks */
    for (int i = 0; i < s->nmarks; ++i) {
        float d = kly_v3_dist(p, s->marks[i]);
        if (d > s->mark_r[i] * 1.4f) continue;
        float edge = s->mark_r[i] * (0.85f + 0.3f * cm_noise3(kly_v3_scale(p, 300.0f), s->seed + (uint32_t)i));
        KlyVec3 mc = s->mark_kind[i] == 0 ? s->cafe : s->mark_kind[i] == 1 ? s->wine : s->mole;
        float k = (s->mark_kind[i] == 2 ? 0.9f : 0.6f) * cm_smoothstep(edge, edge * 0.7f, d);
        col = mixc(col, mc, k);
        if (s->mark_kind[i] == 2) h += 0.00006f * k;
    }
    /* scars: lighter, raised a little, smoother */
    for (int i = 0; i < s->nscars; ++i) {
        float d = seg_d(p, s->scar_a[i], s->scar_b[i]);
        if (d < s->scar_w[i] * 1.6f) {
            float k = cm_smoothstep(s->scar_w[i], s->scar_w[i] * 0.3f, d);
            col = mixc(col, s->scar, 0.7f * k);
            float w = fmaxf(s->scar_w[i], 1.5f * tx);
            h += 0.00010f * cm_exp(-(d / w) * (d / w)) * (s->scar_w[i] / w);
            rough = cm_lerp(rough, 0.42f, k);
        }
    }
    /* stretch marks: hips, thighs, abdomen sides, upper arms */
    if (c->skin.stretch_marks > 0) {
        float region = 0;
        if (torso && p.y < bd->joint[J_SPINE1].y && ax > 0.06f) region = 1;
        if (leg && p.y > bd->joint[J_LEG_L].y + 0.12f && ax > 0.06f) region = 1;
        if (arm && p.y > bd->joint[J_FOREARM_L].y) region = 0.7f;
        if (region > 0) {
            float wob = cm_fbm3(kly_v3_scale(p, 9.0f), s->seed ^ 0x5au, 2);
            float st = cm_sin((p.y + 0.3f * ax) * 420.0f + wob * 8.0f);
            float patch = cm_smoothstep(0.1f, 0.35f, cm_fbm3(kly_v3_scale(p, 7.0f), s->seed ^ 0x33u, 2) * 0.5f + 0.5f - 0.5f + 0.3f * c->skin.stretch_marks);
            float k = 0.55f * region * patch * cm_smoothstep(0.75f, 0.95f, st) * c->skin.stretch_marks * 1.5f;
            col = mixc(col, s->stretch, k);
            h -= 0.00003f * cm_saturate(k);
        }
    }
    /* anatomy detail, only when allowed */
    if (s->nudity && torso) {
        for (int sd = 0; sd < 2; ++sd) {
            KlyVec3 nip = bd->land[sd ? L_NIPPLE_R : L_NIPPLE_L];
            float r = 0.011f + 0.007f * c->anatomy.chest_size;
            float d = kly_v3_dist(p, nip);
            if (d < r) col = mixc(col, s->areola, 0.75f * cm_smoothstep(r, r * 0.8f, d));
        }
        if (c->anatomy.genitals == KLY_CHAR_GENITALS_VULVA) {
            KlyVec3 pub = bd->land[L_PUBIS];
            if (p.z > 0 && fabsf(p.x) < 0.0025f && p.y < pub.y - 0.015f && p.y > pub.y - 0.06f)
                col = mixc(col, s->areola, 0.35f * cm_smoothstep(0.0025f, 0.0005f, fabsf(p.x)));
        }
    }
    /* the painterly shifts, as a ratio of the tone, so they sit on every
     * layer below (vitiligo, palms, marks) in proportion; creases deepen
     * the colour (darker and richer, never grey) */
    {
        KlyVec3 v = s->base;
        v = kly_v3_add(v, kly_v3_scale(s->d_warm, cm_clamp(wwarm, -0.3f, 1.0f)));
        v = kly_v3_add(v, kly_v3_scale(s->d_cool, cm_saturate(wcool)));
        v = kly_v3_add(v, kly_v3_scale(s->d_light, wlight));
        v = kly_v3_add(v, kly_v3_scale(s->d_dark, wdark));
        v = kly_v3_add(v, kly_v3_scale(kly_v3_sub(s->crease, s->base), cm_saturate(cr)));
        col = kly_v3(col.x * v.x / s->base.x, col.y * v.y / s->base.y, col.z * v.z / s->base.z);
    }
    /* hair over the skin: brows, scalp, stubble, body hair */
    if (head) {
        /* eyebrows: short strokes along the brow, arched as the face is
         * stylized (high, thin and long, after Botticelli): rising gently
         * from the inner end to a peak two thirds of the way out, then
         * falling more steeply to a fine tail */
        for (int sd = 0; sd < 2; ++sd) {
            KlyVec3 e2 = bd->joint[sd ? J_EYE_R : J_EYE_L];
            float tx2 = (p.x - e2.x) / 0.022f * (sd ? -1.0f : 1.0f);
            if (fabsf(tx2) > 1.15f || p.z < e2.z - 0.004f) continue;
            float arch = (tx2 - 0.35f) / (tx2 > 0.35f ? 0.85f : 1.35f);
            float yc = e2.y + 0.0165f + 0.0065f * (1.0f - arch * arch);
            float th = (0.0018f + 0.0032f * c->hair.brows) * (1.0f - 0.55f * cm_saturate(tx2));
            float d = fabsf(p.y - yc);
            if (d < th * 1.3f) {
                /* strokes slant up and out from the inner end */
                float u = (p.x * (sd ? -1.0f : 1.0f)) * 1.0f + (p.y - yc) * (0.6f - 0.9f * cm_saturate(tx2 + 0.5f));
                float strokes = 0.55f + 0.45f * cm_noise3(kly_v3(u * 1500.0f, p.y * 280.0f, p.z * 300.0f), s->seed);
                float k = (0.55f + 0.4f * c->hair.brows) * cm_smoothstep(th * 1.3f, th * 0.35f, d) * cm_smoothstep(1.15f, 0.75f, fabsf(tx2)) *
                          strokes;
                col = mixc(col, s->hair, k);
                h += 0.00003f * k;
                rough = cm_lerp(rough, 0.6f, k);
            }
        }
        /* scalp under hair, buzz cuts and stubble */
        int style = c->hair.style;
        if (style != KLY_CHAR_HAIR_BALD && p.y > hairline_y(bd, p) - 0.02f) {
            /* the scalp under the hair takes its colour, densest well
             * inside the hairline (the hair's irregular one) and thinning
             * out in short hairs past it, so the gaps between locks and
             * the cap's feathered edge read as hair, not skin */
            HairVol hv = { .bd = bd, .hc = bd->land[L_HEAD_CENTER], .seed = 0x4a1du };
            float e = p.y - hair_vol_hairline(&hv, p);
            /* parted styles (the scalp shows between their sections): clean
             * skin with a soft tint of the hair's colour at the roots */
            bool parted = style == KLY_CHAR_HAIR_CORNROWS || style == KLY_CHAR_HAIR_BOX_BRAIDS || style == KLY_CHAR_HAIR_TWISTS ||
                          style == KLY_CHAR_HAIR_LOCS || style == KLY_CHAR_HAIR_BANTU_KNOTS || style == KLY_CHAR_HAIR_PUFFS;
            float k = style == KLY_CHAR_HAIR_BUZZ ? 0.8f : parted ? 0.32f : 0.6f;
            /* broad and smooth (the face's texels are millimetres: fine
             * noise there would alias into flecks) */
            float n = 0.85f + 0.15f * cm_noise3(kly_v3_scale(p, 120.0f), s->seed ^ 3u);
            float dense = cm_smoothstep(-0.002f, 0.010f, e), fringe = cm_smoothstep(-0.010f, 0.0f, e);
            if (s->worn_hair) {
                /* under worn hair: all hair, a shade darker (the cards'
                 * own shade between them), well inside the hairline only
                 * (the item's own edge is its own: no painted band on the
                 * forehead), so where its cards part the scalp reads as
                 * hair */
                col = mixc(col, kly_v3_scale(s->hair, 0.7f), cm_smoothstep(0.012f, 0.03f, e));
            } else {
                col = mixc(col, s->hair, k * n * fmaxf(dense, 0.35f * fringe));
            }
        }
        int fac = c->hair.facial;
        if (fac != KLY_CHAR_FACIAL_NONE) {
            KlyVec3 tip = bd->land[L_NOSE_TIP], ear2 = bd->land[L_EAR_L];
            float side = cm_saturate((ax - 0.02f) / 0.05f);
            float limit = cm_lerp(tip.y - 0.012f, ear2.y - 0.012f, side);
            /* (not on the lips' red, as painted above) */
            bool lips = (t->flags & (FL_VERMILION | FL_MOUTH_IN)) != 0;
            if (p.y < limit && p.z > ear2.z + 0.006f && !lips) {
                /* stubble dotted; under a beard, moustache or goatee an even
                 * tint where it grows, fading out past its feathered edge
                 * (dots there showed through as specks) */
                float k;
                if (fac == KLY_CHAR_FACIAL_STUBBLE) {
                    float dots = cm_noise3(kly_v3_scale(p, 1100.0f), s->seed ^ 9u);
                    k = 0.45f * cm_smoothstep(-0.2f, 0.4f, dots);
                } else {
                    float f = char_beard_field(bd, p, fac, false);
                    k = 0.42f * (0.85f + 0.15f * cm_noise3(kly_v3_scale(p, 120.0f), s->seed ^ 9u)) * cm_smoothstep(-0.006f, 0.004f, f);
                }
                col = mixc(col, s->hair, k * cm_smoothstep(limit, limit - 0.006f, p.y));
            }
        }
    }
    float density = 0;
    float chest_y = bd->joint[J_SPINE2].y, neck_y = bd->joint[J_NECK].y;
    if (arm || (hand && top && !finger)) density = c->skin.hair_arms;
    else if (leg || (foot && p.y > 0.03f)) density = c->skin.hair_legs;
    else if (torso && p.z > 0 && p.y > chest_y - 0.07f && p.y < neck_y - 0.04f) density = c->skin.hair_chest;
    else if (torso && p.z > 0 && p.y <= chest_y - 0.07f) density = c->skin.hair_abdomen;
    else if (torso && p.z <= 0 && p.y > bd->joint[J_HIPS].y) density = c->skin.hair_back;
    else if (head && p.y < bd->joint[J_EYE_L].y - 0.01f) density = 0.35f * c->skin.hair_face;
    if (density > 0) {
        float n = cm_noise3(kly_v3(p.x * 700.0f, p.y * 260.0f, p.z * 700.0f), s->seed ^ 0xa1u);
        col = mixc(col, s->hair, 0.55f * cm_smoothstep(0.55f - 0.6f * density, 0.75f - 0.6f * density, n));
    }
    out->col = col;
    out->h = h;
    out->rough = cm_clamp(rough, 0.05f, CHAR_SKIN_ROUGH);
    out->ao = cm_saturate(ao);
    return true;
}

void skin_texture(const CharBase *b, const CharTexel *g, uint32_t size, const KlyCharacter *c, bool nudity, bool chest,
                  bool worn_hair, KlyJobSystem *jobs, CharMaps *out) {
    SkinCtx s;
    memset(&s, 0, sizeof s);
    s.b = b, s.bd = &b->rest0, s.c = c, s.g = g, s.size = size, s.nudity = nudity, s.chest = chest, s.worn_hair = worn_hair;
    s.top_mode = b->chart_rect ? 2 : 0;
    for (uint32_t f = 0; f < b->nf && s.top_mode; ++f)
        if (b->ftag[f].flags & FL_PALM) s.top_mode = 1;
    s.seed = (uint32_t)(c->seed ^ (c->seed >> 32)) * 2654435761u + 17u;
    KlyVec3 lab = kly_char_skin_lab(c->skin.tone, (KlyCharUndertone)c->skin.undertone, c->skin.undertone_strength);
    float L = lab.x, deep = cm_saturate((70.0f - L) / 46.0f);
    s.deep = deep;
    s.base = lab_lin(lab);
    s.lip = lab_lin(kly_v3(L - 10.0f + 3.0f * deep, lab.y + 12.0f - 4.0f * deep, lab.z + 1.0f));
    s.palm = lab_lin(kly_v3(L + 4.0f + 16.0f * deep, lab.y + 1.0f, lab.z - 2.0f * deep));
    s.nail = lab_lin(kly_v3(L + 6.0f + 12.0f * deep, lab.y + 3.0f, lab.z - 3.0f));
    s.blush = lab_lin(kly_v3(L - 3.0f, lab.y + 12.0f, lab.z + 2.0f));
    s.freckle = lab_lin(kly_v3(L - 10.0f - 4.0f * (1 - deep), lab.y + 4.0f, lab.z + 8.0f));
    s.vitiligo = lab_lin(kly_v3(fmaxf(L, 0.0f) * 0.15f + 70.0f, 7.0f, 9.0f));
    s.cafe = lab_lin(kly_v3(L - 9.0f, lab.y + 3.0f, lab.z + 9.0f));
    s.wine = lab_lin(kly_v3(L - 14.0f, lab.y + 22.0f, lab.z - 6.0f));
    s.mole = lab_lin(kly_v3(L * 0.45f, lab.y * 0.8f, lab.z * 0.8f));
    s.scar = lab_lin(kly_v3(L + 5.0f + 6.0f * deep, lab.y + 5.0f, lab.z - 2.0f));
    s.stretch = lab_lin(kly_v3(L + 4.0f + 6.0f * deep, lab.y + 2.0f, lab.z - 4.0f));
    s.hair = char_srgb_to_linear3(kly_char_hair_srgb(&c->hair));
    s.areola = lab_lin(kly_v3(L - 9.0f + 3.0f * deep, lab.y + 7.0f, lab.z + 2.0f));
    s.inner = kly_v3(0.10f, 0.025f, 0.025f);
    /* the socket behind the lids' margins: the wet lining's colour in shade, not a black gap */
    s.socket = kly_v3_scale(lab_lin(kly_v3(L * 0.5f + 30.0f, lab.y + 16.0f, lab.z + 4.0f)), 0.6f);
    s.wet = lab_lin(kly_v3(L * 0.5f + 30.0f, lab.y + 16.0f, lab.z + 4.0f));
    /* the painterly shifts: in L*a*b* from the tone, so deep tones darken
     * into richer browns and light ones flush pink, neither greys */
    s.d_warm = kly_v3_sub(lab_lin(kly_v3(L - 2.5f + 0.8f * deep, lab.y + 8.5f - 2.0f * deep, lab.z + 1.5f)), s.base);
    s.d_cool = kly_v3_sub(lab_lin(kly_v3(L - 2.0f - 1.0f * deep, lab.y + 3.0f, lab.z - 3.0f + 1.0f * deep)), s.base); /* towards violet, never green */
    s.d_light = kly_v3_sub(lab_lin(kly_v3(L + 3.0f + 1.0f * deep, lab.y - 0.5f, lab.z + 0.8f)), s.base);
    s.d_dark = kly_v3_sub(lab_lin(kly_v3(L - 3.5f - 1.0f * deep, lab.y + 1.8f + 1.0f * deep, lab.z + 2.8f + 1.0f * deep)), s.base);
    s.crease = lab_lin(kly_v3(L - 11.0f + 2.0f * deep, lab.y + 6.0f + 2.0f * deep, lab.z + 4.0f + 3.0f * deep));
    /* birthmarks and scars at seeded places on the surface */
    KlyRng rng = kly_rng_seed(c->seed ^ 0x62697274686d6b73ull, 1);
    s.nmarks = (int)(c->skin.birthmarks * 6.0f + 0.5f);
    for (int i = 0; i < s.nmarks; ++i) {
        uint32_t v;
        do v = kly_rng_below(&rng, b->nv);
        while (b->vfixed[v]);
        s.marks[i] = b->v0[v];
        s.mark_kind[i] = (int)kly_rng_below(&rng, 3);
        s.mark_r[i] = s.mark_kind[i] == 2 ? 0.0025f + 0.002f * kly_rng_f32(&rng) : 0.008f + 0.02f * kly_rng_f32(&rng);
    }
    s.nscars = (int)(c->skin.scars * 6.0f + 0.5f);
    for (int i = 0; i < s.nscars; ++i) {
        uint32_t v;
        do v = kly_rng_below(&rng, b->nv);
        while (b->vfixed[v] || b->v0[v].y < 0.05f);
        KlyVec3 n = kly_v3(0, 0, 0);
        for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
            const uint32_t *q = &b->quads[4 * b->vf_list[k]];
            n = kly_v3_add(n, kly_v3_cross(kly_v3_sub(b->v0[q[2]], b->v0[q[0]]), kly_v3_sub(b->v0[q[3]], b->v0[q[1]])));
        }
        n = kly_v3_norm(n);
        KlyVec3 t = cm_rotate(cm_perp(n), n, kly_rng_f32(&rng) * 2.0f * KLY_PI);
        float half = 0.012f + 0.035f * kly_rng_f32(&rng);
        s.scar_a[i] = kly_v3_sub(b->v0[v], kly_v3_scale(t, half));
        s.scar_b[i] = kly_v3_add(b->v0[v], kly_v3_scale(t, half));
        s.scar_w[i] = 0.0012f + 0.0016f * kly_rng_f32(&rng);
    }
    CharPainter p = { .w = size, .h = size, .fn = skin_paint, .ctx = &s, .background = s.base, .rough_default = 0.6f,
                      .g = g, .gsize = size, .stride = 1, .rough_max = CHAR_SKIN_ROUGH, .dilate = 4, .maps = true, .relief = 4.0f };
    /* the dabs are a few centimetres across: every 4th texel is plenty */
    paint_coarse_build(&s.coarse, g, size, 1, size, size, size >= 256 ? 4 : 2, skin_coarse, &s, jobs);
    char_paint(&p, jobs, out);
    paint_coarse_free(&s.coarse);
}

/* ---- eyes ---- */

typedef struct EyeCtx {
    KlyVec3 iris[2], sclera;
    uint32_t w, h;
} EyeCtx;

/* The cornea's bulge over the iris (metres on a 12 mm eye): its normals
 * turn faster than the eyeball's, so the highlight sits on the iris and
 * slides over it as the eye turns; the iris below it reads as depth. */
static float cornea(float th) {
    const float edge = 0.98f, R = 0.012f;
    if (th >= edge) return 0;
    float t = th / edge;
    return 0.0006f * R / 0.012f * (1.0f - t * t) * (1.0f - t * t) * 1.6f;
}

static bool eye_paint(const void *ctxp, uint32_t x, uint32_t y, PaintTexel *out) {
    const EyeCtx *e = ctxp;
    uint32_t H = e->h;
    int side = x >= H;
    KlyVec3 iris = e->iris[side];
    float dx = ((float)(x - (uint32_t)side * H) + 0.5f) / (float)H * 2.0f - 1.0f;
    float dy = ((float)y + 0.5f) / (float)H * 2.0f - 1.0f;
    float rr = sqrtf(dx * dx + dy * dy), th = rr * KLY_PI;
    float ang = cm_atan2(dy, dx);
    KlyVec3 col;
    /* a large iris reads at game distances; the heavy lids frame it, the
     * upper one over its top */
    const float pupil = 0.23f, iris_r = 0.64f;
    float rough = 0.12f;
    if (th < iris_r + 0.06f) {
        float t = cm_saturate((th - pupil) / (iris_r - pupil));
        /* fibres radiating out, brighter near the pupil's collarette, a
         * darker soft limbal ring; painted, not photographic */
        float streak = 0.86f + 0.18f * cm_noise3(kly_v3(cm_cos(ang) * 6.0f, cm_sin(ang) * 6.0f, t * 2.5f), 5u + (uint32_t)side);
        float dabs = 0.94f + 0.1f * cm_noise3(kly_v3(cm_cos(ang) * 2.5f, cm_sin(ang) * 2.5f, t * 1.5f), 9u + (uint32_t)side);
        col = kly_v3_scale(iris, streak * dabs * (1.25f - 0.35f * t * t));
        col = kly_v3_lerp(col, kly_v3_scale(iris, 1.4f), 0.3f * cm_smoothstep(0.3f, 0.0f, t)); /* collarette */
        col = kly_v3_lerp(col, kly_v3_scale(iris, 0.75f), 0.5f * cm_smoothstep(0.6f, 1.0f, t)); /* a soft limbal ring */
        /* the upper lid's shadow on the iris: depth under the cornea */
        col = kly_v3_scale(col, 1.0f - 0.2f * cm_smoothstep(-0.1f, 0.55f, dy / (iris_r / KLY_PI)) * cm_smoothstep(1.05f, 0.3f, t));
        if (th < pupil) col = kly_v3(0.008f, 0.008f, 0.01f);
        else col = kly_v3_lerp(kly_v3(0.008f, 0.008f, 0.01f), col, cm_smoothstep(pupil, pupil + 0.025f, th));
        /* a painted highlight: a soft window of light up and to one side
         * on the iris (the same side in both eyes, as painters set it), so
         * the eyes keep a living spark under any light */
        {
            float hx = 0.28f * iris_r, hy = 0.36f * iris_r; /* +dy is up the eye, +dx its +x */
            float hd = ((th * cm_cos(ang) - hx) * (th * cm_cos(ang) - hx) + (th * cm_sin(ang) - hy) * (th * cm_sin(ang) - hy)) /
                       (0.13f * iris_r * 0.13f * iris_r);
            col = kly_v3_lerp(col, kly_v3(0.62f, 0.60f, 0.56f), 0.75f * cm_exp(-hd * hd));
        }
        /* soft limbus: the iris fades into the sclera */
        col = kly_v3_lerp(col, e->sclera, cm_smoothstep(iris_r - 0.02f, iris_r + 0.08f, th));
        rough = 0.16f;
    } else {
        col = e->sclera;
        /* warmer towards the corners, a hint of shade at the top */
        col = kly_v3_lerp(col, kly_v3(0.55f, 0.36f, 0.32f), 0.45f * cm_smoothstep(1.5f, 2.8f, th));
        /* the upper lid's shadow and shade towards the corners: off-white, never a bright ring */
        col = kly_v3_scale(col, (1.0f - 0.4f * cm_smoothstep(-0.1f, 0.7f, dy)) * (1.0f - 0.25f * cm_smoothstep(1.0f, 2.2f, th)));
        rough = cm_lerp(0.2f, 0.28f, cm_smoothstep(iris_r, 1.4f, th));
    }
    out->col = col;
    out->h = cornea(th);
    out->rough = rough;
    out->ao = 1.0f - 0.2f * cm_smoothstep(1.8f, 2.9f, th);
    return true;
}

void eye_texture(const KlyCharEyes *e, KlyJobSystem *jobs, CharMaps *out) {
    EyeCtx ctx;
    ctx.w = 256, ctx.h = 128;
    ctx.iris[0] = char_srgb_to_linear3(e->iris);
    ctx.iris[1] = char_srgb_to_linear3(e->heterochromia ? e->iris_right : e->iris);
    ctx.sclera = kly_v3(0.60f, 0.56f, 0.51f); /* not paper-white: the eyes read as eyes, not stares */
    /* a disk spans pi radians of the eyeball over half the height */
    CharPainter p = { .w = ctx.w, .h = ctx.h, .fn = eye_paint, .ctx = &ctx, .background = ctx.sclera, .rough_default = 0.12f,
                      .step = 0.012f * KLY_PI / ((float)ctx.h * 0.5f), .rough_max = CHAR_EYE_ROUGH, .maps = true };
    char_paint(&p, jobs, out);
}
