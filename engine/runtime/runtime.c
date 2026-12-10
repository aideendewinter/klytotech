/* Runtime lifecycle, the fixed-timestep loop, views and active-zone
 * tracking, physics worlds and rebasing, entity membership and the built-in
 * player controller. */
#include "runtime_internal.h"
#include "runtime_water.h"
#include "kly/agents.h"
#include "kly/audio.h"
#include "kly/camera.h"
#include "kly/char_anim.h"
#include "kly/gamebuild.h"
#include "kly/module.h"
#include "kly/portal.h"
#include "kly/prefab.h"
#include "kly/settings.h"
#include "kly/timeline.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

KLY_COMPONENT_IMPL(KlyPlayer, KLY_PLAYER_FIELDS)
KLY_TAG_IMPL(KlyDynamic)
KLY_COMPONENT_IMPL(KlyStaticMesh, KLY_STATIC_MESH_FIELDS)
KLY_COMPONENT_IMPL(KlyCamera, KLY_CAMERA_FIELDS)
KLY_COMPONENT_IMPL(KlyCameraFocus, KLY_CAMERA_FOCUS_FIELDS)
KLY_COMPONENT_IMPL(KlyEnvironment, KLY_ENVIRONMENT_FIELDS)
KLY_COMPONENT_IMPL(KlyLight, KLY_LIGHT_FIELDS)
KLY_COMPONENT_IMPL(KlyLightProbe, KLY_LIGHT_PROBE_FIELDS)
KLY_COMPONENT_IMPL(KlyPlayerStart, KLY_PLAYER_START_FIELDS)
KLY_COMPONENT_IMPL(KlyCameraRig, KLY_CAMERA_RIG_FIELDS)

/* Used when the project has no input.kdl. */
static const char default_input[] =
    "action \"move_x\" kind=\"axis\" {\n"
    "    key \"D\"; key \"A\" scale=-1.0; key \"Right\"; key \"Left\" scale=-1.0\n"
    "    gamepad-axis \"left_x\" deadzone=0.2\n"
    "}\n"
    "action \"move_z\" kind=\"axis\" {\n"
    "    key \"S\"; key \"W\" scale=-1.0; key \"Down\"; key \"Up\" scale=-1.0\n"
    "    gamepad-axis \"left_y\" deadzone=0.2\n"
    "}\n"
    "action \"move_y\" kind=\"axis\" {\n"
    "    key \"E\"; key \"Q\" scale=-1.0\n"
    "}\n"
    "action \"jump\" kind=\"button\" { key \"Space\"; gamepad-button \"south\" }\n";

/* ---- lookups ---- */

RtWorld *rt_world(const KlyRuntime *rt, const KlyWorld *w) {
    kly_vec_foreach(RtWorld *, rw, &rt->worlds) if ((*rw)->world == w) return *rw;
    return NULL;
}

RtWorld *rt_world_of_entity(const KlyRuntime *rt, KlyEntity world_entity) {
    if (!world_entity) return NULL;
    kly_vec_foreach(RtWorld *, rw, &rt->worlds) if ((*rw)->entity == world_entity) return *rw;
    return NULL;
}

bool rt_zone_of_entity(const KlyRuntime *rt, KlyEntity zone_entity, RtWorld **out_rw, KlyZoneRef *out_ref) {
    if (!zone_entity) return false;
    /* Zone entities carry (InWorld, w); fall back to asking every world. */
    RtWorld *rw = rt_world_of_entity(rt, kly_target(rt->ecs, zone_entity, KLY_ID(InWorld), 0));
    if (rw) {
        KlyZoneRef r = kly_world_zone_ref_of_entity(rw->world, zone_entity);
        if (r.world) {
            if (out_rw) *out_rw = rw;
            if (out_ref) *out_ref = r;
            return true;
        }
    }
    kly_vec_foreach(RtWorld *, it, &rt->worlds) {
        KlyZoneRef r = kly_world_zone_ref_of_entity((*it)->world, zone_entity);
        if (r.world) {
            if (out_rw) *out_rw = *it;
            if (out_ref) *out_ref = r;
            return true;
        }
    }
    return false;
}

const RtTileset *rt_tileset_find(const KlyRuntime *rt, const char *name) {
    if (!name) return NULL;
    kly_vec_foreach(RtTileset *, t, &rt->tilesets) if (strcmp((*t)->name, name) == 0) return *t;
    return NULL;
}

static RtView *view_at(KlyRuntime *rt, uint32_t i) { return i < KLY_RUNTIME_MAX_VIEWS ? &rt->views[i] : NULL; }

/* ---- accessors ---- */

KlyEcs *kly_runtime_ecs(const KlyRuntime *rt) { return rt->ecs; }
KlyProject *kly_runtime_project(const KlyRuntime *rt) { return rt->project; }
const char *kly_runtime_project_path(const KlyRuntime *rt) { return rt->project_path; }
KlyWorld *kly_runtime_world(const KlyRuntime *rt, const char *key) { return kly_project_world(rt->project, key); }
KlyStreamer *kly_runtime_streamer(const KlyRuntime *rt) { return rt->stream; }
KlySave *kly_runtime_save_state(const KlyRuntime *rt) { return rt->save; }
KlyAgents *kly_runtime_agents(const KlyRuntime *rt) { return rt->agents; }
KlySettings *kly_runtime_settings(const KlyRuntime *rt) { return rt->settings; }
KlyPhysics *kly_runtime_physics(const KlyRuntime *rt) { return rt->physics; }
KlyAssetDb *kly_runtime_assets(const KlyRuntime *rt) { return rt->assets; }
KlyAudio *kly_runtime_audio(const KlyRuntime *rt) { return rt->audio; }
KlyInputMap *kly_runtime_input_map(const KlyRuntime *rt) { return rt->input_map; }
KlyInput *kly_runtime_input(const KlyRuntime *rt) { return rt->input; }
KlyRenderer *kly_runtime_renderer(const KlyRuntime *rt) { return rt->render ? rt_render_renderer(rt->render) : NULL; }
KlyRhi *kly_runtime_rhi(const KlyRuntime *rt) { return rt->render ? rt_render_rhi(rt->render) : NULL; }
KlyModuleHost *kly_runtime_modules(const KlyRuntime *rt) { return rt->modules; }
KlyZoneGenRegistry *kly_runtime_zone_generators(const KlyRuntime *rt) { return rt->zonegen; }
KlyJobSystem *kly_runtime_jobs(const KlyRuntime *rt) { return rt->jobs; }
uint64_t kly_runtime_tick_index(const KlyRuntime *rt) { return rt->tick; }
double kly_runtime_time(const KlyRuntime *rt) { return (double)rt->tick / (double)rt->hz; }
float kly_runtime_dt(const KlyRuntime *rt) { return rt->dt; }
float kly_runtime_alpha(const KlyRuntime *rt) { return (float)(rt->accumulator * rt->hz); }

KlyPhysicsWorld *kly_runtime_physics_world(const KlyRuntime *rt, const KlyWorld *w) {
    RtWorld *rw = rt_world(rt, w);
    return rw ? rw->physics : NULL;
}

const KlyTileset *kly_runtime_tileset(const KlyRuntime *rt, const char *name) {
    const RtTileset *t = rt_tileset_find(rt, name);
    return t ? &t->ts : NULL;
}

KlyTileGrid *kly_runtime_tiles(const KlyRuntime *rt, const KlyWorld *w) {
    RtWorld *rw = rt_world(rt, w);
    return rw ? rw->tiles : NULL;
}

KlyTerrain *kly_runtime_terrain(const KlyRuntime *rt, const KlyWorld *w) {
    RtWorld *rw = rt_world(rt, w);
    return rw ? rw->terrain : NULL;
}

static KlyTerrain *terrain_of_world(void *user, KlyWorld *w) { return kly_runtime_terrain(user, w); }

uint32_t kly_runtime_load_module(KlyRuntime *rt, const char *name, const char *lib_path) {
    return kly_module_host_open(rt->modules, name, lib_path);
}

void kly_runtime_zone_override(KlyRuntime *rt, KlyZoneKey zone, const char *text) {
    kly_mutex_lock(&rt->override_lock);
    uint64_t old;
    if (kly_map_get(&rt->overrides, zone, &old)) {
        kly_free((char *)(uintptr_t)old);
        kly_map_remove(&rt->overrides, zone);
    }
    if (text) kly_map_set(&rt->overrides, zone, (uint64_t)(uintptr_t)kly_strdup(text));
    kly_mutex_unlock(&rt->override_lock);
    KlyWorld *w;
    KlyZoneKey k = kly_project_zone_resolve(rt->project, zone, &w);
    if (k && rt->stream) kly_stream_zone_changed(rt->stream, w, k);
}

/* ---- positions ---- */

bool kly_runtime_entity_global(const KlyRuntime *rt, KlyEntity e, KlyWorld **world, KlyGlobalPos *out) {
    if (!kly_entity_alive(rt->ecs, e)) return false;
    const KlyTransform *t = kly_get(rt->ecs, e, KlyTransform);
    KlyZoneRef ref;
    RtWorld *rw;
    if (!t || !rt_zone_of_entity(rt, kly_target(rt->ecs, e, KLY_ID(InZone), 0), &rw, &ref)) return false;
    if (world) *world = rw->world;
    if (out) *out = kly_world_zone_to_global(rw->world, ref.anchor, t->pos);
    return true;
}

/* ---- portals ---- */

static KlyPhysicsEcs *portal_physics(void *user, KlyWorld *w) {
    RtWorld *rw = rt_world(user, w);
    return rw ? rw->binding : NULL;
}

static void portal_crossed(void *user, const KlyPortalCrossing *c) { rt_cine_crossed(user, c); }

static bool portal_face(void *user, KlyAssetRef mesh, uint32_t face, KlyPortalFace *out) {
    KlyRuntime *rt = user;
    return kly_portal_resolve_face_assets(rt->assets, mesh, face, out);
}

/* ---- custom shift composites ----
 * A .kfx naming its own composite (`composite "ripple"`) uses ripple.slang
 * from the .kfx's directory, the project's shaders/, assets/ or
 * assets/shaders/ (the name may carry the extension or a relative path).
 * It is compiled with slangc ($KLY_SLANGC, else slangc on PATH) against the renderer's kly_shift module into
 * <project>/.klyto/shaders/<hash>.spv and the project's shipped cache
 * <project>/shaders/compiled/<hash>.spv (committed with the project, so
 * players never need slangc), reused while the source and the module are
 * unchanged, and registered with the renderer under its name. Effects are
 * compiled when they load (the first shift that uses them) and, with
 * KlyRuntimeDesc.cook_assets, at startup, where a composite that can't be
 * compiled (no slangc and no shipped SPIR-V, or a Slang error) fails the
 * cook. */

static const char *slangc_path(char *buf, size_t cap) {
    kly_module_find_slangc(buf, cap);
    return buf;
}

static bool find_composite(const KlyRuntime *rt, const char *name, const char *kfx_dir, KlyStrBuf *out) {
    const char *dirs[4] = { kfx_dir, "shaders", "assets", "assets/shaders" };
    bool has_ext = kly_str_eq(kly_path_extension(kly_str(name)), kly_str("slang"));
    for (int i = 0; i < 4; i++) {
        if (!dirs[i]) continue;
        kly_sb_clear(out);
        if (i == 0) kly_sb_append_c(out, dirs[i]);
        else kly_path_join(out, rt->project_path, dirs[i]);
        kly_sb_appendf(out, "/%s%s", name, has_ext ? "" : ".slang");
        if (kly_fs_exists(kly_sb_cstr(out))) return true;
    }
    return false;
}

void rt_cooked_dir(const KlyRuntime *rt, KlyStrBuf *out) {
    kly_path_join(out, rt->project_path ? rt->project_path : ".", rt->desc.cooked ? KLY_GAME_BUILD_COOKED_DIR : ".klyto/cooked");
}

void kly_runtime_shift_shader_file(const char *name, KlyStrBuf *out) {
    kly_sb_append_c(out, "shaders/shift/");
    for (const char *c = name ? name : ""; *c; c++) {
        bool keep = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-';
        kly_sb_append_char(out, keep ? *c : '_');
    }
    kly_sb_append_c(out, ".spv");
}

/* A cooked build: the composite compiled by its build (no source, no slangc). */
static bool cooked_shift_shader(KlyRuntime *rt, const char *name) {
    KlyStrBuf rel = { 0 }, path = { 0 };
    kly_runtime_shift_shader_file(name, &rel);
    kly_path_join(&path, rt->project_path, kly_sb_cstr(&rel));
    size_t n = 0;
    char *code = kly_fs_read(kly_sb_cstr(&path), &n);
    bool ok = code != NULL;
    if (!ok) kly_log_error("runtime: shift composite \"%s\": %s is missing from this build", name, kly_sb_cstr(&rel));
    if (ok && rt->render) ok = rt_render_shift_shader(rt->render, name, code, n);
    kly_free(code);
    kly_sb_free(&rel);
    kly_sb_free(&path);
    return ok;
}

static bool compile_shift(KlyRuntime *rt, const char *name, const char *kfx_path, KlyStrBuf *spv_out);

bool kly_runtime_compile_shift_shader(KlyRuntime *rt, const char *name, const char *kfx_path) {
    if (!rt->project_path || !name || !name[0]) return false;
    if (rt->render && rt_render_has_shift_shader(rt->render, name)) return true;
    if (rt->desc.cooked) return cooked_shift_shader(rt, name);
    return compile_shift(rt, name, kfx_path, NULL);
}

bool kly_runtime_shift_shader_spirv(KlyRuntime *rt, const char *name, const char *kfx_path, KlyStrBuf *spv_path) {
    if (!rt->project_path || !name || !name[0] || rt->desc.cooked) return false;
    return compile_shift(rt, name, kfx_path, spv_path);
}

static bool compile_shift(KlyRuntime *rt, const char *name, const char *kfx_path, KlyStrBuf *spv_out) {
    KlyStrBuf src = { 0 }, dir = { 0 }, spv = { 0 }, mod = { 0 }, log = { 0 };
    bool ok = false;
    if (kfx_path) kly_sb_append(&dir, kly_path_dirname(kly_str(kfx_path)));
    if (!find_composite(rt, name, kfx_path ? kly_sb_cstr(&dir) : NULL, &src)) {
        kly_log_warn("runtime: shift composite \"%s\": no %s.slang next to the effect or in shaders/ or assets/", name, name);
        goto done;
    }
    size_t size = 0;
    char *text = kly_fs_read(kly_sb_cstr(&src), &size);
    if (!text) goto done;
    const char *module = rt_render_shift_module();
    uint64_t h = kly_hash_combine(kly_hash_bytes(text, size, 0x6b6678ull), kly_hash_str(kly_str(module)));
    kly_free(text);
    kly_sb_clear(&dir);
    kly_path_join(&dir, rt->project_path, ".klyto/shaders");
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    kly_sb_appendf(&spv, "%s/%016llx.spv", kly_sb_cstr(&dir), (unsigned long long)h);
    KlyStrBuf shipped = { 0 };
    kly_path_join(&shipped, rt->project_path, "shaders/compiled");
    kly_sb_appendf(&shipped, "/%016llx.spv", (unsigned long long)h);
    if (!kly_fs_exists(kly_sb_cstr(&spv)) && kly_fs_exists(kly_sb_cstr(&shipped))) {
        /* the shipped cache: no slangc needed */
        size_t n = 0;
        char *bytes = kly_fs_read(kly_sb_cstr(&shipped), &n);
        if (bytes) kly_fs_write(kly_sb_cstr(&spv), bytes, n);
        kly_free(bytes);
    }
    if (!kly_fs_exists(kly_sb_cstr(&spv))) {
        kly_sb_appendf(&mod, "%s/kly_shift.slang", kly_sb_cstr(&dir));
        if (!kly_fs_write(kly_sb_cstr(&mod), module, strlen(module))) goto done;
        KlyStrBuf inc = { 0 }, out = { 0 };
        kly_sb_appendf(&inc, "-I%s", kly_sb_cstr(&dir));
        kly_sb_appendf(&out, "%s.tmp", kly_sb_cstr(&spv));
        char slangc[1024];
        const char *argv[] = { slangc_path(slangc, sizeof slangc), kly_sb_cstr(&src), "-target", "spirv", "-entry", "fs_composite", "-stage",
                               "fragment", "-O2", "-matrix-layout-column-major", kly_sb_cstr(&inc), "-o", kly_sb_cstr(&out), NULL };
        int code = -1;
        bool ran = kly_module_run_process(argv, &log, &code); // determinism: tooling, outside the simulation
        ok = ran && code == 0 && kly_fs_rename(kly_sb_cstr(&out), kly_sb_cstr(&spv));
        if (!ok)
            kly_log_error("runtime: shift composite \"%s\" (%s): %s%s", name, kly_sb_cstr(&src),
                          ran ? "slangc failed: " : "cannot run slangc (set KLY_SLANGC)", ran ? kly_sb_cstr(&log) : "");
        kly_sb_free(&inc);
        kly_sb_free(&out);
        if (!ok) {
            kly_sb_free(&shipped);
            goto done;
        }
        /* and into the shipped cache, which travels with the project */
        KlyStr sdir = kly_path_dirname(kly_sb_str(&shipped));
        KlyStrBuf sd = { 0 };
        kly_sb_append(&sd, sdir);
        size_t n = 0;
        char *bytes = kly_fs_mkdirs(kly_sb_cstr(&sd)) ? kly_fs_read(kly_sb_cstr(&spv), &n) : NULL;
        if (bytes) kly_fs_write(kly_sb_cstr(&shipped), bytes, n);
        kly_free(bytes);
        kly_sb_free(&sd);
    }
    kly_sb_free(&shipped);
    ok = true;
    if (spv_out) kly_sb_append(spv_out, kly_sb_str(&spv));
    if (rt->render) {
        size_t n = 0;
        char *code = kly_fs_read(kly_sb_cstr(&spv), &n);
        ok = code && rt_render_shift_shader(rt->render, name, code, n);
        kly_free(code);
    }
done:
    kly_sb_free(&src);
    kly_sb_free(&dir);
    kly_sb_free(&spv);
    kly_sb_free(&mod);
    kly_sb_free(&log);
    return ok;
}

/* Shift effects (.kfx) are assets: the GUID's file under assets/. */
static bool shift_effect(void *user, KlyAssetRef effect, KlyShiftFx *out) {
    KlyRuntime *rt = user;
    KlyAssetInfo info;
    if (!rt->assets || !rt->project_path || !kly_assets_info(rt->assets, effect, &info)) return false;
    KlyStrBuf path = { 0 }, err = { 0 };
    kly_sb_appendf(&path, "%s/assets/%s", rt->project_path, info.path);
    bool ok = kly_shift_fx_load(kly_sb_cstr(&path), out, &err);
    if (!ok) kly_log_warn("runtime: shift effect %s: %s", info.path, kly_sb_cstr(&err));
    /* presentation only: a composite that fails to compile draws as a crossfade */
    if (ok && out->builtin == KLY_FX_CUSTOM) kly_runtime_compile_shift_shader(rt, out->composite, kly_sb_cstr(&path));
    kly_sb_free(&path);
    kly_sb_free(&err);
    return ok;
}

/* cook_assets: the custom composites of every .kfx in the project; false
 * when one can't be compiled (the cook fails). */
static bool compile_shift_shaders(KlyRuntime *rt) {
    if (!rt->assets || !rt->project_path) return true;
    bool all = true;
    for (uint32_t i = 0, n = kly_assets_count(rt->assets); i < n; ++i) {
        KlyAssetInfo info;
        if (!kly_assets_at(rt->assets, i, &info) || !kly_str_eq(kly_path_extension(kly_str(info.path)), kly_str("kfx"))) continue;
        KlyStrBuf path = { 0 }, err = { 0 };
        kly_sb_appendf(&path, "%s/assets/%s", rt->project_path, info.path);
        KlyShiftFx fx;
        if (kly_shift_fx_load(kly_sb_cstr(&path), &fx, &err) && fx.builtin == KLY_FX_CUSTOM &&
            !kly_runtime_compile_shift_shader(rt, fx.composite, kly_sb_cstr(&path))) {
            kly_log_error("runtime: cook failed: %s uses the custom composite \"%s\", which has no compiled SPIR-V in "
                          "shaders/compiled and could not be compiled (slangc from $KLY_SLANGC or PATH)",
                          info.path, fx.composite);
            all = false;
        }
        kly_sb_free(&path);
        kly_sb_free(&err);
    }
    return all;
}

KlyPortalSystem *kly_runtime_portals(const KlyRuntime *rt) { return rt->portals; }
KlyShiftSystem *kly_runtime_shifts(const KlyRuntime *rt) { return rt->shifts; }

/* ---- physics worlds ---- */

static bool view_in_world(const KlyRuntime *rt, const KlyWorld *w, KlyIVec3 *anchor) {
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i) {
        const RtView *v = &rt->views[i];
        if (v->used && v->has_tracker && v->tracker.has_active && v->tracker.world == w) {
            if (anchor) *anchor = v->tracker.active.anchor;
            return true;
        }
    }
    return false;
}

static void physics_apply_offsets(RtWorld *rw) {
    if (!rw->binding) return;
    kly_vec_foreach(RtZoneOffset, z, &rw->zones)
        kly_physics_ecs_set_zone_offset(rw->binding, z->zone, kly_world_rebase_offset(rw->world, z->anchor, rw->origin));
    kly_physics_ecs_set_default_offset(rw->binding, kly_world_rebase_offset(rw->world, kly_iv3(0, 0, 0), rw->origin));
}

void rt_physics_register_zone(KlyRuntime *rt, RtWorld *rw, KlyEntity zone, KlyIVec3 anchor) {
    KLY_UNUSED(rt);
    if (!zone) return;
    uint64_t slot;
    if (!kly_map_get(&rw->zone_slot, kly_entity_index(zone), &slot)) {
        kly_map_set(&rw->zone_slot, kly_entity_index(zone), rw->zones.len);
        kly_vec_push(&rw->zones, (RtZoneOffset){ zone, anchor });
    }
    if (rw->binding)
        kly_physics_ecs_set_zone_offset(rw->binding, zone, kly_world_rebase_offset(rw->world, anchor, rw->origin));
}

static void physics_create(KlyRuntime *rt, RtWorld *rw, KlyIVec3 origin) {
    rw->physics = kly_physics_world_create(rt->physics, &(KlyPhysicsWorldDesc){ .fixed_dt = rt->dt,
                                                    /* scripts' on_*_stay */
                                                    .report_persisted_contacts = true });
    KLY_CHECK(rw->physics);
    /* the project's layer pairs that never collide (Project Settings) */
    const KlyPhysicsLayers *pl = rt_physics_layers(rt);
    for (uint32_t a = 1; a < KLY_LAYER_COUNT; ++a)
        for (uint32_t b = a; b < KLY_LAYER_COUNT; ++b)
            if ((pl->ignore[a] >> b) & 1u) kly_physics_world_set_layers_collide(rw->physics, a, b, false);
    rw->origin = origin;
    rw->binding = kly_physics_ecs_bind(rt->ecs, &(KlyPhysicsEcsDesc){
        .world = rw->physics, .world_entity = rw->entity, .transform = KLY_ID(KlyTransform),
        .resolve_collider = rt_resolve_collider, .user = rt, .module = rw->physics_tag,
        .order = kly_world_guid(kly_world_key(rw->world)) });
    physics_apply_offsets(rw);
}

void rt_physics_ensure(KlyRuntime *rt, RtWorld *rw, KlyIVec3 origin_hint) {
    if (rw->physics) return;
    /* The origin follows the active zone of the first view in this world; a
     * world resident without a view (through a portal) uses its first zone. */
    KlyIVec3 anchor;
    physics_create(rt, rw, view_in_world(rt, rw->world, &anchor) ? anchor : origin_hint);
    if (rw->terrain) kly_terrain_attach_physics(rw->terrain, rw->physics, rw->origin);
}

/* Drops the world's physics and every body made in it (the owners keep
 * their records: tile chunks, zone offsets, character entries). */
static void physics_drop(KlyRuntime *rt, RtWorld *rw) {
    if (rw->terrain) kly_terrain_detach_physics(rw->terrain);
    rt_characters_release_world(rt, rw);
    kly_vec_foreach(RtTileChunk, ch, &rt->tile_chunks) if (ch->rw == rw) ch->body = KLY_BODY_NONE;
    kly_physics_ecs_unbind(rw->binding);
    kly_physics_world_destroy(rw->physics);
    rw->binding = NULL;
    rw->physics = NULL;
}

static void physics_release(KlyRuntime *rt, RtWorld *rw) {
    if (!rw->physics) return;
    physics_drop(rt, rw);
    kly_vec_clear(&rw->zones);
    kly_map_clear(&rw->zone_slot);
}

/* The saved state needs the ids its bodies had, which only a world that
 * starts empty can give back: a resident world is dropped (zones keep
 * their offsets) and made again. Nothing makes bodies until the load's
 * settle is done, so zones the settle unloads never take an id. */
bool rt_physics_rebuild(KlyRuntime *rt, RtWorld *rw, KlyIVec3 origin, const void *state, size_t size) {
    if (rw->physics) {
        if (rt->portals) kly_portal_ghosts_clear(rt->portals); /* none may outlive the world (remade next step) */
        physics_drop(rt, rw);
    }
    physics_create(rt, rw, origin);
    if (kly_physics_world_restore_begin(rw->physics, state, size)) return true;
    kly_log_warn("runtime: world %s: saved physics state not restored; bodies start cold", kly_world_key(rw->world));
    if (rw->terrain) kly_terrain_attach_physics(rw->terrain, rw->physics, rw->origin);
    return false;
}

static bool world_resident(const KlyRuntime *rt, const RtWorld *rw) {
    return view_in_world(rt, rw->world, NULL) || rw->instantiated || rw->implicit;
}

/* Three passes over the worlds restoring a saved state: every owner of
 * content already loaded makes its bodies and characters (their keys take
 * the saved ids), then the portal ghosts of the save, whose bodies copy
 * their travellers' (in any world), then every restore finishes. */
void rt_physics_after_load(KlyRuntime *rt) {
    uint32_t restored = 0, unrestored = 0;
    bool any = false;
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        RtWorld *rw = *rwp;
        if (!rw->physics || !kly_physics_world_restoring(rw->physics) || world_resident(rt, rw)) continue;
        /* Saved resident but not brought back (a save without its portal
         * zones): it starts cold when it becomes resident again. */
        kly_log_warn("runtime: world %s: saved physics state not resident after the load", kly_world_key(rw->world));
        if (rt->portals) kly_portal_ghosts_clear(rt->portals);
        physics_release(rt, rw);
        unrestored++;
    }
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        RtWorld *rw = *rwp;
        if (!rw->physics || !kly_physics_world_restoring(rw->physics)) continue;
        any = true;
        rt_physics_restore_content(rt, rw);
        if (rw->terrain) kly_terrain_attach_physics(rw->terrain, rw->physics, rw->origin);
        kly_physics_ecs_restore_bodies(rw->binding);
    }
    if (any && rt->portals) restored += kly_portal_ghosts_restore(rt->portals, rt->load_ghosts.data, rt->load_ghosts.len);
    kly_vec_clear(&rt->load_ghosts);
    rt->load_portals = false;
    kly_vec_clear(&rt->load_portal_zones);
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        RtWorld *rw = *rwp;
        if (!rw->physics || !kly_physics_world_restoring(rw->physics)) continue;
        KlyPhysicsRestoreStats st = kly_physics_world_restore_finish(rw->physics);
        kly_physics_ecs_restored(rw->binding);
        rt_characters_restored(rt, rw);
        restored += st.bodies + st.characters + st.joints;
        unrestored += st.missing_bodies + st.missing_characters + st.missing_joints + st.changed;
    }
    if (!any && !unrestored) return;
    rt->phys_restored = restored;
    rt->phys_unrestored = unrestored;
}

/* Exact rebase: bodies shift by old - new anchor at the next step; zone
 * offsets switch to the new origin now (the push applies the rebase first). */
static void physics_rebase(RtWorld *rw, KlyIVec3 anchor) {
    if (kly_iv3_eq(anchor, rw->origin)) return;
    if (rw->physics) kly_physics_rebase(rw->physics, kly_world_rebase_offset(rw->world, rw->origin, anchor));
    rw->origin = anchor;
    physics_apply_offsets(rw);
    /* terrain bodies move with the rebase; new ones use the new origin */
    if (rw->terrain && rw->physics) kly_terrain_attach_physics(rw->terrain, rw->physics, anchor);
}

/* ---- worlds for zone members ---- */

void rt_assign_worlds(KlyRuntime *rt) {
    if (!kly_query_count(rt->ecs, rt->q_needs_world)) return;
    kly_vec_clear(&rt->s_assign);
    for (KlyIter it = kly_query_iter(rt->ecs, rt->q_needs_world); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(&rt->s_assign, it.entities[i]);
    kly_vec_foreach(KlyEntity, e, &rt->s_assign) {
        RtWorld *rw;
        if (rt_zone_of_entity(rt, kly_target(rt->ecs, *e, KLY_ID(InZone), 0), &rw, NULL) && rw->entity)
            kly_add_id(rt->ecs, *e, kly_pair(KLY_ID(InWorld), rw->entity));
    }
}

/* ---- implicit zones near the active zones ---- */

static void want_implicit(KlyRuntime *rt, RtWorld *rw, KlyIVec3 c) {
    if (kly_world_zone_at_cell(rw->world, c)) return;
    KlyZoneKey key = kly_zone_key(kly_world_key(rw->world), c);
    kly_vec_foreach(RtImplicit, im, &rt->implicit) if (im->key == key) {
        im->wanted = true;
        return;
    }
    kly_vec_foreach(RtImplicit, im, &rt->s_new_implicit) if (im->key == key) return;
    kly_vec_push(&rt->s_new_implicit, (RtImplicit){ .key = key, .world = rw, .cell = c, .wanted = true });
}

static uint32_t min_key_index(const RtImplicitVec *v, bool unwanted_only) {
    uint32_t best = UINT32_MAX;
    for (uint32_t i = 0; i < v->len; ++i) {
        if (unwanted_only && v->data[i].wanted) continue;
        if (best == UINT32_MAX || v->data[i].key < v->data[best].key) best = i;
    }
    return best;
}

/* Implicit zones within one cell of an active zone are Full: they load
 * (saves, agents) and unload like real zones, in key order. */
static void refresh_implicit(KlyRuntime *rt) {
    bool dirty = false;
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i) dirty = dirty || rt->views[i].implicit_dirty;
    if (!dirty) return;
    kly_vec_foreach(RtImplicit, im, &rt->implicit) im->wanted = false;
    kly_vec_clear(&rt->s_new_implicit);
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i) {
        RtView *v = &rt->views[i];
        v->implicit_dirty = false;
        if (!v->used || !v->has_tracker || !v->tracker.has_active) continue;
        RtWorld *rw = rt_world(rt, v->tracker.world);
        KlyZoneRef a = v->tracker.active;
        uint32_t n = 1;
        const KlyIVec3 *cells = a.implicit ? &a.anchor : kly_world_zone_cells(rw->world, a.key, &n);
        for (uint32_t c = 0; c < n; ++c)
            for (int dz = -1; dz <= 1; ++dz)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx)
                        want_implicit(rt, rw, kly_iv3(cells[c].x + dx, cells[c].y + dy, cells[c].z + dz));
    }
    for (uint32_t i; (i = min_key_index(&rt->implicit, true)) != UINT32_MAX;) rt_implicit_unload(rt, i);
    for (uint32_t i; (i = min_key_index(&rt->s_new_implicit, false)) != UINT32_MAX;) {
        RtImplicit im = rt->s_new_implicit.data[i];
        kly_vec_swap_remove(&rt->s_new_implicit, i);
        rt_implicit_load(rt, im.world, kly_world_zone_ref_at_cell(im.world->world, im.cell));
    }
}

void rt_apply_residency(KlyRuntime *rt) {
    refresh_implicit(rt);
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        RtWorld *rw = *rwp;
        KlyIVec3 anchor = kly_iv3(0, 0, 0);
        bool viewed = view_in_world(rt, rw->world, &anchor);
        bool resident = viewed || rw->instantiated || rw->implicit;
        if (resident && !rw->physics) rt_physics_ensure(rt, rw, anchor);
        else if (!resident && rw->physics && !(rt->loading && kly_physics_world_restoring(rw->physics))) {
            if (rt->portals) kly_portal_ghosts_clear(rt->portals); /* none may outlive the world (remade next step) */
            physics_release(rt, rw);
        }
    }
    rt_assign_worlds(rt);
}

/* ---- views and tracking ---- */

static KlyEntity find_named(KlyRuntime *rt, const char *name) {
    /* First live entity with this name (cameras are few; names are rare). */
    uint32_t live = kly_entity_count(rt->ecs), seen = 0;
    for (uint32_t idx = 1; seen < live && idx < UINT32_MAX; ++idx) {
        KlyEntity e = kly_entity_from_index(rt->ecs, idx);
        if (!e) continue;
        seen++;
        const char *n = kly_entity_name(rt->ecs, e);
        if (n && strcmp(n, name) == 0) return e;
    }
    return KLY_ENTITY_NULL;
}

static KlyEntity view_focus_entity(KlyRuntime *rt, RtView *v) {
    if (v->focus_guid) return kly_entity_by_guid(rt->ecs, v->focus_guid);
    if (!v->camera_name) return KLY_ENTITY_NULL;
    KlyEntity e = v->camera_guid ? kly_entity_by_guid(rt->ecs, v->camera_guid) : KLY_ENTITY_NULL;
    if (!e) {
        e = find_named(rt, v->camera_name);
        if (e) {
            uint64_t g = kly_entity_guid(rt->ecs, e);
            if (!g) kly_entity_set_guid(rt->ecs, e, g = kly_guid_next(rt->ecs));
            v->camera_guid = g;
        }
    }
    return e;
}

static bool first_view_of_world(const KlyRuntime *rt, const RtView *v) {
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i) {
        const RtView *o = &rt->views[i];
        if (o == v) return true;
        if (o->used && o->has_tracker && o->tracker.world == v->tracker.world) return false;
    }
    return true;
}

static void track_view(KlyRuntime *rt, RtView *v) {
    KlyEntity fe = view_focus_entity(rt, v);
    KlyWorld *w;
    KlyGlobalPos g;
    if (!fe || !kly_runtime_entity_global(rt, fe, &w, &g)) return;
    bool same_world = v->has_tracker && v->tracker.world == w;
    if (!same_world) {
        if (v->has_tracker) kly_zone_tracker_fini(&v->tracker);
        kly_zone_tracker_init(&v->tracker, w);
        v->has_tracker = true;
        v->has_focus = false;
    }
    v->prev_focus = v->has_focus ? v->focus : g;
    v->focus = g;
    v->has_focus = true;
    KlyDVec3 d = kly_dv3_sub(kly_world_pos_to_d(w, v->focus), kly_world_pos_to_d(w, v->prev_focus));
    v->velocity = kly_v3((float)(d.x * rt->hz), (float)(d.y * rt->hz), (float)(d.z * rt->hz));
    if (!kly_zone_tracker_update(&v->tracker, g)) return;
    kly_vec_foreach(KlyZoneEvent, ev, &v->tracker.events) kly_vec_push(&rt->events, *ev);
    kly_vec_clear(&v->tracker.events);
    v->active_key = v->tracker.active.key;
    v->implicit_dirty = true;
    if (!first_view_of_world(rt, v)) return;
    RtWorld *rw = rt_world(rt, w);
    if (rw->physics) physics_rebase(rw, v->tracker.active.anchor);
    else rw->origin = v->tracker.active.anchor;
    v->anchor = v->tracker.active.anchor;
    v->has_anchor = true;
}

void kly_runtime_view_follow(KlyRuntime *rt, uint32_t view, uint64_t focus_guid) {
    RtView *v = view_at(rt, view);
    if (!v) return;
    kly_free(v->camera_name);
    v->camera_name = NULL;
    v->camera_guid = 0;
    v->focus_guid = focus_guid;
    v->used = true;
}

void kly_runtime_view_follow_camera(KlyRuntime *rt, uint32_t view, const char *name) {
    RtView *v = view_at(rt, view);
    if (!v || !name) return;
    kly_free(v->camera_name);
    v->camera_name = kly_strdup(name);
    v->camera_guid = 0;
    v->focus_guid = 0;
    v->used = true;
}

void kly_runtime_view_set_body(KlyRuntime *rt, uint32_t view, uint32_t flags) {
    RtView *v = view_at(rt, view);
    if (v) v->body = flags & (KLY_VIEW_BODY_HEADLESS | KLY_VIEW_BODY_SHADOW);
}

uint32_t kly_runtime_view_body(const KlyRuntime *rt, uint32_t view) {
    return view < KLY_RUNTIME_MAX_VIEWS ? rt->views[view].body : 0;
}

void kly_runtime_view_clear(KlyRuntime *rt, uint32_t view) {
    RtView *v = view_at(rt, view);
    if (!v) return;
    if (v->has_tracker) kly_zone_tracker_fini(&v->tracker);
    kly_free(v->camera_name);
    uint32_t body = v->body;
    memset(v, 0, sizeof *v);
    v->body = body;
    v->implicit_dirty = true;
    if (rt->stream) kly_stream_clear_view(rt->stream, view);
}

bool kly_runtime_view_active(const KlyRuntime *rt, uint32_t view, KlyZoneRef *out) {
    const RtView *v = view < KLY_RUNTIME_MAX_VIEWS ? &rt->views[view] : NULL;
    if (!v || !v->used || !v->has_tracker || !v->tracker.has_active) return false;
    if (out) *out = v->tracker.active;
    return true;
}

bool kly_runtime_view_focus(const KlyRuntime *rt, uint32_t view, KlyGlobalPos *out) {
    const RtView *v = view < KLY_RUNTIME_MAX_VIEWS ? &rt->views[view] : NULL;
    if (!v || !v->used || !v->has_focus) return false;
    if (out) *out = v->focus;
    return true;
}

uint32_t kly_runtime_poll_zone_events(KlyRuntime *rt, KlyZoneEvent *out, uint32_t cap) {
    uint32_t n = KLY_MIN(cap, rt->events.len);
    if (n) memcpy(out, rt->events.data, n * sizeof *out);
    memmove(rt->events.data, rt->events.data + n, (rt->events.len - n) * sizeof *out);
    rt->events.len -= n;
    return n;
}

static void feed_stream_views(KlyRuntime *rt) {
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i) {
        RtView *v = &rt->views[i];
        if (!v->used || !v->has_tracker || !v->tracker.has_active || !v->has_focus) continue;
        KlyStreamView sv = { .active = v->tracker.active, .focus = v->focus, .velocity = v->velocity };
        kly_stream_set_view(rt->stream, i, &sv);
    }
}

/* ---- the player ---- */

#define RT_JUMP_SPEED 5.0f

/* Rotation of the camera entity of the view showing the player: view 0
 * when it follows a camera by name. A view that follows the player itself
 * has no camera of its own (its eye turns with the player, which games
 * often turn towards its motion), so input stays on the zone's axes. */
static bool player_camera_rot(const KlyRuntime *rt, uint64_t guid, KlyQuat *out) {
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i)
        if (rt->views[i].used && guid && rt->views[i].focus_guid == guid) return false;
    return kly_runtime_view_camera_rot(rt, kly_entity_by_guid(rt->ecs, guid), out);
}

bool kly_runtime_view_camera_rot(const KlyRuntime *rt, KlyEntity e, KlyQuat *out) {
    const RtView *v = &rt->views[0];
    if (!v->used || v->focus_guid || !v->camera_guid) return false;
    KlyEntity cam = kly_entity_by_guid(rt->ecs, v->camera_guid);
    const KlyTransform *t = kly_get(rt->ecs, cam, KlyTransform);
    if (!t) return false;
    KlyQuat r = kly_quat_norm(t->rot);
    /* in e's frame: a camera looking through a portal at e steers e the way
     * the screen shows it */
    KlyPortalXf xf;
    if (e && e != cam && rt_cine_frame_xf((void *)rt, cam, e, &xf)) r = kly_quat_norm(kly_quat_mul(xf.rot, r));
    *out = r;
    return true;
}

/* Turns (x right, z back) input by the camera's yaw: its forward projected
 * on the ground (its up when it looks straight down or up). */
static KlyVec3 camera_relative(KlyQuat rot, KlyVec3 dir) {
    KlyVec3 f = kly_quat_rotate(rot, kly_v3(0, 0, -1));
    float len = sqrtf(f.x * f.x + f.z * f.z);
    if (len < 1e-4f) {
        f = kly_quat_rotate(rot, kly_v3(0, f.y > 0 ? -1.0f : 1.0f, 0));
        len = sqrtf(f.x * f.x + f.z * f.z);
        if (len < 1e-4f) return dir;
    }
    float fx = f.x / len, fz = f.z / len; /* forward on the ground; right = (-fz, fx) */
    return kly_v3(-fz * dir.x - fx * dir.z, dir.y, fx * dir.x - fz * dir.z);
}

static void player_system(KlyIter *it) {
    KlyRuntime *rt = it->ctx;
    const KlyPlayer *pl = kly_field(it, KlyPlayer, 0);
    KlyTransform *tr = kly_field(it, KlyTransform, 1);
    KlyCharacterBody *cb = kly_field(it, KlyCharacterBody, 2); /* optional */
    uint32_t ax = kly_input_map_find(rt->input_map, "move_x");
    uint32_t ay = kly_input_map_find(rt->input_map, "move_y");
    uint32_t az = kly_input_map_find(rt->input_map, "move_z");
    KlyVec3 dir = kly_v3(ax != KLY_ACTION_NONE ? kly_input_value(rt->input, ax) : 0.0f,
                         ay != KLY_ACTION_NONE ? kly_input_value(rt->input, ay) : 0.0f,
                         az != KLY_ACTION_NONE ? kly_input_value(rt->input, az) : 0.0f);
    uint32_t jump = kly_input_map_find(rt->input_map, "jump");
    bool jumping = jump != KLY_ACTION_NONE && kly_input_pressed(rt->input, jump);
    for (uint32_t i = 0; i < it->count; ++i) {
        KlyVec3 d = dir;
        KlyQuat cam;
        if (!pl[i].zone_axes && (d.x != 0.0f || d.z != 0.0f) &&
            player_camera_rot(rt, kly_entity_guid(it->ecs, it->entities[i]), &cam))
            d = camera_relative(cam, d);
        if (cb) {
            /* walks with physics: desired velocity, gravity does the rest */
            float jump_speed = pl[i].jump_speed > 0 ? pl[i].jump_speed : RT_JUMP_SPEED;
            cb[i].move = pl[i].frozen ? kly_v3(0, 0, 0)
                                      : kly_v3(d.x * pl[i].speed, jumping ? jump_speed : 0.0f, d.z * pl[i].speed);
            continue;
        }
        if (pl[i].frozen) continue;
        float step = pl[i].speed * it->dt;
        tr[i].pos = kly_v3_add(tr[i].pos, kly_v3_scale(d, step));
    }
}

KlyEntity kly_runtime_spawn_player(KlyRuntime *rt, const KlyPlayerDesc *d) {
    KlyPlayerDesc desc = d ? *d : (KlyPlayerDesc){ 0 };
    KlyWorld *w = NULL;
    KlyZoneKey zone = desc.zone ? desc.zone : kly_project_start_zone(rt->project);
    if (desc.world) {
        w = kly_project_world(rt->project, desc.world);
        if (w) zone = kly_world_zone_resolve(w, zone);
    } else {
        zone = kly_project_zone_resolve(rt->project, zone, &w);
    }
    if (!w || !zone) {
        kly_log_error("runtime: no zone to spawn the player in");
        return KLY_ENTITY_NULL;
    }
    uint64_t guid = desc.guid ? desc.guid : KLY_RUNTIME_PLAYER_GUID;
    if (kly_entity_by_guid(rt->ecs, guid)) {
        kly_log_error("runtime: player GUID %016llx is already in use", (unsigned long long)guid);
        return KLY_ENTITY_NULL;
    }
    KlyEcs *ecs = rt->ecs;
    KlyEntity e = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, e, guid);
    kly_entity_set_name(ecs, e, "player");
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, zone)));
    kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), kly_world_entity(w)));
    KlyTransform *t = kly_ensure(ecs, e, KlyTransform);
    t->pos = desc.pos;
    kly_set(ecs, e, KlyPlayer, { .speed = desc.speed > 0 ? desc.speed : 5.0f });
    kly_add(ecs, e, KlyDynamic);
    kly_save_set_profile(ecs, e, KLY_SAVE_GLOBAL);
    if (!desc.no_body) {
        /* With walk, a character controller moves the player; the
         * kinematic body (on the character layer, which the controller's
         * sweep ignores) lets rays, sensors and dynamic bodies see it. */
        KlyRigidBody rb = kly_rigid_body_default(KLY_MOTION_KINEMATIC);
        rb.layer = KLY_LAYER_CHARACTER;
        kly_set_id(ecs, e, KLY_ID(KlyRigidBody), &rb);
        kly_set(ecs, e, KlyCollider, { .type = KLY_SHAPE_CAPSULE, .radius = 0.4f, .half_height = 0.5f });
        if (desc.walk) kly_set(ecs, e, KlyCharacterBody, { .radius = 0.4f, .height = 1.8f, .step_height = 0.4f });
    }
    /* The project's player character (project.kproj `player character=`):
     * baked onto the player like any KlyCharacterAsset entity. */
    uint64_t look = kly_project_player_character(rt->project);
    if (look) kly_set(ecs, e, KlyCharacterAsset, { .asset = look });
    kly_runtime_view_follow(rt, desc.view, guid);
    return e;
}

/* ---- the player start and camera rig ---- */

#define RT_GRAVITY 9.81f
#define RT_VIEW_CAMERA_NAME "player_view"

/* The player start a new game uses: the lowest GUID in the start zone,
 * else in any loaded zone (by GUID: the same in every run). */
static KlyEntity find_player_start(KlyRuntime *rt, KlyEntity start_zone) {
    KlyEcs *ecs = rt->ecs;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyPlayerStart), KLY_ACCESS_READ, KLY_OPER_AND }, { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND } } });
    KlyEntity best = KLY_ENTITY_NULL, best_any = KLY_ENTITY_NULL;
    uint64_t bg = UINT64_MAX, bg_any = UINT64_MAX;
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; ++i) {
            KlyEntity e = it.entities[i];
            KlyEntity z = kly_target(ecs, e, KLY_ID(InZone), 0);
            if (!z) continue;
            uint64_t g = kly_entity_guid(ecs, e);
            if (g < bg_any || !best_any) bg_any = g, best_any = e;
            if (z == start_zone && (g < bg || !best)) bg = g, best = e;
        }
    kly_query_free(ecs, q);
    return best ? best : best_any;
}

/* The rig the start's view uses: its `camera`, else a rig targeting it. */
static KlyEntity find_camera_rig(KlyRuntime *rt, KlyEntity start, const KlyPlayerStart *ps) {
    KlyEcs *ecs = rt->ecs;
    if (ps->camera && kly_entity_alive(ecs, (KlyEntity)ps->camera) && kly_has(ecs, (KlyEntity)ps->camera, KlyCameraRig))
        return (KlyEntity)ps->camera;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyCameraRig), KLY_ACCESS_READ, KLY_OPER_AND } } });
    KlyEntity best = KLY_ENTITY_NULL;
    uint64_t bg = UINT64_MAX;
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);) {
        const KlyCameraRig *r = kly_field(&it, KlyCameraRig, 0);
        for (uint32_t i = 0; i < it.count; ++i) {
            uint64_t g = kly_entity_guid(ecs, it.entities[i]);
            if ((KlyEntity)r[i].target == start && (g < bg || !best)) bg = g, best = it.entities[i];
        }
    }
    kly_query_free(ecs, q);
    return best;
}

/* Heading (degrees about +Y, 0 = looking along -Z) of a rotation. */
static float heading_deg(KlyQuat r) {
    KlyVec3 f = kly_quat_rotate(kly_quat_norm(r), kly_v3(0, 0, -1));
    if (f.x * f.x + f.z * f.z < 1e-8f) return 0.0f;
    return kly_datan2f(-f.x, -f.z) / KLY_DEG2RAD;
}

static KlyEntity camera_entity(KlyRuntime *rt, uint64_t guid, const char *name, KlyEntity zone, KlyVec3 pos) {
    KlyEcs *ecs = rt->ecs;
    KlyEntity e = kly_entity_by_guid(ecs, guid);
    if (!e) {
        e = kly_entity_new(ecs);
        kly_entity_set_guid(ecs, e, guid);
    }
    kly_entity_set_name(ecs, e, name);
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), zone));
    KlyTransform *t = kly_ensure(ecs, e, KlyTransform);
    t->pos = pos;
    t->rot = kly_quat_identity();
    t->scale = kly_v3(1, 1, 1);
    kly_add(ecs, e, KlyDynamic);
    kly_save_set_profile(ecs, e, KLY_SAVE_GLOBAL);
    return e;
}

/* The rig made real: a camera with a brain the view renders, and a
 * virtual camera following the player as the rig's mode says. */
static void make_player_camera(KlyRuntime *rt, KlyEntity player, const KlyCameraRig *rig, float heading) {
    KlyEcs *ecs = rt->ecs;
    KlyEntity zone = kly_target(ecs, player, KLY_ID(InZone), 0);
    KlyVec3 at = kly_get(ecs, player, KlyTransform)->pos;
    float fov = rig->fov > 0 ? rig->fov : 60.0f;
    KlyEntity view = camera_entity(rt, KLY_RUNTIME_PLAYER_CAMERA_GUID, RT_VIEW_CAMERA_NAME, zone, at);
    kly_set(ecs, view, KlyCamera, { .fov_deg = fov, .near_m = 0.05f, .far_m = 4000.0f });
    kly_ensure(ecs, view, KlyCameraBrain);
    KlyEntity vc = camera_entity(rt, KLY_RUNTIME_PLAYER_VCAM_GUID, "player_rig", zone, at);
    KlyVirtualCamera *v = kly_ensure(ecs, vc, KlyVirtualCamera);
    v->follow = KLY_RUNTIME_PLAYER_GUID;
    v->fov_deg = fov;
    v->near_m = 0.05f;
    v->priority = 10;
    if (rig->mode == KLY_CAMERA_ORBIT) {
        KlyCamOrbital *o = kly_ensure(ecs, vc, KlyCamOrbital);
        o->radius = rig->distance > 0 ? rig->distance : 5.0f;
        o->heading = heading;
        kly_free(o->input_x);
        o->input_x = kly_strdup("look_x");
        o->speed_x = 120.0f;
        return;
    }
    KlyCamThirdPerson *tp = kly_ensure(ecs, vc, KlyCamThirdPerson);
    tp->yaw = heading;
    kly_free(tp->input_x);
    tp->input_x = kly_strdup("look_x");
    tp->speed_x = 120.0f;
    if (rig->mode == KLY_CAMERA_FIRST_PERSON) {
        /* the eyes: no arm, no distance, nothing to collide with */
        tp->shoulder = kly_v3(0, 1.6f, 0);
        tp->arm = 0;
        tp->distance = 0;
        tp->collide = false;
        tp->damping = kly_v3(0, 0, 0);
        tp->distance_now = 0;
        /* and up and down (look_y: the mouse forward looks up) */
        kly_free(tp->input_y);
        tp->input_y = kly_strdup("look_y");
        tp->speed_y = 120.0f;
        tp->min_pitch = -85.0f;
        tp->max_pitch = 85.0f;
    } else {
        tp->distance = rig->distance > 0 ? rig->distance : 4.0f;
        tp->pitch = 10.0f;
    }
}

/* A new game's player at a KlyPlayerStart: moved there, walking at its
 * speed with its jump, drawn with its model, its camera rig made real.
 * False when no loaded zone has a player start. */
static bool start_at_player_start(KlyRuntime *rt, KlyEntity player, KlyEntity start_zone) {
    KlyEcs *ecs = rt->ecs;
    KlyEntity start = find_player_start(rt, start_zone);
    if (!start) return false;
    KlyPlayerStart ps = *kly_get(ecs, start, KlyPlayerStart);
    KlyTransform st = *kly_get(ecs, start, KlyTransform);
    KlyEntity sz = kly_target(ecs, start, KLY_ID(InZone), 0);
    kly_get_mut(ecs, start, KlyPlayerStart)->spawn_count++;
    kly_add_id(ecs, player, kly_pair(KLY_ID(InZone), sz));
    KlyTransform *t = kly_get_mut(ecs, player, KlyTransform);
    /* the feet where the box the editor draws for the start stands */
    t->pos = kly_v3(st.pos.x, st.pos.y - 0.5f * fabsf(st.scale.y), st.pos.z);
    float heading = heading_deg(st.rot);
    t->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), heading * KLY_DEG2RAD);
    KlyPlayer *pl = kly_get_mut(ecs, player, KlyPlayer);
    if (ps.move_speed > 0) pl->speed = ps.move_speed;
    if (ps.jump_height > 0) pl->jump_speed = sqrtf(2.0f * RT_GRAVITY * ps.jump_height);
    if (!kly_has(ecs, player, KlyCharacterBody) && kly_has(ecs, player, KlyRigidBody))
        kly_set(ecs, player, KlyCharacterBody, { .radius = 0.4f, .height = 1.8f, .step_height = 0.4f });
    if (ps.model && !kly_has(ecs, player, KlyCharacterAsset)) kly_set(ecs, player, KlyStaticMesh, { .asset = ps.model });
    KlyEntity rig = find_camera_rig(rt, start, &ps);
    if (rig) {
        KlyCameraRig r = *kly_get(ecs, rig, KlyCameraRig);
        make_player_camera(rt, player, &r, heading);
        kly_runtime_view_follow_camera(rt, 0, RT_VIEW_CAMERA_NAME);
    }
    return true;
}

KlyEntity kly_runtime_new_game(KlyRuntime *rt) {
    KlyWorld *w = NULL;
    KlyZoneKey zone = kly_project_zone_resolve(rt->project, kly_project_start_zone(rt->project), &w);
    if (!zone && kly_project_world_count(rt->project)) {
        w = kly_project_world_at(rt->project, 0);
        zone = kly_world_zone_count(w) ? kly_world_zone_at(w, 0) : 0;
    }
    if (!zone) {
        kly_log_error("runtime: the project has no zone to start in");
        return KLY_ENTITY_NULL;
    }
    KlyAabb b = kly_world_zone_bounds(w, zone, KLY_REGION_CORE);
    KlyPlayerDesc d = { .world = kly_world_key(w), .zone = zone,
                        .pos = kly_v3((b.min.x + b.max.x) * 0.5f, b.min.y, (b.min.z + b.max.z) * 0.5f) };
    KlyEntity e = kly_runtime_spawn_player(rt, &d);
    if (!e) return e;
    kly_runtime_settle(rt, 0);
    /* A player start placed in the editor, else an entity named so. */
    if (start_at_player_start(rt, e, kly_world_zone_entity(w, zone))) {
        rt_assign_worlds(rt);
        kly_runtime_settle(rt, 0);
        return e;
    }
    KlyEntity start = find_named(rt, "player_start");
    KlyEntity sz = start ? kly_target(rt->ecs, start, KLY_ID(InZone), 0) : KLY_ENTITY_NULL;
    const KlyTransform *st = start ? kly_get(rt->ecs, start, KlyTransform) : NULL;
    if (sz && st) {
        KlyVec3 pos = st->pos;
        kly_add_id(rt->ecs, e, kly_pair(KLY_ID(InZone), sz));
        kly_get_mut(rt->ecs, e, KlyTransform)->pos = pos;
        rt_assign_worlds(rt);
        kly_runtime_settle(rt, 0);
    }
    return e;
}

/* ---- ticking ---- */

static bool zone_resident(const KlyRuntime *rt, const KlyZoneRef *ref) {
    if (ref->implicit) {
        kly_vec_foreach(const RtImplicit, im, &rt->implicit) if (im->key == ref->key) return true;
        return false;
    }
    uint32_t lo = 0, hi = rt->instantiated.len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (rt->instantiated.data[mid] < ref->key) lo = mid + 1;
        else hi = mid;
    }
    return lo < rt->instantiated.len && rt->instantiated.data[lo] == ref->key;
}

/* Dynamic entities follow their position into the zone they enter, but
 * only into a resident (instantiated) zone: an entity heading into a zone
 * that is not loaded stays a member of the zone it is leaving, at a local
 * position outside that zone's core, until the destination is resident.
 * Saves and streaming therefore always see it in a loaded zone: it is never
 * captured into a new zone's authored baseline, and if the zone it still
 * belongs to unloads, it is saved (zone-local) or parked (global) with it
 * and comes back with it. */
static void update_membership(KlyRuntime *rt) {
    KlyEcs *ecs = rt->ecs;
    kly_vec_clear(&rt->s_ents);
    kly_vec_clear(&rt->s_pos);
    kly_vec_clear(&rt->s_old_zone);
    KlyQuery *qs[2] = { rt->q_dynamic, rt->q_agents };
    for (int q = 0; q < 2; ++q)
        for (KlyIter it = kly_query_iter(ecs, qs[q]); kly_query_next(&it);) {
            const KlyTransform *tr = kly_field(&it, KlyTransform, 1);
            for (uint32_t i = 0; i < it.count; ++i) {
                kly_vec_push(&rt->s_ents, it.entities[i]);
                kly_vec_push(&rt->s_pos, tr[i].pos);
                kly_vec_push(&rt->s_old_zone, kly_target(ecs, it.entities[i], KLY_ID(InZone), 0));
            }
        }
    if (!rt->s_ents.len) return;
    uint32_t changed = 0;
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        KlyIVec3 fallback = kly_iv3(0, 0, 0);
        view_in_world(rt, (*rwp)->world, &fallback);
        changed += kly_world_update_membership((*rwp)->world, rt->s_ents.data, rt->s_pos.data, rt->s_ents.len, fallback);
    }
    if (!changed) return;
    for (uint32_t i = 0; i < rt->s_ents.len; ++i) {
        KlyEntity e = rt->s_ents.data[i];
        KlyEntity nz = kly_target(ecs, e, KLY_ID(InZone), 0);
        KlyEntity oz = rt->s_old_zone.data[i];
        if (nz == oz) continue;
        RtWorld *nrw;
        KlyZoneRef nref;
        if (oz && rt_zone_of_entity(rt, nz, &nrw, &nref) && !zone_resident(rt, &nref)) {
            kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), oz)); /* not yet: keep the old zone and position */
            continue;
        }
        /* Rebased into the new zone's frame; physics already sees the same
         * point (same offset difference), so keep the binding from reading
         * the new local position as a teleport. */
        KlyTransform *t = kly_get_mut(ecs, e, KlyTransform);
        if (t) t->pos = rt->s_pos.data[i];
        KlyPhysicsHandle *h = kly_get_mut(ecs, e, KlyPhysicsHandle);
        if (h) h->synced_pos = rt->s_pos.data[i];
        RtWorld *rw;
        KlyZoneRef ref;
        if (rt_zone_of_entity(rt, nz, &rw, &ref)) {
            rt_physics_register_zone(rt, rw, nz, ref.anchor);
            if (rw->entity && !kly_has_id(ecs, e, kly_pair(KLY_ID(InWorld), rw->entity)))
                kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), rw->entity));
        }
    }
}

/* Portal promotion needs each view's focus (and camera) in its active
 * zone's frame. */
static void feed_portals(KlyRuntime *rt) {
    if (rt->load_portals) {
        kly_stream_set_portal_zones(rt->stream, rt->load_portal_zones.data, rt->load_portal_zones.len);
        return;
    }
    KlyPortalFocus foci[KLY_RUNTIME_MAX_VIEWS];
    uint32_t n = 0;
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i) {
        RtView *v = &rt->views[i];
        if (!v->used || !v->has_tracker || !v->tracker.has_active || !v->has_focus) continue;
        KlyWorld *w = v->tracker.world;
        KlyZoneRef a = v->tracker.active;
        foci[n] = (KlyPortalFocus){ .world = w, .zone = a, .focus = kly_world_global_to_zone(w, a.anchor, v->focus) };
        KlyRuntimeFrameView cam;
        if (rt_view_camera(rt, i, 1920, 1080, false, &cam) && cam.world == w) {
            foci[n].has_camera = true;
            foci[n].camera = kly_world_global_to_zone(w, a.anchor, cam.camera);
            foci[n].camera_rot = cam.rot;
            foci[n].fov_y_rad = cam.fov_y_rad;
        }
        n++;
    }
    kly_portal_update_streaming(rt->portals, rt->stream, foci, n);
}

/* Active zones, portal and script inputs, then one streaming tick whose
 * loads and unloads land here. */
static void stream_step(KlyRuntime *rt, bool wait) {
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i)
        if (rt->views[i].used) track_view(rt, &rt->views[i]);
    feed_portals(rt);
    if (rt->desc.hooks.pre_stream) rt->desc.hooks.pre_stream(rt->desc.hooks.user, rt);
    feed_stream_views(rt);
    /* Lockstep: requests from the previous tick are applied now, so
     * residency never depends on I/O timing. */
    if (wait) kly_stream_wait_idle(rt->stream);
    kly_stream_tick(rt->stream, kly_runtime_time(rt));
    rt_apply_residency(rt);
}

void kly_runtime_tick(KlyRuntime *rt) {
    /* 0. recooked terrain layer materials' static offsets (hot reload);
     * HLODs of zones whose hidden static meshes changed go stale */
    rt_terrain_offsets_apply(rt);
    rt_hlod_hidden_apply(rt);
    /* 1. input; edited tiles get their colliders before physics runs */
    kly_input_tick(rt->input);
    rt_ui_tick_begin(rt); /* the UI events since the last tick become this tick's */
    rt_sound_tick_begin(rt); /* the last tick's sound events have been played */
    rt_tiles_update(rt);
    /* 1a. HLOD atlases' shader-graph triangles (presentation; parents wait for them) */
    rt_hlod_gpu_bakes(rt);
    /* 1b. character bakes requested last tick land now (they wait for
     * their jobs, so this tick is the same whatever the thread timing) */
    rt_char_apply(rt);
    /* 2. ECS phases (PhysicsSync steps every resident world) */
    kly_ecs_progress(rt->ecs, rt->dt);
    /* 2b. character secondary motion on the posed rigs (legs apart, hair) */
    rt_char_secondary(rt);
    /* 3. portal traversal, before membership sees the new positions */
    kly_portal_step(rt->portals);
    /* 4. zone membership of dynamic entities */
    update_membership(rt);
    /* 5-7. active zones (physics rebases), portal and script stream inputs,
     * streaming with its residency changes */
    stream_step(rt, !rt->desc.async_streaming);
    /* saved references to zones that didn't load with them are gone now */
    kly_save_drop_unresolved(rt->save);
    /* 8. world shifts (move entities once the destination is resident) */
    uint32_t shift_events = 0;
    kly_shift_events(rt->shifts, &shift_events); /* the update's own come after these */
    rt->shift_tick_first = shift_events;
    kly_shift_update(rt->shifts, kly_runtime_time(rt));
    rt_assign_worlds(rt);
    /* 9. agents */
    kly_agents_frame(rt->agents, rt->dt);
    rt_assign_worlds(rt);
    /* characters that changed this tick start baking */
    rt_char_schedule(rt);
    /* sound emitters start and stop; loops on entities that went stop */
    rt_sound_tick_end(rt);
    rt->tick++;
    rt_session_advance(rt);
    /* the tick's save slot requests (a load replaces the game here) */
    rt_slots_tick_end(rt);
    /* 10. record / verify */
    if (rt->session) rt_session_tick(rt);
    /* the tick's timeline and shift audio cues and game sounds (presentation) */
    rt_cine_audio(rt);
    rt_shift_audio(rt, shift_events);
    rt_sound_present(rt);
}

void kly_runtime_run_ticks(KlyRuntime *rt, uint64_t count) {
    for (uint64_t i = 0; i < count; ++i) kly_runtime_tick(rt);
}

/* Settings the runtime applies itself at a frame boundary (presentation:
 * none of them touches the simulation). */
static void apply_display_settings(KlyRuntime *rt) {
    double v;
    if (rt->desc.window && kly_setting_applied(rt->settings, "display.window_mode", &v)) {
        KlyWindowMode mode = (KlyWindowMode)(uint32_t)KLY_CLAMP(v, 0.0, 2.0);
        if (kly_window_mode(rt->desc.window) != mode) kly_window_set_mode(rt->desc.window, mode);
    }
    /* render.hlod.distance multiplies the distance before coarser HLODs:
     * the screen-space error threshold shrinks by the same factor */
    double base = rt->hlod_sse_base > 0 ? rt->hlod_sse_base : 2.0;
    double mult = kly_setting_applied(rt->settings, "render.hlod.distance", &v) && v > 0 ? v : 1.0;
    if (rt->stream) kly_stream_set_sse_threshold(rt->stream, (float)(base / mult));
}

uint64_t kly_runtime_frame_min_ns(const KlyRuntime *rt) {
    double cap;
    if (!kly_setting_applied(rt->settings, "display.frame_cap", &cap) || cap < 1) return 0;
    return (uint64_t)(1e9 / cap);
}

/* Pending presentation settings, in one order wherever they apply: what
 * the player changed in the options screen, then the next-frame queue,
 * then what the runtime derives from the applied values. Idempotent (a
 * second call finds empty queues and sets the same values again), so the
 * frame boundary and a capture before a frame (kly_runtime_render_
 * offscreen, _render_to_texture) can both call it. Settings are not
 * simulation state: applying them never changes a tick's digest. */
static void save_settings(KlyRuntime *rt);

void rt_apply_pending_settings(KlyRuntime *rt) {
    if (rt->ui) rt_ui_apply_settings(rt->ui);
    kly_settings_apply_pending(rt->settings, KLY_APPLY_NEXT_FRAME);
    apply_display_settings(rt);
}

void kly_runtime_frame_boundary(KlyRuntime *rt) {
    rt_apply_pending_settings(rt);
    save_settings(rt);
    if (rt->hot_reloads.len) kly_runtime_poll_modules(rt);
    else kly_module_host_apply_pending(rt->modules);
    if (rt->assets) kly_assets_update(rt->assets);
    if (rt->assets && rt->desc.hot_reload && ++rt->asset_polls >= 30) kly_runtime_poll_assets(rt);
    if (rt->desc.hot_reload && ++rt->world_polls >= 30) rt_poll_world_environments(rt);
    rt_shaders_poll(rt);
    if (rt->audio) kly_audio_update(rt->audio);
}

uint32_t kly_runtime_poll_assets(KlyRuntime *rt) {
    if (!rt->assets) return 0;
    rt->asset_polls = 0;
    kly_assets_poll(rt->assets);
    KlyAssetType chr = (KlyAssetType)kly_char_register_importer();
    KlyAssetType graph = (KlyAssetType)kly_shader_graph_register_importers();
    KlyAssetType kmat = (KlyAssetType)kly_shader_graph_material_type();
    KlyAssetType prefab = (KlyAssetType)kly_prefab_register_importer();
    uint32_t n = 0;
    bool graphs = false;
    KlyAssetEvent ev;
    while (kly_assets_next_event(rt->assets, &ev)) {
        n++;
        KlyAssetInfo info;
        if (ev.type == KLY_ASSET_COOKED && kly_assets_info(rt->assets, ev.ref, &info) && info.type == chr)
            rt_char_asset_cooked(rt, ev.ref);
        if (ev.type == KLY_ASSET_COOKED && kly_assets_info(rt->assets, ev.ref, &info) && (info.type == graph || info.type == kmat))
            graphs = true;
        if (ev.type == KLY_ASSET_COOKED) rt_anim_asset_cooked(rt, ev.ref); /* animated models, animation graphs */
        if (ev.type == KLY_ASSET_COOKED && kly_assets_info(rt->assets, ev.ref, &info) && info.type == prefab)
            rt_scripts_prefab_cooked(rt, ev.ref);
    }
    /* recooked shader graphs and materials: pipelines swap and the loaded
     * zones' parameter blocks are rebuilt (zones and HLODs alike) */
    if (graphs) rt_terrain_offsets_reload(rt); /* the simulation's terrain: from the next tick */
    if (graphs && rt->render) {
        rt_render_materials_reload(rt->render);
        for (uint32_t i = 0; i < rt->render_zones.count; i++)
            rt_render_zone_refresh(rt->render, (RtGpuZone *)(uintptr_t)rt->render_zones.values[i]);
        rt_hlod_refresh_materials(rt);
        rt_anim_refresh_materials(rt);
        rt_movers_refresh_materials(rt);
    }
    return n;
}

/* Whether the project has any character assets (then its cooked folder
 * also gets the base files). */
static bool has_character_assets(const KlyRuntime *rt) {
    /* the project's own parts and wear (the editor compiled them there) */
    KlyStrBuf own = { 0 };
    rt_cooked_dir(rt, &own);
    kly_sb_append_c(&own, "/character/" KLY_CHAR_PROJECT_ITEMS_DIR);
    bool items = kly_fs_is_dir(kly_sb_cstr(&own));
    kly_sb_free(&own);
    if (items) return true;
    KlyAssetType chr = (KlyAssetType)kly_char_register_importer();
    for (uint32_t i = 0, n = kly_assets_count(rt->assets); i < n; ++i) {
        KlyAssetInfo info;
        if (kly_assets_at(rt->assets, i, &info) && info.type == chr) return true;
    }
    return false;
}

uint32_t kly_runtime_frame(KlyRuntime *rt, double frame_dt) {
    kly_runtime_frame_boundary(rt);
    uint32_t max = rt->desc.max_ticks_per_frame ? rt->desc.max_ticks_per_frame : 8;
    double step = 1.0 / rt->hz;
    rt->accumulator += frame_dt > 0 ? frame_dt : 0;
    uint32_t n = 0;
    while (rt->accumulator + step * 1e-6 >= step && n < max) {
        kly_runtime_tick(rt);
        rt->accumulator -= step;
        n++;
    }
    if (n == max && rt->accumulator > step) rt->accumulator = 0; /* drop what we can't catch up on */
    if (rt->accumulator < 0) rt->accumulator = 0;
    if (rt->ui) {
        int32_t w = 0, h = 0;
        if (rt->desc.window) kly_window_pixel_size(rt->desc.window, &w, &h);
        kly_runtime_ui_update(rt, (float)frame_dt, w > 0 ? (uint32_t)w : 0, h > 0 ? (uint32_t)h : 0);
    }
    if (rt->render) kly_runtime_present(rt);
    return n;
}

void kly_runtime_set_tick_while_lost(KlyRuntime *rt, bool tick) { rt->tick_while_lost = tick; }
bool kly_runtime_tick_while_lost(const KlyRuntime *rt) { return rt->tick_while_lost; }

uint32_t kly_runtime_outage_frame(KlyRuntime *rt, double frame_dt) {
    if (!rt->tick_while_lost) return 0;
    /* no window: ticks, the boundary and the UI, nothing presented */
    KlyWindow *window = rt->desc.window;
    rt->desc.window = NULL;
    uint32_t n = kly_runtime_frame(rt, frame_dt);
    rt->desc.window = window;
    return n;
}

void kly_runtime_feed_event(KlyRuntime *rt, const KlyEvent *ev) {
    if (rt->ui && rt_ui_event(rt->ui, ev)) return; /* the UI's (a menu is open) */
    if (rt_rebind_event(rt, ev)) return;          /* the answer to a listen (kly_input_listen) */
    kly_input_feed(rt->input, ev);
}

/* ---- settling ---- */

static bool views_satisfied(const KlyRuntime *rt) {
    KlyRuntime *mrt = (KlyRuntime *)rt;
    uint32_t n = kly_stream_desired(rt->stream, NULL, NULL, 0);
    kly_vec_resize(&mrt->s_keys, n);
    kly_vec_resize(&mrt->s_tiers, n);
    kly_stream_desired(rt->stream, mrt->s_keys.data, mrt->s_tiers.data, n);
    for (uint32_t i = 0; i < n; ++i) {
        if (mrt->s_tiers.data[i] < KLY_TIER_FULL) continue;
        KlyZoneStreamState st = kly_stream_zone_state(rt->stream, mrt->s_keys.data[i]);
        if (st.has_content && !st.instantiated) return false;
    }
    /* HLOD loads and bakes are presentation: they don't hold a settle (a
     * parent bake waits for its children's GPU bakes, which run in ticks) */
    return kly_stream_stats(rt->stream).zone_inflight == 0;
}

bool kly_runtime_settled(const KlyRuntime *rt) {
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i) {
        const RtView *v = &rt->views[i];
        if (v->used && (!v->has_tracker || !v->tracker.has_active)) return false;
    }
    return views_satisfied(rt);
}

/* Why a settle gave up: views without an active zone, zones wanted Full
 * and not instantiated, requests still in flight. */
static void settle_failed(const KlyRuntime *rt, uint32_t rounds) {
    uint32_t views = 0, zones = 0;
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i)
        views += rt->views[i].used && (!rt->views[i].has_tracker || !rt->views[i].tracker.has_active);
    uint32_t n = kly_stream_desired(rt->stream, NULL, NULL, 0);
    KlyZoneKey *keys = KLY_NEW_ARRAY(KlyZoneKey, n ? n : 1);
    KlyTier *tiers = KLY_NEW_ARRAY(KlyTier, n ? n : 1);
    kly_stream_desired(rt->stream, keys, tiers, n);
    for (uint32_t i = 0; i < n; ++i) {
        KlyZoneStreamState st = kly_stream_zone_state(rt->stream, keys[i]);
        zones += tiers[i] >= KLY_TIER_FULL && st.has_content && !st.instantiated;
    }
    kly_free(keys);
    kly_free(tiers);
    KlyStreamStats s = kly_stream_stats(rt->stream);
    kly_log_warn("runtime: streaming did not settle in %u rounds (%u views without an active zone, %u zones not "
                 "instantiated, %u zone and %u HLOD requests in flight, %u HLOD nodes stale)",
                 rounds, views, zones, s.zone_inflight, s.inflight - s.zone_inflight,
                 kly_stream_stale_count(rt->stream));
}

static bool settle_rounds(KlyRuntime *rt, uint32_t max_rounds) {
    for (uint32_t round = 0; round < max_rounds; ++round) {
        stream_step(rt, true);
        if (round > 0 && kly_runtime_settled(rt)) return true;
    }
    settle_failed(rt, max_rounds);
    return false;
}

bool kly_runtime_settle(KlyRuntime *rt, uint32_t max_rounds) {
    bool ok = settle_rounds(rt, max_rounds ? max_rounds : 1000);
    kly_save_drop_unresolved(rt->save); /* the zones that load with them are in */
    return ok;
}

static bool settle_streaming(KlyRuntime *rt, uint32_t min_rounds) {
    for (uint32_t round = 0; round < 1000; ++round) {
        if (round >= min_rounds && kly_runtime_settled(rt)) return true;
        feed_portals(rt);
        if (rt->desc.hooks.pre_stream) rt->desc.hooks.pre_stream(rt->desc.hooks.user, rt);
        feed_stream_views(rt);
        kly_stream_wait_idle(rt->stream);
        kly_stream_tick(rt->stream, kly_runtime_time(rt));
        rt_apply_residency(rt);
    }
    settle_failed(rt, 1000);
    return false;
}

bool rt_settle_streaming(KlyRuntime *rt, uint32_t min_rounds) {
    bool ok = settle_streaming(rt, min_rounds);
    kly_save_drop_unresolved(rt->save);
    return ok;
}

uint32_t kly_runtime_instantiated(const KlyRuntime *rt, KlyZoneKey *out, uint32_t cap) {
    uint32_t n = KLY_MIN(cap, rt->instantiated.len);
    if (n) memcpy(out, rt->instantiated.data, n * sizeof *out);
    return rt->instantiated.len;
}

/* ---- creation ---- */

static void load_tilesets(KlyRuntime *rt) {
    if (!rt->project_path) return;
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, rt->project_path, "tilesets");
    KlyPathList names = { 0 };
    if (kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, n, &names) {
            if (!kly_str_eq_c(kly_path_extension(kly_str(*n)), "ktiles")) continue;
            KlyStrBuf path = { 0 };
            kly_path_join(&path, kly_sb_cstr(&dir), *n);
            RtTileset *t = KLY_NEW(RtTileset);
            KlyTilesetError err;
            if (!kly_tileset_load(&t->ts, kly_sb_cstr(&path), &err)) {
                kly_log_error("%s:%u: %s", kly_sb_cstr(&path), err.line, err.msg);
                kly_tileset_free(&t->ts);
                kly_free(t);
            } else {
                t->name = kly_strdup(t->ts.name);
                t->mesh_models = KLY_NEW_ARRAY(uint64_t, t->ts.tiles.len ? t->ts.tiles.len : 1);
                t->mesh_materials = KLY_NEW_ARRAY(uint64_t, t->ts.tiles.len ? t->ts.tiles.len : 1);
                kly_vec_push(&rt->tilesets, t);
            }
            kly_sb_free(&path);
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&dir);
}

bool rt_tiles_per_cell(const KlyWorld *w, const KlyTileset *ts, int32_t out[3], KlyTilesetError *err) {
    KlyIVec3 cs = kly_world_cell_size(w);
    double c[3] = { cs.x, cs.y, cs.z };
    return kly_tileset_tiles_per_cell(ts, c, out, err);
}

/* Tile meshes are asset paths; resolve them to model GUIDs once. */
static void resolve_tile_meshes(KlyRuntime *rt) {
    if (!rt->assets) return;
    kly_vec_foreach(RtTileset *, tp, &rt->tilesets) {
        RtTileset *t = *tp;
        for (uint32_t i = 0; i < t->ts.tiles.len; ++i) {
            const char *mesh = t->ts.tiles.data[i].mesh;
            t->mesh_models[i] = mesh ? kly_assets_find(rt->assets, mesh) : 0;
            const char *mat = t->ts.tiles.data[i].material;
            t->mesh_materials[i] = mat ? kly_assets_find(rt->assets, mat) : 0;
        }
    }
}

static void add_world(KlyRuntime *rt, KlyWorld *w) {
    RtWorld *rw = KLY_NEW(RtWorld);
    rw->world = w;
    rw->entity = kly_world_entity(w);
    rw->physics_tag = RT_PHYSICS_TAG_BASE + rt->worlds.len;
    rw->tiles = kly_tile_grid_create();
    /* The world's tileset for generators: `tileset "name"` in the .kworld. */
    const KlyKdlNode *tn = kly_kdl_child(&kly_world_extras(w)->root, "tileset");
    if (tn) {
        const char *name = kly_kdl_as_str(kly_kdl_get_arg(tn, 0), NULL);
        rw->tileset = rt_tileset_find(rt, name);
        if (!rw->tileset) kly_log_warn("world %s: unknown tileset \"%s\"", kly_world_key(w), name ? name : "");
    }
    /* A grid unit that doesn't fit the world's cells leaves the world's
     * tiles unused; say so once, here, rather than per zone. */
    const RtTileset *gt = rw->tileset ? rw->tileset : rt->tilesets.len ? rt->tilesets.data[0] : NULL;
    KlyTilesetError te;
    int32_t per[3];
    if (gt && !rt_tiles_per_cell(w, &gt->ts, per, &te))
        kly_log_error("world %s: tileset \"%s\" (.ktiles) does not fit its cells: %s; tiles are not loaded",
                      kly_world_key(w), gt->name, te.msg);
    rw->terrain = kly_terrain_create(&(KlyTerrainDesc){ .world = w, .root = rt->project_path });
    rt_water_world_load(rt, rw);
    kly_vec_push(&rt->worlds, rw);
}

static bool load_input(KlyRuntime *rt) {
    rt->input_map = kly_input_map_create();
    char err[256] = { 0 };
    KlyStrBuf path = { 0 };
    const char *p = rt->desc.input_path;
    if (!p && rt->project_path) {
        kly_path_join(&path, rt->project_path, "input.kdl");
        p = kly_fs_exists(kly_sb_cstr(&path)) ? kly_sb_cstr(&path) : NULL;
    }
    bool ok;
    if (p && p[0]) {
        ok = kly_input_map_load_file(rt->input_map, p, err, sizeof err);
    } else {
        KlyKdlDoc doc;
        kly_kdl_init(&doc);
        ok = kly_kdl_parse(&doc, KLY_STR(default_input)) && kly_input_map_load_kdl(rt->input_map, &doc.root, err, sizeof err);
        kly_kdl_free(&doc);
    }
    kly_sb_free(&path);
    if (!ok) kly_log_error("runtime: input map: %s", err);
    rt->input = kly_input_create(rt->input_map);
    return ok;
}

static void master_volume_changed(KlySettings *s, const char *key, double old_value, double new_value, void *user) {
    (void)s, (void)key, (void)old_value;
    KlyRuntime *rt = user;
    if (rt->audio) kly_audio_bus_set_volume(rt->audio, KLY_AUDIO_MASTER, (float)(new_value / 100.0));
}

static void load_settings(KlyRuntime *rt) {
    rt->settings = kly_settings_create();
    kly_settings_register_engine_defaults(rt->settings);
    /* the player may opt into nudity only where the project allows it */
    if (kly_project_content(rt->project).nudity) kly_char_register_settings(rt->settings);
    rt_ui_register_language(rt); /* ui/strings/<lang>.kstrings */
    /* Capabilities the engine always has (before the user's file loads, so
     * a saved choice of them survives): the built-in FSR-style upscaler. */
    static const KlySettingCap caps[] = { { "gpu.upscaler", 1 }, { "gpu.upscaler.fsr", 1 }, { "gpu.upscaler.temporal", 1 },
                                          { "gpu.upscaler.plugin", 1 } };
    kly_settings_set_caps(rt->settings, caps, KLY_ARRAY_COUNT(caps));
    /* the game's own defaults (settings.default, shipped with a build),
     * then the player's choices over them */
    if (rt->desc.settings_default_text) {
        const char *text = rt->desc.settings_default_text;
        KlyStrBuf warn = { 0 };
        if (text[0] && !kly_settings_read_kdl(rt->settings, kly_str(text), &warn))
            kly_log_warn("runtime: the default settings are not valid KDL");
        if (warn.len) kly_log_warn("runtime: settings: %s", kly_sb_cstr(&warn));
        kly_sb_free(&warn);
    } else if (rt->project_path) {
        KlyStrBuf def = { 0 };
        kly_path_join(&def, rt->project_path, KLY_SETTINGS_DEFAULT_FILE);
        if (kly_fs_exists(kly_sb_cstr(&def))) {
            KlyStrBuf warn = { 0 };
            if (!kly_settings_load_user(rt->settings, kly_sb_cstr(&def), &warn))
                kly_log_warn("runtime: %s is not valid KDL", kly_sb_cstr(&def));
            if (warn.len) kly_log_warn("runtime: settings: %s", kly_sb_cstr(&warn));
            kly_sb_free(&warn);
        }
        kly_sb_free(&def);
    }
    const char *p = rt->desc.settings_path;
    KlyStrBuf path = { 0 };
    if (!p && rt->project_path) {
        kly_path_join(&path, rt->project_path, "settings.user");
        p = kly_sb_cstr(&path);
    }
    if (p && p[0]) {
        rt->settings_path = kly_strdup(p);
        if (kly_fs_exists(p)) {
            KlyStrBuf warn = { 0 };
            if (!kly_settings_load_user(rt->settings, p, &warn)) kly_log_warn("runtime: %s is not valid KDL", p);
            if (warn.len) kly_log_warn("runtime: settings: %s", kly_sb_cstr(&warn));
            kly_sb_free(&warn);
        }
    }
    kly_sb_free(&path);
    /* Startup is the boundary where everything applies, restart costs too. */
    for (int c = 0; c < KLY_APPLY_COUNT; ++c) kly_settings_apply_pending(rt->settings, (KlySettingApply)c);
    rt->settings_saved = kly_settings_revision(rt->settings);
}

/* The player's settings into settings.user when they changed (the options
 * screen, a script): at a frame boundary and when the game exits. */
static void save_settings(KlyRuntime *rt) {
    rt_rebind_save(rt); /* the player's bindings (input.user) */
    if (!rt->settings_path || kly_settings_revision(rt->settings) == rt->settings_saved) return;
    if (kly_settings_save_user(rt->settings, rt->settings_path)) rt->settings_saved = kly_settings_revision(rt->settings);
}

bool kly_runtime_save_settings(KlyRuntime *rt) {
    if (!rt || !rt->settings || !rt->settings_path) return false;
    save_settings(rt);
    return kly_settings_revision(rt->settings) == rt->settings_saved;
}

/* The runtime's first registrations, in the order that fixes their ids. */
static void register_core(KlyEcs *ecs) {
    kly_physics_ecs_register(ecs);
    kly_save_register_types(ecs);
    kly_register(ecs, KlyPlayer);
    kly_register(ecs, KlyDynamic);
    kly_register(ecs, KlyStaticMesh);
    kly_register(ecs, KlyCamera);
    kly_register(ecs, KlyCameraFocus);
    kly_register(ecs, KlyEnvironment);
    kly_register(ecs, KlyLight);
    kly_register(ecs, KlyLightProbe);
}

/* The player start and camera rig (and the rig's mode enum), registered
 * after every other engine component so earlier ids stay what they were. */
static void register_start(KlyEcs *ecs) {
    static const KlyEnumConst modes[] = { { "FirstPerson", KLY_CAMERA_FIRST_PERSON },
                                          { "ThirdPerson", KLY_CAMERA_THIRD_PERSON },
                                          { "Orbit", KLY_CAMERA_ORBIT } };
    KlyTypeDesc mode = { .name = "KlyCameraMode", .kind = KLY_KIND_ENUM, .size = sizeof(KlyCameraMode),
                         .align = _Alignof(KlyCameraMode), .constants = modes, .constant_count = 3,
                         .underlying = KLY_TYPE_I32 };
    if (!kly_types_find(kly_ecs_types(ecs), "KlyCameraMode")) kly_types_register(kly_ecs_types(ecs), &mode);
    if (!kly_component_lookup(ecs, "KlyPlayerStart")) kly_register(ecs, KlyPlayerStart);
    if (!kly_component_lookup(ecs, "KlyCameraRig")) kly_register(ecs, KlyCameraRig);
}

void kly_runtime_register_components(KlyEcs *ecs) {
    /* the order a runtime registers them in (creation, then its systems),
     * so ids match a runtime's as far as they can */
    if (!kly_component_lookup(ecs, "KlyRigidBody")) register_core(ecs);
    kly_anim_register_components(ecs);          /* rt_anim_create */
    if (!kly_component_lookup(ecs, "KlyCharacterBody")) kly_register(ecs, KlyCharacterBody); /* rt_physics_content_init */
    kly_timeline_register_components(ecs);      /* directors and bindings (anim, camera) */
    kly_camera_register_components(ecs);        /* virtual cameras, brains, bodies and aims */
    kly_portal_register(ecs);                   /* portals, travellers, attachments */
    kly_char_register(ecs);                     /* KlyCharacter, KlyCharacterAsset */
    kly_char_materials_register(ecs);
    kly_char_contacts_register(ecs);
    kly_agents_register_components(ecs);        /* KlyAgent (route tags are runtime-only) */
    register_start(ecs);                        /* after rt_char_create */
    kly_water_register(ecs);                    /* rt_water_init */
    kly_sound_register_components(ecs);         /* rt_sound_init */
    kly_prefab_register(ecs);                   /* KlyPrefabLink */
}

KlyRuntime *kly_runtime_create(const KlyRuntimeDesc *desc) {
    KlyRuntime *rt = KLY_NEW(KlyRuntime);
    rt->desc = desc ? *desc : (KlyRuntimeDesc){ 0 };
    rt->hz = rt->desc.tick_hz ? rt->desc.tick_hz : 60;
    rt->dt = 1.0f / (float)rt->hz;
    rt->project_path = rt->desc.project_path ? kly_strdup(rt->desc.project_path) : NULL;
    rt->desc.project_path = rt->project_path;
    rt->desc.routes = NULL; /* copied by the agents module below */
    /* borrowed strings and arrays: keep copies */
    if (rt->desc.cooked) {
        /* a cooked build: everything is prebuilt (kly/gamebuild.h) */
        rt->desc.cook_assets = rt->desc.build_modules = rt->desc.hot_reload = false;
        if (!rt->project_path) {
            kly_log_error("runtime: a cooked build needs its data folder (project_path)");
            kly_free(rt->project_path);
            kly_free(rt);
            return NULL;
        }
    }
    rt->desc.module_dir = rt->desc.module_dir ? kly_strdup(rt->desc.module_dir) : NULL;
    rt->desc.engine_include = rt->desc.engine_include ? kly_strdup(rt->desc.engine_include) : NULL;
    rt->desc.compiler = rt->desc.compiler ? kly_strdup(rt->desc.compiler) : NULL;
    if (rt->desc.static_module_count) {
        KlyStaticModule *sm = KLY_NEW_ARRAY(KlyStaticModule, rt->desc.static_module_count);
        for (uint32_t i = 0; i < rt->desc.static_module_count; ++i) {
            sm[i] = rt->desc.static_modules[i];
            sm[i].name = kly_strdup(sm[i].name ? sm[i].name : "");
        }
        rt->desc.static_modules = sm;
    } else {
        rt->desc.static_modules = NULL;
    }
    rt->desc.fonts = NULL; /* copied by the game UI (desc->fonts) */
    rt->desc.font_count = 0;
    kly_mutex_init(&rt->override_lock);
    kly_mutex_init(&rt->hlod_lock);

    if (rt->desc.workers != KLY_RUNTIME_NO_THREADS) {
        rt->jobs = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = rt->desc.workers, .name = "kly-main" });
        rt->io = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = rt->desc.io_workers ? rt->desc.io_workers : 1,
                                                      .name = "kly-io", .thread_priority = KLY_THREAD_PRIORITY_LOW });
    }
    rt->ecs = kly_ecs_create(&(KlyEcsDesc){ .jobs = rt->jobs });
    /* Registration order fixes component ids: keep it stable. */
    register_core(rt->ecs);
    rt->anim = rt_anim_create(rt); /* animation components and Anim.tick (PreUpdate) */
    rt_physics_content_init(rt);

    if (rt->project_path) {
        KlyStrBuf err = { 0 };
        rt->project = kly_project_load(rt->project_path, rt->ecs, &err);
        if (!rt->project) {
            kly_log_error("runtime: %s", kly_sb_cstr(&err));
            kly_sb_free(&err);
            kly_runtime_destroy(rt);
            return NULL;
        }
        kly_sb_free(&err);
    } else {
        rt->project = kly_project_scaffold(rt->desc.scaffold_name ? rt->desc.scaffold_name : "Untitled", NULL, rt->ecs);
    }
    load_tilesets(rt);
    for (uint32_t i = 0; i < kly_project_world_count(rt->project); ++i) add_world(rt, kly_project_world_at(rt->project, i));

    /* Designer RNG streams and simulation GUIDs derive from the world seed. */
    uint64_t seed = rt->desc.world_seed;
    if (!seed) {
        KlyWorld *sw = NULL;
        kly_project_zone_resolve(rt->project, kly_project_start_zone(rt->project), &sw);
        if (!sw && kly_project_world_count(rt->project)) sw = kly_project_world_at(rt->project, 0);
        seed = sw ? kly_world_seed(sw) : 0;
    }
    kly_rng_set_world_seed(seed);
    kly_guid_set_seed(rt->ecs, kly_hash_combine(seed, kly_hash_cstr("runtime.guid")), 0);

    rt->save = kly_save_create(rt->ecs);
    kly_save_exclude_component(rt->save, KLY_ID(KlyPhysicsHandle));
    rt->agents = kly_agents_create(&(KlyAgentsDesc){ .ecs = rt->ecs, .routes = desc ? desc->routes : NULL,
                                                     .world_seed = seed, .synchronous = rt->desc.agents_synchronous });
    kly_agents_attach_save(rt->agents, rt->save);
    load_settings(rt);
    rt->desc.settings_default_text = NULL; /* borrowed: read once, above */
    load_input(rt);
    rt_rebind_init(rt); /* the player's bindings over the project's */
    rt->physics = kly_physics_create(&(KlyPhysicsDesc){ .jobs = rt->jobs });
    if (!rt->physics) {
        kly_log_error("runtime: physics backend unavailable (only one KlyPhysics per process)");
        kly_runtime_destroy(rt);
        return NULL;
    }
    rt->zonegen = kly_zone_gen_registry_create();
    /* terrain layer materials' static vertex offsets shape the physics
     * heightfields, so a world with them needs the assets even headless */
    bool layer_materials = false;
    kly_vec_foreach(RtWorld *, rw, &rt->worlds) {
        const KlyTerrainSettings *ts = (*rw)->terrain ? kly_terrain_settings((*rw)->terrain) : NULL;
        for (uint32_t l = 0; ts && l < ts->layer_count; ++l) layer_materials = layer_materials || ts->layers[l].material;
    }
    if (rt->project_path && (rt->desc.assets || rt->desc.cook_assets || rt->desc.renderer || layer_materials)) {
        kly_char_register_importer(); /* .kchar files are assets */
        kly_prefab_register_importer(); /* .kprefab */
        kly_shader_graph_register_importers(); /* .kgraph and .kmat */
        /* graphs in neither cache cook without SPIR-V and compile in the
         * background (runtime_shaders.c): startup never waits for slangc */
        kly_shader_graph_set_cook_compiles(false);
        KlyStrBuf shaders = { 0 };
        if (!rt->desc.cooked) {
            kly_path_join(&shaders, rt->project_path, ".klyto/shaders");
            kly_shader_graph_set_cache_dir(kly_sb_cstr(&shaders)); /* graph cooks compile with slangc into it */
            kly_sb_clear(&shaders);
            kly_path_join(&shaders, rt->project_path, "shaders/compiled");
            kly_shader_graph_set_shipped_dir(kly_sb_cstr(&shaders)); /* committed SPIR-V: no slangc on a fresh copy */
        }
        if (rt->desc.cook_assets) kly_module_export_blends(rt->project_path, NULL, NULL); /* .blend files, through Blender */
        KlyStrBuf index = { 0 }, cooked = { 0 };
        if (rt->desc.cooked) {
            /* a cooked build's graphs carry their SPIR-V: never compiled here */
            kly_path_join(&index, rt->project_path, KLY_GAME_BUILD_ASSET_INDEX);
            rt_cooked_dir(rt, &cooked);
        }
        rt->assets = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = rt->project_path, .jobs = rt->io,
                                                        .index_path = index.len ? kly_sb_cstr(&index) : NULL,
                                                        .cooked_dir = cooked.len ? kly_sb_cstr(&cooked) : NULL });
        kly_sb_free(&index);
        kly_sb_free(&cooked);
        kly_sb_free(&shaders);
        if (!rt->assets && rt->desc.cooked) {
            kly_log_error("runtime: the cooked build in %s has no usable asset index", rt->project_path);
            kly_runtime_destroy(rt);
            return NULL;
        }
        if (rt->assets) {
            kly_assets_set_current(rt->assets);
            if (rt->desc.cook_assets) {
                kly_assets_cook(rt->assets);
                kly_assets_wait(rt->assets);
            }
            resolve_tile_meshes(rt);
            rt_anim_load_assets(rt, rt->anim);
            /* before any zone loads: heightfield bodies are built once, with them */
            kly_vec_foreach(RtWorld *, rw, &rt->worlds) rt_terrain_offsets_setup(rt, *rw);
        }
    }
    rt_anim_load_files(rt, rt->anim);
    rt_cine_create(rt); /* Camera.tick: PreRender, after the character controllers' pull */
    if (rt->desc.renderer) rt->render = rt_render_create(rt->assets, rt->desc.window);
    if (rt->desc.cook_assets && !compile_shift_shaders(rt)) {
        kly_runtime_destroy(rt);
        return NULL;
    }
    if (rt->desc.audio) rt->audio = kly_audio_create(&(KlyAudioDesc){ 0 });
    if (rt->audio && rt->settings) {
        /* the player's master volume: the mixer's master bus (the game's
         * own buses, which are simulation state, sit under it) */
        double v = 100;
        kly_setting_applied(rt->settings, "audio.master_volume", &v);
        master_volume_changed(rt->settings, "audio.master_volume", v, v, rt);
        kly_settings_on_change(rt->settings, "audio.master_volume", master_volume_changed, rt);
    }
    rt_game_api_init(rt);
    rt->modules = kly_module_host_create(&(KlyModuleHostDesc){ .ecs = rt->ecs, .first_module_id = RT_GAME_MODULE_BASE,
                                                               .user = &rt->game_api, .zone_generators = rt->zonegen });

    rt->portals = kly_portal_system_create(&(KlyPortalSystemDesc){
        .project = rt->project, .physics = portal_physics, .resolve_face = rt->assets ? portal_face : NULL,
        .on_cross = portal_crossed, .user = rt });
    rt_tiles_register_section(rt);
    /* Foliage is stored per zone; worlds with foliage rules need the section. */
    rt->terrain_section = (KlyTerrainSectionHook){ terrain_of_world, rt };
    kly_vec_foreach(RtWorld *, rw, &rt->worlds) if ((*rw)->terrain && kly_terrain_settings((*rw)->terrain)->foliage_count) {
        kly_terrain_register_foliage_section(rt->project, &rt->terrain_section);
        break;
    }
    /* The project's streaming settings (project.kproj; 0 = the streamer's default). */
    KlyProjectStreaming ps = kly_project_streaming(rt->project);
    KlyStreamDesc sd = { .project = rt->project, .jobs = rt->io, .presentation = rt->render != NULL,
                         .max_inflight = ps.max_inflight, .prediction_s = ps.prediction_s,
                         .view_distance_m = ps.view_distance_m, .hlod_error_m = ps.hlod_error_m,
                         .sse_threshold_px = ps.sse_threshold_px, .fade_s = ps.fade_s,
                         .budget_full = (size_t)ps.budget_full_mb << 20, .budget_prefetch = (size_t)ps.budget_prefetch_mb << 20,
                         .budget_lod = (size_t)ps.budget_lod_mb << 20 };
    rt->hlod_sse_base = ps.sse_threshold_px;
    rt_loader_init(rt, &sd.loader);
    rt->stream = kly_stream_create(&sd);
    rt_save_init(rt);
    rt_hlod_hidden_init(rt);
    rt->shifts = kly_shift_system_create(&(KlyShiftSystemDesc){ .portals = rt->portals, .streamer = rt->stream,
                                                                .load_effect = shift_effect, .user = rt });
    kly_shift_set_current(rt->shifts);
    kly_shift_attach_save(rt->shifts, rt->save); /* shifts in flight resume after a load */
    /* rig state outside the components (overlay rests), skipped signals, the cameras' last outputs */
    if (kly_runtime_anim(rt)) kly_anim_attach_save(kly_runtime_anim(rt), rt->save);
    if (kly_runtime_timeline(rt)) kly_timeline_attach_save(kly_runtime_timeline(rt), rt->save);
    if (rt->cams) kly_camera_attach_save(rt->cams, rt->save);

    rt->q_dynamic = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyDynamic), KLY_ACCESS_NONE, KLY_OPER_AND }, { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND } } });
    rt->q_agents = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyAgent), KLY_ACCESS_NONE, KLY_OPER_AND }, { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND },
        { KLY_ID(KlyDynamic), KLY_ACCESS_NONE, KLY_OPER_NOT } } });
    rt->q_env = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyEnvironment), KLY_ACCESS_READ, KLY_OPER_AND } } });
    rt->q_lights = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyLight), KLY_ACCESS_READ, KLY_OPER_AND } } });
    rt->q_probes = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyLightProbe), KLY_ACCESS_READ, KLY_OPER_AND } } });
    rt->q_needs_world = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { kly_pair_wildcard(KLY_ID(InZone)), KLY_ACCESS_NONE, KLY_OPER_AND },
        { kly_pair_wildcard(KLY_ID(InWorld)), KLY_ACCESS_NONE, KLY_OPER_NOT } } });

    KlySystemDesc player = { .name = "Runtime.player", .phase = KLY_PHASE_UPDATE, .fn = player_system, .ctx = rt,
                             .module = RT_MODULE_TAG };
    player.query.terms[0] = (KlyTerm){ KLY_ID(KlyPlayer), KLY_ACCESS_READ, KLY_OPER_AND };
    player.query.terms[1] = (KlyTerm){ KLY_ID(KlyTransform), KLY_ACCESS_WRITE, KLY_OPER_AND };
    player.query.terms[2] = (KlyTerm){ KLY_ID(KlyCharacterBody), KLY_ACCESS_WRITE, KLY_OPER_OPTIONAL };
    kly_system_register(rt->ecs, &player);

    /* Characters: KlyCharacter, KlyCharacterAsset and their bakes (after
     * every engine component, so earlier ids stay what they were). */
    rt->char_bakes = rt_char_create(rt);
    register_start(rt->ecs); /* the player start and camera rig the editor places */
    /* water volumes and buoyancy (after the player start, for the same reason) */
    rt_water_init(rt);
    /* sounds from game code: the Sound Emitter (after water, for the same
     * reason) and the sound save chunk; save slots */
    rt_sound_init(rt);
    rt_slots_init(rt);
    kly_prefab_register(rt->ecs); /* KlyPrefabLink, on instances the editor placed (after water, the same way) */
    if (rt->assets && rt->desc.cook_assets && has_character_assets(rt)) rt_char_cook_base(rt);

    /* Game modules register their components and systems before any zone
     * (whose files use them) loads. */
    if (rt->desc.build_modules || rt->desc.static_module_count || rt->desc.cooked) kly_runtime_load_project_modules(rt);
    if (rt->desc.cooked && rt->modules_missing) {
        kly_log_error("runtime: the cooked build in %s is missing %u game module(s)", rt->project_path, rt->modules_missing);
        kly_runtime_destroy(rt);
        return NULL;
    }

    if (desc && desc->ui) rt->ui = rt_ui_create(rt, desc->fonts, desc->font_count);

    /* Without baked HLODs on disk, bake every zone's in the background. */
    if (rt->render)
        kly_vec_foreach(RtWorld *, rw, &rt->worlds)
            for (uint32_t i = 0, n = kly_world_zone_count((*rw)->world); i < n; ++i)
                kly_stream_zone_changed(rt->stream, (*rw)->world, kly_world_zone_at((*rw)->world, i));
    return rt;
}

void kly_runtime_destroy(KlyRuntime *rt) {
    if (!rt) return;
    if (rt->settings) save_settings(rt);
    rt_scripts_shutdown(rt); /* zones unloading below don't call on_destroy */
    rt_ui_destroy(rt->ui); /* its bindings read the ECS */
    rt->ui = NULL;
    rt_ui_script_free(rt);
    rt_session_free(rt);
    if (rt->shifts && kly_shift_current() == rt->shifts) kly_shift_set_current(NULL);
    kly_shift_system_destroy(rt->shifts);
    /* Uninstantiates every zone through the loader (saves, agents, ECS). */
    kly_stream_destroy(rt->stream);
    rt->stream = NULL;
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i) {
        if (rt->views[i].has_tracker) kly_zone_tracker_fini(&rt->views[i].tracker);
        kly_free(rt->views[i].camera_name);
    }
    while (rt->implicit.len) rt_implicit_unload(rt, rt->implicit.len - 1);
    kly_vec_free(&rt->implicit);
    if (rt->ecs) rt_physics_content_fini(rt);
    if (rt->ecs) rt_water_fini(rt);
    if (rt->portals) kly_portal_ghosts_clear(rt->portals); /* while the physics worlds live */
    kly_portal_system_destroy(rt->portals);
    rt_modules_fini(rt);
    kly_module_host_destroy(rt->modules);
    rt_scripts_destroy(rt);
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        RtWorld *rw = *rwp;
        physics_release(rt, rw);
        rt_render_terrain_release(rt->render, rw->terrain);
        kly_terrain_destroy(rw->terrain);
        kly_terrain_offsets_release(rw->offsets_next);
        kly_vec_free(&rw->zones);
        kly_map_free(&rw->zone_slot);
        kly_tile_grid_destroy(rw->tiles);
        if (rw->env_file) kly_kdl_free(rw->env_file);
        kly_free(rw->env_file);
        kly_free(rw->celestial);
        rt_water_world_free(rw);
        kly_free(rw);
    }
    kly_vec_free(&rt->worlds);
    kly_agents_destroy(rt->agents);
    /* the chunks of systems that outlive the save */
    if (kly_runtime_anim(rt)) kly_anim_attach_save(kly_runtime_anim(rt), NULL);
    if (kly_runtime_timeline(rt)) kly_timeline_attach_save(kly_runtime_timeline(rt), NULL);
    if (rt->cams) kly_camera_attach_save(rt->cams, NULL);
    kly_save_destroy(rt->save);
    if (rt->q_dynamic) kly_query_free(rt->ecs, rt->q_dynamic);
    if (rt->q_agents) kly_query_free(rt->ecs, rt->q_agents);
    if (rt->q_needs_world) kly_query_free(rt->ecs, rt->q_needs_world);
    if (rt->q_env) kly_query_free(rt->ecs, rt->q_env);
    if (rt->q_lights) kly_query_free(rt->ecs, rt->q_lights);
    if (rt->q_probes) kly_query_free(rt->ecs, rt->q_probes);
    rt_sound_fini(rt);   /* voices (audio), its query (ECS) */
    rt_slots_fini(rt);
    rt_cine_destroy(rt); /* sphere shapes (physics), voices (audio), queries (ECS) */
    kly_physics_destroy(rt->physics);
    kly_zone_gen_registry_destroy(rt->zonegen);
    kly_project_destroy(rt->project);
    rt_char_destroy(rt, rt->char_bakes); /* waits for its bakes; before the anim library and the renderer */
    rt->char_bakes = NULL;
    rt_movers_destroy(rt); /* before the ECS (its query) and the renderer (its zones) */
    rt_hlod_hidden_free(rt); /* its query too */
    rt_placements_free(rt);
    rt_anim_destroy(rt, rt->anim); /* before the ECS (queries) and the renderer (GPU instances) */
    rt->anim = NULL;
    kly_ecs_destroy(rt->ecs);
    /* HLOD bakes and GPU zones are gone with the streamer; free the rest. */
    for (uint32_t i = 0; i < rt->hlod_baked.count; ++i) rt_render_hlod_free((RtHlodMesh *)(uintptr_t)rt->hlod_baked.values[i]);
    kly_map_free(&rt->hlod_baked);
    kly_map_free(&rt->hlod_handles);
    kly_map_free(&rt->render_zones);
    rt_shaders_destroy(rt); /* joins its compiles */
    rt_render_destroy(rt->render);
    if (rt->assets) {
        if (kly_assets_current() == rt->assets) kly_assets_set_current(NULL);
        kly_assets_close(rt->assets);
    }
    kly_audio_destroy(rt->audio);
    kly_settings_destroy(rt->settings);
    rt_rebind_free(rt);
    kly_input_destroy(rt->input);
    kly_input_map_destroy(rt->input_map);
    kly_vec_foreach(RtTileset *, tp, &rt->tilesets) {
        kly_tileset_free(&(*tp)->ts);
        kly_free((*tp)->name);
        kly_free((*tp)->mesh_models);
        kly_free((*tp)->mesh_materials);
        kly_free(*tp);
    }
    kly_vec_free(&rt->tilesets);
    for (uint32_t i = 0; i < rt->overrides.count; ++i) kly_free((char *)(uintptr_t)rt->overrides.values[i]);
    kly_map_free(&rt->overrides);
    kly_vec_free(&rt->instantiated);
    kly_vec_free(&rt->events);
    kly_vec_free(&rt->s_ents);
    kly_vec_free(&rt->s_pos);
    kly_vec_free(&rt->s_old_zone);
    kly_vec_free(&rt->s_assign);
    kly_vec_free(&rt->s_guid);
    kly_vec_free(&rt->s_ids);
    kly_vec_free(&rt->s_anon);
    kly_vec_free(&rt->s_keys);
    kly_vec_free(&rt->load_portal_zones);
    kly_vec_free(&rt->load_ghosts);
    kly_vec_free(&rt->s_tiers);
    kly_vec_free(&rt->s_draw);
    kly_vec_free(&rt->s_envs);
    kly_vec_free(&rt->s_lights);
    kly_vec_free(&rt->s_probes);
    kly_vec_free(&rt->sky_cache);
    kly_map_free(&rt->render_targets);
    kly_vec_free(&rt->s_hlod);
    kly_vec_free(&rt->hlod_drawn);
    kly_vec_free(&rt->s_hlod_now);
    kly_vec_free(&rt->s_fading);
    kly_vec_free(&rt->s_new_implicit);
    kly_vec_foreach(RtHlodMesh *, m, &rt->hlod_retired) rt_render_hlod_free(*m);
    kly_vec_free(&rt->hlod_retired);
    if (rt->jobs) kly_jobs_destroy(rt->jobs);
    if (rt->io) kly_jobs_destroy(rt->io);
    kly_mutex_destroy(&rt->override_lock);
    kly_mutex_destroy(&rt->hlod_lock);
    kly_free(rt->settings_path);
    kly_free(rt->project_path);
    kly_free((char *)rt->desc.engine_include);
    kly_free((char *)rt->desc.compiler);
    kly_free((char *)rt->desc.module_dir);
    for (uint32_t i = 0; i < rt->desc.static_module_count; ++i) kly_free((char *)rt->desc.static_modules[i].name);
    kly_free((KlyStaticModule *)rt->desc.static_modules);
    kly_free(rt);
}
