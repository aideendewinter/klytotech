/* Klytotech — virtual cameras, camera brains, blends, behaviours.
 *
 * Cinemachine-style cameras as ECS components. A virtual camera
 * (KlyVirtualCamera) is an entity whose KlyTransform the camera system
 * drives each tick from its behaviours:
 *
 *   body (where it is; the first present, in this order)
 *     KlyCamDolly        along a library KlySpline, path position by hand or
 *                        auto-dolly (closest point to the follow target)
 *     KlyCamThirdPerson  over the shoulder of the follow target: yaw/pitch
 *                        (input or the target's heading), shoulder offset,
 *                        arm, distance, physics collision pull-in
 *     KlyCamOrbital      around the follow target at a radius; heading and
 *                        elevation driven by input
 *     KlyCamFraming      keeps the follow target at a screen point and
 *                        distance (framing transposer: dead / soft zones)
 *     KlyCamFollow       transposer: an offset from the follow target in
 *                        world, target-local or target-heading axes
 *     (none)             fixed: the camera stays where it is placed
 *   aim (where it looks; the first present)
 *     KlyCamGroupFraming aims at a KlyCamTargetGroup's centre and zooms
 *                        (FOV) or dollies so the group fills framing_size
 *     KlyCamComposer     keeps the look-at target in a dead zone, eases it
 *                        back from the soft zone, never lets it out
 *     KlyCamHardLookAt   looks straight at the look-at target
 *     (none)             keeps the body's rotation (orbital, third person,
 *                        dolly: along the path) or the authored one
 *   then KlyCamDeoccluder (keeps the look-at target in sight: sphere casts
 *   from the target to the camera; pull in, or move around the obstacle at
 *   the same height or distance), KlyCamConfiner (box or volume, damped),
 *   KlyCamNoise (Perlin
 *   noise per axis) and KlyCamImpulseListener (impulses from
 *   KlyCamImpulseSource entities). Noise and impulses are offsets in the
 *   camera's local axes kept out of the damped state, so they never feed
 *   back into damping.
 *
 * Damping is Cinemachine's: a damping time T moves a remaining delta d by
 * d * (1 - exp(ln(0.01) * dt / T)) per step (99% of the way after T); 0 is
 * instant. Screen positions are 0..1 with 0.5 the centre, y up.
 *
 * Targets (follow, look_at, groups) are entity GUIDs. Their positions are
 * brought into the camera's zone frame through KlyCameraEnv.frame_xf (the
 * runtime: zone anchors within a world, portal links across worlds), so a
 * camera follows its target through a portal until it crosses itself (as a
 * KlyPortalTraveller). When a target can't be related to the camera's frame
 * at all (a world shift), the camera is relocated next to it (a cut), or,
 * with relocate_blend and a relation through paired worlds
 * (KlyCameraEnv.pair_xf: same cell size and origin), moved to the same
 * place in the target's world and kept going without a cut (brains keep
 * their blends). Cameras attached to an entity that crosses a portal or is
 * relocated ((KlyAttachedTo, e) chains) have their angle state turned with
 * it like the entity's own (kly_camera_on_relocate).
 *
 * Collision and deocclusion cast spheres whenever a physics world is
 * given (KlyCameraEnv.physics): the shapes come from KlyCameraDesc.physics
 * or else from the world's own context.
 *
 * Brains. A KlyCameraBrain on the camera entity a view renders (with a
 * KlyCamera) picks the live virtual camera among the enabled ones on its
 * channels: highest priority wins; on a priority tie the most recently
 * activated one wins (activated = enabled or priority changed; ties within
 * one tick go to the higher GUID, which activates last); on a full tie the
 * lower GUID. A new live camera blends in from the previous one with the
 * brain's custom blend for that (from, to) pair (exact pair, then any ->
 * to, then from -> any, then any -> any), else its default blend. A blend's
 * hint says how positions move: linear, or spherical / cylindrical around
 * the look-at targets (the blended pivot between the two cameras'
 * targets; the targets keep their screen positions on the way). A camera
 * without a look-at target pivots by the brain's hint_pivot: on the other
 * camera's target, else on the last target a live camera of the brain
 * looked at (last_target), else on the point hint_distance (0 = 10 m)
 * along its forward axis; or always on that forward point. A blend
 * interrupted by another change continues from a frozen snapshot of the
 * blended view. A timeline camera track overrides the brain
 * (kly_camera_brain_override, one tick at a time) with its own blend.
 * A KlyStateDrivenCamera is a virtual camera whose output is one of its
 * child cameras, chosen by the current state of an animator layer, with
 * its own blends (per (from, to) camera rules like the brain's, else its
 * default); children it manages are not offered to brains.
 *
 * Ticks. Camera.tick runs in PreRender, after character controllers wrote
 * their positions (cameras follow this tick's movement) and before portal
 * traversal (a camera that crossed a portal moves worlds in the same
 * tick): virtual cameras in GUID order (state-driven ones after the
 * others), then brains in GUID order. Everything is simulation state in
 * components (deterministic, saved, digested), except the outputs of the
 * last tick, which the save's camera chunk carries (kly_camera_attach_save:
 * the next tick reads them before making them again). Rendering may interpolate a
 * brain's output between the last two ticks (kly_camera_brain_present). */
#ifndef KLY_CAMERA_H
#define KLY_CAMERA_H

#include "anim_graph.h"
#include "ecs.h"
#include "physics.h"
#include "portal_types.h"
#include "save.h"

KLY_EXTERN_C_BEGIN

/* ---- components ---------------------------------------------------------------- */

/* How a blend moves the camera's position. */
typedef enum KlyCamBlendHint {
    KLY_CAM_HINT_LINEAR,
    KLY_CAM_HINT_SPHERICAL,     /* orbits the look-at targets: direction slerped, distance lerped */
    KLY_CAM_HINT_CYLINDRICAL,   /* the same about the vertical axis, height lerped */
} KlyCamBlendHint;
#define KLY_CAM_BLEND_HINT_NAMES "Linear Spherical Cylindrical" /* KLY_ENUM */

/* What a spherical / cylindrical blend pivots on for a camera without a
 * look-at target (KlyCameraBrain.hint_pivot). */
typedef enum KlyCamHintPivot {
    KLY_CAM_PIVOT_PREVIOUS_TARGET, /* the other camera's target, else the brain's last target
                                    * (KlyCameraBrain.last_target), else the forward point */
    KLY_CAM_PIVOT_FORWARD,         /* a point hint_distance along the camera's forward axis */
} KlyCamHintPivot;

#define KLY_CAM_BLEND_STYLE_NAMES "Cut Linear EaseInOut EaseIn EaseOut HardIn HardOut Custom" /* KlyCamBlendStyle */
#define KLY_CAM_BLEND_RULE_FIELDS(F)                                    \
    F(uint64_t, from, KLY_ENTITY_GUID)                                  \
    F(uint64_t, to, KLY_ENTITY_GUID)                                    \
    F(uint32_t, style, KLY_ENUM(KLY_CAM_BLEND_STYLE_NAMES))             \
    F(float, time, KLY_UNITS("s"))                                      \
    F(uint64_t, curve, KLY_ASSET_REF_OF("@clip"))                       \
    F(uint32_t, hint, KLY_ENUM(KLY_CAM_BLEND_HINT_NAMES))
KLY_COMPONENT(KlyCamBlendRule, KLY_CAM_BLEND_RULE_FIELDS)

typedef enum KlyCamBlendStyle {
    KLY_CAM_BLEND_CUT,
    KLY_CAM_BLEND_LINEAR,
    KLY_CAM_BLEND_EASE_IN_OUT,  /* smoothstep */
    KLY_CAM_BLEND_EASE_IN,      /* t^2 */
    KLY_CAM_BLEND_EASE_OUT,     /* 1 - (1-t)^2 */
    KLY_CAM_BLEND_HARD_IN,      /* 1 - (1-t)^3: leaves the old shot fast */
    KLY_CAM_BLEND_HARD_OUT,     /* t^3: arrives at the new shot fast */
    KLY_CAM_BLEND_CUSTOM,       /* a library clip's first channel over 0..1 */
    KLY_CAM_BLEND_STYLE_COUNT,
} KlyCamBlendStyle;

/* priority / channel (bit mask; 0 = 1) / enabled; lens (vertical FOV,
 * planes, dutch roll, aspect for screen-space behaviours, 0 = 16:9);
 * follow / look_at: entity GUIDs. activated: recency (read-only). */
#define KLY_VIRTUAL_CAMERA_FIELDS(F)                                    \
    F(int32_t, priority, KLY_NONE)                                      \
    F(uint32_t, channel, KLY_NONE)                                      \
    F(bool, enabled, KLY_NONE)                                          \
    F(float, fov_deg, KLY_RANGE(1.0, 179.0) KLY_UNITS("deg"))           \
    F(float, near_m, KLY_RANGE(0.001, 100.0) KLY_UNITS("m"))            \
    F(float, far_m, KLY_RANGE(1.0, 1e7) KLY_UNITS("m"))                 \
    F(float, dutch_deg, KLY_UNITS("deg"))                               \
    F(float, aspect, KLY_RANGE(0.0, 10.0))                              \
    F(uint64_t, follow, KLY_ENTITY_GUID)                                \
    F(uint64_t, look_at, KLY_ENTITY_GUID)                               \
    F(uint64_t, activated, KLY_READ_ONLY)                               \
    F(int32_t, prev_priority, KLY_HIDDEN)                               \
    F(bool, was_enabled, KLY_HIDDEN)                                    \
    F(bool, warm, KLY_HIDDEN)                                           \
    F(KlyVec3, target_offset, KLY_HIDDEN)                               \
    F(KlyVec3, shake_pos, KLY_HIDDEN)                                   \
    F(KlyQuat, shake_rot, KLY_HIDDEN)                                   \
    F(bool, relocate_blend, KLY_NONE)
KLY_COMPONENT(KlyVirtualCamera, KLY_VIRTUAL_CAMERA_FIELDS)

typedef enum KlyCamBinding {
    KLY_CAM_BIND_WORLD,         /* offset in the zone's axes */
    KLY_CAM_BIND_TARGET,        /* in the target's local axes */
    KLY_CAM_BIND_TARGET_YAW,    /* in the target's heading (yaw only, world up) */
} KlyCamBinding;

/* Transposer: follow target + offset (binding axes), damped per axis
 * (seconds, in binding axes). */
#define KLY_CAM_FOLLOW_FIELDS(F)                                        \
    F(KlyVec3, offset, KLY_UNITS("m"))                                  \
    F(uint32_t, binding, KLY_ENUM("World Target TargetYaw"))            \
    F(KlyVec3, damping, KLY_UNITS("s"))
KLY_COMPONENT(KlyCamFollow, KLY_CAM_FOLLOW_FIELDS)

/* Orbit at `radius` around the follow target (+ height), heading (yaw
 * about +Y, 0 = behind along +Z) and elevation (degrees, state); input
 * actions turn them (deg/s per unit of action value). */
#define KLY_CAM_ORBITAL_FIELDS(F)                                       \
    F(float, radius, KLY_RANGE(0.0, 1000.0) KLY_UNITS("m"))             \
    F(float, height, KLY_UNITS("m"))                                    \
    F(float, heading, KLY_UNITS("deg"))                                 \
    F(float, elevation, KLY_RANGE(-89.0, 89.0) KLY_UNITS("deg"))        \
    F(KlyString, input_x, KLY_NONE)                                     \
    F(KlyString, input_y, KLY_NONE)                                     \
    F(float, speed_x, KLY_UNITS("deg/s"))                               \
    F(float, speed_y, KLY_UNITS("deg/s"))                               \
    F(float, min_elevation, KLY_UNITS("deg"))                           \
    F(float, max_elevation, KLY_UNITS("deg"))                           \
    F(float, damping, KLY_UNITS("s"))
KLY_COMPONENT(KlyCamOrbital, KLY_CAM_ORBITAL_FIELDS)

/* Third person: the rig is target root (damped) -> shoulder (offset x
 * mirrored by side: 0 left, 1 right; yaw axes) -> hand (vertical arm, yaw
 * and pitch axes) -> camera `distance` behind the hand. yaw/pitch (state,
 * degrees) follow input, or the target's heading with follow_heading.
 * Collision: a sphere of `radius` cast up the rig from the target's spine
 * (its root raised by shoulder.y) through the shoulder and hand to the
 * camera on `layers` (0 = static, dynamic and kinematic; hits that overlap
 * at the start of a cast don't block); the camera is
 * pulled in in front of what it hits, moving in with damping_into and back
 * out with damping_out; `distance_now` is the current (read-only) camera
 * distance. */
#define KLY_CAM_THIRD_PERSON_FIELDS(F)                                  \
    F(KlyVec3, shoulder, KLY_UNITS("m"))                                \
    F(float, arm, KLY_UNITS("m"))                                       \
    F(float, side, KLY_RANGE(0.0, 1.0))                                 \
    F(float, distance, KLY_RANGE(0.0, 1000.0) KLY_UNITS("m"))           \
    F(KlyVec3, damping, KLY_UNITS("s"))                                 \
    F(float, yaw, KLY_UNITS("deg"))                                     \
    F(float, pitch, KLY_RANGE(-89.0, 89.0) KLY_UNITS("deg"))            \
    F(bool, follow_heading, KLY_NONE)                                   \
    F(KlyString, input_x, KLY_NONE)                                     \
    F(KlyString, input_y, KLY_NONE)                                     \
    F(float, speed_x, KLY_UNITS("deg/s"))                               \
    F(float, speed_y, KLY_UNITS("deg/s"))                               \
    F(float, min_pitch, KLY_UNITS("deg"))                               \
    F(float, max_pitch, KLY_UNITS("deg"))                               \
    F(bool, collide, KLY_NONE)                                          \
    F(float, radius, KLY_RANGE(0.0, 10.0) KLY_UNITS("m"))               \
    F(uint32_t, layers, KLY_NONE)                                       \
    F(float, damping_into, KLY_UNITS("s"))                              \
    F(float, damping_out, KLY_UNITS("s"))                               \
    F(KlyVec3, root, KLY_HIDDEN)                                        \
    F(float, distance_now, KLY_READ_ONLY)
KLY_COMPONENT(KlyCamThirdPerson, KLY_CAM_THIRD_PERSON_FIELDS)

/* Tracked dolly on library spline `path` (points in the camera's zone
 * frame): position in 0..1 by arc length; auto_dolly puts it at the
 * point of the path closest to the follow target (+ auto_offset), damped
 * (seconds); offset is in the path's frame (x right, y up, z back). */
#define KLY_CAM_DOLLY_FIELDS(F)                                         \
    F(uint64_t, path, KLY_ASSET_REF_OF("kspline"))                      \
    F(float, position, KLY_RANGE(0.0, 1.0))                             \
    F(bool, auto_dolly, KLY_NONE)                                       \
    F(float, auto_offset, KLY_NONE)                                     \
    F(float, damping, KLY_UNITS("s"))                                   \
    F(KlyVec3, offset, KLY_UNITS("m"))
KLY_COMPONENT(KlyCamDolly, KLY_CAM_DOLLY_FIELDS)

typedef enum KlyCamFramingRotation {
    KLY_CAM_FRAMING_KEEP,       /* the camera's own rotation (authored, or its aim's) */
    KLY_CAM_FRAMING_FIXED,      /* yaw / pitch in the zone's axes */
    KLY_CAM_FRAMING_TARGET_YAW, /* yaw relative to the follow target's heading, pitch fixed */
} KlyCamFramingRotation;

/* Framing transposer: the follow target at (screen_x, screen_y) and
 * `distance` in front; the camera only moves while the target leaves the
 * dead zone (sizes are fractions of the screen), is never outside the soft
 * zone, damped per camera axis (seconds). rotation: keep the camera's
 * rotation, or set it from yaw / pitch (degrees) fixed or relative to the
 * target's heading, turning with rotation_damping (seconds) before the
 * framing places the camera. */
#define KLY_CAM_FRAMING_FIELDS(F)                                       \
    F(float, screen_x, KLY_RANGE(0.0, 1.0))                             \
    F(float, screen_y, KLY_RANGE(0.0, 1.0))                             \
    F(float, distance, KLY_RANGE(0.0, 1000.0) KLY_UNITS("m"))           \
    F(float, dead_w, KLY_RANGE(0.0, 2.0))                               \
    F(float, dead_h, KLY_RANGE(0.0, 2.0))                               \
    F(float, soft_w, KLY_RANGE(0.0, 2.0))                               \
    F(float, soft_h, KLY_RANGE(0.0, 2.0))                               \
    F(KlyVec3, damping, KLY_UNITS("s"))                                 \
    F(uint32_t, rotation, KLY_ENUM("Keep Fixed TargetYaw"))             \
    F(float, yaw, KLY_UNITS("deg"))                                     \
    F(float, pitch, KLY_RANGE(-89.0, 89.0) KLY_UNITS("deg"))            \
    F(float, rotation_damping, KLY_UNITS("s"))
KLY_COMPONENT(KlyCamFraming, KLY_CAM_FRAMING_FIELDS)

KLY_TAG(KlyCamHardLookAt)

/* Composer: the look-at target at (screen_x, screen_y); dead and soft
 * zones (fractions of the screen; soft >= dead); damping in seconds. */
#define KLY_CAM_COMPOSER_FIELDS(F)                                      \
    F(float, screen_x, KLY_RANGE(0.0, 1.0))                             \
    F(float, screen_y, KLY_RANGE(0.0, 1.0))                             \
    F(float, dead_w, KLY_RANGE(0.0, 2.0))                               \
    F(float, dead_h, KLY_RANGE(0.0, 2.0))                               \
    F(float, soft_w, KLY_RANGE(0.0, 2.0))                               \
    F(float, soft_h, KLY_RANGE(0.0, 2.0))                               \
    F(float, damping_h, KLY_UNITS("s"))                                 \
    F(float, damping_v, KLY_UNITS("s"))
KLY_COMPONENT(KlyCamComposer, KLY_CAM_COMPOSER_FIELDS)

typedef enum KlyCamGroupMode {
    KLY_CAM_GROUP_ZOOM,         /* change the FOV */
    KLY_CAM_GROUP_DOLLY,        /* move along the view axis */
} KlyCamGroupMode;

typedef enum KlyCamGroupFit {
    KLY_CAM_FIT_SPHERE,         /* the bounding sphere fills size of the screen height */
    KLY_CAM_FIT_BOX,            /* the members' bounds (with their radii) fit size of both screen axes */
} KlyCamGroupFit;

/* Group framing: look_at names an entity with KlyCamTargetGroup; the
 * camera aims at the group's weighted centre (sphere fit) or its bounds'
 * centre (box fit) and zooms or dollies so the group fills `size` of the
 * screen (fit). */
#define KLY_CAM_GROUP_FRAMING_FIELDS(F)                                 \
    F(float, size, KLY_RANGE(0.01, 1.0))                                \
    F(uint32_t, mode, KLY_ENUM("Zoom Dolly"))                           \
    F(float, min_fov, KLY_UNITS("deg"))                                 \
    F(float, max_fov, KLY_UNITS("deg"))                                 \
    F(float, min_distance, KLY_UNITS("m"))                              \
    F(float, max_distance, KLY_UNITS("m"))                              \
    F(float, damping, KLY_UNITS("s"))                                   \
    F(float, fov_now, KLY_READ_ONLY)                                    \
    F(uint32_t, fit, KLY_ENUM("Sphere Box"))
KLY_COMPONENT(KlyCamGroupFraming, KLY_CAM_GROUP_FRAMING_FIELDS)

#define KLY_CAM_GROUP_MEMBER_FIELDS(F)                                  \
    F(uint64_t, guid, KLY_ENTITY_GUID)                                  \
    F(float, weight, KLY_NONE)                                          \
    F(float, radius, KLY_UNITS("m"))
KLY_COMPONENT(KlyCamGroupMember, KLY_CAM_GROUP_MEMBER_FIELDS)
#define KLY_CAM_TARGET_GROUP_FIELDS(F) F(KlyVec(KlyCamGroupMember), members, KLY_NONE)
KLY_COMPONENT(KlyCamTargetGroup, KLY_CAM_TARGET_GROUP_FIELDS)

/* Perlin noise per axis (position metres, rotation degrees: pitch, yaw,
 * roll), scaled by the gains; time is the noise clock (state). */
#define KLY_CAM_NOISE_FIELDS(F)                                         \
    F(KlyVec3, pos_amplitude, KLY_UNITS("m"))                           \
    F(KlyVec3, pos_frequency, KLY_UNITS("Hz"))                          \
    F(KlyVec3, rot_amplitude, KLY_UNITS("deg"))                         \
    F(KlyVec3, rot_frequency, KLY_UNITS("Hz"))                          \
    F(float, amplitude_gain, KLY_NONE)                                  \
    F(float, frequency_gain, KLY_NONE)                                  \
    F(uint32_t, seed, KLY_NONE)                                         \
    F(float, time, KLY_READ_ONLY)
KLY_COMPONENT(KlyCamNoise, KLY_CAM_NOISE_FIELDS)

typedef enum KlyCamConfinerShape {
    KLY_CAM_CONFINE_BOX,        /* min / max in the camera's zone frame */
    KLY_CAM_CONFINE_VOLUME,     /* the oriented box of entity `volume` (its transform, half_extents) */
} KlyCamConfinerShape;

#define KLY_CAM_CONFINER_FIELDS(F)                                      \
    F(uint32_t, shape, KLY_ENUM("Box Volume"))                          \
    F(KlyVec3, min, KLY_UNITS("m"))                                     \
    F(KlyVec3, max, KLY_UNITS("m"))                                     \
    F(uint64_t, volume, KLY_ENTITY_GUID)                                \
    F(KlyVec3, half_extents, KLY_UNITS("m"))                            \
    F(float, damping, KLY_UNITS("s"))
KLY_COMPONENT(KlyCamConfiner, KLY_CAM_CONFINER_FIELDS)

/* An impulse source fires when `fire` changes (gameplay increments it, or
 * kly_camera_impulse): a shake along `velocity` (m) oscillating at
 * `frequency` (0 = one bump) under an attack / sustain / decay envelope of
 * `duration`, felt fully within `radius` and fading to nothing over
 * `dissipation` beyond it, by listeners on matching channels. */
#define KLY_CAM_IMPULSE_SOURCE_FIELDS(F)                                \
    F(KlyVec3, velocity, KLY_UNITS("m"))                                \
    F(float, frequency, KLY_UNITS("Hz"))                                \
    F(float, duration, KLY_UNITS("s"))                                  \
    F(float, attack, KLY_UNITS("s"))                                    \
    F(float, decay, KLY_UNITS("s"))                                     \
    F(float, radius, KLY_UNITS("m"))                                    \
    F(float, dissipation, KLY_UNITS("m"))                               \
    F(uint32_t, channel, KLY_NONE)                                      \
    F(uint32_t, fire, KLY_NONE)                                         \
    F(uint32_t, fired, KLY_HIDDEN)                                      \
    F(float, time, KLY_READ_ONLY)                                       \
    F(bool, active, KLY_READ_ONLY)
KLY_COMPONENT(KlyCamImpulseSource, KLY_CAM_IMPULSE_SOURCE_FIELDS)

/* On a virtual camera: feels impulses on `channel` (0 = 1), scaled by
 * gain (0 = 1); rotation_gain turns the positional shake into rotation
 * (degrees per metre). */
#define KLY_CAM_IMPULSE_LISTENER_FIELDS(F)                              \
    F(uint32_t, channel, KLY_NONE)                                      \
    F(float, gain, KLY_NONE)                                            \
    F(float, rotation_gain, KLY_UNITS("deg/m"))
KLY_COMPONENT(KlyCamImpulseListener, KLY_CAM_IMPULSE_LISTENER_FIELDS)

typedef enum KlyCamDeoccludeStrategy {
    KLY_CAM_DEOCCLUDE_PULL_FORWARD,     /* in front of the obstacle, towards the target */
    KLY_CAM_DEOCCLUDE_PRESERVE_HEIGHT,  /* around it at the same height and distance (yaw), else pull forward */
    KLY_CAM_DEOCCLUDE_PRESERVE_DISTANCE, /* around it at the same distance (yaw, then rising pitch), else pull forward */
} KlyCamDeoccludeStrategy;

/* Deoccluder: keeps the look-at target (the follow target without one)
 * visible. A sphere of `radius` cast from the target to the camera on
 * `layers` (0 = static, dynamic, kinematic; the target's own body is
 * ignored); when blocked, the strategy moves the camera (never closer than
 * min_distance), trying up to `attempts` steps of `angle_step` degrees each
 * way around the target, and turns it to keep the target where it was on
 * screen. The correction is kept out of the camera's damped state and
 * eases in with damping_into, out with damping_out (seconds).
 * Cinemachine's options:
 *   min_occlusion_time  the line of sight must stay blocked this long
 *                       (seconds, simulation time) before the camera reacts
 *                       (`blocked` says it is blocked now, `occluded` that
 *                       the camera reacts);
 *   ignore_tag          hits on entities carrying the component of this name
 *                       (a tag such as "Foliage", or any registered
 *                       component), themselves or through an ancestor
 *                       (ChildOf: a prefab tagged at its root), don't
 *                       block; every hit along the cast is considered,
 *                       however many are ignored. A body that belongs to
 *                       no entity (terrain, tile colliders) can't carry a
 *                       tag: leave it out with ignore_layers
 *                       (KLY_LAYER_BIT mask, never tested);
 *   min_target_distance obstacles this close to the target (the wall it has
 *                       its back to, the ledge it stands on) are ignored:
 *                       the cast starts that far out from the target;
 *   distance_limit      only obstacles within this distance of the target
 *                       count (0 = up to the camera);
 *   smoothing_time      once the camera has moved in, it holds the nearest
 *                       position it took for at least this long before
 *                       easing back out (an obstacle flickering in and out
 *                       of the line of sight doesn't pump the camera);
 *   detect_only         report occlusion without moving the camera. */
#define KLY_CAM_DEOCCLUDER_FIELDS(F)                                    \
    F(uint32_t, strategy, KLY_ENUM("PullForward PreserveHeight PreserveDistance")) \
    F(float, radius, KLY_RANGE(0.0, 10.0) KLY_UNITS("m"))               \
    F(uint32_t, layers, KLY_NONE)                                       \
    F(float, min_distance, KLY_UNITS("m"))                              \
    F(uint32_t, attempts, KLY_NONE)                                     \
    F(float, angle_step, KLY_UNITS("deg"))                              \
    F(float, damping_into, KLY_UNITS("s"))                              \
    F(float, damping_out, KLY_UNITS("s"))                               \
    F(bool, occluded, KLY_READ_ONLY)                                    \
    F(KlyVec3, correction, KLY_HIDDEN)                                  \
    F(KlyQuat, turn, KLY_HIDDEN)                                        \
    F(float, min_occlusion_time, KLY_UNITS("s"))                        \
    F(KlyString, ignore_tag, KLY_NONE)                                  \
    F(uint32_t, ignore_layers, KLY_NONE)                                \
    F(float, min_target_distance, KLY_UNITS("m"))                       \
    F(float, distance_limit, KLY_UNITS("m"))                            \
    F(float, smoothing_time, KLY_UNITS("s"))                            \
    F(bool, detect_only, KLY_NONE)                                      \
    F(bool, blocked, KLY_READ_ONLY)                                     \
    F(float, blocked_time, KLY_HIDDEN)                                  \
    F(float, hold_time, KLY_HIDDEN)                                     \
    F(KlyVec3, held, KLY_HIDDEN)                                        \
    F(bool, holding, KLY_HIDDEN)
KLY_COMPONENT(KlyCamDeoccluder, KLY_CAM_DEOCCLUDER_FIELDS)

#define KLY_CAM_STATE_CAM_FIELDS(F)                                     \
    F(KlyString, state, KLY_NONE)                                       \
    F(uint64_t, camera, KLY_ENTITY_GUID)
KLY_COMPONENT(KlyCamStateCam, KLY_CAM_STATE_CAM_FIELDS)

/* A virtual camera (with its own KlyVirtualCamera for priority) showing
 * one of its cameras by the current state of `animator`'s `layer` (the
 * destination state while a transition runs); default_camera otherwise.
 * Blends between them with blend_style / blend_time. */
#define KLY_STATE_DRIVEN_CAMERA_FIELDS(F)                               \
    F(uint64_t, animator, KLY_ENTITY_GUID)                              \
    F(uint32_t, layer, KLY_NONE)                                        \
    F(KlyVec(KlyCamStateCam), cameras, KLY_NONE)                        \
    F(uint64_t, default_camera, KLY_ENTITY_GUID)                        \
    F(uint32_t, blend_style, KLY_ENUM(KLY_CAM_BLEND_STYLE_NAMES))       \
    F(float, blend_time, KLY_UNITS("s"))                                \
    F(uint64_t, live, KLY_READ_ONLY)                                    \
    F(uint64_t, from, KLY_READ_ONLY)                                    \
    F(float, elapsed, KLY_READ_ONLY)                                    \
    F(KlyVec(KlyCamBlendRule), blends, KLY_NONE)                        \
    F(uint32_t, style_now, KLY_READ_ONLY KLY_ENUM(KLY_CAM_BLEND_STYLE_NAMES)) \
    F(float, duration_now, KLY_READ_ONLY)                               \
    F(uint64_t, curve_now, KLY_READ_ONLY)
KLY_COMPONENT(KlyStateDrivenCamera, KLY_STATE_DRIVEN_CAMERA_FIELDS)

/* On the camera entity a view renders (with KlyCamera). live / from are
 * camera GUIDs; a blend from a frozen snapshot keeps it relative to the
 * brain (snap_*). cuts counts cuts (presentation never interpolates over
 * one). override_*: the timeline's camera track for this tick (transient). */
#define KLY_CAMERA_BRAIN_FIELDS(F)                                      \
    F(uint32_t, channel, KLY_NONE)                                      \
    F(uint32_t, default_style, KLY_ENUM(KLY_CAM_BLEND_STYLE_NAMES))     \
    F(float, default_time, KLY_UNITS("s"))                              \
    F(uint64_t, default_curve, KLY_ASSET_REF_OF("@clip"))               \
    F(KlyVec(KlyCamBlendRule), blends, KLY_NONE)                        \
    F(uint64_t, live, KLY_READ_ONLY)                                    \
    F(uint64_t, from, KLY_READ_ONLY)                                    \
    F(float, elapsed, KLY_READ_ONLY)                                    \
    F(float, duration, KLY_READ_ONLY)                                   \
    F(uint32_t, style, KLY_READ_ONLY KLY_ENUM(KLY_CAM_BLEND_STYLE_NAMES)) \
    F(uint64_t, curve, KLY_READ_ONLY)                                   \
    F(bool, from_snapshot, KLY_READ_ONLY)                               \
    F(KlyVec3, snap_pos, KLY_HIDDEN)                                    \
    F(KlyQuat, snap_rot, KLY_HIDDEN)                                    \
    F(float, snap_fov, KLY_HIDDEN)                                      \
    F(uint64_t, snap_zone, KLY_HIDDEN)                                  \
    F(uint32_t, cuts, KLY_READ_ONLY)                                    \
    F(uint64_t, override_a, KLY_TRANSIENT)                              \
    F(uint64_t, override_b, KLY_TRANSIENT)                              \
    F(float, override_t, KLY_TRANSIENT)                                 \
    F(float, override_weight, KLY_TRANSIENT)                            \
    F(uint32_t, default_hint, KLY_ENUM(KLY_CAM_BLEND_HINT_NAMES))       \
    F(uint32_t, hint, KLY_READ_ONLY KLY_ENUM(KLY_CAM_BLEND_HINT_NAMES)) \
    F(bool, relocate_blend, KLY_NONE)                                   \
    F(uint32_t, hint_pivot, KLY_ENUM("PreviousTarget Forward"))         \
    F(float, hint_distance, KLY_UNITS("m"))                             \
    F(uint64_t, last_target, KLY_READ_ONLY)
KLY_COMPONENT(KlyCameraBrain, KLY_CAMERA_BRAIN_FIELDS)

/* ---- the system ------------------------------------------------------------------ */

/* A camera's output in its own zone frame. */
typedef struct KlyCameraState {
    KlyVec3 pos;
    KlyQuat rot;               /* looks down -Z */
    float fov_deg, near_m, far_m;
} KlyCameraState;

/* How cameras see the rest of the engine (the runtime fills it in; NULL
 * callbacks = one shared frame, no collision, no input). */
typedef struct KlyCameraEnv {
    /* Rigid transform from `from`'s zone-local frame into `to`'s; false if
     * they can't be related (different worlds without a portal between). */
    bool (*frame_xf)(void *user, KlyEntity from, KlyEntity to, KlyPortalXf *out);
    /* Moves e into ref's zone and world with zone-local transform `local`. */
    bool (*relocate)(void *user, KlyEntity e, KlyEntity ref, KlyTransform local);
    /* The physics world e's frame collides in, and zone-local -> physics
     * offset; NULL = no collision. */
    KlyPhysicsWorld *(*physics)(void *user, KlyEntity e, KlyVec3 *offset);
    /* Body of an entity to ignore in collision queries (the target's own). */
    KlyBodyId (*body)(void *user, KlyEntity e);
    /* An input action's value this tick (camera input). */
    float (*input)(void *user, const char *action);
    void *user;
    /* When frame_xf can't relate them: from's zone-local frame into to's
     * through paired worlds (a world shift between worlds of one cell size
     * and origin); NULL = no such relation. */
    bool (*pair_xf)(void *user, KlyEntity from, KlyEntity to, KlyPortalXf *out);
} KlyCameraEnv;

typedef struct KlyCameraSystem KlyCameraSystem;

typedef struct KlyCameraDesc {
    KlyEcs *ecs;
    const KlyAnimLibrary *library; /* splines (dolly), graphs (state-driven), curves */
    KlyPhysics *physics;           /* sphere shapes for casts (NULL: the physics world's own context) */
    KlyCameraEnv env;
    bool no_system;                /* don't register Camera.tick */
} KlyCameraDesc;

/* Registers the components (idempotent) and Camera.tick (PreRender). */
KlyCameraSystem *kly_camera_create(const KlyCameraDesc *desc);
void kly_camera_destroy(KlyCameraSystem *s);
/* Registers the save's KLY_SAVE_CHUNK_CAMERA chunk: every camera's output
 * of the last tick (by GUID), which the next tick reads before making it
 * again (a brain's lens, a blend's snapshot FOV); each brain's presentation
 * history (its last two ticks' outputs), so kly_camera_brain_present after
 * a load interpolates as the run that saved did; and a brain's timeline
 * override set between ticks for the next one (kly_camera_brain_override,
 * kly_director_evaluate), applied after the load unless the brain gets a
 * fresh one first. NULL detaches (before destroying the save). */
#define KLY_SAVE_CHUNK_CAMERA KLY_SAVE_FOURCC('C', 'A', 'M', 'S')
bool kly_camera_attach_save(KlyCameraSystem *s, KlySave *save);
void kly_camera_register_components(KlyEcs *ecs);
void kly_camera_set_env(KlyCameraSystem *s, const KlyCameraEnv *env);
/* One simulation step (what Camera.tick runs). */
void kly_camera_tick(KlyCameraSystem *s, float dt);

/* Output of a virtual camera or brain in the last tick (false if none). */
bool kly_camera_state(const KlyCameraSystem *s, KlyEntity camera, KlyCameraState *out);
/* A brain's output between its last two ticks (alpha in [0, 1]); no
 * interpolation across a cut or a change of zone. Presentation only. */
bool kly_camera_brain_present(const KlyCameraSystem *s, KlyEntity brain, float alpha, KlyCameraState *out);
/* Live camera (entity) of a brain, and blend progress (0..1, 1 when none). */
KlyEntity kly_camera_brain_live(const KlyCameraSystem *s, KlyEntity brain, float *blend);
/* Timeline override for the next tick: cameras a -> b (GUIDs, b may be 0)
 * at blend t, over the brain's own choice with `weight`. */
bool kly_camera_brain_override(KlyEcs *ecs, KlyEntity brain, uint64_t a, uint64_t b, float t, float weight);
/* Fires an impulse source now (increments `fire`). */
bool kly_camera_impulse(KlyEcs *ecs, KlyEntity source);
/* After an entity was moved by xf (a portal crossing, a relocation):
 * rotates its cameras' angle state (yaw, heading) with it, and that of
 * every camera attached to it ((KlyAttachedTo, e), up to
 * KLY_PORTAL_MAX_ATTACH_DEPTH levels), which the move carried. The
 * runtime calls this from its portal hook. */

void kly_camera_on_relocate(KlyCameraSystem *s, KlyEntity e, KlyPortalXf xf);

/* ---- math, exposed for editors (gizmos) and tests ---- */

/* Cinemachine damping of a remaining delta over dt (time 0 = all of it). */
float kly_camera_damp(float delta, float time, float dt);
float kly_camera_blend_curve(KlyCamBlendStyle style, float t);
/* Screen position (0..1, y up) of a point seen by a camera state; false
 * behind the camera. */
bool kly_camera_screen_point(const KlyCameraState *cam, float aspect, KlyVec3 p, KlyVec2 *out);
/* 1D Perlin gradient noise in [-1, 1] (deterministic, platform-independent). */
float kly_camera_noise(uint32_t seed, uint32_t axis, float t);
/* Closest point of a spline to p: arc-length position 0..1. */
float kly_camera_spline_closest(const KlySpline *sp, KlyVec3 p);

KLY_EXTERN_C_END

#endif
