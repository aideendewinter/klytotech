/* Render tests for the FULL path and the renderer's newer pieces: PBR with
 * shadows and clustered lights over several frames (TAA, bloom, sync
 * validation), settings and pipeline rebuilds, textures (residency, BCn
 * decode), mirrored instances, two-phase occlusion culling, views with
 * many zones, cross-fade dithering and stable cascades.
 *
 * Set KLY_TEST_SHOTS=<dir> to write the rendered images there (PPM). */
#include "kly_test.h"
#include "fixtures/asset_fixtures.h"
#include "kly/assets.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/render_assets.h"
#include "kly/render_view.h"
#include "kly/settings.h"
#include "kly/thread.h"
#include "kly/material.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stb_image_write.h>

/* ---- Helpers ------------------------------------------------------------------ */

typedef struct TestMesh {
    KlyVec3 *pos, *nrm;
    KlyVec2 *uv;
    KlyVec4 *tan;
    uint32_t *idx;
    uint32_t nv, ni;
    KlySubmesh sub;
} TestMesh;

static void mesh_free(TestMesh *m) {
    kly_free(m->pos);
    kly_free(m->nrm);
    kly_free(m->uv);
    kly_free(m->tan);
    kly_free(m->idx);
}

static KlyMeshData mesh_view(const TestMesh *m) {
    return (KlyMeshData){ .positions = m->pos, .normals = m->nrm, .uvs = m->uv, .tangents = m->tan, .vertex_count = m->nv,
                          .indices = m->idx, .index_count = m->ni, .submeshes = &m->sub, .submesh_count = 1 };
}

/* Box centred on the origin, outward normals, CCW front faces, material `mat`. */
static TestMesh make_box(KlyVec3 half, uint32_t mat) {
    TestMesh m = { 0 };
    m.nv = 24;
    m.ni = 36;
    m.pos = KLY_NEW_ARRAY(KlyVec3, 24);
    m.nrm = KLY_NEW_ARRAY(KlyVec3, 24);
    m.uv = KLY_NEW_ARRAY(KlyVec2, 24);
    m.tan = KLY_NEW_ARRAY(KlyVec4, 24);
    m.idx = KLY_NEW_ARRAY(uint32_t, 36);
    static const float faces[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (int f = 0; f < 6; f++) {
        KlyVec3 n = kly_v3(faces[f][0], faces[f][1], faces[f][2]);
        KlyVec3 u = fabsf(n.y) > 0.5f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
        KlyVec3 v = kly_v3_cross(n, u);
        for (int k = 0; k < 4; k++) {
            float su = (k == 1 || k == 2) ? 1.0f : -1.0f, sv = (k >= 2) ? 1.0f : -1.0f;
            KlyVec3 p = kly_v3_add(n, kly_v3_add(kly_v3_scale(u, su), kly_v3_scale(v, sv)));
            m.pos[f * 4 + k] = kly_v3_mul(p, half);
            m.nrm[f * 4 + k] = n;
            m.uv[f * 4 + k] = kly_v2(su * 0.5f + 0.5f, sv * 0.5f + 0.5f);
            m.tan[f * 4 + k] = kly_v4(u.x, u.y, u.z, 1.0f);
        }
        uint32_t b = (uint32_t)f * 4;
        uint32_t tri[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
        memcpy(&m.idx[f * 6], tri, sizeof tri);
    }
    m.sub = (KlySubmesh){ 0, 36, mat };
    return m;
}

static KlyMat4 at(float x, float y, float z) { return kly_mat4_translate(kly_v3(x, y, z)); }

static KlyRhi *gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_render_full", .validation = KLY_RHI_VALIDATION_ON });
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "FULL path GPU tests on a Vulkan device" : "no Vulkan device, GPU tests skipped");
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
typedef struct CopyBuf { KlyRgBuffer src, dst; uint64_t size; } CopyBuf;

static void exec_copy_tex(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyTex *d = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

static void exec_copy_buf(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyBuf *d = data;
    kly_cmd_copy_buffer(cmd, kly_rg_get_buffer(ctx, d->src), 0, kly_rg_get_buffer(ctx, d->dst), 0, d->size);
}

static void readback_tex(KlyRenderGraph *g, KlyRgTexture t, KlyBuffer dst) {
    CopyTex d = { t, kly_rg_import_buffer(g, "readback", dst, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
    kly_rg_use_texture(g, p, t, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
}

static void readback_buf(KlyRenderGraph *g, KlyRgBuffer b, KlyBuffer dst, uint64_t size) {
    CopyBuf d = { b, kly_rg_import_buffer(g, "readback", dst, size, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ), size };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_buf, &d, sizeof d);
    kly_rg_use_buffer(g, p, b, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
}

static KlyBuffer host_buffer(KlyRhi *rhi, uint64_t size) {
    return kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = size, .memory = KLY_MEMORY_READBACK, .name = "host" });
}

static void run_graph(KlyRhi *rhi, KlyRenderGraph *g) {
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
}

typedef struct Rgba8 { uint8_t r, g, b, a; } Rgba8;

static void shot(const char *name, const Rgba8 *px, uint32_t w, uint32_t h) {
    const char *dir = getenv("KLY_TEST_SHOTS");
    if (!dir) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6 %u %u 255\n", w, h);
    for (uint32_t i = 0; i < w * h; i++) fwrite(&px[i], 1, 3, f);
    fclose(f);
}

static float lum(Rgba8 p) { return 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b; }

/* Average luminance of a pixel rectangle. */
static float area_lum(const Rgba8 *px, uint32_t w, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    float s = 0;
    for (uint32_t y = y0; y < y1; y++)
        for (uint32_t x = x0; x < x1; x++) s += lum(px[y * w + x]);
    return s / (float)((x1 - x0) * (y1 - y0));
}

/* ---- A lit room ------------------------------------------------------------------- */

/* Floor (grey), a tall pillar casting a shadow towards +Z / +X, a red box,
 * a mirrored instanced box (blue, under a negative X scale), a glass box
 * (alpha blended) and an emissive cube for bloom. */
typedef struct Room {
    TestMesh floor, pillar, box, glass, lamp;
    KlyCookMesh meshes[5];
    KlyCookInstance inst[7];
    KlyMaterialDesc mats[6];
    KlyZoneBatch batch;
} Room;

static void room_init(Room *rm) {
    memset(rm, 0, sizeof *rm);
    rm->floor = make_box(kly_v3(30, 0.5f, 30), 0);
    rm->pillar = make_box(kly_v3(1, 6, 1), 1);
    rm->box = make_box(kly_v3(1, 1, 1), 2);
    rm->glass = make_box(kly_v3(1, 1, 1), 3);
    rm->lamp = make_box(kly_v3(0.3f, 0.3f, 0.3f), 4);
    rm->meshes[0] = (KlyCookMesh){ 1, mesh_view(&rm->floor) };
    rm->meshes[1] = (KlyCookMesh){ 2, mesh_view(&rm->pillar) };
    rm->meshes[2] = (KlyCookMesh){ 3, mesh_view(&rm->box) };
    rm->meshes[3] = (KlyCookMesh){ 4, mesh_view(&rm->glass) };
    rm->meshes[4] = (KlyCookMesh){ 5, mesh_view(&rm->lamp) };
    rm->inst[0] = (KlyCookInstance){ 0, at(0, -0.5f, 0), 1 };
    rm->inst[1] = (KlyCookInstance){ 1, at(0, 6, -4), 2 };
    rm->inst[2] = (KlyCookInstance){ 2, at(-4, 1, -2), 3 };
    /* the same box mirrored (instanced: two uses) */
    rm->inst[3] = (KlyCookInstance){ 2, kly_mat4_trs(kly_v3(4, 1, -2), kly_quat_identity(), kly_v3(-1, 1, 1)), 4 };
    rm->inst[4] = (KlyCookInstance){ 3, at(0, 1, 2), 5 };
    rm->inst[5] = (KlyCookInstance){ 4, at(-3, 3, 3), 6 };
    rm->inst[6] = (KlyCookInstance){ 2, at(9, 1, -9), 7 };
    rm->mats[0] = (KlyMaterialDesc){ .base_color = { 0.6f, 0.6f, 0.6f, 1 }, .roughness = 0.9f, .base_color_texture = KLY_BINDLESS_NONE };
    rm->mats[1] = (KlyMaterialDesc){ .base_color = { 0.7f, 0.65f, 0.5f, 1 }, .roughness = 0.7f, .base_color_texture = KLY_BINDLESS_NONE };
    rm->mats[2] = (KlyMaterialDesc){ .base_color = { 0.8f, 0.15f, 0.1f, 1 }, .roughness = 0.4f, .base_color_texture = KLY_BINDLESS_NONE };
    rm->mats[3] = (KlyMaterialDesc){ .base_color = { 0.2f, 0.5f, 1.0f, 0.4f }, .roughness = 0.1f, .base_color_texture = KLY_BINDLESS_NONE,
                                     .flags = KLY_RENDER_MATERIAL_ALPHA_BLEND };
    rm->mats[4] = (KlyMaterialDesc){ .base_color = { 1, 1, 1, 1 }, .emissive = { 20, 16, 10 }, .base_color_texture = KLY_BINDLESS_NONE,
                                     .flags = KLY_RENDER_MATERIAL_UNLIT };
    KLY_CHECK(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = rm->meshes, .mesh_count = 5, .instances = rm->inst,
                                                .instance_count = 7, .materials = rm->mats, .material_count = 5 }, &rm->batch));
}

static void room_free(Room *rm) {
    kly_zone_batch_free(&rm->batch);
    mesh_free(&rm->floor);
    mesh_free(&rm->pillar);
    mesh_free(&rm->box);
    mesh_free(&rm->glass);
    mesh_free(&rm->lamp);
}

static KlyRenderView room_view(uint32_t w, uint32_t h, KlyVec3 eye, const KlyViewZone *vz, const KlyRenderLight *lights,
                               uint32_t nl) {
    /* camera-relative: the camera is at the origin, the zone offset by -eye */
    KlyRenderView v = {
        .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(kly_v3(0, 1, -2), eye), kly_v3(0, 1, 0)),
        .proj = kly_mat4_perspective(60 * KLY_DEG2RAD, (float)w / (float)h, 0.1f, 200.0f),
        .width = w, .height = h,
        .clear_color = { 0.45f, 0.6f, 0.8f, 1 },
        .sun_direction = kly_v3_norm(kly_v3(-0.4f, 1.0f, -0.6f)),
        .sun_color = { 1.6f, 1.55f, 1.45f },
        .ambient = { 0.25f, 0.3f, 0.38f },
        .zones = vz, .zone_count = 1,
        .cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE | KLY_CULL_HIZ,
        .path = KLY_RENDER_PATH_FULL,
        .camera_position = { eye.x, eye.y, eye.z },
        .lights = lights, .light_count = nl,
    };
    return v;
}

KLY_TEST(render_full_lit_scene_over_frames) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 160, H = 96, FRAMES = 10 };
    Room rm;
    room_init(&rm);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlyRenderZone *z = kly_renderer_zone_create(r, &rm.batch, rm.mats, 5);
    KlyViewHistory *hist = kly_view_history_create(r);
    KlyRenderLight lights[2] = {
        { .type = KLY_LIGHT_POINT, .color = { 1.0f, 0.6f, 0.3f }, .intensity = 30, .range = 10, .shadows = true },
        { .type = KLY_LIGHT_SPOT, .color = { 0.4f, 0.8f, 1.0f }, .intensity = 60, .range = 15, .direction = { 0, -1, 0 },
          .inner_angle = 0.3f, .outer_angle = 0.5f, .shadows = true },
    };
    KlyBuffer px = host_buffer(rhi, W * H * 4), px0 = host_buffer(rhi, W * H * 4);
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyVec3 eye = kly_v3(0, 5, 14), prev = eye;
    double gpu_ms = 0;
    for (int f = 0; f < FRAMES; f++) {
        /* a slow dolly: TAA reprojects with the camera motion */
        eye = kly_v3(0.05f * (float)f, 5, 14 - 0.1f * (float)f);
        KlyViewZone vz = { z, kly_v3_sub(kly_v3(0, 0, 0), eye) };
        lights[0].position = kly_v3_sub(kly_v3(-3, 2.5f, 4), eye);
        lights[1].position = kly_v3_sub(kly_v3(5, 6, 4), eye);
        KlyRenderView v = room_view(W, H, eye, &vz, lights, 2);
        v.history = hist;
        v.camera_motion = kly_v3_sub(eye, prev);
        prev = eye;
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
        KLY_EXPECT(vo.shadow_atlas.id != 0);
        readback_tex(g, vo.color, f == 0 ? px0 : px);
        run_graph(rhi, g);
        KlyGpuScope sc[64];
        uint32_t ns = kly_rhi_gpu_scopes(rhi, sc, 64);
        for (uint32_t i = 0; i < ns; i++) if (sc[i].depth == 0) gpu_ms += sc[i].ms;
    }
    KLY_EXPECT_EQ_INT(kly_view_history_frames(hist), FRAMES);
    const Rgba8 *img = kly_rhi_buffer_map(rhi, px), *first = kly_rhi_buffer_map(rhi, px0);
    shot("full_lit_first", first, W, H);
    shot("full_lit", img, W, H);
    /* sky at the top: blue dominates */
    Rgba8 sky = img[2 * W + W / 4];
    if (!(sky.b > sky.r + 20 && sky.b > 120)) fprintf(stderr, "    sky (%d,%d,%d)\n", sky.r, sky.g, sky.b);
    KLY_EXPECT(sky.b > sky.r + 20 && sky.b > 120);
    /* nothing is black or blown out across the whole image */
    float avg = area_lum(img, W, 0, 0, W, H);
    KLY_EXPECT(avg > 40 && avg < 230);
    /* the converged image is close to the first frame (no ghosting, no drift) */
    float diff = 0;
    for (uint32_t i = 0; i < W * H; i++) diff += fabsf(lum(img[i]) - lum(first[i]));
    KLY_EXPECT(diff / (W * H) < 25);
    if (gpu_ms > 0) fprintf(stderr, "    note: FULL path %ux%u, %d frames: %.2f ms GPU per frame\n", W, H, FRAMES, gpu_ms / FRAMES);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px);
    kly_rhi_buffer_destroy(rhi, px0);
    kly_view_history_destroy(r, hist);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    room_free(&rm);
    gpu_done(rhi);
}

/* Two-phase occlusion: with a history, culling tests last frame's depth
 * first and re-tests what that rejected against this frame's depth, so the
 * image matches drawing without occlusion culling on every frame, even as
 * the camera moves and things come into view. */
KLY_TEST(render_full_two_phase_occlusion_loses_nothing) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 128, H = 90, FRAMES = 6 }; /* odd mip sizes on purpose */
    Room rm;
    room_init(&rm);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyRenderSettings rs;
    kly_render_settings_default(&rs);
    rs.aa = KLY_AA_OFF; /* compare exact images */
    rs.bloom = false;
    kly_renderer_set_settings(r, &rs);
    KlyRenderZone *z = kly_renderer_zone_create(r, &rm.batch, rm.mats, 5);
    KlyViewHistory *hist = kly_view_history_create(r);
    KlyBuffer px[2] = { host_buffer(rhi, W * H * 4), host_buffer(rhi, W * H * 4) };
    KlyBuffer late = host_buffer(rhi, rm.batch.group_count * 4), early = host_buffer(rhi, rm.batch.group_count * 4);
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyVec3 prev = kly_v3(-6, 1.5f, -14);
    uint32_t late_total = 0, early_total = 0, mismatched_frames = 0;
    for (int f = 0; f < FRAMES; f++) {
        /* behind the pillar looking at it, then stepping out sideways: what
         * is behind it comes into view from frame to frame */
        KlyVec3 eye = kly_v3(-1.5f + 0.8f * (float)f, 1.5f + 0.7f * (float)f, -12);
        KlyViewZone vz = { z, kly_v3_sub(kly_v3(0, 0, 0), eye) };
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        bool have_late = false;
        for (int i = 0; i < 2; i++) {
            KlyRenderView v = room_view(W, H, eye, &vz, NULL, 0);
            v.view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, 0, 1), kly_v3(0, 1, 0));
            v.flags = KLY_VIEW_NO_SHADOWS;
            if (i == 0) {
                v.history = hist;
                v.camera_motion = kly_v3_sub(eye, prev);
            } else {
                v.cull_flags &= ~(uint32_t)KLY_CULL_HIZ;
            }
            KlyViewOutputs vo = kly_render_add_view(g, r, &v, i ? "reference" : "main");
            readback_tex(g, vo.color, px[i]);
            if (i == 0 && vo.counts_late.id) {
                readback_buf(g, vo.counts_late, late, rm.batch.group_count * 4);
                readback_buf(g, vo.counts, early, rm.batch.group_count * 4);
                have_late = true;
            }
        }
        run_graph(rhi, g);
        prev = eye;
        const Rgba8 *a = kly_rhi_buffer_map(rhi, px[0]), *b = kly_rhi_buffer_map(rhi, px[1]);
        uint32_t diff = 0;
        for (uint32_t i = 0; i < W * H; i++) diff += memcmp(&a[i], &b[i], 3) != 0;
        if (diff) {
            fprintf(stderr, "    frame %d: %u pixels differ\n", f, diff);
            mismatched_frames++;
            char name[32];
            snprintf(name, sizeof name, "two_phase_%d", f);
            shot(name, a, W, H);
            snprintf(name, sizeof name, "two_phase_ref_%d", f);
            shot(name, b, W, H);
        }
        KLY_EXPECT(have_late == (f > 0));
        if (have_late) {
            const uint32_t *n = kly_rhi_buffer_map(rhi, late), *e = kly_rhi_buffer_map(rhi, early);
            for (uint32_t gi = 0; gi < rm.batch.group_count; gi++) {
                late_total += n[gi];
                early_total += e[gi];
            }
        }
    }
    KLY_EXPECT_EQ_INT(mismatched_frames, 0);
    KLY_EXPECT(early_total > 0);
    fprintf(stderr, "    note: two-phase culling: %u clusters drawn early, %u late over %d frames\n", early_total,
            late_total, FRAMES - 1);
    kly_rg_destroy(g);
    for (int i = 0; i < 2; i++) kly_rhi_buffer_destroy(rhi, px[i]);
    kly_rhi_buffer_destroy(rhi, late);
    kly_rhi_buffer_destroy(rhi, early);
    kly_view_history_destroy(r, hist);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    room_free(&rm);
    gpu_done(rhi);
}

/* ---- CPU pieces -------------------------------------------------------------------- */

KLY_TEST(render_bc_decode_matches_the_block_formats) {
    /* BC1: c0 = pure red (0xf800), c1 = pure blue (0x001f), c0 > c1 so four
     * colours; texel i uses index i % 4 (0 red, 1 blue, 2 2/3 red, 3 1/3 red) */
    uint8_t bc1[8] = { 0x00, 0xf8, 0x1f, 0x00, 0xe4, 0xe4, 0xe4, 0xe4 };
    uint8_t out[16 * 4];
    KLY_REQUIRE(kly_bc_decode_rgba8(KLY_FORMAT_BC1_RGBA_UNORM, bc1, 4, 4, out));
    KLY_EXPECT(out[0] == 255 && out[1] == 0 && out[2] == 0 && out[3] == 255);
    KLY_EXPECT(out[4] == 0 && out[6] == 255);
    KLY_EXPECT(out[8] == 170 && out[10] == 85);
    KLY_EXPECT(out[12] == 85 && out[14] == 170);
    /* BC1 three-colour mode (c0 <= c1): index 3 is transparent black */
    uint8_t bc1t[8] = { 0x1f, 0x00, 0x00, 0xf8, 0xff, 0xff, 0xff, 0xff };
    KLY_REQUIRE(kly_bc_decode_rgba8(KLY_FORMAT_BC1_RGBA_SRGB, bc1t, 4, 4, out));
    KLY_EXPECT(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0);
    /* BC4: endpoints 255 and 0 (eight values), all texels index 1 -> 0 */
    uint8_t bc4[8] = { 255, 0, 0x49, 0x92, 0x24, 0x49, 0x92, 0x24 };
    KLY_REQUIRE(kly_bc_decode_rgba8(KLY_FORMAT_BC4_UNORM, bc4, 4, 4, out));
    for (int i = 0; i < 16; i++) KLY_EXPECT(out[i * 4] == 0 && out[i * 4 + 3] == 255);
    /* BC5: two BC4 channels; first all index 0 (200), second all index 0 (50) */
    uint8_t bc5[16] = { 200, 10, 0, 0, 0, 0, 0, 0, 50, 10, 0, 0, 0, 0, 0, 0 };
    KLY_REQUIRE(kly_bc_decode_rgba8(KLY_FORMAT_BC5_UNORM, bc5, 4, 4, out));
    KLY_EXPECT(out[0] == 200 && out[1] == 50 && out[2] == 0);
    /* BC3: alpha block (all 128) + colour block (white) */
    uint8_t bc3[16] = { 128, 128, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0 };
    KLY_REQUIRE(kly_bc_decode_rgba8(KLY_FORMAT_BC3_UNORM, bc3, 3, 2, out)); /* partial block */
    KLY_EXPECT(out[0] == 255 && out[1] == 255 && out[2] == 255 && out[3] == 128);
    KLY_EXPECT(!kly_bc_decode_rgba8(KLY_FORMAT_BC7_UNORM, bc3, 4, 4, out));
}

KLY_TEST(render_cascades_are_stable) {
    KlyMat4 proj = kly_mat4_perspective(70 * KLY_DEG2RAD, 16.0f / 9.0f, 0.1f, 1000.0f);
    KlyVec3 sun = kly_v3_norm(kly_v3(0.3f, 1.0f, 0.4f));
    const uint32_t res = 1024;
    KlyCascades a, b;
    /* turning the camera keeps every cascade's size */
    kly_render_cascades(kly_mat4_from_quat(kly_quat_axis_angle(kly_v3(0, 1, 0), 0.0f)), proj, sun, kly_dv3(0, 0, 0), 3, 150,
                        res, &a);
    kly_render_cascades(kly_mat4_from_quat(kly_quat_axis_angle(kly_v3(0, 1, 0), 1.1f)), proj, sun, kly_dv3(0, 0, 0), 3, 150,
                        res, &b);
    KLY_EXPECT_EQ_INT(a.count, 3);
    for (uint32_t c = 0; c < 3; c++) {
        KLY_EXPECT(fabsf(a.view_proj[c].m[0] - b.view_proj[c].m[0]) < 1e-6f);
        KLY_EXPECT(a.texel_world[c] == b.texel_world[c]);
        if (c) KLY_EXPECT(a.split_far[c] > a.split_far[c - 1]);
    }
    KLY_EXPECT(fabsf(a.split_far[2] - 150) < 1e-3f);
    /* moving the camera moves a fixed world point by whole texels in the
     * cascade (or not at all): no crawling shadow edges */
    KlyMat4 view = kly_mat4_identity();
    KlyDVec3 world_pt = kly_dv3(1000.25, 3.5, -2000.75);
    float frac0 = -1;
    for (int i = 0; i < 6; i++) {
        KlyDVec3 cam = kly_dv3(1000.0 + 0.37 * i, 2.0, -2000.0 + 0.21 * i);
        KlyCascades c;
        kly_render_cascades(view, proj, sun, cam, 2, 100, res, &c);
        KlyVec3 rel = kly_v3((float)(world_pt.x - cam.x), (float)(world_pt.y - cam.y), (float)(world_pt.z - cam.z));
        KlyVec4 clip = kly_mat4_mul_v4(c.view_proj[0], kly_v4(rel.x, rel.y, rel.z, 1));
        float texels = (clip.x * 0.5f + 0.5f) * (float)res;
        float frac = texels - floorf(texels);
        if (frac0 < 0) frac0 = frac;
        KLY_EXPECT(fabsf(frac - frac0) < 0.02f || fabsf(fabsf(frac - frac0) - 1.0f) < 0.02f);
    }
}

KLY_TEST(render_jitter_is_a_subpixel_sequence) {
    float sx = 0, sy = 0;
    for (uint32_t i = 0; i < 8; i++) {
        KlyVec2 j = kly_render_jitter(i);
        KLY_EXPECT(j.x >= -0.5f && j.x < 0.5f && j.y >= -0.5f && j.y < 0.5f);
        KlyVec2 k = kly_render_jitter(i + 8);
        KLY_EXPECT(j.x == k.x && j.y == k.y);
        sx += j.x;
        sy += j.y;
    }
    KLY_EXPECT(fabsf(sx) < 0.6f && fabsf(sy) < 0.6f); /* roughly centred */
}

/* Mirrored instances get flipped groups; merged mirrored geometry is
 * re-wound so its triangles still face along their normals. */
KLY_TEST(render_cook_mirrored_instances) {
    TestMesh box = make_box(kly_v3(1, 1, 1), 0);
    KlyCookMesh meshes[2] = { { 1, mesh_view(&box) }, { 2, mesh_view(&box) } };
    KlyMat4 mirror = kly_mat4_trs(kly_v3(5, 0, 0), kly_quat_identity(), kly_v3(-1, 1, 1));
    KlyCookInstance inst[4] = {
        { 0, at(0, 0, 0), 1 }, { 0, mirror, 2 }, /* mesh 0: instanced (plain + mirrored) */
        { 1, mirror, 3 },                          /* mesh 1: merged, mirrored */
        { 0, at(0, 0, 9), 4 },
    };
    KlyMaterialDesc mat = { .base_color = { 1, 1, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = meshes, .mesh_count = 2, .instances = inst, .instance_count = 4,
                                                  .materials = &mat, .material_count = 1 }, &b));
    KLY_EXPECT_EQ_INT(b.group_count, 2);
    uint32_t flipped = 0;
    for (uint32_t g = 0; g < b.group_count; g++) {
        if (!(b.groups[g].pipeline_key & KLY_RENDER_GROUP_FLIP_WINDING)) continue;
        flipped++;
        /* one instanced draw of the single mirrored instance */
        KLY_EXPECT_EQ_INT(b.groups[g].draw_count, 1);
        KLY_EXPECT_EQ_INT(b.draws[b.groups[g].first_draw].instance_count, 1);
    }
    KLY_EXPECT_EQ_INT(flipped, 1);
    /* merged geometry: every triangle's winding agrees with its normal */
    uint32_t bad = 0, merged_tris = 0;
    for (uint32_t g = 0; g < b.group_count; g++) {
        if (b.groups[g].pipeline_key & KLY_RENDER_GROUP_FLIP_WINDING) continue;
        for (uint32_t i = 0; i < b.groups[g].item_count; i++) {
            const KlyDrawItem *it = &b.items[b.groups[g].first_item + i];
            if (b.instance_guids[it->instance]) continue; /* instanced, not merged */
            const KlyGpuCluster *cl = &b.clusters[it->cluster];
            for (uint32_t t = 0; t < cl->index_count; t += 3) {
                const KlyGpuVertex *v0 = &b.vertices[b.indices[cl->first_index + t]];
                const KlyGpuVertex *v1 = &b.vertices[b.indices[cl->first_index + t + 1]];
                const KlyGpuVertex *v2 = &b.vertices[b.indices[cl->first_index + t + 2]];
                KlyVec3 e1 = kly_v3(v1->px - v0->px, v1->py - v0->py, v1->pz - v0->pz);
                KlyVec3 e2 = kly_v3(v2->px - v0->px, v2->py - v0->py, v2->pz - v0->pz);
                /* decode the stored normal's sign along the geometric normal */
                KlyVec3 gn = kly_v3_cross(e1, e2);
                float nx = (float)(int16_t)(v0->normal & 0xffff), ny = (float)(int16_t)(v0->normal >> 16);
                float nz = 32767.0f - fabsf(nx) - fabsf(ny);
                if (nz >= 0 && kly_v3_dot(gn, kly_v3(nx, ny, nz)) < 0) bad++;
                merged_tris++;
            }
        }
    }
    KLY_EXPECT(merged_tris > 0);
    KLY_EXPECT_EQ_INT(bad, 0);
    kly_zone_batch_free(&b);
    mesh_free(&box);
}

/* ---- GPU: textures, settings, zones, mirroring, dithering ------------------------------ */

static KlyRenderView basic_view(uint32_t w, uint32_t h, const KlyViewZone *vz, uint32_t n) {
    return (KlyRenderView){
        .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, 0, -1), kly_v3(0, 1, 0)),
        .proj = kly_mat4_perspective(60 * KLY_DEG2RAD, (float)w / (float)h, 0.1f, 200.0f),
        .width = w, .height = h, .clear_color = { 0, 0, 0, 1 },
        .sun_direction = { 0, 0, 1 }, .sun_color = { 0, 0, 0 }, .ambient = { 1, 1, 1 },
        .zones = vz, .zone_count = n, .cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE,
    };
}

KLY_TEST(render_textures_are_resident_while_used) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 64, H = 64 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    /* 8x8 checker (red / green) with its whole mip chain */
    uint8_t mip0[8 * 8 * 4], mip1[4 * 4 * 4], mip2[2 * 2 * 4], mip3[4];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            uint8_t *p = &mip0[(y * 8 + x) * 4];
            bool red = ((x >> 2) ^ (y >> 2)) & 1;
            p[0] = red ? 255 : 0, p[1] = red ? 0 : 255, p[2] = 0, p[3] = 255;
        }
    memset(mip1, 128, sizeof mip1);
    memset(mip2, 128, sizeof mip2);
    memset(mip3, 128, sizeof mip3);
    KlyTextureMip mips[4] = { { mip0, sizeof mip0 }, { mip1, sizeof mip1 }, { mip2, sizeof mip2 }, { mip3, sizeof mip3 } };
    KlyRenderTextureDesc td = { .format = KLY_FORMAT_RGBA8_UNORM, .width = 8, .height = 8, .mip_count = 4, .mips = mips,
                                .name = "checker" };
    uint32_t idx = kly_renderer_texture_acquire(r, 77, &td);
    KLY_REQUIRE(idx != KLY_BINDLESS_NONE);
    KLY_EXPECT(kly_renderer_texture_acquire(r, 77, NULL) == idx); /* resident: by GUID only */
    KLY_EXPECT(kly_renderer_texture_find(r, 77) == idx);
    KLY_EXPECT(kly_renderer_texture_acquire(r, 78, NULL) == KLY_BINDLESS_NONE);
    KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 1);
    kly_renderer_texture_release(r, 77);
    KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 1);
    /* a block-compressed texture: native, or decoded when the device can't */
    uint8_t bc1[8] = { 0x00, 0xf8, 0x00, 0xf8, 0, 0, 0, 0 };
    KlyTextureMip bm = { bc1, 8 };
    KLY_EXPECT(kly_renderer_texture_acquire(r, 90, &(KlyRenderTextureDesc){ .format = KLY_FORMAT_BC1_RGBA_SRGB, .width = 4,
                                                                            .height = 4, .mip_count = 1, .mips = &bm })
               != KLY_BINDLESS_NONE);
    /* a box textured with the checker; the zone owns the remaining reference */
    TestMesh box = make_box(kly_v3(1, 1, 1), 0);
    KlyCookMesh cm = { 1, mesh_view(&box) };
    KlyCookInstance ci = { 0, at(0, 0, -4), 1 };
    KlyMaterialDesc mat = { .base_color = { 1, 1, 1, 1 }, .base_color_texture = idx };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &ci, .instance_count = 1,
                                                  .materials = &mat, .material_count = 1 }, &b));
    KlyRenderZone *z = kly_renderer_zone_create(r, &b, &mat, 1);
    uint64_t guid = 77;
    kly_renderer_zone_adopt_textures(z, &guid, 1);
    KlyViewZone vz = { z, kly_v3(0, 0, 0) };
    KlyRenderView v = basic_view(W, H, &vz, 1);
    KlyBuffer px = host_buffer(rhi, W * H * 4);
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    readback_tex(g, kly_render_add_view(g, r, &v, "main").color, px);
    run_graph(rhi, g);
    const Rgba8 *img = kly_rhi_buffer_map(rhi, px);
    shot("textured", img, W, H);
    uint32_t red = 0, green = 0;
    for (int i = 0; i < W * H; i++) {
        red += img[i].r > 200 && img[i].g < 60;
        green += img[i].g > 200 && img[i].r < 60;
    }
    KLY_EXPECT(red > 100 && green > 100);
    kly_renderer_zone_destroy(r, z);
    KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 1); /* only the BC1 one */
    kly_renderer_texture_release(r, 90);
    KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 0);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px);
    kly_zone_batch_free(&b);
    mesh_free(&box);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

KLY_TEST(render_settings_from_the_registry) {
    KlySettings *s = kly_settings_create();
    kly_settings_register_engine_defaults(s);
    KlyRenderSettings rs, def;
    kly_render_settings_default(&def);
    kly_render_settings_from(s, &rs);
    /* the table's defaults are the renderer's defaults */
    KLY_EXPECT(rs.shadow_quality == def.shadow_quality && rs.shadow_cascades == def.shadow_cascades);
    KLY_EXPECT(rs.shadow_distance == def.shadow_distance && rs.aa == def.aa && rs.bloom == def.bloom);
    KLY_EXPECT(fabsf(rs.sharpening - def.sharpening) < 1e-6f && rs.brightness == def.brightness);
    KLY_EXPECT(rs.anisotropy == def.anisotropy && rs.texture_quality == def.texture_quality);
    KLY_EXPECT(!rs.chromatic_aberration && !rs.film_grain);
    KLY_EXPECT(kly_setting_set_int(s, "render.shadows.cascades", 2));
    KLY_EXPECT(kly_setting_set_enum(s, "render.aa.mode", "fxaa"));
    KLY_EXPECT(kly_setting_set_float(s, "display.brightness", 1.5));
    kly_render_settings_from(s, &rs);
    KLY_EXPECT_EQ_INT(rs.shadow_cascades, 3); /* next-frame cost: not applied yet */
    KLY_EXPECT(rs.brightness == 1.5f);         /* immediate */
    kly_settings_apply_pending(s, KLY_APPLY_NEXT_FRAME);
    kly_render_settings_from(s, &rs);
    KLY_EXPECT_EQ_INT(rs.shadow_cascades, 2);
    KLY_EXPECT_EQ_INT(rs.aa, KLY_AA_FXAA);
    kly_settings_destroy(s);
}

KLY_TEST(render_full_settings_rebuild_and_paths) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 64 };
    Room rm;
    room_init(&rm);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyRenderZone *z = kly_renderer_zone_create(r, &rm.batch, rm.mats, 5);
    KlyRenderSettings rs = *kly_renderer_settings(r);
    KLY_EXPECT(!kly_renderer_set_settings(r, &rs)); /* nothing changed */
    rs.shadow_quality = 4;
    KLY_EXPECT(kly_renderer_set_settings(r, &rs)); /* shadow pipelines (depth bias) */
    rs.anisotropy = 2;
    KLY_EXPECT(kly_renderer_set_settings(r, &rs)); /* material sampler */
    KlyBuffer px[4];
    for (int i = 0; i < 4; i++) px[i] = host_buffer(rhi, W * H * 4);
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyVec3 eye = kly_v3(0, 4, 12);
    KlyViewZone vz = { z, kly_v3_sub(kly_v3(0, 0, 0), eye) };
    /* FXAA, no shadows, reduced (portal) quality and chromatic aberration +
     * grain each produce a valid image */
    for (int i = 0; i < 4; i++) {
        KlyRenderSettings s = rs;
        s.aa = i == 0 ? KLY_AA_FXAA : KLY_AA_OFF;
        s.shadow_quality = i == 1 ? 0 : 2;
        s.chromatic_aberration = s.film_grain = i == 3;
        kly_renderer_set_settings(r, &s);
        KlyRenderView v = room_view(W, H, eye, &vz, NULL, 0);
        if (i == 2) v.flags |= KLY_VIEW_REDUCED;
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
        KLY_EXPECT((vo.shadow_atlas.id != 0) == (i != 1));
        readback_tex(g, vo.color, px[i]);
        run_graph(rhi, g);
        const Rgba8 *img = kly_rhi_buffer_map(rhi, px[i]);
        float avg = area_lum(img, W, 0, 0, W, H);
        KLY_EXPECT(avg > 40 && avg < 230);
    }
    shot("settings_fxaa", kly_rhi_buffer_map(rhi, px[0]), W, H);
    shot("settings_noshadow", kly_rhi_buffer_map(rhi, px[1]), W, H);
    /* with shadows the pillar's shadow darkens the floor */
    float with = area_lum(kly_rhi_buffer_map(rhi, px[0]), W, 0, H / 2, W, H);
    float without = area_lum(kly_rhi_buffer_map(rhi, px[1]), W, 0, H / 2, W, H);
    KLY_EXPECT(with < without);
    kly_rg_destroy(g);
    for (int i = 0; i < 4; i++) kly_rhi_buffer_destroy(rhi, px[i]);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    room_free(&rm);
    gpu_done(rhi);
}

/* More zones than the old 64-zone limit, mirrored instances drawn facing
 * the camera, and a cross-fade pair covering every pixel exactly once. */
KLY_TEST(render_many_zones_mirroring_and_crossfade) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 96, NZ = 100 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    TestMesh box = make_box(kly_v3(0.4f, 0.4f, 0.4f), 0);
    KlyCookMesh cm = { 1, mesh_view(&box) };
    KlyMaterialDesc red = { .base_color = { 1, 0, 0, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KlyMaterialDesc green = { .base_color = { 0, 1, 0, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    /* one box per zone, mirrored and instanced (threshold 1) */
    KlyMat4 mirror = kly_mat4_trs(kly_v3(0, 0, 0), kly_quat_axis_angle(kly_v3(0, 1, 0), 0.4f), kly_v3(-1, 1, 1));
    KlyCookInstance ci = { 0, mirror, 1 };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &ci, .instance_count = 1,
                                                  .materials = &red, .material_count = 1, .instancing_threshold = 1 }, &b));
    KLY_EXPECT(b.groups[0].pipeline_key & KLY_RENDER_GROUP_FLIP_WINDING);
    KlyRenderZone *zr = kly_renderer_zone_create(r, &b, &red, 1), *zg = kly_renderer_zone_create(r, &b, &green, 1);
    KlyViewZone vz[NZ];
    for (int i = 0; i < NZ; i++) /* a 10 x 10 wall of boxes */
        vz[i] = (KlyViewZone){ zr, kly_v3(-4.5f + (float)(i % 10), -4.5f + (float)(i / 10), -12) };
    KlyBuffer px[2] = { host_buffer(rhi, W * H * 4), host_buffer(rhi, W * H * 4) };
    KlyBuffer counts = host_buffer(rhi, NZ * 4);
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    KlyRenderView v = basic_view(W, H, vz, NZ);
    KlyViewOutputs vo = kly_render_add_view(g, r, &v, "wall");
    readback_tex(g, vo.color, px[0]);
    readback_buf(g, vo.counts, counts, NZ * 4);
    /* cross-fade: red at 30% and green as the complement, same place */
    KlyViewZone pair[2] = { { zr, kly_v3(0, 0, -2), 0.3f, false }, { zg, kly_v3(0, 0, -2), 0.7f, true } };
    KlyRenderView fv = basic_view(W, H, pair, 2);
    readback_tex(g, kly_render_add_view(g, r, &fv, "fade").color, px[1]);
    run_graph(rhi, g);
    const Rgba8 *wall = kly_rhi_buffer_map(rhi, px[0]), *fade = kly_rhi_buffer_map(rhi, px[1]);
    shot("wall", wall, W, H);
    shot("crossfade", fade, W, H);
    const uint32_t *n = kly_rhi_buffer_map(rhi, counts);
    uint32_t zones_drawn = 0;
    for (int i = 0; i < NZ; i++) zones_drawn += n[i] > 0;
    KLY_EXPECT_EQ_INT(zones_drawn, NZ);
    /* front faces of the mirrored boxes face the camera: lots of red */
    uint32_t red_px = 0;
    for (int i = 0; i < W * H; i++) red_px += wall[i].r > 100;
    KLY_EXPECT(red_px > W * H / 4);
    /* every covered pixel is red or green, never the clear colour or a mix */
    uint32_t rp = 0, gp = 0, other = 0;
    for (int y = H / 2 - 8; y < H / 2 + 8; y++)
        for (int x = W / 2 - 8; x < W / 2 + 8; x++) {
            Rgba8 p = fade[y * W + x];
            if (p.r > 200 && p.g < 30) rp++;
            else if (p.g > 200 && p.r < 30) gp++;
            else other++;
        }
    KLY_EXPECT_EQ_INT(other, 0);
    KLY_EXPECT(rp > 256 * 15 / 100 && rp < 256 * 45 / 100);
    KLY_EXPECT(gp > rp);
    /* without temporal AA the pattern holds still: the next frame at the
     * same fade is the same bytes */
    {
        Rgba8 *first = KLY_NEW_ARRAY(Rgba8, W * H);
        memcpy(first, fade, (size_t)W * H * 4);
        KlyRenderGraph *g2 = kly_rg_create(rhi);
        kly_rhi_frame_begin(rhi);
        readback_tex(g2, kly_render_add_view(g2, r, &fv, "fade").color, px[1]);
        run_graph(rhi, g2);
        KLY_EXPECT(memcmp(first, kly_rhi_buffer_map(rhi, px[1]), (size_t)W * H * 4) == 0);
        kly_rg_destroy(g2);
        kly_free(first);
    }
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px[0]);
    kly_rhi_buffer_destroy(rhi, px[1]);
    kly_rhi_buffer_destroy(rhi, counts);
    kly_renderer_zone_destroy(r, zr);
    kly_renderer_zone_destroy(r, zg);
    kly_zone_batch_free(&b);
    mesh_free(&box);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* ---- Cooked assets -> GPU (render_assets.h) ------------------------------------------ */

/* A glTF cube with a base-colour PNG: cooked, mapped, turned into a batch
 * and uploaded; the image becomes a GPU texture (all mips) while a zone
 * uses it and goes when the last one does. */
KLY_TEST(render_assets_cooked_model_with_texture) {
    char proj[512], dir[600];
    snprintf(proj, sizeof proj, "%s/render_assets", kly_test_tmpdir());
    kly_fs_remove_tree(proj);
    snprintf(dir, sizeof dir, "%s/assets", proj);
    kly_fs_mkdirs(dir);
    /* 16x16 image: left half yellow, right half blue */
    uint8_t px[16 * 16 * 4];
    for (int i = 0; i < 16 * 16; i++) {
        bool left = (i % 16) < 8;
        px[i * 4 + 0] = left ? 255 : 0, px[i * 4 + 1] = left ? 255 : 0, px[i * 4 + 2] = left ? 0 : 255, px[i * 4 + 3] = 255;
    }
    FxBytes png = { 0 };
    stbi_write_png_to_func(fx_write_cb, &png, 16, 16, 4, px, 16 * 4);
    char path[700];
    snprintf(path, sizeof path, "%s/tex.png", dir);
    kly_fs_write(path, png.data, png.len);
    kly_vec_free(&png);
    GPrim prim = { fx_cube_pos, fx_cube_nrm, fx_cube_uv, 24, fx_cube_idx, 36, 0, NULL };
    GMesh mesh = { "Cube", &prim, 1, NULL };
    GMat mat = { "Painted", { 1, 1, 1, 1 }, 0.0f, 0.9f, "tex.png", NULL, 0 };
    GNode node = { "Root", 0, { 0 }, 0, { 0, 0, 0 }, NULL };
    GModel m = { &mesh, 1, &mat, 1, &node, 1 };
    KLY_REQUIRE(fx_write_gltf(dir, "cube", &m));
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = proj });
    KLY_REQUIRE(db != NULL);
    kly_assets_cook(db);
    kly_assets_wait(db);
    uint64_t model = kly_assets_find(db, "cube.gltf");
    KLY_REQUIRE(model != 0);
    KlySceneAssets *lib = kly_scene_assets_create(db);
    KLY_EXPECT(kly_scene_assets_has_model(lib, model));
    KlyAabb bounds;
    KLY_EXPECT(kly_scene_assets_mesh_bounds(lib, model, 0, &bounds) && bounds.max.x > bounds.min.x);
    KlySceneInstance inst[2] = { { model, 0, at(0, 0, -3), 1 }, { model, 0, at(5, 0, -3), 2 } };
    KlySceneBatch *batch = kly_scene_cook(lib, inst, 2);
    KLY_REQUIRE(batch != NULL);
    KLY_EXPECT_EQ_INT(kly_scene_batch_texture_count(batch), 1);
    KlySceneInstance unknown = { 12345, 0, at(0, 0, 0), 0 };
    KLY_EXPECT(kly_scene_cook(lib, &unknown, 1) == NULL);
    KlyRhi *rhi = gpu();
    if (rhi) {
        enum { W = 64, H = 64 };
        KlyRenderer *r = kly_renderer_create(rhi, NULL);
        KlyRenderZone *z1 = kly_scene_upload(lib, r, batch), *z2 = kly_scene_upload(lib, r, batch);
        KLY_EXPECT(z1 && z2);
        KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 1); /* shared by both zones */
        KlyViewZone vz = { z1, kly_v3(0, 0, 0) };
        KlyRenderView v = basic_view(W, H, &vz, 1);
        KlyBuffer out = host_buffer(rhi, W * H * 4);
        KlyRenderGraph *g = kly_rg_create(rhi);
        kly_rhi_frame_begin(rhi);
        readback_tex(g, kly_render_add_view(g, r, &v, "main").color, out);
        run_graph(rhi, g);
        const Rgba8 *img = kly_rhi_buffer_map(rhi, out);
        shot("cooked_texture", img, W, H);
        uint32_t yellow = 0, blue = 0;
        for (int i = 0; i < W * H; i++) {
            yellow += img[i].r > 150 && img[i].g > 150 && img[i].b < 60;
            blue += img[i].b > 150 && img[i].r < 60;
        }
        KLY_EXPECT(yellow > 50 && blue > 50);
        kly_renderer_zone_destroy(r, z1);
        KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 1);
        kly_renderer_zone_destroy(r, z2);
        KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 0);
        kly_rg_destroy(g);
        kly_rhi_buffer_destroy(rhi, out);
        kly_renderer_destroy(r);
        gpu_done(rhi);
    }
    kly_scene_batch_free(batch);
    kly_scene_assets_destroy(lib);
    kly_assets_close(db);
}

/* Cooks read shader-graph materials (.kmat files and their graphs'
 * fallbacks and pipeline flags) from the library's immutable snapshot,
 * like models and images: cooks on another thread while the main thread
 * swaps a graph's flags and adds material overrides (growing the live
 * tables) each see one consistent state, and a cook started after an
 * override sees it. */
typedef struct KmatCooker {
    KlySceneAssets *lib;
    KlySceneInstance inst;
    uint32_t rounds, bad, cooked;
} KmatCooker;

static void kmat_cooker(void *arg) {
    KmatCooker *c = arg;
    for (uint32_t i = 0; i < c->rounds; ++i) {
        KlySceneBatch *b = kly_scene_cook(c->lib, &c->inst, 1);
        if (!b) {
            c->bad++;
            continue;
        }
        const KlyZoneBatch *g = kly_scene_batch_geometry(b);
        for (uint32_t k = 0; k < g->group_count; ++k) {
            uint32_t key = g->groups[k].pipeline_key & KLY_RENDER_MATERIAL_PIPELINE_MASK;
            if (key != KLY_RENDER_MATERIAL_ALPHA_BLEND && key != KLY_RENDER_MATERIAL_DOUBLE_SIDED) c->bad++;
        }
        c->cooked++;
        kly_scene_batch_free(b);
    }
}

static void kmat_shader(KlySceneAssets *lib, uint64_t graph, uint32_t flags) {
    KlyMaterialShaderData d = { .flags = flags, .fallback_color = { 1, 0, 0, 1 }, .fallback_roughness = 0.5f };
    kly_scene_assets_set_shader(lib, graph, &d);
}

static void kmat_file(KlySceneAssets *lib, uint64_t kmat, uint64_t graph) {
    KlyMaterialFile f;
    kly_material_file_init(&f);
    f.shader = graph;
    kly_scene_assets_set_material(lib, kmat, &f);
    kly_material_file_free(&f);
}

KLY_TEST(render_assets_cooks_read_materials_from_a_snapshot) {
    char proj[512], dir[600];
    snprintf(proj, sizeof proj, "%s/render_kmat_snapshot", kly_test_tmpdir());
    kly_fs_remove_tree(proj);
    snprintf(dir, sizeof dir, "%s/assets", proj);
    kly_fs_mkdirs(dir);
    GPrim prim = { fx_cube_pos, fx_cube_nrm, fx_cube_uv, 24, fx_cube_idx, 36, 0, NULL };
    GMesh mesh = { "Cube", &prim, 1, NULL };
    GMat mat = { "Plain", { 1, 1, 1, 1 }, 0.0f, 0.9f, NULL, NULL, 0 };
    GNode node = { "Root", 0, { 0 }, 0, { 0, 0, 0 }, NULL };
    GModel m = { &mesh, 1, &mat, 1, &node, 1 };
    KLY_REQUIRE(fx_write_gltf(dir, "cube", &m));
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = proj });
    KLY_REQUIRE(db != NULL);
    kly_assets_cook(db);
    kly_assets_wait(db);
    uint64_t model = kly_assets_find(db, "cube.gltf");
    KLY_REQUIRE(model != 0);
    KlySceneAssets *lib = kly_scene_assets_create(db);
    const uint64_t graph = 0x6a7a0001ull, kmat = 0x6a7a1001ull;
    kmat_shader(lib, graph, KLY_RENDER_MATERIAL_ALPHA_BLEND);
    kmat_file(lib, kmat, graph);
    KmatCooker c = { lib, { model, 0, at(0, 0, -3), 1, kmat }, 300, 0, 0 };
    /* an override is seen by the next cook */
    KlySceneBatch *b = kly_scene_cook(lib, &c.inst, 1);
    KLY_REQUIRE(b != NULL);
    KLY_REQUIRE(kly_scene_batch_geometry(b)->group_count == 1);
    KLY_EXPECT_EQ_INT(kly_scene_batch_geometry(b)->groups[0].pipeline_key & KLY_RENDER_MATERIAL_PIPELINE_MASK,
                      KLY_RENDER_MATERIAL_ALPHA_BLEND);
    kly_scene_batch_free(b);
    KlyThread t;
    KLY_REQUIRE(kly_thread_start(&t, "kmat cooks", kmat_cooker, &c, KLY_THREAD_PRIORITY_NORMAL));
    for (uint32_t i = 0; i < 300; ++i) {
        kmat_shader(lib, graph, i & 1 ? KLY_RENDER_MATERIAL_DOUBLE_SIDED : KLY_RENDER_MATERIAL_ALPHA_BLEND);
        kmat_file(lib, kmat + 1 + i, graph); /* the live tables grow under the cooks */
        if (i % 50 == 0) kly_scene_assets_refresh(lib);
    }
    kly_thread_join(&t);
    KLY_EXPECT_EQ_INT(c.bad, 0);
    KLY_EXPECT_EQ_INT(c.cooked, 300);
    kmat_shader(lib, graph, KLY_RENDER_MATERIAL_DOUBLE_SIDED);
    b = kly_scene_cook(lib, &c.inst, 1);
    KLY_REQUIRE(b != NULL);
    KLY_EXPECT_EQ_INT(kly_scene_batch_geometry(b)->groups[0].pipeline_key & KLY_RENDER_MATERIAL_PIPELINE_MASK,
                      KLY_RENDER_MATERIAL_DOUBLE_SIDED);
    kly_scene_batch_free(b);
    kly_scene_assets_destroy(lib);
    kly_assets_close(db);
}

/* Per-instance visibility in a batched zone (timeline activation tracks on
 * static meshes): a hidden instance is culled on the CPU mirror and draws
 * nothing on the GPU, in the default and the full path; showing it again
 * brings it back. A single-use mesh cooked with own_instance is instanced
 * (an instance with the entity's GUID) instead of merged. */
static uint32_t lit_in(const Rgba8 *px, uint32_t w, uint32_t x0, uint32_t x1, uint32_t h) {
    uint32_t n = 0;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = x0; x < x1; x++) n += lum(px[y * w + x]) > 30.0f;
    return n;
}

KLY_TEST(render_hidden_instances_are_not_drawn) {
    TestMesh box = make_box(kly_v3(1, 1, 1), 0), other = make_box(kly_v3(0.5f, 0.5f, 0.5f), 0);
    KlyCookMesh cm[2] = { { 1, mesh_view(&box) }, { 2, mesh_view(&other) } };
    /* box twice (instanced), other once: merged unless it asks for its own instance */
    KlyCookInstance ci[3] = { { 0, at(-2.5f, 0, -8), 11 }, { 0, at(2.5f, 0, -8), 12 }, { 1, at(0, 2.5f, -8), 13 } };
    KlyMaterialDesc white = { .base_color = { 1, 1, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KlyZoneCookDesc cd = { .meshes = cm, .mesh_count = 2, .instances = ci, .instance_count = 3, .materials = &white,
                           .material_count = 1 };
    KlyZoneBatch merged, own;
    KLY_REQUIRE(kly_zone_cook(&cd, &merged));
    KLY_EXPECT_EQ_INT(merged.merged_mesh_count, 1);
    ci[2].own_instance = true;
    KLY_REQUIRE(kly_zone_cook(&cd, &own));
    KLY_EXPECT_EQ_INT(own.merged_mesh_count, 0);
    KLY_EXPECT_EQ_INT(own.instanced_mesh_count, 2);
    uint32_t with13 = 0, with11 = 0;
    for (uint32_t i = 0; i < own.instance_count; i++) {
        with13 += own.instance_guids[own.instances[i].entity] == 13;
        with11 += own.instance_guids[own.instances[i].entity] == 11;
    }
    KLY_EXPECT_EQ_INT(with13, 1);
    KLY_EXPECT_EQ_INT(with11, 1);
    /* CPU mirror of the cull pass: a hidden instance's items are dropped */
    KlyCullView cv = { .view_proj = kly_mat4_mul(kly_mat4_perspective(60 * KLY_DEG2RAD, 1, 0.1f, 200),
                                                 kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, 0, -1), kly_v3(0, 1, 0))),
                       .flags = KLY_CULL_FRUSTUM };
    uint32_t vis_before = 0, vis_after = 0;
    for (uint32_t i = 0; i < own.item_count; i++) vis_before += kly_cull_item_cpu(&own, &cv, NULL, i, NULL);
    KlyGpuInstance *mut = (KlyGpuInstance *)own.instances;
    for (uint32_t i = 0; i < own.instance_count; i++)
        if (own.instance_guids[own.instances[i].entity] == 13) mut[i].flags |= KLY_GPU_INSTANCE_HIDDEN;
    for (uint32_t i = 0; i < own.item_count; i++) vis_after += kly_cull_item_cpu(&own, &cv, NULL, i, NULL);
    KLY_EXPECT(vis_before > vis_after && vis_after > 0);
    for (uint32_t i = 0; i < own.instance_count; i++) mut[i].flags = 0;

    KlyRhi *rhi = gpu();
    if (rhi) {
        enum { W = 96, H = 96 };
        KlyRenderer *r = kly_renderer_create(rhi, NULL);
        KlyRenderZone *z = kly_renderer_zone_create(r, &own, &white, 1);
        KLY_REQUIRE(z != NULL);
        uint32_t idx[4];
        KLY_EXPECT_EQ_INT(kly_renderer_zone_instances_of(z, 11, idx, 4), 1);
        uint32_t left = idx[0];
        KLY_EXPECT_EQ_INT(kly_renderer_zone_instances_of(z, 99, idx, 4), 0);
        KlyViewZone vz = { z, kly_v3(0, 0, 0) };
        KlyBuffer out = host_buffer(rhi, W * H * 4);
        KlyRenderGraph *g = kly_rg_create(rhi);
        for (int path = 0; path < 2; path++) {
            KlyRenderView v = basic_view(W, H, &vz, 1);
            if (path) v.path = KLY_RENDER_PATH_FULL, v.flags = KLY_VIEW_NO_SKY;
            uint32_t lit[3][2];
            for (int step = 0; step < 3; step++) {
                /* shown, hidden, shown again */
                KLY_EXPECT(kly_renderer_zone_set_instance_hidden(z, left, step == 1));
                KLY_EXPECT(kly_renderer_zone_instance_hidden(z, left) == (step == 1));
                kly_rhi_frame_begin(rhi);
                kly_rg_reset(g);
                readback_tex(g, kly_render_add_view(g, r, &v, "main").color, out);
                run_graph(rhi, g);
                const Rgba8 *img = kly_rhi_buffer_map(rhi, out);
                if (step == 1) shot(path ? "hidden_instance_full" : "hidden_instance", img, W, H);
                lit[step][0] = lit_in(img, W, 0, W / 3, H);
                lit[step][1] = lit_in(img, W, 2 * W / 3, W, H);
            }
            KLY_EXPECT(lit[0][0] > 50 && lit[0][1] > 50);
            KLY_EXPECT_EQ_INT(lit[1][0], 0);            /* the left box is gone */
            KLY_EXPECT_EQ_INT(lit[1][1], lit[0][1]);    /* the right one is untouched */
            KLY_EXPECT_EQ_INT(lit[2][0], lit[0][0]);    /* and the left one is back */
        }
        kly_rg_destroy(g);
        kly_rhi_buffer_destroy(rhi, out);
        kly_renderer_zone_destroy(r, z);
        kly_renderer_destroy(r);
        gpu_done(rhi);
    }
    kly_zone_batch_free(&merged);
    kly_zone_batch_free(&own);
    mesh_free(&box);
    mesh_free(&other);
}

/* The selection outline: an edge in the outline colour around the selected
 * zone's silhouette (dimmer where hidden), a faint tint inside. */
KLY_TEST(render_outline_marks_the_selection) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 96 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    TestMesh box = make_box(kly_v3(1, 1, 1), 0);
    KlyCookMesh cm = { 1, mesh_view(&box) };
    KlyCookInstance ci = { 0, at(0, 0, -6), 1 };
    KlyMaterialDesc grey = { .base_color = { 0.5f, 0.5f, 0.5f, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &ci, .instance_count = 1,
                                                  .materials = &grey, .material_count = 1 }, &b));
    KlyRenderZone *z = kly_renderer_zone_create(r, &b, &grey, 1);
    KlyViewZone vz = { z, kly_v3(0, 0, 0) };
    KlyRenderView v = basic_view(W, H, &vz, 1);
    v.path = KLY_RENDER_PATH_FULL; /* as the editor draws it */
    v.flags = KLY_VIEW_NO_SKY;
    KlyBuffer px = host_buffer(rhi, W * H * 4);
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyViewHistory *hist = kly_view_history_create(r); /* jittered and two-phase culled, as in the editor */
    v.history = hist;
    v.cull_flags |= KLY_CULL_HIZ;
    v.sun_color = kly_v3(1.9f, 1.8f, 1.65f);
    v.proj = kly_mat4_perspective(60 * KLY_DEG2RAD, (float)W / H, 0.1f, 4000.0f);
    for (int f = 0; f < 3; f++) { /* two-phase culling from the second frame on */
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
        kly_render_add_outline(g, r, &v, vo.color, vo.depth, kly_v4(1, 0.5f, 0, 1));
        readback_tex(g, vo.color, px);
        run_graph(rhi, g);
    }
    kly_view_history_destroy(r, hist);
    const Rgba8 *img = kly_rhi_buffer_map(rhi, px);
    shot("outline", img, W, H);
    uint32_t edge = 0;
    for (int i = 0; i < W * H; i++) edge += img[i].r > 240 && img[i].g > 100 && img[i].g < 160 && img[i].b < 30;
    KLY_EXPECT(edge > 40);
    Rgba8 centre = img[(H / 2) * W + W / 2];
    KLY_EXPECT(centre.r > centre.b + 10); /* tinted towards the outline colour */
    KLY_EXPECT(img[0].r == 0 && img[0].g == 0);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px);
    kly_renderer_zone_destroy(r, z);
    kly_zone_batch_free(&b);
    mesh_free(&box);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* Zones of different sizes culled together: each keeps its own command
 * and count ranges. */
KLY_TEST(render_mixed_zones_cull_independently) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 96, N = 600 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    TestMesh box = make_box(kly_v3(0.5f, 0.5f, 0.5f), 0);
    KlyCookMesh cm = { 1, mesh_view(&box) };
    KlyMaterialDesc red = { .base_color = { 1, 0, 0, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KlyMaterialDesc green = { .base_color = { 0, 1, 0, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KlyCookInstance one = { 0, at(0, 0, -4), 1 };
    KlyCookInstance *many = KLY_NEW_ARRAY(KlyCookInstance, N);
    for (int i = 0; i < N; i++)
        many[i] = (KlyCookInstance){ 0, kly_mat4_trs(kly_v3(-30.0f + (float)(i % 30) * 2.0f, -4, -10.0f - (float)(i / 30) * 2.0f),
                                                    kly_quat_identity(), kly_v3(1, 0.2f, 1)), (uint64_t)i + 2 };
    KlyZoneBatch a, b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &one, .instance_count = 1,
                                                  .materials = &red, .material_count = 1 }, &a));
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = many, .instance_count = N,
                                                  .materials = &green, .material_count = 1 }, &b));
    KlyRenderZone *za = kly_renderer_zone_create(r, &a, &red, 1), *zb = kly_renderer_zone_create(r, &b, &green, 1);
    KlyViewZone vz[2] = { { za, kly_v3(0, 0, 0) }, { zb, kly_v3(0, 0, 0) } };
    KlyBuffer px[2] = { host_buffer(rhi, W * H * 4), host_buffer(rhi, W * H * 4) };
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    for (int i = 0; i < 2; i++) {
        KlyRenderView v = basic_view(W, H, vz, 2);
        v.path = KLY_RENDER_PATH_FULL; /* with shadow cascades culling the same zones */
        v.sun_color = kly_v3(1, 1, 1);
        v.sun_direction = kly_v3_norm(kly_v3(0.3f, 1, 0.2f));
        if (!i) v.cull_flags = 0;
        readback_tex(g, kly_render_add_view(g, r, &v, i ? "culled" : "all").color, px[i]);
    }
    run_graph(rhi, g);
    const Rgba8 *all = kly_rhi_buffer_map(rhi, px[0]), *culled = kly_rhi_buffer_map(rhi, px[1]);
    shot("mixed_all", all, W, H);
    shot("mixed_culled", culled, W, H);
    uint32_t diff = 0;
    for (int i = 0; i < W * H; i++) diff += memcmp(&all[i], &culled[i], 3) != 0;
    KLY_EXPECT_EQ_INT(diff, 0);
    KLY_EXPECT(culled[(H / 2) * W + W / 2].r > culled[(H / 2) * W + W / 2].g + 50);
    kly_rg_destroy(g);
    for (int i = 0; i < 2; i++) kly_rhi_buffer_destroy(rhi, px[i]);
    kly_renderer_zone_destroy(r, za);
    kly_renderer_zone_destroy(r, zb);
    kly_zone_batch_free(&a);
    kly_zone_batch_free(&b);
    kly_free(many);
    mesh_free(&box);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}
