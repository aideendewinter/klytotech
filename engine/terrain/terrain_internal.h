/* Klytotech terrain — structures shared by the terrain module's files.
 *
 * File map:
 *   terrain.c          settings, columns, tiles, sample access, seams,
 *                      editing limits, streaming, saving, raycasts
 *   terrain_file.c     the .kterr format (encode / decode / files)
 *   terrain_brush.c    brushes, strokes and undo records
 *   terrain_physics.c  heightfield bodies
 *   terrain_foliage.c  scatter rules, per-zone instances, the zone section
 *   terrain_mesh.c     chunk LOD indices, vertices, LOD selection, foliage
 *                      shapes (procgen plants) and defaults, HLOD meshes
 *   terrain_offset.c   the layer materials' static vertex offsets (CPU)
 *   terrain_render.c   GPU tiles, the splat shader pass (no ECS headers) */
#ifndef KLY_TERRAIN_INTERNAL_H
#define KLY_TERRAIN_INTERNAL_H

#include "kly/log.h"
#include "kly/procgen.h"

/* The painterly textures' seed and the foliage cards' size (the renderer
 * and HLOD bakes paint the same ones). */
#define TERRAIN_TEX_SEED 0x5eedu
#define TERRAIN_FOLIAGE_TEX_SIZE 128u
#include "kly/terrain.h"
#include "kly/thread.h"

#include <math.h>

typedef uint32_t TerrainBodyId;

struct KlyTerrainTile {
    KlyTerrainTileData data;
    uint64_t uid;
    uint32_t revision, splat_rev, holes_rev;
    uint32_t chunks;              /* per side */
    uint32_t *chunk_rev;          /* chunks * chunks */
    bool dirty;                   /* unsaved changes */
    bool pinned;                  /* loaded by the editor, not by zone references */
    TerrainBodyId body;           /* physics body, 0 = none */
    uint32_t body_rev;            /* revision the body was built from */
    uint32_t body_gen;            /* offsets generation the body was built with */
    /* static vertex offsets (y per sample), cached by revision and generation */
    float *off_y;
    uint32_t off_rev, off_gen;
    bool off_any;
};

typedef struct TerrainFoliageZone {
    KlyZoneKey zone;
    KlyFoliageVec inst;
} TerrainFoliageZone;

struct KlyTerrain {
    KlyWorld *world;
    KlyTerrainSettings s;
    char *root;
    uint32_t res, q;              /* samples per side, quads per side */
    uint32_t chunk_q, chunks;     /* quads per chunk side, chunks per tile side */
    double sx, sz;                /* sample spacing */
    double tile_x, tile_z;        /* tile size */
    KlyVec(KlyTerrainTile *) tiles;
    KlyMap index;                 /* column key -> index into tiles */
    KlyMap col_refs;              /* column key -> zones holding it */
    KlyMap zones_loaded;          /* zone key -> 1 */
    bool limit;
    KlyMap editable;              /* column key -> 1 */
    /* physics */
    KlyPhysicsWorld *pw;
    KlyIVec3 origin;
    /* foliage */
    KlyVec(TerrainFoliageZone) foliage;
    KlyMap foliage_index;         /* zone key -> index into foliage */
    uint32_t foliage_rev;
    uint64_t next_uid;
    /* static vertex offsets of the layer materials */
    KlyTerrainOffsets *offsets;
    uint32_t offsets_gen;
    KlyMutex offsets_lock;        /* tiles' offset caches */
};

/* ---- terrain.c ---- */

static inline int64_t terrain_floordiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

/* Up to four (tile, local index) pairs holding a global sample. */
typedef struct TerrainOwners {
    uint32_t count;
    KlyTerrainColumn cols[4];
    uint32_t local[4];            /* j * res + i */
} TerrainOwners;
void terrain_owners(const KlyTerrain *t, int64_t gx, int64_t gz, TerrainOwners *out);
/* Resident tile holding the sample and its local index; NULL if none. */
KlyTerrainTile *terrain_find_sample(const KlyTerrain *t, int64_t gx, int64_t gz, uint32_t *local);
/* Bumps chunk revisions of every resident tile with a vertex in the
 * inclusive global rect grown by one sample (normals). */
void terrain_touch_rect(KlyTerrain *t, int64_t gx0, int64_t gz0, int64_t gx1, int64_t gz1, bool heights,
                        bool splat, bool holes);
void terrain_tile_touch_all(KlyTerrainTile *tile);
KlyTerrainTile *terrain_tile_new(KlyTerrain *t, KlyTerrainTileData *d);
void terrain_tile_free(KlyTerrain *t, KlyTerrainTile *tile);
/* Adds a tile without removing anything; the column must be free. */
KlyTerrainTile *terrain_insert(KlyTerrain *t, KlyTerrainTileData *d);
bool terrain_tile_data_matches(const KlyTerrain *t, const KlyTerrainTileData *d);
void terrain_tile_data_copy(KlyTerrainTileData *dst, const KlyTerrainTileData *src);
/* Normalises weights (any sum) to sum 255: largest remainder, ties to the
 * lower layer. All zero becomes layer 0. */
void terrain_splat_normalize(const float *w, uint32_t layers, uint8_t *out);
static inline bool terrain_hole_get(const uint8_t *bits, uint32_t i) { return (bits[i >> 3] >> (i & 7)) & 1; }
static inline void terrain_hole_put(uint8_t *bits, uint32_t i, bool v) {
    if (v) bits[i >> 3] |= (uint8_t)(1u << (i & 7));
    else bits[i >> 3] &= (uint8_t)~(1u << (i & 7));
}
static inline size_t terrain_hole_bytes(uint32_t res) { return ((size_t)res * res + 7) / 8; }

/* ---- terrain_mesh.c ---- */
/* The procedural plant a built-in foliage shape is made of. */
KlyProcPlant terrain_shape_plant(uint32_t shape);
/* The procgen seed and age of a built-in shape's variant. */
void terrain_variant_plant(uint32_t shape, uint32_t variant, uint32_t *seed, float *age);

/* ---- terrain_physics.c ---- */
void terrain_physics_add(KlyTerrain *t, KlyTerrainTile *tile);
void terrain_physics_remove(KlyTerrain *t, KlyTerrainTile *tile);

/* ---- terrain_offset.c ---- */
/* The tile's per-sample static offsets (y), NULL when there are none. */
const float *terrain_tile_offsets(const KlyTerrain *t, KlyTerrainTile *tile);
/* A sample's height on the offset surface (global grid coordinates), as
 * physics has it; false when no resident tile holds it. */
bool terrain_surface_sample(const KlyTerrain *t, int64_t gx, int64_t gz, float *out);

/* ---- terrain_foliage.c ---- */
void terrain_foliage_free(KlyTerrain *t);
void terrain_foliage_drop(KlyTerrain *t, KlyZoneKey zone);
/* Stored foliage following new static offsets: the surface under each
 * instance before (terrain_foliage_surface, NULL = none), then
 * terrain_foliage_follow moves each by how much it moved. */
float *terrain_foliage_surface(const KlyTerrain *t);
void terrain_foliage_follow(KlyTerrain *t, const float *before);

/* ---- hashing / noise (terrain_brush.c) ---- */
/* Value noise in [0, 1] at a point, seeded; pure integer lattice hashing. */
float terrain_value_noise(uint64_t seed, double x, double z, double cell);

#endif
