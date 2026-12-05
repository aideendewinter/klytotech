/* `klyto-editor --self-test WORK_DIR`: checks an installed editor end to end,
 * headless (no window, no GPU), using only what the install ships: the
 * bundled Zig, slangc, headers, players, example and starter content.
 *
 *   1. finds the toolchain, headers, players, licences, example and packs
 *      next to the executable (not through $ZIG or PATH)
 *   2. opens the example (copied into WORK_DIR/projects), cooks its assets
 *      and compiles its scripts with the bundled Zig
 *   3. plays it in the Play child for a few ticks
 *   4. builds the game for this system from the editor (Build Game)
 *   5. runs the built game headless and compares its state digest with the
 *      source project's after the same ticks
 *   6. makes a new project from a template with every starter pack, adds a
 *      script to an entity and compiles it
 *
 * Prints one line per step and exits 0 when everything passed. M6's
 * fresh-machine checks and tools/dist/smoke-test.sh run it. */
#include "kly/editor.h"
#include "kly/editor_modules.h"
#include "kly/editor_play.h"
#include "kly/fs.h"
#include "kly/gamebuild.h"
#include "kly/module.h"
#include "kly/runtime.h"

#include <stdio.h>
#include <string.h>

#define TICKS 60

int self_test(const char *work);

static int g_failed;

static void step(bool ok, const char *what, const char *detail) {
    printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", what, detail && detail[0] ? ": " : "", detail ? detail : "");
    fflush(stdout);
    if (!ok) g_failed++;
}

static void frames(KlyEditor *ed, int n) {
    for (int i = 0; i < n; i++) kly_editor_frame(ed, 1.0f / 60.0f, 1280, 800);
}

static bool compile_wait(KlyEditor *ed, char *why, size_t cap) {
    for (int i = 0; i < 600 && kly_editor_modules_busy(ed); i++) {
        kly_editor_modules_wait(ed, 1000);
        frames(ed, 1);
    }
    uint32_t errors = 0;
    kly_editor_problem_count(ed, &errors);
    snprintf(why, cap, "%u error%s", errors, errors == 1 ? "" : "s");
    return !kly_editor_modules_busy(ed) && errors == 0;
}

static bool ticked(const KlyEditor *ed) {
    KlyPlayState s = kly_editor_play_state(ed);
    return (s == KLY_PLAY_RUNNING && kly_editor_play_ticks(ed) >= TICKS) || s == KLY_PLAY_FAILED || s == KLY_PLAY_CRASHED ||
           s == KLY_PLAY_STOPPED;
}

static void install_paths(void) {
    char p[1024], q[1024];
    printf("klyto-editor %s\n", kly_version());
    bool zig = kly_module_find_zig(p, sizeof p);
    step(zig && kly_module_install_path(
#if defined(_WIN32)
                    "toolchain/zig/zig.exe",
#else
                    "toolchain/zig/zig",
#endif
                    false, q, sizeof q) && strcmp(p, q) == 0,
         "bundled zig", p);
    bool slangc = kly_module_find_slangc(p, sizeof p);
    step(slangc, "bundled slangc", p);
    step(kly_module_find_include(p, sizeof p), "engine headers", p);
    for (int t = 0; t < KLY_BUILD_TARGET_COUNT; t++) {
        KlyStrBuf s = { 0 };
        bool ok = kly_game_build_find_player((KlyBuildTarget)t, &s);
        char what[64];
        snprintf(what, sizeof what, "player for %s", kly_build_target_name((KlyBuildTarget)t));
        step(ok, what, kly_sb_cstr(&s));
        kly_sb_free(&s);
    }
    KlyStrBuf s = { 0 };
    step(kly_game_build_find_licenses(&s), "game licences", kly_sb_cstr(&s));
    kly_sb_free(&s);
    step(kly_module_install_path("share/klytotech/character", true, p, sizeof p), "character base", p);
    step(kly_module_install_path("share/klytotech/blender/blend_export.py", false, p, sizeof p), "Blender export script", p);
}

int self_test(const char *work) {
    char cfg[1024], projects[1024], builds[1024], why[512];
    snprintf(cfg, sizeof cfg, "%s/config", work);
    snprintf(projects, sizeof projects, "%s/projects", work);
    snprintf(builds, sizeof builds, "%s/builds", work);
    kly_fs_remove_tree(work);
    kly_fs_mkdirs(work);
    install_paths();

    KlyEditor *ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = cfg, .projects_dir = projects });
    if (!ed) {
        step(false, "editor", "can't create a headless editor");
        return 1;
    }
    step(kly_editor_example_dir(ed) != NULL, "example", kly_editor_example_dir(ed));
    uint32_t packs = kly_editor_pack_count(ed);
    snprintf(why, sizeof why, "%u", packs);
    step(packs > 0, "starter packs", why);

    /* the example: open, cook, compile, play */
    bool opened = kly_editor_open_example(ed);
    step(opened, "open the example", kly_editor_project_root(ed));
    char root[1024] = "";
    if (opened) {
        snprintf(root, sizeof root, "%s", kly_editor_project_root(ed));
        frames(ed, 2);
        kly_editor_assets_wait(ed);
        step(compile_wait(ed, why, sizeof why), "compile the example's scripts", why);
        bool started = kly_editor_play_start(ed);
        bool ran = started && kly_editor_play_wait(ed, ticked, 180000) && kly_editor_play_state(ed) == KLY_PLAY_RUNNING;
        snprintf(why, sizeof why, "%llu ticks %s%s", (unsigned long long)kly_editor_play_ticks(ed), kly_editor_play_error(ed),
                 kly_editor_play_crash_report(ed));
        step(ran, "play the example", why);
        kly_editor_play_stop(ed);
        frames(ed, 2);
    }

    /* build the game for this system */
    char exe[1100] = "";
    if (opened) {
        kly_editor_set_game_build_settings(ed, &(KlyEditorGameBuildSettings){ .target = kly_build_target_host(),
                                                                              .config = KLY_BUILD_RELEASE, .output_dir = builds });
        bool started = kly_editor_build_game(ed);
        for (int i = 0; started && i < 1800 && !kly_editor_game_build_wait(ed, 1000); i++) frames(ed, 1);
        frames(ed, 1);
        KlyEditorGameBuildStatus s = kly_editor_game_build_status(ed);
        bool ok = started && s.state == KLY_EDITOR_GAME_BUILD_SUCCEEDED && kly_fs_exists(s.executable);
        if (ok) snprintf(exe, sizeof exe, "%s", s.executable);
        step(ok, "build the game", ok ? exe : s.log);
    }

    /* a new project from a template with the starter content and a script */
    bool made = kly_editor_new_project(ed, "SelfTest", projects, KLY_EDITOR_TEMPLATE_THIRD_PERSON);
    step(made, "new project from a template", kly_editor_project_root(ed));
    if (made) {
        int files = 0;
        bool all = true;
        for (uint32_t i = 0; i < packs; i++) {
            KlyEditorPack p;
            kly_editor_pack(ed, i, &p);
            int n = kly_editor_add_pack(ed, p.id, why, sizeof why);
            all = all && n > 0;
            files += n > 0 ? n : 0;
        }
        snprintf(why, sizeof why, "%d files", files);
        step(all, "add the starter content", why);
        kly_editor_assets_wait(ed);
        KlyEntity e = kly_editor_create_entity(ed, "Scripted", (KlyVec3){ 0, 1, 0 });
        why[0] = 0;
        bool script = kly_editor_new_script(ed, "SelfTestScript", e, why, sizeof why);
        step(script, "new script", why);
        if (script) step(compile_wait(ed, why, sizeof why), "compile the script", why);
        step(kly_editor_save_all(ed), "save the project", NULL);
    }
    kly_editor_destroy(ed);

    /* the built game against the source project */
    if (exe[0]) {
        KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                               .assets = true, .cook_assets = true, .build_modules = true });
        char want[64] = "";
        if (rt && kly_runtime_new_game(rt)) {
            kly_runtime_run_ticks(rt, TICKS);
            KlyStateDigest d = { 0 };
            kly_runtime_digest(rt, KLY_DIGEST_PORTABLE, &d);
            snprintf(want, sizeof want, "digest %d %016llx", TICKS, (unsigned long long)d.hash);
            kly_digest_free(&d);
        }
        if (rt) kly_runtime_destroy(rt);
        char ticks[16];
        snprintf(ticks, sizeof ticks, "%d", TICKS);
        const char *argv[] = { exe, "--headless", "--ticks", ticks, "--digest", "--quiet", NULL };
        KlyStrBuf o = { 0 };
        int code = -1;
        bool ran = kly_module_run_process(argv, &o, &code) && code == 0;
        bool same = want[0] && strstr(kly_sb_cstr(&o), want) != NULL;
        snprintf(why, sizeof why, "want \"%s\", got \"%.200s\"", want, kly_sb_cstr(&o));
        step(ran && same, "the built game matches the project", why);
        kly_sb_free(&o);
    }
    printf(g_failed ? "self-test: %d check(s) failed\n" : "self-test passed\n", g_failed);
    return g_failed ? 1 : 0;
}
