/* klyto-player: the command line around a runtime. apps/player/main.c only
 * forwards argc/argv here, so the editor's play mode and tests can drive
 * the same code. */
#include "runtime_internal.h"

#include <stdio.h>

typedef struct PlayerArgs {
    const char *project;
    bool headless;
    uint64_t ticks;
    bool ticks_set;
    uint32_t workers;
    const char *record, *replay, *load, *save;
    bool verify, bench, quiet;
} PlayerArgs;

static void usage(void) {
    fprintf(stderr,
            "usage: klyto-player [PROJECT] [--headless] [--ticks N] [--workers N]\n"
            "                    [--record FILE | --replay FILE [--verify]] [--load SAVE] [--save SAVE]\n"
            "                    [--bench] [--quiet]\n"
            "  A replay must start like its recording did: a new game, or the same --load.\n");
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

static int run(const PlayerArgs *a) {
    KlyPlatform *platform = NULL;
    KlyWindow *window = NULL;
    if (!a->headless) {
        platform = kly_platform_create(&(KlyPlatformDesc){ .app_name = "klyto-player" });
        window = platform ? kly_window_create(platform, &(KlyWindowDesc){ .title = "Klytotech", .vulkan = true,
                                                                           .resizable = true, .high_dpi = true })
                          : NULL;
        if (!window) {
            fprintf(stderr, "klyto-player: no window; use --headless\n");
            kly_platform_destroy(platform);
            return 1;
        }
    }
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){
        .project_path = a->project, .workers = a->workers, .renderer = !a->headless, .audio = !a->headless,
        .window = window });
    if (!rt) {
        kly_window_destroy(window);
        kly_platform_destroy(platform);
        return 1;
    }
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
            while (kly_platform_poll_event(platform, &ev)) {
                if (ev.type == KLY_EVENT_QUIT || ev.type == KLY_EVENT_WINDOW_CLOSE) quit = true;
                if (ev.type == KLY_EVENT_WINDOW_FOCUS_LOST) kly_input_release_all(kly_runtime_input(rt));
                kly_runtime_feed_event(rt, &ev);
            }
            uint64_t now = kly_time_ns(); // determinism: frame pacing only
            ticks += kly_runtime_frame(rt, (double)(now - last) * 1e-9);
            last = now;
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
            status = 2;
        } else if (a->verify && !a->quiet) {
            printf("replay verified: %llu ticks\n", (unsigned long long)res.verified);
        }
        kly_runtime_replay_stop(rt);
    }
    if (a->save && !status && !kly_runtime_save(rt, a->save)) status = 1;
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

int kly_player_main(int argc, char **argv) {
    PlayerArgs a;
    if (!parse_args(argc, argv, &a)) {
        usage();
        return 1;
    }
    if (a.quiet) kly_log_set_level(KLY_LOG_WARN);
    return run(&a);
}
