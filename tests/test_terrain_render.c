/* Terrain on the GPU (lavapipe in CI, skipped without a device): splat
 * colours, holes and heights in rendered pixels, incremental chunk uploads,
 * LOD, foliage, and no leaks. Kept apart from test_terrain.c because the
 * RHI headers can't share a translation unit with the ECS headers. */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render_graph.h"
#include "kly/rhi.h"
#include "kly/terrain_render.h"

#include <stdio.h>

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
    uint32_t yellow = 0;
    for (int i = 0; i < W * H; ++i) yellow += img[i * 4] > 70 && img[i * 4 + 1] > 70 && img[i * 4 + 2] * 2 < img[i * 4];
    KLY_EXPECT(yellow > 50);
    KLY_EXPECT_EQ_INT(kly_terrain_render_stats(tr).foliage_instances, 3);
    kly_free(img);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    gpu_done(rhi);
}

/* Grass cards are two crossed quads with a triangle per side, both with
 * normals up (lit like the ground). Seen from either side, the sun from
 * above lights the whole card: the side facing away from the camera must
 * not be drawn as well, with its normal flipped down, over the lit one
 * (cards drawn as dark blocks). */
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
    for (int side = 0; side < 2; ++side) {
        float dz = side ? -1.0f : 1.0f;
        render(rhi, tr, t, kly_dv3(64, 3, 64 + 9 * dz), kly_v3_norm(kly_v3(0, -0.15f, -dz)), kly_v3(0, 1, 0), img);
        uint32_t lit = 0, dark = 0;
        for (int i = 0; i < W * H; ++i) {
            const uint8_t *p = &img[i * 4];
            lit += p[0] > 150 && p[1] > 150 && p[2] < 90;                 /* the yellow card, lit from above */
            dark += p[0] > p[2] + 10 && p[0] < 90 && p[1] < 90;          /* the card, unlit */
        }
        if (dark) fprintf(stderr, "    side %d: %u lit, %u dark card pixels\n", side, lit, dark);
        KLY_EXPECT(lit > 200);
        KLY_EXPECT_EQ_INT(dark, 0);
    }
    kly_free(img);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    gpu_done(rhi);
}
