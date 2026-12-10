/* In-game key rebinding (kly/script.h kly_input_listen, kly_input_rebind,
 * kly_input_reset): a listen takes the next key and the game sees the new
 * binding; the player's bindings are saved to input.user beside
 * settings.user and read at the next start; reset goes back to the
 * project's; a recording of a session that rebinds replays exactly, from
 * the bindings it started with, without touching the player's files. */
#define KLY_MODULE_STATIC
#include "runtime_fixtures.h"

#include "kly/fs.h"
#include "kly/module.h"
#include "kly/save_slots.h"
#include "kly/script.h"

#include "fixtures/scripts/Rebinder.c"

static const KlyScriptDef *const test_scripts[] = { &Rebinder__kly_script };
static void scripts_load(KlyModuleCtx *ctx) { kly_scripts_load(ctx, test_scripts, KLY_ARRAY_COUNT(test_scripts)); }
static void scripts_unload(KlyModuleCtx *ctx) { kly_scripts_unload(ctx); }
static const KlyStaticModule scripts_module = { KLY_SCRIPTS_MODULE, scripts_load, scripts_unload };

#define REBINDER_GUID 6100u
#define LISTEN_AT 5
#define REBIND_AT 20

static void rebind_project(const char *root) {
    rf_line_project(root);
    const char *rel = "worlds/Main/zones/x+0000.y+0000.z+0000.kzone";
    size_t n;
    char *text = rf_read_rel(root, rel, &n);
    KLY_REQUIRE(text != NULL);
    KlyStrBuf z = { 0 };
    kly_sb_append_c(&z, text);
    kly_free(text);
    kly_sb_appendf(&z, "entity %u {\n    KlyName name=\"options\"\n    KlyTransform\n    Rebinder listen_at=%d rebind_at=%d\n}\n",
                   REBINDER_GUID, LISTEN_AT, REBIND_AT);
    rf_write(root, rel, kly_sb_cstr(&z));
    kly_sb_free(&z);
}

/* settings: the player's settings.user path ("" for none). */
static KlyRuntime *rebind_runtime(const char *root, const char *settings, uint32_t workers) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = settings,
                                                           .static_modules = &scripts_module, .static_module_count = 1 });
    if (rt) kly_runtime_new_game(rt);
    return rt;
}

static KlyRuntime *slot_runtime(const char *root, const char *settings, const char *save_dir, uint32_t workers) {
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = workers, .settings_path = settings,
                                                           .save_dir = save_dir, .static_modules = &scripts_module,
                                                           .static_module_count = 1 });
    if (rt) kly_runtime_new_game(rt);
    return rt;
}

static const Rebinder *rebinder(KlyRuntime *rt) { return kly_get(kly_runtime_ecs(rt), rf_by_guid(rt, REBINDER_GUID), Rebinder); }

static void tap(KlyRuntime *rt, KlyKey k) {
    rf_key(rt, k, true);
    kly_runtime_tick(rt);
    rf_key(rt, k, false);
    kly_runtime_tick(rt);
}

/* The session both tests play: listen (tick 5), G pressed, G and Space
 * tapped, move_x bound to K by the script (tick 20). */
static void play_session(KlyRuntime *rt) {
    kly_runtime_run_ticks(rt, LISTEN_AT + 2);
    rf_key(rt, KLY_KEY_G, true); /* taken by the listen: not a jump */
    kly_runtime_tick(rt);
    rf_key(rt, KLY_KEY_G, false);
    kly_runtime_run_ticks(rt, 2);
    tap(rt, KLY_KEY_G);     /* jump now */
    tap(rt, KLY_KEY_SPACE); /* not any more */
    kly_runtime_run_ticks(rt, REBIND_AT + 5 - (uint32_t)rebinder(rt)->ticks);
}

KLY_TEST(input_rebind_listen_save_reload_and_reset) {
    char root[512], dir[600], settings[700], user[700];
    rebind_project(rf_dir("input-rebind", root, sizeof root));
    snprintf(dir, sizeof dir, "%s/player", root);
    KLY_REQUIRE(kly_fs_mkdirs(dir));
    snprintf(settings, sizeof settings, "%s/settings.user", dir);
    snprintf(user, sizeof user, "%s/input.user", dir);
    KlyRuntime *rt = rebind_runtime(root, settings, 2);
    KLY_REQUIRE(rt != NULL);
    KLY_EXPECT_STR(kly_runtime_bindings_path(rt), user);
    kly_runtime_run_ticks(rt, 2);
    const Rebinder *r = rebinder(rt);
    KLY_REQUIRE(r != NULL);
    KLY_EXPECT_EQ_INT(r->jump_code, KLY_KEY_SPACE);
    KLY_EXPECT_EQ_INT(r->jump_bindings, 2);
    KLY_EXPECT(r->label_ok);
    play_session(rt);
    r = rebinder(rt);
    KLY_EXPECT(r->listening_ticks >= 1);
    KLY_EXPECT_EQ_INT(r->rebound, 1);
    KLY_EXPECT_EQ_INT(r->cancelled, 0);
    KLY_EXPECT_EQ_INT(r->jump_source, KLY_BIND_KEY);
    KLY_EXPECT_EQ_INT(r->jump_code, KLY_KEY_G);
    KLY_EXPECT_EQ_INT(r->jump_bindings, 2); /* replaced, not added */
    KLY_EXPECT_EQ_INT(r->jumps, 1);         /* the tap of G, not the listen's G nor Space */
    KLY_EXPECT_EQ_INT(r->move_code, KLY_KEY_K);
    /* saved with the player's settings: only the actions that changed */
    KLY_EXPECT(kly_runtime_save_settings(rt));
    size_t n = 0;
    char *text = kly_fs_read(user, &n);
    KLY_REQUIRE(text != NULL);
    KLY_EXPECT(strstr(text, "\"jump\"") && strstr(text, "key \"G\""));
    KLY_EXPECT(strstr(text, "\"move_x\"") && strstr(text, "key \"K\""));
    KLY_EXPECT(!strstr(text, "\"look_x\""));
    kly_free(text);
    kly_runtime_destroy(rt);

    /* the next start reads them */
    rt = rebind_runtime(root, settings, 2);
    KLY_REQUIRE(rt != NULL);
    kly_runtime_run_ticks(rt, 2);
    KLY_EXPECT_EQ_INT(rebinder(rt)->jump_code, KLY_KEY_G);
    /* Escape cancels a listen (the binding stays) */
    kly_runtime_run_ticks(rt, LISTEN_AT);
    rf_key(rt, KLY_KEY_ESCAPE, true);
    kly_runtime_tick(rt);
    rf_key(rt, KLY_KEY_ESCAPE, false);
    kly_runtime_run_ticks(rt, 2);
    KLY_EXPECT_EQ_INT(rebinder(rt)->cancelled, 1);
    KLY_EXPECT_EQ_INT(rebinder(rt)->jump_code, KLY_KEY_G);
    /* reset: the project's bindings again, and input.user goes */
    KLY_EXPECT(kly_runtime_rebind_reset(rt, "jump"));
    kly_runtime_tick(rt);
    KLY_EXPECT_EQ_INT(rebinder(rt)->jump_code, KLY_KEY_SPACE);
    KLY_EXPECT(kly_runtime_rebind_reset(rt, NULL));
    KLY_EXPECT(!kly_runtime_rebind_reset(rt, "no_such_action"));
    kly_runtime_run_ticks(rt, REBIND_AT); /* past the script's own rebind: K again */
    KLY_EXPECT(kly_runtime_rebind_reset(rt, NULL));
    kly_runtime_tick(rt);
    KLY_EXPECT(rebinder(rt)->move_code != KLY_KEY_K);
    KLY_EXPECT(kly_runtime_save_settings(rt));
    KLY_EXPECT(!kly_fs_exists(user));
    /* from code: a binding removed, a bad one refused */
    KLY_EXPECT(kly_runtime_rebind(rt, "jump", 1, NULL));
    kly_runtime_tick(rt);
    KLY_EXPECT_EQ_INT(rebinder(rt)->jump_bindings, 1);
    KlyBinding bad = { .source = KLY_BIND_KEY, .code = -5, .gamepad = -1, .scale = 1 };
    KLY_EXPECT(!kly_runtime_rebind(rt, "jump", 0, &bad));
    kly_runtime_destroy(rt);
}

/* A session that rebinds, recorded with the player's input.user in effect
 * (jump on H), replays exactly on a runtime without it (and on another
 * worker count), and the replay writes no input.user. */
KLY_TEST(input_rebind_replay_of_a_session_that_rebinds) {
    char root[512], dir[600], settings[700], user[700], path[700], other[700];
    rebind_project(rf_dir("input-rebind-replay", root, sizeof root));
    snprintf(dir, sizeof dir, "%s/player", root);
    KLY_REQUIRE(kly_fs_mkdirs(dir));
    snprintf(settings, sizeof settings, "%s/settings.user", dir);
    snprintf(user, sizeof user, "%s/input.user", dir);
    snprintf(path, sizeof path, "%s/session.krec", root);
    static const char start[] = "action \"jump\" kind=\"button\" {\n    key \"H\"\n    gamepad-button \"south\"\n}\n";
    KLY_REQUIRE(kly_fs_write(user, start, sizeof start - 1));
    KlyRuntime *rt = rebind_runtime(root, settings, 1);
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_record_start(rt, path, KLY_DIGEST_ALL));
    kly_runtime_tick(rt);
    KLY_EXPECT_EQ_INT(rebinder(rt)->jump_code, KLY_KEY_H);
    play_session(rt);
    Rebinder rec = *rebinder(rt);
    KLY_EXPECT(kly_runtime_record_stop(rt));
    KLY_EXPECT_EQ_INT(rec.jump_code, KLY_KEY_G);
    KLY_EXPECT_EQ_INT(rec.jumps, 1);
    kly_runtime_destroy(rt);
    KLY_REQUIRE(kly_fs_write(user, start, sizeof start - 1)); /* as before the session */

    /* replayed with no player files at all, then with other ones */
    snprintf(other, sizeof other, "%s/other/settings.user", root);
    char other_dir[620];
    snprintf(other_dir, sizeof other_dir, "%s/other", root);
    KLY_REQUIRE(kly_fs_mkdirs(other_dir));
    const char *paths[] = { "", other };
    uint32_t workers[] = { 1, 3 };
    for (int i = 0; i < 2; i++) {
        rt = rebind_runtime(root, paths[i], workers[i]);
        KLY_REQUIRE(rt != NULL);
        KLY_REQUIRE(kly_runtime_replay_start(rt, path, true));
        while (!kly_runtime_replay_finished(rt)) kly_runtime_tick(rt);
        KlyReplayResult res;
        kly_runtime_replay_result(rt, &res);
        if (res.diverged) fprintf(stderr, "    diverged at tick %llu: %s\n", (unsigned long long)res.tick, res.component);
        KLY_EXPECT(!res.diverged);
        const Rebinder *r = rebinder(rt);
        KLY_REQUIRE(r != NULL);
        KLY_EXPECT_EQ_INT(r->jump_code, KLY_KEY_G);
        KLY_EXPECT_EQ_INT(r->jumps, rec.jumps);
        KLY_EXPECT_EQ_INT(r->rebound, 1);
        KLY_EXPECT_EQ_INT(r->move_code, KLY_KEY_K);
        kly_runtime_save_settings(rt); /* a replay's bindings aren't the player's: nothing written */
        kly_runtime_destroy(rt);
    }
    /* nothing the replays did reached the player's files */
    size_t n = 0;
    char *text = kly_fs_read(user, &n);
    KLY_EXPECT(text && n == sizeof start - 1 && memcmp(text, start, n) == 0);
    kly_free(text);
    char other_user[720];
    snprintf(other_user, sizeof other_user, "%s/other/input.user", root);
    KLY_EXPECT(!kly_fs_exists(other_user));
}

/* A session that saves, loads the slot (the game's tick goes back), then,
 * between two ticks as the editor does while paused, makes a debug edit
 * and a rebind from outside the game, then rebinds by listening: the
 * replay (no save folder, no player files, 3 workers) makes each at the
 * same point and verifies. */
KLY_TEST(input_rebind_replay_after_a_load_with_debug_edits_and_rebinds) {
    char root[512], dir[600], settings[700], saves[600], path[700];
    rebind_project(rf_dir("input-rebind-load", root, sizeof root));
    snprintf(dir, sizeof dir, "%s/player", root);
    KLY_REQUIRE(kly_fs_mkdirs(dir));
    snprintf(settings, sizeof settings, "%s/settings.user", dir);
    snprintf(saves, sizeof saves, "%s/slots", root);
    snprintf(path, sizeof path, "%s/session.krec", root);
    KlyRuntime *rt = slot_runtime(root, settings, saves, 1);
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_record_start(rt, path, KLY_DIGEST_ALL));
    /* a debug edit before the first tick (the replay makes it when it
     * starts): the script saves at its tick 3 and loads at 6. Save slot
     * requests come from the script, which the replay runs again; a
     * request from outside the game (kly_runtime_save_request) isn't part
     * of a recording. */
    KLY_REQUIRE(kly_runtime_debug_edit(rt, KLY_DEBUG_EDIT_SET, REBINDER_GUID, "Rebinder", "c save_at=3 load_at=6"));
    /* loads counts in the tick after the load, which already ran from the
     * loaded tick: compare with the highest tick seen */
    uint64_t peak = 0;
    for (int i = 0; i < 40 && !rebinder(rt)->loads; i++) {
        kly_runtime_tick(rt);
        if (kly_runtime_tick_index(rt) > peak) peak = kly_runtime_tick_index(rt);
    }
    KLY_REQUIRE(rebinder(rt)->loads == 1);
    KLY_EXPECT(kly_runtime_tick_index(rt) < peak); /* loaded: the game's tick went back */
    /* paused: a debug edit and a rebind from outside, between two ticks */
    KLY_EXPECT(kly_runtime_debug_edit(rt, KLY_DEBUG_EDIT_SET, REBINDER_GUID, "Rebinder", "c jumps=7"));
    KLY_EXPECT(!kly_runtime_debug_edit(rt, KLY_DEBUG_EDIT_SET, 999999u, "Rebinder", "c jumps=7")); /* no such entity */
    KlyBinding l = { .source = KLY_BIND_KEY, .code = KLY_KEY_L, .gamepad = -1, .scale = 1, .threshold = 0.5f };
    KLY_EXPECT(kly_runtime_rebind(rt, "jump", 1, &l));
    kly_runtime_tick(rt);
    const Rebinder *r = rebinder(rt);
    KLY_REQUIRE(r != NULL);
    KLY_EXPECT(r->jumps >= 7);
    KlyInputMap *map = kly_runtime_input_map(rt);
    uint32_t jump = kly_input_map_find(map, "jump");
    KLY_REQUIRE(jump != KLY_ACTION_NONE && kly_input_map_binding_count(map, jump) == 2);
    KLY_EXPECT_EQ_INT(kly_input_map_binding(map, jump, 1).code, KLY_KEY_L); /* applied at that tick's start */
    /* the listen (re-armed when the loaded game's script reaches LISTEN_AT
     * again) takes G; tapping L jumps */
    while (rebinder(rt)->ticks < LISTEN_AT + 1) kly_runtime_tick(rt);
    rf_key(rt, KLY_KEY_G, true);
    kly_runtime_tick(rt);
    rf_key(rt, KLY_KEY_G, false);
    kly_runtime_run_ticks(rt, 2);
    tap(rt, KLY_KEY_L);
    kly_runtime_run_ticks(rt, 3);
    KLY_EXPECT(kly_runtime_debug_edit(rt, KLY_DEBUG_EDIT_SET, REBINDER_GUID, "Rebinder", "c rebind_at=0"));
    kly_runtime_run_ticks(rt, 20);
    Rebinder rec = *rebinder(rt);
    uint64_t end_tick = kly_runtime_tick_index(rt);
    KLY_EXPECT_EQ_INT(rec.jump_code, KLY_KEY_G);
    KLY_EXPECT(rec.jumps >= 8);
    KLY_EXPECT(rec.move_code != KLY_KEY_K); /* rebind_at turned off by the second edit */
    KLY_REQUIRE(kly_runtime_record_stop(rt));
    kly_runtime_destroy(rt);
    KLY_EXPECT(kly_fs_remove_tree(saves));

    rt = slot_runtime(root, "", saves, 3);
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_replay_start(rt, path, true));
    while (!kly_runtime_replay_finished(rt)) kly_runtime_tick(rt);
    KlyReplayResult res;
    kly_runtime_replay_result(rt, &res);
    if (res.diverged)
        fprintf(stderr, "    diverged at tick %llu: %s of %016llx\n", (unsigned long long)res.tick, res.component,
                (unsigned long long)res.guid);
    KLY_EXPECT(!res.diverged);
    KLY_EXPECT(res.verified > 30);
    KLY_EXPECT_EQ_INT(kly_runtime_tick_index(rt), end_tick);
    r = rebinder(rt);
    KLY_REQUIRE(r != NULL);
    KLY_EXPECT(memcmp(r, &rec, sizeof rec) == 0);
    kly_runtime_replay_stop(rt);
    KLY_EXPECT(!kly_fs_exists(saves)); /* nothing read from or written to the folder */
    kly_runtime_destroy(rt);
}
