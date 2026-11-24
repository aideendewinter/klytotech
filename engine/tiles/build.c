/* Building tools: intent layers, dirty tracking, region solves (sync and on
 * job threads, applied in region order), undo records. */
#include "kly/tilebuild.h"
#include "tiles/tiles_internal.h"

#include <stdlib.h>

/* ---- dirty tracker ---- */

#define DIRTY_CLEAR 1u   /* intent changed here: cells without intent are emptied */
#define DIRTY_TOUCH 2u   /* only re-solve around this cell */

static void dirty_add_flags(KlyTileDirty *d, int32_t x, int32_t y, int32_t z, uint64_t flags) {
    uint64_t key = tiles_pack_cell(x, y, z);
    uint64_t *v = kly_map_get_ptr(&d->cells, key);
    if (v) *v |= flags;
    else kly_map_set(&d->cells, key, flags);
}

void kly_tile_dirty_free(KlyTileDirty *d) { kly_map_free(&d->cells); }
void kly_tile_dirty_add(KlyTileDirty *d, int32_t x, int32_t y, int32_t z) { dirty_add_flags(d, x, y, z, DIRTY_CLEAR); }
void kly_tile_dirty_add_box(KlyTileDirty *d, KlyCellBox b) {
    for (int32_t y = b.min[1]; y < b.max[1]; ++y)
        for (int32_t z = b.min[2]; z < b.max[2]; ++z)
            for (int32_t x = b.min[0]; x < b.max[0]; ++x) dirty_add_flags(d, x, y, z, DIRTY_CLEAR);
}
bool kly_tile_dirty_has(const KlyTileDirty *d, int32_t x, int32_t y, int32_t z) {
    return kly_map_has(&d->cells, tiles_pack_cell(x, y, z));
}
static uint64_t dirty_flags(const KlyTileDirty *d, int32_t x, int32_t y, int32_t z) {
    return kly_map_get_or(&d->cells, tiles_pack_cell(x, y, z), 0);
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

/* Merges boxes until no two are within one cell of each other, then sorts. */
static void merge_boxes(KlyCellBoxList *v) {
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t i = 0; i < v->len; ++i) {
            for (uint32_t j = i + 1; j < v->len; ++j) {
                if (!kly_cell_box_overlaps(kly_cell_box_expand(v->data[i], 1), v->data[j])) continue;
                v->data[i] = kly_cell_box_union(v->data[i], v->data[j]);
                kly_vec_remove_at(v, j);
                changed = true;
                j = i; /* rescan against the grown box */
            }
        }
    }
    if (v->len > 1) qsort(v->data, v->len, sizeof(KlyCellBox), box_cmp);
}

void kly_tile_dirty_regions(const KlyTileDirty *d, int32_t margin, KlyCellBoxList *out) {
    /* Bound per 4^3 block first so merging works on few boxes. */
    KlyMap blocks = { 0 };
    KlyCellBoxList v = { 0 };
    for (uint32_t i = 0; i < d->cells.count; ++i) {
        KlyIVec3 c = tiles_unpack_cell(d->cells.keys[i]);
        uint64_t bk = tiles_pack_cell(c.x >> 2, c.y >> 2, c.z >> 2);
        KlyCellBox cb = kly_cell_box(c.x, c.y, c.z, c.x + 1, c.y + 1, c.z + 1);
        uint64_t idx;
        if (kly_map_get(&blocks, bk, &idx)) {
            v.data[idx] = kly_cell_box_union(v.data[idx], cb);
        } else {
            kly_map_set(&blocks, bk, v.len);
            kly_vec_push(&v, cb);
        }
    }
    kly_map_free(&blocks);
    for (uint32_t i = 0; i < v.len; ++i) v.data[i] = kly_cell_box_expand(v.data[i], margin);
    merge_boxes(&v);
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

typedef struct SolveJob {
    KlyCellBox box;
    uint64_t seed;
    const KlyTileset *ts;
    const KlyTileGrid *grid;  /* read-only while jobs run */
    int32_t ground_y;
    KlyTileCell *cells;       /* [layer][cell] */
    uint8_t *write;           /* [layer][cell]: 1 = write the result back */
    KlyTileIntent *intents;
    KlyWfcResult result;
    uint64_t solve_cells;
} SolveJob;

struct KlyTileBuild {
    KlyTileBuildDesc d;
    const KlyTileset *ts;
    KlyTileGrid *grid;
    KlyMap voxels;                       /* packed voxel -> value */
    KlyMap intents[KLY_INTENT_SRC_COUNT]; /* packed cell -> packed intent */
    KlyMap room_intents;
    KlyVec(Room) rooms;
    uint32_t next_room_id;
    KlyIVec3List doors;
    uint32_t unreachable;
    KlyTileDirty dirty;
    KlyVec(Reroll) rerolls;
    KlyVec(SolveJob *) jobs;
    KlyJobCounter counter;
    KlyWfcFailureList failures;
    KlyTileSolveStats stats;
    uint32_t tag_wall, tag_doorway, tag_floor, tag_ceiling, tag_air, tag_outside, tag_line;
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

KlyTileBuild *kly_tile_build_create(const KlyTileBuildDesc *desc) {
    KLY_CHECK(desc->ts && desc->ts->compiled && desc->grid);
    KlyTileBuild *b = KLY_NEW(KlyTileBuild);
    b->d = *desc;
    if (b->d.margin <= 0) b->d.margin = 2;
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
    return b;
}

static void job_free(SolveJob *j) {
    kly_free(j->cells);
    kly_free(j->write);
    kly_free(j->intents);
    kly_wfc_result_free(&j->result);
    kly_free(j);
}

void kly_tile_build_destroy(KlyTileBuild *b) {
    if (!b) return;
    if (b->jobs.len && b->d.jobs) kly_job_wait(b->d.jobs, &b->counter);
    kly_vec_foreach(SolveJob *, j, &b->jobs) job_free(*j);
    kly_vec_free(&b->jobs);
    kly_map_free(&b->voxels);
    for (int s = 0; s < KLY_INTENT_SRC_COUNT; ++s) kly_map_free(&b->intents[s]);
    kly_map_free(&b->room_intents);
    kly_vec_free(&b->rooms);
    kly_vec_free(&b->doors);
    kly_tile_dirty_free(&b->dirty);
    kly_vec_free(&b->rerolls);
    kly_vec_free(&b->failures);
    kly_free(b);
}

KlyTileGrid *kly_tile_build_grid(KlyTileBuild *b) { return b->grid; }
const KlyTileDirty *kly_tile_build_dirty(const KlyTileBuild *b) { return &b->dirty; }

uint8_t kly_tile_build_voxel(const KlyTileBuild *b, int32_t x, int32_t y, int32_t z) {
    return (uint8_t)kly_map_get_or(&b->voxels, tiles_pack_cell(x, y, z), 0);
}

KlyTileIntent kly_tile_build_intent(const KlyTileBuild *b, int32_t x, int32_t y, int32_t z) {
    KlyTileIntent out = { 0 };
    uint8_t corners = 0;
    if (b->voxels.count) {
        for (uint32_t i = 0; i < 8; ++i) {
            int32_t dx = (int32_t)(i & 1u), dz = (int32_t)((i >> 1) & 1u), dy = (int32_t)(i >> 2);
            if (kly_map_get_or(&b->voxels, tiles_pack_cell(x + dx, y + dy, z + dz), 0)) corners |= (uint8_t)(1u << i);
        }
    }
    if (corners) {
        out.corners = corners;
        out.flags |= KLY_INTENT_PRESENT | KLY_INTENT_HAS_CORNERS;
        /* a shell cell with an empty corner touches the outside */
        if (corners != 0xff) out.flags |= KLY_INTENT_EXTERIOR;
    }
    uint64_t key = tiles_pack_cell(x, y, z), v;
    if (kly_map_get(&b->room_intents, key, &v)) {
        KlyTileIntent r = unpack_intent(v);
        out.tags |= r.tags;
        out.flags |= r.flags;
        if (r.flags & KLY_INTENT_HAS_CONNECTS) out.connects |= r.connects;
    }
    for (int s = 0; s < KLY_INTENT_SRC_COUNT; ++s) {
        if (!kly_map_get(&b->intents[s], key, &v)) continue;
        KlyTileIntent r = unpack_intent(v);
        out.tags |= r.tags;
        out.flags |= r.flags;
        if (r.flags & KLY_INTENT_HAS_CONNECTS) out.connects |= r.connects;
        if (r.flags & KLY_INTENT_HAS_CORNERS) out.corners = r.corners;
    }
    return out;
}

static void finish_pending(KlyTileBuild *b, KlyTileChanges *ch) {
    if (b->jobs.len) kly_tile_build_apply(b, ch);
}

static void set_source_intent(KlyTileBuild *b, uint32_t src, int32_t x, int32_t y, int32_t z, const KlyTileIntent *in,
                              KlyTileChanges *ch) {
    uint64_t key = tiles_pack_cell(x, y, z), old = 0;
    bool had = kly_map_get(&b->intents[src], key, &old);
    uint64_t nw = in && in->flags ? pack_intent(*in) : 0;
    if ((had ? old : 0) == nw) return;
    if (nw) kly_map_set(&b->intents[src], key, nw);
    else kly_map_remove(&b->intents[src], key);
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
    uint64_t key = tiles_pack_cell(x, y, z);
    if (value) kly_map_set(&b->voxels, key, value);
    else kly_map_remove(&b->voxels, key);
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

/* Recomputes the room-derived intents from the room list. With mark, every
 * cell whose intent changed becomes dirty. */
static void rooms_rebuild(KlyTileBuild *b, bool mark) {
    KlyMap nw = { 0 };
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
                        in.tags = y == rb.min[1] ? b->tag_floor : (y == rb.max[1] - 1 ? b->tag_ceiling : b->tag_air);
                    } else if (g.role[i] == ROLE_SHELL) {
                        in.tags = b->tag_wall;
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
                    kly_map_set(&nw, tiles_pack_cell(x, y, z), pack_intent(in));
                }
        for (uint32_t c = 0; c < cands.len; ++c) {
            if (!is_door[c]) continue;
            KlyIVec3 p = cands.data[c].cell;
            uint64_t *v = kly_map_get_ptr(&nw, tiles_pack_cell(p.x, p.y, p.z));
            KlyTileIntent in = unpack_intent(*v);
            in.tags = b->tag_doorway;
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
            uint64_t k = b->room_intents.keys[i], v;
            if (!kly_map_get(&nw, k, &v) || v != b->room_intents.values[i]) {
                KlyIVec3 c = tiles_unpack_cell(k);
                kly_tile_dirty_add(&b->dirty, c.x, c.y, c.z);
            }
        }
        for (uint32_t i = 0; i < nw.count; ++i) {
            uint64_t k = nw.keys[i], v;
            if (!kly_map_get(&b->room_intents, k, &v) || v != nw.values[i]) {
                KlyIVec3 c = tiles_unpack_cell(k);
                kly_tile_dirty_add(&b->dirty, c.x, c.y, c.z);
            }
        }
    }
    kly_map_free(&b->room_intents);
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

static void line_masks(const CellPath *path, KlyMap *masks) {
    for (uint32_t i = 0; i < path->len; ++i) {
        KlyIVec3 c = path->data[i];
        uint64_t key = tiles_pack_cell(c.x, c.y, c.z);
        uint64_t m = kly_map_get_or(masks, key, 0);
        if (i > 0) {
            int k = kly_connect_index(path->data[i - 1].x - c.x, path->data[i - 1].z - c.z);
            if (k >= 0) m |= 1u << k;
        }
        if (i + 1 < path->len) {
            int k = kly_connect_index(path->data[i + 1].x - c.x, path->data[i + 1].z - c.z);
            if (k >= 0) m |= 1u << k;
        }
        kly_map_set(masks, key, m | 0x100u); /* bit 8: present */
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
    KlyMap masks = { 0 };
    for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
        CellPath path = { 0 };
        kly_map_clear(&masks);
        for (uint32_t i = 0; i + 1 < count; ++i)
            raster_segment(&path, pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], y, attempt == 1);
        if (count == 1) kly_vec_push(&path, kly_iv3(pts[0][0], y, pts[0][1]));
        line_masks(&path, &masks);
        ok = true;
        for (uint32_t i = 0; i < masks.count; ++i) {
            KlyIVec3 c = tiles_unpack_cell(masks.keys[i]);
            uint64_t ev;
            uint8_t m = (uint8_t)masks.values[i];
            if (kly_map_get(&b->intents[KLY_INTENT_SRC_LINE], masks.keys[i], &ev)) m |= unpack_intent(ev).connects;
            (void)c;
            if (!line_mask_ok(b, m)) ok = false;
        }
        kly_vec_free(&path);
        if (!ok && attempt == 0) continue;
    }
    for (uint32_t i = 0; i < masks.count; ++i) {
        KlyIVec3 c = tiles_unpack_cell(masks.keys[i]);
        uint64_t ev;
        KlyTileIntent in = { 0 };
        if (kly_map_get(&b->intents[KLY_INTENT_SRC_LINE], masks.keys[i], &ev)) in = unpack_intent(ev);
        in.connects |= (uint8_t)masks.values[i];
        in.tags |= b->tag_line;
        in.flags |= KLY_INTENT_PRESENT | KLY_INTENT_HAS_CONNECTS | KLY_INTENT_EXTERIOR;
        set_source_intent(b, KLY_INTENT_SRC_LINE, c.x, c.y, c.z, &in, ch);
    }
    kly_map_free(&masks);
    return ok;
}

/* ---- Pin / Reroll ---- */

static void record_tile(KlyTileChanges *ch, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell before,
                        KlyTileCell after) {
    if (ch && !kly_tile_cell_eq(before, after)) kly_vec_push(&ch->tiles, (KlyTileChange){ kly_iv3(x, y, z), layer, before, after });
}

bool kly_tile_pin(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, const KlyTileCell *choice,
                  KlyTileChanges *ch) {
    finish_pending(b, ch);
    if (layer >= KLY_TILE_LAYER_COUNT) return false;
    KlyTileCell cur = kly_tile_grid_get(b->grid, x, y, z, layer);
    KlyTileCell nw = choice ? *choice : cur;
    if (nw.tile == KLY_TILE_NONE) return false;
    nw.xform = (uint8_t)((nw.xform & KLY_XFORM_MASK) | KLY_TILE_PINNED);
    if (kly_tileset_find_variant(b->ts, nw) < 0 || b->ts->tiles.data[nw.tile].layer != layer) return false;
    kly_tile_grid_set(b->grid, x, y, z, layer, nw);
    record_tile(ch, x, y, z, layer, cur, nw);
    dirty_add_flags(&b->dirty, x, y, z, DIRTY_TOUCH);
    return true;
}

bool kly_tile_unpin(KlyTileBuild *b, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileChanges *ch) {
    finish_pending(b, ch);
    if (layer >= KLY_TILE_LAYER_COUNT) return false;
    KlyTileCell cur = kly_tile_grid_get(b->grid, x, y, z, layer);
    if (cur.tile == KLY_TILE_NONE || !(cur.xform & KLY_TILE_PINNED)) return false;
    KlyTileCell nw = kly_tile_cell(cur.tile, cur.xform & KLY_XFORM_MASK);
    kly_tile_grid_set(b->grid, x, y, z, layer, nw);
    record_tile(ch, x, y, z, layer, cur, nw);
    dirty_add_flags(&b->dirty, x, y, z, DIRTY_TOUCH);
    return true;
}

void kly_tile_reroll(KlyTileBuild *b, KlyCellBox box, uint64_t seed, KlyTileChanges *ch) {
    finish_pending(b, ch);
    if (kly_cell_box_empty(box)) return;
    kly_vec_push(&b->rerolls, (Reroll){ box, seed });
}

/* ---- solving ---- */

static KlyTileCell job_outside(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    const SolveJob *j = user;
    return kly_tile_grid_get(j->grid, x, y, z, layer);
}

static void job_run(void *arg) {
    SolveJob *j = arg;
    uint64_t vol = kly_cell_box_volume(j->box);
    KlyWfcProblem p = { 0 };
    p.ts = j->ts;
    p.box = j->box;
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) p.cells[l] = j->cells + (uint64_t)l * vol;
    p.intents = j->intents;
    p.outside = job_outside;
    p.outside_user = j;
    p.ground_y = j->ground_y;
    p.seed = j->seed;
    KlyWfc *w = kly_wfc_create();
    kly_wfc_solve(w, &p, &j->result);
    kly_wfc_destroy(w);
}

static SolveJob *job_snapshot(KlyTileBuild *b, KlyCellBox box, uint64_t seed) {
    SolveJob *j = KLY_NEW(SolveJob);
    j->box = box;
    j->seed = seed;
    j->ts = b->ts;
    j->grid = b->grid;
    j->ground_y = b->d.ground_y;
    uint64_t vol = kly_cell_box_volume(box);
    j->cells = KLY_NEW_ARRAY(KlyTileCell, vol * KLY_TILE_LAYER_COUNT);
    j->write = (uint8_t *)kly_calloc(vol, KLY_TILE_LAYER_COUNT);
    j->intents = KLY_NEW_ARRAY(KlyTileIntent, vol);
    for (int32_t y = box.min[1]; y < box.max[1]; ++y)
        for (int32_t z = box.min[2]; z < box.max[2]; ++z)
            for (int32_t x = box.min[0]; x < box.max[0]; ++x) {
                uint32_t i = kly_wfc_cell_index(box, x, y, z);
                KlyTileIntent in = kly_tile_build_intent(b, x, y, z);
                j->intents[i] = in;
                bool present = (in.flags & KLY_INTENT_PRESENT) != 0;
                bool clear = !present && (dirty_flags(&b->dirty, x, y, z) & DIRTY_CLEAR);
                for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
                    KlyTileCell c = kly_tile_grid_get(b->grid, x, y, z, l);
                    uint64_t k = (uint64_t)l * vol + i;
                    if (c.xform & KLY_TILE_PINNED) {
                        j->cells[k] = c;
                    } else if (present) {
                        j->cells[k] = kly_tile_cell(KLY_TILE_SOLVE, 0);
                        j->write[k] = 1;
                        j->solve_cells++;
                    } else if (clear) {
                        j->cells[k] = KLY_TILE_CELL_NONE;
                        j->write[k] = c.tile != KLY_TILE_NONE;
                    } else {
                        j->cells[k] = c;
                    }
                }
            }
    return j;
}

uint32_t kly_tile_build_solve_async(KlyTileBuild *b) {
    finish_pending(b, NULL);
    KlyCellBoxList regions = { 0 };
    kly_tile_dirty_regions(&b->dirty, b->d.margin, &regions);
    for (uint32_t i = 0; i < b->rerolls.len; ++i) kly_vec_push(&regions, b->rerolls.data[i].box);
    merge_boxes(&regions);
    for (uint32_t i = 0; i < regions.len; ++i) {
        KlyCellBox box = regions.data[i];
        uint64_t seed = kly_wfc_region_seed(b->d.seed, box);
        for (uint32_t r = 0; r < b->rerolls.len; ++r)
            if (kly_cell_box_overlaps(box, b->rerolls.data[r].box)) seed = kly_hash_combine(seed, b->rerolls.data[r].seed);
        kly_vec_push(&b->jobs, job_snapshot(b, box, seed));
    }
    kly_vec_free(&regions);
    kly_tile_dirty_clear(&b->dirty);
    kly_vec_clear(&b->rerolls);
    /* Submit after every snapshot is taken: results depend only on them. */
    for (uint32_t i = 0; i < b->jobs.len; ++i) {
        if (b->d.jobs) kly_job_submit(b->d.jobs, job_run, b->jobs.data[i], KLY_JOB_NORMAL, &b->counter);
        else job_run(b->jobs.data[i]);
    }
    return b->jobs.len;
}

bool kly_tile_build_busy(const KlyTileBuild *b) {
    return atomic_load(&((KlyTileBuild *)b)->counter.pending) > 0;
}

bool kly_tile_build_apply(KlyTileBuild *b, KlyTileChanges *ch) {
    if (b->d.jobs && b->jobs.len) kly_job_wait(b->d.jobs, &b->counter);
    kly_vec_clear(&b->failures);
    memset(&b->stats, 0, sizeof b->stats);
    for (uint32_t ji = 0; ji < b->jobs.len; ++ji) {
        SolveJob *j = b->jobs.data[ji];
        uint64_t vol = kly_cell_box_volume(j->box);
        if (ji == 0) b->stats.seed = j->seed;
        b->stats.regions++;
        b->stats.cells += j->solve_cells;
        b->stats.decisions += j->result.decisions;
        b->stats.backtracks += j->result.backtracks;
        b->stats.restarts += j->result.restarts;
        for (int32_t y = j->box.min[1]; y < j->box.max[1]; ++y)
            for (int32_t z = j->box.min[2]; z < j->box.max[2]; ++z)
                for (int32_t x = j->box.min[0]; x < j->box.max[0]; ++x) {
                    uint32_t i = kly_wfc_cell_index(j->box, x, y, z);
                    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
                        uint64_t k = (uint64_t)l * vol + i;
                        if (!j->write[k]) continue;
                        KlyTileCell before = kly_tile_grid_get(b->grid, x, y, z, l);
                        if (kly_tile_grid_set(b->grid, x, y, z, l, j->cells[k]))
                            record_tile(ch, x, y, z, l, before, kly_tile_grid_get(b->grid, x, y, z, l));
                    }
                }
        kly_vec_foreach(KlyWfcFailure, f, &j->result.failures) kly_vec_push(&b->failures, *f);
        job_free(j);
    }
    b->stats.failures = b->failures.len;
    kly_vec_clear(&b->jobs);
    return b->failures.len == 0;
}

bool kly_tile_build_solve(KlyTileBuild *b, KlyTileChanges *ch) {
    finish_pending(b, ch);
    kly_tile_build_solve_async(b);
    return kly_tile_build_apply(b, ch);
}

const KlyWfcFailure *kly_tile_build_failures(const KlyTileBuild *b, uint32_t *count) {
    if (count) *count = b->failures.len;
    return b->failures.data;
}

KlyTileSolveStats kly_tile_build_stats(const KlyTileBuild *b) { return b->stats; }

/* ---- undo / redo ---- */

static void apply_changes(KlyTileBuild *b, const KlyTileChanges *c, bool undo) {
    finish_pending(b, NULL);
    uint32_t n;
    n = c->voxels.len;
    for (uint32_t k = 0; k < n; ++k) {
        const KlyVoxelChange *v = &c->voxels.data[undo ? n - 1 - k : k];
        set_voxel(b, v->cell.x, v->cell.y, v->cell.z, undo ? v->before : v->after, false);
    }
    n = c->intents.len;
    for (uint32_t k = 0; k < n; ++k) {
        const KlyIntentChange *v = &c->intents.data[undo ? n - 1 - k : k];
        KlyTileIntent in = undo ? v->before : v->after;
        uint64_t key = tiles_pack_cell(v->cell.x, v->cell.y, v->cell.z);
        if (in.flags) kly_map_set(&b->intents[v->source], key, pack_intent(in));
        else kly_map_remove(&b->intents[v->source], key);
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
    n = c->tiles.len;
    for (uint32_t k = 0; k < n; ++k) {
        const KlyTileChange *v = &c->tiles.data[undo ? n - 1 - k : k];
        kly_tile_grid_set(b->grid, v->cell.x, v->cell.y, v->cell.z, v->layer, undo ? v->before : v->after);
    }
}

void kly_tile_changes_undo(KlyTileBuild *b, const KlyTileChanges *c) { apply_changes(b, c, true); }
void kly_tile_changes_redo(KlyTileBuild *b, const KlyTileChanges *c) { apply_changes(b, c, false); }
