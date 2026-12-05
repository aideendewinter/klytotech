/* Animation clips: storage, the .kanim text format, override layers and the
 * editing API (see anim_clip.h). */
#include "anim_internal.h"

#include "kly/fs.h"

#include <math.h>
#include <stdio.h>

#define LAYER_EPS 1e-4f

static char *dup_or_null(const char *s) { return s ? kly_strdup(s) : NULL; }

/* ---- channels ---- */

static void channel_free(KlyChannel *ch) {
    kly_free(ch->path);
    kly_free(ch->group);
    kly_free(ch->deleted);
    kly_fcurve_free(&ch->curve);
    memset(ch, 0, sizeof *ch);
}

static void channel_copy(KlyChannel *dst, const KlyChannel *src) {
    *dst = *src;
    dst->path = dup_or_null(src->path);
    dst->group = dup_or_null(src->group);
    kly_fcurve_copy(&dst->curve, &src->curve);
    dst->deleted = NULL;
    if (src->deleted_count) {
        dst->deleted = (float *)kly_alloc(sizeof(float) * src->deleted_count);
        memcpy(dst->deleted, src->deleted, sizeof(float) * src->deleted_count);
    }
}

static void channel_init(KlyChannel *ch, const char *path, uint32_t index) {
    memset(ch, 0, sizeof *ch);
    ch->path = kly_strdup(path);
    ch->index = index;
    kly_fcurve_init(&ch->curve);
}

/* ---- clips ---- */

void kly_clip_init(KlyClip *c, const char *name) {
    memset(c, 0, sizeof *c);
    c->name = kly_strdup(name ? name : "");
    c->fps = 30.0f;
}

void kly_clip_free(KlyClip *c) {
    kly_free(c->name);
    kly_vec_foreach(KlyChannel, ch, &c->channels) channel_free(ch);
    kly_vec_free(&c->channels);
    kly_vec_foreach(KlyClipEvent, e, &c->events) {
        kly_free(e->name);
        kly_free(e->payload);
    }
    kly_vec_free(&c->events);
    kly_vec_foreach(KlyMarker, m, &c->markers) kly_free(m->name);
    kly_vec_free(&c->markers);
    kly_vec_foreach(KlyVertexCache, vc, &c->caches) {
        kly_free(vc->name);
        kly_free(vc->positions);
    }
    kly_vec_free(&c->caches);
    kly_vec_free(&c->flipbook);
    memset(c, 0, sizeof *c);
}

static void cache_copy(KlyVertexCache *d, const KlyVertexCache *s) {
    *d = *s;
    d->name = dup_or_null(s->name);
    size_t n = (size_t)s->vertex_count * s->frame_count;
    d->positions = n ? (KlyVec3 *)kly_alloc(sizeof(KlyVec3) * n) : NULL;
    if (n) memcpy(d->positions, s->positions, sizeof(KlyVec3) * n);
}

void kly_clip_copy(KlyClip *dst, const KlyClip *src) {
    memset(dst, 0, sizeof *dst);
    dst->name = kly_strdup(src->name ? src->name : "");
    dst->guid = src->guid;
    dst->source = src->source;
    dst->fps = src->fps;
    dst->start = src->start;
    dst->end = src->end;
    dst->flags = src->flags;
    kly_vec_reserve(&dst->channels, src->channels.len);
    for (uint32_t i = 0; i < src->channels.len; i++) channel_copy(kly_vec_push_zero(&dst->channels), &src->channels.data[i]);
    for (uint32_t i = 0; i < src->events.len; i++) {
        const KlyClipEvent *e = &src->events.data[i];
        kly_vec_push(&dst->events, ((KlyClipEvent){ e->time, dup_or_null(e->name), dup_or_null(e->payload), e->value }));
    }
    for (uint32_t i = 0; i < src->markers.len; i++)
        kly_vec_push(&dst->markers, ((KlyMarker){ src->markers.data[i].time, dup_or_null(src->markers.data[i].name) }));
    for (uint32_t i = 0; i < src->caches.len; i++) cache_copy(kly_vec_push_zero(&dst->caches), &src->caches.data[i]);
    for (uint32_t i = 0; i < src->flipbook.len; i++) kly_vec_push(&dst->flipbook, src->flipbook.data[i]);
}

static uint64_t hash_str(const char *s, uint64_t h) { return kly_hash_bytes(s ? s : "", s ? strlen(s) + 1 : 1, h); }

uint64_t kly_clip_hash(const KlyClip *c) {
    uint64_t h = hash_str(c->name, 0x6b616e696dull);
    uint64_t hdr[3] = { c->guid, c->source, c->flags };
    h = kly_hash_bytes(hdr, sizeof hdr, h);
    float f[3] = { c->fps, c->start, c->end };
    h = kly_hash_bytes(f, sizeof f, h);
    for (uint32_t i = 0; i < c->channels.len; i++) {
        const KlyChannel *ch = &c->channels.data[i];
        h = hash_str(ch->path, h);
        h = hash_str(ch->group, h);
        uint32_t u[5] = { ch->index, ch->rotation_mode, ch->mode, ch->deleted_count,
                          (uint32_t)ch->has_extrapolation | ((uint32_t)ch->has_mods << 1) };
        h = kly_hash_bytes(u, sizeof u, h);
        float o[2] = { ch->value_offset, ch->time_shift };
        h = kly_hash_bytes(o, sizeof o, h);
        if (ch->deleted_count) h = kly_hash_bytes(ch->deleted, sizeof(float) * ch->deleted_count, h);
        h = kly_fcurve_hash(&ch->curve, h);
    }
    for (uint32_t i = 0; i < c->events.len; i++) {
        const KlyClipEvent *e = &c->events.data[i];
        float ev[2] = { e->time, e->value };
        h = kly_hash_bytes(ev, sizeof ev, hash_str(e->payload, hash_str(e->name, h)));
    }
    for (uint32_t i = 0; i < c->markers.len; i++)
        h = kly_hash_bytes(&c->markers.data[i].time, sizeof(float), hash_str(c->markers.data[i].name, h));
    for (uint32_t i = 0; i < c->caches.len; i++) {
        const KlyVertexCache *vc = &c->caches.data[i];
        float cf[2] = { vc->fps, vc->start };
        uint32_t cu[2] = { vc->vertex_count, vc->frame_count };
        h = kly_hash_bytes(cu, sizeof cu, kly_hash_bytes(cf, sizeof cf, hash_str(vc->name, h)));
        size_t n = (size_t)vc->vertex_count * vc->frame_count;
        if (n) h = kly_hash_bytes(vc->positions, sizeof(KlyVec3) * n, h);
    }
    for (uint32_t i = 0; i < c->flipbook.len; i++) {
        const KlyFlipbookFrame *fr = &c->flipbook.data[i];
        uint64_t fu[4] = { fr->model, fr->mesh, fr->material, fr->image };
        h = kly_hash_bytes(fu, sizeof fu, h);
    }
    return h;
}

bool kly_clip_equal(const KlyClip *a, const KlyClip *b) { return kly_clip_hash(a) == kly_clip_hash(b); }

int32_t kly_clip_find_channel(const KlyClip *c, const char *path, uint32_t index) {
    for (uint32_t i = 0; i < c->channels.len; i++)
        if (c->channels.data[i].index == index && strcmp(c->channels.data[i].path, path) == 0) return (int32_t)i;
    return -1;
}

KlyChannel *kly_clip_channel(KlyClip *c, const char *path, uint32_t index) {
    int32_t i = kly_clip_find_channel(c, path, index);
    if (i >= 0) return &c->channels.data[i];
    KlyChannel *ch = kly_vec_push_zero(&c->channels);
    channel_init(ch, path, index);
    if (c->source) ch->mode = KLY_CHANNEL_MERGE;
    return ch;
}

bool kly_clip_remove_channel(KlyClip *c, uint32_t channel) {
    if (channel >= c->channels.len) return false;
    channel_free(&c->channels.data[channel]);
    kly_vec_remove_at(&c->channels, channel);
    return true;
}

static void insert_event(KlyClip *c, KlyClipEvent ev) {
    uint32_t i = c->events.len;
    while (i > 0 && c->events.data[i - 1].time > ev.time) i--;
    kly_vec_insert_at(&c->events, i, ev);
}

void kly_clip_add_event(KlyClip *c, float time, const char *name, const char *payload, float value) {
    insert_event(c, (KlyClipEvent){ time, kly_strdup(name ? name : ""), dup_or_null(payload), value });
}

void kly_clip_add_marker(KlyClip *c, float time, const char *name) {
    uint32_t i = c->markers.len;
    while (i > 0 && c->markers.data[i - 1].time > time) i--;
    kly_vec_insert_at(&c->markers, i, ((KlyMarker){ time, kly_strdup(name ? name : "") }));
}

void kly_clip_fit_range(KlyClip *c) {
    bool any = false;
    float lo = 0, hi = 0;
    kly_vec_foreach(KlyChannel, ch, &c->channels) {
        if (!ch->curve.key_count) continue;
        float s, e;
        kly_fcurve_range(&ch->curve, &s, &e);
        if (!any || s < lo) lo = s;
        if (!any || e > hi) hi = e;
        any = true;
    }
    if (any) c->start = lo, c->end = hi;
}

static int cmp_event(const void *a, const void *b) {
    float x = ((const KlyClipEvent *)a)->time, y = ((const KlyClipEvent *)b)->time;
    return x < y ? -1 : x > y;
}

void kly_clip_finish(KlyClip *c) {
    /* stable sorts: insertion, sizes are small */
    for (uint32_t i = 1; i < c->events.len; i++) {
        KlyClipEvent e = c->events.data[i];
        uint32_t j = i;
        while (j > 0 && cmp_event(&c->events.data[j - 1], &e) > 0) {
            c->events.data[j] = c->events.data[j - 1];
            j--;
        }
        c->events.data[j] = e;
    }
    for (uint32_t i = 1; i < c->markers.len; i++) {
        KlyMarker m = c->markers.data[i];
        uint32_t j = i;
        while (j > 0 && c->markers.data[j - 1].time > m.time) {
            c->markers.data[j] = c->markers.data[j - 1];
            j--;
        }
        c->markers.data[j] = m;
    }
    kly_vec_foreach(KlyChannel, ch, &c->channels) kly_fcurve_finish(&ch->curve);
}

/* ---- vertex caches ---- */

void kly_vertex_cache_sample(const KlyVertexCache *vc, float t, KlyVec3 *out) {
    if (!vc->frame_count || !vc->vertex_count) return;
    float f = (t - vc->start) * (vc->fps > 0 ? vc->fps : 30.0f);
    if (!(f > 0)) f = 0;
    float maxf = (float)(vc->frame_count - 1);
    if (f > maxf) f = maxf;
    uint32_t i0 = (uint32_t)f, i1 = i0 + 1 < vc->frame_count ? i0 + 1 : i0;
    float a = f - (float)i0;
    const KlyVec3 *p0 = vc->positions + (size_t)i0 * vc->vertex_count, *p1 = vc->positions + (size_t)i1 * vc->vertex_count;
    for (uint32_t v = 0; v < vc->vertex_count; v++) out[v] = kly_v3_lerp(p0[v], p1[v], a);
}

/* ---- text format ---- */

static const char *const rot_names[KLY_ROT_MODE_COUNT] = { "quat", "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX", "axis-angle" };
static const char *const mode_names[3] = { "replace", "merge", "remove" };
static const char *const cycles_names[4] = { "off", "repeat", "repeat-offset", "mirror" };
static const char *const noise_names[4] = { "replace", "add", "subtract", "multiply" };

static bool name_index(const char *s, const char *const *names, uint32_t n, uint32_t *out) {
    for (uint32_t i = 0; s && i < n; i++)
        if (strcmp(s, names[i]) == 0) {
            *out = i;
            return true;
        }
    return false;
}

static void put_f(KlyKdlDoc *d, KlyKdlNode *n, const char *key, float v) { kly_kdl_prop(d, n, key, kly_kdl_float(v)); }
static void arg_f(KlyKdlDoc *d, KlyKdlNode *n, float v) { kly_kdl_arg(d, n, kly_kdl_float(v)); }
static void put_s(KlyKdlDoc *d, KlyKdlNode *n, const char *key, const char *v) { kly_kdl_prop(d, n, key, kly_kdl_str(d, v)); }

static bool key_handles_explicit(const KlyKeyframe *k) {
    return k->left_type == KLY_HANDLE_FREE || k->left_type == KLY_HANDLE_ALIGNED || k->right_type == KLY_HANDLE_FREE ||
           k->right_type == KLY_HANDLE_ALIGNED;
}

static void write_key(KlyKdlDoc *d, KlyKdlNode *parent, const KlyKeyframe *k, bool single) {
    KlyKdlNode *n = kly_kdl_add(d, parent, "key");
    arg_f(d, n, k->time);
    arg_f(d, n, k->value);
    if (k->interp != KLY_INTERP_BEZIER) put_s(d, n, "interp", kly_interp_name((KlyInterp)k->interp));
    if (k->easing != KLY_EASE_AUTO) put_s(d, n, "easing", kly_easing_name((KlyEasing)k->easing));
    if (k->left_type != KLY_HANDLE_AUTO_CLAMPED) put_s(d, n, "left", kly_handle_name((KlyHandleType)k->left_type));
    if (k->right_type != KLY_HANDLE_AUTO_CLAMPED) put_s(d, n, "right", kly_handle_name((KlyHandleType)k->right_type));
    /* Handles of auto / vector keys are recomputed on load, except on a
     * curve of one key (nothing to compute from). */
    if (key_handles_explicit(k) || single) {
        put_f(d, n, "lt", k->left_time);
        put_f(d, n, "lv", k->left_value);
        put_f(d, n, "rt", k->right_time);
        put_f(d, n, "rv", k->right_value);
    }
    if (k->back != 1.70158f) put_f(d, n, "back", k->back);
    if (k->amplitude != 0.8f) put_f(d, n, "amplitude", k->amplitude);
    if (k->period != ANIM_DEFAULT_PERIOD) put_f(d, n, "period", k->period);
    if (k->type != KLY_KEY_KEYFRAME) put_s(d, n, "type", kly_key_type_name((KlyKeyType)k->type));
}

static void write_mod(KlyKdlDoc *d, KlyKdlNode *parent, const KlyFCurveMod *m) {
    KlyKdlNode *n = kly_kdl_add(d, parent, "mod");
    kly_kdl_arg(d, n, kly_kdl_str(d, kly_fcurve_mod_name((KlyFCurveModType)m->type)));
    if (m->flags & KLY_FMOD_MUTED) kly_kdl_prop(d, n, "muted", kly_kdl_bool(true));
    if (m->flags & KLY_FMOD_USE_INFLUENCE) put_f(d, n, "influence", m->influence);
    if (m->flags & KLY_FMOD_RANGE) {
        put_f(d, n, "range_start", m->range_start);
        put_f(d, n, "range_end", m->range_end);
        put_f(d, n, "blend_in", m->blend_in);
        put_f(d, n, "blend_out", m->blend_out);
    }
    switch (m->type) {
    case KLY_FMOD_GENERATOR: {
        kly_kdl_prop(d, n, "order", kly_kdl_int(m->generator.order));
        if (m->flags & KLY_FMOD_ADDITIVE) kly_kdl_prop(d, n, "additive", kly_kdl_bool(true));
        if (m->flags & KLY_FMOD_FACTORISED) kly_kdl_prop(d, n, "factorised", kly_kdl_bool(true));
        KlyKdlNode *cn = kly_kdl_add(d, n, "coeffs");
        uint32_t cnt = (m->flags & KLY_FMOD_FACTORISED) ? 2 * m->generator.order : m->generator.order + 1;
        for (uint32_t i = 0; i < cnt && i < KLY_FMOD_MAX_COEFFS; i++) arg_f(d, cn, m->generator.coeffs[i]);
        break;
    }
    case KLY_FMOD_NOISE:
        put_s(d, n, "blend", noise_names[m->noise.blend < 4 ? m->noise.blend : 0]);
        put_f(d, n, "scale", m->noise.scale);
        put_f(d, n, "strength", m->noise.strength);
        put_f(d, n, "phase", m->noise.phase);
        put_f(d, n, "offset", m->noise.offset);
        kly_kdl_prop(d, n, "depth", kly_kdl_int(m->noise.depth));
        break;
    case KLY_FMOD_CYCLES:
        put_s(d, n, "before", cycles_names[m->cycles.before < 4 ? m->cycles.before : 0]);
        put_s(d, n, "after", cycles_names[m->cycles.after < 4 ? m->cycles.after : 0]);
        if (m->cycles.before_count) kly_kdl_prop(d, n, "before_count", kly_kdl_int(m->cycles.before_count));
        if (m->cycles.after_count) kly_kdl_prop(d, n, "after_count", kly_kdl_int(m->cycles.after_count));
        break;
    case KLY_FMOD_STEPPED:
        put_f(d, n, "step", m->stepped.step);
        put_f(d, n, "offset", m->stepped.offset);
        if (m->flags & KLY_FMOD_STEP_NO_BEFORE) put_f(d, n, "start", m->stepped.start);
        if (m->flags & KLY_FMOD_STEP_NO_AFTER) put_f(d, n, "end", m->stepped.end);
        break;
    case KLY_FMOD_LIMITS:
        if (m->flags & KLY_FMOD_LIMIT_TMIN) put_f(d, n, "tmin", m->limits.tmin);
        if (m->flags & KLY_FMOD_LIMIT_TMAX) put_f(d, n, "tmax", m->limits.tmax);
        if (m->flags & KLY_FMOD_LIMIT_VMIN) put_f(d, n, "vmin", m->limits.vmin);
        if (m->flags & KLY_FMOD_LIMIT_VMAX) put_f(d, n, "vmax", m->limits.vmax);
        break;
    default: break;
    }
}

static void write_channel(KlyKdlDoc *d, KlyKdlNode *parent, const KlyChannel *ch, bool layer) {
    KlyKdlNode *n = kly_kdl_add(d, parent, "channel");
    kly_kdl_arg(d, n, kly_kdl_str(d, ch->path));
    kly_kdl_prop(d, n, "index", kly_kdl_int(ch->index));
    if (ch->group) put_s(d, n, "group", ch->group);
    if (ch->rotation_mode) put_s(d, n, "rotation", rot_names[ch->rotation_mode < KLY_ROT_MODE_COUNT ? ch->rotation_mode : 0]);
    if (layer && ch->mode != KLY_CHANNEL_MERGE) put_s(d, n, "mode", mode_names[ch->mode < 3 ? ch->mode : 0]);
    if (!layer && ch->mode != KLY_CHANNEL_REPLACE) put_s(d, n, "mode", mode_names[ch->mode < 3 ? ch->mode : 0]);
    if (ch->curve.extrapolation != KLY_EXTRAP_CONSTANT || ch->has_extrapolation)
        put_s(d, n, "extrapolation", kly_extrapolation_name((KlyExtrapolation)ch->curve.extrapolation));
    if (ch->curve.smoothing != KLY_SMOOTH_CONT_ACCEL) put_s(d, n, "smoothing", "none");
    if (ch->curve.flags & KLY_FCURVE_MUTED) kly_kdl_prop(d, n, "muted", kly_kdl_bool(true));
    if (ch->curve.flags & KLY_FCURVE_LOCKED) kly_kdl_prop(d, n, "locked", kly_kdl_bool(true));
    if (ch->curve.flags & KLY_FCURVE_DISCRETE) kly_kdl_prop(d, n, "discrete", kly_kdl_bool(true));
    if (ch->curve.flags & KLY_FCURVE_MODS_OFF) kly_kdl_prop(d, n, "mods_off", kly_kdl_bool(true));
    if (ch->value_offset != 0.0f) put_f(d, n, "offset", ch->value_offset);
    if (ch->time_shift != 0.0f) put_f(d, n, "shift", ch->time_shift);
    if (ch->has_mods && !ch->curve.mod_count) kly_kdl_prop(d, n, "clear_mods", kly_kdl_bool(true));
    for (uint32_t i = 0; i < ch->curve.key_count; i++) write_key(d, n, &ch->curve.keys[i], ch->curve.key_count == 1);
    if (ch->deleted_count) {
        KlyKdlNode *dn = kly_kdl_add(d, n, "delete");
        for (uint32_t i = 0; i < ch->deleted_count; i++) arg_f(d, dn, ch->deleted[i]);
    }
    for (uint32_t i = 0; i < ch->curve.mod_count; i++) write_mod(d, n, &ch->curve.mods[i]);
}

void kly_clip_write_kdl(const KlyClip *c, KlyKdlDoc *d, KlyKdlNode *parent) {
    KlyKdlNode *n = kly_kdl_add(d, parent, "kanim");
    kly_kdl_prop(d, n, "version", kly_kdl_int(1));
    put_s(d, n, "name", c->name ? c->name : "");
    kly_kdl_prop(d, n, "guid", kly_kdl_uint(c->guid));
    if (c->source) kly_kdl_prop(d, n, "source", kly_kdl_uint(c->source));
    put_f(d, n, "fps", c->fps);
    put_f(d, n, "start", c->start);
    put_f(d, n, "end", c->end);
    if (c->flags & KLY_CLIP_READ_ONLY) kly_kdl_prop(d, n, "read_only", kly_kdl_bool(true));
    if (c->flags & KLY_CLIP_LOOP) kly_kdl_prop(d, n, "loop", kly_kdl_bool(true));
    if (c->flags & KLY_CLIP_IDENTITY_REST) kly_kdl_prop(d, n, "identity_rest", kly_kdl_bool(true));
    for (uint32_t i = 0; i < c->channels.len; i++) write_channel(d, n, &c->channels.data[i], c->source != 0);
    for (uint32_t i = 0; i < c->events.len; i++) {
        const KlyClipEvent *e = &c->events.data[i];
        KlyKdlNode *en = kly_kdl_add(d, n, "event");
        arg_f(d, en, e->time);
        kly_kdl_arg(d, en, kly_kdl_str(d, e->name ? e->name : ""));
        if (e->value != 0.0f) put_f(d, en, "value", e->value);
        if (e->payload) put_s(d, en, "payload", e->payload);
    }
    for (uint32_t i = 0; i < c->markers.len; i++) {
        KlyKdlNode *mn = kly_kdl_add(d, n, "marker");
        arg_f(d, mn, c->markers.data[i].time);
        kly_kdl_arg(d, mn, kly_kdl_str(d, c->markers.data[i].name ? c->markers.data[i].name : ""));
    }
    if (c->flipbook.len) {
        KlyKdlNode *fb = kly_kdl_add(d, n, "flipbook");
        for (uint32_t i = 0; i < c->flipbook.len; i++) {
            const KlyFlipbookFrame *f = &c->flipbook.data[i];
            KlyKdlNode *fn = kly_kdl_add(d, fb, "frame");
            if (f->model) kly_kdl_prop(d, fn, "model", kly_kdl_uint(f->model));
            if (f->mesh) kly_kdl_prop(d, fn, "mesh", kly_kdl_int(f->mesh));
            if (f->material) kly_kdl_prop(d, fn, "material", kly_kdl_uint(f->material));
            if (f->image) kly_kdl_prop(d, fn, "image", kly_kdl_uint(f->image));
        }
    }
    for (uint32_t i = 0; i < c->caches.len; i++) {
        const KlyVertexCache *vc = &c->caches.data[i];
        KlyKdlNode *cn = kly_kdl_add(d, n, "cache");
        kly_kdl_arg(d, cn, kly_kdl_str(d, vc->name ? vc->name : ""));
        kly_kdl_prop(d, cn, "vertices", kly_kdl_int(vc->vertex_count));
        put_f(d, cn, "fps", vc->fps);
        put_f(d, cn, "start", vc->start);
        for (uint32_t f = 0; f < vc->frame_count; f++) {
            KlyKdlNode *fr = kly_kdl_add(d, cn, "frame");
            const KlyVec3 *p = vc->positions + (size_t)f * vc->vertex_count;
            for (uint32_t v = 0; v < vc->vertex_count; v++) {
                arg_f(d, fr, p[v].x);
                arg_f(d, fr, p[v].y);
                arg_f(d, fr, p[v].z);
            }
        }
    }
}

void kly_clip_to_text(const KlyClip *c, KlyStrBuf *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_clip_write_kdl(c, &d, &d.root);
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
}

bool kly_clip_save(const KlyClip *c, const char *path) {
    KlyStrBuf sb = { 0 };
    kly_clip_to_text(c, &sb);
    bool ok = kly_fs_write(path, sb.data ? sb.data : "", sb.len);
    kly_sb_free(&sb);
    return ok;
}

/* reading */

#define RFAIL(...)                                                   \
    do {                                                             \
        if (err) kly_sb_appendf(err, __VA_ARGS__);                   \
        return false;                                                \
    } while (0)

static bool finite_num(const KlyKdlValue *v) {
    return v && kly_kdl_is_number(v) && isfinite(kly_kdl_as_float(v, 0));
}

static float prop_f(const KlyKdlNode *n, const char *k, float dflt) {
    const KlyKdlValue *v = kly_kdl_get_prop(n, k);
    if (!finite_num(v)) return dflt;
    return (float)kly_kdl_as_float(v, dflt);
}

static uint32_t prop_u32(const KlyKdlNode *n, const char *k, uint32_t dflt, uint32_t max) {
    const KlyKdlValue *v = kly_kdl_get_prop(n, k);
    if (!v || !kly_kdl_is_number(v)) return dflt;
    int64_t i = kly_kdl_as_int(v, (int64_t)dflt);
    return i < 0 ? 0 : i > (int64_t)max ? max : (uint32_t)i;
}

static bool prop_b(const KlyKdlNode *n, const char *k) { return kly_kdl_as_bool(kly_kdl_get_prop(n, k), false); }

static bool read_key(const KlyKdlNode *n, KlyKeyframe *k, KlyStrBuf *err) {
    const KlyKdlValue *t = kly_kdl_get_arg(n, 0), *v = kly_kdl_get_arg(n, 1);
    if (!finite_num(t) || !finite_num(v)) RFAIL("line %u: key needs a time and a value", n->line);
    *k = kly_keyframe((float)kly_kdl_as_float(t, 0), (float)kly_kdl_as_float(v, 0));
    const char *s;
    if ((s = kly_kdl_as_str(kly_kdl_get_prop(n, "interp"), NULL))) {
        KlyInterp i;
        if (!kly_interp_parse(s, &i)) RFAIL("line %u: unknown interpolation \"%s\"", n->line, s);
        k->interp = (uint8_t)i;
    }
    if ((s = kly_kdl_as_str(kly_kdl_get_prop(n, "easing"), NULL))) {
        KlyEasing e;
        if (!kly_easing_parse(s, &e)) RFAIL("line %u: unknown easing \"%s\"", n->line, s);
        k->easing = (uint8_t)e;
    }
    if ((s = kly_kdl_as_str(kly_kdl_get_prop(n, "left"), NULL))) {
        KlyHandleType h;
        if (!kly_handle_parse(s, &h)) RFAIL("line %u: unknown handle \"%s\"", n->line, s);
        k->left_type = (uint8_t)h;
    }
    if ((s = kly_kdl_as_str(kly_kdl_get_prop(n, "right"), NULL))) {
        KlyHandleType h;
        if (!kly_handle_parse(s, &h)) RFAIL("line %u: unknown handle \"%s\"", n->line, s);
        k->right_type = (uint8_t)h;
    }
    k->left_time = prop_f(n, "lt", k->left_time);
    k->left_value = prop_f(n, "lv", k->left_value);
    k->right_time = prop_f(n, "rt", k->right_time);
    k->right_value = prop_f(n, "rv", k->right_value);
    k->back = prop_f(n, "back", k->back);
    k->amplitude = prop_f(n, "amplitude", k->amplitude);
    k->period = prop_f(n, "period", k->period);
    if ((s = kly_kdl_as_str(kly_kdl_get_prop(n, "type"), NULL))) {
        KlyKeyType kt;
        if (!kly_key_type_parse(s, &kt)) RFAIL("line %u: unknown keyframe type \"%s\"", n->line, s);
        k->type = (uint8_t)kt;
    }
    return true;
}

static bool read_mod(const KlyKdlNode *n, KlyFCurveMod *m, KlyStrBuf *err) {
    KlyFCurveModType t;
    const char *s = kly_kdl_as_str(kly_kdl_get_arg(n, 0), NULL);
    if (!kly_fcurve_mod_parse(s, &t)) RFAIL("line %u: unknown modifier \"%s\"", n->line, s ? s : "");
    *m = kly_fcurve_mod(t);
    if (prop_b(n, "muted")) m->flags |= KLY_FMOD_MUTED;
    if (kly_kdl_get_prop(n, "influence")) {
        m->flags |= KLY_FMOD_USE_INFLUENCE;
        m->influence = prop_f(n, "influence", 1.0f);
    }
    if (kly_kdl_get_prop(n, "range_start")) {
        m->flags |= KLY_FMOD_RANGE;
        m->range_start = prop_f(n, "range_start", 0);
        m->range_end = prop_f(n, "range_end", 0);
        m->blend_in = prop_f(n, "blend_in", 0);
        m->blend_out = prop_f(n, "blend_out", 0);
    }
    uint32_t v;
    switch (t) {
    case KLY_FMOD_GENERATOR: {
        m->generator.order = prop_u32(n, "order", 1, KLY_FMOD_MAX_COEFFS / 2);
        if (prop_b(n, "additive")) m->flags |= KLY_FMOD_ADDITIVE;
        if (prop_b(n, "factorised")) m->flags |= KLY_FMOD_FACTORISED;
        if (!(m->flags & KLY_FMOD_FACTORISED) && m->generator.order >= KLY_FMOD_MAX_COEFFS)
            m->generator.order = KLY_FMOD_MAX_COEFFS - 1;
        memset(m->generator.coeffs, 0, sizeof m->generator.coeffs);
        const KlyKdlNode *cn = kly_kdl_child(n, "coeffs");
        for (uint32_t i = 0; cn && i < cn->arg_count && i < KLY_FMOD_MAX_COEFFS; i++) {
            const KlyKdlValue *a = kly_kdl_get_arg(cn, i);
            if (!finite_num(a)) RFAIL("line %u: bad coefficient", cn->line);
            m->generator.coeffs[i] = (float)kly_kdl_as_float(a, 0);
        }
        break;
    }
    case KLY_FMOD_NOISE:
        if (name_index(kly_kdl_as_str(kly_kdl_get_prop(n, "blend"), NULL), noise_names, 4, &v)) m->noise.blend = v;
        m->noise.scale = prop_f(n, "scale", m->noise.scale);
        m->noise.strength = prop_f(n, "strength", m->noise.strength);
        m->noise.phase = prop_f(n, "phase", m->noise.phase);
        m->noise.offset = prop_f(n, "offset", m->noise.offset);
        m->noise.depth = prop_u32(n, "depth", 0, 16);
        break;
    case KLY_FMOD_CYCLES:
        if (name_index(kly_kdl_as_str(kly_kdl_get_prop(n, "before"), NULL), cycles_names, 4, &v)) m->cycles.before = v;
        if (name_index(kly_kdl_as_str(kly_kdl_get_prop(n, "after"), NULL), cycles_names, 4, &v)) m->cycles.after = v;
        m->cycles.before_count = prop_u32(n, "before_count", 0, 1u << 30);
        m->cycles.after_count = prop_u32(n, "after_count", 0, 1u << 30);
        break;
    case KLY_FMOD_STEPPED:
        m->stepped.step = prop_f(n, "step", m->stepped.step);
        m->stepped.offset = prop_f(n, "offset", 0);
        if (kly_kdl_get_prop(n, "start")) m->flags |= KLY_FMOD_STEP_NO_BEFORE, m->stepped.start = prop_f(n, "start", 0);
        if (kly_kdl_get_prop(n, "end")) m->flags |= KLY_FMOD_STEP_NO_AFTER, m->stepped.end = prop_f(n, "end", 0);
        break;
    case KLY_FMOD_LIMITS:
        if (kly_kdl_get_prop(n, "tmin")) m->flags |= KLY_FMOD_LIMIT_TMIN, m->limits.tmin = prop_f(n, "tmin", 0);
        if (kly_kdl_get_prop(n, "tmax")) m->flags |= KLY_FMOD_LIMIT_TMAX, m->limits.tmax = prop_f(n, "tmax", 0);
        if (kly_kdl_get_prop(n, "vmin")) m->flags |= KLY_FMOD_LIMIT_VMIN, m->limits.vmin = prop_f(n, "vmin", 0);
        if (kly_kdl_get_prop(n, "vmax")) m->flags |= KLY_FMOD_LIMIT_VMAX, m->limits.vmax = prop_f(n, "vmax", 0);
        break;
    default: break;
    }
    return true;
}

static bool read_channel(const KlyKdlNode *n, KlyClip *c, bool layer, KlyStrBuf *err) {
    const char *path = kly_kdl_as_str(kly_kdl_get_arg(n, 0), NULL);
    if (!path || !path[0]) RFAIL("line %u: channel needs a path", n->line);
    uint32_t index = prop_u32(n, "index", 0, 1u << 16);
    if (kly_clip_find_channel(c, path, index) >= 0) RFAIL("line %u: duplicate channel %s[%u]", n->line, path, index);
    KlyChannel *ch = kly_vec_push_zero(&c->channels);
    channel_init(ch, path, index);
    ch->mode = layer ? KLY_CHANNEL_MERGE : KLY_CHANNEL_REPLACE;
    const char *s;
    uint32_t v;
    if ((s = kly_kdl_as_str(kly_kdl_get_prop(n, "group"), NULL))) ch->group = kly_strdup(s);
    if ((s = kly_kdl_as_str(kly_kdl_get_prop(n, "rotation"), NULL))) {
        if (!name_index(s, rot_names, KLY_ROT_MODE_COUNT, &v)) RFAIL("line %u: unknown rotation mode \"%s\"", n->line, s);
        ch->rotation_mode = v;
    }
    if ((s = kly_kdl_as_str(kly_kdl_get_prop(n, "mode"), NULL))) {
        if (!name_index(s, mode_names, 3, &v)) RFAIL("line %u: unknown channel mode \"%s\"", n->line, s);
        ch->mode = v;
    }
    if ((s = kly_kdl_as_str(kly_kdl_get_prop(n, "extrapolation"), NULL))) {
        KlyExtrapolation x;
        if (!kly_extrapolation_parse(s, &x)) RFAIL("line %u: unknown extrapolation \"%s\"", n->line, s);
        ch->curve.extrapolation = (uint8_t)x;
        ch->has_extrapolation = layer;
    }
    if ((s = kly_kdl_as_str(kly_kdl_get_prop(n, "smoothing"), NULL)) && strcmp(s, "none") == 0)
        ch->curve.smoothing = KLY_SMOOTH_NONE;
    if (prop_b(n, "muted")) ch->curve.flags |= KLY_FCURVE_MUTED;
    if (prop_b(n, "locked")) ch->curve.flags |= KLY_FCURVE_LOCKED;
    if (prop_b(n, "discrete")) ch->curve.flags |= KLY_FCURVE_DISCRETE;
    if (prop_b(n, "mods_off")) ch->curve.flags |= KLY_FCURVE_MODS_OFF;
    ch->value_offset = prop_f(n, "offset", 0);
    ch->time_shift = prop_f(n, "shift", 0);
    if (prop_b(n, "clear_mods")) ch->has_mods = true;
    kly_kdl_foreach_child(n, k) {
        if (strcmp(k->name, "key") == 0) {
            KlyKeyframe key;
            if (!read_key(k, &key, err)) return false;
            kly_fcurve_push(&ch->curve, key);
        } else if (strcmp(k->name, "mod") == 0) {
            KlyFCurveMod m;
            if (!read_mod(k, &m, err)) return false;
            if (ch->curve.mod_count >= ANIM_MAX_MODS) RFAIL("line %u: too many modifiers", k->line);
            kly_fcurve_add_mod(&ch->curve, &m);
            ch->has_mods = layer;
        } else if (strcmp(k->name, "delete") == 0) {
            for (uint32_t i = 0; i < k->arg_count; i++) {
                const KlyKdlValue *a = kly_kdl_get_arg(k, i);
                if (!finite_num(a)) RFAIL("line %u: bad delete time", k->line);
                ch->deleted = (float *)kly_realloc(ch->deleted, sizeof(float) * (ch->deleted_count + 1));
                ch->deleted[ch->deleted_count++] = (float)kly_kdl_as_float(a, 0);
            }
        }
    }
    /* A single key keeps the handles it was written with. */
    if (ch->curve.key_count != 1) kly_fcurve_finish(&ch->curve);
    return true;
}

static bool read_cache(const KlyKdlNode *n, KlyClip *c, KlyStrBuf *err) {
    uint32_t vcount = prop_u32(n, "vertices", 0, 1u << 24);
    uint32_t frames = 0;
    kly_kdl_foreach_child(n, f) if (strcmp(f->name, "frame") == 0) frames++;
    if (!vcount || !frames) RFAIL("line %u: cache needs vertices and frames", n->line);
    if ((uint64_t)vcount * frames > (1u << 26)) RFAIL("line %u: cache too large", n->line);
    KlyVertexCache vc = { 0 };
    vc.name = kly_strdup(kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""));
    vc.vertex_count = vcount;
    vc.frame_count = frames;
    vc.fps = prop_f(n, "fps", 30.0f);
    vc.start = prop_f(n, "start", 0.0f);
    vc.positions = (KlyVec3 *)kly_calloc((size_t)vcount * frames, sizeof(KlyVec3));
    kly_vec_push(&c->caches, vc); /* owned by the clip from here */
    uint32_t fi = 0;
    kly_kdl_foreach_child(n, f) {
        if (strcmp(f->name, "frame") != 0) continue;
        if (f->arg_count != vcount * 3) RFAIL("line %u: cache frame needs %u numbers", f->line, vcount * 3);
        float *p = &vc.positions[(size_t)fi * vcount].x;
        uint32_t i = 0;
        for (const KlyKdlEntry *e = f->entries; e; e = e->next) {
            if (e->key) continue;
            if (!finite_num(&e->value)) RFAIL("line %u: bad cache position", f->line);
            p[i++] = (float)kly_kdl_as_float(&e->value, 0);
        }
        fi++;
    }
    return true;
}

bool kly_clip_read_kdl(const KlyKdlNode *n, KlyClip *out, KlyStrBuf *err) {
    kly_clip_init(out, kly_kdl_as_str(kly_kdl_get_prop(n, "name"), ""));
    if (!n->name || strcmp(n->name, "kanim") != 0) {
        if (err) kly_sb_appendf(err, "line %u: expected a kanim node", n->line);
        return false;
    }
    bool ok = true;
    if (kly_kdl_as_int(kly_kdl_get_prop(n, "version"), 1) != 1) {
        if (err) kly_sb_appendf(err, "line %u: unsupported kanim version", n->line);
        ok = false;
    }
    out->guid = kly_kdl_as_uint(kly_kdl_get_prop(n, "guid"), 0);
    out->source = kly_kdl_as_uint(kly_kdl_get_prop(n, "source"), 0);
    out->fps = prop_f(n, "fps", 30.0f);
    out->start = prop_f(n, "start", 0.0f);
    out->end = prop_f(n, "end", 0.0f);
    if (prop_b(n, "read_only")) out->flags |= KLY_CLIP_READ_ONLY;
    if (prop_b(n, "loop")) out->flags |= KLY_CLIP_LOOP;
    if (prop_b(n, "identity_rest")) out->flags |= KLY_CLIP_IDENTITY_REST;
    bool layer = out->source != 0;
    kly_kdl_foreach_child(n, c) {
        if (!ok) break;
        if (strcmp(c->name, "channel") == 0) {
            ok = read_channel(c, out, layer, err);
        } else if (strcmp(c->name, "event") == 0) {
            const KlyKdlValue *t = kly_kdl_get_arg(c, 0);
            if (!finite_num(t)) {
                if (err) kly_sb_appendf(err, "line %u: event needs a time", c->line);
                ok = false;
                break;
            }
            kly_clip_add_event(out, (float)kly_kdl_as_float(t, 0), kly_kdl_as_str(kly_kdl_get_arg(c, 1), ""),
                               kly_kdl_as_str(kly_kdl_get_prop(c, "payload"), NULL), prop_f(c, "value", 0));
        } else if (strcmp(c->name, "marker") == 0) {
            const KlyKdlValue *t = kly_kdl_get_arg(c, 0);
            if (!finite_num(t)) {
                if (err) kly_sb_appendf(err, "line %u: marker needs a time", c->line);
                ok = false;
                break;
            }
            kly_clip_add_marker(out, (float)kly_kdl_as_float(t, 0), kly_kdl_as_str(kly_kdl_get_arg(c, 1), ""));
        } else if (strcmp(c->name, "flipbook") == 0) {
            kly_kdl_foreach_child(c, f) {
                if (strcmp(f->name, "frame") != 0) continue;
                KlyFlipbookFrame fr = { kly_kdl_as_uint(kly_kdl_get_prop(f, "model"), 0),
                                        prop_u32(f, "mesh", 0, UINT32_MAX),
                                        kly_kdl_as_uint(kly_kdl_get_prop(f, "material"), 0),
                                        kly_kdl_as_uint(kly_kdl_get_prop(f, "image"), 0) };
                kly_vec_push(&out->flipbook, fr);
            }
        } else if (strcmp(c->name, "cache") == 0) {
            ok = read_cache(c, out, err);
        }
    }
    if (!ok) {
        kly_clip_free(out);
        kly_clip_init(out, "");
    }
    return ok;
}

bool kly_clip_from_text(KlyStr text, KlyClip *out, KlyStrBuf *err) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    bool ok = kly_kdl_parse(&d, text);
    if (!ok) {
        if (err) kly_sb_appendf(err, "line %u: %s", d.error_line, d.error);
        kly_clip_init(out, "");
    } else {
        const KlyKdlNode *n = kly_kdl_child(&d.root, "kanim");
        if (!n) {
            if (err) kly_sb_append_c(err, "no kanim node");
            kly_clip_init(out, "");
            ok = false;
        } else {
            ok = kly_clip_read_kdl(n, out, err);
        }
    }
    kly_kdl_free(&d);
    return ok;
}

bool kly_clip_load(const char *path, KlyClip *out) {
    size_t n;
    char *text = kly_fs_read(path, &n);
    if (!text) {
        kly_clip_init(out, "");
        return false;
    }
    KlyStrBuf err = { 0 };
    bool ok = kly_clip_from_text((KlyStr){ text, n }, out, &err);
    if (!ok) kly_log_error("anim: %s: %s", path, kly_sb_cstr(&err));
    kly_sb_free(&err);
    kly_free(text);
    return ok;
}

/* ---- override layers ---- */

void kly_clip_layer_init(KlyClip *layer, const KlyClip *source) {
    kly_clip_init(layer, source->name);
    layer->source = source->guid;
    layer->guid = kly_hash_combine(source->guid, 0x6c61796572ull); /* "layer" */
    layer->fps = source->fps;
    layer->start = source->start;
    layer->end = source->end;
}

static void curve_shift(KlyFCurve *c, float dt, float dv) {
    for (uint32_t i = 0; i < c->key_count; i++) {
        KlyKeyframe *k = &c->keys[i];
        k->time += dt, k->left_time += dt, k->right_time += dt;
        k->value += dv, k->left_value += dv, k->right_value += dv;
    }
}

static void merge_channel(KlyChannel *dst, const KlyChannel *lc) {
    KlyFCurve *c = &dst->curve;
    if (lc->time_shift != 0.0f) curve_shift(c, lc->time_shift, 0.0f);
    for (uint32_t i = 0; i < lc->deleted_count; i++) {
        int32_t k = kly_fcurve_find(c, lc->deleted[i], LAYER_EPS);
        if (k >= 0) {
            memmove(&c->keys[k], &c->keys[k + 1], sizeof(KlyKeyframe) * (c->key_count - (uint32_t)k - 1));
            c->key_count--;
        }
    }
    if (lc->value_offset != 0.0f) curve_shift(c, 0.0f, lc->value_offset);
    for (uint32_t i = 0; i < lc->curve.key_count; i++) {
        const KlyKeyframe *k = &lc->curve.keys[i];
        int32_t at = kly_fcurve_find(c, k->time, LAYER_EPS);
        if (at >= 0) {
            c->keys[at] = *k;
        } else {
            kly_fcurve_push(c, *k);
        }
    }
    if (lc->has_extrapolation) c->extrapolation = lc->curve.extrapolation;
    if (lc->has_mods) {
        kly_free(c->mods);
        c->mods = NULL;
        c->mod_count = c->mod_cap = 0;
        for (uint32_t i = 0; i < lc->curve.mod_count; i++) {
            if (c->mod_count == c->mod_cap) {
                c->mod_cap = c->mod_cap ? c->mod_cap * 2 : 2;
                c->mods = (KlyFCurveMod *)kly_realloc(c->mods, sizeof(KlyFCurveMod) * c->mod_cap);
            }
            c->mods[c->mod_count++] = lc->curve.mods[i];
        }
    }
    kly_fcurve_finish(c);
}

bool kly_clip_apply_layer(const KlyClip *source, const KlyClip *layer, KlyClip *out) {
    kly_clip_copy(out, source);
    out->source = 0;
    if (!layer) return true;
    if (layer->source != source->guid) return false;
    for (uint32_t i = 0; i < layer->channels.len; i++) {
        const KlyChannel *lc = &layer->channels.data[i];
        int32_t at = kly_clip_find_channel(out, lc->path, lc->index);
        switch (lc->mode) {
        case KLY_CHANNEL_REMOVE:
            if (at >= 0) kly_clip_remove_channel(out, (uint32_t)at);
            break;
        case KLY_CHANNEL_REPLACE: {
            KlyChannel nc;
            channel_copy(&nc, lc);
            nc.mode = KLY_CHANNEL_REPLACE;
            kly_free(nc.deleted);
            nc.deleted = NULL;
            nc.deleted_count = 0;
            nc.value_offset = nc.time_shift = 0;
            nc.has_extrapolation = nc.has_mods = false;
            kly_fcurve_finish(&nc.curve);
            if (at >= 0) {
                channel_free(&out->channels.data[at]);
                out->channels.data[at] = nc;
            } else {
                kly_vec_push(&out->channels, nc);
            }
            break;
        }
        default: {
            if (at < 0) {
                KlyChannel *nc = kly_vec_push_zero(&out->channels);
                channel_init(nc, lc->path, lc->index);
                nc->group = dup_or_null(lc->group);
                nc->rotation_mode = lc->rotation_mode;
                nc->curve.smoothing = lc->curve.smoothing;
                nc->curve.flags = lc->curve.flags;
                at = (int32_t)out->channels.len - 1;
            }
            merge_channel(&out->channels.data[at], lc);
            break;
        }
        }
    }
    for (uint32_t i = 0; i < layer->events.len; i++) {
        const KlyClipEvent *e = &layer->events.data[i];
        kly_clip_add_event(out, e->time, e->name, e->payload, e->value);
    }
    for (uint32_t i = 0; i < layer->markers.len; i++)
        kly_clip_add_marker(out, layer->markers.data[i].time, layer->markers.data[i].name);
    if (layer->flipbook.len) {
        kly_vec_clear(&out->flipbook);
        for (uint32_t i = 0; i < layer->flipbook.len; i++) kly_vec_push(&out->flipbook, layer->flipbook.data[i]);
    }
    for (uint32_t i = 0; i < layer->caches.len; i++) {
        const KlyVertexCache *lc = &layer->caches.data[i];
        uint32_t j = 0;
        while (j < out->caches.len && strcmp(out->caches.data[j].name, lc->name) != 0) j++;
        if (j < out->caches.len) {
            kly_free(out->caches.data[j].name);
            kly_free(out->caches.data[j].positions);
            cache_copy(&out->caches.data[j], lc);
        } else {
            cache_copy(kly_vec_push_zero(&out->caches), lc);
        }
    }
    if (layer->end > layer->start) out->start = layer->start, out->end = layer->end;
    return true;
}

void kly_clip_bake(const KlyClip *source, const KlyClip *layer, uint64_t new_guid, KlyClip *out) {
    kly_clip_apply_layer(source, layer, out);
    out->guid = new_guid;
    out->source = 0;
    out->flags &= ~(uint32_t)KLY_CLIP_READ_ONLY;
}

/* ---- editing ---- */

struct KlyClipEdit {
    KlyClip *clip;           /* editable clip, or the layer */
    const KlyClip *source;   /* NULL for direct edits */
    KlyClip result;          /* layered: derived after each edit */
};

static void edit_rederive(KlyClipEdit *e) {
    if (!e->source) return;
    kly_clip_free(&e->result);
    kly_clip_apply_layer(e->source, e->clip, &e->result);
}

KlyClipEdit *kly_clip_edit_clip(KlyClip *clip) {
    KlyClipEdit *e = KLY_NEW(KlyClipEdit);
    e->clip = clip;
    return e;
}

KlyClipEdit *kly_clip_edit_layer(const KlyClip *source, KlyClip *layer) {
    KlyClipEdit *e = KLY_NEW(KlyClipEdit);
    e->clip = layer;
    e->source = source;
    if (!layer->source) layer->source = source->guid;
    kly_clip_apply_layer(source, layer, &e->result);
    return e;
}

void kly_clip_edit_end(KlyClipEdit *e) {
    if (!e) return;
    if (e->source) kly_clip_free(&e->result);
    kly_free(e);
}

const KlyClip *kly_clip_edit_result(const KlyClipEdit *e) { return e->source ? &e->result : e->clip; }
bool kly_clip_edit_layered(const KlyClipEdit *e) { return e->source != NULL; }

static bool editable(const KlyClipEdit *e) { return e->source || !(e->clip->flags & KLY_CLIP_READ_ONLY); }

static const KlyChannel *result_channel(const KlyClipEdit *e, const char *path, uint32_t index) {
    const KlyClip *r = kly_clip_edit_result(e);
    int32_t i = kly_clip_find_channel(r, path, index);
    return i >= 0 ? &r->channels.data[i] : NULL;
}

static bool locked(const KlyClipEdit *e, const char *path, uint32_t index) {
    const KlyChannel *ch = result_channel(e, path, index);
    return ch && (ch->curve.flags & KLY_FCURVE_LOCKED);
}

/* The layer channel that records edits of (path, index). */
static KlyChannel *layer_channel(KlyClipEdit *e, const char *path, uint32_t index) {
    KlyChannel *ch = kly_clip_channel(e->clip, path, index);
    if (ch->mode == KLY_CHANNEL_REMOVE) {
        /* re-adding a removed channel: start from nothing */
        ch->mode = KLY_CHANNEL_REPLACE;
        ch->curve.key_count = 0;
    }
    return ch;
}

static void drop_deleted(KlyChannel *ch, float time) {
    for (uint32_t i = 0; i < ch->deleted_count;)
        if (fabsf(ch->deleted[i] - time) <= LAYER_EPS) {
            memmove(&ch->deleted[i], &ch->deleted[i + 1], sizeof(float) * (ch->deleted_count - i - 1));
            ch->deleted_count--;
        } else {
            i++;
        }
}

static int32_t result_key_index(const KlyClipEdit *e, const char *path, uint32_t index, float time) {
    const KlyChannel *ch = result_channel(e, path, index);
    return ch ? kly_fcurve_find(&ch->curve, time, LAYER_EPS) : -1;
}

int32_t kly_clip_edit_set_key(KlyClipEdit *e, const char *path, uint32_t index, KlyKeyframe key) {
    if (!editable(e) || locked(e, path, index) || !isfinite(key.time) || !isfinite(key.value)) return -1;
    if (!e->source) {
        KlyChannel *ch = kly_clip_channel(e->clip, path, index);
        return (int32_t)kly_fcurve_insert(&ch->curve, key);
    }
    KlyChannel *ch = layer_channel(e, path, index);
    drop_deleted(ch, key.time);
    int32_t at = kly_fcurve_find(&ch->curve, key.time, LAYER_EPS);
    if (at >= 0) ch->curve.keys[at] = key;
    else kly_fcurve_insert(&ch->curve, key);
    edit_rederive(e);
    return result_key_index(e, path, index, key.time);
}

bool kly_clip_edit_delete_key(KlyClipEdit *e, const char *path, uint32_t index, float time) {
    if (!editable(e) || locked(e, path, index)) return false;
    if (!e->source) {
        int32_t ci = kly_clip_find_channel(e->clip, path, index);
        if (ci < 0) return false;
        int32_t k = kly_fcurve_find(&e->clip->channels.data[ci].curve, time, LAYER_EPS);
        return k >= 0 && kly_fcurve_remove(&e->clip->channels.data[ci].curve, (uint32_t)k);
    }
    if (result_key_index(e, path, index, time) < 0) return false;
    KlyChannel *ch = layer_channel(e, path, index);
    int32_t k = kly_fcurve_find(&ch->curve, time, LAYER_EPS);
    if (k >= 0) {
        memmove(&ch->curve.keys[k], &ch->curve.keys[k + 1], sizeof(KlyKeyframe) * (ch->curve.key_count - (uint32_t)k - 1));
        ch->curve.key_count--;
    }
    if (ch->mode == KLY_CHANNEL_MERGE) {
        /* a source key at this (shifted) time must go too */
        int32_t si = kly_clip_find_channel(e->source, path, index);
        if (si >= 0 && kly_fcurve_find(&e->source->channels.data[si].curve, time - ch->time_shift, LAYER_EPS) >= 0) {
            ch->deleted = (float *)kly_realloc(ch->deleted, sizeof(float) * (ch->deleted_count + 1));
            ch->deleted[ch->deleted_count++] = time;
        }
    }
    edit_rederive(e);
    return true;
}

static bool result_key(const KlyClipEdit *e, const char *path, uint32_t index, float time, KlyKeyframe *out) {
    const KlyChannel *ch = result_channel(e, path, index);
    int32_t k = ch ? kly_fcurve_find(&ch->curve, time, LAYER_EPS) : -1;
    if (k < 0) return false;
    *out = ch->curve.keys[k];
    return true;
}

int32_t kly_clip_edit_move_key(KlyClipEdit *e, const char *path, uint32_t index, float time, float new_time,
                               float new_value) {
    KlyKeyframe k;
    if (!editable(e) || locked(e, path, index) || !result_key(e, path, index, time, &k)) return -1;
    if (!e->source) {
        int32_t ci = kly_clip_find_channel(e->clip, path, index);
        int32_t ki = kly_fcurve_find(&e->clip->channels.data[ci].curve, time, LAYER_EPS);
        return (int32_t)kly_fcurve_move(&e->clip->channels.data[ci].curve, (uint32_t)ki, new_time, new_value);
    }
    float dt = new_time - k.time, dv = new_value - k.value;
    k.time = new_time, k.value = new_value;
    k.left_time += dt, k.right_time += dt, k.left_value += dv, k.right_value += dv;
    kly_clip_edit_delete_key(e, path, index, time);
    return kly_clip_edit_set_key(e, path, index, k);
}

bool kly_clip_edit_set_interp(KlyClipEdit *e, const char *path, uint32_t index, float time, KlyInterp interp,
                              KlyEasing easing) {
    KlyKeyframe k;
    if (!editable(e) || locked(e, path, index) || !result_key(e, path, index, time, &k)) return false;
    k.interp = (uint8_t)interp;
    k.easing = (uint8_t)easing;
    return kly_clip_edit_set_key(e, path, index, k) >= 0;
}

bool kly_clip_edit_set_handle(KlyClipEdit *e, const char *path, uint32_t index, float time, int side,
                              KlyHandleType type, float handle_time, float handle_value) {
    const KlyChannel *ch = result_channel(e, path, index);
    if (!ch || !editable(e) || locked(e, path, index)) return false;
    int32_t ki = kly_fcurve_find(&ch->curve, time, LAYER_EPS);
    if (ki < 0) return false;
    if (!e->source) {
        kly_fcurve_set_handle(&e->clip->channels.data[kly_clip_find_channel(e->clip, path, index)].curve, (uint32_t)ki,
                             side, type, handle_time, handle_value);
        return true;
    }
    KlyFCurve tmp;
    kly_fcurve_copy(&tmp, &ch->curve);
    kly_fcurve_set_handle(&tmp, (uint32_t)ki, side, type, handle_time, handle_value);
    KlyKeyframe k = tmp.keys[ki];
    kly_fcurve_free(&tmp);
    return kly_clip_edit_set_key(e, path, index, k) >= 0;
}

bool kly_clip_edit_set_extrapolation(KlyClipEdit *e, const char *path, uint32_t index, KlyExtrapolation x) {
    if (!editable(e) || locked(e, path, index)) return false;
    if (!e->source) {
        KlyChannel *ch = kly_clip_channel(e->clip, path, index);
        ch->curve.extrapolation = (uint8_t)x;
        kly_fcurve_recalc_handles(&ch->curve);
        return true;
    }
    KlyChannel *ch = layer_channel(e, path, index);
    ch->curve.extrapolation = (uint8_t)x;
    ch->has_extrapolation = true;
    edit_rederive(e);
    return true;
}

bool kly_clip_edit_offset(KlyClipEdit *e, const char *path, uint32_t index, float value_offset) {
    if (!editable(e) || locked(e, path, index)) return false;
    if (!e->source) {
        int32_t ci = kly_clip_find_channel(e->clip, path, index);
        if (ci < 0) return false;
        curve_shift(&e->clip->channels.data[ci].curve, 0.0f, value_offset);
        return true;
    }
    KlyChannel *ch = layer_channel(e, path, index);
    ch->value_offset += value_offset;
    /* keys already set in the layer are absolute: move them too */
    curve_shift(&ch->curve, 0.0f, value_offset);
    edit_rederive(e);
    return true;
}

bool kly_clip_edit_set_mods(KlyClipEdit *e, const char *path, uint32_t index, const KlyFCurveMod *mods, uint32_t count) {
    if (!editable(e) || locked(e, path, index) || !result_channel(e, path, index)) return false;
    KlyChannel *ch;
    if (!e->source) {
        ch = &e->clip->channels.data[kly_clip_find_channel(e->clip, path, index)];
    } else {
        ch = layer_channel(e, path, index);
        ch->has_mods = true;
    }
    while (ch->curve.mod_count) kly_fcurve_remove_mod(&ch->curve, ch->curve.mod_count - 1);
    for (uint32_t i = 0; i < count; i++) kly_fcurve_add_mod(&ch->curve, &mods[i]);
    kly_fcurve_recalc_handles(&ch->curve); /* a Cycles modifier makes auto handles cycle-aware */
    edit_rederive(e);
    return true;
}

bool kly_clip_edit_remove_channel(KlyClipEdit *e, const char *path, uint32_t index) {
    if (!editable(e) || locked(e, path, index)) return false;
    if (!e->source) {
        int32_t ci = kly_clip_find_channel(e->clip, path, index);
        return ci >= 0 && kly_clip_remove_channel(e->clip, (uint32_t)ci);
    }
    KlyChannel *ch = kly_clip_channel(e->clip, path, index);
    ch->mode = KLY_CHANNEL_REMOVE;
    ch->curve.key_count = 0;
    ch->deleted_count = 0;
    edit_rederive(e);
    return true;
}

void kly_clip_edit_add_event(KlyClipEdit *e, float time, const char *name, const char *payload, float value) {
    if (!editable(e)) return;
    kly_clip_add_event(e->clip, time, name, payload, value);
    edit_rederive(e);
}

static bool same_str(const char *a, const char *b) { return strcmp(a ? a : "", b ? b : "") == 0; }

/* The edited clip's own event behind result event i (a layer's: the one
 * with the same time, name, payload and value), -1 for a source's. */
static int32_t own_event(const KlyClipEdit *e, uint32_t i) {
    const KlyClip *r = kly_clip_edit_result(e);
    if (i >= r->events.len) return -1;
    if (!e->source) return (int32_t)i;
    const KlyClipEvent *re = &r->events.data[i];
    /* the same event can be in both: count which copy of it i is */
    uint32_t nth = 0;
    for (uint32_t k = 0; k < i; k++) {
        const KlyClipEvent *o = &r->events.data[k];
        nth += o->time == re->time && same_str(o->name, re->name) && same_str(o->payload, re->payload) && o->value == re->value;
    }
    uint32_t in_source = 0;
    kly_vec_foreach(const KlyClipEvent, o, &e->source->events)
        in_source += o->time == re->time && same_str(o->name, re->name) && same_str(o->payload, re->payload) && o->value == re->value;
    if (nth < in_source) return -1; /* merged source first */
    nth -= in_source;
    for (uint32_t k = 0; k < e->clip->events.len; k++) {
        const KlyClipEvent *o = &e->clip->events.data[k];
        if (o->time == re->time && same_str(o->name, re->name) && same_str(o->payload, re->payload) && o->value == re->value && !nth--)
            return (int32_t)k;
    }
    return -1;
}

bool kly_clip_edit_event_own(const KlyClipEdit *e, uint32_t i) { return editable(e) && own_event(e, i) >= 0; }

bool kly_clip_edit_remove_event(KlyClipEdit *e, uint32_t i) {
    int32_t k = editable(e) ? own_event(e, i) : -1;
    if (k < 0) return false;
    KlyClipEvent *ev = &e->clip->events.data[k];
    kly_free(ev->name);
    kly_free(ev->payload);
    kly_vec_remove_at(&e->clip->events, (uint32_t)k);
    edit_rederive(e);
    return true;
}

int32_t kly_clip_edit_set_event(KlyClipEdit *e, uint32_t i, float time, const char *name, const char *payload, float value) {
    int32_t k = editable(e) ? own_event(e, i) : -1;
    if (k < 0) return -1;
    KlyClipEvent *ev = &e->clip->events.data[k];
    char *n = kly_strdup(name ? name : ""), *p = payload && payload[0] ? kly_strdup(payload) : NULL;
    kly_free(ev->name);
    kly_free(ev->payload);
    kly_vec_remove_at(&e->clip->events, (uint32_t)k);
    insert_event(e->clip, (KlyClipEvent){ time, n, p, value });
    edit_rederive(e);
    /* where it is in the result now */
    const KlyClip *r = kly_clip_edit_result(e);
    for (uint32_t j = 0; j < r->events.len; j++) {
        const KlyClipEvent *o = &r->events.data[j];
        if (o->time == time && same_str(o->name, n) && same_str(o->payload, p) && o->value == value && own_event(e, j) >= 0) return (int32_t)j;
    }
    return -1;
}
