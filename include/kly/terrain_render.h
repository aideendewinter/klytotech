/* Klytotech — terrain drawing.
 *
 * A KlyTerrainRenderer keeps GPU copies of a terrain's resident tiles (one
 * vertex buffer of chunk grids, splat weight textures and a hole texture
 * each) and of its foliage, and adds render graph passes that draw them
 * into an existing view's colour and depth targets:
 *
 * - Incremental: only chunks whose revision changed are rebuilt and
 *   uploaded (a brush dab touches a handful), textures only when their
 *   splat / hole revision changed.
 * - Chunked LOD (kly_terrain_select_lods) with stitched edges: crack-free
 *   between levels and across tiles; chunks are frustum culled.
 * - The Slang shader (shaders/terrain.slang) blends up to eight splat
 *   layers, each painted in its style (KlyTerrainStyle: a procedural
 *   painterly texture and normal map tinted by its colour) or plain, and
 *   discards fragments over hole triangles, by the same rule as the
 *   physics heightfield.
 * - Foliage is drawn instanced per zone, type, variant and level of
 *   detail: the built-in shapes are procedural plants (kly/procgen.h)
 *   with painterly cut-out cards, or a type's model (KlyFoliageMesh).
 *   Instances are culled in 16 m runs; each level keeps the instances in
 *   its distance band, neighbouring levels cross-fade dithered (resolved
 *   by temporal AA), and the far end fades out the same way. Plants sway
 *   in the terrain's wind (KlyTerrainWind; presentation time, a pure
 *   function of it: two draws at the same time are the same bytes) in
 *   every pass, so depth, shadows and colour agree, and the velocity pass
 *   writes their motion. Generated textures and shapes are made once per
 *   renderer (deterministic).
 * - Lighting: on its own the terrain is lit by a plain sun and ambient.
 *   Inside the renderer's FULL path (its view hook, kly/render.h) it takes
 *   part in the lighting pipeline instead: kly_terrain_render_add_depth in
 *   the depth pre-pass (ambient occlusion, fog and occlusion culling see
 *   it), kly_terrain_render_add_shadows into the sun cascades (terrain and
 *   foliage cast), and kly_terrain_render_add with KlyTerrainView.lighting
 *   to receive the cascaded sun shadows, the clustered point/spot lights
 *   with their shadows and the screen-space AO.
 *
 * Coordinates are camera-relative like the renderer's: `camera` is the
 * camera's world position and the view matrix has no translation.
 * Presentation only, main thread. Kept apart from kly/terrain.h because
 * the RHI headers can't share a translation unit with the ECS headers. */
#ifndef KLY_TERRAIN_RENDER_H
#define KLY_TERRAIN_RENDER_H

#include "render_graph.h"
#include "terrain.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyTerrainRenderer KlyTerrainRenderer;

KlyTerrainRenderer *kly_terrain_renderer_create(KlyRhi *rhi, KlyFormat color_format, KlyFormat depth_format);
void kly_terrain_renderer_destroy(KlyTerrainRenderer *r);
/* Drops the GPU copies of a terrain (call before destroying it). */
void kly_terrain_renderer_release(KlyTerrainRenderer *r, const KlyTerrain *t);

/* The renderer's lighting resources for one view (from its hook context,
 * kly/render.h KlyRenderHookContext). `view_constants` holds the view's
 * constants as shaders/render_common.slang lays them out (VIEW_*); the lit
 * passes read it and declare reads of every non-zero resource here. */
typedef struct KlyTerrainLighting {
    KlyRgBuffer view_constants;
    KlyRgBuffer lights, cluster_counts, cluster_indices, shadow_tiles;
    KlyRgTexture sun_shadows, local_shadows, ao;
} KlyTerrainLighting;

/* A splat layer drawn with a shader-graph material (lit views only): the
 * runtime fills these from the terrain's layer settings and the renderer
 * (kly/render.h kly_renderer_terrain_layer_pipeline, _material_table).
 * Layers blend surfaces, not lit results: each material layer's surface
 * (base colour, normal, metallic, roughness, occlusion, emission, from the
 * material contract) is weighted by the layer's share of the splat weights
 * and added into five surface targets (four KLY_TERRAIN_SURFACE_FORMAT and
 * the toon share, KLY_TERRAIN_SURFACE_SHARE_FORMAT; the view's size), the
 * terrain's own layers add theirs (a rough dielectric with the geometric
 * normal), and the blend is lit once with the renderer's lighting
 * (lighting.slang lit_color, what mesh materials end in), twice where
 * toon and smooth layers meet (each shading, mixed by the toon share). A layer whose pipeline is 0 (shader not available yet) keeps its
 * colour (the fallback). Vertex offsets: the static part of a layer's
 * offset that the terrain's offsets hold (kly_terrain_set_offsets,
 * evaluated on the CPU) is in the tile vertices themselves, heights and
 * normals: the drawn surface is the one physics collides with, foliage
 * stands on and HLODs are made of. What the GPU adds on top (offset_pipeline,
 * weighted by the layer's share at each vertex, in every pass of the frame
 * from the first call that lists it: the runtime lists the materials in
 * every hook stage) is the rest: the animated part (time, camera, view;
 * animated_offset), evaluated on the static surface, or the whole offset
 * of a layer the terrain's offsets don't hold (a static part only the GPU
 * can evaluate, or offsets not set). Toon and unlit materials blend as
 * metallic-roughness (unlit: their colour as emission). */
#define KLY_TERRAIN_SURFACE_FORMAT KLY_FORMAT_RGBA16_FLOAT
#define KLY_TERRAIN_SURFACE_SHARE_FORMAT KLY_FORMAT_R16_FLOAT /* the fifth target: toon layers' share */
typedef struct KlyTerrainLayerMaterial {
    uint32_t layer;           /* splat layer, < KLY_TERRAIN_MAX_LAYERS */
    KlyPipeline pipeline;     /* the material's terrain-layer pipeline; 0 = draw the layer's colour */
    KlyPipeline offset_pipeline; /* its vertex offset (kly_renderer_terrain_offset_pipeline); 0 = none */
    bool animated_offset;     /* the offset has an animated part (KLY_MATERIAL_SHADER_ANIMATED_OFFSET) */
    uint32_t materials;       /* bindless material table (the renderer's GPU layout) */
    uint32_t material;        /* index in it */
    uint32_t sampler;         /* material sampler (kly_renderer_draw_sampler) */
    uint32_t textures;        /* streamed-texture residency table (NONE = none) */
} KlyTerrainLayerMaterial;

/* A foliage type drawn with a shader-graph material (the renderer's
 * kly_renderer_foliage_pipeline): its instances are drawn with the material
 * instead of the type's colour in lit views. An alpha-clipped material also
 * cuts them in depth and shadow passes (depth_pipeline / shadow_pipeline,
 * kly_renderer_foliage_depth_pipeline; they read the renderer's view
 * constants: KlyTerrainView.view_constants for depth, each shadow view's
 * KlyTerrainShadowView.view_constants); otherwise, or without those
 * constants, those passes draw the plain shapes (the same positions). */
typedef struct KlyFoliageMaterial {
    uint32_t type;            /* foliage type, < KLY_TERRAIN_MAX_FOLIAGE */
    KlyPipeline pipeline;     /* 0 = the type's colour */
    uint32_t materials, material, sampler, textures; /* as KlyTerrainLayerMaterial */
    KlyPipeline depth_pipeline, shadow_pipeline; /* 0 = the plain shapes */
    /* motion vectors of the terrain's wind and the material's animated
     * offset (kly_renderer_foliage_velocity_pipeline), drawn by
     * kly_terrain_render_add_velocity; 0 = none (the shapes move with the
     * camera only) */
    KlyPipeline velocity_pipeline;
} KlyFoliageMaterial;

typedef struct KlyTerrainView {
    KlyMat4 view, proj;       /* camera-relative: the view has no translation */
    KlyDVec3 camera;          /* world position (metres) */
    KlyVec3 sun_direction;    /* towards the light; 0 = the renderer's default */
    KlyVec3 sun_color, ambient;
    KlyTerrainLodParams lod;
    float foliage_distance;   /* foliage beyond this isn't drawn; 0 = 400 m */
    /* Fraction of foliage instances not drawn (1 - render.foliage.density):
     * the same instances every frame, spread evenly; 0 = all. */
    float foliage_skip;
    /* Non-NULL: shade with the renderer's lighting (colour target in the
     * renderer's HDR format); NULL: the plain sun and ambient above. */
    const KlyTerrainLighting *lighting;
    /* Splat layers drawn with shader-graph materials (surfaces with
     * `lighting` only; vertex offsets need `view_constants`). */
    const KlyTerrainLayerMaterial *layer_materials;
    uint32_t layer_material_count;
    /* The renderer's view constants (time and camera of vertex offsets);
     * `lighting` has them too. 0 = none. */
    KlyRgBuffer view_constants;
    /* Foliage types drawn with shader-graph materials: lit with `lighting`;
     * depth and shadow passes use their clipping pipelines (list them in
     * every stage, like the layer materials). */
    const KlyFoliageMaterial *foliage_materials;
    uint32_t foliage_material_count;
    uint32_t frame;           /* frame number for the materials (dither, noise) */
    /* The renderer's previous-frame constants (KlyRenderHookContext.
     * prev_view_constants, VELOCITY stage): last frame's time, camera, eye
     * and view, what kly_terrain_render_add_velocity evaluates the
     * previous end of animated offsets with. 0 = none. */
    KlyRgBuffer prev_view_constants;
    /* Presentation seconds (wind) when there are no view constants (the
     * renderer's carry their own time: VIEW_TIME). */
    float time;
    /* The renderer's streamed-texture residency table
     * (kly_renderer_residency_table), which model foliage's textures
     * (KlyFoliageMeshSlot.texture, streamed indices) resolve through; 0 or
     * NONE = none (they draw their base colour only). */
    uint32_t textures;
    /* Non-NULL: the world's wind now (m/s, kly/water.h kly_wind_at) sways
     * the foliage instead of the terrain settings' direction: along it,
     * with the settings' strength times its speed over 5 m/s. */
    const KlyVec3 *wind;
} KlyTerrainView;

#define KLY_TERRAIN_SHADOW_VIEWS 16u

/* Shadow views to cast into: the sun cascades or the point/spot tiles of
 * the local shadow atlas (kly/render.h KlyRenderHookShadow). */
typedef struct KlyTerrainShadowView {
    KlyRgTexture atlas;       /* depth, loaded and written */
    uint32_t cascade_count;   /* views, at most KLY_TERRAIN_SHADOW_VIEWS */
    KlyMat4 view_proj[KLY_TERRAIN_SHADOW_VIEWS]; /* camera-relative (the KlyTerrainView's camera) -> clip */
    KlyRect rect[KLY_TERRAIN_SHADOW_VIEWS];      /* atlas viewport of each view */
    float depth_bias, depth_bias_slope;
    /* The renderer's constants of each view (KlyRenderHookShadow.view_constants;
     * 0 = none: clipped foliage materials cast their plain shapes there). */
    KlyRgBuffer view_constants[KLY_TERRAIN_SHADOW_VIEWS];
} KlyTerrainShadowView;

/* Syncs the GPU copies (blocking uploads of what changed), then adds
 * passes under `scope` drawing the terrain into `color` and `depth`
 * (loaded, depth tested and written). */
void kly_terrain_render_add(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v,
                            KlyRgTexture color, KlyRgTexture depth, const char *scope);
/* Depth only (LESS, written; holes discarded), for a depth pre-pass. The
 * colour pass after it must use the same view and projection. */
void kly_terrain_render_add_depth(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v,
                                  KlyRgTexture depth, const char *scope);
/* Terrain and foliage depth into shadow views (sun cascades, point/spot
 * atlas tiles), each culled by its own frustum (LODs as the camera selects
 * them). */
void kly_terrain_render_add_shadows(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v,
                                    const KlyTerrainShadowView *s, const char *scope);

/* Motion vectors of what moves on its own (the renderer's VELOCITY hook
 * stage, kly/render.h): chunks of tiles whose material layers have an
 * animated offset (waves; KlyTerrainLayerMaterial.animated_offset), drawn
 * with this frame's offsets and the same layers evaluated with the
 * previous frame's inputs (v->prev_view_constants), and foliage types
 * with a velocity_pipeline (wind), into `velocity` (RG16F, previous minus
 * current NDC through v->view_constants' unjittered and previous view-
 * projections; loaded) where they are the visible surface of `depth`
 * (read as a texture). Nothing animated: no passes (camera motion from
 * depth covers still geometry exactly). */
void kly_terrain_render_add_velocity(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v,
                                     KlyRgTexture velocity, KlyRgTexture depth, const char *scope);

typedef struct KlyTerrainRenderStats {
    uint32_t tiles;           /* GPU tiles alive */
    uint32_t chunks_drawn;    /* last call */
    uint32_t chunks_culled;
    uint64_t triangles;
    uint32_t chunk_uploads;   /* chunk vertex grids uploaded so far */
    uint32_t texture_uploads;
    uint32_t foliage_instances;   /* in runs drawn (each counted once whatever its levels) */
    uint32_t foliage_draws;       /* instanced foliage draws */
} KlyTerrainRenderStats;
KlyTerrainRenderStats kly_terrain_render_stats(const KlyTerrainRenderer *r);

/* ---- foliage from models ---------------------------------------------------------- */

/* A foliage type drawn from a model (KlyFoliageType.mesh): its variants
 * (instances pick one by kly_foliage_instance_pick modulo their count),
 * each with levels of detail (positions with feet at y = 0, at the size
 * `KlyFoliageType.size` scales; level 0 the full mesh), and up to
 * KLY_FOLIAGE_MESH_SLOTS material slots (a vertex's slot index picks one):
 * base colour, and with KLY_FOLIAGE_SLOT_PBR roughness, metalness, a
 * normal map, a metal-roughness map and emission too. The renderer copies
 * the geometry; textures are the caller's bindless indices (sRGB views of
 * colour images, linear views of normal and metal-roughness maps) and must
 * stay alive while set. Wind sways each vertex by its height over the
 * model's (y / top, rigid at the feet). Main thread. */
#define KLY_FOLIAGE_MESH_SLOTS 16u
typedef struct KlyFoliageMeshLod {
    const KlyVec3 *positions, *normals; /* normals may be NULL (up) */
    const KlyVec2 *uvs;       /* may be NULL */
    const uint8_t *slots;     /* per vertex, < KLY_FOLIAGE_MESH_SLOTS; NULL = slot 0 */
    uint32_t vertex_count;
    const uint32_t *indices;
    uint32_t index_count;
} KlyFoliageMeshLod;
enum { KLY_FOLIAGE_SLOT_PBR = 1u << 0 };
typedef struct KlyFoliageMeshSlot {
    uint32_t texture;         /* bindless base colour (sRGB view), KLY_BINDLESS_NONE = none */
    KlyVec4 color;            /* linear base colour factor (w unused) */
    /* with flags KLY_FOLIAGE_SLOT_PBR (else roughness 0.7, nothing else): */
    uint32_t flags;
    float roughness, metallic, normal_scale;
    KlyVec3 emissive;         /* linear, times emissive_texture */
    uint32_t normal_texture, metal_rough_texture, emissive_texture; /* KLY_BINDLESS_NONE = none */
} KlyFoliageMeshSlot;
typedef struct KlyFoliageMeshVariant {
    uint32_t lod_count;       /* 1..KLY_FOLIAGE_LODS */
    KlyFoliageMeshLod lods[KLY_FOLIAGE_LODS];
} KlyFoliageMeshVariant;
typedef struct KlyFoliageMesh {
    uint64_t key;             /* identifies the geometry (model GUID and cook); the same key keeps the upload */
    uint32_t lod_count;       /* variant 0: 1..KLY_FOLIAGE_LODS */
    KlyFoliageMeshLod lods[KLY_FOLIAGE_LODS];
    uint32_t variant_count;   /* 0 or 1 = variant 0 alone; up to KLY_FOLIAGE_VARIANTS */
    KlyFoliageMeshVariant more[KLY_FOLIAGE_VARIANTS - 1]; /* variants 1.. */
    uint32_t slot_count;
    KlyFoliageMeshSlot slots[KLY_FOLIAGE_MESH_SLOTS];
} KlyFoliageMesh;
/* Sets (or with NULL clears) the model of a foliage type of `t`. Until a
 * type with a mesh in its settings has one here, it draws nothing. Cut-out
 * where the texture's alpha is below one half. */
void kly_terrain_renderer_set_foliage_mesh(KlyTerrainRenderer *r, const KlyTerrain *t, uint32_t type, const KlyFoliageMesh *m);
/* Whether type `type` of `t` has a model with this key. */
bool kly_terrain_renderer_has_foliage_mesh(const KlyTerrainRenderer *r, const KlyTerrain *t, uint32_t type, uint64_t key);

KLY_EXTERN_C_END

#endif
