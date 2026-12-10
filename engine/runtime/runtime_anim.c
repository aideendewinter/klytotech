/* Animation in the runtime: the library filled from the project's cooked
 * models (skins, morph targets, animations) and .kanim files, the Anim.tick
 * system (registered with the components, kly/anim.h), and per frame the
 * skinned-mesh instances: palettes from the interpolated poses, uploaded to
 * the GPU skinning pass and drawn as zones at their entity's zone origin.
 * The drawing side is presentation only. */
#include "kly/anim_gpu.h"
#include "kly/anim_graph.h"
#include "kly/fs.h"
#include "kly/material.h"
#include "kly/shader_graph.h"
#include "kly/render.h"
#include "kly/render_assets.h"
#include "kly/render_view.h"
#include "kly/timeline.h"

#include "runtime_internal.h"

typedef struct RtSkin {
    KlyEntity e;
    uint64_t mesh_id, mesh_hash, mesh_serial, mat_rev;
    uint64_t material; /* KlySkinnedMesh.material the instance was made with */
    const KlyAnimMesh *mesh;
    KlySkinInstance *inst;
    bool seen;
    /* first person: the body without its head (built on first use) */
    KlyAnimMesh *headless;
    KlySkinInstance *headless_inst;
    /* its hanging bones (strands below the head), shown or collapsed per
     * frame by where the pose puts them: mesh joint, skeleton bone */
    uint32_t *fp_joint;
    int32_t *fp_bone;
    uint32_t fp_count;
    int32_t fp_neck;
    uint8_t lod_level; /* the mesh's level of detail (last frame): 0 full, 1, 2 farthest */
    uint8_t lod_from;  /* the level it is cross-fading from */
    uint8_t lod_fade;  /* frames into that cross-fade (RT_LOD_FADE_FRAMES: done) */
    bool lod_seen;     /* a level set (the first one is taken without a fade) */
} RtSkin;

/* A level of detail change cross-fades over this many frames (a quarter
 * of a second at 60 Hz): the old level's parts dither out as the new
 * one's dither in, so the hair's coarser levels don't pop. */
#define RT_LOD_FADE_FRAMES 16

/* Materials given for a library mesh (characters: baked materials with
 * their uploaded textures), instead of the cooked model's. */
typedef struct RtMeshMats {
    uint64_t mesh_id, rev;
    KlyMaterialDesc *mats;
    uint32_t count;
    uint64_t textures[32];  /* renderer textures the materials sample (instances hold references; a character's: up to KLY_CHAR_MAX_TEXTURES) */
    uint32_t texture_count;
    uint64_t *kmats;        /* per material: a shader-graph material drawn instead (0 = none); NULL = none */
    uint64_t lod_hide[3];   /* rt_anim_set_material_lod: materials not drawn at each level of detail */
    float lod_size, lod_screen[2];
} RtMeshMats;

struct RtAnim {
    KlyAnimLibrary *lib;
    KlyAnim *anim;
    KlyTimelineSystem *timeline;
    KlyMap mesh_model;       /* anim mesh id -> model GUID (materials) */
    KlyVec(RtSkin) skins;    /* sorted by entity */
    KlyQuery *q_skinned;
    KlyQuery *q_static_vis;  /* KlyVisibility + KlyStaticMesh */
    KlyMap hidden_static;    /* guid -> zone key: batched instances hidden last frame */
    KlyMap warned_merged;    /* guid -> 1: hidden while merged, added to the cook targets */
    /* Activation targets for zone cooks (any thread, under act_lock): GUIDs
     * activation tracks bind (or that were hidden while merged, then kept
     * hideable by later cooks), and per timeline the roles its activation
     * tracks bind, as hash(timeline, role), or the timeline itself when a
     * track targets the director's own entity. */
    KlyMutex act_lock;
    KlyMap act_guids;
    KlyMap act_roles;
    KlyMap act_self;
    KlyVec(RtMeshMats) mesh_mats;
    uint64_t mat_rev;
    uint32_t n_skinned, n_own_shadow, n_own_headless, n_own_tris; /* last frame */
    uint32_t n_far, n_farthest;                                  /* last frame: at a lower level of detail, the lowest */
    uint32_t n_own_hanging, n_own_hanging_shown;                 /* last frame */
    uint32_t n_static_hidden_drawn; /* hidden static meshes whose instances were found (last frame) */
    uint32_t n_static_hidden_merged; /* and those hidden in merged geometry */
};

void rt_anim_render_stats(const KlyRuntime *rt, KlyRuntimeRenderStats *out) {
    if (!rt->anim) return;
    out->skinned = rt->anim->n_skinned;
    out->skinned_far = rt->anim->n_far;
    out->skinned_farthest = rt->anim->n_farthest;
    out->own_shadow = rt->anim->n_own_shadow;
    out->own_headless = rt->anim->n_own_headless;
    out->own_headless_triangles = rt->anim->n_own_tris;
    out->own_headless_hanging = rt->anim->n_own_hanging;
    out->own_headless_hanging_shown = rt->anim->n_own_hanging_shown;
    out->static_hidden = rt->anim->hidden_static.count;
    out->static_hidden_instanced = rt->anim->n_static_hidden_drawn;
    out->static_hidden_merged = rt->anim->n_static_hidden_merged;
}

/* ---- activation targets (zone cooks keep them hideable) ---- */

static uint64_t role_key(uint64_t timeline, const char *role) {
    return kly_hash_combine(timeline, kly_hash_bytes(role, strlen(role), 0x726f6c65ull));
}

/* From the timeline library (after it loads, and when it changes). */
void rt_anim_index_activation(RtAnim *a) {
    kly_mutex_lock(&a->act_lock);
    kly_map_clear(&a->act_roles);
    kly_map_clear(&a->act_self);
    uint32_t n = kly_timeline_activation_guids(a->timeline, NULL, 0);
    uint64_t *g = KLY_NEW_ARRAY(uint64_t, n ? n : 1);
    kly_timeline_activation_guids(a->timeline, g, n);
    for (uint32_t i = 0; i < n; ++i) kly_map_set(&a->act_guids, g[i], 1);
    kly_free(g);
    for (uint32_t t = 0; t < kly_timeline_count(a->timeline); ++t) {
        const KlyTimeline *tl = kly_timeline_at(a->timeline, t);
        uint32_t nr = kly_timeline_activation_roles(a->timeline, tl->guid, NULL, 0);
        const char **roles = (const char **)kly_alloc(sizeof(char *) * (nr ? nr : 1));
        kly_timeline_activation_roles(a->timeline, tl->guid, roles, nr);
        for (uint32_t r = 0; r < nr; ++r) {
            if (roles[r]) kly_map_set(&a->act_roles, role_key(tl->guid, roles[r]), 1);
            else kly_map_set(&a->act_self, tl->guid, 1);
        }
        kly_free((void *)roles);
    }
    kly_mutex_unlock(&a->act_lock);
}

bool rt_anim_activation_guid(const KlyRuntime *rt, uint64_t guid) {
    RtAnim *a = rt->anim;
    if (!a || !guid) return false;
    kly_mutex_lock(&a->act_lock);
    bool r = kly_map_has(&a->act_guids, guid);
    kly_mutex_unlock(&a->act_lock);
    return r;
}

bool rt_anim_activation_role(const KlyRuntime *rt, uint64_t timeline, const char *role) {
    RtAnim *a = rt->anim;
    if (!a || !timeline) return false;
    kly_mutex_lock(&a->act_lock);
    bool r = role && role[0] ? kly_map_has(&a->act_roles, role_key(timeline, role)) : kly_map_has(&a->act_self, timeline);
    kly_mutex_unlock(&a->act_lock);
    return r;
}

void rt_anim_set_materials(KlyRuntime *rt, uint64_t mesh_id, const KlyMaterialDesc *mats, uint32_t count,
                           const uint64_t *textures, uint32_t texture_count) {
    RtAnim *a = rt->anim;
    if (!a) return;
    RtMeshMats *m = NULL;
    for (uint32_t i = 0; i < a->mesh_mats.len; ++i)
        if (a->mesh_mats.data[i].mesh_id == mesh_id) m = &a->mesh_mats.data[i];
    if (m) {
        kly_free(m->mats);
        kly_free(m->kmats);
        m->kmats = NULL;
    }
    if (!count) {
        if (m) {
            *m = kly_vec_last(&a->mesh_mats);
            a->mesh_mats.len--;
        }
        return;
    }
    if (!m) m = kly_vec_push_zero(&a->mesh_mats);
    m->mesh_id = mesh_id;
    m->mats = kly_alloc(sizeof(KlyMaterialDesc) * count);
    memcpy(m->mats, mats, sizeof(KlyMaterialDesc) * count);
    m->count = count;
    m->rev = ++a->mat_rev;
    m->texture_count = texture_count < 32 ? texture_count : 32;
    for (uint32_t t = 0; t < m->texture_count; ++t) m->textures[t] = textures[t];
}

void rt_anim_set_material_slots(KlyRuntime *rt, uint64_t mesh_id, const uint64_t *kmats, uint32_t count) {
    RtAnim *a = rt->anim;
    if (!a) return;
    kly_vec_foreach(RtMeshMats, m, &a->mesh_mats) {
        if (m->mesh_id != mesh_id) continue;
        bool any = false;
        for (uint32_t i = 0; i < count && i < m->count; i++) any |= kmats[i] != 0;
        bool had = m->kmats != NULL;
        if (!any && !had) return;
        if (had && any && count >= m->count && memcmp(m->kmats, kmats, sizeof(uint64_t) * m->count) == 0) return;
        kly_free(m->kmats);
        m->kmats = NULL;
        if (any) {
            m->kmats = KLY_NEW_ARRAY(uint64_t, m->count);
            for (uint32_t i = 0; i < m->count; i++) m->kmats[i] = i < count ? kmats[i] : 0;
        }
        m->rev = ++a->mat_rev; /* instances using the mesh are recreated */
        return;
    }
}

void rt_anim_set_material_lod(KlyRuntime *rt, uint64_t mesh_id, const uint64_t hide[3], float size, float screen1, float screen2) {
    RtAnim *a = rt->anim;
    if (!a) return;
    kly_vec_foreach(RtMeshMats, m, &a->mesh_mats) {
        if (m->mesh_id != mesh_id) continue;
        for (int l = 0; l < 3; ++l) m->lod_hide[l] = hide ? hide[l] : 0;
        m->lod_size = size, m->lod_screen[0] = screen1, m->lod_screen[1] = screen2;
        return;
    }
}

/* The level of detail of a skinned instance this frame: by how much of
 * the view's height `size` at its middle covers (level 1 under the first
 * threshold, 2 under the second, with a margin back so it doesn't
 * flicker there); the full level in another world than the camera's
 * (portal views) or without a frame. */
static uint8_t lod_level_of(const RtSkin *s, const RtMeshMats *given, const RtFrame *f, const KlyWorld *world, KlyIVec3 anchor) {
    if (!f || f->world != world || !(given->lod_size > 0)) return 0;
    KlyAabb bb = kly_skin_instance_bounds(s->inst);
    if (!(bb.min.x <= bb.max.x)) return 0;
    KlyVec3 off = kly_render_zone_offset(anchor, f->camera_cell, f->camera_local, f->cell_size);
    float d = kly_v3_len(kly_v3_add(off, kly_aabb_center(bb)));
    float cover = given->lod_size * fabsf(f->proj.m[5]) / (2.0f * fmaxf(d, 1e-3f)); /* (Vulkan's y is flipped) */
    uint8_t lv = 0;
    for (int l = 0; l < 2; ++l)
        if (given->lod_screen[l] > 0 && cover < given->lod_screen[l] * (s->lod_level > l ? 1.15f : 1.0f)) lv = (uint8_t)(l + 1);
    return lv;
}

/* Sets the materials a skinned instance's zone leaves out this frame
 * (its level of detail's), cross-fading from the last level over
 * RT_LOD_FADE_FRAMES after a change (presentation only). */
static void lod_apply(RtSkin *s, const RtMeshMats *given, const RtFrame *f, const KlyWorld *world, KlyIVec3 anchor) {
    KlyRenderZone *z = kly_skin_instance_zone(s->inst);
    if (!given) {
        s->lod_level = s->lod_from = 0, s->lod_fade = RT_LOD_FADE_FRAMES;
        kly_renderer_zone_set_materials_hidden(z, 0);
        kly_renderer_zone_set_materials_fade(z, 0, 0, 0);
        return;
    }
    uint8_t lv = lod_level_of(s, given, f, world, anchor);
    if (!s->lod_seen) s->lod_seen = true, s->lod_level = s->lod_from = lv, s->lod_fade = RT_LOD_FADE_FRAMES;
    if (lv != s->lod_level) {
        /* (a change mid-fade starts from the level that was fading in) */
        s->lod_from = s->lod_level, s->lod_level = lv, s->lod_fade = 0;
    }
    uint64_t now = given->lod_hide[lv], was = given->lod_hide[s->lod_from];
    if (s->lod_fade >= RT_LOD_FADE_FRAMES || now == was) {
        s->lod_fade = RT_LOD_FADE_FRAMES;
        kly_renderer_zone_set_materials_hidden(z, now);
        kly_renderer_zone_set_materials_fade(z, 0, 0, 0);
        return;
    }
    s->lod_fade++;
    float t = (float)s->lod_fade / (float)(RT_LOD_FADE_FRAMES + 1);
    /* drawn: what either level draws; out: the old level's parts the new
     * one leaves out, in: the new one's the old left out */
    kly_renderer_zone_set_materials_hidden(z, now & was);
    kly_renderer_zone_set_materials_fade(z, now & ~was, was & ~now, t);
}

static const RtMeshMats *mesh_mats_of(const RtAnim *a, uint64_t mesh_id) {
    kly_vec_foreach(const RtMeshMats, m, &a->mesh_mats) if (m->mesh_id == mesh_id) return m;
    return NULL;
}

static bool model_has_animation(const KlyModelView *v) {
    return v->skin_count || v->anim_count || v->morph_count;
}

static void import_assets(KlyRuntime *rt, RtAnim *a) {
    if (!rt->assets) return;
    for (uint32_t i = 0, n = kly_assets_count(rt->assets); i < n; ++i) {
        KlyAssetInfo info;
        if (!kly_assets_at(rt->assets, i, &info) || info.type != KLY_ASSET_MODEL) continue;
        KlyMappedFile f;
        if (!kly_assets_map(rt->assets, info.ref, &f)) continue;
        KlyModelView v;
        if (kly_cooked_model_view(f.data, f.size, &v) && model_has_animation(&v)) {
            kly_anim_library_import_model(a->lib, &v, info.ref);
            for (uint32_t m = 0; m < v.mesh_count; ++m) kly_map_set(&a->mesh_model, kly_anim_mesh_id(info.ref, m), info.ref);
        }
        kly_cooked_unmap(&f);
    }
}

/* An animation graph asset: its cooked binary form, else (not cooked yet,
 * or cooked before graphs had one) compiled from the source. False if it
 * isn't an animation graph. */
static bool load_graph(KlyRuntime *rt, RtAnim *a, const KlyAssetInfo *info) {
    KlyAnimGraph *g = NULL;
    KlyMappedFile f;
    if (info->cook_state == KLY_COOK_READY && kly_assets_map(rt->assets, info->ref, &f)) {
        const void *payload;
        size_t size;
        if (kly_cooked_data_view(f.data, f.size, KLY_COOKED_SHADER_KIND, &payload, &size) && kly_anim_graph_is_cooked(payload, size))
            g = kly_anim_graph_read(payload, size, NULL);
        kly_cooked_unmap(&f);
    }
    if (!g) {
        KlyStrBuf p = { 0 };
        kly_sb_appendf(&p, "%s/assets/%s", rt->project_path, info->path);
        size_t len = 0;
        char *text = kly_fs_read(kly_sb_cstr(&p), &len);
        char type[32];
        if (text && kly_shader_graph_file_type((KlyStr){ text, len }, type, sizeof type) && strcmp(type, KLY_ANIM_GRAPH_TYPE) == 0)
            g = kly_anim_graph_compile_text((KlyStr){ text, len }, kly_sb_cstr(&p));
        kly_free(text);
        kly_sb_free(&p);
    }
    if (!g) return false;
    KlyStr stem = kly_path_stem(kly_path_filename(kly_str(info->path)));
    kly_free(g->name);
    g->name = kly_strndup(stem.ptr, stem.len);
    kly_anim_library_add_graph(a->lib, info->ref, g);
    return true;
}

/* Text assets under assets/ (no cooking needed): .kanim clips and rig
 * setups, .kgraph animation graphs (cooked to their binary form with an
 * asset database), .ktimeline timelines. */
void rt_anim_load_files(KlyRuntime *rt, RtAnim *a) {
    if (!rt->project_path || !a) return;
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, rt->project_path, "assets");
    if (rt->assets) {
        kly_anim_library_load_dir_ex(a->lib, kly_sb_cstr(&dir), KLY_ANIM_LOAD_SKIP_GRAPHS);
        KlyAssetType graph = kly_assets_registered_type("kgraph");
        for (uint32_t i = 0, n = kly_assets_count(rt->assets); i < n; ++i) {
            KlyAssetInfo info;
            if (kly_assets_at(rt->assets, i, &info) && info.type == graph) load_graph(rt, a, &info);
        }
    } else {
        kly_anim_library_load_dir(a->lib, kly_sb_cstr(&dir));
    }
    kly_timeline_load_dir(a->timeline, kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    rt_anim_index_activation(a);
}

void rt_anim_asset_cooked(KlyRuntime *rt, uint64_t ref) {
    RtAnim *a = rt->anim;
    KlyAssetInfo info;
    if (!a || !rt->assets || !kly_assets_info(rt->assets, ref, &info)) return;
    if (info.type == KLY_ASSET_MODEL) {
        /* re-import: skeletons, meshes and clips replaced under their ids;
         * rigs rebind at the next tick, skin instances rebuild */
        KlyMappedFile f;
        if (!kly_assets_map(rt->assets, ref, &f)) return;
        KlyModelView v;
        if (kly_cooked_model_view(f.data, f.size, &v) && model_has_animation(&v)) {
            kly_anim_library_import_model(a->lib, &v, ref);
            for (uint32_t m = 0; m < v.mesh_count; ++m) kly_map_set(&a->mesh_model, kly_anim_mesh_id(ref, m), ref);
        }
        kly_cooked_unmap(&f);
    } else if (info.type == kly_assets_registered_type("kgraph")) {
        load_graph(rt, a, &info);
    }
}


RtAnim *rt_anim_create(KlyRuntime *rt) {
    RtAnim *a = KLY_NEW(RtAnim);
    a->lib = kly_anim_library_create();
    /* Timeline.tick, then Anim.tick (PreUpdate, in registration order): the
     * directors' overlays are this tick's */
    a->anim = kly_anim_create(&(KlyAnimDesc){ .ecs = rt->ecs, .jobs = rt->jobs, .library = a->lib, .no_system = true });
    a->timeline = kly_timeline_create(&(KlyTimelineDesc){ .ecs = rt->ecs, .anim = a->anim });
    kly_mutex_init(&a->act_lock);
    kly_anim_register_system(a->anim);
    a->q_skinned = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlySkinnedMesh), KLY_ACCESS_READ, KLY_OPER_AND }, { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND } } });
    a->q_static_vis = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyVisibility), KLY_ACCESS_READ, KLY_OPER_AND }, { KLY_ID(KlyStaticMesh), KLY_ACCESS_NONE, KLY_OPER_AND } } });
    return a;
}

void rt_anim_load_assets(KlyRuntime *rt, RtAnim *a) { import_assets(rt, a); }

static void skin_release(KlySkinGpu *g, RtSkin *s, bool all) {
    if (g && s->headless_inst) kly_skin_instance_destroy(g, s->headless_inst);
    kly_anim_mesh_destroy(s->headless);
    s->headless_inst = NULL, s->headless = NULL;
    kly_free(s->fp_joint);
    kly_free(s->fp_bone);
    s->fp_joint = NULL, s->fp_bone = NULL, s->fp_count = 0;
    if (!all) return;
    if (g && s->inst) kly_skin_instance_destroy(g, s->inst);
    s->inst = NULL;
}

void rt_anim_destroy(KlyRuntime *rt, RtAnim *a) {
    if (!a) return;
    KlySkinGpu *g = rt->render ? rt_render_skin(rt->render) : NULL;
    kly_vec_foreach(RtSkin, s, &a->skins) skin_release(g, s, true);
    kly_vec_free(&a->skins);
    kly_vec_foreach(RtMeshMats, m, &a->mesh_mats) {
        kly_free(m->mats);
        kly_free(m->kmats);
    }
    kly_vec_free(&a->mesh_mats);
    kly_query_free(rt->ecs, a->q_skinned);
    kly_query_free(rt->ecs, a->q_static_vis);
    kly_map_free(&a->hidden_static);
    kly_map_free(&a->warned_merged);
    kly_map_free(&a->act_guids);
    kly_map_free(&a->act_roles);
    kly_map_free(&a->act_self);
    kly_mutex_destroy(&a->act_lock);
    kly_timeline_destroy(a->timeline);
    kly_anim_destroy(a->anim);
    kly_anim_library_destroy(a->lib);
    kly_map_free(&a->mesh_model);
    kly_free(a);
}

KlyAnim *kly_runtime_anim(const KlyRuntime *rt) { return rt->anim ? rt->anim->anim : NULL; }
KlyAnimLibrary *kly_runtime_anim_library(const KlyRuntime *rt) { return rt->anim ? rt->anim->lib : NULL; }
KlyTimelineSystem *kly_runtime_timeline(const KlyRuntime *rt) { return rt->anim ? rt->anim->timeline : NULL; }

/* A model material's texture through the renderer's texture path (the
 * reference goes to `keys` for the instance's zone to adopt). */
static uint32_t material_texture(KlyRuntime *rt, uint64_t image, bool linear, uint64_t *keys, uint32_t *key_count) {
    KlyRenderer *rr = kly_runtime_renderer(rt);
    if (!image || !rr || !rt->render || *key_count >= 64) return KLY_BINDLESS_NONE;
    uint64_t key = 0;
    uint32_t idx = kly_scene_assets_texture(rt_render_scene(rt->render), rr, image, linear, &key);
    if (key) keys[(*key_count)++] = key;
    return idx;
}

/* Materials of the model the mesh came from: factors and textures. */
static uint32_t mesh_materials(KlyRuntime *rt, RtAnim *a, uint64_t mesh_id, KlyMaterialDesc *out, uint32_t cap,
                               uint64_t *keys, uint32_t *key_count) {
    uint64_t model;
    uint32_t n = 0;
    const RtMeshMats *given = mesh_mats_of(a, mesh_id);
    if (given) {
        for (; n < given->count && n < cap; ++n) out[n] = given->mats[n];
        return n;
    }
    KlyMappedFile f;
    if (rt->assets && kly_map_get(&a->mesh_model, mesh_id, &model) && kly_assets_map(rt->assets, model, &f)) {
        KlyModelView v;
        if (kly_cooked_model_view(f.data, f.size, &v))
            for (; n < v.material_count && n < cap; ++n) {
                const KlyCookedMaterial *m = &v.materials[n];
                out[n] = (KlyMaterialDesc){ .base_color = kly_v4(m->base_color[0], m->base_color[1], m->base_color[2], m->base_color[3]),
                                            .roughness = m->roughness, .metallic = m->metallic,
                                            .base_color_texture = KLY_BINDLESS_NONE,
                                            .flags = (m->flags & KLY_MATERIAL_DOUBLE_SIDED) ? KLY_RENDER_MATERIAL_DOUBLE_SIDED : 0,
                                            .emissive = kly_v3(m->emissive[0], m->emissive[1], m->emissive[2]),
                                            .normal_scale = m->normal_tex.scale, .occlusion_strength = m->occlusion_tex.scale,
                                            .alpha_cutoff = m->alpha_cutoff };
                out[n].base_color_texture = material_texture(rt, m->base_color_tex.image_guid, false, keys, key_count);
                struct { uint64_t image; bool linear; uint32_t bit; uint32_t *slot; } tex[4] = {
                    { m->normal_tex.image_guid, true, KLY_MATERIAL_TEX_NORMAL, &out[n].normal_texture },
                    { m->metallic_roughness_tex.image_guid, true, KLY_MATERIAL_TEX_METAL_ROUGH, &out[n].metal_rough_texture },
                    { m->emissive_tex.image_guid, false, KLY_MATERIAL_TEX_EMISSIVE, &out[n].emissive_texture },
                    { m->occlusion_tex.image_guid, true, KLY_MATERIAL_TEX_OCCLUSION, &out[n].occlusion_texture },
                };
                for (int t = 0; t < 4; t++) {
                    uint32_t idx = material_texture(rt, tex[t].image, tex[t].linear, keys, key_count);
                    if (idx == KLY_BINDLESS_NONE) continue;
                    *tex[t].slot = idx;
                    out[n].texture_mask |= tex[t].bit;
                }
            }
        kly_cooked_unmap(&f);
    }
    if (!n) out[n++] = (KlyMaterialDesc){ .base_color = kly_v4(0.7f, 0.7f, 0.7f, 1), .roughness = 0.8f,
                                          .base_color_texture = KLY_BINDLESS_NONE };
    return n;
}

/* Shader-graph materials of a skinned mesh, per material: the entity's
 * KlySkinnedMesh.material on all of them, else the given ones (character
 * slots), else what the model's glTF materials name (MKMT). */
static void mesh_kmats(KlyRuntime *rt, RtAnim *a, uint64_t mesh_id, uint64_t entity_material, uint64_t *out, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) out[i] = entity_material;
    if (entity_material) return;
    const RtMeshMats *given = mesh_mats_of(a, mesh_id);
    if (given) {
        for (uint32_t i = 0; i < n && given->kmats && i < given->count; i++) out[i] = given->kmats[i];
        return;
    }
    uint64_t model;
    KlyMappedFile f;
    if (rt->assets && kly_map_get(&a->mesh_model, mesh_id, &model) && kly_assets_map(rt->assets, model, &f)) {
        KlyModelView v;
        if (kly_cooked_model_view(f.data, f.size, &v) && v.material_kmat)
            for (uint32_t i = 0; i < n && i < v.material_count; i++) out[i] = v.material_kmat[i];
        kly_cooked_unmap(&f);
    }
}

/* Resolves shader-graph materials into the descriptors before the
 * instance is created; params/refs are what its zone takes over after. */
static void resolve_kmats(KlyRuntime *rt, const uint64_t *kmats, KlyMaterialDesc *mats, uint32_t n, KlyBuffer *params,
                          KlySceneTextureRefs *refs) {
    KlySceneAssets *lib = rt->render ? rt_render_scene(rt->render) : NULL;
    KlyRenderer *rr = kly_runtime_renderer(rt);
    for (uint32_t i = 0; i < n; i++) {
        params[i] = (KlyBuffer){ 0 };
        if (kmats[i] && lib && rr) kly_scene_material_upload(lib, rr, kmats[i], &mats[i], &params[i], refs);
    }
}

void rt_anim_refresh_materials(KlyRuntime *rt) {
    RtAnim *a = rt->anim;
    if (!a || !rt->render) return;
    kly_vec_foreach(RtSkin, s, &a->skins)
        if (s->inst) rt_render_zone_refresh(rt->render, (RtGpuZone *)kly_skin_instance_zone(s->inst));
}

static RtSkin *skin_of(RtAnim *a, KlyEntity e) {
    kly_vec_foreach(RtSkin, s, &a->skins) if (s->e == e) return s;
    return NULL;
}

/* A view's first-person eye sits in its focus entity (one without a
 * KlyCamera): -1 if e carries none, else that view's KLY_VIEW_BODY_* flags
 * (0: the body is not drawn, or the eye would look out from inside its
 * head). */
static int32_t carries_eye(const KlyRuntime *rt, KlyEntity e) {
    uint64_t guid = kly_entity_guid(rt->ecs, e);
    if (!guid) return -1;
    for (uint32_t v = 0; v < KLY_RUNTIME_MAX_VIEWS; ++v)
        if (rt->views[v].used && rt->views[v].focus_guid == guid && !kly_get(rt->ecs, e, KlyCamera) &&
            !rt_ui_creator_camera(rt, v, NULL, NULL, NULL, NULL)) /* (not while the creator looks at it) */
            return (int32_t)rt->views[v].body;
    return -1;
}

/* Lowercase name without a namespace ("mixamorig:Head" -> "head"). */
static bool is_head_bone(const char *name) {
    const char *s = name;
    for (const char *p = name; *p; ++p)
        if (*p == ':' || *p == '|') s = p + 1;
    char low[16];
    size_t n = 0;
    for (; s[n] && n + 1 < sizeof low; ++n) low[n] = (char)(s[n] >= 'A' && s[n] <= 'Z' ? s[n] - 'A' + 'a' : s[n]);
    low[n] = 0;
    return !s[n] && !strcmp(low, "head");
}

/* The mesh without its head: triangles whose three vertices are skinned
 * mostly (>= half) to the head bone or bones below it, except hanging
 * bones: below the head and not a leaf on the head itself (strands of
 * long hair, braids, ponytails; the jaw and eyes are leaves on the head).
 * Those stay in the mesh and are classified every frame by where the pose
 * puts them (hanging_shown): a strand segment the simulation has brought
 * below the neck shows, one around the head collapses. `hang` gets them
 * (mesh joint, skeleton bone; *nhang entries, owned). NULL if the skeleton
 * has no head. Same vertices, skin and morphs. */
static bool is_hanging(const KlySkeleton *s, uint32_t bone, uint32_t head) {
    const KlyBone *bb = kly_skeleton_bone(s, bone);
    if (bone == head || !kly_skeleton_is_descendant(s, bone, head)) return false;
    return bb->parent != (int32_t)head || bb->child_count > 0;
}

static KlyAnimMesh *headless_mesh(const KlyAnimMesh *m, const KlySkeleton *s, uint32_t **hang_joint, int32_t **hang_bone,
                                  uint32_t *nhang, int32_t *neck) {
    int32_t head = -1;
    *nhang = 0;
    for (uint32_t b = 0; s && b < kly_skeleton_bone_count(s) && head < 0; ++b)
        if (is_head_bone(kly_skeleton_bone(s, b)->name)) head = (int32_t)b;
    const KlyVertexSkin *skin = kly_anim_mesh_skin(m);
    uint32_t jc = kly_anim_mesh_joint_count(m);
    if (head < 0 || !skin || !jc) return NULL;
    uint32_t *jb = kly_alloc(sizeof(uint32_t) * jc);
    kly_anim_mesh_bind_joints(m, s, jb);
    uint8_t *in_head = kly_calloc(jc, 1);
    const KlyBone *hb = kly_skeleton_bone(s, (uint32_t)head);
    *neck = hb->parent;
    *hang_joint = kly_alloc(sizeof(uint32_t) * jc);
    *hang_bone = kly_alloc(sizeof(int32_t) * jc);
    for (uint32_t j = 0; j < jc; ++j) {
        if (jb[j] >= kly_skeleton_bone_count(s)) continue;
        in_head[j] = kly_skeleton_is_descendant(s, jb[j], (uint32_t)head);
        if (in_head[j] && hb->parent >= 0 && is_hanging(s, jb[j], (uint32_t)head)) {
            in_head[j] = 0;
            (*hang_joint)[*nhang] = j;
            (*hang_bone)[(*nhang)++] = (int32_t)jb[j];
        }
    }
    KlyMeshData g = kly_anim_mesh_geometry(m);
    uint8_t *hv = kly_alloc(g.vertex_count ? g.vertex_count : 1);
    for (uint32_t v = 0; v < g.vertex_count; ++v) {
        float w = 0;
        for (int k = 0; k < 4; ++k)
            if (skin[v].joints[k] < jc && in_head[skin[v].joints[k]]) w += skin[v].weights[k];
        hv[v] = w >= 0.5f;
    }
    KlySubmesh one = { 0, g.index_count, 0 };
    const KlySubmesh *subs = g.submeshes ? g.submeshes : &one;
    uint32_t nsub = g.submeshes ? g.submesh_count : 1;
    uint32_t *idx = kly_alloc(sizeof(uint32_t) * (g.index_count ? g.index_count : 1));
    KlySubmesh *ns = kly_alloc(sizeof(KlySubmesh) * (nsub ? nsub : 1));
    uint32_t ni = 0, removed = 0;
    for (uint32_t k = 0; k < nsub; ++k) {
        ns[k] = subs[k];
        ns[k].first_index = ni;
        for (uint32_t i = subs[k].first_index; i + 2 < subs[k].first_index + subs[k].index_count; i += 3) {
            const uint32_t *t = &g.indices[i];
            if (hv[t[0]] && hv[t[1]] && hv[t[2]]) {
                removed++;
                continue;
            }
            idx[ni++] = t[0], idx[ni++] = t[1], idx[ni++] = t[2];
        }
        ns[k].index_count = ni - ns[k].first_index;
    }
    const char **names = kly_alloc(sizeof(char *) * jc);
    for (uint32_t j = 0; j < jc; ++j) names[j] = kly_anim_mesh_joint_name(m, j);
    uint32_t mc = kly_anim_mesh_morph_count(m);
    KlyMorphTargetDesc *md = kly_calloc(mc ? mc : 1, sizeof(KlyMorphTargetDesc));
    for (uint32_t i = 0; i < mc; ++i) {
        const KlyMorphTarget *t = kly_anim_mesh_morph(m, i);
        md[i] = (KlyMorphTargetDesc){ .name = t->name, .count = t->count, .indices = t->indices, .positions = t->positions,
                                      .normals = t->normals, .tangents = t->tangents, .slider_min = t->slider_min,
                                      .slider_max = t->slider_max, .relative_to = -1, .default_weight = t->default_weight,
                                      .driver_count = t->driver_count };
        for (uint32_t k = 0; k < t->driver_count && k < KLY_MORPH_MAX_DRIVERS; ++k) md[i].drivers[k] = t->drivers[k];
    }
    g.indices = idx;
    g.index_count = ni;
    g.submeshes = ns;
    g.submesh_count = nsub;
    KlyAnimMesh *out = removed ? kly_anim_mesh_create(&(KlyAnimMeshDesc){
                                     .name = "headless", .id = kly_hash_combine(kly_anim_mesh_key(m), kly_hash_cstr("headless")),
                                     .geometry = g, .skin = skin, .joints = { jc, names, kly_anim_mesh_inverse_binds(m) },
                                     .morphs = md, .morph_count = mc })
                               : NULL;
    kly_free(md);
    kly_free(names);
    kly_free(idx);
    kly_free(ns);
    kly_free(hv);
    kly_free(in_head);
    kly_free(jb);
    if (!out) {
        kly_free(*hang_joint);
        kly_free(*hang_bone);
        *hang_joint = NULL, *hang_bone = NULL, *nhang = 0;
    }
    return out;
}

/* A hanging bone shows in the headless body while its posed segment (its
 * joint and its tip: the first child's joint, else its tail) is below the
 * posed neck joint, along the model's up. */
static bool hanging_shown(const KlySkeleton *s, const KlyMat4 *models, uint32_t n, uint32_t bone, int32_t neck, KlyVec3 *tip) {
    const KlyBone *bb = kly_skeleton_bone(s, bone);
    KlyVec3 at = kly_v3(models[bone].m[12], models[bone].m[13], models[bone].m[14]);
    uint32_t child = bb->child_count ? kly_skeleton_children(s)[bb->first_child] : UINT32_MAX;
    *tip = child < n ? kly_v3(models[child].m[12], models[child].m[13], models[child].m[14]) : kly_mat4_mul_point(models[bone], bb->tail);
    float neck_y = models[neck].m[13];
    return at.y < neck_y && tip->y < neck_y;
}

/* The headless palette: hanging bones above the neck this frame collapse
 * onto their tip (their triangles vanish, a segment below keeps its
 * blend to the tip). Returns how many show. */
static uint32_t headless_palette(RtAnim *a, const RtSkin *s, const KlySkeleton *sk, KlyMat4 obj, KlyMat4 *zp, uint32_t jc) {
    uint32_t n = 0, shown = 0;
    const KlyMat4 *models = kly_anim_bone_models(a->anim, s->e, &n);
    if (!models || !sk || s->fp_neck < 0 || (uint32_t)s->fp_neck >= n) return 0;
    for (uint32_t i = 0; i < s->fp_count; ++i) {
        uint32_t j = s->fp_joint[i], b = (uint32_t)s->fp_bone[i];
        if (j >= jc || b >= n) continue;
        KlyVec3 tip;
        if (hanging_shown(sk, models, n, b, s->fp_neck, &tip)) {
            shown++;
            continue;
        }
        KlyVec3 c = kly_mat4_mul_point(obj, tip);
        KlyMat4 z = { { 0 } };
        z.m[12] = c.x, z.m[13] = c.y, z.m[14] = c.z, z.m[15] = 1.0f;
        zp[j] = z;
    }
    return shown;
}

/* A skin instance of `mesh` (the entity's, or its headless copy) with the
 * materials the entity's mesh id draws with. */
static KlySkinInstance *make_instance(KlyRuntime *rt, RtAnim *a, KlySkinGpu *g, const KlyAnimMesh *mesh, const KlySkinnedMesh *smi,
                                      const RtMeshMats *given) {
    KlyMaterialDesc mats[16];
    uint64_t keys[64];
    uint32_t key_count = 0;
    uint32_t mc = mesh_materials(rt, a, (*smi).mesh, mats, 16, keys, &key_count);
    /* shader-graph materials: the entity's, the character's slots or the glTF's */
    uint64_t kmats[16];
    KlyBuffer params[16];
    KlySceneTextureRefs mrefs = { 0 };
    mesh_kmats(rt, a, (*smi).mesh, (*smi).material, kmats, mc);
    resolve_kmats(rt, kmats, mats, mc, params, &mrefs);
    /* a mesh with centres of rotation (characters) skins with them */
    KlySkinningMode mode = kly_anim_mesh_centers(mesh) ? KLY_SKINNING_CENTER_OF_ROTATION
                           : (*smi).dual_quaternion ? KLY_SKINNING_DUAL_QUATERNION : KLY_SKINNING_LINEAR;
    KlySkinInstance *inst = kly_skin_instance_create(g, mesh, mats, mc, mode);
    KlyRenderZone *iz = inst ? kly_skin_instance_zone(inst) : NULL;
    for (uint32_t k = 0; k < mc; ++k) {
        if (iz) kly_renderer_zone_adopt_material_params(iz, k, params[k]);
        else if (params[k].id && kly_runtime_renderer(rt)) kly_rhi_buffer_destroy(kly_renderer_rhi(kly_runtime_renderer(rt)), params[k]);
    }
    if (iz) {
        kly_renderer_zone_set_material_keys(iz, kmats, mc);
        kly_renderer_zone_adopt_textures(iz, mrefs.keys, mrefs.count);
    } else {
        for (uint32_t k = 0; k < mrefs.count; ++k) kly_renderer_texture_release(kly_runtime_renderer(rt), mrefs.keys[k]);
    }
    kly_free(mrefs.keys);
    KlyRenderer *rr = kly_runtime_renderer(rt);
    /* the instance's zone holds its own references to the model's textures,
     * so texture streaming sees what it draws */
    if (key_count) {
        if (inst) kly_renderer_zone_adopt_textures(kly_skin_instance_zone(inst), keys, key_count);
        else if (rr)
            for (uint32_t k = 0; k < key_count; ++k) kly_renderer_texture_release(rr, keys[k]);
    }
    if (inst && given && rr && given->texture_count) {
        for (uint32_t k = 0; k < given->texture_count; ++k) kly_renderer_texture_acquire(rr, given->textures[k], NULL);
        kly_renderer_zone_adopt_textures(kly_skin_instance_zone(inst), given->textures, given->texture_count);
    }
    return inst;
}

/* Hides or shows an entity's static mesh in its zone's batch: its
 * instances, or where it was merged into the zone's geometry, its vertex
 * ranges (kly_renderer_zone_set_entity_hidden). How many instances it has
 * (*merged: whether merged ranges were found instead); UINT32_MAX when the
 * zone isn't drawn yet. */
static uint32_t static_set_hidden(KlyRuntime *rt, uint64_t zone_key, uint64_t guid, bool hidden, bool *merged) {
    uint64_t gz;
    *merged = false;
    if (!kly_map_get(&rt->render_zones, zone_key, &gz)) return UINT32_MAX; /* not drawn (yet) */
    KlyRenderZone *z = (KlyRenderZone *)(uintptr_t)gz;
    uint32_t idx[16];
    uint32_t n = kly_renderer_zone_instances_of(z, guid, idx, 16);
    for (uint32_t k = 0; k < n && k < 16; ++k) kly_renderer_zone_set_instance_hidden(z, idx[k], hidden);
    *merged = kly_renderer_zone_set_entity_hidden(z, guid, hidden) != 0;
    return n;
}

/* Static meshes batched into their zone honour KlyVisibility (timeline
 * activation tracks) from the frame they are hidden. Zone cooks give an
 * instance of its own to every entity that may be hidden: an authored
 * KlyVisibility, an activation track's fixed GUID, a role bound to an
 * activation track by a director in the zone, a director whose timeline
 * activates its own entity (runtime_loader.c); those hide through
 * per-instance visibility. Anything else (a director in another zone, a
 * binding made at run time, game code) is merged into the zone's
 * geometry: its vertex ranges are collapsed on the GPU in place
 * (kly_renderer_zone_set_entity_hidden) and restored byte for byte when
 * shown, and its GUID joins the cook targets, so the zone's next cook
 * (when it loads again) gives it an instance of its own. */
static void static_visibility(KlyRuntime *rt, RtAnim *a) {
    KlyMap now = { 0 };
    KlyIter it = kly_query_iter(rt->ecs, a->q_static_vis);
    while (kly_query_next(&it)) {
        const KlyVisibility *vis = kly_field(&it, KlyVisibility, 0);
        for (uint32_t i = 0; i < it.count; ++i) {
            if (vis[i].visible || rt_entity_moves(rt, it.entities[i])) continue; /* movers hide themselves (runtime_movers.c) */
            uint64_t guid = kly_entity_guid(rt->ecs, it.entities[i]);
            RtWorld *rw;
            KlyZoneRef ref;
            if (!guid || !rt_zone_of_entity(rt, kly_target(rt->ecs, it.entities[i], KLY_ID(InZone), 0), &rw, &ref)) continue;
            kly_map_set(&now, guid, ref.key);
        }
    }
    for (uint32_t i = 0; i < a->hidden_static.count; ++i) {
        uint64_t zone;
        bool merged;
        if (!kly_map_get(&now, a->hidden_static.keys[i], &zone) || zone != a->hidden_static.values[i])
            static_set_hidden(rt, a->hidden_static.values[i], a->hidden_static.keys[i], false, &merged);
    }
    a->n_static_hidden_drawn = a->n_static_hidden_merged = 0;
    for (uint32_t i = 0; i < now.count; ++i) {
        bool merged;
        uint32_t n = static_set_hidden(rt, now.values[i], now.keys[i], true, &merged);
        a->n_static_hidden_drawn += n != 0 && n != UINT32_MAX;
        a->n_static_hidden_merged += merged;
        if (merged && kly_map_set(&a->warned_merged, now.keys[i], 1)) {
            kly_mutex_lock(&a->act_lock);
            kly_map_set(&a->act_guids, now.keys[i], 1); /* hideable by instance from its zone's next cook */
            kly_mutex_unlock(&a->act_lock);
        }
    }
    kly_map_free(&a->hidden_static);
    a->hidden_static = now;
}

void rt_anim_draw_zones(KlyRuntime *rt, const RtFrame *f, RtDrawZoneVec *out) {
    RtAnim *a = rt->anim;
    if (!a || !rt->render) return;
    static_visibility(rt, a);
    KlySkinGpu *g = rt_render_skin(rt->render);
    if (!g) return;
    kly_anim_present(a->anim, kly_runtime_alpha(rt));
    kly_vec_foreach(RtSkin, s, &a->skins) s->seen = false;
    a->n_skinned = a->n_own_shadow = a->n_own_headless = a->n_own_tris = a->n_far = a->n_farthest = 0;
    a->n_own_hanging = a->n_own_hanging_shown = 0;
    KlyIter it = kly_query_iter(rt->ecs, a->q_skinned);
    while (kly_query_next(&it)) {
        const KlySkinnedMesh *sm = kly_field(&it, KlySkinnedMesh, 0);
        const KlyTransform *t = kly_field(&it, KlyTransform, 1);
        for (uint32_t i = 0; i < it.count; ++i) {
            KlyEntity e = it.entities[i];
            int32_t body = carries_eye(rt, e);
            if (body == 0) continue;
            RtWorld *rw;
            KlyZoneRef ref;
            if (!rt_zone_of_entity(rt, kly_target(rt->ecs, e, KLY_ID(InZone), 0), &rw, &ref)) continue;
            const KlyAnimMesh *mesh = kly_anim_library_mesh(a->lib, sm[i].mesh);
            if (!mesh) continue;
            const KlyVisibility *vis = kly_get(rt->ecs, e, KlyVisibility);
            if (vis && !vis->visible) continue; /* hidden (timeline activation tracks) */
            RtSkin *s = skin_of(a, e);
            const RtMeshMats *given = mesh_mats_of(a, sm[i].mesh);
            uint64_t rev = given ? given->rev : 0;
            /* a new mesh under the id (re-import, re-bake) or new materials */
            /* (re-baked in place, kly_anim_mesh_assign: the instance uploads what
             * changed itself; a headless copy is made again) */
            uint64_t serial = kly_anim_mesh_revision(mesh).serial;
            if (s && s->mesh_serial == serial && s->mesh_hash != kly_anim_mesh_hash(mesh)) {
                skin_release(g, s, false);
                s->mesh_hash = kly_anim_mesh_hash(mesh);
            }
            if (s && (s->mesh_id != sm[i].mesh || s->mesh_serial != serial || s->mat_rev != rev ||
                      s->material != sm[i].material))
                skin_release(g, s, true);
            if (!s) {
                kly_vec_push(&a->skins, ((RtSkin){ .e = e }));
                s = &kly_vec_last(&a->skins);
            }
            if (!s->inst) {
                s->inst = make_instance(rt, a, g, mesh, &sm[i], given);
                s->material = sm[i].material;
                s->mesh_id = sm[i].mesh;
                s->mesh = mesh;
                s->mesh_serial = serial;
                s->mesh_hash = kly_anim_mesh_hash(mesh);
                s->mat_rev = rev;
                if (!s->inst) continue;
            }
            s->seen = true;
            uint32_t jc, mc;
            const KlyMat4 *pal = kly_anim_palette_of(a->anim, e, &jc);
            const float *w = kly_anim_morphs_of(a->anim, e, &mc);
            /* palette: mesh -> the entity's local space; then zone space */
            KlyMat4 obj = kly_transform_matrix(t[i]);
            KlyMat4 local[64];
            KlyMat4 *zp = jc <= 64 ? local : (KlyMat4 *)kly_alloc(sizeof(KlyMat4) * jc);
            for (uint32_t j = 0; j < jc; ++j) zp[j] = kly_mat4_mul(obj, pal[j]);
            if (!pal) {
                jc = 1;
                zp[0] = obj;
            }
            kly_skin_instance_update(s->inst, zp, w);
            lod_apply(s, given, f, rw->world, ref.anchor);
            a->n_far += s->lod_level > 0;
            a->n_farthest += s->lod_level > 1;
            /* first person: the whole body (shadow, portals) and the headless one */
            uint8_t own = RT_OWN_NONE;
            bool headless = body > 0 && (body & KLY_VIEW_BODY_HEADLESS);
            if (body > 0) own = (body & KLY_VIEW_BODY_SHADOW) ? RT_OWN_SHADOW : RT_OWN_PORTAL;
            const KlyAnimRig *rc = headless ? kly_get(rt->ecs, sm[i].rig ? (KlyEntity)sm[i].rig : e, KlyAnimRig) : NULL;
            const KlySkeleton *sk = rc ? kly_anim_library_skeleton(a->lib, rc->skeleton) : NULL;
            if (headless && !s->headless_inst) {
                if (!s->headless) s->headless = headless_mesh(mesh, sk, &s->fp_joint, &s->fp_bone, &s->fp_count, &s->fp_neck);
                if (s->headless) s->headless_inst = make_instance(rt, a, g, s->headless, &sm[i], given);
            } else if (!headless && s->headless_inst) {
                skin_release(g, s, false);
            }
            if (headless && s->headless_inst) {
                if (s->fp_count && pal) {
                    /* hanging bones classified by this frame's pose (presentation only) */
                    KlyMat4 hlocal[64];
                    KlyMat4 *hp = jc <= 64 ? hlocal : (KlyMat4 *)kly_alloc(sizeof(KlyMat4) * jc);
                    memcpy(hp, zp, sizeof(KlyMat4) * jc);
                    a->n_own_hanging += s->fp_count;
                    a->n_own_hanging_shown += headless_palette(a, s, sk, obj, hp, jc);
                    kly_skin_instance_update(s->headless_inst, hp, w);
                    if (hp != hlocal) kly_free(hp);
                } else {
                    kly_skin_instance_update(s->headless_inst, zp, w);
                }
                kly_renderer_zone_set_materials_hidden(kly_skin_instance_zone(s->headless_inst), given ? given->lod_hide[s->lod_level] : 0);
                kly_vec_push(out, ((RtDrawZone){ .world = rw->world, .zone = (RtGpuZone *)kly_skin_instance_zone(s->headless_inst),
                                                 .origin_cell = ref.anchor,
                                                 .own = (body & KLY_VIEW_BODY_SHADOW) ? RT_OWN_HEADLESS_LIT : RT_OWN_HEADLESS }));
                if (!(body & KLY_VIEW_BODY_SHADOW)) own = RT_OWN_PORTAL; /* the headless body casts its own */
                a->n_own_headless++;
                a->n_own_tris += kly_anim_mesh_geometry(s->headless).index_count / 3;
            }
            a->n_skinned++;
            a->n_own_shadow += own == RT_OWN_SHADOW;
            if (zp != local) kly_free(zp);
            RtDrawZone dz = { rw->world, (RtGpuZone *)kly_skin_instance_zone(s->inst), ref.anchor, 0.0f, false };
            dz.own = own;
            /* partly through a portal: cut at the plane, the rest drawn on the far side */
            KlyPortalGhostView gv;
            if (rt->portals && kly_portal_ghost_view(rt->portals, e, &gv)) {
                dz.clip = true;
                dz.plane = gv.near_plane;
                RtDrawZone ghost = { gv.world, dz.zone, gv.zone.anchor, 0.0f, false };
                ghost.own = own;
                ghost.placed = true;
                ghost.place_slot = gv.portal;
                ghost.placement = kly_mat4_mul(kly_mat4_translate(gv.xf.pos), kly_mat4_from_quat(gv.xf.rot));
                ghost.clip = true;
                ghost.plane = gv.far_plane;
                kly_vec_push(out, ghost);
            }
            kly_vec_push(out, dz);
        }
    }
    /* drop instances of entities that went away */
    uint32_t n = 0;
    for (uint32_t i = 0; i < a->skins.len; ++i) {
        if (a->skins.data[i].seen) a->skins.data[n++] = a->skins.data[i];
        else skin_release(g, &a->skins.data[i], true);
    }
    a->skins.len = n;
}
