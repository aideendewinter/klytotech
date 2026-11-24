/* Skin and hair colour.
 *
 * Skin: anchor colours in CIELAB spanning measured human skin (lightness
 * from about 74 down to 24, with the a* and b* of measured skin, whose chroma
 * peaks in the middle of the range: the individual typology angle runs
 * from about +60 degrees down to -65 degrees). The anchors are joined in
 * Oklab, a perceptually uniform space, and the tone parameter walks that
 * curve by arc length, so equal slider steps are equally visible from the
 * lightest to the deepest tone. Undertones shift hue and chroma in Oklab's
 * a/b plane: cool towards red-pink, warm towards gold, olive towards
 * green-yellow.
 *
 * Hair: absorption by eumelanin and pheomelanin with the spectral ratios
 * used in physically based hair shading, mapped to a stylized albedo. */
#include "character_internal.h"

/* ---- colour spaces ---- */

static float srgb_to_linear(float c) {
    c = cm_saturate(c);
    return c <= 0.04045f ? c / 12.92f : cm_pow((c + 0.055f) / 1.055f, 2.4f);
}
static float linear_to_srgb(float c) {
    c = cm_saturate(c);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * cm_pow(c, 1.0f / 2.4f) - 0.055f;
}

/* D65 white */
#define XN 0.95047f
#define YN 1.0f
#define ZN 1.08883f

static float lab_f(float t) { return t > 0.008856f ? cm_cbrt(t) : 7.787f * t + 16.0f / 116.0f; }
static float lab_finv(float t) { return t > 0.206893f ? t * t * t : (t - 16.0f / 116.0f) / 7.787f; }

static KlyVec3 lab_to_linear(KlyVec3 lab) {
    float fy = (lab.x + 16.0f) / 116.0f, fx = fy + lab.y / 500.0f, fz = fy - lab.z / 200.0f;
    float X = XN * lab_finv(fx), Y = YN * lab_finv(fy), Z = ZN * lab_finv(fz);
    return kly_v3(3.2404542f * X - 1.5371385f * Y - 0.4985314f * Z, -0.9692660f * X + 1.8760108f * Y + 0.0415560f * Z,
                  0.0556434f * X - 0.2040259f * Y + 1.0572252f * Z);
}

static KlyVec3 linear_to_lab(KlyVec3 c) {
    float X = 0.4124564f * c.x + 0.3575761f * c.y + 0.1804375f * c.z;
    float Y = 0.2126729f * c.x + 0.7151522f * c.y + 0.0721750f * c.z;
    float Z = 0.0193339f * c.x + 0.1191920f * c.y + 0.9503041f * c.z;
    float fx = lab_f(X / XN), fy = lab_f(Y / YN), fz = lab_f(Z / ZN);
    return kly_v3(116.0f * fy - 16.0f, 500.0f * (fx - fy), 200.0f * (fy - fz));
}

static KlyVec3 linear_to_oklab(KlyVec3 c) {
    float l = 0.4122214708f * c.x + 0.5363325363f * c.y + 0.0514459929f * c.z;
    float m = 0.2119034982f * c.x + 0.6806995451f * c.y + 0.1073969566f * c.z;
    float s = 0.0883024619f * c.x + 0.2817188376f * c.y + 0.6299787005f * c.z;
    l = cm_cbrt(l);
    m = cm_cbrt(m);
    s = cm_cbrt(s);
    return kly_v3(0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
                  1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
                  0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s);
}

static KlyVec3 oklab_to_linear(KlyVec3 o) {
    float l = o.x + 0.3963377774f * o.y + 0.2158037573f * o.z;
    float m = o.x - 0.1055613458f * o.y - 0.0638541728f * o.z;
    float s = o.x - 0.0894841775f * o.y - 1.2914855480f * o.z;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    return kly_v3(4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s,
                  -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s,
                  -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s);
}

KlyVec3 kly_char_lab_to_srgb(KlyVec3 lab) {
    KlyVec3 c = lab_to_linear(lab);
    return kly_v3(linear_to_srgb(c.x), linear_to_srgb(c.y), linear_to_srgb(c.z));
}

KlyVec3 kly_char_srgb_to_lab(KlyVec3 s) {
    return linear_to_lab(kly_v3(srgb_to_linear(s.x), srgb_to_linear(s.y), srgb_to_linear(s.z)));
}

/* ---- skin ---- */

/* Anchors from light to deep (CIELAB D65), neutral undertone. */
static const float g_skin_lab[][3] = {
    { 74.0f, 7.0f, 12.5f },  { 68.5f, 9.0f, 15.5f },  { 62.5f, 10.8f, 18.0f }, { 56.0f, 12.0f, 20.0f },
    { 48.5f, 12.6f, 20.8f }, { 41.0f, 12.2f, 19.0f }, { 33.0f, 10.8f, 15.5f }, { 24.0f, 8.6f, 11.0f },
};
#define SKIN_ANCHORS ((int)KLY_ARRAY_COUNT(g_skin_lab))

static KlyVec3 skin_oklab_neutral(float tone) {
    KlyVec3 ok[SKIN_ANCHORS];
    float seg[SKIN_ANCHORS], total = 0;
    for (int i = 0; i < SKIN_ANCHORS; ++i)
        ok[i] = linear_to_oklab(lab_to_linear(kly_v3(g_skin_lab[i][0], g_skin_lab[i][1], g_skin_lab[i][2])));
    for (int i = 0; i + 1 < SKIN_ANCHORS; ++i) {
        seg[i] = kly_v3_dist(ok[i], ok[i + 1]);
        total += seg[i];
    }
    float s = cm_saturate(tone) * total;
    for (int i = 0; i + 1 < SKIN_ANCHORS; ++i) {
        if (s <= seg[i] || i + 2 == SKIN_ANCHORS) return kly_v3_lerp(ok[i], ok[i + 1], cm_saturate(s / seg[i]));
        s -= seg[i];
    }
    return ok[SKIN_ANCHORS - 1];
}

static KlyVec3 skin_oklab(float tone, KlyCharUndertone u, float strength) {
    KlyVec3 o = skin_oklab_neutral(tone);
    float da = 0, db = 0;
    switch (u) {
    case KLY_CHAR_UNDERTONE_COOL: da = 0.014f, db = -0.012f; break;
    case KLY_CHAR_UNDERTONE_WARM: da = 0.003f, db = 0.016f; break;
    case KLY_CHAR_UNDERTONE_OLIVE: da = -0.012f, db = 0.010f; break;
    default: break;
    }
    /* scaled with lightness so deep tones are not over-saturated */
    float k = cm_saturate(strength) * (0.55f + 0.6f * o.x);
    o.y += da * k;
    o.z += db * k;
    return o;
}

KlyVec3 kly_char_skin_lab(float tone, KlyCharUndertone undertone, float strength) {
    return linear_to_lab(oklab_to_linear(skin_oklab(tone, undertone, strength)));
}

KlyVec3 kly_char_skin_srgb(float tone, KlyCharUndertone undertone, float strength) {
    KlyVec3 c = oklab_to_linear(skin_oklab(tone, undertone, strength));
    return kly_v3(linear_to_srgb(c.x), linear_to_srgb(c.y), linear_to_srgb(c.z));
}

/* ---- hair ---- */

KlyVec3 kly_char_hair_srgb(const KlyCharHair *h) {
    if (h->dyed) return kly_v3(cm_saturate(h->dye.x), cm_saturate(h->dye.y), cm_saturate(h->dye.z));
    float mel = cm_saturate(h->melanin), red = cm_saturate(h->redness);
    float eu = 6.5f * mel * mel, ph = 3.5f * red * (0.25f + mel);
    static const float s_eu[3] = { 0.419f, 0.697f, 1.37f }, s_ph[3] = { 0.187f, 0.4f, 1.05f };
    float lin[3];
    for (int k = 0; k < 3; ++k) lin[k] = 0.85f * cm_exp(-(eu * s_eu[k] + ph * s_ph[k]));
    float gray = cm_saturate(h->gray), white = 0.72f;
    for (int k = 0; k < 3; ++k) lin[k] = cm_lerp(lin[k], white * (k == 2 ? 0.97f : 1.0f), gray);
    return kly_v3(linear_to_srgb(lin[0]), linear_to_srgb(lin[1]), linear_to_srgb(lin[2]));
}

/* Shared with the texture baker. */
KlyVec3 char_srgb_to_linear3(KlyVec3 s);
KlyVec3 char_linear_to_srgb3(KlyVec3 c);
KlyVec3 char_srgb_to_linear3(KlyVec3 s) { return kly_v3(srgb_to_linear(s.x), srgb_to_linear(s.y), srgb_to_linear(s.z)); }
KlyVec3 char_linear_to_srgb3(KlyVec3 c) { return kly_v3(linear_to_srgb(c.x), linear_to_srgb(c.y), linear_to_srgb(c.z)); }
