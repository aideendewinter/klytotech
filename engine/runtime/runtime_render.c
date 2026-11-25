/* The renderer side of the runtime (see runtime_render.h): the asset
 * library (cooked models and images, kly/render_assets.h), zone batch
 * cooking and HLOD baking (pure CPU, any thread), GPU zones, offscreen
 * frames with readback and swapchain presentation. Views use the FULL
 * render path with the applied render.* settings, a view history for the
 * main camera (TAA, two-phase occlusion culling) and HLOD cross-fades.
 * The terrain takes part in the main view's lighting through the view hook
 * (depth pre-pass, sun cascades, lit pass); reduced portal views of the
 * camera's world reuse the main view's sun cascades; the game UI is the
 * last GPU pass (kly/render_ui.h).
 * Presentation only: nothing here feeds back into the simulation. */
#include "kly/anim_gpu.h"
#include "kly/log.h"
#include "kly/material.h"
#include "kly/portal_render.h"
#include "kly/render.h"
#include "kly/render_ui.h"
#include "kly/render_view.h"
#include "kly/shift_render.h"
#include "kly/terrain_render.h"

#include "runtime_render.h"

#include <math.h>
#include <stdlib.h>

struct RtRender {
    KlyRhi *rhi;
    KlyRenderer *renderer;
    KlyRenderGraph *graph;
    KlyPortalRenderer *portals;
    KlySceneAssets *scene;
    KlyTerrainRenderer *terrain;
    KlyUiRenderer *ui;
    KlySkinGpu *skin;         /* skinned meshes (runtime_anim.c) */
    const RtFrame *frame;     /* while a frame is being built (portal scenes) */
    KlyRenderSharedShadows main_shadows; /* the main view's cascades, this frame */
    KlyVec(KlyViewZone) scene_zones; /* reused per view: kly_render_add_view copies the list */
    uint32_t live_zones;
    KlyBuffer readback;
    uint64_t readback_size;
    /* main camera history */
    KlyViewHistory *history;
    KlyDVec3 prev_camera;
    KlyWorld *prev_world;
    bool have_prev_camera;
    /* window */
    KlyWindow *window;
    KlySwapchain *swapchain;
    uint32_t sc_width, sc_height;
    bool bgra;                /* the renderer draws in a B, G, R, A format */
    KlyFormat renderer_format;
};

/* ---- lifecycle ---- */

/* `morph`: how far paired meshes have turned into their pair's shape (world
 * shifts: the source world's towards the destination's by t, the
 * destination's from the source's shape, 1 - t). */
static uint32_t scene_zones(RtRender *r, const RtFrame *f, KlyWorld *world, KlyIVec3 cell, KlyVec3 local, float morph,
                            bool portal) {
    kly_vec_clear(&r->scene_zones);
    for (uint32_t i = 0; i < f->zone_count; ++i) {
        const RtDrawZone *dz = &f->zones[i];
        if (!dz->zone || dz->world != world) continue;
        /* a first-person body: what this view sees of it */
        uint32_t flags = 0;
        switch (dz->own) {
        case RT_OWN_SHADOW: flags = portal ? 0 : KLY_VIEW_ZONE_SHADOW_ONLY; break;
        case RT_OWN_PORTAL: if (!portal) continue; break;
        case RT_OWN_HEADLESS: if (portal) continue; break;
        case RT_OWN_HEADLESS_LIT: if (portal) continue; flags = KLY_VIEW_ZONE_NO_SHADOW; break;
        default: break;
        }
        kly_vec_push(&r->scene_zones, ((KlyViewZone){ (KlyRenderZone *)dz->zone,
                                                      kly_render_zone_offset(dz->origin_cell, cell, local, f->cell_size),
                                                      dz->fade, dz->fade_complement, morph, flags }));
    }
    return r->scene_zones.len;
}

/* Sun, sky and ambient of every view (HDR radiance, see shaders/lighting.slang). */
static void lighting(KlyRenderView *v, const RtFrame *f) {
    v->clear_color = f->clear_color;
    v->sun_direction = kly_v3_norm(kly_v3(0.35f, 1.0f, 0.55f));
    v->sun_color = kly_v3(1.9f, 1.8f, 1.65f);
    v->ambient = kly_v3(0.55f, 0.58f, 0.65f);
    v->ground_ambient = kly_v3(0.3f, 0.26f, 0.22f);
    v->cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE;
    v->path = KLY_RENDER_PATH_FULL;
    v->flags = KLY_VIEW_NO_SKY; /* the game's clear colour is its sky */
    v->time_s = f->time_s;
}

/* Fog, exposure and the settings' view flags (auto exposure) of a view
 * into world `w`. */
static void environment(const RtRender *r, KlyRenderView *v, const RtFrame *f, const KlyWorld *w) {
    v->fog = (KlyRenderFog){ 0 };
    v->exposure = 0;
    for (uint32_t i = 0; i < f->environment_count; ++i) {
        if (f->environments[i].world != w) continue;
        v->fog = f->environments[i].fog;
        v->exposure = f->environments[i].exposure;
    }
    v->flags |= kly_render_view_flags(r->renderer);
}

/* A portal view's scene: the destination world's zones around the virtual
 * camera, lit like the main view. The portal renderer adds the view. */
static bool portal_scene(void *user, const KlyPortalSceneRequest *req, KlyRenderView *view) {
    RtRender *r = user;
    if (!r->frame) return false;
    const RtFrame *f = r->frame;
    lighting(view, f);
    environment(r, view, f, req->world);
    view->camera_position = kly_dv3(req->camera_cell.x * f->cell_size.x + req->camera_local.x,
                                    req->camera_cell.y * f->cell_size.y + req->camera_local.y,
                                    req->camera_cell.z * f->cell_size.z + req->camera_local.z);
    if (req->reduced) {
        view->flags |= KLY_VIEW_REDUCED;
        /* the same sun over the same world: sample the main view's cascades */
        if (req->world == f->world && r->main_shadows.atlas.id) view->shared_shadows = &r->main_shadows;
    }
    view->zone_count = scene_zones(r, r->frame, req->world, req->camera_cell, req->camera_local, 0.0f, true);
    view->zones = r->scene_zones.data;
    return true;
}

static void portals_create(RtRender *r) {
    if (r->portals) kly_portal_renderer_destroy(r->portals);
    r->portals = r->renderer ? kly_portal_renderer_create(r->rhi, r->renderer, &(KlyPortalRendererDesc){
                                   .scene = portal_scene, .user = r }) : NULL;
    kly_terrain_renderer_destroy(r->terrain);
    r->terrain = r->renderer ? kly_terrain_renderer_create(r->rhi, KLY_RENDER_HDR_FORMAT, 0) : NULL;
}

typedef struct TerrainDraw {
    RtRender *r;
    const RtFrame *f;
    const KlyRenderView *view;
} TerrainDraw;

/* The main view's hook: the terrain writes the depth pre-pass, casts into
 * the sun cascades and is shaded with the view's lights, shadows and AO in
 * the HDR image (before fog, TAA, bloom and tonemapping). */
static void terrain_hook(void *user, KlyRenderGraph *g, const KlyRenderHookContext *c) {
    const TerrainDraw *t = user;
    KlyTerrainView tv = { .view = t->view->view, .proj = c->proj, .camera = t->f->camera_world,
                          .sun_direction = t->view->sun_direction, .sun_color = t->view->sun_color,
                          .ambient = t->view->ambient, .foliage_skip = 1.0f - KLY_CLAMP(t->f->foliage_density, 0.0f, 1.0f) };
    switch (c->stage) {
    case KLY_RENDER_HOOK_DEPTH:
        kly_terrain_render_add_depth(g, t->r->terrain, t->f->terrain, &tv, c->depth, "terrain depth");
        break;
    case KLY_RENDER_HOOK_SHADOW:
    case KLY_RENDER_HOOK_LOCAL_SHADOW: {
        KlyTerrainShadowView sv = { .atlas = c->shadow->atlas, .cascade_count = c->shadow->cascade_count,
                                    .depth_bias = c->shadow->depth_bias, .depth_bias_slope = c->shadow->depth_bias_slope };
        for (uint32_t i = 0; i < sv.cascade_count && i < KLY_TERRAIN_SHADOW_VIEWS; ++i) {
            sv.view_proj[i] = c->shadow->view_proj[i];
            sv.rect[i] = c->shadow->rect[i];
        }
        kly_terrain_render_add_shadows(g, t->r->terrain, t->f->terrain, &tv, &sv,
                                       c->stage == KLY_RENDER_HOOK_SHADOW ? "terrain shadows" : "terrain local shadows");
        break;
    }
    case KLY_RENDER_HOOK_OPAQUE: {
        KlyTerrainLighting l = { c->view_constants, c->lights, c->cluster_counts, c->cluster_indices, c->shadow_tiles,
                                 c->sun_shadows, c->local_shadows, c->ao };
        tv.lighting = c->view_constants.id ? &l : NULL;
        kly_terrain_render_add(g, t->r->terrain, t->f->terrain, &tv, c->color, c->depth, "terrain");
        break;
    }
    }
}

void rt_render_terrain_release(RtRender *r, const KlyTerrain *t) {
    if (r) kly_terrain_renderer_release(r->terrain, t);
}

const char *rt_render_shift_module(void) { return kly_render_shift_shader_module(); }

bool rt_render_shift_shader(RtRender *r, const char *name, const void *spirv, size_t size) {
    if (!r || !r->renderer || (size & 3)) return false;
    /* copied: SPIR-V words must be aligned */
    uint32_t *words = kly_alloc(size ? size : 4);
    memcpy(words, spirv, size);
    bool ok = kly_renderer_shift_shader(r->renderer, name, words, size);
    kly_free(words);
    return ok;
}

bool rt_render_has_shift_shader(const RtRender *r, const char *name) {
    return r && r->renderer && kly_renderer_has_shift_shader(r->renderer, name);
}

RtRender *rt_render_create(KlyAssetDb *assets, KlyWindow *window) {
    KlyWindowNative nw = { 0 };
    if (window && !kly_window_native(window, &nw)) kly_log_warn("runtime: the window has no native handles");
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "klytotech", .window_system = (KlyWindowSystem)nw.system });
    if (!rhi) {
        kly_log_warn("runtime: no Vulkan device; running without a renderer");
        return NULL;
    }
    RtRender *r = KLY_NEW(RtRender);
    r->rhi = rhi;
    r->renderer = kly_renderer_create(rhi, &(KlyRendererDesc){ .texture_streaming = true });
    r->renderer_format = KLY_FORMAT_RGBA8_UNORM;
    r->graph = kly_rg_create(rhi);
    if (!r->renderer) {
        rt_render_destroy(r);
        return NULL;
    }
    r->history = kly_view_history_create(r->renderer);
    r->skin = kly_skin_gpu_create(r->renderer);
    r->scene = kly_scene_assets_create(assets);
    r->ui = kly_ui_renderer_create(rhi);
    portals_create(r);
    if (window && nw.system && !rt_render_attach_window(r, window)) kly_log_warn("runtime: no swapchain for the window");
    return r;
}

void rt_render_destroy(RtRender *r) {
    if (!r) return;
    kly_rhi_wait_idle(r->rhi);
    if (r->swapchain) kly_rhi_swapchain_destroy(r->rhi, r->swapchain);
    if (r->readback.id) kly_rhi_buffer_destroy(r->rhi, r->readback);
    kly_rg_destroy(r->graph);
    kly_portal_renderer_destroy(r->portals);
    if (r->renderer) kly_view_history_destroy(r->renderer, r->history);
    kly_terrain_renderer_destroy(r->terrain);
    kly_ui_renderer_destroy(r->ui);
    kly_skin_gpu_destroy(r->skin);
    kly_renderer_destroy(r->renderer);
    kly_scene_assets_destroy(r->scene);
    kly_vec_free(&r->scene_zones);
    kly_rhi_wait_idle(r->rhi);
    kly_rhi_destroy(r->rhi);
    kly_free(r);
}

KlyRhi *rt_render_rhi(const RtRender *r) { return r->rhi; }
KlySkinGpu *rt_render_skin(RtRender *r) { return r->skin; }
KlyRenderer *rt_render_renderer(const RtRender *r) { return r->renderer; }

void rt_render_materials_reload(RtRender *r) {
    KlyAssetDb *db = kly_assets_current();
    if (!r || !db) return;
    /* Only the renderer's shaders change: the scene library stays as it
     * was mapped, since zone cooks read it on job threads. */
    for (uint32_t i = 0, n = kly_assets_count(db); i < n; i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info) || info.cook_state != KLY_COOK_READY) continue;
        uint32_t h = kly_renderer_material_shader_find(r->renderer, info.ref);
        KlyMappedFile f;
        if (!h || !kly_assets_map(db, info.ref, &f)) continue;
        const void *payload;
        size_t size;
        KlyMaterialShaderData d;
        if (kly_cooked_data_view(f.data, f.size, KLY_COOKED_SHADER_KIND, &payload, &size) &&
            kly_material_shader_read(payload, size, &d)) {
            uint64_t tag = kly_material_shader_tag(&d);
            if (tag && tag != kly_renderer_material_shader_tag(r->renderer, h))
                kly_renderer_material_shader_set(r->renderer, info.ref,
                                                 &(KlyMaterialShaderDesc){ d.spirv, d.spirv_size, tag, info.path });
            kly_material_shader_free(&d);
        }
        kly_cooked_unmap(&f);
    }
}

/* ---- any thread: cooking and baking (kly/render_assets.h) ---- */

bool rt_render_has_model(const RtRender *r, uint64_t guid) { return kly_scene_assets_has_model(r->scene, guid); }

RtBatch *rt_render_cook(const RtRender *r, const RtStaticInstance *inst, uint32_t count) {
    return kly_scene_cook(r->scene, inst, count);
}

size_t rt_render_batch_bytes(const RtBatch *b) { return kly_scene_batch_bytes(b); }
void rt_render_batch_free(RtBatch *b) { kly_scene_batch_free(b); }

RtHlodMesh *rt_render_hlod_bake(const RtRender *r, const RtStaticInstance *inst, uint32_t count) {
    return kly_scene_hlod_bake(r->scene, inst, count);
}

RtHlodMesh *rt_render_hlod_bake_parts(const RtRender *r, const RtStaticInstance *inst, uint32_t count,
                                      const RtMeshPart *parts, uint32_t part_count) {
    return kly_scene_hlod_bake_parts(r->scene, inst, count, parts, part_count);
}

RtHlodMesh *rt_render_hlod_bake_parent(const RtRender *r, RtHlodMesh *const *children, const KlyVec3 *offsets,
                                       uint32_t count) {
    KLY_UNUSED(r);
    return kly_scene_hlod_bake_parent(children, offsets, count);
}

RtBatch *rt_render_hlod_batch(const RtRender *r, const RtHlodMesh *m) {
    KLY_UNUSED(r);
    return kly_scene_hlod_batch(m);
}

float rt_render_hlod_error(const RtHlodMesh *m) { return kly_scene_hlod_error(m); }
void rt_render_hlod_free(RtHlodMesh *m) { kly_scene_hlod_free(m); }

/* ---- GPU zones ---- */

RtGpuZone *rt_render_upload(RtRender *r, const RtBatch *b) {
    if (!r || !b) return NULL;
    KlyRenderZone *z = kly_scene_upload(r->scene, r->renderer, b);
    if (z) r->live_zones++;
    return (RtGpuZone *)z;
}

void rt_render_gpu_free(RtRender *r, RtGpuZone *z) {
    if (!r || !z) return;
    kly_renderer_zone_destroy(r->renderer, (KlyRenderZone *)z);
    r->live_zones--;
}

/* ---- frames ---- */

typedef struct CopyTex {
    KlyRgTexture src;
    KlyRgBuffer dst;
    KlyRgTexture dst_tex; /* render to texture */
} CopyTex;

static void exec_copy(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyTex *d = data;
    if (d->dst_tex.id) kly_cmd_copy_texture(cmd, kly_rg_get_texture(ctx, d->src), kly_rg_get_texture(ctx, d->dst_tex));
    else kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

static bool ensure_readback(RtRender *r, uint64_t size) {
    if (r->readback.id && r->readback_size >= size) return true;
    if (r->readback.id) kly_rhi_buffer_destroy(r->rhi, r->readback);
    r->readback = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = size, .memory = KLY_MEMORY_READBACK,
                                                                   .name = "runtime readback" });
    r->readback_size = r->readback.id ? size : 0;
    return r->readback.id != 0;
}

/* Camera motion since the previous frame for TAA reprojection; a jump
 * (teleport, world change) resets the history instead. */
static void camera_motion(RtRender *r, const RtFrame *f, KlyRenderView *view) {
    KlyDVec3 pos = kly_dv3(f->camera_cell.x * f->cell_size.x + f->camera_local.x,
                           f->camera_cell.y * f->cell_size.y + f->camera_local.y,
                           f->camera_cell.z * f->cell_size.z + f->camera_local.z);
    view->camera_position = pos;
    if (r->have_prev_camera && r->prev_world == f->world) {
        KlyVec3 m = kly_v3((float)(pos.x - r->prev_camera.x), (float)(pos.y - r->prev_camera.y),
                           (float)(pos.z - r->prev_camera.z));
        if (kly_v3_len(m) < 25.0f) view->camera_motion = m;
        else kly_view_history_reset(r->history);
    } else {
        kly_view_history_reset(r->history);
    }
    r->prev_camera = pos;
    r->prev_world = f->world;
    r->have_prev_camera = true;
}

/* Builds the frame's graph: hook views, the main view, portal views and
 * their composite, the world-shift composite while one blends, the game
 * UI, and a copy into the readback buffer (or into `target`, a texture in
 * TRANSFER_WRITE that stays there). */
static bool build_frame(RtRender *r, const RtFrame *f, KlyTexture target) {
    if (!f->width || !f->height || (!target.id && !ensure_readback(r, (uint64_t)f->width * f->height * 4))) return false;
    r->frame = f;
    if (f->settings) {
        KlyRenderSettings rs;
        kly_render_settings_from(f->settings, &rs);
        kly_renderer_set_settings(r->renderer, &rs);
    }
    /* skinned vertices first: every view of the frame draws them */
    if (r->skin) kly_skin_gpu_execute(r->skin);
    kly_rg_reset(r->graph);
    if (f->hook) f->hook(f->hook_user, r->graph);
    /* the 3D views render at display.render_scale; kly_render_add_upscale
     * brings the composited image to the output size before the UI */
    uint32_t iw, ih;
    kly_render_internal_size(r->renderer, f->width, f->height, &iw, &ih);
    KlyRenderView view = { .view = f->view, .proj = f->proj, .width = iw, .height = ih };
    lighting(&view, f);
    environment(r, &view, f, f->world);
    view.focus = f->focus;
    view.cull_flags |= KLY_CULL_HIZ; /* two-phase occlusion with the main view's history */
    view.history = r->history;
    camera_motion(r, f, &view);
    float morph_t = f->shifting ? KLY_CLAMP(f->blend.t, 0.0f, 1.0f) : 0.0f;
    view.zone_count = scene_zones(r, f, f->world, f->camera_cell, f->camera_local, f->shifting ? 1.0f - morph_t : 0.0f, false);
    view.zones = r->scene_zones.data;
    TerrainDraw td = { r, f, &view };
    if (f->terrain && r->terrain) {
        view.hook = terrain_hook;
        view.hook_user = &td;
    }
    KlyViewOutputs vo = kly_render_add_view(r->graph, r->renderer, &view, "main");
    r->main_shadows = vo.sun_shadows;
    KlyRgTexture color = vo.color;
    if (r->portals && f->portal_count) {
        if (f->settings) kly_portal_renderer_apply_settings(r->portals, f->settings);
        KlyPortalCamera cam = { f->world, f->camera_cell, f->camera_local, f->rot, f->proj, f->near_m, iw, ih };
        color = kly_portal_render(r->graph, r->portals, f->portals, f->portal_count, &cam, vo.color, vo.depth);
    }
    if (f->shifting) {
        /* the same camera in the world being left (no history of its own) */
        KlyRenderView from_view = view;
        from_view.history = NULL;
        from_view.hook = NULL; /* the terrain belongs to the camera's world */
        from_view.cull_flags &= ~(uint32_t)KLY_CULL_HIZ;
        from_view.zone_count = scene_zones(r, f, f->blend.from, f->camera_cell, f->camera_local, morph_t, false);
        from_view.zones = r->scene_zones.data;
        from_view.flags = KLY_VIEW_NO_SKY;
        environment(r, &from_view, f, f->blend.from);
        KlyViewOutputs from = kly_render_add_view(r->graph, r->renderer, &from_view, "shift_from");
        KlyViewOutputs to = vo;
        to.color = color;
        color = kly_shift_render(r->graph, r->renderer, &f->blend, from, to, kly_v2(0.5f, 0.5f), f->shift_simplified);
    }
    color = kly_render_add_upscale(r->graph, r->renderer, color, f->width, f->height);
    KlyUiDraw ui = { 0 };
    if (f->ui && r->ui && f->ui(f->ui_user, r->ui, &ui)) kly_render_add_ui(r->graph, r->ui, &ui, 0, color, false);
    r->main_shadows = (KlyRenderSharedShadows){ 0 };
    if (target.id) {
        const KlyTextureDesc *tgt = kly_rhi_texture_desc(r->rhi, target);
        KlyRgTextureDesc rd = { .format = tgt->format, .width = tgt->width, .height = tgt->height };
        CopyTex d = { color, { 0 }, kly_rg_import_texture(r->graph, "target", target, &rd, KLY_RHI_ACCESS_TRANSFER_WRITE,
                                                          KLY_RHI_ACCESS_TRANSFER_WRITE) };
        KlyRgPass p = kly_rg_add_pass(r->graph, "to target", KLY_QUEUE_GRAPHICS, exec_copy, &d, sizeof d);
        kly_rg_use_texture(r->graph, p, color, KLY_RHI_ACCESS_TRANSFER_READ);
        kly_rg_use_texture(r->graph, p, d.dst_tex, KLY_RHI_ACCESS_TRANSFER_WRITE);
        return true;
    }
    CopyTex d = { color, kly_rg_import_buffer(r->graph, "readback", r->readback, (uint64_t)f->width * f->height * 4,
                                              KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ), { 0 } };
    KlyRgPass p = kly_rg_add_pass(r->graph, "readback", KLY_QUEUE_GRAPHICS, exec_copy, &d, sizeof d);
    kly_rg_use_texture(r->graph, p, color, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(r->graph, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
    return true;
}

bool rt_render_to_texture(RtRender *r, const RtFrame *f, KlyTexture target, bool external, bool first_use) {
    const KlyTextureDesc *td = kly_rhi_texture_desc(r->rhi, target);
    if (!td || td->format != r->renderer_format) return false;
    kly_rhi_frame_begin(r->rhi);
    /* into TRANSFER_WRITE: taken back from the other process, or (first use) from nothing */
    KlyCmd *pre = kly_rhi_cmd_begin(r->rhi, KLY_QUEUE_GRAPHICS);
    if (external && !first_use) {
        kly_cmd_external_acquire(pre, target, KLY_RHI_ACCESS_TRANSFER_WRITE);
    } else {
        KlyBarrier b = { .texture = target, .after = KLY_RHI_ACCESS_TRANSFER_WRITE, .discard = true };
        kly_cmd_barriers(pre, &b, 1);
    }
    kly_rhi_submit(r->rhi, &(KlySubmitDesc){ .cmds = &pre, .cmd_count = 1 });
    if (!build_frame(r, f, target)) {
        /* still leave it where the caller expects it */
        KlyCmd *c = kly_rhi_cmd_begin(r->rhi, KLY_QUEUE_GRAPHICS);
        if (external) kly_cmd_external_release(c, target, KLY_RHI_ACCESS_TRANSFER_WRITE);
        kly_rhi_sync_wait(r->rhi, kly_rhi_submit(r->rhi, &(KlySubmitDesc){ .cmds = &c, .cmd_count = 1 }));
        kly_rhi_frame_end(r->rhi);
        return false;
    }
    kly_rg_execute(r->graph);
    KlyCmd *post = kly_rhi_cmd_begin(r->rhi, KLY_QUEUE_GRAPHICS);
    if (external) {
        kly_cmd_external_release(post, target, KLY_RHI_ACCESS_TRANSFER_WRITE);
    } else {
        KlyBarrier b = { .texture = target, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_SHADER_READ };
        kly_cmd_barriers(post, &b, 1);
    }
    KlySyncPoint sp = kly_rhi_submit(r->rhi, &(KlySubmitDesc){ .cmds = &post, .cmd_count = 1 });
    kly_rhi_frame_end(r->rhi);
    kly_rhi_sync_wait(r->rhi, sp); /* the other side reads it as soon as we return */
    return true;
}

bool rt_render_offscreen(RtRender *r, const RtFrame *f, uint8_t *rgba) {
    kly_rhi_frame_begin(r->rhi);
    if (!build_frame(r, f, (KlyTexture){ 0 })) {
        kly_rhi_frame_end(r->rhi);
        return false;
    }
    KlySyncPoint sp = kly_rg_execute(r->graph);
    kly_rhi_frame_end(r->rhi);
    kly_rhi_sync_wait(r->rhi, sp);
    if (rgba) memcpy(rgba, kly_rhi_buffer_map(r->rhi, r->readback), (size_t)f->width * f->height * 4);
    return true;
}

bool rt_render_attach_window(RtRender *r, KlyWindow *window) {
    int32_t w, h;
    kly_window_pixel_size(window, &w, &h);
    KlyWindowNative wn;
    if (!kly_window_native(window, &wn)) return false;
    KlyNativeWindow nw = { (KlyWindowSystem)wn.system, wn.display, wn.window, wn.window_id };
    r->swapchain = kly_rhi_swapchain_create(r->rhi, &(KlySwapchainDesc){ .window = nw, .width = (uint32_t)w,
                                                                          .height = (uint32_t)h, .vsync = true });
    if (!r->swapchain) return false;
    r->window = window;
    r->sc_width = (uint32_t)w;
    r->sc_height = (uint32_t)h;
    /* Swapchain images are usually BGRA: render in the swapchain's format so
     * the copy below needs no conversion (only before zones exist). */
    KlyFormat fmt = kly_rhi_swapchain_format(r->swapchain);
    if (fmt != KLY_FORMAT_RGBA8_UNORM && !r->live_zones) {
        kly_view_history_destroy(r->renderer, r->history);
        kly_renderer_destroy(r->renderer);
        r->renderer = kly_renderer_create(r->rhi, &(KlyRendererDesc){ .color_format = fmt, .texture_streaming = true });
        r->renderer_format = fmt;
        r->history = r->renderer ? kly_view_history_create(r->renderer) : NULL;
        r->bgra = fmt == KLY_FORMAT_BGRA8_UNORM || fmt == KLY_FORMAT_BGRA8_SRGB;
        portals_create(r);
    }
    return r->renderer != NULL;
}

bool rt_render_present(RtRender *r, const RtFrame *frame) {
    if (!r->swapchain) return false;
    int32_t w, h;
    kly_window_pixel_size(r->window, &w, &h);
    if ((uint32_t)w != r->sc_width || (uint32_t)h != r->sc_height) {
        if (!kly_rhi_swapchain_resize(r->rhi, r->swapchain, (uint32_t)w, (uint32_t)h)) return false;
        r->sc_width = (uint32_t)w;
        r->sc_height = (uint32_t)h;
    }
    double vsync = 1;
    if (frame->settings) kly_setting_applied(frame->settings, "display.vsync", &vsync);
    kly_rhi_swapchain_set_vsync(r->rhi, r->swapchain, vsync != 0); /* rebuilds only on a change */
    RtFrame f = *frame;
    f.width = r->sc_width;
    f.height = r->sc_height;
    kly_rhi_frame_begin(r->rhi);
    KlyTexture img = kly_rhi_swapchain_acquire(r->rhi, r->swapchain);
    if (!img.id || !build_frame(r, &f, (KlyTexture){ 0 })) {
        kly_rhi_frame_end(r->rhi);
        return false;
    }
    kly_rg_execute(r->graph);
    /* readback buffer -> swapchain image, then present */
    KlyCmd *cmd = kly_rhi_cmd_begin(r->rhi, KLY_QUEUE_GRAPHICS);
    /* the graph's readback copy (same queue, submitted earlier) before this read */
    KlyBarrier pre[2] = { { .texture = img, .before = KLY_RHI_ACCESS_NONE, .after = KLY_RHI_ACCESS_TRANSFER_WRITE, .discard = true },
                          { .buffer = r->readback, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_TRANSFER_READ } };
    kly_cmd_barriers(cmd, pre, 2);
    kly_cmd_copy_buffer_to_texture(cmd, r->readback, 0, img, 0, 0);
    KlyBarrier to_present = { .texture = img, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_PRESENT };
    kly_cmd_barriers(cmd, &to_present, 1);
    kly_rhi_submit(r->rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1, .swapchain = r->swapchain });
    kly_rhi_frame_end(r->rhi);
    return kly_rhi_swapchain_present(r->rhi, r->swapchain);
}
