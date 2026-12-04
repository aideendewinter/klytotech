/* Klytotech — timelines (.ktimeline), directors and cutscenes.
 *
 * A timeline is a set of tracks over time. Each track drives one bound
 * entity (by fixed GUID, by a role the director binds, or the director's
 * own entity) with clips placed on it:
 *
 *   animation   clips of the animation library played on the bound rig as
 *               an anim overlay (kly_anim_set_overlay): blended over its
 *               animator or player with the track's weight (override) or
 *               added (additive); overlapping clips cross-fade
 *   activation  the bound entity is visible (KlyVisibility) while a clip
 *               covers the time; `post` says what happens once the director
 *               stops: keep the last state, set inactive or active
 *   property    curves on the bound entity's reflected fields and
 *               transforms: an embedded clip (KlyClip channels, any anim
 *               data path) keyed in timeline seconds, played as an overlay;
 *               with `local` the curves are keyed in clip-local time
 *               instead: they play inside the track's clips (clip_in,
 *               speed, loop, eases and cross-fades like animation clips)
 *   audio       sound assets started (with the right offset) and stopped as
 *               playback enters and leaves their clips (presentation:
 *               KlyTimelineAudioCue, the host plays them)
 *   camera      virtual cameras (clip `camera` GUID or role) overriding the
 *               bound camera brain (kly_camera_brain_override); overlapping
 *               clips blend the cameras, ease-in / out blends with the
 *               brain's own choice
 *   signal      named markers that fire gameplay events when playback
 *               crosses them (KlyTimelineEvent; `retroactive` ones also
 *               fire when skipped over)
 *   nested      other timelines (clip asset), with the same bindings; a
 *               looping clip repeats the nested timeline, its signals once
 *               per pass
 *
 * Clips: start, duration, clip_in (offset into the source), speed, ease-in
 * and ease-out (seconds, with a curve: linear, smooth, in, out). Where two
 * clips of a track overlap, the overlap is a cross-fade: the later clip
 * eases in over it with its ease-in curve and the earlier one eases out by
 * the complement, so the weights sum to 1. A clip's weight is the smaller
 * of its in and out ramps.
 *
 * Text format, written deterministically (same timeline, same bytes):
 *
 *   ktimeline version=1 name="intro" guid=0x51 duration=6.0 fps=30.0 {
 *       track "Greeter" type="animation" role="greeter" weight=1.0 {
 *           clip "wave" start=1.0 duration=2.0 asset=0x9c clip-in=0.0 speed=1.0 ease-in=0.25 ease-out=0.25 loop=#true
 *       }
 *       track "Shots" type="camera" role="brain" {
 *           clip "dolly" start=0.0 duration=4.0 camera=0x77 ease-in=0.0 ease-out=1.0
 *       }
 *       track "Story" type="signal" { signal 2.0 "greet" payload="hello" value=1.0 retroactive=#true }
 *       track "Lamp" type="property" guid=0x4c { kanim name="lamp" ... { channel "Light.intensity" ... } }
 *       track "Door" type="activation" role="door" post="inactive" { clip "shown" start=2.0 duration=1.0 }
 *       track "Music" type="audio" { clip "theme" start=0.0 duration=6.0 asset=0x5d volume=0.8 }
 *       track "Sub" type="nested" { clip "aside" start=1.0 duration=3.0 asset=0x52 }
 *   }
 *
 * Directors (KlyDirector) play a timeline in simulation ticks: time +=
 * dt * speed while playing; at the end the wrap mode loops, holds the last
 * frame (cutscenes) or stops and releases the timeline's effect (none).
 * Timeline.tick runs in PreUpdate before Anim.tick (the overlays it sets
 * are this tick's), for directors in GUID order; signals of the tick come
 * out in that order, then by track, then by time. Director state is a
 * reflected component (saved and digested), and the overlays' rest values
 * are in the animation chunk (kly_anim_attach_save), so a save
 * mid-timeline resumes exactly; audio cues are re-issued with offsets after
 * a load or a scrub (the mixer starts them mid-clip,
 * KlyAudioPlayDesc.start_seconds). */
#ifndef KLY_TIMELINE_H
#define KLY_TIMELINE_H

#include "anim.h"
#include "camera.h"
#include "ecs.h"
#include "kdl.h"

KLY_EXTERN_C_BEGIN

/* ---- timeline data --------------------------------------------------------------- */

typedef enum KlyTrackType {
    KLY_TRACK_ANIMATION,
    KLY_TRACK_ACTIVATION,
    KLY_TRACK_PROPERTY,
    KLY_TRACK_AUDIO,
    KLY_TRACK_CAMERA,
    KLY_TRACK_SIGNAL,
    KLY_TRACK_NESTED,
    KLY_TRACK_TYPE_COUNT,
} KlyTrackType;

typedef enum KlyTimelineEase {
    KLY_TL_EASE_LINEAR,
    KLY_TL_EASE_SMOOTH,      /* smoothstep */
    KLY_TL_EASE_IN,          /* t^2 */
    KLY_TL_EASE_OUT,         /* 1 - (1-t)^2 */
    KLY_TL_EASE_COUNT,
} KlyTimelineEase;

typedef enum KlyActivationPost {
    KLY_ACTIVATION_KEEP,     /* leave the last state */
    KLY_ACTIVATION_INACTIVE,
    KLY_ACTIVATION_ACTIVE,
} KlyActivationPost;

typedef struct KlyTimelineClip {
    char *name;              /* owned */
    float start, duration;   /* on the track, seconds */
    float clip_in;           /* offset into the source, seconds */
    float speed;             /* source playback rate (0 = 1) */
    float ease_in, ease_out; /* seconds */
    uint32_t ease_in_curve, ease_out_curve; /* KlyTimelineEase */
    bool loop;               /* animation / audio: loop the source past its end (else hold / end) */
    uint64_t asset;          /* animation: library clip; audio: sound asset; nested: timeline */
    uint64_t camera;         /* camera: virtual camera GUID (0 = `role`) */
    char *role;              /* camera: the camera's role in the director's bindings (owned, may be NULL) */
    float volume;            /* audio (0 = 1) */
} KlyTimelineClip;

typedef struct KlyTimelineSignal {
    float time;
    char *name;              /* owned */
    char *payload;           /* owned, may be NULL */
    float value;
    bool retroactive;        /* fires when skipped over too */
} KlyTimelineSignal;

typedef struct KlyTimelineTrack {
    char *name;              /* owned */
    uint32_t type;           /* KlyTrackType */
    char *role;              /* binding role (owned, may be NULL) */
    uint64_t guid;           /* fixed binding (0 = role, else the director's entity) */
    float weight;            /* animation / property: overlay weight (0..1) */
    bool additive;           /* animation */
    bool muted;
    bool curves_local;       /* property: curves keyed in clip-local time, played inside the clips */
    uint32_t post;           /* activation: KlyActivationPost */
    KlyVec(KlyTimelineClip) clips;     /* sorted by start */
    KlyVec(KlyTimelineSignal) signals; /* signal tracks, sorted by time */
    KlyClip curves;          /* property tracks (initialised for every track) */
} KlyTimelineTrack;

typedef struct KlyTimeline {
    char *name;
    uint64_t guid;
    float duration;          /* seconds */
    float fps;               /* editors only */
    KlyVec(KlyTimelineTrack) tracks;
} KlyTimeline;

void kly_timeline_init(KlyTimeline *t, const char *name);
void kly_timeline_free(KlyTimeline *t);
void kly_timeline_copy(KlyTimeline *dst, const KlyTimeline *src);
bool kly_timeline_equal(const KlyTimeline *a, const KlyTimeline *b);
uint64_t kly_timeline_hash(const KlyTimeline *t);

/* ---- editing (the timeline editor's API) ----
 * Indices are returned; clips stay sorted by start, so moving or adding a
 * clip may change indices (the new index is returned). */
uint32_t kly_timeline_add_track(KlyTimeline *t, KlyTrackType type, const char *name);
bool kly_timeline_remove_track(KlyTimeline *t, uint32_t track);
bool kly_timeline_move_track(KlyTimeline *t, uint32_t track, uint32_t to_index);
/* Copies the clip (strings too). Returns its index, or UINT32_MAX. */
uint32_t kly_timeline_add_clip(KlyTimeline *t, uint32_t track, const KlyTimelineClip *clip);
bool kly_timeline_remove_clip(KlyTimeline *t, uint32_t track, uint32_t clip);
/* Moves a clip to a new start (and optionally another track of the same
 * type); returns its new index, UINT32_MAX if refused. */
uint32_t kly_timeline_move_clip(KlyTimeline *t, uint32_t track, uint32_t clip, float start, uint32_t to_track);
/* Trims a clip to [start, end): moving the start shifts clip_in so the
 * content stays in place. Returns the new index. */
uint32_t kly_timeline_trim_clip(KlyTimeline *t, uint32_t track, uint32_t clip, float start, float end);
uint32_t kly_timeline_add_signal(KlyTimeline *t, uint32_t track, float time, const char *name, const char *payload,
                                 float value, bool retroactive);
bool kly_timeline_remove_signal(KlyTimeline *t, uint32_t track, uint32_t signal);
/* duration = the end of the last clip / signal / curve key. */
void kly_timeline_fit_duration(KlyTimeline *t);

/* Weight of a track's clip at time (eases and cross-fades), 0 outside. */
float kly_timeline_clip_weight(const KlyTimelineTrack *track, uint32_t clip, float time);
float kly_timeline_ease(KlyTimelineEase curve, float t);
/* Timeline times at which a property track's curve key at `key_time`
 * plays: the key time itself for timeline-keyed curves; with
 * curves_local, the times inside each clip where the clip's source time
 * (clip_in + (t - start) * speed) reaches the key, once per pass of a
 * looping clip (what editors draw). Up to cap written in time order; the
 * count is returned. */
uint32_t kly_timeline_key_times(const KlyTimelineTrack *track, float key_time, float *out, uint32_t cap);

/* ---- text format ---- */

bool kly_timeline_read_kdl(const KlyKdlNode *node, KlyTimeline *out, KlyStrBuf *err);
void kly_timeline_write_kdl(const KlyTimeline *t, KlyKdlDoc *doc, KlyKdlNode *parent);
/* out is initialised either way (free it). */
bool kly_timeline_from_text(KlyStr text, KlyTimeline *out, KlyStrBuf *err);
void kly_timeline_to_text(const KlyTimeline *t, KlyStrBuf *out);
bool kly_timeline_load(const char *path, KlyTimeline *out);
bool kly_timeline_save(const KlyTimeline *t, const char *path);

/* ---- the director --------------------------------------------------------------- */

typedef enum KlyDirectorWrap {
    KLY_WRAP_NONE,           /* stop at the end and release the timeline's effect */
    KLY_WRAP_HOLD,           /* hold the last frame (cutscenes) */
    KLY_WRAP_LOOP,
} KlyDirectorWrap;

#define KLY_TIMELINE_BINDING_FIELDS(F)                                  \
    F(KlyString, role, KLY_NONE)                                        \
    F(uint64_t, guid, KLY_ENTITY_GUID)
KLY_COMPONENT(KlyTimelineBinding, KLY_TIMELINE_BINDING_FIELDS)

/* timeline: library id; bindings: role -> entity GUID. loops / finished
 * are read-only; `released` says the effect was released (wrap none). */
#define KLY_DIRECTOR_FIELDS(F)                                          \
    F(uint64_t, timeline, KLY_ASSET_REF_OF("ktimeline"))                \
    F(float, time, KLY_UNITS("s"))                                      \
    F(float, speed, KLY_RANGE(-100.0, 100.0))                           \
    F(bool, playing, KLY_NONE)                                          \
    F(uint32_t, wrap, KLY_ENUM("None Hold Loop"))                       \
    F(KlyVec(KlyTimelineBinding), bindings, KLY_NONE)                   \
    F(uint32_t, loops, KLY_READ_ONLY)                                   \
    F(bool, finished, KLY_READ_ONLY)                                    \
    F(bool, released, KLY_READ_ONLY)                                    \
    F(bool, evaluated, KLY_HIDDEN)
KLY_COMPONENT(KlyDirector, KLY_DIRECTOR_FIELDS)

typedef struct KlyTimelineEvent {
    KlyEntity director;
    uint64_t timeline;       /* the timeline holding the signal (nested ones too) */
    const char *name;        /* valid until the next tick */
    const char *payload;
    float value, time;       /* time in that timeline */
} KlyTimelineEvent;

typedef struct KlyTimelineAudioCue {
    KlyEntity director, entity; /* the track's bound entity (position of spatial sounds) */
    uint64_t asset;
    float offset;            /* seconds into the sound */
    float volume;
    bool loop;
    bool stop;               /* false: start, true: stop */
    uint64_t key;            /* identifies the playing clip (start and stop share it) */
} KlyTimelineAudioCue;

typedef struct KlyTimelineSystem KlyTimelineSystem;

typedef struct KlyTimelineDesc {
    KlyEcs *ecs;
    KlyAnim *anim;           /* overlays and the clip library (property tracks add their curves) */
    bool no_system;          /* don't register Timeline.tick */
} KlyTimelineDesc;

KlyTimelineSystem *kly_timeline_create(const KlyTimelineDesc *desc);
void kly_timeline_destroy(KlyTimelineSystem *s);
/* Registers the save's KLY_SAVE_CHUNK_TIMELINE chunk: the retroactive
 * signals a skip between ticks fired for the next tick (by director GUID
 * and signal). A load also stops the sounds playing; the next tick cues
 * them again at their offsets. NULL detaches (before destroying the save). */
#define KLY_SAVE_CHUNK_TIMELINE KLY_SAVE_FOURCC('T', 'L', 'N', 'E')
bool kly_timeline_attach_save(KlyTimelineSystem *s, KlySave *save);
void kly_timeline_register_components(KlyEcs *ecs);

/* The library of timelines (copied; an existing guid is replaced). */
void kly_timeline_add(KlyTimelineSystem *s, const KlyTimeline *t);
const KlyTimeline *kly_timeline_get(const KlyTimelineSystem *s, uint64_t guid);
/* Mutable for editors: call kly_timeline_changed after editing. */
KlyTimeline *kly_timeline_edit(KlyTimelineSystem *s, uint64_t guid);
void kly_timeline_changed(KlyTimelineSystem *s, uint64_t guid);
/* Loads every .ktimeline under dir (recursive, sorted). Returns the count. */
uint32_t kly_timeline_load_dir(KlyTimelineSystem *s, const char *dir);
/* The library in insertion order. */
uint32_t kly_timeline_count(const KlyTimelineSystem *s);
const KlyTimeline *kly_timeline_at(const KlyTimelineSystem *s, uint32_t i);

/* What activation tracks bind, for cooks that keep their targets hideable
 * on their own (the runtime cooks a batched static mesh that an activation
 * track targets as an instance of its own; see runtime.h):
 *   guids  the fixed GUIDs (KlyTimelineTrack.guid) of every activation
 *          track in the library (up to cap written, the count returned,
 *          duplicates included);
 *   roles  the roles the activation tracks of `timeline` and of the
 *          timelines it nests bind; a NULL entry means a track without
 *          GUID or role (the director's own entity). Strings stay valid
 *          until the library changes. */
uint32_t kly_timeline_activation_guids(const KlyTimelineSystem *s, uint64_t *out, uint32_t cap);
uint32_t kly_timeline_activation_roles(const KlyTimelineSystem *s, uint64_t timeline, const char **out, uint32_t cap);

/* One simulation step (what Timeline.tick runs). */
void kly_timeline_tick(KlyTimelineSystem *s, float dt);
/* Signals fired in the last tick (and by skips since). */
const KlyTimelineEvent *kly_timeline_events(const KlyTimelineSystem *s, uint32_t *count);
/* Audio cues of the last tick (presentation). */
const KlyTimelineAudioCue *kly_timeline_audio_cues(const KlyTimelineSystem *s, uint32_t *count);

/* Playback control (they edit the KlyDirector component). */
bool kly_director_play(KlyTimelineSystem *s, KlyEntity e);
bool kly_director_pause(KlyTimelineSystem *s, KlyEntity e);
/* Stops and rewinds to 0, releasing the timeline's effect. */
bool kly_director_stop(KlyTimelineSystem *s, KlyEntity e);
/* Jumps to a time (no signals fire); applied at the next tick or
 * evaluation. */
bool kly_director_scrub(KlyTimelineSystem *s, KlyEntity e, float time);
/* Applies the director's tracks at its current time now (overlays for the
 * next kly_anim_tick, camera overrides, activation), firing nothing: the
 * editor's preview. Call kly_anim_tick(anim, 0) / kly_camera_tick(s, 0)
 * afterwards to see the result without advancing time. */
bool kly_director_evaluate(KlyTimelineSystem *s, KlyEntity e);
/* Cutscene skip: jumps to the end (holding it, looping back to 0 or
 * stopping by the wrap mode), firing the retroactive signals passed. */
bool kly_director_skip(KlyTimelineSystem *s, KlyEntity e);
/* A role's bound entity GUID (false if unbound). */
bool kly_director_bind(KlyEcs *ecs, KlyEntity director, const char *role, uint64_t guid);

KLY_EXTERN_C_END

#endif
