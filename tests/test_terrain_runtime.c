/* Terrain in the running game: column tiles stream with their zones, each
 * resident tile is a heightfield in the world's physics (crates land on a
 * hill and fall through a hole, across a physics rebase), the simulation
 * stays deterministic, and the main view draws the terrain. */
#include "runtime_fixtures.h"
#include "shader_graph_fixtures.h"
#include "kly/assets.h"
#include "kly/material.h"
#include "kly/platform.h"
#include "kly/settings.h"
#include "kly/kdl.h"
#include "kly/terrain.h"
#include "kly/thread.h"

#include <math.h>
#include <stdlib.h>

#define CRATE_HILL 0x7e11a00000000001ull
#define CRATE_HOLE 0x7e11a00000000002ull

/* World "Outdoors" (64 x 32 x 64 m cells): zones at x = 0, 1 and a far
 * one at x = 6, terrain tiles under the first two (a hill in x = 0, a hole
 * in x = 1) and one crate above each. */
static void terrain_project(const char *root) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Terrain" });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors", .cell_size = { 64, 32, 64 }, .seed = 8 });
    int xs[3] = { 0, 1, 6 };
    for (int i = 0; i < 3; ++i) {
        KlyIVec3 c = kly_iv3(xs[i], 0, 0);
        KlyZoneKey k;
        KLY_CHECK(kly_world_zone_create(w, &c, 1, NULL, &k));
        if (i == 0) kly_project_set_start_zone(p, k);
    }
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 33;
    s.height_min = -64;
    s.height_max = 192;
    kly_terrain_settings_to_world(w, &s);
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .world = w, .root = root });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 1.0);
    kly_terrain_tile_create(t, kly_terrain_column(1, 0), 1.0);
    for (int i = 0; i < 10; ++i)
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 14, .strength = 1 }, 32, 32, NULL);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_HOLE, .falloff = KLY_FALLOFF_CONSTANT, .radius = 6, .strength = 1 }, 96, 32, NULL);
    KLY_CHECK(kly_terrain_save(t));
    kly_terrain_destroy(t);
    KLY_CHECK(kly_project_save(p, root));
    kly_project_destroy(p);
    const char *crate =
        "entity %llu {\n"
        "    KlyTransform { pos %.1f 12.0 32.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
        "    KlyRigidBody motion=2 friction=0.8 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0 allow_sleeping=#true\n"
        "    KlyCollider type=1 { half_extents 0.5 0.5 0.5 }\n"
        "}\n";
    char text[1024];
    snprintf(text, sizeof text, "zone \"x+0000.y+0000.z+0000\" world=\"Outdoors\"\n");
    size_t n = strlen(text);
    snprintf(text + n, sizeof text - n, crate, (unsigned long long)CRATE_HILL, 32.0);
    rf_write(root, "worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone", text);
    snprintf(text, sizeof text, "zone \"x+0001.y+0000.z+0000\" world=\"Outdoors\"\n");
    n = strlen(text);
    snprintf(text + n, sizeof text - n, crate, (unsigned long long)CRATE_HOLE, 32.0);
    rf_write(root, "worlds/Outdoors/zones/x+0001.y+0000.z+0000.kzone", text);
}

static float crate_y(KlyRuntime *rt, uint64_t guid) {
    KlyEntity e = rf_by_guid(rt, guid);
    const KlyTransform *t = e ? kly_get(kly_runtime_ecs(rt), e, KlyTransform) : NULL;
    return t ? t->pos.y : -1e9f;
}

KLY_TEST(terrain_runtime_streams_tiles_and_collides) {
    char root[512];
    terrain_project(rf_dir("terrain-rt", root, sizeof root));
    uint64_t digests[2];
    for (int run = 0; run < 2; ++run) {
        KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = run ? 2 : KLY_RUNTIME_NO_THREADS,
                                                               .settings_path = "" });
        KLY_REQUIRE(rt != NULL);
        KlyWorld *w = kly_runtime_world(rt, "Outdoors");
        KlyTerrain *t = kly_runtime_terrain(rt, w);
        KLY_REQUIRE(t != NULL);
        KLY_EXPECT_EQ_INT(kly_terrain_tile_count(t), 0);
        KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .pos = { 10, 20, 10 }, .no_body = true }));
        KLY_REQUIRE(kly_runtime_settle(rt, 0));
        /* both columns with a zone near the player are resident, with bodies */
        KLY_EXPECT_EQ_INT(kly_terrain_tile_count(t), 2);
        KLY_EXPECT_EQ_INT(kly_terrain_body_count(t), 2);
        float hill;
        KLY_REQUIRE(kly_terrain_height_at(t, 32, 32, &hill));
        KLY_EXPECT(hill > 5.0f);
        kly_runtime_run_ticks(rt, 240);
        float y0 = crate_y(rt, CRATE_HILL);
        KLY_EXPECT(y0 > hill - 0.6f && y0 < hill + 1.0f); /* resting on the hill top (zone-local == world here) */
        KLY_EXPECT(crate_y(rt, CRATE_HOLE) < -20.0f);     /* fell through the hole */
        KlyStateDigest d = { 0 };
        kly_runtime_digest(rt, KLY_DIGEST_ALL, &d);
        digests[run] = d.hash;
        kly_digest_free(&d);
        /* walk into the second zone: the physics origin rebases and the
         * crate on the hill stays put */
        KlyEcs *ecs = kly_runtime_ecs(rt);
        kly_get_mut(ecs, rf_by_guid(rt, KLY_RUNTIME_PLAYER_GUID), KlyTransform)->pos = kly_v3(90, 20, 10);
        kly_runtime_run_ticks(rt, 60);
        KlyZoneRef active;
        KLY_REQUIRE(kly_runtime_view_active(rt, 0, &active));
        KLY_EXPECT(active.anchor.x == 1);
        KLY_EXPECT_NEAR(crate_y(rt, CRATE_HILL), y0, 0.05);
        KLY_EXPECT_EQ_INT(kly_terrain_body_count(t), 2);
        kly_runtime_destroy(rt);
    }
    KLY_EXPECT_EQ_U64(digests[0], digests[1]);
}

KLY_TEST(terrain_runtime_draws_terrain_in_the_main_view) {
    char root[512];
    terrain_project(rf_dir("terrain-rt-render", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "", .renderer = true });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, terrain runtime render test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .pos = { 32, 14, 62 }, .no_body = true }));
    KLY_REQUIRE(kly_runtime_settle(rt, 0));
    kly_runtime_run_ticks(rt, 2);
    enum { W = 128, H = 72 };
    uint8_t *px = kly_alloc(W * H * 4);
    kly_runtime_wait_resident(rt); /* captures show what is loaded */
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    /* looking down -Z over the hill: the lower half is terrain, not sky */
    uint32_t ground = 0, n = 0;
    for (int y = H / 2 + 4; y < H; ++y)
        for (int x = 0; x < W; x += 2) {
            const uint8_t *p = &px[(y * W + x) * 4];
            ground += p[1] > p[2]; /* grass is greener than the blue sky */
            n++;
        }
    KLY_EXPECT(ground > n / 2);
    kly_free(px);
    kly_runtime_destroy(rt);
}

/* ---- Jac's Outdoors world (examples/jac, step 8) ---- */

/* Copies a directory tree (binary safe), skipping .klyto. */
static void copy_tree(const char *src, const char *dst) {
    kly_fs_mkdirs(dst);
    KlyPathList names = { 0 };
    if (!kly_fs_list(src, &names)) return;
    kly_vec_foreach(char *, n, &names) {
        if (strcmp(*n, ".klyto") == 0) continue;
        KlyStrBuf s = { 0 }, d = { 0 };
        kly_path_join(&s, src, *n);
        kly_path_join(&d, dst, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&s))) {
            copy_tree(kly_sb_cstr(&s), kly_sb_cstr(&d));
        } else {
            size_t len;
            char *data = kly_fs_read(kly_sb_cstr(&s), &len);
            KLY_CHECK(data && kly_fs_write(kly_sb_cstr(&d), data, len));
            kly_free(data);
        }
        kly_sb_free(&s);
        kly_sb_free(&d);
    }
    kly_fs_list_free(&names);
}

static void jac_copy(const char *name, char *root, size_t cap) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr repo = kly_path_dirname(tests);
    char src[512];
    snprintf(src, sizeof src, "%.*s%sexamples/jac", (int)repo.len, repo.ptr, repo.len ? "/" : "");
    copy_tree(src, rf_dir(name, root, cap));
}

KLY_TEST(terrain_runtime_jac_outdoors_has_terrain_under_every_zone) {
    char root[512];
    jac_copy("terrain-jac", root, sizeof root);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "", .renderer = true });
    KLY_REQUIRE(rt != NULL);
    KlyWorld *w = kly_runtime_world(rt, "Outdoors");
    KlyTerrain *t = kly_runtime_terrain(rt, w);
    KLY_REQUIRE(t != NULL);
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    KLY_EXPECT_EQ_INT(s->resolution, 65);
    KLY_EXPECT_EQ_INT(s->foliage_count, 15); /* fourteen built-in types, one from an art pack's model */
    /* stand in the Meadow: it and its eight Full neighbours bring every tile */
    KlyZoneKey meadow = kly_world_zone_at_cell(w, kly_iv3(0, 0, 0));
    KLY_EXPECT_STR(kly_world_zone_display_name(w, meadow), "Meadow");
    KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .zone = meadow, .pos = { 32, 1.6f, 60 }, .no_body = true }));
    KLY_REQUIRE(kly_runtime_settle(rt, 0));
    KLY_EXPECT_EQ_INT(kly_terrain_tile_count(t), 9);
    KLY_EXPECT_EQ_INT(kly_terrain_body_count(t), 9);
    /* every tile footprint is a zone footprint; the meadow is level, the rim hilly */
    for (uint32_t i = 0; i < kly_terrain_tile_count(t); ++i) {
        KlyTerrainColumn c = kly_terrain_tile_column(kly_terrain_tile_at(t, i));
        KLY_EXPECT(kly_world_zone_at_cell(w, kly_iv3(c.x, 0, c.z)) != 0);
    }
    float h;
    KLY_REQUIRE(kly_terrain_height_at(t, 32, 32, &h));
    KLY_EXPECT(fabsf(h) < 0.5f);
    KLY_REQUIRE(kly_terrain_height_at(t, -50, -50, &h));
    KLY_EXPECT(h > 6.0f);
    /* foliage came in with the zones' sections */
    uint32_t total = 0;
    for (uint32_t i = 0; i < kly_world_zone_count(w); ++i) {
        uint32_t n;
        kly_terrain_foliage(t, kly_world_zone_at(w, i), &n);
        KLY_EXPECT(n > 0);
        total += n;
    }
    KLY_EXPECT(total > 300);
    /* a crate dropped on the hillside comes to rest on it */
    KlyPhysicsWorld *pw = kly_runtime_physics_world(rt, w);
    KlyShape *box = kly_physics_shape_box(kly_runtime_physics(rt), kly_v3(0.5f, 0.5f, 0.5f));
    KlyBodyDesc bd = kly_physics_body_desc(box, KLY_MOTION_DYNAMIC);
    float hill;
    KLY_REQUIRE(kly_terrain_height_at(t, 90, 90, &hill));
    bd.position = kly_v3(90, hill + 4, 90); /* physics origin: the Meadow's anchor = world origin */
    bd.friction = 1.0f;
    KlyBodyId crate = kly_physics_body_create(pw, &bd);
    kly_runtime_run_ticks(rt, 240);
    KlyVec3 cp = kly_physics_body_position(pw, crate);
    float under;
    KLY_REQUIRE(kly_terrain_height_at(t, cp.x, cp.z, &under));
    KLY_EXPECT(cp.y > under && cp.y < under + 1.5f);
    kly_physics_shape_release(box);
    if (kly_runtime_renderer(rt)) {
        /* looking north over the meadow: terrain (or the pond's water) below
         * the horizon, never the sky through a hole */
        enum { W = 160, H = 90 };
        uint8_t *px = kly_alloc(W * H * 4);
        kly_runtime_wait_resident(rt); /* captures show what is loaded */
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
        uint32_t ground = 0, sky = 0;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const uint8_t *p = &px[(y * W + x) * 4];
                if (y > H / 2 + 6) ground += !(p[2] > p[0] + 40);
                if (y < 6) sky += p[2] > p[0] + 40;
            }
        if (ground <= (uint32_t)(W * (H / 2 - 6)) * 9 / 10)
            fprintf(stderr, "    note: %u ground pixels of %u below the horizon\n", ground, (uint32_t)(W * (H / 2 - 6)));
        KLY_EXPECT(ground > (uint32_t)(W * (H / 2 - 6)) * 9 / 10);
        KLY_EXPECT(sky > W * 3);
        const char *keep = getenv("KLY_EDITOR_SCREENSHOTS");
        if (keep && keep[0]) {
            /* raw RGBA dump for inspection; PNG writing lives in the editor */
            char path[600];
            snprintf(path, sizeof path, "%s/jac_outdoors_%dx%d.rgba", keep, W, H);
            kly_fs_mkdirs(keep);
            kly_fs_write(path, px, W * H * 4);
        }
        kly_free(px);
    }
    kly_runtime_destroy(rt);
}

/* The Meadow's groves and shore stones are pinned (planted by hand), so
 * rescattering the zone keeps them and gives the shipped Meadow back. */
KLY_TEST(terrain_runtime_jac_meadow_rescatter_keeps_its_plantings) {
    char root[512];
    jac_copy("terrain-jac-rescatter", root, sizeof root);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    KlyWorld *w = kly_runtime_world(rt, "Outdoors");
    KlyTerrain *t = kly_runtime_terrain(rt, w);
    KLY_REQUIRE(t != NULL);
    KlyZoneKey meadow = kly_world_zone_at_cell(w, kly_iv3(0, 0, 0));
    KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .zone = meadow, .pos = { 32, 1.6f, 60 }, .no_body = true }));
    KLY_REQUIRE(kly_runtime_settle(rt, 0));
    uint32_t n;
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, meadow, &n);
    KlyFoliageVec shipped = { 0 };
    uint32_t pinned = 0;
    for (uint32_t i = 0; i < n; ++i) {
        kly_vec_push(&shipped, inst[i]);
        pinned += inst[i].pinned;
    }
    KLY_EXPECT_EQ_INT(pinned, 38); /* the groves and the stones round the pond */
    kly_terrain_scatter_zone(t, meadow);
    inst = kly_terrain_foliage(t, meadow, &n);
    KLY_REQUIRE(n == shipped.len);
    /* as saved: the same section text (instances by type, quantised) */
    KlyKdlDoc a, b;
    kly_kdl_init(&a);
    kly_kdl_init(&b);
    kly_terrain_foliage_write(shipped.data, shipped.len, kly_terrain_settings(t), &a, NULL);
    kly_terrain_foliage_write(inst, n, kly_terrain_settings(t), &b, NULL);
    KlyStrBuf ta = { 0 }, tb = { 0 };
    kly_kdl_write(&a.root, &ta);
    kly_kdl_write(&b.root, &tb);
    KLY_EXPECT(ta.len > 1000);
    KLY_EXPECT_STR(kly_sb_cstr(&tb), kly_sb_cstr(&ta));
    kly_sb_free(&ta);
    kly_sb_free(&tb);
    kly_kdl_free(&a);
    kly_kdl_free(&b);
    kly_vec_free(&shipped);
    kly_runtime_destroy(rt);
}

/* ---- windowed: display settings through a real swapchain ------------------------
 * Needs a display (Xvfb in CI, a desktop on Windows); skips without one
 * unless KLY_TEST_REQUIRE_WINDOW is set, which turns every skip into a
 * failure so CI can't pass by not presenting. */

static bool window_required(void) {
    const char *req = getenv("KLY_TEST_REQUIRE_WINDOW");
    return req && req[0] && strcmp(req, "0") != 0;
}

static bool window_skip(const char *file, int line, const char *why) {
    if (window_required()) kly_test_fail(file, line, "%s", why);
    else fprintf(stderr, "    skip: %s\n", why);
    return false;
}

/* Windowed tests open real windows, so they only run when asked for:
 * KLY_TEST_WINDOWED=1 (xvfb-run locally) or KLY_TEST_REQUIRE_WINDOW (CI). A
 * plain test run on a desktop never pops up windows. */
static bool windowed_requested(void) {
    const char *w = getenv("KLY_TEST_WINDOWED"), *r = getenv("KLY_TEST_REQUIRE_WINDOW");
    return (w && w[0] && strcmp(w, "0") != 0) || (r && r[0] && strcmp(r, "0") != 0);
}

static bool have_display(void) {
    if (!windowed_requested()) return false;
    const char *headless = getenv("KLY_HEADLESS");
    if (headless && headless[0] && strcmp(headless, "0") != 0) return false;
#if defined(_WIN32) || defined(__APPLE__)
    return true;
#else
    const char *x = getenv("DISPLAY"), *wl = getenv("WAYLAND_DISPLAY");
    return (x && x[0]) || (wl && wl[0]);
#endif
}

static uint32_t present_frames(KlyPlatform *p, KlyRuntime *rt, int n) {
    uint32_t shown = 0;
    for (int i = 0; i < n; ++i) {
        kly_platform_pump(p);
        KlyEvent ev;
        while (kly_platform_poll_event(p, &ev)) {
        }
        kly_runtime_frame_boundary(rt);
        shown += kly_runtime_present(rt);
    }
    return shown;
}

static uint32_t pixels_differing(const uint8_t *a, const uint8_t *b, uint32_t n) {
    uint32_t d = 0;
    for (uint32_t i = 0; i < n; ++i)
        d += abs(a[i * 4] - b[i * 4]) + abs(a[i * 4 + 1] - b[i * 4 + 1]) + abs(a[i * 4 + 2] - b[i * 4 + 2]) > 24;
    return d;
}

/* display.window_mode switches the window (and the swapchain follows its
 * size), display.vsync changes the swapchain's present mode, and
 * render.foliage.density changes what a frame of the meadow shows. */
KLY_TEST(terrain_runtime_windowed_display_settings) {
    if (!have_display()) {
        window_skip(__FILE__, __LINE__, "no display (run under xvfb-run)");
        return;
    }
    KlyPlatform *p = kly_platform_create(&(KlyPlatformDesc){ .app_name = "kly-test-display" });
    if (!p || kly_platform_headless(p)) {
        window_skip(__FILE__, __LINE__, "no windowing backend");
        kly_platform_destroy(p);
        return;
    }
    KlyWindow *w = kly_window_create(p, &(KlyWindowDesc){ .title = "klytotech display settings", .width = 320, .height = 200,
                                                           .vulkan = true, .resizable = true });
    if (!w) {
        window_skip(__FILE__, __LINE__, "no window");
        kly_platform_destroy(p);
        return;
    }
    char root[512];
    jac_copy("windowed-display", root, sizeof root);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .window = w });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt) || !kly_runtime_render_stats(rt).swapchain) {
        window_skip(__FILE__, __LINE__, "no Vulkan device that presents to the window");
        kly_runtime_destroy(rt);
        kly_window_destroy(w);
        kly_platform_destroy(p);
        return;
    }
    KlyWorld *ow = kly_runtime_world(rt, "Outdoors");
    KlyZoneKey meadow = kly_world_zone_at_cell(ow, kly_iv3(0, 0, 0));
    KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .zone = meadow, .pos = { 32, 1.6f, 60 },
                                                               .no_body = true }));
    KLY_REQUIRE(kly_runtime_settle(rt, 0));
    KlySettings *set = kly_runtime_settings(rt);

    /* vsync: FIFO on, another present mode off (lavapipe offers IMMEDIATE
     * through X11; GDI presentation on Windows has FIFO only, and the
     * setting then keeps FIFO) */
    KLY_REQUIRE(kly_setting_set_bool(set, "display.vsync", true));
    KLY_EXPECT(present_frames(p, rt, 3) >= 2);
    KLY_EXPECT(kly_runtime_render_stats(rt).vsync);
    KLY_REQUIRE(kly_setting_set_bool(set, "display.vsync", false));
    KLY_EXPECT(present_frames(p, rt, 3) >= 2);
    if (kly_runtime_render_stats(rt).vsync_optional) {
        KLY_EXPECT(!kly_runtime_render_stats(rt).vsync);
    } else {
        fprintf(stderr, "    note: the surface presents with FIFO only; vsync stays on\n");
        KLY_EXPECT(kly_runtime_render_stats(rt).vsync);
    }
    KLY_REQUIRE(kly_setting_set_bool(set, "display.vsync", true));
    present_frames(p, rt, 2);
    KLY_EXPECT(kly_runtime_render_stats(rt).vsync);

    /* window mode: borderless full screen covers the display, windowed
     * comes back to the window's size; frames keep presenting */
    KLY_REQUIRE(kly_setting_set_enum(set, "display.window_mode", "windowed")); /* the default is borderless */
    KLY_EXPECT(present_frames(p, rt, 4) >= 2);
    KLY_EXPECT_EQ_INT(kly_window_mode(w), KLY_WINDOW_WINDOWED);
    KlyRuntimeRenderStats st = kly_runtime_render_stats(rt);
    int32_t pw, ph;
    kly_window_pixel_size(w, &pw, &ph);
    KLY_EXPECT_EQ_INT(st.present_width, pw);
    KLY_EXPECT_EQ_INT(st.present_height, ph);
    KLY_REQUIRE(kly_setting_set_enum(set, "display.window_mode", "borderless"));
    uint32_t shown = present_frames(p, rt, 6);
    KLY_EXPECT_EQ_INT(kly_window_mode(w), KLY_WINDOW_FULLSCREEN_BORDERLESS);
    st = kly_runtime_render_stats(rt);
    KLY_EXPECT(shown >= 3);
    if (kly_platform_display_lost(p)) {
        /* the display server dropped us (it shouldn't: WSLg full screen is
         * emulated); the process survives and tears down cleanly */
        KLY_EXPECT(!kly_platform_display_lost(p));
        kly_runtime_destroy(rt);
        kly_window_destroy(w);
        kly_platform_destroy(p);
        return;
    }
    /* the swapchain follows the window. Whether full screen resizes it is
     * the window manager's call: with one (tools/xvfb-test.sh starts one and
     * sets KLY_TEST_WM) the window covers the display; plain Xvfb has none
     * and keeps the window size */
    int32_t fw, fh;
    kly_window_pixel_size(w, &fw, &fh);
    KLY_EXPECT_EQ_INT(st.present_width, fw);
    KLY_EXPECT_EQ_INT(st.present_height, fh);
    const char *wm = getenv("KLY_TEST_WM");
    if (wm && wm[0]) {
        int32_t dw, dh, lw, lh;
        KLY_REQUIRE(kly_window_display_bounds(w, NULL, NULL, &dw, &dh));
        kly_window_size(w, &lw, &lh);
        KLY_EXPECT_EQ_INT(lw, dw);
        KLY_EXPECT_EQ_INT(lh, dh);
        KLY_EXPECT(fw > pw && fh > ph);
    } else if (fw == pw && fh == ph) {
        fprintf(stderr, "    note: full screen kept the window size (no window manager; see tools/xvfb-test.sh)\n");
    }
    KLY_REQUIRE(kly_setting_set_enum(set, "display.window_mode", "windowed"));
    shown = present_frames(p, rt, 6);
    KLY_EXPECT_EQ_INT(kly_window_mode(w), KLY_WINDOW_WINDOWED);
    st = kly_runtime_render_stats(rt);
    KLY_EXPECT(shown >= 3);
    KLY_EXPECT_EQ_INT(st.present_width, pw);
    KLY_EXPECT_EQ_INT(st.present_height, ph);

    /* foliage density: none, half and all of the meadow's foliage */
    enum { W = 160, H = 90 };
    uint8_t *px[3];
    const double density[3] = { 0, 0.5, 1 };
    for (int i = 0; i < 3; ++i) {
        px[i] = kly_alloc(W * H * 4);
        KLY_REQUIRE(kly_setting_set_float(set, "render.foliage.density", density[i]));
        kly_runtime_wait_resident(rt); /* captures show what is loaded */
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px[i]));
    }
    uint32_t half = pixels_differing(px[0], px[1], W * H), full = pixels_differing(px[0], px[2], W * H);
    KLY_EXPECT(half > 20);
    KLY_EXPECT(full > half);
    for (int i = 0; i < 3; ++i) kly_free(px[i]);
    kly_runtime_destroy(rt);
    kly_window_destroy(w);
    kly_platform_destroy(p);
}

/* ---- a lost display, reconnected in the same process ----
 * A child of its own process group starts a private Xvfb, presents the
 * runtime into a window there and kills the server: the platform reports
 * the loss, the runtime lets the window go (kly_runtime_set_window NULL),
 * the platform reconnects once a new Xvfb serves the same display, and the
 * runtime presents into a new window, with no validation errors. */
#if defined(__linux__)
#include "kly/rhi.h"
#include "xvfb_fixture.h"

#include <execinfo.h>
static int g_step;
static void crash_trace(int sig) {
    void *frames[64];
    int n = backtrace(frames, 64);
    fprintf(stderr, "    reconnect: signal %d after step %d\n", sig, g_step);
    backtrace_symbols_fd(frames, n, 2);
    _exit(120);
}
#define STEP(n) (g_step = (n))

static int reconnect_child(void) {
    signal(SIGSEGV, crash_trace);
    signal(SIGABRT, crash_trace);
    signal(SIGBUS, crash_trace);
    setpgid(0, 0);
    char display[32];
    bool missing = false;
    pid_t server = xvfb_start(NULL, display, sizeof display, &missing);
    if (server < 0) return missing ? 100 : 101;
    setenv("DISPLAY", display, 1);
    unsetenv("WAYLAND_DISPLAY");
    KlyPlatform *p = kly_platform_create(&(KlyPlatformDesc){ .app_name = "kly-test-reconnect" });
    if (!p || strcmp(kly_platform_video_driver(p), "x11") != 0) return 3;
    KlyWindowDesc wd = { .title = "reconnect", .width = 160, .height = 120, .vulkan = true };
    KlyWindow *w = kly_window_create(p, &wd);
    if (!w) return 4;
    char root[512];
    terrain_project(rf_dir("terrain-rt-reconnect", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .window = w });
    if (!rt) return 5;
    if (!kly_runtime_renderer(rt) || !kly_runtime_render_stats(rt).swapchain) return 102; /* can't present: skip */
    if (!kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .pos = { 32, 20, 32 }, .no_body = true })) return 6;
    kly_runtime_settle(rt, 0);
    if (present_frames(p, rt, 3) < 2) return 7;
    uint32_t before = kly_runtime_render_stats(rt).presented;
    STEP(1);
    xvfb_kill(server);
    bool quit = false;
    for (int i = 0; i < 200 && !quit; ++i) {
        kly_platform_pump(p);
        KlyEvent ev;
        while (kly_platform_poll_event(p, &ev)) quit |= ev.type == KLY_EVENT_QUIT;
        kly_runtime_present(rt); /* fails once the surface is gone; no crash */
        if (!quit) usleep(10000);
    }
    STEP(2);
    if (!quit || !kly_platform_display_lost(p)) return 8;
    if (!kly_runtime_set_window(rt, NULL) || kly_runtime_render_stats(rt).swapchain) return 9;
    STEP(3);
    kly_window_destroy(w);
    STEP(4);
    uint64_t tick = kly_runtime_tick_index(rt);
    pid_t server2 = xvfb_start(display, display, sizeof display, NULL);
    if (server2 < 0) return 10;
    bool back = false;
    for (int i = 0; i < 50 && !back; ++i) {
        back = kly_platform_reconnect(p);
        if (!back) usleep(20000);
    }
    STEP(5);
    int rc = back ? 0 : 11;
    KlyWindow *w2 = rc ? NULL : kly_window_create(p, &wd);
    if (!rc && !w2) rc = 12;
    if (!rc && !kly_runtime_set_window(rt, w2)) rc = 13;
    if (!rc && kly_runtime_tick_index(rt) != tick) rc = 14; /* the game was paused, not restarted */
    STEP(6);
    if (!rc && present_frames(p, rt, 4) < 3) rc = 15;
    STEP(7);
    if (!rc && kly_runtime_render_stats(rt).presented < before + 3) rc = 16;
    if (!rc && kly_rhi_validation_errors(kly_runtime_rhi(rt)) != 0) rc = 17;
    if (rc) fprintf(stderr, "    reconnect: failed at step %d\n", rc);
    kly_runtime_destroy(rt);
    kly_window_destroy(w2);
    kly_platform_destroy(p);
    xvfb_kill(server2);
    return rc;
}

KLY_TEST(terrain_runtime_windowed_reconnects_after_a_lost_display) {
    if (!windowed_requested()) return;
    pid_t child = fork();
    KLY_REQUIRE(child >= 0);
    if (child == 0) _exit(reconnect_child());
    int status = 0;
    waitpid(child, &status, 0);
    kill(-child, SIGKILL); /* servers a failed run left behind */
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (WIFSIGNALED(status)) fprintf(stderr, "    reconnect: child killed by signal %d\n", WTERMSIG(status));
    if (code == 100 || code == 102) {
        window_skip(__FILE__, __LINE__, code == 100 ? "Xvfb not found" : "no Vulkan device that presents to the window");
        return;
    }
    KLY_EXPECT_EQ_INT(code, 0);
}
#endif

/* ---- layer materials' static vertex offsets ---- */

#define CRATE_BUMP 0x7e11a00000000003ull

/* The terrain project with layer 0 drawn by the "bump" graph (0.5 m plus
 * noise times amp = 2, and an animated ripple) from a cooked .kmat. */
static void offset_project_ex(const char *root, bool texture) {
    kly_shader_graph_register_importers();
    SgEnv e = sg_env();
    KlyGraph *g = sg_graph_bump(&e, true, texture);
    char path[1024];
    snprintf(path, sizeof path, "%s/assets/materials", root);
    KLY_CHECK(kly_fs_mkdirs(path));
    if (texture) { /* the "mask" its static part samples: a black 4x4 TGA (uncompressed, 32-bit) */
        uint8_t tga[18 + 4 * 4 * 4] = { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 4, 0, 32, 8 };
        for (int i = 0; i < 16; i++) tga[18 + i * 4 + 3] = 255;
        snprintf(path, sizeof path, "%s/assets/materials/mask.tga", root);
        KLY_CHECK(kly_fs_write(path, tga, sizeof tga));
    }
    snprintf(path, sizeof path, "%s/assets/materials/bump.kgraph", root);
    KLY_CHECK(kly_graph_save_file(g, path));
    kly_graph_destroy(g);
    sg_env_free(&e);
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = root });
    KLY_CHECK(db);
    KlyMaterialFile m;
    kly_material_file_init(&m);
    m.shader = kly_assets_find(db, "materials/bump.kgraph");
    KLY_CHECK(m.shader);
    kly_material_file_set(&m, "amp", (float[]){ 2 }, 1);
    if (texture) {
        uint64_t mask = kly_assets_find(db, "materials/mask.tga");
        KLY_CHECK(mask);
        kly_material_file_set_texture(&m, "mask", mask);
    }
    KlyStrBuf text = { 0 };
    kly_material_file_write(&m, &text);
    snprintf(path, sizeof path, "%s/assets/materials/bump.kmat", root);
    KLY_CHECK(kly_fs_write(path, text.data, text.len));
    kly_sb_free(&text);
    kly_material_file_free(&m);
    kly_assets_scan(db);
    uint64_t kmat = kly_assets_find(db, "materials/bump.kmat");
    KLY_CHECK(kmat);
    kly_assets_close(db);
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Bumps" });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors", .cell_size = { 64, 32, 64 }, .seed = 8 });
    KlyIVec3 c = kly_iv3(0, 0, 0);
    KlyZoneKey k;
    KLY_CHECK(kly_world_zone_create(w, &c, 1, NULL, &k));
    kly_project_set_start_zone(p, k);
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 33;
    s.height_min = -64;
    s.height_max = 192;
    s.layers[0].material = kmat;
    kly_terrain_settings_to_world(w, &s);
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .world = w, .root = root });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 1.0);
    KLY_CHECK(kly_terrain_save(t));
    kly_terrain_destroy(t);
    KLY_CHECK(kly_project_save(p, root));
    kly_project_destroy(p);
    const char *crate = "zone \"x+0000.y+0000.z+0000\" world=\"Outdoors\"\n"
                        "entity %llu {\n"
                        "    KlyTransform { pos 21.0 12.0 37.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                        "    KlyRigidBody motion=2 friction=0.8 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0 allow_sleeping=#true\n"
                        "    KlyCollider type=1 { half_extents 0.5 0.5 0.5 }\n"
                        "}\n";
    char zt[1024];
    snprintf(zt, sizeof zt, crate, (unsigned long long)CRATE_BUMP);
    rf_write(root, "worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone", zt);
}

static void offset_project(const char *root) { offset_project_ex(root, false); }

/* Physics collides with the static part of the layer material's offset
 * (evaluated on the CPU from the cooked graph), not the animated ripple,
 * identically on one and four workers. */
KLY_TEST(terrain_runtime_physics_follows_static_vertex_offsets) {
    char root[512];
    offset_project(rf_dir("terrain-rt-offsets", root, sizeof root));
    uint64_t digests[2], rays[2];
    for (int run = 0; run < 2; ++run) {
        KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = run ? 4 : KLY_RUNTIME_NO_THREADS,
                                                               .settings_path = "", .cook_assets = true });
        KLY_REQUIRE(rt != NULL);
        KlyWorld *w = kly_runtime_world(rt, "Outdoors");
        KlyTerrain *t = kly_runtime_terrain(rt, w);
        KLY_REQUIRE(t != NULL);
        KLY_EXPECT_EQ_INT(kly_terrain_offsets_layers(kly_terrain_offsets(t)), 1);
        KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .pos = { 10, 20, 10 }, .no_body = true }));
        KLY_REQUIRE(kly_runtime_settle(rt, 0));
        KLY_EXPECT_EQ_INT(kly_terrain_body_count(t), 1);
        KlyPhysicsWorld *pw = kly_runtime_physics_world(rt, w);
        KLY_REQUIRE(pw != NULL);
        /* rays hit 0.5 .. 2.5 m above the sculpted ground, on the surface */
        float ys[2][121];
        for (int pass = 0; pass < 2; ++pass) {
            uint32_t off_surface = 0, out_of_range = 0, i = 0;
            for (int gz = 0; gz < 11; ++gz)
                for (int gx = 0; gx < 11; ++gx, ++i) {
                    float x = 1.1f + (float)gx * 6.1f, z = 0.9f + (float)gz * 6.2f, raw, surf;
                    KLY_REQUIRE(kly_terrain_sculpted_height_at(t, x, z, &raw) && kly_terrain_surface_height_at(t, x, z, &surf));
                    KlyRayHit rh;
                    KLY_REQUIRE(kly_physics_raycast(pw, kly_v3(x, 50, z), kly_v3(0, -100, 0), NULL, &rh));
                    ys[pass][i] = rh.point.y;
                    off_surface += fabsf(rh.point.y - surf) > 1e-2f; /* Jolt's 8-bit block samples */
                    out_of_range += surf - raw < 0.5f - 1e-3f || surf - raw > 2.5f + 1e-3f;
                }
            KLY_EXPECT_EQ_INT(off_surface, 0);
            KLY_EXPECT_EQ_INT(out_of_range, 0);
            /* the animated ripple never reaches physics: the same surface later */
            if (!pass) kly_runtime_run_ticks(rt, 240);
        }
        KLY_EXPECT(memcmp(ys[0], ys[1], sizeof ys[0]) == 0);
        rays[run] = kly_hash_bytes(ys[0], sizeof ys[0], 0);
        /* the crate came to rest on the offset surface */
        float under;
        float cy = crate_y(rt, CRATE_BUMP);
        KLY_REQUIRE(kly_terrain_surface_height_at(t, 21, 37, &under));
        KLY_EXPECT(cy > under && cy < under + 1.0f);
        KlyStateDigest d = { 0 };
        kly_runtime_digest(rt, KLY_DIGEST_ALL, &d);
        digests[run] = d.hash;
        kly_digest_free(&d);
        kly_runtime_destroy(rt);
    }
    KLY_EXPECT_EQ_U64(rays[0], rays[1]);
    KLY_EXPECT_EQ_U64(digests[0], digests[1]);
}

/* Hot reload: an edited layer material (the .kmat's amp 2 -> 4) recooks;
 * its static offsets reach physics at the start of a tick (never inside
 * one): the bodies are rebuilt and rays hit the new surface, which is
 * what kly_terrain_height_at reports too. */
KLY_TEST(terrain_runtime_hot_reload_moves_physics_to_new_static_offsets) {
    char root[512];
    offset_project(rf_dir("terrain-rt-offsets-reload", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .cook_assets = true, .hot_reload = true });
    KLY_REQUIRE(rt != NULL);
    KlyWorld *w = kly_runtime_world(rt, "Outdoors");
    KlyTerrain *t = kly_runtime_terrain(rt, w);
    KLY_REQUIRE(t != NULL);
    KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .pos = { 10, 20, 10 }, .no_body = true }));
    KLY_REQUIRE(kly_runtime_settle(rt, 0));
    KlyPhysicsWorld *pw = kly_runtime_physics_world(rt, w);
    KLY_REQUIRE(pw != NULL);
    uint64_t key0 = kly_terrain_offsets_key(kly_terrain_offsets(t));
    float lift[2] = { 0, 0 };
    for (int pass = 0; pass < 2; ++pass) {
        if (pass) {
            KlyAssetDb *db = kly_runtime_assets(rt);
            KlyMaterialFile m;
            kly_material_file_init(&m);
            m.shader = kly_assets_find(db, "materials/bump.kgraph");
            kly_material_file_set(&m, "amp", (float[]){ 4 }, 1);
            KlyStrBuf text = { 0 };
            kly_material_file_write(&m, &text);
            char path[1024];
            snprintf(path, sizeof path, "%s/assets/materials/bump.kmat", root);
            kly_thread_sleep_ms(1100); /* a new mtime */
            KLY_REQUIRE(kly_fs_write(path, text.data, text.len));
            kly_sb_free(&text);
            kly_material_file_free(&m);
            for (int i = 0; i < 400 && kly_terrain_offsets_key(kly_terrain_offsets(t)) == key0; ++i) {
                kly_runtime_poll_assets(rt);
                kly_assets_wait(db);
                kly_runtime_tick(rt);
            }
            KLY_EXPECT(kly_terrain_offsets_key(kly_terrain_offsets(t)) != key0);
            kly_runtime_tick(rt);
        }
        uint32_t off_surface = 0;
        for (int gz = 0; gz < 6; ++gz)
            for (int gx = 0; gx < 6; ++gx) {
                float x = 3.1f + (float)gx * 10.1f, z = 2.9f + (float)gz * 10.2f, raw, surf;
                KLY_REQUIRE(kly_terrain_sculpted_height_at(t, x, z, &raw) && kly_terrain_height_at(t, x, z, &surf));
                KlyRayHit rh;
                KLY_REQUIRE(kly_physics_raycast(pw, kly_v3(x, 50, z), kly_v3(0, -100, 0), NULL, &rh));
                off_surface += fabsf(rh.point.y - surf) > 1e-2f;
                lift[pass] += surf - raw;
            }
        KLY_EXPECT_EQ_INT(off_surface, 0);
    }
    fprintf(stderr, "    hot reload: mean lift %.3f -> %.3f m\n", (double)(lift[0] / 36), (double)(lift[1] / 36));
    KLY_EXPECT(lift[1] > lift[0] + 36 * 0.05f); /* twice the noise */
    kly_runtime_destroy(rt);
}

/* A texture in the static part is sampled on the CPU from the cooked
 * image: the mask is black, so the noise is masked out and every sample
 * is lifted by exactly the 0.5 m constant, drawn and collided alike. */
KLY_TEST(terrain_runtime_static_offsets_sample_cooked_textures) {
    char root[512];
    offset_project_ex(rf_dir("terrain-rt-offsets-tex", root, sizeof root), true);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    KlyTerrain *t = kly_runtime_terrain(rt, kly_runtime_world(rt, "Outdoors"));
    KLY_REQUIRE(t != NULL);
    KLY_EXPECT_EQ_INT(kly_terrain_offsets_layers(kly_terrain_offsets(t)), 1);
    KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .pos = { 10, 20, 10 }, .no_body = true }));
    KLY_REQUIRE(kly_runtime_settle(rt, 0));
    uint32_t off = 0, n = 0;
    for (int gz = 0; gz < 8; ++gz)
        for (int gx = 0; gx < 8; ++gx, ++n) {
            float x = 2.0f + (float)gx * 8.0f, z = 2.0f + (float)gz * 8.0f, raw, surf;
            KLY_REQUIRE(kly_terrain_sculpted_height_at(t, x, z, &raw) && kly_terrain_height_at(t, x, z, &surf));
            off += fabsf((surf - raw) - 0.5f) > 1e-4f;
        }
    KLY_EXPECT_EQ_INT(off, 0);
    kly_runtime_destroy(rt);
}
