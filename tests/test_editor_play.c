/* Play mode in a separate process. The child is this test executable run
 * again with the filter "play_child_entry" and KLY_PLAY_SHM set: the
 * play_child_entry test then becomes the child's main ("play_child_hang"
 * is a child that never gets past creating its runtime).
 *
 * Starting is bounded by the editor's own timeouts (module build, child
 * start); the waits here are longer than those, so a slow machine shows up
 * as a clear start error, never as a hung or flaky test. */
#include "test_editor_util.h"

#include "editor/ed_ipc.h"
#include "kly/ecs.h"
#include "kly/editor_play.h"
#include "kly/editor_undo.h"
#include "kly/runtime.h"
#include "kly/editor_ui.h"
#include "kly/render.h"
#include "kly/rhi.h"
#include "kly/terrain.h"
#include "kly/tiles.h"
#include "kly/fs.h"

#include <stdlib.h>
#if defined(_WIN32)
#include <process.h>
#define test_exit _exit
#else
#include <unistd.h>
#define test_exit _exit
#endif

KLY_TEST(play_child_entry) {
    const char *shm = getenv("KLY_PLAY_SHM");
    if (!shm) return; /* not a child: nothing to do */
    int code = kly_editor_play_child_main(shm);
    fflush(stderr);
    test_exit(code);
}

/* A child stuck while creating its runtime (start timeout test). */
KLY_TEST(play_child_hang) {
    const char *name = getenv("KLY_PLAY_SHM");
    if (!name) return;
    EdShm *shm = ed_shm_open(name);
    if (shm) {
        EdPlayShared *sh = ed_shm_ptr(shm);
        atomic_store(&sh->stage, ED_STAGE_RUNTIME);
    }
    for (int i = 0; i < 600; i++) kly_thread_sleep_ms(100); /* killed long before */
    test_exit(0);
}

#define START_WAIT_MS 300000u /* longer than the editor's build + start timeouts */

static void play_editor_desc(EdT *t, const char *name, bool gpu, const char *child_test, KlyEditorDesc *d) {
    static char exe[1024];
    static const char *args[1];
    args[0] = child_test;
    memset(d, 0, sizeof *d);
    edt_init_desc(t, name, 1280, 800, gpu, d);
    KLY_CHECK(kly_editor_self_exe(exe, sizeof exe));
    d->play_child_exe = exe;
    d->play_child_args = args;
    d->play_child_arg_count = 1;
}

static void play_editor(EdT *t, const char *name, bool gpu) {
    KlyEditorDesc d;
    play_editor_desc(t, name, gpu, "play_child_entry", &d);
    t->ed = kly_editor_create(&d);
    if (t->rhi) t->px = kly_alloc((size_t)t->w * t->h * 4);
}

/* Game modules build against the engine headers of this checkout. */
static void use_engine_headers(void) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr root = kly_path_dirname(tests);
    char inc[700];
    snprintf(inc, sizeof inc, "%.*s%sinclude", (int)root.len, root.ptr, root.len ? "/" : "");
#if defined(_WIN32)
    _putenv_s("KLY_INCLUDE_DIR", inc);
#else
    setenv("KLY_INCLUDE_DIR", inc, 1);
#endif
}

static bool is_running(const KlyEditor *ed) { return kly_editor_play_state(ed) == KLY_PLAY_RUNNING && kly_editor_play_ticks(ed) > 3; }
static bool running_or_done(const KlyEditor *ed) {
    KlyPlayState s = kly_editor_play_state(ed);
    return is_running(ed) || s == KLY_PLAY_FAILED || s == KLY_PLAY_CRASHED || s == KLY_PLAY_STOPPED;
}
static bool is_paused(const KlyEditor *ed) { return kly_editor_play_state(ed) == KLY_PLAY_PAUSED; }
static bool is_crashed(const KlyEditor *ed) { return kly_editor_play_state(ed) == KLY_PLAY_CRASHED; }
static bool is_stopped(const KlyEditor *ed) { return kly_editor_play_state(ed) == KLY_PLAY_STOPPED; }
static bool is_failed(const KlyEditor *ed) { return kly_editor_play_state(ed) == KLY_PLAY_FAILED; }
static bool has_frames(const KlyEditor *ed) { return kly_editor_play_frames(ed) > 2; }

/* Waits for the session to run; on failure says why. */
static bool wait_running(EdT *t) {
    bool ok = kly_editor_play_wait(t->ed, running_or_done, START_WAIT_MS) && is_running(t->ed);
    if (!ok)
        fprintf(stderr, "    play did not start: state %s, %s%s\n", kly_play_state_name(kly_editor_play_state(t->ed)),
                kly_editor_play_error(t->ed), kly_editor_play_crash_report(t->ed));
    return ok;
}

static KlyEntity named(KlyEcs *ecs, const char *name) {
    for (uint32_t i = 1; i < 4096; i++) {
        KlyEntity e = kly_entity_from_index(ecs, i);
        if (e && kly_entity_name(ecs, e) && strcmp(kly_entity_name(ecs, e), name) == 0) return e;
    }
    return 0;
}

static uint64_t g_guid;
static bool has_value(const KlyEditor *ed) {
    const char *v = kly_editor_play_component_text(ed, g_guid, "KlyTransform");
    return v && strstr(v, "77.") != NULL;
}

KLY_TEST(editor_play_runs_in_a_child_process) {
    use_engine_headers();
    EdT t;
    play_editor(&t, "play", true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Player", t.dir, KLY_EDITOR_TEMPLATE_FIRST_PERSON));
    edt_frames(&t, 2);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity player = named(ecs, "Player");
    KLY_REQUIRE(player);
    KlyVec3 before = kly_get(ecs, player, KlyTransform)->pos;
    KLY_REQUIRE(kly_editor_run_command(t.ed, "play.start"));
    /* Preparing first: the module build runs before the child starts. */
    KLY_EXPECT_EQ_INT(kly_editor_play_state(t.ed), KLY_PLAY_PREPARING);
    edt_frames(&t, 2);
    if (t.rhi) {
        KlyEditorRect r;
        KLY_EXPECT(kly_editor_ui_find(t.ed, "viewport.play", &r)); /* the progress shows in the viewport */
    }
    KLY_REQUIRE(wait_running(&t));
    uint32_t failed = 0;
    if (getenv("ZIG")) { /* a compiler to build the template's game module */
        for (int i = 0; i < 100 && !kly_editor_play_modules(t.ed, &failed) && !failed; i++) kly_editor_play_wait(t.ed, is_stopped, 20);
        KLY_EXPECT_EQ_INT(kly_editor_play_modules(t.ed, &failed), 1);
        KLY_EXPECT_EQ_INT(failed, 0);
    }
    /* Live edit and read back by reflected field. */
    g_guid = kly_entity_guid(ecs, player);
    kly_editor_play_write_fields(t.ed, g_guid, "KlyTransform", "pos 77.0 1.5 64.0");
    for (int i = 0; i < 400 && !has_value(t.ed); i++) {
        kly_editor_play_request_component(t.ed, g_guid, "KlyTransform");
        kly_editor_play_wait(t.ed, has_value, 50);
    }
    KLY_EXPECT(has_value(t.ed));
    /* The editor's own entity never changed. */
    KLY_EXPECT(kly_v3_near(kly_get(ecs, player, KlyTransform)->pos, before, 0));
    if (t.rhi) {
        KLY_EXPECT(kly_editor_play_wait(t.ed, has_frames, START_WAIT_MS));
        edt_frames(&t, 3);
        KlyEditorRect r;
        KLY_EXPECT(kly_editor_ui_find(t.ed, "viewport.play", &r));
        /* The runtime's sky shows inside the viewport. */
        KLY_EXPECT(edt_count_sky(&t, r.x, r.y, r.w, r.h) > 500);
        edt_shot(&t, "play_mode");
        /* the viewport says its editing tools wait for Stop */
        KLY_EXPECT(kly_editor_ui_find(t.ed, "viewport.play.hint", NULL));
        /* with external memory (lavapipe has it) the frames came through
         * shared textures, not pixels in shared memory */
        if (kly_rhi_info(t.rhi)->external_memory) {
            fprintf(stderr, "    play: %llu of %llu frames zero-copy\n", (unsigned long long)kly_editor_play_zero_copy_frames(t.ed),
                    (unsigned long long)kly_editor_play_frames(t.ed));
            KLY_EXPECT(kly_editor_play_zero_copy_frames(t.ed) > 0);
        }
    }
    kly_editor_play_pause(t.ed, true);
    KLY_EXPECT(kly_editor_play_wait(t.ed, is_paused, 60000));
    uint64_t ticks = kly_editor_play_ticks(t.ed);
    kly_editor_play_step(t.ed);
    for (int i = 0; i < 1000 && kly_editor_play_ticks(t.ed) == ticks; i++) kly_editor_play_wait(t.ed, is_stopped, 20);
    KLY_EXPECT_EQ_U64(kly_editor_play_ticks(t.ed), ticks + 1);
    KLY_REQUIRE(kly_editor_run_command(t.ed, "play.stop"));
    KLY_EXPECT(is_stopped(t.ed));
    edt_fini(&t);
}

static const char *g_ui_want;
static bool ui_has(const KlyEditor *ed) {
    const char *v = kly_editor_play_component_text(ed, 0, "@ui");
    return v && strstr(v, g_ui_want) != NULL;
}

/* Asks the child for its HUD's widget tree until it holds want. */
static bool wait_ui(EdT *t, const char *want) {
    g_ui_want = want;
    for (int i = 0; i < 300 && !ui_has(t->ed); i++) {
        kly_editor_play_request_component(t->ed, 0, "@ui");
        kly_editor_play_wait(t->ed, ui_has, 50);
    }
    bool ok = ui_has(t->ed);
    if (!ok) fprintf(stderr, "    @ui: %s\n", kly_editor_play_component_text(t->ed, 0, "@ui"));
    return ok;
}

/* The project's HUD (ui/hud.kui, made in the UI Layout editor) runs in
 * Play as in klyto-player: loaded, bound to the player's components, and
 * reloaded when the layout is edited while playing. */
KLY_TEST(editor_play_shows_the_hud_and_reloads_it) {
    use_engine_headers();
    EdT t;
    play_editor(&t, "play_hud", true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Hud", t.dir, KLY_EDITOR_TEMPLATE_FIRST_PERSON));
    KLY_REQUIRE(kly_editor_ui_new_layout(t.ed, "ui/hud.kui"));
    KLY_REQUIRE(kly_editor_layout_set(t.ed, 1, "position", "absolute"));
    KLY_REQUIRE(kly_editor_layout_set(t.ed, 1, "left", "16"));
    KLY_REQUIRE(kly_editor_layout_set(t.ed, 1, "top", "16"));
    KLY_REQUIRE(kly_editor_layout_set(t.ed, 1, "background", "#20304080"));
    uint32_t hello = kly_editor_layout_add(t.ed, 1, "text", UINT32_MAX);
    KLY_REQUIRE(kly_editor_layout_set_text(t.ed, hello, "Hello HUD"));
    uint32_t y = kly_editor_layout_add(t.ed, 1, "text", UINT32_MAX);
    KLY_REQUIRE(kly_editor_layout_set(t.ed, y, "id", "height"));
    KLY_REQUIRE(kly_editor_layout_bind(t.ed, y, "player.KlyTransform.pos.y", "Height {0:.1}"));
    edt_frames(&t, 2);
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_REQUIRE(wait_running(&t));
    KLY_EXPECT(wait_ui(&t, "0 box #hud"));
    KLY_EXPECT(wait_ui(&t, "1 text # \"Hello HUD\""));
    KLY_EXPECT(wait_ui(&t, "1 text #height \"Height ")); /* bound to the player */
    if (t.rhi) {
        KLY_EXPECT(kly_editor_play_wait(t.ed, has_frames, START_WAIT_MS));
        kly_editor_show_panel(t.ed, "Viewport", true);
        edt_frames(&t, 6);
        edt_shot(&t, "play_hud");
    }
    /* edited while playing: the child reloads it */
    KLY_EXPECT(kly_editor_layout_set_text(t.ed, hello, "Changed while playing"));
    KLY_EXPECT(wait_ui(&t, "\"Changed while playing\""));
    KLY_REQUIRE(kly_editor_run_command(t.ed, "play.stop"));
    edt_fini(&t);
}

KLY_TEST(editor_play_child_crash_leaves_the_editor_untouched) {
    use_engine_headers();
    EdT t;
    play_editor(&t, "crash", true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Crashy", t.dir, KLY_EDITOR_TEMPLATE_THIRD_PERSON));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    uint32_t entities = kly_entity_count(ecs);
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_REQUIRE(wait_running(&t));
    kly_editor_play_debug_crash(t.ed);
    KLY_REQUIRE(kly_editor_play_wait(t.ed, is_crashed, 60000));
    const char *report = kly_editor_play_crash_report(t.ed);
    KLY_EXPECT(strstr(report, "crashed") != NULL);
#if !defined(_WIN32)
    KLY_EXPECT(strstr(report, "signal") != NULL);
#else
    KLY_EXPECT(strstr(report, "exception") != NULL);
#endif
    KLY_EXPECT(strstr(report, "crashing on request") != NULL); /* last log lines */
    /* The editor is fine: same entities, still editable. */
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), entities);
    KLY_EXPECT(kly_editor_create_entity(t.ed, "After crash", kly_v3(10, 1, 10)) != 0);
    /* The crash prompt; closing it shows the Play panel with the report. */
    edt_frames(&t, 3);
    KLY_EXPECT(strstr(kly_editor_ui_message(t.ed), "crashed") != NULL);
    KLY_REQUIRE(edt_click(&t, "Close", false));
    kly_editor_show_panel(t.ed, "Play", true);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "play.crash", NULL));
    if (t.px) edt_shot(&t, "play_crash");
    /* Restart from the Play panel. */
    KLY_REQUIRE(edt_click(&t, "Restart", false));
    edt_frames(&t, 3);
    KLY_EXPECT(wait_running(&t));
    kly_editor_play_stop(t.ed);
    edt_fini(&t);
}

static bool g_ticks_120(const KlyEditor *ed) { return kly_editor_play_ticks(ed) >= 120; }
static bool replay_done(const KlyEditor *ed) {
    const char *s = kly_editor_play_replay_status(ed);
    return strstr(s, "verified") || strstr(s, "diverged") || strstr(s, "could not");
}

/* Record plays and records the session; Replay plays it again from a new
 * game with the recorded input and checks every tick against it (the
 * template's player start, camera rig, crates and floor are deterministic). */
KLY_TEST(editor_play_records_and_replays_a_session) {
    use_engine_headers();
    EdT t;
    play_editor(&t, "play_replay", false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Replay", t.dir, KLY_EDITOR_TEMPLATE_THIRD_PERSON));
    KLY_EXPECT(!kly_editor_play_has_recording(t.ed));
    KLY_EXPECT(!kly_editor_play_replay(t.ed)); /* nothing recorded yet */
    KLY_REQUIRE(kly_editor_play_record(t.ed));
    KLY_REQUIRE(wait_running(&t));
    KLY_EXPECT(kly_editor_play_wait(t.ed, g_ticks_120, 120000));
    kly_editor_play_stop(t.ed);
    KLY_REQUIRE(kly_editor_play_wait(t.ed, is_stopped, 60000));
    KLY_EXPECT(kly_editor_play_has_recording(t.ed));
    /* the child's own word at the end of the session: how many ticks it saved */
    fprintf(stderr, "    %s\n", kly_editor_play_replay_status(t.ed));
    KLY_EXPECT(strncmp(kly_editor_play_replay_status(t.ed), "Recorded ", 9) == 0);
    KLY_EXPECT(strstr(kly_editor_play_replay_status(t.ed), " ticks: Replay plays them again") != NULL);
    KLY_REQUIRE(kly_editor_play_replay(t.ed));
    KLY_REQUIRE(wait_running(&t));
    KLY_EXPECT(kly_editor_play_wait(t.ed, replay_done, 120000));
    fprintf(stderr, "    %s\n", kly_editor_play_replay_status(t.ed));
    KLY_EXPECT(strstr(kly_editor_play_replay_status(t.ed), "verified") != NULL);
    kly_editor_show_panel(t.ed, "Play", true);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "play.replay_status", NULL));
    kly_editor_play_stop(t.ed);
    edt_fini(&t);
}

static bool write_rel(EdT *t, const char *rel, const char *text) {
    char p[900];
    snprintf(p, sizeof p, "%s/%s", kly_editor_project_root(t->ed), rel);
    return kly_fs_write(p, text, strlen(text));
}
static bool exists_rel(EdT *t, const char *rel) {
    char p[900];
    snprintf(p, sizeof p, "%s/%s", kly_editor_project_root(t->ed), rel);
    return kly_fs_exists(p);
}
static bool holds_rel(EdT *t, const char *rel, const char *text) {
    char p[900];
    snprintf(p, sizeof p, "%s/%s", kly_editor_project_root(t->ed), rel);
    size_t n = 0;
    char *s = kly_fs_read(p, &n);
    bool same = s && n == strlen(text) && memcmp(s, text, n) == 0;
    kly_free(s);
    return same;
}

/* Record keeps the recordings before it: last.krec (with its .khash) moves
 * to replays/<n>.krec, n one past the highest, and only the newest ten
 * numbered ones stay. Replay plays last.krec, the latest. (The start is
 * cancelled while preparing: no game runs.) */
KLY_TEST(editor_play_record_keeps_the_previous_recordings) {
    EdT t;
    play_editor(&t, "play_keep", false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Keep", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[900];
    snprintf(dir, sizeof dir, "%s/.klyto/replays", kly_editor_project_root(t.ed));
    KLY_REQUIRE(kly_fs_mkdirs(dir));
    KLY_REQUIRE(write_rel(&t, ".klyto/replays/last.krec", "one"));
    KLY_REQUIRE(write_rel(&t, ".klyto/replays/last.krec.khash", "one hash"));
    KLY_EXPECT(kly_editor_play_has_recording(t.ed));
    KLY_REQUIRE(kly_editor_play_record(t.ed));
    kly_editor_play_stop(t.ed);
    KLY_EXPECT(holds_rel(&t, ".klyto/replays/1.krec", "one"));
    KLY_EXPECT(holds_rel(&t, ".klyto/replays/1.krec.khash", "one hash"));
    KLY_EXPECT(!exists_rel(&t, ".klyto/replays/last.krec"));
    KLY_EXPECT(!kly_editor_play_has_recording(t.ed)); /* the new one was never saved */
    /* ten numbered ones and a last one: the oldest goes */
    for (int i = 2; i <= 10; i++) {
        char rel[96];
        snprintf(rel, sizeof rel, ".klyto/replays/%d.krec", i);
        KLY_REQUIRE(write_rel(&t, rel, "old"));
    }
    KLY_REQUIRE(write_rel(&t, ".klyto/replays/last.krec", "eleven"));
    KLY_REQUIRE(kly_editor_play_record(t.ed));
    kly_editor_play_stop(t.ed);
    KLY_EXPECT(holds_rel(&t, ".klyto/replays/11.krec", "eleven"));
    KLY_EXPECT(!exists_rel(&t, ".klyto/replays/1.krec"));
    KLY_EXPECT(!exists_rel(&t, ".klyto/replays/1.krec.khash"));
    KLY_EXPECT(exists_rel(&t, ".klyto/replays/2.krec"));
    KLY_EXPECT(exists_rel(&t, ".klyto/replays/10.krec"));
    edt_fini(&t);
}

/* Play saves edited tilesets first, like the project files and clips: the
 * game's runtime reads the .ktiles files. */
KLY_TEST(editor_play_saves_edited_tilesets_first) {
    EdT t;
    play_editor(&t, "play_tilesets", false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Tiles", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_REQUIRE(kly_editor_new_tileset(t.ed, "kit", true));
    KlyTileset def;
    kly_tileset_copy(&def, kly_editor_tileset(t.ed));
    int32_t w = kly_tileset_find_tile(&def, "wall_window");
    KLY_REQUIRE(w >= 0);
    def.tiles.data[w].weight = 77;
    KLY_REQUIRE(kly_editor_tileset_set(t.ed, &def));
    kly_tileset_free(&def);
    KLY_REQUIRE(kly_editor_tileset_unsaved(t.ed));
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_EXPECT(!kly_editor_tileset_unsaved(t.ed));
    kly_editor_play_stop(t.ed); /* cancelled while preparing */
    char p[900];
    snprintf(p, sizeof p, "%s/tilesets/kit.ktiles", kly_editor_project_root(t.ed));
    size_t n = 0;
    char *text = kly_fs_read(p, &n);
    KLY_EXPECT(text && strstr(text, "weight=77"));
    kly_free(text);
    edt_fini(&t);
}

/* A child that doesn't reach its first tick in time is ended, and the start
 * fails with the stage it was stuck in; the editor stays usable. */
KLY_TEST(editor_play_start_timeout_names_the_stage) {
    EdT t;
    KlyEditorDesc d;
    play_editor_desc(&t, "play_timeout", false, "play_child_hang", &d);
    d.play_start_timeout_ms = 2500;
    t.ed = kly_editor_create(&d);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Slow", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_REQUIRE(kly_editor_play_wait(t.ed, is_failed, START_WAIT_MS));
    const char *err = kly_editor_play_error(t.ed);
    fprintf(stderr, "    note: %s\n", err);
    KLY_EXPECT(strstr(err, "not running after 2 s") != NULL);
    KLY_EXPECT(strstr(err, "creating the runtime") != NULL);
    edt_frames(&t, 2);
    KLY_EXPECT(strstr(kly_editor_ui_message(t.ed), "could not start") != NULL);
    KLY_EXPECT(kly_editor_create_entity(t.ed, "Still editable", kly_v3(5, 1, 5)) != 0);
    /* A second try runs the same sequence again (and fails the same way). */
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_EXPECT(kly_editor_play_wait(t.ed, is_failed, START_WAIT_MS));
    edt_fini(&t);
}

static char g_query[96];
static bool has_terrain_value(const KlyEditor *ed) { return kly_editor_play_component_text(ed, 0, g_query) != NULL; }

/* Unsaved terrain edits play: the snapshot carries the edited tiles. */
KLY_TEST(editor_play_uses_unsaved_terrain_edits) {
    EdT t;
    play_editor(&t, "play_terrain", false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Hills", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyTerrainBrush raise = { .tool = KLY_TERRAIN_RAISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 12, .strength = 1,
                              .hardness = 0.5f, .seed = 4, .layer = 1, .iterations = 6 };
    KlyVec2 pts[1] = { { 64, 64 } };
    for (int i = 0; i < 6; i++) KLY_REQUIRE(kly_editor_terrain_stroke(t.ed, &raise, pts, 1, NULL) > 0);
    float h = 0;
    KLY_REQUIRE(kly_terrain_height_at(kly_editor_terrain(t.ed), 64, 64, &h));
    KLY_EXPECT(h > 1.0f);
    /* nothing saved: the tile file does not exist */
    char tile[800];
    snprintf(tile, sizeof tile, "%s/worlds/Main/terrain/x+0000.z+0000.kterr", kly_editor_project_root(t.ed));
    KLY_EXPECT(!kly_fs_exists(tile));
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_REQUIRE(wait_running(&t));
    snprintf(g_query, sizeof g_query, "@terrain Main 64.0 64.0");
    for (int i = 0; i < 400 && !has_terrain_value(t.ed); i++) {
        kly_editor_play_request_component(t.ed, 0, g_query);
        kly_editor_play_wait(t.ed, has_terrain_value, 50);
    }
    const char *v = kly_editor_play_component_text(t.ed, 0, g_query);
    KLY_REQUIRE(v != NULL);
    float child_h = -1;
    KLY_EXPECT(sscanf(v, "height %f", &child_h) == 1);
    fprintf(stderr, "    note: editor height %.3f, game height %.3f\n", (double)h, (double)child_h);
    KLY_EXPECT_NEAR(child_h, h, 0.01);
    KLY_EXPECT(!kly_fs_exists(tile)); /* still unsaved */
    kly_editor_play_stop(t.ed);
    edt_fini(&t);
}

static char g_live_comp[96];
static const char *g_live_want;
static bool live_has(const KlyEditor *ed) {
    const char *v = kly_editor_play_component_text(ed, g_guid, g_live_comp);
    return v && strstr(v, g_live_want) != NULL;
}

/* Asks the child for a component (or pseudo-component) until it holds want. */
static bool wait_live(EdT *t, uint64_t guid, const char *comp, const char *want) {
    g_guid = guid;
    snprintf(g_live_comp, sizeof g_live_comp, "%s", comp);
    g_live_want = want;
    for (int i = 0; i < 400 && !live_has(t->ed); i++) {
        kly_editor_play_request_component(t->ed, guid, comp);
        kly_editor_play_wait(t->ed, live_has, 50);
    }
    bool ok = live_has(t->ed);
    if (!ok) fprintf(stderr, "    %s: %s\n", comp, kly_editor_play_component_text(t->ed, guid, comp));
    return ok;
}

/* Edits made while the game runs reach it: the selected entity's changed
 * fields (only those: what the game moved stays), and a world's
 * environment without saving. */
KLY_TEST(editor_play_takes_live_edits) {
    EdT t;
    play_editor(&t, "play_live", false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Live", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity marker = kly_editor_create_entity(t.ed, "Marker", kly_v3(3, 0, 3));
    KLY_REQUIRE(marker);
    uint64_t guid = kly_entity_guid(ecs, marker);
    kly_editor_select(t.ed, marker);
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_REQUIRE(wait_running(&t));
    /* the game moves it; the editor then changes only its scale */
    kly_editor_play_write_fields(t.ed, guid, "KlyTransform", "pos 9.0 0.0 9.0");
    KLY_EXPECT(wait_live(&t, guid, "KlyTransform", "pos 9.0"));
    kly_get_mut(ecs, marker, KlyTransform)->scale = kly_v3(2.5f, 2.5f, 2.5f);
    KLY_EXPECT(wait_live(&t, guid, "KlyTransform", "scale 2.5"));
    const char *v = kly_editor_play_component_text(t.ed, guid, "KlyTransform");
    KLY_EXPECT(v && strstr(v, "pos 9.0") != NULL); /* the game's position stayed */
    /* an environment edit, unsaved */
    KlyEnvironmentDesc e;
    kly_editor_environment(t.ed, "Main", &e);
    e.sky.time_of_day = 7.25f;
    KLY_REQUIRE(kly_editor_set_environment(t.ed, "Main", &e));
    KLY_EXPECT(wait_live(&t, 0, "@environment Main", "time_of_day=7.25"));
    kly_editor_play_stop(t.ed);
    edt_fini(&t);
}

/* A component added to the selected entity while the game runs (Add
 * Component, one undo step) reaches the game with its fields; removing it
 * (undo) takes it away again. */
KLY_TEST(editor_play_takes_added_and_removed_components) {
    EdT t;
    play_editor(&t, "play_add", false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Adds", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity marker = kly_editor_create_entity(t.ed, "Marker", kly_v3(3, 0, 3));
    KLY_REQUIRE(marker);
    uint64_t guid = kly_entity_guid(ecs, marker);
    kly_editor_select(t.ed, marker);
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_REQUIRE(wait_running(&t));
    KLY_EXPECT(wait_live(&t, guid, "KlyTransform", "pos 3.0"));
    KLY_EXPECT(wait_live(&t, guid, "KlyLight", "(missing)"));
    KlyLight light = { .type = 1, .color = { 1, 0.5f, 0.25f }, .intensity = 42.5f, .range = 12 };
    KLY_REQUIRE(kly_undo_add_component(kly_editor_undo_stack(t.ed), marker, KLY_ID(KlyLight), &light));
    KLY_EXPECT(wait_live(&t, guid, "KlyLight", "intensity=42.5"));
    /* then edited like any other component */
    kly_get_mut(ecs, marker, KlyLight)->range = 18.0f;
    KLY_EXPECT(wait_live(&t, guid, "KlyLight", "range=18.0"));
    KLY_REQUIRE(kly_editor_undo(t.ed)); /* the Add Component */
    KLY_EXPECT(!kly_has(ecs, marker, KlyLight));
    KLY_EXPECT(wait_live(&t, guid, "KlyLight", "(missing)"));
    kly_editor_play_stop(t.ed);
    edt_fini(&t);
}

/* Runs editor frames (the live view asks the game every 250 ms) until
 * pred holds. */
static bool frames_until(EdT *t, bool (*pred)(const KlyEditor *ed), int tries) {
    for (int i = 0; i < tries && !pred(t->ed); i++) {
        edt_frames(t, 1);
        kly_editor_play_wait(t->ed, pred, 50);
    }
    return pred(t->ed);
}
static bool live_listed(const KlyEditor *ed) {
    const char *v = kly_editor_play_component_text(ed, g_guid, "@components");
    const char *tr = kly_editor_play_component_text(ed, g_guid, "KlyTransform");
    return v && strstr(v, "KlyTransform\n") && tr;
}
static bool watch_holds(const KlyEditor *ed) {
    char v[256];
    return kly_editor_play_watch(ed, 0, NULL, v, sizeof v) && strstr(v, g_live_want) != NULL;
}

/* The live view: with an entity selected the editor reads its components
 * from the game on its own (the Inspector shows them), a watched field
 * shows the game's value, and an edit made while paused is a debug edit
 * the game takes (the scene keeps its value) and a recording keeps: the
 * replay makes it again and verifies. */
KLY_TEST(editor_play_live_values_watch_and_debug_edits) {
    EdT t;
    play_editor(&t, "play_watch", false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Watch", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity marker = kly_editor_create_entity(t.ed, "Marker", kly_v3(3, 0, 3));
    KLY_REQUIRE(marker);
    uint64_t guid = kly_entity_guid(ecs, marker);
    kly_editor_select(t.ed, marker);
    KLY_EXPECT(kly_editor_show_panel(t.ed, "Inspector", true));
    KLY_EXPECT(kly_editor_show_panel(t.ed, "Play", true));
    KLY_REQUIRE(kly_editor_play_record(t.ed));
    KLY_REQUIRE(wait_running(&t));
    KLY_EXPECT(kly_editor_play_process_id(t.ed) != 0); /* for a native debugger */
    g_guid = guid;
    KLY_EXPECT(frames_until(&t, live_listed, 400));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.live", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.live.KlyTransform", NULL));
    /* a watch */
    KLY_EXPECT(kly_editor_play_watch_add(t.ed, guid, "KlyTransform", "pos"));
    KLY_EXPECT(kly_editor_play_watch_add(t.ed, guid, "KlyTransform", "pos")); /* once */
    KLY_EXPECT_EQ_INT(kly_editor_play_watch_count(t.ed), 1);
    g_live_want = "3.0";
    KLY_EXPECT(frames_until(&t, watch_holds, 400));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "play.watch.0", NULL));
    /* edits only while paused */
    KLY_EXPECT(!kly_editor_play_debug_edit(t.ed, guid, "KlyTransform", "c { pos 5.0 0.0 5.0 }"));
    kly_editor_play_pause(t.ed, true);
    KLY_REQUIRE(kly_editor_play_wait(t.ed, is_paused, 60000));
    KLY_EXPECT(kly_editor_play_debug_edit(t.ed, guid, "KlyTransform", "c { pos 5.0 0.0 5.0 }"));
    KLY_EXPECT(wait_live(&t, guid, "KlyTransform", "pos 5.0"));
    g_live_want = "5.0";
    KLY_EXPECT(frames_until(&t, watch_holds, 400));
    KLY_EXPECT(kly_v3_near(kly_get(ecs, marker, KlyTransform)->pos, kly_v3(3, 0, 3), 0)); /* the scene's stayed */
    kly_editor_play_pause(t.ed, false);
    KLY_EXPECT(kly_editor_play_wait(t.ed, g_ticks_120, 120000));
    kly_editor_play_stop(t.ed);
    KLY_REQUIRE(kly_editor_play_wait(t.ed, is_stopped, 60000));
    /* the replay makes the edit at the same tick */
    KLY_REQUIRE(kly_editor_play_replay(t.ed));
    KLY_REQUIRE(wait_running(&t));
    KLY_EXPECT(wait_live(&t, guid, "KlyTransform", "pos 5.0"));
    KLY_EXPECT(kly_editor_play_wait(t.ed, replay_done, 120000));
    fprintf(stderr, "    %s\n", kly_editor_play_replay_status(t.ed));
    KLY_EXPECT(strstr(kly_editor_play_replay_status(t.ed), "verified") != NULL);
    kly_editor_play_stop(t.ed);
    KLY_EXPECT(kly_editor_play_watch_remove(t.ed, 0));
    KLY_EXPECT_EQ_INT(kly_editor_play_watch_count(t.ed), 0);
    edt_fini(&t);
}

/* Play keeps the player's settings like a game: the project's
 * .klyto/settings.user is read when the session starts, and what changes
 * while playing (the options screen, a script) is written back to it. */
KLY_TEST(editor_play_keeps_the_players_settings) {
    EdT t;
    play_editor(&t, "play_settings", false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Prefs", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char path[700], dir[700];
    snprintf(dir, sizeof dir, "%s/.klyto", kly_editor_project_root(t.ed));
    snprintf(path, sizeof path, "%s/settings.user", dir);
    KLY_REQUIRE(kly_fs_mkdirs(dir));
    static const char before[] = "settings version=1 preset=\"custom\"\ndisplay.fov 77.0\n";
    KLY_REQUIRE(kly_fs_write(path, before, sizeof before - 1));
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_REQUIRE(wait_running(&t));
    KLY_EXPECT(wait_live(&t, 0, "@settings", "display.fov 77"));
    /* changed while playing, as the options screen would */
    kly_editor_play_write_fields(t.ed, 0, "@settings", "display.fov 82.0");
    KLY_EXPECT(wait_live(&t, 0, "@settings", "display.fov 82"));
    kly_editor_play_stop(t.ed);
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    KLY_EXPECT(text && strstr(text, "display.fov 82") != NULL);
    kly_free(text);
    /* the next session starts from them */
    KLY_REQUIRE(kly_editor_play_start(t.ed));
    KLY_REQUIRE(wait_running(&t));
    KLY_EXPECT(wait_live(&t, 0, "@settings", "display.fov 82"));
    kly_editor_play_stop(t.ed);
    edt_fini(&t);
}

/* ---- IPC ring boundaries ---- */

#include "editor/ed_ipc.h"

KLY_TEST(editor_ipc_ring_wraps_and_fills) {
    EdRing *r = kly_calloc(1, sizeof *r);
    uint8_t *msg = kly_alloc(ED_RING_SIZE);
    uint8_t *got = kly_alloc(ED_RING_SIZE);
    EdMsgHeader h;
    /* Counters near the 32-bit wrap, and messages that straddle the end of the buffer. */
    atomic_store(&r->head, UINT32_MAX - 20);
    atomic_store(&r->tail, UINT32_MAX - 20);
    for (uint32_t round = 0; round < 64; round++) {
        uint32_t size = (round * 7919u) % 5000u;
        for (uint32_t i = 0; i < size; i++) msg[i] = (uint8_t)(i + round);
        KLY_REQUIRE(ed_ring_send(r, (uint16_t)round, msg, size));
        KLY_REQUIRE(ed_ring_recv(r, &h, got, ED_RING_SIZE));
        KLY_EXPECT_EQ_INT(h.type, round);
        KLY_REQUIRE(h.size == size);
        KLY_EXPECT(memcmp(got, msg, size) == 0);
    }
    KLY_EXPECT(!ed_ring_recv(r, &h, got, ED_RING_SIZE));
    /* Exactly full, then one byte too many. */
    uint32_t max = ED_RING_SIZE - (uint32_t)sizeof(EdMsgHeader);
    KLY_EXPECT(!ed_ring_send(r, 1, msg, max + 1));
    KLY_EXPECT(!ed_ring_send(r, 1, msg, UINT32_MAX - 2)); /* header + size must not wrap round */
    KLY_REQUIRE(ed_ring_send(r, 1, msg, max));
    KLY_EXPECT(!ed_ring_send(r, 2, NULL, 0));
    /* Too large for the reader's buffer: skipped, the next one arrives. */
    KLY_REQUIRE(ed_ring_recv(r, &h, got, ED_RING_SIZE) && h.size == max);
    KLY_REQUIRE(ed_ring_send(r, 3, msg, 100));
    KLY_REQUIRE(ed_ring_send(r, 4, msg, 10));
    KLY_REQUIRE(ed_ring_recv(r, &h, got, 50));
    KLY_EXPECT_EQ_INT(h.type, 4);
    KLY_EXPECT(!ed_ring_recv(r, &h, got, 50));
    kly_free(got);
    kly_free(msg);
    kly_free(r);
}

/* A crashed child can scribble over the shared block: a header claiming more
 * bytes than the ring holds must not make the editor read garbage forever. */
KLY_TEST(editor_ipc_ring_survives_a_corrupt_header) {
    EdRing *r = kly_calloc(1, sizeof *r);
    uint8_t buf[256];
    EdMsgHeader h;
    KLY_REQUIRE(ed_ring_send(r, 7, "hello", 5));
    EdMsgHeader bad = { 7, 0, 0x7fffff00u };
    memcpy(r->data, &bad, sizeof bad);
    uint32_t received = 0;
    for (int i = 0; i < 1000; i++) received += ed_ring_recv(r, &h, buf, sizeof buf);
    KLY_EXPECT_EQ_INT(received, 0);
    KLY_EXPECT_EQ_INT(atomic_load(&r->head), atomic_load(&r->tail));
    /* Usable again afterwards. */
    KLY_REQUIRE(ed_ring_send(r, 8, "ok", 2));
    KLY_REQUIRE(ed_ring_recv(r, &h, buf, sizeof buf));
    KLY_EXPECT(h.type == 8 && h.size == 2 && memcmp(buf, "ok", 2) == 0);
    /* A tail beyond head (a scribbled counter) is dropped too. */
    atomic_store(&r->tail, atomic_load(&r->head) + 100);
    KLY_EXPECT(!ed_ring_recv(r, &h, buf, sizeof buf));
    KLY_EXPECT(ed_ring_send(r, 9, "x", 1));
    KLY_EXPECT(ed_ring_recv(r, &h, buf, sizeof buf) && h.type == 9);
    kly_free(r);
}

/* ED_MSG_VALUE comes from another process: payloads without both strings
 * terminated inside the message are refused, never read past. */
KLY_TEST(editor_ipc_value_message_is_validated) {
    uint8_t m[64];
    uint64_t guid = 0x1122334455667788ull, g = 0;
    const char *comp = NULL, *text = NULL;
    memcpy(m, &guid, 8);
    memcpy(m + 8, "Health\0hp 3\0", 12);
    KLY_EXPECT(ed_msg_value_parse(m, 20, &g, &comp, &text));
    KLY_EXPECT_EQ_U64(g, guid);
    KLY_EXPECT_STR(comp, "Health");
    KLY_EXPECT_STR(text, "hp 3");
    /* Truncated anywhere: no guid, no component terminator, no text. */
    for (uint32_t size = 0; size < 20; size++) KLY_EXPECT(!ed_msg_value_parse(m, size, &g, &comp, &text));
    /* Unterminated text right at the end of the message. */
    uint8_t n[24];
    memcpy(n, &guid, 8);
    memcpy(n + 8, "Health\0abcdefghi", 16);
    KLY_EXPECT(!ed_msg_value_parse(n, sizeof n, &g, &comp, &text));
    /* An empty component name is not a component. */
    memcpy(m + 8, "\0text\0", 6);
    KLY_EXPECT(!ed_msg_value_parse(m, 14, &g, &comp, &text));
    /* Empty text is fine. */
    memcpy(m + 8, "Health\0\0", 8);
    KLY_EXPECT(ed_msg_value_parse(m, 16, &g, &comp, &text) && text[0] == 0);
}
