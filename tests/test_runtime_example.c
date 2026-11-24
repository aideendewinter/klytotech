/* The example project (examples/jac): it is up to date with its generator,
 * loads and plays headless, and renders on a Vulkan device when there is
 * one (lavapipe in CI). */
#include "runtime_fixtures.h"

#include "../examples/jac/gen_jac.c"

/* examples/jac next to this file's tests/ directory. */
static void example_dir(char *buf, size_t cap) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr root = kly_path_dirname(tests);
    snprintf(buf, cap, "%.*s%sexamples/jac", (int)root.len, root.ptr, root.len ? "/" : "");
}

typedef KlyVec(char *) NameList;

/* Relative paths of every file under dir (sorted walk), skipping .klyto. */
static void list_files(const char *dir, const char *rel, NameList *out) {
    KlyStrBuf full = { 0 };
    kly_path_join(&full, dir, rel);
    KlyPathList names = { 0 };
    if (kly_fs_list(kly_sb_cstr(&full), &names)) {
        kly_vec_foreach(char *, n, &names) {
            if (strcmp(*n, ".klyto") == 0) continue;
            KlyStrBuf r = { 0 }, f = { 0 };
            if (rel[0]) kly_path_join(&r, rel, *n);
            else kly_sb_append_c(&r, *n);
            kly_path_join(&f, dir, kly_sb_cstr(&r));
            if (kly_fs_is_dir(kly_sb_cstr(&f))) list_files(dir, kly_sb_cstr(&r), out);
            else kly_vec_push(out, kly_strdup(kly_sb_cstr(&r)));
            kly_sb_free(&r);
            kly_sb_free(&f);
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&full);
}

static void free_list(NameList *l) {
    kly_vec_foreach(char *, n, l) kly_free(*n);
    kly_vec_free(l);
}

static char *read_rel(const char *dir, const char *rel, size_t *size) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, dir, rel);
    char *d = kly_fs_read(kly_sb_cstr(&p), size);
    kly_sb_free(&p);
    return d;
}

static void copy_example(const char *dst) {
    char src[512];
    example_dir(src, sizeof src);
    NameList files = { 0 };
    list_files(src, "", &files);
    KLY_CHECK(files.len > 0);
    kly_vec_foreach(char *, f, &files) {
        size_t n;
        char *d = read_rel(src, *f, &n);
        KLY_CHECK(d);
        rf_write(dst, *f, d);
        kly_free(d);
    }
    free_list(&files);
}

KLY_TEST(example_matches_its_generator) {
    char src[512], out[512];
    example_dir(src, sizeof src);
    rf_dir("jac-regen", out, sizeof out);
    KLY_REQUIRE(kly_example_jac_generate(out));
    NameList want = { 0 }, have = { 0 };
    list_files(out, "", &want);
    list_files(src, "", &have);
    uint32_t i = 0, j = 0, differ = 0;
    while (i < want.len || j < have.len) {
        int c = i == want.len ? 1 : j == have.len ? -1 : strcmp(want.data[i], have.data[j]);
        if (c == 0 && strcmp(want.data[i], "gen_jac.c") != 0) {
            size_t a, b;
            char *x = read_rel(out, want.data[i], &a), *y = read_rel(src, have.data[j], &b);
            if (!x || !y || a != b || memcmp(x, y, a) != 0) {
                fprintf(stderr, "    %s differs: run klyto-example-jac examples/jac\n", want.data[i]);
                differ++;
            }
            kly_free(x);
            kly_free(y);
        } else if (c < 0) {
            fprintf(stderr, "    missing %s\n", want.data[i]);
            differ++;
        } else if (c > 0 && strcmp(have.data[j], "gen_jac.c") != 0) {
            fprintf(stderr, "    extra %s\n", have.data[j]);
            differ++;
        }
        if (c <= 0) i++;
        if (c >= 0) j++;
    }
    KLY_EXPECT_EQ_INT(differ, 0);
    KLY_EXPECT(want.len > 40);
    free_list(&want);
    free_list(&have);
}

static uint32_t count_tile(const KlyTileGrid *g, const KlyTileset *ts, const char *name, uint32_t layer) {
    int32_t t = kly_tileset_find_tile(ts, name);
    KlyCellBox b;
    if (t < 0 || !kly_tile_grid_bounds(g, &b)) return 0;
    uint32_t n = 0;
    for (int32_t y = b.min[1]; y < b.max[1]; ++y)
        for (int32_t z = b.min[2]; z < b.max[2]; ++z)
            for (int32_t x = b.min[0]; x < b.max[0]; ++x) n += kly_tile_grid_get(g, x, y, z, layer).tile == (uint16_t)t;
    return n;
}

KLY_TEST(example_plays_headless_from_the_entrance_hall_into_the_gallery) {
    char root[512];
    copy_example(rf_dir("jac-play", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    KLY_EXPECT_STR(kly_project_name(kly_runtime_project(rt)), "Jac's First Session");
    KlyWorld *main_w = kly_runtime_world(rt, "Main"), *out_w = kly_runtime_world(rt, "Outdoors");
    KLY_REQUIRE(main_w && out_w);
    KLY_EXPECT_EQ_INT(kly_world_zone_count(out_w), 9);
    KlyEntity player = kly_runtime_new_game(rt);
    KLY_REQUIRE(player != 0);
    KlyZoneRef active;
    KLY_REQUIRE(kly_runtime_view_active(rt, 0, &active));
    KLY_EXPECT_STR(kly_world_zone_display_name(main_w, active.key), "Entrance Hall");
    /* at player_start */
    const KlyTransform *t = kly_get(kly_runtime_ecs(rt), player, KlyTransform);
    KLY_EXPECT(t->pos.x == 17.0f && t->pos.z == 17.0f);
    /* the painted rooms are in the world's tile grid, doors in their walls */
    const KlyTileset *ts = kly_runtime_tileset(rt, "interior");
    KlyTileGrid *g = kly_runtime_tiles(rt, main_w);
    KLY_REQUIRE(ts && g);
    KLY_EXPECT(kly_tile_grid_count(g) > 100);
    KLY_EXPECT(count_tile(g, ts, "wall_door", KLY_TILE_LAYER_STRUCTURE) >= 2);
    KLY_EXPECT(count_tile(g, ts, "door", KLY_TILE_LAYER_OPENING) >= 2);
    KLY_EXPECT(rf_by_guid(rt, 5352135737868780034ull) != 0); /* the crate */
    /* walk east through the door into the Gallery */
    rf_key(rt, KLY_KEY_D, true);
    kly_runtime_run_ticks(rt, 300);
    KLY_REQUIRE(kly_runtime_view_active(rt, 0, &active));
    KLY_EXPECT_STR(kly_world_zone_display_name(main_w, active.key), "Gallery");
    KLY_EXPECT(kly_runtime_settled(rt));
    kly_runtime_destroy(rt);
}

KLY_TEST(example_renders_offscreen) {
    char root[512];
    copy_example(rf_dir("jac-render", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, example render test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KLY_REQUIRE(kly_runtime_new_game(rt));
    /* look along +X from the hall towards the gallery door */
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), -KLY_PI * 0.5f);
    kly_runtime_run_ticks(rt, 30);
    KlyRuntimeRenderStats st = kly_runtime_render_stats(rt);
    KLY_EXPECT(st.gpu_zones >= 2); /* hall and gallery cooked and uploaded */
    enum { W = 160, H = 90 };
    uint8_t *px = kly_alloc(W * H * 4);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    /* Walls fill the view (the clear colour is sky blue). */
    uint32_t sky = 0;
    for (uint32_t i = 0; i < W * H; ++i) {
        const uint8_t *p = &px[i * 4];
        if (p[2] > p[0] + 40 && p[2] > 150) sky++;
    }
    KLY_EXPECT(sky < W * H / 4);
    const uint8_t *c = &px[((H / 2) * W + W / 2) * 4];
    /* the far wall (in shade) in the middle, the wooden floor below */
    KLY_EXPECT(c[0] > 10 && c[0] >= c[2]);
    const uint8_t *f = &px[((H - 4) * W + W / 2) * 4];
    KLY_EXPECT(f[0] > 60 && f[0] > f[2] + 30);
    kly_free(px);
    KLY_EXPECT(st.hlod_baked > 0); /* far zones baked in the background */
    kly_runtime_destroy(rt);
}
