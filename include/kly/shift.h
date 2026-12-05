/* Klytotech — world shifts.
 *
 * A world shift moves an entity (usually the player) from one world to
 * another, at the same location or an explicit target, with an authored
 * blend between the two views (shift_fx.h). Key rules:
 *
 * - States: Pending (waiting for the destination) -> Blending -> Done.
 *   Gameplay runs in the destination world from the first blend frame: the
 *   entity, its physics body and (with KLY_SHIFT_CARRY_ATTACHED) everything
 *   attached to it ((KlyAttachedTo, e): camera, held items, followers) move
 *   the moment blending starts. The source world only renders during the
 *   blend (kly_shift_render_only).
 * - Readiness. KLY_SHIFT_WAIT hints the destination zone at Full and waits
 *   until the streamer has it; KLY_SHIFT_FORCE goes ahead at the next update
 *   whatever is loaded. Paired worlds (same cell size and origin) keep the
 *   partner zone prefetched, so a shift between them starts blending in the
 *   tick it was requested. Unpaired shifts take an explicit target and
 *   report readiness through kly_shift_ready.
 * - KLY_SHIFT_SAME_POSITION needs the same cell size in both worlds (pairs
 *   guarantee it): the entity keeps its global position; explicit targets
 *   are global positions in the destination world. Rotation is unchanged.
 * - Determinism: blends advance on simulation time passed to
 *   kly_shift_update; state changes, moves and cue events happen there, in
 *   request order. Nothing reads the wall clock.
 *
 * One entity has at most one shift in flight. Handles stay valid forever: a
 * finished (or cancelled) shift's record is dropped and its handle reports
 * Done. */
#ifndef KLY_SHIFT_H
#define KLY_SHIFT_H

#include "ecs.h"
#include "portal.h"
#include "save.h"
#include "shift_fx.h"
#include "stream.h"
#include "world.h"

KLY_EXTERN_C_BEGIN

typedef uint32_t KlyShift;            /* 0 = invalid */

typedef enum KlyShiftState {
    KLY_SHIFT_INVALID,
    KLY_SHIFT_PENDING,
    KLY_SHIFT_BLENDING,
    KLY_SHIFT_DONE,
} KlyShiftState;

typedef enum KlyShiftReady {
    KLY_SHIFT_WAIT,                   /* wait for the destination to be resident */
    KLY_SHIFT_FORCE,                  /* go now */
} KlyShiftReady;

enum { KLY_SHIFT_CARRY_ATTACHED = 1u << 0 };

typedef struct KlyShiftPosition {
    bool explicit_target;
    KlyGlobalPos target;              /* in the destination world */
} KlyShiftPosition;

#define KLY_SHIFT_SAME_POSITION ((KlyShiftPosition){ false, { { 0, 0, 0 }, { 0, 0, 0 } } })
static inline KlyShiftPosition kly_shift_target(KlyGlobalPos p) { return (KlyShiftPosition){ true, p }; }

typedef struct KlyShiftDesc {
    KlyWorld *to_world;
    KlyShiftPosition position;
    KlyAssetRef effect;               /* .kfx asset; 0 = built-in crossfade */
    float duration_s;                 /* 0 = the effect's; neither = instant */
    KlyShiftReady on_ready;
    uint32_t flags;                   /* KLY_SHIFT_CARRY_ATTACHED */
} KlyShiftDesc;

typedef struct KlyShiftSystem KlyShiftSystem;

typedef struct KlyShiftSystemDesc {
    KlyPortalSystem *portals;         /* required: moves entities, bodies and attachments */
    KlyStreamer *streamer;            /* NULL = destinations are always ready */
    /* Loads an effect asset the first time it is used (NULL = only
     * registered effects; unknown ones fall back to crossfade). */
    bool (*load_effect)(void *user, KlyAssetRef effect, KlyShiftFx *out);
    void *user;
} KlyShiftSystemDesc;

KlyShiftSystem *kly_shift_system_create(const KlyShiftSystemDesc *desc);
/* Releases stream hints of shifts still in flight. */
void kly_shift_system_destroy(KlyShiftSystem *sys);
/* The system kly_world_shift / kly_world_shift_state use. */
void kly_shift_set_current(KlyShiftSystem *sys);
KlyShiftSystem *kly_shift_current(void);

/* Makes an effect available under an asset reference (copied). */
void kly_shift_register_effect(KlyShiftSystem *sys, KlyAssetRef effect, const KlyShiftFx *fx);

/* Requests a shift; 0 (logged) if the entity has no zone, already shifts,
 * the destination is missing or same-position needs matching cell sizes. */
KlyShift kly_shift_begin(KlyShiftSystem *sys, KlyEntity entity, const KlyShiftDesc *desc);
KlyShiftState kly_shift_state(const KlyShiftSystem *sys, KlyShift s);
/* The destination is resident (or FORCE was asked). */
bool kly_shift_ready(const KlyShiftSystem *sys, KlyShift s);
/* Drops a pending shift (blending ones run to the end). */
bool kly_shift_cancel(KlyShiftSystem *sys, KlyShift s);

/* The spec API, through the current system. */
KlyShift kly_world_shift(KlyEntity entity, KlyShiftDesc desc);
KlyShiftState kly_world_shift_state(KlyShift s);

/* Once per tick, after kly_stream_tick (so prefetched partner zones are
 * instantiated) and before gameplay: starts ready shifts (moving the
 * entity), advances blends to sim_time_s, fires cues and finishes blends. */
void kly_shift_update(KlyShiftSystem *sys, double sim_time_s);

/* ---- presentation ---- */

/* Blend state of a blending shift at time_s (simulation time, or an
 * interpolated frame time for smooth presentation). False otherwise. */
bool kly_shift_blend(const KlyShiftSystem *sys, KlyShift s, double time_s, KlyShiftBlend *out);
/* The most recently started blending shift, if any. */
KlyShift kly_shift_active(const KlyShiftSystem *sys);
/* True while a shift away from w is blending: w is drawn for the blend but
 * no shifted entity simulates in it. */
bool kly_shift_render_only(const KlyShiftSystem *sys, const KlyWorld *w);

typedef enum KlyShiftEventType {
    KLY_SHIFT_EVENT_BLEND_STARTED,
    KLY_SHIFT_EVENT_CUE,
    KLY_SHIFT_EVENT_DONE,
} KlyShiftEventType;

typedef struct KlyShiftEvent {
    KlyShiftEventType type;
    KlyShift shift;
    KlyEntity entity;
    char cue[64];                     /* KLY_SHIFT_EVENT_CUE */
} KlyShiftEvent;

/* Events raised by kly_shift_update, in order. Copies up to cap, removes
 * them, returns the number copied. */
uint32_t kly_shift_drain_events(KlyShiftSystem *sys, KlyShiftEvent *out, uint32_t cap);
/* The events not drained yet, oldest first (valid until the next update or
 * drain): a reader that mustn't take them from the drainer (the runtime
 * plays cues' sounds; scripts drain). */
const KlyShiftEvent *kly_shift_events(const KlyShiftSystem *sys, uint32_t *count);

/* ---- saves ----
 * Shifts in flight are saved and resumed: a blend continues where it was
 * (same start time, cues already fired stay fired), a pending shift waits
 * for its destination again. Entities are stored by GUID, worlds by key,
 * effects by asset reference (resolved again on load), and the handle
 * counter, so handles stay valid across a save and load. Undelivered
 * events are not saved. Loading replaces every shift in flight; a shift
 * whose entity or world is gone is dropped with a warning. */
#define KLY_SAVE_CHUNK_SHIFTS KLY_SAVE_FOURCC('S', 'H', 'F', 'T')
void kly_shift_write(const KlyShiftSystem *sys, KlyBinWriter *w);
bool kly_shift_read(KlyShiftSystem *sys, KlyBinReader *r, KlyStrBuf *warnings);
/* Registers the KLY_SAVE_CHUNK_SHIFTS chunk (a file without it clears). */
bool kly_shift_attach_save(KlyShiftSystem *sys, KlySave *save);

KLY_EXTERN_C_END

#endif
