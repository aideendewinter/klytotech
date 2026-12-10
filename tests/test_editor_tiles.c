/* Editor tile authoring: the Tileset panel's edits (undo, live re-solve,
 * files), tileset switching per world, Build tools across zone borders,
 * room intent kept with the zones, and the example's rooms made again with
 * the editor's tools. */
#include "test_editor_util.h"
#include "runtime_fixtures.h"

#include "../engine/editor/ed_internal.h"
#include "kly/editor_undo.h"
#include "kly/tilebuild.h"
#include "kly/tiles.h"

static char *read_rel(const char *root, const char *rel) {
    size_t n;
    return rf_read_rel(root, rel, &n);
}

/* The `section "tiles"` block of a zone file (to the next section or the
 * end), "" when there is none: a copy to kly_free. */
static char *tiles_block(const char *text) {
    const char *s = text ? strstr(text, "section \"tiles\"") : NULL;
    if (!s) return kly_strdup("");
    const char *e = strstr(s + 1, "\nsection ");
    size_t n = e ? (size_t)(e - s) + 1 : strlen(s);
    char *out = kly_alloc(n + 1);
    memcpy(out, s, n);
    out[n] = 0;
    return out;
}

static bool same_tiles(const char *a, const char *b) {
    char *x = tiles_block(a), *y = tiles_block(b);
    bool same = strcmp(x, y) == 0;
    kly_free(x);
    kly_free(y);
    return same;
}

static bool has_in_tiles(const char *text, const char *what) {
    char *x = tiles_block(text);
    bool has = strstr(x, what) != NULL;
    kly_free(x);
    return has;
}

static bool room(EdT *t, int x0, int z0, int x1, int z1) {
    return kly_editor_build_apply(t->ed, KLY_BUILD_ROOM, kly_iv3(x0, 0, z0), kly_iv3(x1, 0, z1));
}

/* A new project whose Main world solves with the built-in interior kit as
 * tilesets/<name>.ktiles, 4 m storeys (the world's cells are 64 m tall). */
static void kit_project(EdT *t, const char *project, const char *name) {
    KLY_REQUIRE(kly_editor_new_project(t->ed, project, t->dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_REQUIRE(kly_editor_new_tileset(t->ed, name, true));
    KLY_REQUIRE(kly_editor_build_set_tileset(t->ed, name));
    KlyTileset def;
    kly_tileset_copy(&def, kly_editor_tileset(t->ed));
    def.grid[1] = 4.0;
    KLY_REQUIRE(kly_editor_tileset_set(t->ed, &def));
    kly_tileset_free(&def);
    kly_editor_build_set_room_height(t->ed, 1);
}

static KlyTileDef *tile_of(KlyTileset *ts, const char *name) {
    int32_t i = kly_tileset_find_tile(ts, name);
    KLY_CHECK(i >= 0);
    return &ts->tiles.data[i];
}

KLY_TEST(editor_tileset_edits_round_trip_with_undo) {
    EdT t;
    edt_init(&t, "tileset_edit", 1400, 900, true);
    kit_project(&t, "Kit", "kit");
    KLY_EXPECT_EQ_INT(kly_editor_tileset_count(t.ed), 1);
    KlyEditorBuildStatus first = kly_editor_build_status(t.ed);
    KLY_EXPECT_STR(first.tileset, "kit");
    KLY_REQUIRE(room(&t, 4, 4, 10, 12));
    KLY_REQUIRE(kly_editor_build_select_tile(t.ed, "pillar", 0, 0, false));
    KLY_REQUIRE(kly_editor_build_apply(t.ed, KLY_BUILD_PLACE, kly_iv3(20, 0, 20), kly_iv3(20, 0, 20)));
    KlyEditorBuildStatus before = kly_editor_build_status(t.ed);
    KLY_EXPECT(kly_editor_save(t.ed));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    char *zone0 = read_rel(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone");
    KLY_REQUIRE(zone0);
    /* One edit: a renamed tile, a weight, a material, a door spawn with a
     * collider and a game module's component no loaded type reads. */
    KlyTileset def;
    kly_tileset_copy(&def, kly_editor_tileset(t.ed));
    KlyTileDef *p = tile_of(&def, "pillar");
    kly_free(p->name);
    p->name = kly_strdup("column");
    tile_of(&def, "wall_window")->weight = 1;
    tile_of(&def, "floor")->material = kly_strdup("materials/boards.kmat");
    tile_of(&def, "door")->spawn = kly_strdup("spawn name=\"door\" {\n    offset 0.0 1.5 0.0\n"
                                             "    KlyCollider type=1 { half_extents 0.5 1.3 0.1; }\n"
                                             "    JacDoor radius=3.0 open_height=2.7\n}\n");
    KLY_REQUIRE(kly_editor_tileset_set(t.ed, &def));
    kly_tileset_free(&def);
    KLY_EXPECT(kly_editor_tileset_unsaved(t.ed));
    const KlyTileset *now = kly_editor_tileset(t.ed);
    KLY_EXPECT(kly_tileset_find_tile(now, "column") >= 0 && kly_tileset_find_tile(now, "pillar") < 0);
    /* the placed pillar is a column now, still placed by hand */
    KlyEditorBuildStatus s = kly_editor_build_status(t.ed);
    KLY_EXPECT_EQ_U64(s.tiles, before.tiles);
    KLY_EXPECT_EQ_INT(s.manual_tiles, 1);
    KLY_EXPECT_EQ_INT(s.kept_aside, 0);
    KLY_EXPECT(kly_editor_build_select_tile(t.ed, "column", 0, 0, false));
    /* A broken definition is refused with the compiler's message. */
    kly_tileset_copy(&def, kly_editor_tileset(t.ed));
    tile_of(&def, "wall")->rotations = 3;
    KLY_EXPECT(!kly_editor_tileset_set(t.ed, &def));
    KLY_EXPECT(kly_editor_tileset_error(t.ed)[0] != 0);
    kly_tileset_free(&def);
    /* Socket rules that break the placed walls re-solve them live, and
     * undo puts every tile back. */
    kly_tileset_copy(&def, kly_editor_tileset(t.ed));
    tile_of(&def, "wall")->weight = 0;
    tile_of(&def, "wall_window")->weight = 0;
    KLY_REQUIRE(kly_editor_tileset_set(t.ed, &def));
    kly_tileset_free(&def);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_editor_undo(t.ed));
    now = kly_editor_tileset(t.ed);
    KLY_EXPECT(kly_tileset_find_tile(now, "pillar") >= 0);
    KLY_EXPECT_EQ_INT(tile_of((KlyTileset *)now, "wall_window")->weight, 3);
    KLY_EXPECT(!kly_editor_tileset_unsaved(t.ed));
    KLY_EXPECT(kly_editor_save(t.ed));
    char *again = read_rel(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone");
    KLY_EXPECT(again && same_tiles(zone0, again));
    kly_free(again);
    /* Redo, save: the file holds the edit; unknown spawn content is kept. */
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_editor_tileset_unsaved(t.ed));
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(!kly_editor_tileset_unsaved(t.ed));
    char *file = read_rel(root, "tilesets/kit.ktiles");
    KLY_REQUIRE(file);
    KLY_EXPECT(strstr(file, "tile \"column\"") && strstr(file, "materials/boards.kmat") && strstr(file, "JacDoor radius=3.0"));
    KlyTileset back;
    KlyTilesetError err;
    KLY_EXPECT(kly_tileset_parse(&back, kly_str(file), &err));
    KLY_EXPECT(kly_tileset_find_tile(&back, "column") >= 0);
    kly_tileset_free(&back);
    kly_free(file);
    char *z = read_rel(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone");
    KLY_EXPECT(z && strstr(z, "\"column+\""));
    kly_free(z);
    /* The panel shows it: the door tile's spawn with its collider. */
    kly_editor_show_panel(t.ed, "Tileset", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(kly_editor_tileset_select_tile(t.ed, "door"));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "KlyCollider", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "JacDoor (unknown, kept)", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "tileset.spawn.add", NULL));
    edt_fini(&t);
    kly_free(zone0);
}

KLY_TEST(editor_tileset_switches_per_world) {
    EdT t;
    edt_init(&t, "tileset_switch", 1280, 800, false);
    kit_project(&t, "Switch", "interior");
    KLY_REQUIRE(kly_editor_new_tileset(t.ed, "terrain", false));
    KLY_EXPECT_EQ_INT(kly_editor_tileset_count(t.ed), 2);
    KLY_REQUIRE(room(&t, 4, 4, 10, 10));
    KlyEditorBuildStatus s = kly_editor_build_status(t.ed);
    uint64_t tiles = s.tiles;
    KLY_EXPECT(tiles > 40 && s.rooms == 1);
    /* Switch Main to terrain: walls are kept aside, the shared air tiles stay. */
    KLY_REQUIRE(kly_editor_build_set_tileset(t.ed, "terrain"));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_STR(s.tileset, "terrain");
    KLY_EXPECT(s.kept_aside > 0 && s.tiles < tiles);
    KlyEditorWorldDesc d;
    KLY_REQUIRE(kly_editor_world_desc(t.ed, "Main", &d));
    KLY_EXPECT_STR(d.tileset, "terrain");
    /* Undo: back to interior, every tile in place. */
    KLY_EXPECT(kly_editor_undo(t.ed));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_STR(s.tileset, "interior");
    KLY_EXPECT_EQ_U64(s.tiles, tiles);
    KLY_EXPECT_EQ_INT(s.kept_aside, 0);
    KLY_EXPECT_EQ_INT(s.rooms, 1);
    /* A second world solves with its own tileset. */
    KlyEditorWorldDesc nw;
    kly_editor_world_desc_default(&nw);
    nw.key = "Outdoors";
    nw.tileset = "terrain";
    nw.seed = 8;
    KLY_REQUIRE(kly_editor_new_world(t.ed, &nw));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_STR(s.tileset, "terrain");
    KLY_EXPECT_EQ_U64(s.world_seed, 8);
    KLY_EXPECT_EQ_U64(s.tiles, 0);
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 0)));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_STR(s.tileset, "interior");
    KLY_EXPECT_EQ_U64(s.tiles, tiles);
    /* Saved and reopened: each world names its tileset, the zone its tiles'. */
    KLY_EXPECT(kly_editor_save(t.ed));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 0)));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_STR(s.tileset, "interior");
    KLY_EXPECT_EQ_U64(s.tiles, tiles);
    char *kw = read_rel(root, "worlds/Outdoors/Outdoors.kworld");
    KLY_EXPECT(kw && strstr(kw, "tileset \"terrain\""));
    kly_free(kw);
    edt_fini(&t);
}

KLY_TEST(editor_room_stroke_across_a_zone_border) {
    EdT t;
    edt_init(&t, "tiles_border", 1400, 900, true);
    kit_project(&t, "Border", "kit");
    KlyWorld *w = kly_editor_world(t.ed);
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), 1);
    /* Cells are 128 m (64 tiles): x 60..70 crosses into the empty cell x+1,
     * which becomes a zone; the room is one undo step. */
    KLY_REQUIRE(room(&t, 56, 10, 70, 22));
    KLY_EXPECT_EQ_INT(kly_world_zone_count(w), 2);
    KlyEditorBuildStatus s = kly_editor_build_status(t.ed);
    uint64_t one = s.tiles;
    KLY_EXPECT(one > 100 && s.failures == 0);
    /* A second room in the new zone shares the first one's east wall: a door. */
    KLY_REQUIRE(room(&t, 70, 12, 78, 20));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_EQ_INT(s.rooms, 2);
    KLY_EXPECT_EQ_INT(s.failures, 0);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_editor_build_status(t.ed).tiles, one);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_editor_build_status(t.ed).tiles, 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).rooms, 2);
    /* both zones hold their own tiles */
    KlyStrBuf names = { 0 };
    KLY_EXPECT(kly_editor_unsaved(t.ed, &names) >= 2);
    KLY_EXPECT(strstr(kly_sb_cstr(&names), "x+0000.y+0000.z+0000") && strstr(kly_sb_cstr(&names), "x+0001.y+0000.z+0000"));
    kly_sb_free(&names);
    if (t.px) {
        kly_editor_show_panel(t.ed, "Build", true);
        t.ed->vp.cam.pos = kly_v3(112.0f, 46.0f, 60.0f);
        t.ed->vp.cam.yaw = 0.0f;
        t.ed->vp.cam.pitch = -1.0f;
        edt_frames(&t, 4);
        edt_shot(&t, "tiles_cross_border_room");
    }
    KLY_EXPECT(kly_editor_save(t.ed));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    char *a = read_rel(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone");
    char *b = read_rel(root, "worlds/Main/zones/x+0001.y+0000.z+0000.kzone");
    KLY_EXPECT(a && has_in_tiles(a, "row x="));
    KLY_EXPECT(b && has_in_tiles(b, "row x=64"));
    KLY_EXPECT(a && strstr(a, "room 1 56 0 10 71 1 23"));
    KLY_EXPECT(b && strstr(b, "room 2 70 0 12 79 1 21"));
    kly_free(a);
    kly_free(b);
    edt_fini(&t);
}

KLY_TEST(editor_room_intent_survives_save_and_reopen) {
    EdT t;
    edt_init(&t, "tiles_intent", 1280, 800, false);
    kit_project(&t, "Intent", "kit");
    KLY_REQUIRE(room(&t, 4, 4, 14, 12));
    KLY_EXPECT(kly_editor_save(t.ed));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KlyEditorBuildStatus s = kly_editor_build_status(t.ed);
    KLY_EXPECT_EQ_INT(s.rooms, 1);
    KLY_EXPECT_EQ_INT(s.dirty_cells, 0);
    /* The room is known again: Reroll re-solves its cells, and a room that
     * overlaps it gets a door in the shared wall. */
    KLY_EXPECT(kly_editor_build_apply(t.ed, KLY_BUILD_REROLL, kly_iv3(4, 0, 4), kly_iv3(14, 0, 12)));
    KLY_EXPECT(kly_editor_build_status(t.ed).resolved_cells > 0);
    kly_editor_build_set_room_height(t.ed, 1); /* a panel setting, not saved */
    KLY_EXPECT(room(&t, 14, 6, 20, 10));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_EQ_INT(s.rooms, 2);
    KLY_EXPECT(kly_editor_save(t.ed));
    char *z = read_rel(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone");
    KLY_EXPECT(z && has_in_tiles(z, "\"door"));
    KLY_EXPECT(z && strstr(z, "room 1 4 0 4 15 1 13") && strstr(z, "room 2 14 0 6 21 1 11"));
    kly_free(z);
    edt_fini(&t);
}

/* The rooms of chapter 2, each one drag of the Room tool, give the
 * example's tiles exactly (gen_jac.c solves the same drags with the
 * world's seed). */
KLY_TEST(editor_recreates_the_example_rooms) {
    EdT t;
    edt_init(&t, "tiles_example", 1600, 900, true);
    char root[512], src[512];
    rf_copy_example(rf_dir("tiles_example_copy", root, sizeof root));
    rf_example_dir(src, sizeof src);
    static const char *zones[] = { "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", "worlds/Main/zones/x+0001.y+0000.z+0000.kzone",
                                   "worlds/Main/zones/x+0002.y+0000.z+0000.kzone" };
    /* the copy's rooms are gone: as if never built */
    for (int i = 0; i < 3; i++) {
        char *text = read_rel(root, zones[i]);
        KLY_REQUIRE(text);
        char *cut = strstr(text, "section \"tiles\"");
        KLY_REQUIRE(cut);
        *cut = 0;
        KlyStrBuf p = { 0 };
        kly_path_join(&p, root, zones[i]);
        KLY_REQUIRE(kly_fs_write(kly_sb_cstr(&p), text, strlen(text)));
        kly_sb_free(&p);
        kly_free(text);
    }
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 0)));
    KlyEditorBuildStatus s = kly_editor_build_status(t.ed);
    KLY_EXPECT_STR(s.tileset, "interior");
    KLY_EXPECT_EQ_U64(s.world_seed, 1);
    KLY_EXPECT_EQ_U64(s.tiles, 0);
    kly_editor_build_set_room_height(t.ed, 1);
    KLY_REQUIRE(room(&t, 2, 2, 11, 13));   /* Entrance Hall */
    KLY_REQUIRE(room(&t, 11, 5, 22, 11));  /* Gallery, across the border */
    KLY_REQUIRE(kly_editor_set_active_zone(t.ed, "Main", kly_iv3(1, 0, 0)));
    KLY_REQUIRE(room(&t, 22, 7, 30, 9));   /* the passage */
    KLY_REQUIRE(room(&t, 30, 5, 39, 11));  /* Library, across the next border */
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_EQ_INT(s.rooms, 4);
    KLY_EXPECT_EQ_INT(s.failures, 0);
    /* door tiles bring their door: drawn in the viewport */
    kly_editor_show_panel(t.ed, "Build", true);
    t.ed->vp.cam.pos = kly_v3(16.0f, 30.0f, 30.0f);
    t.ed->vp.cam.yaw = 0.0f;
    t.ed->vp.cam.pitch = -1.0f;
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_build_status(t.ed).spawns_drawn >= 1);
    KLY_EXPECT(kly_editor_save(t.ed));
    for (int i = 0; i < 3; i++) {
        char *mine = read_rel(root, zones[i]), *theirs = read_rel(src, zones[i]);
        KLY_REQUIRE(mine && theirs);
        bool same = same_tiles(mine, theirs);
        if (!same) fprintf(stderr, "    %s: the editor's tiles differ from the example's\n", zones[i]);
        KLY_EXPECT(same);
        kly_free(mine);
        kly_free(theirs);
    }
    /* the Tileset panel on the example's interior kit, its door tile open */
    if (t.px) {
        kly_editor_show_panel(t.ed, "Tileset", true);
        KLY_REQUIRE(kly_editor_open_tileset(t.ed, "interior"));
        edt_frames(&t, 3);
        KLY_REQUIRE(kly_editor_tileset_select_tile(t.ed, "door"));
        edt_frames(&t, 4);
        edt_shot(&t, "tileset_editor");
    }
    edt_fini(&t);
}

/* Unpin hands a pinned tile back to the solver, and manual mode's Solve
 * queued changes is one undo step that brings the queue back. */
KLY_TEST(editor_unpin_and_undoable_queued_solve) {
    EdT t;
    edt_init(&t, "tiles_unpin", 1280, 800, false);
    kit_project(&t, "Unpin", "kit");
    KLY_REQUIRE(room(&t, 4, 4, 10, 10));
    KlyEditorBuildStatus s = kly_editor_build_status(t.ed);
    KLY_REQUIRE(s.tiles > 0 && s.failures == 0);
    KlyIVec3 c = kly_iv3(4, 0, 4);
    KLY_REQUIRE(kly_editor_build_apply(t.ed, KLY_BUILD_PIN, c, c));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).pinned_tiles, 1);
    KLY_EXPECT(kly_editor_build_apply(t.ed, KLY_BUILD_UNPIN, c, c));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).pinned_tiles, 0);
    KLY_EXPECT_STR(kly_undo_label(t.ed->undo), "Build: Unpin");
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).pinned_tiles, 1);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).pinned_tiles, 0);
    /* An auto tile has nothing to unpin. */
    KLY_EXPECT(!kly_editor_build_apply(t.ed, KLY_BUILD_UNPIN, c, c));

    /* Manual mode queues a second room; solving it is one step. */
    kly_editor_build_set_manual(t.ed, true);
    uint64_t before = kly_editor_build_status(t.ed).tiles;
    KLY_REQUIRE(room(&t, 14, 4, 20, 10));
    s = kly_editor_build_status(t.ed);
    uint32_t queued = s.dirty_cells;
    KLY_REQUIRE(queued > 0);
    KLY_EXPECT_EQ_U64(s.tiles, before);
    KLY_EXPECT(kly_editor_build_solve_queued(t.ed));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT(s.tiles > before && s.dirty_cells == 0 && s.manual_mode);
    uint64_t solved = s.tiles;
    KLY_EXPECT_STR(kly_undo_label(t.ed->undo), "Build: Solve queued changes");
    KLY_EXPECT(kly_editor_undo(t.ed));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_EQ_U64(s.tiles, before);
    KLY_EXPECT_EQ_INT(s.dirty_cells, queued);
    KLY_EXPECT(kly_editor_redo(t.ed));
    s = kly_editor_build_status(t.ed);
    KLY_EXPECT_EQ_U64(s.tiles, solved);
    KLY_EXPECT_EQ_INT(s.dirty_cells, 0);
    /* Nothing queued: nothing to solve. */
    KLY_EXPECT(!kly_editor_build_solve_queued(t.ed));
    edt_fini(&t);
}

/* The Build panel shows the layer the cell tools work on and sets it:
 * picking a tile picks its layer, the Layer combo picks another (and a
 * tile on it); Remove works on that layer. The pen opens the world's
 * tileset; with the built-in kit it is disabled. */
KLY_TEST(editor_build_layer_is_shown_and_drives_the_tools) {
    EdT t;
    edt_init(&t, "build_layer", 1400, 900, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Layer", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    kly_editor_show_panel(t.ed, "Build", true);
    edt_frames(&t, 3);
    /* the built-in kit: nothing to edit, the pen does nothing */
    KLY_EXPECT(kly_editor_build_status(t.ed).builtin_tileset);
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "build.edit_tileset", NULL));
    KLY_EXPECT(edt_click(&t, "build.edit_tileset", false));
    edt_frames(&t, 2);
    KLY_EXPECT(!kly_editor_panel_open(t.ed, "Tileset") || kly_editor_tileset(t.ed) == NULL);
    /* a project tileset: the pen opens it */
    kit_project(&t, "Layer2", "kit");
    KLY_REQUIRE(kly_editor_new_tileset(t.ed, "other", true)); /* opens "other" */
    KLY_EXPECT_STR(kly_editor_tileset(t.ed)->name, "other");
    kly_editor_show_panel(t.ed, "Tileset", false);
    kly_editor_show_panel(t.ed, "Build", true);
    edt_frames(&t, 3);
    KLY_EXPECT(!kly_editor_build_status(t.ed).builtin_tileset);
    KLY_REQUIRE(edt_click(&t, "build.edit_tileset", false));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Tileset"));
    KLY_EXPECT_STR(kly_editor_tileset(t.ed)->name, "kit");
    kly_editor_show_panel(t.ed, "Tileset", false);
    kly_editor_show_panel(t.ed, "Build", true);
    edt_frames(&t, 2);
    /* a room; picking the door (an opening) picks the Opening layer */
    KLY_REQUIRE(room(&t, 4, 4, 10, 10));
    KlyIVec3 c = kly_iv3(4, 0, 4);
    KLY_REQUIRE(kly_editor_build_select_tile(t.ed, "door", KLY_TILE_LAYER_COUNT, 0, false));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).layer, KLY_TILE_LAYER_OPENING);
    KLY_EXPECT(!kly_editor_build_apply(t.ed, KLY_BUILD_REMOVE, c, c)); /* no opening in the corner */
    /* the panel's Layer: Structure, then Remove takes the corner's wall */
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_click(&t, "build.layer", false));
    edt_frames(&t, 3); /* a combo's popup is placed on its second frame */
    KLY_REQUIRE(edt_click(&t, "build.layer.Structure", false));
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).layer, KLY_TILE_LAYER_STRUCTURE);
    uint64_t before = kly_editor_build_status(t.ed).tiles;
    kly_editor_build_set_manual(t.ed, true); /* no solve fills it again */
    KLY_EXPECT(kly_editor_build_apply(t.ed, KLY_BUILD_REMOVE, c, c));
    KLY_EXPECT_EQ_U64(kly_editor_build_status(t.ed).tiles, before - 1);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_editor_build_status(t.ed).tiles, before);
    /* the API sets it too; a layer past the last is refused */
    KLY_EXPECT(kly_editor_build_set_layer(t.ed, KLY_TILE_LAYER_DECOR));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).layer, KLY_TILE_LAYER_DECOR);
    KLY_EXPECT(!kly_editor_build_apply(t.ed, KLY_BUILD_REMOVE, c, c));
    KLY_EXPECT(!kly_editor_build_set_layer(t.ed, KLY_TILE_LAYER_COUNT));
    KLY_EXPECT_EQ_INT(kly_editor_build_status(t.ed).layer, KLY_TILE_LAYER_DECOR);
    edt_fini(&t);
}

static void right_click(EdT *t, const char *label) {
    KlyEditorRect r;
    if (!kly_editor_ui_find(t->ed, label, &r)) {
        fprintf(stderr, "    (no UI anchor '%s')\n", label);
        return;
    }
    float x = r.x + r.w * 0.5f, y = r.y + r.h * 0.5f;
    KlyEvent e = { .type = KLY_EVENT_MOUSE_MOTION };
    e.motion.x = x;
    e.motion.y = y;
    kly_editor_feed(t->ed, &e);
    KlyEvent d = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    d.button.button = KLY_MOUSE_RIGHT;
    d.button.x = x;
    d.button.y = y;
    d.button.clicks = 1;
    kly_editor_feed(t->ed, &d);
    d.type = KLY_EVENT_MOUSE_BUTTON_UP;
    kly_editor_feed(t->ed, &d);
}

static const char *spawn_of(KlyEditor *ed, const char *tile) {
    const KlyTileset *ts = kly_editor_tileset(ed);
    int32_t i = ts ? kly_tileset_find_tile(ts, tile) : -1;
    return i >= 0 && ts->tiles.data[i].spawn ? ts->tiles.data[i].spawn : "";
}

/* A spawn component's Reset to defaults sets every field back (one undo
 * step), and a face's Clear sets it back to the first socket of its kind,
 * as a new tile has (one undo step). */
KLY_TEST(editor_tileset_resets_a_spawn_component_and_clears_a_face) {
    EdT t;
    edt_init(&t, "tileset_reset", 1400, 900, false);
    kit_project(&t, "Reset", "kit");
    KlyTileset def;
    kly_tileset_copy(&def, kly_editor_tileset(t.ed));
    tile_of(&def, "door")->spawn = kly_strdup("spawn name=\"door\" {\n    offset 0.0 1.5 0.0\n"
                                             "    KlyCollider { half_extents 0.5 1.3 0.1; }\n}\n");
    KLY_REQUIRE(kly_editor_tileset_set(t.ed, &def));
    kly_tileset_free(&def);
    KLY_REQUIRE(strstr(spawn_of(t.ed, "door"), "half_extents") != NULL);
    kly_editor_show_panel(t.ed, "Tileset", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(kly_editor_tileset_select_tile(t.ed, "door"));
    edt_frames(&t, 3);
    /* Reset to defaults, from the component header's context menu */
    KLY_REQUIRE(edt_scroll_to(&t, "KlyCollider"));
    right_click(&t, "KlyCollider");
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "component.reset", false));
    edt_frames(&t, 3);
    const char *sp = spawn_of(t.ed, "door");
    KLY_EXPECT(strstr(sp, "KlyCollider") != NULL);
    KLY_EXPECT(strstr(sp, "half_extents") == NULL);
    KLY_EXPECT(strstr(sp, "offset 0.0 1.5 0.0") != NULL);
    KLY_EXPECT_STR(kly_undo_label(t.ed->undo), "Edit tileset");
    KLY_EXPECT(kly_editor_undo(t.ed));
    edt_frames(&t, 2);
    KLY_EXPECT(strstr(spawn_of(t.ed, "door"), "half_extents") != NULL);
    /* Clear the wall's +Z face ("S"): back to "W", the first side socket */
    const KlyTileset *ts = kly_editor_tileset(t.ed);
    int32_t wall = kly_tileset_find_tile(ts, "wall");
    KLY_REQUIRE(wall >= 0);
    KLY_EXPECT_STR(ts->sockets.data[ts->tiles.data[wall].faces[KLY_FACE_PZ].socket].name, "S");
    KLY_REQUIRE(kly_editor_tileset_select_tile(t.ed, "wall"));
    edt_frames(&t, 3);
    char an[64];
    snprintf(an, sizeof an, "tileset.face.%u.clear", (unsigned)KLY_FACE_PZ);
    KLY_REQUIRE(edt_scroll_to(&t, an));
    KLY_REQUIRE(edt_click(&t, an, false));
    edt_frames(&t, 3);
    ts = kly_editor_tileset(t.ed);
    KLY_EXPECT_STR(ts->sockets.data[ts->tiles.data[wall].faces[KLY_FACE_PZ].socket].name, "W");
    KLY_EXPECT_STR(kly_undo_label(t.ed->undo), "Edit tileset");
    KLY_EXPECT(kly_editor_undo(t.ed));
    ts = kly_editor_tileset(t.ed);
    KLY_EXPECT_STR(ts->sockets.data[ts->tiles.data[wall].faces[KLY_FACE_PZ].socket].name, "S");
    edt_fini(&t);
}
