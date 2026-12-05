/* Settings and profiling from a launcher of your own (an executable that
 * links the engine, see ship/package). Game modules can't do this: they
 * reach the runtime only through KlyGameApi, which has no settings calls. */
#include "kly/rhi.h"
#include "kly/runtime.h"
#include "kly/settings.h"

#include <stdio.h>

// [preset]
/* A preset for the first start: only when the player has no settings.user
 * yet (the runtime has loaded it, if there is one, by now). */
static void first_start_preset(KlyRuntime *rt, bool has_user_file) {
    KlySettings *s = kly_runtime_settings(rt);
    if (!has_user_file) kly_settings_apply_preset(s, "medium");
    printf("preset: %s\n", kly_preset_name(kly_settings_preset(s)));
}
// [/preset]

// [save]
/* klyto-player never writes settings.user: what the player changed in the
 * options screen is lost at exit unless the launcher saves it. */
static void save_settings(KlyRuntime *rt, const char *project) {
    char path[1024];
    snprintf(path, sizeof path, "%s/settings.user", project);
    kly_settings_save_user(kly_runtime_settings(rt), path);
}
// [/save]

// [gpu]
/* GPU time per render-graph pass of the last completed frame: every pass
 * runs inside a timing scope named after it. */
static void print_gpu_passes(KlyRuntime *rt) {
    KlyRhi *rhi = kly_runtime_rhi(rt);
    if (!rhi) return;
    KlyGpuScope scopes[256];
    uint32_t n = kly_rhi_gpu_scopes(rhi, scopes, 256);
    double total = 0;
    for (uint32_t i = 0; i < n && i < 256; ++i) {
        printf("%*s%-32s %7.3f ms\n", (int)scopes[i].depth * 2, "", scopes[i].name, scopes[i].ms);
        if (scopes[i].depth == 0) total += scopes[i].ms;
    }
    printf("total %.3f ms\n", total);
}
// [/gpu]

// [stats]
static void print_stats(KlyRuntime *rt) {
    KlyRuntimeRenderStats r = kly_runtime_render_stats(rt);
    KlyStreamStats st = kly_stream_stats(kly_runtime_streamer(rt));
    printf("zones on GPU %u, HLOD nodes loaded %u, skinned meshes %u (far %u), shaders compiling %u\n", r.gpu_zones,
           r.hlod_loaded, r.skinned, r.skinned_far, r.shaders_compiling);
    printf("zones resident %u of %u wanted, reads in flight %u\n", st.resident_zones, st.desired_zones, st.inflight);
}
// [/stats]

/* Keeps the file a complete translation unit with no unused functions. */
void ship_performance_example(KlyRuntime *rt, const char *project, bool has_user_file);
void ship_performance_example(KlyRuntime *rt, const char *project, bool has_user_file) {
    first_start_preset(rt, has_user_file);
    print_gpu_passes(rt);
    print_stats(rt);
    save_settings(rt, project);
}
