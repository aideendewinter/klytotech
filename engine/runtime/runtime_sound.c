/* Sounds from game code (kly/sound.h): the script calls, the Sound Emitter
 * component, their save chunk and their presentation through the mixer.
 *
 * Simulation side (deterministic, in the digest's "#sound" cell):
 *   events   what the current tick asked for, in order: script calls as
 *            they run, then the emitters by entity GUID and the loops whose
 *            entity went away (rt_sound_tick_end); cleared when the next
 *            tick begins
 *   loops    the looping sounds playing, by handle (saved: chunk SNDS)
 *   buses    the five bus volumes (saved)
 * Handles count the sounds started in a tick, so they need no state of
 * their own: (tick + 1) << 20 | n.
 *
 * Presentation side (rt_sound_present, after each tick, only with a mixer):
 * the tick's events start, stop and change voices; looping emitters are
 * derived from their components (a voice for each that plays, started at
 * its offset in the clip), so a load or a zone streaming back in brings
 * them back without events; a load also restarts the script loops at
 * their offsets. Positions follow entities every tick, relative to the
 * main view's camera. Nothing here is read back by the simulation. */
#include "runtime_internal.h"

#include "kly/save.h"

KLY_COMPONENT_IMPL(KlySoundEmitter, KLY_SOUND_EMITTER_FIELDS)

#define SND_CHUNK KLY_SAVE_FOURCC('S', 'N', 'D', 'S')
#define SND_CHUNK_VERSION 1u
#define SEQ_BITS 20u
#define SEQ_MAX ((1u << SEQ_BITS) - 1u)

static const char *const bus_names[KLY_SOUND_BUS_COUNT] = { "effects", "music", "ambience", "voice", "interface" };

typedef struct SndVoice {
    KlySound sound;          /* script sounds (0 for emitters) */
    uint64_t emitter;        /* emitter entity GUID (0 for script sounds) */
    bool emitter_loop;       /* derived from the component every tick */
    KlyVoice voice;
    uint32_t place;
    uint64_t follow;         /* ON_ENTITY / emitter: entity GUID */
    const KlyWorld *world;   /* AT_POINT */
    KlyDVec3 point;
    float max_distance;
    bool seen;
} SndVoice;

typedef struct EmitterRef {
    uint64_t guid;
    KlyEntity e;
} EmitterRef;

struct RtSounds {
    KlyVec(KlySoundEvent) events;
    KlyVec(KlySoundEvent) loops;   /* sorted by sound */
    float bus[KLY_SOUND_BUS_COUNT];
    uint64_t seq_tick;
    uint32_t seq;
    KlyQuery *q_emitters;
    KlyVec(EmitterRef) s_emitters;
    /* presentation */
    bool buses_made, reset;
    KlyAudioBus mix_bus[KLY_SOUND_BUS_COUNT];
    float mix_volume[KLY_SOUND_BUS_COUNT];
    KlyVec(SndVoice) voices;
    bool have_listener;
    const KlyWorld *listener_world;
    KlyDVec3 listener;
};

void kly_sound_register_components(KlyEcs *ecs) {
    if (!kly_component_lookup(ecs, "KlySoundEmitter")) kly_register(ecs, KlySoundEmitter);
}

static RtSounds *snd(const KlyRuntime *rt) { return rt->sounds; }

/* ---- simulation ---- */

static int loop_find(const RtSounds *s, KlySound h) {
    uint32_t lo = 0, hi = s->loops.len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (s->loops.data[mid].sound < h) lo = mid + 1;
        else hi = mid;
    }
    return lo < s->loops.len && s->loops.data[lo].sound == h ? (int)lo : -1;
}

static void loop_insert(RtSounds *s, const KlySoundEvent *ev) {
    uint32_t at = s->loops.len;
    while (at > 0 && s->loops.data[at - 1].sound > ev->sound) at--;
    kly_vec_push(&s->loops, *ev);
    memmove(&s->loops.data[at + 1], &s->loops.data[at], (s->loops.len - 1 - at) * sizeof *ev);
    s->loops.data[at] = *ev;
}

static void loop_remove(RtSounds *s, uint32_t i) {
    memmove(&s->loops.data[i], &s->loops.data[i + 1], (s->loops.len - 1 - i) * sizeof s->loops.data[0]);
    s->loops.len--;
}

static float clamp_volume(float v) { return v > 0 && v == v ? KLY_MIN(v, 16.0f) : 0.0f; }
static float clamp_pitch(float p) { return p > 0 && p == p ? KLY_CLAMP(p, 0.01f, 16.0f) : 1.0f; }

KlySound kly_runtime_sound_play(KlyRuntime *rt, KlyEntity from, const KlySoundDesc *d) {
    RtSounds *s = snd(rt);
    if (!s || !d || !d->asset) return 0;
    KlySoundEvent ev = { .type = KLY_SOUND_EVENT_PLAY, .asset = d->asset,
                         .bus = d->bus < KLY_SOUND_BUS_COUNT ? d->bus : KLY_SOUND_EFFECTS,
                         .volume = clamp_volume(d->volume), .pitch = clamp_pitch(d->pitch), .loop = d->loop,
                         .place = d->place <= KLY_SOUND_AT_POINT ? d->place : KLY_SOUND_2D,
                         .min_distance = d->min_distance > 0 ? d->min_distance : 1.0f,
                         .max_distance = d->max_distance > 0 ? d->max_distance : 100.0f, .start_tick = rt->tick };
    if (ev.max_distance < ev.min_distance) ev.max_distance = ev.min_distance;
    if (ev.place == KLY_SOUND_ON_ENTITY) {
        ev.entity = d->entity && kly_entity_alive(rt->ecs, d->entity) ? kly_entity_guid(rt->ecs, d->entity) : 0;
        if (!ev.entity) return 0;
    } else if (ev.place == KLY_SOUND_AT_POINT) {
        /* the point is in from's zone: from's world position plus the
         * offset from it (exact in doubles, the same in every run) */
        KlyWorld *w;
        KlyGlobalPos g;
        const KlyTransform *tr = from ? kly_get(rt->ecs, from, KlyTransform) : NULL;
        if (!tr || !kly_runtime_entity_global(rt, from, &w, &g)) return 0;
        KlyDVec3 at = kly_world_pos_to_d(w, g);
        ev.world = w;
        ev.point = kly_dv3(at.x + ((double)d->point.x - (double)tr->pos.x), at.y + ((double)d->point.y - (double)tr->pos.y),
                           at.z + ((double)d->point.z - (double)tr->pos.z));
    }
    if (s->seq_tick != rt->tick) s->seq_tick = rt->tick, s->seq = 0;
    if (s->seq >= SEQ_MAX) {
        kly_log_warn("runtime: more than %u sounds started in tick %llu; the rest are dropped", SEQ_MAX,
                     (unsigned long long)rt->tick);
        return 0;
    }
    ev.sound = ((rt->tick + 1) << SEQ_BITS) | ++s->seq;
    kly_vec_push(&s->events, ev);
    if (ev.loop) loop_insert(s, &ev);
    return ev.sound;
}

static bool sound_set(KlyRuntime *rt, KlySound h, uint32_t type, float value) {
    RtSounds *s = snd(rt);
    if (!s || !h || (h >> SEQ_BITS) > rt->tick + 1) return false;
    int li = loop_find(s, h);
    KlySoundEvent ev = { .type = type, .sound = h };
    if (li >= 0) {
        KlySoundEvent *l = &s->loops.data[li];
        ev.asset = l->asset, ev.bus = l->bus, ev.loop = true;
        if (type == KLY_SOUND_EVENT_VOLUME) l->volume = clamp_volume(value);
        if (type == KLY_SOUND_EVENT_PITCH) l->pitch = clamp_pitch(value);
        ev.volume = l->volume, ev.pitch = l->pitch;
        if (type == KLY_SOUND_EVENT_STOP) loop_remove(s, (uint32_t)li);
    } else {
        /* a one-shot (or a loop already stopped: the mixer ignores it) */
        if (type == KLY_SOUND_EVENT_VOLUME) ev.volume = clamp_volume(value);
        if (type == KLY_SOUND_EVENT_PITCH) ev.pitch = clamp_pitch(value);
    }
    kly_vec_push(&s->events, ev);
    return true;
}

bool kly_runtime_sound_stop(KlyRuntime *rt, KlySound h) { return sound_set(rt, h, KLY_SOUND_EVENT_STOP, 0); }
bool kly_runtime_sound_set_volume(KlyRuntime *rt, KlySound h, float v) { return sound_set(rt, h, KLY_SOUND_EVENT_VOLUME, v); }
bool kly_runtime_sound_set_pitch(KlyRuntime *rt, KlySound h, float p) { return sound_set(rt, h, KLY_SOUND_EVENT_PITCH, p); }
bool kly_runtime_sound_looping(const KlyRuntime *rt, KlySound h) { return snd(rt) && h && loop_find(snd(rt), h) >= 0; }

void kly_runtime_sound_set_bus_volume(KlyRuntime *rt, uint32_t bus, float volume) {
    RtSounds *s = snd(rt);
    if (!s || bus >= KLY_SOUND_BUS_COUNT) return;
    volume = clamp_volume(volume);
    if (s->bus[bus] == volume) return;
    s->bus[bus] = volume;
    kly_vec_push(&s->events, ((KlySoundEvent){ .type = KLY_SOUND_EVENT_BUS, .bus = bus, .volume = volume }));
}

float kly_runtime_sound_bus_volume(const KlyRuntime *rt, uint32_t bus) {
    return snd(rt) && bus < KLY_SOUND_BUS_COUNT ? snd(rt)->bus[bus] : 0.0f;
}

const KlySoundEvent *kly_runtime_sound_events(const KlyRuntime *rt, uint32_t *count) {
    RtSounds *s = snd(rt);
    *count = s ? s->events.len : 0;
    return s ? s->events.data : NULL;
}

const KlySoundEvent *kly_runtime_sound_loops(const KlyRuntime *rt, uint32_t *count) {
    RtSounds *s = snd(rt);
    *count = s ? s->loops.len : 0;
    return s ? s->loops.data : NULL;
}

static uint64_t f32_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static uint64_t f64_bits(double f) {
    uint64_t u;
    memcpy(&u, &f, 8);
    return u;
}

static uint64_t event_hash(uint64_t h, const KlySoundEvent *e) {
    h = kly_hash_combine(h, e->type);
    h = kly_hash_combine(h, e->sound);
    h = kly_hash_combine(h, e->asset);
    h = kly_hash_combine(h, e->bus);
    h = kly_hash_combine(h, f32_bits(e->volume));
    h = kly_hash_combine(h, f32_bits(e->pitch));
    h = kly_hash_combine(h, e->loop);
    h = kly_hash_combine(h, e->place);
    h = kly_hash_combine(h, e->entity);
    h = kly_hash_combine(h, e->world ? kly_hash_cstr(kly_world_key(e->world)) : 0);
    h = kly_hash_combine(h, f64_bits(e->point.x));
    h = kly_hash_combine(h, f64_bits(e->point.y));
    h = kly_hash_combine(h, f64_bits(e->point.z));
    h = kly_hash_combine(h, f32_bits(e->min_distance));
    h = kly_hash_combine(h, f32_bits(e->max_distance));
    h = kly_hash_combine(h, e->start_tick);
    return kly_hash_combine(h, e->emitter);
}

static bool sound_state_default(const RtSounds *s) {
    if (s->loops.len || s->events.len) return false;
    for (uint32_t i = 0; i < KLY_SOUND_BUS_COUNT; i++)
        if (s->bus[i] != 1.0f) return false;
    return true;
}

uint64_t kly_runtime_sound_hash(const KlyRuntime *rt) {
    RtSounds *s = snd(rt);
    if (!s) return 0;
    uint64_t h = 0x736f756e64;
    for (uint32_t i = 0; i < KLY_SOUND_BUS_COUNT; i++) h = kly_hash_combine(h, f32_bits(s->bus[i]));
    h = kly_hash_combine(h, s->loops.len);
    kly_vec_foreach(const KlySoundEvent, e, &s->loops) h = event_hash(h, e);
    h = kly_hash_combine(h, s->events.len);
    kly_vec_foreach(const KlySoundEvent, e, &s->events) h = event_hash(h, e);
    return h;
}

bool rt_sound_digest(const KlyRuntime *rt, uint64_t *hash) {
    RtSounds *s = snd(rt);
    if (!s || sound_state_default(s)) return false;
    *hash = kly_runtime_sound_hash(rt);
    return true;
}

void rt_sound_tick_begin(KlyRuntime *rt) {
    RtSounds *s = snd(rt);
    if (s) kly_vec_clear(&s->events);
}

static int emitter_cmp(const void *a, const void *b) {
    const EmitterRef *x = a, *y = b;
    return x->guid < y->guid ? -1 : x->guid > y->guid;
}

/* End of the tick (before the tick counter moves on): the emitters, by
 * GUID, then the loops whose entity is gone. */
void rt_sound_tick_end(KlyRuntime *rt) {
    RtSounds *s = snd(rt);
    if (!s) return;
    kly_vec_clear(&s->s_emitters);
    for (KlyIter it = kly_query_iter(rt->ecs, s->q_emitters); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; ++i)
            kly_vec_push(&s->s_emitters, ((EmitterRef){ kly_entity_guid(rt->ecs, it.entities[i]), it.entities[i] }));
    if (s->s_emitters.len > 1) qsort(s->s_emitters.data, s->s_emitters.len, sizeof(EmitterRef), emitter_cmp);
    kly_vec_foreach(EmitterRef, r, &s->s_emitters) {
        KlySoundEmitter *em = kly_get_mut(rt->ecs, r->e, KlySoundEmitter);
        if (!em) continue;
        if (em->owner != r->guid) {
            /* first sight of this entity (a copy carries its original's
             * state: it starts afresh) */
            em->owner = r->guid;
            em->started = 0;
            em->playing = em->autoplay;
        }
        if (em->playing && !em->started && em->sound) {
            KlySoundEvent ev = { .type = KLY_SOUND_EVENT_PLAY, .asset = em->sound,
                                 .bus = em->bus < KLY_SOUND_BUS_COUNT ? em->bus : KLY_SOUND_EFFECTS,
                                 .volume = clamp_volume(em->volume), .pitch = clamp_pitch(em->pitch), .loop = em->loop,
                                 .place = em->spatial ? KLY_SOUND_ON_ENTITY : KLY_SOUND_2D,
                                 .entity = em->spatial ? r->guid : 0,
                                 .min_distance = em->min_distance > 0 ? em->min_distance : 1.0f,
                                 .max_distance = em->max_distance > 0 ? em->max_distance : 100.0f,
                                 .start_tick = rt->tick, .emitter = r->guid };
            if (ev.max_distance < ev.min_distance) ev.max_distance = ev.min_distance;
            kly_vec_push(&s->events, ev);
            if (em->loop) em->started = rt->tick + 1;
            else em->playing = false; /* a one-shot: played; set it again to play again */
        } else if (em->playing && !em->sound) {
            em->playing = false; /* nothing to play */
        } else if (!em->playing && em->started) {
            em->started = 0;
            kly_vec_push(&s->events, ((KlySoundEvent){ .type = KLY_SOUND_EVENT_STOP, .loop = true, .emitter = r->guid }));
        }
    }
    for (uint32_t i = 0; i < s->loops.len;) {
        const KlySoundEvent *l = &s->loops.data[i];
        if (l->place == KLY_SOUND_ON_ENTITY && !kly_entity_by_guid(rt->ecs, l->entity)) {
            kly_vec_push(&s->events, ((KlySoundEvent){ .type = KLY_SOUND_EVENT_STOP, .sound = l->sound, .asset = l->asset,
                                                       .bus = l->bus, .loop = true }));
            loop_remove(s, i);
            continue;
        }
        i++;
    }
}

/* ---- save chunk ---- */

static void chunk_write(void *user, KlyBinWriter *w) {
    RtSounds *s = snd(user);
    kly_bin_varu(w, SND_CHUNK_VERSION);
    kly_bin_varu(w, KLY_SOUND_BUS_COUNT);
    for (uint32_t i = 0; i < KLY_SOUND_BUS_COUNT; i++) kly_bin_f32(w, s->bus[i]);
    kly_bin_varu(w, s->loops.len);
    kly_vec_foreach(const KlySoundEvent, l, &s->loops) {
        kly_bin_u64(w, l->sound);
        kly_bin_u64(w, l->asset);
        kly_bin_varu(w, l->bus);
        kly_bin_f32(w, l->volume);
        kly_bin_f32(w, l->pitch);
        kly_bin_varu(w, l->place);
        kly_bin_u64(w, l->entity);
        kly_bin_str(w, l->world ? kly_world_key(l->world) : "");
        kly_bin_f64(w, l->point.x);
        kly_bin_f64(w, l->point.y);
        kly_bin_f64(w, l->point.z);
        kly_bin_f32(w, l->min_distance);
        kly_bin_f32(w, l->max_distance);
        kly_bin_u64(w, l->start_tick);
    }
}

/* Reads into s (NULL: checks only). */
static bool chunk_parse(KlyRuntime *rt, RtSounds *s, KlyBinReader *r, KlyStrBuf *warnings) {
    uint64_t version = kly_bin_read_varu(r);
    if (version < 1 || version > SND_CHUNK_VERSION) {
        kly_sb_appendf(warnings, "sound chunk version %llu is not supported\n", (unsigned long long)version);
        return false;
    }
    uint64_t nbus = kly_bin_read_varu(r);
    for (uint64_t i = 0; i < nbus && !r->failed; i++) {
        float v = kly_bin_read_f32(r);
        if (s && i < KLY_SOUND_BUS_COUNT) s->bus[i] = clamp_volume(v);
    }
    uint64_t n = kly_bin_read_varu(r);
    if (s) kly_vec_clear(&s->loops);
    for (uint64_t i = 0; i < n && !r->failed; i++) {
        KlySoundEvent l = { .type = KLY_SOUND_EVENT_PLAY, .loop = true };
        l.sound = kly_bin_read_u64(r);
        l.asset = kly_bin_read_u64(r);
        l.bus = (uint32_t)kly_bin_read_varu(r);
        l.volume = clamp_volume(kly_bin_read_f32(r));
        l.pitch = clamp_pitch(kly_bin_read_f32(r));
        l.place = (uint32_t)kly_bin_read_varu(r);
        l.entity = kly_bin_read_u64(r);
        KlyStr wk = kly_bin_read_str(r);
        l.point.x = kly_bin_read_f64(r);
        l.point.y = kly_bin_read_f64(r);
        l.point.z = kly_bin_read_f64(r);
        l.min_distance = kly_bin_read_f32(r);
        l.max_distance = kly_bin_read_f32(r);
        l.start_tick = kly_bin_read_u64(r);
        if (r->failed || !s) continue;
        if (l.bus >= KLY_SOUND_BUS_COUNT) l.bus = KLY_SOUND_EFFECTS;
        if (l.place > KLY_SOUND_AT_POINT) l.place = KLY_SOUND_2D;
        if (wk.len) {
            char key[KLY_WORLD_KEY_MAX + 1] = { 0 };
            memcpy(key, wk.ptr, KLY_MIN(wk.len, (size_t)KLY_WORLD_KEY_MAX));
            l.world = kly_project_world(rt->project, key);
        }
        if (l.sound) loop_insert(s, &l);
    }
    if (r->failed) {
        kly_sb_appendf(warnings, "sound chunk is truncated\n");
        return false;
    }
    return true;
}

static bool chunk_validate(void *user, KlyBinReader *r, KlyStrBuf *warnings) { return chunk_parse(user, NULL, r, warnings); }

static bool chunk_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KlyRuntime *rt = user;
    RtSounds *s = snd(rt);
    bool ok = chunk_parse(rt, s, r, warnings);
    kly_vec_clear(&s->events);
    s->reset = true;
    return ok;
}

static void chunk_clear(void *user) {
    RtSounds *s = snd(user);
    for (uint32_t i = 0; i < KLY_SOUND_BUS_COUNT; i++) s->bus[i] = 1.0f;
    kly_vec_clear(&s->loops);
    kly_vec_clear(&s->events);
    s->reset = true;
}

/* ---- lifetime ---- */

void rt_sound_init(KlyRuntime *rt) {
    RtSounds *s = KLY_NEW(RtSounds);
    rt->sounds = s;
    for (uint32_t i = 0; i < KLY_SOUND_BUS_COUNT; i++) s->bus[i] = 1.0f;
    kly_sound_register_components(rt->ecs);
    s->q_emitters = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlySoundEmitter), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    kly_save_register_chunk(rt->save, &(KlySaveChunkDesc){ .id = SND_CHUNK, .name = "sound", .write = chunk_write,
                                                           .read = chunk_read, .clear = chunk_clear,
                                                           .validate = chunk_validate, .user = rt });
}

static void stop_all(KlyRuntime *rt, RtSounds *s) {
    if (rt->audio) kly_vec_foreach(SndVoice, v, &s->voices) kly_audio_voice_stop(rt->audio, v->voice);
    kly_vec_clear(&s->voices);
}

void rt_sound_fini(KlyRuntime *rt) {
    RtSounds *s = snd(rt);
    if (!s) return;
    stop_all(rt, s);
    kly_vec_free(&s->voices);
    kly_vec_free(&s->events);
    kly_vec_free(&s->loops);
    kly_vec_free(&s->s_emitters);
    if (s->q_emitters && rt->ecs) kly_query_free(rt->ecs, s->q_emitters);
    kly_free(s);
    rt->sounds = NULL;
}

/* After a load: the loaded game's sounds replace what played. */
void rt_sound_after_load(KlyRuntime *rt) {
    RtSounds *s = snd(rt);
    if (!s) return;
    kly_vec_clear(&s->events);
    s->reset = true;
}

/* ---- presentation ---- */

static void listener_update(KlyRuntime *rt, RtSounds *s) {
    KlyRuntimeFrameView cam;
    s->have_listener = rt_view_camera(rt, 0, 1920, 1080, false, &cam) && cam.world;
    if (!s->have_listener) return;
    s->listener_world = cam.world;
    s->listener = kly_world_pos_to_d(cam.world, cam.camera);
    kly_audio_set_listener(rt->audio, &(KlyAudioListener){ kly_v3(0, 0, 0), kly_quat_rotate(cam.rot, kly_v3(0, 0, -1)),
                                                           kly_quat_rotate(cam.rot, kly_v3(0, 1, 0)) });
}

/* Where a voice is, relative to the listener; false: nowhere it can be
 * heard (another world, no listener, its entity gone). */
static bool voice_rel(KlyRuntime *rt, RtSounds *s, uint32_t place, uint64_t follow, const KlyWorld *world, KlyDVec3 point,
                      KlyVec3 *out) {
    if (!s->have_listener) return false;
    KlyDVec3 at;
    if (place == KLY_SOUND_ON_ENTITY) {
        KlyEntity e = kly_entity_by_guid(rt->ecs, follow);
        KlyWorld *w;
        KlyGlobalPos g;
        if (!e || !kly_runtime_entity_global(rt, e, &w, &g)) return false;
        world = w;
        at = kly_world_pos_to_d(w, g);
    } else {
        at = point;
    }
    if (world != s->listener_world) return false;
    KlyDVec3 d = kly_dv3_sub(at, s->listener);
    *out = kly_v3((float)d.x, (float)d.y, (float)d.z);
    return true;
}

static void place_voice(KlyRuntime *rt, RtSounds *s, SndVoice *v) {
    if (v->place == KLY_SOUND_2D) return;
    KlyVec3 rel;
    /* out of hearing: far beyond its attenuation */
    if (!voice_rel(rt, s, v->place, v->follow, v->world, v->point, &rel)) rel = kly_v3(0, 0, v->max_distance * 8.0f + 1000.0f);
    kly_audio_voice_set_position(rt->audio, v->voice, rel, kly_v3(0, 0, 0));
}

static KlyVoice start_voice(KlyRuntime *rt, RtSounds *s, const KlySoundEvent *e, double start_seconds, SndVoice *out) {
    KlyAudioClip clip = rt_cine_clip(rt, e->asset);
    if (!clip) return 0;
    if (!s->buses_made) {
        for (uint32_t i = 0; i < KLY_SOUND_BUS_COUNT; i++) {
            s->mix_bus[i] = kly_audio_bus_find(rt->audio, bus_names[i]);
            if (s->mix_bus[i] == KLY_AUDIO_BUS_NONE) s->mix_bus[i] = kly_audio_bus_create(rt->audio, bus_names[i], KLY_AUDIO_MASTER);
            s->mix_volume[i] = -1;
        }
        s->buses_made = true;
    }
    *out = (SndVoice){ .sound = e->sound, .emitter = e->emitter, .place = e->place, .follow = e->entity,
                       .world = e->world, .point = e->point, .max_distance = e->max_distance };
    KlyVec3 rel = kly_v3(0, 0, 0);
    bool spatial = e->place != KLY_SOUND_2D;
    if (spatial && !voice_rel(rt, s, e->place, e->entity, e->world, e->point, &rel))
        rel = kly_v3(0, 0, e->max_distance * 8.0f + 1000.0f);
    KlyAudioBus bus = s->mix_bus[e->bus < KLY_SOUND_BUS_COUNT ? e->bus : 0];
    out->voice = kly_audio_play(rt->audio, &(KlyAudioPlayDesc){
        .clip = clip, .bus = bus == KLY_AUDIO_BUS_NONE ? KLY_AUDIO_MASTER : bus,
        .volume = e->volume > 0 ? e->volume : 1e-6f, /* 0 means 1 to the mixer */
        .pitch = e->pitch, .loop = e->loop, .spatial = spatial, .position = rel,
        .min_distance = e->min_distance, .max_distance = e->max_distance, .start_seconds = start_seconds });
    return out->voice;
}

static SndVoice *voice_of(RtSounds *s, KlySound h, uint64_t emitter) {
    kly_vec_foreach(SndVoice, v, &s->voices) if (h ? v->sound == h : (v->emitter == emitter && v->emitter_loop)) return v;
    return NULL;
}

static void drop_voice(KlyRuntime *rt, RtSounds *s, SndVoice *v) {
    kly_audio_voice_stop(rt->audio, v->voice);
    *v = s->voices.data[s->voices.len - 1];
    s->voices.len--;
}

/* After each tick (and a load): the mixer catches up with the simulation. */
void rt_sound_present(KlyRuntime *rt) {
    RtSounds *s = snd(rt);
    if (!s || !rt->audio) return;
    listener_update(rt, s);
    double dt = 1.0 / rt->hz;
    if (s->reset) {
        s->reset = false;
        stop_all(rt, s);
        kly_vec_foreach(const KlySoundEvent, l, &s->loops) {
            SndVoice v;
            double at = rt->tick > l->start_tick ? (double)(rt->tick - l->start_tick) * dt : 0.0;
            if (start_voice(rt, s, l, at, &v)) kly_vec_push(&s->voices, v);
        }
    }
    kly_vec_foreach(const KlySoundEvent, e, &s->events) {
        SndVoice *v;
        switch (e->type) {
        case KLY_SOUND_EVENT_PLAY: {
            if (e->emitter && e->loop) break; /* looping emitters: from their components, below */
            SndVoice nv;
            if (start_voice(rt, s, e, 0.0, &nv)) kly_vec_push(&s->voices, nv);
            break;
        }
        case KLY_SOUND_EVENT_STOP:
            if ((v = voice_of(s, e->sound, e->emitter)) != NULL) drop_voice(rt, s, v);
            break;
        case KLY_SOUND_EVENT_VOLUME:
            if ((v = voice_of(s, e->sound, 0)) != NULL) kly_audio_voice_set_volume(rt->audio, v->voice, e->volume > 0 ? e->volume : 1e-6f);
            break;
        case KLY_SOUND_EVENT_PITCH:
            if ((v = voice_of(s, e->sound, 0)) != NULL) kly_audio_voice_set_pitch(rt->audio, v->voice, e->pitch);
            break;
        default:
            break;
        }
    }
    /* bus volumes */
    if (s->buses_made)
        for (uint32_t i = 0; i < KLY_SOUND_BUS_COUNT; i++)
            if (s->mix_bus[i] != KLY_AUDIO_BUS_NONE && s->mix_volume[i] != s->bus[i]) {
                kly_audio_bus_set_volume(rt->audio, s->mix_bus[i], s->bus[i]);
                s->mix_volume[i] = s->bus[i];
            }
    /* looping emitters: a voice for each that plays */
    kly_vec_foreach(SndVoice, v, &s->voices) v->seen = !v->emitter_loop;
    for (KlyIter it = kly_query_iter(rt->ecs, s->q_emitters); kly_query_next(&it);) {
        const KlySoundEmitter *em = kly_field(&it, KlySoundEmitter, 0);
        for (uint32_t i = 0; i < it.count; ++i) {
            if (!em[i].loop || !em[i].playing || !em[i].started || !em[i].sound) continue;
            uint64_t guid = kly_entity_guid(rt->ecs, it.entities[i]);
            SndVoice *v = voice_of(s, 0, guid);
            if (!v) {
                KlySoundEvent e = { .type = KLY_SOUND_EVENT_PLAY, .asset = em[i].sound, .bus = em[i].bus,
                                    .volume = clamp_volume(em[i].volume), .pitch = clamp_pitch(em[i].pitch), .loop = true,
                                    .place = em[i].spatial ? KLY_SOUND_ON_ENTITY : KLY_SOUND_2D, .entity = guid,
                                    .min_distance = em[i].min_distance > 0 ? em[i].min_distance : 1.0f,
                                    .max_distance = em[i].max_distance > 0 ? em[i].max_distance : 100.0f, .emitter = guid };
                if (e.max_distance < e.min_distance) e.max_distance = e.min_distance;
                uint64_t from = em[i].started - 1;
                SndVoice nv;
                if (!start_voice(rt, s, &e, rt->tick > from ? (double)(rt->tick - from) * dt : 0.0, &nv)) continue;
                nv.emitter_loop = true;
                kly_vec_push(&s->voices, nv);
                v = &s->voices.data[s->voices.len - 1];
            } else {
                kly_audio_voice_set_volume(rt->audio, v->voice, em[i].volume > 0 ? em[i].volume : 1e-6f);
                kly_audio_voice_set_pitch(rt->audio, v->voice, clamp_pitch(em[i].pitch));
            }
            v->seen = true;
        }
    }
    for (uint32_t i = 0; i < s->voices.len;) {
        SndVoice *v = &s->voices.data[i];
        /* emitters gone (destroyed, unloaded, stopped), one-shots done */
        if (!v->seen || !kly_audio_voice_active(rt->audio, v->voice)) {
            drop_voice(rt, s, v);
            continue;
        }
        place_voice(rt, s, v);
        i++;
    }
}

/* ---- the game API ---- */

static bool api_sound_set(KlyRuntime *rt, KlySound h, uint32_t what, float value) {
    switch (what) {
    case 0: return kly_runtime_sound_stop(rt, h);
    case 1: return kly_runtime_sound_set_volume(rt, h, value);
    case 2: return kly_runtime_sound_set_pitch(rt, h, value);
    case 3: return kly_runtime_sound_looping(rt, h);
    default: return false;
    }
}

static float api_sound_bus(KlyRuntime *rt, uint32_t bus, float volume) {
    if (volume >= 0) kly_runtime_sound_set_bus_volume(rt, bus, volume);
    return kly_runtime_sound_bus_volume(rt, bus);
}

void rt_sound_api_init(KlyGameApi *g) {
    g->sound_play = kly_runtime_sound_play;
    g->sound_set = api_sound_set;
    g->sound_bus = api_sound_bus;
}
