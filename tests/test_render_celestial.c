/* Celestial skies on the GPU (render.h kly_sky_celestial): sun discs,
 * moons lit from any side (their phase follows the light), moons of any
 * shape, star fields, a second shadowed sun (double shadows) and cloud
 * shadows. The skies are made from hand-placed bodies, so each test knows
 * where everything is. Every test ends with zero validation errors (sync
 * validation included) and skips without a device.
 *
 * Set KLY_TEST_SHOTS=<dir> to write the rendered images there (PPM). */
#include "kly_test.h"
#include "kly/celestial.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/render_view.h"
#include "kly/settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- harness ---- */

static KlyRhi *gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_render_celestial", .validation = KLY_RHI_VALIDATION_ON });
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "celestial GPU tests on a Vulkan device" : "no Vulkan device, GPU tests skipped");
        noted = true;
    }
    return rhi;
}

static KlyBuffer g_host;

static void gpu_done(KlyRhi *rhi) {
    if (g_host.id) kly_rhi_buffer_destroy(rhi, g_host);
    g_host = (KlyBuffer){ 0 };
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

static void render(KlyRhi *rhi, KlyRenderer *r, KlyRenderGraph *g, const KlyRenderView *v, uint8_t *out) {
    uint64_t size = (uint64_t)v->width * v->height * 4;
    if (!g_host.id) g_host = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = size, .memory = KLY_MEMORY_READBACK, .name = "host" });
    kly_rhi_frame_begin(rhi);
    kly_rg_reset(g);
    KlyViewOutputs vo = kly_render_add_view(g, r, v, "celestial");
    CopyTex d = { vo.color, kly_rg_import_buffer(g, "readback", g_host, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
    kly_rg_use_texture(g, p, vo.color, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    memcpy(out, kly_rhi_buffer_map(rhi, g_host), size);
}

/* Every effect off: what is drawn goes straight to the tonemapper. */
static void plain(KlyRenderer *r) {
    KlySettings *s = kly_settings_create();
    kly_settings_register_engine_defaults(s);
    kly_setting_set_enum(s, "render.aa.mode", "off");
    kly_setting_set_bool(s, "render.post.bloom", false);
    kly_setting_set_float(s, "render.aa.sharpening", 0);
    kly_setting_set_enum(s, "render.ao", "off");
    kly_setting_set_enum(s, "render.volumetric_fog", "off");
    kly_setting_set_bool(s, "render.post.depth_of_field", false);
    kly_setting_set_bool(s, "render.post.motion_blur", false);
    kly_setting_set_bool(s, "render.post.auto_exposure", false);
    kly_setting_set_enum(s, "render.post.grading", "off");
    kly_settings_apply_pending(s, KLY_APPLY_NEXT_FRAME);
    kly_settings_apply_pending(s, KLY_APPLY_RESTART);
    KlyRenderSettings rs;
    kly_render_settings_from(s, &rs);
    kly_renderer_set_settings(r, &rs);
    kly_settings_destroy(s);
}

static float lum(const uint8_t *p) { return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]; }

/* Pixel of a camera-relative point (false: behind or outside). */
static bool project(const KlyRenderView *v, KlyVec3 p, int *x, int *y) {
    KlyVec4 c = kly_mat4_mul_v4(kly_mat4_mul(v->proj, v->view), kly_v4(p.x, p.y, p.z, 1));
    if (c.w <= 0) return false;
    float nx = c.x / c.w, ny = c.y / c.w;
    *x = (int)((nx * 0.5f + 0.5f) * (float)v->width);
    *y = (int)((ny * 0.5f + 0.5f) * (float)v->height);
    return *x >= 0 && *y >= 0 && *x < (int)v->width && *y < (int)v->height;
}

static float area(const uint8_t *px, uint32_t w, int cx, int cy, int r) {
    float s = 0;
    int n = 0;
    for (int y = cy - r; y <= cy + r; y++)
        for (int x = cx - r; x <= cx + r; x++) {
            s += lum(&px[((size_t)y * w + (size_t)x) * 4]);
            n++;
        }
    return s / (float)n;
}

static KlyCelestialBody sun_at(KlyVec3 dir, float radius_deg) {
    KlyCelestialBody b = { 0 };
    b.kind = KLY_BODY_SUN;
    b.direction = kly_v3_norm(dir);
    b.elevation = asinf(b.direction.y) * (180.0f / KLY_PI);
    b.angular_radius = radius_deg * KLY_DEG2RAD;
    b.color = kly_v3(1, 1, 1);
    b.light = 1;
    b.visible = b.direction.y > 0;
    b.shadows = true;
    b.limb_darkening = 0.6f;
    return b;
}

static KlyCelestialBody moon_at(KlyVec3 dir, float radius_deg, KlyVec3 light_from) {
    KlyCelestialBody b = { 0 };
    b.kind = KLY_BODY_MOON;
    b.direction = kly_v3_norm(dir);
    b.elevation = asinf(b.direction.y) * (180.0f / KLY_PI);
    b.angular_radius = radius_deg * KLY_DEG2RAD;
    b.color = kly_v3(0.3f, 0.3f, 0.3f);
    b.light = 0.02f;
    b.visible = true;
    b.light_direction = kly_v3_norm(light_from);
    b.light_color = kly_v3(1, 1, 1);
    /* a body frame: z towards the viewer, y up */
    b.axis_z = kly_v3_scale(b.direction, -1.0f);
    b.axis_x = kly_v3_norm(kly_v3_cross(kly_v3(0, 1, 0), b.axis_z));
    b.axis_y = kly_v3_cross(b.axis_z, b.axis_x);
    b.seed = 5;
    return b;
}

typedef struct Sky {
    KlySkyDesc base;
    KlySkyModel model;
    KlySkyCelestial cel;
    KlyRenderSun suns[KLY_RENDER_MAX_SUNS];
    uint32_t sun_count;
    KlyVec3 sun_dir, sun_color;
} Sky;

static void sky_make(Sky *s, const KlyCelestialState *st) {
    kly_sky_desc_default(&s->base);
    s->base.cloud_coverage = 0;
    s->sun_count = kly_sky_celestial(&s->base, NULL, st, &s->model, &s->cel, &s->sun_dir, &s->sun_color, s->suns);
}

static KlyRenderView sky_view(const Sky *s, KlyVec3 fwd, float fov_deg, uint32_t w, uint32_t h) {
    KlyVec3 up = fabsf(fwd.y) > 0.9f ? kly_v3(0, 0, -1) : kly_v3(0, 1, 0);
    return (KlyRenderView){ .view = kly_mat4_look_at(kly_v3(0, 0, 0), fwd, up),
                            .proj = kly_mat4_perspective(fov_deg * KLY_DEG2RAD, (float)w / (float)h, 0.1f, 100.0f),
                            .width = w, .height = h, .clear_color = { 0.1f, 0.1f, 0.1f, 1 }, .sun_direction = s->sun_dir,
                            .sun_color = s->sun_color, .ambient = kly_sky_ambient(&s->model, kly_v3(0, 1, 0)),
                            .ground_ambient = kly_sky_ambient(&s->model, kly_v3(0, -1, 0)), .path = KLY_RENDER_PATH_FULL,
                            .sky = &s->model, .suns = s->suns, .sun_count = s->sun_count, .celestial = &s->cel };
}

/* ---- the sky ---- */

/* At night a moon lit from one side shows that side (its phase follows
 * the light, any direction); from the other side the other; a field of
 * stars shows around it; in the day two suns draw two limb-darkened discs. */
KLY_TEST(render_celestial_moon_phases_stars_and_suns) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 128, H = 96 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    plain(r);
    KlyRenderGraph *g = kly_rg_create(rhi);
    uint8_t *px = kly_alloc(W * H * 4);
    KlyVec3 at = kly_v3_norm(kly_v3(0, 0.5f, -1));
    float side[2];
    for (int k = 0; k < 2; ++k) {
        KlyCelestialState st = { 0 };
        st.sun_count = 1;
        st.bodies[0] = sun_at(kly_v3(0.3f, -0.6f, 0.2f), 0.27f); /* under the horizon */
        st.bodies[1] = moon_at(at, 6.0f, kly_v3(k ? -1.0f : 1.0f, 0.1f, 0.0f));
        st.body_count = 2;
        st.star_rotation[0] = kly_v3(1, 0, 0);
        st.star_rotation[1] = kly_v3(0, 1, 0);
        st.star_rotation[2] = kly_v3(0, 0, 1);
        Sky s;
        sky_make(&s, &st);
        s.cel.stars = KLY_STARS_PROCEDURAL;
        s.cel.star_brightness = 4.0f;
        s.cel.star_density = 0.3f;
        s.cel.star_seed = 3;
        KlyRenderView v = sky_view(&s, at, 40.0f, W, H);
        render(rhi, r, g, &v, px);
        shot(k ? "celestial_moon_lit_left" : "celestial_moon_lit_right", px, W, H);
        int cx, cy;
        KLY_REQUIRE(project(&v, at, &cx, &cy));
        /* the moon's radius in pixels: 6 degrees of 40 */
        int rad = (int)(6.0f / 40.0f * (float)H * 0.5f * 1.0f);
        float right = area(px, W, cx + rad / 2, cy, 1), left = area(px, W, cx - rad / 2, cy, 1);
        fprintf(stderr, "    moon lit from the %s: right %.1f, left %.1f\n", k ? "left" : "right", right, left);
        side[k] = right - left;
        if (k == 0) {
            /* stars: small bright points in the dark sky away from the moon */
            uint32_t stars = 0;
            for (uint32_t y = 2; y < H - 2; y++)
                for (uint32_t x = 2; x < W / 4; x++) {
                    float c = lum(&px[(y * W + x) * 4]);
                    if (c > 40 && c > lum(&px[(y * W + x - 2) * 4]) + 25 && c > lum(&px[(y * W + x + 2) * 4]) + 25) stars++;
                }
            fprintf(stderr, "    stars in the left quarter: %u\n", stars);
            KLY_EXPECT(stars >= 3);
        }
    }
    KLY_EXPECT(side[0] > 12.0f);
    KLY_EXPECT(side[1] < -12.0f);

    /* the catalogue's stars (the renderer's star grid) */
    {
        KlyCelestialState st = { 0 };
        st.sun_count = 1;
        st.bodies[0] = sun_at(kly_v3(0.3f, -0.6f, 0.2f), 0.27f);
        st.body_count = 1;
        st.star_rotation[0] = kly_v3(1, 0, 0);
        st.star_rotation[1] = kly_v3(0, 1, 0);
        st.star_rotation[2] = kly_v3(0, 0, 1);
        Sky s;
        sky_make(&s, &st);
        s.cel.stars = KLY_STARS_CATALOGUE;
        s.cel.star_brightness = 4.0f;
        s.cel.star_limit = 6.5f;
        KlyRenderView v = sky_view(&s, kly_v3_norm(kly_v3(0, 1, -0.2f)), 90.0f, W, H);
        render(rhi, r, g, &v, px);
        shot("celestial_catalogue_stars", px, W, H);
        uint32_t stars = 0;
        for (uint32_t y = 2; y < H - 2; y++)
            for (uint32_t x = 2; x < W - 2; x++) {
                float c = lum(&px[(y * W + x) * 4]);
                if (c > 40 && c > lum(&px[(y * W + x - 2) * 4]) + 25 && c > lum(&px[(y * W + x + 2) * 4]) + 25) stars++;
            }
        fprintf(stderr, "    catalogue stars in view: %u\n", stars);
        KLY_EXPECT(stars >= 10);
    }

    /* two suns: two bright discs over the sky between them. A disc keeps
     * its sun's light whatever its size, so these are about the Sun's size
     * (a larger disc of the same light is dimmer), seen through a narrow
     * view so they cover a few pixels. */
    KlyCelestialState st = { 0 };
    KlyVec3 a = kly_v3_norm(kly_v3(-0.06f, 0.6f, -1)), b = kly_v3_norm(kly_v3(0.06f, 0.6f, -1));
    st.bodies[0] = sun_at(a, 0.5f);
    st.bodies[1] = sun_at(b, 0.4f);
    st.bodies[1].color = kly_v3(1.0f, 0.6f, 0.4f);
    st.bodies[1].light = 0.5f;
    st.sun_count = st.body_count = 2;
    st.star_rotation[0] = kly_v3(1, 0, 0);
    st.star_rotation[1] = kly_v3(0, 1, 0);
    st.star_rotation[2] = kly_v3(0, 0, 1);
    Sky s;
    sky_make(&s, &st);
    KLY_EXPECT_EQ_INT(s.sun_count, 1); /* the second is a light of the view too */
    KlyRenderView v = sky_view(&s, kly_v3_norm(kly_v3(0, 0.6f, -1)), 16.0f, W, H);
    render(rhi, r, g, &v, px);
    shot("celestial_two_suns", px, W, H);
    int ax, ay, bx, by;
    KLY_REQUIRE(project(&v, a, &ax, &ay));
    KLY_REQUIRE(project(&v, b, &bx, &by));
    float la = lum(&px[((size_t)ay * W + (size_t)ax) * 4]), lb = lum(&px[((size_t)by * W + (size_t)bx) * 4]);
    float mid = lum(&px[((size_t)((ay + by) / 2) * W + (size_t)((ax + bx) / 2)) * 4]);
    fprintf(stderr, "    suns %.1f %.1f, between %.1f\n", la, lb, mid);
    KLY_EXPECT(la > 240 && lb > 230);
    KLY_EXPECT(la > mid + 20 && lb > mid + 15);
    kly_free(px);
    kly_rg_destroy(g);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* A moon of another shape: an ellipsoid twice as long as it is high (its
 * radii from kly_celestial_shape_procedural, marched by the sky shader)
 * covers a wider than tall patch of the sky; a round one does not. */
KLY_TEST(render_celestial_shaped_moon) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 96 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    plain(r);
    KlyRenderGraph *g = kly_rg_create(rhi);
    uint8_t *px = kly_alloc(W * H * 4);
    KlyCelestialMoon m;
    kly_celestial_moon_default(&m);
    m.shape = kly_v3(1.0f, 0.5f, 0.5f);
    float *radii = kly_alloc(sizeof(float) * KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H);
    kly_celestial_shape_procedural(&m, radii);
    uint32_t shape_idx = kly_renderer_sky_shape(r, 42, radii);
    float ratio[2];
    for (int k = 0; k < 2; ++k) {
        KlyVec3 at = kly_v3(0, 0.4f, -1);
        KlyCelestialState st = { 0 };
        st.sun_count = 1;
        st.bodies[0] = sun_at(kly_v3(0, -0.5f, 1), 0.27f);
        st.bodies[1] = moon_at(at, 8.0f, kly_v3(0, 0.2f, 1)); /* full: lit from behind the viewer */
        st.body_count = 2;
        Sky s;
        sky_make(&s, &st);
        s.cel.stars = KLY_STARS_NONE;
        if (k == 1) /* the sun is down: the moon is the sky's only body */
            for (uint32_t i = 0; i < s.cel.body_count; i++)
                if (s.cel.bodies[i].kind == KLY_SKY_BODY_MOON) s.cel.bodies[i].shape = shape_idx;
        KlyRenderView v = sky_view(&s, kly_v3_norm(at), 40.0f, W, H);
        render(rhi, r, g, &v, px);
        shot(k ? "celestial_moon_ellipsoid" : "celestial_moon_round", px, W, H);
        int cx, cy;
        KLY_REQUIRE(project(&v, kly_v3_norm(at), &cx, &cy));
        float bg = lum(&px[(2 * W + 2) * 4]);
        int wx = 0, hy = 0;
        for (int x = 0; x < W; x++) wx += lum(&px[((size_t)cy * W + (size_t)x) * 4]) > bg + 20;
        for (int y = 0; y < H; y++) hy += lum(&px[((size_t)y * W + (size_t)cx) * 4]) > bg + 20;
        ratio[k] = (float)wx / (float)KLY_MAX(hy, 1);
        fprintf(stderr, "    %s moon: %d x %d pixels\n", k ? "ellipsoid" : "round", wx, hy);
        KLY_EXPECT(hy > 4);
    }
    KLY_EXPECT(ratio[0] > 0.8f && ratio[0] < 1.25f);
    KLY_EXPECT(ratio[1] > 1.5f);
    kly_free(radii);
    kly_free(px);
    kly_rg_destroy(g);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* ---- lights and shadows ---- */

typedef struct TestMesh {
    KlyVec3 pos[24], nrm[24];
    KlyVec2 uv[24];
    KlyVec4 tan[24];
    uint32_t idx[36];
    KlySubmesh sub;
} TestMesh;

static void make_box(TestMesh *m, KlyVec3 half, uint32_t mat) {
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
            m->uv[f * 4 + k] = kly_v2(su * 0.5f + 0.5f, sv * 0.5f + 0.5f);
            m->tan[f * 4 + k] = kly_v4(u.x, u.y, u.z, 1.0f);
        }
        uint32_t b = (uint32_t)f * 4;
        uint32_t tri[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
        memcpy(&m->idx[f * 6], tri, sizeof tri);
    }
    m->sub = (KlySubmesh){ 0, 36, mat };
}

static KlyMeshData mesh_view(const TestMesh *m) {
    return (KlyMeshData){ .positions = m->pos, .normals = m->nrm, .uvs = m->uv, .tangents = m->tan, .vertex_count = 24,
                          .indices = m->idx, .index_count = 36, .submeshes = &m->sub, .submesh_count = 1 };
}

/* A floor and a pillar, seen from above. */
typedef struct Yard {
    TestMesh floor, pillar;
    KlyCookMesh meshes[2];
    KlyCookInstance inst[2];
    KlyMaterialDesc mats[2];
    KlyZoneBatch batch;
} Yard;

static void yard_init(Yard *y) {
    memset(y, 0, sizeof *y);
    make_box(&y->floor, kly_v3(30, 0.5f, 30), 0);
    make_box(&y->pillar, kly_v3(1, 5, 1), 1);
    y->meshes[0] = (KlyCookMesh){ 1, mesh_view(&y->floor) };
    y->meshes[1] = (KlyCookMesh){ 2, mesh_view(&y->pillar) };
    y->inst[0] = (KlyCookInstance){ 0, kly_mat4_translate(kly_v3(0, -0.5f, 0)), 1 };
    y->inst[1] = (KlyCookInstance){ 1, kly_mat4_translate(kly_v3(0, 5, 0)), 2 };
    y->mats[0] = (KlyMaterialDesc){ .base_color = { 0.7f, 0.7f, 0.7f, 1 }, .roughness = 0.9f, .base_color_texture = KLY_BINDLESS_NONE };
    y->mats[1] = (KlyMaterialDesc){ .base_color = { 0.6f, 0.5f, 0.4f, 1 }, .roughness = 0.8f, .base_color_texture = KLY_BINDLESS_NONE };
    KLY_CHECK(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = y->meshes, .mesh_count = 2, .instances = y->inst, .instance_count = 2,
                                                .materials = y->mats, .material_count = 2 }, &y->batch));
}

static KlyRenderView yard_view(uint32_t w, uint32_t h, KlyVec3 eye, const KlyViewZone *vz) {
    return (KlyRenderView){ .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(kly_v3(0, 0, 0), eye), kly_v3(0, 1, 0)),
                            .proj = kly_mat4_perspective(60 * KLY_DEG2RAD, (float)w / (float)h, 0.1f, 200.0f),
                            .width = w, .height = h, .clear_color = { 0.45f, 0.6f, 0.8f, 1 },
                            .ambient = { 0.05f, 0.05f, 0.06f }, .zones = vz, .zone_count = 1,
                            .cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE | KLY_CULL_HIZ, .path = KLY_RENDER_PATH_FULL,
                            .camera_position = { eye.x, eye.y, eye.z }, .flags = KLY_VIEW_NO_SKY };
}

/* Two suns, two shadows: the second sun (KlyRenderView.suns, shadows on)
 * lights the floor in the first sun's shadow and casts its own shadow the
 * other way, which a second sun without shadows does not. */
KLY_TEST(render_celestial_two_suns_two_shadows) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 128, H = 96 };
    Yard y;
    yard_init(&y);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    plain(r);
    KlyRenderZone *z = kly_renderer_zone_create(r, &y.batch, y.mats, 2);
    KlyRenderGraph *g = kly_rg_create(rhi);
    uint8_t *img[3];
    KlyVec3 eye = kly_v3(0, 22, 14);
    KlyViewZone vz = { z, kly_v3_sub(kly_v3(0, 0, 0), eye) };
    KlyRenderSun second = { kly_v3_norm(kly_v3(-1, 1, 0)), kly_v3(0.5f, 0.5f, 0.5f), true };
    for (int k = 0; k < 3; ++k) {
        KlyRenderView v = yard_view(W, H, eye, &vz);
        v.sun_direction = kly_v3_norm(kly_v3(1, 1, 0));
        v.sun_color = kly_v3(0.6f, 0.6f, 0.6f); /* dim enough that two suns don't saturate */
        KlyRenderSun s2 = second;
        s2.shadows = k == 1;
        if (k > 0) {
            v.suns = &s2;
            v.sun_count = 1;
        }
        img[k] = kly_alloc(W * H * 4);
        render(rhi, r, g, &v, img[k]);
    }
    shot("celestial_one_sun", img[0], W, H);
    shot("celestial_two_shadows", img[1], W, H);
    shot("celestial_second_sun_unshadowed", img[2], W, H);
    KlyRenderView v = yard_view(W, H, eye, &vz);
    int ax, ay, bx, by;
    /* the first sun's shadow falls towards -X, the second's towards +X */
    KLY_REQUIRE(project(&v, kly_v3_sub(kly_v3(-5, 0, 0), eye), &ax, &ay));
    KLY_REQUIRE(project(&v, kly_v3_sub(kly_v3(5, 0, 0), eye), &bx, &by));
    float a0 = area(img[0], W, ax, ay, 1), a1 = area(img[1], W, ax, ay, 1);
    float b1 = area(img[1], W, bx, by, 1), b2 = area(img[2], W, bx, by, 1);
    fprintf(stderr, "    first shadow: one sun %.1f, two %.1f; second shadow: shadowed %.1f, unshadowed %.1f\n", a0, a1, b1, b2);
    KLY_EXPECT(a1 > a0 + 20);
    KLY_EXPECT(b2 > b1 + 20);
    for (int k = 0; k < 3; ++k) kly_free(img[k]);
    if (g_host.id) kly_rhi_buffer_destroy(rhi, g_host);
    g_host = (KlyBuffer){ 0 };
    kly_rg_destroy(g);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    kly_zone_batch_free(&y.batch);
    gpu_done(rhi);
}

/* Cloud shadows (KlySkyDesc.cloud_shadows): the sunlit floor under a
 * cloudy sky is patchy with them and even without. */
KLY_TEST(render_celestial_cloud_shadows) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 128, H = 96 };
    Yard y;
    yard_init(&y);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    plain(r);
    KlyRenderZone *z = kly_renderer_zone_create(r, &y.batch, y.mats, 2);
    KlyRenderGraph *g = kly_rg_create(rhi);
    uint8_t *px = kly_alloc(W * H * 4);
    KlyVec3 eye = kly_v3(10, 60, 30);
    KlyViewZone vz = { z, kly_v3_sub(kly_v3(0, 0, 0), eye) };
    uint8_t *clear = kly_alloc(W * H * 4);
    for (int k = 0; k < 2; ++k) {
        KlySkyDesc d;
        kly_sky_desc_default(&d);
        d.time_of_day = 12.0f;
        d.cloud_coverage = 0.55f;
        d.cloud_scale = 0.05f; /* small clouds: several over the yard */
        d.cloud_shadows = k ? 1.0f : 0.0f;
        KlySkyModel m;
        kly_sky_model(&d, &m);
        KlyRenderView v = yard_view(W, H, eye, &vz);
        v.sky = &m;
        v.sun_direction = m.sun_direction;
        v.sun_color = m.sun_radiance;
        render(rhi, r, g, &v, k ? px : clear);
        shot(k ? "celestial_cloud_shadows" : "celestial_no_cloud_shadows", k ? px : clear, W, H);
    }
    /* over the sunlit floor (bright without cloud shadows), the darkest
     * point with them and without */
    float lo[2] = { 1e9f, 1e9f };
    uint32_t floor_px = 0;
    for (uint32_t yy = 4; yy < H - 4; yy += 2)
        for (uint32_t x = 4; x < W - 4; x += 2) {
            float c0 = lum(&clear[(yy * W + x) * 4]);
            if (c0 < 200) continue; /* sky, pillar or its shadow */
            floor_px++;
            lo[0] = fminf(lo[0], c0);
            lo[1] = fminf(lo[1], lum(&px[(yy * W + x) * 4]));
        }
    fprintf(stderr, "    sunlit floor (%u samples): darkest %.1f without cloud shadows, %.1f with\n", floor_px, lo[0], lo[1]);
    KLY_EXPECT(floor_px > 100);
    KLY_EXPECT(lo[1] < lo[0] - 30);
    kly_free(clear);
    kly_free(px);
    kly_rg_destroy(g);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    kly_zone_batch_free(&y.batch);
    gpu_done(rhi);
}
