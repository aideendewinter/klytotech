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
 * drawn as an outline over the image. */
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/log.h"
#include "kly/render.h"
#include "kly/render_assets.h"
#include "kly/terrain_render.h"

#include <math.h>
#include <stdio.h>

typedef struct CachedZone {
    KlyZoneKey key;
    uint64_t hash;
    KlyRenderZone *boxes, *meshes;
    bool used;
} CachedZone;

struct EdSceneGpu {
    KlyRhi *rhi;
    KlyRenderer *renderer;
    KlyViewHistory *history;
    KlyTerrainRenderer *terrain;
    KlyVec(CachedZone) zones;
    /* project assets */
    char root[512];
    KlyAssetDb *db;
    KlySceneAssets *lib;
    KlyMap path_models; /* hash of a tile mesh path -> model GUID + 1 (0 + 1 = unknown) */
    /* selection outline */
    uint64_t sel_hash;
    KlyRenderZone *sel_boxes, *sel_meshes;
    /* camera motion for TAA */
    KlyVec3 prev_cam;
    bool have_prev;
    EdSceneGpuStats stats;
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

EdSceneGpu *ed_scene_gpu_create(KlyRhi *rhi) {
    EdSceneGpu *s = KLY_NEW(EdSceneGpu);
    s->rhi = rhi;
    s->renderer = kly_renderer_create(rhi, NULL);
    if (!s->renderer) kly_log_warn("editor: renderer unavailable, the viewport stays empty");
    else s->history = kly_view_history_create(s->renderer);
    if (s->renderer) s->terrain = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
    make_cube(s);
    return s;
}

static void zone_free(EdSceneGpu *s, CachedZone *z) {
    if (z->boxes) kly_renderer_zone_destroy(s->renderer, z->boxes);
    if (z->meshes) kly_renderer_zone_destroy(s->renderer, z->meshes);
    z->boxes = z->meshes = NULL;
}

static void selection_free(EdSceneGpu *s) {
    if (s->sel_boxes) kly_renderer_zone_destroy(s->renderer, s->sel_boxes);
    if (s->sel_meshes) kly_renderer_zone_destroy(s->renderer, s->sel_meshes);
    s->sel_boxes = s->sel_meshes = NULL;
    s->sel_hash = 0;
}

/* Zones hold texture references from the library: drop them before it. */
static void project_close(EdSceneGpu *s) {
    kly_vec_foreach(CachedZone, z, &s->zones) zone_free(s, z);
    kly_vec_clear(&s->zones);
    selection_free(s);
    kly_scene_assets_destroy(s->lib);
    s->lib = NULL;
    if (s->db) kly_assets_close(s->db);
    s->db = NULL;
    kly_map_clear(&s->path_models);
    s->root[0] = 0;
}

/* Opens (and cooks) the project's assets the first time a scene of that
 * project is drawn. Cooking is incremental: up-to-date assets are skipped. */
static void project_open(EdSceneGpu *s, const char *root) {
    if (!root) root = "";
    if (strcmp(s->root, root) == 0) return;
    project_close(s);
    snprintf(s->root, sizeof s->root, "%s", root);
    if (!root[0]) return;
    s->db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = root });
    if (s->db) {
        kly_assets_cook(s->db);
        kly_assets_wait(s->db);
    }
    s->lib = kly_scene_assets_create(s->db);
}

void ed_scene_gpu_destroy(EdSceneGpu *s) {
    if (!s) return;
    project_close(s);
    kly_vec_free(&s->zones);
    kly_map_free(&s->path_models);
    kly_terrain_renderer_destroy(s->terrain);
    if (s->renderer) {
        kly_view_history_destroy(s->renderer, s->history);
        kly_renderer_destroy(s->renderer);
    }
    kly_free(s);
}

void ed_scene_gpu_release_terrain(EdSceneGpu *s, const KlyTerrain *t) {
    if (s) kly_terrain_renderer_release(s->terrain, t);
}

bool ed_scene_gpu_mesh_bounds(EdSceneGpu *s, uint64_t model, uint32_t mesh, KlyAabb *out) {
    return s && s->lib && kly_scene_assets_mesh_bounds(s->lib, model, mesh, out);
}

EdSceneGpuStats ed_scene_gpu_stats(const EdSceneGpu *s) {
    EdSceneGpuStats st = s ? s->stats : (EdSceneGpuStats){ 0 };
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
        if (guid) kly_vec_push(inst, ((KlySceneInstance){ guid, m->mesh, m->transform, i + 1 }));
        else kly_vec_push(boxes, ((ProxyBox){ m->proxy, m->proxy_color }));
    }
    for (uint32_t i = 0; i < z->box_count; i++) {
        const EdSceneBox *b = &scene->boxes.data[z->first_box + i];
        kly_vec_push(boxes, ((ProxyBox){ b->model, b->color }));
    }
}

static uint64_t zone_hash(EdSceneGpu *s, const EdScene *scene, const EdSceneZone *z) {
    uint64_t h = kly_hash_u64(z->key ^ ((uint64_t)z->revision << 32));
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
    }
    return h;
}

/* The selected meshes and boxes in active-zone space, cooked when they change. */
static void update_selection(EdSceneGpu *s, const EdScene *scene) {
    InstVec inst = { 0 };
    ProxyVec boxes = { 0 };
    uint64_t h = 0x5e1ec7ull;
    for (uint32_t i = 0; i < scene->meshes.len; i++) {
        const EdSceneMesh *m = &scene->meshes.data[i];
        if (!m->selected) continue;
        KlyMat4 to_active = kly_mat4_translate(scene->zones.data[m->zone].offset);
        uint64_t guid = mesh_model(s, m);
        if (guid) kly_vec_push(&inst, ((KlySceneInstance){ guid, m->mesh, kly_mat4_mul(to_active, m->transform), 1 }));
        else kly_vec_push(&boxes, ((ProxyBox){ kly_mat4_mul(to_active, m->proxy), 0xffffffffu }));
    }
    for (uint32_t i = 0; i < scene->boxes.len; i++) {
        const EdSceneBox *b = &scene->boxes.data[i];
        if (b->selected)
            kly_vec_push(&boxes, ((ProxyBox){ kly_mat4_mul(kly_mat4_translate(scene->zones.data[b->zone].offset), b->model),
                                              0xffffffffu }));
    }
    kly_vec_foreach(KlySceneInstance, it, &inst) h = kly_hash_bytes(&it->transform, sizeof it->transform, kly_hash_combine(h, it->model ^ it->mesh));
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

/* Terrain draws into the lit HDR image (KlyRenderView.draw_hook), so it
 * gets the same TAA, bloom and tonemapping as the meshes. */
typedef struct EdTerrainDraw {
    EdSceneGpu *s;
    const EdScene *scene;
    const KlyRenderView *view;
} EdTerrainDraw;

static void draw_terrain(void *user, KlyRenderGraph *g, KlyRgTexture color, KlyRgTexture depth, KlyMat4 proj) {
    const EdTerrainDraw *t = user;
    KlyTerrainView tv = { .view = t->view->view, .proj = proj, .camera = t->scene->cam_world,
                          .sun_direction = t->view->sun_direction, .sun_color = t->view->sun_color,
                          .ambient = t->view->ambient };
    kly_terrain_render_add(g, t->s->terrain, t->scene->terrain, &tv, color, depth, "terrain");
}

uint32_t ed_scene_gpu_add(EdSceneGpu *s, KlyRenderGraph *g, const EdScene *scene) {
    if (!s || !s->renderer || !scene->width || !scene->height) return 0;
    project_open(s, scene->root);
    s->stats.meshes = s->stats.proxies = 0;
    kly_vec_foreach(CachedZone, c, &s->zones) c->used = false;
    KlyVec(KlyViewZone) vz = { 0 };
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
            zone_free(s, c);
            c->meshes = cook_meshes(s, inst.data, inst.len);
            c->boxes = cook_boxes(s, boxes.data, boxes.len);
            c->hash = h;
        }
        c->used = true;
        KlyVec3 offset = kly_v3_sub(z->offset, scene->cam_pos);
        if (c->meshes) kly_vec_push(&vz, ((KlyViewZone){ c->meshes, offset }));
        if (c->boxes) kly_vec_push(&vz, ((KlyViewZone){ c->boxes, offset }));
        s->stats.meshes += c->meshes ? inst.len : 0;
        s->stats.proxies += boxes.len;
    }
    kly_vec_free(&inst);
    kly_vec_free(&boxes);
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
    /* Lit like the runtime (runtime_render.c); the theme colour is the sky. */
    KlyRenderView rv = {
        .view = view, .proj = scene->proj, .width = scene->width, .height = scene->height,
        .clear_color = rgba_v4(scene->clear), .sun_direction = kly_v3_norm(kly_v3(0.35f, 1.0f, 0.55f)),
        .sun_color = kly_v3(1.9f, 1.8f, 1.65f), .ambient = kly_v3(0.55f, 0.58f, 0.65f),
        .ground_ambient = kly_v3(0.3f, 0.26f, 0.22f),
        .zones = vz.data, .zone_count = vz.len, .cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE | KLY_CULL_HIZ,
        .path = KLY_RENDER_PATH_FULL, .flags = KLY_VIEW_NO_SKY, .history = s->history, .camera_motion = motion,
    };
    EdTerrainDraw td = { s, scene, &rv };
    if (scene->terrain && s->terrain) {
        rv.draw_hook = draw_terrain;
        rv.draw_user = &td;
    }
    KlyViewOutputs vo = kly_render_add_view(g, s->renderer, &rv, "editor/scene");
    kly_vec_free(&vz);
    update_selection(s, scene);
    KlyViewZone sel[2];
    uint32_t nsel = 0;
    KlyVec3 sel_offset = kly_v3_scale(scene->cam_pos, -1.0f);
    if (s->sel_meshes) sel[nsel++] = (KlyViewZone){ s->sel_meshes, sel_offset };
    if (s->sel_boxes) sel[nsel++] = (KlyViewZone){ s->sel_boxes, sel_offset };
    if (nsel) {
        KlyRenderView ov = rv;
        ov.zones = sel;
        ov.zone_count = nsel;
        kly_render_add_outline(g, s->renderer, &ov, vo.color, vo.depth, rgba_v4(scene->accent));
    }
    return vo.color.id;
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
