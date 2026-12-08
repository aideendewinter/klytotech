/* Klytotech runtime — internal structures shared by the runtime_*.c files
 * (except runtime_render.c, which sees only runtime_render.h). */
#ifndef KLY_RUNTIME_INTERNAL_H
#define KLY_RUNTIME_INTERNAL_H

#include "kly/anim.h"
#include "kly/character.h"
#include "kly/camera.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/runtime.h"
#include "kly/serial.h"
#include "kly/shader_graph.h"
#include "kly/terrain.h"
#include "kly/thread.h"
#include "kly/tiles.h"
#include "kly/wfc.h"

#include "runtime_render.h"

#include <stdlib.h>

/* Module tags of the runtime's own systems (kly_systems_remove_module). */
#define RT_MODULE_TAG 0x4b520000u
#define RT_PHYSICS_TAG_BASE 0x4b530000u
#define RT_GAME_MODULE_BASE 1000u

#define RT_CHUNK_RUNTIME KLY_SAVE_FOURCC('R', 'N', 'T', 'M')
#define RT_CHUNK_CHARACTERS KLY_SAVE_FOURCC('C', 'H', 'R', 'S') /* characters' simulation state (hair) */
#define RT_CHUNK_HIDDEN KLY_SAVE_FOURCC('H', 'I', 'D', 'N')     /* static meshes hidden in unloaded zones (HLODs) */

typedef KlyVec(KlyZoneKey) RtKeyVec;

/* ---- tilesets ---- */

typedef struct RtTileset {
    char *name;
    KlyTileset ts;
    uint64_t *mesh_models;    /* per tile: model GUID of its mesh (0 = none) */
    uint64_t *mesh_materials; /* per tile: .kmat GUID drawn on it (0 = the mesh's own) */
} RtTileset;
typedef KlyVec(RtTileset *) RtTilesetVec;

/* ---- worlds ---- */

typedef struct RtZoneOffset {
    KlyEntity zone;           /* zone entity */
    KlyIVec3 anchor;
} RtZoneOffset;

typedef struct RtSkyCache {
    KlySkyDesc desc;
    KlySkyModel model;
    uint64_t used;            /* frame it was last used in */
} RtSkyCache;

typedef struct RtWaterWorld RtWaterWorld; /* runtime_water.h */

typedef struct RtWorld {
    KlyWorld *world;
    KlyEntity entity;
    const RtTileset *tileset; /* the world's tileset (extras: tileset "name") for generators */
    KlyTileGrid *tiles;       /* tiles of instantiated zones */
    /* physics: one world while the world is resident */
    KlyPhysicsWorld *physics;
    KlyPhysicsEcs *binding;
    uint32_t physics_tag;
    KlyIVec3 origin;          /* physics origin: an anchor cell */
    KlyVec(RtZoneOffset) zones;  /* zone entities whose offsets the binding knows */
    KlyMap zone_slot;         /* zone entity index -> index into zones */
    uint32_t instantiated;    /* real zones */
    uint32_t implicit;        /* implicit zones loaded */
    KlyTerrain *terrain;      /* tiles of columns with an instantiated zone (NULL if unusable) */
    KlyTerrainOffsets *offsets_next; /* recooked layer materials' offsets, for the next tick */
    bool offsets_pending;
    /* hot reload (KlyRuntimeDesc.hot_reload): the .kworld's environment
     * node as last read from disk, replacing the loaded one once the file
     * changed (presentation only) */
    KlyKdlDoc *env_file;
    uint64_t env_hash; /* content of the world file at the last poll (0: not polled) */
    /* the environment's celestial system (kly_runtime_celestial), read again
     * when env_rev moves (the environment was set or reloaded) */
    KlyCelestialDesc *celestial;
    uint32_t env_rev, celestial_rev;
    RtWaterWorld *water;      /* wind, ocean, sea level, volumes (runtime_water.c) */
} RtWorld;
typedef KlyVec(RtWorld *) RtWorldVec;

/* ---- views ---- */

typedef struct RtView {
    bool used;
    uint64_t focus_guid;      /* 0 = camera_name */
    char *camera_name;
    uint64_t camera_guid;     /* resolved from the name, re-resolved when it dies */
    bool has_tracker;
    KlyZoneTracker tracker;
    bool has_focus;
    KlyGlobalPos focus, prev_focus;
    KlyVec3 velocity;
    bool has_anchor;          /* active zone the physics origin last followed */
    KlyIVec3 anchor;
    KlyZoneKey active_key;
    bool implicit_dirty;      /* the set of implicit zones near the active zone changed */
    uint32_t body;            /* KLY_VIEW_BODY_*: the first-person body */
} RtView;

/* An implicit zone (empty cell) treated as Full: near an active zone. */
typedef struct RtImplicit {
    KlyZoneKey key;
    RtWorld *world;
    KlyIVec3 cell;
    KlyEntity entity;
    bool wanted;              /* scratch: wanted this pass */
} RtImplicit;
typedef KlyVec(RtImplicit) RtImplicitVec;

/* ---- loader blobs ---- */

typedef struct RtSpawn {
    uint64_t id;
    char *type;
    KlyVec3 pos;
    KlyQuat rot;
} RtSpawn;

typedef struct RtBlob {
    char *text;               /* zone file (or override); NULL if none */
    size_t text_len;
    bool generated;           /* spawns and tiles below come from a generator */
    KlyVec(RtSpawn) spawns;
    KlyTileGrid *gen_tiles;
    RtBatch *batch;           /* cooked static geometry (with a renderer) */
    KlyTerrainZoneBlob terrain; /* the zone's column tiles */
} RtBlob;

/* ---- physics content (runtime_physics.c) ---- */

typedef KlyModelPoints RtVec3Vec; /* kly_cooked_model_triangles' */
typedef KlyModelIndices RtU32Vec;

/* Static collider of up to 8 x 8 tile columns of one zone. */
typedef struct RtTileChunk {
    KlyZoneKey zone;
    RtWorld *rw;
    KlyIVec3 anchor;          /* the zone's anchor: the mesh's frame */
    KlyCellBox box;           /* world tile coordinates */
    uint64_t hash;            /* tiles the body was built from (0 = none) */
    KlyBodyId body;
    bool dirty;
} RtTileChunk;
typedef KlyVec(RtTileChunk) RtTileChunkVec;

typedef struct RtCharacter {
    uint64_t sort;            /* GUID order (anonymous entities after, by id) */
    KlyEntity e;
    KlyCharacter *ch;
    RtWorld *rw;
    KlyEntity zone;           /* zone the synced position is relative to */
    KlyVec3 synced;           /* transform position written last */
    bool seen;
} RtCharacter;
typedef KlyVec(RtCharacter) RtCharacterVec;

/* ---- record / replay ---- */

typedef struct RtSession RtSession;
typedef struct RtUi RtUi;
/* A script-visible UI event (KlyGameUiEvent with owned strings). */
typedef struct RtUiEvent {
    uint32_t type;
    char *id, *action, *text;
    float value;
} RtUiEvent;
typedef KlyVec(RtUiEvent) RtUiEventVec;

/* ---- digest scratch ---- */

typedef struct RtIdName {
    const char *name;         /* interned */
    uint64_t target;          /* pairs: target GUID */
    KlyId id;
} RtIdName;

typedef struct RtEntGuid {
    uint64_t guid;
    KlyEntity e;
} RtEntGuid;

/* ---- cinematics (runtime_cine.c) ---- */

typedef struct RtSound {
    uint64_t asset;
    KlyAudioClip clip;
    KlyMappedFile file;
    bool mapped;
} RtSound;

typedef struct RtVoice {
    uint64_t key;             /* KlyTimelineAudioCue.key */
    KlyVoice voice;
} RtVoice;

/* ---- the runtime ---- */

/* Something fading in this frame (an HLOD node or a Full zone's level-0
 * cell) and its coverage. */
typedef struct RtFading {
    KlyHlodKey key;
    float alpha;
    uint32_t draw; /* a Full zone's index in s_draw, UINT32_MAX for nodes */
} RtFading;

/* A placed draw of a frame (runtime_movers.c: previous placements). */
typedef struct RtPlaced {
    const RtGpuZone *zone;
    const KlyWorld *world;
    uint64_t slot; /* RtDrawZone.place_slot */
    KlyMat4 placement;
} RtPlaced;
typedef struct RtMovers RtMovers;
typedef struct RtShaders RtShaders;

struct KlyRuntime {
    KlyRuntimeDesc desc;
    char *project_path;
    float dt;
    uint32_t hz;

    KlyJobSystem *jobs, *io;
    KlyEcs *ecs;
    KlyProject *project;
    KlyStreamer *stream;
    KlySave *save;
    KlyAgents *agents;
    KlySettings *settings;
    KlyPhysics *physics;
    KlyAssetDb *assets;
    KlyAudio *audio;
    KlyInputMap *input_map;
    KlyInput *input;
    KlyModuleHost *modules;
    KlyZoneGenRegistry *zonegen;
    RtRender *render;
    struct RtAnim *anim;     /* animation library + Anim.tick (runtime_anim.c) */
    struct RtChar *char_bakes; /* character bakes (runtime_char.c) */
    RtMovers *movers;        /* moving static meshes (runtime_movers.c), made on first draw */
    RtShaders *shaders;      /* background shader-graph compiles (runtime_shaders.c) */
    KlyVec(RtPlaced) placed_prev, placed_cur; /* placed draws of the last and this frame */
    double placed_time;      /* presentation time placed_cur belongs to */
    double present_time;     /* presentation time of the last frame drawn (fades advance by its steps) */
    bool presented;
    uint32_t asset_polls;    /* frame boundaries since the last hot-reload poll */
    KlyPortalSystem *portals;
    KlyShiftSystem *shifts;
    /* where the last tick's shift update's events start in the shift
     * system's undelivered ones (KlyGameApi.shift_event) */
    uint32_t shift_tick_first;
    KlyCameraSystem *cams;    /* virtual cameras and brains, Camera.tick (runtime_cine.c) */
    KlyVec(RtSound) tl_sounds;  /* timeline audio: sounds by asset */
    KlyVec(RtVoice) tl_voices;  /* and the voices playing */
    char *settings_path;
    uint64_t settings_saved;   /* kly_settings_revision last saved (or loaded) */

    RtWorldVec worlds;
    RtTilesetVec tilesets;
    KlyTerrainSectionHook terrain_section; /* "foliage" zone section -> the world's terrain */
    RtView views[KLY_RUNTIME_MAX_VIEWS];
    KlyZoneEventVec events;

    /* zone content */
    KlyMutex override_lock;
    KlyMap overrides;         /* zone key -> char * (owned) */
    RtKeyVec instantiated;    /* sorted */
    KlyMap render_zones;      /* zone key -> RtGpuZone * */
    RtImplicitVec implicit;

    /* HLOD bakes: node id -> RtHlodMesh * (guarded by hlod_lock) */
    KlyMutex hlod_lock;
    KlyMap hlod_hidden;       /* zone key -> sorted GUIDs of static meshes hidden when it unloaded (under hlod_lock) */
    KlyVec(uint64_t) hlod_hidden_dirty; /* zones whose set changed: HLODs stale at the next tick */
    KlyQuery *q_hidden_static;
    KlyMap hlod_baked;
    KlyMap hlod_handles;      /* node id -> loaded handle (RtHlodHandle *) */
    uint32_t hlod_bakes;
    uint32_t zones_cooked;    /* atomic-free: incremented on the main thread at instantiate */

    /* ticking */
    uint64_t tick;
    double accumulator;
    bool tick_while_lost;     /* kly_runtime_set_tick_while_lost */

    /* queries */
    KlyQuery *q_dynamic, *q_agents, *q_needs_world, *q_camera;
    KlyQuery *q_env; /* KlyEnvironment (runtime_frame.c) */
    KlyQuery *q_lights; /* KlyLight (runtime_frame.c) */
    KlyQuery *q_probes; /* KlyLightProbe (runtime_frame.c) */
    uint64_t sky_uses;    /* sky model lookups (sky_cache ages) */
    uint32_t world_polls; /* frames since the .kworld environments were checked (hot reload) */
    KlyMap render_targets; /* texture ids kly_runtime_render_to_texture has written */
    double hlod_sse_base; /* the stream's HLOD error threshold before render.hlod.distance */

    /* physics content */
    KlyMap phys_models;       /* model GUID -> RtModel * (mapped cooked file) */
    KlyMap asset_shapes;      /* hash(GUID, cook key, type) -> KlyShape * */
    bool warned_no_assets;    /* rt_resolve_collider said once that asset colliders need the asset database */
    RtTileChunkVec tile_chunks; /* in creation order */
    bool tiles_dirty;
    uint64_t tile_builds;
    uint64_t tile_spawns;
    uint32_t phys_restored, phys_unrestored; /* the last load's physics restore */
    /* A load in progress (kly_runtime_load*): worlds restoring a saved
     * state stay through its settle, resident or not yet. */
    bool loading;
    /* The saved portal stream input (zones resident through portals): the
     * load's settle requests exactly these (portal records are only
     * rebuilt by the next portal step). */
    bool load_portals;
    RtKeyVec load_portal_zones;
    KlyVec(KlyPortalGhostRecord) load_ghosts; /* made again in rt_physics_after_load */
    RtCharacterVec chars;     /* sorted by `sort` */
    KlyQuery *q_chars;
    KlyQuery *q_water, *q_buoyancy; /* runtime_water.c */
    KlyWaterView s_water;     /* the frame's water (runtime_water.c rt_water_frame) */
    KlyVec(KlyWaterBodyView) s_water_bodies;

    /* game UI (NULL without desc.ui) */
    RtUi *ui;
    /* the UI as scripts see it (runtime_ui.c): events from the frames since
     * the last tick, those delivered to the current tick, and the values
     * ui_get reads (hash of id and prop -> float bits) */
    RtUiEventVec ui_pending, ui_tick;
    KlyMap ui_values;

    /* game modules */
    KlyGameApi game_api;      /* ctx->host_user of every module */
    KlyVec(KlyHotReload *) hot_reloads;
    uint32_t modules_missing;  /* a cooked build's listed modules that weren't there */
    struct RtScripts *scripts; /* component scripts (runtime_scripts.c), NULL until one registers */

    /* record / replay */
    RtSession *session;

    /* sounds from game code (runtime_sound.c) and save slots (runtime_slots.c) */
    struct RtSounds *sounds;
    struct RtSlots *slots;

    /* scratch (reused every tick) */
    KlyVec(KlyEntity) s_ents;
    KlyVec(KlyVec3) s_pos;
    KlyVec(KlyEntity) s_old_zone;
    KlyVec(KlyEntity) s_assign;
    KlyVec(RtEntGuid) s_guid;
    KlyVec(RtIdName) s_ids;
    KlyVec(uint64_t) s_anon;
    RtKeyVec s_keys;
    KlyVec(KlyTier) s_tiers;
    RtDrawZoneVec s_draw;
    KlyVec(RtEnvironment) s_envs;
    KlyVec(RtLight) s_lights;
    KlyVec(RtProbe) s_probes;
    /* sky models of the environments seen lately (kly_sky_model runs only
     * when a world's sky settings change) */
    KlyVec(RtSkyCache) sky_cache;
    KlyVec(KlyHlodKey) s_hlod;
    /* HLOD cross-fades (runtime_frame.c): nodes drawn last frame, so a
     * replaced node keeps fading out while its replacement fades in */
    KlyVec(KlyHlodKey) hlod_drawn, s_hlod_now;
    KlyVec(RtFading) s_fading;
    RtImplicitVec s_new_implicit;
    RtCharacterVec s_new_chars;
    RtVec3Vec s_tri_v;
    RtU32Vec s_tri_i;
    uint32_t hlod_gpu_bakes;            /* rt_hlod_gpu_bakes replacements */
    KlyVec(RtHlodMesh *) hlod_retired;  /* replaced bakes, kept until destroy (loads may read them) */

    /* physics layers (project.kproj's physics-layers), read on first use */
    KlyPhysicsLayers layers;
    bool layers_read;
    /* input rebinding (runtime_rebind.c) */
    struct RtRebind *rebind;
};

/* runtime.c */
RtWorld *rt_world(const KlyRuntime *rt, const KlyWorld *w);
/* Hot reload: re-reads the environment node of every .kworld that changed
 * on disk (runtime_frame.c). */
void rt_poll_world_environments(KlyRuntime *rt);
/* The water entries of the game API (runtime_water.c). */
void rt_water_api_init(KlyGameApi *g);
/* The frame's water and wind seen from a camera (presentation). */
void rt_water_frame(KlyRuntime *rt, KlyWorld *w, KlyDVec3 camera, float far_m, RtFrame *f);
RtWorld *rt_world_of_entity(const KlyRuntime *rt, KlyEntity world_entity);
/* World and zone ref of a zone entity (real or implicit). */
bool rt_zone_of_entity(const KlyRuntime *rt, KlyEntity zone_entity, RtWorld **rw, KlyZoneRef *ref);

/* ---- animation (runtime_anim.c) ---- */
typedef struct RtAnim RtAnim;
RtAnim *rt_anim_create(KlyRuntime *rt);
/* Imports the project's animated cooked models. */
void rt_anim_load_assets(KlyRuntime *rt, RtAnim *a);
/* Loads assets/ .kanim, .kgraph and .ktimeline files (with or without the
 * asset database). */
void rt_anim_load_files(KlyRuntime *rt, RtAnim *a);
void rt_anim_destroy(KlyRuntime *rt, RtAnim *a);
/* Activation targets for zone cooks (any thread): a GUID an activation
 * track binds (or one hidden while merged, see runtime_anim.c), and
 * whether `timeline`'s activation tracks bind `role` (NULL / "": the
 * director's own entity). rt_anim_index_activation rebuilds them from the
 * timeline library. */
void rt_anim_index_activation(RtAnim *a);
bool rt_anim_activation_guid(const KlyRuntime *rt, uint64_t guid);
bool rt_anim_activation_role(const KlyRuntime *rt, uint64_t timeline, const char *role);
/* Hot reload: a recooked animated model is re-imported, an animation graph
 * reloaded (from its cooked binary form). */
void rt_anim_asset_cooked(KlyRuntime *rt, uint64_t ref);
/* Presentation: interpolated poses -> skinning instances, appended as draw
 * zones; f (the frame being built: its camera) picks levels of detail. */
void rt_anim_draw_zones(KlyRuntime *rt, const RtFrame *f, RtDrawZoneVec *out);
void rt_anim_render_stats(const KlyRuntime *rt, KlyRuntimeRenderStats *out);
/* Materials of a library mesh instead of its cooked model's (count 0
 * removes them); instances using the mesh are recreated. */
void rt_anim_set_materials(KlyRuntime *rt, uint64_t mesh_id, const KlyMaterialDesc *mats, uint32_t count,
                           const uint64_t *textures, uint32_t texture_count);
/* Shader-graph materials (.kmat GUIDs, 0 = none) per material of a mesh
 * whose materials were set with rt_anim_set_materials (character slots);
 * instances using the mesh are recreated when they change. */
void rt_anim_set_material_slots(KlyRuntime *rt, uint64_t mesh_id, const uint64_t *kmats, uint32_t count);
/* Levels of detail for a mesh whose materials were set with
 * rt_anim_set_materials: the materials in hide[l] (bit m) aren't drawn at
 * level l, level 1 while `size` metres at the instance's middle cover less
 * than screen1 of the view's height and level 2 under screen2 (a
 * character's hair: the head); level 0 elsewhere. hide NULL: none. */
void rt_anim_set_material_lod(KlyRuntime *rt, uint64_t mesh_id, const uint64_t hide[3], float size, float screen1, float screen2);
/* Rebuilds the shader-graph materials of the skinned instances (hot reload). */
void rt_anim_refresh_materials(KlyRuntime *rt);

/* ---- moving static meshes (runtime_movers.c) ---- */
/* Draws KlyDynamic entities with a KlyStaticMesh (and their portal ghosts). */
void rt_movers_draw_zones(KlyRuntime *rt, RtDrawZoneVec *out);
void rt_movers_refresh_materials(KlyRuntime *rt);
void rt_movers_render_stats(const KlyRuntime *rt, KlyRuntimeRenderStats *out);
/* Whether an entity is drawn as a moving static mesh (KlyDynamic, or a
 * rigid body that isn't static); zone batches leave such entities out. */
bool rt_entity_moves(const KlyRuntime *rt, KlyEntity e);
void rt_movers_destroy(KlyRuntime *rt);
/* Gives placed draws last frame's placement of the same zone (time: the
 * frame's presentation time). */
void rt_placements_prev(KlyRuntime *rt, RtDrawZone *zones, uint32_t count, double time);
void rt_placements_free(KlyRuntime *rt);

/* ---- background shader compiles (runtime_shaders.c) ---- */
/* Frame boundary: collects finished compiles (recooks) and starts new ones. */
void rt_shaders_poll(KlyRuntime *rt);
/* The world terrain's static vertex offsets from the cooked layer
 * materials (once, before zones load; runtime_shaders.c). */
void rt_terrain_offsets_setup(KlyRuntime *rt, RtWorld *rw);
/* Static meshes hidden in unloaded zones, left out of their HLODs
 * (runtime_loader.c): the save chunk, the tick's staleness, teardown. */
void rt_hlod_hidden_init(KlyRuntime *rt);
void rt_hlod_hidden_apply(KlyRuntime *rt);
void rt_hlod_hidden_free(KlyRuntime *rt);
uint32_t rt_hlod_hidden_count(const KlyRuntime *rt); /* hold hlod_lock */
/* Hot reload: recooked layer materials' offsets (rt_terrain_offsets_reload,
 * frame boundary) apply at the start of the next tick (_apply). */
void rt_terrain_offsets_reload(KlyRuntime *rt);
void rt_terrain_offsets_apply(KlyRuntime *rt);
uint32_t rt_shaders_compiling(const KlyRuntime *rt);
void rt_shaders_destroy(KlyRuntime *rt);

/* ---- characters (runtime_char.c) ---- */
typedef struct RtChar RtChar;
RtChar *rt_char_create(KlyRuntime *rt);
void rt_char_destroy(KlyRuntime *rt, RtChar *c);
/* Tick start: waits for the bakes requested last tick and applies them. */
void rt_char_apply(KlyRuntime *rt);
/* After the ECS phases (animation has posed every rig): leg contact and
 * the hair strands of each character (kly_char_secondary_step). */
void rt_char_secondary(KlyRuntime *rt);
/* Tick end: characters that changed start baking. */
void rt_char_schedule(KlyRuntime *rt);
/* Writes the base files into the project's cooked folder. */
bool rt_char_cook_base(KlyRuntime *rt);
/* A character asset was re-cooked (hot reload). */
void rt_char_asset_cooked(KlyRuntime *rt, uint64_t guid);
/* After a load, like a loading screen: every character bakes and is
 * applied now, so the next tick starts with the saved hair state on it. */
void rt_char_after_load(KlyRuntime *rt);
void rt_physics_ensure(KlyRuntime *rt, RtWorld *rw, KlyIVec3 origin_hint);
/* Loading a world's saved physics state: the world is made again with the
 * saved origin and starts restoring (bodies come back in
 * rt_physics_after_load). False (a cold world) if the state doesn't load. */
bool rt_physics_rebuild(KlyRuntime *rt, RtWorld *rw, KlyIVec3 origin, const void *state, size_t size);
/* After a load (and its settle), or a rolled-back one: worlds restoring a
 * saved state get their content's bodies and characters and finish. */
void rt_physics_after_load(KlyRuntime *rt);
void rt_physics_register_zone(KlyRuntime *rt, RtWorld *rw, KlyEntity zone_entity, KlyIVec3 anchor);
void rt_assign_worlds(KlyRuntime *rt);
void rt_apply_residency(KlyRuntime *rt);
/* Streams in lockstep until settled (after at least min_rounds rounds)
 * without touching the views (saves and loads: the focus, velocity and
 * active zones stay what they were). */
bool rt_settle_streaming(KlyRuntime *rt, uint32_t min_rounds);
const RtTileset *rt_tileset_find(const KlyRuntime *rt, const char *name);
/* Tiles per world cell (kly_tileset_tiles_per_cell with the world's cell size). */
bool rt_tiles_per_cell(const KlyWorld *w, const KlyTileset *ts, int32_t out[3], KlyTilesetError *err);

/* runtime_loader.c */
void rt_loader_init(KlyRuntime *rt, KlyStreamLoader *out);
void rt_tiles_register_section(KlyRuntime *rt);
void rt_blob_free(RtBlob *b);
RtGpuZone *rt_hlod_gpu(KlyRuntime *rt, KlyHlodKey node);
/* Rebuilds the shader-graph materials of every uploaded HLOD node (hot reload). */
void rt_hlod_refresh_materials(KlyRuntime *rt);
/* [main thread, each tick] Bakes the shader-graph triangles of baked HLOD
 * nodes on the GPU (runtime_loader.c), so parents bake from final atlases. */
void rt_hlod_gpu_bakes(KlyRuntime *rt);
/* Digest of the baked nodes (ids sorted) and how many wait for the GPU;
 * the caller holds hlod_lock. */
uint64_t rt_hlod_digest(const KlyRuntime *rt, uint32_t *pending);
/* Static mesh instances in a zone's text and tiles (pure; any thread). */
void rt_zone_static_instances(const KlyRuntime *rt, KlyWorld *w, KlyIVec3 anchor, const char *text, size_t len,
                              const KlyTileGrid *extra_tiles, RtInstanceVec *out);
/* Pending settings (options screen, next-frame queue, display settings):
 * the frame boundary and captures (runtime.c). */
void rt_apply_pending_settings(KlyRuntime *rt);
void rt_implicit_load(KlyRuntime *rt, RtWorld *rw, KlyZoneRef ref);
void rt_implicit_unload(KlyRuntime *rt, uint32_t index);
uint32_t rt_despawn_members(KlyRuntime *rt, KlyEntity zone_entity);

/* runtime_cine.c */
void rt_cine_create(KlyRuntime *rt);
void rt_cine_destroy(KlyRuntime *rt);
void rt_cine_crossed(KlyRuntime *rt, const KlyPortalCrossing *c);
/* Rigid transform from `from`'s zone frame into `to`'s (KlyCameraEnv.frame_xf; user = the runtime). */
bool rt_cine_frame_xf(void *user, KlyEntity from, KlyEntity to, KlyPortalXf *out);
/* The mixer's clip of an audio asset, mapped and made on first use and
 * kept until the runtime goes (presentation; 0 when it can't be). */
KlyAudioClip rt_cine_clip(KlyRuntime *rt, uint64_t asset);
/* After a tick: plays / stops that tick's timeline audio cues (presentation). */
void rt_cine_audio(KlyRuntime *rt);
/* Frame boundary: the sounds of the shift cues raised from event `first`
 * on (kly_shift_events). */
void rt_shift_audio(KlyRuntime *rt, uint32_t first);

/* runtime_frame.c: a view's camera; with `present`, a camera brain's output
 * is interpolated between ticks (rendering), else it is this tick's
 * (simulation: portal streaming). */
bool rt_view_camera(const KlyRuntime *rt, uint32_t view, uint32_t width, uint32_t height, bool present,
                    KlyRuntimeFrameView *out);

/* runtime_physics.c */
void rt_physics_content_init(KlyRuntime *rt);
void rt_physics_content_fini(KlyRuntime *rt);
KlyShape *rt_resolve_collider(void *user, const KlyCollider *c, uint32_t motion);
void rt_tiles_zone_loaded(KlyRuntime *rt, RtWorld *rw, KlyZoneKey zone);
void rt_tiles_zone_unloaded(KlyRuntime *rt, KlyZoneKey zone);
void rt_tiles_update(KlyRuntime *rt);
void rt_characters_release_world(KlyRuntime *rt, RtWorld *rw);
void rt_physics_restore_content(KlyRuntime *rt, RtWorld *rw);
void rt_characters_restored(KlyRuntime *rt, RtWorld *rw);
/* The character controller of entity e (NULL: none). */
KlyCharacter *rt_character_of(const KlyRuntime *rt, KlyEntity e);
/* The project's physics layers (read once). */
const KlyPhysicsLayers *rt_physics_layers(KlyRuntime *rt);

/* runtime_rebind.c: the player's bindings */
void rt_rebind_init(KlyRuntime *rt);
void rt_rebind_free(KlyRuntime *rt);
void rt_rebind_save(KlyRuntime *rt);
bool rt_rebind_event(KlyRuntime *rt, const KlyEvent *ev);
void rt_rebind_tick_event(KlyRuntime *rt, const char *action, float slot, const char *how, const char *text);
void rt_rebind_api_init(KlyGameApi *g);
/* The map's actions and bindings as KDL (a recording's start), and
 * applying such text's bindings to the map (actions matched by name). */
char *rt_rebind_text(const KlyRuntime *rt);
bool rt_rebind_apply_text(KlyRuntime *rt, const char *text);

/* runtime_modules.c */
void rt_game_api_init(KlyRuntime *rt);
void rt_modules_fini(KlyRuntime *rt);
/* runtime_scripts.c */
void rt_scripts_api_init(KlyGameApi *g);
void rt_scripts_shutdown(KlyRuntime *rt); /* no more callbacks (the runtime is going away) */
void rt_scripts_destroy(KlyRuntime *rt);  /* after the module host */
/* A prefab asset cooked again: the next spawn reads the new one. */
void rt_scripts_prefab_cooked(KlyRuntime *rt, uint64_t guid);

/* runtime_ui.c */
RtUi *rt_ui_create(KlyRuntime *rt, const KlyRuntimeFont *fonts, uint32_t font_count);
void rt_ui_destroy(RtUi *ui);
bool rt_ui_event(RtUi *ui, const KlyEvent *ev);   /* true: consumed by the UI */
void rt_ui_apply_settings(RtUi *ui);
void rt_ui_event_free(RtUiEvent *e);
/* Tick start: the frames' UI events (or, replaying, the recorded ones)
 * become this tick's; recorded when recording. */
void rt_ui_tick_begin(KlyRuntime *rt);
void rt_ui_script_free(KlyRuntime *rt);
void rt_ui_api_init(KlyGameApi *api);
/* A character described as KDL (the creator's result) onto the entity with
 * that GUID. */
bool rt_char_apply_text(KlyRuntime *rt, uint64_t guid, const char *text);
/* A preview event of the open creator (KLY_GAME_UI_CHARACTER_PREVIEW) onto
 * the entity with that GUID, at a tick's start. */
void rt_char_preview(KlyRuntime *rt, uint64_t guid, const char *action, float value, const char *text);
/* The parts and wear library when the character base is already in (no
 * load started or waited for), else NULL. */
const KlyCharLibrary *rt_char_library_loaded(KlyRuntime *rt);
/* View `view`'s camera while the in-game creator aims it: the entity it
 * previews (the camera is zone-local in its zone), the camera's place,
 * rotation and field of view. False when it doesn't. */
bool rt_ui_creator_camera(const KlyRuntime *rt, uint32_t view, KlyEntity *e, KlyVec3 *pos, KlyQuat *rot, float *fov_deg);
/* Sessions (runtime_replay.c): records a tick's UI event / moves the
 * events recorded for this tick into out. */
void rt_session_record_ui(KlyRuntime *rt, const RtUiEvent *e);
bool rt_session_replaying(const KlyRuntime *rt);
void rt_session_take_ui(KlyRuntime *rt, RtUiEventVec *out);
/* Registers interface.language when the project has string tables. */
void rt_ui_register_language(KlyRuntime *rt);
/* RtFrame.ui: the last UI update's draw list as GPU draw data. */
bool rt_ui_draw(void *user, KlyUiRenderer *u, KlyUiDraw *out);

/* runtime_save.c */
void rt_save_init(KlyRuntime *rt);

/* runtime_hash.c */
void rt_digest_compute(KlyRuntime *rt, uint32_t flags, KlyStateDigest *out);

/* runtime_replay.c */
void rt_session_tick(KlyRuntime *rt);   /* after a tick: record / verify */
void rt_session_free(KlyRuntime *rt);
void rt_session_mark_settle(KlyRuntime *rt); /* a save settled streaming after this tick */
/* The character base became visible to the simulation at this tick (the
 * stand-ins' switch to real bakes): recorded once per recording. */
void rt_session_mark_char_base(KlyRuntime *rt);
bool rt_session_recording(const KlyRuntime *rt);
/* Replaying a session that records when the character base became
 * visible: true, with that tick in *tick (UINT64_MAX: never). */
bool rt_session_char_base_tick(const KlyRuntime *rt, uint64_t *tick);
/* Session clock: the ticks run since recording or replaying began
 * (rt->tick may go back: a load), advanced where rt->tick is. Session
 * events are stamped with it. */
void rt_session_advance(KlyRuntime *rt);
/* Save slot file input (runtime_slots.c): what a request read or returned
 * (op: KlySaveOp, or 4 for a list of slots read), noted while recording;
 * replaying, the next such note, if it is for this tick, op and slot
 * (data and strings stay the session's). */
typedef struct RtIoEvent {
    uint32_t op;
    const char *slot, *error;
    bool ok;
    const uint8_t *data;
    size_t size;
} RtIoEvent;
void rt_session_record_io(KlyRuntime *rt, uint32_t op, const char *slot, bool ok, const char *error, const void *data,
                          size_t size);
bool rt_session_take_io(KlyRuntime *rt, uint32_t op, const char *slot, RtIoEvent *out);

/* ---- sounds from game code (runtime_sound.c) ---- */
typedef struct RtSounds RtSounds;
void rt_sound_init(KlyRuntime *rt);           /* after the save exists */
void rt_sound_fini(KlyRuntime *rt);
void rt_sound_tick_begin(KlyRuntime *rt);     /* the last tick's events go */
void rt_sound_tick_end(KlyRuntime *rt);       /* emitters; loops whose entity went */
void rt_sound_after_load(KlyRuntime *rt);
void rt_sound_present(KlyRuntime *rt);        /* after a tick: the mixer (presentation) */
/* The "#sound" digest cell, false while the state is the default one. */
bool rt_sound_digest(const KlyRuntime *rt, uint64_t *hash);
void rt_sound_api_init(KlyGameApi *g);       /* the game API's sound entries */

/* ---- save slots (runtime_slots.c) ---- */
typedef struct RtSlots RtSlots;
void rt_slots_init(KlyRuntime *rt);
void rt_slots_fini(KlyRuntime *rt);
void rt_slots_tick_end(KlyRuntime *rt);       /* after rt->tick moved on, before the session's digest */
void rt_slots_note_load(KlyRuntime *rt, bool ok, const char *error);
void rt_slots_api_init(KlyGameApi *g);       /* the game API's save slot entries */

/* The project's cooked files: <project>/.klyto/cooked, or a cooked build's
 * <data>/cooked (kly/gamebuild.h). Appended to out. */
void rt_cooked_dir(const KlyRuntime *rt, KlyStrBuf *out);

static inline int rt_key_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

#endif
