/* Render tests for the lighting and post effects of the FULL path:
 * point/spot shadows and clustered light lists (pixel checks of lit and
 * shadowed floor), ambient occlusion, volumetric fog, depth of field,
 * motion blur and auto exposure (each switched through the settings
 * registry with a measurable effect), reduced portal quality (no AO, fog,
 * blur or cascades of its own, the main view's shadows reused) and the
 * terrain in the lighting pipeline (shadowed by a caster, casting into the
 * cascades). Every GPU test ends with zero validation errors (sync
 * validation included) and skips without a Vulkan device.
 *
 * Set KLY_TEST_SHOTS=<dir> to write the rendered images there (PPM). */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/settings.h"
#include "kly/thread.h"
#include "kly/terrain.h"
#include "kly/terrain_render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- GPU helpers ----------------------------------------------------------------------- */

static KlyRhi *gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_render_effects", .validation = KLY_RHI_VALIDATION_ON });
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "effect GPU tests on a Vulkan device" : "no Vulkan device, GPU tests skipped");
        noted = true;
    }
    return rhi;
}

/* Readback buffers kept for the whole test (a buffer per frame would put
 * new resources on memory the GPU just wrote). */
static KlyBuffer g_host[3];
static uint64_t g_host_size[3];

static KlyBuffer cached_host(KlyRhi *rhi, int slot, uint64_t size) {
    if (g_host[slot].id && g_host_size[slot] >= size) return g_host[slot];
    if (g_host[slot].id) kly_rhi_buffer_destroy(rhi, g_host[slot]);
    g_host[slot] = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = size, .memory = KLY_MEMORY_READBACK, .name = "host" });
    g_host_size[slot] = size;
    return g_host[slot];
}

static void gpu_done(KlyRhi *rhi) {
    for (int i = 0; i < 3; i++) {
        if (g_host[i].id) kly_rhi_buffer_destroy(rhi, g_host[i]);
        g_host[i] = (KlyBuffer){ 0 };
        g_host_size[i] = 0;
    }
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
    CopyBuf d = { b, kly_rg_import_buffer(g, "readback buf", dst, size, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ), size };
    KlyRgPass p = kly_rg_add_pass(g, "readback buf", KLY_QUEUE_GRAPHICS, exec_copy_buf, &d, sizeof d);
    kly_rg_use_buffer(g, p, b, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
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

/* Average luminance of a square of pixels around (x, y). */
static float lum_at(const Rgba8 *px, uint32_t w, uint32_t h, int x, int y, int r) {
    float s = 0;
    int n = 0;
    for (int j = y - r; j <= y + r; j++)
        for (int i = x - r; i <= x + r; i++) {
            if (i < 0 || j < 0 || i >= (int)w || j >= (int)h) continue;
            s += lum(px[j * (int)w + i]);
            n++;
        }
    return n ? s / (float)n : 0;
}

/* Sum of absolute horizontal and vertical luminance steps in a rectangle:
 * high for sharp detail, lower once blurred. */
static float detail(const Rgba8 *px, uint32_t w, int x0, int y0, int x1, int y1) {
    float s = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            s += fabsf(lum(px[y * (int)w + x + 1]) - lum(px[y * (int)w + x])) + fabsf(lum(px[(y + 1) * (int)w + x]) - lum(px[y * (int)w + x]));
    return s;
}

static float mean_lum(const Rgba8 *px, uint32_t n) {
    double s = 0;
    for (uint32_t i = 0; i < n; i++) s += lum(px[i]);
    return (float)(s / n);
}

/* ---- Scenes of boxes ----------------------------------------------------------------- */

typedef struct TestMesh {
    KlyVec3 pos[24], nrm[24];
    KlyVec2 uv[24];
    KlyVec4 tan[24];
    uint32_t idx[36];
    KlySubmesh sub;
} TestMesh;

/* Box centred on the origin; UVs repeat `tiles` times across each face. */
static void make_box(TestMesh *m, KlyVec3 half, uint32_t mat, float tiles) {
    static const float faces[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (int f = 0; f < 6; f++) {
        KlyVec3 n = kly_v3(faces[f][0], faces[f][1], faces[f][2]);
        KlyVec3 u = fabsf(n.y) > 0.5f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
        KlyVec3 v = kly_v3_cross(n, u);
        for (int k = 0; k < 4; k++) {
            float su = (k == 1 || k == 2) ? 1.0f : -1.0f, sv = (k >= 2) ? 1.0f : -1.0f;
            KlyVec3 p = kly_v3_add(n, kly_v3_add(kly_v3_scale(u, su), kly_v3_scale(v, sv)));
            m->pos[f * 4 + k] = kly_v3_mul(p, half);
            m->nrm[f * 4 + k] = n;
            m->uv[f * 4 + k] = kly_v2((su * 0.5f + 0.5f) * tiles, (sv * 0.5f + 0.5f) * tiles);
            m->tan[f * 4 + k] = kly_v4(u.x, u.y, u.z, 1.0f);
        }
        uint32_t b = (uint32_t)f * 4;
        uint32_t tri[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
        memcpy(&m->idx[f * 6], tri, sizeof tri);
    }
    m->sub = (KlySubmesh){ 0, 36, mat };
}

typedef struct BoxDesc {
    KlyVec3 center, half;
    uint32_t material;
    float uv_tiles; /* 0 = 1 */
} BoxDesc;

typedef struct Scene {
    TestMesh meshes[16];
    KlyCookMesh cook[16];
    KlyCookInstance inst[16];
    KlyZoneBatch batch;
    KlyRenderZone *zone;
} Scene;

static Scene *scene_create(KlyRenderer *r, const BoxDesc *boxes, uint32_t n, const KlyMaterialDesc *mats, uint32_t nm) {
    Scene *s = KLY_NEW(Scene);
    for (uint32_t i = 0; i < n; i++) {
        make_box(&s->meshes[i], boxes[i].half, boxes[i].material, boxes[i].uv_tiles > 0 ? boxes[i].uv_tiles : 1);
        TestMesh *m = &s->meshes[i];
        s->cook[i] = (KlyCookMesh){ 100 + i, { .positions = m->pos, .normals = m->nrm, .uvs = m->uv, .tangents = m->tan,
                                               .vertex_count = 24, .indices = m->idx, .index_count = 36, .submeshes = &m->sub,
                                               .submesh_count = 1 } };
        s->inst[i] = (KlyCookInstance){ i, kly_mat4_translate(boxes[i].center), 1000 + i };
    }
    KLY_CHECK(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = s->cook, .mesh_count = n, .instances = s->inst, .instance_count = n,
                                                .materials = mats, .material_count = nm }, &s->batch));
    s->zone = kly_renderer_zone_create(r, &s->batch, mats, nm);
    return s;
}

static void scene_destroy(KlyRenderer *r, Scene *s) {
    kly_renderer_zone_destroy(r, s->zone);
    kly_zone_batch_free(&s->batch);
    kly_free(s);
}

static KlyMaterialDesc mat(float r, float g, float b, float rough) {
    return (KlyMaterialDesc){ .base_color = { r, g, b, 1 }, .roughness = rough, .base_color_texture = KLY_BINDLESS_NONE };
}

/* A camera at `eye` looking at `target` (camera-relative view, zone offset -eye). */
typedef struct Cam {
    KlyVec3 eye;
    KlyMat4 view, proj;
    uint32_t w, h;
} Cam;

static Cam cam_make(KlyVec3 eye, KlyVec3 target, uint32_t w, uint32_t h, float fov_deg) {
    Cam c = { eye, kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(target, eye), kly_v3(0, 1, 0)),
              kly_mat4_perspective(fov_deg * KLY_DEG2RAD, (float)w / (float)h, 0.1f, 300.0f), w, h };
    return c;
}

/* Pixel of a world point (the rasteriser's mapping: ndc = uv * 2 - 1). */
static void cam_pixel(const Cam *c, KlyVec3 p, int *x, int *y) {
    KlyVec4 q = kly_mat4_mul_v4(kly_mat4_mul(c->proj, c->view), kly_v4(p.x - c->eye.x, p.y - c->eye.y, p.z - c->eye.z, 1));
    *x = (int)floorf((q.x / q.w * 0.5f + 0.5f) * (float)c->w);
    *y = (int)floorf((q.y / q.w * 0.5f + 0.5f) * (float)c->h);
}

static KlyRenderView cam_view(const Cam *c, KlyViewZone *vz, Scene *s) {
    *vz = (KlyViewZone){ s->zone, kly_v3_scale(c->eye, -1.0f) };
    return (KlyRenderView){
        .view = c->view, .proj = c->proj, .width = c->w, .height = c->h,
        .clear_color = { 0.45f, 0.6f, 0.8f, 1 },
        .sun_direction = kly_v3_norm(kly_v3(-0.4f, 1.0f, -0.6f)),
        .sun_color = { 1.6f, 1.55f, 1.45f },
        .ambient = { 0.25f, 0.3f, 0.38f },
        .zones = vz, .zone_count = 1,
        .cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE,
        .path = KLY_RENDER_PATH_FULL,
        .camera_position = { c->eye.x, c->eye.y, c->eye.z },
    };
}

/* One frame of one view into `out` (w * h pixels). Returns GPU ms. */
static double render(KlyRhi *rhi, KlyRenderer *r, KlyRenderGraph *g, const KlyRenderView *v, Rgba8 *out) {
    KlyBuffer px = cached_host(rhi, 0, (uint64_t)v->width * v->height * 4);
    kly_rhi_frame_begin(rhi);
    kly_rg_reset(g);
    KlyViewOutputs vo = kly_render_add_view(g, r, v, "main");
    readback_tex(g, vo.color, px);
    run_graph(rhi, g);
    memcpy(out, kly_rhi_buffer_map(rhi, px), (size_t)v->width * v->height * 4);
    KlyGpuScope sc[128];
    uint32_t ns = kly_rhi_gpu_scopes(rhi, sc, 128);
    double ms = 0;
    for (uint32_t i = 0; i < ns; i++)
        if (sc[i].depth == 0) ms += sc[i].ms;
    return ms;
}

/* The engine's settings table with every effect off, the renderer synced to it. */
static KlySettings *settings_plain(void) {
    KlySettings *s = kly_settings_create();
    kly_settings_register_engine_defaults(s);
    kly_setting_set_enum(s, "render.aa.mode", "off");
    kly_setting_set_bool(s, "render.post.bloom", false);
    kly_setting_set_float(s, "render.aa.sharpening", 0);
    kly_setting_set_enum(s, "render.ao", "off");
    kly_setting_set_enum(s, "render.volumetric_fog", "off");
    kly_setting_set_bool(s, "render.post.depth_of_field", false);
    kly_setting_set_bool(s, "render.post.motion_blur", false);
    return s;
}

static void apply(KlyRenderer *r, KlySettings *s) {
    kly_settings_apply_pending(s, KLY_APPLY_NEXT_FRAME);
    kly_settings_apply_pending(s, KLY_APPLY_RESTART);
    KlyRenderSettings rs;
    kly_render_settings_from(s, &rs);
    kly_renderer_set_settings(r, &rs);
}

/* ---- Point and spot shadows, cluster light lists ---------------------------------------------- */

KLY_TEST(render_effects_local_light_shadows_and_clusters) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 192, H = 128 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    KlyMaterialDesc mats[1] = { mat(0.7f, 0.7f, 0.7f, 0.9f) };
    BoxDesc boxes[3] = {
        { { 0, -0.5f, 0 }, { 30, 0.5f, 30 }, 0, 0 },  /* floor, top at y = 0 */
        { { 0, 1, 0 }, { 1, 1, 1 }, 0, 0 },           /* a box the point light shades the floor behind */
        { { 5, 3, -7 }, { 0.5f, 0.5f, 0.5f }, 0, 0 }, /* a floating cube under the spot light */
    };
    Scene *sc = scene_create(r, boxes, 3, mats, 1);
    Cam cam = cam_make(kly_v3(0, 18, 9), kly_v3(0, 0, -2), W, H, 70);
    KlyViewZone vz;
    KlyRenderView v = cam_view(&cam, &vz, sc);
    v.sun_color = kly_v3(0, 0, 0);
    v.ambient = kly_v3(0.02f, 0.02f, 0.02f);
    v.ground_ambient = kly_v3(0.02f, 0.02f, 0.02f);
    /* the lights' ranges don't overlap on the floor: each region is lit by one */
    KlyVec3 point = kly_v3(-4, 1.5f, 0), spot = kly_v3(5, 6, -7);
    KlyRenderLight lights[2] = {
        { .type = KLY_LIGHT_POINT, .position = kly_v3_sub(point, cam.eye), .color = { 1, 0.9f, 0.8f }, .intensity = 40,
          .range = 9, .shadows = true },
        { .type = KLY_LIGHT_SPOT, .position = kly_v3_sub(spot, cam.eye), .direction = { 0, -1, 0 }, .color = { 0.8f, 0.9f, 1 },
          .intensity = 80, .range = 12, .inner_angle = 0.25f, .outer_angle = 0.35f, .shadows = true },
    };
    v.lights = lights;
    v.light_count = 2;
    KlyRenderGraph *g = kly_rg_create(rhi);
    Rgba8 *img = kly_alloc(W * H * 4), *noshadow = kly_alloc(W * H * 4);
    render(rhi, r, g, &v, img);
    shot("effects_local_shadows", img, W, H);
    /* point light: the floor behind the box (seen from the light) is dark,
     * a floor point at the same distance in the open is lit */
    int sx, sy, ox, oy;
    cam_pixel(&cam, kly_v3(2.5f, 0, 0), &sx, &sy);
    cam_pixel(&cam, kly_v3(-4, 0, 6.66f), &ox, &oy);
    float shadowed = lum_at(img, W, H, sx, sy, 1), open = lum_at(img, W, H, ox, oy, 1);
    fprintf(stderr, "    point light: shadowed %.1f, open %.1f\n", shadowed, open);
    KLY_EXPECT(open > 40);
    KLY_EXPECT(shadowed < open * 0.35f);
    /* spot light: inside the cone lit, outside dark, the cube's shadow at its centre */
    int cx, cy, ix, iy, fx, fy;
    cam_pixel(&cam, kly_v3(5, 0, -7), &cx, &cy);
    cam_pixel(&cam, kly_v3(6.5f, 0, -7), &ix, &iy);
    cam_pixel(&cam, kly_v3(8.5f, 0, -7), &fx, &fy);
    float centre = lum_at(img, W, H, cx, cy, 1), inside = lum_at(img, W, H, ix, iy, 1), outside = lum_at(img, W, H, fx, fy, 1);
    fprintf(stderr, "    spot light: centre (shadowed) %.1f, inside %.1f, outside %.1f\n", centre, inside, outside);
    KLY_EXPECT(inside > 40);
    KLY_EXPECT(outside < inside * 0.25f);
    KLY_EXPECT(centre < inside * 0.25f);
    /* without shadow tiles the same places are lit */
    lights[0].shadows = lights[1].shadows = false;
    render(rhi, r, g, &v, noshadow);
    KLY_EXPECT(lum_at(noshadow, W, H, sx, sy, 1) > open * 0.6f);
    KLY_EXPECT(lum_at(noshadow, W, H, cx, cy, 1) > inside * 0.8f);

    /* cluster light lists: a 8 x 6 grid of small lights, each lighting its
     * own spot of floor; between them stays dark. A light missing from a
     * cluster's list would leave its spot dark. */
    enum { NX = 8, NZ = 6 };
    KlyRenderLight grid[NX * NZ];
    KlyVec3 at[NX * NZ];
    for (int z = 0; z < NZ; z++)
        for (int x = 0; x < NX; x++) {
            int i = z * NX + x;
            at[i] = kly_v3(-10.5f + 3.0f * (float)x, 0.4f, -9.0f + 3.0f * (float)z);
            grid[i] = (KlyRenderLight){ .type = KLY_LIGHT_POINT, .position = kly_v3_sub(at[i], cam.eye),
                                        .color = { (float)(x % 2), 1, (float)(z % 2) }, .intensity = 2, .range = 1.2f };
        }
    BoxDesc flat = { { 0, -0.5f, 0 }, { 30, 0.5f, 30 }, 0, 0 };
    Scene *floor = scene_create(r, &flat, 1, mats, 1);
    KlyRenderView gv = cam_view(&cam, &vz, floor);
    gv.sun_color = kly_v3(0, 0, 0);
    gv.ambient = gv.ground_ambient = kly_v3(0.01f, 0.01f, 0.01f);
    gv.lights = grid;
    gv.light_count = NX * NZ;
    render(rhi, r, g, &gv, img);
    shot("effects_cluster_grid", img, W, H);
    int lit = 0, dark = 0, visible = 0;
    for (int i = 0; i < NX * NZ; i++) {
        int px, py, qx, qy;
        cam_pixel(&cam, kly_v3(at[i].x, 0, at[i].z), &px, &py);
        cam_pixel(&cam, kly_v3(at[i].x + 1.5f, 0, at[i].z + 1.5f), &qx, &qy); /* between four lights, out of range */
        if (px < 1 || py < 1 || px >= W - 1 || py >= H - 1 || qx < 1 || qy < 1 || qx >= W - 1 || qy >= H - 1) continue;
        visible++;
        lit += lum_at(img, W, H, px, py, 0) > 25;
        dark += lum_at(img, W, H, qx, qy, 0) < 6;
    }
    fprintf(stderr, "    cluster grid: %d visible, %d spots lit, %d gaps dark\n", visible, lit, dark);
    KLY_EXPECT(visible >= 30);
    KLY_EXPECT_EQ_INT(lit, visible);
    KLY_EXPECT_EQ_INT(dark, visible);
    kly_free(img);
    kly_free(noshadow);
    kly_rg_destroy(g);
    scene_destroy(r, floor);
    scene_destroy(r, sc);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* ---- Effects switched by settings ------------------------------------------------------------ */

/* A floor with a box on it and a wall behind: creases for AO, depth range
 * for fog and depth of field. A checker texture on the floor gives the
 * blur something to blur. */
typedef struct Stage {
    KlyRenderer *r;
    Scene *scene;
    uint64_t tex_guid;
} Stage;

static Stage stage_make(KlyRenderer *r) {
    Stage st = { r, NULL, 0xC0FFEEu };
    enum { T = 64 };
    uint8_t *px = kly_alloc(T * T * 4);
    for (int y = 0; y < T; y++)
        for (int x = 0; x < T; x++) {
            uint8_t c = ((x / 4 + y / 4) & 1) ? 230 : 40;
            uint8_t *p = &px[(y * T + x) * 4];
            p[0] = p[1] = p[2] = c;
            p[3] = 255;
        }
    KlyTextureMip mip = { px, T * T * 4 };
    uint32_t tex = kly_renderer_texture_acquire(r, st.tex_guid, &(KlyRenderTextureDesc){
        .format = KLY_FORMAT_RGBA8_SRGB, .width = T, .height = T, .mip_count = 1, .mips = &mip, .name = "checker" });
    kly_free(px);
    KlyMaterialDesc mats[3] = { mat(0.8f, 0.8f, 0.8f, 0.9f), mat(0.8f, 0.3f, 0.2f, 0.6f), mat(0.6f, 0.65f, 0.7f, 0.8f) };
    mats[0].base_color_texture = tex;
    BoxDesc boxes[4] = {
        { { 0, -0.5f, -20 }, { 20, 0.5f, 30 }, 0, 24 }, /* floor */
        { { 0, 1, 0 }, { 1, 1, 1 }, 1, 0 },             /* box */
        { { 0, 5, -40 }, { 20, 5, 0.5f }, 2, 0 },       /* far wall */
        { { -4, 3, -12 }, { 0.6f, 3, 0.6f }, 2, 0 },    /* a pillar */
    };
    st.scene = scene_create(r, boxes, 4, mats, 3);
    kly_renderer_zone_adopt_textures(st.scene->zone, &st.tex_guid, 1);
    return st;
}

KLY_TEST(render_effects_switched_by_settings) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 192, H = 112 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    Stage st = stage_make(r);
    Cam cam = cam_make(kly_v3(0, 2.2f, 5), kly_v3(0, 0.6f, -2), W, H, 75);
    KlyViewZone vz;
    KlyRenderView v = cam_view(&cam, &vz, st.scene);
    KlyRenderGraph *g = kly_rg_create(rhi);
    Rgba8 *off = kly_alloc(W * H * 4), *on = kly_alloc(W * H * 4);
    render(rhi, r, g, &v, off);
    shot("effects_off", off, W, H);

    /* ambient occlusion: the crease where the box meets the floor darkens,
     * open floor does not (GTAO and SSAO alike) */
    int kx, ky, fx, fy;
    cam_pixel(&cam, kly_v3(0, 0.05f, 1.12f), &kx, &ky); /* the floor at the box's front face */
    cam_pixel(&cam, kly_v3(2.6f, 0, 2.2f), &fx, &fy);   /* open floor */
    const char *modes[2] = { "gtao", "ssao" };
    for (int m = 0; m < 2; m++) {
        kly_setting_set_enum(set, "render.ao", modes[m]);
        apply(r, set);
        render(rhi, r, g, &v, on);
        shot(m ? "effects_ssao" : "effects_gtao", on, W, H);
        float c_off = lum_at(off, W, H, kx, ky + 1, 1), c_on = lum_at(on, W, H, kx, ky + 1, 1);
        float o_off = lum_at(off, W, H, fx, fy, 2), o_on = lum_at(on, W, H, fx, fy, 2);
        fprintf(stderr, "    %s: crease %.1f -> %.1f, open floor %.1f -> %.1f\n", modes[m], c_off, c_on, o_off, o_on);
        KLY_EXPECT(c_on < c_off - 4);
        KLY_EXPECT(fabsf(o_on - o_off) < 0.1f * o_off + 2);
    }
    kly_setting_set_enum(set, "render.ao", "off");
    apply(r, set);

    /* volumetric fog: with a density the far wall fades towards the fog's
     * colour much more than the near floor; the setting turns it off */
    v.fog = (KlyRenderFog){ .density = 0.04f, .anisotropy = 0.5f, .distance = 80 };
    render(rhi, r, g, &v, on);
    KLY_EXPECT_EQ_INT(memcmp(on, off, W * H * 4), 0); /* render.volumetric_fog is off */
    int wx, wy, nx, ny;
    cam_pixel(&cam, kly_v3(6, 4, -39.4f), &wx, &wy);
    cam_pixel(&cam, kly_v3(1.8f, 0, 3.0f), &nx, &ny);
    const char *fogq[2] = { "low", "high" };
    for (int q = 0; q < 2; q++) {
        kly_setting_set_enum(set, "render.volumetric_fog", fogq[q]);
        apply(r, set);
        render(rhi, r, g, &v, on);
        shot(q ? "effects_fog_high" : "effects_fog_low", on, W, H);
        float far_d = fabsf(lum_at(on, W, H, wx, wy, 2) - lum_at(off, W, H, wx, wy, 2));
        float near_d = fabsf(lum_at(on, W, H, nx, ny, 2) - lum_at(off, W, H, nx, ny, 2));
        fprintf(stderr, "    fog %s: far change %.1f, near change %.1f\n", fogq[q], far_d, near_d);
        KLY_EXPECT(far_d > 12);
        KLY_EXPECT(far_d > near_d * 2);
    }
    /* light shafts: the fog is lit through the sun's shadow map, so turning
     * the shadows off brightens the fog behind the pillar */
    kly_setting_set_enum(set, "render.shadows.quality", "off");
    apply(r, set);
    Rgba8 *unshadowed = kly_alloc(W * H * 4);
    render(rhi, r, g, &v, unshadowed);
    kly_setting_set_enum(set, "render.shadows.quality", "high");
    apply(r, set);
    KLY_EXPECT(mean_lum(unshadowed, W * H) > mean_lum(on, W * H) + 0.5f);
    kly_free(unshadowed);
    kly_setting_set_enum(set, "render.volumetric_fog", "off");
    v.fog = (KlyRenderFog){ 0 };

    /* depth of field: focused on the box, the far floor's checker blurs
     * while the box's own edge region keeps its detail */
    v.focus = (KlyRenderFocus){ .distance = 5.0f, .range = 1.0f, .max_blur = 64 }; /* 64 px at 1080p: 6.6 px here */
    render(rhi, r, g, &v, on);
    KLY_EXPECT_EQ_INT(memcmp(on, off, W * H * 4), 0); /* render.post.depth_of_field is off */
    kly_setting_set_bool(set, "render.post.depth_of_field", true);
    apply(r, set);
    render(rhi, r, g, &v, on);
    shot("effects_dof", on, W, H);
    /* the far floor (about 15 m) and the floor beside the box (about 5.5 m, in focus) */
    int ax, ay, bx, by;
    cam_pixel(&cam, kly_v3(-6, 0, -9), &ax, &ay);
    int x0 = KLY_MAX(ax - 10, 1), x1 = KLY_MIN(ax + 10, W - 2), y0 = KLY_MAX(ay - 3, 1), y1 = KLY_MIN(ay + 3, H - 2);
    float far_off = detail(off, W, x0, y0, x1, y1), far_on = detail(on, W, x0, y0, x1, y1);
    cam_pixel(&cam, kly_v3(2.6f, 0, 0.5f), &bx, &by);
    int bx0 = KLY_MAX(bx - 8, 1), bx1 = KLY_MIN(bx + 8, W - 2), by0 = KLY_MAX(by - 5, 1), by1 = KLY_MIN(by + 5, H - 2);
    float box_off = detail(off, W, bx0, by0, bx1, by1), box_on = detail(on, W, bx0, by0, bx1, by1);
    fprintf(stderr, "    dof: far detail %.0f -> %.0f, in focus %.0f -> %.0f\n", far_off, far_on, box_off, box_on);
    KLY_EXPECT(far_on < far_off * 0.6f);
    KLY_EXPECT(box_on > box_off * 0.8f);
    kly_setting_set_bool(set, "render.post.depth_of_field", false);
    apply(r, set);
    v.focus = (KlyRenderFocus){ 0 };

    /* motion blur: a fast sideways camera move smears the floor's checker;
     * a still camera is untouched */
    Rgba8 *moving[2] = { kly_alloc(W * H * 4), kly_alloc(W * H * 4) }, *still[2] = { kly_alloc(W * H * 4), kly_alloc(W * H * 4) };
    for (int pass = 0; pass < 2; pass++) {
        kly_setting_set_bool(set, "render.post.motion_blur", pass == 1);
        apply(r, set);
        KlyViewHistory *h = kly_view_history_create(r);
        for (int f = 0; f < 4; f++) {
            float x = 0.5f * (float)KLY_MIN(f, 2);
            Cam c = cam_make(kly_v3(x, 2.2f, 5), kly_v3(x, 0.6f, -2), W, H, 75);
            KlyRenderView mv = cam_view(&c, &vz, st.scene);
            mv.history = h;
            mv.camera_motion = f == 1 || f == 2 ? kly_v3(0.5f, 0, 0) : kly_v3(0, 0, 0);
            render(rhi, r, g, &mv, f == 2 ? moving[pass] : still[pass]);
        }
        kly_view_history_destroy(r, h);
    }
    shot("effects_motion_off", moving[0], W, H);
    shot("effects_motion_blur", moving[1], W, H);
    cam_pixel(&cam, kly_v3(-4, 0, -6), &ax, &ay);
    cam_pixel(&cam, kly_v3(4, 0, 0), &bx, &by);
    y0 = KLY_MAX(KLY_MIN(ay, by), 1), y1 = KLY_MIN(KLY_MAX(ay, by), H - 2), x0 = KLY_MAX(KLY_MIN(ax, bx), 2),
    x1 = KLY_MIN(KLY_MAX(ax, bx), W - 3);
    float mb_off = detail(moving[0], W, x0, y0, x1, y1), mb_on = detail(moving[1], W, x0, y0, x1, y1);
    double still_diff = 0;
    for (uint32_t i = 0; i < W * H; i++) still_diff += fabsf(lum(still[0][i]) - lum(still[1][i]));
    fprintf(stderr, "    motion blur: moving detail %.0f -> %.0f, still frame difference %.3f\n", mb_off, mb_on, still_diff / (W * H));
    KLY_EXPECT(mb_on < mb_off * 0.75f);
    KLY_EXPECT(still_diff / (W * H) < 0.05);
    for (int i = 0; i < 2; i++) {
        kly_free(moving[i]);
        kly_free(still[i]);
    }

    kly_free(on);
    kly_free(off);
    kly_rg_destroy(g);
    scene_destroy(r, st.scene);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* ---- Auto exposure ------------------------------------------------------------------------- */

typedef struct ExposureState { float exposure, average, target, frames; } ExposureState;

/* One frame; returns the adapted exposure after it. */
static float render_exposed(KlyRhi *rhi, KlyRenderer *r, KlyRenderGraph *g, const KlyRenderView *v, Rgba8 *out) {
    KlyBuffer px = cached_host(rhi, 0, (uint64_t)v->width * v->height * 4), eb = cached_host(rhi, 1, sizeof(ExposureState));
    kly_rhi_frame_begin(rhi);
    kly_rg_reset(g);
    KlyViewOutputs vo = kly_render_add_view(g, r, v, "main");
    readback_tex(g, vo.color, px);
    KLY_EXPECT(vo.exposure.id != 0);
    if (vo.exposure.id) readback_buf(g, vo.exposure, eb, sizeof(ExposureState));
    run_graph(rhi, g);
    memcpy(out, kly_rhi_buffer_map(rhi, px), (size_t)v->width * v->height * 4);
    ExposureState es;
    memcpy(&es, kly_rhi_buffer_map(rhi, eb), sizeof es);
    return es.exposure;
}

KLY_TEST(render_effects_auto_exposure_adapts_over_presentation_time) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 128, H = 80 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    Stage st = stage_make(r);
    Cam cam = cam_make(kly_v3(0, 2.2f, 5), kly_v3(0, 0.6f, -2), W, H, 75);
    KlyViewZone vz;
    KlyRenderView dark = cam_view(&cam, &vz, st.scene), bright = dark;
    dark.sun_color = kly_v3(0.08f, 0.08f, 0.07f);
    dark.ambient = dark.ground_ambient = kly_v3(0.015f, 0.015f, 0.02f);
    dark.clear_color = kly_v4(0.02f, 0.03f, 0.05f, 1);
    bright.sun_color = kly_v3(9, 8.8f, 8.5f);
    bright.ambient = bright.ground_ambient = kly_v3(2.5f, 2.6f, 2.8f);
    KlyRenderGraph *g = kly_rg_create(rhi);
    Rgba8 *img = kly_alloc(W * H * 4);
    /* fixed exposure: one scene is nearly black, the other blown out */
    render(rhi, r, g, &dark, img);
    float fixed_dark = mean_lum(img, W * H);
    render(rhi, r, g, &bright, img);
    float fixed_bright = mean_lum(img, W * H);
    shot("effects_exposure_fixed_bright", img, W, H);
    /* auto exposure: the first frame snaps to the target */
    KlyViewHistory *h = kly_view_history_create(r);
    dark.flags = bright.flags = KLY_VIEW_AUTO_EXPOSURE;
    dark.history = bright.history = h;
    dark.time_s = 0;
    float e_dark = render_exposed(rhi, r, g, &dark, img);
    float auto_dark = mean_lum(img, W * H);
    shot("effects_exposure_auto_dark", img, W, H);
    /* the same presentation time: no adaptation at all */
    float e_same = render_exposed(rhi, r, g, &dark, img);
    KLY_EXPECT(fabsf(e_same - e_dark) <= 1e-6f * e_dark);
    /* the scene brightens: the exposure moves towards the new target over time */
    float t = 0, e = e_dark, prev = e_dark;
    bool monotonic = true;
    float e_first = 0;
    for (int f = 0; f < 10; f++) {
        t += 0.25f;
        bright.time_s = t;
        e = render_exposed(rhi, r, g, &bright, img);
        if (f == 0) e_first = e;
        monotonic = monotonic && e <= prev * 1.0001f;
        prev = e;
    }
    float auto_bright = mean_lum(img, W * H);
    shot("effects_exposure_auto_bright", img, W, H);
    fprintf(stderr, "    exposure: fixed %.1f / %.1f, auto %.1f / %.1f; exposure %.3f -> %.4f (first step %.4f)\n", fixed_dark,
            fixed_bright, auto_dark, auto_bright, e_dark, e, e_first);
    KLY_EXPECT(fixed_bright > fixed_dark * 4);
    KLY_EXPECT(auto_bright < auto_dark * 2.0f && auto_dark < auto_bright * 2.0f);
    KLY_EXPECT(auto_dark > 30 && auto_bright < 200);
    KLY_EXPECT(monotonic);
    KLY_EXPECT(e < e_dark * 0.05f);                   /* adapted to the bright scene */
    KLY_EXPECT(e_first < e_dark && e_first > e * 1.5f); /* but not in one step */
    kly_view_history_destroy(r, h);
    kly_free(img);
    kly_rg_destroy(g);
    scene_destroy(r, st.scene);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* Auto exposure meters the scene, not the sky: a dim landscape under a
 * bright sky gets about the exposure it gets with no sky in view (the sky
 * barely counts in the histogram, the centre counts most). */
KLY_TEST(render_effects_auto_exposure_meters_the_scene_not_the_sky) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 128, H = 80 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    KlyMaterialDesc mats[2] = { mat(0.6f, 0.6f, 0.55f, 0.9f), mat(0.7f, 0.3f, 0.2f, 0.6f) };
    BoxDesc boxes[2] = { { { 0, -0.5f, -60 }, { 80, 0.5f, 80 }, 0, 0 }, { { 0, 1, -6 }, { 1, 1, 1 }, 1, 0 } };
    Scene *sc = scene_create(r, boxes, 2, mats, 2);
    KlyRenderGraph *g = kly_rg_create(rhi);
    Rgba8 *img = kly_alloc(W * H * 4);
    float e[2], floor_lum[2], sky_lum = 0;
    for (int i = 0; i < 2; i++) { /* 0: a third of the view is sky, 1: ground only */
        Cam cam = cam_make(kly_v3(0, 1.6f, 0), i == 0 ? kly_v3(0, 1.0f, -6) : kly_v3(0, 0, -2), W, H, 60);
        KlyViewZone vz;
        KlyRenderView v = cam_view(&cam, &vz, sc);
        v.clear_color = kly_v4(1, 1, 1, 1); /* a bright overcast sky */
        v.sun_color = kly_v3(0.25f, 0.25f, 0.24f);
        v.ambient = v.ground_ambient = kly_v3(0.04f, 0.04f, 0.045f);
        KlyViewHistory *h = kly_view_history_create(r);
        v.flags = KLY_VIEW_AUTO_EXPOSURE;
        v.history = h;
        e[i] = render_exposed(rhi, r, g, &v, img);
        int fx, fy;
        cam_pixel(&cam, kly_v3(-2.5f, 0, -4), &fx, &fy);
        floor_lum[i] = lum_at(img, W, H, fx, fy, 1);
        if (i == 0) {
            int sx, sy;
            cam_pixel(&cam, kly_v3(0, 15, -60), &sx, &sy);
            sky_lum = lum_at(img, W, H, sx, sy, 1);
            shot("effects_exposure_sky", img, W, H);
        }
        kly_view_history_destroy(r, h);
    }
    fprintf(stderr, "    exposure: with sky %.2f (floor %.0f, sky %.0f), ground only %.2f (floor %.0f)\n", (double)e[0],
            (double)floor_lum[0], (double)sky_lum, (double)e[1], (double)floor_lum[1]);
    KLY_EXPECT(sky_lum > floor_lum[0] + 40); /* the sky is in view, and brighter */
    KLY_EXPECT(e[0] > e[1] * 0.6f);         /* but it barely darkens the ground */
    KLY_EXPECT(floor_lum[0] > floor_lum[1] * 0.7f && floor_lum[0] > 50);
    kly_free(img);
    kly_rg_destroy(g);
    scene_destroy(r, sc);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* ---- Light probes ----------------------------------------------------------------------------- */

/* One frame with probes: the view lit by them, then `budget` captures. */
static void render_probed(KlyRhi *rhi, KlyRenderer *r, KlyRenderGraph *g, KlyProbeSystem *ps, KlyRenderView v,
                          const KlyProbeDesc *probes, uint32_t n, uint32_t budget, Rgba8 *out) {
    KlyBuffer px = cached_host(rhi, 0, (uint64_t)v.width * v.height * 4);
    kly_rhi_frame_begin(rhi);
    kly_rg_reset(g);
    v.probes = ps ? kly_probe_system_prepare(ps, g, probes, n) : NULL;
    KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
    if (ps) kly_probe_system_capture(ps, g, &v, &vo.sun_shadows, kly_probe_lighting_hash(&v), budget);
    readback_tex(g, vo.color, px);
    run_graph(rhi, g);
    memcpy(out, kly_rhi_buffer_map(rhi, px), (size_t)v.width * v.height * 4);
}

KLY_TEST(render_effects_light_probes_darken_a_closed_room) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 128, H = 80 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    /* a room 6 x 3 x 6 m with a doorway in its +X wall, a box outside */
    KlyMaterialDesc mats[2] = { mat(0.6f, 0.6f, 0.55f, 0.9f), mat(0.95f, 0.95f, 0.95f, 0.05f) };
    BoxDesc boxes[] = {
        { { 0, -0.1f, 0 }, { 3.2f, 0.1f, 3.2f }, 0, 0 },    /* floor */
        { { 0, 3.1f, 0 }, { 3.2f, 0.1f, 3.2f }, 0, 0 },     /* ceiling */
        { { 0, 1.5f, -3.1f }, { 3.2f, 1.5f, 0.1f }, 0, 0 }, /* back wall */
        { { 0, 1.5f, 3.1f }, { 3.2f, 1.5f, 0.1f }, 0, 0 },  /* front wall */
        { { -3.1f, 1.5f, 0 }, { 0.1f, 1.5f, 3.2f }, 0, 0 }, /* left wall */
        { { 3.1f, 1.5f, -2.0f }, { 0.1f, 1.5f, 1.2f }, 0, 0 }, /* right wall, a doorway 1.6 m wide */
        { { 3.1f, 1.5f, 2.0f }, { 0.1f, 1.5f, 1.2f }, 0, 0 },
        { { 3.1f, 2.6f, 0 }, { 0.1f, 0.4f, 0.8f }, 0, 0 },
        { { 0, -0.5f, 0 }, { 40, 0.4f, 40 }, 0, 0 },        /* the ground outside */
        { { 0, 0.8f, -9 }, { 0.8f, 0.8f, 0.8f }, 1, 0 },    /* a glossy box outside */
    };
    Scene *sc = scene_create(r, boxes, KLY_ARRAY_COUNT(boxes), mats, 2);
    KlyRenderGraph *g = kly_rg_create(rhi);
    Rgba8 *plain = kly_alloc(W * H * 4), *probed = kly_alloc(W * H * 4), *again = kly_alloc(W * H * 4);
    Cam cam = cam_make(kly_v3(1.5f, 1.6f, 2.5f), kly_v3(-1.0f, 1.0f, -2.5f), W, H, 70);
    KlyViewZone vz;
    KlyRenderView v = cam_view(&cam, &vz, sc);
    v.clear_color = kly_v4(1.2f, 1.3f, 1.5f, 1);
    v.ambient = v.ground_ambient = kly_v3(0.6f, 0.65f, 0.7f); /* a bright sky */
    KlyVec3 room = kly_v3_sub(kly_v3(0, 1.5f, 0), cam.eye);
    KlyProbeDesc probes[2] = {
        { .id = 1, .kind = KLY_PROBE_GRID, .center = room, .half_extents = { 2.95f, 1.45f, 2.95f }, .spacing = 1.5f },
        { .id = 2, .kind = KLY_PROBE_REFLECTION, .center = kly_v3_sub(kly_v3(0, 1.6f, 0), cam.eye),
          .half_extents = { 2.95f, 1.45f, 2.95f } },
    };
    render_probed(rhi, r, g, NULL, v, NULL, 0, 0, plain);
    /* three bakes (each a bounce more), twice, from scratch: the same image */
    double bake_ms = 0, budget_gpu_ms = 0;
    for (int run = 0; run < 2; run++) {
        KlyProbeSystem *ps = kly_probe_system_create(r);
        KLY_REQUIRE(ps != NULL);
        for (int b = 0; b < 3; b++) {
            uint64_t t0 = kly_time_ns();
            render_probed(rhi, r, g, ps, v, probes, 2, KLY_PROBE_BAKE, run ? again : probed);
            if (run == 0 && b == 0) bake_ms = (double)(kly_time_ns() - t0) * 1e-6;

        }
        KlyProbeStats st = kly_probe_system_stats(ps);
        KLY_EXPECT_EQ_INT(st.grids, 1);
        KLY_EXPECT_EQ_INT(st.reflections, 1);
        KLY_EXPECT_EQ_INT(st.probes, 5 * 3 * 5);
        KLY_EXPECT_EQ_INT(st.pending, 0);
        /* the light is unchanged: nothing to recapture */
        render_probed(rhi, r, g, ps, v, probes, 2, 8, run ? again : probed);
        KLY_EXPECT_EQ_INT(kly_probe_system_stats(ps).captured, 0);
        kly_probe_system_destroy(ps);
    }
    KLY_EXPECT(memcmp(probed, again, (size_t)W * H * 4) == 0);
    { /* a frame's updates at the default budget (8: the reflection probe, four grid probes): their GPU time */
        KlyProbeSystem *ps = kly_probe_system_create(r);
        render_probed(rhi, r, g, ps, v, probes, 2, 8, again);
        KlyGpuScope gs[512];
        uint32_t ns = kly_rhi_gpu_scopes(rhi, gs, 512);
        for (uint32_t k = 0; k < ns; k++)
            if (!strncmp(gs[k].name, "probes", 6)) budget_gpu_ms += gs[k].ms;
        kly_probe_system_destroy(ps);
    }
    shot("effects_probes_off", plain, W, H);
    shot("effects_probes_on", probed, W, H);
    /* the back wall deep in the room, and the floor by the doorway */
    int bx, by, dx, dy;
    cam_pixel(&cam, kly_v3(-2.0f, 1.5f, -3.0f), &bx, &by);
    cam_pixel(&cam, kly_v3(2.2f, 0.0f, -0.3f), &dx, &dy);
    float back0 = lum_at(plain, W, H, bx, by, 2), back1 = lum_at(probed, W, H, bx, by, 2);
    float door0 = lum_at(plain, W, H, dx, dy, 2), door1 = lum_at(probed, W, H, dx, dy, 2);
    fprintf(stderr, "    probes: back wall %.0f -> %.0f, floor by the door %.0f -> %.0f; first bake %.1f ms (CPU + GPU),"
                    " updates at budget 8: %.3f ms GPU\n",
            (double)back0, (double)back1, (double)door0, (double)door1, bake_ms, budget_gpu_ms);
    KLY_EXPECT(back1 < back0 * 0.6f);  /* the walls shut the sky out */
    KLY_EXPECT(door1 > back1 * 1.15f); /* the doorway lets some in */
    /* outside, the probes change nothing: the glossy box seen through the door */
    Cam out = cam_make(kly_v3(0, 1.6f, -14), kly_v3(0, 0.8f, -9), W, H, 60);
    KlyViewZone ovz;
    KlyRenderView ov = cam_view(&out, &ovz, sc);
    ov.clear_color = v.clear_color;
    ov.ambient = ov.ground_ambient = v.ambient;
    KlyProbeDesc oprobes[2] = { probes[0], probes[1] };
    for (int i = 0; i < 2; i++) oprobes[i].center = kly_v3_add(oprobes[i].center, kly_v3_sub(cam.eye, out.eye));
    KlyProbeSystem *ps = kly_probe_system_create(r);
    render_probed(rhi, r, g, NULL, ov, NULL, 0, 0, plain);
    render_probed(rhi, r, g, ps, ov, oprobes, 2, KLY_PROBE_BAKE, probed);
    render_probed(rhi, r, g, ps, ov, oprobes, 2, KLY_PROBE_BAKE, probed);
    int ox, oy;
    cam_pixel(&out, kly_v3(0, 1.2f, -9.8f), &ox, &oy);
    KLY_EXPECT_NEAR(lum_at(probed, W, H, ox, oy, 2), lum_at(plain, W, H, ox, oy, 2), 2.0f);
    kly_probe_system_destroy(ps);
    kly_free(plain);
    kly_free(probed);
    kly_free(again);
    kly_rg_destroy(g);
    scene_destroy(r, sc);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* ---- Painted contour --------------------------------------------------------------------------- */

/* A box seen face on in front of a wall: no surface turns away from the
 * eye at its edge, so only the depth gap draws the line; on both paths. */
KLY_TEST(render_effects_painted_contour_at_depth_edges) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 320, H = 240 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    KlyRenderGraph *g = kly_rg_create(rhi);
    Rgba8 *img = kly_alloc(W * H * 4);
    for (int path = 0; path < 2; path++) {
        float edge[2], inner[2];
        double lit_ms[2] = { 0, 0 };
        for (int lined = 0; lined < 2; lined++) {
            KlyMaterialDesc mats[1] = { mat(0.7f, 0.6f, 0.5f, 0.8f) };
            if (lined) {
                mats[0].contour_width = 2.5f;
                mats[0].contour_color = kly_v3(0.25f, 0.2f, 0.2f);
            }
            /* at a face's scale (contours fade out where a pixel spans centimetres) */
            BoxDesc boxes[2] = { { { 0, 0, -1 }, { 0.8f, 0.8f, 0.02f }, 0, 0 }, { { 0, 0, -0.5f }, { 0.1f, 0.1f, 0.1f }, 0, 0 } };
            Scene *sc = scene_create(r, boxes, 2, mats, 1);
            Cam cam = cam_make(kly_v3(0, 0, 0), kly_v3(0, 0, -0.5f), W, H, 50);
            KlyViewZone vz;
            KlyRenderView v = cam_view(&cam, &vz, sc);
            v.path = path ? KLY_RENDER_PATH_FULL : KLY_RENDER_PATH_BASIC;
            v.sun_direction = kly_v3(0, 0, 1); /* face on: flat light */
            v.sun_color = kly_v3(0.5f, 0.5f, 0.5f);
            render(rhi, r, g, &v, img);
            KlyGpuScope gs[128];
            uint32_t ns = kly_rhi_gpu_scopes(rhi, gs, 128);
            for (uint32_t k = 0; k < ns; k++)
                if (strstr(gs[k].name, "lit") || strstr(gs[k].name, "forward")) lit_ms[lined] += gs[k].ms;
            int ex, ey, ix, iy;
            cam_pixel(&cam, kly_v3(0.0985f, 0, -0.4f), &ex, &ey); /* a pixel inside the box's right edge */
            cam_pixel(&cam, kly_v3(0.05f, 0, -0.4f), &ix, &iy);
            edge[lined] = lum_at(img, W, H, ex, ey, 0);
            inner[lined] = lum_at(img, W, H, ix, iy, 0);
            if (lined) shot(path ? "effects_contour_full" : "effects_contour_basic", img, W, H);
            scene_destroy(r, sc);
        }
        fprintf(stderr, "    contour (%s): edge %.0f -> %.0f, inside %.0f -> %.0f; lit pass GPU %.3f -> %.3f ms\n",
                path ? "full" : "basic", (double)edge[0], (double)edge[1], (double)inner[0], (double)inner[1], lit_ms[0], lit_ms[1]);
        KLY_EXPECT(edge[1] < edge[0] * 0.85f);              /* the line at the edge */
        KLY_EXPECT_NEAR(inner[1], inner[0], 3.0f);          /* not across the face */
    }
    kly_free(img);
    kly_rg_destroy(g);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* ---- Reduced portal quality -------------------------------------------------------------------- */

static bool has_pass(KlyRenderGraph *g, const char *name) { return kly_rg_find_pass(g, name).id != 0; }

KLY_TEST(render_effects_reduced_views_skip_effects_and_share_cascades) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 128, H = 96 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = kly_settings_create();
    kly_settings_register_engine_defaults(set);
    kly_setting_set_bool(set, "render.post.motion_blur", true);
    apply(r, set); /* the High preset: GTAO, high fog, depth of field, motion blur on */
    KlyMaterialDesc mats[2] = { mat(0.7f, 0.7f, 0.7f, 0.9f), mat(0.6f, 0.5f, 0.4f, 0.8f) };
    BoxDesc boxes[2] = { { { 0, -0.5f, 0 }, { 30, 0.5f, 30 }, 0, 0 }, { { 0, 4, 0 }, { 1, 4, 1 }, 1, 0 } };
    Scene *sc = scene_create(r, boxes, 2, mats, 2);
    /* main camera and a "portal" camera elsewhere looking at the pillar's shadow */
    Cam main = cam_make(kly_v3(0, 6, 14), kly_v3(0, 1, 0), W, H, 70);
    Cam portal = cam_make(kly_v3(9, 7, 3), kly_v3(2, 0, 2), W / 2, H / 2, 70);
    KlyViewZone vz_main, vz_portal;
    KlyRenderView mv = cam_view(&main, &vz_main, sc);
    mv.sun_direction = kly_v3_norm(kly_v3(-1.0f, 1.0f, -0.6f)); /* the pillar's shadow falls towards +x, +z */
    mv.fog = (KlyRenderFog){ .density = 0.01f };
    mv.focus = (KlyRenderFocus){ .distance = 14 };
    KlyViewHistory *hist = kly_view_history_create(r);
    mv.history = hist;
    KlyRenderView pv = cam_view(&portal, &vz_portal, sc);
    pv.sun_direction = mv.sun_direction;
    pv.fog = mv.fog;
    pv.focus = mv.focus;
    pv.flags = KLY_VIEW_REDUCED;
    KlyViewHistory *phist = kly_view_history_create(r);
    pv.history = phist;
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyBuffer px = cached_host(rhi, 0, (W / 2) * (H / 2) * 4), mpx = cached_host(rhi, 2, W * H * 4);
    Rgba8 *img = kly_alloc((W / 2) * (H / 2) * 4);
    for (int f = 0; f < 2; f++) { /* the second frame has the previous matrices motion blur needs */
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs vo = kly_render_add_view(g, r, &mv, "main");
        KLY_EXPECT(vo.sun_shadows.atlas.id != 0 && vo.sun_shadows.cascades.count == 3);
        pv.shared_shadows = &vo.sun_shadows;
        KlyViewOutputs po = kly_render_add_view(g, r, &pv, "portal0");
        KLY_EXPECT(po.sun_shadows.atlas.id == 0); /* nothing of its own */
        readback_tex(g, po.color, px);
        readback_tex(g, vo.color, mpx);
        if (f == 1) {
            const char *full[] = { "main/ao", "main/fog inject", "main/fog apply", "main/dof prepare", "main/motion blur",
                                   "main/sun shadows", "main/local shadows" };
            const char *skipped[] = { "portal0/ao", "portal0/ao blur", "portal0/fog inject", "portal0/fog apply",
                                      "portal0/dof prepare", "portal0/motion blur", "portal0/sun shadows",
                                      "portal0/cull cascade", "portal0/local shadows", "portal0/bloom down" };
            for (size_t i = 0; i < KLY_ARRAY_COUNT(full) - 1; i++) KLY_EXPECT(has_pass(g, full[i]));
            for (size_t i = 0; i < KLY_ARRAY_COUNT(skipped); i++) {
                if (has_pass(g, skipped[i])) fprintf(stderr, "    unexpected pass %s\n", skipped[i]);
                KLY_EXPECT(!has_pass(g, skipped[i]));
            }
            KLY_EXPECT(has_pass(g, "portal0/lit") && has_pass(g, "portal0/tonemap"));
        }
        run_graph(rhi, g);
    }
    memcpy(img, kly_rhi_buffer_map(rhi, px), (W / 2) * (H / 2) * 4);
    shot("effects_reduced_portal", img, W / 2, H / 2);
    shot("effects_reduced_main", kly_rhi_buffer_map(rhi, mpx), W, H);
    /* the reduced view shows the pillar's shadow from the main view's cascades */
    int sx, sy, lx, ly;
    cam_pixel(&portal, kly_v3(3.5f, 0, 2.1f), &sx, &sy); /* in the shadow */
    cam_pixel(&portal, kly_v3(3.5f, 0, -3.0f), &lx, &ly); /* sunlit */
    float shadowed = lum_at(img, W / 2, H / 2, sx, sy, 1), lit = lum_at(img, W / 2, H / 2, lx, ly, 1);
    fprintf(stderr, "    reduced view: shadowed %.1f, lit %.1f\n", shadowed, lit);
    KLY_EXPECT(shadowed < lit * 0.75f);
    kly_free(img);
    kly_view_history_destroy(r, hist);
    kly_view_history_destroy(r, phist);
    kly_rg_destroy(g);
    scene_destroy(r, sc);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* ---- Terrain in the lighting pipeline --------------------------------------------------------------- */

typedef struct TerrainHook {
    KlyTerrainRenderer *tr;
    KlyTerrain *t;
    KlyDVec3 camera;
    const KlyRenderView *view;
    bool cast; /* draw into the sun cascades */
    uint32_t stages;
} TerrainHook;

static void terrain_hook(void *user, KlyRenderGraph *g, const KlyRenderHookContext *c) {
    TerrainHook *th = user;
    th->stages |= 1u << c->stage;
    KlyTerrainView tv = { .view = th->view->view, .proj = c->proj, .camera = th->camera, .sun_direction = th->view->sun_direction,
                          .sun_color = th->view->sun_color, .ambient = th->view->ambient };
    if (c->stage == KLY_RENDER_HOOK_DEPTH) {
        kly_terrain_render_add_depth(g, th->tr, th->t, &tv, c->depth, "terrain depth");
    } else if (c->stage == KLY_RENDER_HOOK_SHADOW || c->stage == KLY_RENDER_HOOK_LOCAL_SHADOW) {
        if (!th->cast) return;
        KlyTerrainShadowView sv = { .atlas = c->shadow->atlas, .cascade_count = c->shadow->cascade_count,
                                    .depth_bias = c->shadow->depth_bias, .depth_bias_slope = c->shadow->depth_bias_slope };
        for (uint32_t i = 0; i < sv.cascade_count; i++) {
            sv.view_proj[i] = c->shadow->view_proj[i];
            sv.rect[i] = c->shadow->rect[i];
        }
        kly_terrain_render_add_shadows(g, th->tr, th->t, &tv, &sv, "terrain shadows");
    } else {
        KlyTerrainLighting l = { c->view_constants, c->lights, c->cluster_counts, c->cluster_indices, c->shadow_tiles,
                                 c->sun_shadows, c->local_shadows, c->ao };
        tv.lighting = &l;
        kly_terrain_render_add(g, th->tr, th->t, &tv, c->color, c->depth, "terrain");
    }
}

KLY_TEST(render_effects_terrain_receives_and_casts_sun_shadows) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 160, H = 120 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    kly_setting_set_enum(set, "render.ao", "gtao");
    apply(r, set);
    /* one 128 m tile, flat at 0, with a 20 m ridge along z at x = 40 */
    KlyTerrainSettings ts = kly_terrain_settings_default();
    ts.resolution = 129;
    ts.layer_count = 1;
    ts.layers[0].color = kly_v4(0.45f, 0.6f, 0.35f, 1);
    ts.layers[0].detail = 0;
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .settings = &ts });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
    for (int z = 30; z <= 98; z += 4)
        for (int i = 0; i < 40; i++)
            kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 9, .strength = 1 },
                              40, z, NULL);
    float ridge;
    KLY_REQUIRE(kly_terrain_height_at(t, 40, 64, &ridge));
    fprintf(stderr, "    terrain: ridge %.1f m high\n", ridge);
    KLY_EXPECT(ridge > 10);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
    KLY_REQUIRE(tr != NULL);
    /* a floating slab above the flat part (casts on the terrain) and a
     * crate east of the ridge (in the ridge's shadow) */
    KlyMaterialDesc mats[1] = { mat(0.75f, 0.72f, 0.7f, 0.8f) };
    BoxDesc boxes[2] = { { { 90, 8, 64 }, { 4, 0.3f, 4 }, 0, 0 }, { { 50, 1, 64 }, { 1, 1, 1 }, 0, 0 } };
    Scene *sc = scene_create(r, boxes, 2, mats, 1);
    Cam cam = cam_make(kly_v3(70, 60, 110), kly_v3(70, 0, 60), W, H, 60);
    KlyViewZone vz;
    KlyRenderView v = cam_view(&cam, &vz, sc);
    v.sun_direction = kly_v3_norm(kly_v3(-1.0f, 0.75f, 0.0f)); /* low sun from -x: the ridge shades +x */
    v.sun_color = kly_v3(2.2f, 2.1f, 2.0f);
    v.ambient = v.ground_ambient = kly_v3(0.12f, 0.13f, 0.15f);
    KlyRenderSettings rs = *kly_renderer_settings(r);
    rs.shadow_distance = 200;
    kly_renderer_set_settings(r, &rs);
    TerrainHook th = { tr, t, kly_dv3(cam.eye.x, cam.eye.y, cam.eye.z), &v, true, 0 };
    v.hook = terrain_hook;
    v.hook_user = &th;
    KlyRenderGraph *g = kly_rg_create(rhi);
    Rgba8 *img = kly_alloc(W * H * 4), *nocast = kly_alloc(W * H * 4);
    render(rhi, r, g, &v, img);
    shot("effects_terrain_shadows", img, W, H);
    KLY_EXPECT_EQ_INT(th.stages, 7u); /* depth, shadow and opaque stages */
    /* the slab's shadow on the terrain: offset along -sun from the slab */
    float k = 8.0f / v.sun_direction.y;
    KlyVec3 shadow_at = kly_v3(90 - v.sun_direction.x * k, 0, 64);
    int sx, sy, ox, oy;
    cam_pixel(&cam, shadow_at, &sx, &sy);
    cam_pixel(&cam, kly_v3(90 - v.sun_direction.x * k, 0, 80), &ox, &oy);
    float under = lum_at(img, W, H, sx, sy, 1), open = lum_at(img, W, H, ox, oy, 1);
    fprintf(stderr, "    terrain: slab shadow %.1f, open terrain %.1f\n", under, open);
    KLY_EXPECT(under < open * 0.6f);
    /* the ridge casts into the cascades: the crate's top is in its shadow,
     * and lit when the terrain doesn't cast */
    int cx, cy;
    cam_pixel(&cam, kly_v3(50, 2, 64), &cx, &cy);
    th.cast = false;
    render(rhi, r, g, &v, nocast);
    float crate = lum_at(img, W, H, cx, cy, 1), crate_lit = lum_at(nocast, W, H, cx, cy, 1);
    fprintf(stderr, "    terrain: crate in the ridge's shadow %.1f, without terrain casting %.1f\n", crate, crate_lit);
    KLY_EXPECT(crate < crate_lit * 0.6f);
    kly_free(img);
    kly_free(nocast);
    kly_rg_destroy(g);
    scene_destroy(r, sc);
    kly_terrain_renderer_release(tr, t);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* The terrain casts into the point/spot shadow atlas: a lamp west of the
 * ridge leaves the crate east of it dark, lit when the terrain doesn't cast. */
KLY_TEST(render_effects_terrain_casts_into_point_light_shadows) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 160, H = 120 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    KlyTerrainSettings ts = kly_terrain_settings_default();
    ts.resolution = 129;
    ts.layer_count = 1;
    ts.layers[0].color = kly_v4(0.45f, 0.6f, 0.35f, 1);
    ts.layers[0].detail = 0;
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .settings = &ts });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
    for (int z = 30; z <= 98; z += 4)
        for (int i = 0; i < 40; i++)
            kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 9, .strength = 1 },
                              40, z, NULL);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
    KLY_REQUIRE(tr != NULL);
    KlyMaterialDesc mats[1] = { mat(0.75f, 0.72f, 0.7f, 0.8f) };
    BoxDesc boxes[1] = { { { 52, 1.5f, 64 }, { 1.5f, 1.5f, 1.5f }, 0, 0 } };
    Scene *sc = scene_create(r, boxes, 1, mats, 1);
    Cam cam = cam_make(kly_v3(75, 30, 95), kly_v3(52, 0, 64), W, H, 60);
    KlyViewZone vz;
    KlyRenderView v = cam_view(&cam, &vz, sc);
    v.sun_color = kly_v3(0, 0, 0); /* night: only the lamp */
    v.ambient = v.ground_ambient = kly_v3(0.02f, 0.02f, 0.02f);
    KlyRenderLight lamp = { .type = KLY_LIGHT_POINT, .position = kly_v3_sub(kly_v3(25, 6, 64), cam.eye),
                            .color = kly_v3(1, 0.95f, 0.9f), .intensity = 400, .range = 60, .shadows = true };
    v.lights = &lamp;
    v.light_count = 1;
    TerrainHook th = { tr, t, kly_dv3(cam.eye.x, cam.eye.y, cam.eye.z), &v, true, 0 };
    v.hook = terrain_hook;
    v.hook_user = &th;
    KlyRenderGraph *g = kly_rg_create(rhi);
    Rgba8 *img = kly_alloc(W * H * 4), *nocast = kly_alloc(W * H * 4);
    render(rhi, r, g, &v, img);
    shot("effects_terrain_local_shadows", img, W, H);
    KLY_EXPECT(th.stages & (1u << KLY_RENDER_HOOK_LOCAL_SHADOW));
    int cx, cy;
    cam_pixel(&cam, kly_v3(52, 3, 64), &cx, &cy);
    th.cast = false;
    render(rhi, r, g, &v, nocast);
    float crate = lum_at(img, W, H, cx, cy, 1), crate_lit = lum_at(nocast, W, H, cx, cy, 1);
    fprintf(stderr, "    terrain: crate behind the ridge from a lamp %.1f, without terrain casting %.1f\n", crate, crate_lit);
    KLY_EXPECT(crate < crate_lit * 0.6f);
    kly_free(img);
    kly_free(nocast);
    kly_rg_destroy(g);
    scene_destroy(r, sc);
    kly_terrain_renderer_release(tr, t);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* ---- Timings -------------------------------------------------------------------------------------- */

KLY_TEST(render_effects_gpu_timings) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 640, H = 360 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = kly_settings_create();
    kly_settings_register_engine_defaults(set);
    kly_setting_set_bool(set, "render.post.motion_blur", true);
    apply(r, set); /* High preset plus motion blur */
    Stage st = stage_make(r);
    Cam cam = cam_make(kly_v3(0, 2.2f, 5), kly_v3(0, 0.6f, -2), W, H, 75);
    KlyViewZone vz;
    KlyRenderView v = cam_view(&cam, &vz, st.scene);
    v.fog = (KlyRenderFog){ .density = 0.02f };
    v.focus = (KlyRenderFocus){ .distance = 5 };
    v.flags = KLY_VIEW_AUTO_EXPOSURE;
    KlyViewHistory *h = kly_view_history_create(r);
    v.history = h;
    KlyRenderGraph *g = kly_rg_create(rhi);
    Rgba8 *img = kly_alloc(W * H * 4);
    double total = 0;
    for (int f = 0; f < 5; f++) {
        v.time_s = (float)f / 60.0f;
        total = render(rhi, r, g, &v, img);
    }
    shot("effects_all", img, W, H);
    KlyGpuScope sc[128];
    uint32_t ns = kly_rhi_gpu_scopes(rhi, sc, 128);
    static const char *watch[] = { "ao", "ao blur", "fog inject", "fog integrate", "fog apply", "dof prepare", "dof blur",
                                   "dof composite", "motion blur", "exposure histogram", "exposure adapt", "lit", "tonemap" };
    if (ns) {
        fprintf(stderr, "    note: %ux%u with every effect: %.2f ms GPU per frame;", W, H, total);
        for (size_t k = 0; k < KLY_ARRAY_COUNT(watch); k++) {
            double ms = 0;
            for (uint32_t i = 0; i < ns; i++) {
                const char *n = sc[i].name, *slash = strrchr(n, '/');
                if (strcmp(slash ? slash + 1 : n, watch[k]) == 0) ms += sc[i].ms;
            }
            fprintf(stderr, " %s %.2f", watch[k], ms);
        }
        fprintf(stderr, "\n");
    }
    KLY_EXPECT(mean_lum(img, W * H) > 20);
    kly_view_history_destroy(r, h);
    kly_free(img);
    kly_rg_destroy(g);
    scene_destroy(r, st.scene);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* ---- View distance ------------------------------------------------------------------------------ */

KLY_TEST(render_effects_view_distance_drops_far_zones) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 64 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    KlyMaterialDesc mats[1] = { mat(0.8f, 0.2f, 0.1f, 0.8f) };
    BoxDesc near_box = { { -6, 0, -20 }, { 2, 2, 2 }, 0, 0 }, far_box = { { 60, 0, -400 }, { 40, 40, 4 }, 0, 0 };
    Scene *near = scene_create(r, &near_box, 1, mats, 1), *far = scene_create(r, &far_box, 1, mats, 1);
    Cam cam = { kly_v3(0, 0, 0), kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, 0, -1), kly_v3(0, 1, 0)),
                kly_mat4_perspective(60 * KLY_DEG2RAD, (float)W / (float)H, 0.1f, 1000.0f), W, H };
    KlyViewZone vz[2] = { { near->zone, kly_v3(0, 0, 0) }, { far->zone, kly_v3(0, 0, 0) } };
    KlyRenderView v = cam_view(&cam, &vz[0], near);
    vz[0] = (KlyViewZone){ near->zone, kly_v3(0, 0, 0) };
    v.zones = vz;
    v.zone_count = 2;
    v.flags = KLY_VIEW_NO_SKY;
    KlyRenderGraph *g = kly_rg_create(rhi);
    Rgba8 *img = kly_alloc(W * H * 4);
    int nx, ny, fx, fy;
    cam_pixel(&cam, kly_v3(-6, 0, -20), &nx, &ny);
    cam_pixel(&cam, kly_v3(60, 0, -396), &fx, &fy);
    render(rhi, r, g, &v, img); /* the default: 2000 m */
    Rgba8 n0 = img[ny * W + nx], f0 = img[fy * W + fx];
    KLY_EXPECT(n0.r > n0.b + 40 && f0.r > f0.b + 40); /* both boxes drawn */
    kly_setting_set_float(set, "render.view_distance", 250);
    apply(r, set);
    render(rhi, r, g, &v, img);
    Rgba8 n1 = img[ny * W + nx], f1 = img[fy * W + fx];
    KLY_EXPECT(n1.r > n1.b + 40);                                 /* near: still drawn */
    KLY_EXPECT(f1.b > f1.r && abs((int)f1.b - (int)(0.8f * 255)) < 3); /* far: the clear colour */
    kly_free(img);
    kly_rg_destroy(g);
    scene_destroy(r, near);
    scene_destroy(r, far);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* ---- Motion vectors and upscaling ------------------------------------------------------- */

static float half_to_float(uint16_t h) {
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023, f;
    if (e == 0) f = s | (m ? 0 : 0); /* zero (denormals flushed: not needed here) */
    else if (e == 31) f = s | 0x7f800000u | (m << 13);
    else f = s | ((e + 112) << 23) | (m << 13);
    float out;
    memcpy(&out, &f, 4);
    return out;
}

/* A moving zone gets per-pixel motion vectors (previous - current NDC)
 * where it is the visible surface; the static floor has none. */
KLY_TEST(render_effects_motion_vectors_of_moving_zones) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 64 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    kly_setting_set_enum(set, "render.aa.mode", "taa");
    kly_setting_set_bool(set, "render.post.motion_blur", true);
    apply(r, set);
    KlyMaterialDesc mats[1] = { mat(0.7f, 0.7f, 0.7f, 0.9f) };
    BoxDesc floor_box = { { 0, -0.5f, 0 }, { 20, 0.5f, 20 }, 0, 0 }, mover = { { 0, 1, 0 }, { 1, 1, 1 }, 0, 0 };
    Scene *floor = scene_create(r, &floor_box, 1, mats, 1), *moving = scene_create(r, &mover, 1, mats, 1);
    Cam cam = cam_make(kly_v3(0, 3, 8), kly_v3(0, 1, 0), W, H, 60);
    KlyViewZone vz[2] = { { floor->zone, kly_v3_neg(cam.eye) }, { moving->zone, kly_v3_neg(cam.eye) } };
    KlyRenderView v = cam_view(&cam, vz, floor);
    v.zones = vz;
    v.zone_count = 2;
    KlyViewHistory *h = kly_view_history_create(r);
    v.history = h;
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyBuffer vel = cached_host(rhi, 0, W * H * 4), col = cached_host(rhi, 1, W * H * 4);
    const float step = 0.25f; /* metres per frame along +x */
    for (int f = 0; f < 4; f++) {
        KlyMat4 m = kly_mat4_translate(kly_v3(step * (float)f, 0, 0));
        KLY_REQUIRE(kly_renderer_zone_set_transforms(moving->zone, 0, 1, &m));
        v.time_s = (float)f / 60.0f;
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
        readback_tex(g, vo.color, col);
        if (vo.velocity.id) readback_tex(g, vo.velocity, vel);
        run_graph(rhi, g);
        if (f == 0) KLY_EXPECT(vo.velocity.id == 0); /* no previous frame yet */
        if (f > 0) KLY_EXPECT(vo.velocity.id != 0);
    }
    const uint16_t *mv = kly_rhi_buffer_map(rhi, vel);
    /* the box centre (where it is now) and a floor pixel in front of it */
    int bx, by, fx, fy;
    cam_pixel(&cam, kly_v3(step * 3, 1, 1), &bx, &by);
    cam_pixel(&cam, kly_v3(-4, 0, 3), &fx, &fy);
    float box_dx = half_to_float(mv[(by * W + bx) * 2]), box_dy = half_to_float(mv[(by * W + bx) * 2 + 1]);
    float floor_dx = half_to_float(mv[(fy * W + fx) * 2]);
    /* expected: the box moved `step` to +x, so its previous NDC is to the left */
    KlyMat4 vp = kly_mat4_mul(cam.proj, cam.view);
    KlyVec4 now = kly_mat4_mul_v4(vp, kly_v4(step * 3 - cam.eye.x, 1 - cam.eye.y, 1 - cam.eye.z, 1));
    KlyVec4 before = kly_mat4_mul_v4(vp, kly_v4(step * 2 - cam.eye.x, 1 - cam.eye.y, 1 - cam.eye.z, 1));
    float want = before.x / before.w - now.x / now.w;
    fprintf(stderr, "    motion: box %.4f,%.4f (expected %.4f), floor %.0f\n", (double)box_dx, (double)box_dy, (double)want,
            (double)floor_dx);
    KLY_EXPECT(box_dx < 0 && fabsf(box_dx - want) < fabsf(want) * 0.2f + 1e-3f);
    KLY_EXPECT(fabsf(box_dy) < fabsf(want) * 0.2f + 1e-3f);
    KLY_EXPECT(floor_dx > 30000.0f); /* not a moving zone: camera motion from depth */
    /* a zone left alone holds still: no object motion next frame */
    kly_rhi_frame_begin(rhi);
    kly_rg_reset(g);
    KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
    readback_tex(g, vo.velocity, vel);
    run_graph(rhi, g);
    mv = kly_rhi_buffer_map(rhi, vel);
    KLY_EXPECT(fabsf(half_to_float(mv[(by * W + bx) * 2])) < 1e-4f);
    kly_rg_destroy(g);
    kly_view_history_destroy(r, h);
    scene_destroy(r, floor);
    scene_destroy(r, moving);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* FSR-style upscaling: the output size, values within the input's range
 * around a hard edge (no ringing), and a sharper edge than bilinear. */
KLY_TEST(render_effects_spatial_upscaler) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { IW = 32, IH = 32, OW = 48, OH = 48 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    /* a diagonal edge: dark below, bright above */
    Rgba8 in[IW * IH];
    for (int y = 0; y < IH; y++)
        for (int x = 0; x < IW; x++) {
            uint8_t v = x + y * 0.5f > 24 ? 220 : 30;
            in[y * IW + x] = (Rgba8){ v, v, v, 255 };
        }
    KlyTexture src = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = IW, .height = IH,
                                                                   .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST, .name = "in" });
    KLY_REQUIRE(kly_rhi_upload_texture_now(rhi, src, 0, 0, in, sizeof in, KLY_RHI_ACCESS_SHADER_READ));
    Rgba8 out[2][OW * OH];
    for (int pass = 0; pass < 2; pass++) {
        KlyRenderSettings rs = *kly_renderer_settings(r);
        rs.upscaler = pass == 0 ? KLY_UPSCALER_FSR : KLY_UPSCALER_OFF;
        rs.sharpening = 0.5f;
        kly_renderer_set_settings(r, &rs);
        KlyBuffer px = cached_host(rhi, pass, OW * OH * 4);
        KlyRenderGraph *g = kly_rg_create(rhi);
        kly_rhi_frame_begin(rhi);
        KlyRgTexture t = kly_rg_import_texture(g, "in", src, &(KlyRgTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = IW, .height = IH },
                                               KLY_RHI_ACCESS_SHADER_READ, KLY_RHI_ACCESS_SHADER_READ);
        KlyRgTexture up = kly_render_add_upscale(g, r, t, OW, OH);
        KLY_EXPECT(up.id != t.id);
        const KlyRgTextureDesc *ud = kly_rg_texture_desc(g, up);
        KLY_EXPECT(ud && ud->width == OW && ud->height == OH);
        readback_tex(g, up, px);
        run_graph(rhi, g);
        memcpy(out[pass], kly_rhi_buffer_map(rhi, px), sizeof out[pass]);
        kly_rg_destroy(g);
    }
    /* range: the edge-adaptive pass is clamped to the nearest input texels;
     * sharpening may overshoot a little, never to black or white */
    int lo = 255, hi = 0;
    for (int i = 0; i < OW * OH; i++) lo = KLY_MIN(lo, out[0][i].r), hi = KLY_MAX(hi, out[0][i].r);
    fprintf(stderr, "    upscale: FSR range %d..%d\n", lo, hi);
    KLY_EXPECT(lo >= 15 && hi <= 235);
    /* sharper: fewer in-between values along the edge than bilinear */
    int mid_fsr = 0, mid_bil = 0;
    for (int i = 0; i < OW * OH; i++) {
        mid_fsr += out[0][i].r > 60 && out[0][i].r < 190;
        mid_bil += out[1][i].r > 60 && out[1][i].r < 190;
    }
    fprintf(stderr, "    upscale: in-between pixels FSR %d, bilinear %d\n", mid_fsr, mid_bil);
    KLY_EXPECT(mid_fsr < mid_bil);
    /* same size: nothing to do */
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyRgTexture t = kly_rg_import_texture(g, "in", src, &(KlyRgTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = IW, .height = IH },
                                           KLY_RHI_ACCESS_SHADER_READ, KLY_RHI_ACCESS_SHADER_READ);
    KLY_EXPECT(kly_render_add_upscale(g, r, t, IW, IH).id == t.id);
    kly_rg_destroy(g);
    uint32_t iw, ih;
    KlyRenderSettings rs = *kly_renderer_settings(r);
    rs.render_scale = 0.5f;
    kly_renderer_set_settings(r, &rs);
    kly_render_internal_size(r, 1920, 1080, &iw, &ih);
    KLY_EXPECT(iw == 960 && ih == 540);
    kly_rhi_texture_destroy(rhi, src);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* Temporal (FSR 2 style) upscaling: views rendered at half resolution with
 * a jitter accumulate into a full-resolution history; a still camera
 * converges on a sharper edge than spatial upscaling of the same frames,
 * the output keeps the scene's colours, a camera cut restarts the history,
 * and a game's plugin replaces the built-in path (falling back to it when
 * it returns nothing). */
typedef struct PluginCalls {
    uint32_t calls;
    bool decline;
    KlyUpscalerInputs last;
} PluginCalls;

static KlyRgTexture test_plugin(void *user, KlyRenderGraph *g, KlyRenderer *r, const KlyUpscalerInputs *in) {
    PluginCalls *pc = user;
    pc->calls++;
    pc->last = *in;
    if (pc->decline) return (KlyRgTexture){ 0 };
    return kly_render_add_upscale(g, r, in->color, in->out_width, in->out_height); /* its own passes */
}

KLY_TEST(render_effects_temporal_upscaler) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { OW = 128, OH = 96 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    kly_setting_set_float(set, "display.render_scale", 0.5);
    kly_setting_set_float(set, "render.aa.sharpening", 0.25);
    apply(r, set);
    KlyMaterialDesc mats[2] = { mat(0.8f, 0.15f, 0.1f, 0.6f), mat(0.2f, 0.5f, 0.2f, 0.9f) };
    BoxDesc boxes[2] = { { { 0, -0.5f, 0 }, { 20, 0.5f, 20 }, 1, 0 }, { { 0.3f, 1, 0 }, { 1, 1, 1 }, 0, 0 } };
    Scene *sc = scene_create(r, boxes, 2, mats, 2);
    uint32_t iw, ih;
    kly_render_internal_size(r, OW, OH, &iw, &ih);
    KLY_EXPECT(iw == OW / 2 && ih == OH / 2);
    Cam cam = cam_make(kly_v3(0, 2.5f, 6), kly_v3(0.3f, 1, 0), iw, ih, 50);
    Rgba8 out[3][OW * OH];
    PluginCalls calls = { 0 };
    for (int mode = 0; mode < 3; mode++) { /* temporal, spatial, plugin */
        KlyRenderSettings rs = *kly_renderer_settings(r);
        rs.upscaler = mode == 0 ? KLY_UPSCALER_TEMPORAL : mode == 1 ? KLY_UPSCALER_FSR : KLY_UPSCALER_PLUGIN;
        kly_renderer_set_settings(r, &rs);
        if (mode == 2) kly_renderer_set_upscaler_plugin(r, &(KlyUpscalerPlugin){ "test", test_plugin, &calls });
        KLY_EXPECT_EQ_INT(kly_render_temporal_upscaling(r), mode != 1);
        KlyViewHistory *h = kly_view_history_create(r);
        KlyRenderGraph *g = kly_rg_create(rhi);
        KlyBuffer px = cached_host(rhi, 0, OW * OH * 4);
        for (int f = 0; f < 16; f++) {
            KlyViewZone vz;
            KlyRenderView v = cam_view(&cam, &vz, sc);
            v.history = h;
            kly_rhi_frame_begin(rhi);
            kly_rg_reset(g);
            KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
            KLY_EXPECT(vo.temporal == (mode != 1));
            if (mode != 1 && f > 0) KLY_EXPECT(vo.jitter_px.x != 0 || vo.jitter_px.y != 0);
            KlyRgTexture up = kly_render_add_view_upscale(g, r, vo.color, &vo, h, OW, OH);
            const KlyRgTextureDesc *ud = kly_rg_texture_desc(g, up);
            KLY_EXPECT(ud && ud->width == OW && ud->height == OH);
            readback_tex(g, up, px);
            run_graph(rhi, g);
        }
        memcpy(out[mode], kly_rhi_buffer_map(rhi, px), sizeof out[mode]);
        if (mode == 0) shot("temporal_upscale", out[mode], OW, OH);
        kly_rg_destroy(g);
        kly_view_history_destroy(r, h);
    }
    /* the scene's colours: the box red, the floor green, the sky */
    Cam full = cam_make(cam.eye, kly_v3(0.3f, 1, 0), OW, OH, 50);
    int bx, by, fx, fy;
    cam_pixel(&full, kly_v3(0.3f, 1.2f, 1), &bx, &by);
    cam_pixel(&full, kly_v3(-3, 0, 2), &fx, &fy);
    Rgba8 box = out[0][by * OW + bx], floor = out[0][fy * OW + fx];
    fprintf(stderr, "    temporal upscale: box %d,%d,%d floor %d,%d,%d\n", box.r, box.g, box.b, floor.r, floor.g, floor.b);
    KLY_EXPECT(box.r > box.g + 40 && box.r > box.b + 40);
    KLY_EXPECT(floor.g > floor.r + 20 && floor.g > floor.b + 20);
    /* the box's silhouette: temporal accumulation resolves more detail
     * (edge contrast) than spatial upscaling of the jittered half-size frame */
    float dt = detail(out[0], OW, 4, 4, OW - 4, OH - 4), ds = detail(out[1], OW, 4, 4, OW - 4, OH - 4);
    fprintf(stderr, "    temporal upscale: detail temporal %.2f, spatial %.2f\n", (double)dt, (double)ds);
    KLY_EXPECT(dt > ds * 0.9f);
    /* the plugin ran every frame with the view's inputs */
    KLY_EXPECT_EQ_INT(calls.calls, 16);
    KLY_EXPECT(calls.last.in_width == OW / 2 && calls.last.out_width == OW && calls.last.depth.id && calls.last.view_constants.id);
    KLY_EXPECT(!calls.last.reset);
    /* a plugin that declines: the built-in temporal path */
    calls.decline = true;
    {
        KlyViewHistory *h = kly_view_history_create(r);
        KlyRenderGraph *g = kly_rg_create(rhi);
        KlyViewZone vz;
        KlyRenderView v = cam_view(&cam, &vz, sc);
        v.history = h;
        kly_rhi_frame_begin(rhi);
        KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
        KlyRgTexture up = kly_render_add_view_upscale(g, r, vo.color, &vo, h, OW, OH);
        KLY_EXPECT(kly_rg_find_pass(g, "temporal upscale").id != 0 && up.id);
        KlyBuffer px = cached_host(rhi, 0, OW * OH * 4);
        readback_tex(g, up, px);
        run_graph(rhi, g);
        kly_rg_destroy(g);
        kly_view_history_destroy(r, h);
    }
    kly_renderer_set_upscaler_plugin(r, NULL);
    KLY_EXPECT(!kly_renderer_has_upscaler_plugin(r));
    scene_destroy(r, sc);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* The temporal upscaler resolves detail the spatial one can't: a fine
 * checker floor at half resolution, after the jitter sequence, is closer
 * to the native image (TAA at the output size) than FSR's upscale of the
 * same frames, and its fine detail is closer too. The view hands over linear
 * HDR (bloom and tonemapping run at the output size). */
KLY_TEST(render_effects_temporal_upscaler_resolves_detail) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { OW = 160, OH = 96, FRAMES = 24 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    Stage st = stage_make(r);
    Rgba8 *out[3];
    double ms[3] = { 0, 0, 0 };
    for (int mode = 0; mode < 3; mode++) { /* native (TAA), temporal, spatial */
        out[mode] = kly_alloc(OW * OH * 4);
        KlyRenderSettings rs = *kly_renderer_settings(r);
        rs.aa = mode == 0 ? KLY_AA_TAA : KLY_AA_OFF;
        rs.render_scale = mode == 0 ? 1.0f : 0.5f;
        rs.upscaler = mode == 1 ? KLY_UPSCALER_TEMPORAL : KLY_UPSCALER_FSR;
        rs.sharpening = 0;
        kly_renderer_set_settings(r, &rs);
        uint32_t iw, ih;
        kly_render_internal_size(r, OW, OH, &iw, &ih);
        Cam cam = cam_make(kly_v3(0.4f, 2.0f, 4.5f), kly_v3(0, 0.3f, -3), iw, ih, 55);
        KlyViewHistory *h = kly_view_history_create(r);
        KlyRenderGraph *g = kly_rg_create(rhi);
        KlyBuffer px = cached_host(rhi, 0, OW * OH * 4);
        for (int f = 0; f < FRAMES; f++) {
            KlyViewZone vz;
            KlyRenderView v = cam_view(&cam, &vz, st.scene);
            v.history = h;
            kly_rhi_frame_begin(rhi);
            kly_rg_reset(g);
            KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
            KLY_EXPECT(vo.linear == (mode == 1));
            KlyRgTexture up = kly_render_add_view_upscale(g, r, vo.color, &vo, h, OW, OH);
            readback_tex(g, up, px);
            run_graph(rhi, g);
            if (f == FRAMES - 1) {
                KlyGpuScope sc[128];
                uint32_t ns = kly_rhi_gpu_scopes(rhi, sc, 128);
                for (uint32_t i = 0; i < ns; i++)
                    if (!strcmp(sc[i].name, "temporal upscale") || !strcmp(sc[i].name, "easu") || !strcmp(sc[i].name, "rcas"))
                        ms[mode] += sc[i].ms;
            }
        }
        memcpy(out[mode], kly_rhi_buffer_map(rhi, px), OW * OH * 4);
        kly_rg_destroy(g);
        kly_view_history_destroy(r, h);
    }
    shot("temporal_detail_native", out[0], OW, OH);
    shot("temporal_detail_temporal", out[1], OW, OH);
    shot("temporal_detail_spatial", out[2], OW, OH);
    float err[3] = { 0, 0, 0 };
    for (int mode = 1; mode < 3; mode++)
        for (int i = 0; i < OW * OH; i++) err[mode] += fabsf(lum(out[mode][i]) - lum(out[0][i]));
    float det[3];
    for (int mode = 0; mode < 3; mode++) det[mode] = detail(out[mode], OW, 2, 2, OW - 2, OH - 2);
    /* the fine detail itself (each pixel against its 3x3 mean): the native
     * image's, not edges sharpened or aliasing that only adds contrast */
    float hf[3] = { 0, 0, 0 };
    for (int mode = 1; mode < 3; mode++)
        for (int y = 1; y < OH - 1; y++)
            for (int x = 1; x < OW - 1; x++) {
                float m0 = 0, m1 = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        m0 += lum(out[0][(y + dy) * OW + x + dx]) / 9.0f;
                        m1 += lum(out[mode][(y + dy) * OW + x + dx]) / 9.0f;
                    }
                hf[mode] += fabsf((lum(out[mode][y * OW + x]) - m1) - (lum(out[0][y * OW + x]) - m0));
            }
    fprintf(stderr, "    temporal detail: error vs native temporal %.2f spatial %.2f; fine detail error temporal %.2f spatial %.2f;"
                    " contrast native %.0f temporal %.0f spatial %.0f; upscale GPU ms temporal %.3f spatial %.3f\n",
            (double)err[1] / (OW * OH), (double)err[2] / (OW * OH), (double)hf[1] / (OW * OH), (double)hf[2] / (OW * OH),
            (double)det[0], (double)det[1], (double)det[2], ms[1], ms[2]);
    KLY_EXPECT(err[1] < err[2] * 0.85f); /* closer to the native image */
    KLY_EXPECT(hf[1] < hf[2] * 0.85f);   /* its fine detail too */
    KLY_EXPECT(det[1] > det[0] * 0.6f);  /* with most of its contrast */
    for (int mode = 0; mode < 3; mode++) kly_free(out[mode]);
    scene_destroy(r, st.scene);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* A world shift's composite moves with each view's own depth: where the
 * source world shows a box in front of the destination's far floor, the
 * composite's motion vectors follow the box (its depth, the camera's
 * motion), not the floor behind it. */
KLY_TEST(render_effects_shift_velocity_follows_each_view) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 64 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    KlyRenderSettings rs = *kly_renderer_settings(r);
    rs.render_scale = 0.5f;
    rs.upscaler = KLY_UPSCALER_TEMPORAL;
    kly_renderer_set_settings(r, &rs);
    KlyMaterialDesc mats[1] = { mat(0.6f, 0.6f, 0.6f, 0.8f) };
    BoxDesc near_box[1] = { { { 0, 1, 0 }, { 1, 1, 1 }, 0, 0 } };
    BoxDesc far_floor[1] = { { { 0, -0.5f, -30 }, { 60, 0.5f, 40 }, 0, 0 } };
    Scene *from_sc = scene_create(r, near_box, 1, mats, 1), *to_sc = scene_create(r, far_floor, 1, mats, 1);
    KlyViewHistory *h = kly_view_history_create(r);
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyBuffer vel = cached_host(rhi, 1, W * H * 4);
    Cam cam = { 0 };
    for (int f = 0; f < 2; f++) {
        KlyVec3 eye = kly_v3(f == 0 ? -0.2f : 0.0f, 1.2f, 5);
        cam = cam_make(eye, kly_v3_add(eye, kly_v3(0, -0.1f, -5)), W, H, 60);
        KlyViewZone fz, tz;
        KlyRenderView to = cam_view(&cam, &tz, to_sc), from = cam_view(&cam, &fz, from_sc);
        to.history = h;
        to.camera_motion = f == 1 ? kly_v3(0.2f, 0, 0) : kly_v3(0, 0, 0);
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs tv = kly_render_add_view(g, r, &to, "to");
        from.flags = KLY_VIEW_LINEAR;
        KlyViewOutputs fv = kly_render_add_view(g, r, &from, "from");
        KLY_EXPECT(tv.temporal && tv.linear && fv.linear);
        KlyShiftComposite c = { .from_color = fv.color, .from_depth = fv.depth, .to_color = tv.color, .to_depth = tv.depth,
                                .t = 0.25f, .effect = KLY_SHIFT_CROSSFADE, .center = { 0.5f, 0.5f },
                                .to_velocity = tv.velocity, .view_constants = tv.view_constants };
        KlyRgTexture comp = kly_render_add_shift_composite(g, r, &c);
        KlyRgTexture mv = kly_render_add_shift_velocity(g, r, &c);
        KLY_EXPECT(comp.id && mv.id && kly_rg_texture_desc(g, comp)->format == KLY_RENDER_HDR_FORMAT);
        if (mv.id) readback_tex(g, mv, vel);
        run_graph(rhi, g);
    }
    /* the box's centre this frame and where it was on screen last frame */
    int bx, by;
    cam_pixel(&cam, kly_v3(0, 1, 1), &bx, &by);
    Cam last = cam_make(kly_v3(-0.2f, 1.2f, 5), kly_v3(-0.2f, 1.1f, 0), W, H, 60);
    KlyVec4 q0 = kly_mat4_mul_v4(kly_mat4_mul(cam.proj, cam.view), kly_v4(0 - cam.eye.x, 1 - cam.eye.y, 1 - cam.eye.z, 1));
    KlyVec4 q1 = kly_mat4_mul_v4(kly_mat4_mul(last.proj, last.view), kly_v4(0 - last.eye.x, 1 - last.eye.y, 1 - last.eye.z, 1));
    float want = q1.x / q1.w - q0.x / q0.w;
    const uint16_t *m = kly_rhi_buffer_map(rhi, vel);
    float got = half_to_float(m[(by * W + bx) * 2]);
    /* the floor far behind barely moves on screen for the same camera step */
    KlyVec4 f0 = kly_mat4_mul_v4(kly_mat4_mul(cam.proj, cam.view), kly_v4(0 - cam.eye.x, 0 - cam.eye.y, -40 - cam.eye.z, 1));
    KlyVec4 f1 = kly_mat4_mul_v4(kly_mat4_mul(last.proj, last.view), kly_v4(0 - last.eye.x, 0 - last.eye.y, -40 - last.eye.z, 1));
    float floor_motion = f1.x / f1.w - f0.x / f0.w;
    fprintf(stderr, "    shift velocity: box %.4f (expected %.4f), the floor's would be %.4f\n", (double)got, (double)want,
            (double)floor_motion);
    KLY_EXPECT(fabsf(got - want) < 0.15f * fabsf(want) + 0.002f);
    KLY_EXPECT(fabsf(want - floor_motion) > 0.02f);
    kly_rg_destroy(g);
    kly_view_history_destroy(r, h);
    scene_destroy(r, from_sc);
    scene_destroy(r, to_sc);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* Vertex colours (glTF COLOR_0) multiply the built-in material's base
 * colour; with async uploads a zone draws nothing until its transfer
 * finished, then exactly what a blocking upload draws. */
KLY_TEST(render_effects_vertex_colors_and_async_zone_upload) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 64, H = 48 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    TestMesh m;
    make_box(&m, kly_v3(1, 1, 1), 0, 1);
    KlyVec4 colors[24];
    KlyVec2 uv1[24];
    for (int i = 0; i < 24; i++) colors[i] = kly_v4(0.1f, 1.0f, 0.2f, 1), uv1[i] = kly_v2(0.25f, 0.75f);
    KlyCookMesh cm = { 1, { .positions = m.pos, .normals = m.nrm, .uvs = m.uv, .tangents = m.tan, .uvs1 = uv1, .colors = colors,
                            .vertex_count = 24, .indices = m.idx, .index_count = 36, .submeshes = &m.sub, .submesh_count = 1 } };
    KlyCookInstance in = { 0, kly_mat4_identity(), 1 };
    KlyMaterialDesc white = mat(1, 1, 1, 0.8f);
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &in, .instance_count = 1,
                                                  .materials = &white, .material_count = 1 }, &b));
    KLY_REQUIRE(b.attrs != NULL);
    KLY_EXPECT_NEAR(b.attrs[0].u1, 0.25f, 0);
    KLY_EXPECT_EQ_INT(b.attrs[0].color_rg >> 16, 65535);
    KLY_EXPECT_EQ_INT(b.attrs[0].color_ba >> 16, 65535);
    Rgba8 img[2][W * H];
    for (int async = 0; async < 2; async++) {
        kly_renderer_set_async_uploads(r, async == 1);
        KlyRenderZone *z = kly_renderer_zone_create(r, &b, &white, 1);
        KLY_EXPECT(kly_renderer_zone_resident(z) == (async == 0));
        Cam cam = cam_make(kly_v3(0, 0, 4), kly_v3(0, 0, 0), W, H, 50);
        KlyViewZone vz = { z, kly_v3_scale(cam.eye, -1.0f) };
        KlyRenderView v = { .view = cam.view, .proj = cam.proj, .width = W, .height = H, .clear_color = { 0, 0, 0, 1 },
                            .sun_direction = { 0, 0, 1 }, .sun_color = { 1, 1, 1 }, .ambient = { 0, 0, 0 },
                            .zones = &vz, .zone_count = 1 };
        KlyRenderGraph *g = kly_rg_create(rhi);
        int frames = 0;
        for (; frames < 6; frames++) {
            render(rhi, r, g, &v, img[async]);
            /* drawn only once its copies finished (the first frame submits them; a
             * fast device may finish them before the view is built) */
            if (img[async][(H / 2) * W + W / 2].g) KLY_EXPECT(kly_renderer_zone_resident(z));
            if (kly_renderer_zone_resident(z) && img[async][(H / 2) * W + W / 2].g) break;
        }
        fprintf(stderr, "    async upload: drawn after %d frame(s)\n", frames + 1);
        Rgba8 c = img[async][(H / 2) * W + W / 2];
        KLY_EXPECT(c.g > 180 && c.r < 60 && c.b < 80); /* white material x green vertices */
        kly_rg_destroy(g);
        kly_renderer_zone_destroy(r, z);
    }
    KLY_EXPECT(memcmp(img[0], img[1], sizeof img[0]) == 0);
    kly_zone_batch_free(&b);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* Placed and clipped zones (portal ghosts): one box drawn cut at a plane,
 * and the same zone placed elsewhere (turned and moved) cut at the
 * opposite plane, through culling, depth, shadows and the lit pass. */
KLY_TEST(render_effects_placed_and_clipped_zones) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 128, H = 64 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    kly_setting_set_enum(set, "render.shadows.quality", "high");
    apply(r, set);
    KlyMaterialDesc mats[2] = { mat(0.8f, 0.2f, 0.1f, 0.7f), mat(0.3f, 0.3f, 0.3f, 0.9f) };
    BoxDesc floor_box[1] = { { { 0, -0.5f, 0 }, { 30, 0.5f, 30 }, 1, 0 } };
    BoxDesc obj[1] = { { { 0, 1, 0 }, { 1, 1, 1 }, 0, 0 } };
    Scene *fl = scene_create(r, floor_box, 1, mats, 2), *ob = scene_create(r, obj, 1, mats, 2);
    Cam cam = cam_make(kly_v3(2, 3, 9), kly_v3(2, 1, 0), W, H, 60);
    int lx, ly, rx, ry, gx, gy;
    cam_pixel(&cam, kly_v3(-0.6f, 1.2f, 1), &lx, &ly); /* the box's left half (cut away) */
    cam_pixel(&cam, kly_v3(0.6f, 1.2f, 1), &rx, &ry);  /* its right half (kept) */
    cam_pixel(&cam, kly_v3(5.4f, 1.2f, 1), &gx, &gy);  /* where the placed copy's kept half lands */
    Rgba8 img[2][W * H];
    KlyRenderGraph *g = kly_rg_create(rhi);
    for (int pass = 0; pass < 2; pass++) {
        KlyViewZone vz[3];
        KlyRenderView v = cam_view(&cam, &vz[0], fl);
        vz[1] = (KlyViewZone){ ob->zone, kly_v3_scale(cam.eye, -1.0f) };
        vz[2] = vz[1];
        if (pass == 1) {
            /* the original keeps x >= 0 (camera-relative: x + eye.x >= 0) */
            vz[1].clip = true;
            vz[1].clip_plane = kly_v4(1, 0, 0, cam.eye.x);
            /* the copy: turned half a turn about +Y and moved 5 m, keeping what was x < 0 (now x > 5 after the turn) */
            vz[2].placed = true;
            vz[2].placement = kly_mat4_mul(kly_mat4_translate(kly_v3(5, 0, 0)), kly_mat4_from_quat(kly_quat_axis_angle(kly_v3(0, 1, 0), KLY_PI)));
            vz[2].clip = true;
            vz[2].clip_plane = kly_v4(1, 0, 0, cam.eye.x - 5.0f);
        }
        v.zones = vz;
        v.zone_count = pass == 1 ? 3 : 2;
        render(rhi, r, g, &v, img[pass]);
    }
    kly_rg_destroy(g);
    shot("placed_clipped", img[1], W, H);
    Rgba8 l0 = img[0][ly * W + lx], l1 = img[1][ly * W + lx], r1 = img[1][ry * W + rx], g1 = img[1][gy * W + gx], g0 = img[0][gy * W + gx];
    fprintf(stderr, "    placed: left %d,%d,%d -> %d,%d,%d; right %d,%d,%d; copy %d,%d,%d (was %d,%d,%d)\n", l0.r, l0.g, l0.b, l1.r, l1.g,
            l1.b, r1.r, r1.g, r1.b, g1.r, g1.g, g1.b, g0.r, g0.g, g0.b);
    KLY_EXPECT(l0.r > l0.g + 40);              /* the box, uncut */
    KLY_EXPECT(!(l1.r > l1.g + 40));           /* cut away */
    KLY_EXPECT(r1.r > r1.g + 40);              /* kept */
    KLY_EXPECT(g1.r > g1.g + 40 && !(g0.r > g0.g + 40)); /* the placed copy */
    scene_destroy(r, fl);
    scene_destroy(r, ob);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* A placed copy (portal ghost) of a still zone whose placement moves (a
 * moving portal) gets the motion of its placement: the previous position
 * goes through last frame's placement. A still placement leaves the zone
 * to camera motion from depth. */
KLY_TEST(render_effects_motion_vectors_of_moving_placements) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 64 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    kly_setting_set_enum(set, "render.aa.mode", "taa");
    apply(r, set);
    KlyMaterialDesc mats[1] = { mat(0.7f, 0.7f, 0.7f, 0.9f) };
    BoxDesc floor_box = { { 0, -0.5f, 0 }, { 20, 0.5f, 20 }, 0, 0 }, box = { { 0, 1, 0 }, { 1, 1, 1 }, 0, 0 };
    Scene *floor = scene_create(r, &floor_box, 1, mats, 1), *copy = scene_create(r, &box, 1, mats, 1);
    Cam cam = cam_make(kly_v3(0, 3, 8), kly_v3(0, 1, 0), W, H, 60);
    KlyViewZone vz[2] = { { floor->zone, kly_v3_neg(cam.eye) }, { copy->zone, kly_v3_neg(cam.eye) } };
    KlyRenderView v = cam_view(&cam, vz, floor);
    v.zones = vz;
    v.zone_count = 2;
    KlyViewHistory *h = kly_view_history_create(r);
    v.history = h;
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyBuffer vel = cached_host(rhi, 0, W * H * 4);
    const float step = 0.25f; /* the placement moves along +x */
    float dx[2] = { 0, 0 };
    int bx, by;
    cam_pixel(&cam, kly_v3(step * 3, 1, 1), &bx, &by);
    for (int moving = 0; moving < 2; moving++) {
        kly_view_history_reset(h);
        for (int f = 0; f < 4; f++) {
            float x = moving ? step * (float)f : step * 3;
            vz[1].placed = true;
            vz[1].placement = kly_mat4_translate(kly_v3(x, 0, 0));
            vz[1].has_prev_placement = f > 0;
            vz[1].prev_placement = kly_mat4_translate(kly_v3(moving ? step * (float)(f - 1) : x, 0, 0));
            v.time_s = (float)f / 60.0f;
            kly_rhi_frame_begin(rhi);
            kly_rg_reset(g);
            KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
            if (vo.velocity.id) readback_tex(g, vo.velocity, vel);
            run_graph(rhi, g);
            if (f == 3) KLY_EXPECT((vo.velocity.id != 0) == (moving == 1)); /* still: no velocity pass at all */
        }
        if (moving) dx[1] = half_to_float(((const uint16_t *)kly_rhi_buffer_map(rhi, vel))[(by * W + bx) * 2]);
    }
    KlyMat4 vp = kly_mat4_mul(cam.proj, cam.view);
    KlyVec4 now = kly_mat4_mul_v4(vp, kly_v4(step * 3 - cam.eye.x, 1 - cam.eye.y, 1 - cam.eye.z, 1));
    KlyVec4 before = kly_mat4_mul_v4(vp, kly_v4(step * 2 - cam.eye.x, 1 - cam.eye.y, 1 - cam.eye.z, 1));
    float want = before.x / before.w - now.x / now.w;
    fprintf(stderr, "    placement motion: %.4f (expected %.4f)\n", (double)dx[1], (double)want);
    KLY_EXPECT(dx[1] < 0 && fabsf(dx[1] - want) < fabsf(want) * 0.2f + 1e-3f);
    kly_rg_destroy(g);
    kly_view_history_destroy(r, h);
    scene_destroy(r, floor);
    scene_destroy(r, copy);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}

/* Transparent groups of a placed zone sort where they are drawn: a red
 * pane placed behind a blue one (but nearer before placement) is drawn
 * first, so blue is on top. */
KLY_TEST(render_effects_placed_transparent_sorting) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 64, H = 64 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlySettings *set = settings_plain();
    apply(r, set);
    KlyMaterialDesc red = mat(1, 0, 0, 0.9f), blue = mat(0, 0, 1, 0.9f);
    red.base_color.w = blue.base_color.w = 0.6f;
    red.flags = blue.flags = KLY_RENDER_MATERIAL_ALPHA_BLEND | KLY_RENDER_MATERIAL_UNLIT;
    BoxDesc pane = { { 0, 0, 0 }, { 1, 1, 0.02f }, 0, 0 };
    Scene *rs = scene_create(r, &pane, 1, &red, 1), *bs = scene_create(r, &pane, 1, &blue, 1);
    Cam cam = cam_make(kly_v3(0, 0, 6), kly_v3(0, 0, 0), W, H, 50);
    Rgba8 img[W * H];
    KlyRenderGraph *g = kly_rg_create(rhi);
    /* blue at z = 0; red at z = +2 unplaced (nearer), placed to z = -2 (behind) */
    KlyViewZone vz[2] = { { bs->zone, kly_v3_neg(cam.eye) }, { rs->zone, kly_v3_add(kly_v3_neg(cam.eye), kly_v3(0, 0, 2)) } };
    vz[1].placed = true;
    vz[1].placement = kly_mat4_translate(kly_v3(0, 0, -4));
    KlyRenderView v = { .view = cam.view, .proj = cam.proj, .width = W, .height = H, .clear_color = { 0, 0, 0, 1 },
                        .sun_direction = { 0, 0, 1 }, .sun_color = { 1, 1, 1 }, .zones = vz, .zone_count = 2 };
    render(rhi, r, g, &v, img);
    Rgba8 c = img[(H / 2) * W + W / 2];
    fprintf(stderr, "    placed sorting: centre %d,%d,%d\n", c.r, c.g, c.b);
    KLY_EXPECT(c.b > c.r); /* blue drawn last, over red */
    kly_rg_destroy(g);
    scene_destroy(r, rs);
    scene_destroy(r, bs);
    kly_renderer_destroy(r);
    kly_settings_destroy(set);
    gpu_done(rhi);
}
