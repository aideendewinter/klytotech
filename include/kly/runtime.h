/* Klytotech — the runtime: every engine module tied into a running game.
 *
 * A KlyRuntime owns the job systems (main + streaming I/O), the ECS, the
 * project and its worlds, the streamer, saves, agents, settings, physics
 * (one KlyPhysicsWorld per resident world), the asset database, audio, the
 * input map and, optionally, a renderer. The editor's play mode, the
 * player executable and the integration tests all run the same object.
 *
 * Fixed timestep. Simulation advances in ticks of 1/tick_hz seconds
 * (60 Hz by default). kly_runtime_frame accumulates real frame time and
 * runs as many ticks as fit; frame time only affects rendering and the
 * interpolation alpha. One tick, in this order:
 *
 *   1. input      kly_input_tick: sample (or replay) actions, record them;
 *                 tile collider chunks edited since the last tick are rebuilt
 *   2. ECS        PreUpdate (Timeline.tick: directors set this tick's
 *                 animation overlays and camera overrides; then Anim.tick:
 *                 animators and players pose rigs, constraints, root motion
 *                 into KlyTransform), Update (game modules, the built-in
 *                 player), PostUpdate (character controllers take their
 *                 desired velocity and teleports), PhysicsSync (the physics
 *                 binding: push, step, pull; characters move inside the
 *                 step), PreRender (character positions back into the ECS,
 *                 then Camera.tick: virtual cameras follow this tick's
 *                 movement, brains pick and blend; a camera that crossed a
 *                 portal plane moves worlds in step 3)
 *   3. portals    kly_portal_step: swept traversal, cross-world transfers
 *   4. membership (InZone, z) of dynamic entities (KlyDynamic, materialized
 *                 agents), with positions rebased into their new zone. Only
 *                 into a resident zone: an entity heading into a zone that
 *                 is not instantiated stays a member of the zone it leaves
 *                 (beyond its core) until the destination is loaded, so it
 *                 is saved, parked and reloaded with a zone that is loaded
 *   5. tracking   per view: focus position (player entity or named camera)
 *                 -> KlyZoneTracker; an active-zone change rebases that
 *                 world's physics origin by the exact anchor offset (applied
 *                 at the next physics step)
 *   6. inputs     kly_portal_update_streaming, then hooks.pre_stream
 *   7. streaming  kly_stream_tick; zones are instantiated / uninstantiated
 *                 through the loader below; then empty cells around each
 *                 active zone (implicit zones) load and unload, zone
 *                 entities get (InWorld, w), physics worlds are created and
 *                 destroyed with world residency
 *   8. shifts     kly_shift_update (moves shifted entities once ready)
 *   9. agents     kly_agents_frame (handoff requests, offline simulation)
 *  10. digest     per-tick state digest when recording or verifying
 *
 * Settings changes (KLY_APPLY_NEXT_FRAME), module reloads and rendering
 * happen at frame boundaries, never inside a tick.
 *
 * Streaming and determinism. Loads finish at unpredictable times, so by
 * default the runtime streams in lockstep: requests made in tick N are
 * always applied in tick N+1 (I/O overlaps the rest of tick N and the
 * frame; the main thread waits at the start of tick N+1 only if it is not
 * done). Residency, and with it the whole simulation, is then a pure
 * function of the session. async_streaming never waits, at the cost of
 * replay determinism.
 *
 * Zone loading. Real zones always go through the loader (empty ones cost a
 * stat and an empty blob), so saves and agents see every zone's lifecycle:
 *   read      [I/O job] the zone file (or an in-memory override), plus the
 *             cooked render batch of its static meshes and tiles, and the
 *             terrain tiles of its columns (kly_terrain_read_zone)
 *   generate  [I/O job] zone generators (zonegen.h) for generated zones
 *   instantiate  kly_zone_read (entities with GUIDs and (InZone, zone);
 *             an entity whose GUID is already live, a zone-local entity
 *             that walked into a neighbour that stayed loaded, keeps its
 *             live self and its authored record is dropped), tiles section
 *             into the world's tile grid (the stored solve: never
 *             re-solved) and its static colliders, generated spawns,
 *             terrain columns (kly_terrain_zone_loaded), kly_save_zone_loaded,
 *             kly_agents_zone_full, GPU upload
 *   uninstantiate  kly_agents_zone_unfull, kly_save_zone_unloading,
 *             kly_zone_despawn, kly_terrain_zone_unloaded
 * Empty cells (implicit zones) within one cell of an active zone count as
 * Full for saves and agents; their entities are parked when they drop out.
 *
 * Determinism harness. kly_runtime_digest hashes all simulation state per
 * component: one cell per (entity GUID, component name), entity references
 * by GUID, transient fields skipped, plus cells for agents, physics, input,
 * residency and the GUID/RNG state. A session recording is the platform
 * input recording (`file`) plus a digest stream (`file.khash`) with the
 * cells that changed each tick; verifying a replay reports the first tick
 * and cell (component and GUID) that differ.
 *
 * Rendering draws the main view, then portal views and their surface
 * composite (portal_render.h), and while a world shift blends, the source
 * world's view and the shift composite (shift_render.h), and last the game
 * UI. KlyRuntimeHooks add further stream inputs and views. Main thread
 * only. */
#ifndef KLY_RUNTIME_H
#define KLY_RUNTIME_H

#include "agents.h"
#include "assets.h"
#include "audio.h"
#include "celestial.h"
#include "ecs.h"
#include "graph.h"
#include "module.h"
#include "physics.h"
#include "platform.h"
#include "portal.h"
#include "save.h"
#include "save_slots.h"
#include "shift.h"
#include "settings.h"
#include "sound.h"
#include "stream.h"
#include "tiles.h"
#include "water.h"
#include "world.h"
#include "zonegen.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyRuntime KlyRuntime;
/* Render types stay opaque so including the runtime doesn't pull in the
 * GPU headers. */
typedef struct KlyRhi KlyRhi;
typedef struct KlyTexture KlyTexture; /* rhi.h (passed by value: include it to call) */
typedef struct KlyRenderer KlyRenderer;
typedef struct KlyRenderGraph KlyRenderGraph;
typedef struct KlyTerrain KlyTerrain;
/* kgui and text types (kgui.h, text.h) */
typedef struct KlyGuiCtx KlyGuiCtx;
typedef struct KlyGuiDrawList KlyGuiDrawList;
typedef struct KlyText KlyText;
/* A font file's bytes for the game UI's text backend (copied at creation). */
typedef struct KlyRuntimeFont {
    const void *data;
    size_t size;
    const char *name;
} KlyRuntimeFont;

/* ---- components ------------------------------------------------------------ */

/* Moves with the built-in controller from the actions move_x, move_y and
 * move_z, at `speed` m/s: kinematically (flying, through everything), or
 * with a KlyCharacterBody by setting its desired velocity (move_x / move_z;
 * the `jump` action jumps). Input is camera-relative when view 0 follows a
 * camera entity (kly_runtime_view_follow_camera) and no view follows the
 * player itself: move_z (-1 = forward) and move_x (+1 = right) turn by the
 * camera's yaw, so pitch never tilts the motion; move_y stays vertical.
 * Otherwise (a view on the player, whose eye turns with it) and with
 * zone_axes, input moves on the zone's axes. */
#define KLY_PLAYER_FIELDS(F)                                \
    F(float, speed, KLY_RANGE(0.0, 1000.0) KLY_UNITS("m/s")) \
    F(bool, frozen, KLY_NONE)                               \
    F(bool, zone_axes, KLY_NONE)                            \
    F(float, jump_speed, KLY_RANGE(0.0, 100.0) KLY_UNITS("m/s"))
KLY_COMPONENT(KlyPlayer, KLY_PLAYER_FIELDS)
/* jump_speed: the upward speed the `jump` action gives a walking player
 * (0 = 5 m/s, a jump of about 1.3 m). */

/* Where a new game puts the player (kly_runtime_new_game), placed in the
 * editor: the first player start of the start zone (by GUID; else of any
 * loaded zone) spawns the player at its heading with its feet at the
 * bottom of the start's box (the position less half the scale's height:
 * where the box the editor draws stands), walking
 * (KlyCharacterBody: gravity, floors, walls) at move_speed, with jumps
 * jump_height high. `camera` names the KlyCameraRig entity the view uses
 * (else a rig whose target is this start; else the view is the player's
 * eyes). `model` (a model asset) is drawn as the player when the project
 * names no player character. `tint` is the colour the editor draws the
 * start in; `spawn_count` counts the players spawned here. The marker
 * entity itself stays where it is. */
#define KLY_PLAYER_START_FIELDS(F)                                   \
    F(float, move_speed, KLY_RANGE(0.0, 50.0) KLY_UNITS("m/s"))      \
    F(float, jump_height, KLY_RANGE(0.0, 10.0) KLY_UNITS("m"))       \
    F(uint64_t, camera, KLY_ENTITY_REF)                              \
    F(uint64_t, model, KLY_ASSET_REF_OF("model"))                    \
    F(KlyVec4, tint, KLY_COLOR)                                      \
    F(uint32_t, spawn_count, KLY_READ_ONLY)                          \
    F(uint32_t, internal_flags, KLY_HIDDEN)
KLY_COMPONENT(KlyPlayerStart, KLY_PLAYER_START_FIELDS)

/* The player's camera, placed in the editor (kly_runtime_new_game makes
 * it real): mode FirstPerson looks from the player's eyes (turned by
 * look_x, tilted up and down by look_y), ThirdPerson
 * follows `distance` metres behind and above the player (turned by the
 * look_x action, pulled in by walls), Orbit circles the player at
 * `distance` (look_x turns it). `fov` is the vertical field of view;
 * `target` the player start it serves (0: the start whose `camera` names
 * this rig). The game spawns a camera of its own: "player_view" (a
 * KlyCamera with a brain) and "player_rig" (a virtual camera following the player);
 * the rig entity is the description. */
typedef enum KlyCameraMode {
    KLY_CAMERA_FIRST_PERSON,
    KLY_CAMERA_THIRD_PERSON,
    KLY_CAMERA_ORBIT,
} KlyCameraMode;
#define KLY_CAMERA_RIG_FIELDS(F)                                     \
    F(KlyCameraMode, mode, KLY_NONE)                                 \
    F(float, fov, KLY_RANGE(20.0, 120.0) KLY_UNITS("deg"))           \
    F(float, distance, KLY_RANGE(0.0, 50.0) KLY_UNITS("m"))          \
    F(uint64_t, target, KLY_ENTITY_REF)
KLY_COMPONENT(KlyCameraRig, KLY_CAMERA_RIG_FIELDS)

/* Entities whose (InZone, z) follows their position (with 2 m hysteresis). */
KLY_TAG(KlyDynamic)

/* A character controller: the runtime keeps a sweep-based capsule
 * (KlyCharacter) for the entity in its world's physics, so it walks on
 * floors, steps up ledges and stops at walls. Controllers (the built-in
 * player, game modules) write `move`, the desired velocity in zone-local
 * axes (a positive y jumps while on the ground); each physics step moves
 * the capsule and the runtime writes the position back to KlyTransform. The
 * transform is at the feet: the capsule (radius, total height) stands on it.
 * Teleports (portals, shifts, scripts) are detected from the transform and
 * move the capsule; a cross-world move recreates it in the new world.
 * `fall_speed` and `ground` are written back every step (fall_speed is the
 * vertical speed while airborne, so a save made mid-jump resumes it). */
#define KLY_CHARACTER_BODY_FIELDS(F)                                  \
    F(float, radius, KLY_RANGE(0.05, 10.0) KLY_UNITS("m"))           \
    F(float, height, KLY_RANGE(0.1, 20.0) KLY_UNITS("m"))            \
    F(float, step_height, KLY_RANGE(0.0, 2.0) KLY_UNITS("m"))        \
    F(KlyVec3, move, KLY_UNITS("m/s"))                               \
    F(float, fall_speed, KLY_UNITS("m/s") KLY_READ_ONLY)             \
    F(uint32_t, ground, KLY_READ_ONLY KLY_ENUM("OnGround OnSteepGround NotSupported InAir"))
KLY_COMPONENT(KlyCharacterBody, KLY_CHARACTER_BODY_FIELDS)

/* Static mesh: mesh `mesh` of a model asset, drawn at the entity's transform.
 * Cooked into the zone's batch at load, unless the entity moves (KlyDynamic,
 * or a KlyRigidBody that isn't static): then it is drawn on its own at its
 * transform every frame (with motion vectors, honouring KlyVisibility, and
 * as a portal ghost while it straddles a portal). `material` (a .kmat
 * asset, kly/material.h) draws every submesh with that shader-graph
 * material instead of the model's own materials; 0 keeps them. */
#define KLY_STATIC_MESH_FIELDS(F)         \
    F(uint64_t, asset, KLY_ASSET_REF_OF("model")) \
    F(uint32_t, mesh, KLY_NONE)           \
    F(uint64_t, material, KLY_ASSET_REF_OF("kmat"))
KLY_COMPONENT(KlyStaticMesh, KLY_STATIC_MESH_FIELDS)

/* The collider that fits a built-in shape (kly/assets.h, "built-in
 * models") at scale 1: a box for the cube, a sphere, cylinder or capsule
 * for those, a box 1 cm thick for the plane (its top 5 mm above the
 * plane), a convex hull of the model for the ramp; all zeros for
 * KLY_BUILTIN_NONE. The editor's Add Shape and kly_spawn_shape
 * (kly/script.h) use it. Collider sizes are in the entity's local units,
 * so these keep fitting when KlyTransform.scale changes (a sphere's radius
 * follows the largest axis, a capsule's or cylinder's radius the larger of
 * X and Z: a squashed sphere or capsule isn't matched exactly). */
static inline KlyCollider kly_builtin_shape_collider(KlyBuiltinShape shape) {
    KlyCollider c;
    memset(&c, 0, sizeof c);
    switch (shape) {
    case KLY_BUILTIN_CUBE: c.type = KLY_SHAPE_BOX, c.half_extents = kly_v3(0.5f, 0.5f, 0.5f); break;
    case KLY_BUILTIN_SPHERE: c.type = KLY_SHAPE_SPHERE, c.radius = 0.5f; break;
    case KLY_BUILTIN_CYLINDER: c.type = KLY_SHAPE_CYLINDER, c.radius = 0.5f, c.half_height = 0.5f; break;
    case KLY_BUILTIN_CAPSULE: c.type = KLY_SHAPE_CAPSULE, c.radius = 0.5f, c.half_height = 0.5f; break;
    case KLY_BUILTIN_PLANE: c.type = KLY_SHAPE_BOX, c.half_extents = kly_v3(0.5f, 0.005f, 0.5f); break;
    case KLY_BUILTIN_RAMP: c.type = KLY_SHAPE_CONVEX_HULL, c.asset = KLY_BUILTIN_MODEL_RAMP; break;
    default: break;
    }
    return c;
}

/* A camera; a view can follow one by name. Looks down its local -Z. */
#define KLY_CAMERA_FIELDS(F)                                   \
    F(float, fov_deg, KLY_RANGE(1.0, 179.0) KLY_UNITS("deg"))  \
    F(float, near_m, KLY_RANGE(0.001, 100.0) KLY_UNITS("m"))   \
    F(float, far_m, KLY_RANGE(1.0, 1e7) KLY_UNITS("m"))
KLY_COMPONENT(KlyCamera, KLY_CAMERA_FIELDS)

/* Depth of field of a view's camera, on the camera entity (or on the focus
 * entity a view follows): the focal plane is at the entity `target` (GUID)
 * while it lives in the camera's world, else at `distance`; 0 and no target
 * = no depth of field. `range` metres either side stay sharp (0 = 10% of
 * the distance); `max_blur` is the largest blur radius in pixels at 1080p
 * (0 = 12). Applies when render.post.depth_of_field is on. */
#define KLY_CAMERA_FOCUS_FIELDS(F)                                \
    F(uint64_t, target, KLY_ENTITY_REF)                           \
    F(float, distance, KLY_RANGE(0.0, 100000.0) KLY_UNITS("m"))   \
    F(float, range, KLY_RANGE(0.0, 100000.0) KLY_UNITS("m"))      \
    F(float, max_blur, KLY_RANGE(0.0, 64.0) KLY_UNITS("px"))
KLY_COMPONENT(KlyCameraFocus, KLY_CAMERA_FOCUS_FIELDS)

/* The lighting environment of a world, overriding its world file's
 * `environment` node (.kworld extras; the format is KlyEnvironmentDesc's
 * in render.h) while the entity is in the world a view renders; with
 * several, the highest priority wins (ties: the lowest GUID). Fog replaces
 * the file's: density per metre at base_height (absolute height, metres),
 * falling off per metre above it, Henyey-Greenstein anisotropy, scattering
 * albedo (0 = 0.9 grey) and froxel range (0 = 120 m); density 0 = no fog.
 * exposure is the view's exposure compensation (0 = 1). The sky and grade
 * fields override the file's where they are not 0 (0 keeps the world's):
 * time_of_day in hours (use 24 for midnight), sun_direction (towards the
 * sun; wins over any time of day), turbidity, sun_intensity and sun_tint,
 * ambient (strength), cloud_coverage (below 0 = a clear sky), fog_color
 * (the ambient the fog scatters), grade saturation, contrast and
 * temperature (below 0 = cooler). Presentation only. */
#define KLY_ENVIRONMENT_FIELDS(F)                                       \
    F(int32_t, priority, KLY_NONE)                                      \
    F(float, fog_density, KLY_RANGE(0.0, 1.0) KLY_UNITS("1/m"))         \
    F(float, fog_height_falloff, KLY_RANGE(0.0, 10.0) KLY_UNITS("1/m")) \
    F(float, fog_base_height, KLY_UNITS("m"))                           \
    F(float, fog_anisotropy, KLY_RANGE(-0.9, 0.9))                      \
    F(KlyVec3, fog_albedo, KLY_NONE)                                    \
    F(float, fog_distance, KLY_RANGE(0.0, 10000.0) KLY_UNITS("m"))      \
    F(float, exposure, KLY_RANGE(0.0, 16.0))                            \
    F(float, time_of_day, KLY_RANGE(0.0, 24.0) KLY_UNITS("h"))          \
    F(KlyVec3, sun_direction, KLY_NONE)                                 \
    F(float, turbidity, KLY_RANGE(0.0, 10.0))                           \
    F(float, sun_intensity, KLY_RANGE(0.0, 16.0))                       \
    F(KlyVec3, sun_tint, KLY_COLOR)                                     \
    F(float, ambient, KLY_RANGE(0.0, 16.0))                             \
    F(float, cloud_coverage, KLY_RANGE(-1.0, 1.0))                      \
    F(KlyVec3, fog_color, KLY_COLOR)                                    \
    F(float, grade_saturation, KLY_RANGE(0.0, 4.0))                     \
    F(float, grade_contrast, KLY_RANGE(0.0, 4.0))                       \
    F(float, grade_temperature, KLY_RANGE(-1.0, 1.0))
KLY_COMPONENT(KlyEnvironment, KLY_ENVIRONMENT_FIELDS)

/* A point or spot light (type 0 / 1) at the entity, a spot pointing along
 * its -Z: linear colour (0 = white) times intensity is the radiance at 1 m
 * (inverse-square falloff, fading to nothing at range metres; 0 = 10), spot
 * cone half-angles in degrees (0 = 25 / 40), shadows from the point/spot
 * shadow atlas. Views draw the lights of their world nearest first, up to
 * KLY_RUNTIME_MAX_LIGHTS whose range reaches within 250 m of the camera.
 * Presentation only. */
#define KLY_LIGHT_FIELDS(F)                                     \
    F(uint32_t, type, KLY_ENUM("Point Spot"))                   \
    F(KlyVec3, color, KLY_COLOR)                                \
    F(float, intensity, KLY_RANGE(0.0, 100000.0))               \
    F(float, range, KLY_RANGE(0.0, 1000.0) KLY_UNITS("m"))      \
    F(float, inner_angle, KLY_RANGE(0.0, 89.0) KLY_UNITS("deg")) \
    F(float, outer_angle, KLY_RANGE(0.0, 89.0) KLY_UNITS("deg")) \
    F(bool, shadows, KLY_NONE)
KLY_COMPONENT(KlyLight, KLY_LIGHT_FIELDS)
#define KLY_RUNTIME_MAX_LIGHTS 64u

/* Light probes at the entity (render.h, kly_probe_system_*): type Grid
 * fills a box of `size` metres (entity-centred, world axes) with probes
 * about `spacing` metres apart (0 = 2) that light the surfaces inside with
 * what they see (rooms are dark where the sky doesn't reach); type
 * Reflection captures its surroundings for the surfaces in its box to
 * reflect, blending in over `spacing` metres (0 = 0.5). Probes recapture
 * a few per frame (render.probes.budget) when the light changes; the
 * camera's world's probes nearest it first, up to 16 of each type.
 * Presentation only. */
#define KLY_LIGHT_PROBE_FIELDS(F)                            \
    F(uint32_t, type, KLY_ENUM("Grid Reflection"))           \
    F(KlyVec3, size, KLY_UNITS("m"))                         \
    F(float, spacing, KLY_RANGE(0.0, 50.0) KLY_UNITS("m"))
KLY_COMPONENT(KlyLightProbe, KLY_LIGHT_PROBE_FIELDS)

/* What views draw (render.h), shared by the runtime and the editor's
 * viewport: `d` (a world file's environment) with a KlyEnvironment over it,
 * and a KlyLight with its defaults filled in, at the origin pointing along
 * the rotation's -Z (false: it gives no light). */
struct KlyEnvironmentDesc;
struct KlyRenderLight;
void kly_environment_override(struct KlyEnvironmentDesc *d, const KlyEnvironment *ev);
bool kly_light_render(const KlyLight *l, KlyQuat rot, struct KlyRenderLight *out);

/* ---- creation ---------------------------------------------------------------- */

/* A project's (and a built game's) default settings: settings.user's
 * format, read before the player's settings.user. A game ships its chosen
 * preset and values this way. */
#define KLY_SETTINGS_DEFAULT_FILE "settings.default"

/* KlyRuntimeDesc.workers: run every job inline on the calling thread. */
#define KLY_RUNTIME_NO_THREADS UINT32_MAX
/* GUID of the player spawned by kly_runtime_spawn_player by default. */
#define KLY_RUNTIME_PLAYER_GUID 0x706c617965720001ull
/* GUIDs of the camera kly_runtime_new_game makes for a KlyCameraRig: the
 * view's camera (KlyCamera, KlyCameraBrain; named "player_view") and the
 * virtual camera that follows the player ("player_rig"). */
#define KLY_RUNTIME_PLAYER_CAMERA_GUID 0x706c617965720002ull
#define KLY_RUNTIME_PLAYER_VCAM_GUID 0x706c617965720003ull

typedef struct KlyRuntimeFrameView KlyRuntimeFrameView;

typedef struct KlyRuntimeHooks {
    /* Tick step 6, after active-zone tracking and portal promotion: extra
     * streaming hints. */
    void (*pre_stream)(void *user, KlyRuntime *rt);
    /* While building a frame, before the main view is added: extra views
     * (kly_render_add_view), e.g. a minimap or a security camera. */
    void (*render_views)(void *user, KlyRuntime *rt, KlyRenderGraph *g, const KlyRuntimeFrameView *main);
    /* An entity a zone generator spawned (KlyZoneSpawn.type, also its
     * KlyName): give it its components here. */
    void (*spawn)(void *user, KlyRuntime *rt, KlyEntity e, const char *type);
    void *user;
} KlyRuntimeHooks;

typedef struct KlyRuntimeDesc {
    const char *project_path;   /* project directory; NULL = in-memory scaffold */
    const char *scaffold_name;  /* name of the in-memory scaffold ("Untitled") */
    uint32_t tick_hz;           /* 0 = 60 */
    uint32_t workers;           /* main job system; 0 = cpu count - 1, KLY_RUNTIME_NO_THREADS = inline */
    uint32_t io_workers;        /* streaming I/O job system; 0 = 1 (ignored with NO_THREADS) */
    bool agents_synchronous;    /* offscreen agents on the main thread instead of their own */
    bool async_streaming;       /* never wait for I/O (not replay-deterministic) */
    uint32_t max_ticks_per_frame; /* 0 = 8; the accumulator drops time beyond it */
    const KlyRouteGraph *routes;  /* agent route graph (copied); NULL = empty */
    uint64_t world_seed;        /* designer RNG world seed; 0 = the start world's seed */
    /* the player's settings, loaded at start over the project's
     * KLY_SETTINGS_DEFAULT_FILE and saved whenever they change (at a frame
     * boundary, and on destroy); NULL = <project>/settings.user, "" = none.
     * A tick never writes files: a game that drives the simulation with
     * kly_runtime_tick alone (no frames) calls kly_runtime_save_settings
     * when it wants them on disk before it exits. */
    const char *settings_path;
    const char *input_path;     /* NULL = <project>/input.kdl (default map if missing); "" = default */
    bool assets;                /* open the asset database (implied by renderer, by cook_assets and
                                 * by terrain layer materials: physics follows their static vertex
                                 * offsets). Without it, colliders built from assets (mesh, hull,
                                 * compound) make no bodies. */
    bool cook_assets;           /* cook stale assets at startup and wait (opens the asset database) */
    bool renderer;              /* Vulkan renderer; skipped (logged) without a device */
    bool audio;                 /* mixer (the device belongs to the platform) */
    KlyWindow *window;          /* with renderer: present frames into this window */
    KlyRuntimeHooks hooks;
    /* Game modules listed in the project (see "game modules" below). */
    bool build_modules;         /* build them with zig cc and load them at creation */
    bool hot_reload;            /* rebuild and reload them when sources change (frame boundaries) */
    const char *engine_include; /* engine headers for module builds; NULL = $KLY_INCLUDE_DIR */
    const char *compiler;       /* zig executable; NULL = $ZIG, then "zig" on PATH */
    /* Modules linked into the executable instead of built (tests, targets
     * without a compiler): a project module whose name matches is opened
     * from here and never built. */
    const struct KlyStaticModule *static_modules;
    uint32_t static_module_count;
    /* A cooked build (kly/gamebuild.h): project_path is its data folder.
     * Assets come from its asset index and cooked files, shift composites
     * from its compiled shaders, the character base from its cooked files,
     * and the game modules are prebuilt libraries in module_dir
     * (<name>.so / .dll; NULL = <project_path>/../modules). Nothing is
     * cooked, compiled or built (cook_assets, build_modules and hot_reload
     * are ignored), so no compiler, slangc or source file is needed.
     * Creation fails (logged) when the index, a cooked file or a listed
     * module is missing. */
    bool cooked;
    const char *module_dir;
    /* Game UI (kgui) drawn over the frame; see "game UI" below. */
    bool ui;
    const struct KlyRuntimeFont *fonts; /* faces for the text backend (copied) */
    uint32_t font_count;
    /* The project's default settings as text, read instead of its
     * KLY_SETTINGS_DEFAULT_FILE (the editor's unsaved ones in Play); NULL =
     * the file, "" = none. */
    const char *settings_default_text;
    /* Save slots (kly/save_slots.h): the directory they are kept in; NULL
     * = <project>/.klyto/saves, "" = none (requests fail). */
    const char *save_dir;
} KlyRuntimeDesc;

/* NULL (logged) if the project can't be loaded. */
KlyRuntime *kly_runtime_create(const KlyRuntimeDesc *desc);
/* Every component type a runtime registers that a zone file can hold
 * (engine components, not game modules'), into an ECS that runs no
 * runtime: the editor's. The one list both share; registering again is a
 * no-op. */
void kly_runtime_register_components(KlyEcs *ecs);
void kly_runtime_destroy(KlyRuntime *rt);

/* ---- modules ----------------------------------------------------------------- */

KlyEcs *kly_runtime_ecs(const KlyRuntime *rt);
KlyProject *kly_runtime_project(const KlyRuntime *rt);
const char *kly_runtime_project_path(const KlyRuntime *rt);   /* NULL for a scaffold */
KlyWorld *kly_runtime_world(const KlyRuntime *rt, const char *key);
KlyStreamer *kly_runtime_streamer(const KlyRuntime *rt);
KlySave *kly_runtime_save_state(const KlyRuntime *rt);
KlyAgents *kly_runtime_agents(const KlyRuntime *rt);
KlySettings *kly_runtime_settings(const KlyRuntime *rt);
/* Writes the player's settings to KlyRuntimeDesc.settings_path now if they
 * changed since the last write (what a frame boundary and destroy do).
 * True when the file holds them (also when nothing changed). */
bool kly_runtime_save_settings(KlyRuntime *rt);
KlyPhysics *kly_runtime_physics(const KlyRuntime *rt);
/* The physics world of a resident world, or NULL. */
KlyPhysicsWorld *kly_runtime_physics_world(const KlyRuntime *rt, const KlyWorld *w);
KlyAssetDb *kly_runtime_assets(const KlyRuntime *rt);          /* NULL unless enabled */
KlyAudio *kly_runtime_audio(const KlyRuntime *rt);             /* NULL unless enabled */
KlyInputMap *kly_runtime_input_map(const KlyRuntime *rt);
KlyInput *kly_runtime_input(const KlyRuntime *rt);
KlyRenderer *kly_runtime_renderer(const KlyRuntime *rt);       /* NULL without a GPU */
KlyRhi *kly_runtime_rhi(const KlyRuntime *rt);
KlyModuleHost *kly_runtime_modules(const KlyRuntime *rt);
KlyZoneGenRegistry *kly_runtime_zone_generators(const KlyRuntime *rt);
/* Runs the generators registered for a zone's cells, now, into `out`
 * (what streaming would make of it; the editor bakes zones with it).
 * *version receives the generator's version. False when a generator
 * fails or none covers the zone. */
struct KlyZoneSink;
bool kly_runtime_generate_zone(KlyRuntime *rt, KlyWorld *world, KlyZoneKey zone, struct KlyZoneSink *out, uint32_t *version);
KlyJobSystem *kly_runtime_jobs(const KlyRuntime *rt);          /* NULL with NO_THREADS */
/* Animation (kly/anim.h): the library holds the project's animated cooked
 * models (skeletons, meshes, clips) and .kanim files under assets/; KlyAnim
 * samples rigs in PreUpdate. Entities with KlySkinnedMesh are skinned on
 * the GPU and drawn in their zone; entities with KlyAnimPlayer or
 * KlySkinnedMesh are left out of their zone's static batch. */
typedef struct KlyAnim KlyAnim;
typedef struct KlyAnimLibrary KlyAnimLibrary;
KlyAnim *kly_runtime_anim(const KlyRuntime *rt);
KlyAnimLibrary *kly_runtime_anim_library(const KlyRuntime *rt);

/* Characters (kly/character.h, kly/char_anim.h). Entities with a
 * KlyCharacter are baked on the job system when they change (requested at
 * the end of a tick, applied at the start of the next, whatever the
 * thread timing) and get a KlyAnimRig and KlySkinnedMesh with the baked
 * skeleton and mesh (library ids derived from the entity's GUID), so clips
 * and graphs animate them and the GPU skinning path draws them. Live
 * shape weights update the mesh's morph weights without a new mesh.
 * KlyCharacterAsset fills KlyCharacter from a .kchar asset. Gates: the
 * project's `content` flags and the player's "content.nudity" setting.
 * Saves store the parameters; characters re-bake after a load. The base
 * files are read from the project's cooked folder (copied there when the
 * runtime cooks assets), else from $KLY_CHAR_BASE_DIR, else from the
 * install's share/klytotech/character, on a background job (never
 * blocking a tick) while characters show a stand-in mannequin with their
 * proportions (kly_char_proxy_update), which the real bake replaces once
 * the base is in. Without any base the stand-ins stay. */
typedef struct KlyCharBase KlyCharBase;
typedef struct KlyCharBake KlyCharBake;
typedef struct KlyCharGates KlyCharGates;
/* The base (loaded on first use, waiting for a background load; NULL if
 * there is none). */
const KlyCharBase *kly_runtime_char_base(KlyRuntime *rt);
/* The parts and wear the characters are baked with (the library beside
 * the base: the project's cooked character folder or the installed one),
 * opened with the base; NULL while there is no base. */
typedef struct KlyCharLibrary KlyCharLibrary;
const KlyCharLibrary *kly_runtime_char_library(KlyRuntime *rt);
bool kly_runtime_char_gates(const KlyRuntime *rt, KlyCharGates *out);
/* The bake last applied to an entity's character (the stand-in while the
 * base loads), NULL if none yet. With workers bakes are interactive
 * and their refinement lands in the background (runtime_char.c): the
 * morph deltas are then presentation data (what a tick sees of them
 * depends on thread timing); everything else is the same at any time. */
const KlyCharBake *kly_runtime_char_bake(const KlyRuntime *rt, KlyEntity e);
typedef struct KlyRuntimeCharStats {
    uint32_t characters;      /* entities with a KlyCharacter */
    uint32_t bakes;           /* bakes applied so far */
    uint32_t texture_uploads;
    bool base_loaded;
    bool base_loading;        /* the base is loading in the background */
    uint32_t stand_ins;       /* characters showing a stand-in until it is ready */
    uint32_t refined;         /* background refinements landed (meshes re-baked in place) */
    uint32_t in_place;        /* bakes whose mesh was re-baked in place (same topology) */
    uint32_t refining;        /* characters whose interactive bake isn't refined yet */
    uint32_t creases;         /* weight edits that moved garments in creases in place (presentation) */
} KlyRuntimeCharStats;
KlyRuntimeCharStats kly_runtime_char_stats(const KlyRuntime *rt);
/* A built character's look swapped in a tick: from a .kchar asset (the
 * entity keeps a KlyCharacterAsset naming it) or copied from another
 * character entity. Re-baked like any change (the next tick shows it). */
bool kly_runtime_char_set_look(KlyRuntime *rt, KlyEntity e, uint64_t kchar_asset);
bool kly_runtime_char_copy_look(KlyRuntime *rt, KlyEntity dst, KlyEntity src);
/* The player character creator (kly/char_creator.h) over the game UI for
 * entity e, starting from its look: Done applies the result to e at the
 * start of the next tick (a KLY_GAME_UI_CHARACTER event, recorded with a
 * session like other UI events), Cancel changes nothing. It offers the
 * parts and wear library (once the character base is in), the project's
 * characters in assets/characters as presets, and previews on e itself:
 * view 0 looks at e from the creator's orbit camera while it is open (the
 * preview area beside the panel), and e shows the look being edited, the
 * chosen pose and expression through KLY_GAME_UI_CHARACTER_PREVIEW events
 * applied at tick starts (recorded like the others), until Done or Cancel
 * hands its own pose, expressions and, on Cancel, look back. One at a
 * time; false without ui or when one is open. */
bool kly_runtime_char_creator(KlyRuntime *rt, KlyEntity e);
/* An expression's weight on a character entity: `name` one of
 * kly_char_expression_name's ("jawOpen", "mouthSmileLeft"), weight 0..1
 * (clamped), NaN to hand it back to clips and graphs. An override on the
 * entity's rig (kly_anim_set_morph), held until set again, so a tick sets
 * it the same in a replay. False for an unknown name, an entity without a
 * KlyCharacter, or one whose first bake hasn't landed yet. */
bool kly_runtime_char_set_expression(KlyRuntime *rt, KlyEntity e, const char *name, float weight);
bool kly_runtime_char_creator_open(const KlyRuntime *rt);
/* Hot reload of assets: scan, cook and collect (the frame boundary does
 * this every 30 frames with KlyRuntimeDesc.hot_reload); re-cooked
 * character assets refresh the characters that use them. Returns the
 * number of asset events handled. */
uint32_t kly_runtime_poll_assets(KlyRuntime *rt);
/* Timelines (kly/timeline.h): .ktimeline files under assets/ are loaded at
 * creation, KlyDirector components play them (Timeline.tick, PreUpdate);
 * their audio cues play through the runtime's audio after each tick.
 * Cameras (kly/camera.h): virtual cameras and brains (Camera.tick,
 * PreRender). A view following a camera entity that has a KlyCameraBrain
 * renders the brain's output interpolated between ticks; target frames
 * are related through zone anchors and portal links, a camera that can't
 * be related to its target (a world shift) is relocated next to it, and
 * cameras turn with the entities whose portal crossings move them. */
typedef struct KlyTimelineSystem KlyTimelineSystem;
typedef struct KlyCameraSystem KlyCameraSystem;
KlyTimelineSystem *kly_runtime_timeline(const KlyRuntime *rt);
KlyCameraSystem *kly_runtime_cameras(const KlyRuntime *rt);
/* Portals (links in the project and world files) and world shifts; the
 * shift system is also kly_shift_current() while the runtime lives. */
KlyPortalSystem *kly_runtime_portals(const KlyRuntime *rt);
KlyShiftSystem *kly_runtime_shifts(const KlyRuntime *rt);
/* Compiles a custom shift composite (a .kfx `composite "<name>"`) and
 * registers it with the renderer: <name>.slang next to the .kfx (kfx_path,
 * may be NULL), in the project's shaders/, assets/ or assets/shaders/,
 * compiled with slangc ($KLY_SLANGC, else slangc on PATH)
 * against the kly_shift module (render.h, "Custom shift composites") into
 * <project>/.klyto/shaders/ and the shipped cache <project>/shaders/compiled/
 * (committed with the project: a game reads its SPIR-V and never needs
 * slangc), reused while unchanged. Effects compile when they load, and at
 * creation with cook_assets, where a composite that can't be compiled
 * fails creation (logged). False (logged) on failure: the effect then
 * draws as a crossfade. Tooling: not simulation state. */
bool kly_runtime_compile_shift_shader(KlyRuntime *rt, const char *name, const char *kfx_path);
/* The same compile for a build step (kly/gamebuild.h): the compiled
 * SPIR-V's path is appended to spv_path. A cooked build ships it as
 * kly_runtime_shift_shader_file(name), relative to its data folder, and
 * its runtime reads that file instead of compiling. */
bool kly_runtime_shift_shader_spirv(KlyRuntime *rt, const char *name, const char *kfx_path, KlyStrBuf *spv_path);
/* "shaders/shift/<name>.spv" with every character outside [A-Za-z0-9_-]
 * of name replaced by '_' (appended to out). */
void kly_runtime_shift_shader_file(const char *name, KlyStrBuf *out);
/* Shader graphs whose module is in neither the project's cache nor its
 * shipped cache (shaders/compiled) cook without SPIR-V and compile in the
 * background (slangc on threads of their own; kly/shader_graph.h): their
 * materials draw with the fallback factors meanwhile, and the finished
 * graph is recooked and swapped in at a later frame boundary, like a hot
 * reload. Nothing waits for them unless asked: this blocks until every
 * pending compile is done and applied (tools, tests, a build step), and
 * returns how many compiled. */
uint32_t kly_runtime_wait_shaders(KlyRuntime *rt);
/* Background compiles that failed, in the order they finished: the graph
 * asset and its Slang errors on the graph's nodes (as the editor badges
 * them). NULL past the count. */
uint32_t kly_runtime_shader_error_count(const KlyRuntime *rt);
const KlyGraphDiagList *kly_runtime_shader_error(const KlyRuntime *rt, uint32_t index, uint64_t *graph);
/* Physics content the runtime builds itself: static colliders for solved
 * tiles (one triangle-mesh body per chunk of 8 x 8 tile columns of a zone,
 * Opening-layer tiles excluded: doors and windows are gameplay's, and a
 * door tile brings its own collision box through its tileset's `spawn`,
 * KlyTileDef.spawn), shapes for asset-backed colliders (KlyCollider.asset,
 * cached by asset GUID, cook key and type) and character controllers. */
typedef struct KlyRuntimePhysicsStats {
    uint32_t tile_chunks;       /* tile collider chunks of instantiated zones */
    uint32_t tile_bodies;       /* of which have a body (some are empty) */
    uint64_t tile_builds;       /* chunk meshes built so far */
    uint64_t tile_spawns;       /* entities tiles' spawns made so far */
    uint32_t asset_shapes;      /* cached asset collider shapes */
    uint32_t characters;        /* live character controllers */
    /* The last load's physics restore, over every world: bodies,
     * characters and constraints that took their saved state, and saved
     * ones that weren't made again (or were, from another shape). */
    uint32_t restored;
    uint32_t unrestored;
} KlyRuntimePhysicsStats;
KlyRuntimePhysicsStats kly_runtime_physics_stats(const KlyRuntime *rt);
/* Tiles inside box (world tile coordinates) of w's grid were edited: their
 * collider chunks are checked at the next tick and rebuilt if their content
 * changed. Loading a zone never re-solves or rebuilds anything else: the
 * stored solve is used as is. */
void kly_runtime_tiles_changed(KlyRuntime *rt, const KlyWorld *w, KlyCellBox box);

/* Tilesets loaded from <project>/tilesets (compiled), by name. */
const KlyTileset *kly_runtime_tileset(const KlyRuntime *rt, const char *name);
/* The world's tile grid (tiles of its instantiated zones), or NULL. */
KlyTileGrid *kly_runtime_tiles(const KlyRuntime *rt, const KlyWorld *w);
/* The world's terrain (kly/terrain.h): tiles of every column holding an
 * instantiated zone, with heightfield bodies in the world's physics; drawn
 * in the main view. NULL if the world's terrain settings are invalid. */
KlyTerrain *kly_runtime_terrain(const KlyRuntime *rt, const KlyWorld *w);

/* ---- sky, time and tides (kly/celestial.h) --------------------------------------
 * A world's celestial system is the `celestial` node of its environment
 * (the world file's, as reloaded when it changes; KlyEnvironment components
 * never change it). Its time follows the simulation: start + tick * dt *
 * rate, so everything below is a pure function of the tick. */

/* The world's celestial system; false (and a disabled default) without one. */
bool kly_runtime_celestial(KlyRuntime *rt, const KlyWorld *w, KlyCelestialDesc *out);
/* Celestial seconds since its epoch at a tick (fractional ticks: between
 * two, for presentation); 0 without a system. */
double kly_runtime_celestial_time(KlyRuntime *rt, const KlyWorld *w, double tick);
/* The sky now (at the current tick) seen from `at` (world metres). */
bool kly_runtime_celestial_state(KlyRuntime *rt, const KlyWorld *w, KlyDVec3 at, KlyCelestialState *out);
/* The sea level of world w at `at` (world metres): height above the
 * plane / datum and its rate of change (m per simulated second), at the
 * current tick or at a (fractional) tick. The one source of the sea level:
 * water, buoyancy and flooding read it. Without a celestial system the
 * height is 0, the rate 0 and the result false. */
bool kly_runtime_tide(KlyRuntime *rt, const KlyWorld *w, KlyDVec3 at, KlyTide *out);
bool kly_runtime_tide_at(KlyRuntime *rt, const KlyWorld *w, KlyDVec3 at, double tick, KlyTide *out);
/* The calendar date at the current tick. */
bool kly_runtime_celestial_date(KlyRuntime *rt, const KlyWorld *w, KlyCalendarDate *out);

/* Loads a game module library now (kly_module_host_open); 0 on failure. */
uint32_t kly_runtime_load_module(KlyRuntime *rt, const char *name, const char *lib_path);

/* ---- game modules -------------------------------------------------------------
 * project.kproj lists the game's modules (`module "game"`), and a project
 * with sources in scripts/ has the scripts module too (KLY_SCRIPTS_MODULE,
 * kly/script.h), listed or not. With KlyRuntimeDesc.build_modules,
 * creation builds and loads each of them, before any zone loads (zone files
 * use their components):
 *   sources  <project>/src/<name>/ *.c (sorted), else <project>/src/<name>.c
 *   build    zig cc (module.h: debug, UBSan in trap mode) into
 *            <project>/.klyto/bin/<name>.<n><ext>, with the engine headers
 *            and <project>/src on the include path
 *   load     the module's systems go into the runtime's ECS, tagged with its
 *            module id; ctx->host_user is the runtime's KlyGameApi
 * With hot_reload, each module's sources (and headers in its directory) are
 * watched; a change rebuilds it and the swap happens at the next frame
 * boundary (kly_runtime_frame_boundary), never inside a tick. A failed
 * build keeps the running version and is reported.
 *
 * Modules link no engine symbols, so they reach the runtime through this
 * table (and the ECS through ctx->api). Fields are only appended. */

#define KLY_GAME_API_VERSION 1u

typedef struct KlyScript KlyScript;       /* kly/script.h */
typedef struct KlyScriptDef KlyScriptDef; /* kly/script.h */
/* A physics query's hit, zone-local to the entity that asked. */
typedef struct KlyGameHit {
    KlyEntity entity;   /* the body's entity (0: tiles, terrain) */
    KlyVec3 point;
    KlyVec3 normal;
    float distance;
} KlyGameHit;

/* A game UI event as a tick sees it (KlyGameApi.ui_event): what the player
 * did in the UI since the last tick, delivered at the start of the next
 * (one tick's callbacks see it). Clicks, value changes (sliders, toggles,
 * list selection), Enter in an edit, edit text changes. Recorded with a
 * session and replayed from it, so ticks see the same events. */
typedef enum KlyGameUiEventType {
    KLY_GAME_UI_CLICK,
    KLY_GAME_UI_CHANGED,
    KLY_GAME_UI_SUBMIT,
    KLY_GAME_UI_TEXT,
    /* the character creator closed (kly_runtime_char_creator): id is the
     * entity's GUID in hex, value 1 when Done (its look is the result by
     * the time the tick sees this) or 0 when cancelled */
    KLY_GAME_UI_CHARACTER,
    /* the open creator's preview on its entity (the runtime applies it at
     * the tick's start; scripts can ignore it): action "character.preview"
     * with the look as KDL in text and value expression * 8 + pose
     * (KlyCharExpression, KlyCharPose), then "character.preview.end" (or
     * ".remove") when it closes, text the entity's own look on Cancel */
    KLY_GAME_UI_CHARACTER_PREVIEW,
    /* a control the player pressed for an action that was listening
     * (KlyGameApi.input_listen): id is the action, value the binding's
     * slot, action "input.bound" (text: the binding as an input.kdl node,
     * `key "F"`, already in the map when the tick sees this) or
     * "input.cancelled" (Escape) */
    KLY_GAME_UI_REBIND,
} KlyGameUiEventType;
typedef struct KlyGameUiEvent {
    uint32_t type;       /* KlyGameUiEventType */
    const char *id;      /* the widget's id ("" none) */
    const char *action;  /* its on-click ("" none) */
    float value;         /* CHANGED: slider value, 1 / 0 for a toggle, list index */
    const char *text;    /* SUBMIT, TEXT: the edit's text ("" otherwise) */
} KlyGameUiEvent;
/* A shape a physics query sweeps or tests (KlyGameApi.cast and overlap;
 * kly/script.h's kly_cast_sphere, kly_cast_capsule, kly_cast_box). */
typedef struct KlyGameShape {
    uint32_t type;          /* KLY_SHAPE_SPHERE, KLY_SHAPE_BOX or KLY_SHAPE_CAPSULE */
    KlyQuat rot;            /* box and capsule, zone-local (all zero = identity); a capsule's axis is its y */
    KlyVec3 half_extents;   /* box */
    float radius;           /* sphere and capsule */
    float half_height;      /* capsule: half the distance between its two sphere centres */
} KlyGameShape;
/* What a physics query sees (NULL: the defaults, all zero). */
typedef struct KlyGameFilter {
    uint32_t mask;          /* KLY_LAYER_BIT()s (kly/physics.h); 0 = every layer but Sensor */
    bool characters;        /* also character controllers (the player), on the Character layer */
} KlyGameFilter;
/* Which controls KlyGameApi.input_listen takes (0: all of them). */
enum {
    KLY_LISTEN_KEYS = 1u << 0,
    KLY_LISTEN_MOUSE_BUTTONS = 1u << 1,
    KLY_LISTEN_MOUSE_MOTION = 1u << 2,
    KLY_LISTEN_MOUSE_WHEEL = 1u << 3,
    KLY_LISTEN_GAMEPAD_BUTTONS = 1u << 4,
    KLY_LISTEN_GAMEPAD_AXES = 1u << 5,
};

/* What KlyGameApi.ui_set and ui_get address on a widget. */
typedef enum KlyGameUiProp {
    KLY_GAME_UI_PROP_TEXT,    /* text, button, edit (ui_set: text) */
    KLY_GAME_UI_PROP_LOC,     /* a string table key shown instead (ui_set: text) */
    KLY_GAME_UI_PROP_VALUE,   /* slider */
    KLY_GAME_UI_PROP_VISIBLE, /* 1 / 0 */
    KLY_GAME_UI_PROP_ENABLED,
    KLY_GAME_UI_PROP_CHECKED,
} KlyGameUiProp;

/* An event one script sends another (kly/script.h's kly_send,
 * kly_broadcast; on_event receives it). The sender fills in the payload
 * fields it wants; name, sender and target are set by the runtime. Events
 * are delivered within the tick they are sent in (kly/script.h's order),
 * so none is pending between ticks: saves and replays need nothing more. */
#define KLY_EVENT_TEXT_MAX 64u   /* name and text: longer ones are cut */
typedef struct KlyScriptEvent {
    const char *name;     /* the event's name */
    KlyEntity sender;     /* the entity whose script sent it */
    KlyEntity target;     /* the entity it was sent to; 0 when broadcast */
    /* payload */
    KlyEntity entity;
    double value;
    KlyVec3 vec;
    const char *text;     /* "" none */
} KlyScriptEvent;

typedef struct KlyGameApi {
    uint32_t size, version;
    KlyRuntime *rt;
    /* time */
    uint64_t (*tick)(const KlyRuntime *rt);
    float (*dt)(const KlyRuntime *rt);
    /* input actions by name (0 / false when the map has no such action) */
    float (*action_value)(const KlyRuntime *rt, const char *action);
    bool (*action_down)(const KlyRuntime *rt, const char *action);
    bool (*action_pressed)(const KlyRuntime *rt, const char *action);
    /* entities */
    KlyEntity (*entity_by_guid)(const KlyRuntime *rt, uint64_t guid);
    uint64_t (*entity_guid)(const KlyRuntime *rt, KlyEntity e);
    /* Position of an entity in its world (metres, double), from (InZone, z)
     * and KlyTransform; false if it has none. */
    bool (*entity_world_pos)(const KlyRuntime *rt, KlyEntity e, KlyWorld **world, KlyDVec3 *out);
    /* worlds and zones */
    KlyWorld *(*world)(const KlyRuntime *rt, const char *key);
    const char *(*world_key)(const KlyWorld *w);
    /* A zone-local point of a zone (any world, by key) as a global position. */
    bool (*zone_point)(const KlyRuntime *rt, KlyZoneKey zone, KlyVec3 local, KlyWorld **world, KlyGlobalPos *out);
    /* world shifts (shift.h) */
    KlyShift (*world_shift)(KlyRuntime *rt, KlyEntity e, const KlyShiftDesc *desc);
    KlyShiftState (*shift_state)(const KlyRuntime *rt, KlyShift s);
    /* assets: GUID of a path under assets/ (0 without the asset database) */
    uint64_t (*asset)(const KlyRuntime *rt, const char *path);
    /* animation graphs (anim_graph.h): an animator parameter by name */
    bool (*animator_set)(KlyRuntime *rt, KlyEntity e, const char *param, float value);
    bool (*animator_get)(const KlyRuntime *rt, KlyEntity e, const char *param, float *out);
    /* views: follow a camera entity by name (a camera brain, usually) */
    void (*view_follow_camera)(KlyRuntime *rt, uint32_t view, const char *camera_name);
    /* timelines (timeline.h): control a director; the i-th signal fired
     * in this tick (false past the last), with its director */
    bool (*director_play)(KlyRuntime *rt, KlyEntity director);
    bool (*director_skip)(KlyRuntime *rt, KlyEntity director);
    bool (*timeline_signal)(const KlyRuntime *rt, uint32_t i, const char **name, KlyEntity *director);
    /* camera-relative input: kly_runtime_view_camera_rot */
    bool (*view_camera_rot)(const KlyRuntime *rt, KlyEntity e, KlyQuat *out);
    /* ---- component scripts (kly/script.h) ----
     * Registers a script's component (tagged with ctx's module) and runs
     * its callbacks from then on; scripts_unload drops the module's
     * callbacks (its components stay). */
    bool (*script_register)(KlyRuntime *rt, KlyModuleCtx *ctx, const KlyScriptDef *def);
    void (*scripts_unload)(KlyRuntime *rt, KlyModuleCtx *ctx);
    /* Entities with component id, lowest GUID first (then by handle):
     * writes up to cap, returns how many there are. */
    uint32_t (*find_all)(const KlyRuntime *rt, KlyId id, KlyEntity *out, uint32_t cap);
    /* A new entity (deferred while systems run) in near's zone at a
     * zone-local position, copying original's components (0: empty),
     * with a GUID from the ECS's deterministic sequence. */
    KlyEntity (*spawn)(KlyRuntime *rt, KlyEntity original, KlyEntity near, KlyVec3 pos);
    /* Physics queries in from's world, positions zone-local to from; from's
     * own body is ignored. */
    bool (*raycast)(const KlyRuntime *rt, KlyEntity from, KlyVec3 origin, KlyVec3 dir, float max_dist, KlyGameHit *hit);
    uint32_t (*overlap_sphere)(const KlyRuntime *rt, KlyEntity from, KlyVec3 center, float radius, KlyEntity *out,
                               uint32_t cap);
    /* ---- game UI (kly/script.h's kly_ui_*) ----
     * ui_show: shows or hides ui/<layout>.kui ("hud": the HUD), loaded the
     * first time it is shown. ui_set: a widget's property, by id (the first
     * widget with it, roots in creation order); ui_get: what the tick last
     * wrote or the delivered events changed (never the UI's live state, so
     * a read is the same in a replay or without a UI). ui_event: the i-th
     * UI event of this tick, false past the last. Without a UI (headless)
     * ui_show and ui_set change nothing on screen; ui_get still answers. */
    bool (*ui_show)(KlyRuntime *rt, const char *layout, bool show);
    bool (*ui_set)(KlyRuntime *rt, const char *id, uint32_t prop, float value, const char *text);
    bool (*ui_get)(const KlyRuntime *rt, const char *id, uint32_t prop, float *value);
    bool (*ui_event)(const KlyRuntime *rt, uint32_t i, KlyGameUiEvent *out);
    /* ---- characters (kly_runtime_char_set_look / _copy_look / _creator) ---- */
    bool (*char_set_look)(KlyRuntime *rt, KlyEntity e, uint64_t kchar_asset);
    bool (*char_copy_look)(KlyRuntime *rt, KlyEntity dst, KlyEntity src);
    bool (*char_creator)(KlyRuntime *rt, KlyEntity e);
    /* ---- sky and sea (kly/celestial.h) ----
     * World w's celestial system, the calendar date now, the sky now seen
     * from `at` and the sea level at `at` (absolute world metres, as
     * entity_world_pos gives them): kly_runtime_celestial, _state and
     * kly_runtime_tide. False without a celestial system. */
    bool (*celestial)(KlyRuntime *rt, const KlyWorld *w, KlyCelestialDesc *out);
    bool (*celestial_date)(KlyRuntime *rt, const KlyWorld *w, KlyCalendarDate *out);
    bool (*celestial_state)(KlyRuntime *rt, const KlyWorld *w, KlyDVec3 at, KlyCelestialState *out);
    bool (*tide)(KlyRuntime *rt, const KlyWorld *w, KlyDVec3 at, KlyTide *out);
    /* ---- shift events (kly/script.h's kly_shift_tick_event) ----
     * The i-th world shift event the last tick raised (what on_shift is
     * called with this tick), false past the last. Reading takes nothing
     * away: on_shift still sees every event. */
    bool (*shift_event)(const KlyRuntime *rt, uint32_t i, KlyShiftEvent *out);
    /* ---- water and wind (kly/water.h; kly/script.h's kly_water_at,
     * kly_in_water, kly_wind, kly_sea_level, kly_add_force) ----
     * Points are world metres (entity_world_pos). add_force: a force at the
     * body's origin and a torque on an entity's dynamic body, for the next
     * physics step (false: no such body). */
    bool (*water_at)(KlyRuntime *rt, KlyWorld *world, KlyDVec3 p, KlyWaterInfo *out);
    bool (*wind_at)(KlyRuntime *rt, KlyWorld *world, KlyDVec3 p, KlyVec3 *out);
    double (*sea_level)(KlyRuntime *rt, KlyWorld *world);
    bool (*add_force)(KlyRuntime *rt, KlyEntity e, KlyVec3 force, KlyVec3 torque);
    /* ---- character expressions (kly_runtime_char_set_expression) ---- */
    bool (*char_set_expression)(KlyRuntime *rt, KlyEntity e, const char *name, float weight);
    /* ---- sounds (kly/sound.h; kly/script.h's kly_sound_*) ----
     * sound_play: kly_runtime_sound_play. sound_set: what 0 stops, 1 sets
     * the volume, 2 the pitch (kly_runtime_sound_stop, _set_volume,
     * _set_pitch), 3 asks whether a loop still plays (value unused).
     * sound_bus: sets a bus's volume when volume >= 0, returns it. */
    KlySound (*sound_play)(KlyRuntime *rt, KlyEntity from, const KlySoundDesc *desc);
    bool (*sound_set)(KlyRuntime *rt, KlySound s, uint32_t what, float value);
    float (*sound_bus)(KlyRuntime *rt, uint32_t bus, float volume);
    /* ---- save slots (kly/save_slots.h; kly/script.h's kly_save_game,
     * kly_load_game, kly_save_list, kly_save_status) ---- */
    bool (*save_request)(KlyRuntime *rt, uint32_t op, const char *slot, const char *meta);
    uint32_t (*save_slots)(KlyRuntime *rt, KlySaveSlot *out, uint32_t cap);
    void (*save_status)(const KlyRuntime *rt, KlySaveStatus *out);
    /* ---- physics queries with shapes and layers (kly/script.h's
     * kly_raycast_all, kly_shape_cast, kly_overlap, kly_layer) ----
     * In from's world, positions zone-local to from, from itself (its body
     * and its character) ignored. cast: a ray (shape NULL) or a shape swept
     * from origin along dir (normalised here) up to max_dist; every hit,
     * nearest first (equal distances: by entity GUID, terrain and tiles
     * last), an entity once (at its nearest), a shape that starts inside
     * something hits it at distance 0. overlap: the entities whose bodies
     * (and characters, with filter->characters) touch the shape at center,
     * by entity GUID, terrain and tiles left out. Both write up to cap and
     * return how many there are. physics_layer: a layer by name, the
     * project's (Project Settings) or built in, -1 if none. */
    uint32_t (*cast)(const KlyRuntime *rt, KlyEntity from, const KlyGameShape *shape, KlyVec3 origin, KlyVec3 dir,
                     float max_dist, const KlyGameFilter *filter, KlyGameHit *hits, uint32_t cap);
    uint32_t (*overlap)(const KlyRuntime *rt, KlyEntity from, const KlyGameShape *shape, KlyVec3 center,
                        const KlyGameFilter *filter, KlyEntity *out, uint32_t cap);
    int32_t (*physics_layer)(const KlyRuntime *rt, const char *name);
    /* ---- input rebinding (kly/script.h's kly_input_*; kly_runtime_rebind
     * below) ----
     * input_rebind: sets binding `slot` of an action (slot == its binding
     * count: adds one; b NULL: removes the slot). input_listen: the next
     * control the player presses (of `sources`, KLY_LISTEN_*) becomes that
     * binding, delivered as a KLY_GAME_UI_REBIND event at the start of a
     * later tick; Escape cancels; listening again replaces it.
     * input_reset: an action's bindings (NULL: every action's) back to the
     * project's input.kdl. input_binding: an action's i-th binding (false
     * past the last); input_binding_label its name for a menu ("Space",
     * "Mouse Left", "Gamepad South", "Mouse X"). Changes go into the
     * player's input.user (beside settings.user), outside saves. */
    bool (*input_rebind)(KlyRuntime *rt, const char *action, uint32_t slot, const KlyBinding *b);
    bool (*input_listen)(KlyRuntime *rt, const char *action, uint32_t slot, uint32_t sources);
    bool (*input_listening)(const KlyRuntime *rt, const char **action);
    bool (*input_reset)(KlyRuntime *rt, const char *action);
    bool (*input_binding)(const KlyRuntime *rt, const char *action, uint32_t i, KlyBinding *out);
    bool (*input_binding_label)(const KlyRuntime *rt, const KlyBinding *b, char *buf, uint32_t cap);
    /* ---- script timers, events and prefabs (kly/script.h's kly_timer_*,
     * kly_send, kly_broadcast, kly_spawn_prefab) ----
     * Timers belong to the calling script on s->entity (its script_timers
     * field). timer_start: fires `ticks` ticks from now (at least 1), then
     * every `period` ticks (0: once); returns the handle (0: no such
     * script instance). timer_cancel: the timer `timer`, or (timer 0)
     * every timer named `name` (NULL: every timer); returns how many.
     * timer_left: ticks until the timer (or the first named one) fires,
     * -1 when none runs. timer_fired: whether it (or one named `name`)
     * fired this tick. event_send: queues an event for target's scripts,
     * or for every script when broadcast; false when the name is empty or
     * the tick's event limit is reached. spawn_prefab: a .kprefab asset's
     * entities in near's zone (kly/prefab.h, kly_runtime_spawn_prefab). */
    uint64_t (*timer_start)(KlyRuntime *rt, const KlyScript *s, uint64_t ticks, uint64_t period, const char *name);
    uint32_t (*timer_cancel)(KlyRuntime *rt, const KlyScript *s, uint64_t timer, const char *name);
    int64_t (*timer_left)(const KlyRuntime *rt, const KlyScript *s, uint64_t timer, const char *name);
    bool (*timer_fired)(const KlyRuntime *rt, const KlyScript *s, uint64_t timer, const char *name);
    bool (*event_send)(KlyRuntime *rt, const KlyScript *s, KlyEntity target, bool broadcast, const char *name,
                       const KlyScriptEvent *payload);
    KlyEntity (*spawn_prefab)(KlyRuntime *rt, uint64_t prefab, KlyEntity near, KlyVec3 pos);
    /* ---- the hierarchy (kly/script.h's kly_children, kly_prefab_root) ----
     * children: e's children (ChildOf) in sibling order (kly/ecs.h's
     * KlySibling: the authored order, the same in every run, replay and
     * load); writes up to cap,
     * returns how many there are. prefab_root: the root of the prefab
     * instance e is part of (e itself or the nearest entity above it whose
     * KlyPrefabLink is a root; a nested prefab's instance is its own),
     * 0 when e isn't part of one. */
    uint32_t (*children)(const KlyRuntime *rt, KlyEntity e, KlyEntity *out, uint32_t cap);
    KlyEntity (*prefab_root)(const KlyRuntime *rt, KlyEntity e);
} KlyGameApi;

const KlyGameApi *kly_runtime_game_api(const KlyRuntime *rt);

/* A module compiled into the executable (KLY_MODULE_STATIC). */
typedef struct KlyStaticModule {
    const char *name;
    KlyModuleEntryFn load, unload;
} KlyStaticModule;

/* Builds (or opens, for static ones) and loads the project's modules now;
 * returns how many are running. Creation does this when build_modules or
 * static modules are given. */
uint32_t kly_runtime_load_project_modules(KlyRuntime *rt);
/* Module id of a project module that is running, 0 otherwise. */
uint32_t kly_runtime_module(const KlyRuntime *rt, const char *name);
/* Polls the hot-reload watchers now (kly_runtime_frame_boundary does) and
 * applies swaps that are ready; returns the number of modules reloaded. */
uint32_t kly_runtime_poll_modules(KlyRuntime *rt);

/* In-memory zone content that replaces the zone file (play-mode snapshots,
 * tests). NULL text removes the override. Takes effect at the next read. */
void kly_runtime_zone_override(KlyRuntime *rt, KlyZoneKey zone, const char *text);

/* ---- simulation ---------------------------------------------------------------- */

/* One fixed tick (see the order above). */
void kly_runtime_tick(KlyRuntime *rt);
void kly_runtime_run_ticks(KlyRuntime *rt, uint64_t count);
/* Accumulates frame_dt_s and runs the ticks that fit, then the frame
 * boundary work and, with a renderer, a frame. Returns the ticks run. */
uint32_t kly_runtime_frame(KlyRuntime *rt, double frame_dt_s);
/* Frame boundary work alone: pending settings (including display.window_mode
 * for KlyRuntimeDesc.window, and the stream's HLOD threshold from
 * render.hlod.distance), module reloads, audio. Captures
 * (kly_runtime_render_offscreen, _render_to_texture) apply the pending
 * settings themselves, the same way, so they need no boundary for that;
 * kly_runtime_present does not (kly_runtime_frame runs the boundary). */
void kly_runtime_frame_boundary(KlyRuntime *rt);
/* Shortest frame display.frame_cap allows, in nanoseconds (0 = no cap):
 * frame loops sleep out the rest (presentation only). */
uint64_t kly_runtime_frame_min_ns(const KlyRuntime *rt);

uint64_t kly_runtime_tick_index(const KlyRuntime *rt);  /* ticks run so far */
double kly_runtime_time(const KlyRuntime *rt);          /* simulation seconds */
float kly_runtime_dt(const KlyRuntime *rt);             /* 1 / tick_hz */
/* Fraction of a tick accumulated past the last one (render interpolation). */
float kly_runtime_alpha(const KlyRuntime *rt);

/* While the display is lost (kly_platform_display_lost, until a reconnect
 * gives a window again) a game may want time to go on: with this set
 * (klyto-player: --tick-while-lost or KLY_RECONNECT_TICK=1; game code may
 * set it any time) kly_runtime_outage_frame runs the ticks the elapsed
 * time asks for, like kly_runtime_frame, with no window and no input (the
 * app released it); without it the game pauses (no ticks). Either way the
 * session stays deterministic: ticks only ever happen through the fixed
 * step, and a recording keeps every tick's input (none during an outage),
 * so a replay runs the same ticks. Returns the ticks run. */
void kly_runtime_set_tick_while_lost(KlyRuntime *rt, bool tick);
bool kly_runtime_tick_while_lost(const KlyRuntime *rt);
uint32_t kly_runtime_outage_frame(KlyRuntime *rt, double frame_dt_s);

/* Raw platform event (frame rate). Simulation sees it at the next tick. */
void kly_runtime_feed_event(KlyRuntime *rt, const KlyEvent *ev);

/* Streams in lockstep until every Full/Active zone wanted by the views is
 * instantiated, without advancing simulation time (a loading screen).
 * Returns false if that didn't happen within max_rounds (0 = 1000). */
bool kly_runtime_settle(KlyRuntime *rt, uint32_t max_rounds);
/* Every zone the views want at Full or Active is instantiated and no zone
 * request is in flight (a save taken now reloads into the same state).
 * HLOD loads and bakes don't count: they are presentation, and a parent
 * node's bake waits for its children's GPU bakes, which only ticks run. */
bool kly_runtime_settled(const KlyRuntime *rt);

/* ---- views and the player ---------------------------------------------------- */

#define KLY_RUNTIME_MAX_VIEWS 4

/* A view follows a focus entity (by GUID) or a camera entity by name (the
 * first live entity with that KlyName). One active zone per view. */
void kly_runtime_view_follow(KlyRuntime *rt, uint32_t view, uint64_t focus_guid);
void kly_runtime_view_follow_camera(KlyRuntime *rt, uint32_t view, const char *camera_name);
void kly_runtime_view_clear(KlyRuntime *rt, uint32_t view);

/* What a first-person view (one whose focus entity carries the eye: no
 * KlyCamera) draws of that entity's own skinned body. 0 (the default):
 * nothing, so the eye never looks out from inside the head.
 * KLY_VIEW_BODY_HEADLESS draws the body without the head and what rides
 * on it (hair, eyes, teeth, glasses, hearing aids: every triangle skinned
 * mostly to the bone named "Head" or below it, except bones below it whose
 * segment hangs lower than the neck at rest: long hair past the shoulders
 * stays); KLY_VIEW_BODY_SHADOW makes
 * the whole body cast its shadow without being seen. Both: the headless
 * body is seen and the whole body's shadow (head included) is cast.
 * Portal views of the same frame still see the whole body when either is
 * set. The setting is part of the view's state in save games (the
 * runtime chunk) and survives kly_runtime_view_clear. */
enum { KLY_VIEW_BODY_HEADLESS = 1u << 0, KLY_VIEW_BODY_SHADOW = 1u << 1 };
void kly_runtime_view_set_body(KlyRuntime *rt, uint32_t view, uint32_t flags);
uint32_t kly_runtime_view_body(const KlyRuntime *rt, uint32_t view);
bool kly_runtime_view_active(const KlyRuntime *rt, uint32_t view, KlyZoneRef *out);
/* Focus position of the view at the last tick. */
bool kly_runtime_view_focus(const KlyRuntime *rt, uint32_t view, KlyGlobalPos *out);
/* Zone events (Exited / Entered) of every view since the last call. */
uint32_t kly_runtime_poll_zone_events(KlyRuntime *rt, KlyZoneEvent *out, uint32_t cap);

typedef struct KlyPlayerDesc {
    const char *world;          /* NULL = the start zone's world */
    KlyZoneKey zone;            /* 0 = the project's start zone */
    KlyVec3 pos;                /* zone-local */
    float speed;                /* 0 = 5 m/s */
    uint64_t guid;              /* 0 = KLY_RUNTIME_PLAYER_GUID */
    uint32_t view;              /* view that follows it */
    bool no_body;               /* no kinematic capsule */
    /* Walk with a character controller (KlyCharacterBody: gravity, floors,
     * walls) instead of flying kinematically through everything. Game
     * modules can also add KlyCharacterBody to the player themselves. */
    bool walk;
} KlyPlayerDesc;

/* A .kprefab asset's entities (kly/prefab.h) in near's zone and world,
 * the root at a zone-local position, GUIDs from the ECS's deterministic
 * sequence; 0 when the asset isn't a prefab that loads (or there is no
 * asset database). Parsed prefabs are kept until the asset cooks again.
 * Works inside systems (deferred). What scripts call (kly_spawn_prefab). */
KlyEntity kly_runtime_spawn_prefab(KlyRuntime *rt, uint64_t prefab, KlyEntity near, KlyVec3 pos);

/* New game: spawns the player (Global save profile, KlyDynamic, KlyPlayer,
 * kinematic capsule, and the project's player character as a
 * KlyCharacterAsset when it names one) and makes the view follow it. */
KlyEntity kly_runtime_spawn_player(KlyRuntime *rt, const KlyPlayerDesc *desc);

/* A new game: spawns the player in the start zone and settles streaming.
 * The player starts at a KlyPlayerStart (walking, with its camera rig made
 * real: see KlyPlayerStart, KlyCameraRig), else at an entity named
 * "player_start" if a loaded zone has one (flying), else at the bottom
 * centre of the start zone. */
KlyEntity kly_runtime_new_game(KlyRuntime *rt);

/* The rotation camera-relative input uses for entity e: view 0's camera
 * entity's (when it follows a camera by name), brought into e's frame
 * (through a portal while the camera still looks through one). False
 * when view 0 follows a focus entity. */
bool kly_runtime_view_camera_rot(const KlyRuntime *rt, KlyEntity e, KlyQuat *out);

/* Global position of an entity from its (InZone, z) and KlyTransform. */
bool kly_runtime_entity_global(const KlyRuntime *rt, KlyEntity e, KlyWorld **world, KlyGlobalPos *out);

/* Zones instantiated right now (Full or Active), sorted by key. */
uint32_t kly_runtime_instantiated(const KlyRuntime *rt, KlyZoneKey *out, uint32_t cap);

/* ---- saves ------------------------------------------------------------------ */

/* Everything goes through save.h: profiles, zone chunks, the agents chunk,
 * RNG streams, the GUID seed, plus a runtime chunk (tick, views, active
 * zones, physics origins). Loading restores those and settles streaming.
 * Saving settles streaming first when loads are in flight (the same
 * lockstep rounds a load runs, without advancing time), so the runtime
 * that saved and one that loads the save continue identically; a session
 * being recorded notes the settle and its replay repeats it. Call between
 * ticks. Game code saves and loads through save slots instead
 * (kly/save_slots.h), at the end of a tick; a load made here also counts
 * as a finished load for kly_runtime_save_status (slot ""), so the next
 * tick's scripts see that the game was loaded. The sound chunk keeps the
 * looping sounds and bus volumes (kly/sound.h). */
bool kly_runtime_save(KlyRuntime *rt, const char *path);
bool kly_runtime_load(KlyRuntime *rt, const char *path, KlySaveReport *report);
void kly_runtime_save_mem(KlyRuntime *rt, KlyBinWriter *out);
bool kly_runtime_load_mem(KlyRuntime *rt, const void *data, size_t size, KlySaveReport *report);

/* ---- determinism ---------------------------------------------------------------- */

typedef enum KlyDigestFlags {
    KLY_DIGEST_ENTITIES = 1u << 0,  /* one cell per (entity GUID, component) */
    KLY_DIGEST_AGENTS = 1u << 1,    /* "#agents": the agent table */
    KLY_DIGEST_PHYSICS = 1u << 2,   /* "#physics/<world>": body state (ids: creation order, or a save) */
    KLY_DIGEST_INPUT = 1u << 3,     /* "#input": this tick's action states */
    KLY_DIGEST_RUNTIME = 1u << 4,   /* "#residency", "#guid", "#rng", "#time" */
    KLY_DIGEST_ALL = 0x1Fu,
    /* Everything a save carries over exactly (body ids are recreated). */
    KLY_DIGEST_PORTABLE = KLY_DIGEST_ENTITIES | KLY_DIGEST_AGENTS | KLY_DIGEST_RUNTIME,
} KlyDigestFlags;

typedef struct KlyDigestCell {
    uint64_t guid;              /* entity GUID; 0 for "#..." cells and anonymous entities */
    const char *name;           /* interned: component name, "(Relation)" or "#..." */
    uint64_t hash;
} KlyDigestCell;

typedef struct KlyStateDigest {
    KlyVec(KlyDigestCell) cells; /* sorted by (guid, name) */
    uint64_t hash;               /* over every cell, in order */
    uint64_t tick;
} KlyStateDigest;

/* Recomputes out (its storage is reused, so steady state does not allocate). */
void kly_runtime_digest(KlyRuntime *rt, uint32_t flags, KlyStateDigest *out);
void kly_digest_free(KlyStateDigest *d);
/* First cell that differs, false if none: entity cells in (guid, name)
 * order first, then "#..." cells (a divergence usually reaches physics or
 * agents too; the component is the useful name). A cell missing on one
 * side is reported with hash 0 there. */
bool kly_digest_first_diff(const KlyStateDigest *a, const KlyStateDigest *b, KlyDigestCell *in_a,
                           KlyDigestCell *in_b);

typedef struct KlyReplayResult {
    bool diverged;
    uint64_t ticks;             /* ticks replayed */
    uint64_t verified;          /* ticks compared against the recording */
    uint64_t tick;              /* first divergent tick (1-based: after that many ticks) */
    uint64_t guid;              /* entity of the first differing cell (0 = not an entity) */
    char component[64];         /* its component, relation or "#..." name */
    uint64_t expected, actual;  /* cell hashes ("missing" = 0) */
} KlyReplayResult;

/* Records the session from the next tick: input to `path` (platform replay
 * format) and the digest stream to `path`.khash. Stop writes both. */
bool kly_runtime_record_start(KlyRuntime *rt, const char *path, uint32_t digest_flags);
bool kly_runtime_record_stop(KlyRuntime *rt);
/* Replays `path` from the next tick; with verify, each tick's digest is
 * compared with `path`.khash. */
bool kly_runtime_replay_start(KlyRuntime *rt, const char *path, bool verify);
bool kly_runtime_replay_finished(const KlyRuntime *rt);
/* Result so far; replay stops checking after the first divergence. */
void kly_runtime_replay_result(const KlyRuntime *rt, KlyReplayResult *out);
void kly_runtime_replay_stop(KlyRuntime *rt);

/* What a recording keeps besides the per-tick action states (the input
 * recording) and the digest stream: session events, each at the tick
 * boundary it happened after (counted in ticks since recording began, so
 * a load turning the game's tick back doesn't move them), which a replay
 * repeats there instead of taking them live:
 *   - what save slot requests read and returned (kly_save_game and
 *     friends: a load's file bytes, slot lists, results);
 *   - a save's streaming settle and when the character base appeared;
 *   - every game UI event a tick saw (clicks, slider changes, the
 *     character creator, answers to kly_input_listen);
 *   - the input bindings in effect when recording started (the player's
 *     input.user over the project's input.kdl), applied before the first
 *     replayed tick so scripts that read them (kly_input_binding) see what
 *     the recorded session saw; changes after that are script calls,
 *     which repeat, or listen answers, which are UI events;
 *   - debug edits (kly_runtime_debug_edit): fields, components added and
 *     removed from the editor while the game ran.
 * A replay writes nothing to the player's files. */

/* ---- debug edits ----
 * A change made to the running game from outside it (the editor's
 * Inspector while Play is paused, its live edits), applied now, between
 * ticks, and recorded as a session event, so a replay of the session
 * makes the same change at the same boundary. op: set fields (kdl: a node
 * whose properties and children are the fields, "c { pos 1.0 2.0 3.0 }"),
 * add the component (kdl: its fields over the defaults, "" for a tag), or
 * remove it (kdl ignored). False (nothing changed) while replaying (the
 * recording's own edits apply), for an unknown entity or component, or
 * bad text. */
typedef enum KlyDebugEditOp {
    KLY_DEBUG_EDIT_SET,
    KLY_DEBUG_EDIT_ADD,
    KLY_DEBUG_EDIT_REMOVE,
} KlyDebugEditOp;
bool kly_runtime_debug_edit(KlyRuntime *rt, KlyDebugEditOp op, uint64_t guid, const char *component, const char *kdl);

/* ---- the player's bindings (KlyGameApi.input_rebind and friends) ----
 * The same calls for tools and tests, checked now (false: no such action,
 * slot or control) and made at the start of the next tick as game UI
 * events (KLY_GAME_UI_REBIND, action "input.set", "input.listen",
 * "input.reset"), so a recording keeps them and a replay makes them at
 * the same tick. bindings_path: input.user's path (NULL when the runtime
 * has no settings path). */
bool kly_runtime_rebind(KlyRuntime *rt, const char *action, uint32_t slot, const KlyBinding *b);
bool kly_runtime_rebind_listen(KlyRuntime *rt, const char *action, uint32_t slot, uint32_t sources);
bool kly_runtime_rebind_reset(KlyRuntime *rt, const char *action);
const char *kly_runtime_bindings_path(const KlyRuntime *rt);

/* ---- rendering ------------------------------------------------------------------ */

struct KlyRuntimeFrameView {
    KlyWorld *world;
    KlyGlobalPos camera;        /* camera-relative rendering origin */
    KlyQuat rot;                /* camera orientation (looks down -Z) */
    KlyMat4 view, proj;         /* camera-relative view (translation 0) */
    float fov_y_rad;
    uint32_t width, height;
};

/* The lighting environment and depth of field a view renders with this
 * frame (world file `environment` node, KlyEnvironment, KlyCameraFocus;
 * presentation only). False for an unused view. */
typedef struct KlyRuntimeEnvironment {
    float fog_density, fog_height_falloff, fog_base_height, fog_anisotropy;
    KlyVec3 fog_albedo;
    float fog_distance;
    float exposure;              /* 0 = 1 */
    float focus_distance;        /* 0 = no depth of field */
    float focus_range, focus_max_blur;
} KlyRuntimeEnvironment;
bool kly_runtime_environment(KlyRuntime *rt, uint32_t view, KlyRuntimeEnvironment *out);
/* The same environment in full (sky and grade too; render.h). */
struct KlyEnvironmentDesc;
bool kly_runtime_environment_desc(KlyRuntime *rt, uint32_t view, struct KlyEnvironmentDesc *out);
/* Replaces world `world`'s `environment` node (NULL: the defaults) while
 * the game runs, as a saved .kworld's hot reload does: the editor's live
 * Environment edits during Play. Presentation only. False: no such world. */
struct KlyKdlNode;
bool kly_runtime_set_world_environment(KlyRuntime *rt, const char *world, const struct KlyKdlNode *env);
/* Water and wind (kly/water.h). What a world point (metres) is in: the
 * ocean (its waves and this tick's tide included) or a KlyWater volume;
 * false and kind NONE when neither. */
bool kly_runtime_water_at(KlyRuntime *rt, KlyWorld *world, KlyDVec3 p, KlyWaterInfo *out);
/* The world's wind at a point now (still air without a `wind` node;
 * false: no such world). */
bool kly_runtime_wind_at(KlyRuntime *rt, KlyWorld *world, KlyDVec3 p, KlyVec3 *out);
/* The sea level this tick (the ocean's mean level plus the tide; 0 without
 * an ocean). */
double kly_runtime_sea_level(KlyRuntime *rt, KlyWorld *world);
/* Replaces world `world`'s `wind` and `ocean` nodes (NULL: none) while the
 * game runs: the editor's live edits during Play. Unlike the environment
 * this changes the simulation (waves, buoyancy, swimming) from the next
 * tick. False: no such world. */
bool kly_runtime_set_world_water(KlyRuntime *rt, const char *world, const struct KlyKdlNode *wind,
                                 const struct KlyKdlNode *ocean);
/* World `world`'s environment as the game holds it (its file's, hot
 * reloaded or set live; no KlyEnvironment over it). False: no such world. */
bool kly_runtime_world_environment(KlyRuntime *rt, const char *world, struct KlyEnvironmentDesc *out);

/* Camera of a view (from its camera entity, else the focus): this tick's,
 * or for a camera brain its output interpolated by kly_runtime_alpha
 * (presentation). */
bool kly_runtime_camera(const KlyRuntime *rt, uint32_t view, uint32_t width, uint32_t height,
                        KlyRuntimeFrameView *out);
/* Zone geometry, HLODs and skinned meshes upload asynchronously (their own
 * submission, drawn once resident: a zone's LOD stays until then), for
 * offscreen frames as for presenting ones. Wait until resident: blocks
 * until everything uploaded so far is on the GPU, so the next frame draws
 * it, including what that frame itself uploads (skinned meshes made while
 * collecting it); tests and captures call it before a frame that must show
 * what was loaded before it (deterministic captures). */
void kly_runtime_wait_resident(KlyRuntime *rt);
/* Renders view 0 into an offscreen RGBA8 target and reads it back into
 * rgba (width * height * 4 bytes). False without a renderer. Settings
 * still pending (options-screen changes, next-frame settings such as
 * render.aa.mode or display.render_scale, and what derives from them)
 * apply first, exactly as at a frame boundary: a capture shows the
 * settings as they are now. Nothing else of the boundary runs (module
 * reloads, asset and shader-graph swaps: kly_runtime_wait_shaders), and
 * the simulation is untouched (settings are presentation). */
bool kly_runtime_render_offscreen(KlyRuntime *rt, uint32_t width, uint32_t height, uint8_t *rgba);
/* Renders view 0 into `target`, a texture of the runtime's RHI
 * (kly_runtime_rhi) in the renderer's colour format (RGBA8 without a
 * window) with COLOR_TARGET or TRANSFER_DST usage, at its size: the frame
 * is copied into it on the GPU, without a CPU readback. Pending settings
 * apply first, as for kly_runtime_render_offscreen. With `external`
 * the texture is shared with another process (kly_rhi_texture_create_
 * exportable): it is taken back from it before the frame and handed to
 * it afterwards (kly_cmd_external_acquire / _release, GENERAL layout);
 * otherwise it is left in SHADER_READ. Blocks until the GPU is done, so
 * the other side may read it right away. The first frame into a texture
 * needs no hand-back; call kly_runtime_forget_render_target before
 * destroying one. False without a renderer or on a format mismatch. */
bool kly_runtime_render_to_texture(KlyRuntime *rt, KlyTexture target, bool external);
void kly_runtime_forget_render_target(KlyRuntime *rt, KlyTexture target);

typedef struct KlyRuntimeRenderStats {
    uint32_t gpu_zones;         /* instantiated zones with an uploaded batch */
    uint32_t hlod_loaded;       /* HLOD nodes loaded (CPU) */
    uint32_t zones_uploaded;    /* zone batches uploaded so far */
    uint32_t hlod_baked;        /* HLOD bakes run so far */
    /* Baked HLOD nodes whose shader-graph triangles still wait for their
     * GPU bake, and a digest of every baked node's content (by node id):
     * equal digests mean the same meshes and atlases. */
    uint32_t hlod_gpu_pending;
    uint32_t hlod_gpu_baked;    /* nodes whose shader-graph triangles were GPU-baked */
    uint64_t hlod_digest;
    /* skinned meshes in the last frame: drawn, and a first-person view's
     * own body (KLY_VIEW_BODY_*) cast as a shadow only or drawn headless
     * (with the headless mesh's triangles; its hanging bones, strands
     * below the head, and how many of them this frame's pose brought
     * below the neck, so they showed) */
    uint32_t skinned;
    /* of those, drawn at a lower level of detail (a character far away:
     * its hair's mass and locks coarser), and at the lowest (farther:
     * without its hair's small locks too) */
    uint32_t skinned_far, skinned_farthest;
    uint32_t own_shadow, own_headless, own_headless_triangles;
    uint32_t own_headless_hanging, own_headless_hanging_shown;
    /* static meshes that move (KlyDynamic, or a rigid body that isn't
     * static: drawn on their own, not in their zone's batch), and the
     * portal ghosts drawn for them (the part through a portal) */
    uint32_t moving_meshes, mover_ghosts;
    /* instanced zones drawing them (one per mesh, material, zone and 32 m
     * cell of it) and how many times such a zone was cooked (made, or
     * outgrown: joining and leaving only take and free its slots) */
    uint32_t mover_groups, mover_cooks;
    uint32_t shaders_compiling; /* shader graphs compiling in the background */
    /* batched static meshes hidden by KlyVisibility in the last frame, and
     * those of them hidden through an instance of their own and through
     * their vertex ranges in merged geometry (both from the frame they
     * are hidden) */
    uint32_t static_hidden, static_hidden_instanced, static_hidden_merged;
    /* static meshes hidden when their zone unloaded, which its HLODs leave
     * out (saved with the game) */
    uint32_t hlod_hidden_statics;
    /* Presentation into KlyRuntimeDesc.window (all 0 without a swapchain):
     * its size, whether it presents with vsync (FIFO) and whether the
     * surface can present without (display.vsync off has no effect when
     * it cannot). */
    bool swapchain;
    bool vsync, vsync_optional;
    uint32_t present_width, present_height;
    uint32_t presented;         /* frames presented so far */
} KlyRuntimeRenderStats;
KlyRuntimeRenderStats kly_runtime_render_stats(const KlyRuntime *rt);

/* Renders view 0 into KlyRuntimeDesc.window (kly_runtime_frame does this
 * after its ticks). False without a window or renderer. */
bool kly_runtime_present(KlyRuntime *rt);
/* Presents into another window from now on (NULL: none). The old window's
 * swapchain goes first (the GPU waited for), so after a lost display
 * (kly_platform_display_lost) the app can detach, destroy its window,
 * kly_platform_reconnect, make a new window and attach it: the simulation,
 * the GPU's zones and textures stay. A new window whose swapchain has
 * another format than the renderer draws in (another display, or zones
 * made before the first window) gets its frames converted (8-bit RGBA or
 * BGRA, UNORM or sRGB, and RGB10A2 swapchains). False when it can't present
 * (the runtime then has no window). */
bool kly_runtime_set_window(KlyRuntime *rt, KlyWindow *window);

/* ---- game UI --------------------------------------------------------------------
 * With KlyRuntimeDesc.ui the runtime drives kgui (kgui.h) every frame:
 *   nodes     an ECS of the UI's own, so UI never touches simulation state,
 *             digests, saves or entity ids; data bindings read the
 *             simulation ECS ("player.JacVitals.health")
 *   text      text.h (FreeType, HarfBuzz, MSDF atlases) with desc.fonts (the
 *             first face first in the fallback chain), else the project's
 *             ui/fonts/ *.ttf|otf, else the engine's default face
 *             (Inter, kly_text_default_font)
 *   content   the project's .kstyle sheets in ui/ over a default look,
 *             then ui/hud.kui (the HUD), at creation; with
 *             KlyRuntimeDesc.hot_reload they load again when any of them
 *             changes (checked twice a second), or on kly_runtime_ui_reload
 *   input     kly_runtime_feed_event routes pointer, key, text and gamepad
 *             events to the UI. Escape or gamepad Start toggles the options
 *             screen; while it is open the game's input map gets no key,
 *             text, button or click (releases still go through)
 *   options   generated from the settings registry (kly_gui_build_options);
 *             the player's changes are applied at the next frame boundary
 *   frame     kly_runtime_frame: frame boundary (settings), ticks, UI update
 *             (bindings, layout, events) with the frame's dt, then the frame,
 *             whose last pass draws the UI's draw list on the GPU (batched
 *             quads and MSDF text after post-processing). Presentation
 *             only: it may vary between runs. */

KlyGuiCtx *kly_runtime_gui(const KlyRuntime *rt);          /* NULL without ui */
/* The game's handler of UI events (clicks, value changes, cancel) the
 * runtime doesn't use itself, called during kly_runtime_ui_update in event
 * order: how an embedded screen (the character creator,
 * kly_char_creator_event) gets its input. */
typedef struct KlyGuiEvent KlyGuiEvent;
typedef void (*KlyRuntimeUiEventFn)(void *user, const KlyGuiEvent *ev);
void kly_runtime_ui_set_event_handler(KlyRuntime *rt, KlyRuntimeUiEventFn fn, void *user);
KlyText *kly_runtime_text(const KlyRuntime *rt);           /* NULL without ui */
/* String tables (loc keys): ui/strings/<lang>.kstrings, one per language
 * (kly_gui_strings_load's KDL; `strings lang="fr" name="Français"`). The
 * setting KLY_RUNTIME_LANGUAGE_KEY (Interface > Language in the options screen,
 * registered when there are tables) picks one; keys it lacks fall back to
 * the default language's table ("en" if there is one, else the first),
 * then show as the key. Changes apply at the frame boundary. The language
 * in use ("" without tables or ui): */
#define KLY_RUNTIME_LANGUAGE_KEY "interface.language"
const char *kly_runtime_ui_language(const KlyRuntime *rt);
KlyEntity kly_runtime_ui_hud(const KlyRuntime *rt);        /* root of ui/hud.kui, if any */
/* Loads the project's style sheets and ui/hud.kui again (a new HUD root);
 * false without ui. reloads: how many times (hot reload included). */
bool kly_runtime_ui_reload(KlyRuntime *rt);
uint32_t kly_runtime_ui_reloads(const KlyRuntime *rt);
/* Opens (builds) or closes the options screen; false without ui. */
bool kly_runtime_ui_options(KlyRuntime *rt, bool open);
bool kly_runtime_ui_options_open(const KlyRuntime *rt);
/* The credits screen (the options screen's Credits button): ui/credits.kui
 * when the project has one, else generated from the project's CREDITS*,
 * LICENSE* and NOTICE* files (a game build's licenses/project/), styled
 * by the classes .credits-title, -project, -heading, -body, -engine and
 * -close. A click on on-click="credits.close", Escape or back closes it.
 * False without ui. */
bool kly_runtime_ui_credits(KlyRuntime *rt, bool open);
bool kly_runtime_ui_credits_open(const KlyRuntime *rt);
/* Queues a game UI event as if the player made it (tools, tests): the
 * next tick sees it (KlyGameApi.ui_event). */
void kly_runtime_ui_push_event(KlyRuntime *rt, uint32_t type, const char *id, const char *action, float value,
                               const char *text);
KlyEntity kly_runtime_ui_credits_root(const KlyRuntime *rt);
/* The credit lines the engine's libraries ask a game to carry in its
 * documentation (FreeType's), one per entry: the credits screen ends with
 * the ones the project's files don't already have, and Build Game adds
 * them to the game's credits (licenses/project/). */
const char *const *kly_engine_credit_lines(uint32_t *count);
/* One UI frame at a viewport size (kly_runtime_frame does this with the
 * window's size; 0 keeps the last size). */
void kly_runtime_ui_update(KlyRuntime *rt, float dt, uint32_t width, uint32_t height);
/* The draw list of the last UI update (owned by the UI). */
const KlyGuiDrawList *kly_runtime_ui_draw_list(const KlyRuntime *rt);
/* Composites the last draw list over RGBA8 (or BGRA8) pixels on the CPU:
 * the reference the frame's GPU UI pass is tested against. */
void kly_runtime_ui_composite(const KlyRuntime *rt, uint8_t *pixels, uint32_t width, uint32_t height, bool bgra);

/* ---- player executable ---------------------------------------------------------- */

/* The klyto-player command line (apps/player is a thin wrapper):
 *   klyto-player [PROJECT] [--headless] [--ticks N] [--workers N]
 *                [--record FILE | --replay FILE [--verify]]
 *                [--load SAVE] [--save SAVE] [--bench] [--quiet]
 * Exit codes: KLY_PLAYER_EXIT_*. */
#define KLY_PLAYER_EXIT_OK 0
#define KLY_PLAYER_EXIT_ERROR 1        /* bad arguments, no project, a file not read or written */
#define KLY_PLAYER_EXIT_DIVERGED 2     /* --replay --verify: the replay diverged */
#define KLY_PLAYER_EXIT_BROKEN_BUILD 3 /* a game build incomplete or for another system */
int kly_player_main(int argc, char **argv);

KLY_EXTERN_C_END

#endif
