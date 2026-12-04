/* Jac's first session, end to end (docs/design.md, the user story), on the
 * example project (examples/jac) with its game module, driven headlessly by
 * scripted input:
 *
 *   open the project -> the intro cutscene (a dolly shot, the greeter waves)
 *   -> view 0 on the main camera (the third-person camera behind Jac) ->
 *   enter the Entrance Hall -> walk through the door into
 *   the Gallery (zones stream, an agent materializes in the Library next
 *   door) -> back through the door to the hall's portal and through it into
 *   Outdoors (body transferred, view carried, the Meadow streamed through
 *   the portal edge) -> walk into the death trigger by the pond -> the world
 *   shift to Spirit completes -> save -> load in a fresh runtime -> continue
 *   with identical per-tick digests.
 *
 * The whole session is also recorded and its replay verified with other
 * thread counts, and with a Vulkan device (lavapipe in CI) key frames are
 * rendered: the portal showing the other world, a shift blend mid-frame.
 *
 * The example's scripts (examples/jac/scripts) are compiled into this test
 * as its scripts module (KLY_MODULE_STATIC), so the story runs where no
 * compiler is installed; story_scripts_build_* builds the same files with
 * zig cc, as the runtime finds them in the project's scripts/ folder. */
#define KLY_MODULE_STATIC
#include "runtime_fixtures.h"
#include "kly/anim.h"

#include "kly/timeline.h"

#include "../examples/jac/scripts/JacController.c"
#include "../examples/jac/scripts/JacDeathZone.c"
#include "../examples/jac/scripts/JacDoor.c"
#include "../examples/jac/scripts/JacGreeter.c"
#include "../examples/jac/scripts/JacVitals.c"

#define MAIN_CAMERA_GUID 0x4a41430000000600ull
#define PLAYER_CAMERA_GUID 0x4a41430000000601ull
#define INTRO_CAMERA_GUID 0x4a41430000000602ull
#define INTRO_DIRECTOR_GUID 0x4a41430000000603ull
#define GREETER_GUID 0x4a41430000000500ull

#include <math.h>
#include <stdlib.h>

/* ---- setup ---- */

static KlyRouteGraph *story_routes(void) {
    KlyRouteGraph *g = kly_route_graph_create();
    for (int x = 0; x < 3; ++x)
        kly_route_add_node(g, kly_zone_key("Main", kly_iv3(x, 0, 0)), kly_dv3(x * 32.0 + 16.0, 0.2, 16.0), 0);
    kly_route_add_link(g, 0, 1, 10.0, 0);
    kly_route_add_link(g, 1, 2, 10.0, 0);
    return g;
}

static const KlyScriptDef *const jac_scripts[] = { &JacController__kly_script, &JacDeathZone__kly_script,
                                                   &JacDoor__kly_script, &JacGreeter__kly_script,
                                                   &JacVitals__kly_script };
static void jac_load(KlyModuleCtx *ctx) { kly_scripts_load(ctx, jac_scripts, KLY_ARRAY_COUNT(jac_scripts)); }
static void jac_unload(KlyModuleCtx *ctx) { kly_scripts_unload(ctx); }
static const KlyStaticModule jac_module = { KLY_SCRIPTS_MODULE, jac_load, jac_unload };

static KlyRuntime *story_runtime(const char *root, uint32_t workers, bool renderer) {
    KlyRouteGraph *routes = story_routes();
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){
        .project_path = root, .workers = workers, .settings_path = "", .routes = routes, .agents_synchronous = true,
        .assets = true, .cook_assets = true, .renderer = renderer, .static_modules = &jac_module,
        .static_module_count = 1 });
    kly_route_graph_destroy(routes);
    if (rt) rf_add_walker(rt, 2); /* lives in the Library */
    return rt;
}

/* ---- scripted input: a pilot steering the player through waypoints ---- */

typedef struct Pilot {
    uint32_t phase;
    bool keys[4];              /* D A S W */
    uint64_t phase_tick;       /* tick the phase began */
    float door_z;              /* the hall / gallery door (world z, metres) */
    /* what happened, for the checks */
    bool saw_gallery, saw_agent, saw_outdoors, saw_meadow_full, saw_blend, saw_spirit;
    bool saw_intro_shot, saw_greet, saw_camera_behind, saw_camera_through_portal, saw_camera_in_spirit;
    uint64_t crossed_tick, died_tick, shifted_tick, camera_crossed_tick;
} Pilot;

static const KlyKey pilot_keys[4] = { KLY_KEY_D, KLY_KEY_A, KLY_KEY_S, KLY_KEY_W };

static void pilot_press(KlyRuntime *rt, Pilot *p, const bool want[4]) {
    for (int i = 0; i < 4; ++i)
        if (want[i] != p->keys[i]) {
            rf_key(rt, pilot_keys[i], want[i]);
            p->keys[i] = want[i];
        }
}

static void pilot_release(KlyRuntime *rt, Pilot *p) { pilot_press(rt, p, (bool[4]){ false, false, false, false }); }

static bool player_pos(KlyRuntime *rt, KlyWorld **w, KlyDVec3 *out) {
    KlyEntity e = kly_entity_by_guid(kly_runtime_ecs(rt), KLY_RUNTIME_PLAYER_GUID);
    KlyGlobalPos g;
    if (!e || !kly_runtime_entity_global(rt, e, w, &g)) return false;
    *out = kly_world_pos_to_d(*w, g);
    return true;
}

static const char *player_world(KlyRuntime *rt) {
    KlyWorld *w;
    KlyDVec3 p;
    return player_pos(rt, &w, &p) ? kly_world_key(w) : "";
}

/* Keys towards (tx, tz) of the given world (zone axes are world axes);
 * true once within eps on both axes (keys released). Input is camera-
 * relative (view 0 renders the main camera), so the world offset is turned
 * into the camera's axes: right and back on the ground. */
static bool steer(KlyRuntime *rt, Pilot *p, const char *world, double tx, double tz, double eps) {
    KlyWorld *w;
    KlyDVec3 pos;
    if (!player_pos(rt, &w, &pos) || strcmp(kly_world_key(w), world) != 0) {
        pilot_release(rt, p);
        return false;
    }
    double dx = tx - pos.x, dz = tz - pos.z;
    KlyQuat cam;
    KlyEntity pl = kly_entity_by_guid(kly_runtime_ecs(rt), KLY_RUNTIME_PLAYER_GUID);
    if (kly_runtime_view_camera_rot(rt, pl, &cam)) {
        KlyVec3 f = kly_quat_rotate(cam, kly_v3(0, 0, -1));
        double len = sqrt((double)f.x * f.x + (double)f.z * f.z);
        if (len > 1e-4) {
            double fx = f.x / len, fz = f.z / len, ix = -fz * dx + fx * dz, iz = -fx * dx - fz * dz;
            dx = ix, dz = iz;
        }
    }
    bool want[4] = { dx > eps, dx < -eps, dz > eps, dz < -eps };
    pilot_press(rt, p, want);
    return !want[0] && !want[1] && !want[2] && !want[3];
}

static const JacVitals *vitals(KlyRuntime *rt) {
    KlyEntity e = kly_entity_by_guid(kly_runtime_ecs(rt), KLY_RUNTIME_PLAYER_GUID);
    return e ? kly_get(kly_runtime_ecs(rt), e, JacVitals) : NULL;
}

enum {
    PH_START, PH_TO_DOOR, PH_INTO_GALLERY, PH_BACK_TO_DOOR, PH_TO_PORTAL, PH_THROUGH_PORTAL, PH_TO_POND,
    PH_DYING, PH_IN_SPIRIT, PH_WALK_SPIRIT, PH_DONE,
};

#define SPIRIT_WALK_X 24.0
#define SPIRIT_WALK_Z 26.0

/* One tick of the story's input, decided from the state after the last
 * tick (so a replay, which only replays the recorded actions, agrees). */
static void pilot_step(KlyRuntime *rt, Pilot *p) {
    uint64_t t = kly_runtime_tick_index(rt);
    uint32_t before = p->phase;
    KlyZoneRef a;
    bool active = kly_runtime_view_active(rt, 0, &a);
    switch (p->phase) {
    case PH_START: /* the module gives Jac a character and vitals; land on the floor */
        if (t - p->phase_tick >= 30 && vitals(rt)) p->phase++;
        break;
    case PH_TO_DOOR: /* line up with the door (its opening is 1 m wide) */
        if (steer(rt, p, "Main", 19.0, p->door_z, 0.06)) p->phase++;
        break;
    case PH_INTO_GALLERY:
        if (steer(rt, p, "Main", 35.0, p->door_z, 0.06)) p->phase++;
        break;
    case PH_BACK_TO_DOOR:
        if (steer(rt, p, "Main", 19.0, p->door_z, 0.06)) p->phase++;
        break;
    case PH_TO_PORTAL: /* in front of the hall's portal (it faces +Z at z = 20) */
        if (steer(rt, p, "Main", 10.0, 24.0, 0.06)) p->phase++;
        break;
    case PH_THROUGH_PORTAL: /* walk in until the far side holds us */
        steer(rt, p, "Main", 10.0, 14.0, 0.06);
        if (strcmp(player_world(rt), "Outdoors") == 0) {
            p->crossed_tick = t;
            p->phase++;
        }
        break;
    case PH_TO_POND: /* out of the Meadow's portal, on towards the pond */
        steer(rt, p, "Outdoors", 32.0, 60.0, 0.06);
        if (vitals(rt) && vitals(rt)->dead) {
            pilot_release(rt, p);
            p->died_tick = t;
            p->phase++;
        }
        break;
    case PH_DYING:
        if (vitals(rt) && !vitals(rt)->dead && strcmp(player_world(rt), "Spirit") == 0) {
            p->shifted_tick = t;
            p->phase++;
        }
        break;
    case PH_IN_SPIRIT: /* a breath before walking on (the save is taken here) */
        if (t - p->phase_tick >= 20) p->phase++;
        break;
    case PH_WALK_SPIRIT:
        if (steer(rt, p, "Spirit", SPIRIT_WALK_X, SPIRIT_WALK_Z, 0.06)) p->phase++;
        break;
    default: break;
    }
    if (p->phase != before) p->phase_tick = t;
    if (active && a.world == kly_runtime_world(rt, "Main") &&
        strcmp(kly_world_zone_display_name(a.world, a.key), "Gallery") == 0)
        p->saw_gallery = true;
    if (rf_by_guid(rt, RF_AGENT_GUID)) p->saw_agent = true;
    if (active && a.world == kly_runtime_world(rt, "Outdoors")) p->saw_outdoors = true;
    if (kly_stream_zone_state(kly_runtime_streamer(rt), kly_zone_key("Outdoors", kly_iv3(0, 0, 0))).instantiated &&
        strcmp(player_world(rt), "Main") == 0)
        p->saw_meadow_full = true;
    if (kly_shift_active(kly_runtime_shifts(rt))) p->saw_blend = true;
    if (active && a.world == kly_runtime_world(rt, "Spirit")) p->saw_spirit = true;
    /* cinematics: the intro's dolly shot and its signal, then the
     * third-person camera behind Jac, following it through the portal */
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity brain = kly_entity_by_guid(ecs, MAIN_CAMERA_GUID), pcam = kly_entity_by_guid(ecs, PLAYER_CAMERA_GUID);
    const KlyDirector *intro = kly_get(ecs, kly_entity_by_guid(ecs, INTRO_DIRECTOR_GUID), KlyDirector);
    if (intro && intro->playing && intro->time > 1.0f && intro->time < 3.0f && brain) {
        KlyEntity ic = kly_entity_by_guid(ecs, INTRO_CAMERA_GUID);
        if (ic && kly_v3_dist(kly_get(ecs, brain, KlyTransform)->pos, kly_get(ecs, ic, KlyTransform)->pos) < 1e-3f)
            p->saw_intro_shot = true;
    }
    uint32_t ns;
    const KlyTimelineEvent *ev = kly_timeline_events(kly_runtime_timeline(rt), &ns);
    for (uint32_t i = 0; i < ns; ++i) p->saw_greet |= strcmp(ev[i].name, "greet") == 0;
    if (pcam && p->phase == PH_TO_DOOR && intro && !intro->playing) {
        const KlyCamThirdPerson *tp = kly_get(ecs, pcam, KlyCamThirdPerson);
        KlyWorld *cw, *jw;
        KlyGlobalPos cg, jg;
        KlyEntity jac = kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID);
        if (tp && kly_runtime_entity_global(rt, pcam, &cw, &cg) && kly_runtime_entity_global(rt, jac, &jw, &jg) && cw == jw) {
            KlyDVec3 c = kly_world_pos_to_d(cw, cg), j = kly_world_pos_to_d(jw, jg);
            double dz = c.z - j.z, dy = c.y - j.y;
            if (dz > 2.0 && dz < 4.5 && dy > 1.0) p->saw_camera_behind = true; /* behind (+Z) and above */
        }
    }
    const KlyPortalTraveller *ct = pcam ? kly_get(ecs, pcam, KlyPortalTraveller) : NULL;
    if (ct && ct->crossings >= 1 && !p->camera_crossed_tick) {
        p->camera_crossed_tick = kly_runtime_tick_index(rt);
        KlyWorld *cw;
        KlyGlobalPos cg;
        p->saw_camera_through_portal = kly_runtime_entity_global(rt, pcam, &cw, &cg) && strcmp(kly_world_key(cw), "Outdoors") == 0;
    }
    if (p->phase >= PH_IN_SPIRIT && brain) {
        KlyWorld *bw;
        KlyGlobalPos bg;
        if (kly_runtime_entity_global(rt, brain, &bw, &bg) && strcmp(kly_world_key(bw), "Spirit") == 0)
            p->saw_camera_in_spirit = true;
    }
}

/* The hall / gallery door: a door tile on the hall's east wall (x = 11). */
static bool find_door(KlyRuntime *rt, float *z) {
    const KlyTileset *ts = kly_runtime_tileset(rt, "interior");
    KlyTileGrid *g = kly_runtime_tiles(rt, kly_runtime_world(rt, "Main"));
    int32_t door = kly_tileset_find_tile(ts, "door");
    for (int32_t tz = 0; tz < 16; ++tz)
        if (kly_tile_grid_get(g, 11, 0, tz, KLY_TILE_LAYER_OPENING).tile == (uint16_t)door) {
            *z = ((float)tz + 0.5f) * 2.0f;
            return true;
        }
    return false;
}

static bool story_start(KlyRuntime *rt, Pilot *p) {
    memset(p, 0, sizeof *p);
    if (!kly_runtime_new_game(rt) || !find_door(rt, &p->door_z)) return false;
    p->phase_tick = kly_runtime_tick_index(rt);
    return true;
}

#define STORY_MAX_TICKS 6000

/* ---- the story ---- */

typedef struct Timing {
    double ms_per_tick;
    uint64_t ticks;
} Timing;

KLY_TEST(story_jac_first_session_end_to_end) {
    char root[512], rec[600];
    rf_copy_example(rf_dir("story", root, sizeof root));
    snprintf(rec, sizeof rec, "%s/session.krec", root);
    bool gpu = getenv("KLY_STORY_NO_GPU") == NULL;
    KlyRuntime *rt = story_runtime(root, KLY_RUNTIME_NO_THREADS, gpu);
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KLY_EXPECT(kly_runtime_module(rt, KLY_SCRIPTS_MODULE) != 0);
    KLY_EXPECT_EQ_INT(kly_project_pair_count(kly_runtime_project(rt)), 1);
    KLY_EXPECT_EQ_INT(kly_portal_link_count(kly_runtime_portals(rt)), 1); /* from links.klinks */
    Pilot p;
    KLY_REQUIRE(story_start(rt, &p));
    KlyZoneRef a;
    KLY_REQUIRE(kly_runtime_view_active(rt, 0, &a));
    KLY_EXPECT_STR(kly_world_zone_display_name(a.world, a.key), "Entrance Hall");
    KLY_REQUIRE(kly_runtime_record_start(rt, rec, KLY_DIGEST_ALL));
    bool rendered_portal = false, rendered_blend = false;
    enum { W = 96, H = 64 };
    uint8_t *px = kly_alloc(W * H * 4);
    KlyBinWriter save = { 0 };
    uint64_t save_tick = 0;
    static KlyStateDigest expect[400];
    uint32_t expect_n = 0;
    uint64_t t0 = kly_time_ns();
    while (p.phase != PH_DONE && kly_runtime_tick_index(rt) < STORY_MAX_TICKS) {
        pilot_step(rt, &p);
        if (p.phase == PH_IN_SPIRIT && !save_tick && kly_runtime_tick_index(rt) - p.phase_tick == 10) {
            kly_runtime_save_mem(rt, &save);
            save_tick = kly_runtime_tick_index(rt);
        }
        kly_runtime_tick(rt);
        if (save_tick && expect_n < 400) kly_runtime_digest(rt, KLY_DIGEST_PORTABLE, &expect[expect_n++]);
        /* key frames */
        if (kly_runtime_renderer(rt)) {
            KlyDVec3 pos;
            KlyWorld *w;
            if (!rendered_portal && p.phase == PH_THROUGH_PORTAL && player_pos(rt, &w, &pos) && pos.z < 22.5) {
                kly_runtime_wait_resident(rt); /* captures show what is loaded */
                KLY_EXPECT(kly_runtime_render_offscreen(rt, W, H, px));
                /* the portal fills the middle: the Meadow (grass, sky), not the hall's beige */
                const uint8_t *c = &px[((H / 2) * W + W / 2) * 4];
                bool beige = c[0] > c[1] && c[1] > c[2] && c[0] > 120 && c[0] > c[2] + 40; /* (a cloud is near white) */
                if (beige) fprintf(stderr, "    through the portal: %u %u %u\n", c[0], c[1], c[2]);
                KLY_EXPECT(!beige);
                rendered_portal = true;
            }
            KlyShiftBlend blend;
            KlyShift sh = kly_shift_active(kly_runtime_shifts(rt));
            if (!rendered_blend && sh && kly_shift_blend(kly_runtime_shifts(rt), sh, kly_runtime_time(rt), &blend) &&
                blend.t > 0.4f && blend.t < 0.6f) {
                kly_runtime_wait_resident(rt); /* captures show what is loaded */
                KLY_EXPECT(kly_runtime_render_offscreen(rt, W, H, px));
                rendered_blend = true;
            }
        }
    }
    double secs = (double)(kly_time_ns() - t0) * 1e-9;
    uint64_t ticks = kly_runtime_tick_index(rt);
    fprintf(stderr, "    story: %llu ticks in %.2f s (%.3f ms/tick incl. key frames); crossed at %llu, died at %llu, "
                    "in Spirit at %llu\n", (unsigned long long)ticks, secs, secs * 1000.0 / (double)(ticks ? ticks : 1),
            (unsigned long long)p.crossed_tick, (unsigned long long)p.died_tick, (unsigned long long)p.shifted_tick);
    KLY_EXPECT_EQ_INT(p.phase, PH_DONE);
    KLY_EXPECT(p.saw_gallery);
    KLY_EXPECT(p.saw_agent);
    KLY_EXPECT(p.saw_meadow_full); /* the far side streamed in before the crossing */
    KLY_EXPECT(p.saw_outdoors);
    KLY_EXPECT(p.saw_blend);
    KLY_EXPECT(p.saw_spirit);
    KLY_EXPECT(p.saw_intro_shot);
    KLY_EXPECT(p.saw_greet);
    KLY_EXPECT(p.saw_camera_behind);
    KLY_EXPECT(p.saw_camera_through_portal);
    KLY_EXPECT(p.camera_crossed_tick > p.crossed_tick); /* Jac first, then the camera following it */
    KLY_EXPECT(p.saw_camera_in_spirit);
    KlyEntity player = kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID);
    KLY_REQUIRE(player != 0);
    KLY_EXPECT_EQ_INT(kly_get(ecs, player, JacVitals)->deaths, 1);
    KLY_EXPECT(kly_get(ecs, player, KlyPortalTraveller) && kly_get(ecs, player, KlyPortalTraveller)->crossings >= 1);
    const KlyPhysicsHandle *h = kly_get(ecs, player, KlyPhysicsHandle);
    KLY_EXPECT(h && h->world == (uint64_t)(uintptr_t)kly_runtime_physics_world(rt, kly_runtime_world(rt, "Spirit")));
    /* Jac is the character made in the creator: from the .kchar asset,
     * baked into the rig and skinned mesh the animation system drives */
    const KlyCharacterAsset *look = kly_get(ecs, player, KlyCharacterAsset);
    KLY_EXPECT(look && look->asset == kly_assets_find(kly_runtime_assets(rt), "characters/jac.kchar"));
    const KlyCharacter *jac = kly_get(ecs, player, KlyCharacter);
    KLY_EXPECT(jac && jac->hair.style == KLY_CHAR_HAIR_CURLY && jac->garments.len == 3);
    KLY_EXPECT(kly_get(ecs, player, KlySkinnedMesh) && kly_get(ecs, player, KlyAnimRig));
    KLY_EXPECT(kly_runtime_char_bake(rt, player) != NULL);
    if (kly_runtime_renderer(rt)) {
        KLY_EXPECT(rendered_portal && rendered_blend);
    } else {
        fprintf(stderr, "    note: no Vulkan device, story key frames skipped\n");
    }
    KLY_EXPECT(kly_runtime_record_stop(rt));
    kly_free(px);
    kly_runtime_destroy(rt);
    KLY_REQUIRE(save_tick != 0);

    /* Load the save into a fresh runtime (other thread count) and continue. */
    KlyRuntime *b = story_runtime(root, 3, false);
    KLY_REQUIRE(b != NULL);
    KlySaveReport rep = { 0 };
    KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, &rep));
    kly_save_report_free(&rep);
    KLY_EXPECT_EQ_U64(kly_runtime_tick_index(b), save_tick);
    KLY_EXPECT_STR(player_world(b), "Spirit");
    Pilot q = p;
    q.phase = PH_IN_SPIRIT;
    q.phase_tick = save_tick - 10;
    memset(q.keys, 0, sizeof q.keys);
    KlyStateDigest got = { 0 };
    uint32_t mismatches = 0;
    for (uint32_t i = 0; i < expect_n; ++i) {
        pilot_step(b, &q);
        kly_runtime_tick(b);
        kly_runtime_digest(b, KLY_DIGEST_PORTABLE, &got);
        if (got.hash != expect[i].hash && mismatches++ == 0) {
            KlyDigestCell x, y;
            if (kly_digest_first_diff(&expect[i], &got, &x, &y))
                fprintf(stderr, "    after load, tick %llu: %s of %016llx differs\n", (unsigned long long)got.tick,
                        x.name, (unsigned long long)x.guid);
        }
    }
    KLY_EXPECT(expect_n > 30);
    KLY_EXPECT_EQ_INT(mismatches, 0);
    KLY_EXPECT_EQ_INT(q.phase, PH_DONE);
    kly_digest_free(&got);
    for (uint32_t i = 0; i < expect_n; ++i) kly_digest_free(&expect[i]);
    kly_bin_free(&save);
    kly_runtime_destroy(b);

    /* The recorded session (save included) replays identically with other
     * thread counts. */
    uint32_t workers[] = { 1, 4 };
    for (int i = 0; i < 2; ++i) {
        KlyRuntime *r = story_runtime(root, workers[i], false);
        KLY_REQUIRE(r != NULL);
        Pilot rp;
        KLY_REQUIRE(story_start(r, &rp));
        KLY_REQUIRE(kly_runtime_replay_start(r, rec, true));
        while (!kly_runtime_replay_finished(r)) kly_runtime_tick(r);
        KlyReplayResult res;
        kly_runtime_replay_result(r, &res);
        KLY_EXPECT(!res.diverged);
        if (res.diverged)
            fprintf(stderr, "    replay (%u workers) diverged at %llu: %s of %016llx\n", workers[i],
                    (unsigned long long)res.tick, res.component, (unsigned long long)res.guid);
        KLY_EXPECT_EQ_U64(res.verified, res.ticks); /* every recorded tick was compared */
        KLY_EXPECT(res.verified > 800);
        kly_runtime_destroy(r);
    }
}

/* ---- cinematics: the intro, the greeter's animator, the player's camera ---- */

static KlyVec3 entity_pos(KlyRuntime *rt, uint64_t guid) {
    KlyEntity e = kly_entity_by_guid(kly_runtime_ecs(rt), guid);
    const KlyTransform *t = e ? kly_get(kly_runtime_ecs(rt), e, KlyTransform) : NULL;
    return t ? t->pos : kly_v3(0, 0, 0);
}

/* Where Jac's face points, on the ground (world axes): from the posed
 * skeleton (between the eyes, from the head) turned by the entity. */
static bool jac_facing(KlyRuntime *rt, KlyEntity jac, KlyVec3 *out) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    const KlyAnimRig *rig = kly_get(ecs, jac, KlyAnimRig);
    const KlySkeleton *s = rig ? kly_anim_library_skeleton(kly_runtime_anim_library(rt), rig->skeleton) : NULL;
    if (!s) return false;
    kly_anim_present(kly_runtime_anim(rt), 1.0f);
    uint32_t n;
    const KlyMat4 *m = kly_anim_present_models(kly_runtime_anim(rt), jac, &n);
    int32_t head = kly_skeleton_find(s, "Head"), le = kly_skeleton_find(s, "LeftEye"), re = kly_skeleton_find(s, "RightEye");
    if (!m || head < 0 || le < 0 || re < 0 || n != kly_skeleton_bone_count(s)) return false;
    KlyVec3 o = kly_v3(0, 0, 0);
    KlyVec3 eyes = kly_v3_scale(kly_v3_add(kly_mat4_mul_point(m[le], o), kly_mat4_mul_point(m[re], o)), 0.5f);
    KlyVec3 f = kly_quat_rotate(kly_get(ecs, jac, KlyTransform)->rot, kly_v3_sub(eyes, kly_mat4_mul_point(m[head], o)));
    f.y = 0;
    if (kly_v3_len(f) < 1e-4f) return false;
    *out = kly_v3_norm(f);
    return true;
}

KLY_TEST(story_intro_greeter_and_third_person_camera) {
    char root[512];
    rf_copy_example(rf_dir("story-cine", root, sizeof root));
    KlyRuntime *rt = story_runtime(root, 2, false);
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KLY_REQUIRE(kly_runtime_new_game(rt));
    KlyEntity jac = kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID);
    KlyEntity brain = kly_entity_by_guid(ecs, MAIN_CAMERA_GUID), greeter = kly_entity_by_guid(ecs, GREETER_GUID);
    KLY_REQUIRE(jac && brain && greeter);
    /* the intro: the dolly camera has the view, Jac is held */
    kly_runtime_run_ticks(rt, 120);
    KlyVec3 j0 = entity_pos(rt, KLY_RUNTIME_PLAYER_GUID);
    KLY_EXPECT(kly_v3_dist(entity_pos(rt, MAIN_CAMERA_GUID), entity_pos(rt, INTRO_CAMERA_GUID)) < 1e-3f);
    rf_key(rt, KLY_KEY_D, true);
    kly_runtime_run_ticks(rt, 30);
    rf_key(rt, KLY_KEY_D, false);
    KLY_EXPECT(kly_get(ecs, jac, KlyPlayer)->frozen);
    KlyVec3 j1 = entity_pos(rt, KLY_RUNTIME_PLAYER_GUID);
    KLY_EXPECT(fabsf(j1.x - j0.x) < 0.05f);
    /* the intro is over after 5 s: view 0 renders the player's camera, behind Jac */
    kly_runtime_run_ticks(rt, 200);
    const KlyDirector *intro = kly_get(ecs, kly_entity_by_guid(ecs, INTRO_DIRECTOR_GUID), KlyDirector);
    KLY_EXPECT(intro && !intro->playing && intro->finished);
    KLY_EXPECT(!kly_get(ecs, jac, KlyPlayer)->frozen);
    float blend;
    KLY_EXPECT(kly_camera_brain_live(kly_runtime_cameras(rt), brain, &blend) == kly_entity_by_guid(ecs, PLAYER_CAMERA_GUID));
    KlyVec3 jp = entity_pos(rt, KLY_RUNTIME_PLAYER_GUID), cp = entity_pos(rt, MAIN_CAMERA_GUID);
    fprintf(stderr, "    jac %.2f %.2f %.2f, camera %.2f %.2f %.2f\n", jp.x, jp.y, jp.z, cp.x, cp.y, cp.z);
    KLY_EXPECT(cp.z - jp.z > 2.0f && cp.z - jp.z < 4.5f);
    KLY_EXPECT(cp.y - jp.y > 1.0f);
    /* camera-relative walking: D moves Jac to the camera's right (+X) */
    rf_key(rt, KLY_KEY_D, true);
    kly_runtime_run_ticks(rt, 30);
    rf_key(rt, KLY_KEY_D, false);
    KlyVec3 jq = entity_pos(rt, KLY_RUNTIME_PLAYER_GUID);
    KLY_EXPECT(jq.x - jp.x > 1.0f && fabsf(jq.z - jp.z) < 0.3f);
    /* Jac (the creator's character, baked and skinned) faces the way it
     * walked, not backwards */
    KLY_REQUIRE(kly_runtime_char_bake(rt, jac) != NULL);
    KlyVec3 face;
    KLY_REQUIRE(jac_facing(rt, jac, &face));
    KlyVec3 moved = kly_v3_norm(kly_v3(jq.x - jp.x, 0, jq.z - jp.z));
    fprintf(stderr, "    jac walked %.2f %.2f, faces %.2f %.2f\n", moved.x, moved.z, face.x, face.z);
    KLY_EXPECT(kly_v3_dot(face, moved) > 0.95f);
    /* walking ahead (W): away from the camera, along its forward */
    KlyQuat cam;
    KLY_REQUIRE(kly_runtime_view_camera_rot(rt, jac, &cam));
    KlyVec3 cf = kly_quat_rotate(cam, kly_v3(0, 0, -1));
    cf.y = 0;
    cf = kly_v3_norm(cf);
    rf_key(rt, KLY_KEY_W, true);
    kly_runtime_run_ticks(rt, 30);
    rf_key(rt, KLY_KEY_W, false);
    KlyVec3 jw = entity_pos(rt, KLY_RUNTIME_PLAYER_GUID);
    moved = kly_v3_norm(kly_v3(jw.x - jq.x, 0, jw.z - jq.z));
    KLY_REQUIRE(jac_facing(rt, jac, &face));
    fprintf(stderr, "    jac walked %.2f %.2f, faces %.2f %.2f, camera forward %.2f %.2f\n", moved.x, moved.z, face.x,
            face.z, cf.x, cf.z);
    KLY_EXPECT(kly_v3_dot(moved, cf) > 0.9f);
    KLY_EXPECT(kly_v3_dot(face, moved) > 0.95f && kly_v3_dot(face, cf) > 0.9f);
    /* walking up to the greeter: its animator waves (near), from the full
     * wave's side of the 1D tree */
    KlyAnimLayerInfo li;
    KLY_REQUIRE(kly_animator_inspect(kly_runtime_anim(rt), greeter, &li, 1) == 1);
    KLY_EXPECT_STR(li.state_name, "idle");
    kly_get_mut(ecs, jac, KlyTransform)->pos = kly_v3(15.5f, 0.2f, 15.5f);
    kly_portal_traveller_reset(ecs, jac);
    kly_runtime_run_ticks(rt, 40);
    KLY_REQUIRE(kly_animator_inspect(kly_runtime_anim(rt), greeter, &li, 1) == 1);
    KLY_EXPECT_STR(li.state_name, "wave");
    /* the greeter (a glTF model, facing +Z as authored) waves towards Jac */
    {
        KlyVec3 gp = entity_pos(rt, GREETER_GUID), to = kly_v3_sub(entity_pos(rt, KLY_RUNTIME_PLAYER_GUID), gp);
        KlyVec3 gf = kly_quat_rotate(kly_get(ecs, greeter, KlyTransform)->rot, kly_v3(0, 0, 1));
        to.y = 0;
        KLY_EXPECT(kly_v3_dot(kly_v3_norm(to), gf) > 0.5f);
    }
    float near = 0, dist = 99;
    KLY_EXPECT(kly_animator_get(ecs, greeter, "near", &near) && near == 1.0f);
    KLY_EXPECT(kly_animator_get(ecs, greeter, "distance", &dist) && dist < 3.0f);
    /* and back to idle when Jac leaves (after its wave's exit time) */
    kly_get_mut(ecs, jac, KlyTransform)->pos = kly_v3(24.0f, 0.2f, 17.0f);
    kly_portal_traveller_reset(ecs, jac);
    kly_runtime_run_ticks(rt, 180);
    KLY_REQUIRE(kly_animator_inspect(kly_runtime_anim(rt), greeter, &li, 1) == 1);
    KLY_EXPECT_STR(li.state_name, "idle");
    kly_runtime_destroy(rt);
}

/* ---- the game module, built from the project with zig cc ---- */

static const char *repo_include(char *buf, size_t cap) {
    char ex[512];
    rf_example_dir(ex, sizeof ex);
    KlyStr jac = kly_path_dirname(kly_str(ex));
    KlyStr repo = kly_path_dirname(jac);
    snprintf(buf, cap, "%.*s/include", (int)repo.len, repo.ptr);
    return buf;
}

static const char *zig_path(void) {
    const char *z = getenv("ZIG");
    return z && *z && kly_fs_exists(z) ? z : NULL;
}

KLY_TEST(story_scripts_build_load_and_hot_reload_from_the_project) {
    if (!zig_path()) {
        fprintf(stderr, "    skip: zig not found (set ZIG)\n");
        return;
    }
    char root[512], inc[512];
    rf_copy_example(rf_dir("story-module", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){
        .project_path = root, .workers = 2, .settings_path = "", .assets = true, .cook_assets = true,
        .build_modules = true, .hot_reload = true, .engine_include = repo_include(inc, sizeof inc),
        .compiler = zig_path() });
    KLY_REQUIRE(rt != NULL);
    uint32_t id = kly_runtime_module(rt, KLY_SCRIPTS_MODULE);
    KLY_REQUIRE(id != 0);
    KlyModuleHost *host = kly_runtime_modules(rt);
    KLY_EXPECT_EQ_INT(kly_module_host_system_count(host, id), 4); /* the script dispatch */
    KLY_EXPECT(kly_module_host_ctx(host, id)->host_user == kly_runtime_game_api(rt));
    KlyEntity p = kly_runtime_new_game(rt);
    KLY_REQUIRE(p);
    kly_runtime_run_ticks(rt, 5);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyId vit = kly_component_lookup(ecs, "JacVitals");
    KLY_REQUIRE(vit != 0);
    KLY_EXPECT(kly_get_id(ecs, p, vit) != NULL); /* the module's controller found the player */
    KLY_EXPECT(kly_has(ecs, p, KlyCharacterBody));
    /* Doors (the door tiles' spawns) carry the module's component. */
    KlyId door = kly_component_lookup(ecs, "JacDoor");
    uint32_t doors = 0;
    for (uint32_t i = 1; door && i < kly_entity_count(ecs) + 4096; ++i) {
        KlyEntity d = kly_entity_from_index(ecs, i);
        if (d && kly_entity_alive(ecs, d) && kly_entity_name(ecs, d) && !strcmp(kly_entity_name(ecs, d), "door") &&
            kly_get_id(ecs, d, door))
            doors++;
    }
    KLY_EXPECT(doors >= 1);
    /* Edit the source: the next frame boundaries rebuild and swap it. */
    char src[700];
    snprintf(src, sizeof src, "%s/scripts/JacDoor.c", root);
    size_t n;
    char *text = kly_fs_read(src, &n);
    KLY_REQUIRE(text);
    KlyStrBuf edited = { 0 };
    kly_sb_append_c(&edited, text);
    kly_sb_append_c(&edited, "\n/* edited */\n");
    kly_free(text);
    uint64_t before = kly_fs_mtime(src), start = kly_time_ns();
    while (kly_time_ns() - start < 20ull * 1000 * 1000) { /* a newer modification time than the build saw */
    }
    KLY_REQUIRE(kly_fs_write(src, edited.data, edited.len));
    KLY_EXPECT(kly_fs_mtime(src) != before);
    kly_sb_free(&edited);
    uint32_t reloaded = 0;
    start = kly_time_ns();
    while (!reloaded && kly_time_ns() - start < 60ull * 1000 * 1000 * 1000) {
        kly_runtime_frame_boundary(rt);
        reloaded = kly_module_host_last_report(host)->event == KLY_MODULE_EVENT_RELOAD;
    }
    KLY_EXPECT(reloaded);
    KLY_EXPECT(kly_module_host_last_report(host)->ok);
    KLY_EXPECT_EQ_INT(kly_module_host_ctx(host, id)->generation, 2);
    KLY_EXPECT(kly_get_id(ecs, p, vit) != NULL); /* state lives in components: kept */
    kly_runtime_run_ticks(rt, 5);
    kly_runtime_destroy(rt);
}
