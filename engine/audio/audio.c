/* Klytotech audio — miniaudio engine wrapper.
 *
 * One ma_engine without a device (SDL owns the device; tests render
 * offline). Buses are ma_sound_groups, voices are ma_sounds over either an
 * ma_audio_buffer_ref (PCM played in place) or an ma_decoder (streamed,
 * decoded by the mixer as it reads). Voice slots live in a fixed array so
 * ma_sound objects never move while the mixer holds them.
 *
 * Spatialisation runs listener-relative: the engine's listener sits at the
 * origin with the game listener's orientation, and each voice's position is
 * (zone_offset - listener.position) + local, recomputed when either moves. */
#include "kly/audio.h"

#include "kly/assets.h"
#include "kly/log.h"
#include "kly/mem.h"

#include <miniaudio.h>

#include <math.h>

typedef struct Clip {
    uint16_t gen;
    bool used;
    bool encoded;
    const void *data;
    size_t size;
    uint32_t channels, sample_rate;
    uint64_t frames;
} Clip;

typedef struct Bus {
    const char *name;          /* interned */
    ma_sound_group *group;     /* NULL for the master (engine endpoint) */
    float volume;
} Bus;

typedef struct Voice {
    uint32_t gen;
    bool used;
    bool decoder;
    bool spatial;
    KlyAudioClip clip;
    int32_t priority;
    uint64_t seq;              /* start order, for stealing the oldest */
    KlyVec3 local, zone_offset;
    ma_sound sound;
    union {
        ma_audio_buffer_ref ref;
        ma_decoder dec;
    } src;
} Voice;

struct KlyAudio {
    ma_engine engine;
    uint32_t sample_rate, channels;
    KlyVec(Clip) clips;
    KlyVec(Bus) buses;
    Voice *voices;
    uint32_t max_voices;
    uint64_t seq;
    KlyAudioListener listener;
};

/* ---- engine ---- */

KlyAudio *kly_audio_create(const KlyAudioDesc *desc) {
    KlyAudioDesc d = desc ? *desc : (KlyAudioDesc){ 0 };
    KlyAudio *a = KLY_NEW(KlyAudio);
    a->sample_rate = d.sample_rate ? d.sample_rate : 48000;
    a->channels = d.channels ? d.channels : 2;
    a->max_voices = d.max_voices ? d.max_voices : 64;
    ma_engine_config cfg = ma_engine_config_init();
    cfg.noDevice = MA_TRUE;
    cfg.channels = a->channels;
    cfg.sampleRate = a->sample_rate;
    cfg.listenerCount = 1;
    if (ma_engine_init(&cfg, &a->engine) != MA_SUCCESS) {
        kly_log_error("audio: engine init failed");
        kly_free(a);
        return NULL;
    }
    a->voices = KLY_NEW_ARRAY(Voice, a->max_voices);
    kly_vec_push(&a->buses, (Bus){ kly_intern_c("master"), NULL, 1.0f });
    a->listener = (KlyAudioListener){ kly_v3(0, 0, 0), kly_v3(0, 0, -1), kly_v3(0, 1, 0) };
    kly_audio_set_listener(a, &a->listener);
    return a;
}

static void voice_free(Voice *v) {
    if (!v->used) return;
    ma_sound_uninit(&v->sound);
    if (v->decoder) ma_decoder_uninit(&v->src.dec);
    else ma_audio_buffer_ref_uninit(&v->src.ref);
    v->used = false;
    v->gen++;
}

void kly_audio_destroy(KlyAudio *a) {
    if (!a) return;
    for (uint32_t i = 0; i < a->max_voices; ++i) voice_free(&a->voices[i]);
    /* Children before parents: buses were created parent-first. */
    for (uint32_t i = a->buses.len; i-- > 1;) {
        ma_sound_group_uninit(a->buses.data[i].group);
        kly_free(a->buses.data[i].group);
    }
    ma_engine_uninit(&a->engine);
    kly_vec_free(&a->buses);
    kly_vec_free(&a->clips);
    kly_free(a->voices);
    kly_free(a);
}

uint32_t kly_audio_sample_rate(const KlyAudio *a) { return a->sample_rate; }
uint32_t kly_audio_channels(const KlyAudio *a) { return a->channels; }

void kly_audio_render(KlyAudio *a, float *out, uint32_t frames) {
    ma_uint64 read = 0;
    if (ma_engine_read_pcm_frames(&a->engine, out, frames, &read) != MA_SUCCESS) read = 0;
    if (read < frames) memset(out + read * a->channels, 0, sizeof(float) * (frames - read) * a->channels);
}

void kly_audio_device_callback(void *user, float *out, uint32_t frames, uint32_t channels) {
    KlyAudio *a = (KlyAudio *)user;
    if (channels != a->channels) {
        memset(out, 0, sizeof(float) * frames * channels);
        return;
    }
    kly_audio_render(a, out, frames);
}

/* ---- clips ---- */

static Clip *clip_get(const KlyAudio *a, KlyAudioClip h) {
    uint32_t idx = (h & 0xffff) - 1, gen = h >> 16;
    if (!h || idx >= a->clips.len) return NULL;
    Clip *c = &a->clips.data[idx];
    return c->used && c->gen == gen ? c : NULL;
}

static KlyAudioClip clip_add(KlyAudio *a, Clip c) {
    uint32_t idx = a->clips.len;
    for (uint32_t i = 0; i < a->clips.len; ++i)
        if (!a->clips.data[i].used) {
            idx = i;
            break;
        }
    if (idx == a->clips.len) {
        if (idx >= 0xffff) return 0;
        kly_vec_push(&a->clips, (Clip){ 0 });
    }
    c.gen = (uint16_t)(a->clips.data[idx].gen + 1);
    if (!c.gen) c.gen = 1;
    c.used = true;
    a->clips.data[idx] = c;
    return ((uint32_t)c.gen << 16) | (idx + 1);
}

KlyAudioClip kly_audio_clip_from_pcm(KlyAudio *a, const int16_t *frames, uint64_t frame_count,
                                     uint32_t channels, uint32_t sample_rate) {
    if (!frames || !frame_count || !channels || !sample_rate) return 0;
    return clip_add(a, (Clip){ 0, false, false, frames, frame_count * channels * sizeof(int16_t), channels,
                               sample_rate, frame_count });
}

KlyAudioClip kly_audio_clip_from_encoded(KlyAudio *a, const void *data, size_t size) {
    /* Probe the format once so bad data fails here, not on the audio thread. */
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, 0);
    ma_decoder dec;
    if (!data || ma_decoder_init_memory(data, size, &cfg, &dec) != MA_SUCCESS) {
        kly_log_error("audio: unsupported or corrupt encoded clip");
        return 0;
    }
    ma_uint64 frames = 0;
    if (ma_decoder_get_length_in_pcm_frames(&dec, &frames) != MA_SUCCESS) frames = 0;
    Clip c = { 0, false, true, data, size, dec.outputChannels, dec.outputSampleRate, frames };
    ma_decoder_uninit(&dec);
    return clip_add(a, c);
}

KlyAudioClip kly_audio_clip_from_cooked(KlyAudio *a, const void *data, size_t size) {
    KlyAudioView v;
    if (!kly_cooked_audio_view(data, size, &v)) {
        kly_log_error("audio: not a cooked audio file");
        return 0;
    }
    if (v.info->encoding == KLY_AUDIO_PCM_S16)
        return kly_audio_clip_from_pcm(a, (const int16_t *)v.data, v.info->frame_count, v.info->channels,
                                       v.info->sample_rate);
    return kly_audio_clip_from_encoded(a, v.data, (size_t)v.data_size);
}

void kly_audio_clip_release(KlyAudio *a, KlyAudioClip clip) {
    Clip *c = clip_get(a, clip);
    if (!c) return;
    for (uint32_t i = 0; i < a->max_voices; ++i)
        if (a->voices[i].used && a->voices[i].clip == clip) voice_free(&a->voices[i]);
    c->used = false;
}

double kly_audio_clip_seconds(const KlyAudio *a, KlyAudioClip clip) {
    const Clip *c = clip_get(a, clip);
    return c && c->sample_rate ? (double)c->frames / c->sample_rate : 0.0;
}

/* ---- buses ---- */

KlyAudioBus kly_audio_bus_create(KlyAudio *a, const char *name, KlyAudioBus parent) {
    if (parent >= a->buses.len || kly_audio_bus_find(a, name) != KLY_AUDIO_BUS_NONE) return KLY_AUDIO_BUS_NONE;
    ma_sound_group *g = KLY_NEW(ma_sound_group);
    if (ma_sound_group_init(&a->engine, 0, a->buses.data[parent].group, g) != MA_SUCCESS) {
        kly_free(g);
        return KLY_AUDIO_BUS_NONE;
    }
    kly_vec_push(&a->buses, (Bus){ kly_intern_c(name), g, 1.0f });
    return a->buses.len - 1;
}

KlyAudioBus kly_audio_bus_find(const KlyAudio *a, const char *name) {
    const char *in = kly_intern_c(name);
    for (uint32_t i = 0; i < a->buses.len; ++i)
        if (a->buses.data[i].name == in) return i;
    return KLY_AUDIO_BUS_NONE;
}

void kly_audio_bus_set_volume(KlyAudio *a, KlyAudioBus bus, float volume) {
    if (bus >= a->buses.len) return;
    if (volume < 0.0f) volume = 0.0f;
    a->buses.data[bus].volume = volume;
    if (bus == KLY_AUDIO_MASTER) ma_engine_set_volume(&a->engine, volume);
    else ma_sound_group_set_volume(a->buses.data[bus].group, volume);
}

float kly_audio_bus_volume(const KlyAudio *a, KlyAudioBus bus) {
    return bus < a->buses.len ? a->buses.data[bus].volume : 0.0f;
}

/* ---- listener and voices ---- */

static void apply_position(KlyAudio *a, Voice *v) {
    if (!v->spatial) return;
    KlyVec3 rel = kly_v3_add(kly_v3_sub(v->zone_offset, a->listener.position), v->local);
    ma_sound_set_position(&v->sound, rel.x, rel.y, rel.z);
}

void kly_audio_set_listener(KlyAudio *a, const KlyAudioListener *l) {
    a->listener = *l;
    if (kly_v3_len2(a->listener.forward) == 0.0f) a->listener.forward = kly_v3(0, 0, -1);
    if (kly_v3_len2(a->listener.up) == 0.0f) a->listener.up = kly_v3(0, 1, 0);
    ma_engine_listener_set_position(&a->engine, 0, 0, 0, 0);
    ma_engine_listener_set_direction(&a->engine, 0, a->listener.forward.x, a->listener.forward.y,
                                     a->listener.forward.z);
    ma_engine_listener_set_world_up(&a->engine, 0, a->listener.up.x, a->listener.up.y, a->listener.up.z);
    for (uint32_t i = 0; i < a->max_voices; ++i)
        if (a->voices[i].used) apply_position(a, &a->voices[i]);
}

static Voice *voice_get(const KlyAudio *a, KlyVoice h) {
    uint32_t slot = (uint32_t)(h & 0xffffffffu) - 1, gen = (uint32_t)(h >> 32);
    if (!h || slot >= a->max_voices) return NULL;
    Voice *v = &a->voices[slot];
    return v->used && v->gen == gen ? v : NULL;
}

static bool voice_finished(Voice *v) {
    return v->used && !ma_sound_is_looping(&v->sound) && ma_sound_at_end(&v->sound);
}

/* A free slot, stealing if needed; NULL if the new voice loses. */
static Voice *alloc_voice(KlyAudio *a, int32_t priority) {
    Voice *victim = NULL;
    for (uint32_t i = 0; i < a->max_voices; ++i) {
        Voice *v = &a->voices[i];
        if (voice_finished(v)) voice_free(v);
        if (!v->used) return v;
        if (!victim || v->priority < victim->priority || (v->priority == victim->priority && v->seq < victim->seq))
            victim = v;
    }
    if (!victim || victim->priority > priority) return NULL;
    voice_free(victim);
    return victim;
}

/* Sample-accurate starts. A sound's engine node runs its frames through a
 * linear resampler (pitch, clip rate -> engine rate) that miniaudio starts
 * with one input frame to load (inTimeInt = 1) against a zeroed previous
 * frame x0; output frame k interpolates between x0 and x1, so the first
 * output frame is that zero and every voice lagged one output frame. Two
 * frames to load before the first output puts the voice's first frame in
 * x0 at fraction 0: output frame 0 is clip frame `start` exactly, and the
 * resampler's input-frame accounting (which reads inTimeInt) stays
 * consistent. Done before the sound starts, so the audio thread never sees
 * the other state. Only miniaudio's stock linear backend keeps its state
 * in the ma_resampler (pBackend points there). */
static void prime_resampler(ma_sound *snd) {
    ma_resampler *rs = &snd->engineNode.resampler;
    if (rs->pBackend == (ma_resampling_backend *)&rs->state.linear && rs->state.linear.inTimeInt == 1 &&
        rs->state.linear.inTimeFrac == 0)
        rs->state.linear.inTimeInt = 2;
}

KlyVoice kly_audio_play(KlyAudio *a, const KlyAudioPlayDesc *d) {
    const Clip *c = clip_get(a, d->clip);
    if (!c) return 0;
    /* the start frame, in the clip's own rate */
    uint64_t start = 0;
    if (d->start_seconds > 0 && isfinite(d->start_seconds)) {
        double f = d->start_seconds * (double)c->sample_rate + 0.5;
        if (c->frames && f >= (double)c->frames) {
            if (!d->loop) return 0;
            f = fmod(floor(f), (double)c->frames);
        }
        start = (uint64_t)f;
    }
    if (d->bus >= a->buses.len) return 0;
    Voice *v = alloc_voice(a, d->priority);
    if (!v) return 0;

    ma_data_source *ds;
    if (c->encoded) {
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, 0);
        if (ma_decoder_init_memory(c->data, c->size, &cfg, &v->src.dec) != MA_SUCCESS) return 0;
        v->decoder = true;
        ds = &v->src.dec;
    } else {
        if (ma_audio_buffer_ref_init(ma_format_s16, c->channels, c->data, c->frames, &v->src.ref) != MA_SUCCESS)
            return 0;
        v->src.ref.sampleRate = c->sample_rate;
        v->decoder = false;
        ds = &v->src.ref;
    }
    ma_uint32 flags = d->spatial ? 0 : MA_SOUND_FLAG_NO_SPATIALIZATION;
    if (ma_sound_init_from_data_source(&a->engine, ds, flags, a->buses.data[d->bus].group, &v->sound) != MA_SUCCESS) {
        if (v->decoder) ma_decoder_uninit(&v->src.dec);
        else ma_audio_buffer_ref_uninit(&v->src.ref);
        return 0;
    }
    prime_resampler(&v->sound);
    v->used = true;
    v->clip = d->clip;
    v->priority = d->priority;
    v->seq = ++a->seq;
    v->spatial = d->spatial;
    v->local = d->position;
    v->zone_offset = d->zone_offset;
    ma_sound_set_volume(&v->sound, d->volume > 0.0f ? d->volume : 1.0f);
    ma_sound_set_pitch(&v->sound, d->pitch > 0.0f ? d->pitch : 1.0f);
    ma_sound_set_looping(&v->sound, d->loop);
    if (d->spatial) {
        ma_sound_set_attenuation_model(&v->sound, ma_attenuation_model_inverse);
        ma_sound_set_min_distance(&v->sound, d->min_distance > 0.0f ? d->min_distance : 1.0f);
        ma_sound_set_max_distance(&v->sound, d->max_distance > 0.0f ? d->max_distance : 100.0f);
        apply_position(a, v);
    }
    if (start) ma_sound_seek_to_pcm_frame(&v->sound, start);
    ma_sound_start(&v->sound);
    return ((uint64_t)v->gen << 32) | (uint64_t)(v - a->voices + 1);
}

void kly_audio_voice_stop(KlyAudio *a, KlyVoice h) {
    Voice *v = voice_get(a, h);
    if (v) voice_free(v);
}

void kly_audio_voice_set_volume(KlyAudio *a, KlyVoice h, float volume) {
    Voice *v = voice_get(a, h);
    if (v) ma_sound_set_volume(&v->sound, volume < 0.0f ? 0.0f : volume);
}

void kly_audio_voice_set_pitch(KlyAudio *a, KlyVoice h, float pitch) {
    Voice *v = voice_get(a, h);
    if (v && pitch > 0.0f) ma_sound_set_pitch(&v->sound, pitch);
}

void kly_audio_voice_set_position(KlyAudio *a, KlyVoice h, KlyVec3 position, KlyVec3 zone_offset) {
    Voice *v = voice_get(a, h);
    if (!v) return;
    v->local = position;
    v->zone_offset = zone_offset;
    apply_position(a, v);
}

bool kly_audio_voice_active(const KlyAudio *a, KlyVoice h) {
    Voice *v = voice_get(a, h);
    return v && !voice_finished(v);
}

uint32_t kly_audio_active_voices(const KlyAudio *a) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < a->max_voices; ++i) n += a->voices[i].used && !voice_finished(&a->voices[i]);
    return n;
}

void kly_audio_update(KlyAudio *a) {
    for (uint32_t i = 0; i < a->max_voices; ++i)
        if (voice_finished(&a->voices[i])) voice_free(&a->voices[i]);
}
