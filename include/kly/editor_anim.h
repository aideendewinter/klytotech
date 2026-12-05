/* Klytotech — the editor's animation tools.
 *
 * Panels (all drawn with the kui_ / ImGui layer, editor module only):
 *
 *   Animation     transport (play / pause / loop / step / preview range),
 *                 the shared time cursor in seconds and frames at the
 *                 project fps, the clip picker for the selected entity
 *                 (its player's clip, the imported clips of its model,
 *                 the project's .kanim clips), New clip, Make editable,
 *                 pose-mode tools (bone display, transform space, IK
 *                 chain, auto-key, insert / reset), onion skinning and the
 *                 shape-key list with sliders.
 *   Dope Sheet    channels grouped by bone / object / component with a
 *                 summary row; keys as diamonds coloured by keyframe type;
 *                 click, box (drag) and lasso (Ctrl + drag) selection;
 *                 move and scale (Alt, or the Scale mode) in time with
 *                 frame snapping; insert, delete, copy, paste and mirrored
 *                 paste (bone names Left / Right flipped, values mirrored
 *                 across X); filters (search, selected bones only, kinds).
 *   Timeline      .ktimeline tracks (animation, activation, property,
 *                 audio, camera, signal, nested) on the shared cursor:
 *                 move / trim clips, signals, add / remove / mute tracks;
 *                 double-click an animation clip to edit it in context.
 *   Anim Graphs   .kgraph state machines and blend trees in the Graph
 *                 panel (the `animation` graph type), compile with
 *                 diagnostics, a private preview world whose animator
 *                 drives the viewport preview and the graph's live debug.
 *   Cameras       virtual-camera gizmos (frustum, targets, dolly track,
 *                 deoccluder casts and probes, group-framing bounds),
 *                 look through a camera, follow the timeline's camera track.
 *   Rig Setup     the selected rig's constraints (type, owner, influence,
 *                 spaces, targets, per-type settings), drivers (channel,
 *                 expression with live compile errors, variables and their
 *                 bindings) and follow-path splines, with undo; saved into
 *                 the .kanim the setup came from (or a new one).
 *   Graph Editor  f-curves with handles, per-channel visibility and
 *                 colours, view all / selected, normalize, key and handle
 *                 drags with Blender's handle-type rules, interpolation /
 *                 easing / handle type / extrapolation, the modifier stack
 *                 (generator, noise, cycles, stepped, limits), box select.
 *
 * Pose mode (in the viewport): bones drawn octahedral or as sticks,
 * clicked to select; the viewport's move / rotate / scale gizmo (W / E / R)
 * acts on the selected bones in local, parent or world space; an IK handle
 * on the active bone's tip (and on the rig setup's IK constraints) solves
 * the chain live through the animation core's IK; with auto-key every
 * edit is recorded as keys at the cursor. Onion skinning draws ghost poses
 * (or ghost boxes for object animation) N frames either side, tinted.
 *
 * Previews sample the clip with the anim API into the editor's own pose,
 * then evaluate the rig setup the way Anim.tick does (kly_rig_setup_eval
 * with kly_rig_setup_inputs: drivers with their entity inputs, constraints
 * with the entity's world matrix, follow-path splines and captures); the
 * ECS (simulation state) is never written by scrubbing or posing. The
 * Timeline editor draws a property track's keys where they play
 * (kly_timeline_key_times: inside each clip for clip-local curves).
 *
 * Shared state for every animation editor (these panels, and the timeline,
 * animation-graph and camera editors that build on them): one time cursor,
 * one selection (keys by channel path + index + time, channels, bones) and
 * one clip being edited. Imported (read-only) clips are edited through
 * their override layer transparently; every edit is one undo step in the
 * editor's history. Edited clips and layers are written by
 * kly_editor_save (assets/anim/<name>.kanim, assets/anim/overrides/).
 *
 * Main-thread only, like the rest of the editor. */
#ifndef KLY_EDITOR_ANIM_H
#define KLY_EDITOR_ANIM_H

#include "anim_clip.h"
#include "editor.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyAnimLibrary KlyAnimLibrary;

/* The editor's animation library: the project's imported models and .kanim
 * clips with their layers (NULL without a project). */
KlyAnimLibrary *kly_editor_anim_library(const KlyEditor *ed);

/* ---- time cursor ------------------------------------------------------------ */

void kly_editor_anim_set_time(KlyEditor *ed, float seconds);
float kly_editor_anim_time(const KlyEditor *ed);
/* Frames at the project fps (the nearest frame of the cursor). */
int32_t kly_editor_anim_frame(const KlyEditor *ed);
void kly_editor_anim_set_frame(KlyEditor *ed, int32_t frame);
float kly_editor_anim_fps(const KlyEditor *ed);
void kly_editor_anim_set_fps(KlyEditor *ed, float fps);
void kly_editor_anim_play(KlyEditor *ed, bool playing);
bool kly_editor_anim_playing(const KlyEditor *ed);
void kly_editor_anim_set_loop(KlyEditor *ed, bool loop);
/* Preview range (start >= end: the clip's range). */
void kly_editor_anim_set_range(KlyEditor *ed, float start, float end);

/* ---- clips -------------------------------------------------------------------- */

typedef enum KlyEditorAnimClipKind {
    KLY_EDITOR_CLIP_PLAYER,     /* the entity's KlyAnimPlayer clip */
    KLY_EDITOR_CLIP_IMPORTED,   /* read-only, from the entity's model */
    KLY_EDITOR_CLIP_PROJECT,    /* an editable .kanim of the project */
} KlyEditorAnimClipKind;

typedef struct KlyEditorAnimClipInfo {
    uint64_t id;
    const char *name;
    KlyEditorAnimClipKind kind;
    bool read_only;             /* edits go to its override layer */
    bool has_layer;
} KlyEditorAnimClipInfo;

/* Clips offered for the selected entity (the picker's list). */
uint32_t kly_editor_anim_clip_count(const KlyEditor *ed);
bool kly_editor_anim_clip_info(const KlyEditor *ed, uint32_t i, KlyEditorAnimClipInfo *out);
/* Opens a clip (library id) for editing on the selected entity. */
bool kly_editor_anim_open_clip(KlyEditor *ed, uint64_t clip);
uint64_t kly_editor_anim_current_clip(const KlyEditor *ed);
/* The clip as edited (source with its layer applied), NULL if none. */
const KlyClip *kly_editor_anim_clip(const KlyEditor *ed);
/* The override layer of the current clip (read-only clips), else NULL. */
const KlyClip *kly_editor_anim_layer(const KlyEditor *ed);
/* A new empty .kanim for the selected entity, assigned to its player (one
 * is added if needed) and opened; one undo step. Returns its id or 0. */
uint64_t kly_editor_anim_new_clip(KlyEditor *ed, const char *name);
/* Make editable: bakes the current read-only clip with its layer into a
 * new project clip, points the entity's player at it and opens it. */
uint64_t kly_editor_anim_make_editable(KlyEditor *ed);
/* True if the key of the current clip at (path, index, time) comes from
 * the override layer (or from an editable clip), false for source keys. */
bool kly_editor_anim_key_in_layer(const KlyEditor *ed, const char *path, uint32_t index, float time);

/* ---- clip events (the Animation panel's Events) ----------------------------------
 * Events of the current clip (kly_editor_anim_clip()->events, sorted by
 * time), addressed by index; an imported clip's own events are read-only
 * (added ones go to its override layer). One undo step each. add: at
 * `time` (the cursor's when negative), returns the new event's index or -1;
 * set: moves / renames it (payload NULL or "" = none), returns its index
 * after re-sorting or -1. */
int32_t kly_editor_anim_add_event(KlyEditor *ed, float time, const char *name, const char *payload, float value);
int32_t kly_editor_anim_set_event(KlyEditor *ed, uint32_t event, float time, const char *name, const char *payload, float value);
bool kly_editor_anim_remove_event(KlyEditor *ed, uint32_t event);

/* ---- selection ------------------------------------------------------------------ */

typedef struct KlyEditorAnimKey {
    const char *path;           /* valid until the clip changes */
    uint32_t index;
    float time;
} KlyEditorAnimKey;

void kly_editor_anim_select_key(KlyEditor *ed, const char *path, uint32_t index, float time, bool add);
void kly_editor_anim_select_none(KlyEditor *ed);
/* Writes up to cap selected keys; returns how many are selected. */
uint32_t kly_editor_anim_selected_keys(const KlyEditor *ed, KlyEditorAnimKey *out, uint32_t cap);
bool kly_editor_anim_select_bone(KlyEditor *ed, const char *bone, bool add);
const char *kly_editor_anim_active_bone(const KlyEditor *ed);

/* ---- editing (what the panels' buttons do; each is one undo step) ------------------ */

/* Inserts (or replaces) a key at the cursor with the given value. */
bool kly_editor_anim_insert_key(KlyEditor *ed, const char *path, uint32_t index, float value);
bool kly_editor_anim_delete_selected(KlyEditor *ed);
/* Moves the selected keys by dt seconds and scales their times by `scale`
 * around the cursor (snapped to frames when snapping is on). */
bool kly_editor_anim_transform_selected(KlyEditor *ed, float dt, float scale);
void kly_editor_anim_copy(KlyEditor *ed);
/* Pastes at the cursor; flipped: bone names mirrored Left / Right and
 * values mirrored across X. */
bool kly_editor_anim_paste(KlyEditor *ed, bool flipped);
bool kly_editor_anim_set_interp(KlyEditor *ed, KlyInterp interp, KlyEasing easing);
bool kly_editor_anim_set_key_type(KlyEditor *ed, KlyKeyType type);

/* ---- pose mode ------------------------------------------------------------------- */

void kly_editor_anim_set_pose_mode(KlyEditor *ed, bool on);
bool kly_editor_anim_pose_mode(const KlyEditor *ed);
void kly_editor_anim_set_auto_key(KlyEditor *ed, bool on);
/* Inserts keys for the selected bones at the cursor: what = "loc", "rot",
 * "scale" or "all". */
bool kly_editor_anim_key_selected_bones(KlyEditor *ed, const char *what);
/* Model-space matrix of a bone in the preview pose (presentation only). */
bool kly_editor_anim_bone_model(const KlyEditor *ed, const char *bone, KlyMat4 *out);
void kly_editor_anim_set_onion(KlyEditor *ed, bool on, uint32_t before, uint32_t after, uint32_t step_frames);
/* A shape key's weight in the preview, and setting it (a pose edit:
 * recorded as a key with auto-key). */
float kly_editor_anim_morph(const KlyEditor *ed, const char *name);
bool kly_editor_anim_set_morph(KlyEditor *ed, const char *name, float weight);

/* ---- timelines ---------------------------------------------------------------------- */

typedef struct KlyTimeline KlyTimeline;
/* Opens a project timeline (.ktimeline guid) in the Timeline editor. */
bool kly_editor_timeline_open(KlyEditor *ed, uint64_t guid);
const KlyTimeline *kly_editor_timeline(const KlyEditor *ed);
/* An edit of the open timeline through kly/timeline.h calls, as one undo
 * step (fn returns whether it changed something). */
bool kly_editor_timeline_edit(KlyEditor *ed, const char *label, bool (*fn)(KlyTimeline *t, void *user), void *user);

/* ---- animation graphs ------------------------------------------------------------------ */

/* Opens assets/<rel_path> (.kgraph) in the Graph panel. */
bool kly_editor_anim_graph_open(KlyEditor *ed, const char *rel_path);
/* Compiles the open animation graph into the editor's library. */
bool kly_editor_anim_graph_compile(KlyEditor *ed);
/* The selected entity's animator previewed in a private world. */
void kly_editor_anim_graph_preview(KlyEditor *ed, bool on);
bool kly_editor_anim_graph_param(KlyEditor *ed, const char *name, float value);
/* Jumps (fade_s 0) or cross-fades a layer to a state in the preview. */
bool kly_editor_anim_graph_play(KlyEditor *ed, uint32_t layer, const char *state, float fade_s);
const char *kly_editor_anim_graph_state(const KlyEditor *ed, uint32_t layer);

/* New Animation Graph: writes assets/anim/<name>.kgraph (an empty
 * `animation` graph; NULL name: the selected entity's name, else "graph")
 * with its .kmeta and opens it in the Graph panel. The selected entity
 * plays it when it is animated: its KlyAnimator gets this graph (replacing
 * the one it had), and one with a KlyAnimPlayer or a KlyAnimRig but no
 * animator (a dropped skinned glTF) gets a KlyAnimator in place of its clip
 * player (one undo step). */
bool kly_editor_anim_graph_new(KlyEditor *ed, const char *name);

/* ---- timelines: creating, inspectors, bindings ------------------------------------------------ */

/* New Timeline: writes assets/cutscenes/<name>.ktimeline (5 s at the
 * project fps, no tracks; its guid is its asset GUID) with its .kmeta and
 * opens it; with `director`, an entity named after it in the active zone
 * plays it (KlyDirector wrap none, saved per zone; one undo step) and is
 * selected: playing from the game's start with play_on_start (the
 * panel's "Play on start", on by default), else stopped until a script
 * plays it (kly_play). Returns the timeline's GUID, 0 on failure.
 * kly_editor_timeline_new: play_on_start on. */
uint64_t kly_editor_timeline_create(KlyEditor *ed, const char *name, bool director, bool play_on_start);
uint64_t kly_editor_timeline_new(KlyEditor *ed, const char *name, bool director);
/* How the Timeline panel labels a track's binding: the bound entity's name
 * (its GUID on hover; #GUID when it has no name or isn't loaded), @role,
 * or "director". False without an open timeline or such a track. */
bool kly_editor_timeline_track_label(KlyEditor *ed, uint32_t track, char *out, size_t cap);
/* The Timeline panel's selection, which its inspector edits (-1 = none). */
void kly_editor_timeline_select(KlyEditor *ed, int32_t track, int32_t clip, int32_t signal);
/* Binds a role of the open timeline on its director (the selected one, or
 * the first playing it) to an entity GUID (0 removes it): one undo step. */
bool kly_editor_timeline_bind(KlyEditor *ed, const char *role, uint64_t guid);

/* ---- splines ------------------------------------------------------------------------------- */

typedef struct KlySplineData KlySplineData;
/* New Spline: writes assets/anim/<name>.kspline (two points ahead of the
 * view; guid = asset GUID) with its .kmeta and opens it for editing.
 * Returns its GUID, 0 on failure. */
uint64_t kly_editor_spline_new(KlyEditor *ed, const char *name);
/* Opens a project spline (guid; 0 closes) in the Splines panel / viewport. */
bool kly_editor_spline_open(KlyEditor *ed, uint64_t guid);
const KlySplineData *kly_editor_spline(const KlyEditor *ed);
int32_t kly_editor_spline_selected(const KlyEditor *ed);
/* An edit of the open spline as one undo step (fn returns whether it
 * changed it); auto handles are recomputed and the library updated. */
bool kly_editor_spline_edit(KlyEditor *ed, const char *label, bool (*fn)(KlySplineData *s, void *user), void *user);

/* ---- cameras ------------------------------------------------------------------------------ */

/* The viewport looks through a virtual camera (entity GUID; 0 = free). */
bool kly_editor_anim_look_through(KlyEditor *ed, uint64_t camera_guid);

/* Creates a camera in the active zone with sensible defaults (one undo
 * step; selected): the brain a view renders (main_camera), a third-person
 * camera following the player (player_camera), a dolly camera on the open
 * spline or a fixed hard look-at camera (cutscene shots: disabled, aimed
 * at the selected entity). */
typedef enum KlyEditorCameraKind {
    KLY_EDITOR_CAMERA_BRAIN,
    KLY_EDITOR_CAMERA_THIRD_PERSON,
    KLY_EDITOR_CAMERA_DOLLY,
    KLY_EDITOR_CAMERA_LOOK_AT,
} KlyEditorCameraKind;
KlyEntity kly_editor_create_camera(KlyEditor *ed, KlyEditorCameraKind kind);

KLY_EXTERN_C_END

#endif
