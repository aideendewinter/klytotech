/* The procedural sky, environment lighting and colour grading: the sky
 * model on the CPU (time of day, the ambient harmonics against the sky
 * they were projected from), the world file's environment node (written
 * and read back), and on a Vulkan device the sky pass (its pixels against
 * the CPU's sky through the tonemapper) and the colour grade (identity and
 * inverting LUTs, saturation, the setting that turns it off). Every GPU
 * test ends with zero validation errors (sync validation included) and
 * skips without a device.
 *
 * Set KLY_TEST_SHOTS=<dir> to write the rendered images there (PPM). */
#include "kly_test.h"
#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float lum3(KlyVec3 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }

/* ---- the model on the CPU ---- */

/* The sun follows the day: east at six, highest at noon, west at
 * eighteen, under the horizon at night; its light reddens and dims low in
 * the sky and is gone at night. */
KLY_TEST(render_sky_time_of_day) {
    KlySkyDesc d;
    kly_sky_desc_default(&d);
    d.sun_azimuth = 0;
    d.sun_elevation = 60;
    d.time_of_day = 6.0f;
    KlyVec3 s = kly_sky_sun_direction(&d);
    KLY_EXPECT_NEAR(s.x, 1.0, 1e-4);
    KLY_EXPECT_NEAR(s.y, 0.0, 1e-4);
    d.time_of_day = 12.0f;
    s = kly_sky_sun_direction(&d);
    KLY_EXPECT_NEAR(s.y, sin(60.0 * KLY_PI / 180.0), 1e-4);
    KLY_EXPECT(s.z > 0.4f);
    d.time_of_day = 18.0f;
    KLY_EXPECT_NEAR(kly_sky_sun_direction(&d).x, -1.0, 1e-4);
    d.time_of_day = -1.0f; /* a direction instead */
    d.sun_direction = kly_v3(0, 2, 0);
    KLY_EXPECT_NEAR(kly_sky_sun_direction(&d).y, 1.0, 1e-6);

    KlySkyModel noon, golden, dusk, night;
    d.time_of_day = 12.0f;
    kly_sky_model(&d, &noon);
    d.time_of_day = 17.6f;
    kly_sky_model(&d, &golden);
    d.time_of_day = 18.4f;
    kly_sky_model(&d, &dusk);
    d.time_of_day = 0.5f;
    kly_sky_model(&d, &night);
    fprintf(stderr, "    sun noon %.2f %.2f %.2f, golden %.2f %.2f %.2f, dusk %.2f\n", noon.sun_radiance.x, noon.sun_radiance.y,
            noon.sun_radiance.z, golden.sun_radiance.x, golden.sun_radiance.y, golden.sun_radiance.z, lum3(dusk.sun_radiance));
    KLY_EXPECT(lum3(noon.sun_radiance) > lum3(golden.sun_radiance));
    /* warm at golden hour: blue drops more than red */
    KLY_EXPECT(golden.sun_radiance.z / golden.sun_radiance.x < 0.75f * noon.sun_radiance.z / noon.sun_radiance.x);
    KLY_EXPECT(lum3(dusk.sun_radiance) < 0.01f);
    KLY_EXPECT(lum3(night.sun_radiance) == 0.0f);
    /* a blue day sky, a warm horizon at golden hour, dark at night */
    KLY_EXPECT(noon.zenith.z > noon.zenith.x * 2.0f);
    KLY_EXPECT(golden.horizon.x > golden.horizon.z);
    KLY_EXPECT(lum3(night.zenith) < 0.05f * lum3(noon.zenith));
    KLY_EXPECT(lum3(kly_sky_ambient(&night, kly_v3(0, 1, 0))) < 0.05f * lum3(kly_sky_ambient(&noon, kly_v3(0, 1, 0))));
}

/* Cosine-weighted integral of the CPU sky over the hemisphere around n,
 * over pi (what a white Lambertian surface reflects), on a fine grid. */
static KlyVec3 integrate(const KlySkyModel *m, KlyVec3 n, float strength) {
    KlyVec3 t = fabsf(n.y) < 0.9f ? kly_v3(0, 1, 0) : kly_v3(1, 0, 0);
    KlyVec3 u = kly_v3_norm(kly_v3_cross(t, n)), v = kly_v3_cross(n, u);
    enum { NT = 96, NP = 192 };
    double acc[3] = { 0, 0, 0 };
    for (int i = 0; i < NT; ++i) {
        /* cosine-weighted: sin^2 theta uniform */
        float s2 = ((float)i + 0.5f) / NT, st = sqrtf(s2), ct = sqrtf(1.0f - s2);
        for (int j = 0; j < NP; ++j) {
            float ph = 2.0f * KLY_PI * ((float)j + 0.5f) / NP;
            KlyVec3 d = kly_v3_add(kly_v3_scale(n, ct), kly_v3_add(kly_v3_scale(u, st * cosf(ph)), kly_v3_scale(v, st * sinf(ph))));
            KlyVec3 l = kly_sky_radiance(m, d);
            acc[0] += l.x;
            acc[1] += l.y;
            acc[2] += l.z;
        }
    }
    double k = strength / (double)(NT * NP);
    return kly_v3((float)(acc[0] * k), (float)(acc[1] * k), (float)(acc[2] * k));
}

/* The ambient is the sky it lights with: its harmonics reproduce the
 * cosine-weighted sky over every hemisphere within a few per cent (up,
 * down, towards and away from the sun, sideways), for a clear midday, a
 * cloudy afternoon and a golden hour, and scale with the ambient strength. */
KLY_TEST(render_sky_ambient_matches_the_sky) {
    const float times[3] = { 12.0f, 15.5f, 17.5f }, cover[3] = { 0.0f, 0.6f, 0.2f };
    for (int k = 0; k < 3; ++k) {
        KlySkyDesc d;
        kly_sky_desc_default(&d);
        d.time_of_day = times[k];
        d.cloud_coverage = cover[k];
        KlySkyModel m;
        kly_sky_model(&d, &m);
        KlyVec3 sun = m.sun_direction;
        KlyVec3 dirs[6] = { { 0, 1, 0 }, { 0, -1, 0 }, kly_v3_norm(kly_v3(sun.x, 0, sun.z)),
                            kly_v3_norm(kly_v3(-sun.x, 0, -sun.z)), kly_v3_norm(kly_v3(-sun.z, 0, sun.x)), kly_v3_norm(kly_v3(1, 1, 1)) };
        for (int i = 0; i < 6; ++i) {
            KlyVec3 want = integrate(&m, dirs[i], d.ambient), got = kly_sky_ambient(&m, dirs[i]);
            /* relative, but not below a tenth of the ambient's scale (second
             * order rings a little in absolute terms where it is dim) */
            float err = fabsf(lum3(got) - lum3(want)) / fmaxf(lum3(want), 0.1f);
            float hue = fabsf(got.z / fmaxf(got.x, 1e-4f) - want.z / fmaxf(want.x, 1e-4f)) / fmaxf(want.z / fmaxf(want.x, 1e-4f), 1e-3f);
            /* the dim lower hemisphere: the glow's sharp lobe rings a little in second order */
            float tol = i == 1 ? 0.1f : 0.06f;
            if (err > tol || hue > tol)
                fprintf(stderr, "    t %.1f dir %d: ambient %.3f %.3f %.3f, sky %.3f %.3f %.3f\n", (double)times[k], i, got.x, got.y,
                        got.z, want.x, want.y, want.z);
            KLY_EXPECT(err < tol);
            if (lum3(want) > 0.1f) KLY_EXPECT(hue < tol);
        }
        /* a clear midday lights tops more than undersides (the bright
         * horizon and a low sun's glow light the lower half as well) */
        if (k == 0) KLY_EXPECT(lum3(kly_sky_ambient(&m, kly_v3(0, 1, 0))) > lum3(kly_sky_ambient(&m, kly_v3(0, -1, 0))));
        /* the fog's colour is the horizon's */
        KlyVec3 h = kly_sky_radiance(&m, kly_v3_norm(kly_v3(-sun.z, 0.06f, sun.x)));
        KLY_EXPECT(fabsf(lum3(m.fog) - lum3(h)) < 0.35f * lum3(h));
        /* strength scales it */
        KlySkyModel half;
        d.ambient *= 0.5f;
        kly_sky_model(&d, &half);
        KLY_EXPECT_NEAR(lum3(kly_sky_ambient(&half, kly_v3(0, 1, 0))), 0.5 * lum3(kly_sky_ambient(&m, kly_v3(0, 1, 0))), 1e-4);
    }
    /* the same desc, the same model, bit for bit */
    KlySkyDesc d;
    kly_sky_desc_default(&d);
    KlySkyModel a, b;
    kly_sky_model(&d, &a);
    kly_sky_model(&d, &b);
    KLY_EXPECT(memcmp(&a, &b, sizeof a) == 0);
}

/* ---- the world file's environment node ---- */

static bool env_equal(const KlyEnvironmentDesc *a, const KlyEnvironmentDesc *b) {
    return memcmp(&a->fog, &b->fog, sizeof a->fog) == 0 && a->exposure == b->exposure &&
           memcmp(&a->sky, &b->sky, sizeof a->sky) == 0 && a->grading == b->grading &&
           memcmp(&a->grade, &b->grade, sizeof a->grade) == 0 && a->grade_lut == b->grade_lut;
}

static void round_trip(const KlyEnvironmentDesc *e, KlyEnvironmentDesc *out, KlyStrBuf *text) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_environment_write(e, &d, NULL);
    kly_kdl_write(&d.root, text);
    kly_kdl_free(&d);
    KlyKdlDoc r;
    kly_kdl_init(&r);
    KLY_REQUIRE(kly_kdl_parse(&r, kly_sb_str(text)));
    kly_environment_read(kly_kdl_child(&r.root, "environment"), out);
    kly_kdl_free(&r);
}

/* Writing an environment and reading it back gives it again, defaults and
 * every field set alike; a missing node or value keeps the defaults, the
 * neutral preset starts the grade from no change, `off` turns it off. */
KLY_TEST(render_sky_environment_round_trip) {
    KlyEnvironmentDesc dflt, back;
    kly_environment_default(&dflt);
    KlyStrBuf text = { 0 };
    round_trip(&dflt, &back, &text);
    KLY_EXPECT(env_equal(&dflt, &back));
    kly_sb_free(&text);

    KlyEnvironmentDesc e = dflt;
    e.exposure = 1.3f;
    e.fog = (KlyRenderFog){ .density = 0.013f, .height_falloff = 0.07f, .base_height = -3.5f, .anisotropy = 0.45f,
                            .albedo = { 0.8f, 0.85f, 0.9f }, .distance = 210.0f, .color = { 0.7f, 0.75f, 0.8f } };
    e.sky = (KlySkyDesc){ .time_of_day = 7.25f, .sun_azimuth = -33.3f, .sun_elevation = 41.0f, .sun_direction = { 0.1f, 0.7f, -0.2f },
                          .turbidity = 4.4f, .zenith_tint = { 0.9f, 1.0f, 1.1f }, .horizon_tint = { 1.1f, 1.0f, 0.95f },
                          .ground_albedo = { 0.31f, 0.27f, 0.2f }, .sun_tint = { 1.0f, 0.95f, 0.9f }, .sun_intensity = 1.7f,
                          .ambient = 0.61f, .cloud_coverage = 0.77f, .cloud_scale = 2.5f, .cloud_speed = 11.0f, .cloud_direction = 123.0f };
    e.grading = false;
    e.grade = (KlyRenderGrade){ .lift = { 0.01f, 0.02f, 0.03f }, .gamma = { 1.1f, 1.0f, 0.9f }, .gain = { 0.95f, 1.0f, 1.05f },
                                .saturation = 0.8f, .contrast = 1.2f, .temperature = -0.3f, .tint = 0.1f, .lut = KLY_BINDLESS_NONE,
                                .lut_strength = 0.6f };
    e.grade_lut = 0xfedcba9876543211ull;
    round_trip(&e, &back, &text);
    if (!env_equal(&e, &back)) fprintf(stderr, "%s\n", kly_sb_cstr(&text));
    KLY_EXPECT(env_equal(&e, &back));
    /* short decimals, not the floats' doubles */
    KLY_EXPECT(strstr(kly_sb_cstr(&text), "density=0.013 ") != NULL);
    kly_sb_free(&text);

    /* partial nodes keep the defaults */
    KlyKdlDoc r;
    kly_kdl_init(&r);
    KLY_REQUIRE(kly_kdl_parse(&r, KLY_STR("environment {\n sky time_of_day=9 { clouds coverage=0.8; }\n grade preset=\"neutral\" saturation=0.5\n}\n")));
    kly_environment_read(kly_kdl_child(&r.root, "environment"), &back);
    KLY_EXPECT_NEAR(back.sky.time_of_day, 9, 0);
    KLY_EXPECT_NEAR(back.sky.cloud_coverage, 0.8, 1e-6);
    KLY_EXPECT_NEAR(back.sky.cloud_speed, dflt.sky.cloud_speed, 0);
    KLY_EXPECT_NEAR(back.sky.turbidity, dflt.sky.turbidity, 0);
    KLY_EXPECT(back.grading);
    KLY_EXPECT_NEAR(back.grade.saturation, 0.5, 1e-6);
    KLY_EXPECT_NEAR(back.grade.contrast, 1.0, 0);  /* neutral */
    KLY_EXPECT_NEAR(back.grade.temperature, 0.0, 0);
    KLY_EXPECT(back.fog.density == 0);
    kly_kdl_free(&r);
    kly_environment_read(NULL, &back);
    KLY_EXPECT(env_equal(&dflt, &back));
}

/* ---- on the GPU ---- */

static KlyRhi *gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_render_sky", .validation = KLY_RHI_VALIDATION_ON });
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "sky GPU tests on a Vulkan device" : "no Vulkan device, GPU tests skipped");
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

/* One frame of a view without zones into out (RGBA8). */
static void render(KlyRhi *rhi, KlyRenderer *r, KlyRenderGraph *g, const KlyRenderView *v, uint8_t *out) {
    uint64_t size = (uint64_t)v->width * v->height * 4;
    if (!g_host.id) g_host = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = size, .memory = KLY_MEMORY_READBACK, .name = "host" });
    kly_rhi_frame_begin(rhi);
    kly_rg_reset(g);
    KlyViewOutputs vo = kly_render_add_view(g, r, v, "sky");
    CopyTex d = { vo.color, kly_rg_import_buffer(g, "readback", g_host, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
    kly_rg_use_texture(g, p, vo.color, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    memcpy(out, kly_rhi_buffer_map(rhi, g_host), size);
}

/* Every effect off: the sky goes straight to the tonemapper. */
static void plain(KlyRenderer *r, const char *grading) {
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
    kly_setting_set_enum(s, "render.post.grading", grading);
    kly_settings_apply_pending(s, KLY_APPLY_NEXT_FRAME);
    kly_settings_apply_pending(s, KLY_APPLY_RESTART);
    KlyRenderSettings rs;
    kly_render_settings_from(s, &rs);
    kly_renderer_set_settings(r, &rs);
    kly_settings_destroy(s);
}

/* The tonemapper on the CPU (post.slang: ACES fit, sRGB encoding). */
static float aces(float x) {
    x *= 0.6f;
    float y = (x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f);
    return y < 0 ? 0 : y > 1 ? 1 : y;
}
static float srgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f; }

/* Camera at the origin looking along `fwd`; pixel (x, y)'s direction. */
static KlyVec3 pixel_dir(KlyMat4 view, KlyMat4 proj, uint32_t w, uint32_t h, int x, int y) {
    KlyMat4 inv = kly_mat4_inverse(kly_mat4_mul(proj, view));
    float nx = ((float)x + 0.5f) / (float)w * 2.0f - 1.0f, ny = ((float)y + 0.5f) / (float)h * 2.0f - 1.0f;
    KlyVec4 a = kly_mat4_mul_v4(inv, kly_v4(nx, ny, 1.0f, 1.0f));
    return kly_v3_norm(kly_v3(a.x / a.w, a.y / a.w, a.z / a.w));
}

static KlyRenderView sky_view(const KlySkyModel *m, KlyVec3 fwd, uint32_t w, uint32_t h) {
    KlyVec3 up = fabsf(fwd.y) > 0.9f ? kly_v3(0, 0, -1) : kly_v3(0, 1, 0);
    return (KlyRenderView){ .view = kly_mat4_look_at(kly_v3(0, 0, 0), fwd, up),
                            .proj = kly_mat4_perspective(60.0f * KLY_DEG2RAD, (float)w / (float)h, 0.1f, 100.0f),
                            .width = w, .height = h, .clear_color = { 0.1f, 0.1f, 0.1f, 1 }, .sun_direction = m->sun_direction,
                            .sun_color = m->sun_radiance, .ambient = kly_sky_ambient(m, kly_v3(0, 1, 0)),
                            .ground_ambient = kly_sky_ambient(m, kly_v3(0, -1, 0)), .path = KLY_RENDER_PATH_FULL, .sky = m };
}

/* The sky pass draws the CPU's sky: without clouds and away from the sun
 * its pixels are the model's radiance through the tonemapper, above the
 * horizon and below it; with KLY_VIEW_NO_SKY the clear colour shows
 * instead. */
KLY_TEST(render_sky_pass_matches_the_model) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 64 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    plain(r, "off");
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlySkyDesc d;
    kly_sky_desc_default(&d);
    d.cloud_coverage = 0;
    d.time_of_day = 10.0f;
    KlySkyModel m;
    kly_sky_model(&d, &m);
    uint8_t *px = kly_alloc(W * H * 4);
    /* away from the sun: the far side of the sky, looking slightly up, then down */
    KlyVec3 away = kly_v3_norm(kly_v3(-m.sun_direction.x, 0, -m.sun_direction.z));
    const float pitch[2] = { 0.35f, -0.3f };
    for (int k = 0; k < 2; ++k) {
        KlyRenderView v = sky_view(&m, kly_v3_norm(kly_v3(away.x, pitch[k], away.z)), W, H);
        render(rhi, r, g, &v, px);
        shot(k ? "sky_down" : "sky_up", px, W, H);
        int worst = 0;
        for (int y = 4; y < H; y += 12)
            for (int x = 4; x < W; x += 12) {
                KlyVec3 dir = pixel_dir(v.view, v.proj, W, H, x, y);
                KlyVec3 l = kly_sky_radiance(&m, dir);
                const uint8_t *p = &px[(y * W + x) * 4];
                int e[3] = { (int)lrintf(srgb(aces(l.x)) * 255.0f), (int)lrintf(srgb(aces(l.y)) * 255.0f),
                             (int)lrintf(srgb(aces(l.z)) * 255.0f) };
                for (int c = 0; c < 3; ++c) worst = abs(e[c] - p[c]) > worst ? abs(e[c] - p[c]) : worst;
            }
        fprintf(stderr, "    sky pass (%s): largest difference %d / 255\n", k ? "down" : "up", worst);
        KLY_EXPECT(worst <= 3);
    }
    /* no sky: the clear colour */
    KlyRenderView v = sky_view(&m, kly_v3(0, 0.3f, -1), W, H);
    v.flags = KLY_VIEW_NO_SKY;
    render(rhi, r, g, &v, px);
    KLY_EXPECT(abs(px[(H / 2 * W + W / 2) * 4] - 26) <= 1);
    /* clouds draw over the sky where the noise is dense */
    d.cloud_coverage = 0.8f;
    KlySkyModel cloudy;
    kly_sky_model(&d, &cloudy);
    v = sky_view(&cloudy, kly_v3(0.2f, 1.0f, 0.1f), W, H);
    render(rhi, r, g, &v, px);
    shot("sky_clouds", px, W, H);
    uint32_t grey = 0;
    for (uint32_t i = 0; i < W * H; ++i) grey += px[i * 4 + 2] < px[i * 4] + 40;
    KLY_EXPECT(grey > W * H / 10); /* the clear zenith is blue: grey pixels are clouds */
    kly_free(px);
    kly_rg_destroy(g);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* A LUT strip of size n: identity, or each channel inverted. */
static uint8_t *lut_strip(uint32_t n, bool invert) {
    uint8_t *p = kly_alloc((size_t)n * n * n * 4);
    for (uint32_t b = 0; b < n; ++b)
        for (uint32_t g = 0; g < n; ++g)
            for (uint32_t r = 0; r < n; ++r) {
                uint8_t *q = &p[((size_t)g * n * n + b * n + r) * 4];
                float v[3] = { (float)r / (n - 1), (float)g / (n - 1), (float)b / (n - 1) };
                for (int c = 0; c < 3; ++c) q[c] = (uint8_t)lrintf((invert ? 1.0f - v[c] : v[c]) * 255.0f);
                q[3] = 255;
            }
    return p;
}

static int max_diff(const uint8_t *a, const uint8_t *b, uint32_t n, bool invert) {
    int worst = 0;
    for (uint32_t i = 0; i < n; ++i)
        for (int c = 0; c < 3; ++c) {
            int want = invert ? 255 - a[i * 4 + c] : a[i * 4 + c];
            int d = abs(want - b[i * 4 + c]);
            worst = d > worst ? d : worst;
        }
    return worst;
}

/* The grade: the identity grade and an identity LUT leave the image as it
 * was, an inverting LUT inverts it, saturation 0 makes it grey, half the
 * LUT strength lands in between; render.post.grading = basic skips the
 * LUT and off skips the grade; the painterly default warms the image. */
KLY_TEST(render_sky_grading) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 64, H = 48, N = 16 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    plain(r, "full");
    KlyRenderGraph *g = kly_rg_create(rhi);
    uint8_t *ident = lut_strip(N, false), *inv = lut_strip(N, true);
    uint32_t lut_id = kly_renderer_lut_create(r, ident, N), lut_inv = kly_renderer_lut_create(r, inv, N);
    KLY_REQUIRE(lut_id != KLY_BINDLESS_NONE && lut_inv != KLY_BINDLESS_NONE);
    KLY_EXPECT(kly_renderer_lut_create(r, ident, 1) == KLY_BINDLESS_NONE);
    KlySkyDesc d;
    kly_sky_desc_default(&d);
    d.time_of_day = 16.5f;
    KlySkyModel m;
    kly_sky_model(&d, &m);
    KlyRenderView v = sky_view(&m, kly_v3_norm(kly_v3(m.sun_direction.x, 0.25f, m.sun_direction.z)), W, H);
    uint8_t *base = kly_alloc(W * H * 4), *px = kly_alloc(W * H * 4);
    render(rhi, r, g, &v, base); /* no grade */
    shot("grade_none", base, W, H);
    KlyRenderGrade gr;
    kly_render_grade_identity(&gr);
    v.grade = &gr;
    render(rhi, r, g, &v, px);
    KLY_EXPECT(max_diff(base, px, W * H, false) <= 1);
    gr.lut = lut_id;
    gr.lut_size = N;
    render(rhi, r, g, &v, px);
    int id_diff = max_diff(base, px, W * H, false);
    fprintf(stderr, "    identity LUT: largest difference %d\n", id_diff);
    KLY_EXPECT(id_diff <= 2);
    gr.lut = lut_inv;
    render(rhi, r, g, &v, px);
    shot("grade_inverted", px, W, H);
    int inv_diff = max_diff(base, px, W * H, true);
    fprintf(stderr, "    inverting LUT: largest difference %d\n", inv_diff);
    KLY_EXPECT(inv_diff <= 2);
    gr.lut_strength = 0.5f; /* half way: mid grey all over */
    render(rhi, r, g, &v, px);
    for (uint32_t i = 0; i < W * H; i += 37) KLY_EXPECT(abs(px[i * 4 + 1] - 128) <= 2);
    /* basic grading skips the LUT */
    plain(r, "basic");
    gr.lut_strength = 1.0f;
    render(rhi, r, g, &v, px);
    KLY_EXPECT(max_diff(base, px, W * H, false) <= 1);
    /* off skips the grade */
    plain(r, "off");
    gr.lut = KLY_BINDLESS_NONE;
    gr.saturation = 0.0f;
    render(rhi, r, g, &v, px);
    KLY_EXPECT(max_diff(base, px, W * H, false) == 0);
    plain(r, "full");
    render(rhi, r, g, &v, px);
    int sat = 0;
    for (uint32_t i = 0; i < W * H; ++i) {
        int a = abs(px[i * 4] - px[i * 4 + 1]), b = abs(px[i * 4 + 1] - px[i * 4 + 2]);
        sat = a > sat ? a : b > sat ? b : sat;
    }
    KLY_EXPECT(sat <= 1);
    /* the painterly default is warmer than no grade */
    kly_render_grade_default(&gr);
    render(rhi, r, g, &v, px);
    shot("grade_painterly", px, W, H);
    double warm_base = 0, warm = 0;
    for (uint32_t i = 0; i < W * H; ++i) {
        warm_base += (double)base[i * 4] - base[i * 4 + 2];
        warm += (double)px[i * 4] - px[i * 4 + 2];
    }
    KLY_EXPECT(warm > warm_base + 2.0 * W * H);
    kly_renderer_lut_destroy(r, lut_id);
    kly_renderer_lut_destroy(r, lut_inv);
    kly_free(ident);
    kly_free(inv);
    kly_free(base);
    kly_free(px);
    kly_rg_destroy(g);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}
