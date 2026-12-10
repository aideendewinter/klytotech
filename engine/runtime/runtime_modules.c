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
    return kly_entity_alive(rt->ecs, e) || (e & KLY_ENTITY_PROVISIONAL) ? kly_entity_guid(rt->ecs, e) : 0;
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
        .celestial = kly_runtime_celestial, .celestial_date = kly_runtime_celestial_date,
        .celestial_state = kly_runtime_celestial_state, .tide = kly_runtime_tide,
    };
    rt_scripts_api_init(&rt->game_api);
    rt_water_api_init(&rt->game_api);
    rt_ui_api_init(&rt->game_api);
    rt_rebind_api_init(&rt->game_api);
    rt->game_api.char_set_look = kly_runtime_char_set_look;
    rt->game_api.char_copy_look = kly_runtime_char_copy_look;
    rt->game_api.char_creator = kly_runtime_char_creator;
    rt->game_api.char_set_expression = kly_runtime_char_set_expression;
    rt_sound_api_init(&rt->game_api);
    rt_slots_api_init(&rt->game_api);
}

const KlyGameApi *kly_runtime_game_api(const KlyRuntime *rt) { return &rt->game_api; }

/* ---- project modules ---- */

static uint32_t open_static(KlyRuntime *rt, const char *name) {
    for (uint32_t i = 0; i < rt->desc.static_module_count; ++i) {
        const KlyStaticModule *sm = &rt->desc.static_modules[i];
        if (sm->name && strcmp(sm->name, name) == 0)
            return kly_module_host_open_static(rt->modules, name, sm->load, sm->unload);
    }
    return 0;
}

/* The shared project build (kly_module_project_build_init): the same
 * command as the editor's, so its libraries and the zig cache are shared. */
static uint32_t build_and_open(KlyRuntime *rt, const char *name) {
    if (!rt->project_path) return 0;
    KlyProjectModuleBuild pb;
    if (!kly_module_project_build_init(&pb, rt->project_path, name, rt->desc.compiler, rt->desc.engine_include)) {
        kly_log_error("runtime: game module '%s' has no sources under src/", name);
        kly_module_project_build_free(&pb);
        return 0;
    }
    if (!pb.include[0]) kly_log_warn("runtime: no engine include directory for module builds (set KLY_INCLUDE_DIR)");
    uint32_t id = 0;
    if (rt->desc.hot_reload) {
        KlyHotReload *hr = kly_module_hot_reload_create(&(KlyHotReloadDesc){
            .host = rt->modules, .module_name = name, .build = pb.desc, .debounce_ns = 50ull * 1000 * 1000,
            .watch_extra = (const char *const *)pb.headers.data, .watch_extra_count = pb.headers.len,
            .project = rt->project_path, .engine_include = pb.include });
        id = kly_module_hot_reload_start(hr);
        if (id) kly_vec_push(&rt->hot_reloads, hr);
        else kly_module_hot_reload_destroy(hr);
    } else {
        uint32_t build_number = 1;
        KlyBuildResult br;
        if (kly_module_build(&pb.desc, &build_number, &br)) id = kly_module_host_open(rt->modules, name, kly_sb_cstr(&br.output_path));
        else kly_log_error("runtime: game module '%s' failed to build:\n%s", name, kly_sb_cstr(&br.output));
        kly_module_build_result_free(&br);
    }
    kly_module_project_build_free(&pb);
    return id;
}

/* A cooked build's prebuilt library: <module_dir>/<name>.so|.dll (written
 * into a path buffer by the caller). */
static void prebuilt_path(const KlyRuntime *rt, const char *name, KlyStrBuf *out) {
    if (rt->desc.module_dir) {
        kly_sb_append_c(out, rt->desc.module_dir);
    } else {
        kly_sb_append(out, kly_path_dirname(kly_str(rt->project_path)));
        if (out->len) kly_sb_append_char(out, '/');
        kly_sb_append_c(out, "modules");
    }
    kly_sb_appendf(out, "/%s%s", name, kly_module_lib_extension());
}

static uint32_t open_prebuilt(KlyRuntime *rt, const char *name) {
    KlyStrBuf path = { 0 };
    prebuilt_path(rt, name, &path);
    uint32_t id = 0;
    if (!kly_fs_exists(kly_sb_cstr(&path))) {
        kly_log_error("runtime: game module '%s': %s is missing from this build", name, kly_sb_cstr(&path));
        rt->modules_missing++;
    } else {
        id = kly_module_host_open(rt->modules, name, kly_sb_cstr(&path));
        if (!id) {
            kly_log_error("runtime: game module '%s': %s did not load", name, kly_sb_cstr(&path));
            rt->modules_missing++;
        }
    }
    kly_sb_free(&path);
    return id;
}

static bool prebuilt_exists(const KlyRuntime *rt, const char *name) {
    KlyStrBuf path = { 0 };
    prebuilt_path(rt, name, &path);
    bool ok = kly_fs_exists(kly_sb_cstr(&path));
    kly_sb_free(&path);
    return ok;
}

static bool load_one(KlyRuntime *rt, const char *name) {
    if (kly_module_host_find(rt->modules, name)) return true;
    uint32_t id = open_static(rt, name);
    if (!id && rt->desc.cooked) return open_prebuilt(rt, name) != 0;
    if (!id && rt->desc.build_modules) id = build_and_open(rt, name);
    if (!id) kly_log_warn("runtime: game module '%s' is not running", name);
    return id != 0;
}

/* The listed modules, then the scripts module (scripts/, kly/script.h)
 * when the project has scripts or a static one is given. */
uint32_t kly_runtime_load_project_modules(KlyRuntime *rt) {
    uint32_t running = 0;
    bool scripts_listed = false;
    for (uint32_t i = 0; i < kly_project_module_count(rt->project); ++i) {
        const char *name = kly_project_module(rt->project, i);
        scripts_listed |= strcmp(name, KLY_SCRIPTS_MODULE) == 0;
        running += load_one(rt, name);
    }
    bool static_scripts = false;
    for (uint32_t i = 0; i < rt->desc.static_module_count; ++i)
        static_scripts |= rt->desc.static_modules[i].name && strcmp(rt->desc.static_modules[i].name, KLY_SCRIPTS_MODULE) == 0;
    if (!scripts_listed && (static_scripts || (rt->desc.build_modules && kly_module_project_has_scripts(rt->project_path)) ||
                            (rt->desc.cooked && prebuilt_exists(rt, KLY_SCRIPTS_MODULE))))
        running += load_one(rt, KLY_SCRIPTS_MODULE);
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
