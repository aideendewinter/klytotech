/* The editor's Terrain panel: strokes limited to the active zone and its
 * Full neighbours, undo, saving and reloading tiles, foliage scattering
 * stored in zones, the panel UI and a rendered viewport (screenshot). */
#include "test_editor_util.h"
#include "kly/terrain.h"
#include "kly/world.h"

static KlyTerrainBrush tbrush(KlyTerrainTool tool, float radius, float strength) {
    return (KlyTerrainBrush){ .tool = tool, .falloff = KLY_FALLOFF_SMOOTH, .radius = radius, .strength = strength,
                              .hardness = 0.3f, .seed = 4, .layer = 1, .iterations = 6 };
}

KLY_TEST(terrain_editor_strokes_undo_and_stay_in_editable_columns) {
    EdT t;
    edt_init(&t, "terrain-edit", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Hills", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyTerrain *ter = kly_editor_terrain(t.ed);
    KLY_REQUIRE(ter != NULL);
    KLY_EXPECT_EQ_INT(kly_terrain_tile_count(ter), 0);
    /* the first stroke in the active zone creates its column's tile */
    KlyVec2 line[2] = { { 40, 40 }, { 80, 60 } };
    KlyTerrainBrush raise = tbrush(KLY_TERRAIN_RAISE, 10, 1);
    uint32_t blocked = 0;
    uint32_t changed = kly_editor_terrain_stroke(t.ed, &raise, line, 2, &blocked);
    KLY_EXPECT(changed > 100);
    KLY_EXPECT_EQ_INT(blocked, 0);
    KLY_EXPECT_EQ_INT(kly_terrain_tile_count(ter), 1);
    KLY_EXPECT(strstr(kly_editor_terrain_status(t.ed), "samples changed") != NULL);
    uint64_t h1 = kly_terrain_hash(ter);
    /* undo removes the stroke (and the tile it created), redo brings it back */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_terrain_tile_count(ter), 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_U64(kly_terrain_hash(ter), h1);
    /* the neighbour column has no zone, so it is not editable: a stroke
     * across the +X edge of the zone is clipped there, with feedback */
    KlyVec2 across[2] = { { 120, 64 }, { 136, 64 } };
    changed = kly_editor_terrain_stroke(t.ed, &raise, across, 2, &blocked);
    KLY_EXPECT(changed > 0 && blocked > 0);
    KLY_EXPECT(kly_terrain_tile(ter, kly_terrain_column(1, 0)) == NULL);
    float edge;
    KLY_REQUIRE(kly_terrain_get_height(ter, 128, 64, &edge));
    KLY_EXPECT_NEAR(edge, 0.0, 0.02); /* the shared edge stays put */
    KlyVec2 outside[1] = { { 300, 64 } };
    changed = kly_editor_terrain_stroke(t.ed, &raise, outside, 1, &blocked);
    KLY_EXPECT_EQ_INT(changed, 0);
    KLY_EXPECT(blocked > 0);
    KLY_EXPECT(strstr(kly_editor_terrain_status(t.ed), "Outside the active zone") != NULL);
    /* a Full neighbour zone makes its column editable */
    KlyWorld *w = kly_editor_world(t.ed);
    KlyIVec3 c = kly_iv3(1, 0, 0);
    KlyZoneKey east;
    KLY_REQUIRE(kly_world_zone_create(w, &c, 1, "East", &east));
    kly_editor_set_active_zone(t.ed, "Main", kly_iv3(0, 0, 0));
    changed = kly_editor_terrain_stroke(t.ed, &raise, across, 2, &blocked);
    KLY_EXPECT(changed > 0);
    KLY_EXPECT_EQ_INT(blocked, 0);
    KLY_REQUIRE(kly_terrain_get_height(ter, 128, 64, &edge));
    KLY_EXPECT(edge > 0.3f);
    KLY_EXPECT_EQ_INT(kly_terrain_tile_count(ter), 2);
    /* every other tool through the same path */
    KlyTerrainTool tools[] = { KLY_TERRAIN_SMOOTH, KLY_TERRAIN_NOISE, KLY_TERRAIN_FLATTEN, KLY_TERRAIN_PAINT, KLY_TERRAIN_HOLE,
                               KLY_TERRAIN_ERODE, KLY_TERRAIN_RAMP, KLY_TERRAIN_LOWER };
    KlyTerrainBrush rough = tbrush(KLY_TERRAIN_NOISE, 50, 1);
    rough.noise_scale = 3;
    KlyVec2 rp[1] = { { 70, 100 } };
    kly_editor_terrain_stroke(t.ed, &rough, rp, 1, NULL); /* relief for smooth and erode */
    for (size_t i = 0; i < KLY_ARRAY_COUNT(tools); ++i) {
        KlyTerrainBrush b = tbrush(tools[i], 8, 0.9f);
        b.target_height = 4;
        b.ramp_end = kly_dv3(0, 8, 0); /* ramp up to 8 m (start: the ground) */
        KlyVec2 pts[2] = { { 30.0f + 10 * (float)i, 90 }, { 40.0f + 10 * (float)i, 110 } };
        uint64_t before = kly_terrain_hash(ter);
        kly_editor_terrain_stroke(t.ed, &b, pts, 2, NULL);
        KLY_EXPECT(kly_terrain_hash(ter) != before);
    }
    /* saved atomically next to the zones, and loaded again on open */
    uint64_t saved = kly_terrain_hash(ter);
    KLY_EXPECT(kly_editor_save(t.ed));
    char root[600], path[700];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    snprintf(path, sizeof path, "%s/worlds/Main/terrain/x+0000.z+0000.kterr", root);
    KLY_EXPECT(kly_fs_exists(path));
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    ter = kly_editor_terrain(t.ed);
    edt_frames(&t, 1); /* the panel / viewport load the editable columns */
    kly_editor_show_panel(t.ed, "Terrain", true);
    edt_frames(&t, 2);
    KLY_REQUIRE(ter != NULL);
    KLY_EXPECT_EQ_INT(kly_terrain_tile_count(ter), 2);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(ter), saved);
    edt_fini(&t);
}

KLY_TEST(terrain_editor_scatters_foliage_into_zones) {
    EdT t;
    edt_init(&t, "terrain-foliage", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Meadow", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    /* foliage rules live in the world file; reopen so the section is registered */
    KlyWorld *w = kly_editor_world(t.ed);
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.foliage_count = 1;
    s.foliage[0] = (KlyFoliageType){ .name = "tuft", .layer = 0, .density = 0.05f, .max_slope_deg = 60, .min_height = -100,
                                     .max_height = 100, .min_scale = 1, .max_scale = 1, .size = 0.5f, .shape = KLY_FOLIAGE_GRASS,
                                     .color = { 0.3f, 0.6f, 0.2f, 1 } };
    kly_terrain_settings_to_world(w, &s);
    KLY_EXPECT(kly_editor_save(t.ed));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KlyVec2 p[1] = { { 64, 64 } };
    KlyTerrainBrush flat = tbrush(KLY_TERRAIN_RAISE, 4, 0.1f);
    kly_editor_terrain_stroke(t.ed, &flat, p, 1, NULL);
    uint32_t n = kly_editor_terrain_scatter(t.ed);
    KLY_EXPECT(n > 300); /* 128 x 128 m at 0.05 / m^2 */
    KlyTerrain *ter = kly_editor_terrain(t.ed);
    uint32_t stored;
    kly_terrain_foliage(ter, kly_editor_active_zone(t.ed), &stored);
    KLY_EXPECT_EQ_INT(stored, n);
    KLY_EXPECT(kly_editor_undo(t.ed));
    kly_terrain_foliage(ter, kly_editor_active_zone(t.ed), &stored);
    KLY_EXPECT_EQ_INT(stored, 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* stored in the zone file */
    KLY_EXPECT(kly_editor_save(t.ed));
    char zpath[700];
    snprintf(zpath, sizeof zpath, "%s/worlds/Main/zones/x+0000.y+0000.z+0000.kzone", root);
    size_t len;
    char *text = kly_fs_read(zpath, &len);
    KLY_REQUIRE(text != NULL);
    KLY_EXPECT(strstr(text, "section \"foliage\"") && strstr(text, "type \"tuft\""));
    kly_free(text);
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_terrain_foliage(kly_editor_terrain(t.ed), kly_editor_active_zone(t.ed), &stored);
    KLY_EXPECT_EQ_INT(stored, n);
    edt_fini(&t);
}

/* A zone read that fails after the editor's tiles and foliage sections were
 * read takes both back out (their discard hooks), leaving the editor as it
 * was before the read. */
static bool failing_section_read(void *user, KlyWorld *w, KlyZoneKey zone, const KlyKdlNode *node, KlyStrBuf *err) {
    (void)user, (void)w, (void)zone, (void)node;
    kly_sb_append_c(err, "always fails");
    return false;
}

KLY_TEST(terrain_editor_failed_zone_read_discards_tiles_and_foliage) {
    EdT t;
    edt_init(&t, "terrain-discard", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Meadow", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyWorld *w = kly_editor_world(t.ed);
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.foliage_count = 1;
    s.foliage[0] = (KlyFoliageType){ .name = "tuft", .layer = 0, .density = 0.05f, .max_slope_deg = 60, .min_height = -100,
                                     .max_height = 100, .min_scale = 1, .max_scale = 1, .size = 0.5f, .shape = KLY_FOLIAGE_GRASS,
                                     .color = { 0.3f, 0.6f, 0.2f, 1 } };
    kly_terrain_settings_to_world(w, &s);
    KLY_EXPECT(kly_editor_save(t.ed));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    w = kly_editor_world(t.ed);
    KlyZoneKey zone = kly_editor_active_zone(t.ed);
    /* state A: a room and scattered foliage, written to text */
    KlyVec2 p[1] = { { 64, 64 } };
    KlyTerrainBrush flat = tbrush(KLY_TERRAIN_RAISE, 4, 0.1f);
    kly_editor_terrain_stroke(t.ed, &flat, p, 1, NULL);
    KLY_REQUIRE(kly_editor_build_apply(t.ed, KLY_BUILD_ROOM, kly_iv3(2, 0, 2), kly_iv3(6, 0, 6)));
    uint32_t n = kly_editor_terrain_scatter(t.ed);
    KLY_REQUIRE(n > 0);
    KLY_REQUIRE(kly_editor_build_status(t.ed).tiles > 0);
    KlyStrBuf text = { 0 };
    KLY_REQUIRE(kly_zone_write(w, zone, &text));
    KLY_REQUIRE(strstr(kly_sb_cstr(&text), "section \"tiles\"") && strstr(kly_sb_cstr(&text), "section \"foliage\""));
    /* state B: neither */
    KLY_EXPECT(kly_editor_undo(t.ed)); /* scatter */
    KLY_EXPECT(kly_editor_undo(t.ed)); /* room */
    uint32_t stored;
    kly_terrain_foliage(kly_editor_terrain(t.ed), zone, &stored);
    KLY_REQUIRE(stored == 0 && kly_editor_build_status(t.ed).tiles == 0);
    /* reading A plus a section that fails leaves B */
    KLY_REQUIRE(kly_project_register_zone_section(kly_editor_project(t.ed),
                                                  &(KlyZoneSectionDesc){ .name = "zz-fails", .read = failing_section_read }));
    kly_sb_append_c(&text, "section \"zz-fails\"\n");
    KlyStrBuf err = { 0 };
    KlyLogLevel level = kly_log_get_level();
    kly_log_set_level((KlyLogLevel)(KLY_LOG_ERROR + 1));
    KLY_EXPECT(!kly_zone_read(w, zone, kly_str(kly_sb_cstr(&text)), "test.kzone", &err));
    kly_log_set_level(level);
    KLY_EXPECT(strstr(kly_sb_cstr(&err), "always fails") != NULL);
    kly_terrain_foliage(kly_editor_terrain(t.ed), zone, &stored);
    KLY_EXPECT_EQ_INT(stored, 0);
    KLY_EXPECT_EQ_U64(kly_editor_build_status(t.ed).tiles, 0);
    kly_sb_free(&err);
    kly_sb_free(&text);
    edt_fini(&t);
}

KLY_TEST(terrain_editor_panel_and_viewport_render) {
    EdT t;
    edt_init(&t, "terrain-shot", 1280, 800, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Valley", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    /* hills, a dirt path and a pond hole */
    KlyVec2 a[3] = { { 20, 30 }, { 64, 50 }, { 110, 30 } };
    KlyTerrainBrush b = tbrush(KLY_TERRAIN_RAISE, 24, 1);
    for (int i = 0; i < 12; ++i) kly_editor_terrain_stroke(t.ed, &b, a, 3, NULL);
    b = tbrush(KLY_TERRAIN_NOISE, 60, 1);
    b.noise_scale = 10;
    KlyVec2 mid[1] = { { 64, 64 } };
    kly_editor_terrain_stroke(t.ed, &b, mid, 1, NULL);
    b = tbrush(KLY_TERRAIN_PAINT, 5, 1);
    b.layer = 1;
    KlyVec2 path[2] = { { 10, 90 }, { 118, 100 } };
    kly_editor_terrain_stroke(t.ed, &b, path, 2, NULL);
    b = tbrush(KLY_TERRAIN_PAINT, 18, 1);
    b.layer = 2;
    kly_editor_terrain_stroke(t.ed, &b, a, 3, NULL);
    b = tbrush(KLY_TERRAIN_HOLE, 4, 1);
    KlyVec2 pond[1] = { { 90, 110 } };
    kly_editor_terrain_stroke(t.ed, &b, pond, 1, NULL);
    /* the panel: tools, layers, status */
    kly_editor_show_panel(t.ed, "Terrain", true);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "terrain.tool.Raise", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "terrain.tool.Hole", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "terrain.layer.2", NULL));
    /* clicking a tool selects it; hovering the viewport shows the brush */
    KLY_EXPECT(edt_click(&t, "terrain.tool.Smooth", false));
    edt_frames(&t, 2);
    KlyEditorRect vp;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "viewport.image", &vp));
    KlyEvent mv = { .type = KLY_EVENT_MOUSE_MOTION };
    mv.motion.x = vp.x + vp.w * 0.5f;
    mv.motion.y = vp.y + vp.h * 0.62f;
    kly_editor_feed(t.ed, &mv);
    edt_frames(&t, 3);
    if (t.px) {
        /* terrain fills much of the viewport: greens of the grass layer */
        uint32_t green = 0, n = 0;
        for (uint32_t y = (uint32_t)(vp.y + vp.h * 0.5f); y < (uint32_t)(vp.y + vp.h * 0.95f); y += 2)
            for (uint32_t x = (uint32_t)(vp.x + 4); x < (uint32_t)(vp.x + vp.w - 4); x += 2) {
                const uint8_t *p = &t.px[((size_t)y * t.w + x) * 4];
                green += p[1] > p[0] + 8 && p[1] > p[2] + 8;
                n++;
            }
        fprintf(stderr, "    note: %u of %u sampled viewport pixels are grass\n", green, n);
        KLY_EXPECT(green > n / 6);
        edt_shot(&t, "terrain_panel");
    }
    edt_fini(&t);
}
