/* klyto-screenshots --set docs: the shots of docs/manual/ship/ (framed as docs/manual/images/WANTED-ship.md describes). */
#include "shots.h"
#include "kly/editor_play.h"
#include "kly/thread.h"

#include <stdio.h>
#include <stdlib.h>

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

const Shot docs_ship_shots[] = {
    { "ship-play-profiler", shot_play_profiler },
    { NULL, NULL },
};
