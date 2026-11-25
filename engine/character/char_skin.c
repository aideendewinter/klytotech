/* Skin and eye textures.
 *
 * The template is rasterised into UV space once per texture size (a
 * G-buffer of template positions and face labels), so every feature is a
 * function of the position on the body, never of UV layout: noise is
 * continuous across seams and features land where they should whatever
 * the body's shape. Colours are mixed in linear light from a few colours
 * derived from the skin tone in CIELAB, then encoded with a lookup table.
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

/* sRGB encode/decode tables (built per texture: no shared state, so bakes
 * can run on any thread) */
typedef struct Luts {
    uint8_t enc[4096];
    float dec[256];
} Luts;

static void luts_init(Luts *l) {
    for (int i = 0; i < 4096; ++i) {
        KlyVec3 s = char_linear_to_srgb3(kly_v3((float)i / 4095.0f, 0, 0));
        int v = (int)(s.x * 255.0f + 0.5f);
        l->enc[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    for (int i = 0; i < 256; ++i) l->dec[i] = char_srgb_to_linear3(kly_v3((float)i / 255.0f, 0, 0)).x;
}

static uint8_t enc(const Luts *l, float lin) {
    int i = (int)(cm_saturate(lin) * 4095.0f + 0.5f);
    return l->enc[i];
}

static KlyVec3 lab_lin(KlyVec3 lab) { return char_srgb_to_linear3(kly_char_lab_to_srgb(lab)); }
static KlyVec3 mixc(KlyVec3 a, KlyVec3 b, float t) { return kly_v3_lerp(a, b, cm_saturate(t)); }

/* Box-filtered mips in linear light, appended after level 0. */
static uint32_t build_mips(const Luts *l, KlyCharBytes *px, uint32_t w, uint32_t h) {
    uint32_t levels = 1, cw = w, ch = h;
    size_t off = 0;
    while (cw > 1 || ch > 1) {
        uint32_t nw = cw > 1 ? cw / 2 : 1, nh = ch > 1 ? ch / 2 : 1;
        size_t at = px->len;
        kly_vec_resize(px, (uint32_t)(at + (size_t)nw * nh * 4));
        const uint8_t *src = px->data + off;
        uint8_t *dst = px->data + at;
        for (uint32_t y = 0; y < nh; ++y)
            for (uint32_t x = 0; x < nw; ++x)
                for (int c = 0; c < 4; ++c) {
                    float s = 0;
                    for (int k = 0; k < 4; ++k) {
                        uint32_t sx = KLY_MIN(2 * x + (uint32_t)(k & 1), cw - 1), sy = KLY_MIN(2 * y + (uint32_t)(k >> 1), ch - 1);
                        uint8_t v = src[((size_t)sy * cw + sx) * 4 + (size_t)c];
                        s += c == 3 ? (float)v / 255.0f : l->dec[v];
                    }
                    s *= 0.25f;
                    dst[((size_t)y * nw + x) * 4 + (size_t)c] = c == 3 ? (uint8_t)(s * 255.0f + 0.5f) : enc(l, s);
                }
        off = at;
        cw = nw, ch = nh;
        levels++;
    }
    return levels;
}

/* ---- skin ---- */

typedef struct SkinCtx {
    const CharBase *b;
    const CharBody *bd;
    const KlyCharacter *c;
    bool nudity, chest;
    uint32_t seed;
    KlyVec3 base, lip, palm, nail, blush, freckle, vitiligo, cafe, wine, mole, scar, stretch, hair, areola, inner, socket;
    KlyVec3 marks[8];
    float mark_r[8];
    int mark_kind[8], nmarks;
    KlyVec3 scar_a[8], scar_b[8];
    float scar_w[8];
    int nscars;
} SkinCtx;

static float seg_d(KlyVec3 p, KlyVec3 a, KlyVec3 b) {
    KlyVec3 ab = kly_v3_sub(b, a);
    float t = cm_saturate(kly_v3_dot(kly_v3_sub(p, a), ab) / fmaxf(kly_v3_len2(ab), 1e-12f));
    return kly_v3_dist(p, kly_v3_add(a, kly_v3_scale(ab, t)));
}

static float hairline_y(const CharBody *bd, KlyVec3 p) {
    KlyVec3 hc = bd->land[L_HEAD_CENTER];
    float a = cm_atan2(p.x - hc.x, p.z - hc.z), ca = cm_cos(a);
    float front = bd->land[L_BROW].y + 0.024f, side = bd->land[L_EAR_L].y + 0.030f, back = bd->land[L_JAW_L].y - 0.004f;
    return ca > 0 ? cm_lerp(side, front, ca * ca) : cm_lerp(side, back, sqrtf(-ca));
}

static KlyVec3 skin_texel(const SkinCtx *s, const CharTexel *t) {
    const CharBody *bd = s->bd;
    const KlyCharacter *c = s->c;
    KlyVec3 p = t->p, col = s->base;
    if (t->flags & FL_EYE_SOCKET) return s->socket;
    if (t->flags & FL_MOUTH_IN) return s->inner;
    bool head = t->part == G_HEAD, torso = t->part == G_TORSO;
    bool arm = t->part == G_ARM_L || t->part == G_ARM_R, leg = t->part == G_LEG_L || t->part == G_LEG_R;
    bool hand = (t->part >= G_HAND_L && t->part <= G_PINKY_L) || (t->part >= G_HAND_R && t->part <= G_PINKY_R);
    bool finger = hand && t->part != G_HAND_L && t->part != G_HAND_R;
    bool foot = t->part == G_FOOT_L || t->part == G_FOOT_R;
    KlyVec3 m = bd->land[L_MOUTH];
    float ax = fabsf(p.x);
    /* vitiligo first: depigmentation lightens everything over it */
    if (c->skin.vitiligo > 0) {
        float bias = 0;
        if (head) bias += 0.12f * cm_saturate(1.0f - kly_v3_dist(kly_v3(ax, p.y, p.z), bd->joint[J_EYE_L]) / 0.05f);
        if (hand) bias += 0.10f;
        float v = 0.5f + 0.5f * cm_fbm3(kly_v3_scale(kly_v3(p.x, p.y, p.z), 5.5f), s->seed ^ 0x71u, 4) + bias;
        float th = 1.0f - 0.62f * c->skin.vitiligo;
        float k = cm_smoothstep(th, th + 0.035f, v);
        col = mixc(col, s->vitiligo, k);
    }
    /* palms and soles are lighter at every tone; nails pinker */
    if (t->chart == CH_HAND_L_BOT || t->chart == CH_HAND_R_BOT) col = mixc(col, s->palm, 0.75f);
    if (foot && p.y < 0.012f) col = mixc(col, s->palm, 0.7f);
    if (finger && (t->chart == CH_HAND_L_TOP || t->chart == CH_HAND_R_TOP)) {
        for (int sd = 0; sd < 2; ++sd)
            for (int f = 0; f < 5; ++f) {
                int j = (f == 0 ? J_THUMB3_L : J_INDEX3_L + 3 * (f - 1)) + (sd ? J_SIDE_OFFSET : 0);
                float d = kly_v3_dist(p, bd->tail[j]);
                if (d < 0.012f) col = mixc(col, s->nail, 0.8f * cm_smoothstep(0.012f, 0.008f, d));
            }
    }
    if (head) {
        /* lips */
        float hw = bd->land[L_MOUTH_L].x;
        float dy = p.y - m.y, ry = dy > 0 ? 0.0088f : 0.0098f;
        float e = (p.x / hw) * (p.x / hw) + (dy / ry) * (dy / ry);
        if (p.z > m.z - 0.012f && e < 1.3f) col = mixc(col, s->lip, cm_smoothstep(1.3f, 0.85f, e));
        /* readability at a distance: a soft lash line along the upper lid
         * margin and a darker line between the lips */
        if (t->flags & FL_LID_UPPER)
            for (int sd = 0; sd < 2; ++sd) {
                KlyVec3 ec = bd->joint[sd ? J_EYE_R : J_EYE_L];
                float d = kly_v3_dist(p, ec) / bd->eye_radius;
                if (d < 1.45f && p.y > ec.y - 0.3f * bd->eye_radius)
                    col = mixc(col, kly_v3_scale(s->hair, 0.35f), 0.75f * cm_smoothstep(1.45f, 1.08f, d));
            }
        if (p.z > m.z - 0.012f && fabsf(dy) < 0.0016f && e < 0.9f)
            col = mixc(col, kly_v3_scale(s->lip, 0.45f), 0.6f * cm_smoothstep(0.0016f, 0.0004f, fabsf(dy)) * cm_smoothstep(0.9f, 0.5f, e));
        /* blush on the cheeks */
        if (c->skin.blush > 0) {
            KlyVec3 ck = kly_v3_add(bd->joint[J_EYE_L], kly_v3(0.010f, -0.030f, -0.004f));
            float g = cm_exp(-kly_v3_len2(kly_v3_sub(kly_v3(ax, p.y, p.z), ck)) / (0.018f * 0.018f));
            col = mixc(col, s->blush, 0.55f * c->skin.blush * g);
        }
        /* eyebrows */
        for (int sd = 0; sd < 2; ++sd) {
            KlyVec3 e2 = bd->joint[sd ? J_EYE_R : J_EYE_L];
            float tx = (p.x - e2.x) / 0.022f * (sd ? -1.0f : 1.0f);
            if (fabsf(tx) > 1.15f || p.z < e2.z - 0.004f) continue;
            float yc = e2.y + 0.017f + 0.004f * (1.0f - tx * tx) - 0.002f * tx;
            float th = (0.0022f + 0.0035f * c->hair.brows) * (1.0f - 0.45f * cm_saturate(tx));
            float d = fabsf(p.y - yc);
            if (d < th) {
                float strokes = 0.6f + 0.4f * cm_noise3(kly_v3(p.x * 900.0f, p.y * 300.0f, p.z * 600.0f), s->seed);
                col = mixc(col, s->hair, (0.55f + 0.4f * c->hair.brows) * cm_smoothstep(th, th * 0.4f, d) *
                                              cm_smoothstep(1.15f, 0.8f, fabsf(tx)) * strokes);
            }
        }
        /* scalp under hair, buzz cuts and stubble */
        int style = c->hair.style;
        if (style != KLY_CHAR_HAIR_BALD && p.y > hairline_y(bd, p) - 0.004f) {
            float k = style == KLY_CHAR_HAIR_BUZZ ? 0.8f : 0.55f;
            float n = 0.75f + 0.25f * cm_noise3(kly_v3_scale(p, 800.0f), s->seed ^ 3u);
            col = mixc(col, s->hair, k * n * cm_smoothstep(-0.004f, 0.004f, p.y - hairline_y(bd, p)));
        }
        int fac = c->hair.facial;
        if (fac != KLY_CHAR_FACIAL_NONE) {
            KlyVec3 tip = bd->land[L_NOSE_TIP], ear = bd->land[L_EAR_L];
            float side = cm_saturate((ax - 0.02f) / 0.05f);
            float limit = cm_lerp(tip.y - 0.012f, ear.y - 0.012f, side);
            bool lips = e < 1.1f && p.z > m.z - 0.012f;
            if (p.y < limit && p.z > ear.z + 0.006f && !lips) {
                float dots = cm_noise3(kly_v3_scale(p, 1100.0f), s->seed ^ 9u);
                col = mixc(col, s->hair, (fac == KLY_CHAR_FACIAL_STUBBLE ? 0.45f : 0.6f) * cm_smoothstep(-0.2f, 0.4f, dots));
            }
        }
    }
    /* freckles: sun-exposed face, shoulders and arms */
    if (c->skin.freckles > 0) {
        float region = 0;
        if (head) region = cm_saturate(1.0f - kly_v3_dist(kly_v3(ax * 0.6f, p.y, p.z), bd->land[L_NOSE_BRIDGE]) / 0.06f);
        if (torso && p.y > bd->joint[J_SPINE2].y) region = 0.7f;
        if (arm) region = 0.6f;
        if (region > 0) {
            uint32_t h;
            float d = cm_cells3(kly_v3_scale(p, 240.0f), s->seed ^ 0xf1u, &h);
            float size = 0.12f + 0.22f * cm_hash_f(h);
            bool on = cm_hash_f(cm_hash_u32(h)) < c->skin.freckles * region;
            if (on) col = mixc(col, s->freckle, cm_smoothstep(size, size * 0.6f, d) * (0.6f + 0.4f * cm_hash_f(h ^ 77u)));
        }
    }
    /* birthmarks */
    for (int i = 0; i < s->nmarks; ++i) {
        float d = kly_v3_dist(p, s->marks[i]);
        if (d > s->mark_r[i] * 1.4f) continue;
        float edge = s->mark_r[i] * (0.85f + 0.3f * cm_noise3(kly_v3_scale(p, 300.0f), s->seed + (uint32_t)i));
        KlyVec3 mc = s->mark_kind[i] == 0 ? s->cafe : s->mark_kind[i] == 1 ? s->wine : s->mole;
        col = mixc(col, mc, (s->mark_kind[i] == 2 ? 0.9f : 0.6f) * cm_smoothstep(edge, edge * 0.7f, d));
    }
    /* scars */
    for (int i = 0; i < s->nscars; ++i) {
        float d = seg_d(p, s->scar_a[i], s->scar_b[i]);
        if (d < s->scar_w[i]) col = mixc(col, s->scar, 0.7f * cm_smoothstep(s->scar_w[i], s->scar_w[i] * 0.3f, d));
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
            col = mixc(col, s->stretch, 0.55f * region * patch * cm_smoothstep(0.75f, 0.95f, st) * c->skin.stretch_marks * 1.5f);
        }
    }
    /* body hair by region */
    float density = 0;
    float chest_y = bd->joint[J_SPINE2].y, neck_y = bd->joint[J_NECK].y;
    if (arm || (hand && (t->chart == CH_HAND_L_TOP || t->chart == CH_HAND_R_TOP) && !finger)) density = c->skin.hair_arms;
    else if (leg || (foot && p.y > 0.03f)) density = c->skin.hair_legs;
    else if (torso && p.z > 0 && p.y > chest_y - 0.07f && p.y < neck_y - 0.04f) density = c->skin.hair_chest;
    else if (torso && p.z > 0 && p.y <= chest_y - 0.07f) density = c->skin.hair_abdomen;
    else if (torso && p.z <= 0 && p.y > bd->joint[J_HIPS].y) density = c->skin.hair_back;
    else if (head && p.y < bd->joint[J_EYE_L].y - 0.01f) density = 0.35f * c->skin.hair_face;
    if (density > 0) {
        float n = cm_noise3(kly_v3(p.x * 700.0f, p.y * 260.0f, p.z * 700.0f), s->seed ^ 0xa1u);
        col = mixc(col, s->hair, 0.6f * cm_smoothstep(0.55f - 0.6f * density, 0.75f - 0.6f * density, n));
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
    return col;
}

void skin_texture(const CharBase *b, const CharTexel *g, uint32_t size, const KlyCharacter *c, bool nudity, bool chest,
                  KlyCharBytes *pixels, uint32_t *mips) {
    Luts *lt = kly_alloc(sizeof(Luts));
    luts_init(lt);
    SkinCtx s;
    memset(&s, 0, sizeof s);
    s.b = b, s.bd = &b->body0, s.c = c, s.nudity = nudity, s.chest = chest;
    s.seed = (uint32_t)(c->seed ^ (c->seed >> 32)) * 2654435761u + 17u;
    KlyVec3 lab = kly_char_skin_lab(c->skin.tone, (KlyCharUndertone)c->skin.undertone, c->skin.undertone_strength);
    float L = lab.x, deep = cm_saturate((70.0f - L) / 46.0f);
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
    s.socket = kly_v3(0.02f, 0.015f, 0.015f);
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
    size_t n = (size_t)size * size;
    kly_vec_resize(pixels, (uint32_t)(n * 4));
    KlyVec3 *lin = kly_alloc(sizeof(KlyVec3) * n);
    uint8_t *set = kly_alloc(n);
    for (size_t i = 0; i < n; ++i) {
        set[i] = g[i].set;
        lin[i] = g[i].set ? skin_texel(&s, &g[i]) : s.base;
    }
    /* dilate a few texels across chart borders so filtering never mixes in
     * the background */
    for (int pass = 0; pass < 4; ++pass) {
        uint8_t *nset = kly_alloc(n);
        memcpy(nset, set, n);
        for (uint32_t y = 0; y < size; ++y)
            for (uint32_t x = 0; x < size; ++x) {
                size_t i = (size_t)y * size + x;
                if (set[i]) continue;
                KlyVec3 acc = kly_v3(0, 0, 0);
                int cnt = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        int xx = (int)x + dx, yy = (int)y + dy;
                        if (xx < 0 || yy < 0 || xx >= (int)size || yy >= (int)size) continue;
                        size_t j = (size_t)yy * size + (size_t)xx;
                        if (set[j]) acc = kly_v3_add(acc, lin[j]), cnt++;
                    }
                if (cnt) {
                    lin[i] = kly_v3_scale(acc, 1.0f / (float)cnt);
                    nset[i] = 1;
                }
            }
        kly_free(set);
        set = nset;
    }
    for (size_t i = 0; i < n; ++i) {
        pixels->data[4 * i + 0] = enc(lt, lin[i].x);
        pixels->data[4 * i + 1] = enc(lt, lin[i].y);
        pixels->data[4 * i + 2] = enc(lt, lin[i].z);
        pixels->data[4 * i + 3] = 255;
    }
    kly_free(lin);
    kly_free(set);
    *mips = build_mips(lt, pixels, size, size);
    kly_free(lt);
}

/* ---- eyes ---- */

void eye_texture(const KlyCharEyes *e, KlyCharBytes *pixels, uint32_t *w, uint32_t *h, uint32_t *mips) {
    Luts *lt = kly_alloc(sizeof(Luts));
    luts_init(lt);
    const uint32_t W = 256, H = 128;
    *w = W, *h = H;
    kly_vec_resize(pixels, W * H * 4);
    KlyVec3 sclera = kly_v3(0.70f, 0.67f, 0.62f); /* not paper-white: the eyes read as eyes, not stares */
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            int side = x >= H;
            KlyVec3 iris = char_srgb_to_linear3(side && e->heterochromia ? e->iris_right : e->iris);
            float dx = ((float)(x - (uint32_t)side * H) + 0.5f) / (float)H * 2.0f - 1.0f;
            float dy = ((float)y + 0.5f) / (float)H * 2.0f - 1.0f;
            float rr = sqrtf(dx * dx + dy * dy), th = rr * KLY_PI;
            float ang = cm_atan2(dy, dx);
            KlyVec3 col;
            const float pupil = 0.26f, iris_r = 0.70f; /* a large iris reads at game distances */
            if (th < pupil) col = kly_v3(0.008f, 0.008f, 0.01f);
            else if (th < iris_r) {
                float t = (th - pupil) / (iris_r - pupil);
                float streak = 0.75f + 0.35f * cm_noise3(kly_v3(cm_cos(ang) * 6.0f, cm_sin(ang) * 6.0f, t * 3.0f), 5u + (uint32_t)side);
                col = kly_v3_scale(iris, streak * (1.15f - 0.55f * t * t));
                col = kly_v3_lerp(col, kly_v3_scale(iris, 0.35f), cm_smoothstep(0.82f, 1.0f, t)); /* limbal ring */
                col = kly_v3_lerp(col, kly_v3_scale(iris, 1.4f), 0.25f * cm_smoothstep(0.2f, 0.0f, t)); /* collarette */
            } else {
                col = sclera;
                col = kly_v3_lerp(col, kly_v3(0.55f, 0.35f, 0.32f), 0.5f * cm_smoothstep(1.6f, 2.8f, th));
            }
            size_t i = ((size_t)y * W + x) * 4;
            pixels->data[i] = enc(lt, col.x);
            pixels->data[i + 1] = enc(lt, col.y);
            pixels->data[i + 2] = enc(lt, col.z);
            pixels->data[i + 3] = 255;
        }
    *mips = build_mips(lt, pixels, W, H);
    kly_free(lt);
}
