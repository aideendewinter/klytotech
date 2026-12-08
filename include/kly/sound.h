/* Klytotech — sounds in a running game: what scripts play (kly/script.h's
 * kly_sound_* calls) and the Sound Emitter component designers place.
 *
 * Simulation and presentation. Asking for a sound is part of the
 * simulation: the call returns a handle at once, the request is one of
 * the tick's sound events (kly_runtime_sound_events), and a replay or a
 * second run makes the same events at the same ticks, whatever the worker
 * count or the platform. What comes out of the speakers is presentation:
 * after each tick the runtime's mixer (kly/audio.h, when the runtime has
 * one) plays the tick's events, and nothing the mixer does is ever read
 * back by a tick. Headless runs and tests make the same events with no
 * mixer at all.
 *
 * Handles. A KlySound is (tick + 1) << 20 | n, where n counts the sounds
 * started in that tick (from 1, in call order): the same number in every
 * run, nothing to save, never 0. A handle to a sound that has finished or
 * stopped is ignored by every call.
 *
 * State. Looping sounds are simulation state: a looping sound keeps
 * playing until it is stopped, and saves keep it (its asset, bus, volume,
 * pitch, place and the tick it started at), so a loaded game plays it on
 * from where the clip would be. A looping sound on an entity stops when
 * the entity goes away (destroyed, or its zone unloaded). One-shots are
 * events only: they play to their end, and a save made while one plays
 * doesn't play it again. The five buses' volumes are simulation state
 * too, saved with the game.
 *
 * The Sound Emitter (KlySoundEmitter) plays an audio asset from its entity
 * with no code: added in the Inspector (Add Component > Sound Emitter), it
 * starts at its entity's first tick when autoplay is set. Its fields are
 * the whole state: `playing` says whether it plays (scripts set it to
 * start or stop it: kly_sound_emitter_play / _stop), a copy of an
 * emitter entity starts afresh (autoplaying when its original did), and a looping
 * emitter is saved and restored with its entity like any other component,
 * playing on from the right place in the clip after a load or when its
 * zone streams back in. A one-shot emitter plays once each time `playing`
 * is set; the engine sets it back to false as the sound starts.
 *
 * Positions: a sound on an entity follows it (its position each frame);
 * a sound at a point stays there (a point in the zone of the entity that
 * played it, kept as a world position). Spatial sounds are attenuated
 * between min_distance (full volume inside) and max_distance from the
 * listener, the main view's camera, and panned from where it looks; a
 * sound in another world than the camera's is silent.
 *
 * Main thread only, like the rest of the runtime. */
#ifndef KLY_SOUND_H
#define KLY_SOUND_H

#include "base.h"
#include "ecs.h"
#include "math.h"
#include "reflect.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyRuntime KlyRuntime;
typedef struct KlyWorld KlyWorld;

typedef uint64_t KlySound; /* 0 = none */

/* The mix buses, each under the master bus (kly/audio.h: "effects",
 * "music", "ambience", "voice" and "interface"). */
typedef enum KlySoundBus {
    KLY_SOUND_EFFECTS = 0,
    KLY_SOUND_MUSIC = 1,
    KLY_SOUND_AMBIENCE = 2,
    KLY_SOUND_VOICE = 3,
    KLY_SOUND_INTERFACE = 4,
    KLY_SOUND_BUS_COUNT
} KlySoundBus;
/* The buses' names as KLY_ENUM lists them (Inspector). */
#define KLY_SOUND_BUS_NAMES "Effects Music Ambience Voice Interface"

/* Where a sound plays from. */
typedef enum KlySoundPlace {
    KLY_SOUND_2D = 0,        /* not positioned: the same in both ears */
    KLY_SOUND_ON_ENTITY = 1, /* follows `entity` */
    KLY_SOUND_AT_POINT = 2,  /* stays at `point` */
} KlySoundPlace;

typedef struct KlySoundDesc {
    uint64_t asset;          /* an audio asset's GUID (kly_asset_of / kly_runtime_asset) */
    uint32_t bus;            /* KlySoundBus */
    float volume;            /* linear gain: 1 as recorded, 0 silent (set it: 0 is silent here) */
    float pitch;             /* playback rate, 0 = 1 */
    bool loop;
    uint32_t place;          /* KlySoundPlace */
    KlyEntity entity;        /* ON_ENTITY */
    KlyVec3 point;           /* AT_POINT: zone-local to the entity that plays it */
    float min_distance;      /* 0 = 1 m: full volume inside */
    float max_distance;      /* 0 = 100 m: attenuation stops here */
} KlySoundDesc;

/* ---- the Sound Emitter component ----
 * sound         the audio asset (picked from the Assets panel's audio)
 * bus           Effects, Music, Ambience, Voice or Interface
 * volume        linear gain (Add Component starts it at 1; 0 is silent)
 * pitch         playback rate (0 = 1)
 * loop          loops until stopped; otherwise plays once each time it starts
 * autoplay      starts at the entity's first tick
 * spatial       positioned at the entity (else the same in both ears)
 * min_distance  full volume inside (0 = 1 m)
 * max_distance  attenuation stops here (0 = 100 m)
 * playing       whether it plays (written by the engine; scripts set it)
 * started       the tick it started at, plus one (0 = never), hidden
 * owner         the GUID of the entity this state is of, hidden: a copy
 *               (kly_spawn, a prefab) has another GUID, so it starts
 *               afresh (autoplay again, not playing on from the original) */
#define KLY_SOUND_EMITTER_FIELDS(F)                                         \
    F(uint64_t, sound, KLY_ASSET_REF_OF("audio"))                           \
    F(uint32_t, bus, KLY_ENUM(KLY_SOUND_BUS_NAMES))                         \
    F(float, volume, KLY_RANGE(0.0, 4.0))                                   \
    F(float, pitch, KLY_RANGE(0.0, 4.0))                                    \
    F(bool, loop, KLY_NONE)                                                 \
    F(bool, autoplay, KLY_NONE)                                             \
    F(bool, spatial, KLY_NONE)                                              \
    F(float, min_distance, KLY_RANGE(0.0, 10000.0) KLY_UNITS("m"))          \
    F(float, max_distance, KLY_RANGE(0.0, 10000.0) KLY_UNITS("m"))          \
    F(bool, playing, KLY_READ_ONLY)                                         \
    F(uint64_t, started, KLY_HIDDEN)                                        \
    F(uint64_t, owner, KLY_HIDDEN)
KLY_COMPONENT(KlySoundEmitter, KLY_SOUND_EMITTER_FIELDS)

/* Registers KlySoundEmitter (idempotent; kly_runtime_register_components
 * and the runtime do). */
void kly_sound_register_components(KlyEcs *ecs);

/* ---- playing (the script calls' engine side) ---- */

/* Starts a sound for entity `from` (whose zone a point is in; 0 for a 2D
 * sound): returns its handle, 0 when the asset is 0 or the entity or point
 * can't be placed. Call from a tick (a script callback, a system). */
KlySound kly_runtime_sound_play(KlyRuntime *rt, KlyEntity from, const KlySoundDesc *desc);
/* Stop it, or change its volume or pitch (a loop keeps the new value in
 * saves). The simulation doesn't know when a one-shot's clip ends, so any
 * handle a play returned makes the event (true), and the mixer ignores
 * one that has finished; false for 0 and for a looping sound already
 * stopped. */
bool kly_runtime_sound_stop(KlyRuntime *rt, KlySound s);
bool kly_runtime_sound_set_volume(KlyRuntime *rt, KlySound s, float volume);
bool kly_runtime_sound_set_pitch(KlyRuntime *rt, KlySound s, float pitch);
/* Whether a looping sound is still playing (simulation state: a script may
 * branch on it). */
bool kly_runtime_sound_looping(const KlyRuntime *rt, KlySound s);
/* A bus's volume (linear, 1 to start with; saved with the game). */
void kly_runtime_sound_set_bus_volume(KlyRuntime *rt, uint32_t bus, float volume);
float kly_runtime_sound_bus_volume(const KlyRuntime *rt, uint32_t bus);

/* ---- the recorded events ---- */

typedef enum KlySoundEventType {
    KLY_SOUND_EVENT_PLAY,
    KLY_SOUND_EVENT_STOP,
    KLY_SOUND_EVENT_VOLUME,
    KLY_SOUND_EVENT_PITCH,
    KLY_SOUND_EVENT_BUS,     /* bus = the bus, volume = its volume */
} KlySoundEventType;

typedef struct KlySoundEvent {
    uint32_t type;           /* KlySoundEventType */
    KlySound sound;          /* 0 for BUS */
    uint64_t asset;          /* PLAY */
    uint32_t bus;
    float volume, pitch;     /* PLAY, VOLUME, PITCH, BUS */
    bool loop;
    uint32_t place;          /* KlySoundPlace */
    uint64_t entity;         /* ON_ENTITY: the entity's GUID */
    const KlyWorld *world;   /* AT_POINT: the point's world */
    KlyDVec3 point;          /* AT_POINT: world metres */
    float min_distance, max_distance;
    uint64_t start_tick;     /* the tick it started in (a loop's position in its clip) */
    uint64_t emitter;        /* made by a Sound Emitter: its entity's GUID (else 0) */
} KlySoundEvent;

/* The sound events of the last tick, in the order they happened (script
 * calls in callback order, then the emitters by entity GUID, then the
 * looping sounds stopped because their entity went away). */
const KlySoundEvent *kly_runtime_sound_events(const KlyRuntime *rt, uint32_t *count);
/* The looping sounds playing now (each as its PLAY event, with the current
 * volume and pitch), by handle. Emitters' loops are their components'. */
const KlySoundEvent *kly_runtime_sound_loops(const KlyRuntime *rt, uint32_t *count);
/* Hash of the sound state a tick sees: the loops, the bus volumes and the
 * last tick's events (the digest's "#sound" cell). */
uint64_t kly_runtime_sound_hash(const KlyRuntime *rt);

KLY_EXTERN_C_END

#endif
