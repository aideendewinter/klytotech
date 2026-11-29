/* Directors: timeline playback in simulation ticks, track evaluation
 * (anim overlays, activation, camera overrides, audio cues, signals,
 * nested timelines) and the timeline library (see timeline.h). */
#include "kly/timeline.h"

#include "kly/fs.h"
#include "kly/log.h"

#include <math.h>
#include <stdlib.h>

#define MAX_NESTING 4u
/* Overlay slots: depth * SLOT_DEPTH + track index (stable, ordered). */
#define SLOT_DEPTH 4096u

KLY_COMPONENT_IMPL(KlyTimelineBinding, KLY_TIMELINE_BINDING_FIELDS)

KlyTypeId KlyDirector__kly_type;
static void director_ctor(void *p, uint32_t n, const KlyTypeDesc *t) {
    KLY_UNUSED(t);
    KlyDirector *d = p;
    for (uint32_t i = 0; i < n; i++) {
        memset(&d[i], 0, sizeof d[i]);
        d[i].speed = 1.0f;
        d[i].wrap = KLY_WRAP_HOLD;
    }
}
const KlyTypeDesc *KlyDirector__kly_desc(void) {
    typedef KlyDirector KLY_CUR_TYPE_;
    static const KlyFieldDesc fields[] = { KLY_DIRECTOR_FIELDS(KLY_DESC_FIELD_) };
    static const KlyTypeDesc desc = { .name = "KlyDirector", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyDirector),
                                      .align = _Alignof(KlyDirector), .fields = fields,
                                      .field_count = KLY_ARRAY_COUNT(fields), .hooks = { .ctor = director_ctor } };
    return &desc;
}

void kly_timeline_register_components(KlyEcs *ecs) {
    KlyTypeRegistry *types = kly_ecs_types(ecs);
    KlyTypeId t = kly_types_find(types, "KlyTimelineBinding");
    KlyTimelineBinding__kly_type = t ? t : kly_types_register(types, KlyTimelineBinding__kly_desc());
    KlyId id = kly_component_lookup(ecs, "KlyDirector");
    if (id) KlyDirector__kly_type = (KlyTypeId)id;
    else kly_register(ecs, KlyDirector);
    kly_anim_register_components(ecs);
    kly_camera_register_components(ecs);
}

typedef KlyVec(KlyTimelineEvent) EventVec;

typedef struct Playing {
    uint64_t key;
    KlyTimelineAudioCue cue;
    bool seen;
} Playing;

/* A signal a skip fired for the next tick, as a load read it (the
 * director by GUID: it may come back with a zone the load's settle loads;
 * name and payload point into the library). */
typedef struct SavedEvent {
    uint64_t director;
    KlyTimelineEvent ev;
} SavedEvent;
typedef KlyVec(SavedEvent) SavedEventVec;

#define TIMELINE_SAVE_VERSION 1u

struct KlyTimelineSystem {
    KlyEcs *ecs;
    KlyAnim *anim;
    KlyAnimLibrary *lib;
    KlyMap index;                    /* guid -> timeline index + 1 */
    KlyVec(KlyTimeline *) timelines;
    KlyQuery *q_dir;
    KlyVec(KlyEntity) dirs;
    EventVec events, pending;
    KlyVec(KlyTimelineAudioCue) cues;
    KlyVec(Playing) playing;         /* audio clips playing (presentation) */
    KlySystemId system;
    KlySave *save;
    SavedEventVec restore;           /* a load's pending signals, placed at the next tick or skip */
    KlyVec(KlyTimelineAudioCue) stops; /* sounds a load stopped: cued at the next tick */
};

static void take_restored(KlyTimelineSystem *s);

static void tick_system(KlyIter *it) { kly_timeline_tick((KlyTimelineSystem *)it->ctx, it->dt); }

KlyTimelineSystem *kly_timeline_create(const KlyTimelineDesc *desc) {
    KlyTimelineSystem *s = KLY_NEW(KlyTimelineSystem);
    s->ecs = desc->ecs;
    s->anim = desc->anim;
    s->lib = desc->anim ? kly_anim_library(desc->anim) : NULL;
    kly_timeline_register_components(s->ecs);
    KlyQueryDesc q = { 0 };
    q.terms[0] = (KlyTerm){ KLY_ID(KlyDirector), KLY_ACCESS_WRITE, KLY_OPER_AND };
    s->q_dir = kly_query_new(s->ecs, &q);
    if (!desc->no_system) {
        KlySystemDesc sd = { 0 };
        sd.name = "Timeline.tick";
        sd.phase = KLY_PHASE_PRE_UPDATE;
        sd.fn = tick_system;
        sd.ctx = s;
        sd.main_thread = true;
        sd.extra_writes[0] = KLY_ID(KlyDirector);
        sd.extra_writes[1] = KLY_ID(KlyVisibility);
        sd.extra_writes[2] = KLY_ID(KlyCameraBrain);
        s->system = kly_system_register(s->ecs, &sd);
    }
    return s;
}

void kly_timeline_destroy(KlyTimelineSystem *s) {
    if (!s) return;
    kly_vec_foreach(KlyTimeline *, t, &s->timelines) {
        kly_timeline_free(*t);
        kly_free(*t);
    }
    kly_vec_free(&s->timelines);
    kly_map_free(&s->index);
    kly_query_free(s->ecs, s->q_dir);
    kly_vec_free(&s->dirs);
    kly_vec_free(&s->events);
    kly_vec_free(&s->pending);
    kly_vec_free(&s->cues);
    kly_vec_free(&s->playing);
    if (s->save) kly_save_unregister_chunk(s->save, KLY_SAVE_CHUNK_TIMELINE);
    kly_vec_free(&s->restore);
    kly_vec_free(&s->stops);
    kly_free(s);
}

/* ---- library ---- */

static uint64_t curves_id(uint64_t timeline, uint32_t track) {
    return kly_hash_combine(kly_hash_combine(timeline, 0x746c6375ull), track) | 1u;
}

/* Property tracks play their curves as library clips. */
static void register_curves(KlyTimelineSystem *s, const KlyTimeline *t) {
    if (!s->lib) return;
    for (uint32_t i = 0; i < t->tracks.len; i++) {
        const KlyTimelineTrack *tr = &t->tracks.data[i];
        if (tr->type != KLY_TRACK_PROPERTY || !tr->curves.channels.len) continue;
        KlyClip c;
        kly_clip_copy(&c, &tr->curves);
        c.guid = curves_id(t->guid, i);
        c.source = 0;
        kly_clip_fit_range(&c);
        if (c.start > 0) c.start = 0;
        kly_anim_library_add_clip(s->lib, &c);
        kly_clip_free(&c);
    }
}

void kly_timeline_add(KlyTimelineSystem *s, const KlyTimeline *t) {
    KlyTimeline *copy = KLY_NEW(KlyTimeline);
    kly_timeline_copy(copy, t);
    uint64_t v;
    if (kly_map_get(&s->index, t->guid, &v)) {
        kly_timeline_free(s->timelines.data[v - 1]);
        kly_free(s->timelines.data[v - 1]);
        s->timelines.data[v - 1] = copy;
    } else {
        kly_vec_push(&s->timelines, copy);
        kly_map_set(&s->index, t->guid, s->timelines.len);
    }
    register_curves(s, copy);
}

const KlyTimeline *kly_timeline_get(const KlyTimelineSystem *s, uint64_t guid) {
    uint64_t v;
    return guid && kly_map_get(&s->index, guid, &v) ? s->timelines.data[v - 1] : NULL;
}

KlyTimeline *kly_timeline_edit(KlyTimelineSystem *s, uint64_t guid) { return (KlyTimeline *)kly_timeline_get(s, guid); }

uint32_t kly_timeline_count(const KlyTimelineSystem *s) { return s->timelines.len; }
const KlyTimeline *kly_timeline_at(const KlyTimelineSystem *s, uint32_t i) {
    return i < s->timelines.len ? s->timelines.data[i] : NULL;
}

uint32_t kly_timeline_activation_guids(const KlyTimelineSystem *s, uint64_t *out, uint32_t cap) {
    uint32_t n = 0;
    kly_vec_foreach(KlyTimeline *const, tp, &s->timelines) kly_vec_foreach(const KlyTimelineTrack, tr, &(*tp)->tracks) {
        if (tr->type != KLY_TRACK_ACTIVATION || !tr->guid) continue;
        if (n < cap) out[n] = tr->guid;
        n++;
    }
    return n;
}

static void activation_roles(const KlyTimelineSystem *s, const KlyTimeline *t, const char **out, uint32_t cap, uint32_t *n,
                             uint32_t depth) {
    if (!t || depth > 8) return;
    kly_vec_foreach(const KlyTimelineTrack, tr, &t->tracks) {
        if (tr->type == KLY_TRACK_ACTIVATION && !tr->guid) {
            if (*n < cap) out[*n] = tr->role && tr->role[0] ? tr->role : NULL;
            (*n)++;
        } else if (tr->type == KLY_TRACK_NESTED) {
            kly_vec_foreach(const KlyTimelineClip, c, &tr->clips) activation_roles(s, kly_timeline_get(s, c->asset), out, cap, n, depth + 1);
        }
    }
}

uint32_t kly_timeline_activation_roles(const KlyTimelineSystem *s, uint64_t timeline, const char **out, uint32_t cap) {
    uint32_t n = 0;
    activation_roles(s, kly_timeline_get(s, timeline), out, cap, &n, 0);
    return n;
}

void kly_timeline_changed(KlyTimelineSystem *s, uint64_t guid) {
    const KlyTimeline *t = kly_timeline_get(s, guid);
    if (t) register_curves(s, t);
}

static bool ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), k = strlen(suffix);
    return n > k && strcmp(s + n - k, suffix) == 0;
}

static uint32_t load_dir(KlyTimelineSystem *s, const char *dir, uint32_t depth) {
    KlyPathList names = { 0 };
    if (depth > 32 || !kly_fs_list(dir, &names)) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < names.len; i++) {
        KlyStrBuf p = { 0 };
        kly_path_join(&p, dir, names.data[i]);
        if (kly_fs_is_dir(kly_sb_cstr(&p))) {
            n += load_dir(s, kly_sb_cstr(&p), depth + 1);
        } else if (ends_with(names.data[i], ".ktimeline")) {
            KlyTimeline t;
            if (kly_timeline_load(kly_sb_cstr(&p), &t)) {
                kly_timeline_add(s, &t);
                n++;
            }
            kly_timeline_free(&t);
        }
        kly_sb_free(&p);
    }
    kly_fs_list_free(&names);
    return n;
}

uint32_t kly_timeline_load_dir(KlyTimelineSystem *s, const char *dir) { return load_dir(s, dir, 0); }

/* ---- evaluation ---- */

typedef struct Eval {
    KlyTimelineSystem *s;
    KlyEntity dir;
    const KlyDirector *d;
    uint64_t dir_guid;
    bool playing;            /* audio cues only while playing */
} Eval;

static KlyEntity binding(const Eval *ev, const KlyTimelineTrack *tr) {
    if (tr->guid) return kly_entity_by_guid(ev->s->ecs, tr->guid);
    if (tr->role && *tr->role) {
        kly_vec_foreach(const KlyTimelineBinding, b, &ev->d->bindings) if (b->role && strcmp(b->role, tr->role) == 0)
            return kly_entity_by_guid(ev->s->ecs, b->guid);
        return KLY_ENTITY_NULL;
    }
    return ev->dir;
}

static uint64_t role_guid(const Eval *ev, const char *role) {
    if (!role) return 0;
    kly_vec_foreach(const KlyTimelineBinding, b, &ev->d->bindings) if (b->role && strcmp(b->role, role) == 0) return b->guid;
    return 0;
}

/* Local time of a clip's source at timeline time t. */
static float source_time(const KlyTimelineClip *c, float t) {
    float sp = c->speed != 0 ? c->speed : 1.0f;
    return c->clip_in + (t - c->start) * sp;
}

static float wrap_into(float t, float len, bool loop) {
    if (!(len > 0)) return 0.0f;
    if (loop) {
        float f = fmodf(t, len);
        return f < 0 ? f + len : f;
    }
    return t < 0 ? 0 : t > len ? len : t;
}

static void eval_timeline(Eval *ev, const KlyTimeline *tl, float t, uint32_t depth) {
    KlyTimelineSystem *s = ev->s;
    for (uint32_t k = 0; k < tl->tracks.len; k++) {
        const KlyTimelineTrack *tr = &tl->tracks.data[k];
        if (tr->muted || tr->type == KLY_TRACK_SIGNAL) continue;
        KlyEntity target = tr->type == KLY_TRACK_NESTED ? ev->dir : binding(ev, tr);
        if (!target) continue;
        uint32_t slot = depth * SLOT_DEPTH + k;
        switch (tr->type) {
        case KLY_TRACK_ANIMATION: {
            if (!s->anim) break;
            KlyAnimOverlayClip clips[KLY_ANIM_MAX_OVERLAY_CLIPS];
            uint32_t n = 0;
            for (uint32_t i = 0; i < tr->clips.len && n < KLY_ANIM_MAX_OVERLAY_CLIPS; i++) {
                float w = kly_timeline_clip_weight(tr, i, t);
                if (!(w > 0)) continue;
                const KlyTimelineClip *c = &tr->clips.data[i];
                const KlyClip *lc = s->lib ? kly_anim_library_clip(s->lib, c->asset) : NULL;
                if (!lc) continue;
                float local = wrap_into(source_time(c, t), lc->end - lc->start, c->loop);
                clips[n++] = (KlyAnimOverlayClip){ c->asset, lc->start + local, w };
            }
            if (n) kly_anim_set_overlay(s->anim, target, slot, tr->weight, tr->additive, clips, n);
            break;
        }
        case KLY_TRACK_PROPERTY:
            if (!s->anim || !tr->curves.channels.len) break;
            if (!tr->curves_local) {
                kly_anim_set_overlay(s->anim, target, slot, tr->weight, false,
                                     &(KlyAnimOverlayClip){ curves_id(tl->guid, k), t, 1.0f }, 1);
                break;
            }
            {
                /* clip-local curves: inside each clip, at its source time */
                const KlyClip *lc = s->lib ? kly_anim_library_clip(s->lib, curves_id(tl->guid, k)) : NULL;
                KlyAnimOverlayClip clips[KLY_ANIM_MAX_OVERLAY_CLIPS];
                uint32_t n = 0;
                for (uint32_t i = 0; lc && i < tr->clips.len && n < KLY_ANIM_MAX_OVERLAY_CLIPS; i++) {
                    float w = kly_timeline_clip_weight(tr, i, t);
                    if (!(w > 0)) continue;
                    const KlyTimelineClip *c = &tr->clips.data[i];
                    float local = wrap_into(source_time(c, t) - lc->start, lc->end - lc->start, c->loop);
                    clips[n++] = (KlyAnimOverlayClip){ curves_id(tl->guid, k), lc->start + local, w };
                }
                if (n) kly_anim_set_overlay(s->anim, target, slot, tr->weight, false, clips, n);
            }
            break;
        case KLY_TRACK_ACTIVATION: {
            bool active = false;
            for (uint32_t i = 0; i < tr->clips.len && !active; i++) {
                const KlyTimelineClip *c = &tr->clips.data[i];
                active = t >= c->start && t < c->start + c->duration;
            }
            KlyVisibility *v = kly_ensure(s->ecs, target, KlyVisibility);
            if (v) v->visible = active;
            break;
        }
        case KLY_TRACK_CAMERA: {
            uint64_t cams[2] = { 0, 0 };
            float ws[2] = { 0, 0 };
            uint32_t n = 0;
            for (uint32_t i = 0; i < tr->clips.len && n < 2; i++) {
                float w = kly_timeline_clip_weight(tr, i, t);
                if (!(w > 0)) continue;
                const KlyTimelineClip *c = &tr->clips.data[i];
                uint64_t g = c->camera ? c->camera : role_guid(ev, c->role);
                if (!g) continue;
                cams[n] = g, ws[n] = w, n++;
            }
            if (n == 1) kly_camera_brain_override(s->ecs, target, cams[0], 0, 0, ws[0]);
            else if (n == 2) kly_camera_brain_override(s->ecs, target, cams[0], cams[1], ws[1], KLY_MIN(1.0f, ws[0] + ws[1]));
            break;
        }
        case KLY_TRACK_AUDIO: {
            if (!ev->playing) break;
            for (uint32_t i = 0; i < tr->clips.len; i++) {
                const KlyTimelineClip *c = &tr->clips.data[i];
                if (!(t >= c->start && t < c->start + c->duration)) continue;
                uint64_t key = kly_hash_combine(kly_hash_combine(kly_hash_combine(ev->dir_guid, tl->guid), depth * 65536u + k), i);
                Playing *p = NULL;
                kly_vec_foreach(Playing, pp, &s->playing) if (pp->key == key) p = pp;
                if (!p) {
                    KlyTimelineAudioCue cue = { ev->dir, target, c->asset, source_time(c, t), c->volume != 0 ? c->volume : 1.0f,
                                                c->loop, false, key };
                    kly_vec_push(&s->cues, cue);
                    kly_vec_push(&s->playing, ((Playing){ key, cue, true }));
                } else {
                    p->seen = true;
                }
            }
            break;
        }
        case KLY_TRACK_NESTED:
            if (depth + 1 >= MAX_NESTING) break;
            for (uint32_t i = 0; i < tr->clips.len; i++) {
                const KlyTimelineClip *c = &tr->clips.data[i];
                if (!(t >= c->start && t < c->start + c->duration)) continue;
                const KlyTimeline *sub = kly_timeline_get(s, c->asset);
                if (!sub || sub == tl) continue;
                eval_timeline(ev, sub, wrap_into(source_time(c, t), sub->duration, c->loop), depth + 1);
            }
            break;
        default: break;
        }
    }
}

/* Signals crossed going from a to b (b < a: backwards), nested ones too.
 * include_a: a signal exactly at a fires (playback just started there). */
static void fire_signals(Eval *ev, const KlyTimeline *tl, float a, float b, bool include_a, bool retro_only, uint32_t depth,
                         EventVec *out) {
    bool fwd = b >= a;
    for (uint32_t k = 0; k < tl->tracks.len; k++) {
        const KlyTimelineTrack *tr = &tl->tracks.data[k];
        if (tr->muted) continue;
        if (tr->type == KLY_TRACK_SIGNAL) {
            for (uint32_t i = 0; i < tr->signals.len; i++) {
                uint32_t si = fwd ? i : tr->signals.len - 1 - i;
                const KlyTimelineSignal *sg = &tr->signals.data[si];
                if (retro_only && !sg->retroactive) continue;
                bool in = fwd ? ((include_a ? sg->time >= a : sg->time > a) && sg->time <= b)
                              : ((include_a ? sg->time <= a : sg->time < a) && sg->time >= b);
                if (in)
                    kly_vec_push(out, ((KlyTimelineEvent){ ev->dir, tl->guid, sg->name, sg->payload, sg->value, sg->time }));
            }
        } else if (tr->type == KLY_TRACK_NESTED && depth + 1 < MAX_NESTING) {
            for (uint32_t i = 0; i < tr->clips.len; i++) {
                const KlyTimelineClip *c = &tr->clips.data[i];
                const KlyTimeline *sub = kly_timeline_get(ev->s, c->asset);
                if (!sub || sub == tl) continue;
                /* the part of [a, b] inside the clip, in the sub-timeline's time */
                float lo = fwd ? a : b, hi = fwd ? b : a;
                float cs = c->start, ce = c->start + c->duration;
                if (hi < cs || lo > ce) continue;
                float sa = source_time(c, fwd ? KLY_MAX(a, cs) : KLY_MIN(a, ce));
                float sb = source_time(c, fwd ? KLY_MIN(b, ce) : KLY_MAX(b, cs));
                bool inc = include_a || (fwd ? a < cs : a > ce);
                float len = sub->duration;
                if (!c->loop || !(len > 0)) {
                    fire_signals(ev, sub, sa, sb, inc, retro_only, depth + 1, out);
                    continue;
                }
                /* looping: each pass of the range through the nested timeline (a few at most) */
                bool sfwd = sb >= sa;
                float ka = floorf(sa / len), kb = floorf(sb / len);
                if (sfwd ? (sb == kb * len && kb > ka) : (sa == ka * len && ka > kb)) {
                    if (sfwd) kb -= 1; else ka -= 1; /* ends exactly on a wrap: the next pass starts there */
                }
                float k0 = sfwd ? ka : kb, k1 = sfwd ? kb : ka;
                if (k1 - k0 > 8) k0 = k1 - 8;
                for (float kk = sfwd ? k0 : k1; sfwd ? kk <= k1 : kk >= k0; kk += sfwd ? 1.0f : -1.0f) {
                    float pa = sfwd ? (kk == ka ? sa - ka * len : 0) : (kk == ka ? sa - ka * len : len);
                    float pb = sfwd ? (kk == kb ? sb - kb * len : len) : (kk == kb ? sb - kb * len : 0);
                    fire_signals(ev, sub, pa, pb, inc || kk != ka, retro_only, depth + 1, out);
                }
            }
        }
    }
}

static void release(KlyTimelineSystem *s, KlyEntity e, const KlyDirector *d, const KlyTimeline *tl) {
    Eval ev = { s, e, d, kly_entity_guid(s->ecs, e), false };
    for (uint32_t k = 0; tl && k < tl->tracks.len; k++) {
        const KlyTimelineTrack *tr = &tl->tracks.data[k];
        if (tr->type != KLY_TRACK_ACTIVATION || tr->post == KLY_ACTIVATION_KEEP) continue;
        KlyEntity target = binding(&ev, tr);
        KlyVisibility *v = target ? kly_ensure(s->ecs, target, KlyVisibility) : NULL;
        if (v) v->visible = tr->post == KLY_ACTIVATION_ACTIVE;
    }
}

/* Stops the audio of directors whose clips weren't seen this tick. */
static void audio_sweep(KlyTimelineSystem *s) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->playing.len; i++) {
        Playing *p = &s->playing.data[i];
        if (p->seen) {
            p->seen = false;
            s->playing.data[n++] = *p;
            continue;
        }
        KlyTimelineAudioCue stop = p->cue;
        stop.stop = true;
        kly_vec_push(&s->cues, stop);
    }
    s->playing.len = n;
}

typedef struct GuidEntity {
    uint64_t guid;
    KlyEntity e;
} GuidEntity;

static int cmp_ge(const void *x, const void *y) {
    const GuidEntity *a = x, *b = y;
    if (a->guid != b->guid) return a->guid < b->guid ? -1 : 1;
    return kly_entity_index(a->e) < kly_entity_index(b->e) ? -1 : kly_entity_index(a->e) > kly_entity_index(b->e);
}

static void sorted_directors(KlyTimelineSystem *s) {
    KlyVec(GuidEntity) tmp = { 0 };
    for (KlyIter it = kly_query_iter(s->ecs, s->q_dir); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++) {
            uint64_t g = kly_entity_guid(s->ecs, it.entities[i]);
            kly_vec_push(&tmp, ((GuidEntity){ g ? g : kly_entity_index(it.entities[i]), it.entities[i] }));
        }
    if (tmp.len > 1) qsort(tmp.data, tmp.len, sizeof *tmp.data, cmp_ge);
    kly_vec_clear(&s->dirs);
    kly_vec_foreach(GuidEntity, g, &tmp) kly_vec_push(&s->dirs, g->e);
    kly_vec_free(&tmp);
}

void kly_timeline_tick(KlyTimelineSystem *s, float dt) {
    /* deferred: activation adds KlyVisibility without moving directors */
    kly_ecs_defer_begin(s->ecs);
    take_restored(s);
    kly_vec_clear(&s->events);
    kly_vec_foreach(KlyTimelineEvent, e, &s->pending) kly_vec_push(&s->events, *e);
    kly_vec_clear(&s->pending);
    kly_vec_clear(&s->cues);
    kly_vec_foreach(KlyTimelineAudioCue, c, &s->stops) kly_vec_push(&s->cues, *c);
    kly_vec_clear(&s->stops);
    sorted_directors(s);
    kly_vec_foreach(KlyEntity, ep, &s->dirs) {
        KlyEntity e = *ep;
        KlyDirector *d = kly_get_mut(s->ecs, e, KlyDirector);
        const KlyTimeline *tl = kly_timeline_get(s, d->timeline);
        if (!tl || d->released) continue;
        Eval ev = { s, e, d, kly_entity_guid(s->ecs, e), d->playing };
        float dur = tl->duration;
        if (!d->evaluated) {
            /* started, scrubbed or loaded: its sounds restart at the new offsets */
            for (uint32_t i = 0; i < s->playing.len; i++)
                if (s->playing.data[i].cue.director == e) {
                    KlyTimelineAudioCue stop = s->playing.data[i].cue;
                    stop.stop = true;
                    kly_vec_push(&s->cues, stop);
                    kly_vec_swap_remove(&s->playing, i);
                    i--;
                }
        }
        if (d->playing) {
            float sp = isfinite(d->speed) ? d->speed : 0.0f;
            float t0 = isfinite(d->time) ? d->time : 0.0f, t1 = t0 + dt * sp;
            bool inc = !d->evaluated;
            if (d->wrap == KLY_WRAP_LOOP && dur > 0) {
                if (t1 > dur) {
                    fire_signals(&ev, tl, t0, dur, inc, false, 0, &s->events);
                    float rest = fmodf(t1 - dur, dur);
                    fire_signals(&ev, tl, 0, rest, true, false, 0, &s->events);
                    t1 = rest;
                    d->loops++;
                } else if (t1 < 0) {
                    fire_signals(&ev, tl, t0, 0, inc, false, 0, &s->events);
                    float rest = dur - fmodf(-t1, dur);
                    fire_signals(&ev, tl, dur, rest, true, false, 0, &s->events);
                    t1 = rest;
                    d->loops++;
                } else {
                    fire_signals(&ev, tl, t0, t1, inc, false, 0, &s->events);
                }
            } else {
                float c1 = t1 > dur ? dur : t1 < 0 ? 0 : t1;
                fire_signals(&ev, tl, t0, c1, inc, false, 0, &s->events);
                bool at_end = sp > 0 ? t1 >= dur : sp < 0 ? t1 <= 0 : false;
                t1 = c1;
                if (at_end) {
                    d->finished = true;
                    if (d->wrap == KLY_WRAP_NONE) {
                        d->playing = false;
                        d->released = true;
                        d->time = t1;
                        release(s, e, d, tl);
                        continue;
                    }
                }
            }
            d->time = t1;
            d->evaluated = true;
        }
        eval_timeline(&ev, tl, d->time, 0);
    }
    audio_sweep(s);
    kly_ecs_defer_end(s->ecs);
}

const KlyTimelineEvent *kly_timeline_events(const KlyTimelineSystem *s, uint32_t *count) {
    *count = s->events.len;
    return s->events.data;
}

const KlyTimelineAudioCue *kly_timeline_audio_cues(const KlyTimelineSystem *s, uint32_t *count) {
    *count = s->cues.len;
    return s->cues.data;
}

/* ---- control ---- */

bool kly_director_play(KlyTimelineSystem *s, KlyEntity e) {
    KlyDirector *d = kly_get_mut(s->ecs, e, KlyDirector);
    if (!d) return false;
    if (d->finished && d->wrap != KLY_WRAP_LOOP) {
        d->time = d->speed < 0 ? kly_timeline_get(s, d->timeline) ? kly_timeline_get(s, d->timeline)->duration : 0 : 0;
        d->evaluated = false;
    }
    d->finished = false;
    d->released = false;
    d->playing = true;
    return true;
}

bool kly_director_pause(KlyTimelineSystem *s, KlyEntity e) {
    KlyDirector *d = kly_get_mut(s->ecs, e, KlyDirector);
    if (!d) return false;
    d->playing = false;
    return true;
}

bool kly_director_stop(KlyTimelineSystem *s, KlyEntity e) {
    KlyDirector *d = kly_get_mut(s->ecs, e, KlyDirector);
    if (!d) return false;
    bool was = !d->released;
    d->playing = false;
    d->time = 0;
    d->finished = false;
    d->evaluated = false;
    d->released = true;
    kly_ecs_defer_begin(s->ecs);
    if (was) release(s, e, d, kly_timeline_get(s, d->timeline));
    kly_ecs_defer_end(s->ecs);
    return true;
}

bool kly_director_scrub(KlyTimelineSystem *s, KlyEntity e, float time) {
    KlyDirector *d = kly_get_mut(s->ecs, e, KlyDirector);
    const KlyTimeline *tl = d ? kly_timeline_get(s, d->timeline) : NULL;
    if (!tl || !isfinite(time)) return false;
    d->time = time < 0 ? 0 : time > tl->duration ? tl->duration : time;
    d->evaluated = false;
    d->released = false;
    d->finished = false;
    return true;
}

bool kly_director_evaluate(KlyTimelineSystem *s, KlyEntity e) {
    const KlyDirector *d = kly_get(s->ecs, e, KlyDirector);
    const KlyTimeline *tl = d ? kly_timeline_get(s, d->timeline) : NULL;
    if (!tl) return false;
    Eval ev = { s, e, d, kly_entity_guid(s->ecs, e), false };
    kly_ecs_defer_begin(s->ecs);
    eval_timeline(&ev, tl, d->time, 0);
    kly_ecs_defer_end(s->ecs);
    return true;
}

bool kly_director_skip(KlyTimelineSystem *s, KlyEntity e) {
    KlyDirector *d = kly_get_mut(s->ecs, e, KlyDirector);
    const KlyTimeline *tl = d ? kly_timeline_get(s, d->timeline) : NULL;
    if (!tl) return false;
    take_restored(s);
    Eval ev = { s, e, d, kly_entity_guid(s->ecs, e), false };
    fire_signals(&ev, tl, d->time, tl->duration, !d->evaluated, true, 0, &s->pending);
    d->evaluated = true;
    if (d->wrap == KLY_WRAP_LOOP) {
        d->time = 0;
        d->loops++;
        d->evaluated = false;
        return true;
    }
    d->time = tl->duration;
    d->finished = true;
    if (d->wrap == KLY_WRAP_NONE) {
        d->playing = false;
        kly_ecs_defer_begin(s->ecs);
        if (!d->released) release(s, e, d, tl);
        kly_ecs_defer_end(s->ecs);
        d->released = true;
    }
    return true;
}

/* ---- saves ----
 * Director state is in KlyDirector (saved with its entity). Outside it: the
 * retroactive signals a skip fired for the next tick (kly_director_skip
 * between ticks) and, for presentation, the sounds playing (a load stops
 * them; the next tick cues them again at their offsets). */

static void take_restored(KlyTimelineSystem *s) {
    if (!s->restore.len) return;
    EventVec later = s->pending;
    memset(&s->pending, 0, sizeof s->pending);
    kly_vec_foreach(const SavedEvent, se, &s->restore) {
        KlyTimelineEvent ev = se->ev;
        ev.director = kly_entity_by_guid(s->ecs, se->director);
        if (ev.director) kly_vec_push(&s->pending, ev);
    }
    kly_vec_clear(&s->restore);
    kly_vec_foreach(const KlyTimelineEvent, e, &later) kly_vec_push(&s->pending, *e);
    kly_vec_free(&later);
}

/* The library's signal of a timeline (nested ones are timelines of their
 * own) with this name and time, else NULL. */
static const KlyTimelineSignal *find_signal(const KlyTimelineSystem *s, uint64_t timeline, KlyStr name, float time) {
    const KlyTimeline *tl = kly_timeline_get(s, timeline);
    if (!tl) return NULL;
    kly_vec_foreach(const KlyTimelineTrack, tr, &tl->tracks) {
        if (tr->type != KLY_TRACK_SIGNAL) continue;
        kly_vec_foreach(const KlyTimelineSignal, sg, &tr->signals) if (sg->time == time && sg->name &&
                                                                        strlen(sg->name) == name.len &&
                                                                        memcmp(sg->name, name.ptr, name.len) == 0) return sg;
    }
    return NULL;
}

static void timeline_chunk_write(void *user, KlyBinWriter *w) {
    KlyTimelineSystem *s = user;
    take_restored(s);
    uint32_t n = 0;
    kly_vec_foreach(const KlyTimelineEvent, e, &s->pending) n += kly_entity_guid(s->ecs, e->director) != 0;
    kly_bin_varu(w, TIMELINE_SAVE_VERSION);
    kly_bin_varu(w, n);
    kly_vec_foreach(const KlyTimelineEvent, e, &s->pending) {
        uint64_t g = kly_entity_guid(s->ecs, e->director);
        if (!g) continue;
        kly_bin_u64(w, g);
        kly_bin_u64(w, e->timeline);
        kly_bin_str(w, e->name ? e->name : "");
        kly_bin_f32(w, e->time);
    }
}

/* Parses the payload; with s, the signals found in the library go into
 * out (others are dropped with a warning). */
static bool timeline_parse(KlyTimelineSystem *s, KlyBinReader *r, SavedEventVec *out, KlyStrBuf *warnings) {
    if (kly_bin_read_varu(r) != TIMELINE_SAVE_VERSION) return false;
    uint64_t n = kly_bin_read_varu(r);
    if (r->failed || n > kly_bin_remaining(r)) return false;
    for (uint64_t i = 0; i < n && !r->failed; i++) {
        uint64_t dir = kly_bin_read_u64(r), tl = kly_bin_read_u64(r);
        KlyStr name = kly_bin_read_str(r);
        float time = kly_bin_read_f32(r);
        if (r->failed || !s) continue;
        const KlyTimelineSignal *sg = find_signal(s, tl, name, time);
        if (!sg) {
            if (warnings)
                kly_sb_appendf(warnings, "timeline %016llx: skipped signal \"%.*s\" is gone; dropped\n", (unsigned long long)tl,
                               (int)name.len, name.ptr);
            continue;
        }
        kly_vec_push(out, ((SavedEvent){ dir, { KLY_ENTITY_NULL, tl, sg->name, sg->payload, sg->value, sg->time } }));
    }
    return !r->failed && r->p == r->end;
}

static bool timeline_chunk_validate(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KLY_UNUSED(user);
    bool ok = timeline_parse(NULL, r, NULL, NULL);
    if (!ok) kly_sb_append_c(warnings, "timeline chunk is corrupt\n");
    return ok;
}

/* A load replaces the pending signals and stops the running game's sounds. */
static void timeline_chunk_clear(void *user) {
    KlyTimelineSystem *s = user;
    kly_vec_clear(&s->pending);
    kly_vec_clear(&s->restore);
    kly_vec_foreach(const Playing, p, &s->playing) {
        KlyTimelineAudioCue stop = p->cue;
        stop.stop = true;
        kly_vec_push(&s->stops, stop);
    }
    kly_vec_clear(&s->playing);
}

static bool timeline_chunk_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KlyTimelineSystem *s = user;
    SavedEventVec evs = { 0 };
    if (!timeline_parse(s, r, &evs, warnings)) {
        kly_sb_append_c(warnings, "timeline chunk is corrupt\n");
        kly_vec_free(&evs);
        return false;
    }
    timeline_chunk_clear(s);
    kly_vec_free(&s->restore);
    s->restore = evs;
    return true;
}

bool kly_timeline_attach_save(KlyTimelineSystem *s, KlySave *save) {
    if (s->save) kly_save_unregister_chunk(s->save, KLY_SAVE_CHUNK_TIMELINE);
    s->save = save;
    if (!save) return true;
    return kly_save_register_chunk(save, &(KlySaveChunkDesc){ .id = KLY_SAVE_CHUNK_TIMELINE, .name = "timelines",
                                                               .write = timeline_chunk_write, .read = timeline_chunk_read,
                                                               .clear = timeline_chunk_clear, .user = s,
                                                               .validate = timeline_chunk_validate });
}

bool kly_director_bind(KlyEcs *ecs, KlyEntity director, const char *role, uint64_t guid) {
    KlyDirector *d = kly_get_mut(ecs, director, KlyDirector);
    if (!d || !role) return false;
    kly_vec_foreach(KlyTimelineBinding, b, &d->bindings) if (b->role && strcmp(b->role, role) == 0) {
        b->guid = guid;
        return true;
    }
    kly_vec_push(&d->bindings, ((KlyTimelineBinding){ kly_strdup(role), guid }));
    return true;
}
