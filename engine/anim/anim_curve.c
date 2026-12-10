/* Animation curves: Blender's F-Curve evaluation, handles and modifiers
 * (see anim_curve.h). The handle code follows Blender's
 * calchandleNurb_intern / BKE_fcurve_handles_recalc_ex /
 * BKE_nurb_handle_smooth_fcurve step by step, on a small BezTriple-like
 * copy of the keys so the structure stays recognisable. */
#include "anim_internal.h"

#include <float.h>
#include <math.h>

#define KEY_EPS 1e-6f        /* same-time keys */
#define EXACT_EPS 1e-8f      /* Blender: a key directly on the evaluation time */

static const char *const interp_names[KLY_INTERP_COUNT] = { "constant", "linear", "bezier", "sine",  "quad",
                                                            "cubic",    "quart",  "quint",  "expo",  "circ",
                                                            "back",     "bounce", "elastic" };
static const char *const easing_names[KLY_EASE_COUNT] = { "auto", "in", "out", "in-out" };
static const char *const handle_names[KLY_HANDLE_COUNT] = { "free", "aligned", "vector", "auto", "auto-clamped" };
static const char *const extrap_names[KLY_EXTRAP_COUNT] = { "constant", "linear", "cyclic", "cyclic-offset" };
static const char *const mod_names[KLY_FMOD_COUNT] = { "generator", "noise", "cycles", "stepped", "limits" };
static const char *const key_type_names[KLY_KEY_TYPE_COUNT] = { "keyframe", "breakdown", "moving-hold",
                                                                "extreme",  "jitter",    "generated" };

static bool parse_name(const char *s, const char *const *names, uint32_t n, uint32_t *out) {
    if (!s) return false;
    for (uint32_t i = 0; i < n; i++)
        if (strcmp(s, names[i]) == 0) {
            *out = i;
            return true;
        }
    return false;
}

const char *kly_interp_name(KlyInterp i) { return (unsigned)i < KLY_INTERP_COUNT ? interp_names[i] : "bezier"; }
const char *kly_easing_name(KlyEasing e) { return (unsigned)e < KLY_EASE_COUNT ? easing_names[e] : "auto"; }
const char *kly_handle_name(KlyHandleType h) { return (unsigned)h < KLY_HANDLE_COUNT ? handle_names[h] : "auto-clamped"; }
const char *kly_extrapolation_name(KlyExtrapolation e) {
    return (unsigned)e < KLY_EXTRAP_COUNT ? extrap_names[e] : "constant";
}
const char *kly_key_type_name(KlyKeyType t) { return (unsigned)t < KLY_KEY_TYPE_COUNT ? key_type_names[t] : "keyframe"; }
const char *kly_fcurve_mod_name(KlyFCurveModType t) { return (unsigned)t < KLY_FMOD_COUNT ? mod_names[t] : "generator"; }

#define PARSE_FN(fn, T, names, n)                                \
    bool fn(const char *s, T *out) {                             \
        uint32_t v;                                              \
        if (!parse_name(s, names, n, &v)) return false;          \
        *out = (T)v;                                             \
        return true;                                             \
    }
PARSE_FN(kly_interp_parse, KlyInterp, interp_names, KLY_INTERP_COUNT)
PARSE_FN(kly_easing_parse, KlyEasing, easing_names, KLY_EASE_COUNT)
PARSE_FN(kly_handle_parse, KlyHandleType, handle_names, KLY_HANDLE_COUNT)
PARSE_FN(kly_extrapolation_parse, KlyExtrapolation, extrap_names, KLY_EXTRAP_COUNT)
PARSE_FN(kly_fcurve_mod_parse, KlyFCurveModType, mod_names, KLY_FMOD_COUNT)
PARSE_FN(kly_key_type_parse, KlyKeyType, key_type_names, KLY_KEY_TYPE_COUNT)

/* ---- keys ---- */

KlyKeyframe kly_keyframe(float time, float value) {
    return kly_keyframe_interp(time, value, KLY_INTERP_BEZIER, KLY_EASE_AUTO);
}

KlyKeyframe kly_keyframe_interp(float time, float value, KlyInterp interp, KlyEasing easing) {
    /* Blender inserts handles one frame either side; we use 1/24 s. */
    KlyKeyframe k = { 0 };
    k.time = time;
    k.value = value;
    k.left_time = time - ANIM_DEFAULT_HANDLE;
    k.left_value = value;
    k.right_time = time + ANIM_DEFAULT_HANDLE;
    k.right_value = value;
    k.interp = (uint8_t)interp;
    k.easing = (uint8_t)easing;
    k.left_type = k.right_type = KLY_HANDLE_AUTO_CLAMPED;
    k.back = 1.70158f;
    k.amplitude = 0.8f;
    k.period = ANIM_DEFAULT_PERIOD;
    return k;
}

KlyFCurveMod kly_fcurve_mod(KlyFCurveModType type) {
    KlyFCurveMod m;
    memset(&m, 0, sizeof m);
    m.type = type;
    m.influence = 1.0f;
    switch (type) {
    case KLY_FMOD_GENERATOR:
        m.generator.order = 1;
        m.generator.coeffs[0] = 0.0f;
        m.generator.coeffs[1] = 1.0f;
        break;
    case KLY_FMOD_NOISE:
        m.noise.blend = KLY_NOISE_REPLACE;
        m.noise.scale = 1.0f;
        m.noise.strength = 1.0f;
        m.noise.phase = 1.0f;
        break;
    case KLY_FMOD_CYCLES: m.cycles.before = m.cycles.after = KLY_CYCLES_REPEAT; break;
    case KLY_FMOD_STEPPED: m.stepped.step = 2.0f * ANIM_DEFAULT_HANDLE; break;
    default: break;
    }
    return m;
}

/* ---- curve storage ---- */

void kly_fcurve_init(KlyFCurve *c) {
    memset(c, 0, sizeof *c);
    c->smoothing = KLY_SMOOTH_CONT_ACCEL;
}

void kly_fcurve_free(KlyFCurve *c) {
    kly_free(c->keys);
    kly_free(c->mods);
    memset(c, 0, sizeof *c);
}

void kly_fcurve_copy(KlyFCurve *dst, const KlyFCurve *src) {
    *dst = *src;
    dst->keys = NULL;
    dst->mods = NULL;
    dst->key_cap = src->key_count;
    dst->mod_cap = src->mod_count;
    if (src->key_count) {
        dst->keys = (KlyKeyframe *)kly_alloc(sizeof(KlyKeyframe) * src->key_count);
        memcpy(dst->keys, src->keys, sizeof(KlyKeyframe) * src->key_count);
    }
    if (src->mod_count) {
        dst->mods = (KlyFCurveMod *)kly_alloc(sizeof(KlyFCurveMod) * src->mod_count);
        memcpy(dst->mods, src->mods, sizeof(KlyFCurveMod) * src->mod_count);
    }
}

static uint64_t mod_hash(const KlyFCurveMod *m, uint64_t h) {
    float f[16];
    uint32_t n = 0;
    f[n++] = m->influence, f[n++] = m->range_start, f[n++] = m->range_end, f[n++] = m->blend_in, f[n++] = m->blend_out;
    uint32_t u[4] = { m->type, m->flags, 0, 0 };
    switch (m->type) {
    case KLY_FMOD_GENERATOR:
        u[2] = m->generator.order;
        for (uint32_t i = 0; i < KLY_FMOD_MAX_COEFFS && n < 16; i++) f[n++] = m->generator.coeffs[i];
        break;
    case KLY_FMOD_NOISE:
        u[2] = m->noise.blend, u[3] = m->noise.depth;
        f[n++] = m->noise.scale, f[n++] = m->noise.strength, f[n++] = m->noise.phase, f[n++] = m->noise.offset;
        break;
    case KLY_FMOD_CYCLES:
        u[2] = m->cycles.before | (m->cycles.after << 8);
        u[3] = m->cycles.before_count ^ (m->cycles.after_count * 0x9e3779b9u);
        break;
    case KLY_FMOD_STEPPED:
        f[n++] = m->stepped.step, f[n++] = m->stepped.offset, f[n++] = m->stepped.start, f[n++] = m->stepped.end;
        break;
    case KLY_FMOD_LIMITS:
        f[n++] = m->limits.tmin, f[n++] = m->limits.tmax, f[n++] = m->limits.vmin, f[n++] = m->limits.vmax;
        break;
    default: break;
    }
    h = kly_hash_bytes(u, sizeof u, h);
    return kly_hash_bytes(f, sizeof(float) * n, h);
}

uint64_t kly_fcurve_hash(const KlyFCurve *c, uint64_t seed) {
    uint32_t hdr[4] = { c->key_count, c->extrapolation, c->smoothing, c->flags };
    uint64_t h = kly_hash_bytes(hdr, sizeof hdr, seed);
    if (c->key_count) h = kly_hash_bytes(c->keys, sizeof(KlyKeyframe) * c->key_count, h);
    for (uint32_t i = 0; i < c->mod_count; i++) h = mod_hash(&c->mods[i], h);
    return h;
}

bool kly_fcurve_equal(const KlyFCurve *a, const KlyFCurve *b) {
    return a->key_count == b->key_count && a->mod_count == b->mod_count && kly_fcurve_hash(a, 7) == kly_fcurve_hash(b, 7);
}

static void reserve_keys(KlyFCurve *c, uint32_t n) {
    if (n <= c->key_cap) return;
    uint32_t cap = c->key_cap ? c->key_cap * 2 : 4;
    while (cap < n) cap *= 2;
    c->keys = (KlyKeyframe *)kly_realloc(c->keys, sizeof(KlyKeyframe) * cap);
    c->key_cap = cap;
}

void kly_fcurve_push(KlyFCurve *c, KlyKeyframe key) {
    reserve_keys(c, c->key_count + 1);
    c->keys[c->key_count++] = key;
}

static uint32_t lower_bound(const KlyFCurve *c, float t) {
    uint32_t lo = 0, hi = c->key_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (c->keys[mid].time < t) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

int32_t kly_fcurve_find(const KlyFCurve *c, float time, float eps) {
    uint32_t i = lower_bound(c, time - eps);
    if (i < c->key_count && fabsf(c->keys[i].time - time) <= eps) return (int32_t)i;
    return -1;
}

uint32_t kly_fcurve_insert(KlyFCurve *c, KlyKeyframe key) {
    int32_t at = kly_fcurve_find(c, key.time, KEY_EPS);
    uint32_t i;
    if (at >= 0) {
        i = (uint32_t)at;
        c->keys[i] = key;
    } else {
        i = lower_bound(c, key.time);
        reserve_keys(c, c->key_count + 1);
        memmove(&c->keys[i + 1], &c->keys[i], sizeof(KlyKeyframe) * (c->key_count - i));
        c->keys[i] = key;
        c->key_count++;
    }
    kly_fcurve_recalc_handles(c);
    return i;
}

void kly_fcurve_finish(KlyFCurve *c) {
    /* stable insertion sort (keys mostly arrive in order) */
    for (uint32_t i = 1; i < c->key_count; i++) {
        KlyKeyframe k = c->keys[i];
        uint32_t j = i;
        while (j > 0 && c->keys[j - 1].time > k.time) {
            c->keys[j] = c->keys[j - 1];
            j--;
        }
        c->keys[j] = k;
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < c->key_count; i++) {
        if (n && fabsf(c->keys[i].time - c->keys[n - 1].time) <= KEY_EPS) c->keys[n - 1] = c->keys[i];
        else c->keys[n++] = c->keys[i];
    }
    c->key_count = n;
    kly_fcurve_recalc_handles(c);
}

bool kly_fcurve_remove(KlyFCurve *c, uint32_t index) {
    if (index >= c->key_count) return false;
    memmove(&c->keys[index], &c->keys[index + 1], sizeof(KlyKeyframe) * (c->key_count - index - 1));
    c->key_count--;
    kly_fcurve_recalc_handles(c);
    return true;
}

uint32_t kly_fcurve_move(KlyFCurve *c, uint32_t index, float time, float value) {
    if (index >= c->key_count) return index;
    KlyKeyframe k = c->keys[index];
    float dt = time - k.time, dv = value - k.value;
    k.time = time, k.value = value;
    k.left_time += dt, k.right_time += dt;
    k.left_value += dv, k.right_value += dv;
    memmove(&c->keys[index], &c->keys[index + 1], sizeof(KlyKeyframe) * (c->key_count - index - 1));
    c->key_count--;
    return kly_fcurve_insert(c, k);
}

void kly_fcurve_set_interp(KlyFCurve *c, uint32_t index, KlyInterp interp, KlyEasing easing) {
    if (index >= c->key_count) return;
    c->keys[index].interp = (uint8_t)interp;
    c->keys[index].easing = (uint8_t)easing;
}

void kly_fcurve_set_handle(KlyFCurve *c, uint32_t index, int side, KlyHandleType type, float time, float value) {
    if (index >= c->key_count) return;
    KlyKeyframe *k = &c->keys[index];
    bool moved = !isnan(time) && !isnan(value);
    if (moved && (type == KLY_HANDLE_AUTO || type == KLY_HANDLE_AUTO_CLAMPED)) type = KLY_HANDLE_ALIGNED;
    if (moved && type == KLY_HANDLE_VECTOR) type = KLY_HANDLE_FREE;
    if (side == 0) {
        k->left_type = (uint8_t)type;
        if (moved) k->left_time = time, k->left_value = value;
    } else {
        k->right_type = (uint8_t)type;
        if (moved) k->right_time = time, k->right_value = value;
    }
    /* Dragging one handle of an aligned pair turns the other (Blender
     * aligns the unselected side to the selected one). */
    if (moved) {
        uint8_t other = side == 0 ? k->right_type : k->left_type;
        if (other == KLY_HANDLE_AUTO || other == KLY_HANDLE_AUTO_CLAMPED) {
            other = KLY_HANDLE_ALIGNED;
            if (side == 0) k->right_type = other;
            else k->left_type = other;
        }
        if (other == KLY_HANDLE_ALIGNED) {
            float ax = side == 0 ? k->left_time : k->right_time, ay = side == 0 ? k->left_value : k->right_value;
            float *bx = side == 0 ? &k->right_time : &k->left_time, *by = side == 0 ? &k->right_value : &k->left_value;
            float la = kly_dhypotf(ax - k->time, ay - k->value), lb = kly_dhypotf(*bx - k->time, *by - k->value);
            if (la > 1e-5f) {
                if (lb == 0.0f) lb = la;
                *bx = k->time + (k->time - ax) * lb / la;
                *by = k->value + (k->value - ay) * lb / la;
            }
        }
    }
    kly_fcurve_recalc_handles(c);
}

void kly_fcurve_add_mod(KlyFCurve *c, const KlyFCurveMod *m) {
    if (c->mod_count >= ANIM_MAX_MODS) {
        kly_log_warn("anim: curve modifier stack full (%u)", ANIM_MAX_MODS);
        return;
    }
    if (c->mod_count == c->mod_cap) {
        c->mod_cap = c->mod_cap ? c->mod_cap * 2 : 2;
        c->mods = (KlyFCurveMod *)kly_realloc(c->mods, sizeof(KlyFCurveMod) * c->mod_cap);
    }
    c->mods[c->mod_count++] = *m;
    kly_fcurve_recalc_handles(c);
}

void kly_fcurve_remove_mod(KlyFCurve *c, uint32_t index) {
    if (index >= c->mod_count) return;
    memmove(&c->mods[index], &c->mods[index + 1], sizeof(KlyFCurveMod) * (c->mod_count - index - 1));
    c->mod_count--;
    kly_fcurve_recalc_handles(c);
}

void kly_fcurve_range(const KlyFCurve *c, float *start, float *end) {
    *start = c->key_count ? c->keys[0].time : 0.0f;
    *end = c->key_count ? c->keys[c->key_count - 1].time : 0.0f;
}

/* ---- cyclic detection ---- */

static bool mod_is_cyclic(const KlyFCurveMod *m) {
    if (m->type != KLY_FMOD_CYCLES) return false;
    if (m->flags & (KLY_FMOD_MUTED | KLY_FMOD_RANGE | KLY_FMOD_USE_INFLUENCE)) return false;
    bool b = m->cycles.before == KLY_CYCLES_REPEAT || m->cycles.before == KLY_CYCLES_REPEAT_OFFSET;
    bool a = m->cycles.after == KLY_CYCLES_REPEAT || m->cycles.after == KLY_CYCLES_REPEAT_OFFSET;
    return b && a && m->cycles.before_count == 0 && m->cycles.after_count == 0;
}

/* The implicit Cycles modifier of cyclic extrapolation (bottom of the stack). */
static bool implicit_cycles(const KlyFCurve *c, KlyFCurveMod *out) {
    if (c->extrapolation != KLY_EXTRAP_CYCLIC && c->extrapolation != KLY_EXTRAP_CYCLIC_OFFSET) return false;
    *out = kly_fcurve_mod(KLY_FMOD_CYCLES);
    uint32_t mode = c->extrapolation == KLY_EXTRAP_CYCLIC ? KLY_CYCLES_REPEAT : KLY_CYCLES_REPEAT_OFFSET;
    out->cycles.before = out->cycles.after = mode;
    return true;
}

bool kly_fcurve_is_cyclic(const KlyFCurve *c) {
    KlyFCurveMod m;
    if (implicit_cycles(c, &m)) return true;
    return c->mod_count && mod_is_cyclic(&c->mods[0]) && !(c->flags & KLY_FCURVE_MODS_OFF);
}

/* ---- handles (Blender) ---- */

enum { HD_FREE, HD_ALIGN, HD_VECT, HD_AUTO, HD_AUTO_ANIM }; /* = KlyHandleType */
enum { AUTOTYPE_NORMAL, AUTOTYPE_LOCKED_FINAL };

typedef struct Bez {
    float vec[3][2];        /* left handle, key, right handle */
    uint8_t h1, h2;
    uint8_t auto_type;
} Bez;

#define IS_AUTO(h) ((h) == HD_AUTO || (h) == HD_AUTO_ANIM)
#define BEZ_IS_AUTOH(b) (IS_AUTO((b)->h1) && IS_AUTO((b)->h2))

static void calc_handle(Bez *bezt, const Bez *prev, const Bez *next, bool smoothing) {
    float *p2 = bezt->vec[1], *p2_h1 = bezt->vec[0], *p2_h2 = bezt->vec[2];
    const float *p1, *p3;
    float pt[2], dvec_a[2], dvec_b[2], len, len_a, len_b;
    const float eps = 1e-5f;

    bezt->auto_type = AUTOTYPE_NORMAL;
    if (bezt->h1 == HD_FREE && bezt->h2 == HD_FREE) return;

    if (!prev) {
        p3 = next->vec[1];
        pt[0] = 2.0f * p2[0] - p3[0];
        pt[1] = 2.0f * p2[1] - p3[1];
        p1 = pt;
    } else {
        p1 = prev->vec[1];
    }
    float pt2[2];
    if (!next) {
        pt2[0] = 2.0f * p2[0] - p1[0];
        pt2[1] = 2.0f * p2[1] - p1[1];
        p3 = pt2;
    } else {
        p3 = next->vec[1];
    }

    dvec_a[0] = p2[0] - p1[0], dvec_a[1] = p2[1] - p1[1];
    dvec_b[0] = p3[0] - p2[0], dvec_b[1] = p3[1] - p2[1];
    len_a = dvec_a[0]; /* f-curves: lengths along time */
    len_b = dvec_b[0];
    if (len_a == 0.0f) len_a = 1.0f;
    if (len_b == 0.0f) len_b = 1.0f;

    if (IS_AUTO(bezt->h1) || IS_AUTO(bezt->h2)) {
        float tvec[2] = { dvec_b[0] / len_b + dvec_a[0] / len_a, dvec_b[1] / len_b + dvec_a[1] / len_a };
        len = smoothing ? 6.0f / 2.5614f : tvec[0];
        len *= 2.5614f;
        if (len != 0.0f) {
            bool leftviolate = false, rightviolate = false;
            if (!smoothing) {
                if (len_a > 5.0f * len_b) len_a = 5.0f * len_b;
                if (len_b > 5.0f * len_a) len_b = 5.0f * len_a;
            }
            if (IS_AUTO(bezt->h1)) {
                len_a /= len;
                p2_h1[0] = p2[0] - tvec[0] * len_a;
                p2_h1[1] = p2[1] - tvec[1] * len_a;
                if (bezt->h1 == HD_AUTO_ANIM && next && prev) { /* keep horizontal if extrema */
                    float ydiff1 = prev->vec[1][1] - bezt->vec[1][1];
                    float ydiff2 = next->vec[1][1] - bezt->vec[1][1];
                    if ((ydiff1 <= 0.0f && ydiff2 <= 0.0f) || (ydiff1 >= 0.0f && ydiff2 >= 0.0f)) {
                        bezt->vec[0][1] = bezt->vec[1][1];
                        bezt->auto_type = AUTOTYPE_LOCKED_FINAL;
                    } else { /* handles should not be beyond y coord of two others */
                        if (ydiff1 <= 0.0f) {
                            if (prev->vec[1][1] > bezt->vec[0][1]) {
                                bezt->vec[0][1] = prev->vec[1][1];
                                leftviolate = true;
                            }
                        } else if (prev->vec[1][1] < bezt->vec[0][1]) {
                            bezt->vec[0][1] = prev->vec[1][1];
                            leftviolate = true;
                        }
                    }
                }
            }
            if (IS_AUTO(bezt->h2)) {
                len_b /= len;
                p2_h2[0] = p2[0] + tvec[0] * len_b;
                p2_h2[1] = p2[1] + tvec[1] * len_b;
                if (bezt->h2 == HD_AUTO_ANIM && next && prev) {
                    float ydiff1 = prev->vec[1][1] - bezt->vec[1][1];
                    float ydiff2 = next->vec[1][1] - bezt->vec[1][1];
                    if ((ydiff1 <= 0.0f && ydiff2 <= 0.0f) || (ydiff1 >= 0.0f && ydiff2 >= 0.0f)) {
                        bezt->vec[2][1] = bezt->vec[1][1];
                        bezt->auto_type = AUTOTYPE_LOCKED_FINAL;
                    } else {
                        if (ydiff1 <= 0.0f) {
                            if (next->vec[1][1] < bezt->vec[2][1]) {
                                bezt->vec[2][1] = next->vec[1][1];
                                rightviolate = true;
                            }
                        } else if (next->vec[1][1] > bezt->vec[2][1]) {
                            bezt->vec[2][1] = next->vec[1][1];
                            rightviolate = true;
                        }
                    }
                }
            }
            if (leftviolate || rightviolate) { /* align the other handle */
                float h1_x = p2_h1[0] - p2[0];
                float h2_x = p2[0] - p2_h2[0];
                if (leftviolate) p2_h2[1] = p2[1] + ((p2[1] - p2_h1[1]) / h1_x) * h2_x;
                else p2_h1[1] = p2[1] + ((p2[1] - p2_h2[1]) / h2_x) * h1_x;
            }
        }
    }

    if (bezt->h1 == HD_VECT) {
        p2_h1[0] = p2[0] - dvec_a[0] / 3.0f;
        p2_h1[1] = p2[1] - dvec_a[1] / 3.0f;
    }
    if (bezt->h2 == HD_VECT) {
        p2_h2[0] = p2[0] + dvec_b[0] / 3.0f;
        p2_h2[1] = p2[1] + dvec_b[1] / 3.0f;
    }

    if (bezt->h1 == HD_FREE || bezt->h2 == HD_FREE) return;

    len_a = kly_dhypotf(p2[0] - p2_h1[0], p2[1] - p2_h1[1]);
    len_b = kly_dhypotf(p2[0] - p2_h2[0], p2[1] - p2_h2[1]);
    if (len_a == 0.0f) len_a = 1.0f;
    if (len_b == 0.0f) len_b = 1.0f;
    float len_ratio = len_a / len_b;
    /* no selection: the left handle follows the right, then the right the left */
    if (bezt->h1 == HD_ALIGN && len_b > eps) {
        len = len_ratio;
        p2_h1[0] = p2[0] + len * (p2[0] - p2_h2[0]);
        p2_h1[1] = p2[1] + len * (p2[1] - p2_h2[1]);
    }
    if (bezt->h2 == HD_ALIGN && len_a > eps) {
        len = 1.0f / len_ratio;
        p2_h2[0] = p2[0] + len * (p2[0] - p2_h1[0]);
        p2_h2[1] = p2[1] + len * (p2[1] - p2_h1[1]);
    }
}

/* ---- continuous acceleration smoothing (BKE_nurb_handle_smooth_fcurve) ---- */

static bool is_free_auto_point(const Bez *b) { return BEZ_IS_AUTOH(b) && b->auto_type == AUTOTYPE_NORMAL; }

/* Scratch for one handle recalculation (smoothing solves a system over
 * every key, so it can't live on the stack). */
typedef struct Scratch {
    float *f;      /* SCRATCH_F arrays of cap floats */
    double *d;     /* 2 arrays of cap doubles */
    uint8_t *u8;   /* 2 arrays of cap bytes */
    int cap;
} Scratch;
#define SCRATCH_F 16
#define SF(s, k) ((s)->f + (size_t)(k) * (size_t)(s)->cap)

static bool tridiagonal_solve(Scratch *sc, const float *a, const float *b, const float *c, const float *d, float *r_x,
                              int count) {
    if (count < 1) return false;
    double *c1 = sc->d, *d1 = sc->d + sc->cap;
    double c_prev, d_prev, x_prev;
    int i;
    c1[0] = c_prev = (double)c[0] / b[0];
    d1[0] = d_prev = (double)d[0] / b[0];
    for (i = 1; i < count; i++) {
        double denum = b[i] - a[i] * c_prev;
        c1[i] = c_prev = c[i] / denum;
        d1[i] = d_prev = (d[i] - a[i] * d_prev) / denum;
    }
    x_prev = d_prev;
    r_x[--i] = (float)x_prev;
    while (--i >= 0) {
        x_prev = d1[i] - c1[i] * x_prev;
        r_x[i] = (float)x_prev;
    }
    return isfinite(x_prev);
}

static bool tridiagonal_solve_cyclic(Scratch *sc, const float *a, const float *b, const float *c, const float *d,
                                     float *r_x, int count) {
    if (count < 1) return false;
    if (count == 1) {
        r_x[0] = d[0] / (a[0] + b[0] + c[0]);
        return isfinite(r_x[0]);
    }
    if (count == 2) {
        const float a2[2] = { 0, a[1] + c[1] };
        const float c2[2] = { a[0] + c[0], 0 };
        return tridiagonal_solve(sc, a2, b, c2, d, r_x, count);
    }
    float a0 = a[0], cN = c[count - 1];
    if (a0 == 0.0f && cN == 0.0f) return tridiagonal_solve(sc, a, b, c, d, r_x, count);
    float *tmp = SF(sc, 10), *b2 = SF(sc, 11);
    memcpy(b2, b, sizeof(float) * (size_t)count);
    b2[0] -= a0;
    b2[count - 1] -= cN;
    memset(tmp, 0, sizeof(float) * (size_t)count);
    tmp[0] = a0;
    tmp[count - 1] = cN;
    bool ok = tridiagonal_solve(sc, a, b2, c, tmp, tmp, count) && tridiagonal_solve(sc, a, b2, c, d, r_x, count);
    if (ok) {
        float coeff = (r_x[0] + r_x[count - 1]) / (1.0f + tmp[0] + tmp[count - 1]);
        for (int i = 0; i < count; i++) r_x[i] -= coeff * tmp[i];
    }
    return ok;
}

static void bezier_clamp(float *hmax, float *hmin, int i, float dy, bool no_reverse, bool no_overshoot) {
    if (dy > 0) {
        if (no_overshoot) hmax[i] = fminf(hmax[i], dy);
        if (no_reverse) hmin[i] = 0.0f;
    } else if (dy < 0) {
        if (no_reverse) hmax[i] = 0.0f;
        if (no_overshoot) hmin[i] = fmaxf(hmin[i], dy);
    } else if (no_reverse || no_overshoot) {
        hmax[i] = hmin[i] = 0.0f;
    }
}

static void bezier_output_handle_inner(Bez *bezt, bool right, const float newval[2], bool endpoint) {
    int idx = right ? 2 : 0;
    uint8_t hr = right ? bezt->h2 : bezt->h1;
    uint8_t hm = right ? bezt->h1 : bezt->h2;
    if (!(IS_AUTO(hr) || hr == HD_VECT)) return;
    bezt->vec[idx][0] = newval[0];
    bezt->vec[idx][1] = newval[1];
    if (hm == HD_ALIGN) {
        float hlen = kly_dhypotf(bezt->vec[1][0] - bezt->vec[2 - idx][0], bezt->vec[1][1] - bezt->vec[2 - idx][1]);
        float h2len = kly_dhypotf(bezt->vec[1][0] - bezt->vec[idx][0], bezt->vec[1][1] - bezt->vec[idx][1]);
        float tmp[2] = { bezt->vec[1][0] - bezt->vec[idx][0], bezt->vec[1][1] - bezt->vec[idx][1] };
        bezt->vec[2 - idx][0] = bezt->vec[1][0] + tmp[0] * hlen / h2len;
        bezt->vec[2 - idx][1] = bezt->vec[1][1] + tmp[1] * hlen / h2len;
    } else if (endpoint && (IS_AUTO(hm) || hm == HD_VECT)) {
        float tmp[2] = { bezt->vec[1][0] - bezt->vec[idx][0], bezt->vec[1][1] - bezt->vec[idx][1] };
        bezt->vec[2 - idx][0] = bezt->vec[1][0] + tmp[0];
        bezt->vec[2 - idx][1] = bezt->vec[1][1] + tmp[1];
    }
}

static void bezier_output_handle(Bez *bezt, bool right, float dy, bool endpoint) {
    float tmp[2] = { bezt->vec[right ? 2 : 0][0], bezt->vec[1][1] + dy };
    bezier_output_handle_inner(bezt, right, tmp, endpoint);
}

static bool bezier_check_solve_end_handle(const Bez *bezt, uint8_t htype, bool end) {
    return htype == HD_VECT || (end && IS_AUTO(htype) && bezt->auto_type == AUTOTYPE_NORMAL);
}

static float bezier_calc_handle_adj(float hsize[2], float dx) {
    float fac = dx / (hsize[0] + dx / 3.0f);
    if (fac < 1.0f) hsize[0] *= fac, hsize[1] *= fac;
    return 1.0f - 3.0f * hsize[0] / dx;
}

static void bezier_lock_unknown(float *a, float *b, float *c, float *d, int i, float value) {
    a[i] = c[i] = 0.0f;
    b[i] = 1.0f;
    d[i] = value;
}

static void bezier_restore_equation(float *a, float *b, float *c, float *d, const float *a0, const float *b0,
                                    const float *c0, const float *d0, int i) {
    a[i] = a0[i], b[i] = b0[i], c[i] = c0[i], d[i] = d0[i];
}

static bool tridiagonal_solve_with_limits(Scratch *sc, float *a, float *b, float *c, float *d, float *h,
                                          const float *hmin, const float *hmax, int solve_count) {
    float *a0 = SF(sc, 12), *b0 = SF(sc, 13), *c0 = SF(sc, 14), *d0 = SF(sc, 15);
    uint8_t *is_locked = sc->u8, *num_unlocks = sc->u8 + sc->cap;
    memset(sc->u8, 0, (size_t)sc->cap * 2);
    memcpy(a0, a, sizeof(float) * (size_t)solve_count);
    memcpy(b0, b, sizeof(float) * (size_t)solve_count);
    memcpy(c0, c, sizeof(float) * (size_t)solve_count);
    memcpy(d0, d, sizeof(float) * (size_t)solve_count);
    bool overshoot, unlocked;
    uint32_t guard = 0;
    do {
        if (!tridiagonal_solve_cyclic(sc, a, b, c, d, h, solve_count)) return false;
        /* first lock all overshoots */
        overshoot = unlocked = false;
        bool locked = false, all = false;
        do {
            for (int i = 0; i < solve_count; i++) {
                if (h[i] >= hmin[i] && h[i] <= hmax[i]) continue;
                overshoot = true;
                float target = h[i] > hmax[i] ? hmax[i] : hmin[i];
                /* only lock handles going the right way if there are such ones */
                if (target != 0.0f || all) {
                    is_locked[i] = 1;
                    bezier_lock_unknown(a, b, c, d, i, target);
                    locked = true;
                }
            }
            all = true;
        } while (overshoot && !locked);
        /* nothing overshot: maybe unlock handles that want to move back */
        if (!locked) {
            for (int i = 0; i < solve_count; i++) {
                if (!is_locked[i] || num_unlocks[i] >= 2) continue;
                float state = a0[i] * h[(i + solve_count - 1) % solve_count] + b0[i] * h[i] +
                              c0[i] * h[(i + 1) % solve_count];
                float relax = d0[i] - state;
                if ((relax > 0 && h[i] < hmax[i]) || (relax < 0 && h[i] > hmin[i])) {
                    bezier_restore_equation(a, b, c, d, a0, b0, c0, d0, i);
                    is_locked[i] = 0;
                    num_unlocks[i]++;
                    unlocked = true;
                }
            }
        }
    } while ((overshoot || unlocked) && ++guard < 4u * (uint32_t)solve_count + 8u);
    return true;
}

static void bezier_eq_continuous(float *a, float *b, float *c, float *d, const float *dy, const float *l, int i) {
    a[i] = l[i] * l[i];
    b[i] = 2.0f * (l[i] + 1);
    c[i] = 1.0f / l[i + 1];
    d[i] = dy[i] * l[i] * l[i] + dy[i + 1];
}

static void bezier_eq_noaccel_right(float *a, float *b, float *c, float *d, const float *dy, const float *l, int i) {
    a[i] = 0.0f;
    b[i] = 2.0f;
    c[i] = 1.0f / l[i + 1];
    d[i] = dy[i + 1];
}

static void bezier_eq_noaccel_left(float *a, float *b, float *c, float *d, const float *dy, const float *l, int i) {
    a[i] = l[i] * l[i];
    b[i] = 2.0f * l[i];
    c[i] = 0.0f;
    d[i] = dy[i] * l[i] * l[i];
}

static void smooth_range(Scratch *sc, Bez *bezt, int total, int start, int count, bool cycle) {
    if (count < 2 || count > sc->cap) return;
    float *dx = SF(sc, 0), *dy = SF(sc, 1), *l = SF(sc, 2), *a = SF(sc, 3), *b = SF(sc, 4), *c = SF(sc, 5),
          *d = SF(sc, 6), *h = SF(sc, 7), *hmax = SF(sc, 8), *hmin = SF(sc, 9);
    int solve_count = count;
    bool full_cycle = start == 0 && count == total && cycle;
    Bez *bezt_first = &bezt[start];
    Bez *bezt_last = &bezt[(start + count > total) ? start + count - total : start + count - 1];
    bool solve_first = bezier_check_solve_end_handle(bezt_first, bezt_first->h2, start == 0);
    bool solve_last = bezier_check_solve_end_handle(bezt_last, bezt_last->h1, start + count == total);
    if (count == 2 && !full_cycle && solve_first == solve_last) return;

    dx[0] = dy[0] = NAN;
    for (int i = 1, j = start + 1; i < count; i++, j++) {
        dx[i] = bezt[j].vec[1][0] - bezt[j - 1].vec[1][0];
        dy[i] = bezt[j].vec[1][1] - bezt[j - 1].vec[1][1];
        if (cycle && j == total - 1) j = 0;
    }
    if (full_cycle) {
        dx[0] = dx[count - 1];
        dy[0] = dy[count - 1];
        l[0] = l[count - 1] = dx[1] / dx[0];
    } else {
        l[0] = l[count - 1] = 1.0f;
    }
    for (int i = 1; i < count - 1; i++) l[i] = dx[i + 1] / dx[i];

    bool clamped_prev, clamped_cur = bezt_first->h1 == HD_AUTO_ANIM || bezt_first->h2 == HD_AUTO_ANIM;
    for (int i = 0; i < count; i++) {
        hmax[i] = FLT_MAX;
        hmin[i] = -FLT_MAX;
    }
    for (int i = 1, j = start + 1; i < count; i++, j++) {
        clamped_prev = clamped_cur;
        clamped_cur = bezt[j].h1 == HD_AUTO_ANIM || bezt[j].h2 == HD_AUTO_ANIM;
        if (cycle && j == total - 1) {
            j = 0;
            clamped_cur = clamped_cur || bezt[j].h1 == HD_AUTO_ANIM || bezt[j].h2 == HD_AUTO_ANIM;
        }
        bezier_clamp(hmax, hmin, i - 1, dy[i], clamped_prev, clamped_prev);
        bezier_clamp(hmax, hmin, i, dy[i] * l[i], clamped_cur, clamped_cur);
    }

    float first_handle_adj = 0.0f, last_handle_adj = 0.0f;
    if (full_cycle) {
        int i = solve_count = count - 1;
        hmin[0] = fmaxf(hmin[0], hmin[i]);
        hmax[0] = fminf(hmax[0], hmax[i]);
        solve_first = solve_last = true;
        bezier_eq_continuous(a, b, c, d, dy, l, 0);
    } else {
        float tmp[2];
        if (!solve_first) {
            tmp[0] = bezt_first->vec[2][0] - bezt_first->vec[1][0];
            tmp[1] = bezt_first->vec[2][1] - bezt_first->vec[1][1];
            first_handle_adj = bezier_calc_handle_adj(tmp, dx[1]);
            bezier_lock_unknown(a, b, c, d, 0, tmp[1]);
        } else {
            bezier_eq_noaccel_right(a, b, c, d, dy, l, 0);
        }
        if (!solve_last) {
            tmp[0] = bezt_last->vec[1][0] - bezt_last->vec[0][0];
            tmp[1] = bezt_last->vec[1][1] - bezt_last->vec[0][1];
            last_handle_adj = bezier_calc_handle_adj(tmp, dx[count - 1]);
            bezier_lock_unknown(a, b, c, d, count - 1, tmp[1]);
        } else {
            bezier_eq_noaccel_left(a, b, c, d, dy, l, count - 1);
        }
    }
    for (int i = 1; i < count - 1; i++) bezier_eq_continuous(a, b, c, d, dy, l, i);
    if (!full_cycle) {
        if (count > 2 || solve_last) b[1] += l[1] * first_handle_adj;
        if (count > 2 || solve_first) b[count - 2] += last_handle_adj;
    }
    if (tridiagonal_solve_with_limits(sc, a, b, c, d, h, hmin, hmax, solve_count)) {
        if (full_cycle) h[count - 1] = h[0];
        for (int i = 1, j = start + 1; i < count - 1; i++, j++) {
            bool end = j == total - 1;
            bezier_output_handle(&bezt[j], false, -h[i] / l[i], end);
            if (end) j = 0;
            bezier_output_handle(&bezt[j], true, h[i], end);
        }
        if (solve_first) bezier_output_handle(bezt_first, true, h[0], start == 0);
        if (solve_last) bezier_output_handle(bezt_last, false, -h[count - 1] / l[count - 1], start + count == total);
    }
}

static void smooth_fcurve(Scratch *sc, Bez *bezt, int total, bool cyclic) {
    cyclic = cyclic && is_free_auto_point(&bezt[0]) && is_free_auto_point(&bezt[total - 1]);
    int search_base = 0;
    if (cyclic) {
        for (int i = 1; i < total - 1; i++)
            if (!is_free_auto_point(&bezt[i])) {
                search_base = i;
                break;
            }
        if (search_base == 0) {
            smooth_range(sc, bezt, total, 0, total, cyclic);
            return;
        }
    }
    int start = search_base, count = 1;
    for (int i = 1, j = start + 1; i < total; i++, j++) {
        if (j == total - 1 && cyclic) j = 0;
        if (!is_free_auto_point(&bezt[j])) {
            smooth_range(sc, bezt, total, start, count + 1, cyclic);
            start = j;
            count = 1;
        } else {
            count++;
        }
    }
    if (count > 1) smooth_range(sc, bezt, total, start, count, cyclic);
}

static void cycle_offset(Bez *out, const Bez *in, const Bez *from, const Bez *to) {
    *out = *in;
    float dx = to->vec[1][0] - from->vec[1][0], dy = to->vec[1][1] - from->vec[1][1];
    for (int i = 0; i < 3; i++) out->vec[i][0] += dx, out->vec[i][1] += dy;
}

void kly_fcurve_recalc_handles(KlyFCurve *c) {
    int total = (int)c->key_count;
    if (total < 2) return;
    Bez stack_buf[64];
    Bez *bz = total <= 64 ? stack_buf : (Bez *)kly_alloc(sizeof(Bez) * (size_t)total);
    for (int i = 0; i < total; i++) {
        const KlyKeyframe *k = &c->keys[i];
        bz[i] = (Bez){ { { k->left_time, k->left_value }, { k->time, k->value }, { k->right_time, k->right_value } },
                       k->left_type < KLY_HANDLE_COUNT ? k->left_type : HD_AUTO_ANIM,
                       k->right_type < KLY_HANDLE_COUNT ? k->right_type : HD_AUTO_ANIM, AUTOTYPE_NORMAL };
    }
    Bez *first = &bz[0], *last = &bz[total - 1];
    bool cycle = kly_fcurve_is_cyclic(c) && BEZ_IS_AUTOH(first) && BEZ_IS_AUTOH(last);
    bool smoothing = c->smoothing != KLY_SMOOTH_NONE;
    Bez tmp;
    Bez *prev = NULL, *next;
    if (cycle) {
        cycle_offset(&tmp, &bz[total - 2], last, first);
        prev = &tmp;
    }
    next = &bz[1];
    Bez *bezt = bz;
    int a = total;
    while (a--) {
        if (bezt->vec[0][0] > bezt->vec[1][0]) bezt->vec[0][0] = bezt->vec[1][0];
        if (bezt->vec[2][0] < bezt->vec[1][0]) bezt->vec[2][0] = bezt->vec[1][0];
        calc_handle(bezt, prev, next, smoothing);
        if (BEZ_IS_AUTOH(bezt) && !cycle && (a == 0 || a == total - 1) && c->extrapolation == KLY_EXTRAP_CONSTANT) {
            bezt->vec[0][1] = bezt->vec[2][1] = bezt->vec[1][1];
            bezt->auto_type = AUTOTYPE_LOCKED_FINAL;
        }
        if (prev && prev->vec[1][0] >= bezt->vec[1][0]) prev->auto_type = bezt->auto_type = AUTOTYPE_LOCKED_FINAL;
        prev = bezt;
        if (a == 1) {
            if (cycle) {
                cycle_offset(&tmp, &bz[1], first, last);
                next = &tmp;
            } else {
                next = NULL;
            }
        } else if (next) {
            next++;
        }
        bezt++;
    }
    if (cycle && (first->auto_type != AUTOTYPE_NORMAL || last->auto_type != AUTOTYPE_NORMAL)) {
        first->vec[0][1] = first->vec[2][1] = first->vec[1][1];
        last->vec[0][1] = last->vec[2][1] = last->vec[1][1];
        first->auto_type = last->auto_type = AUTOTYPE_LOCKED_FINAL;
    }
    if (smoothing) {
        Scratch sc;
        sc.cap = total + 1;
        sc.f = (float *)kly_alloc(sizeof(float) * (size_t)sc.cap * SCRATCH_F);
        sc.d = (double *)kly_alloc(sizeof(double) * (size_t)sc.cap * 2);
        sc.u8 = (uint8_t *)kly_alloc((size_t)sc.cap * 2);
        smooth_fcurve(&sc, bz, total, cycle);
        kly_free(sc.f);
        kly_free(sc.d);
        kly_free(sc.u8);
    }
    for (int i = 0; i < total; i++) {
        KlyKeyframe *k = &c->keys[i];
        k->left_time = bz[i].vec[0][0], k->left_value = bz[i].vec[0][1];
        k->right_time = bz[i].vec[2][0], k->right_value = bz[i].vec[2][1];
    }
    if (bz != stack_buf) kly_free(bz);
}

/* ---- easing (Blender's BLI_easing_*) ---- */

static float back_in(float t, float b, float c, float d, float o) {
    t /= d;
    return c * t * t * ((o + 1) * t - o) + b;
}
static float back_out(float t, float b, float c, float d, float o) {
    t = t / d - 1;
    return c * (t * t * ((o + 1) * t + o) + 1) + b;
}
static float back_in_out(float t, float b, float c, float d, float o) {
    o *= 1.525f;
    if ((t /= d / 2) < 1.0f) return c / 2 * (t * t * ((o + 1) * t - o)) + b;
    t -= 2.0f;
    return c / 2 * (t * t * ((o + 1) * t + o) + 2) + b;
}
static float bounce_out(float t, float b, float c, float d) {
    t /= d;
    if (t < (1 / 2.75f)) return c * (7.5625f * t * t) + b;
    if (t < (2 / 2.75f)) {
        t -= (1.5f / 2.75f);
        return c * ((7.5625f * t) * t + 0.75f) + b;
    }
    if (t < (2.5f / 2.75f)) {
        t -= (2.25f / 2.75f);
        return c * ((7.5625f * t) * t + 0.9375f) + b;
    }
    t -= (2.625f / 2.75f);
    return c * ((7.5625f * t) * t + 0.984375f) + b;
}
static float bounce_in(float t, float b, float c, float d) { return c - bounce_out(d - t, 0, c, d) + b; }
static float bounce_in_out(float t, float b, float c, float d) {
    if (t < d / 2) return bounce_in(t * 2, 0, c, d) * 0.5f + b;
    return bounce_out(t * 2 - d, 0, c, d) * 0.5f + c * 0.5f + b;
}
static float circ_in(float t, float b, float c, float d) {
    t /= d;
    return -c * (sqrtf(1 - t * t) - 1) + b;
}
static float circ_out(float t, float b, float c, float d) {
    t = t / d - 1;
    return c * sqrtf(1 - t * t) + b;
}
static float circ_in_out(float t, float b, float c, float d) {
    if ((t /= d / 2) < 1.0f) return -c / 2 * (sqrtf(1 - t * t) - 1) + b;
    t -= 2.0f;
    return c / 2 * (sqrtf(1 - t * t) + 1) + b;
}
static float cubic_in(float t, float b, float c, float d) {
    t /= d;
    return c * t * t * t + b;
}
static float cubic_out(float t, float b, float c, float d) {
    t = t / d - 1;
    return c * (t * t * t + 1) + b;
}
static float cubic_in_out(float t, float b, float c, float d) {
    if ((t /= d / 2) < 1.0f) return c / 2 * t * t * t + b;
    t -= 2.0f;
    return c / 2 * (t * t * t + 2) + b;
}

/* Blender's USE_ELASTIC_BLEND: fades the oscillation in near the start so
 * small changes don't jump. */
static float elastic_blend(float time, float change, float duration, float amplitude, float s, float f) {
    if (change) {
        const float t = fabsf(s);
        if (amplitude) f *= amplitude / fabsf(change);
        else f = 0.0f;
        if (fabsf(time * duration) < t) {
            float l = fabsf(time * duration) / t;
            f = (f * l) + (1.0f - l);
        }
    }
    return f;
}

#define TWO_PI_F (2.0f * KLY_PI)

static float elastic_in(float time, float begin, float change, float duration, float amplitude, float period) {
    float s, f = 1.0f;
    if (time == 0.0f) return begin;
    if ((time /= duration) == 1.0f) return begin + change;
    time -= 1.0f;
    if (!period) period = duration * 0.3f;
    if (!amplitude || amplitude < fabsf(change)) {
        s = period / 4;
        f = elastic_blend(time, change, duration, amplitude, s, f);
        amplitude = change;
    } else {
        s = period / TWO_PI_F * kly_dasinf(change / amplitude);
    }
    return (-f * (amplitude * kly_dpowf(2, 10 * time) * kly_dsinf((time * duration - s) * TWO_PI_F / period))) + begin;
}

static float elastic_out(float time, float begin, float change, float duration, float amplitude, float period) {
    float s, f = 1.0f;
    if (time == 0.0f) return begin;
    if ((time /= duration) == 1.0f) return begin + change;
    time = -time;
    if (!period) period = duration * 0.3f;
    if (!amplitude || amplitude < fabsf(change)) {
        s = period / 4;
        f = elastic_blend(time, change, duration, amplitude, s, f);
        amplitude = change;
    } else {
        s = period / TWO_PI_F * kly_dasinf(change / amplitude);
    }
    return (f * (amplitude * kly_dpowf(2, 10 * time) * kly_dsinf((time * duration - s) * TWO_PI_F / period))) + change + begin;
}

static float elastic_in_out(float time, float begin, float change, float duration, float amplitude, float period) {
    float s, f = 1.0f;
    if (time == 0.0f) return begin;
    if ((time /= duration / 2) == 2.0f) return begin + change;
    time -= 1.0f;
    if (!period) period = duration * (0.3f * 1.5f);
    if (!amplitude || amplitude < fabsf(change)) {
        s = period / 4;
        f = elastic_blend(time, change, duration, amplitude, s, f);
        amplitude = change;
    } else {
        s = period / TWO_PI_F * kly_dasinf(change / amplitude);
    }
    if (time < 0.0f) {
        f *= -0.5f;
        return (f * (amplitude * kly_dpowf(2, 10 * time) * kly_dsinf((time * duration - s) * TWO_PI_F / period))) + begin;
    }
    time = -time;
    f *= 0.5f;
    return (f * (amplitude * kly_dpowf(2, 10 * time) * kly_dsinf((time * duration - s) * TWO_PI_F / period))) + change + begin;
}

static float expo_in(float t, float b, float c, float d) { return (t == 0.0f) ? b : c * kly_dpowf(2, 10 * (t / d - 1)) + b; }
static float expo_out(float t, float b, float c, float d) {
    return (t == d) ? b + c : c * (-kly_dpowf(2, -10 * t / d) + 1) + b;
}
static float expo_in_out(float t, float b, float c, float d) {
    if (t == 0.0f) return b;
    if (t == d) return b + c;
    if ((t /= d / 2) < 1) return c / 2 * kly_dpowf(2, 10 * (t - 1)) + b;
    --t;
    return c / 2 * (-kly_dpowf(2, -10 * t) + 2) + b;
}
static float quad_in(float t, float b, float c, float d) {
    t /= d;
    return c * t * t + b;
}
static float quad_out(float t, float b, float c, float d) {
    t /= d;
    return -c * t * (t - 2) + b;
}
static float quad_in_out(float t, float b, float c, float d) {
    if ((t /= d / 2) < 1.0f) return c / 2 * t * t + b;
    t -= 1.0f;
    return -c / 2 * (t * (t - 2) - 1) + b;
}
static float quart_in(float t, float b, float c, float d) {
    t /= d;
    return c * t * t * t * t + b;
}
static float quart_out(float t, float b, float c, float d) {
    t = t / d - 1;
    return -c * (t * t * t * t - 1) + b;
}
static float quart_in_out(float t, float b, float c, float d) {
    if ((t /= d / 2) < 1.0f) return c / 2 * t * t * t * t + b;
    t -= 2.0f;
    return -c / 2 * (t * t * t * t - 2) + b;
}
static float quint_in(float t, float b, float c, float d) {
    t /= d;
    return c * t * t * t * t * t + b;
}
static float quint_out(float t, float b, float c, float d) {
    t = t / d - 1;
    return c * (t * t * t * t * t + 1) + b;
}
static float quint_in_out(float t, float b, float c, float d) {
    if ((t /= d / 2) < 1.0f) return c / 2 * t * t * t * t * t + b;
    t -= 2.0f;
    return c / 2 * (t * t * t * t * t + 2) + b;
}
#define HALF_PI_F (KLY_PI * 0.5f)
static float sine_in(float t, float b, float c, float d) { return -c * kly_dcosf(t / d * HALF_PI_F) + c + b; }
static float sine_out(float t, float b, float c, float d) { return c * kly_dsinf(t / d * HALF_PI_F) + b; }
static float sine_in_out(float t, float b, float c, float d) { return -c / 2 * (kly_dcosf(KLY_PI * t / d) - 1) + b; }

float kly_ease(KlyInterp interp, KlyEasing easing, float t, float b, float c, float d, float back, float amplitude,
               float period) {
    /* Blender's automatic easing: out for the "dynamic" effects, in otherwise. */
    if (easing == KLY_EASE_AUTO)
        easing = (interp == KLY_INTERP_BACK || interp == KLY_INTERP_BOUNCE || interp == KLY_INTERP_ELASTIC)
                     ? KLY_EASE_OUT
                     : KLY_EASE_IN;
#define PICK(in, out, io) (easing == KLY_EASE_IN ? (in) : easing == KLY_EASE_OUT ? (out) : (io))
    switch (interp) {
    case KLY_INTERP_BACK: return PICK(back_in(t, b, c, d, back), back_out(t, b, c, d, back), back_in_out(t, b, c, d, back));
    case KLY_INTERP_BOUNCE: return PICK(bounce_in(t, b, c, d), bounce_out(t, b, c, d), bounce_in_out(t, b, c, d));
    case KLY_INTERP_CIRC: return PICK(circ_in(t, b, c, d), circ_out(t, b, c, d), circ_in_out(t, b, c, d));
    case KLY_INTERP_CUBIC: return PICK(cubic_in(t, b, c, d), cubic_out(t, b, c, d), cubic_in_out(t, b, c, d));
    case KLY_INTERP_ELASTIC:
        return PICK(elastic_in(t, b, c, d, amplitude, period), elastic_out(t, b, c, d, amplitude, period),
                    elastic_in_out(t, b, c, d, amplitude, period));
    case KLY_INTERP_EXPO: return PICK(expo_in(t, b, c, d), expo_out(t, b, c, d), expo_in_out(t, b, c, d));
    case KLY_INTERP_QUAD: return PICK(quad_in(t, b, c, d), quad_out(t, b, c, d), quad_in_out(t, b, c, d));
    case KLY_INTERP_QUART: return PICK(quart_in(t, b, c, d), quart_out(t, b, c, d), quart_in_out(t, b, c, d));
    case KLY_INTERP_QUINT: return PICK(quint_in(t, b, c, d), quint_out(t, b, c, d), quint_in_out(t, b, c, d));
    case KLY_INTERP_SINE: return PICK(sine_in(t, b, c, d), sine_out(t, b, c, d), sine_in_out(t, b, c, d));
    case KLY_INTERP_CONSTANT: return b;
    default: return c * t / d + b; /* linear */
    }
#undef PICK
}

/* ---- bezier segments ---- */

/* BKE_fcurve_correct_bezpart: scale handles so the segment can't loop. */
static void correct_bezpart(const float v1[2], float v2[2], float v3[2], const float v4[2]) {
    float h1[2] = { v1[0] - v2[0], v1[1] - v2[1] };
    float h2[2] = { v4[0] - v3[0], v4[1] - v3[1] };
    float len = v4[0] - v1[0], len1 = fabsf(h1[0]), len2 = fabsf(h2[0]);
    if ((len1 + len2) == 0.0f) return;
    if ((len1 + len2) > len) {
        float fac = len / (len1 + len2);
        v2[0] = v1[0] - fac * h1[0];
        v2[1] = v1[1] - fac * h1[1];
        v3[0] = v4[0] - fac * h2[0];
        v3[1] = v4[1] - fac * h2[1];
    }
}

static inline float bez(float p0, float p1, float p2, float p3, float u) {
    float iu = 1.0f - u;
    return iu * iu * iu * p0 + 3.0f * iu * iu * u * p1 + 3.0f * iu * u * u * p2 + u * u * u * p3;
}

float anim_bezier_segment(const KlyKeyframe *k0, const KlyKeyframe *k1, float t) {
    float v1[2] = { k0->time, k0->value }, v2[2] = { k0->right_time, k0->right_value };
    float v3[2] = { k1->left_time, k1->left_value }, v4[2] = { k1->time, k1->value };
    if (fabsf(v1[1] - v4[1]) < FLT_EPSILON && fabsf(v2[1] - v3[1]) < FLT_EPSILON && fabsf(v3[1] - v4[1]) < FLT_EPSILON)
        return v1[1];
    correct_bezpart(v1, v2, v3, v4);
    float span = v4[0] - v1[0];
    /* Handles a third of the way along (Blender's smoothed auto handles,
     * imported Hermite curves): x(u) is linear, no solve needed. */
    float third = span * (1.0f / 3.0f), eps = span * 1e-6f;
    if (span > 0.0f && fabsf(v2[0] - v1[0] - third) <= eps && fabsf(v4[0] - v3[0] - third) <= eps) {
        float u = (t - v1[0]) / span;
        return bez(v1[1], v2[1], v3[1], v4[1], u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u);
    }
    /* Solve x(u) = t on [0, 1]: Newton steps kept inside a bisection bracket. */
    float lo = 0.0f, hi = 1.0f;
    float u = span > 0.0f ? (t - v1[0]) / span : 0.0f;
    u = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;
    float tol = fmaxf(span, 1e-6f) * 1e-7f;
    for (int it = 0; it < 32; it++) {
        float x = bez(v1[0], v2[0], v3[0], v4[0], u) - t;
        if (fabsf(x) <= tol) break;
        if (x > 0.0f) hi = u;
        else lo = u;
        float iu = 1.0f - u;
        float dx = 3.0f * (iu * iu * (v2[0] - v1[0]) + 2.0f * iu * u * (v3[0] - v2[0]) + u * u * (v4[0] - v3[0]));
        float nu = dx != 0.0f ? u - x / dx : -1.0f;
        if (!(nu > lo && nu < hi)) nu = 0.5f * (lo + hi);
        if (nu == u) break;
        u = nu;
    }
    return bez(v1[1], v2[1], v3[1], v4[1], u);
}

/* ---- keyframe evaluation ---- */

static float extrapolate(const KlyFCurve *c, float t, bool before) {
    const KlyKeyframe *e = before ? &c->keys[0] : &c->keys[c->key_count - 1];
    if (e->interp == KLY_INTERP_CONSTANT || c->extrapolation != KLY_EXTRAP_LINEAR || (c->flags & KLY_FCURVE_DISCRETE))
        return e->value;
    if (e->interp == KLY_INTERP_LINEAR) {
        if (c->key_count == 1) return e->value;
        const KlyKeyframe *nb = before ? e + 1 : e - 1;
        float dx = e->time - t, fac = nb->time - e->time;
        if (fac == 0.0f) return e->value;
        fac = (nb->value - e->value) / fac;
        return e->value - fac * dx;
    }
    float hx = before ? e->left_time : e->right_time, hy = before ? e->left_value : e->right_value;
    float dx = e->time - t, fac = e->time - hx;
    if (fac == 0.0f) return e->value;
    fac = (e->value - hy) / fac;
    return e->value - fac * dx;
}

static float eval_segment(const KlyKeyframe *prev, const KlyKeyframe *next, float t) {
    if (fabsf(next->time - t) < EXACT_EPS) return next->value;
    switch (prev->interp) {
    case KLY_INTERP_CONSTANT: return prev->value;
    case KLY_INTERP_LINEAR: {
        float d = next->time - prev->time;
        return d > 0.0f ? prev->value + (next->value - prev->value) * (t - prev->time) / d : prev->value;
    }
    case KLY_INTERP_BEZIER: return anim_bezier_segment(prev, next, t);
    default: {
        float d = next->time - prev->time;
        if (!(d > 0.0f)) return prev->value;
        return kly_ease((KlyInterp)prev->interp, (KlyEasing)prev->easing, t - prev->time, prev->value,
                        next->value - prev->value, d, prev->back, prev->amplitude, prev->period);
    }
    }
}

/* Segment index i such that keys[i].time <= t < keys[i+1].time (t inside). */
static uint32_t find_segment(const KlyFCurve *c, float t, uint32_t hint) {
    uint32_t n = c->key_count;
    if (hint + 1 < n && c->keys[hint].time <= t && t < c->keys[hint + 1].time) return hint;
    if (hint + 2 < n && c->keys[hint + 1].time <= t && t < c->keys[hint + 2].time) return hint + 1;
    uint32_t i = lower_bound(c, t); /* first key with time >= t */
    if (i < n && c->keys[i].time == t) return i + 1 < n ? i : i - 1;
    return i ? i - 1 : 0;
}

static float eval_keys(const KlyFCurve *c, float t, uint32_t *cursor) {
    uint32_t n = c->key_count;
    if (n == 0) return 0.0f;
    if (t <= c->keys[0].time) return extrapolate(c, t, true);
    if (t >= c->keys[n - 1].time) return extrapolate(c, t, false);
    uint32_t s = find_segment(c, t, cursor ? *cursor : 0);
    if (cursor) *cursor = s;
    if (fabsf(c->keys[s].time - t) < EXACT_EPS) return c->keys[s].value;
    return eval_segment(&c->keys[s], &c->keys[s + 1], t);
}

float kly_fcurve_eval_keys(const KlyFCurve *c, float time) { return eval_keys(c, time, NULL); }

/* ---- modifiers ---- */

static float mod_influence(const KlyFCurveMod *m, float t) {
    float influence = (m->flags & KLY_FMOD_USE_INFLUENCE) ? m->influence : 1.0f;
    if (m->flags & KLY_FMOD_RANGE) {
        if (t < m->range_start || t > m->range_end) return 0.0f;
        if (m->blend_in != 0.0f && t >= m->range_start && t <= m->range_start + m->blend_in) {
            float a = m->range_start, b = m->range_start + m->blend_in;
            return influence * (t - a) / (b - a);
        }
        if (m->blend_out != 0.0f && t <= m->range_end && t >= m->range_end - m->blend_out) {
            float a = m->range_end, b = m->range_end - m->blend_out;
            return influence * (t - a) / (b - a);
        }
    }
    return influence;
}

static bool mod_in_range(const KlyFCurveMod *m, float t) {
    return !(m->flags & KLY_FMOD_RANGE) || (m->range_start <= t && m->range_end >= t);
}

/* (int)x % 2 without the overflow of a huge x */
static bool odd(float x) { return fmod(trunc((double)x), 2.0) != 0.0; }

static float cycles_time(const KlyFCurve *c, const KlyFCurveMod *m, float evaltime, bool first, float *cycyofs) {
    *cycyofs = 0.0f;
    if (!first || c->key_count == 0) return evaltime; /* Blender: only first in the stack */
    float prevkey[2] = { c->keys[0].time, c->keys[0].value };
    float lastkey[2] = { c->keys[c->key_count - 1].time, c->keys[c->key_count - 1].value };
    int side = 0;
    uint32_t mode = 0, cycles = 0;
    float ofs = 0;
    if (evaltime < prevkey[0]) {
        if (m->cycles.before) side = -1, mode = m->cycles.before, cycles = m->cycles.before_count, ofs = prevkey[0];
    } else if (evaltime > lastkey[0]) {
        if (m->cycles.after) side = 1, mode = m->cycles.after, cycles = m->cycles.after_count, ofs = lastkey[0];
    }
    if (side == 0 || mode == 0) return evaltime;
    float cycdx = lastkey[0] - prevkey[0], cycdy = lastkey[1] - prevkey[1];
    if (cycdx == 0) return evaltime;
    float cycle = ((float)side * (evaltime - ofs) / cycdx);
    float cyct = (float)fmod((double)(evaltime - ofs), (double)cycdx);
    if (cycles != 0 && cycle > (float)cycles) return evaltime;
    float yofs = 0.0f;
    if (mode == KLY_CYCLES_REPEAT_OFFSET) {
        yofs = side < 0 ? (float)floor((evaltime - ofs) / cycdx) : (float)ceil((evaltime - ofs) / cycdx);
        yofs *= cycdy;
    }
    if (cyct == 0.0f) {
        evaltime = side == 1 ? lastkey[0] : prevkey[0];
        if (mode == KLY_CYCLES_REPEAT_MIRROR && odd(cycle)) evaltime = side == 1 ? prevkey[0] : lastkey[0];
    } else if (mode == KLY_CYCLES_REPEAT_MIRROR && odd(cycle + 1)) {
        evaltime = side < 0 ? prevkey[0] - cyct : lastkey[0] - cyct;
    } else {
        evaltime = prevkey[0] + cyct;
    }
    if (evaltime < prevkey[0]) evaltime += cycdx;
    if (mode == KLY_CYCLES_REPEAT_OFFSET) *cycyofs = yofs;
    return evaltime;
}

static float stepped_time(const KlyFCurveMod *m, float evaltime) {
    if ((m->flags & KLY_FMOD_STEP_NO_BEFORE) && evaltime < m->stepped.start) return evaltime;
    if ((m->flags & KLY_FMOD_STEP_NO_AFTER) && evaltime > m->stepped.end) return evaltime;
    if (m->stepped.step == 0.0f) return evaltime;
    double snapblock = trunc(((double)evaltime - m->stepped.offset) / m->stepped.step); /* Blender: (int) */
    return (float)(snapblock * m->stepped.step) + m->stepped.offset;
}

static float limits_time(const KlyFCurveMod *m, float evaltime) {
    if ((m->flags & KLY_FMOD_LIMIT_TMIN) && evaltime < m->limits.tmin) return m->limits.tmin;
    if ((m->flags & KLY_FMOD_LIMIT_TMAX) && evaltime > m->limits.tmax) return m->limits.tmax;
    return evaltime;
}

/* Blender's hnoise + turbulence structure over a hash-based gradient noise. */
static float grad(uint32_t h, float x, float y, float z) {
    switch (h & 15u) {
    case 0: return x + y;
    case 1: return -x + y;
    case 2: return x - y;
    case 3: return -x - y;
    case 4: return x + z;
    case 5: return -x + z;
    case 6: return x - z;
    case 7: return -x - z;
    case 8: return y + z;
    case 9: return -y + z;
    case 10: return y - z;
    case 11: return -y - z;
    case 12: return x + y;
    case 13: return -x + y;
    case 14: return -y + z;
    default: return -y - z;
    }
}

static uint32_t lattice(int32_t x, int32_t y, int32_t z) {
    uint64_t h = (uint64_t)(uint32_t)x * 0x9e3779b97f4a7c15ull ^ (uint64_t)(uint32_t)y * 0xc2b2ae3d27d4eb4full ^
                 (uint64_t)(uint32_t)z * 0x165667b19e3779f9ull;
    return (uint32_t)kly_hash_u64(h);
}

static float fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }

static float gradient_noise(float x, float y, float z) {
    /* keep lattice coordinates in int range (the noise repeats far out) */
    if (!(fabsf(x) < 1048576.0f)) x = isfinite(x) ? fmodf(x, 1048576.0f) : 0.0f;
    if (!(fabsf(y) < 1048576.0f)) y = isfinite(y) ? fmodf(y, 1048576.0f) : 0.0f;
    if (!(fabsf(z) < 1048576.0f)) z = isfinite(z) ? fmodf(z, 1048576.0f) : 0.0f;
    float fx = floorf(x), fy = floorf(y), fz = floorf(z);
    int32_t ix = (int32_t)fx, iy = (int32_t)fy, iz = (int32_t)fz;
    x -= fx, y -= fy, z -= fz;
    float u = fade(x), v = fade(y), w = fade(z);
    float n000 = grad(lattice(ix, iy, iz), x, y, z), n100 = grad(lattice(ix + 1, iy, iz), x - 1, y, z);
    float n010 = grad(lattice(ix, iy + 1, iz), x, y - 1, z), n110 = grad(lattice(ix + 1, iy + 1, iz), x - 1, y - 1, z);
    float n001 = grad(lattice(ix, iy, iz + 1), x, y, z - 1), n101 = grad(lattice(ix + 1, iy, iz + 1), x - 1, y, z - 1);
    float n011 = grad(lattice(ix, iy + 1, iz + 1), x, y - 1, z - 1);
    float n111 = grad(lattice(ix + 1, iy + 1, iz + 1), x - 1, y - 1, z - 1);
    float n = lerpf(lerpf(lerpf(n000, n100, u), lerpf(n010, n110, u), v), lerpf(lerpf(n001, n101, u), lerpf(n011, n111, u), v), w);
    return 0.5f + 0.5f * fminf(fmaxf(n, -1.0f), 1.0f);
}

static float hnoise(float size, float x, float y, float z) {
    if (size == 0.0f) return 0.0f;
    return gradient_noise((1.0f + x) / size, (1.0f + y) / size, (1.0f + z) / size);
}

float kly_fcurve_noise(float scale, float x, float y, float z, uint32_t depth) {
    float s, d = 0.5f, div = 1.0f;
    s = hnoise(scale, x, y, z);
    while (depth > 0 && depth < 32) {
        s += d * hnoise(scale * d, x, y, z);
        div += d;
        d *= 0.5f;
        depth--;
    }
    return s / div;
}

static void mod_value(const KlyFCurveMod *m, float t, float cycyofs, float *v) {
    switch (m->type) {
    case KLY_FMOD_GENERATOR: {
        uint32_t order = m->generator.order;
        if (!order) return;
        float value;
        if (m->flags & KLY_FMOD_FACTORISED) {
            value = 1.0f;
            for (uint32_t i = 0; i < order && 2 * i + 1 < KLY_FMOD_MAX_COEFFS; i++)
                value *= m->generator.coeffs[2 * i] * t + m->generator.coeffs[2 * i + 1];
        } else {
            float p = 1.0f;
            value = 0.0f;
            for (uint32_t i = 0; i <= order && i < KLY_FMOD_MAX_COEFFS; i++) {
                if (i) p *= t;
                value += m->generator.coeffs[i] * p;
            }
        }
        if (m->flags & KLY_FMOD_ADDITIVE) *v += value;
        else *v = value;
        break;
    }
    case KLY_FMOD_NOISE: {
        float n = kly_fcurve_noise(m->noise.scale, t - m->noise.offset, m->noise.phase, 0.1f, m->noise.depth);
        switch (m->noise.blend) {
        case KLY_NOISE_ADD: *v = *v + n * m->noise.strength; break;
        case KLY_NOISE_SUBTRACT: *v = *v - n * m->noise.strength; break;
        case KLY_NOISE_MULTIPLY: *v = *v * n * m->noise.strength; break;
        default: *v = *v + (n - 0.5f) * m->noise.strength; break;
        }
        break;
    }
    case KLY_FMOD_CYCLES: *v += cycyofs; break;
    case KLY_FMOD_LIMITS:
        if ((m->flags & KLY_FMOD_LIMIT_VMIN) && *v < m->limits.vmin) *v = m->limits.vmin;
        if ((m->flags & KLY_FMOD_LIMIT_VMAX) && *v > m->limits.vmax) *v = m->limits.vmax;
        break;
    default: break;
    }
}

static float eval_full(const KlyFCurve *c, float t, uint32_t *cursor) {
    KlyFCurveMod stack[ANIM_MAX_MODS + 1];
    uint32_t n = 0;
    if (implicit_cycles(c, &stack[0])) n = 1;
    if (!(c->flags & KLY_FCURVE_MODS_OFF))
        for (uint32_t i = 0; i < c->mod_count && n < ANIM_MAX_MODS + 1; i++) stack[n++] = c->mods[i];
    if (n == 0) {
        float v = eval_keys(c, t, cursor);
        return (c->flags & KLY_FCURVE_DISCRETE) ? floorf(v + 0.5f) : v;
    }
    float ofs[ANIM_MAX_MODS + 1] = { 0 };
    /* time modifiers, last to first */
    for (uint32_t k = n; k-- > 0;) {
        const KlyFCurveMod *m = &stack[k];
        if ((m->flags & KLY_FMOD_MUTED) || !mod_in_range(m, t)) continue;
        float nt;
        switch (m->type) {
        case KLY_FMOD_CYCLES: nt = cycles_time(c, m, t, k == 0, &ofs[k]); break;
        case KLY_FMOD_STEPPED: nt = stepped_time(m, t); break;
        case KLY_FMOD_LIMITS: nt = limits_time(m, t); break;
        default: continue;
        }
        float infl = mod_influence(m, t);
        t = infl * nt + (1.0f - infl) * t;
    }
    float v = eval_keys(c, t, cursor);
    for (uint32_t k = 0; k < n; k++) {
        const KlyFCurveMod *m = &stack[k];
        if ((m->flags & KLY_FMOD_MUTED) || !mod_in_range(m, t)) continue;
        if (m->type == KLY_FMOD_STEPPED) continue;
        float nv = v;
        mod_value(m, t, ofs[k], &nv);
        float infl = mod_influence(m, t);
        v = infl * nv + (1.0f - infl) * v;
    }
    return (c->flags & KLY_FCURVE_DISCRETE) ? floorf(v + 0.5f) : v;
}

float kly_fcurve_eval(const KlyFCurve *c, float time) { return eval_full(c, time, NULL); }
float kly_fcurve_eval_cursor(const KlyFCurve *c, float time, uint32_t *cursor) { return eval_full(c, time, cursor); }
