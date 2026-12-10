/* klyto-screenshots --set docs: the shots of docs/manual/ship/ (framed as docs/manual/images/WANTED-ship.md describes). */
#include "shots.h"
#include "kly/editor_play.h"
#include "kly/fs.h"
#include "kly/gamebuild.h"
#include "kly/mem.h"
#include "kly/thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

/* docs_walkthrough.c */
bool wt_editor(Ctx *c, Ed *e, const char *name, const char *world);

/* Play mode runs the game in a child process: this executable again
 * (KlyEditorDesc.play_child_exe unset), with KLY_PLAY_SHM naming the
 * session's shared memory. klyto-screenshots' main doesn't know
 * --play-child, so the child is caught here, before main, as klyto-editor's
 * main does it. */
__attribute__((constructor)) static void ship_play_child(void) {
    const char *shm = getenv("KLY_PLAY_SHM");
    if (shm && shm[0]) exit(kly_editor_play_child_main(shm));
}

/* Build Game runs the build in a child process too: this executable again
 * with "--build-game", klyto-build's arguments in $KLY_BUILD_ARGS (one per
 * line), caught here as klyto-editor's main catches --build-game. */
__attribute__((constructor)) static void ship_build_child(void) {
    const char *env = getenv("KLY_BUILD_ARGS");
    if (!env || !env[0]) return;
    char *copy = strdup(env);
    char *argv[40] = { "klyto-build" };
    int argc = 1;
    for (char *s = copy; s && *s && argc < 39;) {
        char *nl = strchr(s, '\n');
        if (nl) *nl = 0;
        argv[argc++] = s;
        s = nl ? nl + 1 : NULL;
    }
    int code = kly_game_build_main(argc, argv);
    fflush(stdout);
    fflush(stderr);
    exit(code);
}

static bool ship_running(const KlyEditor *ed) {
    KlyPlayState s = kly_editor_play_state(ed);
    return s == KLY_PLAY_RUNNING || s == KLY_PLAY_FAILED || s == KLY_PLAY_CRASHED;
}

/* The Play panel's profiler line and tick-time plot, two seconds into a
 * play session of the Entrance Hall (jac_game built by play mode). */
static void shot_play_profiler(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "ship-play", "Main")) return;
    kly_editor_show_panel(e.ed, "Play", true);
    editor_frames(&e, 2);
    if (!kly_editor_run_command(e.ed, "play.start")) kly_editor_play_start(e.ed);
    kly_editor_play_wait(e.ed, ship_running, 240000);
    if (kly_editor_play_state(e.ed) != KLY_PLAY_RUNNING) {
        fprintf(stderr, "klyto-screenshots: play mode: %s (%s)\n", kly_play_state_name(kly_editor_play_state(e.ed)),
                kly_editor_play_error(e.ed) ? kly_editor_play_error(e.ed) : "");
        c->failed++;
    }
    /* until the child has run a few seconds (the plot's 120 samples), at
     * the editor's pace; the child streams and cooks first */
    for (int i = 0; i < 20000 && kly_editor_play_state(e.ed) == KLY_PLAY_RUNNING && kly_editor_play_ticks(e.ed) < 300; ++i) {
        editor_frames(&e, 1);
        kly_thread_sleep_ms(10);
    }
    for (int i = 0; i < 150; ++i) {
        editor_frames(&e, 1);
        kly_thread_sleep_ms(16);
    }
    kly_editor_show_panel(e.ed, "Play", true);
    editor_capture(c, &e, "ship-play-profiler");
    kly_editor_play_stop(e.ed);
    editor_frames(&e, 4);
    editor_close(&e);
}

#if !defined(_WIN32)
static void ship_setenv(const char *name, const char *value) {
    if (!getenv(name)) setenv(name, value, 1);
}

/* What a build needs that an installed editor brings: the engine headers
 * (include/), a player and the licences. In a source checkout those are
 * `zig build install`'s (zig-out/bin/klyto-player, zig-out/share/klytotech/
 * licenses): the player is put where KLY_PLAYERS_DIR expects it. False when
 * they are missing. */
static bool ship_build_env(Ctx *c) {
    char cwd[1024], p[1300], dir[1300];
    if (!getcwd(cwd, sizeof cwd)) return false;
    snprintf(p, sizeof p, "%s/include", cwd);
    ship_setenv("KLY_INCLUDE_DIR", p);
    snprintf(p, sizeof p, "%s/zig-out/share/klytotech/licenses", cwd);
    if (kly_fs_is_dir(p)) ship_setenv("KLY_LICENSES_DIR", p);
    if (!getenv("KLY_PLAYERS_DIR")) {
        size_t n = 0;
        char *player = kly_fs_read("zig-out/bin/klyto-player", &n);
        if (!player) return false;
        snprintf(dir, sizeof dir, "%s-players", c->example);
        snprintf(p, sizeof p, "%s/%s", dir, kly_build_target_name(kly_build_target_host()));
        kly_fs_mkdirs(p);
        snprintf(p, sizeof p, "%s/%s/klyto-player", dir, kly_build_target_name(kly_build_target_host()));
        bool ok = kly_fs_write(p, player, n) && chmod(p, 0755) == 0;
        kly_free(player);
        if (!ok) return false;
        setenv("KLY_PLAYERS_DIR", dir, 1);
    }
    /* the log names the compiler: a link beside the example's copy stands in
     * for the zig of whoever runs the shots */
    const char *zig = getenv("ZIG");
    if (!zig || !getenv("KLY_LICENSES_DIR")) return false;
    snprintf(dir, sizeof dir, "%s-toolchain", c->example);
    kly_fs_mkdirs(dir);
    snprintf(p, sizeof p, "%s/zig", dir);
    if (!kly_fs_exists(p) && symlink(zig, p) != 0) return true;
    setenv("ZIG", p, 1);
    return true;
}
#endif

/* The Build Game panel (File > Build Game...) after a release build of
 * the example for this system: the progress bar full, Open Output Folder
 * and Run, the build log. */
static void shot_build_game(Ctx *c) {
    Ed e;
    if (!wt_editor(c, &e, "ship-build", "Main")) return;
    if (!kly_editor_run_command(e.ed, "file.build_game")) kly_editor_show_panel(e.ed, "Build Game", true);
    editor_frames(&e, 2);
    char out[1100];
    snprintf(out, sizeof out, "%s-builds", c->example);
    kly_editor_set_game_build_settings(e.ed, &(KlyEditorGameBuildSettings){
        .target = kly_build_target_host(), .config = KLY_BUILD_RELEASE, .output_dir = out });
    editor_frames(&e, 2);
    /* ship_build_env points ZIG at a link it removes below: restore the
     * caller's afterwards, or every later shot's scripts fail to build */
    const char *zig0 = getenv("ZIG");
    char zig_saved[1100] = "";
    if (zig0) snprintf(zig_saved, sizeof zig_saved, "%s", zig0);
    bool had_players = getenv("KLY_PLAYERS_DIR") != NULL; /* set below only when unset */
#if !defined(_WIN32)
    bool can_build = ship_build_env(c);
#else
    bool can_build = false;
#endif
    if (!can_build) {
        fprintf(stderr, "klyto-screenshots: ship-build-game: no player or licences (zig build install first), "
                        "or no ZIG: the panel is captured before a build\n");
    } else if (kly_editor_build_game(e.ed)) {
        for (int i = 0; i < 1200 && !kly_editor_game_build_wait(e.ed, 1000); i++) editor_frames(&e, 1);
        KlyEditorGameBuildStatus s = kly_editor_game_build_status(e.ed);
        if (s.state != KLY_EDITOR_GAME_BUILD_SUCCEEDED) {
            fprintf(stderr, "klyto-screenshots: ship-build-game: the build failed:\n%s\n", s.log ? s.log : "");
            c->failed++;
        }
    }
    kly_editor_show_panel(e.ed, "Build Game", true);
    editor_frames(&e, 30);
    editor_capture(c, &e, "ship-build-game");
    editor_close(&e);
    kly_fs_remove_tree(out);
    snprintf(out, sizeof out, "%s-players", c->example);
    kly_fs_remove_tree(out);
    snprintf(out, sizeof out, "%s-toolchain", c->example);
    kly_fs_remove_tree(out);
#if !defined(_WIN32)
    if (zig_saved[0]) setenv("ZIG", zig_saved, 1);
    else unsetenv("ZIG");
    if (!had_players) unsetenv("KLY_PLAYERS_DIR");
#endif
}

const Shot docs_ship_shots[] = {
    { "ship-play-profiler", shot_play_profiler },
    { "ship-build-game", shot_build_game },
    { NULL, NULL },
};
