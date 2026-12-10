/* Klytotech — character creator core.
 *
 * Stylized humanoid characters built from one base compiled from the
 * MakeHuman assets: a single shared topology and skeleton, continuous body
 * and face parameters stored as morph targets on that topology, modular anatomy,
 * skin, hair, accessories and clothing, baked to a skinned mesh with morph
 * targets and materials. Pure CPU, deterministic, any thread.
 *
 *   base     KlyCharBase: template mesh (MakeHuman's quad body, UV atlas),
 *            standard skeleton, skin weights and every parameter and
 *            expression morph target. Compiled from the MakeHuman assets
 *            by the klyto-charbase tool at build time (`zig build
 *            charbase`; kly/char_build.h) and read from the base files
 *            (kly_char_base_find). The same inputs and tool version give
 *            the same bytes on every platform.
 *   desc     KlyCharacter: the reflected component and the content of a
 *            .kchar file. Parameters, never meshes: saves store this.
 *   bake     KlyCharBaker: description -> KlyCharBake (glTF-style skinned
 *            mesh, skeleton with inverse binds, sparse morph targets,
 *            materials and RGBA8 textures). Re-baking after an edit only
 *            redoes what the edit touched.
 *
 * Rules the API enforces (docs/design.md, "Character creator"):
 * - Bodies are a spectrum. `presentation` blends three bases (feminine,
 *   neutral, masculine) along one continuous axis. Every other parameter
 *   is independent of it and no default is derived from it. Parameters are
 *   named for the geometry they change; nothing is labelled by sex or
 *   gender, and nothing here infers pronouns or voice.
 * - Anatomy is modular: chest form (flat to breasts, size and shape) and
 *   genitals (none, vulva, penis, with variations) combine freely with any
 *   base and presentation.
 * - Anatomy exists only on adult bodies (age >= KLY_CHAR_ADULT_AGE). Setting
 *   a younger age clears it, readers drop it, the bake ignores it. Below
 *   that age nothing anatomical is stored, loaded or baked.
 * - Nudity is off by default. Anatomical detail (genitals, chest detail) is
 *   baked only when the project allows it, the player opted in and the
 *   character allows it (KlyCharGates, KlyCharacter.nudity), and the body is
 *   adult. Otherwise the body is a smooth neutral surface, or wears an
 *   underwear layer (KlyCharGates.cover). The anatomy morph targets live in
 *   a separate base file that is loaded only when needed.
 * - Ages below the adult range (younger proportions) exist only when the
 *   project enables them (KlyCharGates.young_ages).
 *
 * Coordinates: metres, Y up, the character faces +Z, its left is +X, feet
 * on y = 0 (glTF conventions). The rest pose is an A-pose. Everything a
 * bake holds (positions, joints, morphs) is in this frame; the animation
 * adapter (char_anim.h) turns the character to the engine's -Z forward
 * through its root joint, so in the game a character faces -Z of its
 * entity like cameras and controllers do (docs/conventions.md). */
#ifndef KLY_CHARACTER_H
#define KLY_CHARACTER_H

#include "base.h"
#include "ecs.h"
#include "kdl.h"
#include "math.h"
#include "mem.h"
#include "reflect.h"
#include "render.h"
#include "settings.h"

KLY_EXTERN_C_BEGIN

#define KLY_CHAR_ADULT_AGE 18.0f
#define KLY_CHAR_MIN_AGE 6.0f   /* lowest age when KlyCharGates.young_ages is set */
#define KLY_CHAR_MAX_AGE 90.0f
#define KLY_CHAR_FILE_VERSION 2 /* 2: parts and wear */
#define KLY_CHAR_BASE_VERSION 20 /* base file version: bump on any output change */

/* ---- parameters ------------------------------------------------------------
 * Continuous parameters, one float field each. The X-macro lists are the
 * single source of the reflected fields and of the metadata UIs read
 * (kly_char_param_info): field, label, group, min, max, default, flags,
 * label at min, label at max. Defaults are constants. */

typedef enum KlyCharGroup {
    KLY_CHAR_GROUP_BODY,
    KLY_CHAR_GROUP_PROPORTIONS,
    KLY_CHAR_GROUP_FAT,
    KLY_CHAR_GROUP_FACE,
    KLY_CHAR_GROUP_EYES,
    KLY_CHAR_GROUP_BROWS,
    KLY_CHAR_GROUP_NOSE,
    KLY_CHAR_GROUP_MOUTH,
    KLY_CHAR_GROUP_EARS,
    KLY_CHAR_GROUP_JAW,
    KLY_CHAR_GROUP_CHEEKS,
    KLY_CHAR_GROUP_CHEST,      /* anatomy: adult bodies only */
    KLY_CHAR_GROUP_GENITALS,   /* anatomy: adult bodies with nudity allowed */
    KLY_CHAR_GROUP_SKIN,
    KLY_CHAR_GROUP_SKIN_FEATURES,
    KLY_CHAR_GROUP_BODY_HAIR,
    KLY_CHAR_GROUP_HAIR,
    KLY_CHAR_GROUP_LIMBS,
    KLY_CHAR_GROUP_ACCESSORIES,
    KLY_CHAR_GROUP_CLOTHING,
    KLY_CHAR_GROUP_RENDERING,
    KLY_CHAR_GROUP_COUNT,
} KlyCharGroup;

typedef enum KlyCharParamFlags {
    /* Moves joints: always baked into the rest pose and skeleton, never a
     * live morph (a live morph cannot move bones). */
    KLY_CHAR_PARAM_SKELETAL = 1u << 0,
    /* Available on adult bodies only (age >= KLY_CHAR_ADULT_AGE). */
    KLY_CHAR_PARAM_ADULT_ONLY = 1u << 1,
    /* Baked only when nudity is allowed (KlyCharGates and the character). */
    KLY_CHAR_PARAM_NUDITY = 1u << 2,
    /* Shape parameter backed by morph targets in the base. */
    KLY_CHAR_PARAM_MORPH = 1u << 3,
    /* The age parameter: its range depends on KlyCharGates.young_ages. */
    KLY_CHAR_PARAM_AGE = 1u << 4,
    /* Changes only textures/materials (no geometry). */
    KLY_CHAR_PARAM_MATERIAL = 1u << 5,
    /* Changes attachment geometry (hair, clothing, accessories) or the
     * placed parts (the eyes' rest). */
    KLY_CHAR_PARAM_ATTACHMENT = 1u << 6,
    /* Replaced by something else and kept only so old files read: never
     * available (creators don't show it, kly_char_set refuses it), always
     * 0 after kly_char_sanitize, never written to a .kchar and never a
     * live morph. ear_point: the pointed-ears part took its place. */
    KLY_CHAR_PARAM_RETIRED = 1u << 7,
} KlyCharParamFlags;

#define KLY_CHAR_SK (KLY_CHAR_PARAM_SKELETAL | KLY_CHAR_PARAM_MORPH)
#define KLY_CHAR_MO KLY_CHAR_PARAM_MORPH
#define KLY_CHAR_MAT KLY_CHAR_PARAM_MATERIAL

#define KLY_CHAR_SHAPE_PARAMS(X)                                                                          \
    X(presentation, "Presentation", BODY, -1, 1, 0, KLY_CHAR_SK, "Feminine", "Masculine")                 \
    X(height, "Height", BODY, 1.40, 2.10, 1.72, KLY_CHAR_PARAM_SKELETAL, "Short", "Tall")                 \
    X(age, "Age", BODY, 18, 90, 30, KLY_CHAR_SK | KLY_CHAR_PARAM_AGE, "Younger", "Older")                 \
    X(frame, "Frame width", BODY, -1, 1, 0, KLY_CHAR_SK, "Narrow", "Broad")                                \
    X(muscle, "Muscle", BODY, 0, 1, 0.3, KLY_CHAR_SK, "Soft", "Muscular")                                 \
    X(fat, "Body fat", BODY, 0, 1, 0.25, KLY_CHAR_SK, "Lean", "Heavy")                                    \
    X(posture, "Posture", BODY, -1, 1, 0, KLY_CHAR_SK, "Slouched", "Upright")                             \
    X(shoulder_width, "Shoulder width", PROPORTIONS, -1, 1, 0, KLY_CHAR_SK, "Narrow", "Wide")             \
    X(chest_width, "Ribcage width", PROPORTIONS, -1, 1, 0, KLY_CHAR_MO, "Narrow", "Wide")                 \
    X(waist_width, "Waist width", PROPORTIONS, -1, 1, 0, KLY_CHAR_MO, "Narrow", "Wide")                   \
    X(hip_width, "Hip width", PROPORTIONS, -1, 1, 0, KLY_CHAR_SK, "Narrow", "Wide")                       \
    X(torso_length, "Torso length", PROPORTIONS, -1, 1, 0, KLY_CHAR_SK, "Short", "Long")                  \
    X(leg_length, "Leg length", PROPORTIONS, -1, 1, 0, KLY_CHAR_SK, "Short", "Long")                      \
    X(arm_length, "Arm length", PROPORTIONS, -1, 1, 0, KLY_CHAR_SK, "Short", "Long")                      \
    X(neck_length, "Neck length", PROPORTIONS, -1, 1, 0, KLY_CHAR_SK, "Short", "Long")                    \
    X(neck_width, "Neck thickness", PROPORTIONS, -1, 1, 0, KLY_CHAR_MO, "Slender", "Thick")               \
    X(head_size, "Head size", PROPORTIONS, -1, 1, 0, KLY_CHAR_SK, "Small", "Large")                       \
    X(hand_size, "Hand size", PROPORTIONS, -1, 1, 0, KLY_CHAR_SK, "Small", "Large")                       \
    X(foot_size, "Foot size", PROPORTIONS, -1, 1, 0, KLY_CHAR_SK, "Small", "Large")                       \
    X(fat_abdomen, "Abdomen", FAT, -1, 1, 0, KLY_CHAR_MO, "Flat", "Round")                                \
    X(fat_hips, "Hips and seat", FAT, -1, 1, 0, KLY_CHAR_MO, "Flat", "Full")                              \
    X(fat_thighs, "Thighs", FAT, -1, 1, 0, KLY_CHAR_MO, "Slim", "Full")                                   \
    X(fat_arms, "Upper arms", FAT, -1, 1, 0, KLY_CHAR_MO, "Slim", "Full")                                 \
    X(fat_face, "Face fullness", FAT, -1, 1, 0, KLY_CHAR_MO, "Gaunt", "Full")                             \
    X(face_width, "Face width", FACE, -1, 1, 0, KLY_CHAR_SK, "Narrow", "Wide")                            \
    X(face_length, "Face length", FACE, -1, 1, 0, KLY_CHAR_SK, "Short", "Long")                           \
    X(eye_size, "Eye size", EYES, -1, 1, 0, KLY_CHAR_SK, "Small", "Large")                                \
    X(eye_spacing, "Eye spacing", EYES, -1, 1, 0, KLY_CHAR_SK, "Close", "Wide")                           \
    X(eye_height, "Eye height", EYES, -1, 1, 0, KLY_CHAR_SK, "Low", "High")                               \
    X(eye_tilt, "Eye tilt", EYES, -1, 1, 0, KLY_CHAR_MO, "Down", "Up")                                    \
    X(eyelid, "Upper eyelid", EYES, -1, 1, 0, KLY_CHAR_MO, "Smooth", "Creased")                           \
    X(brow_height, "Brow height", BROWS, -1, 1, 0, KLY_CHAR_MO, "Low", "High")                            \
    X(brow_ridge, "Brow ridge", BROWS, -1, 1, 0, KLY_CHAR_MO, "Flat", "Prominent")                        \
    X(nose_width, "Nose width", NOSE, -1, 1, 0, KLY_CHAR_MO, "Narrow", "Wide")                            \
    X(nose_length, "Nose length", NOSE, -1, 1, 0, KLY_CHAR_MO, "Short", "Long")                           \
    X(nose_bridge, "Nose bridge", NOSE, -1, 1, 0, KLY_CHAR_MO, "Low", "High")                             \
    X(nose_tip, "Nose tip", NOSE, -1, 1, 0, KLY_CHAR_MO, "Down", "Up")                                    \
    X(mouth_width, "Mouth width", MOUTH, -1, 1, 0, KLY_CHAR_MO, "Narrow", "Wide")                         \
    X(lip_upper, "Upper lip", MOUTH, -1, 1, 0, KLY_CHAR_MO, "Thin", "Full")                               \
    X(lip_lower, "Lower lip", MOUTH, -1, 1, 0, KLY_CHAR_MO, "Thin", "Full")                               \
    X(mouth_height, "Mouth height", MOUTH, -1, 1, 0, KLY_CHAR_MO, "Low", "High")                          \
    X(ear_size, "Ear size", EARS, -1, 1, 0, KLY_CHAR_MO, "Small", "Large")                                \
    X(ear_angle, "Ear angle", EARS, -1, 1, 0, KLY_CHAR_MO, "Flat", "Protruding")                          \
    X(ear_point, "Ear point", EARS, 0, 1, 0, KLY_CHAR_MO | KLY_CHAR_PARAM_RETIRED, "Round", "Pointed")    \
    X(jaw_width, "Jaw width", JAW, -1, 1, 0, KLY_CHAR_SK, "Narrow", "Wide")                               \
    X(chin_length, "Chin length", JAW, -1, 1, 0, KLY_CHAR_MO, "Short", "Long")                            \
    X(chin_width, "Chin width", JAW, -1, 1, 0, KLY_CHAR_MO, "Pointed", "Square")                          \
    X(cheekbones, "Cheekbones", CHEEKS, -1, 1, 0, KLY_CHAR_MO, "Soft", "Prominent")                       \
    X(cheek_fullness, "Cheeks", CHEEKS, -1, 1, 0, KLY_CHAR_MO, "Hollow", "Full")                         \
    X(midface_projection, "Mid-face projection", FACE, -1, 1, 0, KLY_CHAR_SK, "Flat", "Forward")          \
    X(face_breadth, "Face breadth", FACE, -1, 1, 0, KLY_CHAR_SK, "Narrow", "Broad")                       \
    X(feature_width, "Feature width", FACE, -1, 1, 0, KLY_CHAR_SK, "Fine", "Wide")

/* Anatomy: continuous parts. Chest form is adult-only; genital parameters
 * also need nudity. */
#define KLY_CHAR_ANATOMY_PARAMS(X)                                                                        \
    X(chest_size, "Chest size", CHEST, 0, 1, 0, KLY_CHAR_MO | KLY_CHAR_PARAM_ADULT_ONLY, "Flat", "Full")  \
    X(chest_shape, "Chest shape", CHEST, -1, 1, 0, KLY_CHAR_MO | KLY_CHAR_PARAM_ADULT_ONLY, "Round", "Low") \
    X(genital_size, "Size", GENITALS, -1, 1, 0,                                                           \
      KLY_CHAR_PARAM_ADULT_ONLY | KLY_CHAR_PARAM_NUDITY, "Small", "Large")

#define KLY_CHAR_SKIN_PARAMS(X)                                                                           \
    X(tone, "Skin tone", SKIN, 0, 1, 0.45, KLY_CHAR_MAT, "Light", "Deep")                                 \
    X(undertone_strength, "Undertone strength", SKIN, 0, 1, 0.5, KLY_CHAR_MAT, "Subtle", "Strong")        \
    X(freckles, "Freckles", SKIN_FEATURES, 0, 1, 0, KLY_CHAR_MAT, "None", "Many")                         \
    X(vitiligo, "Vitiligo", SKIN_FEATURES, 0, 1, 0, KLY_CHAR_MAT, "None", "Extensive")                    \
    X(birthmarks, "Birthmarks", SKIN_FEATURES, 0, 1, 0, KLY_CHAR_MAT, "None", "Several")                  \
    X(scars, "Scars", SKIN_FEATURES, 0, 1, 0, KLY_CHAR_MAT, "None", "Many")                               \
    X(blush, "Blush", SKIN_FEATURES, 0, 1, 0.2, KLY_CHAR_MAT, "None", "Strong")                           \
    X(stretch_marks, "Stretch marks", SKIN_FEATURES, 0, 1, 0, KLY_CHAR_MAT, "None", "Many")               \
    X(hair_arms, "Arms", BODY_HAIR, 0, 1, 0, KLY_CHAR_MAT, "None", "Dense")                               \
    X(hair_legs, "Legs", BODY_HAIR, 0, 1, 0, KLY_CHAR_MAT, "None", "Dense")                               \
    X(hair_chest, "Chest", BODY_HAIR, 0, 1, 0, KLY_CHAR_MAT, "None", "Dense")                             \
    X(hair_abdomen, "Abdomen", BODY_HAIR, 0, 1, 0, KLY_CHAR_MAT, "None", "Dense")                         \
    X(hair_back, "Back", BODY_HAIR, 0, 1, 0, KLY_CHAR_MAT, "None", "Dense")                               \
    X(hair_face, "Face", BODY_HAIR, 0, 1, 0, KLY_CHAR_MAT, "None", "Dense")

#define KLY_CHAR_HAIR_PARAMS(X)                                                                           \
    X(length, "Length", HAIR, 0, 1, 0.5, KLY_CHAR_PARAM_ATTACHMENT, "Short", "Long")                      \
    X(volume, "Volume", HAIR, 0, 1, 0.5, KLY_CHAR_PARAM_ATTACHMENT, "Flat", "Full")                       \
    X(coil, "Coil definition", HAIR, 0, 1, 0.6, KLY_CHAR_PARAM_ATTACHMENT, "Picked out", "Defined")       \
    X(clump, "Clump size", HAIR, 0, 1, 0.5, KLY_CHAR_PARAM_ATTACHMENT, "Fine", "Chunky")                  \
    X(shrinkage, "Shrinkage", HAIR, 0, 1, 0.5, KLY_CHAR_PARAM_ATTACHMENT, "Stretched", "Shrunk")          \
    X(part, "Parting", HAIR, -1, 1, 0.55, KLY_CHAR_PARAM_ATTACHMENT, "Right", "Left")                      \
    X(fringe, "Fringe", HAIR, 0, 1, 0.35, KLY_CHAR_PARAM_ATTACHMENT, "Swept back", "Forward")             \
    X(top, "Volume on top", HAIR, -1, 1, 0.2, KLY_CHAR_PARAM_ATTACHMENT, "Fuller sides", "Fuller top")    \
    X(front, "Length in front", HAIR, -1, 1, 0, KLY_CHAR_PARAM_ATTACHMENT, "Shorter", "Longer")           \
    X(melanin, "Hair darkness", HAIR, 0, 1, 0.6, KLY_CHAR_MAT, "Light", "Dark")                           \
    X(redness, "Hair warmth", HAIR, 0, 1, 0.15, KLY_CHAR_MAT, "Ash", "Red")                               \
    X(gray, "Gray", HAIR, 0, 1, 0, KLY_CHAR_MAT, "None", "White")                                         \
    X(brows, "Eyebrows", HAIR, 0, 1, 0.5, KLY_CHAR_MAT, "Sparse", "Thick")

/* The eyes' rest: how far they look down from level when nothing turns
 * them (a calm, lowered gaze; the eye expressions turn them from it). */
#define KLY_CHAR_EYE_PARAMS(X)                                                                            \
    X(gaze, "Resting gaze", EYES, 0, 1, 0.4, KLY_CHAR_PARAM_ATTACHMENT, "Level", "Lowered")

#define KLY_CHAR_DECL_PARAM_(f, ...) float f;
typedef struct KlyCharShape { KLY_CHAR_SHAPE_PARAMS(KLY_CHAR_DECL_PARAM_) } KlyCharShape;

/* ---- choices (discrete options) ---- */

typedef enum KlyCharUndertone {
    KLY_CHAR_UNDERTONE_COOL, KLY_CHAR_UNDERTONE_NEUTRAL, KLY_CHAR_UNDERTONE_WARM, KLY_CHAR_UNDERTONE_OLIVE,
    KLY_CHAR_UNDERTONE_COUNT,
} KlyCharUndertone;

typedef enum KlyCharGenitals {
    KLY_CHAR_GENITALS_NONE, KLY_CHAR_GENITALS_VULVA, KLY_CHAR_GENITALS_PENIS, KLY_CHAR_GENITALS_COUNT,
} KlyCharGenitals;

typedef enum KlyCharHairStyle {
    KLY_CHAR_HAIR_BALD, KLY_CHAR_HAIR_BUZZ, KLY_CHAR_HAIR_SHORT, KLY_CHAR_HAIR_LONG, KLY_CHAR_HAIR_CURLY,
    KLY_CHAR_HAIR_COILY, KLY_CHAR_HAIR_BRAIDS, KLY_CHAR_HAIR_LOCS, KLY_CHAR_HAIR_PONYTAIL, KLY_CHAR_HAIR_BUN,
    KLY_CHAR_HAIR_BOX_BRAIDS, KLY_CHAR_HAIR_CORNROWS, KLY_CHAR_HAIR_TWISTS, KLY_CHAR_HAIR_BANTU_KNOTS, KLY_CHAR_HAIR_PUFFS,
    KLY_CHAR_HAIR_COUNT,
} KlyCharHairStyle;

typedef enum KlyCharFacialHair {
    KLY_CHAR_FACIAL_NONE, KLY_CHAR_FACIAL_STUBBLE, KLY_CHAR_FACIAL_MUSTACHE, KLY_CHAR_FACIAL_GOATEE,
    KLY_CHAR_FACIAL_SHORT_BEARD, KLY_CHAR_FACIAL_FULL_BEARD, KLY_CHAR_FACIAL_COUNT,
} KlyCharFacialHair;

/* Where a limb ends. Removing a limb caps the residual limb at that joint;
 * with a prosthesis, a prosthetic part replaces the missing segments (the
 * skeleton keeps every bone, so animation is unchanged). */
typedef enum KlyCharLimbCut {
    KLY_CHAR_LIMB_FULL,   /* no limb difference */
    KLY_CHAR_LIMB_DISTAL, /* hand removed at the wrist / foot at the ankle */
    KLY_CHAR_LIMB_MIDDLE, /* removed at the elbow / knee */
    KLY_CHAR_LIMB_ROOT,   /* removed at the shoulder / hip */
    KLY_CHAR_LIMB_CUT_COUNT,
} KlyCharLimbCut;

typedef enum KlyCharLimbId {
    KLY_CHAR_ARM_LEFT, KLY_CHAR_ARM_RIGHT, KLY_CHAR_LEG_LEFT, KLY_CHAR_LEG_RIGHT, KLY_CHAR_LIMB_COUNT,
} KlyCharLimbId;

typedef enum KlyCharGlasses {
    KLY_CHAR_GLASSES_NONE, KLY_CHAR_GLASSES_ROUND, KLY_CHAR_GLASSES_RECT, KLY_CHAR_GLASSES_COUNT,
} KlyCharGlasses;

typedef enum KlyCharHearingAids {
    KLY_CHAR_HEARING_NONE, KLY_CHAR_HEARING_LEFT, KLY_CHAR_HEARING_RIGHT, KLY_CHAR_HEARING_BOTH,
    KLY_CHAR_HEARING_COUNT,
} KlyCharHearingAids;

/* Built-in garments, authored on the template. Layers are drawn inside
 * out: 0 underwear, 1 base, 2 outer. */
typedef enum KlyCharGarmentKind {
    KLY_CHAR_GARMENT_BRIEFS, KLY_CHAR_GARMENT_TOP, KLY_CHAR_GARMENT_TSHIRT, KLY_CHAR_GARMENT_LONGSLEEVE,
    KLY_CHAR_GARMENT_SHORTS, KLY_CHAR_GARMENT_PANTS, KLY_CHAR_GARMENT_SKIRT, KLY_CHAR_GARMENT_SHOES,
    KLY_CHAR_GARMENT_COAT, KLY_CHAR_GARMENT_COUNT,
} KlyCharGarmentKind;

/* What a garment is made of (its texture, tinted by its colour). DEFAULT
 * is the kind's own: knit for tops and underwear, denim for trousers, a
 * plain weave for shorts and the coat, linen for skirts, leather for
 * shoes. */
typedef enum KlyCharFabric {
    KLY_CHAR_FABRIC_DEFAULT, KLY_CHAR_FABRIC_KNIT, KLY_CHAR_FABRIC_WEAVE, KLY_CHAR_FABRIC_DENIM, KLY_CHAR_FABRIC_LEATHER,
    KLY_CHAR_FABRIC_LINEN, KLY_CHAR_FABRIC_COUNT,
} KlyCharFabric;

typedef enum KlyCharShading { KLY_CHAR_SHADING_SOFT, KLY_CHAR_SHADING_TOON, KLY_CHAR_SHADING_COUNT } KlyCharShading;

/* What covers the body when anatomy is not baked. */
typedef enum KlyCharCover { KLY_CHAR_COVER_SMOOTH, KLY_CHAR_COVER_UNDERWEAR } KlyCharCover;

/* ---- the character description (reflected component "KlyCharacter") ---- */

typedef struct KlyCharAnatomy {
    KLY_CHAR_ANATOMY_PARAMS(KLY_CHAR_DECL_PARAM_)
    int32_t genitals; /* KlyCharGenitals */
    int32_t genital_variant; /* 0..2: proportions of the chosen form */
} KlyCharAnatomy;

typedef struct KlyCharSkin {
    KLY_CHAR_SKIN_PARAMS(KLY_CHAR_DECL_PARAM_)
    int32_t undertone; /* KlyCharUndertone */
} KlyCharSkin;

typedef struct KlyCharHair {
    KLY_CHAR_HAIR_PARAMS(KLY_CHAR_DECL_PARAM_)
    int32_t style;  /* KlyCharHairStyle */
    int32_t facial; /* KlyCharFacialHair */
    bool dyed;
    KlyVec3 dye;    /* sRGB, used when dyed */
} KlyCharHair;

typedef struct KlyCharEyes {
    KLY_CHAR_EYE_PARAMS(KLY_CHAR_DECL_PARAM_)
    KlyVec3 iris;       /* sRGB */
    KlyVec3 iris_right; /* sRGB, used when heterochromia */
    bool heterochromia;
} KlyCharEyes;

typedef struct KlyCharLimb {
    int32_t cut; /* KlyCharLimbCut */
    bool prosthetic; /* a prosthesis replaces the missing segments */
    KlyVec3 color; /* prosthesis, sRGB */
} KlyCharLimb;

typedef struct KlyCharAccessories {
    int32_t glasses;      /* KlyCharGlasses */
    KlyVec3 glasses_color;
    int32_t hearing_aids; /* KlyCharHearingAids */
    KlyVec3 hearing_aid_color;
} KlyCharAccessories;

typedef struct KlyCharGarment {
    int32_t kind;  /* KlyCharGarmentKind */
    KlyVec3 color; /* sRGB */
    int32_t fabric; /* KlyCharFabric */
} KlyCharGarment;

typedef KlyVec(KlyCharGarment) KlyCharGarmentVec;

/* A body part from the parts library (share/klytotech/character/parts):
 * pointed ears, horns, a tail, digitigrade legs. Parameters are the
 * part's own (its .kpart file), in declaration order. */
#define KLY_CHAR_PART_ID_MAX 32
#define KLY_CHAR_PART_PARAMS 4
typedef struct KlyCharPart {
    char id[KLY_CHAR_PART_ID_MAX];
    float params[KLY_CHAR_PART_PARAMS];
    KlyVec3 color; /* sRGB; parts with their own material (horns) */
} KlyCharPart;

typedef KlyVec(KlyCharPart) KlyCharPartVec;

/* An authored clothing or hair item from the wear library
 * (share/klytotech/character/wear). */
#define KLY_CHAR_WEAR_ID_MAX 48
typedef struct KlyCharWear {
    char id[KLY_CHAR_WEAR_ID_MAX];
    KlyVec3 tint; /* sRGB multiplier, (1, 1, 1) keeps the item's colours */
} KlyCharWear;

typedef KlyVec(KlyCharWear) KlyCharWearVec;

typedef struct KlyCharacter {
    uint64_t seed;            /* placement of procedural skin features */
    KlyCharShape shape;
    KlyCharAnatomy anatomy;
    KlyCharSkin skin;
    KlyCharHair hair;
    KlyCharEyes eyes;
    KlyCharLimb limbs[KLY_CHAR_LIMB_COUNT];
    KlyCharAccessories accessories;
    KlyCharGarmentVec garments; /* any order; drawn by layer */
    KlyCharPartVec parts;     /* at most one per id; conflicts resolved by kly_char_sanitize */
    KlyCharWearVec wear;      /* any order; drawn by the item's layer */
    int32_t shading;          /* KlyCharShading */
    /* This character may appear without clothing when the project and the
     * player allow nudity. Default false. */
    bool nudity;
    bool cover_top;           /* the underwear layer includes a top */
    /* Bake shape parameters that can be live morphs as morph targets
     * (weights in KlyCharMorph.weight) instead of into the rest mesh. */
    bool live_morphs;
    /* Animate on a skeleton with bone-aligned rest orientations
     * (KLY_CHAR_REST_BONE_ALIGNED, kly/char_anim.h) instead of identity
     * rests. A rig choice of the game: the body is the same. */
    bool aligned_rest;
} KlyCharacter;

/* Reflected component id (set by kly_char_register). */
extern KlyTypeId KlyCharacter__kly_type;

/* Registers KlyCharacter and its nested types in a registry (idempotent). */
KlyTypeId kly_char_register_types(KlyTypeRegistry *types);
/* Registers KlyCharacter and KlyCharacterAsset with an ECS (idempotent). */
KlyId kly_char_register(KlyEcs *ecs);

/* Defaults (constants; nothing derived from presentation). Frees nothing:
 * call on uninitialised memory. */
void kly_char_init(KlyCharacter *c);
void kly_char_fini(KlyCharacter *c);
void kly_char_copy(KlyCharacter *dst, const KlyCharacter *src); /* dst initialised */
bool kly_char_equal(const KlyCharacter *a, const KlyCharacter *b);
uint64_t kly_char_hash(const KlyCharacter *c);

/* ---- gates ---- */

typedef struct KlyCharGates {
    bool project_nudity;    /* the project allows nudity at all */
    bool player_nudity;     /* the player opted in (setting "content.nudity") */
    bool young_ages;        /* the project allows ages below the adult range */
    bool chest_form_needs_nudity; /* treat chest form as gated detail too */
    KlyCharCover cover;     /* when anatomy is not baked */
} KlyCharGates;

/* Everything off, smooth cover. */
KlyCharGates kly_char_gates_default(void);
bool kly_char_is_adult(const KlyCharacter *c);
/* Chest form can be shown (adult; and nudity when chest_form_needs_nudity). */
bool kly_char_chest_allowed(const KlyCharacter *c, const KlyCharGates *g);
/* Genitals and chest detail can be baked: adult, project, player, character. */
bool kly_char_nudity_allowed(const KlyCharacter *c, const KlyCharGates *g);
/* Clamps every value into range (non-finite values become defaults),
 * validates choices, clamps age to the gated range and clears anatomy on
 * bodies below the adult age. Returns the number of corrections. */
uint32_t kly_char_sanitize(KlyCharacter *c, const KlyCharGates *g);

/* ---- the parts and wear library ----
 *
 * What parts (parts/<id>.kpb, "KCP2") and wear items (wear/<id>.kwear,
 * "KCW1") are installed, read from each file's header and META chunk only
 * (docs/character-formats.md). A library scans one or more directories,
 * usually the project's cooked .klyto/cooked/character first and the
 * install's share/klytotech/character second; an id found again in a later
 * directory is skipped. Corrupt files, wrong magic or version, and files
 * built for another core base are skipped with one warning each. Parts and
 * wear are listed in id order (bytewise), whatever the directory order. */

#define KLY_CHAR_LABEL_MAX 64
#define KLY_CHAR_PART_RINGS_MAX 8
#define KLY_CHAR_RING_NAME_MAX 24
#define KLY_CHAR_PART_CONFLICTS_MAX 16
#define KLY_CHAR_PART_PARAM_NAME_MAX 32
#define KLY_CHAR_WEAR_TEXT_MAX 128
#define KLY_CHAR_WEAR_FILE_MAX 64

typedef enum KlyCharPartKind {
    KLY_CHAR_PART_REPLACE, /* removes the far side of its rings and takes their place */
    KLY_CHAR_PART_ADDON,   /* bound to the body's surface */
    KLY_CHAR_PART_KIND_COUNT
} KlyCharPartKind;

typedef enum KlyCharWearKind {
    KLY_CHAR_WEAR_CLOTHING,
    KLY_CHAR_WEAR_HAIR,
    KLY_CHAR_WEAR_EYEBROWS,
    KLY_CHAR_WEAR_EYELASHES,
    KLY_CHAR_WEAR_KIND_COUNT
} KlyCharWearKind;

typedef struct KlyCharPartParam {
    char name[KLY_CHAR_PART_PARAM_NAME_MAX]; /* "point", "length", "curl" */
    float min, max, def;                     /* min < max, def within */
} KlyCharPartParam;

typedef struct KlyCharPartDesc {
    char id[KLY_CHAR_PART_ID_MAX];
    char label[KLY_CHAR_LABEL_MAX];
    uint8_t kind;     /* KlyCharPartKind */
    uint8_t mirror;   /* built on both sides (ears) */
    uint8_t material; /* 0: drawn with the skin; else its own material (KlyCharPart.color) */
    uint8_t has_color; /* the part file gives its own material's default colour */
    KlyVec3 color;     /* (sRGB) that colour */
    uint32_t ring_count, conflict_count, param_count;
    char rings[KLY_CHAR_PART_RINGS_MAX][KLY_CHAR_RING_NAME_MAX];
    /* part and wear ids this part can't be worn with (either side may list
     * it), and the creator's garment kinds as "garment_<id>" (garment_shoes) */
    char conflicts[KLY_CHAR_PART_CONFLICTS_MAX][KLY_CHAR_WEAR_ID_MAX];
    KlyCharPartParam params[KLY_CHAR_PART_PARAMS];
    uint64_t core_hash;
    const char *path; /* the file it was read from */
} KlyCharPartDesc;

typedef struct KlyCharWearDesc {
    char id[KLY_CHAR_WEAR_ID_MAX];
    char label[KLY_CHAR_LABEL_MAX];
    uint8_t kind;  /* KlyCharWearKind */
    uint8_t layer; /* drawing order, inner first (MakeHuman's z_depth) */
    char author[KLY_CHAR_WEAR_TEXT_MAX], licence[KLY_CHAR_WEAR_TEXT_MAX];
    /* texture files beside the .kwear file ("" = none) */
    char diffuse[KLY_CHAR_WEAR_FILE_MAX], normal[KLY_CHAR_WEAR_FILE_MAX], opacity[KLY_CHAR_WEAR_FILE_MAX];
    uint64_t core_hash;
    const char *path;
} KlyCharWearDesc;

typedef struct KlyCharLibrary KlyCharLibrary;

/* An empty library. */
KlyCharLibrary *kly_char_library_create(void);
/* Adds dir/parts/ *.kpb and dir/wear/ *.kwear. core_hash: the core base
 * the files must have been built for (0 = any). Returns how many items it
 * added; a missing directory adds none. */
uint32_t kly_char_library_scan(KlyCharLibrary *lib, const char *dir, uint64_t core_hash);
/* create, then scan each directory in order. */
KlyCharLibrary *kly_char_library_open(const char *const *dirs, uint32_t dir_count, uint64_t core_hash);
/* A project's own parts and wear, compiled by the editor from their sources
 * under assets/ (or by klyto-charbase --base DIR --parts/--wear SRC --out
 * DIR): a library folder (parts/, wear/) inside the cooked character
 * folder, <cooked>/character/project, listed before the rest (an id there
 * wins), with every item's author and licence (licences.txt) and a credit
 * line each (credits.txt) that a game build adds to its licences and
 * credits. */
#define KLY_CHAR_PROJECT_ITEMS_DIR "project"
#define KLY_CHAR_PROJECT_LICENCES_FILE "licences.txt"
#define KLY_CHAR_PROJECT_CREDITS_FILE "credits.txt"
/* The editor's and klyto-build's record of what they compiled (source
 * paths, fingerprints): kept in .klyto/cooked, never shipped in a game. */
#define KLY_CHAR_PROJECT_STATE_FILE "sources.kdl"

void kly_char_library_close(KlyCharLibrary *lib);

uint32_t kly_char_library_part_count(const KlyCharLibrary *lib);
const KlyCharPartDesc *kly_char_library_part(const KlyCharLibrary *lib, uint32_t index);
const KlyCharPartDesc *kly_char_library_find_part(const KlyCharLibrary *lib, const char *id);
uint32_t kly_char_library_wear_count(const KlyCharLibrary *lib);
const KlyCharWearDesc *kly_char_library_wear(const KlyCharLibrary *lib, uint32_t index);
const KlyCharWearDesc *kly_char_library_find_wear(const KlyCharLibrary *lib, const char *id);
/* Whether a part and another part or wear item can't be worn together:
 * either part lists the other id. */
bool kly_char_library_conflict(const KlyCharLibrary *lib, const char *part_id, const char *other_id);
/* Whether a part can't be worn with one of the creator's garment kinds: it
 * lists "garment_<id>" (kly_char_garment_id: "garment_shoes"). */
bool kly_char_library_conflict_garment(const KlyCharLibrary *lib, const char *part_id, KlyCharGarmentKind kind);

/* The header and META chunk of a part or wear file (all the library
 * reads), appended to out. klyto-charbase appends the geometry chunks;
 * tests write files with nothing more. d->path and the counts beyond
 * the arrays are ignored. */
void kly_char_part_write_head(const KlyCharPartDesc *d, KlyStrBuf *out);
void kly_char_wear_write_head(const KlyCharWearDesc *d, KlyStrBuf *out);

/* An id the description can hold: 1 to max - 1 bytes of a-z, 0-9 and '_',
 * NUL-terminated within max. */
bool kly_char_id_valid(const char *id, uint32_t max);

/* kly_char_sanitize, plus what needs the library: part parameters clamped
 * to their declared ranges (unused ones zeroed) and conflicts resolved (a
 * part conflicting with an earlier part is dropped; a wear item
 * conflicting with a part is dropped, and so is a garment of a kind a part
 * conflicts with). Without a library (NULL) parts and
 * wear only lose malformed and repeated ids, non-finite values and
 * colours outside 0..1. Ids the library doesn't have are kept. */
uint32_t kly_char_sanitize_with_library(KlyCharacter *c, const KlyCharGates *g, const KlyCharLibrary *lib);

/* Parts and wear on a description. Adding a part gives it its declared
 * defaults and the default part colour and removes the parts, wear and
 * garments it conflicts with (the newest choice wins); adding a wear item removes
 * the parts it conflicts with. Adding fails for an id the library
 * doesn't have or one already there. */
#define KLY_CHAR_PART_COLOR_DEFAULT { 0.78f, 0.72f, 0.62f }
int32_t kly_char_find_part(const KlyCharacter *c, const char *id); /* index in c->parts, or -1 */
int32_t kly_char_find_wear(const KlyCharacter *c, const char *id);
bool kly_char_add_part(KlyCharacter *c, const KlyCharLibrary *lib, const char *id);
bool kly_char_add_wear(KlyCharacter *c, const KlyCharLibrary *lib, const char *id);
bool kly_char_remove_part(KlyCharacter *c, const char *id);
bool kly_char_remove_wear(KlyCharacter *c, const char *id);

/* Registers the player-level setting "content.nudity" (bool, default
 * false, category "Content"). A game whose project disallows nudity
 * should not register it. Returns false if it exists. */
bool kly_char_register_settings(KlySettings *s);
/* Gates from the project flags and the player's setting. */
KlyCharGates kly_char_gates_from_settings(const KlySettings *s, bool project_nudity, bool young_ages);

/* ---- parameter metadata (for creator UIs) ---- */

typedef struct KlyCharParamInfo {
    const char *id;           /* field name: "hip_width" */
    const char *label;        /* geometry-descriptive: "Hip width" */
    const char *label_min, *label_max; /* ends of the slider */
    const char *path;         /* reflected path in KlyCharacter: "shape.hip_width" */
    KlyCharGroup group;
    float min, max, def;      /* range and constant default */
    uint32_t flags;           /* KlyCharParamFlags */
    uint32_t offset;          /* byte offset of the float in KlyCharacter */
} KlyCharParamInfo;

uint32_t kly_char_param_count(void);
const KlyCharParamInfo *kly_char_param_info(uint32_t index);
int32_t kly_char_param_find(const char *id); /* -1 if unknown */
const char *kly_char_group_label(KlyCharGroup g);
/* Range under the gates (age: KLY_CHAR_MIN_AGE.. only with young_ages). */
void kly_char_param_range(uint32_t index, const KlyCharGates *g, float *min, float *max);
/* Whether the parameter is usable now (false: show it disabled/hidden). */
bool kly_char_param_available(const KlyCharacter *c, uint32_t index, const KlyCharGates *g);
float kly_char_get(const KlyCharacter *c, uint32_t index);
/* Clamps into the gated range. Gated parameters that are unavailable are
 * left untouched and false is returned. Setting age below the adult age
 * clears the anatomy. Touches no other parameter. */
bool kly_char_set(KlyCharacter *c, uint32_t index, float value, const KlyCharGates *g);

typedef struct KlyCharChoiceOption { const char *id, *label; } KlyCharChoiceOption;

typedef struct KlyCharChoiceInfo {
    const char *id, *label, *path;
    KlyCharGroup group;
    uint32_t flags;           /* KlyCharParamFlags (gating) */
    const KlyCharChoiceOption *options;
    uint32_t option_count;
    int32_t def;
    uint32_t offset;          /* byte offset of the int32 in KlyCharacter */
} KlyCharChoiceInfo;

uint32_t kly_char_choice_count(void);
const KlyCharChoiceInfo *kly_char_choice_info(uint32_t index);
int32_t kly_char_choice_find(const char *id);
int32_t kly_char_get_choice(const KlyCharacter *c, uint32_t index);
bool kly_char_set_choice(KlyCharacter *c, uint32_t index, int32_t value, const KlyCharGates *g);
bool kly_char_choice_available(const KlyCharacter *c, uint32_t index, const KlyCharGates *g);

/* On/off options (bool fields) and colour fields (sRGB KlyVec3). */
typedef struct KlyCharToggleInfo {
    const char *id, *label, *path;
    KlyCharGroup group;
    uint32_t flags;           /* KlyCharParamFlags (gating) */
    bool def;
    uint32_t offset;          /* byte offset of the bool in KlyCharacter */
} KlyCharToggleInfo;
uint32_t kly_char_toggle_count(void);
const KlyCharToggleInfo *kly_char_toggle_info(uint32_t index);
bool kly_char_get_toggle(const KlyCharacter *c, uint32_t index);
bool kly_char_set_toggle(KlyCharacter *c, uint32_t index, bool value, const KlyCharGates *g);

typedef struct KlyCharColorInfo {
    const char *id, *label, *path;
    KlyCharGroup group;
    KlyVec3 def;
    uint32_t offset;          /* byte offset of the KlyVec3 in KlyCharacter */
} KlyCharColorInfo;
uint32_t kly_char_color_count(void);
const KlyCharColorInfo *kly_char_color_info(uint32_t index);
/* Garment metadata: id, label, layer (0 underwear, 1 base, 2 outer). */
const char *kly_char_garment_id(KlyCharGarmentKind k);
const char *kly_char_garment_label(KlyCharGarmentKind k);
uint32_t kly_char_garment_layer(KlyCharGarmentKind k);
void kly_char_add_garment(KlyCharacter *c, KlyCharGarmentKind k, KlyVec3 color);

/* A random character (creators' "randomize"): every value is drawn from
 * its own stream (seed + the value's id), independently of every other;
 * nothing is conditioned on presentation. `groups` is a bit set of
 * (1u << KlyCharGroup) to redraw (0 = all); the rest is kept. Gated
 * values are drawn only where available, ages stay in the gated range
 * (mostly adult), and the character's nudity permission and limb
 * differences are never changed. Deterministic. */
#define KLY_CHAR_RANDOM_ALL 0xFFFFFFFFu
void kly_char_randomize(KlyCharacter *c, const KlyCharGates *g, uint64_t seed, uint32_t groups);

/* ARKit-style expression blend shapes, always live morph targets. */
#define KLY_CHAR_EXPRESSION_COUNT 52
const char *kly_char_expression_name(uint32_t index); /* "eyeBlinkLeft" ... */
int32_t kly_char_expression_find(const char *name);

/* ---- skin and hair colour ---- */

/* Skin tone: `tone` 0..1 walks a curve through measured skin colour
 * (CIELAB lightness ~74 down to ~24, with the hue angle and chroma of
 * measured skin) reparameterised by arc length in Oklab, so equal steps
 * look equally different. The undertone shifts hue and chroma in Oklab. */
KlyVec3 kly_char_skin_lab(float tone, KlyCharUndertone undertone, float strength); /* CIELAB D65 */
KlyVec3 kly_char_skin_srgb(float tone, KlyCharUndertone undertone, float strength); /* 0..1 */
/* Natural hair colour from melanin (eumelanin amount), redness
 * (pheomelanin share) and gray, or the dye colour. sRGB 0..1. */
KlyVec3 kly_char_hair_srgb(const KlyCharHair *h);
/* CIELAB <-> sRGB (D65), shared with tests and tools. */
KlyVec3 kly_char_lab_to_srgb(KlyVec3 lab);
KlyVec3 kly_char_srgb_to_lab(KlyVec3 srgb);

/* ---- the base ---- */

typedef struct KlyCharBase KlyCharBase;

void kly_char_base_free(KlyCharBase *b);
/* The base files' names in their directory: the core, anatomy and young
 * ages files (humanoid.kcbase, humanoid_anatomy.kcbase,
 * humanoid_young.kcbase). */
extern const char *const kly_char_base_file_names[3];
/* The directory holding the base files: the project's cooked files
 * (<project_root>/.klyto/cooked/character), else $KLY_CHAR_BASE_DIR, else
 * install_dir (the install's share/klytotech/character); false if none
 * has the core file. Any argument may be NULL. */
bool kly_char_base_find(const char *project_root, const char *install_dir, char *dir, size_t cap);
/* The three files' bytes (anatomy and young empty when not loaded). */
typedef KlyVec(uint8_t) KlyCharBytes;
bool kly_char_base_save(const KlyCharBase *b, KlyCharBytes *core, KlyCharBytes *anatomy, KlyCharBytes *young);
bool kly_char_base_write(const KlyCharBase *b, const char *core_path, const char *anatomy_path, const char *young_path);
/* Loads a core file (validated; corrupt input fails cleanly). */
KlyCharBase *kly_char_base_load(const void *data, size_t size);
KlyCharBase *kly_char_base_read(const char *path);
/* Adds the anatomy targets (validated against the core). Bakes ask for
 * them only when nudity or chest form is allowed. */
bool kly_char_base_load_anatomy(KlyCharBase *b, const void *data, size_t size);
bool kly_char_base_has_anatomy(const KlyCharBase *b);
/* Adds the young ages' targets (validated against the core). Bakes ask
 * for them only for ages below 11 (KlyCharGates.young_ages). */
bool kly_char_base_load_young(KlyCharBase *b, const void *data, size_t size);
bool kly_char_base_has_young(const KlyCharBase *b);
uint64_t kly_char_base_hash(const KlyCharBase *b);

typedef struct KlyCharBaseInfo {
    uint32_t vertex_count;    /* welded body vertices */
    uint32_t helper_count;    /* hidden helper vertices (eyes, teeth, ...: summed, not rendered) */
    uint32_t face_count;      /* quads of the template */
    uint32_t triangle_count;
    uint32_t joint_count;
    uint32_t target_count;    /* morph targets in the core */
    uint32_t anatomy_target_count;
    uint32_t young_target_count;
    uint64_t source_hash;     /* of the inputs the tool compiled it from */
    uint32_t version;
} KlyCharBaseInfo;
void kly_char_base_info(const KlyCharBase *b, KlyCharBaseInfo *out);

/* Standard skeleton, parents before children. Names follow the common
 * humanoid convention used by retargeting tools (Hips, Spine, Spine1,
 * Spine2, Neck, Head, LeftShoulder, LeftArm, LeftForeArm, LeftHand,
 * LeftHandThumb1..3, ..., LeftUpLeg, LeftLeg, LeftFoot, LeftToeBase), with
 * Root at the floor, Jaw and LeftEye/RightEye. A bake's skeleton may add
 * the hair rig's strand joints after these ("HairStrand<s>_<k>", children
 * of Head; KlyCharBake.strands). */
uint32_t kly_char_joint_count(void);
const char *kly_char_joint_name(uint32_t joint);
int32_t kly_char_joint_parent(uint32_t joint);
int32_t kly_char_joint_find(const char *name);

/* ---- baking ---- */

typedef struct KlyCharBakeOptions {
    KlyCharGates gates;
    uint32_t texture_size;    /* skin texture side, power of two; 0 = 1024 */
    bool no_textures;         /* skip textures (materials keep flat colours) */
    /* A bake while a slider is dragged: the morph targets (expressions,
     * their correctives, live shapes), the garment corrective and the fit
     * of bend correctives whose inputs changed are left to
     * kly_char_baker_refine. Meanwhile the morphs are the last bake's
     * where the output vertex layout is unchanged (their deltas made on
     * that body), else they are there without deltas (count 0); their
     * names, kinds, weights, drivers and the live shapes' joint and
     * collider deltas are the full bake's either way, and so is
     * everything else. */
    bool interactive;
} KlyCharBakeOptions;

/* glTF-style joint: local rest transform relative to the parent and the
 * inverse bind matrix (model space -> joint space at rest). */
typedef struct KlyCharJoint {
    const char *name;
    int32_t parent;           /* -1 for the root */
    KlyTransform local;
    KlyMat4 inverse_bind;
    KlyVec3 position;         /* model space at rest */
    KlyVec3 tail;             /* bone tip in the joint's own space (IK, stretch-to) */
} KlyCharJoint;

typedef enum KlyCharMorphKind {
    KLY_CHAR_MORPH_EXPRESSION, /* ARKit set, weight 0 at rest */
    KLY_CHAR_MORPH_SHAPE,      /* a live body/face parameter target */
    KLY_CHAR_MORPH_CORRECTIVE, /* driven by other morphs (drivers): in-betweens, combinations */
    KLY_CHAR_MORPH_POSE,       /* driven by the pose (the runtime's secondary motion): "legsPress" */
} KlyCharMorphKind;

/* Sparse morph target (maps to a glTF sparse accessor): deltas for the
 * listed vertices of the baked mesh, indices ascending. */
typedef struct KlyCharMorph {
    const char *name;          /* expression name, or "<param>+" / "<param>-" */
    KlyCharMorphKind kind;
    int32_t param;             /* shape: parameter index; -1 otherwise */
    float weight;              /* current weight (shape targets) */
    uint32_t count;
    const uint32_t *indices;
    const KlyVec3 *positions;  /* deltas */
    const KlyVec3 *normals;    /* deltas */
    /* deltas of the tangents (xyz; NULL: none): a live shape turns the
     * hair's strands with the surface (the hair shader's strand is the
     * tangent frame's), other vertices' are zero */
    const KlyVec3 *tangents;
    /* KLY_CHAR_MORPH_CORRECTIVE: its weight is the product over its
     * drivers (indices of plain morphs of the same bake) of each driver's
     * weight (clamped to 0..1) through a hat: 0 at and below lo, 1 at
     * peak, 0 at and above hi (hi 0 = 1); peak 0 passes the weight. The
     * same as kly/anim_mesh.h's driven targets, which bakes map to. */
    uint32_t driver_count;
    int32_t drivers[2];
    float driver_lo[2], driver_peak[2], driver_hi[2];
    /* KLY_CHAR_MORPH_SHAPE: what the target does at full weight to the rest
     * of the hair rig (joint_deltas and tail_deltas: joint_count entries,
     * bake space, zero for the standard skeleton) and to the colliders
     * (collider_deltas: collider_count entries, a, b, ra and rb as deltas):
     * the change a re-bake at full weight measures on the displaced body.
     * The secondary motion blends them with the live weights (linearly, as
     * the mesh blends the morphs), so strands, strand joints and colliders
     * follow live shapes. NULL when the target moves none of them. */
    const KlyVec3 *joint_deltas, *tail_deltas;
    const struct KlyCharCollider *collider_deltas;
} KlyCharMorph;

/* The most textures a bake carries (KlyCharBake.texture_count). */
#define KLY_CHAR_MAX_TEXTURES 32

typedef struct KlyCharTexture {
    const char *name;
    uint32_t width, height, mip_count;
    const uint8_t *pixels;     /* RGBA8, all mips largest first, tightly packed */
    uint64_t size;
    uint64_t hash;             /* content hash: re-upload only when it changes */
    bool linear;               /* data (a normal or ORM map: upload as UNORM), not sRGB colour */
} KlyCharTexture;

/* A renderer material plus the textures it samples (indices into
 * textures, -1 = none): base colour (sRGB), a tangent-space normal map
 * (xyz * 0.5 + 0.5, x along u, y along v) and an ORM map (R occlusion, G
 * roughness and B metallic, multiplying desc.roughness and desc.metallic,
 * glTF's channels). desc's texture indices are KLY_BINDLESS_NONE: the
 * uploader sets them (kly_char_material_desc). */
typedef struct KlyCharMaterial {
    const char *name;          /* "skin", "eyes", "mouth", "hair", "hair.cards", "hair.locks", "garment.pants", ... */
    KlyMaterialDesc desc;
    int32_t texture;
    int32_t normal_texture, orm_texture;
} KlyCharMaterial;

/* m's renderer material with the bake's textures bound: bindless[i] is
 * texture i's bindless index (KLY_BINDLESS_NONE: not uploaded), count the
 * entries. Sets the base colour, normal, metal-rough and occlusion
 * textures and their texture_mask bits; a material whose base colour
 * texture isn't there draws a neutral colour instead. */
KlyMaterialDesc kly_char_material_desc(const KlyCharMaterial *m, const uint32_t *bindless, uint32_t count);

/* A strand of the hair rig (long styles): joints [first_joint,
 * first_joint + joint_count), each the parent of the next, the first a
 * child of Head; or a part's chain (a tail: up to 8 joints, the first a
 * child of the joint the part hangs from). The runtime simulates them
 * (kly/char_anim.h). */
typedef struct KlyCharStrand {
    uint32_t first_joint, joint_count;
    float radius;              /* the strand's thickness against colliders */
    float stiffness;           /* pull to the styled shape per step; 0 = the simulation's (short guides, a bun: stiffer) */
    bool part;                 /* a part's chain (a tail): simulated whether or not hair is (KlyCharSecondaryDesc.no_hair) */
} KlyCharStrand;

typedef enum KlyCharColliderKind {
    KLY_CHAR_COLLIDER_HAIR, /* head, neck, shoulders, upper back: what hair rests on */
    KLY_CHAR_COLLIDER_LEG,  /* thigh, shin, foot or toes, fitted to the skin (leg contact) */
    KLY_CHAR_COLLIDER_ARM,  /* upper arm, forearm or hand (hair rests on and slides off them) */
} KlyCharColliderKind;

/* A round cone of the body measured on the bake, moving with `joint`:
 * from a (radius ra) to b (radius rb), bake space at rest. */
typedef struct KlyCharCollider {
    uint32_t kind;             /* KlyCharColliderKind */
    int32_t joint;
    KlyVec3 a, b;
    float ra, rb;
} KlyCharCollider;

/* A level of detail of a material's submesh: coarser triangles over the
 * same vertices (KlyCharBake.lod_submeshes). */
typedef struct KlyCharLodSubmesh {
    KlySubmesh submesh; /* its indices (after index_count), its material */
    uint32_t level;     /* 1 farther, 2 farthest */
} KlyCharLodSubmesh;

typedef struct KlyCharBake {
    uint32_t vertex_count;
    const KlyVec3 *positions, *normals;
    const KlyVec4 *tangents;
    const KlyVec2 *uvs;
    /* COLOR_0: white but on hair, where it is the hair shader's data (r
     * occlusion, g painted value and b the highlight's shift, 0.5
     * neutral, a coverage); NULL on stand-ins */
    const KlyVec4 *colors;
    const uint16_t (*joints)[4];  /* JOINTS_0 */
    const float (*weights)[4];    /* WEIGHTS_0, sum 1 */
    uint32_t index_count;
    const uint32_t *indices;      /* triangles, counter-clockwise front faces */
    const KlySubmesh *submeshes;  /* one per material in use */
    uint32_t submesh_count;
    const KlyCharJoint *joints_desc;
    uint32_t joint_count;
    const KlyCharMorph *morphs;
    uint32_t morph_count;
    const KlyCharMaterial *materials;
    uint32_t material_count;
    const KlyCharTexture *textures;
    uint32_t texture_count;
    const KlyCharStrand *strands; /* hair rig (joints after the standard skeleton) */
    uint32_t strand_count;
    const KlyCharCollider *colliders;
    uint32_t collider_count;
    KlyAabb bounds;
    bool anatomy;                 /* anatomy detail was baked */
    bool chest_form;              /* chest form was applied */
    /* Presentation only. After a weight-only update with live shapes
     * (KLY_CHAR_DIRTY_CREASES), the garment vertices that can sit in a
     * crease are pushed out again on the body at the live weights, where a
     * re-bake at those weights puts them; crease_rest holds, for each of
     * the crease_count vertices crease_indices lists, the rest position
     * that the morphs at the bake's weights carry there (write them into
     * the mesh: kly_char_bake_apply_creases). Empty after any other update
     * (its morphs are made at its weights). Nothing the simulation reads
     * depends on them. */
    uint32_t crease_count;
    const uint32_t *crease_indices;
    const KlyVec3 *crease_rest;
    /* Levels of detail of the sculpted hair (its mass and locks) and the
     * shoes (every second and fourth section, row and column): at level
     * 1 and 2 (the head small in the view, smaller) each listed submesh is
     * drawn instead of its material's own one, and the hair's small locks
     * ("hair.tips") not at all at level 2. Their indices follow the
     * submeshes' in `indices` (index_count counts only those); consumers
     * that ignore them draw full detail (kly_char_bake_anim_mesh_lod). */
    const KlyCharLodSubmesh *lod_submeshes;
    uint32_t lod_submesh_count;
    /* Rest centre of rotation per vertex (vertex_count entries; NULL: none)
     * for KLY_SKINNING_CENTER_OF_ROTATION: the anim meshes made from the
     * bake carry them (KlyAnimMeshDesc.centers). Presentation only. */
    const KlyVec3 *centers;
} KlyCharBake;

/* What the last update changed (re-upload only those). */
typedef enum KlyCharDirty {
    KLY_CHAR_DIRTY_POSITIONS = 1u << 0, /* positions, normals, tangents, bounds */
    KLY_CHAR_DIRTY_TOPOLOGY = 1u << 1,  /* vertex/index counts or order, uvs, weights */
    KLY_CHAR_DIRTY_SKELETON = 1u << 2,
    KLY_CHAR_DIRTY_MORPHS = 1u << 3,
    KLY_CHAR_DIRTY_MATERIALS = 1u << 4,
    KLY_CHAR_DIRTY_TEXTURES = 1u << 5,
    /* Only the weights of live shape morphs changed (targets unchanged):
     * set them on the existing mesh instead of re-uploading it. */
    KLY_CHAR_DIRTY_MORPH_WEIGHTS = 1u << 6,
    /* With MORPH_WEIGHTS: the garments in creases were pushed out again at
     * the new weights (KlyCharBake.crease_rest; presentation only). */
    KLY_CHAR_DIRTY_CREASES = 1u << 7,
} KlyCharDirty;

typedef struct KlyCharBaker KlyCharBaker;

/* The base must outlive the baker. */
KlyCharBaker *kly_char_baker_create(const KlyCharBase *base);
void kly_char_baker_destroy(KlyCharBaker *bk);
/* Bakes `c` (sanitised copy) and returns KlyCharDirty flags relative to the
 * previous bake (everything on the first). The result stays valid until
 * the next update or destroy. */
uint32_t kly_char_baker_update(KlyCharBaker *bk, const KlyCharacter *c, const KlyCharBakeOptions *opt);
const KlyCharBake *kly_char_baker_result(const KlyCharBaker *bk);
/* Runs the bake's parallel stages on a job system (NULL: the calling thread
 * only, the default). Results are the same bytes on any number of workers;
 * the system must outlive the baker or be unset first. */
typedef struct KlyJobSystem KlyJobSystem;
void kly_char_baker_set_jobs(KlyCharBaker *bk, KlyJobSystem *jobs);
/* The wear library the baker reads the description's wear items from
 * (NULL: none, the default; items are then left out). Each item's file
 * and textures are read when first worn and kept while the library is
 * set; the library must outlive the baker or be unset first. Setting it
 * makes the next update a full one. */
void kly_char_baker_set_library(KlyCharBaker *bk, const KlyCharLibrary *lib);
/* Whether the last update was interactive and left its refinement to do. */
bool kly_char_baker_pending(const KlyCharBaker *bk);
/* Completes an interactive bake: afterwards the result is byte for byte the
 * full bake of the same description (on any number of workers) and the
 * return value has KLY_CHAR_DIRTY_MORPHS when the morphs changed (0 when
 * nothing was pending). With a job system and wait false the work runs in
 * the background: the first call starts it and returns 0, later calls
 * return 0 until it is done and then land it (the result is only replaced
 * inside this call). Without a job system, or with wait, it runs to the
 * end in the call. The next update, set_jobs or destroy drops a refinement
 * that is still running (the update then decides again). */
uint32_t kly_char_baker_refine(KlyCharBaker *bk, bool wait);
/* Hash of the whole result (geometry, skeleton, morphs, materials, textures). */
uint64_t kly_char_bake_hash(const KlyCharBake *b);
/* Static-mesh view (no skinning) for the zone/static path. */
KlyMeshData kly_char_bake_mesh(const KlyCharBake *b);
int32_t kly_char_bake_find_morph(const KlyCharBake *b, const char *name);
int32_t kly_char_bake_find_material(const KlyCharBake *b, const char *name);
/* Applies morph weights (count = morph_count) to the positions on the CPU,
 * for tests and tools; out holds vertex_count positions. With weights NULL
 * (the bake's own) the garments in creases are at crease_rest. */
void kly_char_bake_apply_morphs(const KlyCharBake *b, const float *weights, KlyVec3 *out);
/* Effective weight of morph i for weights (morph_count entries, NULL =
 * each morph's own weight): corrective morphs from their drivers. */
float kly_char_bake_morph_weight(const KlyCharBake *b, const float *weights, uint32_t i);

/* ---- stand-ins ----
 * A proxy bake for when no base is available yet (a runtime loading it in
 * the background): a capsule per bone, each skinned rigidly to it, on the
 * standard skeleton at the base's rest joints for this character's
 * presentation and height (a table generated from the base), one flat
 * skin material, no morphs or textures. Needs no base; well under a
 * millisecond. The result stays valid until the next update or destroy. */
typedef struct KlyCharProxy KlyCharProxy;
KlyCharProxy *kly_char_proxy_create(void);
void kly_char_proxy_destroy(KlyCharProxy *p);
const KlyCharBake *kly_char_proxy_update(KlyCharProxy *p, const KlyCharacter *c, const KlyCharGates *g);

/* ---- .kchar files ----
 *
 *   kchar version=2
 *   character seed=0x2a nudity=#false ... {
 *       shape presentation=0.0 height=1.72 ...
 *       anatomy ...; skin ...; hair ...; eyes ...; limbs ...; accessories ...
 *       garments { - kind="pants" { color ... } }
 *       parts { - id="horns" { params 0.6 0.3 0.0 0.0; color 0.78 0.72 0.62 } }
 *       wear { - id="shirt01" { tint 1.0 1.0 1.0 } }
 *   }
 *
 * Older files are read too: version 1 had no parts and wear, and a
 * pointed ear shape (shape.ear_point > 0, written by version 1 and by
 * version 2 files of earlier releases) becomes the part "ears_pointed"
 * with its value as the part's `point` parameter (unless the file names
 * the part already); the shape itself is retired (always 0, no longer
 * written).
 *
 * Writing is deterministic (same description, same bytes) and reading is
 * fuzz-tested: unknown entries are skipped with a warning, values are
 * clamped and gated (kly_char_sanitize with default gates plus
 * young_ages from the caller). Readers replace the whole description: `c`
 * must be initialised (kly_char_init); on failure it holds the defaults. */
void kly_char_write_kdl(const KlyCharacter *c, KlyStrBuf *out);
bool kly_char_read_kdl(KlyCharacter *c, KlyStr text, const KlyCharGates *g, KlyStrBuf *warnings);
bool kly_char_save(const KlyCharacter *c, const char *path);
bool kly_char_load(KlyCharacter *c, const char *path, const KlyCharGates *g, KlyStrBuf *warnings);

/* ---- .kchar as an asset ----
 * kly_char_register_importer adds the "character" asset type (.kchar) to
 * the asset database (call before opening one; the runtime, the editor and
 * the example generator do) and returns it (a KlyAssetType). Cooked files
 * (kind KLY_COOKED_CHARACTER) hold the canonical text. */
#define KLY_COOKED_CHARACTER 0x52414843u /* 'CHAR' */
int kly_char_register_importer(void);
bool kly_char_read_cooked(KlyCharacter *c, const void *data, size_t size, const KlyCharGates *g, KlyStrBuf *warnings);

/* An entity whose KlyCharacter comes from a .kchar asset: the runtime
 * fills KlyCharacter from it when the entity has none, and again when the
 * asset is re-cooked (hot reload) while the entity's character is still
 * the one it loaded (`loaded` = kly_char_hash of that description; edits
 * made in game since, such as a player's changes, are kept). */
#define KLY_CHARACTER_ASSET_FIELDS(F)       \
    F(uint64_t, asset, KLY_ASSET_REF_OF("kchar")) \
    F(uint64_t, loaded, KLY_READ_ONLY)
KLY_COMPONENT(KlyCharacterAsset, KLY_CHARACTER_ASSET_FIELDS)

/* Shader-graph materials (.kmat asset GUIDs, kly/material.h) per region of
 * a character; 0 keeps the character's own stylized material for that
 * region (the skin with its baked texture, wrap and toon bands). A region
 * covers the baked materials kly_char_material_slot maps to it: skin,
 * eyes, mouth (inner mouth), teeth, tongue, hair (head hair, brows, facial
 * and body hair), garments (every garment layer) and accessories (the
 * rest: glasses, jewellery). The runtime draws each covered material with
 * the slot's graph and parameter block, and swaps them live when the
 * component or the .kmat changes. */
#define KLY_CHARACTER_MATERIALS_FIELDS(F)   \
    F(uint64_t, skin, KLY_ASSET_REF_OF("kmat")) \
    F(uint64_t, eyes, KLY_ASSET_REF_OF("kmat")) \
    F(uint64_t, mouth, KLY_ASSET_REF_OF("kmat")) \
    F(uint64_t, teeth, KLY_ASSET_REF_OF("kmat")) \
    F(uint64_t, tongue, KLY_ASSET_REF_OF("kmat")) \
    F(uint64_t, hair, KLY_ASSET_REF_OF("kmat")) \
    F(uint64_t, garments, KLY_ASSET_REF_OF("kmat")) \
    F(uint64_t, accessories, KLY_ASSET_REF_OF("kmat"))
KLY_COMPONENT(KlyCharacterMaterials, KLY_CHARACTER_MATERIALS_FIELDS)
/* Registers KlyCharacterMaterials with an ECS (idempotent). */
KlyId kly_char_materials_register(KlyEcs *ecs);
/* The slot's material for a baked material (KlyCharMaterial.name); 0 = none. */
uint64_t kly_char_material_slot(const KlyCharacterMaterials *m, const char *material);

KLY_EXTERN_C_END

#endif
