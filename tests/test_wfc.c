#include "kly_test.h"
#include "kly/job.h"
#include "kly/thread.h"
#include "kly/wfc.h"

#include <stdlib.h>

static void load(KlyTileset *ts, const char *src) {
    KlyTilesetError err;
    if (!kly_tileset_parse(ts, kly_str(src), &err)) {
        fprintf(stderr, "tileset line %u: %s\n", err.line, err.msg);
        kly_panic("bad test tileset");
    }
}

/* A small terrain-ish kit with real adjacency structure: ground, slopes up
 * to a plateau, water that must not touch plateaus, and grass on top of
 * ground that can carry flowers. */
static const char *terrain_kit =
    "tileset \"terrain\" {\n"
    "    socket \"g\"\n"
    "    socket \"w\"\n"
    "    socket \"p\"\n"
    "    socket \"sl\" symmetry=\"asymmetric\"\n"
    "    socket \"a\"\n"
    "    socket \"top\" vertical=#true\n"
    "    socket \"air\" vertical=#true\n"
    "    socket \"solid\" vertical=#true\n"
    "    compat \"g\" \"w\"\n"
    "    compat \"g\" \"sl\"\n"
    "    compat \"p\" \"sl\"\n"
    "    compat \"top\" \"air\"\n"
    "    compat \"g\" \"a\"\n"
    "    compat \"p\" \"a\"\n"
    "    tile \"ground\" weight=20 { faces sides=\"g\" top=\"top\" bottom=\"solid\"; }\n"
    "    tile \"water\" weight=6 { faces sides=\"w\" top=\"top\" bottom=\"solid\"; }\n"
    "    tile \"plateau\" weight=8 { faces sides=\"p\" top=\"top\" bottom=\"solid\"; }\n"
    "    tile \"slope\" weight=4 rotations=4 { faces px=\"p\" nx=\"g\" pz=\"sl\" nz=\"sl'\" top=\"top\" bottom=\"solid\"; }\n"
    "    tile \"empty\" weight=10 { faces sides=\"a\" top=\"air\" bottom=\"air\"; empty; }\n"
    "    tile \"rock\" weight=2 { faces sides=\"a\" top=\"air\" bottom=\"air\"; grounded; }\n"
    "    tile \"solidfill\" weight=1 { faces sides=\"g\" top=\"solid\" bottom=\"solid\"; height max=0; }\n"
    "}\n";

static uint64_t solve_hash(const KlyTileset *ts, KlyCellBox box, uint64_t seed, KlyWfcResult *r) {
    uint64_t vol = kly_cell_box_volume(box);
    KlyTileCell *cells = KLY_NEW_ARRAY(KlyTileCell, vol);
    for (uint64_t i = 0; i < vol; ++i) cells[i] = kly_tile_cell(KLY_TILE_SOLVE, 0);
    KlyWfcProblem p = { 0 };
    p.ts = ts;
    p.box = box;
    p.cells[0] = cells;
    p.seed = seed;
    KlyWfc *w = kly_wfc_create();
    kly_wfc_solve(w, &p, r);
    uint64_t h = 0;
    for (uint64_t i = 0; i < vol; ++i) h = kly_hash_combine(h, ((uint64_t)cells[i].tile << 8) | cells[i].xform);
    kly_wfc_destroy(w);
    kly_free(cells);
    return h;
}

static void cells_to_grid(KlyTileGrid *g, KlyCellBox box, const KlyTileCell *cells, uint32_t layer) {
    for (int32_t y = box.min[1]; y < box.max[1]; ++y)
        for (int32_t z = box.min[2]; z < box.max[2]; ++z)
            for (int32_t x = box.min[0]; x < box.max[0]; ++x)
                kly_tile_grid_set(g, x, y, z, layer, cells[kly_wfc_cell_index(box, x, y, z)]);
}

KLY_TEST(wfc_solves_valid_and_deterministic) {
    KlyTileset ts;
    load(&ts, terrain_kit);
    KlyCellBox box = kly_cell_box(-3, 0, 2, 9, 3, 12);
    KlyWfcResult r = { 0 };
    uint64_t h1 = solve_hash(&ts, box, 42, &r);
    KLY_EXPECT(r.ok);
    uint64_t h2 = solve_hash(&ts, box, 42, &r);
    uint64_t h3 = solve_hash(&ts, box, 43, &r);
    KLY_EXPECT_EQ_U64(h1, h2);
    KLY_EXPECT(h1 != h3);
    /* every result is valid */
    for (uint64_t seed = 0; seed < 16; ++seed) {
        uint64_t vol = kly_cell_box_volume(box);
        KlyTileCell *cells = KLY_NEW_ARRAY(KlyTileCell, vol);
        for (uint64_t i = 0; i < vol; ++i) cells[i] = kly_tile_cell(KLY_TILE_SOLVE, 0);
        KlyWfcProblem p = { 0 };
        p.ts = &ts;
        p.box = box;
        p.cells[0] = cells;
        p.seed = seed;
        KlyWfc *w = kly_wfc_create();
        KLY_EXPECT(kly_wfc_solve(w, &p, &r));
        KlyTileGrid *g = kly_tile_grid_create();
        cells_to_grid(g, box, cells, 0);
        KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), vol);
        KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, box, NULL), 0);
        /* constraints: rocks are grounded, solidfill stays at or below ground_y = 0 */
        int32_t rock = kly_tileset_find_tile(&ts, "rock"), fill = kly_tileset_find_tile(&ts, "solidfill");
        int32_t empty = kly_tileset_find_tile(&ts, "empty");
        for (int32_t y = box.min[1]; y < box.max[1]; ++y)
            for (int32_t z = box.min[2]; z < box.max[2]; ++z)
                for (int32_t x = box.min[0]; x < box.max[0]; ++x) {
                    KlyTileCell c = kly_tile_grid_get(g, x, y, z, 0);
                    if (c.tile == fill) KLY_EXPECT(y <= 0);
                    if (c.tile == rock && y > 0) {
                        KlyTileCell below = kly_tile_grid_get(g, x, y - 1, z, 0);
                        KLY_EXPECT(below.tile != empty && below.tile != KLY_TILE_NONE);
                    }
                }
        kly_tile_grid_destroy(g);
        kly_wfc_destroy(w);
        kly_free(cells);
    }
    kly_wfc_result_free(&r);
    kly_tileset_free(&ts);
}

/* Determinism across threads: the same problems solved on job workers give
 * the same hashes as on the main thread, whatever the scheduling. */
typedef struct ThreadCtx {
    const KlyTileset *ts;
    uint64_t hashes[32];
} ThreadCtx;

static void thread_solve(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    ThreadCtx *t = ctx;
    (void)chunk;
    for (uint32_t i = begin; i < end; ++i) {
        KlyWfcResult r = { 0 };
        t->hashes[i] = solve_hash(t->ts, kly_cell_box(0, 0, 0, 10, 3, 10), 1000 + i, &r);
        kly_wfc_result_free(&r);
    }
}

KLY_TEST(wfc_deterministic_across_threads) {
    KlyTileset ts;
    load(&ts, terrain_kit);
    ThreadCtx a = { &ts, { 0 } }, b = { &ts, { 0 } };
    thread_solve(&a, 0, 32, 0);
    KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "wfc" });
    kly_job_parallel_for(js, 32, 1, thread_solve, &b);
    kly_jobs_destroy(js);
    for (int i = 0; i < 32; ++i) KLY_EXPECT_EQ_U64(a.hashes[i], b.hashes[i]);
    kly_tileset_free(&ts);
}

/* Fixed cells inside the box and boundary tiles outside it are honoured. */
static KlyTileCell outside_from_grid(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    return kly_tile_grid_get((const KlyTileGrid *)user, x, y, z, layer);
}

KLY_TEST(wfc_incremental_region_with_fixed_boundary) {
    KlyTileset ts;
    load(&ts, terrain_kit);
    /* solve a big area, then re-solve a hole in the middle with another seed */
    KlyTileGrid *g = kly_tile_grid_create();
    KlyWfc *w = kly_wfc_create();
    KlyWfcResult r = { 0 };
    KlyCellBox big = kly_cell_box(0, 0, 0, 16, 3, 16);
    KlyWfcGridSolve s = { big, 7, 0, NULL, NULL };
    KLY_REQUIRE(kly_wfc_solve_grid(w, &ts, g, &s, &r));
    uint16_t water = (uint16_t)kly_tileset_find_tile(&ts, "water");
    kly_tile_grid_set(g, 8, 0, 8, 0, kly_tile_cell(water, KLY_TILE_PINNED));
    uint64_t outside_before = kly_tile_grid_hash(g, kly_cell_box(0, 0, 0, 16, 3, 5));
    KlyCellBox hole = kly_cell_box(5, 0, 5, 11, 3, 11);
    for (uint64_t seed = 0; seed < 8; ++seed) {
        s.box = hole;
        s.seed = seed;
        KLY_EXPECT(kly_wfc_solve_grid(w, &ts, g, &s, &r));
        KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, 8, 0, 8, 0).tile, water); /* pinned stays */
        KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, big, NULL), 0); /* seams with the boundary hold */
    }
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, kly_cell_box(0, 0, 0, 16, 3, 5)), outside_before);
    /* the raw problem API with an outside callback gives the same thing */
    uint64_t vol = kly_cell_box_volume(hole);
    KlyTileCell *cells = KLY_NEW_ARRAY(KlyTileCell, vol);
    for (uint64_t i = 0; i < vol; ++i) cells[i] = kly_tile_cell(KLY_TILE_SOLVE, 0);
    cells[kly_wfc_cell_index(hole, 8, 0, 8)] = kly_tile_cell(water, KLY_TILE_PINNED);
    KlyWfcProblem p = { 0 };
    p.ts = &ts;
    p.box = hole;
    p.cells[0] = cells;
    p.outside = outside_from_grid;
    p.outside_user = g;
    p.seed = 7;
    KLY_EXPECT(kly_wfc_solve(w, &p, &r));
    s.seed = 7;
    KLY_EXPECT(kly_wfc_solve_grid(w, &ts, g, &s, &r));
    KlyTileGrid *h = kly_tile_grid_create();
    cells_to_grid(h, hole, cells, 0);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(h, hole), kly_tile_grid_hash(g, hole));
    kly_free(cells);
    kly_tile_grid_destroy(h);
    kly_wfc_result_free(&r);
    kly_wfc_destroy(w);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* ---- contradictions ---- */

KLY_TEST(wfc_contradiction_reports_cells) {
    /* "x" can't touch anything (not even itself) along X, so a 3-wide box
     * between two fixed x tiles is impossible. */
    const char *src = "tileset \"bad\" {\n"
                      "    socket \"lonely\" self=#false\n"
                      "    socket \"s\"\n"
                      "    socket \"v\" vertical=#true\n"
                      "    tile \"x\" { faces px=\"lonely\" nx=\"lonely\" pz=\"s\" nz=\"s\" top=\"v\" bottom=\"v\"; }\n"
                      "}\n";
    KlyTileset ts;
    load(&ts, src);
    KlyCellBox box = kly_cell_box(0, 0, 0, 3, 1, 2);
    KlyTileCell cells[6];
    for (int i = 0; i < 6; ++i) cells[i] = kly_tile_cell(KLY_TILE_SOLVE, 0);
    cells[kly_wfc_cell_index(box, 2, 0, 1)] = KLY_TILE_CELL_NONE; /* a free hole */
    KlyWfcProblem p = { 0 };
    p.ts = &ts;
    p.box = box;
    p.cells[0] = cells;
    p.seed = 1;
    KlyWfc *w = kly_wfc_create();
    KlyWfcResult r = { 0 };
    KLY_EXPECT(!kly_wfc_solve(w, &p, &r));
    KLY_EXPECT(r.failures.len >= 1);
    /* failures are sorted and lie in the box; failed cells are left empty */
    for (uint32_t i = 0; i < r.failures.len; ++i) {
        KlyIVec3 c = r.failures.data[i].cell;
        KLY_EXPECT(kly_cell_box_contains(box, c.x, c.y, c.z));
        KLY_EXPECT_EQ_INT(cells[kly_wfc_cell_index(box, c.x, c.y, c.z)].tile, KLY_TILE_NONE);
        if (i) KLY_EXPECT(r.failures.data[i - 1].cell.x <= c.x || r.failures.data[i - 1].cell.z < c.z);
    }
    /* the rest is filled and consistent */
    KlyTileGrid *g = kly_tile_grid_create();
    cells_to_grid(g, box, cells, 0);
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, box, NULL), 0);
    KLY_EXPECT(kly_tile_grid_count(g) >= 2);
    kly_tile_grid_destroy(g);
    kly_wfc_result_free(&r);
    kly_wfc_destroy(w);
    kly_tileset_free(&ts);
}

/* Graph 3-colouring with pins: always solvable, but greedy collapse paints
 * itself into corners, so it needs backtracking and restarts. */
static const char *colour_kit =
    "tileset \"colours\" {\n"
    "    socket \"r\" self=#false\n"
    "    socket \"g\" self=#false\n"
    "    socket \"b\" self=#false\n"
    "    socket \"v\" vertical=#true\n"
    "    compat \"r\" \"g\"\n"
    "    compat \"g\" \"b\"\n"
    "    compat \"r\" \"b\"\n"
    "    tile \"red\" { faces sides=\"r\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"green\" { faces sides=\"g\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"blue\" { faces sides=\"b\" top=\"v\" bottom=\"v\"; }\n"
    "}\n";

KLY_TEST(wfc_backtracking_and_restarts) {
    KlyTileset ts;
    load(&ts, colour_kit);
    KlyCellBox box = kly_cell_box(0, 0, 0, 12, 1, 12);
    uint64_t vol = kly_cell_box_volume(box);
    KlyTileCell *cells = KLY_NEW_ARRAY(KlyTileCell, vol);
    KlyWfc *w = kly_wfc_create();
    KlyWfcResult r = { 0 };
    uint32_t backtracks = 0, restarts = 0, failed = 0;
    for (uint64_t seed = 0; seed < 40; ++seed) {
        /* pins on a checkerboard-compatible pattern keep it solvable */
        for (uint64_t i = 0; i < vol; ++i) cells[i] = kly_tile_cell(KLY_TILE_SOLVE, 0);
        KlyRng rng = kly_rng_seed(seed, 9);
        for (int k = 0; k < 6; ++k) {
            int32_t x = kly_rng_range_i32(&rng, 0, 11), z = kly_rng_range_i32(&rng, 0, 11);
            cells[kly_wfc_cell_index(box, x, 0, z)] = kly_tile_cell((x + z) & 1 ? 1 : 0, 0);
        }
        KlyWfcProblem p = { 0 };
        p.ts = &ts;
        p.box = box;
        p.cells[0] = cells;
        p.seed = seed;
        p.max_backtracks = 8;
        if (!kly_wfc_solve(w, &p, &r)) failed++;
        backtracks += r.backtracks;
        restarts += r.restarts;
        KlyTileGrid *g = kly_tile_grid_create();
        cells_to_grid(g, box, cells, 0);
        KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, box, NULL), 0);
        kly_tile_grid_destroy(g);
    }
    if (getenv("KLY_TEST_VERBOSE"))
        fprintf(stderr, "    colouring: %u backtracks, %u restarts, %u failed of 40\n", backtracks, restarts, failed);
    KLY_EXPECT(backtracks > 0);
    KLY_EXPECT_EQ_INT(failed, 0);
    kly_free(cells);
    kly_wfc_result_free(&r);
    kly_wfc_destroy(w);
    kly_tileset_free(&ts);
}

/* ---- global constraints ---- */

static const char *prop_kit =
    "tileset \"props\" {\n"
    "    socket \"s\"\n"
    "    socket \"v\" vertical=#true\n"
    "    tile \"floor\" weight=10 { faces sides=\"s\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"chest\" weight=1000 { faces sides=\"s\" top=\"v\" bottom=\"v\"; max-count 3; }\n"
    "    tile \"post\" weight=1 { faces sides=\"s\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"lamp\" weight=500 { faces sides=\"s\" top=\"v\" bottom=\"v\"; needs \"post\" faces=\"horizontal\"; }\n"
    "    tile \"window\" weight=500 { faces sides=\"s\" top=\"v\" bottom=\"v\"; exterior-only; }\n"
    "    tile \"high\" weight=500 { faces sides=\"s\" top=\"v\" bottom=\"v\"; height min=2 max=3; }\n"
    "}\n";

KLY_TEST(wfc_max_count_needs_height_exterior) {
    KlyTileset ts;
    load(&ts, prop_kit);
    KlyCellBox box = kly_cell_box(0, 0, 0, 8, 4, 8);
    uint64_t vol = kly_cell_box_volume(box);
    KlyTileCell *cells = KLY_NEW_ARRAY(KlyTileCell, vol);
    KlyTileIntent *intents = KLY_NEW_ARRAY(KlyTileIntent, vol);
    for (int32_t y = 0; y < 4; ++y)
        for (int32_t z = 0; z < 8; ++z)
            for (int32_t x = 0; x < 8; ++x) {
                KlyTileIntent *in = &intents[kly_wfc_cell_index(box, x, y, z)];
                in->flags = KLY_INTENT_PRESENT;
                if (x == 0) in->flags |= KLY_INTENT_EXTERIOR;
            }
    int32_t chest = kly_tileset_find_tile(&ts, "chest"), lamp = kly_tileset_find_tile(&ts, "lamp");
    int32_t post = kly_tileset_find_tile(&ts, "post"), window = kly_tileset_find_tile(&ts, "window");
    int32_t high = kly_tileset_find_tile(&ts, "high");
    KlyWfc *w = kly_wfc_create();
    KlyWfcResult r = { 0 };
    uint32_t lamps = 0, windows = 0, highs = 0;
    for (uint64_t seed = 0; seed < 12; ++seed) {
        for (uint64_t i = 0; i < vol; ++i) cells[i] = kly_tile_cell(KLY_TILE_SOLVE, 0);
        KlyWfcProblem p = { 0 };
        p.ts = &ts;
        p.box = box;
        p.cells[0] = cells;
        p.intents = intents;
        p.seed = seed;
        KLY_EXPECT(kly_wfc_solve(w, &p, &r));
        KlyTileGrid *g = kly_tile_grid_create();
        cells_to_grid(g, box, cells, 0);
        uint32_t chests = 0;
        for (int32_t y = 0; y < 4; ++y)
            for (int32_t z = 0; z < 8; ++z)
                for (int32_t x = 0; x < 8; ++x) {
                    int32_t t = kly_tile_grid_get(g, x, y, z, 0).tile;
                    if (t == chest) chests++;
                    if (t == window) { KLY_EXPECT_EQ_INT(x, 0); windows++; }
                    if (t == high) { KLY_EXPECT(y >= 2 && y <= 3); highs++; }
                    if (t == lamp) {
                        lamps++;
                        bool ok = false;
                        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
                            if (kly_face_is_vertical(f)) continue;
                            if (kly_tile_grid_get(g, x + kly_face_dx(f), y, z + kly_face_dz(f), 0).tile == post) ok = true;
                        }
                        KLY_EXPECT(ok);
                    }
                }
        KLY_EXPECT(chests <= 3);
        KLY_EXPECT(chests >= 1);
        kly_tile_grid_destroy(g);
    }
    KLY_EXPECT(lamps > 0);
    KLY_EXPECT(windows > 0);
    KLY_EXPECT(highs > 0);
    kly_free(cells);
    kly_free(intents);
    kly_wfc_result_free(&r);
    kly_wfc_destroy(w);
    kly_tileset_free(&ts);
}

/* ---- cross-layer ---- */

KLY_TEST(wfc_layers_door_needs_aligned_hole) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    uint32_t wall = kly_tileset_tag_bit(&ts, "wall"), doorway = kly_tileset_tag_bit(&ts, "doorway");
    uint32_t floor = kly_tileset_tag_bit(&ts, "floor");
    /* a wall run along Z between two strips of floor, one doorway in the middle */
    KlyCellBox box = kly_cell_box(0, 0, 0, 3, 1, 5);
    enum { N = 15, DOOR = 2 * 3 + 1 };
    KlyTileCell cells[2][N];
    KlyTileIntent intents[N];
    for (int32_t z = 0; z < 5; ++z)
        for (int32_t x = 0; x < 3; ++x) {
            uint32_t i = kly_wfc_cell_index(box, x, 0, z);
            uint32_t tag = x != 1 ? floor : z == 2 ? doorway : wall;
            intents[i] = (KlyTileIntent){ tag, 0, 0, KLY_INTENT_PRESENT };
        }
    KlyWfcProblem p = { 0 };
    p.ts = &ts;
    p.box = box;
    p.cells[0] = cells[0];
    p.cells[1] = cells[1];
    p.intents = intents;
    KlyWfc *w = kly_wfc_create();
    KlyWfcResult r = { 0 };
    for (uint64_t seed = 0; seed < 8; ++seed) {
        for (int i = 0; i < N; ++i) cells[0][i] = cells[1][i] = kly_tile_cell(KLY_TILE_SOLVE, 0);
        p.seed = seed;
        KLY_EXPECT(kly_wfc_solve(w, &p, &r));
        KLY_EXPECT_EQ_INT(cells[0][DOOR].tile, kly_tileset_find_tile(&ts, "wall_door"));
        KLY_EXPECT_EQ_INT(cells[1][DOOR].tile, kly_tileset_find_tile(&ts, "door"));
        KLY_EXPECT_EQ_INT(cells[1][DOOR].xform, cells[0][DOOR].xform); /* aligned with the hole */
        KLY_EXPECT_EQ_INT(cells[0][DOOR].xform, 1);                    /* the run goes along Z */
        for (int i = 0; i < N; ++i)
            if (i != DOOR) KLY_EXPECT_EQ_INT(cells[1][i].tile, KLY_TILE_NONE); /* no door in plain walls */
    }
    kly_wfc_result_free(&r);
    kly_wfc_destroy(w);
    kly_tileset_free(&ts);
}

/* ---- seams ---- */

typedef struct Keys {
    uint64_t base;
    int32_t changed_x;
    uint64_t changed_key;
} Keys;

static uint64_t block_key(void *user, int32_t bx, int32_t by, int32_t bz) {
    const Keys *k = user;
    if (bx == k->changed_x && by == 0 && bz == 0) return k->changed_key;
    uint64_t h = kly_hash_combine(k->base, (uint64_t)(uint32_t)bx);
    h = kly_hash_combine(h, (uint64_t)(uint32_t)by);
    return kly_hash_combine(h, (uint64_t)(uint32_t)bz);
}

static KlyWfcLattice lattice(const KlyTileset *ts, Keys *keys) {
    KlyWfcLattice l = { 0 };
    l.ts = ts;
    l.block_tiles[0] = 8;
    l.block_tiles[1] = 3;
    l.block_tiles[2] = 8;
    l.world_seed = 0xabcdef;
    l.key = block_key;
    l.key_user = keys;
    return l;
}

static void build_pipe_kit(KlyTileset *ts);

/* Seams are solved before interiors without seeing them, so the kit must be
 * able to complete any seam: the pipe kit has a piece for every combination
 * of neighbouring faces. */
KLY_TEST(wfc_seams_independent_of_generation_order) {
    KlyTileset ts;
    build_pipe_kit(&ts);
    Keys keys = { 77, 1000, 0 };
    KlyWfcLattice l = lattice(&ts, &keys);
    KlyCellBox a = kly_wfc_lattice_block_box(&l, 0, 0, 0), b = kly_wfc_lattice_block_box(&l, 1, 0, 0);
    KlyCellBox both = kly_cell_box_union(a, b);
    KlyWfcResult r = { 0 };
    /* order 1: A then B, one solver */
    KlyTileGrid *g1 = kly_tile_grid_create();
    KlyWfc *w = kly_wfc_create();
    KLY_EXPECT(kly_wfc_lattice_solve(w, &l, 0, 0, 0, g1, &r));
    KLY_EXPECT(kly_wfc_lattice_solve(w, &l, 1, 0, 0, g1, &r));
    /* order 2: B then A, fresh solvers, B generated after an unrelated block */
    KlyTileGrid *g2 = kly_tile_grid_create(), *scratch = kly_tile_grid_create();
    KlyWfc *w2 = kly_wfc_create();
    KLY_EXPECT(kly_wfc_lattice_solve(w2, &l, 5, 0, 3, scratch, &r));
    KLY_EXPECT(kly_wfc_lattice_solve(w2, &l, 1, 0, 0, g2, &r));
    KlyWfc *w3 = kly_wfc_create();
    KLY_EXPECT(kly_wfc_lattice_solve(w3, &l, 0, 0, 0, g2, &r));
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g1, both), kly_tile_grid_hash(g2, both));
    /* each block writes exactly its own tiles, and the union is seamless */
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g1), kly_cell_box_volume(both));
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g1, &ts, both, NULL), 0);
    /* a 2x2 neighbourhood (edges and vertices shared by four blocks) */
    KlyTileGrid *g4 = kly_tile_grid_create();
    int32_t order[4][2] = { { 1, 1 }, { 0, 0 }, { 1, 0 }, { 0, 1 } };
    for (int i = 0; i < 4; ++i) KLY_EXPECT(kly_wfc_lattice_solve(w, &l, order[i][0], 0, order[i][1], g4, &r));
    KlyCellBox quad =
        kly_cell_box_union(kly_wfc_lattice_block_box(&l, 0, 0, 0), kly_wfc_lattice_block_box(&l, 1, 0, 1));
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g4, &ts, quad, NULL), 0);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g4, both), kly_tile_grid_hash(g1, both));
    /* changing B's key changes the A|B seam but not A's far face */
    keys.changed_x = 1;
    keys.changed_key = 999;
    KlyTileGrid *g3 = kly_tile_grid_create();
    KLY_EXPECT(kly_wfc_lattice_solve(w, &l, 0, 0, 0, g3, &r));
    KlyCellBox far_face = kly_cell_box(0, 1, 1, 1, 2, 7); /* x = 0 band, inner y/z */
    KlyCellBox near_face = kly_cell_box(7, 0, 0, 8, 3, 8);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g3, far_face), kly_tile_grid_hash(g1, far_face));
    KLY_EXPECT(kly_tile_grid_hash(g3, near_face) != kly_tile_grid_hash(g1, near_face));
    kly_tile_grid_destroy(g1);
    kly_tile_grid_destroy(g2);
    kly_tile_grid_destroy(g3);
    kly_tile_grid_destroy(g4);
    kly_tile_grid_destroy(scratch);
    kly_wfc_destroy(w);
    kly_wfc_destroy(w2);
    kly_wfc_destroy(w3);
    kly_wfc_result_free(&r);
    kly_tileset_free(&ts);
}

KLY_TEST(wfc_seam_seed_order_independent) {
    uint64_t k1[3] = { 5, 9, 2 }, k2[3] = { 2, 5, 9 }, k3[3] = { 9, 2, 5 };
    uint64_t s = kly_wfc_seam_seed(1, k1, 3, 4);
    KLY_EXPECT_EQ_U64(s, kly_wfc_seam_seed(1, k2, 3, 4));
    KLY_EXPECT_EQ_U64(s, kly_wfc_seam_seed(1, k3, 3, 4));
    KLY_EXPECT(s != kly_wfc_seam_seed(2, k1, 3, 4));
    KLY_EXPECT(s != kly_wfc_seam_seed(1, k1, 3, 5));
    KLY_EXPECT(kly_wfc_zone_seed(1, 2) != kly_wfc_zone_seed(1, 3));
    KLY_EXPECT(kly_wfc_region_seed(1, kly_cell_box(0, 0, 0, 1, 1, 1)) !=
               kly_wfc_region_seed(1, kly_cell_box(0, 0, 0, 1, 1, 2)));
}

/* ---- bench and learning ---- */

KLY_TEST(wfc_bench_reports_problems) {
    const char *src = "tileset \"bench\" {\n"
                      "    socket \"s\"\n"
                      "    socket \"orphan\"\n"
                      "    socket \"lonely\" self=#false\n"
                      "    socket \"v\" vertical=#true\n"
                      "    compat \"s\" \"orphan\"\n"
                      "    tile \"a\" weight=5 { faces sides=\"s\" top=\"v\" bottom=\"v\"; }\n"
                      "    tile \"never\" { faces sides=\"lonely\" top=\"v\" bottom=\"v\"; }\n"
                      "}\n";
    KlyTileset ts;
    load(&ts, src);
    KlyTilesetBenchDesc d = { { 6, 2, 6 }, 10, 3, 0 };
    KlyTilesetBenchReport rep;
    kly_tileset_bench(&ts, &d, &rep);
    KLY_EXPECT_EQ_INT(rep.runs, 10);
    KLY_EXPECT_EQ_INT(rep.failed_runs, 0);
    KLY_EXPECT(rep.contradiction_rate == 0.0);
    KLY_EXPECT(rep.placed.data[0] > 0);
    /* "never" only offers a socket that matches nothing */
    KLY_EXPECT_EQ_INT(rep.never_placed.len, 1);
    KLY_EXPECT_EQ_INT(rep.never_placed.data[0], 1);
    KLY_EXPECT_EQ_INT(rep.unmatched_sockets.len, 1);
    KLY_EXPECT_STR(ts.sockets.data[rep.unmatched_sockets.data[0]].name, "lonely");
    kly_tileset_bench_report_free(&rep);
    /* the colouring kit contradicts without backtracking; the bench reports clean runs */
    KlyTileset c;
    load(&c, colour_kit);
    KlyTilesetBenchDesc d2 = { { 6, 1, 6 }, 8, 1, 0 };
    kly_tileset_bench(&c, &d2, &rep);
    KLY_EXPECT_EQ_INT(rep.failed_runs, 0);
    KLY_EXPECT_EQ_INT(rep.never_placed.len, 0);
    KLY_EXPECT_EQ_INT(rep.unmatched_sockets.len, 0);
    kly_tileset_bench_report_free(&rep);
    /* an impossible kit shows up as a contradiction rate */
    const char *bad = "tileset \"bad\" {\n"
                      "    socket \"lonely\" self=#false\n"
                      "    socket \"v\" vertical=#true\n"
                      "    tile \"x\" { faces sides=\"lonely\" top=\"v\" bottom=\"v\"; }\n"
                      "}\n";
    KlyTileset b;
    load(&b, bad);
    KlyTilesetBenchDesc d3 = { { 3, 1, 3 }, 4, 1, 0 };
    KLY_EXPECT(!kly_tileset_bench(&b, &d3, &rep));
    KLY_EXPECT(rep.contradiction_rate == 1.0);
    KLY_EXPECT(rep.failed_cells > 0);
    kly_tileset_bench_report_free(&rep);
    kly_tileset_free(&b);
    kly_tileset_free(&c);
    kly_tileset_free(&ts);
}

KLY_TEST(wfc_learn_from_example) {
    KlyTileset kit;
    load(&kit, terrain_kit);
    KlyTileGrid *sample = kly_tile_grid_create();
    KlyWfc *w = kly_wfc_create();
    KlyWfcResult r = { 0 };
    KlyCellBox box = kly_cell_box(0, 0, 0, 12, 3, 12);
    KlyWfcGridSolve s = { box, 5, 0, NULL, NULL };
    KLY_REQUIRE(kly_wfc_solve_grid(w, &kit, sample, &s, &r));
    KlyTileset learned;
    KlyTilesetError err;
    bool ok = kly_tileset_learn(&learned, &kit, sample, box, 0, &err);
    if (!ok) fprintf(stderr, "%s\n", err.msg);
    KLY_REQUIRE(ok);
    /* the sample is valid under the learned rules */
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(sample, &learned, box, NULL), 0);
    KLY_EXPECT(kly_tileset_find_socket(&learned, "L0") >= 0);
    /* the learned kit solves new volumes */
    KlyTileGrid *g = kly_tile_grid_create();
    s.seed = 99;
    KLY_EXPECT(kly_wfc_solve_grid(w, &learned, g, &s, &r));
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &learned, box, NULL), 0);
    /* and round-trips as text for the designer to refine */
    KlyStrBuf sb = { 0 };
    kly_tileset_write(&learned, &sb);
    KlyTileset again;
    KLY_EXPECT(kly_tileset_parse(&again, kly_sb_str(&sb), &err));
    KLY_EXPECT_EQ_U64(kly_tileset_hash(&again), kly_tileset_hash(&learned));
    kly_tileset_free(&again);
    kly_sb_free(&sb);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&learned);
    kly_tile_grid_destroy(sample);
    kly_wfc_result_free(&r);
    kly_wfc_destroy(w);
    kly_tileset_free(&kit);
}

/* ---- performance ---- */

/* Pipes: every combination of pipe / no pipe on the six faces (64 tiles)
 * plus 16 decorated pieces with asymmetric edges in all rotations and
 * mirrors: about 200 variants. */
static void build_pipe_kit(KlyTileset *ts) {
    kly_tileset_init(ts, "pipes");
    int32_t p = kly_tileset_add_socket(ts, "p", false, KLY_SOCKET_SYMMETRIC);
    int32_t n = kly_tileset_add_socket(ts, "n", false, KLY_SOCKET_SYMMETRIC);
    int32_t e = kly_tileset_add_socket(ts, "e", false, KLY_SOCKET_ASYMMETRIC);
    int32_t vp = kly_tileset_add_socket(ts, "vp", true, KLY_SOCKET_SYM_ALL);
    int32_t vn = kly_tileset_add_socket(ts, "vn", true, KLY_SOCKET_SYM_ALL);
    kly_tileset_add_compat(ts, (uint32_t)n, (uint32_t)e);
    char name[32];
    for (uint32_t m = 0; m < 64; ++m) {
        snprintf(name, sizeof name, "pipe%02u", m);
        KlyTileDef *t = kly_tileset_add_tile(ts, name, 0);
        t->weight = m == 0 ? 40 : 1 + (m % 7);
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
            bool on = (m >> f) & 1u;
            t->faces[f].socket = (uint16_t)(kly_face_is_vertical(f) ? (on ? vp : vn) : (on ? p : n));
        }
    }
    for (uint32_t m = 0; m < 16; ++m) {
        snprintf(name, sizeof name, "deco%02u", m);
        KlyTileDef *t = kly_tileset_add_tile(ts, name, 0);
        t->weight = 2;
        t->rotations = 4;
        t->mirror = m & 1u;
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f)
            t->faces[f].socket = (uint16_t)(kly_face_is_vertical(f) ? vn : ((m >> (f / 2)) & 1u ? e : n));
        t->faces[KLY_FACE_NX].orient = 1;
    }
    KlyTilesetError err;
    KLY_CHECK(kly_tileset_compile(ts, &err));
}

KLY_TEST(wfc_perf_32x8x32) {
    KlyTileset pipes, terrain;
    build_pipe_kit(&pipes);
    load(&terrain, terrain_kit);
    KlyCellBox box = kly_cell_box(0, 0, 0, 32, 8, 32);
    const KlyTileset *sets[2] = { &pipes, &terrain };
    const char *names[2] = { "pipes", "terrain" };
    for (int k = 0; k < 2; ++k) {
        KlyWfcResult r = { 0 };
        uint64_t t0 = kly_time_ns();
        solve_hash(sets[k], box, 1234, &r);
        double ms = (double)(kly_time_ns() - t0) / 1e6;
        if (getenv("KLY_TEST_VERBOSE") || getenv("KLY_TEST_BENCH"))
            fprintf(stderr,
                    "    %s: %u variants, 32x8x32 solved in %.2f ms (%u decisions, %u backtracks, %u restarts, %u "
                    "failed)\n",
                    names[k], kly_tileset_variant_count(sets[k], 0), ms, r.decisions, r.backtracks, r.restarts,
                    r.failures.len);
        KLY_EXPECT(r.ok);
        KLY_EXPECT(ms < 10000.0); /* generous for debug builds; release numbers are in the report */
        kly_wfc_result_free(&r);
    }
    KLY_EXPECT(kly_tileset_variant_count(&pipes, 0) > 150);
    kly_tileset_free(&pipes);
    kly_tileset_free(&terrain);
}
