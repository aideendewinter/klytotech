/* Renderer data from cooked assets (see render_assets.h): the model
 * library, instance lists -> zone batches and HLOD bakes with material
 * tables (CPU), and uploads with GUID-keyed textures (main thread). */
#include "kly/render_assets.h"

#include "render_internal.h"

typedef struct SceneModel {
    uint64_t guid;
    KlyMappedFile file;
    KlyModelView view;
} SceneModel;

struct KlySceneAssets {
    KlyAssetDb *db;
    KlyVec(SceneModel) models;
    KlyMap index; /* guid -> index + 1 */
};

enum { TEX_BASE, TEX_NORMAL, TEX_MR, TEX_EMISSIVE, TEX_OCCLUSION, TEX_COUNT };

/* A material with its textures as asset GUIDs (resolved at upload). */
typedef struct SceneMaterial {
    KlyMaterialDesc desc;
    uint64_t tex[TEX_COUNT];
} SceneMaterial;

struct KlySceneBatch {
    KlyZoneBatch batch;
    SceneMaterial *mats;
    uint32_t mat_count;
};

struct KlySceneHlod {
    KlyHlodMesh mesh;
    SceneMaterial *mats;
    uint32_t mat_count;
};

/* ---- library ---- */

/* Maps models cooked since the last call and remaps recooked ones (their
 * cook key changed): the hot-reload hook. Zones already uploaded keep their
 * own GPU copy, so dropping an old mapping never affects what is drawn. */
static uint32_t map_new_models(KlySceneAssets *a) {
    if (!a->db) return 0;
    uint32_t changed = 0;
    for (uint32_t i = 0, n = kly_assets_count(a->db); i < n; ++i) {
        KlyAssetInfo info;
        if (!kly_assets_at(a->db, i, &info) || info.type != KLY_ASSET_MODEL) continue;
        uint64_t have = kly_map_get_or(&a->index, info.ref, 0);
        if (have && a->models.data[have - 1].view.header->cook_key == info.cook_key) continue;
        SceneModel m = { .guid = info.ref };
        if (!kly_assets_map(a->db, info.ref, &m.file)) continue;
        if (!kly_cooked_model_view(m.file.data, m.file.size, &m.view)) {
            kly_cooked_unmap(&m.file);
            continue;
        }
        if (have) {
            kly_cooked_unmap(&a->models.data[have - 1].file);
            a->models.data[have - 1] = m;
        } else {
            kly_vec_push(&a->models, m);
            kly_map_set(&a->index, m.guid, a->models.len);
        }
        changed++;
    }
    return changed;
}

KlySceneAssets *kly_scene_assets_create(KlyAssetDb *db) {
    KlySceneAssets *a = KLY_NEW(KlySceneAssets);
    a->db = db;
    map_new_models(a);
    return a;
}

void kly_scene_assets_destroy(KlySceneAssets *a) {
    if (!a) return;
    kly_vec_foreach(SceneModel, m, &a->models) kly_cooked_unmap(&m->file);
    kly_vec_free(&a->models);
    kly_map_free(&a->index);
    kly_free(a);
}

uint32_t kly_scene_assets_refresh(KlySceneAssets *a) { return map_new_models(a); }

static const SceneModel *model(const KlySceneAssets *a, uint64_t guid) {
    uint64_t i = kly_map_get_or(&a->index, guid, 0);
    return i ? &a->models.data[i - 1] : NULL;
}

bool kly_scene_assets_has_model(const KlySceneAssets *a, uint64_t guid) { return a && model(a, guid) != NULL; }
uint32_t kly_scene_assets_model_count(const KlySceneAssets *a) { return a ? a->models.len : 0; }

bool kly_scene_assets_mesh_bounds(const KlySceneAssets *a, uint64_t guid, uint32_t mesh, KlyAabb *out) {
    const SceneModel *m = a ? model(a, guid) : NULL;
    if (!m || mesh >= m->view.mesh_count) return false;
    const KlyCookedMesh *cm = &m->view.meshes[mesh];
    KlyAabb b = kly_aabb_empty();
    for (uint32_t s = cm->first_submesh; s < cm->first_submesh + cm->submesh_count && s < m->view.submesh_count; ++s) {
        const KlyCookedSubmesh *sm = &m->view.submeshes[s];
        if (sm->flags & KLY_SUBMESH_PORTAL) continue;
        kly_aabb_expand(&b, kly_v3(sm->aabb_min[0], sm->aabb_min[1], sm->aabb_min[2]));
        kly_aabb_expand(&b, kly_v3(sm->aabb_max[0], sm->aabb_max[1], sm->aabb_max[2]));
    }
    if (b.min.x > b.max.x) return false;
    *out = b;
    return true;
}

/* ---- materials ---- */

typedef struct MatTable {
    KlyVec(SceneMaterial) mats;
    KlyVec(uint64_t) keys; /* (model guid, material index) hashed; parallel to mats */
} MatTable;

static SceneMaterial scene_material(const SceneModel *m, int32_t index) {
    SceneMaterial s = { .desc = { .base_color = { 0.8f, 0.8f, 0.8f, 1.0f }, .roughness = 0.8f,
                                  .base_color_texture = KLY_BINDLESS_NONE } };
    if (!m || index < 0 || (uint32_t)index >= m->view.material_count) return s;
    const KlyCookedMaterial *cm = &m->view.materials[index];
    KlyMaterialDesc *d = &s.desc;
    d->base_color = kly_v4(cm->base_color[0], cm->base_color[1], cm->base_color[2], cm->base_color[3]);
    d->roughness = cm->roughness;
    d->metallic = cm->metallic;
    d->emissive = kly_v3(cm->emissive[0], cm->emissive[1], cm->emissive[2]);
    if (cm->flags & KLY_MATERIAL_DOUBLE_SIDED) d->flags |= KLY_RENDER_MATERIAL_DOUBLE_SIDED;
    if (cm->flags & KLY_MATERIAL_UNLIT) d->flags |= KLY_RENDER_MATERIAL_UNLIT;
    if (cm->alpha_mode == KLY_ALPHA_MASK) {
        d->flags |= KLY_RENDER_MATERIAL_ALPHA_MASK;
        d->alpha_cutoff = cm->alpha_cutoff;
    } else if (cm->alpha_mode == KLY_ALPHA_BLEND) {
        d->flags |= KLY_RENDER_MATERIAL_ALPHA_BLEND;
    }
    d->normal_scale = cm->normal_tex.scale;
    d->occlusion_strength = cm->occlusion_tex.scale;
    s.tex[TEX_BASE] = cm->base_color_tex.image_guid;
    s.tex[TEX_NORMAL] = cm->normal_tex.image_guid;
    s.tex[TEX_MR] = cm->metallic_roughness_tex.image_guid;
    s.tex[TEX_EMISSIVE] = cm->emissive_tex.image_guid;
    s.tex[TEX_OCCLUSION] = cm->occlusion_tex.image_guid;
    /* glTF: emissive textures multiply the factor; a texture with a zero
     * factor would stay black, which is never what was meant */
    if (s.tex[TEX_EMISSIVE] && kly_v3_len2(d->emissive) == 0) d->emissive = kly_v3(1, 1, 1);
    return s;
}

static uint32_t material(MatTable *t, const SceneModel *m, int32_t index) {
    uint64_t key = kly_hash_combine(m ? m->guid : 0, (uint64_t)(int64_t)index);
    for (uint32_t i = 0; i < t->keys.len; ++i)
        if (t->keys.data[i] == key) return i;
    kly_vec_push(&t->mats, scene_material(m, index));
    kly_vec_push(&t->keys, key);
    return t->mats.len - 1;
}

/* ---- meshes ---- */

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

static bool mesh_arrays(const SceneModel *m, uint32_t mesh, MatTable *mt, MeshArrays *a) {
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
        for (uint32_t i = 0; i < sm->index_count && sm->first_index + i < v->index_count; ++i) {
            uint32_t ix = v->indices[sm->first_index + i];
            if (ix >= sm->vertex_count) ix = 0; /* malformed: keep the cook's range checks happy */
            kly_vec_push(&a->idx, ix + base);
        }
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

static void mesh_set_build(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count, MeshSet *ms) {
    memset(ms, 0, sizeof *ms);
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t key = kly_hash_combine(inst[i].model, inst[i].mesh);
        uint32_t found = UINT32_MAX;
        for (uint32_t k = 0; k < ms->keys.len && found == UINT32_MAX; ++k)
            if (ms->keys.data[k] == key) found = k;
        if (found == UINT32_MAX) {
            MeshArrays ar = { 0 };
            const SceneModel *m = a ? model(a, inst[i].model) : NULL;
            if (m && mesh_arrays(m, inst[i].mesh, &ms->mt, &ar)) {
                kly_vec_push(&ms->arrays, ar);
                kly_vec_push(&ms->keys, key);
                found = ms->arrays.len - 1;
            } else {
                arrays_free(&ar);
            }
        }
        kly_vec_push(&ms->of_instance, found);
    }
}

static void mesh_set_free(MeshSet *ms) {
    kly_vec_foreach(MeshArrays, ar, &ms->arrays) arrays_free(ar);
    kly_vec_free(&ms->arrays);
    kly_vec_free(&ms->keys);
    kly_vec_free(&ms->of_instance);
    kly_vec_free(&ms->mt.keys);
    kly_vec_free(&ms->mt.mats);
}

static SceneMaterial *take_mats(MatTable *mt, uint32_t *count) {
    *count = mt->mats.len;
    SceneMaterial *m = mt->mats.data;
    memset(&mt->mats, 0, sizeof mt->mats);
    return m;
}

static KlyMaterialDesc *plain_descs(const SceneMaterial *m, uint32_t n) {
    KlyMaterialDesc *d = KLY_NEW_ARRAY(KlyMaterialDesc, n ? n : 1);
    for (uint32_t i = 0; i < n; i++) d[i] = m[i].desc;
    return d;
}

/* ---- batches ---- */

KlySceneBatch *kly_scene_cook(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count) {
    MeshSet ms;
    mesh_set_build(a, inst, count, &ms);
    KlyVec(KlyCookMesh) meshes = { 0 };
    KlyVec(KlyCookInstance) ci = { 0 };
    for (uint32_t i = 0; i < ms.arrays.len; ++i)
        kly_vec_push(&meshes, ((KlyCookMesh){ ms.keys.data[i], arrays_view(&ms.arrays.data[i]) }));
    for (uint32_t i = 0; i < count; ++i)
        if (ms.of_instance.data[i] != UINT32_MAX)
            kly_vec_push(&ci, ((KlyCookInstance){ ms.of_instance.data[i], inst[i].transform, inst[i].entity_guid }));
    KlySceneBatch *b = NULL;
    if (ci.len) {
        b = KLY_NEW(KlySceneBatch);
        KlyMaterialDesc *descs = plain_descs(ms.mt.mats.data, ms.mt.mats.len);
        KlyZoneCookDesc d = { .meshes = meshes.data, .mesh_count = meshes.len, .instances = ci.data,
                              .instance_count = ci.len, .materials = descs, .material_count = ms.mt.mats.len };
        if (!kly_zone_cook(&d, &b->batch)) {
            kly_free(b);
            b = NULL;
        } else {
            b->mats = take_mats(&ms.mt, &b->mat_count);
        }
        kly_free(descs);
    }
    kly_vec_free(&meshes);
    kly_vec_free(&ci);
    mesh_set_free(&ms);
    return b;
}

const KlyZoneBatch *kly_scene_batch_geometry(const KlySceneBatch *b) { return b ? &b->batch : NULL; }

uint32_t kly_scene_batch_texture_count(const KlySceneBatch *b) {
    uint32_t n = 0;
    for (uint32_t m = 0; b && m < b->mat_count; m++)
        for (int t = 0; t < TEX_COUNT; t++) n += b->mats[m].tex[t] != 0;
    return n;
}

size_t kly_scene_batch_bytes(const KlySceneBatch *b) { return b ? b->batch.blob_size + sizeof(SceneMaterial) * b->mat_count : 0; }

void kly_scene_batch_free(KlySceneBatch *b) {
    if (!b) return;
    kly_zone_batch_free(&b->batch);
    kly_free(b->mats);
    kly_free(b);
}

/* ---- HLOD ---- */

KlySceneHlod *kly_scene_hlod_bake(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count) {
    return kly_scene_hlod_bake_parts(a, inst, count, NULL, 0);
}

KlySceneHlod *kly_scene_hlod_bake_parts(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count,
                                        const KlySceneMeshPart *parts, uint32_t part_count) {
    MeshSet ms;
    mesh_set_build(a, inst, count, &ms);
    KlyVec(KlyHlodSource) src = { 0 };
    for (uint32_t i = 0; i < count; ++i)
        if (ms.of_instance.data[i] != UINT32_MAX)
            kly_vec_push(&src, ((KlyHlodSource){ arrays_view(&ms.arrays.data[ms.of_instance.data[i]]), inst[i].transform }));
    /* each part gets a flat material of its colour */
    KlySubmesh *subs = KLY_NEW_ARRAY(KlySubmesh, part_count ? part_count : 1);
    for (uint32_t i = 0; i < part_count; ++i) {
        const KlySceneMeshPart *p = &parts[i];
        if (!p->index_count) continue;
        SceneMaterial m = { .desc = { .base_color = p->color, .roughness = 0.9f, .base_color_texture = KLY_BINDLESS_NONE } };
        kly_vec_push(&ms.mt.mats, m);
        kly_vec_push(&ms.mt.keys, kly_hash_combine(0x7061727473ull, i)); /* "parts" */
        subs[i] = (KlySubmesh){ 0, p->index_count, ms.mt.mats.len - 1 };
        KlyMeshData md = { .positions = p->positions, .normals = p->normals, .uvs = p->uvs, .vertex_count = p->vertex_count,
                           .indices = p->indices, .index_count = p->index_count, .submeshes = &subs[i], .submesh_count = 1 };
        kly_vec_push(&src, ((KlyHlodSource){ md, kly_mat4_identity() }));
    }
    KlySceneHlod *h = NULL;
    if (src.len) {
        h = KLY_NEW(KlySceneHlod);
        if (!kly_hlod_bake(&(KlyHlodDesc){ .sources = src.data, .source_count = src.len }, &h->mesh)) {
            kly_free(h);
            h = NULL;
        } else {
            h->mats = take_mats(&ms.mt, &h->mat_count);
        }
    }
    kly_free(subs);
    kly_vec_free(&src);
    mesh_set_free(&ms);
    return h;
}

KlySceneHlod *kly_scene_hlod_bake_parent(KlySceneHlod *const *children, const KlyVec3 *offsets, uint32_t count) {
    /* Children move into the parent's space and share one material table. */
    KlyHlodMesh *moved = KLY_NEW_ARRAY(KlyHlodMesh, count ? count : 1);
    KlyVec(SceneMaterial) mats = { 0 };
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
    KlySceneHlod *h = KLY_NEW(KlySceneHlod);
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

KlySceneBatch *kly_scene_hlod_batch(const KlySceneHlod *m) {
    if (!m || !m->mesh.index_count) return NULL;
    KlyCookMesh cm = { kly_hlod_mesh_hash(&m->mesh), kly_hlod_mesh_view(&m->mesh) };
    KlyCookInstance ci = { 0, kly_mat4_identity(), 0 };
    KlySceneBatch *b = KLY_NEW(KlySceneBatch);
    KlyMaterialDesc *descs = plain_descs(m->mats, m->mat_count);
    bool ok = kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &ci, .instance_count = 1,
                                                .materials = descs, .material_count = m->mat_count }, &b->batch);
    kly_free(descs);
    if (!ok) {
        kly_free(b);
        return NULL;
    }
    b->mat_count = m->mat_count;
    b->mats = KLY_NEW_ARRAY(SceneMaterial, m->mat_count ? m->mat_count : 1);
    if (m->mat_count) memcpy(b->mats, m->mats, m->mat_count * sizeof *b->mats);
    return b;
}

float kly_scene_hlod_error(const KlySceneHlod *m) { return m ? m->mesh.error : 0; }

void kly_scene_hlod_free(KlySceneHlod *m) {
    if (!m) return;
    kly_hlod_mesh_free(&m->mesh);
    kly_free(m->mats);
    kly_free(m);
}

/* ---- upload ---- */

static KlyFormat texture_format(uint32_t pf, bool linear) {
    switch ((KlyPixelFormat)pf) {
    case KLY_PIXEL_RGBA8_UNORM:
    case KLY_PIXEL_RGBA8_SRGB: return linear ? KLY_FORMAT_RGBA8_UNORM : KLY_FORMAT_RGBA8_SRGB;
    case KLY_PIXEL_RGBA16_FLOAT: return KLY_FORMAT_RGBA16_FLOAT;
    case KLY_PIXEL_RGBA32_FLOAT: return KLY_FORMAT_RGBA32_FLOAT;
    case KLY_PIXEL_BC1_UNORM:
    case KLY_PIXEL_BC1_SRGB: return linear ? KLY_FORMAT_BC1_RGBA_UNORM : KLY_FORMAT_BC1_RGBA_SRGB;
    case KLY_PIXEL_BC3_UNORM:
    case KLY_PIXEL_BC3_SRGB: return linear ? KLY_FORMAT_BC3_UNORM : KLY_FORMAT_BC3_SRGB;
    case KLY_PIXEL_BC4_UNORM: return KLY_FORMAT_BC4_UNORM;
    case KLY_PIXEL_BC5_UNORM: return KLY_FORMAT_BC5_UNORM;
    case KLY_PIXEL_BC6H_UFLOAT: return KLY_FORMAT_BC6H_UFLOAT;
    case KLY_PIXEL_BC7_UNORM:
    case KLY_PIXEL_BC7_SRGB: return linear ? KLY_FORMAT_BC7_UNORM : KLY_FORMAT_BC7_SRGB;
    default: return KLY_FORMAT_UNDEFINED;
    }
}

/* One reference to the texture of image `guid` used as colour or data;
 * the key is recorded in refs for the zone to release. */
typedef KlyVec(uint64_t) U64Vec;

static uint32_t texture_ref(KlySceneAssets *a, KlyRenderer *r, uint64_t guid, bool linear, U64Vec *refs) {
    if (!guid) return KLY_BINDLESS_NONE;
    /* Keyed by the cook too: a recooked image is a new texture, while zones
     * cooked before keep (and eventually release) the old one. */
    KlyAssetInfo info;
    uint64_t cook = a->db && kly_assets_info(a->db, guid, &info) ? info.cook_key : 0;
    uint64_t key = kly_hash_combine(kly_hash_combine(guid, cook), linear ? 0x6c696e656172ull : 0x73726762ull);
    uint32_t idx = KLY_BINDLESS_NONE;
    if (kly_renderer_texture_find(r, key) != KLY_BINDLESS_NONE) {
        idx = kly_renderer_texture_acquire(r, key, NULL);
    } else if (a->db) {
        KlyMappedFile f;
        if (!kly_assets_map(a->db, guid, &f)) return KLY_BINDLESS_NONE;
        KlyImageView iv;
        if (kly_cooked_image_view(f.data, f.size, &iv)) {
            KlyTextureMip mips[16];
            uint32_t n = KLY_MIN(iv.info->mip_count, 16u);
            for (uint32_t m = 0; m < n; m++) mips[m] = (KlyTextureMip){ iv.pixels + iv.mips[m].offset, iv.mips[m].size };
            KlyRenderTextureDesc d = { .format = texture_format(iv.info->format, linear), .width = iv.info->width,
                                       .height = iv.info->height, .mip_count = n, .mips = mips, .name = "material texture" };
            if (d.format != KLY_FORMAT_UNDEFINED) idx = kly_renderer_texture_acquire(r, key, &d);
        }
        kly_cooked_unmap(&f);
    }
    if (idx != KLY_BINDLESS_NONE) kly_vec_push(refs, key);
    return idx;
}

KlyRenderZone *kly_scene_upload(KlySceneAssets *a, KlyRenderer *r, const KlySceneBatch *b) {
    if (!a || !r || !b) return NULL;
    U64Vec refs = { 0 };
    KlyMaterialDesc *descs = KLY_NEW_ARRAY(KlyMaterialDesc, b->mat_count ? b->mat_count : 1);
    for (uint32_t i = 0; i < b->mat_count; i++) {
        const SceneMaterial *sm = &b->mats[i];
        KlyMaterialDesc *d = &descs[i];
        *d = sm->desc;
        d->base_color_texture = texture_ref(a, r, sm->tex[TEX_BASE], false, &refs);
        static const uint32_t bits[TEX_COUNT] = { 0, KLY_MATERIAL_TEX_NORMAL, KLY_MATERIAL_TEX_METAL_ROUGH,
                                                  KLY_MATERIAL_TEX_EMISSIVE, KLY_MATERIAL_TEX_OCCLUSION };
        uint32_t *slots[TEX_COUNT] = { NULL, &d->normal_texture, &d->metal_rough_texture, &d->emissive_texture,
                                       &d->occlusion_texture };
        for (int t = TEX_NORMAL; t < TEX_COUNT; t++) {
            uint32_t idx = texture_ref(a, r, sm->tex[t], t != TEX_EMISSIVE, &refs);
            if (idx == KLY_BINDLESS_NONE) continue;
            *slots[t] = idx;
            d->texture_mask |= bits[t];
        }
    }
    KlyRenderZone *z = kly_renderer_zone_create(r, &b->batch, descs, b->mat_count);
    if (z) kly_renderer_zone_adopt_textures(z, refs.data, refs.len);
    else kly_vec_foreach(uint64_t, k, &refs) kly_renderer_texture_release(r, *k);
    kly_vec_free(&refs);
    kly_free(descs);
    return z;
}
