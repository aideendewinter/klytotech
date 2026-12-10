/* Renderer data from cooked assets (see render_assets.h): the model
 * library, instance lists -> zone batches and HLOD bakes with material
 * tables (CPU), and uploads with GUID-keyed textures (main thread). */
#include "kly/render_assets.h"

#include "render_internal.h"
#include "kly/thread.h"

#include <stdatomic.h>
#include <stdio.h>

/* A shader graph's compiled data and a material file, by asset GUID. */
typedef struct SceneShader {
    uint64_t guid, cook_key;
    KlyMaterialShaderData data;
    bool overridden; /* set by the editor; kept until the next recook */
} SceneShader;

typedef struct SceneMatFile {
    uint64_t guid, cook_key;
    KlyMaterialFile file;
    bool overridden;
} SceneMatFile;

/* A mapped cooked file shared by the snapshots that list it. */
typedef struct SceneFile {
    _Atomic uint32_t refs;
    KlyMappedFile file;
} SceneFile;

typedef struct SceneModel {
    uint64_t guid;
    SceneFile *file;
    KlyModelView view;
} SceneModel;

typedef struct SceneImage {
    uint64_t guid, cook_key;
    SceneFile *file;
} SceneImage;

/* A shader-graph material as cooks see it: its table entry's material
 * (the graph's fallback factors and pipeline flags), resolved when the set
 * is built. */
typedef struct SceneSetMat {
    uint64_t guid;
    KlyMaterialDesc desc;
} SceneSetMat;

/* What cooks and bakes read on job threads: the mapped models, cooked
 * images and shader-graph materials (.kmat files with their graphs'
 * fallbacks). Immutable once published; a refresh that changes anything
 * publishes a new set, and a job keeps the set it started with (and the
 * mappings in it) alive until it is done, so a recook or a refresh during
 * a bake never pulls data from under it. */
typedef struct SceneSet {
    _Atomic uint32_t refs;
    KlyVec(SceneModel) models;
    KlyMap index;       /* guid -> index + 1 */
    KlyVec(SceneImage) images;
    KlyMap image_index; /* guid -> index + 1 */
    KlyVec(SceneSetMat) mats;
    KlyMap mat_index;   /* guid -> index + 1 */
} SceneSet;

struct KlySceneAssets {
    KlyAssetDb *db;
    SceneSet *set;      /* current; replaced by refresh (main thread) */
    KlyMutex set_lock;  /* guards the pointer swap against job acquires */
    /* Main thread only: cooks read the set's copy (SceneSet.mats). */
    KlyVec(SceneShader) shaders;
    KlyVec(SceneMatFile) matfiles;
    uint64_t mat_gen;
};

enum { TEX_BASE, TEX_NORMAL, TEX_MR, TEX_EMISSIVE, TEX_OCCLUSION, TEX_COUNT };

/* A material with its textures as asset GUIDs (resolved at upload). */
typedef struct SceneMaterial {
    KlyMaterialDesc desc;
    uint64_t tex[TEX_COUNT];
    uint8_t uv_set[TEX_COUNT]; /* the UV set each texture maps with (glTF texCoord) */
    uint64_t material; /* shader-graph material (.kmat GUID), 0 = desc as is */
} SceneMaterial;

/* A baked material atlas and the texture keys its material refers to
 * (base colour, normal, ORM): images that live in memory, not in the
 * asset database. */
typedef struct SceneAtlas {
    KlyHlodAtlas atlas;
    uint64_t keys[4]; /* base, normal, ORM, emission (0 = none) */
} SceneAtlas;

struct KlySceneBatch {
    KlyZoneBatch batch;
    SceneMaterial *mats;
    uint32_t mat_count;
    SceneAtlas atlas; /* HLOD batches with a baked atlas (size 0 = none) */
};

struct KlySceneHlod {
    KlyHlodMesh mesh;
    SceneMaterial *mats;
    uint32_t mat_count;
    SceneAtlas atlas;
    uint64_t hash; /* kly_scene_hlod_hash, once (a node never changes) */
};

#define HLOD_ATLAS_SIZE 512u
#define ATLAS_SOURCE_PX 256u /* source textures are sampled at about this size */

/* ---- library ---- */

/* Maps models cooked since the last call and remaps recooked ones (their
 * cook key changed): the hot-reload hook. Zones already uploaded keep their
 * own GPU copy, so dropping an old mapping never affects what is drawn. */
static SceneFile *file_ref(SceneFile *f) {
    atomic_fetch_add(&f->refs, 1);
    return f;
}

static void file_release(SceneFile *f) {
    if (!f || atomic_fetch_sub(&f->refs, 1) != 1) return;
    kly_cooked_unmap(&f->file);
    kly_free(f);
}

static SceneSet *set_new(const SceneSet *from) {
    SceneSet *s = KLY_NEW(SceneSet);
    atomic_init(&s->refs, 1);
    if (!from) return s;
    kly_vec_foreach(const SceneModel, m, &from->models) {
        SceneModel c = *m;
        file_ref(c.file);
        kly_vec_push(&s->models, c);
        kly_map_set(&s->index, c.guid, s->models.len);
    }
    kly_vec_foreach(const SceneImage, im, &from->images) {
        SceneImage c = *im;
        file_ref(c.file);
        kly_vec_push(&s->images, c);
        kly_map_set(&s->image_index, c.guid, s->images.len);
    }
    kly_vec_foreach(const SceneSetMat, m, &from->mats) {
        kly_vec_push(&s->mats, *m);
        kly_map_set(&s->mat_index, m->guid, s->mats.len);
    }
    return s;
}

static void set_release(const SceneSet *cs) {
    SceneSet *s = (SceneSet *)cs;
    if (!s || atomic_fetch_sub(&s->refs, 1) != 1) return;
    kly_vec_foreach(SceneModel, m, &s->models) file_release(m->file);
    kly_vec_foreach(SceneImage, im, &s->images) file_release(im->file);
    kly_vec_free(&s->models);
    kly_map_free(&s->index);
    kly_vec_free(&s->images);
    kly_map_free(&s->image_index);
    kly_vec_free(&s->mats);
    kly_map_free(&s->mat_index);
    kly_free(s);
}

/* The current set, kept alive for the caller (any thread). */
static const SceneSet *set_acquire(const KlySceneAssets *a) {
    if (!a) return NULL;
    KlySceneAssets *m = (KlySceneAssets *)a;
    kly_mutex_lock(&m->set_lock);
    SceneSet *s = m->set;
    if (s) atomic_fetch_add(&s->refs, 1);
    kly_mutex_unlock(&m->set_lock);
    return s;
}

static SceneFile *map_file(KlyAssetDb *db, uint64_t ref) {
    SceneFile *f = KLY_NEW(SceneFile);
    if (!kly_assets_map(db, ref, &f->file)) {
        kly_free(f);
        return NULL;
    }
    atomic_init(&f->refs, 1);
    return f;
}

/* Maps a cooked image whose cook changed into the set being built. */
static bool note_image(KlySceneAssets *a, SceneSet *s, const KlyAssetInfo *info) {
    if (info->cook_state != KLY_COOK_READY || !info->cook_key) return false;
    uint64_t at = kly_map_get_or(&s->image_index, info->ref, 0);
    if (at && s->images.data[at - 1].cook_key == info->cook_key) return false;
    SceneFile *f = map_file(a->db, info->ref);
    if (!f) return false;
    if (at) {
        file_release(s->images.data[at - 1].file);
        s->images.data[at - 1].file = f;
        s->images.data[at - 1].cook_key = info->cook_key;
    } else {
        kly_vec_push(&s->images, ((SceneImage){ info->ref, info->cook_key, f }));
        kly_map_set(&s->image_index, info->ref, s->images.len);
    }
    return true;
}

static SceneShader *find_shader(const KlySceneAssets *a, uint64_t guid) {
    kly_vec_foreach(SceneShader, s, &((KlySceneAssets *)a)->shaders) if (s->guid == guid) return s;
    return NULL;
}

static SceneMatFile *find_matfile(const KlySceneAssets *a, uint64_t guid) {
    kly_vec_foreach(SceneMatFile, m, &((KlySceneAssets *)a)->matfiles) if (m->guid == guid) return m;
    return NULL;
}

/* A cooked shader graph or material file, (re)read when its cook changed. */
static bool map_material_asset(KlySceneAssets *a, const KlyAssetInfo *info, bool shader) {
    if (info->cook_state != KLY_COOK_READY || !info->cook_key) return false;
    if (shader) {
        SceneShader *s = find_shader(a, info->ref);
        if (s && s->cook_key == info->cook_key) return false;
    } else {
        SceneMatFile *m = find_matfile(a, info->ref);
        if (m && m->cook_key == info->cook_key) return false;
    }
    KlyMappedFile f;
    if (!kly_assets_map(a->db, info->ref, &f)) return false;
    const void *payload;
    size_t size;
    bool ok = false;
    if (shader) {
        KlyMaterialShaderData d;
        if (kly_cooked_data_view(f.data, f.size, KLY_COOKED_SHADER_KIND, &payload, &size) &&
            kly_material_shader_read(payload, size, &d)) {
            SceneShader *s = find_shader(a, info->ref);
            if (!s) {
                s = kly_vec_push_zero(&a->shaders);
                s->guid = info->ref;
            }
            kly_material_shader_free(&s->data);
            s->data = d;
            s->cook_key = info->cook_key;
            s->overridden = false;
            ok = true;
        }
    } else {
        KlyMaterialFile m;
        if (kly_cooked_data_view(f.data, f.size, KLY_COOKED_MATERIAL_KIND, &payload, &size) &&
            kly_material_file_read(&m, (KlyStr){ payload, size }, NULL)) {
            SceneMatFile *e = find_matfile(a, info->ref);
            if (!e) {
                e = kly_vec_push_zero(&a->matfiles);
                e->guid = info->ref;
            }
            kly_material_file_free(&e->file);
            e->file = m;
            e->cook_key = info->cook_key;
            e->overridden = false;
            ok = true;
        } else {
            kly_material_file_free(&m);
        }
    }
    kly_cooked_unmap(&f);
    if (ok) a->mat_gen++;
    return ok;
}

static SceneMaterial graph_material(const KlySceneAssets *a, uint64_t guid);

/* Rebuilds the set's material table from the library's (main thread). */
static void set_fill_mats(const KlySceneAssets *a, SceneSet *s) {
    kly_vec_clear(&s->mats);
    kly_map_clear(&s->mat_index);
    kly_vec_foreach(const SceneMatFile, m, &a->matfiles) {
        kly_vec_push(&s->mats, ((SceneSetMat){ m->guid, graph_material(a, m->guid).desc }));
        kly_map_set(&s->mat_index, m->guid, s->mats.len);
    }
}

static void set_publish(KlySceneAssets *a, SceneSet *s) {
    kly_mutex_lock(&a->set_lock);
    SceneSet *old = a->set;
    a->set = s;
    kly_mutex_unlock(&a->set_lock);
    set_release(old);
}

/* After a live material or shader override: cooks started from now on see it. */
static void publish_mats(KlySceneAssets *a) {
    SceneSet *s = set_new(a->set);
    set_fill_mats(a, s);
    set_publish(a, s);
}

static uint32_t map_new_models(KlySceneAssets *a, bool models) {
    if (!a->db) return 0;
    uint32_t changed = 0, set_changed = 0, mats_changed = 0;
    SceneSet *s = set_new(a->set); /* published only when something changed */
    KlyAssetType graph_type = kly_assets_registered_type("kgraph"), mat_type = kly_assets_registered_type("kmat");
    for (uint32_t i = 0, n = kly_assets_count(a->db); i < n; ++i) {
        KlyAssetInfo info;
        if (!kly_assets_at(a->db, i, &info)) continue;
        if (info.type == KLY_ASSET_IMAGE) set_changed += note_image(a, s, &info);
        if (graph_type != KLY_ASSET_UNKNOWN && info.type == graph_type) mats_changed += map_material_asset(a, &info, true);
        if (mat_type != KLY_ASSET_UNKNOWN && info.type == mat_type) mats_changed += map_material_asset(a, &info, false);
        if (info.type != KLY_ASSET_MODEL || !models) continue;
        uint64_t have = kly_map_get_or(&s->index, info.ref, 0);
        if (have && s->models.data[have - 1].view.header->cook_key == info.cook_key) continue;
        SceneModel m = { .guid = info.ref, .file = map_file(a->db, info.ref) };
        if (!m.file) continue;
        if (!kly_cooked_model_view(m.file->file.data, m.file->file.size, &m.view)) {
            file_release(m.file);
            continue;
        }
        if (have) {
            file_release(s->models.data[have - 1].file);
            s->models.data[have - 1] = m;
        } else {
            kly_vec_push(&s->models, m);
            kly_map_set(&s->index, m.guid, s->models.len);
        }
        changed++;
        set_changed++;
    }
    changed += mats_changed;
    if (mats_changed) set_fill_mats(a, s);
    if (set_changed || mats_changed || !a->set) set_publish(a, s);
    else set_release(s);
    return changed;
}

/* The built-in shapes and their grid image (kly/assets.h): in every set,
 * with or without a database (their bytes are generated, never files). */
static void set_add_builtins(SceneSet *s) {
    for (uint32_t k = KLY_BUILTIN_CUBE; k < KLY_BUILTIN_SHAPE_COUNT; k++) {
        SceneModel m = { .guid = kly_builtin_model((KlyBuiltinShape)k), .file = map_file(NULL, kly_builtin_model((KlyBuiltinShape)k)) };
        if (!m.file) continue;
        if (!kly_cooked_model_view(m.file->file.data, m.file->file.size, &m.view)) {
            file_release(m.file);
            continue;
        }
        kly_vec_push(&s->models, m);
        kly_map_set(&s->index, m.guid, s->models.len);
    }
    KlyAssetInfo info;
    SceneFile *f = kly_assets_info(NULL, KLY_BUILTIN_IMAGE_GRID, &info) ? map_file(NULL, KLY_BUILTIN_IMAGE_GRID) : NULL;
    if (f) {
        kly_vec_push(&s->images, ((SceneImage){ KLY_BUILTIN_IMAGE_GRID, info.cook_key, f }));
        kly_map_set(&s->image_index, KLY_BUILTIN_IMAGE_GRID, s->images.len);
    }
}

KlySceneAssets *kly_scene_assets_create(KlyAssetDb *db) {
    KlySceneAssets *a = KLY_NEW(KlySceneAssets);
    a->db = db;
    kly_mutex_init(&a->set_lock);
    a->set = set_new(NULL);
    set_add_builtins(a->set);
    map_new_models(a, true);
    return a;
}

void kly_scene_assets_destroy(KlySceneAssets *a) {
    if (!a) return;
    set_release(a->set);
    kly_mutex_destroy(&a->set_lock);
    kly_vec_foreach(SceneShader, s, &a->shaders) kly_material_shader_free(&s->data);
    kly_vec_free(&a->shaders);
    kly_vec_foreach(SceneMatFile, m, &a->matfiles) kly_material_file_free(&m->file);
    kly_vec_free(&a->matfiles);
    kly_free(a);
}

uint32_t kly_scene_assets_refresh(KlySceneAssets *a) {
    if (!a) return 0;
    uint32_t n = map_new_models(a, true);
    return n;
}

uint32_t kly_scene_assets_refresh_materials(KlySceneAssets *a) {
    if (!a) return 0;
    uint32_t n = map_new_models(a, false);
    return n;
}

static const SceneModel *set_model(const SceneSet *s, uint64_t guid) {
    uint64_t i = s ? kly_map_get_or(&s->index, guid, 0) : 0;
    return i ? &s->models.data[i - 1] : NULL;
}

/* Main thread: the current set needs no reference. */
static const SceneModel *model(const KlySceneAssets *a, uint64_t guid) { return set_model(a->set, guid); }

bool kly_scene_assets_has_model(const KlySceneAssets *a, uint64_t guid) { return a && model(a, guid) != NULL; }

bool kly_scene_assets_has_material(const KlySceneAssets *a, uint64_t material) {
    return a && material && find_matfile(a, material) != NULL;
}

const KlyMaterialFile *kly_scene_assets_material(const KlySceneAssets *a, uint64_t material) {
    SceneMatFile *m = a ? find_matfile(a, material) : NULL;
    return m ? &m->file : NULL;
}

uint32_t kly_scene_assets_shader_count(const KlySceneAssets *a) { return a ? a->shaders.len : 0; }
uint64_t kly_scene_assets_shader_at(const KlySceneAssets *a, uint32_t i) { return a && i < a->shaders.len ? a->shaders.data[i].guid : 0; }

const KlyMaterialShaderData *kly_scene_assets_shader(const KlySceneAssets *a, uint64_t graph) {
    SceneShader *s = a ? find_shader(a, graph) : NULL;
    return s ? &s->data : NULL;
}

void kly_scene_assets_set_shader(KlySceneAssets *a, uint64_t graph, const KlyMaterialShaderData *d) {
    if (!a || !graph) return;
    SceneShader *s = find_shader(a, graph);
    if (!d) {
        /* back to the cooked data: re-read at the next refresh */
        if (s && s->overridden) s->cook_key = 0, s->overridden = false;
        a->mat_gen++;
        return;
    }
    if (!s) {
        s = kly_vec_push_zero(&a->shaders);
        s->guid = graph;
    }
    KlyMaterialShaderData copy;
    kly_material_shader_copy(&copy, d);
    kly_material_shader_free(&s->data);
    s->data = copy;
    s->overridden = true;
    a->mat_gen++;
    publish_mats(a);
}

void kly_scene_assets_set_material(KlySceneAssets *a, uint64_t material, const KlyMaterialFile *m) {
    if (!a || !material) return;
    SceneMatFile *e = find_matfile(a, material);
    if (!m) {
        if (e && e->overridden) e->cook_key = 0, e->overridden = false;
        a->mat_gen++;
        return;
    }
    if (!e) {
        e = kly_vec_push_zero(&a->matfiles);
        e->guid = material;
    }
    KlyMaterialFile copy;
    kly_material_file_init(&copy);
    copy.shader = m->shader;
    kly_vec_foreach(const KlyMaterialValue, v, &m->values) kly_vec_push(&copy.values, *v);
    kly_material_file_free(&e->file);
    e->file = copy;
    e->overridden = true;
    a->mat_gen++;
    publish_mats(a);
}

uint64_t kly_scene_assets_material_generation(const KlySceneAssets *a) { return a ? a->mat_gen : 0; }

uint32_t kly_scene_assets_apply_shader(KlySceneAssets *a, KlyRenderer *r, uint64_t graph) {
    SceneShader *s = a ? find_shader(a, graph) : NULL;
    if (!s || !r) return 0;
    uint32_t h = kly_renderer_material_shader_find(r, graph);
    uint64_t tag = kly_material_shader_tag(&s->data);
    if (!tag) {
        if (h) kly_renderer_material_shader_clear(r, graph);
        return h ? h : kly_renderer_material_shader_set(r, graph, NULL);
    }
    if (h && kly_renderer_material_shader_tag(r, h) == tag) return h;
    char name[48];
    snprintf(name, sizeof name, "graph %016llx", (unsigned long long)graph);
    return kly_renderer_material_shader_set(r, graph,
                                            &(KlyMaterialShaderDesc){ s->data.spirv, s->data.spirv_size, tag, name, s->data.flags });
}
uint32_t kly_scene_assets_model_count(const KlySceneAssets *a) {
    if (!a || !a->set) return 0;
    uint32_t n = 0; /* the project's: the built-in shapes are always there */
    kly_vec_foreach(const SceneModel, m, &a->set->models) n += !kly_builtin_guid(m->guid);
    return n;
}

bool kly_scene_assets_mesh_bounds(const KlySceneAssets *a, uint64_t guid, uint32_t mesh, KlyAabb *out) {
    const SceneModel *m = a ? model(a, guid) : NULL;
    return m && kly_cooked_mesh_bounds(&m->view, mesh, out);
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
    s.uv_set[TEX_BASE] = cm->base_color_tex.texcoord == 1;
    s.uv_set[TEX_NORMAL] = cm->normal_tex.texcoord == 1;
    s.uv_set[TEX_MR] = cm->metallic_roughness_tex.texcoord == 1;
    s.uv_set[TEX_EMISSIVE] = cm->emissive_tex.texcoord == 1;
    s.uv_set[TEX_OCCLUSION] = cm->occlusion_tex.texcoord == 1;
    /* glTF: emissive textures multiply the factor; a texture with a zero
     * factor would stay black, which is never what was meant */
    if (s.tex[TEX_EMISSIVE] && kly_v3_len2(d->emissive) == 0) d->emissive = kly_v3(1, 1, 1);
    return s;
}

/* A shader-graph material's table entry: the graph's fallback factors and
 * pipeline flags (draw groups key on them); the shader and its parameter
 * block are resolved at upload. */
static SceneMaterial graph_material(const KlySceneAssets *a, uint64_t guid) {
    SceneMaterial s = { .desc = { .base_color = { 0.8f, 0.8f, 0.8f, 1.0f }, .roughness = 0.8f,
                                  .base_color_texture = KLY_BINDLESS_NONE },
                        .material = guid };
    const KlyMaterialFile *mf = kly_scene_assets_material(a, guid);
    const KlyMaterialShaderData *sh = mf ? kly_scene_assets_shader(a, mf->shader) : NULL;
    if (!sh) return s;
    KlyMaterialDesc *d = &s.desc;
    d->base_color = sh->fallback_color;
    d->metallic = sh->fallback_metallic;
    d->roughness = sh->fallback_roughness;
    d->emissive = sh->fallback_emissive;
    d->flags = sh->flags & (KLY_RENDER_MATERIAL_PIPELINE_MASK | KLY_RENDER_MATERIAL_UNLIT);
    d->alpha_cutoff = sh->alpha_cutoff;
    return s;
}

static const KlyMaterialDesc *set_mat(const SceneSet *s, uint64_t guid) {
    uint64_t i = s && guid ? kly_map_get_or(&s->mat_index, guid, 0) : 0;
    return i ? &s->mats.data[i - 1].desc : NULL;
}

static uint32_t override_material(MatTable *t, const SceneSet *set, uint64_t guid) {
    uint64_t key = kly_hash_combine(guid, 0x6b6d6174ull);
    for (uint32_t i = 0; i < t->keys.len; ++i)
        if (t->keys.data[i] == key) return i;
    kly_vec_push(&t->mats, ((SceneMaterial){ .desc = *set_mat(set, guid), .material = guid }));
    kly_vec_push(&t->keys, key);
    return t->mats.len - 1;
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
    KlyVec(KlyVec3) mpos, mnrm; /* the morph pair's shape (world shifts), parallel to pos */
    KlyVec(KlyVec2) uv;
    KlyVec(KlyVec4) tan;
    KlyVec(KlyVec2) uv1;   /* parallel to pos when the model has a second UV set */
    KlyVec(KlyVec4) col;   /* parallel to pos when the model has vertex colours */
    KlyVec(uint32_t) idx;
    KlyVec(KlySubmesh) subs;
} MeshArrays;

static void arrays_free(MeshArrays *a) {
    kly_vec_free(&a->pos);
    kly_vec_free(&a->nrm);
    kly_vec_free(&a->mpos);
    kly_vec_free(&a->mnrm);
    kly_vec_free(&a->uv);
    kly_vec_free(&a->tan);
    kly_vec_free(&a->uv1);
    kly_vec_free(&a->col);
    kly_vec_free(&a->idx);
    kly_vec_free(&a->subs);
}

/* The material of a model's submesh: a shader-graph material its glTF
 * material names (MKMT) when the library has it, else its own. */
static uint32_t submesh_material(MatTable *mt, const SceneSet *set, const SceneModel *m, int32_t index) {
    const KlyModelView *v = &m->view;
    uint64_t kmat = v->material_kmat && index >= 0 && (uint32_t)index < v->material_count ? v->material_kmat[index] : 0;
    if (set_mat(set, kmat)) return override_material(mt, set, kmat);
    return material(mt, m, index);
}

static bool mesh_arrays(const SceneSet *set, const SceneModel *m, uint32_t mesh, MatTable *mt, MeshArrays *a,
                        uint32_t override_mat) {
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
            uint32_t vi = sm->base_vertex + i;
            if (v->uv1) kly_vec_push(&a->uv1, kly_v2(v->uv1[vi * 2], v->uv1[vi * 2 + 1]));
            if (v->colors) kly_vec_push(&a->col, kly_v4(v->colors[vi * 4], v->colors[vi * 4 + 1], v->colors[vi * 4 + 2], v->colors[vi * 4 + 3]));
        }
        uint32_t first = a->idx.len;
        for (uint32_t i = 0; i < sm->index_count && sm->first_index + i < v->index_count; ++i) {
            uint32_t ix = v->indices[sm->first_index + i];
            if (ix >= sm->vertex_count) ix = 0; /* malformed: keep the cook's range checks happy */
            kly_vec_push(&a->idx, ix + base);
        }
        uint32_t mat = override_mat != UINT32_MAX ? override_mat : submesh_material(mt, set, m, sm->material);
        kly_vec_push(&a->subs, (KlySubmesh){ first, a->idx.len - first, mat });
    }
    /* the morph pair (verified at import: same submeshes, vertex counts and order) */
    uint32_t pair = v->morph_pairs ? v->morph_pairs[mesh] : UINT32_MAX;
    if (pair != UINT32_MAX && pair < v->mesh_count) {
        const KlyCookedMesh *pm = &v->meshes[pair];
        for (uint32_t s = pm->first_submesh; s < pm->first_submesh + pm->submesh_count && s < v->submesh_count; ++s) {
            const KlyCookedSubmesh *sm = &v->submeshes[s];
            if (sm->flags & KLY_SUBMESH_PORTAL) continue;
            for (uint32_t i = 0; i < sm->vertex_count && sm->base_vertex + i < v->vertex_count; ++i) {
                const KlyCookedVertex *cv = &v->vertices[sm->base_vertex + i];
                kly_vec_push(&a->mpos, kly_v3(cv->position[0], cv->position[1], cv->position[2]));
                kly_vec_push(&a->mnrm, kly_v3(cv->normal[0], cv->normal[1], cv->normal[2]));
            }
        }
        if (a->mpos.len != a->pos.len) { /* not parallel after all: no morphing */
            kly_vec_clear(&a->mpos);
            kly_vec_clear(&a->mnrm);
        }
    }
    return a->idx.len > 0;
}

static KlyMeshData arrays_view(const MeshArrays *a) {
    bool morph = a->mpos.len && a->mpos.len == a->pos.len;
    return (KlyMeshData){ .positions = a->pos.data, .normals = a->nrm.data, .uvs = a->uv.data, .tangents = a->tan.data,
                          .morph_positions = morph ? a->mpos.data : NULL, .morph_normals = morph ? a->mnrm.data : NULL,
                          .uvs1 = a->uv1.len == a->pos.len && a->uv1.len ? a->uv1.data : NULL,
                          .colors = a->col.len == a->pos.len && a->col.len ? a->col.data : NULL,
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

/* A built-in shape's scale in an instance (its transform's axis lengths,
 * to 1/1024): false when it is 1 (or the model isn't built in). Its UVs
 * then follow the scale (kly_builtin_model_uv), so a scaled grey-box
 * shape keeps its 1 m grid; each scale is a mesh of its own. */
static bool builtin_scale(const KlySceneInstance *in, KlyVec3 *scale, uint64_t *key) {
    if (!kly_builtin_model_shape(in->model)) return false;
    const float *m = in->transform.m;
    float s[3];
    int32_t q[3];
    bool unit = true;
    for (int c = 0; c < 3; c++) {
        float l = sqrtf(m[c * 4] * m[c * 4] + m[c * 4 + 1] * m[c * 4 + 1] + m[c * 4 + 2] * m[c * 4 + 2]);
        q[c] = (int32_t)floorf(l * 1024.0f + 0.5f);
        s[c] = (float)q[c] / 1024.0f;
        unit &= q[c] == 1024;
    }
    if (unit || !q[0] || !q[1] || !q[2]) return false;
    *scale = kly_v3(s[0], s[1], s[2]);
    *key = kly_hash_bytes(q, sizeof q, 0x7363616c65ull); /* "scale" */
    return true;
}

/* The arrays' UVs (mesh_arrays' vertex order) for a built-in shape at `scale`. */
static void builtin_uvs(const SceneModel *m, uint32_t mesh, KlyVec3 scale, MeshArrays *a) {
    const KlyModelView *v = &m->view;
    const KlyCookedMesh *cm = &v->meshes[mesh];
    uint32_t o = 0;
    for (uint32_t s = cm->first_submesh; s < cm->first_submesh + cm->submesh_count && s < v->submesh_count; ++s) {
        const KlyCookedSubmesh *sm = &v->submeshes[s];
        if (sm->flags & KLY_SUBMESH_PORTAL) continue;
        for (uint32_t i = 0; i < sm->vertex_count && sm->base_vertex + i < v->vertex_count && o < a->uv.len; ++i, ++o)
            a->uv.data[o] = kly_builtin_model_uv(m->guid, &v->vertices[sm->base_vertex + i], scale);
    }
}

static void mesh_set_build(const SceneSet *set, const KlySceneInstance *inst, uint32_t count, MeshSet *ms) {
    memset(ms, 0, sizeof *ms);
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t key = kly_hash_combine(inst[i].model, inst[i].mesh);
        bool over = set_mat(set, inst[i].material) != NULL;
        if (over) key = kly_hash_combine(key, inst[i].material);
        KlyVec3 scale;
        uint64_t scale_key;
        bool scaled = builtin_scale(&inst[i], &scale, &scale_key);
        if (scaled) key = kly_hash_combine(key, scale_key);
        uint32_t found = UINT32_MAX;
        for (uint32_t k = 0; k < ms->keys.len && found == UINT32_MAX; ++k)
            if (ms->keys.data[k] == key) found = k;
        if (found == UINT32_MAX) {
            MeshArrays ar = { 0 };
            const SceneModel *m = set_model(set, inst[i].model);
            uint32_t om = over ? override_material(&ms->mt, set, inst[i].material) : UINT32_MAX;
            if (m && mesh_arrays(set, m, inst[i].mesh, &ms->mt, &ar, om)) {
                if (scaled) builtin_uvs(m, inst[i].mesh, scale, &ar);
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

static KlySceneBatch *scene_cook(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count);

KlySceneBatch *kly_scene_cook(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count) {
    return scene_cook(a, inst, count);
}

static KlySceneBatch *scene_cook(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count) {
    MeshSet ms;
    const SceneSet *set = set_acquire(a);
    mesh_set_build(set, inst, count, &ms);
    set_release(set); /* the arrays are copies */
    KlyVec(KlyCookMesh) meshes = { 0 };
    KlyVec(KlyCookInstance) ci = { 0 };
    for (uint32_t i = 0; i < ms.arrays.len; ++i)
        kly_vec_push(&meshes, ((KlyCookMesh){ ms.keys.data[i], arrays_view(&ms.arrays.data[i]) }));
    for (uint32_t i = 0; i < count; ++i)
        if (ms.of_instance.data[i] != UINT32_MAX)
            kly_vec_push(&ci, ((KlyCookInstance){ ms.of_instance.data[i], inst[i].transform, inst[i].entity_guid,
                                                   inst[i].own_instance }));
    KlySceneBatch *b = NULL;
    if (ci.len) {
        b = KLY_NEW(KlySceneBatch);
        KlyMaterialDesc *descs = plain_descs(ms.mt.mats.data, ms.mt.mats.len);
        /* kit pieces drawn instanced get mesh LODs (render.mesh_lod_bias) */
        KlyZoneCookDesc d = { .meshes = meshes.data, .mesh_count = meshes.len, .instances = ci.data,
                              .instance_count = ci.len, .materials = descs, .material_count = ms.mt.mats.len,
                              .lod_levels = KLY_MAX_MESH_LODS };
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

size_t kly_scene_batch_bytes(const KlySceneBatch *b) {
    if (!b) return 0;
    size_t atlas = b->atlas.atlas.size ? (size_t)(b->atlas.atlas.mip_offset[b->atlas.atlas.mip_count - 1] + 4) *
                                             (b->atlas.atlas.emissive ? 4 : 3)
                                       : 0;
    return b->batch.blob_size + sizeof(SceneMaterial) * b->mat_count + atlas;
}

void kly_scene_batch_free(KlySceneBatch *b) {
    if (!b) return;
    kly_hlod_atlas_free(&b->atlas.atlas);
    kly_zone_batch_free(&b->batch);
    kly_free(b->mats);
    kly_free(b);
}

/* ---- HLOD material atlases ---- */

static KlyFormat texture_format(uint32_t pf, bool linear);

/* A texture as CPU pixels for baking: a cooked image (a mip of at most
 * ATLAS_SOURCE_PX, BC1-5 decoded) or a child node's atlas. */
typedef struct CpuImage {
    uint8_t *rgba;
    KlyAtlasImage view;
} CpuImage;

static bool atlas_image(const SceneAtlas *at, uint64_t key, CpuImage *out) {
    for (int k = 0; k < 4 && at->atlas.size; k++) {
        if (!key || at->keys[k] != key) continue;
        uint32_t m = 0;
        while (m + 1 < at->atlas.mip_count && (at->atlas.size >> m) > ATLAS_SOURCE_PX) m++;
        const uint8_t *img = k == 0 ? at->atlas.base : k == 1 ? at->atlas.normal : k == 2 ? at->atlas.orm : at->atlas.emissive;
        if (!img) return false;
        const uint8_t *px = img + at->atlas.mip_offset[m];
        uint32_t s = KLY_MAX(at->atlas.size >> m, 1u);
        out->rgba = NULL;
        out->view = (KlyAtlasImage){ s, s, px };
        return true;
    }
    return false;
}

static bool load_cpu_image(const SceneSet *set, uint64_t guid, KlySceneHlod *const *children, uint32_t nchildren,
                           CpuImage *out) {
    memset(out, 0, sizeof *out);
    if (!guid) return false;
    for (uint32_t c = 0; c < nchildren; c++)
        if (atlas_image(&children[c]->atlas, guid, out)) return true;
    uint64_t at = set ? kly_map_get_or(&set->image_index, guid, 0) : 0;
    if (!at) return false;
    const KlyMappedFile f = set->images.data[at - 1].file->file; /* the set keeps it mapped */
    KlyImageView iv;
    bool ok = false;
    if (kly_cooked_image_view(f.data, f.size, &iv) && iv.info->mip_count) {
        uint32_t m = 0;
        while (m + 1 < iv.info->mip_count && KLY_MAX(iv.mips[m].width, iv.mips[m].height) > ATLAS_SOURCE_PX) m++;
        uint32_t w = iv.mips[m].width, h = iv.mips[m].height;
        const uint8_t *src = iv.pixels + iv.mips[m].offset;
        KlyFormat fmt = texture_format(iv.info->format, true);
        out->rgba = kly_alloc((size_t)w * h * 4);
        if (fmt == KLY_FORMAT_RGBA8_UNORM && iv.mips[m].size >= (uint64_t)w * h * 4) {
            memcpy(out->rgba, src, (size_t)w * h * 4);
            ok = true;
        } else {
            ok = kly_bc_decode_rgba8(fmt, src, w, h, out->rgba); /* BC1-5; float and BC6H/7 sources bake as factors */
        }
        if (ok) out->view = (KlyAtlasImage){ w, h, out->rgba };
        else kly_free(out->rgba), out->rgba = NULL;
    }
    return ok;
}

/* Bakes an atlas for a freshly simplified node: h->mats become the atlas
 * material (0), the atlas drawn alpha-blended (1, the baked transparent
 * sources), then the source materials (still referenced, as material + 2,
 * only by triangles the bake couldn't place). */
static void hlod_atlas(const SceneSet *set, KlySceneHlod *h, KlySceneHlod *const *children, uint32_t nchildren,
                       const KlyAtlasImage *part_base) {
    if (!h->mesh.index_count || !h->mat_count) return;
    uint32_t nsrc = h->mat_count;
    KlyHlodAtlasMaterial *am = KLY_NEW_ARRAY(KlyHlodAtlasMaterial, h->mat_count);
    CpuImage *imgs = KLY_NEW_ARRAY(CpuImage, (size_t)h->mat_count * 5);
    bool double_sided = false;
    for (uint32_t m = 0; m < h->mat_count; m++) {
        const SceneMaterial *sm = &h->mats[m];
        am[m].desc = sm->desc;
        double_sided |= (sm->desc.flags & KLY_RENDER_MATERIAL_DOUBLE_SIDED) != 0;
        static const int slots[5] = { TEX_BASE, TEX_NORMAL, TEX_MR, TEX_OCCLUSION, TEX_EMISSIVE };
        KlyAtlasImage *views[5] = { &am[m].base, &am[m].normal, &am[m].metal_rough, &am[m].occlusion, &am[m].emissive };
        for (int k = 0; k < 5; k++)
            if (load_cpu_image(set, sm->tex[slots[k]], children, nchildren, &imgs[m * 5 + k])) {
                *views[k] = imgs[m * 5 + k].view;
                views[k]->uv_set = sm->uv_set[slots[k]];
            }
        /* raw parts' own images (foliage cards) */
        if (part_base && part_base[m].width && !am[m].base.width) am[m].base = part_base[m];
        /* a shader-graph material: its factors here, its shader on the GPU at upload */
        am[m].gpu = sm->material != 0;
    }
    KlyHlodAtlas atlas;
    if (kly_hlod_bake_atlas(&h->mesh, am, h->mat_count, HLOD_ATLAS_SIZE, &atlas)) {
        uint64_t mh = kly_hlod_mesh_hash(&h->mesh);
        SceneAtlas sa = { atlas, { kly_hash_combine(mh, 0x61746c6173ull), kly_hash_combine(mh, 0x61746c6e6dull),
                                   kly_hash_combine(mh, 0x61746f726dull),
                                   atlas.emissive ? kly_hash_combine(mh, 0x6174656d6973ull) : 0 } };
        SceneMaterial *mats = KLY_NEW_ARRAY(SceneMaterial, h->mat_count + 2);
        SceneMaterial *am0 = &mats[0];
        *am0 = (SceneMaterial){ .desc = { .base_color = { 1, 1, 1, 1 }, .roughness = 1, .metallic = 1, .normal_scale = 1,
                                          .occlusion_strength = 1, .base_color_texture = KLY_BINDLESS_NONE } };
        if (atlas.alpha_mask) {
            am0->desc.flags |= KLY_RENDER_MATERIAL_ALPHA_MASK;
            am0->desc.alpha_cutoff = atlas.alpha_cutoff;
        }
        if (double_sided) am0->desc.flags |= KLY_RENDER_MATERIAL_DOUBLE_SIDED;
        am0->tex[TEX_BASE] = sa.keys[0];
        am0->tex[TEX_NORMAL] = sa.keys[1];
        am0->tex[TEX_MR] = sa.keys[2];
        am0->tex[TEX_OCCLUSION] = sa.keys[2]; /* R of the ORM image */
        if (atlas.emissive) {
            am0->tex[TEX_EMISSIVE] = sa.keys[3];
            am0->desc.emissive = kly_v3(atlas.emissive_scale, atlas.emissive_scale, atlas.emissive_scale);
        }
        /* material 1: the baked transparent sources, blended (base alpha = opacity) */
        mats[1] = *am0;
        mats[1].desc.flags = (am0->desc.flags & ~(uint32_t)KLY_RENDER_MATERIAL_ALPHA_MASK) | KLY_RENDER_MATERIAL_ALPHA_BLEND;
        memcpy(mats + 2, h->mats, sizeof(SceneMaterial) * h->mat_count);
        kly_free(h->mats);
        h->mats = mats;
        h->mat_count += 2;
        h->atlas = sa;
    }
    for (uint32_t i = 0; i < nsrc * 5; i++) kly_free(imgs[i].rgba);
    kly_free(imgs);
    kly_free(am);
}

static void scene_atlas_copy(SceneAtlas *dst, const SceneAtlas *src) {
    *dst = *src;
    kly_hlod_atlas_copy(&dst->atlas, &src->atlas);
}

/* ---- HLOD ---- */

KlySceneHlod *kly_scene_hlod_bake(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count) {
    return kly_scene_hlod_bake_parts(a, inst, count, NULL, 0);
}

static KlySceneHlod *hlod_bake_parts(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count,
                                     const KlySceneMeshPart *parts, uint32_t part_count);

KlySceneHlod *kly_scene_hlod_bake_parts(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count,
                                        const KlySceneMeshPart *parts, uint32_t part_count) {
    return hlod_bake_parts(a, inst, count, parts, part_count);
}

static KlySceneHlod *hlod_bake_parts(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count,
                                     const KlySceneMeshPart *parts, uint32_t part_count) {
    MeshSet ms;
    const SceneSet *set = set_acquire(a); /* one snapshot for the geometry and the atlas */
    mesh_set_build(set, inst, count, &ms);
    KlyVec(KlyHlodSource) src = { 0 };
    for (uint32_t i = 0; i < count; ++i)
        if (ms.of_instance.data[i] != UINT32_MAX)
            kly_vec_push(&src, ((KlyHlodSource){ arrays_view(&ms.arrays.data[ms.of_instance.data[i]]), inst[i].transform }));
    /* each part gets a material of its colour (and image: part_base, by
     * material index) */
    KlySubmesh *subs = KLY_NEW_ARRAY(KlySubmesh, part_count ? part_count : 1);
    KlyVec(KlyAtlasImage) pb = { 0 };
    for (uint32_t i = 0; i < part_count; ++i) {
        const KlySceneMeshPart *p = &parts[i];
        if (!p->index_count) continue;
        SceneMaterial m = { .desc = { .base_color = p->color, .roughness = 0.9f, .base_color_texture = KLY_BINDLESS_NONE } };
        if (p->cutout) {
            m.desc.flags |= KLY_RENDER_MATERIAL_ALPHA_MASK | KLY_RENDER_MATERIAL_DOUBLE_SIDED;
            m.desc.alpha_cutoff = 0.5f;
        }
        while (pb.len < ms.mt.mats.len) kly_vec_push(&pb, (KlyAtlasImage){ 0 });
        kly_vec_push(&pb, p->base);
        kly_vec_push(&ms.mt.mats, m);
        kly_vec_push(&ms.mt.keys, kly_hash_combine(0x7061727473ull, i)); /* "parts" */
        subs[i] = (KlySubmesh){ 0, p->index_count, ms.mt.mats.len - 1 };
        KlyMeshData md = { .positions = p->positions, .normals = p->normals, .uvs = p->uvs, .vertex_count = p->vertex_count,
                           .indices = p->indices, .index_count = p->index_count, .submeshes = &subs[i], .submesh_count = 1 };
        kly_vec_push(&src, ((KlyHlodSource){ md, kly_mat4_identity() }));
    }
    KlySceneHlod *h = NULL;
    while (pb.len && pb.len < ms.mt.mats.len) kly_vec_push(&pb, (KlyAtlasImage){ 0 });
    const KlyAtlasImage *part_base = pb.len ? pb.data : NULL;
    if (src.len) {
        h = KLY_NEW(KlySceneHlod);
        if (!kly_hlod_bake(&(KlyHlodDesc){ .sources = src.data, .source_count = src.len }, &h->mesh)) {
            kly_free(h);
            h = NULL;
        } else {
            h->mats = take_mats(&ms.mt, &h->mat_count);
            hlod_atlas(set, h, NULL, 0, part_base);
        }
    }
    set_release(set);
    kly_free(subs);
    kly_vec_free(&pb);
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
    hlod_atlas(NULL, h, children, count, NULL); /* sources: the children's atlases (and kept materials) */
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
    scene_atlas_copy(&b->atlas, &m->atlas);
    return b;
}

float kly_scene_hlod_error(const KlySceneHlod *m) { return m ? m->mesh.error : 0; }

void kly_scene_hlod_free(KlySceneHlod *m) {
    if (!m) return;
    kly_hlod_atlas_free(&m->atlas.atlas);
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

/* A cooked image kept mapped as a streamed texture's source. */
typedef struct ImageSource {
    KlyMappedFile file;
    KlyImageView view;
} ImageSource;

static bool image_mip(void *user, uint32_t mip, KlyTextureMip *out) {
    const ImageSource *s = user;
    if (mip >= s->view.info->mip_count) return false;
    *out = (KlyTextureMip){ s->view.pixels + s->view.mips[mip].offset, s->view.mips[mip].size };
    return true;
}

static void image_release(void *user) {
    ImageSource *s = user;
    kly_cooked_unmap(&s->file);
    kly_free(s);
}

/* One reference to the texture of image `guid` used as colour or data;
 * the key is recorded in refs for the zone to release. */
typedef KlyVec(uint64_t) U64Vec;

/* An atlas image of the batch as a texture (key = the atlas key). */
static uint32_t atlas_ref(KlyRenderer *r, const SceneAtlas *at, uint64_t key, bool linear, U64Vec *refs) {
    int kind = -1;
    for (int k = 0; k < 4; k++)
        if (key && at->keys[k] == key) kind = k;
    if (kind < 0 || (kind == 3 && !at->atlas.emissive)) return KLY_BINDLESS_NONE;
    if (kind == 3) linear = true; /* emission is stored linear (times the material's emissive scale) */
    uint64_t tkey = kly_hash_combine(key, linear ? 0x6c696e656172ull : 0x73726762ull);
    uint32_t idx;
    if (kly_renderer_texture_find(r, tkey) != KLY_BINDLESS_NONE) {
        idx = kly_renderer_texture_acquire(r, tkey, NULL);
    } else {
        const uint8_t *px = kind == 0 ? at->atlas.base : kind == 1 ? at->atlas.normal : kind == 2 ? at->atlas.orm : at->atlas.emissive;
        KlyTextureMip mips[16];
        for (uint32_t m = 0; m < at->atlas.mip_count; m++) {
            uint32_t s = KLY_MAX(at->atlas.size >> m, 1u);
            mips[m] = (KlyTextureMip){ px + at->atlas.mip_offset[m], (uint64_t)s * s * 4 };
        }
        KlyRenderTextureDesc d = { .format = linear ? KLY_FORMAT_RGBA8_UNORM : KLY_FORMAT_RGBA8_SRGB, .width = at->atlas.size,
                                   .height = at->atlas.size, .mip_count = at->atlas.mip_count, .mips = mips,
                                   .name = "hlod atlas" };
        idx = kly_renderer_texture_acquire(r, tkey, &d);
    }
    if (idx != KLY_BINDLESS_NONE) kly_vec_push(refs, tkey);
    return idx;
}

static uint32_t texture_ref(KlySceneAssets *a, KlyRenderer *r, const SceneAtlas *atlas, uint64_t guid, bool linear, U64Vec *refs) {
    if (!guid) return KLY_BINDLESS_NONE;
    if (atlas->atlas.size) {
        for (int k = 0; k < 4; k++)
            if (atlas->keys[k] == guid) return atlas_ref(r, atlas, guid, linear, refs);
    }
    /* Keyed by the cook too: a recooked image is a new texture, while zones
     * cooked before keep (and eventually release) the old one. */
    KlyAssetInfo info;
    bool builtin = kly_builtin_guid(guid); /* no database needed */
    uint64_t cook = (a->db || builtin) && kly_assets_info(a->db, guid, &info) ? info.cook_key : 0;
    uint64_t key = kly_hash_combine(kly_hash_combine(guid, cook), linear ? 0x6c696e656172ull : 0x73726762ull);
    uint32_t idx = KLY_BINDLESS_NONE;
    if (kly_renderer_texture_find(r, key) != KLY_BINDLESS_NONE) {
        idx = kly_renderer_texture_acquire(r, key, NULL);
    } else if (a->db || builtin) {
        /* The mapping stays open as the texture's source: a streaming
         * renderer reads further mips from it later (the OS pages them in). */
        ImageSource *src = KLY_NEW(ImageSource);
        if (!kly_assets_map(a->db, guid, &src->file)) {
            kly_free(src);
            return KLY_BINDLESS_NONE;
        }
        if (kly_cooked_image_view(src->file.data, src->file.size, &src->view)) {
            KlyTextureMip mips[16];
            uint32_t n = KLY_MIN(src->view.info->mip_count, 16u);
            for (uint32_t m = 0; m < n; m++) image_mip(src, m, &mips[m]);
            KlyTextureSource ts = { src, image_mip, image_release };
            KlyRenderTextureDesc d = { .format = texture_format(src->view.info->format, linear), .width = src->view.info->width,
                                       .height = src->view.info->height, .mip_count = n, .mips = mips, .name = "material texture",
                                       .source = &ts };
            if (d.format != KLY_FORMAT_UNDEFINED) {
                idx = kly_renderer_texture_acquire(r, key, &d); /* takes over the source */
                src = NULL;
            }
        }
        if (src) image_release(src);
    }
    if (idx != KLY_BINDLESS_NONE) kly_vec_push(refs, key);
    return idx;
}

uint32_t kly_scene_assets_texture(KlySceneAssets *a, KlyRenderer *r, uint64_t image, bool linear, uint64_t *key) {
    SceneAtlas none;
    memset(&none, 0, sizeof none);
    U64Vec refs = { 0 };
    uint32_t idx = a && r ? texture_ref(a, r, &none, image, linear, &refs) : KLY_BINDLESS_NONE;
    if (key) *key = refs.len ? refs.data[0] : 0;
    kly_vec_free(&refs);
    return idx;
}

typedef struct ParamTex {
    KlySceneAssets *a;
    KlyRenderer *r;
    const SceneAtlas *atlas;
    U64Vec *refs;
} ParamTex;

static uint32_t param_texture(void *user, uint64_t image, bool linear) {
    ParamTex *p = user;
    return texture_ref(p->a, p->r, p->atlas, image, linear, p->refs);
}

/* A shader-graph material's shader and parameter block (main thread):
 * d gets the shader handle and the block's bindless index; *pb the block
 * (0 = defaults, none needed). False when the material or its graph is
 * unknown (d untouched). */
static bool graph_material_upload(KlySceneAssets *a, KlyRenderer *r, uint64_t kmat, const SceneAtlas *atlas,
                                  KlyMaterialDesc *d, U64Vec *refs, KlyBuffer *pb) {
    *pb = (KlyBuffer){ 0 };
    const KlyMaterialFile *mf = kmat ? kly_scene_assets_material(a, kmat) : NULL;
    const KlyMaterialShaderData *sh = mf ? kly_scene_assets_shader(a, mf->shader) : NULL;
    if (!sh) return false;
    d->shader = kly_scene_assets_apply_shader(a, r, mf->shader);
    d->params = KLY_BINDLESS_NONE;
    if (sh->param_words) {
        uint32_t *words = KLY_NEW_ARRAY(uint32_t, sh->param_words);
        ParamTex pt = { a, r, atlas, refs };
        kly_material_params_pack(sh, mf, param_texture, &pt, words);
        *pb = kly_renderer_material_params_create(r, words, sh->param_words);
        kly_free(words);
        if (pb->id) d->params = kly_rhi_buffer_bindless(kly_renderer_rhi(r), *pb);
    }
    return true;
}

/* An HLOD atlas with shader-graph triangles: their shaders baked over the
 * CPU's factors (main thread); the images get keys of their own, which
 * the atlas materials (mats 0 and 1; the sources are 2..) follow. False
 * when nothing could be baked (the record stays). */
static bool atlas_gpu_bake(KlySceneAssets *a, KlyRenderer *r, SceneAtlas *atlas, SceneMaterial *mats, uint32_t mat_count) {
    if (!atlas->atlas.gpu) return false;
    KlyMaterialDesc *descs = KLY_NEW_ARRAY(KlyMaterialDesc, mat_count ? mat_count : 1);
    U64Vec refs = { 0 };
    KlyBuffer *blocks = KLY_NEW_ARRAY(KlyBuffer, mat_count ? mat_count : 1);
    SceneAtlas none = { 0 };
    /* the atlas's source materials are materials 2.. (render_assets hlod_atlas) */
    for (uint32_t i = 2; i < mat_count; i++) {
        descs[i - 2] = mats[i].desc;
        descs[i - 2].shader = 0;
        if (mats[i].material) graph_material_upload(a, r, mats[i].material, &none, &descs[i - 2], &refs, &blocks[i - 2]);
    }
    bool baked = kly_hlod_atlas_bake_gpu(r, &atlas->atlas, descs, mat_count > 2 ? mat_count - 2 : 0, refs.data, refs.len);
    if (baked)
        for (int k = 0; k < 4; k++)
            if (atlas->keys[k]) atlas->keys[k] = kly_hash_combine(atlas->keys[k], 0x677075ull); /* the GPU-baked images */
    for (uint32_t i = 0; i + 2 < mat_count; i++) kly_rhi_buffer_destroy(kly_renderer_rhi(r), blocks[i]);
    kly_vec_foreach(uint64_t, k, &refs) kly_renderer_texture_release(r, *k);
    kly_vec_free(&refs);
    kly_free(blocks);
    kly_free(descs);
    if (!baked) return false;
    for (uint32_t m = 0; m < 2 && m < mat_count; m++) {
        mats[m].tex[TEX_BASE] = atlas->keys[0];
        mats[m].tex[TEX_NORMAL] = atlas->keys[1];
        mats[m].tex[TEX_MR] = atlas->keys[2];
        mats[m].tex[TEX_OCCLUSION] = atlas->keys[2];
        if (mats[m].tex[TEX_EMISSIVE] || atlas->atlas.emissive) {
            mats[m].tex[TEX_EMISSIVE] = atlas->atlas.emissive ? atlas->keys[3] : 0;
            float es = atlas->atlas.emissive_scale;
            mats[m].desc.emissive = kly_v3(es, es, es);
        }
    }
    return true;
}

static void *dup_array(const void *p, size_t n) {
    if (!p || !n) return NULL;
    void *d = kly_alloc(n);
    memcpy(d, p, n);
    return d;
}

bool kly_scene_hlod_gpu_pending(const KlySceneHlod *h) { return h && h->atlas.atlas.gpu != NULL; }

uint64_t kly_scene_hlod_hash(const KlySceneHlod *h) {
    if (!h) return 0;
    if (h->hash) return h->hash;
    const KlyHlodMesh *m = &h->mesh;
    uint64_t x = kly_hash_bytes(m->positions, sizeof *m->positions * m->vertex_count, 0x686c6f64ull);
    if (m->uvs) x = kly_hash_bytes(m->uvs, sizeof *m->uvs * m->vertex_count, x);
    x = kly_hash_bytes(m->indices, sizeof *m->indices * m->index_count, x);
    const KlyHlodAtlas *a = &h->atlas.atlas;
    size_t bytes = a->size ? (size_t)a->size * a->size * 4 : 0; /* mip 0 */
    const uint8_t *img[4] = { a->base, a->normal, a->orm, a->emissive };
    for (int k = 0; k < 4; k++)
        if (img[k] && bytes) x = kly_hash_bytes(img[k], bytes, x);
    ((KlySceneHlod *)h)->hash = kly_hash_combine(x, a->gpu != NULL) | 1; /* cached; never 0 */
    return h->hash;
}

KlySceneHlod *kly_scene_hlod_bake_gpu(KlySceneAssets *a, KlyRenderer *r, const KlySceneHlod *h) {
    if (!a || !r || !kly_scene_hlod_gpu_pending(h)) return NULL;
    KlySceneHlod *c = KLY_NEW(KlySceneHlod);
    const KlyHlodMesh *m = &h->mesh;
    size_t nv = m->vertex_count;
    c->mesh = *m;
    c->mesh.positions = dup_array(m->positions, sizeof *m->positions * nv);
    c->mesh.normals = dup_array(m->normals, sizeof *m->normals * nv);
    c->mesh.uvs = dup_array(m->uvs, sizeof *m->uvs * nv);
    c->mesh.tangents = dup_array(m->tangents, sizeof *m->tangents * nv);
    c->mesh.uvs1 = dup_array(m->uvs1, sizeof *m->uvs1 * nv);
    c->mesh.colors = dup_array(m->colors, sizeof *m->colors * nv);
    c->mesh.indices = dup_array(m->indices, sizeof *m->indices * m->index_count);
    c->mesh.submeshes = dup_array(m->submeshes, sizeof *m->submeshes * m->submesh_count);
    c->hash = 0;
    c->mat_count = h->mat_count;
    c->mats = dup_array(h->mats, sizeof *h->mats * h->mat_count);
    scene_atlas_copy(&c->atlas, &h->atlas);
    if (!atlas_gpu_bake(a, r, &c->atlas, c->mats, c->mat_count)) {
        /* nothing bakes (no shader): the fallback factors stay, final */
        kly_hlod_atlas_free_gpu_record(&c->atlas.atlas);
    }
    return c;
}

KlyRenderZone *kly_scene_upload(KlySceneAssets *a, KlyRenderer *r, const KlySceneBatch *b) {
    if (!a || !r || !b) return NULL;
    {
        KlySceneBatch *mb = (KlySceneBatch *)b; /* the batch's own copy of the atlas: main thread */
        atlas_gpu_bake(a, r, &mb->atlas, mb->mats, mb->mat_count);
    }
    U64Vec refs = { 0 };
    U64Vec *block_refs = KLY_NEW_ARRAY(U64Vec, b->mat_count ? b->mat_count : 1); /* per material: its parameter block's */
    KlyBuffer *params = KLY_NEW_ARRAY(KlyBuffer, b->mat_count ? b->mat_count : 1);
    uint64_t *keys = KLY_NEW_ARRAY(uint64_t, b->mat_count ? b->mat_count : 1);
    KlyMaterialDesc *descs = KLY_NEW_ARRAY(KlyMaterialDesc, b->mat_count ? b->mat_count : 1);
    for (uint32_t i = 0; i < b->mat_count; i++) {
        const SceneMaterial *sm = &b->mats[i];
        KlyMaterialDesc *d = &descs[i];
        *d = sm->desc;
        d->base_color_texture = texture_ref(a, r, &b->atlas, sm->tex[TEX_BASE], false, &refs);
        static const uint32_t bits[TEX_COUNT] = { 0, KLY_MATERIAL_TEX_NORMAL, KLY_MATERIAL_TEX_METAL_ROUGH,
                                                  KLY_MATERIAL_TEX_EMISSIVE, KLY_MATERIAL_TEX_OCCLUSION };
        uint32_t *slots[TEX_COUNT] = { NULL, &d->normal_texture, &d->metal_rough_texture, &d->emissive_texture,
                                       &d->occlusion_texture };
        for (int t = TEX_NORMAL; t < TEX_COUNT; t++) {
            uint32_t idx = texture_ref(a, r, &b->atlas, sm->tex[t], t != TEX_EMISSIVE, &refs);
            if (idx == KLY_BINDLESS_NONE) continue;
            *slots[t] = idx;
            d->texture_mask |= bits[t];
        }
        /* shader-graph material: its graph's shader and a parameter block */
        keys[i] = sm->material;
        graph_material_upload(a, r, sm->material, &b->atlas, d, &block_refs[i], &params[i]);
    }
    KlyRenderZone *z = kly_renderer_zone_create(r, &b->batch, descs, b->mat_count);
    if (z) {
        kly_renderer_zone_adopt_textures(z, refs.data, refs.len);
        for (uint32_t i = 0; i < b->mat_count; i++) {
            kly_renderer_zone_adopt_material_params(z, i, params[i]);
            kly_renderer_zone_adopt_material_textures(z, i, block_refs[i].data, block_refs[i].len);
        }
        kly_renderer_zone_set_material_keys(z, keys, b->mat_count);
    } else {
        kly_vec_foreach(uint64_t, k, &refs) kly_renderer_texture_release(r, *k);
        for (uint32_t i = 0; i < b->mat_count; i++) {
            kly_rhi_buffer_destroy(kly_renderer_rhi(r), params[i]);
            kly_vec_foreach(uint64_t, k, &block_refs[i]) kly_renderer_texture_release(r, *k);
        }
    }
    for (uint32_t i = 0; i < b->mat_count; i++) kly_vec_free(&block_refs[i]);
    kly_free(block_refs);
    kly_free(params);
    kly_free(keys);
    kly_vec_free(&refs);
    kly_free(descs);
    return z;
}

bool kly_scene_material_upload(KlySceneAssets *a, KlyRenderer *r, uint64_t kmat, KlyMaterialDesc *d, KlyBuffer *params,
                               KlySceneTextureRefs *refs) {
    *params = (KlyBuffer){ 0 };
    if (!a || !r || !kmat || !kly_scene_assets_has_material(a, kmat)) return false;
    U64Vec rv = { 0 };
    SceneAtlas none = { 0 };
    KlyMaterialDesc gd = graph_material(a, kmat).desc;
    bool ok = graph_material_upload(a, r, kmat, &none, &gd, &rv, params);
    if (ok) *d = gd;
    if (refs) {
        for (uint32_t i = 0; i < rv.len; i++) {
            if (refs->count == refs->cap) {
                refs->cap = refs->cap ? refs->cap * 2 : 8;
                uint64_t *k = KLY_NEW_ARRAY(uint64_t, refs->cap);
                if (refs->count) memcpy(k, refs->keys, sizeof(uint64_t) * refs->count);
                kly_free(refs->keys);
                refs->keys = k;
            }
            refs->keys[refs->count++] = rv.data[i];
        }
    } else {
        kly_vec_foreach(uint64_t, k, &rv) kly_renderer_texture_release(r, *k);
    }
    kly_vec_free(&rv);
    return ok;
}

uint32_t kly_scene_zone_refresh_materials(KlySceneAssets *a, KlyRenderer *r, KlyRenderZone *z) {
    if (!a || !r || !z) return 0;
    uint32_t n = kly_renderer_zone_material_count(z), changed = 0;
    KlyMaterialDesc *descs = KLY_NEW_ARRAY(KlyMaterialDesc, n ? n : 1);
    U64Vec refs = { 0 };
    SceneAtlas none = { 0 };
    for (uint32_t i = 0; i < n; i++) {
        kly_renderer_zone_material(z, i, &descs[i]);
        uint64_t kmat = kly_renderer_zone_material_key(z, i);
        if (!kmat) continue;
        /* the material's current graph: its fallback factors, shader and block */
        SceneMaterial gm = graph_material(a, kmat);
        KlyMaterialDesc d = gm.desc;
        KlyBuffer pb;
        kly_vec_clear(&refs);
        if (!graph_material_upload(a, r, kmat, &none, &d, &refs, &pb)) {
            kly_vec_foreach(uint64_t, k, &refs) kly_renderer_texture_release(r, *k);
            continue;
        }
        descs[i] = d;
        kly_renderer_zone_adopt_material_params(z, i, pb);
        kly_renderer_zone_adopt_material_textures(z, i, refs.data, refs.len); /* releases the old block's */
        changed++;
    }
    if (changed) kly_renderer_zone_update_materials(z, descs, n);
    kly_vec_free(&refs);
    kly_free(descs);
    return changed;
}
