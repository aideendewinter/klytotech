/* Klytotech — GPU-driven renderer: mesh data, cook-time zone batching,
 * HLOD baking, GPU culling and the forward path.
 *
 * Cook time (pure CPU, deterministic: the same inputs in the same order give
 * the same bytes):
 * - kly_zone_cook turns a zone's static mesh instances into a KlyZoneBatch:
 *   meshes used often enough are drawn instanced; the rest are merged per
 *   material into the zone's vertex/index buffers, pre-transformed to zone
 *   space. All geometry is split into ~128-triangle clusters with bounds
 *   (meshoptimizer meshlets). The batch is one flat, relocatable blob
 *   (memory-mappable; the geometry part of a cooked .kzc).
 * - Draw groups are keyed by (pipeline state, material) and become one
 *   multi-draw-indirect each; per-instance data lives in a storage buffer.
 * - Merged geometry keeps a map back to source entity GUIDs for selection.
 * - kly_hlod_bake merges and simplifies meshes into one HLOD level with a
 *   world-space error for screen-space-error selection; parents are baked
 *   from their children with cumulative error.
 *
 * Runtime: KlyRenderer uploads batches (KlyRenderZone) and adds view
 * subgraphs to a render graph: cluster culling (frustum, back-face cone,
 * optional hierarchical-Z) in a compute shader writing indirect commands,
 * a depth pre-pass and a lit forward pass. Views are instantiated per
 * camera, portal view or world-shift source.
 *
 * Coordinates: zone geometry is zone-local; each zone is drawn with its
 * camera-relative offset (see render_view.h), so floats stay small. */
#ifndef KLY_RENDER_H
#define KLY_RENDER_H

#include "math.h"
#include "render_graph.h"
#include "rhi.h"

KLY_EXTERN_C_BEGIN

/* ---- Mesh data ------------------------------------------------------------ */

typedef struct KlySubmesh {
    uint32_t first_index, index_count;
    uint32_t material; /* index into the material table */
} KlySubmesh;

/* A view over caller-owned arrays. normals, uvs and tangents may be NULL. */
typedef struct KlyMeshData {
    const KlyVec3 *positions;
    const KlyVec3 *normals;
    const KlyVec2 *uvs;
    const KlyVec4 *tangents; /* xyz + handedness in w */
    uint32_t vertex_count;
    const uint32_t *indices;
    uint32_t index_count;
    const KlySubmesh *submeshes; /* NULL = one submesh, material 0 */
    uint32_t submesh_count;
} KlyMeshData;

typedef enum KlyRenderMaterialFlags {
    KLY_RENDER_MATERIAL_DOUBLE_SIDED = 1u << 0,
    KLY_RENDER_MATERIAL_ALPHA_MASK = 1u << 1,
} KlyRenderMaterialFlags;

typedef struct KlyMaterialDesc {
    KlyVec4 base_color;
    float roughness, metallic;
    uint32_t base_color_texture; /* bindless texture index or KLY_BINDLESS_NONE */
    uint32_t flags;              /* KlyRenderMaterialFlags: part of the pipeline state */
} KlyMaterialDesc;

/* ---- GPU data layouts (shared with shaders/render_common.slang) ---------- */

/* 32 bytes. Normal and tangent are octahedral snorm16x2. */
typedef struct KlyGpuVertex {
    float px, py, pz;
    uint32_t normal;
    uint32_t tangent;
    float u, v;
    uint32_t tangent_sign; /* 0 or 1: bitangent = cross(n, t) * (sign ? -1 : 1) */
} KlyGpuVertex;

/* 64 bytes. Bounds in the space of the cluster's vertices (zone space for
 * merged geometry, mesh space for instanced meshes). */
typedef struct KlyGpuCluster {
    float center[3], radius;
    float aabb_min[3];
    uint32_t first_index;
    float aabb_max[3];
    uint32_t index_count;
    float cone_axis[3], cone_cutoff; /* back-face cone; cutoff 1 = never cull */
} KlyGpuCluster;

/* 96 bytes. Rows of the 3x4 model matrix and of the normal matrix
 * (inverse transpose). The material comes from the draw group, so one
 * instance serves every submesh of its mesh. */
typedef struct KlyGpuInstance {
    float model[3][4];
    float normal[3][3];
    uint32_t entity;  /* index into the batch's instance GUID table */
    float max_scale;  /* bounds radius scale (largest axis scale) */
    uint32_t pad;
} KlyGpuInstance;

/* A cluster drawn for one instance; the unit of GPU culling. */
typedef struct KlyDrawItem {
    uint32_t cluster;
    uint32_t instance;
} KlyDrawItem;

/* One multi-draw-indirect: items [first_item, +item_count) share pipeline
 * state and material. draws [first_draw, +draw_count) are the same geometry
 * as static (unculled) indirect commands. */
typedef struct KlyDrawGroup {
    uint32_t pipeline_key; /* KlyRenderMaterialFlags */
    uint32_t material;
    uint32_t first_item, item_count;
    uint32_t first_draw, draw_count;
} KlyDrawGroup;

/* Merged vertices [first_vertex, +vertex_count) came from this entity. */
typedef struct KlyEntityRange {
    uint32_t first_vertex, vertex_count;
    uint64_t guid;
} KlyEntityRange;

/* ---- Cook-time zone batching ---------------------------------------------- */

typedef struct KlyCookMesh {
    uint64_t mesh_id; /* stable asset GUID; identifies "the same mesh" */
    KlyMeshData data;
} KlyCookMesh;

typedef struct KlyCookInstance {
    uint32_t mesh;     /* index into KlyZoneCookDesc.meshes */
    KlyMat4 transform; /* zone-local */
    uint64_t entity_guid;
} KlyCookInstance;

typedef struct KlyZoneCookDesc {
    const KlyCookMesh *meshes;
    uint32_t mesh_count;
    const KlyCookInstance *instances;
    uint32_t instance_count;
    const KlyMaterialDesc *materials; /* for pipeline keys */
    uint32_t material_count;
    uint32_t instancing_threshold; /* meshes with at least this many instances are instanced; 0 = 2 */
    uint32_t cluster_triangles;    /* 0 = 128 */
    uint32_t cluster_vertices;     /* 0 = 128 */
} KlyZoneCookDesc;

typedef struct KlyZoneBatch {
    void *blob; /* owned when created by kly_zone_cook */
    size_t blob_size;
    bool owns_blob;
    const KlyGpuVertex *vertices;
    uint32_t vertex_count;
    const uint32_t *indices; /* absolute into vertices; cluster ranges are contiguous */
    uint32_t index_count;
    const KlyGpuCluster *clusters;
    uint32_t cluster_count;
    const KlyGpuInstance *instances;
    uint32_t instance_count;
    const uint64_t *instance_guids; /* per instance; 0 for merged instances */
    const KlyDrawItem *items;
    uint32_t item_count;
    const KlyDrawGroup *groups;
    uint32_t group_count;
    const KlyDrawIndexedIndirect *draws;
    uint32_t draw_count;
    const KlyEntityRange *entity_ranges; /* sorted by first_vertex */
    uint32_t entity_range_count;
    uint32_t merged_mesh_count, instanced_mesh_count;
    KlyAabb bounds; /* zone space */
} KlyZoneBatch;

bool kly_zone_cook(const KlyZoneCookDesc *desc, KlyZoneBatch *out);
/* Views a blob without copying (it must outlive the batch and be 16-byte aligned). */
bool kly_zone_batch_load(const void *blob, size_t size, KlyZoneBatch *out);
void kly_zone_batch_free(KlyZoneBatch *batch);
uint64_t kly_zone_batch_hash(const KlyZoneBatch *batch);
/* Entity GUID behind a drawn vertex (from the index buffer) of an instance.
 * 0 when unknown. */
uint64_t kly_zone_batch_pick(const KlyZoneBatch *batch, uint32_t instance, uint32_t vertex);

/* ---- HLOD baking ------------------------------------------------------------ */

typedef struct KlyHlodSource {
    KlyMeshData mesh;
    KlyMat4 transform; /* into the HLOD's space (zone or block) */
} KlyHlodSource;

typedef struct KlyHlodDesc {
    const KlyHlodSource *sources;
    uint32_t source_count;
    float target_ratio;  /* fraction of triangles to keep; 0 = 0.25 */
    float target_error;  /* max world-space error, 0 = 1% of the extent */
    float base_error;    /* error already present in the sources (children) */
    bool lock_bounds;    /* keep vertices on the bounds faces fixed (crack-free seams) */
    KlyAabb bounds;      /* block bounds for lock_bounds */
} KlyHlodDesc;

/* One merged, simplified mesh. Material atlas baking is not implemented
 * yet: the mesh keeps one submesh per source material and the source UVs,
 * so it draws with the original materials. */
typedef struct KlyHlodMesh {
    KlyVec3 *positions;
    KlyVec3 *normals;
    KlyVec2 *uvs;
    uint32_t vertex_count;
    uint32_t *indices;
    uint32_t index_count;
    KlySubmesh *submeshes;
    uint32_t submesh_count;
    float error; /* world units, cumulative over levels */
    KlyAabb bounds;
} KlyHlodMesh;

bool kly_hlod_bake(const KlyHlodDesc *desc, KlyHlodMesh *out);
/* Parent level: children are already in the parent's space. */
bool kly_hlod_bake_parent(const KlyHlodMesh *children, uint32_t count, const KlyHlodDesc *opts,
                          KlyHlodMesh *out);
KlyMeshData kly_hlod_mesh_view(const KlyHlodMesh *m);
void kly_hlod_mesh_free(KlyHlodMesh *m);
uint64_t kly_hlod_mesh_hash(const KlyHlodMesh *m);
/* Projected size in pixels of a world-space error at a distance. */
float kly_hlod_projected_error(float error, float distance, float fov_y, float viewport_height);
/* Coarsest level whose projected error is within threshold_px; errors are
 * per level, finest (0) first and non-decreasing. -1 = none is good enough. */
int kly_hlod_select(const float *level_errors, uint32_t level_count, float distance, float fov_y,
                    float viewport_height, float threshold_px);

/* ---- Culling ------------------------------------------------------------------ */

enum {
    KLY_CULL_FRUSTUM = 1u << 0,
    KLY_CULL_CONE = 1u << 1,
    KLY_CULL_HIZ = 1u << 2,
};

/* Everything in camera-relative space: the camera sits at the origin and
 * the zone is offset by zone_offset. */
typedef struct KlyCullView {
    KlyMat4 view_proj;
    KlyVec3 zone_offset;
    uint32_t flags;
    /* HiZ (KLY_CULL_HIZ): max-depth pyramid of the view, mip 0 = viewport size. */
    uint32_t hiz_width, hiz_height, hiz_mips;
} KlyCullView;

/* Max-depth pyramid built on the CPU exactly like the GPU does (reference). */
typedef struct KlyHizPyramid {
    uint32_t width, height, mips;
    float *levels[16];
} KlyHizPyramid;

void kly_hiz_build_cpu(const float *depth, uint32_t width, uint32_t height, KlyHizPyramid *out);
void kly_hiz_free(KlyHizPyramid *p);
uint32_t kly_hiz_mip_count(uint32_t width, uint32_t height);

/* CPU reference of the culling shader. `margin` (optional) is the distance
 * to the nearest frustum plane in world units (negative when culled by it)
 * so callers can ignore float ties. */
bool kly_cull_item_cpu(const KlyZoneBatch *batch, const KlyCullView *view, const KlyHizPyramid *hiz,
                       uint32_t item, float *margin);

/* ---- Renderer ----------------------------------------------------------------- */

typedef struct KlyRenderer KlyRenderer;
typedef struct KlyRenderZone KlyRenderZone;

typedef struct KlyRendererDesc {
    KlyFormat color_format; /* 0 = RGBA8_UNORM */
    KlyFormat depth_format; /* 0 = D32_FLOAT */
} KlyRendererDesc;

KlyRenderer *kly_renderer_create(KlyRhi *rhi, const KlyRendererDesc *desc);
void kly_renderer_destroy(KlyRenderer *r);

/* Uploads a batch (blocking) with its material table. */
KlyRenderZone *kly_renderer_zone_create(KlyRenderer *r, const KlyZoneBatch *batch,
                                        const KlyMaterialDesc *materials, uint32_t material_count);
void kly_renderer_zone_destroy(KlyRenderer *r, KlyRenderZone *z);

typedef struct KlyViewZone {
    KlyRenderZone *zone;
    KlyVec3 offset; /* camera-relative, see kly_render_zone_offset */
} KlyViewZone;

typedef struct KlyRenderView {
    KlyMat4 view; /* camera-relative: translation 0 for the main camera */
    KlyMat4 proj; /* may be oblique (portal views) */
    uint32_t width, height;
    KlyVec4 clear_color;
    KlyVec3 sun_direction; /* towards the light */
    KlyVec3 sun_color;
    KlyVec3 ambient;
    const KlyViewZone *zones;
    uint32_t zone_count;
    uint32_t cull_flags; /* KLY_CULL_*; 0 = draw everything (static commands) */
} KlyRenderView;

typedef struct KlyViewOutputs {
    KlyRgTexture color;
    KlyRgTexture depth;
    KlyRgBuffer draw_counts[8]; /* per zone (first 8): visible clusters per group, for tests */
} KlyViewOutputs;

typedef struct KlyCullOutputs {
    KlyRgBuffer commands; /* KlyDrawIndexedIndirect per item, grouped like the batch's items */
    KlyRgBuffer counts;   /* uint32 per draw group */
} KlyCullOutputs;

/* GPU cluster culling of one zone for one view (pass "cull", compute
 * queue). `hiz` (optional) must be a pyramid from kly_render_add_hiz of the
 * view's size when KLY_CULL_HIZ is set. */
KlyCullOutputs kly_render_add_cull(KlyRenderGraph *g, KlyRenderer *r, KlyRenderZone *zone,
                                   const KlyCullView *view, KlyRgTexture hiz);

/* Zones per view drawn by kly_render_add_view. */
#define KLY_RENDER_MAX_VIEW_ZONES 64u

/* Adds a view subgraph under `scope`: per-zone cull, depth pre-pass, lit pass. */
KlyViewOutputs kly_render_add_view(KlyRenderGraph *g, KlyRenderer *r, const KlyRenderView *view,
                                   const char *scope);

/* Builds a max-depth pyramid of `depth` (pass name "hiz"). */
KlyRgTexture kly_render_add_hiz(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture depth);

typedef enum KlyShiftEffect {
    KLY_SHIFT_CROSSFADE,
    KLY_SHIFT_DISSOLVE,    /* hashed noise threshold */
    KLY_SHIFT_RADIAL_WIPE, /* from `center` (uv) outwards */
    KLY_SHIFT_HEAT_HAZE,   /* both views rippled (strongest mid-blend), cross-faded */
} KlyShiftEffect;

typedef struct KlyShiftComposite {
    KlyRgTexture from_color, from_depth;
    KlyRgTexture to_color, to_depth;
    float t; /* 0 = from, 1 = to */
    KlyShiftEffect effect;
    KlyVec2 center;
    /* Effect parameters (0 = default). Heat haze: x = amplitude in uv
     * (0.02), y = ripple frequency (40). */
    KlyVec4 params;
} KlyShiftComposite;

/* World-shift blend of two views of the same camera into a new texture. */
KlyRgTexture kly_render_add_shift_composite(KlyRenderGraph *g, KlyRenderer *r, const KlyShiftComposite *c);

KLY_EXTERN_C_END

#endif
