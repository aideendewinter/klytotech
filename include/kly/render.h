/* Klytotech — GPU-driven renderer: mesh data, cook-time zone batching,
 * HLOD baking, GPU culling, materials and textures, clustered forward
 * lighting with shadows, and post-processing.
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
 * subgraphs to a render graph. Views are instantiated per camera, portal
 * view or world-shift source. A view (kly_render_add_view) is:
 *
 *   1. GPU culling of every zone in one compute pass: frustum, back-face
 *      cone and, with a view history, hierarchical-Z against the previous
 *      frame's depth (phase 1). Items that only failed the HiZ test are
 *      re-tested against this frame's depth after the first depth pass and
 *      drawn in a second phase, so nothing visible is ever lost (two-phase
 *      occlusion culling).
 *   2. Depth pre-pass (both phases).
 *   3. KLY_RENDER_PATH_FULL: ambient occlusion from the depth buffer (half
 *      resolution, GTAO or SSAO, rotated every frame so TAA converges it),
 *      froxel light lists built on compute, cascaded sun shadows and a
 *      point/spot shadow atlas, the opaque PBR pass (metallic-roughness,
 *      normal maps; AO darkens the ambient term) into an HDR target, the
 *      sky, volumetric fog (froxels lit by the sun through its cascades and
 *      by the clustered lights, integrated front to back on compute, then
 *      applied by depth), then transparent groups sorted back to front.
 *      KLY_RENDER_PATH_BASIC: one Lambert pass straight into the colour
 *      target (tools, tests, the editor's proxies).
 *   4. FULL only: TAA (jittered projection, reprojection from depth for
 *      static geometry), depth of field (half-resolution bokeh gather),
 *      motion blur (per-pixel camera motion from depth), auto exposure
 *      (log-luminance histogram on compute, adapted over presentation
 *      time), bloom, tonemapping (ACES) with chromatic aberration, film
 *      grain and sharpening, optional FXAA, into the renderer's colour
 *      format. Game UI is drawn after all of this (kly_render_add_ui).
 *
 * Draw groups are keyed by (pipeline state, material). Pipeline state
 * comes from the material (double-sided, alpha mask, alpha blend) and the
 * cook (KLY_RENDER_GROUP_FLIP_WINDING for mirrored instances); variants are
 * created on first use. Zones can be drawn with a temporal dither
 * (KlyViewZone.fade) for HLOD cross-fades.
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
    KLY_RENDER_MATERIAL_ALPHA_MASK = 1u << 1,  /* discard below alpha_cutoff */
    KLY_RENDER_MATERIAL_ALPHA_BLEND = 1u << 2, /* transparent pass, sorted, no depth write */
    KLY_RENDER_MATERIAL_UNLIT = 1u << 3,       /* base colour + emissive only (not pipeline state) */
} KlyRenderMaterialFlags;
/* Material flags that select a pipeline variant. */
#define KLY_RENDER_MATERIAL_PIPELINE_MASK                                                          \
    (KLY_RENDER_MATERIAL_DOUBLE_SIDED | KLY_RENDER_MATERIAL_ALPHA_MASK | KLY_RENDER_MATERIAL_ALPHA_BLEND)
/* Set by the cook in KlyDrawGroup.pipeline_key for instances whose transform
 * mirrors (negative determinant): drawn with the opposite front face. */
#define KLY_RENDER_GROUP_FLIP_WINDING (1u << 8)

/* Optional textures of a material, set in KlyMaterialDesc.texture_mask. */
enum {
    KLY_MATERIAL_TEX_NORMAL = 1u << 0,
    KLY_MATERIAL_TEX_METAL_ROUGH = 1u << 1, /* glTF: G = roughness, B = metallic */
    KLY_MATERIAL_TEX_EMISSIVE = 1u << 2,
    KLY_MATERIAL_TEX_OCCLUSION = 1u << 3,   /* R */
};

typedef struct KlyMaterialDesc {
    KlyVec4 base_color;
    float roughness, metallic;
    uint32_t base_color_texture; /* bindless texture index or KLY_BINDLESS_NONE */
    uint32_t flags;              /* KlyRenderMaterialFlags (pipeline bits: see the mask) */
    /* Further textures (bindless indices), each used only when its bit is
     * set in texture_mask, so zero-initialised descriptors stay valid. */
    uint32_t texture_mask;
    uint32_t normal_texture, metal_rough_texture, emissive_texture, occlusion_texture;
    KlyVec3 emissive;            /* linear, multiplied by the emissive texture */
    float normal_scale;          /* 0 = 1 */
    float alpha_cutoff;          /* 0 = 0.5 */
    float occlusion_strength;    /* 0 = 1 */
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
    uint32_t pipeline_key; /* material pipeline flags | KLY_RENDER_GROUP_FLIP_WINDING */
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
typedef struct KlyViewHistory KlyViewHistory;
typedef struct KlySettings KlySettings;

typedef struct KlyRendererDesc {
    KlyFormat color_format; /* every view's output; 0 = RGBA8_UNORM */
    KlyFormat depth_format; /* 0 = D32_FLOAT */
} KlyRendererDesc;

KlyRenderer *kly_renderer_create(KlyRhi *rhi, const KlyRendererDesc *desc);
void kly_renderer_destroy(KlyRenderer *r);
KlyRhi *kly_renderer_rhi(const KlyRenderer *r);

/* ---- Settings -------------------------------------------------------------------
 * The renderer's slice of the settings registry (render.* and
 * display.brightness). The runtime reads the applied values once per frame
 * and hands them over; changes whose apply cost is "next frame" rebuild the
 * affected pipelines and samplers there. */

typedef enum KlyAaMode { KLY_AA_OFF, KLY_AA_FXAA, KLY_AA_TAA } KlyAaMode;

typedef struct KlyRenderSettings {
    uint32_t shadow_quality;  /* 0 off, 1 low .. 4 ultra: map size, filter taps, bias */
    uint32_t shadow_cascades; /* 1..4 */
    float shadow_distance;    /* metres covered by the sun cascades */
    KlyAaMode aa;
    float sharpening;         /* 0..1, applied after TAA */
    bool bloom;
    bool chromatic_aberration;
    bool film_grain;
    float brightness;         /* display.brightness: exposure multiplier */
    uint32_t anisotropy;      /* 1..16 */
    uint32_t texture_quality; /* 0 low .. 3 ultra: low skips two top mips, medium one */
    uint32_t ambient_occlusion; /* render.ao: KLY_AO_* */
    uint32_t volumetric_fog;  /* render.volumetric_fog: 0 off, 1 low, 2 high (froxel grid size) */
    bool motion_blur;         /* render.post.motion_blur */
    bool depth_of_field;      /* render.post.depth_of_field (views with a focus distance) */
    float view_distance;      /* render.view_distance: zones wholly beyond it aren't drawn; 0 = no limit */
} KlyRenderSettings;

enum { KLY_AO_OFF, KLY_AO_SSAO, KLY_AO_GTAO };

/* The defaults of the settings table (the High preset). */
void kly_render_settings_default(KlyRenderSettings *out);
/* Applied values from the registry (missing keys keep their defaults). */
void kly_render_settings_from(const KlySettings *s, KlyRenderSettings *out);
/* Returns true when pipelines or samplers were rebuilt. */
bool kly_renderer_set_settings(KlyRenderer *r, const KlyRenderSettings *s);
const KlyRenderSettings *kly_renderer_settings(const KlyRenderer *r);

/* ---- Textures ---------------------------------------------------------------------
 * Keyed by asset GUID and reference counted: each zone that draws with a
 * texture holds a reference (kly_renderer_zone_adopt_textures), so a texture
 * is resident exactly while some resident zone uses it. All mips are
 * uploaded. Block-compressed formats are uploaded as they are when the
 * device supports them; otherwise BC1-BC5 are decoded to RGBA8 on the CPU,
 * and BC6H/BC7 (too costly to decode at load) become a mid-grey placeholder
 * with a warning. */

typedef struct KlyTextureMip {
    const void *data;
    uint64_t size;
} KlyTextureMip;

typedef struct KlyRenderTextureDesc {
    KlyFormat format;
    uint32_t width, height;
    uint32_t mip_count;
    const KlyTextureMip *mips; /* largest first, tightly packed */
    const char *name;
} KlyRenderTextureDesc;

/* Takes a reference and returns the bindless index. A resident GUID ignores
 * desc; otherwise the texture is created from desc (NULL or invalid desc:
 * KLY_BINDLESS_NONE and no reference). Blocking upload. */
uint32_t kly_renderer_texture_acquire(KlyRenderer *r, uint64_t guid, const KlyRenderTextureDesc *desc);
void kly_renderer_texture_release(KlyRenderer *r, uint64_t guid);
/* Bindless index of a resident texture (no reference taken), or NONE. */
uint32_t kly_renderer_texture_find(const KlyRenderer *r, uint64_t guid);
uint32_t kly_renderer_texture_count(const KlyRenderer *r);
/* Decodes BC1/BC3/BC4/BC5 (UNORM or sRGB) to RGBA8 (width*height*4 bytes).
 * False for other formats. */
bool kly_bc_decode_rgba8(KlyFormat format, const void *blocks, uint32_t width, uint32_t height, uint8_t *out);

/* ---- Zones ------------------------------------------------------------------------- */

/* Uploads a batch (blocking) with its material table. */
KlyRenderZone *kly_renderer_zone_create(KlyRenderer *r, const KlyZoneBatch *batch,
                                        const KlyMaterialDesc *materials, uint32_t material_count);
/* The zone takes over references the caller acquired (one per entry) and
 * releases them when it is destroyed. */
void kly_renderer_zone_adopt_textures(KlyRenderZone *z, const uint64_t *guids, uint32_t count);
void kly_renderer_zone_destroy(KlyRenderer *r, KlyRenderZone *z);
KlyAabb kly_renderer_zone_bounds(const KlyRenderZone *z);

/* GPU buffers of an uploaded zone, for systems that rewrite its geometry
 * on the GPU (skinning, anim_gpu.h). The zone keeps ownership. Vertices
 * are KlyGpuVertex, clusters KlyGpuCluster, instances KlyGpuInstance. */
typedef struct KlyRenderZoneBuffers {
    KlyBuffer vertices, clusters, instances;
    uint32_t vertex_count, cluster_count, instance_count;
} KlyRenderZoneBuffers;
KlyRenderZoneBuffers kly_renderer_zone_buffers(const KlyRenderZone *z);
/* Replaces the zone's bounds (and every draw group's, used for transparency
 * sorting) after its geometry moved on the GPU. Zone space. */
void kly_renderer_zone_set_bounds(KlyRenderZone *z, KlyAabb bounds);

/* ---- Views ------------------------------------------------------------------------- */

#define KLY_RENDER_MAX_CASCADES 4u

typedef struct KlyCascades {
    uint32_t count;
    float split_far[KLY_RENDER_MAX_CASCADES];   /* view depth where each cascade ends */
    KlyMat4 view_proj[KLY_RENDER_MAX_CASCADES]; /* camera-relative space -> cascade clip */
    float texel_world[KLY_RENDER_MAX_CASCADES]; /* world size of one shadow texel */
} KlyCascades;


typedef struct KlyViewZone {
    KlyRenderZone *zone;
    KlyVec3 offset; /* camera-relative, see kly_render_zone_offset */
    /* Temporal-dither coverage for cross-fades (HLOD <-> full zone, HLOD
     * levels): the fraction of pixels drawn, (0, 1]; 0 means 1. A zone with
     * fade_complement draws exactly the pixels a normal zone with coverage
     * 1 - fade leaves out, so a pair covers every pixel once. */
    float fade;
    bool fade_complement;
} KlyViewZone;

typedef enum KlyLightType { KLY_LIGHT_POINT, KLY_LIGHT_SPOT } KlyLightType;

typedef struct KlyRenderLight {
    KlyLightType type;
    KlyVec3 position;  /* camera-relative */
    KlyVec3 direction; /* spot: the direction the light points */
    KlyVec3 color;     /* linear */
    float intensity;   /* radiance multiplier at 1 m (inverse-square falloff) */
    float range;       /* metres; the light fades to 0 here */
    float inner_angle, outer_angle; /* spot half-angles, radians */
    bool shadows;      /* gets tiles in the shadow atlas (point: six) while they last */
} KlyRenderLight;

#define KLY_RENDER_MAX_LIGHTS 256u

/* The FULL path's lit image (what KlyRenderView.draw_hook draws into). */
#define KLY_RENDER_HDR_FORMAT KLY_FORMAT_RGBA16_FLOAT

/* Opaque geometry another system draws itself (terrain): called after the
 * view's opaque pass with its colour target (FULL: the HDR image, format
 * KLY_RENDER_HDR_FORMAT, linear radiance; BASIC: the colour target) and
 * depth, before the transparent pass and post-processing, so it gets TAA,
 * bloom and tonemapping. `proj` is the projection the view rasterises with
 * (jittered under TAA) and must be used for depth to match. */
typedef void (*KlyRenderDrawHook)(void *user, KlyRenderGraph *g, KlyRgTexture color, KlyRgTexture depth, KlyMat4 proj);

/* The lighting-aware hook (KlyRenderView.hook) for geometry another system
 * draws (terrain), called at three points of a FULL view:
 *
 *   DEPTH   after the depth pre-pass: draw depth into `depth` (LESS, write),
 *           so ambient occlusion, fog and next frame's occlusion culling see it.
 *   SHADOW  after the sun cascades: draw depth into `shadow->atlas`, one
 *           viewport per cascade (`rect`, `view_proj`), with the given bias.
 *   OPAQUE  after the opaque pass: shade into `color` (HDR) with depth test
 *           LESS_EQUAL against `depth`. `view_constants` is the view's
 *           RenderGpuView (shaders/render_common.slang, VIEW_*): sun, the
 *           cascades, cluster light lists, the shadow atlases and the AO
 *           texture are reached through it (shaders/lighting.slang), so a
 *           pass must declare reads of every non-zero handle below.
 *
 * `proj` is the projection the view rasterises with (jittered under TAA). */
typedef enum KlyRenderHookStage { KLY_RENDER_HOOK_DEPTH, KLY_RENDER_HOOK_SHADOW, KLY_RENDER_HOOK_OPAQUE } KlyRenderHookStage;

typedef struct KlyRenderHookShadow {
    KlyRgTexture atlas;
    uint32_t cascade_count;
    KlyMat4 view_proj[KLY_RENDER_MAX_CASCADES]; /* camera-relative -> cascade clip */
    KlyRect rect[KLY_RENDER_MAX_CASCADES];      /* atlas pixels */
    float depth_bias, depth_bias_slope;
} KlyRenderHookShadow;

typedef struct KlyRenderHookContext {
    KlyRenderHookStage stage;
    KlyRgTexture color, depth;
    KlyMat4 view, proj;
    uint32_t width, height;
    const KlyRenderHookShadow *shadow; /* SHADOW only */
    /* OPAQUE: lighting resources (0 when absent) */
    KlyRgBuffer view_constants;
    KlyRgBuffer lights, cluster_counts, cluster_indices, shadow_tiles;
    KlyRgTexture sun_shadows, local_shadows, ao;
} KlyRenderHookContext;

typedef void (*KlyRenderHook)(void *user, KlyRenderGraph *g, const KlyRenderHookContext *ctx);

/* Volumetric fog of a view (render.volumetric_fog). Density 0 = no fog. */
typedef struct KlyRenderFog {
    float density;        /* extinction per metre at the base height */
    float height_falloff; /* per metre above base_height; 0 = uniform */
    float base_height;    /* absolute world height (metres) */
    float anisotropy;     /* Henyey-Greenstein g, -0.9..0.9 (0.6: forward scattering) */
    KlyVec3 albedo;       /* scattering colour; 0 = (0.9, 0.9, 0.9) */
    float distance;       /* froxel range in metres; 0 = 120 */
} KlyRenderFog;

/* Depth of field of a view (render.post.depth_of_field). Distance 0 = none. */
typedef struct KlyRenderFocus {
    float distance;   /* metres to the focal plane */
    float range;      /* metres either side that stay sharp; 0 = distance * 0.1 */
    float max_blur;   /* largest blur radius in pixels at 1080p (scaled with height); 0 = 12 */
} KlyRenderFocus;

/* Sun cascades a view rendered, for reuse by reduced portal views. */
typedef struct KlyRenderSharedShadows {
    KlyRgTexture atlas;       /* 0 = none */
    KlyCascades cascades;     /* camera-relative to camera_position */
    KlyDVec3 camera_position; /* absolute camera position of the view that rendered them */
    uint32_t resolution;      /* texels per cascade tile */
    uint32_t taps;            /* PCF taps (shadow quality) */
} KlyRenderSharedShadows;

typedef enum KlyRenderPath {
    KLY_RENDER_PATH_BASIC, /* Lambert straight into the colour target; no shadows or post */
    KLY_RENDER_PATH_FULL,  /* PBR, clustered lights, shadows, sky, transparency, post */
} KlyRenderPath;

/* Per-view feature switches (FULL path). */
enum {
    KLY_VIEW_NO_SHADOWS = 1u << 0,
    KLY_VIEW_NO_BLOOM = 1u << 1,
    KLY_VIEW_NO_AA = 1u << 2,
    /* Reduced portal quality: no ambient occlusion, volumetric fog, motion
     * blur, depth of field, bloom or point/spot shadows; the sun cascades
     * of KlyRenderView.shared_shadows (one of its own without them). */
    KLY_VIEW_REDUCED = 1u << 3,
    /* No sky: the background shows the clear colour exactly as given
     * (display values, past tonemapping) */
    KLY_VIEW_NO_SKY = 1u << 4,
    /* Exposure adapts to the scene's luminance (histogram on compute) over
     * presentation time (time_s); KlyRenderView.exposure compensates. */
    KLY_VIEW_AUTO_EXPOSURE = 1u << 5,
};

typedef struct KlyRenderView {
    KlyMat4 view; /* camera-relative: translation 0 for the main camera */
    KlyMat4 proj; /* may be oblique (portal views) */
    uint32_t width, height;
    KlyVec4 clear_color;
    KlyVec3 sun_direction; /* towards the light */
    KlyVec3 sun_color;     /* FULL: radiance (linear) */
    KlyVec3 ambient;       /* FULL: sky ambient (from above) */
    const KlyViewZone *zones;
    uint32_t zone_count;   /* any number */
    uint32_t cull_flags;   /* KLY_CULL_*; 0 = draw everything (static commands) */
    /* ---- FULL path and temporal state ---- */
    KlyRenderPath path;
    uint32_t flags;        /* KLY_VIEW_* */
    /* TAA history, previous depth for HiZ occlusion, jitter sequence; NULL
     * = none (no TAA, no occlusion culling). One view per history. */
    KlyViewHistory *history;
    KlyVec3 camera_motion;    /* camera position now minus last frame's (world units) */
    KlyDVec3 camera_position; /* absolute; keeps shadow cascades stable while moving */
    const KlyRenderLight *lights;
    uint32_t light_count;     /* at most KLY_RENDER_MAX_LIGHTS are used */
    KlyVec3 ground_ambient;   /* ambient from below; 0 = ambient * 0.4 */
    float exposure;           /* linear multiplier before tonemapping; 0 = 1 */
    float time_s;             /* presentation seconds: film grain, exposure adaptation */
    KlyRenderDrawHook draw_hook; /* optional, see above (no lighting information) */
    void *draw_user;
    KlyRenderHook hook;       /* optional, see above; called before draw_hook */
    void *hook_user;
    KlyRenderFog fog;
    KlyRenderFocus focus;
    /* Sun cascades of another view (the main camera) used instead of
     * rendering its own by a KLY_VIEW_REDUCED view of the same world;
     * camera_position maps between the two views' spaces. */
    const KlyRenderSharedShadows *shared_shadows;
    /* Textures written earlier in this graph that the view's materials
     * sample through bindless indices (world-space UI panels): the lit
     * passes declare reads of them so the graph orders and transitions them. */
    const KlyRgTexture *material_textures;
    uint32_t material_texture_count;
} KlyRenderView;

typedef struct KlyViewOutputs {
    KlyRgTexture color;  /* renderer colour format (post-processed on the FULL path) */
    KlyRgTexture depth;
    KlyRgTexture hdr;    /* FULL: lit HDR image before post; BASIC: = color */
    /* Visible clusters per draw group, zones in order (zone i starts after
     * the group counts of zones 0..i-1): phase 1, and phase 2 of two-phase
     * occlusion culling (0 when it didn't run). For tests and stats. */
    KlyRgBuffer counts, counts_late;
    KlyRgTexture shadow_atlas; /* sun cascades (FULL with shadows), for inspection */
    KlyRgTexture ao;           /* ambient occlusion (half resolution, R = visibility), when computed */
    KlyRgBuffer exposure;      /* auto exposure: float exposure, float average luminance */
    KlyRenderSharedShadows sun_shadows; /* for kly_render_add_view of reduced views */
} KlyViewOutputs;

/* Temporal state of one view. */
KlyViewHistory *kly_view_history_create(KlyRenderer *r);
void kly_view_history_destroy(KlyRenderer *r, KlyViewHistory *h);
/* Forgets previous frames (camera cut, teleport). */
void kly_view_history_reset(KlyViewHistory *h);
/* Frames rendered with this history since creation or reset. */
uint32_t kly_view_history_frames(const KlyViewHistory *h);

/* Adds a view subgraph under `scope` (see the top of this header). */
KlyViewOutputs kly_render_add_view(KlyRenderGraph *g, KlyRenderer *r, const KlyRenderView *view,
                                   const char *scope);

/* Selection outline: the view's zones (the selected objects, offsets as
 * for the scene) are drawn into a mask, and `color` is blended over
 * `target` along the mask's edge (dimmer where the selection is behind
 * `depth`, the scene's depth) with a faint tint inside. Editor use. */
void kly_render_add_outline(KlyRenderGraph *g, KlyRenderer *r, const KlyRenderView *view, KlyRgTexture target,
                            KlyRgTexture depth, KlyVec4 color);

/* ---- Lighting helpers (CPU, deterministic) -------------------------------------------- */

/* Stable sun cascades: bounding spheres of the view-frustum slices (so
 * rotating the camera doesn't change their size), snapped to whole texels
 * in light space measured from camera_position (so moving doesn't make
 * shadow edges crawl). `view`/`proj` are the camera-relative matrices. */
void kly_render_cascades(KlyMat4 view, KlyMat4 proj, KlyVec3 sun_direction, KlyDVec3 camera_position,
                         uint32_t count, float distance, uint32_t resolution, KlyCascades *out);
/* Sub-pixel TAA jitter (Halton 2,3) in pixels, in [-0.5, 0.5). */
KlyVec2 kly_render_jitter(uint32_t frame);

/* ---- Culling building blocks ------------------------------------------------------ */

typedef struct KlyCullOutputs {
    KlyRgBuffer commands; /* KlyDrawIndexedIndirect per item, grouped like the batch's items */
    KlyRgBuffer counts;   /* uint32 per draw group */
} KlyCullOutputs;

/* GPU cluster culling of one zone for one view (pass "cull", compute
 * queue). `hiz` (optional) must be a pyramid from kly_render_add_hiz of the
 * view's size when KLY_CULL_HIZ is set. */
KlyCullOutputs kly_render_add_cull(KlyRenderGraph *g, KlyRenderer *r, KlyRenderZone *zone,
                                   const KlyCullView *view, KlyRgTexture hiz);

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
