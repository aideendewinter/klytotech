/* Timelines: data, editing, clip weights and the .ktimeline text format
 * (see timeline.h). */
#include "kly/timeline.h"

#include "kly/fs.h"
#include "kly/log.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define MAX_TRACKS 4096u
#define MAX_CLIPS 65536u

static const char *const track_names[KLY_TRACK_TYPE_COUNT] = { "animation", "activation", "property", "audio",
                                                              "camera",    "signal",     "nested" };
static const char *const ease_names[KLY_TL_EASE_COUNT] = { "linear", "smooth", "in", "out" };
static const char *const post_names[3] = { "keep", "inactive", "active" };

/* ---- data ---- */

void kly_timeline_init(KlyTimeline *t, const char *name) {
    memset(t, 0, sizeof *t);
    t->name = kly_strdup(name ? name : "");
    t->fps = 30.0f;
}

static void clip_free(KlyTimelineClip *c) {
    kly_free(c->name);
    kly_free(c->role);
}

static void track_free(KlyTimelineTrack *tr) {
    kly_free(tr->name);
    kly_free(tr->role);
    kly_vec_foreach(KlyTimelineClip, c, &tr->clips) clip_free(c);
    kly_vec_free(&tr->clips);
    kly_vec_foreach(KlyTimelineSignal, s, &tr->signals) {
        kly_free(s->name);
        kly_free(s->payload);
    }
    kly_vec_free(&tr->signals);
    kly_clip_free(&tr->curves);
}

void kly_timeline_free(KlyTimeline *t) {
    kly_vec_foreach(KlyTimelineTrack, tr, &t->tracks) track_free(tr);
    kly_vec_free(&t->tracks);
    kly_free(t->name);
    memset(t, 0, sizeof *t);
}

void kly_timeline_copy(KlyTimeline *dst, const KlyTimeline *src) {
    KlyStrBuf sb = { 0 };
    kly_timeline_to_text(src, &sb);
    if (!kly_timeline_from_text(kly_sb_str(&sb), dst, NULL)) kly_log_error("timeline: copy of %s failed", src->name);
    kly_sb_free(&sb);
}

bool kly_timeline_equal(const KlyTimeline *a, const KlyTimeline *b) {
    KlyStrBuf x = { 0 }, y = { 0 };
    kly_timeline_to_text(a, &x);
    kly_timeline_to_text(b, &y);
    bool eq = x.len == y.len && memcmp(kly_sb_cstr(&x), kly_sb_cstr(&y), x.len) == 0;
    kly_sb_free(&x);
    kly_sb_free(&y);
    return eq;
}

uint64_t kly_timeline_hash(const KlyTimeline *t) {
    KlyStrBuf x = { 0 };
    kly_timeline_to_text(t, &x);
    uint64_t h = kly_hash_bytes(kly_sb_cstr(&x), x.len, 0x746c6e);
    kly_sb_free(&x);
    return h;
}

/* ---- editing ---- */

uint32_t kly_timeline_add_track(KlyTimeline *t, KlyTrackType type, const char *name) {
    if ((uint32_t)type >= KLY_TRACK_TYPE_COUNT || t->tracks.len >= MAX_TRACKS) return UINT32_MAX;
    KlyTimelineTrack tr = { .name = kly_strdup(name ? name : ""), .type = (uint32_t)type, .weight = 1.0f };
    kly_clip_init(&tr.curves, name ? name : "");
    kly_vec_push(&t->tracks, tr);
    return t->tracks.len - 1;
}

bool kly_timeline_remove_track(KlyTimeline *t, uint32_t track) {
    if (track >= t->tracks.len) return false;
    track_free(&t->tracks.data[track]);
    kly_vec_remove_at(&t->tracks, track);
    return true;
}

bool kly_timeline_move_track(KlyTimeline *t, uint32_t track, uint32_t to) {
    if (track >= t->tracks.len || to >= t->tracks.len) return false;
    KlyTimelineTrack tr = t->tracks.data[track];
    kly_vec_remove_at(&t->tracks, track);
    kly_vec_insert_at(&t->tracks, to, tr);
    return true;
}

static uint32_t insert_sorted(KlyTimelineTrack *tr, KlyTimelineClip c) {
    uint32_t at = 0;
    while (at < tr->clips.len && tr->clips.data[at].start <= c.start) at++;
    kly_vec_insert_at(&tr->clips, at, c);
    return at;
}

static bool clip_ok(const KlyTimelineClip *c) {
    return isfinite(c->start) && isfinite(c->duration) && c->duration > 0 && isfinite(c->clip_in) && isfinite(c->speed) &&
           isfinite(c->ease_in) && c->ease_in >= 0 && isfinite(c->ease_out) && c->ease_out >= 0 && isfinite(c->volume) &&
           c->ease_in_curve < KLY_TL_EASE_COUNT && c->ease_out_curve < KLY_TL_EASE_COUNT;
}

uint32_t kly_timeline_add_clip(KlyTimeline *t, uint32_t track, const KlyTimelineClip *clip) {
    if (track >= t->tracks.len || !clip || !clip_ok(clip) || t->tracks.data[track].clips.len >= MAX_CLIPS) return UINT32_MAX;
    KlyTimelineClip c = *clip;
    c.name = kly_strdup(clip->name ? clip->name : "");
    c.role = clip->role ? kly_strdup(clip->role) : NULL;
    return insert_sorted(&t->tracks.data[track], c);
}

bool kly_timeline_remove_clip(KlyTimeline *t, uint32_t track, uint32_t clip) {
    if (track >= t->tracks.len || clip >= t->tracks.data[track].clips.len) return false;
    clip_free(&t->tracks.data[track].clips.data[clip]);
    kly_vec_remove_at(&t->tracks.data[track].clips, clip);
    return true;
}

uint32_t kly_timeline_move_clip(KlyTimeline *t, uint32_t track, uint32_t clip, float start, uint32_t to_track) {
    if (track >= t->tracks.len || clip >= t->tracks.data[track].clips.len || !isfinite(start)) return UINT32_MAX;
    if (to_track >= t->tracks.len || t->tracks.data[to_track].type != t->tracks.data[track].type) return UINT32_MAX;
    KlyTimelineClip c = t->tracks.data[track].clips.data[clip];
    kly_vec_remove_at(&t->tracks.data[track].clips, clip);
    c.start = start;
    return insert_sorted(&t->tracks.data[to_track], c);
}

uint32_t kly_timeline_trim_clip(KlyTimeline *t, uint32_t track, uint32_t clip, float start, float end) {
    if (track >= t->tracks.len || clip >= t->tracks.data[track].clips.len || !isfinite(start) || !isfinite(end) ||
        !(end > start))
        return UINT32_MAX;
    KlyTimelineClip c = t->tracks.data[track].clips.data[clip];
    kly_vec_remove_at(&t->tracks.data[track].clips, clip);
    float sp = c.speed != 0 ? c.speed : 1.0f;
    c.clip_in += (start - c.start) * sp; /* the content stays where it was */
    c.start = start;
    c.duration = end - start;
    if (c.ease_in > c.duration) c.ease_in = c.duration;
    if (c.ease_out > c.duration) c.ease_out = c.duration;
    return insert_sorted(&t->tracks.data[track], c);
}

uint32_t kly_timeline_add_signal(KlyTimeline *t, uint32_t track, float time, const char *name, const char *payload,
                                 float value, bool retroactive) {
    if (track >= t->tracks.len || t->tracks.data[track].type != KLY_TRACK_SIGNAL || !isfinite(time) || !isfinite(value) ||
        t->tracks.data[track].signals.len >= MAX_CLIPS)
        return UINT32_MAX;
    KlyTimelineTrack *tr = &t->tracks.data[track];
    uint32_t at = 0;
    while (at < tr->signals.len && tr->signals.data[at].time <= time) at++;
    KlyTimelineSignal s = { time, kly_strdup(name ? name : ""), payload ? kly_strdup(payload) : NULL, value, retroactive };
    kly_vec_insert_at(&tr->signals, at, s);
    return at;
}

bool kly_timeline_remove_signal(KlyTimeline *t, uint32_t track, uint32_t signal) {
    if (track >= t->tracks.len || signal >= t->tracks.data[track].signals.len) return false;
    KlyTimelineSignal *s = &t->tracks.data[track].signals.data[signal];
    kly_free(s->name);
    kly_free(s->payload);
    kly_vec_remove_at(&t->tracks.data[track].signals, signal);
    return true;
}

void kly_timeline_fit_duration(KlyTimeline *t) {
    float end = 0;
    kly_vec_foreach(KlyTimelineTrack, tr, &t->tracks) {
        kly_vec_foreach(KlyTimelineClip, c, &tr->clips) end = fmaxf(end, c->start + c->duration);
        kly_vec_foreach(KlyTimelineSignal, s, &tr->signals) end = fmaxf(end, s->time);
        kly_vec_foreach(KlyChannel, ch, &tr->curves.channels) {
            float a, b;
            kly_fcurve_range(&ch->curve, &a, &b);
            if (ch->curve.key_count) end = fmaxf(end, b);
        }
    }
    t->duration = end;
}

/* ---- weights ---- */

float kly_timeline_ease(KlyTimelineEase curve, float t) {
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    switch (curve) {
    case KLY_TL_EASE_SMOOTH: return t * t * (3 - 2 * t);
    case KLY_TL_EASE_IN: return t * t;
    case KLY_TL_EASE_OUT: return 1 - (1 - t) * (1 - t);
    default: return t;
    }
}

/* Overlap of clip i with the next one (a cross-fade), 0 if none. */
static float overlap_next(const KlyTimelineTrack *tr, uint32_t i) {
    if (i + 1 >= tr->clips.len) return 0.0f;
    const KlyTimelineClip *a = &tr->clips.data[i], *b = &tr->clips.data[i + 1];
    float ov = KLY_MIN(a->start + a->duration, b->start + b->duration) - b->start;
    return ov > 0 ? ov : 0.0f;
}

float kly_timeline_clip_weight(const KlyTimelineTrack *tr, uint32_t i, float time) {
    if (i >= tr->clips.len) return 0.0f;
    const KlyTimelineClip *c = &tr->clips.data[i];
    float end = c->start + c->duration;
    /* the last instant of the last clip still counts (a hold) */
    if (!(time >= c->start && (time < end || (time == end && i + 1 == tr->clips.len)))) return 0.0f;
    float ov_prev = i > 0 ? overlap_next(tr, i - 1) : 0.0f, ov_next = overlap_next(tr, i);
    float win = 1.0f, wout = 1.0f;
    if (ov_prev > 0) win = kly_timeline_ease((KlyTimelineEase)c->ease_in_curve, (time - c->start) / ov_prev);
    else if (c->ease_in > 0) win = kly_timeline_ease((KlyTimelineEase)c->ease_in_curve, (time - c->start) / c->ease_in);
    if (ov_next > 0) {
        const KlyTimelineClip *n = &tr->clips.data[i + 1];
        if (time >= n->start) wout = 1.0f - kly_timeline_ease((KlyTimelineEase)n->ease_in_curve, (time - n->start) / ov_next);
    } else if (c->ease_out > 0) {
        wout = kly_timeline_ease((KlyTimelineEase)c->ease_out_curve, (end - time) / c->ease_out);
    }
    float w = KLY_MIN(win, wout);
    return w < 0 ? 0 : w > 1 ? 1 : w;
}

static int cmp_f(const void *x, const void *y) {
    float p = *(const float *)x, q = *(const float *)y;
    return p < q ? -1 : p > q;
}

uint32_t kly_timeline_key_times(const KlyTimelineTrack *tr, float key_time, float *out, uint32_t cap) {
    if (!tr->curves_local) {
        if (cap) out[0] = key_time;
        return 1;
    }
    /* the curves' range as the director plays them (fit to their keys, from 0 at the latest) */
    KlyClip range = tr->curves;
    kly_clip_fit_range(&range);
    float start = range.start > 0 ? 0 : range.start, len = range.end - start;
    uint32_t n = 0;
    kly_vec_foreach(const KlyTimelineClip, c, &tr->clips) {
        float sp = c->speed != 0 ? c->speed : 1.0f, end = c->start + c->duration;
        /* source time (clip_in + (t - start) * speed) reaches the key, or the key plus whole passes when looping */
        float s0 = c->clip_in, s1 = c->clip_in + c->duration * sp;
        float lo = KLY_MIN(s0, s1), hi = KLY_MAX(s0, s1);
        int64_t k0 = 0, k1 = 0;
        if (c->loop && len > 0) {
            k0 = (int64_t)ceilf((lo - key_time) / len - 1e-6f);
            k1 = (int64_t)floorf((hi - key_time) / len + 1e-6f);
            if (k1 - k0 > 4096) k1 = k0 + 4096;
        }
        for (int64_t k = k0; k <= k1; k++) {
            float st = key_time + (float)k * len;
            if (!c->loop && (key_time < start - 1e-6f || key_time > start + len + 1e-6f)) continue;
            float t = c->start + (st - c->clip_in) / sp;
            if (t < c->start - 1e-5f || t > end + 1e-5f) continue;
            if (n < cap) out[n] = t;
            n++;
        }
    }
    if (n > 1 && n <= cap) qsort(out, n, sizeof(float), cmp_f);
    return n;
}

/* ---- text ---- */

static KlyKdlValue fval(float f) {
    char buf[48];
    kly_format_float(f, buf, sizeof buf);
    return kly_kdl_float(strtod(buf, NULL));
}

static void put_f(KlyKdlDoc *d, KlyKdlNode *n, const char *key, float v) { kly_kdl_prop(d, n, key, fval(v)); }

static void put_str(KlyKdlDoc *d, KlyKdlNode *n, const char *key, const char *v) {
    if (v) kly_kdl_prop(d, n, key, kly_kdl_str(d, v));
}

void kly_timeline_write_kdl(const KlyTimeline *t, KlyKdlDoc *doc, KlyKdlNode *parent) {
    KlyKdlNode *n = kly_kdl_add(doc, parent, "ktimeline");
    kly_kdl_prop(doc, n, "version", kly_kdl_int(1));
    put_str(doc, n, "name", t->name ? t->name : "");
    kly_kdl_prop(doc, n, "guid", kly_kdl_uint(t->guid));
    put_f(doc, n, "duration", t->duration);
    put_f(doc, n, "fps", t->fps);
    kly_vec_foreach(const KlyTimelineTrack, tr, &t->tracks) {
        KlyKdlNode *k = kly_kdl_add(doc, n, "track");
        kly_kdl_arg(doc, k, kly_kdl_str(doc, tr->name ? tr->name : ""));
        kly_kdl_prop(doc, k, "type", kly_kdl_str(doc, track_names[tr->type < KLY_TRACK_TYPE_COUNT ? tr->type : 0]));
        put_str(doc, k, "role", tr->role);
        if (tr->guid) kly_kdl_prop(doc, k, "guid", kly_kdl_uint(tr->guid));
        if (tr->weight != 1.0f) put_f(doc, k, "weight", tr->weight);
        if (tr->additive) kly_kdl_prop(doc, k, "additive", kly_kdl_bool(true));
        if (tr->muted) kly_kdl_prop(doc, k, "muted", kly_kdl_bool(true));
        if (tr->curves_local) kly_kdl_prop(doc, k, "local", kly_kdl_bool(true));
        if (tr->type == KLY_TRACK_ACTIVATION && tr->post)
            kly_kdl_prop(doc, k, "post", kly_kdl_str(doc, post_names[tr->post < 3 ? tr->post : 0]));
        kly_vec_foreach(const KlyTimelineClip, c, &tr->clips) {
            KlyKdlNode *cn = kly_kdl_add(doc, k, "clip");
            kly_kdl_arg(doc, cn, kly_kdl_str(doc, c->name ? c->name : ""));
            put_f(doc, cn, "start", c->start);
            put_f(doc, cn, "duration", c->duration);
            if (c->asset) kly_kdl_prop(doc, cn, "asset", kly_kdl_uint(c->asset));
            if (c->camera) kly_kdl_prop(doc, cn, "camera", kly_kdl_uint(c->camera));
            put_str(doc, cn, "role", c->role);
            if (c->clip_in != 0) put_f(doc, cn, "clip-in", c->clip_in);
            if (c->speed != 0 && c->speed != 1) put_f(doc, cn, "speed", c->speed);
            if (c->ease_in != 0) put_f(doc, cn, "ease-in", c->ease_in);
            if (c->ease_out != 0) put_f(doc, cn, "ease-out", c->ease_out);
            if (c->ease_in_curve) kly_kdl_prop(doc, cn, "ease-in-curve", kly_kdl_str(doc, ease_names[c->ease_in_curve]));
            if (c->ease_out_curve) kly_kdl_prop(doc, cn, "ease-out-curve", kly_kdl_str(doc, ease_names[c->ease_out_curve]));
            if (c->loop) kly_kdl_prop(doc, cn, "loop", kly_kdl_bool(true));
            if (c->volume != 0 && c->volume != 1) put_f(doc, cn, "volume", c->volume);
        }
        kly_vec_foreach(const KlyTimelineSignal, s, &tr->signals) {
            KlyKdlNode *sn = kly_kdl_add(doc, k, "signal");
            kly_kdl_arg(doc, sn, fval(s->time));
            kly_kdl_arg(doc, sn, kly_kdl_str(doc, s->name ? s->name : ""));
            put_str(doc, sn, "payload", s->payload);
            if (s->value != 0) put_f(doc, sn, "value", s->value);
            if (s->retroactive) kly_kdl_prop(doc, sn, "retroactive", kly_kdl_bool(true));
        }
        if (tr->type == KLY_TRACK_PROPERTY && tr->curves.channels.len) kly_clip_write_kdl(&tr->curves, doc, k);
    }
}

void kly_timeline_to_text(const KlyTimeline *t, KlyStrBuf *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_timeline_write_kdl(t, &d, NULL);
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
}

#define ERR(line, ...)                                                                   \
    do {                                                                                 \
        if (err) kly_sb_appendf(err, "line %u: ", (line)), kly_sb_appendf(err, __VA_ARGS__), kly_sb_append_char(err, '\n'); \
        ok = false;                                                                      \
    } while (0)

static bool finite_prop(const KlyKdlNode *n, const char *key, float dflt, float *out) {
    const KlyKdlValue *v = kly_kdl_get_prop(n, key);
    if (!v) {
        *out = dflt;
        return true;
    }
    if (!kly_kdl_is_number(v)) return false;
    double d = kly_kdl_as_float(v, dflt);
    if (!isfinite(d) || fabs(d) > 1e30) return false;
    *out = (float)d;
    return true;
}

static int find_name(const char *const *names, int count, const char *s) {
    for (int i = 0; s && i < count; i++)
        if (strcmp(names[i], s) == 0) return i;
    return -1;
}

static char *opt_str(const KlyKdlNode *n, const char *key) {
    const KlyKdlValue *v = kly_kdl_get_prop(n, key);
    return v && v->type == KLY_KDL_STRING ? kly_strdup(v->s) : NULL;
}

static bool read_clip(const KlyKdlNode *c, KlyTimelineTrack *tr, KlyStrBuf *err) {
    bool ok = true;
    KlyTimelineClip clip = { 0 };
    const KlyKdlValue *name = kly_kdl_get_arg(c, 0);
    if (!finite_prop(c, "start", 0, &clip.start) || !finite_prop(c, "duration", 0, &clip.duration) ||
        !finite_prop(c, "clip-in", 0, &clip.clip_in) || !finite_prop(c, "speed", 1, &clip.speed) ||
        !finite_prop(c, "ease-in", 0, &clip.ease_in) || !finite_prop(c, "ease-out", 0, &clip.ease_out) ||
        !finite_prop(c, "volume", 1, &clip.volume))
        ERR(c->line, "clip: bad number");
    int ei = find_name(ease_names, KLY_TL_EASE_COUNT, kly_kdl_as_str(kly_kdl_get_prop(c, "ease-in-curve"), "linear"));
    int eo = find_name(ease_names, KLY_TL_EASE_COUNT, kly_kdl_as_str(kly_kdl_get_prop(c, "ease-out-curve"), "linear"));
    if (ei < 0 || eo < 0) ERR(c->line, "clip: unknown ease curve");
    clip.ease_in_curve = ei < 0 ? 0 : (uint32_t)ei;
    clip.ease_out_curve = eo < 0 ? 0 : (uint32_t)eo;
    clip.asset = kly_kdl_as_uint(kly_kdl_get_prop(c, "asset"), 0);
    clip.camera = kly_kdl_as_uint(kly_kdl_get_prop(c, "camera"), 0);
    clip.loop = kly_kdl_as_bool(kly_kdl_get_prop(c, "loop"), false);
    if (ok && !clip_ok(&clip)) ERR(c->line, "clip: duration must be positive, eases not negative");
    if (ok && tr->clips.len >= MAX_CLIPS) ERR(c->line, "too many clips");
    if (!ok) return false;
    clip.name = kly_strdup(name && name->type == KLY_KDL_STRING ? name->s : "");
    clip.role = opt_str(c, "role");
    insert_sorted(tr, clip);
    return true;
}

bool kly_timeline_read_kdl(const KlyKdlNode *n, KlyTimeline *out, KlyStrBuf *err) {
    kly_timeline_init(out, kly_kdl_as_str(kly_kdl_get_prop(n, "name"), ""));
    bool ok = true;
    if (!n->name || strcmp(n->name, "ktimeline") != 0) {
        ERR(n->line, "expected a ktimeline node");
        return false;
    }
    if (kly_kdl_as_int(kly_kdl_get_prop(n, "version"), 1) != 1) ERR(n->line, "unsupported ktimeline version");
    out->guid = kly_kdl_as_uint(kly_kdl_get_prop(n, "guid"), 0);
    if (!finite_prop(n, "duration", 0, &out->duration) || !finite_prop(n, "fps", 30, &out->fps) || out->duration < 0)
        ERR(n->line, "bad duration or fps");
    kly_kdl_foreach_child(n, k) {
        if (!ok) break;
        if (strcmp(k->name, "track") != 0) {
            ERR(k->line, "unknown node %s", k->name);
            break;
        }
        int type = find_name(track_names, KLY_TRACK_TYPE_COUNT, kly_kdl_as_str(kly_kdl_get_prop(k, "type"), ""));
        if (type < 0) {
            ERR(k->line, "unknown track type");
            break;
        }
        const KlyKdlValue *tn = kly_kdl_get_arg(k, 0);
        uint32_t ti = kly_timeline_add_track(out, (KlyTrackType)type, tn && tn->type == KLY_KDL_STRING ? tn->s : "");
        if (ti == UINT32_MAX) {
            ERR(k->line, "too many tracks");
            break;
        }
        KlyTimelineTrack *tr = &out->tracks.data[ti];
        tr->role = opt_str(k, "role");
        tr->guid = kly_kdl_as_uint(kly_kdl_get_prop(k, "guid"), 0);
        if (!finite_prop(k, "weight", 1, &tr->weight)) ERR(k->line, "bad weight");
        tr->additive = kly_kdl_as_bool(kly_kdl_get_prop(k, "additive"), false);
        tr->muted = kly_kdl_as_bool(kly_kdl_get_prop(k, "muted"), false);
        tr->curves_local = kly_kdl_as_bool(kly_kdl_get_prop(k, "local"), false);
        int post = find_name(post_names, 3, kly_kdl_as_str(kly_kdl_get_prop(k, "post"), "keep"));
        if (post < 0) ERR(k->line, "unknown activation post");
        tr->post = post < 0 ? 0 : (uint32_t)post;
        kly_kdl_foreach_child(k, c) {
            if (!ok) break;
            if (strcmp(c->name, "clip") == 0) {
                ok = read_clip(c, tr, err);
            } else if (strcmp(c->name, "signal") == 0) {
                const KlyKdlValue *t = kly_kdl_get_arg(c, 0), *nm = kly_kdl_get_arg(c, 1);
                float value;
                if (!t || !kly_kdl_is_number(t) || !isfinite(kly_kdl_as_float(t, 0)) || fabs(kly_kdl_as_float(t, 0)) > 1e30 ||
                    !finite_prop(c, "value", 0, &value)) {
                    ERR(c->line, "signal needs a time");
                    break;
                }
                if (tr->type != KLY_TRACK_SIGNAL) {
                    ERR(c->line, "signal outside a signal track");
                    break;
                }
                const KlyKdlValue *pl = kly_kdl_get_prop(c, "payload");
                if (kly_timeline_add_signal(out, ti, (float)kly_kdl_as_float(t, 0), nm && nm->type == KLY_KDL_STRING ? nm->s : "",
                                            pl && pl->type == KLY_KDL_STRING ? pl->s : NULL, value,
                                            kly_kdl_as_bool(kly_kdl_get_prop(c, "retroactive"), false)) == UINT32_MAX) {
                    ERR(c->line, "too many signals");
                    break;
                }
            } else if (strcmp(c->name, "kanim") == 0) {
                if (tr->type != KLY_TRACK_PROPERTY || tr->curves.channels.len) {
                    ERR(c->line, "curves only in a property track, once");
                    break;
                }
                kly_clip_free(&tr->curves);
                if (!kly_clip_read_kdl(c, &tr->curves, err)) ok = false;
            } else {
                ERR(c->line, "unknown node %s", c->name);
            }
        }
    }
    return ok;
}

bool kly_timeline_from_text(KlyStr text, KlyTimeline *out, KlyStrBuf *err) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    if (!kly_kdl_parse(&d, text)) {
        if (err) kly_sb_appendf(err, "line %u: %s\n", d.error_line, d.error);
        kly_kdl_free(&d);
        kly_timeline_init(out, "");
        return false;
    }
    const KlyKdlNode *n = kly_kdl_child(&d.root, "ktimeline");
    bool ok;
    if (!n || d.root.child_count != 1) {
        if (err) kly_sb_append_c(err, "expected one ktimeline node\n");
        kly_timeline_init(out, "");
        ok = false;
    } else {
        ok = kly_timeline_read_kdl(n, out, err);
    }
    kly_kdl_free(&d);
    return ok;
}

bool kly_timeline_load(const char *path, KlyTimeline *out) {
    size_t len = 0;
    char *text = kly_fs_read(path, &len);
    if (!text) {
        kly_timeline_init(out, "");
        return false;
    }
    KlyStrBuf err = { 0 };
    bool ok = kly_timeline_from_text((KlyStr){ text, len }, out, &err);
    if (!ok) kly_log_warn("timeline: %s: %s", path, kly_sb_cstr(&err));
    kly_sb_free(&err);
    kly_free(text);
    return ok;
}

bool kly_timeline_save(const KlyTimeline *t, const char *path) {
    KlyStrBuf sb = { 0 };
    kly_timeline_to_text(t, &sb);
    bool ok = kly_fs_write(path, kly_sb_cstr(&sb), sb.len);
    kly_sb_free(&sb);
    return ok;
}
