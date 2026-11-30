/* Runtime: generated zones, empty cells (implicit zones) and settings. */
#include "runtime_fixtures.h"
#include "kly/anim.h"
#include "kly/render.h"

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

/* ---- streaming edge cases ---- */

static KlyRuntime *line_rt(const char *name, char *root, size_t cap, uint32_t workers) {
    rf_line_project(rf_dir(name, root, cap));
    return kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = "" });
}

static bool zone_instantiated(KlyRuntime *rt, int x) {
    return kly_stream_zone_state(kly_runtime_streamer(rt), rf_zone(x)).instantiated;
}

static KlyEntity zone_of(KlyRuntime *rt, KlyEntity e) { return kly_target(kly_runtime_ecs(rt), e, KLY_ID(InZone), 0); }

static int active_x(KlyRuntime *rt) {
    KlyZoneRef a;
    return kly_runtime_view_active(rt, 0, &a) ? a.anchor.x : -100;
}

/* Walks along x until the active zone is `target` (or gives up). */
static void walk_to_zone(KlyRuntime *rt, int target) {
    KlyKey k = active_x(rt) < target ? KLY_KEY_D : KLY_KEY_A;
    rf_key(rt, k, true);
    for (int i = 0; i < 600 && active_x(rt) != target; ++i) kly_runtime_tick(rt);
    rf_key(rt, k, false);
    kly_runtime_run_ticks(rt, 4);
}

static uint32_t live_with_guid(KlyRuntime *rt, uint64_t guid) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND } } });
    uint32_t n = 0;
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; ++i) n += kly_entity_guid(ecs, it.entities[i]) == guid;
    kly_query_free(ecs, q);
    return n;
}

/* A zone-local entity that walked out of its zone into a neighbour that
 * stays loaded: when its home zone loads again, the zone's other entities
 * load and the live entity is kept (its authored record is dropped). */
KLY_TEST(runtime_zone_reload_keeps_an_entity_that_walked_out) {
    char root[512];
    KlyRuntime *rt = line_rt("walked-out", root, sizeof root, 2);
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = kly_runtime_new_game(rt);
    KLY_REQUIRE(p);
    kly_get_mut(ecs, p, KlyPlayer)->speed = 64.0f;
    KlyEntity crate = rf_by_guid(rt, rf_crate_guid(0));
    KLY_REQUIRE(crate != 0);
    kly_add(ecs, crate, KlyDynamic);
    kly_get_mut(ecs, crate, KlyTransform)->pos = kly_v3(128.0f + 40.0f, 0.5f, 40.0f); /* into zone 1 */
    kly_runtime_run_ticks(rt, 3);
    KLY_EXPECT_EQ_U64(kly_entity_guid(ecs, zone_of(rt, crate)), rf_zone(1));
    walk_to_zone(rt, 2); /* zone 0 drops out; zone 1 (holding the crate) stays */
    KLY_EXPECT(!zone_instantiated(rt, 0) && zone_instantiated(rt, 1));
    KLY_EXPECT(rf_by_guid(rt, rf_crate_guid(0)) != 0);
    KLY_EXPECT(rf_by_guid(rt, rf_floor_guid(0)) == 0);
    walk_to_zone(rt, 1); /* zone 0 loads again while its crate is live in zone 1 */
    KLY_EXPECT(zone_instantiated(rt, 0));
    KLY_EXPECT(rf_by_guid(rt, rf_floor_guid(0)) != 0); /* the rest of the zone loaded */
    KlyEntity c2 = rf_by_guid(rt, rf_crate_guid(0));
    KLY_REQUIRE(c2 != 0);
    KLY_EXPECT_EQ_U64(kly_entity_guid(ecs, zone_of(rt, c2)), rf_zone(1)); /* the live one */
    KLY_EXPECT_EQ_INT(live_with_guid(rt, rf_crate_guid(0)), 1);
    kly_runtime_destroy(rt);
}

/* A static mesh hidden when its zone unloads stays out of the zone's HLODs
 * (they bake from its file, where nothing says it is hidden): the runtime
 * keeps it per zone, and the save carries it to a fresh runtime. The
 * floor's run-time components come back with the zone (the save's delta of
 * a static entity). Showing it again and unloading drops it. */
KLY_TEST(runtime_keeps_hidden_static_meshes_out_of_unloaded_zones_hlods) {
    char root[512];
    KlyRuntime *rt = line_rt("hidden-hlod", root, sizeof root, 2);
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = kly_runtime_new_game(rt);
    KLY_REQUIRE(p);
    kly_get_mut(ecs, p, KlyPlayer)->speed = 64.0f;
    KlyEntity floor0 = rf_by_guid(rt, rf_floor_guid(0));
    KLY_REQUIRE(floor0 != 0);
    kly_set(ecs, floor0, KlyStaticMesh, { .asset = 0x4b1du, .mesh = 0 });
    kly_set(ecs, floor0, KlyVisibility, { .visible = false });
    kly_runtime_run_ticks(rt, 2);
    KLY_EXPECT_EQ_INT(kly_runtime_render_stats(rt).hlod_hidden_statics, 0); /* zone 0 is loaded: its entity says so */
    walk_to_zone(rt, 2); /* zone 0 drops out */
    KLY_REQUIRE(!zone_instantiated(rt, 0));
    KLY_EXPECT_EQ_INT(kly_runtime_render_stats(rt).hlod_hidden_statics, 1);
    KlyBinWriter w = { 0 };
    kly_runtime_save_mem(rt, &w);
    /* back in zone 0, shown again, gone again: nothing left out */
    walk_to_zone(rt, 0);
    KLY_REQUIRE(zone_instantiated(rt, 0));
    KlyEntity f = rf_by_guid(rt, rf_floor_guid(0));
    KLY_REQUIRE(f != 0);
    KLY_EXPECT(kly_has(ecs, f, KlyStaticMesh));
    KlyVisibility *vis = kly_get_mut(ecs, f, KlyVisibility);
    KLY_REQUIRE(vis && !vis->visible); /* the zone's save delta brought it back hidden */
    vis->visible = true;
    walk_to_zone(rt, 2);
    KLY_REQUIRE(!zone_instantiated(rt, 0));
    KLY_EXPECT_EQ_INT(kly_runtime_render_stats(rt).hlod_hidden_statics, 0);
    kly_runtime_destroy(rt); /* one runtime at a time (physics) */
    char root2[512];
    KlyRuntime *rt2 = line_rt("hidden-hlod-load", root2, sizeof root2, 2);
    KLY_REQUIRE(rt2 != NULL);
    KLY_EXPECT_EQ_INT(kly_runtime_render_stats(rt2).hlod_hidden_statics, 0);
    KLY_REQUIRE(kly_runtime_load_mem(rt2, w.bytes.data, w.bytes.len, NULL));
    KLY_EXPECT_EQ_INT(kly_runtime_render_stats(rt2).hlod_hidden_statics, 1); /* the far zone still leaves it out */
    walk_to_zone(rt2, 0);
    KLY_REQUIRE(zone_instantiated(rt2, 0));
    const KlyVisibility *v2 = kly_get(kly_runtime_ecs(rt2), rf_by_guid(rt2, rf_floor_guid(0)), KlyVisibility);
    KLY_EXPECT(v2 && !v2->visible); /* and the loaded save's */
    kly_runtime_destroy(rt2);
    kly_bin_free(&w);
}

KLY_TAG(Likes)
KLY_TAG_IMPL(Likes)

static void likes_register(KlyRuntime *rt) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyId id = kly_component_lookup(ecs, "Likes");
    Likes__kly_type = id ? (KlyTypeId)id : (KlyTypeId)kly_component_register(ecs, &(KlyComponentDesc){ .type = Likes__kly_desc() });
}

/* Run-time changes to authored entities of zones 0 and 1, static (floors)
 * and zone-local (crates) alike: a component added, an authored one
 * removed, a field changed, an entity deleted, relations added (one into
 * the other zone). */
static void change_authored_entities(KlyRuntime *rt) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity f0 = rf_by_guid(rt, rf_floor_guid(0)), f1 = rf_by_guid(rt, rf_floor_guid(1));
    KlyEntity c0 = rf_by_guid(rt, rf_crate_guid(0)), c1 = rf_by_guid(rt, rf_crate_guid(1));
    KLY_REQUIRE(f0 && f1 && c0 && c1);
    kly_set(ecs, f0, KlyVisibility, { .visible = false });
    kly_set(ecs, c0, KlyVisibility, { .visible = false });
    kly_remove(ecs, f1, KlyCollider);
    kly_get_mut(ecs, c0, KlyRigidBody)->friction = 0.9f;
    kly_get_mut(ecs, f0, KlyRigidBody)->friction = 0.25f;
    kly_entity_delete(ecs, c1); /* nothing falls through floor 1 */
    kly_add_id(ecs, f0, kly_pair(KLY_ID(Likes), c0));
    kly_add_id(ecs, c0, kly_pair(KLY_ID(Likes), f1));
}

static void check_authored_changes(KlyRuntime *rt) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity f0 = rf_by_guid(rt, rf_floor_guid(0)), f1 = rf_by_guid(rt, rf_floor_guid(1));
    KlyEntity c0 = rf_by_guid(rt, rf_crate_guid(0));
    KLY_REQUIRE(f0 && f1 && c0);
    const KlyVisibility *v = kly_get(ecs, f0, KlyVisibility);
    KLY_EXPECT(v && !v->visible);
    KLY_EXPECT(kly_has(ecs, c0, KlyVisibility));
    KLY_EXPECT(!kly_has(ecs, f1, KlyCollider));
    KLY_EXPECT_NEAR(kly_get(ecs, c0, KlyRigidBody)->friction, 0.9f, 0);
    KLY_EXPECT_NEAR(kly_get(ecs, f0, KlyRigidBody)->friction, 0.25f, 0);
    KLY_EXPECT(rf_by_guid(rt, rf_crate_guid(1)) == 0);
    KLY_EXPECT(kly_has_id(ecs, f0, kly_pair(KLY_ID(Likes), c0)));
    KLY_EXPECT(kly_has_id(ecs, c0, kly_pair(KLY_ID(Likes), f1)));
}

/* Those changes come back through a save loaded into a fresh runtime, which
 * then continues with the same digests as the runtime that saved, and
 * through zone 0's unload and reload. */
KLY_TEST(runtime_changes_to_authored_entities_survive_saves_and_reloads) {
    char root[512];
    KlyRuntime *a = line_rt("authored-changes", root, sizeof root, 2);
    KLY_REQUIRE(a != NULL);
    likes_register(a);
    KLY_REQUIRE(kly_runtime_new_game(a));
    kly_runtime_run_ticks(a, 10);
    KLY_REQUIRE(zone_instantiated(a, 0) && zone_instantiated(a, 1));
    change_authored_entities(a);
    /* Saved while the crate, woken by the floor's new body, is awake on it:
     * the save carries the physics world's contacts and sleep timers. */
    KlyEcs *ea = kly_runtime_ecs(a);
    kly_runtime_run_ticks(a, 2);
    KLY_EXPECT(!kly_get(ea, rf_by_guid(a, rf_crate_guid(0)), KlyRigidBody)->asleep);
    check_authored_changes(a);
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    enum { N = 60 };
    static KlyStateDigest expect[N];
    memset(expect, 0, sizeof expect);
    for (int i = 0; i < N; ++i) {
        kly_runtime_tick(a);
        kly_runtime_digest(a, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &expect[i]);
    }
    kly_runtime_destroy(a); /* one runtime at a time (physics) */

    KlyRuntime *b = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 3, .settings_path = "" });
    KLY_REQUIRE(b != NULL);
    likes_register(b);
    KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL));
    KLY_EXPECT_EQ_INT(kly_save_unresolved_count(kly_runtime_save_state(b)), 0);
    KLY_EXPECT_EQ_INT(kly_runtime_physics_stats(b).unrestored, 0);
    check_authored_changes(b);
    KlyStateDigest got = { 0 };
    int mismatches = 0;
    for (int i = 0; i < N; ++i) {
        kly_runtime_tick(b);
        kly_runtime_digest(b, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &got);
        if (got.hash != expect[i].hash && mismatches++ == 0) {
            KlyDigestCell x, y;
            if (kly_digest_first_diff(&expect[i], &got, &x, &y))
                fprintf(stderr, "    tick %llu: %s of %016llx differs\n", (unsigned long long)got.tick, x.name,
                        (unsigned long long)x.guid);
        }
    }
    KLY_EXPECT_EQ_INT(mismatches, 0);
    /* zone 0 unloads and loads again: the same changes */
    kly_get_mut(kly_runtime_ecs(b), rf_by_guid(b, KLY_RUNTIME_PLAYER_GUID), KlyPlayer)->speed = 64.0f;
    walk_to_zone(b, 3);
    KLY_REQUIRE(!zone_instantiated(b, 0));
    walk_to_zone(b, 0);
    KLY_REQUIRE(zone_instantiated(b, 0) && zone_instantiated(b, 1));
    check_authored_changes(b);
    for (int i = 0; i < N; ++i) kly_digest_free(&expect[i]);
    kly_digest_free(&got);
    kly_bin_free(&save);
    kly_runtime_destroy(b);
}

/* ---- physics state in saves ---- */

#define PS_STACK 4
#define PS_SLOPE_GUID 0x5107e000ull
#define PS_CRATE_GUID 0x5107e001ull
#define PS_WALKER_GUID 0x5107e002ull
#define PS_STACK_GUID 0x5107e010ull /* + i */

static KlyQuat ps_slope_rot(void) { return kly_quat_axis_angle(kly_v3(0, 0, 1), 0.3f); }

static KlyEntity ps_entity(KlyRuntime *rt, uint64_t guid, KlyVec3 pos, KlyQuat rot) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity e = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, e, guid);
    KlyTransform *t = kly_ensure(ecs, e, KlyTransform);
    t->pos = pos;
    t->rot = rot;
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(kly_runtime_world(rt, "Main"), rf_zone(0))));
    kly_save_set_profile(ecs, e, KLY_SAVE_ZONE_LOCAL);
    return e;
}

static void ps_body(KlyRuntime *rt, KlyEntity e, KlyMotionType m, KlyVec3 half, float friction, KlyVec3 v) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyRigidBody rb = kly_rigid_body_default(m);
    rb.friction = friction;
    rb.linear_velocity = v;
    kly_set_id(ecs, e, KLY_ID(KlyRigidBody), &rb);
    kly_set(ecs, e, KlyCollider, { .type = KLY_SHAPE_BOX, .half_extents = half });
}

/* Zone 0 in motion: a stack of boxes settling, a crate sliding down a slope
 * and a character walking up it. */
static void ps_scene(KlyRuntime *rt) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity slope = ps_entity(rt, PS_SLOPE_GUID, kly_v3(30, 1, 20), ps_slope_rot());
    ps_body(rt, slope, KLY_MOTION_STATIC, kly_v3(6, 0.25f, 3), 0.5f, kly_v3(0, 0, 0));
    KlyEntity crate = ps_entity(rt, PS_CRATE_GUID, kly_v3(32.625f, 2.65f, 20), ps_slope_rot());
    ps_body(rt, crate, KLY_MOTION_DYNAMIC, kly_v3(0.5f, 0.5f, 0.5f), 0.05f, kly_v3(-1, -0.3f, 0));
    for (int i = 0; i < PS_STACK; ++i) {
        KlyEntity b = ps_entity(rt, PS_STACK_GUID + (uint64_t)i,
                                kly_v3(20.0f + (float)(i % 2) * 0.125f, 0.5f + (float)i * 1.0625f, 20), kly_quat_identity());
        ps_body(rt, b, KLY_MOTION_DYNAMIC, kly_v3(0.5f, 0.5f, 0.5f), 0.5f, kly_v3(0, 0, 0));
    }
    KlyEntity walker = ps_entity(rt, PS_WALKER_GUID, kly_v3(27, 0.5f, 21.5f), kly_quat_identity());
    kly_set(ecs, walker, KlyCharacterBody, { .radius = 0.3f, .height = 1.6f, .step_height = 0.4f, .move = { 1.5f, 0, 0 } });
}

/* Input after the save, by tick: still, then off east until zone 0
 * unloads, then back west until it loads again. */
static void ps_drive(KlyRuntime *rt, int t) {
    if (t == 60) rf_key(rt, KLY_KEY_D, true);
    if (t == 400) rf_key(rt, KLY_KEY_D, false), rf_key(rt, KLY_KEY_A, true);
    if (t == 740) rf_key(rt, KLY_KEY_A, false);
}

enum { PS_TICKS = 800, PS_DIGEST = KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS };

static int ps_run_compare(KlyRuntime *rt, const KlyStateDigest *expect, const char *what) {
    KlyStateDigest got = { 0 };
    int mismatches = 0;
    bool zone0_left = false;
    for (int i = 0; i < PS_TICKS; ++i) {
        ps_drive(rt, i);
        kly_runtime_tick(rt);
        zone0_left = zone0_left || !zone_instantiated(rt, 0);
        kly_runtime_digest(rt, PS_DIGEST, &got);
        if (got.hash != expect[i].hash && mismatches++ == 0) {
            KlyDigestCell x, y;
            if (kly_digest_first_diff(&expect[i], &got, &x, &y))
                fprintf(stderr, "    %s: tick %d after the save: %s of %016llx differs\n", what, i, x.name,
                        (unsigned long long)x.guid);
        }
    }
    KLY_EXPECT(zone0_left && zone_instantiated(rt, 0)); /* it unloaded and came back */
    kly_digest_free(&got);
    return mismatches;
}

/* Saved while bodies are awake and touching and a character walks on a
 * slope: a fresh runtime (any thread count) and the saving runtime itself,
 * loading the save over its later state, continue exactly like the
 * uninterrupted run (physics state and body ids included), through zone
 * 0's unload and reload. */
KLY_TEST(runtime_saves_continue_awake_physics_exactly) {
    char root[512];
    KlyRuntime *a = line_rt("physics-save", root, sizeof root, 4);
    KLY_REQUIRE(a != NULL);
    KlyEntity p = kly_runtime_new_game(a);
    KLY_REQUIRE(p);
    KlyEcs *ea = kly_runtime_ecs(a);
    kly_get_mut(ea, p, KlyPlayer)->speed = 64.0f;
    kly_runtime_run_ticks(a, 10);
    ps_scene(a);
    kly_runtime_run_ticks(a, 40);
    /* in motion and in contact when it saves */
    KLY_EXPECT(!kly_get(ea, rf_by_guid(a, PS_CRATE_GUID), KlyRigidBody)->asleep);
    KLY_EXPECT(!kly_get(ea, rf_by_guid(a, PS_STACK_GUID + PS_STACK - 1), KlyRigidBody)->asleep);
    KLY_EXPECT_EQ_INT(kly_get(ea, rf_by_guid(a, PS_WALKER_GUID), KlyCharacterBody)->ground, KLY_GROUND_ON_GROUND);
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    static KlyStateDigest expect[PS_TICKS];
    memset(expect, 0, sizeof expect);
    for (int i = 0; i < PS_TICKS; ++i) {
        ps_drive(a, i);
        kly_runtime_tick(a);
        kly_runtime_digest(a, PS_DIGEST, &expect[i]);
    }
    /* over the running game, far from where it saved (zone 0 unloaded) */
    walk_to_zone(a, 3);
    KLY_REQUIRE(!zone_instantiated(a, 0));
    KLY_REQUIRE(kly_runtime_load_mem(a, save.bytes.data, save.bytes.len, NULL));
    KLY_EXPECT(kly_runtime_physics_stats(a).restored >= PS_STACK + 3);
    KLY_EXPECT_EQ_INT(kly_runtime_physics_stats(a).unrestored, 0);
    KLY_EXPECT_EQ_INT(ps_run_compare(a, expect, "over the running game"), 0);
    kly_runtime_destroy(a); /* one runtime at a time (physics) */

    uint32_t workers[] = { KLY_RUNTIME_NO_THREADS, 1, 4 };
    for (size_t k = 0; k < KLY_ARRAY_COUNT(workers); ++k) {
        KlyRuntime *b = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers[k], .settings_path = "" });
        KLY_REQUIRE(b != NULL);
        KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL));
        KLY_EXPECT_EQ_INT(kly_runtime_physics_stats(b).unrestored, 0);
        char what[64];
        snprintf(what, sizeof what, "fresh runtime, %u workers", workers[k] == KLY_RUNTIME_NO_THREADS ? 0 : workers[k]);
        KLY_EXPECT_EQ_INT(ps_run_compare(b, expect, what), 0);
        kly_runtime_destroy(b);
    }
    for (int i = 0; i < PS_TICKS; ++i) kly_digest_free(&expect[i]);
    kly_bin_free(&save);
}

/* Ticks of the hint test: game code releases its hint at tick 20. */
static int hint_compare(KlyRuntime *rt, KlyStreamHint h, const uint64_t *expect, int n, const char *what) {
    int mismatches = 0;
    KlyStateDigest d = { 0 };
    for (int i = 0; i < n; ++i) {
        if (i == 20) kly_stream_hint_release(kly_runtime_streamer(rt), h);
        kly_runtime_tick(rt);
        kly_runtime_digest(rt, PS_DIGEST, &d);
        if (d.hash != expect[i] && mismatches++ == 0) fprintf(stderr, "    %s: tick %d after the save differs\n", what, i);
    }
    KLY_EXPECT(!zone_instantiated(rt, RF_FAR_ZONE)); /* released: it went */
    kly_digest_free(&d);
    return mismatches;
}

/* A stream hint game code holds is simulation input: a Full hint keeps the
 * far zone (no view near it) instantiated. Saves carry hints with their
 * ids: a load over the running game and fresh runtimes have the zone back
 * at the load's settle, the kept handle still names the hint, and
 * releasing it unloads the zone at the same tick as in the run that saved. */
KLY_TEST(runtime_saves_continue_stream_hints_exactly) {
    char root[512];
    KlyRuntime *a = line_rt("hint-save", root, sizeof root, 2);
    KLY_REQUIRE(a != NULL);
    KLY_REQUIRE(kly_runtime_new_game(a));
    KlyStreamHint h = kly_stream_hint_zone_key(kly_runtime_streamer(a), rf_zone(RF_FAR_ZONE), (KlyHintDesc){ .tier = KLY_TIER_FULL });
    KLY_REQUIRE(h != 0);
    for (int i = 0; i < 120 && !zone_instantiated(a, RF_FAR_ZONE); ++i) kly_runtime_tick(a);
    KLY_REQUIRE(zone_instantiated(a, RF_FAR_ZONE));
    kly_runtime_run_ticks(a, 5);
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    enum { N = 60 };
    uint64_t expect[N];
    KlyStateDigest d = { 0 };
    for (int i = 0; i < N; ++i) {
        if (i == 20) kly_stream_hint_release(kly_runtime_streamer(a), h);
        kly_runtime_tick(a);
        kly_runtime_digest(a, PS_DIGEST, &d);
        expect[i] = d.hash;
    }
    kly_digest_free(&d);
    KLY_REQUIRE(!zone_instantiated(a, RF_FAR_ZONE));
    KLY_REQUIRE(kly_runtime_load_mem(a, save.bytes.data, save.bytes.len, NULL));
    KLY_EXPECT(zone_instantiated(a, RF_FAR_ZONE) && kly_stream_hint_ready(kly_runtime_streamer(a), h));
    KLY_EXPECT_EQ_INT(hint_compare(a, h, expect, N, "over the running game"), 0);
    kly_runtime_destroy(a);
    uint32_t workers[] = { KLY_RUNTIME_NO_THREADS, 1, 4 };
    for (size_t k = 0; k < KLY_ARRAY_COUNT(workers); ++k) {
        KlyRuntime *b = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers[k], .settings_path = "" });
        KLY_REQUIRE(b != NULL);
        KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL));
        KLY_EXPECT(zone_instantiated(b, RF_FAR_ZONE) && kly_stream_hint_ready(kly_runtime_streamer(b), h));
        KLY_EXPECT_EQ_INT(hint_compare(b, h, expect, N, "fresh runtime"), 0);
        kly_runtime_destroy(b);
    }
    kly_bin_free(&save);
}

/* A module chunk whose reader fails after the save committed. */
static void fail_write(void *user, KlyBinWriter *w) {
    KLY_UNUSED(user);
    kly_bin_u8(w, 1);
}

/* Fails the load's read; the rollback's read of the snapshot succeeds. */
static bool fail_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KLY_UNUSED(r);
    int *reads = user;
    if ((*reads)++) return true;
    kly_sb_appendf(warnings, "fail\n");
    return false;
}

#define FAIL_CHUNK KLY_SAVE_FOURCC('F', 'A', 'I', 'L')

static int fail_reads;

static void fail_register(KlyRuntime *rt) {
    fail_reads = 0;
    kly_save_register_chunk(kly_runtime_save_state(rt), &(KlySaveChunkDesc){
        .id = FAIL_CHUNK, .name = "fail", .write = fail_write, .read = fail_read, .user = &fail_reads });
}

/* A load that fails after committing rolls back to the running game's own
 * physics state (read again from the snapshot it took): the game continues
 * exactly as if the load had never been tried. */
KLY_TEST(runtime_failed_load_keeps_physics_exact) {
    char root[512];
    KlyRuntime *a = line_rt("physics-rollback", root, sizeof root, 2);
    KLY_REQUIRE(a != NULL);
    KLY_REQUIRE(kly_runtime_new_game(a));
    kly_runtime_run_ticks(a, 10);
    ps_scene(a);
    kly_runtime_run_ticks(a, 30);
    KlyBinWriter before = { 0 }, failing = { 0 };
    kly_runtime_save_mem(a, &before);
    fail_register(a);
    kly_runtime_save_mem(a, &failing); /* the same state, with a chunk whose reader fails */
    kly_save_unregister_chunk(kly_runtime_save_state(a), FAIL_CHUNK);
    kly_runtime_run_ticks(a, 20);
    enum { N = 90 };
    static uint64_t expect[N];
    KlyStateDigest d = { 0 };
    for (int i = 0; i < N; ++i) {
        kly_runtime_tick(a);
        kly_runtime_digest(a, PS_DIGEST, &d);
        expect[i] = d.hash;
    }
    kly_runtime_destroy(a);

    KlyRuntime *b = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(b != NULL);
    KLY_REQUIRE(kly_runtime_load_mem(b, before.bytes.data, before.bytes.len, NULL));
    kly_runtime_run_ticks(b, 20); /* where `a` recorded from */
    fail_register(b);
    KLY_EXPECT(!kly_runtime_load_mem(b, failing.bytes.data, failing.bytes.len, NULL));
    KLY_EXPECT_EQ_INT(fail_reads, 2); /* the load's, then the snapshot's */
    kly_save_unregister_chunk(kly_runtime_save_state(b), FAIL_CHUNK);
    KLY_EXPECT_EQ_INT(kly_runtime_physics_stats(b).unrestored, 0);
    int mismatches = 0;
    for (int i = 0; i < N; ++i) {
        kly_runtime_tick(b);
        kly_runtime_digest(b, PS_DIGEST, &d);
        if (d.hash != expect[i] && mismatches++ == 0) fprintf(stderr, "    tick %d after the failed load differs\n", i);
    }
    KLY_EXPECT_EQ_INT(mismatches, 0);
    kly_digest_free(&d);
    kly_runtime_destroy(b);
    kly_bin_free(&before);
    kly_bin_free(&failing);
}

/* An authored entity (zone-local or static) that game code makes global
 * leaves its zone's records: the zone's chunk tombstones its authored copy,
 * so neither a load nor the zone's unload and reload brings back a second
 * one beside the global entity. */
KLY_TEST(runtime_authored_entity_made_global_is_not_duplicated) {
    char root[512];
    KlyRuntime *a = line_rt("made-global", root, sizeof root, 2);
    KLY_REQUIRE(a != NULL);
    KlyEntity p = kly_runtime_new_game(a);
    KLY_REQUIRE(p);
    kly_get_mut(kly_runtime_ecs(a), p, KlyPlayer)->speed = 64.0f;
    kly_runtime_run_ticks(a, 10);
    KlyEcs *ea = kly_runtime_ecs(a);
    KlyEntity crate = rf_by_guid(a, rf_crate_guid(0)), floor1 = rf_by_guid(a, rf_floor_guid(1));
    KLY_REQUIRE(crate && floor1);
    kly_save_set_profile(ea, crate, KLY_SAVE_GLOBAL);
    kly_save_set_profile(ea, floor1, KLY_SAVE_GLOBAL);
    kly_runtime_run_ticks(a, 2);
    KlySaveZoneInfo info;
    KLY_EXPECT(kly_save_zone_info(kly_runtime_save_state(a), rf_zone(0), &info) && info.tombstones == 1);
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    /* the zones unload and load again in the running game */
    walk_to_zone(a, 3);
    KLY_REQUIRE(!zone_instantiated(a, 0) && !zone_instantiated(a, 1));
    walk_to_zone(a, 0);
    KLY_REQUIRE(zone_instantiated(a, 0) && zone_instantiated(a, 1));
    KLY_EXPECT_EQ_INT(live_with_guid(a, rf_crate_guid(0)), 1);
    KLY_EXPECT_EQ_INT(live_with_guid(a, rf_floor_guid(1)), 1);
    KLY_EXPECT_EQ_INT(kly_save_profile(ea, rf_by_guid(a, rf_crate_guid(0))), KLY_SAVE_GLOBAL);
    /* the save over the running game */
    KLY_REQUIRE(kly_runtime_load_mem(a, save.bytes.data, save.bytes.len, NULL));
    KLY_EXPECT_EQ_INT(live_with_guid(a, rf_crate_guid(0)), 1);
    KLY_EXPECT_EQ_INT(live_with_guid(a, rf_floor_guid(1)), 1);
    kly_runtime_destroy(a);
    /* and into a fresh runtime, then through the zones' unload and reload */
    KlyRuntime *b = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(b != NULL);
    KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL));
    KlyEcs *eb = kly_runtime_ecs(b);
    KLY_EXPECT_EQ_INT(live_with_guid(b, rf_crate_guid(0)), 1);
    KLY_EXPECT_EQ_INT(live_with_guid(b, rf_floor_guid(1)), 1);
    KLY_EXPECT_EQ_INT(kly_save_profile(eb, rf_by_guid(b, rf_crate_guid(0))), KLY_SAVE_GLOBAL);
    KLY_EXPECT_EQ_INT(kly_save_profile(eb, rf_by_guid(b, rf_floor_guid(1))), KLY_SAVE_GLOBAL);
    kly_get_mut(eb, rf_by_guid(b, KLY_RUNTIME_PLAYER_GUID), KlyPlayer)->speed = 64.0f;
    walk_to_zone(b, 3);
    KLY_REQUIRE(!zone_instantiated(b, 0));
    walk_to_zone(b, 0);
    KLY_REQUIRE(zone_instantiated(b, 0) && zone_instantiated(b, 1));
    KLY_EXPECT_EQ_INT(live_with_guid(b, rf_crate_guid(0)), 1);
    KLY_EXPECT_EQ_INT(live_with_guid(b, rf_floor_guid(1)), 1);
    kly_runtime_destroy(b);
    kly_bin_free(&save);
}

/* A dynamic entity heading into a zone that is not resident stays with the
 * zone it is leaving until the destination is loaded; it then joins it,
 * and the save records it there as a spawn. */
KLY_TEST(runtime_dynamic_entity_waits_for_its_destination_zone) {
    char root[512];
    KlyRuntime *rt = line_rt("dyn-park", root, sizeof root, 2);
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KlyEntity e = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, e, 0xd0d0);
    kly_ensure(ecs, e, KlyTransform)->pos = kly_v3(30, 1, 30);
    kly_add(ecs, e, KlyDynamic);
    kly_save_set_profile(ecs, e, KLY_SAVE_ZONE_LOCAL);
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(kly_runtime_world(rt, "Main"), rf_zone(0))));
    kly_runtime_run_ticks(rt, 2);
    /* thrown far away, into zone 10, which is not loaded */
    KlyVec3 far = kly_v3(RF_FAR_ZONE * 128.0f + 20.0f, 1, 30);
    kly_get_mut(ecs, e, KlyTransform)->pos = far;
    kly_runtime_run_ticks(rt, 3);
    KLY_EXPECT(!zone_instantiated(rt, RF_FAR_ZONE));
    KLY_EXPECT_EQ_U64(kly_entity_guid(ecs, zone_of(rt, e)), rf_zone(0)); /* waits in zone 0 */
    KLY_EXPECT(kly_get(ecs, e, KlyTransform)->pos.x == far.x);         /* where it is, in zone 0's frame */
    /* the destination streams in (a hint here; usually the player nears it) */
    KlyStreamHint h = kly_stream_hint_zone_key(kly_runtime_streamer(rt), rf_zone(RF_FAR_ZONE),
                                               (KlyHintDesc){ .tier = KLY_TIER_FULL });
    for (int i = 0; i < 10 && kly_entity_guid(ecs, zone_of(rt, e)) != rf_zone(RF_FAR_ZONE); ++i) kly_runtime_tick(rt);
    KLY_EXPECT(zone_instantiated(rt, RF_FAR_ZONE));
    KLY_EXPECT_EQ_U64(kly_entity_guid(ecs, zone_of(rt, e)), rf_zone(RF_FAR_ZONE));
    KLY_EXPECT(kly_get(ecs, e, KlyTransform)->pos.x == 20.0f); /* rebased into its new zone */
    KlySaveZoneInfo info;
    KLY_EXPECT(kly_save_zone_info(kly_runtime_save_state(rt), rf_zone(RF_FAR_ZONE), &info) && info.spawns == 1);
    kly_stream_hint_release(kly_runtime_streamer(rt), h);
    kly_runtime_destroy(rt);
}

/* Saving while loads are in flight settles streaming first, so a fresh
 * runtime loading the save continues exactly like the one that saved, and
 * a recording that contains the save replays exactly too. */
KLY_TEST(runtime_save_while_streaming_is_not_settled) {
    char root[512], recdir[512], path[600];
    rf_dir("unsettled-rec", recdir, sizeof recdir);
    snprintf(path, sizeof path, "%s/unsettled.krec", recdir);
    KlyRuntime *a = line_rt("unsettled", root, sizeof root, 2);
    KLY_REQUIRE(a != NULL);
    KlyEntity p = kly_runtime_new_game(a);
    KLY_REQUIRE(p);
    kly_get_mut(kly_runtime_ecs(a), p, KlyPlayer)->speed = 64.0f;
    KLY_REQUIRE(kly_runtime_record_start(a, path, KLY_DIGEST_ALL));
    RfInput in = { 0 };
    /* run until a tick leaves requests in flight */
    bool unsettled = false;
    for (int i = 0; i < 400 && !unsettled; ++i) {
        rf_drive(a, &in);
        kly_runtime_tick(a);
        unsettled = kly_runtime_tick_index(a) > 30 && !kly_runtime_settled(a);
    }
    KLY_REQUIRE(unsettled);
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    KLY_EXPECT(kly_runtime_settled(a));
    uint64_t save_tick = kly_runtime_tick_index(a);
    enum { N = 120 };
    static KlyStateDigest expect[N];
    memset(expect, 0, sizeof expect);
    for (int i = 0; i < N; ++i) {
        rf_drive(a, &in);
        kly_runtime_tick(a);
        kly_runtime_digest(a, KLY_DIGEST_PORTABLE, &expect[i]);
    }
    KLY_EXPECT(kly_runtime_record_stop(a));
    kly_runtime_destroy(a);

    KlyRuntime *b = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 3, .settings_path = "" });
    KLY_REQUIRE(b != NULL);
    KlySaveReport rep = { 0 };
    KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, &rep));
    kly_save_report_free(&rep);
    KLY_EXPECT_EQ_U64(kly_runtime_tick_index(b), save_tick);
    RfInput inb = { 0 };
    KlyStateDigest got = { 0 };
    int mismatches = 0;
    for (int i = 0; i < N; ++i) {
        rf_drive(b, &inb);
        kly_runtime_tick(b);
        kly_runtime_digest(b, KLY_DIGEST_PORTABLE, &got);
        if (got.hash != expect[i].hash && mismatches++ == 0) {
            KlyDigestCell x, y;
            if (kly_digest_first_diff(&expect[i], &got, &x, &y))
                fprintf(stderr, "    tick %llu: %s of %016llx differs\n", (unsigned long long)got.tick, x.name,
                        (unsigned long long)x.guid);
        }
    }
    KLY_EXPECT_EQ_INT(mismatches, 0);
    for (int i = 0; i < N; ++i) kly_digest_free(&expect[i]);
    kly_digest_free(&got);
    kly_bin_free(&save);
    kly_runtime_destroy(b);

    /* The recording repeats the save's settle at the same tick boundary. */
    KlyRuntime *r = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 1, .settings_path = "" });
    KLY_REQUIRE(r != NULL);
    KlyEntity rp = kly_runtime_new_game(r);
    KLY_REQUIRE(rp);
    kly_get_mut(kly_runtime_ecs(r), rp, KlyPlayer)->speed = 64.0f;
    KLY_REQUIRE(kly_runtime_replay_start(r, path, true));
    while (!kly_runtime_replay_finished(r)) kly_runtime_tick(r);
    KlyReplayResult res;
    kly_runtime_replay_result(r, &res);
    KLY_EXPECT(!res.diverged);
    if (res.diverged)
        fprintf(stderr, "    replay diverged at %llu: %s\n", (unsigned long long)res.tick, res.component);
    KLY_EXPECT(res.verified == res.ticks && res.ticks > N); /* every recorded tick, settle included */
    kly_runtime_destroy(r);
}

/* ---- presentation sources: environment and focus ---- */

/* Fog and exposure come from the world file's environment node, then from
 * the strongest KlyEnvironment in the world; depth of field from the
 * camera's KlyCameraFocus (a target entity wins over the distance). */
KLY_TEST(runtime_environment_and_focus_sources) {
    char root[512];
    rf_line_project(rf_dir("environment", root, sizeof root));
    {
        KlyProject *p = kly_project_load(root, NULL, NULL);
        KLY_REQUIRE(p != NULL);
        KlyWorld *w = kly_project_world(p, "Main");
        KLY_REQUIRE(w != NULL);
        KlyKdlDoc *x = kly_world_extras(w);
        KlyKdlNode *env = kly_kdl_add(x, &x->root, "environment");
        KlyKdlNode *fog = kly_kdl_add(x, env, "fog");
        kly_kdl_prop(x, fog, "density", kly_kdl_float(0.03));
        kly_kdl_prop(x, fog, "base_height", kly_kdl_float(-4));
        KlyKdlNode *alb = kly_kdl_add(x, fog, "albedo");
        kly_kdl_arg(x, alb, kly_kdl_float(0.5));
        kly_kdl_arg(x, alb, kly_kdl_float(0.6));
        kly_kdl_arg(x, alb, kly_kdl_float(0.7));
        kly_kdl_arg(x, kly_kdl_add(x, env, "exposure"), kly_kdl_float(1.5));
        KLY_REQUIRE(kly_project_save(p, root));
        kly_project_destroy(p);
    }
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = KLY_RUNTIME_NO_THREADS,
                                                           .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity player = kly_runtime_new_game(rt);
    KLY_REQUIRE(player);
    kly_runtime_tick(rt);
    KlyRuntimeEnvironment e;
    KLY_REQUIRE(kly_runtime_environment(rt, 0, &e));
    KLY_EXPECT_NEAR(e.fog_density, 0.03, 1e-6);
    KLY_EXPECT_NEAR(e.fog_base_height, -4, 1e-6);
    KLY_EXPECT_NEAR(e.fog_albedo.z, 0.7, 1e-6);
    KLY_EXPECT_NEAR(e.exposure, 1.5, 1e-6);
    KLY_EXPECT_NEAR(e.focus_distance, 0, 0); /* no KlyCameraFocus */
    /* a component in the world overrides the file; the higher priority wins */
    KlyEntity crate = rf_by_guid(rt, rf_crate_guid(0));
    KLY_REQUIRE(crate);
    KlyEnvironment strong = { .priority = 5, .fog_density = 0.002f, .fog_height_falloff = 0.1f };
    KlyEnvironment weak = { .priority = 1, .fog_density = 0.08f, .exposure = 0.5f };
    kly_set_id(ecs, crate, KLY_ID(KlyEnvironment), &weak);
    kly_set_id(ecs, player, KLY_ID(KlyEnvironment), &strong);
    KLY_REQUIRE(kly_runtime_environment(rt, 0, &e));
    KLY_EXPECT_NEAR(e.fog_density, 0.002, 1e-6);
    KLY_EXPECT_NEAR(e.fog_height_falloff, 0.1, 1e-6);
    KLY_EXPECT_NEAR(e.exposure, 0, 0);
    kly_remove(ecs, player, KlyEnvironment);
    KLY_REQUIRE(kly_runtime_environment(rt, 0, &e));
    KLY_EXPECT_NEAR(e.fog_density, 0.08, 1e-6);
    /* focus: a distance, then a target entity */
    KlyCameraFocus cf = { .distance = 7, .range = 2 };
    kly_set_id(ecs, player, KLY_ID(KlyCameraFocus), &cf);
    KLY_REQUIRE(kly_runtime_environment(rt, 0, &e));
    KLY_EXPECT_NEAR(e.focus_distance, 7, 1e-6);
    KLY_EXPECT_NEAR(e.focus_range, 2, 1e-6);
    kly_get_mut(ecs, player, KlyCameraFocus)->target = rf_crate_guid(0);
    KLY_REQUIRE(kly_runtime_environment(rt, 0, &e));
    KlyWorld *w;
    KlyGlobalPos pp, cp;
    KLY_REQUIRE(kly_runtime_entity_global(rt, player, &w, &pp) && kly_runtime_entity_global(rt, crate, &w, &cp));
    pp.local.y += 1.6f; /* the eye */
    KlyDVec3 a = kly_world_pos_to_d(w, pp), b = kly_world_pos_to_d(w, cp);
    double d = sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
    KLY_EXPECT_NEAR(e.focus_distance, d, 1e-3);
    kly_runtime_destroy(rt);
}

/* display.frame_cap gives frame loops their shortest frame; render.hlod.distance
 * moves the stream's HLOD threshold at the frame boundary. */
KLY_TEST(runtime_frame_cap_and_hlod_distance) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .workers = KLY_RUNTIME_NO_THREADS, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    KlySettings *s = kly_runtime_settings(rt);
    KLY_EXPECT_EQ_U64(kly_runtime_frame_min_ns(rt), 0); /* unlimited */
    KLY_REQUIRE(kly_setting_set_int(s, "display.frame_cap", 60));
    kly_runtime_frame_boundary(rt);
    KLY_EXPECT_EQ_U64(kly_runtime_frame_min_ns(rt), 16666666);
    /* the built-in upscaler is a capability, so the option can be chosen */
    KLY_EXPECT(kly_setting_set_enum(s, "render.aa.upscaler", "fsr"));
    KLY_REQUIRE(kly_setting_set_float(s, "render.hlod.distance", 2.0));
    kly_runtime_frame_boundary(rt);
    double v = 0;
    KLY_EXPECT(kly_setting_applied(s, "render.hlod.distance", &v) && v == 2.0);
    kly_runtime_destroy(rt);
}

/* The sky and grade: the world file's environment node with defaults for
 * what it leaves out, a KlyEnvironment overriding the fields it sets (0
 * keeps the world's), and a changed .kworld read again while the game
 * runs (hot reload). */
KLY_TEST(runtime_environment_sky_and_hot_reload) {
    char root[512];
    rf_line_project(rf_dir("environment-sky", root, sizeof root));
    {
        KlyProject *p = kly_project_load(root, NULL, NULL);
        KLY_REQUIRE(p != NULL);
        KlyWorld *w = kly_project_world(p, "Main");
        KLY_REQUIRE(w != NULL);
        KlyEnvironmentDesc e;
        kly_environment_default(&e);
        e.sky.time_of_day = 9.5f;
        e.sky.cloud_coverage = 0.6f;
        e.grade.saturation = 0.8f;
        kly_environment_write(&e, kly_world_extras(w), NULL);
        KLY_REQUIRE(kly_project_save(p, root));
        kly_project_destroy(p);
    }
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = KLY_RUNTIME_NO_THREADS,
                                                           .settings_path = "", .hot_reload = true });
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity player = kly_runtime_new_game(rt);
    KLY_REQUIRE(player);
    kly_runtime_tick(rt);
    KlyEnvironmentDesc d, dflt;
    kly_environment_default(&dflt);
    KLY_REQUIRE(kly_runtime_environment_desc(rt, 0, &d));
    KLY_EXPECT_NEAR(d.sky.time_of_day, 9.5, 1e-6);
    KLY_EXPECT_NEAR(d.sky.cloud_coverage, 0.6, 1e-6);
    KLY_EXPECT_NEAR(d.sky.turbidity, dflt.sky.turbidity, 0);
    KLY_EXPECT_NEAR(d.grade.saturation, 0.8, 1e-6);
    KLY_EXPECT(d.grading);
    /* a component overrides what it sets */
    KlyEnvironment ev = { .time_of_day = 18.5f, .cloud_coverage = -1.0f, .grade_temperature = -0.4f, .exposure = 1.2f };
    kly_set_id(ecs, player, KLY_ID(KlyEnvironment), &ev);
    KLY_REQUIRE(kly_runtime_environment_desc(rt, 0, &d));
    KLY_EXPECT_NEAR(d.sky.time_of_day, 18.5, 1e-6);
    KLY_EXPECT_NEAR(d.sky.cloud_coverage, 0.0, 0); /* below 0: clear */
    KLY_EXPECT_NEAR(d.grade.temperature, -0.4, 1e-6);
    KLY_EXPECT_NEAR(d.grade.saturation, 0.8, 1e-6); /* kept */
    KLY_EXPECT_NEAR(d.exposure, 1.2, 1e-6);
    kly_get_mut(ecs, player, KlyEnvironment)->sun_direction = kly_v3(0, 1, 0);
    KLY_REQUIRE(kly_runtime_environment_desc(rt, 0, &d));
    KLY_EXPECT(d.sky.time_of_day < 0);
    kly_remove(ecs, player, KlyEnvironment);
    /* hot reload: the first poll notes the file, an edit is read at the next */
    for (int i = 0; i < 31; ++i) kly_runtime_frame_boundary(rt);
    KlyStrBuf path = { 0 };
    kly_project_world_path(kly_runtime_world(rt, "Main"), root, &path);
    size_t size;
    char *text = kly_fs_read(kly_sb_cstr(&path), &size);
    KLY_REQUIRE(text != NULL);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KLY_REQUIRE(kly_kdl_parse(&doc, (KlyStr){ text, size }));
    kly_free(text);
    for (KlyKdlNode *c = doc.root.first_child; c; c = c->next)
        if (strcmp(c->name, "environment") == 0) c->name = "environment_before";
    KlyEnvironmentDesc e;
    kly_environment_default(&e);
    e.sky.time_of_day = 13.0f;
    kly_environment_write(&e, &doc, NULL);
    KLY_REQUIRE(kly_kdl_write_file(&doc, kly_sb_cstr(&path)));
    kly_kdl_free(&doc);
    KLY_REQUIRE(kly_runtime_environment_desc(rt, 0, &d));
    KLY_EXPECT_NEAR(d.sky.time_of_day, 9.5, 1e-6); /* not polled yet */
    for (int i = 0; i < 31; ++i) kly_runtime_frame_boundary(rt);
    KLY_REQUIRE(kly_runtime_environment_desc(rt, 0, &d));
    KLY_EXPECT_NEAR(d.sky.time_of_day, 13.0, 1e-6);
    kly_sb_free(&path);
    kly_runtime_destroy(rt);
}
