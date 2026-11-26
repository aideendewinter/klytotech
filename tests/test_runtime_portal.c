/* Runtime: portals and world shifts inside the tick. */
#include "runtime_fixtures.h"
#include "kly/rhi.h"
#include "runtime/runtime_internal.h"

#include <math.h>

/* Worlds Main and Outdoors (paired, same cells) with one zone each, a floor
 * in both and a portal in each zone: A in Main at (64, 1, 64) facing +Z, B
 * in Outdoors at (10, 1, 20) turned to face -X. */
static void two_world_project(const char *root) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Two worlds" });
    const char *keys[] = { "Main", "Outdoors" };
    for (int i = 0; i < 2; ++i) {
        KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = keys[i], .seed = 7 + (uint64_t)i });
        KlyIVec3 c = kly_iv3(0, 0, 0);
        KlyZoneKey k;
        KLY_CHECK(kly_world_zone_create(w, &c, 1, NULL, &k));
        if (i == 0) kly_project_set_start_zone(p, k);
        char text[1024], rel[128];
        snprintf(text, sizeof text,
                 "zone \"x+0000.y+0000.z+0000\" world=\"%s\"\n"
                 "entity %d { KlyTransform { pos 64.0 -0.5 64.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                 "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
                 "    KlyCollider type=1 { half_extents 64.0 0.5 64.0; } }\n"
                 "entity %d { KlyTransform { pos %s; rot %s; scale 1.0 1.0 1.0; }\n    KlyPortal\n}\n",
                 keys[i], 100 + i, i == 0 ? 0xa000 : 0xb000, i == 0 ? "64.0 1.0 64.0" : "10.0 1.0 20.0",
                 i == 0 ? "0.0 0.0 0.0 1.0" : "0.0 -0.70710677 0.0 0.70710677");
        snprintf(rel, sizeof rel, "worlds/%s/zones/x+0000.y+0000.z+0000.kzone", keys[i]);
        rf_write(root, rel, text);
    }
    KLY_CHECK(kly_project_pair_worlds(p, "Main", "Outdoors", false));
    KLY_CHECK(kly_project_save(p, root));
    kly_project_destroy(p);
}

/* Portal faces are a transient cache (normally resolved from the mesh). */
static void give_faces(KlyRuntime *rt) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    uint64_t guids[] = { 0xa000, 0xb000 };
    for (int i = 0; i < 2; ++i) {
        KlyEntity e = kly_entity_by_guid(ecs, guids[i]);
        const KlyPortal *p = e ? kly_get(ecs, e, KlyPortal) : NULL;
        if (!p || p->face_ready) continue;
        KlyPortalFace f = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1.0f, 1.5f } };
        kly_portal_set_face(ecs, e, &f);
    }
}

static KlyRuntime *two_world_runtime(const char *name, char *root, size_t cap) {
    two_world_project(rf_dir(name, root, cap));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    if (rt)
        KLY_CHECK(kly_portal_link_guids(kly_runtime_portals(rt), &(KlyPortalLink){
            0xa000, 0xb000, kly_zone_key("Main", kly_iv3(0, 0, 0)), kly_zone_key("Outdoors", kly_iv3(0, 0, 0)), 0 }));
    return rt;
}

KLY_TEST(runtime_portal_carries_the_player_into_another_world) {
    char root[512];
    KlyRuntime *rt = two_world_runtime("portal", root, sizeof root);
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity p = kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Main", .pos = { 64.3f, 1.2f, 68.0f } });
    KLY_REQUIRE(p);
    kly_set(ecs, p, KlyPortalTraveller, { .prev_world = 0 });
    KLY_REQUIRE(kly_runtime_settle(rt, 0));
    give_faces(rt);
    /* The portal near the player promotes the far side to Full. */
    for (int i = 0; i < 4; ++i) {
        kly_runtime_tick(rt);
        give_faces(rt);
    }
    KlyZoneKey far = kly_zone_key("Outdoors", kly_iv3(0, 0, 0));
    KLY_EXPECT(kly_stream_zone_state(kly_runtime_streamer(rt), far).instantiated);
    KLY_EXPECT(kly_entity_by_guid(ecs, 0xb000) != 0);
    /* Walk into A's front (towards -Z). */
    rf_key(rt, KLY_KEY_W, true);
    KlyWorld *outdoors = kly_runtime_world(rt, "Outdoors");
    KlyZoneRef a = { 0 };
    for (int t = 0; t < 120; ++t) {
        kly_runtime_tick(rt);
        if (kly_runtime_view_active(rt, 0, &a) && a.world == outdoors) break;
    }
    rf_key(rt, KLY_KEY_W, false);
    KLY_EXPECT(a.world == outdoors);
    KLY_EXPECT_EQ_INT(kly_get(ecs, p, KlyPortalTraveller)->crossings, 1);
    KLY_EXPECT(kly_target(ecs, p, KLY_ID(InWorld), 0) == kly_world_entity(outdoors));
    /* Out of B, which faces -X: near (10, 1, 20), moving away along -X. */
    const KlyTransform *tr = kly_get(ecs, p, KlyTransform);
    KLY_EXPECT(fabsf(tr->pos.z - 20.0f) < 1.0f && tr->pos.x < 10.5f);
    kly_runtime_run_ticks(rt, 3);
    const KlyPhysicsHandle *h = kly_get(ecs, p, KlyPhysicsHandle);
    KLY_EXPECT(h && h->world == (uint64_t)(uintptr_t)kly_runtime_physics_world(rt, outdoors));
    kly_runtime_destroy(rt);
}

KLY_TEST(runtime_world_shift_moves_the_player_to_the_paired_world) {
    char root[512];
    KlyRuntime *rt = two_world_runtime("shift", root, sizeof root);
    KLY_REQUIRE(rt != NULL);
    KlyEntity p = kly_runtime_new_game(rt);
    KLY_REQUIRE(p);
    KlyWorld *outdoors = kly_runtime_world(rt, "Outdoors");
    KlyShift s = kly_world_shift(p, (KlyShiftDesc){ .to_world = outdoors, .position = KLY_SHIFT_SAME_POSITION,
                                                    .duration_s = 0.5f, .on_ready = KLY_SHIFT_WAIT });
    KLY_REQUIRE(s != 0);
    bool blended = false;
    for (int t = 0; t < 120 && kly_world_shift_state(s) != KLY_SHIFT_DONE; ++t) {
        kly_runtime_tick(rt);
        blended = blended || kly_world_shift_state(s) == KLY_SHIFT_BLENDING;
    }
    KLY_EXPECT(blended);
    KLY_EXPECT(kly_world_shift_state(s) == KLY_SHIFT_DONE);
    kly_runtime_tick(rt);
    KlyZoneRef a;
    KLY_REQUIRE(kly_runtime_view_active(rt, 0, &a));
    KLY_EXPECT(a.world == outdoors);
    const KlyTransform *tr = kly_get(kly_runtime_ecs(rt), p, KlyTransform);
    KLY_EXPECT(tr->pos.x == 64.0f && tr->pos.z == 64.0f); /* same place, other world */
    kly_runtime_destroy(rt);
}

KLY_TEST(runtime_renders_portal_views_and_shift_blends) {
    char root[512];
    two_world_project(rf_dir("portal-render", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .renderer = true });
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, portal render test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KLY_REQUIRE(kly_portal_link_guids(kly_runtime_portals(rt), &(KlyPortalLink){
        0xa000, 0xb000, kly_zone_key("Main", kly_iv3(0, 0, 0)), kly_zone_key("Outdoors", kly_iv3(0, 0, 0)), 0 }));
    KlyEntity p = kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = "Main", .pos = { 64.0f, 0.0f, 70.0f } });
    KLY_REQUIRE(p && kly_runtime_settle(rt, 0));
    for (int i = 0; i < 4; ++i) {
        give_faces(rt);
        kly_runtime_tick(rt);
    }
    uint32_t n = 0;
    kly_portal_surfaces(kly_runtime_portals(rt), &n);
    KLY_EXPECT_EQ_INT(n, 2);
    enum { W = 64, H = 48 };
    uint8_t *px = kly_alloc(W * H * 4);
    kly_runtime_wait_resident(rt); /* captures show what is loaded */
    KLY_EXPECT(kly_runtime_render_offscreen(rt, W, H, px));
    /* and while a shift blends */
    KlyShift s = kly_world_shift(p, (KlyShiftDesc){ .to_world = kly_runtime_world(rt, "Outdoors"),
                                                    .position = KLY_SHIFT_SAME_POSITION, .duration_s = 1.0f,
                                                    .on_ready = KLY_SHIFT_FORCE });
    for (int i = 0; i < 10 && kly_world_shift_state(s) != KLY_SHIFT_BLENDING; ++i) kly_runtime_tick(rt);
    KLY_EXPECT(kly_world_shift_state(s) == KLY_SHIFT_BLENDING);
    kly_runtime_wait_resident(rt); /* captures show what is loaded */
    KLY_EXPECT(kly_runtime_render_offscreen(rt, W, H, px));
    kly_free(px);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(kly_runtime_rhi(rt)), 0);
    kly_runtime_destroy(rt);
}

/* Previous placements of placed copies (motion vectors) are kept per
 * (zone, world, slot): two copies of one zone in one world, seen through
 * different portals, each get their own last-frame placement, and a frame
 * drawn again at the same time (another view) reuses them. */
KLY_TEST(runtime_placed_copies_keep_separate_previous_placements) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    static int zone_tag, world_tag;
    RtGpuZone *zone = (RtGpuZone *)&zone_tag;
    KlyWorld *world = (KlyWorld *)&world_tag;
    RtDrawZone dz[3];
    for (int f = 0; f < 3; ++f) {
        memset(dz, 0, sizeof dz);
        for (int i = 0; i < 2; ++i) {
            dz[i].zone = zone;
            dz[i].world = world;
            dz[i].placed = true;
            dz[i].place_slot = 0xa000 + (uint64_t)i;
            dz[i].placement = kly_mat4_translate(kly_v3((float)(10 * i + f), 0, 0));
        }
        dz[2] = (RtDrawZone){ .zone = zone, .world = world }; /* not placed: never gets one */
        for (int view = 0; view < 2; ++view) {
            RtDrawZone v[3];
            memcpy(v, dz, sizeof v);
            rt_placements_prev(rt, v, 3, 1.0 + f); /* presentation times */
            KLY_EXPECT(!v[2].has_prev);
            for (int i = 0; i < 2; ++i) {
                KLY_EXPECT(v[i].has_prev == (f > 0));
                if (f > 0) KLY_EXPECT_NEAR(v[i].prev_placement.m[12], (float)(10 * i + f - 1), 0);
            }
        }
    }
    kly_runtime_destroy(rt);
}
