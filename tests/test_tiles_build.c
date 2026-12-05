#include "kly_test.h"
#include "kly/fs.h"
#include "kly/job.h"
#include "kly/thread.h"
#include "kly/tilebuild.h"
#include "kly/zonegen.h"

#include <stdatomic.h>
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

static uint32_t diff_cells(const KlyTileGrid *a, const KlyTileGrid *b, KlyCellBox box, KlyCellBox allowed);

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

/* A room three storeys tall in the example's kit, which names the storey
 * tags: its floor is open (the ceiling is at the top only), its walls carry
 * the skirting on the lowest storey and the cornice on the top one, its
 * door the lowest storey's; a one-storey room next to it is as before. */
KLY_TEST(build_tall_rooms_use_the_storey_tags) {
    KlyStr dir = kly_path_dirname(kly_str(__FILE__));
    char path[600];
    snprintf(path, sizeof path, "%.*s%s../examples/jac/tilesets/interior.ktiles", (int)dir.len, dir.ptr, dir.len ? "/" : "");
    size_t n;
    char *text = kly_fs_read(path, &n);
    KLY_REQUIRE(text);
    KlyTileset ts;
    KlyTilesetError err;
    KLY_REQUIRE(kly_tileset_parse(&ts, (KlyStr){ text, n }, &err));
    kly_free(text);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    KLY_EXPECT(kly_tile_room_add(b, kly_cell_box(0, 0, 0, 5, 3, 5), NULL));  /* three storeys */
    KLY_EXPECT(kly_tile_room_add(b, kly_cell_box(4, 0, 0, 9, 1, 5), NULL));  /* one */
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    uint32_t nfail = 0;
    kly_tile_build_failures(b, &nfail);
    KLY_EXPECT_EQ_INT(nfail, 0);
    KLY_EXPECT_STR(tile_name(&ts, g, 2, 0, 2, 0), "floor_open");
    KLY_EXPECT_STR(tile_name(&ts, g, 2, 1, 2, 0), "air");
    KLY_EXPECT_STR(tile_name(&ts, g, 2, 2, 2, 0), "ceiling");
    KLY_EXPECT_STR(tile_name(&ts, g, 6, 0, 2, 0), "floor");
    static const char *const sfx[3] = { "_lower", "_middle", "_upper" };
    for (int32_t y = 0; y < 3; ++y) {
        const char *n0 = tile_name(&ts, g, 0, y, 2, 0), *c0 = tile_name(&ts, g, 0, y, 0, 0);
        KLY_EXPECT(is_wall_piece(n0) && strstr(n0, sfx[y]));
        KLY_EXPECT(strncmp(c0, "wall_corner", 11) == 0 && strstr(c0, sfx[y]));
    }
    /* the one-storey room's own walls are the plain pieces */
    const char *plain = tile_name(&ts, g, 6, 0, 4, 0);
    KLY_EXPECT(strcmp(plain, "wall") == 0 || strcmp(plain, "wall_window") == 0);
    /* the door between them is the lowest storey's */
    KlyIVec3List doors = { 0 };
    KLY_EXPECT_EQ_INT(kly_tile_room_doors(b, &doors), 1);
    if (doors.len == 1) {
        KlyIVec3 d = doors.data[0];
        KLY_EXPECT_STR(tile_name(&ts, g, d.x, d.y, d.z, KLY_TILE_LAYER_STRUCTURE), "wall_door_lower");
        KLY_EXPECT_STR(tile_name(&ts, g, d.x, d.y, d.z, KLY_TILE_LAYER_OPENING), "door_lower");
    }
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, kly_cell_box(-2, -1, -2, 11, 4, 7), NULL), 0);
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

/* Intent layers key cells by full 32-bit coordinates: cells 2^21 apart used
 * to share a packed key (painting one painted the other), and builds far from
 * the origin now solve like near ones. */
KLY_TEST(build_intent_layers_cover_the_full_cell_range) {
    KlyTileset ts;
    load(&ts, shell_kit);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 3 });
    kly_tile_paint(b, kly_cell_box(0, 0, 0, 4, 1, 3), 1, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    uint64_t near = kly_tile_grid_count(g);
    KLY_EXPECT(near > 0);
    const int32_t alias = 1 << 21;
    KLY_EXPECT_EQ_INT(kly_tile_build_voxel(b, alias, 0, 0), 0);
    KLY_EXPECT_EQ_INT(kly_tile_build_voxel(b, 0, alias, 0), 0);
    KLY_EXPECT_EQ_INT(kly_tile_build_voxel(b, 0, 0, -alias * 8), 0);
    KlyTileIntent in = { kly_tileset_tag_bit(&ts, "outside"), 0, 0, KLY_INTENT_EXTERIOR };
    kly_tile_build_set_intent(b, alias + 40, 0, 0, &in, NULL);
    KLY_EXPECT(kly_tile_build_intent(b, 40, 0, 0).flags == 0);
    kly_tile_build_set_intent(b, alias + 40, 0, 0, NULL, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    /* The same footprint far out, past every 21-bit boundary. */
    const int32_t fx = 1500000000, fy = -1200000000, fz = -2000000000;
    kly_tile_paint(b, kly_cell_box(fx, fy, fz, fx + 4, fy + 1, fz + 3), 1, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT(kly_tile_grid_count(g) > near);
    check_corners(&ts, g, b, kly_cell_box(fx - 3, fy - 3, fz - 3, fx + 7, fy + 3, fz + 6));
    check_corners(&ts, g, b, kly_cell_box(-3, -3, -3, 7, 3, 6));
    KLY_EXPECT_EQ_INT(kly_tile_build_voxel(b, fx & (alias - 1), fy & (alias - 1), fz & (alias - 1)), 0);
    kly_tile_paint(b, kly_cell_box(fx, fy, fz, fx + 4, fy + 1, fz + 3), 0, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), near);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_paint_resolves_only_changed_cells) {
    KlyTileset ts;
    load(&ts, shell_kit);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 11 });
    kly_tile_paint(b, kly_cell_box(0, 0, 0, 16, 1, 16), 1, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT(kly_tile_dirty_empty(kly_tile_build_dirty(b)));
    KlyCellBox all = kly_cell_box(-2, -2, -2, 18, 2, 18);
    KlyTileGrid *before = kly_tile_grid_create();
    kly_tile_grid_copy_box(before, g, all);
    KlyTileChanges ch = { 0 };
    kly_tile_paint(b, kly_cell_box(8, 0, 8, 9, 1, 9), 0, &ch);
    KLY_EXPECT_EQ_INT(ch.voxels.len, 1);
    /* the voxel is a corner of tile cells 7..8 on each axis (y -1..0) */
    KlyCellBox r = kly_cell_box(7, -1, 7, 9, 1, 9);
    KlyCellBoxList regions = { 0 };
    kly_tile_dirty_regions(kly_tile_build_dirty(b), 0, &regions);
    KLY_REQUIRE(regions.len == 1);
    KLY_EXPECT(memcmp(&regions.data[0], &r, sizeof r) == 0);
    KLY_EXPECT(kly_tile_build_solve(b, &ch));
    KLY_EXPECT(ch.tiles.len > 0);
    kly_vec_foreach(KlyTileChange, c, &ch.tiles) KLY_EXPECT(kly_cell_box_contains(r, c->cell.x, c->cell.y, c->cell.z));
    KlyTileSolveStats st = kly_tile_build_stats(b);
    KLY_EXPECT_EQ_INT(st.regions, 1);
    KLY_EXPECT_EQ_U64(st.cells, 8 * KLY_TILE_LAYER_COUNT); /* no margin: the 8 cells, every layer */
    KLY_EXPECT_EQ_INT(diff_cells(before, g, all, r), 0);
    check_corners(&ts, g, b, all);
    kly_tile_grid_destroy(before);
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
        KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(g, 3, 1, 0, 0)), KLY_TILE_STATE_MANUAL);
        KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, kly_cell_box(-1, -1, -1, 10, 4, 8), NULL), 0);
    }
    KLY_EXPECT(kly_tile_unpin(b, 3, 1, 0, 0, NULL));
    KLY_EXPECT(!kly_tile_unpin(b, 3, 1, 0, 0, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(g, 3, 1, 0, 0)), KLY_TILE_STATE_AUTO);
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

/* ---- manual placement, overrides, stored solves ---- */

/* Pipes: every pattern of open faces has exactly one piece (valve doubles
 * the straight one), so any single cell can always be re-solved against
 * fixed neighbours. */
static void pipes_kit(KlyTileset *ts) {
    load(ts, "tileset \"pipes\" {\n"
             "    socket \"p\"\n    socket \"n\"\n    socket \"v\" vertical=#true\n"
             "    tile \"empty\" weight=6 { faces sides=\"n\" top=\"v\" bottom=\"v\"; }\n"
             "    tile \"line\" rotations=2 { faces px=\"p\" nx=\"p\" pz=\"n\" nz=\"n\" top=\"v\" bottom=\"v\"; }\n"
             "    tile \"valve\" weight=0 rotations=2 { faces px=\"p\" nx=\"p\" pz=\"n\" nz=\"n\" top=\"v\" bottom=\"v\"; }\n"
             "    tile \"bend\" rotations=4 { faces px=\"p\" nx=\"n\" pz=\"p\" nz=\"n\" top=\"v\" bottom=\"v\"; }\n"
             "    tile \"tee\" rotations=4 { faces px=\"p\" nx=\"p\" pz=\"p\" nz=\"n\" top=\"v\" bottom=\"v\"; }\n"
             "    tile \"end\" rotations=4 { faces px=\"p\" nx=\"n\" pz=\"n\" nz=\"n\" top=\"v\" bottom=\"v\"; }\n"
             "    tile \"cross\" { faces sides=\"p\" top=\"v\" bottom=\"v\"; }\n"
             "}\n");
}

#define PIPES_N 24

/* A solved PIPES_N x 1 x PIPES_N field of pipes. */
static KlyTileBuild *pipes_field(const KlyTileset *ts, KlyTileGrid *g, KlyJobSystem *js) {
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = ts, .grid = g, .seed = 404, .jobs = js });
    KlyTileIntent in = { 0, 0, 0, KLY_INTENT_PRESENT };
    for (int32_t z = 0; z < PIPES_N; ++z)
        for (int32_t x = 0; x < PIPES_N; ++x) kly_tile_build_set_intent(b, x, 0, z, &in, NULL);
    KLY_CHECK(kly_tile_build_solve(b, NULL));
    return b;
}

static const KlyCellBox pipes_box = { { -1, -1, -1 }, { PIPES_N + 1, 2, PIPES_N + 1 } };

/* Cells (any layer) whose entry differs between two grids. */
static uint32_t diff_cells(const KlyTileGrid *a, const KlyTileGrid *b, KlyCellBox box, KlyCellBox allowed) {
    uint32_t outside = 0;
    for (int32_t y = box.min[1]; y < box.max[1]; ++y)
        for (int32_t z = box.min[2]; z < box.max[2]; ++z)
            for (int32_t x = box.min[0]; x < box.max[0]; ++x)
                for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l) {
                    if (kly_tile_cell_eq(kly_tile_grid_get(a, x, y, z, l), kly_tile_grid_get(b, x, y, z, l))) continue;
                    if (!kly_cell_box_contains(allowed, x, y, z)) outside++;
                }
    return outside;
}

static uint16_t tile_id(const KlyTileset *ts, const char *name) {
    int32_t t = kly_tileset_find_tile(ts, name);
    KLY_CHECK(t >= 0);
    return (uint16_t)t;
}

KLY_TEST(build_manual_mode_never_solves) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 1 });
    kly_tile_build_set_mode(b, KLY_TILE_MODE_MANUAL);
    KLY_EXPECT_EQ_INT(kly_tile_build_mode(b), KLY_TILE_MODE_MANUAL);
    uint64_t calls = kly_wfc_solve_count();
    KlyTileChanges ch = { 0 };
    /* a wall run with a door, placed by hand, rules or not */
    KLY_EXPECT(kly_tile_place_named(b, 0, 0, 0, 0, "wall_corner", 0, false, &ch));
    KLY_EXPECT(kly_tile_place_named(b, 1, 0, 0, 0, "wall", 0, false, &ch));
    KLY_EXPECT(kly_tile_place_named(b, 2, 0, 0, 0, "wall_door", 0, false, &ch));
    KLY_EXPECT(kly_tile_place_named(b, 2, 0, 0, 1, "door", 0, false, &ch));
    KLY_EXPECT(kly_tile_place_named(b, 3, 0, 0, 0, "floor", 0, false, &ch)); /* breaks the wall's W socket */
    KLY_EXPECT(!kly_tile_place_named(b, 4, 0, 0, 0, "door", 0, false, &ch)); /* wrong layer */
    KLY_EXPECT(!kly_tile_place_named(b, 4, 0, 0, 0, "wall", 2, false, &ch)); /* not a variant: 2 rotations */
    KLY_EXPECT(!kly_tile_place_named(b, 4, 0, 0, 0, "nope", 0, false, &ch));
    KLY_EXPECT_EQ_INT(ch.tiles.len, 5);
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 5);
    /* eyedropper */
    KlyTileCell v;
    KlyTileState st;
    KLY_EXPECT(kly_tile_eyedrop(b, 2, 0, 0, 1, &v, &st));
    KLY_EXPECT(v.tile == tile_id(&ts, "door") && v.xform == 0 && st == KLY_TILE_STATE_MANUAL);
    KLY_EXPECT(!kly_tile_eyedrop(b, 9, 0, 0, 0, &v, &st));
    /* intent edits queue, but manual mode never solves */
    kly_tile_room_add(b, kly_cell_box(10, 0, 0, 15, 2, 5), NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_U64(kly_tile_build_solve_async(b), 0);
    KLY_EXPECT(kly_tile_remove(b, 3, 0, 0, 0, &ch));
    KLY_EXPECT(!kly_tile_remove(b, 3, 0, 0, 0, &ch));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls);
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 4);
    /* the hand-placed run stays exactly as placed when auto mode solves the room */
    uint64_t run = kly_tile_grid_hash(g, kly_cell_box(-1, -1, -1, 5, 2, 2));
    kly_tile_build_set_mode(b, KLY_TILE_MODE_AUTO);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT(kly_wfc_solve_count() > calls);
    KLY_EXPECT_STR(tile_name(&ts, g, 10, 0, 0, 0), "wall_corner");
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, kly_cell_box(-1, -1, -1, 5, 2, 2)), run);
    kly_tile_changes_free(&ch);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_override_resolves_only_incompatible_neighbours) {
    KlyTileset ts;
    pipes_kit(&ts);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = pipes_field(&ts, g, NULL);
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, pipes_box, NULL), 0);
    KlyTileGrid *before = kly_tile_grid_create();
    kly_tile_grid_copy_box(before, g, pipes_box);
    /* a cross in the middle: every neighbour that doesn't open towards it breaks */
    const int32_t cx = 12, cz = 12;
    uint32_t broken = 0;
    uint16_t cross = tile_id(&ts, "cross");
    static const int32_t d4[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    kly_tile_grid_set(before, cx, 0, cz, 0, kly_tile_cell(cross, 0));
    for (int k = 0; k < 4; ++k)
        broken += !kly_tile_grid_check_cell(before, &ts, cx + d4[k][0], 0, cz + d4[k][1], 0, KLY_RULES_ALL, 0, NULL);
    kly_tile_grid_copy_box(before, g, pipes_box);
    KLY_REQUIRE(broken > 0); /* seed 404 leaves some neighbour closed */
    KlyTileChanges ch = { 0 };
    uint64_t calls = kly_wfc_solve_count();
    KLY_EXPECT(kly_tile_place(b, cx, 0, cz, 0, kly_tile_cell(cross, 0), &ch));
    KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls); /* placing never solves */
    KLY_EXPECT(kly_tile_build_solve(b, &ch));
    KlyTileSolveStats st = kly_tile_build_stats(b);
    KLY_EXPECT_EQ_U64(st.cells, broken);  /* exactly the broken neighbours */
    KLY_EXPECT(st.regions >= 1 && st.regions <= broken); /* opposite neighbours are separate clusters */
    KLY_EXPECT_EQ_INT(st.spread, 0);
    KLY_EXPECT_EQ_INT(st.conflicts, 0);
    KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls + st.regions);
    KLY_EXPECT_EQ_INT(ch.tiles.len, 1 + broken);
    kly_vec_foreach(KlyTileChange, c, &ch.tiles) {
        int32_t d = abs(c->cell.x - cx) + abs(c->cell.z - cz);
        KLY_EXPECT(d <= 1);
    }
    /* every other cell is bit-identical; the override is manual and stays */
    KLY_EXPECT_EQ_INT(diff_cells(before, g, pipes_box, kly_cell_box(cx - 1, 0, cz - 1, cx + 2, 1, cz + 2)), 0);
    KlyCellBox far = kly_cell_box(0, 0, 16, PIPES_N, 1, PIPES_N);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, far), kly_tile_grid_hash(before, far));
    KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(g, cx, 0, cz, 0)), KLY_TILE_STATE_MANUAL);
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate_ex(g, &ts, pipes_box, KLY_RULES_ALL, 0, NULL), 0);
    for (int k = 0; k < 4; ++k)
        KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(g, cx + d4[k][0], 0, cz + d4[k][1], 0)),
                          KLY_TILE_STATE_AUTO);
    /* a compatible override (valve for a straight line) solves nothing */
    int32_t lx = -1, lz = -1;
    uint16_t line = tile_id(&ts, "line");
    for (int32_t z = 0; z < PIPES_N && lx < 0; ++z)
        for (int32_t x = 0; x < PIPES_N && lx < 0; ++x)
            if (kly_tile_grid_get(g, x, 0, z, 0).tile == line) { lx = x; lz = z; }
    KLY_REQUIRE(lx >= 0);
    kly_tile_grid_copy_box(before, g, pipes_box);
    calls = kly_wfc_solve_count();
    KlyTileCell valve = kly_tile_cell(tile_id(&ts, "valve"), kly_tile_grid_get(g, lx, 0, lz, 0).xform);
    KLY_EXPECT(kly_tile_place(b, lx, 0, lz, 0, valve, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls);
    st = kly_tile_build_stats(b);
    KLY_EXPECT(st.checked > 0 && st.cells == 0 && st.regions == 0);
    KLY_EXPECT_EQ_INT(diff_cells(before, g, pipes_box, kly_cell_box(lx, 0, lz, lx + 1, 1, lz + 1)), 0);
    /* overriding a tile with its own variant only locks it */
    KlyTileCell cur = kly_tile_cell_variant(kly_tile_grid_get(g, 3, 0, 3, 0));
    KLY_EXPECT(kly_tile_place(b, 3, 0, 3, 0, cur, NULL));
    KLY_EXPECT_EQ_INT(kly_tile_build_solve_async(b), 0);
    KLY_EXPECT(kly_tile_build_apply(b, NULL));
    KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls);
    kly_tile_changes_free(&ch);
    kly_tile_grid_destroy(before);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_override_reaches_other_layers) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    kly_tile_room_add(b, kly_cell_box(0, 0, 0, 5, 3, 5), NULL);
    kly_tile_room_add(b, kly_cell_box(4, 0, 0, 9, 3, 5), NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KlyCellBox all = kly_cell_box(-2, -1, -2, 11, 4, 7);
    KlyTileGrid *before = kly_tile_grid_create();
    kly_tile_grid_copy_box(before, g, all);
    KLY_REQUIRE(tile_at(g, 4, 0, 2, KLY_TILE_LAYER_OPENING) == tile_id(&ts, "door"));
    /* wall the doorway up: the door on the Opening layer loses its host */
    KlyTileChanges ch = { 0 };
    KLY_EXPECT(kly_tile_place_named(b, 4, 0, 2, 0, "wall", 1, false, &ch));
    KLY_EXPECT(kly_tile_build_solve(b, &ch));
    KLY_EXPECT_EQ_INT(tile_at(g, 4, 0, 2, KLY_TILE_LAYER_OPENING), -1);
    KLY_EXPECT_EQ_INT(ch.tiles.len, 2);
    KLY_EXPECT_EQ_INT(diff_cells(before, g, all, kly_cell_box(4, 0, 2, 5, 1, 3)), 0);
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate_ex(g, &ts, all, KLY_RULES_ALL, 0, NULL), 0);
    /* put the door hole back by hand: the empty Opening entry is solved again */
    KLY_EXPECT(kly_tile_place_named(b, 4, 0, 2, 0, "wall_door", 1, false, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_STR(tile_name(&ts, g, 4, 0, 2, KLY_TILE_LAYER_OPENING), "door");
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, 4, 0, 2, KLY_TILE_LAYER_OPENING).xform, 1);
    KLY_EXPECT_EQ_INT(diff_cells(before, g, all, kly_cell_box(4, 0, 2, 5, 1, 3)), 0);
    kly_tile_changes_free(&ch);
    kly_tile_grid_destroy(before);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_conflicting_override_is_kept_and_reported) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 9 });
    kly_tile_room_add(b, kly_cell_box(0, 0, 0, 7, 3, 7), NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KlyCellBox all = kly_cell_box(-2, -1, -2, 9, 4, 9);
    KlyTileGrid *before = kly_tile_grid_create();
    kly_tile_grid_copy_box(before, g, all);
    /* a wall in the middle of the floor: its W faces can't meet a floor, and
     * the floor intent allows nothing else */
    KlyTileChanges ch = { 0 };
    KLY_EXPECT(kly_tile_place_named(b, 3, 0, 3, 0, "wall", 0, false, &ch));
    KLY_EXPECT(kly_tile_build_solve(b, &ch)); /* no cell had to be solved, so none failed */
    KlyTileSolveStats st = kly_tile_build_stats(b);
    KLY_EXPECT_EQ_INT(st.failures, 0);   /* nothing had to be solved, so nothing failed */
    KLY_EXPECT(st.spread > 0);           /* the frontier grew before giving up */
    KLY_EXPECT_EQ_INT(ch.tiles.len, 1);  /* only the override itself changed */
    KLY_EXPECT_EQ_INT(diff_cells(before, g, all, kly_cell_box(3, 0, 3, 4, 1, 4)), 0);
    KLY_EXPECT_STR(tile_name(&ts, g, 3, 0, 3, 0), "wall");
    uint32_t n = 0;
    const KlyTileConflict *cf = kly_tile_build_conflicts(b, &n);
    KLY_EXPECT_EQ_INT(n, 3);
    uint32_t kept = 0, locked = 0;
    for (uint32_t i = 0; i < n; ++i) {
        KLY_EXPECT_EQ_INT(cf[i].cause, KLY_CAUSE_OVERRIDE);
        KLY_EXPECT_EQ_INT(cf[i].rule, KLY_RULE_SOCKET);
        if (cf[i].kind == KLY_CONFLICT_KEPT) {
            kept++;
            KLY_EXPECT(cf[i].cell.z == 3 && (cf[i].cell.x == 2 || cf[i].cell.x == 4));
            KLY_EXPECT(cf[i].other.x == 3 && cf[i].other.z == 3);
        } else if (cf[i].kind == KLY_CONFLICT_LOCKED) {
            locked++;
            KLY_EXPECT(cf[i].cell.x == 3 && cf[i].cell.z == 3);
        }
    }
    KLY_EXPECT(kept == 2 && locked == 1);
    /* the validator sees the same three, all caused by the override */
    KlyTileViolationList v = { 0 };
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate_ex(g, &ts, all, KLY_RULES_ALL, 0, &v), 3);
    kly_vec_foreach(KlyTileViolation, e, &v) KLY_EXPECT_EQ_INT(e->cause, KLY_CAUSE_OVERRIDE);
    kly_vec_free(&v);
    /* an unrelated solve keeps the override */
    kly_tile_build_set_intent(b, 20, 0, 0, &(KlyTileIntent){ kly_tileset_tag_bit(&ts, "outside"), 0, 0, 1 }, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_STR(tile_name(&ts, g, 3, 0, 3, 0), "wall");
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate_ex(g, &ts, all, KLY_RULES_ALL, 0, NULL), 3);
    /* undo removes the override and the conflict */
    kly_tile_changes_undo(b, &ch);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_INT(kly_tile_build_stats(b).conflicts, 0);
    KLY_EXPECT_EQ_INT(diff_cells(before, g, all, kly_cell_box(0, 0, 0, 0, 0, 0)), 0);
    kly_tile_changes_free(&ch);
    kly_tile_grid_destroy(before);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_failures_are_classified) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 3 });
    /* a solver failure: no doorway piece turns a corner */
    KlyTileIntent corner_door = { kly_tileset_tag_bit(&ts, "doorway"), 0, KLY_CONNECT_PX | KLY_CONNECT_PZ,
                                  KLY_INTENT_PRESENT | KLY_INTENT_HAS_CONNECTS };
    kly_tile_build_set_intent(b, 0, 0, 0, &corner_door, NULL);
    KLY_EXPECT(!kly_tile_build_solve(b, NULL));
    uint32_t n = 0;
    const KlyTileConflict *cf = kly_tile_build_conflicts(b, &n);
    KLY_REQUIRE(n == 1);
    KLY_EXPECT(cf[0].kind == KLY_CONFLICT_FAILED && cf[0].cause == KLY_CAUSE_SOLVER && cf[0].cell.x == 0);
    KLY_EXPECT_EQ_INT(tile_at(g, 0, 0, 0, 0), -1);
    /* a failure caused by an override: a floor asked for next to a hand-placed wall end */
    KLY_EXPECT(kly_tile_place_named(b, 10, 0, 0, 0, "wall", 0, false, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KlyTileIntent floor = { kly_tileset_tag_bit(&ts, "floor"), 0, 0, KLY_INTENT_PRESENT };
    kly_tile_build_set_intent(b, 11, 0, 0, &floor, NULL);
    KLY_EXPECT(!kly_tile_build_solve(b, NULL));
    cf = kly_tile_build_conflicts(b, &n);
    uint32_t failed = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (cf[i].kind != KLY_CONFLICT_FAILED) continue;
        failed++;
        KLY_EXPECT(cf[i].cell.x == 11 && cf[i].cause == KLY_CAUSE_OVERRIDE);
    }
    KLY_EXPECT_EQ_INT(failed, 1);
    KLY_EXPECT_STR(tile_name(&ts, g, 10, 0, 0, 0), "wall");
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* Saves the grid as a zone section (KDL text and binary), loads both into
 * fresh grids and checks a build over them runs the solver zero times. */
KLY_TEST(build_stored_solve_loads_without_solving) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    kly_tile_room_add(b, kly_cell_box(0, 0, 0, 5, 3, 5), NULL);
    kly_tile_room_add(b, kly_cell_box(4, 0, 0, 9, 3, 5), NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT(kly_tile_pin(b, 2, 1, 0, 0, NULL, NULL));
    KLY_EXPECT(kly_tile_place_named(b, 6, 1, 0, 0, "wall_window", 0, false, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    kly_tile_build_destroy(b);
    KlyCellBox all = kly_cell_box(-2, -1, -2, 11, 4, 7);
    uint64_t want = kly_tile_grid_hash(g, all); /* tiles and states */
    KlyTileSection sec = { all, NULL, NULL, 0 };
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_tile_section_write_kdl(g, &ts, &sec, &doc, NULL);
    KlyStrBuf text = { 0 };
    kly_kdl_write(&doc.root, &text);
    KlyBinWriter bw = { 0 };
    kly_tile_section_write_bin(g, &ts, &sec, &bw);
    uint64_t calls = kly_wfc_solve_count();
    for (int fmt = 0; fmt < 2; ++fmt) {
        KlyTileGrid *h = kly_tile_grid_create();
        KlyTilesetError err;
        if (fmt == 0) {
            KlyKdlDoc in;
            kly_kdl_init(&in);
            KLY_REQUIRE(kly_kdl_parse(&in, kly_sb_str(&text)));
            KLY_REQUIRE(kly_tile_section_read_kdl(h, &ts, kly_kdl_child(&in.root, "tiles"), &err));
            kly_kdl_free(&in);
        } else {
            KlyBinReader r = kly_bin_reader(bw.bytes.data, bw.bytes.len);
            KLY_REQUIRE(kly_tile_section_read_bin(h, &ts, &r, &err));
        }
        KLY_EXPECT_EQ_U64(kly_tile_grid_hash(h, all), want);
        KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(h, 2, 1, 0, 0)), KLY_TILE_STATE_PINNED);
        KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(h, 6, 1, 0, 0)), KLY_TILE_STATE_MANUAL);
        KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(h, 1, 1, 0, 0)), KLY_TILE_STATE_AUTO);
        /* editing tools over the loaded zone: solving with nothing queued is free */
        KlyTileBuild *lb = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = h, .seed = 2026 });
        KLY_EXPECT_EQ_INT(kly_tile_build_solve_async(lb), 0);
        KLY_EXPECT(kly_tile_build_apply(lb, NULL));
        KLY_EXPECT(kly_tile_build_solve(lb, NULL));
        KLY_EXPECT_EQ_U64(kly_tile_grid_hash(h, all), want);
        /* a compatible manual edit doesn't solve either */
        KLY_EXPECT(kly_tile_place_named(lb, 1, 1, 0, 0, "wall_window", 0, false, NULL));
        KLY_EXPECT(kly_tile_build_solve(lb, NULL));
        KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls);
        kly_tile_build_destroy(lb);
        kly_tile_grid_destroy(h);
    }
    kly_bin_free(&bw);
    kly_sb_free(&text);
    kly_kdl_free(&doc);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* A section that fails part-way leaves the build's grid and intent as they
 * were (the binary reader always did). */
KLY_TEST(build_section_read_kdl_is_atomic) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    KLY_EXPECT(kly_tile_place_named(b, 1, 0, 0, 0, "wall", 0, false, NULL));
    KlyCellBox all = kly_cell_box(-20, -20, -20, 20, 20, 20);
    uint64_t before = kly_tile_grid_hash(g, all);
    static const char *bad[] = {
        /* good rows, then a bad tile */
        "tiles {\n layer \"structure\" {\n  row x=5 y=0 z=0 \"wall\" \"wall\"\n }\n"
        " layer \"structure\" {\n  row x=0 y=0 z=0 \"nope\"\n }\n}\n",
        /* good tiles, then a bad intent block */
        "tiles {\n layer \"structure\" {\n  row x=7 y=0 z=0 \"wall\"\n }\n"
        " intent seed=1 {\n  wobble\n }\n}\n",
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad); ++i) {
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        KLY_REQUIRE(kly_kdl_parse(&doc, kly_str(bad[i])));
        KlyTilesetError err;
        KLY_EXPECT(!kly_tile_build_section_read_kdl(b, kly_kdl_child(&doc.root, "tiles"), &err));
        KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, all), before);
        KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 1);
        /* the plain grid reader too */
        KLY_EXPECT(!kly_tile_section_read_kdl(g, &ts, kly_kdl_child(&doc.root, "tiles"), &err) || i == 1);
        KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), i == 1 ? 2 : 1);
        if (i == 1) kly_tile_grid_set(g, 7, 0, 0, 0, KLY_TILE_CELL_NONE);
        kly_kdl_free(&doc);
    }
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, all), before);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_room_edit_resolves_only_changed_intent) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    kly_tile_room_add(b, kly_cell_box(0, 0, 0, 5, 3, 5), NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KlyCellBox all = kly_cell_box(-2, -1, -2, 11, 4, 7);
    uint64_t vol = kly_cell_box_volume(all);
    KlyTileIntent *was = KLY_NEW_ARRAY(KlyTileIntent, vol);
    for (int32_t y = all.min[1]; y < all.max[1]; ++y)
        for (int32_t z = all.min[2]; z < all.max[2]; ++z)
            for (int32_t x = all.min[0]; x < all.max[0]; ++x)
                was[kly_wfc_cell_index(all, x, y, z)] = kly_tile_build_intent(b, x, y, z);
    KlyTileChanges ch = { 0 };
    kly_tile_room_add(b, kly_cell_box(4, 0, 0, 9, 3, 5), &ch);
    KLY_EXPECT(kly_tile_build_solve(b, &ch));
    KLY_EXPECT(ch.tiles.len > 0);
    /* every changed tile sits in a cell whose intent changed */
    uint32_t stray = 0;
    kly_vec_foreach(KlyTileChange, c, &ch.tiles) {
        KlyTileIntent o = was[kly_wfc_cell_index(all, c->cell.x, c->cell.y, c->cell.z)];
        KlyTileIntent n = kly_tile_build_intent(b, c->cell.x, c->cell.y, c->cell.z);
        if (o.tags == n.tags && o.flags == n.flags && o.connects == n.connects && o.corners == n.corners) stray++;
    }
    KLY_EXPECT_EQ_INT(stray, 0);
    /* and the far wall of the first room was not re-solved */
    KLY_EXPECT_EQ_INT(kly_tile_build_stats(b).rounds, 1);
    KLY_EXPECT_STR(tile_name(&ts, g, 4, 0, 2, 0), "wall_door");
    KLY_EXPECT_STR(tile_name(&ts, g, 4, 0, 2, KLY_TILE_LAYER_OPENING), "door");
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate_ex(g, &ts, all, KLY_RULES_ALL, 0, NULL), 0);
    kly_free(was);
    kly_tile_changes_free(&ch);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(build_undo_redo_manual_changes) {
    KlyTileset ts;
    pipes_kit(&ts);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = pipes_field(&ts, g, NULL);
    uint64_t h0 = kly_tile_grid_hash(g, pipes_box);
    uint16_t cross = tile_id(&ts, "cross");
    KlyTileCell was = kly_tile_grid_get(g, 5, 0, 5, 0);
    /* step 1: an override and the repair it caused, in one change set */
    KlyTileChanges s1 = { 0 };
    KLY_EXPECT(kly_tile_place(b, 5, 0, 5, 0, kly_tile_cell(cross, 0), &s1));
    KLY_EXPECT(kly_tile_build_solve(b, &s1));
    uint64_t h1 = kly_tile_grid_hash(g, pipes_box);
    KLY_REQUIRE(h1 != h0);
    /* undo restores tiles and states; the neighbour check then finds nothing to do */
    uint64_t calls = kly_wfc_solve_count();
    kly_tile_changes_undo(b, &s1);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, pipes_box), h0);
    KlyTileCell v;
    KlyTileState st;
    KLY_EXPECT(kly_tile_eyedrop(b, 5, 0, 5, 0, &v, &st));
    KLY_EXPECT(kly_tile_cell_eq(v, kly_tile_cell_variant(was)) && st == KLY_TILE_STATE_AUTO);
    KLY_EXPECT(!kly_tile_dirty_empty(kly_tile_build_dirty(b)));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT(kly_tile_build_stats(b).checked > 0);
    KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, pipes_box), h0);
    kly_tile_changes_redo(b, &s1);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, pipes_box), h1);
    KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(g, 5, 0, 5, 0)), KLY_TILE_STATE_MANUAL);
    /* undo out of order: restoring a tile that no longer fits re-solves it */
    KlyTileChanges s2 = { 0 }, s3 = { 0 };
    KlyTileCell old6 = kly_tile_grid_get(g, 6, 0, 5, 0);
    KLY_EXPECT(kly_tile_place(b, 6, 0, 5, 0, kly_tile_cell(cross, 0), &s2)); /* fits: (5,0,5) is a cross */
    KLY_EXPECT(kly_tile_build_solve(b, &s3));                                  /* repairs recorded apart */
    KLY_EXPECT(kly_tile_place(b, 7, 0, 5, 0, kly_tile_cell(cross, 0), NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    kly_tile_changes_undo(b, &s2); /* (6,0,5) gets its old tile back, between two crosses */
    KLY_EXPECT(kly_tile_cell_eq(kly_tile_grid_get(g, 6, 0, 5, 0), old6));
    calls = kly_wfc_solve_count();
    bool broken6 = !kly_tile_grid_check_cell(g, &ts, 6, 0, 5, 0, KLY_RULES_ALL, 0, NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    if (broken6) KLY_EXPECT(kly_wfc_solve_count() > calls);
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate_ex(g, &ts, pipes_box, KLY_RULES_ALL, 0, NULL), 0);
    KlyTileCell now6 = kly_tile_grid_get(g, 6, 0, 5, 0);
    KLY_EXPECT_EQ_INT(kly_tile_cell_state(now6), KLY_TILE_STATE_AUTO);
    kly_tile_changes_free(&s1);
    kly_tile_changes_free(&s2);
    kly_tile_changes_free(&s3);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* An edit sequence mixing overrides, removals, intent edits and undo. */
static uint64_t override_sequence(const KlyTileset *ts, KlyJobSystem *js) {
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = pipes_field(ts, g, js);
    uint16_t cross = (uint16_t)kly_tileset_find_tile(ts, "cross");
    uint16_t empty = (uint16_t)kly_tileset_find_tile(ts, "empty");
    KlyTileChanges ch = { 0 };
    /* scattered overrides: several clusters solved in parallel */
    for (int32_t i = 0; i < 5; ++i) kly_tile_place(b, 2 + i * 5, 0, 3 + (i * 7) % 18, 0, kly_tile_cell(cross, 0), &ch);
    kly_tile_build_solve_async(b);
    kly_tile_place(b, 20, 0, 20, 0, kly_tile_cell(empty, 0), NULL); /* applies the pending solve first */
    kly_tile_remove(b, 1, 0, 1, 0, NULL);
    kly_tile_build_solve_async(b);
    kly_tile_build_apply(b, NULL);
    KlyTileIntent in = { 0, 0, 0, KLY_INTENT_PRESENT };
    for (int32_t x = 0; x < PIPES_N; ++x) kly_tile_build_set_intent(b, x, 0, PIPES_N, &in, NULL);
    kly_tile_reroll(b, kly_cell_box(8, 0, 8, 14, 1, 14), 7, NULL);
    kly_tile_build_solve_async(b);
    kly_tile_build_apply(b, NULL);
    kly_tile_changes_undo(b, &ch);
    kly_tile_build_solve(b, NULL);
    uint64_t h = kly_tile_grid_hash(g, kly_cell_box(-2, -2, -2, PIPES_N + 2, 2, PIPES_N + 2));
    kly_tile_changes_free(&ch);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    return h;
}

KLY_TEST(build_propagation_deterministic_across_threads) {
    KlyTileset ts;
    pipes_kit(&ts);
    uint64_t sync = override_sequence(&ts, NULL);
    KLY_EXPECT_EQ_U64(override_sequence(&ts, NULL), sync);
    uint32_t workers[] = { 1, 3, 4 };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(workers); ++i) {
        KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = workers[i], .name = "tiles-prop" });
        for (int run = 0; run < 2; ++run) KLY_EXPECT_EQ_U64(override_sequence(&ts, js), sync);
        kly_jobs_destroy(js);
    }
    kly_tileset_free(&ts);
}

KLY_TEST(build_perf_single_override) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 99 });
    for (int32_t s = 0; s < 3; ++s)
        for (int32_t i = 0; i < 4; ++i)
            for (int32_t j = 0; j < 4; ++j)
                kly_tile_room_add(b, kly_cell_box(i * 8, s * 3, j * 8, i * 8 + 9, s * 3 + 3, j * 8 + 9), NULL);
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    KlyCellBox all = kly_cell_box(-2, -1, -2, 36, 10, 36);
    uint64_t full = kly_tile_build_stats(b).cells;
    /* a window into an outer wall (compatible), then a plain wall over a
     * door hole (its door goes): each touches a handful of entries */
    uint64_t t0 = kly_time_ns();
    KLY_EXPECT(kly_tile_place_named(b, 3, 4, 0, 0, "wall_window", 0, false, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    double ms1 = (double)(kly_time_ns() - t0) / 1e6;
    KlyTileSolveStats s1 = kly_tile_build_stats(b);
    KlyIVec3List doors = { 0 };
    kly_tile_room_doors(b, &doors);
    KLY_REQUIRE(doors.len > 0);
    KlyIVec3 d = doors.data[0];
    KlyTileCell hole = kly_tile_grid_get(g, d.x, d.y, d.z, 0);
    t0 = kly_time_ns();
    KLY_EXPECT(kly_tile_place_named(b, d.x, d.y, d.z, 0, "wall", hole.xform & KLY_XFORM_MASK, false, NULL));
    KLY_EXPECT(kly_tile_build_solve(b, NULL));
    double ms2 = (double)(kly_time_ns() - t0) / 1e6;
    KlyTileSolveStats s2 = kly_tile_build_stats(b);
    if (getenv("KLY_TEST_VERBOSE") || getenv("KLY_TEST_BENCH"))
        fprintf(stderr,
                "    override in %llu solved entries: compatible %.3f ms (%llu checked, %llu solved), "
                "door wall-up %.3f ms (%llu checked, %llu solved)\n",
                (unsigned long long)full, ms1, (unsigned long long)s1.checked, (unsigned long long)s1.cells, ms2,
                (unsigned long long)s2.checked, (unsigned long long)s2.cells);
    KLY_EXPECT_EQ_U64(s1.cells, 0);
    KLY_EXPECT_EQ_U64(s2.cells, 1);
    KLY_EXPECT(s2.checked <= 16);
    KLY_EXPECT_EQ_INT(tile_at(g, d.x, d.y, d.z, KLY_TILE_LAYER_OPENING), -1);
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate_ex(g, &ts, all, KLY_RULES_ALL, 0, NULL), 0);
    kly_vec_free(&doors);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* ---- intent in zone sections ---- */

/* A session: setup builds intent and solves (or leaves work pending), edit
 * is what the designer does next. resume_run plays setup, optionally saves
 * the section and loads it into a fresh grid and build (created with a
 * different seed: the section restores it), then plays edit. The grid must
 * come out bit-identical to the session that never saved. */
typedef struct Session {
    const KlyTileset *ts;
    uint64_t seed;
    KlyCellBox box;              /* section and hash box */
    void (*setup)(const KlyTileset *ts, KlyTileBuild *b);
    void (*edit)(const KlyTileset *ts, KlyTileBuild *b);
    KlyTileOwnerFn owner;        /* optional: save as two sections, owners 0 and 1 */
} Session;

enum { SAVE_NONE = -1, SAVE_KDL = 0, SAVE_BIN = 1 };

typedef struct Saved {
    KlyStrBuf text[2];
    KlyBinWriter bin[2];
} Saved;

static void saved_free(Saved *s) {
    for (int i = 0; i < 2; ++i) {
        kly_sb_free(&s->text[i]);
        kly_bin_free(&s->bin[i]);
    }
}

static void session_save(const Session *se, const KlyTileBuild *b, int fmt, Saved *out) {
    for (uint64_t key = 0; key < (se->owner ? 2u : 1u); ++key) {
        KlyTileSection sec = { se->box, se->owner, NULL, key };
        if (fmt == SAVE_KDL) {
            KlyKdlDoc doc;
            kly_kdl_init(&doc);
            kly_tile_build_section_write_kdl(b, &sec, &doc, NULL);
            kly_kdl_write(&doc.root, &out->text[key]);
            kly_kdl_free(&doc);
        } else {
            kly_tile_build_section_write_bin(b, &sec, &out->bin[key]);
        }
    }
}

static bool session_load(const Session *se, KlyTileBuild *b, int fmt, const Saved *in) {
    for (uint32_t key = 0; key < (se->owner ? 2u : 1u); ++key) {
        KlyTilesetError err;
        bool ok;
        if (fmt == SAVE_KDL) {
            KlyKdlDoc doc;
            kly_kdl_init(&doc);
            ok = kly_kdl_parse(&doc, kly_sb_str(&in->text[key])) &&
                 kly_tile_build_section_read_kdl(b, kly_kdl_child(&doc.root, "tiles"), &err);
            kly_kdl_free(&doc);
        } else {
            KlyBinReader r = kly_bin_reader(in->bin[key].bytes.data, in->bin[key].bytes.len);
            ok = kly_tile_build_section_read_bin(b, &r, &err);
        }
        if (!ok) return false;
    }
    return true;
}

static uint64_t resume_run(const Session *se, int fmt, uint32_t *next_room) {
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = se->ts, .grid = g, .seed = se->seed });
    se->setup(se->ts, b);
    if (fmt != SAVE_NONE) {
        Saved saved = { 0 };
        session_save(se, b, fmt, &saved);
        uint64_t stored = kly_tile_grid_hash(g, se->box);
        kly_tile_build_destroy(b);
        kly_tile_grid_destroy(g);
        g = kly_tile_grid_create();
        b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = se->ts, .grid = g, .seed = se->seed + 1000 });
        uint64_t calls = kly_wfc_solve_count();
        KLY_EXPECT(session_load(se, b, fmt, &saved));
        KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls); /* loading never solves */
        KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, se->box), stored);
        /* saving again right away gives the same bytes */
        Saved again = { 0 };
        session_save(se, b, fmt, &again);
        for (int k = 0; k < 2; ++k) {
            KLY_EXPECT_STR(kly_sb_cstr(&again.text[k]), kly_sb_cstr(&saved.text[k]));
            KLY_EXPECT(again.bin[k].bytes.len == saved.bin[k].bytes.len &&
                       (!saved.bin[k].bytes.len ||
                        memcmp(again.bin[k].bytes.data, saved.bin[k].bytes.data, saved.bin[k].bytes.len) == 0));
        }
        saved_free(&again);
        saved_free(&saved);
        if (kly_tile_dirty_empty(kly_tile_build_dirty(b))) {
            /* nothing was pending: a solve has nothing to do */
            KLY_EXPECT(kly_tile_build_solve(b, NULL));
            KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls);
            KLY_EXPECT_EQ_U64(kly_tile_grid_hash(g, se->box), stored);
        }
    }
    se->edit(se->ts, b);
    if (next_room) *next_room = kly_tile_room_add(b, kly_cell_box(40, 0, 40, 43, 1, 43), NULL);
    uint64_t h = kly_tile_grid_hash(g, se->box);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    return h;
}

/* Every save format gives the result of the session that never saved. */
static void check_resume(const Session *se) {
    uint32_t want_room = 0, room = 0;
    uint64_t want = resume_run(se, SAVE_NONE, &want_room);
    for (int fmt = SAVE_KDL; fmt <= SAVE_BIN; ++fmt) {
        KLY_EXPECT_EQ_U64(resume_run(se, fmt, &room), want);
        KLY_EXPECT_EQ_INT(room, want_room); /* room ids continue */
    }
}

static void rooms_setup(const KlyTileset *ts, KlyTileBuild *b) {

    kly_tile_room_add(b, kly_cell_box(0, 0, 0, 5, 3, 5), NULL);
    uint32_t gone = kly_tile_room_add(b, kly_cell_box(0, 0, 10, 5, 3, 15), NULL);
    kly_tile_room_add(b, kly_cell_box(4, 0, 0, 9, 3, 5), NULL);
    kly_tile_room_remove(b, gone, NULL); /* ids keep counting past it */
    kly_tile_build_set_intent(b, 14, 0, 2, &(KlyTileIntent){ kly_tileset_tag_bit(ts, "outside"), 0, 0, KLY_INTENT_EXTERIOR },
                              NULL);
    kly_tile_build_solve(b, NULL);
    KLY_CHECK(kly_tile_pin(b, 2, 1, 0, 0, NULL, NULL));
    KLY_CHECK(kly_tile_place_named(b, 6, 1, 0, 0, "wall_window", 0, false, NULL));
    kly_tile_build_solve(b, NULL);
}

static void edit_room_reroll(const KlyTileset *ts, KlyTileBuild *b) {
    kly_tile_reroll(b, kly_cell_box(0, 0, 0, 9, 3, 2), 7, NULL);
    kly_tile_build_solve(b, NULL);
}

static void edit_room_add(const KlyTileset *ts, KlyTileBuild *b) {
    kly_tile_room_add(b, kly_cell_box(8, 0, 0, 13, 3, 5), NULL);
    kly_tile_build_solve(b, NULL);
}

KLY_TEST(build_section_intent_rooms_resume) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    Session se = { &ts, 2026, kly_cell_box(-2, -1, -2, 50, 4, 50), rooms_setup, edit_room_reroll, NULL };
    check_resume(&se);
    se.edit = edit_room_add;
    check_resume(&se);
    kly_tileset_free(&ts);
}

/* A loaded section restores what the tools see: rooms, doors, intent. */
KLY_TEST(build_section_intent_restores_rooms_and_doors) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyCellBox all = kly_cell_box(-2, -1, -2, 20, 4, 20);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    rooms_setup(&ts, b);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_tile_build_section_write_kdl(b, &(KlyTileSection){ all, NULL, NULL, 0 }, &doc, NULL);
    KlyStrBuf text = { 0 };
    kly_kdl_write(&doc.root, &text);
    const char *s = kly_sb_cstr(&text);
    KLY_EXPECT(strstr(s, "intent seed=2026") != NULL);
    KLY_EXPECT(strstr(s, "next-room=4") != NULL);
    KLY_EXPECT(strstr(s, "room 1 0 0 0 5 3 5") != NULL && strstr(s, "room 3 4 0 0 9 3 5") != NULL);
    KLY_EXPECT(strstr(s, "room 2") == NULL);
    KLY_EXPECT(strstr(s, "tags=outside") != NULL || strstr(s, "tags=\"outside\"") != NULL);
    KlyTileGrid *h = kly_tile_grid_create();
    KlyTileBuild *lb = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = h, .seed = 1 });
    KlyTilesetError err;
    KLY_EXPECT(kly_tile_build_section_read_kdl(lb, kly_kdl_child(&doc.root, "tiles"), &err));
    KLY_EXPECT_EQ_INT(kly_tile_room_count(lb), 2);
    KlyIVec3List da = { 0 }, db = { 0 };
    KLY_EXPECT_EQ_INT(kly_tile_room_doors(lb, &db), kly_tile_room_doors(b, &da));
    KLY_EXPECT(da.len == db.len && (!da.len || memcmp(da.data, db.data, sizeof(KlyIVec3) * da.len) == 0));
    uint32_t differ = 0;
    for (int32_t y = all.min[1]; y < all.max[1]; ++y)
        for (int32_t z = all.min[2]; z < all.max[2]; ++z)
            for (int32_t x = all.min[0]; x < all.max[0]; ++x) {
                KlyTileIntent p = kly_tile_build_intent(b, x, y, z), q = kly_tile_build_intent(lb, x, y, z);
                if (p.tags != q.tags || p.flags != q.flags || p.corners != q.corners || p.connects != q.connects) differ++;
            }
    KLY_EXPECT_EQ_INT(differ, 0);
    /* the grid-only reader takes the same section and skips the intent */
    KlyTileGrid *plain = kly_tile_grid_create();
    KLY_EXPECT(kly_tile_section_read_kdl(plain, &ts, kly_kdl_child(&doc.root, "tiles"), &err));
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(plain, all), kly_tile_grid_hash(g, all));
    KlyBinWriter bw = { 0 };
    kly_tile_build_section_write_bin(b, &(KlyTileSection){ all, NULL, NULL, 0 }, &bw);
    KlyTileGrid *plain_bin = kly_tile_grid_create();
    KlyBinReader r = kly_bin_reader(bw.bytes.data, bw.bytes.len);
    KLY_EXPECT(kly_tile_section_read_bin(plain_bin, &ts, &r, &err));
    KLY_EXPECT_EQ_INT(kly_bin_remaining(&r), 0);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(plain_bin, all), kly_tile_grid_hash(g, all));
    /* a corrupt intent block fails and leaves the build untouched */
    KlyTileGrid *hc = kly_tile_grid_create();
    KlyTileBuild *cb = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = hc, .seed = 1 });
    bw.bytes.data[bw.bytes.len - 1] ^= 0x7f; /* the reroll count */
    r = kly_bin_reader(bw.bytes.data, bw.bytes.len);
    KLY_EXPECT(!kly_tile_build_section_read_bin(cb, &r, &err));
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(hc), 0);
    KLY_EXPECT_EQ_INT(kly_tile_room_count(cb), 0);
    kly_tile_build_destroy(cb);
    kly_tile_grid_destroy(hc);
    kly_bin_free(&bw);
    kly_vec_free(&da);
    kly_vec_free(&db);
    kly_tile_grid_destroy(plain);
    kly_tile_grid_destroy(plain_bin);
    kly_tile_build_destroy(lb);
    kly_tile_grid_destroy(h);
    kly_sb_free(&text);
    kly_kdl_free(&doc);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* Voxel rows run from their start x: a row ending past INT32_MAX (or
 * starting outside int32) is corrupt and must not wrap. */
KLY_TEST(build_section_intent_rows_outside_int32_are_rejected) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    static const char *bad[] = {
        "tiles {\n intent {\n  voxels {\n   row x=2147483647 y=0 z=0 \"1*2\"\n  }\n }\n}\n",
        "tiles {\n intent {\n  voxels {\n   row x=2147483646 y=0 z=0 1 0 1\n  }\n }\n}\n",
        "tiles {\n intent {\n  voxels {\n   row x=0 y=4294967296 z=0 1\n  }\n }\n}\n",
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad); ++i) {
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        KLY_REQUIRE(kly_kdl_parse(&doc, kly_str(bad[i])));
        KlyTileGrid *g = kly_tile_grid_create();
        KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 1 });
        KlyTilesetError err;
        KLY_EXPECT(!kly_tile_build_section_read_kdl(b, kly_kdl_child(&doc.root, "tiles"), &err));
        kly_tile_build_destroy(b);
        kly_tile_grid_destroy(g);
        kly_kdl_free(&doc);
    }
    /* the last cells of the range are fine */
    KlyKdlDoc ok;
    kly_kdl_init(&ok);
    KLY_REQUIRE(kly_kdl_parse(&ok, kly_str("tiles {\n intent {\n  voxels {\n   row x=2147483646 y=0 z=0 \"1*2\"\n  }\n }\n}\n")));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 1 });
    KlyTilesetError err;
    KLY_EXPECT(kly_tile_build_section_read_kdl(b, kly_kdl_child(&ok.root, "tiles"), &err));
    KLY_EXPECT_EQ_INT(kly_tile_build_voxel(b, INT32_MAX, 0, 0), 1);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_kdl_free(&ok);
    kly_tileset_free(&ts);
}

/* Generation runs on job threads while generators come and go (module
 * reloads): a generator unregistered between lookup and use must make the
 * call fail cleanly, never hand it a freed entry. */
static bool gen_noop(const KlyZoneGenInput *in, KlyZoneSink *out, void *user) {
    KLY_UNUSED(in), KLY_UNUSED(out), KLY_UNUSED(user);
    return true;
}

typedef struct GenChurn {
    KlyZoneGenRegistry *r;
    _Atomic bool stop;
} GenChurn;

static void gen_churn(void *arg) {
    GenChurn *c = arg;
    while (!atomic_load(&c->stop)) {
        KlyZoneGenId id = kly_zone_generator_register(c->r, &(KlyZoneGenDesc){ .name = "churn", .world_key = "Main",
                                                                                .whole_world = true, .generate = gen_noop });
        kly_zone_generator_unregister(c->r, id);
    }
}

KLY_TEST(zonegen_unregister_during_generate_is_safe) {
    GenChurn c = { kly_zone_gen_registry_create(), false };
    KlyThread t;
    KLY_REQUIRE(kly_thread_start(&t, "churn", gen_churn, &c, KLY_THREAD_PRIORITY_NORMAL));
    KlyZoneGenRequest req = { .world_key = "Main", .world_seed = 1, .zone_key = 2, .cell = { 0, 0, 0 } };
    for (int i = 0; i < 200000; ++i) {
        KlyZoneSink sink;
        kly_zone_sink_init(&sink, NULL);
        KlyZoneGenId used = 0;
        bool ok = kly_zone_generate(c.r, &req, &sink, &used);
        KLY_EXPECT(!ok || used);
        kly_zone_sink_free(&sink);
    }
    atomic_store(&c.stop, true);
    kly_thread_join(&t);
    kly_zone_gen_registry_destroy(c.r);
}

/* A generator still running on a streaming thread when its module reloads
 * (the module unregisters it, then its code is unloaded): unregistering
 * waits for the call to return, so no thread is left in unloaded code. */
typedef struct GenSlow {
    _Atomic int entered, release, returned;
} GenSlow;

static bool gen_slow(const KlyZoneGenInput *in, KlyZoneSink *out, void *user) {
    KLY_UNUSED(in), KLY_UNUSED(out);
    GenSlow *g = user;
    atomic_store(&g->entered, 1);
    while (!atomic_load(&g->release)) kly_thread_sleep_ms(1);
    atomic_store(&g->returned, 1);
    return true;
}

typedef struct GenSlowRun {
    KlyZoneGenRegistry *r;
    bool ok;
} GenSlowRun;

static void gen_slow_thread(void *arg) {
    GenSlowRun *run = arg;
    KlyZoneGenRequest req = { .world_key = "Main", .world_seed = 1, .zone_key = 2, .cell = { 0, 0, 0 } };
    KlyZoneSink sink;
    kly_zone_sink_init(&sink, NULL);
    run->ok = kly_zone_generate(run->r, &req, &sink, NULL);
    kly_zone_sink_free(&sink);
}

typedef struct GenUnreg {
    KlyZoneGenRegistry *r;
    KlyZoneGenId id;
    _Atomic int done;
} GenUnreg;

static void gen_unreg_thread(void *arg) {
    GenUnreg *u = arg;
    kly_zone_generator_unregister(u->r, u->id);
    atomic_store(&u->done, 1);
}

KLY_TEST(zonegen_unregister_waits_for_a_running_generator) {
    GenSlow g = { 0 };
    KlyZoneGenRegistry *r = kly_zone_gen_registry_create();
    KlyZoneGenId id = kly_zone_generator_register(r, &(KlyZoneGenDesc){ .name = "slow", .world_key = "Main", .whole_world = true,
                                                                        .generate = gen_slow, .user = &g });
    KLY_REQUIRE(id);
    GenSlowRun run = { r, false };
    KlyThread gt, ut;
    KLY_REQUIRE(kly_thread_start(&gt, "gen", gen_slow_thread, &run, KLY_THREAD_PRIORITY_NORMAL));
    while (!atomic_load(&g.entered)) kly_thread_sleep_ms(1);
    KLY_EXPECT_EQ_INT(kly_zone_generator_running(r), 1);
    GenUnreg u = { r, id, 0 };
    KLY_REQUIRE(kly_thread_start(&ut, "unreg", gen_unreg_thread, &u, KLY_THREAD_PRIORITY_NORMAL));
    kly_thread_sleep_ms(50);
    /* still inside the generator: unregistering hasn't returned */
    KLY_EXPECT_EQ_INT(atomic_load(&u.done), 0);
    KLY_EXPECT(kly_zone_generator_find(r, "Main", 0, 0, 0) == id);
    atomic_store(&g.release, 1);
    kly_thread_join(&ut);
    KLY_EXPECT_EQ_INT(atomic_load(&g.returned), 1); /* returned before unregister did */
    kly_thread_join(&gt);
    KLY_EXPECT(run.ok);
    KLY_EXPECT_EQ_INT(kly_zone_generator_running(r), 0);
    KLY_EXPECT(kly_zone_generator_find(r, "Main", 0, 0, 0) == 0);
    char name[16];
    KLY_EXPECT(!kly_zone_generator_info(r, id, name, sizeof name, NULL));
    kly_zone_gen_registry_destroy(r);
}

static void paint_setup(const KlyTileset *ts, KlyTileBuild *b) {
    kly_tile_paint(b, kly_cell_box(0, 0, 0, 9, 1, 9), 1, NULL);
    kly_tile_paint(b, kly_cell_box(2, 0, 2, 5, 1, 4), 2, NULL);
    kly_tile_paint(b, kly_cell_box(6, 0, 6, 7, 1, 7), 0, NULL); /* a hole */
    kly_tile_paint(b, kly_cell_box(12, 0, 0, 14, 1, 2), 3, NULL);
    kly_tile_build_solve(b, NULL);
}

static void edit_paint_reroll(const KlyTileset *ts, KlyTileBuild *b) {
    kly_tile_reroll(b, kly_cell_box(0, 0, 0, 8, 1, 8), 5, NULL);
    kly_tile_build_solve(b, NULL);
}

static void edit_paint_more(const KlyTileset *ts, KlyTileBuild *b) {
    kly_tile_paint(b, kly_cell_box(8, 0, 0, 12, 1, 3), 1, NULL);
    kly_tile_paint(b, kly_cell_box(3, 0, 3, 4, 1, 4), 0, NULL);
    kly_tile_build_solve(b, NULL);
}

static uint64_t split_owner(void *user, int32_t x, int32_t y, int32_t z) {
    (void)user;
    (void)y;
    (void)z;
    return x < 5 ? 0 : 1;
}

KLY_TEST(build_section_intent_paint_resume) {
    KlyTileset ts;
    load(&ts, shell_kit);
    Session se = { &ts, 21, kly_cell_box(-2, -2, -2, 50, 2, 50), paint_setup, edit_paint_reroll, NULL };
    check_resume(&se);
    se.edit = edit_paint_more;
    check_resume(&se);
    /* split across two zone sections, both loaded */
    se.owner = split_owner;
    check_resume(&se);
    se.edit = edit_paint_reroll;
    check_resume(&se);
    kly_tileset_free(&ts);
}

static void line_setup(const KlyTileset *ts, KlyTileBuild *b) {
    const int32_t pts[3][2] = { { 0, 0 }, { 4, 0 }, { 8, 4 } };
    kly_tile_line(b, pts, 3, 0, NULL);
    kly_tile_build_solve(b, NULL);
}

static void edit_line_cross(const KlyTileset *ts, KlyTileBuild *b) {
    const int32_t pts[2][2] = { { 2, -3 }, { 2, 3 } };
    kly_tile_line(b, pts, 2, 0, NULL);
    kly_tile_build_solve(b, NULL);
    kly_tile_reroll(b, kly_cell_box(0, 0, -3, 9, 1, 5), 11, NULL);
    kly_tile_build_solve(b, NULL);
}

KLY_TEST(build_section_intent_line_resume) {
    KlyTileset ts;
    load_fence(&ts, true);
    Session se = { &ts, 5, kly_cell_box(-2, -1, -5, 50, 2, 50), line_setup, edit_line_cross, NULL };
    check_resume(&se);
    kly_tileset_free(&ts);
}

/* Saved in manual mode with edits and a reroll still queued: the loaded
 * build resumes them when auto mode solves. */
static void pending_setup(const KlyTileset *ts, KlyTileBuild *b) {
    paint_setup(ts, b);
    kly_tile_build_set_mode(b, KLY_TILE_MODE_MANUAL);
    kly_tile_paint(b, kly_cell_box(9, 0, 4, 11, 1, 8), 1, NULL);
    KLY_CHECK(kly_tile_place_named(b, 1, 0, 1, 0, "found_4", 0, false, NULL));
    kly_tile_reroll(b, kly_cell_box(0, 0, 0, 4, 1, 4), 9, NULL);
    kly_tile_build_solve(b, NULL); /* manual: nothing */
}

static void edit_go_auto(const KlyTileset *ts, KlyTileBuild *b) {
    KLY_EXPECT_EQ_INT(kly_tile_build_mode(b), KLY_TILE_MODE_MANUAL);
    KLY_EXPECT(!kly_tile_dirty_empty(kly_tile_build_dirty(b)));
    kly_tile_build_set_mode(b, KLY_TILE_MODE_AUTO);
    kly_tile_build_solve(b, NULL);
}

KLY_TEST(build_section_intent_pending_resume) {
    KlyTileset ts;
    load(&ts, shell_kit);
    Session se = { &ts, 21, kly_cell_box(-2, -2, -2, 50, 2, 50), pending_setup, edit_go_auto, NULL };
    check_resume(&se);
    kly_tileset_free(&ts);
}

/* Version 2 sidecars (no intent block) still read, with either reader. */
KLY_TEST(build_section_reads_v2_sidecar) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    rooms_setup(&ts, b);
    KlyCellBox all = kly_cell_box(-2, -1, -2, 20, 4, 20);
    KlyBinWriter bw = { 0 };
    kly_tile_section_write_bin(g, &ts, &(KlyTileSection){ all, NULL, NULL, 0 }, &bw);
    /* v3 = magic, varu 3, ..., varu 0 (empty intent block); v2 lacks the block */
    KLY_REQUIRE(bw.bytes.len > 6 && bw.bytes.data[4] == 3 && kly_vec_last(&bw.bytes) == 0);
    bw.bytes.data[4] = 2;
    bw.bytes.len--;
    for (int reader = 0; reader < 2; ++reader) {
        KlyTileGrid *h = kly_tile_grid_create();
        KlyTileBuild *lb = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = h, .seed = 77 });
        KlyBinReader r = kly_bin_reader(bw.bytes.data, bw.bytes.len);
        KlyTilesetError err;
        uint64_t calls = kly_wfc_solve_count();
        KLY_EXPECT(reader ? kly_tile_build_section_read_bin(lb, &r, &err) : kly_tile_section_read_bin(h, &ts, &r, &err));
        KLY_EXPECT_EQ_U64(kly_tile_grid_hash(h, all), kly_tile_grid_hash(g, all));
        KLY_EXPECT_EQ_INT(kly_tile_room_count(lb), 0);   /* no intent to restore */
        KLY_EXPECT(kly_tile_build_solve(lb, NULL));       /* and nothing queued */
        KLY_EXPECT_EQ_U64(kly_wfc_solve_count(), calls);
        kly_tile_build_destroy(lb);
        kly_tile_grid_destroy(h);
    }
    bw.bytes.data[4] = 4; /* future versions are rejected */
    KlyTileGrid *h = kly_tile_grid_create();
    KlyBinReader r = kly_bin_reader(bw.bytes.data, bw.bytes.len);
    KlyTilesetError err;
    KLY_EXPECT(!kly_tile_section_read_bin(h, &ts, &r, &err));
    kly_tile_grid_destroy(h);
    kly_bin_free(&bw);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}
