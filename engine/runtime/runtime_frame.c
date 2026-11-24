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
        if (!gz) continue;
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
        if (z && st.instantiated) {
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
