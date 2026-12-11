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
#include "kly/water_render.h"

#include "runtime_render.h"

#include <math.h>
#include <stdlib.h>

/* A foliage type drawn from a model (KlyFoliageType.mesh): the texture
 * references its slots hold. */
typedef struct RtFoliageMesh {
    const KlyTerrain *terrain;
    uint32_t type;
    uint64_t key;
    uint64_t tex_keys[KLY_FOLIAGE_MESH_SLOTS * 4]; /* per slot: base colour, normal, metal-roughness, emission */
} RtFoliageMesh;

/* A terrain layer's shader-graph material, resolved for drawing. */
typedef struct RtTerrainMat {
    const KlyTerrain *terrain;
    uint32_t layer;           /* splat layer, or KLY_TERRAIN_MAX_LAYERS + foliage type */
    uint64_t kmat, gen;       /* material and library generation it was built from */
    KlyMaterialDesc desc;
    KlyBuffer table, params;
    KlySceneTextureRefs refs;
} RtTerrainMat;

struct RtRender {
    KlyRhi *rhi;
    KlyRenderer *renderer;
    KlyRenderGraph *graph;
    KlyPortalRenderer *portals;
    KlySceneAssets *scene;
    KlyTerrainRenderer *terrain;
    KlyWaterRenderer *water;
    KlyUiRenderer *ui;
    KlySkinGpu *skin;         /* skinned meshes (runtime_anim.c) */
    const RtFrame *frame;     /* while a frame is being built (portal scenes) */
    KlyRgBuffer main_exposure; /* the main view's auto exposure this frame: portal views use it */
    KlyRenderSharedShadows main_shadows; /* the main view's cascades, this frame */
    KlyVec(KlyViewZone) scene_zones; /* reused per view: kly_render_add_view copies the list */
    KlyVec(RtTerrainMat) terrain_mats;
    KlyVec(RtFoliageMesh) foliage_meshes;
    uint32_t live_zones;
    bool attached; /* a window was attached once: the renderer's format stays */
    KlyBuffer readback;
    uint64_t readback_size;
    /* main camera history */
    KlyViewHistory *history;
    KlyProbeSystem *probes;   /* the camera's world's light probes */
    KlyDVec3 prev_camera;
    KlyWorld *prev_world;
    bool have_prev_camera;
    /* window */
    KlyWindow *window;
    KlySwapchain *swapchain;
    uint32_t sc_width, sc_height;
    uint32_t presented;
    bool bgra;                /* the renderer draws in a B, G, R, A format */
    KlyFormat renderer_format;
    /* A swapchain in another format than the renderer's (present_route):
     * frames go through this texture and are blitted into the image. */
    KlyFormat convert_format;  /* UNDEFINED = frames are copied as they are */
    KlyTexture convert;
    uint32_t convert_w, convert_h;
    bool wait_next;          /* rt_render_wait_resident: the next frame waits for its own uploads */
    KlyAssetDb *assets;      /* grading LUTs are image assets */
    KlyMap luts;             /* image GUID -> (cells per side << 32 | bindless LUT) + 1 */
    KlyMap moon_textures;    /* image GUID -> bindless + 1 (texture keys in moon_texture_keys) */
    KlyVec(uint64_t) moon_texture_keys;
    KlyVec(void *) frame_allocs; /* what the frame's views point at, freed at the next */
    KlyEnvironmentDesc default_env; /* for a world without a collected environment */
    KlySkyModel default_sky;
    bool have_default_env;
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
        KlyViewZone vz = { (KlyRenderZone *)dz->zone, kly_render_zone_offset(dz->origin_cell, cell, local, f->cell_size),
                           dz->fade, dz->fade_complement, morph };
        vz.flags = flags;
        vz.placed = dz->placed;
        vz.placement = dz->placement;
        vz.has_prev_placement = dz->has_prev;
        vz.prev_placement = dz->prev_placement;
        if (dz->clip) { /* zone-local plane -> camera-relative (p = local + offset) */
            vz.clip = true;
            vz.clip_plane = kly_v4(dz->plane.x, dz->plane.y, dz->plane.z,
                                   dz->plane.w - (dz->plane.x * vz.offset.x + dz->plane.y * vz.offset.y + dz->plane.z * vz.offset.z));
        }
        kly_vec_push(&r->scene_zones, vz);
    }
    return r->scene_zones.len;
}

/* What every view of the frame shares. */
static void lighting(KlyRenderView *v, const RtFrame *f) {
    v->clear_color = f->clear_color;
    v->cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE;
    v->path = KLY_RENDER_PATH_FULL;
    v->flags = 0;
    v->time_s = f->time_s;
}

/* Memory a view keeps until the frame is built (lights, its grade). */
static void *frame_alloc(RtRender *r, size_t size) {
    void *p = kly_alloc(size);
    memset(p, 0, size);
    kly_vec_push(&r->frame_allocs, p);
    return p;
}

static void frame_allocs_free(RtRender *r) {
    kly_vec_foreach(void *, p, &r->frame_allocs) kly_free(*p);
    kly_vec_clear(&r->frame_allocs);
}

/* The grading LUT of an image asset (a 2D strip of RGBA8 display values),
 * loaded once; NONE (logged once) when it can't be. */
static uint32_t grade_lut(RtRender *r, uint64_t guid, uint32_t *size) {
    *size = 0;
    if (!guid || !r->assets) return KLY_BINDLESS_NONE;
    uint64_t at = kly_map_get_or(&r->luts, guid, 0);
    if (!at) {
        uint32_t lut = KLY_BINDLESS_NONE, n = 0;
        KlyMappedFile mf;
        KlyImageView iv;
        KlyAssetRef ref = kly_assets_by_guid(r->assets, guid);
        if (ref && kly_assets_map(r->assets, ref, &mf)) {
            if (kly_cooked_image_view(mf.data, mf.size, &iv) && iv.info->mip_count &&
                (iv.info->format == KLY_PIXEL_RGBA8_UNORM || iv.info->format == KLY_PIXEL_RGBA8_SRGB)) {
                n = iv.info->height;
                if (n >= 2 && iv.info->width == n * n && iv.mips[0].size >= (uint64_t)n * n * n * 4)
                    lut = kly_renderer_lut_create(r->renderer, iv.pixels + iv.mips[0].offset, n);
            }
            kly_cooked_unmap(&mf);
        }
        if (lut == KLY_BINDLESS_NONE) kly_log_warn("runtime: grading LUT %016llx is not an RGBA8 strip of n*n x n", (unsigned long long)guid);
        at = ((uint64_t)n << 32 | lut) + 1;
        kly_map_set(&r->luts, guid, at);
    }
    *size = (uint32_t)((at - 1) >> 32);
    return (uint32_t)(at - 1);
}

static int light_near_cmp(const void *a, const void *b) {
    const float *x = a, *y = b; /* distance, then the light's index in the frame (GUID order) */
    if (x[0] != y[0]) return x[0] < y[0] ? -1 : 1;
    return x[1] < y[1] ? -1 : x[1] > y[1];
}

static int light_index_cmp(const void *a, const void *b) {
    const float *x = a, *y = b;
    return x[1] < y[1] ? -1 : x[1] > y[1];
}

/* The KlyLights of world `w` a camera at `cam` (absolute) sees: those whose
 * range reaches within RT_LIGHT_DISTANCE, the nearest RT_MAX_LIGHTS,
 * drawn in GUID order (deterministic whatever the camera does). */
#define RT_LIGHT_DISTANCE 250.0
#define RT_MAX_LIGHTS 64u /* KLY_RUNTIME_MAX_LIGHTS */
static void view_lights(RtRender *r, KlyRenderView *v, const RtFrame *f, const KlyWorld *w, KlyDVec3 cam) {
    v->lights = NULL;
    v->light_count = 0;
    float (*pick)[2] = NULL;
    uint32_t n = 0;
    for (uint32_t i = 0; i < f->light_count; ++i) {
        const RtLight *l = &f->lights[i];
        if (l->world != w) continue;
        double dx = l->pos.x - cam.x, dy = l->pos.y - cam.y, dz = l->pos.z - cam.z;
        double d = sqrt(dx * dx + dy * dy + dz * dz);
        if (d - l->light.range > RT_LIGHT_DISTANCE) continue;
        if (!pick) pick = frame_alloc(r, sizeof(float[2]) * f->light_count);
        pick[n][0] = (float)d;
        pick[n][1] = (float)i;
        n++;
    }
    if (!n) return;
    if (n > RT_MAX_LIGHTS) {
        qsort(pick, n, sizeof pick[0], light_near_cmp);
        n = RT_MAX_LIGHTS;
        qsort(pick, n, sizeof pick[0], light_index_cmp);
    }
    KlyRenderLight *out = frame_alloc(r, sizeof(KlyRenderLight) * n);
    for (uint32_t k = 0; k < n; ++k) {
        const RtLight *l = &f->lights[(uint32_t)pick[k][1]];
        out[k] = l->light;
        out[k].position = kly_v3((float)(l->pos.x - cam.x), (float)(l->pos.y - cam.y), (float)(l->pos.z - cam.z));
    }
    v->lights = out;
    v->light_count = n;
}

/* A moon's albedo texture (an image asset), NONE without. */
static uint32_t moon_texture(RtRender *r, uint64_t guid) {
    if (!guid || !r->scene) return KLY_BINDLESS_NONE;
    uint64_t at = kly_map_get_or(&r->moon_textures, guid, 0);
    if (!at) {
        uint64_t key = 0;
        uint32_t idx = kly_scene_assets_texture(r->scene, r->renderer, guid, false, &key);
        if (key) {
            kly_vec_push(&r->moon_texture_keys, key);
            kly_renderer_texture_set_need_floor(r->renderer, key, 1024.0f); /* no zone draws it */
        }
        if (idx == KLY_BINDLESS_NONE) kly_log_warn("runtime: moon texture %016llx can't be loaded", (unsigned long long)guid);
        at = (uint64_t)idx + 1;
        kly_map_set(&r->moon_textures, guid, at);
    }
    return (uint32_t)(at - 1);
}

/* A celestial sky seen from `cam`: the sky model, bodies and lights of the
 * world's suns and moons at the frame's tick. */
static void celestial_view(RtRender *r, KlyRenderView *v, const RtFrame *f, const KlyEnvironmentDesc *d, KlyDVec3 cam) {
    const KlyCelestialDesc *cd = &d->celestial;
    double whole = floor(f->tick);
    double rate = cd->rate > 0 ? (double)cd->rate : 1.0;
    double t = kly_celestial_time(cd, (uint64_t)KLY_MAX(whole, 0.0), f->tick_seconds) + (f->tick - whole) * f->tick_seconds * rate;
    KlyCelestialState *st = kly_alloc(sizeof *st);
    kly_celestial_eval(cd, t, cam, st);
    KlySkyModel *model = frame_alloc(r, sizeof *model);
    KlySkyCelestial *cel = frame_alloc(r, sizeof *cel);
    KlyRenderSun *suns = frame_alloc(r, sizeof(KlyRenderSun) * KLY_RENDER_MAX_SUNS);
    v->sun_count = kly_sky_celestial(&d->sky, cd, st, model, cel, &v->sun_direction, &v->sun_color, suns);
    v->suns = suns;
    v->sky = model;
    v->celestial = cel;
    /* moons' textures and shapes */
    for (uint32_t i = 0; i < cel->body_count; ++i) {
        KlySkyBody *b = &cel->bodies[i];
        if (b->kind != KLY_SKY_BODY_MOON) continue;
        /* bodies keep the state's order: find the moon by direction */
        for (uint32_t k = st->sun_count; k < st->body_count; ++k) {
            const KlyCelestialBody *cb = &st->bodies[k];
            if (cb->index >= cd->moon_count || kly_v3_dot(cb->direction, b->direction) < 0.999999f || cb->seed != b->seed) continue;
            const KlyCelestialMoon *m = &cd->moons[cb->index];
            b->texture = moon_texture(r, m->texture);
            b->shape = kly_sky_moon_shape(r->renderer, r->assets, m);
            break;
        }
    }
    kly_free(st);
}

/* Sky, sun, ambient, fog, exposure, grade, lights and the settings' view
 * flags (auto exposure) of a view into world `w` from a camera at `cam`
 * (absolute): the world's environment (runtime_frame.c). */
static void environment(RtRender *r, KlyRenderView *v, const RtFrame *f, const KlyWorld *w, KlyDVec3 cam) {
    const RtEnvironment *env = NULL;
    for (uint32_t i = 0; i < f->environment_count; ++i)
        if (f->environments[i].world == w) env = &f->environments[i];
    if (!env && !r->have_default_env) { /* a world nothing collected (none should be): the defaults */
        kly_environment_default(&r->default_env);
        kly_sky_model(&r->default_env.sky, &r->default_sky);
        r->have_default_env = true;
    }
    const KlyEnvironmentDesc *d = env ? &env->desc : &r->default_env;
    const KlySkyModel *sky = env ? &env->sky : &r->default_sky;
    v->sky = sky;
    v->sun_direction = sky->sun_direction;
    v->sun_color = sky->sun_radiance;
    v->suns = NULL;
    v->sun_count = 0;
    v->celestial = NULL;
    if (d->celestial.enabled && r->renderer) {
        celestial_view(r, v, f, d, cam);
        sky = v->sky;
    }
    v->ambient = kly_sky_ambient(sky, kly_v3(0, 1, 0));
    v->ground_ambient = kly_sky_ambient(sky, kly_v3(0, -1, 0));
    v->fog = d->fog;
    v->exposure = d->exposure;
    v->grade = NULL;
    if (d->grading) {
        KlyRenderGrade *g = frame_alloc(r, sizeof *g);
        *g = d->grade;
        g->lut = grade_lut(r, d->grade_lut, &g->lut_size);
        v->grade = g;
    }
    view_lights(r, v, f, w, cam);
    v->flags |= kly_render_view_flags(r->renderer);
}

/* A portal view's scene: the destination world's zones around the virtual
 * camera, lit like the main view. The portal renderer adds the view. */
static bool portal_scene(void *user, const KlyPortalSceneRequest *req, KlyRenderView *view) {
    RtRender *r = user;
    if (!r->frame) return false;
    const RtFrame *f = r->frame;
    lighting(view, f);
    view->camera_position = kly_dv3(req->camera_cell.x * f->cell_size.x + req->camera_local.x,
                                    req->camera_cell.y * f->cell_size.y + req->camera_local.y,
                                    req->camera_cell.z * f->cell_size.z + req->camera_local.z);
    environment(r, view, f, req->world, view->camera_position);
    /* seen through the portal by the main camera's eye: its exposure, not
     * one measured from the portal's own picture (that snapped each frame,
     * so the brightness through a portal pulsed with what was in it) */
    view->shared_exposure = r->main_exposure;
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
    kly_water_renderer_destroy(r->water);
    r->water = r->renderer ? kly_water_renderer_create(r->rhi, KLY_RENDER_HDR_FORMAT, 0) : NULL;
}

typedef struct TerrainDraw {
    RtRender *r;
    const RtFrame *f;
    const KlyRenderView *view;
} TerrainDraw;

static void terrain_mat_free(RtRender *r, RtTerrainMat *m) {
    kly_renderer_material_buffer_destroy(r->renderer, m->table);
    kly_renderer_material_buffer_destroy(r->renderer, m->params);
    for (uint32_t i = 0; i < m->refs.count; ++i) kly_renderer_texture_release(r->renderer, m->refs.keys[i]);
    kly_free(m->refs.keys);
    memset(m, 0, sizeof *m);
}

/* The material of a terrain layer or foliage type (slot), (re)built when
 * the material or the library changed (main thread); NULL without one. */
static RtTerrainMat *terrain_mat(RtRender *r, KlyRenderGraph *g, const KlyTerrain *t, uint32_t l, uint64_t kmat, KlyVec4 color) {
    uint64_t gen = kly_scene_assets_material_generation(r->scene);
    RtTerrainMat *m = NULL;
    kly_vec_foreach(RtTerrainMat, it, &r->terrain_mats) if (it->terrain == t && it->layer == l) m = it;
    if (!kmat) {
        if (m) terrain_mat_free(r, m); /* stays in the list, empty */
        return NULL;
    }
    if (!m) {
        m = kly_vec_push_zero(&r->terrain_mats);
        m->terrain = t;
        m->layer = l;
    }
    if (m->kmat != kmat || m->gen != gen || !m->table.id) {
        terrain_mat_free(r, m);
        m->terrain = t;
        m->layer = l;
        m->kmat = kmat;
        m->gen = gen;
        m->desc = (KlyMaterialDesc){ .base_color = color, .roughness = 0.9f, .base_color_texture = KLY_BINDLESS_NONE };
        if (kly_scene_material_upload(r->scene, r->renderer, kmat, &m->desc, &m->params, &m->refs))
            m->table = kly_renderer_material_table(r->renderer, &m->desc, 1);
    }
    /* drawn once its table is on the GPU (async uploads) */
    return m->table.id && m->desc.shader && kly_renderer_material_table_ready(r->renderer, m->table, g) ? m : NULL;
}

/* The terrain's layers with shader-graph materials. */
static uint32_t terrain_layer_materials(RtRender *r, KlyRenderGraph *g, const KlyTerrain *t, KlyTerrainLayerMaterial *out) {
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    uint32_t n = 0;
    for (uint32_t l = 0; l < s->layer_count && l < KLY_TERRAIN_MAX_LAYERS; ++l) {
        RtTerrainMat *m = terrain_mat(r, g, t, l, s->layers[l].material, s->layers[l].color);
        if (!m) continue;
        out[n++] = (KlyTerrainLayerMaterial){ .layer = l, .pipeline = kly_renderer_terrain_layer_pipeline(r->renderer, m->desc.shader),
                                              .offset_pipeline = kly_renderer_terrain_offset_pipeline(r->renderer, m->desc.shader),
                                              .animated_offset = (kly_renderer_material_shader_flags(r->renderer, m->desc.shader) &
                                                                  KLY_MATERIAL_SHADER_ANIMATED_OFFSET) != 0,
                                              .materials = kly_rhi_buffer_bindless(r->rhi, m->table), .material = 0,
                                              .sampler = kly_renderer_draw_sampler(r->renderer),
                                              .textures = kly_renderer_residency_table(r->renderer) };
    }
    return n;
}

/* Its foliage types with shader-graph materials. */
static uint32_t terrain_foliage_materials(RtRender *r, KlyRenderGraph *g, const KlyTerrain *t, KlyFoliageMaterial *out) {
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    uint32_t n = 0;
    for (uint32_t f = 0; f < s->foliage_count && f < KLY_TERRAIN_MAX_FOLIAGE; ++f) {
        RtTerrainMat *m = terrain_mat(r, g, t, KLY_TERRAIN_MAX_LAYERS + f, s->foliage[f].material, s->foliage[f].color);
        if (!m) continue;
        out[n++] = (KlyFoliageMaterial){ .type = f, .pipeline = kly_renderer_foliage_pipeline(r->renderer, m->desc.shader),
                                         .materials = kly_rhi_buffer_bindless(r->rhi, m->table), .material = 0,
                                         .sampler = kly_renderer_draw_sampler(r->renderer),
                                         .textures = kly_renderer_residency_table(r->renderer),
                                         .depth_pipeline = kly_renderer_foliage_depth_pipeline(r->renderer, m->desc.shader, false),
                                         .shadow_pipeline = kly_renderer_foliage_depth_pipeline(r->renderer, m->desc.shader, true),
                                         .velocity_pipeline = kly_renderer_foliage_velocity_pipeline(r->renderer, m->desc.shader) };
    }
    return n;
}

/* The main view's hook: the terrain writes the depth pre-pass, casts into
 * the sun cascades and is shaded with the view's lights, shadows and AO in
 * the HDR image (before fog, TAA, bloom and tonemapping). */
static void terrain_hook(void *user, KlyRenderGraph *g, const KlyRenderHookContext *c) {
    const TerrainDraw *t = user;
    if (!t->f->terrain || !t->r->terrain) {
        /* water only: after the opaque pass */
        if (c->stage == KLY_RENDER_HOOK_OPAQUE && t->f->water && t->r->water)
            kly_water_render_add(g, t->r->water, t->f->water, c, "water");
        return;
    }
    KlyTerrainView tv = { .view = t->view->view, .proj = c->proj, .camera = t->f->camera_world,
                          .sun_direction = t->view->sun_direction, .sun_color = t->view->sun_color,
                          .ambient = t->view->ambient, .foliage_skip = 1.0f - KLY_CLAMP(t->f->foliage_density, 0.0f, 1.0f),
                          .textures = kly_renderer_residency_table(t->r->renderer),
                          .wind = t->f->has_wind ? &t->f->wind : NULL };
    /* every stage lists the layer materials: vertex offsets move the terrain in all of them */
    KlyTerrainLayerMaterial lm[KLY_TERRAIN_MAX_LAYERS];
    tv.layer_material_count = terrain_layer_materials(t->r, g, t->f->terrain, lm);
    tv.layer_materials = lm;
    tv.view_constants = c->view_constants;
    /* and the foliage materials: alpha clipping cuts depth and shadows too */
    KlyFoliageMaterial fm[KLY_TERRAIN_MAX_FOLIAGE];
    tv.foliage_material_count = terrain_foliage_materials(t->r, g, t->f->terrain, fm);
    tv.foliage_materials = fm;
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
            sv.view_constants[i] = c->shadow->view_constants[i];
        }
        kly_terrain_render_add_shadows(g, t->r->terrain, t->f->terrain, &tv, &sv,
                                       c->stage == KLY_RENDER_HOOK_SHADOW ? "terrain shadows" : "terrain local shadows");
        break;
    }
    case KLY_RENDER_HOOK_VELOCITY:
        tv.prev_view_constants = c->prev_view_constants;
        kly_terrain_render_add_velocity(g, t->r->terrain, t->f->terrain, &tv, c->color, c->depth, "terrain velocity");
        break;
    case KLY_RENDER_HOOK_OPAQUE: {
        KlyTerrainLighting l = { c->view_constants, c->lights, c->cluster_counts, c->cluster_indices, c->shadow_tiles,
                                 c->sun_shadows, c->local_shadows, c->ao };
        tv.lighting = c->view_constants.id ? &l : NULL;
        kly_terrain_render_add(g, t->r->terrain, t->f->terrain, &tv, c->color, c->depth, "terrain");
        if (t->f->water && t->r->water) kly_water_render_add(g, t->r->water, t->f->water, c, "water");
        break;
    }
    }
}

static void foliage_mesh_release(RtRender *r, RtFoliageMesh *m) {
    for (uint32_t k = 0; k < KLY_FOLIAGE_MESH_SLOTS * 4; ++k)
        if (m->tex_keys[k]) kly_renderer_texture_release(r->renderer, m->tex_keys[k]);
    memset(m->tex_keys, 0, sizeof m->tex_keys);
}

typedef KlyVec(KlyVec3) RtV3Vec;
typedef KlyVec(KlyVec2) RtV2Vec;
typedef KlyVec(uint8_t) RtU8Vec;
typedef KlyVec(uint32_t) RtU32Vec;

/* The materials met so far, a slot each (shared by every variant and level). */
typedef struct FoliageMats {
    int32_t mats[KLY_FOLIAGE_MESH_SLOTS];
    uint32_t count;
} FoliageMats;

/* One variant's level of a foliage model, collected. */
typedef struct FoliageModel {
    const KlyModelView *v;
    FoliageMats *mt;
    RtV3Vec pos, nrm;
    RtV2Vec uv;
    RtU8Vec slot;
    RtU32Vec idx;
} FoliageModel;

/* A mesh's submeshes placed by xf, each under the slot of its material
 * (the first KLY_FOLIAGE_MESH_SLOTS materials met get one each; any more
 * share the last). */
static void foliage_model_place(FoliageModel *fm, uint32_t mesh, KlyMat4 xf) {
    const KlyModelView *v = fm->v;
    const KlyCookedMesh *cm = &v->meshes[mesh];
    for (uint32_t si = 0; si < cm->submesh_count; ++si) {
        const KlyCookedSubmesh *sm = &v->submeshes[cm->first_submesh + si];
        if (sm->flags & KLY_SUBMESH_PORTAL) continue;
        FoliageMats *mt = fm->mt;
        uint32_t slot = KLY_FOLIAGE_MESH_SLOTS;
        for (uint32_t k = 0; k < mt->count; ++k)
            if (mt->mats[k] == sm->material) slot = k;
        if (slot == KLY_FOLIAGE_MESH_SLOTS) {
            slot = mt->count < KLY_FOLIAGE_MESH_SLOTS ? mt->count++ : KLY_FOLIAGE_MESH_SLOTS - 1;
            mt->mats[slot] = sm->material;
        }
        uint32_t base = fm->pos.len;
        for (uint32_t i = 0; i < sm->vertex_count; ++i) {
            const KlyCookedVertex *cv = &v->vertices[sm->base_vertex + i];
            const float *m = xf.m;
            KlyVec3 p = kly_v3(cv->position[0], cv->position[1], cv->position[2]);
            KlyVec3 n = kly_v3(cv->normal[0], cv->normal[1], cv->normal[2]);
            kly_vec_push(&fm->pos, kly_v3(m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12], m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                                          m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]));
            kly_vec_push(&fm->nrm, kly_v3_norm(kly_v3(m[0] * n.x + m[4] * n.y + m[8] * n.z, m[1] * n.x + m[5] * n.y + m[9] * n.z,
                                                      m[2] * n.x + m[6] * n.y + m[10] * n.z)));
            kly_vec_push(&fm->uv, kly_v2(cv->uv[0], cv->uv[1]));
            kly_vec_push(&fm->slot, (uint8_t)slot);
        }
        for (uint32_t i = 0; i < sm->index_count; ++i) kly_vec_push(&fm->idx, base + v->indices[sm->first_index + i]);
    }
}

static void foliage_model_free(FoliageModel *fm) {
    kly_vec_free(&fm->pos);
    kly_vec_free(&fm->nrm);
    kly_vec_free(&fm->uv);
    kly_vec_free(&fm->slot);
    kly_vec_free(&fm->idx);
}

/* A foliage type's model (main thread): its variants (top-level nodes
 * named "variant...", else the whole model), each variant's meshes placed
 * by its nodes, its levels of detail authored (nodes named "..._LOD1",
 * "..._LOD2") or else simplified, its materials (base colour, normal,
 * metal-roughness and emission, kly_cooked_foliage_variants). False when
 * the model can't be read. */
static bool foliage_mesh_build(RtRender *r, const KlyTerrain *t, uint32_t type, uint64_t model, uint64_t key, RtFoliageMesh *out) {
    KlyMappedFile f;
    if (!r->assets || !kly_assets_map(r->assets, model, &f)) return false;
    KlyModelView v;
    if (!kly_cooked_model_view(f.data, f.size, &v)) {
        kly_cooked_unmap(&f);
        return false;
    }
    int32_t roots[KLY_FOLIAGE_VARIANTS];
    uint32_t nvar = kly_cooked_foliage_variants(&v, roots, KLY_FOLIAGE_VARIANTS);
    bool whole = nvar == 0;
    if (whole) nvar = 1;
    FoliageMats mt = { .count = 0 };
    FoliageModel fms[KLY_FOLIAGE_VARIANTS][KLY_FOLIAGE_LODS];
    memset(fms, 0, sizeof fms);
    RtU32Vec simp[KLY_FOLIAGE_VARIANTS][KLY_FOLIAGE_LODS];
    memset(simp, 0, sizeof simp);
    KlyFoliageMesh desc = { .key = key, .variant_count = nvar };
    for (uint32_t vi = 0; vi < nvar; ++vi) {
        for (uint32_t l = 0; l < KLY_FOLIAGE_LODS; ++l) {
            FoliageModel *fm = &fms[vi][l];
            fm->v = &v;
            fm->mt = &mt;
            for (uint32_t n = 0; n < v.node_count; ++n) {
                if (v.nodes[n].mesh < 0 || (uint32_t)v.nodes[n].mesh >= v.mesh_count) continue;
                if (!whole && !kly_cooked_node_under(&v, (int32_t)n, roots[vi])) continue;
                if (kly_cooked_node_lod(&v, (int32_t)n) != l) continue;
                /* a variant's nodes relative to its root: every variant stands at the origin */
                KlyMat4 xf = kly_cooked_node_world(&v, (int32_t)n);
                if (!whole) {
                    KlyMat4 rw = kly_cooked_node_world(&v, roots[vi]);
                    xf = kly_mat4_mul(kly_mat4_translate(kly_v3(-rw.m[12], -rw.m[13], -rw.m[14])), xf);
                }
                foliage_model_place(fm, (uint32_t)v.nodes[n].mesh, xf);
            }
            if (whole && l == 0 && !fm->idx.len) /* no nodes: the meshes as they are */
                for (uint32_t m = 0; m < v.mesh_count; ++m) foliage_model_place(fm, m, kly_mat4_identity());
        }
        FoliageModel *l0 = &fms[vi][0];
        KlyFoliageMeshLod *dl = vi ? desc.more[vi - 1].lods : desc.lods;
        uint32_t *dn = vi ? &desc.more[vi - 1].lod_count : &desc.lod_count;
        if (!l0->idx.len) continue;
        dl[0] = (KlyFoliageMeshLod){ l0->pos.data, l0->nrm.data, l0->uv.data, l0->slot.data, l0->pos.len, l0->idx.data, l0->idx.len };
        *dn = 1;
        bool authored = fms[vi][1].idx.len > 0;
        if (authored) { /* the model's own levels, in order while they last */
            for (uint32_t l = 1; l < KLY_FOLIAGE_LODS && fms[vi][l].idx.len; ++l) {
                FoliageModel *fl = &fms[vi][l];
                dl[l] = (KlyFoliageMeshLod){ fl->pos.data, fl->nrm.data, fl->uv.data, fl->slot.data, fl->pos.len, fl->idx.data, fl->idx.len };
                *dn = l + 1;
            }
            continue;
        }
        /* simplified levels: about a half and a sixth of the triangles */
        static const uint32_t div[KLY_FOLIAGE_LODS] = { 1, 2, 6 };
        uint32_t prev = l0->idx.len;
        for (uint32_t l = 1; l < KLY_FOLIAGE_LODS; ++l) {
            kly_vec_resize(&simp[vi][l], l0->idx.len);
            uint32_t n = kly_mesh_simplify(l0->pos.data, l0->pos.len, l0->idx.data, l0->idx.len, l0->idx.len / div[l] / 3 * 3, l == 2,
                                           simp[vi][l].data);
            if (!n || n > prev * 85u / 100u) break;
            dl[l] = dl[0];
            dl[l].indices = simp[vi][l].data;
            dl[l].index_count = n;
            *dn = l + 1;
            prev = n;
        }
    }
    desc.slot_count = KLY_MAX(mt.count, 1u);
    for (uint32_t k = 0; k < desc.slot_count; ++k) {
        KlyFoliageMeshSlot *sl = &desc.slots[k];
        *sl = (KlyFoliageMeshSlot){ .texture = KLY_BINDLESS_NONE, .color = kly_v4(1, 1, 1, 1), .normal_texture = KLY_BINDLESS_NONE,
                                    .metal_rough_texture = KLY_BINDLESS_NONE, .emissive_texture = KLY_BINDLESS_NONE };
        int32_t mi = k < mt.count ? mt.mats[k] : -1;
        if (mi < 0 || (uint32_t)mi >= v.material_count) continue;
        const KlyCookedMaterial *cm = &v.materials[mi];
        sl->color = kly_v4(cm->base_color[0], cm->base_color[1], cm->base_color[2], cm->base_color[3]);
        sl->flags = KLY_FOLIAGE_SLOT_PBR;
        sl->roughness = cm->roughness;
        sl->metallic = cm->metallic;
        sl->normal_scale = 1.0f;
        sl->emissive = kly_v3(cm->emissive[0], cm->emissive[1], cm->emissive[2]);
        if (!r->scene) continue;
        const KlyCookedTexRef *refs[4] = { &cm->base_color_tex, &cm->normal_tex, &cm->metallic_roughness_tex, &cm->emissive_tex };
        uint32_t *dst[4] = { &sl->texture, &sl->normal_texture, &sl->metal_rough_texture, &sl->emissive_texture };
        static const bool linear[4] = { false, true, true, false };
        for (int j = 0; j < 4; ++j) {
            if (!refs[j]->image_guid) continue;
            uint64_t *tk = &out->tex_keys[k * 4 + j];
            *dst[j] = kly_scene_assets_texture(r->scene, r->renderer, refs[j]->image_guid, linear[j], tk);
            /* no zone draws it, so no view gives it a need: without one it
             * would stay at its smallest mips (a palette atlas, as packs'
             * low-poly models use, blurs into one colour there) */
            if (*tk) kly_renderer_texture_set_need_floor(r->renderer, *tk, 1024.0f);
        }
    }
    if (desc.lod_count) kly_terrain_renderer_set_foliage_mesh(r->terrain, t, type, &desc);
    for (uint32_t vi = 0; vi < KLY_FOLIAGE_VARIANTS; ++vi)
        for (uint32_t l = 0; l < KLY_FOLIAGE_LODS; ++l) {
            kly_vec_free(&simp[vi][l]);
            foliage_model_free(&fms[vi][l]);
        }
    kly_cooked_unmap(&f);
    return desc.lod_count != 0;
}

/* Keeps the terrain renderer's foliage models in step with the settings
 * and the cooked models (a recook changes the key: built again). */
static void terrain_foliage_meshes(RtRender *r, const KlyTerrain *t) {
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    for (uint32_t f = 0; f < KLY_TERRAIN_MAX_FOLIAGE; ++f) {
        RtFoliageMesh *have = NULL;
        kly_vec_foreach(RtFoliageMesh, it, &r->foliage_meshes) if (it->terrain == t && it->type == f) have = it;
        uint64_t model = f < s->foliage_count ? s->foliage[f].mesh : 0;
        KlyAssetInfo info;
        uint64_t key = 0;
        if (model && r->assets && kly_assets_info(r->assets, model, &info) && info.cook_state == KLY_COOK_READY && info.cook_key)
            key = kly_hash_combine(model, info.cook_key);
        if (!key) {
            if (have) {
                kly_terrain_renderer_set_foliage_mesh(r->terrain, t, f, NULL);
                foliage_mesh_release(r, have);
                kly_vec_swap_remove(&r->foliage_meshes, (uint32_t)(have - r->foliage_meshes.data));
            }
            continue;
        }
        if (have && have->key == key && kly_terrain_renderer_has_foliage_mesh(r->terrain, t, f, key)) continue;
        if (!have) {
            have = kly_vec_push_zero(&r->foliage_meshes);
            have->terrain = t;
            have->type = f;
        }
        foliage_mesh_release(r, have);
        have->key = key;
        if (!foliage_mesh_build(r, t, f, model, key, have)) kly_log_warn("terrain: foliage \"%s\": its model can't be read", s->foliage[f].name);
    }
}

/* Whether the terrain's layer or foliage materials (those uploaded so far)
 * animate their vertex offsets, or its foliage sways in the wind: the hook
 * draws motion vectors then. */
static bool terrain_animates(const RtRender *r, const KlyTerrain *t) {
    if (kly_terrain_foliage_sways(t)) return true;
    kly_vec_foreach(const RtTerrainMat, m, &r->terrain_mats) if (m->terrain == t && m->desc.shader &&
                                                                (kly_renderer_material_shader_flags(r->renderer, m->desc.shader) &
                                                                 KLY_MATERIAL_SHADER_ANIMATED_OFFSET)) return true;
    return false;
}

void rt_render_terrain_release(RtRender *r, const KlyTerrain *t) {
    if (!r) return;
    kly_terrain_renderer_release(r->terrain, t);
    for (uint32_t i = 0; i < r->foliage_meshes.len;) {
        if (r->foliage_meshes.data[i].terrain == t) {
            foliage_mesh_release(r, &r->foliage_meshes.data[i]);
            kly_vec_swap_remove(&r->foliage_meshes, i);
        } else {
            i++;
        }
    }
    for (uint32_t i = 0; i < r->terrain_mats.len;) {
        if (r->terrain_mats.data[i].terrain == t) {
            terrain_mat_free(r, &r->terrain_mats.data[i]);
            kly_vec_swap_remove(&r->terrain_mats, i);
        } else {
            i++;
        }
    }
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

static bool format_bgra(KlyFormat f);
static bool format_8bit(KlyFormat f);
static bool swapchain_attach(RtRender *r, KlyWindow *window);
static bool present_formats(RtRender *r);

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
    r->assets = assets;
    /* The window's swapchain first, so the renderer draws in its format
     * (usually BGRA) from the start: nothing made from a renderer has to
     * follow it to a replacement (the probe system and skinning once kept
     * a freed one). */
    r->renderer_format = KLY_FORMAT_RGBA8_UNORM;
    bool windowed = window && nw.system && swapchain_attach(r, window);
    if (window && nw.system && !windowed) kly_log_warn("runtime: no swapchain for the window");
    if (windowed) {
        KlyFormat fmt = kly_rhi_swapchain_format(r->swapchain);
        if (format_8bit(fmt)) r->renderer_format = fmt;
    }
    r->bgra = format_bgra(r->renderer_format);
    r->renderer = kly_renderer_create(rhi, &(KlyRendererDesc){ .color_format = r->renderer_format, .texture_streaming = true });
    r->graph = kly_rg_create(rhi);
    if (!r->renderer) {
        rt_render_destroy(r);
        return NULL;
    }
    /* zone geometry (and skinned meshes) uploads on its own submission and
     * draws once resident, offscreen or presenting; captures that must show
     * what was loaded before them wait for it (kly_runtime_wait_resident) */
    kly_renderer_set_async_uploads(r->renderer, true);
    r->history = kly_view_history_create(r->renderer);
    r->probes = kly_probe_system_create(r->renderer);
    r->skin = kly_skin_gpu_create(r->renderer);
    r->scene = kly_scene_assets_create(assets);
    r->ui = kly_ui_renderer_create(rhi);
    portals_create(r);
    if (windowed && !present_formats(r)) {
        rt_render_destroy(r);
        return NULL;
    }
    return r;
}

void rt_render_destroy(RtRender *r) {
    if (!r) return;
    kly_rhi_wait_idle(r->rhi);
    if (r->swapchain) kly_rhi_swapchain_destroy(r->rhi, r->swapchain);
    if (r->convert.id) kly_rhi_texture_destroy(r->rhi, r->convert);
    if (r->readback.id) kly_rhi_buffer_destroy(r->rhi, r->readback);
    kly_rg_destroy(r->graph);
    kly_portal_renderer_destroy(r->portals);
    if (r->renderer) kly_view_history_destroy(r->renderer, r->history);
    kly_probe_system_destroy(r->probes);
    frame_allocs_free(r);
    kly_vec_free(&r->frame_allocs);
    kly_map_free(&r->luts); /* the renderer destroys the textures */
    if (r->renderer)
        kly_vec_foreach(uint64_t, k, &r->moon_texture_keys) kly_renderer_texture_release(r->renderer, *k);
    kly_vec_free(&r->moon_texture_keys);
    kly_map_free(&r->moon_textures);
    kly_vec_foreach(RtTerrainMat, m, &r->terrain_mats) terrain_mat_free(r, m);
    kly_vec_free(&r->terrain_mats);
    kly_vec_foreach(RtFoliageMesh, m, &r->foliage_meshes) foliage_mesh_release(r, m);
    kly_vec_free(&r->foliage_meshes);
    kly_terrain_renderer_destroy(r->terrain);
    kly_water_renderer_destroy(r->water);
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
    if (!r || !r->scene) return;
    /* recooked graphs and .kmat files into the library (it waits for cooks
     * reading it on job threads), then every graph shader the renderer
     * knows swaps to its new code */
    kly_scene_assets_refresh_materials(r->scene);
    for (uint32_t i = 0, n = kly_scene_assets_shader_count(r->scene); i < n; i++) {
        uint64_t graph = kly_scene_assets_shader_at(r->scene, i);
        if (kly_renderer_material_shader_find(r->renderer, graph)) kly_scene_assets_apply_shader(r->scene, r->renderer, graph);
    }
}

KlySceneAssets *rt_render_scene(const RtRender *r) { return r ? r->scene : NULL; }

bool rt_render_zone_resident(const RtGpuZone *z) { return kly_renderer_zone_resident((const KlyRenderZone *)z); }

void rt_render_wait_resident(RtRender *r) {
    if (!r) return;
    kly_renderer_wait_resident(r->renderer);
    r->wait_next = true; /* and what the next frame's collection uploads (skinned meshes) */
}

void rt_render_zone_refresh(RtRender *r, RtGpuZone *z) {
    if (r && z) kly_scene_zone_refresh_materials(r->scene, r->renderer, (KlyRenderZone *)z);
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
bool rt_render_hlod_gpu_pending(const RtHlodMesh *m) { return kly_scene_hlod_gpu_pending(m); }
uint64_t rt_render_hlod_hash(const RtHlodMesh *m) { return kly_scene_hlod_hash(m); }
RtHlodMesh *rt_render_hlod_bake_gpu(RtRender *r, const RtHlodMesh *m) {
    return r && r->renderer ? kly_scene_hlod_bake_gpu(r->scene, r->renderer, m) : NULL;
}
void rt_render_hlod_free(RtHlodMesh *m) { kly_scene_hlod_free(m); }

/* ---- GPU zones ---- */

RtGpuZone *rt_render_upload(RtRender *r, const RtBatch *b) {
    if (!r || !b) return NULL;
    KlyRenderZone *z = kly_scene_upload(r->scene, r->renderer, b);
    if (z) r->live_zones++;
    return (RtGpuZone *)z;
}

void rt_render_zone_move(RtGpuZone *z, KlyMat4 xf) {
    KlyRenderZone *rz = (KlyRenderZone *)z;
    KlyRenderZoneBuffers b = kly_renderer_zone_buffers(rz);
    for (uint32_t i = 0; i < b.instance_count; i++) kly_renderer_zone_set_transforms(rz, i, 1, &xf);
}

void rt_render_zone_set_instance(RtGpuZone *z, uint32_t instance, KlyMat4 xf, bool hidden) {
    KlyRenderZone *rz = (KlyRenderZone *)z;
    kly_renderer_zone_set_transforms(rz, instance, 1, &xf);
    if (kly_renderer_zone_instance_hidden(rz, instance) != hidden) kly_renderer_zone_set_instance_hidden(rz, instance, hidden);
}

void rt_render_zone_hide(RtGpuZone *z, uint32_t instance) {
    KlyRenderZone *rz = (KlyRenderZone *)z;
    if (!kly_renderer_zone_instance_hidden(rz, instance)) kly_renderer_zone_set_instance_hidden(rz, instance, true);
}

void rt_render_zone_cut_motion(RtGpuZone *z, uint32_t instance) { kly_renderer_zone_cut_motion((KlyRenderZone *)z, instance); }

uint32_t rt_render_zone_instances_of(const RtGpuZone *z, uint64_t guid, uint32_t *out, uint32_t cap) {
    return kly_renderer_zone_instances_of((const KlyRenderZone *)z, guid, out, cap);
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
 * (teleport, world change) cuts the history instead (the exposure stays). */
static void camera_motion(RtRender *r, const RtFrame *f, KlyRenderView *view) {
    KlyDVec3 pos = kly_dv3(f->camera_cell.x * f->cell_size.x + f->camera_local.x,
                           f->camera_cell.y * f->cell_size.y + f->camera_local.y,
                           f->camera_cell.z * f->cell_size.z + f->camera_local.z);
    view->camera_position = pos;
    if (r->have_prev_camera && r->prev_world == f->world) {
        KlyVec3 m = kly_v3((float)(pos.x - r->prev_camera.x), (float)(pos.y - r->prev_camera.y),
                           (float)(pos.z - r->prev_camera.z));
        if (kly_v3_len(m) < 25.0f) view->camera_motion = m;
        else kly_view_history_cut(r->history);
    } else if (r->have_prev_camera) {
        kly_view_history_cut(r->history); /* through a portal into another world */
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
static int probe_near_cmp(const void *a, const void *b) {
    float x = ((const float *)a)[0], y = ((const float *)b)[0];
    if (x != y) return x < y ? -1 : 1;
    return ((const float *)a)[1] < ((const float *)b)[1] ? -1 : 1;
}

/* The light probes of the camera's world, camera-relative: the nearest
 * KLY_PROBE_MAX_GRIDS grids and KLY_PROBE_MAX_REFLECTIONS reflection probes. */
static const KlyRenderProbes *frame_probes(RtRender *r, const RtFrame *f, KlyDVec3 cam) {
    if (!r->probes) return NULL;
    KlyProbeDesc *d = f->probe_count ? frame_alloc(r, sizeof(KlyProbeDesc) * f->probe_count) : NULL;
    float (*near)[2] = f->probe_count ? frame_alloc(r, sizeof(float[2]) * f->probe_count) : NULL;
    uint32_t n = 0;
    for (uint32_t i = 0; i < f->probe_count; ++i) {
        const RtProbe *p = &f->probes[i];
        if (p->world != f->world) continue;
        double dx = p->pos.x - cam.x, dy = p->pos.y - cam.y, dz = p->pos.z - cam.z;
        near[n][0] = (float)sqrt(dx * dx + dy * dy + dz * dz);
        near[n][1] = (float)i;
        n++;
    }
    if (n > 1) qsort(near, n, sizeof near[0], probe_near_cmp);
    uint32_t count = 0, grids = 0, refls = 0;
    for (uint32_t k = 0; k < n; ++k) {
        const RtProbe *p = &f->probes[(uint32_t)near[k][1]];
        bool grid = p->type == 0;
        if (grid ? grids >= KLY_PROBE_MAX_GRIDS : refls >= KLY_PROBE_MAX_REFLECTIONS) continue;
        grids += grid;
        refls += !grid;
        KlyVec3 size = p->size;
        KlyProbeDesc *o = &d[count++];
        *o = (KlyProbeDesc){ .id = p->guid, .kind = grid ? KLY_PROBE_GRID : KLY_PROBE_REFLECTION,
                             .center = kly_v3((float)(p->pos.x - cam.x), (float)(p->pos.y - cam.y), (float)(p->pos.z - cam.z)),
                             .half_extents = kly_v3(0.5f * size.x, 0.5f * size.y, 0.5f * size.z), .spacing = p->spacing };
        /* moved or resized: captured again (millimetres) */
        int64_t key[7] = { llround(p->pos.x * 1000.0), llround(p->pos.y * 1000.0), llround(p->pos.z * 1000.0),
                           lrintf(size.x * 1000.0f), lrintf(size.y * 1000.0f), lrintf(size.z * 1000.0f),
                           lrintf(p->spacing * 1000.0f) };
        o->revision = (uint32_t)kly_hash_bytes(key, sizeof key, p->type);
    }
    return kly_probe_system_prepare(r->probes, r->graph, d, count);
}

static bool build_frame(RtRender *r, const RtFrame *f, KlyTexture target) {
    if (!f->width || !f->height || (!target.id && !ensure_readback(r, (uint64_t)f->width * f->height * 4))) return false;
    r->frame = f;
    frame_allocs_free(r); /* the last frame's graph is built and submitted */
    if (f->settings) {
        KlyRenderSettings rs;
        kly_render_settings_from(f->settings, &rs);
        kly_renderer_set_settings(r->renderer, &rs);
    }
    if (r->wait_next) { /* a capture: instances made for this frame draw in it */
        kly_renderer_wait_resident(r->renderer);
        r->wait_next = false;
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
    camera_motion(r, f, &view);
    environment(r, &view, f, f->world, view.camera_position);
    view.focus = f->focus;
    view.probes = frame_probes(r, f, view.camera_position);
    view.cull_flags |= KLY_CULL_HIZ; /* two-phase occlusion with the main view's history */
    view.history = r->history;
    /* portals: composited in linear HDR, the exposure metered on the
     * composite, so what is seen through a portal counts (it stays the same
     * when the camera steps through) */
    if (f->portal_count && (view.flags & KLY_VIEW_AUTO_EXPOSURE)) view.flags |= KLY_VIEW_LINEAR | KLY_VIEW_METER_LATER;
    float morph_t = f->shifting ? KLY_CLAMP(f->blend.t, 0.0f, 1.0f) : 0.0f;
    view.zone_count = scene_zones(r, f, f->world, f->camera_cell, f->camera_local, f->shifting ? 1.0f - morph_t : 0.0f, false);
    view.zones = r->scene_zones.data;
    TerrainDraw td = { r, f, &view };
    if (f->terrain && r->terrain) {
        terrain_foliage_meshes(r, f->terrain);
        view.hook = terrain_hook;
        view.hook_user = &td;
        view.hook_motion = terrain_animates(r, f->terrain);
    } else if (f->water && r->water) {
        view.hook = terrain_hook;
        view.hook_user = &td;
    }
    KlyViewOutputs vo = kly_render_add_view(r->graph, r->renderer, &view, "main");
    r->main_shadows = vo.sun_shadows;
    r->main_exposure = vo.exposure;
    /* light probes: a few recaptured per frame from the main view's scene
     * (the terrain hook's geometry is not in them) */
    if (view.probes && (view.probes->grid_count || view.probes->reflection_count))
        kly_probe_system_capture(r->probes, r->graph, &view, &r->main_shadows, kly_probe_lighting_hash(&view),
                                 f->probe_budget);
    KlyRgTexture color = vo.color;
    /* temporal upscaling: the composites' own motion (portals write theirs
     * into the view's, a shift makes its own) */
    KlyViewOutputs up = vo;
    if (r->portals && f->portal_count) {
        if (f->settings) kly_portal_renderer_apply_settings(r->portals, f->settings);
        KlyPortalCamera cam = { f->world, f->camera_cell, f->camera_local, f->rot, f->proj, f->near_m, iw, ih,
                                vo.temporal ? vo.velocity : (KlyRgTexture){ 0 }, vo.prev_view_proj };
        color = kly_portal_render(r->graph, r->portals, f->portals, f->portal_count, &cam, vo.color, vo.depth);
    }
    if (f->shifting) {
        /* the same camera in the world being left (no history of its own) */
        KlyRenderView from_view = view;
        from_view.history = NULL;
        from_view.hook = NULL; /* the terrain belongs to the camera's world */
        from_view.probes = NULL; /* so do the probes */
        from_view.cull_flags &= ~(uint32_t)KLY_CULL_HIZ;
        from_view.zone_count = scene_zones(r, f, f->blend.from, f->camera_cell, f->camera_local, morph_t, false);
        from_view.zones = r->scene_zones.data;
        from_view.flags = vo.linear ? (uint32_t)KLY_VIEW_LINEAR : 0u; /* composited with the main view's image */
        environment(r, &from_view, f, f->blend.from, view.camera_position);
        KlyViewOutputs from = kly_render_add_view(r->graph, r->renderer, &from_view, "shift_from");
        KlyViewOutputs to = vo;
        to.color = color;
        KlyShiftComposite sc = kly_shift_composite_desc(&f->blend, from, to, kly_v2(0.5f, 0.5f), f->shift_simplified);
        color = kly_render_add_shift_composite(r->graph, r->renderer, &sc);
        if (vo.temporal) up.velocity = kly_render_add_shift_velocity(r->graph, r->renderer, &sc);
    }
    kly_render_add_view_metering(r->graph, r->renderer, color, &vo);
    color = kly_render_add_view_upscale(r->graph, r->renderer, color, &up, r->history, f->width, f->height);
    KlyUiDraw ui = { 0 };
    if (f->ui && r->ui && f->ui(f->ui_user, r->ui, &ui)) kly_render_add_ui(r->graph, r->ui, &ui, 0, color, false);
    r->main_shadows = (KlyRenderSharedShadows){ 0 };
    r->main_exposure = (KlyRgBuffer){ 0 };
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

void rt_render_detach_window(RtRender *r) {
    if (!r) return;
    if (r->swapchain || r->convert.id) kly_rhi_wait_idle(r->rhi);
    if (r->swapchain) kly_rhi_swapchain_destroy(r->rhi, r->swapchain);
    if (r->convert.id) kly_rhi_texture_destroy(r->rhi, r->convert);
    r->convert = (KlyTexture){ 0 };
    r->convert_format = KLY_FORMAT_UNDEFINED;
    r->convert_w = r->convert_h = 0;
    r->swapchain = NULL;
    r->window = NULL;
    r->sc_width = r->sc_height = 0;
}

static bool format_bgra(KlyFormat f) { return f == KLY_FORMAT_BGRA8_UNORM || f == KLY_FORMAT_BGRA8_SRGB; }
static bool format_srgb(KlyFormat f) { return f == KLY_FORMAT_RGBA8_SRGB || f == KLY_FORMAT_BGRA8_SRGB; }
static bool format_8bit(KlyFormat f) {
    return f == KLY_FORMAT_RGBA8_UNORM || f == KLY_FORMAT_RGBA8_SRGB || format_bgra(f);
}

/* How frames in the renderer's format `from` reach a swapchain in `to`:
 * the bytes as they are (the same channel order: an sRGB and a UNORM
 * format of it hold the same encoded bytes, which the display shows
 * alike), or through a texture in the renderer's channel order and the
 * swapchain's encoding, blitted into the image (a blit converts channel
 * order and bit depth, and its sRGB decode and re-encode cancel).
 * *via = UNDEFINED: copied as they are. False when neither works. */
static bool present_route(KlyRhi *rhi, KlyFormat from, KlyFormat to, KlyFormat *via) {
    *via = KLY_FORMAT_UNDEFINED;
    if (from == to || (format_8bit(from) && format_8bit(to) && format_bgra(from) == format_bgra(to))) return true;
    if (!format_8bit(from) || (!format_8bit(to) && to != KLY_FORMAT_RGB10A2_UNORM)) return false;
    KlyFormat mid = format_bgra(from) ? (format_srgb(to) ? KLY_FORMAT_BGRA8_SRGB : KLY_FORMAT_BGRA8_UNORM)
                                      : (format_srgb(to) ? KLY_FORMAT_RGBA8_SRGB : KLY_FORMAT_RGBA8_UNORM);
    if (!kly_rhi_format_blits(rhi, mid, false) || !kly_rhi_format_blits(rhi, to, true)) return false;
    *via = mid;
    return true;
}

/* The window's swapchain (no format decisions). */
static bool swapchain_attach(RtRender *r, KlyWindow *window) {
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
    return true;
}

/* Frames to the swapchain: as they are when the formats agree, else
 * converted on the way (the renderer, its pipelines and everything made
 * from it stay). */
static bool present_formats(RtRender *r) {
    KlyFormat fmt = kly_rhi_swapchain_format(r->swapchain);
    r->convert_format = KLY_FORMAT_UNDEFINED;
    if (!present_route(r->rhi, r->renderer_format, fmt, &r->convert_format)) {
        kly_log_error("runtime: the window's swapchain format can't take the renderer's frames");
        rt_render_detach_window(r);
        return false;
    }
    if (r->convert_format) kly_log_info("runtime: frames are converted to the window's swapchain format");
    r->attached = true;
    return true;
}

bool rt_render_attach_window(RtRender *r, KlyWindow *window) {
    if (!r->renderer || !swapchain_attach(r, window)) return false;
    return present_formats(r);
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
    if (r->convert_format && (!r->convert.id || r->convert_w != r->sc_width || r->convert_h != r->sc_height)) {
        if (r->convert.id) {
            kly_rhi_wait_idle(r->rhi); /* earlier frames read it */
            kly_rhi_texture_destroy(r->rhi, r->convert);
        }
        r->convert = kly_rhi_texture_create(r->rhi, &(KlyTextureDesc){
            .format = r->convert_format, .width = r->sc_width, .height = r->sc_height,
            .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_SRC | KLY_TEXTURE_TRANSFER_DST, .name = "present-convert" });
        if (!r->convert.id) return false;
        r->convert_w = r->sc_width;
        r->convert_h = r->sc_height;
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
    if (r->convert_format) {
        /* the bytes into a texture of the renderer's layout, then a blit
         * converts them into the swapchain's format */
        pre[0].texture = r->convert;
        kly_cmd_barriers(cmd, pre, 2);
        kly_cmd_copy_buffer_to_texture(cmd, r->readback, 0, r->convert, 0, 0);
        KlyBarrier mid[2] = { { .texture = r->convert, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_TRANSFER_READ },
                              { .texture = img, .before = KLY_RHI_ACCESS_NONE, .after = KLY_RHI_ACCESS_TRANSFER_WRITE, .discard = true } };
        kly_cmd_barriers(cmd, mid, 2);
        kly_cmd_blit_texture(cmd, r->convert, img);
    } else {
        kly_cmd_barriers(cmd, pre, 2);
        kly_cmd_copy_buffer_to_texture(cmd, r->readback, 0, img, 0, 0);
    }
    KlyBarrier to_present = { .texture = img, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_PRESENT };
    kly_cmd_barriers(cmd, &to_present, 1);
    kly_rhi_submit(r->rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1, .swapchain = r->swapchain });
    kly_rhi_frame_end(r->rhi);
    bool shown = kly_rhi_swapchain_present(r->rhi, r->swapchain);
    r->presented += shown;
    return shown;
}

bool rt_render_present_info(const RtRender *r, bool *vsync, bool *vsync_optional, uint32_t *width, uint32_t *height,
                            uint32_t *presented) {
    if (!r || !r->swapchain) return false;
    *vsync = kly_rhi_swapchain_vsync(r->swapchain);
    *vsync_optional = kly_rhi_swapchain_vsync_optional(r->swapchain);
    *width = r->sc_width;
    *height = r->sc_height;
    *presented = r->presented;
    return true;
}
