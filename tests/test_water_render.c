/* Drawing water on the GPU (lavapipe; skipped without a Vulkan device):
 * the ocean reaches the horizon under the sky, foam lines a lake's shore, the
 * view under the surface is fogged with the water's colour, and the
 * renderer tells when the camera is under a surface. KLY_TEST_SHOTS=<dir>
 * keeps the frames as PNG. */
#include "runtime_fixtures.h"
#include "kly/kdl.h"
#include "kly/render.h"
#include "kly/terrain.h"
#include "kly/water_render.h"

#include <math.h>
#include <stb_image_write.h>

static void png_cb(void *ctx, void *data, int size) { fwrite(data, 1, (size_t)size, (FILE *)ctx); }

static void shot(const char *name, const uint8_t *px, uint32_t w, uint32_t h) {
    const char *dir = getenv("KLY_TEST_SHOTS");
    if (!dir || !dir[0]) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.png", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    stbi_write_png_to_func(png_cb, f, (int)w, (int)h, 4, px, (int)w * 4);
    fclose(f);
}

/* World "Sea" (64 x 32 x 64 m cells): one terrain tile at 1 m with a
 * round lake 4 m deep in it (centre 20, 32; its shore slopes over a few
 * metres); beyond the tile there is no ground, so the ocean (level 0)
 * runs to the horizon. */
static void sea_project(const char *root, const char *ocean) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "SeaView" });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Sea", .cell_size = { 64, 32, 64 }, .seed = 3 });
    KlyIVec3 c = kly_iv3(0, 0, 0);
    KlyZoneKey k = 0;
    KLY_CHECK(kly_world_zone_create(w, &c, 1, "Bay", &k));
    kly_project_set_start_zone(p, k);
    if (ocean) {
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        KLY_CHECK(kly_kdl_parse(&doc, kly_str(ocean)));
        kly_world_extras_set(w, "ocean", kly_kdl_child(&doc.root, "ocean"), NULL, 0);
        kly_kdl_free(&doc);
    }
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 33;
    s.height_min = -16;
    s.height_max = 48;
    kly_terrain_settings_to_world(w, &s);
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .world = w, .root = root });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 1.0);
    for (int i = 0; i < 8; ++i)
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_FLATTEN, .radius = 14, .strength = 1, .hardness = 0.4f,
                                                 .target_height = -4 }, 20, 32, NULL);
    KLY_CHECK(kly_terrain_save(t));
    kly_terrain_destroy(t);
    rf_write(root, "worlds/Sea/zones/x+0000.y+0000.z+0000.kzone", "zone \"x+0000.y+0000.z+0000\" world=\"Sea\"\n");
    KLY_CHECK(kly_project_save(p, root));
    kly_project_destroy(p);
}

enum { W = 320, H = 180 };

/* A frame from a camera at pos looking along yaw (degrees about +Y from
 * -Z) and pitch (degrees, up positive). False without a GPU. */
static bool frame(const char *root, KlyVec3 pos, float yaw, float pitch, uint8_t *px) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "", .renderer = true });
    KLY_EXPECT(rt != NULL);
    if (!rt) return false;
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, GPU test skipped\n");
        kly_runtime_destroy(rt);
        return false;
    }
    KlyEntity p = kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Sea", .pos = pos });
    KLY_EXPECT(p);
    if (!p) {
        kly_runtime_destroy(rt);
        return false;
    }
    kly_runtime_settle(rt, 0);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity cam = kly_entity_new(ecs);
    kly_add_id(ecs, cam, kly_pair(KLY_ID(InZone), kly_target(ecs, p, KLY_ID(InZone), 0)));
    KlyQuat q = kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), yaw * KLY_PI / 180.0f),
                             kly_quat_axis_angle(kly_v3(1, 0, 0), pitch * KLY_PI / 180.0f));
    kly_set(ecs, cam, KlyTransform, { pos, q, { 1, 1, 1 } });
    kly_entity_set_name(ecs, cam, "sea_cam");
    kly_set(ecs, cam, KlyCamera, { 60.0f, 0.1f, 3000.0f });
    kly_runtime_view_follow_camera(rt, 0, "sea_cam");
    kly_runtime_run_ticks(rt, 10);
    for (int f = 0; f < 3; ++f) { /* TAA history settles */
        kly_runtime_tick(rt);
        kly_runtime_wait_resident(rt);
        bool ok = kly_runtime_render_offscreen(rt, W, H, px);
        KLY_EXPECT(ok);
        if (!ok) break;
    }
    kly_runtime_destroy(rt);
    return true;
}

static void mean_rgb(const uint8_t *px, uint32_t y0, uint32_t y1, double out[3]) {
    out[0] = out[1] = out[2] = 0;
    for (uint32_t y = y0; y < y1; ++y)
        for (uint32_t x = 0; x < W; ++x)
            for (int c = 0; c < 3; ++c) out[c] += px[((size_t)y * W + x) * 4 + c];
    double n = (double)(y1 - y0) * W;
    for (int c = 0; c < 3; ++c) out[c] /= n;
}

static float lum(const uint8_t *p) { return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]; }

/* Pixels of a lighter than the same pixel of b by more than `by` (8-bit
 * luminance), and the brightest and mean luminance of each, for notes. */
static uint32_t lighter(const uint8_t *a, const uint8_t *b, float by) {
    uint32_t n = 0;
    double ma = 0, mb = 0;
    float xa = 0, xb = 0;
    for (size_t i = 0; i < (size_t)W * H; ++i) {
        float la = lum(&a[i * 4]), lb = lum(&b[i * 4]);
        n += la - lb > by;
        ma += la, mb += lb;
        xa = fmaxf(xa, la), xb = fmaxf(xb, lb);
    }
    fprintf(stderr, "    note: luminance mean %.1f / %.1f, max %.0f / %.0f; %u pixels lighter by %.0f\n", ma / (W * H),
            mb / (W * H), xa, xb, n, by);
    return n;
}

#define OCEAN "ocean level=0.0 wave_scale=1.0 { look clarity=6.0 foam=0.6 shore_foam=1.2 refraction=0.5 ripples=0.5; }\n"
#define OCEAN_NO_FOAM "ocean level=0.0 wave_scale=1.0 { look clarity=6.0 foam=0.0 shore_foam=0.0 refraction=0.5 ripples=0.5; }\n"

/* Looking out to sea from 3 m up: sky above the horizon, water below,
 * and the water's colour is the sea's (bluer than red), meeting the sky
 * without a gap. */
KLY_TEST(water_render_ocean_reaches_the_horizon) {
    char root[512];
    sea_project(rf_dir("water-horizon", root, sizeof root), OCEAN);
    uint8_t *px = kly_alloc(W * H * 4);
    if (!frame(root, kly_v3(60, 3, 32), -90.0f, 0.0f, px)) { /* towards +X: open sea past the tile */
        kly_free(px);
        return;
    }
    shot("water_horizon", px, W, H);
    double sky[3], sea[3];
    mean_rgb(px, 0, H / 3, sky);
    mean_rgb(px, H * 2 / 3, H, sea);
    KLY_EXPECT(sea[2] > sea[0]);                                   /* blue-green water */
    KLY_EXPECT(fabs(sky[0] - sea[0]) + fabs(sky[1] - sea[1]) + fabs(sky[2] - sea[2]) > 20); /* not the sky */
    /* no gap at the horizon: the rows round it stay close to the sky and the far sea */
    double row[3];
    mean_rgb(px, H / 2 + 2, H / 2 + 4, row);
    KLY_EXPECT(row[0] + row[1] + row[2] > 30);
    kly_free(px);
}

/* The lake's shore: the same view with and without foam (the same
 * waves); with it, a band of pixels along the waterline is much lighter. */
KLY_TEST(water_render_foam_lines_the_beach) {
    char root[512], root2[512];
    sea_project(rf_dir("water-foam", root, sizeof root), OCEAN);
    sea_project(rf_dir("water-nofoam", root2, sizeof root2), OCEAN_NO_FOAM);
    uint8_t *a = kly_alloc(W * H * 4), *b = kly_alloc(W * H * 4);
    /* from the lake's south bank, looking north over it, down a little */
    if (!frame(root, kly_v3(20, 5, 52), 0.0f, -18.0f, a)) {
        kly_free(a);
        kly_free(b);
        return;
    }
    KLY_REQUIRE(frame(root2, kly_v3(20, 5, 52), 0.0f, -18.0f, b));
    shot("water_foam", a, W, H);
    shot("water_nofoam", b, W, H);
    uint32_t foam = lighter(a, b, 25.0f), back = lighter(b, a, 25.0f);
    KLY_EXPECT(foam > 50);    /* the shore's foam */
    KLY_EXPECT(foam > back * 4); /* not just the frames differing */
    kly_free(a);
    kly_free(b);
}

/* Under the sea: the view is the water's colour, much darker and greener
 * than the sky. */
KLY_TEST(water_render_underwater_fog) {
    char root[512];
    sea_project(rf_dir("water-under", root, sizeof root), OCEAN);
    uint8_t *px = kly_alloc(W * H * 4);
    if (!frame(root, kly_v3(20, -2, 32), 0.0f, 0.0f, px)) { /* in the lake */
        kly_free(px);
        return;
    }
    shot("water_underwater", px, W, H);
    double all[3];
    mean_rgb(px, 0, H, all);
    KLY_EXPECT(all[0] < all[1] && all[0] < all[2]); /* little red under water */
    KLY_EXPECT(all[0] + all[1] + all[2] < 400);
    kly_free(px);
}

/* The renderer on its own: underwater from the camera's position, the
 * ocean's waves included, and from inside a volume. */
KLY_TEST(water_render_view_underwater) {
    KlyWaterView v = { .camera = { 0, -1, 0 }, .ocean = true, .ocean_level = 0 };
    KLY_EXPECT(kly_water_view_underwater(&v, NULL));
    v.camera.y = 5;
    KLY_EXPECT(!kly_water_view_underwater(&v, NULL));
    KlyWaterBodyView b = { .center = { 0, 1, 0 }, .half_x = 2, .half_z = 2, .depth = 2 }; /* camera 1 m under its top */
    v.bodies = &b;
    v.body_count = 1;
    KlyWaterLook l;
    KLY_EXPECT(kly_water_view_underwater(&v, &l));
    b.center.x = 5; /* beside it */
    KLY_EXPECT(!kly_water_view_underwater(&v, NULL));
}
