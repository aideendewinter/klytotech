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

typedef struct KlyTerrainView {
    KlyMat4 view, proj;       /* camera-relative: the view has no translation */
    KlyDVec3 camera;          /* world position (metres) */
    KlyVec3 sun_direction;    /* towards the light; 0 = the renderer's default */
    KlyVec3 sun_color, ambient;
    KlyTerrainLodParams lod;
    float foliage_distance;   /* foliage beyond this isn't drawn; 0 = 400 m */
} KlyTerrainView;

/* Syncs the GPU copies (blocking uploads of what changed), then adds
 * passes under `scope` drawing the terrain into `color` and `depth`
 * (loaded, depth tested and written). */
void kly_terrain_render_add(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v,
                            KlyRgTexture color, KlyRgTexture depth, const char *scope);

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
