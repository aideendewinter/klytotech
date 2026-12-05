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
#include "kly/script.h"
#include "kly/thread.h"

#include "fixtures/scripts/PlayerTag.c"
#include "fixtures/scripts/Probe.c"
#include "fixtures/scripts/ProbeClock.c"
#include "fixtures/scripts/ProbeFirst.c"
#include "fixtures/scripts/SignalProbe.c"
#include "fixtures/scripts/Touch.c"

static const KlyScriptDef *const test_scripts[] = { &PlayerTag__kly_script, &Probe__kly_script, &ProbeClock__kly_script,
                                                    &ProbeFirst__kly_script, &SignalProbe__kly_script, &Touch__kly_script };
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
