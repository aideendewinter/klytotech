/* Klytotech — rigs, poses, clip binding, blending, constraints, drivers.
 *
 * The evaluation pipeline for one animated entity:
 *
 *   KlyRig        a skeleton (optional), the morph target names and a table
 *                 of property slots (paths of non-bone channels: object
 *                 transforms, reflected fields, visibility, flipbook).
 *   KlyClipBinding  a clip bound to a rig: each channel resolved once to a
 *                 bone component, morph or property slot. Shared by every
 *                 instance of that rig; immutable, any thread.
 *   KlyPose       local bone transforms + morph weights + property values,
 *                 with per-slot "written" flags. Sampling a binding writes
 *                 the channels it has; blending combines poses (override
 *                 with weights, additive against a reference pose) under
 *                 masks (per bone / morph / property).
 *   constraints   KlyConstraint list evaluated in order on model-space bone
 *                 transforms (IK, copy/limit, track, stretch, child-of,
 *                 follow-path), each with an influence, in world, pose,
 *                 local, rest-local or custom space.
 *   drivers       small deterministic expressions over other properties
 *                 (pose channels, or entity properties the ECS layer reads
 *                 for them), writing into pose slots or entity properties.
 *
 * Bone channels are absolute parent-relative transforms (glTF's); Blender's
 * pose channels are relative to each bone's rest. kly_bone_channel_to_local
 * and kly_clip_convert_rest convert between the two (importers).
 *
 * Everything here is pure data + functions: no ECS, no globals, no
 * allocation while sampling (bindings and poses are allocated up front),
 * so the ECS layer (anim.h) can sample many entities on job threads and
 * merge results in entity order. Model-space bone matrices are what
 * physics (ragdolls) and rendering read and write. */
#ifndef KLY_ANIM_POSE_H
#define KLY_ANIM_POSE_H

#include "anim_clip.h"
#include "anim_mesh.h"

KLY_EXTERN_C_BEGIN

/* ---- rigs -------------------------------------------------------------------- */

typedef enum KlySlotKind {
    KLY_SLOT_PROPERTY,     /* a reflected field component (path + index) */
    KLY_SLOT_TRANSFORM,    /* object transform of the entity or a descendant: 10 floats
                            * (pos 3, rot 4, scale 3), written per component */
    KLY_SLOT_EULER,        /* object euler rotation (3 floats), combined into the transform */
    KLY_SLOT_VISIBLE,
    KLY_SLOT_FLIPBOOK,
} KlySlotKind;

/* A property slot: one float per (path, index). Transform slots cover the
 * whole transform of their target (entity_path). */
typedef struct KlySlot {
    const char *path;      /* interned full path */
    const char *entity_path; /* interned descendant path ("" = the entity itself) */
    const char *property;  /* interned property part ("KlyTransform.pos", "Light.color") */
    uint32_t index;
    uint32_t kind;         /* KlySlotKind */
    uint32_t first;        /* first float in KlyPose.props */
    uint32_t width;        /* floats (1, or 10 / 3 for transform / euler slots) */
    uint32_t rotation_mode;
    bool discrete;         /* bool / int target: blends step at 0.5 */
} KlySlot;

typedef struct KlyRig KlyRig;

typedef struct KlyRigDesc {
    const KlySkeleton *skeleton;   /* may be NULL (props / morphs only) */
    const char *const *morph_names;
    uint32_t morph_count;
} KlyRigDesc;

KlyRig *kly_rig_create(const KlyRigDesc *desc);
void kly_rig_destroy(KlyRig *r);
const KlySkeleton *kly_rig_skeleton(const KlyRig *r);
uint32_t kly_rig_bone_count(const KlyRig *r);
uint32_t kly_rig_morph_count(const KlyRig *r);
const char *kly_rig_morph_name(const KlyRig *r, uint32_t i);
int32_t kly_rig_find_morph(const KlyRig *r, const char *name);
/* Adds a morph name (meshes bound later add theirs); returns its index. */
uint32_t kly_rig_add_morph(KlyRig *r, const char *name);
uint32_t kly_rig_slot_count(const KlyRig *r);
const KlySlot *kly_rig_slot(const KlyRig *r, uint32_t i);
/* Finds or adds the slot of a channel path (not bone / morph paths).
 * Returns the slot index, or -1 for paths that don't parse. */
int32_t kly_rig_slot_for(KlyRig *r, const char *path, uint32_t index, uint32_t rotation_mode);
/* Floats needed in KlyPose.props for the current slots. */
uint32_t kly_rig_prop_count(const KlyRig *r);
/* Rest values of property slots (transform slots: identity, others 0); set
 * by the ECS layer from the entity's current values when it binds. */
void kly_rig_set_prop_rest(KlyRig *r, uint32_t first, const float *values, uint32_t count);
const float *kly_rig_prop_rest(const KlyRig *r);

/* ---- data paths ---------------------------------------------------------------- */

typedef enum KlyPathKind {
    KLY_PATH_INVALID,
    KLY_PATH_BONE,         /* bone:<name>.<prop> */
    KLY_PATH_MORPH,        /* morph:<name> */
    KLY_PATH_TRANSFORM,    /* [entity:]loc|rot|scale or KlyTransform.pos|rot|scale */
    KLY_PATH_EULER,        /* [entity:]euler */
    KLY_PATH_VISIBLE,      /* [entity:]visible */
    KLY_PATH_FLIPBOOK,     /* [entity:]flipbook */
    KLY_PATH_PROPERTY,     /* [entity:]Component.field... */
} KlyPathKind;

typedef enum KlyBoneProp {
    KLY_BONE_LOC,
    KLY_BONE_ROT,          /* quaternion x y z w */
    KLY_BONE_EULER,
    KLY_BONE_AXIS_ANGLE,   /* angle, x, y, z */
    KLY_BONE_SCALE,
} KlyBoneProp;

typedef struct KlyPathInfo {
    KlyPathKind kind;
    KlyStr entity;         /* descendant path, empty for the entity itself */
    KlyStr name;           /* bone or morph name, or "Component.field..." */
    uint32_t bone_prop;    /* KlyBoneProp (bones), or 0 pos / 1 rot / 2 scale (transforms) */
} KlyPathInfo;

/* Splits a channel path (slices point into `path`). */
bool kly_anim_path_parse(const char *path, KlyPathInfo *out);

/* ---- poses ------------------------------------------------------------------------ */

typedef struct KlyPose {
    uint32_t bone_count, morph_count, prop_count;
    KlyTransform *local;   /* bone_count, parent-relative */
    float *morphs;         /* morph_count */
    float *props;          /* prop_count */
    uint8_t *written;      /* bone_count + morph_count + prop_count: 1 if a channel wrote it */
} KlyPose;

/* Allocates for the rig's current sizes and resets to rest. */
void kly_pose_init(KlyPose *p, const KlyRig *rig);
void kly_pose_free(KlyPose *p);
/* Grows to the rig's current sizes (new slots at rest); keeps values. */
void kly_pose_resize(KlyPose *p, const KlyRig *rig);
/* Rest pose, morphs 0 (palettes use a mesh's default weight for morphs no
 * channel wrote), props at rest, nothing written. */
void kly_pose_reset(KlyPose *p, const KlyRig *rig);
void kly_pose_copy(KlyPose *dst, const KlyPose *src); /* same sizes */
uint64_t kly_pose_hash(const KlyPose *p, uint64_t seed);

/* A mask: weights in [0, 1] per bone, morph and property float; NULL
 * arrays mean 1. */
typedef struct KlyPoseMask {
    const float *bones, *morphs, *props;
} KlyPoseMask;

/* Owned mask built from bone names: each named bone (and with `children`
 * its descendants) gets `weight`; everything else 0. Morphs and props 1. */
typedef struct KlyPoseMaskData {
    float *bones;
    uint32_t bone_count;
} KlyPoseMaskData;
void kly_pose_mask_bones(KlyPoseMaskData *out, const KlySkeleton *s, const char *const *names, uint32_t count,
                         bool children, float weight);
void kly_pose_mask_free(KlyPoseMaskData *m);
static inline KlyPoseMask kly_pose_mask_of(const KlyPoseMaskData *m) {
    KlyPoseMask r = { 0 };
    r.bones = m->bones;
    return r;
}

/* out = lerp(a, b, weight * mask): positions and scales lerp, rotations
 * nlerp on the shorter arc, discrete props step at 0.5. out may alias a. */
void kly_pose_blend(KlyPose *out, const KlyPose *a, const KlyPose *b, float weight, const KlyPoseMask *mask);
/* Additive: delta = reference^-1 * pose per bone (pos difference, rotation
 * inv(ref) * rot, scale ratio; morphs and props subtract). */
void kly_pose_make_additive(KlyPose *delta, const KlyPose *pose, const KlyPose *reference);
/* out = base + delta * weight * mask (rotation: base * slerp(identity, d)). */
void kly_pose_add(KlyPose *out, const KlyPose *base, const KlyPose *delta, float weight, const KlyPoseMask *mask);

/* Blender-style rest-relative pose channels <-> absolute parent-relative
 * locals: local = rest * channel (the channel's location is in the bone's
 * rest frame, its rotation applies after the rest rotation, scales
 * multiply), channel = inverse(rest) * local. */
KlyTransform kly_bone_channel_to_local(const KlySkeleton *s, uint32_t bone, KlyTransform channel);
KlyTransform kly_bone_local_to_channel(const KlySkeleton *s, uint32_t bone, KlyTransform local);

/* Model-space bone matrices (parent-first; inherit flags honoured). */
void kly_pose_model(const KlySkeleton *s, const KlyPose *p, KlyMat4 *model);
/* Recomputes model[] of `bone`'s descendants from their locals. */
void kly_pose_model_children(const KlySkeleton *s, const KlyPose *p, uint32_t bone, KlyMat4 *model);
/* Writes a bone's model-space matrix back into its local transform
 * (ragdolls, IK, editors), given its parent's model matrix in model[]. */
void kly_pose_set_model(const KlySkeleton *s, KlyPose *p, const KlyMat4 *model, uint32_t bone, KlyMat4 bone_model);

/* ---- binding and sampling ------------------------------------------------------------ */

typedef enum KlyRootMotionFlags {
    KLY_ROOT_MOTION_XZ = 1u << 0,    /* horizontal translation */
    KLY_ROOT_MOTION_Y = 1u << 1,     /* vertical translation */
    KLY_ROOT_MOTION_YAW = 1u << 2,   /* rotation about +Y */
    KLY_ROOT_MOTION_ALL = 7u,
} KlyRootMotionFlags;

typedef struct KlyBindDesc {
    int32_t root_bone;       /* root motion source; -1 = none */
    uint32_t root_motion;    /* KlyRootMotionFlags extracted (and removed from the pose) */
} KlyBindDesc;

typedef struct KlyClipBinding KlyClipBinding;

/* Resolves every channel once; channels whose bone / morph is missing are
 * skipped (counted in kly_clip_binding_unresolved). Property paths add
 * slots to the rig. The clip must outlive the binding. */
KlyClipBinding *kly_clip_bind(const KlyClip *clip, KlyRig *rig, const KlyBindDesc *desc);
void kly_clip_binding_destroy(KlyClipBinding *b);
const KlyClip *kly_clip_binding_clip(const KlyClipBinding *b);
uint32_t kly_clip_binding_unresolved(const KlyClipBinding *b);
uint32_t kly_clip_binding_channel_count(const KlyClipBinding *b); /* cursors needed */

/* Writes the bound channels at time t into the pose (others untouched).
 * cursors: kly_clip_binding_channel_count entries kept by the caller
 * between calls for O(1) sequential sampling, or NULL. With root motion,
 * the extracted components of the root bone are replaced by their value at
 * the clip start (so the pose stays in place). */
void kly_clip_sample(const KlyClipBinding *b, float t, KlyPose *pose, uint32_t *cursors);
/* Root motion between two clip times: the root bone's motion from t0 to t1
 * (in the rig's model space, the root's parent frame), only the extracted
 * components. `wraps` counts loop boundaries crossed (sign = direction);
 * each full cycle adds the clip's whole start-to-end motion. */
KlyTransform kly_clip_root_motion(const KlyClipBinding *b, float t0, float t1, int32_t wraps);

/* Converts every bone channel group of a clip (bone:<name>.loc, .rot, .euler,
 * .axis_angle, .scale) between rest-relative pose channels (Blender) and
 * absolute parent-relative transforms: to_local true turns rest-relative
 * channels into this engine's convention, false the reverse. A group is
 * rewritten as a whole (all its components keyed: missing rest-relative
 * components are the identity channel, missing absolute ones the rest
 * value) at the union of its curves' key times, plus samples every
 * 1 / samples_per_second between them when > 0. The conversions are affine
 * per group (euler and axis-angle go through quaternions, unwrapped to stay
 * continuous), so keys are exact and linear or constant segments stay exact;
 * bezier segments get auto-clamped handles (resample to bound their error).
 * Curve modifiers are evaluated into the keys. Returns the number of groups
 * converted; channels of bones the skeleton lacks are left alone (counted
 * in *skipped, optional). */
uint32_t kly_clip_convert_rest(KlyClip *clip, const KlySkeleton *s, bool to_local, float samples_per_second,
                               uint32_t *skipped);

/* ---- splines (path animation, follow path, camera tracks) -------------------------------- */

typedef enum KlySplineType {
    KLY_SPLINE_POLYLINE,
    KLY_SPLINE_CATMULL_ROM,  /* centripetal-free uniform Catmull-Rom through the points */
    KLY_SPLINE_BEZIER,       /* points[3i] anchors, 3i+1 / 3i+2 out / in handles */
} KlySplineType;

typedef struct KlySpline KlySpline;

typedef struct KlySplineDesc {
    uint32_t type;
    const KlyVec3 *points;
    uint32_t point_count;
    bool closed;
    const float *tilt;       /* per anchor, radians, optional */
} KlySplineDesc;

KlySpline *kly_spline_create(const KlySplineDesc *desc);
void kly_spline_destroy(KlySpline *s);
float kly_spline_length(const KlySpline *s);
/* u in [0, 1] by arc length (closed splines wrap): position, unit tangent,
 * and an up vector (parallel-transported from +Y, then tilted). */
void kly_spline_eval(const KlySpline *s, float u, KlyVec3 *pos, KlyVec3 *tangent, KlyVec3 *up);

/* ---- constraints -------------------------------------------------------------------------- */

typedef enum KlyConstraintType {
    KLY_CON_IK,
    KLY_CON_COPY_LOCATION,
    KLY_CON_COPY_ROTATION,
    KLY_CON_COPY_SCALE,
    KLY_CON_LIMIT_LOCATION,
    KLY_CON_LIMIT_ROTATION,
    KLY_CON_LIMIT_SCALE,
    KLY_CON_LIMIT_DISTANCE,
    KLY_CON_DAMPED_TRACK,
    KLY_CON_TRACK_TO,
    KLY_CON_STRETCH_TO,
    KLY_CON_CHILD_OF,
    KLY_CON_FOLLOW_PATH,
    KLY_CON_COUNT,
} KlyConstraintType;

/* Spaces of copy / limit constraints (owner and target alike) and driver
 * transform variables. */
typedef enum KlyConSpace {
    KLY_SPACE_WORLD,     /* world: KlyConstraintEnv.world (the rig entity's zone frame) when given, else
                          * the rig's model space */
    KLY_SPACE_LOCAL,     /* the bone's parent-relative local transform (Blender: Local With Parent) */
    KLY_SPACE_POSE,      /* the rig's model (armature) space (Blender: Pose Space) */
    KLY_SPACE_CUSTOM,    /* relative to KlyConstraint.space_target's matrix (Blender: Custom Space) */
    KLY_SPACE_REST_LOCAL, /* the bone's rest-relative pose channel, inverse(rest) * local (Blender: Local Space) */
    KLY_SPACE_COUNT,
} KlyConSpace;

typedef enum KlyAxis {
    KLY_AXIS_X, KLY_AXIS_Y, KLY_AXIS_Z,
    KLY_AXIS_NEG_X, KLY_AXIS_NEG_Y, KLY_AXIS_NEG_Z,
} KlyAxis;

typedef enum KlyIkSolver {
    KLY_IK_AUTO,         /* two-bone analytic for chains of 2, else FABRIK */
    KLY_IK_TWO_BONE,
    KLY_IK_CCD,
    KLY_IK_FABRIK,
} KlyIkSolver;

typedef enum KlyDistanceMode { KLY_DIST_INSIDE, KLY_DIST_OUTSIDE, KLY_DIST_SURFACE } KlyDistanceMode;
typedef enum KlyVolumeMode { KLY_VOLUME_XZ, KLY_VOLUME_X, KLY_VOLUME_Z, KLY_VOLUME_NONE } KlyVolumeMode;

/* A constraint target: a bone of the same skeleton, an external matrix
 * (index into the targets passed at evaluation: entities, already in the
 * rig's model space), or a fixed point. */
typedef struct KlyConTarget {
    int32_t bone;        /* -1 = none */
    int32_t external;    /* -1 = none */
    float head_tail;     /* bones: 0 = head, 1 = tail */
    KlyVec3 point;       /* used when bone and external are -1 */
    bool valid;
} KlyConTarget;

enum {
    KLY_CON_USE_X = 1u << 0, KLY_CON_USE_Y = 1u << 1, KLY_CON_USE_Z = 1u << 2,
    KLY_CON_INVERT_X = 1u << 3, KLY_CON_INVERT_Y = 1u << 4, KLY_CON_INVERT_Z = 1u << 5,
    KLY_CON_OFFSET = 1u << 6,       /* copy: add to the owner's own value */
    KLY_CON_USE_MIN_X = 1u << 8, KLY_CON_USE_MIN_Y = 1u << 9, KLY_CON_USE_MIN_Z = 1u << 10,
    KLY_CON_USE_MAX_X = 1u << 11, KLY_CON_USE_MAX_Y = 1u << 12, KLY_CON_USE_MAX_Z = 1u << 13,
    KLY_CON_IK_STRETCH = 1u << 16,
    KLY_CON_IK_NO_TAIL = 1u << 17,  /* aim the owner's head, not its tail */
    KLY_CON_IK_ROTATION = 1u << 18, /* also match the target's rotation at the tip */
    KLY_CON_CHILD_LOC = 1u << 20, KLY_CON_CHILD_ROT = 1u << 21, KLY_CON_CHILD_SCALE = 1u << 22,
    KLY_CON_PATH_FOLLOW = 1u << 24, /* orient along the path */
    KLY_CON_PATH_ZONE = 1u << 25,   /* the spline is in the rig entity's zone frame (like KlyFollowPath),
                                     * brought into model space through KlyConstraintEnv.world */
};
#define KLY_CON_USE_XYZ (KLY_CON_USE_X | KLY_CON_USE_Y | KLY_CON_USE_Z)

typedef struct KlyConstraint {
    uint32_t type;           /* KlyConstraintType */
    uint32_t owner;          /* bone index */
    float influence;         /* 0..1 */
    uint32_t space;          /* KlyConSpace (copy / limit) */
    uint32_t flags;
    KlyConTarget target;
    KlyConTarget pole;       /* IK */
    union {
        struct { uint32_t chain_length, iterations, solver; float pole_angle, tolerance, max_stretch; } ik;
        struct { KlyVec3 min, max; } limit;       /* limit rotation: euler XYZ radians */
        struct { float distance; uint32_t mode; } distance;
        struct { uint32_t track_axis, up_axis; } track;
        struct { float rest_length, bulge; uint32_t volume; } stretch;
        struct { KlyMat4 inverse; } child_of;     /* set_inverse: inverse of the target at setup */
        struct { uint32_t spline; float offset; uint32_t forward_axis, up_axis; } path;
    };
    KlyConTarget space_target; /* KLY_SPACE_CUSTOM: the space's frame (its matrix) */
} KlyConstraint;

/* Defaults for a type (influence 1, all axes, 10 IK iterations, ...). */
KlyConstraint kly_constraint(KlyConstraintType type, uint32_t owner);

typedef struct KlyConstraintEnv {
    const KlyMat4 *targets;           /* external targets (rig model space) */
    uint32_t target_count;
    const KlySpline *const *splines;  /* follow path (rig model space, or zone with KLY_CON_PATH_ZONE) */
    uint32_t spline_count;
    const KlyMat4 *world;             /* rig model -> world (zone frame); NULL = identity */
    /* Blender's first-evaluation capture: one float per constraint, NaN
     * until captured. Limit distance and stretch-to without a set length
     * record the current distance on their first evaluation here and keep
     * it (the caller keeps the array: KlyAnimRig.captured in the ECS
     * layer); NULL = the rest pose's distance. */
    float *captured;
    uint32_t captured_count;
} KlyConstraintEnv;

/* Evaluates constraints in order: each reads current model-space matrices,
 * blends its result with the owner's by influence, writes the owner (and
 * for IK the chain) back to local, and updates descendants. model must hold
 * kly_pose_model(pose) on entry and stays consistent with pose. Copy and
 * limit constraints work in their `space` (targets are read in the same
 * space: a bone's local, rest-local or model transform, external targets
 * and points as model-space matrices). */
void kly_constraints_eval(const KlySkeleton *s, const KlyConstraint *cons, uint32_t count, const KlyConstraintEnv *env,
                          KlyPose *pose, KlyMat4 *model);
/* Two-bone IK on three joints (root, mid, tip positions, any space): new
 * positions of mid and tip reaching for target, bending towards pole
 * (NULL = keep the current bend plane). Lengths are preserved unless
 * max_stretch > 1. Returns false if the target is out of reach (the chain
 * is then straight towards it). */
bool kly_ik_two_bone(KlyVec3 root, KlyVec3 *mid, KlyVec3 *tip, KlyVec3 target, const KlyVec3 *pole, float max_stretch);

const char *kly_constraint_type_name(KlyConstraintType t);
bool kly_constraint_type_parse(const char *s, KlyConstraintType *out);

/* ---- drivers ------------------------------------------------------------------------------- */

/* Expressions: numbers, variables, + - * / % ** (power), unary - and not,
 * comparisons (< <= > >= == !=), and / or, `a if cond else b`, parentheses
 * and the functions sin cos tan asin acos atan atan2 sqrt abs min max pow
 * exp log floor ceil round clamp lerp sign fmod radians degrees, constants
 * pi and e. Compiled once to a stack program; evaluation is pure double
 * arithmetic, never allocates and cannot loop. */
#define KLY_EXPR_MAX_CODE 256u
#define KLY_EXPR_MAX_CONSTS 64u
#define KLY_EXPR_MAX_VARS 16u

typedef struct KlyExpr {
    uint8_t code[KLY_EXPR_MAX_CODE];
    uint32_t code_len;
    double consts[KLY_EXPR_MAX_CONSTS];
    uint32_t const_count;
    uint32_t var_count;
    uint32_t max_stack;
} KlyExpr;

bool kly_expr_compile(const char *src, const char *const *var_names, uint32_t var_count, KlyExpr *out,
                      KlyStrBuf *err);
double kly_expr_eval(const KlyExpr *e, const double *vars);

typedef enum KlyDriverVarType {
    KLY_DVAR_SINGLE,         /* a property value: path + index */
    KLY_DVAR_TRANSFORM,      /* a transform channel of a bone or entity */
    KLY_DVAR_ROTATION_DIFF,  /* angle between two bones' / entities' rotations */
    KLY_DVAR_DISTANCE,       /* distance between two bones' / entities' positions */
} KlyDriverVarType;

typedef enum KlyTransformChannel {
    KLY_TC_LOC_X, KLY_TC_LOC_Y, KLY_TC_LOC_Z,
    KLY_TC_ROT_X, KLY_TC_ROT_Y, KLY_TC_ROT_Z, /* euler XYZ, radians */
    KLY_TC_SCALE_X, KLY_TC_SCALE_Y, KLY_TC_SCALE_Z,
} KlyTransformChannel;

typedef struct KlyDriverVar {
    char *name;
    uint32_t type;           /* KlyDriverVarType */
    char *path[2];           /* SINGLE: property path; others: "bone:<name>" or entity path ("" = self);
                              * entity paths are descendants ("Arm/Hand") or "@<guid>" for any entity */
    uint32_t index;          /* SINGLE */
    uint32_t channel;        /* TRANSFORM: KlyTransformChannel */
    uint32_t space;          /* KlyConSpace (TRANSFORM) */
} KlyDriverVar;

typedef struct KlyDriver {
    char *path;              /* the driven channel (any clip channel path) */
    uint32_t index;
    char *expression;
    KlyVec(KlyDriverVar) vars;
    KlyExpr expr;            /* compiled by kly_driver_compile */
    bool valid;
} KlyDriver;

void kly_driver_init(KlyDriver *d, const char *path, uint32_t index, const char *expression);
void kly_driver_add_var(KlyDriver *d, const char *name, KlyDriverVarType type, const char *path0,
                        const char *path1, uint32_t index, uint32_t channel);
bool kly_driver_compile(KlyDriver *d, KlyStrBuf *err);
void kly_driver_free(KlyDriver *d);

/* Rig setup: constraints and drivers of a rig, stored in a .kanim
 * (`rig id=0x.. skeleton=0x.. { target ..; spline ..; constraint ..; driver .. }`)
 * next to its clips. Constraint targets and owners are by bone name in the
 * file, so reading needs the skeleton (the library resolves it, anim.h). */
typedef struct KlyRigSetup {
    KlyVec(KlyConstraint) constraints;
    KlyVec(KlyDriver) drivers;
    /* names for external constraint targets (entity paths), by index */
    KlyVec(char *) targets;
    /* library spline ids of follow-path constraints (KlyConstraint.path.spline indexes these) */
    KlyVec(uint64_t) splines;
} KlyRigSetup;

void kly_rig_setup_init(KlyRigSetup *s);
void kly_rig_setup_free(KlyRigSetup *s);
bool kly_rig_setup_read_kdl(const KlyKdlNode *node, const KlySkeleton *skel, KlyRigSetup *out, KlyStrBuf *err);
void kly_rig_setup_write_kdl(const KlyRigSetup *s, const KlySkeleton *skel, KlyKdlDoc *doc, KlyKdlNode *parent);

/* Evaluates a driver whose variables read pose values only (bones and
 * morph / prop slots of the same rig; entity variables need the ECS layer).
 * Returns false if a variable doesn't resolve. */
bool kly_driver_eval_pose(const KlyDriver *d, KlyRig *rig, const KlyPose *pose, const KlyMat4 *model, double *out);

/* What a variable reads outside the pose (the ECS layer fills these from
 * entities before sampling): the value of a property or of an entity's
 * transform channel, and the transforms of entity endpoints of distance /
 * rotation-difference variables in the rig's model space. */
typedef struct KlyDriverInput {
    double value;
    KlyMat4 xf[2];
    bool has_value, has_xf[2];
} KlyDriverInput;
/* kly_driver_eval_pose with inputs (one per variable, or NULL) for what the
 * pose lacks: a pose slot of the path wins over an input value. */
bool kly_driver_eval(const KlyDriver *d, KlyRig *rig, const KlyPose *pose, const KlyMat4 *model,
                     const KlyDriverInput *inputs, double *out);

/* Writes a value into the pose channel a driver drives (bone component,
 * morph or slot). */
bool kly_pose_write_channel(KlyRig *rig, KlyPose *pose, const char *path, uint32_t index, float value);
/* Reads a pose channel value (bone local component, morph, slot). */
bool kly_pose_read_channel(KlyRig *rig, const KlyPose *pose, const char *path, uint32_t index, float *out);

/* ---- a rig setup on a sampled pose -------------------------------------------------------------- */

/* What a setup reads besides the pose: one driver input per variable (in
 * driver order; NULL = pose values only) and the constraints' environment
 * (external targets, follow-path splines, the world matrix, captures). */
typedef struct KlyRigSetupEnv {
    const KlyDriverInput *inputs;
    uint32_t input_count;
    KlyConstraintEnv constraints;
} KlyRigSetupEnv;

/* Drivers in order (each writes its channel; with a skeleton, model must
 * hold kly_pose_model(pose) for bone variables), then the constraints;
 * model stays consistent with the pose. Pure, any thread: Anim.tick and the
 * editor's pose preview evaluate setups through this one path. */
void kly_rig_setup_eval(const KlyRigSetup *setup, const KlySkeleton *s, KlyRig *rig, const KlyRigSetupEnv *env,
                        KlyPose *pose, KlyMat4 *model);

KLY_EXTERN_C_END

#endif
