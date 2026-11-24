/* Runtime: generated zones, empty cells (implicit zones) and settings. */
#include "runtime_fixtures.h"

/* ---- generated zones ---- */

static bool gen_two_lamps(const KlyZoneGenInput *in, KlyZoneSink *out, void *user) {
    KLY_UNUSED(user);
    for (uint64_t i = 0; i < 2; ++i)
        kly_zone_sink_spawn(out, &(KlyZoneSpawn){ kly_zone_spawn_id(in->seed, i), "lamp",
                                                  kly_v3(10.0f + 5.0f * (float)i, 1, 20), kly_quat_identity() });
    return true;
}

static void on_spawn(void *user, KlyRuntime *rt, KlyEntity e, const char *type) {
    int *count = user;
    if (strcmp(type, "lamp") == 0) {
        kly_set(kly_runtime_ecs(rt), e, KlyCamera, { .fov_deg = 60 }); /* whatever the type implies */
        (*count)++;
    }
}

KLY_TEST(runtime_generated_zone_spawns_through_the_registry) {
    int spawned = 0;
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .workers = 2, .settings_path = "",
                                                           .hooks = { .spawn = on_spawn, .user = &spawned } });
    KLY_REQUIRE(rt != NULL);
    KlyWorld *w = kly_runtime_world(rt, "Main");
    KlyIVec3 c = kly_iv3(1, 0, 0);
    KlyZoneKey k;
    KLY_REQUIRE(kly_world_zone_create(w, &c, 1, "Generated", &k));
    kly_world_zone_set_generator(w, k, (KlyZoneGenerator){ true, kly_world_zone_seed(w, k), 1 });
    KLY_REQUIRE(kly_zone_generator_register(kly_runtime_zone_generators(rt), &(KlyZoneGenDesc){
        .name = "lamps", .world_key = "Main", .whole_world = true, .version = 1, .generate = gen_two_lamps }));
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KlyEcs *ecs = kly_runtime_ecs(rt);
    uint64_t seed = kly_wfc_zone_seed(kly_world_seed(w), k);
    KlyEntity lamp = kly_entity_by_guid(ecs, kly_zone_spawn_id(seed, 1));
    KLY_REQUIRE(lamp != 0);
    KLY_EXPECT_EQ_INT(spawned, 2);
    KLY_EXPECT_STR(kly_entity_name(ecs, lamp), "lamp");
    KLY_EXPECT(kly_get(ecs, lamp, KlyTransform)->pos.x == 15.0f);
    KLY_EXPECT(kly_entity_guid(ecs, kly_target(ecs, lamp, KLY_ID(InZone), 0)) == k);
    KLY_EXPECT(kly_has(ecs, lamp, KlyCamera));
    kly_runtime_destroy(rt);
}

/* ---- implicit zones ---- */

#define BALL_GUID 0xba11ull

static void walk(KlyRuntime *rt, KlyKey key, uint64_t ticks) {
    rf_key(rt, key, true);
    kly_runtime_run_ticks(rt, ticks);
    rf_key(rt, key, false);
    kly_runtime_run_ticks(rt, 2);
}

KLY_TEST(runtime_empty_cells_park_and_restore_global_entities) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyWorld *w = kly_runtime_world(rt, "Main");
    KlyEntity p = kly_runtime_new_game(rt);
    KLY_REQUIRE(p);
    kly_get_mut(ecs, p, KlyPlayer)->speed = 128.0f;
    /* Walk into the empty cell east of the start zone and drop a ball there. */
    walk(rt, KLY_KEY_D, 60);
    KlyZoneRef a;
    KLY_REQUIRE(kly_runtime_view_active(rt, 0, &a));
    KLY_EXPECT(a.implicit && a.anchor.x == 1);
    KlyEntity ball = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, ball, BALL_GUID);
    kly_ensure(ecs, ball, KlyTransform)->pos = kly_v3(10, 5, 10);
    kly_add_id(ecs, ball, kly_pair(KLY_ID(InZone), kly_world_zone_ensure_entity(w, a)));
    kly_save_set_profile(ecs, ball, KLY_SAVE_GLOBAL);
    kly_runtime_run_ticks(rt, 2);
    KLY_EXPECT(kly_entity_by_guid(ecs, BALL_GUID) != 0);
    /* Two cells further on, the ball's cell is no longer near the active zone. */
    walk(rt, KLY_KEY_D, 125);
    KLY_REQUIRE(kly_runtime_view_active(rt, 0, &a));
    KLY_EXPECT(a.anchor.x >= 3);
    KLY_EXPECT(kly_entity_by_guid(ecs, BALL_GUID) == 0);
    KLY_EXPECT_EQ_INT(kly_save_offline_global_count(kly_runtime_save_state(rt)), 1);
    /* Back again: the ball is restored where it was. */
    walk(rt, KLY_KEY_A, 125);
    KlyEntity back = kly_entity_by_guid(ecs, BALL_GUID);
    KLY_REQUIRE(back != 0);
    KLY_EXPECT(kly_get(ecs, back, KlyTransform)->pos.y == 5.0f);
    KLY_EXPECT_EQ_INT(kly_save_offline_global_count(kly_runtime_save_state(rt)), 0);
    kly_runtime_destroy(rt);
}

/* ---- settings ---- */

KLY_TEST(runtime_settings_load_at_startup_and_apply_at_frame_boundaries) {
    char root[512], path[600];
    rf_dir("settings", root, sizeof root);
    snprintf(path, sizeof path, "%s/settings.user", root);
    KlySettings *s = kly_settings_create();
    kly_settings_register_engine_defaults(s);
    KLY_REQUIRE(kly_setting_set_float(s, "display.fov", 95.0));
    KLY_REQUIRE(kly_settings_save_user(s, path));
    kly_settings_destroy(s);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .workers = KLY_RUNTIME_NO_THREADS, .settings_path = path });
    KLY_REQUIRE(rt != NULL);
    KlySettings *rs = kly_runtime_settings(rt);
    double v = 0;
    KLY_EXPECT(kly_setting_applied(rs, "display.fov", &v) && v == 95.0);
    /* a next-frame setting changed mid-frame applies at the frame boundary */
    int32_t found = -1;
    KlySettingInfo info;
    for (uint32_t i = 0; i < kly_settings_count(rs) && found < 0; ++i)
        if (kly_settings_info(rs, i, &info) && info.apply == KLY_APPLY_NEXT_FRAME && info.supported &&
            info.type != KLY_SETTING_BOOL && info.max > info.min)
            found = (int32_t)i;
    KLY_REQUIRE(found >= 0);
    double before = 0;
    kly_setting_applied(rs, info.key, &before);
    double target = before == info.min ? info.max : info.min;
    KLY_REQUIRE(kly_setting_set(rs, info.key, target));
    kly_runtime_tick(rt);
    KLY_EXPECT(kly_setting_applied(rs, info.key, &v) && v == before);
    kly_runtime_frame_boundary(rt);
    KLY_EXPECT(kly_setting_applied(rs, info.key, &v) && v == target);
    kly_runtime_destroy(rt);
}
