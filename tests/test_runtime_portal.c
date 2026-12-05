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

static KlyRuntime *two_world_open(const char *root, uint32_t workers) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = "" });
    if (rt)
        KLY_CHECK(kly_portal_link_guids(kly_runtime_portals(rt), &(KlyPortalLink){
            0xa000, 0xb000, kly_zone_key("Main", kly_iv3(0, 0, 0)), kly_zone_key("Outdoors", kly_iv3(0, 0, 0)), 0 }));
    return rt;
}

static KlyRuntime *two_world_runtime(const char *name, char *root, size_t cap) {
    two_world_project(rf_dir(name, root, cap));
    return two_world_open(root, 2);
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

/* A second of 16-bit mono silence-ish tone (a cue's sound). */
static void write_wav(const char *root, const char *rel) {
    enum { RATE = 22050, FRAMES = 4410 };
    uint8_t *b = kly_alloc(44 + FRAMES * 2);
    uint32_t h[11] = { 0, 36 + FRAMES * 2, 0, 0, 16, 1u | (1u << 16), RATE, RATE * 2, 2u | (16u << 16), 0, FRAMES * 2 };
    memcpy(&h[0], "RIFF", 4);
    memcpy(&h[2], "WAVE", 4);
    memcpy(&h[3], "fmt ", 4);
    memcpy(&h[9], "data", 4);
    memcpy(b, h, 44);
    for (uint32_t i = 0; i < FRAMES; ++i) {
        int16_t v = (int16_t)((i % 50) * 400 - 10000);
        memcpy(b + 44 + i * 2, &v, 2);
    }
    rf_write_n(root, rel, b, 44 + FRAMES * 2);
    kly_free(b);
}

static bool same_quat(KlyQuat a, KlyQuat b) { return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w; }

/* A shift effect's camera curves move the game's camera (shake from game
 * time: the same tick shakes the same way in every run) and its cues play
 * their sounds. */
KLY_TEST(runtime_shift_effect_shakes_the_camera_and_plays_cues) {
    char root[512];
    two_world_project(rf_dir("shift-fx", root, sizeof root));
    write_wav(root, "assets/sfx/whoosh.wav");
    KlyShiftFx fx;
    kly_shift_fx_builtin(KLY_FX_CROSSFADE, &fx);
    KlyCurve shake = { .name = "shake", .key_count = 1, .keys = { { 0, 1, KLY_CURVE_LINEAR } } };
    KlyCurve fov = { .name = "fov", .key_count = 1, .keys = { { 0, -10, KLY_CURVE_LINEAR } } };
    KLY_REQUIRE(kly_shift_fx_set_curve(&fx, &shake) && kly_shift_fx_set_curve(&fx, &fov));
    fx.cue_count = 2;
    snprintf(fx.cues[0].name, sizeof fx.cues[0].name, "sfx/whoosh"); /* the asset, without its extension */
    snprintf(fx.cues[1].name, sizeof fx.cues[1].name, "just-an-event");
    KlyQuat rot[2][2];
    float fovs[2][2];
    for (int run = 0; run < 2; ++run) {
        KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                               .assets = true, .cook_assets = true, .audio = true });
        KLY_REQUIRE(rt != NULL);
        kly_shift_register_effect(kly_runtime_shifts(rt), 0xf00d, &fx);
        KlyEntity p = kly_runtime_new_game(rt);
        KLY_REQUIRE(p);
        kly_runtime_run_ticks(rt, 3);
        KlyRuntimeFrameView before;
        KLY_REQUIRE(kly_runtime_camera(rt, 0, 1280, 720, &before));
        KlyAudio *au = kly_runtime_audio(rt);
        KLY_REQUIRE(au != NULL);
        uint32_t voices = kly_audio_active_voices(au);
        KlyShift s = kly_world_shift(p, (KlyShiftDesc){ .to_world = kly_runtime_world(rt, "Outdoors"), .effect = 0xf00d,
                                                        .position = KLY_SHIFT_SAME_POSITION, .duration_s = 1.0f,
                                                        .on_ready = KLY_SHIFT_FORCE });
        KLY_REQUIRE(s != 0);
        for (int t = 0; t < 120 && kly_world_shift_state(s) != KLY_SHIFT_BLENDING; ++t) kly_runtime_tick(rt);
        KLY_REQUIRE(kly_world_shift_state(s) == KLY_SHIFT_BLENDING);
        KLY_EXPECT_EQ_INT(kly_audio_active_voices(au), voices + 1); /* the whoosh; the event name plays nothing */
        for (int k = 0; k < 2; ++k) {
            kly_runtime_run_ticks(rt, 5);
            KlyRuntimeFrameView cv;
            KLY_REQUIRE(kly_runtime_camera(rt, 0, 1280, 720, &cv));
            rot[run][k] = cv.rot;
            fovs[run][k] = cv.fov_y_rad;
            KLY_EXPECT_NEAR(cv.fov_y_rad, before.fov_y_rad - 10.0f * KLY_DEG2RAD, 1e-4);
        }
        KLY_EXPECT(!same_quat(rot[run][0], rot[run][1])); /* it shakes */
        for (int t = 0; t < 120 && kly_world_shift_state(s) != KLY_SHIFT_DONE; ++t) kly_runtime_tick(rt);
        KlyRuntimeFrameView after;
        KLY_REQUIRE(kly_runtime_camera(rt, 0, 1280, 720, &after));
        KLY_EXPECT_NEAR(after.fov_y_rad, before.fov_y_rad, 1e-6); /* over with the blend */
        kly_runtime_destroy(rt);
    }
    for (int k = 0; k < 2; ++k) {
        KLY_EXPECT(same_quat(rot[0][k], rot[1][k]));
        KLY_EXPECT(fovs[0][k] == fovs[1][k]);
    }
}

/* Scripts read a tick's shift events (KlyGameApi.shift_event, kly/script.h's
 * kly_shift_tick_event) without taking them: after each tick, exactly the
 * events that tick raised, each once over the shift, still there for
 * on_shift and the cues' sounds. */
KLY_TEST(runtime_shift_events_are_read_without_taking_them) {
    char root[512];
    two_world_project(rf_dir("shift-events", root, sizeof root));
    KlyShiftFx fx;
    kly_shift_fx_builtin(KLY_FX_CROSSFADE, &fx);
    fx.cue_count = 1;
    fx.cues[0].at = 0.5f;
    snprintf(fx.cues[0].name, sizeof fx.cues[0].name, "halfway");
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    const KlyGameApi *g = kly_runtime_game_api(rt);
    KLY_REQUIRE(g->size >= sizeof(KlyGameApi) && g->shift_event);
    kly_shift_register_effect(kly_runtime_shifts(rt), 0xf00e, &fx);
    KlyEntity p = kly_runtime_new_game(rt);
    KLY_REQUIRE(p);
    KlyShift s = kly_world_shift(p, (KlyShiftDesc){ .to_world = kly_runtime_world(rt, "Outdoors"), .effect = 0xf00e,
                                                    .position = KLY_SHIFT_SAME_POSITION, .duration_s = 0.5f,
                                                    .on_ready = KLY_SHIFT_FORCE });
    KLY_REQUIRE(s != 0);
    uint32_t seen[3] = { 0 }, total = 0;
    for (int t = 0; t < 120 && kly_world_shift_state(s) != KLY_SHIFT_DONE; ++t) {
        uint32_t before = 0;
        kly_shift_events(kly_runtime_shifts(rt), &before);
        kly_runtime_tick(rt);
        uint32_t after = 0;
        const KlyShiftEvent *all = kly_shift_events(kly_runtime_shifts(rt), &after);
        KlyShiftEvent ev;
        uint32_t i = 0;
        for (; g->shift_event(rt, i, &ev); i++) {
            KLY_REQUIRE(ev.type <= KLY_SHIFT_EVENT_DONE);
            seen[ev.type]++;
            KLY_EXPECT(ev.shift == s && ev.entity == p);
            if (ev.type == KLY_SHIFT_EVENT_CUE) KLY_EXPECT_STR(ev.cue, "halfway");
            const KlyShiftEvent *own = &all[before + i]; /* the system's own, in order */
            KLY_EXPECT(own->type == ev.type && own->shift == ev.shift && strcmp(own->cue, ev.cue) == 0);
        }
        KLY_EXPECT_EQ_INT(i, after - before); /* this tick's, and only those */
        uint32_t again = 0;
        kly_shift_events(kly_runtime_shifts(rt), &again);
        KLY_EXPECT_EQ_INT(again, after); /* nothing taken */
        total += i;
    }
    KLY_EXPECT(kly_world_shift_state(s) == KLY_SHIFT_DONE);
    KLY_EXPECT_EQ_INT(seen[KLY_SHIFT_EVENT_BLEND_STARTED], 1);
    KLY_EXPECT_EQ_INT(seen[KLY_SHIFT_EVENT_CUE], 1);
    KLY_EXPECT_EQ_INT(seen[KLY_SHIFT_EVENT_DONE], 1);
    KLY_EXPECT_EQ_INT(total, 3);
    KlyShiftEvent none;
    KLY_EXPECT(!g->shift_event(rt, 99, &none));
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

/* ---- several physics worlds: their order ---- */

/* The resident worlds' PhysicsSync systems run in world GUID order, each
 * world's together, whatever order the worlds became resident in. */
static uint32_t physics_worlds_in_guid_order(KlyRuntime *rt) {
    uint32_t mods[64];
    uint32_t n = kly_ecs_phase_modules(kly_runtime_ecs(rt), KLY_PHASE_PHYSICS_SYNC, mods, 64);
    uint32_t worlds = 0, prev = 0;
    uint64_t last = 0;
    for (uint32_t i = 0; i < n && i < 64; ++i) {
        if (worlds && mods[i] == prev) continue;
        RtWorld *rw = NULL;
        kly_vec_foreach(RtWorld *, w, &rt->worlds) if ((*w)->physics_tag == mods[i]) rw = *w;
        if (!rw || !rw->physics) return 0;
        uint64_t g = kly_world_guid(kly_world_key(rw->world));
        if (worlds && g <= last) return 0; /* out of order, or a world's systems split */
        last = g, prev = mods[i], worlds++;
    }
    return worlds;
}

/* A player near the portal of `world` (its view makes that world resident
 * first, the other one follows through the portal), and a box falling in
 * each world. */
static KlyEntity order_scene(KlyRuntime *rt, const char *world) {
    bool main_first = strcmp(world, "Main") == 0;
    KlyEntity p = kly_runtime_spawn_player(rt, &(KlyPlayerDesc){
        .world = world, .zone = kly_zone_key(world, kly_iv3(0, 0, 0)),
        .pos = main_first ? kly_v3(64.3f, 1.2f, 68.0f) : kly_v3(7.0f, 1.2f, 20.0f) });
    if (!p) return 0;
    KlyEcs *ecs = kly_runtime_ecs(rt);
    kly_set(ecs, p, KlyPortalTraveller, { .prev_world = 0 });
    kly_runtime_settle(rt, 0);
    give_faces(rt);
    for (int i = 0; i < 4; ++i) {
        kly_runtime_tick(rt);
        give_faces(rt);
    }
    const char *keys[] = { "Main", "Outdoors" };
    for (int i = 0; i < 2; ++i) {
        KlyWorld *w = kly_runtime_world(rt, keys[i]);
        KlyEntity b = kly_entity_new(ecs);
        kly_entity_set_guid(ecs, b, 0xb0c5 + (uint64_t)i);
        kly_add_id(ecs, b, kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, kly_zone_key(keys[i], kly_iv3(0, 0, 0)))));
        kly_add_id(ecs, b, kly_pair(KLY_ID(InWorld), kly_world_entity(w)));
        kly_set(ecs, b, KlyTransform, { .pos = { 40.0f, 3.0f + (float)i, 40.0f }, .rot = { 0, 0, 0, 1 }, .scale = { 1, 1, 1 } });
        KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_DYNAMIC);
        rb.angular_velocity = kly_v3(0.5f, 0, 0.25f);
        kly_set_id(ecs, b, KLY_ID(KlyRigidBody), &rb);
        kly_set(ecs, b, KlyCollider, { .type = KLY_SHAPE_BOX, .half_extents = { 0.5f, 0.5f, 0.5f } });
        kly_save_set_profile(ecs, b, KLY_SAVE_GLOBAL);
    }
    return p;
}

enum { ORDER_TICKS = 90 };

static int order_compare(KlyRuntime *rt, const KlyStateDigest *expect, const char *what) {
    KlyStateDigest got = { 0 };
    int mismatches = 0;
    for (int i = 0; i < ORDER_TICKS; ++i) {
        kly_runtime_tick(rt);
        give_faces(rt);
        kly_runtime_digest(rt, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &got);
        if (got.hash != expect[i].hash && mismatches++ == 0) {
            KlyDigestCell x, y;
            if (kly_digest_first_diff(&expect[i], &got, &x, &y))
                fprintf(stderr, "    %s: tick %d after the save: %s of %016llx differs\n", what, i, x.name,
                        (unsigned long long)x.guid);
        }
    }
    kly_digest_free(&got);
    return mismatches;
}

/* Two physics worlds made resident in the order opposite to their GUIDs
 * (the view's first, the other through the portal) step in GUID order;
 * a save loaded into a fresh runtime (which makes the worlds in project
 * order) and over a game whose worlds became resident the other way round
 * steps in that order too, and continues exactly. */
KLY_TEST(runtime_physics_worlds_step_in_guid_order_whatever_their_residency) {
    char root[512];
    two_world_project(rf_dir("world-order", root, sizeof root));
    /* the world with the larger GUID becomes resident first */
    bool main_larger = kly_world_guid("Main") > kly_world_guid("Outdoors");
    const char *first = main_larger ? "Main" : "Outdoors", *second = main_larger ? "Outdoors" : "Main";
    KlyRuntime *a = two_world_open(root, 4);
    KLY_REQUIRE(a != NULL);
    KLY_REQUIRE(kly_runtime_physics_world(a, kly_runtime_world(a, first)) == NULL);
    /* the view's world alone first */
    KLY_REQUIRE(order_scene(a, first));
    KLY_REQUIRE(kly_runtime_physics_world(a, kly_runtime_world(a, second)) != NULL); /* through the portal */
    KLY_EXPECT_EQ_INT(physics_worlds_in_guid_order(a), 2);
    kly_runtime_run_ticks(a, 20);
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    static KlyStateDigest expect[ORDER_TICKS];
    memset(expect, 0, sizeof expect);
    for (int i = 0; i < ORDER_TICKS; ++i) {
        kly_runtime_tick(a);
        give_faces(a);
        kly_runtime_digest(a, KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS, &expect[i]);
    }
    kly_runtime_destroy(a);

    /* a fresh runtime */
    KlyRuntime *b = two_world_open(root, 2);
    KLY_REQUIRE(b != NULL);
    KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL));
    give_faces(b);
    KLY_EXPECT_EQ_INT(physics_worlds_in_guid_order(b), 2);
    KLY_EXPECT_EQ_INT(kly_runtime_physics_stats(b).unrestored, 0);
    KLY_EXPECT_EQ_INT(order_compare(b, expect, "fresh runtime"), 0);
    kly_runtime_destroy(b);

    /* over a game whose worlds became resident in GUID order */
    KlyRuntime *c = two_world_open(root, 1);
    KLY_REQUIRE(c != NULL);
    KLY_REQUIRE(order_scene(c, second));
    KLY_EXPECT_EQ_INT(physics_worlds_in_guid_order(c), 2);
    kly_runtime_run_ticks(c, 7);
    KLY_REQUIRE(kly_runtime_load_mem(c, save.bytes.data, save.bytes.len, NULL));
    give_faces(c);
    KLY_EXPECT_EQ_INT(physics_worlds_in_guid_order(c), 2);
    KLY_EXPECT_EQ_INT(kly_runtime_physics_stats(c).unrestored, 0);
    KLY_EXPECT_EQ_INT(order_compare(c, expect, "over a running game"), 0);
    kly_runtime_destroy(c);
    for (int i = 0; i < ORDER_TICKS; ++i) kly_digest_free(&expect[i]);
    kly_bin_free(&save);
}
