#include "kly_test.h"
#include "kly/job.h"
#include "kly/thread.h"
#include "kly/tilebuild.h"
#include "kly/zonegen.h"

#include <stdlib.h>

static void load(KlyTileset *ts, const char *src) {
    KlyTilesetError err;
    if (!kly_tileset_parse(ts, kly_str(src), &err)) {
        fprintf(stderr, "tileset line %u: %s\n", err.line, err.msg);
        kly_panic("bad test tileset");
    }
}

static int32_t tile_at(const KlyTileGrid *g, int32_t x, int32_t y, int32_t z, uint32_t layer) {
    KlyTileCell c = kly_tile_grid_get(g, x, y, z, layer);
    return c.tile == KLY_TILE_NONE ? -1 : c.tile;
}

static const char *tile_name(const KlyTileset *ts, const KlyTileGrid *g, int32_t x, int32_t y, int32_t z,
                             uint32_t layer) {
    int32_t t = tile_at(g, x, y, z, layer);
    return t < 0 ? "-" : ts->tiles.data[t].name;
}

static bool is_wall_piece(const char *n) { return strncmp(n, "wall", 4) == 0 || strcmp(n, "pillar") == 0; }

/* ---- Jac's story, steps 5-6 ---- */

KLY_TEST(build_jac_two_rooms_get_walls_and_a_door) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    /* two 5x3x5 rooms (walls included) sharing the wall at x = 4 */
    uint32_t ra = kly_tile_room_add(b, kly_cell_box(0, 0, 0, 5, 3, 5), NULL);
    uint32_t rb = kly_tile_room_add(b, kly_cell_box(4, 0, 0, 9, 3, 5), NULL);
    KLY_EXPECT(ra && rb && ra != rb);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    uint32_t nfail = 0;
    const KlyWfcFailure *fl = kly_tile_build_failures(b, &nfail);
    for (uint32_t q = 0; q < nfail; ++q) fprintf(stderr, "    failed cell %d %d %d layer %u\n", fl[q].cell.x, fl[q].cell.y, fl[q].cell.z, fl[q].layer);
    KLY_EXPECT_EQ_INT(nfail, 0);
    /* exactly one door, in the middle of the shared wall, on the floor row */
    KlyIVec3List doors = { 0 };
    KLY_EXPECT_EQ_INT(kly_tile_room_doors(b, &doors), 1);
    KLY_REQUIRE(doors.len == 1);
    KLY_EXPECT(doors.data[0].x == 4 && doors.data[0].y == 0 && doors.data[0].z == 2);
    KLY_EXPECT_EQ_INT(kly_tile_room_unreachable(b), 0);
    KlyTileCell hole = kly_tile_grid_get(g, 4, 0, 2, KLY_TILE_LAYER_STRUCTURE);
    KLY_REQUIRE(hole.tile != KLY_TILE_NONE);
    KlyTileCell door = kly_tile_grid_get(g, 4, 0, 2, KLY_TILE_LAYER_OPENING);
    KLY_EXPECT_STR(ts.tiles.data[hole.tile].name, "wall_door");
    KLY_EXPECT_STR(tile_name(&ts, g, 4, 0, 2, KLY_TILE_LAYER_OPENING), "door");
    KLY_EXPECT_EQ_INT(door.xform, hole.xform); /* the door sits in the hole */
    KLY_EXPECT_EQ_INT(hole.xform, 1);          /* the shared wall runs along Z */
    /* the wall continues above the door */
    KLY_EXPECT_STR(tile_name(&ts, g, 4, 1, 2, 0), "wall");
    /* shells, floors, air, ceilings and the outside ring */
    for (int32_t y = 0; y < 3; ++y)
        for (int32_t z = -1; z <= 5; ++z)
            for (int32_t x = -1; x <= 9; ++x) {
                const char *n = tile_name(&ts, g, x, y, z, 0);
                bool outside = x < 0 || x > 8 || z < 0 || z > 4;
                bool shell = !outside && (x == 0 || x == 4 || x == 8 || z == 0 || z == 4);
                if (outside) KLY_EXPECT_STR(n, "outside");
                else if (shell) KLY_EXPECT(is_wall_piece(n));
                else if (y == 0) KLY_EXPECT_STR(n, "floor");
                else if (y == 1) KLY_EXPECT_STR(n, "air");
                else KLY_EXPECT_STR(n, "ceiling");
                if (strcmp(n, "wall_window") == 0) KLY_EXPECT(x == 0 || x == 8 || z == 0 || z == 4);
                if (!outside && !shell) KLY_EXPECT_EQ_INT(tile_at(g, x, y, z, KLY_TILE_LAYER_OPENING), -1);
            }
    /* corners and junctions came out right */
    KLY_EXPECT_STR(tile_name(&ts, g, 0, 0, 0, 0), "wall_corner");
    KLY_EXPECT_STR(tile_name(&ts, g, 8, 2, 4, 0), "wall_corner");
    KLY_EXPECT_STR(tile_name(&ts, g, 4, 1, 0, 0), "wall_t");
    KLY_EXPECT_STR(tile_name(&ts, g, 4, 1, 4, 0), "wall_t");
    KlyCellBox all = kly_cell_box(-2, -1, -2, 11, 4, 7);
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, all, NULL), 0);
    kly_vec_free(&doors);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_rooms_connectivity) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 1 });
    /* three rooms in a row and one more behind the middle one */
    kly_tile_room_add(b, kly_cell_box(0, 0, 0, 5, 2, 5), NULL);
    kly_tile_room_add(b, kly_cell_box(4, 0, 0, 10, 2, 5), NULL);
    kly_tile_room_add(b, kly_cell_box(9, 0, 0, 14, 2, 5), NULL);
    kly_tile_room_add(b, kly_cell_box(4, 0, 4, 10, 2, 9), NULL);
    KLY_EXPECT_EQ_INT(kly_tile_room_doors(b, NULL), 3);
    KLY_EXPECT_EQ_INT(kly_tile_room_unreachable(b), 0);
    /* a detached room can't be reached */
    uint32_t far = kly_tile_room_add(b, kly_cell_box(30, 0, 30, 34, 2, 34), NULL);
    KLY_EXPECT_EQ_INT(kly_tile_room_unreachable(b), 1);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, kly_cell_box(-2, -1, -2, 40, 3, 40), NULL), 0);
    KLY_EXPECT(kly_tile_room_remove(b, far, NULL));
    KLY_EXPECT_EQ_INT(kly_tile_room_unreachable(b), 0);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_INT(tile_at(g, 31, 0, 31, 0), -1); /* removed room's tiles are gone */
    /* overlapping rooms open into each other without a door */
    KlyTileGrid *g2 = kly_tile_grid_create();
    KlyTileBuild *b2 = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g2, .seed = 1 });
    kly_tile_room_add(b2, kly_cell_box(0, 0, 0, 6, 2, 6), NULL);
    kly_tile_room_add(b2, kly_cell_box(3, 0, 3, 9, 2, 9), NULL);
    KLY_EXPECT_EQ_INT(kly_tile_room_doors(b2, NULL), 0);
    KLY_EXPECT_EQ_INT(kly_tile_room_unreachable(b2), 0);
    KLY_EXPECT(kly_tile_build_solve(b2, NULL));
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g2, &ts, kly_cell_box(-2, -1, -2, 11, 3, 11), NULL), 0);
    kly_tile_build_destroy(b2);
    kly_tile_grid_destroy(g2);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* ---- Paint with corner rules ---- */

static const char *shell_kit =
    "tileset \"shell\" {\n"
    "    socket \"x\"\n"
    "    socket \"v\" vertical=#true\n"
    "    tile \"air\" { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"0000/0000\"; empty; }\n"
    "    tile \"found_1\" rotations=4 { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"0000/1000\"; }\n"
    "    tile \"found_2\" rotations=4 { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"0000/1100\"; }\n"
    "    tile \"found_d\" rotations=2 { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"0000/1001\"; }\n"
    "    tile \"found_3\" rotations=4 { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"0000/1110\"; }\n"
    "    tile \"found_4\" { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"0000/1111\"; }\n"
    "    tile \"roof_1\" rotations=4 { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"1000/0000\"; }\n"
    "    tile \"roof_2\" rotations=4 { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"1100/0000\"; }\n"
    "    tile \"roof_d\" rotations=2 { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"1001/0000\"; }\n"
    "    tile \"roof_3\" rotations=4 { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"1110/0000\"; }\n"
    "    tile \"roof_4\" weight=5 { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"1111/0000\"; }\n"
    "    tile \"roof_chimney\" weight=5 { faces sides=\"x\" top=\"v\" bottom=\"v\"; corners \"1111/0000\"; }\n"
    "}\n";

static void check_corners(const KlyTileset *ts, const KlyTileGrid *g, const KlyTileBuild *b, KlyCellBox cells) {
    for (int32_t y = cells.min[1]; y < cells.max[1]; ++y)
        for (int32_t z = cells.min[2]; z < cells.max[2]; ++z)
            for (int32_t x = cells.min[0]; x < cells.max[0]; ++x) {
                KlyTileIntent in = kly_tile_build_intent(b, x, y, z);
                KlyTileCell c = kly_tile_grid_get(g, x, y, z, 0);
                if (!(in.flags & KLY_INTENT_HAS_CORNERS)) {
                    KLY_EXPECT_EQ_INT(c.tile, KLY_TILE_NONE);
                    continue;
                }
                int32_t v = kly_tileset_find_variant(ts, c);
                KLY_REQUIRE(v >= 0);
                KLY_EXPECT_EQ_INT(kly_tileset_variant(ts, 0, (uint32_t)v)->corners, in.corners);
            }
}

KLY_TEST(build_paint_corner_rules_pick_shells) {
    KlyTileset ts;
    load(&ts, shell_kit);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 3 });
    /* an L-shaped footprint */
    kly_tile_paint(b, kly_cell_box(0, 0, 0, 6, 1, 3), 1, NULL);
    kly_tile_paint(b, kly_cell_box(0, 0, 3, 3, 1, 8), 1, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KlyCellBox around = kly_cell_box(-3, -3, -3, 10, 3, 12);
    check_corners(&ts, g, b, around);
    /* spot checks: an outer corner, an inner corner, a flat roof */
    KLY_EXPECT_STR(tile_name(&ts, g, -1, 0, -1, 0), "roof_1");
    KLY_EXPECT_STR(tile_name(&ts, g, 2, 0, 2, 0), "roof_3");
    KLY_EXPECT_STR(tile_name(&ts, g, -1, -1, 4, 0), "found_2");
    const char *flat = tile_name(&ts, g, 1, 0, 1, 0);
    KLY_EXPECT(strcmp(flat, "roof_4") == 0 || strcmp(flat, "roof_chimney") == 0);
    /* WFC picks variations by weight: both flat roofs appear */
    uint32_t plain = 0, chimney = 0;
    for (int32_t z = 0; z < 8; ++z)
        for (int32_t x = 0; x < 6; ++x) {
            const char *n = tile_name(&ts, g, x, 0, z, 0);
            plain += strcmp(n, "roof_4") == 0;
            chimney += strcmp(n, "roof_chimney") == 0;
        }
    KLY_EXPECT(plain > 0 && chimney > 0);
    /* erase a column: the shell follows; erase everything: nothing is left */
    kly_tile_paint(b, kly_cell_box(1, 0, 1, 2, 1, 2), 0, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    check_corners(&ts, g, b, around);
    KLY_EXPECT_STR(tile_name(&ts, g, 1, 0, 1, 0), "roof_3");
    kly_tile_paint(b, kly_cell_box(-5, -5, -5, 10, 5, 10), 0, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 0);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_edits_resolve_only_dirty_plus_margin) {
    KlyTileset ts;
    load(&ts, shell_kit);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 11 });
    kly_tile_paint(b, kly_cell_box(0, 0, 0, 16, 1, 16), 1, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT(kly_tile_dirty_empty(kly_tile_build_dirty(b)));
    KlyTileChanges ch = { 0 };
    kly_tile_paint(b, kly_cell_box(8, 0, 8, 9, 1, 9), 0, &ch);
    KLY_EXPECT_EQ_INT(ch.voxels.len, 1);
    /* the voxel touches tile cells 7..8 on each axis (y -1..0) */
    KlyCellBoxList regions = { 0 };
    kly_tile_dirty_regions(kly_tile_build_dirty(b), 2, &regions);
    KLY_REQUIRE(regions.len == 1);
    KlyCellBox r = regions.data[0];
    KLY_EXPECT(r.min[0] == 5 && r.max[0] == 11 && r.min[1] == -3 && r.max[1] == 3);
    KLY_EXPECT(kly_tile_build_solve(b, &ch));
    KLY_EXPECT(ch.tiles.len > 0);
    kly_vec_foreach(KlyTileChange, c, &ch.tiles) KLY_EXPECT(kly_cell_box_contains(r, c->cell.x, c->cell.y, c->cell.z));
    KlyTileSolveStats st = kly_tile_build_stats(b);
    KLY_EXPECT_EQ_INT(st.regions, 1);
    KLY_EXPECT(st.cells > 0 && st.cells <= kly_cell_box_volume(r) * KLY_TILE_LAYER_COUNT);
    check_corners(&ts, g, b, kly_cell_box(-2, -2, -2, 18, 2, 18));
    kly_vec_free(&regions);
    kly_tile_changes_free(&ch);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_dirty_regions_merge) {
    KlyTileDirty d = { 0 };
    kly_tile_dirty_add(&d, 0, 0, 0);
    kly_tile_dirty_add(&d, 20, 0, 0);
    KlyCellBoxList v = { 0 };
    kly_tile_dirty_regions(&d, 2, &v);
    KLY_EXPECT_EQ_INT(v.len, 2);
    KLY_EXPECT(v.data[0].min[0] == -2 && v.data[0].max[0] == 3);
    kly_vec_clear(&v);
    kly_tile_dirty_add(&d, 6, 0, 0); /* [4, 9) leaves a one-cell gap to [-2, 3) */
    kly_tile_dirty_regions(&d, 2, &v);
    KLY_EXPECT_EQ_INT(v.len, 3);
    kly_vec_clear(&v);
    kly_tile_dirty_add(&d, 5, 0, 0); /* [3, 8) touches [-2, 3): merged */
    kly_tile_dirty_regions(&d, 2, &v);
    KLY_EXPECT_EQ_INT(v.len, 2);
    KLY_EXPECT(v.data[0].min[0] == -2 && v.data[0].max[0] == 9);
    /* many cells in a block collapse to one box */
    kly_tile_dirty_clear(&d);
    kly_vec_clear(&v);
    kly_tile_dirty_add_box(&d, kly_cell_box(0, 0, 0, 40, 2, 40));
    kly_tile_dirty_regions(&d, 2, &v);
    KLY_EXPECT_EQ_INT(v.len, 1);
    KLY_EXPECT(v.data[0].min[0] == -2 && v.data[0].max[2] == 42);
    kly_vec_free(&v);
    kly_tile_dirty_free(&d);
}

/* ---- Line ---- */

static const char *fence_kit =
    "tileset \"fence\" {\n"
    "    tags \"line\"\n"
    "    socket \"x\"\n"
    "    socket \"v\" vertical=#true\n"
    "    tile \"post\" { faces sides=\"x\" top=\"v\" bottom=\"v\"; tags \"line\"; connects; }\n"
    "    tile \"end\" rotations=4 { faces sides=\"x\" top=\"v\" bottom=\"v\"; tags \"line\"; connects \"px\"; }\n"
    "    tile \"straight\" rotations=2 { faces sides=\"x\" top=\"v\" bottom=\"v\"; tags \"line\"; connects \"px\" \"nx\"; }\n"
    "    tile \"corner\" rotations=4 { faces sides=\"x\" top=\"v\" bottom=\"v\"; tags \"line\"; connects \"px\" \"pz\"; }\n"
    "    tile \"tee\" rotations=4 { faces sides=\"x\" top=\"v\" bottom=\"v\"; tags \"line\"; connects \"px\" \"nx\" \"pz\"; }\n"
    "    tile \"cross\" { faces sides=\"x\" top=\"v\" bottom=\"v\"; tags \"line\"; connects \"px\" \"nx\" \"pz\" \"nz\"; }\n"
    "%s"
    "}\n";

static const char *fence_diag =
    "    tile \"diag\" rotations=2 { faces sides=\"x\" top=\"v\" bottom=\"v\"; tags \"line\"; connects \"pxpz\" \"nxnz\"; }\n"
    "    tile \"diag_end\" rotations=4 { faces sides=\"x\" top=\"v\" bottom=\"v\"; tags \"line\"; connects \"pxpz\"; }\n"
    "    tile \"bend\" rotations=4 mirror=#true { faces sides=\"x\" top=\"v\" bottom=\"v\"; tags \"line\"; connects \"px\" \"nxpz\"; }\n";

static void load_fence(KlyTileset *ts, bool diag) {
    char buf[4096];
    snprintf(buf, sizeof buf, fence_kit, diag ? fence_diag : "");
    load(ts, buf);
}

KLY_TEST(build_line_uses_diagonals_when_present) {
    KlyTileset ts;
    load_fence(&ts, true);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 5 });
    /* straight, then a 45 degree turn, then diagonal */
    const int32_t pts[3][2] = { { 0, 0 }, { 4, 0 }, { 8, 4 } };
    KLY_EXPECT(kly_tile_line(b, pts, 3, 0, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_STR(tile_name(&ts, g, 0, 0, 0, 0), "end");
    KLY_EXPECT_STR(tile_name(&ts, g, 2, 0, 0, 0), "straight");
    KLY_EXPECT_STR(tile_name(&ts, g, 4, 0, 0, 0), "bend");
    KLY_EXPECT_STR(tile_name(&ts, g, 6, 0, 2, 0), "diag");
    KLY_EXPECT_STR(tile_name(&ts, g, 8, 0, 4, 0), "diag_end");
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 9);
    /* every piece's connections match the line */
    for (int32_t z = -1; z <= 5; ++z)
        for (int32_t x = -1; x <= 9; ++x) {
            KlyTileCell c = kly_tile_grid_get(g, x, 0, z, 0);
            if (c.tile == KLY_TILE_NONE) continue;
            int32_t v = kly_tileset_find_variant(&ts, c);
            KLY_EXPECT_EQ_INT(kly_tileset_variant(&ts, 0, (uint32_t)v)->connects, kly_tile_build_intent(b, x, 0, z).connects);
        }
    /* a crossing line merges connections into a cross */
    const int32_t cross[2][2] = { { 2, -2 }, { 2, 2 } };
    KLY_EXPECT(kly_tile_line(b, cross, 2, 0, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_STR(tile_name(&ts, g, 2, 0, 0, 0), "cross");
    KLY_EXPECT_STR(tile_name(&ts, g, 2, 0, -2, 0), "end");
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_line_falls_back_to_staircase) {
    KlyTileset ts;
    load_fence(&ts, false);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 5 });
    const int32_t pts[2][2] = { { 0, 0 }, { 3, 3 } };
    KLY_EXPECT(kly_tile_line(b, pts, 2, 1, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 7); /* 4 diagonal steps become 7 straight-connected cells */
    KLY_EXPECT_STR(tile_name(&ts, g, 0, 1, 0, 0), "end");
    KLY_EXPECT_STR(tile_name(&ts, g, 1, 1, 0, 0), "corner");
    KLY_EXPECT_STR(tile_name(&ts, g, 3, 1, 3, 0), "end");
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, kly_cell_box(-1, 0, -1, 5, 3, 5), NULL), 0);
    /* an L that the four-connected kit can do directly */
    const int32_t l[3][2] = { { 10, 0 }, { 14, 0 }, { 14, 3 } };
    KLY_EXPECT(kly_tile_line(b, l, 3, 1, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_STR(tile_name(&ts, g, 14, 1, 0, 0), "corner");
    KLY_EXPECT_STR(tile_name(&ts, g, 14, 1, 2, 0), "straight");
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* ---- Pin and Reroll ---- */

KLY_TEST(build_pin_and_reroll) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 8 });
    kly_tile_room_add(b, kly_cell_box(0, 0, 0, 9, 3, 7), NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    uint16_t window = (uint16_t)kly_tileset_find_tile(&ts, "wall_window");
    uint16_t wall = (uint16_t)kly_tileset_find_tile(&ts, "wall");
    /* choose a window for an outer wall cell, and lock a plain wall next to it */
    KlyTileCell choice = kly_tile_cell(window, 0);
    KlyTileChanges ch = { 0 };
    KLY_EXPECT(kly_tile_pin(b, 3, 1, 0, 0, &choice, &ch));
    KLY_EXPECT(!kly_tile_pin(b, 3, 1, 0, 1, &choice, NULL)); /* wrong layer */
    KLY_EXPECT_EQ_INT(ch.tiles.len, 1);
    KlyTileCell w4 = kly_tile_cell(wall, 0);
    KLY_EXPECT(kly_tile_pin(b, 4, 1, 0, 0, &w4, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    for (uint64_t seed = 1; seed < 6; ++seed) {
        kly_tile_reroll(b, kly_cell_box(0, 0, 0, 9, 3, 2), seed, NULL);
        KLY_EXPECT(kly_tile_build_solve(b, NULL));
        KLY_EXPECT_EQ_INT(tile_at(g, 3, 1, 0, 0), window);
        KLY_EXPECT_EQ_INT(tile_at(g, 4, 1, 0, 0), wall);
        KLY_EXPECT(kly_tile_grid_get(g, 3, 1, 0, 0).xform & KLY_TILE_PINNED);
        KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, kly_cell_box(-1, -1, -1, 10, 4, 8), NULL), 0);
    }
    KLY_EXPECT(kly_tile_unpin(b, 3, 1, 0, 0, NULL));
    KLY_EXPECT(!kly_tile_unpin(b, 3, 1, 0, 0, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT(!(kly_tile_grid_get(g, 3, 1, 0, 0).xform & KLY_TILE_PINNED));
    kly_tile_changes_free(&ch);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

static uint64_t reroll_run(const KlyTileset *ts, uint64_t reroll_seed, uint32_t rerolls) {
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = ts, .grid = g, .seed = 21 });
    kly_tile_paint(b, kly_cell_box(0, 0, 0, 10, 1, 10), 1, NULL);
    kly_tile_build_solve(b, NULL);
    for (uint32_t i = 0; i < rerolls; ++i) {
        kly_tile_reroll(b, kly_cell_box(0, 0, 0, 9, 1, 9), reroll_seed, NULL);
        kly_tile_build_solve(b, NULL);
    }
    uint64_t h = kly_tile_grid_hash(g, kly_cell_box(-2, -2, -2, 12, 2, 12));
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    return h;
}

KLY_TEST(build_reroll_is_deterministic) {
    KlyTileset ts;
    load(&ts, shell_kit);
    uint64_t base = reroll_run(&ts, 0, 0);
    uint64_t r5 = reroll_run(&ts, 5, 1);
    KLY_EXPECT(r5 != base);
    KLY_EXPECT_EQ_U64(reroll_run(&ts, 5, 1), r5);
    KLY_EXPECT_EQ_U64(reroll_run(&ts, 5, 2), r5); /* same seed, same region: same result */
    KLY_EXPECT(reroll_run(&ts, 6, 1) != r5);
    kly_tileset_free(&ts);
}

/* ---- async solves ---- */

static uint64_t edit_sequence(const KlyTileset *ts, KlyJobSystem *js, uint32_t *regions) {
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = ts, .grid = g, .seed = 77, .jobs = js });
    /* several separate buildings: several regions solved in parallel */
    for (int i = 0; i < 6; ++i) kly_tile_paint(b, kly_cell_box(i * 14, 0, 0, i * 14 + 6, 1 + i % 2, 5 + i), 1, NULL);
    uint32_t n = kly_tile_build_solve_async(b);
    if (regions) *regions = n;
    /* the editor polls; a new edit waits for (and applies) the pending solve first */
    kly_tile_paint(b, kly_cell_box(2, 0, 2, 4, 1, 4), 0, NULL);
    KLY_CHECK(!kly_tile_build_busy(b));
    kly_tile_build_solve_async(b);
    kly_tile_build_apply(b, NULL);
    kly_tile_paint(b, kly_cell_box(30, 0, 0, 34, 2, 3), 1, NULL);
    kly_tile_build_solve(b, NULL);
    uint64_t h = kly_tile_grid_hash(g, kly_cell_box(-5, -5, -5, 100, 10, 20));
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    return h;
}

KLY_TEST(build_async_matches_sync) {
    KlyTileset ts;
    load(&ts, shell_kit);
    uint32_t regions = 0;
    uint64_t sync = edit_sequence(&ts, NULL, &regions);
    KLY_EXPECT_EQ_INT(regions, 6);
    KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "tiles" });
    for (int run = 0; run < 4; ++run) KLY_EXPECT_EQ_U64(edit_sequence(&ts, js, NULL), sync);
    kly_jobs_destroy(js);
    KlyJobSystem *js1 = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 1, .name = "tiles1" });
    KLY_EXPECT_EQ_U64(edit_sequence(&ts, js1, NULL), sync);
    kly_jobs_destroy(js1);
    kly_tileset_free(&ts);
}

/* ---- undo / redo ---- */

KLY_TEST(build_undo_redo) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 4 });
    KlyCellBox all = kly_cell_box(-3, -3, -3, 15, 5, 10);
    KlyTileChanges step1 = { 0 }, step2 = { 0 }, step3 = { 0 };
    kly_tile_room_add(b, kly_cell_box(0, 0, 0, 5, 3, 5), &step1);
    kly_tile_build_solve(b, &step1);
    uint64_t h1 = kly_tile_grid_hash(g, all);
    kly_tile_room_add(b, kly_cell_box(4, 0, 0, 10, 3, 5), &step2);
    kly_tile_build_solve(b, &step2);
    uint64_t h2 = kly_tile_grid_hash(g, all);
    KLY_EXPECT_EQ_INT(kly_tile_room_doors(b, NULL), 1);
    KlyTileIntent in = { 0, 0, 0, KLY_INTENT_PRESENT };
    in.tags = kly_tileset_tag_bit(&ts, "outside");
    kly_tile_build_set_intent(b, 12, 0, 0, &in, &step3);
    kly_tile_build_solve(b, &step3);
    KLY_EXPECT_STR(tile_name(&ts, g, 12, 0, 0, 0), "outside");
    /* undo in reverse order */
    kly_tile_changes_undo(b, &step3);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, all), h2);
    KLY_EXPECT_EQ_INT(kly_tile_build_intent(b, 12, 0, 0).flags, 0);
    kly_tile_changes_undo(b, &step2);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, all), h1);
    KLY_EXPECT_EQ_INT(kly_tile_room_count(b), 1);
    KLY_EXPECT_EQ_INT(kly_tile_room_doors(b, NULL), 0);
    kly_tile_changes_undo(b, &step1);
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 0);
    KLY_EXPECT_EQ_INT(kly_tile_room_count(b), 0);
    /* and redo forward */
    kly_tile_changes_redo(b, &step1);
    kly_tile_changes_redo(b, &step2);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, all), h2);
    KLY_EXPECT_EQ_INT(kly_tile_room_count(b), 2);
    KLY_EXPECT_EQ_INT(kly_tile_room_doors(b, NULL), 1);
    /* editing after an undo keeps working */
    kly_tile_paint(b, kly_cell_box(0, 5, 0, 1, 6, 1), 0, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, all), h2);
    kly_tile_changes_free(&step1);
    kly_tile_changes_free(&step2);
    kly_tile_changes_free(&step3);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* ---- a big interior, timed ---- */

KLY_TEST(build_perf_large_interior) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 99 });
    /* a 4 x 4 block of rooms, 3 storeys of 2-cell-high rooms: ~32 x 8 x 32 cells */
    for (int32_t s = 0; s < 3; ++s)
        for (int32_t i = 0; i < 4; ++i)
            for (int32_t j = 0; j < 4; ++j)
                kly_tile_room_add(b, kly_cell_box(i * 8, s * 3, j * 8, i * 8 + 9, s * 3 + 3, j * 8 + 9), NULL);
    uint64_t t0 = kly_time_ns();
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    double ms = (double)(kly_time_ns() - t0) / 1e6;
    KlyTileSolveStats st = kly_tile_build_stats(b);
    if (getenv("KLY_TEST_VERBOSE") || getenv("KLY_TEST_BENCH"))
        fprintf(stderr, "    interior: %u rooms, %llu cells solved in %.2f ms (%u regions, %u backtracks, %u failures)\n",
                kly_tile_room_count(b), (unsigned long long)st.cells / KLY_TILE_LAYER_COUNT, ms, st.regions,
                st.backtracks, st.failures);
    KLY_EXPECT_EQ_INT(st.failures, 0);
    KLY_EXPECT_EQ_INT(kly_tile_room_unreachable(b), 32);  /* storeys above have no stairs */
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, kly_cell_box(-2, -1, -2, 36, 10, 36), NULL), 0);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* ---- zone generators ---- */

static uint64_t gen_block_key(void *user, int32_t bx, int32_t by, int32_t bz) {
    (void)user;
    return kly_hash_combine(kly_hash_combine((uint64_t)(uint32_t)bx, (uint64_t)(uint32_t)by), (uint64_t)(uint32_t)bz);
}

typedef struct GenState {
    uint32_t calls, coarse_calls;
    uint64_t last_seed;
    uint32_t last_version;
    int64_t density;
} GenState;

static bool gen_fill(const KlyZoneGenInput *in, KlyZoneSink *out, void *user) {
    GenState *st = user;
    st->calls++;
    st->last_seed = in->seed;
    st->last_version = in->version;
    st->density = in->params ? kly_kdl_as_int(kly_kdl_get_prop(in->params, "density"), -1) : -1;
    KlyWfc *w = kly_wfc_create();
    KlyWfcResult r = { 0 };
    bool ok = kly_wfc_lattice_solve(w, in->seams, in->cell.x, in->cell.y, in->cell.z, out->tiles, &r);
    kly_wfc_result_free(&r);
    kly_wfc_destroy(w);
    KlyRng rng = kly_rng_seed(in->seed, 1);
    for (uint64_t n = 0; n < 3; ++n) {
        KlyZoneSpawn sp = { kly_zone_spawn_id(in->seed, n), "crate", kly_v3(kly_rng_f32(&rng), 0, 0), { 0, 0, 0, 1 } };
        kly_zone_sink_spawn(out, &sp);
    }
    return ok;
}

static bool gen_coarse(const KlyZoneGenInput *in, KlyZoneSink *out, void *user) {
    GenState *st = user;
    st->coarse_calls++;
    uint8_t *occ = kly_zone_sink_coarse(out, 2, 1, 2);
    occ[0] = occ[3] = 1;
    (void)in;
    return true;
}

static bool gen_other(const KlyZoneGenInput *in, KlyZoneSink *out, void *user) {
    (void)in;
    (void)out;
    (*(uint32_t *)user)++;
    return true;
}

static void pipe_kit(KlyTileset *ts) {
    load(ts, "tileset \"p\" {\n"
             "    socket \"p\"\n    socket \"n\"\n    socket \"vp\" vertical=#true\n    socket \"vn\" vertical=#true\n"
             "    tile \"empty\" weight=6 { faces sides=\"n\" top=\"vn\" bottom=\"vn\"; }\n"
             "    tile \"line\" rotations=2 { faces px=\"p\" nx=\"p\" pz=\"n\" nz=\"n\" top=\"vn\" bottom=\"vn\"; }\n"
             "    tile \"bend\" rotations=4 { faces px=\"p\" nx=\"n\" pz=\"p\" nz=\"n\" top=\"vn\" bottom=\"vn\"; }\n"
             "    tile \"tee\" rotations=4 { faces px=\"p\" nx=\"p\" pz=\"p\" nz=\"n\" top=\"vn\" bottom=\"vn\"; }\n"
             "    tile \"end\" rotations=4 { faces px=\"p\" nx=\"n\" pz=\"n\" nz=\"n\" top=\"vn\" bottom=\"vn\"; }\n"
             "    tile \"cross\" { faces sides=\"p\" top=\"vn\" bottom=\"vn\"; }\n"
             "}\n");
}

KLY_TEST(zonegen_registry_lookup_and_precedence) {
    KlyZoneGenRegistry *r = kly_zone_gen_registry_create();
    uint32_t hits = 0;
    KlyZoneGenId world = kly_zone_generator_register(
        r, &(KlyZoneGenDesc){ .name = "fields", .world_key = "Main", .whole_world = true, .generate = gen_other, .user = &hits });
    KlyZoneGenId town = kly_zone_generator_register(
        r, &(KlyZoneGenDesc){ .name = "town", .world_key = "Main", .region = kly_cell_box(0, 0, 0, 4, 1, 4), .version = 2,
                              .generate = gen_other, .user = &hits });
    KlyZoneGenId plaza = kly_zone_generator_register(
        r, &(KlyZoneGenDesc){ .name = "plaza", .world_key = "Main", .region = kly_cell_box(1, 0, 1, 3, 1, 3),
                              .generate = gen_other, .user = &hits });
    KlyZoneGenId spirit = kly_zone_generator_register(
        r, &(KlyZoneGenDesc){ .name = "spirit", .world_key = "Spirit", .whole_world = true, .generate = gen_other });
    KLY_EXPECT(world && town && plaza && spirit);
    KLY_EXPECT_EQ_INT(kly_zone_generator_register(r, &(KlyZoneGenDesc){ .world_key = "Main", .region = kly_cell_box(0, 0, 0, 0, 1, 1), .generate = gen_other }), 0);
    KLY_EXPECT_EQ_INT(kly_zone_generator_find(r, "Main", 0, 0, 0), town);
    KLY_EXPECT_EQ_INT(kly_zone_generator_find(r, "Main", 2, 0, 2), plaza);
    KLY_EXPECT_EQ_INT(kly_zone_generator_find(r, "Main", 9, 0, 9), world);
    KLY_EXPECT_EQ_INT(kly_zone_generator_find(r, "Spirit", 2, 0, 2), spirit);
    KLY_EXPECT_EQ_INT(kly_zone_generator_find(r, "Nowhere", 0, 0, 0), 0);
    KLY_EXPECT_STR(kly_zone_generator_desc(r, town)->name, "town");
    KLY_EXPECT_EQ_INT(kly_zone_generator_desc(r, town)->version, 2);
    /* equal regions: the later registration wins */
    KlyZoneGenId plaza2 = kly_zone_generator_register(
        r, &(KlyZoneGenDesc){ .name = "plaza2", .world_key = "Main", .region = kly_cell_box(1, 0, 1, 3, 1, 3),
                              .generate = gen_other, .user = &hits });
    KLY_EXPECT_EQ_INT(kly_zone_generator_find(r, "Main", 2, 0, 2), plaza2);
    KLY_EXPECT(kly_zone_generator_unregister(r, plaza2));
    KLY_EXPECT(kly_zone_generator_unregister(r, plaza));
    KLY_EXPECT(!kly_zone_generator_unregister(r, plaza));
    KLY_EXPECT_EQ_INT(kly_zone_generator_find(r, "Main", 2, 0, 2), town);
    KlyZoneSink sink;
    kly_zone_sink_init(&sink, NULL);
    KlyZoneGenId used = 0;
    KlyZoneGenRequest req = { .world_key = "Main", .world_seed = 1, .zone_key = 2, .cell = kly_iv3(2, 0, 2) };
    KLY_EXPECT(kly_zone_generate(r, &req, &sink, &used));
    KLY_EXPECT_EQ_INT(used, town);
    KLY_EXPECT_EQ_INT(hits, 1);
    KLY_EXPECT(!kly_zone_generate_coarse(r, &req, &sink, &used)); /* town has no coarse pass */
    req.world_key = "Nowhere";
    KLY_EXPECT(!kly_zone_generate(r, &req, &sink, &used));
    KLY_EXPECT_EQ_INT(used, 0);
    kly_zone_sink_free(&sink);
    kly_zone_gen_registry_destroy(r);
}

KLY_TEST(zonegen_generates_with_seams_in_any_order) {
    KlyTileset ts;
    pipe_kit(&ts);
    KlyWfcLattice lat = { 0 };
    lat.ts = &ts;
    lat.block_tiles[0] = 8;
    lat.block_tiles[1] = 3;
    lat.block_tiles[2] = 8;
    lat.world_seed = 0x5eed;
    lat.key = gen_block_key;
    KlyZoneGenRegistry *r = kly_zone_gen_registry_create();
    GenState st = { 0 };
    kly_zone_generator_register(r, &(KlyZoneGenDesc){ .name = "pipes", .world_key = "Main", .whole_world = true,
                                                      .version = 7, .generate = gen_fill, .coarse = gen_coarse, .user = &st });
    KlyKdlDoc params;
    kly_kdl_init(&params);
    KLY_REQUIRE(kly_kdl_parse(&params, KLY_STR("params density=3\n")));
    const KlyKdlNode *pn = kly_kdl_child(&params.root, "params");
    KlyIVec3 cells[2] = { kly_iv3(0, 0, 0), kly_iv3(1, 0, 0) };
    uint64_t hashes[2];
    KlyCellBox both = kly_cell_box_union(kly_wfc_lattice_block_box(&lat, 0, 0, 0), kly_wfc_lattice_block_box(&lat, 1, 0, 0));
    uint64_t spawn_ids[2][3];
    for (int order = 0; order < 2; ++order) {
        KlyTileGrid *g = kly_tile_grid_create();
        for (int k = 0; k < 2; ++k) {
            KlyIVec3 c = cells[order ? 1 - k : k];
            KlyZoneSink sink;
            kly_zone_sink_init(&sink, g);
            KlyZoneGenRequest req = { .world_key = "Main", .world_seed = lat.world_seed, .zone_key = gen_block_key(NULL, c.x, c.y, c.z),
                                      .cell = c, .tiles = kly_wfc_lattice_block_box(&lat, c.x, c.y, c.z), .seams = &lat,
                                      .params = pn };
            KLY_EXPECT(kly_zone_generate(r, &req, &sink, NULL));
            KLY_EXPECT_EQ_U64(st.last_seed, kly_wfc_zone_seed(lat.world_seed, req.zone_key));
            KLY_EXPECT_EQ_INT(st.last_version, 7);
            KLY_EXPECT_EQ_INT(st.density, 3);
            KLY_EXPECT_EQ_INT(sink.spawns.len, 3);
            KLY_EXPECT_STR(sink.spawns.data[0].type, "crate");
            if (c.x == 0)
                for (int n = 0; n < 3; ++n) {
                    if (order == 0) spawn_ids[0][n] = sink.spawns.data[n].id;
                    else KLY_EXPECT_EQ_U64(sink.spawns.data[n].id, spawn_ids[0][n]);
                }
            kly_zone_sink_free(&sink);
        }
        KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, both, NULL), 0);
        KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), kly_cell_box_volume(both));
        hashes[order] = kly_tile_grid_hash(g, both);
        kly_tile_grid_destroy(g);
    }
    KLY_EXPECT_EQ_U64(hashes[0], hashes[1]);
    (void)spawn_ids[1];
    /* coarse pass for far LOD */
    KlyZoneSink sink;
    kly_zone_sink_init(&sink, NULL);
    KlyZoneGenRequest req = { .world_key = "Main", .world_seed = 1, .zone_key = 5, .cell = kly_iv3(3, 0, 3) };
    KLY_EXPECT(kly_zone_generate_coarse(r, &req, &sink, NULL));
    KLY_EXPECT_EQ_INT(st.coarse_calls, 1);
    KLY_EXPECT(sink.coarse && sink.coarse[0] == 1 && sink.coarse[1] == 0 && sink.coarse_size[2] == 2);
    kly_zone_sink_free(&sink);
    kly_kdl_free(&params);
    kly_zone_gen_registry_destroy(r);
    kly_tileset_free(&ts);
}

/* Generated tiles go into a zone file section owned by that zone. */
typedef struct OwnerCtx {
    const KlyWfcLattice *lat;
} OwnerCtx;

static uint64_t lattice_owner(void *user, int32_t x, int32_t y, int32_t z) {
    const OwnerCtx *o = user;
    int32_t bx = x >= 0 ? x / o->lat->block_tiles[0] : -1;
    (void)y;
    (void)z;
    return (uint64_t)(int64_t)bx;
}

KLY_TEST(zonegen_output_to_zone_section) {
    KlyTileset ts;
    pipe_kit(&ts);
    KlyWfcLattice lat = { 0 };
    lat.ts = &ts;
    lat.block_tiles[0] = lat.block_tiles[2] = 6;
    lat.block_tiles[1] = 3;
    lat.world_seed = 3;
    lat.key = gen_block_key;
    KlyTileGrid *g = kly_tile_grid_create();
    KlyWfc *w = kly_wfc_create();
    KlyWfcResult res = { 0 };
    KLY_EXPECT(kly_wfc_lattice_solve(w, &lat, 0, 0, 0, g, &res));
    KLY_EXPECT(kly_wfc_lattice_solve(w, &lat, 1, 0, 0, g, &res));
    OwnerCtx oc = { &lat };
    KlyTileSection sec = { kly_cell_box(0, 0, 0, 12, 3, 6), lattice_owner, &oc, 1 };
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *zone = kly_kdl_add(&doc, NULL, "zone");
    KlyKdlNode *tiles = kly_tile_section_write_kdl(g, &ts, &sec, &doc, zone);
    KlyBinWriter bw = { 0 };
    kly_tile_section_write_bin(g, &ts, &sec, &bw);
    KlyTileGrid *h = kly_tile_grid_create(), *hb = kly_tile_grid_create();
    KlyTilesetError err;
    KLY_EXPECT(kly_tile_section_read_kdl(h, &ts, tiles, &err));
    KlyBinReader br = kly_bin_reader(bw.bytes.data, bw.bytes.len);
    KLY_EXPECT(kly_tile_section_read_bin(hb, &ts, &br, &err));
    KlyCellBox b1 = kly_wfc_lattice_block_box(&lat, 1, 0, 0);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(h, sec.box), kly_tile_grid_hash(g, b1));
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(hb, sec.box), kly_tile_grid_hash(g, b1));
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(h), kly_cell_box_volume(b1));
    kly_bin_free(&bw);
    kly_kdl_free(&doc);
    kly_tile_grid_destroy(h);
    kly_tile_grid_destroy(hb);
    kly_wfc_result_free(&res);
    kly_wfc_destroy(w);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}
