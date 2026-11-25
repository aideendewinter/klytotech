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
 * Rest orientations. Below Root the character skeleton keeps identity rest
 * orientations: every joint's local rest is a pure translation, so a
 * bone's local rotation is a rotation about the character's axes (+X the
 * character's left, +Y up, +Z forward) applied at the joint. That is valid
 * glTF, makes procedural posing direct, and keeps local rest poses equal
 * across every body (only the joint offsets change), so one clip fits every
 * character without per-body correction. Clips authored for skeletons with
 * other rest orientations (bone-aligned axes, as Blender and most DCC
 * exports use) are converted once by kly_char_retarget_clip, which needs
 * the source skeleton's rest pose; the conversion is exact for rotations
 * (a constant change of basis on each bone, applied to keys and handles).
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
 * since other bones' offsets are the body's proportions. */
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

/* Skeleton of a bake (the standard joints, rests from the baked body;
 * Root turned by kly_char_facing). */
KlySkeleton *kly_char_bake_skeleton(const KlyCharBake *b);
/* Bone descriptors of a bake (KLY_CHAR_JOINT_MAX entries max; names point
 * into static tables). Returns the count. */
#define KLY_CHAR_JOINT_MAX 64u
uint32_t kly_char_bake_bones(const KlyCharBake *b, KlyBoneDesc *out, uint32_t cap);
/* Deformable mesh of a bake: geometry, skin, inverse binds, morphs. `id`
 * is the library id it will be stored under (kly_anim_mesh_key). */
KlyAnimMesh *kly_char_bake_anim_mesh(const KlyCharBake *b, const char *name, uint64_t id);
/* Morph weights of a bake in its KlyAnimMesh order (expressions 0, live
 * shape targets at their current weight); morph_count entries. */
void kly_char_bake_morph_weights(const KlyCharBake *b, float *out);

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
} KlyCharRetargetDesc;

typedef struct KlyCharRetargetReport {
    uint32_t bones_mapped, bones_dropped;
    uint32_t morphs_mapped, morphs_dropped;
    uint32_t channels_resampled; /* rotation channels whose keys didn't line up */
} KlyCharRetargetReport;

/* out (uninitialised) = src with bone and morph channels renamed and
 * converted for the target; other channels, events and markers are kept.
 * Returns false (out = copy of src) only for invalid input. */
bool kly_char_retarget_clip(const KlyClip *src, const KlyCharRetargetDesc *desc, KlyClip *out,
                            KlyCharRetargetReport *report);

KLY_EXTERN_C_END

#endif
