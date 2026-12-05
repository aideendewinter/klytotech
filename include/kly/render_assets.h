/* Klytotech — renderer data from cooked assets.
 *
 * KlySceneAssets maps every cooked model of an asset database by GUID and
 * turns lists of mesh instances into what the renderer draws:
 *
 *   CPU, any thread   kly_scene_cook: zone batch (render.h) plus a material
 *                     table whose textures are asset GUIDs; HLOD bakes from
 *                     instances or from child bakes.
 *   main thread       kly_scene_upload: the GPU zone. Textures are looked up
 *                     by GUID (kly_renderer_texture_acquire), uploaded on
 *                     first use (all mips, or streamed from the mapped
 *                     cooked image by a streaming renderer), and referenced
 *                     by the zone, so they stay resident exactly while a
 *                     resident zone uses them.
 *
 * The runtime and the editor both draw through it, so a zone looks the
 * same in both. Colour textures (base colour, emissive) are sampled as
 * sRGB and data textures (normal, metallic-roughness, occlusion) as linear,
 * whatever the image was cooked as (the bytes are reinterpreted, not
 * converted); the two uses are resident separately.
 *
 * Shader-graph materials (kly/material.h): an instance may name a material
 * asset (.kmat) drawn on all of its submeshes instead of the model's own
 * materials, and a glTF material may name one in its extras
 * (`"kly_material": "water.kmat"`, resolved at import, assets.h MKMT),
 * drawn on the primitives that use it. The library maps every cooked .kmat and shader graph with the
 * models (refresh); kly_scene_upload registers each graph's compiled shader
 * with the renderer under the graph's GUID (replacing it when its code
 * changed, so recooked graphs hot-swap) and builds one parameter block per
 * material, owned by the zone. A graph without compiled code (no slangc,
 * a failed compile) draws with its fallback factors through the built-in
 * shader. The editor can override a graph's compiled data and a material's
 * values before they are saved (live editing). */
#ifndef KLY_RENDER_ASSETS_H
#define KLY_RENDER_ASSETS_H

#include "assets.h"
#include "material.h"
#include "render.h"

KLY_EXTERN_C_BEGIN

typedef struct KlySceneAssets KlySceneAssets;
typedef struct KlySceneBatch KlySceneBatch; /* geometry + materials, CPU */
typedef struct KlySceneHlod KlySceneHlod;   /* one baked HLOD level */

/* Mesh `mesh` of the model asset `model`, placed in zone (or node) space. */
typedef struct KlySceneInstance {
    uint64_t model;
    uint32_t mesh;
    KlyMat4 transform;
    uint64_t entity_guid; /* 0 for tiles */
    uint64_t material;    /* .kmat asset drawn on every submesh; 0 = the model's materials */
    bool own_instance;    /* never merged: hideable on its own (KlyCookInstance.own_instance) */
} KlySceneInstance;

/* Maps the cooked models of `db` (NULL: none). The database must outlive
 * the library: images are mapped from it when first uploaded. */
KlySceneAssets *kly_scene_assets_create(KlyAssetDb *db);
void kly_scene_assets_destroy(KlySceneAssets *a);
/* Maps models cooked since creation and remaps models recooked since they
 * were mapped (hot reload; main thread). Zones uploaded before keep drawing
 * the old geometry until they are recooked. Returns how many were added or
 * remapped. Textures are keyed by image GUID and cook key, so a recooked
 * image uploads as a new texture on the next kly_scene_upload. */
uint32_t kly_scene_assets_refresh(KlySceneAssets *a);
/* Re-reads only recooked shader graphs, material files and image paths
 * (runtime hot reload). Both refreshes are safe while cooks and bakes run
 * on job threads: they publish a new snapshot (see "any thread"). */
uint32_t kly_scene_assets_refresh_materials(KlySceneAssets *a);
bool kly_scene_assets_has_model(const KlySceneAssets *a, uint64_t model);
uint32_t kly_scene_assets_model_count(const KlySceneAssets *a);
/* Shader-graph materials known to the library (cooked, or overridden). */
bool kly_scene_assets_has_material(const KlySceneAssets *a, uint64_t material);
const KlyMaterialFile *kly_scene_assets_material(const KlySceneAssets *a, uint64_t material);
const KlyMaterialShaderData *kly_scene_assets_shader(const KlySceneAssets *a, uint64_t graph);
/* Shader graphs known to the library, in the order they were first mapped. */
uint32_t kly_scene_assets_shader_count(const KlySceneAssets *a);
uint64_t kly_scene_assets_shader_at(const KlySceneAssets *a, uint32_t i);
/* Live editing (main thread): replace a graph's compiled data or a
 * material's file until the next recook of that asset (NULL drops the
 * override). Cooks started after the call see the new fallbacks and
 * flags; dropping an override takes effect at the next refresh. Zones pick
 * the changes up when they are uploaded again;
 * shader code alone swaps at the next kly_scene_upload or with
 * kly_scene_assets_apply_shader. */
void kly_scene_assets_set_shader(KlySceneAssets *a, uint64_t graph, const KlyMaterialShaderData *d);
void kly_scene_assets_set_material(KlySceneAssets *a, uint64_t material, const KlyMaterialFile *m);
/* Registers (or swaps) a graph's shader with the renderer; returns its
 * handle, 0 when the graph is unknown. Without compiled code the shader is
 * cleared (its materials fall back). */
uint32_t kly_scene_assets_apply_shader(KlySceneAssets *a, KlyRenderer *r, uint64_t graph);
/* Bumped whenever material or shader data changes (refresh or overrides). */
uint64_t kly_scene_assets_material_generation(const KlySceneAssets *a);

/* Local bounds of a mesh of a model (false if unknown). */
bool kly_scene_assets_mesh_bounds(const KlySceneAssets *a, uint64_t model, uint32_t mesh, KlyAabb *out);

/* ---- any thread ----
 * Cooks and bakes read an immutable snapshot of the mapped models, cooked
 * images and shader-graph materials (each .kmat's table entry: its graph's
 * fallback factors and pipeline flags), taken when they start: a refresh,
 * a recook or a live override while they run publishes a new snapshot and
 * leaves theirs mapped until they finish. */

/* NULL when nothing in the list has geometry. */
KlySceneBatch *kly_scene_cook(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count);
const KlyZoneBatch *kly_scene_batch_geometry(const KlySceneBatch *b);
uint32_t kly_scene_batch_texture_count(const KlySceneBatch *b); /* distinct texture uses */
size_t kly_scene_batch_bytes(const KlySceneBatch *b);
void kly_scene_batch_free(KlySceneBatch *b);

/* Raw geometry baked alongside the instances (terrain, foliage): node
 * space, one colour each. */
typedef struct KlySceneMeshPart {
    const KlyVec3 *positions, *normals;
    const KlyVec2 *uvs;
    uint32_t vertex_count;
    const uint32_t *indices;
    uint32_t index_count;
    KlyVec4 color;
    /* a base colour image (times `color`) the part maps with its uvs
     * (width 0 = none), cut out where its alpha is below one half with
     * `cutout` (foliage cards) */
    KlyAtlasImage base;
    bool cutout;
} KlySceneMeshPart;

/* Level 0 from instances (node space) and optional raw parts, or a parent
 * from its children's meshes moved by offsets[i] into the parent's space.
 * NULL = empty. */
KlySceneHlod *kly_scene_hlod_bake(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count);
KlySceneHlod *kly_scene_hlod_bake_parts(const KlySceneAssets *a, const KlySceneInstance *inst, uint32_t count,
                                        const KlySceneMeshPart *parts, uint32_t part_count);
KlySceneHlod *kly_scene_hlod_bake_parent(KlySceneHlod *const *children, const KlyVec3 *offsets, uint32_t count);
KlySceneBatch *kly_scene_hlod_batch(const KlySceneHlod *h);
float kly_scene_hlod_error(const KlySceneHlod *h);
void kly_scene_hlod_free(KlySceneHlod *h);
/* An HLOD whose atlas still has shader-graph triangles to bake on the GPU
 * (KlyHlodAtlas.gpu). Parents bake from their children's atlases, so they
 * should wait until no child is pending (bake bottom-up): then a parent's
 * atlas is the same whatever order nodes were baked and uploaded in. */
bool kly_scene_hlod_gpu_pending(const KlySceneHlod *h);
/* Content hash (mesh, atlas images, pending): tests compare bakes with it. */
uint64_t kly_scene_hlod_hash(const KlySceneHlod *h);
/* Main thread: a copy of a pending HLOD with its shader-graph triangles
 * baked on the GPU (kly_hlod_atlas_bake_gpu: textures read whole), or
 * with the fallback factors made final when no shader can run. Never
 * pending. NULL when h isn't pending. */
KlySceneHlod *kly_scene_hlod_bake_gpu(KlySceneAssets *a, KlyRenderer *r, const KlySceneHlod *h);

/* ---- main thread ---- */

/* Uploads geometry and materials and acquires the textures. Materials
 * keep their .kmat GUID as the zone's material key. */
KlyRenderZone *kly_scene_upload(KlySceneAssets *a, KlyRenderer *r, const KlySceneBatch *b);
/* One reference to the texture of a cooked image, through the same path
 * zones use (keyed by GUID and cook, streamed from the mapped file):
 * returns the bindless index (KLY_BINDLESS_NONE if it can't be loaded) and
 * the renderer key to release or hand to kly_renderer_zone_adopt_textures
 * (0 when none was taken). Main thread. */
uint32_t kly_scene_assets_texture(KlySceneAssets *a, KlyRenderer *r, uint64_t image, bool linear, uint64_t *key);
/* A moon's shape for the sky (KlySkyBody.shape): its mesh asset's (a
 * cooked model of db) or its seeded lumps (kly_celestial_shape_*), baked
 * once and kept by the renderer; NONE for a plain sphere or a mesh that
 * can't be loaded. Main thread. */
uint32_t kly_sky_moon_shape(KlyRenderer *r, const KlyAssetDb *db, const KlyCelestialMoon *m);

/* Rebuilds the shader-graph materials of an uploaded zone from the
 * library's current data (after kly_scene_assets_refresh_materials or an
 * editor override): shader handles and parameter blocks, so .kmat edits
 * reach zones that are already loaded. Pipeline flags (blend mode, double
 * sidedness) keep what the zone was cooked with until it is cooked again.
 * Returns how many materials were rebuilt. */
uint32_t kly_scene_zone_refresh_materials(KlySceneAssets *a, KlyRenderer *r, KlyRenderZone *z);

/* Texture references taken for a material (keys for kly_renderer_zone_adopt_textures). */
typedef struct KlySceneTextureRefs {
    uint64_t *keys; /* kly_free */
    uint32_t count, cap;
} KlySceneTextureRefs;

/* A shader-graph material for geometry uploaded elsewhere (skinned meshes,
 * characters; main thread): d becomes the graph's fallback factors and
 * pipeline flags with its shader handle and parameter block index; the
 * caller's zone takes over *params (kly_renderer_zone_adopt_material_params)
 * and the texture references appended to refs (kly_renderer_zone_adopt_textures;
 * NULL releases them). False (d untouched) when the material is unknown. */
bool kly_scene_material_upload(KlySceneAssets *a, KlyRenderer *r, uint64_t kmat, KlyMaterialDesc *d, KlyBuffer *params,
                               KlySceneTextureRefs *refs);

KLY_EXTERN_C_END

#endif
