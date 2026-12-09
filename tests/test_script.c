/* Component scripts (kly/script.h): callback order and counts, lifecycle
 * (enable, disable, destroy), defaults, the player option, trigger and
 * collision callbacks, spawning, determinism across worker counts, and the
 * project's scripts/ folder built with zig cc and hot-reloaded with its
 * state kept.
 *
 * The test scripts (tests/fixtures/scripts) are compiled into this test
 * (KLY_MODULE_STATIC) as the scripts module, so most of this runs without
 * a compiler; the scripts_folder_* cases build the same files with zig. */
#define KLY_MODULE_STATIC
#include "runtime_fixtures.h"

#include "kly/module.h"
#include "kly/prefab.h"
#include "kly/script.h"
#include "kly/thread.h"

#include "fixtures/scripts/PlayerTag.c"
#include "fixtures/scripts/Probe.c"
#include "fixtures/scripts/ProbeClock.c"
#include "fixtures/scripts/ProbeFirst.c"
#include "fixtures/scripts/SignalProbe.c"
#include "fixtures/scripts/Touch.c"
#include "fixtures/scripts/TimerProbe.c"
#include "fixtures/scripts/EventProbe.c"
#include "fixtures/scripts/PrefabProbe.c"

static const KlyScriptDef *const test_scripts[] = { &PlayerTag__kly_script, &Probe__kly_script, &ProbeClock__kly_script,
                                                    &ProbeFirst__kly_script, &SignalProbe__kly_script, &Touch__kly_script,
                                                    &TimerProbe__kly_script, &EventProbe__kly_script,
                                                    &PrefabSpawner__kly_script, &PrefabPart__kly_script };
static void scripts_load(KlyModuleCtx *ctx) { kly_scripts_load(ctx, test_scripts, KLY_ARRAY_COUNT(test_scripts)); }
static void scripts_unload(KlyModuleCtx *ctx) { kly_scripts_unload(ctx); }
static const KlyStaticModule scripts_module = { KLY_SCRIPTS_MODULE, scripts_load, scripts_unload };

#define CLOCK_GUID 5100u
#define PROBE_A_GUID 5001u
#define PROBE_B_GUID 5000u
#define SENSOR_GUID 5200u
#define DROPPER_GUID 5201u
#define PLAYER_SENSOR_GUID 5202u

/* The line project, with scripted entities in zone 0: a clock, two
 * probes (B before A by GUID; B also has ProbeFirst; A spawns a copy of
 * itself at its third update), a sensor slab a dynamic box falls through
 * onto the floor (both with Touch), and a sensor where the player starts. */
static void script_project(const char *root) {
    rf_line_project(root);
    const char *rel = "worlds/Main/zones/x+0000.y+0000.z+0000.kzone";
    size_t n;
    char *text = rf_read_rel(root, rel, &n);
    KLY_REQUIRE(text != NULL);
    KlyStrBuf z = { 0 };
    kly_sb_append_c(&z, text);
    kly_free(text);
    kly_sb_appendf(&z,
                   "entity %u {\n    KlyName name=\"clock\"\n    KlyTransform\n    ProbeClock\n}\n"
                   "entity %u {\n    KlyName name=\"probe_a\"\n"
                   "    KlyTransform { pos 10.0 1.0 10.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                   "    Probe spawn_at=3\n}\n"
                   "entity %u {\n    KlyName name=\"probe_b\"\n"
                   "    KlyTransform { pos 12.0 1.0 10.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                   "    Probe speed=0.0\n    ProbeFirst\n}\n"
                   "entity %u {\n    KlyName name=\"sensor\"\n"
                   "    KlyTransform { pos 30.0 2.0 30.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                   "    KlyRigidBody motion=0 sensor=#true\n"
                   "    KlyCollider type=1 { half_extents 1.0 0.2 1.0 }\n"
                   "    Touch\n}\n"
                   "entity %u {\n    KlyName name=\"dropper\"\n"
                   "    KlyTransform { pos 30.0 4.0 30.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                   "    KlyRigidBody motion=2 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
                   "    KlyCollider type=1 { half_extents 0.3 0.3 0.3 }\n"
                   "    Touch\n}\n"
                   "entity %u {\n    KlyName name=\"player_sensor\"\n"
                   "    KlyTransform { pos 50.0 1.0 50.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                   "    KlyRigidBody motion=0 sensor=#true\n"
                   "    KlyCollider type=1 { half_extents 1.5 1.5 1.5 }\n"
                   "    Touch\n}\n"
                   "entity 5300 {\n    KlyName name=\"player_start\"\n"
                   "    KlyTransform { pos 50.0 0.5 50.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n}\n",
                   CLOCK_GUID, PROBE_A_GUID, PROBE_B_GUID, SENSOR_GUID, DROPPER_GUID, PLAYER_SENSOR_GUID);
    rf_write(root, rel, kly_sb_cstr(&z));
    kly_sb_free(&z);
}

static KlyRuntime *script_runtime(const char *root, uint32_t workers) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = "",
                                                           .static_modules = &scripts_module, .static_module_count = 1 });
    if (rt) kly_runtime_new_game(rt);
    return rt;
}

#define GET(rt, guid, T) ((T *)kly_get_mut(kly_runtime_ecs(rt), rf_by_guid((rt), (guid)), T))

/* ---- callbacks ---- */

KLY_TEST(script_callbacks_run_once_per_tick_in_a_fixed_order) {
    char root[512];
    script_project(rf_dir("script-order", root, sizeof root));
    KlyRuntime *rt = script_runtime(root, 2);
    KLY_REQUIRE(rt != NULL);
    KLY_EXPECT(kly_runtime_module(rt, KLY_SCRIPTS_MODULE) != 0);
    kly_runtime_run_ticks(rt, 10);
    Probe *a = GET(rt, PROBE_A_GUID, Probe), *b = GET(rt, PROBE_B_GUID, Probe);
    ProbeFirst *bf = GET(rt, PROBE_B_GUID, ProbeFirst);
    KLY_REQUIRE(a && b && bf);
    /* once: awake, enable, start; then every tick: fixed, update, late */
    KLY_EXPECT_EQ_INT(a->awakes, 1);
    KLY_EXPECT_EQ_INT(a->enables, 1);
    KLY_EXPECT_EQ_INT(a->starts, 1);
    KLY_EXPECT_EQ_INT(b->starts, 1);
    KLY_EXPECT_EQ_INT(a->updates, 10);
    KLY_EXPECT_EQ_INT(a->fixed, 10);
    KLY_EXPECT_EQ_INT(a->lates, 10);
    KLY_EXPECT_EQ_INT(a->disables, 0);
    KLY_EXPECT_EQ_INT((int)a->start_tick, 0);
    /* the last tick, in order: fixed (B, A by GUID), update (ProbeFirst at
     * order -1, then Probe B, A), late (B, A) */
    KLY_EXPECT(b->fixed_stamp < a->fixed_stamp);
    KLY_EXPECT(a->fixed_stamp < bf->update_stamp);
    KLY_EXPECT(bf->update_stamp < b->update_stamp);
    KLY_EXPECT(b->update_stamp < a->update_stamp);
    KLY_EXPECT(a->update_stamp < b->late_stamp);
    KLY_EXPECT(b->late_stamp < a->late_stamp);
    /* starts all came before the first tick's updates */
    KLY_EXPECT(a->start_stamp < bf->update_stamp - 9 * 6);
    /* defaults: speed 2.5 unless the zone says otherwise; self writes stick */
    KLY_EXPECT_NEAR(a->speed, 2.5, 1e-6);
    KLY_EXPECT_NEAR(b->speed, 0.0, 0.0);
    KLY_EXPECT(a->enabled);
    const KlyTransform *ta = kly_get(kly_runtime_ecs(rt), rf_by_guid(rt, PROBE_A_GUID), KlyTransform);
    KLY_EXPECT_NEAR(ta->pos.y, 1.0 + 2.5 * 10 / 60.0, 1e-4);

    /* disabled: on_disable, no more updates; enabled again: on_enable, no second start */
    a->enabled = false;
    kly_runtime_run_ticks(rt, 3);
    a = GET(rt, PROBE_A_GUID, Probe);
    KLY_EXPECT_EQ_INT(a->disables, 1);
    KLY_EXPECT_EQ_INT(a->updates, 10);
    a->enabled = true;
    kly_runtime_run_ticks(rt, 2);
    a = GET(rt, PROBE_A_GUID, Probe);
    KLY_EXPECT_EQ_INT(a->enables, 2);
    KLY_EXPECT_EQ_INT(a->starts, 1);
    KLY_EXPECT_EQ_INT(a->updates, 12);

    /* destroyed: on_disable, then on_destroy (entity deleted, component removed) */
    KlyEcs *ecs = kly_runtime_ecs(rt);
    kly_entity_delete(ecs, rf_by_guid(rt, PROBE_B_GUID));
    ProbeClock *clock = GET(rt, CLOCK_GUID, ProbeClock);
    KLY_EXPECT_EQ_INT(clock->destroyed, 1);
    KLY_EXPECT_EQ_INT(clock->disabled_before_destroy, 1);
    kly_remove(ecs, rf_by_guid(rt, PROBE_A_GUID), Probe);
    clock = GET(rt, CLOCK_GUID, ProbeClock);
    KLY_EXPECT_EQ_INT(clock->destroyed, 2);
    kly_runtime_run_ticks(rt, 2);
    clock = GET(rt, CLOCK_GUID, ProbeClock);
    KLY_EXPECT_EQ_INT(clock->destroyed, 2);
    kly_runtime_destroy(rt);
}

/* Scripts see timeline signals (kly_timeline_signal, kly_signal_fired):
 * each once, from the director that played it. */
KLY_TEST(script_sees_timeline_signals) {
    char root[512];
    script_project(rf_dir("script-signals", root, sizeof root));
    rf_write(root, "assets/pings.ktimeline",
             "ktimeline version=1 name=\"pings\" guid=0x7e58 duration=2.0 fps=30.0 {\n"
             "    track \"Story\" type=\"signal\" {\n        signal 0.25 \"ping\"\n        signal 0.5 \"other\"\n"
             "        signal 1.0 \"ping\"\n    }\n}\n");
    const char *rel = "worlds/Main/zones/x+0000.y+0000.z+0000.kzone";
    size_t n;
    char *text = rf_read_rel(root, rel, &n);
    KLY_REQUIRE(text != NULL);
    KlyStrBuf z = { 0 };
    kly_sb_append_c(&z, text);
    kly_free(text);
    kly_sb_append_c(&z, "entity 5400 {\n    KlyName name=\"pinger\"\n    KlyTransform\n"
                        "    KlyDirector timeline=32344 playing=#true wrap=0\n    SignalProbe\n}\n");
    rf_write(root, rel, kly_sb_cstr(&z));
    kly_sb_free(&z);
    KlyRuntime *rt = script_runtime(root, 2);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 90); /* 1.5 s */
    SignalProbe *p = GET(rt, 5400, SignalProbe);
    KLY_REQUIRE(p != NULL);
    KLY_EXPECT_EQ_INT(p->pings, 2);
    KLY_EXPECT_EQ_INT(p->seen, 3);
    KLY_EXPECT_EQ_INT(p->fired_ticks, 2);
    kly_runtime_destroy(rt);
}

/* kly_random: the same numbers in every run (seeded from the world seed,
 * the entity, the script, the tick and the callback), different ones for
 * another entity, the next draw and the next tick. */
KLY_TEST(script_random_numbers_are_deterministic_per_entity_and_tick) {
    char root[512];
    script_project(rf_dir("script-random", root, sizeof root));
    float first[2][2], later[2];
    uint32_t sixes = 0;
    for (int run = 0; run < 2; run++) {
        KlyRuntime *rt = script_runtime(root, run ? 1 : 2);
        KLY_REQUIRE(rt != NULL);
        kly_runtime_run_ticks(rt, 5);
        Probe *a = GET(rt, PROBE_A_GUID, Probe), *b = GET(rt, PROBE_B_GUID, Probe);
        KLY_REQUIRE(a && b);
        first[run][0] = a->roll;
        first[run][1] = b->roll;
        KLY_EXPECT(a->roll != a->roll_again);
        kly_runtime_run_ticks(rt, 1);
        a = GET(rt, PROBE_A_GUID, Probe);
        later[run] = a->roll;
        for (int i = 0; i < 300; i++) {
            kly_runtime_run_ticks(rt, 1);
            a = GET(rt, PROBE_A_GUID, Probe);
            sixes += a->dice == 6;
        }
        KLY_EXPECT_EQ_INT(a->dice_out_of_range, 0);
        kly_runtime_destroy(rt);
    }
    KLY_EXPECT(first[0][0] == first[1][0]); /* the same in both runs */
    KLY_EXPECT(first[0][1] == first[1][1]);
    KLY_EXPECT(later[0] == later[1]);
    KLY_EXPECT(first[0][0] != first[0][1]); /* per entity */
    KLY_EXPECT(first[0][0] != later[0]);    /* per tick */
    KLY_EXPECT(sixes > 50 && sixes < 150);  /* about one in six over 600 rolls */
}

KLY_TEST(script_spawn_copies_an_entity_with_a_guid_of_its_own) {
    char root[512];
    script_project(rf_dir("script-spawn", root, sizeof root));
    KlyRuntime *rt = script_runtime(root, 1);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 5);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    Probe *a = GET(rt, PROBE_A_GUID, Probe);
    KLY_REQUIRE(a != NULL);
    KLY_EXPECT(a->spawned != 0);
    /* the copy: probe_a's name and zone, at (1, 2, 3), without the probe */
    KlyEntity original = rf_by_guid(rt, PROBE_A_GUID), copy = 0;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyName), KLY_ACCESS_READ, KLY_OPER_AND } } });
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++)
            if (it.entities[i] != original && strcmp(kly_entity_name(ecs, it.entities[i]), "probe_a") == 0) copy = it.entities[i];
    kly_query_free(ecs, q);
    KLY_REQUIRE(copy != 0);
    uint64_t g = kly_entity_guid(ecs, copy);
    KLY_EXPECT(g != 0 && g != PROBE_A_GUID);
    KLY_EXPECT(kly_entity_by_guid(ecs, g) == copy);
    KLY_EXPECT(!kly_has(ecs, copy, Probe));
    const KlyTransform *t = kly_get(ecs, copy, KlyTransform);
    KLY_REQUIRE(t != NULL);
    KLY_EXPECT_NEAR(t->pos.z, 3.0, 0.0);
    KLY_EXPECT(kly_target(ecs, copy, KLY_ID(InZone), 0) == kly_target(ecs, original, KLY_ID(InZone), 0));
    kly_runtime_destroy(rt);
}

/* ---- timers and events ---- */

#define TIMER_A_GUID 5500u
#define TIMER_B_GUID 5600u
#define EVENT_SENDER_GUID 5700u
#define EVENT_TARGET_GUID 5701u

/* The script project plus two TimerProbes (5500 before 5600 by GUID) and
 * two EventProbes (5700 sends to 5701). */
/* The script project's zone text into z, probe_a with a save profile:
 * its copy (spawned at its third update) is then saved too. An entity
 * made at run time without a profile never is (kly/save.h), so a save
 * would lose it and the run after a load would differ. */
static bool zone_with_saved_copy(const char *root, const char *rel, KlyStrBuf *z) {
    size_t n;
    char *text = rf_read_rel(root, rel, &n);
    const char *spawner = "    Probe spawn_at=3\n";
    const char *at = text ? strstr(text, spawner) : NULL;
    if (at)
        kly_sb_appendf(z, "%.*s%s    SaveProfile kind=\"ZoneLocal\"\n%s", (int)(at - text), text, spawner,
                       at + strlen(spawner));
    kly_free(text);
    return at != NULL;
}

static void timer_project(const char *root) {
    script_project(root);
    const char *rel = "worlds/Main/zones/x+0000.y+0000.z+0000.kzone";
    KlyStrBuf z = { 0 };
    KLY_REQUIRE(zone_with_saved_copy(root, rel, &z));
    kly_sb_appendf(&z,
                   "entity %u {\n    KlyName name=\"timer_b\"\n    KlyTransform\n    TimerProbe\n}\n"
                   "entity %u {\n    KlyName name=\"timer_a\"\n    KlyTransform\n    TimerProbe\n}\n"
                   "entity %u {\n    KlyName name=\"sender\"\n    KlyTransform\n    EventProbe partner=%u\n}\n"
                   "entity %u {\n    KlyName name=\"receiver\"\n    KlyTransform\n    EventProbe\n}\n",
                   TIMER_B_GUID, TIMER_A_GUID, EVENT_SENDER_GUID, EVENT_TARGET_GUID, EVENT_TARGET_GUID);
    rf_write(root, rel, kly_sb_cstr(&z));
    kly_sb_free(&z);
}

/* The script's hidden timers field: how many entries it holds. */
static uint32_t timer_entries(KlyRuntime *rt, uint64_t guid) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    const TimerProbe *p = kly_get(ecs, rf_by_guid(rt, guid), TimerProbe);
    return p ? p->script_timers.len : 0;
}

KLY_TEST(script_timers_fire_on_time_in_a_fixed_order) {
    char root[512];
    timer_project(rf_dir("script-timers", root, sizeof root));
    KlyRuntime *rt = script_runtime(root, 2);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 9);
    TimerProbe *a = GET(rt, TIMER_A_GUID, TimerProbe);
    KLY_REQUIRE(a != NULL);
    KLY_EXPECT_EQ_INT(a->once, 0);
    KLY_EXPECT_EQ_INT((int)a->left_at_start, 10);  /* started in tick 0: due in tick 10 */
    KLY_EXPECT_EQ_INT((int)a->left_after_cancel, -1);
    KLY_EXPECT_EQ_INT(a->beats, 1);                /* tick 7 */
    kly_runtime_run_ticks(rt, 51);                 /* ticks 9..59 */
    a = GET(rt, TIMER_A_GUID, TimerProbe);
    TimerProbe *b = GET(rt, TIMER_B_GUID, TimerProbe);
    KLY_REQUIRE(a && b);
    /* once: in tick 10, before that tick's on_update, and seen by kly_timer_fired once */
    KLY_EXPECT_EQ_INT(a->once, 1);
    KLY_EXPECT_EQ_INT((int)a->once_tick, 10);
    KLY_EXPECT(a->once_stamp < a->update_stamp_t10);
    KLY_EXPECT_EQ_INT(a->fired_polls, 1);
    /* beat: 7, 14, 21, then cancelled from its own callback */
    KLY_EXPECT_EQ_INT(a->beats, 3);
    KLY_EXPECT_EQ_INT((int)a->beat_tick, 21);
    /* 0.5 s at 60 Hz: 30 ticks */
    KLY_EXPECT_EQ_INT((int)a->half_tick, 30);
    KLY_EXPECT_EQ_INT(a->cancelled_fired, 0);
    /* same tick: entity by GUID (5500 before 5600), then start order on one entity */
    KLY_EXPECT(a->z_stamp < a->a_stamp);
    KLY_EXPECT(a->a_stamp < b->z_stamp);
    KLY_EXPECT(b->z_stamp < b->a_stamp);
    KLY_EXPECT_EQ_U64(a->history, b->history);
    /* every timer is done or cancelled: the list is empty again */
    KLY_EXPECT_EQ_INT(timer_entries(rt, TIMER_A_GUID), 0);
    kly_runtime_destroy(rt);
}

KLY_TEST(script_timers_wait_while_the_script_is_disabled) {
    char root[512];
    timer_project(rf_dir("script-timers-held", root, sizeof root));
    KlyRuntime *rt = script_runtime(root, 1);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 8); /* ticks 0..7 */
    GET(rt, TIMER_A_GUID, TimerProbe)->enabled = false;
    kly_runtime_run_ticks(rt, 7); /* ticks 8..14: "once" (10) and a beat (14) come due, held */
    TimerProbe *a = GET(rt, TIMER_A_GUID, TimerProbe);
    KLY_EXPECT_EQ_INT(a->once, 0);
    KLY_EXPECT_EQ_INT(a->beats, 1);
    a->enabled = true;
    kly_runtime_run_ticks(rt, 1); /* tick 15: both fire */
    a = GET(rt, TIMER_A_GUID, TimerProbe);
    KLY_EXPECT_EQ_INT(a->once, 1);
    KLY_EXPECT_EQ_INT((int)a->once_tick, 15);
    KLY_EXPECT_EQ_INT(a->beats, 2);
    KLY_EXPECT_EQ_INT((int)a->beat_tick, 15);
    kly_runtime_run_ticks(rt, 6); /* the beat keeps its phase: 21 */
    a = GET(rt, TIMER_A_GUID, TimerProbe);
    KLY_EXPECT_EQ_INT(a->beats, 3);
    KLY_EXPECT_EQ_INT((int)a->beat_tick, 21);
    kly_runtime_destroy(rt);
}

/* A save in the middle of the timers, loaded into a fresh runtime with
 * another worker count: the timers continue exactly (same firings, same
 * state every tick). */
KLY_TEST(script_timers_survive_a_save_and_continue_identically) {
    char root[512];
    timer_project(rf_dir("script-timers-save", root, sizeof root));
    KlyRuntime *a = script_runtime(root, 2);
    KLY_REQUIRE(a != NULL);
    while (kly_runtime_tick_index(a) < 12 || !kly_runtime_settled(a)) kly_runtime_tick(a);
    KLY_EXPECT(timer_entries(a, TIMER_A_GUID) > 0);
    KlyBinWriter save = { 0 };
    kly_runtime_save_mem(a, &save);
    enum { MORE = 40 };
    static KlyStateDigest expect[MORE];
    memset(expect, 0, sizeof expect);
    for (int i = 0; i < MORE; i++) {
        kly_runtime_tick(a);
        kly_runtime_digest(a, KLY_DIGEST_ENTITIES | KLY_DIGEST_RUNTIME, &expect[i]);
    }
    uint64_t history = GET(a, TIMER_A_GUID, TimerProbe)->history;
    kly_runtime_destroy(a);

    KlyStateDigest got = { 0 };
    KlyRuntime *b = script_runtime(root, 4);
    KLY_REQUIRE_OR_GOTO(b != NULL, done);
    KLY_REQUIRE_OR_GOTO(kly_runtime_load_mem(b, save.bytes.data, save.bytes.len, NULL), done);
    KLY_EXPECT(timer_entries(b, TIMER_A_GUID) > 0);
    int mismatches = 0;
    for (int i = 0; i < MORE; i++) {
        kly_runtime_tick(b);
        kly_runtime_digest(b, KLY_DIGEST_ENTITIES | KLY_DIGEST_RUNTIME, &got);
        if (got.hash != expect[i].hash && mismatches++ == 0) {
            KlyDigestCell x, y;
            if (kly_digest_first_diff(&expect[i], &got, &x, &y))
                fprintf(stderr, "    tick %llu: %s of %016llx differs\n", (unsigned long long)got.tick, x.name,
                        (unsigned long long)x.guid);
        }
    }
    KLY_EXPECT_EQ_INT(mismatches, 0);
    TimerProbe *t = GET(b, TIMER_A_GUID, TimerProbe);
    KLY_REQUIRE_OR_GOTO(t != NULL, done);
    KLY_EXPECT_EQ_U64(t->history, history);
    KLY_EXPECT_EQ_INT(t->beats, 3);
    KLY_EXPECT_EQ_INT((int)t->half_tick, 30);
done:
    for (int i = 0; i < MORE; i++) kly_digest_free(&expect[i]);
    kly_digest_free(&got);
    kly_bin_free(&save);
    if (b) kly_runtime_destroy(b);
}

/* Recorded with one worker, replayed with four and verified tick by tick. */
KLY_TEST(script_timers_and_events_replay_exactly) {
    char root[512], path[600];
    timer_project(rf_dir("script-timers-replay", root, sizeof root));
    snprintf(path, sizeof path, "%s/session.krec", root);
    KlyRuntime *rt = script_runtime(root, 1);
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_record_start(rt, path, KLY_DIGEST_ALL));
    kly_runtime_run_ticks(rt, 45);
    KLY_EXPECT(kly_runtime_record_stop(rt));
    kly_runtime_destroy(rt);
    KlyReplayResult res = { 0 };
    rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 4, .settings_path = "",
                                               .static_modules = &scripts_module, .static_module_count = 1 });
    KLY_REQUIRE(rt != NULL);
    kly_runtime_new_game(rt);
    KLY_REQUIRE(kly_runtime_replay_start(rt, path, true));
    while (!kly_runtime_replay_finished(rt)) kly_runtime_tick(rt);
    kly_runtime_replay_result(rt, &res);
    KLY_EXPECT(!res.diverged);
    KLY_EXPECT_EQ_U64(res.ticks, 45);
    TimerProbe *a = GET(rt, TIMER_A_GUID, TimerProbe);
    EventProbe *r = GET(rt, EVENT_TARGET_GUID, EventProbe);
    KLY_REQUIRE(a && r);
    KLY_EXPECT_EQ_INT((int)a->half_tick, 30);
    KLY_EXPECT_EQ_INT(r->pings, 1);
    kly_runtime_destroy(rt);
}

KLY_TEST(script_events_arrive_in_their_tick) {
    char root[512];
    timer_project(rf_dir("script-events", root, sizeof root));
    KlyRuntime *rt = script_runtime(root, 2);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 12);
    EventProbe *snd = GET(rt, EVENT_SENDER_GUID, EventProbe), *rcv = GET(rt, EVENT_TARGET_GUID, EventProbe);
    KLY_REQUIRE(snd && rcv);
    KLY_EXPECT(snd->sent_ok);
    /* ping: once, in tick 5, after every on_update (the receiver's comes after the sender's) */
    KLY_EXPECT_EQ_INT(rcv->pings, 1);
    KLY_EXPECT_EQ_INT((int)rcv->ping_tick, 5);
    KLY_EXPECT_NEAR(rcv->ping_value, 2.5, 0.0);
    KLY_EXPECT(rcv->ping_text_ok);
    KLY_EXPECT_EQ_U64(rcv->ping_sender, EVENT_SENDER_GUID);
    KLY_EXPECT(rcv->ping_stamp > rcv->update_stamp_t5);
    KLY_EXPECT_EQ_INT(snd->pings, 0);
    /* the reply from on_event: the same tick */
    KLY_EXPECT_EQ_INT(snd->pongs, 1);
    KLY_EXPECT_EQ_INT((int)snd->pong_tick, 5);
    /* a broadcast: every EventProbe, the sender too */
    KLY_EXPECT_EQ_INT(snd->alarms, 1);
    KLY_EXPECT_EQ_INT(rcv->alarms, 1);
    KLY_EXPECT_EQ_INT((int)rcv->alarm_tick, 6);
    /* sent in on_late_update: after the contacts, still tick 8 */
    KLY_EXPECT_EQ_INT(rcv->lates, 1);
    KLY_EXPECT_EQ_INT((int)rcv->late_tick, 8);
    kly_runtime_destroy(rt);
}

/* ---- prefabs spawned by scripts ---- */

#define PREFAB_SPAWNER_GUID 5800u

#define GLOW_GUID 777001u

/* The script project with prefabs/pod.kprefab (a root and a child that
 * point at each other, and under the root a reference to prefabs/glow
 * .kprefab, a nested prefab, with its place and the pod's override of
 * glow's root value) and an entity that spawns it. */
static void prefab_project(const char *root) {
    script_project(root);
    rf_write(root, "assets/prefabs/glow.kprefab",
             "kprefab version=1 name=\"glow\"\n"
             "entity 1 {\n    KlyName name=\"glow\"\n    KlyTransform\n    PrefabPart value=50 buddy=2\n    SaveProfile kind=\"ZoneLocal\"\n}\n"
             "entity 2 {\n    KlyName name=\"glow_child\"\n    KlyTransform\n    PrefabPart value=60 buddy=1\n    SaveProfile kind=\"ZoneLocal\"\n"
             "    pair \"ChildOf\" 1\n}\n"
             "entity 3 {\n    KlyName name=\"glow_extra\"\n    KlyTransform\n    PrefabPart value=70 buddy=2\n    SaveProfile kind=\"ZoneLocal\"\n"
             "    pair \"ChildOf\" 1\n}\n");
    rf_write(root, "assets/prefabs/glow.kprefab.kmeta", "asset version=1 guid=777001 type=\"prefab\"\n");
    rf_write(root, "assets/prefabs/pod.kprefab",
             "kprefab version=1 name=\"pod\"\n"
             "entity 1 {\n    KlyName name=\"pod\"\n    KlyTransform\n    PrefabPart value=7 buddy=2\n"
             "    SaveProfile kind=\"ZoneLocal\"\n}\n"
             "entity 2 {\n    KlyName name=\"pod_light\"\n"
             "    KlyTransform { pos 0.0 2.0 0.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
             "    PrefabPart value=3 buddy=1\n    SaveProfile kind=\"ZoneLocal\"\n    pair \"ChildOf\" 1\n}\n"
             "nested prefab=777001 parent=1 {\n"
             "    KlyTransform { pos 0.0 3.0 0.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
             "    node 0 overrides=\"PrefabPart.value\\n\" {\n        PrefabPart value=51 buddy=2\n    }\n}\n");
    const char *rel = "worlds/Main/zones/x+0000.y+0000.z+0000.kzone";
    KlyStrBuf z = { 0 };
    KLY_REQUIRE(zone_with_saved_copy(root, rel, &z));
    kly_sb_appendf(&z, "entity %u {\n    KlyName name=\"spawner\"\n    KlyTransform\n    PrefabSpawner\n    SaveProfile kind=\"ZoneLocal\"\n}\n",
                   PREFAB_SPAWNER_GUID);
    /* a shelf whose children's sibling order isn't their GUID order (two named "item") */
    kly_sb_append_c(&z, "entity 5900 {\n    KlyName name=\"shelf\"\n    KlyTransform\n    SaveProfile kind=\"ZoneLocal\"\n}\n"
                        "entity 5901 {\n    KlyName name=\"item\"\n    KlyTransform\n    PrefabPart value=1\n    KlySibling order=2\n"
                        "    SaveProfile kind=\"ZoneLocal\"\n    pair \"ChildOf\" 5900\n}\n"
                        "entity 5902 {\n    KlyName name=\"item\"\n    KlyTransform\n    KlySibling order=1\n"
                        "    SaveProfile kind=\"ZoneLocal\"\n    pair \"ChildOf\" 5900\n}\n"
                        "entity 5903 {\n    KlyName name=\"tool\"\n    KlyTransform\n    PrefabPart value=2\n    KlySibling order=0\n"
                        "    SaveProfile kind=\"ZoneLocal\"\n    pair \"ChildOf\" 5900\n}\n");
    rf_write(root, rel, kly_sb_cstr(&z));
    kly_sb_free(&z);
}

static KlyRuntime *prefab_runtime(const char *root, uint32_t workers) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = "",
                                                           .assets = true, .cook_assets = true,
                                                           .static_modules = &scripts_module, .static_module_count = 1 });
    if (rt) kly_runtime_new_game(rt);
    return rt;
}

/* One instance: its root and child as the file has them, linked. */
static void expect_pod(KlyRuntime *rt, uint64_t root_guid, KlyVec3 pos) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity r = rf_by_guid(rt, root_guid);
    KLY_REQUIRE(r != 0);
    KLY_EXPECT_STR(kly_entity_name(ecs, r), "pod");
    const KlyTransform *rt_tr = kly_get(ecs, r, KlyTransform);
    KLY_REQUIRE(rt_tr != NULL);
    KLY_EXPECT_NEAR(rt_tr->pos.x, pos.x, 0.0);
    KLY_EXPECT_NEAR(rt_tr->pos.z, pos.z, 0.0);
    const PrefabPart *rp = kly_get(ecs, r, PrefabPart);
    KLY_REQUIRE(rp != NULL);
    KLY_EXPECT_EQ_INT(rp->starts, 1);
    KLY_EXPECT_EQ_INT(rp->value - (int32_t)rp->ticks, 7); /* from the file, whatever other instances did */
    KlyEntity c = rp->buddy;
    KLY_REQUIRE(c != 0 && kly_entity_alive(ecs, c));
    KLY_EXPECT_STR(kly_entity_name(ecs, c), "pod_light");
    KLY_EXPECT_EQ_U64(kly_target(ecs, c, KLY_ID(ChildOf), 0), r);
    KLY_EXPECT_EQ_U64(kly_target(ecs, c, KLY_ID(InZone), 0), kly_target(ecs, r, KLY_ID(InZone), 0));
    KLY_EXPECT(kly_target(ecs, r, KLY_ID(InZone), 0) != 0);
    const PrefabPart *cp = kly_get(ecs, c, PrefabPart);
    KLY_REQUIRE(cp != NULL);
    KLY_EXPECT_EQ_INT(cp->value - (int32_t)cp->ticks, 3);
    KLY_EXPECT_EQ_U64(cp->buddy, r);
    KLY_EXPECT_NEAR(kly_get(ecs, c, KlyTransform)->pos.y, 2.0, 0.0);
    KLY_EXPECT(kly_entity_guid(ecs, c) != root_guid);
    /* the nested glow: glow's own entities from glow's file (the pod holds
     * only the reference), with the pod's override of the root's value, at
     * the reference's place, linked to glow; the pod's linked to the pod */
    KlyEntity m[8];
    uint32_t n = kly_prefab_members(ecs, r, m, 8);
    KLY_EXPECT_EQ_INT((int)n, 5);
    KlyEntity glow = 0, glow_child = 0, glow_extra = 0;
    for (uint32_t i = 0; i < n && i < 8; i++) {
        const char *nm = kly_entity_name(ecs, m[i]);
        if (nm && strcmp(nm, "glow") == 0) glow = m[i];
        if (nm && strcmp(nm, "glow_child") == 0) glow_child = m[i];
        if (nm && strcmp(nm, "glow_extra") == 0) glow_extra = m[i];
    }
    KLY_REQUIRE(glow && glow_child && glow_extra);
    const PrefabPart *gp = kly_get(ecs, glow, PrefabPart), *gc = kly_get(ecs, glow_child, PrefabPart),
                     *ge = kly_get(ecs, glow_extra, PrefabPart);
    KLY_REQUIRE(gp && gc && ge);
    KLY_EXPECT_EQ_INT(gp->value - (int32_t)gp->ticks, 51);
    KLY_EXPECT_EQ_INT(gc->value - (int32_t)gc->ticks, 60);
    KLY_EXPECT_EQ_INT(ge->value - (int32_t)ge->ticks, 70);
    KLY_EXPECT_EQ_U64(gp->buddy, glow_child);
    KLY_EXPECT_EQ_U64(gc->buddy, glow);
    KLY_EXPECT_EQ_U64(ge->buddy, glow_child);
    KLY_EXPECT_EQ_U64(kly_target(ecs, glow, KLY_ID(ChildOf), 0), r);
    KLY_EXPECT_EQ_U64(kly_target(ecs, glow_extra, KLY_ID(ChildOf), 0), glow);
    KLY_EXPECT_NEAR(kly_get(ecs, glow, KlyTransform)->pos.y, 3.0, 0.0);
    const KlyPrefabLink *rl = kly_get(ecs, r, KlyPrefabLink), *gl = kly_get(ecs, glow, KlyPrefabLink),
                        *el = kly_get(ecs, glow_extra, KlyPrefabLink);
    KLY_REQUIRE(rl && gl && el);
    KLY_EXPECT(rl->prefab != GLOW_GUID && rl->node == 0);
    KLY_EXPECT_EQ_U64(gl->prefab, GLOW_GUID);
    KLY_EXPECT_EQ_INT((int)gl->node, 0);
    KLY_EXPECT_EQ_INT((int)gl->nest, 1);
    KLY_EXPECT(gl->held && strcmp(gl->held, "PrefabPart.value\n") == 0);
    KLY_EXPECT_EQ_U64(el->prefab, GLOW_GUID);
}

KLY_TEST(script_prefabs_spawn_from_the_file) {
    char root[512];
    prefab_project(rf_dir("script-prefabs", root, sizeof root));
    KlyRuntime *rt = prefab_runtime(root, 2);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 10);
    PrefabSpawner *sp = GET(rt, PREFAB_SPAWNER_GUID, PrefabSpawner);
    KLY_REQUIRE_OR_GOTO(sp != NULL, done);
    KLY_EXPECT(sp->missing_is_zero);
    KLY_EXPECT(sp->prefab != 0);
    /* the GUIDs read in the spawning tick (provisional handles) */
    KLY_REQUIRE_OR_GOTO(sp->first != 0 && sp->second != 0, done);
    KLY_EXPECT(sp->first != sp->second);
    uint64_t first = sp->first, second = sp->second;
    expect_pod(rt, first, kly_v3(4, 1, 4));
    expect_pod(rt, second, kly_v3(8, 1, 4));
    /* the first instance ran a tick longer, the second started from the file */
    KlyEcs *ecs = kly_runtime_ecs(rt);
    const PrefabPart *a = kly_get(ecs, rf_by_guid(rt, first), PrefabPart), *b = kly_get(ecs, rf_by_guid(rt, second), PrefabPart);
    KLY_REQUIRE_OR_GOTO(a && b, done);
    KLY_EXPECT_EQ_INT((int)(a->ticks - b->ticks), 1);
done:
    kly_runtime_destroy(rt);
}

/* The hierarchy lookups, from a script, on a spawned pod (its own two
 * entities and the nested glow's three): children in GUID order,
 * by name and by path, components searched depth first downwards and
 * upwards, parents and prefab roots. */
KLY_TEST(script_hierarchy_lookups) {
    char root[512];
    prefab_project(rf_dir("script-hierarchy", root, sizeof root));
    KlyRuntime *rt = prefab_runtime(root, 2);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 10);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    PrefabSpawner *sp = GET(rt, PREFAB_SPAWNER_GUID, PrefabSpawner);
    KLY_REQUIRE_OR_GOTO(sp != NULL && sp->first != 0, done);
    KlyEntity pod = rf_by_guid(rt, sp->first);
    KLY_REQUIRE_OR_GOTO(pod != 0, done);
    KlyEntity m[8] = { 0 };
    KLY_REQUIRE_OR_GOTO(kly_prefab_members(ecs, pod, m, 8) == 5, done);
    /* the members, depth first, children in GUID order: the order the script's search gives */
    uint64_t light = 0, glow = 0, extra = 0, order = 0;
    for (uint32_t i = 0; i < 5; i++) {
        const char *nm = kly_entity_name(ecs, m[i]);
        uint64_t g = kly_entity_guid(ecs, m[i]);
        order = kly_hash_combine(order, g);
        if (nm && strcmp(nm, "pod_light") == 0) light = g;
        if (nm && strcmp(nm, "glow") == 0) glow = g;
        if (nm && strcmp(nm, "glow_extra") == 0) extra = g;
    }
    KLY_REQUIRE_OR_GOTO(light && glow && extra, done);
    KLY_EXPECT_EQ_U64(sp->child, light);
    KLY_EXPECT_EQ_U64(sp->path, extra);
    KLY_EXPECT_EQ_U64(sp->bad_path, 0);
    KLY_EXPECT_EQ_INT((int)sp->children, 2);
    KLY_EXPECT_EQ_U64(sp->in_children, sp->first); /* self first */
    KLY_EXPECT_EQ_U64(sp->in_children_glow, glow);
    KLY_EXPECT_EQ_INT((int)sp->all_n, 5);
    KLY_EXPECT_EQ_U64(sp->all_hash, order);
    KLY_EXPECT_EQ_U64(sp->in_parent, glow);
    KLY_EXPECT_EQ_U64(sp->parent_of_glow, sp->first);
    KLY_EXPECT_EQ_U64(sp->root_of_light, sp->first);
    KLY_EXPECT_EQ_U64(sp->root_of_extra, glow); /* the nested glow is its own instance */
    /* sibling order, not GUID order: the first child, the first "item", the first part */
    KLY_EXPECT_EQ_U64(sp->shelf_first, 5903);
    KLY_EXPECT_EQ_U64(sp->shelf_item, 5902);
    KLY_EXPECT_EQ_U64(sp->shelf_part, 5903);
    /* copies spawned under the shelf at run time: after the others, in spawn order */
    KLY_EXPECT(sp->late_a != 0 && sp->late_b != 0);
    KLY_EXPECT(sp->late_last);
done:
    kly_runtime_destroy(rt);
}

/* The same spawns with 1 and 3 workers make the same GUIDs (and run-time
 * children the same sibling order); a recording
 * replays exactly; a save after them loads with the instances linked. */
KLY_TEST(script_prefabs_replay_and_save) {
    char root[512], path[600];
    prefab_project(rf_dir("script-prefabs-replay", root, sizeof root));
    snprintf(path, sizeof path, "%s/session.krec", root);
    enum { MORE = 20 };
    static KlyStateDigest expect[MORE];
    memset(expect, 0, sizeof expect);
    KlyBinWriter save = { 0 };
    KlyStateDigest got = { 0 };
    KlyRuntime *rt = prefab_runtime(root, 1);
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE_OR_GOTO(kly_runtime_record_start(rt, path, KLY_DIGEST_ALL), done);
    kly_runtime_run_ticks(rt, 12);
    KLY_EXPECT(kly_runtime_record_stop(rt));
    const PrefabSpawner *sp = GET(rt, PREFAB_SPAWNER_GUID, PrefabSpawner);
    KLY_REQUIRE_OR_GOTO(sp != NULL, done);
    uint64_t first = sp->first, second = sp->second, late_a = sp->late_a, late_b = sp->late_b;
    KLY_REQUIRE_OR_GOTO(first != 0 && second != 0, done);
    KLY_EXPECT(sp->late_last); /* run-time children ordered at the flush */
    kly_runtime_save_mem(rt, &save);
    for (int i = 0; i < MORE; i++) {
        kly_runtime_tick(rt);
        kly_runtime_digest(rt, KLY_DIGEST_ENTITIES | KLY_DIGEST_RUNTIME, &expect[i]);
    }
    kly_runtime_destroy(rt);

    rt = prefab_runtime(root, 3);
    KLY_REQUIRE_OR_GOTO(rt != NULL, done);
    KLY_REQUIRE_OR_GOTO(kly_runtime_replay_start(rt, path, true), done);
    while (!kly_runtime_replay_finished(rt)) kly_runtime_tick(rt);
    KlyReplayResult res = { 0 };
    kly_runtime_replay_result(rt, &res);
    KLY_EXPECT(!res.diverged);
    KLY_EXPECT_EQ_U64(res.ticks, 12);
    sp = GET(rt, PREFAB_SPAWNER_GUID, PrefabSpawner);
    KLY_REQUIRE_OR_GOTO(sp != NULL, done);
    KLY_EXPECT_EQ_U64(sp->first, first);
    KLY_EXPECT_EQ_U64(sp->second, second);
    KLY_EXPECT_EQ_U64(sp->late_a, late_a); /* 3 workers: the same copies, in the same order */
    KLY_EXPECT_EQ_U64(sp->late_b, late_b);
    KLY_EXPECT(sp->late_last);
    kly_runtime_destroy(rt);

    rt = prefab_runtime(root, 4);
    KLY_REQUIRE_OR_GOTO(rt != NULL, done);
    KLY_REQUIRE_OR_GOTO(kly_runtime_load_mem(rt, save.bytes.data, save.bytes.len, NULL), done);
    expect_pod(rt, first, kly_v3(4, 1, 4));
    expect_pod(rt, second, kly_v3(8, 1, 4));
    int mismatches = 0;
    for (int i = 0; i < MORE; i++) {
        kly_runtime_tick(rt);
        kly_runtime_digest(rt, KLY_DIGEST_ENTITIES | KLY_DIGEST_RUNTIME, &got);
        if (got.hash != expect[i].hash && mismatches++ == 0) {
            KlyDigestCell x, y;
            if (kly_digest_first_diff(&expect[i], &got, &x, &y))
                fprintf(stderr, "    tick %llu: %s of %016llx differs\n", (unsigned long long)got.tick, x.name,
                        (unsigned long long)x.guid);
        }
    }
    KLY_EXPECT_EQ_INT(mismatches, 0);
done:
    for (int i = 0; i < MORE; i++) kly_digest_free(&expect[i]);
    kly_digest_free(&got);
    kly_bin_free(&save);
    if (rt) kly_runtime_destroy(rt);
}

/* ---- contacts and the player ---- */

KLY_TEST(script_trigger_and_collision_callbacks) {
    char root[512];
    script_project(rf_dir("script-contacts", root, sizeof root));
    KlyRuntime *rt = script_runtime(root, 2);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 120);
    Touch *sensor = GET(rt, SENSOR_GUID, Touch), *dropper = GET(rt, DROPPER_GUID, Touch);
    KLY_REQUIRE(sensor && dropper);
    /* the box fell through the sensor slab: one enter, a few stays, one exit */
    KLY_EXPECT_EQ_INT(sensor->trigger_enter, 1);
    KLY_EXPECT_EQ_INT(sensor->trigger_exit, 1);
    KLY_EXPECT(sensor->trigger_stay >= 1);
    KLY_EXPECT_EQ_INT((int)sensor->last_other, DROPPER_GUID);
    KLY_EXPECT_EQ_INT(sensor->collision_enter, 0);
    KLY_EXPECT_EQ_INT(dropper->trigger_enter, 1);
    /* and landed on the floor: a collision whose normal points down, at the floor */
    KLY_EXPECT(dropper->collision_enter >= 1);
    KLY_EXPECT_EQ_INT((int)dropper->last_other, (int)rf_floor_guid(0));
    KLY_EXPECT(dropper->normal_y < -0.5f);
    kly_runtime_destroy(rt);
}

KLY_TEST(script_player_option_and_the_player_in_a_sensor) {
    char root[512];
    script_project(rf_dir("script-player", root, sizeof root));
    KlyRuntime *rt = script_runtime(root, 2);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 10);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity player = kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID);
    KLY_REQUIRE(player != 0);
    const PlayerTag *pt = kly_get(ecs, player, PlayerTag);
    KLY_REQUIRE(pt != NULL); /* added by the runtime */
    KLY_EXPECT(pt->updates >= 8);
    KLY_EXPECT_EQ_INT(pt->triggers, 1); /* it starts inside the sensor */
    const Touch *ps = kly_get(ecs, rf_by_guid(rt, PLAYER_SENSOR_GUID), Touch);
    KLY_REQUIRE(ps != NULL);
    KLY_EXPECT_EQ_INT(ps->trigger_enter, 1);
    KLY_EXPECT(ps->last_other == KLY_RUNTIME_PLAYER_GUID);
    /* walk out of it: one exit */
    for (int i = 0; i < 90; i++) {
        rf_key(rt, KLY_KEY_D, true);
        kly_runtime_tick(rt);
    }
    pt = kly_get(ecs, player, PlayerTag);
    KLY_EXPECT_EQ_INT(pt->trigger_exits, 1);
    kly_runtime_destroy(rt);
}

/* ---- determinism ---- */

/* One runtime per process (physics): each run's per-tick hashes, kept. */
#define DET_TICKS 150
static void det_run(const char *root, uint32_t workers, uint64_t *hashes, KlyStateDigest *last, uint32_t *updates) {
    KlyRuntime *rt = script_runtime(root, workers);
    KLY_REQUIRE(rt != NULL);
    for (int t = 0; t < DET_TICKS; t++) {
        rf_key(rt, KLY_KEY_D, t >= 30 && t < 100);
        kly_runtime_tick(rt);
        kly_runtime_digest(rt, KLY_DIGEST_ENTITIES | KLY_DIGEST_PHYSICS | KLY_DIGEST_RUNTIME, last);
        hashes[t] = last->hash;
    }
    *updates = GET(rt, PROBE_A_GUID, Probe)->updates;
    kly_runtime_destroy(rt);
}

KLY_TEST(script_runs_are_identical_across_worker_counts) {
    char root[512];
    script_project(rf_dir("script-det", root, sizeof root));
    static uint64_t h1[DET_TICKS], h4[DET_TICKS];
    KlyStateDigest d1 = { 0 }, d4 = { 0 };
    uint32_t u1 = 0, u4 = 0;
    det_run(root, 1, h1, &d1, &u1);
    det_run(root, 4, h4, &d4, &u4);
    int first = -1;
    for (int t = 0; t < DET_TICKS && first < 0; t++)
        if (h1[t] != h4[t]) first = t;
    if (first >= 0) {
        fprintf(stderr, "    diverged at tick %d\n", first);
        KlyDigestCell x, y;
        if (kly_digest_first_diff(&d1, &d4, &x, &y))
            fprintf(stderr, "    at the end: %016llx %s differs\n", (unsigned long long)x.guid, x.name);
    }
    KLY_EXPECT_EQ_INT(first, -1);
    KLY_EXPECT_EQ_INT(u1, DET_TICKS); /* scripts did run */
    KLY_EXPECT_EQ_INT(u4, DET_TICKS);
    kly_digest_free(&d1);
    kly_digest_free(&d4);
}

/* ---- the scripts/ folder, built with zig cc ---- */

static const char *engine_headers(void) {
    static char inc[700];
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr root = kly_path_dirname(tests);
    snprintf(inc, sizeof inc, "%.*s%sinclude", (int)root.len, root.ptr, root.len ? "/" : "");
    return inc;
}

static bool zig_runs(void) {
    static int state;
    if (!state) {
        char zig[1024];
        kly_module_find_zig(zig, sizeof zig);
        const char *argv[] = { zig, "version", NULL };
        KlyStrBuf out = { 0 };
        int code = -1;
        state = kly_module_run_process(argv, &out, &code) && code == 0 ? 1 : 2;
        kly_sb_free(&out);
    }
    return state == 1;
}

static void copy_fixture(const char *root, const char *name) {
    char src[700], rel[128];
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    snprintf(src, sizeof src, "%.*s%sfixtures/scripts/%s", (int)tests.len, tests.ptr, tests.len ? "/" : "", name);
    size_t n;
    char *text = kly_fs_read(src, &n);
    KLY_REQUIRE(text != NULL);
    snprintf(rel, sizeof rel, "scripts/%s", name);
    rf_write_n(root, rel, text, n);
    kly_free(text);
}

static void edit(const char *root, const char *rel, const char *find, const char *replace) {
    size_t n;
    char *text = rf_read_rel(root, rel, &n);
    KLY_REQUIRE(text != NULL);
    char *at = strstr(text, find);
    KLY_REQUIRE(at != NULL);
    KlyStrBuf out = { 0 };
    kly_sb_append(&out, (KlyStr){ text, (size_t)(at - text) });
    kly_sb_append_c(&out, replace);
    kly_sb_append_c(&out, at + strlen(find));
    rf_write_n(root, rel, out.data, out.len);
    kly_sb_free(&out);
    kly_free(text);
}

/* A field of a component, through reflection (the scripts' types live in
 * the module, not in this test). */
static bool field_u32(KlyEcs *ecs, KlyEntity e, const char *comp, const char *field, uint32_t *out) {
    KlyId id = kly_component_lookup(ecs, comp);
    const KlyTypeDesc *t = id ? kly_component_type(ecs, id) : NULL;
    const uint8_t *v = t ? kly_get_id(ecs, e, id) : NULL;
    if (!v) return false;
    for (uint32_t i = 0; i < t->field_count; i++)
        if (strcmp(t->fields[i].name, field) == 0) {
            memcpy(out, v + t->fields[i].offset, sizeof *out);
            return true;
        }
    return false;
}

KLY_TEST_SLOW(scripts_folder_builds_and_hot_reloads_keeping_state) {
    if (!zig_runs()) {
        fprintf(stderr, "    skip: zig doesn't run here (set ZIG)\n");
        return;
    }
    char root[512];
    script_project(rf_dir("script-folder", root, sizeof root));
    static const char *files[] = { "probe.h", "Probe.c", "ProbeClock.c", "ProbeFirst.c", "Touch.c", "PlayerTag.c" };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(files); i++) copy_fixture(root, files[i]);
    KLY_EXPECT(kly_module_project_has_scripts(root));
    KlyPathList names = { 0 };
    KLY_EXPECT_EQ_INT(kly_module_project_script_names(root, &names), 5);
    kly_fs_list_free(&names);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .build_modules = true, .hot_reload = true,
                                                           .engine_include = engine_headers() });
    KLY_REQUIRE(rt != NULL);
    uint32_t id = kly_runtime_module(rt, KLY_SCRIPTS_MODULE);
    KLY_REQUIRE(id != 0); /* not listed in project.kproj: found in scripts/ */
    kly_runtime_new_game(rt);
    kly_runtime_run_ticks(rt, 20);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity a = kly_entity_by_guid(ecs, PROBE_A_GUID);
    uint32_t v = 0;
    KLY_EXPECT(field_u32(ecs, a, "Probe", "updates", &v) && v == 20);
    KLY_EXPECT(field_u32(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_GUID), "PlayerTag", "updates", &v) && v >= 18);

    /* a new field: rebuilt and reloaded at a frame boundary, every value kept, nothing started again */
    kly_thread_sleep_ms(20);
    edit(root, "scripts/Probe.c", "    F(float, speed, KLY_NONE)", "    F(float, speed, KLY_NONE)                     \\\n    F(uint32_t, extra, KLY_NONE)");
    bool reloaded = false;
    for (int i = 0; i < 3000 && !reloaded; i++) {
        reloaded = kly_runtime_poll_modules(rt) > 0;
        if (!reloaded) kly_thread_sleep_ms(10);
    }
    KLY_REQUIRE(reloaded);
    kly_runtime_run_ticks(rt, 5);
    a = kly_entity_by_guid(ecs, PROBE_A_GUID);
    KLY_EXPECT(field_u32(ecs, a, "Probe", "updates", &v) && v == 25);
    KLY_EXPECT(field_u32(ecs, a, "Probe", "starts", &v) && v == 1);
    KLY_EXPECT(field_u32(ecs, a, "Probe", "awakes", &v) && v == 1);
    KLY_EXPECT(field_u32(ecs, a, "Probe", "extra", &v) && v == 0);
    KLY_EXPECT(field_u32(ecs, kly_entity_by_guid(ecs, CLOCK_GUID), "ProbeClock", "destroyed", &v) && v == 0);

    /* a new script file joins the module */
    rf_write(root, "scripts/Later.c",
             "#include \"kly/script.h\"\n#define LATER_FIELDS(F) F(uint32_t, n, KLY_NONE)\n"
             "KLY_SCRIPT(Later, LATER_FIELDS, on_update)\n"
             "static void Later_on_update(KlyScript *s, Later *self, float dt) { (void)s, (void)dt, self->n++; }\n");
    reloaded = false;
    for (int i = 0; i < 3000 && !reloaded; i++) {
        reloaded = kly_runtime_poll_modules(rt) > 0;
        if (!reloaded) kly_thread_sleep_ms(10);
    }
    KLY_REQUIRE(reloaded);
    KLY_EXPECT(kly_component_lookup(ecs, "Later") != 0);
    kly_runtime_destroy(rt);
}
