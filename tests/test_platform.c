/* SDL3 backend in headless mode (offscreen video, dummy audio): runs in CI
 * with no display. */
#include "kly_test.h"
#include "kly/platform.h"
#include "kly/thread.h"

#include <stdatomic.h>

static KlyPlatform *headless(void) {
    KlyPlatform *p = kly_platform_create(&(KlyPlatformDesc){ .app_name = "kly-test", .headless = true });
    if (!p) kly_test_fail(__FILE__, __LINE__, "headless platform failed to start");
    return p;
}

KLY_TEST(platform_headless_init_once) {
    KlyPlatform *p = headless();
    KLY_REQUIRE(p);
    KLY_EXPECT(kly_platform_headless(p));
    KLY_EXPECT_STR(kly_platform_video_driver(p), "offscreen");
    KLY_EXPECT(kly_platform_create(NULL) == NULL); /* one per process */
    kly_platform_destroy(p);
    /* Re-initialising after shutdown works. */
    p = headless();
    KLY_REQUIRE(p);
    kly_platform_destroy(p);
}

KLY_TEST(platform_window_size_mode_and_events) {
    KlyPlatform *p = headless();
    KLY_REQUIRE(p);
    KlyWindow *w = kly_window_create(p, &(KlyWindowDesc){ .title = "test", .width = 640, .height = 360,
                                                           .resizable = true, .high_dpi = true });
    KLY_REQUIRE(w);
    int32_t ww, wh, pw, ph;
    kly_window_size(w, &ww, &wh);
    KLY_EXPECT_EQ_INT(ww, 640);
    KLY_EXPECT_EQ_INT(wh, 360);
    kly_window_pixel_size(w, &pw, &ph);
    KLY_EXPECT(pw >= 640 && ph >= 360);
    KLY_EXPECT(kly_window_display_scale(w) >= 1.0f);
    KLY_EXPECT(kly_window_id(w) != 0);

    KLY_EXPECT(kly_window_set_size(w, 800, 600));
    kly_window_size(w, &ww, &wh);
    KLY_EXPECT_EQ_INT(ww, 800);
    KLY_EXPECT_EQ_INT(wh, 600);
    bool saw_resize = false;
    kly_platform_pump(p);
    KlyEvent ev;
    while (kly_platform_poll_event(p, &ev))
        if (ev.type == KLY_EVENT_WINDOW_RESIZED && ev.window_id == kly_window_id(w))
            saw_resize = ev.window.w == 800 && ev.window.h == 600;
    KLY_EXPECT(saw_resize);

    KLY_EXPECT(kly_window_set_mode(w, KLY_WINDOW_FULLSCREEN_BORDERLESS));
    KLY_EXPECT_EQ_INT(kly_window_mode(w), KLY_WINDOW_FULLSCREEN_BORDERLESS);
    KLY_EXPECT(kly_window_set_mode(w, KLY_WINDOW_WINDOWED));
    KLY_EXPECT_EQ_INT(kly_window_mode(w), KLY_WINDOW_WINDOWED);

    kly_window_set_title(w, "renamed");
    KLY_EXPECT(kly_window_start_text_input(w));
    kly_window_set_text_input_area(w, 10, 10, 200, 20, 3);
    kly_window_stop_text_input(w);
    kly_window_hide(w);
    kly_window_show(w);
    kly_window_destroy(w);
    kly_platform_destroy(p);
}

KLY_TEST(platform_injected_events_feed_input) {
    KlyPlatform *p = headless();
    KLY_REQUIRE(p);
    KlyInputMap *m = kly_input_map_create();
    uint32_t jump = kly_input_map_add_action(m, "jump", KLY_ACTION_BUTTON);
    kly_input_map_bind(m, jump, &(KlyBinding){ .source = KLY_BIND_KEY, .code = KLY_KEY_SPACE });
    KlyInput *in = kly_input_create(m);

    KlyEvent down = { .type = KLY_EVENT_KEY_DOWN };
    down.key.key = KLY_KEY_SPACE;
    kly_platform_push_event(p, &down);
    KlyEvent text = { .type = KLY_EVENT_TEXT_INPUT };
    memcpy(text.text.text, "hi", 3);
    kly_platform_push_event(p, &text);
    kly_platform_pump(p); /* real events (if any) queue behind injected ones */

    KlyEvent ev;
    bool got_text = false;
    while (kly_platform_poll_event(p, &ev)) {
        if (ev.type == KLY_EVENT_TEXT_INPUT) got_text = strcmp(ev.text.text, "hi") == 0;
        kly_input_feed(in, &ev);
    }
    KLY_EXPECT(got_text);
    kly_input_tick(in);
    KLY_EXPECT(kly_input_pressed(in, jump));
    KLY_EXPECT(!kly_platform_poll_event(p, &ev));

    kly_input_destroy(in);
    kly_input_map_destroy(m);
    kly_platform_destroy(p);
}

typedef struct AudioProbe {
    _Atomic int calls;
    _Atomic int frames;
} AudioProbe;

static void probe_fn(void *user, float *out, uint32_t frames, uint32_t channels) {
    AudioProbe *pr = (AudioProbe *)user;
    memset(out, 0, sizeof(float) * frames * channels);
    atomic_fetch_add(&pr->calls, 1);
    atomic_fetch_add(&pr->frames, (int)frames);
}

KLY_TEST(platform_dummy_audio_device_pulls_frames) {
    KlyPlatform *p = headless();
    KLY_REQUIRE(p);
    AudioProbe pr = { 0 };
    KlyAudioDevice *dev = kly_platform_audio_open(p, 48000, 2, probe_fn, &pr);
    KLY_REQUIRE(dev);
    /* The dummy driver runs its own thread at roughly real time. */
    for (int i = 0; i < 200 && atomic_load(&pr.calls) == 0; ++i) kly_thread_sleep_ms(5);
    kly_platform_audio_close(dev);
    KLY_EXPECT(atomic_load(&pr.calls) > 0);
    KLY_EXPECT(atomic_load(&pr.frames) > 0);
    kly_platform_destroy(p);
}

KLY_TEST(platform_gamepads_and_vulkan_queries_are_safe) {
    KlyPlatform *p = headless();
    KLY_REQUIRE(p);
    KLY_EXPECT_EQ_INT(kly_platform_gamepad_count(p), 0);
    KLY_EXPECT_STR(kly_platform_gamepad_name(p, 1234), "");
    KLY_EXPECT(!kly_platform_gamepad_rumble(p, 1234, 1, 1, 10));
    /* The offscreen driver may or may not offer Vulkan (needs a loader);
     * either way the queries must not crash and must agree. */
    uint32_t n = 0;
    const char *const *ext = kly_platform_vulkan_instance_extensions(p, &n);
    KLY_EXPECT((ext == NULL) == (n == 0) || n == 0);
    kly_platform_destroy(p);
}

/* ---- windowed: a display server that goes away ----
 * Only when asked for (KLY_TEST_WINDOWED / KLY_TEST_REQUIRE_WINDOW), like the
 * other windowed tests. The test starts a private Xvfb, opens a window on
 * it in a child process and kills the server: Xlib would exit(1) there; the
 * platform reports the display lost, queues a quit and tears down. */
#if defined(__linux__)
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static bool env_on(const char *name) {
    const char *v = getenv(name);
    return v && v[0] && strcmp(v, "0") != 0;
}

static int lost_display_child(pid_t server, const char *display) {
    setenv("DISPLAY", display, 1);
    unsetenv("WAYLAND_DISPLAY");
    KlyPlatform *p = kly_platform_create(&(KlyPlatformDesc){ .app_name = "kly-test-lost" });
    if (!p || strcmp(kly_platform_video_driver(p), "x11") != 0) return 3;
    KlyWindow *w = kly_window_create(p, &(KlyWindowDesc){ .title = "lost display", .width = 160, .height = 120 });
    if (!w) return 4;
    for (int i = 0; i < 5; ++i) kly_platform_pump(p);
    if (kly_platform_display_lost(p)) return 5;
    kill(server, SIGKILL);
    waitpid(server, NULL, 0);
    bool quit = false;
    for (int i = 0; i < 200 && !quit; ++i) {
        kly_platform_pump(p);
        int32_t ww, wh;
        kly_window_size(w, &ww, &wh);
        kly_window_set_title(w, "still here"); /* no X calls once lost */
        KlyEvent ev;
        while (kly_platform_poll_event(p, &ev)) quit |= ev.type == KLY_EVENT_QUIT;
        if (!quit) usleep(10000);
    }
    if (!kly_platform_display_lost(p) || !quit) return 6;
    if (kly_window_set_mode(w, KLY_WINDOW_FULLSCREEN_BORDERLESS)) return 7;
    kly_window_destroy(w);
    kly_platform_destroy(p);
    return 0;
}

KLY_TEST(platform_windowed_lost_x_server_is_survived) {
    if (!env_on("KLY_TEST_WINDOWED") && !env_on("KLY_TEST_REQUIRE_WINDOW")) return;
    /* -displayfd: Xvfb writes the display number once it is ready */
    int fds[2];
    KLY_REQUIRE(pipe(fds) == 0);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addclose(&fa, fds[0]); /* first: it may be fd 3 */
    posix_spawn_file_actions_adddup2(&fa, fds[1], 3);
    char want[16];
    snprintf(want, sizeof want, ":%d", 100 + (int)(getpid() % 400)); /* -displayfd alone scans, and gives up
                                                                        * nowhere when /tmp/.X11-unix is read-only */
    char *argv[] = { "Xvfb", want, "-displayfd", "3", "-nolisten", "tcp", "-screen", "0", "640x480x24", NULL };
    pid_t server;
    int spawned = posix_spawnp(&server, "Xvfb", &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (spawned != 0) {
        close(fds[0]);
        if (env_on("KLY_TEST_REQUIRE_WINDOW")) kly_test_fail(__FILE__, __LINE__, "Xvfb not found");
        else fprintf(stderr, "    skip: Xvfb not found\n");
        return;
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
        kly_test_fail(__FILE__, __LINE__, "Xvfb did not start");
        return;
    }
    char display[32];
    snprintf(display, sizeof display, ":%s", num);
    pid_t child = fork();
    KLY_REQUIRE(child >= 0);
    if (child == 0) _exit(lost_display_child(server, display));
    int status = 0;
    waitpid(child, &status, 0);
    if (kill(server, 0) == 0) {
        kill(server, SIGKILL);
        waitpid(server, NULL, 0);
    }
    KLY_EXPECT(WIFEXITED(status));
    KLY_EXPECT_EQ_INT(WIFEXITED(status) ? WEXITSTATUS(status) : -1, 0);
}
#endif
