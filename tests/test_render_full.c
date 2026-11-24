/* Render tests for the FULL path and the renderer's newer pieces: PBR with
 * shadows and clustered lights over several frames (TAA, bloom, sync
 * validation), settings and pipeline rebuilds, textures (residency, BCn
 * decode), mirrored instances, two-phase occlusion culling, views with
 * many zones, cross-fade dithering and stable cascades.
 *
 * Set KLY_TEST_SHOTS=<dir> to write the rendered images there (PPM). */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/render_view.h"
#include "kly/settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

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
