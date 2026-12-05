/* Building tools: intent layers, manual placement, the change tracker,
 * neighbour-driven re-solves (sync and on job threads, applied in cluster
 * order), conflict reports, undo records. */
#include "kly/tilebuild.h"
#include "tiles/tiles_internal.h"

#include <stdlib.h>

/* ---- change tracker ---- */

void kly_tile_dirty_free(KlyTileDirty *d) { kly_cell_map_free(&d->cells); }

void kly_tile_dirty_add_flags(KlyTileDirty *d, int32_t x, int32_t y, int32_t z, uint32_t flags) {
    KlyIVec3 key = kly_iv3(x, y, z);
    uint64_t *v = kly_cell_map_get_ptr(&d->cells, key);
    if (v) *v |= flags;
    else kly_cell_map_set(&d->cells, key, flags);
}

void kly_tile_dirty_add(KlyTileDirty *d, int32_t x, int32_t y, int32_t z) {
    kly_tile_dirty_add_flags(d, x, y, z, KLY_DIRTY_INTENT);
}

void kly_tile_dirty_add_box(KlyTileDirty *d, KlyCellBox b) {
    for (int32_t y = b.min[1]; y < b.max[1]; ++y)
        for (int32_t z = b.min[2]; z < b.max[2]; ++z)
            for (int32_t x = b.min[0]; x < b.max[0]; ++x) kly_tile_dirty_add_flags(d, x, y, z, KLY_DIRTY_INTENT);
}

bool kly_tile_dirty_has(const KlyTileDirty *d, int32_t x, int32_t y, int32_t z) {
    return kly_cell_map_has(&d->cells, kly_iv3(x, y, z));
}

uint32_t kly_tile_dirty_flags(const KlyTileDirty *d, int32_t x, int32_t y, int32_t z) {
    return (uint32_t)kly_cell_map_get_or(&d->cells, kly_iv3(x, y, z), 0);
}

static int box_cmp(const void *pa, const void *pb) {
    const KlyCellBox *a = pa, *b = pb;
    for (int i = 1; i <= 3; ++i) {
        int k = i % 3; /* y, z, x */
        if (a->min[k] != b->min[k]) return a->min[k] < b->min[k] ? -1 : 1;
    }
    for (int k = 0; k < 3; ++k)
        if (a->max[k] != b->max[k]) return a->max[k] < b->max[k] ? -1 : 1;
    return 0;
}

/* Merges boxes until no two are within one cell of each other (so one
 * box's result never feeds another's boundary), then sorts them. With
 * group, group[i] receives the output index of the box holding input i. */
static void merge_boxes(KlyCellBoxList *v, uint32_t *group) {
    uint32_t n = v->len;
    uint32_t *parent = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
    for (uint32_t i = 0; i < n; ++i) parent[i] = i;
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t i = 0; i < n; ++i) {
            if (parent[i] != i) continue;
            for (uint32_t j = i + 1; j < n; ++j) {
                if (parent[j] != j) continue;
                if (!kly_cell_box_overlaps(kly_cell_box_expand(v->data[i], 1), v->data[j])) continue;
                v->data[i] = kly_cell_box_union(v->data[i], v->data[j]);
                parent[j] = i;
                changed = true;
                j = i; /* rescan against the grown box */
            }
        }
    }
    /* roots, sorted; then every input finds its root's rank */
    typedef struct Root {
        KlyCellBox box;
        uint32_t index;
    } Root;
    KlyVec(Root) roots = { 0 };
    for (uint32_t i = 0; i < n; ++i)
        if (parent[i] == i) kly_vec_push(&roots, ((Root){ v->data[i], i }));
    /* box_cmp compares the leading KlyCellBox; roots never share a box */
    if (roots.len > 1) qsort(roots.data, roots.len, sizeof(Root), box_cmp);
    if (group) {
        uint32_t *rank = KLY_NEW_ARRAY(uint32_t, n ? n : 1);
        for (uint32_t r = 0; r < roots.len; ++r) rank[roots.data[r].index] = r;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t root = i;
            while (parent[root] != root) root = parent[root];
            group[i] = rank[root];
        }
        kly_free(rank);
    }
    v->len = 0;
    for (uint32_t r = 0; r < roots.len; ++r) kly_vec_push(v, roots.data[r].box);
    kly_vec_free(&roots);
    kly_free(parent);
}

/* Boxes of cells keyed by packed cell: one per 4^3 block, so merging works
 * on few boxes. block_of (optional) maps a block key to its box index. */
static void block_boxes(const KlyCellMap *cells, KlyCellBoxList *v, KlyCellMap *block_of) {
    KlyCellMap local = { 0 };
    KlyCellMap *blocks = block_of ? block_of : &local;
    for (uint32_t i = 0; i < cells->count; ++i) {
        KlyIVec3 c = cells->keys[i];
        KlyIVec3 bk = kly_iv3(c.x >> 2, c.y >> 2, c.z >> 2);
        KlyCellBox cb = kly_cell_box(c.x, c.y, c.z, c.x + 1, c.y + 1, c.z + 1);
        uint64_t idx;
        if (kly_cell_map_get(blocks, bk, &idx)) {
            v->data[idx] = kly_cell_box_union(v->data[idx], cb);
        } else {
            kly_cell_map_set(blocks, bk, v->len);
            kly_vec_push(v, cb);
        }
    }
    kly_cell_map_free(&local);
}

void kly_tile_dirty_regions(const KlyTileDirty *d, int32_t margin, KlyCellBoxList *out) {
    KlyCellBoxList v = { 0 };
    block_boxes(&d->cells, &v, NULL);
    for (uint32_t i = 0; i < v.len; ++i) v.data[i] = kly_cell_box_expand(v.data[i], margin);
    merge_boxes(&v, NULL);
    for (uint32_t i = 0; i < v.len; ++i) kly_vec_push(out, v.data[i]);
    kly_vec_free(&v);
}

/* ---- change sets ---- */

void kly_tile_changes_free(KlyTileChanges *c) {
    kly_vec_free(&c->tiles);
    kly_vec_free(&c->voxels);
    kly_vec_free(&c->intents);
    kly_vec_free(&c->rooms);
}

/* ---- build context ---- */

typedef struct Room {
    uint32_t id;
    KlyCellBox box;
} Room;

typedef struct Reroll {
    KlyCellBox box;
    uint64_t seed;
} Reroll;

/* Solve sets map a packed cell to layer bits: bit l = solve layer l, bit
 * 4 + l = it must be solved (intent changed or rerolled) rather than being
 * repaired because a neighbour broke it. */
#define SOLVE_LAYER(l) (1u << (l))
#define SOLVE_REQUIRED(l) (0x10u << (l))
#define SOLVE_LAYERS 0x0Fu
#define SOLVE_REQUIRED_ANY 0xF0u

typedef struct Attempt {
    KlyCellBox box;
    KlyTileCell *out;         /* [layer][cell of box] */
    uint8_t *write;           /* [layer][cell]: 1 = solved here, write back */
    uint64_t solve_cells;
    KlyWfcResult result;
} Attempt;

typedef struct SolveJob {
    const struct KlyTileBuild *b;  /* read-only while jobs run */
    KlyCellBox seed_box;
    uint64_t seed;
    KlyCellMap cells;             /* solve set of this cluster; grows on contradictions */
    bool required;
    Attempt main;
    uint32_t attempts;
    bool rejected;            /* repair-only cluster that stayed unsolvable: nothing is written */
    bool override_caused;     /* the failures go away when manual tiles are ignored */
} SolveJob;

typedef struct TileEvent {
    KlyIVec3 cell;
    uint32_t layer;
} TileEvent;
typedef KlyVec(TileEvent) TileEventList;

struct KlyTileBuild {
    KlyTileBuildDesc d;
    const KlyTileset *ts;
    KlyTileGrid *grid;
    KlyTileBuildMode mode;
    KlyCellMap voxels;                       /* packed voxel -> value */
    KlyCellMap intents[KLY_INTENT_SRC_COUNT]; /* packed cell -> packed intent */
    KlyCellMap room_intents;
    KlyVec(Room) rooms;
    uint32_t next_room_id;
    KlyIVec3List doors;
    uint32_t unreachable;
    KlyTileDirty dirty;
    KlyVec(Reroll) rerolls;
    /* the solve in progress */
    bool submitted;
    KlyVec(SolveJob *) jobs;
    KlyJobCounter counter;
    KlyVec(KlyTileChange) cleared;       /* tiles cleared when submitting, flushed by apply */
    KlyCellMap touched;                      /* packed cell -> layer mask looked at by this solve */
    KlyCellMap solved;                       /* packed cell -> layer mask solved by the last round */
    uint64_t checked;
    /* results of the last applied solve */
    KlyWfcFailureList failures;
    KlyVec(KlyTileConflict) conflicts;
    KlyTileSolveStats stats;
    uint32_t tag_wall, tag_doorway, tag_floor, tag_ceiling, tag_air, tag_outside, tag_line;
    /* rooms over one storey tall: the walls' storeys, the floor under an
     * open storey and the bottom storey's doorway (each the plain tag when
     * the tileset doesn't name it) */
    uint32_t tag_wall_lower, tag_wall_middle, tag_wall_upper, tag_floor_open, tag_doorway_lower;
};

static inline uint64_t pack_intent(KlyTileIntent i) {
    return (uint64_t)i.tags | ((uint64_t)i.corners << 32) | ((uint64_t)i.connects << 40) | ((uint64_t)i.flags << 48);
}
static inline KlyTileIntent unpack_intent(uint64_t v) {
    KlyTileIntent i;
    i.tags = (uint32_t)v;
    i.corners = (uint8_t)(v >> 32);
    i.connects = (uint8_t)(v >> 40);
    i.flags = (uint8_t)(v >> 48);
    return i;
}

static uint32_t tag_bit(const KlyTileset *ts, const char *name, const char *dflt) {
    return kly_tileset_tag_bit(ts, name ? name : dflt);
}

/* "<tag><suffix>" when the tileset has it, else the plain tag. */
static uint32_t storey_bit(const KlyTileset *ts, const char *name, const char *dflt, const char *suffix, uint32_t plain) {
    char n[96];
    snprintf(n, sizeof n, "%s%s", name ? name : dflt, suffix);
    uint32_t bit = kly_tileset_tag_bit(ts, n);
    return bit ? bit : plain;
}

KlyTileBuild *kly_tile_build_create(const KlyTileBuildDesc *desc) {
    KLY_CHECK(desc->ts && desc->ts->compiled && desc->grid);
    KlyTileBuild *b = KLY_NEW(KlyTileBuild);
    b->d = *desc;
    if (!b->d.max_spread) b->d.max_spread = 4;
    if (!b->d.max_rounds) b->d.max_rounds = 8;
    b->ts = desc->ts;
    b->grid = desc->grid;
    b->next_room_id = 1;
    b->tag_wall = tag_bit(b->ts, desc->tag_wall, "wall");
    b->tag_doorway = tag_bit(b->ts, desc->tag_doorway, "doorway");
    b->tag_floor = tag_bit(b->ts, desc->tag_floor, "floor");
    b->tag_ceiling = tag_bit(b->ts, desc->tag_ceiling, "ceiling");
    b->tag_air = tag_bit(b->ts, desc->tag_air, "air");
    b->tag_outside = tag_bit(b->ts, desc->tag_outside, "outside");
    b->tag_line = tag_bit(b->ts, desc->tag_line, "line");
    b->tag_wall_lower = storey_bit(b->ts, desc->tag_wall, "wall", "-lower", b->tag_wall);
    b->tag_wall_middle = storey_bit(b->ts, desc->tag_wall, "wall", "-middle", b->tag_wall);
    b->tag_wall_upper = storey_bit(b->ts, desc->tag_wall, "wall", "-upper", b->tag_wall);
    b->tag_floor_open = storey_bit(b->ts, desc->tag_floor, "floor", "-open", b->tag_floor);
    b->tag_doorway_lower = storey_bit(b->ts, desc->tag_doorway, "doorway", "-lower", b->tag_doorway);
    return b;
}

static void attempt_free(Attempt *a) {
    kly_free(a->out);
    kly_free(a->write);
    kly_wfc_result_free(&a->result);
    memset(a, 0, sizeof *a);
}

static void job_free(SolveJob *j) {
    kly_cell_map_free(&j->cells);
    attempt_free(&j->main);
    kly_free(j);
}

void kly_tile_build_destroy(KlyTileBuild *b) {
    if (!b) return;
    if (b->jobs.len && b->d.jobs) kly_job_wait(b->d.jobs, &b->counter);
    kly_vec_foreach(SolveJob *, j, &b->jobs) job_free(*j);
    kly_vec_free(&b->jobs);
    kly_cell_map_free(&b->voxels);
    for (int s = 0; s < KLY_INTENT_SRC_COUNT; ++s) kly_cell_map_free(&b->intents[s]);
    kly_cell_map_free(&b->room_intents);
    kly_vec_free(&b->rooms);
    kly_vec_free(&b->doors);
    kly_tile_dirty_free(&b->dirty);
    kly_vec_free(&b->rerolls);
    kly_vec_free(&b->cleared);
    kly_cell_map_free(&b->touched);
    kly_cell_map_free(&b->solved);
    kly_vec_free(&b->failures);
    kly_vec_free(&b->conflicts);
    kly_free(b);
}

KlyTileGrid *kly_tile_build_grid(KlyTileBuild *b) { return b->grid; }
const KlyTileDirty *kly_tile_build_dirty(const KlyTileBuild *b) { return &b->dirty; }

uint8_t kly_tile_build_voxel(const KlyTileBuild *b, int32_t x, int32_t y, int32_t z) {
    return (uint8_t)kly_cell_map_get_or(&b->voxels, kly_iv3(x, y, z), 0);
}

KlyTileIntent kly_tile_build_intent(const KlyTileBuild *b, int32_t x, int32_t y, int32_t z) {
    KlyTileIntent out = { 0 };
    uint8_t corners = 0;
    if (b->voxels.count) {
        for (uint32_t i = 0; i < 8; ++i) {
            int32_t dx = (int32_t)(i & 1u), dz = (int32_t)((i >> 1) & 1u), dy = (int32_t)(i >> 2);
            if (kly_cell_map_get_or(&b->voxels, kly_iv3(x + dx, y + dy, z + dz), 0)) corners |= (uint8_t)(1u << i);
        }
    }
    if (corners) {
        out.corners = corners;
        out.flags |= KLY_INTENT_PRESENT | KLY_INTENT_HAS_CORNERS;
        /* a shell cell with an empty corner touches the outside */
        if (corners != 0xff) out.flags |= KLY_INTENT_EXTERIOR;
    }
    KlyIVec3 key = kly_iv3(x, y, z);
    uint64_t v;
    if (kly_cell_map_get(&b->room_intents, key, &v)) {
        KlyTileIntent r = unpack_intent(v);
        out.tags |= r.tags;
        out.flags |= r.flags;
        if (r.flags & KLY_INTENT_HAS_CONNECTS) out.connects |= r.connects;
    }
    for (int s = 0; s < KLY_INTENT_SRC_COUNT; ++s) {
        if (!kly_cell_map_get(&b->intents[s], key, &v)) continue;
        KlyTileIntent r = unpack_intent(v);
        out.tags |= r.tags;
        out.flags |= r.flags;
        if (r.flags & KLY_INTENT_HAS_CONNECTS) out.connects |= r.connects;
        if (r.flags & KLY_INTENT_HAS_CORNERS) out.corners = r.corners;
    }
    return out;
}

static inline bool has_intent(const KlyTileBuild *b, int32_t x, int32_t y, int32_t z) {
    return (kly_tile_build_intent(b, x, y, z).flags & KLY_INTENT_PRESENT) != 0;
}

static void finish_pending(KlyTileBuild *b, KlyTileChanges *ch) {
    if (b->submitted) kly_tile_build_apply(b, ch);
}

void kly_tile_build_set_mode(KlyTileBuild *b, KlyTileBuildMode mode) {
    finish_pending(b, NULL);
    b->mode = mode;
}

KlyTileBuildMode kly_tile_build_mode(const KlyTileBuild *b) { return b->mode; }

void kly_tile_build_set_seed(KlyTileBuild *b, uint64_t seed) {
    finish_pending(b, NULL);
    b->d.seed = seed;
}

uint64_t kly_tile_build_seed(const KlyTileBuild *b) { return b->d.seed; }

static void set_source_intent(KlyTileBuild *b, uint32_t src, int32_t x, int32_t y, int32_t z, const KlyTileIntent *in,
                              KlyTileChanges *ch) {
    KlyIVec3 key = kly_iv3(x, y, z);
    uint64_t old = 0;
    bool had = kly_cell_map_get(&b->intents[src], key, &old);
    uint64_t nw = in && in->flags ? pack_intent(*in) : 0;
    if ((had ? old : 0) == nw) return;
    if (nw) kly_cell_map_set(&b->intents[src], key, nw);
    else kly_cell_map_remove(&b->intents[src], key);
    kly_tile_dirty_add(&b->dirty, x, y, z);
    if (ch) {
        KlyIntentChange c = { kly_iv3(x, y, z), src, unpack_intent(had ? old : 0), unpack_intent(nw) };
        kly_vec_push(&ch->intents, c);
    }
}

void kly_tile_build_set_intent(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, const KlyTileIntent *in,
                               KlyTileChanges *ch) {
    finish_pending(b, ch);
    KlyTileIntent v = { 0 };
    if (in) {
        v = *in;
        if (v.flags) v.flags |= KLY_INTENT_PRESENT;
    }
    set_source_intent(b, KLY_INTENT_SRC_MANUAL, x, y, z, &v, ch);
}

/* ---- Paint / Erase ---- */

static void set_voxel(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint8_t value, bool mark) {
    KlyIVec3 key = kly_iv3(x, y, z);
    if (value) kly_cell_map_set(&b->voxels, key, value);
    else kly_cell_map_remove(&b->voxels, key);
    if (!mark) return;
    for (uint32_t i = 0; i < 8; ++i)
        kly_tile_dirty_add(&b->dirty, x - (int32_t)(i & 1u), y - (int32_t)(i >> 2), z - (int32_t)((i >> 1) & 1u));
}

void kly_tile_paint(KlyTileBuild *b, KlyCellBox box, uint8_t value, KlyTileChanges *ch) {
    finish_pending(b, ch);
    for (int32_t y = box.min[1]; y < box.max[1]; ++y)
        for (int32_t z = box.min[2]; z < box.max[2]; ++z)
            for (int32_t x = box.min[0]; x < box.max[0]; ++x) {
                uint8_t old = kly_tile_build_voxel(b, x, y, z);
                if (old == value) continue;
                set_voxel(b, x, y, z, value, true);
                if (ch) kly_vec_push(&ch->voxels, (KlyVoxelChange){ kly_iv3(x, y, z), old, value });
            }
}

/* ---- Room ---- */

enum { ROLE_NONE, ROLE_SHELL, ROLE_INTERIOR };

typedef struct RoomGrid {
    KlyCellBox box;
    uint8_t *role;
    int32_t *room;  /* room index of interior cells */
    uint8_t *conn;  /* wall cells: connection mask to neighbouring wall cells */
} RoomGrid;

static inline int32_t rg_index(const RoomGrid *g, int32_t x, int32_t y, int32_t z) {
    if (!kly_cell_box_contains(g->box, x, y, z)) return -1;
    return (int32_t)kly_wfc_cell_index(g->box, x, y, z);
}
static inline uint8_t rg_role(const RoomGrid *g, int32_t x, int32_t y, int32_t z) {
    int32_t i = rg_index(g, x, y, z);
    return i < 0 ? ROLE_NONE : g->role[i];
}

typedef struct DoorCand {
    KlyIVec3 cell;
    int32_t a, b;  /* room indices, a < b */
} DoorCand;

static int cand_cmp(const void *pa, const void *pb) {
    const DoorCand *a = pa, *b = pb;
    if (a->cell.y != b->cell.y) return a->cell.y < b->cell.y ? -1 : 1;
    if (a->cell.z != b->cell.z) return a->cell.z < b->cell.z ? -1 : 1;
    if (a->cell.x != b->cell.x) return a->cell.x < b->cell.x ? -1 : 1;
    return 0;
}

/* A wall cell's tag: the plain wall in one-storey rooms; in taller rooms
 * the storey it is in (lower, middle, upper) of the rooms its ring belongs
 * to (bands where any of them has its floor or ceiling). */
static uint32_t wall_storey(const KlyTileBuild *b, const Room *rooms, uint32_t nr, int32_t x, int32_t y, int32_t z) {
    bool any = false, foot = false, head = false;
    for (uint32_t r = 0; r < nr; ++r) {
        KlyCellBox rb = rooms[r].box;
        if (!kly_cell_box_contains(rb, x, y, z)) continue;
        bool edge = x == rb.min[0] || x == rb.max[0] - 1 || z == rb.min[2] || z == rb.max[2] - 1;
        if (!edge) continue;
        any = true;
        if (rb.max[1] - rb.min[1] <= 1) return b->tag_wall;
        foot = foot || y == rb.min[1];
        head = head || y == rb.max[1] - 1;
    }
    if (!any || (foot && head)) return b->tag_wall;
    return foot ? b->tag_wall_lower : head ? b->tag_wall_upper : b->tag_wall_middle;
}

/* Recomputes the room-derived intents from the room list. With mark, every
 * cell whose intent changed becomes dirty. */
static void rooms_rebuild(KlyTileBuild *b, bool mark) {
    KlyCellMap nw = { 0 };
    kly_vec_clear(&b->doors);
    b->unreachable = 0;
    uint32_t nr = b->rooms.len;
    if (nr) {
        KlyCellBox u = b->rooms.data[0].box;
        for (uint32_t r = 1; r < nr; ++r) u = kly_cell_box_union(u, b->rooms.data[r].box);
        RoomGrid g;
        g.box = u;
        g.box.min[0] -= 1; g.box.max[0] += 1;
        g.box.min[2] -= 1; g.box.max[2] += 1;
        uint64_t vol = kly_cell_box_volume(g.box);
        g.role = (uint8_t *)kly_calloc(vol, 1);
        g.room = (int32_t *)kly_alloc(sizeof(int32_t) * vol);
        g.conn = (uint8_t *)kly_calloc(vol, 1);
        for (uint64_t i = 0; i < vol; ++i) g.room[i] = -1;
        for (uint32_t r = 0; r < nr; ++r) {
            KlyCellBox rb = b->rooms.data[r].box;
            for (int32_t y = rb.min[1]; y < rb.max[1]; ++y)
                for (int32_t z = rb.min[2]; z < rb.max[2]; ++z)
                    for (int32_t x = rb.min[0]; x < rb.max[0]; ++x) {
                        int32_t i = rg_index(&g, x, y, z);
                        bool edge = x == rb.min[0] || x == rb.max[0] - 1 || z == rb.min[2] || z == rb.max[2] - 1;
                        if (!edge) {
                            g.role[i] = ROLE_INTERIOR; /* later rooms carve through earlier walls */
                            g.room[i] = (int32_t)r;
                        } else if (g.role[i] != ROLE_INTERIOR) {
                            g.role[i] = ROLE_SHELL;
                        }
                    }
        }
        /* Wall connections: two wall cells join when they are neighbours on
         * the ring of a common room, so abutting rooms get two parallel walls
         * and shared walls form T and X junctions. */
        for (uint32_t r = 0; r < nr; ++r) {
            KlyCellBox rb = b->rooms.data[r].box;
            for (int32_t y = rb.min[1]; y < rb.max[1]; ++y)
                for (int32_t z = rb.min[2]; z < rb.max[2]; ++z)
                    for (int32_t x = rb.min[0]; x < rb.max[0]; ++x) {
                        bool edge = x == rb.min[0] || x == rb.max[0] - 1 || z == rb.min[2] || z == rb.max[2] - 1;
                        int32_t i = rg_index(&g, x, y, z);
                        if (!edge || g.role[i] != ROLE_SHELL) continue;
                        static const int32_t d4[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
                        for (int k = 0; k < 4; ++k) {
                            int32_t nx = x + d4[k][0], nz = z + d4[k][1];
                            if (!kly_cell_box_contains(rb, nx, y, nz)) continue;
                            bool nedge = nx == rb.min[0] || nx == rb.max[0] - 1 || nz == rb.min[2] || nz == rb.max[2] - 1;
                            if (!nedge || rg_role(&g, nx, y, nz) != ROLE_SHELL) continue;
                            g.conn[i] |= (uint8_t)(1u << kly_connect_index(d4[k][0], d4[k][1]));
                        }
                    }
        }
        /* Door candidates: a straight wall cell between two rooms' floors. */
        KlyVec(DoorCand) cands = { 0 };
        uint8_t *link = (uint8_t *)kly_calloc((size_t)nr * nr, 1); /* rooms open to each other */
        for (int32_t y = g.box.min[1]; y < g.box.max[1]; ++y)
            for (int32_t z = g.box.min[2]; z < g.box.max[2]; ++z)
                for (int32_t x = g.box.min[0]; x < g.box.max[0]; ++x) {
                    int32_t i = rg_index(&g, x, y, z);
                    if (g.role[i] == ROLE_INTERIOR) {
                        static const int32_t d2[2][2] = { { 1, 0 }, { 0, 1 } };
                        for (int k = 0; k < 2; ++k) {
                            int32_t j = rg_index(&g, x + d2[k][0], y, z + d2[k][1]);
                            if (j >= 0 && g.role[j] == ROLE_INTERIOR && g.room[j] != g.room[i]) {
                                link[g.room[i] * (int32_t)nr + g.room[j]] = 1;
                                link[g.room[j] * (int32_t)nr + g.room[i]] = 1;
                            }
                        }
                        continue;
                    }
                    if (g.role[i] != ROLE_SHELL) continue;
                    for (int axis = 0; axis < 2; ++axis) {
                        int32_t ax = axis == 0 ? 1 : 0, az = axis == 0 ? 0 : 1;
                        int32_t ia = rg_index(&g, x - ax, y, z - az), ib = rg_index(&g, x + ax, y, z + az);
                        if (ia < 0 || ib < 0 || g.role[ia] != ROLE_INTERIOR || g.role[ib] != ROLE_INTERIOR) continue;
                        int32_t ra = g.room[ia], rb = g.room[ib];
                        if (ra == rb) continue;
                        if (y != b->rooms.data[ra].box.min[1] || y != b->rooms.data[rb].box.min[1]) continue;
                        if (rg_role(&g, x - az, y, z - ax) != ROLE_SHELL || rg_role(&g, x + az, y, z + ax) != ROLE_SHELL)
                            continue;
                        DoorCand c = { kly_iv3(x, y, z), KLY_MIN(ra, rb), KLY_MAX(ra, rb) };
                        kly_vec_push(&cands, c);
                    }
                }
        if (cands.len > 1) qsort(cands.data, cands.len, sizeof(DoorCand), cand_cmp);
        /* Connect rooms to room 0: repeatedly take the lowest unreached room
         * next to the reached set, preferring an open link, else the middle
         * candidate wall. */
        uint8_t *reached = (uint8_t *)kly_calloc(nr, 1);
        uint8_t *is_door = (uint8_t *)kly_calloc(cands.len ? cands.len : 1, 1);
        reached[0] = 1;
        for (;;) {
            bool progress = false;
            for (uint32_t r = 0; r < nr && !progress; ++r) {
                if (reached[r]) continue;
                for (uint32_t q = 0; q < nr; ++q)
                    if (reached[q] && link[r * nr + q]) { reached[r] = 1; progress = true; break; }
            }
            if (progress) continue;
            for (uint32_t r = 0; r < nr && !progress; ++r) {
                if (reached[r]) continue;
                uint32_t count = 0;
                for (uint32_t c = 0; c < cands.len; ++c) {
                    const DoorCand *dc = &cands.data[c];
                    uint32_t other = (uint32_t)(dc->a == (int32_t)r ? dc->b : dc->b == (int32_t)r ? dc->a : -1);
                    if (other < nr && reached[other]) count++;
                }
                if (!count) continue;
                uint32_t want = count / 2, seen = 0;
                for (uint32_t c = 0; c < cands.len; ++c) {
                    const DoorCand *dc = &cands.data[c];
                    uint32_t other = (uint32_t)(dc->a == (int32_t)r ? dc->b : dc->b == (int32_t)r ? dc->a : -1);
                    if (!(other < nr && reached[other])) continue;
                    if (seen++ == want) {
                        is_door[c] = 1;
                        break;
                    }
                }
                reached[r] = 1;
                progress = true;
            }
            if (!progress) break;
        }
        for (uint32_t r = 0; r < nr; ++r)
            if (!reached[r]) b->unreachable++;
        /* Emit intents. */
        for (int32_t y = g.box.min[1]; y < g.box.max[1]; ++y)
            for (int32_t z = g.box.min[2]; z < g.box.max[2]; ++z)
                for (int32_t x = g.box.min[0]; x < g.box.max[0]; ++x) {
                    int32_t i = rg_index(&g, x, y, z);
                    KlyTileIntent in = { 0 };
                    if (g.role[i] == ROLE_INTERIOR) {
                        KlyCellBox rb = b->rooms.data[g.room[i]].box;
                        bool tall = rb.max[1] - rb.min[1] > 1;
                        in.tags = y == rb.min[1] ? (tall ? b->tag_floor_open : b->tag_floor)
                                                 : (y == rb.max[1] - 1 ? b->tag_ceiling : b->tag_air);
                    } else if (g.role[i] == ROLE_SHELL) {
                        in.tags = wall_storey(b, b->rooms.data, nr, x, y, z);
                        in.connects = g.conn[i];
                        in.flags |= KLY_INTENT_HAS_CONNECTS;
                        for (int32_t dz = -1; dz <= 1; ++dz)
                            for (int32_t dx = -1; dx <= 1; ++dx)
                                if (rg_role(&g, x + dx, y, z + dz) == ROLE_NONE) in.flags |= KLY_INTENT_EXTERIOR;
                    } else {
                        bool near = false;
                        for (int32_t dz = -1; dz <= 1; ++dz)
                            for (int32_t dx = -1; dx <= 1; ++dx)
                                if (rg_role(&g, x + dx, y, z + dz) == ROLE_SHELL) near = true;
                        if (!near) continue;
                        in.tags = b->tag_outside;
                        in.flags |= KLY_INTENT_EXTERIOR;
                    }
                    in.flags |= KLY_INTENT_PRESENT;
                    kly_cell_map_set(&nw, kly_iv3(x, y, z), pack_intent(in));
                }
        for (uint32_t c = 0; c < cands.len; ++c) {
            if (!is_door[c]) continue;
            KlyIVec3 p = cands.data[c].cell;
            uint64_t *v = kly_cell_map_get_ptr(&nw, kly_iv3(p.x, p.y, p.z));
            KlyTileIntent in = unpack_intent(*v);
            bool tall = false;
            for (uint32_t r = 0; r < nr; ++r) {
                KlyCellBox rb = b->rooms.data[r].box;
                if (kly_cell_box_contains(rb, p.x, p.y, p.z) && rb.max[1] - rb.min[1] > 1) tall = true;
            }
            /* a doorway joins two rooms' floors: in a wall of a taller room
             * it is that wall's lower storey */
            tall = tall || wall_storey(b, b->rooms.data, nr, p.x, p.y, p.z) != b->tag_wall;
            in.tags = tall ? b->tag_doorway_lower : b->tag_doorway;
            *v = pack_intent(in);
            kly_vec_push(&b->doors, p);
        }
        kly_free(reached);
        kly_free(is_door);
        kly_free(link);
        kly_vec_free(&cands);
        kly_free(g.role);
        kly_free(g.room);
        kly_free(g.conn);
    }
    if (mark) {
        for (uint32_t i = 0; i < b->room_intents.count; ++i) {
            KlyIVec3 k = b->room_intents.keys[i];
            uint64_t v;
            if (!kly_cell_map_get(&nw, k, &v) || v != b->room_intents.values[i]) {
                KlyIVec3 c = k;
                kly_tile_dirty_add(&b->dirty, c.x, c.y, c.z);
            }
        }
        for (uint32_t i = 0; i < nw.count; ++i) {
            KlyIVec3 k = nw.keys[i];
            uint64_t v;
            if (!kly_cell_map_get(&b->room_intents, k, &v) || v != nw.values[i]) {
                KlyIVec3 c = k;
                kly_tile_dirty_add(&b->dirty, c.x, c.y, c.z);
            }
        }
    }
    kly_cell_map_free(&b->room_intents);
    b->room_intents = nw;
}

uint32_t kly_tile_room_add(KlyTileBuild *b, KlyCellBox box, KlyTileChanges *ch) {
    finish_pending(b, ch);
    if (box.max[0] - box.min[0] < 3 || box.max[2] - box.min[2] < 3 || box.max[1] <= box.min[1]) {
        kly_log_warn("room too small: needs at least 3 x 1 x 3 cells (walls included)");
        return 0;
    }
    Room r = { b->next_room_id++, box };
    kly_vec_push(&b->rooms, r);
    if (ch) kly_vec_push(&ch->rooms, (KlyRoomChange){ r.id, box, true });
    rooms_rebuild(b, true);
    return r.id;
}

static int32_t room_find(const KlyTileBuild *b, uint32_t id) {
    for (uint32_t i = 0; i < b->rooms.len; ++i)
        if (b->rooms.data[i].id == id) return (int32_t)i;
    return -1;
}

bool kly_tile_room_remove(KlyTileBuild *b, uint32_t id, KlyTileChanges *ch) {
    finish_pending(b, ch);
    int32_t i = room_find(b, id);
    if (i < 0) return false;
    if (ch) kly_vec_push(&ch->rooms, (KlyRoomChange){ id, b->rooms.data[i].box, false });
    kly_vec_remove_at(&b->rooms, (uint32_t)i);
    rooms_rebuild(b, true);
    return true;
}

uint32_t kly_tile_room_count(const KlyTileBuild *b) { return b->rooms.len; }

uint32_t kly_tile_room_doors(const KlyTileBuild *b, KlyIVec3List *out) {
    if (out) kly_vec_foreach(const KlyIVec3, p, &b->doors) kly_vec_push(out, *p);
    return b->doors.len;
}

uint32_t kly_tile_room_unreachable(const KlyTileBuild *b) { return b->unreachable; }

/* ---- Line ---- */

typedef KlyVec(KlyIVec3) CellPath;

static void raster_segment(CellPath *path, int32_t x0, int32_t z0, int32_t x1, int32_t z1, int32_t y, bool four) {
    int32_t dx = abs(x1 - x0), dz = -abs(z1 - z0);
    int32_t sx = x0 < x1 ? 1 : -1, sz = z0 < z1 ? 1 : -1;
    int32_t err = dx + dz;
    int32_t x = x0, z = z0;
    for (;;) {
        if (!path->len || kly_vec_last(path).x != x || kly_vec_last(path).z != z) kly_vec_push(path, kly_iv3(x, y, z));
        if (x == x1 && z == z1) break;
        int32_t e2 = 2 * err;
        bool mx = e2 >= dz, mz = e2 <= dx;
        if (mx && mz && four) {
            /* split the diagonal step into two straight ones */
            x += sx;
            err += dz;
            kly_vec_push(path, kly_iv3(x, y, z));
            z += sz;
            err += dx;
            continue;
        }
        if (mx) { err += dz; x += sx; }
        if (mz) { err += dx; z += sz; }
    }
}

static void line_masks(const CellPath *path, KlyCellMap *masks) {
    for (uint32_t i = 0; i < path->len; ++i) {
        KlyIVec3 c = path->data[i];
        KlyIVec3 key = kly_iv3(c.x, c.y, c.z);
        uint64_t m = kly_cell_map_get_or(masks, key, 0);
        if (i > 0) {
            int k = kly_connect_index(path->data[i - 1].x - c.x, path->data[i - 1].z - c.z);
            if (k >= 0) m |= 1u << k;
        }
        if (i + 1 < path->len) {
            int k = kly_connect_index(path->data[i + 1].x - c.x, path->data[i + 1].z - c.z);
            if (k >= 0) m |= 1u << k;
        }
        kly_cell_map_set(masks, key, m | 0x100u); /* bit 8: present */
    }
}

static bool line_mask_ok(const KlyTileBuild *b, uint8_t mask) {
    const LayerTables *L = tiles_layer(b->ts, KLY_TILE_LAYER_STRUCTURE);
    if (!L->has_connects) return false;
    TMask m = L->connects[mask];
    if (b->tag_line) {
        int32_t t = __builtin_ctz(b->tag_line);
        tmask_and(&m, &L->tag[t]);
    }
    return tmask_any(&m);
}

bool kly_tile_line(KlyTileBuild *b, const int32_t (*pts)[2], uint32_t count, int32_t y, KlyTileChanges *ch) {
    finish_pending(b, ch);
    if (!count) return false;
    bool ok = false;
    KlyCellMap masks = { 0 };
    for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
        CellPath path = { 0 };
        kly_cell_map_clear(&masks);
        for (uint32_t i = 0; i + 1 < count; ++i)
            raster_segment(&path, pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], y, attempt == 1);
        if (count == 1) kly_vec_push(&path, kly_iv3(pts[0][0], y, pts[0][1]));
        line_masks(&path, &masks);
        ok = true;
        for (uint32_t i = 0; i < masks.count; ++i) {
            KlyIVec3 c = masks.keys[i];
            uint64_t ev;
            uint8_t m = (uint8_t)masks.values[i];
            if (kly_cell_map_get(&b->intents[KLY_INTENT_SRC_LINE], masks.keys[i], &ev)) m |= unpack_intent(ev).connects;
            (void)c;
            if (!line_mask_ok(b, m)) ok = false;
        }
        kly_vec_free(&path);
        if (!ok && attempt == 0) continue;
    }
    for (uint32_t i = 0; i < masks.count; ++i) {
        KlyIVec3 c = masks.keys[i];
        uint64_t ev;
        KlyTileIntent in = { 0 };
        if (kly_cell_map_get(&b->intents[KLY_INTENT_SRC_LINE], masks.keys[i], &ev)) in = unpack_intent(ev);
        in.connects |= (uint8_t)masks.values[i];
        in.tags |= b->tag_line;
        in.flags |= KLY_INTENT_PRESENT | KLY_INTENT_HAS_CONNECTS | KLY_INTENT_EXTERIOR;
        set_source_intent(b, KLY_INTENT_SRC_LINE, c.x, c.y, c.z, &in, ch);
    }
    kly_cell_map_free(&masks);
    return ok;
}

/* ---- manual tools ---- */

static void record_tile(KlyTileChanges *ch, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell before,
                        KlyTileCell after) {
    if (ch && !kly_tile_cell_eq(before, after)) kly_vec_push(&ch->tiles, (KlyTileChange){ kly_iv3(x, y, z), layer, before, after });
}

/* A tile changed by hand: its dependents are checked by the next solve,
 * unless the build is in manual mode. */
static void queue_tile_change(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    if (b->mode == KLY_TILE_MODE_AUTO) kly_tile_dirty_add_flags(&b->dirty, x, y, z, KLY_DIRTY_TILE(layer));
}

static bool valid_variant(const KlyTileBuild *b, uint32_t layer, KlyTileCell v) {
    return layer < KLY_TILE_LAYER_COUNT && v.tile < b->ts->tiles.len && b->ts->tiles.data[v.tile].layer == layer &&
           tiles_variant_of(b->ts, v) >= 0;
}

bool kly_tile_place(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell variant,
                    KlyTileChanges *ch) {
    finish_pending(b, ch);
    KlyTileCell v = kly_tile_cell_variant(variant);
    if (!valid_variant(b, layer, v)) return false;
    KlyTileCell nw = kly_tile_cell_with_state(v, KLY_TILE_STATE_MANUAL);
    KlyTileCell cur = kly_tile_grid_get(b->grid, x, y, z, layer);
    if (kly_tile_cell_eq(cur, nw)) return true;
    kly_tile_grid_set(b->grid, x, y, z, layer, nw);
    record_tile(ch, x, y, z, layer, cur, nw);
    /* a state-only change (overriding a tile with itself) cannot break a neighbour */
    if (!kly_tile_cell_eq(kly_tile_cell_variant(cur), v)) queue_tile_change(b, x, y, z, layer);
    return true;
}

bool kly_tile_place_named(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, const char *tile,
                          uint32_t rotation, bool mirror, KlyTileChanges *ch) {
    int32_t t = tile ? kly_tileset_find_tile(b->ts, tile) : -1;
    if (t < 0 || rotation > 3) return false;
    return kly_tile_place(b, x, y, z, layer, kly_tile_cell((uint16_t)t, kly_xform(rotation, mirror)), ch);
}

bool kly_tile_remove(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileChanges *ch) {
    finish_pending(b, ch);
    if (layer >= KLY_TILE_LAYER_COUNT) return false;
    KlyTileCell cur = kly_tile_grid_get(b->grid, x, y, z, layer);
    if (cur.tile == KLY_TILE_NONE) return false;
    kly_tile_grid_set(b->grid, x, y, z, layer, KLY_TILE_CELL_NONE);
    record_tile(ch, x, y, z, layer, cur, KLY_TILE_CELL_NONE);
    queue_tile_change(b, x, y, z, layer);
    return true;
}

bool kly_tile_eyedrop(const KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell *variant,
                      KlyTileState *state) {
    KlyTileCell c = layer < KLY_TILE_LAYER_COUNT ? kly_tile_grid_get(b->grid, x, y, z, layer) : KLY_TILE_CELL_NONE;
    if (variant) *variant = kly_tile_cell_variant(c);
    if (state) *state = c.tile == KLY_TILE_NONE ? KLY_TILE_STATE_AUTO : kly_tile_cell_state(c);
    return c.tile != KLY_TILE_NONE;
}

bool kly_tile_pin(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, const KlyTileCell *choice,
                  KlyTileChanges *ch) {
    if (choice) return kly_tile_place(b, x, y, z, layer, *choice, ch);
    finish_pending(b, ch);
    if (layer >= KLY_TILE_LAYER_COUNT) return false;
    KlyTileCell cur = kly_tile_grid_get(b->grid, x, y, z, layer);
    if (cur.tile == KLY_TILE_NONE || !valid_variant(b, layer, kly_tile_cell_variant(cur))) return false;
    if (kly_tile_cell_locked(cur)) return true; /* already locked (pinned or manual) */
    KlyTileCell nw = kly_tile_cell_with_state(cur, KLY_TILE_STATE_PINNED);
    kly_tile_grid_set(b->grid, x, y, z, layer, nw);
    record_tile(ch, x, y, z, layer, cur, nw);
    return true;
}

bool kly_tile_unpin(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileChanges *ch) {
    finish_pending(b, ch);
    if (layer >= KLY_TILE_LAYER_COUNT) return false;
    KlyTileCell cur = kly_tile_grid_get(b->grid, x, y, z, layer);
    if (!kly_tile_cell_locked(cur)) return false;
    KlyTileCell nw = kly_tile_cell_variant(cur);
    kly_tile_grid_set(b->grid, x, y, z, layer, nw);
    record_tile(ch, x, y, z, layer, cur, nw);
    /* an override handed back may break the rules: let the solver look at it */
    if (b->mode == KLY_TILE_MODE_AUTO) kly_tile_dirty_add_flags(&b->dirty, x, y, z, KLY_DIRTY_CHECK(layer));
    return true;
}

static void recheck_visit(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    (void)c;
    kly_tile_dirty_add_flags(&((KlyTileBuild *)user)->dirty, x, y, z, KLY_DIRTY_CHECK(layer));
}

void kly_tile_build_recheck(KlyTileBuild *b, KlyCellBox box) {
    finish_pending(b, NULL);
    kly_tile_grid_visit(b->grid, box, recheck_visit, b);
}

void kly_tile_reroll(KlyTileBuild *b, KlyCellBox box, uint64_t seed, KlyTileChanges *ch) {
    finish_pending(b, ch);
    if (kly_cell_box_empty(box)) return;
    kly_vec_push(&b->rerolls, (Reroll){ box, seed });
}

/* ---- propagation ---- */

static void solve_add(KlyCellMap *m, int32_t x, int32_t y, int32_t z, uint32_t layer, bool required) {
    KlyIVec3 key = kly_iv3(x, y, z);
    uint64_t bits = SOLVE_LAYER(layer) | (required ? SOLVE_REQUIRED(layer) : 0u);
    uint64_t *v = kly_cell_map_get_ptr(m, key);
    if (v) *v |= bits;
    else kly_cell_map_set(m, key, bits);
}

static void touch(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    KlyIVec3 key = kly_iv3(x, y, z);
    uint64_t *v = kly_cell_map_get_ptr(&b->touched, key);
    if (v) *v |= 1u << layer;
    else kly_cell_map_set(&b->touched, key, 1u << layer);
}

/* Queues an AUTO entry for repair when its current tile breaks a rule.
 * Locked entries are never re-solved (the final pass reports them). */
static void consider(KlyTileBuild *b, KlyCellMap *solve, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    b->checked++;
    touch(b, x, y, z, layer);
    KlyTileCell c = kly_tile_grid_get(b->grid, x, y, z, layer);
    if (c.tile == KLY_TILE_NONE || kly_tile_cell_locked(c)) return;
    if (kly_tile_grid_check_cell(b->grid, b->ts, x, y, z, layer, KLY_RULES_ALL, b->d.ground_y, NULL)) return;
    solve_add(solve, x, y, z, layer, false);
}

/* The tile at (x, y, z, layer) changed: check it (an AUTO tile restored by
 * undo may no longer fit) and what depends on it. */
static void check_dependents(KlyTileBuild *b, KlyCellMap *solve, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    consider(b, solve, x, y, z, layer);
    for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f)
        consider(b, solve, x + kly_face_dx(f), y + kly_face_dy(f), z + kly_face_dz(f), layer);
    KlyTileCell host = kly_tile_grid_get(b->grid, x, y, z, layer);
    int32_t hv = host.tile == KLY_TILE_NONE ? -1 : tiles_variant_of(b->ts, host);
    for (uint32_t up = layer + 1; up < KLY_TILE_LAYER_COUNT; ++up) {
        const LayerTables *U = tiles_layer(b->ts, up);
        if (!U->hosted[layer]) continue;
        KlyTileCell c = kly_tile_grid_get(b->grid, x, y, z, up);
        if (c.tile != KLY_TILE_NONE) {
            consider(b, solve, x, y, z, up);
            continue;
        }
        /* An empty higher layer was solved against the old host. Re-evaluate
         * it when the new host can hold something there (a wall_door can
         * take a door, a window can't), the cell is part of the build, and
         * the round that changed the host didn't just solve it too. */
        const TMask *allowed = hv < 0 ? &U->hosted_none[layer] : &U->hosted[layer][hv];
        if (!tmask_any(allowed) || (kly_cell_map_get_or(&b->solved, kly_iv3(x, y, z), 0) & (1u << up))) continue;
        b->checked++;
        touch(b, x, y, z, up);
        if (has_intent(b, x, y, z)) solve_add(solve, x, y, z, up, false);
    }
}

typedef struct RerollVisit {
    KlyTileBuild *b;
    KlyCellMap *solve;
} RerollVisit;

/* Turns the queued changes into the first solve set. */
static void gather(KlyTileBuild *b, KlyCellMap *solve) {
    const KlyCellMap *d = &b->dirty.cells;
    TileEventList cleared = { 0 };
    /* 1. Intent changes: re-solve, or clear the AUTO tiles of cells that lost it. */
    for (uint32_t i = 0; i < d->count; ++i) {
        if (!(d->values[i] & KLY_DIRTY_INTENT)) continue;
        KlyIVec3 c = d->keys[i];
        bool present = has_intent(b, c.x, c.y, c.z);
        for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
            KlyTileCell t = kly_tile_grid_get(b->grid, c.x, c.y, c.z, l);
            touch(b, c.x, c.y, c.z, l);
            if (kly_tile_cell_locked(t)) continue;
            if (present) {
                solve_add(solve, c.x, c.y, c.z, l, true);
            } else if (t.tile != KLY_TILE_NONE) {
                kly_tile_grid_set(b->grid, c.x, c.y, c.z, l, KLY_TILE_CELL_NONE);
                kly_vec_push(&b->cleared, ((KlyTileChange){ c, l, t, KLY_TILE_CELL_NONE }));
                kly_vec_push(&cleared, ((TileEvent){ c, l }));
            }
        }
    }
    /* 2. Rerolls: every AUTO entry of a cell with intent. */
    kly_vec_foreach(Reroll, r, &b->rerolls) {
        for (int32_t y = r->box.min[1]; y < r->box.max[1]; ++y)
            for (int32_t z = r->box.min[2]; z < r->box.max[2]; ++z)
                for (int32_t x = r->box.min[0]; x < r->box.max[0]; ++x) {
                    if (!has_intent(b, x, y, z)) continue;
                    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l)
                        if (!kly_tile_cell_locked(kly_tile_grid_get(b->grid, x, y, z, l))) solve_add(solve, x, y, z, l, true);
                }
    }
    /* 3. Tile changes (after the clears above, so dependents see the new grid). */
    for (uint32_t i = 0; i < d->count; ++i) {
        KlyIVec3 c = d->keys[i];
        for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
            if (d->values[i] & KLY_DIRTY_TILE(l)) check_dependents(b, solve, c.x, c.y, c.z, l);
            if (d->values[i] & KLY_DIRTY_CHECK(l)) consider(b, solve, c.x, c.y, c.z, l);
        }
    }
    kly_vec_foreach(TileEvent, e, &cleared) check_dependents(b, solve, e->cell.x, e->cell.y, e->cell.z, e->layer);
    kly_vec_free(&cleared);
}

/* ---- solve jobs ---- */

typedef struct OutsideCtx {
    const KlyTileGrid *grid;
    bool free_manual;
} OutsideCtx;

static inline KlyTileCell fixed_cell(const KlyTileGrid *g, int32_t x, int32_t y, int32_t z, uint32_t layer,
                                     bool free_manual) {
    KlyTileCell c = kly_tile_grid_get(g, x, y, z, layer);
    if (free_manual && c.tile != KLY_TILE_NONE && kly_tile_cell_state(c) == KLY_TILE_STATE_MANUAL) return KLY_TILE_CELL_NONE;
    return c;
}

static KlyTileCell job_outside(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    const OutsideCtx *o = user;
    return fixed_cell(o->grid, x, y, z, layer, o->free_manual);
}

/* Solves the job's current solve set with everything else fixed. With
 * free_manual, manual tiles are treated as absent (to tell whether they
 * caused a contradiction). */
static void attempt_run(const SolveJob *j, KlyWfc *w, bool free_manual, Attempt *a) {
    const KlyTileBuild *b = j->b;
    KlyCellBox box = { { 0, 0, 0 }, { 0, 0, 0 } };
    for (uint32_t i = 0; i < j->cells.count; ++i) {
        KlyIVec3 c = j->cells.keys[i];
        KlyCellBox cb = kly_cell_box(c.x, c.y, c.z, c.x + 1, c.y + 1, c.z + 1);
        box = i ? kly_cell_box_union(box, cb) : cb;
    }
    uint64_t vol = kly_cell_box_volume(box);
    a->box = box;
    a->out = KLY_NEW_ARRAY(KlyTileCell, vol * KLY_TILE_LAYER_COUNT);
    a->write = (uint8_t *)kly_calloc(vol, KLY_TILE_LAYER_COUNT);
    a->solve_cells = 0;
    KlyTileIntent *intents = KLY_NEW_ARRAY(KlyTileIntent, vol);
    for (int32_t y = box.min[1]; y < box.max[1]; ++y)
        for (int32_t z = box.min[2]; z < box.max[2]; ++z)
            for (int32_t x = box.min[0]; x < box.max[0]; ++x) {
                uint32_t i = kly_wfc_cell_index(box, x, y, z);
                uint64_t bits = kly_cell_map_get_or(&j->cells, kly_iv3(x, y, z), 0);
                intents[i] = kly_tile_build_intent(b, x, y, z);
                for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
                    uint64_t k = (uint64_t)l * vol + i;
                    if (bits & SOLVE_LAYER(l)) {
                        a->out[k] = kly_tile_cell(KLY_TILE_SOLVE, 0);
                        a->write[k] = 1;
                        a->solve_cells++;
                    } else {
                        a->out[k] = fixed_cell(b->grid, x, y, z, l, free_manual);
                    }
                }
            }
    OutsideCtx oc = { b->grid, free_manual };
    KlyWfcProblem p = { 0 };
    p.ts = b->ts;
    p.box = box;
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) p.cells[l] = a->out + (uint64_t)l * vol;
    p.intents = intents;
    p.outside = job_outside;
    p.outside_user = &oc;
    p.ground_y = b->d.ground_y;
    p.seed = j->seed;
    kly_wfc_solve(w, &p, &a->result);
    kly_free(intents);
}

/* Contradiction: release the AUTO tiles around the failed cells (one ring)
 * so the next attempt may change them too. Empty cells join only when they
 * have intent (the solver must not fill empty space). */
static bool job_grow(SolveJob *j, const KlyWfcFailureList *fails) {
    const KlyTileBuild *b = j->b;
    bool grew = false;
    kly_vec_foreach(const KlyWfcFailure, f, fails) {
        for (int32_t dy = -1; dy <= 1; ++dy)
            for (int32_t dz = -1; dz <= 1; ++dz)
                for (int32_t dx = -1; dx <= 1; ++dx) {
                    int32_t x = f->cell.x + dx, y = f->cell.y + dy, z = f->cell.z + dz;
                    KlyIVec3 key = kly_iv3(x, y, z);
                    uint64_t bits = kly_cell_map_get_or(&j->cells, key, 0);
                    if (bits & SOLVE_LAYER(f->layer)) continue;
                    KlyTileCell c = kly_tile_grid_get(b->grid, x, y, z, f->layer);
                    if (kly_tile_cell_locked(c)) continue;
                    if (c.tile == KLY_TILE_NONE && !has_intent(b, x, y, z)) continue;
                    kly_cell_map_set(&j->cells, key, bits | SOLVE_LAYER(f->layer));
                    grew = true;
                }
    }
    return grew;
}

static void job_run(void *arg) {
    SolveJob *j = arg;
    KlyWfc *w = kly_wfc_create();
    for (;;) {
        attempt_free(&j->main);
        attempt_run(j, w, false, &j->main);
        j->attempts++;
        if (j->main.result.ok || j->attempts > j->b->d.max_spread) break;
        if (!job_grow(j, &j->main.result.failures)) break;
    }
    if (!j->main.result.ok) {
        Attempt cf = { 0 };
        attempt_run(j, w, true, &cf);
        j->override_caused = cf.result.ok;
        attempt_free(&cf);
        j->rejected = !j->required;
    }
    kly_wfc_destroy(w);
}

/* Splits a solve set into clusters (touching cells share one, clusters are
 * at least one fixed cell apart) and creates their jobs in cluster order. */
static void make_jobs(KlyTileBuild *b, const KlyCellMap *solve, bool rerolls) {
    if (!solve->count) return;
    KlyCellBoxList boxes = { 0 };
    KlyCellMap block_of = { 0 };
    block_boxes(solve, &boxes, &block_of);
    uint32_t *group = KLY_NEW_ARRAY(uint32_t, boxes.len);
    merge_boxes(&boxes, group);
    uint32_t first = b->jobs.len;
    for (uint32_t i = 0; i < boxes.len; ++i) {
        SolveJob *j = KLY_NEW(SolveJob);
        j->b = b;
        j->seed_box = boxes.data[i];
        j->seed = kly_wfc_region_seed(b->d.seed, boxes.data[i]);
        for (uint32_t r = 0; rerolls && r < b->rerolls.len; ++r)
            if (kly_cell_box_overlaps(boxes.data[i], b->rerolls.data[r].box))
                j->seed = kly_hash_combine(j->seed, b->rerolls.data[r].seed);
        kly_vec_push(&b->jobs, j);
    }
    for (uint32_t i = 0; i < solve->count; ++i) {
        KlyIVec3 c = solve->keys[i];
        uint64_t pre = kly_cell_map_get_or(&block_of, kly_iv3(c.x >> 2, c.y >> 2, c.z >> 2), 0);
        SolveJob *j = b->jobs.data[first + group[pre]];
        kly_cell_map_set(&j->cells, solve->keys[i], solve->values[i]);
        if (solve->values[i] & SOLVE_REQUIRED_ANY) j->required = true;
    }
    kly_free(group);
    kly_cell_map_free(&block_of);
    kly_vec_free(&boxes);
}

/* Runs the queued jobs: on the job system when there is one (results only
 * depend on the grid, which nothing changes until they are applied). */
static void run_jobs(KlyTileBuild *b, bool wait) {
    for (uint32_t i = 0; i < b->jobs.len; ++i) {
        if (b->d.jobs) kly_job_submit(b->d.jobs, job_run, b->jobs.data[i], KLY_JOB_NORMAL, &b->counter);
        else job_run(b->jobs.data[i]);
    }
    if (wait && b->d.jobs && b->jobs.len) kly_job_wait(b->d.jobs, &b->counter);
}

uint32_t kly_tile_build_solve_async(KlyTileBuild *b) {
    finish_pending(b, NULL);
    if (b->mode == KLY_TILE_MODE_MANUAL) return 0;
    KlyCellMap solve = { 0 };
    b->checked = 0;
    kly_cell_map_clear(&b->touched);
    gather(b, &solve);
    kly_tile_dirty_clear(&b->dirty);
    make_jobs(b, &solve, true);
    kly_vec_clear(&b->rerolls);
    kly_cell_map_free(&solve);
    b->submitted = true;
    /* Submit after every cluster is set up: results depend only on the grid. */
    run_jobs(b, false);
    return b->jobs.len;
}

bool kly_tile_build_busy(const KlyTileBuild *b) {
    return atomic_load(&((KlyTileBuild *)b)->counter.pending) > 0;
}

static void push_conflict(KlyTileBuild *b, KlyIVec3 cell, uint32_t layer, uint32_t kind, uint32_t cause,
                          uint32_t rule, KlyIVec3 other, uint32_t other_layer) {
    KlyTileConflict c = { cell, layer, (uint8_t)kind, (uint8_t)cause, (uint8_t)rule, other, other_layer };
    kly_vec_push(&b->conflicts, c);
}

/* Writes a finished job back; changed entries become events. */
static void apply_job(KlyTileBuild *b, SolveJob *j, KlyTileChanges *ch, TileEventList *events) {
    const Attempt *a = &j->main;
    if (!b->stats.regions) b->stats.seed = j->seed;
    b->stats.regions++;
    b->stats.cells += a->solve_cells;
    b->stats.decisions += a->result.decisions;
    b->stats.backtracks += a->result.backtracks;
    b->stats.restarts += a->result.restarts;
    b->stats.spread += j->attempts ? j->attempts - 1 : 0;
    if (j->rejected) return; /* kept as it was; the final pass reports what is still broken */
    uint64_t vol = kly_cell_box_volume(a->box);
    for (int32_t y = a->box.min[1]; y < a->box.max[1]; ++y)
        for (int32_t z = a->box.min[2]; z < a->box.max[2]; ++z)
            for (int32_t x = a->box.min[0]; x < a->box.max[0]; ++x) {
                uint32_t i = kly_wfc_cell_index(a->box, x, y, z);
                for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
                    uint64_t k = (uint64_t)l * vol + i;
                    if (!a->write[k]) continue;
                    touch(b, x, y, z, l);
                    KlyIVec3 key = kly_iv3(x, y, z);
                    kly_cell_map_set(&b->solved, key, kly_cell_map_get_or(&b->solved, key, 0) | (1u << l));
                    KlyTileCell before = kly_tile_grid_get(b->grid, x, y, z, l);
                    if (!kly_tile_grid_set(b->grid, x, y, z, l, a->out[k])) continue;
                    record_tile(ch, x, y, z, l, before, kly_tile_grid_get(b->grid, x, y, z, l));
                    kly_vec_push(events, ((TileEvent){ kly_iv3(x, y, z), l }));
                }
            }
    uint32_t cause = j->override_caused ? KLY_CAUSE_OVERRIDE : KLY_CAUSE_SOLVER;
    kly_vec_foreach(KlyWfcFailure, f, &a->result.failures) {
        kly_vec_push(&b->failures, *f);
        push_conflict(b, f->cell, f->layer, KLY_CONFLICT_FAILED, cause, 0, f->cell, f->layer);
    }
}

bool kly_tile_build_apply(KlyTileBuild *b, KlyTileChanges *ch) {
    if (b->d.jobs && b->jobs.len) kly_job_wait(b->d.jobs, &b->counter);
    kly_vec_clear(&b->failures);
    kly_vec_clear(&b->conflicts);
    memset(&b->stats, 0, sizeof b->stats);
    if (!b->submitted) return true;
    b->submitted = false;
    if (ch) kly_vec_foreach(KlyTileChange, c, &b->cleared) kly_vec_push(&ch->tiles, *c);
    kly_vec_clear(&b->cleared);
    /* Rounds: apply the clusters in order, then check what the new tiles
     * broke and solve that, until nothing more is incompatible. */
    for (uint32_t round = 1;; ++round) {
        TileEventList events = { 0 };
        kly_cell_map_clear(&b->solved);
        if (b->jobs.len) b->stats.rounds++;
        for (uint32_t ji = 0; ji < b->jobs.len; ++ji) {
            apply_job(b, b->jobs.data[ji], ch, &events);
            job_free(b->jobs.data[ji]);
        }
        kly_vec_clear(&b->jobs);
        KlyCellMap solve = { 0 };
        kly_vec_foreach(TileEvent, e, &events) check_dependents(b, &solve, e->cell.x, e->cell.y, e->cell.z, e->layer);
        kly_vec_free(&events);
        if (solve.count && round < b->d.max_rounds) {
            make_jobs(b, &solve, false);
            run_jobs(b, true);
        }
        kly_cell_map_free(&solve);
        if (!b->jobs.len) break;
    }
    /* Final pass: whatever this solve looked at and is still broken. */
    for (uint32_t i = 0; i < b->touched.count; ++i) {
        KlyIVec3 c = b->touched.keys[i];
        for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
            if (!(b->touched.values[i] & (1u << l))) continue;
            KlyTileViolation v;
            if (kly_tile_grid_check_cell(b->grid, b->ts, c.x, c.y, c.z, l, KLY_RULES_ALL, b->d.ground_y, &v)) continue;
            bool locked = kly_tile_cell_locked(kly_tile_grid_get(b->grid, c.x, c.y, c.z, l));
            push_conflict(b, c, l, locked ? KLY_CONFLICT_LOCKED : KLY_CONFLICT_KEPT, v.cause, v.rule, v.other,
                          v.other_layer);
        }
    }
    kly_cell_map_clear(&b->touched);
    kly_cell_map_clear(&b->solved);
    b->stats.checked = b->checked;
    b->stats.failures = b->failures.len;
    b->stats.conflicts = b->conflicts.len;
    return b->failures.len == 0;
}

bool kly_tile_build_solve(KlyTileBuild *b, KlyTileChanges *ch) {
    finish_pending(b, ch);
    if (b->mode == KLY_TILE_MODE_MANUAL) return true;
    kly_tile_build_solve_async(b);
    return kly_tile_build_apply(b, ch);
}

const KlyWfcFailure *kly_tile_build_failures(const KlyTileBuild *b, uint32_t *count) {
    if (count) *count = b->failures.len;
    return b->failures.data;
}

const KlyTileConflict *kly_tile_build_conflicts(const KlyTileBuild *b, uint32_t *count) {
    if (count) *count = b->conflicts.len;
    return b->conflicts.data;
}

KlyTileSolveStats kly_tile_build_stats(const KlyTileBuild *b) { return b->stats; }

/* ---- undo / redo ---- */

static void apply_changes(KlyTileBuild *b, const KlyTileChanges *c, bool undo) {
    finish_pending(b, NULL);
    uint32_t n;
    /* Intent is restored without queueing a re-solve: the recorded tiles
     * already are the solve that matches it. */
    n = c->voxels.len;
    for (uint32_t k = 0; k < n; ++k) {
        const KlyVoxelChange *v = &c->voxels.data[undo ? n - 1 - k : k];
        set_voxel(b, v->cell.x, v->cell.y, v->cell.z, undo ? v->before : v->after, false);
    }
    n = c->intents.len;
    for (uint32_t k = 0; k < n; ++k) {
        const KlyIntentChange *v = &c->intents.data[undo ? n - 1 - k : k];
        KlyTileIntent in = undo ? v->before : v->after;
        KlyIVec3 key = kly_iv3(v->cell.x, v->cell.y, v->cell.z);
        if (in.flags) kly_cell_map_set(&b->intents[v->source], key, pack_intent(in));
        else kly_cell_map_remove(&b->intents[v->source], key);
    }
    n = c->rooms.len;
    for (uint32_t k = 0; k < n; ++k) {
        const KlyRoomChange *v = &c->rooms.data[undo ? n - 1 - k : k];
        bool add = v->added != undo;
        int32_t at = room_find(b, v->id);
        if (add && at < 0) {
            uint32_t pos = 0;
            while (pos < b->rooms.len && b->rooms.data[pos].id < v->id) pos++;
            kly_vec_insert_at(&b->rooms, pos, (Room){ v->id, v->box });
            if (v->id >= b->next_room_id) b->next_room_id = v->id + 1;
        } else if (!add && at >= 0) {
            kly_vec_remove_at(&b->rooms, (uint32_t)at);
        }
    }
    if (n) rooms_rebuild(b, false);
    /* Tiles and their states come back exactly; their neighbours are
     * checked by the next solve like any other tile change. */
    n = c->tiles.len;
    for (uint32_t k = 0; k < n; ++k) {
        const KlyTileChange *v = &c->tiles.data[undo ? n - 1 - k : k];
        if (kly_tile_grid_set(b->grid, v->cell.x, v->cell.y, v->cell.z, v->layer, undo ? v->before : v->after))
            queue_tile_change(b, v->cell.x, v->cell.y, v->cell.z, v->layer);
    }
}

void kly_tile_changes_undo(KlyTileBuild *b, const KlyTileChanges *c) { apply_changes(b, c, true); }
void kly_tile_changes_redo(KlyTileBuild *b, const KlyTileChanges *c) { apply_changes(b, c, false); }

void kly_tile_build_queue_get(KlyTileBuild *b, KlyTileQueue *out) {
    finish_pending(b, NULL);
    memset(out, 0, sizeof *out);
    for (uint32_t i = 0; i < b->dirty.cells.count; ++i) {
        KlyIVec3 c = b->dirty.cells.keys[i];
        kly_tile_dirty_add_flags(&out->dirty, c.x, c.y, c.z, (uint32_t)b->dirty.cells.values[i]);
    }
    kly_vec_foreach(Reroll, r, &b->rerolls) {
        kly_vec_push(&out->reroll_boxes, r->box);
        kly_vec_push(&out->reroll_seeds, r->seed);
    }
}

void kly_tile_build_queue_set(KlyTileBuild *b, const KlyTileQueue *q, bool replace) {
    finish_pending(b, NULL);
    if (replace) {
        kly_tile_dirty_clear(&b->dirty);
        kly_vec_clear(&b->rerolls);
    }
    for (uint32_t i = 0; i < q->dirty.cells.count; ++i) {
        KlyIVec3 c = q->dirty.cells.keys[i];
        kly_tile_dirty_add_flags(&b->dirty, c.x, c.y, c.z, (uint32_t)q->dirty.cells.values[i]);
    }
    for (uint32_t i = 0; i < q->reroll_boxes.len; ++i)
        kly_vec_push(&b->rerolls, (Reroll){ q->reroll_boxes.data[i], q->reroll_seeds.data[i] });
}

void kly_tile_queue_free(KlyTileQueue *q) {
    kly_tile_dirty_free(&q->dirty);
    kly_vec_free(&q->reroll_boxes);
    kly_vec_free(&q->reroll_seeds);
}

/* ---- zone sections with intent ---- */

/* Intent read from a section, staged so a malformed one changes nothing. */
typedef struct IntentEntry {
    int32_t x, y, z;
    uint64_t v;   /* voxel value, packed intent or dirty flags */
} IntentEntry;
typedef KlyVec(IntentEntry) IntentEntryVec;

typedef struct IntentStage {
    bool has_params;
    uint64_t seed;
    int32_t ground_y;
    uint32_t mode;
    uint32_t next_room_id;
    IntentEntryVec voxels;
    IntentEntryVec intents[KLY_INTENT_SRC_COUNT];
    KlyVec(Room) rooms;
    IntentEntryVec dirty;
    KlyVec(Reroll) rerolls;
} IntentStage;

static void stage_free(IntentStage *st) {
    kly_vec_free(&st->voxels);
    for (int s = 0; s < KLY_INTENT_SRC_COUNT; ++s) kly_vec_free(&st->intents[s]);
    kly_vec_free(&st->rooms);
    kly_vec_free(&st->dirty);
    kly_vec_free(&st->rerolls);
}

static int entry_yzx_cmp(const void *pa, const void *pb) {
    const IntentEntry *a = pa, *b = pb;
    if (a->y != b->y) return a->y < b->y ? -1 : 1;
    if (a->z != b->z) return a->z < b->z ? -1 : 1;
    if (a->x != b->x) return a->x < b->x ? -1 : 1;
    return 0;
}

static bool section_owns(const KlyTileSection *s, int32_t x, int32_t y, int32_t z) {
    if (!kly_cell_box_contains(s->box, x, y, z)) return false;
    return !s->owner || s->owner(s->owner_user, x, y, z) == s->owner_key;
}

/* Entries of a map the section owns; sorted by (y, z, x) unless keep_order. */
static void owned_entries(const KlyCellMap *m, const KlyTileSection *s, bool keep_order, IntentEntryVec *out) {
    for (uint32_t i = 0; i < m->count; ++i) {
        KlyIVec3 c = m->keys[i];
        if (section_owns(s, c.x, c.y, c.z)) kly_vec_push(out, ((IntentEntry){ c.x, c.y, c.z, m->values[i] }));
    }
    if (!keep_order && out->len > 1) qsort(out->data, out->len, sizeof(IntentEntry), entry_yzx_cmp);
}

/* Everything the section owns, in file order. Rooms and rerolls belong to
 * the owner of their min corner, voxel (x, y, z) to the owner of cell
 * (x, y, z); pending changes keep their queue order. */
static void stage_collect(const KlyTileBuild *b, const KlyTileSection *s, IntentStage *st) {
    memset(st, 0, sizeof *st);
    if (b->submitted) kly_log_warn("tiles section written while a solve is in flight: its pending work is not saved");
    st->has_params = true;
    st->seed = b->d.seed;
    st->ground_y = b->d.ground_y;
    st->mode = b->mode;
    st->next_room_id = b->next_room_id;
    owned_entries(&b->voxels, s, false, &st->voxels);
    for (int src = 0; src < KLY_INTENT_SRC_COUNT; ++src) owned_entries(&b->intents[src], s, false, &st->intents[src]);
    kly_vec_foreach(const Room, r, &b->rooms) /* already in id order */
        if (section_owns(s, r->box.min[0], r->box.min[1], r->box.min[2])) kly_vec_push(&st->rooms, *r);
    owned_entries(&b->dirty.cells, s, true, &st->dirty);
    kly_vec_foreach(const Reroll, r, &b->rerolls)
        if (section_owns(s, r->box.min[0], r->box.min[1], r->box.min[2])) kly_vec_push(&st->rerolls, *r);
}

/* Applies staged intent without queueing anything beyond the saved pending
 * work: the loaded tiles already are the solve that matches it. */
static void stage_commit(KlyTileBuild *b, const IntentStage *st) {
    if (st->has_params) {
        b->d.seed = st->seed;
        b->d.ground_y = st->ground_y;
        b->mode = st->mode == KLY_TILE_MODE_MANUAL ? KLY_TILE_MODE_MANUAL : KLY_TILE_MODE_AUTO;
        if (st->next_room_id > b->next_room_id) b->next_room_id = st->next_room_id;
    }
    kly_vec_foreach(const IntentEntry, e, &st->voxels) set_voxel(b, e->x, e->y, e->z, (uint8_t)e->v, false);
    for (int src = 0; src < KLY_INTENT_SRC_COUNT; ++src)
        kly_vec_foreach(const IntentEntry, e, &st->intents[src])
            kly_cell_map_set(&b->intents[src], kly_iv3(e->x, e->y, e->z), e->v);
    kly_vec_foreach(const Room, r, &st->rooms) {
        int32_t at = room_find(b, r->id);
        if (at >= 0) {
            b->rooms.data[at].box = r->box;
        } else {
            uint32_t pos = 0;
            while (pos < b->rooms.len && b->rooms.data[pos].id < r->id) pos++;
            kly_vec_insert_at(&b->rooms, pos, *r);
        }
        if (r->id >= b->next_room_id) b->next_room_id = r->id + 1;
    }
    if (st->rooms.len) rooms_rebuild(b, false);
    kly_vec_foreach(const IntentEntry, e, &st->dirty)
        kly_tile_dirty_add_flags(&b->dirty, e->x, e->y, e->z, (uint32_t)e->v);
    kly_vec_foreach(const Reroll, r, &st->rerolls) kly_vec_push(&b->rerolls, *r);
}

static const char *const intent_flag_names[] = { "present", "corners", "connects", "exterior" };

/* ---- KDL ---- */

static void tags_to_names(const KlyTileset *ts, uint32_t tags, KlyStrBuf *out) {
    kly_sb_clear(out);
    for (uint32_t t = 0; t < ts->tag_count; ++t) {
        if (!(tags & (1u << t))) continue;
        if (out->len) kly_sb_append_char(out, ' ');
        kly_sb_append_c(out, ts->tags[t]);
    }
}

/* Space-separated names -> bits (tileset tags when ts, else names[]). False
 * on an unknown name, which goes to bad. */
static bool names_to_bits(const char *s, const char *const *names, uint32_t count, const KlyTileset *ts,
                          uint32_t *out, char *bad, size_t bad_size) {
    *out = 0;
    while (s && *s) {
        while (*s == ' ') s++;
        const char *e = s;
        while (*e && *e != ' ') e++;
        if (e == s) break;
        char word[64];
        size_t n = (size_t)(e - s) < sizeof word - 1 ? (size_t)(e - s) : sizeof word - 1;
        memcpy(word, s, n);
        word[n] = 0;
        int32_t bit = -1;
        if (ts) bit = kly_tileset_find_tag(ts, word);
        else
            for (uint32_t i = 0; i < count; ++i)
                if (strcmp(word, names[i]) == 0) bit = (int32_t)i;
        if (bit < 0) {
            snprintf(bad, bad_size, "%s", word);
            return false;
        }
        *out |= 1u << bit;
        s = e;
    }
    return true;
}

static void kdl_ints(KlyKdlDoc *doc, KlyKdlNode *n, const int32_t *v, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) kly_kdl_arg(doc, n, kly_kdl_int(v[i]));
}

static void write_intent_cells(const KlyTileBuild *b, KlyKdlDoc *doc, KlyKdlNode *parent, const char *name,
                               const IntentEntryVec *v) {
    if (!v->len) return;
    KlyKdlNode *list = kly_kdl_add(doc, parent, name);
    KlyStrBuf sb = { 0 };
    kly_vec_foreach(const IntentEntry, e, v) {
        KlyTileIntent in = unpack_intent(e->v);
        KlyKdlNode *c = kly_kdl_add(doc, list, "cell");
        const int32_t p[3] = { e->x, e->y, e->z };
        kdl_ints(doc, c, p, 3);
        if (in.tags) {
            tags_to_names(b->ts, in.tags, &sb);
            kly_kdl_prop(doc, c, "tags", kly_kdl_str(doc, kly_sb_cstr(&sb)));
        }
        if (in.corners) kly_kdl_prop(doc, c, "corners", kly_kdl_int(in.corners));
        if (in.connects) kly_kdl_prop(doc, c, "connects", kly_kdl_int(in.connects));
        kly_sb_clear(&sb);
        for (uint32_t f = 0; f < 4; ++f) {
            if (!(in.flags & (1u << f))) continue;
            if (sb.len) kly_sb_append_char(&sb, ' ');
            kly_sb_append_c(&sb, intent_flag_names[f]);
        }
        kly_kdl_prop(doc, c, "flags", kly_kdl_str(doc, kly_sb_cstr(&sb)));
    }
    kly_sb_free(&sb);
}

/* End of the row of sorted voxels starting at i: same (y, z), gaps of up to
 * two voxels bridged. */
static uint32_t voxel_row_end(const IntentEntryVec *v, uint32_t i) {
    uint32_t e = i + 1;
    while (e < v->len && v->data[e].y == v->data[i].y && v->data[e].z == v->data[i].z &&
           v->data[e].x - v->data[e - 1].x <= 3)
        e++;
    return e;
}

/* Voxel rows along +X, 0 for empty, run-length encoded as "value*count". */
static void write_voxel_rows(KlyKdlDoc *doc, KlyKdlNode *parent, const IntentEntryVec *v) {
    if (!v->len) return;
    KlyKdlNode *list = kly_kdl_add(doc, parent, "voxels");
    char tok[32];
    for (uint32_t i = 0; i < v->len;) {
        const IntentEntry *f = &v->data[i];
        uint32_t e = voxel_row_end(v, i);
        KlyKdlNode *row = kly_kdl_add(doc, list, "row");
        kly_kdl_prop(doc, row, "x", kly_kdl_int(f->x));
        kly_kdl_prop(doc, row, "y", kly_kdl_int(f->y));
        kly_kdl_prop(doc, row, "z", kly_kdl_int(f->z));
        uint32_t run = 0, prev = 0, k = i;
        int32_t last = v->data[e - 1].x;
        for (int32_t x = f->x; x <= last + 1; ++x) {
            bool end = x > last;
            uint32_t val = 0;
            if (!end && v->data[k].x == x) val = (uint32_t)v->data[k++].v;
            if (!end && run && val == prev) {
                run++;
                continue;
            }
            if (run == 1) {
                kly_kdl_arg(doc, row, kly_kdl_int(prev));
            } else if (run > 1) {
                snprintf(tok, sizeof tok, "%u*%u", prev, run);
                kly_kdl_arg(doc, row, kly_kdl_str(doc, tok));
            }
            prev = val;
            run = 1;
        }
        i = e;
    }
}

KlyKdlNode *kly_tile_build_section_write_kdl(const KlyTileBuild *b, const KlyTileSection *s, KlyKdlDoc *doc,
                                             KlyKdlNode *parent) {
    KlyKdlNode *root = kly_tile_section_write_kdl(b->grid, b->ts, s, doc, parent);
    IntentStage st;
    stage_collect(b, s, &st);
    KlyKdlNode *in = kly_kdl_add(doc, root, "intent");
    kly_kdl_prop(doc, in, "seed", kly_kdl_uint(st.seed));
    kly_kdl_prop(doc, in, "ground-y", kly_kdl_int(st.ground_y));
    kly_kdl_prop(doc, in, "mode", kly_kdl_str(doc, st.mode == KLY_TILE_MODE_MANUAL ? "manual" : "auto"));
    kly_kdl_prop(doc, in, "next-room", kly_kdl_int(st.next_room_id));
    write_voxel_rows(doc, in, &st.voxels);
    write_intent_cells(b, doc, in, "manual", &st.intents[KLY_INTENT_SRC_MANUAL]);
    write_intent_cells(b, doc, in, "line", &st.intents[KLY_INTENT_SRC_LINE]);
    kly_vec_foreach(const Room, r, &st.rooms) {
        KlyKdlNode *rn = kly_kdl_add(doc, in, "room");
        kly_kdl_arg(doc, rn, kly_kdl_int(r->id));
        kdl_ints(doc, rn, r->box.min, 3);
        kdl_ints(doc, rn, r->box.max, 3);
    }
    if (st.dirty.len || st.rerolls.len) {
        KlyKdlNode *pn = kly_kdl_add(doc, in, "pending");
        kly_vec_foreach(const IntentEntry, e, &st.dirty) {
            KlyKdlNode *d = kly_kdl_add(doc, pn, "dirty");
            const int32_t p[3] = { e->x, e->y, e->z };
            kdl_ints(doc, d, p, 3);
            kly_kdl_prop(doc, d, "flags", kly_kdl_int((int64_t)e->v));
        }
        kly_vec_foreach(const Reroll, r, &st.rerolls) {
            KlyKdlNode *d = kly_kdl_add(doc, pn, "reroll");
            kdl_ints(doc, d, r->box.min, 3);
            kdl_ints(doc, d, r->box.max, 3);
            kly_kdl_prop(doc, d, "seed", kly_kdl_uint(r->seed));
        }
    }
    stage_free(&st);
    return root;
}

/* count integer arguments starting at first. */
static bool kdl_get_ints(const KlyKdlNode *n, uint32_t first, int32_t *out, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const KlyKdlValue *v = kly_kdl_get_arg(n, first + i);
        if (!v || v->type != KLY_KDL_INT || v->i < INT32_MIN || v->i > INT32_MAX) return false;
        out[i] = (int32_t)v->i;
    }
    return true;
}

static bool read_intent_cell(const KlyTileBuild *b, const KlyKdlNode *c, IntentEntry *out, KlyTilesetError *err) {
    int32_t p[3];
    if (strcmp(c->name, "cell") != 0 || !kdl_get_ints(c, 0, p, 3)) {
        tiles_error(err, c->line, "expected 'cell x y z'");
        return false;
    }
    KlyTileIntent in = { 0 };
    char bad[64];
    uint32_t bits;
    if (!names_to_bits(kly_kdl_as_str(kly_kdl_get_prop(c, "tags"), ""), NULL, 0, b->ts, &in.tags, bad, sizeof bad)) {
        tiles_error(err, c->line, "unknown tag \"%s\"", bad);
        return false;
    }
    if (!names_to_bits(kly_kdl_as_str(kly_kdl_get_prop(c, "flags"), ""), intent_flag_names, 4, NULL, &bits, bad,
                       sizeof bad)) {
        tiles_error(err, c->line, "unknown intent flag \"%s\"", bad);
        return false;
    }
    int64_t corners = kly_kdl_as_int(kly_kdl_get_prop(c, "corners"), 0);
    int64_t connects = kly_kdl_as_int(kly_kdl_get_prop(c, "connects"), 0);
    if (corners < 0 || corners > 255 || connects < 0 || connects > 255 || !bits) {
        tiles_error(err, c->line, "bad intent cell (flags required, corners and connects 0..255)");
        return false;
    }
    in.flags = (uint8_t)bits;
    in.corners = (uint8_t)corners;
    in.connects = (uint8_t)connects;
    *out = (IntentEntry){ p[0], p[1], p[2], pack_intent(in) };
    return true;
}

static bool read_voxel_row(const KlyKdlNode *row, IntentEntryVec *out, KlyTilesetError *err) {
    const KlyKdlValue *px = kly_kdl_get_prop(row, "x"), *py = kly_kdl_get_prop(row, "y"),
                      *pz = kly_kdl_get_prop(row, "z");
    if (strcmp(row->name, "row") != 0 || !px || !py || !pz || px->type != KLY_KDL_INT || py->type != KLY_KDL_INT ||
        pz->type != KLY_KDL_INT) {
        tiles_error(err, row->line, "expected 'row x=.. y=.. z=..'");
        return false;
    }
    if (px->i < INT32_MIN || px->i > INT32_MAX || py->i < INT32_MIN || py->i > INT32_MAX || pz->i < INT32_MIN ||
        pz->i > INT32_MAX) {
        tiles_error(err, row->line, "row position out of range");
        return false;
    }
    int64_t x = px->i; /* 64-bit: a row may end at INT32_MAX */
    for (const KlyKdlEntry *en = row->entries; en; en = en->next) {
        if (en->key) continue;
        long long val = -1, rep = 1;
        if (en->value.type == KLY_KDL_INT) {
            val = en->value.i;
        } else if (en->value.type == KLY_KDL_STRING) {
            char tail;
            if (sscanf(en->value.s, "%lld*%lld%c", &val, &rep, &tail) != 2) val = -1;
        }
        if (val < 0 || val > 255 || rep < 1 || rep > (1 << 24) || x + rep - 1 > INT32_MAX) {
            tiles_error(err, row->line, "bad voxel value");
            return false;
        }
        for (long long k = 0; k < rep; ++k, ++x)
            if (val) kly_vec_push(out, ((IntentEntry){ (int32_t)x, (int32_t)py->i, (int32_t)pz->i, (uint64_t)val }));
    }
    return true;
}

static bool read_pending(const KlyKdlNode *n, IntentStage *st, KlyTilesetError *err) {
    kly_kdl_foreach_child(n, c) {
        int32_t p[6];
        if (strcmp(c->name, "dirty") == 0 && kdl_get_ints(c, 0, p, 3)) {
            int64_t f = kly_kdl_as_int(kly_kdl_get_prop(c, "flags"), 0);
            if (f <= 0 || f > 0xFFFF) {
                tiles_error(err, c->line, "bad dirty flags");
                return false;
            }
            kly_vec_push(&st->dirty, ((IntentEntry){ p[0], p[1], p[2], (uint64_t)f }));
        } else if (strcmp(c->name, "reroll") == 0 && kdl_get_ints(c, 0, p, 6)) {
            Reroll r = { kly_cell_box(p[0], p[1], p[2], p[3], p[4], p[5]),
                         kly_kdl_as_uint(kly_kdl_get_prop(c, "seed"), 0) };
            kly_vec_push(&st->rerolls, r);
        } else {
            tiles_error(err, c->line, "bad pending entry '%s'", c->name);
            return false;
        }
    }
    return true;
}

static bool stage_read_kdl(const KlyTileBuild *b, const KlyKdlNode *in, IntentStage *st, KlyTilesetError *err) {
    st->has_params = true;
    st->seed = kly_kdl_as_uint(kly_kdl_get_prop(in, "seed"), b->d.seed);
    st->ground_y = (int32_t)kly_kdl_as_int(kly_kdl_get_prop(in, "ground-y"), b->d.ground_y);
    const char *mode = kly_kdl_as_str(kly_kdl_get_prop(in, "mode"), "auto");
    st->mode = strcmp(mode, "manual") == 0 ? KLY_TILE_MODE_MANUAL : KLY_TILE_MODE_AUTO;
    int64_t next = kly_kdl_as_int(kly_kdl_get_prop(in, "next-room"), 1);
    st->next_room_id = next > 0 && next <= (int64_t)UINT32_MAX ? (uint32_t)next : 1;
    kly_kdl_foreach_child(in, n) {
        if (strcmp(n->name, "voxels") == 0) {
            kly_kdl_foreach_child(n, row) if (!read_voxel_row(row, &st->voxels, err)) return false;
        } else if (strcmp(n->name, "manual") == 0 || strcmp(n->name, "line") == 0) {
            IntentEntryVec *v = &st->intents[n->name[0] == 'm' ? KLY_INTENT_SRC_MANUAL : KLY_INTENT_SRC_LINE];
            kly_kdl_foreach_child(n, c) {
                IntentEntry e;
                if (!read_intent_cell(b, c, &e, err)) return false;
                kly_vec_push(v, e);
            }
        } else if (strcmp(n->name, "room") == 0) {
            int32_t p[7];
            if (!kdl_get_ints(n, 0, p, 7) || p[0] <= 0) {
                tiles_error(err, n->line, "expected 'room id x0 y0 z0 x1 y1 z1'");
                return false;
            }
            kly_vec_push(&st->rooms, ((Room){ (uint32_t)p[0], kly_cell_box(p[1], p[2], p[3], p[4], p[5], p[6]) }));
        } else if (strcmp(n->name, "pending") == 0) {
            if (!read_pending(n, st, err)) return false;
        } else {
            tiles_error(err, n->line, "unknown node '%s' in intent", n->name);
            return false;
        }
    }
    return true;
}

bool kly_tile_build_section_read_kdl(KlyTileBuild *b, const KlyKdlNode *node, KlyTilesetError *err) {
    finish_pending(b, NULL);
    IntentStage st;
    memset(&st, 0, sizeof st);
    const KlyKdlNode *in = node && strcmp(node->name, "tiles") == 0 ? kly_kdl_child(node, "intent") : NULL;
    /* Intent is staged and the tile reader is atomic, so a failure anywhere
     * leaves the build and its grid untouched. */
    bool ok = !in || stage_read_kdl(b, in, &st, err);
    if (ok) ok = kly_tile_section_read_kdl(b->grid, b->ts, node, err);
    if (ok) stage_commit(b, &st);
    stage_free(&st);
    return ok;
}

/* ---- binary ----
 * Intent block (in a version 3 sidecar, after the rows; empty when the
 * section was written without a build):
 *   u64 seed, vari ground_y, u8 mode, varu next_room_id
 *   varu tag count, str names        tags used, in tileset order
 *   varu voxel rows: vari x y z, varu len, u8 value per voxel (0 = none)
 *   manual, then line intents: varu count, then per cell vari x y z,
 *       varu tags (bits into the name table), u8 corners, connects, flags
 *   varu rooms: varu id, vari x0 y0 z0 x1 y1 z1
 *   varu pending dirty cells: vari x y z, varu flags
 *   varu pending rerolls: vari x0 y0 z0 x1 y1 z1, u64 seed */

static void bin_box(KlyBinWriter *w, KlyCellBox box) {
    for (int k = 0; k < 3; ++k) kly_bin_vari(w, box.min[k]);
    for (int k = 0; k < 3; ++k) kly_bin_vari(w, box.max[k]);
}

/* Coordinates outside int32 mark the reader failed. */
static int32_t bin_read_coord(KlyBinReader *r) {
    int64_t v = kly_bin_read_vari(r);
    if (v < INT32_MIN || v > INT32_MAX) r->failed = true;
    return r->failed ? 0 : (int32_t)v;
}

static KlyCellBox bin_read_box(KlyBinReader *r) {
    KlyCellBox box;
    for (int k = 0; k < 3; ++k) box.min[k] = bin_read_coord(r);
    for (int k = 0; k < 3; ++k) box.max[k] = bin_read_coord(r);
    return box;
}

static void bin_cell(KlyBinWriter *w, const IntentEntry *e) {
    kly_bin_vari(w, e->x);
    kly_bin_vari(w, e->y);
    kly_bin_vari(w, e->z);
}

void kly_tile_build_section_write_bin(const KlyTileBuild *b, const KlyTileSection *s, KlyBinWriter *w) {
    IntentStage st;
    stage_collect(b, s, &st);
    KlyBinWriter iw = { 0 };
    kly_bin_u64(&iw, st.seed);
    kly_bin_vari(&iw, st.ground_y);
    kly_bin_u8(&iw, (uint8_t)st.mode);
    kly_bin_varu(&iw, st.next_room_id);
    /* tag name table: the tags the saved intents use */
    uint32_t used_tags = 0;
    for (int src = 0; src < KLY_INTENT_SRC_COUNT; ++src)
        kly_vec_foreach(const IntentEntry, e, &st.intents[src]) used_tags |= unpack_intent(e->v).tags;
    uint32_t local[KLY_TILE_MAX_TAGS] = { 0 }, nt = 0;
    for (uint32_t t = 0; t < b->ts->tag_count; ++t)
        if (used_tags & (1u << t)) local[t] = 1u << nt++;
    kly_bin_varu(&iw, nt);
    for (uint32_t t = 0; t < b->ts->tag_count; ++t)
        if (used_tags & (1u << t)) kly_bin_str(&iw, b->ts->tags[t]);
    uint32_t rows = 0;
    for (uint32_t i = 0; i < st.voxels.len; i = voxel_row_end(&st.voxels, i)) rows++;
    kly_bin_varu(&iw, rows);
    for (uint32_t i = 0; i < st.voxels.len;) {
        uint32_t e = voxel_row_end(&st.voxels, i);
        const IntentEntry *f = &st.voxels.data[i];
        bin_cell(&iw, f);
        int32_t len = st.voxels.data[e - 1].x - f->x + 1;
        kly_bin_varu(&iw, (uint64_t)len);
        uint32_t k = i;
        for (int32_t x = f->x; x < f->x + len; ++x)
            kly_bin_u8(&iw, st.voxels.data[k].x == x ? (uint8_t)st.voxels.data[k++].v : 0);
        i = e;
    }
    for (int src = 0; src < KLY_INTENT_SRC_COUNT; ++src) {
        kly_bin_varu(&iw, st.intents[src].len);
        kly_vec_foreach(const IntentEntry, e, &st.intents[src]) {
            KlyTileIntent in = unpack_intent(e->v);
            uint32_t tags = 0;
            for (uint32_t t = 0; t < b->ts->tag_count; ++t)
                if (in.tags & (1u << t)) tags |= local[t];
            bin_cell(&iw, e);
            kly_bin_varu(&iw, tags);
            kly_bin_u8(&iw, in.corners);
            kly_bin_u8(&iw, in.connects);
            kly_bin_u8(&iw, in.flags);
        }
    }
    kly_bin_varu(&iw, st.rooms.len);
    kly_vec_foreach(const Room, r, &st.rooms) {
        kly_bin_varu(&iw, r->id);
        bin_box(&iw, r->box);
    }
    kly_bin_varu(&iw, st.dirty.len);
    kly_vec_foreach(const IntentEntry, e, &st.dirty) {
        bin_cell(&iw, e);
        kly_bin_varu(&iw, e->v);
    }
    kly_bin_varu(&iw, st.rerolls.len);
    kly_vec_foreach(const Reroll, r, &st.rerolls) {
        bin_box(&iw, r->box);
        kly_bin_u64(&iw, r->seed);
    }
    tiles_section_write_bin_ex(b->grid, b->ts, s, &iw, w);
    kly_bin_free(&iw);
    stage_free(&st);
}

/* Counts are bounded by the bytes left (every entry takes at least one). */
static uint64_t bin_count(KlyBinReader *r) {
    uint64_t n = kly_bin_read_varu(r);
    if (n > kly_bin_remaining(r)) r->failed = true;
    return r->failed ? 0 : n;
}

static IntentEntry bin_read_cell(KlyBinReader *r, uint64_t v) {
    IntentEntry e;
    e.x = bin_read_coord(r);
    e.y = bin_read_coord(r);
    e.z = bin_read_coord(r);
    e.v = v;
    return e;
}

static bool stage_read_bin(const KlyTileBuild *b, KlyBinReader *r, IntentStage *st, KlyTilesetError *err) {
    if (!kly_bin_remaining(r)) return true; /* written without a build, or an older version */
    st->has_params = true;
    st->seed = kly_bin_read_u64(r);
    st->ground_y = (int32_t)kly_bin_read_vari(r);
    st->mode = kly_bin_read_u8(r);
    st->next_room_id = (uint32_t)kly_bin_read_varu(r);
    uint64_t nt = bin_count(r);
    if (nt > KLY_TILE_MAX_TAGS) r->failed = true;
    uint32_t tag_bit[KLY_TILE_MAX_TAGS] = { 0 };
    for (uint64_t t = 0; t < nt && !r->failed; ++t) {
        KlyStr name = kly_bin_read_str(r);
        char buf[128];
        if (r->failed || name.len >= sizeof buf) {
            r->failed = true;
            break;
        }
        memcpy(buf, name.ptr, name.len);
        buf[name.len] = 0;
        int32_t bit = kly_tileset_find_tag(b->ts, buf);
        if (bit < 0) {
            tiles_error(err, 0, "tiles sidecar: unknown tag \"%s\"", buf);
            return false;
        }
        tag_bit[t] = 1u << bit;
    }
    uint64_t rows = bin_count(r);
    for (uint64_t i = 0; i < rows && !r->failed; ++i) {
        IntentEntry e = bin_read_cell(r, 0);
        uint64_t len = bin_count(r);
        if (len && (int64_t)e.x + (int64_t)len - 1 > INT32_MAX) r->failed = true;
        for (uint64_t k = 0; k < len && !r->failed; ++k) {
            e.v = kly_bin_read_u8(r);
            if (e.v) kly_vec_push(&st->voxels, e);
            if (k + 1 < len) e.x++;
        }
    }
    for (int src = 0; src < KLY_INTENT_SRC_COUNT; ++src) {
        uint64_t n = bin_count(r);
        for (uint64_t i = 0; i < n && !r->failed; ++i) {
            IntentEntry e = bin_read_cell(r, 0);
            uint64_t lt = kly_bin_read_varu(r);
            KlyTileIntent in = { 0 };
            for (uint64_t t = 0; t < nt; ++t)
                if (lt & (1ull << t)) in.tags |= tag_bit[t];
            if (nt < 64 && (lt >> nt)) r->failed = true;
            in.corners = kly_bin_read_u8(r);
            in.connects = kly_bin_read_u8(r);
            in.flags = kly_bin_read_u8(r);
            if (!in.flags || in.flags > 0x0F) r->failed = true;
            e.v = pack_intent(in);
            kly_vec_push(&st->intents[src], e);
        }
    }
    uint64_t nr = bin_count(r);
    for (uint64_t i = 0; i < nr && !r->failed; ++i) {
        uint64_t id = kly_bin_read_varu(r);
        KlyCellBox box = bin_read_box(r);
        if (!id || id > UINT32_MAX) r->failed = true;
        kly_vec_push(&st->rooms, ((Room){ (uint32_t)id, box }));
    }
    uint64_t nd = bin_count(r);
    for (uint64_t i = 0; i < nd && !r->failed; ++i) {
        IntentEntry e = bin_read_cell(r, 0);
        e.v = kly_bin_read_varu(r);
        if (!e.v || e.v > 0xFFFF) r->failed = true;
        kly_vec_push(&st->dirty, e);
    }
    uint64_t nrr = bin_count(r);
    for (uint64_t i = 0; i < nrr && !r->failed; ++i) {
        Reroll rr;
        rr.box = bin_read_box(r);
        rr.seed = kly_bin_read_u64(r);
        kly_vec_push(&st->rerolls, rr);
    }
    if (r->failed || kly_bin_remaining(r)) {
        tiles_error(err, 0, "tiles sidecar: corrupt intent block");
        return false;
    }
    return true;
}

bool kly_tile_build_section_read_bin(KlyTileBuild *b, KlyBinReader *r, KlyTilesetError *err) {
    finish_pending(b, NULL);
    /* Tiles go to a scratch grid first, so a corrupt section (tiles or
     * intent) leaves the build untouched. */
    KlyTileGrid *tmp = kly_tile_grid_create();
    KlyBinReader ir;
    IntentStage st;
    memset(&st, 0, sizeof st);
    bool ok = tiles_section_read_bin_ex(tmp, b->ts, r, err, &ir) && stage_read_bin(b, &ir, &st, err);
    if (ok) {
        tiles_grid_merge(b->grid, tmp);
        stage_commit(b, &st);
    }
    stage_free(&st);
    kly_tile_grid_destroy(tmp);
    return ok;
}
