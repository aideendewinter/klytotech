/* Game UI on the GPU (kly/render_ui.h): batched quads with a handful of
 * draw calls, clip rectangles as scissors, rounded solid quads with
 * borders, image quads through bindless textures, MSDF glyphs from atlas
 * pages updated by dirty rectangle, and a kgui world-space panel rendered
 * into a texture shown on a mesh surface. The comparison against the CPU
 * reference rasteriser with real fonts is in test_runtime_ui.c. */
#include "kly_test.h"
#include "kly/kgui.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/render_ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static KlyRhi *gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_render_ui", .validation = KLY_RHI_VALIDATION_ON });
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "UI GPU tests on a Vulkan device" : "no Vulkan device, GPU tests skipped");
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

typedef struct CopyTex { KlyRgTexture src; KlyRgBuffer dst; } CopyTex;

static void exec_copy_tex(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyTex *d = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

static void readback_tex(KlyRenderGraph *g, KlyRgTexture t, KlyBuffer dst) {
    CopyTex d = { t, kly_rg_import_buffer(g, "readback", dst, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
    kly_rg_use_texture(g, p, t, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
}

static void exec_nothing(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    KLY_UNUSED(cmd);
    KLY_UNUSED(ctx);
    KLY_UNUSED(data);
}

static void shot(const char *name, const uint8_t *px, uint32_t w, uint32_t h) {
    const char *dir = getenv("KLY_TEST_SHOTS");
    if (!dir) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6 %u %u 255\n", w, h);
    for (uint32_t i = 0; i < w * h; i++) fwrite(&px[i * 4], 1, 3, f);
    fclose(f);
}

enum { W = 128, H = 96 };
static const float BG[4] = { 20 / 255.0f, 30 / 255.0f, 60 / 255.0f, 1 };

/* Clears a W x H target to BG, draws the UI over it and reads it back. */
static void draw(KlyRhi *rhi, KlyUiRenderer *u, const KlyUiDraw *d, uint8_t *out) {
    KlyBuffer rb = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "rb" });
    kly_rhi_frame_begin(rhi);
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyRgTexture t = kly_rg_texture(g, "target", &(KlyRgTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = W, .height = H });
    KlyRgPass p = kly_rg_add_pass(g, "clear", KLY_QUEUE_GRAPHICS, exec_nothing, NULL, 0);
    kly_rg_color(g, p, 0, t, KLY_LOAD_CLEAR, BG);
    kly_render_add_ui(g, u, d, 0, t, false);
    readback_tex(g, t, rb);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    memcpy(out, kly_rhi_buffer_map(rhi, rb), W * H * 4);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, rb);
}

static const uint8_t *px(const uint8_t *img, int x, int y) { return &img[(y * W + x) * 4]; }
static bool near_rgb(const uint8_t *p, int r, int g, int b, int tol) {
    return abs(p[0] - r) <= tol && abs(p[1] - g) <= tol && abs(p[2] - b) <= tol;
}

/* A 16 x 16 "MSDF" page: every channel holds the same distance, a disc of
 * radius 5 texels around (8, 8) (128 at the edge, one step per texel ~ 1/8). */
static void disc_page(uint8_t *page, float radius) {
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            float d = radius - sqrtf((x + 0.5f - 8) * (x + 0.5f - 8) + (y + 0.5f - 8) * (y + 0.5f - 8));
            float v = KLY_CLAMP(0.5f + d / 8.0f, 0.0f, 1.0f) * 255.0f;
            uint8_t *p = &page[(y * 16 + x) * 4];
            p[0] = p[1] = p[2] = p[3] = (uint8_t)lroundf(v);
        }
}

KLY_TEST(render_ui_batches_clips_quads_images_and_glyphs) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyUiRenderer *u = kly_ui_renderer_create(rhi);
    KLY_REQUIRE(u != NULL);
    /* an image: 4 x 1, two green texels then two blue */
    uint8_t img_px[16] = { 0, 255, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 0, 0, 255, 255 };
    KlyTexture tex = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = 4, .height = 1,
                                                                    .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST });
    KLY_REQUIRE(kly_rhi_upload_texture_now(rhi, tex, 0, 0, img_px, sizeof img_px, KLY_RHI_ACCESS_SHADER_READ));
    uint8_t page[16 * 16 * 4];
    disc_page(page, 5);
    KLY_REQUIRE(kly_ui_page_update(u, 0, 16, 16, page, (KlyRect){ 0 }));
    KlyUiStats st0 = kly_ui_renderer_stats(u);
    KLY_EXPECT_EQ_INT(st0.pages, 1);
    KLY_EXPECT_EQ_INT((int)st0.uploaded_texels, 256); /* a new page goes up whole */

    KlyUiQuad q[5] = {
        /* rounded red panel with a white border */
        { 10, 10, 60, 40, 0, 0, 0, 0, 0xd02020ffu, 0xffffffffu, 8, 2, KLY_UI_SOLID, KLY_BINDLESS_NONE, 0, 0 },
        /* the image, green on the left, blue on the right */
        { 70, 10, 102, 42, 0, 0, 1, 1, 0xffffffffu, 0, 0, 0, KLY_UI_IMAGE, kly_rhi_texture_bindless(rhi, tex), 0, 0 },
        /* a green bar across the bottom, clipped to the left half */
        { 0, 50, 128, 96, 0, 0, 0, 0, 0x20c020ffu, 0, 0, 0, KLY_UI_SOLID, KLY_BINDLESS_NONE, 0, 0 },
        /* a yellow glyph (the disc) in the right half */
        { 80, 60, 112, 92, 0, 0, 1, 1, 0xf0e020ffu, 0, 0, 0, KLY_UI_GLYPH, KLY_UI_PAGE(0), 4.0f, 0 },
        /* half-transparent white over the panel */
        { 30, 20, 50, 30, 0, 0, 0, 0, 0xffffff80u, 0, 0, 0, KLY_UI_SOLID, KLY_BINDLESS_NONE, 0, 0 },
    };
    KlyUiBatch b[5] = {
        { 0, { 0, 0, W, H }, 0, 1 },
        { 0, { 0, 0, W, H }, 1, 1 },    /* same clip, contiguous: same draw */
        { 0, { 0, 50, 64, 46 }, 2, 1 }, /* a clip rectangle: its own draw */
        { 0, { 0, 0, W, H }, 3, 1 },
        { 7, { 0, 0, W, H }, 4, 1 },    /* another surface: not drawn here */
    };
    KlyUiDraw d = { q, 5, b, 5 };
    uint8_t *img = kly_alloc(W * H * 4);
    draw(rhi, u, &d, img);
    shot("ui_quads", img, W, H);
    KlyUiStats st = kly_ui_renderer_stats(u);
    KLY_EXPECT_EQ_INT(st.draw_calls, 3);
    KLY_EXPECT_EQ_INT(st.quads, 4);
    /* panel: red inside, white border, background outside the rounded corner */
    KLY_EXPECT(near_rgb(px(img, 35, 25), 0xd0, 0x20, 0x20, 2));
    KLY_EXPECT(near_rgb(px(img, 35, 10), 255, 255, 255, 2)); /* top border row */
    KLY_EXPECT(near_rgb(px(img, 10, 10), 20, 30, 60, 2));    /* cut off by the corner radius */
    KLY_EXPECT(near_rgb(px(img, 45, 25), 0xd0, 0x20, 0x20, 2)); /* the other surface's quad is not here */
    /* image halves */
    KLY_EXPECT(near_rgb(px(img, 78, 25), 0, 255, 0, 2));
    KLY_EXPECT(near_rgb(px(img, 94, 25), 0, 0, 255, 2));
    /* the clipped bar */
    KLY_EXPECT(near_rgb(px(img, 20, 70), 0x20, 0xc0, 0x20, 2));
    KLY_EXPECT(near_rgb(px(img, 63, 70), 0x20, 0xc0, 0x20, 2));
    KLY_EXPECT(near_rgb(px(img, 64, 70), 20, 30, 60, 2));
    KLY_EXPECT(near_rgb(px(img, 20, 49), 20, 30, 60, 2));
    /* the glyph: filled disc, empty corners */
    KLY_EXPECT(near_rgb(px(img, 96, 76), 0xf0, 0xe0, 0x20, 2));
    KLY_EXPECT(near_rgb(px(img, 82, 62), 20, 30, 60, 2));

    /* grow the glyph by updating only an 8 x 8 corner of the page: the
     * renderer uploads just that rectangle */
    disc_page(page, 7);
    KLY_REQUIRE(kly_ui_page_update(u, 0, 16, 16, page, (KlyRect){ 0, 0, 8, 8 }));
    KLY_EXPECT_EQ_INT((int)(kly_ui_renderer_stats(u).uploaded_texels - st0.uploaded_texels), 64);
    draw(rhi, u, &d, img);
    shot("ui_quads_page_update", img, W, H);
    /* the disc is bigger in the updated (top-left) quarter only */
    int tl = 0, br = 0;
    for (int y = 60; y < 92; y++)
        for (int x = 80; x < 112; x++) {
            bool on = px(img, x, y)[0] > 100;
            if (x < 96 && y < 76) tl += on;
            if (x >= 96 && y >= 76) br += on;
        }
    fprintf(stderr, "    glyph quarters after a corner update: %d vs %d pixels\n", tl, br);
    KLY_EXPECT(tl > br + 20);
    kly_free(img);
    kly_rhi_texture_destroy(rhi, tex);
    kly_ui_renderer_destroy(u);
    gpu_done(rhi);
}

/* ---- World-space panel on a mesh ------------------------------------------------------------- */

typedef struct Quad {
    KlyVec3 pos[4], nrm[4];
    KlyVec2 uv[4];
    KlyVec4 tan[4];
    uint32_t idx[6];
    KlySubmesh sub;
} Quad;

/* kgui's draw list for one surface as GPU draw data (what the runtime does
 * for the screen); built-in font glyphs become cells. */
static void convert(const KlyGuiDrawList *dl, uint32_t surface, KlyUiQuad *quads, uint32_t *nq, KlyUiBatch *batches,
                    uint32_t *nb, uint32_t cap) {
    *nq = *nb = 0;
    kly_vec_foreach(const KlyGuiBatch, b, &dl->batches) {
        if (b->surface != surface || *nb >= cap) continue;
        KlyUiBatch ob = { b->surface, { b->clip.x, b->clip.y, b->clip.w, b->clip.h }, *nq, 0 };
        for (uint32_t i = b->first; i < b->first + b->count && *nq < cap; i++) {
            const KlyGuiQuad *q = &dl->quads.data[i];
            quads[(*nq)++] = (KlyUiQuad){ q->x0, q->y0, q->x1, q->y1, q->u0, q->v0, q->u1, q->v1, q->color, q->border_color,
                                          q->radius, q->border, (q->flags & KLY_GUI_QUAD_GLYPH) ? KLY_UI_GLYPH_CELL : KLY_UI_SOLID,
                                          KLY_BINDLESS_NONE, 0, 0 };
        }
        ob.count = *nq - ob.first;
        batches[(*nb)++] = ob;
    }
}

KLY_TEST(render_ui_world_panel_shows_on_a_mesh) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { PW = 128, PH = 64, SURFACE = 5 };
    /* a kgui panel: red with a white label */
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyGuiCtx *ui = kly_gui_create(&(KlyGuiDesc){ .ecs = ecs });
    kly_gui_set_viewport(ui, 800, 600, (KlyGuiInsets){ 0 });
    KlyEntity panel = kly_gui_panel_new(ui, SURFACE, PW, PH);
    KLY_REQUIRE(kly_gui_load_kui(ui, panel, kly_str("box grow=1 padding=8 background=\"#d02020\" { text \"TERMINAL\" color=\"#ffffff\" font-size=14 }")));
    kly_gui_update(ui, 0);
    const KlyGuiDrawList *dl = kly_gui_draw(ui);
    KlyUiQuad quads[64];
    KlyUiBatch batches[16];
    uint32_t nq, nb;
    convert(dl, SURFACE, quads, &nq, batches, &nb, 16);
    KLY_EXPECT(nq >= 2 && nb >= 1);

    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlyUiRenderer *u = kly_ui_renderer_create(rhi);
    uint32_t panel_tex = kly_ui_panel_texture(u, SURFACE, PW, PH);
    KLY_REQUIRE(panel_tex != KLY_BINDLESS_NONE);
    /* a 2 x 1 m quad facing +z at (0, 1, -3), its UVs spanning the panel */
    Quad m = { .pos = { { -1, 0.5f, 0 }, { 1, 0.5f, 0 }, { 1, -0.5f, 0 }, { -1, -0.5f, 0 } },
               .nrm = { { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 1 } },
               .uv = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } },
               .tan = { { 1, 0, 0, 1 }, { 1, 0, 0, 1 }, { 1, 0, 0, 1 }, { 1, 0, 0, 1 } },
               .idx = { 0, 2, 1, 0, 3, 2 },
               .sub = { 0, 6, 0 } };
    KlyMaterialDesc mat = { .base_color = { 1, 1, 1, 1 }, .base_color_texture = panel_tex, .flags = KLY_RENDER_MATERIAL_UNLIT };
    KlyCookMesh cm = { 1, { .positions = m.pos, .normals = m.nrm, .uvs = m.uv, .tangents = m.tan, .vertex_count = 4,
                            .indices = m.idx, .index_count = 6, .submeshes = &m.sub, .submesh_count = 1 } };
    KlyCookInstance inst = { 0, kly_mat4_translate(kly_v3(0, 1, -3)), 1 };
    KlyZoneBatch zb;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &inst, .instance_count = 1,
                                                  .materials = &mat, .material_count = 1 }, &zb));
    KlyRenderZone *z = kly_renderer_zone_create(r, &zb, &mat, 1);
    KlyRenderSettings rs;
    kly_render_settings_default(&rs);
    rs.aa = KLY_AA_OFF;
    rs.bloom = false;
    kly_renderer_set_settings(r, &rs);

    KlyBuffer rb = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "rb" });
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    KlyRgTexture target = kly_ui_panel_target(g, u, SURFACE);
    KLY_REQUIRE(target.id != 0);
    KlyUiDraw d = { quads, nq, batches, nb };
    kly_render_add_ui(g, u, &d, SURFACE, target, true);
    KLY_EXPECT_EQ_INT(kly_ui_renderer_stats(u).draw_calls, 1);
    KlyViewZone vz = { z, kly_v3(0, -1, 0) }; /* camera at (0, 1, 0) */
    KlyRenderView v = {
        .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, 0, -1), kly_v3(0, 1, 0)),
        .proj = kly_mat4_perspective(60 * KLY_DEG2RAD, (float)W / (float)H, 0.1f, 100.0f),
        .width = W, .height = H, .clear_color = { 0.1f, 0.1f, 0.12f, 1 }, .zones = &vz, .zone_count = 1,
        .cull_flags = KLY_CULL_FRUSTUM, .path = KLY_RENDER_PATH_FULL, .flags = KLY_VIEW_NO_SKY,
        .sun_direction = { 0, 1, 0 }, .ambient = { 0.3f, 0.3f, 0.3f },
        .material_textures = &target, .material_texture_count = 1,
    };
    KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
    readback_tex(g, vo.color, rb);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    uint8_t *img = kly_alloc(W * H * 4);
    memcpy(img, kly_rhi_buffer_map(rhi, rb), W * H * 4);
    shot("ui_world_panel", img, W, H);
    /* the quad spans about 2 m at 3 m: the middle shows the panel's red;
     * the label's cells are white-ish; around the quad the clear colour */
    const uint8_t *c = px(img, W / 2, H / 2 + 8);
    fprintf(stderr, "    panel centre (%d, %d, %d)\n", c[0], c[1], c[2]);
    KLY_EXPECT(c[0] > c[1] + 60 && c[0] > c[2] + 60);
    uint32_t white = 0;
    for (int y = H / 2 - 16; y < H / 2 + 16; y++)
        for (int x = W / 4; x < 3 * W / 4; x++) white += px(img, x, y)[1] > 150;
    KLY_EXPECT(white > 10);
    KLY_EXPECT(near_rgb(px(img, 4, 4), 26, 26, 31, 3));
    kly_free(img);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, rb);
    kly_renderer_zone_destroy(r, z);
    kly_zone_batch_free(&zb);
    kly_ui_panel_release(u, SURFACE);
    kly_ui_renderer_destroy(u);
    kly_renderer_destroy(r);
    kly_gui_destroy(ui);
    kly_ecs_destroy(ecs);
    gpu_done(rhi);
}
