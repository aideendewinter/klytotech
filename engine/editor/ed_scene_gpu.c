/* Klytotech editor — viewport scene drawing through the engine renderer.
 *
 * The viewport extracts plain boxes per resident zone (entity proxies, tile
 * cells; see ed_viewport.c and ed_build.c). Each zone's boxes are cooked
 * into a KlyZoneBatch (a shared unit cube, instanced, one material per
 * distinct colour) and uploaded as a KlyRenderZone, then drawn with
 * kly_render_add_view like the game would draw a zone, camera-relative:
 * the camera sits at the origin and every zone is offset from it. Batches
 * are re-cooked only when a zone's boxes change (content hash). */
#include "ed_internal.h"
#include "kly/log.h"
#include "kly/render.h"

typedef struct CachedZone {
    KlyZoneKey key;
    uint64_t hash;
    KlyRenderZone *zone;
    bool used;
} CachedZone;

struct EdSceneGpu {
    KlyRhi *rhi;
    KlyRenderer *renderer;
    KlyVec(CachedZone) zones;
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
    make_cube(s);
    return s;
}

void ed_scene_gpu_destroy(EdSceneGpu *s) {
    if (!s) return;
    kly_vec_foreach(CachedZone, z, &s->zones) if (z->zone) kly_renderer_zone_destroy(s->renderer, z->zone);
    kly_vec_free(&s->zones);
    if (s->renderer) kly_renderer_destroy(s->renderer);
    kly_free(s);
}

static uint64_t boxes_hash(const EdScene *scene, const EdSceneZone *z) {
    uint64_t h = kly_hash_u64(z->key ^ ((uint64_t)z->revision << 32));
    h = kly_hash_bytes(&scene->boxes.data[z->first_box], sizeof(EdSceneBox) * z->box_count, h);
    return h;
}

static KlyVec4 rgba_v4(uint32_t c) {
    return kly_v4((float)(c >> 24) / 255.0f, (float)((c >> 16) & 0xff) / 255.0f, (float)((c >> 8) & 0xff) / 255.0f,
                  (float)(c & 0xff) / 255.0f);
}

static KlyRenderZone *cook_zone(EdSceneGpu *s, const EdScene *scene, const EdSceneZone *z) {
    if (!z->box_count) return NULL;
    KlyCookMesh mesh = { .mesh_id = 0xed17cbe, .data = { .positions = s->pos, .normals = s->nrm, .uvs = s->uv,
                                                         .vertex_count = 24, .indices = s->idx, .index_count = 36 } };
    KlyCookInstance *inst = KLY_NEW_ARRAY(KlyCookInstance, z->box_count);
    KlyVec(uint32_t) colors = { 0 };
    KlyVec(KlyMaterialDesc) mats = { 0 };
    KlySubmesh *subs = KLY_NEW_ARRAY(KlySubmesh, 1);
    KlyVec(KlyCookMesh) meshes = { 0 };
    /* One mesh entry per colour (same geometry, different material), so
     * instances of one colour batch together. */
    for (uint32_t i = 0; i < z->box_count; i++) {
        const EdSceneBox *b = &scene->boxes.data[z->first_box + i];
        uint32_t m = 0;
        while (m < colors.len && colors.data[m] != b->color) m++;
        if (m == colors.len) {
            kly_vec_push(&colors, b->color);
            kly_vec_push(&mats, (KlyMaterialDesc){ .base_color = rgba_v4(b->color), .roughness = 0.8f,
                                                   .base_color_texture = KLY_BINDLESS_NONE });
        }
        inst[i] = (KlyCookInstance){ .mesh = m, .transform = b->model, .entity_guid = i + 1 };
    }
    KlySubmesh *msubs = KLY_NEW_ARRAY(KlySubmesh, colors.len);
    for (uint32_t m = 0; m < colors.len; m++) {
        msubs[m] = (KlySubmesh){ 0, 36, m };
        KlyCookMesh cm = mesh;
        cm.mesh_id = 0xed17cbe + m;
        cm.data.submeshes = &msubs[m];
        cm.data.submesh_count = 1;
        kly_vec_push(&meshes, cm);
    }
    KlyZoneBatch batch;
    KlyRenderZone *rz = NULL;
    if (kly_zone_cook(&(KlyZoneCookDesc){ .meshes = meshes.data, .mesh_count = meshes.len, .instances = inst,
                                         .instance_count = z->box_count, .materials = mats.data,
                                         .material_count = mats.len, .instancing_threshold = 1 },
                      &batch)) {
        rz = kly_renderer_zone_create(s->renderer, &batch, mats.data, mats.len);
        kly_zone_batch_free(&batch);
    }
    kly_free(inst);
    kly_free(subs);
    kly_free(msubs);
    kly_vec_free(&colors);
    kly_vec_free(&mats);
    kly_vec_free(&meshes);
    return rz;
}

uint32_t ed_scene_gpu_add(EdSceneGpu *s, KlyRenderGraph *g, const EdScene *scene) {
    if (!s || !s->renderer || !scene->width || !scene->height) return 0;
    kly_vec_foreach(CachedZone, c, &s->zones) c->used = false;
    KlyViewZone vz[KLY_RENDER_MAX_VIEW_ZONES];
    uint32_t nvz = 0;
    for (uint32_t i = 0; i < scene->zones.len && nvz < KLY_RENDER_MAX_VIEW_ZONES; i++) {
        const EdSceneZone *z = &scene->zones.data[i];
        uint64_t h = boxes_hash(scene, z);
        CachedZone *c = NULL;
        kly_vec_foreach(CachedZone, it, &s->zones) if (it->key == z->key) c = it;
        if (!c) {
            kly_vec_push(&s->zones, (CachedZone){ .key = z->key });
            c = &kly_vec_last(&s->zones);
        }
        if (c->hash != h || (!c->zone && z->box_count)) {
            if (c->zone) kly_renderer_zone_destroy(s->renderer, c->zone);
            c->zone = cook_zone(s, scene, z);
            c->hash = h;
        }
        c->used = true;
        if (c->zone) vz[nvz++] = (KlyViewZone){ c->zone, kly_v3_sub(z->offset, scene->cam_pos) };
    }
    /* Drop zones no longer resident. */
    for (uint32_t i = 0; i < s->zones.len;) {
        if (!s->zones.data[i].used) {
            if (s->zones.data[i].zone) kly_renderer_zone_destroy(s->renderer, s->zones.data[i].zone);
            kly_vec_swap_remove(&s->zones, i);
        } else {
            i++;
        }
    }
    KlyMat4 view = scene->view;
    /* camera-relative: drop the translation */
    view.m[12] = view.m[13] = view.m[14] = 0.0f;
    KlyVec4 clear = rgba_v4(scene->clear);
    KlyRenderView rv = {
        .view = view, .proj = scene->proj, .width = scene->width, .height = scene->height,
        .clear_color = clear, .sun_direction = kly_v3_norm(kly_v3(0.35f, 1.0f, 0.55f)),
        .sun_color = kly_v3(0.75f, 0.75f, 0.72f), .ambient = kly_v3(0.3f, 0.3f, 0.33f),
        .zones = vz, .zone_count = nvz, .cull_flags = KLY_CULL_FRUSTUM,
    };
    KlyViewOutputs vo = kly_render_add_view(g, s->renderer, &rv, "editor/scene");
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

/* ---- offscreen scene rendering (the play-mode child) ---- */

struct EdOffscreen {
    KlyRhi *rhi;
    EdSceneGpu *scene;
    KlyRenderGraph *graph;
    KlyBuffer readback;
    uint64_t readback_size;
};

typedef struct CopyOut {
    KlyRgTexture src;
    KlyRgBuffer dst;
} CopyOut;

static void exec_copy_out(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyOut *c = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, c->src), 0, 0, kly_rg_get_buffer(ctx, c->dst), 0);
}

EdOffscreen *ed_offscreen_create(void) {
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "klyto-play" });
    if (!rhi) return NULL;
    EdOffscreen *o = KLY_NEW(EdOffscreen);
    o->rhi = rhi;
    o->scene = ed_scene_gpu_create(rhi);
    o->graph = kly_rg_create(rhi);
    return o;
}

void ed_offscreen_destroy(EdOffscreen *o) {
    if (!o) return;
    kly_rhi_wait_idle(o->rhi);
    if (o->readback.id) kly_rhi_buffer_destroy(o->rhi, o->readback);
    kly_rg_destroy(o->graph);
    ed_scene_gpu_destroy(o->scene);
    kly_rhi_destroy(o->rhi);
    kly_free(o);
}

bool ed_offscreen_render(EdOffscreen *o, const EdScene *scene, uint8_t *rgba) {
    uint64_t need = (uint64_t)scene->width * scene->height * 4;
    if (!need) return false;
    if (o->readback_size < need) {
        if (o->readback.id) kly_rhi_buffer_destroy(o->rhi, o->readback);
        o->readback = kly_rhi_buffer_create(o->rhi, &(KlyBufferDesc){ .size = need, .memory = KLY_MEMORY_READBACK, .name = "play.frame" });
        o->readback_size = need;
    }
    kly_rhi_frame_begin(o->rhi);
    kly_rg_reset(o->graph);
    KlyRgTexture color = { ed_scene_gpu_add(o->scene, o->graph, scene) };
    KlySyncPoint sp = { 0 };
    if (color.id) {
        CopyOut c = { color, kly_rg_import_buffer(o->graph, "play/readback", o->readback, need, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
        KlyRgPass p = kly_rg_add_pass(o->graph, "play/readback", KLY_QUEUE_GRAPHICS, exec_copy_out, &c, sizeof c);
        kly_rg_use_texture(o->graph, p, color, KLY_RHI_ACCESS_TRANSFER_READ);
        kly_rg_use_buffer(o->graph, p, c.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
        sp = kly_rg_execute(o->graph);
    }
    kly_rhi_frame_end(o->rhi);
    if (!sp.value) return false;
    kly_rhi_sync_wait(o->rhi, sp);
    memcpy(rgba, kly_rhi_buffer_map(o->rhi, o->readback), need);
    return true;
}
