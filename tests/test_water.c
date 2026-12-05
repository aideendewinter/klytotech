/* Water and wind as pure functions: the wind field (its mean, gusts and
 * weather), the ocean's waves (their spectrum, the Gerstner surface and
 * its sampling), the `wind` and `ocean` nodes, water volumes' defaults,
 * buoyancy (a box floats at the draft its density gives, a dense box
 * sinks, a tilted hull is turned back level) and determinism across
 * worker counts. */
#include "kly_test.h"
#include "kly/job.h"
#include "kly/kdl.h"
#include "kly/mem.h"
#include "kly/water.h"

#include <math.h>
#include <string.h>

static bool v3_same(KlyVec3 a, KlyVec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

/* ---- wind ---- */

KLY_TEST(water_wind_defaults_and_mean) {
    KlyWindDesc w;
    kly_wind_default(&w);
    KLY_EXPECT_NEAR(w.speed, 5.0, 1e-6);
    KLY_EXPECT_NEAR(w.direction, 30.0, 1e-6);
    KlyVec3 m = kly_wind_mean(&w);
    KLY_EXPECT_NEAR(m.x, 5.0 * cos(30.0 * KLY_PI / 180.0), 1e-5);
    KLY_EXPECT_NEAR(m.z, 5.0 * sin(30.0 * KLY_PI / 180.0), 1e-5);
    KLY_EXPECT_NEAR(m.y, 0.0, 0.0);
    /* 90 degrees blows towards +Z */
    w.direction = 90;
    m = kly_wind_mean(&w);
    KLY_EXPECT_NEAR(m.x, 0.0, 1e-5);
    KLY_EXPECT_NEAR(m.z, 5.0, 1e-5);
}

/* Gusts and weather stay within their bounds, change over space and time,
 * and still air is still. */
KLY_TEST(water_wind_gusts_and_weather_are_bounded) {
    KlyWindDesc w;
    kly_wind_default(&w);
    w.speed = 10;
    double lo = 1e9, hi = 0, turn = 0;
    bool varies = false;
    KlyVec3 first = kly_wind_at(&w, 0, 0, 0);
    for (int i = 0; i < 400; ++i) {
        double t = i * 7.3, x = i * 11.0 - 2000.0, z = i * -5.0;
        KlyVec3 v = kly_wind_at(&w, t, x, z);
        double s = sqrt((double)v.x * v.x + (double)v.z * v.z);
        lo = fmin(lo, s), hi = fmax(hi, s);
        double a = atan2(v.z, v.x) * 180.0 / KLY_PI - 30.0;
        turn = fmax(turn, fabs(a));
        varies |= fabsf(v.x - first.x) > 0.1f;
        KLY_EXPECT(v.y == 0.0f);
    }
    KLY_EXPECT(varies);
    /* speed: the weather (+-30%) times the gusts (1 + 0.35 * 1.6 * n, |n| <= 1) */
    KLY_EXPECT(lo >= 0.0 && hi <= 10.0 * 1.3 * (1.0 + 0.35 * 1.6) + 1e-3);
    KLY_EXPECT(turn <= 20.0 + 1e-3); /* veer */
    w.speed = 0;
    KlyVec3 still = kly_wind_at(&w, 123.0, 45.0, 6.0);
    KLY_EXPECT(still.x == 0.0f && still.z == 0.0f);
    /* the weather alone is the same everywhere */
    w.speed = 6;
    KlyVec3 a = kly_wind_weather(&w, 300.0);
    KlyVec3 b = kly_wind_weather(&w, 300.0);
    KLY_EXPECT(memcmp(&a, &b, sizeof a) == 0);
}

KLY_TEST(water_wind_kdl_round_trip) {
    KlyWindDesc w, r;
    kly_wind_read(NULL, &w);
    KlyWindDesc d;
    kly_wind_default(&d);
    KLY_EXPECT(memcmp(&w, &d, sizeof w) == 0);
    w.speed = 12.5f, w.direction = -45.0f, w.gusts = 0.1f, w.gust_size = 77.0f, w.variation = 0.05f, w.veer = 3.0f;
    w.period = 1234.0f, w.seed = 99;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *n = kly_wind_write(&w, &doc, NULL);
    KLY_REQUIRE(n);
    kly_wind_read(n, &r);
    KLY_EXPECT(r.speed == w.speed && r.direction == w.direction && r.gusts == w.gusts && r.gust_size == w.gust_size);
    KLY_EXPECT(r.variation == w.variation && r.veer == w.veer && r.period == w.period && r.seed == w.seed);
    kly_kdl_free(&doc);
}

/* ---- the ocean ---- */

KLY_TEST(water_ocean_kdl_round_trip) {
    KlyOceanDesc o, r;
    kly_ocean_read(NULL, &o);
    KLY_EXPECT(!o.enabled);
    o.enabled = true, o.level = -3.25, o.tides = false, o.tide_x = 100.5, o.tide_z = -7;
    o.wave_scale = 1.5f, o.wave_length = 80, o.choppiness = 0.3f, o.spread = 20, o.wave_count = 5, o.seed = 7;
    o.density = 1000;
    o.look.clarity = 9, o.look.foam = 0.2f, o.look.shore_foam = 2, o.look.refraction = 0.1f, o.look.ripples = 0.9f;
    o.look.shallow_color = kly_v3(0.2f, 0.3f, 0.4f), o.look.deep_color = kly_v3(0.01f, 0.02f, 0.03f);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *n = kly_ocean_write(&o, &doc, NULL);
    KLY_REQUIRE(n);
    kly_ocean_read(n, &r);
    KLY_EXPECT(r.enabled && r.level == o.level && !r.tides && r.tide_x == o.tide_x && r.tide_z == o.tide_z);
    KLY_EXPECT(r.wave_scale == o.wave_scale && r.wave_length == o.wave_length && r.choppiness == o.choppiness);
    KLY_EXPECT(r.spread == o.spread && r.wave_count == o.wave_count && r.seed == o.seed && r.density == o.density);
    KLY_EXPECT(r.look.clarity == o.look.clarity && r.look.foam == o.look.foam && r.look.shore_foam == o.look.shore_foam);
    KLY_EXPECT(r.look.refraction == o.look.refraction && r.look.ripples == o.look.ripples);
    KLY_EXPECT(v3_same(r.look.shallow_color, o.look.shallow_color) && v3_same(r.look.deep_color, o.look.deep_color));
    /* turned off: the settings stay */
    o.enabled = false;
    kly_kdl_free(&doc);
    kly_kdl_init(&doc);
    n = kly_ocean_write(&o, &doc, NULL);
    kly_ocean_read(n, &r);
    KLY_EXPECT(!r.enabled && r.level == o.level && r.seed == o.seed);
    kly_kdl_free(&doc);
}

/* The spectrum: the longest wave from the wind (a fully developed sea),
 * the significant height about a 39th of it, shorter waves after it, and
 * nothing that folds over. */
KLY_TEST(water_waves_follow_the_wind) {
    KlyOceanDesc o;
    kly_ocean_default(&o);
    KlyWindDesc w;
    kly_wind_default(&w);
    w.speed = 10;
    KlyWaveSet ws;
    kly_ocean_waves(&o, &w, &ws);
    KLY_REQUIRE(ws.count == 8);
    double peak = 2.0 * KLY_PI * 100.0 / (0.877 * 0.877 * 9.81);
    KLY_EXPECT_NEAR(2.0 * KLY_PI / ws.waves[0].k, peak, 0.01 * peak);
    KLY_EXPECT_NEAR(ws.height, 0.0257 * peak, 1e-3);
    double sum2 = 0, fold = 0;
    for (uint32_t i = 0; i < ws.count; ++i) {
        const KlyWave *v = &ws.waves[i];
        if (i) KLY_EXPECT(v->k > ws.waves[i - 1].k);
        KLY_EXPECT_NEAR(v->omega * v->omega, 9.81 * v->k, 1e-3 * 9.81 * v->k); /* deep water */
        KLY_EXPECT_NEAR(v->dir_x * v->dir_x + v->dir_z * v->dir_z, 1.0, 1e-5);
        sum2 += (double)v->amplitude * v->amplitude;
        fold += (double)v->steepness * v->k * v->amplitude;
    }
    KLY_EXPECT_NEAR(4.0 * sqrt(sum2 * 0.5), ws.height, 1e-3);
    KLY_EXPECT(fold <= 1.0 + 1e-5);
    /* a stronger wind: longer, higher waves; no wave height: flat */
    KlyWaveSet strong;
    w.speed = 15;
    kly_ocean_waves(&o, &w, &strong);
    KLY_EXPECT(strong.height > ws.height * 2.0f);
    o.wave_scale = 0;
    kly_ocean_waves(&o, &w, &strong);
    KLY_EXPECT(strong.height == 0.0f);
    KLY_EXPECT(kly_waves_height(&strong, 10.0, 3.0, 4.0) == 0.0f);
}

/* Sampling: the height kly_waves_height gives, a unit normal, a crest
 * that lands where it was asked for, and orbits that move with time. */
KLY_TEST(water_waves_sample_the_gerstner_surface) {
    KlyOceanDesc o;
    kly_ocean_default(&o);
    o.choppiness = 0.8f;
    KlyWindDesc w;
    kly_wind_default(&w);
    w.speed = 8;
    KlyWaveSet ws;
    kly_ocean_waves(&o, &w, &ws);
    double above = 0;
    for (int i = 0; i < 200; ++i) {
        double t = i * 0.37, x = i * 3.1 - 50000.0, z = i * -1.7 + 20000.0;
        KlyWaterSample s;
        kly_waves_sample(&ws, t, x, z, &s);
        KLY_EXPECT(s.height == kly_waves_height(&ws, t, x, z));
        KLY_EXPECT_NEAR(kly_v3_len(s.normal), 1.0, 1e-4);
        KLY_EXPECT(s.normal.y > 0.3f);
        KLY_EXPECT(fabsf(s.height) <= ws.max_height + 1e-4f);
        KLY_EXPECT(s.crest >= 0 && s.crest <= 1);
        above += s.height;
        /* the undisplaced point found for (x, z) is displaced back onto it:
         * the height there is the Gerstner surface's (checked by a
         * neighbour lying on the same surface) */
        KlyWaterSample n;
        kly_waves_sample(&ws, t, x + 0.01, z, &n);
        KLY_EXPECT(fabsf(n.height - s.height) < 0.05f);
    }
    /* the mean is near the level */
    KLY_EXPECT(fabs(above / 200.0) < ws.height);
    /* time moves the waves */
    KLY_EXPECT(kly_waves_height(&ws, 0.0, 10, 10) != kly_waves_height(&ws, 1.0, 10, 10));
}

/* The same desc gives the same wave set (its digest pinned against itself
 * across calls and seeds that differ). */
KLY_TEST(water_waves_are_seeded) {
    KlyOceanDesc o;
    kly_ocean_default(&o);
    KlyWindDesc w;
    kly_wind_default(&w);
    KlyWaveSet a, b;
    kly_ocean_waves(&o, &w, &a);
    kly_ocean_waves(&o, &w, &b);
    KLY_EXPECT_EQ_U64(kly_waves_hash(&a), kly_waves_hash(&b));
    o.seed = 2;
    kly_ocean_waves(&o, &w, &b);
    KLY_EXPECT(kly_waves_hash(&a) != kly_waves_hash(&b));
}

/* ---- determinism across workers ---- */

typedef struct WaterJob {
    const KlyWaveSet *ws;
    const KlyWindDesc *wind;
    uint64_t *out;
} WaterJob;

static void water_one(const WaterJob *j, uint32_t i) {
    KlyWaterSample s;
    double t = i * 0.25 + 1e5, x = i * 17.0 - 3e5, z = i * -9.0 + 4e4;
    kly_waves_sample(j->ws, t, x, z, &s);
    KlyVec3 v = kly_wind_at(j->wind, t, x, z);
    uint64_t h = kly_hash_bytes(&s, sizeof s, i);
    j->out[i] = kly_hash_bytes(&v, sizeof v, h);
}

static void water_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    (void)chunk;
    for (uint32_t i = begin; i < end; ++i) water_one(ctx, i);
}

KLY_TEST(water_deterministic_across_workers) {
    enum { N = 1024 };
    KlyOceanDesc o;
    kly_ocean_default(&o);
    KlyWindDesc w;
    kly_wind_default(&w);
    KlyWaveSet ws;
    kly_ocean_waves(&o, &w, &ws);
    uint64_t *h1 = kly_alloc(sizeof(uint64_t) * N), *h4 = kly_alloc(sizeof(uint64_t) * N);
    WaterJob j1 = { &ws, &w, h1 }, j4 = { &ws, &w, h4 };
    for (uint32_t i = 0; i < N; ++i) water_one(&j1, i);
    KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "water" });
    kly_job_parallel_for(js, N, 8, water_chunk, &j4);
    kly_jobs_destroy(js);
    KLY_EXPECT(memcmp(h1, h4, sizeof(uint64_t) * N) == 0);
    kly_free(h1);
    kly_free(h4);
}

/* ---- volumes ---- */

KLY_TEST(water_volume_look_defaults) {
    KlyWater w = { .half_extents = { 5, 1, 5 } };
    KlyWaterLook l;
    kly_water_volume_look(&w, &l);
    KLY_EXPECT(l.clarity > 0 && l.shallow_color.y > 0 && l.deep_color.z > 0);
    KLY_EXPECT_NEAR(kly_water_volume_density(&w), 1000.0, 0.0);
    w.clarity = 2, w.density = 1025, w.shallow_color = kly_v3(0.5f, 0.4f, 0.3f);
    kly_water_volume_look(&w, &l);
    KLY_EXPECT(l.clarity == 2.0f && v3_same(l.shallow_color, w.shallow_color));
    KLY_EXPECT_NEAR(kly_water_volume_density(&w), 1025.0, 0.0);
}

/* ---- buoyancy ---- */

typedef struct FlatWater {
    float level, density;
} FlatWater;

static bool flat_water(void *user, KlyVec3 p, float *surface, KlyVec3 *velocity, float *density) {
    const FlatWater *f = user;
    (void)p;
    *surface = f->level;
    *velocity = kly_v3(0, 0, 0);
    *density = f->density;
    return true;
}

static KlyBuoyancyBody box_body(float y, float mass) {
    return (KlyBuoyancyBody){ .position = kly_v3(0, y, 0), .rotation = kly_quat_identity(), .half = kly_v3(0.5f, 0.5f, 0.5f),
                              .shape = KLY_BUOYANCY_BOX, .volume = 1.0f, .mass = mass };
}

/* A 1 m cube of 500 kg in fresh water floats half under: at that draft
 * the water carries its weight exactly; deeper it pushes up harder,
 * shallower less. */
KLY_TEST(water_buoyancy_box_floats_at_its_draft) {
    FlatWater fw = { 0.0f, 1000.0f };
    KlyVec3 g = kly_v3(0, -9.81f, 0);
    KlyBuoyancyResult r;
    KlyBuoyancyBody b = box_body(0.0f, 500.0f); /* centre on the surface: half under */
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT_NEAR(r.submerged, 0.5, 1e-5);
    KLY_EXPECT_NEAR(r.force.y, 500.0 * 9.81, 0.5);
    KLY_EXPECT_NEAR(r.displaced, 500.0, 0.05);
    KLY_EXPECT_NEAR(r.force.x, 0.0, 1e-3);
    KLY_EXPECT_NEAR(kly_v3_len(r.torque), 0.0, 1e-2);
    b.position.y = 0.2f;
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT_NEAR(r.submerged, 0.3, 1e-4);
    KLY_EXPECT(r.force.y < 500.0f * 9.81f);
    b.position.y = -0.2f;
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT_NEAR(r.submerged, 0.7, 1e-4);
    KLY_EXPECT(r.force.y > 500.0f * 9.81f);
    /* out of the water: nothing */
    b.position.y = 2.0f;
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT(r.submerged == 0.0f && r.force.y == 0.0f);
}

/* A box denser than the water: even fully under, its weight wins. */
KLY_TEST(water_buoyancy_dense_box_sinks) {
    FlatWater fw = { 0.0f, 1000.0f };
    KlyVec3 g = kly_v3(0, -9.81f, 0);
    KlyBuoyancyBody b = box_body(-3.0f, 2500.0f); /* stone */
    KlyBuoyancyResult r;
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT_NEAR(r.submerged, 1.0, 1e-6);
    KLY_EXPECT_NEAR(r.force.y, 1000.0 * 9.81, 0.5);
    KLY_EXPECT(r.force.y < 2500.0f * 9.81f);
    /* sinking, the drag slows it */
    b.linear_velocity = kly_v3(0, -2, 0);
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT(r.force.y > 1000.0f * 9.81f);
}

/* A flat hull (4 x 0.5 x 1.6 m) rolled 10 degrees: the side pushed under
 * displaces more, so the torque turns it back level; level, there is none. */
KLY_TEST(water_buoyancy_hull_turns_back_level) {
    FlatWater fw = { 0.0f, 1000.0f };
    KlyVec3 g = kly_v3(0, -9.81f, 0);
    KlyBuoyancyBody b = { .position = kly_v3(0, 0.05f, 0), .rotation = kly_quat_identity(), .half = kly_v3(2.0f, 0.25f, 0.8f),
                          .shape = KLY_BUOYANCY_BOX, .volume = 3.2f, .mass = 900.0f, .resolution = 8 };
    KlyBuoyancyResult r;
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT(kly_v3_len(r.torque) < 1.0f);
    /* rolled about +X: +Z side down */
    b.rotation = kly_quat_axis_angle(kly_v3(1, 0, 0), 10.0f * KLY_PI / 180.0f);
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT(r.torque.x < -10.0f); /* back about -X */
    b.rotation = kly_quat_axis_angle(kly_v3(1, 0, 0), -10.0f * KLY_PI / 180.0f);
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT(r.torque.x > 10.0f);
    /* pitched about +Z */
    b.rotation = kly_quat_axis_angle(kly_v3(0, 0, 1), 5.0f * KLY_PI / 180.0f);
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT(r.torque.z < -10.0f);
    /* spinning in the water is damped */
    b.rotation = kly_quat_identity();
    b.angular_velocity = kly_v3(0, 2, 0);
    kly_buoyancy_compute(&b, g, flat_water, &fw, &r);
    KLY_EXPECT(r.torque.y < 0.0f);
}

/* A sphere keeps only its inside cells; its volume is shared by them. */
KLY_TEST(water_buoyancy_sphere_half_under) {
    FlatWater fw = { 0.0f, 1000.0f };
    KlyBuoyancyBody b = { .position = kly_v3(0, 0, 0), .rotation = kly_quat_identity(), .half = kly_v3(1, 1, 1),
                          .shape = KLY_BUOYANCY_SPHERE, .radius = 1, .volume = 4.18879f, .mass = 1000, .resolution = 8 };
    KlyBuoyancyResult r;
    kly_buoyancy_compute(&b, kly_v3(0, -9.81f, 0), flat_water, &fw, &r);
    KLY_EXPECT_NEAR(r.submerged, 0.5, 0.02);
    KLY_EXPECT_NEAR(r.force.y, 0.5 * 4.18879 * 1000 * 9.81, 0.02 * 4.18879 * 1000 * 9.81);
}
