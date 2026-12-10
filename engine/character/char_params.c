/* Character parameters: metadata tables for UIs, constant defaults, gating
 * and sanitising, and reflection registration of KlyCharacter.
 *
 * Every table comes from the X-macro lists in character.h, so a parameter
 * added there gets a reflected field, metadata and a default at once.
 * Defaults are compile-time constants: nothing is derived from
 * presentation (tests check that). */
#include "character_internal.h"
#include "kly/log.h"
#include "kly/settings.h"

#include <math.h>
#include <stdio.h>

KlyTypeId KlyCharacter__kly_type;

/* ---- continuous parameters ---- */

#define P_GROUP_(g) KLY_CHAR_GROUP_##g
#define P_SHAPE_(f, label, g, lo, hi, def, fl, lmin, lmax)                                                 \
    { #f, label, lmin, lmax, "shape." #f, P_GROUP_(g), (float)(lo), (float)(hi), (float)(def), (fl),          \
      (uint32_t)(offsetof(KlyCharacter, shape) + offsetof(KlyCharShape, f)) },
#define P_ANAT_(f, label, g, lo, hi, def, fl, lmin, lmax)                                                  \
    { #f, label, lmin, lmax, "anatomy." #f, P_GROUP_(g), (float)(lo), (float)(hi), (float)(def), (fl),        \
      (uint32_t)(offsetof(KlyCharacter, anatomy) + offsetof(KlyCharAnatomy, f)) },
#define P_SKIN_(f, label, g, lo, hi, def, fl, lmin, lmax)                                                  \
    { #f, label, lmin, lmax, "skin." #f, P_GROUP_(g), (float)(lo), (float)(hi), (float)(def), (fl),           \
      (uint32_t)(offsetof(KlyCharacter, skin) + offsetof(KlyCharSkin, f)) },
#define P_HAIR_(f, label, g, lo, hi, def, fl, lmin, lmax)                                                  \
    { "hair_" #f, label, lmin, lmax, "hair." #f, P_GROUP_(g), (float)(lo), (float)(hi), (float)(def), (fl),   \
      (uint32_t)(offsetof(KlyCharacter, hair) + offsetof(KlyCharHair, f)) },

#define P_EYES_(f, label, g, lo, hi, def, fl, lmin, lmax)                                                  \
    { "eye_" #f, label, lmin, lmax, "eyes." #f, P_GROUP_(g), (float)(lo), (float)(hi), (float)(def), (fl),     \
      (uint32_t)(offsetof(KlyCharacter, eyes) + offsetof(KlyCharEyes, f)) },

static const KlyCharParamInfo g_params[] = {
    KLY_CHAR_SHAPE_PARAMS(P_SHAPE_) KLY_CHAR_ANATOMY_PARAMS(P_ANAT_) KLY_CHAR_SKIN_PARAMS(P_SKIN_)
        KLY_CHAR_HAIR_PARAMS(P_HAIR_) KLY_CHAR_EYE_PARAMS(P_EYES_)
};
#define PARAM_COUNT ((uint32_t)KLY_ARRAY_COUNT(g_params))

uint32_t kly_char_param_count(void) { return PARAM_COUNT; }
const KlyCharParamInfo *kly_char_param_info(uint32_t index) { return index < PARAM_COUNT ? &g_params[index] : NULL; }

int32_t kly_char_param_find(const char *id) {
    if (!id) return -1;
    for (uint32_t i = 0; i < PARAM_COUNT; ++i)
        if (strcmp(g_params[i].id, id) == 0) return (int32_t)i;
    return -1;
}

/* Shape parameter vector index -> metadata (SP_* follow g_params order). */
const char *char_shape_param_id(int sp) { return sp >= 0 && sp < SP_COUNT ? g_params[sp].id : "?"; }
float char_shape_param_default(int sp) { return g_params[sp].def; }
void char_shape_param_range(int sp, float *lo, float *hi) {
    *lo = g_params[sp].min;
    *hi = g_params[sp].max;
    if (g_params[sp].flags & KLY_CHAR_PARAM_AGE) *lo = KLY_CHAR_MIN_AGE;
}

static const char *const g_group_labels[KLY_CHAR_GROUP_COUNT] = {
    "Body", "Proportions", "Fat distribution", "Face", "Eyes", "Brows", "Nose", "Mouth", "Ears", "Jaw and chin",
    "Cheeks", "Chest", "Genitals", "Skin", "Skin features", "Body hair", "Hair", "Limbs", "Accessories",
    "Clothing", "Rendering",
};
const char *kly_char_group_label(KlyCharGroup g) { return (unsigned)g < KLY_CHAR_GROUP_COUNT ? g_group_labels[g] : "?"; }

static float *param_ptr(KlyCharacter *c, uint32_t i) { return (float *)(void *)((char *)c + g_params[i].offset); }
static const float *param_cptr(const KlyCharacter *c, uint32_t i) {
    return (const float *)(const void *)((const char *)c + g_params[i].offset);
}

float kly_char_get(const KlyCharacter *c, uint32_t index) { return index < PARAM_COUNT ? *param_cptr(c, index) : 0.0f; }

void kly_char_param_range(uint32_t index, const KlyCharGates *g, float *min, float *max) {
    if (index >= PARAM_COUNT) {
        *min = *max = 0;
        return;
    }
    *min = g_params[index].min;
    *max = g_params[index].max;
    if ((g_params[index].flags & KLY_CHAR_PARAM_AGE) && g && g->young_ages) *min = KLY_CHAR_MIN_AGE;
}

/* ---- gates ---- */

KlyCharGates kly_char_gates_default(void) {
    KlyCharGates g = { 0 };
    g.cover = KLY_CHAR_COVER_SMOOTH;
    return g;
}

bool kly_char_is_adult(const KlyCharacter *c) { return c->shape.age >= KLY_CHAR_ADULT_AGE; }

bool kly_char_nudity_allowed(const KlyCharacter *c, const KlyCharGates *g) {
    return g && kly_char_is_adult(c) && g->project_nudity && g->player_nudity && c->nudity;
}

bool kly_char_chest_allowed(const KlyCharacter *c, const KlyCharGates *g) {
    if (!kly_char_is_adult(c)) return false;
    if (g && g->chest_form_needs_nudity) return kly_char_nudity_allowed(c, g);
    return true;
}

static bool flags_available(const KlyCharacter *c, uint32_t flags, KlyCharGroup group, const KlyCharGates *g) {
    if ((flags & KLY_CHAR_PARAM_ADULT_ONLY) && !kly_char_is_adult(c)) return false;
    if ((flags & KLY_CHAR_PARAM_NUDITY) && !kly_char_nudity_allowed(c, g)) return false;
    if (group == KLY_CHAR_GROUP_CHEST && !kly_char_chest_allowed(c, g)) return false;
    return true;
}

bool kly_char_param_available(const KlyCharacter *c, uint32_t index, const KlyCharGates *g) {
    if (index >= PARAM_COUNT || (g_params[index].flags & KLY_CHAR_PARAM_RETIRED)) return false;
    return flags_available(c, g_params[index].flags, g_params[index].group, g);
}

/* Anatomy is never stored on a body below the adult age. */
static uint32_t clear_anatomy(KlyCharacter *c) {
    KlyCharAnatomy *a = &c->anatomy;
    uint32_t changed = a->chest_size != 0 || a->chest_shape != 0 || a->genital_size != 0 || a->genitals != 0 ||
                       a->genital_variant != 0;
    memset(a, 0, sizeof *a);
    return changed;
}

bool kly_char_set(KlyCharacter *c, uint32_t index, float value, const KlyCharGates *g) {
    if (index >= PARAM_COUNT || !isfinite(value)) return false;
    if (!kly_char_param_available(c, index, g)) return false;
    float lo, hi;
    kly_char_param_range(index, g, &lo, &hi);
    *param_ptr(c, index) = cm_clamp(value, lo, hi);
    if ((g_params[index].flags & KLY_CHAR_PARAM_AGE) && !kly_char_is_adult(c)) clear_anatomy(c);
    return true;
}

/* ---- choices ---- */

static const KlyCharChoiceOption o_undertone[] = {
    { "cool", "Cool" }, { "neutral", "Neutral" }, { "warm", "Warm" }, { "olive", "Olive" } };
static const KlyCharChoiceOption o_genitals[] = { { "none", "None" }, { "vulva", "Vulva" }, { "penis", "Penis" } };
static const KlyCharChoiceOption o_variant[] = { { "a", "Form 1" }, { "b", "Form 2" }, { "c", "Form 3" } };
static const KlyCharChoiceOption o_hair[] = {
    { "bald", "Bald" }, { "buzz", "Buzz cut" }, { "short", "Short" }, { "long", "Long" }, { "curly", "Curly" },
    { "coily", "Coily" }, { "braids", "Braids" }, { "locs", "Locs" }, { "ponytail", "Ponytail" }, { "bun", "Bun" },
    { "box_braids", "Box braids" }, { "cornrows", "Cornrows" }, { "twists", "Twists" }, { "bantu_knots", "Bantu knots" },
    { "puffs", "Afro puffs" } };
static const KlyCharChoiceOption o_facial[] = {
    { "none", "None" }, { "stubble", "Stubble" }, { "mustache", "Mustache" }, { "goatee", "Goatee" },
    { "short_beard", "Short beard" }, { "full_beard", "Full beard" } };
static const KlyCharChoiceOption o_arm[] = {
    { "full", "Full" }, { "distal", "Ends at the wrist" }, { "middle", "Ends at the elbow" },
    { "root", "Ends at the shoulder" } };
static const KlyCharChoiceOption o_leg[] = {
    { "full", "Full" }, { "distal", "Ends at the ankle" }, { "middle", "Ends at the knee" },
    { "root", "Ends at the hip" } };
static const KlyCharChoiceOption o_glasses[] = { { "none", "None" }, { "round", "Round" }, { "rect", "Rectangular" } };
static const KlyCharChoiceOption o_hearing[] = {
    { "none", "None" }, { "left", "Left ear" }, { "right", "Right ear" }, { "both", "Both ears" } };
static const KlyCharChoiceOption o_shading[] = { { "soft", "Soft" }, { "toon", "Toon" } };

#define C_OFF_(member) ((uint32_t)offsetof(KlyCharacter, member))
#define C_LIMB_OFF_(i) ((uint32_t)(offsetof(KlyCharacter, limbs) + (i) * sizeof(KlyCharLimb) + offsetof(KlyCharLimb, cut)))
#define C_OPTS_(o) o, (uint32_t)KLY_ARRAY_COUNT(o)

static const KlyCharChoiceInfo g_choices[] = {
    { "undertone", "Undertone", "skin.undertone", KLY_CHAR_GROUP_SKIN, KLY_CHAR_PARAM_MATERIAL, C_OPTS_(o_undertone),
      KLY_CHAR_UNDERTONE_NEUTRAL, C_OFF_(skin.undertone) },
    { "genitals", "Genitals", "anatomy.genitals", KLY_CHAR_GROUP_GENITALS,
      KLY_CHAR_PARAM_ADULT_ONLY | KLY_CHAR_PARAM_NUDITY, C_OPTS_(o_genitals), KLY_CHAR_GENITALS_NONE,
      C_OFF_(anatomy.genitals) },
    { "genital_variant", "Form", "anatomy.genital_variant", KLY_CHAR_GROUP_GENITALS,
      KLY_CHAR_PARAM_ADULT_ONLY | KLY_CHAR_PARAM_NUDITY, C_OPTS_(o_variant), 0, C_OFF_(anatomy.genital_variant) },
    { "hair_style", "Hair style", "hair.style", KLY_CHAR_GROUP_HAIR, KLY_CHAR_PARAM_ATTACHMENT, C_OPTS_(o_hair),
      KLY_CHAR_HAIR_SHORT, C_OFF_(hair.style) },
    { "facial_hair", "Facial hair", "hair.facial", KLY_CHAR_GROUP_HAIR, KLY_CHAR_PARAM_ATTACHMENT, C_OPTS_(o_facial),
      KLY_CHAR_FACIAL_NONE, C_OFF_(hair.facial) },
    { "arm_left", "Left arm", "limbs[0].cut", KLY_CHAR_GROUP_LIMBS, 0, C_OPTS_(o_arm), 0, C_LIMB_OFF_(0) },
    { "arm_right", "Right arm", "limbs[1].cut", KLY_CHAR_GROUP_LIMBS, 0, C_OPTS_(o_arm), 0, C_LIMB_OFF_(1) },
    { "leg_left", "Left leg", "limbs[2].cut", KLY_CHAR_GROUP_LIMBS, 0, C_OPTS_(o_leg), 0, C_LIMB_OFF_(2) },
    { "leg_right", "Right leg", "limbs[3].cut", KLY_CHAR_GROUP_LIMBS, 0, C_OPTS_(o_leg), 0, C_LIMB_OFF_(3) },
    { "glasses", "Glasses", "accessories.glasses", KLY_CHAR_GROUP_ACCESSORIES, KLY_CHAR_PARAM_ATTACHMENT,
      C_OPTS_(o_glasses), 0, C_OFF_(accessories.glasses) },
    { "hearing_aids", "Hearing aids", "accessories.hearing_aids", KLY_CHAR_GROUP_ACCESSORIES,
      KLY_CHAR_PARAM_ATTACHMENT, C_OPTS_(o_hearing), 0, C_OFF_(accessories.hearing_aids) },
    { "shading", "Shading", "shading", KLY_CHAR_GROUP_RENDERING, KLY_CHAR_PARAM_MATERIAL, C_OPTS_(o_shading),
      KLY_CHAR_SHADING_SOFT, C_OFF_(shading) },
};
#define CHOICE_COUNT ((uint32_t)KLY_ARRAY_COUNT(g_choices))

uint32_t kly_char_choice_count(void) { return CHOICE_COUNT; }
const KlyCharChoiceInfo *kly_char_choice_info(uint32_t index) { return index < CHOICE_COUNT ? &g_choices[index] : NULL; }
int32_t kly_char_choice_find(const char *id) {
    if (!id) return -1;
    for (uint32_t i = 0; i < CHOICE_COUNT; ++i)
        if (strcmp(g_choices[i].id, id) == 0) return (int32_t)i;
    return -1;
}

static int32_t *choice_ptr(KlyCharacter *c, uint32_t i) { return (int32_t *)(void *)((char *)c + g_choices[i].offset); }

int32_t kly_char_get_choice(const KlyCharacter *c, uint32_t index) {
    if (index >= CHOICE_COUNT) return -1;
    return *(const int32_t *)(const void *)((const char *)c + g_choices[index].offset);
}

bool kly_char_choice_available(const KlyCharacter *c, uint32_t index, const KlyCharGates *g) {
    return index < CHOICE_COUNT && flags_available(c, g_choices[index].flags, g_choices[index].group, g);
}

bool kly_char_set_choice(KlyCharacter *c, uint32_t index, int32_t value, const KlyCharGates *g) {
    if (index >= CHOICE_COUNT || value < 0 || (uint32_t)value >= g_choices[index].option_count) return false;
    if (!kly_char_choice_available(c, index, g)) return false;
    *choice_ptr(c, index) = value;
    return true;
}

/* ---- toggles and colours ---- */

#define T_LIMB_OFF_(i)                                                                                     \
    ((uint32_t)(offsetof(KlyCharacter, limbs) + (i) * sizeof(KlyCharLimb) + offsetof(KlyCharLimb, prosthetic)))
static const KlyCharToggleInfo g_toggles[] = {
    { "nudity", "May appear unclothed", "nudity", KLY_CHAR_GROUP_CLOTHING, KLY_CHAR_PARAM_ADULT_ONLY, false,
      C_OFF_(nudity) },
    { "cover_top", "Underwear top", "cover_top", KLY_CHAR_GROUP_CLOTHING, 0, false, C_OFF_(cover_top) },
    { "hair_dyed", "Dyed hair", "hair.dyed", KLY_CHAR_GROUP_HAIR, KLY_CHAR_PARAM_MATERIAL, false, C_OFF_(hair.dyed) },
    { "heterochromia", "Different iris colours", "eyes.heterochromia", KLY_CHAR_GROUP_EYES,
      KLY_CHAR_PARAM_MATERIAL, false, C_OFF_(eyes.heterochromia) },
    { "prosthetic_arm_left", "Left arm prosthesis", "limbs[0].prosthetic", KLY_CHAR_GROUP_LIMBS, 0, false,
      T_LIMB_OFF_(0) },
    { "prosthetic_arm_right", "Right arm prosthesis", "limbs[1].prosthetic", KLY_CHAR_GROUP_LIMBS, 0, false,
      T_LIMB_OFF_(1) },
    { "prosthetic_leg_left", "Left leg prosthesis", "limbs[2].prosthetic", KLY_CHAR_GROUP_LIMBS, 0, false,
      T_LIMB_OFF_(2) },
    { "prosthetic_leg_right", "Right leg prosthesis", "limbs[3].prosthetic", KLY_CHAR_GROUP_LIMBS, 0, false,
      T_LIMB_OFF_(3) },
    { "live_morphs", "Live shape morphs", "live_morphs", KLY_CHAR_GROUP_RENDERING, 0, false, C_OFF_(live_morphs) },
    { "aligned_rest", "Bone-aligned rest", "aligned_rest", KLY_CHAR_GROUP_RENDERING, 0, false, C_OFF_(aligned_rest) },
};
#define TOGGLE_COUNT ((uint32_t)KLY_ARRAY_COUNT(g_toggles))

uint32_t kly_char_toggle_count(void) { return TOGGLE_COUNT; }
const KlyCharToggleInfo *kly_char_toggle_info(uint32_t index) { return index < TOGGLE_COUNT ? &g_toggles[index] : NULL; }
bool kly_char_get_toggle(const KlyCharacter *c, uint32_t index) {
    return index < TOGGLE_COUNT && *(const bool *)((const char *)c + g_toggles[index].offset);
}
bool kly_char_set_toggle(KlyCharacter *c, uint32_t index, bool value, const KlyCharGates *g) {
    if (index >= TOGGLE_COUNT || !flags_available(c, g_toggles[index].flags, g_toggles[index].group, g)) return false;
    *(bool *)((char *)c + g_toggles[index].offset) = value;
    return true;
}

#define DEF_IRIS { 0.36f, 0.22f, 0.12f }
#define DEF_DYE { 0.55f, 0.20f, 0.65f }
#define DEF_PROSTHETIC { 0.62f, 0.64f, 0.68f }
#define DEF_GLASSES { 0.12f, 0.10f, 0.10f }
#define DEF_HEARING { 0.80f, 0.70f, 0.62f }
#define CL_LIMB_OFF_(i) ((uint32_t)(offsetof(KlyCharacter, limbs) + (i) * sizeof(KlyCharLimb) + offsetof(KlyCharLimb, color)))
static const KlyCharColorInfo g_colors[] = {
    { "iris", "Iris colour", "eyes.iris", KLY_CHAR_GROUP_EYES, DEF_IRIS, C_OFF_(eyes.iris) },
    { "iris_right", "Right iris colour", "eyes.iris_right", KLY_CHAR_GROUP_EYES, DEF_IRIS, C_OFF_(eyes.iris_right) },
    { "hair_dye", "Dye colour", "hair.dye", KLY_CHAR_GROUP_HAIR, DEF_DYE, C_OFF_(hair.dye) },
    { "prosthetic_arm_left", "Left arm prosthesis", "limbs[0].color", KLY_CHAR_GROUP_LIMBS, DEF_PROSTHETIC,
      CL_LIMB_OFF_(0) },
    { "prosthetic_arm_right", "Right arm prosthesis", "limbs[1].color", KLY_CHAR_GROUP_LIMBS, DEF_PROSTHETIC,
      CL_LIMB_OFF_(1) },
    { "prosthetic_leg_left", "Left leg prosthesis", "limbs[2].color", KLY_CHAR_GROUP_LIMBS, DEF_PROSTHETIC,
      CL_LIMB_OFF_(2) },
    { "prosthetic_leg_right", "Right leg prosthesis", "limbs[3].color", KLY_CHAR_GROUP_LIMBS, DEF_PROSTHETIC,
      CL_LIMB_OFF_(3) },
    { "glasses", "Glasses frame", "accessories.glasses_color", KLY_CHAR_GROUP_ACCESSORIES, DEF_GLASSES,
      C_OFF_(accessories.glasses_color) },
    { "hearing_aids", "Hearing aids", "accessories.hearing_aid_color", KLY_CHAR_GROUP_ACCESSORIES, DEF_HEARING,
      C_OFF_(accessories.hearing_aid_color) },
};
#define COLOR_COUNT ((uint32_t)KLY_ARRAY_COUNT(g_colors))

uint32_t kly_char_color_count(void) { return COLOR_COUNT; }
const KlyCharColorInfo *kly_char_color_info(uint32_t index) { return index < COLOR_COUNT ? &g_colors[index] : NULL; }

/* ---- garments ---- */

static const struct {
    const char *id, *label;
    uint32_t layer;
} g_garments[KLY_CHAR_GARMENT_COUNT] = {
    { "briefs", "Briefs", 0 },         { "top", "Underwear top", 0 }, { "tshirt", "T-shirt", 1 },
    { "longsleeve", "Long sleeves", 1 }, { "shorts", "Shorts", 1 },    { "pants", "Trousers", 1 },
    { "skirt", "Skirt", 2 },           { "shoes", "Shoes", 1 },       { "coat", "Coat", 2 },
};

const char *kly_char_garment_id(KlyCharGarmentKind k) { return (unsigned)k < KLY_CHAR_GARMENT_COUNT ? g_garments[k].id : "?"; }
const char *kly_char_garment_label(KlyCharGarmentKind k) {
    return (unsigned)k < KLY_CHAR_GARMENT_COUNT ? g_garments[k].label : "?";
}
uint32_t kly_char_garment_layer(KlyCharGarmentKind k) { return (unsigned)k < KLY_CHAR_GARMENT_COUNT ? g_garments[k].layer : 0; }

void kly_char_add_garment(KlyCharacter *c, KlyCharGarmentKind k, KlyVec3 color) {
    if ((unsigned)k >= KLY_CHAR_GARMENT_COUNT) return;
    kly_vec_push(&c->garments, (KlyCharGarment){ (int32_t)k, color, KLY_CHAR_FABRIC_DEFAULT });
}

/* ---- defaults, copy, sanitising ---- */

static void defaults_into(KlyCharacter *c) {
    memset(c, 0, sizeof *c);
    for (uint32_t i = 0; i < PARAM_COUNT; ++i) *param_ptr(c, i) = g_params[i].def;
    for (uint32_t i = 0; i < CHOICE_COUNT; ++i) *choice_ptr(c, i) = g_choices[i].def;
    for (uint32_t i = 0; i < TOGGLE_COUNT; ++i) *(bool *)((char *)c + g_toggles[i].offset) = g_toggles[i].def;
    for (uint32_t i = 0; i < COLOR_COUNT; ++i) *(KlyVec3 *)(void *)((char *)c + g_colors[i].offset) = g_colors[i].def;
}

void kly_char_init(KlyCharacter *c) { defaults_into(c); }

void kly_char_fini(KlyCharacter *c) {
    kly_vec_free(&c->garments);
    kly_vec_free(&c->parts);
    kly_vec_free(&c->wear);
    memset(c, 0, sizeof *c);
}

void kly_char_copy(KlyCharacter *dst, const KlyCharacter *src) {
    if (dst == src) return;
    KlyCharGarmentVec g = dst->garments;
    KlyCharPartVec pa = dst->parts;
    KlyCharWearVec we = dst->wear;
    *dst = *src;
    dst->garments = g;
    dst->parts = pa;
    dst->wear = we;
    kly_vec_clear(&dst->garments);
    kly_vec_clear(&dst->parts);
    kly_vec_clear(&dst->wear);
    for (uint32_t i = 0; i < src->garments.len; ++i) kly_vec_push(&dst->garments, src->garments.data[i]);
    for (uint32_t i = 0; i < src->parts.len; ++i) kly_vec_push(&dst->parts, src->parts.data[i]);
    for (uint32_t i = 0; i < src->wear.len; ++i) kly_vec_push(&dst->wear, src->wear.data[i]);
}

/* Field-by-field (padding never compared or hashed). */
static uint64_t hash_fields(const KlyCharacter *c) {
    uint64_t h = kly_hash_u64(c->seed ^ 0x6b6368617200ull);
    for (uint32_t i = 0; i < PARAM_COUNT; ++i) {
        float f = *param_cptr(c, i);
        uint32_t bits;
        memcpy(&bits, &f, 4);
        h = kly_hash_combine(h, bits);
    }
    for (uint32_t i = 0; i < CHOICE_COUNT; ++i) h = kly_hash_combine(h, (uint32_t)kly_char_get_choice(c, i));
    for (uint32_t i = 0; i < TOGGLE_COUNT; ++i) h = kly_hash_combine(h, kly_char_get_toggle(c, i));
    for (uint32_t i = 0; i < COLOR_COUNT; ++i) {
        const KlyVec3 *v = (const KlyVec3 *)(const void *)((const char *)c + g_colors[i].offset);
        h = kly_hash_combine(h, kly_hash_bytes(v, sizeof *v, 0));
    }
    h = kly_hash_combine(h, c->garments.len);
    for (uint32_t i = 0; i < c->garments.len; ++i) {
        h = kly_hash_combine(h, (uint32_t)c->garments.data[i].kind);
        h = kly_hash_combine(h, kly_hash_bytes(&c->garments.data[i].color, sizeof(KlyVec3), 0));
        h = kly_hash_combine(h, (uint32_t)c->garments.data[i].fabric);
    }
    h = kly_hash_combine(h, c->parts.len);
    for (uint32_t i = 0; i < c->parts.len; ++i) {
        const KlyCharPart *p = &c->parts.data[i];
        h = kly_hash_combine(h, kly_hash_bytes(p->id, strnlen(p->id, sizeof p->id), 0));
        h = kly_hash_combine(h, kly_hash_bytes(p->params, sizeof p->params, 0));
        h = kly_hash_combine(h, kly_hash_bytes(&p->color, sizeof(KlyVec3), 0));
    }
    h = kly_hash_combine(h, c->wear.len);
    for (uint32_t i = 0; i < c->wear.len; ++i) {
        const KlyCharWear *w = &c->wear.data[i];
        h = kly_hash_combine(h, kly_hash_bytes(w->id, strnlen(w->id, sizeof w->id), 0));
        h = kly_hash_combine(h, kly_hash_bytes(&w->tint, sizeof(KlyVec3), 0));
    }
    return h;
}

uint64_t kly_char_hash(const KlyCharacter *c) { return hash_fields(c); }

bool kly_char_equal(const KlyCharacter *a, const KlyCharacter *b) {
    if (a->seed != b->seed || a->garments.len != b->garments.len || a->parts.len != b->parts.len ||
        a->wear.len != b->wear.len)
        return false;
    for (uint32_t i = 0; i < PARAM_COUNT; ++i)
        if (*param_cptr(a, i) != *param_cptr(b, i)) return false;
    for (uint32_t i = 0; i < CHOICE_COUNT; ++i)
        if (kly_char_get_choice(a, i) != kly_char_get_choice(b, i)) return false;
    for (uint32_t i = 0; i < TOGGLE_COUNT; ++i)
        if (kly_char_get_toggle(a, i) != kly_char_get_toggle(b, i)) return false;
    for (uint32_t i = 0; i < COLOR_COUNT; ++i)
        if (memcmp((const char *)a + g_colors[i].offset, (const char *)b + g_colors[i].offset, sizeof(KlyVec3)))
            return false;
    for (uint32_t i = 0; i < a->garments.len; ++i)
        if (a->garments.data[i].kind != b->garments.data[i].kind || a->garments.data[i].fabric != b->garments.data[i].fabric ||
            memcmp(&a->garments.data[i].color, &b->garments.data[i].color, sizeof(KlyVec3)))
            return false;
    for (uint32_t i = 0; i < a->parts.len; ++i) {
        const KlyCharPart *p = &a->parts.data[i], *q = &b->parts.data[i];
        if (strncmp(p->id, q->id, sizeof p->id) || memcmp(p->params, q->params, sizeof p->params) ||
            memcmp(&p->color, &q->color, sizeof(KlyVec3)))
            return false;
    }
    for (uint32_t i = 0; i < a->wear.len; ++i) {
        const KlyCharWear *p = &a->wear.data[i], *q = &b->wear.data[i];
        if (strncmp(p->id, q->id, sizeof p->id) || memcmp(&p->tint, &q->tint, sizeof(KlyVec3))) return false;
    }
    return true;
}

static uint32_t fix_color(KlyVec3 *v, KlyVec3 def) {
    uint32_t n = 0;
    float *f = &v->x;
    const float *d = &def.x;
    for (int k = 0; k < 3; ++k) {
        float x = f[k];
        if (!isfinite(x)) {
            f[k] = d[k];
            n++;
        } else if (x < 0 || x > 1) {
            f[k] = cm_saturate(x);
            n++;
        }
    }
    return n;
}

bool kly_char_id_valid(const char *id, uint32_t max) {
    if (!id || !max || !id[0]) return false;
    for (uint32_t i = 0; i < max; ++i) {
        char ch = id[i];
        if (!ch) return true;
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
    }
    return false; /* no NUL within max */
}

/* Bytes after an id's NUL: zeroed so copies compare and save alike (not
 * counted as a correction: the id is the same). */
static void clear_id_tail(char *id, uint32_t max) {
    size_t n = strnlen(id, max);
    if (n < max) memset(id + n, 0, max - n);
}

static const KlyVec3 g_part_color = KLY_CHAR_PART_COLOR_DEFAULT;

static uint32_t sanitize_parts(KlyCharacter *c, const KlyCharLibrary *lib) {
    uint32_t fixes = 0;
    for (uint32_t i = 0; i < c->parts.len;) {
        KlyCharPart *p = &c->parts.data[i];
        bool drop = !kly_char_id_valid(p->id, KLY_CHAR_PART_ID_MAX);
        for (uint32_t j = 0; j < i && !drop; ++j) drop = !strcmp(c->parts.data[j].id, p->id);
        /* a later part conflicting with an earlier one goes */
        for (uint32_t j = 0; j < i && !drop && lib; ++j) drop = kly_char_library_conflict(lib, c->parts.data[j].id, p->id);
        if (drop) {
            kly_vec_remove_at(&c->parts, i);
            fixes++;
            continue;
        }
        clear_id_tail(p->id, KLY_CHAR_PART_ID_MAX);
        const KlyCharPartDesc *d = lib ? kly_char_library_find_part(lib, p->id) : NULL;
        for (uint32_t k = 0; k < KLY_CHAR_PART_PARAMS; ++k) {
            float *v = &p->params[k];
            if (d && k >= d->param_count) {
                if (*v != 0) {
                    *v = 0;
                    fixes++;
                }
            } else if (!isfinite(*v)) {
                *v = d ? d->params[k].def : 0;
                fixes++;
            } else if (d && (*v < d->params[k].min || *v > d->params[k].max)) {
                *v = cm_clamp(*v, d->params[k].min, d->params[k].max);
                fixes++;
            }
        }
        fixes += fix_color(&p->color, g_part_color);
        i++;
    }
    return fixes;
}

static uint32_t sanitize_wear(KlyCharacter *c, const KlyCharLibrary *lib) {
    uint32_t fixes = 0;
    for (uint32_t i = 0; i < c->wear.len;) {
        KlyCharWear *w = &c->wear.data[i];
        bool drop = !kly_char_id_valid(w->id, KLY_CHAR_WEAR_ID_MAX);
        for (uint32_t j = 0; j < i && !drop; ++j) drop = !strcmp(c->wear.data[j].id, w->id);
        /* a part and a wear item that can't be worn together: the part stays */
        for (uint32_t j = 0; j < c->parts.len && !drop && lib; ++j) drop = kly_char_library_conflict(lib, c->parts.data[j].id, w->id);
        if (drop) {
            kly_vec_remove_at(&c->wear, i);
            fixes++;
            continue;
        }
        clear_id_tail(w->id, KLY_CHAR_WEAR_ID_MAX);
        fixes += fix_color(&w->tint, kly_v3(1, 1, 1));
        i++;
    }
    return fixes;
}

uint32_t kly_char_sanitize(KlyCharacter *c, const KlyCharGates *g) { return kly_char_sanitize_with_library(c, g, NULL); }

uint32_t kly_char_sanitize_with_library(KlyCharacter *c, const KlyCharGates *g, const KlyCharLibrary *lib) {
    uint32_t fixes = 0;
    /* data that describes a body below the adult age keeps no anatomy, even
     * when the gates then clamp the age up into the adult range */
    bool was_young = !(c->shape.age >= KLY_CHAR_ADULT_AGE);
    for (uint32_t i = 0; i < PARAM_COUNT; ++i) {
        float *p = param_ptr(c, i), lo, hi;
        kly_char_param_range(i, g, &lo, &hi);
        if (!isfinite(*p)) {
            *p = g_params[i].def;
            fixes++;
        } else if (*p < lo || *p > hi) {
            *p = cm_clamp(*p, lo, hi);
            fixes++;
        }
        /* retired parameters (kept for old files) are always 0 */
        if ((g_params[i].flags & KLY_CHAR_PARAM_RETIRED) && *p != 0.0f) {
            *p = 0.0f;
            fixes++;
        }
    }
    for (uint32_t i = 0; i < CHOICE_COUNT; ++i) {
        int32_t *v = choice_ptr(c, i);
        if (*v < 0 || (uint32_t)*v >= g_choices[i].option_count) {
            *v = g_choices[i].def;
            fixes++;
        }
    }
    for (uint32_t i = 0; i < TOGGLE_COUNT; ++i) {
        /* bools read from untrusted bytes: normalise to 0/1 */
        unsigned char *b = (unsigned char *)c + g_toggles[i].offset;
        if (*b > 1) {
            *b = 1;
            fixes++;
        }
    }
    for (uint32_t i = 0; i < COLOR_COUNT; ++i)
        fixes += fix_color((KlyVec3 *)(void *)((char *)c + g_colors[i].offset), g_colors[i].def);
    for (uint32_t i = 0; i < c->garments.len;) {
        KlyCharGarment *gm = &c->garments.data[i];
        if (gm->kind < 0 || gm->kind >= KLY_CHAR_GARMENT_COUNT) {
            kly_vec_remove_at(&c->garments, i);
            fixes++;
            continue;
        }
        fixes += fix_color(&gm->color, kly_v3(0.5f, 0.5f, 0.5f));
        if (gm->fabric < 0 || gm->fabric >= KLY_CHAR_FABRIC_COUNT) {
            gm->fabric = KLY_CHAR_FABRIC_DEFAULT;
            fixes++;
        }
        i++;
    }
    fixes += sanitize_parts(c, lib);
    fixes += sanitize_wear(c, lib);
    /* a garment of a kind a part can't be worn with: the part stays */
    for (uint32_t i = 0; i < c->garments.len && lib;) {
        bool drop = false;
        for (uint32_t j = 0; j < c->parts.len && !drop; ++j)
            drop = kly_char_library_conflict_garment(lib, c->parts.data[j].id, (KlyCharGarmentKind)c->garments.data[i].kind);
        if (drop) {
            kly_vec_remove_at(&c->garments, i);
            fixes++;
        } else
            i++;
    }
    if (was_young || !kly_char_is_adult(c)) {
        fixes += clear_anatomy(c);
        if (c->nudity) {
            c->nudity = false;
            fixes++;
        }
    }
    return fixes;
}

/* ---- settings ---- */

bool kly_char_register_settings(KlySettings *s) {
    return kly_settings_register(s, &(KlySettingDesc){
                                        .key = "content.nudity",
                                        .label = "Nudity",
                                        .description = "Allow characters to appear unclothed where the game permits it",
                                        .category = "Content",
                                        .type = KLY_SETTING_BOOL,
                                        .max = 1,
                                        .default_value = 0,
                                        .apply = KLY_APPLY_IMMEDIATE,
                                    });
}

KlyCharGates kly_char_gates_from_settings(const KlySettings *s, bool project_nudity, bool young_ages) {
    KlyCharGates g = kly_char_gates_default();
    g.project_nudity = project_nudity;
    g.young_ages = young_ages;
    double v = 0;
    g.player_nudity = project_nudity && s && kly_setting_get(s, "content.nudity", &v) && v >= 0.5;
    return g;
}

/* ---- reflection ---- */

#define F_FLOAT_(S, f, lo, hi)                                                                             \
    { .name = #f, .type = KLY_TYPE_F32, .offset = (uint32_t)offsetof(S, f), .has_range = true,                \
      .range_min = (lo), .range_max = (hi) }
/* a retired shape parameter is read (old files) but never written */
#define R_SHAPE_(f, l, g, lo, hi, def, fl, ...)                                                            \
    { .name = #f, .type = KLY_TYPE_F32, .offset = (uint32_t)offsetof(KlyCharShape, f), .has_range = true,    \
      .range_min = (lo), .range_max = (hi), .transient = ((fl) & KLY_CHAR_PARAM_RETIRED) != 0,               \
      .hidden = ((fl) & KLY_CHAR_PARAM_RETIRED) != 0 },
#define R_ANAT_(f, l, g, lo, hi, ...) F_FLOAT_(KlyCharAnatomy, f, lo, hi),
#define R_SKIN_(f, l, g, lo, hi, ...) F_FLOAT_(KlyCharSkin, f, lo, hi),
#define R_HAIR_(f, l, g, lo, hi, ...) F_FLOAT_(KlyCharHair, f, lo, hi),
#define R_EYES_(f, l, g, lo, hi, ...) F_FLOAT_(KlyCharEyes, f, lo, hi),

static void char_ctor(void *ptr, uint32_t count, const KlyTypeDesc *type) {
    KlyCharacter *c = ptr;
    for (uint32_t i = 0; i < count; ++i) defaults_into(&c[i]);
}

static KlyTypeId reg_enum(KlyTypeRegistry *t, const char *name, const KlyCharChoiceOption *opts, uint32_t n,
                          KlyEnumConst *store) {
    KlyTypeId id = kly_types_find(t, name);
    if (id) return id;
    for (uint32_t i = 0; i < n; ++i) store[i] = (KlyEnumConst){ opts[i].id, (int64_t)i };
    return kly_types_register(t, &(KlyTypeDesc){ .name = name, .kind = KLY_KIND_ENUM, .size = sizeof(int32_t),
                                                 .align = _Alignof(int32_t), .constants = store,
                                                 .constant_count = n, .underlying = KLY_TYPE_I32 });
}

static const KlyFieldDesc char_f[] = {
    { .name = "seed", .type = KLY_TYPE_U64, .offset = offsetof(KlyCharacter, seed) },
    { .name = "shape", .type_name = "KlyCharShape", .offset = offsetof(KlyCharacter, shape) },
    { .name = "anatomy", .type_name = "KlyCharAnatomy", .offset = offsetof(KlyCharacter, anatomy) },
    { .name = "skin", .type_name = "KlyCharSkin", .offset = offsetof(KlyCharacter, skin) },
    { .name = "hair", .type_name = "KlyCharHair", .offset = offsetof(KlyCharacter, hair) },
    { .name = "eyes", .type_name = "KlyCharEyes", .offset = offsetof(KlyCharacter, eyes) },
    { .name = "limbs", .type_name = "KlyCharLimb", .offset = offsetof(KlyCharacter, limbs),
      .count = KLY_CHAR_LIMB_COUNT },
    { .name = "accessories", .type_name = "KlyCharAccessories", .offset = offsetof(KlyCharacter, accessories) },
    { .name = "garments", .type_name = "KlyVec(KlyCharGarment)", .offset = offsetof(KlyCharacter, garments) },
    { .name = "parts", .type_name = "KlyVec(KlyCharPart)", .offset = offsetof(KlyCharacter, parts) },
    { .name = "wear", .type_name = "KlyVec(KlyCharWear)", .offset = offsetof(KlyCharacter, wear) },
    { .name = "shading", .type_name = "KlyCharShading", .offset = offsetof(KlyCharacter, shading) },
    { .name = "nudity", .type = KLY_TYPE_BOOL, .offset = offsetof(KlyCharacter, nudity) },
    { .name = "cover_top", .type = KLY_TYPE_BOOL, .offset = offsetof(KlyCharacter, cover_top) },
    { .name = "live_morphs", .type = KLY_TYPE_BOOL, .offset = offsetof(KlyCharacter, live_morphs) },
    { .name = "aligned_rest", .type = KLY_TYPE_BOOL, .offset = offsetof(KlyCharacter, aligned_rest) },
};

static const KlyTypeDesc g_char_desc = {
    .name = "KlyCharacter", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyCharacter), .align = _Alignof(KlyCharacter),
    .version = KLY_CHAR_FILE_VERSION, .fields = char_f, .field_count = KLY_ARRAY_COUNT(char_f),
    .hooks = { .ctor = char_ctor },
};

static void register_nested(KlyTypeRegistry *t) {
    if (kly_types_find(t, "KlyCharGarment")) return;
    static KlyEnumConst e_under[4], e_gen[3], e_hair[KLY_CHAR_HAIR_COUNT], e_fac[KLY_CHAR_FACIAL_COUNT], e_cut[4],
        e_gl[3], e_he[4], e_sh[2], e_gk[KLY_CHAR_GARMENT_COUNT], e_fab[KLY_CHAR_FABRIC_COUNT];
    static const char *const fabric_ids[KLY_CHAR_FABRIC_COUNT] = { "default", "knit", "weave", "denim", "leather", "linen" };
    if (!kly_types_find(t, "KlyCharFabric")) {
        for (uint32_t i = 0; i < KLY_CHAR_FABRIC_COUNT; ++i) e_fab[i] = (KlyEnumConst){ fabric_ids[i], (int64_t)i };
        kly_types_register(t, &(KlyTypeDesc){ .name = "KlyCharFabric", .kind = KLY_KIND_ENUM, .size = sizeof(int32_t),
                                              .align = _Alignof(int32_t), .constants = e_fab,
                                              .constant_count = KLY_CHAR_FABRIC_COUNT, .underlying = KLY_TYPE_I32 });
    }
    reg_enum(t, "KlyCharUndertone", o_undertone, 4, e_under);
    reg_enum(t, "KlyCharGenitals", o_genitals, 3, e_gen);
    reg_enum(t, "KlyCharHairStyle", o_hair, KLY_CHAR_HAIR_COUNT, e_hair);
    reg_enum(t, "KlyCharFacialHair", o_facial, KLY_CHAR_FACIAL_COUNT, e_fac);
    reg_enum(t, "KlyCharLimbCut", o_arm, 4, e_cut);
    reg_enum(t, "KlyCharGlasses", o_glasses, 3, e_gl);
    reg_enum(t, "KlyCharHearingAids", o_hearing, 4, e_he);
    reg_enum(t, "KlyCharShading", o_shading, 2, e_sh);
    if (!kly_types_find(t, "KlyCharGarmentKind")) {
        for (uint32_t i = 0; i < KLY_CHAR_GARMENT_COUNT; ++i) e_gk[i] = (KlyEnumConst){ g_garments[i].id, (int64_t)i };
        kly_types_register(t, &(KlyTypeDesc){ .name = "KlyCharGarmentKind", .kind = KLY_KIND_ENUM,
                                              .size = sizeof(int32_t), .align = _Alignof(int32_t), .constants = e_gk,
                                              .constant_count = KLY_CHAR_GARMENT_COUNT, .underlying = KLY_TYPE_I32 });
    }

    static const KlyFieldDesc shape_f[] = { KLY_CHAR_SHAPE_PARAMS(R_SHAPE_) };
    static const KlyFieldDesc anat_f[] = {
        KLY_CHAR_ANATOMY_PARAMS(R_ANAT_)
        { .name = "genitals", .type_name = "KlyCharGenitals", .offset = offsetof(KlyCharAnatomy, genitals) },
        { .name = "genital_variant", .type = KLY_TYPE_I32, .offset = offsetof(KlyCharAnatomy, genital_variant),
          .has_range = true, .range_min = 0, .range_max = 2 },
    };
    static const KlyFieldDesc skin_f[] = {
        KLY_CHAR_SKIN_PARAMS(R_SKIN_)
        { .name = "undertone", .type_name = "KlyCharUndertone", .offset = offsetof(KlyCharSkin, undertone) },
    };
    static const KlyFieldDesc hair_f[] = {
        KLY_CHAR_HAIR_PARAMS(R_HAIR_)
        { .name = "style", .type_name = "KlyCharHairStyle", .offset = offsetof(KlyCharHair, style) },
        { .name = "facial", .type_name = "KlyCharFacialHair", .offset = offsetof(KlyCharHair, facial) },
        { .name = "dyed", .type = KLY_TYPE_BOOL, .offset = offsetof(KlyCharHair, dyed) },
        { .name = "dye", .type = KLY_TYPE_VEC3, .offset = offsetof(KlyCharHair, dye), .color = true },
    };
    static const KlyFieldDesc eyes_f[] = {
        KLY_CHAR_EYE_PARAMS(R_EYES_)
        { .name = "iris", .type = KLY_TYPE_VEC3, .offset = offsetof(KlyCharEyes, iris), .color = true },
        { .name = "iris_right", .type = KLY_TYPE_VEC3, .offset = offsetof(KlyCharEyes, iris_right), .color = true },
        { .name = "heterochromia", .type = KLY_TYPE_BOOL, .offset = offsetof(KlyCharEyes, heterochromia) },
    };
    static const KlyFieldDesc limb_f[] = {
        { .name = "cut", .type_name = "KlyCharLimbCut", .offset = offsetof(KlyCharLimb, cut) },
        { .name = "prosthetic", .type = KLY_TYPE_BOOL, .offset = offsetof(KlyCharLimb, prosthetic) },
        { .name = "color", .type = KLY_TYPE_VEC3, .offset = offsetof(KlyCharLimb, color), .color = true },
    };
    static const KlyFieldDesc acc_f[] = {
        { .name = "glasses", .type_name = "KlyCharGlasses", .offset = offsetof(KlyCharAccessories, glasses) },
        { .name = "glasses_color", .type = KLY_TYPE_VEC3, .offset = offsetof(KlyCharAccessories, glasses_color),
          .color = true },
        { .name = "hearing_aids", .type_name = "KlyCharHearingAids",
          .offset = offsetof(KlyCharAccessories, hearing_aids) },
        { .name = "hearing_aid_color", .type = KLY_TYPE_VEC3,
          .offset = offsetof(KlyCharAccessories, hearing_aid_color), .color = true },
    };
    static const KlyFieldDesc garment_f[] = {
        { .name = "kind", .type_name = "KlyCharGarmentKind", .offset = offsetof(KlyCharGarment, kind) },
        { .name = "color", .type = KLY_TYPE_VEC3, .offset = offsetof(KlyCharGarment, color), .color = true },
        { .name = "fabric", .type_name = "KlyCharFabric", .offset = offsetof(KlyCharGarment, fabric) },
    };
    static const KlyFieldDesc part_f[] = {
        { .name = "id", .type = KLY_TYPE_U8, .offset = offsetof(KlyCharPart, id), .count = KLY_CHAR_PART_ID_MAX,
          .text = true, .hidden = true },
        { .name = "params", .type = KLY_TYPE_F32, .offset = offsetof(KlyCharPart, params), .count = KLY_CHAR_PART_PARAMS },
        { .name = "color", .type = KLY_TYPE_VEC3, .offset = offsetof(KlyCharPart, color), .color = true },
    };
    static const KlyFieldDesc wear_f[] = {
        { .name = "id", .type = KLY_TYPE_U8, .offset = offsetof(KlyCharWear, id), .count = KLY_CHAR_WEAR_ID_MAX,
          .text = true, .hidden = true },
        { .name = "tint", .type = KLY_TYPE_VEC3, .offset = offsetof(KlyCharWear, tint), .color = true },
    };
#define REG_STRUCT_(nm, T, fl)                                                                          \
    kly_types_register(t, &(KlyTypeDesc){ .name = nm, .kind = KLY_KIND_STRUCT, .size = sizeof(T),            \
                                          .align = _Alignof(T), .fields = fl,                              \
                                          .field_count = KLY_ARRAY_COUNT(fl) })
    REG_STRUCT_("KlyCharShape", KlyCharShape, shape_f);
    REG_STRUCT_("KlyCharAnatomy", KlyCharAnatomy, anat_f);
    REG_STRUCT_("KlyCharSkin", KlyCharSkin, skin_f);
    REG_STRUCT_("KlyCharHair", KlyCharHair, hair_f);
    REG_STRUCT_("KlyCharEyes", KlyCharEyes, eyes_f);
    REG_STRUCT_("KlyCharLimb", KlyCharLimb, limb_f);
    REG_STRUCT_("KlyCharAccessories", KlyCharAccessories, acc_f);
    REG_STRUCT_("KlyCharGarment", KlyCharGarment, garment_f);
    REG_STRUCT_("KlyCharPart", KlyCharPart, part_f);
    REG_STRUCT_("KlyCharWear", KlyCharWear, wear_f);
#undef REG_STRUCT_
}

KlyTypeId kly_char_register_types(KlyTypeRegistry *t) {
    KlyTypeId existing = kly_types_find(t, "KlyCharacter");
    if (existing) return existing;
    register_nested(t);
    return kly_types_register(t, &g_char_desc);
}

KLY_COMPONENT_IMPL(KlyCharacterAsset, KLY_CHARACTER_ASSET_FIELDS)

KlyId kly_char_register(KlyEcs *ecs) {
    KlyId asset = kly_component_lookup(ecs, "KlyCharacterAsset");
    if (asset) KlyCharacterAsset__kly_type = (KlyTypeId)asset;
    else kly_register(ecs, KlyCharacterAsset);
    KlyId existing = kly_component_lookup(ecs, "KlyCharacter");
    if (existing) {
        KlyCharacter__kly_type = (KlyTypeId)existing;
        return existing;
    }
    register_nested(kly_ecs_types(ecs));
    KlyId id = kly_component_register(ecs, &(KlyComponentDesc){ .type = &g_char_desc });
    KlyCharacter__kly_type = (KlyTypeId)id;
    return id;
}
