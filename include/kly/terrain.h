/* Klytotech — zone-native terrain.
 *
 * A world's terrain is a heightfield split into tiles, one per zone column:
 * the XZ footprint of a cell column (cell x, z; every y). A tile covers its
 * column exactly, with `resolution` x `resolution` samples (2^n + 1), so the
 * last row and column of a tile are the first ones of its +X / +Z
 * neighbours. Key rules:
 *
 * - Sparse. Columns without terrain have no tile, no file and cost nothing.
 * - Samples. Heights are 16-bit, quantised over the world's height range
 *   (KlyTerrainSettings.height_min..max). Splat weights are layer_count
 *   bytes per sample that always sum to 255. Holes are one bit per sample;
 *   a triangle exists only when none of its three samples is a hole (the
 *   physics heightfield follows the same rule).
 * - Seams without cracks. Samples are addressed by global sample
 *   coordinates (gx, gz) = column * (resolution - 1) + (i, j). Every write
 *   goes to every resident tile holding that sample (one, two or four), so
 *   shared edges are identical by construction. A sample is writable only
 *   when every column holding it may be edited; a new tile copies its
 *   edges from resident neighbours.
 * - Determinism. Brushes, erosion, noise and foliage scattering are pure
 *   functions of the terrain data, the brush and seeds (kly_hash_*, KlyRng);
 *   no wall clock, no iteration by address. Tiles are kept in insertion
 *   order and every bulk operation walks them sorted by column key.
 * - Files. One .kterr per column (worlds/<W>/terrain/x+0000.z+0000.kterr):
 *   a versioned little-endian header with CRCs, delta + varint encoded
 *   samples, deterministic bytes, written atomically; corrupt files are
 *   rejected with a message. World settings (resolution, height range,
 *   splat layers, foliage rules) live in the .kworld file as a `terrain`
 *   node. Foliage instances are stored per zone in a "foliage" zone section.
 * - Streaming. A column's tile is resident while any instantiated zone has
 *   a cell in that column (kly_terrain_zone_loaded / _unloaded, reference
 *   counted per column); reading and decoding happen off the main thread
 *   (kly_terrain_read_zone).
 *
 * Coordinates: terrain positions are world metres relative to the world
 * origin (double where they can be far away). A tile's local space has its
 * origin at the column's minimum corner at y = 0, so local y is the world
 * height. Sample spacing is cell_size / (resolution - 1) per axis, a power
 * of two, so sample positions are exact.
 *
 * GPU drawing lives in kly/terrain_render.h (it can't share a translation
 * unit with the ECS headers). */
#ifndef KLY_TERRAIN_H
#define KLY_TERRAIN_H

#include "base.h"
#include "kdl.h"
#include "math.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyWorld KlyWorld;
typedef struct KlyProject KlyProject;
typedef struct KlyPhysicsWorld KlyPhysicsWorld;
typedef struct KlyJobSystem KlyJobSystem;
typedef uint64_t KlyZoneKey;

typedef struct KlyTerrain KlyTerrain;
typedef struct KlyTerrainTile KlyTerrainTile;

#define KLY_TERRAIN_MAX_LAYERS 8u
#define KLY_TERRAIN_MAX_FOLIAGE 16u
#define KLY_TERRAIN_NAME_MAX 32u
#define KLY_TERRAIN_MIN_RESOLUTION 17u
#define KLY_TERRAIN_MAX_RESOLUTION 1025u
#define KLY_TERRAIN_DEFAULT_RESOLUTION 129u
/* Quads per side of a render chunk (smaller tiles use one chunk). */
#define KLY_TERRAIN_CHUNK_QUADS 32u

typedef struct KlyTerrainColumn {
    int32_t x, z;
} KlyTerrainColumn;

static inline KlyTerrainColumn kly_terrain_column(int32_t x, int32_t z) {
    KlyTerrainColumn c = { x, z };
    return c;
}
static inline bool kly_terrain_column_eq(KlyTerrainColumn a, KlyTerrainColumn b) { return a.x == b.x && a.z == b.z; }
/* Order-preserving key: sorting keys sorts columns by (z, x). */
uint64_t kly_terrain_column_key(KlyTerrainColumn c);
KlyTerrainColumn kly_terrain_column_of_key(uint64_t key);
/* "x+0003.z-0001", the file stem. */
void kly_terrain_column_format(KlyTerrainColumn c, char *buf, size_t cap);
bool kly_terrain_column_parse(KlyStr s, KlyTerrainColumn *out);

/* ---- settings (the .kworld `terrain` node) ------------------------------- */

/* How a layer without a material is painted: a procedural painterly
 * texture tinted by the layer's colour (albedo and a normal map, kly/
 * procgen.h), or the plain colour with value noise. Settings text:
 * `style="grass"` (no style = plain). */
typedef enum KlyTerrainStyle {
    KLY_TERRAIN_STYLE_PLAIN,  /* the colour with soft value noise */
    KLY_TERRAIN_STYLE_GRASS,  /* short blade strokes over soft patches */
    KLY_TERRAIN_STYLE_DIRT,   /* blotchy soil with painted pebbles */
    KLY_TERRAIN_STYLE_ROCK,   /* faceted stone with cracks; projected on three axes where it is steep */
    KLY_TERRAIN_STYLE_SAND,   /* wind ripples, speckles */
    KLY_TERRAIN_STYLE_COUNT,
} KlyTerrainStyle;
const char *kly_terrain_style_name(KlyTerrainStyle s);

typedef struct KlyTerrainLayer {
    char name[KLY_TERRAIN_NAME_MAX];
    KlyVec4 color;            /* linear albedo (the style's tint) */
    float detail;             /* 0..1 strength of the procedural detail variation (large patches) */
    uint32_t style;           /* KlyTerrainStyle */
    /* A shader-graph material (.kmat asset GUID, kly/material.h) the layer
     * is drawn with in lit views, weighted by its splat weight; 0 = the
     * colour and detail above (also the fallback until its shader is
     * available). Settings text: `material=<guid>`. */
    uint64_t material;
} KlyTerrainLayer;

/* Built-in foliage shapes: procedural meshes (kly/procgen.h) with several
 * variants each (picked per instance) and levels of detail, textured with
 * painterly cut-out cards, swaying in the wind. The trees are species
 * presets: settings text `shape="birch"` and so on. */
typedef enum KlyFoliageShape {
    KLY_FOLIAGE_GRASS,        /* a clump of curved blades */
    KLY_FOLIAGE_BUSH,         /* a dome of leafy puffs */
    KLY_FOLIAGE_TREE,         /* an oak-like broadleaf: curved trunk, limbs, a round crown of leafy clumps */
    KLY_FOLIAGE_ROCK,         /* a rounded boulder (no wind), mossy on top */
    KLY_FOLIAGE_FLOWER,       /* stems and leaves with flower heads (the colour is the petals') */
    KLY_FOLIAGE_PINE,         /* an open conifer: irregular whorls of needle pads, a soft leader */
    KLY_FOLIAGE_BIRCH,        /* "birch": tall and slender, pale bark, an airy crown */
    KLY_FOLIAGE_ROUND_TREE,   /* "round-tree": a small bushy tree with a rounded crown */
    KLY_FOLIAGE_SPRUCE,       /* "spruce": a dense conical conifer of overlapping skirts */
    KLY_FOLIAGE_DEAD_TREE,    /* "dead-tree": bare trunk and forked limbs */
    KLY_FOLIAGE_REED,         /* "reed": tall narrow leaves, stalks with brown seed heads (the stem colour) */
    KLY_FOLIAGE_SHAPE_COUNT,
} KlyFoliageShape;
const char *kly_foliage_shape_name(KlyFoliageShape s);
/* Variants a built-in shape has (at most KLY_FOLIAGE_VARIANTS): trees
 * KLY_FOLIAGE_VARIANTS, the last KLY_FOLIAGE_YOUNG_VARIANTS of them young
 * (slimmer, with smaller crowns), the other shapes 3. */
#define KLY_FOLIAGE_VARIANTS 8u
#define KLY_FOLIAGE_YOUNG_VARIANTS 2u
uint32_t kly_foliage_shape_variants(KlyFoliageShape s);
/* Whether a shape is a tree (variants by age, scatter scales skewed
 * towards mature). */
bool kly_foliage_shape_is_tree(KlyFoliageShape s);
/* Levels of detail a foliage type can have (built-in shapes: grass,
 * flowers and reeds 2, the others 3; meshes up to this). */
#define KLY_FOLIAGE_LODS 3u

/* A scatter rule: instances appear where `layer` is painted, `density`
 * per square metre at full weight, within the slope and height limits. */
typedef struct KlyFoliageType {
    char name[KLY_TERRAIN_NAME_MAX];
    uint32_t layer;
    float density;            /* instances per m^2 at weight 255 */
    float min_slope_deg, max_slope_deg;
    float min_height, max_height;
    float min_scale, max_scale;
    float size;               /* height of the mesh at scale 1, metres */
    uint32_t shape;           /* KlyFoliageShape */
    KlyVec4 color;
    bool hlod;                /* include in zone HLOD bakes */
    /* A shader-graph material (.kmat asset GUID) the type is drawn with in
     * lit views; 0 = the colour above (also the fallback until its shader
     * is available). Settings text: `material=<guid>`. */
    uint64_t material;
    /* Colour of stems, trunks and branches (rock: its moss); w = 0: the
     * shape's own. Settings text: a `stem-color` child like `color`. */
    KlyVec4 stem_color;
    /* How much the wind sways it: 0 = the shape's default (1, rocks 0),
     * negative = not at all. Settings text: `wind=`. */
    float wind;
    /* Distances (metres from the camera) where levels of detail 1 and 2
     * take over, and beyond which the type fades out; 0 = the shape's
     * defaults (scaled by the type's size), always within the view's
     * foliage distance. Neighbouring levels cross-fade (dithered) over the
     * last 15 % before each switch, the last level over the last 20 %
     * before the far distance. Settings text: `lod1= lod2= distance=`. */
    float lod_distance[2];
    float max_distance;
    /* A model asset (glTF, its GUID) drawn instead of the built-in shape:
     * every mesh of the model placed by its nodes, at the model's own
     * size times `size` (1 = as authored) and the instance's scale, with
     * its materials' base colours and textures (cut-out where the
     * material is masked), swaying with the wind from its feet (y = 0)
     * up. Levels of detail come from simplifying it (kly/terrain_render.h
     * KlyFoliageMesh); HLOD bakes place the model itself. 0 = the shape.
     * Settings text: `mesh=<guid>`. */
    uint64_t mesh;
    /* Scattered instances of this type keep this far (metres, measured
     * across the ground) from the pinned instances of their zone, so
     * hand-planted trees aren't crowded by scattered ones; 0 = no limit.
     * Settings text: `clearance=`. */
    float clearance;
} KlyFoliageType;

/* The wind foliage sways in (presentation only: it never moves anything
 * physics or the simulation sees). Gusts roll across the terrain along
 * the direction; each plant sways from its root, leaves flutter. */
typedef struct KlyTerrainWind {
    float strength;           /* 0 = still; 1 = a breeze (the default) */
    float direction_deg;      /* where it blows towards, degrees from +X towards +Z */
} KlyTerrainWind;

typedef struct KlyTerrainSettings {
    uint32_t resolution;      /* samples per tile side: 2^n + 1 in [17, 1025] */
    float height_min, height_max; /* metres; the 16-bit range */
    uint32_t layer_count;     /* 1..8 */
    KlyTerrainLayer layers[KLY_TERRAIN_MAX_LAYERS];
    uint32_t foliage_count;
    KlyFoliageType foliage[KLY_TERRAIN_MAX_FOLIAGE];
    KlyTerrainWind wind;      /* settings text: a `wind strength= direction=` child (written when not the default) */
} KlyTerrainSettings;

/* Resolution 129, heights -256..768 m, layers grass / dirt / rock / sand
 * (with those styles), no foliage, a breeze towards +X. */
KlyTerrainSettings kly_terrain_settings_default(void);
bool kly_terrain_settings_valid(const KlyTerrainSettings *s, KlyStrBuf *err);
/* `terrain resolution=129 height-min=.. height-max=.. { layer ..; foliage .. }` */
void kly_terrain_settings_write(const KlyTerrainSettings *s, KlyKdlDoc *doc, KlyKdlNode *parent);
bool kly_terrain_settings_read(KlyTerrainSettings *s, const KlyKdlNode *node, KlyStrBuf *err);
/* The world's `terrain` extras node (defaults when there is none; false
 * and logged when it is invalid). */
bool kly_terrain_settings_from_world(KlyWorld *w, KlyTerrainSettings *out);
/* Replaces (or adds) the world's `terrain` extras node. */
void kly_terrain_settings_to_world(KlyWorld *w, const KlyTerrainSettings *s);
/* Height <-> 16-bit sample. */
uint16_t kly_terrain_quantize(const KlyTerrainSettings *s, double height);
float kly_terrain_dequantize(const KlyTerrainSettings *s, uint16_t q);

/* ---- tile data and .kterr files ------------------------------------------ */

/* Plain sample arrays of one tile (row-major: z rows, x columns). */
typedef struct KlyTerrainTileData {
    KlyTerrainColumn column;
    uint32_t resolution;
    uint32_t layer_count;
    float height_min, height_max;
    uint16_t *heights;        /* res * res */
    uint8_t *splat;           /* res * res * layer_count, sums of 255 */
    uint8_t *holes;           /* (res * res + 7) / 8 bits, LSB first */
} KlyTerrainTileData;

/* Allocates arrays for a flat tile at `height` with layer 0 at full weight. */
void kly_terrain_tile_data_init(KlyTerrainTileData *d, const KlyTerrainSettings *s, KlyTerrainColumn c,
                                double height);
void kly_terrain_tile_data_free(KlyTerrainTileData *d);
uint64_t kly_terrain_tile_data_hash(const KlyTerrainTileData *d);

#define KLY_KTERR_VERSION 1u

/* Encodes deterministically (same data, same bytes). */
void kly_kterr_encode(const KlyTerrainTileData *d, KlyStrBuf *out);
/* Validates everything (magic, version, CRCs, sizes, encoding, splat sums,
 * padding bits); on failure returns false with a reason in err. */
bool kly_kterr_decode(const void *bytes, size_t size, KlyTerrainTileData *out, KlyStrBuf *err);
/* <root>/worlds/<W>/terrain/<column>.kterr */
void kly_terrain_tile_path(const KlyWorld *w, const char *root, KlyTerrainColumn c, KlyStrBuf *out);
/* Reads and decodes a tile file. false (not logged) if the file is missing;
 * a corrupt file is logged and also returns false. */
bool kly_terrain_tile_read_file(const char *path, KlyTerrainTileData *out, bool *exists);
/* Atomic (temp file + rename). Creates the directory. */
bool kly_terrain_tile_write_file(const char *path, const KlyTerrainTileData *d);

/* ---- the terrain of a world ------------------------------------------------ */

typedef struct KlyTerrainDesc {
    KlyWorld *world;          /* cell size, seed, zones */
    /* NULL = kly_terrain_settings_from_world. Copied. */
    const KlyTerrainSettings *settings;
    /* Project directory for tile files (may be NULL: memory only). */
    const char *root;
} KlyTerrainDesc;

KlyTerrain *kly_terrain_create(const KlyTerrainDesc *desc);
/* Destroys physics bodies too (detach first if the physics world is gone). */
void kly_terrain_destroy(KlyTerrain *t);
const KlyTerrainSettings *kly_terrain_settings(const KlyTerrain *t);
/* Changes layers and foliage rules (resolution, height range and the layer
 * count must stay while there are tiles: changing them is an offline
 * migration; a terrain without tiles takes any valid settings). */
bool kly_terrain_set_settings(KlyTerrain *t, const KlyTerrainSettings *s);
/* New settings with other splat layers (added, removed, reordered): every
 * resident tile's weights move with their layers. from[k] is the old index
 * of new layer k, or -1 for a new layer, which starts with no weight; a
 * sample whose whole weight was in removed layers goes to layer 0. Weights
 * of a pure reorder come through unchanged. Resolution and height range
 * must stay. Tiles are marked changed; files of columns that aren't
 * resident keep the old layout, so load them first
 * (kly_terrain_load_columns). */
bool kly_terrain_remap_layers(KlyTerrain *t, const KlyTerrainSettings *s, const int32_t *from);
/* Replaces a resident tile's splat weights (res * res * layer_count bytes,
 * in the current layout), e.g. to restore them exactly. The caller keeps
 * shared edges consistent (restore every tile). */
bool kly_terrain_tile_set_splat(KlyTerrain *t, KlyTerrainColumn c, const uint8_t *splat);
/* The .kterr files of a world (worlds/<W>/terrain/), columns sorted by key.
 * Returns the total, copies up to cap. */
uint32_t kly_terrain_file_columns(const KlyWorld *w, const char *root, KlyTerrainColumn *out, uint32_t cap);
KlyWorld *kly_terrain_world(const KlyTerrain *t);
/* Sample spacing in metres (x, z) and the tile size (cell x, z). */
KlyVec2 kly_terrain_spacing(const KlyTerrain *t);
KlyVec2 kly_terrain_tile_size(const KlyTerrain *t);
/* Column holding a world position. */
KlyTerrainColumn kly_terrain_column_at(const KlyTerrain *t, double x, double z);
/* World position of a column's local origin (y = 0). */
KlyDVec3 kly_terrain_column_origin(const KlyTerrain *t, KlyTerrainColumn c);
/* World position of a zone's origin (its anchor cell's minimum corner). */
KlyDVec3 kly_terrain_zone_origin(const KlyTerrain *t, KlyZoneKey zone);

/* Resident tiles, insertion order. */
uint32_t kly_terrain_tile_count(const KlyTerrain *t);
KlyTerrainTile *kly_terrain_tile_at(const KlyTerrain *t, uint32_t i);
KlyTerrainTile *kly_terrain_tile(const KlyTerrain *t, KlyTerrainColumn c);
/* Columns of resident tiles sorted by key; returns the total, copies up to cap. */
uint32_t kly_terrain_columns(const KlyTerrain *t, KlyTerrainColumn *out, uint32_t cap);

/* Adds a tile from data (ownership of the arrays moves to the terrain;
 * *d is cleared). Edges shared with resident neighbours are overwritten by
 * theirs, so a stale file can never open a crack. Replaces an existing
 * tile. False if the data doesn't match the settings. */
bool kly_terrain_tile_adopt(KlyTerrain *t, KlyTerrainTileData *d);
/* A new flat tile at `height` (edges from resident neighbours, the
 * interior blended towards them). Returns the existing tile if there is one. */
KlyTerrainTile *kly_terrain_tile_create(KlyTerrain *t, KlyTerrainColumn c, double height);
bool kly_terrain_tile_remove(KlyTerrain *t, KlyTerrainColumn c);

KlyTerrainColumn kly_terrain_tile_column(const KlyTerrainTile *tile);
/* Read-only view of the tile's arrays (valid until the tile changes). */
const KlyTerrainTileData *kly_terrain_tile_data(const KlyTerrainTile *tile);
/* Unique per tile object within its terrain (a removed and re-added column
 * gets a new one), so caches never mistake a new tile for an old one. */
uint64_t kly_terrain_tile_uid(const KlyTerrainTile *tile);
/* Bumped on every change to the tile's samples. */
uint32_t kly_terrain_tile_revision(const KlyTerrainTile *tile);
/* Revisions per render chunk (chunks per side = (res - 1) / chunk quads),
 * row-major; a chunk's revision changes when a sample it draws (or one
 * next to it, for normals) changes. */
const uint32_t *kly_terrain_tile_chunk_revisions(const KlyTerrainTile *tile, uint32_t *chunks_per_side);
uint32_t kly_terrain_tile_splat_revision(const KlyTerrainTile *tile);
uint32_t kly_terrain_tile_holes_revision(const KlyTerrainTile *tile);
/* Changed since the last save / load. */
bool kly_terrain_tile_dirty(const KlyTerrainTile *tile);
/* Hash of every resident tile's samples (sorted by column). */
uint64_t kly_terrain_hash(const KlyTerrain *t);

/* Chunk edge length in quads for a resolution. */
uint32_t kly_terrain_chunk_quads(uint32_t resolution);

/* ---- sample access (global sample coordinates) -------------------------- */

/* Global sample of a world position (floor) and back. */
void kly_terrain_sample_of(const KlyTerrain *t, double x, double z, int64_t *gx, int64_t *gz);
double kly_terrain_sample_x(const KlyTerrain *t, int64_t gx);
double kly_terrain_sample_z(const KlyTerrain *t, int64_t gz);
/* From any resident tile holding the sample; false if none. */
bool kly_terrain_get_height(const KlyTerrain *t, int64_t gx, int64_t gz, float *out);
bool kly_terrain_get_hole(const KlyTerrain *t, int64_t gx, int64_t gz, bool *out);
bool kly_terrain_get_splat(const KlyTerrain *t, int64_t gx, int64_t gz, uint8_t out[KLY_TERRAIN_MAX_LAYERS]);
/* Writes to every resident tile holding the sample. Returns the number of
 * tiles written (0 when none is resident). Ignores the editable set. */
uint32_t kly_terrain_set_height(KlyTerrain *t, int64_t gx, int64_t gz, double height);
uint32_t kly_terrain_set_hole(KlyTerrain *t, int64_t gx, int64_t gz, bool hole);
/* Weights are renormalised to sum to 255. */
uint32_t kly_terrain_set_splat(KlyTerrain *t, int64_t gx, int64_t gz, const uint8_t *weights);
/* Height at a world position on the terrain's two triangles per quad
 * (holes ignored); false off terrain. This is the surface physics collides
 * with and the renderer draws: the sculpted heights plus the layer
 * materials' static vertex offsets (kly_terrain_set_offsets; the same as
 * kly_terrain_surface_height_at). Brushes edit the sculpted heights alone
 * (kly_terrain_sculpted_height_at), the offsets come on top. */
bool kly_terrain_height_at(const KlyTerrain *t, double x, double z, float *out);
bool kly_terrain_sculpted_height_at(const KlyTerrain *t, double x, double z, float *out);
/* Surface normal from central differences (of kly_terrain_height_at). */
KlyVec3 kly_terrain_normal_at(const KlyTerrain *t, double x, double z);
/* Is (x, z) inside a hole triangle (or off the terrain)? */
bool kly_terrain_hole_at(const KlyTerrain *t, double x, double z);

/* Ray against resident tiles (holes respected), world space: the surface
 * of kly_terrain_height_at (static offsets included). */
typedef struct KlyTerrainHit {
    KlyDVec3 point;
    KlyVec3 normal;
    double distance;
    KlyTerrainColumn column;
} KlyTerrainHit;
bool kly_terrain_raycast(const KlyTerrain *t, KlyDVec3 origin, KlyVec3 dir, double max_distance, KlyTerrainHit *hit);

/* ---- editing limits ------------------------------------------------------------ */

/* Restricts brushes to these columns (NULL / 0 = no limit). Copied. */
void kly_terrain_set_editable(KlyTerrain *t, const KlyTerrainColumn *cols, uint32_t count);
bool kly_terrain_column_editable(const KlyTerrain *t, KlyTerrainColumn c);
/* Columns of the active zone and its Full neighbours in the same world
 * (from the neighbour graph), sorted by key. Returns the total. */
uint32_t kly_terrain_editable_columns(KlyProject *p, KlyWorld *w, KlyZoneKey active, KlyTerrainColumn *out,
                                      uint32_t cap);
/* Columns of a zone's cells, sorted by key, without duplicates. */
uint32_t kly_terrain_zone_columns(KlyWorld *w, KlyZoneKey zone, KlyTerrainColumn *out, uint32_t cap);

/* ---- brushes ----------------------------------------------------------------------- */

typedef enum KlyTerrainTool {
    KLY_TERRAIN_RAISE,
    KLY_TERRAIN_LOWER,
    KLY_TERRAIN_SMOOTH,
    KLY_TERRAIN_FLATTEN,      /* towards target_height */
    KLY_TERRAIN_RAMP,         /* a slope from ramp_start to ramp_end, radius = half width */
    KLY_TERRAIN_NOISE,        /* seeded value noise */
    KLY_TERRAIN_ERODE,        /* thermal erosion */
    KLY_TERRAIN_PAINT,        /* splat layer */
    KLY_TERRAIN_HOLE,         /* cut (or fill with `erase`) holes */
    KLY_TERRAIN_TOOL_COUNT,
} KlyTerrainTool;
const char *kly_terrain_tool_name(KlyTerrainTool t);

typedef enum KlyTerrainFalloff {
    KLY_FALLOFF_SMOOTH,       /* smoothstep */
    KLY_FALLOFF_LINEAR,
    KLY_FALLOFF_SPHERE,       /* sqrt(1 - d^2) */
    KLY_FALLOFF_CONSTANT,     /* full strength inside the radius */
    KLY_FALLOFF_COUNT,
} KlyTerrainFalloff;
const char *kly_terrain_falloff_name(KlyTerrainFalloff f);
/* Weight at a normalised distance (0 = centre, 1 = edge); hardness is the
 * fraction of the radius at full weight. */
float kly_terrain_falloff(KlyTerrainFalloff f, float hardness, float d);

typedef struct KlyTerrainBrush {
    KlyTerrainTool tool;
    KlyTerrainFalloff falloff;
    float radius;             /* metres */
    float strength;           /* 0..1 per dab */
    float hardness;           /* 0..1 */
    float target_height;      /* flatten */
    KlyDVec3 ramp_start, ramp_end;
    uint32_t layer;           /* paint */
    bool erase;               /* hole: fill instead of cut */
    uint64_t seed;            /* noise */
    float noise_scale;        /* metres per noise cell; 0 = radius / 2 */
    uint32_t iterations;      /* erode; 0 = 8 */
} KlyTerrainBrush;

typedef struct KlyTerrainStroke KlyTerrainStroke;
typedef struct KlyTerrainUndo KlyTerrainUndo;

typedef struct KlyTerrainDabResult {
    uint32_t changed;         /* samples changed (counted once per global sample) */
    uint32_t blocked;         /* samples inside the brush that may not be edited */
    uint32_t tiles_created;
} KlyTerrainDabResult;

/* A stroke groups dabs into one undo record. Editable columns without a
 * tile get one on first touch (flat at the brush's centre height). */
KlyTerrainStroke *kly_terrain_stroke_begin(KlyTerrain *t);
KlyTerrainDabResult kly_terrain_stroke_dab(KlyTerrainStroke *s, const KlyTerrainBrush *b, double x, double z);
/* Ends the stroke. Returns its undo record (NULL when nothing changed). */
KlyTerrainUndo *kly_terrain_stroke_end(KlyTerrainStroke *s);
/* Sets sculpted heights over the inclusive global sample rect starting at
 * (gx0, gz0), w x h samples row-major (NaN = leave the sample), as part of
 * the stroke: only editable samples change (the others are counted as
 * blocked), and editable columns without a tile get a flat one first.
 * Heights are clamped to the world's range. */
KlyTerrainDabResult kly_terrain_stroke_heights(KlyTerrainStroke *s, int64_t gx0, int64_t gz0, uint32_t w, uint32_t h,
                                               const float *heights);
/* One dab as its own stroke; *undo (optional) receives the record. */
KlyTerrainDabResult kly_terrain_apply(KlyTerrain *t, const KlyTerrainBrush *b, double x, double z,
                                      KlyTerrainUndo **undo);

/* Undo records list only changed samples (index, before, after) per tile,
 * plus tiles the stroke created. */
void kly_terrain_undo_apply(KlyTerrain *t, const KlyTerrainUndo *u, bool redo);
size_t kly_terrain_undo_bytes(const KlyTerrainUndo *u);
uint32_t kly_terrain_undo_samples(const KlyTerrainUndo *u);
void kly_terrain_undo_free(KlyTerrainUndo *u);

/* ---- streaming (the runtime's hook) ------------------------------------------- */

/* The decoded tiles of a zone's columns, read on any thread. */
typedef struct KlyTerrainZoneBlob {
    KlyZoneKey zone;
    uint32_t count;
    KlyTerrainTileData *tiles;   /* columns that have a file */
} KlyTerrainZoneBlob;

/* [any thread] Reads every column file of the zone (missing files are
 * skipped, corrupt ones logged). Uses only immutable world data. */
bool kly_terrain_read_zone(KlyWorld *w, const KlyTerrainSettings *s, const char *root, KlyZoneKey zone,
                           KlyTerrainZoneBlob *out);
void kly_terrain_zone_blob_free(KlyTerrainZoneBlob *b);
size_t kly_terrain_zone_blob_bytes(const KlyTerrainZoneBlob *b);
/* [main thread] The zone is instantiated: its columns' reference counts go
 * up and columns becoming resident take a copy of the blob's tiles (a blob
 * may be instantiated again later). A physics heightfield is added for each
 * new tile when physics is attached. blob may be NULL. */
void kly_terrain_zone_loaded(KlyTerrain *t, KlyZoneKey zone, const KlyTerrainZoneBlob *blob);
/* The zone is uninstantiated: columns no zone holds any more are dropped
 * (with their bodies and foliage of the zone). */
void kly_terrain_zone_unloaded(KlyTerrain *t, KlyZoneKey zone);
/* Resident zones holding a column. */
uint32_t kly_terrain_column_refs(const KlyTerrain *t, KlyTerrainColumn c);

/* Writes every dirty tile (atomically) under the desc's root. */
bool kly_terrain_save(KlyTerrain *t);
/* Loads the files of these columns that aren't resident yet (missing files
 * are skipped). Returns the number loaded. Editor use: loaded columns are
 * pinned (no zone reference needed) until kly_terrain_tile_remove. */
uint32_t kly_terrain_load_columns(KlyTerrain *t, const KlyTerrainColumn *cols, uint32_t count);

/* ---- physics ----------------------------------------------------------------------- */

/* Attaches a physics world whose origin is the minimum corner of cell
 * `origin_cell` (the runtime's rebasing origin): one static heightfield body
 * per resident tile, holes respected. Re-attaching moves nothing (bodies
 * follow rebases with the rest of the world); call it again with the new
 * origin after a rebase so new bodies land in the right place. */
void kly_terrain_attach_physics(KlyTerrain *t, KlyPhysicsWorld *pw, KlyIVec3 origin_cell);
/* Destroys the bodies (call before destroying the physics world). */
void kly_terrain_detach_physics(KlyTerrain *t);
uint32_t kly_terrain_body_count(const KlyTerrain *t);
/* Rebuilds bodies of tiles changed since they were built (editor play). */
void kly_terrain_sync_physics(KlyTerrain *t);

/* ---- static vertex offsets of layer materials --------------------------------------- */

/* A layer material's vertex offset moves the drawn terrain on the GPU
 * (kly/terrain_render.h), with every part of it. Its static part (no time
 * or view input, kly/shader_graph.h) also moves what the simulation and
 * bakes see: the physics heightfield, foliage placement heights and the
 * terrain's HLOD meshes, through these offsets, evaluated on the CPU.
 * Animated parts (time, camera, view) stay visual only: physics uses the
 * static part alone.
 *
 * Per sample, the surface is the height plus the sum over layers (in layer
 * order) of weight / 255 times the y of the layer's static offset; x and z
 * are dropped (a heightfield can't move sideways). A tile's offsets are a
 * pure function of its own samples and column: the points give the
 * sample's tile-local position (y = its height), its absolute world
 * position wrapped every 4096 m, uv = local xz over the tile size, and a
 * normal from central differences inside the tile with no slope across
 * the tile's border (so a sample shared by neighbouring tiles gets the
 * same normal in each). Nothing depends on which neighbours are resident,
 * on load order or on worker counts. */
typedef struct KlyTerrainOffsetPoint {
    KlyVec3 local;            /* tile-local; y = the sample's height */
    KlyVec3 world;            /* absolute world, wrapped every 4096 m */
    KlyVec3 normal;
    KlyVec2 uv;
} KlyTerrainOffsetPoint;
/* Layer `layer`'s static offsets at count points (any thread, pure). False
 * when the layer has none. */
typedef bool (*KlyTerrainOffsetFn)(void *user, uint32_t layer, const KlyTerrainOffsetPoint *pts, uint32_t count,
                                   KlyVec3 *out);
typedef struct KlyTerrainOffsetsDesc {
    KlyTerrainOffsetFn eval;
    void *user;               /* immutable while referenced */
    void (*free_user)(void *user); /* when the last reference goes (optional) */
    uint32_t layers;          /* bit l: layer l has a static offset */
    uint64_t key;             /* identifies the content (programs, parameters) */
} KlyTerrainOffsetsDesc;
/* Reference counted and immutable, so bakes on other threads can keep the
 * offsets they started with. */
typedef struct KlyTerrainOffsets KlyTerrainOffsets;
KlyTerrainOffsets *kly_terrain_offsets_create(const KlyTerrainOffsetsDesc *d);
KlyTerrainOffsets *kly_terrain_offsets_retain(KlyTerrainOffsets *o);
void kly_terrain_offsets_release(KlyTerrainOffsets *o);
uint64_t kly_terrain_offsets_key(const KlyTerrainOffsets *o);
uint32_t kly_terrain_offsets_layers(const KlyTerrainOffsets *o); /* 0 for NULL */
/* [main] The terrain's offsets (retained; NULL = none). Bodies built with
 * other offsets are rebuilt at once, in column order; set them before
 * attaching physics so bodies are built once. Foliage is not rescattered
 * (kly_terrain_scatter_zone does that). */
void kly_terrain_set_offsets(KlyTerrain *t, KlyTerrainOffsets *o);
KlyTerrainOffsets *kly_terrain_offsets(const KlyTerrain *t);
/* [any thread] Per-sample y offsets of a tile (res * res floats; zeros and
 * false when there are none). spacing = sample spacing, origin = the
 * column's world origin (kly_terrain_column_origin). */
bool kly_terrain_offset_heights(const KlyTerrainOffsets *o, const KlyTerrainTileData *d, KlyVec2 spacing,
                                KlyDVec3 origin, float *out);
/* Height of the offset surface (what physics collides with, the renderer
 * draws and foliage stands on) at a world position: kly_terrain_height_at. */
bool kly_terrain_surface_height_at(const KlyTerrain *t, double x, double z, float *out);

/* ---- foliage --------------------------------------------------------------------------- */

typedef struct KlyFoliageInstance {
    KlyVec3 pos;              /* zone-local */
    float yaw;                /* radians */
    float scale;
    uint32_t type;            /* index into the settings' foliage */
    /* Placed by hand: scattering keeps it (and keeps scattered instances of
     * types with a clearance away from it). Stored as a `p` row instead of
     * `i`. 0 or 1; a full word so the struct has no padding (instances
     * are hashed and compared as bytes). */
    uint32_t pinned;
} KlyFoliageInstance;
typedef KlyVec(KlyFoliageInstance) KlyFoliageVec;

/* Scatters every rule over a column (resident tile required), seeded by
 * (world seed, column, rule). Positions are world metres in `out` (pos
 * relative to the column origin), on the offset surface
 * (kly_terrain_surface_height_at). Deterministic. */
void kly_terrain_scatter_column(const KlyTerrain *t, KlyTerrainColumn c, KlyFoliageVec *out);
/* Rescatters the zone's foliage from its columns: instances whose cell
 * belongs to the zone are kept (zone-local); where no zone owns the cell
 * (ground below a column's lowest zone, a pond under the floor of a zone
 * at y = 0), the column's nearest zone takes them, as its HLOD does
 * (kly_terrain_column_hlod_zone). The zone's pinned instances stay (after
 * the scattered ones, in their order), and scattered instances of a type
 * with a clearance closer than that to one of them are dropped. Returns
 * the count of scattered instances. */
uint32_t kly_terrain_scatter_zone(KlyTerrain *t, KlyZoneKey zone);
/* The same for several zones, each column scattered once, on the job
 * system's workers when js is given (NULL: this thread). The result is the
 * same whatever the worker count. Returns the scattered total. */
uint32_t kly_terrain_scatter_zones(KlyTerrain *t, const KlyZoneKey *zones, uint32_t count, KlyJobSystem *js);
/* Instances stored for a zone (resident zones and zones read from files). */
const KlyFoliageInstance *kly_terrain_foliage(const KlyTerrain *t, KlyZoneKey zone, uint32_t *count);
void kly_terrain_set_foliage(KlyTerrain *t, KlyZoneKey zone, const KlyFoliageInstance *inst, uint32_t count);
/* Zones with foliage, sorted by key. */
uint32_t kly_terrain_foliage_zones(const KlyTerrain *t, KlyZoneKey *out, uint32_t cap);
uint32_t kly_terrain_foliage_revision(const KlyTerrain *t);
/* Whether foliage of this terrain sways (a wind blowing, a type with a
 * wind weight, instances stored): views draw its motion vectors then. */
bool kly_terrain_foliage_sways(const KlyTerrain *t);
/* The "foliage" zone section (registered on the world's project): per type
 * its scattered instances as `i` rows, pinned ones as `p` rows, in stored
 * order. */
void kly_terrain_foliage_write(const KlyFoliageInstance *inst, uint32_t count, const KlyTerrainSettings *s,
                               KlyKdlDoc *doc, KlyKdlNode *section);
bool kly_terrain_foliage_read(const KlyKdlNode *section, const KlyTerrainSettings *s, KlyFoliageVec *out,
                              KlyStrBuf *err);
/* Registers the "foliage" zone section on a project (once): written zones
 * get the foliage stored in their world's terrain, read zones set it.
 * hook->lookup finds the terrain of a world (NULL = the world has none).
 * Instances are stored quantised (centimetres, tenths of a degree,
 * percent), and set_foliage quantises too, so files round-trip exactly. */
typedef struct KlyTerrainSectionHook {
    KlyTerrain *(*lookup)(void *user, KlyWorld *w);
    void *user;
} KlyTerrainSectionHook;
/* `hook` is kept by pointer: it must outlive the project. */
bool kly_terrain_register_foliage_section(KlyProject *p, const KlyTerrainSectionHook *hook);
/* Foliage of a zone file's text ("foliage" section), any thread. */
bool kly_terrain_foliage_from_zone_text(const char *text, size_t len, const KlyTerrainSettings *s,
                                        KlyFoliageVec *out);

/* ---- meshes (CPU; shared by rendering, HLOD baking and tests) ---------------- */

/* Index list of one chunk drawn at `lod` (step 2^lod samples) with the
 * edges in `coarser_mask` (bit 0 -X, 1 +X, 2 -Z, 3 +Z) stitched to a
 * neighbour one level coarser. Indices address the chunk's (q+1)^2 vertex
 * grid, row-major. Quads split along (i, j)-(i+1, j+1), like physics. */
typedef KlyVec(uint32_t) KlyTerrainIndexVec;
void kly_terrain_chunk_indices(uint32_t chunk_quads, uint32_t lod, uint32_t coarser_mask, KlyTerrainIndexVec *out);
uint32_t kly_terrain_lod_count(uint32_t chunk_quads);

/* Per-chunk LOD for a camera at `camera` (world metres) over every
 * resident tile: level l + 1 beyond lod0_distance * 2^l, then relaxed so
 * neighbours (also across tile seams) differ by at most one level; mask
 * marks the edges whose neighbour is one level coarser. Output per tile,
 * sorted by column, chunks row-major. */
typedef struct KlyTerrainLodParams {
    float lod0_distance;      /* chunks closer than this draw at full detail; 0 = 2 chunk sizes */
    uint32_t max_lod;         /* clamp; 0 = no clamp */
} KlyTerrainLodParams;
typedef struct KlyTerrainLodTile {
    KlyTerrainColumn column;
    uint32_t chunks;          /* per side */
    uint8_t *lod;             /* chunks * chunks */
    uint8_t *mask;            /* coarser-neighbour edges per chunk */
} KlyTerrainLodTile;
typedef KlyVec(KlyTerrainLodTile) KlyTerrainLodVec;
void kly_terrain_select_lods(const KlyTerrain *t, KlyDVec3 camera, const KlyTerrainLodParams *p, KlyTerrainLodVec *out);
void kly_terrain_lods_free(KlyTerrainLodVec *v);

/* Vertex of a chunk: tile-local position and normal. */
typedef struct KlyTerrainVertex {
    float x, y, z;
    uint32_t normal;          /* octahedral snorm16x2 */
} KlyTerrainVertex;
/* (q+1)^2 vertices of chunk (cx, cz) of a tile, on the surface physics
 * collides with: each height is the sample's plus the layers' static
 * offsets (kly_terrain_set_offsets), the same float sum the heightfield
 * holds, and normals come from those heights. Normals use neighbouring
 * tiles where resident, so lighting is continuous across seams. */
void kly_terrain_chunk_vertices(const KlyTerrain *t, const KlyTerrainTile *tile, uint32_t cx, uint32_t cz,
                                KlyTerrainVertex *out);
uint32_t kly_terrain_oct_encode(KlyVec3 n);

/* A simplified mesh of a column for HLOD bakes: every 2^step_log2 samples,
 * triangles touching holes dropped, one submesh per dominant splat layer
 * (submesh.material = layer). Positions are relative to `origin`. */
typedef struct KlyTerrainMesh {
    KlyVec(KlyVec3) positions;
    KlyVec(KlyVec3) normals;
    KlyVec(KlyVec2) uvs;
    KlyVec(uint32_t) indices;
    uint32_t first_index[KLY_TERRAIN_MAX_LAYERS + 1]; /* per layer ranges into indices */
} KlyTerrainMesh;
void kly_terrain_mesh_from_data(const KlyTerrainTileData *d, KlyVec2 spacing, uint32_t step_log2, KlyVec3 origin,
                                KlyTerrainMesh *out);
void kly_terrain_mesh_free(KlyTerrainMesh *m);
/* The low mesh of a foliage shape (unit height, base at y = 0): its first
 * variant's last level of detail. */
void kly_foliage_shape_mesh(KlyFoliageShape shape, KlyTerrainMesh *out);
/* The same of one variant: what HLOD bakes place for an instance of it. */
void kly_foliage_shape_variant_mesh(KlyFoliageShape shape, uint32_t variant, KlyTerrainMesh *out);
/* The variant an instance of a type draws (0 for a type with a model): a
 * hash of its quantised position picks one, among a tree's young variants
 * when its scale is in the lowest fifth of the type's range, else among
 * the mature ones. The renderer and HLOD bakes agree on it. */
uint32_t kly_foliage_instance_variant(const KlyFoliageType *f, const KlyFoliageInstance *in);
/* The instance's pick among a model's variants (KlyFoliageMesh): any
 * number, taken modulo the variant count; the renderer and HLOD bakes
 * agree on it. */
uint32_t kly_foliage_instance_pick(const KlyFoliageInstance *in);
/* The instance's random number in [0, 1) (hue and value jitter, sway phase). */
float kly_foliage_instance_random(const KlyFoliageInstance *in);
/* Effective distances of a foliage type (KlyFoliageType.lod_distance,
 * max_distance, or the shape's defaults for its size): out[0], out[1] =
 * where levels 1 and 2 start, out[2] = the far distance. Returns how many
 * levels of detail its built-in shape has. */
uint32_t kly_foliage_type_distances(const KlyFoliageType *f, float out[3]);
/* The type's wind weight (KlyFoliageType.wind with the shape's default). */
float kly_foliage_type_wind(const KlyFoliageType *f);
/* The type's stem colour (KlyFoliageType.stem_color or the shape's). */
KlyVec4 kly_foliage_type_stem_color(const KlyFoliageType *f);
/* Whether a type grows as a tree (crowding and age apply): the built-in
 * tree shapes, and models at least 3 m tall at their largest. */
bool kly_foliage_type_is_tree(const KlyFoliageType *f);
/* Crowding and age of a zone's foliage (what the renderer draws; pure
 * functions of the instances). crowd[i] in 0..1: how much
 * neighbouring trees' crowns overlap this tree's (taller neighbours count
 * fully, shorter ones less): crowded crowns grow narrower and taller and
 * are shaded below. age[i] in 0..1: where its scale sits in its type's
 * range (0.5 without a range): older trees spread wider and darker.
 * Instances that aren't trees get 0 and 0.5. */
void kly_foliage_crowding(const KlyTerrainSettings *s, const KlyFoliageInstance *in, uint32_t n, float *crowd, float *age);

/* ---- HLOD (zone bakes, any thread) -------------------------------------------- */

/* Which zone of a column carries its terrain in HLOD bakes: the one owning
 * the cell at the tile's median height, else the column's zone nearest in
 * y (ties: lower y). 0 when the column has no zone. */
KlyZoneKey kly_terrain_column_hlod_zone(KlyWorld *w, KlyTerrainColumn c, double median_height);

/* Terrain and foliage of a zone in zone space for its level-0 HLOD bake:
 * columns read from files (they may not be resident), the zone text's
 * foliage section. Terrain heights include the static vertex offsets
 * (offsets may be NULL). Materials: one per splat layer, then one per
 * foliage type (built-in shapes as their last level of detail, in the
 * type's colour); types drawn from a model are listed in `models` instead.
 * Returns false when there is nothing to add. */
/* An instance of a foliage type drawn from a model, for the caller to
 * bake as that model placed by `transform` (zone space; the model's own
 * nodes on top). */
typedef struct KlyTerrainHlodModel {
    uint64_t model;
    KlyMat4 transform;
    uint32_t pick;  /* kly_foliage_instance_pick: the variant, modulo the model's count (kly_cooked_foliage_variants) */
} KlyTerrainHlodModel;
typedef struct KlyTerrainHlodPart {
    uint32_t type;
    uint32_t first, count;  /* of foliage.indices */
    int32_t texture;        /* KlyProcTexture, -1 = none */
    bool cutout;
    KlyVec4 color;          /* linear tint */
} KlyTerrainHlodPart;
typedef struct KlyTerrainHlod {
    KlyTerrainMesh terrain;                 /* materials 0..layer_count-1 */
    KlyTerrainMesh foliage;                 /* indices of type k: foliage_ranges[k]..[k+1] */
    uint32_t foliage_ranges[KLY_TERRAIN_MAX_FOLIAGE + 1];
    KlyVec4 colors[KLY_TERRAIN_MAX_LAYERS + KLY_TERRAIN_MAX_FOLIAGE];
    uint32_t material_count;
    KlyVec(KlyTerrainHlodModel) models;     /* instances of types with a mesh (and hlod), in type then stored order */
    /* the foliage by surface: built-in shapes at their card level, each
     * slot (cards, bark, canopy masses...) a part of foliage.indices with
     * its painterly texture (KlyProcTexture, -1 = none: a flat colour)
     * and its tint (the image times 2 times the tint is what the renderer
     * draws); `cutout` where the texture's alpha cuts the card out */
    KlyVec(KlyTerrainHlodPart) foliage_parts;
} KlyTerrainHlod;
/* A part's image for an HLOD atlas: its painterly texture (RGBA8 sRGB,
 * level 0) with the renderer's doubling folded in (linear, clamped), so
 * the image times the part's tint is what the renderer draws; false
 * without a texture. Free *rgba with kly_free. */
bool kly_terrain_hlod_part_image(const KlyTerrainHlodPart *p, uint8_t **rgba, uint32_t *width, uint32_t *height);
bool kly_terrain_hlod_zone(KlyWorld *w, const KlyTerrainSettings *s, const char *root, KlyZoneKey zone,
                           const char *zone_text, size_t zone_len, const KlyTerrainOffsets *offsets,
                           KlyTerrainHlod *out);
void kly_terrain_hlod_free(KlyTerrainHlod *h);

KLY_EXTERN_C_END

#endif
