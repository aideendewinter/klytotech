/* Klytotech editor — viewport scene drawing through the engine renderer.
 *
 * The viewport extracts, per resident zone, mesh instances (entities with
 * a KlyStaticMesh, solved tiles' kit meshes) and proxy boxes (entities
 * without a mesh, LOD footprints; see ed_viewport.c and ed_build.c). Meshes
 * come from the project's cooked assets through the renderer's asset
 * library (kly/render_assets.h): the same cook, materials, textures and
 * FULL render path the runtime uses, so a zone looks the same in the editor
 * and in the game. Each zone's meshes become one KlyRenderZone (instanced
 * per kit piece, merged otherwise) and its boxes another (a shared unit
 * cube, one material per colour); both are re-cooked only when the zone's
 * content hash changes. Meshes the library doesn't know (not cooked yet,
 * missing asset) fall back to their proxy box.
 *
 * The view is camera-relative (the camera sits at the origin and every
 * zone is offset from it) and keeps a view history (TAA, two-phase
 * occlusion culling). The selection is cooked into its own small zone and
 * drawn as an outline over the image.
 *
 * Tiers. A full-screen pass over the lit image tints surfaces lying in a
 * Full neighbour's core and desaturates those in LOD zones, from the scene
 * depth, so real meshes, terrain and proxies all show their zone's tier.
 *
 * Hot reload. The editor owns the asset database (ed_assets.c) and hands it
 * over with a generation that changes whenever a model or image recooks:
 * the model library is then refreshed (recooked models remapped) and every
 * zone is recooked, which uploads recooked images as new textures (the
 * renderer keys them by GUID and cook key).
 *
 * Skinned meshes (animated entities) are skinned on the GPU like the
 * runtime does (kly/anim_gpu.h): one instance per entity, its palette and
 * morph weights updated every frame from the animation preview, drawn as
 * its own zone (and outlined when selected). A mesh re-baked in place
 * (a character's slider) keeps its instance, which uploads what changed.
 * A panel's scene (the Character panel's front view) is a second view of
 * this renderer with a history of its own: the viewport's instance of its
 * character seen from the panel's camera when the viewport draws it this
 * frame, else an instance of the panel's own.
 *
 * Shader-graph materials. Meshes with KlyStaticMesh.material are cooked
 * with that material (kly/render_assets.h). The Shader Graph panel pushes
 * live compiles here: the scene library's data for the graph is replaced
 * and the renderer's shader under the graph's key swapped, so drawn
 * zones pick the new code at once; when the parameter layout or pipeline
 * flags change, every zone is recooked (zone_hash includes mat_gen). The
 * panel's preview renders a sphere, plane or cube with the graph's shader
 * and default parameters through the same FULL path.
 *
 * Portals. Linked portals of the active world's loaded zones (the scene's
 * surfaces, ed_portal_surfaces) are drawn by the runtime's portal renderer
 * (kly/portal_render.h): the same planning, budgets, oblique views and
 * composite, each view showing the zones the viewport drew this frame
 * from the virtual camera, lit like the viewport. A portal into another
 * world shows that world's zone, which the editor loads read-only for it
 * (ed_portal_foreign_zones; EdSceneZone.world): its meshes are cooked like
 * the active world's and drawn only in the views through the portal.
 *
 * Thumbnails (Assets panel): a model is rendered on its own through the
 * same FULL path into a small view; an image is uploaded through the
 * renderer's texture cache. ed_gpu.c copies either into the tile. Their
 * temporary zones and textures are released a few frames later. */
#include "ed_internal.h"
#include "kly/shift_render.h"
#include "kly/anim_gpu.h"
#include "kly/assets.h"
#include "kly/character.h"
#include "kly/log.h"
#include "kly/material.h"
#include "kly/portal_render.h"
#include "kly/render.h"
#include "kly/render_assets.h"
#include "kly/terrain_render.h"
#include "kly/world.h"
#include "kly/water_render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* A zone's upload: the geometry drawn, and the one replacing it, which
 * uploads asynchronously and takes over once it is on the GPU (an edit
 * never blanks the zone for a frame). */
typedef struct CachedZone {
    KlyZoneKey key;
    uint64_t hash;
    KlyRenderZone *boxes, *meshes;     /* the latest cook */
    KlyRenderZone *old_boxes, *old_meshes; /* drawn until the latest is resident */
    bool used;
} CachedZone;

/* Something to release once no frame in flight can still use it. */
typedef struct Retired {
    KlyRenderZone *zone;
    uint64_t texture_key; /* renderer texture reference, 0 = none */
    uint32_t frames;      /* frames left */
} Retired;

typedef struct SkinInst {
    uint64_t key, mesh_gen;
    KlySkinInstance *inst;
    uint64_t tex_keys[KLY_CHAR_MAX_TEXTURES];
    uint32_t tex_count;
    bool used;
    uint8_t lod_level, lod_from, lod_fade; /* its level of detail, the one it fades from, frames into that */
    bool lod_seen;
} SkinInst;
typedef KlyVec(SkinInst) SkinInstVec;

/* A terrain layer's (or foliage type's) shader-graph material. */
typedef struct EdTerrainMat {
    const KlyTerrain *terrain;
    uint32_t slot;            /* splat layer, or KLY_TERRAIN_MAX_LAYERS + foliage type */
    uint64_t kmat, gen;
    KlyMaterialDesc desc;
    KlyBuffer table, params;
    KlySceneTextureRefs refs;
} EdTerrainMat;

typedef struct TierPipe {
    KlyFormat format;
    KlyPipeline pipe;
} TierPipe;

/* A thumbnail whose zone is uploading. */
typedef struct PendingThumb {
    uint64_t guid;
    uint32_t kind;
    KlyRenderZone *zone;
    KlyAabb bounds;
} PendingThumb;

/* A node preview's zone (ed_scene_gpu_node_preview). */
typedef struct NodePreviewZone {
    KlyRenderZone *zone;
    uint64_t key, tag, mesh;
    KlyAabb bounds;
} NodePreviewZone;

typedef struct EdLut {
    uint64_t guid, cook_key;
    uint32_t lut, size;  /* KLY_BINDLESS_NONE: not a LUT */
    bool dead;           /* replaced by a newer cook */
} EdLut;

/* A zone drawn this frame, its origin relative to the active zone (for
 * another world's zone: relative to its base cell in that world). */
typedef struct DrawnZone {
    KlyRenderZone *zone;
    KlyVec3 offset;
    KlyWorld *world;   /* NULL: the active world */
    KlyIVec3 base;
} DrawnZone;

struct EdSceneGpu {
    /* the active world's environment as last read, and its sky model */
    KlyEnvironmentDesc env;
    KlySkyModel sky;
    KlyRenderGrade grade;
    bool have_env;
    /* a celestial sky (env.celestial enabled): its bodies and lights now */
    KlySkyCelestial cel;
    KlyRenderSun suns[KLY_RENDER_MAX_SUNS];
    uint32_t sun_count;
    bool celestial;
    KlyVec3 sun_direction, sun_color;
    KlyVec(struct EdMoonTex { uint64_t guid; uint64_t key; uint32_t index; }) moon_textures;
    /* grading LUTs loaded from image assets, like the runtime's; replaced
     * ones are destroyed with the asset library */
    KlyVec(EdLut) luts;
    /* the view's lights this frame (nearest first within reach, GUID order) */
    KlyVec(KlyRenderLight) view_lights;
    KlyRhi *rhi;
    KlyRenderer *renderer;
    KlyViewHistory *history;
    KlyProbeSystem *probes;   /* the scene's light probes */
    KlyVec(KlyProbeDesc) view_probes;
    KlyTerrainRenderer *terrain;
    KlyWaterRenderer *water;
    KlyVec(CachedZone) zones;
    /* project assets (owned by the editor) */
    KlyAssetDb *db;
    uint64_t asset_gen;
    KlySceneAssets *lib;
    KlyMap path_models; /* hash of a tile mesh path -> model GUID + 1 (0 + 1 = unknown) */
    /* selection outline */
    uint64_t sel_hash;
    KlyRenderZone *sel_boxes, *sel_meshes;
    /* camera motion for TAA */
    KlyVec3 prev_cam;
    bool have_prev;
    EdSceneGpuStats stats;
    KlyVec(Retired) retired;
    TierPipe tier_pipes[2];
    uint32_t tier_pipe_count;
    /* skinned meshes */
    KlySkinGpu *skin;
    bool skin_failed;
    SkinInstVec skins;
    /* a panel's view (the Character panel's preview): its history, and its
     * skins' own instances when the viewport doesn't draw them */
    KlyViewHistory *panel_history;
    SkinInstVec panel_skins;
    KlyVec3 panel_prev_cam;
    bool panel_had_prev, panel_was_shared;
    /* shader-graph materials (live edits) */
    uint64_t mat_gen;
    KlyVec(uint64_t) mat_layouts; /* (key, layout hash) pairs: a change recooks zones */
    /* material previews, one per slot (ed_gpu_material_preview_in) */
    struct ScenePreview {
        KlyRenderZone *zone;
        uint64_t key;
        KlyAabb bounds;
        KlyBuffer params;
        KlyVec(uint64_t) tex_refs; /* textures its parameter block holds */
    } previews[ED_MATERIAL_PREVIEWS];
    /* node previews: a plane (or the preview mesh) per slot with its preview shader */
    KlyVec(NodePreviewZone) node_zones;
    KlyVec(PendingThumb) pending_thumbs;
    float preview_time;
    bool wait_next; /* ed_scene_gpu_wait_resident: the next frame waits for its uploads */
    KlyVec(EdTerrainMat) terrain_mats;
    /* portal views: the renderer, this frame's zones and main view */
    KlyPortalRenderer *portals;
    KlyVec(DrawnZone) drawn;
    KlyVec(KlyViewZone) portal_zones;
    KlyVec(KlyRenderLight) portal_lights;
    const EdScene *portal_scene;
    const KlyRenderView *portal_main;
    /* unit cube centred on the origin */
    KlyVec3 pos[24], nrm[24];
    KlyVec2 uv[24];
    uint32_t idx[36];
};

static void make_cube(EdSceneGpu *s) {
    static const float faces[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (int f = 0; f < 6; f++) {
        KlyVec3 n = kly_v3(faces[f][0], faces[f][1], faces[f][2]);
        KlyVec3 u = fabsf(n.y) > 0.5f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
        KlyVec3 v = kly_v3_cross(n, u);
        for (int k = 0; k < 4; k++) {
            float su = (k == 1 || k == 2) ? 1.0f : -1.0f, sv = (k >= 2) ? 1.0f : -1.0f;
            KlyVec3 p = kly_v3_add(n, kly_v3_add(kly_v3_scale(u, su), kly_v3_scale(v, sv)));
            s->pos[f * 4 + k] = kly_v3_scale(p, 0.5f);
            s->nrm[f * 4 + k] = n;
            s->uv[f * 4 + k] = kly_v2(su * 0.5f + 0.5f, sv * 0.5f + 0.5f);
        }
        uint32_t b = (uint32_t)f * 4;
        uint32_t tri[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
        memcpy(&s->idx[f * 6], tri, sizeof tri);
    }
}

/* A portal view's scene: the zones drawn this frame around the virtual
 * camera, lit like the viewport (runtime_render.c's portal_scene). */
static bool portal_scene(void *user, const KlyPortalSceneRequest *req, KlyRenderView *view) {
    EdSceneGpu *s = user;
    const EdScene *scene = s->portal_scene;
    if (!scene || !s->portal_main || !req->world) return false;
    bool other = req->world != scene->world;
    KlyIVec3 cs = kly_world_cell_size(req->world);
    KlyVec3 cam = kly_v3_add(kly_portal_rebase(cs, req->camera_cell, scene->anchor), req->camera_local);
    *view = *s->portal_main;
    view->history = NULL;
    view->hook = NULL; /* the terrain draws in the viewport only */
    view->cull_flags &= ~(uint32_t)KLY_CULL_HIZ;
    view->camera_motion = kly_v3(0, 0, 0);
    if (req->reduced) view->flags |= KLY_VIEW_REDUCED;
    kly_vec_clear(&s->portal_zones);
    kly_vec_foreach(DrawnZone, d, &s->drawn) {
        if (d->world != (other ? req->world : NULL)) continue;
        /* another world's zones sit relative to their own base cell */
        KlyVec3 c = other ? kly_v3_add(kly_portal_rebase(cs, req->camera_cell, d->base), req->camera_local) : cam;
        kly_vec_push(&s->portal_zones, ((KlyViewZone){ d->zone, kly_v3_sub(d->offset, c) }));
    }
    view->zones = s->portal_zones.data;
    view->zone_count = s->portal_zones.len;
    kly_vec_clear(&s->portal_lights);
    if (other) { /* the viewport's lights belong to the active world */
        view->lights = NULL;
        view->light_count = 0;
        view->probes = NULL;
        return true;
    }
    for (uint32_t i = 0; i < scene->lights.len && s->portal_lights.len < 64; i++) {
        KlyRenderLight l = scene->lights.data[i].light;
        if (kly_v3_dist(l.position, cam) - l.range > 250.0f) continue;
        l.position = kly_v3_sub(l.position, cam);
        kly_vec_push(&s->portal_lights, l);
    }
    view->lights = s->portal_lights.data;
    view->light_count = s->portal_lights.len;
    return true;
}

EdSceneGpu *ed_scene_gpu_create(KlyRhi *rhi) {
    EdSceneGpu *s = KLY_NEW(EdSceneGpu);
    s->rhi = rhi;
    s->renderer = kly_renderer_create(rhi, NULL);
    if (!s->renderer) kly_log_warn("editor: renderer unavailable, the viewport stays empty");
    else s->history = kly_view_history_create(s->renderer);
    if (s->renderer) s->probes = kly_probe_system_create(s->renderer);
    /* viewport zones and skinned meshes upload on their own submission
     * (drawn once resident); kly_editor_wait_resident for captures */
    if (s->renderer) kly_renderer_set_async_uploads(s->renderer, true);
    if (s->renderer) s->terrain = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
    if (s->renderer) s->portals = kly_portal_renderer_create(rhi, s->renderer, &(KlyPortalRendererDesc){ .scene = portal_scene, .user = s });
    if (s->renderer) s->water = kly_water_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
    make_cube(s);
    return s;
}

static void terrain_mats_release(EdSceneGpu *s, const KlyTerrain *t);

static void zone_free(EdSceneGpu *s, CachedZone *z) {
    KlyRenderZone *all[4] = { z->boxes, z->meshes, z->old_boxes, z->old_meshes };
    for (int i = 0; i < 4; i++)
        if (all[i]) kly_renderer_zone_destroy(s->renderer, all[i]);
    z->boxes = z->meshes = z->old_boxes = z->old_meshes = NULL;
}

static void selection_free(EdSceneGpu *s) {
    if (s->sel_boxes) kly_renderer_zone_destroy(s->renderer, s->sel_boxes);
    if (s->sel_meshes) kly_renderer_zone_destroy(s->renderer, s->sel_meshes);
    s->sel_boxes = s->sel_meshes = NULL;
    s->sel_hash = 0;
}

static void retired_flush(EdSceneGpu *s, bool all) {
    for (uint32_t i = 0; i < s->retired.len;) {
        Retired *r = &s->retired.data[i];
        if (!all && r->frames) {
            r->frames--;
            i++;
            continue;
        }
        if (r->zone) kly_renderer_zone_destroy(s->renderer, r->zone);
        if (r->texture_key) kly_renderer_texture_release(s->renderer, r->texture_key);
        kly_vec_swap_remove(&s->retired, i);
    }
}

static void retire(EdSceneGpu *s, KlyRenderZone *z, uint64_t texture_key) {
    kly_vec_push(&s->retired, ((Retired){ z, texture_key, KLY_MAX_FRAMES_IN_FLIGHT + 1 }));
}

/* Thumbnail and preview zones upload like the scene's (asynchronously) and
 * are drawn once resident (ED_GPU_WAITING until then). */
static KlyRenderZone *zone_now(EdSceneGpu *s, const KlyZoneBatch *b, const KlyMaterialDesc *mats, uint32_t n) {
    return kly_renderer_zone_create(s->renderer, b, mats, n);
}

void ed_scene_gpu_wait_resident(EdSceneGpu *s) {
    if (!s || !s->renderer) return;
    kly_renderer_wait_resident(s->renderer);
    s->wait_next = true;
}

void ed_scene_gpu_frame_end(EdSceneGpu *s) {
    if (s) retired_flush(s, false);
}

/* A skin instance goes away; its textures once the GPU is done with them. */
static void skin_inst_free(EdSceneGpu *s, SkinInst *k) {
    kly_skin_instance_destroy(s->skin, k->inst);
    k->inst = NULL;
    for (uint32_t t = 0; t < k->tex_count; ++t) retire(s, NULL, k->tex_keys[t]);
    k->tex_count = 0;
}

static void skins_free(EdSceneGpu *s) {
    kly_vec_foreach(SkinInst, k, &s->skins) skin_inst_free(s, k);
    kly_vec_clear(&s->skins);
    kly_vec_foreach(SkinInst, k, &s->panel_skins) skin_inst_free(s, k);
    kly_vec_clear(&s->panel_skins);
}

/* Zones hold texture references from the library: drop them before it. */
static void assets_close(EdSceneGpu *s) {
    skins_free(s);
    kly_vec_foreach(CachedZone, z, &s->zones) zone_free(s, z);
    kly_vec_clear(&s->zones);
    selection_free(s);
    retired_flush(s, true);
    if (s->renderer)
        kly_vec_foreach(struct EdMoonTex, t, &s->moon_textures) if (t->key) kly_renderer_texture_release(s->renderer, t->key);
    kly_vec_clear(&s->moon_textures);
    kly_scene_assets_destroy(s->lib);
    s->lib = NULL;
    s->db = NULL;
    kly_vec_foreach(EdLut, l, &s->luts) if (l->lut != KLY_BINDLESS_NONE) kly_renderer_lut_destroy(s->renderer, l->lut);
    kly_vec_clear(&s->luts);
    kly_map_clear(&s->path_models);
}

void ed_scene_gpu_set_assets(EdSceneGpu *s, KlyAssetDb *db, uint64_t generation) {
    if (!s) return;
    if (db != s->db) {
        assets_close(s);
        s->db = db;
        s->lib = db ? kly_scene_assets_create(db) : NULL;
        s->asset_gen = generation;
        return;
    }
    if (generation != s->asset_gen) {
        /* Recooked or moved assets: remap models, resolve tile paths again,
         * and recook every zone (zone_hash includes the generation). */
        kly_scene_assets_refresh(s->lib);
        kly_map_clear(&s->path_models);
        s->asset_gen = generation;
    }
}

void ed_scene_gpu_destroy(EdSceneGpu *s) {
    if (!s) return;
    assets_close(s);
    kly_vec_free(&s->moon_textures);
    if (s->renderer) {
        for (uint32_t i = 0; i < ED_MATERIAL_PREVIEWS; i++) {
            kly_renderer_zone_destroy(s->renderer, s->previews[i].zone);
            kly_rhi_buffer_destroy(s->rhi, s->previews[i].params);
            kly_vec_foreach(uint64_t, k, &s->previews[i].tex_refs) kly_renderer_texture_release(s->renderer, *k);
        }
        for (uint32_t i = 0; i < s->node_zones.len; i++) kly_renderer_zone_destroy(s->renderer, s->node_zones.data[i].zone);
    }
    kly_vec_free(&s->node_zones);
    if (s->portals) kly_portal_renderer_destroy(s->portals);
    kly_vec_free(&s->drawn);
    kly_vec_free(&s->portal_zones);
    kly_vec_free(&s->portal_lights);
    for (uint32_t i = 0; i < ED_MATERIAL_PREVIEWS; i++) kly_vec_free(&s->previews[i].tex_refs);
    if (s->renderer) kly_vec_foreach(PendingThumb, p, &s->pending_thumbs) kly_renderer_zone_destroy(s->renderer, p->zone);
    kly_vec_free(&s->pending_thumbs);
    kly_vec_free(&s->mat_layouts);
    kly_vec_free(&s->retired);
    for (uint32_t i = 0; i < s->tier_pipe_count; i++) kly_rhi_pipeline_destroy(s->rhi, s->tier_pipes[i].pipe);
    kly_vec_free(&s->zones);
    kly_map_free(&s->path_models);
    kly_terrain_renderer_destroy(s->terrain);
    kly_water_renderer_destroy(s->water);
    terrain_mats_release(s, NULL);
    kly_vec_free(&s->terrain_mats);
    skins_free(s);
    kly_vec_free(&s->skins);
    kly_vec_free(&s->panel_skins);
    kly_vec_free(&s->luts);
    kly_vec_free(&s->view_lights);
    kly_vec_free(&s->view_probes);
    kly_probe_system_destroy(s->probes);
    kly_skin_gpu_destroy(s->skin);
    if (s->renderer) {
        if (s->panel_history) kly_view_history_destroy(s->renderer, s->panel_history);
        kly_view_history_destroy(s->renderer, s->history);
        kly_renderer_destroy(s->renderer);
    }
    kly_free(s);
}

void ed_scene_gpu_release_terrain(EdSceneGpu *s, const KlyTerrain *t) {
    if (!s) return;
    kly_terrain_renderer_release(s->terrain, t);
    terrain_mats_release(s, t);
}

bool ed_scene_gpu_mesh_bounds(EdSceneGpu *s, uint64_t model, uint32_t mesh, KlyAabb *out) {
    return s && s->lib && kly_scene_assets_mesh_bounds(s->lib, model, mesh, out);
}

EdSceneGpuStats ed_scene_gpu_stats(const EdSceneGpu *s) {
    EdSceneGpuStats st = s ? s->stats : (EdSceneGpuStats){ 0 };
    if (s) st.skin_instances = s->skins.len + s->panel_skins.len;
    if (s) st.rebake_bytes = kly_skin_gpu_rebake_bytes(s->skin);
    if (s && s->renderer) st.textures = kly_renderer_texture_count(s->renderer);
    if (s) st.models = kly_scene_assets_model_count(s->lib);
    return st;
}

/* Model GUID of a mesh entry: its own, or its asset path's (cached). */
static uint64_t mesh_model(EdSceneGpu *s, const EdSceneMesh *m) {
    uint64_t guid = m->model;
    if (!guid && m->path && s->db) {
        uint64_t key = kly_hash_bytes(m->path, strlen(m->path), 0x7a11ull);
        uint64_t v = kly_map_get_or(&s->path_models, key, 0);
        if (!v) {
            v = kly_assets_find(s->db, m->path) + 1;
            kly_map_set(&s->path_models, key, v);
        }
        guid = v - 1;
    }
    return guid && kly_scene_assets_has_model(s->lib, guid) ? guid : 0;
}

static KlyVec4 rgba_v4(uint32_t c) {
    return kly_v4((float)(c >> 24) / 255.0f, (float)((c >> 16) & 0xff) / 255.0f, (float)((c >> 8) & 0xff) / 255.0f,
                  (float)(c & 0xff) / 255.0f);
}

typedef struct ProxyBox {
    KlyMat4 model;
    uint32_t color;
} ProxyBox;
typedef KlyVec(ProxyBox) ProxyVec;
typedef KlyVec(KlySceneInstance) InstVec;

/* Proxy boxes: a shared unit cube, one mesh entry (and material) per colour. */
static KlyRenderZone *cook_boxes(EdSceneGpu *s, const ProxyBox *boxes, uint32_t n) {
    if (!n) return NULL;
    KlyCookInstance *inst = KLY_NEW_ARRAY(KlyCookInstance, n);
    KlyVec(uint32_t) colors = { 0 };
    KlyVec(KlyMaterialDesc) mats = { 0 };
    for (uint32_t i = 0; i < n; i++) {
        uint32_t m = 0;
        while (m < colors.len && colors.data[m] != boxes[i].color) m++;
        if (m == colors.len) {
            kly_vec_push(&colors, boxes[i].color);
            kly_vec_push(&mats, ((KlyMaterialDesc){ .base_color = rgba_v4(boxes[i].color), .roughness = 0.8f,
                                                    .base_color_texture = KLY_BINDLESS_NONE }));
        }
        inst[i] = (KlyCookInstance){ .mesh = m, .transform = boxes[i].model, .entity_guid = i + 1 };
    }
    KlySubmesh *subs = KLY_NEW_ARRAY(KlySubmesh, colors.len);
    KlyCookMesh *meshes = KLY_NEW_ARRAY(KlyCookMesh, colors.len);
    for (uint32_t m = 0; m < colors.len; m++) {
        subs[m] = (KlySubmesh){ 0, 36, m };
        meshes[m] = (KlyCookMesh){ .mesh_id = 0xed17cbe + m,
                                   .data = { .positions = s->pos, .normals = s->nrm, .uvs = s->uv, .vertex_count = 24,
                                             .indices = s->idx, .index_count = 36, .submeshes = &subs[m], .submesh_count = 1 } };
    }
    KlyZoneBatch batch;
    KlyRenderZone *rz = NULL;
    if (kly_zone_cook(&(KlyZoneCookDesc){ .meshes = meshes, .mesh_count = colors.len, .instances = inst, .instance_count = n,
                                         .materials = mats.data, .material_count = mats.len, .instancing_threshold = 1 },
                      &batch)) {
        rz = kly_renderer_zone_create(s->renderer, &batch, mats.data, mats.len);
        kly_zone_batch_free(&batch);
    }
    kly_free(inst);
    kly_free(subs);
    kly_free(meshes);
    kly_vec_free(&colors);
    kly_vec_free(&mats);
    return rz;
}

static KlyRenderZone *cook_meshes(EdSceneGpu *s, const KlySceneInstance *inst, uint32_t n) {
    if (!n || !s->lib) return NULL;
    KlySceneBatch *b = kly_scene_cook(s->lib, inst, n);
    KlyRenderZone *z = b ? kly_scene_upload(s->lib, s->renderer, b) : NULL;
    kly_scene_batch_free(b);
    return z;
}

/* A zone's meshes (resolved) and boxes (proxies, unresolved meshes). */
static void zone_lists(EdSceneGpu *s, const EdScene *scene, const EdSceneZone *z, InstVec *inst, ProxyVec *boxes) {
    for (uint32_t i = 0; i < z->mesh_count; i++) {
        const EdSceneMesh *m = &scene->meshes.data[z->first_mesh + i];
        uint64_t guid = mesh_model(s, m);
        if (guid) kly_vec_push(inst, ((KlySceneInstance){ guid, m->mesh, m->transform, i + 1, m->material }));
        else kly_vec_push(boxes, ((ProxyBox){ m->proxy, m->proxy_color }));
    }
    for (uint32_t i = 0; i < z->box_count; i++) {
        const EdSceneBox *b = &scene->boxes.data[z->first_box + i];
        kly_vec_push(boxes, ((ProxyBox){ b->model, b->color }));
    }
}

static uint64_t zone_hash(EdSceneGpu *s, const EdScene *scene, const EdSceneZone *z) {
    uint64_t h = kly_hash_u64(z->key ^ ((uint64_t)z->revision << 32));
    h = kly_hash_combine(h, s->asset_gen);
    h = kly_hash_combine(h, s->mat_gen);
    for (uint32_t i = 0; i < z->box_count; i++) { /* fields, not bytes: structs have padding */
        const EdSceneBox *b = &scene->boxes.data[z->first_box + i];
        h = kly_hash_bytes(&b->model, sizeof b->model, kly_hash_combine(h, b->color));
    }
    for (uint32_t i = 0; i < z->mesh_count; i++) {
        const EdSceneMesh *m = &scene->meshes.data[z->first_mesh + i];
        uint64_t guid = mesh_model(s, m);
        h = kly_hash_combine(h, guid);
        h = kly_hash_bytes(guid ? &m->transform : &m->proxy, sizeof(KlyMat4), h);
        h = kly_hash_combine(h, guid ? m->mesh : m->proxy_color);
        h = kly_hash_combine(h, m->material);
    }
    return h;
}

/* The selected meshes and boxes in active-zone space, cooked when they change. */
static void update_selection(EdSceneGpu *s, const EdScene *scene) {
    InstVec inst = { 0 };
    ProxyVec boxes = { 0 };
    uint64_t h = kly_hash_combine(0x5e1ec7ull, s->asset_gen);
    for (uint32_t i = 0; i < scene->meshes.len; i++) {
        const EdSceneMesh *m = &scene->meshes.data[i];
        if (!m->selected) continue;
        KlyMat4 to_active = kly_mat4_translate(scene->zones.data[m->zone].offset);
        uint64_t guid = mesh_model(s, m);
        if (guid) kly_vec_push(&inst, ((KlySceneInstance){ guid, m->mesh, kly_mat4_mul(to_active, m->transform), 1, m->material }));
        else kly_vec_push(&boxes, ((ProxyBox){ kly_mat4_mul(to_active, m->proxy), 0xffffffffu }));
    }
    for (uint32_t i = 0; i < scene->boxes.len; i++) {
        const EdSceneBox *b = &scene->boxes.data[i];
        if (b->selected)
            kly_vec_push(&boxes, ((ProxyBox){ kly_mat4_mul(kly_mat4_translate(scene->zones.data[b->zone].offset), b->model),
                                              0xffffffffu }));
    }
    kly_vec_foreach(KlySceneInstance, it, &inst) h = kly_hash_bytes(&it->transform, sizeof it->transform, kly_hash_combine(h, it->model ^ it->mesh ^ it->material));
    h = kly_hash_combine(h, s->mat_gen);
    kly_vec_foreach(ProxyBox, it, &boxes) h = kly_hash_bytes(&it->model, sizeof it->model, h);
    if (h != s->sel_hash) {
        selection_free(s);
        s->sel_meshes = cook_meshes(s, inst.data, inst.len);
        s->sel_boxes = cook_boxes(s, boxes.data, boxes.len);
        s->sel_hash = h;
    }
    kly_vec_free(&inst);
    kly_vec_free(&boxes);
}

/* Terrain takes part in the renderer's lighting like in the runtime
 * (KlyRenderView.hook: the depth pre-pass, the sun cascades and the lit
 * HDR image, so it gets the same shadows, TAA, bloom and tonemapping as
 * the meshes), with its layers' and foliage types' shader-graph materials
 * from the scene library (live edits included). */
typedef struct EdTerrainDraw {
    EdSceneGpu *s;
    const EdScene *scene;
    const KlyRenderView *view;
} EdTerrainDraw;

static void terrain_mat_free(EdSceneGpu *s, EdTerrainMat *m) {
    kly_renderer_material_buffer_destroy(s->renderer, m->table);
    kly_renderer_material_buffer_destroy(s->renderer, m->params);
    for (uint32_t i = 0; i < m->refs.count; ++i) kly_renderer_texture_release(s->renderer, m->refs.keys[i]);
    kly_free(m->refs.keys);
    memset(m, 0, sizeof *m);
}

static void terrain_mats_release(EdSceneGpu *s, const KlyTerrain *t) {
    for (uint32_t i = 0; i < s->terrain_mats.len;) {
        if (!t || s->terrain_mats.data[i].terrain == t) {
            terrain_mat_free(s, &s->terrain_mats.data[i]);
            kly_vec_swap_remove(&s->terrain_mats, i);
        } else {
            i++;
        }
    }
}

static EdTerrainMat *terrain_mat(EdSceneGpu *s, KlyRenderGraph *g, const KlyTerrain *t, uint32_t slot, uint64_t kmat, KlyVec4 color) {
    if (!s->lib) return NULL;
    uint64_t gen = kly_scene_assets_material_generation(s->lib);
    EdTerrainMat *m = NULL;
    kly_vec_foreach(EdTerrainMat, it, &s->terrain_mats) if (it->terrain == t && it->slot == slot) m = it;
    if (!kmat) {
        if (m) terrain_mat_free(s, m), m->terrain = t, m->slot = slot;
        return NULL;
    }
    if (!m) {
        m = kly_vec_push_zero(&s->terrain_mats);
        m->terrain = t;
        m->slot = slot;
    }
    if (m->kmat != kmat || m->gen != gen || !m->table.id) {
        terrain_mat_free(s, m);
        m->terrain = t;
        m->slot = slot;
        m->kmat = kmat;
        m->gen = gen;
        m->desc = (KlyMaterialDesc){ .base_color = color, .roughness = 0.9f, .base_color_texture = KLY_BINDLESS_NONE };
        if (kly_scene_material_upload(s->lib, s->renderer, kmat, &m->desc, &m->params, &m->refs))
            m->table = kly_renderer_material_table(s->renderer, &m->desc, 1);
    }
    /* drawn once its table is on the GPU (async uploads) */
    return m->table.id && m->desc.shader && kly_renderer_material_table_ready(s->renderer, m->table, g) ? m : NULL;
}

/* Whether the terrain's materials (those uploaded so far) animate their
 * vertex offsets: the hook draws motion vectors then. */
static bool terrain_animates(const EdSceneGpu *s, const KlyTerrain *t) {
    kly_vec_foreach(const EdTerrainMat, m, &s->terrain_mats) if (m->terrain == t && m->desc.shader &&
                                                                 (kly_renderer_material_shader_flags(s->renderer, m->desc.shader) &
                                                                  KLY_MATERIAL_SHADER_ANIMATED_OFFSET)) return true;
    return false;
}

static bool scene_has_water(const EdScene *scene) { return scene->water.ocean || scene->water.body_count; }

static void terrain_hook(void *user, KlyRenderGraph *g, const KlyRenderHookContext *c) {
    const EdTerrainDraw *t = user;
    EdSceneGpu *s = t->s;
    KlyTerrain *terrain = t->scene->terrain;
    if (!terrain || !s->terrain) {
        /* water only: after the opaque pass */
        if (c->stage == KLY_RENDER_HOOK_OPAQUE && s->water && scene_has_water(t->scene))
            kly_water_render_add(g, s->water, &t->scene->water, c, "water");
        return;
    }
    KlyTerrainView tv = { .view = t->view->view, .proj = c->proj, .camera = t->scene->cam_world,
                          .sun_direction = t->view->sun_direction, .sun_color = t->view->sun_color,
                          .ambient = t->view->ambient, .view_constants = c->view_constants,
                          .textures = kly_renderer_residency_table(t->s->renderer),
                          .wind = t->scene->has_wind ? &t->scene->wind : NULL };
    const KlyTerrainSettings *ts = kly_terrain_settings(terrain);
    KlyTerrainLayerMaterial lm[KLY_TERRAIN_MAX_LAYERS];
    KlyFoliageMaterial fm[KLY_TERRAIN_MAX_FOLIAGE];
    uint32_t nl = 0, nf = 0;
    for (uint32_t l = 0; l < ts->layer_count && l < KLY_TERRAIN_MAX_LAYERS; ++l) {
        EdTerrainMat *m = terrain_mat(s, g, terrain, l, ts->layers[l].material, ts->layers[l].color);
        if (m) lm[nl++] = (KlyTerrainLayerMaterial){ .layer = l, .pipeline = kly_renderer_terrain_layer_pipeline(s->renderer, m->desc.shader),
                                                     .offset_pipeline = kly_renderer_terrain_offset_pipeline(s->renderer, m->desc.shader),
                                                     .animated_offset = (kly_renderer_material_shader_flags(s->renderer, m->desc.shader) &
                                                                         KLY_MATERIAL_SHADER_ANIMATED_OFFSET) != 0,
                                                     .materials = kly_rhi_buffer_bindless(s->rhi, m->table),
                                                     .sampler = kly_renderer_draw_sampler(s->renderer),
                                                     .textures = kly_renderer_residency_table(s->renderer) };
    }
    for (uint32_t f = 0; f < ts->foliage_count && f < KLY_TERRAIN_MAX_FOLIAGE; ++f) {
        EdTerrainMat *m = terrain_mat(s, g, terrain, KLY_TERRAIN_MAX_LAYERS + f, ts->foliage[f].material, ts->foliage[f].color);
        if (m) fm[nf++] = (KlyFoliageMaterial){ .type = f, .pipeline = kly_renderer_foliage_pipeline(s->renderer, m->desc.shader),
                                                .materials = kly_rhi_buffer_bindless(s->rhi, m->table),
                                                .sampler = kly_renderer_draw_sampler(s->renderer),
                                                .textures = kly_renderer_residency_table(s->renderer),
                                                .depth_pipeline = kly_renderer_foliage_depth_pipeline(s->renderer, m->desc.shader, false),
                                                .shadow_pipeline = kly_renderer_foliage_depth_pipeline(s->renderer, m->desc.shader, true),
                                                .velocity_pipeline = kly_renderer_foliage_velocity_pipeline(s->renderer, m->desc.shader) };
    }
    tv.layer_materials = lm;
    tv.layer_material_count = nl;
    tv.foliage_materials = fm;
    tv.foliage_material_count = nf;
    switch (c->stage) {
    case KLY_RENDER_HOOK_DEPTH: kly_terrain_render_add_depth(g, s->terrain, terrain, &tv, c->depth, "terrain depth"); break;
    case KLY_RENDER_HOOK_VELOCITY:
        tv.prev_view_constants = c->prev_view_constants;
        kly_terrain_render_add_velocity(g, s->terrain, terrain, &tv, c->color, c->depth, "terrain velocity");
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
        kly_terrain_render_add_shadows(g, s->terrain, terrain, &tv, &sv, "terrain shadows");
        break;
    }
    case KLY_RENDER_HOOK_OPAQUE: {
        KlyTerrainLighting l = { c->view_constants, c->lights, c->cluster_counts, c->cluster_indices, c->shadow_tiles,
                                 c->sun_shadows, c->local_shadows, c->ao };
        tv.lighting = c->view_constants.id ? &l : NULL;
        kly_terrain_render_add(g, s->terrain, terrain, &tv, c->color, c->depth, "terrain");
        if (s->water && scene_has_water(t->scene)) kly_water_render_add(g, s->water, &t->scene->water, c, "water");
        break;
    }
    }
}

/* ---- tiers ---- */

typedef struct TierPush {
    float inv[16];
    uint32_t color, depth, zones, zone_count;
    float full_tint[4];
    float lod_desaturate, lod_dim;
    float texel[2];
} TierPush;

typedef struct TierZone {
    float min[3];
    uint32_t tier;
    float max[3];
    float pad;
} TierZone;

#define ED_TIER_MAX_ZONES 128

typedef struct TierPass {
    KlyPipeline pipe;
    KlyRgTexture color, depth;
    KlyRgBuffer zones;
    TierPush push;
    uint32_t count;
    TierZone z[ED_TIER_MAX_ZONES];
} TierPass;

const uint32_t *kly_editor_embedded_shader(const char *name, size_t *out_size);

static KlyPipeline tier_pipe(EdSceneGpu *s, KlyFormat fmt) {
    for (uint32_t i = 0; i < s->tier_pipe_count; i++)
        if (s->tier_pipes[i].format == fmt) return s->tier_pipes[i].pipe;
    if (s->tier_pipe_count == KLY_ARRAY_COUNT(s->tier_pipes)) return (KlyPipeline){ 0 };
    KlyGraphicsPipelineDesc d = { .topology = KLY_TOPOLOGY_TRIANGLE_LIST, .cull = KLY_CULL_NONE, .color_count = 1,
                                  .color_formats = { fmt }, .blend = { KLY_BLEND_OPAQUE }, .name = "editor.tiers" };
    d.vs.code = kly_editor_embedded_shader("tiers.vs_tiers", &d.vs.size);
    d.fs.code = kly_editor_embedded_shader("tiers.fs_tiers", &d.fs.size);
    KlyPipeline p = d.vs.code && d.fs.code ? kly_rhi_graphics_pipeline_create(s->rhi, &d) : (KlyPipeline){ 0 };
    if (p.id) s->tier_pipes[s->tier_pipe_count++] = (TierPipe){ fmt, p };
    return p;
}

static void exec_tier_upload(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const TierPass *t = data;
    kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, t->zones), 0, t->z, sizeof(TierZone) * t->count);
}

static void exec_tiers(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const TierPass *t = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    TierPush pc = t->push;
    pc.color = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, t->color));
    pc.depth = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, t->depth));
    pc.zones = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, t->zones));
    kly_cmd_bind_pipeline(cmd, t->pipe);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
}

/* Full neighbours tinted, LOD zones desaturated; returns the new image (or
 * `color` when there is nothing to do). */
static KlyRgTexture add_tiers(EdSceneGpu *s, KlyRenderGraph *g, const EdScene *scene, KlyMat4 view, KlyRgTexture color,
                              KlyRgTexture depth) {
    const KlyRgTextureDesc *cd = kly_rg_texture_desc(g, color);
    const KlyRgTextureDesc *dd = kly_rg_texture_desc(g, depth);
    if (!cd || !dd || cd->width != dd->width || cd->height != dd->height) return color;
    KlyRgTextureDesc out_desc = *cd;
    out_desc.mip_levels = 1;
    TierPass *t = KLY_NEW(TierPass);
    for (uint32_t i = 0; i < scene->zones.len && t->count < ED_TIER_MAX_ZONES; i++) {
        const EdSceneZone *z = &scene->zones.data[i];
        if (z->world || (z->tier != KLY_EDITOR_TIER_FULL && z->tier != KLY_EDITOR_TIER_LOD)) continue;
        KlyVec3 o = kly_v3_sub(z->offset, scene->cam_pos);
        /* a hair inside the core, so the shared face belongs to the active zone */
        KlyVec3 mn = kly_v3_add(kly_v3_add(z->core.min, o), kly_v3(0.01f, -0.05f, 0.01f));
        KlyVec3 mx = kly_v3_add(kly_v3_add(z->core.max, o), kly_v3(-0.01f, 0.05f, -0.01f));
        t->z[t->count++] = (TierZone){ { mn.x, mn.y, mn.z }, z->tier == KLY_EDITOR_TIER_FULL ? 2u : 1u, { mx.x, mx.y, mx.z }, 0 };
    }
    KlyPipeline pipe = t->count ? tier_pipe(s, cd->format) : (KlyPipeline){ 0 };
    if (!pipe.id) {
        kly_free(t);
        return color;
    }
    KlyMat4 inv = kly_mat4_inverse(kly_mat4_mul(scene->proj, view));
    memcpy(t->push.inv, inv.m, sizeof t->push.inv);
    t->push.zone_count = t->count;
    uint32_t tint = scene->tint_full;
    t->push.full_tint[0] = (float)(tint >> 24) / 255.0f;
    t->push.full_tint[1] = (float)((tint >> 16) & 0xff) / 255.0f;
    t->push.full_tint[2] = (float)((tint >> 8) & 0xff) / 255.0f;
    t->push.full_tint[3] = 0.22f;
    t->push.lod_desaturate = 0.85f;
    t->push.lod_dim = 0.8f;
    t->push.texel[0] = 1.0f / (float)cd->width;
    t->push.texel[1] = 1.0f / (float)cd->height;
    t->pipe = pipe;
    t->color = color;
    t->depth = depth;
    kly_rg_push_scope(g, "tiers");
    t->zones = kly_rg_buffer(g, "zones", &(KlyRgBufferDesc){ sizeof(TierZone) * ED_TIER_MAX_ZONES });
    KlyRgPass up = kly_rg_add_pass(g, "upload", KLY_QUEUE_GRAPHICS, exec_tier_upload, t, sizeof *t);
    kly_rg_use_buffer(g, up, t->zones, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlyRgTexture out = kly_rg_texture(g, "color", &out_desc);
    KlyRgPass p = kly_rg_add_pass(g, "tint", KLY_QUEUE_GRAPHICS, exec_tiers, t, sizeof *t);
    kly_rg_use_buffer(g, p, t->zones, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, p, color, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, p, depth, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, out, KLY_LOAD_DONT_CARE, NULL);
    kly_rg_pop_scope(g);
    s->stats.tinted_zones = t->count;
    kly_free(t);
    return out;
}

/* Material factors of the model a skinned mesh came from (as the runtime). */
static uint32_t skin_materials(EdSceneGpu *s, uint64_t model, KlyMaterialDesc *out, uint32_t cap) {
    uint32_t n = 0;
    KlyMappedFile f;
    if (s->db && model && kly_assets_map(s->db, model, &f)) {
        KlyModelView v;
        if (kly_cooked_model_view(f.data, f.size, &v))
            for (; n < v.material_count && n < cap; ++n) {
                const KlyCookedMaterial *m = &v.materials[n];
                out[n] = (KlyMaterialDesc){ .base_color = kly_v4(m->base_color[0], m->base_color[1], m->base_color[2], m->base_color[3]),
                                            .roughness = m->roughness, .metallic = m->metallic,
                                            .base_color_texture = KLY_BINDLESS_NONE,
                                            .flags = (m->flags & KLY_MATERIAL_DOUBLE_SIDED) ? KLY_RENDER_MATERIAL_DOUBLE_SIDED : 0,
                                            .emissive = kly_v3(m->emissive[0], m->emissive[1], m->emissive[2]) };
            }
        kly_cooked_unmap(&f);
    }
    if (!n) out[n++] = (KlyMaterialDesc){ .base_color = kly_v4(0.7f, 0.7f, 0.7f, 1), .roughness = 0.8f,
                                          .base_color_texture = KLY_BINDLESS_NONE };
    return n;
}

typedef KlyVec(KlyViewZone) ViewZoneVec;

/* Skins the scene's animated meshes (one submission, before the view runs)
 * and adds their zones; selected ones also go to `sel` for the outline.
 * `list`: the instances (the main scene's, or a panel's own). */
#define ED_LOD_FADE_FRAMES 16

/* A skinned instance's level of detail (as the runtime's: by the share of
 * the view's height its size covers, a 15% margin back, a cross-fade over
 * ED_LOD_FADE_FRAMES after a change), so the viewport draws characters'
 * hair as a game would at that distance. */
static void skin_lod(const EdScene *scene, const EdSceneSkin *sk, SkinInst *k, KlyVec3 off) {
    KlyRenderZone *z = kly_skin_instance_zone(k->inst);
    uint8_t lv = 0;
    KlyAabb bb = kly_skin_instance_bounds(k->inst);
    if (sk->lod_size > 0 && bb.min.x <= bb.max.x && fabsf(scene->proj.m[5]) > 0) {
        float d = kly_v3_len(kly_v3_add(off, kly_aabb_center(bb)));
        float cover = sk->lod_size * fabsf(scene->proj.m[5]) / (2.0f * fmaxf(d, 1e-3f));
        for (int l = 0; l < 2; ++l)
            if (sk->lod_screen[l] > 0 && cover < sk->lod_screen[l] * (k->lod_level > l ? 1.15f : 1.0f)) lv = (uint8_t)(l + 1);
    }
    if (!k->lod_seen) k->lod_seen = true, k->lod_level = k->lod_from = lv, k->lod_fade = ED_LOD_FADE_FRAMES;
    if (lv != k->lod_level) k->lod_from = k->lod_level, k->lod_level = lv, k->lod_fade = 0;
    uint64_t now = sk->lod_hide[lv], was = sk->lod_hide[k->lod_from];
    if (k->lod_fade >= ED_LOD_FADE_FRAMES || now == was) {
        k->lod_fade = ED_LOD_FADE_FRAMES;
        kly_renderer_zone_set_materials_hidden(z, now);
        kly_renderer_zone_set_materials_fade(z, 0, 0, 0);
        return;
    }
    k->lod_fade++;
    kly_renderer_zone_set_materials_hidden(z, now & was);
    kly_renderer_zone_set_materials_fade(z, now & ~was, was & ~now, (float)k->lod_fade / (float)(ED_LOD_FADE_FRAMES + 1));
}

static uint32_t add_skins_in(EdSceneGpu *s, SkinInstVec *list, const EdScene *scene, ViewZoneVec *vz, ViewZoneVec *sel) {
    uint32_t drawn = 0;
    kly_vec_foreach(SkinInst, k, list) k->used = false;
    if (scene->skins.len && !s->skin && !s->skin_failed) {
        s->skin = kly_skin_gpu_create(s->renderer);
        s->skin_failed = s->skin == NULL;
    }
    if (s->skin) {
        kly_vec_foreach(EdSceneSkin, sk, &scene->skins) {
            SkinInst *k = NULL;
            kly_vec_foreach(SkinInst, it, list) if (it->key == sk->key) k = it;
            if (k && k->mesh_gen != sk->mesh_gen) skin_inst_free(s, k);
            if (!k) {
                kly_vec_push(list, ((SkinInst){ .key = sk->key }));
                k = &kly_vec_last(list);
            }
            if (!k->inst) {
                KlyMaterialDesc mats[32];
                uint32_t mc = sk->mat_count ? (sk->mat_count < 32 ? sk->mat_count : 32) : skin_materials(s, sk->model, mats, 16);
                if (sk->mat_count) memcpy(mats, sk->mats, sizeof(KlyMaterialDesc) * mc);
                /* the materials' textures (characters' baked ones) */
                uint32_t bind[KLY_CHAR_MAX_TEXTURES], nbind = sk->texture_count < KLY_CHAR_MAX_TEXTURES ? sk->texture_count : KLY_CHAR_MAX_TEXTURES;
                for (uint32_t t = 0; t < KLY_CHAR_MAX_TEXTURES; ++t) bind[t] = KLY_BINDLESS_NONE;
                for (uint32_t t = 0; t < nbind; ++t) {
                    const EdSceneSkinTexture *tx = &sk->textures[t];
                    KlyTextureMip mips[16];
                    uint64_t off = 0;
                    uint32_t w = tx->width, h = tx->height, nm = tx->mip_count < 16 ? tx->mip_count : 16;
                    for (uint32_t m = 0; m < nm; ++m) {
                        uint64_t size = (uint64_t)w * h * 4;
                        mips[m] = (KlyTextureMip){ tx->pixels + off, size };
                        off += size;
                        w = w > 1 ? w / 2 : 1;
                        h = h > 1 ? h / 2 : 1;
                    }
                    KlyRenderTextureDesc d = { .format = tx->linear ? KLY_FORMAT_RGBA8_UNORM : KLY_FORMAT_RGBA8_SRGB, .width = tx->width, .height = tx->height,
                                               .mip_count = nm, .mips = mips, .name = "editor.character" };
                    bind[t] = kly_renderer_texture_acquire(s->renderer, tx->key, &d);
                    if (bind[t] != KLY_BINDLESS_NONE) k->tex_keys[k->tex_count++] = tx->key;
                }
                for (uint32_t m = 0; sk->mat_texture && m < mc; ++m) {
                    KlyCharMaterial cm = { .desc = mats[m], .texture = sk->mat_texture[m][0], .normal_texture = sk->mat_texture[m][1],
                                           .orm_texture = sk->mat_texture[m][2] };
                    mats[m] = kly_char_material_desc(&cm, bind, nbind);
                }
                /* a mesh with centres of rotation (characters) skins with them, as in the runtime */
                k->inst = kly_skin_instance_create(s->skin, sk->mesh, mats, mc,
                                                   kly_anim_mesh_centers(sk->mesh) ? KLY_SKINNING_CENTER_OF_ROTATION
                                                   : sk->dual_quaternion          ? KLY_SKINNING_DUAL_QUATERNION
                                                                                  : KLY_SKINNING_LINEAR);
                k->mesh_gen = sk->mesh_gen;
            }
            k->used = true;
            if (!k->inst) continue;
            kly_skin_instance_update(k->inst, &scene->skin_matrices.data[sk->first_matrix],
                                     sk->morph_count ? &scene->skin_weights.data[sk->first_weight] : NULL);
            KlyVec3 off = kly_v3_sub(scene->zones.data[sk->zone].offset, scene->cam_pos);
            skin_lod(scene, sk, k, off);
            KlyViewZone z = { kly_skin_instance_zone(k->inst), off };
            kly_vec_push(vz, z);
            if (sk->selected && sel) kly_vec_push(sel, z);
            drawn++;
        }
        if (s->wait_next) kly_renderer_wait_resident(s->renderer); /* a capture: new instances skin and draw now */
        kly_skin_gpu_execute(s->skin);
    }
    for (uint32_t i = 0; i < list->len;) {
        if (!list->data[i].used) {
            skin_inst_free(s, &list->data[i]);
            kly_vec_swap_remove(list, i);
        } else {
            i++;
        }
    }
    return drawn;
}

static void add_skins(EdSceneGpu *s, const EdScene *scene, ViewZoneVec *vz, ViewZoneVec *sel) {
    s->stats.skinned = add_skins_in(s, &s->skins, scene, vz, sel);
}

static int light_near_cmp(const void *a, const void *b) {
    const float *x = a, *y = b; /* distance, then the light's index (GUID order) */
    if (x[0] != y[0]) return x[0] < y[0] ? -1 : 1;
    return x[1] < y[1] ? -1 : x[1] > y[1];
}

static int light_index_cmp(const void *a, const void *b) {
    const float *x = a, *y = b;
    return x[1] < y[1] ? -1 : x[1] > y[1];
}

/* The grading LUT of an image asset (a 2D strip of RGBA8 display values,
 * like the runtime's), loaded once per cook; NONE when it can't be. */
static uint32_t grade_lut(EdSceneGpu *s, uint64_t guid, uint32_t *size) {
    *size = 0;
    KlyAssetInfo info;
    if (!guid || !s->db || !kly_assets_info(s->db, guid, &info) || !info.cook_key) return KLY_BINDLESS_NONE;
    EdLut *at = NULL;
    kly_vec_foreach(EdLut, l, &s->luts) if (l->guid == guid && !l->dead) at = l;
    if (at && at->cook_key != info.cook_key) {
        at->dead = true; /* views in flight may still sample it */
        at = NULL;
    }
    if (!at) {
        uint32_t lut = KLY_BINDLESS_NONE, n = 0;
        KlyMappedFile mf;
        KlyImageView iv;
        if (kly_assets_map(s->db, guid, &mf)) {
            if (kly_cooked_image_view(mf.data, mf.size, &iv) && iv.info->mip_count &&
                (iv.info->format == KLY_PIXEL_RGBA8_UNORM || iv.info->format == KLY_PIXEL_RGBA8_SRGB)) {
                n = iv.info->height;
                if (n >= 2 && iv.info->width == n * n && iv.mips[0].size >= (uint64_t)n * n * n * 4)
                    lut = kly_renderer_lut_create(s->renderer, iv.pixels + iv.mips[0].offset, n);
            }
            kly_cooked_unmap(&mf);
        }
        if (lut == KLY_BINDLESS_NONE) n = 0;
        kly_vec_push(&s->luts, ((EdLut){ guid, info.cook_key, lut, n, false }));
        at = &s->luts.data[s->luts.len - 1];
    }
    *size = at->size;
    return at->lut;
}

/* The world's environment (sky model and grade), remade when it changed:
 * the scene's (its world's node with its KlyEnvironment over it), else the
 * node's copy. */
/* A moon's albedo texture, loaded once (NONE without). */
static uint32_t moon_texture(EdSceneGpu *s, uint64_t guid) {
    if (!guid || !s->lib) return KLY_BINDLESS_NONE;
    kly_vec_foreach(struct EdMoonTex, t, &s->moon_textures) if (t->guid == guid) return t->index;
    uint64_t key = 0;
    uint32_t idx = kly_scene_assets_texture(s->lib, s->renderer, guid, false, &key);
    if (key) kly_renderer_texture_set_need_floor(s->renderer, key, 1024.0f);
    kly_vec_push(&s->moon_textures, ((struct EdMoonTex){ guid, key, idx }));
    return idx;
}

/* The celestial sky at the scene's preview time, seen from its camera
 * (runtime_render.c celestial_view). */
static void scene_celestial(EdSceneGpu *s, const EdScene *scene) {
    const KlyCelestialDesc *cd = &s->env.celestial;
    KlyCelestialState *st = kly_alloc(sizeof *st);
    kly_celestial_eval(cd, scene->sky_time, scene->cam_world, st);
    s->sun_count = kly_sky_celestial(&s->env.sky, cd, st, &s->sky, &s->cel, &s->sun_direction, &s->sun_color, s->suns);
    for (uint32_t i = 0; i < s->cel.body_count; i++) {
        KlySkyBody *b = &s->cel.bodies[i];
        if (b->kind != KLY_SKY_BODY_MOON) continue;
        for (uint32_t k = st->sun_count; k < st->body_count; k++) {
            const KlyCelestialBody *cb = &st->bodies[k];
            if (cb->index >= cd->moon_count || kly_v3_dot(cb->direction, b->direction) < 0.999999f || cb->seed != b->seed) continue;
            b->texture = moon_texture(s, cd->moons[cb->index].texture);
            b->shape = kly_sky_moon_shape(s->renderer, s->db, &cd->moons[cb->index]);
            break;
        }
    }
    kly_free(st);
}

static void scene_environment(EdSceneGpu *s, const EdScene *scene) {
    KlyEnvironmentDesc d = scene->env_set ? scene->env : scene->environment;
    s->celestial = d.celestial.enabled;
    if (s->celestial) {
        s->env = d;
        scene_celestial(s, scene);
        s->have_env = false; /* the plain model is made again when the system goes */
    } else if (s->have_env && memcmp(&d.sky, &s->env.sky, sizeof d.sky) == 0) {
        s->env = d;
    } else {
        s->env = d;
        kly_sky_model(&d.sky, &s->sky);
        s->have_env = true;
    }
    if (!s->celestial) {
        s->sun_direction = s->sky.sun_direction;
        s->sun_color = s->sky.sun_radiance;
        s->sun_count = 0;
    }
    s->grade = d.grade;
    s->grade.lut = grade_lut(s, d.grade_lut, &s->grade.lut_size);
    s->stats.lut = s->grade.lut != KLY_BINDLESS_NONE && d.grading;
}

/* The scene's lights a camera at `cam` sees (camera-relative), picked like
 * the runtime's: those whose range reaches within 250 m, the nearest
 * KLY_RUNTIME_MAX_LIGHTS (64), in GUID order. */
static void scene_lights(EdSceneGpu *s, const EdScene *scene, KlyVec3 cam) {
    kly_vec_clear(&s->view_lights);
    float (*pick)[2] = scene->lights.len ? kly_alloc(sizeof(float[2]) * scene->lights.len) : NULL;
    uint32_t n = 0;
    for (uint32_t i = 0; i < scene->lights.len; i++) {
        const KlyRenderLight *l = &scene->lights.data[i].light;
        float d = kly_v3_dist(l->position, cam);
        if (d - l->range > 250.0f) continue;
        pick[n][0] = d;
        pick[n][1] = (float)i;
        n++;
    }
    if (n > 64) {
        qsort(pick, n, sizeof pick[0], light_near_cmp);
        n = 64;
        qsort(pick, n, sizeof pick[0], light_index_cmp);
    }
    for (uint32_t k = 0; k < n; k++) {
        KlyRenderLight l = scene->lights.data[(uint32_t)pick[k][1]].light;
        l.position = kly_v3_sub(l.position, cam);
        kly_vec_push(&s->view_lights, l);
    }
    kly_free(pick);
    s->stats.lights = n;
}

uint32_t ed_scene_gpu_add(EdSceneGpu *s, KlyRenderGraph *g, const EdScene *scene) {
    if (!s || !s->renderer || !scene->width || !scene->height) return 0;
    s->stats.tinted_zones = 0;
    s->stats.meshes = s->stats.proxies = 0;
    kly_vec_foreach(CachedZone, c, &s->zones) c->used = false;
    ViewZoneVec vz = { 0 };
    InstVec inst = { 0 };
    ProxyVec boxes = { 0 };
    for (uint32_t i = 0; i < scene->zones.len; i++) {
        const EdSceneZone *z = &scene->zones.data[i];
        uint64_t h = zone_hash(s, scene, z);
        CachedZone *c = NULL;
        kly_vec_foreach(CachedZone, it, &s->zones) if (it->key == z->key) c = it;
        if (!c) {
            kly_vec_push(&s->zones, ((CachedZone){ .key = z->key }));
            c = &kly_vec_last(&s->zones);
        }
        kly_vec_clear(&inst);
        kly_vec_clear(&boxes);
        zone_lists(s, scene, z, &inst, &boxes);
        if (c->hash != h) {
            /* the drawn cook stays until its replacement is resident */
            bool shown = (!c->meshes || kly_renderer_zone_resident(c->meshes)) && (!c->boxes || kly_renderer_zone_resident(c->boxes));
            KlyRenderZone *keep[2] = { shown ? c->meshes : c->old_meshes, shown ? c->boxes : c->old_boxes };
            KlyRenderZone *drop[2] = { shown ? c->old_meshes : c->meshes, shown ? c->old_boxes : c->boxes };
            for (int k = 0; k < 2; k++)
                if (drop[k]) retire(s, drop[k], 0);
            c->old_meshes = keep[0];
            c->old_boxes = keep[1];
            c->meshes = cook_meshes(s, inst.data, inst.len);
            c->boxes = cook_boxes(s, boxes.data, boxes.len);
            c->hash = h;
        }
        c->used = true;
        s->stats.meshes += c->meshes ? inst.len : 0;
        s->stats.proxies += boxes.len;
    }
    if (s->wait_next) kly_renderer_wait_resident(s->renderer); /* a capture: this frame's cooks draw in it */
    kly_vec_clear(&s->drawn);
    for (uint32_t i = 0; i < scene->zones.len; i++) {
        const EdSceneZone *z = &scene->zones.data[i];
        CachedZone *c = NULL;
        kly_vec_foreach(CachedZone, it, &s->zones) if (it->key == z->key) c = it;
        if (!c) continue;
        bool ready = (!c->meshes || kly_renderer_zone_resident(c->meshes)) && (!c->boxes || kly_renderer_zone_resident(c->boxes));
        if (ready && (c->old_meshes || c->old_boxes)) {
            if (c->old_meshes) retire(s, c->old_meshes, 0);
            if (c->old_boxes) retire(s, c->old_boxes, 0);
            c->old_meshes = c->old_boxes = NULL;
        }
        KlyRenderZone *dm = ready ? c->meshes : c->old_meshes, *db = ready ? c->boxes : c->old_boxes;
        KlyVec3 offset = kly_v3_sub(z->offset, scene->cam_pos);
        if (!z->world) { /* another world's zone shows through its portals only */
            if (dm) kly_vec_push(&vz, ((KlyViewZone){ dm, offset }));
            if (db) kly_vec_push(&vz, ((KlyViewZone){ db, offset }));
        }
        if (dm) kly_vec_push(&s->drawn, ((DrawnZone){ dm, z->offset, z->world, z->base }));
        if (db) kly_vec_push(&s->drawn, ((DrawnZone){ db, z->offset, z->world, z->base }));
    }
    kly_vec_free(&inst);
    kly_vec_free(&boxes);
    ViewZoneVec sel_skins = { 0 };
    add_skins(s, scene, &vz, &sel_skins);
    /* Drop zones no longer resident. */
    for (uint32_t i = 0; i < s->zones.len;) {
        if (!s->zones.data[i].used) {
            zone_free(s, &s->zones.data[i]);
            kly_vec_swap_remove(&s->zones, i);
        } else {
            i++;
        }
    }
    KlyMat4 view = scene->view;
    /* camera-relative: drop the translation */
    view.m[12] = view.m[13] = view.m[14] = 0.0f;
    /* TAA reprojection follows the camera; a jump (zone switch) resets it */
    KlyVec3 motion = kly_v3_sub(scene->cam_pos, s->prev_cam);
    if (!s->have_prev || kly_v3_len(motion) > 25.0f) {
        kly_view_history_reset(s->history);
        motion = kly_v3(0, 0, 0);
    }
    s->prev_cam = scene->cam_pos;
    s->have_prev = true;
    /* Lit like the runtime (runtime_render.c) by the world's environment;
     * the theme colour is the background unless the sky is previewed. */
    scene_environment(s, scene);
    scene_lights(s, scene, scene->cam_pos);
    KlyRenderView rv = {
        .view = view, .proj = scene->proj, .width = scene->width, .height = scene->height,
        .clear_color = rgba_v4(scene->clear), .sun_direction = s->sun_direction, .sun_color = s->sun_color,
        .ambient = kly_sky_ambient(&s->sky, kly_v3(0, 1, 0)), .ground_ambient = kly_sky_ambient(&s->sky, kly_v3(0, -1, 0)),
        .suns = s->suns, .sun_count = s->sun_count, .celestial = s->celestial ? &s->cel : NULL,
        .zones = vz.data, .zone_count = vz.len, .cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE | KLY_CULL_HIZ,
        .path = KLY_RENDER_PATH_FULL, .flags = scene->sky ? 0u : (uint32_t)KLY_VIEW_NO_SKY, .history = s->history,
        .camera_motion = motion, .sky = &s->sky, .grade = s->env.grading ? &s->grade : NULL, .exposure = s->env.exposure,
        .fog = s->env.fog, .lights = s->view_lights.data, .light_count = s->view_lights.len,
    };
    /* light probes, camera-relative, like the game's (runtime_render.c) */
    kly_vec_clear(&s->view_probes);
    for (uint32_t i = 0; i < scene->probes.len; i++) {
        KlyProbeDesc d = scene->probes.data[i].desc;
        d.center = kly_v3_sub(d.center, scene->cam_pos);
        uint32_t kind_count = 0;
        kly_vec_foreach(KlyProbeDesc, q, &s->view_probes) kind_count += q->kind == d.kind;
        if (kind_count < (d.kind == KLY_PROBE_GRID ? KLY_PROBE_MAX_GRIDS : KLY_PROBE_MAX_REFLECTIONS)) kly_vec_push(&s->view_probes, d);
    }
    if (s->probes) rv.probes = kly_probe_system_prepare(s->probes, g, s->view_probes.data, s->view_probes.len);
    EdTerrainDraw td = { s, scene, &rv };
    if (scene->terrain && s->terrain) {
        rv.hook = terrain_hook;
        rv.hook_user = &td;
        rv.hook_motion = terrain_animates(s, scene->terrain);
    } else if (s->water && scene_has_water(scene)) {
        rv.hook = terrain_hook;
        rv.hook_user = &td;
    }
    KlyViewOutputs vo = kly_render_add_view(g, s->renderer, &rv, "editor/scene");
    if (rv.probes && s->view_probes.len) {
        kly_probe_system_capture(s->probes, g, &rv, &vo.sun_shadows, kly_probe_lighting_hash(&rv),
                                 scene->bake_probes ? KLY_PROBE_BAKE : 8u);
    }
    s->stats.probes = s->probes ? kly_probe_system_stats(s->probes) : (KlyProbeStats){ 0 };
    s->stats.portal_views = 0;
    if (s->portals && scene->portals.len && scene->world) {
        s->portal_scene = scene;
        s->portal_main = &rv;
        KlyPortalCamera cam = { scene->world, scene->anchor, scene->cam_pos, scene->cam_rot, scene->proj, scene->near_m,
                                scene->width, scene->height };
        vo.color = kly_portal_render(g, s->portals, scene->portals.data, scene->portals.len, &cam, vo.color, vo.depth);
        s->portal_scene = NULL;
        s->portal_main = NULL;
        s->stats.portal_views = kly_portal_render_stats(s->portals).rendered;
    }
    kly_vec_free(&vz);
    if (scene->fx_preview) {
        /* Effects preview: the scene is the world left, the empty sky the
         * one arrived in, merged like the runtime's shifts. */
        KlyRenderView ev = rv;
        ev.zones = NULL;
        ev.zone_count = 0;
        ev.history = NULL;
        ev.hook = NULL;
        ev.flags = 0;
        ev.cull_flags &= ~(uint32_t)KLY_CULL_HIZ;
        KlyViewOutputs to = kly_render_add_view(g, s->renderer, &ev, "editor/fx preview");
        vo.color = kly_shift_render(g, s->renderer, &scene->fx_blend, vo, to, kly_v2(0.5f, 0.5f), false);
    }
    KlyRgTexture color = add_tiers(s, g, scene, view, vo.color, vo.depth);
    update_selection(s, scene);
    if (s->wait_next) kly_renderer_wait_resident(s->renderer);
    s->wait_next = false;
    KlyViewZone sel[2];
    uint32_t nsel = 0;
    KlyVec3 sel_offset = kly_v3_scale(scene->cam_pos, -1.0f);
    if (s->sel_meshes) sel[nsel++] = (KlyViewZone){ s->sel_meshes, sel_offset };
    if (s->sel_boxes) sel[nsel++] = (KlyViewZone){ s->sel_boxes, sel_offset };
    if (nsel) {
        KlyRenderView ov = rv;
        ov.zones = sel;
        ov.zone_count = nsel;
        kly_render_add_outline(g, s->renderer, &ov, color, vo.depth, rgba_v4(scene->accent));
    }
    if (sel_skins.len) {
        KlyRenderView ov = rv;
        ov.zones = sel_skins.data;
        ov.zone_count = sel_skins.len;
        kly_render_add_outline(g, s->renderer, &ov, color, vo.depth, rgba_v4(scene->accent));
    }
    kly_vec_free(&sel_skins);
    return color.id;
}

/* ---- a panel's view ---- */

static KlyVec3 m4_dir(KlyMat4 m, KlyVec3 v) {
    return kly_v3(m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z, m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z,
                  m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z);
}

uint32_t ed_scene_gpu_add_panel(EdSceneGpu *s, KlyRenderGraph *g, const EdScene *panel, const EdScene *main) {
    if (!s || !s->renderer || !panel->width || !panel->height) return 0;
    if (!s->panel_history) s->panel_history = kly_view_history_create(s->renderer);
    ViewZoneVec vz = { 0 };
    KlyMat4 view = panel->view;
    KlyVec3 cam = panel->cam_pos;
    s->stats.panel_shared = false;
    s->stats.panel_skinned = 0;
    /* the viewport's instance of the shared skin, already skinned this
     * frame: seen from the panel's camera in that skin's zone */
    const EdSceneSkin *shared = NULL;
    const SkinInst *inst = NULL;
    if (main && panel->share_key) {
        kly_vec_foreach(EdSceneSkin, sk, &main->skins) if (sk->key == panel->share_key) shared = sk;
        kly_vec_foreach(SkinInst, k, &s->skins) if (shared && k->key == shared->key && k->used && k->inst && k->mesh_gen == shared->mesh_gen) inst = k;
    }
    if (inst) {
        KlyVec3 eye = kly_mat4_mul_point(shared->object, panel->share_eye);
        KlyVec3 at = kly_mat4_mul_point(shared->object, panel->share_target);
        KlyVec3 up = kly_v3_norm(m4_dir(shared->object, panel->share_up));
        view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(at, eye), up);
        cam = eye;
        kly_vec_push(&vz, ((KlyViewZone){ kly_skin_instance_zone(inst->inst), kly_v3_neg(eye) }));
        s->stats.panel_shared = true;
        /* the panel's own instances aren't needed meanwhile */
        kly_vec_foreach(SkinInst, k, &s->panel_skins) skin_inst_free(s, k);
        kly_vec_clear(&s->panel_skins);
    } else {
        /* camera-relative like the main view */
        view.m[12] = view.m[13] = view.m[14] = 0.0f;
        s->stats.panel_skinned = add_skins_in(s, &s->panel_skins, panel, &vz, NULL);
    }
    /* (a shared skin's camera moves with the entity: nothing to reproject) */
    KlyVec3 motion = inst ? kly_v3(0, 0, 0) : kly_v3_sub(cam, s->panel_prev_cam);
    if (!s->panel_had_prev || kly_v3_len(kly_v3_sub(cam, s->panel_prev_cam)) > 25.0f || (inst != NULL) != s->panel_was_shared) {
        kly_view_history_reset(s->panel_history);
        motion = kly_v3(0, 0, 0);
    }
    s->panel_was_shared = inst != NULL;
    s->panel_prev_cam = cam;
    s->panel_had_prev = true;
    KlyRenderView rv = {
        .view = view, .proj = panel->proj, .width = panel->width, .height = panel->height,
        .clear_color = rgba_v4(panel->clear), .sun_direction = kly_v3_norm(kly_v3(0.35f, 1.0f, 0.55f)),
        .sun_color = kly_v3(1.9f, 1.8f, 1.65f), .ambient = kly_v3(0.55f, 0.58f, 0.65f),
        .ground_ambient = kly_v3(0.3f, 0.26f, 0.22f),
        .zones = vz.data, .zone_count = vz.len, .cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE | KLY_CULL_HIZ,
        .path = KLY_RENDER_PATH_FULL, .flags = KLY_VIEW_NO_SKY, .history = s->panel_history, .camera_motion = motion,
    };
    KlyViewOutputs vo = kly_render_add_view(g, s->renderer, &rv, "editor/panel scene");
    kly_vec_free(&vz);
    return vo.color.id;
}

/* ---- thumbnails ---- */

/* Thumbnails show the stored bytes as they are, like every other image in
 * the UI (the UI target is UNORM, so sampling as sRGB would darken them). */
static KlyFormat display_format(uint32_t pf) {
    switch ((KlyPixelFormat)pf) {
    case KLY_PIXEL_RGBA8_UNORM:
    case KLY_PIXEL_RGBA8_SRGB: return KLY_FORMAT_RGBA8_UNORM;
    case KLY_PIXEL_RGBA16_FLOAT: return KLY_FORMAT_RGBA16_FLOAT;
    case KLY_PIXEL_RGBA32_FLOAT: return KLY_FORMAT_RGBA32_FLOAT;
    case KLY_PIXEL_BC1_UNORM:
    case KLY_PIXEL_BC1_SRGB: return KLY_FORMAT_BC1_RGBA_UNORM;
    case KLY_PIXEL_BC3_UNORM:
    case KLY_PIXEL_BC3_SRGB: return KLY_FORMAT_BC3_UNORM;
    case KLY_PIXEL_BC4_UNORM: return KLY_FORMAT_BC4_UNORM;
    case KLY_PIXEL_BC5_UNORM: return KLY_FORMAT_BC5_UNORM;
    case KLY_PIXEL_BC6H_UFLOAT: return KLY_FORMAT_BC6H_UFLOAT;
    case KLY_PIXEL_BC7_UNORM:
    case KLY_PIXEL_BC7_SRGB: return KLY_FORMAT_BC7_UNORM;
    default: return KLY_FORMAT_UNDEFINED;
    }
}

static bool image_thumbnail(EdSceneGpu *s, uint64_t guid, EdThumbSource *out) {
    KlyAssetInfo info;
    if (!kly_assets_info(s->db, guid, &info) || !info.cook_key) return false;
    uint64_t key = kly_hash_combine(kly_hash_combine(guid, info.cook_key), 0x7468756d62ull);
    uint32_t idx = kly_renderer_texture_find(s->renderer, key);
    if (idx != KLY_BINDLESS_NONE) {
        idx = kly_renderer_texture_acquire(s->renderer, key, NULL);
    } else {
        KlyMappedFile f;
        if (!kly_assets_map(s->db, guid, &f)) return false;
        KlyImageView iv;
        if (kly_cooked_image_view(f.data, f.size, &iv)) {
            KlyTextureMip mips[16];
            uint32_t n = KLY_MIN(iv.info->mip_count, 16u);
            for (uint32_t m = 0; m < n; m++) mips[m] = (KlyTextureMip){ iv.pixels + iv.mips[m].offset, iv.mips[m].size };
            KlyRenderTextureDesc d = { .format = display_format(iv.info->format), .width = iv.info->width,
                                       .height = iv.info->height, .mip_count = n, .mips = mips, .name = "editor.thumbnail" };
            if (d.format != KLY_FORMAT_UNDEFINED) idx = kly_renderer_texture_acquire(s->renderer, key, &d);
        }
        kly_cooked_unmap(&f);
    }
    if (idx == KLY_BINDLESS_NONE) return false;
    retire(s, NULL, key);
    out->bindless = idx;
    return true;
}

/* Every mesh of a model at its node's model-space transform, and their bounds. */
static bool model_instances(EdSceneGpu *s, uint64_t guid, InstVec *out, KlyAabb *out_bounds) {
    if (!s->lib || !s->db || !kly_scene_assets_has_model(s->lib, guid)) return false;
    KlyMappedFile f;
    if (!kly_assets_map(s->db, guid, &f)) return false;
    KlyModelView mv;
    InstVec inst = { 0 };
    KlyAabb bounds = kly_aabb_empty();
    if (kly_cooked_model_view(f.data, f.size, &mv)) {
        /* every node with a mesh, at its world transform (parents walked up) */
        for (uint32_t i = 0; i < mv.node_count; i++) {
            const KlyCookedNode *n = &mv.nodes[i];
            if (n->mesh < 0) continue;
            KlyMat4 m;
            memcpy(m.m, n->local, sizeof m.m);
            int32_t p = n->parent;
            for (int d = 0; p >= 0 && (uint32_t)p < mv.node_count && d < 32; d++) {
                KlyMat4 pm;
                memcpy(pm.m, mv.nodes[p].local, sizeof pm.m);
                m = kly_mat4_mul(pm, m);
                p = mv.nodes[p].parent;
            }
            kly_vec_push(&inst, ((KlySceneInstance){ guid, (uint32_t)n->mesh, m, 0 }));
        }
        if (!inst.len)
            for (uint32_t i = 0; i < mv.mesh_count; i++) kly_vec_push(&inst, ((KlySceneInstance){ guid, i, kly_mat4_identity(), 0 }));
    }
    kly_cooked_unmap(&f);
    kly_vec_foreach(KlySceneInstance, it, &inst) {
        KlyAabb mb;
        if (!kly_scene_assets_mesh_bounds(s->lib, guid, it->mesh, &mb)) continue;
        KlyAabb wb = kly_aabb_transform(mb, it->transform);
        kly_aabb_expand(&bounds, wb.min);
        kly_aabb_expand(&bounds, wb.max);
    }
    *out = inst;
    *out_bounds = bounds;
    return bounds.min.x <= bounds.max.x;
}

/* Not resident yet: its copies go now (a frame of the panels may add no
 * view that would submit them), drawn in a later frame. */
static int waiting(EdSceneGpu *s) {
    kly_renderer_submit_uploads(s->renderer);
    return ED_GPU_WAITING;
}

/* A thumbnail's zone while it uploads (kept until drawn). */
static PendingThumb *pending_thumb(EdSceneGpu *s, uint64_t guid, uint32_t kind) {
    kly_vec_foreach(PendingThumb, p, &s->pending_thumbs) if (p->guid == guid && p->kind == kind) return p;
    return NULL;
}

/* The pending zone is drawn now: retired after this frame. */
static void pending_thumb_done(EdSceneGpu *s, PendingThumb *p) {
    retire(s, p->zone, 0);
    kly_vec_remove_at(&s->pending_thumbs, (uint32_t)(p - s->pending_thumbs.data));
}

static int model_thumbnail(EdSceneGpu *s, KlyRenderGraph *g, uint64_t guid, uint32_t size, uint32_t clear,
                           EdThumbSource *out) {
    PendingThumb *pt = pending_thumb(s, guid, 1);
    if (!pt) {
        InstVec inst = { 0 };
        KlyAabb bounds = kly_aabb_empty();
        if (!model_instances(s, guid, &inst, &bounds)) {
            kly_vec_free(&inst);
            return ED_GPU_FAILED;
        }
        KlyRenderZone *nz = bounds.min.x <= bounds.max.x ? cook_meshes(s, inst.data, inst.len) : NULL;
        kly_vec_free(&inst);
        if (!nz) return ED_GPU_FAILED;
        kly_vec_push(&s->pending_thumbs, ((PendingThumb){ guid, 1, nz, bounds }));
        pt = &kly_vec_last(&s->pending_thumbs);
    }
    if (!kly_renderer_zone_resident(pt->zone)) return waiting(s);
    KlyRenderZone *z = pt->zone;
    KlyAabb bounds = pt->bounds;
    pending_thumb_done(s, pt);
    /* three-quarter view from the front right, framing the bounding sphere */
    KlyVec3 c = kly_aabb_center(bounds);
    float r = KLY_MAX(kly_v3_len(kly_v3_sub(bounds.max, bounds.min)) * 0.5f, 0.01f);
    const float fov = 35.0f * KLY_DEG2RAD;
    float dist = r / sinf(fov * 0.5f) * 1.05f;
    KlyVec3 dir = kly_v3_norm(kly_v3(0.7f, 0.55f, 1.0f));
    KlyVec3 eye = kly_v3_add(c, kly_v3_scale(dir, dist));
    KlyMat4 view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_scale(dir, -1.0f), kly_v3(0, 1, 0));
    KlyViewZone vz = { z, kly_v3_scale(eye, -1.0f), 0, false };
    KlyRenderView rv = {
        .view = view, .proj = kly_mat4_perspective(fov, 1.0f, KLY_MAX(dist - r * 1.5f, dist * 0.01f), dist + r * 1.5f),
        .width = size, .height = size, .clear_color = rgba_v4(clear),
        .sun_direction = kly_v3_norm(kly_v3(0.35f, 1.0f, 0.55f)), .sun_color = kly_v3(1.9f, 1.8f, 1.65f),
        .ambient = kly_v3(0.55f, 0.58f, 0.65f), .ground_ambient = kly_v3(0.3f, 0.26f, 0.22f),
        .zones = &vz, .zone_count = 1, .path = KLY_RENDER_PATH_FULL,
        .flags = KLY_VIEW_NO_SKY | KLY_VIEW_NO_BLOOM | KLY_VIEW_NO_SHADOWS,
    };
    KlyViewOutputs vo = kly_render_add_view(g, s->renderer, &rv, "editor/thumbnail");
    out->color = vo.color.id;
    return vo.color.id ? ED_GPU_DRAWN : ED_GPU_FAILED;
}

static KlyRenderZone *preview_zone(EdSceneGpu *s, uint32_t shape, const KlyMaterialDesc *mat);

/* A material (.kmat) on a sphere, drawn with its graph's shader and its
 * parameters (the scene library's data: live edits included). */
static int material_thumbnail(EdSceneGpu *s, KlyRenderGraph *g, uint64_t guid, uint32_t size, uint32_t clear, EdThumbSource *out) {
    if (!s->lib || !kly_scene_assets_has_material(s->lib, guid)) return ED_GPU_FAILED;
    PendingThumb *pt = pending_thumb(s, guid, 3);
    if (!pt) {
        KlyMaterialDesc d = { .base_color = { 0.8f, 0.8f, 0.8f, 1 }, .roughness = 0.8f, .base_color_texture = KLY_BINDLESS_NONE };
        KlyBuffer params;
        KlySceneTextureRefs refs = { 0 };
        if (!kly_scene_material_upload(s->lib, s->renderer, guid, &d, &params, &refs)) return ED_GPU_FAILED;
        KlyRenderZone *nz = preview_zone(s, 0, &d); /* its parameter block uploads with it */
        if (!nz) {
            kly_rhi_buffer_destroy(s->rhi, params);
            for (uint32_t i = 0; i < refs.count; i++) kly_renderer_texture_release(s->renderer, refs.keys[i]);
            kly_free(refs.keys);
            return ED_GPU_FAILED;
        }
        kly_renderer_zone_adopt_buffer(nz, params);
        kly_renderer_zone_adopt_textures(nz, refs.keys, refs.count);
        kly_free(refs.keys);
        kly_vec_push(&s->pending_thumbs, ((PendingThumb){ guid, 3, nz, { { -1, -1, -1 }, { 1, 1, 1 } } }));
        pt = &kly_vec_last(&s->pending_thumbs);
    }
    if (!kly_renderer_zone_resident(pt->zone)) return waiting(s);
    KlyRenderZone *z = pt->zone;
    pending_thumb_done(s, pt);
    KlyVec3 eye = kly_v3(1.9f, 1.2f, 2.6f);
    KlyMat4 view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_scale(eye, -1.0f), kly_v3(0, 1, 0));
    KlyViewZone vz = { z, kly_v3_scale(eye, -1.0f), 0, false };
    KlyRenderView rv = {
        .view = view, .proj = kly_mat4_perspective(40.0f * KLY_DEG2RAD, 1.0f, 0.1f, 20.0f), .width = size, .height = size,
        .clear_color = rgba_v4(clear), .sun_direction = kly_v3_norm(kly_v3(0.5f, 0.9f, 0.6f)), .sun_color = kly_v3(2.0f, 1.9f, 1.8f),
        .ambient = kly_v3(0.5f, 0.55f, 0.65f), .ground_ambient = kly_v3(0.25f, 0.22f, 0.2f), .zones = &vz, .zone_count = 1,
        .path = KLY_RENDER_PATH_FULL, .camera_position = { eye.x, eye.y, eye.z },
        .flags = KLY_VIEW_NO_SKY | KLY_VIEW_NO_BLOOM | KLY_VIEW_NO_SHADOWS,
    };
    KlyViewOutputs vo = kly_render_add_view(g, s->renderer, &rv, "editor/material thumbnail");
    out->color = vo.color.id;
    return vo.color.id ? ED_GPU_DRAWN : ED_GPU_FAILED;
}

int ed_scene_gpu_thumbnail(EdSceneGpu *s, KlyRenderGraph *g, uint64_t guid, uint32_t kind, uint32_t size, uint32_t clear,
                           EdThumbSource *out) {
    *out = (EdThumbSource){ .bindless = KLY_BINDLESS_NONE };
    if (!s || !s->renderer || !s->db) return ED_GPU_FAILED;
    if (kind == 3) return material_thumbnail(s, g, guid, size, clear, out);
    if (kind == 1) return model_thumbnail(s, g, guid, size, clear, out);
    return image_thumbnail(s, guid, out) ? ED_GPU_DRAWN : ED_GPU_FAILED;
}

/* HLOD level 0 of a zone's proxy boxes (CPU): merged and simplified with
 * the renderer's baker. Called from the zone bake queue. */
void ed_hlod_bake_boxes(const KlyMat4 *boxes, uint32_t count, uint32_t *out_triangles, float *out_error);
void ed_hlod_bake_boxes(const KlyMat4 *boxes, uint32_t count, uint32_t *out_triangles, float *out_error) {
    *out_triangles = 0;
    *out_error = 0;
    if (!count) return;
    EdSceneGpu cube;
    make_cube(&cube);
    KlyHlodSource *src = KLY_NEW_ARRAY(KlyHlodSource, count);
    for (uint32_t i = 0; i < count; i++)
        src[i] = (KlyHlodSource){ .mesh = { .positions = cube.pos, .normals = cube.nrm, .uvs = cube.uv, .vertex_count = 24,
                                            .indices = cube.idx, .index_count = 36 },
                                  .transform = boxes[i] };
    KlyHlodMesh m;
    if (kly_hlod_bake(&(KlyHlodDesc){ .sources = src, .source_count = count, .target_ratio = 0.5f }, &m)) {
        *out_triangles = m.index_count / 3;
        *out_error = m.error;
        kly_hlod_mesh_free(&m);
    }
    kly_free(src);
}

/* ---- shader-graph materials (live) ---- */

static uint64_t layout_hash(const KlyMaterialShaderData *d) {
    uint64_t h = kly_hash_combine(d->flags, d->param_words);
    for (uint32_t i = 0; i < d->param_count; i++) {
        h = kly_hash_combine(h, kly_hash_cstr(d->params[i].name));
        h = kly_hash_bytes(&d->params[i].value, sizeof d->params[i].value, kly_hash_combine(h, d->params[i].offset));
    }
    return h;
}

void ed_scene_gpu_material_shader(EdSceneGpu *s, uint64_t key, const KlyMaterialShaderData *d) {
    if (!s || !s->renderer || !d) return;
    if (s->lib) kly_scene_assets_set_shader(s->lib, key, d);
    uint64_t tag = kly_material_shader_tag(d);
    uint32_t h = kly_renderer_material_shader_find(s->renderer, key);
    if (tag && (!h || kly_renderer_material_shader_tag(s->renderer, h) != tag))
        kly_renderer_material_shader_set(s->renderer, key, &(KlyMaterialShaderDesc){ d->spirv, d->spirv_size, tag, "editor", d->flags });
    /* a new layout or new pipeline flags: zones rebuild their material tables */
    uint64_t lh = layout_hash(d);
    bool found = false;
    for (uint32_t i = 0; i + 1 < s->mat_layouts.len; i += 2) {
        if (s->mat_layouts.data[i] != key) continue;
        found = true;
        if (s->mat_layouts.data[i + 1] != lh) {
            s->mat_layouts.data[i + 1] = lh;
            s->mat_gen++;
        }
    }
    if (!found) {
        kly_vec_push(&s->mat_layouts, key);
        kly_vec_push(&s->mat_layouts, lh);
        s->mat_gen++;
    }
}

void ed_scene_gpu_material_file(EdSceneGpu *s, uint64_t material, const KlyMaterialFile *m) {
    if (!s || !s->lib) return;
    kly_scene_assets_set_material(s->lib, material, m);
    s->mat_gen++;
}

typedef KlyVec(KlyVec3) V3List;
typedef KlyVec(KlyVec2) V2List;
typedef KlyVec(KlyVec4) V4List;
typedef KlyVec(uint32_t) U32List;

/* Preview meshes: a UV sphere, a plane (facing up, seen from above) and a
 * cube, radius about 1. */
static void preview_mesh(uint32_t shape, V3List *pos, V3List *nrm, V2List *uv, V4List *tan, U32List *idx) {
    if (shape == 0) {
        enum { SEG = 48, RING = 32 };
        for (int y = 0; y <= RING; y++)
            for (int x = 0; x <= SEG; x++) {
                float th = (float)y / RING * 3.14159265f, ph = (float)x / SEG * 6.2831853f;
                KlyVec3 n = kly_v3(sinf(th) * cosf(ph), cosf(th), sinf(th) * sinf(ph));
                kly_vec_push(pos, n);
                kly_vec_push(nrm, n);
                kly_vec_push(uv, kly_v2((float)x / SEG, (float)y / RING));
                kly_vec_push(tan, kly_v4(-sinf(ph), 0, cosf(ph), 1));
            }
        for (uint32_t y = 0; y < RING; y++)
            for (uint32_t x = 0; x < SEG; x++) {
                uint32_t a = y * (SEG + 1) + x, b = a + SEG + 1;
                uint32_t t[6] = { a, a + 1, b, a + 1, b + 1, b };
                for (int k = 0; k < 6; k++) kly_vec_push(idx, t[k]);
            }
        return;
    }
    static const float faces[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (int f = 0; f < 6; f++) {
        if (shape == 1 && f != 2) continue; /* plane: the top face */
        KlyVec3 n = kly_v3(faces[f][0], faces[f][1], faces[f][2]);
        KlyVec3 u = fabsf(n.y) > 0.5f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
        KlyVec3 v = kly_v3_cross(n, u);
        uint32_t b = pos->len;
        float half = shape == 1 ? 1.3f : 0.72f;
        for (int k = 0; k < 4; k++) {
            float su = (k == 1 || k == 2) ? 1.0f : -1.0f, sv = (k >= 2) ? 1.0f : -1.0f;
            KlyVec3 p = kly_v3_add(n, kly_v3_add(kly_v3_scale(u, su), kly_v3_scale(v, sv)));
            if (shape == 1) p.y = 0;
            kly_vec_push(pos, kly_v3_scale(p, half));
            kly_vec_push(nrm, n);
            kly_vec_push(uv, kly_v2(su * 0.5f + 0.5f, sv * 0.5f + 0.5f));
            kly_vec_push(tan, kly_v4(u.x, u.y, u.z, 1.0f));
        }
        uint32_t t[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
        for (int k = 0; k < 6; k++) kly_vec_push(idx, t[k]);
    }
}

static KlyRenderZone *preview_zone(EdSceneGpu *s, uint32_t shape, const KlyMaterialDesc *mat) {
    V3List pos = { 0 }, nrm = { 0 };
    V2List uv = { 0 };
    V4List tan = { 0 };
    U32List idx = { 0 };
    preview_mesh(shape, &pos, &nrm, &uv, &tan, &idx);
    KlySubmesh sub = { 0, idx.len, 0 };
    KlyCookMesh mesh = { 0x5052455649455700ull + shape, { .positions = pos.data, .normals = nrm.data, .uvs = uv.data,
                                                         .tangents = tan.data, .vertex_count = pos.len, .indices = idx.data,
                                                         .index_count = idx.len, .submeshes = &sub, .submesh_count = 1 } };
    KlyCookInstance inst = { 0, kly_mat4_identity(), 1 };
    KlyZoneBatch b;
    KlyRenderZone *z = NULL;
    if (kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &mesh, .mesh_count = 1, .instances = &inst, .instance_count = 1,
                                          .materials = mat, .material_count = 1, .instancing_threshold = 1 },
                      &b)) {
        z = zone_now(s, &b, mat, 1);
        kly_zone_batch_free(&b);
    }
    kly_vec_free(&pos);
    kly_vec_free(&nrm);
    kly_vec_free(&uv);
    kly_vec_free(&tan);
    kly_vec_free(&idx);
    return z;
}

/* A model with every material the preview's (shape 3 of the material preview). */
static KlyRenderZone *model_preview_zone(EdSceneGpu *s, uint64_t model, const KlyMaterialDesc *mat, KlyAabb *bounds) {
    InstVec inst = { 0 };
    KlyRenderZone *z = NULL;
    if (model_instances(s, model, &inst, bounds)) {
        KlySceneBatch *b = kly_scene_cook(s->lib, inst.data, inst.len);
        const KlyZoneBatch *zb = b ? kly_scene_batch_geometry(b) : NULL;
        if (zb) {
            uint32_t n = 1;
            for (uint32_t i = 0; i < zb->group_count; i++) n = KLY_MAX(n, zb->groups[i].material + 1);
            KlyMaterialDesc *mats = KLY_NEW_ARRAY(KlyMaterialDesc, n);
            for (uint32_t i = 0; i < n; i++) mats[i] = *mat;
            z = zone_now(s, zb, mats, n);
            kly_free(mats);
        }
        kly_scene_batch_free(b);
    }
    kly_vec_free(&inst);
    return z;
}

/* Texture parameters of a preview's block: the scene library's textures,
 * held until the preview is rebuilt. */
typedef struct PreviewTex {
    EdSceneGpu *s;
    struct ScenePreview *p;
} PreviewTex;
static uint32_t preview_texture(void *user, uint64_t image, bool linear) {
    PreviewTex *pt = user;
    if (!image || !pt->s->lib) return KLY_BINDLESS_NONE;
    uint64_t key = 0;
    uint32_t b = kly_scene_assets_texture(pt->s->lib, pt->s->renderer, image, linear, &key);
    if (key) kly_vec_push(&pt->p->tex_refs, key);
    return b;
}

static uint64_t material_file_hash(const KlyMaterialFile *m) {
    if (!m) return 0;
    uint64_t h = kly_hash_combine(0x6d6174ull, m->shader);
    kly_vec_foreach(const KlyMaterialValue, v, &m->values) {
        h = kly_hash_combine(h, kly_hash_cstr(v->name));
        h = kly_hash_bytes(v->value, sizeof v->value, kly_hash_combine(h, v->texture ^ (uint64_t)v->count));
    }
    return h;
}

int ed_scene_gpu_material_preview(EdSceneGpu *s, KlyRenderGraph *g, uint64_t key, const KlyMaterialShaderData *d,
                                  uint32_t shape, float yaw, uint64_t model, uint32_t size, uint32_t clear, EdThumbSource *out) {
    return ed_scene_gpu_material_preview_in(s, g, 0, key, d, NULL, shape, yaw, model, size, clear, out);
}

int ed_scene_gpu_material_preview_in(EdSceneGpu *s, KlyRenderGraph *g, uint32_t slot, uint64_t key,
                                     const KlyMaterialShaderData *d, const KlyMaterialFile *mat, uint32_t shape, float yaw,
                                     uint64_t model, uint32_t size, uint32_t clear, EdThumbSource *out) {
    *out = (EdThumbSource){ .bindless = KLY_BINDLESS_NONE };
    if (!s || !s->renderer || !d || slot >= ED_MATERIAL_PREVIEWS) return ED_GPU_FAILED;
    struct ScenePreview *pv = &s->previews[slot];
    if (shape == 3 && !model) shape = 0;
    uint32_t handle = kly_renderer_material_shader_find(s->renderer, key);
    uint64_t pk = kly_hash_combine(kly_hash_combine(layout_hash(d), shape), kly_hash_combine(key, handle));
    pk = kly_hash_combine(pk, material_file_hash(mat));
    if (shape == 3) pk = kly_hash_combine(pk, kly_hash_combine(model, s->asset_gen));
    if (!pv->zone || pk != pv->key) {
        if (pv->zone) retire(s, pv->zone, 0);
        pv->zone = NULL;
        if (pv->params.id) kly_rhi_buffer_destroy(s->rhi, pv->params); /* deferred by the RHI */
        pv->params = (KlyBuffer){ 0 };
        kly_vec_foreach(uint64_t, k, &pv->tex_refs) kly_renderer_texture_release(s->renderer, *k);
        kly_vec_clear(&pv->tex_refs);
        KlyMaterialDesc m = { .base_color = d->fallback_color, .roughness = d->fallback_roughness, .metallic = d->fallback_metallic,
                              .emissive = d->fallback_emissive, .base_color_texture = KLY_BINDLESS_NONE,
                              .flags = d->flags & (KLY_RENDER_MATERIAL_PIPELINE_MASK | KLY_RENDER_MATERIAL_UNLIT),
                              .alpha_cutoff = d->alpha_cutoff, .shader = handle, .params = KLY_BINDLESS_NONE };
        if (shape == 1) m.flags |= KLY_RENDER_MATERIAL_DOUBLE_SIDED;
        if (d->param_words) {
            uint32_t *w = KLY_NEW_ARRAY(uint32_t, d->param_words);
            PreviewTex pt = { s, pv };
            kly_material_params_pack(d, mat, preview_texture, &pt, w);
            pv->params = kly_renderer_material_params_create(s->renderer, w, d->param_words);
            kly_free(w);
            m.params = kly_rhi_buffer_bindless(s->rhi, pv->params);
        }
        pv->bounds = (KlyAabb){ kly_v3(-1, -1, -1), kly_v3(1, 1, 1) };
        pv->zone = shape == 3 ? model_preview_zone(s, model, &m, &pv->bounds) : preview_zone(s, shape, &m);
        pv->key = pk;
    }
    if (!pv->zone) return ED_GPU_FAILED;
    if (!kly_renderer_zone_resident(pv->zone)) return waiting(s);
    if (slot == 0) s->preview_time += 1.0f / 60.0f;
    /* a model is framed by its bounding sphere (the shapes have radius ~1) */
    KlyVec3 c = shape == 3 ? kly_aabb_center(pv->bounds) : kly_v3(0, 0, 0);
    float rad = shape == 3 ? KLY_MAX(0.5f * kly_v3_len(kly_v3_sub(pv->bounds.max, pv->bounds.min)), 0.01f) : 1.0f;
    float dist = 3.4f * rad;
    KlyVec3 dir = kly_v3(sinf(yaw) * 3.4f, shape == 1 ? 2.2f : 0.9f, cosf(yaw) * 3.4f);
    KlyVec3 eye = kly_v3_add(c, kly_v3_scale(kly_v3_norm(dir), shape == 3 ? dist : kly_v3_len(dir)));
    KlyMat4 view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(c, eye), kly_v3(0, 1, 0));
    KlyViewZone vz = { pv->zone, kly_v3_scale(eye, -1.0f), 0, false };
    KlyRenderView rv = {
        .view = view, .proj = kly_mat4_perspective(36.0f * KLY_DEG2RAD, 1.0f, 0.1f * rad, 20.0f * rad),
        .width = size, .height = size, .clear_color = rgba_v4(clear),
        .sun_direction = kly_v3_norm(kly_v3(0.5f, 0.9f, 0.6f)), .sun_color = kly_v3(2.0f, 1.9f, 1.8f),
        .ambient = kly_v3(0.5f, 0.55f, 0.65f), .ground_ambient = kly_v3(0.25f, 0.22f, 0.2f),
        .zones = &vz, .zone_count = 1, .path = KLY_RENDER_PATH_FULL, .time_s = s->preview_time,
        .camera_position = { eye.x, eye.y, eye.z }, .flags = KLY_VIEW_NO_SKY | KLY_VIEW_NO_BLOOM,
    };
    KlyViewOutputs vo = kly_render_add_view(g, s->renderer, &rv, slot ? "editor/material preview 1" : "editor/material preview");
    out->color = vo.color.id;
    return vo.color.id ? ED_GPU_DRAWN : ED_GPU_FAILED;
}

/* ---- node previews ---- */

int ed_scene_gpu_node_preview(EdSceneGpu *s, KlyRenderGraph *g, uint32_t slot, uint64_t key, const KlyMaterialShaderData *d,
                              const EdNodePreviewMesh *mesh, uint32_t size, EdThumbSource *out) {
    *out = (EdThumbSource){ .bindless = KLY_BINDLESS_NONE };
    if (!s || !s->renderer || !d || !d->spirv || slot >= ED_NODE_PREVIEW_MAX) return ED_GPU_FAILED;
    while (s->node_zones.len <= slot) kly_vec_push_zero(&s->node_zones);
    NodePreviewZone *nz = &s->node_zones.data[slot];
    bool on_mesh = mesh && mesh->on;
    uint32_t shape = on_mesh ? mesh->shape : 1;
    uint64_t model = on_mesh && shape == 3 ? mesh->model : 0;
    if (shape == 3 && !model) shape = 0;
    uint64_t mk = on_mesh ? kly_hash_combine(kly_hash_combine(shape + 1, model), s->asset_gen) : 0;
    uint64_t tag = kly_material_shader_tag(d);
    uint32_t handle = kly_renderer_material_shader_find(s->renderer, key);
    if (!handle || kly_renderer_material_shader_tag(s->renderer, handle) != tag)
        handle = kly_renderer_material_shader_set(s->renderer, key, &(KlyMaterialShaderDesc){ d->spirv, d->spirv_size, tag,
                                                                                             "node preview", d->flags });
    if (!kly_renderer_material_shader_ready(s->renderer, handle)) return ED_GPU_FAILED;
    if (!nz->zone || nz->key != key || nz->mesh != mk) {
        if (nz->zone) retire(s, nz->zone, 0);
        KlyMaterialDesc m = { .base_color = { 1, 1, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE, .shader = handle,
                              .params = KLY_BINDLESS_NONE, .flags = KLY_RENDER_MATERIAL_UNLIT | KLY_RENDER_MATERIAL_DOUBLE_SIDED };
        nz->bounds = (KlyAabb){ kly_v3(-1, -1, -1), kly_v3(1, 1, 1) };
        /* the plane: uv 0..1 over 2.6 m, y = 0; or the material preview's mesh */
        nz->zone = shape == 3 ? model_preview_zone(s, model, &m, &nz->bounds) : preview_zone(s, shape, &m);
        nz->key = key;
        nz->mesh = mk;
    }
    if (!nz->zone) return ED_GPU_FAILED;
    if (!kly_renderer_zone_resident(nz->zone)) return waiting(s);
    nz->tag = tag;
    if (on_mesh) { /* seen like the material preview (unlit: the node's value on the surface) */
        float yaw = mesh->yaw;
        KlyVec3 c = shape == 3 ? kly_aabb_center(nz->bounds) : kly_v3(0, 0, 0);
        float rad = shape == 3 ? KLY_MAX(0.5f * kly_v3_len(kly_v3_sub(nz->bounds.max, nz->bounds.min)), 0.01f) : 1.0f;
        KlyVec3 dir = kly_v3(sinf(yaw) * 3.4f, shape == 1 ? 2.2f : 0.9f, cosf(yaw) * 3.4f);
        KlyVec3 eye = kly_v3_add(c, kly_v3_scale(kly_v3_norm(dir), shape == 3 ? 3.4f * rad : kly_v3_len(dir)));
        KlyMat4 mview = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(c, eye), kly_v3(0, 1, 0));
        KlyViewZone mvz = { nz->zone, kly_v3_scale(eye, -1.0f), 0, false };
        KlyRenderView mrv = {
            .view = mview, .proj = kly_mat4_perspective(36.0f * KLY_DEG2RAD, 1.0f, 0.1f * rad, 20.0f * rad), .width = size,
            .height = size, .clear_color = { 0, 0, 0, 1 }, .zones = &mvz, .zone_count = 1, .path = KLY_RENDER_PATH_BASIC,
            .time_s = s->preview_time, .camera_position = { eye.x, eye.y, eye.z }, .flags = KLY_VIEW_NO_SKY,
        };
        KlyViewOutputs mvo = kly_render_add_view(g, s->renderer, &mrv, "editor/node preview");
        out->color = mvo.color.id;
        return mvo.color.id ? ED_GPU_DRAWN : ED_GPU_FAILED;
    }
    /* straight down onto the plane; the image's top row is uv.y = 0 and its
     * left column uv.x = 0, like the CPU swatches */
    KlyVec3 eye = kly_v3(0, 2, 0);
    KlyMat4 view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, -1, 0), kly_v3(0, 0, 1));
    KlyViewZone vz = { nz->zone, kly_v3_scale(eye, -1.0f), 0, false };
    KlyRenderView rv = {
        .view = view, .proj = kly_mat4_ortho(1.3f, -1.3f, -1.3f, 1.3f, 0.1f, 4.0f), .width = size, .height = size,
        .clear_color = { 0, 0, 0, 1 }, .zones = &vz, .zone_count = 1, .path = KLY_RENDER_PATH_BASIC,
        .time_s = s->preview_time, .camera_position = { eye.x, eye.y, eye.z }, .flags = KLY_VIEW_NO_SKY,
    };
    KlyViewOutputs vo = kly_render_add_view(g, s->renderer, &rv, "editor/node preview");
    out->color = vo.color.id;
    return vo.color.id ? ED_GPU_DRAWN : ED_GPU_FAILED;
}

const KlyMaterialShaderData *ed_scene_gpu_shader(EdSceneGpu *s, uint64_t graph) {
    if (!s || !s->lib || !graph) return NULL;
    const KlyMaterialShaderData *d = kly_scene_assets_shader(s->lib, graph);
    if (d && s->renderer) kly_scene_assets_apply_shader(s->lib, s->renderer, graph);
    return d;
}
