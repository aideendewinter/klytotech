/* Shift effects: .kfx parsing and writing, curves and blend evaluation. */
#include "kly/shift_fx.h"

#include "kly/fs.h"
#include "kly/log.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static const char *const k_composites[] = { "crossfade", "dissolve", "radial-wipe", "heat-haze" };
static const char *const k_interp[] = { "linear", "step", "smooth" };

KlyFxComposite kly_fx_composite_from_name(const char *name) {
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(k_composites); ++i)
        if (name && strcmp(name, k_composites[i]) == 0) return (KlyFxComposite)i;
    return KLY_FX_CUSTOM;
}

const char *kly_fx_composite_name(KlyFxComposite c) {
    return (uint32_t)c < KLY_ARRAY_COUNT(k_composites) ? k_composites[c] : "custom";
}

static void copy_name(char *dst, size_t cap, const char *src) {
    snprintf(dst, cap, "%s", src ? src : "");
}

void kly_shift_fx_builtin(KlyFxComposite c, KlyShiftFx *out) {
    memset(out, 0, sizeof *out);
    if (c >= KLY_FX_CUSTOM) c = KLY_FX_CROSSFADE;
    copy_name(out->composite, sizeof out->composite, kly_fx_composite_name(c));
    out->builtin = (uint32_t)c;
    KlyCurve t = { .name = "t", .key_count = 2, .keys = { { 0, 0, KLY_CURVE_LINEAR }, { 1, 1, KLY_CURVE_LINEAR } } };
    kly_shift_fx_set_curve(out, &t);
}

/* ---- curves ------------------------------------------------------------------------ */

float kly_curve_eval(const KlyCurve *c, float u) {
    if (!c || !c->key_count) return 0.0f;
    const KlyCurveKey *k = c->keys;
    /* NaN fails every comparison: it takes the first key, never a slot past the last. */
    if (!(u > k[0].time)) return k[0].value;
    uint32_t n = c->key_count;
    if (u >= k[n - 1].time) return k[n - 1].value;
    uint32_t i = 0;
    while (i + 1 < n && !(u < k[i + 1].time)) i++;
    const KlyCurveKey *a = &k[i], *b = &k[i + 1];
    float span = b->time - a->time;
    if (span <= 0.0f || a->interp == KLY_CURVE_STEP) return a->value;
    float f = (u - a->time) / span;
    if (a->interp == KLY_CURVE_SMOOTH) f = f * f * (3.0f - 2.0f * f);
    return a->value + (b->value - a->value) * f;
}

const KlyCurve *kly_shift_fx_curve(const KlyShiftFx *fx, const char *name) {
    for (uint32_t i = 0; fx && i < fx->curve_count; ++i)
        if (strcmp(fx->curves[i].name, name) == 0) return &fx->curves[i];
    return NULL;
}

float kly_shift_fx_eval(const KlyShiftFx *fx, const char *name, float u, float dflt) {
    const KlyCurve *c = kly_shift_fx_curve(fx, name);
    return c && c->key_count ? kly_curve_eval(c, u) : dflt;
}

static int key_cmp(const void *x, const void *y) {
    const KlyCurveKey *a = x, *b = y;
    return a->time < b->time ? -1 : (a->time > b->time ? 1 : 0);
}

static void sort_keys(KlyCurve *c) {
    /* Insertion sort: stable, so equal times keep file order (step jumps). */
    for (uint32_t i = 1; i < c->key_count; ++i) {
        KlyCurveKey k = c->keys[i];
        uint32_t j = i;
        while (j > 0 && key_cmp(&c->keys[j - 1], &k) > 0) {
            c->keys[j] = c->keys[j - 1];
            j--;
        }
        c->keys[j] = k;
    }
}

bool kly_shift_fx_set_curve(KlyShiftFx *fx, const KlyCurve *c) {
    KlyCurve *dst = (KlyCurve *)kly_shift_fx_curve(fx, c->name);
    if (!dst) {
        if (fx->curve_count == KLY_FX_MAX_CURVES) return false;
        dst = &fx->curves[fx->curve_count++];
    }
    *dst = *c;
    if (dst->key_count > KLY_FX_MAX_KEYS) dst->key_count = KLY_FX_MAX_KEYS;
    sort_keys(dst);
    return true;
}

static bool is_camera_curve(const char *name) { return !strcmp(name, "shake") || !strcmp(name, "fov"); }

void kly_shift_fx_blend(const KlyShiftFx *fx, float u, KlyShiftBlend *out) {
    u = KLY_CLAMP(u, 0.0f, 1.0f);
    out->u = u;
    out->t = KLY_CLAMP(kly_shift_fx_eval(fx, "t", u, u), 0.0f, 1.0f);
    out->composite = fx->builtin;
    out->shader = fx->composite;
    memset(out->params, 0, sizeof out->params);
    uint32_t p = 0;
    for (uint32_t i = 0; i < fx->curve_count && p < KLY_FX_MAX_PARAMS; ++i) {
        const KlyCurve *c = &fx->curves[i];
        if (!strcmp(c->name, "t") || is_camera_curve(c->name)) continue;
        out->params[p++] = kly_curve_eval(c, u);
    }
    out->shake = kly_shift_fx_eval(fx, "shake", u, 0.0f);
    out->fov_offset_deg = kly_shift_fx_eval(fx, "fov", u, 0.0f);
}

/* Smooth noise in -1..1 over x from hashed integer points (axis picks the
 * sequence): the same x always gives the same value. */
static float shake_noise(double x, uint32_t axis) {
    double f = floor(x);
    int64_t i = (int64_t)f;
    float u = (float)(x - f);
    float v[2];
    for (int k = 0; k < 2; ++k) {
        uint64_t key[2] = { (uint64_t)(i + k), axis };
        v[k] = (float)(kly_hash_bytes(key, sizeof key, 0x7368616b65ull) >> 40) / (float)(1u << 24) * 2.0f - 1.0f;
    }
    u = u * u * (3.0f - 2.0f * u);
    return v[0] + (v[1] - v[0]) * u;
}

#define FX_SHAKE_DEG 1.5f
#define FX_SHAKE_HZ 14.0
void kly_shift_fx_camera(const KlyShiftBlend *b, double seconds, double *fov_deg, KlyQuat *rot) {
    if (fov_deg) *fov_deg = KLY_CLAMP(*fov_deg + b->fov_offset_deg, 1.0, 179.0);
    if (b->shake == 0 || !rot) return;
    double x = seconds * FX_SHAKE_HZ;
    float a = b->shake * FX_SHAKE_DEG * KLY_DEG2RAD;
    float pitch = shake_noise(x, 0) * a, yaw = shake_noise(x, 1) * a, roll = shake_noise(x, 2) * a * 0.5f;
    KlyQuat q = kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), yaw),
                             kly_quat_mul(kly_quat_axis_angle(kly_v3(1, 0, 0), pitch), kly_quat_axis_angle(kly_v3(0, 0, 1), roll)));
    *rot = kly_quat_norm(kly_quat_mul(*rot, q));
}

/* ---- parsing ------------------------------------------------------------------------- */

typedef struct Rd {
    const char *file;
    KlyStrBuf *err;
    bool ok;
} Rd;

static void fail(Rd *rd, uint32_t line, const char *fmt, ...) KLY_PRINTF(3, 4);
static void fail(Rd *rd, uint32_t line, const char *fmt, ...) {
    if (!rd->ok) return;
    rd->ok = false;
    if (!rd->err) return;
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    kly_sb_appendf(rd->err, "%s:%u: %s\n", rd->file ? rd->file : "<kfx>", line, msg);
}

static const char *arg_str(const KlyKdlNode *n, uint32_t i) {
    const KlyKdlValue *v = kly_kdl_get_arg(n, i);
    return v && v->type == KLY_KDL_STRING ? v->s : NULL;
}

static bool arg_num(const KlyKdlNode *n, uint32_t i, float *out) {
    const KlyKdlValue *v = kly_kdl_get_arg(n, i);
    if (!v || !kly_kdl_is_number(v)) return false;
    *out = (float)kly_kdl_as_float(v, 0);
    return true;
}

static bool prop_num(Rd *rd, const KlyKdlNode *n, const char *key, float *out) {
    const KlyKdlValue *v = kly_kdl_get_prop(n, key);
    if (!v) return true;
    if (!kly_kdl_is_number(v)) {
        fail(rd, n->line, "%s must be a number", key);
        return false;
    }
    *out = (float)kly_kdl_as_float(v, 0);
    return true;
}

static bool name_fits(Rd *rd, const KlyKdlNode *n, const char *s, size_t cap, const char *what) {
    if (!s || !*s) {
        fail(rd, n->line, "%s needs a name", what);
        return false;
    }
    if (strlen(s) >= cap) {
        fail(rd, n->line, "%s name \"%s\" is too long", what, s);
        return false;
    }
    return true;
}

static void read_curve(Rd *rd, KlyShiftFx *fx, const KlyKdlNode *n, const char *name) {
    if (!name_fits(rd, n, name, KLY_FX_NAME_MAX, "curve")) return;
    if (kly_shift_fx_curve(fx, name)) {
        fail(rd, n->line, "curve \"%s\" is defined twice", name);
        return;
    }
    if (fx->curve_count == KLY_FX_MAX_CURVES) {
        fail(rd, n->line, "more than %u curves", KLY_FX_MAX_CURVES);
        return;
    }
    KlyCurve c = { .key_count = 0 };
    copy_name(c.name, sizeof c.name, name);
    kly_kdl_foreach_child(n, k) {
        if (strcmp(k->name, "key") != 0) {
            fail(rd, k->line, "unknown node \"%s\" in a curve (expected key)", k->name);
            return;
        }
        if (c.key_count == KLY_FX_MAX_KEYS) {
            fail(rd, k->line, "more than %u keys", KLY_FX_MAX_KEYS);
            return;
        }
        KlyCurveKey key = { 0 };
        if (!arg_num(k, 0, &key.time) || !arg_num(k, 1, &key.value)) {
            fail(rd, k->line, "key needs a time and a value");
            return;
        }
        if (!(key.time >= 0.0f && key.time <= 1.0f) || !isfinite(key.value)) {
            fail(rd, k->line, "key time must be within 0..1 and the value finite");
            return;
        }
        const char *interp = kly_kdl_as_str(kly_kdl_get_prop(k, "interp"), "linear");
        uint32_t ii = 0;
        while (ii < KLY_ARRAY_COUNT(k_interp) && strcmp(interp, k_interp[ii]) != 0) ii++;
        if (ii == KLY_ARRAY_COUNT(k_interp)) {
            fail(rd, k->line, "unknown interp \"%s\" (linear, step, smooth)", interp);
            return;
        }
        key.interp = ii;
        c.keys[c.key_count++] = key;
    }
    kly_shift_fx_set_curve(fx, &c);
}

static void read_post(Rd *rd, KlyShiftFx *fx, const KlyKdlNode *n) {
    const char *world = arg_str(n, 0);
    if (!name_fits(rd, n, world, KLY_FX_NAME_MAX, "post")) return;
    if (fx->post_count == KLY_FX_MAX_POST) {
        fail(rd, n->line, "more than %u post blocks", KLY_FX_MAX_POST);
        return;
    }
    KlyFxPost p = { .tint = { 1, 1, 1 } };
    copy_name(p.world, sizeof p.world, world);
    if (!prop_num(rd, n, "desaturate", &p.desaturate) || !prop_num(rd, n, "distortion", &p.distortion)) return;
    kly_kdl_foreach_child(n, c) {
        if (strcmp(c->name, "tint") != 0 || !arg_num(c, 0, &p.tint.x) || !arg_num(c, 1, &p.tint.y) ||
            !arg_num(c, 2, &p.tint.z)) {
            fail(rd, c->line, "post accepts tint r g b");
            return;
        }
    }
    fx->post[fx->post_count++] = p;
}

static void read_cue(Rd *rd, KlyShiftFx *fx, const KlyKdlNode *n) {
    const char *name = arg_str(n, 0);
    if (!name_fits(rd, n, name, sizeof fx->cues[0].name, "cue")) return;
    if (fx->cue_count == KLY_FX_MAX_CUES) {
        fail(rd, n->line, "more than %u cues", KLY_FX_MAX_CUES);
        return;
    }
    KlyFxCue c = { .at = 0 };
    copy_name(c.name, sizeof c.name, name);
    if (!prop_num(rd, n, "at", &c.at)) return;
    if (!(c.at >= 0.0f && c.at <= 1.0f)) {
        fail(rd, n->line, "cue time must be within 0..1");
        return;
    }
    /* Keep cues sorted by time, file order on ties. */
    uint32_t i = fx->cue_count;
    while (i > 0 && fx->cues[i - 1].at > c.at) {
        fx->cues[i] = fx->cues[i - 1];
        i--;
    }
    fx->cues[i] = c;
    fx->cue_count++;
}

bool kly_shift_fx_parse(KlyStr text, const char *file, KlyShiftFx *out, KlyStrBuf *err) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    Rd rd = { file, err, true };
    if (!kly_kdl_parse(&d, text)) {
        fail(&rd, d.error_line, "%s", d.error);
        kly_kdl_free(&d);
        return false;
    }
    KlyShiftFx fx;
    memset(&fx, 0, sizeof fx);
    copy_name(fx.composite, sizeof fx.composite, "crossfade");
    bool seen_kfx = false;
    kly_kdl_foreach_child(&d.root, n) {
        if (!rd.ok) break;
        if (!strcmp(n->name, "kfx")) {
            seen_kfx = true;
            int64_t v = kly_kdl_as_int(kly_kdl_get_prop(n, "version"), 1);
            if (v != 1) fail(&rd, n->line, "unsupported kfx version %lld", (long long)v);
        } else if (!strcmp(n->name, "composite")) {
            const char *c = arg_str(n, 0);
            if (name_fits(&rd, n, c, sizeof fx.composite, "composite")) copy_name(fx.composite, sizeof fx.composite, c);
        } else if (!strcmp(n->name, "duration")) {
            if (!arg_num(n, 0, &fx.duration_s) || !(fx.duration_s >= 0.0f) || !isfinite(fx.duration_s))
                fail(&rd, n->line, "duration needs a non-negative number of seconds");
        } else if (!strcmp(n->name, "curve")) {
            read_curve(&rd, &fx, n, arg_str(n, 0));
        } else if (!strcmp(n->name, "post")) {
            read_post(&rd, &fx, n);
        } else if (!strcmp(n->name, "cue")) {
            read_cue(&rd, &fx, n);
        } else if (!strcmp(n->name, "camera")) {
            kly_kdl_foreach_child(n, c) {
                if (!is_camera_curve(c->name)) {
                    fail(&rd, c->line, "camera accepts shake and fov curves");
                    break;
                }
                read_curve(&rd, &fx, c, c->name);
            }
        } else {
            fail(&rd, n->line, "unknown node \"%s\"", n->name);
        }
    }
    if (rd.ok && !seen_kfx) fail(&rd, 1, "missing \"kfx\" header node");
    kly_kdl_free(&d);
    if (!rd.ok) return false;
    fx.builtin = (uint32_t)kly_fx_composite_from_name(fx.composite);
    *out = fx;
    return true;
}

bool kly_shift_fx_load(const char *path, KlyShiftFx *out, KlyStrBuf *err) {
    size_t size;
    char *text = kly_fs_read(path, &size);
    if (!text) {
        if (err) kly_sb_appendf(err, "%s: cannot read\n", path);
        return false;
    }
    bool ok = kly_shift_fx_parse((KlyStr){ text, size }, path, out, err);
    kly_free(text);
    return ok;
}

/* ---- writing ----------------------------------------------------------------------------- */

/* The double whose shortest text is the float's shortest text, so 0.6f is
 * written "0.6" and reads back as 0.6f. */
static KlyKdlValue num(float f) {
    char buf[32];
    kly_format_float(f, buf, sizeof buf);
    return kly_kdl_float(strtod(buf, NULL));
}

static void write_keys(KlyKdlDoc *d, KlyKdlNode *parent, const KlyCurve *c) {
    for (uint32_t i = 0; i < c->key_count; ++i) {
        KlyKdlNode *k = kly_kdl_add(d, parent, "key");
        kly_kdl_arg(d, k, num(c->keys[i].time));
        kly_kdl_arg(d, k, num(c->keys[i].value));
        if (c->keys[i].interp != KLY_CURVE_LINEAR && c->keys[i].interp < KLY_ARRAY_COUNT(k_interp))
            kly_kdl_prop(d, k, "interp", kly_kdl_str(d, k_interp[c->keys[i].interp]));
    }
}

void kly_shift_fx_write(const KlyShiftFx *fx, KlyStrBuf *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_kdl_prop(&d, kly_kdl_add(&d, NULL, "kfx"), "version", kly_kdl_int(1));
    kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "composite"), kly_kdl_str(&d, fx->composite));
    if (fx->duration_s > 0) kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "duration"), num(fx->duration_s));
    for (uint32_t i = 0; i < fx->curve_count; ++i) {
        const KlyCurve *c = &fx->curves[i];
        if (is_camera_curve(c->name)) continue;
        KlyKdlNode *n = kly_kdl_add(&d, NULL, "curve");
        kly_kdl_arg(&d, n, kly_kdl_str(&d, c->name));
        write_keys(&d, n, c);
    }
    for (uint32_t i = 0; i < fx->post_count; ++i) {
        const KlyFxPost *p = &fx->post[i];
        KlyKdlNode *n = kly_kdl_add(&d, NULL, "post");
        kly_kdl_arg(&d, n, kly_kdl_str(&d, p->world));
        kly_kdl_prop(&d, n, "desaturate", num(p->desaturate));
        kly_kdl_prop(&d, n, "distortion", num(p->distortion));
        KlyKdlNode *t = kly_kdl_add(&d, n, "tint");
        kly_kdl_arg(&d, t, num(p->tint.x));
        kly_kdl_arg(&d, t, num(p->tint.y));
        kly_kdl_arg(&d, t, num(p->tint.z));
    }
    for (uint32_t i = 0; i < fx->cue_count; ++i) {
        KlyKdlNode *n = kly_kdl_add(&d, NULL, "cue");
        kly_kdl_arg(&d, n, kly_kdl_str(&d, fx->cues[i].name));
        kly_kdl_prop(&d, n, "at", num(fx->cues[i].at));
    }
    const KlyCurve *shake = kly_shift_fx_curve(fx, "shake"), *fov = kly_shift_fx_curve(fx, "fov");
    if (shake || fov) {
        KlyKdlNode *cam = kly_kdl_add(&d, NULL, "camera");
        if (shake) write_keys(&d, kly_kdl_add(&d, cam, "shake"), shake);
        if (fov) write_keys(&d, kly_kdl_add(&d, cam, "fov"), fov);
    }
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
}
