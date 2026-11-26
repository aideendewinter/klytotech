/* Klytotech — characters in the animation system.
 *
 * A baked character (character.h, KlyCharBake) becomes the animation
 * module's data contract (anim_mesh.h): one KlySkeleton for its joints and
 * one KlyAnimMesh with the skin (JOINTS_0 / WEIGHTS_0), the inverse bind
 * matrices and every morph target the bake produced: the 52 ARKit-named
 * expressions (weight 0 at rest, named exactly like kly_char_expression_name,
 * so `morph:jawOpen` channels drive them) and, with live_morphs, the body
 * and face shape targets ("nose_width+", "nose_width-") whose default
 * weights are the character's current values. Rigs then play clips and
 * graphs on characters like on any imported model, skinned on the GPU.
 *
 * Facing. Bakes are built facing +Z (glTF); the engine's forward is -Z
 * (kly_quat_look_rotation, cameras, controllers). The skeleton's Root
 * joint carries the turn: its rest rotation is kly_char_facing() (180
 * degrees about +Y) while the inverse binds stay those of the +Z bind
 * pose, so the skinned mesh (body, clothing, hair, accessories and every
 * morph, which are deltas in bind space) faces -Z of its entity with no
 * geometry rewritten. Below Root the bones work in the character's own
 * frame (+X its left, +Y up, +Z its front): clips authored for the
 * character (the creator's poses) key that frame, Hips translations and
 * root motion taken from Hips move it forward along its front, and
 * kly_char_retarget_clip maps clips of +Z-facing sources (glTF, Mixamo)
 * into it. A clip that keys Root's rotation replaces the turn (keep
 * kly_char_facing() in it, as the retargeter does).
 *
 * Rest orientations. By default (KLY_CHAR_REST_IDENTITY) the character
 * skeleton keeps identity rest orientations below Root: every joint's local
 * rest is a pure translation, so a bone's local rotation is a rotation
 * about the character's axes (+X the character's left, +Y up, +Z forward)
 * applied at the joint. That is valid glTF, makes procedural posing direct,
 * and keeps local rest poses equal across every body (only the joint
 * offsets change), so one clip fits every character without per-body
 * correction; the creator's pose clips key this rest.
 * KLY_CHAR_REST_BONE_ALIGNED (KlyCharacter.aligned_rest, the *_ex
 * functions) gives each bone Blender's convention instead: local +Y runs
 * along the bone (towards its child; the hand towards the middle finger,
 * the head up), +Z is the character's front made perpendicular to it (up
 * for bones that point forward: toes, eyes, jaw) and +X = Y x Z, so left
 * and right limbs have mirrored rolls (the same local rotation bends both
 * the same way). Constraints that read bone-local axes (twist limits,
 * track axes, stretch-to) then behave as on DCC rigs. Inverse binds follow
 * the rest, so the skinned mesh is identical at rest in both modes; the
 * joint tails are the same points (expressed in each bone's frame). Clips
 * key one rest or the other: kly_char_retarget_clip converts between them
 * (give the source skeleton). Clips authored for skeletons with other rest
 * orientations (bone-aligned axes, as Blender and most DCC exports use)
 * are converted once by kly_char_retarget_clip, which needs the source
 * skeleton's rest pose; the conversion is exact for rotations (a constant
 * change of basis on each bone, applied to keys and handles).
 * Rest-pose alignment: each target bone's rest direction is first turned
 * onto its source bone's rest direction (leaf bones inherit their parent's
 * turn), so a clip authored on a T-pose plays as authored on the A-pose
 * character; KlyCharRetargetDesc.no_direction_match keeps the target's
 * own rest instead (rotations then apply as changes from its A-pose).
 * Facings: the conversion runs in each skeleton's own facing frame, a
 * source being taken to face +Z in its model space (glTF) unless it has a
 * parentless bone named "Root" with a rest rotation (a character
 * skeleton), whose rest rotation is then its facing; the output keys the
 * target's Root with its facing included.
 *
 * Retargeting basics. kly_char_retarget_bone maps the bone names of common
 * humanoid conventions onto the character's joint names: Mixamo
 * ("mixamorig:LeftForeArm"), Unreal ("lowerarm_l", "thigh_r", "spine_02"),
 * Unity / VRM humanoid ("LeftLowerArm", "RightUpperLeg", "Chest",
 * "UpperChest"), Blender / Rigify ("forearm.L", "DEF-thigh.R",
 * "upper_arm.L"), 3ds Max Biped ("Bip01 L Forearm") and the character's own
 * names; prefixes before ':' or '|' are dropped and matching ignores case
 * and separators. Morph channels map ARKit names (any case or separator,
 * "_L"/"_R" suffixes) and a few common names ("smile", "blink", "jaw_open",
 * the visemes "A"/"aa") onto the expression set; one source morph may drive
 * two targets ("smile" -> both mouthSmile shapes). Explicit pairs override
 * the tables. Translations are kept only for the hips (scaled by the ratio
 * of the two skeletons' hip heights, so root motion matches the stride),
 * since other bones' offsets are the body's proportions. A second source
 * bone for the same target ("Spine3" after "Spine2") is unmapped, and its
 * motion folded (KlyCharRetargetDesc.bake). Limb-length correction and
 * foot planting are options (KlyCharRetargetDesc.limb_length, .foot_ik). */
#ifndef KLY_CHAR_ANIM_H
#define KLY_CHAR_ANIM_H

#include "anim_clip.h"
#include "anim_mesh.h"
#include "character.h"

KLY_EXTERN_C_BEGIN

/* Rotation from a bake's frame (+Z forward) to the entity's (-Z forward):
 * 180 degrees about +Y, the rest rotation of the skeleton's Root. Turns
 * bake-space points (KlyCharJoint.position, bounds) into model space. */
KlyQuat kly_char_facing(void);

typedef enum KlyCharRest {
    KLY_CHAR_REST_IDENTITY,     /* identity rests below Root (the default) */
    KLY_CHAR_REST_BONE_ALIGNED, /* local +Y along each bone, +Z the front */
} KlyCharRest;

/* Skeleton of a bake (the standard joints, rests from the baked body;
 * Root turned by kly_char_facing). */
KlySkeleton *kly_char_bake_skeleton(const KlyCharBake *b);
KlySkeleton *kly_char_bake_skeleton_ex(const KlyCharBake *b, KlyCharRest rest);
/* Bone descriptors of a bake (KLY_CHAR_JOINT_MAX entries max; names point
 * into static tables). Returns the count. */
#define KLY_CHAR_JOINT_MAX 128u
uint32_t kly_char_bake_bones(const KlyCharBake *b, KlyBoneDesc *out, uint32_t cap);
uint32_t kly_char_bake_bones_ex(const KlyCharBake *b, KlyCharRest rest, KlyBoneDesc *out, uint32_t cap);
/* A joint's rest rotation in the bake's frame (+Z forward): identity for
 * KLY_CHAR_REST_IDENTITY. */
KlyQuat kly_char_rest_rotation(const KlyCharBake *b, uint32_t joint, KlyCharRest rest);
/* Deformable mesh of a bake: geometry, skin, inverse binds, morphs. `id`
 * is the library id it will be stored under (kly_anim_mesh_key). */
KlyAnimMesh *kly_char_bake_anim_mesh(const KlyCharBake *b, const char *name, uint64_t id);
KlyAnimMesh *kly_char_bake_anim_mesh_ex(const KlyCharBake *b, const char *name, uint64_t id, KlyCharRest rest);
/* Morph weights of a bake in its KlyAnimMesh order (expressions 0, live
 * shape targets at their current weight); morph_count entries. */
void kly_char_bake_morph_weights(const KlyCharBake *b, float *out);

/* ---- secondary motion: the strand rig and leg contact ----
 *
 * Runs on a posed skeleton, after animation, in simulation ticks (the
 * runtime does it for every character entity; KlyRuntime docs):
 * - Legs: thighs and shins are round cones with the inner radii the bake
 *   measured (KlyCharCollider kind LEG; the legs just touch at rest). When
 *   a pose crosses the legs, each overlapping pair is pushed apart by
 *   turning the legs about the hip (thigh) or knee (shin), half each, the
 *   bones below following. Deterministic, a pure function of the pose.
 * - Hair: each strand (KlyCharStrand) is a verlet chain (kly/anim_chain.h)
 *   in world space, hanging from the head with gravity, damping and a pull
 *   back to its styled shape, kept out of the body's hair capsules (head,
 *   neck, shoulders, upper back, moved by their bones); its bones are then
 *   turned onto the simulated points. The state lives in the
 *   KlyCharSecondary (not in saves: hair starts at rest after a load).
 * `models` are the skeleton's bone model matrices (kly_char_bake_skeleton
 * order: bone = joint index), changed in place; `world` the entity's
 * transform. Bakes without strands or leg colliders skip those parts. */
typedef struct KlyCharSecondary KlyCharSecondary;
typedef struct KlyCharSecondaryDesc {
    bool no_hair, no_legs;
    float gravity;   /* m/s^2, 0 = 9.81 */
    float damping;   /* 0..1 per step, 0 = 0.12 */
    float stiffness; /* pull to the styled shape per step, 0 = 0.06 */
    float leg_allow; /* overlap the legs may keep (soft contact), metres; 0 = 2 mm */
} KlyCharSecondaryDesc;
enum { KLY_CHAR_SECONDARY_LEGS = 1u << 0, KLY_CHAR_SECONDARY_HAIR = 1u << 1 };
KlyCharSecondary *kly_char_secondary_create(const KlyCharBake *b, KlyCharRest rest, const KlyCharSecondaryDesc *desc);
void kly_char_secondary_destroy(KlyCharSecondary *s);
/* The next step puts the hair at rest on the current pose. */
void kly_char_secondary_reset(KlyCharSecondary *s);
uint32_t kly_char_secondary_strands(const KlyCharSecondary *s);
/* One tick (dt seconds). Returns KLY_CHAR_SECONDARY_* for what it moved. */
uint32_t kly_char_secondary_step(KlyCharSecondary *s, KlyMat4 *models, uint32_t bone_count, KlyMat4 world, float dt);
/* Deepest overlap of the two legs' cones in a pose (metres, 0 = apart). */
float kly_char_leg_overlap(const KlyCharSecondary *s, const KlyMat4 *models, uint32_t bone_count);

/* ---- retargeting ---- */

/* Character joint name for a source bone name, or NULL if unknown. */
const char *kly_char_retarget_bone(const char *source_name);
/* Expression names a source morph name maps to (up to 2), returns count. */
uint32_t kly_char_retarget_morph(const char *source_name, const char **out, uint32_t cap);

typedef struct KlyCharRetargetDesc {
    /* Rest pose the clip was authored for (NULL: identity rest
     * orientations and no hip scaling). */
    const KlySkeleton *source;
    /* The character skeleton (kly_char_bake_skeleton); NULL: names only. */
    const KlySkeleton *target;
    /* Extra (source, target) name pairs checked before the tables; a
     * target of "" drops the source bone or morph. */
    const char *const (*pairs)[2];
    uint32_t pair_count;
    uint64_t guid;          /* of the output clip; 0 = derived from the source's */
    bool keep_translations; /* keep non-hip bone translations (offset onto the target rest) */
    /* By default each mapped bone's rest direction is turned onto the
     * source's (a T-pose clip on the A-pose character holds its arms out
     * where the clip does). With this set, rotations are carried over as
     * changes relative to each skeleton's own rest instead. */
    bool no_direction_match;
    /* The sampled conversion (needs source and target): every rotation
     * recomputed from the source's model-space pose at the clip's frame
     * rate and key times, linear keys. Used automatically for what the
     * exact key transform can't express: an animated unmapped source bone
     * between mapped ones (its motion folded into the nearest mapped
     * ancestor, so the bones below keep their orientation and the joints
     * their place), finger segments the source lacks (they curl with the
     * finger's mapped segment, distal joints at two thirds), and the leg
     * options below. Set to force it. */
    bool bake;
    /* Limb-length correction: the legs are solved with two-bone IK
     * (keeping the knee's bend plane and the foot's orientation) so each
     * ankle reaches the source's ankle position scaled by the hip-height
     * ratio, whatever the two skeletons' leg proportions. */
    bool limb_length;
    /* Foot planting (implies limb_length): a source foot low (within
     * contact_height of its lowest point) and slow (horizontal speed under
     * contact_speed) is in contact; through each contact the target ankle
     * holds the contact's mean position, eased in and out over 80 ms.
     * Deterministic: decided from the samples alone. */
    bool foot_ik;
    float contact_height;  /* source metres; 0 = 5% of the source's hip height */
    float contact_speed;   /* source m/s; 0 = 25% of the hip height per second */
    bool no_finger_curl;   /* leave unmapped finger segments at rest */
} KlyCharRetargetDesc;

typedef struct KlyCharRetargetReport {
    uint32_t bones_mapped, bones_dropped;
    uint32_t morphs_mapped, morphs_dropped;
    uint32_t channels_resampled; /* rotation channels whose keys didn't line up, or sampled */
    uint32_t bones_folded;       /* mapped bones that took an unmapped chain's motion */
    uint32_t fingers_curled;     /* finger segments driven by another segment's curl */
    uint32_t contact_samples;    /* samples with a planted foot (both feet summed) */
} KlyCharRetargetReport;

/* out (uninitialised) = src with bone and morph channels renamed and
 * converted for the target; other channels, events and markers are kept.
 * Returns false (out = copy of src) only for invalid input. */
bool kly_char_retarget_clip(const KlyClip *src, const KlyCharRetargetDesc *desc, KlyClip *out,
                            KlyCharRetargetReport *report);

KLY_EXTERN_C_END

#endif
