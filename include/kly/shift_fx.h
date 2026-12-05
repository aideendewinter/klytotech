/* Klytotech — world-shift blend effects (.kfx) and blend state.
 *
 * A shift effect is a small KDL asset:
 *
 *   kfx version=1
 *   composite "dissolve"            // crossfade, dissolve, radial-wipe, heat-haze,
 *                                   // or the name of a custom Slang composite
 *   duration 1.5                    // default when the shift gives none
 *   curve "t" {                     // drives the composite's t (default: 0 -> 1 linear)
 *       key 0 0 interp="smooth"     // time (0..1 of the duration), value; interp
 *       key 1 1                     // (linear, step, smooth) applies to the
 *   }                               // segment that starts at the key
 *   curve "strength" { key 0 0.02 } // extra composite parameters, in order
 *   post "Spirit" desaturate=0.6 distortion=0.1 { tint 0.6 0.7 1.0 }
 *   cue "sfx/shift_whoosh" at=0     // audio cues, fired once as time passes
 *   camera {
 *       shake { key 0 0; key 0.2 1 interp="smooth"; key 1 0 }
 *       fov { key 0 0; key 0.5 -8 interp="smooth"; key 1 0 }   // degrees added
 *   }
 *
 * Everything is fixed-size (no allocation) so effects copy by value.
 * Curves evaluate with plain float arithmetic from normalised simulation
 * time, so blends are deterministic. Writing is deterministic and parses
 * back to the same effect. */
#ifndef KLY_SHIFT_FX_H
#define KLY_SHIFT_FX_H

#include "kdl.h"
#include "math.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyWorld KlyWorld;

#define KLY_FX_NAME_MAX 48u
#define KLY_FX_MAX_KEYS 16u
#define KLY_FX_MAX_CURVES 8u
#define KLY_FX_MAX_POST 4u
#define KLY_FX_MAX_CUES 8u
#define KLY_FX_MAX_PARAMS 4u          /* extra curves handed to the composite */

typedef enum KlyFxComposite {
    KLY_FX_CROSSFADE,
    KLY_FX_DISSOLVE,
    KLY_FX_RADIAL_WIPE,               /* from the player outwards */
    KLY_FX_HEAT_HAZE,
    KLY_FX_CUSTOM,                    /* a project shader named by `composite` */
} KlyFxComposite;

typedef enum KlyCurveInterp {
    KLY_CURVE_LINEAR,
    KLY_CURVE_STEP,
    KLY_CURVE_SMOOTH,                 /* smoothstep between the two keys */
} KlyCurveInterp;

typedef struct KlyCurveKey {
    float time;                       /* 0..1 of the blend */
    float value;
    uint32_t interp;                  /* KlyCurveInterp, towards the next key */
} KlyCurveKey;

typedef struct KlyCurve {
    char name[KLY_FX_NAME_MAX];
    uint32_t key_count;
    KlyCurveKey keys[KLY_FX_MAX_KEYS]; /* sorted by time */
} KlyCurve;

/* Post-process applied to one world's view during the blend, scaled by the
 * blend: the destination's by t, the source's by 1 - t. */
typedef struct KlyFxPost {
    char world[KLY_FX_NAME_MAX];      /* world key */
    float desaturate;                 /* 0..1 */
    float distortion;
    KlyVec3 tint;                     /* multiplier; (1, 1, 1) = none */
} KlyFxPost;

typedef struct KlyFxCue {
    char name[64];                    /* audio asset or event name */
    float at;                         /* 0..1 of the blend */
} KlyFxCue;

typedef struct KlyShiftFx {
    char composite[KLY_FX_NAME_MAX];
    uint32_t builtin;                 /* KlyFxComposite from `composite` */
    float duration_s;                 /* 0 = none given */
    uint32_t curve_count;
    KlyCurve curves[KLY_FX_MAX_CURVES]; /* "t", then extra parameters in file order; "shake" and "fov" are camera curves */
    uint32_t post_count;
    KlyFxPost post[KLY_FX_MAX_POST];
    uint32_t cue_count;
    KlyFxCue cues[KLY_FX_MAX_CUES];   /* sorted by time */
} KlyShiftFx;

/* Composite by name ("crossfade", "dissolve", "radial-wipe", "heat-haze");
 * anything else is KLY_FX_CUSTOM. */
KlyFxComposite kly_fx_composite_from_name(const char *name);
const char *kly_fx_composite_name(KlyFxComposite c);

/* A built-in effect with a linear t curve and no extras. */
void kly_shift_fx_builtin(KlyFxComposite c, KlyShiftFx *out);
/* Parses a .kfx document. Errors go to err as "file:line: message". */
bool kly_shift_fx_parse(KlyStr text, const char *file, KlyShiftFx *out, KlyStrBuf *err);
void kly_shift_fx_write(const KlyShiftFx *fx, KlyStrBuf *out);
bool kly_shift_fx_load(const char *path, KlyShiftFx *out, KlyStrBuf *err);

/* Value at normalised time u (clamped to the first / last key); a curve
 * without keys is 0. */
float kly_curve_eval(const KlyCurve *c, float u);
const KlyCurve *kly_shift_fx_curve(const KlyShiftFx *fx, const char *name);
/* The named curve at u, or dflt when the effect has none ("t" defaults to u). */
float kly_shift_fx_eval(const KlyShiftFx *fx, const char *name, float u, float dflt);
/* Adds or replaces a curve (keys sorted on insert). False when full. */
bool kly_shift_fx_set_curve(KlyShiftFx *fx, const KlyCurve *c);

/* ---- blend state (what the renderer, audio and camera code read) ---- */

typedef struct KlyShiftBlend {
    uint32_t shift;                   /* KlyShift handle */
    KlyWorld *from, *to;
    float u;                          /* normalised time of the blend, 0..1 */
    float t;                          /* composite t (the "t" curve) */
    uint32_t composite;               /* KlyFxComposite */
    const char *shader;               /* composite name (custom shaders) */
    float params[KLY_FX_MAX_PARAMS];  /* extra curves, in file order */
    float shake;                      /* camera shake amount ("shake" curve, 0 if none) */
    float fov_offset_deg;             /* "fov" curve, 0 if none */
    const KlyFxPost *from_post, *to_post; /* NULL if the effect has none for that world */
} KlyShiftBlend;

/* Evaluates an effect at normalised time u (curves only; worlds and post
 * are filled by the shift system). */
void kly_shift_fx_blend(const KlyShiftFx *fx, float u, KlyShiftBlend *out);

/* A blend's camera curves applied to a view: the field of view (degrees,
 * the "fov" curve added, kept within 1..179) and the rotation turned by the
 * "shake" curve, up to 1.5 degrees per unit, from smooth noise over
 * `seconds` (the same time always shakes the same way). The game and the
 * Effects panel's preview both use it. */
void kly_shift_fx_camera(const KlyShiftBlend *b, double seconds, double *fov_deg, KlyQuat *rot);

KLY_EXTERN_C_END

#endif
