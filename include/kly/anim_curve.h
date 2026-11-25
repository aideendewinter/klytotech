/* Klytotech — animation curves (f-curves) with Blender's evaluation rules.
 *
 * A curve is a sorted list of keyframes plus extrapolation and a modifier
 * stack, evaluated exactly the way Blender evaluates an F-Curve:
 *
 *   1. time modifiers, last to first (cycles, stepped, limits' time range),
 *      each blended by its influence and restricted frame range;
 *   2. keyframes: before the first / after the last key the extrapolation
 *      (constant, or linear along the end handle or the neighbouring key);
 *      inside, the interpolation stored on the segment's left key:
 *      constant, linear, bezier (handles corrected so the segment stays a
 *      function of time, then solved for time) or one of Robert Penner's
 *      easing equations as implemented in Blender (sine, quad, cubic,
 *      quart, quint, expo, circ, back, bounce, elastic; in/out/in-out;
 *      "auto" easing is ease-out for back, bounce and elastic and ease-in
 *      for the others);
 *   3. value modifiers, first to last (generator, noise, cycles' offset,
 *      limits).
 * Cyclic extrapolation is a Cycles modifier at the bottom of the stack
 * (Blender's "Make Cyclic"), and makes auto handles cycle-aware.
 *
 * Handles are absolute (time, value) points. Auto and auto-clamped handles
 * are recomputed from the neighbouring keys by kly_fcurve_recalc_handles
 * with Blender's math (BKE_nurb_handle_calc for f-curves with "None"
 * smoothing, or "Continuous Acceleration" smoothing on top), vector handles
 * point a third of the way to the neighbours, aligned handles keep the
 * opposite handle's direction. Any edit goes through kly_fcurve_* calls that
 * keep keys sorted and handles current.
 *
 * Times are seconds; fps is only for editors and importers. Evaluation is
 * deterministic: plain float/double arithmetic, no tables that depend on
 * the platform, no allocation. */
#ifndef KLY_ANIM_CURVE_H
#define KLY_ANIM_CURVE_H

#include "math.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

typedef enum KlyInterp {
    KLY_INTERP_CONSTANT,
    KLY_INTERP_LINEAR,
    KLY_INTERP_BEZIER,
    KLY_INTERP_SINE,
    KLY_INTERP_QUAD,
    KLY_INTERP_CUBIC,
    KLY_INTERP_QUART,
    KLY_INTERP_QUINT,
    KLY_INTERP_EXPO,
    KLY_INTERP_CIRC,
    KLY_INTERP_BACK,
    KLY_INTERP_BOUNCE,
    KLY_INTERP_ELASTIC,
    KLY_INTERP_COUNT,
} KlyInterp;

typedef enum KlyEasing {
    KLY_EASE_AUTO,
    KLY_EASE_IN,
    KLY_EASE_OUT,
    KLY_EASE_IN_OUT,
    KLY_EASE_COUNT,
} KlyEasing;

typedef enum KlyHandleType {
    KLY_HANDLE_FREE,
    KLY_HANDLE_ALIGNED,
    KLY_HANDLE_VECTOR,
    KLY_HANDLE_AUTO,
    KLY_HANDLE_AUTO_CLAMPED,
    KLY_HANDLE_COUNT,
} KlyHandleType;

typedef enum KlyExtrapolation {
    KLY_EXTRAP_CONSTANT,
    KLY_EXTRAP_LINEAR,
    KLY_EXTRAP_CYCLIC,        /* repeat before and after */
    KLY_EXTRAP_CYCLIC_OFFSET, /* repeat, each cycle offset by (last - first) value */
    KLY_EXTRAP_COUNT,
} KlyExtrapolation;

typedef enum KlyAutoSmoothing {
    KLY_SMOOTH_NONE,          /* Blender "None": the classic auto-handle formula */
    KLY_SMOOTH_CONT_ACCEL,    /* Blender "Continuous Acceleration" (default for new curves) */
} KlyAutoSmoothing;

/* Blender's keyframe types: a label for animators (the dope sheet colours
 * keys by it); evaluation ignores it. */
typedef enum KlyKeyType {
    KLY_KEY_KEYFRAME,
    KLY_KEY_BREAKDOWN,
    KLY_KEY_MOVING_HOLD,
    KLY_KEY_EXTREME,
    KLY_KEY_JITTER,
    KLY_KEY_GENERATED,
    KLY_KEY_TYPE_COUNT,
} KlyKeyType;

typedef struct KlyKeyframe {
    float time, value;
    float left_time, left_value;   /* left handle, absolute */
    float right_time, right_value; /* right handle, absolute */
    uint8_t interp;                /* KlyInterp of the segment starting here */
    uint8_t easing;                /* KlyEasing */
    uint8_t left_type, right_type; /* KlyHandleType */
    float back;                    /* back overshoot (Blender default 1.70158) */
    float amplitude, period;       /* elastic; 0 = Blender's defaults */
    uint8_t type;                  /* KlyKeyType */
    uint8_t reserved[3];           /* zero (keys are hashed bytewise) */
} KlyKeyframe;                          /* 44 bytes */

/* A key with Blender's defaults for new keyframes: bezier, auto-clamped
 * handles (placed by the next handle recalculation), back 1.70158. */
KlyKeyframe kly_keyframe(float time, float value);
KlyKeyframe kly_keyframe_interp(float time, float value, KlyInterp interp, KlyEasing easing);

/* ---- modifiers ---- */

typedef enum KlyFCurveModType {
    KLY_FMOD_GENERATOR,
    KLY_FMOD_NOISE,
    KLY_FMOD_CYCLES,
    KLY_FMOD_STEPPED,
    KLY_FMOD_LIMITS,
    KLY_FMOD_COUNT,
} KlyFCurveModType;

typedef enum KlyCyclesMode {
    KLY_CYCLES_OFF,
    KLY_CYCLES_REPEAT,
    KLY_CYCLES_REPEAT_OFFSET,
    KLY_CYCLES_REPEAT_MIRROR,
} KlyCyclesMode;

typedef enum KlyNoiseBlend {
    KLY_NOISE_REPLACE,        /* value + (noise - 0.5) * strength */
    KLY_NOISE_ADD,
    KLY_NOISE_SUBTRACT,
    KLY_NOISE_MULTIPLY,
} KlyNoiseBlend;

enum {
    KLY_FMOD_MUTED = 1u << 0,
    KLY_FMOD_USE_INFLUENCE = 1u << 1,
    KLY_FMOD_RANGE = 1u << 2,       /* only between range_start and range_end */
    /* generator */
    KLY_FMOD_ADDITIVE = 1u << 8,
    KLY_FMOD_FACTORISED = 1u << 9,  /* product of (c[2i] * t + c[2i+1]) */
    /* stepped */
    KLY_FMOD_STEP_NO_BEFORE = 1u << 10,
    KLY_FMOD_STEP_NO_AFTER = 1u << 11,
    /* limits */
    KLY_FMOD_LIMIT_TMIN = 1u << 12,
    KLY_FMOD_LIMIT_TMAX = 1u << 13,
    KLY_FMOD_LIMIT_VMIN = 1u << 14,
    KLY_FMOD_LIMIT_VMAX = 1u << 15,
};

#define KLY_FMOD_MAX_COEFFS 8u

typedef struct KlyFCurveMod {
    uint32_t type;              /* KlyFCurveModType */
    uint32_t flags;
    float influence;            /* with KLY_FMOD_USE_INFLUENCE */
    float range_start, range_end, blend_in, blend_out; /* with KLY_FMOD_RANGE */
    union {
        struct { uint32_t order; float coeffs[KLY_FMOD_MAX_COEFFS]; } generator; /* order+1 coeffs, or 2*order factorised */
        struct { uint32_t blend; float scale, strength, phase, offset; uint32_t depth; } noise;
        struct { uint32_t before, after; uint32_t before_count, after_count; } cycles; /* counts: 0 = infinite */
        struct { float step, offset, start, end; } stepped;
        struct { float tmin, tmax, vmin, vmax; } limits;
    };
} KlyFCurveMod;

KlyFCurveMod kly_fcurve_mod(KlyFCurveModType type); /* Blender's defaults for that type */

/* ---- curves ---- */

enum {
    KLY_FCURVE_MUTED = 1u << 0,      /* ignored when sampling clips */
    KLY_FCURVE_LOCKED = 1u << 1,     /* editors refuse to change it */
    KLY_FCURVE_DISCRETE = 1u << 2,   /* integer / bool / enum target: round to nearest */
    KLY_FCURVE_MODS_OFF = 1u << 3,   /* modifiers bypassed */
};

typedef struct KlyFCurve {
    KlyKeyframe *keys;               /* sorted by time, unique times */
    uint32_t key_count, key_cap;
    KlyFCurveMod *mods;
    uint32_t mod_count, mod_cap;
    uint8_t extrapolation;      /* KlyExtrapolation */
    uint8_t smoothing;          /* KlyAutoSmoothing */
    uint16_t pad;
    uint32_t flags;             /* KLY_FCURVE_* */
} KlyFCurve;

void kly_fcurve_init(KlyFCurve *c);
void kly_fcurve_free(KlyFCurve *c);
void kly_fcurve_copy(KlyFCurve *dst, const KlyFCurve *src); /* dst uninitialised or freed */
bool kly_fcurve_equal(const KlyFCurve *a, const KlyFCurve *b);
uint64_t kly_fcurve_hash(const KlyFCurve *c, uint64_t seed);

/* Inserts or replaces (a key within 1e-6 s) and recomputes handles. Returns
 * the key's index. */
uint32_t kly_fcurve_insert(KlyFCurve *c, KlyKeyframe key);
/* Appends without sorting or handle updates (bulk import): call
 * kly_fcurve_finish afterwards. */
void kly_fcurve_push(KlyFCurve *c, KlyKeyframe key);
/* Sorts (stable), drops keys at the same time as their predecessor (the
 * later one wins) and recomputes handles. */
void kly_fcurve_finish(KlyFCurve *c);
bool kly_fcurve_remove(KlyFCurve *c, uint32_t index);
/* Moves a key in time and/or value; handles move with it. Returns its new index. */
uint32_t kly_fcurve_move(KlyFCurve *c, uint32_t index, float time, float value);
void kly_fcurve_set_interp(KlyFCurve *c, uint32_t index, KlyInterp interp, KlyEasing easing);
/* Sets a handle (side 0 = left, 1 = right) position and/or type. Setting a
 * position on an auto handle turns it into an aligned one and on a vector
 * handle into a free one (as Blender does when a handle is dragged). */
void kly_fcurve_set_handle(KlyFCurve *c, uint32_t index, int side, KlyHandleType type, float time, float value);
/* Index of the key at time (within eps), or -1. */
int32_t kly_fcurve_find(const KlyFCurve *c, float time, float eps);
void kly_fcurve_add_mod(KlyFCurve *c, const KlyFCurveMod *m);
void kly_fcurve_remove_mod(KlyFCurve *c, uint32_t index);
void kly_fcurve_recalc_handles(KlyFCurve *c);
/* True if the curve repeats (cyclic extrapolation, or an unrestricted
 * Cycles modifier first in the stack): auto handles then see the cycle. */
bool kly_fcurve_is_cyclic(const KlyFCurve *c);

/* ---- evaluation ---- */

float kly_fcurve_eval(const KlyFCurve *c, float time);
/* Keyframes only (no modifiers): interpolation and extrapolation. */
float kly_fcurve_eval_keys(const KlyFCurve *c, float time);
/* Evaluation with a segment cursor for sequential sampling (players keep
 * one per channel): same result as kly_fcurve_eval, O(1) when time moves a
 * little. *cursor starts at 0. */
float kly_fcurve_eval_cursor(const KlyFCurve *c, float time, uint32_t *cursor);
/* Time range of the keys (0, 0 when empty). */
void kly_fcurve_range(const KlyFCurve *c, float *start, float *end);

/* The easing equations (Blender's BLI_easing_*): t in [0, duration]. */
float kly_ease(KlyInterp interp, KlyEasing easing, float t, float begin, float change, float duration, float back,
               float amplitude, float period);
/* Blender's turbulence-style noise used by the noise modifier, in [0, 1]:
 * deterministic hash-based gradient noise. A design decision: the structure
 * (octaves, scale, phase, range) follows Blender's documented behaviour,
 * but the values are the engine's own, not Blender's noise tables, which
 * are GPL-2 code that games built under the engine's linking exception
 * (LINKING-EXCEPTION) couldn't take. A curve with a noise modifier imported
 * from Blender wiggles the same way but not through the same values. */
float kly_fcurve_noise(float scale, float x, float y, float z, uint32_t depth);

const char *kly_interp_name(KlyInterp i);
bool kly_interp_parse(const char *s, KlyInterp *out);
const char *kly_easing_name(KlyEasing e);
bool kly_easing_parse(const char *s, KlyEasing *out);
const char *kly_key_type_name(KlyKeyType t);
bool kly_key_type_parse(const char *s, KlyKeyType *out);
const char *kly_handle_name(KlyHandleType h);
bool kly_handle_parse(const char *s, KlyHandleType *out);
const char *kly_extrapolation_name(KlyExtrapolation e);
bool kly_extrapolation_parse(const char *s, KlyExtrapolation *out);
const char *kly_fcurve_mod_name(KlyFCurveModType t);
bool kly_fcurve_mod_parse(const char *s, KlyFCurveModType *out);

KLY_EXTERN_C_END

#endif
