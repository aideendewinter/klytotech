/* Klytotech — building with tilemaps (Townscaper / Tiny Glade style).
 *
 * Designers paint intent, the solver picks tiles. A KlyTileBuild ties a
 * compiled tileset to a tile grid and keeps the intent layers the tools edit:
 *
 *  - Paint / Erase set voxels of a paint grid. Tile cells sit on the dual
 *    grid: tile cell (x, y, z) has the eight paint voxels (x..x+1, y..y+1,
 *    z..z+1) as its corners, so its corner mask (bit dx + 2*dz + 4*dy) says
 *    which are filled and the tileset's corner rules pick the shell piece.
 *  - Room drags out room volumes (walls included). The outer ring of a room
 *    becomes walls (shared where rooms overlap), the bottom row floors, the
 *    top row ceilings, a ring outside becomes "outside" air, and doors are
 *    added in shared walls until every room is reachable from the first.
 *  - Line lays a wall, fence or path along a polyline, using diagonal and
 *    curve pieces (connection masks) when the tileset has them, otherwise a
 *    four-connected staircase.
 *  - Pin locks a solved tile or replaces it with a chosen variant; pinned
 *    tiles are fixed constraints.
 *  - Reroll re-solves a region with a new seed.
 *
 * Every edit marks its cells dirty; a solve re-solves the dirty cells plus a
 * margin (default 2) with everything else fixed. Solves can run on a job
 * system: all regions are snapshotted when submitted and their results are
 * applied in region order, so the final grid is the same whatever the thread
 * timing (and the same as a synchronous solve). Tools called while a solve is
 * in flight first apply it.
 *
 * Undo: each tool records what it changed (voxels, line/manual intents, room
 * list, tiles) into an optional KlyTileChanges, which can be undone/redone.
 *
 * Intent layers and the dirty tracker pack cell coordinates into 21 signed
 * bits per axis, so builds cover cells in [-2^20, 2^20) (the tile grid itself
 * is not limited this way). */
#ifndef KLY_TILEBUILD_H
#define KLY_TILEBUILD_H

#include "wfc.h"

KLY_EXTERN_C_BEGIN

/* ---- dirty region tracker ---------------------------------------------------- */

typedef KlyVec(KlyCellBox) KlyCellBoxList;

typedef struct KlyTileDirty {
    KlyMap cells;          /* packed cell -> 1, insertion ordered */
} KlyTileDirty;

void kly_tile_dirty_free(KlyTileDirty *d);
void kly_tile_dirty_add(KlyTileDirty *d, int32_t x, int32_t y, int32_t z);
void kly_tile_dirty_add_box(KlyTileDirty *d, KlyCellBox b);
bool kly_tile_dirty_has(const KlyTileDirty *d, int32_t x, int32_t y, int32_t z);
static inline bool kly_tile_dirty_empty(const KlyTileDirty *d) { return d->cells.count == 0; }
static inline void kly_tile_dirty_clear(KlyTileDirty *d) { kly_map_clear(&d->cells); }
/* Solve regions: dirty cells grown by margin, merged until no two regions are
 * within one cell of each other (so one region's result never feeds
 * another's boundary), sorted by min corner. Does not clear. */
void kly_tile_dirty_regions(const KlyTileDirty *d, int32_t margin, KlyCellBoxList *out);

/* ---- change sets ---------------------------------------------------------------- */

typedef enum KlyIntentSource {
    KLY_INTENT_SRC_MANUAL,
    KLY_INTENT_SRC_LINE,
    KLY_INTENT_SRC_COUNT,
} KlyIntentSource;

typedef struct KlyTileChange {
    KlyIVec3 cell;
    uint32_t layer;
    KlyTileCell before, after;
} KlyTileChange;

typedef struct KlyVoxelChange {
    KlyIVec3 cell;
    uint8_t before, after;
} KlyVoxelChange;

typedef struct KlyIntentChange {
    KlyIVec3 cell;
    uint32_t source;          /* KlyIntentSource */
    KlyTileIntent before, after; /* flags == 0: absent */
} KlyIntentChange;

typedef struct KlyRoomChange {
    uint32_t id;
    KlyCellBox box;
    bool added;               /* false: removed */
} KlyRoomChange;

typedef struct KlyTileChanges {
    KlyVec(KlyTileChange) tiles;
    KlyVec(KlyVoxelChange) voxels;
    KlyVec(KlyIntentChange) intents;
    KlyVec(KlyRoomChange) rooms;
} KlyTileChanges;

void kly_tile_changes_free(KlyTileChanges *c);
static inline bool kly_tile_changes_empty(const KlyTileChanges *c) {
    return !c->tiles.len && !c->voxels.len && !c->intents.len && !c->rooms.len;
}

/* ---- build context ------------------------------------------------------------- */

typedef struct KlyTileBuild KlyTileBuild;

typedef struct KlyTileBuildDesc {
    const KlyTileset *ts;     /* compiled; must outlive the build */
    KlyTileGrid *grid;        /* edited in place; must outlive the build */
    uint64_t seed;            /* base seed of solves */
    int32_t ground_y;
    int32_t margin;           /* re-solve margin around dirty cells, default 2 */
    KlyJobSystem *jobs;       /* optional, for kly_tile_build_solve_async */
    /* Tag names the Room tool uses (defaults in parentheses). */
    const char *tag_wall;     /* "wall" */
    const char *tag_doorway;  /* "doorway" */
    const char *tag_floor;    /* "floor" */
    const char *tag_ceiling;  /* "ceiling" */
    const char *tag_air;      /* "air" */
    const char *tag_outside;  /* "outside" */
    const char *tag_line;     /* "line": restricts Line cells to line pieces */
} KlyTileBuildDesc;

KlyTileBuild *kly_tile_build_create(const KlyTileBuildDesc *desc);
void kly_tile_build_destroy(KlyTileBuild *b);
KlyTileGrid *kly_tile_build_grid(KlyTileBuild *b);
const KlyTileDirty *kly_tile_build_dirty(const KlyTileBuild *b);

/* Effective intent of a cell (all sources combined); flags == 0 if none. */
KlyTileIntent kly_tile_build_intent(const KlyTileBuild *b, int32_t x, int32_t y, int32_t z);
/* Manual intent (an editor brush, a script). NULL clears it. */
void kly_tile_build_set_intent(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, const KlyTileIntent *in,
                               KlyTileChanges *ch);

/* ---- tools ------------------------------------------------------------------- */

/* Paint (value 1..255) or erase (0) the paint voxels in box. */
void kly_tile_paint(KlyTileBuild *b, KlyCellBox voxels, uint8_t value, KlyTileChanges *ch);
uint8_t kly_tile_build_voxel(const KlyTileBuild *b, int32_t x, int32_t y, int32_t z);

/* Adds a room volume (walls included, at least 3 x 1 x 3). Returns its id. */
uint32_t kly_tile_room_add(KlyTileBuild *b, KlyCellBox box, KlyTileChanges *ch);
bool kly_tile_room_remove(KlyTileBuild *b, uint32_t id, KlyTileChanges *ch);
uint32_t kly_tile_room_count(const KlyTileBuild *b);
/* Doors chosen by the last room layout (cells holding a doorway intent). */
uint32_t kly_tile_room_doors(const KlyTileBuild *b, KlyIVec3List *out);
/* Rooms that no door could connect to the first room. */
uint32_t kly_tile_room_unreachable(const KlyTileBuild *b);

/* Lays a line through points (x, z) at height y. Returns false if the
 * tileset has no piece for some cell even with the four-connected fallback. */
bool kly_tile_line(KlyTileBuild *b, const int32_t (*points)[2], uint32_t count, int32_t y, KlyTileChanges *ch);

/* Pins the current tile, or replaces it with `choice` (any variant of the
 * cell's layer) and pins that. Unpin releases it to the solver. */
bool kly_tile_pin(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, const KlyTileCell *choice,
                  KlyTileChanges *ch);
bool kly_tile_unpin(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileChanges *ch);

/* Marks box for re-solving with `seed` instead of the base seed. */
void kly_tile_reroll(KlyTileBuild *b, KlyCellBox box, uint64_t seed, KlyTileChanges *ch);

/* ---- solving ------------------------------------------------------------------ */

/* Solves every dirty region now; tile changes go to ch. Returns true when no
 * cell failed. */
bool kly_tile_build_solve(KlyTileBuild *b, KlyTileChanges *ch);
/* Snapshots the dirty regions and solves them on the job system (or inline
 * without one). Returns the number of regions submitted. */
uint32_t kly_tile_build_solve_async(KlyTileBuild *b);
bool kly_tile_build_busy(const KlyTileBuild *b);
/* Waits for the submitted solve and applies it in region order. */
bool kly_tile_build_apply(KlyTileBuild *b, KlyTileChanges *ch);
/* Cells that failed in the last applied solve. */
const KlyWfcFailure *kly_tile_build_failures(const KlyTileBuild *b, uint32_t *count);
/* Stats of the last applied solve (sums over regions). */
typedef struct KlyTileSolveStats {
    uint32_t regions;
    uint64_t cells;
    uint32_t decisions, backtracks, restarts, failures;
    uint64_t seed;           /* seed of the first region */
} KlyTileSolveStats;
KlyTileSolveStats kly_tile_build_stats(const KlyTileBuild *b);

/* Undo / redo a change set recorded by the tools and solves above. Restores
 * tiles, voxels, intents and rooms directly (no re-solve). */
void kly_tile_changes_undo(KlyTileBuild *b, const KlyTileChanges *c);
void kly_tile_changes_redo(KlyTileBuild *b, const KlyTileChanges *c);

KLY_EXTERN_C_END

#endif
