/* Klytotech editor — internals of the animation tools (ed_anim_*.c).
 *
 * One EdAnim per open project holds what every animation editor shares:
 *
 *   time cursor   EdAnimTime: seconds, the project fps, playback state and
 *                 the preview range. Every panel reads and scrubs the same
 *                 cursor (ed_anim_set_time), so the timeline editor, the
 *                 animation-graph editor's previews and camera previews
 *                 follow it too.
 *   selection     EdAnimSel: keys by (channel id, time) — channel ids are
 *                 hashes of path + index, stable across edits and layers —
 *                 selected channels, and pose-mode bones. Panels never keep
 *                 their own selection of keys.
 *   documents     EdAnimDoc: the clips being edited. A project clip is its
 *                 own document; an imported (read-only) clip is edited
 *                 through a document holding its override layer. Edits go
 *                 through KlyClipEdit (kly/anim_clip.h) either way, then the
 *                 library gets the new data (and rebuilds layered clips).
 *   undo          ed_anim_begin / ed_anim_end bracket a gesture: every
 *                 document touched inside is snapshotted on first touch and
 *                 the pose-mode overrides once; the end pushes one custom
 *                 command (whole-document snapshots before / after) into
 *                 the editor's undo history, grouped with any ECS edits
 *                 made in between (assigning a player's clip).
 *   preview       the selected entity's rig, clip binding and pose,
 *                 sampled at the cursor with the anim API (never written to
 *                 the ECS); pose-mode edits not keyed yet live in
 *                 EdAnimOverrides on top of the sampled pose, held
 *                 across cursor moves until keyed or discarded.
 *   widgets       EdTimeView (a time axis: ruler, scrubbing, frame grid)
 *                 and EdCurveView (time + value axes) are shared by the dope
 *                 sheet, the graph editor and the editors that come later
 *                 (timeline tracks, blend curves, camera blends).
 *
 * Files: ed_anim_core.c (state, documents, undo, preview, API),
 * ed_anim_widgets.c (time / curve views, channel naming), ed_anim_panel.c
 * (Animation panel, shape keys), ed_anim_dope.c (Dope Sheet),
 * ed_anim_graph.c (Graph Editor), ed_anim_pose.c (pose mode, onion skins),
 * ed_anim_rig.c (Rig Setup: constraints, drivers, follow-path splines). */
#ifndef KLY_ED_ANIM_H
#define KLY_ED_ANIM_H

#include "ed_internal.h"
#include "kly/anim.h"
#include "kly/editor_anim.h"
#include "kly/timeline.h"

#define ED_ANIM_PATH_MAX 192

/* ImGui stays out of this header (tests include it); files that draw
 * include ed_imgui.h. */
typedef struct ImDrawList ImDrawList;

/* ---- time cursor ---- */

typedef struct EdAnimTime {
    float time;            /* seconds */
    float fps;             /* project frame rate */
    float speed;
    bool playing, loop;
    float range_start, range_end; /* preview range; start >= end: the clip's */
    uint64_t revision;     /* bumped on every cursor change */
} EdAnimTime;

/* ---- selection ---- */

typedef struct EdAnimKeySel {
    uint64_t chan;         /* ed_anim_chan_id(path, index) */
    float time;
} EdAnimKeySel;
typedef KlyVec(EdAnimKeySel) EdAnimKeySelVec;
typedef KlyVec(uint64_t) EdAnimIdVec;
typedef KlyVec(uint32_t) EdAnimBoneVec;

typedef struct EdAnimSel {
    EdAnimKeySelVec keys;
    EdAnimIdVec channels;
    uint64_t active_channel;
    EdAnimBoneVec bones;   /* indices into the preview skeleton */
    int32_t active_bone;   /* -1 = none */
} EdAnimSel;

/* ---- documents ---- */

typedef struct EdAnimDoc {
    uint64_t id;           /* library id: the clip's guid (a layer: its source's) */
    bool layer;            /* data is the override layer of read-only source `id` */
    KlyClip data;
    char *path;            /* .kanim file (absolute) */
    bool dirty;            /* differs from the file */
    bool removed;          /* undone creation */
    bool on_disk;
    uint64_t revision;
} EdAnimDoc;
typedef KlyVec(EdAnimDoc) EdAnimDocVec;

/* ---- pose ---- */

typedef struct EdAnimOverrides {
    KlyEntity entity;
    uint32_t bone_count, morph_count;
    KlyTransform *local;   /* bone_count */
    uint8_t *bone_set;
    float *morph;          /* morph_count */
    uint8_t *morph_set;
    uint64_t revision;
} EdAnimOverrides;

typedef struct EdAnimPreview {
    KlyEntity entity;
    uint64_t clip, lib_gen, doc_rev, ovr_rev, time_rev, frame;
    const KlySkeleton *skel;
    const KlyRigSetup *setup;
    uint64_t skel_id;
    KlyRig *rig;
    KlyClipBinding *bind;
    KlyPose base;          /* sampled + overrides (what edits start from) */
    KlyPose pose;          /* base + constraints (what is drawn) */
    KlyMat4 *base_models, *models;
    uint32_t bone_count;
    bool has_transform;    /* object transform channels (the entity's own) */
    KlyTransform transform;
    KlyRigSetupInputs inputs; /* the setup's world, splines, captures and driver inputs (as Anim.tick) */
    bool valid;
} EdAnimPreview;

typedef enum EdBoneDisplay { ED_BONE_OCTAHEDRAL, ED_BONE_STICK } EdBoneDisplay;
typedef enum EdPoseSpace { ED_SPACE_LOCAL, ED_SPACE_PARENT, ED_SPACE_WORLD } EdPoseSpace;

/* ---- views (shared widgets) ---- */

typedef struct EdTimeView {
    float t0;              /* time at the left edge */
    float px_per_s;
    float x, w;            /* screen extent of the time area */
    bool scrubbing;
} EdTimeView;

typedef struct EdCurveView {
    EdTimeView tv;
    float v0;              /* value at the bottom edge */
    float px_per_v;
    float y, h;
} EdCurveView;

/* ---- clipboard ---- */

typedef struct EdAnimClipKey {
    char *path;
    uint32_t index;
    KlyKeyframe key;       /* time relative to the first copied key */
} EdAnimClipKey;
typedef KlyVec(EdAnimClipKey) EdAnimClipKeyVec;

/* ---- gestures ---- */

typedef struct EdAnimSnap {
    uint64_t doc;
    bool layer, removed;
    KlyClip clip;
} EdAnimSnap;
typedef KlyVec(EdAnimSnap) EdAnimSnapVec;

typedef struct EdAnimGesture {
    int depth;
    char label[64];
    EdAnimSnapVec snaps;
    bool has_pose;
    EdAnimOverrides pose;
} EdAnimGesture;

/* Dope sheet / graph editor interaction state. */
typedef enum EdKeyDrag {
    ED_DRAG_NONE,
    ED_DRAG_MOVE,          /* selected keys along the time axis, and value in the graph */
    ED_DRAG_SCALE,         /* selected keys' times around the cursor */
    ED_DRAG_BOX,
    ED_DRAG_LASSO,
    ED_DRAG_HANDLE,        /* graph: one handle */
    ED_DRAG_PAN,
} EdKeyDrag;

typedef struct EdKeyOrig {
    uint64_t chan;
    float time, value;
} EdKeyOrig;
typedef KlyVec(EdKeyOrig) EdKeyOrigVec;

typedef struct EdKeyDragState {
    EdKeyDrag mode;
    float sx, sy;          /* press position */
    float grab_t, grab_v;  /* time / value under the press */
    bool add;              /* shift held at the press */
    EdKeyOrigVec orig;     /* selected keys at the press */
    KlyVec(KlyVec2) lasso;   /* screen points */
    uint64_t handle_chan;  /* graph handle drag */
    float handle_key;
    int handle_side;
} EdKeyDragState;

typedef struct EdDopeState {
    EdTimeView tv;
    EdKeyDragState drag;
    char filter[64];
    bool only_selected_bones;
    bool show_bones, show_morphs, show_object, show_props;
    bool snap;
    bool fit_pending;      /* frame the clip on the next draw */
    bool scale_mode;       /* drags scale instead of move */
    KlyMap collapsed;      /* group hash -> 1 */
    float scroll;
} EdDopeState;

typedef struct EdGraphChannelPref {
    uint64_t chan;
    bool hidden;
    uint32_t color;        /* 0xRRGGBBAA, 0 = by array index */
} EdGraphChannelPref;

typedef struct EdGraphEdState {
    EdCurveView view;
    EdKeyDragState drag;
    KlyVec(EdGraphChannelPref) prefs;
    bool normalize;
    bool snap;
    bool fit_pending;      /* view all on the next draw */
    bool fit_selected;
    bool modifiers_page;   /* sidebar: the modifier stack instead of the key */
} EdGraphEdState;

typedef struct EdIkTarget {
    uint32_t con;          /* index into the rig setup's constraints */
    KlyVec3 point;         /* rig model space */
} EdIkTarget;

/* ---- timelines (ed_anim_timeline.c) ---- */

typedef struct EdTimelineDoc {
    uint64_t guid;
    KlyTimeline tl;
    char *path;            /* .ktimeline file (absolute) */
    bool dirty;
} EdTimelineDoc;

typedef enum EdTlDrag { ED_TL_NONE, ED_TL_MOVE, ED_TL_TRIM_START, ED_TL_TRIM_END, ED_TL_SIGNAL } EdTlDrag;

typedef struct EdTimelineState {
    KlyVec(EdTimelineDoc) docs;
    uint64_t open;         /* the timeline being edited (guid), 0 = none */
    KlyEntity followed;    /* the selected director whose timeline was last opened by itself */
    uint64_t followed_tl;  /* and that timeline (another opened since stays open) */
    EdTimeView tv;
    int32_t sel_track, sel_clip, sel_signal;
    /* drags restore the snapshot and re-apply their total delta */
    uint32_t drag;         /* EdTlDrag */
    float grab_t, orig_start, orig_end;
    int32_t drag_track, drag_item;
    bool has_before;
    KlyTimeline before;
    char before_label[48];
    bool snap;
    bool fit_pending;
    bool preview_cameras;  /* the viewport looks through the camera track's camera */
    int add_type;          /* KlyTrackType for "Add track" */
    int32_t sel_channel;   /* property track: the channel the inspector edits */
    char new_name[64];     /* New Timeline */
    bool new_director;
    bool new_no_autoplay;  /* the new director waits for kly_play (Play on start off) */
    char chan_path[96];    /* property track: a channel typed by hand */
    int chan_index;
} EdTimelineState;

/* ---- splines (ed_anim_spline.c) ---- */

typedef struct EdSplineDoc {
    uint64_t guid;
    KlySplineData data;
    char *path;            /* .kspline file (absolute) */
    bool dirty;
} EdSplineDoc;

typedef enum EdSplDrag { ED_SPL_NONE, ED_SPL_POINT, ED_SPL_IN, ED_SPL_OUT } EdSplDrag;

typedef struct EdSplineState {
    KlyVec(EdSplineDoc) docs;
    uint64_t open;         /* the spline being edited (guid), 0 = none */
    int32_t sel;           /* selected anchor, -1 = none */
    bool editing;          /* the viewport edits the open spline's points */
    bool snap_surface;     /* points dragged / added land on the surface under the mouse */
    float surface_offset;  /* metres above the surface */
    bool show_all;         /* other splines drawn (dimmed) */
    uint32_t drag;         /* EdSplDrag */
    KlyVec3 drag_plane_p, drag_plane_n, drag_off;
    bool has_before;
    KlySplineData before;
    char before_label[48];
    char new_name[64];
    char status[200];
    bool point_picked;     /* the last viewport click picked a point: Delete removes it */
    uint32_t drawn;        /* splines drawn last frame (tests) */
} EdSplineState;

/* ---- cameras (ed_anim_camera.c) ---- */

typedef struct EdOcclCache EdOcclCache; /* mesh colliders' triangles and BVHs, by asset */

typedef struct EdCameraState {
    KlyEntity look_through; /* the viewport shows this virtual camera's view, 0 = free */
    bool show_gizmos;
    uint32_t drawn;        /* camera gizmos drawn last frame (tests) */
    uint32_t deoccluders, deo_probes, group_boxes; /* deoccluder gizmos, their probes, group bounds (last frame) */
    uint32_t deo_blocked, deo_probes_clear; /* of those: targets occluded now, probes the strategy could take */
    KlyVec3 saved_pos;     /* the free camera to return to */
    float saved_yaw, saved_pitch, saved_fov;
    bool saved;
    EdOcclCache *occl;
} EdCameraState;

/* ---- rig setups (ed_anim_rig.c) ---- */

typedef struct EdRigDirty {
    uint64_t id, skel;
} EdRigDirty;

typedef struct EdRigFile {
    uint64_t id;
    char *path;            /* a setup made in the editor: its new file */
} EdRigFile;

typedef struct EdRigError {
    char text[160];
} EdRigError;

typedef struct EdRigState {
    KlyEntity entity;      /* the rig the working copy belongs to */
    uint64_t id, skel_id, lib_gen;
    KlyRigSetup work;      /* edited in place, published to the library */
    bool have;
    KlyVec(EdRigError) driver_errors; /* per driver: the compile error, "" = none */
    char *before;          /* the gesture's starting text (undo) */
    char before_label[48];
    char status[200];
    int add_type;          /* KlyConstraintType of "Add constraint" */
    KlyVec(EdRigDirty) dirty;
    KlyVec(EdRigFile) files;
} EdRigState;

/* ---- the animation editor state ---- */

typedef struct EdAnim {
    KlyEditor *ed;
    KlyAnimLibrary *lib;
    uint64_t asset_gen;    /* ed_asset_generation the library was built for */
    KlyMap skel_model;     /* skeleton id -> model GUID */
    KlyMap mesh_model;     /* anim mesh id -> model GUID */
    KlyVec(uint64_t) models; /* animated models imported, in database order */
    EdAnimDocVec docs;
    KlyVec(KlyEditorAnimClipInfo) cands; /* clips offered for the entity (rebuilt on demand) */
    EdAnimTime t;
    EdAnimSel sel;
    KlyEntity entity;      /* entity the current clip is edited on */
    uint64_t clip;         /* current clip (library id), 0 = none */
    bool clip_explicit;    /* opened by the user (else follows the entity) */
    EdAnimPreview pv;
    EdAnimOverrides ovr;
    EdAnimGesture g;
    EdAnimClipKeyVec clipboard;
    /* pose mode */
    bool pose_mode, auto_key;
    uint8_t bone_display;  /* EdBoneDisplay */
    uint8_t space;         /* EdPoseSpace */
    bool ik_handle;        /* show / drag the active bone's IK handle */
    uint32_t ik_chain;     /* bones, including the active one */
    bool pose_dragging, ik_dragging;
    int pose_axis;
    int32_t ik_con;        /* setup constraint being dragged, -1 = the active bone's handle */
    float pose_acc;        /* rotate / scale drag accumulation */
    KlyVec3 drag_origin, drag_grab, drag_plane_n;
    KlyTransform *drag_start; /* base locals at the drag start (bone_count) */
    /* onion skinning */
    bool onion;
    uint32_t onion_before, onion_after, onion_step;
    uint32_t onion_drawn;  /* ghosts drawn last frame (tests) */
    /* panels */
    EdDopeState dope;
    EdGraphEdState graph;
    char new_name[64];
    char status[200];
    uint64_t frame_seen;
    uint64_t keys_focus_frame; /* frame a key editor (dope / graph) last had focus */
    /* preview targets of the rig setup's IK constraints (dragged handles) */
    KlyVec(EdIkTarget) ik_targets;
    /* inspector pickers for animation references (rebuilt on demand) */
    KlyVec(char *) ref_names;
    KlyVec(uint64_t) ref_ids;
    EdTimelineState tl;
    EdSplineState spl;
    EdCameraState cam;
    EdRigState rig;
    struct EdGraphPreview *gp; /* animation-graph preview world (ed_anim_graphed.c) */
} EdAnim;

/* ---- lifetime (ed_anim_core.c) ---- */

EdAnim *ed_anim_create(KlyEditor *ed);
void ed_anim_destroy(EdAnim *a);
void ed_anim_camera_free(EdAnim *a);
/* Fraction of target -> p a deoccluder sees clear (1 = clear), as the
 * camera gizmos test it (positions in the active zone's frame): the
 * scene's primitive and mesh colliders and the terrain; `ignore` is the
 * target's own entity. Display only. */
float ed_anim_camera_clearance(KlyEditor *ed, EdAnim *a, KlyEntity ignore, KlyVec3 target, KlyVec3 p,
                               const struct KlyCamDeoccluder *d);
/* Per frame, before panels: library refresh on recooks, playback. */
void ed_anim_update(KlyEditor *ed, float dt);
bool ed_anim_save(KlyEditor *ed);
static inline EdAnim *ed_anim(const KlyEditor *ed) { return ed ? ed->anim : NULL; }

/* ---- time ---- */

void ed_anim_set_time(EdAnim *a, float t);
float ed_anim_snap_time(const EdAnim *a, float t);    /* to the nearest frame */
int32_t ed_anim_frame_of(const EdAnim *a, float t);
void ed_anim_play_range(const EdAnim *a, float *start, float *end);

/* ---- channels ---- */

uint64_t ed_anim_chan_id(const char *path, uint32_t index);
/* "Rotation W", "X Location", "smile", "color [2]" */
void ed_anim_channel_label(const char *path, uint32_t index, char *out, size_t cap);
/* Group a channel is shown under: the bone name, "Shape Keys", "Object"
 * (or the descendant path), or the component. kind: 0 bone, 1 morph,
 * 2 object, 3 property. */
void ed_anim_channel_group(const char *path, char *out, size_t cap, int *kind);
/* Blender's per-index curve colours (X red, Y green, Z blue, W yellow). */
uint32_t ed_anim_index_color(uint32_t index);
uint32_t ed_anim_key_type_color(KlyKeyType t);

/* ---- documents and editing ---- */

EdAnimDoc *ed_anim_doc(EdAnim *a, uint64_t id);
EdAnimDoc *ed_anim_current_doc(EdAnim *a);
/* The current clip as edited (effective), NULL if none. */
const KlyClip *ed_anim_current_clip(const EdAnim *a);
const KlyChannel *ed_anim_find_channel(const KlyClip *c, uint64_t chan);
bool ed_anim_open(EdAnim *a, uint64_t clip);
/* Ensures a current clip exists for the selected entity (creating a new
 * project clip if needed); returns the document or NULL. */
EdAnimDoc *ed_anim_ensure_clip(EdAnim *a);
/* Whether event i of the current clip can be edited (not an imported
 * clip's own: a layer only adds events). */
bool ed_anim_event_editable(EdAnim *a, uint32_t event);
/* A new project clip assets/anim/<name>.kanim holding content (a fresh
 * GUID), one undo step; written with the documents. Returns its id. */
uint64_t ed_anim_add_clip(EdAnim *a, const char *name, const KlyClip *content);

void ed_anim_begin(EdAnim *a, const char *label);
void ed_anim_end(EdAnim *a);
/* Restores every document and the overrides to their state at the
 * outermost begin (drags re-apply their total delta each frame). */
void ed_anim_gesture_restore(EdAnim *a);
/* An edit session on the current document (NULL if none / not editable):
 * close pushes the result to the library. */
KlyClipEdit *ed_anim_edit_open(EdAnim *a);
void ed_anim_edit_close(EdAnim *a, KlyClipEdit *e);
/* Is the key at (chan, time) of the current clip stored in its layer? */
bool ed_anim_key_is_layer(EdAnim *a, uint64_t chan, float time);

/* Edits on the current clip (each one undo step unless inside begin/end). */
bool ed_anim_set_key_value(EdAnim *a, const char *path, uint32_t index, float time, float value, uint32_t flags);
bool ed_anim_delete_keys(EdAnim *a);
bool ed_anim_transform_keys(EdAnim *a, const EdKeyOrigVec *orig, float dt, float dv, float scale, float pivot, bool snap);
void ed_anim_copy_keys(EdAnim *a);
bool ed_anim_paste_keys(EdAnim *a, bool flipped);
bool ed_anim_set_interp(EdAnim *a, int interp, int easing);   /* -1 keeps */
bool ed_anim_set_handle_type(EdAnim *a, int side, KlyHandleType h); /* side -1 both */
bool ed_anim_set_key_type(EdAnim *a, KlyKeyType t);
bool ed_anim_set_extrapolation(EdAnim *a, uint64_t chan, KlyExtrapolation x);
bool ed_anim_set_mods(EdAnim *a, uint64_t chan, const KlyFCurveMod *mods, uint32_t count);
/* Inserts keys on the given channels at the cursor with their current
 * (evaluated) values. */
bool ed_anim_insert_on_channels(EdAnim *a, const EdAnimIdVec *chans);

/* ---- selection ---- */

bool ed_anim_key_selected(const EdAnim *a, uint64_t chan, float time);
void ed_anim_select_key(EdAnim *a, uint64_t chan, float time, bool add, bool toggle);
void ed_anim_select_clear(EdAnim *a);
void ed_anim_selected_origins(EdAnim *a, EdKeyOrigVec *out);
bool ed_anim_bone_selected(const EdAnim *a, uint32_t bone);

/* ---- preview and pose (ed_anim_core.c / ed_anim_pose.c) ---- */

/* The preview of the selected entity at the cursor (NULL if none). */
EdAnimPreview *ed_anim_preview(EdAnim *a);
/* The entity's matrix in active-zone space with the previewed transform. */
KlyMat4 ed_anim_entity_matrix(EdAnim *a, KlyEntity e);
void ed_anim_overrides_clear(EdAnim *a);
void ed_anim_override_bone(EdAnim *a, uint32_t bone, KlyTransform local);
void ed_anim_override_morph(EdAnim *a, uint32_t morph, float w);
/* Pose-mode changes not keyed yet (bones and shape keys): held while the
 * cursor moves, until keyed, discarded (ed_anim_overrides_clear), or the
 * clip or entity changes. */
uint32_t ed_anim_unkeyed_count(const EdAnim *a);
/* Keys every held change at the cursor (one undo step). */
bool ed_anim_key_unkeyed(EdAnim *a);
/* Keys the selected (or given) bones' loc / rot / scale (mask bits 1 2 4)
 * from the base pose at the cursor. */
bool ed_anim_key_bones(EdAnim *a, const uint32_t *bones, uint32_t count, uint32_t mask);
bool ed_anim_key_morph(EdAnim *a, uint32_t morph);
/* Reads the reflected field `path` ("Comp.field.sub") of an entity as
 * floats; returns the component count (0 if not keyable). */
uint32_t ed_anim_read_field(KlyEditor *ed, KlyEntity e, const char *comp, const char *field, float *out, uint32_t cap,
                            bool *discrete);

/* ---- panels ---- */

void ed_anim_panel(KlyEditor *ed, void *user);
void ed_anim_dope_panel(KlyEditor *ed, void *user);
void ed_anim_graph_panel(KlyEditor *ed, void *user);
void ed_anim_shapes_panel(KlyEditor *ed, void *user);

/* ---- shared widgets (ed_anim_widgets.c) ---- */

static inline float ed_tv_x(const EdTimeView *v, float t) { return v->x + (t - v->t0) * v->px_per_s; }
static inline float ed_tv_t(const EdTimeView *v, float x) { return v->t0 + (x - v->x) / v->px_per_s; }
static inline float ed_cv_y(const EdCurveView *v, float val) { return v->y + v->h - (val - v->v0) * v->px_per_v; }
static inline float ed_cv_v(const EdCurveView *v, float y) { return v->v0 + (v->y + v->h - y) / v->px_per_v; }
/* Ruler with frame numbers, the preview range and the cursor; click and
 * drag scrubs the shared cursor. Wheel zooms, middle drag pans. */
void ed_anim_ruler(EdAnim *a, EdTimeView *tv, float x, float y, float w, float h, const char *anchor);
/* Vertical frame grid and the cursor line over an area. */
void ed_anim_time_grid(EdAnim *a, const EdTimeView *tv, ImDrawList *dl, float y, float h);
void ed_anim_cursor_line(EdAnim *a, const EdTimeView *tv, ImDrawList *dl, float y, float h);
/* Wheel zoom / middle-drag pan of a time view while hovered. */
void ed_anim_time_view_input(EdTimeView *tv, bool hovered);
/* Frames the range [t0, t1] in the view. */
void ed_anim_time_view_fit(EdTimeView *tv, float t0, float t1);
void ed_anim_diamond(ImDrawList *dl, float x, float y, float r, uint32_t fill, uint32_t edge); /* packed ABGR */
bool ed_anim_point_in_poly(KlyVec2 p, const KlyVec2 *poly, uint32_t n);

/* ---- viewport hooks (ed_anim_pose.c) ---- */

/* Pose mode input on the viewport; true when it consumed the mouse. */
bool ed_anim_viewport_input(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, float mx, float my);
void ed_anim_viewport_overlay(KlyEditor *ed, void *draw_list);
/* The previewed transform of an entity (the clip's object channels at
 * the cursor); false leaves *t unchanged. */
bool ed_anim_preview_transform(KlyEditor *ed, KlyEntity e, KlyTransform *t);
bool ed_anim_pose_active(const KlyEditor *ed);
/* Adds an entity's skinned mesh to the frame's scene (palette from the
 * preview pose for the edited entity, the rest pose otherwise); false if it
 * has none the library knows. *bounds: its rest bounds, mesh space. */
bool ed_anim_scene_skin(KlyEditor *ed, KlyEntity e, KlyMat4 object, uint32_t zone, bool selected, KlyAabb *bounds);
/* Timelines (ed_anim_timeline.c). */
void ed_anim_timeline_load(EdAnim *a);
void ed_anim_timeline_free(EdAnim *a);
bool ed_anim_timeline_save(EdAnim *a);
void ed_anim_timeline_panel(KlyEditor *ed, void *user);
EdTimelineDoc *ed_anim_timeline_doc(EdAnim *a, uint64_t guid);
/* The camera track's camera at the cursor (entity GUID, 0 = none) in the
 * open timeline, resolved through the selected director's bindings. */
uint64_t ed_anim_timeline_camera(EdAnim *a);

/* Rig setups (ed_anim_rig.c): the Rig Setup panel, saving, and an edit of
 * the selected rig's setup as one undo step (fn returns whether it changed
 * it; the panel must have loaded the setup). */
void ed_anim_rig_panel(KlyEditor *ed, void *user);
bool ed_anim_rig_save(EdAnim *a);
void ed_anim_rig_free(EdAnim *a);
bool ed_anim_rig_edit(KlyEditor *ed, const char *label, bool (*fn)(KlyRigSetup *s, void *user), void *user);
/* The panel's entity picker for external target `index` (slots added up to
 * it): names it by the entity's GUID ("@0x.."; 0 clears it), one undo
 * step. False when the entity has no GUID. And the entity a target's name
 * names in the scene (GUID or descendant path of the rig). */
bool ed_anim_rig_pick_target(KlyEditor *ed, uint32_t index, KlyEntity e);
KlyEntity ed_anim_rig_target_entity(KlyEditor *ed, uint32_t index);

/* Splines (ed_anim_spline.c): .kspline documents edited in the viewport
 * and the Splines panel, published to the library on every change. */
void ed_anim_spline_load(EdAnim *a);
void ed_anim_spline_free(EdAnim *a);
bool ed_anim_spline_save(EdAnim *a);
EdSplineDoc *ed_anim_spline_doc(EdAnim *a, uint64_t guid);
void ed_anim_splines_panel(KlyEditor *ed, void *user);
void ed_anim_spline_overlay(KlyEditor *ed, void *draw_list);
/* Spline point editing on the viewport; true when it consumed the mouse. */
bool ed_anim_spline_viewport_input(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, float mx, float my);
bool ed_anim_spline_delete_focused(KlyEditor *ed);
bool ed_anim_spline_holds(EdAnim *a, const char *abs, bool *dirty);
bool ed_anim_spline_reload(EdAnim *a, const char *abs);
uint32_t ed_anim_spline_unsaved(EdAnim *a, void (*name)(KlyEditor *, KlyStrBuf *, const char *), KlyStrBuf *names);
void ed_anim_spline_mark_unsaved(EdAnim *a, const char *abs);

/* Cameras (ed_anim_camera.c): gizmos for virtual cameras, look-through. */
void ed_anim_camera_overlay(KlyEditor *ed, void *draw_list);
void ed_anim_camera_update(KlyEditor *ed);
void ed_anim_cameras_panel(KlyEditor *ed, void *user);

/* Animation graphs (ed_anim_graphed.c): .kgraph editing in the Graph panel,
 * compile and diagnostics, a private preview world for live debugging. */
void ed_anim_graph_preview_free(EdAnim *a);
void ed_anim_graph_preview_update(KlyEditor *ed, float dt);
/* The preview world's pose for the edited entity (bones and morphs by
 * name) into base; false when no graph preview runs. */
bool ed_anim_graph_preview_pose(EdAnim *a, KlyPose *base, KlyRig *rig);
void ed_anim_graphs_panel(KlyEditor *ed, void *user);
bool ed_anim_graphs_save(KlyEditor *ed);

/* Delete while a key editor has focus deletes keys, not the entity. */
bool ed_anim_delete_focused(KlyEditor *ed);
/* Del with the Timeline focused: deletes its selected clip, signal or track. */
bool ed_anim_timeline_delete_focused(KlyEditor *ed);

/* Inspector "key this field" (ed_inspector.c): state of the key icon of
 * a field of the selected entity: 0 not animated, 1 animated, 2 keyed at
 * the cursor. */
int ed_anim_field_state(KlyEditor *ed, KlyEntity e, const char *comp, const char *field);
/* Candidates for the animation library references the asset picker can't
 * name (KlyAnimPlayer.clip, KlyAnimRig.skeleton, KlySkinnedMesh.mesh). */
bool ed_anim_ref_source(KlyEditor *ed, const char *comp, const char *field, KuiPickSource *out);
bool ed_anim_key_field(KlyEditor *ed, KlyEntity e, const char *comp, const char *field);

#endif
