/* SDL3 backend in headless mode (offscreen video, dummy audio): runs in CI
 * with no display. */
#include "kly_test.h"
#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/thread.h"

#include <stdatomic.h>
#include <string.h>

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

/* Files dropped on a window (SDL_EVENT_DROP_FILE) arrive as events whose
 * path the platform holds until the queue is drained. */
KLY_TEST(platform_dropped_files) {
    KlyPlatform *p = headless();
    KLY_REQUIRE(p);
    kly_platform_push_drop(p, 7, "/some/where/model.glb", 120.0f, 80.5f);
    kly_platform_push_drop(p, 7, "C:/Users/a b/scene.blend", 3.0f, 4.0f);
    kly_platform_push_drop(p, 7, NULL, 0, 0); /* nothing */
    KlyEvent ev;
    uint32_t n = 0;
    while (kly_platform_poll_event(p, &ev)) {
        if (ev.type != KLY_EVENT_DROP_FILE) continue;
        const char *path = kly_platform_dropped_file(p, ev.drop.index);
        KLY_REQUIRE(path);
        KLY_EXPECT_EQ_INT(ev.window_id, 7);
        if (n == 0) {
            KLY_EXPECT_STR(path, "/some/where/model.glb");
            KLY_EXPECT_NEAR(ev.drop.x, 120.0, 1e-6);
            KLY_EXPECT_NEAR(ev.drop.y, 80.5, 1e-6);
        } else {
            KLY_EXPECT_STR(path, "C:/Users/a b/scene.blend");
        }
        n++;
    }
    KLY_EXPECT_EQ_INT(n, 2);
    KLY_EXPECT(kly_platform_dropped_file(p, 0) == NULL); /* freed with the drained queue */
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

static void dialog_answer(void *user, const char *const *paths, uint32_t count, const char *error) {
    (void)paths;
    (void)count;
    (void)error;
    (*(int *)user)++;
}

KLY_TEST(platform_user_folders_clipboard_and_dialog_requests) {
    char home[512];
    KLY_REQUIRE(kly_platform_user_folder(KLY_USER_FOLDER_HOME, home, sizeof home));
    KLY_EXPECT(home[0] != 0);
    KLY_EXPECT(strchr(home, '\\') == NULL);
    size_t n = strlen(home);
    KLY_EXPECT(n == 1 || home[n - 1] != '/');
    char docs[512];
    if (kly_platform_user_folder(KLY_USER_FOLDER_DOCUMENTS, docs, sizeof docs)) KLY_EXPECT(strchr(docs, '\\') == NULL);
    KLY_EXPECT(!kly_platform_user_folder(KLY_USER_FOLDER_HOME, NULL, 0));
    KlyPlatform *p = headless();
    KLY_REQUIRE(p);
    /* The offscreen driver has no clipboard of note; the calls must be safe. */
    kly_platform_clipboard_set(p, "klytotech");
    char *clip = kly_platform_clipboard_get(p);
    kly_free(clip);
    /* No arguments, no request (and no callback). */
    int calls = 0;
    KLY_EXPECT(!kly_platform_file_dialog(p, NULL, dialog_answer, &calls));
    KLY_EXPECT_EQ_INT(kly_platform_file_dialogs_pending(p), 0);
    kly_platform_pump(p);
    KLY_EXPECT_EQ_INT(calls, 0);
    kly_platform_destroy(p);
}

/* ---- the display connection's state machine (display_link.c) ----
 * What kly_platform_reconnect does for X11 and Wayland alike, with the
 * SDL steps replaced: one quit per loss, the dead connection closed once,
 * retries while no server answers (on the same driver), and live again. */
#include "../engine/platform/platform_internal.h"

typedef struct FakeVideo {
    int quits, inits, asks;
    bool answers, init_ok;
    char last_driver[32];
} FakeVideo;

static void fake_quit(void *user) { ((FakeVideo *)user)->quits++; }
static bool fake_answers(void *user, const char *driver) {
    FakeVideo *f = user;
    f->asks++;
    snprintf(f->last_driver, sizeof f->last_driver, "%s", driver);
    return f->answers;
}
static bool fake_init(void *user, const char *driver) {
    FakeVideo *f = user;
    f->inits++;
    snprintf(f->last_driver, sizeof f->last_driver, "%s", driver);
    return f->init_ok;
}

KLY_TEST(platform_display_link_state_machine) {
    const char *drivers[] = { "x11", "wayland" };
    for (int d = 0; d < 2; d++) {
        FakeVideo f = { 0 };
        DisplayLinkOps ops = { fake_quit, fake_answers, fake_init, &f };
        DisplayLink l;
        display_link_init(&l, drivers[d]);
        /* live: pumping reports nothing, reconnecting does nothing */
        KLY_EXPECT(!display_link_note(&l, false));
        KLY_EXPECT(display_link_reconnect(&l, false, &ops));
        KLY_EXPECT_EQ_INT(f.quits + f.inits + f.asks, 0);
        /* lost: one quit, however often pumped (and once the driver no longer says so) */
        KLY_EXPECT(display_link_note(&l, true));
        KLY_EXPECT(!display_link_note(&l, true));
        KLY_EXPECT(!display_link_note(&l, false));
        KLY_EXPECT_EQ_INT(l.state, DISPLAY_LINK_LOST);
        /* no server yet: the connection closed once, video not initialised */
        KLY_EXPECT(!display_link_reconnect(&l, true, &ops));
        KLY_EXPECT(!display_link_reconnect(&l, false, &ops));
        KLY_EXPECT_EQ_INT(l.state, DISPLAY_LINK_DOWN);
        KLY_EXPECT_EQ_INT(f.quits, 1);
        KLY_EXPECT_EQ_INT(f.asks, 2);
        KLY_EXPECT_EQ_INT(f.inits, 0);
        KLY_EXPECT_EQ_INT(l.attempts, 2);
        KLY_EXPECT(!display_link_note(&l, false)); /* down: still no second quit */
        /* a server answers but video fails to start: still down, tried on the same driver */
        f.answers = true;
        KLY_EXPECT(!display_link_reconnect(&l, false, &ops));
        KLY_EXPECT_EQ_INT(f.inits, 1);
        KLY_EXPECT_STR(f.last_driver, drivers[d]);
        KLY_EXPECT_EQ_INT(l.state, DISPLAY_LINK_DOWN);
        /* it starts: live again, the next loss reports its own quit */
        f.init_ok = true;
        KLY_EXPECT(display_link_reconnect(&l, false, &ops));
        KLY_EXPECT_EQ_INT(l.state, DISPLAY_LINK_LIVE);
        KLY_EXPECT_EQ_INT(l.reconnects, 1);
        KLY_EXPECT_EQ_INT(l.attempts, 0);
        KLY_EXPECT_EQ_INT(f.quits, 1);
        KLY_EXPECT(display_link_note(&l, true));
        /* a reconnect called before any pump noticed the loss: no quit for it */
        display_link_init(&l, drivers[d]);
        KLY_EXPECT(display_link_reconnect(&l, true, &ops));
        KLY_EXPECT_EQ_INT(f.quits, 2);
        KLY_EXPECT(!display_link_note(&l, false));
        f.init_ok = false;
        display_link_init(&l, drivers[d]);
        KLY_EXPECT(!display_link_reconnect(&l, true, &ops));
        KLY_EXPECT(!display_link_note(&l, false));
        KLY_EXPECT_EQ_INT(l.state, DISPLAY_LINK_DOWN);
    }
}

/* ---- windowed: a display server that goes away ----
 * Only when asked for (KLY_TEST_WINDOWED / KLY_TEST_REQUIRE_WINDOW), like the
 * other windowed tests. The test starts a private Xvfb, opens a window on
 * it in a child process and kills the server: Xlib would exit(1) there; the
 * platform reports the display lost and queues a quit. Then it reconnects
 * in the same process: no server answers at first, a new Xvfb on the same
 * display does, and a new window works there. */
#if defined(__linux__)
#include "xvfb_fixture.h"

/* Runs in a child of its own process group, which owns both servers (so a
 * killed one is reaped before the next takes its display). */
static void phase(const char *what) {
    static uint64_t last;
    uint64_t now = kly_time_ns();
    if (last) fprintf(stderr, "    lost-display: %s after %.0f ms\n", what, (double)(now - last) / 1e6);
    last = now;
}

static int lost_display_child(void) {
    setpgid(0, 0);
    char display[32];
    bool missing = false;
    pid_t server = xvfb_start(NULL, display, sizeof display, &missing);
    if (server < 0) return missing ? 100 : 101;
    phase("start");
    setenv("DISPLAY", display, 1);
    unsetenv("WAYLAND_DISPLAY");
    KlyPlatform *p = kly_platform_create(&(KlyPlatformDesc){ .app_name = "kly-test-lost" });
    if (!p || strcmp(kly_platform_video_driver(p), "x11") != 0) return 3;
    KlyWindow *w = kly_window_create(p, &(KlyWindowDesc){ .title = "lost display", .width = 160, .height = 120 });
    if (!w) return 4;
    for (int i = 0; i < 5; ++i) kly_platform_pump(p);
    if (kly_platform_display_lost(p)) return 5;
    xvfb_kill(server);
    phase("killed");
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
    phase("lost");
    if (!kly_platform_display_lost(p) || !quit) return 6;
    if (kly_window_set_mode(w, KLY_WINDOW_FULLSCREEN_BORDERLESS)) return 7;
    if (kly_window_create(p, &(KlyWindowDesc){ .title = "too early" })) return 8;
    kly_window_destroy(w);
    /* nothing listens on the display: still lost, nothing pumped */
    if (kly_platform_reconnect(p) || !kly_platform_display_lost(p)) return 9;
    phase("no-server reconnect");
    kly_platform_pump(p);
    char again[32];
    pid_t server2 = xvfb_start(display, again, sizeof again, NULL);
    if (server2 < 0) return 10;
    bool back = false;
    for (int i = 0; i < 50 && !back; ++i) {
        back = kly_platform_reconnect(p);
        if (!back) usleep(20000);
    }
    phase("reconnected");
    int rc = 0;
    if (!back || kly_platform_display_lost(p)) rc = 11;
    KlyWindow *w2 = rc ? NULL : kly_window_create(p, &(KlyWindowDesc){ .title = "reconnected", .width = 200, .height = 100 });
    if (!rc && !w2) rc = 12;
    for (int i = 0; i < 10 && !rc; ++i) {
        kly_platform_pump(p);
        KlyEvent ev;
        while (kly_platform_poll_event(p, &ev))
            if (ev.type == KLY_EVENT_QUIT) rc = 13;
    }
    int32_t ww = 0, wh = 0;
    if (!rc) kly_window_size(w2, &ww, &wh);
    if (!rc && (ww != 200 || wh != 100)) rc = 14;
    if (!rc && kly_platform_display_lost(p)) rc = 15;
    kly_window_destroy(w2);
    kly_platform_destroy(p);
    /* and a platform made after one that lost its display starts live */
    if (!rc) {
        p = kly_platform_create(&(KlyPlatformDesc){ .app_name = "kly-test-after" });
        KlyWindow *w3 = p ? kly_window_create(p, &(KlyWindowDesc){ .title = "after", .width = 64, .height = 64 }) : NULL;
        if (!w3 || kly_platform_display_lost(p)) rc = 16;
        kly_window_destroy(w3);
        kly_platform_destroy(p);
    }
    xvfb_kill(server2);
    return rc;
}

KLY_TEST(platform_windowed_lost_x_server_is_survived) {
    if (!xvfb_env_on("KLY_TEST_WINDOWED") && !xvfb_env_on("KLY_TEST_REQUIRE_WINDOW")) return;
    pid_t child = fork();
    KLY_REQUIRE(child >= 0);
    if (child == 0) _exit(lost_display_child());
    int status = 0;
    waitpid(child, &status, 0);
    kill(-child, SIGKILL); /* servers a failed run left behind */
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (code == 100 && !xvfb_env_on("KLY_TEST_REQUIRE_WINDOW")) {
        fprintf(stderr, "    skip: Xvfb not found\n");
        return;
    }
    KLY_EXPECT_EQ_INT(code, 0);
}
#endif
