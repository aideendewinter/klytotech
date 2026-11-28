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

/* The Main world's physics state and the player's pose (the example's
 * other world, behind a portal, isn't brought back by a load's settle:
 * see known issues). */
static uint64_t main_physics(KlyRuntime *rt, KlyEntity p) {
    RtWorld *rw = rt_world(rt, kly_runtime_world(rt, "Main"));
    uint64_t h = rw && rw->physics ? kly_physics_world_state_hash(rw->physics) : 0;
    const KlyTransform *t = ptr(rt, p);
    return t ? kly_hash_bytes(&t->pos, sizeof t->pos, h) : h;
}

/* Saved while the player walks across the hall's floor tiles towards its
 * west wall: a fresh runtime loading the save continues exactly, physics
 * state and body ids included (tile chunk bodies are made again with their
 * saved ids, the character controller with its contacts). */
KLY_TEST(runtime_save_continues_tile_physics_exactly) {
    char root[512];
    KlyRuntime *a = example_runtime("tile-save", root, sizeof root);
    KLY_REQUIRE(a != NULL);
    KlyEntity p = walker(a, "Main", kly_v3(9.0f, 0.2f, 17.0f));
    KLY_REQUIRE(p);
    remove_doors(a);
    kly_runtime_run_ticks(a, 20);
    rf_key(a, KLY_KEY_A, true);
    kly_runtime_run_ticks(a, 30);
    KLY_EXPECT(kly_runtime_physics_stats(a).tile_bodies >= 8);
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    uint64_t guid = kly_entity_guid(kly_runtime_ecs(a), p);
    enum { N = 150 };
    static uint64_t expect[N];
    rf_key(a, KLY_KEY_A, true); /* as the loading runtime does: the key isn't saved */
    for (int i = 0; i < N; ++i) {
        if (i == 90) rf_key(a, KLY_KEY_A, false); /* by then against the wall */
        kly_runtime_tick(a);
        expect[i] = main_physics(a, p);
    }
    float x = ptr(a, p)->pos.x;
    KLY_EXPECT(x > 5.2f && x < 6.0f);
    kly_runtime_destroy(a);

    KlyRuntime *b = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 4, .settings_path = "",
                                                          .assets = true, .cook_assets = true });
    KLY_REQUIRE(b != NULL);
    KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL));
    KlyRuntimePhysicsStats st = kly_runtime_physics_stats(b);
    KLY_EXPECT(st.restored >= 9); /* tile chunks, the player's controller */
    KLY_EXPECT_EQ_INT(st.unrestored, 0);
    KlyEntity pb = rf_by_guid(b, guid);
    KLY_REQUIRE(pb);
    rf_key(b, KLY_KEY_A, true);
    int mismatches = 0;
    for (int i = 0; i < N; ++i) {
        if (i == 90) rf_key(b, KLY_KEY_A, false);
        kly_runtime_tick(b);
        if (main_physics(b, pb) != expect[i] && mismatches++ == 0) fprintf(stderr, "    tick %d after the save differs\n", i);
    }
    KLY_EXPECT_EQ_INT(mismatches, 0);
    kly_runtime_destroy(b);
    kly_bin_free(&save);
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

/* Heightfield and compound asset colliders come from the cooked meshes too:
 * the crate's top as a heightfield, one hull per mesh node as a compound
 * (which moving bodies keep). A two-node copy of the crate makes a real
 * compound (Jolt folds a one-part compound into its part). */
KLY_TEST(runtime_heightfield_and_compound_colliders_from_meshes) {
    char root[512];
    rf_copy_example(rf_dir("asset-hf", root, sizeof root));
    char path[600];
    snprintf(path, sizeof path, "%s/assets/kit/crate.gltf", root);
    size_t n;
    char *src = kly_fs_read(path, &n);
    KLY_REQUIRE(src);
    const char *scene = "\"scenes\": [{\"nodes\": [0]}]", *node = "\"mesh\": 0}]";
    char *at_scene = strstr(src, scene), *at_node = strstr(src, "\"nodes\": [{");
    at_node = at_node ? strstr(at_node, node) : NULL;
    KLY_REQUIRE(at_scene && at_node && at_scene < at_node);
    KlyStrBuf two = { 0 };
    kly_sb_append(&two, (KlyStr){ src, (size_t)(at_scene - src) });
    kly_sb_append_c(&two, "\"scenes\": [{\"nodes\": [0, 1]}]");
    const char *mid = at_scene + strlen(scene);
    kly_sb_append(&two, (KlyStr){ mid, (size_t)(at_node - mid) });
    kly_sb_append_c(&two, "\"mesh\": 0}, {\"name\": \"crate_b\", \"mesh\": 0, \"translation\": [2.0, 0.0, 0.0]}]");
    kly_sb_append_c(&two, at_node + strlen(node));
    snprintf(path, sizeof path, "%s/assets/kit/crate_pair.gltf", root);
    KLY_REQUIRE(kly_fs_write(path, two.data, two.len));
    kly_sb_free(&two);
    kly_free(src);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .assets = true, .cook_assets = true });
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KLY_REQUIRE(walker(rt, "Main", kly_v3(17.0f, 0.2f, 17.0f))); /* streams the hall in */
    uint64_t crate = kly_assets_find(kly_runtime_assets(rt), "kit/crate.gltf");
    uint64_t pair = kly_assets_find(kly_runtime_assets(rt), "kit/crate_pair.gltf");
    KLY_REQUIRE(crate != 0 && pair != 0);
    kly_runtime_run_ticks(rt, 2);
    KlyEntity hall = kly_world_zone_entity(kly_runtime_world(rt, "Main"), kly_zone_key("Main", kly_iv3(0, 0, 0)));
    static const uint32_t types[4] = { KLY_SHAPE_HEIGHTFIELD, KLY_SHAPE_COMPOUND, KLY_SHAPE_COMPOUND, KLY_SHAPE_COMPOUND };
    static const uint32_t motions[4] = { KLY_MOTION_STATIC, KLY_MOTION_STATIC, KLY_MOTION_DYNAMIC, KLY_MOTION_STATIC };
    uint64_t assets[4] = { crate, pair, pair, crate };
    KlyEntity e[4];
    for (int i = 0; i < 4; ++i) {
        e[i] = kly_entity_new(ecs);
        kly_ensure(ecs, e[i], KlyTransform)->pos = kly_v3(4.0f + 4.0f * (float)i, i == 2 ? 3.0f : 0.7f, 6.0f);
        KlyRigidBody rb = kly_rigid_body_default((KlyMotionType)motions[i]);
        kly_set_id(ecs, e[i], KLY_ID(KlyRigidBody), &rb);
        kly_set(ecs, e[i], KlyCollider, { .type = types[i], .asset = assets[i] });
        kly_add_id(ecs, e[i], kly_pair(KLY_ID(InZone), hall));
    }
    kly_runtime_run_ticks(rt, 90);
    KlyPhysicsWorld *pw = kly_runtime_physics_world(rt, kly_runtime_world(rt, "Main"));
    const KlyShape *shape[4];
    for (int i = 0; i < 4; ++i) {
        const KlyPhysicsHandle *h = kly_get(ecs, e[i], KlyPhysicsHandle);
        KLY_REQUIRE(h);
        shape[i] = kly_physics_body_shape(pw, h->body);
        KLY_REQUIRE(shape[i]);
    }
    /* the crate's top surface: a 1 m square at y = 0.5 */
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(shape[0]), KLY_SHAPE_HEIGHTFIELD);
    KlyAabb hb = kly_physics_shape_bounds(shape[0]);
    KLY_EXPECT_NEAR(hb.max.y, 0.5, 0.01);
    KLY_EXPECT_NEAR(hb.max.x - hb.min.x, 1.0, 0.01);
    KLY_EXPECT_NEAR(hb.max.z - hb.min.z, 1.0, 0.01);
    /* two crates 2 m apart: a compound spanning both, static and moving alike */
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(shape[1]), KLY_SHAPE_COMPOUND);
    KLY_EXPECT(shape[1] == shape[2]);
    KlyAabb cb = kly_physics_shape_bounds(shape[1]);
    KLY_EXPECT_NEAR(cb.max.x - cb.min.x, 3.0, 0.12);
    KLY_EXPECT_NEAR(cb.max.y, 0.5, 0.06);
    /* a one-part compound is its hull */
    KLY_EXPECT_EQ_INT(kly_physics_shape_type(shape[3]), KLY_SHAPE_CONVEX_HULL);
    /* the dynamic compound fell and rests on the floor */
    KLY_EXPECT_NEAR(kly_get(ecs, e[2], KlyTransform)->pos.y, 0.7, 0.05);
    kly_runtime_destroy(rt);
}

/* The built-in player moves relative to the yaw of the camera view 0
 * follows: pitch doesn't tilt the motion, zone_axes keeps the zone's axes,
 * and with the view on the player itself (its eye turns with it) input
 * stays on the zone's axes. */
KLY_TEST(runtime_player_input_is_camera_relative) {
    char root[512];
    KlyRuntime *rt = example_runtime("cam-rel", root, sizeof root);
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Main", .pos = kly_v3(16, 3, 16),
                                                                 .no_body = true });
    KLY_REQUIRE(p);
    kly_runtime_settle(rt, 0);
    /* view on the player: turning it doesn't turn the input */
    kly_get_mut(ecs, p, KlyTransform)->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), KLY_PI * 0.5f);
    KlyVec3 a = ptr(rt, p)->pos;
    hold(rt, KLY_KEY_W, 30);
    KlyVec3 b = ptr(rt, p)->pos;
    KLY_EXPECT(b.z < a.z - 1.0f);
    KLY_EXPECT_NEAR(b.x, a.x, 1e-3);
    /* a camera turned a quarter left, looking 60 degrees down: forward is -X */
    KlyEntity cam = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, cam, 0xca3e7a);
    kly_entity_set_name(ecs, cam, "cam");
    KlyQuat yaw = kly_quat_axis_angle(kly_v3(0, 1, 0), KLY_PI * 0.5f);
    kly_ensure(ecs, cam, KlyTransform)->rot = kly_quat_mul(yaw, kly_quat_axis_angle(kly_v3(1, 0, 0), -KLY_PI / 3));
    kly_add_id(ecs, cam, kly_pair(KLY_ID(InZone), kly_target(ecs, p, KLY_ID(InZone), 0)));
    kly_runtime_view_follow_camera(rt, 0, "cam");
    kly_runtime_run_ticks(rt, 1);
    hold(rt, KLY_KEY_W, 30);
    KlyVec3 c = ptr(rt, p)->pos;
    KLY_EXPECT(c.x < b.x - 1.0f);
    KLY_EXPECT_NEAR(c.z, b.z, 1e-3);
    KLY_EXPECT_NEAR(c.y, b.y, 1e-3);
    hold(rt, KLY_KEY_D, 30); /* right of a camera facing -X is -Z */
    KlyVec3 d = ptr(rt, p)->pos;
    KLY_EXPECT(d.z < c.z - 1.0f);
    KLY_EXPECT_NEAR(d.x, c.x, 1e-3);
    /* zone axes on request */
    kly_get_mut(ecs, p, KlyPlayer)->zone_axes = true;
    hold(rt, KLY_KEY_W, 30);
    KlyVec3 e = ptr(rt, p)->pos;
    KLY_EXPECT(e.z < d.z - 1.0f);
    KLY_EXPECT_NEAR(e.x, d.x, 1e-3);
    kly_runtime_destroy(rt);
}
