/* A game launcher with its game module compiled in (no zig on the player's
 * machine). Built like klyto-player: add it to the `apps` list in build.zig,
 *
 *   .{ "jac", .{"apps/jac/main.c"} },
 *
 * and build with `zig build -Doptimize=ReleaseFast`. It opens the project
 * folder named on the command line (default: "game" in the working
 * directory) and plays it in a window until the window closes. */

// [static-module]
/* The module's source, compiled into this executable. KLY_MODULE_STATIC
 * makes KLY_MODULE_USES share the engine's component ids instead of
 * defining the module's own. */
#define KLY_MODULE_STATIC
#include "../../../examples/jac/src/jac_game/jac_game.c"

/* The name must match the `module` line in project.kproj. */
static const KlyStaticModule game_modules[] = {
    { "jac_game", kly_module_load, kly_module_unload },
};
// [/static-module]

#include "kly/audio.h"
#include "kly/platform.h"
#include "kly/thread.h"

#include <stdio.h>

int main(int argc, char **argv) {
    const char *project = argc > 1 ? argv[1] : "game";

    // [window]
    KlyPlatform *platform = kly_platform_create(&(KlyPlatformDesc){ .app_name = "jac" });
    KlyWindow *window = platform ? kly_window_create(platform, &(KlyWindowDesc){
                                                         .title = "Jac's First Session", .vulkan = true,
                                                         .resizable = true, .high_dpi = true })
                                 : NULL;
    if (!window) {
        fprintf(stderr, "jac: no window\n");
        kly_platform_destroy(platform);
        return 1;
    }
    // [/window]

    // [runtime]
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){
        .project_path = project,
        .renderer = true, .audio = true, .ui = true, .window = window,
        .assets = true, .cook_assets = true, /* what klyto-player does: cook what is stale */
        .static_modules = game_modules, .static_module_count = KLY_ARRAY_COUNT(game_modules) });
    if (!rt) {
        kly_window_destroy(window);
        kly_platform_destroy(platform);
        return 1;
    }
    KlyAudio *mixer = kly_runtime_audio(rt);
    KlyAudioDevice *audio = mixer ? kly_platform_audio_open(platform, kly_audio_sample_rate(mixer),
                                                            kly_audio_channels(mixer), kly_audio_device_callback, mixer)
                                  : NULL;
    if (kly_runtime_new_game(rt) == KLY_ENTITY_NULL) fprintf(stderr, "jac: could not start a new game\n");
    // [/runtime]

    // [loop]
    bool quit = false;
    uint64_t last = kly_time_ns(); // determinism: frame pacing only; ticks are fixed
    while (!quit) {
        kly_platform_pump(platform);
        KlyEvent ev;
        while (kly_platform_poll_event(platform, &ev)) {
            if (ev.type == KLY_EVENT_QUIT || ev.type == KLY_EVENT_WINDOW_CLOSE) quit = true;
            if (ev.type == KLY_EVENT_WINDOW_FOCUS_LOST) kly_input_release_all(kly_runtime_input(rt));
            kly_runtime_feed_event(rt, &ev);
        }
        uint64_t now = kly_time_ns(); // determinism: frame pacing only
        kly_runtime_frame(rt, (double)(now - last) * 1e-9);
        last = now;
        uint64_t min_ns = kly_runtime_frame_min_ns(rt); /* display.frame_cap */
        uint64_t spent = kly_time_ns() - now;            // determinism: frame pacing only
        if (min_ns > spent + 500000) kly_thread_sleep_ms((uint32_t)((min_ns - spent) / 1000000));
    }
    // [/loop]

    if (audio) kly_platform_audio_close(audio);
    kly_runtime_destroy(rt);
    kly_window_destroy(window);
    kly_platform_destroy(platform);
    return 0;
}
