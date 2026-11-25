/* Klytotech — audio: mixer, buses, 3D voices and streaming (miniaudio).
 *
 * Audio is presentation only. Gameplay issues commands (play, stop, move,
 * set volume) and never receives callbacks: nothing runs on the audio
 * thread except the mixer, and the mixer never calls engine or game code.
 * Queries such as kly_audio_voice_active depend on how far the audio thread
 * has got, so simulation code must not branch on them.
 *
 * The mixer has no device of its own. kly_audio_render produces
 * interleaved float frames; the platform layer's audio device calls it on
 * its thread (kly_platform_audio_open with kly_audio_device_callback), and
 * tests call it directly to render offline.
 *
 * Positions: worlds are large, so emitters are given in their zone's local
 * frame plus the zone origin's offset from the listener's reference origin
 * (camera-relative), and the mixer works with listener-relative positions
 * only. Both inputs stay small near the camera, so float precision holds.
 *
 * Sounds come from cooked audio assets (kly_audio_clip_from_cooked): short
 * sounds are decoded PCM played in place, long ones are decoded while they
 * stream, on the audio thread, never on the main thread. All calls except
 * kly_audio_render are main-thread only. */
#ifndef KLY_AUDIO_H
#define KLY_AUDIO_H

#include "base.h"
#include "math.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyAudio KlyAudio;

typedef struct KlyAudioDesc {
    uint32_t sample_rate;      /* 0 = 48000 */
    uint32_t channels;         /* 0 = 2 */
    uint32_t max_voices;       /* 0 = 64; beyond this, voices are stolen by priority */
} KlyAudioDesc;

KlyAudio *kly_audio_create(const KlyAudioDesc *desc);
/* Stops every voice; the device must be closed first. */
void kly_audio_destroy(KlyAudio *a);
uint32_t kly_audio_sample_rate(const KlyAudio *a);
uint32_t kly_audio_channels(const KlyAudio *a);

/* Mixes `frames` interleaved float frames into out (overwriting). Call
 * from one thread at a time: the device thread, or a test. */
void kly_audio_render(KlyAudio *a, float *out, uint32_t frames);
/* KlyAudioDeviceFn-compatible adapter: user is the KlyAudio. */
void kly_audio_device_callback(void *user, float *out, uint32_t frames, uint32_t channels);

/* ---- clips ----
 * Clips reference their data in place (a mapped cooked file, say), which
 * must outlive the clip. Releasing a clip stops the voices playing it. */
typedef uint32_t KlyAudioClip; /* 0 = none */

KlyAudioClip kly_audio_clip_from_cooked(KlyAudio *a, const void *data, size_t size);
KlyAudioClip kly_audio_clip_from_pcm(KlyAudio *a, const int16_t *frames, uint64_t frame_count,
                                     uint32_t channels, uint32_t sample_rate);
/* Encoded WAV/OGG/FLAC/MP3 bytes, decoded while playing (music). */
KlyAudioClip kly_audio_clip_from_encoded(KlyAudio *a, const void *data, size_t size);
void kly_audio_clip_release(KlyAudio *a, KlyAudioClip clip);
double kly_audio_clip_seconds(const KlyAudio *a, KlyAudioClip clip); /* 0 if unknown */

/* ---- buses ----
 * A tree of mix groups under the master bus (KLY_AUDIO_MASTER). */
typedef uint32_t KlyAudioBus;
#define KLY_AUDIO_MASTER 0u
#define KLY_AUDIO_BUS_NONE UINT32_MAX

KlyAudioBus kly_audio_bus_create(KlyAudio *a, const char *name, KlyAudioBus parent);
KlyAudioBus kly_audio_bus_find(const KlyAudio *a, const char *name); /* "master" is the master */
void kly_audio_bus_set_volume(KlyAudio *a, KlyAudioBus bus, float volume);
float kly_audio_bus_volume(const KlyAudio *a, KlyAudioBus bus);

/* ---- listener and voices ---- */

typedef struct KlyAudioListener {
    KlyVec3 position;          /* in the reference frame zone offsets are given in */
    KlyVec3 forward;           /* unit; default -Z */
    KlyVec3 up;                /* unit; default +Y */
} KlyAudioListener;

void kly_audio_set_listener(KlyAudio *a, const KlyAudioListener *l);

typedef uint64_t KlyVoice; /* 0 = none; stale handles are ignored */

typedef struct KlyAudioPlayDesc {
    KlyAudioClip clip;
    KlyAudioBus bus;           /* 0 = master */
    float volume;              /* 0 = 1 */
    float pitch;               /* 0 = 1 */
    bool loop;
    bool spatial;              /* 3D: attenuated and panned from the listener */
    KlyVec3 position;          /* zone-local */
    KlyVec3 zone_offset;       /* zone origin relative to the listener's reference origin */
    float min_distance;        /* 0 = 1 m: full volume inside */
    float max_distance;        /* 0 = 100 m: attenuation stops here */
    int32_t priority;          /* higher survives voice stealing */
    /* Where playback starts, seconds into the clip (sample-accurate: the
     * clip frame round(start * rate)); looping voices wrap it into the
     * clip, one-shots past the end don't start. Resuming a sound mid-clip
     * (timeline scrubs and loads). */
    double start_seconds;
} KlyAudioPlayDesc;

/* Starts a voice. When all voices are busy, the lowest-priority (then
 * oldest) voice is stolen if its priority is <= this one's; otherwise the
 * new sound is dropped and 0 is returned. */
KlyVoice kly_audio_play(KlyAudio *a, const KlyAudioPlayDesc *desc);
void kly_audio_voice_stop(KlyAudio *a, KlyVoice v);
void kly_audio_voice_set_volume(KlyAudio *a, KlyVoice v, float volume);
void kly_audio_voice_set_pitch(KlyAudio *a, KlyVoice v, float pitch);
void kly_audio_voice_set_position(KlyAudio *a, KlyVoice v, KlyVec3 position, KlyVec3 zone_offset);
/* Presentation only (depends on audio-thread progress). */
bool kly_audio_voice_active(const KlyAudio *a, KlyVoice v);
uint32_t kly_audio_active_voices(const KlyAudio *a);

/* Per frame on the main thread: frees the slots of voices that finished
 * (one-shots need no other bookkeeping). */
void kly_audio_update(KlyAudio *a);

KLY_EXTERN_C_END

#endif
