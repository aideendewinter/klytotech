/* Terrain on the GPU (lavapipe in CI, skipped without a device): splat
 * colours, holes and heights in rendered pixels, incremental chunk uploads,
 * LOD, foliage, and no leaks. Kept apart from test_terrain.c because the
 * RHI headers can't share a translation unit with the ECS headers. */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/render_graph.h"
#include "kly/rhi.h"
#include "kly/terrain_render.h"

#include <stdio.h>
#include <stdlib.h>

static KlyRhi *gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_terrain_render", .validation = KLY_RHI_VALIDATION_ON });
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "terrain GPU tests on a Vulkan device" : "no Vulkan device, terrain GPU tests skipped");
        noted = true;
    }
    return rhi;
}

static void gpu_done(KlyRhi *rhi) {
    kly_rhi_wait_idle(rhi);
    uint32_t live[4];
    kly_rhi_live_counts(rhi, live);
    KLY_EXPECT_EQ_INT(live[0] + live[1] + live[2] + live[3], 0);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
}

typedef struct ClearData { int unused; } ClearData;
static void exec_nothing(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    KLY_UNUSED(cmd), KLY_UNUSED(ctx), KLY_UNUSED(data);
}

typedef struct CopyTex { KlyRgTexture src; KlyRgBuffer dst; } CopyTex;
static void exec_copy(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyTex *d = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

enum { W = 96, H = 96 };

static float g_time; /* presentation seconds of render() (wind) */

/* Renders the terrain for a camera into rgba (W x H). */
static void render(KlyRhi *rhi, KlyTerrainRenderer *tr, KlyTerrain *t, KlyDVec3 eye, KlyVec3 forward, KlyVec3 up,
                   uint8_t *rgba) {
    KlyBuffer rb = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "rb" });
    kly_rhi_frame_begin(rhi);
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyRgTexture color = kly_rg_texture(g, "color", &(KlyRgTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = W, .height = H });
    KlyRgTexture depth = kly_rg_texture(g, "depth", &(KlyRgTextureDesc){ .format = KLY_FORMAT_D32_FLOAT, .width = W, .height = H });
    ClearData cd = { 0 };
    KlyRgPass p = kly_rg_add_pass(g, "clear", KLY_QUEUE_GRAPHICS, exec_nothing, &cd, sizeof cd);
    float sky[4] = { 0.1f, 0.2f, 0.9f, 1.0f };
    kly_rg_color(g, p, 0, color, KLY_LOAD_CLEAR, sky);
    kly_rg_depth(g, p, depth, KLY_LOAD_CLEAR, 1.0f, true);
    KlyTerrainView v = {
        .view = kly_mat4_look_at(kly_v3(0, 0, 0), forward, up),
        .proj = kly_mat4_perspective(70 * KLY_DEG2RAD, 1.0f, 0.5f, 2000.0f),
        .camera = eye,
        .sun_direction = kly_v3(0, 1, 0),
        .sun_color = kly_v3(0.8f, 0.8f, 0.8f),
        .ambient = kly_v3(0.2f, 0.2f, 0.2f),
        .time = g_time,
    };
    kly_terrain_render_add(g, tr, t, &v, color, depth, "terrain");
    CopyTex c = { color, kly_rg_import_buffer(g, "readback", rb, W * H * 4, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass cp = kly_rg_add_pass(g, "copy", KLY_QUEUE_GRAPHICS, exec_copy, &c, sizeof c);
    kly_rg_use_texture(g, cp, color, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, cp, c.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    memcpy(rgba, kly_rhi_buffer_map(rhi, rb), W * H * 4);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, rb);
}

static const uint8_t *px(const uint8_t *rgba, int x, int y) { return &rgba[(y * W + x) * 4]; }

/* KLY_TEST_DUMP_DIR=dir: renders are also written there as <name>.ppm (to look at). */
static void dump(const uint8_t *rgba, int w, int h, const char *name) {
    const char *dir = getenv("KLY_TEST_DUMP_DIR");
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; ++i) fwrite(&rgba[i * 4], 1, 3, f);
    fclose(f);
}
static bool is_sky(const uint8_t *p) { return p[2] > 180 && p[0] < 60; }
static bool is_red(const uint8_t *p) { return p[0] > p[1] + 40 && p[0] > p[2] + 40; }
static bool is_green(const uint8_t *p) { return p[1] > p[0] + 40 && p[1] > p[2] + 40; }

/* One 128 m column (no world: default cells), green layer 0, red layer 1. */
static KlyTerrain *make_terrain(void) {
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 65;
    s.layer_count = 2;
    s.layers[0].color = kly_v4(0.1f, 0.9f, 0.1f, 1);
    s.layers[1].color = kly_v4(0.9f, 0.1f, 0.1f, 1);
    s.layers[0].detail = s.layers[1].detail = 0;
    s.foliage_count = 1;
    s.foliage[0] = (KlyFoliageType){ .name = "post", .layer = 0, .density = 0.001f, .max_slope_deg = 90, .min_height = -999,
                                     .max_height = 999, .min_scale = 1, .max_scale = 1, .size = 6, .shape = KLY_FOLIAGE_TREE,
                                     .color = { 0.95f, 0.95f, 0.1f, 1 } };
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .settings = &s });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
    return t;
}

KLY_TEST(terrain_gpu_draws_splat_layers_holes_and_heights) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyTerrain *t = make_terrain();
    /* red stripe across the west half, a hole in the east half */
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_CONSTANT, .radius = 12, .strength = 1, .layer = 1 }, 32, 64, NULL);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_HOLE, .falloff = KLY_FALLOFF_CONSTANT, .radius = 12, .strength = 1 }, 96, 64, NULL);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, 0, 0);
    KLY_REQUIRE(tr != NULL);
    uint8_t *img = kly_alloc(W * H * 4);
    /* top-down over the middle of the column: +X to the right, -Z up */
    render(rhi, tr, t, kly_dv3(64, 90, 64), kly_v3(0, -1, 0), kly_v3(0, 0, -1), img);
    int cx = W / 2, cy = H / 2;
    /* x = 32 (red) is a quarter of the way in; x = 96 (hole) three quarters */
    float m_per_px = 2.0f * 90.0f * 0.7002f / W; /* tan(35 deg) */
    int red_x = cx - (int)(32 / m_per_px), hole_x = cx + (int)(32 / m_per_px);
    KLY_EXPECT(is_red(px(img, red_x, cy)));
    KLY_EXPECT(is_sky(px(img, hole_x, cy)));            /* through the hole */
    KLY_EXPECT(is_green(px(img, cx, cy - (int)(40 / m_per_px))));
    KLY_EXPECT(is_green(px(img, cx, cy + (int)(40 / m_per_px))));
    KlyTerrainRenderStats st = kly_terrain_render_stats(tr);
    KLY_EXPECT_EQ_INT(st.tiles, 1);
    KLY_EXPECT_EQ_INT(st.chunk_uploads, 4);
    KLY_EXPECT(st.chunks_drawn == 4);
    /* heights: from the side at 3 m, a 30 m hill rises above the horizon */
    for (int i = 0; i < 40; ++i)
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 20, .strength = 1 }, 64, 40, NULL);
    float hill;
    KLY_REQUIRE(kly_terrain_height_at(t, 64, 40, &hill));
    KLY_EXPECT(hill > 25.0f);
    render(rhi, tr, t, kly_dv3(64, 3, 140), kly_v3(0, 0, -1), kly_v3(0, 1, 0), img);
    uint32_t above_centre = 0, above_side = 0;
    for (int y = 0; y < H / 2 - 4; ++y) {
        above_centre += !is_sky(px(img, W / 2, y));
        above_side += !is_sky(px(img, 4, y));
    }
    KLY_EXPECT(above_centre > 4); /* the hill */
    KLY_EXPECT_EQ_INT(above_side, 0);
    /* only the chunks the brush touched were uploaded again */
    KlyTerrainRenderStats st2 = kly_terrain_render_stats(tr);
    KLY_EXPECT(st2.chunk_uploads > st.chunk_uploads && st2.chunk_uploads < st.chunk_uploads + 4 + 1);
    kly_free(img);
    kly_terrain_renderer_release(tr, t);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    gpu_done(rhi);
}

KLY_TEST(terrain_gpu_lod_reduces_triangles_with_distance) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 257;
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .settings = &s });
    for (int z = 0; z < 2; ++z)
        for (int x = 0; x < 2; ++x) kly_terrain_tile_create(t, kly_terrain_column(x, z), 0.0);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_NOISE, .radius = 120, .strength = 1, .seed = 2, .noise_scale = 20 }, 128, 128, NULL);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, 0, 0);
    uint8_t *img = kly_alloc(W * H * 4);
    render(rhi, tr, t, kly_dv3(128, 120, 128), kly_v3(0, -1, 0), kly_v3(0, 0, -1), img);
    KlyTerrainRenderStats near = kly_terrain_render_stats(tr);
    render(rhi, tr, t, kly_dv3(128, 1500, 128), kly_v3(0, -1, 0), kly_v3(0, 0, -1), img);
    KlyTerrainRenderStats far = kly_terrain_render_stats(tr);
    KLY_EXPECT(far.chunks_drawn == 4 * 64 && near.chunks_drawn > 0 && near.chunks_drawn < far.chunks_drawn); /* frustum culled */
    KLY_EXPECT(far.triangles * 8 / far.chunks_drawn < near.triangles / near.chunks_drawn);
    fprintf(stderr, "    note: 4 x 257^2 tiles: %llu triangles at 120 m, %llu at 1500 m\n", (unsigned long long)near.triangles,
            (unsigned long long)far.triangles);
    /* looking away culls every chunk */
    render(rhi, tr, t, kly_dv3(128, 300, 128), kly_v3(0, 1, 0), kly_v3(0, 0, -1), img);
    KLY_EXPECT_EQ_INT(kly_terrain_render_stats(tr).chunks_drawn, 0);
    kly_free(img);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    gpu_done(rhi);
}

KLY_TEST(terrain_gpu_draws_foliage) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyTerrain *t = make_terrain();
    /* hand-placed instances (zone 0 = the world origin without a world) */
    KlyFoliageInstance inst[3] = {
        { { 64, 0, 64 }, 0, 2, 0 }, { { 70, 0, 60 }, 1, 2, 0 }, { { 58, 0, 68 }, 2, 2, 0 },
    };
    kly_terrain_set_foliage(t, 0, inst, 3);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, 0, 0);
    uint8_t *img = kly_alloc(W * H * 4);
    render(rhi, tr, t, kly_dv3(64, 6, 85), kly_v3(0, 0, -1), kly_v3(0, 1, 0), img);
    dump(img, W, H, "trees");
    uint32_t yellow = 0;
    for (int i = 0; i < W * H; ++i) yellow += img[i * 4] > 70 && img[i * 4 + 1] > 70 && img[i * 4 + 2] * 2 < img[i * 4];
    KLY_EXPECT(yellow > 50);
    KLY_EXPECT_EQ_INT(kly_terrain_render_stats(tr).foliage_instances, 3);
    kly_free(img);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    gpu_done(rhi);
}

/* Grass blades are cards with a triangle per side whose normals are bent
 * up and out over the clump (never flipped by facing). Seen from either
 * side, the sun from above lights the clump the same: the side facing
 * away from the camera must not be drawn as well, darker, over the lit
 * one (cards drawn as dark blocks). Roots are darker than tips by design
 * (occlusion, the root-to-tip gradient), so the check compares the two
 * views and the brightest part of the clump. */
KLY_TEST(terrain_gpu_grass_cards_lit_from_both_sides) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyTerrain *t = make_terrain();
    KlyTerrainSettings s = *kly_terrain_settings(t);
    s.foliage[0].shape = KLY_FOLIAGE_GRASS;
    kly_terrain_set_settings(t, &s);
    KlyFoliageInstance inst[1] = { { { 64, 0, 64 }, 0.35f, 1, 0 } };
    kly_terrain_set_foliage(t, 0, inst, 1);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, 0, 0);
    uint8_t *img = kly_alloc(W * H * 4);
    double mean[2] = { 0, 0 };
    uint32_t count[2] = { 0, 0 }, bright[2] = { 0, 0 };
    for (int side = 0; side < 2; ++side) {
        float dz = side ? -1.0f : 1.0f;
        render(rhi, tr, t, kly_dv3(64, 3, 64 + 9 * dz), kly_v3_norm(kly_v3(0, -0.15f, -dz)), kly_v3(0, 1, 0), img);
        dump(img, W, H, side ? "grass_back" : "grass_front");
        for (int i = 0; i < W * H; ++i) {
            const uint8_t *p = &img[i * 4];
            if (!(p[0] > p[2] + 12 && p[1] > p[2] + 12 && p[0] * 10 > p[1] * 6)) continue; /* the yellow clump */
            count[side]++;
            mean[side] += KLY_MAX(p[0], p[1]);
            bright[side] += p[0] > 150 && p[1] > 150; /* lit from above */
        }
        mean[side] /= KLY_MAX(count[side], 1u);
        fprintf(stderr, "    side %d: %u clump pixels, mean %.0f, %u bright\n", side, count[side], mean[side], bright[side]);
        KLY_EXPECT(count[side] > 150);
        KLY_EXPECT(bright[side] > 60);
        KLY_EXPECT(mean[side] > 120.0);
    }
    KLY_EXPECT(fabs(mean[0] - mean[1]) < 0.2 * KLY_MAX(mean[0], mean[1]));
    kly_free(img);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    gpu_done(rhi);
}

static KlyTerrain *one_type(KlyFoliageType ft, const KlyFoliageInstance *inst, uint32_t n) {
    KlyTerrain *t = make_terrain();
    KlyTerrainSettings s = *kly_terrain_settings(t);
    s.foliage[0] = ft;
    kly_terrain_set_settings(t, &s);
    kly_terrain_set_foliage(t, 0, inst, n);
    return t;
}

static KlyFoliageType plant(KlyFoliageShape shape, float size) {
    return (KlyFoliageType){ .name = "plant", .layer = 0, .density = 0.001f, .max_slope_deg = 90, .min_height = -999,
                             .max_height = 999, .min_scale = 1, .max_scale = 1, .size = size, .shape = shape,
                             .color = { 0.95f, 0.95f, 0.1f, 1 } };
}

/* Wind sways plants with presentation time: two times give different
 * pictures, the same time the same bytes (a pure function of it), and a
 * still wind (or a rigid type) holds them still. */
KLY_TEST(terrain_gpu_foliage_sways_deterministically_with_time) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyFoliageInstance inst[3] = { { { 62, 0, 64 }, 0, 1, 0 }, { { 64, 0, 64 }, 1, 1, 0 }, { { 66, 0, 64 }, 2, 1, 0 } };
    KlyTerrain *t = one_type(plant(KLY_FOLIAGE_TREE, 6), inst, 3);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, 0, 0);
    uint8_t *a = kly_alloc(W * H * 4), *b = kly_alloc(W * H * 4), *c = kly_alloc(W * H * 4);
    KlyDVec3 eye = kly_dv3(64, 4, 76);
    g_time = 1.0f;
    render(rhi, tr, t, eye, kly_v3(0, 0, -1), kly_v3(0, 1, 0), a);
    g_time = 2.3f;
    render(rhi, tr, t, eye, kly_v3(0, 0, -1), kly_v3(0, 1, 0), b);
    g_time = 1.0f;
    render(rhi, tr, t, eye, kly_v3(0, 0, -1), kly_v3(0, 1, 0), c);
    uint32_t moved = 0;
    for (int i = 0; i < W * H * 4; ++i) moved += a[i] != b[i];
    KLY_EXPECT(moved > 20);
    KLY_EXPECT(memcmp(a, c, W * H * 4) == 0);
    KLY_EXPECT(kly_terrain_foliage_sways(t));
    /* no wind: the same picture at any time */
    KlyTerrainSettings s = *kly_terrain_settings(t);
    s.wind.strength = 0;
    kly_terrain_set_settings(t, &s);
    KLY_EXPECT(!kly_terrain_foliage_sways(t));
    g_time = 1.0f;
    render(rhi, tr, t, eye, kly_v3(0, 0, -1), kly_v3(0, 1, 0), a);
    g_time = 2.3f;
    render(rhi, tr, t, eye, kly_v3(0, 0, -1), kly_v3(0, 1, 0), b);
    KLY_EXPECT(memcmp(a, b, W * H * 4) == 0);
    g_time = 0;
    kly_free(a);
    kly_free(b);
    kly_free(c);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    gpu_done(rhi);
}

/* Levels of detail by distance: a near instance draws its first level, a
 * far one a coarser level (fewer triangles, still there), one beyond the
 * type's far distance is not drawn; runs out of view are culled. */
KLY_TEST(terrain_gpu_foliage_levels_of_detail_by_distance) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyFoliageType ft = plant(KLY_FOLIAGE_BUSH, 2);
    ft.lod_distance[0] = 10, ft.lod_distance[1] = 30, ft.max_distance = 60;
    KlyFoliageInstance inst[1] = { { { 64, 0, 64 }, 0, 1, 0 } };
    KlyTerrain *t = one_type(ft, inst, 1);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, 0, 0);
    uint8_t *img = kly_alloc(W * H * 4);
    static const float dist[4] = { 5, 20, 45, 80 };
    uint32_t yellow[4];
    for (int k = 0; k < 4; ++k) {
        render(rhi, tr, t, kly_dv3(64, 1.5, 64 + dist[k]), kly_v3(0, -0.02f, -1), kly_v3(0, 1, 0), img);
        KlyTerrainRenderStats st = kly_terrain_render_stats(tr);
        yellow[k] = 0;
        for (int i = 0; i < W * H; ++i) yellow[k] += img[i * 4] > 60 && img[i * 4 + 1] > 60 && img[i * 4 + 2] * 2 < img[i * 4];
        fprintf(stderr, "    bush at %g m: %u draws, %u instances, %u pixels\n", (double)dist[k], st.foliage_draws,
                st.foliage_instances, yellow[k]);
        KLY_EXPECT_EQ_INT(st.foliage_instances, k < 3 ? 1u : 0u);
        KLY_EXPECT_EQ_INT(st.foliage_draws, k < 3 ? 1u : 0u); /* one level (not at a cross-fade) */
        KLY_EXPECT(k < 3 ? yellow[k] > 0 : yellow[k] == 0);
    }
    /* looking away: the run is culled */
    render(rhi, tr, t, kly_dv3(64, 1.5, 84), kly_v3(0, 0, 1), kly_v3(0, 1, 0), img);
    KLY_EXPECT_EQ_INT(kly_terrain_render_stats(tr).foliage_instances, 0);
    kly_free(img);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    gpu_done(rhi);
}

/* A foliage type drawn from a model: its geometry and levels, its slot's
 * texture sampled by its UVs and cut out where the alpha is low (here the
 * left half of a quad), the base colour factor; nothing until a model is
 * set. */
KLY_TEST(terrain_gpu_draws_model_foliage_with_uv_cut_out) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyFoliageType ft = plant(KLY_FOLIAGE_ROCK, 1);
    ft.mesh = 42;
    KlyFoliageInstance inst[1] = { { { 64, 0, 64 }, 0, 1, 0 } };
    KlyTerrain *t = one_type(ft, inst, 1);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, 0, 0);
    uint8_t *img = kly_alloc(W * H * 4);
    KlyDVec3 eye = kly_dv3(64, 1.5, 68);
    render(rhi, tr, t, eye, kly_v3(0, 0, -1), kly_v3(0, 1, 0), img);
    KLY_EXPECT_EQ_INT(kly_terrain_render_stats(tr).foliage_instances, 0); /* no model yet */
    /* a 2x2 texture: transparent left column, white right column */
    uint8_t texels[16] = { 255, 255, 255, 0, 255, 255, 255, 255, 255, 255, 255, 0, 255, 255, 255, 255 };
    KlyTexture tex = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = 2, .height = 2,
                                                                     .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST, .name = "t" });
    kly_rhi_upload_texture_now(rhi, tex, 0, 0, texels, sizeof texels, KLY_RHI_ACCESS_SHADER_READ);
    /* a 2 m quad facing +Z, u across, standing on the ground */
    KlyVec3 pos[4] = { { -1, 0, 0 }, { 1, 0, 0 }, { 1, 2, 0 }, { -1, 2, 0 } };
    KlyVec3 nrm[4] = { { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 1 } };
    KlyVec2 uv[4] = { { 0.02f, 0.5f }, { 0.98f, 0.5f }, { 0.98f, 0.5f }, { 0.02f, 0.5f } };
    uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    KlyFoliageMesh m = { .key = 1, .lod_count = 1, .lods = { { pos, nrm, uv, NULL, 4, idx, 6 } }, .slot_count = 1,
                         .slots = { { kly_rhi_texture_bindless(rhi, tex), { 0.9f, 0.1f, 0.1f, 1 } } } };
    kly_terrain_renderer_set_foliage_mesh(tr, t, 0, &m);
    KLY_EXPECT(kly_terrain_renderer_has_foliage_mesh(tr, t, 0, 1));
    KLY_EXPECT(!kly_terrain_renderer_has_foliage_mesh(tr, t, 0, 2));
    render(rhi, tr, t, eye, kly_v3(0, 0, -1), kly_v3(0, 1, 0), img);
    dump(img, W, H, "model_foliage");
    KLY_EXPECT_EQ_INT(kly_terrain_render_stats(tr).foliage_instances, 1);
    uint32_t left = 0, right = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const uint8_t *p = px(img, x, y);
            if (is_red(p)) *(x < W / 2 ? &left : &right) += 1;
        }
    fprintf(stderr, "    model quad: %u red pixels left, %u right\n", left, right);
    KLY_EXPECT(right > 200);
    KLY_EXPECT(left < right / 20); /* cut out */
    kly_terrain_renderer_set_foliage_mesh(tr, t, 0, NULL);
    KLY_EXPECT(!kly_terrain_renderer_has_foliage_mesh(tr, t, 0, 1));
    kly_free(img);
    kly_terrain_renderer_destroy(tr);
    kly_rhi_texture_destroy(rhi, tex);
    kly_terrain_destroy(t);
    gpu_done(rhi);
}

/* A model with two variants: each instance draws the one its pick
 * chooses, and a variant's material slot past the fourth keeps its own
 * colour. */
KLY_TEST(terrain_gpu_draws_model_foliage_variants_and_slots) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyFoliageType ft = plant(KLY_FOLIAGE_ROCK, 1);
    ft.mesh = 43;
    /* two instances side by side whose picks differ in their low bit */
    KlyFoliageInstance inst[2] = { { { 62, 0, 64 }, 0, 1, 0 }, { { 66, 0, 64 }, 0, 1, 0 } };
    for (int k = 0; k < 64 && (kly_foliage_instance_pick(&inst[0]) & 1) == (kly_foliage_instance_pick(&inst[1]) & 1); ++k)
        inst[1].pos.z += 0.01f;
    KLY_REQUIRE((kly_foliage_instance_pick(&inst[0]) & 1) != (kly_foliage_instance_pick(&inst[1]) & 1));
    KlyTerrain *t = one_type(ft, inst, 2);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, 0, 0);
    uint8_t *img = kly_alloc(W * H * 4);
    /* a 1.6 m quad facing +Z; variant 0 in slot 0 (red), variant 1 in slot 6 (yellow) */
    KlyVec3 pos[4] = { { -0.8f, 0, 0 }, { 0.8f, 0, 0 }, { 0.8f, 1.6f, 0 }, { -0.8f, 1.6f, 0 } };
    KlyVec3 nrm[4] = { { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 1 } };
    KlyVec2 uv[4] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    uint8_t slot0[4] = { 0, 0, 0, 0 }, slot6[4] = { 6, 6, 6, 6 };
    uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    KlyFoliageMesh m = { .key = 7, .lod_count = 1, .lods = { { pos, nrm, uv, slot0, 4, idx, 6 } }, .variant_count = 2,
                         .slot_count = 7 };
    m.more[0].lod_count = 1;
    m.more[0].lods[0] = (KlyFoliageMeshLod){ pos, nrm, uv, slot6, 4, idx, 6 };
    for (uint32_t k = 0; k < 7; ++k) m.slots[k] = (KlyFoliageMeshSlot){ KLY_BINDLESS_NONE, { 0.2f, 0.2f, 0.9f, 1 } };
    m.slots[0].color = kly_v4(0.9f, 0.1f, 0.1f, 1);
    m.slots[6].color = kly_v4(0.9f, 0.85f, 0.1f, 1);
    kly_terrain_renderer_set_foliage_mesh(tr, t, 0, &m);
    render(rhi, tr, t, kly_dv3(64, 1.0, 70), kly_v3(0, 0, -1), kly_v3(0, 1, 0), img);
    dump(img, W, H, "model_foliage_variants");
    KLY_EXPECT_EQ_INT(kly_terrain_render_stats(tr).foliage_instances, 2);
    uint32_t red[2] = { 0, 0 }, yellow[2] = { 0, 0 };
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const uint8_t *p = px(img, x, y);
            if (is_red(p)) red[x >= W / 2]++;
            if (p[0] > 60 && p[1] > 50 && abs((int)p[0] - (int)p[1]) < 40 && p[2] < p[0] / 2) yellow[x >= W / 2]++;
        }
    fprintf(stderr, "    model variants: red %u / %u, yellow %u / %u (left / right)\n", red[0], red[1], yellow[0], yellow[1]);
    /* one quad of each, on the side its instance stands */
    uint32_t a = kly_foliage_instance_pick(&inst[0]) & 1;
    KLY_EXPECT(a == 0 ? red[0] > 100 && yellow[1] > 100 && red[1] < 10 && yellow[0] < 10
                      : yellow[0] > 100 && red[1] > 100 && yellow[1] < 10 && red[0] < 10);
    kly_free(img);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    gpu_done(rhi);
}

/* ---- motion vectors of the wind (the renderer's velocity stage) ---- */

typedef struct WindHook {
    KlyTerrainRenderer *tr;
    KlyTerrain *t;
    KlyDVec3 eye;
} WindHook;

static void wind_hook(void *user, KlyRenderGraph *g, const KlyRenderHookContext *c) {
    WindHook *h = user;
    KlyTerrainView tv = { .view = c->view, .proj = c->proj, .camera = h->eye, .view_constants = c->view_constants };
    if (c->stage == KLY_RENDER_HOOK_DEPTH) kly_terrain_render_add_depth(g, h->tr, h->t, &tv, c->depth, "terrain depth");
    if (c->stage == KLY_RENDER_HOOK_VELOCITY) {
        tv.prev_view_constants = c->prev_view_constants;
        kly_terrain_render_add_velocity(g, h->tr, h->t, &tv, c->color, c->depth, "terrain velocity");
    }
    if (c->stage == KLY_RENDER_HOOK_OPAQUE && c->view_constants.id) {
        KlyTerrainLighting l = { c->view_constants, c->lights, c->cluster_counts, c->cluster_indices, c->shadow_tiles,
                                 c->sun_shadows, c->local_shadows, c->ao };
        tv.lighting = &l;
        kly_terrain_render_add(g, h->tr, h->t, &tv, c->color, c->depth, "terrain");
    }
}

static float half_to_float(uint16_t h) {
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 0x1fu, m = h & 0x3ffu, x;
    if (e == 0) x = s; /* zero (denormals as zero) */
    else if (e == 31) x = s | 0x7f800000u | (m << 13);
    else x = s | ((e + 112u) << 23) | (m << 13);
    float f;
    memcpy(&f, &x, 4);
    return f;
}

/* Swaying built-in foliage writes motion vectors under TAA (a still
 * camera: only the wind moves): every one small and in the plant's
 * silhouette, none elsewhere; with no wind there are none. Validation
 * (synchronisation included) stays clean. */
KLY_TEST(terrain_gpu_wind_writes_motion_vectors) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyRenderSettings rs = *kly_renderer_settings(r);
    rs.aa = KLY_AA_TAA;
    kly_renderer_set_settings(r, &rs);
    KlyFoliageInstance inst[3] = { { { 62, 0, 64 }, 0, 1, 0 }, { { 64, 0, 64 }, 1, 1, 0 }, { { 66, 0, 64 }, 2, 1, 0 } };
    KlyTerrain *t = one_type(plant(KLY_FOLIAGE_TREE, 6), inst, 3);
    KlyTerrainSettings s = *kly_terrain_settings(t);
    s.wind.strength = 3.0f; /* a gale: plenty of motion */
    kly_terrain_set_settings(t, &s);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
    WindHook h = { tr, t, kly_dv3(64, 3, 78) };
    uint16_t *vel = KLY_NEW_ARRAY(uint16_t, W * H * 2);
    for (int pass = 0; pass < 2; ++pass) {
        KlyViewHistory *hist = kly_view_history_create(r);
        KlyBuffer buf = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "vel" });
        bool drawn = false;
        for (int f = 0; f < 3; f++) {
            KlyRenderGraph *rg = kly_rg_create(rhi);
            kly_rhi_frame_begin(rhi);
            KlyRenderView v = {
                .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, 0.05f, -1), kly_v3(0, 1, 0)),
                .proj = kly_mat4_perspective(50 * KLY_DEG2RAD, 1.0f, 0.1f, 300.0f), .width = W, .height = H,
                .clear_color = { 0.4f, 0.55f, 0.75f, 1 }, .sun_direction = { 0, 1, 0 }, .sun_color = { 1, 1, 1 },
                .ambient = { 0.3f, 0.3f, 0.3f }, .path = KLY_RENDER_PATH_FULL, .camera_position = h.eye,
                .time_s = 0.25f * (float)f, .history = hist, .flags = KLY_VIEW_NO_BLOOM | KLY_VIEW_NO_SHADOWS,
                .hook = wind_hook, .hook_user = &h, .hook_motion = kly_terrain_foliage_sways(t),
            };
            KlyViewOutputs vo = kly_render_add_view(rg, r, &v, "main");
            if (f == 2 && vo.velocity.id) {
                drawn = true;
                CopyTex d = { vo.velocity, kly_rg_import_buffer(rg, "readback", buf, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
                KlyRgPass p = kly_rg_add_pass(rg, "readback", KLY_QUEUE_GRAPHICS, exec_copy, &d, sizeof d);
                kly_rg_use_texture(rg, p, vo.velocity, KLY_RHI_ACCESS_TRANSFER_READ);
                kly_rg_use_buffer(rg, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
            }
            KlySyncPoint sp = kly_rg_execute(rg);
            kly_rhi_frame_end(rhi);
            kly_rhi_sync_wait(rhi, sp);
            kly_rg_destroy(rg);
        }
        /* still air: no motion of its own, so the view may draw no vectors at all */
        KLY_EXPECT(drawn || pass == 1);
        if (drawn) memcpy(vel, kly_rhi_buffer_map(rhi, buf), W * H * 4);
        else memset(vel, 0, W * H * 4);
        kly_rhi_buffer_destroy(rhi, buf);
        kly_view_history_destroy(r, hist);
        uint32_t moving = 0, big = 0;
        for (int i = 0; i < W * H; i++) {
            float vx = half_to_float(vel[i * 2]), vy = half_to_float(vel[i * 2 + 1]);
            if (fabsf(vx) > 1000.0f || (vx == 0 && vy == 0)) continue;
            moving++;
            big += fabsf(vx) > 0.2f || fabsf(vy) > 0.2f;
        }
        fprintf(stderr, "    wind %s: %u pixels with motion\n", pass ? "still" : "gale", moving);
        if (pass == 0) KLY_EXPECT(moving > 20);
        else KLY_EXPECT_EQ_INT(moving, 0);
        KLY_EXPECT_EQ_INT(big, 0);
        s.wind.strength = 0; /* the second pass: still air */
        kly_terrain_set_settings(t, &s);
    }
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_free(vel);
    kly_terrain_renderer_release(tr, t);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}
