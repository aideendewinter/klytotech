/* Klytotech animation — internals shared by the anim module's .c files. */
#ifndef KLY_ANIM_INTERNAL_H
#define KLY_ANIM_INTERNAL_H

#include "kly/anim.h"
#include "kly/log.h"

/* Blender inserts keys with handles one frame away; at 24 fps. */
#define ANIM_DEFAULT_HANDLE (1.0f / 24.0f)
/* Blender's default elastic period (4.1 frames) at 24 fps. */
#define ANIM_DEFAULT_PERIOD (4.1f / 24.0f)
#define ANIM_MAX_MODS 16u

/* Value of a bezier segment from k0 to k1 at time t (Blender's handle
 * correction + solve). */
float anim_bezier_segment(const KlyKeyframe *k0, const KlyKeyframe *k1, float t);

/* A rig slot's value only when this pose wrote it (never adds a slot). */
bool anim_pose_read_written(const KlyRig *r, const KlyPose *p, const char *path, uint32_t index, float *out);

/* Driver chains (anim_ecs.c): the rig props a binding's channels write
 * (mask[prop] = 1), and the prop a channel path names on the rig (-1 when
 * the rig has no such slot; never adds one). */
void anim_binding_mark_props(const KlyClipBinding *b, uint8_t *mask, uint32_t count);
int32_t anim_rig_channel_prop(const KlyRig *r, const char *path, uint32_t index);

/* A saved property slot made again with its flags (anim_ecs.c's saves);
 * the slot index, or -1. */
int32_t anim_rig_slot_restore(KlyRig *r, uint32_t kind, const char *entity_path, const char *property, uint32_t index,
                              uint32_t rotation_mode, bool discrete);

/* ---- animators (anim_animator.c), driven by the ECS layer ---- */

#include "kly/anim_graph.h"

typedef struct AnimatorEvent {
    uint64_t clip;
    uint32_t event;          /* index into the clip's events */
    float weight;
} AnimatorEvent;

typedef struct Animator Animator;

Animator *animator_create(void);
void animator_destroy(Animator *an);
/* Main thread: binds every clip of the graph to the rig (adds slots). */
void animator_bind(Animator *an, const KlyAnimGraph *g, const KlyAnimLibrary *lib, KlyRig *rig, const KlySkeleton *skel,
                   int32_t root_bone, uint32_t root_flags);
const KlyAnimGraph *animator_graph(const Animator *an);
/* Main thread: state in from the component (initialising it for the
 * graph when needed), and back out after evaluation. */
void animator_pull(Animator *an, KlyAnimator *c);
void animator_push(const Animator *an, KlyAnimator *c);
/* Any thread (own data only): advance by dt and write the pose (reset to
 * rest by the caller), root motion delta and events. */
void animator_eval(Animator *an, float dt, KlyPose *out, KlyTransform *root_delta);
const AnimatorEvent *animator_events(const Animator *an, uint32_t *count);
/* The rig props any clip of the bound graph writes (mask[prop] = 1): a
 * conservative union over every state's clips, known before evaluation. */
void animator_mark_props(const Animator *an, uint8_t *mask, uint32_t count);
bool animator_has_root_motion(const Animator *an);
const float *animator_motion_weights(const Animator *an, uint32_t *count);
/* Initialises a component's params and layers for g (keeps parameter
 * values by name; layer states by state name when `names` maps the old
 * states, else by index when valid). */
void animator_init_component(KlyAnimator *c, const KlyAnimGraph *g);
/* The library's private graph registry (for .kgraph loading). */
KlyAnimGraph *anim_library_compile_kgraph(KlyStr text, const char *path);

#endif
