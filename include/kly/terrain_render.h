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
 *   layers with procedural detail and discards fragments over hole
 *   triangles, by the same rule as the physics heightfield.
 * - Foliage is drawn as instanced low meshes per zone.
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
 * and added into four surface targets (KLY_TERRAIN_SURFACE_FORMAT, the
 * view's size), the terrain's own layers add theirs (a rough dielectric
 * with the geometric normal), and the blend is lit once with the
 * renderer's lighting (lighting.slang lit_color, what mesh materials end
 * in). A layer whose pipeline is 0 (shader not available yet) keeps its
 * colour (the fallback). Vertex offsets: a material with one
 * (offset_pipeline) moves the terrain's vertices by its offset weighted by
 * the layer's share at each vertex, in every pass (depth, shadows, lit)
 * of the frame, from the first call of the frame that lists it (the
 * runtime lists the materials in every hook stage). Foliage drawn here
 * doesn't follow the GPU offsets; the static part of them (CPU, kly/terrain.h)
 * is in the heights foliage is scattered at. Toon and unlit materials blend as metallic-roughness
 * (unlit: their colour as emission). */
#define KLY_TERRAIN_SURFACE_FORMAT KLY_FORMAT_RGBA16_FLOAT
typedef struct KlyTerrainLayerMaterial {
    uint32_t layer;           /* splat layer, < KLY_TERRAIN_MAX_LAYERS */
    KlyPipeline pipeline;     /* the material's terrain-layer pipeline; 0 = draw the layer's colour */
    KlyPipeline offset_pipeline; /* its vertex offset (kly_renderer_terrain_offset_pipeline); 0 = none */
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

typedef struct KlyTerrainRenderStats {
    uint32_t tiles;           /* GPU tiles alive */
    uint32_t chunks_drawn;    /* last call */
    uint32_t chunks_culled;
    uint64_t triangles;
    uint32_t chunk_uploads;   /* chunk vertex grids uploaded so far */
    uint32_t texture_uploads;
    uint32_t foliage_instances;
} KlyTerrainRenderStats;
KlyTerrainRenderStats kly_terrain_render_stats(const KlyTerrainRenderer *r);

KLY_EXTERN_C_END

#endif
