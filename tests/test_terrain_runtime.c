/* Terrain in the running game: column tiles stream with their zones, each
 * resident tile is a heightfield in the world's physics (crates land on a
 * hill and fall through a hole, across a physics rebase), the simulation
 * stays deterministic, and the main view draws the terrain. */
#include "runtime_fixtures.h"
#include "kly/terrain.h"

#define CRATE_HILL 0x7e11a00000000001ull
#define CRATE_HOLE 0x7e11a00000000002ull

/* World "Outdoors" (64 x 32 x 64 m cells): zones at x = 0, 1 and a far
 * one at x = 6, terrain tiles under the first two (a hill in x = 0, a hole
 * in x = 1) and one crate above each. */
static void terrain_project(const char *root) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Terrain" });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors", .cell_size = { 64, 32, 64 }, .seed = 8 });
    int xs[3] = { 0, 1, 6 };
    for (int i = 0; i < 3; ++i) {
        KlyIVec3 c = kly_iv3(xs[i], 0, 0);
        KlyZoneKey k;
        KLY_CHECK(kly_world_zone_create(w, &c, 1, NULL, &k));
        if (i == 0) kly_project_set_start_zone(p, k);
    }
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 33;
    s.height_min = -64;
    s.height_max = 192;
    kly_terrain_settings_to_world(w, &s);
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .world = w, .root = root });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 1.0);
    kly_terrain_tile_create(t, kly_terrain_column(1, 0), 1.0);
    for (int i = 0; i < 10; ++i)
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 14, .strength = 1 }, 32, 32, NULL);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_HOLE, .falloff = KLY_FALLOFF_CONSTANT, .radius = 6, .strength = 1 }, 96, 32, NULL);
    KLY_CHECK(kly_terrain_save(t));
    kly_terrain_destroy(t);
    KLY_CHECK(kly_project_save(p, root));
    kly_project_destroy(p);
    const char *crate =
        "entity %llu {\n"
        "    KlyTransform { pos %.1f 12.0 32.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
        "    KlyRigidBody motion=2 friction=0.8 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0 allow_sleeping=#true\n"
        "    KlyCollider type=1 { half_extents 0.5 0.5 0.5 }\n"
        "}\n";
    char text[1024];
    snprintf(text, sizeof text, "zone \"x+0000.y+0000.z+0000\" world=\"Outdoors\"\n");
    size_t n = strlen(text);
    snprintf(text + n, sizeof text - n, crate, (unsigned long long)CRATE_HILL, 32.0);
    rf_write(root, "worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone", text);
    snprintf(text, sizeof text, "zone \"x+0001.y+0000.z+0000\" world=\"Outdoors\"\n");
    n = strlen(text);
    snprintf(text + n, sizeof text - n, crate, (unsigned long long)CRATE_HOLE, 32.0);
    rf_write(root, "worlds/Outdoors/zones/x+0001.y+0000.z+0000.kzone", text);
}

static float crate_y(KlyRuntime *rt, uint64_t guid) {
    KlyEntity e = rf_by_guid(rt, guid);
    const KlyTransform *t = e ? kly_get(kly_runtime_ecs(rt), e, KlyTransform) : NULL;
    return t ? t->pos.y : -1e9f;
}

KLY_TEST(terrain_runtime_streams_tiles_and_collides) {
    char root[512];
    terrain_project(rf_dir("terrain-rt", root, sizeof root));
    uint64_t digests[2];
    for (int run = 0; run < 2; ++run) {
        KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = run ? 2 : KLY_RUNTIME_NO_THREADS,
                                                               .settings_path = "" });
        KLY_REQUIRE(rt != NULL);
        KlyWorld *w = kly_runtime_world(rt, "Outdoors");
        KlyTerrain *t = kly_runtime_terrain(rt, w);
        KLY_REQUIRE(t != NULL);
        KLY_EXPECT_EQ_INT(kly_terrain_tile_count(t), 0);
        KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .pos = { 10, 20, 10 }, .no_body = true }));
        KLY_REQUIRE(kly_runtime_settle(rt, 0));
        /* both columns with a zone near the player are resident, with bodies */
        KLY_EXPECT_EQ_INT(kly_terrain_tile_count(t), 2);
        KLY_EXPECT_EQ_INT(kly_terrain_body_count(t), 2);
        float hill;
        KLY_REQUIRE(kly_terrain_height_at(t, 32, 32, &hill));
        KLY_EXPECT(hill > 5.0f);
        kly_runtime_run_ticks(rt, 240);
        float y0 = crate_y(rt, CRATE_HILL);
        KLY_EXPECT(y0 > hill - 0.6f && y0 < hill + 1.0f); /* resting on the hill top (zone-local == world here) */
        KLY_EXPECT(crate_y(rt, CRATE_HOLE) < -20.0f);     /* fell through the hole */
        KlyStateDigest d = { 0 };
        kly_runtime_digest(rt, KLY_DIGEST_ALL, &d);
        digests[run] = d.hash;
        kly_digest_free(&d);
        /* walk into the second zone: the physics origin rebases and the
         * crate on the hill stays put */
        KlyEcs *ecs = kly_runtime_ecs(rt);
        kly_get_mut(ecs, rf_by_guid(rt, KLY_RUNTIME_PLAYER_GUID), KlyTransform)->pos = kly_v3(90, 20, 10);
        kly_runtime_run_ticks(rt, 60);
        KlyZoneRef active;
        KLY_REQUIRE(kly_runtime_view_active(rt, 0, &active));
        KLY_EXPECT(active.anchor.x == 1);
        KLY_EXPECT_NEAR(crate_y(rt, CRATE_HILL), y0, 0.05);
        KLY_EXPECT_EQ_INT(kly_terrain_body_count(t), 2);
        kly_runtime_destroy(rt);
    }
    KLY_EXPECT_EQ_U64(digests[0], digests[1]);
}

KLY_TEST(terrain_runtime_draws_terrain_in_the_main_view) {
    char root[512];
    terrain_project(rf_dir("terrain-rt-render", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "", .renderer = true });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, terrain runtime render test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KLY_REQUIRE(kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Outdoors", .pos = { 32, 14, 62 }, .no_body = true }));
    KLY_REQUIRE(kly_runtime_settle(rt, 0));
    kly_runtime_run_ticks(rt, 2);
    enum { W = 128, H = 72 };
    uint8_t *px = kly_alloc(W * H * 4);
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, px));
    /* looking down -Z over the hill: the lower half is terrain, not sky */
    uint32_t ground = 0, n = 0;
    for (int y = H / 2 + 4; y < H; ++y)
        for (int x = 0; x < W; x += 2) {
            const uint8_t *p = &px[(y * W + x) * 4];
            ground += p[1] > p[2]; /* grass is greener than the blue sky */
            n++;
        }
    KLY_EXPECT(ground > n / 2);
    kly_free(px);
    kly_runtime_destroy(rt);
}
