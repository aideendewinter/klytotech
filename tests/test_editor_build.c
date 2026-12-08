/* The editor's Build Game panel (kly_editor_build_game): the build runs in
 * a child process, here this test executable run again with the filter
 * "build_child_entry" ($KLY_BUILD_ARGS holds klyto-build's arguments). The
 * example built for this system runs headless and ends on the source
 * project's digest; a compile error ends in the Problems panel. Players
 * and licences come from build.zig (--players=, --licenses=). */
#include "test_editor_util.h"
#include "runtime_fixtures.h"
#include "kly/editor_kui.h"
#include "kly/editor_modules.h"
#include "kly/char_build.h"
#include "kly/gamebuild.h"
#include "kly/module.h"

#include <stdlib.h>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

KLY_TEST(build_child_entry) {
    const char *env = getenv("KLY_BUILD_ARGS");
    if (!env) return; /* not a child */
    char *copy = kly_strdup(env);
    char *argv[32] = { "klyto-build" };
    int argc = 1;
    for (char *s = copy; s && *s && argc < 31;) {
        char *nl = strchr(s, '\n');
        if (nl) *nl = 0;
        argv[argc++] = s;
        s = nl ? nl + 1 : NULL;
    }
    kly_char_build_register_game_build_step(); /* as the editor's --build-game */
    int code = kly_game_build_main(argc, argv);
    fflush(stdout);
    fflush(stderr);
    _exit(code);
}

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

static bool have_zig(void) {
    const char *z = getenv("ZIG"), *p = getenv("KLY_PLAYERS_DIR"), *l = getenv("KLY_LICENSES_DIR");
    return z && *z && kly_fs_exists(z) && p && *p && l && *l; /* players: build.zig's --players= */
}

static void build_editor(EdT *t, const char *name) {
    static char exe[1024];
    static const char *args[1] = { "build_child_entry" };
    KlyEditorDesc d;
    memset(&d, 0, sizeof d);
    edt_init_desc(t, name, 1280, 800, false, &d);
    KLY_CHECK(kly_editor_self_exe(exe, sizeof exe));
    d.build_child_exe = exe;
    d.build_child_args = args;
    d.build_child_arg_count = 1;
    t->ed = kly_editor_create(&d);
}

/* Waits for the build, drawing the panel meanwhile (at most 20 minutes). */
static KlyEditorGameBuildStatus wait_build(EdT *t) {
    for (int i = 0; i < 1200 && !kly_editor_game_build_wait(t->ed, 1000); i++) edt_frames(t, 1);
    edt_frames(t, 1);
    KlyEditorGameBuildStatus s = kly_editor_game_build_status(t->ed);
    return s;
}

KLY_TEST_SLOW(editor_builds_the_example_and_the_game_matches_the_source) {
    if (!have_zig()) {
        fprintf(stderr, "    skip: no zig (ZIG) or no players (--players=, --licenses=)\n");
        return;
    }
    use_engine_headers();
    char root[512], out[600];
    rf_copy_example(rf_dir("edbuild-jac", root, sizeof root));
    snprintf(out, sizeof out, "%s/../edbuild-out", root);
    EdT t;
    build_editor(&t, "edbuild");
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.build_game"));
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Build Game"));
    kly_editor_set_game_build_settings(t.ed, &(KlyEditorGameBuildSettings){ .target = kly_build_target_host(),
                                                                            .config = KLY_BUILD_RELEASE, .output_dir = out });
    edt_frames(&t, 2);
    KlyEditorRect r;
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Target", &r));
    KLY_REQUIRE(kly_editor_build_game(t.ed));
    KLY_EXPECT(kly_editor_game_build_status(t.ed).state == KLY_EDITOR_GAME_BUILD_RUNNING);
    KLY_EXPECT(!kly_editor_build_game(t.ed)); /* one at a time */
    KlyEditorGameBuildStatus s = wait_build(&t);
    if (s.state != KLY_EDITOR_GAME_BUILD_SUCCEEDED) fprintf(stderr, "    build log:\n%s\n", s.log);
    KLY_REQUIRE(s.state == KLY_EDITOR_GAME_BUILD_SUCCEEDED);
    KLY_EXPECT(s.progress == 1.0f);
    KLY_EXPECT_EQ_INT(s.errors, 0);
    KLY_EXPECT(kly_fs_exists(s.executable));
    KLY_EXPECT(strstr(s.log, "Cooking") != NULL);
    KLY_EXPECT(kly_editor_ui_find(t.ed, KUI_ICON_FOLDER "  Open Output Folder", &r));
    KLY_EXPECT(kly_editor_ui_find(t.ed, KUI_ICON_PLAY "  Run", &r));
    /* the settings are the project's */
    char settings[700];
    snprintf(settings, sizeof settings, "%s/.klyto/gamebuild.kdl", root);
    KLY_EXPECT(kly_fs_exists(settings));
    char exe[1100];
    snprintf(exe, sizeof exe, "%s", s.executable);
    edt_fini(&t);

    /* the built game, headless, against the source project */
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .assets = true, .cook_assets = true, .build_modules = true });
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_new_game(rt));
    kly_runtime_run_ticks(rt, 60);
    KlyStateDigest d = { 0 };
    kly_runtime_digest(rt, KLY_DIGEST_PORTABLE, &d);
    char want[64];
    snprintf(want, sizeof want, "digest 60 %016llx", (unsigned long long)d.hash);
    kly_digest_free(&d);
    kly_runtime_destroy(rt);
    const char *argv[] = { exe, "--headless", "--ticks", "60", "--digest", "--quiet", NULL };
    KlyStrBuf o = { 0 };
    int code = -1;
    KLY_EXPECT(kly_module_run_process(argv, &o, &code));
    if (!strstr(kly_sb_cstr(&o), want)) fprintf(stderr, "    want \"%s\", got:\n%s\n", want, kly_sb_cstr(&o));
    KLY_EXPECT_EQ_INT(code, 0);
    KLY_EXPECT(strstr(kly_sb_cstr(&o), want) != NULL);
    kly_sb_free(&o);
}

KLY_TEST_SLOW(editor_build_errors_go_to_problems) {
    if (!have_zig()) {
        fprintf(stderr, "    skip: no zig (ZIG) or no players (--players=, --licenses=)\n");
        return;
    }
    use_engine_headers();
    char root[512];
    rf_line_project(rf_dir("edbuild-bad", root, sizeof root));
    rf_write(root, "scripts/broken.c", "#include \"kly/script.h\"\nint broken(void) { return missing_name; }\n");
    EdT t;
    build_editor(&t, "edbuild-bad-ed");
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    uint32_t before = 0;
    kly_editor_problem_count(t.ed, &before);
    KLY_REQUIRE(kly_editor_build_game(t.ed));
    KlyEditorGameBuildStatus s = wait_build(&t);
    KLY_EXPECT(s.state == KLY_EDITOR_GAME_BUILD_FAILED);
    KLY_EXPECT(s.errors > 0);
    KLY_EXPECT(s.executable[0] == 0);
    uint32_t after = 0;
    kly_editor_problem_count(t.ed, &after);
    KLY_EXPECT(after >= before + s.errors);
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Problems"));
    KLY_EXPECT(strstr(s.log, "broken.c:2") != NULL);
    edt_fini(&t);
}

/* Cancel: the build stops, the panel says Cancelled (not an error count)
 * and the status says so. */
KLY_TEST(editor_build_cancel_says_cancelled) {
    if (!have_zig()) {
        fprintf(stderr, "    skip: no zig (ZIG) or no players (--players=, --licenses=)\n");
        return;
    }
    use_engine_headers();
    char root[512], out[600];
    rf_copy_example(rf_dir("edbuild-cancel", root, sizeof root));
    snprintf(out, sizeof out, "%s/../edbuild-cancel-out", root);
    EdT t;
    build_editor(&t, "edbuild_cancel");
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_run_command(t.ed, "file.build_game"));
    kly_editor_set_game_build_settings(t.ed, &(KlyEditorGameBuildSettings){ .target = kly_build_target_host(),
                                                                            .config = KLY_BUILD_RELEASE, .output_dir = out });
    KLY_REQUIRE(kly_editor_build_game(t.ed));
    edt_frames(&t, 2);
    kly_editor_game_build_cancel(t.ed);
    edt_frames(&t, 3);
    KlyEditorGameBuildStatus s = kly_editor_game_build_status(t.ed);
    KLY_EXPECT(s.state == KLY_EDITOR_GAME_BUILD_FAILED);
    KLY_EXPECT(s.cancelled);
    KLY_EXPECT_EQ_INT(s.errors, 0);
    KLY_EXPECT_STR(s.stage, "Cancelled");
    KLY_EXPECT(kly_editor_ui_find(t.ed, "gamebuild.cancelled", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "gamebuild.errors", NULL));
    /* a new build clears it */
    KLY_REQUIRE(kly_editor_build_game(t.ed));
    KLY_EXPECT(!kly_editor_game_build_status(t.ed).cancelled);
    kly_editor_game_build_cancel(t.ed);
    edt_fini(&t);
}
