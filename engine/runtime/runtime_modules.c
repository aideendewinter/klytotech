/* Game modules from the project: the module list in project.kproj is built
 * with zig cc (or opened from KlyRuntimeDesc.static_modules), loaded into
 * the runtime's ECS and hot-reloaded at frame boundaries; the KlyGameApi
 * table they reach the runtime through. */
#include "kly/timeline.h"

#include "runtime_internal.h"

#include <stdlib.h>

/* ---- the game API ---- */

static uint64_t api_tick(const KlyRuntime *rt) { return rt->tick; }
static float api_dt(const KlyRuntime *rt) { return rt->dt; }

static uint32_t action(const KlyRuntime *rt, const char *name) {
    return name ? kly_input_map_find(rt->input_map, name) : KLY_ACTION_NONE;
}
static float api_action_value(const KlyRuntime *rt, const char *name) {
    uint32_t a = action(rt, name);
    return a != KLY_ACTION_NONE ? kly_input_value(rt->input, a) : 0.0f;
}
static bool api_action_down(const KlyRuntime *rt, const char *name) {
    uint32_t a = action(rt, name);
    return a != KLY_ACTION_NONE && kly_input_down(rt->input, a);
}
static bool api_action_pressed(const KlyRuntime *rt, const char *name) {
    uint32_t a = action(rt, name);
    return a != KLY_ACTION_NONE && kly_input_pressed(rt->input, a);
}

static KlyEntity api_entity_by_guid(const KlyRuntime *rt, uint64_t guid) { return kly_entity_by_guid(rt->ecs, guid); }
static uint64_t api_entity_guid(const KlyRuntime *rt, KlyEntity e) {
    return kly_entity_alive(rt->ecs, e) ? kly_entity_guid(rt->ecs, e) : 0;
}

static bool api_entity_world_pos(const KlyRuntime *rt, KlyEntity e, KlyWorld **world, KlyDVec3 *out) {
    KlyWorld *w;
    KlyGlobalPos g;
    if (!kly_runtime_entity_global(rt, e, &w, &g)) return false;
    if (world) *world = w;
    if (out) *out = kly_world_pos_to_d(w, g);
    return true;
}

static KlyWorld *api_world(const KlyRuntime *rt, const char *key) { return key ? kly_project_world(rt->project, key) : NULL; }
static const char *api_world_key(const KlyWorld *w) { return w ? kly_world_key(w) : NULL; }

static bool api_zone_point(const KlyRuntime *rt, KlyZoneKey zone, KlyVec3 local, KlyWorld **world, KlyGlobalPos *out) {
    KlyWorld *w = NULL;
    KlyZoneKey k = kly_project_zone_resolve(rt->project, zone, &w);
    if (!k || !w) return false;
    if (world) *world = w;
    if (out) *out = kly_world_pos_normalize(w, kly_world_zone_to_global(w, kly_world_zone_anchor(w, k), local));
    return true;
}

static KlyShift api_world_shift(KlyRuntime *rt, KlyEntity e, const KlyShiftDesc *desc) {
    return desc ? kly_shift_begin(rt->shifts, e, desc) : 0;
}
static KlyShiftState api_shift_state(const KlyRuntime *rt, KlyShift s) { return kly_shift_state(rt->shifts, s); }

static uint64_t api_asset(const KlyRuntime *rt, const char *path) {
    return rt->assets && path ? kly_assets_find(rt->assets, path) : 0;
}

static bool api_animator_set(KlyRuntime *rt, KlyEntity e, const char *param, float value) {
    if (!kly_animator_set(rt->ecs, e, param, value)) {
        /* parameters fill in at the animator's first tick: initialise now */
        KlyAnim *a = kly_runtime_anim(rt);
        if (!a || !kly_animator_init(a, e)) return false;
        return kly_animator_set(rt->ecs, e, param, value);
    }
    return true;
}
static bool api_animator_get(const KlyRuntime *rt, KlyEntity e, const char *param, float *out) {
    return kly_animator_get(rt->ecs, e, param, out);
}
static void api_view_follow_camera(KlyRuntime *rt, uint32_t view, const char *name) {
    kly_runtime_view_follow_camera(rt, view, name);
}
static bool api_director_play(KlyRuntime *rt, KlyEntity e) {
    return kly_runtime_timeline(rt) && kly_director_play(kly_runtime_timeline(rt), e);
}
static bool api_director_skip(KlyRuntime *rt, KlyEntity e) {
    return kly_runtime_timeline(rt) && kly_director_skip(kly_runtime_timeline(rt), e);
}
static bool api_timeline_signal(const KlyRuntime *rt, uint32_t i, const char **name, KlyEntity *director) {
    KlyTimelineSystem *tl = kly_runtime_timeline(rt);
    uint32_t n = 0;
    const KlyTimelineEvent *ev = tl ? kly_timeline_events(tl, &n) : NULL;
    if (i >= n) return false;
    if (name) *name = ev[i].name;
    if (director) *director = ev[i].director;
    return true;
}

void rt_game_api_init(KlyRuntime *rt) {
    rt->game_api = (KlyGameApi){
        .size = sizeof(KlyGameApi), .version = KLY_GAME_API_VERSION, .rt = rt,
        .tick = api_tick, .dt = api_dt,
        .action_value = api_action_value, .action_down = api_action_down, .action_pressed = api_action_pressed,
        .entity_by_guid = api_entity_by_guid, .entity_guid = api_entity_guid, .entity_world_pos = api_entity_world_pos,
        .world = api_world, .world_key = api_world_key, .zone_point = api_zone_point,
        .world_shift = api_world_shift, .shift_state = api_shift_state, .asset = api_asset,
        .animator_set = api_animator_set, .animator_get = api_animator_get, .view_follow_camera = api_view_follow_camera,
        .director_play = api_director_play, .director_skip = api_director_skip, .timeline_signal = api_timeline_signal,
        .view_camera_rot = kly_runtime_view_camera_rot,
    };
}

const KlyGameApi *kly_runtime_game_api(const KlyRuntime *rt) { return &rt->game_api; }

/* ---- project modules ---- */

static int str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Sources of a module: src/<name>/ *.c sorted, else src/<name>.c. Headers in
 * src/<name>/ are watched too. */
static bool module_sources(const char *project, const char *name, KlyArgv *sources, KlyArgv *headers) {
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/src/%s", project, name);
    KlyPathList names = { 0 };
    if (kly_fs_is_dir(kly_sb_cstr(&dir)) && kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, n, &names) {
            KlyStr ext = kly_path_extension(kly_str(*n));
            if (!kly_str_eq_c(ext, "c") && !kly_str_eq_c(ext, "h")) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, kly_sb_cstr(&dir), *n);
            kly_vec_push(kly_str_eq_c(ext, "c") ? sources : headers, kly_strdup(kly_sb_cstr(&p)));
            kly_sb_free(&p);
        }
    }
    kly_fs_list_free(&names);
    if (!sources->len) {
        kly_sb_clear(&dir);
        kly_sb_appendf(&dir, "%s/src/%s.c", project, name);
        if (kly_fs_exists(kly_sb_cstr(&dir))) kly_vec_push(sources, kly_strdup(kly_sb_cstr(&dir)));
    }
    kly_sb_free(&dir);
    if (sources->len > 1) qsort(sources->data, sources->len, sizeof(char *), str_cmp);
    if (headers->len > 1) qsort(headers->data, headers->len, sizeof(char *), str_cmp);
    return sources->len > 0;
}

static const char *engine_include(const KlyRuntime *rt) {
    if (rt->desc.engine_include) return rt->desc.engine_include;
    const char *env = getenv("KLY_INCLUDE_DIR");
    return env && *env ? env : NULL;
}

static const char *compiler_path(const KlyRuntime *rt) {
    if (rt->desc.compiler) return rt->desc.compiler;
    const char *env = getenv("ZIG");
    return env && *env ? env : NULL; /* NULL: "zig" on PATH */
}

static uint32_t open_static(KlyRuntime *rt, const char *name) {
    for (uint32_t i = 0; i < rt->desc.static_module_count; ++i) {
        const KlyStaticModule *sm = &rt->desc.static_modules[i];
        if (sm->name && strcmp(sm->name, name) == 0)
            return kly_module_host_open_static(rt->modules, name, sm->load, sm->unload);
    }
    return 0;
}

static uint32_t build_and_open(KlyRuntime *rt, const char *name) {
    if (!rt->project_path) return 0;
    KlyArgv sources = { 0 }, headers = { 0 };
    if (!module_sources(rt->project_path, name, &sources, &headers)) {
        kly_log_error("runtime: game module '%s' has no sources under src/", name);
        kly_module_argv_free(&sources);
        kly_module_argv_free(&headers);
        return 0;
    }
    KlyStrBuf out = { 0 }, src = { 0 };
    kly_sb_appendf(&out, "%s/.klyto/bin", rt->project_path);
    kly_sb_appendf(&src, "%s/src", rt->project_path);
    const char *inc = engine_include(rt);
    const char *incs[2] = { kly_sb_cstr(&src), inc };
    if (!inc) kly_log_warn("runtime: no engine include directory for module builds (set KLY_INCLUDE_DIR)");
    KlyBuildDesc bd = { .compiler = KLY_COMPILER_ZIG_CC, .compiler_path = compiler_path(rt), .name = name,
                        .out_dir = kly_sb_cstr(&out), .sources = (const char *const *)sources.data,
                        .source_count = sources.len, .include_dirs = incs, .include_dir_count = inc ? 2 : 1,
                        .debug = true };
    uint32_t id = 0;
    if (rt->desc.hot_reload) {
        KlyHotReload *hr = kly_module_hot_reload_create(&(KlyHotReloadDesc){
            .host = rt->modules, .module_name = name, .build = bd, .debounce_ns = 50ull * 1000 * 1000,
            .watch_extra = (const char *const *)headers.data, .watch_extra_count = headers.len });
        id = kly_module_hot_reload_start(hr);
        if (id) kly_vec_push(&rt->hot_reloads, hr);
        else kly_module_hot_reload_destroy(hr);
    } else {
        uint32_t build_number = 1;
        KlyBuildResult br;
        if (kly_module_build(&bd, &build_number, &br)) id = kly_module_host_open(rt->modules, name, kly_sb_cstr(&br.output_path));
        else kly_log_error("runtime: game module '%s' failed to build:\n%s", name, kly_sb_cstr(&br.output));
        kly_module_build_result_free(&br);
    }
    kly_sb_free(&out);
    kly_sb_free(&src);
    kly_module_argv_free(&sources);
    kly_module_argv_free(&headers);
    return id;
}

uint32_t kly_runtime_load_project_modules(KlyRuntime *rt) {
    uint32_t running = 0;
    for (uint32_t i = 0; i < kly_project_module_count(rt->project); ++i) {
        const char *name = kly_project_module(rt->project, i);
        if (kly_module_host_find(rt->modules, name)) {
            running++;
            continue;
        }
        uint32_t id = open_static(rt, name);
        if (!id && rt->desc.build_modules) id = build_and_open(rt, name);
        if (id) running++;
        else kly_log_warn("runtime: game module '%s' is not running", name);
    }
    return running;
}

uint32_t kly_runtime_module(const KlyRuntime *rt, const char *name) { return kly_module_host_find(rt->modules, name); }

uint32_t kly_runtime_poll_modules(KlyRuntime *rt) {
    uint64_t now = kly_time_ns(); // determinism: hot-reload debounce, a development tool outside the simulation
    kly_vec_foreach(KlyHotReload *, hr, &rt->hot_reloads) kly_module_hot_reload_poll(*hr, now);
    return kly_module_host_apply_pending(rt->modules);
}

void rt_modules_fini(KlyRuntime *rt) {
    for (uint32_t i = rt->hot_reloads.len; i-- > 0;) kly_module_hot_reload_destroy(rt->hot_reloads.data[i]);
    kly_vec_free(&rt->hot_reloads);
}
