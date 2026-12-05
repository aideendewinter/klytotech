/* Klytotech — animation clips (.kanim), override layers and clip editing.
 *
 * A clip is a set of channels (f-curves on data paths, Blender's data path +
 * array index), events, markers, baked vertex caches and flipbook frames:
 *
 *   path                          index    animates
 *   loc | rot | euler | scale      0..3    the entity's KlyTransform (pos, rot quaternion
 *                                          x y z w, euler radians in the channel's rotation
 *                                          mode, scale)
 *   Arm/Hand:loc ...                       the same on a descendant entity (ChildOf + KlyName
 *                                          path from the animated entity)
 *   bone:<name>.loc|rot|euler|axis_angle|scale
 *                                          a bone's local (parent-relative) transform; names
 *                                          may contain '.', the property is after the last one
 *   morph:<name>                   0       a morph target (shape key) weight
 *   visible                        0       KlyVisibility.visible (step, > 0.5 = visible)
 *   flipbook                       0       frame index into the clip's flipbook table
 *                                          (KlyFlipbook: mesh / material / image swap)
 *   <Component>.<field>[.<field>]  0..n    any reflected field (Light.color, custom
 *                                          components), with a descendant prefix too
 *
 * Unanimated components of a property keep their current value (bones:
 * their rest pose). Quaternion indices follow memory order (x, y, z, w),
 * not Blender's (w, x, y, z): importers remap.
 *
 * Events fire when playback crosses their time (in simulation ticks).
 * Markers are named times for editors and the timeline.
 *
 * Text format (KDL), written deterministically (same clip, same bytes):
 *
 *   kanim version=1 name="wave" guid=0x51e3 fps=30.0 start=0.0 end=2.0 {
 *       channel "bone:Arm.rot" index=2 group="Arm" extrapolation="constant" {
 *           key 0.0 0.0
 *           key 1.0 0.7 interp="back" easing="out"
 *           key 2.0 0.0 left="free" lh=1.6 0.1 right="vector"
 *           mod "noise" strength=0.05 scale=0.5
 *       }
 *       event 0.5 "wave_peak" value=1.0 payload="left"
 *       marker 1.0 "contact"
 *       flipbook { frame model=0x1 mesh=0; frame model=0x1 mesh=1 }
 *       cache "Cloth" vertices=3 fps=30.0 start=0.0 { frame 0 0 0  1 0 0  0 1 0; ... }
 *   }
 *
 * Keys default to bezier with auto-clamped handles; handle positions are
 * written only for free and aligned handles (auto and vector ones are
 * recomputed on load, deterministically).
 *
 * Override layers (non-destructive editing). Imported clips are read-only
 * sources. A layer is a .kanim with `source=<guid of the source clip>`;
 * its channels say how they change the source's channel with the same
 * path and index:
 *   mode="replace"  the layer's curve replaces the source curve (or adds a
 *                   channel the source lacks)
 *   mode="merge"    (default in layers) keys set at their times (replacing
 *                   a source key within 1e-4 s), `delete <time>...` removes
 *                   source keys, `offset=<v>` adds to every value,
 *                   `shift=<s>` moves every key in time, and extrapolation /
 *                   modifiers replace the source's when given
 *   mode="remove"   drops the source channel
 * plus events/markers added on top. Edits are keyed by path, index and
 * time, never by position in the source, so re-importing the source keeps
 * them. kly_clip_bake ("make editable") flattens source + layer into an
 * independent clip. */
#ifndef KLY_ANIM_CLIP_H
#define KLY_ANIM_CLIP_H

#include "anim_curve.h"
#include "kdl.h"

KLY_EXTERN_C_BEGIN

typedef enum KlyChannelMode {
    KLY_CHANNEL_REPLACE,
    KLY_CHANNEL_MERGE,
    KLY_CHANNEL_REMOVE,
} KlyChannelMode;

typedef struct KlyChannel {
    char *path;                /* owned */
    uint32_t index;
    char *group;               /* owned, may be NULL (Blender action group) */
    uint32_t rotation_mode;    /* KlyRotationMode for euler / axis-angle channels */
    KlyFCurve curve;
    /* override layers only */
    uint32_t mode;             /* KlyChannelMode */
    float value_offset, time_shift;
    float *deleted;            /* times of source keys to delete (owned) */
    uint32_t deleted_count;
    bool has_extrapolation, has_mods; /* merge: replace the source's */
} KlyChannel;

typedef struct KlyClipEvent {
    float time;
    char *name;                /* owned */
    char *payload;             /* owned, may be NULL */
    float value;
} KlyClipEvent;

typedef struct KlyMarker {
    float time;
    char *name;                /* owned */
} KlyMarker;

/* Baked per-vertex positions ("Cloth" names the mesh / KlyAnimMesh name the
 * cache applies to). Frames are sampled linearly at `fps` from `start`;
 * playback clamps to the first and last frame. */
typedef struct KlyVertexCache {
    char *name;
    uint32_t vertex_count, frame_count;
    float fps, start;
    KlyVec3 *positions;        /* frame_count * vertex_count, owned */
} KlyVertexCache;

/* One flipbook frame: what to show while the `flipbook` channel holds its
 * index (0 fields keep the entity's own mesh / material / image). */
typedef struct KlyFlipbookFrame {
    uint64_t model;
    uint32_t mesh;
    uint64_t material;
    uint64_t image;
} KlyFlipbookFrame;

enum {
    KLY_CLIP_READ_ONLY = 1u << 0, /* imported: edit through an override layer */
    KLY_CLIP_LOOP = 1u << 1,      /* authoring hint: players loop by default */
    /* Bone keys are relative to identity rests below each root bone (a
     * local rotation turns about the root's axes; translations are in
     * those axes too), not to the skeleton's own rest orientations.
     * Binding to a skeleton whose rests aren't identity converts every
     * keyed bone exactly (L' = A_p^-1 L A_b, pos' = A_p^-1 pos, A a bone's
     * rest model rotation relative to its root bone's), so one clip plays
     * on identity and bone-aligned rigs alike (the character creator's
     * clips and retargeted clips carry it; kly/char_anim.h). Euler and
     * axis-angle keys convert after evaluation; scale passes through. */
    KLY_CLIP_IDENTITY_REST = 1u << 2,
};

typedef struct KlyClip {
    char *name;
    uint64_t guid;
    uint64_t source;           /* override layer: the clip it edits; 0 otherwise */
    float fps;                 /* authoring frame rate (editors, importers) */
    float start, end;          /* playback range, seconds */
    uint32_t flags;
    KlyVec(KlyChannel) channels;
    KlyVec(KlyClipEvent) events;   /* sorted by time */
    KlyVec(KlyMarker) markers;     /* sorted by time */
    KlyVec(KlyVertexCache) caches;
    KlyVec(KlyFlipbookFrame) flipbook;
} KlyClip;

void kly_clip_init(KlyClip *c, const char *name);
void kly_clip_free(KlyClip *c);
void kly_clip_copy(KlyClip *dst, const KlyClip *src);
bool kly_clip_equal(const KlyClip *a, const KlyClip *b);
uint64_t kly_clip_hash(const KlyClip *c);

/* Finds or adds the channel (path, index). */
KlyChannel *kly_clip_channel(KlyClip *c, const char *path, uint32_t index);
int32_t kly_clip_find_channel(const KlyClip *c, const char *path, uint32_t index);
bool kly_clip_remove_channel(KlyClip *c, uint32_t channel);
void kly_clip_add_event(KlyClip *c, float time, const char *name, const char *payload, float value);
void kly_clip_add_marker(KlyClip *c, float time, const char *name);
/* Sets start/end to the keys' range (or keeps them if there are no keys). */
void kly_clip_fit_range(KlyClip *c);
/* Sorts events and markers, recomputes every curve's handles. */
void kly_clip_finish(KlyClip *c);

/* ---- text format ---- */

bool kly_clip_read_kdl(const KlyKdlNode *node, KlyClip *out, KlyStrBuf *err);
void kly_clip_write_kdl(const KlyClip *c, KlyKdlDoc *doc, KlyKdlNode *parent);
bool kly_clip_from_text(KlyStr text, KlyClip *out, KlyStrBuf *err);
void kly_clip_to_text(const KlyClip *c, KlyStrBuf *out);
bool kly_clip_load(const char *path, KlyClip *out);
bool kly_clip_save(const KlyClip *c, const char *path);

/* ---- override layers ---- */

/* An empty layer for source (guid derived from the source's guid). */
void kly_clip_layer_init(KlyClip *layer, const KlyClip *source);
/* out = source with the layer applied (out uninitialised). The layer's
 * source must match (else false, out = copy of source). Events and markers
 * of both are merged by time. */
bool kly_clip_apply_layer(const KlyClip *source, const KlyClip *layer, KlyClip *out);
/* Make editable: an independent clip (new guid, flags cleared). */
void kly_clip_bake(const KlyClip *source, const KlyClip *layer, uint64_t new_guid, KlyClip *out);

/* ---- editing (the editor's API: dope sheet, graph editor) ----
 * Works the same on an editable clip and on a read-only source + layer:
 * edits of a layered clip are recorded as merge ops in the layer, and the
 * result is re-derived. Channels and keys are addressed in the result. */
typedef struct KlyClipEdit KlyClipEdit;

KlyClipEdit *kly_clip_edit_clip(KlyClip *clip);
KlyClipEdit *kly_clip_edit_layer(const KlyClip *source, KlyClip *layer);
void kly_clip_edit_end(KlyClipEdit *e);
const KlyClip *kly_clip_edit_result(const KlyClipEdit *e);
bool kly_clip_edit_layered(const KlyClipEdit *e);
/* Returns the key index in the result channel, or -1 if refused. */
int32_t kly_clip_edit_set_key(KlyClipEdit *e, const char *path, uint32_t index, KlyKeyframe key);
bool kly_clip_edit_delete_key(KlyClipEdit *e, const char *path, uint32_t index, float time);
int32_t kly_clip_edit_move_key(KlyClipEdit *e, const char *path, uint32_t index, float time, float new_time,
                               float new_value);
bool kly_clip_edit_set_interp(KlyClipEdit *e, const char *path, uint32_t index, float time, KlyInterp interp,
                              KlyEasing easing);
bool kly_clip_edit_set_handle(KlyClipEdit *e, const char *path, uint32_t index, float time, int side,
                              KlyHandleType type, float handle_time, float handle_value);
bool kly_clip_edit_set_extrapolation(KlyClipEdit *e, const char *path, uint32_t index, KlyExtrapolation x);
bool kly_clip_edit_offset(KlyClipEdit *e, const char *path, uint32_t index, float value_offset);
/* Replaces the channel's modifier stack (layers: recorded as the merge
 * op's modifiers, so they replace the source's). */
bool kly_clip_edit_set_mods(KlyClipEdit *e, const char *path, uint32_t index, const KlyFCurveMod *mods, uint32_t count);
bool kly_clip_edit_remove_channel(KlyClipEdit *e, const char *path, uint32_t index);
void kly_clip_edit_add_event(KlyClipEdit *e, float time, const char *name, const char *payload, float value);
/* Events are addressed by their index in the result. A layered clip's
 * source events are read-only (a layer only adds events): these refuse
 * them. set: moves / renames / changes the event (kept sorted by time);
 * returns its new index, -1 if refused. */
bool kly_clip_edit_event_own(const KlyClipEdit *e, uint32_t event);
bool kly_clip_edit_remove_event(KlyClipEdit *e, uint32_t event);
int32_t kly_clip_edit_set_event(KlyClipEdit *e, uint32_t event, float time, const char *name, const char *payload,
                                float value);

/* ---- vertex caches ---- */

/* Positions at time t (linear between frames), vertex_count entries. */
void kly_vertex_cache_sample(const KlyVertexCache *vc, float t, KlyVec3 *out);

KLY_EXTERN_C_END

#endif
