/* Klytotech — wave function collapse solver.
 *
 * Fills a box of cells with tile variants from a compiled tileset (kly/tiles.h)
 * so that every pair of facing sockets is compatible and every constraint
 * holds. Layers are solved in order; each layer is lowest-entropy-first
 * collapse with queue-based propagation over 256-bit domains, using
 * precomputed per-direction propagator tables.
 *
 * Determinism. Selection uses integer weights and KlyRng only. Entropy is the
 * domain size, ties broken by a hash of (seed, cell), then cell index, so the
 * same tileset, seed and inputs give the same result everywhere. Nothing
 * depends on timing, allocation addresses or thread count.
 *
 * Contradictions. The solver backtracks a bounded number of times, then
 * restarts locally (resets a cube of growing radius around the failure while
 * keeping the rest), and if that fails too it marks the cell failed, leaves it
 * empty and finishes the rest. Failed cells are reported in KlyWfcResult.
 *
 * Incremental solves. Cells in the box can be fixed (any tile value) or free
 * (KLY_TILE_NONE: no tile, unconstrained); cells just outside the box are
 * read through a callback and act as fixed boundary conditions. Locked tiles
 * (pinned or manual, kly/tiles.h) are just fixed cells. Solved cells come
 * out in the AUTO state.
 *
 * Zones. Runtime generation solves zone seams before interiors with seeds
 * derived from the keys on both sides, so a zone's tiles never depend on
 * which neighbour generated first (KlyWfcLattice). */
#ifndef KLY_WFC_H
#define KLY_WFC_H

#include "job.h"
#include "rng.h"
#include "tiles.h"

KLY_EXTERN_C_BEGIN

/* ---- intent -----------------------------------------------------------------
 * What the designer (or a generator) wants in a cell. Applied per layer:
 *  - tags: if the cell's tags overlap the tags used by the layer's tiles,
 *    only tiles carrying one of those tags are allowed;
 *  - corners: when HAS_CORNERS and the layer has corner rules, only tiles
 *    whose transformed corner mask equals it (or corners="any");
 *  - connects: likewise for line connection masks;
 *  - EXTERIOR: required by exterior-only tiles. */

typedef enum KlyTileIntentFlags {
    KLY_INTENT_PRESENT = 1u << 0,     /* the cell is part of the build */
    KLY_INTENT_HAS_CORNERS = 1u << 1,
    KLY_INTENT_HAS_CONNECTS = 1u << 2,
    KLY_INTENT_EXTERIOR = 1u << 3,
} KlyTileIntentFlags;

typedef struct KlyTileIntent {
    uint32_t tags;
    uint8_t corners;
    uint8_t connects;
    uint8_t flags;
} KlyTileIntent;

/* ---- problem -------------------------------------------------------------- */

/* Value of a cell just outside the box (fixed boundary), or KLY_TILE_NONE. */
typedef KlyTileCell (*KlyWfcOutsideFn)(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer);

typedef struct KlyWfcProblem {
    const KlyTileset *ts;          /* compiled */
    KlyCellBox box;
    /* Per layer, per cell (index ((y * size_z) + z) * size_x + x, relative to
     * box.min): KLY_TILE_SOLVE to solve, KLY_TILE_NONE for a free cell, or a
     * fixed value. Overwritten with the result. Layers with cells == NULL are
     * not touched (treated as empty when a higher layer looks for hosts). */
    KlyTileCell *cells[KLY_TILE_LAYER_COUNT];
    const KlyTileIntent *intents;  /* optional, per cell */
    KlyWfcOutsideFn outside;       /* optional */
    void *outside_user;
    int32_t ground_y;              /* lowest walkable row: y <= ground_y rests on the ground */
    uint64_t seed;
    uint32_t max_backtracks;       /* 0 = default (256) */
    /* Local restarts allowed before a cell is reported failed (0 = 6). The
     * restart radius starts at 2 and doubles with every restart since the
     * last reported failure, so repeated trouble in one area widens the reset. */
    uint32_t max_restarts;
} KlyWfcProblem;

static inline uint32_t kly_wfc_cell_index(KlyCellBox b, int32_t x, int32_t y, int32_t z) {
    uint32_t sx = (uint32_t)(b.max[0] - b.min[0]), sz = (uint32_t)(b.max[2] - b.min[2]);
    return ((uint32_t)(y - b.min[1]) * sz + (uint32_t)(z - b.min[2])) * sx + (uint32_t)(x - b.min[0]);
}

typedef struct KlyWfcFailure {
    KlyIVec3 cell;
    uint32_t layer;
} KlyWfcFailure;
typedef KlyVec(KlyWfcFailure) KlyWfcFailureList;

typedef struct KlyWfcResult {
    bool ok;                      /* no failed cells */
    uint32_t decisions;
    uint32_t backtracks;
    uint32_t restarts;
    KlyWfcFailureList failures;   /* sorted by (layer, y, z, x) */
} KlyWfcResult;

void kly_wfc_result_free(KlyWfcResult *r);

/* A solver holds scratch memory reused across solves (no allocation in the
 * inner loops). Not thread-safe: use one per thread. */
typedef struct KlyWfc KlyWfc;
KlyWfc *kly_wfc_create(void);
void kly_wfc_destroy(KlyWfc *w);
/* Returns r->ok. r is reset first. */
bool kly_wfc_solve(KlyWfc *w, const KlyWfcProblem *p, KlyWfcResult *r);
/* Number of kly_wfc_solve calls so far in this process, on every thread
 * (instrumentation for tests and the editor's solve status). */
uint64_t kly_wfc_solve_count(void);

/* Convenience: solves the cells of box that have an intent (cells without one
 * are left alone and act as fixed boundary), reading neighbours and locked
 * tiles from the grid and writing the result back. */
typedef void (*KlyWfcIntentFn)(void *user, int32_t x, int32_t y, int32_t z, KlyTileIntent *out);
typedef struct KlyWfcGridSolve {
    KlyCellBox box;
    uint64_t seed;
    int32_t ground_y;
    KlyWfcIntentFn intent;         /* NULL: solve every unlocked cell of box */
    void *intent_user;
} KlyWfcGridSolve;
bool kly_wfc_solve_grid(KlyWfc *w, const KlyTileset *ts, KlyTileGrid *g, const KlyWfcGridSolve *s,
                        KlyWfcResult *r);

/* ---- seeds ------------------------------------------------------------------ */

/* Seed for a solve region: base seed hashed with the box. */
uint64_t kly_wfc_region_seed(uint64_t base, KlyCellBox box);
/* Zone seed: world seed hashed with the zone key. */
uint64_t kly_wfc_zone_seed(uint64_t world_seed, uint64_t zone_key);
/* Seam seed from the keys of every zone touching the seam, independent of
 * their order, plus a seam id that tells apart seams between the same zones. */
uint64_t kly_wfc_seam_seed(uint64_t world_seed, const uint64_t *keys, uint32_t count, uint64_t seam_id);

/* ---- order-independent zone generation ----------------------------------------
 * The world is a lattice of blocks of cell_tiles tiles (a zone owns one or
 * more blocks). Every tile belongs to exactly one seam element: tiles within
 * one tile of a block boundary on k axes belong to a vertex (k = 3, a 2x2x2
 * block), edge (k = 2), face (k = 1) or the block interior (k = 0). Elements
 * are solved from k = 3 down to 0, each with the already solved higher-k
 * elements around it fixed and everything else free, seeded from the keys of
 * the blocks it touches. An element therefore depends only on the tileset,
 * the world seed, those keys and the intent function, never on which block
 * is generated first, and neighbouring blocks agree on their shared seams. */

typedef uint64_t (*KlyWfcBlockKeyFn)(void *user, int32_t bx, int32_t by, int32_t bz);

typedef struct KlyWfcLattice {
    const KlyTileset *ts;          /* compiled */
    int32_t block_tiles[3];        /* tiles per block on each axis, >= 3 */
    uint64_t world_seed;
    KlyWfcBlockKeyFn key;          /* zone key of the block (multi-block zones repeat it) */
    void *key_user;
    /* Optional intent. Must be a pure function of the tile coordinate so both
     * sides of a seam see the same input. */
    KlyWfcIntentFn intent;
    void *intent_user;
    int32_t ground_y;
} KlyWfcLattice;

/* Generates block (bx, by, bz) and writes exactly its own tiles into out. */
bool kly_wfc_lattice_solve(KlyWfc *w, const KlyWfcLattice *l, int32_t bx, int32_t by, int32_t bz, KlyTileGrid *out,
                           KlyWfcResult *r);
/* Tile box of a block. */
KlyCellBox kly_wfc_lattice_block_box(const KlyWfcLattice *l, int32_t bx, int32_t by, int32_t bz);

/* ---- tileset test bench ------------------------------------------------------ */

typedef struct KlyTilesetBenchDesc {
    int32_t size[3];        /* volume to solve, default 8 x 4 x 8 */
    uint32_t runs;          /* seeds to try, default 32 */
    uint64_t seed;
    uint32_t layer_mask;    /* layers to report on, 0 = all */
} KlyTilesetBenchDesc;

typedef struct KlyTilesetBenchReport {
    uint32_t runs;
    uint32_t failed_runs;          /* runs with at least one failed cell */
    uint32_t failed_cells;
    uint32_t backtracks, restarts;
    double contradiction_rate;     /* failed_runs / runs (reporting only) */
    KlyVec(uint64_t) placed;       /* per tile: times placed */
    KlyTileIndexList never_placed; /* tiles never placed in any run */
    KlyTileIndexList unmatched_sockets; /* sockets used on a face with no possible partner */
    uint64_t total_ns;             /* wall time (reporting only) */
} KlyTilesetBenchReport;

bool kly_tileset_bench(const KlyTileset *ts, const KlyTilesetBenchDesc *desc, KlyTilesetBenchReport *out);
void kly_tileset_bench_report_free(KlyTilesetBenchReport *r);
/* Static analysis only (no solving): sockets with no partner. */
void kly_tileset_unmatched_sockets(const KlyTileset *ts, KlyTileIndexList *out);

/* ---- learn from example -------------------------------------------------------
 * Infers sockets for one layer from a hand-built sample: every observed pair
 * of touching faces becomes compatible, faces with identical partner sets
 * share a socket (named "L0", "L1", ... in first-seen order) and faces never
 * seen touching anything get the socket "unmatched". Learned sockets are
 * symmetric (horizontal) or orientation-free (vertical); the designer refines
 * them afterwards. Other layers and tile properties are copied from kit.
 * out is initialised by the call and compiled. */
bool kly_tileset_learn(KlyTileset *out, const KlyTileset *kit, const KlyTileGrid *sample, KlyCellBox box,
                       uint32_t layer, KlyTilesetError *err);

KLY_EXTERN_C_END

#endif
