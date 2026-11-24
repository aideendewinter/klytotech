/* Runtime physics content: character controllers, static colliders from
 * solved tiles (walls stop the player, door openings let it through, edits
 * rebuild only the chunks they touch) and asset-backed colliders. */
#include "runtime_fixtures.h"
#include "runtime/runtime_internal.h"

#include <math.h>

static KlyEntity walker(KlyRuntime *rt, const char *world, KlyVec3 pos) {
    KlyEntity p = kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = world, .pos = pos, .walk = true });
    if (p) kly_runtime_settle(rt, 0);
    return p;
}

static const KlyTransform *ptr(KlyRuntime *rt, KlyEntity p) { return kly_get(kly_runtime_ecs(rt), p, KlyTransform); }

static void hold(KlyRuntime *rt, KlyKey key, uint64_t ticks) {
    rf_key(rt, key, true);
    kly_runtime_run_ticks(rt, ticks);
    rf_key(rt, key, false);
    kly_runtime_run_ticks(rt, 1);
}

/* ---- characters on authored colliders ---- */

KLY_TEST(runtime_character_walks_on_floors_and_stops_at_a_box_wall) {
    char root[512];
    rf_line_project(rf_dir("char-wall", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = walker(rt, "Main", kly_v3(64, 0, 64));
    KLY_REQUIRE(p);
    /* a static wall 6 m east of the player, across its path */
    KlyEntity wall = kly_entity_new(ecs);
    kly_ensure(ecs, wall, KlyTransform)->pos = kly_v3(70.5f, 1.5f, 64);
    KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_STATIC);
    kly_set_id(ecs, wall, KLY_ID(KlyRigidBody), &rb);
    kly_set(ecs, wall, KlyCollider, { .type = KLY_SHAPE_BOX, .half_extents = { 0.5f, 1.5f, 4 } });
    kly_add_id(ecs, wall, kly_pair(KLY_ID(InZone), kly_world_zone_entity(kly_runtime_world(rt, "Main"), rf_zone(0))));
    kly_runtime_run_ticks(rt, 30); /* lands on the floor */
    KLY_EXPECT(kly_runtime_physics_stats(rt).characters == 1);
    const KlyCharacterBody *cb = kly_get(ecs, p, KlyCharacterBody);
    KLY_REQUIRE(cb != NULL);
    KLY_EXPECT_EQ_INT(cb->ground, KLY_GROUND_ON_GROUND);
    KLY_EXPECT_NEAR(ptr(rt, p)->pos.y, 0.0, 0.05);
    hold(rt, KLY_KEY_D, 120); /* 2 s at 5 m/s would reach x = 74 */
    float x = ptr(rt, p)->pos.x;
    KLY_EXPECT(x > 68.5f && x < 69.7f); /* the capsule's radius short of the wall's face at x = 70 */
    KLY_EXPECT_NEAR(ptr(rt, p)->pos.z, 64.0, 0.01);
    /* back the other way, freely */
    hold(rt, KLY_KEY_A, 60);
    KLY_EXPECT_NEAR(ptr(rt, p)->pos.x, x - 5.0, 0.2);
    kly_runtime_destroy(rt);
}

static KlyCharacter *character_of(KlyRuntime *rt, KlyEntity e) {
    kly_vec_foreach(RtCharacter, c, &rt->chars) if (c->e == e) return c->ch;
    return NULL;
}

/* Characters are ordered by GUID >> 1; two GUIDs that differ only in the
 * lowest bit share that key and must still keep their own controller. */
KLY_TEST(runtime_characters_with_adjacent_guids_keep_their_controllers) {
    char root[512];
    rf_line_project(rf_dir("char-guids", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    KlyEntity a = kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Main", .pos = kly_v3(60, 0, 64), .walk = true,
                                                                 .guid = 0x100, .view = 0 });
    KlyEntity b = kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Main", .pos = kly_v3(68, 0, 64), .walk = true,
                                                                 .guid = 0x101, .view = 1 });
    KLY_REQUIRE(a && b);
    kly_runtime_settle(rt, 0);
    kly_runtime_run_ticks(rt, 2);
    KlyCharacter *ca = character_of(rt, a), *cb = character_of(rt, b);
    KLY_REQUIRE(ca && cb && ca != cb);
    /* State only a surviving controller keeps (the runtime never sets it;
     * a recreated one, even at a reused address, starts unrotated). */
    KlyQuat turn = kly_quat_axis_angle(kly_v3(0, 1, 0), 1.0f);
    kly_physics_character_set_rotation(ca, turn);
    kly_physics_character_set_rotation(cb, turn);
    for (int i = 0; i < 4; ++i) {
        kly_runtime_run_ticks(rt, 1);
        KLY_EXPECT_EQ_INT(rt->chars.len, 2);
        KlyCharacter *na = character_of(rt, a), *nb = character_of(rt, b);
        KLY_REQUIRE(na && nb);
        KLY_EXPECT_NEAR(kly_physics_character_rotation(na).y, turn.y, 1e-6);
        KLY_EXPECT_NEAR(kly_physics_character_rotation(nb).y, turn.y, 1e-6);
    }
    kly_runtime_destroy(rt);
}

/* ---- tile colliders in the example project ---- */

static KlyRuntime *example_runtime(const char *name, char *root, size_t cap) {
    rf_copy_example(rf_dir(name, root, cap));
    return kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                 .assets = true, .cook_assets = true });
}

/* A door between the Entrance Hall and the Gallery: the shared wall is the
 * tile column x = 14; returns the door's centre (zone-local metres). */
static bool hall_door(KlyRuntime *rt, KlyVec3 *out) {
    KlyWorld *w = kly_runtime_world(rt, "Main");
    const KlyTileset *ts = kly_runtime_tileset(rt, "interior");
    KlyTileGrid *g = kly_runtime_tiles(rt, w);
    int32_t wd = kly_tileset_find_tile(ts, "wall_door"), door = kly_tileset_find_tile(ts, "door");
    for (int32_t z = 0; z < 16; ++z)
        if (kly_tile_grid_get(g, 14, 0, z, KLY_TILE_LAYER_STRUCTURE).tile == (uint16_t)wd &&
            kly_tile_grid_get(g, 14, 0, z, KLY_TILE_LAYER_OPENING).tile == (uint16_t)door) {
            *out = kly_v3(14.5f * 2.0f, 0.2f, ((float)z + 0.5f) * 2.0f);
            return true;
        }
    return false;
}

/* The example's doors are gameplay entities (the game module opens them);
 * without the module they would stay shut. */
static void remove_doors(KlyRuntime *rt) {
    for (uint64_t g = 0x4a41430000000310ull; g < 0x4a41430000000320ull; ++g) {
        KlyEntity d = rf_by_guid(rt, g);
        if (d) kly_entity_delete(kly_runtime_ecs(rt), d);
    }
}

KLY_TEST(runtime_tile_walls_stop_the_player_and_door_openings_let_it_through) {
    char root[512];
    KlyRuntime *rt = example_runtime("tile-walls", root, sizeof root);
    KLY_REQUIRE(rt != NULL);
    KlyEntity p = walker(rt, "Main", kly_v3(17.0f, 0.2f, 17.0f));
    KLY_REQUIRE(p);
    remove_doors(rt);
    KlyRuntimePhysicsStats st = kly_runtime_physics_stats(rt);
    /* Entrance Hall and Gallery (and the Library behind) have tiles: 4 chunks each */
    KLY_EXPECT(st.tile_chunks >= 8);
    KLY_EXPECT(st.tile_bodies >= 8);
    kly_runtime_run_ticks(rt, 20);
    KLY_EXPECT_NEAR(ptr(rt, p)->pos.y, 0.2, 0.05); /* standing on the floor tiles */
    /* West: the hall's west wall (tile column x = 2, a slab at x = 4.8..5.2) */
    hold(rt, KLY_KEY_A, 240);
    float x = ptr(rt, p)->pos.x;
    KLY_EXPECT(x > 5.2f && x < 6.0f);
    /* East through the door into the Gallery */
    KlyVec3 door;
    KLY_REQUIRE(hall_door(rt, &door));
    KlyTransform *t = kly_get_mut(kly_runtime_ecs(rt), p, KlyTransform);
    t->pos = kly_v3(door.x - 4.0f, 0.2f, door.z);
    kly_runtime_run_ticks(rt, 5);
    hold(rt, KLY_KEY_D, 120);
    KLY_EXPECT(ptr(rt, p)->pos.x > door.x + 3.0f || kly_entity_guid(kly_runtime_ecs(rt),
                                                       kly_target(kly_runtime_ecs(rt), p, KLY_ID(InZone), 0)) !=
                                                       kly_zone_key("Main", kly_iv3(0, 0, 0)));
    KLY_EXPECT_NEAR(ptr(rt, p)->pos.z, door.z, 0.05);
    /* The same walk 3 m to the side ends at the wall. */
    t = kly_get_mut(kly_runtime_ecs(rt), p, KlyTransform);
    kly_add_id(kly_runtime_ecs(rt), p, kly_pair(KLY_ID(InZone),
                                                kly_world_zone_entity(kly_runtime_world(rt, "Main"),
                                                                      kly_zone_key("Main", kly_iv3(0, 0, 0)))));
    t->pos = kly_v3(door.x - 4.0f, 0.2f, door.z + (door.z > 16 ? -3.0f : 3.0f));
    kly_runtime_run_ticks(rt, 5);
    hold(rt, KLY_KEY_D, 120);
    KLY_EXPECT(ptr(rt, p)->pos.x < door.x - 0.5f);
    kly_runtime_destroy(rt);
}

KLY_TEST(runtime_tile_edits_rebuild_only_the_chunks_they_touch) {
    char root[512];
    KlyRuntime *rt = example_runtime("tile-edit", root, sizeof root);
    KLY_REQUIRE(rt != NULL);
    KlyEntity p = walker(rt, "Main", kly_v3(17.0f, 0.2f, 17.0f));
    KLY_REQUIRE(p);
    kly_runtime_run_ticks(rt, 10);
    KlyRuntimePhysicsStats before = kly_runtime_physics_stats(rt);
    KlyWorld *w = kly_runtime_world(rt, "Main");
    KlyTileGrid *g = kly_runtime_tiles(rt, w);
    /* Knock out the west wall in front of the player (tile column x = 2, z = 8). */
    KlyCellBox cell = kly_cell_box(2, 0, 8, 3, 4, 9);
    for (int32_t y = 0; y < 4; ++y) kly_tile_grid_set(g, 2, y, 8, KLY_TILE_LAYER_STRUCTURE, KLY_TILE_CELL_NONE);
    kly_runtime_tiles_changed(rt, w, cell);
    /* touching a chunk whose content did not change rebuilds nothing */
    kly_runtime_tiles_changed(rt, w, kly_cell_box(10, 0, 10, 11, 1, 11));
    kly_runtime_tick(rt);
    KlyRuntimePhysicsStats after = kly_runtime_physics_stats(rt);
    KLY_EXPECT_EQ_U64(after.tile_builds, before.tile_builds + 1);
    KLY_EXPECT_EQ_INT(after.tile_chunks, before.tile_chunks);
    /* the gap lets the player out of the hall */
    hold(rt, KLY_KEY_A, 200); /* 16.7 m: through the gap, off the slab's edge at x = 0 */
    KlyGlobalPos gp;
    KLY_REQUIRE(kly_runtime_entity_global(rt, p, NULL, &gp));
    KLY_EXPECT(kly_world_pos_to_d(w, gp).x < 3.0); /* west of the wall line (x = 5) */
    kly_runtime_destroy(rt);
}

/* ---- asset-backed colliders ---- */

KLY_TEST(runtime_asset_colliders_are_built_from_cooked_meshes_and_cached) {
    char root[512];
    KlyRuntime *rt = example_runtime("asset-col", root, sizeof root);
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = walker(rt, "Main", kly_v3(17.0f, 0.2f, 17.0f));
    KLY_REQUIRE(p);
    uint64_t crate = kly_assets_find(kly_runtime_assets(rt), "kit/crate.gltf");
    KLY_REQUIRE(crate != 0);
    kly_runtime_run_ticks(rt, 2);
    uint32_t shapes_before = kly_runtime_physics_stats(rt).asset_shapes; /* the portals' frames */
    KlyEntity hall = kly_world_zone_entity(kly_runtime_world(rt, "Main"), kly_zone_key("Main", kly_iv3(0, 0, 0)));
    /* two static mesh crates in the player's way (the same cached shape) */
    KlyEntity walls[2];
    for (int i = 0; i < 2; ++i) {
        walls[i] = kly_entity_new(ecs);
        kly_ensure(ecs, walls[i], KlyTransform)->pos = kly_v3(20.0f, 0.7f, 17.0f + (float)i);
        KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_STATIC);
        kly_set_id(ecs, walls[i], KLY_ID(KlyRigidBody), &rb);
        kly_set(ecs, walls[i], KlyCollider, { .type = KLY_SHAPE_MESH, .asset = crate });
        kly_add_id(ecs, walls[i], kly_pair(KLY_ID(InZone), hall));
    }
    /* and a dynamic one: convex hull whatever the type says */
    KlyEntity box = kly_entity_new(ecs);
    kly_ensure(ecs, box, KlyTransform)->pos = kly_v3(12.0f, 3.0f, 12.0f);
    KlyRigidBody db = kly_rigid_body_default(KLY_MOTION_DYNAMIC);
    kly_set_id(ecs, box, KLY_ID(KlyRigidBody), &db);
    kly_set(ecs, box, KlyCollider, { .type = KLY_SHAPE_MESH, .asset = crate });
    kly_add_id(ecs, box, kly_pair(KLY_ID(InZone), hall));
    kly_runtime_run_ticks(rt, 90);
    KlyRuntimePhysicsStats st = kly_runtime_physics_stats(rt);
    KLY_EXPECT_EQ_INT(st.asset_shapes, shapes_before + 2); /* mesh + hull, each built once */
    KLY_EXPECT(kly_get(ecs, walls[0], KlyPhysicsHandle) && kly_get(ecs, walls[1], KlyPhysicsHandle));
    KlyPhysicsWorld *pw = kly_runtime_physics_world(rt, kly_runtime_world(rt, "Main"));
    KLY_EXPECT(kly_physics_body_shape(pw, kly_get(ecs, walls[0], KlyPhysicsHandle)->body) ==
               kly_physics_body_shape(pw, kly_get(ecs, walls[1], KlyPhysicsHandle)->body));
    KLY_EXPECT(kly_physics_shape_type(kly_physics_body_shape(pw, kly_get(ecs, box, KlyPhysicsHandle)->body)) ==
               KLY_SHAPE_CONVEX_HULL);
    /* the falling crate came to rest on the floor tiles (its half size is 0.5) */
    KLY_EXPECT_NEAR(kly_get(ecs, box, KlyTransform)->pos.y, 0.7, 0.05);
    /* the player stops at the crates' west face (x = 19.5) */
    hold(rt, KLY_KEY_D, 90);
    float x = ptr(rt, p)->pos.x;
    KLY_EXPECT(x > 18.7f && x < 19.2f);
    kly_runtime_destroy(rt);
}
