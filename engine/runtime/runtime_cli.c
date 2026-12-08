/* klyto-player: the command line around a runtime. apps/player/main.c only
 * forwards argc/argv here, so the editor's play mode and tests can drive
 * the same code. */
#include "runtime_internal.h"

#include "kly/fs.h"
#include "kly/gamebuild.h"
#include "kly/kdl.h"
#include "kly/platform.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct PlayerArgs {
    const char *project;
    bool headless;
    uint64_t ticks;
    bool ticks_set;
    uint32_t workers;
    const char *record, *replay, *load, *save;
    bool verify, bench, quiet, digest;
    bool modules, hot_reload, no_ui, tick_while_lost;
    bool cooked;               /* project is a cooked build's data folder (kly/gamebuild.h) */
    const char *settings_path; /* NULL: <project>/settings.user */
    const char *save_dir;      /* save slots; NULL: <project>/.klyto/saves */
    const char *fonts[4];
    uint32_t font_count;
} PlayerArgs;

static void usage(void) {
    fprintf(stderr,
            "usage: klyto-player --version\n"
            "       klyto-player [PROJECT] [--headless] [--ticks N] [--workers N]\n"
            "                    [--record FILE | --replay FILE [--verify]] [--load SAVE] [--save SAVE]\n"
            "                    [--modules [--hot-reload]] [--no-ui] [--font FILE]... [--tick-while-lost]\n"
            "                    [--bench] [--quiet] [--digest]\n"
            "  PROJECT is a project folder or a cooked build's data folder (kly/gamebuild.h); without\n"
            "  one, the cooked build next to the executable (data/) runs, if there is one.\n"
            "  A replay must start like its recording did: a new game, or the same --load.\n"
            "  --modules builds the project's game modules and scripts/ with zig cc ($ZIG; engine headers from\n"
            "  $KLY_INCLUDE_DIR); --hot-reload rebuilds them when their sources change. The game UI\n"
            "  runs with a window; --font gives it font files (else the project's ui/fonts).\n"
            "  --tick-while-lost (or KLY_RECONNECT_TICK=1) keeps the game ticking while a lost display\n"
            "  reconnects (up to KLY_RECONNECT_SECONDS, default 30); otherwise it pauses.\n"
            "  --digest prints the simulation's portable state digest at the end (\"digest <tick> <hash>\").\n");
}

static bool parse_u64(const char *s, uint64_t *out) {
    char *end;
    unsigned long long v = strtoull(s, &end, 10);
    if (!*s || *end) return false;
    *out = v;
    return true;
}

static bool parse_args(int argc, char **argv, PlayerArgs *a) {
    memset(a, 0, sizeof *a);
    for (int i = 1; i < argc; ++i) {
        const char *s = argv[i];
        const char *next = i + 1 < argc ? argv[i + 1] : NULL;
        uint64_t v;
        if (strcmp(s, "--headless") == 0) a->headless = true;
        else if (strcmp(s, "--verify") == 0) a->verify = true;
        else if (strcmp(s, "--bench") == 0) a->bench = true;
        else if (strcmp(s, "--quiet") == 0) a->quiet = true;
        else if (strcmp(s, "--digest") == 0) a->digest = true;
        else if (strcmp(s, "--modules") == 0) a->modules = true;
        else if (strcmp(s, "--hot-reload") == 0) a->modules = a->hot_reload = true;
        else if (strcmp(s, "--no-ui") == 0) a->no_ui = true;
        else if (strcmp(s, "--tick-while-lost") == 0) a->tick_while_lost = true;
        else if (strcmp(s, "--font") == 0 && next && a->font_count < 4) a->fonts[a->font_count++] = next, ++i;
        else if (strcmp(s, "--ticks") == 0 && next && parse_u64(next, &v)) a->ticks = v, a->ticks_set = true, ++i;
        else if (strcmp(s, "--workers") == 0 && next && parse_u64(next, &v)) a->workers = v ? (uint32_t)v : KLY_RUNTIME_NO_THREADS, ++i;
        else if (strcmp(s, "--record") == 0 && next) a->record = next, ++i;
        else if (strcmp(s, "--replay") == 0 && next) a->replay = next, ++i;
        else if (strcmp(s, "--load") == 0 && next) a->load = next, ++i;
        else if (strcmp(s, "--save") == 0 && next) a->save = next, ++i;
        else if (s[0] != '-' && !a->project) a->project = s;
        else {
            fprintf(stderr, "klyto-player: bad argument \"%s\"\n", s);
            return false;
        }
    }
    if (a->record && a->replay) {
        fprintf(stderr, "klyto-player: --record and --replay are exclusive\n");
        return false;
    }
    if (a->verify && !a->replay) {
        fprintf(stderr, "klyto-player: --verify needs --replay\n");
        return false;
    }
    return true;
}

static const KlyWindowDesc g_window_desc = { .title = "Klytotech", .vulkan = true, .resizable = true, .high_dpi = true };

/* The display server went away (kly_platform_display_lost): while the
 * platform reconnects, for up to KLY_RECONNECT_SECONDS (default 30; 0 =
 * quit at once), the game stays paused (no ticks) or, with
 * kly_runtime_tick_while_lost, keeps ticking without a window
 * (kly_runtime_outage_frame); then it presents into a new window. NULL
 * when no display came back. *ticks counts the ticks run meanwhile. */
static KlyWindow *reconnect(KlyPlatform *platform, KlyRuntime *rt, KlyWindow *window, uint64_t *ticks) {
    kly_runtime_set_window(rt, NULL);
    kly_window_destroy(window);
    const char *env = getenv("KLY_RECONNECT_SECONDS");
    double limit = env && env[0] ? atof(env) : 30.0;
    bool tick = kly_runtime_tick_while_lost(rt);
    fprintf(stderr, "klyto-player: the display was lost; reconnecting (up to %.0f s, %s)\n", limit,
            tick ? "still ticking" : "paused");
    uint64_t start = kly_time_ns(); // determinism: waiting for a display only; ticks are fixed steps
    uint64_t last = start, last_try = 0;
    uint32_t step_ms = tick ? KLY_MAX(1u, (uint32_t)(kly_runtime_dt(rt) * 1000.0f)) : 250;
    for (;;) {
        uint64_t now = kly_time_ns(); // determinism: as above (frame pacing of the outage)
        if (tick) *ticks += kly_runtime_outage_frame(rt, (double)(now - last) * 1e-9);
        last = now;
        if (!last_try || now - last_try >= 250000000ull) {
            last_try = now;
            if (kly_platform_reconnect(platform)) break;
            if ((double)(now - start) * 1e-9 >= limit) return NULL;
        }
        kly_thread_sleep_ms(step_ms);
    }
    KlyWindow *w = kly_window_create(platform, &g_window_desc);
    if (w && kly_runtime_set_window(rt, w)) {
        fprintf(stderr, "klyto-player: reconnected\n");
        return w;
    }
    kly_window_destroy(w);
    return NULL;
}

static int run(const PlayerArgs *a) {
    KlyPlatform *platform = NULL;
    KlyWindow *window = NULL;
    if (!a->headless) {
        platform = kly_platform_create(&(KlyPlatformDesc){ .app_name = "klyto-player" });
        window = platform ? kly_window_create(platform, &g_window_desc) : NULL;
        if (!window) {
            fprintf(stderr, "klyto-player: no window; use --headless\n");
            kly_platform_destroy(platform);
            return 1;
        }
    }
    KlyRuntimeFont fonts[4] = { { 0 } };
    char *font_data[4] = { 0 };
    for (uint32_t i = 0; i < a->font_count; ++i) {
        size_t size = 0;
        font_data[i] = kly_fs_read(a->fonts[i], &size);
        if (!font_data[i]) fprintf(stderr, "klyto-player: can't read font %s\n", a->fonts[i]);
        fonts[i] = (KlyRuntimeFont){ font_data[i], font_data[i] ? size : 0, a->fonts[i] };
    }
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){
        .project_path = a->project, .workers = a->workers, .renderer = !a->headless, .audio = !a->headless,
        .assets = true, .cook_assets = true, /* source projects: cook what's stale before playing */
        .cooked = a->cooked,                  /* a cooked build: nothing cooked or built (ignored) */
        .window = window, .build_modules = a->modules, .hot_reload = a->hot_reload,
        .ui = !a->headless && !a->no_ui, .fonts = fonts, .font_count = a->font_count, .settings_path = a->settings_path,
        .save_dir = a->save_dir });
    for (uint32_t i = 0; i < a->font_count; ++i) kly_free(font_data[i]); /* the runtime copied them */
    if (!rt) {
        if (a->cooked && window) kly_platform_error_box("Can't start the game", "The game's data or code is damaged or incomplete. "
                                                         "Reinstall the game, or build it again.");
        kly_window_destroy(window);
        kly_platform_destroy(platform);
        return 1;
    }
    if (a->cooked && window && kly_project_name(kly_runtime_project(rt)))
        kly_window_set_title(window, kly_project_name(kly_runtime_project(rt)));
    KlyAudioDevice *audio = platform && kly_runtime_audio(rt)
                                ? kly_platform_audio_open(platform, kly_audio_sample_rate(kly_runtime_audio(rt)),
                                                          kly_audio_channels(kly_runtime_audio(rt)),
                                                          kly_audio_device_callback, kly_runtime_audio(rt))
                                : NULL;
    int status = 0;
    bool started = a->load ? kly_runtime_load(rt, a->load, NULL) : kly_runtime_new_game(rt) != KLY_ENTITY_NULL;
    if (!started) {
        fprintf(stderr, "klyto-player: could not start %s\n", a->load ? a->load : "a new game");
        status = 1;
    }
    if (!status && a->record && !kly_runtime_record_start(rt, a->record, KLY_DIGEST_ALL)) status = 1;
    if (!status && a->replay && !kly_runtime_replay_start(rt, a->replay, a->verify)) status = 1;
    const char *tick_env = getenv("KLY_RECONNECT_TICK");
    if (a->tick_while_lost || (tick_env && tick_env[0] && strcmp(tick_env, "0") != 0))
        kly_runtime_set_tick_while_lost(rt, true);

    uint64_t ticks = 0;
    uint64_t t0 = kly_time_ns(); // determinism: reporting only (--bench)
    if (!status && a->headless) {
        /* Replays run to the end of the recording unless --ticks says otherwise. */
        uint64_t limit = a->ticks_set ? a->ticks : a->replay ? UINT64_MAX : 600;
        while (ticks < limit && !(a->replay && !a->ticks_set && kly_runtime_replay_finished(rt))) {
            kly_runtime_tick(rt);
            ticks++;
        }
    } else if (!status) {
        bool quit = false;
        uint64_t last = kly_time_ns(); // determinism: frame pacing only; ticks are fixed
        while (!quit && !(a->ticks_set && kly_runtime_tick_index(rt) >= a->ticks) &&
               !(a->replay && kly_runtime_replay_finished(rt))) {
            kly_platform_pump(platform);
            KlyEvent ev;
            bool lost = false;
            while (kly_platform_poll_event(platform, &ev)) {
                if (ev.type == KLY_EVENT_QUIT && kly_platform_display_lost(platform)) lost = true;
                else if (ev.type == KLY_EVENT_QUIT || ev.type == KLY_EVENT_WINDOW_CLOSE) quit = true;
                if (ev.type == KLY_EVENT_WINDOW_FOCUS_LOST) kly_input_release_all(kly_runtime_input(rt));
                kly_runtime_feed_event(rt, &ev);
            }
            if (lost) {
                kly_input_release_all(kly_runtime_input(rt));
                window = reconnect(platform, rt, window, &ticks);
                if (!window) {
                    fprintf(stderr, "klyto-player: no display came back; quitting\n");
                    break;
                }
                last = kly_time_ns(); // determinism: frame pacing only (the pause isn't game time)
                continue;
            }
            uint64_t now = kly_time_ns(); // determinism: frame pacing only
            ticks += kly_runtime_frame(rt, (double)(now - last) * 1e-9);
            last = now;
            /* display.frame_cap: sleep out the rest of the frame */
            uint64_t min_ns = kly_runtime_frame_min_ns(rt);
            uint64_t spent = kly_time_ns() - now; // determinism: frame pacing only
            if (min_ns > spent + 500000) kly_thread_sleep_ms((uint32_t)((min_ns - spent) / 1000000));
        }
    }
    uint64_t t1 = kly_time_ns(); // determinism: reporting only (--bench)

    if (a->record && !status && !kly_runtime_record_stop(rt)) status = 1;
    if (a->replay && !status) {
        KlyReplayResult res;
        kly_runtime_replay_result(rt, &res);
        if (a->verify && res.diverged) {
            fprintf(stderr, "klyto-player: replay diverged at tick %llu: %s of entity %016llx (expected %016llx, got %016llx)\n",
                    (unsigned long long)res.tick, res.component, (unsigned long long)res.guid,
                    (unsigned long long)res.expected, (unsigned long long)res.actual);
            status = KLY_PLAYER_EXIT_DIVERGED;
        } else if (a->verify && !a->quiet) {
            printf("replay verified: %llu ticks\n", (unsigned long long)res.verified);
        }
        kly_runtime_replay_stop(rt);
    }
    if (a->save && !status && !kly_runtime_save(rt, a->save)) status = 1;
    if (a->digest && !status) {
        KlyStateDigest d = { 0 };
        kly_runtime_digest(rt, KLY_DIGEST_PORTABLE, &d);
        printf("digest %llu %016llx\n", (unsigned long long)kly_runtime_tick_index(rt), (unsigned long long)d.hash);
        kly_digest_free(&d);
    }
    if (a->bench && ticks)
        printf("%llu ticks, %.3f ms per tick\n", (unsigned long long)ticks, (double)(t1 - t0) / 1e6 / (double)ticks);
    else if (!a->quiet && !status)
        printf("%llu ticks\n", (unsigned long long)kly_runtime_tick_index(rt));
    if (audio) kly_platform_audio_close(audio);
    kly_runtime_destroy(rt);
    kly_window_destroy(window);
    kly_platform_destroy(platform);
    return status;
}

/* A cooked build's settings.user (and its save slots' folder, "saves"):
 * `file` in the user's config folder, under the game's name (build.kdl),
 * never next to the game, whose folder may not be writable (Program Files,
 * a read-only image). "" (none kept) when there is no config folder. */
static void cooked_settings_path(const char *data_dir, const char *file, KlyStrBuf *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyStrBuf p = { 0 };
    kly_path_join(&p, data_dir, KLY_GAME_BUILD_MANIFEST);
    const char *name = NULL;
    if (kly_kdl_parse_file(&d, kly_sb_cstr(&p))) name = kly_kdl_as_str(kly_kdl_get_prop(kly_kdl_child(&d.root, "game"), "name"), NULL);
    char base[1024];
    if (name && name[0] && kly_platform_user_folder(KLY_USER_FOLDER_CONFIG, base, sizeof base)) {
        kly_sb_appendf(out, "%s/%s/%s", base, name, file);
    }
    kly_sb_free(&p);
    kly_kdl_free(&d);
}

int kly_player_main(int argc, char **argv) {
    PlayerArgs a;
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        printf("klyto-player %s\n", kly_version());
        return 0;
    }
    if (!parse_args(argc, argv, &a)) {
        usage();
        return 1;
    }
    if (a.quiet) kly_log_set_level(KLY_LOG_WARN);
    /* A cooked build: named, or next to the executable when no project is. */
    KlyStrBuf data = { 0 };
    if (a.project && kly_game_build_is_cooked(a.project)) a.cooked = true;
    else if (!a.project && kly_game_build_find_data(&data)) a.project = kly_sb_cstr(&data), a.cooked = true;
    if (a.cooked) {
        KlyStrBuf why = { 0 };
        int bad = 0;
        if (a.modules) {
            kly_sb_append_c(&why, "--modules and --hot-reload need a source project: a cooked build's modules are prebuilt");
            bad = KLY_PLAYER_EXIT_ERROR;
        } else if (!kly_game_build_check(a.project, &why)) {
            bad = KLY_PLAYER_EXIT_BROKEN_BUILD;
        }
        if (bad) {
            fprintf(stderr, "klyto-player: %s\n", kly_sb_cstr(&why));
            if (!a.headless) kly_platform_error_box("Can't start the game", kly_sb_cstr(&why));
            kly_sb_free(&why);
            kly_sb_free(&data);
            return bad;
        }
        kly_sb_free(&why);
    }
    KlyStrBuf settings = { 0 }, saves = { 0 };
    if (a.cooked) {
        cooked_settings_path(a.project, "settings.user", &settings);
        a.settings_path = kly_sb_cstr(&settings);
        /* save slots beside them; "" (none kept) when there is no config folder */
        cooked_settings_path(a.project, "saves", &saves);
        a.save_dir = kly_sb_cstr(&saves);
    }
    int status = run(&a);
    kly_sb_free(&settings);
    kly_sb_free(&saves);
    kly_sb_free(&data);
    return status;
}
