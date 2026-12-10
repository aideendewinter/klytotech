/* Clothes and hair textures on the body's atlas.
 *
 * Garment shells and the hair's shells (the scalp cap, facial hair) carry
 * the body's UVs, so they are painted like the skin: per texel of the
 * G-buffer, as a function of the template position. Clothes: every worn
 * garment in one texture, the outermost one where several cover a texel
 * (what shows; an inner layer shows past the outer one's hem, where it is
 * painted); the flares of skirts and coats, and the hair's tubes and bun,
 * map to free strips of the atlas (their UVs run round and back, so
 * their rings close without seams).
 *
 * Fabrics are stylized and painterly rather than woven thread by thread
 * (a texel is a few millimetres on the body): soft dabs of value and
 * temperature, the fabric's grain at the scale it reads at (knit ribs at
 * hems and cuffs, denim's twill and its fades, leather's grain and
 * scuffs, linen's slubs, a plain weave's crosshatch), seams down the
 * sides and limbs and hems as painted, stitched lines with a soft
 * shadow, in colour (the garment's, tinted per texel) with normal and ORM
 * maps. Hair: strands (clumps, finer strokes, curls for curly and coily
 * hair), lighter towards the tips, painted grey and then coloured in the
 * hair's colour (hair_colorize). */
#include "character_internal.h"

#include <math.h>

const float CHAR_UV_FLARE[2][4] = { { 0.505f, 0.845f, 0.995f, 0.918f }, { 0.505f, 0.922f, 0.995f, 0.995f } };
const float CHAR_UV_STRANDS[4] = { 0.405f, 0.805f, 0.635f, 0.895f };

void char_flare_uv(int which, float s, float t, KlyVec2 *uv) {
    const float *r = CHAR_UV_FLARE[which ? 1 : 0];
    *uv = kly_v2(r[0] + (r[2] - r[0]) * cm_saturate(s), r[1] + (r[3] - r[1]) * cm_saturate(t));
}

KlyCharFabric char_garment_fabric(const KlyCharGarment *g) {
    if (g->fabric > KLY_CHAR_FABRIC_DEFAULT && g->fabric < KLY_CHAR_FABRIC_COUNT) return (KlyCharFabric)g->fabric;
    switch (g->kind) {
    case KLY_CHAR_GARMENT_PANTS: return KLY_CHAR_FABRIC_DENIM;
    case KLY_CHAR_GARMENT_SHORTS:
    case KLY_CHAR_GARMENT_COAT: return KLY_CHAR_FABRIC_WEAVE;
    case KLY_CHAR_GARMENT_SKIRT: return KLY_CHAR_FABRIC_LINEN;
    case KLY_CHAR_GARMENT_SHOES: return KLY_CHAR_FABRIC_LEATHER;
    default: return KLY_CHAR_FABRIC_KNIT;
    }
}

static float gauss1(float d, float w) { return cm_exp(-(d / w) * (d / w)); }

/* A groove of width w at distance d (no narrower than a texel and a bit). */
static float line(float d, float w, float tx) {
    float we = fmaxf(w, 1.2f * tx);
    return gauss1(d, we) * (w / we);
}

/* ---- clothes ---- */

typedef struct ClothCtx {
    const CharRest *bd;
    const CharTexel *g;
    uint32_t gsize, stride, size;
    int n;
    int kind[KLY_CHAR_GARMENT_COUNT]; /* worn garments, outermost first */
    int fabric[KLY_CHAR_GARMENT_COUNT];
    KlyVec3 col[KLY_CHAR_GARMENT_COUNT]; /* linear */
    uint32_t seed;
    PaintCoarse coarse; /* the dabs and the broad variation */
} ClothCtx;

static void cloth_coarse(const void *ctxp, KlyVec3 p, float *out) {
    const ClothCtx *cx = ctxp;
    out[0] = paint_dabs(kly_v3_scale(p, 16.0f), cx->seed ^ 0xc10u, 4);
    out[1] = cm_fbm3(kly_v3_scale(p, 4.0f), cx->seed ^ 0xc11u, 2);
}

/* Where on a garment a texel is: its place, coordinates along the cloth's
 * warp and round its weft (metres), the distance to its hem (metres, < 0
 * none) and to the nearest seam. */
typedef struct ClothAt {
    KlyVec3 p;
    float along, around, hem, seam, waist, front;
    bool shoe, sole, flare; /* the shoe's own chart, its sole (or the sole's edge round the upper) */
    float dab, broad; /* the painterly variation there */
    float flex;       /* the shoe's creases over the ball */
} ClothAt;

static float ang_dist(float a, float b) {
    float d = fabsf(a - b);
    while (d > KLY_PI) d = fabsf(d - 2.0f * KLY_PI);
    return d;
}

static void paint_fabric(const ClothCtx *cx, int gi, const ClothAt *at, float tx, PaintTexel *o) {
    int fab = cx->fabric[gi];
    KlyVec3 base = cx->col[gi], p = at->p;
    uint32_t seed = cx->seed + (uint32_t)cx->kind[gi] * 7919u;
    float lum = 0.2126f * base.x + 0.7152f * base.y + 0.0722f * base.z;
    /* painterly dabs of value and temperature */
    float dab = at->dab, broad = at->broad;
    float v = 1.0f + 0.11f * dab + 0.08f * broad;
    KlyVec3 warm = kly_v3(1.04f, 1.0f, 0.95f), cool = kly_v3(0.96f, 0.99f, 1.05f);
    KlyVec3 tint = kly_v3_lerp(cool, warm, cm_saturate(0.5f + 0.9f * broad)); /* lighter dabs lean warm, darker cool */
    KlyVec3 col = kly_v3(base.x * tint.x * v, base.y * tint.y * v, base.z * tint.z * v);
    float h = 0, rough = 0.88f, ao = 1.0f;
    /* stitch colour: a lighter or darker thread of the garment's own hue
     * (contrast gold on denim) */
    KlyVec3 thread = lum < 0.18f ? kly_v3_add(kly_v3_scale(base, 1.35f), kly_v3(0.025f, 0.025f, 0.025f)) : kly_v3_scale(base, 0.6f);
    float hem_w = 0.018f;
    switch (fab) {
    case KLY_CHAR_FABRIC_KNIT: {
        /* jersey: fine stitch columns, barely there; ribbed bands at hems */
        float colw = 2.0f * KLY_PI / 0.0045f;
        float fine = cm_smoothstep(0.0022f, 0.0010f, tx);
        h += 0.00004f * fine * cm_sin(at->around * colw);
        float rib = at->hem >= 0 ? cm_smoothstep(hem_w, hem_w * 0.8f, at->hem) : 0;
        float ribw = 2.0f * KLY_PI / 0.006f;
        float ribs = cm_sin(at->around * ribw) * cm_smoothstep(0.0028f, 0.0014f, tx);
        h += 0.00012f * rib * ribs;
        col = kly_v3_scale(col, 1.0f - 0.14f * rib * (0.5f - 0.5f * ribs));
        /* heather: a slightly speckled yarn */
        col = kly_v3_scale(col, 1.0f + 0.05f * cm_noise3(kly_v3(at->around * 900.0f, at->along * 300.0f, 0.5f), seed ^ 0xc13u));
        rough = 0.92f;
        hem_w = 0.0f; /* ribbed instead of a sewn hem */
        break;
    }
    case KLY_CHAR_FABRIC_WEAVE: {
        float pw = 2.0f * KLY_PI / 0.004f, fine = cm_smoothstep(0.0022f, 0.0010f, tx);
        h += 0.00003f * fine * (cm_sin(at->along * pw) + cm_sin(at->around * pw));
        float slub = cm_fbm3(kly_v3(at->around * 60.0f, at->along * 220.0f, 0.0f), seed ^ 0xc14u, 2);
        col = kly_v3_scale(col, 1.0f + 0.1f * slub);
        rough = 0.86f;
        break;
    }
    case KLY_CHAR_FABRIC_DENIM: {
        /* twill diagonals, the white weft showing through more where the
         * cloth wears: thigh fronts, knees, the seat */
        float pw = 2.0f * KLY_PI / 0.005f, fine = cm_smoothstep(0.0026f, 0.0012f, tx);
        float tw = cm_sin((at->along + at->around) * pw);
        h += 0.00005f * fine * tw;
        float wear = 0;
        const CharRest *bd = cx->bd;
        for (int s = 0; s < 2; ++s) {
            int lo = s ? J_LEG_OFFSET : 0;
            KlyVec3 kn = kly_v3_add(bd->joint[J_LEG_L + lo], kly_v3(0, 0.0f, 0.05f));
            KlyVec3 th = kly_v3_add(kly_v3_lerp(bd->joint[J_UPLEG_L + lo], bd->joint[J_LEG_L + lo], 0.45f), kly_v3(0, 0, 0.07f));
            KlyVec3 dk = kly_v3_sub(p, kn), dt = kly_v3_sub(p, th);
            dk.y *= 0.5f, dt.y *= 0.45f; /* worn in long patches down the leg */
            wear = fmaxf(wear, 0.7f * cm_exp(-kly_v3_len2(dk) / (0.04f * 0.04f)));
            wear = fmaxf(wear, 0.55f * cm_exp(-kly_v3_len2(dt) / (0.06f * 0.06f)));
        }
        /* broken up in vertical streaks, as washed denim fades */
        wear *= cm_saturate(0.45f + 0.9f * cm_fbm3(kly_v3(p.x * 90.0f, p.y * 14.0f, p.z * 90.0f), seed ^ 0xc15u, 3));
        KlyVec3 faded = kly_v3_lerp(col, kly_v3(0.55f, 0.62f, 0.72f), 0.25f);
        col = kly_v3_lerp(col, faded, cm_saturate(wear * 0.8f + 0.12f * (0.5f + 0.5f * tw) * fine));
        /* whiskers fanning from the crotch */
        KlyVec3 crotch = bd->land[L_PUBIS];
        float dy = p.y - (crotch.y - 0.03f), ax = fabsf(p.x);
        if (p.z > 0.0f && dy < 0.04f && dy > -0.10f && ax > 0.02f && ax < 0.13f) {
            float wk = cm_pos(cm_sin((dy + 0.25f * (ax - 0.02f)) * 2.0f * KLY_PI / 0.022f));
            wk = wk * wk * wk * cm_smoothstep(0.13f, 0.05f, ax) * cm_smoothstep(-0.10f, -0.02f, dy);
            col = kly_v3_lerp(col, faded, 0.35f * wk);
        }
        thread = kly_v3(0.62f, 0.38f, 0.10f);
        rough = 0.8f;
        break;
    }
    case KLY_CHAR_FABRIC_LEATHER: {
        uint32_t ch;
        float cell = cm_cells3(kly_v3_scale(p, 420.0f), seed ^ 0xc16u, &ch);
        float grain = cm_smoothstep(0.0f, 0.5f, cell) * cm_smoothstep(0.0018f, 0.0008f, tx);
        h += 0.00003f * grain;
        /* a shoe's creases across the ball, lighter scuffs, a sole (dark
         * under a dark shoe, pale under a light one) */
        float crease = 0;
        if (at->shoe && at->flex > 0) {
            float s = cm_sin(at->along * 2.0f * KLY_PI / 0.012f + 2.0f * cm_noise3(kly_v3_scale(p, 60.0f), seed ^ 0xc17u));
            crease = cm_pos(s) * cm_pos(s) * at->flex;
            h -= 0.00008f * crease;
        }
        float scuff = cm_pos(cm_fbm3(kly_v3_scale(p, 40.0f), seed ^ 0xc18u, 3)) * 0.4f;
        col = kly_v3_scale(col, (1.0f - 0.15f * crease) * (1.0f + 0.25f * scuff) * (0.94f + 0.06f * grain));
        rough = 0.42f + 0.25f * scuff;
        if (at->sole) {
            col = kly_v3_lerp(col, lum > 0.45f ? kly_v3(0.70f, 0.68f, 0.64f) : kly_v3(0.05f, 0.04f, 0.035f), 0.8f);
            rough = 0.7f;
        }
        thread = kly_v3_scale(base, 0.45f);
        hem_w = at->shoe ? 0.012f : 0.0f; /* a shoe's collar round the cuff */
        break;
    }
    case KLY_CHAR_FABRIC_LINEN:
    default: {
        float slub = cm_fbm3(kly_v3(at->around * 25.0f, at->along * 260.0f, 0.3f), seed ^ 0xc19u, 3);
        float slub2 = cm_fbm3(kly_v3(at->around * 260.0f, at->along * 25.0f, 0.7f), seed ^ 0xc1au, 2);
        col = kly_v3_scale(col, 1.0f + 0.12f * slub + 0.08f * slub2);
        h += 0.00004f * (slub + slub2) * cm_smoothstep(0.0026f, 0.0012f, tx);
        rough = 0.9f;
        break;
    }
    }
    /* seams: a groove with a soft shadow, a stitched line beside it */
    if (at->seam >= 0 && at->seam < 0.012f) {
        float g = line(at->seam, 0.0016f, tx);
        h -= 0.00006f * g;
        ao -= 0.25f * g;
        col = kly_v3_scale(col, 1.0f - 0.4f * g);
        float st = line(fabsf(at->seam - 0.005f), 0.0011f, tx);
        float dash = cm_smoothstep(-0.2f, 0.3f, cm_sin(at->along * 2.0f * KLY_PI / 0.0065f));
        col = kly_v3_lerp(col, thread, 0.85f * st * dash);
        h += 0.00003f * st * dash;
    }
    /* hems: folded over (a soft shadow under the fold), a stitched line */
    if (hem_w > 0 && at->hem >= 0 && at->hem < hem_w + 0.004f) {
        float fold = line(at->hem - hem_w, 0.002f, tx);
        h -= 0.0001f * fold;
        col = kly_v3_scale(col, 1.0f - 0.3f * fold);
        float edge = cm_smoothstep(0.004f, 0.0f, at->hem);
        ao -= 0.2f * edge;
        float st = line(fabsf(at->hem - (hem_w - 0.004f)), 0.0011f, tx);
        float dash = cm_smoothstep(-0.2f, 0.3f, cm_sin(at->around * 2.0f * KLY_PI / 0.0065f));
        col = kly_v3_lerp(col, thread, 0.85f * st * dash);
    }
    /* trousers' and shorts' waistband */
    if (at->waist >= 0 && at->waist < 0.04f) {
        float band = cm_smoothstep(0.036f, 0.032f, at->waist);
        col = kly_v3_scale(col, 1.0f - 0.06f * band);
        float fold = line(at->waist - 0.034f, 0.002f, tx);
        h -= 0.0001f * fold;
        ao -= 0.15f * fold;
        float st = line(fabsf(at->waist - 0.029f), 0.0011f, tx) + line(fabsf(at->waist - 0.005f), 0.0011f, tx);
        float dash = cm_smoothstep(-0.2f, 0.3f, cm_sin(at->around * 2.0f * KLY_PI / 0.0065f));
        col = kly_v3_lerp(col, thread, 0.55f * cm_saturate(st) * dash);
    }
    /* a coat's front: the opening's edge and buttons down it */
    if (at->front >= 0 && at->front < 0.03f) {
        float edge = line(at->front, 0.0012f, tx);
        h -= 0.0001f * edge;
        ao -= 0.3f * edge;
        col = kly_v3_scale(col, 1.0f - 0.3f * edge);
        float st = line(fabsf(at->front - 0.012f), 0.0006f, tx);
        float dash = cm_smoothstep(-0.2f, 0.3f, cm_sin(at->along * 2.0f * KLY_PI / 0.0065f));
        col = kly_v3_lerp(col, thread, 0.5f * st * dash);
        float by = fmodf(at->along + 10.0f, 0.085f) - 0.0425f, bx = at->front - 0.02f;
        float bd2 = sqrtf(by * by + bx * bx);
        if (bd2 < 0.0085f) {
            float b = cm_smoothstep(0.0085f, 0.0065f, bd2);
            col = kly_v3_lerp(col, kly_v3_scale(base, 0.35f), b);
            h += 0.0003f * b * cm_saturate(1.0f - bd2 / 0.0085f);
            rough = cm_lerp(rough, 0.35f, b);
        }
    }
    o->col = col;
    o->h = h;
    o->rough = cm_clamp(rough, 0.05f, 1.0f);
    o->ao = cm_saturate(ao);
}

/* Distance from p to segment ab (2D). */
static float seg_dist(float px, float py, float ax, float ay, float bx, float by) {
    float ex = bx - ax, ey = by - ay, ee = ex * ex + ey * ey;
    float t = ee > 0 ? cm_saturate(((px - ax) * ex + (py - ay) * ey) / ee) : 0.0f;
    float dx = px - ax - ex * t, dy = py - ay - ey * t;
    return sqrtf(dx * dx + dy * dy);
}

/* A shoe on its own chart (CHAR_UV_SHOE; which: 0 the upper, 1 the sole;
 * r across it, 0 the top's middle and 1 the welt, t heel to toe): the
 * leather with the sole's edge round the welt and a stitched seam above
 * it, a padded collar round the cuff, a seam down the back of the heel
 * and round the toe cap, creases over the ball, and laces up the throat.
 * Lengths are nominal (the template's foot): about 12 cm from the top to
 * the welt, 40 cm heel to toe round the profile. */
#define SHOE_AROUND 0.12f
#define SHOE_ALONG 0.40f
static void paint_shoe(const ClothCtx *cx, int gi, int which, float r, float t, float tx, PaintTexel *o) {
    float around = r * SHOE_AROUND, along = t * SHOE_ALONG;
    ClothAt at = { kly_v3(around, 0.0f, along), along, around, -1, -1, -1, -1, true, which == 1, false, 0, 0, 0 };
    float tb = CHAR_SHOE_T_CUFF[0], tf = CHAR_SHOE_T_CUFF[1];
    if (which == 0) {
        at.sole = r > CHAR_SHOE_R_BAND;
        /* the welt's seam just above the sole's edge, the heel's down its back */
        at.seam = at.sole ? -1 : (CHAR_SHOE_R_BAND - r) * SHOE_AROUND;
        if (t < tb) at.seam = fminf(at.seam, around);
        /* the collar round the cuff's opening */
        float dt = t < tb ? tb - t : t > tf ? t - tf : 0.0f;
        at.hem = sqrtf(around * around + dt * SHOE_ALONG * dt * SHOE_ALONG);
        at.flex = cm_smoothstep(0.07f, 0.0f, fabsf(t - CHAR_SHOE_T_BALL)) * cm_smoothstep(0.8f, 0.35f, r);
    }
    float fields[PAINT_COARSE_VALUES];
    cloth_coarse(cx, at.p, fields);
    at.dab = fields[0], at.broad = fields[1];
    paint_fabric(cx, gi, &at, tx, o);
    if (which) return;
    KlyVec3 base = cx->col[gi];
    float lum = 0.2126f * base.x + 0.7152f * base.y + 0.0722f * base.z;
    KlyVec3 thread = lum < 0.18f ? kly_v3_add(kly_v3_scale(base, 1.35f), kly_v3(0.025f, 0.025f, 0.025f)) : kly_v3_scale(base, 0.45f);
    /* the toe cap's seam, curving back down the sides */
    if (r < CHAR_SHOE_R_BAND) {
        float d = fabsf(t - (CHAR_SHOE_T_TOECAP - 0.06f * r * r)) * SHOE_ALONG;
        float g = line(d, 0.0016f, tx);
        o->h -= 0.00006f * g;
        o->ao -= 0.25f * g;
        o->col = kly_v3_scale(o->col, 1.0f - 0.35f * g);
        float st = line(fabsf(d - 0.004f), 0.0011f, tx) * (t < CHAR_SHOE_T_TOECAP - 0.06f * r * r ? 1.0f : 0.0f);
        float dash = cm_smoothstep(-0.2f, 0.3f, cm_sin(around * 2.0f * KLY_PI / 0.0065f));
        o->col = kly_v3_lerp(o->col, thread, 0.85f * st * dash);
    }
    /* laces up the throat: the tongue between two rows of eyelets, the lace
     * crossing from one to the next */
    float l0 = tf + 0.012f, l1 = tf + 0.17f;
    if (t > l0 - 0.02f && t < l1 + 0.02f && r < 0.3f) {
        float re = 0.15f, stepl = 0.03f;
        float tongue = cm_smoothstep(re * SHOE_AROUND - 0.002f, re * SHOE_AROUND - 0.006f, around) * cm_smoothstep(l0 - 0.01f, l0, t) * cm_smoothstep(l1 + 0.01f, l1, t);
        o->col = kly_v3_scale(o->col, 1.0f - 0.18f * tongue);
        o->h -= 0.0002f * tongue;
        /* the facing's edge, stitched */
        float fe = fabsf(around - (re + 0.06f) * SHOE_AROUND) * (t > l0 - 0.01f && t < l1 + 0.01f ? 1.0f : 1e3f);
        float fg = line(fe, 0.0012f, tx);
        o->col = kly_v3_scale(o->col, 1.0f - 0.3f * fg);
        o->h -= 0.00008f * fg;
        float lace = 0, ring = 0, hole = 0;
        for (int k = 0; l0 + stepl * (float)k <= l1 + 1e-4f; ++k) {
            float tk = l0 + stepl * (float)k, tn = tk + stepl;
            float dx = (r - re) * SHOE_AROUND, dy = (t - tk) * SHOE_ALONG, de = sqrtf(dx * dx + dy * dy);
            ring = fmaxf(ring, line(fabsf(de - 0.0022f), 0.0007f, tx));
            hole = fmaxf(hole, cm_smoothstep(0.0018f, 0.0012f, de));
            if (tn > l1 + 1e-4f) continue;
            float mx = 0.0f, my = 0.5f * (tk + tn) * SHOE_ALONG;
            float dl = fminf(seg_dist(around, along, re * SHOE_AROUND, tk * SHOE_ALONG, mx, my), seg_dist(around, along, mx, my, re * SHOE_AROUND, tn * SHOE_ALONG));
            lace = fmaxf(lace, cm_smoothstep(0.0016f, 0.0010f, dl));
        }
        KlyVec3 lacecol = lum > 0.45f ? kly_v3_scale(base, 0.92f) : kly_v3(0.62f, 0.60f, 0.56f);
        o->col = kly_v3_lerp(o->col, kly_v3(0.02f, 0.02f, 0.02f), 0.85f * hole);
        o->col = kly_v3_lerp(o->col, kly_v3(0.35f, 0.33f, 0.30f), 0.8f * ring * (1.0f - hole));
        o->col = kly_v3_lerp(o->col, lacecol, lace);
        o->h += 0.0003f * lace - 0.0001f * hole;
        o->rough = cm_lerp(o->rough, 0.85f, lace);
        o->ao -= 0.3f * hole;
    }
    o->ao = cm_saturate(o->ao);
}

static bool cloth_paint(const void *ctxp, uint32_t x, uint32_t y, PaintTexel *o) {
    const ClothCtx *cx = ctxp;
    const CharRest *bd = cx->bd;
    float u = ((float)x + 0.5f) / (float)cx->size, v = ((float)y + 0.5f) / (float)cx->size;
    float tx = 1.0f / (float)cx->size * 1.2f; /* about a texel's size on the body (metres per atlas unit ~1.2) */
    /* shoes: their chart */
    for (int k = 0; k < 2; ++k) {
        const float *r = CHAR_UV_SHOE[k];
        if (u < r[0] || u > r[2] || v < r[1] || v > r[3]) continue;
        for (int i = 0; i < cx->n; ++i) {
            if (cx->kind[i] != KLY_CHAR_GARMENT_SHOES) continue;
            float rs = (u - r[0]) / (r[2] - r[0]), ts = (v - r[1]) / (r[3] - r[1]);
            float txs = fmaxf(SHOE_AROUND / (r[2] - r[0]), SHOE_ALONG / (r[3] - r[1])) / (float)cx->size;
            paint_shoe(cx, i, k, rs, ts, txs, o);
            return true;
        }
        return false;
    }
    /* flares: their strips */
    for (int k = 0; k < 2; ++k) {
        const float *r = CHAR_UV_FLARE[k];
        if (u < r[0] || u > r[2] || v < r[1] || v > r[3]) continue;
        int want = k ? KLY_CHAR_GARMENT_COAT : KLY_CHAR_GARMENT_SKIRT;
        for (int i = 0; i < cx->n; ++i) {
            if (cx->kind[i] != want) continue;
            float s = (u - r[0]) / (r[2] - r[0]), t = (v - r[1]) / (r[3] - r[1]);
            float y0 = bd->joint[J_HIPS].y - 0.04f;
            float y1 = k ? bd->joint[J_UPLEG_L].y - 0.24f : bd->joint[J_LEG_L].y + 0.07f;
            float len = y0 - y1, r0 = k ? 0.2f : 0.19f;
            /* s runs front (0) to back (1) round either side */
            float ang = s * KLY_PI;
            /* (the side seam as wide as on the band above: a skirt's flare
             * is sewn to it) */
            ClothAt at = { kly_v3(cm_sin(ang) * r0, cm_lerp(y0, y1, t), cm_cos(ang) * r0), cm_lerp(y0, y1, t), ang * r0 * (1.0f + 0.3f * t),
                           (1.0f - t) * len, fabsf(s - 0.5f) * KLY_PI * (k ? r0 : 0.14f), -1, k ? s * KLY_PI * r0 : -1, false, false, true };
            tx = (KLY_PI * r0) / ((r[2] - r[0]) * (float)cx->size);
            float fields[PAINT_COARSE_VALUES];
            cloth_coarse(cx, at.p, fields);
            at.dab = fields[0], at.broad = fields[1];
            paint_fabric(cx, i, &at, tx, o);
            return true;
        }
        return false;
    }
    uint32_t gx = x * cx->stride, gy = y * cx->stride;
    const CharTexel *t = &cx->g[(size_t)gy * cx->gsize + gx];
    if (!t->set || (t->flags & FL_ANALYTIC)) return false;
    tx = paint_texel_size(cx->g, cx->gsize, gx, gy) * (float)cx->stride;
    KlyVec3 p = t->p;
    int part = t->part;
    /* the outermost garment covering the texel; just past every hem, the
     * nearest one (a hem's texels filter in its own colour, not the
     * background's). A skirt's or a coat's band reaches a few texels past
     * its lower edge, under the flare: the band's edge filters in its own
     * colour, not that of the garment under it. */
    int pick = -1;
    float pf = -0.12f;
    for (int i = 0; i < cx->n; ++i) {
        if (cx->kind[i] == KLY_CHAR_GARMENT_SHOES) continue; /* (its own chart) */
        float f = char_garment_field(bd, (KlyCharGarmentKind)cx->kind[i], part, p);
        bool band = (cx->kind[i] == KLY_CHAR_GARMENT_SKIRT || cx->kind[i] == KLY_CHAR_GARMENT_COAT) && p.y < bd->joint[J_HIPS].y;
        if (f > (band ? -3.0f * tx : 0.0f)) {
            pick = i, pf = f;
            break;
        }
        if (f > pf) pick = i, pf = f;
    }
    for (int i = pick < 0 ? cx->n : pick; i < cx->n && i == pick; ++i) {
        float f = fmaxf(pf, 0.0f);
        ClothAt at = { p, p.y, 0, -1, -1, -1, -1, false, false, false };
        bool arm = part == G_ARM_L || part == G_ARM_R, leg = part == G_LEG_L || part == G_LEG_R;
        bool foot = part == G_FOOT_L || part == G_FOOT_R;
        int kind = cx->kind[i];
        if (arm) {
            int so = p.x >= 0 ? 0 : J_SIDE_OFFSET;
            KlyVec3 sh = bd->joint[J_ARM_L + so], wr = bd->joint[J_HAND_L + so];
            KlyVec3 ax = kly_v3_norm(kly_v3_sub(wr, sh));
            KlyVec3 d = kly_v3_sub(p, sh);
            at.along = kly_v3_dot(d, ax);
            KlyVec3 rad = kly_v3_sub(d, kly_v3_scale(ax, at.along));
            KlyVec3 e1 = kly_v3_norm(kly_v3_sub(kly_v3(0, 0, 1), kly_v3_scale(ax, ax.z))), e2 = kly_v3_cross(ax, e1);
            float a = cm_atan2(kly_v3_dot(rad, e2), kly_v3_dot(rad, e1));
            at.around = a * 0.045f;
            /* the seam under the arm */
            KlyVec3 inw = kly_v3(p.x >= 0 ? -1.0f : 1.0f, -0.3f, -0.2f); /* towards the body: the inner arm */
            float under = cm_atan2(kly_v3_dot(inw, e2), kly_v3_dot(inw, e1));
            at.seam = ang_dist(a, under) * 0.045f;
            at.hem = f * kly_v3_dist(sh, wr);
        } else if (leg || foot) {
            int lo = p.x >= 0 ? 0 : J_LEG_OFFSET;
            KlyVec3 c = kly_v3_lerp(bd->joint[J_UPLEG_L + lo], bd->joint[J_FOOT_L + lo],
                                    cm_saturate((bd->joint[J_UPLEG_L + lo].y - p.y) / (bd->joint[J_UPLEG_L + lo].y - bd->joint[J_FOOT_L + lo].y)));
            float a = cm_atan2(p.x - c.x, p.z - c.z);
            at.around = a * 0.06f;
            /* seams down the outside and the inside of the leg */
            float out = p.x >= 0 ? 0.5f * KLY_PI : -0.5f * KLY_PI;
            at.seam = fminf(ang_dist(a, out), ang_dist(a, -out)) * 0.06f;
            at.hem = f;
        } else {
            float a = cm_atan2(p.x, p.z + 0.012f);
            at.around = a * 0.14f;
            /* side seams, from the armpits down */
            if (p.y < bd->joint[J_SPINE2].y - 0.02f) at.seam = fminf(ang_dist(a, 0.5f * KLY_PI), ang_dist(a, -0.5f * KLY_PI)) * 0.14f;
            at.hem = f;
            if (kind == KLY_CHAR_GARMENT_COAT) at.front = fabsf(a) * 0.14f;
        }
        if (kind == KLY_CHAR_GARMENT_PANTS || kind == KLY_CHAR_GARMENT_SHORTS || kind == KLY_CHAR_GARMENT_SKIRT) {
            float w = bd->joint[J_SPINE].y + (kind == KLY_CHAR_GARMENT_SKIRT ? 0.01f : 0.0f) - p.y;
            if (part == G_TORSO && w >= 0) at.waist = w, at.hem = kind == KLY_CHAR_GARMENT_SKIRT ? -1 : at.hem;
            if (part == G_TORSO && kind != KLY_CHAR_GARMENT_SKIRT) at.hem = -1;
        }
        /* the skirt's hem is on its flare */
        if (kind == KLY_CHAR_GARMENT_SKIRT || (kind == KLY_CHAR_GARMENT_COAT && part == G_TORSO && p.y < bd->joint[J_HIPS].y))
            at.hem = -1;
        float fields[PAINT_COARSE_VALUES];
        if (!paint_coarse_sample(&cx->coarse, x, y, t->chart, fields)) cloth_coarse(cx, p, fields);
        at.dab = fields[0], at.broad = fields[1];
        paint_fabric(cx, i, &at, tx, o);
        return true;
    }
    return false;
}

void cloth_texture(const CharBase *b, const CharTexel *g, uint32_t gsize, uint32_t size, const KlyCharacter *c, const bool *wear,
                   KlyJobSystem *jobs, CharMaps *out) {
    ClothCtx cx;
    memset(&cx, 0, sizeof cx);
    cx.bd = &b->rest0, cx.g = g, cx.gsize = gsize, cx.size = size, cx.stride = gsize / size;
    cx.seed = (uint32_t)(c->seed ^ (c->seed >> 32)) * 2246822519u + 0x5eedu;
    /* outermost first: the reverse of the bake's ranks (layers, then kinds) */
    for (int layer = 2; layer >= 0; --layer)
        for (int k = KLY_CHAR_GARMENT_COUNT - 1; k >= 0; --k) {
            if (!wear[k] || (int)kly_char_garment_layer((KlyCharGarmentKind)k) != layer) continue;
            KlyCharGarment gm = { k, kly_v3(0.82f, 0.80f, 0.78f), KLY_CHAR_FABRIC_DEFAULT }; /* the cover layer */
            for (uint32_t i = 0; i < c->garments.len; ++i)
                if (c->garments.data[i].kind == k) gm = c->garments.data[i];
            cx.kind[cx.n] = k;
            cx.fabric[cx.n] = char_garment_fabric(&gm);
            cx.col[cx.n] = char_srgb_to_linear3(gm.color);
            cx.n++;
        }
    CharPainter p = { .w = size, .h = size, .fn = cloth_paint, .ctx = &cx, .background = cx.n ? cx.col[0] : kly_v3(0.5f, 0.5f, 0.5f),
                      .rough_default = 0.85f, .g = g, .gsize = gsize, .stride = cx.stride, .rough_max = CHAR_CLOTH_ROUGH,
                      .dilate = 8, .maps = true, .relief = 3.0f };
    paint_coarse_build(&cx.coarse, g, gsize, cx.stride, size, size, size >= 256 ? 4 : 2, cloth_coarse, &cx, jobs);
    char_paint(&p, jobs, out);
    paint_coarse_free(&cx.coarse);
}

/* ---- hair ---- */

typedef struct HairCtx2 {
    const CharRest *bd;
    const CharTexel *g;
    uint32_t gsize, stride, size;
    int style, facial;
    uint32_t seed;
    HairVol vol;
} HairCtx2;

/* Strands along `dir` (unit, on the surface with normal n) at p, painted
 * in value groups: broad locks of one tone each (the painterly look), a
 * few clumps' edges within them, finer strokes only where a texel is
 * small enough to hold them; [0, 1]-ish value. */
static float strands(KlyVec3 p, KlyVec3 n, KlyVec3 dir, uint32_t seed, float tx) {
    KlyVec3 across = kly_v3_norm(kly_v3_cross(n, dir));
    float a = kly_v3_dot(p, across), l = kly_v3_dot(p, dir);
    float group = cm_noise3(kly_v3(a * 55.0f, l * 9.0f, 0.5f), seed ^ 0x5u);
    float clump = cm_noise3(kly_v3(a * 160.0f, l * 18.0f, 0.5f), seed);
    float fine = cm_noise3(kly_v3(a * 520.0f, l * 45.0f, 1.5f), seed ^ 0x77u) * cm_smoothstep(0.003f, 0.0012f, tx);
    float g2 = cm_clamp(group * 2.2f, -1.0f, 1.0f), c2 = cm_clamp(clump * 1.8f, -1.0f, 1.0f); /* edges, painted */
    return 0.70f + 0.16f * g2 + 0.20f * c2 + 0.14f * fine;
}

/* Coils seen end on (the scalp's under-layer of curly and coily hair): a
 * coil per cell, turns as rings shaded front to back, the cells' gaps
 * dark; defined coils larger and cleaner, picked-out ones finer and
 * fuzzier. */
static float coils_end_on(const HairCtx2 *hc, KlyVec3 p, float tx, float scale) {
    const HairVol *v = &hc->vol;
    uint32_t ch;
    float d = cm_cells3(kly_v3_scale(p, scale), hc->seed ^ 0xc0u, &ch);
    float turns = cm_lerp(2.2f, 1.4f, v->coil);
    float ring = cm_cos(d * 2.0f * KLY_PI * turns + cm_hash_f(ch) * 6.0f);
    float val = 0.82f + 0.09f * ring * cm_smoothstep(0.0025f, 0.001f, tx) - cm_lerp(0.06f, 0.14f, v->coil) * cm_smoothstep(0.45f, 0.75f, d);
    val += (0.04f + 0.06f * (1.0f - v->coil)) * cm_noise3(kly_v3_scale(p, 300.0f), hc->seed ^ 0xc1u);
    return val;
}

/* The tubes' and knots' strip (u round and back, v root to tip; knots a disk). */
static float strip_paint(const HairCtx2 *hc, float s, float t) {
    float val;
    switch (hc->style) {
    case KLY_CHAR_HAIR_BUN:
    case KLY_CHAR_HAIR_BANTU_KNOTS: {
        /* a coil: strands winding round its middle */
        float dx = s * 2.0f - 1.0f, dy = t * 2.0f - 1.0f, rr = sqrtf(dx * dx + dy * dy), an = cm_atan2(dy, dx);
        float sw = cm_sin(an * (hc->style == KLY_CHAR_HAIR_BUN ? 3.0f : 2.0f) + rr * 18.0f);
        val = 0.82f + 0.1f * sw + 0.06f * cm_noise3(kly_v3(an * 20.0f, rr * 3.0f, 0.2f), hc->seed ^ 0xb0u);
        break;
    }
    case KLY_CHAR_HAIR_PUFFS: {
        /* coils end on, over the puff: clumps of uneven size (the cells'
         * places warped), soft gaps, broad value groups over them, so no
         * regular scales show */
        uint32_t ch;
        KlyVec3 q = kly_v3(s * 30.0f, t * 30.0f, 0.5f);
        q = kly_v3_add(q, kly_v3(1.2f * cm_noise3(kly_v3_scale(q, 0.35f), hc->seed ^ 0xb7u),
                                 1.2f * cm_noise3(kly_v3_scale(q, 0.35f), hc->seed ^ 0xb8u), 0.0f));
        float d = cm_cells3(q, hc->seed ^ 0xb4u, &ch);
        float ring = cm_cos(d * 2.0f * KLY_PI * 1.4f + cm_hash_f(ch) * 6.0f);
        float group = cm_noise3(kly_v3(s * 6.0f, t * 6.0f, 2.5f), hc->seed ^ 0xb9u);
        val = 0.8f + 0.10f * ring - 0.10f * cm_smoothstep(0.5f, 0.85f, d) + 0.08f * group + 0.05f * (cm_hash_f(ch) - 0.5f);
        break;
    }
    case KLY_CHAR_HAIR_BRAIDS:
    case KLY_CHAR_HAIR_BOX_BRAIDS:
    case KLY_CHAR_HAIR_CORNROWS: {
        /* plaits: chevrons down the braid, a crease between them */
        float ch = (t * (hc->style == KLY_CHAR_HAIR_BRAIDS ? 26.0f : 60.0f) + fabsf(s - 0.5f) * 3.0f);
        float f = ch - floorf(ch);
        val = 0.66f + 0.32f * cm_smoothstep(0.0f, 0.45f, f) * cm_smoothstep(1.0f, 0.55f, f);
        val += 0.05f * cm_noise3(kly_v3(s * 60.0f, t * 200.0f, 0.4f), hc->seed ^ 0xb1u);
        break;
    }
    case KLY_CHAR_HAIR_TWISTS: {
        /* two strands twisted round each other: diagonal plies */
        float ch = t * 40.0f + s * 2.0f;
        float f = ch - floorf(ch);
        val = 0.68f + 0.30f * cm_sin(f * KLY_PI);
        val += 0.05f * cm_noise3(kly_v3(s * 50.0f, t * 160.0f, 0.6f), hc->seed ^ 0xb5u);
        break;
    }
    default:
        /* locs and other tubes: coarse strands along them, lumps, a fuzz */
        val = 0.8f + 0.1f * cm_noise3(kly_v3(s * 40.0f, t * 8.0f, 0.1f), hc->seed ^ 0xb2u) +
              0.08f * cm_noise3(kly_v3(s * 9.0f, t * 30.0f, 0.9f), hc->seed ^ 0xb3u) +
              0.05f * cm_noise3(kly_v3(s * 160.0f, t * 220.0f, 0.3f), hc->seed ^ 0xb6u);
        break;
    }
    return val * (0.9f + 0.12f * t); /* lighter towards the tips */
}

/* Distance to the border between two cells of jittered points (the
 * second nearest point's distance less the nearest's), cell size 1. */
static float cells_edge(KlyVec3 q, uint32_t seed) {
    int ix = (int)floorf(q.x), iy = (int)floorf(q.y), iz = (int)floorf(q.z);
    float f1 = 1e9f, f2 = 1e9f;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                uint32_t h = cm_hash3(ix + dx, iy + dy, iz + dz, seed);
                KlyVec3 f = kly_v3((float)(ix + dx) + 0.15f + 0.7f * cm_hash_f(h), (float)(iy + dy) + 0.15f + 0.7f * cm_hash_f(cm_hash_u32(h + 1)),
                                   (float)(iz + dz) + 0.15f + 0.7f * cm_hash_f(cm_hash_u32(h + 2)));
                float d = kly_v3_dist(q, f);
                if (d < f1) f2 = f1, f1 = d;
                else if (d < f2) f2 = d;
            }
    return f2 - f1;
}

/* The scalp's parting lines (cornrows, box braids, knots): bare skin
 * between the sections; 0 on a parting, 1 elsewhere. */
static float partings(const HairCtx2 *hc, KlyVec3 p) {
    const HairVol *v = &hc->vol;
    KlyVec3 c = v->hc;
    switch (hc->style) {
    case KLY_CHAR_HAIR_CORNROWS: {
        int rows = 7 + (int)(4.0f * (1.0f - v->clump));
        float gap = 0.105f / (float)rows;
        float fan = 1.0f + 0.25f * cm_saturate((c.z - p.z) / 0.09f);
        float x = (p.x - c.x) / fan / gap + 0.5f * (float)(rows - 1);
        float f = x - floorf(x);
        float d = fabsf(f - 0.5f) * gap; /* metres from the middle between two rows */
        /* the under-layer only under the rows (their roots); clean scalp
         * between them */
        float r = 0.0042f + 0.0028f * v->clump;
        return cm_smoothstep(0.5f * gap - 1.1f * r, 0.5f * gap - 0.6f * r, d);
    }
    case KLY_CHAR_HAIR_BOX_BRAIDS:
    case KLY_CHAR_HAIR_BANTU_KNOTS:
    case KLY_CHAR_HAIR_TWISTS:
    case KLY_CHAR_HAIR_LOCS: {
        /* sections: the cells' borders (larger for knots) */
        float sc = hc->style == KLY_CHAR_HAIR_BANTU_KNOTS ? 16.0f : 38.0f / (0.8f + 0.4f * v->clump);
        float edge = cells_edge(kly_v3_scale(p, sc), hc->seed ^ 0xd0u);
        /* a thin line of scalp between sections (knots' sections show more) */
        float line = hc->style == KLY_CHAR_HAIR_BANTU_KNOTS ? cm_smoothstep(0.03f, 0.16f, edge) : cm_smoothstep(0.02f, 0.09f, edge);
        return hc->style == KLY_CHAR_HAIR_LOCS ? 0.6f + 0.4f * line : line;
    }
    default: return 1.0f;
    }
}

static bool hair_paint(const void *ctxp, uint32_t x, uint32_t y, PaintTexel *o) {
    const HairCtx2 *hc = ctxp;
    const CharRest *bd = hc->bd;
    float u = ((float)x + 0.5f) / (float)hc->size, v = ((float)y + 0.5f) / (float)hc->size;
    const float *r = CHAR_UV_STRANDS;
    o->a = 1.0f;
    if (u >= r[0] - 0.004f && u <= r[2] + 0.004f && v >= r[1] - 0.004f && v <= r[3] + 0.004f) {
        float s = cm_saturate((u - r[0]) / (r[2] - r[0])), t = cm_saturate((v - r[1]) / (r[3] - r[1]));
        float val = strip_paint(hc, s, t);
        o->col = kly_v3(val, val * 0.99f, val * 0.97f);
        return true;
    }
    uint32_t gx = x * hc->stride, gy = y * hc->stride;
    const CharTexel *t = &hc->g[(size_t)gy * hc->gsize + gx];
    if (!t->set || (t->part != G_HEAD && t->part != G_NECK) || (t->flags & FL_ANALYTIC)) return false;
    float tx = paint_texel_size(hc->g, hc->gsize, gx, gy) * (float)hc->stride;
    KlyVec3 p = t->p, ctr = bd->land[L_HEAD_CENTER];
    KlyVec3 n = kly_v3_norm(kly_v3_sub(p, ctr));
    bool face = p.y < bd->land[L_NOSE_TIP].y + 0.005f && p.z > bd->land[L_EAR_L].z;
    /* facial hair where it grows (its density feathered at its edges),
     * the scalp's under-layer above the hairline (feathered there) */
    float beard = -1.0f;
    if (hc->facial != KLY_CHAR_FACIAL_NONE && hc->facial != KLY_CHAR_FACIAL_STUBBLE && (face || t->part == G_NECK))
        beard = char_beard_field(bd, p, hc->facial, t->part == G_NECK);
    bool scalp = t->part == G_HEAD && !face && p.y > hair_vol_hairline(&hc->vol, p) - 0.02f;
    if (beard < -0.004f && !scalp) return false;
    KlyVec3 dir;
    float val, alpha;
    if (beard >= -0.004f) {
        /* facial hair grows down and a little out */
        dir = kly_v3(0, -1, 0.2f);
        dir = kly_v3_sub(dir, kly_v3_scale(n, kly_v3_dot(dir, n)));
        dir = kly_v3_len2(dir) > 1e-10f ? kly_v3_norm(dir) : cm_perp(n);
        val = strands(p, n, dir, hc->seed ^ 0xc3u, tx) * 0.96f; /* the under-layer: a little deeper than its locks */
        KlyVec3 across = kly_v3_norm(kly_v3_cross(n, dir));
        /* a broad, soft edge (fine noise aliased into a dotted one) */
        float sn = cm_noise3(kly_v3(kly_v3_dot(p, across) * 150.0f, kly_v3_dot(p, dir) * 25.0f, 3.5f), hc->seed ^ 0xc4u);
        /* (its edge a few millimetres inside where it grows: the sculpted
         * mass over it feathers the edge, and this under-layer never shows
         * past its thinning border as a flat painted band) */
        alpha = cm_smoothstep(0.0f, 1.0f, (beard - 0.004f) / 0.006f + 0.45f + 0.3f * sn);
    } else {
        dir = hair_vol_growth(&hc->vol, p, n);
        int st = hc->style;
        if (st == KLY_CHAR_HAIR_COILY || st == KLY_CHAR_HAIR_PUFFS) val = coils_end_on(hc, p, tx, cm_lerp(230.0f, 150.0f, hc->vol.clump));
        else if (st == KLY_CHAR_HAIR_CURLY) val = coils_end_on(hc, p, tx, cm_lerp(150.0f, 100.0f, hc->vol.clump));
        else val = strands(p, n, dir, hc->seed ^ 0xc2u, tx);
        /* the under-layer is the volume's deepest: a value darker than
         * the locks over it (depth into the volume, after deep opacity
         * maps' darkening with depth) */
        val *= 0.95f;
        alpha = hair_vol_density(&hc->vol, p, dir);
        /* parted sections: the scalp shows between them */
        alpha *= partings(hc, p);
        /* laid edges on textured hair: the baby hairs brushed into waves
         * along the front of the hairline, painted (a few broad swoops,
         * the forehead's texels being a millimetre or so) */
        bool textured = st == KLY_CHAR_HAIR_COILY || st == KLY_CHAR_HAIR_PUFFS || st == KLY_CHAR_HAIR_CORNROWS ||
                        st == KLY_CHAR_HAIR_BOX_BRAIDS || st == KLY_CHAR_HAIR_TWISTS || st == KLY_CHAR_HAIR_LOCS ||
                        st == KLY_CHAR_HAIR_BANTU_KNOTS || st == KLY_CHAR_HAIR_CURLY;
        float e = p.y - hair_vol_hairline(&hc->vol, p);
        if (textured && e > -0.009f && e < 0.003f && p.z > ctr.z) {
            float along = cm_atan2(p.x - ctr.x, p.z - ctr.z) * 0.09f;
            float wave = 0.0024f * cm_sin(along / 0.014f * 6.2831853f) * cm_smoothstep(0.0f, 0.02f, fabsf(along));
            float f = (e - wave) / 0.0024f, fr = f - floorf(f);
            float stroke = cm_smoothstep(0.42f, 0.18f, fabsf(fr - 0.5f));
            float band = cm_smoothstep(-0.008f, -0.005f, e) * cm_smoothstep(0.003f, 0.0f, e);
            float edge = stroke * band * (0.7f + 0.3f * cm_noise3(kly_v3_scale(p, 400.0f), hc->seed ^ 0xe1u));
            if (edge > alpha) alpha = edge, val *= 0.92f;
        }
    }
    o->col = kly_v3(val, val * 0.99f, val * 0.97f);
    o->a = alpha;
    return true;
}

void hair_colorize(uint8_t *px, size_t texels, KlyVec3 hair_srgb) {
    KlyVec3 lab = kly_char_srgb_to_lab(hair_srgb);
    float L0 = lab.x, dark = cm_saturate((60.0f - L0) / 50.0f);
    float k = 20.0f + 16.0f * dark; /* L* per unit of relative strand value */
    uint8_t lut[256][3];
    for (int i = 0; i < 256; ++i) {
        /* the painted value (linear, about 0.82 on average) relative to the mean */
        float v = char_srgb_to_linear3(kly_v3((float)i / 255.0f, 0, 0)).x;
        float rel = cm_clamp(v / 0.82f - 1.0f, -1.0f, 0.6f);
        KlyVec3 o = kly_v3(cm_clamp(L0 + k * rel, 1.0f, 96.0f), lab.y + 3.0f * rel, lab.z + (5.0f + 5.0f * dark) * rel);
        /* the deepest values keep a little of the hair's chroma, not grey */
        KlyVec3 s = kly_char_lab_to_srgb(o);
        for (int c = 0; c < 3; ++c) lut[i][c] = (uint8_t)(cm_saturate((&s.x)[c]) * 255.0f + 0.5f);
    }
    for (size_t t = 0; t < texels; ++t) {
        uint8_t *p = px + 4 * t;
        /* the red channel carries the value; the others' tint (warmer tips) as offsets */
        int r = p[0], g = p[1], bl = p[2];
        const uint8_t *q = lut[r];
        int dg = g - r, db = bl - r;
        int og = q[1] + dg, ob = q[2] + db;
        p[0] = q[0];
        p[1] = (uint8_t)(og < 0 ? 0 : og > 255 ? 255 : og);
        p[2] = (uint8_t)(ob < 0 ? 0 : ob > 255 ? 255 : ob);
    }
}

void hair_atlas_texture(const CharBase *b, const CharTexel *g, uint32_t gsize, uint32_t size, const KlyCharacter *c,
                        KlyJobSystem *jobs, CharMaps *out) {
    HairCtx2 hc = { &b->rest0, g, gsize, gsize / size, size, c->hair.style, c->hair.facial, 0x4a1du, { 0 } };
    hair_vol_init(&hc.vol, &b->rest0, b->field0, &c->hair);
    CharPainter p = { .w = size, .h = size, .fn = hair_paint, .ctx = &hc, .background = kly_v3(0.8f, 0.8f, 0.8f),
                      .rough_default = 0.5f, .g = g, .gsize = gsize, .stride = hc.stride, .rough_max = 1.0f, .dilate = 3,
                      .alpha = true };
    char_paint(&p, jobs, out);
}
