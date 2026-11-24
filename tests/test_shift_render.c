/* World-shift blend rendering on a headless Vulkan device (skipped
 * without one): every built-in composite through kly_shift_render. */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/shift_render.h"

#include <stdio.h>
#include <stdlib.h>

enum { W = 64, H = 48 };

typedef struct Rgba8 { uint8_t r, g, b, a; } Rgba8;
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

KLY_TEST(shift_composite_desc_maps_effects) {
    KlyShiftBlend b = { .t = 0.25f, .composite = KLY_FX_HEAT_HAZE, .params = { 0.05f, 10 } };
    KlyViewOutputs from = { .color = { 1 }, .depth = { 2 } }, to = { .color = { 3 }, .depth = { 4 } };
    KlyShiftComposite c = kly_shift_composite_desc(&b, from, to, kly_v2(0.5f, 0.5f), false);
    KLY_EXPECT_EQ_INT(c.effect, KLY_SHIFT_HEAT_HAZE);
    KLY_EXPECT_EQ_INT(c.to_color.id, 3);
    KLY_EXPECT_NEAR(c.params.x, 0.05, 1e-7);
    KLY_EXPECT_NEAR(c.t, 0.25, 0);
    KLY_EXPECT_EQ_INT(kly_shift_composite_desc(&b, from, to, kly_v2(0, 0), true).effect, KLY_SHIFT_CROSSFADE);
    b.composite = KLY_FX_CUSTOM;
    KLY_EXPECT_EQ_INT(kly_shift_composite_desc(&b, from, to, kly_v2(0, 0), false).effect, KLY_SHIFT_CROSSFADE);
    b.composite = KLY_FX_RADIAL_WIPE;
    KLY_EXPECT_EQ_INT(kly_shift_composite_desc(&b, from, to, kly_v2(0, 0), false).effect, KLY_SHIFT_RADIAL_WIPE);
}

KLY_TEST(shift_render_composites_on_gpu) {
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_shift_render", .validation = KLY_RHI_VALIDATION_ON });
    fprintf(stderr, "    note: %s\n", rhi ? "shift GPU tests on a Vulkan device" : "no Vulkan device, shift GPU tests skipped");
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    enum { N = 5 };
    KlyBuffer px[N];
    for (int i = 0; i < N; i++)
        px[i] = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "host" });
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    KlyRenderView from = { .view = kly_mat4_identity(), .proj = kly_mat4_identity(), .width = W, .height = H,
                           .clear_color = { 1, 0, 0, 1 } };
    KlyRenderView to = from;
    to.clear_color = kly_v4(0, 0, 1, 1);
    KlyViewOutputs a = kly_render_add_view(g, r, &from, "material");
    KlyViewOutputs b = kly_render_add_view(g, r, &to, "spirit");
    struct { KlyFxComposite c; float t; } cases[N] = {
        { KLY_FX_CROSSFADE, 0.25f }, { KLY_FX_HEAT_HAZE, 0.0f }, { KLY_FX_HEAT_HAZE, 0.5f }, { KLY_FX_HEAT_HAZE, 1.0f },
        { KLY_FX_DISSOLVE, 0.5f },
    };
    for (int i = 0; i < N; i++) {
        KlyShiftBlend bl = { .t = cases[i].t, .composite = cases[i].c };
        readback_tex(g, kly_shift_render(g, r, &bl, a, b, kly_v2(0.5f, 0.5f), false), px[i]);
    }
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    const Rgba8 *img[N];
    for (int i = 0; i < N; i++) img[i] = kly_rhi_buffer_map(rhi, px[i]);
    KLY_EXPECT(abs(img[0][100].r - 191) <= 1 && abs(img[0][100].b - 64) <= 1);
    /* Heat haze: pure source at t = 0, pure destination at t = 1, a mix midway. */
    for (int k = 0; k < W * H; k += 97) {
        KLY_EXPECT(img[1][k].r == 255 && img[1][k].b == 0);
        KLY_EXPECT(img[3][k].r == 0 && img[3][k].b == 255);
        KLY_EXPECT(abs(img[2][k].r - 128) <= 1 && abs(img[2][k].b - 128) <= 1);
    }
    uint32_t blue = 0;
    for (int k = 0; k < W * H; k++) blue += img[4][k].b == 255;
    KLY_EXPECT(blue > W * H / 4 && blue < W * H * 3 / 4);
    kly_rg_destroy(g);
    for (int i = 0; i < N; i++) kly_rhi_buffer_destroy(rhi, px[i]);
    kly_renderer_destroy(r);
    kly_rhi_wait_idle(rhi);
    uint32_t live[4];
    kly_rhi_live_counts(rhi, live);
    KLY_EXPECT_EQ_INT(live[0] + live[1] + live[2] + live[3], 0);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
}
