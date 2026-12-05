/* Klytotech — animation graphs: state machines, blend trees, layers and the
 * KlyAnimator component.
 *
 * A KlyAnimGraph is compact runtime data (no editor graph): parameters,
 * motions (clips and blend trees), layers with their states, transitions
 * and conditions. It is built three ways, all giving the same structure:
 *   - in code, with the kly_anim_graph_* builder calls below;
 *   - from a .kgraph of the `animation` graph type (graph.h), whose compile
 *     callback (kly_anim_graph_type_register) emits kly_anim_graph_write
 *     bytes; kly_anim_library_load_dir compiles .kgraph files it finds;
 *   - from those bytes (kly_anim_graph_read; fuzz-safe).
 *
 * Motions. A clip motion plays one library clip (looping or clamped) at a
 * speed. Blend trees weight their children by parameters:
 *   1D           thresholds on one parameter; the two neighbours of the
 *                value interpolate linearly, clamped at the ends
 *   2D simple directional  positions around the origin (at most one per
 *                direction, plus optionally one at the origin); the input
 *                is triangulated between the two angular neighbours and the
 *                origin motion (or scaled out to them when there is none)
 *   2D freeform directional / cartesian  gradient band interpolation
 *                (Johansen 2009) in polar space (angle scaled by 2) or in
 *                cartesian space: h_i = min_j (1 - (p-p_i).(p_j-p_i) /
 *                |p_j-p_i|^2), clamped at 0 and normalised
 *   direct       each child's weight is its own parameter, unnormalised
 * Children of a blend tree play in sync: every leaf clip follows the
 * state's normalised time. A state's length is the weighted mean of its
 * leaves' lengths (divided by their speeds).
 *
 * States and time. Each layer runs a state machine. A state's time is
 * normalised: 1.0 = one full length (2.5 = halfway through the third loop
 * of a looping motion). Time advances by dt * animator speed * state speed
 * (* the speed parameter, if any) / length.
 *
 * Transitions, checked once per tick per layer, in this order: the layer's
 * any-state transitions, then those of the current state and of every
 * enclosing sub-state machine (innermost first); inside each list, in the
 * order they were added (their priority). The first one whose conditions
 * hold and whose exit time (if any) is reached within this tick fires:
 *   - conditions are read at the start of the tick (parameters set during
 *     the previous tick); triggers a firing transition reads are consumed;
 *   - exit time: with exit_time < 1 it fires each loop when the fractional
 *     time crosses it, otherwise once when the time crosses exit_time;
 *   - timing is exact: an exit-time transition starts at the crossing, not
 *     at the tick boundary; the rest of the tick already counts towards the
 *     transition (and the destination's time, which starts at `offset`);
 *   - duration is seconds (fixed_duration) or a fraction of the source
 *     state's length; the weight of the destination is elapsed / duration
 *     (linear); the transition completes on the tick elapsed reaches it.
 * Interruption (while a transition runs): interruption_source says whose
 * transitions may interrupt it: none, source, destination, source then
 * destination, destination then source. With ordered_interruption, source
 * transitions only interrupt if they come before the running one. Any-state
 * transitions are checked first and interrupt anything but a transition
 * whose source is NONE. An interruption freezes the current blend (source
 * and destination times and the weight) as the new source, Unity-style; a
 * frozen source interrupted again keeps a chain of snapshots (each blended
 * over the ones before it), up to KLY_ANIM_MAX_FROZEN_LINKS links beyond
 * the first pair, after which the oldest pair collapses to its heavier
 * half. Exit times are crossed in either direction: with a negative speed
 * an exit time fires when the time falls through it (exit_time < 1: each
 * loop).
 * Sub-state machines are flattened: entering one enters its default state.
 * A machine's own transitions (from its node) apply to every state inside
 * it by default, checked after the state's own transitions, innermost
 * machine first: a "leave the whole group when hurt" transition needs no
 * exit wiring. A machine marked `exit_only` behaves exactly like a Unity
 * sub-state machine instead: its node's transitions are taken only when
 * one of its states goes to `exit` (import Unity controllers with every
 * machine exit_only). Leaving one through `exit` is Unity's: the
 * transitions from the machine node (KLY_ANIM_FROM_MACHINE | m, not those
 * to exit themselves) are evaluated in priority order on their conditions
 * alone, and the first that holds gives the destination (its triggers are
 * consumed); otherwise the enclosing machine's default state. The exit
 * transition's own timing is used.
 *
 * Layers combine in order: layer 0 is the base, each later layer blends over
 * the result with its weight (runtime-settable) under its bone mask
 * (override: lerp/nlerp; additive: the layer's pose relative to the rest
 * pose, or with KLY_ADDITIVE_FIRST_FRAME relative to the same motions
 * sampled at their clips' first frames, added). A synced layer runs no
 * machine of its own: it follows another layer's states and times with its
 * own motions per state (states without an override keep the source
 * layer's motion). Without sync_timing the synced layer follows the source
 * layer's normalised times (its clips stretch to the source's lengths);
 * with sync_timing (Unity's "Timing") the state lengths of the source
 * layer are the mixture of its own and the synced layer's, weighted by the
 * synced layer's weight, so both play at a shared speed.
 *
 * Root motion comes from layer 0 by default (KLY_LAYER_ROOT_AUTO); a layer
 * set to KLY_LAYER_ROOT_ON contributes too and KLY_LAYER_ROOT_OFF never
 * does. Inside a layer each leaf's root delta is blended by its weight
 * (transitions included); layers combine in order like their poses
 * (override: lerp / nlerp by the layer weight times its mask at the root
 * bone; additive: added with that weight). Events fire from every leaf
 * clip with a weight > 0 whose playback crosses them (KlyAnimEvent.weight
 * says how much the clip contributed); frozen sources fire none.
 *
 * Evaluation collects each live state's blend-tree leaves once per tick
 * (cached per state: rates, transitions, sampling, events and root motion
 * reuse them).
 *
 * KlyAnimator component: graph id (library), speed, root motion, the
 * parameter values by name and the per-layer runtime state. Everything is
 * reflected, so saves (mid-transition included), digests and the inspector
 * see it; kly_anim (anim.h) evaluates animators inside Anim.tick: the
 * animator writes the rig's pose instead of a KlyAnimPlayer, then morph
 * overrides, timeline overlays, drivers and constraints run on top, then
 * root motion is applied. Parameters set by gameplay in Update are read at
 * the next tick. Deterministic for any number of threads. */
#ifndef KLY_ANIM_GRAPH_H
#define KLY_ANIM_GRAPH_H

#include "anim.h"
#include "graph.h"

KLY_EXTERN_C_BEGIN

#define KLY_ANIM_NONE UINT32_MAX

/* ---- graph data -------------------------------------------------------------- */

typedef enum KlyAnimParamType {
    KLY_ANIM_PARAM_FLOAT,
    KLY_ANIM_PARAM_INT,
    KLY_ANIM_PARAM_BOOL,
    KLY_ANIM_PARAM_TRIGGER,
} KlyAnimParamType;

typedef struct KlyAnimParamDef {
    char *name;
    uint32_t type;           /* KlyAnimParamType */
    float value;             /* default */
    uint32_t node;           /* source .kgraph node (live debug), 0 = none */
} KlyAnimParamDef;

typedef enum KlyAnimMotionType {
    KLY_MOTION_CLIP,
    KLY_MOTION_BLEND_1D,
    KLY_MOTION_BLEND_2D_SIMPLE,
    KLY_MOTION_BLEND_2D_DIRECTIONAL, /* freeform directional (polar gradient bands) */
    KLY_MOTION_BLEND_2D_CARTESIAN,   /* freeform cartesian */
    KLY_MOTION_BLEND_DIRECT,
    KLY_MOTION_TYPE_COUNT,
} KlyAnimMotionType;

typedef struct KlyAnimMotion {
    uint32_t type;           /* KlyAnimMotionType */
    uint64_t clip;           /* clip motions: library clip id */
    bool loop;               /* clip motions */
    float speed;             /* clip motions: playback multiplier (0 = 1) */
    uint32_t param_x, param_y; /* blend parameters (index), KLY_ANIM_NONE */
    uint32_t first_child, child_count; /* into children */
    uint32_t node;
} KlyAnimMotion;

typedef struct KlyAnimBlendChild {
    uint32_t parent;         /* the blend motion */
    uint32_t motion;
    float threshold;         /* 1D */
    KlyVec2 pos;             /* 2D */
    uint32_t param;          /* direct: weight parameter */
} KlyAnimBlendChild;

/* A (sub-)state machine. Machine 0 of each layer is the layer's root. */
typedef struct KlyAnimMachine {
    char *name;
    uint32_t parent;         /* enclosing machine (global index), KLY_ANIM_NONE for roots */
    uint32_t default_state;  /* global state index entered when entering the machine */
    uint32_t layer;
    uint32_t node;
    bool exit_only;          /* its transitions are taken only on exit (Unity), not from inside */
} KlyAnimMachine;

typedef struct KlyAnimState {
    char *name;
    uint32_t layer, machine;
    uint32_t motion;         /* KLY_ANIM_NONE = rest pose */
    float speed;             /* 0 = 1 */
    uint32_t speed_param;    /* multiplies speed, KLY_ANIM_NONE */
    float cycle_offset;      /* normalised start time on entry */
    uint32_t node;
} KlyAnimState;

typedef enum KlyAnimCondOp {
    KLY_COND_IF,             /* bool true / trigger set / number != 0 */
    KLY_COND_IF_NOT,
    KLY_COND_GREATER,
    KLY_COND_LESS,
    KLY_COND_EQUALS,
    KLY_COND_NOT_EQUAL,
    KLY_COND_OP_COUNT,
} KlyAnimCondOp;

typedef struct KlyAnimCondition {
    uint32_t param;
    uint32_t op;             /* KlyAnimCondOp */
    float value;
} KlyAnimCondition;

typedef enum KlyAnimInterruption {
    KLY_INTERRUPT_NONE,
    KLY_INTERRUPT_SOURCE,
    KLY_INTERRUPT_DESTINATION,
    KLY_INTERRUPT_SOURCE_THEN_DESTINATION,
    KLY_INTERRUPT_DESTINATION_THEN_SOURCE,
    KLY_INTERRUPT_COUNT,
} KlyAnimInterruption;

/* Transition sources: a state, a machine (applies to its states), any state. */
#define KLY_ANIM_ANY_STATE 0xFFFFFFFEu
#define KLY_ANIM_FROM_MACHINE 0x80000000u /* | machine index */
/* Destination: a state, a machine (its default state) or the exit of the
 * source's machine. */
#define KLY_ANIM_TO_EXIT 0xFFFFFFFDu
/* KlyAnimLayerState.transition of a scripted cross fade (kly_animator_
 * cross_fade): no graph transition, never interrupted. */
#define KLY_ANIM_CROSS_FADE INT32_MAX

typedef struct KlyAnimTransition {
    uint32_t layer;
    uint32_t from;           /* state, KLY_ANIM_FROM_MACHINE | m, KLY_ANIM_ANY_STATE */
    uint32_t to;             /* state (resolved: always a state after finish) */
    float duration;          /* seconds, or a fraction of the source's length */
    bool fixed_duration;
    float offset;            /* destination's normalised start time */
    bool has_exit_time;
    float exit_time;
    uint32_t interruption;   /* KlyAnimInterruption */
    bool ordered_interruption;
    bool can_transition_to_self; /* any-state transitions only */
    uint32_t first_condition, condition_count;
    uint32_t node;
} KlyAnimTransition;

typedef enum KlyAnimLayerBlend {
    KLY_LAYER_OVERRIDE,
    KLY_LAYER_ADDITIVE,
} KlyAnimLayerBlend;

/* Reference pose of an additive layer. */
typedef enum KlyAnimAdditiveRef {
    KLY_ADDITIVE_REST,       /* the rig's rest pose */
    KLY_ADDITIVE_FIRST_FRAME, /* the layer's motions at their clips' first frames */
} KlyAnimAdditiveRef;

/* Root motion of a layer. */
typedef enum KlyAnimLayerRoot {
    KLY_LAYER_ROOT_AUTO,     /* layer 0 only */
    KLY_LAYER_ROOT_ON,
    KLY_LAYER_ROOT_OFF,
} KlyAnimLayerRoot;

typedef struct KlyAnimLayerDef {
    char *name;
    uint32_t blend;          /* KlyAnimLayerBlend */
    float weight;            /* default weight (layer 0 is always 1) */
    uint32_t machine;        /* root machine */
    uint32_t sync;           /* synced layer: source layer, KLY_ANIM_NONE */
    char *mask;              /* bone names, comma separated ("" = no mask) */
    bool mask_children;      /* the named bones and their descendants */
    uint32_t node;
    uint32_t additive_ref;   /* KlyAnimAdditiveRef (additive layers) */
    uint32_t root_motion;    /* KlyAnimLayerRoot */
    bool sync_timing;        /* synced layers: lengths mix with the source's (Unity's Timing) */
} KlyAnimLayerDef;

/* Motion override of a synced layer: state of the source layer -> motion. */
typedef struct KlyAnimSyncMotion {
    uint32_t layer, state, motion;
} KlyAnimSyncMotion;

typedef struct KlyAnimGraph {
    char *name;
    KlyVec(KlyAnimParamDef) params;
    KlyVec(KlyAnimMotion) motions;
    KlyVec(KlyAnimBlendChild) children;
    KlyVec(KlyAnimLayerDef) layers;
    KlyVec(KlyAnimMachine) machines;
    KlyVec(KlyAnimState) states;
    KlyVec(KlyAnimTransition) transitions; /* grouped by layer after finish, priority order */
    KlyVec(KlyAnimCondition) conditions;
    KlyVec(KlyAnimSyncMotion) sync_motions;
    KlyVec(uint64_t) clips;  /* every clip id the motions use, sorted, unique (after finish) */
    bool finished;
} KlyAnimGraph;

KlyAnimGraph *kly_anim_graph_create(const char *name);
void kly_anim_graph_destroy(KlyAnimGraph *g);
KlyAnimGraph *kly_anim_graph_clone(const KlyAnimGraph *g);
uint64_t kly_anim_graph_hash(const KlyAnimGraph *g);

/* ---- builder (indices are returned; KLY_ANIM_NONE on bad input) ---- */

uint32_t kly_anim_graph_add_param(KlyAnimGraph *g, const char *name, KlyAnimParamType type, float value);
uint32_t kly_anim_graph_add_clip(KlyAnimGraph *g, uint64_t clip, bool loop, float speed);
/* param_y is ignored by 1D and direct trees. */
uint32_t kly_anim_graph_add_blend(KlyAnimGraph *g, KlyAnimMotionType type, uint32_t param_x, uint32_t param_y);
/* Children are kept in the order added (1D trees sort by threshold at finish). */
bool kly_anim_graph_add_child_1d(KlyAnimGraph *g, uint32_t blend, uint32_t motion, float threshold);
bool kly_anim_graph_add_child_2d(KlyAnimGraph *g, uint32_t blend, uint32_t motion, KlyVec2 pos);
bool kly_anim_graph_add_child_direct(KlyAnimGraph *g, uint32_t blend, uint32_t motion, uint32_t param);
/* Adds a layer and its root machine. */
uint32_t kly_anim_graph_add_layer(KlyAnimGraph *g, const char *name, KlyAnimLayerBlend blend, float weight);
bool kly_anim_graph_set_layer_mask(KlyAnimGraph *g, uint32_t layer, const char *bones, bool children);
/* Makes `layer` follow `source`'s states (its own machine stays empty). */
bool kly_anim_graph_set_layer_sync(KlyAnimGraph *g, uint32_t layer, uint32_t source);
bool kly_anim_graph_sync_motion(KlyAnimGraph *g, uint32_t layer, uint32_t state, uint32_t motion);
/* Additive reference, root motion and sync timing of a layer. */
typedef struct KlyAnimLayerOptions {
    KlyAnimAdditiveRef additive_ref;
    KlyAnimLayerRoot root_motion;
    bool sync_timing;
} KlyAnimLayerOptions;
bool kly_anim_graph_set_layer_options(KlyAnimGraph *g, uint32_t layer, const KlyAnimLayerOptions *opt);
/* Machine transitions taken only when one of its states exits (Unity's
 * sub-state machines); off by default (they also apply from inside). */
bool kly_anim_graph_set_machine_exit_only(KlyAnimGraph *g, uint32_t machine, bool exit_only);
uint32_t kly_anim_graph_layer_machine(const KlyAnimGraph *g, uint32_t layer);
uint32_t kly_anim_graph_add_machine(KlyAnimGraph *g, uint32_t parent, const char *name);
/* The first state added to a machine is its default until set. */
uint32_t kly_anim_graph_add_state(KlyAnimGraph *g, uint32_t machine, const char *name, uint32_t motion);
bool kly_anim_graph_set_default(KlyAnimGraph *g, uint32_t machine, uint32_t state);

typedef struct KlyAnimTransitionDesc {
    float duration;
    bool fixed_duration;
    float offset;
    bool has_exit_time;
    float exit_time;
    KlyAnimInterruption interruption;
    bool ordered_interruption;
    bool can_transition_to_self;
} KlyAnimTransitionDesc;

/* from: a state, KLY_ANIM_FROM_MACHINE | machine, or KLY_ANIM_ANY_STATE
 * (needs `layer`; otherwise layer is taken from `from`). to: a state,
 * KLY_ANIM_FROM_MACHINE | machine (enters its default state) or
 * KLY_ANIM_TO_EXIT. */
uint32_t kly_anim_graph_add_transition(KlyAnimGraph *g, uint32_t layer, uint32_t from, uint32_t to,
                                       const KlyAnimTransitionDesc *desc);
bool kly_anim_graph_add_condition(KlyAnimGraph *g, uint32_t transition, uint32_t param, KlyAnimCondOp op, float value);
/* Validates and resolves (machine targets, exits, child order, clip list).
 * Errors are appended to err (optional). Idempotent. */
bool kly_anim_graph_finish(KlyAnimGraph *g, KlyStrBuf *err);

/* Lookups by name (KLY_ANIM_NONE if absent). States are searched in the layer. */
uint32_t kly_anim_graph_find_param(const KlyAnimGraph *g, const char *name);
uint32_t kly_anim_graph_find_layer(const KlyAnimGraph *g, const char *name);
uint32_t kly_anim_graph_find_state(const KlyAnimGraph *g, uint32_t layer, const char *name);

/* Blend tree weights of one blend motion's direct children for the given
 * parameter values (out: child_count entries). The formulas above; exposed
 * for tools and tests. */
void kly_anim_blend_weights(const KlyAnimGraph *g, uint32_t motion, const float *params, float *out);

/* ---- compact binary form (what the graph compiler emits) ---- */

#define KLY_ANIM_GRAPH_MAGIC 0x4b414752u /* "RGAK" */
void kly_anim_graph_write(const KlyAnimGraph *g, KlyBinWriter *w);
/* NULL (message in err) on malformed data; the result is finished. */
KlyAnimGraph *kly_anim_graph_read(const void *data, size_t size, KlyStrBuf *err);

/* ---- the `animation` graph type (.kgraph) ----------------------------------------
 * Node set (pins: motion = a motion output, flow = transition flow,
 * machine = membership of states in a layer or sub-machine):
 *   anim.parameter   name, type (float/int/bool/trigger), value
 *   anim.layer       name, blend (override/additive), weight, mask
 *                    (comma-separated bones), mask_children, sync (name of
 *                    the source layer), order, additive_reference (rest /
 *                    first_frame), root_motion (auto / on / off),
 *                    sync_timing; out `states` (machine)
 *   anim.machine     a sub-state machine: name, default_state, exit_only;
 *                    in `parent` (machine), out `states` (machine); in
 *                    `enter` (flow), out `exit` (flow: its transitions apply
 *                    to its states, or only on exit with exit_only)
 *   anim.state       name, speed, speed_param, cycle_offset, is_default;
 *                    in `parent` (machine), in `motion`, in `enter` (flow,
 *                    multi), out `exit` (flow)
 *   anim.any_state   in `parent` (machine: the layer), out `exit` (flow)
 *   anim.exit        in `enter` (flow): goes to the enclosing machine's default
 *   anim.transition  duration, fixed_duration, offset, has_exit_time,
 *                    exit_time, interruption, ordered, can_self, priority,
 *                    conditions ("speed > 0.5 && wave && !hurt", the
 *                    operators > < == != and ! on parameters; triggers and
 *                    bools by name); in `from` (flow), out `to` (flow)
 *   anim.clip        clip (asset), loop, speed; out `motion`
 *   anim.blend1d     param, thresholds (one per child); pins child0..childN
 *   anim.blend2d     mode (simple/directional/cartesian), param_x, param_y,
 *                    positions (x y pairs, one per child); pins child0..
 *   anim.direct      params (comma-separated weight parameters); pins child0..
 *   anim.sync_motion state (name in the synced layer's source); in `layer`
 *                    (machine: the synced layer's states pin), in `motion`
 * Transitions of one source are prioritised by `priority`, then node id.
 * The compiler reports unknown parameters, states outside a layer, states
 * with several machines, missing defaults and condition syntax errors as
 * node diagnostics. */
#define KLY_ANIM_GRAPH_TYPE "animation"
KlyGraphType *kly_anim_graph_type_register(KlyGraphRegistry *reg);

/* Props of the node types (registered into the graph registry's type
 * registry by kly_anim_graph_type_register; strings may be NULL = empty). */
#define KLY_ANIM_NODE_PARAMETER_FIELDS(F)                        \
    F(KlyString, name, KLY_NONE)                                 \
    F(KlyString, type, KLY_ENUM("float int bool trigger")) /* float (default) */ \
    F(float, value, KLY_NONE)
KLY_COMPONENT(KlyAnimNodeParameter, KLY_ANIM_NODE_PARAMETER_FIELDS)
#define KLY_ANIM_NODE_LAYER_FIELDS(F)                            \
    F(KlyString, name, KLY_NONE)                                 \
    F(KlyString, blend, KLY_ENUM("override additive")) /* override (default) */ \
    F(float, weight, KLY_RANGE(0.0, 1.0))                        \
    F(KlyString, mask, KLY_NONE)                                 \
    F(bool, mask_children, KLY_NONE)                             \
    F(KlyString, sync, KLY_NONE)                                 \
    F(int32_t, order, KLY_NONE)                                  \
    F(KlyString, additive_reference, KLY_ENUM("rest first_frame")) /* rest (default) */ \
    F(KlyString, root_motion, KLY_ENUM("auto on off")) /* auto (default) */ \
    F(bool, sync_timing, KLY_NONE)
KLY_COMPONENT(KlyAnimNodeLayer, KLY_ANIM_NODE_LAYER_FIELDS)
#define KLY_ANIM_NODE_MACHINE_FIELDS(F)                          \
    F(KlyString, name, KLY_NONE)                                 \
    F(KlyString, default_state, KLY_NONE)                        \
    F(bool, exit_only, KLY_NONE)
KLY_COMPONENT(KlyAnimNodeMachine, KLY_ANIM_NODE_MACHINE_FIELDS)
#define KLY_ANIM_NODE_STATE_FIELDS(F)                            \
    F(KlyString, name, KLY_NONE)                                 \
    F(float, speed, KLY_NONE)                                    \
    F(KlyString, speed_param, KLY_NONE)                          \
    F(float, cycle_offset, KLY_NONE)                             \
    F(bool, is_default, KLY_NONE)
KLY_COMPONENT(KlyAnimNodeState, KLY_ANIM_NODE_STATE_FIELDS)
#define KLY_ANIM_NODE_TRANSITION_FIELDS(F)                       \
    F(float, duration, KLY_RANGE(0.0, 1000.0))                   \
    F(bool, fixed_duration, KLY_NONE)                            \
    F(float, offset, KLY_NONE)                                   \
    F(bool, has_exit_time, KLY_NONE)                             \
    F(float, exit_time, KLY_NONE)                                \
    F(KlyString, interruption, KLY_ENUM("none source destination source_then_destination destination_then_source")) \
    F(bool, ordered, KLY_NONE)                                   \
    F(bool, can_self, KLY_NONE)                                  \
    F(int32_t, priority, KLY_NONE)                               \
    F(KlyString, conditions, KLY_NONE)
KLY_COMPONENT(KlyAnimNodeTransition, KLY_ANIM_NODE_TRANSITION_FIELDS)
#define KLY_ANIM_NODE_CLIP_FIELDS(F)                             \
    F(uint64_t, clip, KLY_ASSET_REF_OF("@clip"))                 \
    F(bool, loop, KLY_NONE)                                      \
    F(float, speed, KLY_NONE)
KLY_COMPONENT(KlyAnimNodeClip, KLY_ANIM_NODE_CLIP_FIELDS)
#define KLY_ANIM_NODE_BLEND1D_FIELDS(F)                          \
    F(KlyString, param, KLY_NONE)                                \
    F(KlyVec(float), thresholds, KLY_NONE)
KLY_COMPONENT(KlyAnimNodeBlend1D, KLY_ANIM_NODE_BLEND1D_FIELDS)
#define KLY_ANIM_NODE_BLEND2D_FIELDS(F)                          \
    F(KlyString, mode, KLY_ENUM("simple directional cartesian")) /* directional (default) */ \
    F(KlyString, param_x, KLY_NONE)                              \
    F(KlyString, param_y, KLY_NONE)                              \
    F(KlyVec(float), positions, KLY_NONE)
KLY_COMPONENT(KlyAnimNodeBlend2D, KLY_ANIM_NODE_BLEND2D_FIELDS)
#define KLY_ANIM_NODE_DIRECT_FIELDS(F) F(KlyString, params, KLY_NONE)
KLY_COMPONENT(KlyAnimNodeDirect, KLY_ANIM_NODE_DIRECT_FIELDS)
#define KLY_ANIM_NODE_SYNC_MOTION_FIELDS(F) F(KlyString, state, KLY_NONE)
KLY_COMPONENT(KlyAnimNodeSyncMotion, KLY_ANIM_NODE_SYNC_MOTION_FIELDS)
/* Compiles a .kgraph of the animation type straight to a graph (NULL with
 * diagnostics on errors). */
KlyAnimGraph *kly_anim_graph_compile(const KlyGraph *g, KlyGraphDiagList *diags);
/* Compiles .kgraph source text of the animation type (NULL, logged with
 * `path`, otherwise); the graph is named after the path's base name. */
KlyAnimGraph *kly_anim_graph_compile_text(KlyStr text, const char *path);
/* The cook of an animation .kgraph (the asset database's .kgraph importer
 * calls it for graphs of this type): source text -> kly_anim_graph_write
 * bytes appended to payload. False with the first error in err. */
bool kly_anim_graph_cook(KlyStr source, KlyStrBuf *payload, char *err, size_t cap);
/* A cooked payload holds an animation graph (starts with the magic). */
bool kly_anim_graph_is_cooked(const void *data, size_t size);

/* ---- library ---- */

/* The library takes ownership (finishing it); an existing id is replaced
 * and animators rebind, keeping their state by layer and state name. */
void kly_anim_library_add_graph(KlyAnimLibrary *lib, uint64_t id, KlyAnimGraph *g);
const KlyAnimGraph *kly_anim_library_graph(const KlyAnimLibrary *lib, uint64_t id);
/* Id of a .kgraph / .ktimeline asset without a .kmeta: its path under the
 * assets directory, hashed (kly_hash_cstr(rel) | 1). */
uint64_t kly_anim_asset_id(const char *rel_path);

/* ---- the KlyAnimator component ------------------------------------------------------ */

#define KLY_ANIM_PARAM_VALUE_FIELDS(F)                           \
    F(KlyString, name, KLY_NONE)                                 \
    F(float, value, KLY_NONE)
KLY_COMPONENT(KlyAnimParamValue, KLY_ANIM_PARAM_VALUE_FIELDS)

/* A link of a layer's frozen-source chain (read-only): the snapshot of a
 * state at a normalised time, blended over the links before it (and the
 * layer's frozen pair) with `weight`. */
#define KLY_ANIM_MAX_FROZEN_LINKS 4u
#define KLY_ANIM_FROZEN_LINK_FIELDS(F)                           \
    F(uint32_t, layer, KLY_NONE)                                 \
    F(uint32_t, state, KLY_NONE)                                 \
    F(float, time, KLY_NONE)                                     \
    F(float, weight, KLY_NONE)
KLY_COMPONENT(KlyAnimFrozenLink, KLY_ANIM_FROZEN_LINK_FIELDS)

/* Runtime state of one layer (read-only: written by the animator). */
#define KLY_ANIM_LAYER_STATE_FIELDS(F)                           \
    F(uint32_t, state, KLY_NONE)                                 \
    F(float, time, KLY_NONE)                                     \
    F(int32_t, transition, KLY_NONE)                             \
    F(uint32_t, next_state, KLY_NONE)                            \
    F(float, next_time, KLY_NONE)                                \
    F(float, elapsed, KLY_UNITS("s"))                            \
    F(float, duration, KLY_UNITS("s"))                           \
    F(bool, frozen, KLY_NONE)                                    \
    F(uint32_t, frozen_state, KLY_NONE)                          \
    F(float, frozen_time, KLY_NONE)                              \
    F(uint32_t, frozen_next, KLY_NONE)                           \
    F(float, frozen_next_time, KLY_NONE)                         \
    F(float, frozen_weight, KLY_NONE)                            \
    F(float, weight, KLY_RANGE(0.0, 1.0))
KLY_COMPONENT(KlyAnimLayerState, KLY_ANIM_LAYER_STATE_FIELDS)

/* graph: library graph id. params / layers are kept in the graph's order
 * (synced by name when the graph changes). `layers[i].weight` may be set
 * by gameplay. ready: the state was initialised for this graph. */
#define KLY_ANIMATOR_FIELDS(F)                                   \
    F(uint64_t, graph, KLY_ASSET_REF_OF("kgraph:animation"))     \
    F(float, speed, KLY_RANGE(-100.0, 100.0))                    \
    F(bool, playing, KLY_NONE)                                   \
    F(uint32_t, root_motion, KLY_ENUM("None Horizontal Vertical Horizontal+vertical Turn Horizontal+turn Vertical+turn All")) \
    F(int32_t, root_bone, KLY_NONE)                              \
    F(KlyVec(KlyAnimParamValue), params, KLY_NONE)               \
    F(KlyVec(KlyAnimLayerState), layers, KLY_READ_ONLY)          \
    F(uint64_t, ready, KLY_HIDDEN)                               \
    F(KlyVec(KlyAnimFrozenLink), frozen_links, KLY_READ_ONLY)
KLY_COMPONENT(KlyAnimator, KLY_ANIMATOR_FIELDS)

/* Registers KlyAnimParamValue, KlyAnimLayerState, KlyAnimFrozenLink and KlyAnimator (idempotent;
 * kly_anim_register_components calls it). */
void kly_animator_register(KlyEcs *ecs);

/* Parameters by name (false if the entity has no such parameter yet: the
 * list fills in at the animator's first tick, or call kly_animator_init). */
bool kly_animator_set(KlyEcs *ecs, KlyEntity e, const char *param, float value);
bool kly_animator_get(const KlyEcs *ecs, KlyEntity e, const char *param, float *out);
static inline bool kly_animator_set_bool(KlyEcs *ecs, KlyEntity e, const char *p, bool v) {
    return kly_animator_set(ecs, e, p, v ? 1.0f : 0.0f);
}
static inline bool kly_animator_trigger(KlyEcs *ecs, KlyEntity e, const char *p) { return kly_animator_set(ecs, e, p, 1.0f); }
/* Initialises params and layers for the component's graph now (otherwise
 * the next tick does). */
bool kly_animator_init(KlyAnim *a, KlyEntity e);

/* ---- inspection, preview and live debugging (editor) ---- */

typedef struct KlyAnimLayerInfo {
    const char *name;
    float weight;
    uint32_t state;              /* current (source) state */
    const char *state_name;
    float time;                  /* normalised */
    uint32_t next_state;         /* KLY_ANIM_NONE outside transitions */
    const char *next_state_name;
    float next_time;
    float progress;              /* transition progress 0..1 (0 outside transitions) */
    int32_t transition;          /* graph transition index, -1 */
    bool frozen;                 /* the source is a frozen (interrupted) blend */
    uint32_t frozen_links;       /* further snapshots chained onto it */
} KlyAnimLayerInfo;

/* Fills up to cap layers; returns the layer count (0 without an animator
 * or graph). Strings point into the library's graph. */
uint32_t kly_animator_inspect(const KlyAnim *a, KlyEntity e, KlyAnimLayerInfo *out, uint32_t cap);
/* Jumps a layer to a state at a normalised time, cancelling transitions
 * (editor preview, cutscenes, scrubbing). */
bool kly_animator_play(KlyAnim *a, KlyEntity e, uint32_t layer, const char *state, float time);
/* Starts a transition now, as if it had fired ("cross fade"). */
bool kly_animator_cross_fade(KlyAnim *a, KlyEntity e, uint32_t layer, const char *state, float duration_s,
                             float offset);
/* Weights of the last tick: per motion of the graph (blend trees and clips:
 * the effective weight in the final pose), up to cap. */
uint32_t kly_animator_motion_weights(const KlyAnim *a, KlyEntity e, float *out, uint32_t cap);
/* Live-debug reports (graph.h) for the graph nodes of the animator's
 * active states, transitions and motions ("node active"), parameter
 * values (pin "value") and blend weights (pin "weight"), for `frame`.
 * Returns the count (up to cap). Only nodes the graph was compiled from
 * (node != 0) are reported. */
uint32_t kly_animator_debug(const KlyAnim *a, KlyEntity e, uint64_t frame, KlyGraphDebugReport *out, uint32_t cap);

KLY_EXTERN_C_END

#endif
