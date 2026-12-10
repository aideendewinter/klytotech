/* The example project (examples/jac): it is up to date with its generator,
 * loads and plays headless, and renders on a Vulkan device when there is
 * one (lavapipe in CI). */
#include "runtime_fixtures.h"
#include "kly/anim.h"
#include "kly/anim_graph.h"
#include "kly/material.h"

#include "kly/stream.h"
#include "kly/thread.h"
#include "kly/timeline.h"

#include <stdlib.h>

#include "../examples/jac/gen_jac.c"

/* Renders until the textures in view are on the GPU: with texture
 * streaming a texture samples as its material's constant (white) until its
 * first mips land, which takes a frame to ask for them and a loader thread
 * to copy them. kly_renderer_wait_textures makes each streaming step take
 * a fixed number of frames, so this counts frames instead of sleeping: a
 * frame asks, the next copies, the one after publishes, and mips coarse
 * to fine repeat that until nothing more is asked for. */
static void render_textured(KlyRuntime *rt, uint32_t w, uint32_t h, uint8_t *px) {
    KlyRenderer *r = kly_runtime_renderer(rt);
    bool ready = false;
    for (int i = 0; i < 64 && !ready; ++i) {
        kly_runtime_wait_resident(rt);
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, w, h, px));
        kly_renderer_wait_textures(r);
        uint64_t resident, uploading;
        kly_renderer_texture_memory(r, &resident, &uploading);
        ready = i >= 3 && uploading == 0 && resident > 0;
    }
    KLY_EXPECT(ready);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, w, h, px));
}

KLY_TEST(example_matches_its_generator) {
    char src[512], out[512];
    rf_example_dir(src, sizeof src);
    rf_dir("jac-regen", out, sizeof out);
    /* KLY_EXAMPLE_REGEN=1 rewrites examples/jac first (what klyto-example-jac does) */
    const char *regen = getenv("KLY_EXAMPLE_REGEN");
    if (regen && regen[0] == '1') KLY_REQUIRE(kly_example_jac_generate(src));
    KLY_REQUIRE(kly_example_jac_generate(out));
    RfNameList want = { 0 }, have = { 0 };
    rf_list_files(out, "", &want);
    rf_list_files(src, "", &have);
    /* the shipped shader cache is compiled with slangc: without one the
     * generator leaves it out (and the committed one isn't checked) */
    bool shaders = kly_shader_graph_slangc_available();
    uint32_t i = 0, j = 0, differ = 0;
    while (i < want.len || j < have.len) {
        /* the scripts (scripts/) and any game module sources (src/) are
         * written by hand, not generated; the art packs are fetched (zig
         * build example-assets), not generated */
        if (j < have.len && (strncmp(have.data[j], "src/", 4) == 0 || strncmp(have.data[j], "scripts/", 8) == 0 || strncmp(have.data[j], RF_EXAMPLE_ART, strlen(RF_EXAMPLE_ART)) == 0 ||
                             (!shaders && strncmp(have.data[j], "shaders/compiled/", 17) == 0))) {
            j++;
            continue;
        }
        int c = i == want.len ? 1 : j == have.len ? -1 : strcmp(want.data[i], have.data[j]);
        if (c == 0 && strcmp(want.data[i], "gen_jac.c") != 0) {
            size_t a, b;
            char *x = rf_read_rel(out, want.data[i], &a), *y = rf_read_rel(src, have.data[j], &b);
            if (!x || !y || a != b || memcmp(x, y, a) != 0) {
                fprintf(stderr, "    %s differs: run klyto-example-jac examples/jac%s\n", want.data[i],
                        strncmp(want.data[i], "shaders/", 8) == 0 ? " (the material contract changed?)" : "");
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
    rf_free_list(&want);
    rf_free_list(&have);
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
    rf_copy_example(rf_dir("jac-play", root, sizeof root));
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

/* Frames after a load are the uninterrupted run's, pixel for pixel
 * (lavapipe): mid-intro (the camera track on the main camera's brain, the
 * greeter waving), the frame drawn between the load and its first tick
 * (half a tick accumulated) and the frame after that tick. Each runtime's
 * renderer draws its first frames here, so presentation history the
 * renderer keeps (temporal AA, exposure) starts alike in both. */
static void load_frames(KlyRuntime *rt, uint32_t w, uint32_t h, uint8_t *px0, uint8_t *px1) {
    double dt = (double)kly_runtime_dt(rt);
    kly_runtime_frame(rt, dt * 0.5); /* no tick: alpha 0.5 */
    kly_runtime_wait_shaders(rt);
    kly_runtime_wait_resident(rt);
    KLY_EXPECT(kly_runtime_render_offscreen(rt, w, h, px0));
    kly_runtime_frame(rt, dt); /* one tick, alpha 0.5 again */
    kly_runtime_wait_resident(rt);
    KLY_EXPECT(kly_runtime_render_offscreen(rt, w, h, px1));
}

KLY_TEST_SLOW(example_frames_after_a_load_match_the_uninterrupted_run) {
    char root[512];
    rf_copy_example(rf_dir("jac-load-frames", root, sizeof root));
    KlyRuntimeDesc desc = { .project_path = root, .workers = 2, .settings_path = "", .renderer = true, .cook_assets = true };
    KlyRuntime *a = kly_runtime_create(&desc);
    KLY_REQUIRE(a != NULL);
    if (!kly_runtime_renderer(a)) {
        fprintf(stderr, "    note: no Vulkan device, load frames test skipped\n");
        kly_runtime_destroy(a);
        return;
    }
    KLY_REQUIRE(kly_runtime_new_game(a));
    kly_runtime_run_ticks(a, 40);
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    enum { W = 160, H = 90 };
    uint8_t *want0 = kly_alloc(W * H * 4), *want1 = kly_alloc(W * H * 4), *got0 = kly_alloc(W * H * 4),
            *got1 = kly_alloc(W * H * 4);
    load_frames(a, W, H, want0, want1);
    kly_runtime_destroy(a);
    KlyRuntime *b = kly_runtime_create(&desc);
    KLY_REQUIRE(b != NULL);
    KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL));
    load_frames(b, W, H, got0, got1);
    uint32_t d0 = 0, d1 = 0;
    for (uint32_t i = 0; i < W * H * 4; i++) d0 += want0[i] != got0[i], d1 += want1[i] != got1[i];
    fprintf(stderr, "    frames after the load: %u and %u bytes differ\n", d0, d1);
    KLY_EXPECT_EQ_INT(d0, 0);
    KLY_EXPECT_EQ_INT(d1, 0);
    kly_runtime_destroy(b);
    kly_free(want0);
    kly_free(want1);
    kly_free(got0);
    kly_free(got1);
    kly_bin_free(&save);
}

KLY_TEST(example_renders_offscreen) {
    char root[512];
    rf_copy_example(rf_dir("jac-render", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, example render test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KLY_REQUIRE(kly_runtime_new_game(rt));
    /* Settled although HLOD parents still wait for their children's GPU
     * bakes (those run in ticks): presentation doesn't hold a settle, so a
     * save or a load here settles like a headless one. */
    KLY_EXPECT(kly_runtime_settled(rt));
    KLY_EXPECT(kly_runtime_settle(rt, 3));
    /* look along +X from the hall towards the gallery door */
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), -KLY_PI * 0.5f);
    kly_runtime_run_ticks(rt, 30);
    KlyRuntimeRenderStats st = kly_runtime_render_stats(rt);
    KLY_EXPECT(st.gpu_zones >= 2); /* hall and gallery cooked and uploaded */
    enum { W = 160, H = 90 };
    uint8_t *px = kly_alloc(W * H * 4);
    render_textured(rt, W, H, px);
    const char *shots = getenv("KLY_TEST_SHOTS");
    if (shots) {
        char path[700];
        snprintf(path, sizeof path, "%s/example_render.ppm", shots);
        FILE *fp = fopen(path, "wb");
        if (fp) {
            fprintf(fp, "P6 %d %d 255\n", W, H);
            for (uint32_t i = 0; i < W * H; i++) fwrite(&px[i * 4], 1, 3, fp);
            fclose(fp);
        }
    }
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
    /* (the sky's blue ambient softens the wood's warmth; at the world's
     * plain exposure of 1 it is a ratio, not a margin) */
    if (!(f[0] > 45 && f[0] * 20 > f[2] * 23)) fprintf(stderr, "    floor %u %u %u, wall %u %u %u\n", f[0], f[1], f[2], c[0], c[1], c[2]);
    KLY_EXPECT(f[0] > 45 && f[0] * 20 > f[2] * 23);
    kly_free(px);
    KLY_EXPECT(st.hlod_baked > 0); /* far zones baked in the background */
    kly_runtime_destroy(rt);
}

KLY_TEST(example_animates_the_greeter_and_the_door) {
    char root[512];
    rf_copy_example(rf_dir("jac-anim", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    KlyAnimLibrary *lib = kly_runtime_anim_library(rt);
    uint64_t greeter = asset_guid("kit/greeter.gltf"), door = asset_guid("kit/swing_door.gltf");
    const KlyClip *wave = kly_anim_library_clip(lib, kly_anim_model_clip_id(greeter, 0));
    KLY_REQUIRE(wave != NULL);
    KLY_EXPECT_STR(wave->name, "wave");
    KLY_EXPECT(kly_anim_library_mesh(lib, kly_anim_mesh_id(door, 1)) != NULL);
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KlyEcs *ecs = kly_runtime_ecs(rt);
    /* face the greeter (south-west of the start) */
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), KLY_PI * 0.25f);
    kly_runtime_run_ticks(rt, 90);
    KlyEntity g = kly_entity_by_guid(ecs, GREETER_GUID), d = kly_entity_by_guid(ecs, SWING_DOOR_GUID);
    KLY_REQUIRE(g && d);
    /* 1.5 s of simulation: the half-speed door at 0.75 s; the greeter's
     * animator idles (nobody near: no game module here) while the intro
     * cutscene's animation track waves over it (wave clip at 1 s: the
     * shoulder at its highest) */
    KLY_EXPECT_NEAR(kly_get(ecs, d, KlyAnimPlayer)->time, 0.75, 1e-4);
    KlyAnimLayerInfo li;
    KLY_REQUIRE(kly_animator_inspect(kly_runtime_anim(rt), g, &li, 1) == 1);
    KLY_EXPECT_STR(li.state_name, "idle");
    KlyEntity intro = kly_entity_by_guid(ecs, INTRO_DIRECTOR_GUID);
    KLY_REQUIRE(intro != 0);
    KLY_EXPECT_NEAR(kly_get(ecs, intro, KlyDirector)->time, 1.5, 1e-4);
    KLY_EXPECT(kly_anim_library_graph(lib, asset_guid("anim/greeter.kgraph")) != NULL);
    KLY_EXPECT(kly_anim_library_spline(lib, asset_guid("anim/intro_dolly.kspline")) != NULL);
    /* the dolly camera travels its track (the property track: 0 -> 1 over 4 s) */
    KlyEntity ic = kly_entity_by_guid(ecs, INTRO_CAMERA_GUID);
    KLY_REQUIRE(ic != 0);
    float dp = kly_get(ecs, ic, KlyCamDolly)->position; /* eased (bezier keys): behind linear at 1.5 s */
    KLY_EXPECT(dp > 0.25f && dp < 1.5f / 4.0f);
    /* the shoulder is raised: the forearm's head is above the shoulder */
    KlyMat4 fore;
    const KlySkeleton *s = kly_anim_library_skeleton(lib, kly_anim_model_skeleton_id(greeter));
    KLY_REQUIRE(s != NULL);
    KLY_REQUIRE(kly_anim_bone_model(kly_runtime_anim(rt), g, (uint32_t)kly_skeleton_find(s, "Forearm"), &fore));
    KLY_EXPECT(fore.m[13] > 1.6f);
    if (kly_runtime_renderer(rt)) {
        enum { W = 96, H = 64 };
        uint8_t *px = kly_alloc(W * H * 4);
        kly_runtime_wait_resident(rt); /* captures show what is loaded */
        KLY_EXPECT(kly_runtime_render_offscreen(rt, W, H, px));
        kly_runtime_run_ticks(rt, 2);
        kly_runtime_wait_resident(rt); /* captures show what is loaded */
        KLY_EXPECT(kly_runtime_render_offscreen(rt, W, H, px));
        kly_free(px);
    }
    /* the animation graph was loaded from its cooked binary form */
    KlyAssetDb *db = kly_assets_current();
    KlyAssetRef gref = asset_guid("anim/greeter.kgraph");
    KlyMappedFile f;
    KLY_REQUIRE(kly_assets_map(db, gref, &f));
    const void *payload;
    size_t size;
    KLY_EXPECT(kly_cooked_data_view(f.data, f.size, KLY_COOKED_SHADER_KIND, &payload, &size) &&
               kly_anim_graph_is_cooked(payload, size));
    kly_cooked_unmap(&f);
    KLY_EXPECT_STR(kly_anim_library_graph(lib, gref)->name, "greeter");
    /* hot reload: the recooked model is re-imported (new skeleton object) and
     * the graph reloaded; the rigs rebind and keep animating and drawing */
    const KlySkeleton *old_skel = kly_anim_library_skeleton(lib, kly_anim_model_skeleton_id(greeter));
    const KlyAnimGraph *old_graph = kly_anim_library_graph(lib, gref);
    kly_assets_reimport(db, greeter);
    kly_assets_reimport(db, gref);
    kly_runtime_poll_assets(rt);
    kly_assets_wait(db);
    kly_runtime_poll_assets(rt);
    KLY_EXPECT(kly_anim_library_skeleton(lib, kly_anim_model_skeleton_id(greeter)) != old_skel);
    KLY_EXPECT(kly_anim_library_graph(lib, gref) != old_graph);
    if (kly_runtime_renderer(rt)) { /* presented before the rigs rebind: the last frame, no stale skeleton */
        uint8_t *px2 = kly_alloc(96 * 64 * 4);
        KLY_EXPECT(kly_runtime_render_offscreen(rt, 96, 64, px2));
        kly_free(px2);
    }
    kly_runtime_run_ticks(rt, 2);
    KLY_REQUIRE(kly_anim_bone_model(kly_runtime_anim(rt), g, (uint32_t)kly_skeleton_find(kly_anim_library_skeleton(lib, kly_anim_model_skeleton_id(greeter)), "Forearm"), &fore));
    kly_runtime_destroy(rt);
}

/* The portal frames draw with the portal_glow shader graph (cooked by the
 * asset database: SPIR-V when slangc runs, else the built-in fallback). */
KLY_TEST(example_draws_shader_graph_materials) {
    char root[512];
    rf_copy_example(rf_dir("jac-materials", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    KlyRenderer *r = kly_runtime_renderer(rt);
    if (!r) {
        fprintf(stderr, "    note: no Vulkan device, example material test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    const char *slangc = getenv("KLY_SLANGC");
    bool compiled = slangc && kly_fs_exists(slangc);
    KLY_REQUIRE(kly_runtime_new_game(rt));
    /* in front of the hall's portal (at 10, 0.2, 20, facing +Z), looking at it */
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->pos = kly_v3(10, 0.2f, 25);
    pt->rot = kly_quat_identity();
    kly_runtime_run_ticks(rt, 20);
    enum { W = 192, H = 108 };
    uint8_t *px = kly_alloc(W * H * 4);
    render_textured(rt, W, H, px);
    uint32_t h = kly_renderer_material_shader_find(r, asset_guid("materials/portal_glow.kgraph"));
    KLY_EXPECT(h != 0); /* the hall's zone registered the graph's shader */
    /* the shipped cache (shaders/compiled) has it: drawn from the first frame, with or without slangc */
    KLY_EXPECT(kly_renderer_material_shader_ready(r, h));
    /* the frame's glow: bands of pale blue light, bluer than the sky beyond
     * the portal (the hall's wood floor and beams expose them a little
     * darker than the plain kit did) */
    uint32_t glow = 0;
    for (uint32_t i = 0; i < W * H; ++i) {
        const uint8_t *p = &px[i * 4];
        glow += p[2] > 195 && p[1] > 145 && p[0] < p[2] - 40;
    }
    const char *shots = getenv("KLY_TEST_SHOTS");
    if (shots) {
        char path[700];
        snprintf(path, sizeof path, "%s/example_portal_glow.ppm", shots);
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6 %d %d 255\n", W, H);
            for (uint32_t i = 0; i < W * H; i++) fwrite(&px[i * 4], 1, 3, f);
            fclose(f);
        }
    }
    if (compiled && glow < 20) fprintf(stderr, "    glow pixels: %u\n", glow);
    if (compiled) KLY_EXPECT(glow >= 20);
    /* hot reload: an edited graph recooks and its pipelines swap under the
     * loaded hall (same handle, a new revision) */
    if (compiled) {
        KlyAssetDb *db = kly_assets_current();
        KlyAssetRef gref = asset_guid("materials/portal_glow.kgraph");
        char path[700];
        snprintf(path, sizeof path, "%s/assets/materials/portal_glow.kgraph", root);
        size_t n = 0;
        char *text = kly_fs_read(path, &n);
        KLY_REQUIRE(text);
        char *at = strstr(text, "value 0.5 0.9 3.0 1.0");
        KLY_REQUIRE(at);
        memcpy(at, "value 0.9 0.5 3.0 1.0", strlen("value 0.9 0.5 3.0 1.0"));
        KLY_REQUIRE(kly_fs_write(path, text, n));
        kly_free(text);
        uint32_t rev = kly_renderer_material_shader_revision(r, h);
        kly_assets_reimport(db, gref);
        kly_runtime_poll_assets(rt);
        kly_assets_wait(db);
        kly_runtime_poll_assets(rt);
        /* the edited module is in neither cache: it compiles in the background */
        KLY_EXPECT(kly_runtime_wait_shaders(rt) >= 1);
        KLY_EXPECT_EQ_INT(kly_renderer_material_shader_find(r, gref), h);
        KLY_EXPECT(kly_renderer_material_shader_revision(r, h) > rev);
        KLY_EXPECT(kly_renderer_material_shader_ready(r, h));
        kly_runtime_wait_resident(rt); /* captures show what is loaded */
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    }
    kly_free(px);
    kly_runtime_destroy(rt);
}

/* Static meshes that move (the hall's crate, a dynamic body) are drawn on
 * their own at their transform, not baked into the zone's batch; one
 * straddling the hall's portal is drawn cut at the plane and again on the
 * Meadow side (its ghost), like a skinned traveller. */
KLY_TEST(example_draws_moving_meshes_and_their_portal_ghosts) {
    char root[512];
    rf_copy_example(rf_dir("jac-movers", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, example mover test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->pos = kly_v3(10, 0.2f, 25); /* in front of the hall's portal (10, 0.2, 20, facing +Z) */
    pt->rot = kly_quat_identity();
    kly_runtime_run_ticks(rt, 10);
    /* a small crate gliding into the portal (no gravity) */
    KlyWorld *main_w = kly_runtime_world(rt, "Main");
    KLY_REQUIRE(main_w);
    KlyEntity c = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, c, 0x6d6f766572ull);
    kly_add_id(ecs, c, kly_pair(KLY_ID(InZone), kly_world_zone_entity(main_w, kly_world_zone_at_cell(main_w, kly_iv3(0, 0, 0)))));
    kly_add_id(ecs, c, kly_pair(KLY_ID(InWorld), kly_world_entity(main_w)));
    kly_set(ecs, c, KlyTransform, { .pos = { 10.0f, 1.2f, 20.8f }, .rot = { 0, 0, 0, 1 }, .scale = { 0.4f, 0.4f, 0.4f } });
    KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_DYNAMIC);
    rb.gravity_factor = 0.0f;
    rb.linear_velocity = kly_v3(0, 0, -1.0f);
    rb.allow_sleeping = false;
    kly_set_id(ecs, c, KLY_ID(KlyRigidBody), &rb);
    /* the crate's own size: the 0.4 scale makes it 0.2 m */
    kly_set(ecs, c, KlyCollider, { .type = KLY_SHAPE_BOX, .half_extents = { 0.5f, 0.5f, 0.5f } });
    kly_set(ecs, c, KlyStaticMesh, { .asset = asset_guid("kit/crate.gltf"), .mesh = 0 });
    kly_set(ecs, c, KlyPortalTraveller, { .prev_world = 0 });
    enum { W = 96, H = 64 };
    uint8_t *px = kly_alloc(W * H * 4);
    bool ghost = false;
    KlyRuntimeRenderStats st = { 0 };
    for (int t = 0; t < 90 && !ghost; t++) {
        kly_runtime_tick(rt);
        if (!kly_portal_ghost_count(kly_runtime_portals(rt))) continue;
        kly_runtime_wait_resident(rt);
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
        st = kly_runtime_render_stats(rt);
        ghost = st.mover_ghosts > 0;
    }
    fprintf(stderr, "    movers: %u moving meshes, %u ghosts\n", st.moving_meshes, st.mover_ghosts);
    KLY_EXPECT(ghost);
    KLY_EXPECT(st.moving_meshes >= 2); /* the hall's crate and this one */
    /* and the next frames (motion vectors of the copy: its last placement) */
    for (int t = 0; t < 3; t++) {
        kly_runtime_tick(rt);
        kly_runtime_wait_resident(rt);
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    }
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(kly_runtime_rhi(rt)), 0);
    kly_free(px);
    kly_runtime_destroy(rt);
}

/* A graph in neither cache (here: the example without its shipped cache)
 * cooks without SPIR-V and compiles in the background: startup doesn't
 * wait for slangc, the material draws with its fallback meanwhile, and the
 * compiled shader is swapped in later (kly_runtime_wait_shaders waits). */
KLY_TEST(example_compiles_uncached_graphs_in_the_background) {
    char root[512];
    rf_copy_example(rf_dir("jac-bgcompile", root, sizeof root));
    KlyStrBuf shipped = { 0 };
    kly_path_join(&shipped, root, "shaders/compiled");
    kly_fs_remove_tree(kly_sb_cstr(&shipped));
    kly_sb_free(&shipped);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    KlyRenderer *r = kly_runtime_renderer(rt);
    if (!r) {
        fprintf(stderr, "    note: no Vulkan device, background compile test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    const char *slangc = getenv("KLY_SLANGC");
    bool compiled = slangc && kly_fs_exists(slangc);
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->pos = kly_v3(10, 0.2f, 25);
    pt->rot = kly_quat_identity();
    kly_runtime_run_ticks(rt, 5);
    enum { W = 64, H = 36 };
    uint8_t *px = kly_alloc(W * H * 4);
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px)); /* the fallback draws */
    uint32_t h = kly_renderer_material_shader_find(r, asset_guid("materials/portal_glow.kgraph"));
    KLY_EXPECT(h != 0);
    KLY_EXPECT(!kly_renderer_material_shader_ready(r, h)); /* no SPIR-V at startup: nothing waited for slangc */
    uint32_t n = kly_runtime_wait_shaders(rt);
    fprintf(stderr, "    background compiles: %u\n", n);
    if (compiled) {
        KLY_EXPECT(n >= 2); /* the glow and the water */
        KLY_EXPECT_EQ_INT(kly_renderer_material_shader_find(r, asset_guid("materials/portal_glow.kgraph")), h);
        KLY_EXPECT(kly_renderer_material_shader_ready(r, h));
        KLY_EXPECT_EQ_INT(kly_runtime_render_stats(rt).shaders_compiling, 0);
        kly_runtime_wait_resident(rt);
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
        KLY_EXPECT_EQ_INT(kly_runtime_shader_error_count(rt), 0);
    } else {
        KLY_EXPECT_EQ_INT(n, 0);
    }
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(kly_runtime_rhi(rt)), 0);
    kly_assets_wait(kly_assets_current()); /* the write-back recooks */
    kly_runtime_destroy(rt);
    if (compiled) {
        /* a later session: the graphs' cooked data carries the SPIR-V the
         * first one compiled, so nothing compiles and the glow draws at once */
        rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                   .renderer = true, .cook_assets = true });
        KLY_REQUIRE(rt != NULL);
        KLY_REQUIRE(kly_runtime_new_game(rt));
        kly_runtime_run_ticks(rt, 2);
        r = kly_runtime_renderer(rt);
        h = kly_renderer_material_shader_find(r, asset_guid("materials/portal_glow.kgraph"));
        KLY_EXPECT(h != 0 && kly_renderer_material_shader_ready(r, h));
        KLY_EXPECT_EQ_INT(kly_runtime_render_stats(rt).shaders_compiling, 0);
        KLY_EXPECT_EQ_INT(kly_runtime_wait_shaders(rt), 0);
        kly_runtime_destroy(rt);
    }
    kly_free(px);
}

/* Timeline activation tracks on static meshes: KlyVisibility hides a mesh
 * batched into its zone, and showing it again draws the same frame as
 * before. The swing door's frame is a single-use mesh, merged into the
 * hall's batch unless something says it may be hidden: an authored
 * KlyVisibility, an activation track with its GUID, or a director in the
 * zone binding it to a role an activation track uses; without any of
 * these it is merged, and hiding it collapses its vertex ranges in place
 * from the first hidden frame (no recook), restored byte for byte when it
 * is shown. */
enum { HIDE_AUTHORED, HIDE_TRACK_GUID, HIDE_TRACK_ROLE, HIDE_MERGED };
static uint32_t frame_diff(const uint8_t *a, const uint8_t *b, uint32_t n) {
    uint32_t d = 0;
    for (uint32_t i = 0; i < n; ++i)
        d += abs(a[i * 4] - b[i * 4]) + abs(a[i * 4 + 1] - b[i * 4 + 1]) + abs(a[i * 4 + 2] - b[i * 4 + 2]) > 30;
    return d;
}

static void hide_batched_static_mesh(int variant) {
    char root[512];
    char name[64];
    snprintf(name, sizeof name, "jac-static-vis%d", variant);
    rf_copy_example(rf_dir(name, root, sizeof root));
    /* the swing door's frame: a static mesh the hall batches */
    char path[700];
    snprintf(path, sizeof path, "%s/worlds/Main/zones/x+0000.y+0000.z+0000.kzone", root);
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    KLY_REQUIRE(text);
    const char *line = "    KlyStaticMesh asset=11413751185195028507 mesh=0\n";
    char *at = strstr(text, line);
    KLY_REQUIRE(at);
    /* its GUID: the entity node it is in */
    char *ent = at;
    while (ent > text && strncmp(ent, "entity ", 7) != 0) ent--;
    unsigned long long guid = strtoull(ent + 7, NULL, 10);
    KLY_REQUIRE(guid != 0);
    KlyStrBuf sb = { 0 };
    kly_sb_append(&sb, (KlyStr){ text, (size_t)(at - text) + strlen(line) });
    if (variant == HIDE_AUTHORED) kly_sb_append_c(&sb, "    KlyVisibility visible=#true\n");
    kly_sb_append_c(&sb, at + strlen(line));
    if (variant == HIDE_TRACK_ROLE) /* a director here binds the frame to the track's role (not playing) */
        kly_sb_appendf(&sb, "entity 5350631499571929001 {\n    KlyName name=\"frame_director\"\n"
                            "    KlyDirector timeline=32343 playing=#false wrap=0 {\n"
                            "        bindings { - role=\"frame\" guid=%llu; }\n    }\n}\n", guid);
    KLY_REQUIRE(kly_fs_write(path, sb.data, sb.len));
    kly_sb_free(&sb);
    kly_free(text);
    if (variant == HIDE_TRACK_GUID || variant == HIDE_TRACK_ROLE) {
        /* an activation track showing the frame for the whole timeline (no director plays the GUID one) */
        char tl[256];
        if (variant == HIDE_TRACK_GUID) snprintf(tl, sizeof tl, "guid=%llu", guid);
        else snprintf(tl, sizeof tl, "role=\"frame\"");
        KlyStrBuf t = { 0 };
        kly_sb_appendf(&t, "ktimeline version=1 name=\"frame\" guid=0x7e57 duration=100.0 fps=30.0 {\n"
                           "    track \"Frame\" type=\"activation\" %s { clip \"shown\" start=0.0 duration=100.0 }\n}\n", tl);
        snprintf(path, sizeof path, "%s/assets/frame_shown.ktimeline", root);
        KLY_REQUIRE(kly_fs_write(path, t.data, t.len));
        kly_sb_free(&t);
    }
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, static visibility test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KlyEcs *ecs = kly_runtime_ecs(rt);
    /* in front of the frame (at 6, 0.2, 14), looking at it along -Z */
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->pos = kly_v3(6, 0.2f, 16.5f);
    pt->rot = kly_quat_identity();
    /* no temporal effects: frames at one tick are then identical (the
     * capture applies the pending settings) */
    KlySettings *set = kly_runtime_settings(rt);
    KLY_REQUIRE(kly_setting_set_enum(set, "render.aa.mode", "fxaa"));
    KLY_REQUIRE(kly_setting_set_bool(set, "render.post.auto_exposure", false));
    kly_runtime_run_ticks(rt, 20);
    KlyEntity frame = kly_entity_by_guid(ecs, guid);
    KLY_REQUIRE(frame != 0);
    kly_ensure(ecs, frame, KlyVisibility)->visible = true;
    enum { W = 160, H = 90 };
    uint8_t *px[3];
    for (int warm = 0; warm < 3; ++warm) { /* texture streaming and history settle */
        uint8_t *tmp = kly_alloc(W * H * 4);
        kly_runtime_wait_resident(rt); /* captures show what is loaded */
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, tmp));
        kly_free(tmp);
    }
    for (int step = 0; step < 3; ++step) {
        kly_get_mut(ecs, frame, KlyVisibility)->visible = step != 1;
        px[step] = kly_alloc(W * H * 4);
        kly_runtime_wait_resident(rt); /* captures show what is loaded */
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px[step]));
        KlyRuntimeRenderStats st = kly_runtime_render_stats(rt);
        KLY_EXPECT_EQ_INT(st.static_hidden, step == 1 ? 1 : 0);
        /* merged: hidden in place, from this frame */
        KLY_EXPECT_EQ_INT(st.static_hidden_instanced, step == 1 && variant != HIDE_MERGED ? 1 : 0);
        KLY_EXPECT_EQ_INT(st.static_hidden_merged, step == 1 && variant == HIDE_MERGED ? 1 : 0);
    }
    /* frames of one tick are identical: shown again is the first frame,
     * byte for byte (merged vertices restored too), and hiding changes the frame */
    uint32_t hidden = frame_diff(px[0], px[1], W * H), back = frame_diff(px[0], px[2], W * H);
    bool same = memcmp(px[0], px[2], W * H * 4) == 0;
    if (hidden < 80 || !same) fprintf(stderr, "    hidden: %u pixels changed, shown again: %u (%s)\n", hidden, back, same ? "identical" : "differs");
    KLY_EXPECT(hidden >= 80);
    KLY_EXPECT(same);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(kly_runtime_rhi(rt)), 0);
    for (int i = 0; i < 3; ++i) kly_free(px[i]);
    kly_runtime_destroy(rt);
}

KLY_TEST(example_hides_a_batched_static_mesh) { hide_batched_static_mesh(HIDE_AUTHORED); }
KLY_TEST(example_hides_a_static_mesh_an_activation_track_targets) {
    hide_batched_static_mesh(HIDE_TRACK_GUID);
    hide_batched_static_mesh(HIDE_TRACK_ROLE);
}
KLY_TEST(example_hides_a_merged_static_mesh_at_once) { hide_batched_static_mesh(HIDE_MERGED); }


/* A capture applies pending settings itself, as a frame boundary would,
 * without one: TAA off makes frames at one tick identical, a toggled effect
 * changes the image, and the simulation state stays as it was. */
static bool same_frames(KlyRuntime *rt, uint8_t *a, uint8_t *b, uint32_t w, uint32_t h) {
    kly_runtime_wait_resident(rt);
    bool ok = kly_runtime_render_offscreen(rt, w, h, a);
    kly_runtime_wait_resident(rt);
    ok = kly_runtime_render_offscreen(rt, w, h, b) && ok;
    KLY_EXPECT(ok);
    return ok && memcmp(a, b, (size_t)w * h * 4) == 0;
}

KLY_TEST(example_captures_apply_pending_settings) {
    char root[512];
    rf_copy_example(rf_dir("jac-capture-settings", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, capture settings test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KLY_REQUIRE(kly_runtime_new_game(rt));
    kly_runtime_wait_shaders(rt);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), -KLY_PI * 0.4f);
    kly_runtime_run_ticks(rt, 20);
    enum { W = 128, H = 72 };
    uint8_t *a = kly_alloc(W * H * 4), *b = kly_alloc(W * H * 4), *ao = kly_alloc(W * H * 4);
    for (int warm = 0; warm < 3; ++warm) { /* texture streaming settles */
        kly_runtime_wait_resident(rt);
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, a));
    }
    KLY_EXPECT(!same_frames(rt, a, b, W, H)); /* the defaults: TAA jitter moves the image */
    KlyStateDigest d = { 0 };
    kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &d);
    uint64_t before = d.hash, tick = kly_runtime_tick_index(rt);
    /* no temporal effects, set without a frame boundary */
    KlySettings *s = kly_runtime_settings(rt);
    KLY_REQUIRE(kly_setting_set_enum(s, "render.aa.mode", "fxaa"));
    KLY_REQUIRE(kly_setting_set_bool(s, "render.post.auto_exposure", false));
    KLY_EXPECT(kly_settings_pending_count(s, KLY_APPLY_NEXT_FRAME) == 2);
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, a)); /* applies them */
    KLY_EXPECT_EQ_INT(kly_settings_pending_count(s, KLY_APPLY_NEXT_FRAME), 0);
    double v = -1;
    KLY_EXPECT(kly_setting_applied(s, "render.aa.mode", &v) && v == 1.0); /* fxaa */
    KLY_EXPECT(same_frames(rt, a, ao, W, H));
    /* a toggled effect shows in the next capture */
    KLY_REQUIRE(kly_setting_set_enum(s, "render.ao", "off"));
    bool same = same_frames(rt, a, b, W, H);
    KLY_EXPECT(same);
    KLY_EXPECT(memcmp(ao, b, W * H * 4) != 0);
    /* a frame boundary after the capture finds nothing left: the next frame is the same */
    kly_runtime_frame_boundary(rt);
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, a));
    KLY_EXPECT(memcmp(a, b, W * H * 4) == 0);
    /* settings are presentation: the state is the one before them */
    kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &d);
    KLY_EXPECT_EQ_U64(d.hash, before);
    KLY_EXPECT_EQ_U64(kly_runtime_tick_index(rt), tick);
    kly_digest_free(&d);
    kly_free(a);
    kly_free(b);
    kly_free(ao);
    kly_runtime_destroy(rt);
}

/* HLOD atlases bake shader-graph materials on the GPU before any parent
 * bakes from them (parents wait for their children's GPU bakes), so every
 * node's mesh and atlas are the same whether HLOD batches were uploaded
 * (and drawn) while baking or never: the digests of two runs match, and
 * nothing is left waiting for the GPU. */
static uint64_t hlod_run(const char *name, bool draw, uint32_t *pending, uint32_t *bakes) {
    char root[512];
    rf_copy_example(rf_dir(name, root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    if (!rt) return 0;
    if (!kly_runtime_renderer(rt) || !kly_runtime_new_game(rt)) {
        kly_runtime_destroy(rt);
        return 0;
    }
    kly_runtime_wait_shaders(rt);
    enum { W = 64, H = 36 };
    uint8_t *px = kly_alloc(W * H * 4);
    KlyRuntimeRenderStats st = { 0 };
    for (int i = 0; i < 2000; ++i) {
        kly_runtime_run_ticks(rt, 1);
        if (draw && i % 3 == 0) kly_runtime_render_offscreen(rt, W, H, px); /* uploads HLOD batches as they come */
        st = kly_runtime_render_stats(rt);
        if (i > 30 && st.hlod_baked && !st.hlod_gpu_pending && !kly_stream_stale_count(kly_runtime_streamer(rt))) break;
        kly_thread_sleep_ms(2); /* bake jobs run on worker threads */
    }
    kly_free(px);
    *pending = st.hlod_gpu_pending + kly_stream_stale_count(kly_runtime_streamer(rt));
    *bakes = st.hlod_baked;
    if (!st.hlod_gpu_baked) fprintf(stderr, "    note: no HLOD node had shader-graph triangles\n");
    KLY_EXPECT(st.hlod_gpu_baked > 0); /* the example's graph materials reach its HLODs */
    kly_runtime_destroy(rt);
    return st.hlod_digest;
}

KLY_TEST(example_hlod_gpu_bakes_are_independent_of_upload_order) {
    uint32_t pending[2], bakes[2];
    uint64_t a = hlod_run("jac-hlod-draw", true, &pending[0], &bakes[0]);
    if (!a) {
        fprintf(stderr, "    note: no Vulkan device, example HLOD test skipped\n");
        return;
    }
    uint64_t b = hlod_run("jac-hlod-ticks", false, &pending[1], &bakes[1]);
    fprintf(stderr, "    hlod: %u / %u bakes, digests %016llx / %016llx\n", bakes[0], bakes[1], (unsigned long long)a,
            (unsigned long long)b);
    KLY_EXPECT_EQ_INT(pending[0], 0);
    KLY_EXPECT_EQ_INT(pending[1], 0);
    KLY_EXPECT(bakes[0] > 0);
    KLY_EXPECT_EQ_U64(a, b);
}

/* Moving static meshes are instanced across entities: crates of one mesh
 * in one zone are drawn by one zone with an instance each (recooked only
 * when a crate joins or leaves, not as they move), each at its entity's
 * transform; a hidden one draws nothing. */
static uint32_t pixel_diff(const uint8_t *a, const uint8_t *b, uint32_t n) {
    uint32_t d = 0;
    for (uint32_t i = 0; i < n; ++i)
        d += abs(a[i * 4] - b[i * 4]) + abs(a[i * 4 + 1] - b[i * 4 + 1]) + abs(a[i * 4 + 2] - b[i * 4 + 2]) > 30;
    return d;
}

KLY_TEST(example_instances_moving_meshes_across_entities) {
    char root[512];
    rf_copy_example(rf_dir("jac-mover-instances", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, mover instancing test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->pos = kly_v3(10, 0.2f, 10);
    pt->rot = kly_quat_identity(); /* looking along -Z */
    kly_runtime_run_ticks(rt, 10);
    KlyWorld *main_w = kly_runtime_world(rt, "Main");
    KLY_REQUIRE(main_w);
    KlyEntity zone = kly_world_zone_entity(main_w, kly_world_zone_at_cell(main_w, kly_iv3(0, 0, 0)));
    enum { N = 6 };
    KlyEntity crate[N];
    for (int i = 0; i < N; i++) {
        KlyEntity c = kly_entity_new(ecs);
        kly_entity_set_guid(ecs, c, 0x696e7374ull + (uint64_t)i);
        kly_add_id(ecs, c, kly_pair(KLY_ID(InZone), zone));
        kly_add_id(ecs, c, kly_pair(KLY_ID(InWorld), kly_world_entity(main_w)));
        kly_set(ecs, c, KlyTransform, { .pos = { 8.0f + 0.8f * (float)i, 1.0f, 6.0f }, .rot = { 0, 0, 0, 1 }, .scale = { 0.4f, 0.4f, 0.4f } });
        kly_add(ecs, c, KlyDynamic);
        kly_set(ecs, c, KlyStaticMesh, { .asset = asset_guid("kit/crate.gltf"), .mesh = 0 });
        crate[i] = c;
    }
    enum { W = 96, H = 64 };
    uint8_t *a = kly_alloc(W * H * 4), *b = kly_alloc(W * H * 4);
    kly_runtime_tick(rt);
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, a));
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, a));
    KlyRuntimeRenderStats st = kly_runtime_render_stats(rt);
    fprintf(stderr, "    mover instancing: %u movers in %u zones (%u cooks)\n", st.moving_meshes, st.mover_groups, st.mover_cooks);
    KLY_EXPECT(st.moving_meshes >= N + 1);         /* these and the hall's crate */
    KLY_EXPECT(st.mover_groups <= st.moving_meshes - N + 1); /* the six share one zone */
    uint32_t cooks = st.mover_cooks;
    /* moving one crate redraws it elsewhere without a recook */
    kly_get_mut(ecs, crate[2], KlyTransform)->pos.y = 2.2f;
    kly_runtime_tick(rt);
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, b));
    st = kly_runtime_render_stats(rt);
    KLY_EXPECT_EQ_INT(st.mover_cooks, cooks);
    uint32_t moved = pixel_diff(a, b, W * H);
    fprintf(stderr, "    mover instancing: %u pixels changed by moving one\n", moved);
    KLY_EXPECT(moved > 4);
    /* hiding one: drawn by nobody, still no recook */
    kly_set(ecs, crate[2], KlyVisibility, { .visible = false });
    kly_runtime_tick(rt);
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, b));
    st = kly_runtime_render_stats(rt);
    KLY_EXPECT_EQ_INT(st.mover_cooks, cooks);
    /* a crate leaving frees its slot: no recook, and it isn't drawn */
    kly_runtime_render_offscreen(rt, W, H, a);
    kly_entity_delete(ecs, crate[5]);
    kly_runtime_tick(rt);
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, b));
    st = kly_runtime_render_stats(rt);
    KLY_EXPECT_EQ_INT(st.mover_cooks, cooks);
    KLY_EXPECT(pixel_diff(a, b, W * H) > 4);
    /* crates joining take free slots (the group holds eight: these and
     * the hall's crate); more than it holds recook it once, twice the size */
    uint32_t groups = st.mover_groups, members = st.moving_meshes + 1; /* the hidden one too */
    KlyEntity more[4];
    for (int i = 0; i < 4; i++) {
        KlyEntity c = kly_entity_new(ecs);
        kly_entity_set_guid(ecs, c, 0x6a6f696eull + (uint64_t)i);
        kly_add_id(ecs, c, kly_pair(KLY_ID(InZone), zone));
        kly_add_id(ecs, c, kly_pair(KLY_ID(InWorld), kly_world_entity(main_w)));
        kly_set(ecs, c, KlyTransform, { .pos = { 8.4f + 0.8f * (float)i, 1.6f, 6.0f }, .rot = { 0, 0, 0, 1 }, .scale = { 0.4f, 0.4f, 0.4f } });
        kly_add(ecs, c, KlyDynamic);
        kly_set(ecs, c, KlyStaticMesh, { .asset = asset_guid("kit/crate.gltf"), .mesh = 0 });
        more[i] = c;
        kly_runtime_tick(rt);
        kly_runtime_wait_resident(rt);
        KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, b));
        st = kly_runtime_render_stats(rt);
        fprintf(stderr, "    mover instancing: %u joined, %u cooks, %u groups\n", i + 1, st.mover_cooks, st.mover_groups);
        KLY_EXPECT_EQ_INT(st.mover_cooks, cooks + (members + (uint32_t)i + 1 > 8 ? 1u : 0u));
        KLY_EXPECT_EQ_INT(st.mover_groups, groups);
    }
    /* one carried far off (another cell of the zone): a group of its own there, the rest stay */
    kly_get_mut(ecs, more[0], KlyTransform)->pos = kly_v3(8.4f, 1.6f, -40.0f);
    kly_runtime_tick(rt);
    kly_runtime_wait_resident(rt);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, b));
    st = kly_runtime_render_stats(rt);
    KLY_EXPECT_EQ_INT(st.mover_groups, groups + 1);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(kly_runtime_rhi(rt)), 0);
    kly_free(a);
    kly_free(b);
    kly_runtime_destroy(rt);
}

/* Rendering is a function of the scene and the frame sequence: two runtimes
 * playing the same ticks and drawing the same frames (resident textures and
 * uploads waited for) give the same bytes, with the default settings'
 * temporal effects (TAA jitter and history, auto exposure, AO and fog
 * noise) included. The simulation state is the same in both, and the same
 * after drawing as before. */
static uint64_t render_run(const char *name, uint8_t **frames, int count, uint32_t w, uint32_t h, uint64_t *state) {
    char root[512];
    rf_copy_example(rf_dir(name, root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    if (!rt) return 0;
    if (!kly_runtime_renderer(rt) || !kly_runtime_new_game(rt)) {
        kly_runtime_destroy(rt);
        return 0;
    }
    kly_runtime_wait_shaders(rt);
    /* the hall towards the gallery door: the greeter, the swing door, the crate */
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), -KLY_PI * 0.4f);
    kly_runtime_run_ticks(rt, 20);
    KlyStateDigest d = { 0 };
    kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &d);
    uint64_t before = d.hash;
    uint64_t sum = 0;
    for (int f = 0; f < count; ++f) {
        if (f % 2) kly_runtime_tick(rt); /* some frames at one tick, some a tick apart */
        kly_runtime_wait_resident(rt);
        KLY_EXPECT(kly_runtime_render_offscreen(rt, w, h, frames[f]));
        sum = kly_hash_combine(sum, kly_hash_bytes(frames[f], (size_t)w * h * 4, 0));
    }
    /* the same ticks without drawing: the state the frames left */
    kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &d);
    *state = kly_hash_combine(before, d.hash);
    kly_digest_free(&d);
    kly_runtime_destroy(rt);
    return sum;
}

KLY_TEST(example_renders_the_same_bytes_in_two_runtimes) {
    enum { W = 128, H = 72, F = 8 };
    uint8_t *a[F], *b[F];
    for (int f = 0; f < F; ++f) a[f] = kly_alloc(W * H * 4), b[f] = kly_alloc(W * H * 4);
    uint64_t sa, sb;
    uint64_t ha = render_run("jac-same-a", a, F, W, H, &sa);
    if (!ha) {
        fprintf(stderr, "    note: no Vulkan device, render determinism test skipped\n");
    } else {
        uint64_t hb = render_run("jac-same-b", b, F, W, H, &sb);
        uint32_t differ = 0, changed = 0;
        for (int f = 0; f < F; ++f) {
            uint32_t px = 0;
            for (uint32_t i = 0; i < W * H * 4; ++i) px += a[f][i] != b[f][i];
            if (px) fprintf(stderr, "    frame %d: %u bytes differ\n", f, px);
            differ += px != 0;
            if (f) changed += memcmp(a[f], a[f - 1], W * H * 4) != 0;
        }
        fprintf(stderr, "    note: %d frames %016llx / %016llx (%u differ from the frame before)\n", F, (unsigned long long)ha,
                (unsigned long long)hb, changed);
        KLY_EXPECT_EQ_INT(differ, 0);
        KLY_EXPECT_EQ_U64(ha, hb);
        KLY_EXPECT_EQ_U64(sa, sb);
        KLY_EXPECT(changed > 0); /* TAA: the jitter sequence moves the image */
    }
    for (int f = 0; f < F; ++f) kly_free(a[f]), kly_free(b[f]);
}

/* Drawing never changes the simulation: the per-tick state digests of a
 * walk from the hall into the gallery (zones streaming in and out, HLOD
 * fades) are the same without a renderer, drawing every other tick, and
 * drawing twice every third tick, on 0, 1 and 4 workers. */
/* walk_digests: give every world another sky (dusk, overcast, hazy), a
 * cold, flat grade and another exposure first. */
static bool restyle;

static void restyle_worlds(const char *root) {
    KlyProject *p = kly_project_load(root, NULL, NULL);
    KLY_REQUIRE(p != NULL);
    const char *worlds[] = { "Main", "Outdoors" };
    for (int i = 0; i < 2; ++i) {
        KlyWorld *w = kly_project_world(p, worlds[i]);
        KLY_REQUIRE(w != NULL);
        KlyKdlDoc *x = kly_world_extras(w);
        KlyEnvironmentDesc e;
        kly_environment_read(kly_kdl_child(&x->root, "environment"), &e);
        e.sky.time_of_day = 19.2f;
        e.sky.turbidity = 7.0f;
        e.sky.cloud_coverage = 0.9f;
        e.grade.saturation = 0.4f;
        e.grade.temperature = -0.8f;
        e.exposure = 2.0f;
        for (KlyKdlNode *c = x->root.first_child; c; c = c->next)
            if (strcmp(c->name, "environment") == 0) c->name = "environment_shipped";
        kly_environment_write(&e, x, NULL);
    }
    KLY_REQUIRE(kly_project_save(p, root));
    kly_project_destroy(p);
}

static bool with_art; /* walk_digests copies the art packs too */

static void walk_digests(const char *name, uint32_t workers, bool renderer, int every, int frames, uint64_t *out, int ticks,
                         KlyStateDigest *first) {
    char root[512];
    rf_copy_example_with(rf_dir(name, root, sizeof root), with_art);
    if (restyle) restyle_worlds(root);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = "",
                                                           .renderer = renderer, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_new_game(rt));
    bool draw = renderer && kly_runtime_renderer(rt);
    enum { W = 64, H = 36 };
    uint8_t *px = kly_alloc(W * H * 4);
    KlyStateDigest d = { 0 };
    rf_key(rt, KLY_KEY_D, true);
    for (int t = 0; t < ticks; ++t) {
        kly_runtime_tick(rt);
        for (int f = 0; draw && t % every == 0 && f < frames; ++f) KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
        kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &d);
        out[t] = d.hash;
        if (first && t == 0) kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, first);
    }
    kly_digest_free(&d);
    kly_free(px);
    kly_runtime_destroy(rt);
}

KLY_TEST(example_rendering_leaves_the_simulation_alone) {
    enum { T = 240 };
    uint64_t *a = kly_alloc(sizeof(uint64_t) * T), *b = kly_alloc(sizeof(uint64_t) * T), *c = kly_alloc(sizeof(uint64_t) * T);
    KlyStateDigest da = { 0 }, db = { 0 };
    walk_digests("jac-sim-none", KLY_RUNTIME_NO_THREADS, false, 1, 0, a, T, &da);
    walk_digests("jac-sim-one", 1, true, 2, 1, b, T, &db);
    walk_digests("jac-sim-two", 4, true, 3, 2, c, T, NULL);
    KlyDigestCell ca, cb;
    if (kly_digest_first_diff(&da, &db, &ca, &cb))
        fprintf(stderr, "    after the first tick, %016llx %s differs (%016llx without a renderer, %016llx with)\n",
                (unsigned long long)ca.guid, ca.name ? ca.name : cb.name, (unsigned long long)ca.hash,
                (unsigned long long)cb.hash);
    kly_digest_free(&da);
    kly_digest_free(&db);
    int first_b = -1, first_c = -1;
    for (int t = 0; t < T; ++t) {
        if (first_b < 0 && a[t] != b[t]) first_b = t;
        if (first_c < 0 && a[t] != c[t]) first_c = t;
    }
    if (first_b >= 0 || first_c >= 0) fprintf(stderr, "    digests differ from tick %d (every other tick) / %d (twice every third)\n", first_b, first_c);
    KLY_EXPECT_EQ_INT(first_b, -1);
    KLY_EXPECT_EQ_INT(first_c, -1);
    kly_free(a);
    kly_free(b);
    kly_free(c);
}

/* ---- environment and lights ---- */

/* View 0 follows a camera of its own in the hall (zone-local eye and target). */
static void hall_camera(KlyRuntime *rt, KlyVec3 eye, KlyVec3 at) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyWorld *w = kly_runtime_world(rt, "Main");
    KlyEntity e = kly_entity_new(ecs);
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, kly_world_zone_at_cell(w, kly_iv3(0, 0, 0)))));
    kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), kly_world_entity(w)));
    kly_set(ecs, e, KlyTransform, { eye, kly_quat_look_rotation(kly_v3_norm(kly_v3_sub(at, eye)), kly_v3(0, 1, 0)), { 1, 1, 1 } });
    kly_entity_set_name(ecs, e, "test_cam");
    kly_set(ecs, e, KlyCamera, { 70.0f, 0.05f, 500.0f });
    kly_runtime_view_follow_camera(rt, 0, "test_cam");
}

static void image_stats(const uint8_t *px, uint32_t n, double *lum, double *warm) {
    double l = 0, wm = 0;
    for (uint32_t i = 0; i < n; ++i) {
        l += 0.2126 * px[i * 4] + 0.7152 * px[i * 4 + 1] + 0.0722 * px[i * 4 + 2];
        wm += (double)px[i * 4] - (double)px[i * 4 + 2];
    }
    *lum = l / n;
    *warm = wm / n;
}

/* The hall's KlyLights reach the renderer: with them the room is brighter
 * and warmer than with their intensity at 0. */
KLY_TEST(example_lamps_light_the_hall) {
    char root[512];
    rf_copy_example(rf_dir("jac-lamps", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, lamp test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KlySettings *s = kly_runtime_settings(rt);
    kly_setting_set_bool(s, "render.post.auto_exposure", false); /* the same exposure both times */
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KLY_EXPECT(kly_runtime_settle(rt, 3));
    hall_camera(rt, kly_v3(17.0f, 2.0f, 16.0f), kly_v3(9.0f, 0.5f, 9.0f));
    kly_runtime_run_ticks(rt, 10);
    enum { W = 128, H = 72 };
    uint8_t *lit = kly_alloc(W * H * 4), *dark = kly_alloc(W * H * 4);
    render_textured(rt, W, H, lit);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    uint32_t lamps = 0;
    for (uint64_t i = 0; i < 3; ++i) {
        KlyEntity e = kly_entity_by_guid(ecs, HALL_LAMP_GUID + i);
        KlyLight *l = e ? kly_get_mut(ecs, e, KlyLight) : NULL;
        if (!l) continue;
        l->intensity = 0;
        lamps++;
    }
    KLY_EXPECT_EQ_INT(lamps, 3);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, dark));
    double ll, lw, dl, dw;
    image_stats(lit, W * H, &ll, &lw);
    image_stats(dark, W * H, &dl, &dw);
    fprintf(stderr, "    hall: lamps on lum %.1f warm %.1f, off lum %.1f warm %.1f\n", ll, lw, dl, dw);
    KLY_EXPECT(ll > dl + 3.0);
    KLY_EXPECT(lw > dw + 1.0);
    kly_free(lit);
    kly_free(dark);
    kly_runtime_destroy(rt);
}

/* Sky, grade and exposure are presentation: worlds with another sky,
 * clouds and grade simulate tick for tick like the shipped ones while they
 * render. */
KLY_TEST(example_sky_and_grade_leave_the_simulation_alone) {
    enum { T = 90 };
    uint64_t *a = kly_alloc(sizeof(uint64_t) * T), *b = kly_alloc(sizeof(uint64_t) * T);
    walk_digests("jac-sky-shipped", 2, true, 2, 1, a, T, NULL);
    restyle = true;
    walk_digests("jac-sky-restyled", 2, true, 2, 1, b, T, NULL);
    restyle = false;
    int first = -1;
    for (int t = 0; t < T; ++t)
        if (first < 0 && a[t] != b[t]) first = t;
    KLY_EXPECT_EQ_INT(first, -1);
    kly_free(a);
    kly_free(b);
}

/* ---- the architecture kit and the art packs ---- */

typedef KlyVec(float) TriVec; /* x0 y0 z0 x1 y1 z1 x2 y2 z2 per triangle */

typedef struct SealCtx {
    const KlyTileset *ts;
    TriVec *cols;              /* horizontal-ish triangles per cell column */
    int32_t x0, z0, nx, nz;
    TriVec piece[KLY_ARRAY_COUNT(kit_pieces)];
    bool built[KLY_ARRAY_COUNT(kit_pieces)];
} SealCtx;

/* A kit piece's triangles that face up or down (all parts, dressing too:
 * what is drawn). */
static const TriVec *piece_tris(SealCtx *c, const char *mesh) {
    for (size_t i = 0; i < KLY_ARRAY_COUNT(kit_pieces); ++i) {
        char rel[96];
        snprintf(rel, sizeof rel, "kit/%s.gltf", kit_pieces[i].name);
        if (strcmp(rel, mesh) != 0) continue;
        if (!c->built[i]) {
            KitMesh m = { 0 };
            kit_pieces[i].build(&m);
            for (int mat = 0; mat < MAT_COUNT; ++mat)
                for (int d = 0; d < 2; ++d) {
                    const KitPart *k = &m.part[mat][d];
                    for (uint32_t t = 0; t + 2 < k->idx.len; t += 3) {
                        const float *a = &k->pos.data[k->idx.data[t] * 3], *b = &k->pos.data[k->idx.data[t + 1] * 3],
                                    *e = &k->pos.data[k->idx.data[t + 2] * 3];
                        float u[3], v[3], n[3];
                        v3sub(u, b, a);
                        v3sub(v, e, a);
                        v3cross(n, u, v);
                        float len = sqrtf(v3dot(n, n));
                        if (len <= 0 || fabsf(n[1]) < 0.5f * len) continue;
                        for (int q = 0; q < 3; ++q) kly_vec_push(&c->piece[i], a[q]);
                        for (int q = 0; q < 3; ++q) kly_vec_push(&c->piece[i], b[q]);
                        for (int q = 0; q < 3; ++q) kly_vec_push(&c->piece[i], e[q]);
                    }
                }
            kit_mesh_free(&m);
            c->built[i] = true;
        }
        return &c->piece[i];
    }
    return NULL;
}

static void seal_tile(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell cell) {
    SealCtx *c = user;
    if (layer != KLY_TILE_LAYER_STRUCTURE || cell.tile >= c->ts->tiles.len || !c->ts->tiles.data[cell.tile].mesh) return;
    const TriVec *tris = piece_tris(c, c->ts->tiles.data[cell.tile].mesh);
    KLY_REQUIRE(tris != NULL);
    /* placed like the runtime places tiles (rt_zone_static_instances) */
    const double *g = c->ts->grid;
    uint8_t xf = cell.xform & KLY_XFORM_MASK;
    KlyMat4 m = kly_mat4_trs(kly_v3((float)((x + 0.5) * g[0]), (float)(y * g[1]), (float)((z + 0.5) * g[2])),
                             kly_quat_axis_angle(kly_v3(0, 1, 0), (float)(xf & KLY_XFORM_ROT_MASK) * (KLY_PI * 0.5f)),
                             kly_v3((xf & KLY_XFORM_MIRROR) ? -1.0f : 1.0f, 1, 1));
    TriVec *col = &c->cols[(z - c->z0) * c->nx + (x - c->x0)];
    for (uint32_t i = 0; i < tris->len; i += 3) {
        KlyVec3 p = kly_mat4_mul_point(m, kly_v3(tris->data[i], tris->data[i + 1], tris->data[i + 2]));
        kly_vec_push(col, p.x);
        kly_vec_push(col, p.y);
        kly_vec_push(col, p.z);
    }
}

/* Heights of the surfaces straight above / below (x, from_y, z) in the
 * columns around cell (cx, cz): the nearest above and below, or +-1e9. */
static void vertical_hits(const SealCtx *c, int32_t cx, int32_t cz, float x, float y, float z, float *up, float *down) {
    *up = 1e9f, *down = -1e9f;
    for (int32_t dz = -1; dz <= 1; ++dz)
        for (int32_t dx = -1; dx <= 1; ++dx) {
            int32_t ix = cx + dx - c->x0, iz = cz + dz - c->z0;
            if (ix < 0 || iz < 0 || ix >= c->nx || iz >= c->nz) continue;
            const TriVec *col = &c->cols[iz * c->nx + ix];
            for (uint32_t t = 0; t + 8 < col->len; t += 9) {
                const float *a = &col->data[t], *b = &col->data[t + 3], *e = &col->data[t + 6];
                float d = (b[0] - a[0]) * (e[2] - a[2]) - (e[0] - a[0]) * (b[2] - a[2]);
                if (fabsf(d) < 1e-9f) continue;
                float l1 = ((x - a[0]) * (e[2] - a[2]) - (e[0] - a[0]) * (z - a[2])) / d;
                float l2 = ((b[0] - a[0]) * (z - a[2]) - (x - a[0]) * (b[2] - a[2])) / d;
                if (l1 < -1e-5f || l2 < -1e-5f || l1 + l2 > 1.0f + 1e-5f) continue;
                float h = a[1] + l1 * (b[1] - a[1]) + l2 * (e[1] - a[1]);
                if (h > y && h < *up) *up = h;
                if (h < y && h > *down) *down = h;
            }
        }
}

/* The rooms are closed: from anywhere inside one, up to the walls' faces
 * (walls stand in the middle of their cells, 0.4 m thick), straight up is
 * a ceiling and straight down a floor. The kit's floors and ceilings once
 * covered only their own cells, so a 0.8 m strip along every wall was
 * open: the sky showed as bright lines where walls met the ceiling. */
KLY_TEST(example_rooms_are_closed_up_to_their_walls) {
    KlyTileset ts;
    KLY_REQUIRE(interior_tileset(&ts));
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    KLY_REQUIRE(example_rooms(b));
    KlyCellBox box;
    KLY_REQUIRE(kly_tile_grid_bounds(g, &box));
    SealCtx c = { .ts = &ts, .x0 = box.min[0], .z0 = box.min[2], .nx = box.max[0] - box.min[0], .nz = box.max[2] - box.min[2] };
    c.cols = kly_alloc(sizeof(TriVec) * (size_t)(c.nx * c.nz));
    memset(c.cols, 0, sizeof(TriVec) * (size_t)(c.nx * c.nz));
    kly_tile_grid_visit(g, box, seal_tile, &c);
    int32_t floor_tile = kly_tileset_find_tile(&ts, "floor");
    KLY_REQUIRE(floor_tile >= 0);
    const double *gs = ts.grid;
    uint32_t points = 0, open_up = 0, open_down = 0;
    for (int32_t z = box.min[2]; z < box.max[2]; ++z)
        for (int32_t x = box.min[0]; x < box.max[0]; ++x) {
            if (kly_tile_grid_get(g, x, 0, z, KLY_TILE_LAYER_STRUCTURE).tile != (uint16_t)floor_tile) continue;
            /* the floor cell and 0.75 m around it: short of the faces of
             * the walls in the cells next to it */
            for (int i = 0; i <= 14; ++i)
                for (int j = 0; j <= 14; ++j) {
                    float px = (float)((x + 0.5) * gs[0]) - 1.75f + 0.25f * (float)i;
                    float pz = (float)((z + 0.5) * gs[2]) - 1.75f + 0.25f * (float)j;
                    float up, down;
                    vertical_hits(&c, x, z, px, 1.0f, pz, &up, &down);
                    points++;
                    if (up > 4.5f) { /* one storey: the ceiling at 4 m */
                        if (open_up < 5) fprintf(stderr, "    open above %.2f %.2f\n", (double)px, (double)pz);
                        open_up++;
                    }
                    if (down < -0.5f || down > 0.25f) {
                        if (open_down < 5) fprintf(stderr, "    no floor under %.2f %.2f (%.2f)\n", (double)px, (double)pz, (double)down);
                        open_down++;
                    }
                }
        }
    KLY_EXPECT(points > 10000);
    KLY_EXPECT_EQ_INT(open_up, 0);
    KLY_EXPECT_EQ_INT(open_down, 0);
    for (int32_t i = 0; i < c.nx * c.nz; ++i) kly_vec_free(&c.cols[i]);
    kly_free(c.cols);
    for (size_t i = 0; i < KLY_ARRAY_COUNT(kit_pieces); ++i) kly_vec_free(&c.piece[i]);
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
}

/* The kit's textures are the generator's own PNGs, small (the image
 * importer decodes them: example_runs_without_its_art_packs). */
KLY_TEST(example_kit_textures_are_small_pngs) {
    size_t total = 0;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(textures); ++i) {
        ByteVec png = { 0 };
        texture_png(&textures[i], &png);
        KLY_EXPECT(png.len > 1000 && png.len < 64 * 1024);
        total += png.len;
        kly_vec_free(&png);
    }
    fprintf(stderr, "    kit textures: %zu bytes\n", total);
    KLY_EXPECT(total < 160 * 1024);
}

static uint32_t art_entities(KlyRuntime *rt, uint64_t first, uint32_t n, uint32_t *with_collider) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    uint32_t found = 0;
    for (uint64_t i = 0; i < n; ++i) {
        KlyEntity e = kly_entity_by_guid(ecs, first + i);
        if (!e) continue;
        found++;
        if (kly_get(ecs, e, KlyCollider) || kly_get(ecs, e, KlyRigidBody)) (*with_collider)++;
    }
    return found;
}

/* Without the art packs (the repository as cloned) the example loads,
 * cooks its own kit and places the dressing, whose pack models are simply
 * missing; nothing dressing places collides. */
KLY_TEST(example_runs_without_its_art_packs) {
    char root[512];
    rf_copy_example(rf_dir("jac-no-art", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .assets = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    KlyAssetDb *db = kly_runtime_assets(rt);
    KLY_REQUIRE(db != NULL);
    for (size_t i = 0; i < KLY_ARRAY_COUNT(kit_pieces); ++i) {
        char rel[96];
        snprintf(rel, sizeof rel, "kit/%s.gltf", kit_pieces[i].name);
        KLY_EXPECT(kly_assets_find(db, rel) == asset_guid(rel));
    }
    for (size_t i = 0; i < KLY_ARRAY_COUNT(art_models); ++i) KLY_EXPECT(kly_assets_by_guid(db, art_guid(base_name(art_models[i].src))) == 0);
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KLY_EXPECT(kly_runtime_settle(rt, 3));
    for (size_t i = 0; i < KLY_ARRAY_COUNT(textures); ++i) { /* the generator's PNGs decode */
        char rel[96];
        snprintf(rel, sizeof rel, "kit/textures/%s.png", textures[i].name);
        KlyAssetInfo info;
        KLY_EXPECT(kly_assets_info(db, asset_guid(rel), &info) && info.cook_state == KLY_COOK_READY && info.warnings == 0);
    }
    KLY_EXPECT(kly_runtime_settle(rt, 3));
    uint32_t colliders = 0;
    KLY_EXPECT(art_entities(rt, DRESS_HALL_GUID, 64, &colliders) >= 10);
    KLY_EXPECT(art_entities(rt, DRESS_GALLERY_GUID, 64, &colliders) >= 10);
    KLY_EXPECT_EQ_INT(colliders, 0);
    kly_runtime_destroy(rt);
}

/* The Outdoors world scatters a foliage type drawn from a pack model
 * (KlyFoliageType.mesh, KayKit's stones): the settings name the model's
 * GUID and the zones hold instances of it, packs or not (without them it
 * draws nothing). Its trees are the built-in species, every one of them
 * scattered somewhere. */
KLY_TEST(example_scatters_model_foliage_from_the_art_packs) {
    KlyTerrainSettings s = outdoor_settings();
    uint32_t model_types = 0, species = 0;
    for (uint32_t i = 0; i < s.foliage_count; ++i) {
        if (kly_foliage_shape_is_tree((KlyFoliageShape)s.foliage[i].shape) && !s.foliage[i].mesh) species |= 1u << s.foliage[i].shape;
        if (!s.foliage[i].mesh) continue;
        model_types++;
        bool known = false;
        for (size_t m = 0; m < KLY_ARRAY_COUNT(art_models); ++m) known |= art_guid(base_name(art_models[m].src)) == s.foliage[i].mesh;
        KLY_EXPECT(known);
    }
    KLY_EXPECT_EQ_INT(model_types, 1);
    KLY_EXPECT_EQ_INT(species, (1u << KLY_FOLIAGE_TREE) | (1u << KLY_FOLIAGE_PINE) | (1u << KLY_FOLIAGE_BIRCH) | (1u << KLY_FOLIAGE_ROUND_TREE) |
                                   (1u << KLY_FOLIAGE_SPRUCE) | (1u << KLY_FOLIAGE_DEAD_TREE));
    char src[512];
    rf_example_dir(src, sizeof src);
    RfNameList files = { 0 };
    rf_list_files(src, "worlds/Outdoors/zones", &files);
    uint32_t stones = 0, spruces = 0, birches = 0;
    kly_vec_foreach(char *, f, &files) {
        size_t n;
        char *text = rf_read_rel(src, *f, &n);
        if (!text) continue;
        stones += strstr(text, "type \"kaykit stone\"") != NULL;
        spruces += strstr(text, "type \"spruce\"") != NULL;
        birches += strstr(text, "type \"birch\"") != NULL;
        kly_free(text);
    }
    rf_free_list(&files);
    KLY_EXPECT(stones > 0 && spruces > 0 && birches > 0);
}

/* With the art packs installed (zig build example-assets -Dfetch-art), the
 * example cooks every pack model under the GUID its zones and foliage
 * types name, draws them (the hall's sitting corner looks different with
 * them), and plays tick for tick as without them. Skipped when the packs
 * aren't installed. */
KLY_TEST(example_draws_its_art_packs_and_plays_the_same) {
    if (!rf_example_has_art()) {
        fprintf(stderr, "    note: art packs not installed (zig build example-assets -Dfetch-art), test skipped\n");
        return;
    }
    char root[512];
    uint8_t *px[2] = { NULL, NULL };
    enum { W = 128, H = 72 };
    for (int art = 0; art < 2; ++art) {
        rf_copy_example_with(rf_dir(art ? "jac-art" : "jac-art-none", root, sizeof root), art == 1);
        KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                               .renderer = true, .assets = true, .cook_assets = true });
        KLY_REQUIRE(rt != NULL);
        KlyAssetDb *db = kly_runtime_assets(rt);
        KLY_REQUIRE(db != NULL);
        for (size_t i = 0; art && i < KLY_ARRAY_COUNT(art_models); ++i) {
            char rel[160];
            art_rel(&art_models[i], rel, sizeof rel);
            KlyAssetInfo info;
            KLY_EXPECT(kly_assets_find(db, rel) == asset_guid(rel));
            KLY_EXPECT(kly_assets_info(db, asset_guid(rel), &info) && info.cook_state != KLY_COOK_FAILED);
        }
        if (!kly_runtime_renderer(rt)) {
            fprintf(stderr, "    note: no Vulkan device, art pack render skipped\n");
            kly_runtime_destroy(rt);
            break;
        }
        kly_setting_set_bool(kly_runtime_settings(rt), "render.post.auto_exposure", false);
        KLY_REQUIRE(kly_runtime_new_game(rt));
        KLY_EXPECT(kly_runtime_settle(rt, 3));
        hall_camera(rt, kly_v3(16.2f, 1.7f, 21.3f), kly_v3(20.5f, 0.6f, 25.0f));
        kly_runtime_run_ticks(rt, 10);
        px[art] = kly_alloc(W * H * 4);
        render_textured(rt, W, H, px[art]);
        kly_runtime_destroy(rt);
    }
    if (px[0] && px[1]) {
        uint32_t differ = 0;
        for (uint32_t i = 0; i < W * H; ++i) {
            int d = 0;
            for (int c = 0; c < 3; ++c) d += abs((int)px[0][i * 4 + c] - (int)px[1][i * 4 + c]);
            differ += d > 24;
        }
        fprintf(stderr, "    sitting corner: %u of %u pixels differ with the packs\n", differ, W * H);
        KLY_EXPECT(differ > W * H / 50);
    }
    kly_free(px[0]);
    kly_free(px[1]);
    /* the game: the same digests with and without */
    enum { T = 120 };
    uint64_t *a = kly_alloc(sizeof(uint64_t) * T), *b = kly_alloc(sizeof(uint64_t) * T);
    walk_digests("jac-art-walk-none", 2, false, 1, 0, a, T, NULL);
    with_art = true;
    walk_digests("jac-art-walk", 2, false, 1, 0, b, T, NULL);
    with_art = false;
    int first = -1;
    for (int t = 0; t < T; ++t)
        if (first < 0 && a[t] != b[t]) first = t;
    KLY_EXPECT_EQ_INT(first, -1);
    kly_free(a);
    kly_free(b);
}
