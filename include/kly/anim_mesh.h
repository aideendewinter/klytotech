/* Klytotech — skeletons, skins and morph targets: the data contract of
 * deformable meshes.
 *
 * Anything that produces a character or an animated prop (the glTF importer,
 * the character creator, procedural generators) describes it with these
 * structures; the animation system samples poses for the skeleton and the
 * deformer (CPU reference here, GPU in anim_gpu.h) turns pose + weights into
 * vertices. This contract is stable: fields are only appended.
 *
 *   KlySkeleton   bones in parent-first order (parent index < own index),
 *                 each with a name, a local rest transform relative to its
 *                 parent and a tail (the bone's tip in its own space, used by
 *                 IK, stretch-to and damped-track). Immutable once created.
 *   KlyAnimMesh   one deformable mesh: rest geometry in mesh space (render.h
 *                 KlyMeshData), up to eight joint influences per vertex (four,
 *                 plus an optional second stream of four), the
 *                 joint table (bone names + inverse bind matrices) and morph
 *                 targets (shape keys). Immutable once created, except
 *                 that kly_anim_mesh_assign may replace its contents with
 *                 a mesh of the same topology (a re-bake: same address).
 *
 * Conventions:
 * - Mesh space is the space of the rest vertices. Joint j's skinning matrix
 *   is model(bone(j)) * inverse_bind[j], where model() is the bone's
 *   transform in the skeleton's model space (the rig entity's local space)
 *   and inverse_bind[j] maps mesh space into the joint's bind space. With
 *   inverse_bind omitted it is the inverse of the bone's rest model
 *   transform (mesh space == skeleton model space at rest).
 * - Joints bind to bones by name, so meshes skinned to the same skeleton
 *   (body, clothing, hair) share one pose. A joint naming a bone the
 *   skeleton lacks binds to the root and is reported.
 * - Skin weights (both streams together) are normalised at creation (sum 1; all-zero weights become
 *   joint 0 with weight 1). A mesh without skin is rigid: every vertex
 *   follows joint 0 (or the entity, with no joints).
 * - Morph targets store deltas from the basis (rest) geometry, sparse or
 *   dense. Blender's relative keys: a target relative_to another one is the
 *   difference between the two; final = basis + sum(w_i * (D_i - D_ref(i))).
 *   Weights are clamped to [slider_min, slider_max] (default [0, 1]). A
 *   target's vertex group (vertex_weights) masks it per vertex, baked into
 *   its deltas at creation. Morphs apply before skinning, in mesh space.
 * - Everything is copied at creation; descriptors may be freed afterwards. */
#ifndef KLY_ANIM_MESH_H
#define KLY_ANIM_MESH_H

#include "math.h"
#include "mem.h"
#include "render.h"

KLY_EXTERN_C_BEGIN

/* ---- skeletons ------------------------------------------------------------ */

/* How a bone's (or object's) rotation channels are stored. Euler orders name
 * the order the axes apply in (Blender): XYZ rotates about X first, then Y,
 * then Z, i.e. R = Rz * Ry * Rx. AXIS_ANGLE is (angle, x, y, z). */
typedef enum KlyRotationMode {
    KLY_ROT_QUAT,
    KLY_ROT_XYZ,
    KLY_ROT_XZY,
    KLY_ROT_YXZ,
    KLY_ROT_YZX,
    KLY_ROT_ZXY,
    KLY_ROT_ZYX,
    KLY_ROT_AXIS_ANGLE,
    KLY_ROT_MODE_COUNT,
} KlyRotationMode;

enum {
    KLY_BONE_NO_INHERIT_ROTATION = 1u << 0, /* keeps its rotation in model space */
    KLY_BONE_NO_INHERIT_SCALE = 1u << 1,    /* ignores the parent's scale */
    KLY_BONE_NO_DEFORM = 1u << 2,           /* control bone: never a skin joint */
};

typedef struct KlyBoneDesc {
    const char *name;           /* unique within the skeleton */
    int32_t parent;             /* earlier bone, or -1 */
    KlyTransform rest;          /* local rest pose, relative to the parent */
    KlyVec3 tail;               /* tip in the bone's own space; zero = derived: towards the
                                 * first child's head, else 10% of the parent's length on +Y */
    uint32_t rotation_mode;     /* KlyRotationMode of euler/axis-angle channels */
    uint32_t flags;             /* KLY_BONE_* */
} KlyBoneDesc;

/* A bone as stored (read-only). */
typedef struct KlyBone {
    const char *name;           /* interned */
    int32_t parent;
    KlyTransform rest;
    KlyVec3 tail;
    float length;               /* |tail| */
    uint32_t rotation_mode;
    uint32_t flags;
    KlyMat4 rest_model;         /* rest transform in model space */
    KlyMat4 rest_model_inverse;
    uint32_t first_child, child_count; /* children are kly_skeleton_children()[first..+count] */
} KlyBone;

typedef struct KlySkeleton KlySkeleton;

/* NULL (logged) if a parent doesn't precede its child, a name repeats or is
 * empty, or count is 0 or above KLY_SKELETON_MAX_BONES. */
#define KLY_SKELETON_MAX_BONES 1024u
KlySkeleton *kly_skeleton_create(const KlyBoneDesc *bones, uint32_t count);
void kly_skeleton_destroy(KlySkeleton *s);
uint32_t kly_skeleton_bone_count(const KlySkeleton *s);
const KlyBone *kly_skeleton_bone(const KlySkeleton *s, uint32_t index);
const KlyBone *kly_skeleton_bones(const KlySkeleton *s);
/* Child indices grouped per bone (see KlyBone.first_child). */
const uint32_t *kly_skeleton_children(const KlySkeleton *s);
int32_t kly_skeleton_find(const KlySkeleton *s, const char *name); /* -1 if absent */
/* Hash of names, parents, rest poses and tails (identity of the rig). */
uint64_t kly_skeleton_hash(const KlySkeleton *s);
/* True if `bone` is `ancestor` or below it. */
bool kly_skeleton_is_descendant(const KlySkeleton *s, uint32_t bone, uint32_t ancestor);
/* The opposite side's name, Blender's rules (mirrored pose paste, symmetric
 * rigs): a one-letter side after or before a separator (Arm.L / Arm_R /
 * L.Arm / r-arm), or Left / Right (any case style) at the start or end;
 * a numeric suffix (".001") is kept. False when the name has no side
 * (out = name). */
bool kly_bone_name_flip(const char *name, char *out, size_t cap);

/* ---- skins and morph targets ----------------------------------------------- */

/* Same layout as KlyCookedSkin (assets.h): 24 bytes. */
typedef struct KlyVertexSkin {
    uint16_t joints[4];
    float weights[4];
} KlyVertexSkin;

typedef struct KlySkinDesc {
    uint32_t joint_count;           /* 0 = rigid mesh */
    const char *const *joint_names; /* bone names, joint_count entries */
    const KlyMat4 *inverse_bind;    /* joint_count entries, or NULL (see above) */
} KlySkinDesc;

/* A driver of a driven morph target: the weight of target `target` passes
 * through as is (peak 0), or through a hat that is 0 at and below lo, 1 at
 * peak and 0 again at and above hi (hi 0 = 1), linear between: hats over
 * neighbouring knots ([0, .25, .5], [.25, .5, .75], [.5, .75, 1]) are
 * in-between correctives that interpolate the shape piecewise. */
typedef struct KlyMorphDriver {
    int32_t target;
    float lo, peak, hi;
} KlyMorphDriver;

typedef struct KlyMorphTargetDesc {
    const char *name;               /* unique within the mesh ("smile", "brow_up.L") */
    /* Sparse: `count` entries for vertices `indices` (any order, no repeats).
     * Dense: indices NULL, count 0 (or vertex_count): one entry per vertex. */
    uint32_t count;
    const uint32_t *indices;
    const KlyVec3 *positions;       /* deltas from the basis; required */
    const KlyVec3 *normals;         /* optional deltas */
    const KlyVec3 *tangents;        /* optional deltas (xyz) */
    float slider_min, slider_max;   /* both 0 = [0, 1] */
    int32_t relative_to;            /* -1 = basis, else an earlier or later target index */
    float default_weight;
    /* Blender's shape-key vertex group: per vertex (vertex_count entries) a
     * weight its delta (after relative keys) is scaled by; NULL = 1. */
    const float *vertex_weights;
    /* A driven (corrective) target: with driver_count > 0 (up to
     * KLY_MORPH_MAX_DRIVERS) its weight is not its own (channels, defaults
     * and the weights passed in are ignored for it) but the product over
     * its drivers of each driver target's weight (clamped to its slider
     * range) through the driver's curve (KlyMorphDriver). Two linear
     * drivers make a combination shape (Maya's, ARKit rigs' combination
     * correctives); one hat driver an in-between corrective. Drivers are
     * plain (undriven) targets. */
    uint32_t driver_count;
    KlyMorphDriver drivers[4];
} KlyMorphTargetDesc;
#define KLY_MORPH_MAX_DRIVERS 4u

typedef struct KlyAnimMeshDesc {
    const char *name;
    uint64_t id;                    /* stable id (e.g. kly_anim_mesh_id(model, mesh)) */
    KlyMeshData geometry;           /* rest geometry; normals/tangents/uvs optional */
    const KlyVertexSkin *skin;      /* vertex_count entries, or NULL (rigid) */
    KlySkinDesc joints;
    const KlyMorphTargetDesc *morphs;
    uint32_t morph_count;
    /* Influences five to eight (vertex_count entries, or NULL): needs skin. */
    const KlyVertexSkin *skin2;
    /* Rest centre of rotation per vertex (vertex_count entries, or NULL):
     * used by KLY_SKINNING_CENTER_OF_ROTATION; needs skin, every entry
     * finite (else the mesh is rejected). kly_anim_compute_centers makes
     * them; a vertex on one joint has its own position. */
    const KlyVec3 *centers;
} KlyAnimMeshDesc;

#define KLY_ANIM_MAX_JOINTS 1024u
#define KLY_ANIM_MAX_MORPHS 4096u

/* One morph target's effective deltas (after resolving relative keys), as
 * a sparse list sorted by vertex. */
typedef struct KlyMorphTarget {
    const char *name;               /* interned */
    float slider_min, slider_max, default_weight;
    int32_t relative_to;
    uint32_t count;
    const uint32_t *indices;
    const KlyVec3 *positions, *normals, *tangents; /* normals/tangents NULL if absent */
    float max_offset;               /* largest |position delta| (bounds) */
    uint32_t driver_count;          /* driven target (KlyMorphTargetDesc.drivers) */
    KlyMorphDriver drivers[4];
} KlyMorphTarget;

/* Vertex-major view of every morph (for the GPU and the CPU deformer):
 * vertex v's entries are [offsets[v], offsets[v + 1]). */
typedef struct KlyMorphEntry {
    uint32_t target;
    float dp[3], dn[3], dt[3];
} KlyMorphEntry;                    /* 40 bytes */

typedef struct KlyAnimMesh KlyAnimMesh;

/* NULL (logged) for invalid input: indices out of range, joints out of
 * range, more than KLY_ANIM_MAX_* joints or morphs, duplicate morph names,
 * a target relative to itself. */
KlyAnimMesh *kly_anim_mesh_create(const KlyAnimMeshDesc *desc);
void kly_anim_mesh_destroy(KlyAnimMesh *m);
uint64_t kly_anim_mesh_id(uint64_t model_guid, uint32_t mesh_index);
uint64_t kly_anim_mesh_key(const KlyAnimMesh *m);      /* the desc id */
const char *kly_anim_mesh_name(const KlyAnimMesh *m);
/* Rest geometry (normals/tangents/uvs are always present: generated as
 * +Y / +X / 0 when the descriptor had none). */
KlyMeshData kly_anim_mesh_geometry(const KlyAnimMesh *m);
const KlyVertexSkin *kly_anim_mesh_skin(const KlyAnimMesh *m); /* NULL if rigid */
const KlyVertexSkin *kly_anim_mesh_skin2(const KlyAnimMesh *m); /* influences 5-8, NULL if none */
const KlyVec3 *kly_anim_mesh_centers(const KlyAnimMesh *m);     /* NULL if none */
uint32_t kly_anim_mesh_joint_count(const KlyAnimMesh *m);
const char *kly_anim_mesh_joint_name(const KlyAnimMesh *m, uint32_t joint);
const KlyMat4 *kly_anim_mesh_inverse_binds(const KlyAnimMesh *m); /* NULL = from the skeleton */
uint32_t kly_anim_mesh_morph_count(const KlyAnimMesh *m);
const KlyMorphTarget *kly_anim_mesh_morph(const KlyAnimMesh *m, uint32_t index);
int32_t kly_anim_mesh_find_morph(const KlyAnimMesh *m, const char *name);
const uint32_t *kly_anim_mesh_morph_offsets(const KlyAnimMesh *m); /* vertex_count + 1 */
const KlyMorphEntry *kly_anim_mesh_morph_entries(const KlyAnimMesh *m);
/* Mesh-space bounds of the vertices each joint influences (weight > 0):
 * linear-blend skinned bounds are the union of these transformed by the
 * joints' palette matrices (a blend of points inside convex boxes). */
const KlyAabb *kly_anim_mesh_joint_bounds(const KlyAnimMesh *m);
KlyAabb kly_anim_mesh_rest_bounds(const KlyAnimMesh *m);
uint64_t kly_anim_mesh_hash(const KlyAnimMesh *m);

/* Re-bakes in place. kly_anim_mesh_assign gives m the contents of src when
 * both have the same id and topology (vertex and index counts, indices,
 * submeshes, joint names, the optional vertex streams present) and
 * destroys src; m keeps its address, so whatever refers to it (a library
 * entry, the animation system's bindings, GPU skinning instances) stays
 * valid and picks up the new contents (the revisions say which parts to
 * upload again). Returns the KLY_ANIM_MESH_CHANGED_* bits of what differed
 * (0: nothing), or UINT32_MAX when the topology differs (src untouched:
 * make a new mesh). Not while another thread reads m. */
enum {
    KLY_ANIM_MESH_CHANGED_REST = 1u << 0,   /* positions, normals, tangents, uvs, colours */
    KLY_ANIM_MESH_CHANGED_SKIN = 1u << 1,   /* joints and weights, centres of rotation */
    KLY_ANIM_MESH_CHANGED_BINDS = 1u << 2,  /* inverse binds */
    KLY_ANIM_MESH_CHANGED_MORPHS = 1u << 3, /* targets: deltas, names, ranges or drivers */
};
uint32_t kly_anim_mesh_assign(KlyAnimMesh *m, KlyAnimMesh *src);
typedef struct KlyAnimMeshRevision {
    uint64_t serial;                  /* unique per created mesh (never reused, unlike an address) */
    uint64_t all, rest, skin, morphs; /* each +1 per assign that changed it (all: anything) */
} KlyAnimMeshRevision;
KlyAnimMeshRevision kly_anim_mesh_revision(const KlyAnimMesh *m);
/* Sparse in-place edit of rest positions (indices < vertex_count): the
 * rest revision moves (a GPU instance uploads the rest again), the bounds
 * grow to hold the new positions (they never shrink here) and the hash is
 * that of the new contents (a mesh made with them has the same). False
 * (nothing changed) for an index out of range. Not while another thread
 * reads m. */
bool kly_anim_mesh_set_positions(KlyAnimMesh *m, const uint32_t *indices, const KlyVec3 *positions, uint32_t count);

/* Rest centres of rotation (Le and Hodgins 2016, "Real-time Skeletal
 * Skinning with Optimized Centers of Rotation") for
 * KlyAnimMeshDesc.centers: for each vertex with two or more influences,
 * the area-weighted mean of the triangle centroids, each triangle weighted
 * by the similarity of its skin (its corners' mean weights) to the
 * vertex's:
 *   s(a, b) = sum over joint pairs j < k of
 *             a_j a_k b_j b_k exp(-(a_j b_k - a_k b_j)^2 / sigma^2)
 * Other vertices (one influence, or no triangle sharing two of their
 * joints) get their own position. skin2 (influences 5-8) may be NULL;
 * weights are normalised as kly_anim_mesh_create does. sigma <= 0 means
 * KLY_ANIM_CENTERS_SIGMA (the paper's). Deterministic: the same bytes on
 * every platform (fixed summation order, no libm transcendental). False
 * (out untouched) for missing arrays or an index out of range. Any mesh
 * may use it (imported, procedural, characters). */
#define KLY_ANIM_CENTERS_SIGMA 0.1f
bool kly_anim_compute_centers(const KlyVec3 *positions, uint32_t vertex_count, const uint32_t *indices, uint32_t index_count,
                              const KlyVertexSkin *skin, const KlyVertexSkin *skin2, float sigma, KlyVec3 *out);

/* Joint -> bone index for a skeleton (bound by name; missing bones -> 0).
 * Returns the number of joints that didn't resolve. */
uint32_t kly_anim_mesh_bind_joints(const KlyAnimMesh *m, const KlySkeleton *s, uint32_t *joint_bones);

/* ---- deformation (CPU reference; the GPU path matches it) ------------------- */

typedef enum KlySkinningMode {
    KLY_SKINNING_LINEAR,          /* linear blend skinning */
    /* rigid parts of the palette blended as dual quaternions, each joint's
     * uniform scale (kly_mat4_uniform_scale) blended linearly and applied
     * first (shear and non-uniform scale are dropped) */
    KLY_SKINNING_DUAL_QUATERNION,
    /* optimized centres of rotation (Le and Hodgins 2016): the vertex
     * turns by the blended joint rotation about its rest centre c
     * (KlyAnimMeshDesc.centers), which moves with the linear blend:
     *   v' = s * R(q) (v - c) + sum_j w_j M_j c
     * q is the joints' rotations (as in dual-quaternion mode: of the
     * orthonormalised palette basis) blended with signs aligned to the
     * first influence's, normalised; s each joint's uniform scale
     * (kly_mat4_uniform_scale) blended linearly. Normals and tangents turn
     * by R(q). Morphs apply first (c stays at rest). Exact for rigid
     * parts (every influence the same transform) and equal to linear
     * blending for vertices whose centre is their own position (one
     * influence). Meshes without centres skin linearly. */
    KLY_SKINNING_CENTER_OF_ROTATION,
} KlySkinningMode;

/* Skinning palette: one matrix per joint, from mesh space to the output
 * space (usually model(bone) * inverse_bind, optionally times an object
 * transform). joint_bones from kly_anim_mesh_bind_joints. */
void kly_anim_palette(const KlyAnimMesh *m, const uint32_t *joint_bones, const KlyMat4 *bone_model,
                      const KlyMat4 *inverse_binds_fallback, KlyMat4 object, KlyMat4 *out);

typedef struct KlyDeformOut {
    KlyVec3 *positions;           /* required, vertex_count */
    KlyVec3 *normals;             /* optional */
    KlyVec4 *tangents;            /* optional (w = handedness, copied) */
} KlyDeformOut;

/* Morphs (weights: morph_count entries or NULL) then skinning (palette:
 * joint_count matrices, or NULL = morphs only, in mesh space). Normals and
 * tangents are transformed by the blended 3x3 and renormalised. */
void kly_anim_deform(const KlyAnimMesh *m, const float *weights, const KlyMat4 *palette, KlySkinningMode mode,
                     const KlyDeformOut *out);
/* Effective weights: each plain target's weight (weights[t], or its
 * default with weights NULL) clamped to its slider range, each driven
 * target's from its drivers. kly_anim_deform, kly_anim_deformed_bounds and
 * the GPU skinning instances resolve their weights this way. */
void kly_anim_mesh_resolve_weights(const KlyAnimMesh *m, const float *weights, float *out);
/* Conservative bounds of the deformed mesh for a palette and weights, for
 * linear blending and, on a mesh with centres of rotation, for
 * KLY_SKINNING_CENTER_OF_ROTATION (the centres' linearly blended
 * placements, grown by the farthest a vertex (morphed) sits from its
 * centre times the largest joint scale). Dual quaternions may stray
 * further (anim_gpu.c pads for them). */
KlyAabb kly_anim_deformed_bounds(const KlyAnimMesh *m, const float *weights, const KlyMat4 *palette);

/* ---- dual quaternions -------------------------------------------------------- */

typedef struct KlyDualQuat {
    KlyQuat real, dual;
} KlyDualQuat;

/* Rotation + translation of a matrix (scale and shear dropped; identity
 * rotation for a collapsed matrix). */
KlyDualQuat kly_dual_quat_from_mat4(KlyMat4 m);
/* Mean length of a matrix's basis columns (dual quaternion skinning's scale). */
float kly_mat4_uniform_scale(KlyMat4 m);
KlyVec3 kly_dual_quat_transform(KlyDualQuat dq, KlyVec3 p);

/* ---- small math shared by the animation modules -------------------------------- */

KlyQuat kly_quat_from_euler(KlyVec3 radians, KlyRotationMode order);
KlyVec3 kly_quat_to_euler(KlyQuat q, KlyRotationMode order);
KlyQuat kly_quat_from_mat4(KlyMat4 m);       /* rotation of an orthonormalised basis */
/* Decomposes an affine matrix into translation, rotation and (signed) scale. */
KlyTransform kly_transform_from_mat4(KlyMat4 m);
/* Shortest-arc rotation taking direction a onto direction b. */
KlyQuat kly_quat_from_to(KlyVec3 a, KlyVec3 b);
/* Normalised lerp along the shorter arc (blending; cheaper than slerp). */
KlyQuat kly_quat_nlerp(KlyQuat a, KlyQuat b, float t);
KlyTransform kly_transform_mul(KlyTransform parent, KlyTransform child); /* no shear */
KlyTransform kly_transform_inverse(KlyTransform t);                    /* uniform-ish scale */

KLY_EXTERN_C_END

#endif
