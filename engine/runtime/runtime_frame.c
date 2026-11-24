/* Frames: the camera of a view, the zones it draws (instantiated zones from
 * their cooked batches, everything else from the HLOD cut the streamer
 * selected) with camera-relative offsets, and the portal hook. Rendering is
 * presentation only: it reads simulation state and never changes it. */
#include "runtime_internal.h"

#include <math.h>

#define RT_EYE_HEIGHT 1.6f

bool kly_runtime_camera(const KlyRuntime *rt, uint32_t view, uint32_t width, uint32_t height,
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
    /* A camera entity is the eye; a focus entity (the player) carries it at
     * eye height. */
    if (!cam) g.local.y += RT_EYE_HEIGHT;
    double fov_deg = cam && cam->fov_deg > 0 ? cam->fov_deg : kly_setting_get_float(rt->settings, "display.fov");
    if (!(fov_deg > 0)) fov_deg = 70;
    float znear = cam && cam->near_m > 0 ? cam->near_m : 0.1f, zfar = cam && cam->far_m > 0 ? cam->far_m : 4000.0f;
    out->world = w;
    out->camera = kly_world_pos_normalize(w, g);
    out->rot = kly_quat_norm(t->rot);
    out->fov_y_rad = (float)(fov_deg * KLY_DEG2RAD);
    out->width = width;
    out->height = height;
    /* Camera-relative: the view only rotates. */
    out->view = kly_mat4_from_quat(kly_quat_conj(kly_quat_norm(t->rot)));
    out->proj = kly_mat4_perspective(out->fov_y_rad, height ? (float)width / (float)height : 1.0f, znear, zfar);
    return true;
}

typedef struct HookCtx {
    KlyRuntime *rt;
    const KlyRuntimeFrameView *main;
} HookCtx;

static void views_hook(void *user, KlyRenderGraph *g) {
    HookCtx *h = user;
    h->rt->desc.hooks.render_views(h->rt->desc.hooks.user, h->rt, g, h->main);
}

static bool hlod_has_full_zone(const KlyRuntime *rt, KlyHlodKey k) {
    if (k.level != 0) return false; /* the cut refines every node holding a Full zone */
    KlyZoneKey z = kly_world_zone_at_cell(k.world, k.block);
    if (!z) return false;
    KlyZoneStreamState st = kly_stream_zone_state(rt->stream, z);
    return st.instantiated && !st.fade.draw_lod;
}

/* Fills f's zone list (every resident world: portal views may look into
 * any), portal surfaces and the blending shift (main thread). */
static void collect_zones(KlyRuntime *rt, const KlyRuntimeFrameView *cv, RtFrame *f) {
    kly_vec_clear(&rt->s_draw);
    kly_vec_foreach(KlyZoneKey, k, &rt->instantiated) {
        KlyWorld *w;
        KlyZoneKey key = kly_project_zone_resolve(rt->project, *k, &w);
        RtGpuZone *gz = (RtGpuZone *)(uintptr_t)kly_map_get_or(&rt->render_zones, key, 0);
        if (gz) kly_vec_push(&rt->s_draw, (RtDrawZone){ w, gz, kly_world_zone_anchor(w, key) });
    }
    uint32_t n = kly_stream_hlod_selected(rt->stream, NULL, 0);
    kly_vec_resize(&rt->s_hlod, n);
    kly_stream_hlod_selected(rt->stream, rt->s_hlod.data, n);
    kly_vec_foreach(KlyHlodKey, k, &rt->s_hlod) {
        if (!kly_stream_hlod_resident(rt->stream, *k) || hlod_has_full_zone(rt, *k)) continue;
        RtGpuZone *gz = rt_hlod_gpu(rt, *k);
        KlyIVec3 origin = kly_iv3(k->block.x * (1 << k->level), k->block.y * (1 << k->level), k->block.z * (1 << k->level));
        if (gz) kly_vec_push(&rt->s_draw, (RtDrawZone){ k->world, gz, origin });
    }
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
    f->zones = rt->s_draw.data;
    f->zone_count = rt->s_draw.len;
    f->width = cv->width;
    f->height = cv->height;
    f->clear_color = kly_v4(0.45f, 0.6f, 0.8f, 1.0f);
    RtWorld *rw = rt_world(rt, cv->world);
    f->terrain = rw ? rw->terrain : NULL;
    f->camera_world = kly_world_pos_to_d(cv->world, cv->camera);
}

static bool frame_for(KlyRuntime *rt, uint32_t width, uint32_t height, KlyRuntimeFrameView *cv, RtFrame *f,
                      HookCtx *hc) {
    if (!rt->render || !kly_runtime_camera(rt, 0, width, height, cv)) return false;
    memset(f, 0, sizeof *f);
    collect_zones(rt, cv, f);
    if (rt->ui) { /* the game UI is the frame's last pass */
        f->overlay = rt_ui_overlay;
        f->overlay_user = rt;
    }
    if (rt->desc.hooks.render_views) {
        hc->rt = rt;
        hc->main = cv;
        f->hook = views_hook;
        f->hook_user = hc;
    }
    return true;
}

bool kly_runtime_render_offscreen(KlyRuntime *rt, uint32_t width, uint32_t height, uint8_t *rgba) {
    KlyRuntimeFrameView cv;
    RtFrame f;
    HookCtx hc;
    if (!frame_for(rt, width, height, &cv, &f, &hc)) return false;
    bool ok = rt_render_offscreen(rt->render, &f, rgba);
    if (ok) kly_stream_present(rt->stream, rt->dt);
    return ok;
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
    if (ok) kly_stream_present(rt->stream, rt->dt);
    return ok;
}

KlyRuntimeRenderStats kly_runtime_render_stats(const KlyRuntime *rt) {
    KlyRuntimeRenderStats s = { 0 };
    s.gpu_zones = rt->render_zones.count;
    kly_mutex_lock((KlyMutex *)&rt->hlod_lock);
    s.hlod_baked = rt->hlod_bakes;
    s.hlod_loaded = rt->hlod_handles.count;
    kly_mutex_unlock((KlyMutex *)&rt->hlod_lock);
    s.zones_uploaded = rt->zones_cooked;
    return s;
}
