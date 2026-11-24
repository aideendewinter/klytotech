/* The renderer side of the runtime (see runtime_render.h): the model
 * library from cooked assets, zone batch cooking and HLOD baking (pure CPU,
 * any thread), GPU zones, offscreen frames with readback and swapchain
 * presentation. Presentation only: nothing here feeds back into the
 * simulation. */
#include "kly/log.h"
#include "kly/portal_render.h"
#include "kly/render.h"
#include "kly/render_view.h"
#include "kly/shift_render.h"
#include "kly/terrain_render.h"

#include "runtime_render.h"

#include <stdlib.h>

typedef struct RtModel {
    uint64_t guid;
    KlyMappedFile file;
    KlyModelView view;
} RtModel;

struct RtRender {
    KlyRhi *rhi;
    KlyRenderer *renderer;
    KlyRenderGraph *graph;
    KlyPortalRenderer *portals;
    KlyTerrainRenderer *terrain;
    const RtFrame *frame;     /* while a frame is being built (portal scenes) */
    KlyViewZone scene_zones[KLY_RENDER_MAX_VIEW_ZONES];
    KlyVec(RtModel) models;
    KlyMap model_index;       /* guid -> index + 1 */
    uint32_t live_zones;
    KlyBuffer readback;
    uint64_t readback_size;
    /* window */
    KlyWindow *window;
    KlySwapchain *swapchain;
    uint32_t sc_width, sc_height;
    bool bgra;                /* the renderer draws in a B, G, R, A format */
};

struct RtBatch {
    KlyZoneBatch batch;
    KlyMaterialDesc *mats;
    uint32_t mat_count;
};

struct RtHlodMesh {
    KlyHlodMesh mesh;
    KlyMaterialDesc *mats;
    uint32_t mat_count;
};

/* ---- lifecycle ---- */

static uint32_t scene_zones(RtRender *r, const RtFrame *f, KlyWorld *world, KlyIVec3 cell, KlyVec3 local) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < f->zone_count && n < KLY_RENDER_MAX_VIEW_ZONES; ++i) {
        if (!f->zones[i].zone || f->zones[i].world != world) continue;
        r->scene_zones[n].zone = (KlyRenderZone *)f->zones[i].zone;
        r->scene_zones[n].offset = kly_render_zone_offset(f->zones[i].origin_cell, cell, local, f->cell_size);
        n++;
    }
    return n;
}

static void lighting(KlyRenderView *v, const RtFrame *f) {
    v->clear_color = f->clear_color;
    v->sun_direction = kly_v3_norm(kly_v3(0.35f, 1.0f, 0.55f));
    v->sun_color = kly_v3(0.85f, 0.85f, 0.8f);
    v->ambient = kly_v3(0.25f, 0.25f, 0.3f);
    v->cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE;
}

/* A portal view's scene: the destination world's zones around the virtual
 * camera, lit like the main view. The portal renderer adds the view. */
static bool portal_scene(void *user, const KlyPortalSceneRequest *req, KlyRenderView *view) {
    RtRender *r = user;
    if (!r->frame) return false;
    lighting(view, r->frame);
    view->zone_count = scene_zones(r, r->frame, req->world, req->camera_cell, req->camera_local);
    view->zones = r->scene_zones;
    return true;
}

static void portals_create(RtRender *r, KlyFormat color_format) {
    if (r->portals) kly_portal_renderer_destroy(r->portals);
    r->portals = r->renderer ? kly_portal_renderer_create(r->rhi, r->renderer, &(KlyPortalRendererDesc){
                                   .scene = portal_scene, .user = r }) : NULL;
    kly_terrain_renderer_destroy(r->terrain);
    r->terrain = r->renderer ? kly_terrain_renderer_create(r->rhi, color_format, 0) : NULL;
}

void rt_render_terrain_release(RtRender *r, const KlyTerrain *t) {
    if (r) kly_terrain_renderer_release(r->terrain, t);
}

static void map_models(RtRender *r, KlyAssetDb *db) {
    if (!db) return;
    for (uint32_t i = 0, n = kly_assets_count(db); i < n; ++i) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info) || info.type != KLY_ASSET_MODEL) continue;
        RtModel m = { .guid = info.ref };
        if (!kly_assets_map(db, info.ref, &m.file)) continue;
        if (!kly_cooked_model_view(m.file.data, m.file.size, &m.view)) {
            kly_cooked_unmap(&m.file);
            continue;
        }
        kly_vec_push(&r->models, m);
        kly_map_set(&r->model_index, m.guid, r->models.len);
    }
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
    r->renderer = kly_renderer_create(rhi, NULL);
    r->graph = kly_rg_create(rhi);
    if (!r->renderer) {
        rt_render_destroy(r);
        return NULL;
    }
    map_models(r, assets);
    portals_create(r, 0);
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
    kly_terrain_renderer_destroy(r->terrain);
    kly_renderer_destroy(r->renderer);
    kly_vec_foreach(RtModel, m, &r->models) kly_cooked_unmap(&m->file);
    kly_vec_free(&r->models);
    kly_map_free(&r->model_index);
    kly_rhi_wait_idle(r->rhi);
    kly_rhi_destroy(r->rhi);
    kly_free(r);
}

KlyRhi *rt_render_rhi(const RtRender *r) { return r->rhi; }
KlyRenderer *rt_render_renderer(const RtRender *r) { return r->renderer; }

static const RtModel *model(const RtRender *r, uint64_t guid) {
    uint64_t i = kly_map_get_or(&r->model_index, guid, 0);
    return i ? &r->models.data[i - 1] : NULL;
}

bool rt_render_has_model(const RtRender *r, uint64_t guid) { return model(r, guid) != NULL; }

/* ---- meshes from cooked models ---- */

typedef struct MatTable {
    KlyVec(KlyMaterialDesc) mats;
    KlyVec(uint64_t) keys;    /* (model guid, material index) hashed; parallel to mats */
} MatTable;

static uint32_t material(MatTable *t, const RtModel *m, int32_t index) {
    uint64_t key = kly_hash_combine(m ? m->guid : 0, (uint64_t)(int64_t)index);
    for (uint32_t i = 0; i < t->keys.len; ++i)
        if (t->keys.data[i] == key) return i;
    KlyMaterialDesc d = { .base_color = { 0.8f, 0.8f, 0.8f, 1.0f }, .roughness = 0.8f,
                          .base_color_texture = KLY_BINDLESS_NONE };
    if (m && index >= 0 && (uint32_t)index < m->view.material_count) {
        const KlyCookedMaterial *cm = &m->view.materials[index];
        d.base_color = kly_v4(cm->base_color[0], cm->base_color[1], cm->base_color[2], cm->base_color[3]);
        d.roughness = cm->roughness;
        d.metallic = cm->metallic;
        /* Textures need an image upload path the runtime doesn't have yet. */
        if (cm->flags & KLY_MATERIAL_DOUBLE_SIDED) d.flags |= KLY_RENDER_MATERIAL_DOUBLE_SIDED;
    }
    kly_vec_push(&t->mats, d);
    kly_vec_push(&t->keys, key);
    return t->mats.len - 1;
}

/* Owned arrays behind a KlyMeshData. */
typedef struct MeshArrays {
    KlyVec(KlyVec3) pos, nrm;
    KlyVec(KlyVec2) uv;
    KlyVec(KlyVec4) tan;
    KlyVec(uint32_t) idx;
    KlyVec(KlySubmesh) subs;
} MeshArrays;

static void arrays_free(MeshArrays *a) {
    kly_vec_free(&a->pos);
    kly_vec_free(&a->nrm);
    kly_vec_free(&a->uv);
    kly_vec_free(&a->tan);
    kly_vec_free(&a->idx);
    kly_vec_free(&a->subs);
}

static bool mesh_arrays(const RtModel *m, uint32_t mesh, MatTable *mt, MeshArrays *a) {
    const KlyModelView *v = &m->view;
    if (mesh >= v->mesh_count) return false;
    const KlyCookedMesh *cm = &v->meshes[mesh];
    for (uint32_t s = cm->first_submesh; s < cm->first_submesh + cm->submesh_count && s < v->submesh_count; ++s) {
        const KlyCookedSubmesh *sm = &v->submeshes[s];
        if (sm->flags & KLY_SUBMESH_PORTAL) continue; /* portal faces belong to the portal module */
        uint32_t base = a->pos.len;
        for (uint32_t i = 0; i < sm->vertex_count && sm->base_vertex + i < v->vertex_count; ++i) {
            const KlyCookedVertex *cv = &v->vertices[sm->base_vertex + i];
            kly_vec_push(&a->pos, kly_v3(cv->position[0], cv->position[1], cv->position[2]));
            kly_vec_push(&a->nrm, kly_v3(cv->normal[0], cv->normal[1], cv->normal[2]));
            kly_vec_push(&a->uv, kly_v2(cv->uv[0], cv->uv[1]));
            kly_vec_push(&a->tan, kly_v4(cv->tangent[0], cv->tangent[1], cv->tangent[2], cv->tangent[3]));
        }
        uint32_t first = a->idx.len;
        for (uint32_t i = 0; i < sm->index_count && sm->first_index + i < v->index_count; ++i)
            kly_vec_push(&a->idx, v->indices[sm->first_index + i] + base);
        kly_vec_push(&a->subs, (KlySubmesh){ first, a->idx.len - first, material(mt, m, sm->material) });
    }
    return a->idx.len > 0;
}

static KlyMeshData arrays_view(const MeshArrays *a) {
    return (KlyMeshData){ .positions = a->pos.data, .normals = a->nrm.data, .uvs = a->uv.data, .tangents = a->tan.data,
                          .vertex_count = a->pos.len, .indices = a->idx.data, .index_count = a->idx.len,
                          .submeshes = a->subs.data, .submesh_count = a->subs.len };
}

/* Unique (model, mesh) pairs of an instance list, in first-use order. */
typedef struct MeshSet {
    KlyVec(MeshArrays) arrays;
    KlyVec(uint64_t) keys;
    KlyVec(uint32_t) of_instance; /* per instance: index into arrays, UINT32_MAX = skipped */
    MatTable mt;
} MeshSet;

static void mesh_set_build(const RtRender *r, const RtStaticInstance *inst, uint32_t count, MeshSet *ms) {
    memset(ms, 0, sizeof *ms);
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t key = kly_hash_combine(inst[i].model, inst[i].mesh);
        uint32_t found = UINT32_MAX;
        for (uint32_t k = 0; k < ms->keys.len && found == UINT32_MAX; ++k)
            if (ms->keys.data[k] == key) found = k;
        if (found == UINT32_MAX) {
            MeshArrays a = { 0 };
            const RtModel *m = model(r, inst[i].model);
            if (m && mesh_arrays(m, inst[i].mesh, &ms->mt, &a)) {
                kly_vec_push(&ms->arrays, a);
                kly_vec_push(&ms->keys, key);
                found = ms->arrays.len - 1;
            } else {
                arrays_free(&a);
            }
        }
        kly_vec_push(&ms->of_instance, found);
    }
}

static void mesh_set_free(MeshSet *ms) {
    kly_vec_foreach(MeshArrays, a, &ms->arrays) arrays_free(a);
    kly_vec_free(&ms->arrays);
    kly_vec_free(&ms->keys);
    kly_vec_free(&ms->of_instance);
    kly_vec_free(&ms->mt.keys);
    /* mt.mats is handed over or freed by the caller */
}

static KlyMaterialDesc *take_mats(MatTable *mt, uint32_t *count) {
    *count = mt->mats.len;
    KlyMaterialDesc *m = mt->mats.data;
    memset(&mt->mats, 0, sizeof mt->mats);
    return m;
}

RtBatch *rt_render_cook(const RtRender *r, const RtStaticInstance *inst, uint32_t count) {
    MeshSet ms;
    mesh_set_build(r, inst, count, &ms);
    KlyVec(KlyCookMesh) meshes = { 0 };
    KlyVec(KlyCookInstance) ci = { 0 };
    for (uint32_t i = 0; i < ms.arrays.len; ++i)
        kly_vec_push(&meshes, (KlyCookMesh){ ms.keys.data[i], arrays_view(&ms.arrays.data[i]) });
    for (uint32_t i = 0; i < count; ++i)
        if (ms.of_instance.data[i] != UINT32_MAX)
            kly_vec_push(&ci, (KlyCookInstance){ ms.of_instance.data[i], inst[i].transform, inst[i].entity_guid });
    RtBatch *b = NULL;
    if (ci.len) {
        b = KLY_NEW(RtBatch);
        KlyZoneCookDesc d = { .meshes = meshes.data, .mesh_count = meshes.len, .instances = ci.data,
                              .instance_count = ci.len, .materials = ms.mt.mats.data, .material_count = ms.mt.mats.len };
        if (!kly_zone_cook(&d, &b->batch)) {
            kly_free(b);
            b = NULL;
        } else {
            b->mats = take_mats(&ms.mt, &b->mat_count);
        }
    }
    kly_vec_free(&ms.mt.mats);
    kly_vec_free(&meshes);
    kly_vec_free(&ci);
    mesh_set_free(&ms);
    return b;
}

size_t rt_render_batch_bytes(const RtBatch *b) { return b ? b->batch.blob_size : 0; }

void rt_render_batch_free(RtBatch *b) {
    if (!b) return;
    kly_zone_batch_free(&b->batch);
    kly_free(b->mats);
    kly_free(b);
}

/* ---- HLOD ---- */

RtHlodMesh *rt_render_hlod_bake(const RtRender *r, const RtStaticInstance *inst, uint32_t count) {
    MeshSet ms;
    mesh_set_build(r, inst, count, &ms);
    KlyVec(KlyHlodSource) src = { 0 };
    for (uint32_t i = 0; i < count; ++i)
        if (ms.of_instance.data[i] != UINT32_MAX)
            kly_vec_push(&src, (KlyHlodSource){ arrays_view(&ms.arrays.data[ms.of_instance.data[i]]), inst[i].transform });
    RtHlodMesh *h = NULL;
    if (src.len) {
        h = KLY_NEW(RtHlodMesh);
        if (!kly_hlod_bake(&(KlyHlodDesc){ .sources = src.data, .source_count = src.len }, &h->mesh)) {
            kly_free(h);
            h = NULL;
        } else {
            h->mats = take_mats(&ms.mt, &h->mat_count);
        }
    }
    kly_vec_free(&ms.mt.mats);
    kly_vec_free(&src);
    mesh_set_free(&ms);
    return h;
}

RtHlodMesh *rt_render_hlod_bake_parts(const RtRender *r, const RtStaticInstance *inst, uint32_t count,
                                      const RtMeshPart *parts, uint32_t part_count) {
    MeshSet ms;
    mesh_set_build(r, inst, count, &ms);
    KlyVec(KlyHlodSource) src = { 0 };
    for (uint32_t i = 0; i < count; ++i)
        if (ms.of_instance.data[i] != UINT32_MAX)
            kly_vec_push(&src, (KlyHlodSource){ arrays_view(&ms.arrays.data[ms.of_instance.data[i]]), inst[i].transform });
    KlySubmesh *subs = KLY_NEW_ARRAY(KlySubmesh, part_count ? part_count : 1);
    for (uint32_t i = 0; i < part_count; ++i) {
        const RtMeshPart *p = &parts[i];
        if (!p->index_count) continue;
        KlyMaterialDesc d = { .base_color = p->color, .roughness = 0.9f, .base_color_texture = KLY_BINDLESS_NONE };
        kly_vec_push(&ms.mt.mats, d);
        kly_vec_push(&ms.mt.keys, kly_hash_combine(0x7061727473ull, i)); /* "parts" */
        subs[i] = (KlySubmesh){ 0, p->index_count, ms.mt.mats.len - 1 };
        KlyMeshData md = { .positions = p->positions, .normals = p->normals, .uvs = p->uvs, .vertex_count = p->vertex_count,
                           .indices = p->indices, .index_count = p->index_count, .submeshes = &subs[i], .submesh_count = 1 };
        kly_vec_push(&src, (KlyHlodSource){ md, kly_mat4_identity() });
    }
    RtHlodMesh *h = NULL;
    if (src.len) {
        h = KLY_NEW(RtHlodMesh);
        if (!kly_hlod_bake(&(KlyHlodDesc){ .sources = src.data, .source_count = src.len }, &h->mesh)) {
            kly_free(h);
            h = NULL;
        } else {
            h->mats = take_mats(&ms.mt, &h->mat_count);
        }
    }
    kly_free(subs);
    kly_vec_free(&ms.mt.mats);
    kly_vec_free(&src);
    mesh_set_free(&ms);
    return h;
}

RtHlodMesh *rt_render_hlod_bake_parent(const RtRender *r, RtHlodMesh *const *children, const KlyVec3 *offsets,
                                       uint32_t count) {
    KLY_UNUSED(r);
    /* Children move into the parent's space and share one material table. */
    KlyHlodMesh *moved = KLY_NEW_ARRAY(KlyHlodMesh, count ? count : 1);
    KlyVec(KlyMaterialDesc) mats = { 0 };
    float base_error = 0;
    for (uint32_t c = 0; c < count; ++c) {
        const KlyHlodMesh *src = &children[c]->mesh;
        KlyHlodMesh *m = &moved[c];
        *m = *src;
        m->positions = KLY_NEW_ARRAY(KlyVec3, src->vertex_count ? src->vertex_count : 1);
        for (uint32_t i = 0; i < src->vertex_count; ++i) m->positions[i] = kly_v3_add(src->positions[i], offsets[c]);
        m->submeshes = KLY_NEW_ARRAY(KlySubmesh, src->submesh_count ? src->submesh_count : 1);
        for (uint32_t s = 0; s < src->submesh_count; ++s) {
            m->submeshes[s] = src->submeshes[s];
            m->submeshes[s].material += mats.len;
        }
        for (uint32_t k = 0; k < children[c]->mat_count; ++k) kly_vec_push(&mats, children[c]->mats[k]);
        base_error = KLY_MAX(base_error, src->error);
    }
    RtHlodMesh *h = KLY_NEW(RtHlodMesh);
    bool ok = kly_hlod_bake_parent(moved, count, &(KlyHlodDesc){ .base_error = base_error }, &h->mesh);
    for (uint32_t c = 0; c < count; ++c) {
        kly_free(moved[c].positions);
        kly_free(moved[c].submeshes);
    }
    kly_free(moved);
    if (!ok) {
        kly_vec_free(&mats);
        kly_free(h);
        return NULL;
    }
    h->mats = mats.data;
    h->mat_count = mats.len;
    return h;
}

RtBatch *rt_render_hlod_batch(const RtRender *r, const RtHlodMesh *m) {
    KLY_UNUSED(r);
    if (!m || !m->mesh.index_count) return NULL;
    KlyCookMesh cm = { kly_hlod_mesh_hash(&m->mesh), kly_hlod_mesh_view(&m->mesh) };
    KlyCookInstance ci = { 0, kly_mat4_identity(), 0 };
    RtBatch *b = KLY_NEW(RtBatch);
    if (!kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &ci, .instance_count = 1,
                                           .materials = m->mats, .material_count = m->mat_count }, &b->batch)) {
        kly_free(b);
        return NULL;
    }
    b->mat_count = m->mat_count;
    b->mats = KLY_NEW_ARRAY(KlyMaterialDesc, m->mat_count ? m->mat_count : 1);
    if (m->mat_count) memcpy(b->mats, m->mats, m->mat_count * sizeof *b->mats);
    return b;
}

float rt_render_hlod_error(const RtHlodMesh *m) { return m ? m->mesh.error : 0; }

void rt_render_hlod_free(RtHlodMesh *m) {
    if (!m) return;
    kly_hlod_mesh_free(&m->mesh);
    kly_free(m->mats);
    kly_free(m);
}

/* ---- GPU zones ---- */

RtGpuZone *rt_render_upload(RtRender *r, const RtBatch *b) {
    if (!r || !b) return NULL;
    KlyRenderZone *z = kly_renderer_zone_create(r->renderer, &b->batch, b->mats, b->mat_count);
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
} CopyTex;

static void exec_copy(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyTex *d = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

static bool ensure_readback(RtRender *r, uint64_t size) {
    if (r->readback.id && r->readback_size >= size) return true;
    if (r->readback.id) kly_rhi_buffer_destroy(r->rhi, r->readback);
    r->readback = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = size, .memory = KLY_MEMORY_READBACK,
                                                                   .name = "runtime readback" });
    r->readback_size = r->readback.id ? size : 0;
    return r->readback.id != 0;
}

/* Builds the frame's graph: hook views, the main view, portal views and
 * their composite, the world-shift composite while one blends, and a copy
 * into the readback buffer. */
static bool build_frame(RtRender *r, const RtFrame *f) {
    if (!f->width || !f->height || !ensure_readback(r, (uint64_t)f->width * f->height * 4)) return false;
    r->frame = f;
    kly_rg_reset(r->graph);
    if (f->hook) f->hook(f->hook_user, r->graph);
    KlyRenderView view = { .view = f->view, .proj = f->proj, .width = f->width, .height = f->height };
    lighting(&view, f);
    view.zone_count = scene_zones(r, f, f->world, f->camera_cell, f->camera_local);
    view.zones = r->scene_zones;
    KlyViewOutputs vo = kly_render_add_view(r->graph, r->renderer, &view, "main");
    if (f->terrain && r->terrain) {
        KlyTerrainView tv = { .view = f->view, .proj = f->proj, .camera = f->camera_world, .sun_direction = view.sun_direction,
                              .sun_color = view.sun_color, .ambient = view.ambient };
        kly_terrain_render_add(r->graph, r->terrain, f->terrain, &tv, vo.color, vo.depth, "main/terrain");
    }
    KlyRgTexture color = vo.color;
    if (r->portals && f->portal_count) {
        if (f->settings) kly_portal_renderer_apply_settings(r->portals, f->settings);
        KlyPortalCamera cam = { f->world, f->camera_cell, f->camera_local, f->rot, f->proj, f->near_m, f->width, f->height };
        color = kly_portal_render(r->graph, r->portals, f->portals, f->portal_count, &cam, vo.color, vo.depth);
    }
    if (f->shifting) {
        /* the same camera in the world being left */
        view.zone_count = scene_zones(r, f, f->blend.from, f->camera_cell, f->camera_local);
        KlyViewOutputs from = kly_render_add_view(r->graph, r->renderer, &view, "shift_from");
        KlyViewOutputs to = vo;
        to.color = color;
        color = kly_shift_render(r->graph, r->renderer, &f->blend, from, to, kly_v2(0.5f, 0.5f), false);
    }
    CopyTex d = { color, kly_rg_import_buffer(r->graph, "readback", r->readback, (uint64_t)f->width * f->height * 4,
                                              KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(r->graph, "readback", KLY_QUEUE_GRAPHICS, exec_copy, &d, sizeof d);
    kly_rg_use_texture(r->graph, p, color, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(r->graph, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
    return true;
}

bool rt_render_offscreen(RtRender *r, const RtFrame *f, uint8_t *rgba) {
    kly_rhi_frame_begin(r->rhi);
    if (!build_frame(r, f)) {
        kly_rhi_frame_end(r->rhi);
        return false;
    }
    KlySyncPoint sp = kly_rg_execute(r->graph);
    kly_rhi_frame_end(r->rhi);
    kly_rhi_sync_wait(r->rhi, sp);
    if (rgba) {
        memcpy(rgba, kly_rhi_buffer_map(r->rhi, r->readback), (size_t)f->width * f->height * 4);
        if (f->overlay) f->overlay(f->overlay_user, rgba, f->width, f->height, r->bgra);
    }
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
        kly_renderer_destroy(r->renderer);
        r->renderer = kly_renderer_create(r->rhi, &(KlyRendererDesc){ .color_format = fmt });
        r->bgra = fmt == KLY_FORMAT_BGRA8_UNORM || fmt == KLY_FORMAT_BGRA8_SRGB;
        portals_create(r, fmt);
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
    RtFrame f = *frame;
    f.width = r->sc_width;
    f.height = r->sc_height;
    kly_rhi_frame_begin(r->rhi);
    KlyTexture img = kly_rhi_swapchain_acquire(r->rhi, r->swapchain);
    if (!img.id || !build_frame(r, &f)) {
        kly_rhi_frame_end(r->rhi);
        return false;
    }
    KlySyncPoint sp = kly_rg_execute(r->graph);
    if (f.overlay) { /* the overlay pass draws into the finished frame before it goes out */
        kly_rhi_sync_wait(r->rhi, sp);
        f.overlay(f.overlay_user, kly_rhi_buffer_map(r->rhi, r->readback), f.width, f.height, r->bgra);
    }
    /* readback buffer -> swapchain image, then present */
    KlyCmd *cmd = kly_rhi_cmd_begin(r->rhi, KLY_QUEUE_GRAPHICS);
    KlyBarrier to_dst = { .texture = img, .before = KLY_RHI_ACCESS_NONE, .after = KLY_RHI_ACCESS_TRANSFER_WRITE, .discard = true };
    kly_cmd_barriers(cmd, &to_dst, 1);
    kly_cmd_copy_buffer_to_texture(cmd, r->readback, 0, img, 0, 0);
    KlyBarrier to_present = { .texture = img, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_PRESENT };
    kly_cmd_barriers(cmd, &to_present, 1);
    kly_rhi_submit(r->rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1, .swapchain = r->swapchain });
    kly_rhi_frame_end(r->rhi);
    return kly_rhi_swapchain_present(r->rhi, r->swapchain);
}
