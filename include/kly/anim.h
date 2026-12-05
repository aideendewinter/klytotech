/* Klytotech — animation: the library of animation data and its ECS layer.
 *
 * Headers of the animation module:
 *   anim_curve.h  f-curves (Blender evaluation: interpolation, easing,
 *                 handles, extrapolation, modifiers)
 *   anim_clip.h   clips (.kanim), channels and data paths, events, markers,
 *                 vertex caches, flipbooks, override layers, clip editing
 *   anim_mesh.h   skeletons, skins, morph targets (the deformable-mesh data
 *                 contract), CPU deformation reference
 *   anim_pose.h   rigs, poses, binding and sampling, blending, masks, root
 *                 motion, constraints and IK, drivers, splines
 *   anim_gpu.h    compute skinning and morphs feeding the renderer
 *   anim_graph.h  animation graphs (state machines, blend trees, layers),
 *                 the `animation` .kgraph type, the KlyAnimator component
 *   anim.h        this file: KlyAnimLibrary and the ECS components/systems
 *
 * KlyAnimLibrary holds skeletons, deformable meshes, clips (sources and
 * their override layers), rig setups and splines by 64-bit id (asset GUIDs
 * or ids derived from them). kly_anim_library_import_model turns a cooked
 * model (assets.h) into one skeleton of its node hierarchy (glTF joints are
 * nodes), one KlyAnimMesh per mesh (skinned to the joints of the node's
 * skin, or rigidly bound to its node) and one read-only clip per glTF
 * animation (TRS channels -> bone channels, weights -> morph channels;
 * step / linear / cubic-spline samplers -> constant / linear / bezier keys
 * with exact Hermite handles). A layer (clip with `source`) added before or
 * after its source is applied whenever the source is (re)imported.
 *
 * ECS layer (KlyAnim). Components:
 *   KlyAnimRig      the entity owns a pose: skeleton id (0 = no bones),
 *                   rig setup id (constraints, drivers); the setup's
 *                   first-evaluation captures (saved with it)
 *   KlyAnimPlayer   plays one clip on the rig: time, speed, loop, playing;
 *                   root-motion flags; loop count and finished (read-only)
 *   KlyAnimator     (anim_graph.h) evaluates an animation graph instead of
 *                   a player's clip: parameters, per-layer state
 *   KlySkinnedMesh  a deformable mesh drawn with a rig's pose
 *   KlyVisibility   animated visibility
 *   KlyFlipbook     the current flipbook frame (mesh / material / image)
 *   KlyFollowPath   places the entity along a spline (offset animatable)
 *
 * Tick placement. kly_anim_create registers "Anim.tick" in PreUpdate (main
 * thread; game systems in Update see this tick's poses and events):
 *   1. players advance on simulation time (dt * speed), loop or clamp, and
 *      collect the events they cross, in playback order;
 *   2. per entity, in parallel over the job system: reset the pose, sample
 *      the clip (or evaluate the animator), the overlays set for this tick
 *      (timeline tracks), root motion, drivers, constraints (world space =
 *      the rig entity's KlyTransform, follow-path splines from the setup),
 *      model-space matrices. Driver variables that read entities (their
 *      reflected properties and transforms, by descendant path or
 *      "@<guid>") are read first (a property the rig animates itself reads
 *      its new value from the pose);
 *   3. written to the ECS in the same job: player state, root motion
 *      (applied to KlyTransform), property / transform / visibility /
 *      flipbook channels; events are kept per rig and come out in entity
 *      order. A rig whose writes overlap another rig's of its level, or
 *      that adds a component (a visibility or flipbook channel on an entity
 *      without one), writes on the main thread after the level's jobs, in
 *      entity order; the result is the one a sequential pass in entity
 *      order gives.
 * Driver chains: a rig whose driver variables (or world matrix) read bytes
 * of a component another rig writes this tick (a channel's slot, root
 * motion, its player or animator) runs steps 2-3 after that rig has
 * written, so a chain of drivers across entities settles within one tick.
 * Dependencies are per field (a variable reading a lamp's colour doesn't
 * wait for a rig writing its intensity). What a rig writes is known before
 * sampling from its clips' channel lists: the player's clip, every clip of
 * an animator's graph (the union over its states, conservatively), this
 * tick's overlays and its drivers' targets; a transform slot writes the
 * position and scale floats and the rotation those key (a clip keying only
 * a rotation doesn't make readers of the position wait), an Euler slot the
 * rotation, root motion the position and rotation, a driven rig (game code
 * sets its pose) everything its slots name. Rigs
 * run in dependency levels (a topological order of that graph, ties in
 * entity order), each level one parallel pass; the next level reads its
 * inputs after it (follow-path entities are placed between levels).
 * Without chains everything is level 0, the plain entity order. A cycle (a
 * strongly connected group of rigs) is broken at its lowest rig in entity
 * order, which then reads its cycle partners' values from the start of the
 * tick (still after the rigs outside the cycle it reads;
 * kly_anim_driver_cycles, logged once): a feedback loop takes one tick per
 * round trip, the same on any number of threads.
 * Everything in 1-3 is simulation state: deterministic for any number of
 * threads (kly_anim_state_hash), saved through the reflected components
 * (player time, loops, animator layers, first-evaluation captures); poses
 * are derived from them. What a rig keeps outside its components goes in
 * the save's animation chunk (kly_anim_attach_save): its property slots
 * with their rest values (what overlays blend from and leave behind,
 * captured from the entity's values when a slot first binds), whether it
 * has been evaluated yet, game code's settings (driven, morph overrides,
 * targets, a driven rig's pose) and the overlays queued for the next tick.
 * A load drops every rig state and applies the saved ones as the rigs bind
 * again in the next tick, so a game saved mid-cutscene continues exactly.
 * The chunk also keeps every rig's pose and the previous tick's
 * (presentation): frames drawn between the load and that tick present the
 * skinned meshes from them (kly_anim_present), and the tick's frames blend
 * from the saved pose, the same bytes the run that saved would show.
 *
 * Presentation. kly_anim_present(alpha) interpolates every rig's pose
 * between the previous and the current tick (render frames between ticks)
 * into model-space matrices and skinning palettes; it never writes
 * simulation state.
 *
 * Ragdoll-ready: kly_anim_bone_model / kly_anim_set_bone_model read and
 * write a rig's model-space bone matrices; with kly_anim_set_driven
 * (entity, true) sampling is skipped and the pose stays what was written
 * (physics drives it), presentation still interpolates. */
#ifndef KLY_ANIM_H
#define KLY_ANIM_H

#include "anim_clip.h"
#include "anim_curve.h"
#include "anim_mesh.h"
#include "anim_pose.h"
#include "assets.h"
#include "ecs.h"
#include "job.h"
#include "save.h"

KLY_EXTERN_C_BEGIN

/* ---- library --------------------------------------------------------------- */

typedef struct KlyAnimLibrary KlyAnimLibrary;

KlyAnimLibrary *kly_anim_library_create(void);
void kly_anim_library_destroy(KlyAnimLibrary *lib);
/* Changes whenever content changes (players rebind lazily). */
uint64_t kly_anim_library_generation(const KlyAnimLibrary *lib);

/* The library takes ownership; an existing id is replaced. */
void kly_anim_library_add_skeleton(KlyAnimLibrary *lib, uint64_t id, KlySkeleton *s);
void kly_anim_library_add_mesh(KlyAnimLibrary *lib, uint64_t id, KlyAnimMesh *m);
/* A re-bake of the mesh under id: assigned to the one there in place when
 * the topology allows (kly_anim_mesh_assign: the same address, no new
 * generation, so no rig rebinds), else added (replacing it). The library
 * takes m either way. Returns true when it was assigned in place. */
bool kly_anim_library_update_mesh(KlyAnimLibrary *lib, uint64_t id, KlyAnimMesh *m);
void kly_anim_library_add_spline(KlyAnimLibrary *lib, uint64_t id, KlySpline *s);
void kly_anim_library_add_setup(KlyAnimLibrary *lib, uint64_t id, KlyRigSetup *setup); /* moved in */
/* A rig setup as text (a `rig` node, bone names unresolved) for a library
 * skeleton: resolved now if the skeleton is there, else when it is added,
 * and again whenever it is replaced (re-imports). False (message in err)
 * if it resolves now and is invalid. An explicit add_setup of the id drops
 * the text. */
bool kly_anim_library_add_setup_kdl(KlyAnimLibrary *lib, uint64_t id, uint64_t skeleton, const KlyKdlNode *rig,
                                    KlyStrBuf *err);
/* Copies the clip. A clip with `source` is a layer: the effective clip of
 * its source is rebuilt. */
void kly_anim_library_add_clip(KlyAnimLibrary *lib, const KlyClip *clip);
bool kly_anim_library_remove_clip(KlyAnimLibrary *lib, uint64_t id);
/* Loads every .kanim (clips, rig setups), .kgraph (animation graphs,
 * anim_graph.h) and .kspline under dir (recursive, sorted by path).
 * Returns the count. Graph ids are their asset GUIDs (.kmeta), else
 * kly_anim_asset_id of the path under dir. Rig setups are `rig` nodes at
 * the top of a .kanim or inside its `kanim`: `rig id=0x.. skeleton=0x..
 * { ... }` (kly_rig_setup_read_kdl's content); without an id the first one
 * takes the file's id and later ones that id hashed with their index;
 * they resolve against their skeleton when it is in the library
 * (kly_anim_library_add_setup_kdl). */
uint32_t kly_anim_library_load_dir(KlyAnimLibrary *lib, const char *dir);
/* load_dir without some kinds: KLY_ANIM_LOAD_* bits to skip (the runtime
 * loads cooked animation graphs from the asset database instead). */
enum { KLY_ANIM_LOAD_SKIP_GRAPHS = 1u << 0 };
uint32_t kly_anim_library_load_dir_ex(KlyAnimLibrary *lib, const char *dir, uint32_t skip);

/* Splines as files (.kspline):
 *   kspline version=1 guid=0x51 type="catmull_rom" closed=#false {
 *       point 0.0 1.5 4.0
 *       point 2.0 1.5 2.0 tilt=0.1
 *   }
 * type: polyline, catmull_rom, bezier (anchors and handles as points:
 * anchor, its out handle, the next anchor's in handle, the next anchor...;
 * 3n + 1 points open, 3n closed, the last anchor's out and the first's in
 * handle closing the loop). A point may carry tilt= (radians; on a bezier's
 * anchors) and, on a bezier's anchors, handle="auto" / "aligned" / "free"
 * (how editors keep its handles; the curve itself only reads the points).
 * NULL (message in err) on bad input. */
KlySpline *kly_spline_read_kdl(const KlyKdlNode *n, uint64_t *guid, KlyStrBuf *err);

/* A spline as editors hold it: anchors with their handles, tilt and handle
 * mode, written back as the .kspline above (written deterministically:
 * same data, same bytes). */
typedef enum KlySplineHandle {
    KLY_SPLINE_HANDLE_AUTO,      /* smooth, from the neighbours (kly_spline_data_update) */
    KLY_SPLINE_HANDLE_ALIGNED,   /* the two handles stay opposite, each keeping its length */
    KLY_SPLINE_HANDLE_FREE,      /* independent */
    KLY_SPLINE_HANDLE_COUNT,
} KlySplineHandle;

typedef struct KlySplinePoint {
    KlyVec3 pos;
    KlyVec3 in, out;             /* bezier handles, relative to pos (unused by the other types) */
    float tilt;                  /* radians */
    uint32_t handle;             /* KlySplineHandle */
} KlySplinePoint;

typedef struct KlySplineData {
    uint64_t guid;
    uint32_t type;               /* KlySplineType */
    bool closed;
    KlyVec(KlySplinePoint) points;
} KlySplineData;

void kly_spline_data_init(KlySplineData *s, uint32_t type);
void kly_spline_data_free(KlySplineData *s);
void kly_spline_data_copy(KlySplineData *dst, const KlySplineData *src);
bool kly_spline_data_equal(const KlySplineData *a, const KlySplineData *b);
/* out is initialised either way (free it). */
bool kly_spline_data_read_kdl(const KlyKdlNode *n, KlySplineData *out, KlyStrBuf *err);
void kly_spline_data_write_kdl(const KlySplineData *s, KlyKdlDoc *doc, KlyKdlNode *parent);
void kly_spline_data_to_text(const KlySplineData *s, KlyStrBuf *out);
bool kly_spline_data_load(const char *path, KlySplineData *out);
bool kly_spline_data_save(const KlySplineData *s, const char *path);
/* Recomputes the handles of auto anchors (Catmull-Rom tangents: a third of
 * the distance to each neighbour, along the line between the neighbours)
 * and turns aligned anchors' `in` opposite their `out`. Call after moving
 * anchors. */
void kly_spline_data_update(KlySplineData *s);
/* The evaluable curve (NULL below 2 anchors). */
KlySpline *kly_spline_data_build(const KlySplineData *s);
/* Segments as the curve lays them out (segment i runs from anchor i to
 * anchor i + 1; closed: the last one back to anchor 0) and a point on one
 * at its own parameter t in [0, 1] (editors: drawing, inserting points). */
uint32_t kly_spline_data_segments(const KlySplineData *s);
KlyVec3 kly_spline_data_eval_segment(const KlySplineData *s, uint32_t segment, float t);

const KlySkeleton *kly_anim_library_skeleton(const KlyAnimLibrary *lib, uint64_t id);
const KlyAnimMesh *kly_anim_library_mesh(const KlyAnimLibrary *lib, uint64_t id);
/* Rest positions of the mesh under id edited in place
 * (kly_anim_mesh_set_positions: no new generation). False without one. */
bool kly_anim_library_set_mesh_positions(KlyAnimLibrary *lib, uint64_t id, const uint32_t *indices, const KlyVec3 *positions,
                                         uint32_t count);
const KlySpline *kly_anim_library_spline(const KlyAnimLibrary *lib, uint64_t id);
/* Splines in the order they were first added (pickers), and the path of
 * the .kspline a spline was loaded from (relative to the loaded dir; NULL
 * for splines added in code). */
uint32_t kly_anim_library_spline_count(const KlyAnimLibrary *lib);
uint64_t kly_anim_library_spline_id_at(const KlyAnimLibrary *lib, uint32_t i);
const char *kly_anim_library_spline_name(const KlyAnimLibrary *lib, uint64_t id);
const KlyRigSetup *kly_anim_library_setup(const KlyAnimLibrary *lib, uint64_t id);
/* The .kanim load_dir read a rig setup from (editors write it back there)
 * and which of the file's `rig` nodes it was (top level first, then those
 * inside `kanim`, in order); false if it didn't come from a file. */
bool kly_anim_library_setup_file(const KlyAnimLibrary *lib, uint64_t id, const char **path, uint32_t *ordinal);
/* The effective clip (source with its layer applied), or the clip as added. */
const KlyClip *kly_anim_library_clip(const KlyAnimLibrary *lib, uint64_t id);
/* The clip as added (no layer applied) and its layer, if any. */
const KlyClip *kly_anim_library_clip_source(const KlyAnimLibrary *lib, uint64_t id);
const KlyClip *kly_anim_library_clip_layer(const KlyAnimLibrary *lib, uint64_t source_id);
uint32_t kly_anim_library_clip_count(const KlyAnimLibrary *lib);
const KlyClip *kly_anim_library_clip_at(const KlyAnimLibrary *lib, uint32_t i); /* insertion order */

/* Ids of imported data, derived from the model's GUID. */
uint64_t kly_anim_model_skeleton_id(uint64_t model_guid);
uint64_t kly_anim_model_clip_id(uint64_t model_guid, uint32_t animation_index);
/* Imports skeleton, meshes and clips of a cooked model (see above).
 * Returns the number of clips imported. */
uint32_t kly_anim_library_import_model(KlyAnimLibrary *lib, const KlyModelView *model, uint64_t model_guid);

/* ---- components ------------------------------------------------------------- */

/* captured: per constraint of the setup, the length limit distance and
 * stretch-to recorded on their first evaluation (NaN = none yet);
 * captured_setup: the setup they belong to (a new setup starts over). */
#define KLY_ANIM_RIG_FIELDS(F)              \
    F(uint64_t, skeleton, KLY_ASSET_REF_OF("@skeleton")) \
    F(uint64_t, setup, KLY_ASSET_REF)       \
    F(KlyVec(float), captured, KLY_READ_ONLY) \
    F(uint64_t, captured_setup, KLY_HIDDEN)
KLY_COMPONENT(KlyAnimRig, KLY_ANIM_RIG_FIELDS)


#define KLY_ANIM_PLAYER_FIELDS(F)                                \
    F(uint64_t, clip, KLY_ASSET_REF_OF("@clip"))                 \
    F(float, time, KLY_UNITS("s"))                               \
    F(float, speed, KLY_RANGE(-100.0, 100.0))                    \
    F(bool, playing, KLY_NONE)                                   \
    F(bool, loop, KLY_NONE)                                      \
    F(uint32_t, root_motion, KLY_ENUM("None Horizontal Vertical Horizontal+vertical Turn Horizontal+turn Vertical+turn All")) \
    F(int32_t, root_bone, KLY_NONE)                              \
    F(int32_t, loops, KLY_READ_ONLY)                             \
    F(bool, finished, KLY_READ_ONLY)
KLY_COMPONENT(KlyAnimPlayer, KLY_ANIM_PLAYER_FIELDS)

/* mesh: a library mesh id (kly_anim_mesh_id(model, index) for imported
 * ones); rig: the entity whose KlyAnimRig poses it (0 = this entity);
 * material: a shader-graph material (.kmat) drawn on every submesh instead
 * of the mesh's own (0 = the model's materials, or those its glTF
 * materials name in their extras). */
#define KLY_SKINNED_MESH_FIELDS(F)          \
    F(uint64_t, mesh, KLY_ASSET_REF_OF("@skinned_mesh")) \
    F(uint64_t, rig, KLY_ENTITY_REF)        \
    F(bool, dual_quaternion, KLY_NONE)      \
    F(uint64_t, material, KLY_ASSET_REF_OF("kmat"))
KLY_COMPONENT(KlySkinnedMesh, KLY_SKINNED_MESH_FIELDS)

#define KLY_VISIBILITY_FIELDS(F) F(bool, visible, KLY_NONE)
KLY_COMPONENT(KlyVisibility, KLY_VISIBILITY_FIELDS)

#define KLY_FLIPBOOK_FIELDS(F)              \
    F(uint32_t, frame, KLY_NONE)            \
    F(uint64_t, model, KLY_ASSET_REF_OF("model")) \
    F(uint32_t, mesh, KLY_NONE)             \
    F(uint64_t, material, KLY_ASSET_REF_OF("kmat")) \
    F(uint64_t, image, KLY_ASSET_REF_OF("image"))
KLY_COMPONENT(KlyFlipbook, KLY_FLIPBOOK_FIELDS)

/* offset in [0, 1] along the spline's length; follow: orient the entity's
 * -Z along the path with +Y towards the spline's up. Written to KlyTransform
 * each tick (spline points are in the entity's zone space). */
#define KLY_FOLLOW_PATH_FIELDS(F)           \
    F(uint64_t, spline, KLY_ASSET_REF_OF("kspline")) \
    F(float, offset, KLY_RANGE(0.0, 1.0))   \
    F(bool, follow, KLY_NONE)
KLY_COMPONENT(KlyFollowPath, KLY_FOLLOW_PATH_FIELDS)

/* ---- system -------------------------------------------------------------------- */

typedef struct KlyAnim KlyAnim;

typedef struct KlyAnimDesc {
    KlyEcs *ecs;
    KlyJobSystem *jobs;          /* NULL = sample on the calling thread */
    KlyAnimLibrary *library;     /* not owned */
    uint32_t grain;              /* entities per job; 0 = 16 */
    bool no_system;              /* don't register Anim.tick (call kly_anim_tick yourself) */
} KlyAnimDesc;

/* Registers the components (idempotent) and the Anim.tick system. */
KlyAnim *kly_anim_create(const KlyAnimDesc *desc);
void kly_anim_destroy(KlyAnim *a);
void kly_anim_register_components(KlyEcs *ecs);

/* Registers the save's KLY_SAVE_CHUNK_ANIM chunk (rig state outside the
 * components, see above; a file without it drops the rig states, like a
 * fresh runtime). NULL detaches (before destroying the save). */
#define KLY_SAVE_CHUNK_ANIM KLY_SAVE_FOURCC('A', 'N', 'I', 'M')
bool kly_anim_attach_save(KlyAnim *a, KlySave *save);
KlyAnimLibrary *kly_anim_library(const KlyAnim *a);

/* One simulation step (what Anim.tick runs). */
void kly_anim_tick(KlyAnim *a, float dt);

typedef struct KlyAnimEvent {
    KlyEntity entity;
    uint64_t clip;
    const char *name;            /* valid until the next tick */
    const char *payload;
    float value, time;
    float weight;                /* the clip's weight in the pose (1 for players) */
} KlyAnimEvent;

/* Events fired in the last tick: entity order, then playback order. */
const KlyAnimEvent *kly_anim_events(const KlyAnim *a, uint32_t *count);
/* Root motion applied to e in the last tick (identity if none). */
KlyTransform kly_anim_root_motion(const KlyAnim *a, KlyEntity e);

/* Simulation pose of a rig (this tick), NULL if e has no rig state yet. */
const KlyPose *kly_anim_pose(const KlyAnim *a, KlyEntity e);
const KlyRig *kly_anim_rig(const KlyAnim *a, KlyEntity e);
/* Model-space bone matrices of this tick's pose (bone_count entries). */
const KlyMat4 *kly_anim_bone_models(const KlyAnim *a, KlyEntity e, uint32_t *count);
bool kly_anim_bone_model(const KlyAnim *a, KlyEntity e, uint32_t bone, KlyMat4 *out);
bool kly_anim_set_bone_model(KlyAnim *a, KlyEntity e, uint32_t bone, KlyMat4 m);
/* Driven externally (ragdoll): sampling and constraints are skipped. */
void kly_anim_set_driven(KlyAnim *a, KlyEntity e, bool driven);
/* Morph weight override by name (NaN clears it); applied after sampling. */
bool kly_anim_set_morph(KlyAnim *a, KlyEntity e, const char *name, float weight);
/* External constraint targets of a rig setup (by index), rig model space.
 * A target the setup names (KlyRigSetup.targets: a descendant path or
 * "@<guid>", like driver variables) follows that entity's KlyTransform
 * every tick instead (read after the rigs that write it, like driver
 * inputs); this sets the others, which keep the value until set again. */
bool kly_anim_set_target(KlyAnim *a, KlyEntity e, uint32_t index, KlyMat4 m);

/* Overlays: clips blended over a rig's own pose (its player or animator)
 * for the next tick only, used by timeline animation and property tracks.
 * An overlay mixes its clips by their weights (normalised when they sum
 * past 1, otherwise the rest of the weight stays with the pose below),
 * then blends that over the pose with `weight` (override), or adds it
 * relative to each clip's first frame (additive). Overlays apply in slot
 * order after the pose is sampled and before drivers and constraints;
 * their clips fire no events. An entity with overlays but no rig gets a
 * property-only rig (reflected fields, transforms, visibility). Set them
 * every tick, before kly_anim_tick (the timeline runs first in PreUpdate).
 * Clip times are clamped to each clip's range. */
typedef struct KlyAnimOverlayClip {
    uint64_t clip;
    float time;
    float weight;
} KlyAnimOverlayClip;
#define KLY_ANIM_MAX_OVERLAY_CLIPS 8u
bool kly_anim_set_overlay(KlyAnim *a, KlyEntity e, uint32_t slot, float weight, bool additive,
                          const KlyAnimOverlayClip *clips, uint32_t count);
/* Drops the pending overlays of every entity. */
void kly_anim_clear_overlays(KlyAnim *a);

/* Registers Anim.tick now (with KlyAnimDesc.no_system, to place it after
 * systems registered first in PreUpdate: the runtime's timeline). */
void kly_anim_register_system(KlyAnim *a);

/* Presentation: interpolate every rig between the previous and current
 * tick (alpha in [0, 1], kly_runtime_alpha) and build skinning palettes. */
void kly_anim_present(KlyAnim *a, float alpha);
/* Presentation model-space bone matrices (after kly_anim_present). */
const KlyMat4 *kly_anim_present_models(const KlyAnim *a, KlyEntity e, uint32_t *count);
/* Palette of a skinned-mesh entity (joint_count matrices, mesh space ->
 * the rig entity's local space) and its morph weights, after present. */
const KlyMat4 *kly_anim_palette_of(const KlyAnim *a, KlyEntity mesh_entity, uint32_t *count);
const float *kly_anim_morphs_of(const KlyAnim *a, KlyEntity mesh_entity, uint32_t *count);

/* A rig setup's inputs as Anim.tick gathers them, for tools evaluating a
 * rig outside the tick (the editor's pose preview) through
 * kly_rig_setup_eval: the world matrix (the entity's KlyTransform), the
 * follow-path splines from the library, the first-evaluation captures
 * (from its KlyAnimRig when they are the setup's, else NaN; kept across
 * calls with the same io, so they capture once) and every driver
 * variable's entity input and every named external target, read from
 * `ecs` with the tick's own readers (a target whose name names no entity
 * is identity, as on a rig nobody set it on).
 * Main thread. */
typedef struct KlyRigSetupInputs {
    KlyMat4 world;
    KlyVec(KlyDriverInput) inputs;
    KlyVec(const KlySpline *) splines;
    KlyVec(float) captured;
    KlyVec(KlyMat4) targets; /* external targets: named ones from their entities, else identity */
} KlyRigSetupInputs;
void kly_rig_setup_inputs(KlyEcs *ecs, const KlyAnimLibrary *lib, KlyEntity e, const KlyRigSetup *setup,
                          KlyRigSetupInputs *io);
KlyRigSetupEnv kly_rig_setup_inputs_env(const KlyRigSetupInputs *io);
void kly_rig_setup_inputs_free(KlyRigSetupInputs *io);

/* Driver chains (see the tick placement above): rigs whose driver inputs
 * were cut to break a dependency cycle in the last tick (in the order the
 * cycles were broken; each is also logged once), and how many dependency
 * levels the last tick evaluated (1 without chains). */
const KlyEntity *kly_anim_driver_cycles(const KlyAnim *a, uint32_t *count);
uint32_t kly_anim_driver_levels(const KlyAnim *a);

/* Hash of every rig's simulation pose, player state and events (entity
 * order): equal across runs and thread counts. */
uint64_t kly_anim_state_hash(const KlyAnim *a);
uint32_t kly_anim_rig_count(const KlyAnim *a);

KLY_EXTERN_C_END

#endif
