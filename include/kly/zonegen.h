/* Klytotech — zone generator registry.
 *
 * A zone generator is a game-module function registered for a world (by its
 * world key) or for a box of world cells. Streaming and the editor look the
 * generator up by cell and call it with a deterministic input: the zone key,
 * a seed (world seed hashed with the zone key), the seam lattice that keeps
 * neighbouring zones consistent, and the parameters node from the world file.
 * The generator writes tiles and entity spawn records into a sink, exactly
 * like authored content. An optional coarse pass produces block silhouettes
 * for far LOD before full generation.
 *
 * Lookup precedence: the smallest matching region wins; equal volumes go to
 * the most recent registration. The registry does not depend on the world or
 * streaming modules; it is thread-safe for lookups after registration. */
#ifndef KLY_ZONEGEN_H
#define KLY_ZONEGEN_H

#include "wfc.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyZoneSpawn {
    uint64_t id;            /* stable id, e.g. kly_zone_spawn_id(seed, n) */
    const char *type;       /* prefab or archetype name (copied by the sink) */
    KlyVec3 pos;            /* zone-local metres */
    KlyQuat rot;
} KlyZoneSpawn;

typedef struct KlyZoneSink KlyZoneSink;

/* Sink the caller provides: tiles go into a grid (tile coordinates are
 * world-global tile cells), spawns into a list it owns. */
struct KlyZoneSink {
    KlyTileGrid *tiles;
    KlyVec(KlyZoneSpawn) spawns;  /* type strings owned by the sink */
    /* Coarse pass: occupancy of coarse blocks (1 = solid), coarse_size^3
     * entries in (y, z, x) order. Allocated by kly_zone_sink_coarse. */
    uint8_t *coarse;
    int32_t coarse_size[3];
};

void kly_zone_sink_init(KlyZoneSink *s, KlyTileGrid *tiles);
void kly_zone_sink_free(KlyZoneSink *s);
void kly_zone_sink_spawn(KlyZoneSink *s, const KlyZoneSpawn *sp);
uint8_t *kly_zone_sink_coarse(KlyZoneSink *s, int32_t sx, int32_t sy, int32_t sz);
static inline uint64_t kly_zone_spawn_id(uint64_t seed, uint64_t n) { return kly_hash_combine(seed, n) | 1u; }

typedef struct KlyZoneGenInput {
    const char *world_key;
    uint64_t world_seed;
    uint64_t zone_key;
    uint64_t seed;                  /* kly_wfc_zone_seed(world_seed, zone_key) */
    KlyIVec3 cell;                  /* world cell being generated */
    KlyCellBox tiles;               /* its tile box */
    const KlyWfcLattice *seams;     /* NULL when the caller has none */
    const KlyKdlNode *params;       /* from the world file, may be NULL */
    uint32_t version;               /* generator version that is running */
} KlyZoneGenInput;

typedef bool (*KlyZoneGenFn)(const KlyZoneGenInput *in, KlyZoneSink *out, void *user);

typedef struct KlyZoneGenDesc {
    const char *name;               /* copied */
    const char *world_key;          /* copied */
    bool whole_world;               /* ignore region */
    KlyCellBox region;              /* world cells */
    uint32_t version;               /* bump when output changes */
    KlyZoneGenFn generate;
    KlyZoneGenFn coarse;            /* optional cheap pass for far LOD */
    void *user;
} KlyZoneGenDesc;

typedef struct KlyZoneGenRegistry KlyZoneGenRegistry;
typedef uint32_t KlyZoneGenId;      /* 0 = none */

KlyZoneGenRegistry *kly_zone_gen_registry_create(void);
void kly_zone_gen_registry_destroy(KlyZoneGenRegistry *r);
KlyZoneGenId kly_zone_generator_register(KlyZoneGenRegistry *r, const KlyZoneGenDesc *desc);
/* Waits until no call of the generator's functions is running (one may be
 * on a streaming thread): after it returns, the code may be unloaded. */
bool kly_zone_generator_unregister(KlyZoneGenRegistry *r, KlyZoneGenId id);
KlyZoneGenId kly_zone_generator_find(const KlyZoneGenRegistry *r, const char *world_key, int32_t cx, int32_t cy,
                                     int32_t cz);
/* NULL if unknown. Valid until the generator is unregistered (use
 * kly_zone_generator_info where another thread may unregister it). */
const KlyZoneGenDesc *kly_zone_generator_desc(const KlyZoneGenRegistry *r, KlyZoneGenId id);
/* Its name and version, copied under the registry's lock; false if unknown. */
bool kly_zone_generator_info(const KlyZoneGenRegistry *r, KlyZoneGenId id, char *name, size_t name_cap, uint32_t *version);
/* Calls of generator functions running now (all generators). */
uint32_t kly_zone_generator_running(const KlyZoneGenRegistry *r);

typedef struct KlyZoneGenRequest {
    const char *world_key;
    uint64_t world_seed;
    uint64_t zone_key;
    KlyIVec3 cell;
    KlyCellBox tiles;
    const KlyWfcLattice *seams;
    const KlyKdlNode *params;
} KlyZoneGenRequest;

/* Looks up the generator for req->cell and runs it (or its coarse pass).
 * Returns false when there is none or it fails; *used receives its id. */
bool kly_zone_generate(const KlyZoneGenRegistry *r, const KlyZoneGenRequest *req, KlyZoneSink *out,
                       KlyZoneGenId *used);
bool kly_zone_generate_coarse(const KlyZoneGenRegistry *r, const KlyZoneGenRequest *req, KlyZoneSink *out,
                              KlyZoneGenId *used);

KLY_EXTERN_C_END

#endif
