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
 *   1. input      kly_input_tick: sample (or replay) actions, record them
 *   2. ECS        PreUpdate, Update, PostUpdate, PhysicsSync (the physics
 *                 binding: push, step, pull), PreRender
 *   3. portals    kly_portal_step: swept traversal, cross-world transfers
 *   4. membership (InZone, z) of dynamic entities (KlyDynamic, materialized
 *                 agents), with positions rebased into their new zone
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
 *             cooked render batch of its static meshes and tiles
 *   generate  [I/O job] zone generators (zonegen.h) for generated zones
 *             and the terrain tiles of its columns (kly_terrain_read_zone)
 *   instantiate  kly_zone_read (entities with GUIDs and (InZone, zone)),
 *             tiles section into the world's tile grid, generated spawns,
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
 * world's view and the shift composite (shift_render.h). KlyRuntimeHooks
 * add further stream inputs and views. Main thread only. */
#ifndef KLY_RUNTIME_H
#define KLY_RUNTIME_H

#include "agents.h"
#include "assets.h"
#include "audio.h"
#include "ecs.h"
#include "module.h"
#include "physics.h"
#include "platform.h"
#include "portal.h"
#include "save.h"
#include "shift.h"
#include "settings.h"
#include "stream.h"
#include "world.h"
#include "zonegen.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyRuntime KlyRuntime;
/* Render types stay opaque so including the runtime doesn't pull in the
 * GPU headers. */
typedef struct KlyRhi KlyRhi;
typedef struct KlyRenderer KlyRenderer;
typedef struct KlyRenderGraph KlyRenderGraph;
typedef struct KlyTerrain KlyTerrain;

/* ---- components ------------------------------------------------------------ */

/* Moves with the built-in controller from the actions move_x, move_y and
 * move_z (zone-local axes; -Z is forward), at `speed` m/s. */
#define KLY_PLAYER_FIELDS(F)                                \
    F(float, speed, KLY_RANGE(0.0, 1000.0) KLY_UNITS("m/s")) \
    F(bool, frozen, KLY_NONE)
KLY_COMPONENT(KlyPlayer, KLY_PLAYER_FIELDS)

/* Entities whose (InZone, z) follows their position (with 2 m hysteresis). */
KLY_TAG(KlyDynamic)

/* Static mesh: mesh `mesh` of a model asset, drawn at the entity's transform.
 * Cooked into the zone's batch at load; never moves. */
#define KLY_STATIC_MESH_FIELDS(F)       \
    F(uint64_t, asset, KLY_ASSET_REF)   \
    F(uint32_t, mesh, KLY_NONE)
KLY_COMPONENT(KlyStaticMesh, KLY_STATIC_MESH_FIELDS)

/* A camera; a view can follow one by name. Looks down its local -Z. */
#define KLY_CAMERA_FIELDS(F)                                   \
    F(float, fov_deg, KLY_RANGE(1.0, 179.0) KLY_UNITS("deg"))  \
    F(float, near_m, KLY_RANGE(0.001, 100.0) KLY_UNITS("m"))   \
    F(float, far_m, KLY_RANGE(1.0, 1e7) KLY_UNITS("m"))
KLY_COMPONENT(KlyCamera, KLY_CAMERA_FIELDS)

/* ---- creation ---------------------------------------------------------------- */

/* KlyRuntimeDesc.workers: run every job inline on the calling thread. */
#define KLY_RUNTIME_NO_THREADS UINT32_MAX
/* GUID of the player spawned by kly_runtime_spawn_player by default. */
#define KLY_RUNTIME_PLAYER_GUID 0x706c617965720001ull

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
    const char *settings_path;  /* NULL = <project>/settings.user; "" = none */
    const char *input_path;     /* NULL = <project>/input.kdl (default map if missing); "" = default */
    bool assets;                /* open the asset database (implied by renderer) */
    bool cook_assets;           /* cook stale assets at startup and wait */
    bool renderer;              /* Vulkan renderer; skipped (logged) without a device */
    bool audio;                 /* mixer (the device belongs to the platform) */
    KlyWindow *window;          /* with renderer: present frames into this window */
    KlyRuntimeHooks hooks;
} KlyRuntimeDesc;

/* NULL (logged) if the project can't be loaded. */
KlyRuntime *kly_runtime_create(const KlyRuntimeDesc *desc);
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
KlyJobSystem *kly_runtime_jobs(const KlyRuntime *rt);          /* NULL with NO_THREADS */
/* Portals (links in the project and world files) and world shifts; the
 * shift system is also kly_shift_current() while the runtime lives. */
KlyPortalSystem *kly_runtime_portals(const KlyRuntime *rt);
KlyShiftSystem *kly_runtime_shifts(const KlyRuntime *rt);
/* Tilesets loaded from <project>/tilesets (compiled), by name. */
const KlyTileset *kly_runtime_tileset(const KlyRuntime *rt, const char *name);
/* The world's tile grid (tiles of its instantiated zones), or NULL. */
KlyTileGrid *kly_runtime_tiles(const KlyRuntime *rt, const KlyWorld *w);
/* The world's terrain (kly/terrain.h): tiles of every column holding an
 * instantiated zone, with heightfield bodies in the world's physics; drawn
 * in the main view. NULL if the world's terrain settings are invalid. */
KlyTerrain *kly_runtime_terrain(const KlyRuntime *rt, const KlyWorld *w);

/* Loads a game module library now (kly_module_host_open); 0 on failure. */
uint32_t kly_runtime_load_module(KlyRuntime *rt, const char *name, const char *lib_path);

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
/* Frame boundary work alone: pending settings, module reloads, audio. */
void kly_runtime_frame_boundary(KlyRuntime *rt);

uint64_t kly_runtime_tick_index(const KlyRuntime *rt);  /* ticks run so far */
double kly_runtime_time(const KlyRuntime *rt);          /* simulation seconds */
float kly_runtime_dt(const KlyRuntime *rt);             /* 1 / tick_hz */
/* Fraction of a tick accumulated past the last one (render interpolation). */
float kly_runtime_alpha(const KlyRuntime *rt);

/* Raw platform event (frame rate). Simulation sees it at the next tick. */
void kly_runtime_feed_event(KlyRuntime *rt, const KlyEvent *ev);

/* Streams in lockstep until every Full/Active zone wanted by the views is
 * instantiated, without advancing simulation time (a loading screen).
 * Returns false if that didn't happen within max_rounds (0 = 1000). */
bool kly_runtime_settle(KlyRuntime *rt, uint32_t max_rounds);
/* Every zone the views want at Full or Active is instantiated and no
 * request is in flight (a save taken now reloads into the same state). */
bool kly_runtime_settled(const KlyRuntime *rt);

/* ---- views and the player ---------------------------------------------------- */

#define KLY_RUNTIME_MAX_VIEWS 4

/* A view follows a focus entity (by GUID) or a camera entity by name (the
 * first live entity with that KlyName). One active zone per view. */
void kly_runtime_view_follow(KlyRuntime *rt, uint32_t view, uint64_t focus_guid);
void kly_runtime_view_follow_camera(KlyRuntime *rt, uint32_t view, const char *camera_name);
void kly_runtime_view_clear(KlyRuntime *rt, uint32_t view);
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
} KlyPlayerDesc;

/* New game: spawns the player (Global save profile, KlyDynamic, KlyPlayer,
 * kinematic capsule) and makes the view follow it. */
KlyEntity kly_runtime_spawn_player(KlyRuntime *rt, const KlyPlayerDesc *desc);

/* A new game: spawns the player in the start zone (at an entity named
 * "player_start" if a loaded zone has one) and settles streaming. */
KlyEntity kly_runtime_new_game(KlyRuntime *rt);

/* Global position of an entity from its (InZone, z) and KlyTransform. */
bool kly_runtime_entity_global(const KlyRuntime *rt, KlyEntity e, KlyWorld **world, KlyGlobalPos *out);

/* Zones instantiated right now (Full or Active), sorted by key. */
uint32_t kly_runtime_instantiated(const KlyRuntime *rt, KlyZoneKey *out, uint32_t cap);

/* ---- saves ------------------------------------------------------------------ */

/* Everything goes through save.h: profiles, zone chunks, the agents chunk,
 * RNG streams, the GUID seed, plus a runtime chunk (tick, views, active
 * zones, physics origins). Loading restores those and settles streaming. */
bool kly_runtime_save(KlyRuntime *rt, const char *path);
bool kly_runtime_load(KlyRuntime *rt, const char *path, KlySaveReport *report);
void kly_runtime_save_mem(KlyRuntime *rt, KlyBinWriter *out);
bool kly_runtime_load_mem(KlyRuntime *rt, const void *data, size_t size, KlySaveReport *report);

/* ---- determinism ---------------------------------------------------------------- */

typedef enum KlyDigestFlags {
    KLY_DIGEST_ENTITIES = 1u << 0,  /* one cell per (entity GUID, component) */
    KLY_DIGEST_AGENTS = 1u << 1,    /* "#agents": the agent table */
    KLY_DIGEST_PHYSICS = 1u << 2,   /* "#physics/<world>": body state (ids depend on creation order) */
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

/* ---- rendering ------------------------------------------------------------------ */

struct KlyRuntimeFrameView {
    KlyWorld *world;
    KlyGlobalPos camera;        /* camera-relative rendering origin */
    KlyQuat rot;                /* camera orientation (looks down -Z) */
    KlyMat4 view, proj;         /* camera-relative view (translation 0) */
    float fov_y_rad;
    uint32_t width, height;
};

/* Camera of a view this tick (from its camera entity, else the focus). */
bool kly_runtime_camera(const KlyRuntime *rt, uint32_t view, uint32_t width, uint32_t height,
                        KlyRuntimeFrameView *out);
/* Renders view 0 into an offscreen RGBA8 target and reads it back into
 * rgba (width * height * 4 bytes). False without a renderer. */
bool kly_runtime_render_offscreen(KlyRuntime *rt, uint32_t width, uint32_t height, uint8_t *rgba);

typedef struct KlyRuntimeRenderStats {
    uint32_t gpu_zones;         /* instantiated zones with an uploaded batch */
    uint32_t hlod_loaded;       /* HLOD nodes loaded (CPU) */
    uint32_t zones_uploaded;    /* zone batches uploaded so far */
    uint32_t hlod_baked;        /* HLOD bakes run so far */
} KlyRuntimeRenderStats;
KlyRuntimeRenderStats kly_runtime_render_stats(const KlyRuntime *rt);

/* Renders view 0 into KlyRuntimeDesc.window (kly_runtime_frame does this
 * after its ticks). False without a window or renderer. */
bool kly_runtime_present(KlyRuntime *rt);

/* ---- player executable ---------------------------------------------------------- */

/* The klyto-player command line (apps/player is a thin wrapper):
 *   klyto-player [PROJECT] [--headless] [--ticks N] [--workers N]
 *                [--record FILE | --replay FILE [--verify]]
 *                [--load SAVE] [--save SAVE] [--bench] [--quiet]
 * Exit codes: 0 ok, 1 error, 2 replay divergence. */
int kly_player_main(int argc, char **argv);

KLY_EXTERN_C_END

#endif
