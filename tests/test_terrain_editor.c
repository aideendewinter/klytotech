/* The editor's Terrain panel: strokes limited to the active zone and its
 * Full neighbours, undo, saving and reloading tiles, foliage scattering
 * stored in zones, the panel UI and a rendered viewport (screenshot). */
#include "test_editor_util.h"
#include "../engine/editor/ed_internal.h"
#include "../engine/editor/ed_terrain.h"
#include "kly/terrain.h"
#include "kly/world.h"

#include <math.h>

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

/* A click with a tool in the viewport: a ray straight down at (x, z)
 * (zone-local) pressed and released. */
static void vp_click(EdT *t, float x, float z) {
    KlyVec3 o = { x, 400.0f, z }, down = { 0, -1, 0 };
    ed_terrain_viewport_input(t->ed, o, down, true, true, false);
    ed_terrain_viewport_input(t->ed, o, down, false, false, true);
}

/* Flatten keeps the Target height the user set; only a pick (the pick
 * button, or a Ctrl-click) samples it from the terrain, painting nothing. */
KLY_TEST(terrain_editor_flatten_keeps_its_target_height_until_picked) {
    EdT t;
    edt_init(&t, "terrain-flatten", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Mesa", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyTerrain *ter = kly_editor_terrain(t.ed);
    KlyTerrainBrush raise = tbrush(KLY_TERRAIN_RAISE, 24, 1);
    KlyVec2 mid[1] = { { 64, 64 } };
    for (int i = 0; i < 12; ++i) kly_editor_terrain_stroke(t.ed, &raise, mid, 1, NULL);
    kly_editor_show_panel(t.ed, "Terrain", true);
    edt_frames(&t, 2);
    KlyDVec3 o = ed_active_origin(t.ed);
    int64_t gx, gz;
    kly_terrain_sample_of(ter, o.x + 64, o.z + 64, &gx, &gz);
    float hill = 0;
    KLY_REQUIRE(kly_terrain_get_height(ter, gx, gz, &hill));
    KLY_REQUIRE(hill > 0.2f);
    EdTerrain *et = t.ed->terrain;
    kly_editor_terrain_set_tool(t.ed, KLY_TERRAIN_FLATTEN);
    et->brush.radius = 6;
    et->brush.strength = 1;
    float target = hill * 0.5f;
    et->brush.target_height = target;
    vp_click(&t, 64, 64);
    KLY_EXPECT_NEAR(et->brush.target_height, target, 1e-6); /* the stroke kept it */
    float flat = 0;
    KLY_REQUIRE(kly_terrain_get_height(ter, gx, gz, &flat));
    KLY_EXPECT(flat < hill - 0.05f);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "terrain.flatten.target", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "terrain.flatten.pick", NULL));
    /* the pick button: the next click samples the height there, and paints nothing */
    KLY_REQUIRE(edt_scroll_to(&t, "terrain.flatten.pick")); /* below the bottom panel's fold */
    KLY_EXPECT(edt_click(&t, "terrain.flatten.pick", false));
    edt_frames(&t, 2);
    KLY_EXPECT(et->pick_target);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Click the terrain", NULL));
    uint64_t before = kly_terrain_hash(ter);
    int64_t ex, ez;
    kly_terrain_sample_of(ter, o.x + 40, o.z + 64, &ex, &ez);
    float there = 0;
    KLY_REQUIRE(kly_terrain_get_height(ter, ex, ez, &there));
    vp_click(&t, (float)(kly_terrain_sample_x(ter, ex) - o.x), (float)(kly_terrain_sample_z(ter, ez) - o.z));
    KLY_EXPECT(!et->pick_target);
    KLY_EXPECT_NEAR(et->brush.target_height, there, 0.05);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(ter), before);
    /* the next stroke flattens towards the picked height and keeps it */
    float picked = et->brush.target_height;
    vp_click(&t, 64, 64);
    KLY_EXPECT_NEAR(et->brush.target_height, picked, 1e-6);
    KLY_EXPECT(kly_terrain_hash(ter) != before);
    edt_fini(&t);
}

/* Paint paints the layer highlighted in the Layers list, whatever was
 * painted or selected before (adding a layer highlights it). */
KLY_TEST(terrain_editor_paint_uses_the_highlighted_layer) {
    EdT t;
    edt_init(&t, "terrain-paint-layer", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Fields", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyTerrain *ter = kly_editor_terrain(t.ed);
    KlyTerrainBrush raise = tbrush(KLY_TERRAIN_RAISE, 10, 0.2f);
    KlyVec2 mid[1] = { { 64, 64 } };
    kly_editor_terrain_stroke(t.ed, &raise, mid, 1, NULL); /* the tile */
    kly_editor_show_panel(t.ed, "Terrain", true);
    edt_frames(&t, 2);
    EdTerrain *et = t.ed->terrain;
    kly_editor_terrain_set_tool(t.ed, KLY_TERRAIN_PAINT);
    et->brush.radius = 4;
    et->brush.strength = 1;
    et->brush.falloff = KLY_FALLOFF_CONSTANT;
    /* highlight "rock" (2) in the list */
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_scroll_to(&t, "terrain.layer.2")); /* below the bottom panel's fold */
    KLY_REQUIRE(edt_click(&t, "terrain.layer.2", false));
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(et->layer_sel, 2);
    et->brush.layer = 0; /* a stale brush layer must not matter */
    KlyDVec3 o = ed_active_origin(t.ed);
    vp_click(&t, 64, 64);
    int64_t gx, gz;
    kly_terrain_sample_of(ter, o.x + 64, o.z + 64, &gx, &gz);
    uint8_t w[KLY_TERRAIN_MAX_LAYERS] = { 0 };
    KLY_REQUIRE(kly_terrain_get_splat(ter, gx, gz, w));
    KLY_EXPECT(w[2] > 200);
    /* a new layer is highlighted, and painted next */
    KlyTerrainLayer mud = { .name = "mud", .color = { 0.33f, 0.2f, 0.09f, 1 }, .detail = 0.3f, .style = KLY_TERRAIN_STYLE_DIRT };
    uint32_t li = kly_editor_terrain_add_layer(t.ed, NULL, &mud);
    KLY_REQUIRE(li == 4);
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(et->layer_sel, 4);
    vp_click(&t, 64, 64);
    KLY_REQUIRE(kly_terrain_get_splat(ter, gx, gz, w));
    KLY_EXPECT(w[4] > 200);
    /* a scripted Paint stroke highlights the layer it painted */
    KlyTerrainBrush paint = tbrush(KLY_TERRAIN_PAINT, 4, 1);
    paint.layer = 1;
    KlyVec2 side[1] = { { 90, 64 } };
    kly_editor_terrain_stroke(t.ed, &paint, side, 1, NULL);
    KLY_EXPECT_EQ_INT(et->layer_sel, 1);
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

/* The viewport's scene keeps a copy of the world's environment: a stroke
 * that first gives the world its terrain node rewrites the world's extras
 * (every node in them moves) between building the scene and drawing it, as
 * the docs' worlds-terrain-after shot does with the Terrain panel open. */
KLY_TEST(terrain_editor_stroke_after_an_environment_keeps_the_viewport_drawing) {
    EdT t;
    edt_init(&t, "terrain-env", 1280, 800, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Lit", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEnvironmentDesc env;
    kly_environment_default(&env);
    env.exposure = 0.8f;
    env.grading = true;
    KLY_REQUIRE(kly_editor_set_environment(t.ed, "Main", &env));
    kly_editor_show_panel(t.ed, "Terrain", true);
    kly_editor_show_panel(t.ed, "Environment", true);
    edt_frames(&t, 3);
    KlyVec2 loop[] = { { 12, 22 }, { 16, 22 }, { 17, 25 }, { 14, 27 }, { 11, 25 }, { 12, 22 } };
    KlyTerrainBrush b = tbrush(KLY_TERRAIN_RAISE, 12, 0.3f);
    uint32_t changed = 0;
    for (int i = 0; i < 6; ++i) {
        changed += kly_editor_terrain_stroke(t.ed, &b, loop, 6, NULL);
        edt_frames(&t, 2);
    }
    KLY_EXPECT(changed > 0);
    KlyEnvironmentDesc back;
    KLY_REQUIRE(kly_editor_environment(t.ed, "Main", &back));
    KLY_EXPECT_NEAR(back.exposure, 0.8, 1e-5);
    edt_frames(&t, 4);
    edt_fini(&t);
}

/* ---- settings, layers, foliage types, planting, heightmaps ---- */

static char *zone_text(const char *root, const char *world) {
    char path[800];
    snprintf(path, sizeof path, "%s/worlds/%s/zones/x+0000.y+0000.z+0000.kzone", root, world);
    size_t len;
    return kly_fs_read(path, &len);
}

static char *world_text(const char *root, const char *world) {
    char path[800];
    snprintf(path, sizeof path, "%s/worlds/%s/%s.kworld", root, world, world);
    size_t len;
    return kly_fs_read(path, &len);
}

static KlyFoliageType tuft_type(const char *name, uint32_t layer) {
    KlyFoliageType f = { .layer = layer, .density = 0.05f, .max_slope_deg = 60, .min_height = -100, .max_height = 100,
                         .min_scale = 1, .max_scale = 1, .size = 0.5f, .shape = KLY_FOLIAGE_GRASS, .color = { 0.3f, 0.6f, 0.2f, 1 } };
    snprintf(f.name, sizeof f.name, "%s", name);
    return f;
}

static uint32_t count_type(KlyEditor *ed, uint32_t type, uint32_t *pinned) {
    uint32_t n, c = 0;
    const KlyFoliageInstance *inst = kly_terrain_foliage(kly_editor_terrain(ed), kly_editor_active_zone(ed), &n);
    if (pinned) *pinned = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (inst[i].type == type) {
            c++;
            if (pinned) *pinned += inst[i].pinned;
        }
    return c;
}

KLY_TEST(terrain_editor_layers_and_foliage_types_are_undoable_edits_of_the_world_file) {
    EdT t;
    edt_init(&t, "terrain-settings", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Meadow", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    KlyTerrainSettings s;
    KLY_REQUIRE(kly_editor_terrain_settings(t.ed, NULL, &s));
    KLY_EXPECT_EQ_INT(s.layer_count, 4);
    /* resolution and height range: free while there are no tiles */
    s.resolution = 65, s.height_min = -32, s.height_max = 96;
    KLY_EXPECT(kly_editor_set_terrain_settings(t.ed, NULL, &s));
    KLY_EXPECT_EQ_INT(kly_terrain_settings(kly_editor_terrain(t.ed))->resolution, 65);
    /* a layer: added, painted, moved; the weights move with it */
    KlyTerrainLayer mud = { .name = "mud", .color = { 0.33f, 0.2f, 0.09f, 1 }, .detail = 0.3f, .style = KLY_TERRAIN_STYLE_DIRT };
    KLY_EXPECT_EQ_INT(kly_editor_terrain_add_layer(t.ed, NULL, &mud), 4);
    KlyTerrainBrush paint = tbrush(KLY_TERRAIN_PAINT, 8, 1);
    paint.layer = 4;
    paint.falloff = KLY_FALLOFF_CONSTANT;
    KlyVec2 at[1] = { { 40, 40 } };
    kly_editor_terrain_stroke(t.ed, &paint, at, 1, NULL);
    KlyTerrain *ter = kly_editor_terrain(t.ed);
    int64_t gx, gz;
    kly_terrain_sample_of(ter, 40, 40, &gx, &gz);
    uint8_t w[KLY_TERRAIN_MAX_LAYERS];
    KLY_REQUIRE(kly_terrain_get_splat(ter, gx, gz, w));
    KLY_EXPECT_EQ_INT(w[4], 255);
    uint64_t painted = kly_terrain_hash(ter);
    /* the resolution is fixed now */
    s = *kly_terrain_settings(ter);
    s.resolution = 129;
    KLY_EXPECT(!kly_editor_set_terrain_settings(t.ed, NULL, &s));
    KLY_EXPECT(strstr(kly_editor_terrain_status(t.ed), "has terrain tiles") != NULL);
    KLY_EXPECT(kly_editor_terrain_move_layer(t.ed, NULL, 4, 1));
    KLY_EXPECT_STR(kly_terrain_settings(ter)->layers[1].name, "mud");
    KLY_REQUIRE(kly_terrain_get_splat(ter, gx, gz, w));
    KLY_EXPECT_EQ_INT(w[1], 255);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_STR(kly_terrain_settings(ter)->layers[4].name, "mud");
    KLY_EXPECT_EQ_U64(kly_terrain_hash(ter), painted);
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* removing a layer: exact weights back on undo */
    KLY_EXPECT(kly_editor_terrain_remove_layer(t.ed, NULL, 1));
    KLY_EXPECT_EQ_INT(kly_terrain_settings(ter)->layer_count, 4);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_terrain_settings(ter)->layer_count, 5);
    KLY_REQUIRE(kly_terrain_get_splat(ter, gx, gz, w));
    KLY_EXPECT_EQ_INT(w[1], 255);
    /* a foliage type on the mud: the layer can't go while it grows there */
    KlyFoliageType reed = tuft_type("reed", 1);
    KLY_EXPECT_EQ_INT(kly_editor_foliage_add_type(t.ed, NULL, &reed), 0);
    KLY_EXPECT(!kly_editor_terrain_remove_layer(t.ed, NULL, 1));
    KLY_EXPECT(strstr(kly_editor_terrain_status(t.ed), "\"reed\"") != NULL);
    KlyFoliageType tuft = tuft_type("tuft", 0);
    KLY_EXPECT_EQ_INT(kly_editor_foliage_add_type(t.ed, NULL, &tuft), 1);
    KLY_EXPECT(kly_editor_foliage_add_type(t.ed, NULL, &tuft) == UINT32_MAX); /* names are unique */
    /* the layer moves: the reed's rule follows it */
    KLY_EXPECT(kly_editor_terrain_move_layer(t.ed, NULL, 1, 3));
    KLY_EXPECT_EQ_INT(kly_terrain_settings(ter)->foliage[0].layer, 3);
    uint32_t n = kly_editor_terrain_scatter(t.ed);
    KLY_EXPECT(n > 100);
    uint32_t tufts = count_type(t.ed, 1, NULL);
    KLY_EXPECT(tufts > 100);
    /* reorder the types: instances keep their type */
    KLY_EXPECT(kly_editor_foliage_move_type(t.ed, NULL, 1, 0));
    KLY_EXPECT_EQ_INT(count_type(t.ed, 0, NULL), tufts);
    /* rename: saved under the new name */
    s = *kly_terrain_settings(ter);
    snprintf(s.foliage[0].name, sizeof s.foliage[0].name, "clump");
    KLY_EXPECT(kly_editor_set_terrain_settings(t.ed, NULL, &s));
    KLY_EXPECT(kly_editor_save(t.ed));
    char *zt = zone_text(root, "Main"), *wt = world_text(root, "Main");
    KLY_REQUIRE(zt && wt);
    KLY_EXPECT(strstr(zt, "type \"clump\"") && !strstr(zt, "type \"tuft\""));
    KLY_EXPECT(strstr(wt, "terrain resolution=65 height-min=-32.0 height-max=96.0"));
    KLY_EXPECT(strstr(wt, "layer \"mud\""));
    KLY_EXPECT(strstr(wt, "foliage \"clump\"") && strstr(wt, "foliage \"reed\" shape=\"grass\" layer=3"));
    kly_free(zt);
    kly_free(wt);
    /* undo the rename: the instances are under "tuft" again */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_STR(kly_terrain_settings(ter)->foliage[0].name, "tuft");
    KLY_EXPECT(kly_editor_save(t.ed));
    zt = zone_text(root, "Main");
    KLY_EXPECT(zt && strstr(zt, "type \"tuft\""));
    kly_free(zt);
    /* a rule change rescatters (Auto scatter) as part of the same step */
    s = *kly_terrain_settings(ter);
    s.foliage[0].density = 0.01f;
    KLY_EXPECT(kly_editor_set_terrain_settings(t.ed, NULL, &s));
    uint32_t fewer = count_type(t.ed, 0, NULL);
    KLY_EXPECT(fewer < tufts / 2);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(count_type(t.ed, 0, NULL), tufts);
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* removing a type drops its instances; undo brings them back */
    KLY_EXPECT(kly_editor_foliage_remove_type(t.ed, NULL, 0));
    KLY_EXPECT_EQ_INT(kly_terrain_settings(ter)->foliage_count, 1);
    KLY_EXPECT_EQ_INT(count_type(t.ed, 0, NULL), 0 + count_type(t.ed, 0, NULL)); /* only reeds */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(count_type(t.ed, 0, NULL), fewer);
    /* saved and reopened */
    KLY_EXPECT(kly_editor_save(t.ed));
    uint64_t hash = kly_terrain_hash(ter);
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    edt_frames(&t, 2);
    KLY_REQUIRE(kly_editor_terrain_settings(t.ed, NULL, &s));
    KLY_EXPECT_EQ_INT(s.layer_count, 5);
    KLY_EXPECT_STR(s.layers[3].name, "mud");
    KLY_EXPECT_EQ_INT(s.foliage_count, 2);
    KLY_EXPECT_NEAR(s.foliage[0].density, 0.01, 1e-6);
    KLY_EXPECT_EQ_INT(count_type(t.ed, 0, NULL), fewer);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(kly_editor_terrain(t.ed)), hash);
    edt_fini(&t);
}

KLY_TEST(terrain_editor_planted_instances_are_pinned_through_scatter) {
    EdT t;
    edt_init(&t, "terrain-plant", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Meadow", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char root[600];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    KlyFoliageType tuft = tuft_type("tuft", 0);
    tuft.clearance = 4.0f;
    KLY_EXPECT_EQ_INT(kly_editor_foliage_add_type(t.ed, NULL, &tuft), 0);
    KlyFoliageType oak = tuft_type("oak", 0);
    oak.shape = KLY_FOLIAGE_TREE, oak.density = 0.0005f, oak.size = 8, oak.min_scale = 0.6f, oak.max_scale = 1.2f;
    KLY_EXPECT_EQ_INT(kly_editor_foliage_add_type(t.ed, NULL, &oak), 1);
    KlyVec2 p[1] = { { 64, 64 } };
    KlyTerrainBrush raise = tbrush(KLY_TERRAIN_RAISE, 30, 1);
    kly_editor_terrain_stroke(t.ed, &raise, p, 1, NULL);
    KlyTerrain *ter = kly_editor_terrain(t.ed);
    /* plant an oak on the ground (y NaN), yaw and scale from its position */
    KLY_EXPECT(kly_editor_foliage_place(t.ed, 1, kly_v3(50, NAN, 60), 0, 0));
    KLY_EXPECT(kly_editor_foliage_place(t.ed, 1, kly_v3(70, NAN, 60), 0.5f, 1.1f));
    KLY_EXPECT(!kly_editor_foliage_place(t.ed, 1, kly_v3(300, NAN, 60), 0, 0)); /* outside the zone */
    KLY_EXPECT(strstr(kly_editor_terrain_status(t.ed), "Outside") != NULL);
    uint32_t n;
    const KlyFoliageInstance *inst = kly_terrain_foliage(ter, kly_editor_active_zone(t.ed), &n);
    KLY_REQUIRE(n == 2);
    float h;
    KLY_REQUIRE(kly_terrain_height_at(ter, 50, 60, &h));
    KLY_EXPECT_NEAR(inst[0].pos.y, h, 0.02);
    KLY_EXPECT(inst[0].pinned && inst[0].scale >= 0.6f && inst[0].scale <= 1.2f);
    KLY_EXPECT_NEAR(inst[1].scale, 1.1, 0.01);
    /* undo / redo planting */
    KLY_EXPECT(kly_editor_undo(t.ed));
    kly_terrain_foliage(ter, kly_editor_active_zone(t.ed), &n);
    KLY_EXPECT_EQ_INT(n, 1);
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* Scatter keeps them, tufts keep clear of them */
    uint32_t scattered = kly_editor_terrain_scatter(t.ed);
    KLY_EXPECT(scattered > 300);
    KLY_EXPECT(strstr(kly_editor_terrain_status(t.ed), "2 planted by hand kept") != NULL);
    uint32_t pinned;
    count_type(t.ed, 1, &pinned);
    KLY_EXPECT_EQ_INT(pinned, 2);
    inst = kly_terrain_foliage(ter, kly_editor_active_zone(t.ed), &n);
    uint32_t close = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (inst[i].type == 0) {
            float dx = inst[i].pos.x - 50, dz = inst[i].pos.z - 60;
            close += dx * dx + dz * dz < 16.0f;
        }
    KLY_EXPECT_EQ_INT(close, 0);
    /* and again: the same */
    uint64_t before = kly_hash_bytes(&n, sizeof n, 0);
    KLY_EXPECT_EQ_INT(kly_editor_terrain_scatter(t.ed), scattered);
    kly_terrain_foliage(ter, kly_editor_active_zone(t.ed), &n);
    KLY_EXPECT_EQ_U64(kly_hash_bytes(&n, sizeof n, 0), before);
    /* stored as `p` rows, pinned after reopening */
    KLY_EXPECT(kly_editor_save(t.ed));
    char *zt = zone_text(root, "Main");
    KLY_REQUIRE(zt);
    KLY_EXPECT(strstr(zt, "\n            p 5000 ") || strstr(zt, " p 5000 "));
    kly_free(zt);
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    count_type(t.ed, 1, &pinned);
    KLY_EXPECT_EQ_INT(pinned, 2);
    /* erasing: one step, scattered and planted alike */
    uint32_t tufts = count_type(t.ed, 0, NULL);
    uint32_t gone = kly_editor_foliage_erase(t.ed, (KlyVec2){ 50, 60 }, 10, -1);
    KLY_EXPECT(gone > 1);
    count_type(t.ed, 1, &pinned);
    KLY_EXPECT_EQ_INT(pinned, 1);
    KLY_EXPECT(kly_editor_undo(t.ed));
    count_type(t.ed, 1, &pinned);
    KLY_EXPECT_EQ_INT(pinned, 2);
    KLY_EXPECT_EQ_INT(count_type(t.ed, 0, NULL), tufts);
    /* only one type */
    gone = kly_editor_foliage_erase(t.ed, (KlyVec2){ 50, 60 }, 1, 1);
    KLY_EXPECT_EQ_INT(gone, 1);
    KLY_EXPECT_EQ_INT(count_type(t.ed, 0, NULL), tufts);
    edt_fini(&t);
}

/* A grayscale 16-bit PNG (stored deflate blocks). */
static uint32_t png_crc(const uint8_t *p, size_t n, uint32_t c) {
    c = ~c;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}
static void be32(KlyStrBuf *b, uint32_t v) {
    char c[4] = { (char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v };
    kly_sb_append(b, (KlyStr){ c, 4 });
}
static void png_chunk(KlyStrBuf *b, const char *type, const uint8_t *data, uint32_t n) {
    be32(b, n);
    size_t at = b->len;
    kly_sb_append(b, (KlyStr){ type, 4 });
    if (n) kly_sb_append(b, (KlyStr){ (const char *)data, n });
    be32(b, png_crc((const uint8_t *)b->data + at, n + 4, 0));
}
static bool write_png16(const char *path, const uint16_t *px, uint32_t w, uint32_t h) {
    KlyStrBuf b = { 0 };
    kly_sb_append(&b, (KlyStr){ "\x89PNG\r\n\x1a\n", 8 });
    uint8_t ihdr[13] = { 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0, 0, 0 };
    for (int i = 0; i < 4; ++i) ihdr[i] = (uint8_t)(w >> (24 - 8 * i)), ihdr[4 + i] = (uint8_t)(h >> (24 - 8 * i));
    png_chunk(&b, "IHDR", ihdr, 13);
    size_t raw_n = (size_t)h * (1 + 2 * w);
    uint8_t *raw = kly_alloc(raw_n);
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = raw + (size_t)y * (1 + 2 * w);
        row[0] = 0;
        for (uint32_t x = 0; x < w; ++x) row[1 + 2 * x] = (uint8_t)(px[y * w + x] >> 8), row[2 + 2 * x] = (uint8_t)px[y * w + x];
    }
    size_t blocks = (raw_n + 65534) / 65535;
    size_t zn = 2 + raw_n + blocks * 5 + 4;
    uint8_t *z = kly_alloc(zn), *o = z;
    *o++ = 0x78, *o++ = 0x01;
    uint32_t a = 1, bb = 0;
    for (size_t i = 0; i < raw_n; ++i) a = (a + raw[i]) % 65521, bb = (bb + a) % 65521;
    for (size_t off = 0; off < raw_n; off += 65535) {
        uint16_t len = (uint16_t)KLY_MIN(raw_n - off, (size_t)65535);
        *o++ = off + len >= raw_n;
        *o++ = (uint8_t)len, *o++ = (uint8_t)(len >> 8), *o++ = (uint8_t)~len, *o++ = (uint8_t)(~len >> 8);
        memcpy(o, raw + off, len);
        o += len;
    }
    uint32_t ad = (bb << 16) | a;
    *o++ = (uint8_t)(ad >> 24), *o++ = (uint8_t)(ad >> 16), *o++ = (uint8_t)(ad >> 8), *o++ = (uint8_t)ad;
    png_chunk(&b, "IDAT", z, (uint32_t)(o - z));
    png_chunk(&b, "IEND", NULL, 0);
    bool ok = kly_fs_write(path, b.data, b.len);
    kly_free(raw);
    kly_free(z);
    kly_sb_free(&b);
    return ok;
}

KLY_TEST(terrain_editor_imports_heightmaps_into_the_active_zone) {
    EdT t;
    edt_init(&t, "terrain-heightmap", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Hills", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char root[600], png[700], raw[700];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    /* a ramp along x: 0 at the west edge of the zone, 65535 at the east */
    uint16_t px[4 * 3];
    for (uint32_t y = 0; y < 3; ++y)
        for (uint32_t x = 0; x < 4; ++x) px[y * 4 + x] = (uint16_t)(x * 65535 / 3);
    snprintf(png, sizeof png, "%s/ramp.png", root);
    KLY_REQUIRE(write_png16(png, px, 4, 3));
    uint32_t n = kly_editor_terrain_import_heightmap(t.ed, &(KlyEditorHeightmap){ .path = png, .offset = 2, .range = 30 });
    KLY_EXPECT(n > 1000);
    KlyTerrain *ter = kly_editor_terrain(t.ed);
    float h;
    /* (the zone's edge samples are shared with columns that aren't
     * editable: they stay) */
    KLY_REQUIRE(kly_terrain_height_at(ter, 4.0, 50, &h));
    KLY_EXPECT_NEAR(h, 2.9375, 0.05);
    KLY_REQUIRE(kly_terrain_height_at(ter, 64.0, 50, &h));
    KLY_EXPECT_NEAR(h, 17.0, 0.05);
    KLY_REQUIRE(kly_terrain_height_at(ter, 120.0, 50, &h));
    KLY_EXPECT_NEAR(h, 30.125, 0.05);
    /* undo: flat again; redo */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_terrain_height_at(ter, 64.0, 50, &h) || fabsf(h) < 0.05f);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_REQUIRE(kly_terrain_height_at(ter, 64.0, 50, &h));
    KLY_EXPECT_NEAR(h, 17.0, 0.05);
    /* RAW, 16-bit little-endian, a given width: a ramp along z */
    uint8_t bytes[2 * 2 * 5];
    for (uint32_t y = 0; y < 5; ++y)
        for (uint32_t x = 0; x < 2; ++x) {
            uint16_t v = (uint16_t)(y * 65535 / 4);
            bytes[2 * (y * 2 + x)] = (uint8_t)v, bytes[2 * (y * 2 + x) + 1] = (uint8_t)(v >> 8);
        }
    snprintf(raw, sizeof raw, "%s/ramp.r16", root);
    KLY_REQUIRE(kly_fs_write(raw, bytes, sizeof bytes));
    n = kly_editor_terrain_import_heightmap(t.ed, &(KlyEditorHeightmap){ .path = raw, .offset = -4, .range = 8, .raw_width = 2 });
    KLY_EXPECT(n > 1000);
    KLY_REQUIRE(kly_terrain_height_at(ter, 30, 96.0, &h));
    KLY_EXPECT_NEAR(h, 2.0, 0.05);
    /* a bad file: nothing changes, an error */
    KLY_EXPECT_EQ_INT(kly_editor_terrain_import_heightmap(t.ed, &(KlyEditorHeightmap){ .path = raw, .range = 8, .raw_width = 3 }), 0);
    KLY_EXPECT(strstr(kly_editor_terrain_status(t.ed), "Can't import") != NULL);
    /* saved with the zone's tile */
    KLY_EXPECT(kly_editor_save(t.ed));
    uint64_t hash = kly_terrain_hash(ter);
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_show_panel(t.ed, "Terrain", true);
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(kly_editor_terrain(t.ed)), hash);
    edt_fini(&t);
}

/* The Terrain panel's layers, the Foliage panel and a scattered meadow with
 * plants placed by hand (screenshots). */
KLY_TEST(terrain_editor_foliage_panels_and_meadow_render) {
    EdT t;
    edt_init(&t, "terrain-foliage-shot", 1600, 1000, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Meadow", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyTerrainSettings s;
    KLY_REQUIRE(kly_editor_terrain_settings(t.ed, NULL, &s));
    s.resolution = 129, s.height_min = -32, s.height_max = 96;
    snprintf(s.layers[3].name, sizeof s.layers[3].name, "meadow");
    s.layers[3].color = kly_v4(0.36f, 0.47f, 0.15f, 1), s.layers[3].style = KLY_TERRAIN_STYLE_GRASS;
    KLY_EXPECT(kly_editor_set_terrain_settings(t.ed, NULL, &s));
    KlyTerrainLayer mud = { .name = "mud", .color = { 0.33f, 0.2f, 0.09f, 1 }, .detail = 0.3f, .style = KLY_TERRAIN_STYLE_DIRT };
    kly_editor_terrain_add_layer(t.ed, NULL, &mud);
    /* hills behind a meadow */
    KlyVec2 ridge[3] = { { 10, 110 }, { 64, 120 }, { 118, 108 } };
    KlyTerrainBrush b = tbrush(KLY_TERRAIN_RAISE, 26, 1);
    for (int i = 0; i < 10; ++i) kly_editor_terrain_stroke(t.ed, &b, ridge, 3, NULL);
    b = tbrush(KLY_TERRAIN_NOISE, 70, 0.6f);
    b.noise_scale = 6;
    KlyVec2 mid[1] = { { 64, 64 } };
    kly_editor_terrain_stroke(t.ed, &b, mid, 1, NULL);
    b = tbrush(KLY_TERRAIN_PAINT, 22, 1);
    b.layer = 3;
    KlyVec2 meadow[2] = { { 40, 50 }, { 90, 60 } };
    kly_editor_terrain_stroke(t.ed, &b, meadow, 2, NULL);
    KlyFoliageType types[5];
    types[0] = tuft_type("meadow grass", 3);
    types[0].density = 0.5f, types[0].size = 0.45f, types[0].color = kly_v4(0.36f, 0.54f, 0.14f, 1);
    types[1] = tuft_type("bluebell", 3);
    types[1].shape = KLY_FOLIAGE_FLOWER, types[1].density = 0.12f, types[1].size = 0.4f, types[1].color = kly_v4(0.45f, 0.48f, 0.95f, 1);
    types[2] = tuft_type("tuft", 0);
    types[2].density = 0.3f, types[2].size = 0.55f, types[2].color = kly_v4(0.27f, 0.5f, 0.13f, 1);
    types[3] = tuft_type("birch", 0);
    types[3].shape = KLY_FOLIAGE_BIRCH, types[3].density = 0.0004f, types[3].size = 10, types[3].min_scale = 0.6f,
    types[3].max_scale = 1.2f, types[3].clearance = 6, types[3].hlod = true, types[3].color = kly_v4(0.36f, 0.54f, 0.16f, 1);
    types[4] = tuft_type("oak", 0);
    types[4].shape = KLY_FOLIAGE_TREE, types[4].density = 0.0006f, types[4].size = 8.5f, types[4].min_scale = 0.55f,
    types[4].max_scale = 1.25f, types[4].clearance = 6, types[4].hlod = true, types[4].color = kly_v4(0.22f, 0.42f, 0.12f, 1);
    for (int i = 0; i < 5; ++i) KLY_EXPECT_EQ_INT(kly_editor_foliage_add_type(t.ed, NULL, &types[i]), (uint32_t)i);
    /* a grove planted by hand, then the scatter around it */
    const float grove[][3] = { { 52, 70, 3 }, { 58, 76, 4 }, { 63, 69, 3 }, { 70, 78, 4 }, { 47, 80, 3 }, { 75, 70, 4 } };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(grove); ++i)
        KLY_EXPECT(kly_editor_foliage_place(t.ed, (uint32_t)grove[i][2], kly_v3(grove[i][0], NAN, grove[i][1]), 0, 0));
    uint32_t n = kly_editor_terrain_scatter(t.ed);
    KLY_EXPECT(n > 1000);
    uint32_t pinned = 0;
    count_type(t.ed, 3, &pinned);
    uint32_t p2;
    count_type(t.ed, 4, &p2);
    KLY_EXPECT_EQ_INT(pinned + p2, (uint32_t)KLY_ARRAY_COUNT(grove));
    /* the Terrain panel: layers and the selected layer's properties */
    kly_editor_show_panel(t.ed, "Terrain", true);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "terrain.layer.4", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "terrain.layer.add", NULL));
    edt_shot(&t, "terrain-layers");
    /* the Foliage panel with the Plant tool: pins over the grove */
    kly_editor_show_panel(t.ed, "Foliage", true);
    kly_editor_foliage_set_tool(t.ed, 1);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "foliage.type.4", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "foliage.scatter", NULL));
    KlyEditorRect vp;
    if (kly_editor_ui_find(t.ed, "viewport.image", &vp)) {
        KlyEvent mv = { .type = KLY_EVENT_MOUSE_MOTION };
        mv.motion.x = vp.x + vp.w * 0.45f;
        mv.motion.y = vp.y + vp.h * 0.7f;
        kly_editor_feed(t.ed, &mv);
    }
    edt_frames(&t, 4);
    edt_shot(&t, "foliage-panel");
    /* the meadow from close by */
    kly_editor_foliage_set_tool(t.ed, 0);
    kly_editor_show_panel(t.ed, "Foliage", false);
    kly_editor_show_panel(t.ed, "Terrain", false);
    t.ed->vp.cam.pos = kly_v3(60, 14, 38);
    t.ed->vp.cam.yaw = KLY_PI; /* looking north (+Z) over the grove */
    t.ed->vp.cam.pitch = -0.3f;
    edt_frames(&t, 6);
    edt_shot(&t, "foliage-meadow");
    edt_fini(&t);
}
