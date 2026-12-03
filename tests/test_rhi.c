/* RHI tests: pure logic (handles, formats, layouts) and headless GPU tests.
 * GPU tests run on any Vulkan 1.3 device (lavapipe in CI) with the
 * validation layer when installed, and skip cleanly without a device. */
#include "kly_test.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/rhi.h"
#include "kly/thread.h"
#include "rhi/rhi_internal.h"

#include <stdio.h>
#include <stdlib.h>

/* ---- GPU helpers ---------------------------------------------------------- */

static KlyRhi *gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_rhi", .validation = KLY_RHI_VALIDATION_ON });
    if (!rhi && !noted) {
        fprintf(stderr, "    note: no Vulkan 1.3 device, GPU tests skipped\n");
        noted = true;
    }
    if (rhi && !noted) {
        fprintf(stderr, "    note: GPU tests on %s (validation %s)\n", kly_rhi_info(rhi)->device_name,
                kly_rhi_info(rhi)->validation ? "on" : "off: VK_LAYER_KHRONOS_validation not installed");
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

static KlyBuffer storage(KlyRhi *rhi, uint64_t size, const char *name) {
    return kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = size, .usage = KLY_BUFFER_STORAGE, .name = name });
}

/* ---- Pure logic -------------------------------------------------------------- */

KLY_TEST(rhi_handle_pool_generations) {
    RhiPool p;
    rhi_pool_init(&p, sizeof(uint64_t));
    uint64_t *item;
    uint32_t a = rhi_pool_alloc(&p, (void **)&item);
    *item = 11;
    uint32_t b = rhi_pool_alloc(&p, NULL);
    KLY_EXPECT(a != 0 && b != 0 && a != b);
    KLY_EXPECT(*(uint64_t *)rhi_pool_get(&p, a) == 11);
    KLY_EXPECT(rhi_pool_get(&p, 0) == NULL);
    KLY_EXPECT(rhi_pool_release(&p, a));
    KLY_EXPECT(!rhi_pool_release(&p, a)); /* double free detected */
    KLY_EXPECT(rhi_pool_get(&p, a) == NULL);
    uint32_t c = rhi_pool_alloc(&p, (void **)&item);
    KLY_EXPECT_EQ_INT(kly_handle_index(c), kly_handle_index(a)); /* slot reused ... */
    KLY_EXPECT(kly_handle_generation(c) != kly_handle_generation(a)); /* ... new generation */
    KLY_EXPECT(*item == 0);
    KLY_EXPECT(rhi_pool_get(&p, a) == NULL);
    KLY_EXPECT_EQ_INT(p.live, 2);
    /* Generations wrap without ever producing id 0. */
    for (uint32_t i = 0; i < KLY_HANDLE_MAX_GENERATION + 5; i++) {
        rhi_pool_release(&p, c);
        c = rhi_pool_alloc(&p, NULL);
        KLY_EXPECT(c != 0 && kly_handle_generation(c) != 0);
    }
    /* Pages keep addresses stable across growth. */
    void *first = rhi_pool_get(&p, b);
    for (int i = 0; i < 3000; i++) rhi_pool_alloc(&p, NULL);
    KLY_EXPECT(rhi_pool_get(&p, b) == first);
    uint32_t cursor = 0, n = 0, id;
    while (rhi_pool_next(&p, &cursor, &id)) n++;
    KLY_EXPECT_EQ_INT(n, 3002);
    rhi_pool_free_all(&p);
}

KLY_TEST(rhi_bindless_slots) {
    RhiSlotAlloc s;
    rhi_slots_init(&s, 3);
    KLY_EXPECT_EQ_INT(rhi_slots_alloc(&s), 0);
    KLY_EXPECT_EQ_INT(rhi_slots_alloc(&s), 1);
    KLY_EXPECT_EQ_INT(rhi_slots_alloc(&s), 2);
    KLY_EXPECT_EQ_U64(rhi_slots_alloc(&s), KLY_BINDLESS_NONE);
    rhi_slots_release(&s, 1);
    KLY_EXPECT_EQ_INT(rhi_slots_alloc(&s), 1);
    rhi_slots_free_all(&s);
}

KLY_TEST(rhi_formats_and_layouts) {
    KLY_EXPECT_EQ_INT(kly_format_info(KLY_FORMAT_RGBA16_FLOAT).block_bytes, 8);
    KLY_EXPECT(kly_format_info(KLY_FORMAT_D32_FLOAT).depth);
    KLY_EXPECT(kly_format_info(KLY_FORMAT_D24_UNORM_S8_UINT).stencil);
    KLY_EXPECT(kly_format_info(KLY_FORMAT_BC7_SRGB).compressed && kly_format_info(KLY_FORMAT_BC7_SRGB).srgb);
    KLY_EXPECT_EQ_U64(kly_format_mip_bytes(KLY_FORMAT_RGBA8_UNORM, 64, 32, 0), 64 * 32 * 4);
    KLY_EXPECT_EQ_U64(kly_format_mip_bytes(KLY_FORMAT_RGBA8_UNORM, 64, 32, 6), 1 * 1 * 4);
    KLY_EXPECT_EQ_U64(kly_format_mip_bytes(KLY_FORMAT_BC1_RGBA_UNORM, 10, 10, 0), 3 * 3 * 8);
    KLY_EXPECT_EQ_INT(kly_access_layout(KLY_RHI_ACCESS_NONE), KLY_LAYOUT_UNDEFINED);
    KLY_EXPECT_EQ_INT(kly_access_layout(KLY_RHI_ACCESS_COLOR_TARGET), KLY_LAYOUT_COLOR_TARGET);
    KLY_EXPECT_EQ_INT(kly_access_layout(KLY_RHI_ACCESS_DEPTH_WRITE), KLY_LAYOUT_DEPTH_TARGET);
    KLY_EXPECT_EQ_INT(kly_access_layout(KLY_RHI_ACCESS_DEPTH_READ | KLY_RHI_ACCESS_SHADER_READ), KLY_LAYOUT_DEPTH_READ_ONLY);
    KLY_EXPECT_EQ_INT(kly_access_layout(KLY_RHI_ACCESS_SHADER_READ | KLY_RHI_ACCESS_COMPUTE_READ), KLY_LAYOUT_SHADER_READ_ONLY);
    KLY_EXPECT_EQ_INT(kly_access_layout(KLY_RHI_ACCESS_COMPUTE_WRITE | KLY_RHI_ACCESS_COMPUTE_READ), KLY_LAYOUT_GENERAL);
    KLY_EXPECT_EQ_INT(kly_access_layout(KLY_RHI_ACCESS_TRANSFER_READ), KLY_LAYOUT_TRANSFER_SRC);
    KLY_EXPECT_EQ_INT(kly_access_layout(KLY_RHI_ACCESS_TRANSFER_WRITE), KLY_LAYOUT_TRANSFER_DST);
    KLY_EXPECT_EQ_INT(kly_access_layout(KLY_RHI_ACCESS_PRESENT), KLY_LAYOUT_PRESENT);
    KLY_EXPECT(kly_rhi_access_writes(KLY_RHI_ACCESS_DEPTH_WRITE) && !kly_rhi_access_writes(KLY_RHI_ACCESS_DEPTH_READ));
}

KLY_TEST(rhi_embedded_shaders) {
    size_t size = 0;
    const uint32_t *code = kly_rhi_embedded_shader("rhi_test.cs_fill", &size);
    KLY_REQUIRE(code != NULL);
    KLY_EXPECT(size > 20 && size % 4 == 0);
    KLY_EXPECT_EQ_U64(code[0], 0x07230203u); /* SPIR-V magic */
    KLY_EXPECT(kly_rhi_embedded_shader("rhi_test.nope", &size) == NULL && size == 0);
}

/* ---- Device ------------------------------------------------------------------ */

KLY_TEST(rhi_device_create) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    const KlyRhiInfo *info = kly_rhi_info(rhi);
    KLY_EXPECT(info->device_name[0] != 0);
    KLY_EXPECT_EQ_INT(info->frames_in_flight, 2);
    KLY_EXPECT(info->max_bindless_textures >= 1024);
    KLY_EXPECT(info->max_bindless_buffers >= 1024);
    gpu_done(rhi);
}

KLY_TEST(rhi_buffer_roundtrip_and_mapping) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    uint32_t data[256], back[256];
    for (int i = 0; i < 256; i++) data[i] = (uint32_t)(i * 2654435761u);
    KlyBuffer b = storage(rhi, sizeof data, "roundtrip");
    KLY_REQUIRE(b.id != 0);
    KLY_EXPECT(kly_rhi_buffer_map(rhi, b) == NULL); /* GPU memory is not mapped */
    KLY_EXPECT(kly_rhi_buffer_bindless(rhi, b) != KLY_BINDLESS_NONE);
    KLY_EXPECT_EQ_U64(kly_rhi_buffer_size(rhi, b), sizeof data);
    KLY_EXPECT(kly_rhi_upload_buffer_now(rhi, b, 0, data, sizeof data));
    memset(back, 0, sizeof back);
    KLY_EXPECT(kly_rhi_readback_buffer_now(rhi, b, 0, back, sizeof back));
    KLY_EXPECT(memcmp(data, back, sizeof data) == 0);
    /* Partial range */
    KLY_EXPECT(kly_rhi_readback_buffer_now(rhi, b, 16, back, 16));
    KLY_EXPECT(memcmp(back, data + 4, 16) == 0);
    KLY_EXPECT(!kly_rhi_readback_buffer_now(rhi, b, 1000, back, 100)); /* out of range */

    KlyBuffer up = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = 64, .memory = KLY_MEMORY_UPLOAD });
    KLY_EXPECT(kly_rhi_buffer_map(rhi, up) != NULL);
    KLY_EXPECT_EQ_U64(kly_rhi_buffer_bindless(rhi, up), KLY_BINDLESS_NONE);
    kly_rhi_buffer_destroy(rhi, up);
    kly_rhi_buffer_destroy(rhi, b);
    gpu_done(rhi);
}

KLY_TEST(rhi_compute_bindless_dispatch) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { N = 1000 };
    uint32_t *src = KLY_NEW_ARRAY(uint32_t, N);
    for (uint32_t i = 0; i < N; i++) src[i] = i * 3 + 1;
    KlyBuffer in = storage(rhi, N * 4, "in"), out = storage(rhi, (N + 1) * 4, "out");
    KlyPipeline p = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){
        .cs = kly_shader_embedded("rhi_test.cs_fill"), .name = "fill" });
    KLY_REQUIRE(p.id != 0);

    kly_rhi_frame_begin(rhi);
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    KLY_EXPECT(kly_cmd_upload_buffer(cmd, in, 0, src, N * 4)); /* through the staging ring */
    kly_cmd_fill_buffer(cmd, out, 0, UINT64_MAX, 0);
    KlyBarrier bars[2] = {
        { .buffer = in, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ },
        { .buffer = out, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE },
    };
    kly_cmd_barriers(cmd, bars, 2);
    kly_cmd_bind_pipeline(cmd, p);
    uint32_t push[4] = { kly_rhi_buffer_bindless(rhi, in), kly_rhi_buffer_bindless(rhi, out), N, 7 };
    kly_cmd_push_constants(cmd, push, sizeof push, 0);
    kly_cmd_dispatch(cmd, (N + 63) / 64, 1, 1);
    KlySyncPoint sp = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
    KLY_EXPECT(sp.value != 0);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    KLY_EXPECT(kly_rhi_sync_done(rhi, sp));

    uint32_t *res = KLY_NEW_ARRAY(uint32_t, N + 1);
    KLY_EXPECT(kly_rhi_readback_buffer_now(rhi, out, 0, res, (N + 1) * 4));
    KLY_EXPECT_EQ_INT(res[0], N);
    int bad = 0;
    for (uint32_t i = 0; i < N; i++) bad += res[1 + i] != src[i] * 7 + i;
    KLY_EXPECT_EQ_INT(bad, 0);
    kly_free(res);
    kly_free(src);
    kly_rhi_pipeline_destroy(rhi, p);
    kly_rhi_buffer_destroy(rhi, in);
    kly_rhi_buffer_destroy(rhi, out);
    gpu_done(rhi);
}

/* Twelve-byte reads from a storage buffer at constant offsets (the view
 * constants' eye, VIEW_EYE 912, and the fog's colour, 1440, are multiples
 * of 12): slangc -O2 turned RWByteAddressBuffer.Load3 there into a uint3
 * array element of stride 16, reading the bytes at offset / 12 * 16 (the
 * eye came back as the sky's sun disc, and every lit shader's view vector
 * with it). Constant-style data keeps vectors in 16-byte slots read with
 * Load4; the packed streams left use bindless.slang's load3, which reads
 * the words one by one. No shader may use Load3, and no view constant is
 * read with load3. */
KLY_TEST(rhi_twelve_byte_reads_at_their_offset) {
    /* the shaders' sources: no Load3 left (the tests run from the repository's root) */
    static const char *const files[] = { "bindless", "clusters", "cull", "effects", "forward", "hiz", "kly_material", "lighting", "material_default", "material_entries", "pbr", "portal", "post", "render_common", "rhi_test", "shift", "skin", "terrain", "ui", "upscale",
                                         "../engine/editor/shaders/imgui", "../engine/editor/shaders/tiers" };
    uint32_t read = 0;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(files); ++i) {
        char path[128];
        snprintf(path, sizeof path, "shaders/%s.slang", files[i]);
        size_t n = 0;
        char *text = kly_fs_read(path, &n);
        if (!text) continue;
        read++;
        if (strstr(text, ".Load3(")) fprintf(stderr, "    %s uses Load3\n", path);
        KLY_EXPECT(strstr(text, ".Load3(") == NULL);
        /* view constants sit in 16-byte slots: Load4, never load3 */
        for (const char *at = strstr(text, "load3("); at; at = strstr(at + 1, "load3(")) {
            const char *end = strchr(at, ')');
            const char *view = strstr(at, "VIEW_");
            bool bad = view && end && view < end;
            if (bad) fprintf(stderr, "    %s reads a view constant with load3\n", path);
            KLY_EXPECT(!bad);
        }
        kly_free(text);
    }
    if (!read) fprintf(stderr, "    note: shaders/ not found from here, sources not checked\n");
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { N = 512 };
    uint32_t *src = KLY_NEW_ARRAY(uint32_t, N);
    for (uint32_t i = 0; i < N; i++) src[i] = 0x1000u + i;
    KlyBuffer in = storage(rhi, N * 4, "in"), out = storage(rhi, 128, "out");
    KlyPipeline p = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){
        .cs = kly_shader_embedded("rhi_test.cs_load3"), .name = "load3" });
    KLY_REQUIRE(p.id != 0);
    kly_rhi_frame_begin(rhi);
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    KLY_EXPECT(kly_cmd_upload_buffer(cmd, in, 0, src, N * 4));
    kly_cmd_fill_buffer(cmd, out, 0, UINT64_MAX, 0);
    KlyBarrier bars[2] = {
        { .buffer = in, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ },
        { .buffer = out, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_WRITE },
    };
    kly_cmd_barriers(cmd, bars, 2);
    kly_cmd_bind_pipeline(cmd, p);
    uint32_t push[4] = { kly_rhi_buffer_bindless(rhi, in), kly_rhi_buffer_bindless(rhi, out), 0, 0 };
    kly_cmd_push_constants(cmd, push, sizeof push, 0);
    kly_cmd_dispatch(cmd, 1, 1, 1);
    KlySyncPoint sp = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    uint32_t res[25];
    KLY_EXPECT(kly_rhi_readback_buffer_now(rhi, out, 0, res, sizeof res));
    static const uint32_t at[3] = { 912, 1440, 1136 };
    for (int k = 0; k < 3; ++k)
        for (int c = 0; c < 3; ++c) {
            uint32_t want = src[at[k] / 4 + (uint32_t)c];
            if (res[3 * k + c] != want) fprintf(stderr, "    offset %u word %d: %08x, not %08x\n", at[k], c, res[3 * k + c], want);
            KLY_EXPECT_EQ_INT(res[3 * k + c], want);
        }
    /* Load4 of the 16-byte slots (sky harmonics at 1296 = 108 * 12) */
    static const uint32_t at4[4] = { 912, 1440, 1136, 1296 };
    for (int k = 0; k < 4; ++k)
        for (int c = 0; c < 4; ++c) {
            uint32_t want = src[at4[k] / 4 + (uint32_t)c], got = res[9 + 4 * k + c];
            if (got != want) fprintf(stderr, "    Load4 offset %u word %d: %08x, not %08x\n", at4[k], c, got, want);
            KLY_EXPECT_EQ_INT(got, want);
        }
    kly_free(src);
    kly_rhi_pipeline_destroy(rhi, p);
    kly_rhi_buffer_destroy(rhi, in);
    kly_rhi_buffer_destroy(rhi, out);
    gpu_done(rhi);
}

typedef struct Rgba8 { uint8_t r, g, b, a; } Rgba8;

KLY_TEST(rhi_graphics_offscreen_triangle) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 64, H = 32 };
    KlyTexture target = kly_rhi_texture_create(rhi, &(KlyTextureDesc){
        .format = KLY_FORMAT_RGBA8_UNORM, .width = W, .height = H,
        .usage = KLY_TEXTURE_COLOR_TARGET | KLY_TEXTURE_TRANSFER_SRC, .name = "target" });
    /* A 2x2 texture: sampling at nearest gives a known colour per quadrant. */
    KlyTexture tex = kly_rhi_texture_create(rhi, &(KlyTextureDesc){
        .format = KLY_FORMAT_RGBA8_UNORM, .width = 2, .height = 2,
        .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST, .name = "tex" });
    KlySampler smp = kly_rhi_sampler_create(rhi, &(KlySamplerDesc){
        .min_filter = KLY_FILTER_NEAREST, .mag_filter = KLY_FILTER_NEAREST, .mip_filter = KLY_FILTER_NEAREST,
        .address_u = KLY_ADDRESS_CLAMP, .address_v = KLY_ADDRESS_CLAMP });
    Rgba8 texels[4] = { { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 255 }, { 255, 255, 255, 255 } };
    KLY_REQUIRE(kly_rhi_upload_texture_now(rhi, tex, 0, 0, texels, sizeof texels, KLY_RHI_ACCESS_SHADER_READ));
    KLY_EXPECT(kly_rhi_texture_bindless(rhi, tex) != KLY_BINDLESS_NONE);
    KLY_EXPECT(kly_rhi_sampler_bindless(rhi, smp) != KLY_BINDLESS_NONE);
    KLY_EXPECT_EQ_U64(kly_rhi_texture_bindless(rhi, target), KLY_BINDLESS_NONE);

    KlyPipeline p = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("rhi_test.vs_tri"), .fs = kly_shader_embedded("rhi_test.fs_tri"),
        .color_count = 1, .color_formats = { KLY_FORMAT_RGBA8_UNORM }, .name = "tri" });
    KLY_REQUIRE(p.id != 0);

    for (int pass = 0; pass < 2; pass++) {
        kly_rhi_frame_begin(rhi);
        KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
        KlyBarrier b = { .texture = target, .after = KLY_RHI_ACCESS_COLOR_TARGET, .discard = true };
        kly_cmd_barriers(cmd, &b, 1);
        kly_cmd_begin_rendering(cmd, &(KlyRenderingDesc){
            .color_count = 1,
            .colors = { { .texture = target, .load = KLY_LOAD_CLEAR, .clear = { 0, 0, 0.25f, 1 } } } });
        kly_cmd_bind_pipeline(cmd, p);
        struct { float color[4]; uint32_t texture, sampler; } push = {
            { 1, 0.5f, 0, 1 }, pass ? kly_rhi_texture_bindless(rhi, tex) : KLY_BINDLESS_NONE,
            kly_rhi_sampler_bindless(rhi, smp) };
        if (pass) push.color[1] = 1;
        kly_cmd_push_constants(cmd, &push, sizeof push, 0);
        kly_cmd_draw(cmd, 3, 1, 0, 0);
        kly_cmd_end_rendering(cmd);
        kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
        kly_rhi_frame_end(rhi);

        Rgba8 *px = KLY_NEW_ARRAY(Rgba8, W * H);
        KLY_EXPECT(kly_rhi_readback_texture_now(rhi, target, 0, 0, KLY_RHI_ACCESS_COLOR_TARGET, px, W * H * 4));
        Rgba8 right = px[(H / 2) * W + W * 3 / 4];
        KLY_EXPECT(right.r == 0 && right.g == 0 && right.b == 64 && right.a == 255); /* clear colour */
        if (pass == 0) {
            Rgba8 left = px[(H / 2) * W + W / 4];
            KLY_EXPECT(left.r == 255 && left.g >= 127 && left.g <= 128 && left.b == 0);
        } else {
            /* uv = ndc * 0.5 + 0.5: top-left quadrant of the left half samples texel 0 (red), the
             * bottom-left samples texel 2 (blue); the push colour (1,1,0) masks out blue. */
            Rgba8 tl = px[(H / 4) * W + W / 4], bl = px[(H * 3 / 4) * W + W / 4];
            KLY_EXPECT(tl.r == 255 && tl.g == 0 && tl.b == 0);
            KLY_EXPECT(bl.r == 0 && bl.g == 0 && bl.b == 0);
        }
        kly_free(px);
    }
    kly_rhi_pipeline_destroy(rhi, p);
    kly_rhi_sampler_destroy(rhi, smp);
    kly_rhi_texture_destroy(rhi, tex);
    kly_rhi_texture_destroy(rhi, target);
    gpu_done(rhi);
}

KLY_TEST(rhi_deferred_destruction_waits_for_frames) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    kly_rhi_frame_begin(rhi);
    KlyBuffer b = storage(rhi, 256, "doomed");
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    kly_cmd_fill_buffer(cmd, b, 0, 256, 1);
    kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
    kly_rhi_buffer_destroy(rhi, b); /* still in use by the frame */
    KLY_EXPECT(kly_rhi_buffer_map(rhi, b) == NULL);
    KLY_EXPECT_EQ_U64(kly_rhi_buffer_bindless(rhi, b), KLY_BINDLESS_NONE); /* handle is stale at once */
    uint32_t live[4];
    kly_rhi_live_counts(rhi, live);
    KLY_EXPECT_EQ_INT(live[0], 0);
    KLY_EXPECT_EQ_INT(kly_rhi_pending_destructions(rhi), 1);
    kly_rhi_frame_end(rhi);
    /* Frame 1 begins: frame 0 may still run (2 frames in flight). */
    kly_rhi_frame_begin(rhi);
    KLY_EXPECT_EQ_INT(kly_rhi_pending_destructions(rhi), 1);
    kly_rhi_frame_end(rhi);
    /* Frame 2 reuses frame 0's slot, so frame 0 is complete. */
    kly_rhi_frame_begin(rhi);
    KLY_EXPECT_EQ_INT(kly_rhi_pending_destructions(rhi), 0);
    kly_rhi_frame_end(rhi);
    /* A new buffer may reuse the slot but never the handle. */
    KlyBuffer c = storage(rhi, 256, "new");
    KLY_EXPECT(c.id != b.id);
    kly_rhi_buffer_destroy(rhi, c);
    kly_log_set_stderr(false);
    kly_rhi_buffer_destroy(rhi, c); /* stale: warned and ignored */
    kly_log_set_stderr(true);
    gpu_done(rhi);
}

KLY_TEST(rhi_staging_ring_across_frames) {
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .validation = KLY_RHI_VALIDATION_ON, .staging_ring_size = 4096 });
    if (!rhi) return;
    enum { FRAMES = 6, SIZE = 3000 };
    KlyBuffer bufs[FRAMES];
    uint8_t *data = kly_alloc(SIZE * 2);
    for (int f = 0; f < FRAMES; f++) {
        bufs[f] = storage(rhi, SIZE * 2, "ring");
        kly_rhi_frame_begin(rhi);
        KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_TRANSFER);
        for (int i = 0; i < SIZE * 2; i++) data[i] = (uint8_t)(i * 7 + f);
        /* First fits the 4 KiB segment, second overflows into a one-off buffer. */
        KLY_EXPECT(kly_cmd_upload_buffer(cmd, bufs[f], 0, data, SIZE));
        KLY_EXPECT(kly_cmd_upload_buffer(cmd, bufs[f], SIZE, data + SIZE, SIZE));
        kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
        kly_rhi_frame_end(rhi);
    }
    kly_rhi_wait_idle(rhi);
    uint8_t *back = kly_alloc(SIZE * 2);
    for (int f = 0; f < FRAMES; f++) {
        KLY_EXPECT(kly_rhi_readback_buffer_now(rhi, bufs[f], 0, back, SIZE * 2));
        int bad = 0;
        for (int i = 0; i < SIZE * 2; i++) bad += back[i] != (uint8_t)(i * 7 + f);
        KLY_EXPECT_EQ_INT(bad, 0);
        kly_rhi_buffer_destroy(rhi, bufs[f]);
    }
    kly_free(back);
    kly_free(data);
    gpu_done(rhi);
}

typedef struct RecordJob {
    KlyRhi *rhi;
    KlyBuffer buffer;
    uint32_t index;
    KlyCmd *cmd;
    KlyThread thread;
} RecordJob;

static void record_on_thread(void *arg) {
    RecordJob *j = arg;
    j->cmd = kly_rhi_cmd_begin(j->rhi, KLY_QUEUE_GRAPHICS);
    kly_cmd_fill_buffer(j->cmd, j->buffer, j->index * 64, 64, 0x01010101u * (j->index + 1));
}

KLY_TEST(rhi_command_lists_recorded_on_threads) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { T = 6 };
    KlyBuffer b = storage(rhi, T * 64, "threads");
    RecordJob jobs[T];
    kly_rhi_frame_begin(rhi);
    for (uint32_t i = 0; i < T; i++) {
        jobs[i] = (RecordJob){ .rhi = rhi, .buffer = b, .index = i };
        kly_thread_start(&jobs[i].thread, "record", record_on_thread, &jobs[i], KLY_THREAD_PRIORITY_NORMAL);
    }
    KlyCmd *cmds[T];
    for (uint32_t i = 0; i < T; i++) {
        kly_thread_join(&jobs[i].thread);
        cmds[i] = jobs[i].cmd;
    }
    /* Submitted on the render thread, in a fixed order. */
    KlySyncPoint sp = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = cmds, .cmd_count = T });
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    uint8_t back[T * 64];
    KLY_EXPECT(kly_rhi_readback_buffer_now(rhi, b, 0, back, sizeof back));
    int bad = 0;
    for (int i = 0; i < T * 64; i++) bad += back[i] != (uint8_t)(i / 64 + 1);
    KLY_EXPECT_EQ_INT(bad, 0);
    kly_rhi_buffer_destroy(rhi, b);
    gpu_done(rhi);
}

KLY_TEST(rhi_cross_queue_sync_points) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    /* Transfer writes, compute doubles, graphics copies out: each waits on
     * the previous queue's sync point (queues may alias on small devices). */
    enum { N = 64 };
    uint32_t src[N];
    for (int i = 0; i < N; i++) src[i] = (uint32_t)i;
    KlyBuffer in = storage(rhi, N * 4, "in"), out = storage(rhi, (N + 1) * 4, "out");
    KlyPipeline p = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("rhi_test.cs_fill") });
    kly_rhi_frame_begin(rhi);
    KlyCmd *t = kly_rhi_cmd_begin(rhi, KLY_QUEUE_TRANSFER);
    kly_cmd_upload_buffer(t, in, 0, src, sizeof src);
    kly_cmd_fill_buffer(t, out, 0, UINT64_MAX, 0);
    KlySyncPoint s1 = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &t, .cmd_count = 1 });
    KlyCmd *c = kly_rhi_cmd_begin(rhi, KLY_QUEUE_COMPUTE);
    /* Same-queue fallback still needs the transfer -> compute barrier. */
    KlyBarrier g = { .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE };
    kly_cmd_barriers(c, &g, 1);
    kly_cmd_bind_pipeline(c, p);
    uint32_t push[4] = { kly_rhi_buffer_bindless(rhi, in), kly_rhi_buffer_bindless(rhi, out), N, 2 };
    kly_cmd_push_constants(c, push, sizeof push, 0);
    kly_cmd_dispatch(c, 1, 1, 1);
    KlySyncPoint s2 = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &c, .cmd_count = 1, .waits = &s1, .wait_count = 1 });
    KLY_EXPECT_EQ_INT(s2.queue, KLY_QUEUE_COMPUTE);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, s2);
    uint32_t back[N + 1];
    KLY_EXPECT(kly_rhi_readback_buffer_now(rhi, out, 0, back, sizeof back));
    KLY_EXPECT_EQ_INT(back[0], N);
    KLY_EXPECT_EQ_INT(back[1 + 10], 10 * 2 + 10);
    kly_rhi_pipeline_destroy(rhi, p);
    kly_rhi_buffer_destroy(rhi, in);
    kly_rhi_buffer_destroy(rhi, out);
    gpu_done(rhi);
}

KLY_TEST(rhi_pipeline_cache_on_disk) {
    KlyStrBuf path = { 0 };
    kly_path_join(&path, kly_test_tmpdir(), "cache/pipelines.bin");
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .validation = KLY_RHI_VALIDATION_ON, .pipeline_cache_path = kly_sb_cstr(&path) });
    if (!rhi) {
        kly_sb_free(&path);
        return;
    }
    KlyPipeline p = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("rhi_test.cs_fill") });
    KLY_EXPECT(p.id != 0);
    kly_rhi_pipeline_destroy(rhi, p);
    gpu_done(rhi); /* saves the cache */
    size_t size = 0;
    char *file = kly_fs_read(kly_sb_cstr(&path), &size);
    KLY_EXPECT(file != NULL && size > 40);
    kly_free(file);
    /* A second device loads it (and a corrupt file is ignored, not fatal). */
    rhi = kly_rhi_create(&(KlyRhiDesc){ .validation = KLY_RHI_VALIDATION_ON, .pipeline_cache_path = kly_sb_cstr(&path) });
    KLY_REQUIRE(rhi != NULL);
    gpu_done(rhi);
    kly_fs_write(kly_sb_cstr(&path), "garbage-garbage-garbage-garbage-garbage-garbage-garbage", 55);
    rhi = kly_rhi_create(&(KlyRhiDesc){ .validation = KLY_RHI_VALIDATION_ON, .pipeline_cache_path = kly_sb_cstr(&path) });
    KLY_REQUIRE(rhi != NULL);
    gpu_done(rhi);
    kly_sb_free(&path);
}

KLY_TEST(rhi_gpu_timestamps) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    if (!kly_rhi_info(rhi)->timestamps) {
        fprintf(stderr, "    note: device has no timestamps\n");
        gpu_done(rhi);
        return;
    }
    KlyBuffer b = storage(rhi, 1 << 20, "timed");
    kly_rhi_frame_begin(rhi);
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    kly_cmd_profile_begin(cmd, "outer");
    kly_cmd_profile_begin(cmd, "fill");
    kly_cmd_fill_buffer(cmd, b, 0, UINT64_MAX, 5);
    kly_cmd_profile_end(cmd);
    kly_cmd_profile_end(cmd);
    kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
    kly_rhi_frame_end(rhi);
    kly_rhi_wait_idle(rhi);
    KlyGpuScope scopes[4];
    uint32_t n = kly_rhi_gpu_scopes(rhi, scopes, 4);
    KLY_REQUIRE(n == 2);
    KLY_EXPECT_STR(scopes[0].name, "outer");
    KLY_EXPECT_STR(scopes[1].name, "fill");
    KLY_EXPECT_EQ_INT(scopes[1].depth, 1);
    KLY_EXPECT(scopes[0].ms >= scopes[1].ms && scopes[1].ms >= 0.0);
    kly_rhi_buffer_destroy(rhi, b);
    gpu_done(rhi);
}

KLY_TEST(rhi_invalid_inputs_fail_cleanly) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    kly_log_set_stderr(false);
    KLY_EXPECT(kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = 0 }).id == 0);
    KLY_EXPECT(kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM }).id == 0);
    KLY_EXPECT(kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){ 0 }).id == 0);
    KLY_EXPECT(kly_rhi_texture_desc(rhi, (KlyTexture){ 12345 }) == NULL);
    kly_log_set_stderr(true);
    gpu_done(rhi);
}

/* Uploads and readbacks check sizes against what the copy really touches:
 * a too-small texture upload or an out-of-range buffer upload is refused
 * (rather than copying past the staged data), and a 3D readback covers
 * every slice of the mip. All with zero validation errors. */
KLY_TEST(rhi_upload_and_readback_sizes) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyTexture t2 = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = 8, .height = 8,
                                                                  .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST,
                                                                  .name = "t2" });
    KlyBuffer b = storage(rhi, 64, "b");
    uint8_t px[8 * 8 * 4] = { 0 };
    kly_rhi_frame_begin(rhi);
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    KlyBarrier bar = { .texture = t2, .after = KLY_RHI_ACCESS_TRANSFER_WRITE, .discard = true };
    kly_cmd_barriers(cmd, &bar, 1);
    KLY_EXPECT(!kly_cmd_upload_texture(cmd, t2, 0, 0, px, 16)); /* 8x8 RGBA8 needs 256 bytes */
    KLY_EXPECT(!kly_cmd_upload_texture(cmd, t2, 3, 0, px, sizeof px)); /* no such mip */
    KLY_EXPECT(kly_cmd_upload_texture(cmd, t2, 0, 0, px, sizeof px));
    KLY_EXPECT(!kly_cmd_upload_buffer(cmd, b, 32, px, 64)); /* past the end */
    KLY_EXPECT(!kly_cmd_upload_buffer(cmd, b, UINT64_MAX - 8, px, 16));
    KLY_EXPECT(kly_cmd_upload_buffer(cmd, b, 32, px, 32));
    kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
    kly_rhi_frame_end(rhi);

    KlyTexture t3 = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .type = KLY_TEXTURE_3D, .format = KLY_FORMAT_RGBA8_UNORM,
                                                                  .width = 4, .height = 4, .depth_or_layers = 4,
                                                                  .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST |
                                                                           KLY_TEXTURE_TRANSFER_SRC,
                                                                  .name = "t3" });
    uint8_t vol[4 * 4 * 4 * 4], back[sizeof vol];
    for (uint32_t i = 0; i < sizeof vol; i++) vol[i] = (uint8_t)(i * 13 + 1);
    KLY_REQUIRE(kly_rhi_upload_texture_now(rhi, t3, 0, 0, vol, sizeof vol, KLY_RHI_ACCESS_TRANSFER_READ));
    KLY_EXPECT(!kly_rhi_readback_texture_now(rhi, t3, 0, 0, KLY_RHI_ACCESS_TRANSFER_READ, back, 64)); /* one slice */
    memset(back, 0, sizeof back);
    KLY_REQUIRE(kly_rhi_readback_texture_now(rhi, t3, 0, 0, KLY_RHI_ACCESS_TRANSFER_READ, back, sizeof back));
    KLY_EXPECT(memcmp(back, vol, sizeof vol) == 0);
    kly_rhi_texture_destroy(rhi, t2);
    kly_rhi_texture_destroy(rhi, t3);
    kly_rhi_buffer_destroy(rhi, b);
    gpu_done(rhi);
}

/* Subresource barriers and uploads: rewriting one mip of one layer keeps
 * every other mip and layer (contents and layout). */
KLY_TEST(rhi_subresource_uploads_keep_other_mips_and_layers) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyTexture t = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .type = KLY_TEXTURE_2D_ARRAY, .format = KLY_FORMAT_RGBA8_UNORM,
                                                                 .width = 8, .height = 8, .depth_or_layers = 2, .mip_levels = 3,
                                                                 .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST |
                                                                          KLY_TEXTURE_TRANSFER_SRC,
                                                                 .name = "array" });
    uint8_t px[3][8 * 8 * 4], back[8 * 8 * 4];
    for (uint32_t m = 0; m < 3; m++)
        for (uint32_t i = 0; i < sizeof px[m]; i++) px[m][i] = (uint8_t)(m * 50 + i);
    for (uint32_t l = 0; l < 2; l++)
        for (uint32_t m = 0; m < 3; m++) {
            uint64_t size = kly_format_mip_bytes(KLY_FORMAT_RGBA8_UNORM, 8, 8, m);
            KLY_REQUIRE(kly_rhi_upload_texture_now(rhi, t, m, l, px[m], size, KLY_RHI_ACCESS_SHADER_READ));
        }
    /* rewrite mip 1 of layer 1 only */
    uint8_t fresh[4 * 4 * 4];
    memset(fresh, 0xab, sizeof fresh);
    KLY_REQUIRE(kly_rhi_upload_texture_now(rhi, t, 1, 1, fresh, sizeof fresh, KLY_RHI_ACCESS_SHADER_READ));
    for (uint32_t l = 0; l < 2; l++)
        for (uint32_t m = 0; m < 3; m++) {
            uint64_t size = kly_format_mip_bytes(KLY_FORMAT_RGBA8_UNORM, 8, 8, m);
            KLY_REQUIRE(kly_rhi_readback_texture_now(rhi, t, m, l, KLY_RHI_ACCESS_SHADER_READ, back, size));
            KLY_EXPECT(memcmp(back, l == 1 && m == 1 ? fresh : px[m], (size_t)size) == 0);
        }
    /* an explicit barrier over a single mip of one layer, recorded in a frame */
    kly_rhi_frame_begin(rhi);
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    KlyBarrier b = { .texture = t, .before = KLY_RHI_ACCESS_SHADER_READ, .after = KLY_RHI_ACCESS_TRANSFER_WRITE,
                     .base_mip = 2, .mip_count = 1, .base_layer = 0, .layer_count = 1 };
    kly_cmd_barriers(cmd, &b, 1);
    uint8_t two[2 * 2 * 4] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    KLY_EXPECT(kly_cmd_upload_texture(cmd, t, 2, 0, two, sizeof two));
    b.before = KLY_RHI_ACCESS_TRANSFER_WRITE;
    b.after = KLY_RHI_ACCESS_SHADER_READ;
    kly_cmd_barriers(cmd, &b, 1);
    KlySyncPoint sp = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    KLY_REQUIRE(kly_rhi_readback_texture_now(rhi, t, 2, 0, KLY_RHI_ACCESS_SHADER_READ, back, sizeof two));
    KLY_EXPECT(memcmp(back, two, sizeof two) == 0);
    KLY_REQUIRE(kly_rhi_readback_texture_now(rhi, t, 0, 0, KLY_RHI_ACCESS_SHADER_READ, back, sizeof back));
    KLY_EXPECT(memcmp(back, px[0], sizeof back) == 0);
    kly_rhi_texture_destroy(rhi, t);
    gpu_done(rhi);
}

/* A blit converts between colour formats the way the runtime's present
 * path relies on: RGBA into BGRA swaps red and blue byte for byte (UNORM
 * to UNORM, and sRGB to sRGB, whose decode and re-encode cancel), and an
 * 8-bit UNORM into RGB10A2 keeps each value. */
KLY_TEST(rhi_blit_converts_colour_formats) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 16, H = 4 };
    uint8_t px[W * H * 4], back[W * H * 4];
    for (uint32_t i = 0; i < W * H; i++)
        px[i * 4 + 0] = (uint8_t)(i * 4), px[i * 4 + 1] = (uint8_t)(255 - i), px[i * 4 + 2] = (uint8_t)(i * 3 + 1),
        px[i * 4 + 3] = (uint8_t)(i * 2 + 7);
    struct { KlyFormat from, to; } cases[] = { { KLY_FORMAT_RGBA8_UNORM, KLY_FORMAT_BGRA8_UNORM },
                                               { KLY_FORMAT_RGBA8_SRGB, KLY_FORMAT_BGRA8_SRGB },
                                               { KLY_FORMAT_RGBA8_UNORM, KLY_FORMAT_RGB10A2_UNORM } };
    for (int c = 0; c < 3; c++) {
        if (!kly_rhi_format_blits(rhi, cases[c].from, false) || !kly_rhi_format_blits(rhi, cases[c].to, true)) {
            fprintf(stderr, "    note: format pair %d can't blit here, skipped\n", c);
            continue;
        }
        uint32_t usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_SRC | KLY_TEXTURE_TRANSFER_DST; /* views need SAMPLED */
        KlyTexture src = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = cases[c].from, .width = W, .height = H,
                                                                       .usage = usage, .name = "blit-src" });
        KlyTexture dst = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = cases[c].to, .width = W, .height = H,
                                                                       .usage = usage, .name = "blit-dst" });
        KLY_REQUIRE(src.id && dst.id);
        KLY_REQUIRE(kly_rhi_upload_texture_now(rhi, src, 0, 0, px, sizeof px, KLY_RHI_ACCESS_TRANSFER_READ));
        kly_rhi_frame_begin(rhi);
        KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
        KlyBarrier b = { .texture = dst, .before = KLY_RHI_ACCESS_NONE, .after = KLY_RHI_ACCESS_TRANSFER_WRITE, .discard = true };
        kly_cmd_barriers(cmd, &b, 1);
        kly_cmd_blit_texture(cmd, src, dst);
        b = (KlyBarrier){ .texture = dst, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_TRANSFER_READ };
        kly_cmd_barriers(cmd, &b, 1);
        KlySyncPoint sp = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
        kly_rhi_frame_end(rhi);
        kly_rhi_sync_wait(rhi, sp);
        KLY_REQUIRE(kly_rhi_readback_texture_now(rhi, dst, 0, 0, KLY_RHI_ACCESS_TRANSFER_READ, back, sizeof back));
        uint32_t bad = 0;
        for (uint32_t i = 0; i < W * H; i++) {
            const uint8_t *p = &px[i * 4];
            if (cases[c].to == KLY_FORMAT_RGB10A2_UNORM) {
                uint32_t v;
                memcpy(&v, &back[i * 4], 4);
                uint32_t r = v & 1023, g = (v >> 10) & 1023, bl = (v >> 20) & 1023;
                /* 8 to 10 bits: x * 1023 / 255, within a step of rounding */
                int er = (int)r - (int)((p[0] * 1023 + 127) / 255), eg = (int)g - (int)((p[1] * 1023 + 127) / 255),
                    eb = (int)bl - (int)((p[2] * 1023 + 127) / 255);
                bad += er < -1 || er > 1 || eg < -1 || eg > 1 || eb < -1 || eb > 1;
            } else {
                const uint8_t *q = &back[i * 4];
                bad += q[0] != p[2] || q[1] != p[1] || q[2] != p[0] || q[3] != p[3];
            }
        }
        KLY_EXPECT_EQ_INT(bad, 0);
        kly_rhi_texture_destroy(rhi, src);
        kly_rhi_texture_destroy(rhi, dst);
    }
    gpu_done(rhi);
}

/* Many cross-queue waits and many barriers in one call: nothing is
 * truncated (waits collapse to one per queue, barriers are flushed). */
KLY_TEST(rhi_many_waits_and_barriers) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { N = 40 };
    KlyBuffer bufs[N];
    for (int i = 0; i < N; i++) bufs[i] = storage(rhi, 256, "many");
    kly_rhi_frame_begin(rhi);
    KlySyncPoint points[N];
    for (int i = 0; i < N; i++) {
        KlyCmd *c = kly_rhi_cmd_begin(rhi, KLY_QUEUE_COMPUTE);
        kly_cmd_fill_buffer(c, bufs[i], 0, 256, (uint32_t)i + 1);
        points[i] = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &c, .cmd_count = 1 });
    }
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    KlyBarrier bars[N];
    for (int i = 0; i < N; i++)
        bars[i] = (KlyBarrier){ .buffer = bufs[i], .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_TRANSFER_READ };
    kly_cmd_barriers(cmd, bars, N);
    KlySyncPoint done = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1, .waits = points, .wait_count = N });
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, done);
    for (int i = 0; i < N; i++) {
        uint32_t v = 0;
        KLY_REQUIRE(kly_rhi_readback_buffer_now(rhi, bufs[i], 252, &v, 4));
        KLY_EXPECT_EQ_INT(v, (uint32_t)i + 1);
    }
    for (int i = 0; i < N; i++) kly_rhi_buffer_destroy(rhi, bufs[i]);
    gpu_done(rhi);
}

KLY_TEST(rhi_validation_layer_reports_errors) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    if (!kly_rhi_info(rhi)->validation) {
        kly_rhi_destroy(rhi);
        return;
    }
    /* A copy past the end of a buffer is a validation error: proves the
     * messenger is hooked up, so "0 errors" in other tests means something. */
    KlyBuffer a = storage(rhi, 64, "a"), b = storage(rhi, 64, "b");
    kly_log_set_stderr(false);
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    kly_cmd_copy_buffer(cmd, a, 0, b, 32, 64);
    kly_log_set_stderr(true);
    KLY_EXPECT(kly_rhi_validation_errors(rhi) > 0);
    kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 0 }); /* never submitted */
    kly_rhi_buffer_destroy(rhi, a);
    kly_rhi_buffer_destroy(rhi, b);
    kly_rhi_destroy(rhi);
}

/* ---- External memory ---------------------------------------------------------- */

/* One device exports a texture's memory, a second device (as another
 * process would) imports it and reads what the first one wrote: the
 * zero-copy path for play-mode frames. Skipped when the driver lacks the
 * extension (lavapipe has VK_KHR_external_memory_fd). */
KLY_TEST(rhi_external_memory_shares_a_texture) {
    KlyRhi *a = gpu();
    if (!a) return;
    const KlyRhiInfo *ia = kly_rhi_info(a);
    if (!ia->external_memory) {
        fprintf(stderr, "    note: %s has no external memory support, skipped\n", ia->device_name);
        gpu_done(a);
        return;
    }
    KlyRhi *b = gpu();
    KLY_REQUIRE(b != NULL);
    const KlyRhiInfo *ib = kly_rhi_info(b);
    KLY_EXPECT(memcmp(ia->device_uuid, ib->device_uuid, 16) == 0 && memcmp(ia->driver_uuid, ib->driver_uuid, 16) == 0);
    enum { W = 32, H = 16 };
    KlyTextureDesc d = { .format = KLY_FORMAT_RGBA8_UNORM, .width = W, .height = H,
                         .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_COLOR_TARGET | KLY_TEXTURE_TRANSFER_SRC |
                                  KLY_TEXTURE_TRANSFER_DST,
                         .name = "shared frame" };
    KlyExternalMemory mem;
    KlyTexture ta = kly_rhi_texture_create_exportable(a, &d, &mem);
    KLY_REQUIRE(ta.id != 0);
    KLY_EXPECT(mem.handle >= 0 && mem.size >= (uint64_t)W * H * 4);
    /* the exporter writes a pattern and hands the image over */
    uint8_t px[W * H * 4], back[W * H * 4];
    for (uint32_t i = 0; i < W * H; i++) {
        px[i * 4 + 0] = (uint8_t)(i * 7), px[i * 4 + 1] = (uint8_t)(i >> 2), px[i * 4 + 2] = 0x5a, px[i * 4 + 3] = 255;
    }
    KLY_REQUIRE(kly_rhi_upload_texture_now(a, ta, 0, 0, px, sizeof px, KLY_RHI_ACCESS_SHADER_READ));
    KlyCmd *cmd = kly_rhi_cmd_begin(a, KLY_QUEUE_GRAPHICS);
    kly_cmd_external_release(cmd, ta, KLY_RHI_ACCESS_SHADER_READ);
    kly_rhi_sync_wait(a, kly_rhi_submit(a, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 }));
    /* the importer takes it over and reads it back */
    KlyTexture tb = kly_rhi_texture_import(b, &d, &mem);
    KLY_REQUIRE(tb.id != 0);
    cmd = kly_rhi_cmd_begin(b, KLY_QUEUE_GRAPHICS);
    kly_cmd_external_acquire(cmd, tb, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rhi_sync_wait(b, kly_rhi_submit(b, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 }));
    memset(back, 0, sizeof back);
    KLY_REQUIRE(kly_rhi_readback_texture_now(b, tb, 0, 0, KLY_RHI_ACCESS_TRANSFER_READ, back, sizeof back));
    KLY_EXPECT(memcmp(px, back, sizeof px) == 0);
#if defined(_WIN32)
    kly_rhi_external_close(&mem); /* Windows: importing doesn't take the handle */
#endif
    /* a memory that doesn't fit is refused */
    KlyExternalMemory none = { .handle = -1 };
    KLY_EXPECT(kly_rhi_texture_import(b, &d, &none).id == 0);
    kly_rhi_texture_destroy(b, tb);
    kly_rhi_texture_destroy(a, ta);
    gpu_done(b);
    gpu_done(a);
}

/* ---- Windowed swapchain ---------------------------------------------------------
 * Needs a display: a desktop session, or Xvfb in CI (the "windowed" job runs
 * this suite under xvfb-run; the Windows job on a desktop session with
 * lavapipe). Skips cleanly without one, with KLY_HEADLESS set, or when the
 * device can't present to the window. */

/* Windowed tests open real windows, so they only run when asked for:
 * KLY_TEST_WINDOWED=1 (xvfb-run locally) or KLY_TEST_REQUIRE_WINDOW (CI). A
 * plain test run on a desktop never pops up windows. */
static bool windowed_requested(void) {
    const char *w = getenv("KLY_TEST_WINDOWED"), *r = getenv("KLY_TEST_REQUIRE_WINDOW");
    return (w && w[0] && strcmp(w, "0") != 0) || (r && r[0] && strcmp(r, "0") != 0);
}

static bool display_available(void) {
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

static void clear_and_present(KlyRhi *rhi, KlySwapchain *sc, KlyTexture img, float shade) {
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    KlyBarrier b = { .texture = img, .before = KLY_RHI_ACCESS_NONE, .after = KLY_RHI_ACCESS_COLOR_TARGET, .discard = true };
    kly_cmd_barriers(cmd, &b, 1);
    kly_cmd_begin_rendering(cmd, &(KlyRenderingDesc){
        .color_count = 1,
        .colors = { { .texture = img, .load = KLY_LOAD_CLEAR, .store = KLY_STORE_STORE,
                      .clear = { shade, 0.3f, 1.0f - shade, 1.0f } } } });
    kly_cmd_end_rendering(cmd);
    b = (KlyBarrier){ .texture = img, .before = KLY_RHI_ACCESS_COLOR_TARGET, .after = KLY_RHI_ACCESS_PRESENT };
    kly_cmd_barriers(cmd, &b, 1);
    kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1, .swapchain = sc });
}

/* KLY_TEST_REQUIRE_WINDOW turns every skip below into a failure (CI's
 * windowed jobs), so a broken display setup can't pass by skipping. */
static void window_skip(int line, const char *why) {
    const char *req = getenv("KLY_TEST_REQUIRE_WINDOW");
    if (req && req[0] && strcmp(req, "0") != 0) kly_test_fail(__FILE__, line, "%s", why);
    else fprintf(stderr, "    skip: %s\n", why);
}

KLY_TEST(rhi_windowed_swapchain_presents) {
    if (!display_available()) {
        window_skip(__LINE__, "no display (run under xvfb-run for the windowed swapchain test)");
        return;
    }
    KlyPlatform *p = kly_platform_create(&(KlyPlatformDesc){ .app_name = "kly-test-swapchain" });
    if (!p || kly_platform_headless(p)) {
        window_skip(__LINE__, "no windowing backend");
        kly_platform_destroy(p);
        return;
    }
    KlyWindow *w = kly_window_create(p, &(KlyWindowDesc){ .title = "klytotech swapchain test", .width = 320, .height = 200, .vulkan = true,
                                                           .resizable = true });
    KlyWindowNative wn = { 0 };
    if (!w || !kly_window_native(w, &wn) || !wn.system) {
        window_skip(__LINE__, "no native window handles");
        kly_window_destroy(w);
        kly_platform_destroy(p);
        return;
    }
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_rhi_window", .validation = KLY_RHI_VALIDATION_ON,
                                                .window_system = (KlyWindowSystem)wn.system });
    if (!rhi) {
        window_skip(__LINE__, "no Vulkan device with surface support");
        kly_window_destroy(w);
        kly_platform_destroy(p);
        return;
    }
    int32_t pw, ph;
    kly_window_pixel_size(w, &pw, &ph);
    KlyNativeWindow nw = { (KlyWindowSystem)wn.system, wn.display, wn.window, wn.window_id };
    KlySwapchain *sc = kly_rhi_swapchain_create(rhi, &(KlySwapchainDesc){ .window = nw, .width = (uint32_t)pw,
                                                                         .height = (uint32_t)ph, .vsync = false });
    if (!sc) {
        /* Some devices can't present to this window (a headless adapter).
         * CI's windowed job sets KLY_TEST_REQUIRE_WINDOW so this can't pass
         * there by skipping. */
        window_skip(__LINE__, "the device can't present to this window (on Windows: a process in session 0, "
                              "e.g. started through WSL interop from a service, has no visible desktop)");
        kly_rhi_destroy(rhi);
        kly_window_destroy(w);
        kly_platform_destroy(p);
        return;
    }
    KLY_EXPECT(kly_rhi_swapchain_format(sc) != KLY_FORMAT_UNDEFINED);
    uint32_t presented = 0;
    for (int frame = 0; frame < 12; ++frame) {
        kly_platform_pump(p);
        KlyEvent ev;
        while (kly_platform_poll_event(p, &ev)) {
        }
        if (frame == 6) {
            /* A resize mid-run rebuilds the swapchain. */
            kly_window_set_size(w, 400, 240);
            kly_window_pixel_size(w, &pw, &ph);
            KLY_EXPECT(kly_rhi_swapchain_resize(rhi, sc, (uint32_t)pw, (uint32_t)ph));
        }
        kly_rhi_frame_begin(rhi);
        KlyTexture img = kly_rhi_swapchain_acquire(rhi, sc);
        if (!img.id) {
            kly_rhi_frame_end(rhi);
            kly_window_pixel_size(w, &pw, &ph);
            kly_rhi_swapchain_resize(rhi, sc, (uint32_t)pw, (uint32_t)ph);
            continue;
        }
        clear_and_present(rhi, sc, img, (float)frame / 12.0f);
        presented += kly_rhi_swapchain_present(rhi, sc);
        kly_rhi_frame_end(rhi);
    }
    KLY_EXPECT(presented >= 8);
    kly_rhi_wait_idle(rhi);
    kly_rhi_swapchain_destroy(rhi, sc);
    gpu_done(rhi);
    kly_window_destroy(w);
    kly_platform_destroy(p);
}
