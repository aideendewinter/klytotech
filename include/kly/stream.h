/* Klytotech — zone streaming and HLOD residency.
 *
 * The streamer keeps the active zone of every world view and its Full
 * neighbours instantiated, prefetches zone files for hints and predicted
 * destinations, and draws everything else in view from a sparse hierarchy
 * of baked LODs (HLODs). Key rules:
 *
 * - Desired residency is a pure function of simulation state: world views
 *   (active zone, focus, velocity, camera), the neighbour graph, script
 *   hints, portal inputs, world pairs and the configuration. Never of wall
 *   clock or of I/O timing.
 * - Gameplay never waits on I/O. Loader work runs on a dedicated job system;
 *   completions are queued thread-safely and applied only inside
 *   kly_stream_tick, sorted by (kind, zone key / HLOD key), never in the
 *   order they finished. Instantiation and uninstantiation happen only
 *   there, on the calling thread.
 * - Full residency depends on content, not adjacency: zones without content
 *   (empty cells, implicit zones) need no I/O, so making them active is free.
 * - A zone only swaps from LOD to Full once its full data is resident; with
 *   presentation enabled, fades keep the coarse LOD until the replacement has
 *   rendered one frame (kly_stream_present).
 * - Scheduling order: active zones, Full neighbours, zones near visible
 *   portals, hints by deadline, velocity prediction (and paired-world
 *   mirrors), LOD refinement. Per-tier byte budgets; past a budget the zones
 *   furthest from the focus in graph distance (BFS hops from the active
 *   zones; ties by distance, then key) are dropped first.
 *
 * HLOD node (L, block) covers 2^L x 2^L x 2^L cells, block = anchor >> L
 * (floor division, so negative cells work). Level 0 is one zone. Nodes exist
 * only where a zone with content lies inside; level selection is a top-down
 * cut by projected screen-space error, refining any node that contains a
 * Full zone. */
#ifndef KLY_STREAM_H
#define KLY_STREAM_H

#include "base.h"
#include "job.h"
#include "math.h"
#include "serial.h"
#include "world.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyStreamer KlyStreamer;

typedef enum KlyTier {
    KLY_TIER_UNLOADED,
    KLY_TIER_PREFETCH,        /* zone file in memory, not instantiated */
    KLY_TIER_LOD,             /* drawn from HLOD only */
    KLY_TIER_FULL,            /* instantiated: entities, physics, meshes */
    KLY_TIER_ACTIVE,          /* the focus zone of a world view */
    KLY_TIER_COUNT,
} KlyTier;

/* ---- HLOD nodes ---- */

typedef struct KlyHlodKey {
    KlyWorld *world;
    uint8_t level;
    KlyIVec3 block;
} KlyHlodKey;

/* Floor division by 2^level, correct for negative values. */
static inline int32_t kly_hlod_shift(int32_t v, uint32_t level) {
    return v >= 0 ? (v >> level) : ~((~v) >> level);
}
KlyHlodKey kly_hlod_key(KlyWorld *w, KlyIVec3 cell, uint32_t level);
KlyHlodKey kly_hlod_parent(KlyHlodKey k);
/* Stable 64-bit id of a node (also the bake seed's input). */
uint64_t kly_hlod_id(KlyHlodKey k);
/* World-space bounds of the node's block (double precision). */
void kly_hlod_bounds(KlyHlodKey k, KlyDVec3 *min, KlyDVec3 *max);
/* Projected screen-space error in pixels of an error of error_m metres at
 * the node's nearest point. */
double kly_hlod_screen_error(KlyHlodKey k, double error_m, KlyDVec3 camera, float fov_y_rad,
                             float screen_height_px);

/* ---- loader interface ---- */

typedef struct KlyZoneBlob {
    void *data;
    size_t size;              /* counted against the Prefetch / Full budgets */
} KlyZoneBlob;

/* Callbacks marked [job] run on the streamer's job system (any thread); all
 * others run inside kly_stream_tick / kly_stream_destroy on the caller's
 * thread. Every callback except has_content and read_zone is optional. */
typedef struct KlyStreamLoader {
    void *user;
    /* Does the zone have anything to load (a file or a generator)? Cached
     * per zone until kly_stream_zone_changed. Default: real zones do. */
    bool (*has_content)(void *user, const KlyZoneRef *zone);
    /* [job] Reads the zone file into memory. */
    bool (*read_zone)(void *user, const KlyZoneRef *zone, KlyZoneBlob *out);
    /* [job] The Generate stage for generated zones (kly_world_zone_generator):
     * turns the read blob (seed, deltas) into full content, in place. */
    bool (*generate)(void *user, const KlyZoneRef *zone, KlyZoneBlob *blob);
    bool (*instantiate)(void *user, const KlyZoneRef *zone, const KlyZoneBlob *blob);
    void (*uninstantiate)(void *user, const KlyZoneRef *zone);
    void (*free_blob)(void *user, const KlyZoneRef *zone, KlyZoneBlob *blob);
    /* [job] Loads a baked HLOD node; *out_size counts against the LOD budget. */
    bool (*load_hlod)(void *user, KlyHlodKey node, void **out_handle, size_t *out_size);
    void (*unload_hlod)(void *user, KlyHlodKey node, void *handle);
    /* Geometric error of a node in metres (baked content-dependent value,
     * so a cliff keeps detail longer than a pebble field). Default:
     * hlod_error_m * 2^level. Must be a pure function of the node. */
    double (*hlod_error)(void *user, KlyHlodKey node);
    /* [job] Bakes a stale node (simplification is the render module's job).
     * seed = kly_hash_combine(world seed, kly_hlod_id(node)). */
    bool (*bake_hlod)(void *user, KlyHlodKey node, uint64_t seed);
} KlyStreamLoader;

/* ---- configuration ---- */

typedef struct KlyStreamDesc {
    KlyProject *project;
    KlyJobSystem *jobs;       /* dedicated streaming job system; NULL = run loads inline
                                 at submission (completions still apply next tick) */
    KlyStreamLoader loader;
    uint32_t max_inflight;    /* concurrent loader requests; 0 = 4 */
    float prediction_s;       /* velocity look-ahead; 0 = 2 s, < 0 = off */
    float prediction_step_s;  /* sampling step along the prediction; 0 = 0.25 s */
    float view_distance_m;    /* zones within this of the focus show as LOD; 0 = 2048 m */
    double hlod_error_m;      /* level-0 geometric error; 0 = 1 m */
    float sse_threshold_px;   /* max screen-space error before refining; 0 = 2 px */
    float fade_s;             /* cross-fade; 0 = 0.25 s, < 0 = instant */
    /* Enables fade bookkeeping driven by kly_stream_present. Without it
     * transitions complete at the tick that makes them. */
    bool presentation;
    /* Byte budgets per tier (0 = unlimited). Active zones are never dropped. */
    size_t budget_full, budget_prefetch, budget_lod;
} KlyStreamDesc;

KlyStreamer *kly_stream_create(const KlyStreamDesc *desc);
/* Waits for outstanding jobs, then releases everything through the loader. */
void kly_stream_destroy(KlyStreamer *s);
/* The configuration in use, defaults filled in (the loader as given). */
const KlyStreamDesc *kly_stream_desc(const KlyStreamer *s);

/* ---- simulation inputs ---- */

typedef struct KlyStreamView {
    KlyZoneRef active;        /* from the view's KlyZoneTracker */
    KlyGlobalPos focus;
    KlyVec3 velocity;         /* m/s, for prediction */
    bool has_camera;          /* else the camera is at the focus */
    KlyGlobalPos camera;
    float fov_y_rad;          /* 0 = 60 degrees */
    float screen_height_px;   /* 0 = 1080 */
} KlyStreamView;

/* Views are indexed (one per player); a view stays until cleared. */
void kly_stream_set_view(KlyStreamer *s, uint32_t index, const KlyStreamView *view);
void kly_stream_clear_view(KlyStreamer *s, uint32_t index);

/* Destination zones of portals near the focus or visible above the size
 * threshold (fed by the portal module each tick; replaces the last list).
 * They are promoted to Full. */
void kly_stream_set_portal_zones(KlyStreamer *s, const KlyZoneKey *zones, uint32_t count);
/* The last kly_stream_set_portal_zones input. Returns the count; writes up to cap. */
uint32_t kly_stream_portal_zones(const KlyStreamer *s, KlyZoneKey *out, uint32_t cap);
/* Changes KlyStreamDesc.sse_threshold_px (render.hlod.distance); the HLOD
 * cut uses it from the next tick. Presentation only: HLOD nodes carry no
 * entities. <= 0 restores the default (2 px). */
void kly_stream_set_sse_threshold(KlyStreamer *s, float px);

/* ---- hints ---- */

typedef enum KlyHintPriority {
    KLY_HINT_LOW,
    KLY_HINT_NORMAL,
    KLY_HINT_HIGH,
} KlyHintPriority;

typedef struct KlyHintDesc {
    float radius_m;           /* point hints */
    KlyTier tier;             /* 0 = Full; Active is treated as Full */
    float deadline_s;         /* from now (simulation time); 0 = no deadline */
    KlyHintPriority priority; /* breaks ties between equal deadlines */
} KlyHintDesc;

typedef uint32_t KlyStreamHint; /* 0 = invalid */

/* Hints raise priority; they never force synchronous loads. */
KlyStreamHint kly_stream_hint_point(KlyStreamer *s, KlyWorld *w, KlyGlobalPos target, KlyHintDesc desc);
/* A zone in any world, by fully-qualified ID ("w:Outdoors/x+0002..."). */
KlyStreamHint kly_stream_hint_zone(KlyStreamer *s, const char *fqid, KlyHintDesc desc);
KlyStreamHint kly_stream_hint_zone_key(KlyStreamer *s, KlyZoneKey zone, KlyHintDesc desc);
/* A path sampled into points with arrival times (seconds from now). */
KlyStreamHint kly_stream_hint_path(KlyStreamer *s, KlyWorld *w, const KlyGlobalPos *points,
                                   const float *times, uint32_t count, KlyHintDesc desc);
/* Every hinted zone has the data its tier needs (applied at a tick). */
bool kly_stream_hint_ready(const KlyStreamer *s, KlyStreamHint h);
void kly_stream_hint_release(KlyStreamer *s, KlyStreamHint h);
/* Hints are simulation input and saves carry them (the runtime's chunk),
 * ids included, so a handle kept across a load stays valid. A hint whose
 * owner makes it again after a load (a world shift's) is marked unsaved: a
 * load leaves it to its owner. */
void kly_stream_hint_set_saved(KlyStreamer *s, KlyStreamHint h, bool saved);
/* The saved hints (creation order) and the id counter. */
void kly_stream_hints_write(const KlyStreamer *s, KlyBinWriter *w);
/* Replaces the saved hints with those read (unsaved ones stay); false if
 * malformed, changing nothing. s NULL: only checks the payload. */
bool kly_stream_hints_read(KlyStreamer *s, KlyBinReader *r);

/* ---- ticking ---- */

/* One tick boundary at simulation time sim_time_s: applies queued
 * completions in sorted order, recomputes desired residency, instantiates /
 * uninstantiates / evicts, then schedules new requests by priority. */
void kly_stream_tick(KlyStreamer *s, double sim_time_s);
/* Blocks until no request is in flight (tools, tests, loading screens). */
void kly_stream_wait_idle(KlyStreamer *s);

/* A zone's content changed (saved, regenerated): re-query has_content,
 * mark its level-0 HLOD and every parent stale. */
void kly_stream_zone_changed(KlyStreamer *s, KlyWorld *w, KlyZoneKey zone);

/* ---- queries ---- */

typedef struct KlyZoneFade {
    /* What the renderer should draw for the zone, with alpha of the full
     * representation (1 = only full, 0 = only LOD). */
    bool draw_lod;
    bool draw_full;
    float full_alpha;
} KlyZoneFade;

typedef struct KlyZoneStreamState {
    KlyTier desired;          /* tier wanted this tick */
    KlyTier resident;         /* tier the zone's data supports right now */
    bool has_content;
    bool blob_resident;
    bool instantiated;
    bool loading;             /* a request is in flight */
    KlyZoneFade fade;
} KlyZoneStreamState;

KlyZoneStreamState kly_stream_zone_state(const KlyStreamer *s, KlyZoneKey zone);
KlyTier kly_stream_zone_tier(const KlyStreamer *s, KlyZoneKey zone);

/* Zones with a desired tier above Unloaded, sorted by key. Returns the total
 * count; copies up to cap. */
uint32_t kly_stream_desired(const KlyStreamer *s, KlyZoneKey *keys, KlyTier *tiers, uint32_t cap);
/* HLOD nodes selected for drawing this tick, sorted by (world, level, block). */
uint32_t kly_stream_hlod_selected(const KlyStreamer *s, KlyHlodKey *out, uint32_t cap);
bool kly_stream_hlod_resident(const KlyStreamer *s, KlyHlodKey node);
/* Per-node fade-in alpha (presentation); 1 when fully shown. */
float kly_stream_hlod_alpha(const KlyStreamer *s, KlyHlodKey node);

typedef struct KlyStreamStats {
    size_t bytes[KLY_TIER_COUNT];      /* PREFETCH, LOD and FULL used */
    uint32_t inflight;
    uint32_t zone_inflight;   /* of which zone reads and generates */
    uint64_t zone_reads, generates, hlod_loads, instantiations, uninstantiations, evictions, bakes;
    uint32_t desired_zones, resident_zones, hlod_nodes;
} KlyStreamStats;
KlyStreamStats kly_stream_stats(const KlyStreamer *s);

/* Hash of the per-tick residency (desired tiers, resident data, selected
 * and resident HLOD nodes) for determinism tests. */
uint64_t kly_stream_state_hash(const KlyStreamer *s);

/* ---- HLOD staleness and baking ---- */

bool kly_stream_hlod_stale(const KlyStreamer *s, KlyHlodKey node);
uint32_t kly_stream_stale_count(const KlyStreamer *s);
/* Stale nodes in bake order (level, then id); copies up to cap. Bakes run
 * automatically when loader.bake_hlod is set: children before parents, low
 * priority after loads. A baked node that is resident is reloaded. */
uint32_t kly_stream_stale_nodes(const KlyStreamer *s, KlyHlodKey *out, uint32_t cap);

/* ---- presentation ---- */

/* Called by the renderer after it has drawn a frame: marks newly shown
 * content as rendered once, then advances fades by frame_dt_s. Presentation
 * only: it never changes which data is wanted or instantiated. */
void kly_stream_present(KlyStreamer *s, float frame_dt_s);

KLY_EXTERN_C_END

#endif
