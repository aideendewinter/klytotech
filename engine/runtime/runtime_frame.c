/* Frames: the camera of a view, the zones it draws (instantiated zones from
 * their cooked batches, everything else from the HLOD cut the streamer
 * selected) with camera-relative offsets, and the portal hook. Rendering is
 * presentation only: it reads simulation state and never changes it. */
#include "runtime_internal.h"

#include <math.h>

#define RT_EYE_HEIGHT 1.6f

bool rt_view_camera(const KlyRuntime *rt, uint32_t view, uint32_t width, uint32_t height, bool present,
                    KlyRuntimeFrameView *out) {
    if (view >= KLY_RUNTIME_MAX_VIEWS || !rt->views[view].used) return false;
    const RtView *v = &rt->views[view];
    KlyEntity e = v->focus_guid ? kly_entity_by_guid(rt->ecs, v->focus_guid)
                                : v->camera_guid ? kly_entity_by_guid(rt->ecs, v->camera_guid) : KLY_ENTITY_NULL;
    KlyWorld *w;
    KlyGlobalPos g;
    if (!e || !kly_runtime_entity_global(rt, e, &w, &g)) return false;
    const KlyTransform *t = kly_get(rt->ecs, e, KlyTransform);
    const KlyCamera *cam = kly_get(rt->ecs, e, KlyCamera);
    KlyQuat rot = kly_quat_norm(t->rot);
    double fov_deg = cam && cam->fov_deg > 0 ? cam->fov_deg : kly_setting_get_float(rt->settings, "display.fov");
    float znear = cam && cam->near_m > 0 ? cam->near_m : 0.1f, zfar = cam && cam->far_m > 0 ? cam->far_m : 4000.0f;
    KlyCameraState cs;
    bool brain = rt->cams && kly_has(rt->ecs, e, KlyCameraBrain) &&
                 (present ? kly_camera_brain_present(rt->cams, e, kly_runtime_alpha(rt), &cs) : kly_camera_state(rt->cams, e, &cs));
    if (brain) {
        /* the brain's output (its lens wins over KlyCamera's) */
        g.local = kly_v3_add(g.local, kly_v3_sub(cs.pos, t->pos));
        rot = kly_quat_norm(cs.rot);
        if (cs.fov_deg > 0) fov_deg = cs.fov_deg;
        if (cs.near_m > 0) znear = cs.near_m;
        if (cs.far_m > 0) zfar = cs.far_m;
    } else if (!cam) {
        /* a focus entity (the player) carries the eye at eye height */
        g.local.y += RT_EYE_HEIGHT;
    }
    if (!(fov_deg > 0)) fov_deg = 70;
    out->world = w;
    out->camera = kly_world_pos_normalize(w, g);
    out->rot = rot;
    out->fov_y_rad = (float)(fov_deg * KLY_DEG2RAD);
    out->width = width;
    out->height = height;
    /* Camera-relative: the view only rotates. */
    out->view = kly_mat4_from_quat(kly_quat_conj(rot));
    out->proj = kly_mat4_perspective(out->fov_y_rad, height ? (float)width / (float)height : 1.0f, znear, zfar);
    return true;
}

bool kly_runtime_camera(const KlyRuntime *rt, uint32_t view, uint32_t width, uint32_t height,
                        KlyRuntimeFrameView *out) {
    return rt_view_camera(rt, view, width, height, true, out);
}

/* ---- environment and focus (presentation only) ---- */

static KlyVec3 kdl_v3(const KlyKdlNode *n, KlyVec3 dflt) {
    if (!n) return dflt;
    return kly_v3((float)kly_kdl_as_float(kly_kdl_get_arg(n, 0), dflt.x), (float)kly_kdl_as_float(kly_kdl_get_arg(n, 1), dflt.y),
                  (float)kly_kdl_as_float(kly_kdl_get_arg(n, 2), dflt.z));
}

/* The world file's `environment` node (see KlyEnvironment in runtime.h). */
static void world_environment(KlyWorld *w, RtEnvironment *out) {
    memset(out, 0, sizeof *out);
    out->world = w;
    const KlyKdlNode *env = kly_kdl_child(&kly_world_extras(w)->root, "environment");
    if (!env) return;
    const KlyKdlNode *fog = kly_kdl_child(env, "fog");
    if (fog) {
        out->fog.density = (float)kly_kdl_as_float(kly_kdl_get_prop(fog, "density"), 0);
        out->fog.height_falloff = (float)kly_kdl_as_float(kly_kdl_get_prop(fog, "height_falloff"), 0);
        out->fog.base_height = (float)kly_kdl_as_float(kly_kdl_get_prop(fog, "base_height"), 0);
        out->fog.anisotropy = (float)kly_kdl_as_float(kly_kdl_get_prop(fog, "anisotropy"), 0.6);
        out->fog.distance = (float)kly_kdl_as_float(kly_kdl_get_prop(fog, "distance"), 0);
        out->fog.albedo = kdl_v3(kly_kdl_child(fog, "albedo"), kly_v3(0, 0, 0));
    }
    const KlyKdlNode *ex = kly_kdl_child(env, "exposure");
    if (ex) out->exposure = (float)kly_kdl_as_float(kly_kdl_get_arg(ex, 0), 0);
}

/* World file defaults, overridden by the winning KlyEnvironment component
 * of each world (highest priority, then lowest GUID: independent of
 * iteration order). */
static void collect_environments(KlyRuntime *rt, RtFrame *f) {
    kly_vec_clear(&rt->s_envs);
    for (uint32_t i = 0; i < f->zone_count + 1; ++i) {
        KlyWorld *w = i == 0 ? f->world : f->zones[i - 1].world;
        bool have = false;
        kly_vec_foreach(RtEnvironment, e, &rt->s_envs) have |= e->world == w;
        if (!w || have) continue;
        RtEnvironment env;
        world_environment(w, &env);
        kly_vec_push(&rt->s_envs, env);
    }
    uint32_t n = rt->s_envs.len;
    int32_t *prio = KLY_NEW_ARRAY(int32_t, n ? n : 1);
    uint64_t *guid = KLY_NEW_ARRAY(uint64_t, n ? n : 1);
    bool *set = KLY_NEW_ARRAY(bool, n ? n : 1);
    KlyIter it = kly_query_iter(rt->ecs, rt->q_env);
    while (kly_query_next(&it)) {
        const KlyEnvironment *ev = kly_field(&it, KlyEnvironment, 0);
        for (uint32_t r = 0; r < it.count; ++r) {
            KlyWorld *w;
            KlyGlobalPos g;
            if (!kly_runtime_entity_global(rt, it.entities[r], &w, &g)) continue;
            uint64_t id = kly_entity_guid(rt->ecs, it.entities[r]);
            for (uint32_t k = 0; k < n; ++k) {
                if (rt->s_envs.data[k].world != w) continue;
                if (set[k] && (ev[r].priority < prio[k] || (ev[r].priority == prio[k] && id >= guid[k]))) continue;
                set[k] = true;
                prio[k] = ev[r].priority;
                guid[k] = id;
                RtEnvironment *e = &rt->s_envs.data[k];
                e->fog = (KlyRenderFog){ .density = ev[r].fog_density, .height_falloff = ev[r].fog_height_falloff,
                                         .base_height = ev[r].fog_base_height, .anisotropy = ev[r].fog_anisotropy,
                                         .albedo = ev[r].fog_albedo, .distance = ev[r].fog_distance };
                e->exposure = ev[r].exposure;
            }
        }
    }
    kly_free(prio);
    kly_free(guid);
    kly_free(set);
    f->environments = rt->s_envs.data;
    f->environment_count = rt->s_envs.len;
}

static KlyRenderFocus camera_focus(const KlyRuntime *rt, uint32_t view);

bool kly_runtime_environment(KlyRuntime *rt, uint32_t view, KlyRuntimeEnvironment *out) {
    KlyRuntimeFrameView cv;
    if (!kly_runtime_camera(rt, view, 16, 16, &cv)) return false;
    RtFrame f = { .world = cv.world };
    collect_environments(rt, &f);
    KlyRenderFocus focus = camera_focus(rt, view);
    const RtEnvironment *e = f.environment_count ? &f.environments[0] : NULL;
    *out = (KlyRuntimeEnvironment){ .focus_distance = focus.distance, .focus_range = focus.range, .focus_max_blur = focus.max_blur };
    if (e) {
        out->fog_density = e->fog.density;
        out->fog_height_falloff = e->fog.height_falloff;
        out->fog_base_height = e->fog.base_height;
        out->fog_anisotropy = e->fog.anisotropy;
        out->fog_albedo = e->fog.albedo;
        out->fog_distance = e->fog.distance;
        out->exposure = e->exposure;
    }
    return true;
}

/* Depth of field from the view's camera (or focus) entity. */
static KlyRenderFocus camera_focus(const KlyRuntime *rt, uint32_t view) {
    KlyRenderFocus out = { 0 };
    const RtView *v = &rt->views[view];
    KlyEntity e = v->focus_guid ? kly_entity_by_guid(rt->ecs, v->focus_guid)
                                : v->camera_guid ? kly_entity_by_guid(rt->ecs, v->camera_guid) : KLY_ENTITY_NULL;
    const KlyCameraFocus *cf = e ? kly_get(rt->ecs, e, KlyCameraFocus) : NULL;
    if (!cf) return out;
    out.distance = cf->distance;
    out.range = cf->range;
    out.max_blur = cf->max_blur;
    KlyEntity t = cf->target ? kly_entity_by_guid(rt->ecs, cf->target) : KLY_ENTITY_NULL;
    KlyWorld *cw, *tw;
    KlyGlobalPos cg, tg;
    if (t && kly_runtime_entity_global(rt, e, &cw, &cg) && kly_runtime_entity_global(rt, t, &tw, &tg) && cw == tw) {
        if (!kly_get(rt->ecs, e, KlyCamera)) cg.local.y += RT_EYE_HEIGHT; /* the eye, as kly_runtime_camera places it */
        KlyDVec3 a = kly_world_pos_to_d(cw, cg), b = kly_world_pos_to_d(tw, tg);
        double dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
        out.distance = (float)sqrt(dx * dx + dy * dy + dz * dz);
    }
    return out;
}

typedef struct HookCtx {
    KlyRuntime *rt;
    const KlyRuntimeFrameView *main;
} HookCtx;

static void views_hook(void *user, KlyRenderGraph *g) {
    HookCtx *h = user;
    h->rt->desc.hooks.render_views(h->rt->desc.hooks.user, h->rt, g, h->main);
}

/* Whether two HLOD nodes cover overlapping cells (one contains the other). */
static bool hlod_overlaps(KlyHlodKey a, KlyHlodKey b) {
    if (a.world != b.world) return false;
    while (a.level < b.level) a = kly_hlod_parent(a);
    while (b.level < a.level) b = kly_hlod_parent(b);
    return kly_iv3_eq(a.block, b.block);
}

static bool hlod_in(const KlyHlodKey *keys, uint32_t n, KlyHlodKey k) {
    for (uint32_t i = 0; i < n; ++i)
        if (keys[i].world == k.world && keys[i].level == k.level && kly_iv3_eq(keys[i].block, k.block)) return true;
    return false;
}

static KlyIVec3 node_origin(KlyHlodKey k) {
    return kly_iv3(k.block.x * (1 << k.level), k.block.y * (1 << k.level), k.block.z * (1 << k.level));
}

/* Coverage for a KlyViewZone: 0 means fully drawn, so an alpha of 0 (shown
 * for its first frame, before the fade starts) becomes a sliver. */
static float coverage(float alpha) { return alpha >= 1.0f ? 0.0f : KLY_MAX(alpha, 1e-4f); }

/* Fills f's zone list (every resident world: portal views may look into
 * any), portal surfaces and the blending shift (main thread).
 *
 * Cross-fades (temporal dither, stream.h fade state): a Full zone fading in
 * draws with its alpha and its level-0 HLOD with the complementary pattern
 * (with no LOD drawn behind it, the zone shows fully);
 * an HLOD node fading in draws with its alpha, and the nodes it replaces
 * (drawn last frame, still resident, no longer selected) keep drawing with
 * the complement until every overlapping replacement is fully in. */
static void collect_zones(KlyRuntime *rt, const KlyRuntimeFrameView *cv, RtFrame *f) {
    kly_vec_clear(&rt->s_draw);
    kly_vec_clear(&rt->s_fading);
    kly_vec_clear(&rt->s_hlod_now);
    kly_vec_foreach(KlyZoneKey, k, &rt->instantiated) {
        KlyWorld *w;
        KlyZoneKey key = kly_project_zone_resolve(rt->project, *k, &w);
        RtGpuZone *gz = (RtGpuZone *)(uintptr_t)kly_map_get_or(&rt->render_zones, key, 0);
        if (!gz || !rt_render_zone_resident(gz)) continue; /* its LOD stays until it is on the GPU */
        KlyZoneStreamState st = kly_stream_zone_state(rt->stream, key);
        KlyIVec3 anchor = kly_world_zone_anchor(w, key);
        float alpha = st.fade.draw_full ? st.fade.full_alpha : 1.0f;
        kly_vec_push(&rt->s_draw, ((RtDrawZone){ w, gz, anchor, coverage(alpha), false }));
        if (alpha < 1.0f) kly_vec_push(&rt->s_fading, ((RtFading){ kly_hlod_key(w, anchor, 0), alpha, rt->s_draw.len - 1 }));
    }
    uint32_t n = kly_stream_hlod_selected(rt->stream, NULL, 0);
    kly_vec_resize(&rt->s_hlod, n);
    kly_stream_hlod_selected(rt->stream, rt->s_hlod.data, n);
    kly_vec_foreach(KlyHlodKey, k, &rt->s_hlod) {
        if (!kly_stream_hlod_resident(rt->stream, *k)) continue;
        float fade = 0.0f;
        bool complement = false;
        KlyZoneKey z = k->level == 0 ? kly_world_zone_at_cell(k->world, k->block) : 0;
        KlyZoneStreamState st = z ? kly_stream_zone_state(rt->stream, z) : (KlyZoneStreamState){ 0 };
        RtGpuZone *full = z && st.instantiated ? (RtGpuZone *)(uintptr_t)kly_map_get_or(&rt->render_zones, z, 0) : NULL;
        if (full && !rt_render_zone_resident(full)) {
            /* the zone's geometry is still uploading: its LOD shows in full */
        } else if (z && st.instantiated) {
            /* the LOD side of a Full zone's fade */
            if (!st.fade.draw_lod) continue;
            fade = st.fade.draw_full ? 1.0f - st.fade.full_alpha : 0.0f;
            complement = fade > 0.0f && fade < 1.0f;
            if (fade >= 1.0f) fade = 0.0f;
        } else {
            float alpha = kly_stream_hlod_alpha(rt->stream, *k);
            fade = coverage(alpha);
            if (alpha < 1.0f) kly_vec_push(&rt->s_fading, ((RtFading){ *k, alpha, UINT32_MAX }));
        }
        RtGpuZone *gz = rt_hlod_gpu(rt, *k);
        if (!gz) continue;
        kly_vec_push(&rt->s_draw, ((RtDrawZone){ k->world, gz, node_origin(*k), fade, complement }));
        kly_vec_push(&rt->s_hlod_now, *k);
    }
    /* nodes being replaced: fade out against the least faded-in replacement */
    kly_vec_foreach(KlyHlodKey, k, &rt->hlod_drawn) {
        if (hlod_in(rt->s_hlod.data, rt->s_hlod.len, *k) || !kly_stream_hlod_resident(rt->stream, *k)) continue;
        float m = 1.0f;
        kly_vec_foreach(RtFading, fd, &rt->s_fading) if (hlod_overlaps(fd->key, *k)) m = KLY_MIN(m, fd->alpha);
        if (m >= 1.0f) continue;
        RtGpuZone *gz = rt_hlod_gpu(rt, *k);
        if (!gz) continue;
        float fade = 1.0f - m;
        kly_vec_push(&rt->s_draw, ((RtDrawZone){ k->world, gz, node_origin(*k), fade >= 1.0f ? 0.0f : fade, fade < 1.0f }));
        kly_vec_push(&rt->s_hlod_now, *k);
    }
    /* A Full zone with no LOD drawn behind it shows fully: never a gap. */
    kly_vec_foreach(RtFading, fd, &rt->s_fading) {
        if (fd->draw == UINT32_MAX) continue;
        bool behind = false;
        kly_vec_foreach(KlyHlodKey, k, &rt->s_hlod_now) behind |= hlod_overlaps(fd->key, *k);
        if (!behind) rt->s_draw.data[fd->draw].fade = 0.0f;
    }
    kly_vec_clear(&rt->hlod_drawn);
    kly_vec_foreach(KlyHlodKey, k, &rt->s_hlod_now) kly_vec_push(&rt->hlod_drawn, *k);
    KlyIVec3 cs = kly_world_cell_size(cv->world);
    f->world = cv->world;
    f->rot = cv->rot;
    f->near_m = 0.1f;
    f->portals = kly_portal_surfaces(rt->portals, &f->portal_count);
    f->settings = rt->settings;
    KlyShift sh = kly_shift_active(rt->shifts);
    f->shifting = sh && kly_shift_blend(rt->shifts, sh, kly_runtime_time(rt), &f->blend);
    f->view = cv->view;
    f->proj = cv->proj;
    f->camera_cell = cv->camera.cell;
    f->camera_local = cv->camera.local;
    f->cell_size = kly_dv3(cs.x, cs.y, cs.z);
    rt_anim_draw_zones(rt, &rt->s_draw);
    rt_movers_draw_zones(rt, &rt->s_draw);
    rt_placements_prev(rt, rt->s_draw.data, rt->s_draw.len, kly_runtime_time(rt));
    f->zones = rt->s_draw.data;
    f->zone_count = rt->s_draw.len;
    f->width = cv->width;
    f->height = cv->height;
    f->clear_color = kly_v4(0.45f, 0.6f, 0.8f, 1.0f);
    f->time_s = (float)kly_runtime_time(rt);
    RtWorld *rw = rt_world(rt, cv->world);
    f->terrain = rw ? rw->terrain : NULL;
    f->camera_world = kly_world_pos_to_d(cv->world, cv->camera);
}

static bool frame_for(KlyRuntime *rt, uint32_t width, uint32_t height, KlyRuntimeFrameView *cv, RtFrame *f,
                      HookCtx *hc) {
    if (!rt->render || !kly_runtime_camera(rt, 0, width, height, cv)) return false;
    memset(f, 0, sizeof *f);
    collect_zones(rt, cv, f);
    collect_environments(rt, f);
    f->focus = camera_focus(rt, 0);
    double v;
    f->foliage_density = kly_setting_applied(rt->settings, "render.foliage.density", &v) ? (float)KLY_CLAMP(v, 0.0, 1.0) : 1.0f;
    f->shift_simplified = kly_setting_applied(rt->settings, "render.shift.quality", &v) && v == 1.0;
    if (rt->ui) { /* the game UI is the frame's last pass */
        f->ui = rt_ui_draw;
        f->ui_user = rt;
    }
    if (rt->desc.hooks.render_views) {
        hc->rt = rt;
        hc->main = cv;
        f->hook = views_hook;
        f->hook_user = hc;
    }
    return true;
}

/* After a frame was drawn: stream fades advance by the presentation time
 * since the last frame (simulation time plus the interpolation alpha), not
 * by frames drawn, so a frame shows the fade state of its time whatever
 * the frame rate (a capture at the same time as the last frame changes
 * nothing). */
static void present_fades(KlyRuntime *rt) {
    double now = kly_runtime_time(rt) + (double)kly_runtime_alpha(rt) / (double)rt->hz;
    float dt = rt->presented && now > rt->present_time ? (float)(now - rt->present_time) : 0.0f;
    rt->present_time = now;
    rt->presented = true;
    kly_stream_present(rt->stream, dt);
}

void kly_runtime_wait_resident(KlyRuntime *rt) {
    if (rt && rt->render) rt_render_wait_resident(rt->render);
}

bool kly_runtime_render_offscreen(KlyRuntime *rt, uint32_t width, uint32_t height, uint8_t *rgba) {
    KlyRuntimeFrameView cv;
    RtFrame f;
    HookCtx hc;
    if (rt->render) rt_apply_pending_settings(rt); /* a capture shows the settings as they are now */
    if (!frame_for(rt, width, height, &cv, &f, &hc)) return false;
    bool ok = rt_render_offscreen(rt->render, &f, rgba);
    if (ok) present_fades(rt);
    return ok;
}

bool kly_runtime_render_to_texture(KlyRuntime *rt, KlyTexture target, bool external) {
    KlyRhi *rhi = rt->render ? rt_render_rhi(rt->render) : NULL;
    const KlyTextureDesc *td = rhi ? kly_rhi_texture_desc(rhi, target) : NULL;
    if (!td) return false;
    KlyRuntimeFrameView cv;
    RtFrame f;
    HookCtx hc;
    rt_apply_pending_settings(rt); /* a capture shows the settings as they are now */
    if (!frame_for(rt, td->width, td->height, &cv, &f, &hc)) return false;
    /* the first frame into a texture finds it in no layout yet */
    bool first = !kly_map_has(&rt->render_targets, target.id);
    bool ok = rt_render_to_texture(rt->render, &f, target, external, first);
    kly_map_set(&rt->render_targets, target.id, 1);
    if (ok) present_fades(rt);
    return ok;
}

void kly_runtime_forget_render_target(KlyRuntime *rt, KlyTexture target) { kly_map_remove(&rt->render_targets, target.id); }

bool kly_runtime_set_window(KlyRuntime *rt, KlyWindow *window) {
    rt_render_detach_window(rt->render);
    rt->desc.window = window;
    if (!window || !rt->render) return window == NULL;
    if (rt_render_attach_window(rt->render, window)) return true;
    kly_log_warn("runtime: no swapchain for the new window");
    rt->desc.window = NULL;
    return false;
}

bool kly_runtime_present(KlyRuntime *rt) {
    if (!rt->render || !rt->desc.window) return false;
    int32_t w, h;
    kly_window_pixel_size(rt->desc.window, &w, &h);
    KlyRuntimeFrameView cv;
    RtFrame f;
    HookCtx hc;
    if (w <= 0 || h <= 0 || !frame_for(rt, (uint32_t)w, (uint32_t)h, &cv, &f, &hc)) return false;
    bool ok = rt_render_present(rt->render, &f);
    if (ok) present_fades(rt);
    return ok;
}

KlyRuntimeRenderStats kly_runtime_render_stats(const KlyRuntime *rt) {
    KlyRuntimeRenderStats s = { 0 };
    s.gpu_zones = rt->render_zones.count;
    kly_mutex_lock((KlyMutex *)&rt->hlod_lock);
    s.hlod_baked = rt->hlod_bakes;
    s.hlod_digest = rt_hlod_digest(rt, &s.hlod_gpu_pending); /* under the lock */
    s.hlod_gpu_baked = rt->hlod_gpu_bakes;
    s.hlod_loaded = rt->hlod_handles.count;
    s.hlod_hidden_statics = rt_hlod_hidden_count(rt); /* under the lock */
    kly_mutex_unlock((KlyMutex *)&rt->hlod_lock);
    s.zones_uploaded = rt->zones_cooked;
    rt_anim_render_stats(rt, &s);
    rt_movers_render_stats(rt, &s);
    s.shaders_compiling = rt_shaders_compiling(rt);
    if (rt->render)
        s.swapchain = rt_render_present_info(rt->render, &s.vsync, &s.vsync_optional, &s.present_width, &s.present_height,
                                             &s.presented);
    return s;
}
