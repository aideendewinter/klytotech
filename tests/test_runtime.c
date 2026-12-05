/* Runtime: the integrated loop end to end, headless. */
#include "runtime_fixtures.h"

#include <math.h>

static KlyRuntime *line_runtime(const char *root, uint32_t workers, bool sync_agents) {
    KlyRouteGraph *routes = rf_routes();
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){
        .project_path = root, .workers = workers, .agents_synchronous = sync_agents, .routes = routes,
        .settings_path = "" });
    kly_route_graph_destroy(routes);
    return rt;
}

static KlyEntity start_line_game(KlyRuntime *rt) {
    rf_add_walker(rt, 2);
    KlyEntity p = kly_runtime_new_game(rt);
    KlyPlayer *pl = kly_get_mut(kly_runtime_ecs(rt), p, KlyPlayer);
    if (pl) pl->speed = 64.0f;
    return p;
}

static bool instantiated(KlyRuntime *rt, KlyZoneKey k) {
    KlyZoneKey keys[32];
    uint32_t n = kly_runtime_instantiated(rt, keys, 32);
    for (uint32_t i = 0; i < n && i < 32; ++i)
        if (keys[i] == k) return true;
    return false;
}

/* Every instantiated line zone's static floor sits exactly at its zone-local
 * position plus (zone anchor - physics origin anchor) in physics space. */
static int checked;

static void expect_floors_exact(KlyRuntime *rt, int active_x) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyPhysicsWorld *pw = kly_runtime_physics_world(rt, kly_runtime_world(rt, "Main"));
    KLY_REQUIRE(pw != NULL);
    for (int x = 0; x < RF_LINE_ZONES; ++x) {
        if (!instantiated(rt, rf_zone(x))) continue;
        KlyEntity f = rf_by_guid(rt, rf_floor_guid(x));
        const KlyPhysicsHandle *h = f ? kly_get(ecs, f, KlyPhysicsHandle) : NULL;
        if (!h || !h->body) continue; /* instantiated this tick: its body comes with the next step */
        checked++;
        KlyVec3 p = kly_physics_body_position(pw, h->body);
        KLY_EXPECT(p.x == 64.0f + (float)((x - active_x) * 128) && p.y == -0.5f && p.z == 64.0f);
        KLY_EXPECT(kly_get(ecs, f, KlyTransform)->pos.x == 64.0f); /* ECS stays zone-local */
    }
}

KLY_TEST(runtime_walk_streams_zones_agents_and_rebases) {
    char root[512];
    rf_line_project(rf_dir("walk", root, sizeof root));
    KlyRuntime *rt = line_runtime(root, 2, false);
    KLY_REQUIRE(rt != NULL);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity player = start_line_game(rt);
    KLY_REQUIRE(player != 0);
    KLY_EXPECT(kly_runtime_settled(rt));
    /* Start: Entrance Hall active, its Full neighbour loaded, the rest not. */
    KlyZoneRef active;
    KLY_REQUIRE(kly_runtime_view_active(rt, 0, &active));
    KLY_EXPECT(active.key == rf_zone(0));
    KLY_EXPECT_STR(kly_world_zone_display_name(kly_runtime_world(rt, "Main"), active.key), "Entrance Hall");
    KLY_EXPECT(instantiated(rt, rf_zone(0)) && instantiated(rt, rf_zone(1)));
    KLY_EXPECT(!instantiated(rt, rf_zone(2)) && !instantiated(rt, rf_zone(RF_FAR_ZONE)));
    KLY_EXPECT(rf_by_guid(rt, rf_crate_guid(0)) && rf_by_guid(rt, rf_crate_guid(1)) && !rf_by_guid(rt, rf_crate_guid(2)));
    KLY_EXPECT(!rf_by_guid(rt, RF_AGENT_GUID)); /* its zone (2) is not Full */
    RfInput in = { 0 };
    rf_drive(rt, &in);
    kly_runtime_tick(rt); /* bodies are created by the first PhysicsSync */
    expect_floors_exact(rt, 0);

    int last_active = 0, changes = 0, pending = -1;
    bool agent_seen = false, agent_gone_again = false;
    for (int t = 0; t < 420; ++t) {
        rf_drive(rt, &in);
        kly_runtime_tick(rt);
        KLY_REQUIRE(kly_runtime_view_active(rt, 0, &active));
        int ax = kly_world_zone_anchor(kly_runtime_world(rt, "Main"), active.key).x;
        /* The active zone changes at the end of a tick; the rebase lands at
         * the next physics step. */
        if (pending >= 0) {
            expect_floors_exact(rt, pending);
            pending = -1;
        }
        if (ax != last_active) {
            changes++;
            last_active = ax;
            pending = ax;
            /* zones two cells behind are dropped */
            if (ax >= 2) KLY_EXPECT(!instantiated(rt, rf_zone(ax - 2)) || ax - 2 < 0);
        }
        bool agent = rf_by_guid(rt, RF_AGENT_GUID) != 0;
        if (agent) agent_seen = true;
        if (agent_seen && !agent && ax == 3) agent_gone_again = true;
        if (agent) KLY_EXPECT(instantiated(rt, rf_zone(2)));
    }
    KLY_EXPECT_EQ_INT(changes, 3);
    KLY_EXPECT(checked >= 6);
    KLY_EXPECT_EQ_INT(last_active, 3);
    KLY_EXPECT(agent_seen);
    KLY_EXPECT(!agent_gone_again); /* zone 2 stays Full next to zone 3 */
    KLY_EXPECT(instantiated(rt, rf_zone(2)) && instantiated(rt, rf_zone(3)) && !instantiated(rt, rf_zone(0)));
    /* The player is in zone 3 with a zone-local position, not a huge one. */
    KlyEntity pz = kly_target(ecs, player, KLY_ID(InZone), 0);
    KLY_EXPECT(kly_entity_guid(ecs, pz) == rf_zone(3));
    const KlyTransform *pt = kly_get(ecs, player, KlyTransform);
    KLY_EXPECT(pt->pos.x >= 0 && pt->pos.x < 128.0f);
    /* zone events arrived in order */
    KlyZoneEvent ev[16];
    uint32_t n = kly_runtime_poll_zone_events(rt, ev, 16);
    KLY_EXPECT(n >= 7);
    KLY_EXPECT(ev[n - 1].type == KLY_ZONE_ENTERED && ev[n - 1].zone.key == rf_zone(3));
    kly_runtime_destroy(rt);
}

/* ---- saves ---- */

#define SAVE_AFTER 250
#define CONTINUE 220

KLY_TEST(runtime_save_load_into_fresh_runtime_continues_identically) {
    char root[512];
    rf_line_project(rf_dir("saveload", root, sizeof root));
    KlyRuntime *a = line_runtime(root, 2, false);
    KLY_REQUIRE(a != NULL);
    KLY_REQUIRE(start_line_game(a) != 0);
    RfInput in = { 0 };
    /* Save at a tick where residency is settled (lockstep loads land one
     * tick after they are requested). */
    while (kly_runtime_tick_index(a) < SAVE_AFTER || !kly_runtime_settled(a)) {
        rf_drive(a, &in);
        kly_runtime_tick(a);
    }
    uint64_t save_tick = kly_runtime_tick_index(a);
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    KLY_REQUIRE(save.bytes.len > 0);
    static KlyStateDigest expect[CONTINUE];
    memset(expect, 0, sizeof expect);
    for (int i = 0; i < CONTINUE; ++i) {
        rf_drive(a, &in);
        kly_runtime_tick(a);
        kly_runtime_digest(a, KLY_DIGEST_PORTABLE, &expect[i]);
    }
    KlyGlobalPos pa;
    KLY_EXPECT(kly_runtime_view_focus(a, 0, &pa));
    kly_runtime_destroy(a);

    KlyRuntime *b = line_runtime(root, 3, false);
    KLY_REQUIRE(b != NULL);
    rf_register_walker(b);
    KlySaveReport rep = { 0 };
    KLY_REQUIRE(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, &rep));
    kly_save_report_free(&rep);
    KLY_EXPECT_EQ_U64(kly_runtime_tick_index(b), save_tick);
    KLY_EXPECT(rf_by_guid(b, KLY_RUNTIME_PLAYER_GUID) != 0);
    RfInput inb = { 0 };
    KlyStateDigest got = { 0 };
    int mismatches = 0;
    for (int i = 0; i < CONTINUE; ++i) {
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
    KlyGlobalPos pb;
    KLY_EXPECT(kly_runtime_view_focus(b, 0, &pb));
    KLY_EXPECT(kly_iv3_eq(pa.cell, pb.cell) && memcmp(&pa.local, &pb.local, sizeof pa.local) == 0);
    for (int i = 0; i < CONTINUE; ++i) kly_digest_free(&expect[i]);
    kly_digest_free(&got);
    kly_bin_free(&save);
    kly_runtime_destroy(b);
}

/* ---- record and replay ---- */

#define SESSION_TICKS 480

static void record_session(const char *root, const char *path, uint32_t workers, bool sync_agents) {
    KlyRuntime *rt = line_runtime(root, workers, sync_agents);
    KLY_REQUIRE(rt && start_line_game(rt));
    KLY_REQUIRE(kly_runtime_record_start(rt, path, KLY_DIGEST_ALL));
    RfInput in = { 0 };
    for (int t = 0; t < SESSION_TICKS; ++t) {
        rf_drive(rt, &in);
        kly_runtime_tick(rt);
    }
    KLY_EXPECT(kly_runtime_record_stop(rt));
    kly_runtime_destroy(rt);
}

typedef struct Inject {
    KlyRuntime *rt;
    uint64_t at_tick, guid;
} Inject;

/* Nudges one entity's transform during one tick (after physics). */
static void inject_system(KlyIter *it) {
    Inject *inj = it->ctx;
    if (kly_runtime_tick_index(inj->rt) + 1 != inj->at_tick) return;
    KlyEcs *ecs = kly_runtime_ecs(inj->rt);
    KlyEntity e = kly_entity_by_guid(ecs, inj->guid);
    KlyTransform *t = e ? kly_get_mut(ecs, e, KlyTransform) : NULL;
    if (t) t->pos.y += 0.001f;
}

static KlyReplayResult replay_session(const char *root, const char *path, uint32_t workers, bool sync_agents,
                                      const Inject *inject) {
    KlyReplayResult res = { 0 };
    KlyRuntime *rt = line_runtime(root, workers, sync_agents);
    if (!rt) return res;
    Inject inj = inject ? *inject : (Inject){ 0 };
    inj.rt = rt;
    if (inject)
        kly_system_register(kly_runtime_ecs(rt), &(KlySystemDesc){ .name = "test.inject", .phase = KLY_PHASE_PRE_RENDER,
                                                                    .fn = inject_system, .ctx = &inj, .main_thread = true });
    if (start_line_game(rt) && kly_runtime_replay_start(rt, path, true)) {
        while (!kly_runtime_replay_finished(rt)) kly_runtime_tick(rt);
        kly_runtime_replay_result(rt, &res);
    }
    kly_runtime_destroy(rt);
    return res;
}

KLY_TEST(runtime_replay_is_identical_across_thread_counts) {
    char root[512], path[600];
    rf_line_project(rf_dir("replay", root, sizeof root));
    snprintf(path, sizeof path, "%s/session.krec", root);
    record_session(root, path, KLY_RUNTIME_NO_THREADS, true);
    uint32_t workers[] = { 1, 4 };
    for (int i = 0; i < 2; ++i) {
        KlyReplayResult r = replay_session(root, path, workers[i], i == 0, NULL);
        KLY_EXPECT(!r.diverged);
        if (r.diverged)
            fprintf(stderr, "    diverged at %llu: %s of %016llx\n", (unsigned long long)r.tick, r.component,
                    (unsigned long long)r.guid);
        KLY_EXPECT_EQ_U64(r.verified, SESSION_TICKS);
    }
}

KLY_TEST(runtime_replay_reports_first_divergent_tick_and_component) {
    char root[512], path[600];
    rf_line_project(rf_dir("diverge", root, sizeof root));
    snprintf(path, sizeof path, "%s/session.krec", root);
    record_session(root, path, 2, false);
    Inject inj = { .at_tick = 300, .guid = rf_crate_guid(3) };
    KlyReplayResult r = replay_session(root, path, 2, false, &inj);
    KLY_EXPECT(r.diverged);
    KLY_EXPECT_EQ_U64(r.tick, 300);
    KLY_EXPECT_STR(r.component, "KlyTransform");
    KLY_EXPECT_EQ_U64(r.guid, rf_crate_guid(3));
    KLY_EXPECT(r.expected != r.actual);
}

KLY_TEST(runtime_player_cli_records_and_verifies) {
    char root[512], path[600];
    rf_line_project(rf_dir("cli", root, sizeof root));
    snprintf(path, sizeof path, "%s/cli.krec", root);
    char ticks[] = "90", headless[] = "--headless", tflag[] = "--ticks", recf[] = "--record", quiet[] = "--quiet";
    char prog[] = "klyto-player", replay[] = "--replay", verify[] = "--verify", wflag[] = "--workers", three[] = "3";
    char *rec[] = { prog, root, headless, tflag, ticks, recf, path, quiet };
    KLY_EXPECT_EQ_INT(kly_player_main(8, rec), 0);
    char *ver[] = { prog, root, headless, replay, path, verify, quiet, wflag, three };
    KLY_EXPECT_EQ_INT(kly_player_main(9, ver), 0);
    char *bad[] = { prog, verify };
    KLY_EXPECT_EQ_INT(kly_player_main(2, bad), KLY_PLAYER_EXIT_ERROR);
    /* the project changed since the recording: the replay diverges, which
     * has its own exit code (a broken game build has another) */
    char zone[700];
    snprintf(zone, sizeof zone, "%s/worlds/Main/zones/x+0000.y+0000.z+0000.kzone", root);
    size_t n = 0;
    char *text = kly_fs_read(zone, &n);
    KLY_REQUIRE(text);
    char *at = strstr(text, "pos 70.0 0.5 40.0");
    KLY_REQUIRE(at);
    memcpy(at, "pos 70.0 3.5 40.0", 17); /* the crate starts higher and falls */
    KLY_REQUIRE(kly_fs_write(zone, text, n));
    kly_free(text);
    KLY_EXPECT_EQ_INT(kly_player_main(9, ver), KLY_PLAYER_EXIT_DIVERGED);
}

/* ---- steady state ---- */

KLY_TEST(runtime_steady_state_ticks_do_not_allocate) {
    char root[512];
    rf_line_project(rf_dir("alloc", root, sizeof root));
    KlyRuntime *rt = line_runtime(root, 2, true);
    KLY_REQUIRE(rt && start_line_game(rt));
    kly_runtime_run_ticks(rt, 240); /* crates come to rest, agents settle into their schedule */
    uint64_t before = kly_mem_total_allocations();
    kly_runtime_run_ticks(rt, 120);
    uint64_t allocs = kly_mem_total_allocations() - before;
    if (allocs) fprintf(stderr, "    %llu allocations in 120 steady ticks\n", (unsigned long long)allocs);
    KLY_EXPECT_EQ_U64(allocs, 0);
    kly_runtime_destroy(rt);
}

/* A display outage in the middle of a recorded session: paused, the
 * outage frames run no ticks; with tick-while-lost they run the ticks the
 * (uneven) elapsed time asks for, with no input. Either way a replay on
 * other thread counts runs the same ticks with the same digests. */
KLY_TEST(runtime_outage_frames_tick_only_when_asked_and_replay) {
    char root[512], path[600];
    rf_line_project(rf_dir("outage", root, sizeof root));
    snprintf(path, sizeof path, "%s/session.krec", root);
    static const double gaps[] = { 0.013, 0.021, 0.0, 0.05, 0.0167, 0.2, 0.009 };
    uint64_t total = 0;
    for (int keep = 0; keep < 2; ++keep) {
        KlyRuntime *rt = line_runtime(root, KLY_RUNTIME_NO_THREADS, false);
        KLY_REQUIRE(rt && start_line_game(rt));
        KLY_REQUIRE(kly_runtime_record_start(rt, path, KLY_DIGEST_ALL));
        RfInput in = { 0 };
        for (int t = 0; t < 120; ++t) {
            rf_drive(rt, &in);
            kly_runtime_tick(rt);
        }
        KLY_EXPECT(!kly_runtime_tick_while_lost(rt));
        kly_runtime_set_tick_while_lost(rt, keep == 1);
        kly_input_release_all(kly_runtime_input(rt));
        uint64_t before = kly_runtime_tick_index(rt);
        uint32_t ran = 0;
        for (int round = 0; round < 6; ++round)
            for (size_t g = 0; g < sizeof gaps / sizeof gaps[0]; ++g) ran += kly_runtime_outage_frame(rt, gaps[g]);
        KLY_EXPECT_EQ_U64(kly_runtime_tick_index(rt) - before, ran);
        if (keep) KLY_EXPECT(ran >= 40); /* 1.9 s of frames at 60 Hz, at most 8 per frame */
        else KLY_EXPECT_EQ_INT(ran, 0);
        for (int t = 0; t < 60; ++t) {
            rf_drive(rt, &in);
            kly_runtime_tick(rt);
        }
        total = kly_runtime_tick_index(rt);
        KLY_EXPECT(kly_runtime_record_stop(rt));
        kly_runtime_destroy(rt);
        KlyReplayResult r = replay_session(root, path, 4, false, NULL);
        KLY_EXPECT(!r.diverged);
        KLY_EXPECT_EQ_U64(r.verified, total);
    }
}
