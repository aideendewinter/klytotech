/* Runtime physics content: character controllers, static colliders from
 * solved tiles (walls stop the player, door openings let it through, edits
 * rebuild only the chunks they touch) and asset-backed colliders. */
#include "runtime_fixtures.h"
#include "runtime/runtime_internal.h"
#include "kly/timeline.h"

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
 * tile column x = 11; returns the door's centre (zone-local metres). */
static bool hall_door(KlyRuntime *rt, KlyVec3 *out) {
    KlyWorld *w = kly_runtime_world(rt, "Main");
    const KlyTileset *ts = kly_runtime_tileset(rt, "interior");
    KlyTileGrid *g = kly_runtime_tiles(rt, w);
    int32_t wd = kly_tileset_find_tile(ts, "wall_door"), door = kly_tileset_find_tile(ts, "door");
    for (int32_t z = 0; z < 16; ++z)
        if (kly_tile_grid_get(g, 11, 0, z, KLY_TILE_LAYER_STRUCTURE).tile == (uint16_t)wd &&
            kly_tile_grid_get(g, 11, 0, z, KLY_TILE_LAYER_OPENING).tile == (uint16_t)door) {
            *out = kly_v3(11.5f * 2.0f, 0.2f, ((float)z + 0.5f) * 2.0f);
            return true;
        }
    return false;
}

/* The example's doors are gameplay entities that the door tiles spawn (the
 * game module opens them); without the module they would stay shut. */
static void remove_doors(KlyRuntime *rt) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    for (uint32_t i = 1; i < kly_entity_count(ecs) + 4096; ++i) {
        KlyEntity d = kly_entity_from_index(ecs, i);
        if (d && kly_entity_alive(ecs, d) && kly_entity_name(ecs, d) && !strcmp(kly_entity_name(ecs, d), "door"))
            kly_entity_delete(ecs, d);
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

enum { SAVE_DIGEST = KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS };

#define INTRO_DIRECTOR_GUID 5350631499571922435ull
#define INTRO_CAMERA_GUID 5350631499571922434ull
#define GREETER_GUID 5350631499571922176ull
#define MAIN_CAMERA_GUID 5350631499571922432ull

/* The example's intro cutscene is still playing (its dolly track, an
 * overlay on the intro camera's KlyCamDolly.position, and its camera track
 * on the main camera's brain). */
static bool intro_playing(KlyRuntime *rt) {
    KlyEntity d = rf_by_guid(rt, INTRO_DIRECTOR_GUID);
    const KlyDirector *dir = d ? kly_get(kly_runtime_ecs(rt), d, KlyDirector) : NULL;
    return dir && !dir->finished && dir->time > 0.0f;
}

/* Ticks run, digests compared with expect: mismatches (the first named). */
static int digests_differ(const KlyStateDigest *expect, const KlyStateDigest *got, int i, const char *what) {
    if (got->hash == expect->hash) return 0;
    KlyDigestCell x, y;
    if (kly_digest_first_diff(expect, got, &x, &y))
        fprintf(stderr, "    %s: tick %d after the save: %s of %016llx differs\n", what, i, x.name, (unsigned long long)x.guid);
    return 1;
}

/* Saved while the player walks across the hall's floor tiles towards its
 * west wall: a fresh runtime loading the save continues exactly, physics
 * state and body ids included (tile chunk bodies are made again with their
 * saved ids, the character controller with its contacts), in every world:
 * Outdoors, resident only through the hall's portal, comes back with its
 * state at the load's settle. It saves during the intro cutscene, whose
 * tracks blend from rest values the save carries. */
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
    KLY_EXPECT(intro_playing(a));
    KLY_EXPECT(kly_runtime_physics_stats(a).tile_bodies >= 8);
    KlyWorld *outdoors = kly_runtime_world(a, "Outdoors");
    KLY_REQUIRE(outdoors);
    KLY_EXPECT(kly_runtime_physics_world(a, outdoors) != NULL); /* resident through the portal */
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    uint64_t guid = kly_entity_guid(kly_runtime_ecs(a), p);
    enum { N = 150 };
    static KlyStateDigest expect[N];
    memset(expect, 0, sizeof expect);
    rf_key(a, KLY_KEY_A, true); /* as the loading runtime does: the key isn't saved */
    for (int i = 0; i < N; ++i) {
        if (i == 90) rf_key(a, KLY_KEY_A, false); /* by then against the wall */
        kly_runtime_tick(a);
        kly_runtime_digest(a, SAVE_DIGEST, &expect[i]);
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
    KLY_EXPECT(kly_runtime_physics_world(b, kly_runtime_world(b, "Outdoors")) != NULL); /* back before the next tick */
    KlyEntity pb = rf_by_guid(b, guid);
    KLY_REQUIRE(pb);
    rf_key(b, KLY_KEY_A, true);
    int mismatches = 0;
    KlyStateDigest got = { 0 };
    for (int i = 0; i < N; ++i) {
        if (i == 90) rf_key(b, KLY_KEY_A, false);
        kly_runtime_tick(b);
        kly_runtime_digest(b, SAVE_DIGEST, &got);
        if (digests_differ(&expect[i], &got, i, "fresh runtime")) mismatches++;
    }
    KLY_EXPECT_EQ_INT(mismatches, 0);
    kly_digest_free(&got);
    kly_runtime_destroy(b);
    for (int i = 0; i < N; ++i) kly_digest_free(&expect[i]);
    kly_bin_free(&save);
}

/* ---- portal ghosts in saves ---- */

#define GHOST_CRATE_GUID 0x6d6f766572ull
enum { GHOST_TICKS = 150 };

static KlyRuntime *ghost_runtime(const char *root, uint32_t workers) {
    return kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = "",
                                                 .assets = true, .cook_assets = true });
}

/* The player in front of the hall's portal (the meadow behind it, in
 * Outdoors, is resident only through it) and a small crate gliding into
 * the portal (no gravity): it straddles the plane (a ghost in Outdoors),
 * crosses (the ghost changes sides) and leaves it. */
static KlyEntity ghost_scene(KlyRuntime *rt) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    if (!kly_runtime_new_game(rt)) return 0;
    KlyTransform *pt = kly_get_mut(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), KlyTransform);
    pt->pos = kly_v3(10, 0.2f, 25); /* the portal is at (10, 0.2, 20), facing +Z */
    pt->rot = kly_quat_identity();
    kly_runtime_run_ticks(rt, 10); /* the intro plays on: these save during it */
    KlyWorld *main_w = kly_runtime_world(rt, "Main");
    KlyEntity c = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, c, GHOST_CRATE_GUID);
    kly_add_id(ecs, c, kly_pair(KLY_ID(InZone), kly_world_zone_entity(main_w, kly_world_zone_at_cell(main_w, kly_iv3(0, 0, 0)))));
    kly_add_id(ecs, c, kly_pair(KLY_ID(InWorld), kly_world_entity(main_w)));
    kly_set(ecs, c, KlyTransform, { .pos = { 10.0f, 1.2f, 20.8f }, .rot = { 0, 0, 0, 1 }, .scale = { 1, 1, 1 } });
    KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_DYNAMIC);
    rb.gravity_factor = 0.0f;
    rb.linear_velocity = kly_v3(0, 0, -1.0f);
    rb.allow_sleeping = false;
    kly_set_id(ecs, c, KLY_ID(KlyRigidBody), &rb);
    kly_set(ecs, c, KlyCollider, { .type = KLY_SHAPE_BOX, .half_extents = { 0.2f, 0.2f, 0.2f } });
    kly_set(ecs, c, KlyPortalTraveller, { .prev_world = 0 });
    kly_save_set_profile(ecs, c, KLY_SAVE_GLOBAL); /* made at run time: saved only with a profile */
    return c;
}

/* Ticks on, comparing digests; notes whether the crate went through and its
 * ghost went away (the save is taken while it straddles). */
static int ghost_compare(KlyRuntime *rt, const KlyStateDigest *expect, const char *what) {
    KlyStateDigest got = { 0 };
    int mismatches = 0;
    bool through = false, gone = false;
    for (int i = 0; i < GHOST_TICKS; ++i) {
        kly_runtime_tick(rt);
        kly_runtime_digest(rt, SAVE_DIGEST, &got);
        mismatches += digests_differ(&expect[i], &got, i, what);
        KlyEntity c = rf_by_guid(rt, GHOST_CRATE_GUID);
        KlyEcs *ecs = kly_runtime_ecs(rt);
        through = through || (c && kly_target(ecs, c, KLY_ID(InWorld), 0) == kly_world_entity(kly_runtime_world(rt, "Outdoors")));
        gone = gone || (through && !kly_portal_ghost_count(kly_runtime_portals(rt)));
    }
    KLY_EXPECT(through && gone);
    kly_digest_free(&got);
    return mismatches;
}

/* Saved while a body straddles the hall's portal (its ghost, a kinematic
 * copy, is in Outdoors): a fresh runtime (any thread count) and the saving
 * runtime itself, loading over its later state, make the ghost again with
 * its saved id and state, and continue exactly like the uninterrupted run
 * through the crossing (the ghost changes sides) and out of the plane. */
KLY_TEST(runtime_save_continues_portal_ghosts_exactly) {
    char root[512];
    rf_copy_example(rf_dir("ghost-save", root, sizeof root));
    KlyRuntime *a = ghost_runtime(root, 4);
    KLY_REQUIRE(a != NULL);
    KlyEntity c = ghost_scene(a);
    KLY_REQUIRE(c);
    KlyPortalSystem *ps = kly_runtime_portals(a);
    for (int t = 0; t < 90 && !kly_portal_ghost_count(ps); t++) kly_runtime_tick(a);
    kly_runtime_run_ticks(a, 3); /* well into the straddle */
    KlyWorld *gw = NULL;
    KlyBodyId gb = KLY_BODY_NONE;
    KLY_REQUIRE(kly_portal_ghost(ps, c, &gw, &gb));
    KLY_EXPECT(intro_playing(a));
    KlyWorld *outdoors = kly_runtime_world(a, "Outdoors");
    KLY_EXPECT(gw == outdoors);
    KLY_EXPECT(kly_target(kly_runtime_ecs(a), c, KLY_ID(InWorld), 0) == kly_world_entity(kly_runtime_world(a, "Main")));
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    static KlyStateDigest expect[GHOST_TICKS];
    memset(expect, 0, sizeof expect);
    for (int i = 0; i < GHOST_TICKS; ++i) {
        kly_runtime_tick(a);
        kly_runtime_digest(a, SAVE_DIGEST, &expect[i]);
    }
    KLY_EXPECT_EQ_INT(kly_portal_ghost_count(ps), 0);
    /* over the running game (the crate long through) */
    KLY_REQUIRE(kly_runtime_load_mem(a, save.bytes.data, save.bytes.len, NULL));
    KLY_EXPECT_EQ_INT(kly_runtime_physics_stats(a).unrestored, 0);
    KlyWorld *w2 = NULL;
    KlyBodyId b2 = KLY_BODY_NONE;
    KLY_EXPECT(kly_portal_ghost(ps, rf_by_guid(a, GHOST_CRATE_GUID), &w2, &b2) && w2 == outdoors && b2 == gb);
    KLY_EXPECT_EQ_INT(ghost_compare(a, expect, "over the running game"), 0);
    kly_runtime_destroy(a); /* one runtime at a time (physics) */

    uint32_t workers[] = { KLY_RUNTIME_NO_THREADS, 1, 4 };
    for (size_t k = 0; k < KLY_ARRAY_COUNT(workers); ++k) {
        KlyRuntime *b = ghost_runtime(root, workers[k]);
        KLY_REQUIRE(b != NULL);
        KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL));
        KLY_EXPECT_EQ_INT(kly_runtime_physics_stats(b).unrestored, 0);
        KlyWorld *bw = NULL;
        KlyBodyId bb = KLY_BODY_NONE;
        KLY_EXPECT(kly_portal_ghost(kly_runtime_portals(b), rf_by_guid(b, GHOST_CRATE_GUID), &bw, &bb));
        KLY_EXPECT(bw == kly_runtime_world(b, "Outdoors") && bb == gb);
        char what[64];
        snprintf(what, sizeof what, "fresh runtime, %u workers", workers[k] == KLY_RUNTIME_NO_THREADS ? 0 : workers[k]);
        KLY_EXPECT_EQ_INT(ghost_compare(b, expect, what), 0);
        kly_runtime_destroy(b);
    }
    for (int i = 0; i < GHOST_TICKS; ++i) kly_digest_free(&expect[i]);
    kly_bin_free(&save);
}

/* ---- cutscenes, camera blends and animator transitions in saves ---- */

/* A save point of the example: ticks of a new game, an optional change,
 * more ticks, the save; then `ticks` ticks compared, with `drive` making
 * the same changes after the save in every run. */
typedef struct SaveCase {
    const char *name;
    int before;
    void (*setup)(KlyRuntime *rt);
    int after;
    bool (*check)(KlyRuntime *rt);   /* at the save: in the state it is about */
    void (*drive)(KlyRuntime *rt, int tick);
    int ticks;
} SaveCase;

static int case_compare(KlyRuntime *rt, const SaveCase *c, const KlyStateDigest *expect, const char *what) {
    KlyStateDigest got = { 0 };
    int mismatches = 0;
    for (int i = 0; i < c->ticks; ++i) {
        if (c->drive) c->drive(rt, i);
        kly_runtime_tick(rt);
        kly_runtime_digest(rt, SAVE_DIGEST, &got);
        if (got.hash != expect[i].hash && mismatches++ == 0) digests_differ(&expect[i], &got, i, what);
    }
    kly_digest_free(&got);
    return mismatches;
}

/* Saves at the case's point, then loads over the running game (far past
 * it) and into fresh runtimes on 0, 1 and 4 workers: every one continues
 * exactly like the uninterrupted run. The fresh runtimes' ECS ticks are at
 * another phase of the table collection (every KLY_ECS_TABLE_IDLE_TICKS)
 * than the saving run's, and one collects every empty table right after
 * the load: collection only reorders recreated archetypes, which nothing
 * the simulation does depends on, so it needn't be saved. */
static void run_save_case(const SaveCase *c) {
    char root[512];
    rf_copy_example(rf_dir(c->name, root, sizeof root));
    KlyRuntime *a = ghost_runtime(root, 4);
    KLY_REQUIRE(a != NULL);
    KLY_REQUIRE(kly_runtime_new_game(a));
    kly_runtime_run_ticks(a, (uint64_t)c->before);
    if (c->setup) c->setup(a);
    kly_runtime_run_ticks(a, (uint64_t)c->after);
    if (c->check) KLY_EXPECT(c->check(a));
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    uint64_t phase = kly_ecs_tick(kly_runtime_ecs(a)) % KLY_ECS_TABLE_IDLE_TICKS;
    KlyStateDigest *expect = KLY_NEW_ARRAY(KlyStateDigest, (size_t)c->ticks);
    for (int i = 0; i < c->ticks; ++i) {
        if (c->drive) c->drive(a, i);
        kly_runtime_tick(a);
        kly_runtime_digest(a, SAVE_DIGEST, &expect[i]);
    }
    KLY_REQUIRE(kly_runtime_load_mem(a, save.bytes.data, save.bytes.len, NULL));
    KLY_EXPECT_EQ_INT(case_compare(a, c, expect, "over the running game"), 0);
    kly_runtime_destroy(a); /* one runtime at a time (physics) */
    uint32_t workers[] = { KLY_RUNTIME_NO_THREADS, 1, 4 };
    for (size_t k = 0; k < KLY_ARRAY_COUNT(workers); ++k) {
        KlyRuntime *b = ghost_runtime(root, workers[k]);
        KLY_REQUIRE(b != NULL);
        KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL));
        KLY_EXPECT(kly_ecs_tick(kly_runtime_ecs(b)) % KLY_ECS_TABLE_IDLE_TICKS != phase);
        if (k == 1) kly_ecs_collect_tables(kly_runtime_ecs(b));
        char what[64];
        snprintf(what, sizeof what, "fresh runtime, %u workers", workers[k] == KLY_RUNTIME_NO_THREADS ? 0 : workers[k]);
        KLY_EXPECT_EQ_INT(case_compare(b, c, expect, what), 0);
        kly_runtime_destroy(b);
    }
    for (int i = 0; i < c->ticks; ++i) kly_digest_free(&expect[i]);
    kly_free(expect);
    kly_bin_free(&save);
}

static const KlyDirector *intro_director(KlyRuntime *rt) {
    KlyEntity d = rf_by_guid(rt, INTRO_DIRECTOR_GUID);
    return d ? kly_get(kly_runtime_ecs(rt), d, KlyDirector) : NULL;
}

/* 0.67 s into the intro: the dolly track moving the intro camera, the
 * brain overridden by the camera track, the greeter's wave easing in. */
static bool mid_intro(KlyRuntime *rt) {
    const KlyDirector *d = intro_director(rt);
    return d && d->time > 0.5f && d->time < 0.8f;
}

KLY_TEST(runtime_save_mid_intro_continues_exactly) {
    run_save_case(&(SaveCase){ .name = "save-intro", .before = 40, .check = mid_intro, .ticks = 360 });
}

/* 4.2 s in: the camera track easing out (the main camera blends from the
 * intro camera back to its brain's own), the dolly at its end. */
static bool intro_fading(KlyRuntime *rt) {
    const KlyDirector *d = intro_director(rt);
    return d && d->time > 3.6f && d->time < 4.9f && !d->finished;
}

KLY_TEST(runtime_save_mid_intro_fade_continues_exactly) {
    run_save_case(&(SaveCase){ .name = "save-fade", .before = 250, .check = intro_fading, .ticks = 150 });
}

/* The greeter's animator: `near` starts its 0.3 s transition to the wave
 * state; saved during it. After the save it is cleared again (the way
 * back waits for the exit time). */
static void greeter_near(KlyRuntime *rt) {
    KLY_CHECK(kly_animator_set_bool(kly_runtime_ecs(rt), rf_by_guid(rt, GREETER_GUID), "near", true));
}

static bool greeter_transitioning(KlyRuntime *rt) {
    const KlyAnimator *an = kly_get(kly_runtime_ecs(rt), rf_by_guid(rt, GREETER_GUID), KlyAnimator);
    return an && an->layers.len && an->layers.data[0].transition >= 0;
}

static void greeter_far(KlyRuntime *rt, int tick) {
    if (tick == 30) KLY_CHECK(kly_animator_set_bool(kly_runtime_ecs(rt), rf_by_guid(rt, GREETER_GUID), "near", false));
}

KLY_TEST(runtime_save_mid_animator_transition_continues_exactly) {
    run_save_case(&(SaveCase){ .name = "save-transition", .before = 100, .setup = greeter_near, .after = 8,
                               .check = greeter_transitioning, .drive = greeter_far, .ticks = 240 });
}

/* After the intro: the intro camera taken live again (a higher priority),
 * so the main camera's brain blends to it over a second; saved half way,
 * and right after the save the camera goes again, interrupting the blend in
 * the first tick: it continues from a snapshot of the blended view, whose
 * FOV is the brain's output of the tick before the save (the camera
 * chunk's). */
static void intro_camera_live(KlyRuntime *rt) {
    KlyVirtualCamera *vc = kly_get_mut(kly_runtime_ecs(rt), rf_by_guid(rt, INTRO_CAMERA_GUID), KlyVirtualCamera);
    KLY_CHECK(vc != NULL);
    vc->enabled = true;
    vc->priority = 20;
}

static bool brain_blending(KlyRuntime *rt) {
    const KlyCameraBrain *b = kly_get(kly_runtime_ecs(rt), rf_by_guid(rt, MAIN_CAMERA_GUID), KlyCameraBrain);
    const KlyDirector *d = intro_director(rt);
    return b && d && d->finished && b->live == INTRO_CAMERA_GUID && b->from && b->elapsed < b->duration;
}

static void intro_camera_gone(KlyRuntime *rt, int tick) {
    if (tick != 0) return;
    KlyVirtualCamera *vc = kly_get_mut(kly_runtime_ecs(rt), rf_by_guid(rt, INTRO_CAMERA_GUID), KlyVirtualCamera);
    if (vc) vc->enabled = false;
}

KLY_TEST(runtime_save_mid_camera_blend_continues_exactly) {
    run_save_case(&(SaveCase){ .name = "save-blend", .before = 330, .setup = intro_camera_live, .after = 25,
                               .check = brain_blending, .drive = intro_camera_gone, .ticks = 180 });
}

/* Skipped mid-intro, then saved before the next tick: the retroactive
 * "intro_done" the skip fired comes out of the next tick in every run (the
 * timeline chunk carries it). */
static int skip_signals;

static void skip_intro(KlyRuntime *rt) {
    KLY_CHECK(kly_director_skip(kly_runtime_timeline(rt), rf_by_guid(rt, INTRO_DIRECTOR_GUID)));
}

static bool intro_skipped(KlyRuntime *rt) {
    const KlyDirector *d = intro_director(rt);
    return d && d->finished && d->released;
}

static void count_skip_signals(KlyRuntime *rt, int tick) {
    if (tick != 1) return; /* after the first tick */
    uint32_t n;
    const KlyTimelineEvent *ev = kly_timeline_events(kly_runtime_timeline(rt), &n);
    for (uint32_t i = 0; i < n; ++i)
        if (strcmp(ev[i].name, "intro_done") == 0 && ev[i].director == rf_by_guid(rt, INTRO_DIRECTOR_GUID)) skip_signals++;
}

KLY_TEST(runtime_save_after_a_cutscene_skip_keeps_its_signals) {
    skip_signals = 0;
    run_save_case(&(SaveCase){ .name = "save-skip", .before = 40, .setup = skip_intro, .check = intro_skipped,
                               .drive = count_skip_signals, .ticks = 60 });
    KLY_EXPECT_EQ_INT(skip_signals, 5); /* the run that saved, over it, three fresh runtimes */
}

/* A timeline override set between ticks for the next one (game code, or
 * kly_director_evaluate: override_* are transient fields) after the intro:
 * the save keeps it, and every run's next tick blends the main camera's
 * brain towards the intro camera alike. */
static void override_brain(KlyRuntime *rt) {
    KLY_CHECK(kly_camera_brain_override(kly_runtime_ecs(rt), rf_by_guid(rt, MAIN_CAMERA_GUID), INTRO_CAMERA_GUID, 0, 0, 0.7f));
}

static bool brain_overridden(KlyRuntime *rt) {
    const KlyCameraBrain *b = kly_get(kly_runtime_ecs(rt), rf_by_guid(rt, MAIN_CAMERA_GUID), KlyCameraBrain);
    const KlyDirector *d = intro_director(rt);
    KlyCameraState cs;
    return b && b->override_weight > 0 && d && d->released &&
           kly_camera_state(kly_runtime_cameras(rt), rf_by_guid(rt, INTRO_CAMERA_GUID), &cs);
}

KLY_TEST(runtime_save_keeps_a_camera_override_set_between_ticks) {
    run_save_case(&(SaveCase){ .name = "save-override", .before = 360, .setup = override_brain, .check = brain_overridden,
                               .ticks = 40 });
}

/* ---- presentation after a load ---- */

/* What frames show of the simulation between ticks, as bytes: every
 * skinned mesh's palette and morph weights (GUID order) and the main
 * camera brain's interpolated view, at `alpha`. */
static void presentation(KlyRuntime *rt, float alpha, KlyBinWriter *out) {
    kly_bin_free(out);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyAnim *anim = kly_runtime_anim(rt);
    kly_anim_present(anim, alpha);
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlySkinnedMesh), KLY_ACCESS_READ } } });
    KlyVec(uint64_t) guids = { 0 };
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++) kly_vec_push(&guids, kly_entity_guid(ecs, it.entities[i]));
    kly_query_free(ecs, q);
    for (uint32_t i = 1; i < guids.len; i++) /* insertion sort: a handful */
        for (uint32_t j = i; j > 0 && guids.data[j - 1] > guids.data[j]; j--) {
            uint64_t t = guids.data[j];
            guids.data[j] = guids.data[j - 1], guids.data[j - 1] = t;
        }
    kly_vec_foreach(const uint64_t, g, &guids) {
        KlyEntity e = kly_entity_by_guid(ecs, *g);
        uint32_t nj = 0, nm = 0;
        const KlyMat4 *pal = kly_anim_palette_of(anim, e, &nj);
        const float *mw = kly_anim_morphs_of(anim, e, &nm);
        kly_bin_u64(out, *g);
        kly_bin_varu(out, nj);
        if (pal) kly_bin_bytes(out, pal, sizeof(KlyMat4) * nj);
        kly_bin_varu(out, nm);
        if (mw) kly_bin_bytes(out, mw, sizeof(float) * nm);
    }
    kly_vec_free(&guids);
    KlyCameraState cs;
    bool have = kly_camera_brain_present(kly_runtime_cameras(rt), rf_by_guid(rt, MAIN_CAMERA_GUID), alpha, &cs);
    kly_bin_u8(out, have);
    if (have) kly_bin_bytes(out, &cs, sizeof cs);
}

static bool same_bytes(const KlyBinWriter *a, const KlyBinWriter *b) {
    return a->bytes.len == b->bytes.len && memcmp(a->bytes.data, b->bytes.data, a->bytes.len) == 0;
}

/* Mid-intro (the camera track overriding the main camera's brain, the
 * greeter waving): what a frame shows between a load and the first tick
 * after it, and between that tick and the next, is what the run that
 * saved shows at the same points, byte for byte: the rigs' saved poses
 * (this tick's and the one before) and the brain's presentation history
 * come back with the save. A load into a fresh runtime and over the
 * running game. */
KLY_TEST(runtime_load_presents_like_the_uninterrupted_run) {
    char root[512];
    rf_copy_example(rf_dir("save-present", root, sizeof root));
    KlyRuntime *a = ghost_runtime(root, 4);
    KLY_REQUIRE(a != NULL);
    KLY_REQUIRE(kly_runtime_new_game(a));
    kly_runtime_run_ticks(a, 40);
    KLY_EXPECT(mid_intro(a));
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    enum { STEPS = 3 };
    const float alphas[STEPS] = { 0.0f, 0.35f, 1.0f };
    KlyBinWriter want[2][STEPS], got = { 0 };
    memset(want, 0, sizeof want);
    for (int t = 0; t < 2; t++) {
        for (int k = 0; k < STEPS; k++) presentation(a, alphas[k], &want[t][k]);
        kly_runtime_tick(a);
    }
    KLY_EXPECT(want[0][0].bytes.len > 100); /* palettes were there to compare */
    KLY_EXPECT(!same_bytes(&want[0][0], &want[0][2])); /* and they move between ticks */
    kly_runtime_run_ticks(a, 30);
    for (int run = 0; run < 2; run++) {
        KlyRuntime *b = run == 0 ? a : ghost_runtime(root, 2); /* (a is gone by then: one at a time) */
        KLY_REQUIRE(b != NULL);
        KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL));
        for (int t = 0; t < 2; t++) {
            for (int k = 0; k < STEPS; k++) {
                presentation(b, alphas[k], &got);
                if (!same_bytes(&want[t][k], &got))
                    fprintf(stderr, "    %s: tick %d after the load, alpha %.2f differs\n",
                            run == 0 ? "over the running game" : "fresh runtime", t, (double)alphas[k]);
                KLY_EXPECT(same_bytes(&want[t][k], &got));
            }
            kly_runtime_tick(b);
        }
        kly_runtime_destroy(b);
    }
    for (int t = 0; t < 2; t++)
        for (int k = 0; k < STEPS; k++) kly_bin_free(&want[t][k]);
    kly_bin_free(&got);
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

/* The example's furniture has collision boxes (packs fetched or not): a
 * ray down onto the couch stops on its seat box, one beside it on the
 * floor. */
KLY_TEST(runtime_example_furniture_has_colliders) {
    char root[512];
    rf_copy_example(rf_dir("furniture", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(walker(rt, "Main", kly_v3(17.0f, 0.2f, 17.0f)));
    kly_runtime_run_ticks(rt, 2);
    KlyPhysicsWorld *pw = kly_runtime_physics_world(rt, kly_runtime_world(rt, "Main"));
    KLY_REQUIRE(pw);
    KlyRayHit hit;
    KLY_REQUIRE(kly_physics_raycast(pw, kly_v3(19.5f, 3.0f, 26.0f), kly_v3(0, -3.0f, 0), NULL, &hit));
    KLY_EXPECT_NEAR(hit.point.y, 1.238, 0.02); /* the couch's box top */
    KLY_REQUIRE(kly_physics_raycast(pw, kly_v3(12.0f, 3.0f, 16.0f), kly_v3(0, -3.0f, 0), NULL, &hit));
    KLY_EXPECT(hit.point.y < 0.3f); /* the floor */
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
        /* a clear row of the hall (z = 16: no furniture) */
        kly_ensure(ecs, e[i], KlyTransform)->pos = kly_v3(4.0f + 4.0f * (float)i, i == 2 ? 3.0f : 0.7f, 16.0f);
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
