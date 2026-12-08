/* Random characters (kly_char_randomize).
 *
 * Every value has its own random stream (seed + the value's id), so what
 * one value draws never depends on another: presentation is drawn like
 * any other parameter and nothing else is conditioned on it (no outfit,
 * hair, chest form or proportion follows from it). Gated values are drawn
 * only when available (anatomy on adult bodies, detail with nudity
 * allowed), ages stay inside the gated range, and the character's own
 * permission (nudity) and limb differences are never changed. */
#include "character_internal.h"
#include "kly/rng.h"

static KlyRng stream(uint64_t seed, const char *id) { return kly_rng_stream_from(seed, id); }

/* Triangular on [lo, hi] with its mode at m: varied but rarely extreme. */
static float tri(KlyRng *r, float lo, float hi, float m) {
    float u = kly_rng_f32(r);
    float f = (m - lo) / (hi - lo);
    return u < f ? lo + sqrtf(u * (hi - lo) * (m - lo)) : hi - sqrtf((1.0f - u) * (hi - lo) * (hi - m));
}

static float uni(KlyRng *r, float lo, float hi) { return lo + (hi - lo) * kly_rng_f32(r); }
static bool chance(KlyRng *r, float p) { return kly_rng_f32(r) < p; }

static KlyVec3 pick_color(KlyRng *r, const KlyVec3 *pal, uint32_t n) { return pal[kly_rng_below(r, n)]; }

static const KlyVec3 g_cloth[] = {
    { 0.85f, 0.55f, 0.15f }, { 0.15f, 0.20f, 0.35f }, { 0.30f, 0.55f, 0.45f }, { 0.45f, 0.18f, 0.35f },
    { 0.55f, 0.15f, 0.12f }, { 0.35f, 0.32f, 0.25f }, { 0.95f, 0.85f, 0.30f }, { 0.10f, 0.10f, 0.12f },
    { 0.90f, 0.90f, 0.88f }, { 0.22f, 0.45f, 0.62f }, { 0.60f, 0.40f, 0.70f }, { 0.40f, 0.50f, 0.20f },
};
static const KlyVec3 g_iris[] = {
    { 0.30f, 0.18f, 0.08f }, { 0.20f, 0.12f, 0.06f }, { 0.45f, 0.30f, 0.12f }, { 0.25f, 0.42f, 0.60f },
    { 0.35f, 0.50f, 0.35f }, { 0.48f, 0.45f, 0.30f }, { 0.40f, 0.45f, 0.50f },
};
static const KlyVec3 g_dye[] = {
    { 0.25f, 0.55f, 0.85f }, { 0.85f, 0.25f, 0.55f }, { 0.55f, 0.30f, 0.80f }, { 0.20f, 0.70f, 0.45f },
    { 0.90f, 0.45f, 0.15f }, { 0.95f, 0.95f, 0.95f },
};
static const KlyVec3 g_frames[] = { { 0.10f, 0.10f, 0.10f }, { 0.75f, 0.55f, 0.20f }, { 0.55f, 0.55f, 0.58f }, { 0.45f, 0.20f, 0.15f } };

void kly_char_randomize(KlyCharacter *c, const KlyCharGates *g_in, uint64_t seed, uint32_t groups) {
    KlyCharGates g = g_in ? *g_in : kly_char_gates_default();
    if (!groups) groups = KLY_CHAR_RANDOM_ALL;
#define IN_(grp) (groups & (1u << KLY_CHAR_GROUP_##grp))
    KlyRng r;
    /* continuous parameters, each from its own stream */
    for (uint32_t i = 0; i < kly_char_param_count(); ++i) {
        const KlyCharParamInfo *in = kly_char_param_info(i);
        if (!(groups & (1u << in->group)) || (in->flags & KLY_CHAR_PARAM_RETIRED)) continue;
        if (in->group == KLY_CHAR_GROUP_CHEST || in->group == KLY_CHAR_GROUP_GENITALS) continue; /* below, gated */
        float lo, hi;
        kly_char_param_range(i, &g, &lo, &hi);
        r = stream(seed, in->id);
        float v;
        if (in->flags & KLY_CHAR_PARAM_AGE) {
            /* adults unless the project enables younger ages; then mostly adults still */
            float alo = g.young_ages && chance(&r, 0.15f) ? lo : KLY_CHAR_ADULT_AGE;
            v = tri(&r, alo, hi, alo > KLY_CHAR_ADULT_AGE - 1 ? 30.0f : 12.0f);
        } else if (!strcmp(in->id, "presentation")) {
            v = uni(&r, lo, hi); /* the whole spectrum */
        } else if (in->group == KLY_CHAR_GROUP_SKIN_FEATURES) {
            bool common = !strcmp(in->id, "blush") || !strcmp(in->id, "freckles");
            v = chance(&r, common ? 0.45f : 0.12f) ? uni(&r, 0.1f, common ? 0.8f : 0.6f) : 0.0f;
        } else if (in->group == KLY_CHAR_GROUP_BODY_HAIR) {
            v = chance(&r, 0.5f) ? uni(&r, 0.0f, 0.7f) : 0.0f; /* for every body */
        } else if (!strcmp(in->id, "tone") || !strcmp(in->id, "undertone_strength")) {
            v = uni(&r, lo, hi); /* the full range of skin tones, evenly */
        } else if (!strcmp(in->id, "hair_gray")) {
            v = cm_saturate((c->shape.age - 35.0f) / 45.0f) * uni(&r, 0.0f, 1.0f);
        } else if (!strcmp(in->id, "hair_redness")) {
            v = tri(&r, lo, hi, 0.1f);
        } else {
            v = tri(&r, lo, hi, cm_clamp(in->def, lo, hi));
        }
        kly_char_set(c, i, v, &g);
    }
    /* chest form and detail: only where available, independent of the rest */
    if (IN_(CHEST) && kly_char_chest_allowed(c, &g)) {
        r = stream(seed, "chest");
        c->anatomy.chest_size = chance(&r, 0.5f) ? uni(&r, 0.0f, 1.0f) : 0.0f;
        c->anatomy.chest_shape = uni(&r, -1.0f, 1.0f);
    }
    if (IN_(GENITALS) && kly_char_nudity_allowed(c, &g)) {
        r = stream(seed, "genitals");
        c->anatomy.genitals = (int32_t)kly_rng_below(&r, KLY_CHAR_GENITALS_COUNT);
        c->anatomy.genital_variant = (int32_t)kly_rng_below(&r, 3);
        c->anatomy.genital_size = uni(&r, -1.0f, 1.0f);
    }
    if (IN_(SKIN)) {
        r = stream(seed, "undertone");
        c->skin.undertone = (int32_t)kly_rng_below(&r, KLY_CHAR_UNDERTONE_COUNT);
        r = stream(seed, "seed");
        c->seed = kly_rng_u64(&r);
    }
    if (IN_(EYES)) {
        r = stream(seed, "iris");
        c->eyes.iris = pick_color(&r, g_iris, KLY_ARRAY_COUNT(g_iris));
        c->eyes.heterochromia = chance(&r, 0.03f);
        c->eyes.iris_right = pick_color(&r, g_iris, KLY_ARRAY_COUNT(g_iris));
    }
    if (IN_(HAIR)) {
        r = stream(seed, "hair_style");
        c->hair.style = (int32_t)kly_rng_below(&r, KLY_CHAR_HAIR_COUNT);
        r = stream(seed, "facial_hair");
        c->hair.facial = chance(&r, 0.35f) ? (int32_t)(1 + kly_rng_below(&r, KLY_CHAR_FACIAL_COUNT - 1)) : KLY_CHAR_FACIAL_NONE;
        r = stream(seed, "dye");
        c->hair.dyed = chance(&r, 0.15f);
        c->hair.dye = pick_color(&r, g_dye, KLY_ARRAY_COUNT(g_dye));
    }
    if (IN_(ACCESSORIES)) {
        r = stream(seed, "glasses");
        c->accessories.glasses = chance(&r, 0.25f) ? (int32_t)(1 + kly_rng_below(&r, KLY_CHAR_GLASSES_COUNT - 1)) : 0;
        c->accessories.glasses_color = pick_color(&r, g_frames, KLY_ARRAY_COUNT(g_frames));
        r = stream(seed, "hearing_aids");
        c->accessories.hearing_aids = chance(&r, 0.08f) ? (int32_t)(1 + kly_rng_below(&r, KLY_CHAR_HEARING_COUNT - 1)) : 0;
    }
    if (IN_(CLOTHING)) {
        /* an outfit: a top, a bottom (skirts for anyone), usually shoes */
        r = stream(seed, "outfit");
        kly_vec_clear(&c->garments);
        static const int tops[] = { KLY_CHAR_GARMENT_TSHIRT, KLY_CHAR_GARMENT_LONGSLEEVE, KLY_CHAR_GARMENT_TOP };
        static const int bottoms[] = { KLY_CHAR_GARMENT_PANTS, KLY_CHAR_GARMENT_SHORTS, KLY_CHAR_GARMENT_SKIRT };
        kly_char_add_garment(c, (KlyCharGarmentKind)tops[kly_rng_below(&r, 3)], pick_color(&r, g_cloth, KLY_ARRAY_COUNT(g_cloth)));
        kly_char_add_garment(c, (KlyCharGarmentKind)bottoms[kly_rng_below(&r, 3)], pick_color(&r, g_cloth, KLY_ARRAY_COUNT(g_cloth)));
        if (chance(&r, 0.85f)) kly_char_add_garment(c, KLY_CHAR_GARMENT_SHOES, pick_color(&r, g_cloth, KLY_ARRAY_COUNT(g_cloth)));
        if (chance(&r, 0.15f)) kly_char_add_garment(c, KLY_CHAR_GARMENT_COAT, pick_color(&r, g_cloth, KLY_ARRAY_COUNT(g_cloth)));
    }
#undef IN_
    kly_char_sanitize(c, &g);
}
