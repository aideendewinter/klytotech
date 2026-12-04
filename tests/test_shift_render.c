/* World-shift blend rendering on a headless Vulkan device (skipped
 * without one): every built-in composite through kly_shift_render. */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/fs.h"
#include "kly/module.h"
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
    KLY_EXPECT(kly_shift_composite_desc(&b, from, to, kly_v2(0, 0), false).custom == NULL); /* no shader named */
    b.shader = "ripple";
    KLY_EXPECT_STR(kly_shift_composite_desc(&b, from, to, kly_v2(0, 0), false).custom, "ripple");
    KLY_EXPECT(kly_shift_composite_desc(&b, from, to, kly_v2(0, 0), true).custom == NULL); /* simplified: crossfade */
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

/* The effect's per-world post scales with the blend: the source's by
 * 1 - t, the destination's by t; none when simplified. */
KLY_TEST(shift_composite_desc_scales_post) {
    KlyFxPost spirit = { .world = "Spirit", .desaturate = 0.8f, .distortion = 0.2f, .tint = { 0.5f, 0.7f, 1.0f } };
    KlyShiftBlend b = { .t = 0.25f, .composite = KLY_FX_CROSSFADE, .to_post = &spirit };
    KlyViewOutputs from = { .color = { 1 } }, to = { .color = { 3 } };
    KlyShiftComposite c = kly_shift_composite_desc(&b, from, to, kly_v2(0.5f, 0.5f), false);
    KLY_EXPECT(c.post);
    KLY_EXPECT_NEAR(c.from_post.desaturate, 0, 0);
    KLY_EXPECT_NEAR(c.from_post.tint.x, 1, 0);
    KLY_EXPECT_NEAR(c.to_post.desaturate, 0.2, 1e-6);
    KLY_EXPECT_NEAR(c.to_post.tint.x, 0.875, 1e-6);
    KLY_EXPECT_NEAR(c.to_post.tint.z, 1.0, 1e-6);
    KLY_EXPECT_NEAR(c.to_post.distortion, 0.2 * 0.05 * 0.25, 1e-6);
    b.from_post = &spirit; /* leaving the spirit world */
    b.to_post = NULL;
    c = kly_shift_composite_desc(&b, from, to, kly_v2(0.5f, 0.5f), false);
    KLY_EXPECT_NEAR(c.from_post.desaturate, 0.6, 1e-6);
    KLY_EXPECT_NEAR(c.to_post.desaturate, 0, 0);
    KLY_EXPECT(!kly_shift_composite_desc(&b, from, to, kly_v2(0.5f, 0.5f), true).post);
    b.from_post = NULL;
    KLY_EXPECT(!kly_shift_composite_desc(&b, from, to, kly_v2(0.5f, 0.5f), false).post);
}

/* Post on the GPU: a fully desaturated source at t = 0 is grey (red's
 * luminance), a tinted destination at t = 1 darkens by the tint, and a
 * rippled view still covers the image with its colour. */
KLY_TEST(shift_render_applies_post_on_gpu) {
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_shift_render", .validation = KLY_RHI_VALIDATION_ON });
    if (!rhi) {
        fprintf(stderr, "    note: no Vulkan device, shift post test skipped\n");
        return;
    }
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    enum { N = 3 };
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
    KlyFxPost grey = { .world = "Main", .desaturate = 1.0f, .tint = { 1, 1, 1 } };
    KlyFxPost dim = { .world = "Spirit", .tint = { 0.5f, 0.5f, 0.5f } };
    KlyFxPost wavy = { .world = "Main", .distortion = 1.0f, .tint = { 1, 1, 1 } };
    KlyShiftBlend cases[N] = {
        { .t = 0.0f, .composite = KLY_FX_CROSSFADE, .from_post = &grey, .to_post = &dim },
        { .t = 1.0f, .composite = KLY_FX_CROSSFADE, .from_post = &grey, .to_post = &dim },
        { .t = 0.0f, .composite = KLY_FX_DISSOLVE, .from_post = &wavy },
    };
    for (int i = 0; i < N; i++) readback_tex(g, kly_shift_render(g, r, &cases[i], a, b, kly_v2(0.5f, 0.5f), false), px[i]);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    const Rgba8 *img[N];
    for (int i = 0; i < N; i++) img[i] = kly_rhi_buffer_map(rhi, px[i]);
    for (int k = 0; k < W * H; k += 89) {
        KLY_EXPECT(abs(img[0][k].r - 54) <= 2 && abs(img[0][k].g - 54) <= 2 && abs(img[0][k].b - 54) <= 2);
        KLY_EXPECT(img[1][k].r == 0 && abs(img[1][k].b - 128) <= 1);
        KLY_EXPECT(img[2][k].r == 255 && img[2][k].b == 0);
    }
    kly_rg_destroy(g);
    for (int i = 0; i < N; i++) kly_rhi_buffer_destroy(rhi, px[i]);
    kly_renderer_destroy(r);
    kly_rhi_wait_idle(rhi);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
}

/* A custom composite compiled against the kly_shift module contract:
 * left half from the source, right half from the destination tinted by
 * the first extra curve; unregistered names draw a crossfade. */
KLY_TEST(shift_render_custom_composite) {
    const char *slangc = getenv("KLY_SLANGC");
    if (!slangc || !kly_fs_exists(slangc)) {
        fprintf(stderr, "    note: no slangc (KLY_SLANGC), custom composite test skipped\n");
        return;
    }
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_shift_render", .validation = KLY_RHI_VALIDATION_ON });
    if (!rhi) return;
    KlyStrBuf dir = { 0 }, src = { 0 }, mod = { 0 }, out = { 0 }, inc = { 0 }, log = { 0 };
    kly_path_join(&dir, kly_test_tmpdir(), "shift_custom");
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    kly_sb_appendf(&mod, "%s/kly_shift.slang", kly_sb_cstr(&dir));
    kly_sb_appendf(&src, "%s/split.slang", kly_sb_cstr(&dir));
    kly_sb_appendf(&out, "%s/split.spv", kly_sb_cstr(&dir));
    kly_sb_appendf(&inc, "-I%s", kly_sb_cstr(&dir));
    const char *module = kly_render_shift_shader_module();
    static const char shader[] =
        "import kly_shift;\n"
        "[shader(\"fragment\")]\n"
        "float4 fs_composite(float4 pos : SV_Position) : SV_Target {\n"
        "    int2 px = int2(pos.xy);\n"
        "    float2 uv = shift_uv(pos);\n"
        "    if (uv.x < 0.5) return from_color(px);\n"
        "    return lerp(to_color(px), float4(0, 1, 0, 1), shift_params().x) * (from_depth(px) >= 1.0 ? 1.0 : 0.0);\n"
        "}\n";
    KLY_REQUIRE(kly_fs_write(kly_sb_cstr(&mod), module, strlen(module)));
    KLY_REQUIRE(kly_fs_write(kly_sb_cstr(&src), shader, sizeof shader - 1));
    const char *argv[] = { slangc, kly_sb_cstr(&src), "-target", "spirv", "-entry", "fs_composite", "-stage", "fragment",
                           "-O2", "-matrix-layout-column-major", kly_sb_cstr(&inc), "-o", kly_sb_cstr(&out), NULL };
    int code = -1;
    KLY_REQUIRE(kly_module_run_process(argv, &log, &code));
    if (code != 0) fprintf(stderr, "%s\n", kly_sb_cstr(&log));
    KLY_REQUIRE(code == 0);
    size_t size = 0;
    char *spv = kly_fs_read(kly_sb_cstr(&out), &size);
    KLY_REQUIRE(spv && size % 4 == 0);
    uint32_t *words = kly_alloc(size);
    memcpy(words, spv, size);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(kly_renderer_shift_shader(r, "split", words, size));
    KLY_EXPECT(kly_renderer_has_shift_shader(r, "split") && !kly_renderer_has_shift_shader(r, "other"));
    KlyBuffer px[2];
    for (int i = 0; i < 2; i++)
        px[i] = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "host" });
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    KlyRenderView from = { .view = kly_mat4_identity(), .proj = kly_mat4_identity(), .width = W, .height = H,
                           .clear_color = { 1, 0, 0, 1 } };
    KlyRenderView to = from;
    to.clear_color = kly_v4(0, 0, 1, 1);
    KlyViewOutputs a = kly_render_add_view(g, r, &from, "material");
    KlyViewOutputs b = kly_render_add_view(g, r, &to, "spirit");
    KlyShiftBlend custom = { .t = 0.5f, .composite = KLY_FX_CUSTOM, .shader = "split", .params = { 0.5f } };
    KlyShiftBlend missing = { .t = 0.5f, .composite = KLY_FX_CUSTOM, .shader = "missing" };
    readback_tex(g, kly_shift_render(g, r, &custom, a, b, kly_v2(0.5f, 0.5f), false), px[0]);
    readback_tex(g, kly_shift_render(g, r, &missing, a, b, kly_v2(0.5f, 0.5f), false), px[1]);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    const Rgba8 *img = kly_rhi_buffer_map(rhi, px[0]), *fade = kly_rhi_buffer_map(rhi, px[1]);
    Rgba8 left = img[(H / 2) * W + 4], right = img[(H / 2) * W + W - 4];
    fprintf(stderr, "    custom composite: left %d,%d,%d right %d,%d,%d\n", left.r, left.g, left.b, right.r, right.g, right.b);
    KLY_EXPECT(left.r == 255 && left.b == 0);
    KLY_EXPECT(abs(right.g - 128) <= 1 && abs(right.b - 128) <= 1 && right.r == 0);
    KLY_EXPECT(abs(fade[100].r - 128) <= 1 && abs(fade[100].b - 128) <= 1); /* not registered: crossfade */
    kly_rg_destroy(g);
    for (int i = 0; i < 2; i++) kly_rhi_buffer_destroy(rhi, px[i]);
    kly_renderer_destroy(r);
    kly_free(words);
    kly_free(spv);
    kly_sb_free(&dir);
    kly_sb_free(&src);
    kly_sb_free(&mod);
    kly_sb_free(&out);
    kly_sb_free(&inc);
    kly_sb_free(&log);
    kly_rhi_wait_idle(rhi);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
}
