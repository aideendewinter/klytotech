/* Private Xvfb servers for the windowed tests that kill their display
 * (Linux only): started on a display number of their own, so a test can
 * kill one and start another on the same display. */
#ifndef KLY_TEST_XVFB_FIXTURE_H
#define KLY_TEST_XVFB_FIXTURE_H

#if defined(__linux__)
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static inline bool xvfb_env_on(const char *name) {
    const char *v = getenv(name);
    return v && v[0] && strcmp(v, "0") != 0;
}

/* Starts Xvfb on `want` (":N"; NULL picks one from the pid) and waits until
 * it is ready (-displayfd). Returns its pid and writes the display it
 * serves, or -1 (*spawn_failed when Xvfb isn't installed). */
static inline pid_t xvfb_start(const char *want, char *display, size_t display_size, bool *spawn_failed) {
    if (spawn_failed) *spawn_failed = false;
    char pick[16];
    if (!want) {
        /* -displayfd alone scans, and gives up nowhere when /tmp/.X11-unix
         * is read-only */
        snprintf(pick, sizeof pick, ":%d", 100 + (int)(getpid() % 400));
        want = pick;
    }
    int fds[2];
    if (pipe(fds) != 0) return -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addclose(&fa, fds[0]); /* first: it may be fd 3 */
    posix_spawn_file_actions_adddup2(&fa, fds[1], 3);
    char *argv[] = { "Xvfb", (char *)want, "-displayfd", "3", "-nolisten", "tcp", "-screen", "0", "640x480x24", NULL };
    pid_t server;
    int spawned = posix_spawnp(&server, "Xvfb", &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (spawned != 0) {
        close(fds[0]);
        if (spawn_failed) *spawn_failed = true;
        return -1;
    }
    char num[16] = { 0 };
    size_t got = 0;
    while (got < sizeof num - 1) {
        ssize_t r = read(fds[0], num + got, 1);
        if (r <= 0 || num[got] == '\n') break;
        got++;
    }
    close(fds[0]);
    num[got] = 0;
    if (!got) {
        kill(server, SIGKILL);
        waitpid(server, NULL, 0);
        return -1;
    }
    snprintf(display, display_size, ":%s", num);
    return server;
}

static inline void xvfb_kill(pid_t server) {
    if (server <= 0) return;
    if (kill(server, 0) == 0) kill(server, SIGKILL);
    waitpid(server, NULL, 0);
}
#endif

#endif
