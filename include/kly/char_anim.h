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
 * joint tails are the same points (expressed in each bone's frame).
 * Identity rests stay the default because their keys mean the same on
 * every body (a bone-aligned rest follows each body's bone directions, so
 * keys relative to it differ from body to body), and character clips are
 * keyed in that frame on either rest: the creator's pose clips and every
 * clip kly_char_retarget_clip writes for a character skeleton (one with a
 * parentless "Root") carry KLY_CLIP_IDENTITY_REST, which binding converts
 * exactly where the rig's rests differ (cached in the binding: a sandwich
 * per keyed bone), so one clip plays on identity and bone-aligned rigs and
 * on every body without a conversion step; a flagged source clip is read
 * in that frame too. Clips authored for skeletons with other rest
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
 * foot and hand planting are options (KlyCharRetargetDesc.limb_length,
 * .foot_ik, .hand_ik). */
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
#define KLY_CHAR_JOINT_MAX 256u
uint32_t kly_char_bake_bones(const KlyCharBake *b, KlyBoneDesc *out, uint32_t cap);
uint32_t kly_char_bake_bones_ex(const KlyCharBake *b, KlyCharRest rest, KlyBoneDesc *out, uint32_t cap);
/* A joint's rest rotation in the bake's frame (+Z forward): identity for
 * KLY_CHAR_REST_IDENTITY. */
KlyQuat kly_char_rest_rotation(const KlyCharBake *b, uint32_t joint, KlyCharRest rest);
/* Deformable mesh of a bake: geometry, skin, inverse binds, morphs. `id`
 * is the library id it will be stored under (kly_anim_mesh_key). */
KlyAnimMesh *kly_char_bake_anim_mesh(const KlyCharBake *b, const char *name, uint64_t id);
KlyAnimMesh *kly_char_bake_anim_mesh_ex(const KlyCharBake *b, const char *name, uint64_t id, KlyCharRest rest);
/* The same with the hair's levels of detail (KlyCharBake.lod_submeshes)
 * as submeshes after the bake's own, the i-th of them with material
 * material_count + i (give it its material's description): a renderer
 * draws one level of each (kly_char_bake_lod_hidden). */
KlyAnimMesh *kly_char_bake_anim_mesh_lod(const KlyCharBake *b, const char *name, uint64_t id, KlyCharRest rest);
/* The materials (bits, as kly_char_bake_anim_mesh_lod numbers them) left
 * out at a level of detail (0 full, 1, 2 farthest). */
uint64_t kly_char_bake_lod_hidden(const KlyCharBake *b, uint32_t level);
/* The garments in creases at the bake's live weights (KlyCharBake.
 * crease_rest, after a KLY_CHAR_DIRTY_CREASES update) written into a mesh
 * made from the bake, in place (kly_anim_mesh_set_positions). False when
 * the bake has none or the mesh doesn't fit. Presentation only. */
bool kly_char_bake_apply_creases(const KlyCharBake *b, KlyAnimMesh *m);
/* Morph weights of a bake in its KlyAnimMesh order (expressions 0, live
 * shape targets at their current weight); morph_count entries. */
void kly_char_bake_morph_weights(const KlyCharBake *b, float *out);

/* ---- secondary motion: the strand rig and leg contact ----
 *
 * Runs on a posed skeleton, after animation, in simulation ticks (the
 * runtime does it for every character entity; KlyRuntime docs):
 * - Legs: thighs and shins are round cones fitted to the inner side of
 *   the skin, the feet two cones each (KlyCharCollider kind LEG; the legs
 *   just touch at rest). When a pose crosses or presses the legs, each
 *   overlapping pair is pushed apart by turning the legs about the hip
 *   (thigh) or knee (shin, foot), half each, the bones below following; a
 *   planted foot (its ankle low, near its rest height, and slow in the
 *   world since the last step) is brought back by two-bone IK after each
 *   pass; crossed shins over two planted feet then swing their knees past
 *   each other about the hip-to-ankle axes (the ankles stay), and only
 *   feet that still can't clear (foot on foot) give way at the end. Where
 *   they pressed drives the regional "legsPress" pose correctives
 *   (kly_char_secondary_press_weights). Deterministic: a function of the
 *   pose and the ankles' last positions (saved with the hair's state).
 * - Twist: the twist bones (LeftArmTwist, LeftElbowTwist,
 *   LeftForeArmTwist, LeftUpLegTwist and the right side's; clips never
 *   key them, and kly_char_retarget_bone maps nothing onto them) take
 *   their limb's twist: the forearm's skin is carried by its two twist
 *   bones only, the wrist's (LeftForeArmTwist) turning with the hand's
 *   twist about the forearm and the elbow's (LeftElbowTwist) undoing the
 *   forearm bone's own twist against the upper arm, so pronation spreads
 *   from the elbow to the wrist whether a clip keys it on the hand or on
 *   the forearm; the upper
 *   arm's and the thigh's undo their bone's twist against the shoulder or
 *   the hips (their share grows towards the top), so a twisted limb turns
 *   evenly along its length instead of pinching at one joint.
 * - Shoulders: a raised arm takes its shoulder girdle with it (the
 *   scapulohumeral rhythm): past the rest pose's 45 degrees the clavicle
 *   (LeftShoulder, RightShoulder) rises by about a third of the arm's
 *   further elevation (some 30 degrees overhead) and turns forward
 *   with an arm reaching forward, less whatever the clip already raised
 *   it; the arm keeps the direction the pose gave it, its joint carried
 *   up with the clavicle (so a raised hand ends a few centimetres higher).
 *   Off with KlyCharSecondaryDesc.no_shoulders. Then the
 *   joints' bends drive the "jointBend" pose correctives
 *   (kly_char_secondary_bend_weights). Both are functions of the pose.
 * - Hair: each strand (KlyCharStrand) is a verlet chain (kly/anim_chain.h)
 *   in world space, hanging from the head with gravity, damping and a pull
 *   back to its styled shape, kept out of the body's hair capsules (head,
 *   neck, shoulders, upper back, arms and hands, moved by their bones);
 *   its bones are then turned onto the simulated points (each bone's rest
 *   segment onto its simulated one, the head where the bone before puts
 *   it). Live shape weights move the styled shape, the segment lengths and
 *   every collider (legs too) with the body (set_morph_weights). The state lives
 *   in the KlyCharSecondary: it is simulation state, so the runtime puts it
 *   in save games (kly_char_secondary_save / _load) and carries it over to
 *   the next bake's (kly_char_secondary_take_state) instead of resetting.
 * `models` are the skeleton's bone model matrices (kly_char_bake_skeleton
 * order: bone = joint index), changed in place; `world` the entity's
 * transform. Bakes without strands or leg colliders skip those parts. */
typedef struct KlyCharSecondary KlyCharSecondary;
typedef struct KlyCharSecondaryDesc {
    bool no_hair, no_legs; /* (no_hair leaves the parts' chains, a tail, simulated) */
    bool no_shoulders; /* no shoulder girdle motion (the clip's clavicles as keyed) */
    float gravity;   /* m/s^2, 0 = 9.81 */
    float damping;   /* 0..1 per step, 0 = 0.12 */
    float stiffness; /* pull to the styled shape per step, 0 = 0.06 */
    float leg_allow; /* overlap the legs may keep (soft contact), metres; 0 = 2 mm */
} KlyCharSecondaryDesc;
enum {
    KLY_CHAR_SECONDARY_LEGS = 1u << 0,
    KLY_CHAR_SECONDARY_HAIR = 1u << 1,
    KLY_CHAR_SECONDARY_CONTACTS = 1u << 2,
    KLY_CHAR_SECONDARY_TWIST = 1u << 3,
    KLY_CHAR_SECONDARY_SHOULDERS = 1u << 4,
};
KlyCharSecondary *kly_char_secondary_create(const KlyCharBake *b, KlyCharRest rest, const KlyCharSecondaryDesc *desc);
void kly_char_secondary_destroy(KlyCharSecondary *s);
/* The next step puts the hair at rest on the current pose. */
void kly_char_secondary_reset(KlyCharSecondary *s);
uint32_t kly_char_secondary_strands(const KlyCharSecondary *s);
/* The wind the hair is blown by from the next step (m/s, the space the
 * rig is in; 0 = still air, the default). Set every tick by the caller. */
void kly_char_secondary_set_wind(KlyCharSecondary *s, KlyVec3 wind);
/* Takes the hair's state from another secondary (the previous bake's):
 * strands that match (same strand count and joints per strand) keep their
 * points and velocities, re-seated on this bake's segment lengths (each
 * segment keeps its direction), so a re-bake moves the hair smoothly from
 * where it was. Returns false (nothing taken, the next step starts at
 * rest) when the strands don't match or `from` hasn't started. */
bool kly_char_secondary_take_state(KlyCharSecondary *s, const KlyCharSecondary *from);
/* Live shape weights (`weights`: the bake's morph order, count entries, as
 * kly_char_bake_morph_weights gives them; a new secondary starts at the
 * bake's). The strands' styled shape and segment lengths and the
 * colliders (hair, arms, legs) are the bake's plus each live shape's
 * deltas (KlyCharMorph.joint_deltas, collider_deltas) times its weight, so
 * they follow live shapes the way the skinned mesh does. Returns whether
 * a weight that moves them changed. Deterministic: summed in morph order. */
bool kly_char_secondary_set_morph_weights(KlyCharSecondary *s, const float *weights, uint32_t count);
/* The simulation state (whether it started; every strand's points and
 * previous points, bit exact) for save games. Loading checks the strand
 * layout and leaves the state alone (returning false) when it differs. */
struct KlyBinWriter;
struct KlyBinReader;
void kly_char_secondary_save(const KlyCharSecondary *s, struct KlyBinWriter *w);
bool kly_char_secondary_load(KlyCharSecondary *s, struct KlyBinReader *r);
/* One tick (dt seconds). Returns KLY_CHAR_SECONDARY_* for what it moved. */
uint32_t kly_char_secondary_step(KlyCharSecondary *s, KlyMat4 *models, uint32_t bone_count, KlyMat4 world, float dt);

/* ---- contact IK at play time ----
 * An optional component of a character entity. While one of its weights is
 * above 0 (a clip retargeted with KlyCharRetargetDesc.contact_channels keys
 * them, "KlyCharContacts.left_foot", ...; game code may set them too),
 * that limb's tip (ankle or wrist) is held where it was in the world when
 * the weight rose from 0, pulled there by the weight with two-bone IK
 * (the bend plane and the tip's orientation kept, the toes and fingers
 * riding along), in each simulation tick after the pose and the shoulder
 * rhythm, before the rest of the secondary motion
 * (kly_char_secondary_step_contacts). So a planted foot or a held hand
 * stays put in the world however the entity itself moves under it (physics, a steering root), which keys in
 * the clip's model space can't do. The held places are part of the
 * component (saved with it), so the result is a function of the pose, the
 * entity's transform and the component: deterministic. */
#define KLY_CHAR_CONTACTS_FIELDS(F)                   \
    F(float, left_foot, KLY_RANGE(0.0, 1.0))          \
    F(float, right_foot, KLY_RANGE(0.0, 1.0))         \
    F(float, left_hand, KLY_RANGE(0.0, 1.0))          \
    F(float, right_hand, KLY_RANGE(0.0, 1.0))         \
    F(KlyVec3, held_left_foot, KLY_READ_ONLY)         \
    F(KlyVec3, held_right_foot, KLY_READ_ONLY)        \
    F(KlyVec3, held_left_hand, KLY_READ_ONLY)         \
    F(KlyVec3, held_right_hand, KLY_READ_ONLY)        \
    F(uint32_t, holding, KLY_READ_ONLY) /* bit per limb: a place is held */
KLY_COMPONENT(KlyCharContacts, KLY_CHAR_CONTACTS_FIELDS)
/* Registers KlyCharContacts with an ECS (idempotent; the runtime does). */
KlyId kly_char_contacts_register(KlyEcs *ecs);
/* The contact IK of one tick on a character's bone models (the secondary
 * for its skeleton's parents): returns KLY_CHAR_SECONDARY_CONTACTS when a
 * limb moved. */
uint32_t kly_char_secondary_contacts(const KlyCharSecondary *s, KlyCharContacts *c, KlyMat4 *models, uint32_t bone_count,
                                     KlyMat4 world);
/* One tick of the secondary motion with the contact IK in its place:
 * the shoulder rhythm (a function of the pose's arms) first, then the
 * contact IK, then the rest of kly_char_secondary_step. A hand held on a
 * raised arm stays where it is held: the IK reaches from the risen
 * shoulder (contact IK before the step would let the rhythm carry the
 * held hand up with the clavicle). What the runtime runs each tick. */
uint32_t kly_char_secondary_step_contacts(KlyCharSecondary *s, KlyCharContacts *c, KlyMat4 *models, uint32_t bone_count, KlyMat4 world,
                                          float dt);
/* Deepest overlap of the two legs' cones in a pose (metres, 0 = apart). */
float kly_char_leg_overlap(const KlyCharSecondary *s, const KlyMat4 *models, uint32_t bone_count);
/* How hard the legs pressed together in the last step's pose (0..1, the
 * overlap the separation resolved over 12 mm, its deepest pair). */
float kly_char_secondary_legs_press(const KlyCharSecondary *s);
/* Where the legs pressed: the weights of the bake's regional pose
 * correctives (kly_char_legs_press_name: thigh, knee and shin of each
 * leg), from every overlapping pair of the last step's pose, each placed
 * where the contact is on that leg (hats along the hip-knee-ankle chain;
 * crossed legs press one thigh against the other's shin). Returns the
 * count written (KLY_CHAR_LEGS_PRESS_COUNT at most). The runtime sets
 * them every tick. */
#define KLY_CHAR_LEGS_PRESS_COUNT 6u
uint32_t kly_char_secondary_press_weights(const KlyCharSecondary *s, float *out, uint32_t cap);
/* "legsPress.L.thigh", "legsPress.L.knee", "legsPress.L.shin", then R;
 * NULL past the count. */
const char *kly_char_legs_press_name(uint32_t i);
/* The joints' bends: the weights of the bake's bend pose correctives
 * (kly_char_joint_bend_name) in the last step's pose. Each direction a
 * joint bends in (the forearm forward, the shin back, the arm up to the
 * side, forward and back, the thigh forward and out to the side; the
 * bone below the joint against the one above, the angle about the
 * joint's hinge that the bend takes) has correctives made at a few
 * bends (45, 90, 112.5 and 135 degrees for the elbow and the knee; 45, 90
 * and 135 for the side raise and the thigh forward; 45 and 90 for the
 * forward raise; 45 for the arm
 * back and the thigh out): the two either side of the pose's bend are
 * weighted by where it lies between them, so each is exact at its own
 * bend and a bend between blends two exact shapes (below the first, the
 * first grows from 0; past the last, the last stays at 1, except the
 * forward raise's, which fades again as the arm goes on overhead, where
 * the side raise's take over). The correctives keep the limb's distance
 * from its axis around the bent joint (its volume), the inside of the
 * bend meeting in a soft crease; the hip's bend the torso's side of the
 * joint too (the buttock and the groin). The armpit's ("axilla") is
 * driven by the arm's elevation however it is raised (none at the rest
 * pose's 45 degrees, full from 105): its hollow between the pectoral and
 * latissimus folds, which stand out as the muscles' edges. The
 * clavicle's ("clavicle", made at a 30 degree rise) keeps the shoulder's
 * volume as the clavicle rises with the arm (the shoulder rhythm).
 * Returns the count written (KLY_CHAR_JOINT_BEND_COUNT at most). The
 * runtime sets them every tick. */
#define KLY_CHAR_JOINT_BEND_COUNT 40u
uint32_t kly_char_secondary_bend_weights(const KlyCharSecondary *s, float *out, uint32_t cap);
/* "jointBend.L.elbow45", "jointBend.L.elbow90", "jointBend.L.elbow112",
 * "jointBend.L.elbow135", "jointBend.L.knee45" .. "knee112", "knee135",
 * "jointBend.L.shoulder45" ..
 * "shoulder135", "jointBend.L.hip45" .. "hip135",
 * "jointBend.L.shoulderFront45", "jointBend.L.shoulderFront90",
 * "jointBend.L.axilla", "jointBend.L.shoulderBack45",
 * "jointBend.L.hipOut45", "jointBend.L.clavicle", then R; NULL past the
 * count. */
const char *kly_char_joint_bend_name(uint32_t i);

/* ---- retargeting ---- */

/* Character joint name for a source bone name, or NULL if unknown. */
const char *kly_char_retarget_bone(const char *source_name);
/* Expression names a source morph name maps to (up to 2), returns count. */
uint32_t kly_char_retarget_morph(const char *source_name, const char **out, uint32_t cap);

/* Scene geometry for hand contacts (KlyCharRetargetDesc.contact_query):
 * the surface nearest to `point` within `reach` (props, tables, walls:
 * a physics shape query or raycasts against the scene the clip is played
 * in), as its closest point and outward normal. Points are in the target
 * skeleton's model space at clip time `time` (the caller places the scene
 * relative to the character's root). Must be deterministic (the same
 * answer for the same arguments). Returns false when nothing is in reach. */
typedef bool (*KlyCharContactQuery)(void *user, float time, KlyVec3 point, float reach, KlyVec3 *surface, KlyVec3 *normal);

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
     * finger's mapped segments: with two of them, in the ratio of their
     * angles in each sample; with one, in the ratio the nearest finger of
     * the same hand with two shows, else distal joints at two thirds), and
     * the limb options below. A bent folded chain (say a source spine with
     * a bone more than the target's) turns the folded bone's parent too, so
     * the joint below the chain lands exactly on the source's chord point
     * (scaled by the two chains' rest lengths), with the least turn of
     * the parent that does (the bend's free swing chosen nearest the
     * source's pose). Set to force it. Where a foot or hand contact is
     * held or easing in, the conversion samples four times as often, so a
     * planted wrist or toe stays put between keys too. */
    bool bake;
    /* Limb-length correction: the legs and arms are solved with two-bone
     * IK (keeping the knee's or elbow's bend plane and the foot's or hand's
     * orientation) so each ankle and wrist reaches the source's position
     * scaled by the hip-height ratio, whatever the two skeletons' limb
     * proportions. */
    bool limb_length;
    /* Foot planting (implies limb_length): a source ankle low (within
     * contact_height of its lowest point) and slow (horizontal speed under
     * contact_speed) is in contact; through each contact the target ankle
     * holds the contact's mean position, eased in and out over 80 ms. The
     * toes (ToeBase) get contacts of their own the same way: while a toe is
     * held and its ankle isn't (the heel lifting), the ankle swings about
     * the held toe and the foot rolls onto it (heel-to-toe roll), the toe
     * keeping its orientation. Deterministic: decided from the samples
     * alone. A source channel "contact:<joint>" (index 0; LeftFoot,
     * RightToeBase, LeftHand, ...) replaces the detection for that joint:
     * contact where its value is above 0.5. */
    bool foot_ik;
    /* Hand planting (implies limb_length), the same machinery: a source
     * wrist slow (3D speed under contact_speed; 0 = 10% of the hip height
     * per second) for at least contact_time (0 = 150 ms) is in contact (a
     * hand on a prop or surface) and the target wrist holds still there.
     * The hand must hold its pose too: turning slower than contact_turn
     * (0 = 0.35 rad/s, 20 degrees a second) and staying within a quarter radian of the
     * orientation the contact started with (a hand on a surface keeps
     * its pose; a slow gesture turns it). Without a query these two
     * together decide: low speed alone plants a slow gesture in the air.
     * With contact_query, a hand is in contact only where the query finds
     * a surface within reach of the target wrist (a slow gesture in the
     * air plants nothing), and the held wrist keeps the source's distance
     * from that surface along its normal (a smaller body's hand still
     * reaches the prop). */
    bool hand_ik;
    KlyCharContactQuery contact_query;
    void *contact_user;
    float contact_reach;   /* target metres; 0 = 12% of the target's hip height */
    float contact_height;  /* source metres; 0 = 5% of the source's hip height */
    float contact_speed;   /* source m/s; 0 = 25% of the hip height per second (hands 10%) */
    float contact_time;    /* hands: shortest contact, seconds; 0 = 0.15 */
    float contact_turn;    /* hands: fastest turn of a held hand, rad/s; 0 = 0.35 */
    /* With foot_ik / hand_ik: also write each limb's contacts (how much it
     * is held, 0..1, the eased hold) as channels of KlyCharContacts
     * ("KlyCharContacts.left_foot", ...), for contact IK at play time. */
    bool contact_channels;
    bool no_finger_curl;   /* leave unmapped finger segments at rest */
} KlyCharRetargetDesc;

typedef struct KlyCharRetargetReport {
    uint32_t bones_mapped, bones_dropped;
    uint32_t morphs_mapped, morphs_dropped;
    uint32_t channels_resampled; /* rotation channels whose keys didn't line up, or sampled */
    uint32_t bones_folded;       /* mapped bones that took an unmapped chain's motion */
    uint32_t fingers_curled;     /* finger segments driven by another segment's curl */
    uint32_t contact_samples;    /* samples with a planted foot (both feet summed) */
    uint32_t toe_contact_samples;  /* samples with a planted toe */
    uint32_t hand_contact_samples; /* samples with a planted hand */
    uint32_t finger_shares_observed; /* curled segments whose share came from the source's own segments */
    uint32_t finger_shares_borrowed; /* curled segments of one-bone fingers whose share came from a neighbouring finger */
} KlyCharRetargetReport;

/* out (uninitialised) = src with bone and morph channels renamed and
 * converted for the target; other channels, events and markers are kept.
 * Returns false (out = copy of src) only for invalid input. */
bool kly_char_retarget_clip(const KlyClip *src, const KlyCharRetargetDesc *desc, KlyClip *out,
                            KlyCharRetargetReport *report);

KLY_EXTERN_C_END

#endif
