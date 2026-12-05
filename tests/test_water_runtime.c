/* Water in a running game: bodies with KlyBuoyancy float at their draft,
 * sink when dense and settle level; the player swims in deep water and
 * walks in shallow; the sea level follows the celestial tide, flooding a
 * shore at high tide; water volumes answer queries inside their box; live
 * edits change the sea from the next tick; and the whole simulation is the
 * same with one worker or several. */
#include "runtime_fixtures.h"
#include "runtime/runtime_internal.h"
#include "kly/celestial.h"
#include "kly/kdl.h"
#include "kly/water.h"

#include <math.h>

#define CRATE_GUID 0x5741000000000001ull
#define STONE_GUID 0x5741000000000002ull
#define HULL_GUID 0x5741000000000003ull
#define POOL_GUID 0x5741000000000004ull

/* World "Sea" (128 x 64 x 128 m cells): a seabed at y = -6, a beach
 * sloping up 12 degrees towards +X out of the water (the waterline near
 * x = 112) onto a level shore 0.82 m up (x = 115.5 to the zone's edge), a light crate, a stone, a flat hull
 * rolled 15 degrees and a 6 x 6 m pool (a KlyWater volume, top at 3) on a
 * stand by the shore. The ocean's level is 0; `ocean_props` and `extra`
 * (more extras nodes) shape it. */
static void sea_project(const char *root, const char *ocean_props, bool celestial) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Sea" });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Sea", .seed = 3 });
    KlyIVec3 c = kly_iv3(0, 0, 0);
    KlyZoneKey k = 0;
    KLY_CHECK(kly_world_zone_create(w, &c, 1, "Bay", &k));
    kly_project_set_start_zone(p, k);
    char text[1024];
    snprintf(text, sizeof text, "wind speed=8.0 direction=0.0 seed=4\nocean level=0.0 %s\n", ocean_props);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KLY_CHECK(kly_kdl_parse(&doc, kly_str(text)));
    kly_world_extras_set(w, "wind", kly_kdl_child(&doc.root, "wind"), NULL, 0);
    kly_world_extras_set(w, "ocean", kly_kdl_child(&doc.root, "ocean"), NULL, 0);
    kly_kdl_free(&doc);
    if (celestial) {
        /* Earth's tides, an hour of sky per second of game */
        KlyCelestialDesc cd;
        kly_celestial_earth(&cd, 48.0, -4.0, 2030, 3, 1, 0.0);
        cd.rate = 3600.0f;
        cd.tides.amplitude = cd.tides.amplitude > 0 ? cd.tides.amplitude : 1.0f;
        kly_kdl_init(&doc);
        KlyKdlNode *env = kly_kdl_add(&doc, NULL, "environment");
        kly_celestial_write(&cd, &doc, env);
        kly_world_extras_set(w, "environment", env, NULL, 0);
        kly_kdl_free(&doc);
    }
    char zone[4096];
    snprintf(zone, sizeof zone,
             "zone \"x+0000.y+0000.z+0000\" world=\"Sea\"\n"
             "entity 9001 {\n"
             "    KlyTransform { pos 64.0 -6.5 64.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=1 { half_extents 64.0 0.5 64.0 }\n"
             "}\n"
             "entity 9002 {\n"
             "    KlyTransform { pos 100.0 -3.0 64.0; rot 0.0 0.0 0.10452846 0.99452190; scale 1.0 1.0 1.0 }\n"
             "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=1 { half_extents 16.0 0.5 64.0 }\n"
             "}\n"
             "entity 9003 {\n"
             "    KlyTransform { pos 121.75 0.32 64.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
             "    KlyCollider type=1 { half_extents 6.25 0.5 64.0 }\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 40.0 2.0 40.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyRigidBody motion=2 mass=500.0 friction=0.5 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0\n"
             "    KlyCollider type=1 { half_extents 0.5 0.5 0.5 }\n"
             "    KlyBuoyancy\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 50.0 2.0 40.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyRigidBody motion=2 mass=2500.0 friction=0.5 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0\n"
             "    KlyCollider type=1 { half_extents 0.5 0.5 0.5 }\n"
             "    KlyBuoyancy\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 30.0 1.0 70.0; rot 0.13052619 0.0 0.0 0.99144486; scale 1.0 1.0 1.0 }\n"
             "    KlyRigidBody motion=2 mass=900.0 friction=0.5 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0\n"
             "    KlyCollider type=1 { half_extents 2.0 0.25 0.8 }\n"
             "    KlyBuoyancy resolution=8\n"
             "}\n"
             "entity %llu {\n"
             "    KlyTransform { pos 110.0 2.0 20.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
             "    KlyWater density=1000.0 { half_extents 3.0 1.0 3.0 }\n"
             "}\n",
             (unsigned long long)CRATE_GUID, (unsigned long long)STONE_GUID, (unsigned long long)HULL_GUID,
             (unsigned long long)POOL_GUID);
    KLY_CHECK(kly_project_save(p, root));
    kly_project_destroy(p);
    rf_write(root, "worlds/Sea/zones/x+0000.y+0000.z+0000.kzone", zone); /* after the save, which writes the empty zone */
}

/* A runtime with no game started: a test that spawns its own player. */
static KlyRuntime *sea_runtime_bare(const char *root, uint32_t workers) {
    return kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = "" });
}

/* A new game in the bay, its zones streamed in (the player's view wants them). */
static KlyRuntime *sea_runtime(const char *root, uint32_t workers) {
    KlyRuntime *rt = sea_runtime_bare(root, workers);
    if (rt && (!kly_runtime_new_game(rt) || !kly_runtime_settle(rt, 0))) {
        kly_runtime_destroy(rt);
        return NULL;
    }
    return rt;
}

static const KlyTransform *tr(KlyRuntime *rt, uint64_t guid) {
    KlyEntity e = rf_by_guid(rt, guid);
    return e ? kly_get(kly_runtime_ecs(rt), e, KlyTransform) : NULL;
}

/* A flat sea: the crate floats half under (500 kg in a 1 m3 box), the
 * stone lies on the seabed, the hull rights itself and floats level. */
KLY_TEST(water_runtime_bodies_float_sink_and_settle) {
    char root[512];
    sea_project(rf_dir("water-float", root, sizeof root), "wave_scale=0.0 density=1000.0", false);
    KlyRuntime *rt = sea_runtime(root, 2);
    KLY_REQUIRE(rt);
    kly_runtime_run_ticks(rt, 900); /* 15 s */
    KlyEcs *ecs = kly_runtime_ecs(rt);
    const KlyTransform *crate = tr(rt, CRATE_GUID), *stone = tr(rt, STONE_GUID), *hull = tr(rt, HULL_GUID);
    KLY_REQUIRE(crate && stone && hull);
    KLY_EXPECT_NEAR(crate->pos.y, 0.0, 0.08);
    const KlyBuoyancy *cb = kly_get(ecs, rf_by_guid(rt, CRATE_GUID), KlyBuoyancy);
    KLY_REQUIRE(cb);
    KLY_EXPECT_NEAR(cb->submerged, 0.5, 0.08);
    KLY_EXPECT_NEAR(stone->pos.y, -5.5, 0.05); /* on the seabed */
    KLY_EXPECT_NEAR(kly_get(ecs, rf_by_guid(rt, STONE_GUID), KlyBuoyancy)->submerged, 1.0, 1e-3);
    /* the hull: 900 kg in 3.2 m3 floats 0.14 m deep, level */
    KlyVec3 up = kly_quat_rotate(hull->rot, kly_v3(0, 1, 0));
    KLY_EXPECT(up.y > cosf(2.0f * KLY_PI / 180.0f));
    KLY_EXPECT_NEAR(hull->pos.y, 0.25 - 900.0 / (1000.0 * 4.0 * 1.6), 0.05);
    kly_runtime_destroy(rt);
}

/* With waves: bodies bob (their height changes) and the simulation is the
 * same bits with one worker and with four. */
static void run_waves(const char *root, uint32_t workers, uint64_t *hash, KlyVec3 *crate, KlyQuat *hull, float *span) {
    KlyRuntime *rt = sea_runtime(root, workers);
    KLY_REQUIRE(rt);
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < 600; ++i) {
        kly_runtime_tick(rt);
        if (i >= 300) {
            float y = tr(rt, CRATE_GUID)->pos.y;
            lo = fminf(lo, y), hi = fmaxf(hi, y);
        }
    }
    *hash = kly_ecs_state_hash(kly_runtime_ecs(rt));
    *crate = tr(rt, CRATE_GUID)->pos;
    *hull = tr(rt, HULL_GUID)->rot;
    *span = hi - lo;
    kly_runtime_destroy(rt);
}

KLY_TEST(water_runtime_waves_deterministic_across_workers) {
    char root[512];
    sea_project(rf_dir("water-det", root, sizeof root), "wave_scale=1.0 choppiness=0.6 waves=8 seed=5", false);
    uint64_t h1, h4;
    KlyVec3 c1, c4;
    KlyQuat q1, q4;
    float s1, s4;
    run_waves(root, 1, &h1, &c1, &q1, &s1);
    run_waves(root, 4, &h4, &c4, &q4, &s4);
    KLY_EXPECT_EQ_U64(h1, h4);
    KLY_EXPECT(memcmp(&c1, &c4, sizeof c1) == 0);
    KLY_EXPECT(memcmp(&q1, &q4, sizeof q1) == 0);
    KLY_EXPECT(s1 > 0.1f); /* an 8 m/s wind's waves lift it and drop it */
    /* and again: the same run */
    uint64_t h1b;
    KlyVec3 c1b;
    KlyQuat q1b;
    float s1b;
    run_waves(root, 1, &h1b, &c1b, &q1b, &s1b);
    KLY_EXPECT_EQ_U64(h1, h1b);
}

/* The player swims in deep water (floating near the surface, not on the
 * seabed 6 m down) and walks on the shore. */
KLY_TEST(water_runtime_player_swims_in_deep_water) {
    char root[512];
    sea_project(rf_dir("water-swim", root, sizeof root), "wave_scale=0.0", false);
    KlyRuntime *rt = sea_runtime_bare(root, 2);
    KLY_REQUIRE(rt);
    KlyEntity p = kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Sea", .pos = kly_v3(64, 1, 64), .walk = true });
    KLY_REQUIRE(p);
    kly_runtime_settle(rt, 0);
    kly_runtime_run_ticks(rt, 300);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    float y = kly_get(ecs, p, KlyTransform)->pos.y;
    /* feet 0.75 x 1.8 m under the surface */
    KLY_EXPECT_NEAR(y, -1.35, 0.15);
    KlyWorld *w = kly_runtime_world(rt, "Sea");
    KlyWaterInfo wi;
    KLY_EXPECT(kly_runtime_water_at(rt, w, kly_dv3(64, y, 64), &wi));
    KLY_EXPECT(wi.kind == KLY_WATER_OCEAN && wi.in_water);
    /* swim to the beach and walk out (3 m/s swimming, then walking up the
     * slope): D is let go once the player stands on the shore, out of the
     * water (20 s at most) */
    rf_key(rt, KLY_KEY_D, true);
    for (int i = 0; i < 60 * 20; ++i) {
        kly_runtime_tick(rt);
        const KlyTransform *now = kly_get(ecs, p, KlyTransform);
        if (now->pos.x > 116.5f && kly_get(ecs, p, KlyCharacterBody)->ground == KLY_GROUND_ON_GROUND) break;
    }
    rf_key(rt, KLY_KEY_D, false);
    kly_runtime_run_ticks(rt, 30);
    const KlyTransform *t = kly_get(ecs, p, KlyTransform);
    fprintf(stderr, "    note: after the swim, at %.2f %.2f %.2f, ground %d\n", t->pos.x, t->pos.y, t->pos.z,
            (int)kly_get(ecs, p, KlyCharacterBody)->ground);
    KLY_EXPECT(t->pos.x > 110.0f);
    KLY_EXPECT(kly_runtime_water_at(rt, w, kly_dv3(t->pos.x, t->pos.y, t->pos.z), &wi));
    KLY_EXPECT(wi.depth < 0.65f * 1.8f); /* wading or dry: walking */
    KLY_EXPECT_EQ_INT(kly_get(ecs, p, KlyCharacterBody)->ground, KLY_GROUND_ON_GROUND);
    kly_runtime_destroy(rt);
}

/* The sea level is the ocean's level plus the celestial tide at tide_at,
 * the same number the celestial module gives; over a day it rises and
 * falls, and a point on the shore between low and high water floods and
 * dries. */
KLY_TEST(water_runtime_tide_floods_the_shore) {
    char root[512];
    sea_project(rf_dir("water-tide", root, sizeof root), "wave_scale=0.0 { tide_at 64.0 64.0; }", true);
    KlyRuntime *rt = sea_runtime(root, 2);
    KLY_REQUIRE(rt);
    KlyWorld *w = kly_runtime_world(rt, "Sea");
    KlyCelestialDesc cd;
    kly_celestial_read(kly_kdl_child(kly_kdl_child(&kly_world_extras(w)->root, "environment"), "celestial"), &cd);
    double lo = 1e9, hi = -1e9;
    double levels[1500];
    for (int i = 0; i < 1500; ++i) { /* 25 hours of tides */
        uint64_t tick = kly_runtime_tick_index(rt);
        double level = kly_runtime_sea_level(rt, w);
        KlyTide tide;
        kly_celestial_tide(&cd, kly_celestial_time(&cd, tick, 1.0 / 60.0), kly_dv3(64, 0, 64), &tide);
        KLY_EXPECT(level == (double)tide.height);
        levels[i] = level;
        lo = fmin(lo, level), hi = fmax(hi, level);
        kly_runtime_tick(rt);
    }
    KLY_EXPECT(hi - lo > 0.2);
    /* a point halfway is flooded at some times and dry at others */
    double mid = 0.5 * (lo + hi);
    uint32_t wet = 0;
    for (int i = 0; i < 1500; ++i) wet += levels[i] > mid;
    KLY_EXPECT(wet > 100 && wet < 1400);
    kly_runtime_destroy(rt);
}

/* Queries: the pool answers inside its box (its own still surface and
 * density); above the ocean a point is dry; a world without water has
 * none; a live edit moves the sea from the next tick. */
KLY_TEST(water_runtime_queries_and_live_edits) {
    char root[512];
    sea_project(rf_dir("water-query", root, sizeof root), "wave_scale=0.0 density=1025.0", false);
    KlyRuntime *rt = sea_runtime(root, 2);
    KLY_REQUIRE(rt);
    kly_runtime_tick(rt);
    KlyWorld *w = kly_runtime_world(rt, "Sea");
    KlyWaterInfo wi;
    /* in the pool (top at 2 + 1 = 3) */
    KLY_EXPECT(kly_runtime_water_at(rt, w, kly_dv3(110, 2.5, 21), &wi));
    KLY_EXPECT(wi.kind == KLY_WATER_VOLUME && wi.in_water);
    KLY_EXPECT_NEAR(wi.surface, 3.0, 1e-6);
    KLY_EXPECT_NEAR(wi.depth, 0.5, 1e-5);
    KLY_EXPECT_NEAR(wi.density, 1000.0, 0.0);
    KLY_EXPECT_EQ_U64(wi.volume, POOL_GUID);
    /* just outside the pool: the ocean, and dry above it */
    KLY_EXPECT(kly_runtime_water_at(rt, w, kly_dv3(114, 2.5, 21), &wi));
    KLY_EXPECT(wi.kind == KLY_WATER_OCEAN && !wi.in_water);
    KLY_EXPECT_NEAR(wi.depth, -2.5, 1e-5);
    KLY_EXPECT_NEAR(wi.density, 1025.0, 0.0);
    /* the wind: 8 m/s towards +X on average */
    KlyVec3 v;
    KLY_EXPECT(kly_runtime_wind_at(rt, w, kly_dv3(0, 0, 0), &v));
    KLY_EXPECT(v.x > 2.0f);
    /* live: the sea rises 2 m */
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KLY_REQUIRE(kly_kdl_parse(&doc, kly_str("ocean level=2.0 wave_scale=0.0\n")));
    KLY_EXPECT(kly_runtime_set_world_water(rt, "Sea", NULL, kly_kdl_child(&doc.root, "ocean")));
    kly_kdl_free(&doc);
    kly_runtime_tick(rt);
    KLY_EXPECT_NEAR(kly_runtime_sea_level(rt, w), 2.0, 0.0);
    KLY_EXPECT(kly_runtime_wind_at(rt, w, kly_dv3(0, 0, 0), &v)); /* no wind node now: still air */
    KLY_EXPECT(v.x == 0.0f && v.z == 0.0f);
    /* no ocean: nothing outside the pool */
    KLY_EXPECT(kly_runtime_set_world_water(rt, "Sea", NULL, NULL));
    KLY_EXPECT(!kly_runtime_water_at(rt, w, kly_dv3(64, -1, 64), &wi));
    KLY_EXPECT(wi.kind == KLY_WATER_NONE);
    kly_runtime_destroy(rt);
}
