/* Klytotech — building with tilemaps (Townscaper / Tiny Glade style).
 *
 * Designers paint intent and the solver picks tiles, or they place tiles by
 * hand. A KlyTileBuild ties a compiled tileset to a tile grid and keeps the
 * intent layers the tools edit:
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
 *  - Place / Remove / Eyedrop work on single tiles with no solver involved:
 *    any variant of any tile, on its layer, even where it breaks socket or
 *    constraint rules. Placing over a solved tile overrides it.
 *  - Pin locks a solved tile; Unpin hands a locked tile back to the solver.
 *  - Reroll re-solves a region with a new seed.
 *
 * Authoring states (kly/tiles.h). Solved tiles are AUTO; Pin makes them
 * PINNED; placed and overridden tiles are MANUAL. Locked (PINNED, MANUAL)
 * tiles are hard constraints the solver never changes.
 *
 * Stored solves. The grid holds the results: a solve writes tiles once and
 * they stay until something invalidates them. Loading a zone (its tiles
 * section) never runs the solver, and a solve with nothing queued does no
 * work.
 *
 * Neighbour-driven re-solving. Edits queue changes in the tracker: intent
 * changes (Paint, Room, Line, set_intent) and tile changes (Place, Remove,
 * undo / redo). A solve then works out the smallest set of cells to solve:
 *
 *  1. cells whose intent changed are re-solved (or cleared when they lost
 *     their intent), and Reroll boxes are re-solved;
 *  2. for every changed tile, its dependents are checked: the six face
 *     neighbours on its layer and the higher layers of the same cell (host
 *     rules). Only AUTO dependents whose current tile now breaks a rule
 *     (sockets, host, grounded, needs) are re-solved; an empty higher layer
 *     of a cell with intent is re-solved too when its host changed to one
 *     that can hold a tile there (a wall_door can take a door);
 *  3. the cells to solve are grouped into clusters (touching cells share
 *     one) and each is solved with everything else fixed. When a cluster
 *     has a contradiction its frontier grows by a ring of AUTO cells around
 *     the failed cells and it is solved again, up to max_spread rings; the
 *     solver's backtracking and local restarts run inside each attempt;
 *  4. tiles the solve changed are checked the same way (step 2) in further
 *     rounds, up to max_rounds, until nothing more is incompatible.
 *
 * Every other cell keeps its tile exactly. A cluster made only of
 * neighbours (step 2) that still cannot be solved is left untouched: the
 * change that broke it stays, and the incompatibility is reported as a
 * conflict. A cell that had to be solved (step 1) and got no tile is left
 * empty and reported as failed. Conflicts say whether a manual tile caused
 * them (for failures: the cluster solves once manual tiles are ignored).
 *
 * Manual mode (KLY_TILE_MODE_MANUAL) never invokes the solver: placements
 * queue nothing, and intent edits stay queued until auto mode solves them.
 *
 * Solves can run on a job system: the first round of clusters runs in
 * parallel against the unchanged grid and is applied in cluster order;
 * further rounds are deterministic too, so the final grid is the same
 * whatever the thread timing (and the same as a synchronous solve). Tools
 * called while a solve is in flight first apply it.
 *
 * Undo: each tool records what it changed (voxels, line/manual intents, room
 * list, tiles with their states) into an optional KlyTileChanges. Undo and
 * redo restore all of it and queue the restored tiles for the neighbour
 * check, so the next solve repairs only what the restore made incompatible
 * (usually nothing).
 *
 * Intent layers and the change tracker key cells by their full 32-bit
 * coordinates (KlyCellMap), like the tile grid. Voxel corners and boxes
 * reach one cell past a cell, so the last cell of an axis (INT32_MAX) is
 * not usable. */
#ifndef KLY_TILEBUILD_H
#define KLY_TILEBUILD_H

#include "wfc.h"

KLY_EXTERN_C_BEGIN

/* ---- change tracker ----------------------------------------------------------- */

typedef KlyVec(KlyCellBox) KlyCellBoxList;

/* Per-cell change flags. */
#define KLY_DIRTY_INTENT 0x01u                     /* intent changed: re-solve the cell */
#define KLY_DIRTY_TILE(layer) (0x02u << (layer))   /* tile changed: check its dependents */
#define KLY_DIRTY_CHECK(layer) (0x20u << (layer))  /* check this entry itself */

/* Cell -> u64 map over the full 32-bit cell range, with KlyMap's dense
 * arrays and iteration order (insertion order; removal swaps the last entry
 * into the hole). */
typedef struct KlyCellMap {
    KlyIVec3 *keys;
    uint64_t *values;
    uint32_t *index;     /* slot -> dense index + 1, 0 = empty, UINT32_MAX = tombstone */
    uint32_t count;
    uint32_t dense_cap;
    uint32_t index_cap;  /* power of two */
    uint32_t tombstones;
} KlyCellMap;

void kly_cell_map_free(KlyCellMap *m);
void kly_cell_map_clear(KlyCellMap *m);
bool kly_cell_map_set(KlyCellMap *m, KlyIVec3 key, uint64_t value); /* true if newly inserted */
bool kly_cell_map_get(const KlyCellMap *m, KlyIVec3 key, uint64_t *out_value);
uint64_t *kly_cell_map_get_ptr(const KlyCellMap *m, KlyIVec3 key);
bool kly_cell_map_has(const KlyCellMap *m, KlyIVec3 key);
bool kly_cell_map_remove(KlyCellMap *m, KlyIVec3 key);
static inline uint64_t kly_cell_map_get_or(const KlyCellMap *m, KlyIVec3 key, uint64_t dflt) {
    uint64_t v;
    return kly_cell_map_get(m, key, &v) ? v : dflt;
}

typedef struct KlyTileDirty {
    KlyCellMap cells;      /* cell -> KLY_DIRTY_* flags, insertion ordered */
} KlyTileDirty;

void kly_tile_dirty_free(KlyTileDirty *d);
void kly_tile_dirty_add(KlyTileDirty *d, int32_t x, int32_t y, int32_t z); /* KLY_DIRTY_INTENT */
void kly_tile_dirty_add_box(KlyTileDirty *d, KlyCellBox b);
void kly_tile_dirty_add_flags(KlyTileDirty *d, int32_t x, int32_t y, int32_t z, uint32_t flags);
uint32_t kly_tile_dirty_flags(const KlyTileDirty *d, int32_t x, int32_t y, int32_t z);
bool kly_tile_dirty_has(const KlyTileDirty *d, int32_t x, int32_t y, int32_t z);
static inline bool kly_tile_dirty_empty(const KlyTileDirty *d) { return d->cells.count == 0; }
static inline void kly_tile_dirty_clear(KlyTileDirty *d) { kly_cell_map_clear(&d->cells); }
/* Bounding boxes of the queued cells grown by margin, merged until no two
 * are within one cell of each other, sorted by min corner (for overlays and
 * solve status; solving does not use a margin). Does not clear. */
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
    KlyTileCell before, after;   /* with their authoring states */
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

typedef enum KlyTileBuildMode {
    KLY_TILE_MODE_AUTO,       /* edits re-solve what they invalidate */
    KLY_TILE_MODE_MANUAL,     /* the solver never runs */
} KlyTileBuildMode;

typedef struct KlyTileBuildDesc {
    const KlyTileset *ts;     /* compiled; must outlive the build */
    KlyTileGrid *grid;        /* edited in place; must outlive the build */
    uint64_t seed;            /* base seed of solves */
    int32_t ground_y;
    uint32_t max_spread;      /* rings a contradiction may grow a cluster by, default 4 */
    uint32_t max_rounds;      /* propagation rounds per solve, default 8 */
    KlyJobSystem *jobs;       /* optional, for kly_tile_build_solve_async */
    /* Tag names the Room tool uses (defaults in parentheses). */
    const char *tag_wall;     /* "wall" */
    const char *tag_doorway;  /* "doorway" */
    const char *tag_floor;    /* "floor" */
    const char *tag_ceiling;  /* "ceiling" */
    const char *tag_air;      /* "air" */
    const char *tag_outside;  /* "outside" */
    const char *tag_line;     /* "line": restricts Line cells to line pieces */
    /* Rooms over one storey tall ask for the wall tag + "-lower", "-middle"
     * or "-upper" by storey, the floor tag + "-open" (no ceiling of its
     * own) and the doorway tag + "-lower", each where the tileset has it
     * (else the plain tag); their top storey gets the ceiling tag. */
} KlyTileBuildDesc;

/* The grid may already hold content (a loaded zone): it is kept as stored. */
KlyTileBuild *kly_tile_build_create(const KlyTileBuildDesc *desc);
void kly_tile_build_destroy(KlyTileBuild *b);
KlyTileGrid *kly_tile_build_grid(KlyTileBuild *b);
const KlyTileDirty *kly_tile_build_dirty(const KlyTileBuild *b);
void kly_tile_build_set_mode(KlyTileBuild *b, KlyTileBuildMode mode);
KlyTileBuildMode kly_tile_build_mode(const KlyTileBuild *b);
/* Base seed of later solves (a world's seed, so a tool reproduces what a
 * generator with the same seed solves). Tiles already placed are kept. */
void kly_tile_build_set_seed(KlyTileBuild *b, uint64_t seed);
uint64_t kly_tile_build_seed(const KlyTileBuild *b);

/* Effective intent of a cell (all sources combined); flags == 0 if none. */
KlyTileIntent kly_tile_build_intent(const KlyTileBuild *b, int32_t x, int32_t y, int32_t z);
/* Manual intent (an editor brush, a script). NULL clears it. */
void kly_tile_build_set_intent(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, const KlyTileIntent *in,
                               KlyTileChanges *ch);

/* ---- intent tools ------------------------------------------------------------ */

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

/* Marks box for re-solving with `seed` instead of the base seed: its AUTO
 * tiles in cells with intent are solved again. */
void kly_tile_reroll(KlyTileBuild *b, KlyCellBox box, uint64_t seed, KlyTileChanges *ch);

/* ---- manual tools --------------------------------------------------------------- */

/* Places variant (any variant of a tile on `layer`; its state bits are
 * ignored) as a MANUAL tile, overriding whatever was there. No solver runs
 * here; in auto mode the next solve re-solves the neighbours it made
 * incompatible. Replacing a tile with the same variant only changes its
 * state, which queues nothing. False for an unknown variant or wrong layer. */
bool kly_tile_place(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell variant,
                    KlyTileChanges *ch);
/* By tile name with rotation (0..3) and mirror. */
bool kly_tile_place_named(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, const char *tile,
                          uint32_t rotation, bool mirror, KlyTileChanges *ch);
/* Removes the tile on layer (any state). False when the entry was empty. */
bool kly_tile_remove(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileChanges *ch);
/* Reads the variant and state at a cell; false when it is empty. */
bool kly_tile_eyedrop(const KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell *variant,
                      KlyTileState *state);

/* Pins the current AUTO tile (PINNED), or with `choice` places that variant
 * like kly_tile_place (MANUAL). Unpin hands a pinned or manual tile back to
 * the solver (AUTO); the next solve re-solves it only if it is incompatible. */
bool kly_tile_pin(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, const KlyTileCell *choice,
                  KlyTileChanges *ch);
bool kly_tile_unpin(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileChanges *ch);

/* Queues every tile in box for a consistency check: the next solve re-solves
 * the AUTO tiles that break a rule (e.g. after manual mode or an import). */
void kly_tile_build_recheck(KlyTileBuild *b, KlyCellBox box);

/* ---- solving ------------------------------------------------------------------ */

/* Solves what the queued changes invalidate; tile changes go to ch. Returns
 * true when no cell failed. Does nothing in manual mode. */
bool kly_tile_build_solve(KlyTileBuild *b, KlyTileChanges *ch);
/* Works out the first round of clusters and solves them on the job system
 * (or inline without one). Returns the number of clusters submitted. */
uint32_t kly_tile_build_solve_async(KlyTileBuild *b);
bool kly_tile_build_busy(const KlyTileBuild *b);
/* Waits for the submitted solve, applies it in cluster order and runs any
 * further rounds. */
bool kly_tile_build_apply(KlyTileBuild *b, KlyTileChanges *ch);
/* Cells that failed in the last applied solve. */
const KlyWfcFailure *kly_tile_build_failures(const KlyTileBuild *b, uint32_t *count);

typedef enum KlyTileConflictKind {
    KLY_CONFLICT_LOCKED,   /* a locked tile breaks a rule; the solver may not change it */
    KLY_CONFLICT_KEPT,     /* an AUTO tile broken by a change could not be re-solved and was kept */
    KLY_CONFLICT_FAILED,   /* a cell to solve got no tile and was left empty */
} KlyTileConflictKind;

typedef struct KlyTileConflict {
    KlyIVec3 cell;
    uint32_t layer;
    uint8_t kind;          /* KlyTileConflictKind */
    uint8_t cause;         /* KlyTileCause: OVERRIDE when a manual tile is to blame */
    uint8_t rule;          /* KlyTileRule broken (0 for FAILED) */
    KlyIVec3 other;        /* the tile it disagrees with (== cell when none) */
    uint32_t other_layer;
} KlyTileConflict;

/* Problems found around the cells the last applied solve touched, in the
 * order found (for editor highlighting; kly_tile_grid_validate_ex gives the
 * full picture of any box). */
const KlyTileConflict *kly_tile_build_conflicts(const KlyTileBuild *b, uint32_t *count);

/* Stats of the last applied solve (sums over clusters and rounds). */
typedef struct KlyTileSolveStats {
    uint32_t regions;        /* clusters solved */
    uint32_t rounds;         /* propagation rounds that solved something */
    uint64_t cells;          /* (cell, layer) entries solved */
    uint64_t checked;        /* dependents checked for compatibility */
    uint32_t decisions, backtracks, restarts, failures, conflicts;
    uint32_t spread;         /* frontier growth steps taken */
    uint64_t seed;           /* seed of the first cluster */
} KlyTileSolveStats;
KlyTileSolveStats kly_tile_build_stats(const KlyTileBuild *b);

/* Undo / redo a change set recorded by the tools and solves above. Restores
 * tiles (with states), voxels, intents and rooms directly and queues the
 * restored tiles for the neighbour check of the next solve. */
void kly_tile_changes_undo(KlyTileBuild *b, const KlyTileChanges *c);
void kly_tile_changes_redo(KlyTileBuild *b, const KlyTileChanges *c);

/* The queued work (dirty cells with their flags, in queue order, and queued
 * Rerolls) as a copy, and putting one back: a solve consumes the queue, so
 * undoing a solve of queued changes (manual mode's Solve) queues them again.
 * set with replace drops the current queue first, else the copy's entries
 * are added to it. */
typedef struct KlyTileQueue {
    KlyTileDirty dirty;
    KlyCellBoxList reroll_boxes;
    KlyVec(uint64_t) reroll_seeds;
} KlyTileQueue;
void kly_tile_build_queue_get(KlyTileBuild *b, KlyTileQueue *out);
void kly_tile_build_queue_set(KlyTileBuild *b, const KlyTileQueue *q, bool replace);
void kly_tile_queue_free(KlyTileQueue *q);

/* ---- zone sections with intent ------------------------------------------------
 * The tiles section of a zone (kly/tiles.h) plus the build's intent, so
 * that after a load Paint, Room, Line and Reroll build on the original
 * intent exactly as in the session that saved it:
 *
 *   tiles tileset="interior" version=1 {
 *       layer "structure" { row x=0 y=0 z=0 "wall_corner@1" "wall*3"; }
 *       intent seed=2026 ground-y=0 mode="auto" next-room=3 {
 *           voxels { row x=0 y=0 z=0 "1*10" 0 2; }      // paint values along +X
 *           manual { cell 4 0 2 tags="wall" flags="present"; }
 *           line { cell 0 0 5 tags="line" connects=17 flags="present connects exterior"; }
 *           room 1 0 0 0 5 3 5                          // id, min, max
 *           pending { dirty 3 0 1 flags=1; reroll 0 0 0 9 3 2 seed=5; }
 *       }
 *   }
 *
 * Saved: paint voxels, manual and line intents (tags by name), rooms with
 * their ids and the next id (room walls and doors are derived again on
 * load), the base seed, ground_y and mode, and pending work (queued
 * changes in queue order, queued rerolls) so a save taken before a solve
 * resumes too. Ownership follows the section: voxel (x, y, z) belongs to
 * cell (x, y, z), rooms and rerolls to the cell at their min corner.
 * Entries are written in (y, z, x) order (rooms by id), so equal content
 * gives equal bytes.
 *
 * Reading restores the tiles and the intent into b without running the
 * solver and without queueing anything but the saved pending work; the
 * section's seed, ground_y and mode replace b's. Intent of other zones
 * already in b is kept (rooms merge by id). A section without intent
 * (written by kly_tile_section_write_*) only restores tiles. Write after
 * kly_tile_build_apply: work submitted to job threads is not saved. The
 * binary form is the version 3 sidecar with its intent block filled in. */
KlyKdlNode *kly_tile_build_section_write_kdl(const KlyTileBuild *b, const KlyTileSection *s, KlyKdlDoc *doc,
                                             KlyKdlNode *parent);
bool kly_tile_build_section_read_kdl(KlyTileBuild *b, const KlyKdlNode *node, KlyTilesetError *err);
void kly_tile_build_section_write_bin(const KlyTileBuild *b, const KlyTileSection *s, KlyBinWriter *w);
bool kly_tile_build_section_read_bin(KlyTileBuild *b, KlyBinReader *r, KlyTilesetError *err);

KLY_EXTERN_C_END

#endif
