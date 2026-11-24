/* Klytotech runtime — internal structures shared by the runtime_*.c files
 * (except runtime_render.c, which sees only runtime_render.h). */
#ifndef KLY_RUNTIME_INTERNAL_H
#define KLY_RUNTIME_INTERNAL_H

#include "kly/fs.h"
#include "kly/log.h"
#include "kly/runtime.h"
#include "kly/serial.h"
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

typedef KlyVec(KlyZoneKey) RtKeyVec;

/* ---- tilesets ---- */

typedef struct RtTileset {
    char *name;
    KlyTileset ts;
    uint64_t *mesh_models;    /* per tile: model GUID of its mesh (0 = none) */
} RtTileset;
typedef KlyVec(RtTileset *) RtTilesetVec;

/* ---- worlds ---- */

typedef struct RtZoneOffset {
    KlyEntity zone;           /* zone entity */
    KlyIVec3 anchor;
} RtZoneOffset;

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
} RtBlob;

/* ---- record / replay ---- */

typedef struct RtSession RtSession;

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

/* ---- the runtime ---- */

/* Something fading in this frame (an HLOD node or a Full zone's level-0
 * cell) and its coverage. */
typedef struct RtFading {
    KlyHlodKey key;
    float alpha;
    uint32_t draw; /* a Full zone's index in s_draw, UINT32_MAX for nodes */
} RtFading;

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
    KlyPortalSystem *portals;
    KlyShiftSystem *shifts;
    char *settings_path;

    RtWorldVec worlds;
    RtTilesetVec tilesets;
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
    KlyMap hlod_baked;
    KlyMap hlod_handles;      /* node id -> loaded handle (RtHlodHandle *) */
    uint32_t hlod_bakes;
    uint32_t zones_cooked;    /* atomic-free: incremented on the main thread at instantiate */

    /* ticking */
    uint64_t tick;
    double accumulator;

    /* queries */
    KlyQuery *q_dynamic, *q_agents, *q_needs_world, *q_camera;

    /* record / replay */
    RtSession *session;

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
    KlyVec(RtDrawZone) s_draw;
    KlyVec(KlyHlodKey) s_hlod;
    /* HLOD cross-fades (runtime_frame.c): nodes drawn last frame, so a
     * replaced node keeps fading out while its replacement fades in */
    KlyVec(KlyHlodKey) hlod_drawn, s_hlod_now;
    KlyVec(RtFading) s_fading;
    RtImplicitVec s_new_implicit;
    KlyVec(RtHlodMesh *) hlod_retired;  /* replaced bakes, kept until destroy (loads may read them) */
};

/* runtime.c */
RtWorld *rt_world(const KlyRuntime *rt, const KlyWorld *w);
RtWorld *rt_world_of_entity(const KlyRuntime *rt, KlyEntity world_entity);
/* World and zone ref of a zone entity (real or implicit). */
bool rt_zone_of_entity(const KlyRuntime *rt, KlyEntity zone_entity, RtWorld **rw, KlyZoneRef *ref);
void rt_physics_ensure(KlyRuntime *rt, RtWorld *rw, KlyIVec3 origin_hint);
void rt_physics_register_zone(KlyRuntime *rt, RtWorld *rw, KlyEntity zone_entity, KlyIVec3 anchor);
void rt_assign_worlds(KlyRuntime *rt);
void rt_apply_residency(KlyRuntime *rt);
const RtTileset *rt_tileset_find(const KlyRuntime *rt, const char *name);

/* runtime_loader.c */
void rt_loader_init(KlyRuntime *rt, KlyStreamLoader *out);
void rt_tiles_register_section(KlyRuntime *rt);
void rt_blob_free(RtBlob *b);
RtGpuZone *rt_hlod_gpu(KlyRuntime *rt, KlyHlodKey node);
/* Static mesh instances in a zone's text and tiles (pure; any thread). */
void rt_zone_static_instances(const KlyRuntime *rt, KlyWorld *w, KlyIVec3 anchor, const char *text, size_t len,
                              const KlyTileGrid *extra_tiles, RtInstanceVec *out);
void rt_implicit_load(KlyRuntime *rt, RtWorld *rw, KlyZoneRef ref);
void rt_implicit_unload(KlyRuntime *rt, uint32_t index);
uint32_t rt_despawn_members(KlyRuntime *rt, KlyEntity zone_entity);

/* runtime_save.c */
void rt_save_init(KlyRuntime *rt);

/* runtime_hash.c */
void rt_digest_compute(KlyRuntime *rt, uint32_t flags, KlyStateDigest *out);

/* runtime_replay.c */
void rt_session_tick(KlyRuntime *rt);   /* after a tick: record / verify */
void rt_session_free(KlyRuntime *rt);


static inline int rt_key_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

#endif
