#include "kly_test.h"
#include "kly/tiles.h"
#include "kly/wfc.h"

#include <stdlib.h>

static bool parse(KlyTileset *ts, const char *text, KlyTilesetError *err) {
    return kly_tileset_parse(ts, kly_str(text), err);
}

/* ---- transforms ---- */

KLY_TEST(tiles_xform_group_laws) {
    for (uint8_t a = 0; a < 8; ++a) {
        KLY_EXPECT_EQ_INT(kly_xform_compose(a, kly_xform_inverse(a)), 0);
        KLY_EXPECT_EQ_INT(kly_xform_compose(kly_xform_inverse(a), a), 0);
        for (uint8_t b = 0; b < 8; ++b) {
            uint8_t ab = kly_xform_compose(a, b);
            for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f)
                KLY_EXPECT_EQ_INT(kly_xform_face(f, ab), kly_xform_face(kly_xform_face(f, b), a));
            for (uint32_t m = 0; m < 256; m += 7)
                KLY_EXPECT_EQ_INT(kly_xform_corners((uint8_t)m, ab),
                                  kly_xform_corners(kly_xform_corners((uint8_t)m, b), a));
        }
    }
}

KLY_TEST(tiles_xform_directions) {
    /* quarter turn by the right-hand rule around +Y: +X -> -Z -> -X -> +Z */
    KLY_EXPECT_EQ_INT(kly_xform_face(KLY_FACE_PX, 1), KLY_FACE_NZ);
    KLY_EXPECT_EQ_INT(kly_xform_face(KLY_FACE_NZ, 1), KLY_FACE_NX);
    KLY_EXPECT_EQ_INT(kly_xform_face(KLY_FACE_NX, 1), KLY_FACE_PZ);
    KLY_EXPECT_EQ_INT(kly_xform_face(KLY_FACE_PZ, 1), KLY_FACE_PX);
    KLY_EXPECT_EQ_INT(kly_xform_face(KLY_FACE_PY, 3), KLY_FACE_PY);
    /* mirror x -> -x */
    KLY_EXPECT_EQ_INT(kly_xform_face(KLY_FACE_PX, KLY_XFORM_MIRROR), KLY_FACE_NX);
    KLY_EXPECT_EQ_INT(kly_xform_face(KLY_FACE_PZ, KLY_XFORM_MIRROR), KLY_FACE_PZ);
    /* corners and connections follow the faces */
    static const uint8_t face_corners[KLY_TILE_FACE_COUNT] = { 0xaa, 0x55, 0xf0, 0x0f, 0xcc, 0x33 };
    static const uint8_t face_connect[KLY_TILE_FACE_COUNT] = { KLY_CONNECT_PX, KLY_CONNECT_NX, 0, 0, KLY_CONNECT_PZ,
                                                          KLY_CONNECT_NZ };
    for (uint8_t x = 0; x < 8; ++x)
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
            KLY_EXPECT_EQ_INT(kly_xform_corners(face_corners[f], x), face_corners[kly_xform_face(f, x)]);
            KLY_EXPECT_EQ_INT(kly_xform_connects(face_connect[f], x), face_connect[kly_xform_face(f, x)]);
        }
    KLY_EXPECT_EQ_INT(kly_xform_connects(KLY_CONNECT_PX_PZ, 1), KLY_CONNECT_PX_NZ);
    KLY_EXPECT_EQ_INT(kly_xform_connects(KLY_CONNECT_PX_PZ, KLY_XFORM_MIRROR), KLY_CONNECT_NX_PZ);
    KLY_EXPECT_EQ_INT(kly_connect_index(1, 1), 7);
    KLY_EXPECT_EQ_INT(kly_connect_index(0, -1), 2);
    KLY_EXPECT_EQ_INT(kly_connect_index(0, 0), -1);
}

/* ---- socket semantics ---- */

static const char *socket_kit =
    "tileset \"sockets\" {\n"
    "    socket \"s\"\n"
    "    socket \"edge\" symmetry=\"asymmetric\"\n"
    "    socket \"plug\" self=#false\n"
    "    socket \"hole\" self=#false\n"
    "    socket \"wild\" any=#true\n"
    "    socket \"v\" vertical=#true\n"
    "    socket \"beam\" vertical=#true symmetry=\"axis\"\n"
    "    socket \"arrow\" vertical=#true symmetry=\"none\"\n"
    "    compat \"plug\" \"hole\"\n"
    "    tile \"wall\" rotations=4 { faces px=\"edge\" nx=\"edge'\" pz=\"s\" nz=\"s\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"bad\" rotations=4 mirror=#true { faces px=\"edge\" nx=\"edge\" pz=\"s\" nz=\"s\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"male\" { faces px=\"plug\" nx=\"hole\" pz=\"wild\" nz=\"s\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"beam\" rotations=4 mirror=#true { faces sides=\"s\" top=\"beam\" bottom=\"beam\"; }\n"
    "    tile \"arrow\" rotations=4 mirror=#true { faces sides=\"s\" top=\"arrow\" bottom=\"arrow\"; }\n"
    "}\n";

static uint32_t var(const KlyTileset *ts, const char *tile, uint8_t xf) {
    int32_t t = kly_tileset_find_tile(ts, tile);
    int32_t v = kly_tileset_find_variant(ts, kly_tile_cell((uint16_t)t, xf));
    KLY_CHECK(v >= 0);
    return (uint32_t)v;
}

KLY_TEST(tiles_socket_semantics) {
    KlyTileset ts;
    KlyTilesetError err;
    bool ok = parse(&ts, socket_kit, &err);
    if (!ok) fprintf(stderr, "line %u: %s\n", err.line, err.msg);
    KLY_REQUIRE(ok);
    uint32_t L = 0;
    /* A straight asymmetric wall continues with itself in the same orientation... */
    KLY_EXPECT(kly_tileset_compatible(&ts, L, var(&ts, "wall", 0), KLY_FACE_PX, var(&ts, "wall", 0)));
    /* ...and not after a half turn (the profile would be flipped against itself) */
    KLY_EXPECT(!kly_tileset_compatible(&ts, L, var(&ts, "wall", 0), KLY_FACE_PX, var(&ts, "wall", 2)));
    /* quarter turn along Z behaves the same way */
    KLY_EXPECT(kly_tileset_compatible(&ts, L, var(&ts, "wall", 1), KLY_FACE_NZ, var(&ts, "wall", 1)));
    /* a tile with the same unprimed profile on both sides cannot repeat... */
    KLY_EXPECT(!kly_tileset_compatible(&ts, L, var(&ts, "bad", 0), KLY_FACE_PX, var(&ts, "bad", 0)));
    KLY_EXPECT(!kly_tileset_compatible(&ts, L, var(&ts, "bad", 0), KLY_FACE_PX, var(&ts, "bad", 2)));
    /* ...but meets its mirror image */
    KLY_EXPECT(kly_tileset_compatible(&ts, L, var(&ts, "bad", 0), KLY_FACE_PX, var(&ts, "bad", KLY_XFORM_MIRROR)));
    /* asymmetric against symmetric: no compat entry, never */
    KLY_EXPECT(!kly_tileset_compatible(&ts, L, var(&ts, "wall", 0), KLY_FACE_PX, var(&ts, "wall", 1)));
    /* self=#false sockets only meet their partner */
    uint32_t m = var(&ts, "male", 0);
    KLY_EXPECT(kly_tileset_compatible(&ts, L, m, KLY_FACE_PX, m)); /* plug meets hole */
    KLY_EXPECT(kly_tileset_compatible(&ts, L, m, KLY_FACE_PZ, var(&ts, "wall", 0))); /* wild meets anything */
    KLY_EXPECT(!kly_tileset_compatible(&ts, L, m, KLY_FACE_NZ, var(&ts, "wall", 1))); /* s vs edge */
    /* vertical axis beam: half turns and mirrors don't matter, quarter turns do */
    uint32_t b0 = var(&ts, "beam", 0);
    KLY_EXPECT(kly_tileset_compatible(&ts, L, b0, KLY_FACE_PY, var(&ts, "beam", 2)));
    KLY_EXPECT(kly_tileset_compatible(&ts, L, b0, KLY_FACE_PY, var(&ts, "beam", KLY_XFORM_MIRROR)));
    KLY_EXPECT(!kly_tileset_compatible(&ts, L, b0, KLY_FACE_PY, var(&ts, "beam", 1)));
    KLY_EXPECT(kly_tileset_compatible(&ts, L, var(&ts, "beam", 1), KLY_FACE_NY, var(&ts, "beam", 3)));
    /* fully oriented: only the identical orientation */
    uint32_t a0 = var(&ts, "arrow", 0);
    for (uint8_t x = 0; x < 8; ++x)
        KLY_EXPECT_EQ_INT(kly_tileset_compatible(&ts, L, a0, KLY_FACE_PY, var(&ts, "arrow", x)), x == 0);
    /* compatibility is symmetric across opposite faces */
    uint32_t n = kly_tileset_variant_count(&ts, L);
    for (uint32_t a = 0; a < n; ++a)
        for (uint32_t b = 0; b < n; ++b)
            for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f)
                KLY_EXPECT_EQ_INT(kly_tileset_compatible(&ts, L, a, f, b),
                                  kly_tileset_compatible(&ts, L, b, kly_face_opposite(f), a));
    kly_tileset_free(&ts);
}

KLY_TEST(tiles_vertical_orientation_suffix) {
    const char *src = "tileset \"v\" {\n"
                      "    socket \"s\"\n"
                      "    socket \"arrow\" vertical=#true symmetry=\"none\"\n"
                      "    tile \"lower\" { faces sides=\"s\" top=\"arrow@1\" bottom=\"arrow\"; }\n"
                      "    tile \"upper\" rotations=4 { faces sides=\"s\" top=\"arrow\" bottom=\"arrow\"; }\n"
                      "}\n";
    KlyTileset ts;
    KlyTilesetError err;
    KLY_REQUIRE(parse(&ts, src, &err));
    uint32_t lo = var(&ts, "lower", 0);
    for (uint8_t r = 0; r < 4; ++r)
        KLY_EXPECT_EQ_INT(kly_tileset_compatible(&ts, 0, lo, KLY_FACE_PY, var(&ts, "upper", r)), r == 1);
    KlyStrBuf sb = { 0 };
    kly_tileset_write(&ts, &sb);
    KLY_EXPECT(strstr(kly_sb_cstr(&sb), "py=\"arrow@1\"") != NULL);
    kly_sb_free(&sb);
    kly_tileset_free(&ts);
}

/* ---- .ktiles ---- */

KLY_TEST(tiles_ktiles_round_trip) {
    KlyTileset a, b;
    KLY_REQUIRE(kly_tileset_load_example(&a));
    KlyStrBuf s1 = { 0 }, s2 = { 0 };
    kly_tileset_write(&a, &s1);
    KlyTilesetError err;
    bool ok = kly_tileset_parse(&b, kly_sb_str(&s1), &err);
    if (!ok) fprintf(stderr, "line %u: %s\n%s", err.line, err.msg, kly_sb_cstr(&s1));
    KLY_REQUIRE(ok);
    kly_tileset_write(&b, &s2);
    KLY_EXPECT_STR(kly_sb_cstr(&s1), kly_sb_cstr(&s2));
    KLY_EXPECT_EQ_U64(kly_tileset_hash(&a), kly_tileset_hash(&b));
    KLY_EXPECT_EQ_INT(b.tiles.len, a.tiles.len);
    KLY_EXPECT_EQ_INT(kly_tileset_variant_count(&b, 0), kly_tileset_variant_count(&a, 0));
    KLY_EXPECT_EQ_INT(kly_tileset_variant_count(&a, KLY_TILE_LAYER_OPENING), 2);
    /* code-built copy writes the same text */
    KlyTileset c;
    kly_tileset_copy(&c, &a);
    KLY_REQUIRE(kly_tileset_compile(&c, &err));
    KlyStrBuf s3 = { 0 };
    kly_tileset_write(&c, &s3);
    KLY_EXPECT_STR(kly_sb_cstr(&s1), kly_sb_cstr(&s3));
    /* file round trip */
    KlyStrBuf path = { 0 };
    kly_sb_appendf(&path, "%s/interior.ktiles", kly_test_tmpdir());
    KLY_REQUIRE(kly_tileset_save(&a, kly_sb_cstr(&path)));
    KlyTileset d;
    KLY_REQUIRE(kly_tileset_load(&d, kly_sb_cstr(&path), &err));
    KLY_EXPECT_EQ_U64(kly_tileset_hash(&d), kly_tileset_hash(&a));
    kly_tileset_free(&d);
    kly_sb_free(&path);
    kly_sb_free(&s1);
    kly_sb_free(&s2);
    kly_sb_free(&s3);
    kly_tileset_free(&a);
    kly_tileset_free(&b);
    kly_tileset_free(&c);
}

KLY_TEST(tiles_ktiles_full_syntax_round_trip) {
    const char *src = "tileset \"full\" version=3 {\n"
                      "    grid 0.5 0.25 0.5\n"
                      "    socket \"s\"\n"
                      "    socket \"e\" symmetry=\"asymmetric\"\n"
                      "    socket \"v\" vertical=#true symmetry=\"rot2\"\n"
                      "    tile \"a\" mesh=\"a.glb\" weight=7 rotations=4 mirror=#true {\n"
                      "        faces px=\"e'\" nx=\"e\" pz=\"s\" nz=\"s\" top=\"v@1'\" bottom=\"v\"\n"
                      "        tags \"x\" \"y\"\n"
                      "        corners \"1100/0011\"\n"
                      "        connects \"px\" \"nxpz\"\n"
                      "        grounded\n"
                      "        exterior-only\n"
                      "        height min=-1 max=4\n"
                      "        max-count 3\n"
                      "        needs \"b\" faces=\"px nz\"\n"
                      "    }\n"
                      "    tile \"b\" { faces sides=\"s\" top=\"v\" bottom=\"v\"; corners \"any\"; empty; }\n"
                      "    tile \"c\" layer=\"decor\" { faces sides=\"s\" top=\"v\" bottom=\"v\"\n"
                      "        not-on \"structure\" \"b\"\n"
                      "    }\n"
                      "}\n";
    KlyTileset a, b;
    KlyTilesetError err;
    bool ok = parse(&a, src, &err);
    if (!ok) fprintf(stderr, "line %u: %s\n", err.line, err.msg);
    KLY_REQUIRE(ok);
    const KlyTileDef *t = &a.tiles.data[0];
    KLY_EXPECT_EQ_INT(t->weight, 7);
    KLY_EXPECT_EQ_INT(t->corners, 0xc3);
    KLY_EXPECT_EQ_INT(t->connects, KLY_CONNECT_PX | KLY_CONNECT_NX_PZ);
    KLY_EXPECT_EQ_INT(t->needs_faces, (1 << KLY_FACE_PX) | (1 << KLY_FACE_NZ));
    KLY_EXPECT_EQ_INT(t->faces[KLY_FACE_PY].orient, 1 | KLY_XFORM_MIRROR);
    KLY_EXPECT_EQ_INT(t->faces[KLY_FACE_PX].orient, 1);
    KLY_EXPECT_EQ_INT(a.tiles.data[2].host_layer, 0);
    KlyStrBuf s1 = { 0 }, s2 = { 0 };
    kly_tileset_write(&a, &s1);
    KLY_REQUIRE(kly_tileset_parse(&b, kly_sb_str(&s1), &err));
    kly_tileset_write(&b, &s2);
    KLY_EXPECT_STR(kly_sb_cstr(&s1), kly_sb_cstr(&s2));
    kly_sb_free(&s1);
    kly_sb_free(&s2);
    kly_tileset_free(&a);
    kly_tileset_free(&b);
}

typedef struct BadCase {
    const char *src;
    uint32_t line;
    const char *needle;
} BadCase;

KLY_TEST(tiles_ktiles_errors_have_lines) {
    static const BadCase cases[] = {
        { "tileset \"t\" {\n  socket \"s\"\n  tile \"a\" { faces sides=\"nope\" top=\"s\" bottom=\"s\"; }\n}\n", 3,
          "unknown socket" },
        { "tileset \"t\" {\n  socket \"s\" color=1\n}\n", 2, "unknown property" },
        { "tileset \"t\" {\n  socket \"s\"\n  socket \"v\" vertical=#true\n\n  tile \"a\" rotations=3 { faces sides=\"s\" top=\"v\" bottom=\"v\"; }\n}\n",
          5, "rotations" },
        { "tileset \"t\" {\n  socket \"s\"\n  tile \"a\" { faces sides=\"s\"; }\n}\n", 3, "no socket" },
        { "tileset \"t\" {\n  socket \"s\"\n  socket \"v\" vertical=#true\n  tile \"a\" { faces sides=\"v\" top=\"v\" bottom=\"v\"; }\n}\n",
          4, "vertical" },
        { "tileset \"t\" {\n  tile \"a\" { faces; }\n  tile \"a\" { faces; }\n}\n", 3, "duplicate" },
        { "tileset \"t\" {\n  socket \"s\"\n  socket \"v\" vertical=#true\n  tile \"a\" layer=\"opening\" {\n    faces sides=\"s\" top=\"v\" bottom=\"v\"\n    on \"structure\" \"zzz\"\n  }\n}\n",
          6, "unknown tile" },
        { "tileset \"t\" {\n  socket \"s\"\n  wobble 1\n}\n", 3, "unknown node" },
        { "tileset \"t\" {\n  socket \"s\"\n  socket \"v\" vertical=#true symmetry=\"asymmetric\"\n}\n", 3, "symmetry" },
        { "tileset \"t\" {\n  socket \"s\"\n  compat \"s\" \"q\"\n}\n", 3, "unknown socket" },
        { "tileset \"t\" {\n  grid 1 0 1\n}\n", 2, "grid" },
        { "tileset \"t\" {\n  socket \"s\" \n  tile \"a\" { faces sides=\"s\" top=\"s\" bottom=\"s\"; corners \"11/00\"; }\n}\n", 3,
          "corners" },
        { "tileset \"t\" {\n  socket \"a\n}\n", 4, "unterminated" },
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(cases); ++i) {
        KlyTileset ts;
        KlyTilesetError err = { { 0 }, 0 };
        bool ok = parse(&ts, cases[i].src, &err);
        KLY_EXPECT(!ok);
        if (err.line != cases[i].line || !strstr(err.msg, cases[i].needle))
            fprintf(stderr, "    case %zu: line %u: %s\n", i, err.line, err.msg);
        KLY_EXPECT_EQ_INT(err.line, cases[i].line);
        KLY_EXPECT(strstr(err.msg, cases[i].needle) != NULL);
        kly_tileset_free(&ts);
    }
}

KLY_TEST(tiles_variant_limit) {
    KlyTileset ts;
    kly_tileset_init(&ts, "big");
    int32_t s = kly_tileset_add_socket(&ts, "s", false, KLY_SOCKET_SYMMETRIC);
    int32_t v = kly_tileset_add_socket(&ts, "v", true, KLY_SOCKET_SYM_ALL);
    char name[32];
    for (int i = 0; i < 32; ++i) {
        snprintf(name, sizeof name, "t%d", i);
        KlyTileDef *t = kly_tileset_add_tile(&ts, name, 0);
        t->rotations = 4;
        t->mirror = true;
        for (int f = 0; f < KLY_TILE_FACE_COUNT; ++f) t->faces[f].socket = (uint16_t)(kly_face_is_vertical((uint32_t)f) ? v : s);
    }
    KlyTilesetError err;
    KLY_EXPECT(kly_tileset_compile(&ts, &err)); /* exactly 256 */
    KLY_EXPECT_EQ_INT(kly_tileset_variant_count(&ts, 0), 256);
    KlyTileDef *t = kly_tileset_add_tile(&ts, "one_more", 0);
    for (int f = 0; f < KLY_TILE_FACE_COUNT; ++f) t->faces[f].socket = (uint16_t)(kly_face_is_vertical((uint32_t)f) ? v : s);
    KLY_EXPECT(!kly_tileset_compile(&ts, &err));
    KLY_EXPECT(strstr(err.msg, "257") != NULL);
    /* another layer has its own budget */
    t->layer = KLY_TILE_LAYER_DECOR;
    KLY_EXPECT(kly_tileset_compile(&ts, &err));
    kly_tileset_free(&ts);
}

KLY_TEST(tiles_grid_unit_divides_cell) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts)); /* 2 x 3 x 2 m */
    KlyTilesetError err;
    double ok_cell[3] = { 128, 96, 128 }, bad_cell[3] = { 128, 64, 128 }, tiny[3] = { 1, 3, 2 };
    KLY_EXPECT(kly_tileset_check_grid(&ts, ok_cell, &err));
    KLY_EXPECT(!kly_tileset_check_grid(&ts, bad_cell, &err));
    KLY_EXPECT(strstr(err.msg, "on Y") != NULL);
    KLY_EXPECT(!kly_tileset_check_grid(&ts, tiny, &err));
    ts.grid[0] = 0.1; /* inexact binary fraction still divides 32 */
    double c32[3] = { 32, 96, 128 };
    KLY_EXPECT(kly_tileset_check_grid(&ts, c32, &err));
    kly_tileset_free(&ts);
}

/* ---- grid ---- */

KLY_TEST(tiles_grid_sparse_storage) {
    KlyTileGrid *g = kly_tile_grid_create();
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 0);
    KLY_EXPECT(!kly_tile_grid_bounds(g, NULL));
    KLY_EXPECT(kly_tile_grid_set(g, -1, -17, 5, 0, kly_tile_cell(3, 2)));
    KLY_EXPECT(!kly_tile_grid_set(g, -1, -17, 5, 0, kly_tile_cell(3, 2)));
    KLY_EXPECT(kly_tile_grid_set(g, 100000, 4, -300000, 2, kly_tile_cell(1, KLY_TILE_PINNED)));
    KLY_EXPECT(kly_tile_grid_set(g, -1, -17, 5, 1, kly_tile_cell(7, 0)));
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 3);
    KlyTileCell c = kly_tile_grid_get(g, -1, -17, 5, 0);
    KLY_EXPECT(c.tile == 3 && c.xform == 2);
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, 0, -17, 5, 0).tile, KLY_TILE_NONE);
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, 100000, 4, -300000, 2).xform, KLY_TILE_PINNED);
    KlyCellBox b;
    KLY_REQUIRE(kly_tile_grid_bounds(g, &b));
    KLY_EXPECT(b.min[0] == -1 && b.max[0] == 100001 && b.min[1] == -17 && b.min[2] == -300000 && b.max[2] == 6);
    uint64_t h1 = kly_tile_grid_hash(g, b);
    KLY_EXPECT(kly_tile_grid_set(g, -1, -17, 5, 0, KLY_TILE_CELL_NONE));
    KLY_EXPECT(kly_tile_grid_hash(g, b) != h1);
    KLY_EXPECT(kly_tile_grid_set(g, -1, -17, 5, 1, KLY_TILE_CELL_NONE));
    KLY_EXPECT(kly_tile_grid_set(g, 100000, 4, -300000, 2, KLY_TILE_CELL_NONE));
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 0);
    KLY_EXPECT(!kly_tile_grid_bounds(g, NULL));
    kly_tile_grid_destroy(g);
}

/* Tile coordinates reach +-2^30 (2^20 cells at up to 1024 tiles per cell);
 * chunks 2^25 tiles apart share a packed key but must not alias. */
KLY_TEST(tiles_grid_far_coordinates_do_not_alias) {
    KlyTileGrid *g = kly_tile_grid_create();
    const int32_t far = 1 << 25, edge = (1 << 30) + 1000;
    KLY_EXPECT(kly_tile_grid_set(g, 5, -3, 7, 0, kly_tile_cell(1, 0)));
    KLY_EXPECT(kly_tile_grid_set(g, 5 + far, -3, 7, 0, kly_tile_cell(2, 0)));
    KLY_EXPECT(kly_tile_grid_set(g, 5, -3 - far, 7 + far, 0, kly_tile_cell(3, 0)));
    KLY_EXPECT(kly_tile_grid_set(g, -edge, edge, -edge, 1, kly_tile_cell(4, 1)));
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 4);
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, 5, -3, 7, 0).tile, 1);
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, 5 + far, -3, 7, 0).tile, 2);
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, 5, -3 - far, 7 + far, 0).tile, 3);
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, -edge, edge, -edge, 1).tile, 4);
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, 5 - far, -3, 7, 0).tile, KLY_TILE_NONE);
    KlyCellBox b;
    KLY_REQUIRE(kly_tile_grid_bounds(g, &b));
    KLY_EXPECT(b.min[0] == -edge && b.max[0] == 6 + far && b.max[1] == edge + 1);
    uint32_t n = 0;
    KlyTileGrid *copy = kly_tile_grid_create();
    kly_tile_grid_copy_box(copy, g, kly_cell_box(5 + far, -3, 7, 6 + far, -2, 8));
    n = (uint32_t)kly_tile_grid_count(copy);
    KLY_EXPECT_EQ_INT(n, 1);
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(copy, 5 + far, -3, 7, 0).tile, 2);
    /* The same tile near and far hashes differently. */
    KlyTileGrid *near = kly_tile_grid_create(), *farg = kly_tile_grid_create();
    kly_tile_grid_set(near, 5, 0, 0, 0, kly_tile_cell(1, 0));
    kly_tile_grid_set(farg, 5 + (1 << 21), 0, 0, 0, kly_tile_cell(1, 0));
    KlyCellBox all = kly_cell_box(-edge, -edge, -edge, edge, edge, edge);
    KLY_EXPECT(kly_tile_grid_hash(near, all) != kly_tile_grid_hash(farg, all));
    /* Removing the head of a shared slot keeps the rest reachable. */
    KLY_EXPECT(kly_tile_grid_set(g, 5, -3, 7, 0, KLY_TILE_CELL_NONE));
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, 5 + far, -3, 7, 0).tile, 2);
    KLY_EXPECT(kly_tile_grid_set(g, 5 + far, -3, 7, 0, KLY_TILE_CELL_NONE));
    KLY_EXPECT_EQ_INT(kly_tile_grid_get(g, 5, -3 - far, 7 + far, 0).tile, 3);
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 2);
    kly_tile_grid_destroy(near);
    kly_tile_grid_destroy(farg);
    kly_tile_grid_destroy(copy);
    kly_tile_grid_destroy(g);
}

/* A grid unit so small that cell * tiles-per-cell would overflow int32 is a
 * clear error, both in the .ktiles file and against a world's cell size. */
KLY_TEST(tiles_per_cell_overflow_is_rejected) {
    KlyTileset ts;
    KlyTilesetError err = { { 0 }, 0 };
    KLY_EXPECT(!parse(&ts, "tileset \"t\" {\n  socket \"s\"\n  grid 1 0.00001 1\n}\n", &err));
    KLY_EXPECT_EQ_INT(err.line, 3);
    KLY_EXPECT(strstr(err.msg, "too small") != NULL);
    kly_tileset_free(&ts);
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    ts.grid[0] = 1.0 / 512; /* fine for a 1 m cell, too fine for 128 m */
    double small[3] = { 2, 3, 2 }, big[3] = { 128, 96, 128 };
    int32_t per[3];
    KLY_EXPECT(kly_tileset_tiles_per_cell(&ts, small, per, &err));
    KLY_EXPECT(per[0] == 1024 && per[1] == 1 && per[2] == 1);
    KLY_EXPECT(!kly_tileset_tiles_per_cell(&ts, big, per, &err));
    KLY_EXPECT(strstr(err.msg, "tiles per") != NULL);
    KLY_EXPECT(strstr(err.msg, "1024") != NULL);
    ts.grid[0] = 2;
    KLY_EXPECT(kly_tileset_tiles_per_cell(&ts, big, per, &err));
    KLY_EXPECT(per[0] == 64 && per[1] == 32 && per[2] == 64);
    kly_tileset_free(&ts);
}

typedef struct VisitLog {
    int32_t last[4];
    uint32_t n;
    bool ordered;
} VisitLog;

static void visit_fn(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    VisitLog *log = user;
    int32_t cur[4] = { (int32_t)layer, y, z, x };
    if (log->n) {
        int cmp = 0;
        for (int i = 0; i < 4 && !cmp; ++i) cmp = cur[i] < log->last[i] ? -1 : cur[i] > log->last[i];
        if (cmp <= 0) log->ordered = false;
    }
    memcpy(log->last, cur, sizeof cur);
    log->n++;
    (void)c;
}

KLY_TEST(tiles_grid_visit_order_and_copy) {
    KlyTileGrid *g = kly_tile_grid_create();
    KlyRng r = kly_rng_seed(5, 1);
    for (int i = 0; i < 500; ++i)
        kly_tile_grid_set(g, kly_rng_range_i32(&r, -40, 40), kly_rng_range_i32(&r, -5, 5), kly_rng_range_i32(&r, -40, 40),
                          kly_rng_below(&r, 4), kly_tile_cell((uint16_t)kly_rng_below(&r, 9), 0));
    VisitLog log = { { 0 }, 0, true };
    KlyCellBox all = kly_cell_box(-100, -100, -100, 100, 100, 100);
    kly_tile_grid_visit(g, all, visit_fn, &log);
    KLY_EXPECT(log.ordered);
    KLY_EXPECT_EQ_U64(log.n, kly_tile_grid_count(g));
    KlyTileGrid *h = kly_tile_grid_create();
    KlyCellBox half = kly_cell_box(0, -100, -100, 100, 100, 100);
    kly_tile_grid_copy_box(h, g, half);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(h, all), kly_tile_grid_hash(g, half));
    kly_tile_grid_destroy(g);
    kly_tile_grid_destroy(h);
}

/* ---- validation and host rules ---- */

KLY_TEST(tiles_validate_cross_layer_door) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    uint16_t wall = (uint16_t)kly_tileset_find_tile(&ts, "wall");
    uint16_t hole = (uint16_t)kly_tileset_find_tile(&ts, "wall_door");
    uint16_t door = (uint16_t)kly_tileset_find_tile(&ts, "door");
    KlyTileGrid *g = kly_tile_grid_create();
    KlyCellBox box = kly_cell_box(0, 0, 0, 3, 1, 1);
    kly_tile_grid_set(g, 0, 0, 0, 0, kly_tile_cell(wall, 0));
    kly_tile_grid_set(g, 1, 0, 0, 0, kly_tile_cell(hole, 0));
    kly_tile_grid_set(g, 2, 0, 0, 0, kly_tile_cell(wall, 0));
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, box, NULL), 0);
    kly_tile_grid_set(g, 1, 0, 0, 1, kly_tile_cell(door, 0)); /* aligned */
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, box, NULL), 0);
    kly_tile_grid_set(g, 1, 0, 0, 1, kly_tile_cell(door, 1)); /* turned the wrong way */
    KlyIVec3List bad = { 0 };
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, box, &bad), 1);
    KLY_EXPECT(bad.len == 1 && bad.data[0].x == 1);
    kly_tile_grid_set(g, 1, 0, 0, 1, kly_tile_cell(door, 0));
    kly_tile_grid_set(g, 1, 0, 0, 0, kly_tile_cell(wall, 0)); /* door without a hole */
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, box, NULL), 1);
    kly_tile_grid_set(g, 1, 0, 0, 0, kly_tile_cell(wall, 1)); /* and a broken wall run */
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, box, NULL), 4);
    kly_vec_free(&bad);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* ---- sections ---- */

static uint64_t owner_by_x(void *user, int32_t x, int32_t y, int32_t z) {
    (void)user;
    (void)y;
    (void)z;
    return x < 4 ? 1 : 2;
}

static void fill_sample(KlyTileGrid *g, const KlyTileset *ts) {
    uint16_t wall = (uint16_t)kly_tileset_find_tile(ts, "wall");
    uint16_t floor = (uint16_t)kly_tileset_find_tile(ts, "floor");
    uint16_t door = (uint16_t)kly_tileset_find_tile(ts, "door");
    for (int32_t x = -2; x < 8; ++x) kly_tile_grid_set(g, x, 0, 0, 0, kly_tile_cell(wall, 0));
    kly_tile_grid_set(g, 3, 0, 0, 0, kly_tile_cell(wall, 1 | KLY_TILE_PINNED));
    for (int32_t x = 0; x < 6; x += 2) kly_tile_grid_set(g, x, 0, 1, 0, kly_tile_cell(floor, 0));
    kly_tile_grid_set(g, 9, 0, 1, 0, kly_tile_cell(floor, 0));
    kly_tile_grid_set(g, 1, 2, -3, 1, kly_tile_cell(door, 1));
}

KLY_TEST(tiles_section_kdl_round_trip) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    fill_sample(g, &ts);
    KlyCellBox box = kly_cell_box(-10, -10, -10, 10, 10, 10);
    KlyTileSection sec = { box, NULL, NULL, 0 };
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_tile_section_write_kdl(g, &ts, &sec, &doc, NULL);
    KlyStrBuf text = { 0 };
    kly_kdl_write(&doc.root, &text);
    kly_kdl_free(&doc);
    /* runs, gaps, pins and rotations in the expected spelling */
    KLY_EXPECT(strstr(kly_sb_cstr(&text), "row x=-2 y=0 z=0 \"wall*5\" \"wall@1!\" \"wall*4\"") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&text), "row x=0 y=0 z=1 \"floor\" \"-\" \"floor\" \"-\" \"floor\"") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&text), "layer \"opening\"") != NULL);
    /* parse back */
    KlyKdlDoc in;
    kly_kdl_init(&in);
    KLY_REQUIRE(kly_kdl_parse(&in, kly_sb_str(&text)));
    KlyTileGrid *h = kly_tile_grid_create();
    KlyTilesetError err;
    KLY_REQUIRE(kly_tile_section_read_kdl(h, &ts, kly_kdl_child(&in.root, "tiles"), &err));
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(h, box), kly_tile_grid_hash(g, box));
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(h), kly_tile_grid_count(g));
    /* writing again gives the same bytes */
    KlyKdlDoc doc2;
    kly_kdl_init(&doc2);
    kly_tile_section_write_kdl(h, &ts, &sec, &doc2, NULL);
    KlyStrBuf text2 = { 0 };
    kly_kdl_write(&doc2.root, &text2);
    KLY_EXPECT_STR(kly_sb_cstr(&text), kly_sb_cstr(&text2));
    kly_kdl_free(&doc2);
    kly_kdl_free(&in);
    /* ownership filter */
    KlyTileSection mine = { box, owner_by_x, NULL, 1 };
    KlyKdlDoc d3;
    kly_kdl_init(&d3);
    KlyKdlNode *node = kly_tile_section_write_kdl(g, &ts, &mine, &d3, NULL);
    KlyTileGrid *o = kly_tile_grid_create();
    KLY_REQUIRE(kly_tile_section_read_kdl(o, &ts, node, &err));
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(o, box), kly_tile_grid_hash(g, kly_cell_box(-10, -10, -10, 4, 10, 10)));
    kly_kdl_free(&d3);
    kly_tile_grid_destroy(o);
    kly_sb_free(&text);
    kly_sb_free(&text2);
    kly_tile_grid_destroy(g);
    kly_tile_grid_destroy(h);
    kly_tileset_free(&ts);
}

KLY_TEST(tiles_section_kdl_errors) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    static const char *bad[] = {
        "tiles {\n layer \"structure\" {\n  row x=0 y=0 z=0 \"nope\"\n }\n}\n",
        "tiles {\n layer \"structure\" {\n  row x=0 y=0 z=0 \"door\"\n }\n}\n",
        "tiles {\n layer \"structure\" {\n  row x=0 y=0 z=0 \"wall@7\"\n }\n}\n",
        "tiles {\n layer \"basement\" {\n  row x=0 y=0 z=0 \"wall\"\n }\n}\n",
    };
    static const uint32_t lines[] = { 3, 3, 3, 2 };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad); ++i) {
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        KLY_REQUIRE(kly_kdl_parse(&doc, kly_str(bad[i])));
        KlyTileGrid *g = kly_tile_grid_create();
        KlyTilesetError err;
        KLY_EXPECT(!kly_tile_section_read_kdl(g, &ts, kly_kdl_child(&doc.root, "tiles"), &err));
        KLY_EXPECT_EQ_INT(err.line, lines[i]);
        kly_tile_grid_destroy(g);
        kly_kdl_free(&doc);
    }
    kly_tileset_free(&ts);
}

KLY_TEST(tiles_section_binary_round_trip) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    fill_sample(g, &ts);
    KlyCellBox box = kly_cell_box(-10, -10, -10, 10, 10, 10);
    KlyTileSection sec = { box, NULL, NULL, 0 };
    KlyBinWriter w = { 0 };
    kly_tile_section_write_bin(g, &ts, &sec, &w);
    KlyTileGrid *h = kly_tile_grid_create();
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KlyTilesetError err;
    KLY_REQUIRE(kly_tile_section_read_bin(h, &ts, &r, &err));
    KLY_EXPECT_EQ_INT(kly_bin_remaining(&r), 0);
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(h, box), kly_tile_grid_hash(g, box));
    /* deterministic bytes */
    KlyBinWriter w2 = { 0 };
    kly_tile_section_write_bin(h, &ts, &sec, &w2);
    KLY_EXPECT(w2.bytes.len == w.bytes.len && memcmp(w.bytes.data, w2.bytes.data, w.bytes.len) == 0);
    /* every truncation fails cleanly */
    for (uint32_t n = 0; n < w.bytes.len; ++n) {
        KlyTileGrid *t = kly_tile_grid_create();
        KlyBinReader tr = kly_bin_reader(w.bytes.data, n);
        KLY_EXPECT(!kly_tile_section_read_bin(t, &ts, &tr, &err));
        kly_tile_grid_destroy(t);
    }
    kly_bin_free(&w);
    kly_bin_free(&w2);
    kly_tile_grid_destroy(g);
    kly_tile_grid_destroy(h);
    kly_tileset_free(&ts);
}

/* Rows are read cell by cell from their start x: a row that runs past the
 * int32 range (or starts outside it) is corrupt, not a reason to wrap. */
KLY_TEST(tiles_section_rows_outside_int32_are_rejected) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    static const char *bad[] = {
        "tiles {\n layer \"structure\" {\n  row x=2147483647 y=0 z=0 \"wall*2\"\n }\n}\n",
        "tiles {\n layer \"structure\" {\n  row x=2147483646 y=0 z=0 \"wall\" \"-*2\" \"wall\"\n }\n}\n",
        "tiles {\n layer \"structure\" {\n  row x=4294967296 y=0 z=0 \"wall\"\n }\n}\n",
        "tiles {\n layer \"structure\" {\n  row x=0 y=-2147483649 z=0 \"wall\"\n }\n}\n",
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad); ++i) {
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        KLY_REQUIRE(kly_kdl_parse(&doc, kly_str(bad[i])));
        KlyTileGrid *g = kly_tile_grid_create();
        KlyTilesetError err;
        KLY_EXPECT(!kly_tile_section_read_kdl(g, &ts, kly_kdl_child(&doc.root, "tiles"), &err));
        kly_tile_grid_destroy(g);
        kly_kdl_free(&doc);
    }
    /* The last cell of the range is fine. */
    KlyKdlDoc ok;
    kly_kdl_init(&ok);
    KLY_REQUIRE(kly_kdl_parse(&ok, kly_str("tiles {\n layer \"structure\" {\n  row x=2147483646 y=0 z=0 \"wall*2\"\n }\n}\n")));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTilesetError err;
    KLY_EXPECT(kly_tile_section_read_kdl(g, &ts, kly_kdl_child(&ok.root, "tiles"), &err));
    KLY_EXPECT_EQ_U64(kly_tile_grid_count(g), 2);
    kly_tile_grid_destroy(g);
    kly_kdl_free(&ok);
    /* binary: start x near the top of the range, a run that passes it */
    const int64_t starts[] = { INT32_MAX, (int64_t)INT32_MAX + 1, (int64_t)INT32_MIN - 1 };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(starts); ++i) {
        KlyBinWriter w = { 0 };
        kly_bin_u32(&w, 0x534c544bu);
        kly_bin_varu(&w, 3);
        kly_bin_varu(&w, 1);
        kly_bin_str(&w, "wall");
        kly_bin_varu(&w, 1);  /* rows */
        kly_bin_u8(&w, 0);    /* structure */
        kly_bin_vari(&w, starts[i]);
        kly_bin_vari(&w, 0);
        kly_bin_vari(&w, 0);
        kly_bin_varu(&w, 3);  /* len */
        for (int k = 0; k < 3; ++k) {
            kly_bin_varu(&w, 1);
            kly_bin_u8(&w, 0);
        }
        kly_bin_varu(&w, 0);  /* no intent */
        KlyTileGrid *t = kly_tile_grid_create();
        KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
        KLY_EXPECT(!kly_tile_section_read_bin(t, &ts, &r, &err));
        kly_tile_grid_destroy(t);
        kly_bin_free(&w);
    }
    kly_tileset_free(&ts);
}

/* ---- authoring states ---- */

KLY_TEST(tiles_cell_state_encoding) {
    KlyTileCell c = kly_tile_cell(5, kly_xform(3, true));
    KLY_EXPECT_EQ_INT(kly_tile_cell_state(c), KLY_TILE_STATE_AUTO);
    KLY_EXPECT(!kly_tile_cell_locked(c));
    KlyTileCell m = kly_tile_cell_with_state(c, KLY_TILE_STATE_MANUAL);
    KlyTileCell p = kly_tile_cell_with_state(m, KLY_TILE_STATE_PINNED);
    KLY_EXPECT_EQ_INT(m.xform, kly_xform(3, true) | KLY_TILE_MANUAL);
    KLY_EXPECT_EQ_INT(p.xform, kly_xform(3, true) | KLY_TILE_PINNED); /* the historical pinned bit */
    KLY_EXPECT_EQ_INT(kly_tile_cell_state(m), KLY_TILE_STATE_MANUAL);
    KLY_EXPECT_EQ_INT(kly_tile_cell_state(p), KLY_TILE_STATE_PINNED);
    KLY_EXPECT(kly_tile_cell_locked(m) && kly_tile_cell_locked(p));
    KLY_EXPECT(kly_tile_cell_eq(kly_tile_cell_variant(p), c));
    KLY_EXPECT(!kly_tile_cell_locked(kly_tile_cell(KLY_TILE_NONE, KLY_TILE_PINNED)));
    KLY_EXPECT_STR(kly_tile_state_name(KLY_TILE_STATE_MANUAL), "manual");
    /* the variant lookup ignores the state */
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    uint16_t wall = (uint16_t)kly_tileset_find_tile(&ts, "wall");
    int32_t v = kly_tileset_find_variant(&ts, kly_tile_cell(wall, 1));
    KLY_EXPECT(v >= 0);
    KLY_EXPECT_EQ_INT(kly_tileset_find_variant(&ts, kly_tile_cell(wall, 1 | KLY_TILE_MANUAL)), v);
    kly_tileset_free(&ts);
}

static void fill_states(KlyTileGrid *g, const KlyTileset *ts) {
    fill_sample(g, ts);
    uint16_t wall = (uint16_t)kly_tileset_find_tile(ts, "wall");
    uint16_t win = (uint16_t)kly_tileset_find_tile(ts, "wall_window");
    kly_tile_grid_set(g, 5, 0, 0, 0, kly_tile_cell(win, 1 | KLY_TILE_MANUAL));
    kly_tile_grid_set(g, 6, 0, 0, 0, kly_tile_cell(wall, KLY_TILE_MANUAL));
    kly_tile_grid_set(g, 7, 0, 0, 0, kly_tile_cell(wall, KLY_TILE_MANUAL));
}

KLY_TEST(tiles_section_states_round_trip) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    fill_states(g, &ts);
    KlyCellBox box = kly_cell_box(-10, -10, -10, 10, 10, 10);
    KlyTileSection sec = { box, NULL, NULL, 0 };
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_tile_section_write_kdl(g, &ts, &sec, &doc, NULL);
    KlyStrBuf text = { 0 };
    kly_kdl_write(&doc.root, &text);
    kly_kdl_free(&doc);
    KLY_EXPECT(strstr(kly_sb_cstr(&text), "\"wall@1!\" \"wall\" \"wall_window@1+\" \"wall+*2\"") != NULL);
    KlyKdlDoc in;
    kly_kdl_init(&in);
    KLY_REQUIRE(kly_kdl_parse(&in, kly_sb_str(&text)));
    KlyTileGrid *h = kly_tile_grid_create();
    KlyTilesetError err;
    KLY_REQUIRE(kly_tile_section_read_kdl(h, &ts, kly_kdl_child(&in.root, "tiles"), &err));
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(h, box), kly_tile_grid_hash(g, box));
    KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(h, 5, 0, 0, 0)), KLY_TILE_STATE_MANUAL);
    KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(h, 3, 0, 0, 0)), KLY_TILE_STATE_PINNED);
    KLY_EXPECT_EQ_INT(kly_tile_cell_state(kly_tile_grid_get(h, 4, 0, 0, 0)), KLY_TILE_STATE_AUTO);
    kly_kdl_free(&in);
    kly_sb_free(&text);
    /* binary: version 2 carries the states; version 3 (written now) adds an
     * intent block, empty for grid-only sections */
    KlyBinWriter w = { 0 };
    kly_tile_section_write_bin(g, &ts, &sec, &w);
    KLY_REQUIRE(w.bytes.len > 5);
    KLY_EXPECT_EQ_INT(w.bytes.data[4], 3);
    KLY_EXPECT_EQ_INT(kly_vec_last(&w.bytes), 0);
    KlyTileGrid *hb = kly_tile_grid_create();
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_REQUIRE(kly_tile_section_read_bin(hb, &ts, &r, &err));
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(hb, box), kly_tile_grid_hash(g, box));
    /* a version-1 file (no manual state, no intent block) still reads; a
     * manual tile in one is corrupt */
    w.bytes.data[4] = 1;
    w.bytes.len--;
    KlyTileGrid *v1 = kly_tile_grid_create();
    KlyBinReader r1 = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(!kly_tile_section_read_bin(v1, &ts, &r1, &err));
    kly_tile_grid_destroy(v1);
    kly_bin_free(&w);
    KlyTileGrid *old = kly_tile_grid_create();
    fill_sample(old, &ts); /* auto and pinned only */
    kly_tile_section_write_bin(old, &ts, &sec, &w);
    w.bytes.data[4] = 1;
    w.bytes.len--;
    v1 = kly_tile_grid_create();
    r1 = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(kly_tile_section_read_bin(v1, &ts, &r1, &err));
    KLY_EXPECT_EQ_U64(kly_tile_grid_hash(v1, box), kly_tile_grid_hash(old, box));
    kly_bin_free(&w);
    /* state 3 is rejected */
    KlyTileGrid *bad = kly_tile_grid_create();
    kly_tile_grid_set(bad, 0, 0, 0, 0, kly_tile_cell(0, KLY_TILE_STATE_BITS));
    kly_tile_section_write_bin(bad, &ts, &sec, &w);
    KlyTileGrid *t = kly_tile_grid_create();
    KlyBinReader rb = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(!kly_tile_section_read_bin(t, &ts, &rb, &err));
    kly_bin_free(&w);
    kly_tile_grid_destroy(t);
    kly_tile_grid_destroy(bad);
    kly_tile_grid_destroy(v1);
    kly_tile_grid_destroy(old);
    kly_tile_grid_destroy(hb);
    kly_tile_grid_destroy(h);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

KLY_TEST(tiles_validate_ex_rules_and_causes) {
    KlyTileset ts;
    KlyTilesetError err;
    KLY_REQUIRE(parse(&ts,
                      "tileset \"r\" {\n"
                      "    socket \"a\"\n    socket \"b\"\n    socket \"v\" vertical=#true\n"
                      "    tile \"ta\" { faces sides=\"a\" top=\"v\" bottom=\"v\"; }\n"
                      "    tile \"tb\" { faces sides=\"b\" top=\"v\" bottom=\"v\"; }\n"
                      "    tile \"lamp\" { faces sides=\"a\" top=\"v\" bottom=\"v\"; grounded; }\n"
                      "    tile \"post\" { faces sides=\"a\" top=\"v\" bottom=\"v\"; needs \"ta\" faces=\"horizontal\"; }\n"
                      "}\n",
                      &err));
    uint16_t ta = (uint16_t)kly_tileset_find_tile(&ts, "ta"), tb = (uint16_t)kly_tileset_find_tile(&ts, "tb");
    uint16_t lamp = (uint16_t)kly_tileset_find_tile(&ts, "lamp"), post = (uint16_t)kly_tileset_find_tile(&ts, "post");
    KlyTileGrid *g = kly_tile_grid_create();
    KlyCellBox all = kly_cell_box(-5, -5, -5, 20, 5, 5);
    /* auto next to auto: a solver inconsistency */
    kly_tile_grid_set(g, 0, 0, 0, 0, kly_tile_cell(ta, 0));
    kly_tile_grid_set(g, 1, 0, 0, 0, kly_tile_cell(tb, 0));
    /* manual next to auto: caused by the override */
    kly_tile_grid_set(g, 5, 0, 0, 0, kly_tile_cell(ta, 0));
    kly_tile_grid_set(g, 6, 0, 0, 0, kly_tile_cell(tb, KLY_TILE_MANUAL));
    KlyTileViolationList v = { 0 };
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate_ex(g, &ts, all, KLY_RULES_ALL, 0, &v), 4);
    KLY_REQUIRE(v.len == 4);
    KLY_EXPECT(v.data[0].cell.x == 0 && v.data[0].other.x == 1 && v.data[0].face == KLY_FACE_PX);
    KLY_EXPECT_EQ_INT(v.data[0].rule, KLY_RULE_SOCKET);
    KLY_EXPECT_EQ_INT(v.data[0].cause, KLY_CAUSE_SOLVER);
    KLY_EXPECT_EQ_INT(v.data[1].cause, KLY_CAUSE_SOLVER);
    KLY_EXPECT_EQ_INT(v.data[2].cause, KLY_CAUSE_OVERRIDE); /* the auto tile touching the override */
    KLY_EXPECT_EQ_INT(v.data[3].cause, KLY_CAUSE_OVERRIDE);
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate(g, &ts, all, NULL), 4);
    /* grounded and needs are only checked when asked for */
    kly_tile_grid_clear(g);
    kly_tile_grid_set(g, 10, 2, 0, 0, kly_tile_cell(lamp, 0));               /* floating */
    kly_tile_grid_set(g, 12, 0, 0, 0, kly_tile_cell(post, KLY_TILE_MANUAL)); /* nothing to lean on */
    kly_tile_grid_set(g, 14, 0, 0, 0, kly_tile_cell(lamp, 0));               /* on the ground row */
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate_ex(g, &ts, all, KLY_RULES_BASIC, 0, NULL), 0);
    KLY_EXPECT_EQ_INT(kly_tile_grid_validate_ex(g, &ts, all, KLY_RULES_ALL, 0, &v), 2);
    KLY_REQUIRE(v.len == 6);
    KLY_EXPECT(v.data[4].rule == KLY_RULE_NEEDS && v.data[4].cell.x == 12 && v.data[4].cause == KLY_CAUSE_OVERRIDE);
    KLY_EXPECT(v.data[5].rule == KLY_RULE_GROUNDED && v.data[5].cell.x == 10 && v.data[5].cause == KLY_CAUSE_SOLVER);
    kly_tile_grid_set(g, 13, 0, 0, 0, kly_tile_cell(ta, 0));
    kly_tile_grid_set(g, 10, 1, 0, 0, kly_tile_cell(ta, 0));
    KLY_EXPECT(kly_tile_grid_check_cell(g, &ts, 12, 0, 0, 0, KLY_RULES_ALL, 0, NULL));
    KLY_EXPECT(kly_tile_grid_check_cell(g, &ts, 10, 2, 0, 0, KLY_RULES_ALL, 0, NULL));
    KLY_EXPECT(kly_tile_grid_check_cell(g, &ts, 9, 2, 0, 0, KLY_RULES_ALL, 0, NULL)); /* empty */
    kly_vec_free(&v);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* ---- fuzzing the readers ----
 * Mutated copies of valid inputs with fixed seeds: a reader may refuse
 * them, but never crash or leak, and an accepted tileset writes back to
 * text that reads to the same tileset. */

#include "fuzz_mutate.h"

KLY_TEST(tiles_fuzz_ktiles) {
    KlyTileset ex;
    KLY_REQUIRE(kly_tileset_load_example(&ex));
    KlyStrBuf good = { 0 }, text = { 0 }, a = { 0 }, b = { 0 };
    kly_tileset_write(&ex, &good);
    kly_tileset_free(&ex);
    FuzzRng r = fuzz_rng(0x6b74696c6573ull);
    for (int i = 0; i < 600; ++i) {
        fuzz_mutate(&r, good.data, good.len, &text);
        KlyTileset ts;
        KlyTilesetError err;
        if (kly_tileset_parse(&ts, kly_sb_str(&text), &err)) {
            kly_sb_clear(&a);
            kly_sb_clear(&b);
            kly_tileset_write(&ts, &a);
            KlyTileset again;
            bool ok = kly_tileset_parse(&again, kly_sb_str(&a), &err);
            if (ok) kly_tileset_write(&again, &b);
            if (!ok || strcmp(kly_sb_cstr(&a), kly_sb_cstr(&b)) != 0)
                kly_test_fail(__FILE__, __LINE__, "round %d: accepted tileset does not round-trip (%s):\n%s", i,
                              ok ? "text differs" : err.msg, kly_sb_cstr(&text));
            kly_tileset_free(&again);
        }
        kly_tileset_free(&ts);
    }
    kly_sb_free(&good);
    kly_sb_free(&text);
    kly_sb_free(&a);
    kly_sb_free(&b);
}

KLY_TEST(tiles_fuzz_sections) {
    KlyTileset ts;
    KLY_REQUIRE(kly_tileset_load_example(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    fill_sample(g, &ts);
    KlyCellBox box = kly_cell_box(-10, -10, -10, 10, 10, 10);
    KlyTileSection sec = { box, NULL, NULL, 0 };
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_tile_section_write_kdl(g, &ts, &sec, &doc, NULL);
    KlyStrBuf good = { 0 }, text = { 0 };
    kly_kdl_write(&doc.root, &good);
    kly_kdl_free(&doc);
    KlyBinWriter bin = { 0 };
    kly_tile_section_write_bin(g, &ts, &sec, &bin);
    FuzzRng r = fuzz_rng(0x73656374ull);
    KlyTilesetError err;
    for (int i = 0; i < 1500; ++i) {
        /* text */
        fuzz_mutate(&r, good.data, good.len, &text);
        KlyKdlDoc d;
        kly_kdl_init(&d);
        if (kly_kdl_parse(&d, kly_sb_str(&text))) {
            KlyTileGrid *h = kly_tile_grid_create();
            const KlyKdlNode *tn = kly_kdl_child(&d.root, "tiles");
            if (tn) kly_tile_section_read_kdl(h, &ts, tn, &err);
            kly_tile_grid_destroy(h);
        }
        kly_kdl_free(&d);
        /* binary: flip, truncate or overwrite bytes */
        kly_sb_clear(&text);
        kly_sb_append(&text, (KlyStr){ (const char *)bin.bytes.data, bin.bytes.len });
        uint32_t edits = 1 + fuzz_below(&r, 3);
        size_t len = text.len;
        for (uint32_t e = 0; e < edits; ++e) {
            uint32_t at = fuzz_below(&r, (uint32_t)len);
            switch (fuzz_below(&r, 3)) {
            case 0: text.data[at] ^= (char)(1u << fuzz_below(&r, 8)); break;
            case 1: text.data[at] = (char)fuzz_next(&r); break;
            default: len = at; break;
            }
        }
        KlyTileGrid *h = kly_tile_grid_create();
        KlyBinReader br = kly_bin_reader(text.data, len);
        kly_tile_section_read_bin(h, &ts, &br, &err);
        kly_tile_grid_destroy(h);
    }
    kly_sb_free(&good);
    kly_sb_free(&text);
    kly_bin_free(&bin);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* A tile's spawn: the entity every placed copy brings (a door's collider
 * and logic), kept as written, outside the solve hash. */
KLY_TEST(tiles_spawn_round_trip) {
    const char *with = "tileset \"s\" version=3 {\n"
                       "    grid 1.0 3.0 1.0\n"
                       "    socket \"s\"\n    socket \"v\" vertical=#true\n"
                       "    tile \"door\" {\n"
                       "        faces sides=\"s\" top=\"v\" bottom=\"v\"\n"
                       "        spawn name=\"door\" {\n"
                       "            offset 0.0 1.5 0.0\n"
                       "            KlyCollider type=1 {\n"
                       "                half_extents 0.5 1.3 0.1\n"
                       "            }\n"
                       "        }\n"
                       "    }\n"
                       "}\n";
    const char *without = "tileset \"s\" version=3 {\n"
                          "    grid 1.0 3.0 1.0\n"
                          "    socket \"s\"\n    socket \"v\" vertical=#true\n"
                          "    tile \"door\" {\n"
                          "        faces sides=\"s\" top=\"v\" bottom=\"v\"\n"
                          "    }\n"
                          "}\n";
    KlyTileset a, b, c;
    KlyTilesetError err;
    bool ok = parse(&a, with, &err);
    if (!ok) fprintf(stderr, "line %u: %s\n", err.line, err.msg);
    KLY_REQUIRE(ok);
    KLY_REQUIRE(a.tiles.data[0].spawn != NULL);
    KLY_EXPECT(strstr(a.tiles.data[0].spawn, "half_extents 0.5 1.3 0.1") != NULL);
    KlyStrBuf s1 = { 0 }, s2 = { 0 };
    kly_tileset_write(&a, &s1);
    KLY_REQUIRE(kly_tileset_parse(&b, kly_sb_str(&s1), &err));
    kly_tileset_write(&b, &s2);
    KLY_EXPECT_STR(kly_sb_cstr(&s1), kly_sb_cstr(&s2));
    KLY_EXPECT(strstr(kly_sb_cstr(&s1), "spawn name=\"door\"") != NULL);
    /* the solve doesn't see it */
    KLY_REQUIRE(parse(&c, without, &err));
    KLY_EXPECT_EQ_U64(kly_tileset_hash(&a), kly_tileset_hash(&c));
    /* copies keep it */
    KlyTileset d;
    kly_tileset_copy(&d, &a);
    KLY_EXPECT(d.tiles.data[0].spawn && !strcmp(d.tiles.data[0].spawn, a.tiles.data[0].spawn));
    kly_tileset_free(&d);
    /* errors: a bad offset, two spawns */
    KlyTileset e;
    const char *bad = "tileset \"s\" version=3 { socket \"s\"; socket \"v\" vertical=#true; tile \"t\" { faces sides=\"s\" top=\"v\" bottom=\"v\"\n"
                      "    spawn { offset 1.0 2.0; }\n} }\n";
    KLY_EXPECT(!kly_tileset_parse(&e, kly_str(bad), &err));
    kly_tileset_free(&e);
    const char *two = "tileset \"s\" version=3 { socket \"s\"; socket \"v\" vertical=#true; tile \"t\" { faces sides=\"s\" top=\"v\" bottom=\"v\"\n"
                      "    spawn { offset 1.0 2.0 3.0; }\n    spawn { offset 1.0 2.0 3.0; }\n} }\n";
    KLY_EXPECT(!kly_tileset_parse(&e, kly_str(two), &err));
    kly_tileset_free(&e);
    /* placed copies' GUIDs: stable, distinct, never 0 */
    uint64_t g1 = kly_tile_spawn_guid("Main", 1, 0, 2, 0), g2 = kly_tile_spawn_guid("Main", 1, 0, 2, 0);
    KLY_EXPECT_EQ_U64(g1, g2);
    KLY_EXPECT(g1 != 0);
    KLY_EXPECT(g1 != kly_tile_spawn_guid("Main", 2, 0, 1, 0));
    KLY_EXPECT(g1 != kly_tile_spawn_guid("Spirit", 1, 0, 2, 0));
    kly_sb_free(&s1);
    kly_sb_free(&s2);
    kly_tileset_free(&a);
    kly_tileset_free(&b);
    kly_tileset_free(&c);
}
