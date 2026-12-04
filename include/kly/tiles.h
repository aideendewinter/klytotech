/* Klytotech — tilesets and the sparse 3D tile grid.
 *
 * Structures are built on a 3D grid of tiles. A tileset (`.ktiles`) defines
 * the pieces and the rules the WFC solver (kly/wfc.h) uses to fill the grid;
 * the building tools (kly/tilebuild.h) turn painted intent into solves, and
 * zone generators (kly/zonegen.h) run the same solver at runtime.
 *
 * Coordinates. Cells are int32 (x, y, z), Y up, right-handed. Faces are
 * numbered +X, -X, +Y, -Y, +Z, -Z (KLY_FACE_*); the opposite face is f ^ 1.
 *
 * Variants. A tile expands into variants: rotations around Y (1, 2 or 4
 * quarter turns) times an optional mirror. A variant's transform ("xform",
 * 3 bits) is r | m << 2 and means: mirror first (x -> -x) when m is set,
 * then rotate r quarter turns by the right-hand rule around +Y, which sends
 * +X -> -Z -> -X -> +Z -> +X. The mesh is drawn with the same transform.
 * Each layer holds at most 256 variants, so a solver domain is a bitset of
 * four uint64 words.
 *
 * Sockets. Every face of a tile carries a socket. Two variants may touch when
 * the sockets on their facing faces are compatible: same socket (unless the
 * socket says self=#false), a `compat` pair, or an `any` socket.
 *
 *  - Horizontal sockets (side faces) describe the face's profile as seen from
 *    outside the tile, looking at the face. A symmetric profile matches its
 *    partner directly. An asymmetric profile `edge` matches `edge'` (its
 *    mirror image): two identical faces pressed together are seen mirrored by
 *    each other, so a straight asymmetric wall piece is written
 *    `px="edge" nx="edge'"`. Rotation never changes a side profile (the
 *    viewer turns with the tile); mirroring flips every side profile.
 *  - Vertical sockets (top/bottom) describe the face's pattern seen from
 *    above, in the tile's own XZ frame, for both the top and the bottom face.
 *    The variant transform rotates/mirrors the pattern; top and bottom match
 *    when their world-frame orientations agree modulo the socket's symmetry
 *    class: `all` (any orientation), `rot2` (half-turn symmetric), `mirror`
 *    (symmetric under x -> -x), `axis` (both: e.g. a beam along X) or `none`.
 *    A face may name an authored orientation with a suffix: "beam@1".
 *
 * Layers. Structure, Opening, Trim and Decor are solved in that order and may
 * share a cell. A tile on a higher layer can require (`on`) or forbid
 * (`not-on`) particular tiles of a lower layer in the same cell, optionally
 * aligned (same xform): a door fits only an aligned wall-with-door-hole.
 * Higher-layer cells whose candidate set is empty simply stay empty.
 *
 * Intent. Tiles can carry tags, a corner rule (which of the 8 cell corners
 * are filled: the Townscaper dual-grid approach) and a connection mask (which
 * of the 8 horizontal neighbours a line piece links to). The building tools
 * attach matching intent to cells, which restricts the candidates; the solver
 * then picks among the survivors by weight. See KlyTileIntent in kly/wfc.h.
 *
 * Authoring states. Every placed tile is AUTO (owned by the solver), PINNED
 * (solver-chosen, then locked) or MANUAL (placed or overridden by the
 * designer, possibly against the rules). Grids, zone sections and undo
 * records carry the state with the tile (KlyTileState).
 *
 * Determinism: compiling a tileset depends only on its definition; writing
 * `.ktiles` and grid sections is byte-identical for identical content. */
#ifndef KLY_TILES_H
#define KLY_TILES_H

#include "base.h"
#include "kdl.h"
#include "math.h"
#include "mem.h"
#include "serial.h"

KLY_EXTERN_C_BEGIN

/* ---- coordinates -------------------------------------------------------- */

typedef enum KlyTileFace {
    KLY_FACE_PX,
    KLY_FACE_NX,
    KLY_FACE_PY,
    KLY_FACE_NY,
    KLY_FACE_PZ,
    KLY_FACE_NZ,
    KLY_TILE_FACE_COUNT,
} KlyTileFace;

static inline int32_t kly_face_dx(uint32_t f) { return f == KLY_FACE_PX ? 1 : f == KLY_FACE_NX ? -1 : 0; }
static inline int32_t kly_face_dy(uint32_t f) { return f == KLY_FACE_PY ? 1 : f == KLY_FACE_NY ? -1 : 0; }
static inline int32_t kly_face_dz(uint32_t f) { return f == KLY_FACE_PZ ? 1 : f == KLY_FACE_NZ ? -1 : 0; }
static inline uint32_t kly_face_opposite(uint32_t f) { return f ^ 1u; }
static inline bool kly_face_is_vertical(uint32_t f) { return f == KLY_FACE_PY || f == KLY_FACE_NY; }

/* Axis-aligned box of cells: min inclusive, max exclusive. */
typedef struct KlyCellBox {
    int32_t min[3];
    int32_t max[3];
} KlyCellBox;

static inline KlyCellBox kly_cell_box(int32_t x0, int32_t y0, int32_t z0, int32_t x1, int32_t y1, int32_t z1) {
    KlyCellBox b = { { x0, y0, z0 }, { x1, y1, z1 } };
    return b;
}
static inline bool kly_cell_box_empty(KlyCellBox b) {
    return b.max[0] <= b.min[0] || b.max[1] <= b.min[1] || b.max[2] <= b.min[2];
}
static inline uint64_t kly_cell_box_volume(KlyCellBox b) {
    if (kly_cell_box_empty(b)) return 0;
    return (uint64_t)(b.max[0] - b.min[0]) * (uint64_t)(b.max[1] - b.min[1]) * (uint64_t)(b.max[2] - b.min[2]);
}
static inline bool kly_cell_box_contains(KlyCellBox b, int32_t x, int32_t y, int32_t z) {
    return x >= b.min[0] && x < b.max[0] && y >= b.min[1] && y < b.max[1] && z >= b.min[2] && z < b.max[2];
}
static inline KlyCellBox kly_cell_box_expand(KlyCellBox b, int32_t m) {
    for (int i = 0; i < 3; ++i) { b.min[i] -= m; b.max[i] += m; }
    return b;
}
KlyCellBox kly_cell_box_union(KlyCellBox a, KlyCellBox b);
KlyCellBox kly_cell_box_intersect(KlyCellBox a, KlyCellBox b);
bool kly_cell_box_overlaps(KlyCellBox a, KlyCellBox b);

/* ---- variant transforms -------------------------------------------------- */

#define KLY_XFORM_ROT_MASK 0x03u
#define KLY_XFORM_MIRROR 0x04u
#define KLY_XFORM_MASK 0x07u
static inline uint8_t kly_xform(uint32_t rot, bool mirror) {
    return (uint8_t)((rot & 3u) | (mirror ? KLY_XFORM_MIRROR : 0u));
}
/* Where authored face `f` ends up under the transform. */
uint32_t kly_xform_face(uint32_t f, uint8_t xform);
/* Inverse transform: (xform_inverse ∘ xform) is the identity. */
uint8_t kly_xform_inverse(uint8_t xform);
/* Composition: apply b, then a. */
uint8_t kly_xform_compose(uint8_t a, uint8_t b);
/* Corner mask: bit (dx + 2*dz + 4*dy) set when corner (dx, dy, dz) is filled. */
uint8_t kly_xform_corners(uint8_t corners, uint8_t xform);
/* Horizontal connection mask over the 8 neighbours, ring order
 * +X, +X-Z, -Z, -X-Z, -X, -X+Z, +Z, +X+Z (a quarter turn adds 2). */
uint8_t kly_xform_connects(uint8_t connects, uint8_t xform);
#define KLY_CONNECT_PX 0x01u
#define KLY_CONNECT_PX_NZ 0x02u
#define KLY_CONNECT_NZ 0x04u
#define KLY_CONNECT_NX_NZ 0x08u
#define KLY_CONNECT_NX 0x10u
#define KLY_CONNECT_NX_PZ 0x20u
#define KLY_CONNECT_PZ 0x40u
#define KLY_CONNECT_PX_PZ 0x80u
/* Ring index (0..7) of a horizontal step (dx, dz) with |dx|,|dz| <= 1, or -1. */
int kly_connect_index(int32_t dx, int32_t dz);

/* ---- tile cells ---------------------------------------------------------- */

#define KLY_TILE_LAYER_COUNT 4
typedef enum KlyTileLayer {
    KLY_TILE_LAYER_STRUCTURE,
    KLY_TILE_LAYER_OPENING,
    KLY_TILE_LAYER_TRIM,
    KLY_TILE_LAYER_DECOR,
} KlyTileLayer;
const char *kly_tile_layer_name(uint32_t layer);
/* GUID of the entity a tile's spawn makes (KlyTileDef.spawn) at a tile cell
 * of a world's grid, on a layer: a hash of the world key, the cell and the
 * layer (never 0). Stable: saves and replays name these entities by it. */
uint64_t kly_tile_spawn_guid(const char *world_key, int32_t x, int32_t y, int32_t z, uint32_t layer);

#define KLY_TILE_NONE 0xFFFFu   /* no tile */
#define KLY_TILE_SOLVE 0xFFFEu  /* solver input only: "fill this cell" */

/* Authoring state of a placed tile, kept in the top two bits of
 * KlyTileCell.xform. AUTO tiles belong to the solver and are re-solved when
 * their intent changes or a neighbour makes them incompatible. PINNED tiles
 * were chosen by the solver and then locked; MANUAL tiles were placed (or
 * overridden) by the designer, may break socket and constraint rules, and
 * are never changed by the solver. The pinned bit keeps its historical
 * value, so zone data written before the manual state existed reads back
 * unchanged. State 3 is invalid. */
typedef enum KlyTileState {
    KLY_TILE_STATE_AUTO = 0,
    KLY_TILE_STATE_MANUAL = 1,
    KLY_TILE_STATE_PINNED = 2,
} KlyTileState;
#define KLY_TILE_STATE_SHIFT 6u
#define KLY_TILE_STATE_BITS 0xC0u
#define KLY_TILE_MANUAL 0x40u   /* xform bits of KLY_TILE_STATE_MANUAL */
#define KLY_TILE_PINNED 0x80u   /* xform bits of KLY_TILE_STATE_PINNED */
const char *kly_tile_state_name(uint32_t state);

/* One layer of one cell: 3 bytes of payload (tile index, xform | state). */
typedef struct KlyTileCell {
    uint16_t tile;
    uint8_t xform;
} KlyTileCell;

static inline KlyTileCell kly_tile_cell(uint16_t tile, uint8_t xform) {
    KlyTileCell c = { tile, xform };
    return c;
}
static inline bool kly_tile_cell_eq(KlyTileCell a, KlyTileCell b) { return a.tile == b.tile && a.xform == b.xform; }
#define KLY_TILE_CELL_NONE ((KlyTileCell){ KLY_TILE_NONE, 0 })
static inline KlyTileState kly_tile_cell_state(KlyTileCell c) {
    return (KlyTileState)((c.xform & KLY_TILE_STATE_BITS) >> KLY_TILE_STATE_SHIFT);
}
static inline KlyTileCell kly_tile_cell_with_state(KlyTileCell c, KlyTileState s) {
    c.xform = (uint8_t)((c.xform & KLY_XFORM_MASK) | (((uint32_t)s << KLY_TILE_STATE_SHIFT) & KLY_TILE_STATE_BITS));
    return c;
}
/* The variant alone (tile and transform, state cleared). */
static inline KlyTileCell kly_tile_cell_variant(KlyTileCell c) { return kly_tile_cell(c.tile, c.xform & KLY_XFORM_MASK); }
/* Locked tiles (pinned or manual) are fixed constraints the solver keeps. */
static inline bool kly_tile_cell_locked(KlyTileCell c) {
    return c.tile < KLY_TILE_SOLVE && (c.xform & KLY_TILE_STATE_BITS) != 0;
}

/* ---- tileset model ------------------------------------------------------- */

typedef enum KlySocketSymmetry {
    /* horizontal sockets */
    KLY_SOCKET_SYMMETRIC,
    KLY_SOCKET_ASYMMETRIC,
    /* vertical sockets */
    KLY_SOCKET_SYM_ALL,
    KLY_SOCKET_SYM_ROT2,
    KLY_SOCKET_SYM_MIRROR,
    KLY_SOCKET_SYM_AXIS,
    KLY_SOCKET_SYM_NONE,
} KlySocketSymmetry;

typedef struct KlySocketDef {
    char *name;
    bool vertical;      /* used on top/bottom faces */
    uint8_t symmetry;   /* KlySocketSymmetry */
    bool self;          /* compatible with itself (default true) */
    bool any;           /* compatible with every socket on the same axis */
    uint32_t line;      /* source line when parsed, else 0 */
} KlySocketDef;

/* A face's socket plus its authored orientation: for horizontal sockets
 * bit 0 = mirrored profile ("edge'"); for vertical sockets an xform. */
typedef struct KlySocketRef {
    uint16_t socket;
    uint8_t orient;
} KlySocketRef;

typedef struct KlySocketPair {
    uint16_t a, b;
} KlySocketPair;

typedef enum KlyTileFlags {
    KLY_TILE_GROUNDED = 1u << 0,      /* needs a supporting tile (or the ground) below */
    KLY_TILE_EXTERIOR_ONLY = 1u << 1, /* only in cells the intent marks exterior */
    KLY_TILE_EMPTY = 1u << 2,         /* air: never supports a grounded tile */
} KlyTileFlags;

typedef enum KlyCornerRule {
    KLY_CORNERS_NONE,  /* not usable where the intent gives a corner mask */
    KLY_CORNERS_MASK,  /* matches exactly this (transformed) mask */
    KLY_CORNERS_ANY,   /* matches every mask */
} KlyCornerRule;

typedef KlyVec(uint32_t) KlyTileIndexList;

typedef struct KlyTileDef {
    char *name;
    char *mesh;            /* asset reference, or NULL for an empty tile */
    char *material;        /* shader-graph material (.kmat asset reference) drawn on the whole mesh; NULL = the mesh's own */
    uint32_t weight;       /* per variant; 0 = never chosen unless forced */
    uint8_t layer;         /* KlyTileLayer */
    uint8_t rotations;     /* 1, 2 or 4 */
    bool mirror;           /* add mirrored variants */
    KlySocketRef faces[KLY_TILE_FACE_COUNT];
    uint32_t tags;         /* bit i = tileset tag i */
    uint32_t flags;        /* KlyTileFlags */
    uint8_t corner_rule;   /* KlyCornerRule */
    uint8_t corners;
    bool has_connects;
    uint8_t connects;
    bool has_height;       /* allowed y band, relative to the solve's ground_y */
    int32_t height_min, height_max;
    uint32_t max_count;    /* 0 = unlimited; per solve region */
    /* must neighbour one of these tiles through one of the faces in needs_faces */
    KlyTileIndexList needs;
    uint8_t needs_faces;   /* bit per KlyTileFace */
    /* cross-layer: only on (or never on) these tiles of host_layer, same cell */
    int8_t host_layer;     /* -1 = no host rule */
    bool host_align;       /* host variant must have the same xform */
    KlyTileIndexList host;
    KlyTileIndexList not_host;
    /* An entity every placed tile of this kind brings with it (a door's
     * collision box and door component): the KDL text of the tile's
     * `spawn` node, NULL = none. Not part of solving (the hash ignores it).
     *
     *   spawn name="door" {
     *       offset 0.0 1.5 0.0          // from the tile's origin (bottom centre), turned with the tile
     *       KlyRigidBody motion=1       // then components, as in a zone file
     *       KlyCollider type=1 { half_extents 0.5 1.3 0.1; }
     *       JacDoor radius=3.0          // a game module's component, when it is loaded
     *   }
     *
     * The runtime spawns it when the tile's zone is instantiated (and
     * despawns it with the zone): GUID from the world, the tile cell and
     * the layer (kly_tile_spawn_guid), so saves and replays find it. */
    char *spawn;
    uint32_t line;         /* source line when parsed, else 0 (for messages) */
} KlyTileDef;

typedef KlyVec(KlySocketDef) KlySocketDefList;
typedef KlyVec(KlySocketPair) KlySocketPairList;
typedef KlyVec(KlyTileDef) KlyTileDefList;

#define KLY_TILE_MAX_TAGS 32
#define KLY_TILE_MAX_VARIANTS 256

typedef struct KlyTilesetCompiled KlyTilesetCompiled;

typedef struct KlyTileset {
    char *name;
    uint32_t version;
    double grid[3];             /* grid unit in metres (X, Y, Z) */
    KlySocketDefList sockets;
    KlySocketPairList compat;
    char *tags[KLY_TILE_MAX_TAGS];
    uint32_t tag_count;
    KlyTileDefList tiles;
    KlyTilesetCompiled *compiled; /* built by kly_tileset_compile */
} KlyTileset;

typedef struct KlyTilesetError {
    char msg[256];
    uint32_t line;     /* 0 when not tied to a source line */
} KlyTilesetError;

void kly_tileset_init(KlyTileset *ts, const char *name);
void kly_tileset_free(KlyTileset *ts);
/* Deep copy (not compiled). */
void kly_tileset_copy(KlyTileset *dst, const KlyTileset *src);

/* Building in code. Names are copied. Returned pointers are valid until the
 * next add of the same kind. */
int32_t kly_tileset_add_socket(KlyTileset *ts, const char *name, bool vertical, KlySocketSymmetry sym);
void kly_tileset_add_compat(KlyTileset *ts, uint32_t a, uint32_t b);
int32_t kly_tileset_tag(KlyTileset *ts, const char *name); /* finds or adds; -1 when full */
KlyTileDef *kly_tileset_add_tile(KlyTileset *ts, const char *name, uint32_t layer);
int32_t kly_tileset_find_socket(const KlyTileset *ts, const char *name);
int32_t kly_tileset_find_tile(const KlyTileset *ts, const char *name);
int32_t kly_tileset_find_tag(const KlyTileset *ts, const char *name);
static inline uint32_t kly_tileset_tag_bit(const KlyTileset *ts, const char *name) {
    int32_t t = kly_tileset_find_tag(ts, name);
    return t < 0 ? 0u : 1u << t;
}

/* Validates the definition and expands variants and adjacency tables. Must be
 * called after any edit and before solving. */
bool kly_tileset_compile(KlyTileset *ts, KlyTilesetError *err);
bool kly_tileset_is_compiled(const KlyTileset *ts);
/* Hash of the definition (changes whenever solving could change). */
uint64_t kly_tileset_hash(const KlyTileset *ts);

/* Most tiles per world cell along an axis. World cell coordinates span
 * +-2^20, so tile coordinates (cell * tiles per cell) then stay well inside
 * int32. `.ktiles` grid units below 1/KLY_TILES_PER_CELL_MAX m are rejected
 * at parse time (cells are at least 1 m). */
#define KLY_TILES_PER_CELL_MAX 1024

/* The grid unit must divide the cell size evenly on every axis, at most
 * KLY_TILES_PER_CELL_MAX times. */
bool kly_tileset_check_grid(const KlyTileset *ts, const double cell_size[3], KlyTilesetError *err);
/* Tiles per cell on each axis for a world cell size; false (with err) when
 * kly_tileset_check_grid fails. */
bool kly_tileset_tiles_per_cell(const KlyTileset *ts, const double cell_size[3], int32_t out[3],
                                KlyTilesetError *err);

/* ---- compiled variants ---------------------------------------------------- */

typedef struct KlyTileVariant {
    uint16_t tile;
    uint8_t xform;
    uint32_t weight;
    KlySocketRef faces[KLY_TILE_FACE_COUNT]; /* world-frame sockets after the xform */
    uint8_t corners;
    uint8_t connects;
} KlyTileVariant;

uint32_t kly_tileset_variant_count(const KlyTileset *ts, uint32_t layer);
const KlyTileVariant *kly_tileset_variant(const KlyTileset *ts, uint32_t layer, uint32_t index);
/* Layer-local variant index of (tile, xform), or -1. The state bits are ignored. */
int32_t kly_tileset_find_variant(const KlyTileset *ts, KlyTileCell cell);
/* May variant a sit next to variant b across a's face `face`? Same layer. */
bool kly_tileset_compatible(const KlyTileset *ts, uint32_t layer, uint32_t a, uint32_t face, uint32_t b);

/* ---- .ktiles text format -------------------------------------------------
 *
 *   tileset "interior" version=1 {
 *       grid 2.0 3.0 2.0
 *       tags "wall" "floor"
 *       socket "W"                              // horizontal, symmetric
 *       socket "edge" symmetry="asymmetric"
 *       socket "v" vertical=#true               // symmetry="all" by default
 *       compat "S" "F"
 *       tile "wall" layer="structure" mesh="kit/wall.glb" weight=10 rotations=2 {
 *                                               // material="kit/brick.kmat" draws the mesh with a .kmat
 *           faces px="W" nx="W" pz="S" nz="S" top="v" bottom="v"
 *           tags "wall"
 *           corners "1111/0000"                 // bottom 4 then top 4, bit order
 *           connects "px" "nx"
 *           grounded; exterior-only; empty
 *           height min=0 max=3
 *           max-count 4
 *           needs "door" faces="horizontal"
 *           on "structure" "wall_door" align=#true
 *           not-on "structure" "wall_door"
 *       }
 *   }
 *
 * `faces` also accepts `sides=` (all four horizontal faces). Unknown nodes
 * and properties are errors, reported with their line. ts is initialised by
 * the call (free it afterwards even on failure); the result is compiled. */
bool kly_tileset_parse(KlyTileset *ts, KlyStr text, KlyTilesetError *err);
bool kly_tileset_load(KlyTileset *ts, const char *path, KlyTilesetError *err);
/* Canonical text: same tileset, same bytes. */
void kly_tileset_write(const KlyTileset *ts, KlyStrBuf *out);
bool kly_tileset_save(const KlyTileset *ts, const char *path);

/* A tiny built-in interior kit (walls, corners, junctions, wall with door
 * hole, window wall, floor, ceiling, air, outside, and a door on the Opening
 * layer) with the tags the Room tool uses. Already compiled. */
const char *kly_tileset_example_text(void);
bool kly_tileset_load_example(KlyTileset *ts);

/* ---- sparse tile grid ----------------------------------------------------
 * Chunked (16^3 cells) and sparse: memory follows content. Each layer of a
 * chunk is allocated on first write and freed when it empties. */

typedef struct KlyTileGrid KlyTileGrid;

KlyTileGrid *kly_tile_grid_create(void);
void kly_tile_grid_destroy(KlyTileGrid *g);
void kly_tile_grid_clear(KlyTileGrid *g);
KlyTileCell kly_tile_grid_get(const KlyTileGrid *g, int32_t x, int32_t y, int32_t z, uint32_t layer);
/* Setting KLY_TILE_NONE removes the tile. Returns true if the cell changed. */
bool kly_tile_grid_set(KlyTileGrid *g, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c);
uint64_t kly_tile_grid_count(const KlyTileGrid *g);  /* non-empty (cell, layer) entries */
/* Bounds of all content; false when empty. */
bool kly_tile_grid_bounds(const KlyTileGrid *g, KlyCellBox *out);
/* Hash of content inside box, in cell order (for determinism tests). */
uint64_t kly_tile_grid_hash(const KlyTileGrid *g, KlyCellBox box);
/* Copies every entry inside box from src into dst. */
void kly_tile_grid_copy_box(KlyTileGrid *dst, const KlyTileGrid *src, KlyCellBox box);

typedef void (*KlyTileGridVisitFn)(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c);
/* Visits non-empty entries inside box in a fixed order: layer, y, z, x. */
void kly_tile_grid_visit(const KlyTileGrid *g, KlyCellBox box, KlyTileGridVisitFn fn, void *user);

/* Checks every pair of face-adjacent tiles inside box (and with the cells
 * just outside it) against the tileset; returns the number of violations and
 * optionally records the offending cells. Upper layers are checked against
 * their host rules too. */
typedef KlyVec(KlyIVec3) KlyIVec3List;
uint32_t kly_tile_grid_validate(const KlyTileGrid *g, const KlyTileset *ts, KlyCellBox box, KlyIVec3List *bad);

/* Detailed validation. `rules` selects what is checked: VARIANT, SOCKET and
 * HOST are what kly_tile_grid_validate checks; GROUNDED (a grounded tile
 * above ground_y needs a tile below it on its layer) and NEEDS (must-
 * neighbour rules) complete the solver's local constraints. Each violation
 * names the tile it disagrees with and its cause: OVERRIDE when a manual
 * tile takes part (a designer override broke the rule on purpose), SOLVER
 * otherwise (stale or inconsistent solver output). Height bands and max
 * counts are properties of a solve, not of a placement, and are not checked. */
typedef enum KlyTileRule {
    KLY_RULE_VARIANT = 1u << 0,   /* not a variant of this layer */
    KLY_RULE_SOCKET = 1u << 1,
    KLY_RULE_HOST = 1u << 2,
    KLY_RULE_GROUNDED = 1u << 3,
    KLY_RULE_NEEDS = 1u << 4,
} KlyTileRule;
#define KLY_RULES_BASIC (KLY_RULE_VARIANT | KLY_RULE_SOCKET | KLY_RULE_HOST)
#define KLY_RULES_ALL 0x1Fu

typedef enum KlyTileCause {
    KLY_CAUSE_SOLVER,
    KLY_CAUSE_OVERRIDE,
} KlyTileCause;

typedef struct KlyTileViolation {
    KlyIVec3 cell;
    uint32_t layer;
    KlyIVec3 other;        /* the tile it disagrees with; == cell for VARIANT, GROUNDED, NEEDS */
    uint32_t other_layer;
    uint8_t rule;          /* one KlyTileRule bit */
    uint8_t face;          /* SOCKET: the face of cell that touches other */
    uint8_t cause;         /* KlyTileCause */
} KlyTileViolation;
typedef KlyVec(KlyTileViolation) KlyTileViolationList;

/* One violation per offending (cell, layer) entry (the first rule that
 * fails), in (layer, y, z, x) order; returns their number. */
uint32_t kly_tile_grid_validate_ex(const KlyTileGrid *g, const KlyTileset *ts, KlyCellBox box, uint32_t rules,
                                   int32_t ground_y, KlyTileViolationList *out);
/* Checks a single entry. False (and *out filled) when it breaks a rule;
 * empty cells are always consistent. */
bool kly_tile_grid_check_cell(const KlyTileGrid *g, const KlyTileset *ts, int32_t x, int32_t y, int32_t z,
                              uint32_t layer, uint32_t rules, int32_t ground_y, KlyTileViolation *out);

/* ---- zone sections ---------------------------------------------------------
 * A zone file stores the tiles its zone owns. Ownership comes from the
 * caller: a cell -> owner callback compared with owner_key (NULL = every cell
 * in the box). Tiles are stored by tile name, so reordering a tileset never
 * breaks saved zones.
 *
 *   tiles tileset="interior" version=1 {
 *       layer "structure" {
 *           row x=0 y=0 z=0 "wall_corner@1" "wall*3" "-" "wall_t@2!"
 *       }
 *   }
 *
 * A row runs along +X; "-" is an empty cell, "@r" a rotation, "m" a mirror,
 * "!" pinned, "+" manual, "*n" a repeat count; no suffix means auto. Rows are
 * sorted by (y, z, x).
 *
 * Sections are stored solves: they hold the final tiles with their
 * authoring states, and reading one never runs the solver. A section may
 * also carry the building tools' intent (an `intent` child, see
 * kly_tile_build_section_write_kdl in kly/tilebuild.h); these grid-only
 * functions write none and skip it when reading. The binary sidecar is
 * version 3: the version 2 layout followed by a length-prefixed intent
 * block (empty here). Versions 1 (no manual state) and 2 (no intent block)
 * still read. */

typedef uint64_t (*KlyTileOwnerFn)(void *user, int32_t x, int32_t y, int32_t z);

typedef struct KlyTileSection {
    KlyCellBox box;
    KlyTileOwnerFn owner;   /* NULL: everything inside box */
    void *owner_user;
    uint64_t owner_key;
} KlyTileSection;

/* Appends a `tiles` node under parent. */
KlyKdlNode *kly_tile_section_write_kdl(const KlyTileGrid *g, const KlyTileset *ts, const KlyTileSection *s,
                                       KlyKdlDoc *doc, KlyKdlNode *parent);
/* Reads a `tiles` node into g (existing cells elsewhere are kept). */
bool kly_tile_section_read_kdl(KlyTileGrid *g, const KlyTileset *ts, const KlyKdlNode *node, KlyTilesetError *err);
/* Compact binary sidecar with the same content. */
void kly_tile_section_write_bin(const KlyTileGrid *g, const KlyTileset *ts, const KlyTileSection *s,
                                KlyBinWriter *w);
bool kly_tile_section_read_bin(KlyTileGrid *g, const KlyTileset *ts, KlyBinReader *r, KlyTilesetError *err);

KLY_EXTERN_C_END

#endif
